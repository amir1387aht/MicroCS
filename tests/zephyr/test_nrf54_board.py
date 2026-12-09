#!/usr/bin/env python3
"""Static checks of the nRF54LM20 DK board files (no Zephyr needed):

* no pin is claimed twice by the MicroCS peripherals, the DK's fixed wiring (console, LEDs,
  buttons, MX25R64 flash) or each other - with and without nrf54lm20dk-tdm.overlay;
* PWM / TDM pins are in the P1/P3 power domain, ADC inputs are real AIN pins;
* the RRAM split: firmware partition from 0x0, storage and the BLE settings partition right
  behind it, together exactly the 2036 KB of the nRF54LM20A/B;
* the MCUboot release layout (nrf54lm20dk-mcuboot.overlay, mcuboot/nrf54lm20dk.overlay):
  MCUboot + slot 0 in the firmware's place, the same slot 0 for both images, files and
  settings where they are without MCUboot, and the Web Flasher's slot size.

    python3 tests/zephyr/test_nrf54_board.py
"""
import json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
EX = os.path.join(ROOT, "ports", "zephyr", "example")
COMMON = os.path.join(EX, "boards", "nrf54lm20dk_nrf54lm20_common.dtsi")
TDM = os.path.join(EX, "nrf54lm20dk-tdm.overlay")
RRAM_KB = 2036

# Fixed by the DK / its Zephyr board files (boards/nordic/nrf54lm20dk, Zephyr 4.4)
BOARD = {
    (1, 16): "uart20 TX (console)", (1, 17): "uart20 RX (console)",
    (1, 18): "uart20 RTS", (1, 19): "uart20 CTS",
    (1, 22): "LED0", (1, 25): "LED1", (1, 27): "LED2", (1, 28): "LED3",
    (1, 26): "SW0", (1, 9): "SW1", (1, 8): "SW2", (0, 5): "SW3",
    (2, 1): "spi00 SCK", (2, 2): "spi00 MOSI", (2, 4): "spi00 MISO", (2, 5): "MX25R64 CS", (2, 0): "MX25R64 RESET",
}
# Pins MicroCS turns on that come from the board files' own pinctrl
ENABLED_FROM_BOARD = {
    "uart30": {(0, 6): "uart30 TX", (0, 7): "uart30 RX", (0, 8): "uart30 RTS", (0, 9): "uart30 CTS"},
    "pwm21": {(3, 4): "pwm21 OUT0"},
}
# analog inputs whose pins Zephyr's nRF54LM20 DK ADC overlays name (samples/drivers/adc/adc_dt)
AIN = {2: (1, 30), 4: (1, 6), 6: (1, 4), 7: (1, 3)}
SHARED_OK = {frozenset({"LED1", "pwm20 OUT0"})}      # PWM.Set(0) drives LED1 on purpose
PORT_PINS = {0: 10, 1: 32, 2: 11, 3: 13}

failures = []


def fail(msg):
    failures.append(msg)
    print("FAIL:", msg)


def strip(text):
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def pinctrl_groups(text):
    """{state label: [(function, port, pin), ...]} of the &pinctrl nodes in text."""
    out = {}
    for m in re.finditer(r"(\w+):\s*\w+\s*\{\s*group1\s*\{\s*psels\s*=\s*(.*?);", text, re.S):
        out[m.group(1)] = [(f, int(p), int(n)) for f, p, n in
                           re.findall(r"NRF_PSEL\((\w+),\s*(\d+),\s*(\d+)\)", m.group(2))]
    return out


def node_body(text, ref):
    m = re.search(r"&" + ref + r"\s*\{(.*?)\n\};", text, re.S)
    return m.group(1) if m else None


def used_pins(texts):
    text = "\n".join(strip(t) for t in texts)
    groups = pinctrl_groups(text)
    use = {}

    def claim(pin, who):
        if pin[1] >= PORT_PINS[pin[0]]:
            fail(f"{who}: P{pin[0]}.{pin[1]:02d} does not exist (port {pin[0]} has {PORT_PINS[pin[0]]} pins)")
        use.setdefault(pin, []).append(who)

    for pin, who in BOARD.items():
        claim(pin, who)
    # the last assignment of pinctrl-0 wins (overlays come after the common file)
    for node in ("i2c21", "tdm", "pdm20", "uart30", "pwm21", "pwm20"):
        bodies = [b for b in (node_body(strip(t), node) for t in texts) if b]
        if not bodies or not any("okay" in b or "pinctrl-0" in b for b in bodies):
            continue
        state = None
        for b in bodies:
            m = re.search(r"pinctrl-0\s*=\s*<&(\w+)>", b)
            if m:
                state = m.group(1)
        if state:
            for f, p, n in groups.get(state, []):
                claim((p, n), f"{node} {f}")
        elif node in ENABLED_FROM_BOARD:
            for pin, who in ENABLED_FROM_BOARD[node].items():
                claim(pin, who)
    for m in re.finditer(r"zephyr,input-positive\s*=\s*<NRF_SAADC_AIN(\d+)>", text):
        a = int(m.group(1))
        if a not in AIN:
            fail(f"ADC: AIN{a}: pin unknown to this test - add it to AIN")
        else:
            claim(AIN[a], f"ADC AIN{a}")
    return use, groups


def check_layout(texts, name):
    use, groups = used_pins(texts)
    for pin, who in sorted(use.items()):
        if len(who) > 1 and frozenset(who) not in SHARED_OK and not (len(set(who)) == 1):
            fail(f"{name}: P{pin[0]}.{pin[1]:02d} claimed by {', '.join(who)}")
    for state, psels in groups.items():
        for f, p, n in psels:
            if (f.startswith("PWM_") or f.startswith("TDM_")) and p not in (1, 3):
                fail(f"{name}: {state} {f} on P{p}.{n:02d} - PWM20-22 / TDM reach only P1 and P3")
    print(f"{name}: {len(use)} pins checked")


def partitions(text):
    """{label: (start, size)} of the RRAM partitions defined in a devicetree fragment
    (ext_* partitions live on the external SPI flash: ext_partitions())."""
    parts = {}
    for m in re.finditer(r"(\w+):\s*partition@([0-9a-fA-F]+)\s*\{(.*?)\};", strip(text), re.S):
        if m.group(1).startswith("ext_"):
            continue
        reg = re.search(r"reg\s*=\s*<\s*(0x[0-9a-fA-F]+|\d+)\s+DT_SIZE_K\((\d+)\)\s*>", m.group(3))
        if not reg:
            fail(f"partition {m.group(1)}: reg not understood")
            continue
        start, size = int(reg.group(1), 0), int(reg.group(2)) * 1024
        if start != int(m.group(2), 16):
            fail(f"partition {m.group(1)}: unit address {m.group(2)} != reg start {start:#x}")
        if 'compatible = "zephyr,mapped-partition"' not in m.group(3):
            fail(f"partition {m.group(1)}: needs compatible zephyr,mapped-partition (Zephyr 4.4)")
        parts[m.group(1)] = (start, size)
    return parts


def check_partitions(text):
    parts = partitions(text)
    code, store, settings = (parts.get(n) for n in ("mcs_code_partition", "storage_partition", "settings_partition"))
    if not code or not store or not settings:
        fail("mcs_code_partition / storage_partition / settings_partition missing")
        return
    if code[0] != 0:
        fail("the firmware must start at 0x0 (no MCUboot)")
    if code[0] + code[1] != store[0]:
        fail("storage_partition must follow mcs_code_partition directly")
    if store[0] + store[1] != settings[0]:
        fail("settings_partition must follow storage_partition directly")
    if settings[0] + settings[1] != RRAM_KB * 1024:
        fail(f"partitions end at {settings[0] + settings[1]:#x}, the RRAM at {RRAM_KB * 1024:#x}")
    for name, (start, size) in parts.items():
        if start % 4096 or size % 4096:
            fail(f"{name} must be aligned to the 4 KB erase block")
    if settings[1] < 2 * 4096:
        fail("ZMS needs at least two sectors in settings_partition")
    for lbl in ("boot_partition", "slot0_partition", "slot1_partition", "storage_partition"):
        if f"/delete-node/ &{lbl};" not in text:
            fail(f"the board's {lbl} is not deleted")
    for chosen in ("zephyr,code-partition = &mcs_code_partition;", "zephyr,settings-partition = &settings_partition;"):
        if chosen not in text:
            fail(f"chosen {chosen.split(' =')[0]} missing")
    print(f"partitions: firmware {code[1] // 1024} KB @ 0x0, files {store[1] // 1024} KB @ {store[0]:#x}, "
          f"settings {settings[1] // 1024} KB @ {settings[0]:#x}")
    return parts


def check_mcuboot(plain):
    """Release layout: MCUboot + slot 0 replace mcs_code_partition, files and settings stay put;
    the bootloader's own overlay describes the same slot 0 (the Web Flasher checks its size)."""
    app = open(os.path.join(EX, "nrf54lm20dk-mcuboot.overlay")).read()
    boot = open(os.path.join(EX, "mcuboot", "nrf54lm20dk.overlay")).read()
    a = partitions(app)
    boot_p, slot0 = a.get("boot_partition"), a.get("slot0_partition")
    if not boot_p or not slot0:
        fail("nrf54lm20dk-mcuboot.overlay: boot_partition / slot0_partition missing")
        return
    if "/delete-node/ &mcs_code_partition;" not in app or "zephyr,code-partition = &slot0_partition;" not in app:
        fail("nrf54lm20dk-mcuboot.overlay must replace mcs_code_partition by slot0_partition")
    if boot_p != (0, 62 * 1024):
        fail("boot_partition must stay the board's 62 KB at 0x0")
    if boot_p[0] + boot_p[1] > slot0[0] or slot0[0] % 0x10000:
        fail("slot 0 must start on a 64 KB boundary after MCUboot")
    if slot0[0] + slot0[1] != plain["storage_partition"][0]:
        fail("slot 0 must end where the file system starts")
    m = re.search(r"&slot0_partition\s*\{\s*reg\s*=\s*<\s*(0x[0-9a-fA-F]+)\s+DT_SIZE_K\((\d+)\)", strip(boot))
    if not m or (int(m.group(1), 16), int(m.group(2)) * 1024) != slot0:
        fail("mcuboot/nrf54lm20dk.overlay: slot 0 differs from the application's")
    b = partitions(boot)
    for name in ("storage_partition", "settings_partition"):
        if b.get(name) != plain[name]:
            fail(f"mcuboot/nrf54lm20dk.overlay: {name} differs from the application's")
    if "/delete-node/ &slot1_partition;" not in boot:
        fail("mcuboot/nrf54lm20dk.overlay: slot 1 must be removed (single-slot MCUboot)")
    flasher = json.load(open(os.path.join(ROOT, "tools", "flasher", "boards.json")))
    entry = next((x for x in flasher if x["id"] == "nrf54lm20dk"), None)
    if not entry or entry["capacity"] != slot0[1]:
        fail("tools/flasher/boards.json: nrf54lm20dk capacity must be the slot 0 size")
    print(f"MCUboot layout: bootloader {boot_p[1] // 1024} KB @ 0x0, MicroCS {slot0[1] // 1024} KB @ {slot0[0]:#x}")


def check_xiao(dk_parts):
    """XIAO nRF54LM20A: the same RRAM layout as the DK (one firmware layout for both), the
    microphone on PDM20 and the build settings the microphone and PMIC need."""
    ov = open(os.path.join(EX, "boards", "xiao_nrf54lm20a_nrf54lm20a_cpuapp.overlay")).read()
    conf = open(os.path.join(EX, "boards", "xiao_nrf54lm20a_nrf54lm20a_cpuapp.conf")).read()
    parts = partitions(ov)
    for name in ("mcs_code_partition", "storage_partition", "settings_partition"):
        if parts.get(name) != dk_parts.get(name):
            fail(f"XIAO {name} {parts.get(name)} differs from the nRF54LM20 DK's {dk_parts.get(name)}")
    for need in ("mcs-mic0 = &pdm20;", "zephyr,code-partition = &mcs_code_partition;",
                 "zephyr,settings-partition = &settings_partition;"):
        if need not in ov:
            fail(f"XIAO overlay lacks {need}")
    if not re.search(r"&pdm20\s*\{[^}]*status\s*=\s*\"okay\"", strip(ov)):
        fail("XIAO overlay must enable pdm20")
    for need in ("CONFIG_AUDIO_DMIC=y", "CONFIG_REGULATOR=y", "CONFIG_USE_DT_CODE_PARTITION=y"):
        if need not in conf:
            fail(f"XIAO .conf lacks {need}")
    check_xiao_power_and_ext(ov, conf)
    print("XIAO nRF54LM20A: microphone on PDM20, layout shared with the DK")


def ext_partitions(text):
    """{label: (start, size)} of the ext_* (external SPI flash) partitions: fixed-partitions,
    hex sizes."""
    parts = {}
    for m in re.finditer(r"(ext_\w+):\s*partition@([0-9a-fA-F]+)\s*\{(.*?)\};", strip(text), re.S):
        reg = re.search(r"reg\s*=\s*<\s*(0x[0-9a-fA-F]+|\d+)\s+(0x[0-9a-fA-F]+|\d+)\s*>", m.group(3))
        if not reg or int(reg.group(1), 0) != int(m.group(2), 16):
            fail(f"partition {m.group(1)}: reg / unit address not understood")
            continue
        parts[m.group(1)] = (int(reg.group(1), 0), int(reg.group(2), 0))
    return parts


def check_xiao_power_and_ext(ov, conf):
    """IMU / microphone supply switched by MicroCS (not at boot), deferred IMU probes for both
    parts the board ships with, and "/ext" on the whole external flash (8 MB V1, 16 MB V2)."""
    s = strip(ov)
    for need in ("mcs-imu-power = &imu_vdd;", "mcs-mic-power = &dmic_vdd;", "mcs-imu1 = &lsm6dsv16x;"):
        if need not in s:
            fail(f"XIAO overlay lacks {need}")
    if not re.search(r"&dmic_vdd\s*\{[^}]*/delete-property/\s*regulator-boot-on;", s):
        fail("XIAO overlay: LDO1 must not be switched at boot (MicroCS enables it before the IMU probe)")
    if not re.search(r"&lsm6ds3tr_c\s*\{[^}]*zephyr,deferred-init;", s):
        fail("XIAO overlay: lsm6ds3tr_c must be zephyr,deferred-init (probed after LDO1)")
    if not re.search(r"lsm6dsv16x@6a\s*\{[^}]*st,lsm6dsv16x[^}]*zephyr,deferred-init;", s):
        fail("XIAO overlay: the lsm6dsv16x@6a node must be deferred too")
    if not re.search(r"&py25q64\s*\{[^{}]*status\s*=\s*\"okay\"", s):
        fail("XIAO overlay must enable py25q64")
    for name, text, size in (("V1", ov, 8 << 20),
                             ("V2", open(os.path.join(EX, "xiao_nrf54lm20a-v2.overlay")).read(), 16 << 20)):
        part = ext_partitions(text).get("ext_storage_partition")
        if part != (0, size):
            fail(f"XIAO {name}: ext_storage_partition {part} must cover the whole {size >> 20} MB flash")
    v2 = strip(open(os.path.join(EX, "xiao_nrf54lm20a-v2.overlay")).read())
    if "/delete-node/ &py25q64;" not in v2 or "jedec-id = [85 20 18];" not in v2:
        fail("xiao_nrf54lm20a-v2.overlay must replace the PY25Q64 with the PY25Q128")
    for need in ("CONFIG_SPI_NOR=y", "CONFIG_FLASH_PAGE_LAYOUT=y", "CONFIG_LSM6DSL=y", "CONFIG_LSM6DSV16X=y",
                 "CONFIG_MICROCS_HEAP_FROM_FREE_RAM=y", "CONFIG_MICROCS_RADIO=y"):
        if need not in conf:
            fail(f"XIAO .conf lacks {need}")
    if "- hal_st" not in open(os.path.join(EX, "..", "west-nrf54.yml")).read():
        fail("ports/zephyr/west-nrf54.yml must fetch hal_st (LSM6DSV16X driver)")
    print("XIAO nRF54LM20A: LDO1 switched by MicroCS, deferred IMU probes, /ext on the SPI flash")


def main():
    common = open(COMMON).read()
    plain = check_partitions(common)
    if plain:
        check_mcuboot(plain)
    tdm = open(TDM).read()
    check_layout([common], "default")
    check_layout([common, tdm], "with nrf54lm20dk-tdm.overlay")
    pdm = open(os.path.join(EX, "nrf54lm20dk-pdm.overlay")).read()
    check_layout([common, pdm], "with nrf54lm20dk-pdm.overlay")
    check_xiao(plain)
    for v in ("a", "b"):
        o = os.path.join(EX, "boards", f"nrf54lm20dk_nrf54lm20{v}_cpuapp.overlay")
        c = os.path.join(EX, "boards", f"nrf54lm20dk_nrf54lm20{v}_cpuapp.conf")
        if '#include "nrf54lm20dk_nrf54lm20_common.dtsi"' not in open(o).read():
            fail(f"{os.path.basename(o)} does not include the common dtsi")
        if "CONFIG_USE_DT_CODE_PARTITION=y" not in open(c).read():
            fail(f"{os.path.basename(c)}: CONFIG_USE_DT_CODE_PARTITION=y missing")
        if "CONFIG_MICROCS_RADIO=y" not in open(c).read():
            fail(f"{os.path.basename(c)}: CONFIG_MICROCS_RADIO=y missing (C# Radio)")
    print("test_nrf54_board: " + ("FAILED" if failures else "OK"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
