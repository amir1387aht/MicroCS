# MicroCS for Zephyr RTOS

One port for every board Zephyr supports (nRF52/53/54L, NXP i.MX RT / Kinetis / LPC, STM32,
Atmel SAM, RP2040, ESP32, Renesas, Silicon Labs…), using only Zephyr's portable driver APIs.
The example turns any board into a complete MicroCS device: C# REPL on the console (UART or
USB), files on LittleFS, `/boot.cs` · `/jobs.cfg` · `/main.cs` at start-up, every peripheral
from the devicetree, and the machine protocol [MicroCS Studio](../../tools/studio) and
`tools/mcs_remote.py` use.

Tested with Zephyr **4.1** (needs 3.6 or newer) and, for the nRF54L boards, **4.5.0**
([`west-nrf54.yml`](west-nrf54.yml)). CI builds the example for `native_sim`,
`nrf52840dk/nrf52840` (UART and USB console), `rpi_pico` and `nucleo_f429zi` on 4.1, and for
`nrf54lm20dk/nrf54lm20a/cpuapp` (UART and USB console, threads, BLE, TDM, TinyFS, poweroff),
`nrf54lm20dk/nrf54lm20b/cpuapp`, `xiao_nrf54lm20a/nrf54lm20a/cpuapp` and `native_sim` on 4.5.0. Both run the `native_sim` firmware
through [`tests/zephyr/smoke.py`](../../tests/zephyr/smoke.py) (REPL, upload/run/ls/mv/rm,
jobs, files surviving a restart).

## Quick start

A fresh workspace with MicroCS as the manifest (fetches Zephyr 4.1 and the Nordic, RP2040,
STM32 HALs and LittleFS):

```sh
west init -m https://github.com/amir1387aht/MicroCS --mf ports/zephyr/west.yml microcs-ws
cd microcs-ws && west update
west build -b nrf52840dk/nrf52840 microcs/ports/zephyr/example
west flash
```

In an existing workspace add MicroCS as a module (`west.yml` project, or
`-DZEPHYR_EXTRA_MODULES=/path/to/MicroCS`) and build `ports/zephyr/example`, or set
`CONFIG_MICROCS=y` in your own app.

Open the board's serial port at 115200 baud: you get the `>` C# prompt; MicroCS Studio connects
to the same port.

### USB console

Boards with a USB device controller (nRF52840 dongle / Feather, RP2040, STM32F4…) can put the
console on USB CDC ACM instead of a UART:

```sh
west build -b nrf52840dk/nrf52840 microcs/ports/zephyr/example -- \
    -DEXTRA_CONF_FILE=overlay-usb.conf -DEXTRA_DTC_OVERLAY_FILE=usb.overlay
```

### nRF54LM20A (nRF54LM20 DK)

The nRF54LM20 DK board files arrived in Zephyr 4.2 (the XIAO nRF54LM20A's in 4.5), so use the 4.5.0 workspace:

```sh
west init -m https://github.com/amir1387aht/MicroCS --mf ports/zephyr/west-nrf54.yml microcs-ws
cd microcs-ws && west update
west sdk install -t arm-zephyr-eabi          # the SDK version Zephyr 4.5.0 asks for (1.0.1)
west build -b nrf54lm20dk/nrf54lm20a/cpuapp microcs/ports/zephyr/example
west flash                                   # nrfutil or J-Link; add --recover once if the chip is protected
```

**Ready-made firmware.** Every GitHub release has `microcs-<version>-nrf54lm20dk.hex` (MCUboot +
MicroCS with C# threads, BLE with persistent bonds and the power modes) and
`microcs-<version>-nrf54lm20dk.bin` (the signed MicroCS image). Program the `.hex` once with
nRF Connect Programmer or
`nrfutil device program --firmware microcs-<version>-nrf54lm20dk.hex --options chip_erase_mode=ERASE_RANGES_TOUCHED_BY_FIRMWARE`;
after that the [Web Flasher](https://amir1387aht.github.io/MicroCS/flash/) (Nordic nRF54 →
nRF54LM20 DK) installs new releases over the same serial port, keeping the files. It restarts a
running MicroCS into MCUboot's serial recovery itself (`Hal.Reset()` inside MCUboot's 500 ms
window); otherwise hold BUTTON 0 and press RESET. Without the browser:
`mcumgr --conntype serial --connstring dev=/dev/ttyACM0,baud=115200 image upload microcs-<version>-nrf54lm20dk.bin`
in serial recovery, then `mcumgr ... reset`. The layout (`nrf54lm20dk-mcuboot.overlay`):
MCUboot 62 KB at 0x0, MicroCS 960 KB at 0x10000, files and settings where they are without
MCUboot. The release is built by
[`tools/build_nrf54_firmware.sh`](../../tools/build_nrf54_firmware.sh), checked by
`tools/check_nrf54_image.py`, and signed with MCUboot's public development ED25519 key: it
proves integrity, not origin - build your own with
`-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>` for a product.

The console is UART20, which the board files route to the J-Link virtual COM port (115200;
the DK shows two serial ports - try the first). [`boards/nrf54lm20dk_nrf54lm20_common.dtsi`](example/boards/nrf54lm20dk_nrf54lm20_common.dtsi)
(used for the A and the B variant) sets up the rest:

| C# | nRF54LM20 DK |
|---|---|
| `new Pin("P1.22", ...)`, `"LED0"`..`"LED3"`, `"SW0"`..`"SW3"` | ports P0 (10 pins), P1 (32), P2 (11), P3 (13); LEDs P1.22/25/27/28 active high, buttons P1.26/09/08, P0.05 active low |
| `GPIO.OnChange`, wake pins | P0, P1, P3 (P2 has no GPIOTE and is refused) |
| `UART.Open(1, ...)` | UART30, P0.06 TX / P0.07 RX |
| `I2C.Open(0)` | I2C21, SDA P1.13, SCL P1.23, internal pull-ups |
| SPI bus 0 | SPI00 (32 MHz), SCK P2.01, MOSI P2.02, MISO P2.04 - shared with the on-board MX25R64, which stays deselected |
| `ADC.Read(0..2)` | AIN4 = P1.06, AIN6 = P1.04, VDD; 12 bit, 0..3.6 V |
| `PWM.Set(0 / 1, ...)` | PWM20 on LED1 (P1.25) / PWM21 on P3.04 |
| `I2S.Open(0)` | TDM block: `-DEXTRA_DTC_OVERLAY_FILE=nrf54lm20dk-tdm.overlay -DCONFIG_I2S=y` (SCK P1.23, FSYNC P1.14, SDOUT P1.30, SDIN P1.31; I2C SCL moves to P1.24) |
| `Watchdog` | WDT31 |
| `Hal.CpuHz` | 128000000 |
| `Power.LightSleep` / `DeepSleep` / `Shutdown` | System ON idle / System OFF with GPIO and GRTC timer wake (`overlay-poweroff.conf`) / System OFF |
| `Ble` | Zephyr's own controller on the nRF54LM20 radio (`overlay-ble.conf` + `overlay-ble-passkey.conf`); bonds in `settings_partition` with `CONFIG_BT_SETTINGS` |
| `Microphone` | an external PDM microphone: `-DEXTRA_DTC_OVERLAY_FILE=nrf54lm20dk-pdm.overlay -DEXTRA_CONF_FILE=overlay-microphone.conf` (CLK P1.23, DIN P1.24; I2C SCL moves to P1.14) |
| files | LittleFS on 996 KB of RRAM (0x100000-0x1F9000), BLE bonds in 16 KB behind it; the firmware is linked into the first 1024 KB |

USB console on the DK's *nRF USB* connector (USBHS needs the new device stack):

```sh
west build -b nrf54lm20dk/nrf54lm20a/cpuapp microcs/ports/zephyr/example -- \
    -DEXTRA_CONF_FILE=overlay-usbd.conf -DEXTRA_DTC_OVERLAY_FILE=usb.overlay
```

Memory: 511 KB of RAM give a 256 KB C# heap (`boards/nrf54lm20dk_nrf54lm20a_cpuapp.conf`; the
release firmware uses 192 KB, with threads and BLE); the Cortex-M33F FPU is on. Plain builds
link from 0x0 without a bootloader; the MCUboot layout is the release one above. Custom nRF54LM20A boards: copy the `.dtsi`, change the
psels (PWM and TDM reach only P1/P3) and keep `storage_partition` and `mcs_code_partition`.
Not covered: the `cpuapp/ns` targets (TF-M, 252 KB RAM), the FLPR RISC-V core (`cpuflpr`, too
little memory for MicroCS), the QDEC peripheral (`RotaryEncoder` uses GPIO interrupts) and
nRF Connect SDK builds with the Partition Manager (it replaces the devicetree partitions).

### Seeed Studio XIAO nRF54LM20A

Zephyr 4.5 added the board (`xiao_nrf54lm20a/nrf54lm20a/cpuapp`); the same 4.5.0 workspace builds it:

```sh
west build -b xiao_nrf54lm20a/nrf54lm20a/cpuapp microcs/ports/zephyr/example
west flash          # the on-board SAMD11 CMSIS-DAP debugger over USB; --recover once if protected
```

[`boards/xiao_nrf54lm20a_nrf54lm20a_cpuapp.overlay`](example/boards/xiao_nrf54lm20a_nrf54lm20a_cpuapp.overlay):

| C# | XIAO nRF54LM20A |
|---|---|
| console | UART20 via the on-board USB debugger, 115200 |
| `Microphone.Open(0, 16000)` | the on-board MSM261 PDM microphone on PDM20 (CLK P1.13, DIN P1.14), powered by the nPM1300's LDO1 (switched on before the first capture); a capture thread keeps the stream running into a 16 KB ring buffer |
| `Radio.Open(40)` | the nRF54's proprietary 2.4 GHz radio (ESB / raw), one at a time with BLE |
| `Imu.Accel()`, `Imu.Name` | the on-board IMU on I2C30: LSM6DS3TR-C, or LSM6DSV16X on the late V1 batch and V2 (also on LDO1; probed after it is on) |
| `Charger.Status` | the nPM1300's charger |
| `UART.Open(1)` | UART21 = D6 TX / D7 RX |
| `I2C.Open(0)` / `I2C.Open(1)` | I2C22 = D4 SDA / D5 SCL; I2C30 = the on-board IMU (0x6A) |
| SPI bus 0 | SPI23 = D8 SCK / D9 MISO / D10 MOSI |
| `ADC.Read(0..7)` | AIN0..AIN7, 0..3.6 V |
| `PWM.Set(0..2)`, `"LED0".."LED2"` | the RGB LED: PWM 0 red (P1.22), 1 blue (P1.23), 2 green (P1.24); inverted in the devicetree, so duty 1.0 = full brightness |
| `"SW0"` | the user button (P0.09, active low) |
| `Ble` | `"-DEXTRA_CONF_FILE=overlay-ble.conf;overlay-ble-passkey.conf"` |
| files `/` | internal RRAM, the DK's layout: firmware 1024 KB, LittleFS 996 KB at 0x100000, BLE settings 16 KB (= 2036 KB) |
| files `/ext` | LittleFS on the external SPI-NOR flash on SPI00: 8 MB PY25Q64 (V1), 16 MB PY25Q128 (V2) |
| C# heap | the RAM the image leaves free, up to 400 KB (`CONFIG_MICROCS_HEAP_FROM_FREE_RAM`) |

Plain C# from Studio: `Microphone.Open(0, 16000); Console.WriteLine(Microphone.Level(0, 1000));`
(template *PDM microphone level meter*). The layout uses the 2036 KB of RRAM Zephyr's devicetree
gives the nRF54LM20A; Seeed's product page quotes 1.5 MB - if a board shows less, report it. The
IMU and the microphone are only on the *Sense* boards; the same firmware runs on both.

**IMU and microphone power.** Both run from the nPM1300's LDO1, which sits behind the bit-banged
PMIC I2C. Zephyr's board files switch it on from the regulator driver at boot - after the IMU's
own init (sensors at init priority 90, the nPM1300 regulators at 91/92), and racing that bus - so
the IMU could fail to probe (`no Imu driver in this firmware`) and the microphone could stay
unpowered (level 0). The board overlay keeps LDO1 off at boot and marks both IMU nodes
`zephyr,deferred-init`; MicroCS switches the rail on (aliases `mcs-imu-power` / `mcs-mic-power`),
waits 20 ms (100 ms before the first capture), and initializes `imu0` and then `mcs-imu1`, keeping
the chip that answers. The first `Imu` reading sets +-4 g / +-500 dps at 104 Hz (120 Hz on the
LSM6DSV16X): Zephyr's drivers leave the sensor powered down until a rate is set.

**Power.** Everything on the board can be put into its lowest state:

| | how | wake / back |
|---|---|---|
| IMU | `Imu.Sleep()`, `Imu.SetPower(accel, gyro)` (chip power-down, settings kept) | `Imu.Wake()` - the next reading waits for a fresh sample |
| microphone | `Microphone.Close(0)` (the PDM clock stops, the microphone sleeps) | `Microphone.Open(...)` |
| RGB LED | `PWM.Stop(ch)` / duty 0 (off at boot) | `PWM.Set(...)` |
| nRF54 | `Power.LightSleep(ms)` (idle, RAM and the console kept) | timer, GPIO edge |
| board | `Power.DeepSleep(ms)` (System OFF; IMU, microphone and SPI flash powered down first) | timer, wake pin - `Power.SetWakePin(Imu.TapPin, true)` wakes on a tap |
| board | `Power.Shutdown()` | reset |
| everything | `Pmic.Hibernate(ms)`: every regulator off, battery only | the PMIC timer, USB plugged in |

`CONFIG_MICROCS_IMU_AUTOSTART=n` keeps the IMU off until a script uses it. Your own drivers can join
the System OFF / hibernate sequence with `mcs_zephyr_on_sleep()` (`mcs_port_zephyr.h`).

**Taps.** `Imu.Tap(Imu.TapSingle | Imu.TapDouble)` arms the chip's tap engine (LSM6DS3TR-C and LSM6DSV16X);
optional threshold in g (0.75) and double-tap window in ms (500). INT1 wakes the firmware's IMU thread,
which classifies the taps (Seeed's scheme) and calls `Imu.OnTap((type, dir) => ...)` on the script's thread
(keep the script alive with `Hal.Run()`); `Imu.ReadTap()` / `Imu.TapDirection` read the same taps from a
queue instead. `dir` is +-1 / +-2 / +-3 for X / Y / Z, `Imu.DirectionName(dir)` gives "+X" ... The
accelerometer runs at 416 Hz (480 Hz on the LSM6DSV16X) while taps are on.

**Sample stream.** `Imu.StartStream(rateHz)` batches every accelerometer + gyroscope sample in the IMU's FIFO;
the IMU thread moves them into a buffer of `CONFIG_MICROCS_IMU_STREAM_SAMPLES` (512) and
`Imu.ReadSamples()` returns them in order (6 doubles each). Not together with taps.

**Charger and PMIC.** `Charger.BatteryPercent`, `Charger.Enabled`, `Charger.ChargeCurrent` (mA),
`Charger.VBusLimit` / `Charger.VBusAvailable` (mA); `Pmic.Led(n, on)`, `Pmic.LedMode(n, Pmic.LedHost /
LedCharging / LedError)`, `Pmic.Hibernate(ms)`.

**Radio** (`CONFIG_MICROCS_RADIO=y`, nRF54LM20 DK and XIAO): `Radio.Open(channel[, kbps[, Radio.Esb |
Radio.Raw]])`, `Send` (ESB: true once acknowledged, with retransmissions), `Receive([timeoutMs])`,
`SetAckPayload`, `AckData`, `Rssi`, `ChannelRssi(ch)`, `Address`, `TxPower`, `Retries`, `RetryDelay`.
ESB is the nRF24L01+ / nRF Connect SDK `esb` packet format (dynamic payload, CRC-16). Bluetooth LE and
the radio share the hardware one at a time: `Ble.Disable()`, then `Radio.Open`; `Radio.Close()`, then BLE.

**Two hardware versions.** Seeed ships the board in two versions, and the release has firmware for
each (`sh tools/build_nrf54_firmware.sh --target xiao_nrf54lm20a | xiao_nrf54lm20a_v2`):

| | V1 (with the SAMD11 debugger) | V2 (nRF54LM20A on the XIAO nRF54LM20B board) |
|---|---|---|
| USB | a CMSIS-DAP debugger + its serial port (UART20) | the nRF54LM20A's own USB, one CDC ACM port |
| release files | `microcs-<v>-xiao_nrf54lm20a.bin` / `.hex`: MicroCS from 0x0, no bootloader | `microcs-<v>-xiao_nrf54lm20a_v2.bin` (signed, updates), `-full.bin` / `.hex` (MCUboot + MicroCS) |
| install | [Web Flasher](https://amir1387aht.github.io/MicroCS/flash/) → *USB · SWD debugger*: WebUSB through the on-board debugger; or the `.hex` with OpenOCD / `west flash` | once over SWD with any CMSIS-DAP probe on the SWDIO / SWCLK / GND pads (Web Flasher, *USB · SWD debugger*: it writes the `-full.bin`), then updates over USB (*USB serial · MCUboot recovery*, or `mcumgr --conntype serial`) |
| bootloader | none - the debugger writes RRAM directly | MCUboot (96 KB) with serial recovery on USB: `Hal.Bootloader()`, or hold USER + RESET |
| layout | firmware 1024 KB @ 0x0 | MCUboot 96 KB @ 0x0, MicroCS 928 KB @ 0x18000 |

Both keep LittleFS (996 KB at 0x100000) and the BLE bonds (16 KB at 0x1F9000) where every other
nRF54LM20A build has them, so an install or an update never touches your files. The release
firmware has C# threads, BLE with bonds that survive resets, the power modes and the microphone.

Why V2 needs SWD once: Seeed's factory bootloader on V2 boards (MCUboot with a USB firmware
loader, `2886:0068`) only starts images signed with Seeed's own key, which no third-party firmware
has. The first install replaces it with MicroCS's MCUboot (signed with MCUboot's public
development key - integrity, not secure boot; build your own with
`-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=<key>`). If Seeed's firmware locked the chip (APPROTECT), the
Web Flasher asks before it unlocks it with a full erase - that removes Seeed's bootloader, their
key slots and every file. Seeed's public V2 package contains no bootloader or key provisioning, so
the factory bootloader cannot be restored from it; any Zephyr / nRF Connect SDK image can still be
flashed over SWD.

The Web Flasher's SWD path (`tools/flasher/swd.js`) checks the CTRL-AP ID and the FICR part code
(nRF54LM20A), halts the CPU, programs RRAM through the RRAM controller exactly like Zephyr's
`boards/seeed/common/openocd_nrf54l.cfg`, reads every byte back and resets the chip. On Linux the
browser needs USB access to the debugger: a udev rule such as
`SUBSYSTEM=="usb", ATTR{idVendor}=="2886", MODE="0660", TAG+="uaccess"` (or your probe's vendor ID).

### Try it without hardware

```sh
west build -b native_sim/native/64 microcs/ports/zephyr/example
./build/zephyr/zephyr.exe            # console on this terminal, files in flash.bin
```

## Files

`mcs_zephyr_fs_mount()` mounts LittleFS on the board's `storage_partition` at `/lfs` (formats
it the first time, or reuses an `fstab` automount) and C# sees it as `/`. Boards without a
storage partition fall back to a RAM filesystem — add one in `boards/<board>.overlay` (see
[`boards/rpi_pico.overlay`](example/boards/rpi_pico.overlay)). **TinyFS** (built into MicroCS) on the same partition:
`-DEXTRA_CONF_FILE=overlay-tinyfs.conf` (`CONFIG_MICROCS_TINYFS=y`). **YAFFS2** on the same partition: build with
`-DEXTRA_CONF_FILE=overlay-yaffs2.conf` (`CONFIG_MICROCS_YAFFS2=y`; yaffs2 from `-DMICROCS_YAFFS2_DIR=...`, the west workspace
`modules/fs/yaffs2`, or a one-time download with `-DMICROCS_FS_DOWNLOAD=ON` — GPLv2 or commercial licence); `mcs_zephyr_flash_area_init()` wraps any flash area as an
`mcs_flash_t` and `mcs_flashfs_mount()` formats/mounts it (YAFFS2 needs ≥6 erase blocks:
`boards/native_sim_yaffs2.overlay` gives `native_sim` a 136 KB storage partition). Any other mounted Zephyr
filesystem works too, e.g. FAT on an SD card:

```c
static mcs_zephyr_fs_t sd;
mcs_zephyr_fs_init(&sd, "/SD:", "fat");             // after fs_mount() of the FAT volume
cfg.fs_ops = &mcs_zephyr_fs_ops; cfg.fs_ctx = &sd;  // mcs_runtime_cfg_t
```

## Devices come from the devicetree

| C# | Devicetree |
|---|---|
| `GPIO` | every `gpio0`, `gpio1`… / `gpioa`, `gpiob`… node; pin = port * 32 + pin, names `"P0.13"`, `"PA5"` |
| `UART.Open(n)` | alias `mcs-uartN` (UART 0 defaults to `zephyr,console`); interrupt-driven, polled where the driver has no IRQ API |
| `I2C` / `SPI` | aliases `mcs-i2cN` / `mcs-spiN` (fallback for bus 0: the first enabled of `i2c0`, `i2c20`..`i2c24`, `i2c30` / `spi1`, `spi00`, `spi20`..`spi24`, `spi30`; bus 1: `i2c1` / `spi2`) |
| `ADC.Read(n)` | n-th entry of `io-channels` in `/zephyr,user` |
| `PWM.Set(n, ...)` | n-th entry of `pwms` in `/zephyr,user` |
| `LedStrip` | `ws2812` driver (`CONFIG_MICROCS_WS2812`, default y): `led_strip` device at alias `led-strip` (`CONFIG_LED_STRIP=y`, `chain-length`); the pin argument is ignored |
| `DAC` | alias `mcs-dac` |
| `I2S.Open(n)` | alias `mcs-i2sN` (fallback: `i2s0`, then the nRF54L `tdm`) — memory-slab streaming, `CONFIG_I2S=y` |
| `Microphone.Open(n, ...)` | PDM microphone (Zephyr DMIC API): alias `mcs-mic0` (fallback: `dmic0`, `dmic20`, node `pdm20` / `pdm0`), `mcs-mic1`; `CONFIG_AUDIO_DMIC=y` (`overlay-microphone.conf`); 16-bit PCM, 1 or 2 channels, gain -20..20 dB |
| `CAN.Open(n)` | Classic CAN via alias `mcs-canN` (bus 0 falls back to chosen `zephyr,canbus`), `CONFIG_CAN=y`; [MCP2515 and configuration](../../docs/CAN.md) |
| `Watchdog` | alias `watchdog0` (fallback: `wdt0`, `wdt`, `iwdg`) |
| `Hal.CpuHz` | `clock-frequency` of `cpu@0` or of the clock it is fed from |
| pin names | `"P1.13"`, `"PA5"`, and `"LED0"`..`"LED3"` (`"LED"`), `"SW0"`..`"SW3"` (`"BUTTON0"`..) from the `led0`..`led3` / `sw0`..`sw3` aliases |
| `RTC` | alias `rtc` with `CONFIG_RTC=y`, else a software clock |
| `Hal.UniqueId` / `Hal.Reset` | `hwinfo` / `sys_reboot` |
| `Timer` | `k_timer` (4 timers) |

Ready-made overlays: [`nrf52840dk_nrf52840`](example/boards/nrf52840dk_nrf52840.overlay)
(ADC, PWM on LED1, I2S), [`rpi_pico`](example/boards/rpi_pico.overlay) (ADC incl. temperature,
PWM on the LED, 512 KB LittleFS, hardware RTC). QSPI is not exposed (Zephyr has no portable
QSPI API; use the flash API from C).

## Kconfig

| Option | Default | |
|---|---|---|
| `CONFIG_MICROCS` | n | the runtime (compiler, VM, stdlib, shell, scheduler) |
| `CONFIG_MICROCS_PORT` | y | this board port |
| `CONFIG_MICROCS_PROFILE_*` | AUTO | configuration from `CONFIG_SRAM_SIZE` / `CONFIG_FLASH_SIZE` (`MCS_PROFILE` in `mcs_user_config.h` wins) |
| `CONFIG_MICROCS_USER_CONFIG_FILE` | "" | project config header; empty = `mcs_user_config.h` in the application folder, its `include/` or `src/` (if present); `NONE` = none |
| `CONFIG_MICROCS_HEAP_SIZE` | 96 / 64 / 40 KB | C# heap of the example (by RAM size); the cap with `CONFIG_MICROCS_HEAP_FROM_FREE_RAM` |
| `CONFIG_MICROCS_HEAP_FROM_FREE_RAM` | n | the C# heap is the RAM the image leaves free (malloc arena), acquired at start; `CONFIG_MICROCS_HEAP_NATIVE_RESERVE` (16 KB) stays for other `malloc` users |
| `CONFIG_MICROCS_FS` | y with LittleFS | LittleFS on `storage_partition` |
| `CONFIG_MICROCS_YAFFS2` | n | YAFFS2 on `storage_partition` instead (`overlay-yaffs2.conf`) |
| `CONFIG_MICROCS_RAMFS_SIZE` | 16 KB | RAM filesystem when there is no partition |
| `CONFIG_MICROCS_CONSOLE_ECHO` | y | echo typed characters (raw terminals) |
| `CONFIG_MICROCS_BLE` | n | C# `Ble` on the Zephyr Bluetooth host (`overlay-ble.conf`, [BLE.md](../../docs/BLE.md)) |

## Threads (optional)

`CONFIG_MICROCS_THREADS=y` runs C# scripts and functions on Zephyr threads: `Thread.Run`,
`Thread.RunOn(cpu, …)` (SMP boards, `CONFIG_SCHED_CPU_MASK`), `Thread.Every`, `Channel`s,
and `thread` jobs in `jobs.cfg`. Thread stacks come from the system heap, so size
`CONFIG_HEAP_MEM_POOL_SIZE` for them:

```sh
west build -b <board> ports/zephyr/example -- -DEXTRA_CONF_FILE=overlay-threads.conf
```

See [docs/THREADS.md](../../docs/THREADS.md).

## Power management

Nordic SoCs (nRF52/53/54L): `Power.LightSleep` is System ON idle (the kernel idles the CPU,
RAM and peripherals stay on) with timer and GPIO-edge wake. With `CONFIG_POWEROFF=y`
(`overlay-poweroff.conf`) `Power.DeepSleep` is System OFF with GPIO-level wake - plus the GRTC
timer on nRF54L - and `Power.Shutdown` is System OFF with reset as the only way back. Wake from
System OFF restarts the firmware. Other SoCs: `Power.Shutdown` through `sys_poweroff()`.

See [sleep, wake pins and shutdown](../../docs/POWER.md) for the exact support matrix,
`Hal.Has("Power.LightSleep")` / `Power.DeepSleep.Pin` checks, GPIO restrictions and
Studio/recovery precautions. Unsupported modes throw; they do not fall back to delay.

## Rotary encoders

[RotaryEncoder](../../docs/ENCODER.md) prefers a board-supplied native counter backend, otherwise GPIO interrupts,
with software GPIO decoding only when no native backend supports the selected
pins. `encoder.Backend` reports the actual selection. See the guide for pin
bindings, resource ownership, setup and counter-service limits.
