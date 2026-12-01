import test from "node:test";
import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { FakeNrf54lProbe } from "./swd-fixture.mjs";
import { mcubootImage } from "./mcuboot-fixture.mjs";
import { CmsisDap, Nrf54lSwd, SWD_SELECT, SWD_DORMANT_WAKE, bits, ones, request } from "../../tools/flasher/swd.js";
import { validateImage, validateRawNrf, assetFor, SWD_USB_FILTERS } from "../../tools/flasher/core.js";
const boards = JSON.parse(await readFile(new URL("../../tools/flasher/boards.json", import.meta.url)));
const v1 = boards.find((b) => b.id === "xiao_nrf54lm20a");
const v2 = boards.find((b) => b.id === "xiao_nrf54lm20a_v2");

// an image that starts at 0x0: stack top in RAM, reset handler inside, then a byte pattern
function rawImage(n = 70001, seed = 1) {
  const b = new Uint8Array(n).map((_, i) => (i * 13 + seed) & 255),
    v = new DataView(b.buffer);
  v.setUint32(0, 0x20040000, true);
  v.setUint32(4, 0x00000201, true);
  return b;
}
async function session(opts = {}, board = v1) {
  const dev = new FakeNrf54lProbe(opts),
    log = [];
  const dap = new CmsisDap(dev, (m) => log.push(m));
  await dev.selectConfiguration();
  dev.configuration = null; // CmsisDap selects it
  await dap.open();
  return { dev, dap, nrf: new Nrf54lSwd(dap, (m) => log.push(m)), log, board };
}

test("SWD bit sequences: line reset, JTAG-to-SWD and OpenOCD's dormant wake-up bytes", () => {
  assert.deepEqual(ones(56), { count: 56, bytes: [255, 255, 255, 255, 255, 255, 255] });
  assert.deepEqual(SWD_SELECT[1], { count: 16, bytes: [0x9e, 0xe7] });
  assert.deepEqual(bits(31, 0x33bbbbba).bytes, [0xba, 0xbb, 0xbb, 0x33]);
  const alert = SWD_DORMANT_WAKE.find((s) => s.count === 128).bytes;
  // openocd src/jtag/swd.h swd_seq_dormant_to_swd, after its leading 0xff
  assert.deepEqual(alert, [0x92, 0xf3, 0x09, 0x62, 0x95, 0x2d, 0x85, 0x86, 0xe9, 0xaf, 0xdd, 0xe3, 0xa2, 0x0e, 0xbc, 0x19]);
  assert.equal(request(true, true, 0x0c), 0x0f);
  assert.equal(request(false, false, 0x08), 0x08);
});
test("the CMSIS-DAP v2 interface is found by its name; other USB devices are refused", async () => {
  const dev = new FakeNrf54lProbe();
  await dev.selectConfiguration();
  assert.deepEqual(CmsisDap.findInterface(dev.configuration), { number: 2, alternate: 0, in: 5, out: 4 });
  const other = new FakeNrf54lProbe({ named: false, productName: "USB keyboard" });
  await assert.rejects(new CmsisDap(other).open(), /not a CMSIS-DAP v2 debugger/);
  assert.ok(SWD_USB_FILTERS.some((f) => f.vendorId === 0x2886), "Seeed's XIAO debugger is offered");
});
test("XIAO V1: identify, halt, write RRAM through RRAMC, read back, reset - files are kept", async () => {
  for (const packetSize of [64, 512]) {
    const { dev, dap, nrf } = await session({ packetSize });
    assert.equal(dap.packetSize, packetSize);
    dev.rram.fill(0x5a, 0x100000, 0x110000); // the user's files
    dev.rram.fill(0x11, 0, 0x30000); // the old firmware
    const info = await nrf.connect(v1);
    assert.equal(info.name, "nRF54LM20A");
    assert.equal(dev.halted, true);
    const image = rawImage(70001);
    validateImage(image, v1, "swd");
    let last = 0;
    await nrf.flash(image, (v) => (last = v));
    assert.deepEqual(dev.rram.subarray(0, image.length), image);
    // padded to the 16-byte RRAM line with 0xFF, the rest of the old firmware untouched
    assert.ok(dev.rram.subarray(image.length, Math.ceil(image.length / 16) * 16).every((b) => b === 0xff));
    assert.equal(dev.rram[Math.ceil(image.length / 16) * 16], 0x11);
    assert.ok(dev.rram.subarray(0x100000, 0x110000).every((b) => b === 0x5a), "file system kept");
    assert.equal(dev.config, 0, "RRAM writes disabled again");
    assert.equal(dev.haltedDuringWrite, true, "the CPU was halted for every write");
    assert.equal(last, 96);
    await nrf.reset();
    assert.equal(dev.resets, 1);
    assert.equal(dev.halted, false);
    await dap.close();
    assert.equal(dev.claimed, false);
  }
});
test("RRAM writes rely on the WAIT-ack retry margin, not per-chunk readiness polling", async () => {
  const { dev, nrf } = await session();
  await nrf.connect(v1);
  let readyReads = 0;
  const origRead32 = dev.read32.bind(dev);
  dev.read32 = (a) => {
    if (a === 0x5004e400) readyReads++;
    return origRead32(a);
  };
  const image = rawImage(9000); // spans more than one 4096-byte write chunk (3 chunks)
  await nrf.flash(image, () => {});
  // exactly 2: once before enabling writes, once after the final commit - never per chunk
  assert.equal(readyReads, 2, "no readiness poll between write chunks");
});
test("a protected chip is never erased without consent; with consent ERASEALL unlocks it", async () => {
  const a = await session({ locked: true });
  a.dev.rram.fill(0x5a, 0x100000, 0x101000);
  let asked = 0;
  await assert.rejects(a.nrf.connect(v1, async () => (asked++, false)), /Nothing was erased/);
  assert.equal(asked, 1);
  assert.equal(a.dev.rram[0x100000], 0x5a);
  assert.equal(a.dev.writes, 0);

  const b = await session({ locked: true });
  b.dev.rram.fill(0x5a, 0x100000, 0x101000);
  await b.nrf.connect(v1, async () => true);
  assert.equal(b.dev.erased, true);
  assert.equal(b.dev.rram[0x100000], 0xff, "a full erase deletes the files too");
  const image = rawImage(5000);
  await b.nrf.flash(image, () => {});
  assert.deepEqual(b.dev.rram.subarray(0, image.length), image);
});
test("wrong chip, oversized image and a bad write are refused / detected", async () => {
  const wrong = await session({ part: 0x054bc20b });
  await assert.rejects(wrong.nrf.connect(v1), /Wrong MCU: this board has an nRF54LM20B/);
  assert.equal(wrong.dev.writes, 0);

  const big = await session();
  await big.nrf.connect(v1);
  await assert.rejects(big.nrf.flash(new Uint8Array(v1.swd.limit + 16)), /does not fit/);
  assert.equal(big.dev.writes, 0);

  const bad = await session({ corruptAt: 0x1234 });
  await bad.nrf.connect(v1);
  await assert.rejects(bad.nrf.flash(rawImage(9000), () => {}), /Verification failed at 0x00001234/);
});
test("a debug port that starts dormant is woken with the ADIv5.2 sequence", async () => {
  const { dev, nrf } = await session({ start: "dormant" });
  await nrf.connect(v1);
  assert.equal(dev.swd, true);
  assert.ok(dev.seqLog.some(([c]) => c === 128));
});
test("raw image checks: vector table, firmware area, V2's MCUboot + MicroCS image", () => {
  validateRawNrf(rawImage(1024), v1);
  const noVector = rawImage(1024);
  noVector.fill(0xff, 0, 8);
  assert.throws(() => validateRawNrf(noVector, v1), /vector table/);
  assert.throws(() => validateRawNrf(rawImage(v1.swd.limit + 4), v1), /does not fit/);
  // V2 "-full.bin": MCUboot at 0x0, the signed MicroCS image at 0x18000
  const app = mcubootImage(20000);
  const full = new Uint8Array(v2.swd.mcubootAt + app.length).fill(0xff);
  full.set(rawImage(4096));
  full.set(app, v2.swd.mcubootAt);
  validateImage(full, v2, "swd");
  validateImage(app, v2, "mcuboot");
  const noApp = full.slice(0, v2.swd.mcubootAt + 16);
  assert.throws(() => validateImage(noApp, v2, "swd"), /MCUboot|Truncated/);
});
test("the SWD install of V2 takes the -full asset, the USB update the signed one", () => {
  const release = {
    assets: [
      { board: "xiao_nrf54lm20a_v2", name: "microcs-1.0.0-xiao_nrf54lm20a_v2.bin" },
      { board: "xiao_nrf54lm20a_v2", variant: "full", name: "microcs-1.0.0-xiao_nrf54lm20a_v2-full.bin" },
      { board: "xiao_nrf54lm20a", name: "microcs-1.0.0-xiao_nrf54lm20a.bin" },
    ],
  };
  assert.equal(assetFor(release, v2, "swd").name, "microcs-1.0.0-xiao_nrf54lm20a_v2-full.bin");
  assert.equal(assetFor(release, v2, "mcuboot").name, "microcs-1.0.0-xiao_nrf54lm20a_v2.bin");
  assert.equal(assetFor(release, v1, "swd").name, "microcs-1.0.0-xiao_nrf54lm20a.bin");
});
