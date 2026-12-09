# Zephyr

One port for every board Zephyr supports — nRF52/53/54, NXP, STM32, RP2040, ESP32, SAM,
Silicon Labs… Devices come from the devicetree, so a new board usually needs only a small
overlay.

## 1. Workspace

Install the [Zephyr SDK and west](https://docs.zephyrproject.org/latest/develop/getting_started/index.html)
(Python venv + `pip install west`), then create a workspace with MicroCS as the manifest. It
fetches Zephyr 4.1 and the HALs for Nordic, RP2040 and STM32 plus LittleFS:

```sh
west init -m https://github.com/amir1387aht/MicroCS --mf ports/zephyr/west.yml microcs-ws
cd microcs-ws && west update
```

Already have a workspace? Add MicroCS as a project in your `west.yml`, or pass
`-DZEPHYR_EXTRA_MODULES=/path/to/MicroCS` to `west build`.

## 2. Build and flash

```sh
west build -b nrf52840dk/nrf52840 microcs/ports/zephyr/example
west flash
```

Other boards: `rpi_pico`, `nucleo_f429zi`, `native_sim/native/64` (runs on the PC:
`./build/zephyr/zephyr.exe`).

**nRF54LM20 DK (nRF54LM20A)** needs Zephyr 4.2 or newer, the **Seeed XIAO nRF54LM20A** 4.5 - use the 4.5.0 workspace:

```sh
west init -m https://github.com/amir1387aht/MicroCS --mf ports/zephyr/west-nrf54.yml microcs-ws
cd microcs-ws && west update && west sdk install -t arm-zephyr-eabi
west build -b nrf54lm20dk/nrf54lm20a/cpuapp microcs/ports/zephyr/example
west flash          # add --recover once if the chip is protected
```

No toolchain at hand? Program `microcs-<version>-nrf54lm20dk.hex` from the
[latest release](https://github.com/amir1387aht/MicroCS/releases/latest) once with nRF Connect
Programmer; later releases install from the [Web Flasher](https://amir1387aht.github.io/MicroCS/flash/).
The **XIAO nRF54LM20A** installs entirely from the Web Flasher (Nordic nRF54 → XIAO nRF54LM20A):
V1 boards through their on-board SWD debugger (WebUSB), V2 boards (one USB port, no debugger) once
through any CMSIS-DAP probe on the SWD pads, then over USB -
[details](../../ports/zephyr/README.md#seeed-studio-xiao-nrf54lm20a).

Pins, ADC/PWM/I2C/SPI/TDM, BLE, power modes and the RRAM layout:
[ports/zephyr/README.md](../../ports/zephyr/README.md#nrf54lm20a-nrf54lm20-dk).

Console on USB instead of a UART:

```sh
west build -b nrf52840dk/nrf52840 microcs/ports/zephyr/example -- \
    -DEXTRA_CONF_FILE=overlay-usb.conf -DEXTRA_DTC_OVERLAY_FILE=usb.overlay
```

## 3. Talk to it

Open the board's serial port at 115200 baud (nRF52840 DK: the J-Link VCOM) or
[MicroCS Studio](https://amir1387aht.github.io/MicroCS/), press Enter:

```text
> var led = new Pin("P0.14", GPIO.Output);    // LED2 on the nRF52840 DK (LED1 is the PWM demo)
> led.Toggle();
```

On the Seeed XIAO nRF54LM20A: `west build -b xiao_nrf54lm20a/nrf54lm20a/cpuapp microcs/ports/zephyr/example`,
then `Microphone.Open(0, 16000); Console.WriteLine(Microphone.Level(0, 1000));` reads its on-board
PDM microphone (pass a gain in dB as a 4th argument, -20..20). Its on-board nPM1300 charger and
IMU (LSM6DS3TR-C, or LSM6DSV16X on later boards) are MicroCS drivers, not part of the portable HAL: `Charger.Status`,
`Charger.BatteryVoltage` (`CONFIG_MICROCS_NPM1300_CHARGER=y`, on by default in the example's board
config) and `Imu.Accel()`, `Imu.Gyro()`, `Imu.Configure(...)`, `Imu.Name` (`CONFIG_MICROCS_IMU=y`) - check
`Drivers.Has("charger")` / `Drivers.Has("imu")` first, since a build without the option or the
devicetree node registers neither. The firmware switches the IMU and microphone supply (LDO1) on
itself before using them. Files: `/` is the 996 KB of RRAM after the 1024 KB firmware, `/ext` the
board's 8 MB SPI-NOR flash (16 MB on V2), e.g. `new DriveInfo("/ext")` or
`File.WriteAllText("/ext/log.txt", ...)`. The C# heap takes the RAM the image leaves free, up to
400 KB. Power: `Imu.Sleep()` / `Imu.Wake()` / `Imu.SetPower(accel, gyro)`,
`Microphone.Close(0)`, `Power.DeepSleep(ms)` (IMU, microphone and flash powered down first),
`Pmic.Hibernate(ms)` (every rail off, battery only). Taps: `Imu.Tap(Imu.TapSingle | Imu.TapDouble)`
with `Imu.OnTap((type, dir) => ...)` callbacks (or `Imu.ReadTap()`); `Power.SetWakePin(Imu.TapPin,
true)` wakes a DeepSleep on a tap. `Imu.StartStream(hz)` / `Imu.ReadSamples()` deliver every sample
through the IMU's FIFO. Charger: `Charger.BatteryPercent`, `Enabled`, `ChargeCurrent`, `VBusLimit`;
`Pmic.Led(n, on)`. The proprietary 2.4 GHz radio: `Radio.Open(40)`, `Radio.Send(data)` /
`Radio.Receive(ms)` (Enhanced ShockBurst, nRF24L01+ compatible), one at a time with Bluetooth LE
(`Ble.Disable()` / `Radio.Close()`).

On the nRF54LM20 DK: `new Pin("LED0", GPIO.Output)` (P1.22; `"LED0"`..`"LED3"` and
`"SW0"`..`"SW3"` come from the board's `led0`.. / `sw0`.. aliases on every Zephyr board).

## 4. Give C# your devices

Buses are devicetree aliases. In `microcs/ports/zephyr/example/boards/<board>.overlay`
(or your app's overlay):

```dts
/ {
    aliases {
        mcs-i2c0 = &i2c0;          /* I2C.Open(0) */
        mcs-spi0 = &spi1;          /* SPI bus 0 */
        mcs-uart1 = &uart1;        /* UART.Open(1, ...) */
    };
    zephyr,user {
        io-channels = <&adc 0>;    /* ADC.Read(0) */
        pwms = <&pwm0 0 PWM_MSEC(20) PWM_POLARITY_NORMAL>;   /* PWM.Set(0, ...) */
    };
};
```

Pins, pull-ups and speeds of the buses are set in the devicetree too (`pinctrl`,
`clock-frequency`). The full table: [ports/zephyr/README.md](../../ports/zephyr/README.md#devices-come-from-the-devicetree).

## 5. Options

`prj.conf` or `-DEXTRA_CONF_FILE=...`: `CONFIG_MICROCS_HEAP_SIZE`, `CONFIG_MICROCS_THREADS=y`
(`overlay-threads.conf`), TinyFS (`overlay-tinyfs.conf`), YAFFS2, U8g2 displays
(`CONFIG_MICROCS_U8G2=y`, [U8G2.md](../U8G2.md)), LVGL (`CONFIG_LVGL=y` and `CONFIG_MICROCS_LVGL=y`, [LVGL.md](../LVGL.md)) — see the [Kconfig table](../../ports/zephyr/README.md#kconfig).

## Your program on the board

```sh
python3 microcs/tools/mcs_remote.py --port /dev/ttyACM0 put blink.cs /main.cs + run /main.cs
```

## Troubleshooting

| Symptom | Fix |
|---|---|
| `I2C.Scan: not supported` (or `I2C.Write: …`) | no `mcs-i2c0` alias and no `i2c0` node enabled — add the alias / `status = "okay"` |
| files are lost on reset | the board has no `storage_partition`: add one in the overlay (see `boards/rpi_pico.overlay`) |
| `nrf54lm20dk/...` is an unknown board | Zephyr older than 4.2: use `ports/zephyr/west-nrf54.yml` |
| nRF54LM20 DK: `west flash` fails with a protection error | `west flash --recover` once (erases the chip) |
| Web Flasher: "MCUboot serial recovery did not answer" | install the release `.hex` once; close Studio; pick the serial port that shows the MicroCS banner; hold BUTTON 0 while pressing RESET |
| nRF54LM20 DK: USB console does not enumerate | use the *nRF USB* connector and `overlay-usbd.conf` (the legacy `overlay-usb.conf` stack cannot drive USBHS) |
| `west: unknown command "build"` | run it inside the workspace (`microcs-ws`) with the venv active |

More: [ports/zephyr/README.md](../../ports/zephyr/README.md).
