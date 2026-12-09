#!/usr/bin/env python3
"""Static checks of the XIAO nRF54LM20A release firmware (no Zephyr, no hardware needed):

* V1 (SAMD11 debugger, no bootloader): MicroCS from 0x0 in mcs_code_partition, the Web Flasher's
  SWD limit is exactly that partition, so an install never reaches the file system;
* V2 (native USB): the application and MCUboot overlays give the same boot / slot 0 / storage /
  settings partitions, slot 0 ends where the file system starts, and the Web Flasher, the image
  checker and the build script agree on slot 0 (address, size) and the SWD image's MCUboot offset;
  serial recovery is on USB CDC ACM with the USER button, the retained boot mode and the PMIC
  left alone; the app's console is USB and Hal.Bootloader() is built from the boot mode;
* tools/check_nrf54_image.py accepts a well-formed raw / MCUboot image and its merged hex and
  refuses the mistakes it exists to catch;
* the release workflow builds every nRF54 target the Web Flasher offers.

    python3 tests/zephyr/test_nrf54_release.py
"""
import hashlib, json, os, re, struct, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
EX = os.path.join(ROOT, "ports", "zephyr", "example")
failures = []


def fail(msg):
    failures.append(msg)
    print("FAIL:", msg)


def read(*p):
    return open(os.path.join(ROOT, *p)).read()


def strip(text):
    return re.sub(r"/\*.*?\*/", "", text, flags=re.S)


def partitions(text):
    """{label: (start, size)} of the RRAM partitions defined in a devicetree fragment
    (ext_* partitions live on the external SPI flash: ext_partitions())."""
    parts = {}
    for m in re.finditer(r"(\w+):\s*partition@([0-9a-fA-F]+)\s*\{(.*?)\};", strip(text), re.S):
        if m.group(1).startswith("ext_"):
            continue
        reg = re.search(r"reg\s*=\s*<\s*(0x[0-9a-fA-F]+|\d+)\s+DT_SIZE_K\((\d+)\)\s*>", m.group(3))
        if not reg or int(reg.group(1), 0) != int(m.group(2), 16):
            fail(f"partition {m.group(1)}: reg / unit address not understood")
            continue
        parts[m.group(1)] = (int(reg.group(1), 0), int(reg.group(2)) * 1024)
    return parts


def need(text, items, where):
    for s in items:
        if s not in text:
            fail(f"{where} lacks {s}")


def load_checker():
    src = read("tools", "check_nrf54_image.py")
    ns = {"__name__": "check_nrf54_image"}
    exec(compile(src, "check_nrf54_image.py", "exec"), ns)
    return ns


def ihex(chunks):
    """Intel HEX of [(address, bytes)]."""
    out, upper = [], None
    def rec(kind, addr, data):
        body = bytes([len(data), addr >> 8, addr & 255, kind]) + data
        out.append(":" + (body + bytes([(-sum(body)) & 255])).hex().upper())
    for base, data in chunks:
        for i in range(0, len(data), 16):
            a = base + i
            if a >> 16 != upper:
                upper = a >> 16
                rec(4, 0, upper.to_bytes(2, "big"))
            rec(0, a & 0xFFFF, data[i:i + 16])
    rec(1, 0, b"")
    return "\n".join(out) + "\n"


def raw_image(n, sp=0x20040000, reset=0x201):
    body = bytearray((i * 13 + 5) & 255 for i in range(n))
    struct.pack_into("<II", body, 0, sp, reset)
    return bytes(body)


def mcuboot_image(payload, version=(1, 2, 3)):
    hdr = 0x800
    head = bytearray(b"\xff" * hdr)
    struct.pack_into("<IIHHII BBHI", head, 0, 0x96F3B83D, 0, hdr, 0, payload, 0, version[0], version[1], version[2], 0)
    signed = bytes(head) + raw_image(payload)
    tlv = struct.pack("<HH", 0x6907, 4 + 36 + 68) + struct.pack("<HH", 0x10, 32) + hashlib.sha256(signed).digest() \
        + struct.pack("<HH", 0x24, 64) + b"\x07" * 64
    return signed + tlv


def check_v1(flasher):
    ov = read("ports", "zephyr", "example", "boards", "xiao_nrf54lm20a_nrf54lm20a_cpuapp.overlay")
    code = partitions(ov).get("mcs_code_partition")
    v1 = flasher.get("xiao_nrf54lm20a")
    if not v1 or not code:
        return fail("XIAO V1 board entry / mcs_code_partition missing")
    if code[0] != 0 or v1["swd"]["limit"] != code[1] or v1["methods"] != ["swd"] or "variant" in v1["swd"]:
        fail(f"XIAO V1: the SWD limit {v1['swd']['limit']:#x} must be mcs_code_partition {code}")
    if v1["swd"]["parts"] != [0x054BC20A]:
        fail("XIAO V1: only the nRF54LM20A part code")
    rel = read("ports", "zephyr", "example", "release-xiao_nrf54lm20a.conf")
    need(rel, ["CONFIG_BT_SETTINGS=y", "CONFIG_ZMS=y", "CONFIG_BT_APP_PASSKEY=y"], "release-xiao_nrf54lm20a.conf")
    print(f"XIAO V1: MicroCS {code[1] // 1024} KB from 0x0, SWD writes stay below {code[1]:#x}")


def check_v2(flasher, checker):
    hw = strip(read("ports", "zephyr", "example", "xiao_nrf54lm20a-v2-hw.overlay"))
    app = read("ports", "zephyr", "example", "xiao_nrf54lm20a-v2.overlay")
    boot = read("ports", "zephyr", "example", "mcuboot", "xiao_nrf54lm20a-v2.overlay")
    v1ov = read("ports", "zephyr", "example", "boards", "xiao_nrf54lm20a_nrf54lm20a_cpuapp.overlay")
    a, b, base = partitions(app), partitions(boot), partitions(v1ov)
    for name in ("boot_partition", "slot0_partition"):
        if a.get(name) != b.get(name):
            fail(f"V2 {name}: application {a.get(name)} != MCUboot {b.get(name)}")
    for name in ("storage_partition", "settings_partition"):
        if b.get(name) != base.get(name):
            fail(f"V2 MCUboot {name} {b.get(name)} != MicroCS {base.get(name)} (files must stay put)")
    bp, s0 = a.get("boot_partition"), a.get("slot0_partition")
    if not bp or not s0:
        return fail("V2: boot_partition / slot0_partition missing")
    if bp[0] != 0 or bp[0] + bp[1] != s0[0] or s0[0] + s0[1] != base["storage_partition"][0]:
        fail(f"V2: MCUboot {bp} + slot 0 {s0} must fill 0x0 .. the file system")
    if "/delete-node/ &mcs_code_partition;" not in app or "/delete-node/ &slot1_partition;" not in boot \
            or "slot1_partition" in b:
        fail("V2: the app replaces mcs_code_partition, MCUboot has no slot 1")
    v2 = flasher.get("xiao_nrf54lm20a_v2")
    if not v2:
        return fail("tools/flasher/boards.json: xiao_nrf54lm20a_v2 missing")
    if v2["capacity"] != s0[1] or v2["swd"]["mcubootAt"] != s0[0] or v2["headerSize"] != 0x800 \
            or v2["swd"]["limit"] != base["storage_partition"][0] or v2["swd"]["variant"] != "full" \
            or not v2.get("usbBootloader") or sorted(v2["methods"]) != ["mcuboot", "swd"]:
        fail("tools/flasher/boards.json: xiao_nrf54lm20a_v2 disagrees with the V2 layout")
    lay = checker["LAYOUTS"]["xiao_nrf54lm20a_v2"]
    if lay != (bp[1], s0[0], s0[1]):
        fail(f"check_nrf54_image.py layout {lay} != {(bp[1], s0[0], s0[1])}")
    script = read("tools", "build_nrf54_firmware.sh")
    if f"load={s0[0]:#x} size={s0[1]:#x}" not in script:
        fail("build_nrf54_firmware.sh: V2 CONFIG_FLASH_LOAD_OFFSET / SIZE checks disagree with slot 0")
    need(hw, ["zephyr,console = &cdc_acm_uart0;", "/delete-property/ zephyr,uart-mcumgr;",
              "zephyr,boot-mode = &boot_mode0;", 'compatible = "zephyr,cdc-acm-uart";',
              'compatible = "zephyr,retention";', "/delete-node/ &vsys_3v3;"], "xiao_nrf54lm20a-v2-hw.overlay")
    for node in ("vregusb", "usbhs_wrapper", "gpregret1"):
        if not re.search(r"&" + node + r"\s*\{[^}]*status\s*=\s*\"okay\"", hw):
            fail(f"xiao_nrf54lm20a-v2-hw.overlay must enable {node}")
    need(strip(boot), ["mcuboot-button0 = &button0;", "zephyr,code-partition = &boot_partition;"], "mcuboot/xiao_nrf54lm20a-v2.overlay")
    if not re.search(r"&pmic_i2c\s*\{\s*status\s*=\s*\"disabled\"", strip(boot)):
        fail("MCUboot must leave the nPM1300 alone (pmic_i2c disabled)")
    mconf = read("ports", "zephyr", "example", "mcuboot", "xiao_nrf54lm20a-v2.conf")
    need(mconf, ["CONFIG_BOOT_SERIAL_CDC_ACM=y", "CONFIG_BOOT_SERIAL_BOOT_MODE=y", "CONFIG_RETENTION_BOOT_MODE=y",
                 "CONFIG_BOOT_SERIAL_ENTRANCE_GPIO=y", "CONFIG_BOOT_MGMT_ECHO=y", "CONFIG_BOOT_SERIAL_IMG_GRP_SLOT_INFO=y",
                 "CONFIG_BOOT_SERIAL_IMG_GRP_HASH=y", "CONFIG_BOOT_SERIAL_RAW_PROTOCOL=n", "CONFIG_LTO=y"],
         "mcuboot/xiao_nrf54lm20a-v2.conf")
    if "CONFIG_BOOT_SERIAL_UART=y" in mconf or "WAIT_FOR_DFU=y" in mconf:
        fail("V2 MCUboot: USB recovery only, no UART / DFU wait window (USB enumerates too slowly)")
    aconf = read("ports", "zephyr", "example", "xiao_nrf54lm20a-v2.conf")
    need(aconf, ["CONFIG_RETENTION_BOOT_MODE=y", "CONFIG_RETENTION=y"], "xiao_nrf54lm20a-v2.conf")
    port = read("ports", "zephyr", "mcs_port_zephyr.c")
    if not re.search(r"#if defined\(CONFIG_RETENTION_BOOT_MODE\).*?bootmode_set\(BOOT_MODE_TYPE_BOOTLOADER\)", port, re.S) \
            or "hal->bootloader = z_bootloader;" not in port:
        fail("mcs_port_zephyr.c: Hal.Bootloader() through the retained boot mode")
    sb = read("ports", "zephyr", "example", "sysbuild-xiao_nrf54lm20a-v2.conf")
    need(sb, ["SB_CONFIG_BOOTLOADER_MCUBOOT=y", "SB_CONFIG_MCUBOOT_MODE_SINGLE_APP=y", "SB_CONFIG_BOOT_SIGNATURE_TYPE_ED25519=y"],
         "sysbuild-xiao_nrf54lm20a-v2.conf")
    print(f"XIAO V2: MCUboot {bp[1] // 1024} KB, slot 0 {s0[1] // 1024} KB @ {s0[0]:#x}, recovery on USB")


def check_checker(c):
    with tempfile.TemporaryDirectory() as d:
        p = lambda n: os.path.join(d, n)
        raw = raw_image(70001)
        open(p("raw.bin"), "wb").write(raw)
        open(p("raw.hex"), "w").write(ihex([(0, raw)]))
        if c["check_raw"](p("raw.bin"), p("raw.hex")) != 0:
            fail("check_nrf54_image --raw refuses a good image")
        bad = raw_image(4096, sp=0x10000000)
        open(p("bad.bin"), "wb").write(bad)
        open(p("bad.hex"), "w").write(ihex([(0, bad)]))
        if c["check_raw"](p("bad.bin"), p("bad.hex")) == 0:
            fail("check_nrf54_image --raw accepts a stack outside RAM")
        open(p("files.hex"), "w").write(ihex([(0, raw), (0x100000, b"\x00" * 16)]))
        if c["check_raw"](p("raw.bin"), p("files.hex")) == 0:
            fail("check_nrf54_image --raw accepts writes into the file system")
        # V2: MCUboot at 0x0, the signed image in slot 0
        app = mcuboot_image(30000)
        open(p("app.bin"), "wb").write(app)
        open(p("merged.hex"), "w").write(ihex([(0, raw_image(20000)), (0x18000, app)]))
        if c["check"](p("app.bin"), p("merged.hex"), "1.2.3", layout="xiao_nrf54lm20a_v2") != 0:
            fail("check_nrf54_image refuses a good V2 release")
        if c["check"](p("app.bin"), p("merged.hex"), "1.2.3", layout="nrf54lm20dk") == 0:
            fail("check_nrf54_image accepts a V2 image for the DK's layout")
        if c["full"](p("merged.hex"), p("full.bin")) != 0:
            fail("check_nrf54_image --full fails on a good merged hex")
        full = open(p("full.bin"), "rb").read()
        if len(full) != 0x18000 + len(app) or full[0x18000:] != app or full[20000:0x18000] != b"\xff" * (0x18000 - 20000):
            fail("check_nrf54_image --full: MCUboot, 0xFF gap, slot 0")
    print("check_nrf54_image: raw, full and MCUboot layouts behave")


def check_workflow(flasher):
    wf = read(".github", "workflows", "release.yml")
    m = re.search(r"target: \[(nrf54[^\]]+)\]", wf)
    targets = set(m.group(1).split(", ")) if m else set()
    nrf = {k for k, v in flasher.items() if v["family"] == "NRF"}
    if targets != nrf:
        fail(f"release.yml builds {sorted(targets)}, the Web Flasher offers {sorted(nrf)}")
    if "--target \"$T\"" not in wf or "$T-full.bin" not in wf:
        fail("release.yml: the nrf54 job builds each target and checks the V2 -full.bin")
    pages = read(".github", "workflows", "pages.yml")
    if "swd" not in re.search(r"tools/flasher/\{([^}]*)\}\.js", pages).group(1).split(","):
        fail("pages.yml does not publish tools/flasher/swd.js")
    print("release.yml: " + ", ".join(sorted(targets)))


def main():
    flasher = {b["id"]: b for b in json.loads(read("tools", "flasher", "boards.json"))}
    checker = load_checker()
    check_v1(flasher)
    check_v2(flasher, checker)
    check_checker(checker)
    check_workflow(flasher)
    print("test_nrf54_release: " + ("FAILED" if failures else "OK"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
