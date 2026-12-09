/*
 * MicroCS - project configuration header
 *
 * Copy this file into your project as mcs_user_config.h: that enables it, and
 * it holds every MicroCS option with its default value (the full profile), so
 * an unmodified copy builds exactly like no header at all. Change the values
 * you need. For another profile's defaults generate the file instead:
 *     python3 tools/gen_config.py --profile lowram -o mcs_user_config.h
 * (profiles: full, embedded, mcu, lowram, tiny, min, linux, or auto with
 * --ram-kb / --flash-kb). The few options left commented out are detected per
 * compiler, CPU or board; uncomment them only to force a value.
 *
 * How MicroCS finds this file (details: docs/CONFIGURATION.md):
 *   - automatically, when mcs_user_config.h is on the include path
 *     (CMake / ESP-IDF / Zephyr: next to the top-level CMakeLists.txt or in its
 *     include/, src/ or main/ folder; PlatformIO: the project's include/ folder;
 *     Arduino IDE: the library's src/ folder, written by tools/make_arduino.py);
 *   - by name: -DMCS_USER_CONFIG_FILE='"path/to/my_config.h"' (CMake MICROCS_CONFIG,
 *     microcs.mk MICROCS_CONFIG, Kconfig CONFIG_MICROCS_USER_CONFIG_FILE);
 *   - with compilers without __has_include: -DMCS_USER_CONFIG=1.
 *   -DMCS_USER_CONFIG=0 ignores the file.
 *
 * Compiler options still win over this file: every value below is guarded by
 * #ifndef, so an option given with -D (or by CMake, Kconfig, menuconfig) is
 * not taken from here. Values that follow another option (e.g.
 * MCS_ENABLE_FLASH = MCS_ENABLE_FS) are written as that option and keep
 * following it.
 *
 * Every file that includes a MicroCS header (the library and your application)
 * must see the same file, so put it on the include path of both.
 */
#ifndef MCS_USER_CONFIG_H
#define MCS_USER_CONFIG_H

/* ================================================================ profile and target */
/* The values in this file are the defaults of this profile (they replace the
 * profile's own, so the build system's profile choice - CMake MICROCS_PROFILE,
 * menuconfig, Kconfig - does not apply; MicroCS warns when it differs).
 * MCS_PROFILE still sets the defaults of options not listed here. */
#define MCS_USER_CONFIG_PROFILE   MCS_PROFILE_FULL
#ifndef MCS_PROFILE
#define MCS_PROFILE               MCS_USER_CONFIG_PROFILE
#endif
/* Memory of the target in KB, for MCS_PROFILE_AUTO (otherwise detected from
 * Zephyr's CONFIG_SRAM_SIZE / CONFIG_FLASH_SIZE or the STM32 / RP2 / nRF52 /
 * SAMD device macros). */
//#define MCS_TARGET_RAM_KB        264
//#define MCS_TARGET_FLASH_KB      2048
#ifndef MCS_ALLOW_SMALL_TARGET
#define MCS_ALLOW_SMALL_TARGET    0    /* 1 = build for < 16 KB RAM / < 64 KB flash anyway */
#endif
/* A board port is compiled in: the auto profile keeps the HAL classes when the
 * flash is >= 128 KB. Set by CMake MICROCS_PORT, ESP-IDF and Zephyr. */
//#define MCS_PORT_HAL             1

/* ================================================================ numbers */
#ifndef MCS_INT64
#define MCS_INT64                 0    /* 1 = 64-bit int/long values, 0 = 32-bit (recommended on Cortex-M0..M4) */
#endif
#ifndef MCS_ENABLE_FLOAT
#define MCS_ENABLE_FLOAT          1    /* float/double and Math; 0 removes all floating-point code */
#endif
#ifndef MCS_FLOAT_DOUBLE
#define MCS_FLOAT_DOUBLE          1    /* 1 = double precision, 0 = single (best for M4F/M33 FPUs) */
#endif
//#define MCS_OWN_DTOA             1    /* print doubles with the built-in exact digit generator, not printf (default: 1 on NuttX whose printf stops at 15 digits, else 0) */
//#define MCS_NUTTX_STACK_RESERVE  16384 /* bytes reserved for nested VM calls on NuttX (best effort; capped at half the task stack) */
#ifndef MCS_COMPILE_MAX_DEPTH
#define MCS_COMPILE_MAX_DEPTH     512    /* deepest statement / expression nesting the compiler accepts (deeper: compile error, not a stack overflow) */
#endif
//#define MCS_COMPACT_VALUES       1    /* pack values to 4-byte alignment (default: 1 on 32-bit CPUs, 0 on 64-bit) */

/* ================================================================ compiler and bytecode */
#ifndef MCS_ENABLE_COMPILER
#define MCS_ENABLE_COMPILER       1    /* on-device compiler; 0 = run precompiled .mcsb images only (~60% less code) */
#endif
#ifndef MCS_ENABLE_BYTECODE_LOAD
#define MCS_ENABLE_BYTECODE_LOAD  1    /* load .mcsb images */
#endif
#ifndef MCS_ENABLE_BYTECODE_SAVE
#define MCS_ENABLE_BYTECODE_SAVE  MCS_ENABLE_COMPILER    /* save images */
#endif
#ifndef MCS_ENABLE_XIP
#define MCS_ENABLE_XIP            MCS_ENABLE_BYTECODE_LOAD    /* mcs_exec_image_xip(): run images in place from flash */
#endif
#ifndef MCS_ENABLE_SUPEROPS
#define MCS_ENABLE_SUPEROPS       1    /* the VM runs optimized superinstructions (~1.5 KB of flash) */
#endif
#ifndef MCS_ENABLE_OPTIMIZER
#define MCS_ENABLE_OPTIMIZER      (MCS_ENABLE_COMPILER && MCS_ENABLE_SUPEROPS)    /* the optimizer */
#endif
#ifndef MCS_OPTIMIZE_SOURCE
#define MCS_OPTIMIZE_SOURCE       0    /* 1 = mcs_exec_source() optimizes too (more compile time and RAM) */
#endif
#ifndef MCS_ENABLE_DISASM
#define MCS_ENABLE_DISASM         1    /* disassembler (debug builds, host tool) */
#endif
#ifndef MCS_ENABLE_LINES
#define MCS_ENABLE_LINES          1    /* line tables for error messages and stack traces */
#endif

/* ================================================================ standard library */
#ifndef MCS_ENABLE_LIST
#define MCS_ENABLE_LIST           1    /* List<T> */
#endif
#ifndef MCS_ENABLE_LINQ
#define MCS_ENABLE_LINQ           1    /* Where/Select/OrderBy/GroupBy/Sum/... and Enumerable */
#endif
#ifndef MCS_ENABLE_DICT
#define MCS_ENABLE_DICT           1    /* Dictionary<K,V>, HashSet<T> */
#endif
#ifndef MCS_ENABLE_STACK_QUEUE
#define MCS_ENABLE_STACK_QUEUE    1    /* Stack<T>, Queue<T> (with MCS_ENABLE_LIST) */
#endif
#ifndef MCS_ENABLE_STRINGBUILDER
#define MCS_ENABLE_STRINGBUILDER  1    /* StringBuilder */
#endif
#ifndef MCS_ENABLE_RANDOM
#define MCS_ENABLE_RANDOM         1    /* Random */
#endif
#ifndef MCS_ENABLE_MATH
#define MCS_ENABLE_MATH           MCS_ENABLE_FLOAT    /* Math floating point */
#endif
#ifndef MCS_ENABLE_FORMAT
#define MCS_ENABLE_FORMAT         1    /* String.Format / {x:F2} format specifiers */
#endif
#ifndef MCS_ENABLE_STRING_EXTRA
#define MCS_ENABLE_STRING_EXTRA   1    /* Split/Join/Replace/PadLeft/PadRight/Insert/Remove/LastIndexOf/... (~3 KB) */
#endif
#ifndef MCS_ENABLE_ARRAY_EXTRA
#define MCS_ENABLE_ARRAY_EXTRA    1    /* Array.Sort/Copy/Fill/Find..., List AddRange/RemoveAll/Sort/... (~6 KB) */
#endif
#ifndef MCS_ENABLE_BYTES
#define MCS_ENABLE_BYTES          1    /* Encoding, BitConverter, BinaryPrimitives, Base64 / hex (~3 KB) */
#endif
#ifndef MCS_ENABLE_JSON
#define MCS_ENABLE_JSON           1    /* Json / JsonSerializer; requires List + Dictionary */
#endif
#ifndef MCS_JSON_MAX_DEPTH
#define MCS_JSON_MAX_DEPTH        32   /* bounded parser / writer nesting, range 1..64 */
#endif
#ifndef MCS_ENABLE_CONVERT
#define MCS_ENABLE_CONVERT        1    /* the Convert class */
#endif
#ifndef MCS_ENABLE_DIAGNOSTICS
#define MCS_ENABLE_DIAGNOSTICS    1    /* GC, Debug and Stopwatch */
#endif

/* ================================================================ C library */
#ifndef MCS_ENABLE_STDIO
#define MCS_ENABLE_STDIO          1    /* stdout/stdin console and clock() fallbacks; 0 = no stdio at all */
#endif
#ifndef MCS_ENABLE_MALLOC
#define MCS_ENABLE_MALLOC         1    /* realloc()/free() when cfg.realloc_fn is NULL; 0 = pass an allocator */
#endif
#ifndef MCS_TINY_PRINTF
#define MCS_TINY_PRINTF           0    /* 1 = built-in formatter instead of snprintf (saves 2-3 KB on newlib-nano) */
#endif
#ifndef MCS_ENABLE_POOL_HEAP
#define MCS_ENABLE_POOL_HEAP      1    /* built-in fixed-pool allocator (mcs_pool_realloc) */
#endif
/* Default for MCS_RUNTIME_DEFAULTS; cfg.heap_policy can override per runtime.
 * Startup mode retains all acquired backing until stop; static buffers stay fixed. */
#ifndef MCS_RUNTIME_HEAP_POLICY
#define MCS_RUNTIME_HEAP_POLICY MCS_HEAP_GROW_ON_DEMAND /* or MCS_HEAP_ACQUIRE_AT_START */
#endif
#ifndef MCS_ENABLE_POOL_REGIONS
#define MCS_ENABLE_POOL_REGIONS MCS_ENABLE_MALLOC /* bounded automatic backing; static-only builds may disable */
#endif
#ifndef MCS_POOL_ALIGN
#define MCS_POOL_ALIGN            8    /* pool block alignment; 4 is safe on Cortex-M and saves RAM */
#endif

/* ================================================================ VM speed and memory */
//#define MCS_COMPUTED_GOTO        1    /* computed-goto dispatch (default: 1 with GCC/Clang) */
//#define MCS_VM_COMPACT           0    /* share dispatch/push/call-entry code between opcodes: smaller, slower (default: 1 only without computed goto) */
#ifndef MCS_NATIVE_ARENA
#define MCS_NATIVE_ARENA          32    /* native argv slots inside the VM; no pool allocation per native call (sizeof(value) bytes each) */
#endif
#ifndef MCS_FIELD_CACHE
#define MCS_FIELD_CACHE           1    /* inline cache for obj.field (~8 B per name constant on 32-bit) */
#endif
#ifndef MCS_LAZY_REGS
#define MCS_LAZY_REGS             1    /* native member tables stay in flash until first use */
#endif
#ifndef MCS_LAZY_CLASSES
#define MCS_LAZY_CLASSES          1    /* built-in classes created on first use (VM starts in 1.7-8 KB) */
#endif
#ifndef MCS_TABLE_MIN_CAP
#define MCS_TABLE_MIN_CAP         4    /* first size of every hash table (power of two, >= 4) */
#endif

/* ================================================================ VM limits */
#ifndef MCS_DEFAULT_STACK
#define MCS_DEFAULT_STACK         1024    /* value-stack slots (cfg.stack_slots = 0) */
#endif
#ifndef MCS_DEFAULT_FRAMES
#define MCS_DEFAULT_FRAMES        64    /* max call depth */
#endif
#ifndef MCS_MAX_HANDLERS
#define MCS_MAX_HANDLERS          32    /* nested try blocks */
#endif
#ifndef MCS_MAX_ROOTS
#define MCS_MAX_ROOTS             32    /* temporary GC roots for natives */
#endif
#ifndef MCS_MAX_PINS
#define MCS_MAX_PINS              16    /* persistent handles for C code (mcs_pin) */
#endif
#ifndef MCS_STACK_MARGIN
#define MCS_STACK_MARGIN          32    /* operand-stack headroom per frame */
#endif
#ifndef MCS_ERROR_SIZE
#define MCS_ERROR_SIZE            256    /* last-error message buffer (mcs_last_error) */
#endif
#ifndef MCS_GC_INITIAL
#define MCS_GC_INITIAL            (16 * 1024)    /* bytes allocated before the first GC */
#endif
#ifndef MCS_GC_GROW
#define MCS_GC_GROW               2    /* next GC threshold multiplier */
#endif
#ifndef MCS_GC_STRESS
#define MCS_GC_STRESS             0    /* debug: full collection on every allocation (very slow) */
#endif
#ifndef MCS_HOOK_INTERVAL
#define MCS_HOOK_INTERVAL         1000    /* backward jumps/calls between hook calls */
#endif
#ifndef MCS_SLEEP_SLICE_MS
#define MCS_SLEEP_SLICE_MS        10    /* Thread.Sleep granularity for abort checks / events */
#endif

/* ================================================================ modules (modules/) */
#ifndef MCS_ENABLE_FS
#define MCS_ENABLE_FS             1    /* VFS + C# File/Directory */
#endif
#ifndef MCS_ENABLE_FILE_STREAMS
#define MCS_ENABLE_FILE_STREAMS   MCS_ENABLE_FS    /* C# FileStream incremental byte I/O */
#endif
#ifndef MCS_ENABLE_FLASH
#define MCS_ENABLE_FLASH          MCS_ENABLE_FS    /* NOR/NAND flash layer + SPI NOR/NAND drivers */
#endif
#ifndef MCS_ENABLE_LFS
#define MCS_ENABLE_LFS            0    /* LittleFS backend - also compile lfs.c + lfs_util.c (not bundled) */
#endif
#ifndef MCS_ENABLE_YAFFS
#define MCS_ENABLE_YAFFS          0    /* YAFFS2 backend (GPLv2) - also compile the yaffs2 sources + their CONFIG_YAFFS_* defines */
#endif
#ifndef MCS_ENABLE_TINYFS
#define MCS_ENABLE_TINYFS         0    /* TinyFS backend: built-in power-fail-safe flash filesystem for a few KB of internal MCU flash (no extra sources) */
#endif
#ifndef MCS_ENABLE_HAL
#define MCS_ENABLE_HAL            1    /* C# GPIO/UART/I2C/SPI/ADC/DAC/PWM/Timer/I2S/QSPI/CAN/... */
#endif
#ifndef MCS_ENABLE_DRIVERS
#define MCS_ENABLE_DRIVERS        MCS_ENABLE_HAL    /* device-driver registry + C# Drivers */
#endif
#ifndef MCS_ENABLE_WS2812
#define MCS_ENABLE_WS2812         MCS_ENABLE_DRIVERS    /* built-in "ws2812" driver: C# LedStrip */
#endif
#ifndef MCS_ENABLE_SERVO
#define MCS_ENABLE_SERVO          MCS_ENABLE_DRIVERS    /* built-in "servo" driver: C# Servo (hobby servos on a PWM channel) */
#endif
/* LVGL 8.x / 9.x (docs/LVGL.md): C# calls lv_obj_create, LV_ALIGN_CENTER, lv_style_t... with the C names.
 * LVGL is not bundled and you do the porting (lv_init, display, input, lv_tick); the build finds the
 * headers (MICROCS_LVGL / MICROCS_LVGL_DIR, cmake/MicroCSLvgl.cmake). Fonts and images load from the
 * MicroCS file system (LittleFS / YAFFS2): "M:/fonts/a.bin", or just "/fonts/a.bin". */
#ifndef MCS_ENABLE_LVGL
#define MCS_ENABLE_LVGL           0    /* the LVGL binding (needs LVGL on the include path) */
#endif
#ifndef MCS_LVGL_FS_LETTER
#define MCS_LVGL_FS_LETTER        'M'  /* LVGL drive letter of the MicroCS VFS (0 = none) */
#endif
#ifndef MCS_LVGL_AUTO_HANDLER
#define MCS_LVGL_AUTO_HANDLER     0    /* 1: Thread.Sleep / the runtime loop call lv_timer_handler() */
#endif
#ifndef MCS_LVGL_CLEANUP_ON_CLOSE
#define MCS_LVGL_CLEANUP_ON_CLOSE 1    /* closing the VM deletes the objects, timers and animations of the scripts */
#endif
/* MCS_LVGL_LOCK() / MCS_LVGL_UNLOCK(): define both here to wrap every LVGL call (an RTOS GUI mutex); default: nothing */
#ifndef MCS_ROM_GLOBALS_MAX
#define MCS_ROM_GLOBALS_MAX       4    /* flat flash API tables per VM (the LVGL binding uses one or two) */
#endif
/* u8g2 displays (docs/U8G2.md): C# U8g2 / U8x8, needs olikraus' u8g2 library (the build finds
 * or downloads it). Displays and fonts compiled in - names: `python3 tools/u8g2.py displays`,
 * `python3 tools/u8g2.py fonts`; other fonts load from MCS_U8G2_FONT_DIR at run time. */
#ifndef MCS_ENABLE_U8G2
#define MCS_ENABLE_U8G2           0    /* "u8g2" driver: C# U8g2 / U8x8 (needs the u8g2 library) */
#endif
#ifndef MCS_U8G2_DISPLAYS
#define MCS_U8G2_DISPLAYS         U8G2_DISPLAY(ssd1306_i2c_128x64_noname) U8G2_DISPLAY(ssd1306_i2c_128x32_univision) U8G2_DISPLAY(sh1106_i2c_128x64_noname) U8G2_DISPLAY(ssd1306_128x64_noname)    /* displays compiled in */
#endif
#ifndef MCS_U8G2_FONTS
#define MCS_U8G2_FONTS            U8G2_FONT(u8g2_font_6x10_tf) U8G2_FONT(u8g2_font_5x7_tr) U8G2_FONT(u8g2_font_helvB10_tr) U8G2_FONT(u8g2_font_ncenB14_tr) U8G2_FONT(u8g2_font_logisoso24_tn) U8G2_FONT(u8g2_font_open_iconic_embedded_1x_t)    /* fonts in flash, the first is the default */
#endif
#ifndef MCS_U8X8_FONTS
#define MCS_U8X8_FONTS            U8X8_FONT(u8x8_font_chroma48medium8_r) U8X8_FONT(u8x8_font_8x13_1x2_r)    /* U8x8 fonts in flash */
#endif
#ifndef MCS_U8G2_FONT_DIR
#define MCS_U8G2_FONT_DIR         "/fonts"    /* font files: <dir>/u8g2_font_<name>.bin, <dir>/u8x8_font_<name>.bin */
#endif
#ifndef MCS_U8G2_MAX_FONTS
#define MCS_U8G2_MAX_FONTS        4    /* font files kept loaded per display */
#endif
#ifndef MCS_U8G2_MAX_FONT_SIZE
#define MCS_U8G2_MAX_FONT_SIZE    65536    /* largest font file accepted (bytes) */
#endif
#ifndef MCS_U8G2_EXTRA
#define MCS_U8G2_EXTRA            8    /* fonts / displays added with mcs_u8g2_add_font / mcs_u8g2_add_display */
#endif
#ifndef MCS_U8G2_I2C_BUF
#define MCS_U8G2_I2C_BUF          34    /* I2C transfer buffer per display (bytes) */
#endif
#ifndef MCS_ENABLE_MCP2515
#define MCS_ENABLE_MCP2515        MCS_ENABLE_HAL    /* external MCP2515 CAN controller (native CAN is independent) */
#endif
#ifndef MCS_ENABLE_MICROPHONE
#define MCS_ENABLE_MICROPHONE     MCS_ENABLE_HAL    /* C# Microphone (PDM mics, HAL v7) */
#endif
#ifndef MCS_ENABLE_SCHED
#define MCS_ENABLE_SCHED          1    /* job scheduler */
#endif
#ifndef MCS_ENABLE_SHELL
#define MCS_ENABLE_SHELL          MCS_ENABLE_FS    /* script manager / REPL shell */
#endif
#ifndef MCS_ENABLE_RUNTIME
#define MCS_ENABLE_RUNTIME        MCS_ENABLE_SHELL    /* mcs_runtime_run() */
#endif

/* ---- filesystem */
#ifndef MCS_VFS_MAX_MOUNTS
#define MCS_VFS_MAX_MOUNTS        4
#endif
#ifndef MCS_VFS_PATH_MAX
#define MCS_VFS_PATH_MAX          128
#endif
#ifndef MCS_FLASHFS_MAX
#define MCS_FLASHFS_MAX           2    /* mcs_flashfs_mount() filesystems at the same time */
#endif
#ifndef MCS_LFS_MAX_FILES
#define MCS_LFS_MAX_FILES         4    /* LittleFS files open at the same time */
#endif
#ifndef MCS_FLASH_POLL_MAX
#define MCS_FLASH_POLL_MAX        20000000UL    /* status polls before giving up (no wait fn) */
#endif
#ifndef MCS_FLASH_WAIT_US
#define MCS_FLASH_WAIT_US         50    /* wait fn period */
#endif
#ifndef MCS_YAFFS_OSGLUE
#define MCS_YAFFS_OSGLUE          0    /* 1 = built-in single-threaded yaffs_osglue (malloc, no locks) */
#endif
#ifndef MCS_YAFFS_NAND_INBAND
#define MCS_YAFFS_NAND_INBAND     1    /* tags inside the page data (covered by the chip's ECC) */
#endif
#ifndef MCS_YAFFS_OOB_OFFSET
#define MCS_YAFFS_OOB_OFFSET      2    /* spare-area tags start after the bad-block marker */
#endif
#ifndef MCS_YAFFS_CACHES
#define MCS_YAFFS_CACHES          4    /* short-op cache entries (one chunk of RAM each) */
#endif
#ifndef MCS_YAFFS_RESERVED_BLOCKS
#define MCS_YAFFS_RESERVED_BLOCKS 5
#endif
#ifndef MCS_TINYFS_MAX_FILES
#define MCS_TINYFS_MAX_FILES      16    /* TinyFS: files + directories (RAM index, 24 bytes each) */
#endif
#ifndef MCS_TINYFS_CHUNK
#define MCS_TINYFS_CHUNK          128    /* TinyFS: write buffer per open file = largest data record */
#endif
#ifndef MCS_TINYFS_HANDLES
#define MCS_TINYFS_HANDLES        2    /* TinyFS: files open at the same time */
#endif
#ifndef MCS_TINYFS_MAX_UNIT
#define MCS_TINYFS_MAX_UNIT       64    /* TinyFS: largest flash program unit supported (stack buffer) */
#endif
#ifndef MCS_INTFLASH_SIZE
#define MCS_INTFLASH_SIZE         0    /* bytes of internal MCU flash for files (STM32/RP2 ports; 0 = port default) */
#endif

/* ---- hardware (HAL) and drivers */
#ifndef MCS_HAL_MAX_XFER
#define MCS_HAL_MAX_XFER          256    /* largest transfer per call (buffers on the C stack) */
#endif
#ifndef MCS_MIC_READ_MAX
#define MCS_MIC_READ_MAX          65536    /* samples per Microphone.Read (array on the C# heap) */
#endif
#ifndef MCS_HAL_EVENT_QUEUE
#define MCS_HAL_EVENT_QUEUE       32    /* ISR -> VM event ring (power of two) */
#endif
#ifndef MCS_HAL_MAX_ENCODERS
#define MCS_HAL_MAX_ENCODERS      4    /* process-wide live encoders */
#endif
#ifndef MCS_HAL_MAX_CALLBACKS
#define MCS_HAL_MAX_CALLBACKS     16    /* GPIO + timer + user event handlers per VM */
#endif
#ifndef MCS_HAL_MAX_VMS
#define MCS_HAL_MAX_VMS           2    /* VMs with the HAL open at the same time */
#endif
#ifndef MCS_HAL_MAX_BUSES
#define MCS_HAL_MAX_BUSES         4    /* per peripheral type, cached bus settings */
#endif
#ifndef MCS_ENABLE_ENCODER_HW
#define MCS_ENABLE_ENCODER_HW     MCS_ENABLE_ENCODER    /* use native counters first */
#endif
#ifndef MCS_ENABLE_ENCODER
#define MCS_ENABLE_ENCODER        MCS_ENABLE_HAL    /* ISR A/B quadrature: RotaryEncoder */
#endif
#ifndef MCS_ENABLE_HAL_DMA
#define MCS_ENABLE_HAL_DMA        MCS_ENABLE_HAL    /* DmaBuffer / Dma / DmaTransfer + ...Async (~11 KB flash) */
#endif
#ifndef MCS_HAL_MAX_DMA
#define MCS_HAL_MAX_DMA           4    /* asynchronous (DMA) transfers in flight per VM, 1..8 */
#endif
#ifndef MCS_HAL_MAX_OPTS
#define MCS_HAL_MAX_OPTS          8    /* board-specific options per config object (cfg.Set) */
#endif
#ifndef MCS_HAL_SIM_FLASH
#define MCS_HAL_SIM_FLASH         4096    /* simulator board: QSPI NOR size */
#endif
/* Critical section around the event ring when ISRs of different priorities
 * post concurrently (default on Cortex-M: PRIMASK; elsewhere none). */
//#define MCS_HAL_CRITICAL_ENTER() my_irq_lock()
//#define MCS_HAL_CRITICAL_EXIT()  my_irq_unlock()
#ifndef MCS_MAX_DRIVERS
#define MCS_MAX_DRIVERS           8    /* registered drivers (built-in + yours) */
#endif
#ifndef MCS_LEDSTRIP_MAX
#define MCS_LEDSTRIP_MAX          1024    /* LEDs per LedStrip */
#endif
#ifndef MCS_SERVO_PERIOD_US
#define MCS_SERVO_PERIOD_US       20000    /* servo PWM frame (50 Hz) */
#endif
#ifndef MCS_SERVO_FRAME_MS
#define MCS_SERVO_FRAME_MS        20    /* Servo.MoveTo update interval */
#endif
#ifndef MCS_SERVO_MOVE_MAX_MS
#define MCS_SERVO_MOVE_MAX_MS     600000    /* longest Servo.MoveTo time */
#endif

/* ---- Wi-Fi and networking (docs/NETWORK.md). On where BSD sockets exist: ESP-IDF (lwIP)
 * and Linux / macOS hosts; elsewhere 0. On ESP-IDF: menuconfig > MicroCS > Wi-Fi. */
#ifndef MCS_ENABLE_NET
#define MCS_ENABLE_NET            MCS__NET_HOSTED    /* C# Wifi, EspNow, Ntp, Mdns, Ping, Http ... */
#endif
#ifndef MCS_ENABLE_SOCKETS
#define MCS_ENABLE_SOCKETS        MCS_ENABLE_NET    /* TcpClient, TcpListener, UdpClient, Dns, Http */
#endif
#ifndef MCS_NET_SIM
#define MCS_NET_SIM               (MCS_ENABLE_NET && !MCS__NET_ESP)    /* simulated radio for `mcs --sim` */
#endif
#ifndef MCS_NET_TIMEOUT
#define MCS_NET_TIMEOUT           10000    /* default socket / DNS / HTTP timeout (ms) */
#endif
#ifndef MCS_NET_SLICE_MS
#define MCS_NET_SLICE_MS          20    /* blocking socket waits check for Stop / time limits this often */
#endif
#ifndef MCS_WIFI_CONNECT_TIMEOUT
#define MCS_WIFI_CONNECT_TIMEOUT  15000    /* Wifi.Connect waits this long for an IP address (ms) */
#endif
#ifndef MCS_WIFI_SCAN_MAX
#define MCS_WIFI_SCAN_MAX         24    /* networks returned by Wifi.Scan */
#endif
#ifndef MCS_NET_MAX_READ
#define MCS_NET_MAX_READ          4096    /* largest single socket Read / datagram (bytes) */
#endif
#ifndef MCS_HTTP_MAX_BODY
#define MCS_HTTP_MAX_BODY         32768    /* largest HTTP body kept in memory (Http.Download streams) */
#endif
#ifndef MCS_HTTP_MAX_HEADER
#define MCS_HTTP_MAX_HEADER       2048    /* response header bytes kept */
#endif
#ifndef MCS_HTTP_MAX_REDIRECTS
#define MCS_HTTP_MAX_REDIRECTS    5    /* redirects followed by Http calls */
#endif
#ifndef MCS_HTTP_SERVER_MAX_ROUTES
#define MCS_HTTP_SERVER_MAX_ROUTES 16    /* HttpServer routes per server */
#endif
#ifndef MCS_HTTP_SERVER_TIMEOUT
#define MCS_HTTP_SERVER_TIMEOUT   3000    /* HttpServer: time a client has to send its request (ms) */
#endif
#ifndef MCS_WS_MAX_MESSAGE
#define MCS_WS_MAX_MESSAGE        8192    /* largest WebSocket message received (bytes) */
#endif
#ifndef MCS_WS_MAX_CLIENTS
#define MCS_WS_MAX_CLIENTS        4    /* WebSocket clients one HttpServer keeps open */
#endif
#ifndef MCS_WIFI_CREDS_FILE
#define MCS_WIFI_CREDS_FILE       "/.wifi"    /* Wifi.Save file on ports without their own store (needs MCS_ENABLE_FS) */
#endif
#ifndef MCS_ESPNOW_MAX_PEERS
#define MCS_ESPNOW_MAX_PEERS      20    /* EspNow.Peers capacity */
#endif

/* ---- Bluetooth Low Energy (docs/BLE.md). Opt-in, never in the release firmware: ESP-IDF
 * (NimBLE) and Zephyr CONFIG_MICROCS_BLE, Pico W CMake -DMICROCS_BLE=ON (BTstack),
 * Arduino tools/make_arduino.py --ble (ArduinoBLE), host `make mcs-ble` (simulated radio). */
#ifndef MCS_ENABLE_BLE
#define MCS_ENABLE_BLE            0    /* C# Ble, BleService, BleConnection, BleUart ... (needs MCS_ENABLE_HAL) */
#endif
#ifndef MCS_BLE_SIM
#define MCS_BLE_SIM               (MCS_ENABLE_BLE && MCS__NET_HOSTED && !MCS__NET_ESP)    /* simulated radio for `mcs --sim` */
#endif
#ifndef MCS_BLE_NAME
#define MCS_BLE_NAME              "MicroCS"    /* default Ble.Name (GAP device name, advertised) */
#endif
#ifndef MCS_BLE_QUEUE
#define MCS_BLE_QUEUE             2048    /* bytes of events / reports / writes waiting for the script */
#endif
#ifndef MCS_BLE_MAX_CONN
#define MCS_BLE_MAX_CONN          4    /* simultaneous connections the front end tracks */
#endif
#ifndef MCS_BLE_MAX_SERVICES
#define MCS_BLE_MAX_SERVICES      8    /* local GATT services */
#endif
#ifndef MCS_BLE_MAX_ATTRS
#define MCS_BLE_MAX_ATTRS         32    /* local characteristics + descriptors */
#endif
#ifndef MCS_BLE_VALUE_POOL
#define MCS_BLE_VALUE_POOL        2048    /* bytes for local attribute values (static) */
#endif
#ifndef MCS_BLE_MAX_VALUE
#define MCS_BLE_MAX_VALUE         512    /* largest attribute value (the ATT limit) */
#endif
#ifndef MCS_BLE_SCAN_MAX
#define MCS_BLE_SCAN_MAX          32    /* devices Ble.Scan returns */
#endif
#ifndef MCS_BLE_MAX_DISC
#define MCS_BLE_MAX_DISC          32    /* services / characteristics / descriptors one discovery returns */
#endif
#ifndef MCS_BLE_MAX_SUBS
#define MCS_BLE_MAX_SUBS          8    /* remote characteristics subscribed to at once */
#endif
#ifndef MCS_BLE_SCAN_INTERVAL
#define MCS_BLE_SCAN_INTERVAL     100     /* default scan interval (ms, 5..10240) */
#endif
#ifndef MCS_BLE_SCAN_WINDOW
#define MCS_BLE_SCAN_WINDOW       50      /* default scan window (ms, <= interval) */
#endif
#if MCS_BLE_SCAN_WINDOW < 5 || MCS_BLE_SCAN_WINDOW > MCS_BLE_SCAN_INTERVAL || MCS_BLE_SCAN_INTERVAL > 10240
#error "BLE scan requires 5 <= window <= interval <= 10240 ms"
#endif
#ifndef MCS_BLE_TIMEOUT
#define MCS_BLE_TIMEOUT           5000    /* default Ble.Timeout for GATT client operations (ms) */
#endif
#ifndef MCS_BLE_CONNECT_TIMEOUT
#define MCS_BLE_CONNECT_TIMEOUT   10000    /* Ble.Connect default timeout (ms) */
#endif
#ifndef MCS_BLE_UART_RX
#define MCS_BLE_UART_RX           512    /* BleUart receive buffer (bytes) */
#endif

/* ---- OS threads (docs/THREADS.md). Off unless you choose an OS: MCS_OS_FREERTOS (headers on the
 * include path; CMake MICROCS_OS=freertos, ESP-IDF menuconfig), MCS_OS_ZEPHYR (CONFIG_MICROCS_THREADS),
 * MCS_OS_NUTTX (CONFIG_INTERPRETERS_MICROCS_THREADS), MCS_OS_POSIX (pthreads) or MCS_OS_AUTO (detect).
 * MCS_OS_NONE: single-threaded, as always. */
#ifndef MCS_OS
#define MCS_OS                    MCS_OS_NONE
#endif
#ifndef MCS_ENABLE_THREADS
#define MCS_ENABLE_THREADS        (MCS_OS != MCS_OS_NONE)    /* Thread.Start/Run/RunOn/Every, Worker, Channel */
#endif
#ifndef MCS_THREADS_MAX
#define MCS_THREADS_MAX           8    /* threads running C# at the same time */
#endif
//#define MCS_THREAD_HEAP         (32 * 1024)    /* C# heap per thread (default 256 KB with POSIX threads, 64 KB on other 64-bit builds) */
//#define MCS_THREAD_STACK        8192    /* OS stack per thread in bytes (default 12288 on ESP32 and NuttX) */
//#define MCS_APP_THREAD_HEAP     (MCS_THREAD_HEAP * 2)    /* heap of the background GUI application task (async LVGL) */
//#define MCS_APP_THREAD_STACK    (MCS_THREAD_STACK + 4096)    /* its OS stack (LVGL renders on it) */
#ifndef MCS_LVGL_ASYNC
#define MCS_LVGL_ASYNC            (MCS_ENABLE_THREADS && MCS_ENABLE_LVGL && MCS_LVGL_AUTO_HANDLER)    /* runtime default: the LVGL application runs on its own task */
#endif
#ifndef MCS_THREAD_SLOTS
#define MCS_THREAD_SLOTS          256    /* value-stack slots of a thread's VM */
#endif
#ifndef MCS_THREAD_FRAMES
#define MCS_THREAD_FRAMES         48    /* call depth of a thread's VM */
#endif
#ifndef MCS_THREAD_PRIORITY
#define MCS_THREAD_PRIORITY       0    /* relative to the starting thread: > 0 higher, < 0 lower */
#endif
#ifndef MCS_SCHED_THREADS
#define MCS_SCHED_THREADS         MCS_ENABLE_THREADS    /* file jobs (jobs.cfg, shell every/after) on OS threads; `main` opts out */
#endif
//#define MCS_THREAD_REST_MS      50    /* a busy C# thread blocks one OS tick per this many ms (0 = never; default 0 on POSIX) */
#ifndef MCS_CHANNELS_MAX
#define MCS_CHANNELS_MAX          8    /* named Channels shared between threads */
#endif
#ifndef MCS_CHANNEL_MSG_MAX
#define MCS_CHANNEL_MSG_MAX       1024    /* largest Channel message / Thread.Run argument list (bytes) */
#endif

/* ---- scheduler and shell */
#ifndef MCS_SCHED_MAX_JOBS
#define MCS_SCHED_MAX_JOBS        8
#endif
#ifndef MCS_SCHED_PATH_MAX
#define MCS_SCHED_PATH_MAX        64
#endif
#ifndef MCS_SCHED_DURING_SLEEP
#define MCS_SCHED_DURING_SLEEP    1    /* due jobs run while a script waits in Thread.Sleep */
#endif
#ifndef MCS_SHELL_LINE_MAX
#define MCS_SHELL_LINE_MAX        256
#endif
#ifndef MCS_SHELL_PUT_WINDOW
#define MCS_SHELL_PUT_WINDOW      256     /* upload flow-control window (put <f> <len> <win>); fit the console RX buffer */
#endif
#ifndef MCS_SHELL_REPL_MAX
#define MCS_SHELL_REPL_MAX        1024    /* multi-line REPL buffer; 0 removes the REPL */
#endif

/* ================================================================ board ports (ports/) */
/* ---- ESP32 (ESP-IDF, ports/esp32) */
#ifndef MCS_ESP32_WIFI_RETRIES
#define MCS_ESP32_WIFI_RETRIES    2    /* extra attempts before Wifi.Connect reports a failure */
#endif
#ifndef MCS_ESP32_ESPNOW_QUEUE
#define MCS_ESP32_ESPNOW_QUEUE    8    /* received ESP-NOW packets kept for EspNow.Receive */
#endif
#ifndef MCS_ESP32_UARTS
#define MCS_ESP32_UARTS           3
#endif
#ifndef MCS_ESP32_I2C_BUSES
#define MCS_ESP32_I2C_BUSES       2
#endif
#ifndef MCS_ESP32_I2C_DEVICES
#define MCS_ESP32_I2C_DEVICES     8    /* cached device handles per bus (new I2C driver) */
#endif
#ifndef MCS_ESP32_SPI_BUSES
#define MCS_ESP32_SPI_BUSES       2    /* C# bus 0 = SPI2_HOST, 1 = SPI3_HOST */
#endif
#ifndef MCS_ESP32_PWM_CHANNELS
#define MCS_ESP32_PWM_CHANNELS    8    /* LEDC channels */
#endif
#ifndef MCS_ESP32_TIMERS
#define MCS_ESP32_TIMERS          4    /* gptimers for Timer.Start (capped at the chip's count) */
#endif
#ifndef MCS_ESP32_UART_RXBUF
#define MCS_ESP32_UART_RXBUF      1024
#endif
#ifndef MCS_ESP32_EVENT_QUEUE
#define MCS_ESP32_EVENT_QUEUE     32
#endif
#ifndef MCS_ESP32_TIMEOUT_MS
#define MCS_ESP32_TIMEOUT_MS      100    /* I2C / SPI transfer timeout */
#endif
#ifndef MCS_ESP32_FS_PATH
#define MCS_ESP32_FS_PATH         "/mcs"    /* VFS mount point of mcs_esp32_littlefs() */
#endif
//#define MCS_ESP32_LEDC_CLK_HZ    80000000u /* LEDC clock used to pick the PWM resolution (C2: 60 MHz, H2: 96 MHz) */
//#define MCS_ESP32_RGB_LED        48   /* GPIO of the "NEOPIXEL" pin name (S3: 48, C3/C6/H2: 8, else -1); also Arduino-ESP32 */
#ifndef MCS_ESP32_LEDSTRIPS
#define MCS_ESP32_LEDSTRIPS       2    /* LedStrips on different pins (RMT channels); also Arduino-ESP32 */
#endif

/* ---- Raspberry Pi RP2040 / RP2350 (pico-sdk, ports/rp2) */
#ifndef MCS_RP2_UART_RXBUF
#define MCS_RP2_UART_RXBUF        256    /* receive ring (power of two) */
#endif
#ifndef MCS_RP2_TIMERS
#define MCS_RP2_TIMERS            4
#endif
#ifndef MCS_RP2_TIMEOUT_US
#define MCS_RP2_TIMEOUT_US        50000    /* I2C / SPI transfer timeout */
#endif
//#define MCS_RP2_FS_SIZE          (1u << 20) /* mcs_rp2_flash_init(&f, 0, 0) region at the end of flash
//                                               (default: half of 2 MB, all but 1 MB of >= 4 MB) */
#ifndef MCS_RP2_LEDSTRIPS
#define MCS_RP2_LEDSTRIPS         4    /* LedStrips on different pins (PIO state machines); also Arduino-Pico */
#endif
//#define MCS_RP2_WIFI             1    /* Pico W / Pico 2 W Wi-Fi (CMake: -DMICROCS_WIFI=ON, FreeRTOS) */
#ifndef MCS_RP2_HOSTNAME
#define MCS_RP2_HOSTNAME          "microcs"    /* Pico W: DHCP / mDNS host name until Wifi.Hostname is set */
#endif
#ifndef MCS_RP2_WIFI_RETRIES
#define MCS_RP2_WIFI_RETRIES      2    /* Pico W: extra attempts before Wifi.Connect reports a failure */
#endif
#ifndef MCS_RP2_RECONNECT_MS
#define MCS_RP2_RECONNECT_MS      5000    /* Pico W: Wifi.AutoReconnect retry interval (ms) */
#endif
#ifndef MCS_RP2_DHCPS_LEASES
#define MCS_RP2_DHCPS_LEASES      8    /* Pico W: soft-AP clients that get an address */
#endif

/* ---- STM32 (STM32Cube HAL, ports/stm32) */
//#define MCS_STM32_HAL_HEADER     "stm32g4xx_hal.h" /* family header (default: detected) */
#ifndef MCS_STM32_UARTS
#define MCS_STM32_UARTS           9    /* UART.Open(n) table size */
#endif
#ifndef MCS_STM32_UART_RXBUF
#define MCS_STM32_UART_RXBUF      256    /* receive ring per UART (power of two) */
#endif
#ifndef MCS_STM32_BUSES
#define MCS_STM32_BUSES           5    /* I2C / SPI / I2S / CAN / QSPI handles */
#endif
#ifndef MCS_STM32_ADC_CHANNELS
#define MCS_STM32_ADC_CHANNELS    16
#endif
#ifndef MCS_STM32_PWM_CHANNELS
#define MCS_STM32_PWM_CHANNELS    12
#endif
#ifndef MCS_STM32_ENCODERS
#define MCS_STM32_ENCODERS        4    /* CubeMX TIM encoder bindings */
#endif
#ifndef MCS_STM32_TIMERS
#define MCS_STM32_TIMERS          4
#endif
#ifndef MCS_STM32_IRQ_PRIORITY
#define MCS_STM32_IRQ_PRIORITY    5    /* EXTI priority (>= configMAX_SYSCALL_INTERRUPT_PRIORITY with FreeRTOS) */
#endif
#ifndef MCS_STM32_TIMEOUT_MS
#define MCS_STM32_TIMEOUT_MS      100    /* I2C / SPI / QSPI transfer timeout */
#endif
//#define MCS_STM32_ADC_SAMPLETIME ADC_SAMPLETIME_480CYCLES /* default: the family's longest */
//#define MCS_STM32_FS_BLOCK       2048 /* erase-block size of the region (default: the page/sector size) */
#ifndef MCS_STM32_FS_SIZE
#define MCS_STM32_FS_SIZE         MCS_INTFLASH_SIZE    /* mcs_stm32_flash_init() region; 0 = a quarter of the flash */
#endif
#ifndef MCS_STM32_DEFINE_CALLBACKS
#define MCS_STM32_DEFINE_CALLBACKS 1    /* 0 = your project defines the HAL UART/EXTI callbacks */
#endif
#ifndef MCS_STM32_DEFINE_TIM_CALLBACK
#define MCS_STM32_DEFINE_TIM_CALLBACK 0    /* 1 = the port defines HAL_TIM_PeriodElapsedCallback */
#endif
#ifndef MCS_STM32_EXTI_HANDLERS
#define MCS_STM32_EXTI_HANDLERS   0    /* 1 = the port defines the EXTIx_IRQHandler functions */
#endif

/* ---- Zephyr (ports/zephyr; most settings come from Kconfig and the devicetree) */
#ifndef MCS_ZEPHYR_UART_RXBUF
#define MCS_ZEPHYR_UART_RXBUF     256
#endif
#ifndef MCS_ZEPHYR_TIMERS
#define MCS_ZEPHYR_TIMERS         4
#endif
#ifndef MCS_ZEPHYR_DAC_BITS
#define MCS_ZEPHYR_DAC_BITS       12
#endif
#ifndef MCS_ZEPHYR_I2S_BLOCK
#define MCS_ZEPHYR_I2S_BLOCK      1024    /* bytes per DMA block */
#endif
#ifndef MCS_ZEPHYR_I2S_BLOCKS
#define MCS_ZEPHYR_I2S_BLOCKS     4
#endif
#ifndef MCS_ZEPHYR_FS_FILES
#define MCS_ZEPHYR_FS_FILES       4    /* files open at the same time */
#endif
#ifndef MCS_ZEPHYR_FS_MOUNT
#define MCS_ZEPHYR_FS_MOUNT       "/lfs"
#endif

/* ---- Arduino (ports/arduino) */
#ifndef MCS_ARDUINO_UARTS
#define MCS_ARDUINO_UARTS         4
#endif
#ifndef MCS_ARDUINO_TIMERS
#define MCS_ARDUINO_TIMERS        4
#endif
//#define MCS_ARDUINO_ADC_BITS     12   /* analogReadResolution() (default: 12 on ESP32, else 10) */
//#define MCS_ARDUINO_NO_WIRE           /* defined = no I2C (Wire library) */
//#define MCS_ARDUINO_NO_SPI            /* defined = no SPI library */

#endif /* MCS_USER_CONFIG_H */
