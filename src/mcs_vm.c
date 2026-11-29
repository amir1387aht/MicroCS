/* MicroCS virtual machine: dispatch loop, calls, members, exceptions, API. */
#include "mcs_internal.h"
#if MCS_ENABLE_LVGL
#include "mcs_lvgl.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#if defined(__NuttX__)
#include <nuttx/config.h>
#if !defined(CONFIG_DISABLE_PTHREAD)
#include <pthread.h>
/* Reserve space for another interpreter/native call and exception unwinding.
 * NuttX stack_base_ptr is the low address of the usable downward-growing stack.
 * Bounds unavailable or a stack pointer outside the reported range: do not guess. */
static bool nuttx_stack_low(void) {
    char marker;
    pthread_t self = pthread_self();
    uintptr_t low = (uintptr_t)pthread_get_stackaddr_np(self);
    ssize_t size = pthread_get_stacksize_np(self);
    uintptr_t sp = (uintptr_t)&marker;
    if (!low || size <= 0 || sp < low || sp - low >= (uintptr_t)size) return false;
    uintptr_t reserve = MCS_NUTTX_STACK_RESERVE;
    if (reserve > (uintptr_t)size / 2) reserve = (uintptr_t)size / 2;
    return sp - low < reserve;
}
#endif
#endif
#if defined(MCS_NATIVE_STACK_HOOK) && MCS_NATIVE_STACK_HOOK
bool mcs_port_native_stack_low(void);   /* supplied by the board port (Zephyr: thread stack bounds) */
#endif
/* Native stack nearly used up (NuttX, and ports defining MCS_NATIVE_STACK_HOOK, where the
 * bounds are known; false elsewhere): the compiler checks it at every nesting level, the VM
 * before nested script calls. */
bool mcs_native_stack_low(void) {
#if defined(__NuttX__) && !defined(CONFIG_DISABLE_PTHREAD)
    return nuttx_stack_low();
#elif defined(MCS_NATIVE_STACK_HOOK) && MCS_NATIVE_STACK_HOOK
    return mcs_port_native_stack_low();
#else
    return false;
#endif
}
#if MCS_ENABLE_FLOAT
#include <math.h>
#endif

const uint8_t mcs_op_len[OP_RT_COUNT] = {
#define X(name, len) len,
    MCS_OPCODES_RT(X)
#undef X
};
const char* const mcs_op_name[OP_RT_COUNT] = {
#define X(name, len) #name,
    MCS_OPCODES_RT(X)
#undef X
};

/* ================================================================ output */
void mcs_write(mcs_vm_t* vm, const char* s, size_t n) {
    if (vm->cfg.write_fn) vm->cfg.write_fn(vm->cfg.user_data, s, n);
#if MCS_ENABLE_STDIO
    else { fwrite(s, 1, n, stdout); }
#endif
}
void mcs_report_error(mcs_vm_t* vm, const char* fmt, ...) {
    char buf[512];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof buf) n = sizeof buf - 1;
    if (vm->cfg.error_fn) vm->cfg.error_fn(vm->cfg.user_data, buf, (size_t)n);
    else if (vm->cfg.write_fn) vm->cfg.write_fn(vm->cfg.user_data, buf, (size_t)n);
#if MCS_ENABLE_STDIO
    else { fflush(stdout); fwrite(buf, 1, (size_t)n, stderr); }
#endif
}

/* ================================================================ globals */
uint32_t mcs_global_slot(mcs_vm_t* vm, mcs_string_t* name) {
    if (name->obj.aux) return (uint32_t)name->obj.aux - 1u;
    if (vm->global_count >= 0xFFFFu) mcs_panic(vm, MCS_ERR_MEMORY, "too many globals");
    if (vm->global_count == vm->global_cap) {
        uint32_t nc = vm->global_cap < 16 ? 16 : vm->global_cap + vm->global_cap / 2; /* 1.5x: smaller steps on small heaps */
        vm->globals = MCS_GROW(vm, mcs_value_t, vm->globals, vm->global_cap, nc);
        vm->global_names = MCS_GROW(vm, mcs_string_t*, vm->global_names, vm->global_cap, nc);
        vm->global_cap = nc;
    }
    uint32_t slot = vm->global_count++;
    vm->globals[slot] = mcs_undef();
    vm->global_names[slot] = name;   /* keeps the name (and its aux slot) alive */
    name->obj.aux = (uint16_t)(slot + 1u);
    return slot;
}
void mcs_set_global(mcs_vm_t* vm, const char* name, mcs_value_t v) {
    vm->gc_pause++;
    uint32_t s = mcs_global_slot(vm, mcs_intern_c(vm, name));
    vm->gc_pause--;
    vm->globals[s] = v;
}
/* create a lazily registered global; outside a run an out-of-memory panic
 * must not abort the program, so it gets its own recovery point */
static bool resolve_guarded(mcs_vm_t* vm, const char* name, size_t len) {
    if (!mcs_lazy_known_any(vm, name, len)) return false;
    if (vm->panic) return mcs_lazy_resolve(vm, name, len);
    jmp_buf jb;
    bool ok = false;
    vm->panic = &jb;
    if (!setjmp(jb)) ok = mcs_lazy_resolve(vm, name, len);
    vm->panic = NULL;
    return ok;
}
bool mcs_global_exists(mcs_vm_t* vm, const char* name) {
    if (!vm || !name) return false;
    size_t len = strlen(name);
    mcs_string_t* s = mcs_find_interned(vm, name, len);
    if (s && s->obj.aux && vm->globals[s->obj.aux - 1u].type != MCS_T_UNDEF) return true;
    return mcs_lazy_known_any(vm, name, len);
}
mcs_value_t mcs_get_global(mcs_vm_t* vm, const char* name) {
    size_t len = strlen(name);
    mcs_string_t* s = mcs_find_interned(vm, name, len);
    if (!s || !s->obj.aux || vm->globals[s->obj.aux - 1u].type == MCS_T_UNDEF) {
        if (!resolve_guarded(vm, name, len)) return mcs_null();
        s = mcs_find_interned(vm, name, len);
        if (!s || !s->obj.aux) return mcs_null();
    }
    mcs_value_t v = vm->globals[s->obj.aux - 1u];
    return v.type == MCS_T_UNDEF ? mcs_null() : v;
}

/* ================================================================ exceptions */
uint32_t mcs_line_of(mcs_function_t* fn, uint32_t pc) {
    uint32_t line = 0;
    for (uint32_t i = 0; i < fn->line_count; i++) { if (fn->lines[i].pc > pc) break; line = fn->lines[i].line; }
    return line;
}

static mcs_string_t* build_trace(mcs_vm_t* vm) {
    mcs_buf_t b; mcs_buf_init(&b, vm);
    for (int i = vm->frame_count - 1; i >= 0; i--) {
        mcs_frame_t* f = &vm->frames[i];
        mcs_function_t* fn = f->closure->fn;
        uint32_t pc = (uint32_t)(f->ip - fn->code);
        if (pc) pc--;
        char line[160];
        snprintf(line, sizeof line, "   at %s in %s:line %u\n", fn->name ? fn->name->chars : "?",
                 fn->source ? fn->source->chars : "?", (unsigned)mcs_line_of(fn, pc));
        mcs_buf_puts(&b, line);
        if (vm->frame_count - i > 20) { mcs_buf_puts(&b, "   ...\n"); break; }
    }
    return mcs_buf_to_string(&b);
}

mcs_instance_t* mcs_make_exception(mcs_vm_t* vm, mcs_class_t* cls, const char* msg) {
    vm->gc_pause++;
    mcs_instance_t* e = mcs_new_instance(vm, cls);
    mcs_value_t slot;
    if (mcs_table_get_s(&cls->fields, vm->s_message, &slot)) e->fields[slot.as.i] = OBJ_VAL(mcs_intern_c(vm, msg));
    vm->gc_pause--;
    return e;
}

void mcs_throw_value(mcs_vm_t* vm, mcs_value_t exc) {
    if (IS_KIND(exc, MCS_O_INSTANCE) && vm->frame_count > 0) {
        mcs_instance_t* in = AS_INSTANCE(exc);
        mcs_value_t slot;
        mcs_string_t* st = mcs_intern_c(vm, "StackTrace");
        if (mcs_table_get_s(&in->cls->fields, st, &slot) && in->fields[slot.as.i].type == MCS_T_NULL) {
            vm->gc_pause++;
            in->fields[slot.as.i] = OBJ_VAL(build_trace(vm));
            vm->gc_pause--;
        }
    }
    vm->has_exc = true;
    vm->exc_value = exc;
}

void mcs_throw(mcs_vm_t* vm, int kind, const char* fmt, ...) {
    char msg[200];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    if (vm->has_exc) return; /* keep first */
    mcs_throw_value(vm, OBJ_VAL(mcs_make_exception(vm, MCS_EXC(vm, kind), msg)));
}

void mcs_raise(mcs_vm_t* vm, const char* cls_name, const char* fmt, ...) {
    char msg[200];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    if (vm->has_exc) return;
    mcs_class_t* cls = NULL;
    mcs_value_t g = mcs_get_global(vm, cls_name ? cls_name : "Exception");
    if (IS_KIND(g, MCS_O_CLASS)) cls = AS_CLASS(g);
    if (!cls) cls = MCS_EXC(vm, EXC_EXCEPTION);
    mcs_throw_value(vm, OBJ_VAL(mcs_make_exception(vm, cls, msg)));
}
bool mcs_has_exception(mcs_vm_t* vm) { return vm->has_exc; }

/* ================================================================ type tests */
bool mcs_is_instance_of(mcs_vm_t* vm, mcs_value_t v, mcs_string_t* tn) {
    const char* n = tn->chars;
    switch (v.type) {
    case MCS_T_NULL: case MCS_T_UNDEF: return false;
    case MCS_T_INT: return !strcmp(n, "int") || !strcmp(n, "object") || !strcmp(n, "Int32") || !strcmp(n, "long");
    case MCS_T_FLOAT: return !strcmp(n, "double") || !strcmp(n, "object") || !strcmp(n, "float") || !strcmp(n, "Double");
    case MCS_T_BOOL: return !strcmp(n, "bool") || !strcmp(n, "object") || !strcmp(n, "Boolean");
    case MCS_T_CHAR: return !strcmp(n, "char") || !strcmp(n, "object") || !strcmp(n, "Char");
    default: break;
    }
    if (!strcmp(n, "object")) return true;
    if (IS_STRING(v)) return !strcmp(n, "string") || !strcmp(n, "String");
    if (IS_KIND(v, MCS_O_ARRAY)) return !strcmp(n, "Array");
    mcs_class_t* cls = mcs_class_of(vm, v);
    for (mcs_class_t* c = cls; c; c = c->super) if (c->name == tn) return true;
    if (cls && mcs_table_get_s(&cls->ifaces, tn, NULL)) return true;
    return false;
}

/* ================================================================ upvalues */
static mcs_upvalue_t* capture_upvalue(mcs_vm_t* vm, mcs_value_t* slot) {
    mcs_upvalue_t* prev = NULL;
    mcs_upvalue_t* u = vm->open_upvalues;
    while (u && u->location > slot) { prev = u; u = u->next_open; }
    if (u && u->location == slot) return u;
    mcs_upvalue_t* nu = mcs_new_upvalue(vm, slot);
    nu->next_open = u;
    if (prev) prev->next_open = nu; else vm->open_upvalues = nu;
    return nu;
}
static void close_upvalues(mcs_vm_t* vm, mcs_value_t* last) {
    while (vm->open_upvalues && vm->open_upvalues->location >= last) {
        mcs_upvalue_t* u = vm->open_upvalues;
        u->closed = *u->location;
        u->location = &u->closed;
        vm->open_upvalues = u->next_open;
    }
}

/* Grow only what execution needs. Configured sizes are ceilings, not reservations.
 * Rebase every frame and open capture. The interpreter keeps sp/slots/frame in
 * locals (they must stay in registers) and reloads them from vm->sp / vm->frames
 * after anything that can grow the stack (see RELOAD in run()). Native argv lives
 * in the VM's argv arena or in separately rooted pool blocks, never in movable
 * value-stack storage. */
static bool stack_need(mcs_vm_t* vm, size_t need) {
    if (need > vm->cfg.stack_slots) {
        mcs_throw(vm, EXC_STACKOVF, "Value stack limit (%u slots) exceeded.", (unsigned)vm->cfg.stack_slots);
        return false;
    }
    if (need > vm->stack_cap) {
        uint32_t cap = vm->stack_cap;
#ifdef MCS_STACK_STRESS   /* test builds: grow by exactly what is needed so every growth relocates the stack */
        cap = (uint32_t)need;
#else
        while (cap < need) cap = cap > vm->cfg.stack_slots / 2 ? vm->cfg.stack_slots : cap * 2;
#endif
        size_t depth = (size_t)(vm->sp - vm->stack);
        uintptr_t old = (uintptr_t)vm->stack;
#ifdef MCS_STACK_STRESS   /* never realloc in place: move to a new block and poison the old one */
        mcs_value_t* stack = mcs_try_realloc(vm, NULL, 0, cap * sizeof(*stack));
        if (stack) {
            memcpy(stack, vm->stack, vm->stack_cap * sizeof(*stack));
            memset(vm->stack, 0xDD, vm->stack_cap * sizeof(*stack));
            mcs_try_realloc(vm, vm->stack, vm->stack_cap * sizeof(*stack), 0);
        }
#else
        mcs_value_t* stack = mcs_try_realloc(vm, vm->stack, vm->stack_cap * sizeof(*stack), cap * sizeof(*stack));
#endif
        if (!stack) {
            cap = (uint32_t)need;
            stack = MCS_GROW(vm, mcs_value_t, vm->stack, vm->stack_cap, cap);
        }
        vm->stack = stack; vm->stack_cap = cap; vm->stack_end = stack + cap; vm->sp = stack + depth;
#define REBASE_VALUE(p) ((p) = stack + ((uintptr_t)(p) - old) / sizeof(*stack))
        for (int i = 0; i < vm->frame_count; i++) REBASE_VALUE(vm->frames[i].slots);
        for (mcs_upvalue_t* u = vm->open_upvalues; u; u = u->next_open) REBASE_VALUE(u->location);
#undef REBASE_VALUE
    }
    return true;
}
static bool frame_need(mcs_vm_t* vm) {
    if (vm->frame_count >= vm->cfg.max_frames) {
        mcs_throw(vm, EXC_STACKOVF, "Call frame limit (%u) exceeded.", (unsigned)vm->cfg.max_frames);
        return false;
    }
    if (vm->frame_count == vm->frame_cap) {
#ifdef MCS_STACK_STRESS
        uint16_t cap = (uint16_t)(vm->frame_cap + 1);
#else
        uint16_t cap = vm->frame_cap > vm->cfg.max_frames / 2 ? vm->cfg.max_frames : (uint16_t)(vm->frame_cap * 2);
#endif
#ifdef MCS_STACK_STRESS
        mcs_frame_t* frames = mcs_try_realloc(vm, NULL, 0, cap * sizeof(*frames));
        if (frames) {
            memcpy(frames, vm->frames, vm->frame_cap * sizeof(*frames));
            memset(vm->frames, 0xDD, vm->frame_cap * sizeof(*frames));
            mcs_try_realloc(vm, vm->frames, vm->frame_cap * sizeof(*frames), 0);
        }
#else
        mcs_frame_t* frames = mcs_try_realloc(vm, vm->frames, vm->frame_cap * sizeof(*frames), cap * sizeof(*frames));
#endif
        if (!frames) { cap = (uint16_t)(vm->frame_count + 1); frames = MCS_GROW(vm, mcs_frame_t, vm->frames, vm->frame_cap, cap); }
        vm->frames = frames; vm->frame_cap = cap;
    }
    return true;
}
/* Native argv copies (the value stack may be reallocated while a native re-enters the VM, so natives
 * must not point into it). Common case: bump-allocate from a small arena embedded in the VM, with no
 * pool allocation per native call; deeper nesting / many arguments falls back to rooted pool blocks. */
typedef struct {
    mcs_native_args_t* heap;
#if MCS_NATIVE_ARENA > 0
    uint16_t top;
#endif
} nargs_mark_t;
static mcs_value_t* native_args_begin(mcs_vm_t* vm, int argc, nargs_mark_t* m) {
    m->heap = vm->native_args;
#if MCS_NATIVE_ARENA > 0
    m->top = vm->nargs_top;
#endif
    if (!argc) return NULL;
    #if MCS_NATIVE_ARENA > 0
    if ((size_t)vm->nargs_top + (size_t)argc <= MCS_NATIVE_ARENA) {
        mcs_value_t* v = vm->nargs_arena + vm->nargs_top;
        memcpy(v, vm->sp - argc, (size_t)argc * sizeof(mcs_value_t));
        vm->nargs_top = (uint16_t)(vm->nargs_top + argc);
        return v;
    }
    #endif
    size_t size = sizeof(mcs_native_args_t) + (size_t)argc * sizeof(mcs_value_t);
    mcs_native_args_t* a = mcs_realloc(vm, NULL, 0, size);
    a->prev = vm->native_args; a->count = argc;
    memcpy(a->values, vm->sp - argc, (size_t)argc * sizeof(mcs_value_t));
    vm->native_args = a;
    return a->values;
}
static void native_args_restore(mcs_vm_t* vm, mcs_native_args_t* prev) {
    while (vm->native_args != prev) {
        mcs_native_args_t* a = vm->native_args;
        vm->native_args = a->prev;
        mcs_realloc(vm, a, sizeof(*a) + (size_t)a->count * sizeof(mcs_value_t), 0);
    }
}
static void native_args_end(mcs_vm_t* vm, const nargs_mark_t* m) {
    if (vm->native_args != m->heap) native_args_restore(vm, m->heap);
#if MCS_NATIVE_ARENA > 0
    vm->nargs_top = m->top;
#endif
}

/* Cold path of the interpreter's PUSH: the value stack is full. The caller has
 * published sp / frame->ip (SAVE) and reloads its registers afterwards (RELOAD).
 * The hot path of PUSH is a single compare against vm->stack_end. */
#if defined(__GNUC__)
#define MCS_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define MCS_COLD_NOINLINE __attribute__((noinline, cold))
#else
#define MCS_UNLIKELY(x) (x)
#define MCS_COLD_NOINLINE
#endif
static MCS_COLD_NOINLINE bool run_grow(mcs_vm_t* vm) {
    return stack_need(vm, (size_t)(vm->sp - vm->stack) + 1);
}

/* ================================================================ calls */
#define PUSH(v) do { *vm->sp++ = (v); if ((size_t)(vm->sp - vm->stack) > vm->stack_peak) vm->stack_peak = (uint32_t)(vm->sp - vm->stack); } while (0)
#define POP() (*--vm->sp)
#define PEEK(n) (vm->sp[-1 - (n)])

enum { CALL_ERR = 0, CALL_DONE = 1, CALL_FRAME = 2 };

static const char* callee_name(mcs_value_t f) {
    if (IS_KIND(f, MCS_O_CLOSURE)) return AS_CLOSURE(f)->fn->name ? AS_CLOSURE(f)->fn->name->chars : "?";
    if (IS_KIND(f, MCS_O_NATIVE)) return AS_NATIVE(f)->name ? AS_NATIVE(f)->name->chars : "?";
    return "?";
}

static int call_closure(mcs_vm_t* vm, mcs_closure_t* cl, int argc) {
    mcs_function_t* fn = cl->fn;
    int orig = argc;
    bool pass_array = argc == fn->arity && (IS_KIND(PEEK(0), MCS_O_ARRAY) || mcs_is_null(PEEK(0)));
    if (argc != fn->arity || ((fn->flags & FN_HAS_PARAMS) && !pass_array)) {
        if ((fn->flags & FN_HAS_PARAMS) && argc >= fn->arity - 1 && !pass_array) {
            int extra = argc - (fn->arity - 1);
            if (!stack_need(vm, (size_t)(vm->sp - vm->stack) - (size_t)extra + 1)) return CALL_ERR;
            mcs_list_t* arr = mcs_new_listobj(vm, MCS_O_ARRAY, (uint32_t)extra);
            for (int i = 0; i < extra; i++) arr->items[i] = vm->sp[-extra + i];
            vm->sp -= extra;
            PUSH(OBJ_VAL(arr));
            argc = fn->arity;
            orig = argc;
        } else if (argc >= fn->min_arity && argc < fn->arity) {
            if (!stack_need(vm, (size_t)(vm->sp - vm->stack) + (size_t)(fn->arity - argc))) return CALL_ERR;
            while (argc < fn->arity) { PUSH(mcs_null()); argc++; }
        } else {
            mcs_throw(vm, EXC_ARGUMENT, "No overload for method '%s' takes %d arguments", callee_name(OBJ_VAL(cl)), argc);
            return CALL_ERR;
        }
    }
    if (!frame_need(vm) || !stack_need(vm, (size_t)(vm->sp - vm->stack - argc - 1) + fn->max_slots + 1)) return CALL_ERR;
    mcs_frame_t* f = &vm->frames[vm->frame_count++];
    if (vm->frame_count > vm->frame_peak) vm->frame_peak = (uint16_t)vm->frame_count;
    { size_t top_ = (size_t)(vm->sp - vm->stack - argc - 1) + fn->max_slots; if (top_ > vm->stack_peak) vm->stack_peak = (uint32_t)top_; }  /* sampled at frame entry, not per push */
    f->closure = cl; f->ip = fn->code; f->slots = vm->sp - argc - 1; f->argc = (uint8_t)orig;
    return CALL_FRAME;
}

static int call_native(mcs_vm_t* vm, mcs_native_t* nf, mcs_value_t self, int argc) {
    if (nf->arity >= 0 && argc != nf->arity) {
        mcs_throw(vm, EXC_ARGUMENT, "No overload for method '%s' takes %d arguments", nf->name ? nf->name->chars : "?", argc);
        return CALL_ERR;
    }
    nargs_mark_t nm;
    mcs_value_t* args = native_args_begin(vm, argc, &nm);
    mcs_value_t r = nf->fn(vm, self, argc, args);
    native_args_end(vm, &nm);
    if (vm->abort_req) return CALL_ERR;  /* native waits can be the final statement */
    if (vm->has_exc) return CALL_ERR;
    vm->sp -= argc + 1;
    PUSH(r);
    return CALL_DONE;
}

static bool sig_matches(mcs_vm_t* vm, mcs_value_t f, int argc) {
    if (IS_KIND(f, MCS_O_NATIVE)) return AS_NATIVE(f)->arity < 0 || AS_NATIVE(f)->arity == argc;
    if (!IS_KIND(f, MCS_O_CLOSURE)) return false;
    mcs_function_t* fn = AS_CLOSURE(f)->fn;
    bool ok = argc == fn->arity || (argc >= fn->min_arity && argc < fn->arity) || ((fn->flags & FN_HAS_PARAMS) && argc >= fn->arity - 1);
    if (!ok) return false;
    if (fn->param_types) {
        int n = argc < fn->arity ? argc : fn->arity;
        for (int i = 0; i < n; i++) {
            mcs_value_t a = vm->sp[-argc + i];
            switch (fn->param_types[i]) {
            case PT_INT: if (a.type != MCS_T_INT && a.type != MCS_T_CHAR) return false; break;
            case PT_FLOAT: if (a.type != MCS_T_FLOAT && a.type != MCS_T_INT) return false; break;
            case PT_BOOL: if (a.type != MCS_T_BOOL) return false; break;
            case PT_STRING: if (!IS_STRING(a) && a.type != MCS_T_NULL) return false; break;
            case PT_CHAR: if (a.type != MCS_T_CHAR) return false; break;
            default: break;
            }
        }
    }
    return true;
}

static mcs_value_t pick_overload(mcs_vm_t* vm, mcs_overloads_t* o, int argc) {
    /* exact arity + types first, then loose */
    for (uint32_t i = 0; i < o->count; i++) {
        mcs_value_t f = o->items[i];
        if (IS_KIND(f, MCS_O_CLOSURE) && AS_CLOSURE(f)->fn->arity != argc) continue;
        if (IS_KIND(f, MCS_O_NATIVE) && AS_NATIVE(f)->arity != argc) continue;
        if (sig_matches(vm, f, argc)) return f;
    }
    for (uint32_t i = 0; i < o->count; i++) if (sig_matches(vm, o->items[i], argc)) return o->items[i];
    return mcs_null();
}

/* call `method` with receiver already in callee slot (sp[-argc-1]) */
static int call_method(mcs_vm_t* vm, mcs_value_t method, int argc) {
    if (IS_KIND(method, MCS_O_OVERLOADS)) {
        mcs_value_t m = pick_overload(vm, AS_OVL(method), argc);
        if (m.type == MCS_T_NULL) { mcs_throw(vm, EXC_ARGUMENT, "No overload takes %d arguments", argc); return CALL_ERR; }
        method = m;
    }
    if (IS_KIND(method, MCS_O_CLOSURE)) return call_closure(vm, AS_CLOSURE(method), argc);
    if (IS_KIND(method, MCS_O_NATIVE)) return call_native(vm, AS_NATIVE(method), vm->sp[-argc - 1], argc);
    mcs_throw(vm, EXC_INVOP, "member is not a method");
    return CALL_ERR;
}

static int call_value(mcs_vm_t* vm, mcs_value_t callee, int argc) {
    if (IS_OBJ(callee)) {
        switch (OBJ_KIND(callee)) {
        case MCS_O_CLOSURE: return call_closure(vm, AS_CLOSURE(callee), argc);
        case MCS_O_NATIVE: return call_native(vm, AS_NATIVE(callee), mcs_null(), argc);
        case MCS_O_OVERLOADS: return call_method(vm, callee, argc);
        case MCS_O_BOUND: {
            mcs_bound_t* b = AS_BOUND(callee);
            vm->sp[-argc - 1] = b->receiver;
            return call_method(vm, b->method, argc);
        }
        case MCS_O_CLASS: {
            mcs_class_t* cls = AS_CLASS(callee);
            if (cls->ckind == CLS_STATIC || cls->ckind == CLS_INTERFACE) {
                mcs_throw(vm, EXC_INVOP, "Cannot create an instance of the static class or interface '%s'", cls->name->chars);
                return CALL_ERR;
            }
            if (cls->def) {
                mcs_userdata_t* u = mcs_new_userdata(vm, cls, cls->def->instance_size);
                vm->sp[-argc - 1] = OBJ_VAL(u);
                if (cls->def->ctor) {
                    nargs_mark_t nm;
                    mcs_value_t* args = native_args_begin(vm, argc, &nm);
                    cls->def->ctor(vm, OBJ_VAL(u), argc, args);
                    native_args_end(vm, &nm);
                    if (vm->has_exc) return CALL_ERR;
                }
                vm->sp -= argc;
                return CALL_DONE;
            }
            if (cls->native_ctor) {
                nargs_mark_t nm;
                mcs_value_t* args = native_args_begin(vm, argc, &nm);
                mcs_value_t r = cls->native_ctor(vm, callee, argc, args);
                native_args_end(vm, &nm);
                if (vm->has_exc) return CALL_ERR;
                vm->sp -= argc + 1;
                PUSH(r);
                return CALL_DONE;
            }
            mcs_instance_t* in = mcs_new_instance(vm, cls);
            vm->sp[-argc - 1] = OBJ_VAL(in);
            mcs_value_t ctor;
            if (mcs_cls_get(vm, cls, MCS_TAB_METHODS, vm->s_ctor, &ctor)) {
#if MCS_FIELD_CACHE
                if (IS_KIND(ctor, MCS_O_CLOSURE)) { cls->ctor_cl = AS_CLOSURE(ctor); cls->ctor_epoch = vm->cls_epoch; }
#endif
                return call_method(vm, ctor, argc);
            }
            if (argc != 0) { mcs_throw(vm, EXC_ARGUMENT, "'%s' does not contain a constructor that takes %d arguments", cls->name->chars, argc); return CALL_ERR; }
            return CALL_DONE;
        }
        default: break;
        }
    }
    if (callee.type == MCS_T_NULL) mcs_throw(vm, EXC_NULLREF, "Object reference not set to an instance of an object.");
    else if (callee.type == MCS_T_UNDEF) mcs_throw(vm, EXC_MISSINGMEMBER, "The name does not exist in the current context");
    else mcs_throw(vm, EXC_INVOP, "Value of type '%s' is not callable", mcs_type_name(vm, callee));
    return CALL_ERR;
}

/* ================================================================ members */
static void missing_member(mcs_vm_t* vm, mcs_value_t obj, mcs_string_t* name) {
    if (obj.type == MCS_T_NULL) mcs_throw(vm, EXC_NULLREF, "Object reference not set to an instance of an object. (accessing '%s')", name->chars);
    else mcs_throw(vm, EXC_MISSINGMEMBER, "'%s' does not contain a definition for '%s'", mcs_type_name(vm, obj), name->chars);
}

/* Nullable<T> members on erased values: x.HasValue / x.Value (only when the
 * value's own type has no such member) */
static int nullable_member(mcs_vm_t* vm, mcs_value_t obj, mcs_string_t* name) {
    if (name->len == 8 && memcmp(name->chars, "HasValue", 8) == 0) { vm->sp[-1] = mcs_bool(obj.type != MCS_T_NULL); return CALL_DONE; }
    if (name->len == 5 && memcmp(name->chars, "Value", 5) == 0) {
        if (obj.type == MCS_T_NULL) { mcs_throw(vm, EXC_INVOP, "Nullable object must have a value."); return CALL_ERR; }
        return CALL_DONE;
    }
    missing_member(vm, obj, name);
    return CALL_ERR;
}

/* replaces obj at stack top with obj.name */
static int get_member_op(mcs_vm_t* vm, mcs_string_t* name) {
    mcs_value_t obj = PEEK(0), v;
    mcs_class_t* cls;
    if (IS_KIND(obj, MCS_O_INSTANCE)) {
        mcs_instance_t* in = AS_INSTANCE(obj);
        if (mcs_table_get_s(&in->cls->fields, name, &v)) { vm->sp[-1] = in->fields[v.as.i]; return CALL_DONE; }
        cls = in->cls;
    } else if (IS_KIND(obj, MCS_O_CLASS)) {
        cls = AS_CLASS(obj);
        for (mcs_class_t* c = cls; c; c = c->super)
            if (mcs_cls_get(vm, c, MCS_TAB_STATICS, name, &v)) {
                if (v.type == MCS_T_UNDEF) break;
                vm->sp[-1] = v; return CALL_DONE;
            }
        if (mcs_cls_get(vm, cls, MCS_TAB_GETTERS, name, &v)) return call_method(vm, v, 0);
        missing_member(vm, obj, name);
        return CALL_ERR;
    } else {
        cls = mcs_class_of(vm, obj);
        if (!cls) return nullable_member(vm, obj, name);
    }
    if (mcs_cls_get(vm, cls, MCS_TAB_GETTERS, name, &v)) return call_method(vm, v, 0);
    if (mcs_cls_get(vm, cls, MCS_TAB_METHODS, name, &v)) { vm->sp[-1] = OBJ_VAL(mcs_new_bound(vm, obj, v)); return CALL_DONE; }
    return nullable_member(vm, obj, name);
}

/* [obj val] -> [val] */
static int set_member_op(mcs_vm_t* vm, mcs_string_t* name) {
    mcs_value_t obj = PEEK(1), val = PEEK(0), v;
    mcs_class_t* cls;
    if (IS_KIND(obj, MCS_O_INSTANCE)) {
        mcs_instance_t* in = AS_INSTANCE(obj);
        if (mcs_table_get_s(&in->cls->fields, name, &v)) { in->fields[v.as.i] = val; vm->sp--; vm->sp[-1] = val; return CALL_DONE; }
        cls = in->cls;
    } else if (IS_KIND(obj, MCS_O_CLASS)) {
        cls = AS_CLASS(obj);
        for (mcs_class_t* c = cls; c; c = c->super)
            if (mcs_cls_get(vm, c, MCS_TAB_STATICS, name, &v)) { mcs_table_set(vm, &c->statics, OBJ_VAL(name), val); vm->sp--; vm->sp[-1] = val; return CALL_DONE; }
    } else {
        cls = mcs_class_of(vm, obj);
        if (!cls) { missing_member(vm, obj, name); return CALL_ERR; }
    }
    if (mcs_cls_get(vm, cls, MCS_TAB_SETTERS, name, &v)) return call_method(vm, v, 1);
    if (mcs_cls_get(vm, cls, MCS_TAB_GETTERS, name, NULL)) { mcs_throw(vm, EXC_INVOP, "Property '%s' is read only", name->chars); return CALL_ERR; }
    missing_member(vm, obj, name);
    return CALL_ERR;
}

#if MCS_ENABLE_SUPEROPS
static mcs_result_t run(mcs_vm_t* vm, int base_frame);
static int set_index_op(mcs_vm_t* vm);
/* SET_INDEX_LL slow path: [obj, index, value] -> obj[index] = value, nothing
 * left on the stack; a user indexer runs to completion right here */
static bool index_set_stmt(mcs_vm_t* vm) {
    size_t base = (size_t)(vm->sp - vm->stack) - 3;
    int bf = vm->frame_count, bh = vm->handler_count;
    int rc = set_index_op(vm);
    if (rc == CALL_ERR) return false;
    if (rc == CALL_FRAME && run(vm, bf) != MCS_OK) {
        close_upvalues(vm, vm->stack + base);
        vm->frame_count = bf; vm->handler_count = bh;
        vm->sp = vm->stack + base;
        return false;
    }
    vm->sp = vm->stack + base;
    return true;
}
/* SETF_L slow path: obj.name = top-of-stack as a statement (the value is
 * popped, nothing pushed); a property setter runs to completion right here */
static bool setf_slow(mcs_vm_t* vm, mcs_value_t obj, mcs_string_t* name) {
    mcs_value_t val = PEEK(0), v;
    bool setter = false;
    if (IS_KIND(obj, MCS_O_INSTANCE)) {
        mcs_class_t* c = AS_INSTANCE(obj)->cls;
        setter = !mcs_table_get_s(&c->fields, name, NULL) && mcs_cls_get(vm, c, MCS_TAB_SETTERS, name, &v);
    } else if (IS_KIND(obj, MCS_O_CLASS)) {
        bool st = false;
        for (mcs_class_t* c = AS_CLASS(obj); c && !st; c = c->super) st = mcs_cls_get(vm, c, MCS_TAB_STATICS, name, NULL);
        setter = !st && mcs_cls_get(vm, AS_CLASS(obj), MCS_TAB_SETTERS, name, &v);
    } else {
        mcs_class_t* c = mcs_class_of(vm, obj);
        setter = c && mcs_cls_get(vm, c, MCS_TAB_SETTERS, name, &v);
    }
    if (setter) {
        vm->sp--;
        return mcs_call_internal(vm, v, obj, 1, &val, NULL) == MCS_OK;
    }
    if (!stack_need(vm, (size_t)(vm->sp - vm->stack) + 1)) return false;
    vm->sp[-1] = obj; PUSH(val);   /* [obj, val] as SET_FIELD sees it */
    if (set_member_op(vm, name) == CALL_ERR) return false;
    vm->sp--;
    return true;
}
#endif

static int invoke_op(mcs_vm_t* vm, mcs_string_t* name, int argc) {
    mcs_value_t recv = PEEK(argc), v;
    mcs_class_t* cls;
    if (IS_KIND(recv, MCS_O_INSTANCE)) {
        mcs_instance_t* in = AS_INSTANCE(recv);
        if (mcs_table_get_s(&in->cls->fields, name, &v)) { vm->sp[-argc - 1] = in->fields[v.as.i]; return call_value(vm, in->fields[v.as.i], argc); }
        cls = in->cls;
    } else if (IS_KIND(recv, MCS_O_CLASS)) {
        for (mcs_class_t* c = AS_CLASS(recv); c; c = c->super)
            if (mcs_cls_get(vm, c, MCS_TAB_STATICS, name, &v)) {
                if (IS_KIND(v, MCS_O_CLOSURE) || IS_KIND(v, MCS_O_NATIVE) || IS_KIND(v, MCS_O_OVERLOADS)) return call_method(vm, v, argc);
                vm->sp[-argc - 1] = v;
                return call_value(vm, v, argc);
            }
        cls = AS_CLASS(recv);
        if (mcs_cls_get(vm, cls, MCS_TAB_GETTERS, name, &v)) {
            mcs_value_t d;
            if (mcs_call_internal(vm, v, recv, 0, NULL, &d) != MCS_OK) return CALL_ERR;
            vm->sp[-argc - 1] = d;
            return call_value(vm, d, argc);
        }
        missing_member(vm, recv, name);
        return CALL_ERR;
    } else {
        cls = mcs_class_of(vm, recv);
        if (!cls) goto nullable;
    }
    if (mcs_cls_get(vm, cls, MCS_TAB_METHODS, name, &v)) return call_method(vm, v, argc);
    if (mcs_cls_get(vm, cls, MCS_TAB_GETTERS, name, &v)) {
        mcs_value_t d;
        if (mcs_call_internal(vm, v, recv, 0, NULL, &d) != MCS_OK) return CALL_ERR;
        vm->sp[-argc - 1] = d;
        return call_value(vm, d, argc);
    }
nullable:
    if (name->len == 17 && memcmp(name->chars, "GetValueOrDefault", 17) == 0 && argc <= 1) {
        mcs_value_t r = recv.type != MCS_T_NULL ? recv : (argc ? PEEK(0) : mcs_int(0));
        vm->sp -= argc; vm->sp[-1] = r;
        return CALL_DONE;
    }
    missing_member(vm, recv, name);
    return CALL_ERR;
}

bool mcs_lookup_member(mcs_vm_t* vm, mcs_value_t recv, mcs_string_t* name, mcs_value_t* out) {
    mcs_class_t* cls = IS_KIND(recv, MCS_O_CLASS) ? AS_CLASS(recv) : mcs_class_of(vm, recv);
    if (!cls) return false;
    return mcs_cls_get(vm, cls, MCS_TAB_METHODS, name, out);
}

/* ================================================================ operators */
static bool overload_op(mcs_vm_t* vm, const char* opname, mcs_value_t a, mcs_value_t b, mcs_value_t* out, bool* found) {
    *found = false;
    mcs_value_t args[2] = { a, b };
    for (int k = 0; k < 2; k++) {
        if (!IS_KIND(args[k], MCS_O_INSTANCE)) continue;
        mcs_class_t* cls = AS_INSTANCE(args[k])->cls;
        mcs_string_t* nm = mcs_find_interned(vm, opname, strlen(opname));
        if (!nm) return true;
        for (mcs_class_t* c = cls; c; c = c->super) {
            mcs_value_t f;
            if (mcs_cls_get(vm, c, MCS_TAB_STATICS, nm, &f)) {
                *found = true;
                return mcs_call_internal(vm, f, OBJ_VAL(c), 2, args, out) == MCS_OK;
            }
        }
    }
    return true;
}

static const char* op_method(int op) {
    switch (op) {
    case OP_ADD: return "op_Addition"; case OP_SUB: return "op_Subtraction"; case OP_MUL: return "op_Multiply";
    case OP_DIV: return "op_Division"; case OP_MOD: return "op_Modulus"; case OP_LT: return "op_LessThan";
    case OP_LE: return "op_LessThanOrEqual"; case OP_GT: return "op_GreaterThan"; case OP_GE: return "op_GreaterThanOrEqual";
    case OP_EQ: return "op_Equality"; case OP_NE: return "op_Inequality"; case OP_BAND: return "op_BitwiseAnd";
    case OP_BOR: return "op_BitwiseOr"; case OP_BXOR: return "op_ExclusiveOr";
    default: return "";
    }
}

int mcs_compare_values(mcs_vm_t* vm, mcs_value_t a, mcs_value_t b, bool* ok) {
    *ok = true;
    if (is_intlike_v(a) && is_intlike_v(b)) return a.as.i < b.as.i ? -1 : a.as.i > b.as.i;
#if MCS_ENABLE_FLOAT
    if ((a.type == MCS_T_FLOAT || is_intlike_v(a)) && (b.type == MCS_T_FLOAT || is_intlike_v(b))) {
        mcs_float_t x = a.type == MCS_T_FLOAT ? a.as.f : (mcs_float_t)a.as.i;
        mcs_float_t y = b.type == MCS_T_FLOAT ? b.as.f : (mcs_float_t)b.as.i;
        return x < y ? -1 : x > y;
    }
#endif
    if (IS_STRING(a) && IS_STRING(b)) { int r = strcmp(AS_CSTR(a), AS_CSTR(b)); return r < 0 ? -1 : r > 0; }
    if (a.type == MCS_T_BOOL && b.type == MCS_T_BOOL) return (int)a.as.b - (int)b.as.b;
    if (a.type == MCS_T_NULL && b.type == MCS_T_NULL) return 0;
    if (a.type == MCS_T_NULL) return -1;
    if (b.type == MCS_T_NULL) return 1;
    if (IS_KIND(a, MCS_O_INSTANCE)) {
        mcs_value_t m, r;
        mcs_string_t* nm = mcs_intern_c(vm, "CompareTo");
        if (mcs_table_get_s(&AS_INSTANCE(a)->cls->methods, nm, &m)) {
            if (mcs_call_internal(vm, m, a, 1, &b, &r) != MCS_OK) { *ok = false; return 0; }
            return (int)(r.type == MCS_T_INT ? r.as.i : 0);
        }
    }
    *ok = false;
    mcs_throw(vm, EXC_INVOP, "Cannot compare values of type '%s' and '%s'", mcs_type_name(vm, a), mcs_type_name(vm, b));
    return 0;
}

static bool concat2(mcs_vm_t* vm, mcs_value_t a, mcs_value_t b, mcs_value_t* out) {
    mcs_buf_t buf; mcs_buf_init(&buf, vm);
    if (!mcs_value_to_buf(vm, &buf, a) || !mcs_value_to_buf(vm, &buf, b)) { mcs_buf_free(&buf); return false; }
    *out = OBJ_VAL(mcs_buf_to_string(&buf));
    return true;
}

/* generic binary operation; returns false on exception */
/* ---- multicast delegates: bound(receiver = array of targets, method = mc_invoke) */
static bool is_callable_v(mcs_value_t v) {
    return IS_OBJ(v) && (OBJ_KIND(v) == MCS_O_CLOSURE || OBJ_KIND(v) == MCS_O_NATIVE || OBJ_KIND(v) == MCS_O_BOUND || OBJ_KIND(v) == MCS_O_OVERLOADS);
}
static mcs_value_t mc_invoke(mcs_vm_t* vm, mcs_value_t self, int argc, mcs_value_t* argv) {
    mcs_list_t* t = AS_LIST(self);
    mcs_value_t r = mcs_null();
    for (uint32_t i = 0; i < t->count; i++)
        if (mcs_call_internal(vm, t->items[i], mcs_null(), argc, argv, &r) != MCS_OK) return mcs_null();
    return r;
}
static bool is_multicast(mcs_value_t v) {
    return IS_KIND(v, MCS_O_BOUND) && IS_KIND(((mcs_bound_t*)AS_OBJ(v))->method, MCS_O_NATIVE) &&
           AS_NATIVE(((mcs_bound_t*)AS_OBJ(v))->method)->fn == mc_invoke;
}
static bool same_target(mcs_value_t x, mcs_value_t y) {
    if (IS_KIND(x, MCS_O_BOUND) && IS_KIND(y, MCS_O_BOUND)) {
        mcs_bound_t *p = (mcs_bound_t*)AS_OBJ(x), *q = (mcs_bound_t*)AS_OBJ(y);
        return mcs_values_equal(p->receiver, q->receiver) && mcs_values_equal(p->method, q->method);
    }
    return mcs_values_equal(x, y);
}
static uint32_t mc_count(mcs_value_t v) { return is_multicast(v) ? AS_LIST(((mcs_bound_t*)AS_OBJ(v))->receiver)->count : 1; }
static mcs_value_t mc_at(mcs_value_t v, uint32_t i) { return is_multicast(v) ? AS_LIST(((mcs_bound_t*)AS_OBJ(v))->receiver)->items[i] : v; }
static mcs_value_t delegate_combine(mcs_vm_t* vm, mcs_value_t a, mcs_value_t b, bool remove) {
    uint32_t na = mc_count(a), nb = mc_count(b), n = 0;
    vm->gc_pause++;
    mcs_list_t* arr = mcs_new_listobj(vm, MCS_O_ARRAY, remove ? na : na + nb);
    if (!remove) {
        for (uint32_t i = 0; i < na; i++) arr->items[n++] = mc_at(a, i);
        for (uint32_t i = 0; i < nb; i++) arr->items[n++] = mc_at(b, i);
    } else {
        /* remove the last occurrence of b's invocation list (single target case covers events) */
        int64_t hit = -1;
        for (uint32_t i = na; i-- > 0;) if (same_target(mc_at(a, i), mc_at(b, 0))) { hit = i; break; }
        for (uint32_t i = 0; i < na; i++) if ((int64_t)i != hit) arr->items[n++] = mc_at(a, i);
    }
    arr->count = n;
    mcs_value_t res;
    if (n == 0) res = mcs_null();
    else if (n == 1) res = arr->items[0];
    else res = OBJ_VAL(mcs_new_bound(vm, OBJ_VAL(arr), OBJ_VAL(mcs_new_native(vm, mc_invoke, -1, mcs_intern_c(vm, "Invoke")))));
    vm->gc_pause--;
    return res;
}

/* checked FOR_ITER (v[0] collection, v[1] index, v[2] version, v[3] current dictionary
 * key): false when the List / Dictionary was modified since the previous step. Removed
 * dictionary entries shift the later ones down, so *i is re-derived from the current key
 * (or kept at its old position when the current key itself was removed). */
static bool for_iter_check(mcs_value_t a, mcs_value_t* v, mcs_int_t* i) {
#if MCS_ENABLE_DICT
    mcs_dict_t* d = IS_KIND(a, MCS_O_DICT) ? AS_DICT(a) : NULL;
#else   /* no Dictionary class: scripts cannot change a dictionary */
    mcs_dict_t* d = NULL;
#endif
    if (!d && !IS_KIND(a, MCS_O_LIST)) return true;
    mcs_int_t ver = d ? (mcs_int_t)DICT_VERSION(d) : (mcs_int_t)AS_LIST(a)->obj.aux, k = *i;
    if (k == 0) v[2] = mcs_int(ver);
    else if (v[2].as.i != ver) return false;
    if (!d) return true;
#if MCS_ENABLE_DICT
    if (k > 0 && !((mcs_uint_t)(k - 1) < d->count && mcs_values_same(d->keys[k - 1], v[3]))) {
        uint32_t p;
        if (mcs_dict_pos(d, v[3], &p)) k = (mcs_int_t)p + 1;
        else if ((mcs_uint_t)--k > d->count) k = (mcs_int_t)d->count;
    }
    v[3] = (mcs_uint_t)k < d->count ? d->keys[k] : mcs_null();
    *i = k;
#endif
    return true;
}

static bool arith(mcs_vm_t* vm, int op, mcs_value_t a, mcs_value_t b, mcs_value_t* out) {
    if (is_intlike_v(a) && is_intlike_v(b)) {
        mcs_uint_t x = (mcs_uint_t)a.as.i, y = (mcs_uint_t)b.as.i;
        const int bits = (int)sizeof(mcs_int_t) * 8;
        switch (op) {
        case OP_ADD: *out = mcs_int((mcs_int_t)(x + y)); return true;
        case OP_SUB: *out = mcs_int((mcs_int_t)(x - y)); return true;
        case OP_MUL: *out = mcs_int((mcs_int_t)(x * y)); return true;
        case OP_DIV: case OP_MOD:
            if (b.as.i == 0) { mcs_throw(vm, EXC_DIVZERO, "Attempted to divide by zero."); return false; }
            if (b.as.i == -1) {
                /* MinValue / -1 does not fit; .NET throws for both / and % */
                if (x == (mcs_uint_t)1 << (bits - 1)) { mcs_throw(vm, EXC_OVERFLOW, "Arithmetic operation resulted in an overflow."); return false; }
                *out = mcs_int(op == OP_DIV ? (mcs_int_t)(0 - x) : 0); return true;
            }
            *out = mcs_int(op == OP_DIV ? a.as.i / b.as.i : a.as.i % b.as.i); return true;
        case OP_BAND: *out = mcs_int((mcs_int_t)(x & y)); return true;
        case OP_BOR: *out = mcs_int((mcs_int_t)(x | y)); return true;
        case OP_BXOR: *out = mcs_int((mcs_int_t)(x ^ y)); return true;
        case OP_SHL: *out = mcs_int((mcs_int_t)(x << (y & (mcs_uint_t)(bits - 1)))); return true;
        case OP_SHR: *out = mcs_int(a.as.i >> (y & (mcs_uint_t)(bits - 1))); return true;
        case OP_USHR: *out = mcs_int((mcs_int_t)(x >> (y & (mcs_uint_t)(bits - 1)))); return true;
        default: break;
        }
    }
#if MCS_ENABLE_FLOAT
    if ((a.type == MCS_T_FLOAT || is_intlike_v(a)) && (b.type == MCS_T_FLOAT || is_intlike_v(b)) && op <= OP_MOD) {
        mcs_float_t x = a.type == MCS_T_FLOAT ? a.as.f : (mcs_float_t)a.as.i;
        mcs_float_t y = b.type == MCS_T_FLOAT ? b.as.f : (mcs_float_t)b.as.i;
        switch (op) {
        case OP_ADD: *out = mcs_float(x + y); return true;
        case OP_SUB: *out = mcs_float(x - y); return true;
        case OP_MUL: *out = mcs_float(x * y); return true;
        case OP_DIV: *out = mcs_float(x / y); return true;
        case OP_MOD: *out = mcs_float((mcs_float_t)fmod((double)x, (double)y)); return true;
        default: break;
        }
    }
#endif
    if (op == OP_ADD && (IS_STRING(a) || IS_STRING(b))) return concat2(vm, a, b, out);
    if (a.type == MCS_T_BOOL && b.type == MCS_T_BOOL) {
        if (op == OP_BAND) { *out = mcs_bool(a.as.b && b.as.b); return true; }
        if (op == OP_BOR) { *out = mcs_bool(a.as.b || b.as.b); return true; }
        if (op == OP_BXOR) { *out = mcs_bool(a.as.b != b.as.b); return true; }
    }
    bool found;
    if (!overload_op(vm, op_method(op), a, b, out, &found)) return false;
    if (found) return true;
    if ((op == OP_ADD || op == OP_SUB) && is_callable_v(a) && is_callable_v(b)) {
        *out = delegate_combine(vm, a, b, op == OP_SUB); return true;
    }
    if (op == OP_ADD && a.type == MCS_T_NULL && is_callable_v(b)) { *out = b; return true; }
    if (a.type == MCS_T_NULL || b.type == MCS_T_NULL) { *out = mcs_null(); return true; } /* lifted nullable */
    mcs_throw(vm, EXC_INVOP, "Operator '%s' cannot be applied to operands of type '%s' and '%s'",
              op == OP_ADD ? "+" : op == OP_SUB ? "-" : op == OP_MUL ? "*" : op == OP_DIV ? "/" : op == OP_MOD ? "%" : "op",
              mcs_type_name(vm, a), mcs_type_name(vm, b));
    return false;
}

static bool compare_op(mcs_vm_t* vm, int op, mcs_value_t a, mcs_value_t b, mcs_value_t* out) {
    if (IS_KIND(a, MCS_O_INSTANCE) || IS_KIND(b, MCS_O_INSTANCE)) {
        bool found;
        if (!overload_op(vm, op_method(op), a, b, out, &found)) return false;
        if (found) return true;
    }
    if (op == OP_EQ || op == OP_NE) {
        bool eq = mcs_values_equal(a, b);
        *out = mcs_bool(op == OP_EQ ? eq : !eq);
        return true;
    }
    if (a.type == MCS_T_NULL || b.type == MCS_T_NULL) { *out = mcs_bool(false); return true; }
    bool ok;
    int c = mcs_compare_values(vm, a, b, &ok);
    if (!ok) return false;
#if MCS_ENABLE_FLOAT
    if ((a.type == MCS_T_FLOAT && a.as.f != a.as.f) || (b.type == MCS_T_FLOAT && b.as.f != b.as.f)) { *out = mcs_bool(false); return true; }
#endif
    switch (op) {
    case OP_LT: *out = mcs_bool(c < 0); break;
    case OP_LE: *out = mcs_bool(c <= 0); break;
    case OP_GT: *out = mcs_bool(c > 0); break;
    default: *out = mcs_bool(c >= 0); break;
    }
    return true;
}

/* Inline float paths for the interpreter. They give exactly the result arith() / compare_op()
 * give for two numbers of which at least one is a float (int operands convert the same way),
 * without the call-out and the register save/reload around it. Anything else returns false and
 * takes the generic path. Compiled out (always false) when MCS_VM_COMPACT is set. */
#if defined(__GNUC__)
#define MCS_FORCE_INLINE static inline __attribute__((always_inline))
#else
#define MCS_FORCE_INLINE static inline
#endif
#if MCS_ENABLE_FLOAT
#define FVAL(f) mcs_float(f)
#else
#define FVAL(f) mcs_null()   /* never reached: farith() is constant false */
#endif
#if MCS_ENABLE_FLOAT && !MCS_VM_COMPACT   /* speed layout only: each inline copy costs flash */
MCS_FORCE_INLINE bool fnum_pair(const mcs_value_t* a, const mcs_value_t* b, mcs_float_t* x, mcs_float_t* y) {
    if (a->type == MCS_T_FLOAT) {
        *x = a->as.f;
        if (b->type == MCS_T_FLOAT) *y = b->as.f;
        else if (b->type == MCS_T_INT) *y = (mcs_float_t)b->as.i;
        else return false;
        return true;
    }
    if (a->type == MCS_T_INT && b->type == MCS_T_FLOAT) { *x = (mcs_float_t)a->as.i; *y = b->as.f; return true; }
    return false;
}
MCS_FORCE_INLINE bool farith(int op, mcs_value_t a, mcs_value_t b, mcs_float_t* out) {
    mcs_float_t x, y;
    if (!fnum_pair(&a, &b, &x, &y)) return false;
    switch (op) {
    case OP_ADD: *out = x + y; return true;
    case OP_SUB: *out = x - y; return true;
    case OP_MUL: *out = x * y; return true;
    case OP_DIV: *out = x / y; return true;
    default: return false;
    }
}
MCS_FORCE_INLINE bool fcmp(int op, mcs_value_t a, mcs_value_t b, bool* res) {
    mcs_float_t x, y;
    if (!fnum_pair(&a, &b, &x, &y)) return false;
    switch (op) {   /* NaN compares false (!= true), as in compare_op */
    case OP_EQ: *res = x == y; return true;
    case OP_NE: *res = x != y; return true;
    case OP_LT: *res = x < y; return true;
    case OP_LE: *res = x <= y; return true;
    case OP_GT: *res = x > y; return true;
    case OP_GE: *res = x >= y; return true;
    default: return false;
    }
}
#else
MCS_FORCE_INLINE bool farith(int op, mcs_value_t a, mcs_value_t b, mcs_float_t* out) { (void)op; (void)a; (void)b; (void)out; return false; }
MCS_FORCE_INLINE bool fcmp(int op, mcs_value_t a, mcs_value_t b, bool* res) { (void)op; (void)a; (void)b; (void)res; return false; }
#endif

static bool convert(mcs_vm_t* vm, int kind, mcs_value_t v, mcs_value_t* out) {
    if (v.type == MCS_T_NULL) { *out = v; return true; }
    mcs_int_t i;
    if (v.type == MCS_T_INT || v.type == MCS_T_CHAR) i = v.as.i;
#if MCS_ENABLE_FLOAT
    else if (v.type == MCS_T_FLOAT) {
        if (kind == CV_FLOAT) { *out = v; return true; }
        mcs_float_t f = v.as.f;
        i = f != f ? 0 : (mcs_int_t)f;
    }
#endif
    else if (v.type == MCS_T_BOOL && kind == CV_BOOL) { *out = v; return true; }
    else {
        mcs_throw(vm, EXC_INVCAST, "Cannot convert type '%s' to a number", mcs_type_name(vm, v));
        return false;
    }
    switch (kind) {
    case CV_INT: case CV_UINT: *out = mcs_int(i); return true;
#if MCS_ENABLE_FLOAT
    case CV_FLOAT: *out = mcs_float((mcs_float_t)i); return true;
#else
    case CV_FLOAT: *out = mcs_int(i); return true;
#endif
    case CV_CHAR: *out = mcs_char((uint32_t)i & 0x1FFFFF); return true;
    case CV_BYTE: *out = mcs_int((uint8_t)i); return true;
    case CV_SBYTE: *out = mcs_int((int8_t)i); return true;
    case CV_SHORT: *out = mcs_int((int16_t)i); return true;
    case CV_USHORT: *out = mcs_int((uint16_t)i); return true;
    case CV_BOOL: *out = mcs_bool(i != 0); return true;
    default: *out = v; return true;
    }
}

/* ================================================================ indexing */
static bool check_index(mcs_vm_t* vm, mcs_value_t obj, mcs_value_t idx, uint32_t count, uint32_t* out) {
    if (!is_intlike_v(idx)) { mcs_throw(vm, EXC_ARGUMENT, "Index must be an integer, got '%s'", mcs_type_name(vm, idx)); return false; }
    if (idx.as.i < 0 || (mcs_uint_t)idx.as.i >= count) {
        if (IS_KIND(obj, MCS_O_LIST)) mcs_throw(vm, EXC_ARGRANGE, "Index was out of range. Must be non-negative and less than the size of the collection. (index %ld, count %lu)", (long)idx.as.i, (unsigned long)count);
        else mcs_throw(vm, EXC_INDEX, "Index was outside the bounds of the array. (index %ld, length %lu)", (long)idx.as.i, (unsigned long)count);
        return false;
    }
    *out = (uint32_t)idx.as.i;
    return true;
}

static void key_not_found(mcs_vm_t* vm, mcs_value_t key) {
    mcs_buf_t b; mcs_buf_init(&b, vm);
    if (!IS_KIND(key, MCS_O_INSTANCE)) mcs_value_to_buf(vm, &b, key);
    mcs_throw(vm, EXC_KEYNOTFOUND, "The given key '%s' was not present in the dictionary.", b.data ? b.data : "");
    mcs_buf_free(&b);
}

/* [obj idx] -> [value] */
static int get_index_op(mcs_vm_t* vm) {
    mcs_value_t obj = PEEK(1), idx = PEEK(0);
    uint32_t i;
    if (IS_OBJ(obj)) {
        switch (OBJ_KIND(obj)) {
        case MCS_O_ARRAY: case MCS_O_LIST:
            if (!check_index(vm, obj, idx, AS_LIST(obj)->count, &i)) return CALL_ERR;
            vm->sp--; vm->sp[-1] = AS_LIST(obj)->items[i]; return CALL_DONE;
        case MCS_O_STRING:
            if (!check_index(vm, obj, idx, AS_STRING(obj)->len, &i)) return CALL_ERR;
            vm->sp--; vm->sp[-1] = mcs_char((uint8_t)AS_CSTR(obj)[i]); return CALL_DONE;
        case MCS_O_DICT: {
            mcs_value_t v;
            if (!mcs_dict_get(AS_DICT(obj), idx, &v)) { key_not_found(vm, idx); return CALL_ERR; }
            vm->sp--; vm->sp[-1] = v; return CALL_DONE;
        }
        case MCS_O_INSTANCE: case MCS_O_USERDATA: {
            mcs_value_t m;
            mcs_string_t* nm = mcs_intern_c(vm, "get_Item");
            if (mcs_cls_get(vm, mcs_class_of(vm, obj), MCS_TAB_METHODS, nm, &m)) return call_method(vm, m, 1);
            break;
        }
        default: break;
        }
    }
    if (obj.type == MCS_T_NULL) mcs_throw(vm, EXC_NULLREF, "Object reference not set to an instance of an object.");
    else mcs_throw(vm, EXC_INVOP, "Cannot apply indexing to a value of type '%s'", mcs_type_name(vm, obj));
    return CALL_ERR;
}

/* [obj idx val] -> [val] */
static int set_index_op(mcs_vm_t* vm) {
    mcs_value_t obj = PEEK(2), idx = PEEK(1), val = PEEK(0);
    uint32_t i;
    if (IS_OBJ(obj)) {
        switch (OBJ_KIND(obj)) {
        case MCS_O_ARRAY: case MCS_O_LIST:
            if (!check_index(vm, obj, idx, AS_LIST(obj)->count, &i)) return CALL_ERR;
            AS_LIST(obj)->items[i] = val;
            MCS_LIST_TOUCH(AS_LIST(obj));
            vm->sp -= 2; vm->sp[-1] = val; return CALL_DONE;
        case MCS_O_DICT:
            if (idx.type == MCS_T_NULL) { mcs_throw(vm, EXC_ARGNULL, "Value cannot be null. (Parameter 'key')"); return CALL_ERR; }
            mcs_dict_set(vm, AS_DICT(obj), idx, val);
            vm->sp -= 2; vm->sp[-1] = val; return CALL_DONE;
        case MCS_O_INSTANCE: case MCS_O_USERDATA: {
            mcs_value_t m;
            mcs_string_t* nm = mcs_intern_c(vm, "set_Item");
            if (mcs_cls_get(vm, mcs_class_of(vm, obj), MCS_TAB_METHODS, nm, &m)) return call_method(vm, m, 2);
            break;
        }
        case MCS_O_STRING: mcs_throw(vm, EXC_INVOP, "Strings are immutable; indexer is read only"); return CALL_ERR;
        default: break;
        }
    }
    if (obj.type == MCS_T_NULL) mcs_throw(vm, EXC_NULLREF, "Object reference not set to an instance of an object.");
    else mcs_throw(vm, EXC_INVOP, "Cannot apply indexing to a value of type '%s'", mcs_type_name(vm, obj));
    return CALL_ERR;
}

/* ================================================================ run loop */
static bool unwind(mcs_vm_t* vm, int base_frame) {
    while (vm->handler_count > 0) {
        mcs_handler_t* h = &vm->handlers[vm->handler_count - 1];
        if (h->frame < base_frame) return false;
        vm->handler_count--;
        mcs_value_t* nsp = vm->stack + h->sp;
        close_upvalues(vm, nsp);
        vm->frame_count = h->frame + 1;
        vm->sp = nsp;
        if (!stack_need(vm, (size_t)(vm->sp - vm->stack) + 1)) return false;
        PUSH(vm->exc_value);
        vm->has_exc = false;
        vm->exc_value = mcs_null();
        vm->frames[h->frame].ip = h->ip;
        return true;
    }
    return false;
}

static uint32_t hook_budget(mcs_vm_t* vm) {
    uint32_t n = MCS_HOOK_INTERVAL;
    if (vm->limits.steps) {
        uint32_t left = vm->steps_used < vm->limits.steps ? vm->limits.steps - vm->steps_used : 1;
        if (left < n) n = left;
    }
    return n;
}

/* Called every hook_reload safepoints. Non-zero = abort the run. */
static int hook_tick(mcs_vm_t* vm) {
    vm->steps_used += vm->hook_reload;
    if (vm->abort_req) { vm->abort_reason = vm->abort_hint ? vm->abort_hint : MCS_ABORT_REQUEST; vm->abort_hint = 0; return 1; }
    if (vm->limits.steps && vm->steps_used >= vm->limits.steps) { vm->abort_reason = MCS_ABORT_STEPS; return 1; }
    if (vm->limits.time_ms && vm->cfg.ticks_fn &&
        (uint32_t)(vm->cfg.ticks_fn(vm->cfg.user_data) - vm->run_start) >= vm->limits.time_ms) {
        vm->abort_reason = MCS_ABORT_TIME; return 1;
    }
    vm->hook_counter = vm->hook_reload = hook_budget(vm);
    /* Hooks may invoke nested script callbacks. Reload before calling out so a
     * callback with its own tight loop still reaches safepoints and Stop. */
    if (vm->cfg.hook_fn && vm->cfg.hook_fn(vm, vm->cfg.user_data)) { vm->abort_reason = MCS_ABORT_HOOK; return 1; }
    vm->hook_counter = vm->hook_reload = hook_budget(vm);
    return 0;
}

#if MCS_FIELD_CACHE
static void fcache_put(mcs_vm_t* vm, mcs_function_t* fn, uint32_t k, mcs_class_t* cls, uint32_t slot) {
    if (!fn->fcache) {
        if (vm->cfg.heap_limit && vm->bytes_allocated + fn->const_count * sizeof(mcs_fcache_t) > vm->cfg.heap_limit) return; /* cache is optional */
        fn->fcache = mcs_try_realloc(vm, NULL, 0, fn->const_count * sizeof(mcs_fcache_t));
        if (!fn->fcache) return;
        fn->fcache_n = fn->const_count;
        for (uint32_t i = 0; i < fn->fcache_n; i++) { fn->fcache[i].cls = NULL; fn->fcache[i].u.slot = 0; }
    }
    if (k < fn->fcache_n) { fn->fcache[k].cls = cls; fn->fcache[k].u.slot = slot; }
}
static void mcache_put(mcs_vm_t* vm, mcs_function_t* fn, uint32_t k, mcs_class_t* cls, mcs_obj_t* m) {
    if (fn->fcache && fn->fc_epoch != vm->cls_epoch)   /* classes changed: drop every method entry */
        for (uint32_t i = 0; i < fn->fcache_n; i++) if ((uintptr_t)fn->fcache[i].cls & 1) fn->fcache[i].cls = NULL;
    fcache_put(vm, fn, k, cls, 0);
    if (k < fn->fcache_n && fn->fcache[k].cls == cls) { fn->fcache[k].cls = MCS_FC_METHOD(cls); fn->fcache[k].u.m = m; }
    fn->fc_epoch = vm->cls_epoch;
}
#endif

#if MCS_ENABLE_SUPEROPS
static const uint8_t bx_ops[16] = { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_BAND, OP_BOR, OP_BXOR, OP_SHL, OP_SHR, OP_USHR,
                                    OP_ADD, OP_ADD, OP_ADD, OP_ADD, OP_ADD };
static const uint8_t jx_ops[8] = { OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_GE, OP_GE };
#endif

/* the superinstruction handlers select their operation with a second computed
 * goto; GCC then cannot prove that their operands are set on every path */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
static mcs_result_t run(mcs_vm_t* vm, int base_frame) {
    mcs_frame_t* frame;
    uint8_t* ip;
    mcs_value_t* slots;
    mcs_value_t* consts;
#if MCS_ENABLE_XIP
    const uint16_t* gmap;
#define GSLOT(g) (gmap ? gmap[g] : (g))
#define LOAD_GMAP(f) (gmap = (f)->gmap)
#else
#define GSLOT(g) (g)
#define LOAD_GMAP(f) ((void)0)
#endif
    mcs_value_t a, b, r;
    mcs_float_t fz_;   /* float fast-path result (kept out of r, which is addressable) */
    /* the stack pointer lives in a register inside the loop; vm->sp is only
     * written back (SAVE/SYNC) before anything that may look at the stack */
    mcs_value_t* sp;
    uint16_t fk;
#if MCS_ENABLE_SUPEROPS
    int sop;   /* operation of a superinstruction slow path */
#endif
#undef PUSH
#undef POP
#undef PEEK
#define ENSURE(n) do { if ((size_t)(vm->stack_end - sp) < (size_t)(n)) { SAVE(); CHECKED(stack_need(vm, (size_t)(sp - vm->stack) + (n))); } } while (0)
/* continue after a call-out: leave through the exception path on failure, else reload the registers */
#define CHECKED(ok) do { if (!(ok)) THROWN(); RELOAD(); } while (0)
#define GROW1() do { SAVE(); CHECKED(run_grow(vm)); } while (0)
#define PUSH(v) do { mcs_value_t pushed_ = (v); if (MCS_UNLIKELY(sp == vm->stack_end)) GROW1(); *sp++ = pushed_; } while (0)
/* MCS_VM_COMPACT=1 shares the push tail and the call-entry code between opcodes (smaller Thumb-1
 * code, one indirect jump site). It defaults on only for switch dispatch (profile min); builds with
 * computed goto keep one inlined tail per handler, which is what makes the dispatch fast. */
#if MCS_VM_COMPACT
#define PUSH_DISPATCH(v) do { r = (v); goto push_dispatch; } while (0)
#else
#define PUSH_DISPATCH(v) do { PUSH(v); DISPATCH(); } while (0)
#endif
#define POP() (*--sp)
#define PEEK(n) (sp[-1 - (n)])
#define SYNC() (vm->sp = sp)
    if (vm->run_depth == 0) {
        vm->steps_used = 0;
        /* a budget overrun detected inside a native of the previous run must not leak into this one */
        if (vm->abort_hint) { vm->abort_req = false; vm->abort_hint = 0; }
        if (vm->limits.time_ms && vm->cfg.ticks_fn) vm->run_start = vm->cfg.ticks_fn(vm->cfg.user_data);
        if (!vm->abort_req) vm->hook_counter = vm->hook_reload = hook_budget(vm);
    }
    vm->run_depth++;

#define LOAD() do { frame = &vm->frames[vm->frame_count - 1]; ip = frame->ip; slots = frame->slots; consts = frame->closure->fn->consts; LOAD_GMAP(frame->closure->fn); } while (0)
/* SAVE publishes ip/sp before anything that may run script code or grow the value stack
 * (and so move it). sp, slots and frame are plain locals: they are NOT rebased when the
 * stack or the frame array moves, so every path that continues after such a call must
 * RELOAD() them from the VM. Under MCS_STACK_STRESS SAVE poisons them, so a missing
 * RELOAD() faults in the tests instead of silently using a stale pointer. */
#define RELOAD() do { sp = vm->sp; frame = &vm->frames[vm->frame_count - 1]; slots = frame->slots; } while (0)
#define SAVE_KEEP() do { frame->ip = ip; SYNC(); } while (0)   /* call-out that cannot move the stack (GC) */
#ifdef MCS_STACK_STRESS
#define SAVE() do { frame->ip = ip; SYNC(); sp = (mcs_value_t*)(uintptr_t)8; slots = (mcs_value_t*)(uintptr_t)8; frame = (mcs_frame_t*)(uintptr_t)8; } while (0)
#else
#define SAVE() do { frame->ip = ip; SYNC(); } while (0)
#endif
#define READ8() (*ip++)
#define READ16() (ip += 2, (uint16_t)((ip[-2] << 8) | ip[-1]))
#define KSTR(i) AS_STRING(consts[i])
#define THROWN() goto on_exception
#define CHECKCALL(res) do { int _r = (res); if (_r == CALL_ERR) THROWN(); if (_r == CALL_FRAME) { sp = vm->sp; LOAD(); } else RELOAD(); } while (0)
/* push a frame for closure CL called with ARGC arguments and continue in it,
 * when the call needs no adjustment (exact arity, no params array, room left) */
/* In size-optimized firmware share call setup instead of emitting the same
 * inline fast entry at every call opcode. Speed builds retain the fast entry;
 * both paths use the same limits, frames, language semantics and capabilities. */
#if MCS_VM_COMPACT
#define ENTER_FAST(CL, ARGC) do { (void)(CL); (void)(ARGC); } while (0)
#else
#define ENTER_FAST(CL, ARGC) do { \
        mcs_function_t* fn_ = (CL)->fn; \
        if ((ARGC) == fn_->arity && !(fn_->flags & FN_HAS_PARAMS) && vm->frame_count < vm->frame_cap && \
            (size_t)(vm->stack_end - sp) > fn_->max_slots) { \
            frame = &vm->frames[vm->frame_count++]; if (vm->frame_count > vm->frame_peak) vm->frame_peak = (uint16_t)vm->frame_count; \
            frame->closure = (CL); frame->ip = ip = fn_->code; frame->slots = slots = sp - (ARGC) - 1; frame->argc = (uint8_t)(ARGC); \
            { size_t top_ = (size_t)(slots - vm->stack) + fn_->max_slots; if (top_ > vm->stack_peak) vm->stack_peak = (uint32_t)top_; } \
            consts = fn_->consts; LOAD_GMAP(fn_); \
            DISPATCH(); \
        } \
    } while (0)
#endif
#define GCPOINT() do { if (vm->gc_wanted) { SAVE_KEEP(); mcs_collect(vm); } } while (0)
#define SAFEPOINT() do { \
        if (vm->gc_wanted) { SYNC(); mcs_collect(vm); } \
        if (--vm->hook_counter == 0) { SAVE(); if (hook_tick(vm)) goto on_abort; RELOAD(); if (vm->has_exc) goto on_exception; } \
    } while (0)

#if MCS_COMPUTED_GOTO
    static void* labels[OP_RT_COUNT] = {
#define X(name, len) &&L_##name,
        MCS_OPCODES_RT(X)
#undef X
    };
#define CASE(name) L_##name:
#if MCS_VM_COMPACT
/* Share opcode fetch/dispatch in flash-constrained firmware, rather than
 * repeating its pointer load, increment and indirect branch at every tail.
 * Speed builds retain direct-threaded dispatch. No opcode or check is omitted. */
#define DISPATCH() goto dispatch_next
#define DISPATCH_START() dispatch_next: goto *labels[*ip++];
#else
#define DISPATCH() goto *labels[*ip++]
#define DISPATCH_START() DISPATCH();
#endif
#define DISPATCH_END()
#else
#define CASE(name) case OP_##name:
#define DISPATCH() goto dispatch_top
#define DISPATCH_START() dispatch_top: switch (*ip++) {
#define DISPATCH_END() default: mcs_throw(vm, EXC_SYSTEM, "invalid opcode"); THROWN(); }
#endif

    LOAD(); sp = vm->sp;
    DISPATCH_START()
    CASE(CONST) { uint16_t k = READ16(); PUSH_DISPATCH(consts[k]); }
    CASE(NULL) PUSH_DISPATCH(mcs_null());
    CASE(TRUE) PUSH_DISPATCH(mcs_bool(true));
    CASE(FALSE) PUSH_DISPATCH(mcs_bool(false));
    CASE(INT8) { int8_t v = (int8_t)READ8(); PUSH_DISPATCH(mcs_int(v)); }
    CASE(POP) sp--; DISPATCH();
    CASE(DUP) { a = PEEK(0); PUSH_DISPATCH(a); }
    CASE(DUP2) { a = PEEK(1); b = PEEK(0); PUSH(a); PUSH_DISPATCH(b); }
    CASE(SWAP) { a = PEEK(0); sp[-1] = sp[-2]; sp[-2] = a; DISPATCH(); }
    CASE(ROT) {
        int n = READ8();
        a = PEEK(0);
        memmove(sp - n, sp - n - 1, sizeof(mcs_value_t) * (size_t)n);
        sp[-n - 1] = a;
        DISPATCH();
    }
    CASE(GET_LOCAL) PUSH_DISPATCH(slots[READ8()]);
    CASE(SET_LOCAL) slots[READ8()] = PEEK(0); DISPATCH();
    CASE(GET_UPVAL) PUSH_DISPATCH(*frame->closure->upvalues[READ8()]->location);
    CASE(SET_UPVAL) *frame->closure->upvalues[READ8()]->location = PEEK(0); DISPATCH();
    CASE(GET_GLOBAL) {
        uint16_t s = GSLOT(READ16());
        const mcs_value_t* gv = &vm->globals[s];
        if (gv->type != MCS_T_UNDEF) { PUSH_DISPATCH(*gv); }
        a = *gv;
        if (a.type == MCS_T_UNDEF) {   /* first use of a built-in / registered class */
            SAVE();
            mcs_string_t* gn = vm->global_names[s];
            if (mcs_lazy_resolve(vm, gn->chars, gn->len)) a = vm->globals[s];
            RELOAD();
        }
        if (a.type == MCS_T_UNDEF) { SAVE(); mcs_throw(vm, EXC_MISSINGMEMBER, "The name '%s' does not exist in the current context", vm->global_names[s]->chars); THROWN(); }
        PUSH_DISPATCH(a);
    }
    CASE(SET_GLOBAL) { uint16_t g = READ16(); vm->globals[GSLOT(g)] = PEEK(0); DISPATCH(); }
    CASE(SET_LOCAL_POP) { uint8_t s = READ8(); slots[s] = POP(); DISPATCH(); }
    CASE(SET_GLOBAL_POP) { uint16_t g = READ16(); vm->globals[GSLOT(g)] = POP(); DISPATCH(); }
    CASE(GET_FIELD) {
        fk = READ16();
#if MCS_ENABLE_SUPEROPS
    get_field_k: ;
#endif
        uint16_t k = fk;
        mcs_string_t* nm = KSTR(k);
        a = PEEK(0);
        if (IS_OBJ(a)) {   /* .Length / .Count of the built-in sequences */
            uint8_t ok_ = OBJ_KIND(a);
            if ((ok_ == MCS_O_ARRAY && nm == vm->s_length) || (ok_ == MCS_O_LIST && nm == vm->s_count)) { sp[-1] = mcs_int((mcs_int_t)AS_LIST(a)->count); DISPATCH(); }
            if (ok_ == MCS_O_STRING && nm == vm->s_length) { sp[-1] = mcs_int((mcs_int_t)AS_STRING(a)->len); DISPATCH(); }
        }
        if (IS_KIND(a, MCS_O_INSTANCE)) {
            mcs_instance_t* in = AS_INSTANCE(a);
#if MCS_FIELD_CACHE
            mcs_function_t* cf = frame->closure->fn;
            if (k < cf->fcache_n && cf->fcache[k].cls == in->cls) { sp[-1] = in->fields[cf->fcache[k].u.slot]; DISPATCH(); }
#endif
            mcs_value_t slot;
            if (mcs_table_get_s(&in->cls->fields, nm, &slot)) {
#if MCS_FIELD_CACHE
                fcache_put(vm, cf, k, in->cls, (uint32_t)slot.as.i);
#endif
                sp[-1] = in->fields[slot.as.i]; DISPATCH();
            }
        }
        SAVE();
        CHECKCALL(get_member_op(vm, nm));
        DISPATCH();
    }
    CASE(SET_FIELD) {
        uint16_t k = READ16();
        mcs_string_t* nm = KSTR(k);
        a = PEEK(1);
        if (IS_KIND(a, MCS_O_INSTANCE)) {
            mcs_instance_t* in = AS_INSTANCE(a);
#if MCS_FIELD_CACHE
            mcs_function_t* cf = frame->closure->fn;
            if (k < cf->fcache_n && cf->fcache[k].cls == in->cls) { b = POP(); in->fields[cf->fcache[k].u.slot] = b; sp[-1] = b; DISPATCH(); }
#endif
            mcs_value_t slot;
            if (mcs_table_get_s(&in->cls->fields, nm, &slot)) {
#if MCS_FIELD_CACHE
                fcache_put(vm, cf, k, in->cls, (uint32_t)slot.as.i);
#endif
                b = POP(); in->fields[slot.as.i] = b; sp[-1] = b; DISPATCH();
            }
        }
        SAVE();
        CHECKCALL(set_member_op(vm, nm));
        DISPATCH();
    }
#define IS_SEQ(v) (IS_OBJ(v) && (OBJ_KIND(v) == MCS_O_ARRAY || OBJ_KIND(v) == MCS_O_LIST))
    CASE(GET_INDEX) {
        const mcs_value_t* pa_ = sp - 2;
        if (IS_SEQ(pa_[0]) && pa_[1].type == MCS_T_INT && (mcs_uint_t)pa_[1].as.i < AS_LIST(pa_[0])->count) {
            sp[-2] = AS_LIST(pa_[0])->items[pa_[1].as.i]; sp--; DISPATCH();
        }
        SAVE();
        CHECKCALL(get_index_op(vm));
        DISPATCH();
    }
    CASE(SET_INDEX) {
        const mcs_value_t* pa_ = sp - 3;
        if (IS_SEQ(pa_[0]) && pa_[1].type == MCS_T_INT && (mcs_uint_t)pa_[1].as.i < AS_LIST(pa_[0])->count) {
            AS_LIST(pa_[0])->items[pa_[1].as.i] = sp[-1]; MCS_LIST_TOUCH(AS_LIST(pa_[0])); sp[-3] = sp[-1]; sp -= 2; DISPATCH();
        }
        SAVE();
        CHECKCALL(set_index_op(vm));
        DISPATCH();
    }
#define BINOP(NAME, OPC, EXPR) \
    CASE(NAME) { \
        mcs_value_t* pa_ = sp - 2; \
        if (pa_[0].type == MCS_T_INT && pa_[1].type == MCS_T_INT) { pa_->as.i = (mcs_int_t)(EXPR); sp--; DISPATCH(); } \
        a = PEEK(1); b = PEEK(0); \
        if (farith(OPC, a, b, &fz_)) { sp--; sp[-1] = FVAL(fz_); DISPATCH(); } \
        SAVE(); \
        CHECKED(arith(vm, OPC, a, b, &r)); \
        sp--; sp[-1] = r; DISPATCH(); \
    }
    BINOP(ADD, OP_ADD, (mcs_uint_t)pa_[0].as.i + (mcs_uint_t)pa_[1].as.i)
    BINOP(SUB, OP_SUB, (mcs_uint_t)pa_[0].as.i - (mcs_uint_t)pa_[1].as.i)
    BINOP(MUL, OP_MUL, (mcs_uint_t)pa_[0].as.i * (mcs_uint_t)pa_[1].as.i)
    BINOP(BAND, OP_BAND, pa_[0].as.i & pa_[1].as.i)
    BINOP(BOR, OP_BOR, pa_[0].as.i | pa_[1].as.i)
    BINOP(BXOR, OP_BXOR, pa_[0].as.i ^ pa_[1].as.i)
#undef BINOP
    /* int fast path for / and % (divisor 0 and -1 go to the checked slow path) */
#define DIVOP(NAME, OPC, OPR) \
    CASE(NAME) { \
        mcs_value_t* pa_ = sp - 2; \
        if (pa_[0].type == MCS_T_INT && pa_[1].type == MCS_T_INT && pa_[1].as.i > 0) { pa_->as.i = pa_[0].as.i OPR pa_[1].as.i; sp--; DISPATCH(); } \
        a = PEEK(1); b = PEEK(0); \
        if (farith(OPC, a, b, &fz_)) { sp--; sp[-1] = FVAL(fz_); DISPATCH(); } \
        SAVE(); CHECKED(arith(vm, OPC, a, b, &r)); sp--; sp[-1] = r; DISPATCH(); \
    }
    DIVOP(DIV, OP_DIV, /)
    DIVOP(MOD, OP_MOD, %)
#undef DIVOP
#define SLOWOP(NAME, OPC) \
    CASE(NAME) { a = PEEK(1); b = PEEK(0); SAVE(); CHECKED(arith(vm, OPC, a, b, &r)); sp--; sp[-1] = r; DISPATCH(); }
#define SHIFTOP(NAME, OPC, EXPR) \
    CASE(NAME) { \
        mcs_value_t* pa_ = sp - 2; \
        if (pa_[0].type == MCS_T_INT && pa_[1].type == MCS_T_INT) { \
            mcs_uint_t x_ = (mcs_uint_t)pa_[0].as.i, n_ = (mcs_uint_t)pa_[1].as.i & (mcs_uint_t)(sizeof(mcs_int_t) * 8 - 1); \
            pa_->as.i = (mcs_int_t)(EXPR); sp--; DISPATCH(); \
        } \
        a = PEEK(1); b = PEEK(0); SAVE(); CHECKED(arith(vm, OPC, a, b, &r)); sp--; sp[-1] = r; DISPATCH(); \
    }
    SHIFTOP(SHL, OP_SHL, x_ << n_)
    SHIFTOP(SHR, OP_SHR, ((void)x_, pa_[0].as.i >> n_))
    SHIFTOP(USHR, OP_USHR, x_ >> n_)
#undef SHIFTOP
#undef SLOWOP
    CASE(NEG) {
        a = PEEK(0);
        if (a.type == MCS_T_INT || a.type == MCS_T_CHAR) { sp[-1] = mcs_int((mcs_int_t)(0 - (mcs_uint_t)a.as.i)); DISPATCH(); }
#if MCS_ENABLE_FLOAT
        if (a.type == MCS_T_FLOAT) { sp[-1] = mcs_float(-a.as.f); DISPATCH(); }
#endif
        if (IS_KIND(a, MCS_O_INSTANCE)) {
            mcs_value_t f; mcs_string_t* nm = mcs_intern_c(vm, "op_UnaryNegation");
            if (mcs_table_get_s(&AS_INSTANCE(a)->cls->statics, nm, &f)) {
                SAVE(); CHECKED(mcs_call_internal(vm, f, mcs_null(), 1, &a, &r) == MCS_OK);
                sp[-1] = r; DISPATCH();
            }
        }
        SAVE(); mcs_throw(vm, EXC_INVOP, "Operator '-' cannot be applied to operand of type '%s'", mcs_type_name(vm, a)); THROWN();
    }
    CASE(BNOT) {
        a = PEEK(0);
        if (a.type == MCS_T_INT || a.type == MCS_T_CHAR) { sp[-1] = mcs_int(~a.as.i); DISPATCH(); }
        SAVE(); mcs_throw(vm, EXC_INVOP, "Operator '~' cannot be applied to operand of type '%s'", mcs_type_name(vm, a)); THROWN();
    }
    CASE(NOT) sp[-1] = mcs_bool(!mcs_truthy(PEEK(0))); DISPATCH();
#define CMPOP(NAME, OPC, CMP) \
    CASE(NAME) { \
        mcs_value_t* pa_ = sp - 2; \
        if (pa_[0].type == MCS_T_INT && pa_[1].type == MCS_T_INT) { *pa_ = mcs_bool(pa_[0].as.i CMP pa_[1].as.i); sp--; DISPATCH(); } \
        a = PEEK(1); b = PEEK(0); \
        { bool fr_; if (fcmp(OPC, a, b, &fr_)) { sp--; sp[-1] = mcs_bool(fr_); DISPATCH(); } } \
        SAVE(); \
        CHECKED(compare_op(vm, OPC, a, b, &r)); \
        sp--; sp[-1] = r; DISPATCH(); \
    }
    CMPOP(EQ, OP_EQ, ==)
    CMPOP(NE, OP_NE, !=)
    CMPOP(LT, OP_LT, <)
    CMPOP(LE, OP_LE, <=)
    CMPOP(GT, OP_GT, >)
    CMPOP(GE, OP_GE, >=)
#undef CMPOP
    /* fused compare-and-branch: jump when !(a CMP b); operands stay rooted on the
     * stack while a user-defined operator may run */
#define JCMP(NAME, OPC, CMP) \
    CASE(NAME) { \
        uint16_t o = READ16(); \
        const mcs_value_t* pa_ = sp - 2; \
        if (pa_[0].type == MCS_T_INT && pa_[1].type == MCS_T_INT) { sp -= 2; if (!(pa_[0].as.i CMP pa_[1].as.i)) ip += o; DISPATCH(); } \
        a = PEEK(1); b = PEEK(0); \
        { bool fr_; if (fcmp(OPC, a, b, &fr_)) { sp -= 2; if (!fr_) ip += o; DISPATCH(); } } \
        SAVE(); \
        CHECKED(compare_op(vm, OPC, a, b, &r)); \
        sp -= 2; if (!mcs_truthy(r)) ip += o; DISPATCH(); \
    }
    JCMP(JF_EQ, OP_EQ, ==)
    JCMP(JF_NE, OP_NE, !=)
    JCMP(JF_LT, OP_LT, <)
    JCMP(JF_LE, OP_LE, <=)
    JCMP(JF_GT, OP_GT, >)
    JCMP(JF_GE, OP_GE, >=)
#undef JCMP
#if MCS_ENABLE_SUPEROPS
    /* ---- optimizer superinstructions (src/mcs_opt.c, layout in mcs_internal.h).
     * Operands are read in place (no value copies). The hot int forms have one
     * opcode per operation and only an int fast path inline; anything else
     * (floats, strings, operator overloads, division by <= 0) re-decodes the
     * operands in a shared slow path that calls arith()/compare_op(), with the
     * operands still on the stack (a nested call may collect garbage). The
     * generic forms select their operation with a switch (a computed goto here
     * would make every local live across the whole dispatch loop and spill it). */
#define K16(p) ((uint16_t)(((p)[0] << 8) | (p)[1]))
#define IBITS ((mcs_uint_t)(sizeof(mcs_int_t) * 8 - 1))
    /* int result of x <op> y (E) and when the fast path applies (G) */
#define BXE_ADD(x, y) (mcs_int_t)((mcs_uint_t)(x) + (mcs_uint_t)(y))
#define BXE_SUB(x, y) (mcs_int_t)((mcs_uint_t)(x) - (mcs_uint_t)(y))
#define BXE_MUL(x, y) (mcs_int_t)((mcs_uint_t)(x) * (mcs_uint_t)(y))
#define BXE_DIV(x, y) ((x) / (y))
#define BXE_MOD(x, y) ((x) % (y))
#define BXE_BAND(x, y) ((x) & (y))
#define BXE_BOR(x, y) ((x) | (y))
#define BXE_BXOR(x, y) ((x) ^ (y))
#define BXE_SHL(x, y) (mcs_int_t)((mcs_uint_t)(x) << ((mcs_uint_t)(y) & IBITS))
#define BXE_SHR(x, y) ((x) >> ((mcs_uint_t)(y) & IBITS))
#define BXE_USHR(x, y) (mcs_int_t)((mcs_uint_t)(x) >> ((mcs_uint_t)(y) & IBITS))
#define BXG_ADD(y) 1
#define BXG_SUB(y) 1
#define BXG_MUL(y) 1
#define BXG_DIV(y) ((y) > 0)
#define BXG_MOD(y) ((y) > 0)
#define BXG_BAND(y) 1
#define BXG_BOR(y) 1
#define BXG_BXOR(y) 1
#define BXG_SHL(y) 1
#define BXG_SHR(y) 1
#define BXG_USHR(y) 1
#define BX_EACH(M) M(ADD) M(SUB) M(MUL) M(DIV) M(MOD) M(BAND) M(BOR) M(BXOR) M(SHL) M(SHR) M(USHR)
#define JX_EACH(M) M(EQ, ==) M(NE, !=) M(LT, <) M(LE, <=) M(GT, >) M(GE, >=)
    /* LI_<op> a i: push slots[a] <op> i */
#define LI_FORM(O) \
    CASE(LI_##O) { \
        const mcs_value_t* pa_ = &slots[ip[0]]; mcs_int_t y_ = (int8_t)ip[1]; \
        if (pa_->type == MCS_T_INT && BXG_##O(y_)) { ip += 2; PUSH_DISPATCH(mcs_int(BXE_##O(pa_->as.i, y_))); } \
        sop = OP_##O; goto li_slow; \
    }
    BX_EACH(LI_FORM)
    li_slow: {
        const mcs_value_t* pa_ = &slots[ip[0]];
        b = mcs_int((int8_t)ip[1]); ip += 2;
        if (farith(sop, *pa_, b, &fz_)) PUSH_DISPATCH(FVAL(fz_));
        SAVE();
        CHECKED(arith(vm, sop, *pa_, b, &r));
        PUSH_DISPATCH(r);
    }
    /* SI_<op> i: top = top <op> i */
#define SI_FORM(O) \
    CASE(SI_##O) { \
        mcs_value_t* pa_ = sp - 1; mcs_int_t y_ = (int8_t)ip[0]; \
        if (pa_->type == MCS_T_INT && BXG_##O(y_)) { pa_->as.i = BXE_##O(pa_->as.i, y_); ip++; DISPATCH(); } \
        sop = OP_##O; goto si_slow; \
    }
    BX_EACH(SI_FORM)
    si_slow: {
        a = sp[-1]; b = mcs_int((int8_t)ip[0]); ip++;
        if (farith(sop, a, b, &fz_)) { sp[-1] = FVAL(fz_); DISPATCH(); }
        SAVE();
        CHECKED(arith(vm, sop, a, b, &r));
        sp[-1] = r; DISPATCH();
    }
    /* ACC_ADD / ACC_SUB d: slots[d] = slots[d] <op> pop */
    CASE(ACC_ADD) {
        mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pb_ = sp - 1;
        if (pa_->type == MCS_T_INT && pb_->type == MCS_T_INT) { pa_->as.i = BXE_ADD(pa_->as.i, pb_->as.i); sp--; ip++; DISPATCH(); }
        sop = OP_ADD; goto acc_slow;
    }
    CASE(ACC_SUB) {
        mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pb_ = sp - 1;
        if (pa_->type == MCS_T_INT && pb_->type == MCS_T_INT) { pa_->as.i = BXE_SUB(pa_->as.i, pb_->as.i); sp--; ip++; DISPATCH(); }
        sop = OP_SUB; goto acc_slow;
    }
    CASE(ACC) { sop = bx_ops[ip[0] & 15]; ip++; goto acc_slow; }
    acc_slow: {
        uint8_t d_ = ip[0]; ip++; a = slots[d_]; b = sp[-1];
        if (farith(sop, a, b, &fz_)) { slots[d_] = FVAL(fz_); sp--; DISPATCH(); }
        SAVE();
        CHECKED(arith(vm, sop, a, b, &r));
        slots[d_] = r; sp--; DISPATCH();
    }
    /* JFLI_<c> a i o16: jump forward unless slots[a] <c> i;  JBLI_<c>: jump back if true */
#define JFLI_FORM(C, CMP) \
    CASE(JFLI_##C) { \
        const mcs_value_t* pa_ = &slots[ip[0]]; \
        if (pa_->type == MCS_T_INT) { ip += (pa_->as.i CMP (int8_t)ip[1]) ? 4 : 4 + K16(ip + 2); DISPATCH(); } \
        sop = OP_##C; goto jfli_slow; \
    }
    JX_EACH(JFLI_FORM)
    jfli_slow: {
        const mcs_value_t* pa_ = &slots[ip[0]];
        b = mcs_int((int8_t)ip[1]); uint16_t o_ = K16(ip + 2); ip += 4;
        { bool fr_; if (fcmp(sop, *pa_, b, &fr_)) { if (!fr_) ip += o_; DISPATCH(); } }
        SAVE();
        CHECKED(compare_op(vm, sop, *pa_, b, &r));
        if (!mcs_truthy(r)) ip += o_;
        DISPATCH();
    }
#define JBLI_FORM(C, CMP) \
    CASE(JBLI_##C) { \
        const mcs_value_t* pa_ = &slots[ip[0]]; \
        if (pa_->type == MCS_T_INT) { \
            if (pa_->as.i CMP (int8_t)ip[1]) { ip = ip + 4 - K16(ip + 2); SAFEPOINT(); } else ip += 4; \
            DISPATCH(); \
        } \
        sop = OP_##C; goto jbli_slow; \
    }
    JX_EACH(JBLI_FORM)
    jbli_slow: {
        const mcs_value_t* pa_ = &slots[ip[0]];
        b = mcs_int((int8_t)ip[1]); uint16_t o_ = K16(ip + 2); ip += 4;
        { bool fr_; if (fcmp(sop, *pa_, b, &fr_)) { if (fr_) { ip -= o_; SAFEPOINT(); } DISPATCH(); } }
        SAVE();
        CHECKED(compare_op(vm, sop, *pa_, b, &r));
        if (mcs_truthy(r)) { ip -= o_; SAFEPOINT(); }
        DISPATCH();
    }
    /* JFSI_<c> i o16: pop x; jump forward unless x <c> i */
#define JFSI_FORM(C, CMP) \
    CASE(JFSI_##C) { \
        const mcs_value_t* pa_ = sp - 1; \
        if (pa_->type == MCS_T_INT) { sp--; ip += (pa_->as.i CMP (int8_t)ip[0]) ? 3 : 3 + K16(ip + 1); DISPATCH(); } \
        sop = OP_##C; goto jfsi_slow; \
    }
    JX_EACH(JFSI_FORM)
    jfsi_slow: {
        a = sp[-1]; b = mcs_int((int8_t)ip[0]); uint16_t o_ = K16(ip + 1); ip += 3;
        { bool fr_; if (fcmp(sop, a, b, &fr_)) { sp--; if (!fr_) ip += o_; DISPATCH(); } }
        SAVE();
        CHECKED(compare_op(vm, sop, a, b, &r));
        sp--;
        if (!mcs_truthy(r)) ip += o_;
        DISPATCH();
    }
    /* JFLL_<c> a b o16 / JBLL_<c> a b o16: local <c> local */
#define JFLL_FORM(C, CMP) \
    CASE(JFLL_##C) { \
        const mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pb_ = &slots[ip[1]]; \
        if (pa_->type == MCS_T_INT && pb_->type == MCS_T_INT) { ip += (pa_->as.i CMP pb_->as.i) ? 4 : 4 + K16(ip + 2); DISPATCH(); } \
        sop = OP_##C; goto jfll_slow; \
    }
    JX_EACH(JFLL_FORM)
    jfll_slow: {
        const mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pb_ = &slots[ip[1]];
        uint16_t o_ = K16(ip + 2); ip += 4;
        { bool fr_; if (fcmp(sop, *pa_, *pb_, &fr_)) { if (!fr_) ip += o_; DISPATCH(); } }
        SAVE();
        CHECKED(compare_op(vm, sop, *pa_, *pb_, &r));
        if (!mcs_truthy(r)) ip += o_;
        DISPATCH();
    }
#define JBLL_FORM(C, CMP) \
    CASE(JBLL_##C) { \
        const mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pb_ = &slots[ip[1]]; \
        if (pa_->type == MCS_T_INT && pb_->type == MCS_T_INT) { \
            if (pa_->as.i CMP pb_->as.i) { ip = ip + 4 - K16(ip + 2); SAFEPOINT(); } else ip += 4; \
            DISPATCH(); \
        } \
        sop = OP_##C; goto jbll_slow; \
    }
    JX_EACH(JBLL_FORM)
    jbll_slow: {
        const mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pb_ = &slots[ip[1]];
        uint16_t o_ = K16(ip + 2); ip += 4;
        { bool fr_; if (fcmp(sop, *pa_, *pb_, &fr_)) { if (fr_) { ip -= o_; SAFEPOINT(); } DISPATCH(); } }
        SAVE();
        CHECKED(compare_op(vm, sop, *pa_, *pb_, &r));
        if (mcs_truthy(r)) { ip -= o_; SAFEPOINT(); }
        DISPATCH();
    }
#undef LI_FORM
#undef SI_FORM
#undef JFLI_FORM
#undef JBLI_FORM
#undef JFSI_FORM
#undef JFLL_FORM
#undef JBLL_FORM
    /* ---- generic forms: operation byte first */
#define BX_SELECT(F, OPB) switch ((OPB) & 15) { case BX_ADD: goto F##_add; case BX_SUB: goto F##_sub; case BX_MUL: goto F##_mul; \
        case BX_DIV: goto F##_div; case BX_MOD: goto F##_mod; case BX_BAND: goto F##_band; case BX_BOR: goto F##_bor; \
        case BX_BXOR: goto F##_bxor; case BX_SHL: goto F##_shl; case BX_SHR: goto F##_shr; case BX_USHR: goto F##_ushr; default: goto F##_slow; }
#define JX_SELECT(F, CB) switch ((CB) & 7) { case JX_EQ: goto F##_eq; case JX_NE: goto F##_ne; case JX_LT: goto F##_lt; \
        case JX_LE: goto F##_le; case JX_GT: goto F##_gt; default: goto F##_ge; }
    /* F: name, LEN: instruction length, PA/PB: operand pointers, PRE: operand
     * decoding, PUT(v): store an mcs_int_t result, PUTV(v): store a value */
#define BINFORM(F, LEN, PRE, PA, PB, PUT, PUTV) \
    CASE(F) { \
        PRE; \
        const mcs_value_t* pa_ = (PA); const mcs_value_t* pb_ = (PB); \
        mcs_int_t x_, y_; mcs_uint_t z_; \
        if (pa_->type != MCS_T_INT || pb_->type != MCS_T_INT) goto F##_slow; \
        x_ = pa_->as.i; y_ = pb_->as.i; \
        BX_SELECT(F, op_) \
        F##_add: z_ = (mcs_uint_t)x_ + (mcs_uint_t)y_; goto F##_int; \
        F##_sub: z_ = (mcs_uint_t)x_ - (mcs_uint_t)y_; goto F##_int; \
        F##_mul: z_ = (mcs_uint_t)x_ * (mcs_uint_t)y_; goto F##_int; \
        F##_div: if (y_ <= 0) goto F##_slow; z_ = (mcs_uint_t)(x_ / y_); goto F##_int; \
        F##_mod: if (y_ <= 0) goto F##_slow; z_ = (mcs_uint_t)(x_ % y_); goto F##_int; \
        F##_band: z_ = (mcs_uint_t)(x_ & y_); goto F##_int; \
        F##_bor: z_ = (mcs_uint_t)(x_ | y_); goto F##_int; \
        F##_bxor: z_ = (mcs_uint_t)(x_ ^ y_); goto F##_int; \
        F##_shl: z_ = (mcs_uint_t)x_ << ((mcs_uint_t)y_ & IBITS); goto F##_int; \
        F##_shr: z_ = (mcs_uint_t)(x_ >> ((mcs_uint_t)y_ & IBITS)); goto F##_int; \
        F##_ushr: z_ = (mcs_uint_t)x_ >> ((mcs_uint_t)y_ & IBITS); \
        F##_int: ip += LEN; PUT((mcs_int_t)z_); DISPATCH(); \
        F##_slow: \
        ip += LEN; \
        if (farith(bx_ops[op_ & 15], *pa_, *pb_, &fz_)) { PUTV(FVAL(fz_)); DISPATCH(); } \
        SAVE(); \
        CHECKED(arith(vm, bx_ops[op_ & 15], *pa_, *pb_, &r)); \
        PUTV(r); DISPATCH(); \
    }
#define PUT_PUSH(v) PUSH_DISPATCH(mcs_int(v))
#define PUTV_PUSH(v) PUSH_DISPATCH(v)
#define PUT_TOP(v) do { sp[-1].type = MCS_T_INT; sp[-1].as.i = (v); } while (0)
#define PUTV_TOP(v) (sp[-1] = (v))
#define PUT_SLOT(v) do { slots[d_].type = MCS_T_INT; slots[d_].as.i = (v); } while (0)
#define PUTV_SLOT(v) (slots[d_] = (v))
    BINFORM(BIN_LL, 3, uint8_t op_ = ip[0], &slots[ip[1]], &slots[ip[2]], PUT_PUSH, PUTV_PUSH)
    BINFORM(BIN_LK, 4, uint8_t op_ = ip[0], &slots[ip[1]], &consts[K16(ip + 2)], PUT_PUSH, PUTV_PUSH)
    BINFORM(BIN_SL, 2, uint8_t op_ = ip[0], sp - 1, &slots[ip[1]], PUT_TOP, PUTV_TOP)
    BINFORM(BIN_SK, 3, uint8_t op_ = ip[0], sp - 1, &consts[K16(ip + 1)], PUT_TOP, PUTV_TOP)
    BINFORM(BIN_LLS, 4, uint8_t op_ = ip[0]; uint8_t d_ = ip[3], &slots[ip[1]], &slots[ip[2]], PUT_SLOT, PUTV_SLOT)
    BINFORM(BIN_LKS, 5, uint8_t op_ = ip[0]; uint8_t d_ = ip[4], &slots[ip[1]], &consts[K16(ip + 2)], PUT_SLOT, PUTV_SLOT)
    CASE(BIN_LIS) {   /* slots[d] = slots[a] <op> i */
        uint8_t d_ = ip[3];
        a = slots[ip[1]]; b = mcs_int((int8_t)ip[2]); sop = bx_ops[ip[0] & 15];
        ip += 4;
        if (a.type == MCS_T_INT) {
            mcs_int_t x_ = a.as.i, y_ = b.as.i;
            switch (sop) {
            case OP_ADD: slots[d_] = mcs_int(BXE_ADD(x_, y_)); DISPATCH();
            case OP_SUB: slots[d_] = mcs_int(BXE_SUB(x_, y_)); DISPATCH();
            case OP_MUL: slots[d_] = mcs_int(BXE_MUL(x_, y_)); DISPATCH();
            case OP_BAND: slots[d_] = mcs_int(BXE_BAND(x_, y_)); DISPATCH();
            default: break;
            }
        }
        if (farith(sop, a, b, &fz_)) { slots[d_] = FVAL(fz_); DISPATCH(); }
        SAVE();
        CHECKED(arith(vm, sop, a, b, &r));
        slots[d_] = r; DISPATCH();
    }
    /* compare-and-branch: POPN values popped, BACK = jump backwards when true */
#define JFORM(F, LEN, OFF, PA, PB, POPN, BACK) \
    CASE(F) { \
        uint8_t c_ = ip[0]; \
        const mcs_value_t* pa_ = (PA); const mcs_value_t* pb_ = (PB); \
        uint16_t o_ = K16(ip + (OFF)); \
        mcs_int_t x_, y_; bool t_; \
        ip += LEN; \
        if (pa_->type != MCS_T_INT || pb_->type != MCS_T_INT) goto F##_slow; \
        x_ = pa_->as.i; y_ = pb_->as.i; \
        JX_SELECT(F, c_) \
        F##_eq: t_ = x_ == y_; goto F##_done; \
        F##_ne: t_ = x_ != y_; goto F##_done; \
        F##_lt: t_ = x_ < y_; goto F##_done; \
        F##_le: t_ = x_ <= y_; goto F##_done; \
        F##_gt: t_ = x_ > y_; goto F##_done; \
        F##_ge: t_ = x_ >= y_; goto F##_done; \
        F##_slow: \
        { bool fr_; if (fcmp(jx_ops[c_ & 7], *pa_, *pb_, &fr_)) { t_ = fr_; goto F##_done; } } \
        SAVE(); \
        CHECKED(compare_op(vm, jx_ops[c_ & 7], *pa_, *pb_, &r)); \
        t_ = mcs_truthy(r); \
        F##_done: \
        sp -= (POPN); \
        if (BACK) { if (t_) { ip -= o_; SAFEPOINT(); } } \
        else if (!t_) ip += o_; \
        DISPATCH(); \
    }
    JFORM(JF_LK, 6, 4, &slots[ip[1]], &consts[K16(ip + 2)], 0, 0)
    JFORM(JF_SL, 4, 2, sp - 1, &slots[ip[1]], 1, 0)
    JFORM(JF_SK, 5, 3, sp - 1, &consts[K16(ip + 1)], 1, 0)
    JFORM(JB_LK, 6, 4, &slots[ip[1]], &consts[K16(ip + 2)], 0, 1)
#undef BINFORM
#undef JFORM
#undef BX_SELECT
#undef JX_SELECT
#undef PUT_PUSH
#undef PUTV_PUSH
#undef PUT_TOP
#undef PUTV_TOP
#undef PUT_SLOT
#undef PUTV_SLOT
    CASE(GET_FIELD_L) {
        uint8_t s = READ8();
        fk = READ16();
        PUSH(slots[s]);
        goto get_field_k;
    }
    CASE(RETURN_LOCAL) { r = slots[READ8()]; goto do_return; }
    CASE(GET_INDEX_LL) {
        ENSURE(2);
        const mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pi_ = &slots[ip[1]];
        if (IS_SEQ(*pa_) && pi_->type == MCS_T_INT && (mcs_uint_t)pi_->as.i < AS_LIST(*pa_)->count) {
            ip += 2; PUSH_DISPATCH(AS_LIST(*pa_)->items[pi_->as.i]);
        }
        sp[0] = *pa_; sp[1] = *pi_; sp += 2; if ((size_t)(sp - vm->stack) > vm->stack_peak) vm->stack_peak = (uint32_t)(sp - vm->stack); ip += 2;
        SAVE();
        CHECKCALL(get_index_op(vm));
        DISPATCH();
    }
    CASE(SET_INDEX_LL) {
        ENSURE(2);
        const mcs_value_t* pa_ = &slots[ip[0]]; const mcs_value_t* pi_ = &slots[ip[1]];
        if (IS_SEQ(*pa_) && pi_->type == MCS_T_INT && (mcs_uint_t)pi_->as.i < AS_LIST(*pa_)->count) {
            AS_LIST(*pa_)->items[pi_->as.i] = sp[-1]; MCS_LIST_TOUCH(AS_LIST(*pa_)); sp--; ip += 2; DISPATCH();
        }
        b = sp[-1]; sp[-1] = *pa_; sp[0] = *pi_; sp[1] = b; sp += 2; if ((size_t)(sp - vm->stack) > vm->stack_peak) vm->stack_peak = (uint32_t)(sp - vm->stack); ip += 2;
        SAVE();
        CHECKED(index_set_stmt(vm));
        DISPATCH();
    }
    CASE(SETF_L) {
        uint8_t s_ = ip[0]; uint16_t k = K16(ip + 1);
        ip += 3;
        const mcs_value_t* ov = &slots[s_];
        if (IS_KIND(*ov, MCS_O_INSTANCE)) {
            mcs_instance_t* in = AS_INSTANCE(*ov);
#if MCS_FIELD_CACHE
            mcs_function_t* cf = frame->closure->fn;
            if (k < cf->fcache_n && cf->fcache[k].cls == in->cls) { in->fields[cf->fcache[k].u.slot] = sp[-1]; sp--; DISPATCH(); }
#endif
            mcs_value_t slot;
            if (mcs_table_get_s(&in->cls->fields, KSTR(k), &slot)) {
#if MCS_FIELD_CACHE
                fcache_put(vm, cf, k, in->cls, (uint32_t)slot.as.i);
#endif
                in->fields[slot.as.i] = sp[-1]; sp--; DISPATCH();
            }
        }
        a = *ov;
        SAVE();
        CHECKED(setf_slow(vm, a, KSTR(k)));
        DISPATCH();
    }
#endif
    CASE(INC_LOCAL) {
        uint8_t s = READ8(); int8_t d = (int8_t)READ8();
        if (slots[s].type == MCS_T_INT) { slots[s].as.i = (mcs_int_t)((mcs_uint_t)slots[s].as.i + (mcs_uint_t)(mcs_int_t)d); DISPATCH(); }
        a = slots[s];
#if MCS_ENABLE_FLOAT
        if (a.type == MCS_T_FLOAT) { slots[s].as.f += (mcs_float_t)d; DISPATCH(); }
#endif
        if (a.type == MCS_T_CHAR) { slots[s].as.i += d; DISPATCH(); }
        SAVE();
        CHECKED(arith(vm, OP_ADD, a, mcs_int(d), &r));
        slots[s] = r;
        DISPATCH();
    }
    CASE(JUMP) { uint16_t o = READ16(); ip += o; DISPATCH(); }
    CASE(JUMP_IF_FALSE) { uint16_t o = READ16(); a = POP(); if (!mcs_truthy(a)) ip += o; DISPATCH(); }
    CASE(JUMP_IF_TRUE) { uint16_t o = READ16(); a = POP(); if (mcs_truthy(a)) ip += o; DISPATCH(); }
    CASE(JUMP_IF_FALSE_KEEP) { uint16_t o = READ16(); if (!mcs_truthy(PEEK(0))) ip += o; DISPATCH(); }
    CASE(JUMP_IF_TRUE_KEEP) { uint16_t o = READ16(); if (mcs_truthy(PEEK(0))) ip += o; DISPATCH(); }
    CASE(JUMP_IF_NULL_KEEP) { uint16_t o = READ16(); if (PEEK(0).type == MCS_T_NULL) ip += o; DISPATCH(); }
    CASE(JUMP_IF_NOT_NULL_KEEP) { uint16_t o = READ16(); if (PEEK(0).type != MCS_T_NULL) ip += o; DISPATCH(); }
    CASE(LOOP) { uint16_t o = READ16(); ip -= o; SAFEPOINT(); DISPATCH(); }
    CASE(ARGC_JUMP) { uint8_t n = READ8(); uint16_t o = READ16(); if (frame->argc >= n) ip += o; DISPATCH(); }
    CASE(CALL) {
        int argc = READ8();
        frame->ip = ip;
        SAFEPOINT();
        const mcs_value_t* cv = sp - 1 - argc;
        if (IS_KIND(*cv, MCS_O_CLOSURE)) { mcs_closure_t* cl = AS_CLOSURE(*cv); ENTER_FAST(cl, argc); }
#if MCS_FIELD_CACHE
        else if (IS_KIND(*cv, MCS_O_CLASS) && AS_CLASS(*cv)->ctor_cl && AS_CLASS(*cv)->ctor_epoch == vm->cls_epoch) {
            /* `new C(...)` of a script class whose constructor was resolved before */
            mcs_class_t* cls = AS_CLASS(*cv);
            SYNC();
            mcs_instance_t* in = mcs_new_instance(vm, cls);
            sp[-argc - 1] = OBJ_VAL(in);
            mcs_closure_t* cl = cls->ctor_cl;
            ENTER_FAST(cl, argc);
            CHECKCALL(call_closure(vm, cl, argc));
            DISPATCH();
        }
#endif
        SYNC();
        a = *cv;
        CHECKCALL(call_value(vm, a, argc));
        DISPATCH();
    }
    CASE(INVOKE) {
        uint16_t k = READ16();
        int argc = READ8();
        frame->ip = ip;
        SAFEPOINT();
        const mcs_value_t* rv = sp - 1 - argc;
        mcs_string_t* nm = KSTR(k);
#if MCS_FIELD_CACHE
        {
            /* method inline cache: receiver class -> closure / native, per name constant */
            bool is_inst = IS_KIND(*rv, MCS_O_INSTANCE);
            mcs_class_t* ck = is_inst ? AS_INSTANCE(*rv)->cls : IS_KIND(*rv, MCS_O_CLASS) ? NULL : mcs_class_of(vm, *rv);
            if (ck) {
                mcs_function_t* cf = frame->closure->fn;
                mcs_obj_t* mo = NULL;
                if (k < cf->fcache_n && cf->fcache[k].cls == MCS_FC_METHOD(ck) && cf->fc_epoch == vm->cls_epoch) mo = cf->fcache[k].u.m;
                else {
                    mcs_value_t m;
                    SYNC();
                    if (!(is_inst && mcs_table_get_s(&ck->fields, nm, NULL)) && mcs_cls_get(vm, ck, MCS_TAB_METHODS, nm, &m) &&
                        (IS_KIND(m, MCS_O_CLOSURE) || IS_KIND(m, MCS_O_NATIVE))) {
                        mo = AS_OBJ(m);
                        mcache_put(vm, cf, k, ck, mo);
                    }
                }
                if (mo) {
                    if (mo->kind == MCS_O_CLOSURE) {
                        mcs_closure_t* cl = (mcs_closure_t*)mo;
                        ENTER_FAST(cl, argc);
                        SYNC();
                        CHECKCALL(call_closure(vm, cl, argc));
                    } else {
                        SYNC();
                        CHECKCALL(call_native(vm, (mcs_native_t*)mo, *rv, argc));
                    }
                    DISPATCH();
                }
            }
        }
#else
        if (IS_KIND(*rv, MCS_O_INSTANCE)) {
            mcs_value_t m;
            mcs_instance_t* in = AS_INSTANCE(*rv);
            SYNC();
            if (!mcs_table_get_s(&in->cls->fields, nm, NULL) && mcs_cls_get(vm, in->cls, MCS_TAB_METHODS, nm, &m) && IS_KIND(m, MCS_O_CLOSURE)) {
                CHECKCALL(call_closure(vm, AS_CLOSURE(m), argc));
                DISPATCH();
            }
        }
#endif
        SYNC();
        CHECKCALL(invoke_op(vm, nm, argc));
        DISPATCH();
    }
    CASE(SUPER_INVOKE) {
        mcs_string_t* nm = KSTR(READ16());
        int argc = READ8();
        a = POP();
        SAVE();
        mcs_value_t m;
        if (!IS_KIND(a, MCS_O_CLASS)) { mcs_throw(vm, EXC_INVOP, "base class is not defined"); THROWN(); }
        /* mcs_cls_get also materializes lazily registered native members
         * (e.g. Exception's .ctor when a script class calls base(msg)) */
        if (!mcs_cls_get(vm, AS_CLASS(a), MCS_TAB_METHODS, nm, &m)) {
            if ((nm == vm->s_ctor || nm == vm->s_init) && argc == 0) { RELOAD(); DISPATCH(); }
            missing_member(vm, PEEK(argc), nm);
            THROWN();
        }
        CHECKCALL(call_method(vm, m, argc));
        DISPATCH();
    }
    CASE(CLOSURE) { GCPOINT();
        mcs_function_t* fn = AS_FUNCTION(consts[READ16()]);
        mcs_closure_t* cl = mcs_new_closure(vm, fn);
        PUSH(OBJ_VAL(cl));
        for (uint32_t i = 0; i < cl->upvalue_count; i++) {
            uint8_t is_local = READ8(), index = READ8();
            cl->upvalues[i] = is_local ? capture_upvalue(vm, slots + index) : frame->closure->upvalues[index];
        }
        DISPATCH();
    }
    CASE(CLOSE_UPVAL) close_upvalues(vm, sp - 1); sp--; DISPATCH();
    CASE(RETURN) {
        r = POP();
    do_return:
        while (vm->handler_count > 0 && vm->handlers[vm->handler_count - 1].frame >= vm->frame_count - 1) vm->handler_count--;
        if (vm->open_upvalues && vm->open_upvalues->location >= slots) close_upvalues(vm, slots);
        vm->frame_count--;
        *slots = r;
        sp = slots + 1;
        if (vm->frame_count <= base_frame) { SYNC(); vm->run_depth--; return MCS_OK; }
        LOAD();
        DISPATCH();
    }
    CASE(RETURN_NULL) { r = mcs_null(); goto do_return; }
    CASE(CLASS) {
        mcs_string_t* nm = KSTR(READ16());
        uint8_t flags = READ8();
        mcs_class_t* cls = mcs_new_class(vm, nm, flags & 2 ? CLS_INTERFACE : flags & 1 ? CLS_STATIC : CLS_SCRIPT);
        PUSH(OBJ_VAL(cls));
        if (!(flags & 2)) mcs_class_inherit(vm, cls, MCS_CLS(vm, object));
        DISPATCH();
    }
    CASE(INHERIT) {
        a = PEEK(1); b = PEEK(0);
        if (!IS_KIND(b, MCS_O_CLASS) || AS_CLASS(b)->ckind == CLS_STATIC) {
            SAVE(); mcs_throw(vm, EXC_INVOP, "'%s' cannot be used as a base class", b.type == MCS_T_UNDEF ? "undefined" : mcs_type_name(vm, b)); THROWN();
        }
        mcs_class_inherit(vm, AS_CLASS(a), AS_CLASS(b));
        sp--;
        DISPATCH();
    }
    CASE(IMPLEMENTS) { mcs_string_t* nm = KSTR(READ16()); mcs_table_set(vm, &AS_CLASS(PEEK(0))->ifaces, OBJ_VAL(nm), mcs_bool(true)); DISPATCH(); }
    CASE(FIELD) {
        mcs_string_t* nm = KSTR(READ16());
        uint16_t k = READ16();
        mcs_class_add_field(vm, AS_CLASS(PEEK(0)), nm, k == 0xFFFF ? mcs_null() : consts[k]);
        DISPATCH();
    }
    CASE(METHOD) {
        mcs_string_t* nm = KSTR(READ16());
        uint8_t flags = READ8();
        mcs_class_add_method(vm, &AS_CLASS(PEEK(1))->methods, nm, PEEK(0), flags & 1);
        sp--;
        DISPATCH();
    }
    CASE(STATIC) {
        mcs_string_t* nm = KSTR(READ16());
        uint8_t flags = READ8();
        a = PEEK(0);
        if (IS_KIND(a, MCS_O_CLOSURE)) mcs_class_add_method(vm, &AS_CLASS(PEEK(1))->statics, nm, a, flags & 1);
        else mcs_table_set(vm, &AS_CLASS(PEEK(1))->statics, OBJ_VAL(nm), a);
        sp--;
        DISPATCH();
    }
    CASE(GETTER) { mcs_string_t* nm = KSTR(READ16()); ip++; mcs_table_set(vm, &AS_CLASS(PEEK(1))->getters, OBJ_VAL(nm), PEEK(0)); sp--; DISPATCH(); }
    CASE(SETTER) { mcs_string_t* nm = KSTR(READ16()); ip++; mcs_table_set(vm, &AS_CLASS(PEEK(1))->setters, OBJ_VAL(nm), PEEK(0)); sp--; DISPATCH(); }
    CASE(ARRAY) { GCPOINT();
        uint16_t n = READ16();
        mcs_list_t* l = mcs_new_listobj(vm, MCS_O_ARRAY, n);
        for (uint16_t i = 0; i < n; i++) l->items[i] = sp[-(int)n + i];
        sp -= n;
        PUSH_DISPATCH(OBJ_VAL(l));
    }
    CASE(NEW_ARRAY) { GCPOINT();
        uint8_t kind = READ8();
        a = PEEK(0);
        if (!is_intlike_v(a) || a.as.i < 0) { SAVE(); mcs_throw(vm, EXC_ARGRANGE, "Array size must be a non-negative integer"); THROWN(); }
        mcs_list_t* l = mcs_new_listobj(vm, MCS_O_ARRAY, (uint32_t)a.as.i);
        mcs_value_t d = mcs_null();
        switch (kind) {
        case CV_INT: d = mcs_int(0); break;
#if MCS_ENABLE_FLOAT
        case CV_FLOAT: d = mcs_float(0); break;
#endif
        case CV_BOOL: d = mcs_bool(false); break;
        case CV_CHAR: d = mcs_char(0); break;
        default: break;
        }
        for (uint32_t i = 0; i < l->count; i++) l->items[i] = d;
        sp[-1] = OBJ_VAL(l);
        DISPATCH();
    }
    CASE(CONV) {
        uint8_t k = READ8();
        a = PEEK(0);
        if (k == CV_INT && a.type == MCS_T_INT) DISPATCH();
        SAVE();
        CHECKED(convert(vm, k, a, &r));
        sp[-1] = r;
        DISPATCH();
    }
    CASE(TOSTR) { GCPOINT();
        a = PEEK(0);
        if (!IS_STRING(a)) { SAVE(); mcs_string_t* s = mcs_value_to_string(vm, a); CHECKED(s); sp[-1] = OBJ_VAL(s); }
        DISPATCH();
    }
    CASE(TOSTR_FMT) {
        a = PEEK(1); b = PEEK(0);
        SAVE();
        mcs_buf_t buf; mcs_buf_init(&buf, vm);
        if (!mcs_format_spec(vm, &buf, a, AS_CSTR(b), AS_STRING(b)->len)) { mcs_buf_free(&buf); THROWN(); }
        RELOAD();
        sp--;
        sp[-1] = OBJ_VAL(mcs_buf_to_string(&buf));
        DISPATCH();
    }
    CASE(CONCAT) { GCPOINT();
        int n = READ8();
        SAVE_KEEP();
        size_t total = 0;
        for (int i = n; i >= 1; i--) {
            mcs_value_t* p = sp - i;
            if (!IS_STRING(*p)) {
                if (p->type == MCS_T_NULL) { *p = OBJ_VAL(mcs_intern(vm, "", 0)); }
                else { mcs_string_t* s = mcs_value_to_string(vm, *p); CHECKED(s); p = sp - i; *p = OBJ_VAL(s); }
            }
            total += AS_STRING(*p)->len;
        }
        char* buf = (char*)mcs_realloc(vm, NULL, 0, total + 1);
        size_t off = 0;
        for (int i = n; i >= 1; i--) { mcs_string_t* s = AS_STRING(sp[-i]); memcpy(buf + off, s->chars, s->len); off += s->len; }
        mcs_string_t* res = mcs_take_buffer(vm, buf, total, total + 1);
        sp -= n;
        PUSH_DISPATCH(OBJ_VAL(res));
    }
    CASE(IS) { SAVE_KEEP(); mcs_string_t* tn = KSTR(READ16()); sp[-1] = mcs_bool(mcs_is_instance_of(vm, PEEK(0), tn)); DISPATCH(); }
    CASE(AS) { SAVE_KEEP(); mcs_string_t* tn = KSTR(READ16()); if (!mcs_is_instance_of(vm, PEEK(0), tn)) sp[-1] = mcs_null(); DISPATCH(); }
    CASE(CAST) {
        mcs_string_t* tn = KSTR(READ16());
        SAVE_KEEP();
        a = PEEK(0);
        if (a.type != MCS_T_NULL && !mcs_is_instance_of(vm, a, tn)) {
            SAVE(); mcs_throw(vm, EXC_INVCAST, "Unable to cast object of type '%s' to type '%s'.", mcs_type_name(vm, a), tn->chars); THROWN();
        }
        DISPATCH();
    }
    CASE(FOR_ITER) {
        uint8_t s = READ8();
        uint16_t o = READ16();
        const bool checked = (s & 0x80) != 0;   /* slots[s+2] = version, slots[s+3] = current key */
        s &= 0x7F;
        a = slots[s];
        mcs_int_t i = slots[s + 1].as.i;
        if (IS_KIND(a, MCS_O_ARRAY) || IS_KIND(a, MCS_O_LIST)) {
            if (checked && !for_iter_check(a, &slots[s], &i)) goto for_iter_modified;
            if ((mcs_uint_t)i < AS_LIST(a)->count) { PUSH(AS_LIST(a)->items[i]); slots[s + 1].as.i = i + 1; }
            else ip += o;
            DISPATCH();
        }
        if (IS_STRING(a)) {
            mcs_string_t* str = AS_STRING(a);
            if ((mcs_uint_t)i < str->len) {
                uint8_t c0 = (uint8_t)str->chars[i];
                uint32_t cp = c0; int extra = 0;
                if (c0 >= 0xF0) { cp = c0 & 7; extra = 3; } else if (c0 >= 0xE0) { cp = c0 & 15; extra = 2; } else if (c0 >= 0xC0) { cp = c0 & 31; extra = 1; }
                for (int k = 1; k <= extra && (mcs_uint_t)(i + k) < str->len; k++) cp = (cp << 6) | ((uint8_t)str->chars[i + k] & 0x3F);
                PUSH(mcs_char(cp));
                slots[s + 1].as.i = i + 1 + extra;
            } else ip += o;
            DISPATCH();
        }
        if (IS_KIND(a, MCS_O_DICT)) {
            mcs_dict_t* d = AS_DICT(a);
#if MCS_ENABLE_DICT
            if (checked && !for_iter_check(a, &slots[s], &i)) goto for_iter_modified;
#endif
            if ((mcs_uint_t)i < d->count) {
                mcs_instance_t* kv = mcs_new_instance(vm, MCS_CLS(vm, kvp));
                kv->fields[0] = d->keys[i]; kv->fields[1] = DICT_VAL(d, i);
                PUSH(OBJ_VAL(kv));
                slots[s + 1].as.i = i + 1;
            } else ip += o;
            DISPATCH();
        }
        SAVE();
        if ((IS_KIND(a, MCS_O_INSTANCE) || IS_KIND(a, MCS_O_USERDATA)) && i == 0) {
            mcs_value_t m, r;
            mcs_string_t* gn = mcs_intern_c(vm, "GetEnumerator");
            if (mcs_table_get_s(&mcs_class_of(vm, a)->methods, gn, &m)) {
                CHECKED(mcs_call_internal(vm, m, a, 0, NULL, &r) == MCS_OK);
                if (IS_KIND(r, MCS_O_ARRAY) || IS_KIND(r, MCS_O_LIST) || IS_KIND(r, MCS_O_DICT) || IS_STRING(r)) {
                    slots[s] = r;
                    ip -= 4; /* re-run FOR_ITER on the returned collection */
                    DISPATCH();
                }
                mcs_throw(vm, EXC_INVOP, "GetEnumerator() must return an array, List, Dictionary or string");
                THROWN();
            }
        }
        if (a.type == MCS_T_NULL) mcs_throw(vm, EXC_NULLREF, "Object reference not set to an instance of an object.");
        else mcs_throw(vm, EXC_INVOP, "foreach cannot operate on a value of type '%s'", mcs_type_name(vm, a));
        THROWN();
    for_iter_modified:
        SAVE();
        mcs_throw(vm, EXC_INVOP, "Collection was modified; enumeration operation may not execute.");
        THROWN();
    }
    CASE(TRY) {
        uint16_t o = READ16();
        if (vm->handler_count >= MCS_MAX_HANDLERS) { SAVE(); mcs_throw(vm, EXC_STACKOVF, "too many nested try blocks"); THROWN(); }
        mcs_handler_t* h = &vm->handlers[vm->handler_count++];
        h->frame = vm->frame_count - 1; h->ip = ip + o; h->sp = (uint32_t)(sp - vm->stack);
        DISPATCH();
    }
    CASE(END_TRY) vm->handler_count--; DISPATCH();
    CASE(THROW) {
        a = POP();
        SAVE();
        if (a.type == MCS_T_NULL) mcs_throw(vm, EXC_NULLREF, "Object reference not set to an instance of an object.");
        else mcs_throw_value(vm, a);
        THROWN();
    }
    DISPATCH_END()

/* Terminal stack-producing opcodes share their checked push and dispatch. */
#if MCS_VM_COMPACT
push_dispatch:
    PUSH(r);
    DISPATCH();
#endif

on_exception:
    /* a native stopped early because the run must end (time limit, Ctrl-C, hook) and the
     * script then tripped over its result: report the abort, not the follow-up error */
    if (vm->abort_req) { vm->abort_reason = vm->abort_hint ? vm->abort_hint : MCS_ABORT_REQUEST; vm->abort_hint = 0; goto on_abort; }
    if (unwind(vm, base_frame)) { LOAD(); sp = vm->sp; DISPATCH(); }
    vm->run_depth--;
    return MCS_ERR_RUNTIME;
on_abort:
    vm->abort_req = false;
    vm->run_depth--;
    mcs_throw(vm, EXC_SYSTEM, "Script aborted");
    vm->exc_value = mcs_null(); vm->has_exc = true;
    return MCS_ERR_ABORTED;
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#undef PUSH
#undef POP
#undef PEEK
#undef SYNC
#undef ENSURE
#undef PUSH_DISPATCH
#define PUSH(v) do { *vm->sp++ = (v); if ((size_t)(vm->sp - vm->stack) > vm->stack_peak) vm->stack_peak = (uint32_t)(vm->sp - vm->stack); } while (0)
#define POP() (*--vm->sp)
#define PEEK(n) (vm->sp[-1 - (n)])

/* Give unused execution capacity back before idle compilation. Running stacks
 * grow incrementally; these trims never restore the configured maximum. */
#if MCS_ENABLE_COMPILER
static void stack_reserve_idle(mcs_vm_t* vm, uint32_t cap) {
    if (vm->run_depth || vm->frame_count || vm->sp != vm->stack || vm->open_upvalues || cap == vm->stack_cap) return;
    mcs_value_t* stack = MCS_GROW(vm, mcs_value_t, vm->stack, vm->stack_cap, cap);
    vm->stack = vm->sp = stack; vm->stack_end = stack + cap; vm->stack_cap = cap;
}
static void frames_reserve_idle(mcs_vm_t* vm, uint16_t cap) {
    if (vm->run_depth || vm->frame_count || cap == vm->frame_cap) return;
    mcs_frame_t* frames = MCS_GROW(vm, mcs_frame_t, vm->frames, vm->frame_cap, cap);
    vm->frames = frames; vm->frame_cap = cap;
}
static void stack_for_compile(mcs_vm_t* vm) {
    if (vm->run_depth || vm->frame_count || vm->sp != vm->stack || vm->open_upvalues) return;
    /* No maximum-sized restoration before execution: growth is demand driven. */
    uint32_t cap = vm->cfg.stack_slots < 32 ? vm->cfg.stack_slots : 32;
    stack_reserve_idle(vm, cap);
    frames_reserve_idle(vm, 1);
#if MCS_FIELD_CACHE
    /* An idle build is about to replace types. Inline caches are disposable
     * accelerators, not roots that should keep superseded project graphs alive
     * beside tokens/AST. Rebuild them lazily on the next execution. */
    for (mcs_obj_t* o = vm->objects; o; o = o->next) if (o->kind == MCS_O_FUNCTION) {
        mcs_function_t* fn = (mcs_function_t*)o;
        if (fn->fcache) MCS_FREE(vm, mcs_fcache_t, fn->fcache, fn->fcache_n);
        fn->fcache = NULL; fn->fcache_n = 0; fn->fc_epoch = 0;
    }
#endif
    mcs_collect(vm);
}
#endif

/* ================================================================ calling from C */
/* Both C entry points must restore handlers and propagate nested cancellation
 * identically; Stop must never become a catchable script exception. */
static mcs_result_t complete_call(mcs_vm_t* vm, int st, size_t base, int base_frame,
                                  int base_handlers, mcs_value_t* result) {
    mcs_result_t res = MCS_OK;
    if (st == CALL_FRAME) res = run(vm, base_frame);
    else if (st == CALL_ERR) res = MCS_ERR_RUNTIME;
    if (res == MCS_OK) { if (result) *result = vm->sp[-1]; }
    else if (result) *result = mcs_null();
    if (res != MCS_OK) {
        close_upvalues(vm, vm->stack + base);
        vm->frame_count = base_frame;
        vm->handler_count = base_handlers;
    }
    vm->sp = vm->stack + base;
    /* A callback can abort a nested interpreter run. Keep cancellation pending for
     * the outer run; it must not become a catchable handler exception. */
    if (res == MCS_ERR_ABORTED && vm->run_depth > 0) {
        vm->abort_req = true;
        vm->abort_hint = vm->abort_reason;
        vm->hook_counter = 1;
    }
    return res;
}

mcs_result_t mcs_call_internal(mcs_vm_t* vm, mcs_value_t callee, mcs_value_t self, int argc, const mcs_value_t* argv, mcs_value_t* result) {
#if defined(__NuttX__) && !defined(CONFIG_DISABLE_PTHREAD)
    if (vm->run_depth > 0 && nuttx_stack_low()) {
        mcs_throw(vm, EXC_STACKOVF, "NuttX native stack reserve reached.");
        if (result) *result = mcs_null();
        return MCS_ERR_RUNTIME;
    }
#endif
    if (argc < 0 || !stack_need(vm, (size_t)(vm->sp - vm->stack) + (size_t)argc + 1)) return MCS_ERR_RUNTIME;
    size_t base = (size_t)(vm->sp - vm->stack);
    int base_frame = vm->frame_count;
    int base_handlers = vm->handler_count;
    PUSH(self.type == MCS_T_NULL ? callee : self);
    for (int i = 0; i < argc; i++) PUSH(argv[i]);
    int st;
    if (self.type != MCS_T_NULL) st = call_method(vm, callee, argc);
    else st = call_value(vm, callee, argc);
    return complete_call(vm, st, base, base_frame, base_handlers, result);
}

static void report_uncaught(mcs_vm_t* vm) {
    mcs_value_t e = vm->exc_value;
    char head[256];
    const char* tname = mcs_type_name(vm, e);
    const char* msg = "";
    const char* trace = "";
    if (IS_KIND(e, MCS_O_INSTANCE)) {
        mcs_value_t v;
        mcs_instance_t* in = AS_INSTANCE(e);
        if (mcs_table_get_s(&in->cls->fields, vm->s_message, &v) && IS_STRING(in->fields[v.as.i])) msg = AS_CSTR(in->fields[v.as.i]);
        mcs_string_t* st = mcs_intern_c(vm, "StackTrace");
        if (mcs_table_get_s(&in->cls->fields, st, &v) && IS_STRING(in->fields[v.as.i])) trace = AS_CSTR(in->fields[v.as.i]);
    } else if (IS_STRING(e)) msg = AS_CSTR(e);
    snprintf(head, sizeof head, "Unhandled exception. %s: %s", tname, msg);
    { size_t n = strlen(head); if (n >= sizeof vm->error) n = sizeof vm->error - 1; memcpy(vm->error, head, n); vm->error[n] = 0; }
    mcs_report_error(vm, "%s\n%s", head, trace);
}

static mcs_result_t finish(mcs_vm_t* vm, mcs_result_t r) {
    if (vm->abort_req && vm->run_depth == 0) {   /* a directly invoked native also propagates Stop */
        vm->abort_reason = vm->abort_hint ? vm->abort_hint : MCS_ABORT_REQUEST;
        vm->abort_req = false; vm->abort_hint = 0;
        r = MCS_ERR_ABORTED;
    }
    if (r == MCS_ERR_RUNTIME && vm->has_exc) report_uncaught(vm);
    if (r == MCS_ERR_ABORTED) {
        const char* why = vm->abort_reason == MCS_ABORT_TIME ? ": time limit exceeded"
                        : vm->abort_reason == MCS_ABORT_STEPS ? ": step limit exceeded" : "";
        snprintf(vm->error, sizeof vm->error, "script aborted%s", why);
        mcs_report_error(vm, "Script aborted%s.\n", why);
    }
    if (r != MCS_OK) {
        vm->has_exc = false; vm->exc_value = mcs_null();
        if (vm->run_depth == 0) {
            vm->sp = vm->stack; vm->frame_count = 0; vm->handler_count = 0;
            close_upvalues(vm, vm->stack);
        }
    }
    return r;
}

/* Protect OOM boundaries without duplicating the full unwind in every API.
 * Immutable saved offsets survive both relocation and setjmp/longjmp. */
typedef struct {
    jmp_buf* panic;
    size_t spoff;
    int frames, handlers, gc_pause, run_depth, roots;
    mcs_native_args_t* args;
#if MCS_NATIVE_ARENA > 0
    uint16_t nargs_top;
#endif
} mcs_guard_state_t;
static void guard_save(mcs_vm_t* vm, mcs_guard_state_t* saved) {
    saved->panic = vm->panic; saved->spoff = (size_t)(vm->sp - vm->stack);
    saved->frames = vm->frame_count; saved->handlers = vm->handler_count;
    saved->gc_pause = vm->gc_pause; saved->run_depth = vm->run_depth; saved->roots = vm->root_count;
    saved->args = vm->native_args;
#if MCS_NATIVE_ARENA > 0
    saved->nargs_top = vm->nargs_top;
#endif
}
static void guard_recover(mcs_vm_t* vm, const mcs_guard_state_t* saved) {
    native_args_restore(vm, saved->args);
#if MCS_NATIVE_ARENA > 0
    vm->nargs_top = saved->nargs_top;
#endif
    vm->panic = saved->panic;
    vm->sp = vm->stack + saved->spoff;
    vm->frame_count = saved->frames; vm->handler_count = saved->handlers;
    vm->gc_pause = saved->gc_pause; vm->run_depth = saved->run_depth; vm->root_count = saved->roots;
    close_upvalues(vm, vm->stack + saved->spoff); vm->has_exc = false;
    mcs_report_error(vm, "fatal: %s\n", vm->error);
}
#define GUARD_BEGIN(vm) jmp_buf _jb; int _code; mcs_guard_state_t _guard; \
    guard_save(vm, &_guard); (vm)->panic = &_jb; \
    if ((_code = setjmp(_jb)) != 0) { guard_recover(vm, &_guard); return (mcs_result_t)_code; }
#define GUARD_END(vm) (vm)->panic = _guard.panic

mcs_result_t mcs_call_value(mcs_vm_t* vm, mcs_value_t callee, int argc, const mcs_value_t* argv, mcs_value_t* result) {
    GUARD_BEGIN(vm);
    mcs_result_t r = mcs_call_internal(vm, callee, mcs_null(), argc, argv, result);
    GUARD_END(vm);
    if (vm->run_depth > 0) return r; /* nested: keep exception pending */
    return finish(vm, r);
}

mcs_result_t mcs_new_object(mcs_vm_t* vm, const char* class_name, int argc, const mcs_value_t* argv, mcs_value_t* result) {
    mcs_value_t cls = mcs_get_global(vm, class_name);
    if (!IS_KIND(cls, MCS_O_CLASS)) {
        mcs_raise(vm, "InvalidOperationException", "Could not load type '%s'", class_name);
        if (vm->run_depth > 0) return MCS_ERR_RUNTIME;
        return finish(vm, MCS_ERR_RUNTIME);
    }
    return mcs_call_value(vm, cls, argc, argv, result);
}

mcs_result_t mcs_call(mcs_vm_t* vm, const char* name, int argc, const mcs_value_t* argv, mcs_value_t* result) {
    const char* dot = strchr(name, '.');
    if (dot) {
        char cls[64]; size_t n = (size_t)(dot - name); if (n > 63) n = 63;
        memcpy(cls, name, n); cls[n] = 0;
        mcs_value_t c = mcs_get_global(vm, cls);
        if (!IS_KIND(c, MCS_O_CLASS)) { snprintf(vm->error, sizeof vm->error, "class '%s' not found", cls); return MCS_ERR_RUNTIME; }
        return mcs_invoke(vm, c, dot + 1, argc, argv, result);
    }
    mcs_value_t f = mcs_get_global(vm, name);
    if (f.type == MCS_T_NULL) { snprintf(vm->error, sizeof vm->error, "function '%s' not found", name); return MCS_ERR_RUNTIME; }
    return mcs_call_value(vm, f, argc, argv, result);
}

mcs_result_t mcs_invoke(mcs_vm_t* vm, mcs_value_t recv, const char* name, int argc, const mcs_value_t* argv, mcs_value_t* result) {
    GUARD_BEGIN(vm);
    mcs_result_t r = MCS_ERR_RUNTIME;
    if (argc < 0 || !stack_need(vm, (size_t)(vm->sp - vm->stack) + (size_t)argc + 1)) goto done;
    mcs_string_t* nm = mcs_intern_c(vm, name);
    size_t base = (size_t)(vm->sp - vm->stack);
    int base_frame = vm->frame_count, base_handlers = vm->handler_count;
    PUSH(recv);
    for (int i = 0; i < argc; i++) PUSH(argv[i]);
    r = complete_call(vm, invoke_op(vm, nm, argc), base, base_frame, base_handlers, result);
done:
    GUARD_END(vm);
    if (vm->run_depth > 0) return r;
    return finish(vm, r);
}

static mcs_result_t exec_function(mcs_vm_t* vm, mcs_function_t* fn) {
    vm->gc_pause++;
    mcs_closure_t* cl = mcs_new_closure(vm, fn);
    vm->gc_pause--;
    mcs_value_t res;
    mcs_result_t r = mcs_call_internal(vm, OBJ_VAL(cl), mcs_null(), 0, NULL, &res);
    return finish(vm, r);
}

mcs_result_t mcs_run_closure(mcs_vm_t* vm, mcs_closure_t* cl) {
    mcs_value_t res;
    return finish(vm, mcs_call_internal(vm, OBJ_VAL(cl), mcs_null(), 0, NULL, &res));
}

#if MCS_ENABLE_COMPILER
mcs_result_t mcs_check_source(mcs_vm_t* vm, const char* name, const char* src) {
    GUARD_BEGIN(vm);
    vm->error[0] = 0;
    if (!vm->run_depth) stack_for_compile(vm);
    mcs_function_t* fn = mcs_compile(vm, name, src);
    mcs_result_t result = fn ? MCS_OK : MCS_ERR_COMPILE;
    /* Checks return no executable artifact. Do not carry their dead function
     * graph into the next source-file read or transactional Project launch. */
    if (!vm->run_depth) mcs_collect(vm);
    GUARD_END(vm);
    return result;
}

mcs_result_t mcs_exec_source(mcs_vm_t* vm, const char* name, const char* src) {
    GUARD_BEGIN(vm);
    vm->error[0] = 0;
    /* Compilation pauses GC while building its temporary graph. On a small
     * pool, dead objects from the previous run can otherwise exhaust the heap
     * before execution gets to its first GC safepoint. Only collect at an idle
     * top-level entry; nested native callers may have unrooted C temporaries. */
    if (!vm->run_depth) stack_for_compile(vm);
    mcs_function_t* fn = mcs_compile(vm, name, src);
    if (!fn) { GUARD_END(vm); return MCS_ERR_COMPILE; }
    vm->gc_pause++;
#if MCS_ENABLE_OPTIMIZER && MCS_OPTIMIZE_SOURCE
    mcs_optimize(vm, fn, 0);
#endif
    mcs_push_root(vm, OBJ_VAL(fn));
    vm->gc_pause--;
    mcs_result_t r = exec_function(vm, fn);
    mcs_pop_root(vm, 1);
    GUARD_END(vm);
    return r;
}

mcs_result_t mcs_exec_declarations(mcs_vm_t* vm, const char* name, const char* src) {
    GUARD_BEGIN(vm);
    vm->error[0] = 0;
    if (!vm->run_depth) stack_for_compile(vm);
    mcs_function_t* fn = mcs_compile_declarations(vm, name, src);
    if (!fn) { GUARD_END(vm); return MCS_ERR_COMPILE; }
    vm->gc_pause++;
#if MCS_ENABLE_OPTIMIZER && MCS_OPTIMIZE_SOURCE
    mcs_optimize(vm, fn, 0);
#endif
    mcs_push_root(vm, OBJ_VAL(fn));
    vm->gc_pause--;
    mcs_result_t r = exec_function(vm, fn);
    mcs_pop_root(vm, 1);
    GUARD_END(vm);
    return r;
}
#if MCS_ENABLE_DISASM
mcs_result_t mcs_disassemble_source(mcs_vm_t* vm, const char* name, const char* src) {
    GUARD_BEGIN(vm);
    mcs_function_t* fn = mcs_compile(vm, name, src);
    if (!fn) { GUARD_END(vm); return MCS_ERR_COMPILE; }
    vm->gc_pause++;
    mcs_disassemble(vm, fn, 0);
    vm->gc_pause--;
    GUARD_END(vm);
    return MCS_OK;
}
#endif
#endif

#if MCS_ENABLE_BYTECODE_LOAD
mcs_function_t* mcs_load_image(mcs_vm_t* vm, const uint8_t* img, size_t len);
mcs_function_t* mcs_load_image_ex(mcs_vm_t* vm, const uint8_t* img, size_t len, bool xip);
static mcs_result_t exec_image(mcs_vm_t* vm, const uint8_t* image, size_t len, bool xip) {
    GUARD_BEGIN(vm);
    vm->error[0] = 0;
    mcs_function_t* fn = mcs_load_image_ex(vm, image, len, xip);
    if (!fn) { GUARD_END(vm); mcs_report_error(vm, "%s\n", vm->error); return MCS_ERR_BYTECODE; }
    mcs_push_root(vm, OBJ_VAL(fn));
    mcs_result_t r = exec_function(vm, fn);
    mcs_pop_root(vm, 1);
    GUARD_END(vm);
    return r;
}
mcs_result_t mcs_exec_image(mcs_vm_t* vm, const uint8_t* image, size_t len) { return exec_image(vm, image, len, false); }
mcs_result_t mcs_exec_image_xip(mcs_vm_t* vm, const uint8_t* image, size_t len) { return exec_image(vm, image, len, MCS_ENABLE_XIP != 0); }
#endif
#if MCS_ENABLE_DISASM
mcs_result_t mcs_disassemble_image(mcs_vm_t* vm, const uint8_t* image, size_t len) {
    GUARD_BEGIN(vm);
    vm->error[0] = 0;
    mcs_function_t* fn = mcs_load_image(vm, image, len);
    if (!fn) { GUARD_END(vm); mcs_report_error(vm, "%s\n", vm->error); return MCS_ERR_BYTECODE; }
    vm->gc_pause++;
    mcs_disassemble(vm, fn, 0);
    vm->gc_pause--;
    GUARD_END(vm);
    return MCS_OK;
}
#endif

const char* mcs_last_error(mcs_vm_t* vm) { return vm->error; }
void mcs_request_abort(mcs_vm_t* vm) { vm->abort_req = true; vm->hook_counter = 1; }

int mcs_safepoint(mcs_vm_t* vm) {
    if (vm->abort_req) return 1;
    uint8_t why = 0;
    if (vm->limits.time_ms && vm->cfg.ticks_fn && vm->run_depth > 0 &&
        (uint32_t)(vm->cfg.ticks_fn(vm->cfg.user_data) - vm->run_start) >= vm->limits.time_ms) why = MCS_ABORT_TIME;
    else if (vm->cfg.hook_fn && vm->cfg.hook_fn(vm, vm->cfg.user_data)) why = MCS_ABORT_HOOK;
    if (!why) return 0;
    vm->abort_hint = why;
    vm->abort_req = true;
    vm->hook_counter = 1;        /* the interpreter aborts at its next safepoint */
    return 1;
}

uint32_t mcs_ticks(mcs_vm_t* vm) {
    if (vm->cfg.ticks_fn) return vm->cfg.ticks_fn(vm->cfg.user_data);
#if defined(__ZEPHYR__) && defined(CONFIG_SYS_CLOCK_TICKS_PER_SEC)
    extern int64_t sys_clock_tick_get(void);        /* Zephyr kernel (newlib has no clock() there) */
    return (uint32_t)((uint64_t)sys_clock_tick_get() * 1000u / CONFIG_SYS_CLOCK_TICKS_PER_SEC);
#elif MCS_ENABLE_STDIO
    return (uint32_t)((uint64_t)clock() * 1000u / CLOCKS_PER_SEC);
#else
    return 0;   /* no hosted C library clock: set cfg.ticks_fn */
#endif
}

void mcs_set_idle(mcs_vm_t* vm, mcs_idle_fn fn, void* ud) { vm->idle_fn = fn; vm->idle_ud = ud; }
bool mcs_running(mcs_vm_t* vm) { return vm->run_depth > 0; }
int mcs_globals_save(mcs_vm_t* vm) {
    mcs_value_t l = mcs_new_list(vm);
    int h = mcs_pin(vm, l);
    if (h < 0) return -1;
    for (uint32_t i = 0; i < vm->global_count; i++) mcs_list_add(vm, l, vm->globals[i]);
    return h;
}
void mcs_globals_restore(mcs_vm_t* vm, int h) {
    if (h < 0) return;
    mcs_value_t l = mcs_pinned(vm, h);
    uint32_t n = mcs_len(l);
    for (uint32_t i = 0; i < n && i < vm->global_count; i++) vm->globals[i] = mcs_index(l, i);
    mcs_unpin(vm, h);
}
mcs_idle_fn mcs_get_idle(mcs_vm_t* vm, void** ud) { if (ud) *ud = vm->idle_ud; return vm->idle_fn; }

void mcs_sleep(mcs_vm_t* vm, uint32_t ms) {
    bool sliced = vm->idle_fn || vm->cfg.hook_fn || vm->limits.time_ms || !vm->cfg.delay_fn;
    if (!sliced) { vm->cfg.delay_fn(vm->cfg.user_data, ms); return; }
    uint32_t start = mcs_ticks(vm), left = ms;
    for (;;) {
        if (vm->idle_fn) { vm->idle_fn(vm, vm->idle_ud); if (vm->has_exc) return; }
        /* The hook may service LVGL/scheduler callbacks. An exception raised by one
         * must end the sleep: left pending, it silently disables every later
         * callback (they refuse to run over a pending exception) until Sleep returns. */
        if (mcs_safepoint(vm) || vm->has_exc) return;
        if (vm->cfg.ticks_fn) {
            uint32_t el = mcs_ticks(vm) - start;
            if (el >= ms) return;
            left = ms - el;
        } else if (!left) return;
        uint32_t step = left < MCS_SLEEP_SLICE_MS ? left : MCS_SLEEP_SLICE_MS;
        if (vm->cfg.delay_fn) vm->cfg.delay_fn(vm->cfg.user_data, step);
        else { uint32_t t0 = mcs_ticks(vm); while ((uint32_t)(mcs_ticks(vm) - t0) < step) {} }
        if (!vm->cfg.ticks_fn) left -= step;
    }
}
void mcs_set_limits(mcs_vm_t* vm, const mcs_limits_t* l) {
    if (l) vm->limits = *l; else memset(&vm->limits, 0, sizeof vm->limits);
}
mcs_abort_reason_t mcs_abort_reason(mcs_vm_t* vm) { return (mcs_abort_reason_t)vm->abort_reason; }
uint32_t mcs_steps_used(mcs_vm_t* vm) { return vm->steps_used + (vm->hook_reload - vm->hook_counter); }
void mcs_set_ext(mcs_vm_t* vm, int slot, void* p) { if (slot >= 0 && slot < MCS_EXT__COUNT) vm->ext[slot] = p; }
void* mcs_get_ext(mcs_vm_t* vm, int slot) { return slot >= 0 && slot < MCS_EXT__COUNT ? vm->ext[slot] : NULL; }

uint32_t mcs_features(void) {
    return (MCS_ENABLE_COMPILER ? MCS_FEAT_COMPILER : 0) | (MCS_ENABLE_BYTECODE_LOAD ? MCS_FEAT_IMAGE_LOAD : 0)
         | (MCS_ENABLE_BYTECODE_SAVE ? MCS_FEAT_IMAGE_SAVE : 0) | (MCS_ENABLE_FLOAT ? MCS_FEAT_FLOAT : 0)
         | (MCS_ENABLE_FLOAT && MCS_FLOAT_DOUBLE ? MCS_FEAT_DOUBLE : 0) | (MCS_INT64 ? MCS_FEAT_INT64 : 0)
         | (MCS_ENABLE_LINES ? MCS_FEAT_LINES : 0) | (MCS_ENABLE_DISASM ? MCS_FEAT_DISASM : 0)
         | (MCS_ENABLE_LIST ? MCS_FEAT_LIST : 0) | (MCS_ENABLE_DICT ? MCS_FEAT_DICT : 0)
         | (MCS_ENABLE_FS ? MCS_FEAT_FS : 0) | (MCS_ENABLE_HAL ? MCS_FEAT_HAL : 0)
         | (MCS_ENABLE_SCHED ? MCS_FEAT_SCHED : 0) | (MCS_ENABLE_SHELL ? MCS_FEAT_SHELL : 0)
         | (MCS_ENABLE_NET ? MCS_FEAT_NET : 0) | (MCS_ENABLE_BLE ? MCS_FEAT_BLE : 0);
}

mcs_result_t mcs_fail(mcs_vm_t* vm, mcs_result_t code, const char* fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(vm->error, sizeof vm->error, fmt, ap); va_end(ap);
    mcs_report_error(vm, "%s\n", vm->error);
    return code;
}

bool mcs_is_image(const void* data, size_t len) { return len >= 4 && !memcmp(data, "MCSB", 4); }

mcs_result_t mcs_exec_auto(mcs_vm_t* vm, const char* name, const void* data, size_t len) {
    if (mcs_is_image(data, len)) {
#if MCS_ENABLE_BYTECODE_LOAD
        return mcs_exec_image(vm, (const uint8_t*)data, len);
#else
        return mcs_fail(vm, MCS_ERR_BYTECODE, "image loading not supported by this build");
#endif
    }
#if MCS_ENABLE_COMPILER
    if (len && ((const char*)data)[len - 1] == 0) return mcs_exec_source(vm, name, (const char*)data);
    /* raw allocator: mcs_realloc would panic outside a guarded region */
    char* copy = vm->cfg.realloc_fn ? (char*)vm->cfg.realloc_fn(vm->cfg.alloc_ud, NULL, 0, len + 1) : (char*)mcs_sys_realloc(NULL, NULL, 0, len + 1);
    if (!copy) { snprintf(vm->error, sizeof vm->error, "out of memory"); return MCS_ERR_MEMORY; }
    memcpy(copy, data, len); copy[len] = 0;
    mcs_result_t r = mcs_exec_source(vm, name, copy);
    if (vm->cfg.realloc_fn) vm->cfg.realloc_fn(vm->cfg.alloc_ud, copy, len + 1, 0); else mcs_sys_realloc(NULL, copy, len + 1, 0);
    return r;
#else
    (void)name;
    return mcs_fail(vm, MCS_ERR_COMPILE, "source given but this build has no compiler");
#endif
}

/* ================================================================ roots */
/* The first MCS_MAX_ROOTS roots live in the VM; deeper ones (e.g. recursion through LINQ
 * callbacks, where every level holds a root) spill into a heap block that grows on demand
 * instead of ending the script with a fatal error. */
void mcs_push_root(mcs_vm_t* vm, mcs_value_t v) {
    if (vm->root_count < MCS_MAX_ROOTS) { vm->roots[vm->root_count++] = v; return; }
    int k = vm->root_count - MCS_MAX_ROOTS;
    if (k >= vm->roots_more_cap) {
        int nc = vm->roots_more_cap ? vm->roots_more_cap * 2 : 16;
        vm->roots_more = MCS_GROW(vm, mcs_value_t, vm->roots_more, vm->roots_more_cap, nc);
        vm->roots_more_cap = nc;
    }
    vm->roots_more[k] = v;
    vm->root_count++;
}
mcs_value_t* mcs_root_slot(mcs_vm_t* vm, int i) {
    return i < MCS_MAX_ROOTS ? &vm->roots[i] : &vm->roots_more[i - MCS_MAX_ROOTS];
}
void mcs_pop_root(mcs_vm_t* vm, int n) { vm->root_count -= n; if (vm->root_count < 0) vm->root_count = 0; }
int mcs_pin(mcs_vm_t* vm, mcs_value_t v) {
    for (int i = 0; i < MCS_MAX_PINS; i++) if (vm->pins[i].type == MCS_T_NULL) { vm->pins[i] = v; return i; }
    return -1;
}
mcs_value_t mcs_pinned(mcs_vm_t* vm, int h) { return h >= 0 && h < MCS_MAX_PINS ? vm->pins[h] : mcs_null(); }
void mcs_unpin(mcs_vm_t* vm, int h) { if (h >= 0 && h < MCS_MAX_PINS) vm->pins[h] = mcs_null(); }
void mcs_gc(mcs_vm_t* vm) { mcs_collect(vm); }
void mcs_mem_stats(mcs_vm_t* vm, mcs_mem_stats_t* st) {
    st->bytes_in_use = vm->bytes_allocated; st->peak_bytes = vm->peak_bytes; st->next_gc = vm->next_gc;
    st->objects = vm->object_count; st->collections = vm->gc_count; st->heap_limit = vm->cfg.heap_limit;
    st->stack_used = (uint32_t)(vm->sp - vm->stack); st->stack_capacity = vm->stack_cap;
    st->stack_peak = vm->stack_peak; st->stack_limit = vm->cfg.stack_slots;
    st->frames_used = (uint16_t)vm->frame_count; st->frame_capacity = vm->frame_cap;
    st->frames_peak = vm->frame_peak; st->frame_limit = vm->cfg.max_frames;
}

mcs_value_t mcs_get_field(mcs_vm_t* vm, mcs_value_t obj, const char* name) {
    mcs_value_t r = mcs_null();
    mcs_string_t* nm = mcs_intern_c(vm, name);
    if (IS_KIND(obj, MCS_O_INSTANCE)) {
        mcs_value_t slot;
        if (mcs_table_get_s(&AS_INSTANCE(obj)->cls->fields, nm, &slot)) return AS_INSTANCE(obj)->fields[slot.as.i];
    }
    if (IS_KIND(obj, MCS_O_CLASS)) { if (mcs_table_get_s(&AS_CLASS(obj)->statics, nm, &r)) return r; }
    mcs_class_t* cls = IS_KIND(obj, MCS_O_CLASS) ? AS_CLASS(obj) : mcs_class_of(vm, obj);
    mcs_value_t g;
    if (cls && mcs_cls_get(vm, cls, MCS_TAB_GETTERS, nm, &g)) mcs_call_internal(vm, g, obj, 0, NULL, &r);
    return r;
}
void mcs_set_field(mcs_vm_t* vm, mcs_value_t obj, const char* name, mcs_value_t v) {
    mcs_string_t* nm = mcs_intern_c(vm, name);
    if (IS_KIND(obj, MCS_O_INSTANCE)) {
        mcs_value_t slot;
        if (mcs_table_get_s(&AS_INSTANCE(obj)->cls->fields, nm, &slot)) { AS_INSTANCE(obj)->fields[slot.as.i] = v; return; }
    }
    if (IS_KIND(obj, MCS_O_CLASS)) { mcs_table_set(vm, &AS_CLASS(obj)->statics, OBJ_VAL(nm), v); return; }
    mcs_class_t* cls = mcs_class_of(vm, obj);
    mcs_value_t s;
    if (cls && mcs_cls_get(vm, cls, MCS_TAB_SETTERS, nm, &s)) mcs_call_internal(vm, s, obj, 1, &v, NULL);
}

/* ================================================================ lifecycle */
void mcs_config_default(mcs_config_t* cfg) {
    memset(cfg, 0, sizeof *cfg);
    cfg->stack_slots = MCS_DEFAULT_STACK;
    cfg->max_frames = MCS_DEFAULT_FRAMES;
    cfg->stdlib = MCS_LIB_ALL;
}

mcs_vm_t* mcs_new(const mcs_config_t* cfg_in) {
    mcs_config_t cfg;
    if (cfg_in) cfg = *cfg_in; else mcs_config_default(&cfg);
    if (!cfg.stack_slots) cfg.stack_slots = MCS_DEFAULT_STACK;
    if (!cfg.max_frames) cfg.max_frames = MCS_DEFAULT_FRAMES;
#if MCS_ENABLE_POOL_HEAP
    if (cfg.realloc_fn == mcs_pool_realloc) {
        if (!cfg.alloc_overhead) cfg.alloc_overhead = MCS_POOL_OVERHEAD;
        if (!cfg.temporary_realloc_fn) cfg.temporary_realloc_fn = mcs_pool_realloc_temporary;
    }
#endif
    mcs_vm_t* vm = cfg.realloc_fn ? (mcs_vm_t*)cfg.realloc_fn(cfg.alloc_ud, NULL, 0, sizeof(mcs_vm_t)) : (mcs_vm_t*)mcs_sys_realloc(NULL, NULL, 0, sizeof(mcs_vm_t));
    if (!vm) return NULL;
    memset(vm, 0, sizeof *vm);
    vm->cfg = cfg;
    vm->next_gc = MCS_GC_INITIAL;
    if (cfg.heap_limit && vm->next_gc > cfg.heap_limit / 2) vm->next_gc = cfg.heap_limit / 2;
    vm->hook_counter = MCS_HOOK_INTERVAL;
    vm->exc_value = mcs_null();
    for (int i = 0; i < MCS_MAX_PINS; i++) vm->pins[i] = mcs_null();
    memset(&vm->strings, 0, sizeof vm->strings);
    jmp_buf jb;
    vm->panic = &jb;
    if (setjmp(jb)) { vm->panic = NULL; mcs_free(vm); return NULL; }
    vm->gc_pause++;
#ifdef MCS_STACK_STRESS
    vm->stack_cap = 1;
#else
    vm->stack_cap = cfg.stack_slots < 32 ? cfg.stack_slots : 32;
#endif
    vm->stack = MCS_ALLOC(vm, mcs_value_t, vm->stack_cap);
    vm->sp = vm->stack; vm->stack_end = vm->stack + vm->stack_cap;
    vm->frame_cap = 1;
    vm->frames = MCS_ALLOC(vm, mcs_frame_t, vm->frame_cap);
    vm->s_ctor = mcs_intern_c(vm, ".ctor");
    vm->s_init = mcs_intern_c(vm, "$init");
    vm->s_tostring = mcs_intern_c(vm, "ToString");
    vm->s_message = mcs_intern_c(vm, "Message");
    vm->s_item = mcs_intern_c(vm, "Item");
    vm->s_main = mcs_intern_c(vm, "Main");
    vm->s_key = mcs_intern_c(vm, "Key");
    vm->s_value = mcs_intern_c(vm, "Value");
    vm->s_length = mcs_intern_c(vm, "Length");
    vm->s_count = mcs_intern_c(vm, "Count");
    vm->s_equals = mcs_intern_c(vm, "Equals");
    mcs_open_libs(vm, cfg.stdlib);
    vm->gc_pause--;
    vm->panic = NULL;
    return vm;
}

void mcs_free(mcs_vm_t* vm) {
    if (!vm) return;
#if MCS_ENABLE_LVGL
    /* Detach callbacks and release LVGL objects while VM values are still alive. */
    mcs_lvgl_close_lib(vm);
#endif
    vm->gc_pause++;
    native_args_restore(vm, NULL);
    mcs_free_objects(vm);
    mcs_lazy_free(vm);
    mcs_strset_free(vm, &vm->strings);
    mcs_table_free(vm, &vm->tuple_classes);
    MCS_FREE(vm, mcs_value_t, vm->globals, vm->global_cap);
    MCS_FREE(vm, mcs_string_t*, vm->global_names, vm->global_cap);
    if (vm->stack) MCS_FREE(vm, mcs_value_t, vm->stack, vm->stack_cap);
    if (vm->frames) MCS_FREE(vm, mcs_frame_t, vm->frames, vm->frame_cap);
    if (vm->roots_more) MCS_FREE(vm, mcs_value_t, vm->roots_more, vm->roots_more_cap);
    if (vm->cfg.realloc_fn) vm->cfg.realloc_fn(vm->cfg.alloc_ud, vm, sizeof(mcs_vm_t), 0);
    else mcs_sys_realloc(NULL, vm, sizeof(mcs_vm_t), 0);
}
void* mcs_user_data(mcs_vm_t* vm) { return vm->cfg.user_data; }
