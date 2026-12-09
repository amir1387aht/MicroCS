/*
 * MicroCS port for Zephyr RTOS (3.6 or newer; nRF54L boards need 4.2+ - XIAO nRF54LM20A 4.5+ - tested on 4.5):
 * every board Zephyr supports - Nordic nRF52/nRF53/nRF54L, NXP i.MX RT / Kinetis / LPC,
 * STM32, SAM, RP2040, ESP32, Renesas, Silicon Labs ... - through Zephyr's portable
 * driver APIs.
 *
 * Add MicroCS as a Zephyr module (west.yml or ZEPHYR_EXTRA_MODULES), set
 * CONFIG_MICROCS=y, then
 *
 *     #include "mcs_port_zephyr.h"
 *     static mcs_hal_t hal;
 *     mcs_zephyr_hal_init(&hal, NULL);      // devices from the devicetree, see below
 *
 * Devices are found in the devicetree:
 *   GPIO   every `gpio0`, `gpio1` ... or `gpioa`, `gpiob` ... node label.
 *          C# pin = port * 32 + pin; names: "P0.13" (nRF), "PA5" (STM32), "13", and
 *          "LED0".."LED3" ("LED") and "SW0".."SW3" ("BUTTON0".."BUTTON3") from the
 *          led0..led3 / sw0..sw3 aliases
 *   UART   aliases mcs-uart0 .. mcs-uart3 (UART 0 defaults to zephyr,console)
 *   I2C    aliases mcs-i2c0 .. mcs-i2c1   (fallback: the first enabled of i2c0, i2c20..i2c24,
 *          i2c30; i2c1)
 *   SPI    aliases mcs-spi0 .. mcs-spi1   (fallback: the first enabled of spi1, spi00,
 *          spi20..spi24, spi30; spi2)
 *   ADC    `io-channels` of the /zephyr,user node: ADC.Read(n) = n-th entry
 *   PWM    `pwms` of the /zephyr,user node:        PWM.Set(n, ...) = n-th entry
 *   DAC    alias mcs-dac
 *   CAN    aliases mcs-can0 / mcs-can1 (fallback: chosen zephyr,canbus)
 *   I2S    aliases mcs-i2s0 / mcs-i2s1 (fallback: node label i2s0, then the nRF54L `tdm`)
 *   Microphone  PDM / DMIC: alias mcs-mic0 (fallback: dmic0, dmic20, node labels pdm20 /
 *          pdm0) and mcs-mic1, with CONFIG_AUDIO_DMIC=y (overlay-microphone.conf)
 *   Watchdog alias watchdog0 (fallback: wdt0, wdt, iwdg)    RTC  alias rtc (else a software clock)
 *
 * Files: LittleFS on the `storage_partition` flash partition (mcs_zephyr_fs_mount)
 * or any filesystem Zephyr has mounted - FAT on an SD card ("/SD:"), fstab ... -
 * through mcs_zephyr_fs_ops (needs CONFIG_FILE_SYSTEM=y).
 *
 * Power on Nordic SoCs (nRF52/53/54L): Power.LightSleep = System ON idle, timer or GPIO
 * edge wake. With CONFIG_POWEROFF=y also Power.DeepSleep = System OFF, GPIO level wake
 * (plus GRTC timer wake on nRF54L), and Power.Shutdown = System OFF, reset only. Other
 * SoCs: Power.Shutdown = sys_poweroff() with CONFIG_POWEROFF=y.
 *
 * Port options (MCS_ZEPHYR_UART_RXBUF, _TIMERS, _DAC_BITS, _I2S_BLOCK(S),
 * _FS_FILES, _FS_MOUNT, _STACK_RESERVE) and every MCS_* option: mcs_user_config.h in the
 * application folder (template: config/mcs_user_config.h), or -D.
 */
#ifndef MCS_PORT_ZEPHYR_H
#define MCS_PORT_ZEPHYR_H
#include "mcs.h"
#include "mcs_hal.h"
#include "mcs_shell.h"
#include "mcs_vfs.h"
#include <zephyr/storage/flash_map.h>

/* Flash partitions by label on every Zephyr release: 4.4 renamed FIXED_PARTITION_* to
 * PARTITION_* (the old names are deprecated there) when it added "zephyr,mapped-partition"
 * nodes, which the nRF54L boards use. */
#if defined(PARTITION_EXISTS) && defined(PARTITION_ID)
#define MCS_Z_PARTITION_EXISTS(label) PARTITION_EXISTS(label)
#define MCS_Z_PARTITION_ID(label) PARTITION_ID(label)
#else
#define MCS_Z_PARTITION_EXISTS(label) FIXED_PARTITION_EXISTS(label)
#define MCS_Z_PARTITION_ID(label) FIXED_PARTITION_ID(label)
#endif
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char* name;           /* Hal.Board; NULL = CONFIG_BOARD */
} mcs_zephyr_cfg_t;

void mcs_zephyr_hal_init(mcs_hal_t* hal, const mcs_zephyr_cfg_t* cfg);
/* true when the calling thread's stack is within MCS_ZEPHYR_STACK_RESERVE of its end
 * (CONFIG_THREAD_STACK_INFO; the VM calls it through MCS_NATIVE_STACK_HOOK) */
bool mcs_port_native_stack_low(void);

/* Console on the zephyr,console UART (interrupt-driven when CONFIG_UART_INTERRUPT_DRIVEN=y). */
mcs_transport_t mcs_zephyr_console(void);
uint32_t mcs_zephyr_ticks(void* ud);
void mcs_zephyr_delay(void* ud, uint32_t ms);

/* Low-power hooks. Board extensions (IMU, microphone, external flash, your own drivers)
 * register one; MicroCS calls them before Power.DeepSleep / Power.Shutdown enter System OFF and
 * before a PMIC hibernate (Pmic.Hibernate), with enter = true and mode = MCS_POWER_DEEP or
 * MCS_POWER_SHUTDOWN: put the chip in its lowest state. enter = false, in reverse order: the
 * sleep was refused after the hooks ran - restore. At most MCS_ZEPHYR_SLEEP_HOOKS (6). */
typedef void (*mcs_zephyr_sleep_hook_t)(bool enter, int mode);
int mcs_zephyr_on_sleep(mcs_zephyr_sleep_hook_t hook);
void mcs_zephyr_sleep_hooks(bool enter, int mode);

#if MCS_ENABLE_FS
#ifndef MCS_ZEPHYR_FS_MOUNT
#define MCS_ZEPHYR_FS_MOUNT "/lfs"
#endif
#ifndef MCS_ZEPHYR_FS_MOUNT_EXT
#define MCS_ZEPHYR_FS_MOUNT_EXT "/lfsx"      /* Zephyr mount point of ext_storage_partition */
#endif
#ifndef MCS_ZEPHYR_FS_EXT_PREFIX
#define MCS_ZEPHYR_FS_EXT_PREFIX "/ext"      /* where C# sees it */
#endif
/* A Zephyr mount point as a MicroCS filesystem: pass &mcs_zephyr_fs_ops and the
 * mcs_zephyr_fs_t as mcs_runtime_cfg_t.fs_ops / fs_ctx. */
typedef struct { char root[32]; const char* format; } mcs_zephyr_fs_t;
extern const mcs_vfs_ops_t mcs_zephyr_fs_ops;
/* Mount LittleFS on `storage_partition` at MCS_ZEPHYR_FS_MOUNT (formats it the
 * first time; reuses an fstab automount) and wrap it. 0 or MCS_VFS_E*. */
int mcs_zephyr_fs_mount(mcs_zephyr_fs_t* fs);
/* A second LittleFS on `ext_storage_partition` (an external SPI / QSPI flash - XIAO
 * nRF54LM20A: the 8 MB PY25Q64) at MCS_ZEPHYR_FS_MOUNT_EXT, formatted on first use. The
 * example firmware mounts it in the C# file system at MCS_ZEPHYR_FS_EXT_PREFIX ("/ext").
 * MCS_VFS_ENOENT when the board has no such partition or the chip does not answer. */
int mcs_zephyr_fs_mount_ext(mcs_zephyr_fs_t* fs);
/* Wrap a filesystem that is already mounted, e.g. "/SD:" (FAT) - format is
 * the name `df` / DriveInfo report ("fat", "littlefs" ...). */
int mcs_zephyr_fs_init(mcs_zephyr_fs_t* fs, const char* mount_point, const char* format);
#endif

#if MCS_ENABLE_FLASH && defined(CONFIG_FLASH_MAP)
/* A flash-map partition as a raw mcs_flash_t (erase blocks from the page
 * layout, write_size = the driver's write block) for mcs_flashfs_mount():
 * YAFFS2 (CONFIG_MICROCS_YAFFS2) or MicroCS's own LittleFS on a partition
 * Zephyr's file system layer does not manage.
 *   mcs_zephyr_flash_area_init(&f, FIXED_PARTITION_ID(storage_partition)); */
#include "mcs_flash.h"
typedef struct { mcs_flash_t flash; const void* fa; } mcs_zephyr_flash_t;
int mcs_zephyr_flash_area_init(mcs_zephyr_flash_t* f, int area_id);
#endif

#if MCS_ENABLE_BLE
/* Bluetooth LE on the Zephyr host (CONFIG_MICROCS_BLE, docs/BLE.md); mcs_zephyr_hal_init
 * registers it with mcs_ble_set(). */
#include "mcs_ble.h"
const mcs_ble_t* mcs_zephyr_ble(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
