import test from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { mcubootImage } from "./mcuboot-fixture.mjs";
import { parseMcubootImage, verifyMcubootImage, validateImage } from "../../tools/flasher/core.js";
import { crc16, cborEncode, cborDecode, smpPacket, serialFrames, SmpReader, McubootSerial, CHUNK } from "../../tools/flasher/nrf.js";
const boards = JSON.parse(await readFile(new URL("../../tools/flasher/boards.json", import.meta.url)));
const board = boards.find((b) => b.id === "nrf54lm20dk");
const xiao2 = boards.find((b) => b.id === "xiao_nrf54lm20a_v2");

// zcbor (MCUboot) writes indefinite-length maps and lists
function zcbor(value) {
  if (Array.isArray(value)) return Uint8Array.of(0x9f, ...value.flatMap((x) => [...zcbor(x)]), 0xff);
  if (value && typeof value === "object" && !(value instanceof Uint8Array))
    return Uint8Array.of(0xbf, ...Object.entries(value).flatMap(([k, x]) => [...cborEncode(k), ...zcbor(x)]), 0xff);
  return cborEncode(value);
}
function frames(op, group, id, seq, body) {
  const payload = zcbor(body),
    pkt = new Uint8Array(8 + payload.length);
  pkt.set([op, 0, payload.length >> 8, payload.length & 255, group >> 8, group & 255, seq, id]);
  pkt.set(payload, 8);
  const raw = new Uint8Array(pkt.length + 4),
    crc = crc16(pkt);
  raw.set([(pkt.length + 2) >> 8, (pkt.length + 2) & 255]);
  raw.set(pkt, 2);
  raw.set([crc >> 8, crc & 255], pkt.length + 2);
  const b64 = Buffer.from(raw).toString("base64"),
    out = [];
  for (let i = 0; i < b64.length; i += 124) out.push(...(i ? [4, 20] : [6, 9]), ...Buffer.from(b64.slice(i, i + 124)), 10);
  return Uint8Array.from(out);
}

// MCUboot serial recovery as boot_serial.c implements it (single slot, 16-byte RRAM writes).
class FakeMcuboot extends McubootSerial {
  constructor({ mode = "recovery", slotSize = 983040, corruptWrite = false, dropAnswers = [], uploadError = 0 } = {}) {
    super({});
    Object.assign(this, { mode, slotSize, corruptWrite, dropAnswers, uploadError });
    this.slot = new Uint8Array(slotSize).fill(0xff);
    this.size = 0;
    this.curr = 0;
    this.valid = null;
    this.lines = [];
    this.partial = [];
    this.dec = null;
    this.log = () => {};
    this.uploads = 0;
    this.resets = 0;
    this.console = "";
  }
  async open() {}
  async close() {}
  pressButton() {
    this.mode = "recovery";
  }
  async send(bytes) {
    for (const b of bytes) {
      if (this.partial.length < 128) this.partial.push(b);
      if (b === 10) {
        this.line(Uint8Array.from(this.partial));
        this.partial = [];
      }
    }
  }
  line(line) {
    if (this.mode === "microcs") {
      this.console += Buffer.from(line.filter((c) => c >= 32 || c === 10)).toString();
      if (this.console.includes("exec Hal.Reset();")) this.mode = "window";
      return;
    }
    if (this.mode === "off") return;
    if (line[0] === 6 && line[1] === 9) this.dec = [];
    else if (!(line[0] === 4 && line[1] === 20) || !this.dec) return;
    const text = Buffer.from(line.subarray(2, line.length - 1)).toString();
    assert.equal(text.length % 4, 0, "every line must decode on its own");
    assert.ok(line.length <= 128, "MCUboot line buffer is 128 bytes");
    this.dec.push(...Buffer.from(text, "base64"));
    const len = (this.dec[0] << 8) | this.dec[1];
    if (this.dec.length < 2 || this.dec.length - 2 !== len) return;
    assert.ok(this.dec.length <= 1025, "MCUboot receive buffer");
    const pkt = Uint8Array.from(this.dec.slice(2));
    this.dec = null;
    assert.equal(crc16(pkt), 0, "CRC");
    const op = pkt[0] & 7,
      group = (pkt[4] << 8) | pkt[5],
      seq = pkt[6],
      id = pkt[7],
      body = cborDecode(pkt.subarray(8, pkt.length - 2));
    if (this.mode === "window") this.mode = "recovery"; // a command inside BOOT_SERIAL_WAIT_FOR_DFU
    const answer = this.command(op, group, id, body);
    if (!answer) return;
    if (this.dropAnswers.includes(this.uploads) && group === 1 && id === 1) {
      this.dropAnswers = this.dropAnswers.filter((n) => n !== this.uploads);
      return;
    }
    this.reader.push(frames(op + 1, group, id, seq, answer));
  }
  command(op, group, id, body) {
    if (group === 0 && id === 0) return { r: body.d };
    if (group === 0 && id === 5) {
      this.resets++;
      return { rc: 0 };
    }
    if (group === 1 && id === 6) return { images: [{ image: 0, slots: [{ slot: 0, size: this.slotSize, upload_image_id: 1 }] }] };
    if (group === 1 && id === 0) return { images: this.valid ? [{ slot: 0, version: this.valid.version, hash: this.valid.hash, bootable: true }] : [] };
    if (group === 1 && id === 1) {
      this.uploads++;
      if (this.uploadError) return { rc: this.uploadError };
      if (body.off === 0) {
        if (body.len > this.slotSize) return { rc: 3 };
        this.size = body.len;
        this.curr = 0;
        this.valid = null;
      } else if (body.off !== this.curr) return { rc: 0, off: this.curr };
      let data = body.data;
      const rem = data.length % 16;
      const aligned = this.curr + data.length < this.size ? data.length - rem : data.length;
      this.slot.set(data.subarray(0, aligned), this.curr);
      this.curr += aligned;
      if (this.curr === this.size) {
        if (this.corruptWrite) this.slot[0x900] ^= 0x40;
        const image = this.slot.slice(0, this.size);
        try {
          const info = parseMcubootImage(image);
          const digest = createHash("sha256").update(image.subarray(0, info.hashed)).digest();
          if (digest.equals(Buffer.from(info.hash))) this.valid = info;
        } catch {}
      }
      return { rc: 0, off: this.curr };
    }
    return { rc: 8 };
  }
}

test("CRC-16/XMODEM matches MCUboot's crc16_itu_t", () => {
  assert.equal(crc16(new TextEncoder().encode("123456789")), 0x31c3);
});
test("CBOR round trip and zcbor indefinite maps", () => {
  const value = { d: "hello", off: 70000, data: Uint8Array.of(1, 2, 3), ok: true };
  assert.deepEqual(cborDecode(cborEncode(value)), value);
  assert.deepEqual(cborDecode(zcbor({ images: [{ slot: 0, version: "1.19.0" }] })), { images: [{ slot: 0, version: "1.19.0" }] });
  assert.throws(() => cborDecode(Uint8Array.of(0xbf, 0x61)), /truncated/);
});
test("serial frames: 06 09 / 04 14 lines of at most 127 bytes, each decodable alone", () => {
  const f = serialFrames(smpPacket(2, 1, 1, 9, { len: 600000, off: 0, data: new Uint8Array(CHUNK).fill(0xab) }));
  const lines = Buffer.from(f).toString("latin1").split("\n").slice(0, -1);
  assert.equal(lines.length, 6);
  assert.deepEqual([lines[0].charCodeAt(0), lines[0].charCodeAt(1)], [6, 9]);
  for (const l of lines.slice(1)) assert.deepEqual([l.charCodeAt(0), l.charCodeAt(1)], [4, 20]);
  for (const l of lines) {
    assert.ok(l.length + 1 <= 127);
    assert.equal((l.length - 2) % 4, 0);
  }
  const reader = new SmpReader();
  reader.push(Buffer.from("MicroCS console text\r\n"));
  reader.push(frames(3, 1, 1, 9, { rc: 0, off: 512 }));
  assert.deepEqual(reader.packets, [{ op: 3, group: 1, seq: 9, id: 1, body: { rc: 0, off: 512 } }]);
  assert.match(reader.text, /console text/);
  const bad = frames(3, 1, 1, 9, { rc: 0 });
  bad[10] ^= 1;
  const r2 = new SmpReader();
  r2.push(bad);
  assert.equal(r2.packets.length, 0, "corrupt frames are dropped");
});
test("MCUboot images: header, TLVs, SHA-256 and board checks", async () => {
  const image = mcubootImage();
  const info = parseMcubootImage(image);
  assert.equal(info.version, "1.19.0");
  assert.equal(info.headerSize, 0x800);
  await verifyMcubootImage(image);
  validateImage(image, board);
  await assert.rejects(verifyMcubootImage(mcubootImage(3000, { corruptHash: true })), /hash does not match/);
  assert.throws(() => parseMcubootImage(image.subarray(0, image.length - 1)), /TLV area/);
  assert.throws(() => parseMcubootImage(new Uint8Array(4096)), /magic/);
  assert.throws(() => validateImage(mcubootImage(board.capacity), board), /does not fit/);
});
test("update from serial recovery: upload, MCUboot hash verification, reset", async () => {
  const image = mcubootImage(70001);
  const dev = new FakeMcuboot();
  await dev.connect(board);
  let last = 0;
  await dev.flash(image, (v) => (last = v));
  assert.equal(last, 100);
  assert.deepEqual(dev.slot.subarray(0, image.length), image);
  assert.equal(dev.resets, 1);
});
test("a running MicroCS is restarted into the bootloader through Hal.Reset()", async () => {
  const dev = new FakeMcuboot({ mode: "microcs" });
  const prompts = [];
  await dev.connect(board, (p) => prompts.push(p));
  assert.match(dev.console, /exec Hal\.Reset\(\);/);
  assert.deepEqual(prompts, ["Restarting MicroCS into the bootloader…"]);
});
test("button entry is waited for, then a missing bootloader is reported", async () => {
  const dev = new FakeMcuboot({ mode: "off" });
  const waiting = dev.connect(board, (p) => /BUTTON 0/.test(p) && setTimeout(() => dev.pressButton(), 300), 5000);
  await waiting;
  const none = new FakeMcuboot({ mode: "off" });
  await assert.rejects(none.connect(board, () => {}, 300), /did not answer/);
});
test("another MCUboot (different slot 0) is refused before any write", async () => {
  const dev = new FakeMcuboot({ slotSize: 991232 });
  await assert.rejects(dev.connect(board), /Nothing was written/);
  assert.equal(dev.uploads, 0);
});
test("a corrupted write fails MCUboot's validation", async () => {
  const dev = new FakeMcuboot({ corruptWrite: true });
  await dev.connect(board);
  await assert.rejects(dev.flash(mcubootImage(5000), () => {}), /did not validate/);
  assert.equal(dev.resets, 0, "no reset into a bad image");
});
test("lost answers are retried from the offset MCUboot expects", async () => {
  const image = mcubootImage(20000);
  const dev = new FakeMcuboot({ dropAnswers: [3, 7] });
  dev.request = ((orig) => (op, g, id, body, timeout) => orig.call(dev, op, g, id, body, Math.min(timeout ?? 2000, 300)))(dev.request);
  await dev.connect(board);
  await dev.flash(image, () => {});
  assert.deepEqual(dev.slot.subarray(0, image.length), image);
});
test("MCUboot errors stop the upload", async () => {
  const dev = new FakeMcuboot({ uploadError: 3 });
  await dev.connect(board);
  await assert.rejects(dev.flash(mcubootImage(), () => {}), /invalid value/);
});

// XIAO nRF54LM20A V2: MCUboot's serial recovery is a USB CDC ACM device of its own. MicroCS leaves
// USB on Hal.Bootloader(); the bootloader enumerates as a new port that the page finds again
// through navigator.serial.getPorts() when the browser kept the permission.
class FakeUsbMcuboot extends FakeMcuboot {
  constructor({ permitted = true, ignoreBootloader = false, ...rest } = {}) {
    super({ mode: "microcs", slotSize: xiao2.capacity, ...rest });
    this.gen = 0;
    this.permitted = permitted;
    this.ignoreBootloader = ignoreBootloader;
    this.port = this.newPort();
    this.serial = { getPorts: async () => (this.permitted && this.gen > 0 ? [this.newPort()] : []) };
    this.opens = 0;
  }
  newPort() {
    const gen = this.gen;
    return { gen, getInfo: () => ({ usbVendorId: 0x2fe3, usbProductId: 0x0004 }) };
  }
  async open() {
    if (this.port.gen !== this.gen) throw new Error("NetworkError: the device has been lost");
    this.failure = null;
    this.opens++;
  }
  async send(bytes) {
    if (this.port.gen !== this.gen) throw new Error("NetworkError: the device has been lost");
    return super.send(bytes);
  }
  line(line) {
    if (this.mode === "microcs") {
      this.console += Buffer.from(line.filter((c) => c >= 32 || c === 10)).toString();
      if (!this.ignoreBootloader && this.console.includes("exec Hal.Bootloader();")) this.reenumerate();
      return;
    }
    super.line(line);
  }
  reenumerate() {
    this.mode = "recovery";
    this.gen++;
    this.failure = new Error("Serial device disconnected."); // the old port's reader ends
  }
}
test("USB bootloader (XIAO V2): Hal.Bootloader(), the new port is found again, upload", async () => {
  const dev = new FakeUsbMcuboot();
  const prompts = [];
  await dev.connect(xiao2, (p) => prompts.push(p));
  assert.match(dev.console, /exec Hal\.Bootloader\(\);/);
  assert.doesNotMatch(dev.console, /Hal\.Reset/);
  assert.deepEqual(prompts, ["Restarting MicroCS into its bootloader…"]);
  assert.equal(dev.port.gen, 1, "talking to the re-enumerated port");
  const image = mcubootImage(30000);
  await dev.flash(image, () => {});
  assert.deepEqual(dev.slot.subarray(0, image.length), image);
});
test("USB bootloader without permission for the new port asks to connect again", async () => {
  const dev = new FakeUsbMcuboot({ permitted: false });
  await assert.rejects(dev.connect(xiao2, () => {}, 2500), (e) => e.reconnect === true && /connect & install/i.test(e.message));
});
test("USB bootloader: a write-time disconnect (failure not yet recorded) still finds the new port", async () => {
  // writes throw as soon as the port vanishes, which can race the background read loop that
  // normally records `failure` first
  class RaceyUsbMcuboot extends FakeUsbMcuboot {
    reenumerate() {
      this.mode = "recovery";
      this.gen++;
      // no this.failure set here: simulates the write rejecting before the read loop notices
    }
    async send(bytes) {
      if (this.port.gen !== this.gen) throw new Error("NetworkError: the device has been lost");
      return super.send(bytes);
    }
  }
  const dev = new RaceyUsbMcuboot();
  await dev.connect(xiao2, () => {});
  assert.equal(dev.port.gen, 1, "found the re-enumerated port despite the race");
  const image = mcubootImage(15000);
  await dev.flash(image, () => {});
  assert.deepEqual(dev.slot.subarray(0, image.length), image);
});
test("USB bootloader: USER + RESET when MicroCS does not answer", async () => {
  const dev = new FakeUsbMcuboot({ ignoreBootloader: true });
  const prompts = [];
  await dev.connect(xiao2, (p) => {
    prompts.push(p);
    if (/USER/.test(p)) setTimeout(() => dev.reenumerate(), 300);
  }, 8000);
  assert.deepEqual(prompts, ["Restarting MicroCS into its bootloader…", "Hold USER, press RESET, then release USER."]);
  assert.equal(dev.port.gen, 1);
});
