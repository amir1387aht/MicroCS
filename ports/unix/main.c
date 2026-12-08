/* MicroCS command line tool for desktop hosts (Linux/macOS/Windows-MinGW).
 *
 *   mcs script.cs            run a C# file
 *   mcs app.mcsb             run a precompiled bytecode image
 *   mcs -c script.cs -o out.mcsb [-s]   compile to bytecode (-s strips line info)
 *   mcs -C script.cs -o out.h [-n name] compile to a C header (const array for flash)
 *   mcs -d script.cs         disassemble
 *   mcs -e "code"            run code from the command line
 *   mcs                      interactive REPL
 *   mcs --shell              standalone runtime / script manager on stdin+stdout
 *   options: --heap N (bytes, hard limit), --stack N (slots), --stats, see usage()
 * Built with -DMCS_OS=MCS_OS_POSIX (make OS=posix) scripts can also start OS threads
 * (Thread.Start / Thread.Run / Channel, docs/THREADS.md). */
#include "mcs.h"
#include "mcs_vfs.h"
#include "mcs_hal.h"
#include "mcs_sched.h"
#include "mcs_shell.h"
#include "mcs_threads.h"
#include "mcs_net.h"
#include "mcs_ble.h"
#ifdef __NuttX__
#include <nuttx/config.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#if MCS_ENABLE_HAL && defined(CONFIG_INTERPRETERS_MICROCS_GPIO)
#include "../nuttx/mcs_port_nuttx.h"
#endif
#endif
/* `--lvgl`: the in-memory test display of mcs_lvgl_host.c, a host tool. The NuttX app does
 * not build that file (a NuttX firmware sets up its own display), so it has no --lvgl. */
#if MCS_ENABLE_LVGL && !defined(__NuttX__)
#define MCS_HOST_LVGL 1
#else
#define MCS_HOST_LVGL 0
#endif
#if MCS_HOST_LVGL
#include "mcs_lvgl.h"
int mcs_lvgl_host_init(mcs_vm_t* vm, int w, int h);   /* mcs_lvgl_host.c */
void mcs_lvgl_host_poll(mcs_vm_t* vm);
static int g_lvgl_w, g_lvgl_h;
#if MCS_ENABLE_THREADS
static void gui_worker_setup(mcs_vm_t* vm, void* ud) {
    (void)ud;
    mcs_lvgl_host_init(vm, g_lvgl_w, g_lvgl_h);
}
static void gui_worker_poll(mcs_vm_t* vm, void* ud) {
    (void)ud;
    if (mcs_lvgl_in_callback(vm)) return;   /* LVGL is mid-event: no handler, events or jobs */
    mcs_lvgl_host_poll(vm);
#if MCS_ENABLE_HAL
    if (!mcs_has_exception(vm)) mcs_hal_poll(vm);
#endif
#if MCS_ENABLE_SCHED
    mcs_sched_t* sched = (mcs_sched_t*)mcs_get_ext(vm, MCS_EXT_SCHED);
    if (sched && !mcs_has_exception(vm)) mcs_sched_poll(sched);
#endif
}
#endif
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#if MCS_ENABLE_NET && MCS_NET_SIM
static mcs_net_t g_net;
#endif
#if MCS_ENABLE_BLE && MCS_BLE_SIM
static mcs_ble_t g_ble;
#endif
#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

static volatile int g_interrupted;
static mcs_vm_t* g_vm;
#if MCS_ENABLE_SHELL
static bool g_shell;
#endif

static void on_sigint(int sig) { (void)sig; g_interrupted = 1; if (g_vm) mcs_request_abort(g_vm); }

/* NuttX runs `mcs` SCHED_FIFO at its NSH priority without time slicing: a busy script
 * starved every lower-priority task (low-priority work queue, network stack, other apps)
 * until it ended. Block for a tick now and then, as the RTOS thread VMs do. */
#ifndef MCS_MAIN_REST_MS
#if defined(__NuttX__)
#define MCS_MAIN_REST_MS 50
#else
#define MCS_MAIN_REST_MS 0
#endif
#endif
static uint32_t ticks(void* ud);
static void delay(void* ud, uint32_t ms);
static int hook(mcs_vm_t* vm, void* ud) {
    (void)ud;
#if MCS_MAIN_REST_MS > 0
    static uint32_t rest_at;
    uint32_t now = ticks(NULL);
    if ((uint32_t)(now - rest_at) >= MCS_MAIN_REST_MS) { rest_at = now; delay(NULL, 1); }
#endif
#if MCS_ENABLE_SHELL
    if (g_shell && mcs_shell_poll_break(vm)) return 1;
#else
    (void)vm;
#endif
    return g_interrupted ? 1 : 0;
}
#if MCS_ENABLE_SHELL
/* Console.ReadLine: from the shell's input queue in --shell / --repl mode, else stdin */
static mcs_shell_t* g_sh;
static int readline_cb(void* ud, char* buf, size_t cap) {
    (void)ud;
    if (g_sh) return mcs_shell_readline(g_sh, buf, cap);
#if MCS_ENABLE_STDIO
    if (!fgets(buf, (int)cap, stdin)) return -1;
    return (int)strlen(buf);
#else
    return -1;
#endif
}
#endif

static uint32_t ticks(void* ud) {
    (void)ud;
#if defined(_WIN32)
    return (uint32_t)GetTickCount();
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
#endif
}
static void delay(void* ud, uint32_t ms) {
    (void)ud;
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

static char* read_file(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "mcs: cannot open '%s'\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* buf = (char*)malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); fprintf(stderr, "mcs: read error\n"); return NULL; }
    buf[n] = 0;
    fclose(f);
    if (len) *len = (size_t)n;
    return buf;
}

static bool ends_with(const char* s, const char* suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}

static int result_code(mcs_result_t r) { return r == MCS_OK ? 0 : r == MCS_ERR_COMPILE ? 2 : r == MCS_ERR_ABORTED ? 130 : 1; }

/* ------------------------------------------------------------ REPL */
static __attribute__((unused)) bool balanced(const char* s) {
    int depth = 0; bool str = false, chr = false;
    for (const char* p = s; *p; p++) {
        if (str) { if (*p == '\\' && p[1]) p++; else if (*p == '"') str = false; continue; }
        if (chr) { if (*p == '\\' && p[1]) p++; else if (*p == '\'') chr = false; continue; }
        if (*p == '"') str = true; else if (*p == '\'') chr = true;
        else if (*p == '{' || *p == '(' || *p == '[') depth++;
        else if (*p == '}' || *p == ')' || *p == ']') depth--;
    }
    return depth <= 0;
}

/* Feature stubs so the CLI builds with any mcs_config.h combination */
static __attribute__((unused)) mcs_result_t mcs_cli_missing(mcs_vm_t* vm, const char* what) {
    (void)vm; fprintf(stderr, "mcs: built without %s\n", what); return MCS_ERR_COMPILE;
}
#if !MCS_ENABLE_COMPILER
#define mcs_exec_source(vm, n, s) ((void)(n), (void)(s), mcs_cli_missing(vm, "the compiler (MCS_ENABLE_COMPILER)"))
#endif
#if !(MCS_ENABLE_COMPILER && MCS_ENABLE_BYTECODE_SAVE)
#ifndef MCS_IMAGE_STRIP
#define MCS_IMAGE_STRIP  1u
#define MCS_IMAGE_NO_OPT 2u
#endif
static mcs_result_t mcs_compile_image_ex(mcs_vm_t* vm, const char* n, const char* s, unsigned fl, uint8_t** img, size_t* len) {
    (void)n; (void)s; (void)fl; *img = NULL; *len = 0;
    return mcs_cli_missing(vm, "image output (MCS_ENABLE_BYTECODE_SAVE)");
}
#define mcs_free_image(vm, img) ((void)(vm), (void)(img))
#endif
#if !(MCS_ENABLE_DISASM && MCS_ENABLE_COMPILER)
#define mcs_disassemble_source(vm, n, s) ((void)(n), (void)(s), mcs_cli_missing(vm, "the disassembler (MCS_ENABLE_DISASM)"))
#endif
#if !MCS_ENABLE_BYTECODE_LOAD
#define mcs_exec_image(vm, d, n) ((void)(d), (void)(n), mcs_cli_missing(vm, "image loading (MCS_ENABLE_BYTECODE_LOAD)"))
#define mcs_exec_image_xip(vm, d, n) mcs_exec_image(vm, d, n)
#endif

static void repl(mcs_vm_t* vm) {
    printf("MicroCS %s - C# for microcontrollers. Type 'exit' to quit.\n", MCS_VERSION_STRING);
    char line[1024];
    size_t cap = 4096, len = 0;
    char* src = (char*)malloc(cap);
    for (;;) {
        fputs(len ? "... " : "> ", stdout);
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) break;
        if (!len && (!strcmp(line, "exit\n") || !strcmp(line, "quit\n"))) break;
        size_t n = strlen(line);
        if (len + n + 2 > cap) { cap = (len + n) * 2 + 2; src = (char*)realloc(src, cap); }
        memcpy(src + len, line, n + 1);
        len += n;
#if MCS_ENABLE_SHELL
        if (!mcs_repl_complete(src, len)) continue;
        char* tmp = (char*)malloc(len + 64);
        int pn = mcs_repl_prepare(src, len, tmp, len + 64);
        char* code = pn < 0 ? src : tmp;
#else
        if (!balanced(src)) continue;
        /* bare expression? print its value */
        size_t e = len;
        while (e && (src[e - 1] == '\n' || src[e - 1] == ' ' || src[e - 1] == '\r')) e--;
        char* code = src;
        char* tmp = NULL;
        if (e && src[e - 1] != ';' && src[e - 1] != '}') {
            tmp = (char*)malloc(e + 64);
            snprintf(tmp, e + 64, "Console.WriteLine(%.*s);", (int)e, src);
            code = tmp;
        }
#endif
        g_interrupted = 0;
        mcs_exec_source(vm, "<repl>", code);
        free(tmp);
        len = 0; src[0] = 0;
    }
    free(src);
    putchar('\n');
}

/* ------------------------------------------------------------ C header output */
static int write_header(const char* out, const char* name, const uint8_t* img, size_t n) {
    FILE* f = out ? fopen(out, "w") : stdout;
    if (!f) { fprintf(stderr, "mcs: cannot write '%s'\n", out); return 1; }
    fprintf(f, "/* Generated by mcs %s - MicroCS bytecode image */\n#include <stdint.h>\n#include <stddef.h>\n", MCS_VERSION_STRING);
    fprintf(f, "static const uint8_t %s[%zu] __attribute__((aligned(4))) = {\n", name, n);
    for (size_t i = 0; i < n; i++) fprintf(f, "%s0x%02x,%s", i % 16 == 0 ? "    " : "", img[i], i % 16 == 15 || i + 1 == n ? "\n" : " ");
    fprintf(f, "};\nstatic const size_t %s_len = %zu;\n", name, n);
    if (out) fclose(f);
    return 0;
}

static void usage(void) {
    fprintf(stderr,
        "usage: mcs [options] [file.cs | file.mcsb] [args]\n"
        "  -c FILE      compile to bytecode image (.mcsb)\n"
        "  -C FILE      compile to C header with a const byte array\n"
        "  -o OUT       output path for -c / -C\n"
        "  -n NAME      array name for -C (default: mcs_app)\n"
        "  -s           strip debug line info from images\n"
        "  -O0          do not optimize the image (for VMs built with MCS_ENABLE_SUPEROPS=0)\n"
        "  -d FILE      disassemble\n"
        "  -e CODE      execute code string\n"
        "  --heap N     heap limit in bytes (emulate a small MCU)\n"
        "  --stack N    value stack slots\n"
        "  --stats      print memory statistics at exit\n"
#if MCS_HOST_LVGL
        "  --lvgl[=WxH] LVGL on an in-memory display (default 320x240) with a simulated pointer\n"
#endif
        "  --xip        run .mcsb images in place (no code copy, see mcs_exec_image_xip)\n"
        "  --fs DIR     mount host directory DIR at / for File/Directory (default: .)\n"
        "  --ramfs N    mount an N-byte RAM filesystem at / instead\n"
        "  --no-fs      no filesystem (File/Directory unavailable)\n"
        "  --ro         mount the filesystem read-only\n"
        "  --sim        simulated board with every peripheral (--sim-log traces it,\n"
        "               --sim-virtual uses a deterministic virtual clock for timers)\n"
        "  --oled[=SPEC] with --sim: an SSD1306 128x64 OLED at I2C 0x3C whose frames are\n"
        "               drawn on stderr; SPEC: comma list of sh1106, 128x32, 0x3D (U8g2 etc.)\n"
        "  --time-limit MS, --step-limit N   abort a run that exceeds the budget\n"
        "  --run-for MS stop the job scheduler after MS (default: until no jobs or Ctrl-C)\n"
        "  --shell      standalone runtime: boot scripts, jobs, script upload protocol\n"
        "  --repl       like --shell but starts at the interactive C# prompt (the device REPL)\n"
        "  --no-boot    with --shell/--repl: do not run /boot.cs, /jobs.cfg, /main.cs\n"
        "  --echo       with --shell/--repl: echo typed input like a device on a raw UART\n"
        "  --features   print compile-time features and exit\n"
        "  -v           version\n");
}

static void print_features(void) {
    static const struct { uint32_t bit; const char* name; } f[] = {
        { MCS_FEAT_COMPILER, "compiler" }, { MCS_FEAT_IMAGE_LOAD, "image-load" }, { MCS_FEAT_IMAGE_SAVE, "image-save" },
        { MCS_FEAT_FLOAT, "float" }, { MCS_FEAT_DOUBLE, "double" }, { MCS_FEAT_INT64, "int64" },
        { MCS_FEAT_LINES, "lines" }, { MCS_FEAT_DISASM, "disasm" }, { MCS_FEAT_LIST, "list" }, { MCS_FEAT_DICT, "dict" },
        { MCS_FEAT_FS, "fs" }, { MCS_FEAT_HAL, "hal" }, { MCS_FEAT_SCHED, "sched" }, { MCS_FEAT_SHELL, "shell" }, { MCS_FEAT_NET, "net" }, { MCS_FEAT_BLE, "ble" },
    };
    uint32_t m = mcs_features();
    printf("MicroCS %s, %d-bit values:", MCS_VERSION_STRING, (int)(sizeof(mcs_value_t) * 8));
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++) if (m & f[i].bit) printf(" %s", f[i].name);
#if MCS_ENABLE_U8G2
    printf(" u8g2");
#endif
#if MCS_HOST_LVGL
    printf(" lvgl");
#endif
    putchar('\n');
}

#if MCS_ENABLE_SHELL
#if defined(_WIN32)
#error "the --shell transport uses poll(); provide a Windows transport"
#endif
#include <poll.h>
static int stdio_read(void* ud, uint8_t* buf, size_t n, uint32_t timeout_ms) {
    (void)ud;
    fflush(stdout);
    struct pollfd p = { 0, POLLIN, 0 };
    int r = poll(&p, 1, (int)timeout_ms);
    if (r <= 0) return 0;
    ssize_t k = read(0, buf, n);
    return k <= 0 ? -1 : (int)k;
}
static void stdio_write(void* ud, const char* s, size_t n) { (void)ud; fwrite(s, 1, n, stdout); }
static mcs_transport_t stdio_transport(void) { mcs_transport_t t = { stdio_read, stdio_write, NULL }; return t; }
#endif

#if MCS_ENABLE_FS
static mcs_vfs_t g_vfs;
static mcs_posixfs_t g_posixfs;
static mcs_ramfs_t g_ramfs;
#endif
#if MCS_ENABLE_HAL
static mcs_hal_t g_hal;
static bool g_hal_active;
#if MCS_ENABLE_BLE && MCS_BLE_SIM
static int (*g_sim_poll)(void* ctx, mcs_hal_event_t* ev);
/* the simulated BLE peers send their periodic notifications from the HAL poll */
static int ble_sim_poll(void* ctx, mcs_hal_event_t* ev) {
    mcs_ble_sim_tick(ticks(NULL));
    return g_sim_poll ? g_sim_poll(ctx, ev) : 0;
}
#endif
static mcs_hal_sim_t g_sim;
static void sim_log(void* ud, const char* s, size_t n) { (void)ud; fwrite(s, 1, n, stderr); }
static mcs_sim_oled_t g_oled;
static uint32_t g_oled_shown = (uint32_t)-1;
static void oled_show(void* ud, const mcs_sim_oled_t* o) {
    (void)ud;
    static char buf[(128 + 3) * 3 * 34 + 64];
    size_t n = mcs_sim_oled_render(o, buf, sizeof buf);
    fflush(stdout);
    fprintf(stderr, "[oled 0x%02X frame %u]\n", o->addr, (unsigned)o->frames);
    fwrite(buf, 1, n, stderr);
    g_oled_shown = o->bytes;
}
static void oled_spec(const char* spec) {
    g_oled.addr = 0x3C; g_oled.width = 128; g_oled.height = 64;
    while (spec && *spec) {
        if (!strncmp(spec, "sh1106", 6)) g_oled.sh1106 = 1;
        else if (!strncmp(spec, "ssd1306", 7)) g_oled.sh1106 = 0;
        else if (!strncmp(spec, "128x32", 6)) g_oled.height = 32;
        else if (!strncmp(spec, "128x64", 6)) g_oled.height = 64;
        else if (!strncmp(spec, "0x", 2)) g_oled.addr = (uint8_t)strtol(spec, NULL, 16);
        else fprintf(stderr, "mcs: unknown --oled option '%s'\n", spec);
        spec = strchr(spec, ',');
        if (spec) spec++;
    }
}
static uint32_t sim_clock_us(void* ud) {
    (void)ud;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u);
}
#endif
#if MCS_ENABLE_SCHED
static mcs_sched_t g_sched;
#endif
#if MCS_ENABLE_THREADS
/* console output of the main VM and of the threads, one call at a time */
static void out_write(void* ud, const char* s, size_t n) { (void)ud; fwrite(s, 1, n, stdout); fflush(stdout); }
static void locked_write(void* ud, const char* s, size_t n) {
    mcs_threads_console_lock();
    out_write(ud, s, n);
    mcs_threads_console_unlock();
}
#if MCS_ENABLE_SHELL
/* the shell's binary transfers (no shell, e.g. the mcu profile: unused) */
static void binary_lock(void* ud) { (void)ud; mcs_threads_console_lock(); }
static void binary_unlock(void* ud) { (void)ud; mcs_threads_console_unlock(); }
#endif
#endif

#if defined(__NuttX__) && !defined(CONFIG_BUILD_KERNEL)
/* NuttX flat / protected builds: one copy of this program's globals for every run, set up
 * once at power-up, and nothing freed when the task ends (NuttX docs: "Linux Processes vs
 * NuttX Tasks"). Two `mcs` at once would share the VM, filesystem and scheduler. */
static pid_t g_owner_pid;
static bool instance_claim(void) {
    pid_t me = getpid(), owner = g_owner_pid;
    if (owner && owner != me && (kill(owner, 0) == 0 || errno != ESRCH)) {
        fprintf(stderr, "mcs: already running (task %d) - this NuttX build runs one mcs at a time\n", (int)owner);
        return false;
    }
    g_owner_pid = me;            /* a previous mcs that was killed left its claim behind */
    return true;
}
static void instance_release(void) { if (g_owner_pid == getpid()) g_owner_pid = 0; }
#else
static bool instance_claim(void) { return true; }
static void instance_release(void) { }
#endif
/* not "mcs_main": NuttX builds every app with -Dmain=<progname>_main, i.e. main -> mcs_main */
static int mcs_run_main(int argc, char** argv);
int main(int argc, char** argv) {
    if (!instance_claim()) return 1;
    int rc = mcs_run_main(argc, argv);
    instance_release();
    return rc;
}

static int mcs_run_main(int argc, char** argv) {
    /* Reset every global this program relies on: on NuttX (flat build) the values of the
     * previous run are still there. A Ctrl-C used to stay set (every later script aborted
     * at once), `--shell` left Console.ReadLine reading through the freed shell VM,
     * `--lvgl` and the OLED options stuck. */
    g_interrupted = 0; g_vm = NULL;
#if MCS_ENABLE_SHELL
    g_shell = false; g_sh = NULL;
#endif
#if MCS_HOST_LVGL
    g_lvgl_w = g_lvgl_h = 0;
#endif
#if MCS_ENABLE_HAL
    memset(&g_oled, 0, sizeof g_oled); g_oled_shown = (uint32_t)-1; g_hal_active = false;
#endif
    const char *compile = NULL, *compile_h = NULL, *out = NULL, *disasm = NULL, *code = NULL, *file = NULL, *name = "mcs_app";
    bool strip = false, stats = false, xip = false, no_opt = false;
    char* xip_data = NULL;
    size_t heap = 0; uint32_t stack = 0;
    const char* fs_dir = ".";
#if defined(__NuttX__)
    char cwd[128];                          /* "." does not resolve in a NuttX task: use its working directory */
    if (getcwd(cwd, sizeof cwd)) fs_dir = cwd;
#endif
    size_t ramfs = 0;
    bool oled = false;
    bool no_fs = false, ro = false, sim = false, sim_log_on = false, sim_virtual = false, shell = false, repl_mode = false, boot = true, echo = false;
    mcs_limits_t limits = { 0, 0 };
    uint32_t run_for = 0;
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!strcmp(a, "-c") && i + 1 < argc) compile = argv[++i];
        else if (!strcmp(a, "-C") && i + 1 < argc) compile_h = argv[++i];
        else if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-n") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(a, "-d") && i + 1 < argc) disasm = argv[++i];
        else if (!strcmp(a, "-e") && i + 1 < argc) code = argv[++i];
        else if (!strcmp(a, "-s")) strip = true;
        else if (!strcmp(a, "-O0")) no_opt = true;
        else if (!strcmp(a, "--stats")) stats = true;
#if MCS_HOST_LVGL
        else if (!strncmp(a, "--lvgl", 6) && (a[6] == 0 || a[6] == '=')) { g_lvgl_w = 320; g_lvgl_h = 240; if (a[6] == '=') sscanf(a + 7, "%dx%d", &g_lvgl_w, &g_lvgl_h); }
#endif
        else if (!strcmp(a, "--xip")) xip = true;
        else if (!strcmp(a, "--heap") && i + 1 < argc) heap = (size_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--stack") && i + 1 < argc) stack = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--fs") && i + 1 < argc) fs_dir = argv[++i];
        else if (!strcmp(a, "--ramfs") && i + 1 < argc) ramfs = (size_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--no-fs")) no_fs = true;
        else if (!strcmp(a, "--ro")) ro = true;
        else if (!strcmp(a, "--sim")) sim = true;
        else if (!strcmp(a, "--sim-log")) sim = sim_log_on = true;
        else if (!strcmp(a, "--sim-virtual")) sim = sim_virtual = true;
#if MCS_ENABLE_HAL
        else if (!strcmp(a, "--oled") || !strncmp(a, "--oled=", 7)) { sim = true; oled = true; oled_spec(a[6] == '=' ? a + 7 : NULL); }
#endif
        else if (!strcmp(a, "--time-limit") && i + 1 < argc) limits.time_ms = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--step-limit") && i + 1 < argc) limits.steps = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--run-for") && i + 1 < argc) run_for = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--shell")) shell = true;
        else if (!strcmp(a, "--repl")) shell = repl_mode = true;
        else if (!strcmp(a, "--no-boot")) boot = false;
        else if (!strcmp(a, "--echo")) echo = true;
        else if (!strcmp(a, "--features")) { print_features(); return 0; }
        else if (!strcmp(a, "-v") || !strcmp(a, "--version")) { printf("MicroCS %s\n", MCS_VERSION_STRING); return 0; }
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(); return 0; }
        else if (a[0] == '-' && a[1]) { usage(); return 64; }
        else { file = a; break; }
    }
    (void)echo;                              /* only used by the shell */

    mcs_config_t cfg;
    mcs_config_default(&cfg);
    cfg.hook_fn = hook;
#if MCS_ENABLE_SHELL
    cfg.readline_fn = readline_cb;
#endif
    cfg.ticks_fn = ticks;
    cfg.delay_fn = delay;
    cfg.heap_limit = heap;
    if (stack) cfg.stack_slots = stack;
#if MCS_ENABLE_SHELL
    if (shell) cfg.error_fn = stdio_write;   /* everything goes over the transport */
#endif
#if MCS_ENABLE_THREADS
    if (!cfg.error_fn) cfg.write_fn = locked_write;
#endif
    mcs_vm_t* vm = mcs_new(&cfg);
    if (!vm) { fprintf(stderr, "mcs: cannot create VM\n"); return 1; }
    /* every exit from here on goes through `done`: on NuttX nothing is freed for us */
    int rc = 0;
    bool sched_on = false;
    (void)sched_on;                         /* without the scheduler */
    g_vm = vm;
    signal(SIGINT, on_sigint);
    mcs_set_limits(vm, &limits);
#if MCS_ENABLE_FS
    mcs_vfs_t* vfs = NULL;
    if (!no_fs) {
        mcs_vfs_init(&g_vfs);
        int e;
        if (ramfs) { mcs_ramfs_init(&g_ramfs, ramfs, NULL, NULL); e = mcs_vfs_mount(&g_vfs, "/", &mcs_ramfs_ops, &g_ramfs, ro ? MCS_VFS_RDONLY : 0); }
        else if ((e = mcs_posixfs_init(&g_posixfs, fs_dir)) == 0) e = mcs_vfs_mount(&g_vfs, "/", &mcs_posixfs_ops, &g_posixfs, ro ? MCS_VFS_RDONLY : 0);
        if (e) { fprintf(stderr, "mcs: cannot mount '%s': %s\n", ramfs ? "ramfs" : fs_dir, mcs_vfs_strerror(e)); rc = 1; goto done; }
        vfs = &g_vfs;
        mcs_fs_open_lib(vm, vfs);
    }
#else
    (void)fs_dir; (void)ramfs; (void)no_fs; (void)ro;
#endif
#if MCS_ENABLE_NET && MCS_NET_SIM
    if (sim) { mcs_net_sim_init(&g_net); mcs_net_set(&g_net); }      /* simulated Wi-Fi radio */
#endif
#if MCS_ENABLE_HAL
    g_hal_active = false;
    if (sim) {
        g_sim.log = sim_log_on ? sim_log : NULL;
        g_sim.clock_us = sim_virtual ? NULL : sim_clock_us;   /* virtual: 1 ms per event poll, deterministic */
        mcs_hal_sim_init(&g_hal, &g_sim);
#if MCS_ENABLE_BLE && MCS_BLE_SIM
        mcs_ble_sim_init(&g_ble); mcs_ble_set(&g_ble);          /* simulated Bluetooth LE radio */
        g_sim_poll = g_hal.poll_event; g_hal.poll_event = ble_sim_poll;
#endif
        if (oled) { g_oled.on_frame = oled_show; mcs_hal_sim_attach_oled(&g_sim, &g_oled); }
        mcs_hal_open_lib_ex(vm, &g_hal,
#if MCS_ENABLE_THREADS && MCS_HOST_LVGL
            shell && g_lvgl_w > 0 ? MCS_HAL_NO_EVENTS :
#endif
            0);
        g_hal_active = true;
    }
#if defined(__NuttX__) && defined(CONFIG_INTERPRETERS_MICROCS_GPIO)
    else { mcs_nuttx_hal_init(&g_hal); mcs_hal_open_lib(vm, &g_hal); g_hal_active = true; }
#endif
#else
    (void)sim; (void)sim_log_on; (void)sim_virtual; (void)oled;
#endif
#if MCS_ENABLE_NET
#if MCS_ENABLE_HAL
    if (!sim) mcs_net_open_lib(vm, NULL);          /* sockets, Dns, Http on the host network */
#else
    mcs_net_open_lib(vm, mcs_net_get());
#endif
#endif
#if MCS_ENABLE_SCHED
#if MCS_ENABLE_FS
    sched_on = mcs_sched_init(&g_sched, vm, vfs, ticks, NULL) == 0;
#else
    sched_on = mcs_sched_init(&g_sched, vm, NULL, ticks, NULL) == 0;
#endif
    mcs_sched_open_lib(vm, &g_sched);
#else
    (void)run_for;
#endif

#if MCS_HOST_LVGL
    if (g_lvgl_w > 0 && mcs_lvgl_host_init(
#if MCS_ENABLE_THREADS && MCS_ENABLE_SHELL
            shell ? NULL : vm,
#else
            vm,
#endif
            g_lvgl_w, g_lvgl_h) != 0) { fprintf(stderr, "mcs: LVGL init failed\n"); rc = 1; goto done; }
#endif
#if MCS_ENABLE_THREADS
    {
        mcs_threads_cfg_t tc;
        memset(&tc, 0, sizeof tc);
#if MCS_ENABLE_FS
        tc.vfs = vfs;
#endif
#if MCS_ENABLE_HAL
        if (g_hal_active) tc.hal = &g_hal;
#endif
        tc.write = out_write;            /* called with the console lock held */
        if (mcs_threads_init(&tc) == 0) mcs_threads_open_lib(vm);
    }
#endif

    if (compile || compile_h) {
        const char* in = compile ? compile : compile_h;
        char* src = read_file(in, NULL);
        if (!src) { rc = 1; goto done; }
        uint8_t* img; size_t n;
        mcs_result_t r = mcs_compile_image_ex(vm, in, src, (strip ? MCS_IMAGE_STRIP : 0u) | (no_opt ? MCS_IMAGE_NO_OPT : 0u), &img, &n);
        free(src);
        /* compile errors were already reported through the error hook */
        if (r != MCS_OK) { if (r != MCS_ERR_COMPILE) fprintf(stderr, "%s\n", mcs_last_error(vm));
            rc = 2; goto done; }
        if (compile_h) rc = write_header(out, name, img, n);
        else {
            char def[512];
            if (!out) { snprintf(def, sizeof def, "%s", in); char* dot = strrchr(def, '.'); if (dot) *dot = 0; strncat(def, ".mcsb", sizeof def - strlen(def) - 1); out = def; }
            FILE* f = fopen(out, "wb");
            if (!f || !img || fwrite(img, 1, n, f) != n) { fprintf(stderr, "mcs: cannot write '%s'\n", out); rc = 1; }
            if (f) fclose(f);
            if (!rc) fprintf(stderr, "wrote %s (%zu bytes)\n", out, n);
        }
        mcs_free_image(vm, img);
    } else if (disasm) {
        size_t dn = 0;
        char* src = read_file(disasm, &dn);
        if (!src) { rc = 1; goto done; }
        if (dn >= 4 && !memcmp(src, "MCSB", 4)) {
#if MCS_ENABLE_DISASM && MCS_ENABLE_BYTECODE_LOAD
            rc = result_code(mcs_disassemble_image(vm, (const uint8_t*)src, dn));
#else
            fprintf(stderr, "mcs: image disassembly not built in\n"); rc = 1;
#endif
        } else rc = result_code(mcs_disassemble_source(vm, disasm, src));
        if (rc) fprintf(stderr, "%s\n", mcs_last_error(vm));
        free(src);
    } else if (code) {
        rc = result_code(mcs_exec_source(vm, "<cmdline>", code));
    } else if (file) {
        size_t n;
        char* data = read_file(file, &n);
        if (!data) { rc = 1; goto done; }
        if (ends_with(file, ".mcsb") || (n >= 4 && !memcmp(data, "MCSB", 4))) {
            if (xip) { rc = result_code(mcs_exec_image_xip(vm, (const uint8_t*)data, n)); xip_data = data; data = NULL; }
            else rc = result_code(mcs_exec_image(vm, (const uint8_t*)data, n));
        } else
            rc = result_code(mcs_exec_source(vm, file, data));
        free(data);
    } else if (shell) {
#if MCS_ENABLE_SHELL
        static mcs_shell_t sh;
        g_shell = true;
        g_sh = &sh;
#if MCS_ENABLE_SCHED
        mcs_shell_init(&sh, vm, vfs, &g_sched, stdio_transport());
#else
        mcs_shell_init(&sh, vm, vfs, NULL, stdio_transport());
#endif
#if MCS_ENABLE_THREADS
        sh.binary_lock = binary_lock;
        sh.binary_unlock = binary_unlock;
        sh.binary_write = out_write;
#if MCS_HOST_LVGL
        if (g_lvgl_w > 0) { sh.async_setup = gui_worker_setup; sh.async_poll = gui_worker_poll; }
#endif
#endif
#if MCS_SHELL_REPL_MAX > 0
        sh.repl = repl_mode;
#else
        (void)repl_mode;
#endif
        sh.echo = echo;
        mcs_shell_boot(&sh, boot);
        mcs_shell_run(&sh);
#else
        (void)boot;
        fprintf(stderr, "mcs: built without the shell (MCS_ENABLE_SHELL)\n");
        rc = 64;
#endif
    } else {
        repl(vm);
    }
#if MCS_ENABLE_SCHED
    if (!shell && !compile && !compile_h && !disasm && !rc && sched_on && mcs_sched_active(&g_sched))
        mcs_sched_run(&g_sched, delay, NULL, &g_interrupted, 50, run_for);
#endif
#if MCS_ENABLE_THREADS
    /* threads the script started keep it alive, like jobs (Ctrl-C / --run-for end it) */
    if (!shell && !compile && !compile_h && !disasm && !rc) {
        uint32_t t0 = ticks(NULL);
        while (mcs_thread_count() && !g_interrupted && !(run_for && ticks(NULL) - t0 >= run_for)) {
#if MCS_ENABLE_HAL
            if (mcs_hal_get(vm)) mcs_hal_poll(vm);
#endif
            delay(NULL, 5);
        }
    }
#endif
done:
#if MCS_ENABLE_SCHED
    if (sched_on) mcs_sched_free(&g_sched);   /* stops its job threads too */
#endif
#if MCS_ENABLE_THREADS
    /* NuttX kills threads that are still running when this task returns, wherever they
     * are - holding the console, filesystem or heap lock of the next run's threads */
    if (mcs_threads_shutdown(2000)) fprintf(stderr, "mcs: some threads did not stop within 2 s\n");
#endif
#if MCS_ENABLE_HAL
    if (oled && g_oled.bytes != g_oled_shown) {        /* the screen as it was left (partial updates, U8x8 text) */
        g_oled.frames++;
        oled_show(NULL, &g_oled);
    }
#endif
    if (stats) {
        mcs_mem_stats_t st; mcs_mem_stats(vm, &st);
        fprintf(stderr, "[mem] in use: %zu bytes, peak: %zu bytes, objects: %u, collections: %u\n", st.bytes_in_use, st.peak_bytes, st.objects, st.collections);
    }
#if MCS_HOST_LVGL
    if (g_lvgl_w > 0) mcs_lvgl_close_lib(vm);
#endif
#if MCS_ENABLE_HAL
    /* stop the board's timers / interrupts, drop queued events and the encoder list: on
     * NuttX they would reach the next run, which reuses the same global HAL state */
    if (g_hal_active) { mcs_hal_close_lib(vm); g_hal_active = false; }
#endif
    g_vm = NULL;
#if MCS_ENABLE_SHELL
    g_sh = NULL; g_shell = false;
#endif
    mcs_free(vm);
    free(xip_data);   /* --xip: the image buffer must outlive the VM */
    return rc;
}
