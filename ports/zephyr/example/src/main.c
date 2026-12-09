/* MicroCS on any Zephyr board: a C# REPL on the console (UART or USB), files
 * on LittleFS (boot.cs / jobs.cfg / main.cs run at start-up), every peripheral
 * from the devicetree, and the machine protocol MicroCS Studio and
 * tools/mcs_remote.py use (Ctrl-A on the console). Board files: boards/. */
#include <zephyr/kernel.h>
#include <zephyr/drivers/uart.h>
#include <string.h>
#include "mcs_runtime.h"
#include "mcs_port_zephyr.h"
#if defined(CONFIG_MICROCS_YAFFS2) || defined(CONFIG_MICROCS_TINYFS)
#include <zephyr/storage/flash_map.h>
#endif

#if defined(CONFIG_MICROCS_HEAP_FROM_FREE_RAM)
#include <stdlib.h>
/* The C# heap is the RAM nothing else uses (the C library's malloc arena,
 * CONFIG_COMMON_LIBC_MALLOC_ARENA_SIZE=-1), up to CONFIG_MICROCS_HEAP_SIZE: the image always
 * links, whatever Bluetooth, threads and drivers take, and the heap is as big as what is left. */
#if !(MCS_ENABLE_POOL_HEAP && MCS_ENABLE_POOL_REGIONS && MCS_ENABLE_MALLOC)
#error "CONFIG_MICROCS_HEAP_FROM_FREE_RAM needs MCS_ENABLE_POOL_REGIONS and MCS_ENABLE_MALLOC"
#endif
#else
static uint8_t heap[CONFIG_MICROCS_HEAP_SIZE] __aligned(8);
#endif
static mcs_runtime_t rt;
static mcs_hal_t hal;
#if defined(CONFIG_MICROCS_YAFFS2) || defined(CONFIG_MICROCS_TINYFS)
static mcs_zephyr_flash_t flash;
static mcs_flashfs_t flashfs;
#elif defined(CONFIG_MICROCS_FS)
static mcs_zephyr_fs_t files;
#endif
#if defined(CONFIG_MICROCS_FS) && MCS_Z_PARTITION_EXISTS(ext_storage_partition)
static mcs_zephyr_fs_t ext_files;           /* external flash at "/ext" */
static mcs_runtime_mount_t ext_mount;
#endif

static void say(const mcs_transport_t* con, const char* s) { con->write(con->ud, s, strlen(s)); }

int main(void) {
#if DT_HAS_CHOSEN(zephyr_console) && DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), zephyr_cdc_acm_uart) && defined(CONFIG_UART_LINE_CTRL)
    /* USB console: wait (up to 3 s) for the host to open the port so the banner is not lost */
    const struct device* usb = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
    for (int i = 0; i < 300; i++) {
        uint32_t dtr = 0;
        if (uart_line_ctrl_get(usb, UART_LINE_CTRL_DTR, &dtr) == 0 && dtr) break;
        k_msleep(10);
    }
#endif
    mcs_zephyr_hal_init(&hal, NULL);
    mcs_runtime_cfg_t cfg = MCS_RUNTIME_DEFAULTS;
#if defined(CONFIG_MICROCS_HEAP_FROM_FREE_RAM)
    cfg.heap = NULL;                         /* regions from malloc, see above */
    cfg.heap_size = CONFIG_MICROCS_HEAP_SIZE;
    cfg.heap_policy = MCS_HEAP_ACQUIRE_AT_START;   /* take it now: Memory shows the real size */
#else
    cfg.heap = heap;
    cfg.heap_size = sizeof heap;
#endif
    cfg.console = mcs_zephyr_console();
    cfg.ticks = mcs_zephyr_ticks;
    cfg.delay = mcs_zephyr_delay;
    cfg.echo = IS_ENABLED(CONFIG_MICROCS_CONSOLE_ECHO);
    cfg.hal = &hal;
#if defined(CONFIG_MICROCS_YAFFS2) || defined(CONFIG_MICROCS_TINYFS)
#if defined(CONFIG_MICROCS_YAFFS2)
#define MCS_EXAMPLE_FS MCS_FLASHFS_YAFFS2
#else
#define MCS_EXAMPLE_FS MCS_FLASHFS_TINYFS
#endif
#if MCS_Z_PARTITION_EXISTS(storage_partition)
    if (mcs_zephyr_flash_area_init(&flash, MCS_Z_PARTITION_ID(storage_partition)) == 0 &&
        mcs_flashfs_mount(&flashfs, &flash.flash, 0, 0, MCS_EXAMPLE_FS, MCS_FLASHFS_FORMAT_IF_NEEDED) == 0) {
        cfg.fs_ops = flashfs.ops;
        cfg.fs_ctx = flashfs.ctx;
    } else {
        say(&cfg.console, "MicroCS: flash filesystem mount failed - using a RAM filesystem\r\n");
        cfg.ramfs_size = CONFIG_MICROCS_RAMFS_SIZE;
    }
#else
    cfg.ramfs_size = CONFIG_MICROCS_RAMFS_SIZE;           /* no storage_partition on this board */
#endif
#elif defined(CONFIG_MICROCS_FS)
    int e = mcs_zephyr_fs_mount(&files);
    if (e == 0) {
        cfg.fs_ops = &mcs_zephyr_fs_ops;
        cfg.fs_ctx = &files;
#if MCS_Z_PARTITION_EXISTS(ext_storage_partition)
        if (mcs_zephyr_fs_mount_ext(&ext_files) == 0) {
            ext_mount.prefix = MCS_ZEPHYR_FS_EXT_PREFIX;
            ext_mount.ops = &mcs_zephyr_fs_ops;
            ext_mount.ctx = &ext_files;
            cfg.mounts = &ext_mount;
            cfg.mount_count = 1;
        } else {
            say(&cfg.console, "MicroCS: external flash not found - no " MCS_ZEPHYR_FS_EXT_PREFIX "\r\n");
        }
#endif
    } else {
        say(&cfg.console, "MicroCS: no storage partition - using a RAM filesystem\r\n");
        cfg.ramfs_size = CONFIG_MICROCS_RAMFS_SIZE;
    }
#else
    cfg.ramfs_size = CONFIG_MICROCS_RAMFS_SIZE;
#endif
#if defined(CONFIG_MICROCS_HEAP_FROM_FREE_RAM)
    for (;;) {                              /* restarts the VM if the console ever closes */
        /* leave CONFIG_MICROCS_HEAP_NATIVE_RESERVE bytes of the arena to other malloc users */
        void* keep = CONFIG_MICROCS_HEAP_NATIVE_RESERVE ? malloc(CONFIG_MICROCS_HEAP_NATIVE_RESERVE) : NULL;
        int r = mcs_runtime_start(&rt, &cfg);
        free(keep);
        if (r) {
            say(&cfg.console, "MicroCS: not enough free RAM for the C# heap\r\n");
            k_msleep(1000);
            continue;
        }
        while (mcs_runtime_step(&rt, 100)) {}
        mcs_runtime_stop(&rt);
    }
#else
    for (;;) mcs_runtime_run(&rt, &cfg);     /* restarts the VM if the console ever closes */
#endif
    return 0;
}
