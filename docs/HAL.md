# Hardware API (modules/hal, `MCS_ENABLE_HAL`)

MicroCS talks to hardware through one C table, `mcs_hal_t` ([`include/mcs_hal.h`](../include/mcs_hal.h)).
A port fills in the functions its chip has; MicroCS turns them into C# classes. You normally
do not write the table yourself — pick a port:

| Port | Init call | Docs |
|---|---|---|
| STM32 (Cube HAL, every family) | `mcs_stm32_hal_init(&hal, &board)` | [ports/stm32](../ports/stm32/README.md) |
| ESP32 family (ESP-IDF 5) | `mcs_esp32_hal_init(&hal, &pins)` | [ports/esp32](../ports/esp32/README.md) |
| RP2040 / RP2350 (pico-sdk) | `mcs_rp2_hal_init(&hal, &pins)` | [ports/rp2](../ports/rp2/README.md) |
| Zephyr (devicetree) | `mcs_zephyr_hal_init(&hal, NULL)` | [ports/zephyr](../ports/zephyr/README.md) |
| Arduino (any 32-bit core) | `mcs_arduino_hal_init(&hal, &cfg)` | [ports/arduino](../ports/arduino/README.md) |
| Simulator (host, tests) | `mcs_hal_sim_init(&hal, &sim)` | [below](#simulator-board) |
| Your own | fill `mcs_hal_t` | [below](#writing-a-board-table) |

Then `mcs_hal_open_lib(vm, &hal)` (library use) or `cfg.hal = &hal` (`mcs_runtime`).

## Power management

[Power management](POWER.md) covers `Power.Sleep`, wake-pin selection, light/deep sleep
and true shutdown, with per-mode/per-source capabilities and a port support matrix.
Hardware modes are synchronous; Studio cannot cancel until wake. HAL API v4 appends
optional power callbacks/masks; all v3 peripheral/DMA members remain unchanged.

## Rotary encoders

[`RotaryEncoder`](ENCODER.md) uses hardware PCNT / timer encoder / PIO counting first, with GPIO decoding only when unavailable,
with atomic position/reset, deterministic disposal and an optional push-button input.
Supported by the simulator, ESP32, RP2, STM32, Arduino and Zephyr ports.

## Concepts

* **Static and object APIs.** Every peripheral has static methods (`GPIO.Write(13, 1)`,
  `I2C.Read(0, 0x48, 2)`); the common ones also have objects that remember their
  settings (`new Pin("PA5", GPIO.Output)`, `new I2cDevice(0, 0x48)`, `new SpiDevice(0, 10, 8_000_000, 0)`).
* **Pins** are numbers or names. Names are resolved by the port (`"PA5"`, `"GPIO21"`,
  `"GP15"`, `"P0.13"`, `"LED"`, `"A0"`), so the same script reads naturally on each board.
  `GPIO.Pin("PC13")` returns the number.
* **Only what exists is registered.** If the board has neither native CAN nor the MCP2515 SPI/GPIO transport, there is no `CAN` class.
  `Hal.Has("CAN")` queries native CAN; `Hal.Has("CAN.Mcp2515")` queries external-controller transport. Native CAN is false on MCUs without a controller — scripts can adapt: `if (Hal.Has("DAC")) DAC.Write(0, 2048);`.
  Names for `Has`: `GPIO GPIO.IRQ UART I2C SPI ADC DAC PWM Timer I2S Microphone QSPI CAN Watchdog RTC Reset Bootloader`,
  `GPIO.Configure` `UART.Configure` `I2C.Configure` `SPI.Configure` `QSPI.Configure`
  `PWM.Configure` `ADC.Configure` (full configuration objects), `DMA` `DMA.Memory` `DMA.SPI`
  `DMA.I2C` `DMA.UART` `DMA.QSPI` (transfers that really run in the background),
  `Drivers`, and the drivers / classes added by [device drivers](DRIVERS.md) (`ws2812`, `LedStrip`, yours).
* **Errors are exceptions.** Driver results map to `IOException` (bus error, NACK),
  `TimeoutException`, `NotSupportedException` (pin/bus not available) and
  `ArgumentException` / `ArgumentOutOfRangeException` (bad values). Catch them like in .NET.
* **Transfers** are up to `MCS_HAL_MAX_XFER` (256) bytes per call; data can be `byte[]`,
  `List<byte>` or a `string`. A [`DmaBuffer`](DMA.md) has no size limit.
* **Configuration objects** (API v3). Every peripheral can also be opened with a settings
  object — pins, pulls, drive strength, filters, DMA and board options:
  `SPI.Open(1, new SpiConfig(20_000_000, 0, 6, 7) { Cs = 10 })`,
  `GPIO.Configure(4, new GpioConfig(GPIO.Input, GPIO.PullUp) { Schmitt = true })`.
  Unset properties stay at the board default; settings a board cannot honour throw
  `NotSupportedException` with the reason. See [Peripheral configuration](PERIPHERALS.md).
* **DMA / asynchronous transfers** (API v3). `SPI.WriteAsync(1, frame)` and friends return a
  `DmaTransfer` at once and run in the background where the board has DMA (ESP32, RP2),
  synchronously elsewhere. See [DMA](DMA.md).

## Interrupts, timers and events

Callbacks never run inside the ISR. The driver queues an event (`mcs_hal_post()`, lock-free
and ISR-safe) and the VM runs the C# callback at the next safe point — between statements,
during `Thread.Sleep`, in the REPL loop, or when you call `Hal.Poll()`. So a handler may
allocate, print, use I²C, throw… without any of MicroPython's hard-IRQ restrictions.

```csharp
var button = new Pin(2, GPIO.InputPullUp);
button.OnChange(GPIO.Falling, (bool level) => Console.WriteLine("pressed"));   // 1 arg: level
GPIO.OnChange(3, GPIO.Both, (int pin, bool level) => { /* 2 args: pin + level */ });
GPIO.Off(3);                                                 // disable

Timer.Start(0, 1000, () => samples.Add(ADC.Read(0)));         // every 1000 µs
Timer.Once(1, 500_000, () => Console.WriteLine("0.5 s later"));
UART.OnReceive(1, (int available) => Console.Write(UART.ReadString(1, available)));
CAN.OnReceive(0, (int pending) => { CanFrame f; while ((f = CAN.Receive(0)) != null) Handle(f); });

Hal.OnEvent(5, (int source, int value) => { });               // your own C events:
// C side: mcs_hal_post(MCS_HAL_EV_USER + 5, source, value);  (from any ISR)
Hal.Run(10_000);                                              // dispatch events for 10 s
```

Up to `MCS_HAL_MAX_CALLBACKS` (16) handlers; the queue holds `MCS_HAL_EVENT_QUEUE` (32)
events, overflow is counted in `Hal.DroppedEvents`. When you drive the VM yourself, call
`mcs_hal_poll(vm)` from your main loop (the runtime, the shell and the scheduler already do).

## C# reference

Optional arguments are shown in `[brackets]`.

### GPIO and Pin
| Member | Description |
|---|---|
| `GPIO.Mode(pin, mode)` | `GPIO.Input`, `Output`, `InputPullUp`, `InputPullDown`, `OpenDrain`, `Analog` |
| `GPIO.Write(pin, value)` | `bool` or `int` (0 = low) |
| `GPIO.Read(pin)` → `bool` · `GPIO.Toggle(pin)` | |
| `GPIO.Pin(name)` → `int` | resolve `"PA5"`, `"GPIO21"`, `"LED"` … |
| `GPIO.OnChange(pin, edge, callback)` · `GPIO.Off(pin)` | edges `GPIO.Rising`, `Falling`, `Both` |
| `GPIO.PulseIn(pin, level[, timeoutUs])` → µs | length of a pulse (ultrasonic sensors, IR) |
| `GPIO.Configure(pin, GpioConfig)` | pull, speed, drive, Schmitt, hold, invert, initial level, alternate function, filter — [details](PERIPHERALS.md#gpioconfig--gpioconfigurepin-cfg-new-pinpin-cfg-pinconfigurecfg) |
| `new Pin(pin[, mode or GpioConfig])` | `Write(v)`, `Read()`, `Toggle()`, `High()`, `Low()`, `SetMode(m)`, `OnChange(edge, fn)`, `Value` (get/set), `Number` |

### UART
| Member | Description |
|---|---|
| `UART.Open(port, baud[, dataBits, parity, stopBits])` · `UART.Open(port, UartConfig)` | parity `UART.ParityNone`, `ParityOdd`, `ParityEven` |
| `UART.WriteAsync(port, data)` · `UART.ReadAsync(port, DmaBuffer)` → `DmaTransfer` | [DMA](DMA.md) |
| `UART.Write(port, data)` · `UART.WriteLine(port[, text])` | string or bytes |
| `UART.Read(port, max[, timeoutMs])` → `byte[]` · `UART.ReadString(...)` → `string` | returns what arrived |
| `UART.ReadLine(port[, timeoutMs = 1000])` → `string` or `null` | without the line ending |
| `UART.Available(port)` · `UART.OnReceive(port, fn(int available))` · `UART.Close(port)` | |

### I²C
| Member | Description |
|---|---|
| `I2C.Open(bus[, hz = 100000])` · `I2C.Open(bus, I2cConfig)` | |
| `I2C.WriteAsync` · `ReadAsync` · `WriteReadAsync` → `DmaTransfer` | [DMA](DMA.md) |
| `I2C.Write(bus, addr, data)` · `I2C.Read(bus, addr, n)` → `byte[]` | 7-bit addresses |
| `I2C.WriteRead(bus, addr, data, n)` → `byte[]` | repeated start |
| `I2C.ReadRegister(bus, addr, reg)` · `ReadRegisters(bus, addr, reg, n)` · `WriteRegister(bus, addr, reg, value or bytes)` | register-style devices |
| `I2C.Scan(bus)` → `List<int>` | responding addresses |
| `new I2cDevice(bus, addr)` | `Write`, `Read`, `WriteRead`, `ReadRegister`, `ReadRegisters`, `WriteRegister`, `Address`, `Bus` |

### SPI
| Member | Description |
|---|---|
| `SPI.Open(bus[, hz = 1 MHz, mode = 0, lsbFirst = 0])` · `SPI.Open(bus, SpiConfig)` | mode 0–3 |
| `SPI.TransferAsync(bus, tx, rx[, cs])` · `WriteAsync(bus, data[, cs])` · `ReadAsync(bus, rx[, cs])` → `DmaTransfer` | [DMA](DMA.md) |
| `SPI.Transfer(bus, data[, csPin])` → `byte[]` | full duplex |
| `SPI.Write(bus, data[, csPin])` · `SPI.Read(bus, n[, csPin])` | |
| `new SpiDevice(bus, csPin, hz, mode)` · `new SpiDevice(bus, csPin, SpiConfig)` | `Transfer(data)`, `Write(data)`, `Read(n)`, `WriteRead(cmd, n)` — CS handled, bus re-configured per device |

### ADC, DAC, PWM
| Member | Description |
|---|---|
| `ADC.Read(ch)` → raw · `ADC.ReadMillivolts(ch)` · `ADC.ReadVoltage(ch)` → `double` | calibrated where the chip supports it (ESP32) |
| `ADC.ReadAverage(ch[, n = 16])` · `ADC.Resolution` · `ADC.ReferenceMillivolts` | |
| `DAC.Write(ch, value)` · `DAC.WriteMillivolts(ch, mV)` · `DAC.Resolution` | |
| `PWM.Set(ch, hz, duty 0.0–1.0)` · `PWM.SetPermille(ch, hz, 0–1000)` | 16-bit duty where the port supports it |
| `PWM.SetPulse(ch, hz, pulseUs)` · `PWM.Servo(ch, degrees[, minUs = 500, maxUs = 2500])` | servos at 50 Hz |
| `PWM.Tone(ch, hz)` · `PWM.Stop(ch)` | buzzers |
| `ADC.Configure(ch, AdcConfig)` · `PWM.Configure(ch, PwmConfig)` | resolution, attenuation, oversampling · pin, resolution, polarity, centre-aligned |

### Timer, Watchdog, RTC, Hal
| Member | Description |
|---|---|
| `Timer.Start(id, periodUs, fn)` · `Timer.Once(id, delayUs, fn)` · `Timer.Stop(id)` | hardware timers |
| `Watchdog.Start(timeoutMs)` · `Watchdog.Feed()` | once started, the script must feed it |
| `RTC.Now` → Unix seconds · `RTC.Set(seconds)` | |
| `Hal.Board`, `Hal.ApiVersion`, `Hal.CpuHz`, `Hal.UniqueId` (hex string), `Hal.Micros` | |
| `Hal.Has(name)`, `Hal.Poll()`, `Hal.Run([ms])`, `Hal.DelayMicroseconds(us)`, `Hal.Reset()`, `Hal.Bootloader()` | `Hal.Has` also answers the network names (`"Wifi"`, `"EspNow"`, `"Tls"`, …, see [NETWORK.md](NETWORK.md)) |
| `Hal.Options([peripheral])` → `List<string>` | board-specific options for configuration objects |
| `Hal.OnEvent(n, fn(source, value))`, `Hal.Post(n[, source, value])`, `Hal.DroppedEvents` | user events |

### LedStrip (WS2812 / NeoPixel)
| Member | Description |
|---|---|
| `new LedStrip(pin, count[, order = LedStrip.GRB])` | WS2812/WS2812B/SK6812 on any GPIO; `pin` may be a name (`"GP16"`, `"NEOPIXEL"`); `LedStrip.GRB`, `RGB`, `GRBW` (SK6812 RGBW) |
| `strip[i]` (get/set, `0xRRGGBB` or `0xWWRRGGBB`) · `GetPixel(i)` · `SetPixel(i, color)` · `SetPixel(i, r, g, b[, w])` | colours are kept in RAM until `Show()` |
| `Fill(color[, first, count])` · `Clear()` · `Show()` · `Dispose()` | `Show()` applies `Brightness` and the wire order and sends the frame |
| `Count`, `Pin`, `Brightness` (0–255, default 255) | |
| `LedStrip.Rgb(r, g, b[, w])` · `LedStrip.Hsv(hue 0–359[, s = 255, v = 255])` | colour helpers |

`LedStrip` comes from the built-in **`ws2812` driver** ([DRIVERS.md](DRIVERS.md)): it is
registered when the build has it (`MCS_ENABLE_WS2812`, CMake `-DMICROCS_WS2812=OFF` turns it
off) and the port provides a backend — `Hal.Has("LedStrip")` / `Drivers.Has("ws2812")` tell.
A firmware can replace the backend (e.g. SPI + DMA) with `mcs_driver_register`.

| Port | Backend | Notes |
|---|---|---|
| RP2040 / RP2350 | PIO state machine (pio1, then pio0), up to 4 strips | any pin; `"NEOPIXEL"` = `PICO_DEFAULT_WS2812_PIN` (RP2040-Zero: GP16) |
| ESP32 / S2 / S3 / C3 / C6 / H2 / P4 | RMT TX channel, up to 2 strips | any pin; not on ESP32-C2 (no RMT); `"NEOPIXEL"` = S3 GPIO48, C3/C6/H2 GPIO8 |
| STM32 | cycle-timed bit-bang (SysTick), interrupts off during `Show()` | ~30 µs per LED with IRQs masked; needs HCLK ≥ 24 MHz |
| Zephyr | `led_strip` driver on the devicetree alias `led-strip` | `CONFIG_LED_STRIP=y`; the pin comes from the devicetree |
| Arduino | ESP32 core 3 RMT, Arduino-Pico PIO, otherwise Adafruit_NeoPixel | for the last one `#include <Adafruit_NeoPixel.h>` in the sketch |
| Simulator | logs `[sim] ledstrip gpio N: …` with `--sim-log` | |

### Servo
| Member | Description |
|---|---|
| `new Servo(channel[, minUs = 500, maxUs = 2500[, maxAngle = 180]])` | hobby servo (SG90, MG90S, MG996R …) or ESC on PWM channel `channel`; Arduino's range is `544, 2400` |
| `Angle` (get/set) · `Write(deg)` · `Read()` | degrees, int or float, `0..MaxAngle` (`ArgumentOutOfRangeException` outside) |
| `Pulse` (get/set) · `WritePulse(us)` | pulse width in µs, `MinPulse..MaxPulse` |
| `MoveTo(deg, ms)` | smooth (ease in/out) sweep to `deg` in `ms`, blocks; ends exactly on the target |
| `Detach()` / `Stop()` · `Attach()` · `Attached` | stop the 50 Hz signal (servo goes limp) / resume it |
| `Channel`, `MinPulse`, `MaxPulse`, `MaxAngle` · `Dispose()` | |

`Servo` comes from the built-in **`servo` driver** ([DRIVERS.md](DRIVERS.md#the-built-in-servo-driver)):
the default backend is the board's PWM at 50 Hz, so it works wherever `PWM` does (and in
the simulator); a firmware can register another backend (PCA9685, servo bus).
`Hal.Has("Servo")` / `Drivers.Has("servo")` tell; `MCS_ENABLE_SERVO 0` (CMake
`-DMICROCS_SERVO=OFF`) leaves it out.

```csharp
var pan = new Servo(0);            // PWM channel 0
pan.Angle = 90;                    // centre
pan.MoveTo(180, 1000);             // sweep in 1 s
```

### Microphone (PDM, API v7)

Digital (PDM) microphones deliver signed 16-bit PCM through the board's decimator; one call
opens the stream, reads block it until audio arrives. `Hal.Has("Microphone")`,
`Microphone.Count` = number of microphones.

```csharp
Microphone.Open(0, 16000);                 // mic 0, 16 kHz mono; (0, 16000, 2) stereo, 4th arg gain in dB (-20..20)
int[] samples = Microphone.Read(0, 160);   // 10 ms of audio, signed 16-bit; stereo is interleaved L, R
byte[] pcm = Microphone.ReadBytes(0, 256); // raw little-endian PCM (WAV data, sockets, files)
int level = Microphone.Level(0, 1000);     // RMS of the next 1000 samples, DC removed, 0..32767
Microphone.Close(0);
```

`Read` / `ReadBytes` / `Level` take an optional timeout (ms, default 1000) for the first block and
return fewer samples if the stream stops. `Read` takes any count (up to 65536 samples), `ReadBytes`
at most 256 bytes per call. A stream that never delivers audio throws `TimeoutException`. Reading a closed microphone throws `IOException`;
bad rates (1000..96000), channel counts or microphone numbers throw `ArgumentOutOfRangeException`.
Zephyr: the DMIC API on the devicetree alias `mcs-mic0` (or `dmic0`, `dmic20`, node `pdm20`),
`CONFIG_AUDIO_DMIC=y` ([ports/zephyr](../ports/zephyr/README.md)); the Seeed XIAO nRF54LM20A has one
on board. The simulator's microphone 0 plays a 1 kHz tone (amplitude 8000, DC +100).

### I²S, QSPI, CAN
| Member | Description |
|---|---|
| `I2S.Open(bus, rate, bits, channels[, direction = I2S.Transmit, format])` | `I2S.Transmit`, `Receive`, `Duplex` |
| `I2S.WriteSamples(bus, int[])` · `I2S.ReadSamples(bus, n)` → `int[]` | signed samples, packed to `bits` |
| `I2S.Write(bus, bytes[, timeoutMs])` · `I2S.Read(bus, n[, timeoutMs])` · `I2S.Close(bus)` | raw bytes |
| `QSPI.Open(bus[, hz])` · `QSPI.Command(bus, instr[, address])` | NOR-flash style commands |
| `QSPI.Read(bus, instr, address, n[, dummy, dataLines, addrBytes])` · `QSPI.Write(bus, instr, address, data[, dataLines, addrBytes])` | address `-1` = no address phase |
| `QSPI.Transfer(bus, instr, instrLines, address, addrBytes, addrLines, dummy, dataLines, bytes or count)` | every phase explicit (OSPI, displays, PSRAM) |
| `CAN.Open(bus[, bitrate = 500000])` · `CAN.Send(bus, id, data[, extended])` · `CAN.Send(bus, frame)` | classic CAN / TWAI |
| `CAN.Receive(bus[, timeoutMs])` → `CanFrame` or `null` · `CAN.OnReceive(bus, fn(int pending))` | callbacks on every backend |
| `CAN.Open(bus, CanConfig)` · `CAN.OpenMcp2515(bus, spiBus, csPin[, oscillatorHz[, bitrate[, mode]]])` · `CAN.Close(bus)` | [native / external CAN setup](CAN.md), listen-only, loopback and RTR |
| `new CanFrame(id, data[, extended])` | `Id`, `Extended`, `Remote`, `Length`, `Data`, `ToString()` |

### Byte helpers
`Encoding.UTF8` / `Encoding.ASCII` (`GetBytes`, `GetString(bytes[, index, count])`,
`GetByteCount`) and little-endian `BitConverter` (`GetBytes`, `ToInt16`, `ToUInt16`,
`ToInt32`, `ToUInt32`, `ToInt64`, `ToSingle`, `ToDouble`, `ToBoolean`, `ToString` →
`"01-AB-FF"`) are registered together with the HAL — they are what drivers need for packets.

## Writing a board table

Fill only what your hardware has; every member is optional. Functions return `>= 0` on success
or a negative `MCS_HAL_E*` code.

```c
#include "mcs_hal.h"

static int my_mode(void* ctx, int pin, int mode) { gpio_config(pin, mode); return 0; }
static int my_write(void* ctx, int pin, int v)   { gpio_set(pin, v); return 0; }
static int my_read(void* ctx, int pin)           { return gpio_get(pin); }
static int my_irq(void* ctx, int pin, int edge)  { exti_enable(pin, edge); return 0; }

void EXTI_IRQHandler(void) {                      /* your interrupt */
    int pin = exti_pending_pin();
    mcs_hal_post(MCS_HAL_EV_GPIO, pin, gpio_get(pin));   /* ISR-safe */
}

static const mcs_hal_t board = {
    .board = "my-board",
    .gpio_mode = my_mode, .gpio_write = my_write, .gpio_read = my_read, .gpio_irq = my_irq,
    .i2c_write = my_i2c_write, .i2c_read = my_i2c_read,
    .adc_read = my_adc, .adc_bits = 12,
};
mcs_hal_open_lib(vm, &board);
```

Events can also be delivered from an RTOS queue via `.poll_event` instead of `mcs_hal_post`
(the ESP32 port does this). [`ports/template/mcs_port_template.c`](../ports/template/mcs_port_template.c)
lists every member with a stub. Board tables written for HAL v1 (1.3) compile unchanged.
API v3 (1.12) adds optional members: `*_configure` for the configuration objects plus a
`options` table ([Peripheral configuration](PERIPHERALS.md#ports-implementing-v3)), and
`dma_alloc` / `dma_copy` / `spi_transfer_async` … for background transfers
([DMA](DMA.md#ports-implementing-dma)). Boards without them keep working: the library falls
back to `*_open` and synchronous transfers. API v7 adds `mic_open` / `mic_read` / `mic_close` /
`mic_count` (PDM microphones: `mic_read` returns up to `n` bytes of 16-bit PCM, waiting up to the
timeout for the first, `0` when nothing arrived) and `bootloader`: restart into the bootloader that
installs new firmware - C# `Hal.Bootloader()`, `Hal.Has("Bootloader")`; the Zephyr port implements
it with the retained boot mode MCUboot's serial recovery reads (`CONFIG_RETENTION_BOOT_MODE`, the
XIAO nRF54LM20A V2 release), elsewhere it throws `NotSupportedException`.
Devices on top of the board (LED strips, displays, sensors ...) are not HAL members but
[drivers](DRIVERS.md): a C# front end plus a per-MCU backend, registered with `mcs_driver_register`.

## Simulator board

`./mcs --sim` and the tests use `mcs_hal_sim_init()`: 64 GPIOs (outputs read back; an output
with an interrupt fires on its own edges), UART loopback, I²C devices at 0x48 (TMP102, 25 °C),
0x50 (256-byte EEPROM) and 0x68 (register file, `WHO_AM_I` = 0x68), SPI loopback, 12-bit
ADC/DAC, PWM, 4 timers, I²S loopback, CAN loopback and a 4 KB QSPI NOR flash (JEDEC
`EF 40 16`). `--sim-log` traces every access; `--sim-virtual` uses a deterministic clock.
