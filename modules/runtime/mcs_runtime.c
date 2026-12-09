/* MicroCS - complete firmware runtime: VM + filesystem + HAL + scheduler + REPL/shell. */
#include "mcs_runtime.h"
#if MCS_ENABLE_LVGL
#include "mcs_lvgl.h"
#endif
#if MCS_ENABLE_RUNTIME
#include <string.h>
#include "mcs_threads.h"
#include "mcs_native_internal.h"

/* Every callback gets the runtime itself as user data, so the board glue keeps
 * its own ud pointers (console.ud, time_ud, ud). */
static bool rt_has_input(const mcs_runtime_t* rt) {
    return rt->cfg.console.read && rt->cfg.mode != MCS_RUNTIME_HEADLESS;
}
static void rt_write_raw(void* ud, const char* s, size_t n) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    if (rt->cfg.console.write) rt->cfg.console.write(rt->cfg.console.ud, s, n);
}
#if MCS_ENABLE_THREADS
/* threads print whole lines under the console lock; the main VM takes it too */
static void rt_write(void* ud, const char* s, size_t n) {
    mcs_threads_console_lock();
    rt_write_raw(ud, s, n);
    mcs_threads_console_unlock();
}
static void rt_binary_lock(void* ud) { (void)ud; mcs_threads_console_lock(); }
static void rt_binary_unlock(void* ud) { (void)ud; mcs_threads_console_unlock(); }
#if MCS_ENABLE_POOL_HEAP
/* the pool is shared by the main VM, the RAM filesystem and thread heaps once a
 * thread runs; before that there is nobody to race with */
static void* rt_pool_realloc(void* pool, void* p, size_t o, size_t n) {
    if (!mcs_threads_active()) return mcs_pool_realloc(pool, p, o, n);
    mcs_threads_heap_lock();
    void* r = mcs_pool_realloc(pool, p, o, n);
    mcs_threads_heap_unlock();
    return r;
}
static void* rt_pool_temporary_realloc(void* pool, void* p, size_t o, size_t n) {
    if (!mcs_threads_active()) return mcs_pool_realloc_temporary(pool, p, o, n);
    mcs_threads_heap_lock();
    void* r = mcs_pool_realloc_temporary(pool, p, o, n);
    mcs_threads_heap_unlock();
    return r;
}
#endif
#else
#define rt_write rt_write_raw
#endif
#if MCS_ENABLE_POOL_HEAP && !MCS_ENABLE_THREADS
#define rt_pool_realloc mcs_pool_realloc
#define rt_pool_temporary_realloc mcs_pool_realloc_temporary
#endif
static uint32_t rt_ticks(void* ud) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    return rt->cfg.ticks ? rt->cfg.ticks(rt->cfg.time_ud) : 0;
}
static void rt_delay(void* ud, uint32_t ms) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    if (rt->cfg.delay) rt->cfg.delay(rt->cfg.time_ud, ms);
}
static int rt_read(void* ud, uint8_t* b, size_t n, uint32_t timeout_ms) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    if (rt_has_input(rt)) return rt->cfg.console.read(rt->cfg.console.ud, b, n, timeout_ms);
    if (timeout_ms) rt_delay(rt, timeout_ms);      /* headless: just pass the time */
    return 0;
}
/* Console.ReadLine: what the user types on the console (see mcs_shell_readline) */
static int rt_readline(void* ud, char* buf, size_t cap) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    return rt_has_input(rt) ? mcs_shell_readline(&rt->shell, buf, cap) : -1;
}
static int rt_hook(mcs_vm_t* vm, void* ud) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    if (rt->cfg.idle) rt->cfg.idle(rt->cfg.ud);
    return rt_has_input(rt) ? mcs_shell_poll_break(vm) : 0;
}

static void rt_memory_info(void* ud, mcs_shell_memory_t* st) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    memset(st, 0, sizeof *st);
#if MCS_ENABLE_POOL_HEAP
    if (rt->cfg.heap_size) {
#if MCS_ENABLE_THREADS
        mcs_threads_heap_lock();
#endif
        mcs_pool_stats(&rt->pool, &st->pool);
        st->pool_policy = rt->pool.dynamic
            ? (rt->pool.dynamic->sealed ? "acquire_at_start" : "on_demand") : "static";
        if (rt->pool.dynamic) {
            st->pool_committed = rt->pool.dynamic->committed;
            st->pool_limit = rt->pool.dynamic->limit;
            st->pool_regions = rt->pool.dynamic->count;
            if (rt->pool.dynamic->sealed) st->has_budget = true;
            if (rt->cfg.heap_headroom) {
                st->has_headroom = true;
                rt->cfg.heap_headroom(rt->pool.dynamic->provider->ud, &st->headroom);
                st->growth_estimate = mcs_pool_growth_estimate(&rt->pool, &st->headroom);
                st->has_budget = true;
            }
        } else {
            st->has_budget = true; /* static capacity is already physically backed */
        }
        if (st->has_budget) {
            st->budget_free = st->pool.free + st->growth_estimate;
            mcs_mem_stats_t tracked; memset(&tracked, 0, sizeof tracked);
            mcs_mem_stats(rt->vm, &tracked);
            if (tracked.heap_limit) {
                size_t left = tracked.heap_limit > tracked.bytes_in_use
                    ? tracked.heap_limit - tracked.bytes_in_use : 0;
                if (st->budget_free > left) st->budget_free = left;
            }
            st->budget_total = st->pool.used + st->budget_free;
        }
#if MCS_ENABLE_THREADS
        mcs_threads_heap_unlock();
#endif
        st->has_pool = true;
    }
#endif
#if MCS_ENABLE_HAL
    if (rt->cfg.hal && rt->cfg.hal->memory_info)
        st->has_device = rt->cfg.hal->memory_info(rt->cfg.hal->ctx, &st->device);
#endif
}

/* Recreate only VM-owned application state. The pool, mounted filesystems and
 * shell transport/queued input deliberately outlive each application. */
static int rt_new_vm(mcs_runtime_t* rt) {
    const mcs_runtime_cfg_t* cfg = &rt->cfg;
    mcs_config_t c;
    mcs_config_default(&c);
#if MCS_ENABLE_POOL_HEAP
    if (cfg->heap_size) {
        c.realloc_fn = rt_pool_realloc;
        c.temporary_realloc_fn = rt_pool_temporary_realloc;
        c.alloc_ud = &rt->pool;
        c.alloc_overhead = MCS_POOL_OVERHEAD; /* also when the allocator is thread-wrapped */
        size_t reserve = cfg->ramfs_size + 2048;   /* RAM fs + fragmentation slack */
        size_t capacity = cfg->heap_size;
        /* A partial startup acquisition is sealed: an unreachable requested
         * ceiling must not postpone GC beyond the physically owned pool.
         * Keep the backing ceiling/configuration unchanged for reporting and
         * on-demand pools, which may still grow. */
        if (rt->pool.dynamic && rt->pool.dynamic->sealed && capacity > rt->pool.size)
            capacity = rt->pool.size;
        c.heap_limit = capacity > reserve + 8192 ? capacity - reserve : capacity;
    }
#endif
    c.write_fn = rt_write;
    c.ticks_fn = rt_ticks;
    c.delay_fn = rt_delay;
    c.hook_fn = rt_hook;
    c.readline_fn = rt_readline;
    c.user_data = rt;
    if (cfg->stack_slots) c.stack_slots = cfg->stack_slots;
    if (cfg->max_frames) c.max_frames = cfg->max_frames;
    if (cfg->stdlib) c.stdlib = cfg->stdlib;
    rt->vm = mcs_new(&c);
    if (!rt->vm) return -1;
    mcs_vm_t* vm = rt->vm;
    if (cfg->time_limit_ms) { mcs_limits_t l; memset(&l, 0, sizeof l); l.time_ms = cfg->time_limit_ms; mcs_set_limits(vm, &l); }

    return 0;
}
static void rt_open_modules(void* ud) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    const mcs_runtime_cfg_t* cfg = &rt->cfg;
    mcs_vm_t* vm = rt->vm;
    struct mcs_vfs* vfs = rt->shell.vfs;
#if MCS_ENABLE_FS
    if (vfs) mcs_fs_open_lib(vm, vfs);
#endif
#if MCS_ENABLE_HAL
    if (cfg->hal) mcs_hal_open_lib_ex(vm, cfg->hal, cfg->async_lvgl ? MCS_HAL_NO_EVENTS : 0);
#endif
#if MCS_ENABLE_LVGL
    if (!cfg->async_lvgl) mcs_lvgl_open_lib(vm); /* firmware initialized LVGL */
#endif
#if MCS_ENABLE_SCHED
    mcs_sched_init(&rt->sched, vm, vfs, rt_ticks, rt);
    mcs_sched_open_lib(vm, &rt->sched);
#endif
#if MCS_ENABLE_THREADS
    {
        mcs_threads_cfg_t tc;
        memset(&tc, 0, sizeof tc);
        tc.vfs = vfs;
        tc.hal = cfg->hal;
        tc.write = rt_write_raw;            /* called with the console lock held */
        tc.write_ud = rt;
#if MCS_ENABLE_POOL_HEAP
        if (cfg->heap_size) { tc.heap_fn = rt_pool_realloc; tc.heap_ud = &rt->pool; }
#endif
        tc.setup = cfg->thread_setup;
        tc.ud = cfg->ud;
        tc.heap_size = cfg->thread_heap;
        tc.stack_size = cfg->thread_stack;
        tc.stdlib = cfg->stdlib;
        if (mcs_threads_init(&tc) == 0) mcs_threads_open_lib(vm);
    }
#endif
    if (cfg->setup) cfg->setup(vm, cfg->ud);

}
static void rt_free_vm(mcs_runtime_t* rt) {
    if (!rt->vm) return;
#if MCS_ENABLE_SCHED
    if (rt->sched.vm == rt->vm) mcs_sched_free(&rt->sched);
    memset(&rt->sched, 0, sizeof rt->sched);
#endif
#if MCS_ENABLE_LVGL
    mcs_lvgl_close_lib(rt->vm);
#endif
#if MCS_ENABLE_HAL
    mcs_hal_close_lib(rt->vm);
#endif
    mcs_free(rt->vm);
    rt->vm = NULL;
    rt->shell.vm = NULL;
    rt->shell.sched = NULL;
}
static int rt_attach_vm(mcs_runtime_t* rt) {
    if (rt_new_vm(rt)) return -1;
    if (mcs_protect_native(rt->vm, rt_open_modules, rt) || mcs_last_error(rt->vm)[0]) {
#if MCS_ENABLE_THREADS
        if (mcs_threads_shutdown(2000)) return -2;
#endif
        rt_free_vm(rt);
        return -1;
    }
    rt->shell.vm = rt->vm;
#if MCS_ENABLE_SCHED
    rt->shell.sched = &rt->sched;
#endif
    mcs_set_ext(rt->vm, MCS_EXT_SHELL, &rt->shell);
    return 0;
}
int mcs_runtime_reset_application(mcs_runtime_t* rt) {
    if (!rt || !rt->running) return -1;
#if MCS_ENABLE_THREADS
    /* Never free a VM/pool while an uncooperative worker is still using it. */
    if (mcs_threads_shutdown(2000)) return -2;
#endif
    rt_free_vm(rt);
#if MCS_ENABLE_POOL_HEAP
    mcs_pool_trim(&rt->pool); /* no live worker; RAM files remain owned */
#endif
    return rt_attach_vm(rt);
}
static int rt_prepare_application(void* ud) {
    return mcs_runtime_reset_application((mcs_runtime_t*)ud);
}

#if MCS_ENABLE_THREADS && MCS_ENABLE_LVGL
static void rt_gui_setup(mcs_vm_t* vm, void* ud) {
    mcs_runtime_t* rt = (mcs_runtime_t*)ud;
    if (!mcs_lvgl_open_lib(vm)) {
        mcs_raise(vm, "OutOfMemoryException", "cannot initialize LVGL in application task");
        return;
    }
    if (rt->cfg.setup) rt->cfg.setup(vm, rt->cfg.ud);
}
static void rt_gui_poll(mcs_vm_t* vm, void* ud) {
    (void)ud;
    /* A safepoint inside an LVGL callback (an event handler's loop): LVGL is mid-event
     * or mid-redraw. Neither the handler nor HAL events / jobs that create widgets may
     * run there; they get their turn when the callback returns. */
    if (mcs_lvgl_in_callback(vm)) return;
    mcs_lvgl_poll(vm);
#if MCS_ENABLE_HAL
    if (!mcs_has_exception(vm)) mcs_hal_poll(vm);
#endif
#if MCS_ENABLE_SCHED
    mcs_sched_t* sched = (mcs_sched_t*)mcs_get_ext(vm, MCS_EXT_SCHED);
    if (sched && !mcs_has_exception(vm)) mcs_sched_poll(sched);
#endif
}
#endif

int mcs_runtime_start(mcs_runtime_t* rt, const mcs_runtime_cfg_t* cfg) {
    memset(rt, 0, sizeof *rt);
    rt->cfg = *cfg;
#if !(MCS_ENABLE_THREADS && MCS_ENABLE_LVGL)
    if (cfg->async_lvgl) return -1;
#endif
    if (cfg->heap_policy != MCS_HEAP_GROW_ON_DEMAND && cfg->heap_policy != MCS_HEAP_ACQUIRE_AT_START) return -1;
    if (cfg->heap_policy == MCS_HEAP_ACQUIRE_AT_START && !cfg->heap_size) return -1;
#if MCS_ENABLE_POOL_HEAP
    if (cfg->heap_provider && (cfg->heap || !cfg->heap_size)) return -1;
    if (cfg->heap && cfg->heap_size) mcs_pool_init(&rt->pool, cfg->heap, cfg->heap_size);
    else if (cfg->heap_size && !mcs_pool_init_dynamic(&rt->pool, &rt->pool_dynamic,
        cfg->heap_provider ? cfg->heap_provider : mcs_pool_system_provider(), cfg->heap_size, 0)) return -1;
    if (rt->pool.dynamic && cfg->heap_policy == MCS_HEAP_ACQUIRE_AT_START &&
        !mcs_pool_acquire_at_start(&rt->pool)) {
        mcs_pool_destroy(&rt->pool);
        return -1;
    }
#else
    if (cfg->heap_provider || (!cfg->heap && cfg->heap_size) || cfg->heap_policy == MCS_HEAP_ACQUIRE_AT_START) return -1;
#endif
    struct mcs_vfs* vfs = NULL;
#if MCS_ENABLE_FS
    mcs_vfs_init(&rt->vfs);
#if MCS_ENABLE_POOL_HEAP
    if (cfg->heap_size) {
        /* Whole-file source/read buffers belong to the same physical budget,
         * not a hidden malloc allocation outside the VM pool. */
        rt->vfs.realloc_fn = rt_pool_temporary_realloc; rt->vfs.alloc_ud = &rt->pool;
    }
#endif
    int e = 1;
    if (cfg->fs_ops) e = mcs_vfs_mount(&rt->vfs, "/", cfg->fs_ops, cfg->fs_ctx, 0);
    else if (cfg->ramfs_size) {
#if MCS_ENABLE_POOL_HEAP
        if (cfg->heap_size) mcs_ramfs_init(&rt->ramfs, cfg->ramfs_size, rt_pool_realloc, &rt->pool);
        else
#endif
        mcs_ramfs_init(&rt->ramfs, cfg->ramfs_size, NULL, NULL);
        e = mcs_vfs_mount(&rt->vfs, "/", &mcs_ramfs_ops, &rt->ramfs, 0);
    }
    if (e == 0) {
        vfs = &rt->vfs;
        for (uint8_t i = 0; i < cfg->mount_count && cfg->mounts; i++) {
            const mcs_runtime_mount_t* m = &cfg->mounts[i];
            if (m->prefix && m->ops) (void)mcs_vfs_mount(&rt->vfs, m->prefix, m->ops, m->ctx, 0);
        }
    }
#endif
    rt->shell.vfs = vfs;
    if (rt_attach_vm(rt)) {
        mcs_runtime_stop(rt);
        return -1;
    }
    mcs_transport_t t;
    t.read = rt_read;
    t.write = rt_write;
    t.ud = rt;
    mcs_shell_init(&rt->shell, rt->vm, vfs,
#if MCS_ENABLE_SCHED
                   &rt->sched,
#else
                   NULL,
#endif
                   t);
#if MCS_ENABLE_THREADS
    rt->shell.binary_lock = rt_binary_lock;
    rt->shell.binary_unlock = rt_binary_unlock;
    rt->shell.binary_write = rt_write_raw;
    rt->shell.binary_ud = rt;
#if MCS_ENABLE_LVGL
    if (cfg->async_lvgl) {
        rt->shell.async_setup = rt_gui_setup;
        rt->shell.async_ud = rt;
        rt->shell.async_poll = rt_gui_poll;
        rt->shell.async_poll_ud = rt;
    }
#endif
#endif
    rt->shell.prepare_application = rt_prepare_application;
    rt->shell.application_ud = rt;
    rt->shell.memory_info = rt_memory_info;
    rt->shell.memory_ud = rt;
    rt->shell.echo = cfg->echo;
    rt->shell.repl = cfg->mode == MCS_RUNTIME_REPL;
#if MCS_ENABLE_XIP
    if (cfg->app_image && cfg->app_image_len) mcs_exec_image_xip(rt->vm, cfg->app_image, cfg->app_image_len);
#endif
    mcs_shell_boot(&rt->shell, cfg->run_boot_scripts);
    rt->running = true;
    return 0;
}

bool mcs_runtime_step(mcs_runtime_t* rt, uint32_t timeout_ms) {
    if (!rt->running) return false;
    if (rt->cfg.idle) rt->cfg.idle(rt->cfg.ud);
#if MCS_ENABLE_LVGL && MCS_LVGL_AUTO_HANDLER
    /* Without the application task the shell's VM owns LVGL. Its scripts only serviced
     * LVGL while they slept: once a GUI script returned (or between Studio commands) the
     * screen froze and its buttons, timers and animations were dead. */
    if (rt->vm && !rt->cfg.async_lvgl && mcs_get_ext(rt->vm, MCS_EXT_LVGL)) {
        uint32_t next = mcs_lvgl_poll(rt->vm);
        if (next < 2) next = 2;
        if (next < timeout_ms) timeout_ms = next;
    }
#endif
#if MCS_ENABLE_HAL
    if (rt->cfg.hal && timeout_ms > MCS_SLEEP_SLICE_MS) timeout_ms = MCS_SLEEP_SLICE_MS;
#endif
#if MCS_ENABLE_SCHED
    int32_t next = rt->vm ? mcs_sched_poll(&rt->sched) : -1;
    if (next >= 0 && (uint32_t)next < timeout_ms) timeout_ms = (uint32_t)next;
#endif
    /* the shell step polls the scheduler and the HAL event queue itself */
    if (!mcs_shell_step(&rt->shell, timeout_ms)) rt->running = false;
    return rt->running;
}

void mcs_runtime_stop(mcs_runtime_t* rt) {
#if MCS_ENABLE_THREADS
    if (mcs_threads_shutdown(2000)) return; /* do not free live workers' storage */
#endif
    rt_free_vm(rt);
#if MCS_ENABLE_LVGL
    mcs_lvgl_fs_unregister(rt->shell.vfs);   /* LVGL outlives the runtime's file system */
#endif
#if MCS_ENABLE_FS
    if (!rt->cfg.fs_ops && rt->cfg.ramfs_size) mcs_ramfs_free(&rt->ramfs);
#endif
#if MCS_ENABLE_POOL_HEAP
    if (rt->pool.dynamic) mcs_pool_destroy(&rt->pool);
#endif
    rt->running = false;
}

int mcs_runtime_run(mcs_runtime_t* rt, const mcs_runtime_cfg_t* cfg) {
    int r = mcs_runtime_start(rt, cfg);
    if (r) return r;
    while (mcs_runtime_step(rt, 100)) {}
    mcs_runtime_stop(rt);
    return 0;
}
#else
typedef int mcs_runtime_unused_t;   /* keep ISO C happy with an empty unit */
#endif
