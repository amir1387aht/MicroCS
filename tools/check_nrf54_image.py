#!/usr/bin/env python3
"""Check the nRF54LM20A release firmware before it is published (tools/build_nrf54_firmware.sh).

    python3 tools/check_nrf54_image.py [--layout nrf54lm20dk|xiao_nrf54lm20a_v2] \\
            <zephyr.signed.bin> <merged.hex> <major.minor.revision>
    python3 tools/check_nrf54_image.py --raw <zephyr.bin> <zephyr.hex>
    python3 tools/check_nrf54_image.py --full <merged.hex> <out.bin>

MCUboot release (nRF54LM20 DK, XIAO nRF54LM20A V2):
* the signed image: MCUboot header (magic, 0x800 header, version), TLV area, the SHA-256 TLV
  equal to the hash of header + image + protected TLVs (what MCUboot and the Web Flasher
  compare), an ED25519 signature TLV, and room in slot 0;
* the merged hex: MCUboot only in the boot partition, MicroCS only in slot 0 and nothing in the
  file system / settings partitions from 0x100000 (a first install keeps the user's files), and
  the image inside it is byte-for-byte the signed .bin.
--raw (XIAO nRF54LM20A V1, no bootloader): an Arm vector table at 0x0 (stack in the 511 KB of
  RAM, reset handler inside the image), at most 1 MB (mcs_code_partition), and the hex holds
  exactly the .bin from 0x0 - nothing in the file system, settings or UICR.
--full: writes the merged hex as one binary from 0x0 (gaps 0xFF) for SWD programmers that take a
  .bin (the Web Flasher), after the same "below 0x100000, from 0x0" checks.
No dependencies (its own Intel HEX reader). The flasher's JavaScript checks (tools/flasher/core.js)
follow the same rules; tests/flasher/*.test.mjs and tests/zephyr/test_nrf54_release.py cover them.
"""
import hashlib
import struct
import sys

IMAGE_MAGIC = 0x96F3B83D
TLV_INFO, TLV_PROT_INFO = 0x6907, 0x6908
TLV_SHA256, TLV_ED25519 = 0x10, 0x24
CODE_END = 0x100000                    # the file system starts here on every nRF54LM20A layout
RAM_START, RAM_END = 0x20000000, 0x20000000 + 511 * 1024
# layout: (end of MCUboot's code, slot 0 address, slot 0 size)
LAYOUTS = {
    "nrf54lm20dk": (0xF800, 0x10000, 960 * 1024),
    "xiao_nrf54lm20a_v2": (0x18000, 0x18000, 928 * 1024),
}


def read_hex(text):
    """{address: byte} of an Intel HEX file (record types 00, 01, 02, 04, 03/05 ignored)."""
    mem = {}
    base = 0
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise ValueError(f"hex line {n}: no ':'")
        rec = bytes.fromhex(line[1:])
        if len(rec) < 5 or len(rec) != rec[0] + 5 or sum(rec) & 0xFF:
            raise ValueError(f"hex line {n}: bad length or checksum")
        count, addr, kind, data = rec[0], (rec[1] << 8) | rec[2], rec[3], rec[4:4 + rec[0]]
        if kind == 0:
            for i, b in enumerate(data):
                a = base + addr + i
                if a in mem and mem[a] != b:
                    raise ValueError(f"hex writes {a:#x} twice")
                mem[a] = b
        elif kind == 1:
            break
        elif kind == 2:
            base = int.from_bytes(data, "big") << 4
        elif kind == 4:
            base = int.from_bytes(data, "big") << 16
        elif kind not in (3, 5):
            raise ValueError(f"hex line {n}: record type {kind}")
    return mem


def segments(mem):
    """Contiguous [start, stop) ranges of a read_hex() map."""
    out = []
    for a in sorted(mem):
        if out and out[-1][1] == a:
            out[-1][1] = a + 1
        else:
            out.append([a, a + 1])
    return [tuple(s) for s in out]


def span(mem, start, size, fill=0xFF):
    return bytes(mem.get(a, fill) for a in range(start, start + size))


def parse(image):
    """Fields of an MCUboot image: header, version, TLVs ({type: value}) and the hashed span."""
    if len(image) < 32:
        raise ValueError("image shorter than an MCUboot header")
    magic, load, hdr, prot, size, flags, major, minor, rev, build = struct.unpack_from("<IIHHII BBHI", image, 0)
    if magic != IMAGE_MAGIC:
        raise ValueError(f"bad MCUboot magic {magic:#x}")
    off = hdr + size
    tlvs = {}
    if prot:
        m, length = struct.unpack_from("<HH", image, off)
        if m != TLV_PROT_INFO or length != prot:
            raise ValueError("bad protected TLV area")
        off += length            # protected TLVs are part of the hash
    hashed = off
    m, length = struct.unpack_from("<HH", image, off)
    if m != TLV_INFO:
        raise ValueError("no TLV area after the image")
    end = off + length
    if end != len(image):
        raise ValueError(f"TLV area ends at {end}, file has {len(image)} bytes")
    p = off + 4
    while p < end:
        t, ln = struct.unpack_from("<HH", image, p)
        tlvs[t] = image[p + 4:p + 4 + ln]
        p += 4 + ln
    if p != end:
        raise ValueError("TLV entries overrun the TLV area")
    return dict(hdr=hdr, size=size, flags=flags, version=f"{major}.{minor}.{rev}", build=build,
                tlvs=tlvs, hashed=hashed, load=load)


def vector_errors(image, base=0):
    """An Arm Cortex-M vector table at the start of `image` (loaded at `base`)."""
    if len(image) < 8:
        return ["image shorter than a vector table"]
    sp, reset = struct.unpack_from("<II", image, 0)
    errors = []
    if not (RAM_START < sp <= RAM_END) or sp % 8:
        errors.append(f"initial stack pointer {sp:#x} is not in the nRF54LM20A's RAM")
    if not reset & 1 or not base <= (reset & ~1) < base + len(image):
        errors.append(f"reset handler {reset:#x} is not a Thumb address inside the image")
    return errors


def report(errors, ok):
    for e in errors:
        print("check_nrf54_image:", e)
    if errors:
        return 1
    print("check_nrf54_image: OK -", ok)
    return 0


def check(bin_path, hex_path, version, layout="nrf54lm20dk"):
    boot_end, slot0, slot0_size = LAYOUTS[layout]
    image = open(bin_path, "rb").read()
    info = parse(image)
    errors = []
    if info["hdr"] != 0x800:
        errors.append(f"header size {info['hdr']:#x}, CONFIG_ROM_START_OFFSET is 0x800")
    if info["version"] != version:
        errors.append(f"image version {info['version']}, expected {version}")
    digest = hashlib.sha256(image[:info["hashed"]]).digest()
    if info["tlvs"].get(TLV_SHA256) != digest:
        errors.append("SHA-256 TLV does not match the image")
    if len(info["tlvs"].get(TLV_ED25519, b"")) != 64:
        errors.append("no ED25519 signature TLV")
    if len(image) > slot0_size:
        errors.append(f"image is {len(image)} bytes, slot 0 holds {slot0_size}")
    mem = read_hex(open(hex_path).read())
    for start, stop in segments(mem):
        if not (stop <= boot_end or (start >= slot0 and stop <= slot0 + slot0_size)):
            errors.append(f"merged hex writes {start:#x}..{stop:#x} outside MCUboot / slot 0")
    if not mem or min(mem) != 0:
        errors.append("merged hex has no MCUboot at 0x0")
    else:
        errors += ["MCUboot: " + e for e in vector_errors(span(mem, 0, boot_end))]
    if span(mem, slot0, len(image)) != image:
        errors.append("slot 0 of the merged hex differs from the signed image")
    return report(errors, f"MicroCS {info['version']} for {layout}, {len(image)} bytes "
                          f"({100 * len(image) // slot0_size}% of slot 0), SHA-256 {digest.hex()}")


def check_raw(bin_path, hex_path):
    image = open(bin_path, "rb").read()
    errors = vector_errors(image)
    if len(image) > CODE_END:
        errors.append(f"image is {len(image)} bytes, mcs_code_partition holds {CODE_END}")
    mem = read_hex(open(hex_path).read())
    for start, stop in segments(mem):
        if stop > CODE_END:
            errors.append(f"hex writes {start:#x}..{stop:#x} beyond the firmware partition")
    if not mem or min(mem) != 0 or span(mem, 0, len(image)) != image or max(mem) >= len(image):
        errors.append("the hex does not hold exactly the .bin from 0x0")
    return report(errors, f"raw MicroCS image, {len(image)} bytes ({100 * len(image) // CODE_END}% of "
                          f"the 1 MB firmware partition), SHA-256 {hashlib.sha256(image).hexdigest()}")


def full(hex_path, out_path):
    mem = read_hex(open(hex_path).read())
    errors = []
    if not mem or min(mem) != 0:
        errors.append("merged hex does not start at 0x0")
    elif max(mem) >= CODE_END:
        errors.append(f"merged hex reaches {max(mem):#x}, past the firmware area")
    else:
        image = span(mem, 0, max(mem) + 1)
        errors += vector_errors(image)
    if errors:
        return report(errors, "")
    open(out_path, "wb").write(image)
    return report([], f"{out_path}: {len(image)} bytes from 0x0")


def main(argv):
    if len(argv) == 3 and argv[0] == "--raw":
        return check_raw(argv[1], argv[2])
    if len(argv) == 3 and argv[0] == "--full":
        return full(argv[1], argv[2])
    layout = "nrf54lm20dk"
    if len(argv) == 5 and argv[0] == "--layout" and argv[1] in LAYOUTS:
        layout, argv = argv[1], argv[2:]
    if len(argv) != 3:
        sys.exit(__doc__)
    return check(*argv, layout=layout)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
