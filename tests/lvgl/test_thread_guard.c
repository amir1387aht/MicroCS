/* LVGL callbacks and a second lv_timer_handler() task (POSIX threads, LVGL host display).
 *  - the runtime's own VM, idle: a firmware GUI task (esp_lvgl_port) may deliver events;
 *  - an application-task VM: callbacks from any other task are refused and reported;
 *  - lv_timer_handler() on the VM's task and on another one is reported (it corrupts LVGL). */
#include "mcs.h"
#include "mcs_lvgl.h"
#include "mcs_threads.h"
#include <lvgl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

int mcs_lvgl_host_init(mcs_vm_t* vm, int w, int h);
static char out[8192];
static size_t out_len;
static void write_out(void* ud, const char* s, size_t n) {
    (void)ud;
    if (n > sizeof out - out_len - 1) n = sizeof out - out_len - 1;
    memcpy(out + out_len, s, n); out_len += n; out[out_len] = 0;
}
static void* foreign_task(void* arg) {
    (void)arg;
    lv_tick_inc(50);
    lv_timer_handler();
    return NULL;
}
static int run_foreign(void) {
    pthread_t th;
    return pthread_create(&th, NULL, foreign_task, NULL) || pthread_join(th, NULL);
}
#define FAIL(msg) do { fprintf(stderr, "FAIL %s\n--- output:\n%s\n", msg, out); return 1; } while (0)

int main(void) {
    mcs_config_t c;
    mcs_config_default(&c);
    c.write_fn = write_out; c.error_fn = write_out;
    mcs_vm_t* vm = mcs_new(&c);
    if (!vm || mcs_lvgl_host_init(vm, 80, 40)) FAIL("setup");
    if (mcs_exec_source(vm, "timer.cs", "int ran = 0; var t = lv_timer_create(x => { ran++; }, 5, null);") != MCS_OK) FAIL("timer script");

    /* 1. the runtime's VM is idle: a firmware GUI task's event reaches the script */
    if (run_foreign()) FAIL("thread");
    if (mcs_exec_source(vm, "idle.cs", "Console.WriteLine(\"idle ran \" + (ran > 0));") != MCS_OK) FAIL("idle script");
    if (!strstr(out, "idle ran True")) FAIL("a firmware GUI task could not deliver a callback to the idle VM");

    /* 2. an application-task VM (a thread VM runs its own lv_timer_handler): refused */
    mcs_set_ext(vm, MCS_EXT_THREADS, (void*)&out);
    if (mcs_exec_source(vm, "reset.cs", "ran = 0;") != MCS_OK) FAIL("reset");
    if (run_foreign()) FAIL("thread");
    out_len = 0; out[0] = 0;
    if (mcs_exec_source(vm, "check.cs", "Console.WriteLine(\"app ran \" + ran); lv_obj_get_width(lv_screen_active());") != MCS_OK) FAIL("check script");
    if (!strstr(out, "app ran 0")) FAIL("a foreign task ran a callback of an application-task VM");

    /* 3. the VM's task runs lv_timer_handler() too: two handlers are reported */
    lv_tick_inc(50);
    lv_timer_handler();
    out_len = 0; out[0] = 0;
    if (mcs_exec_source(vm, "again.cs", "Console.WriteLine(ran > 0 ? \"owner ran\" : \"owner did not run\"); lv_timer_handler();") != MCS_OK) FAIL("owner script");
    if (!strstr(out, "owner ran")) FAIL("the owner task did not run the callback");
    if (!strstr(out, "runs on two tasks")) FAIL("lv_timer_handler() on two tasks was not reported");
    mcs_set_ext(vm, MCS_EXT_THREADS, NULL);
    mcs_free(vm);
    puts("PASS LVGL foreign-task callbacks (idle VM accepted, application task refused) and a second handler task reported");
    return 0;
}
