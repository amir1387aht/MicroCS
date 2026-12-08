#!/usr/bin/env python3
"""Check where a Zephyr build links the application: /chosen/zephyr,code-partition.

    python3 tools/check_code_partition.py <build>/zephyr <offset> <size>

The image must be linked into the chosen code partition (CONFIG_USE_DT_CODE_PARTITION=y),
and that partition must start at <offset> and be <size> bytes long.

Zephyr 4.5 partitions with compatible "zephyr,mapped-partition" (the nRF54LM20 board files
of MicroCS) have no CONFIG_FLASH_LOAD_OFFSET / CONFIG_FLASH_LOAD_SIZE: the linker takes the
partition straight from the devicetree (CONFIG_FLASH_USES_MAPPED_PARTITION=y). Older
fixed-partitions layouts still set them. Both are accepted; the partition in zephyr.dts is
checked whenever it can be read. No dependencies.
"""
import os
import re
import sys

NUM = r"(0x[0-9a-fA-F]+|\d+)"


def kconfig(path):
    vals = {}
    with open(path) as f:
        for line in f:
            m = re.match(r"(CONFIG_\w+)=(.*)", line.strip())
            if m:
                vals[m.group(1)] = m.group(2).strip('"')
    return vals


def code_partition(dts):
    """(label, offset, size) of /chosen/zephyr,code-partition in a generated zephyr.dts."""
    m = re.search(r"zephyr,code-partition\s*=\s*&([\w-]+)\s*;", dts)
    if not m:
        return None
    label = m.group(1)
    node = re.search(r"(?:^|\s)" + re.escape(label) + r"\s*:[^{;]*\{(.*?)\};", dts, re.S)
    if not node:
        return None
    reg = re.search(r"\breg\s*=\s*<\s*" + NUM + r"\s+" + NUM + r"\s*>", node.group(1))
    if not reg:
        return None
    return label, int(reg.group(1), 0), int(reg.group(2), 0)


def main(argv):
    if len(argv) != 3:
        sys.exit(__doc__)
    zdir, want_off, want_size = argv[0], int(argv[1], 0), int(argv[2], 0)
    cfg = kconfig(os.path.join(zdir, ".config"))
    errors = []
    if cfg.get("CONFIG_USE_DT_CODE_PARTITION") != "y":
        errors.append("CONFIG_USE_DT_CODE_PARTITION is not y: the image is not linked into the code partition")

    if "CONFIG_FLASH_LOAD_OFFSET" in cfg or "CONFIG_FLASH_LOAD_SIZE" in cfg:
        off = int(cfg.get("CONFIG_FLASH_LOAD_OFFSET", "0"), 0)
        size = int(cfg.get("CONFIG_FLASH_LOAD_SIZE", "0"), 0)
        if (off, size) != (want_off, want_size):
            errors.append(f"CONFIG_FLASH_LOAD_OFFSET / SIZE = {off:#x} / {size:#x}, "
                          f"expected {want_off:#x} / {want_size:#x}")
    elif cfg.get("CONFIG_FLASH_USES_MAPPED_PARTITION") != "y":
        errors.append("neither CONFIG_FLASH_LOAD_OFFSET / SIZE nor CONFIG_FLASH_USES_MAPPED_PARTITION=y")

    dts_path = os.path.join(zdir, "zephyr.dts")
    part = None
    if os.path.exists(dts_path):
        with open(dts_path) as f:
            part = code_partition(f.read())
    if part:
        label, off, size = part
        if (off, size) != (want_off, want_size):
            errors.append(f"code partition {label} is {off:#x} + {size:#x}, expected {want_off:#x} + {want_size:#x}")
    elif cfg.get("CONFIG_FLASH_USES_MAPPED_PARTITION") == "y":
        # nothing else says where the image goes: the devicetree must
        errors.append(f"cannot read /chosen/zephyr,code-partition from {dts_path}")

    for e in errors:
        print("check_code_partition: " + e, file=sys.stderr)
    if errors:
        return 1
    where = f"{part[0]} " if part else ""
    print(f"check_code_partition: OK, linked into {where}{want_off:#x} + {want_size:#x}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
