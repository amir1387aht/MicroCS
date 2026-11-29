// MCUboot serial recovery over Web Serial: installs the signed MicroCS image of the
// nRF54LM20 DK release firmware (tools/build_nrf54_firmware.sh) into MCUboot's slot 0.
// Protocol: MCUmgr SMP over the serial transport, as MCUboot's boot_serial.c speaks it -
//   frame  = BE16 length + SMP packet + BE16 CRC-16/XMODEM, base64, in lines of at most
//            124 characters, the first prefixed 06 09, the others 04 14, each ended by \n
//   packet = 8-byte header (op, flags, BE16 payload length, BE16 group, seq, id) + CBOR map
// Commands: echo (group 0 / id 0), reset (0 / 5), image list (1 / 0), upload (1 / 1),
// slot info (1 / 6). The image list only shows images MCUboot has validated (hash and
// signature), so the hash it reports after the upload verifies the installation.
// Boards whose bootloader speaks USB (board.usbBootloader: the XIAO nRF54LM20A V2) leave USB when
// they restart: MicroCS is asked for Hal.Bootloader(), and the bootloader's port is found again
// among the ports this page may use (navigator.serial.getPorts) - or the user connects once more.
import { hex, parseMcubootImage } from "./core.js";
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const SMP = {
  READ: 0,
  WRITE: 2,
  GROUP_OS: 0,
  GROUP_IMAGE: 1,
  OS_ECHO: 0,
  OS_RESET: 5,
  IMAGE_STATE: 0,
  IMAGE_UPLOAD: 1,
  IMAGE_SLOT_INFO: 6,
};
// MCUmgr error codes (MGMT_ERR_*) MCUboot can answer with
const MGMT_ERRORS = {
  1: "unknown error",
  2: "out of memory",
  3: "invalid value (image too large for the slot?)",
  5: "not found",
  8: "not supported",
  10: "busy",
};
export const LINE_DATA = 124; // base64 characters per line (127 with prefix and \n)
export const CHUNK = 512; // image bytes per upload request: 6 lines, well below MCUboot's 1024-byte limit

// ------------------------------------------------------------------ CRC-16/XMODEM (crc16_itu_t)
export function crc16(bytes, crc = 0) {
  for (const b of bytes) {
    crc ^= b << 8;
    for (let i = 0; i < 8; i++)
      crc = crc & 0x8000 ? ((crc << 1) ^ 0x1021) & 0xffff : (crc << 1) & 0xffff;
  }
  return crc;
}

// ------------------------------------------------------------------ base64
const toBase64 = (bytes) => {
  let s = "";
  for (let i = 0; i < bytes.length; i += 0x8000)
    s += String.fromCharCode(...bytes.subarray(i, i + 0x8000));
  return btoa(s);
};
const fromBase64 = (text) => Uint8Array.from(atob(text), (c) => c.charCodeAt(0));

// ------------------------------------------------------------------ CBOR (the subset SMP uses)
// Encodes maps (plain objects, key order kept), text, byte strings, unsigned integers and
// booleans; decodes everything MCUboot sends, definite or indefinite length (zcbor).
export function cborEncode(value) {
  const out = [];
  const head = (major, n) => {
    if (!Number.isSafeInteger(n) || n < 0) throw new Error(`CBOR: bad length ${n}`);
    if (n < 24) out.push((major << 5) | n);
    else if (n < 0x100) out.push((major << 5) | 24, n);
    else if (n < 0x10000) out.push((major << 5) | 25, n >> 8, n & 255);
    else if (n < 0x100000000)
      out.push((major << 5) | 26, (n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255);
    else throw new Error("CBOR: integer too large");
  };
  const put = (v) => {
    if (v instanceof Uint8Array) {
      head(2, v.length);
      for (const b of v) out.push(b);
    } else if (typeof v === "string") {
      const bytes = new TextEncoder().encode(v);
      head(3, bytes.length);
      for (const b of bytes) out.push(b);
    } else if (typeof v === "number") {
      if (!Number.isSafeInteger(v) || v < 0) throw new Error(`CBOR: unsupported number ${v}`);
      head(0, v);
    } else if (typeof v === "boolean") out.push(v ? 0xf5 : 0xf4);
    else if (Array.isArray(v)) {
      head(4, v.length);
      v.forEach(put);
    } else if (v && typeof v === "object") {
      const entries = Object.entries(v);
      head(5, entries.length);
      for (const [k, x] of entries) {
        put(k);
        put(x);
      }
    } else throw new Error(`CBOR: unsupported value ${v}`);
  };
  put(value);
  return Uint8Array.from(out);
}
export function cborDecode(bytes) {
  let p = 0;
  const need = (n) => {
    if (p + n > bytes.length) throw new Error("CBOR: truncated");
  };
  const uint = (info) => {
    if (info < 24) return info;
    const size = { 24: 1, 25: 2, 26: 4, 27: 8 }[info];
    if (!size) throw new Error(`CBOR: bad additional info ${info}`);
    need(size);
    let n = 0;
    for (let i = 0; i < size; i++) n = n * 256 + bytes[p++];
    if (!Number.isSafeInteger(n)) throw new Error("CBOR: integer too large");
    return n;
  };
  const item = () => {
    need(1);
    const b = bytes[p++],
      major = b >> 5,
      info = b & 31;
    if (major === 7) {
      if (info === 20) return false;
      if (info === 21) return true;
      if (info === 22 || info === 23) return null;
      throw new Error(`CBOR: unsupported simple value ${info}`);
    }
    const indefinite = info === 31 && major >= 2 && major <= 5;
    const n = indefinite ? -1 : uint(info);
    const isBreak = () => {
      need(1);
      if (bytes[p] === 0xff) {
        p++;
        return true;
      }
      return false;
    };
    switch (major) {
      case 0:
        return n;
      case 1:
        return -1 - n;
      case 2:
      case 3: {
        let chunk;
        if (indefinite) {
          const parts = [];
          while (!isBreak()) {
            const part = item();
            parts.push(typeof part === "string" ? new TextEncoder().encode(part) : part);
          }
          chunk = new Uint8Array(parts.reduce((a, x) => a + x.length, 0));
          let o = 0;
          for (const x of parts) {
            chunk.set(x, o);
            o += x.length;
          }
        } else {
          need(n);
          chunk = bytes.slice(p, p + n);
          p += n;
        }
        return major === 3 ? new TextDecoder().decode(chunk) : chunk;
      }
      case 4: {
        const a = [];
        if (indefinite) while (!isBreak()) a.push(item());
        else for (let i = 0; i < n; i++) a.push(item());
        return a;
      }
      case 5: {
        const m = {};
        const entry = () => {
          const k = item();
          m[String(k)] = item();
        };
        if (indefinite) while (!isBreak()) entry();
        else for (let i = 0; i < n; i++) entry();
        return m;
      }
      default:
        throw new Error(`CBOR: unsupported major type ${major}`);
    }
  };
  const value = item();
  if (p !== bytes.length) throw new Error("CBOR: trailing bytes");
  return value;
}

// ------------------------------------------------------------------ SMP serial framing
export function smpPacket(op, group, id, seq, body) {
  const payload = cborEncode(body);
  const pkt = new Uint8Array(8 + payload.length);
  pkt.set([op & 7, 0, payload.length >> 8, payload.length & 255, group >> 8, group & 255, seq & 255, id]);
  pkt.set(payload, 8);
  return pkt;
}
export function serialFrames(pkt) {
  const raw = new Uint8Array(pkt.length + 4),
    total = pkt.length + 2,
    crc = crc16(pkt);
  raw.set([total >> 8, total & 255]);
  raw.set(pkt, 2);
  raw.set([crc >> 8, crc & 255], pkt.length + 2);
  const text = toBase64(raw),
    out = [];
  for (let i = 0; i < text.length; i += LINE_DATA) {
    out.push(...(i ? [4, 20] : [6, 9]));
    for (const c of text.slice(i, i + LINE_DATA)) out.push(c.charCodeAt(0));
    out.push(10);
  }
  return Uint8Array.from(out);
}
// Collects SMP frames from the byte stream; anything else (MicroCS console text) is kept
// as text for the log and otherwise ignored.
export class SmpReader {
  constructor() {
    this.line = [];
    this.b64 = null;
    this.packets = [];
    this.text = "";
  }
  push(bytes) {
    for (const b of bytes) {
      if (b !== 10) {
        if (this.line.length < 512) this.line.push(b);
        continue;
      }
      const line = this.line;
      this.line = [];
      if (line.at(-1) === 13) line.pop();
      if (line[0] === 6 && line[1] === 9) this.b64 = "";
      else if (!(line[0] === 4 && line[1] === 20 && this.b64 !== null)) {
        this.text = (this.text + String.fromCharCode(...line.filter((c) => c >= 32 && c < 127)) + "\n").slice(-2000);
        continue;
      }
      this.b64 += String.fromCharCode(...line.slice(2));
      this.decode();
    }
  }
  decode() {
    let raw;
    try {
      if (this.b64.length % 4) return;
      raw = fromBase64(this.b64);
    } catch {
      this.b64 = null; // not base64: drop the frame
      return;
    }
    if (raw.length < 2) return;
    const total = (raw[0] << 8) | raw[1];
    if (raw.length - 2 < total) return; // more lines to come
    this.b64 = null;
    const pkt = raw.subarray(2, 2 + total);
    if (raw.length - 2 !== total || total < 10 || crc16(pkt) !== 0) return; // corrupt frame
    const len = (pkt[2] << 8) | pkt[3];
    if (8 + len !== pkt.length - 2) return;
    let body;
    try {
      body = cborDecode(pkt.subarray(8, 8 + len));
    } catch {
      return;
    }
    this.packets.push({ op: pkt[0] & 7, group: (pkt[4] << 8) | pkt[5], seq: pkt[6], id: pkt[7], body });
  }
}

// ------------------------------------------------------------------ the transport
export class McubootSerial {
  constructor(port, log = () => {}, serial = globalThis.navigator?.serial) {
    this.port = port;
    this.log = log;
    this.serial = serial;
    this.reader = new SmpReader();
    this.seq = Math.floor(Math.random() * 256);
    this.failure = null;
  }
  async open() {
    this.failure = null;
    this.reader = new SmpReader();
    await this.port.open({ baudRate: 115200, dataBits: 8, stopBits: 1, parity: "none", flowControl: "none" });
    this.input = this.port.readable.getReader();
    this.output = this.port.writable.getWriter();
    this.pump = (async () => {
      try {
        while (true) {
          const { value, done } = await this.input.read();
          if (done) break;
          this.reader.push(value);
        }
      } catch (e) {
        this.failure = e;
      } finally {
        this.failure ||= new Error("Serial device disconnected.");
      }
    })();
  }
  async send(bytes) {
    await this.output.write(bytes);
  }
  async request(op, group, id, body, timeout = 2000) {
    const seq = (this.seq = (this.seq + 1) & 255);
    this.reader.packets.length = 0;
    await this.send(serialFrames(smpPacket(op, group, id, seq, body)));
    const deadline = Date.now() + timeout;
    while (Date.now() < deadline) {
      if (this.failure) throw this.failure;
      const i = this.reader.packets.findIndex((r) => r.seq === seq && r.group === group && r.id === id && r.op === op + 1);
      if (i >= 0) return this.reader.packets.splice(i, 1)[0].body;
      await sleep(5);
    }
    const e = new Error("MCUboot did not answer.");
    e.timeout = true;
    throw e;
  }
  async echo(timeout = 400) {
    const word = `microcs-${this.seq}`;
    const r = await this.request(SMP.WRITE, SMP.GROUP_OS, SMP.OS_ECHO, { d: word }, timeout);
    if (r.r !== word) throw new Error("Unexpected echo answer: not the MicroCS bootloader.");
  }
  async probe(timeout) {
    try {
      await this.echo(timeout);
      return true;
    } catch (e) {
      if (e.timeout) return false;
      throw e;
    }
  }
  // probe() that reports a vanished USB port (the board restarting) as "no answer"
  async probeSafe(timeout) {
    try {
      return await this.probe(timeout);
    } catch (e) {
      // A write can throw as soon as the port vanishes, before the background read loop's
      // pending read rejects and records it - treat any error here the same way.
      this.failure ||= e;
      if (this.failure) return false;
      throw e;
    }
  }
  async findPort(info, ms) {
    if (!this.serial?.getPorts) {
      await sleep(ms);
      return null;
    }
    for (const end = Date.now() + ms; Date.now() < end; await sleep(100)) {
      const same = (p) => {
        const i = p.getInfo?.() || {};
        return !info.usbVendorId || (i.usbVendorId === info.usbVendorId && i.usbProductId === info.usbProductId);
      };
      const port = (await this.serial.getPorts()).find(same);
      if (port) return port;
    }
    return null;
  }
  // USB bootloader: Hal.Bootloader() (or USER + RESET), then reopen the port that appears
  async usbRestart(prompt, waitMs) {
    const info = this.port.getInfo?.() || {},
      ascii = (t) => Uint8Array.from(t, (c) => c.charCodeAt(0));
    prompt("Restarting MicroCS into its bootloader…");
    try {
      await this.send(Uint8Array.of(3));
      await sleep(250);
      await this.send(Uint8Array.of(1));
      await sleep(150);
      await this.send(ascii("exec Hal.Bootloader();\n"));
    } catch {}
    for (const end = Date.now() + 3000; Date.now() < end && !this.failure; ) await sleep(50);
    let restarted = !!this.failure;
    if (!restarted) {
      prompt("Hold USER, press RESET, then release USER.");
      this.log("MicroCS did not restart into its bootloader; waiting for the USER + RESET entry.");
    }
    for (const end = Date.now() + waitMs; Date.now() < end; ) {
      if (!this.failure) {
        if (await this.probeSafe(250)) return true;
        continue;
      }
      restarted = true;
      await this.close();
      const next = await this.findPort(info, 1500);
      if (!next) continue;
      this.port = next;
      try {
        await this.open();
      } catch (e) {
        this.failure = e; // still enumerating, or the old port
        await sleep(200);
        continue;
      }
      if (await this.probeSafe(600)) {
        this.log("Bootloader port found again.");
        return true;
      }
    }
    if (!restarted) return false;
    const e = new Error(
      "The board restarted into its bootloader, which is a new USB device for the browser: click “Connect & install” again and choose “MicroCS bootloader”.",
    );
    e.reconnect = true;
    throw e;
  }
  // Running MicroCS: stop any script (Ctrl-C), enter the machine protocol (Ctrl-A) and
  // restart through Hal.Reset(); MCUboot then listens for 500 ms (BOOT_SERIAL_WAIT_FOR_DFU)
  // and stays in recovery once a command arrives in that window.
  async restartIntoBootloader() {
    const ascii = (s) => Uint8Array.from(s, (c) => c.charCodeAt(0));
    await this.send(Uint8Array.of(3));
    await sleep(250);
    await this.send(Uint8Array.of(1));
    await sleep(150);
    await this.send(ascii("exec Hal.Reset();\n"));
    for (const deadline = Date.now() + 3000; Date.now() < deadline; )
      if (await this.probe(60)) return true;
    return false;
  }
  async connect(board, prompt = () => {}, buttonWaitMs = 90000) {
    this.board = null;
    await this.open();
    let found = await this.probe(500);
    if (!found && board.usbBootloader) found = await this.usbRestart(prompt, buttonWaitMs);
    else if (!found) {
      prompt("Restarting MicroCS into the bootloader…");
      found = await this.restartIntoBootloader();
    }
    if (!found && !board.usbBootloader) {
      prompt("Hold BUTTON 0 (SW0), press RESET, then release BUTTON 0.");
      this.log("No bootloader answer after restarting MicroCS; waiting for the BUTTON 0 + RESET entry.");
      for (const deadline = Date.now() + buttonWaitMs; !found && Date.now() < deadline; )
        found = await this.probe(250);
    }
    if (!found) {
      const seen = this.reader.text.trim().split("\n").slice(-3).join(" | ");
      throw new Error(
        (board.usbBootloader
          ? "MCUboot serial recovery did not answer. Install MicroCS once over SWD (“USB · SWD debugger”), close Studio and other serial apps, and choose the board's USB port."
          : "MCUboot serial recovery did not answer. First install the release .hex once (nRF Connect Programmer or nrfutil), close Studio and other serial apps, and choose the DK's J-Link serial port.") +
          (seen ? ` Last serial output: ${seen}` : ""),
      );
    }
    const info = await this.request(SMP.READ, SMP.GROUP_IMAGE, SMP.IMAGE_SLOT_INFO, {});
    const slot = info?.images?.[0]?.slots?.find((s) => s.slot === 0);
    if (!slot || slot.size !== board.capacity)
      throw new Error(
        `This MCUboot is not the MicroCS ${board.label} bootloader (slot 0 is ${slot?.size ?? "unknown"} bytes, expected ${board.capacity}). Nothing was written.`,
      );
    const images = await this.list();
    const current = images.find((i) => i.slot === 0);
    this.log(
      current
        ? `MCUboot found; slot 0 holds a valid image, version ${current.version}.`
        : "MCUboot found; slot 0 holds no valid image.",
    );
    this.board = board;
  }
  async list() {
    const r = await this.request(SMP.READ, SMP.GROUP_IMAGE, SMP.IMAGE_STATE, {}, 15000);
    if (!Array.isArray(r?.images)) throw new Error(`Image list failed${r?.rc ? `: ${MGMT_ERRORS[r.rc] || r.rc}` : ""}.`);
    return r.images;
  }
  async flash(bytes, progress, chunk = CHUNK) {
    const image = parseMcubootImage(bytes);
    if (!this.board || bytes.length > this.board.capacity)
      throw new Error("Firmware does not fit MCUboot's slot 0. Nothing was written.");
    this.log(`Uploading MicroCS ${image.version} (${bytes.length} bytes). Do not unplug the board.`);
    let off = 0,
      failures = 0,
      stalls = 0;
    while (off < bytes.length) {
      // the first request carries the total length and restarts MCUboot's upload state
      const body =
        off === 0
          ? { len: bytes.length, off, data: bytes.subarray(0, chunk) }
          : { off, data: bytes.subarray(off, off + chunk) };
      let r;
      try {
        r = await this.request(SMP.WRITE, SMP.GROUP_IMAGE, SMP.IMAGE_UPLOAD, body, 10000);
      } catch (e) {
        if (!e.timeout || ++failures > 5) throw e;
        this.log(`No answer at ${hex(off)}; sending it again.`);
        continue;
      }
      if (r.rc) throw new Error(`MCUboot refused the upload at ${hex(off)}: ${MGMT_ERRORS[r.rc] || `error ${r.rc}`}.`);
      if (!Number.isSafeInteger(r.off) || r.off > bytes.length)
        throw new Error(`MCUboot reported an unexpected offset ${r.off}.`);
      // MCUboot answers with the offset it expects next (also after a lost answer)
      if (r.off <= off && ++stalls > 3) throw new Error(`The upload does not advance at ${hex(off)}.`);
      if (r.off > off) stalls = 0;
      off = r.off;
      failures = 0;
      progress((85 * off) / bytes.length, "Writing");
    }
    progress(88, "Verifying");
    const images = await this.list();
    const slot0 = images.find((i) => i.slot === 0);
    const same = slot0?.hash instanceof Uint8Array && slot0.hash.length === image.hash.length && slot0.hash.every((b, i) => b === image.hash[i]);
    if (!same)
      throw new Error(
        "MCUboot did not validate the new image (hash or signature check failed). The board stays in the bootloader: retry the installation.",
      );
    this.log(`Verified by MCUboot: slot 0 = MicroCS ${slot0.version}, SHA-256 matches.`);
    progress(95, "Restarting");
    try {
      await this.request(SMP.WRITE, SMP.GROUP_OS, SMP.OS_RESET, {}, 2000);
    } catch (e) {
      this.log(`Reset command: ${e.message} Press RESET on the board.`);
    }
    progress(100, "Verified");
  }
  async close() {
    if (this.input) {
      await this.input.cancel().catch(() => {});
      await this.pump;
      try {
        this.input.releaseLock();
      } catch {}
    }
    try {
      this.output?.releaseLock();
    } catch {}
    this.input = this.output = null;
    await this.port.close().catch(() => {});
  }
}
