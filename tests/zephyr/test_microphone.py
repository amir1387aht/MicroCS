#!/usr/bin/env python3
"""Consistency of the C# Microphone (PDM) feature without a compiler - the simulator test
tests/t37_microphone.cs runs it, this checks the pieces that are only built for boards:

* HAL API v7: mic_open / mic_read / mic_close / mic_count exist in mcs_hal.h, after the v6
  members (append-only layout), and Hal.Has("Microphone") is in the capability list;
* the C# table (Microphone.Open/Read/ReadBytes/Level/Close/Count) matches docs/HAL.md and the
  generated docs/STDLIB.md, and the class is only registered when all three calls exist;
* the Zephyr backend: compiled under CONFIG_AUDIO_DMIC, registers all three calls, asks for
  16-bit PCM (the only width the nRF PDM driver accepts), releases every slab block it reads;
* board wiring: the XIAO nRF54LM20A enables PDM20 + CONFIG_AUDIO_DMIC; the DK overlay picks the
  same pins as Zephyr's own DMIC test (P1.23 / P1.24).

    python3 tests/zephyr/test_microphone.py
"""
import os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
failures = []


def read(*p):
    return open(os.path.join(ROOT, *p), encoding="utf-8").read()


def check(cond, msg):
    if not cond:
        failures.append(msg)
        print("FAIL:", msg)


hal = read("include", "mcs_hal.h")
struct = hal[hal.find("typedef struct mcs_hal {"):hal.find("} mcs_hal_t;")]
check("#define MCS_HAL_API_VERSION 7" in hal, "MCS_HAL_API_VERSION must be 7")
code = re.sub(r"/\*.*?\*/", "", struct, flags=re.S)          # declarations only, not comments
names = ["(*mic_open)", "(*mic_read)", "(*mic_close)", "uint8_t mic_count;"]
pos = [code.find(n) for n in names]
check(all(p > 0 for p in pos), "mcs_hal_t lacks a mic_* member")
check(pos == sorted(pos) and min(pos) > code.find("encoder_name"), "mic_* members must be appended after the v6 members")
check(re.search(r'MCS_CAP\("Microphone", (MCS_ENABLE_MICROPHONE && )?CAP_HW\(h->mic_open && h->mic_read && h->mic_close\)',
                read("include", "mcs_capabilities.def")) is not None,
      "Hal.Has(\"Microphone\") missing or not tied to the three calls")

lib = read("modules", "hal", "mcs_hal_lib.c")
table = re.search(r"static const mcs_reg_t mic_fns\[\] = \{(.*?)MCS_REG_END", lib, re.S)
check(table is not None, "mic_fns table missing")
members = re.findall(r'MCS_(?:FN|GET)\("(\w+)"', table.group(1)) if table else []
check(members == ["Open", "Read", "ReadBytes", "Level", "Close", "Count"], f"Microphone members {members}")
check('if (h && h->mic_open && h->mic_read && h->mic_close) mcs_register_module(vm, "Microphone", mic_fns);' in lib,
      "Microphone must only be registered when the HAL has all three calls")
for n in ("mic_open", "mic_read", "mic_read_bytes", "mic_level"):
    body = lib[lib.find(f"NATIVE({n})"):]
    check(body.split("\n", 2)[1].strip().startswith("if (argc < 2)"), f"{n}: argument count not checked first")
docs = read("docs", "HAL.md")
for m in members:
    check(f"Microphone.{m}" in docs, f"docs/HAL.md does not show Microphone.{m}")
stdlib = read("docs", "STDLIB.md")
check(re.search(r"\| \*\*Microphone\*\* \| static \| `Count` \| `Open\(…\)` `Read\(…\)` `ReadBytes\(…\)` `Level\(…\)` `Close\(·\)`", stdlib) is not None,
      "docs/STDLIB.md is not regenerated (python3 tools/gen_stdlib_doc.py > docs/STDLIB.md)")

sim = read("modules", "hal", "mcs_hal_sim.c")
check("h->mic_open = m_open; h->mic_read = m_read; h->mic_close = m_close; h->mic_count = 1;" in sim,
      "the simulator must provide microphone 0 (tests/t37_microphone.cs)")
check(os.path.exists(os.path.join(ROOT, "tests", "t37_microphone.out")), "tests/t37_microphone.out missing")

z = read("ports", "zephyr", "mcs_port_zephyr.c")
blk = z[z.find("/* ------------------------------------------------------------------ microphone"):z.find("/* ------------------------------------------------------------------ watchdog")]
check("#if defined(CONFIG_AUDIO_DMIC)" in blk and "#include <zephyr/audio/dmic.h>" in blk, "Zephyr backend not guarded by CONFIG_AUDIO_DMIC")
check(".pcm_width = 16" in blk, "Zephyr backend must request 16-bit PCM (nrfx PDM supports only 16)")
check(blk.count("k_mem_slab_free(&g_mic_slab") >= 2, "Zephyr backend must return slab blocks (read and close)")
check("DMIC_TRIGGER_STOP" in blk and "DMIC_TRIGGER_START" in blk, "Zephyr backend must start and stop the stream")
for alias in ("mcs_mic0", "dmic0", "dmic20", "pdm20"):
    check(alias in blk, f"Zephyr backend does not look up {alias}")
reg = z[z.find("#ifdef MCS_Z_MIC\n    hal->mic_open"):]
check(reg.startswith("#ifdef MCS_Z_MIC") and "hal->mic_read = z_mic_read;" in reg[:200] and "hal->mic_close = z_mic_close;" in reg[:200],
      "mcs_zephyr_hal_init does not register the microphone")

ex = os.path.join("ports", "zephyr", "example")
xo = read(ex, "boards", "xiao_nrf54lm20a_nrf54lm20a_cpuapp.overlay")
xc = read(ex, "boards", "xiao_nrf54lm20a_nrf54lm20a_cpuapp.conf")
check("mcs-mic0 = &pdm20;" in xo and re.search(r'&pdm20\s*\{\s*status = "okay";', xo) is not None, "XIAO overlay must enable PDM20 as mcs-mic0")
check("CONFIG_AUDIO_DMIC=y" in xc and "CONFIG_AUDIO=y" in xc, "XIAO .conf must enable the DMIC API")
dk = read(ex, "nrf54lm20dk-pdm.overlay")
check("NRF_PSEL(PDM_CLK, 1, 23)" in dk and "NRF_PSEL(PDM_DIN, 1, 24)" in dk, "DK PDM pins must be P1.23 / P1.24")
check("CONFIG_AUDIO_DMIC=y" in read(ex, "overlay-microphone.conf"), "overlay-microphone.conf must enable the DMIC API")
tpl = read("tools", "studio", "templates", "11-i2s-audio", "templates.txt")
check("requires: Microphone" in tpl, "Studio templates must require the Microphone capability")

print("test_microphone: " + ("FAILED" if failures else "OK"))
sys.exit(1 if failures else 0)
