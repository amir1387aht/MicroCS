// A CMSIS-DAP v2 probe on a WebUSB device, wired to a simulated nRF54LM20A - for
// tests/flasher/swd.test.mjs and tools/flasher/browser-test.mjs (no Node imports, so the browser
// test can load it into the page). It answers DAP commands as CMSIS-DAP firmware does and models
// what the programming sequence depends on:
//   - SWD selection: JTAG-to-SWD, or the ADIv5.2 dormant wake-up (start: "dormant")
//   - DP: DPIDR, CTRL/STAT power-up handshake, SELECT, ABORT; FAULT on locked AHB-AP access
//   - AHB-AP: CSW (DeviceEn only when unlocked), TAR auto-increment that wraps inside 1 KB
//   - CTRL-AP: IDR, ERASEALL / ERASEALLSTATUS (busy, then ready-to-reset), RESET, APPROTECTSTATUS
//   - RRAM written only with RRAMC.CONFIG.WEN, buffered per 16-byte line until the line is full
//     or TASKS_COMMITWRITEBUF; FICR part code and RRAM size; DHCSR halt; AIRCR reset
export const RRAM_SIZE = 2036 * 1024;
export class FakeNrf54lProbe {
  constructor({ locked = false, part = 0x054bc20a, packetSize = 64, start = "jtag", corruptAt = -1, productName = "XIAO nRF54LM20A CMSIS-DAP", named = true } = {}) {
    Object.assign(this, { locked, part, packetSize, start, corruptAt, productName });
    this.vendorId = 0x2886;
    this.productId = 0x0066;
    this.configuration = null;
    this.configurations = [
      {
        interfaces: [
          { interfaceNumber: 0, alternates: [{ alternateSetting: 0, interfaceClass: 2, interfaceName: "CDC", endpoints: [] }] },
          {
            interfaceNumber: 2,
            alternates: [
              {
                alternateSetting: 0,
                interfaceClass: 0xff,
                interfaceName: named ? "CMSIS-DAP v2 Interface" : null,
                endpoints: [
                  { endpointNumber: 4, direction: "out", type: "bulk" },
                  { endpointNumber: 5, direction: "in", type: "bulk" },
                ],
              },
            ],
          },
        ],
      },
    ];
    this.rram = new Uint8Array(RRAM_SIZE).fill(0xff);
    this.responses = [];
    this.swd = false; // SWD selected and line reset seen
    this.seqLog = [];
    this.power = false;
    this.select = 0;
    this.csw = 0;
    this.tar = 0;
    this.config = 0; // RRAMC.CONFIG
    this.line = null; // buffered RRAM line {addr, bytes, mask}
    this.halted = false;
    this.haltedDuringWrite = true;
    this.resets = 0;
    this.eraseState = 0;
    this.erasePolls = 0;
    this.ctrlReset = 0;
    this.commands = [];
    this.writes = 0;
  }
  // ---------------- WebUSB
  async open() {
    this.opened = true;
  }
  async selectConfiguration() {
    this.configuration = this.configurations[0];
  }
  async claimInterface(n) {
    if (n !== 2) throw new Error("wrong interface");
    this.claimed = true;
  }
  async releaseInterface() {
    this.claimed = false;
  }
  async selectAlternateInterface() {}
  async close() {
    this.opened = false;
  }
  async transferOut(ep, data) {
    if (ep !== 4 || !this.claimed) throw new Error("bad OUT endpoint");
    const bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
    if (bytes.length > this.packetSize) throw new Error("packet larger than the probe's packet size");
    this.responses.push(Uint8Array.from(this.command(bytes)));
    return { status: "ok", bytesWritten: bytes.length };
  }
  async transferIn(ep) {
    if (ep !== 5) throw new Error("bad IN endpoint");
    const r = this.responses.shift();
    if (!r) throw new Error("IN without a command");
    return { status: "ok", data: new DataView(r.buffer) };
  }
  // ---------------- DAP commands
  command(b) {
    this.commands.push(b[0]);
    const u32 = (o) => (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0;
    switch (b[0]) {
      case 0x00: {
        if (b[1] === 0xff) return [0, 2, this.packetSize & 255, this.packetSize >> 8];
        if (b[1] === 0xfe) return [0, 1, 1];
        if (b[1] === 0x04) return [0, 6, ..."2.1.0\0"].map((c) => (typeof c === "string" ? c.charCodeAt(0) : c));
        return [0, 0];
      }
      case 0x02:
        return [2, b[1] === 1 || b[1] === 0 ? 1 : 0];
      case 0x03:
      case 0x04:
      case 0x11:
      case 0x13:
        return [b[0], 0];
      case 0x12:
        this.sequence(b[1] || 256, b.subarray(2));
        return [0x12, 0];
      case 0x08:
        return [0x08, 0];
      case 0x05:
        return this.transfer(b, u32);
      case 0x06:
        return this.block(b, u32);
      default:
        return [0xff];
    }
  }
  sequence(count, data) {
    let v = 0n;
    for (let i = 0; i < Math.ceil(count / 8); i++) v |= BigInt(data[i]) << BigInt(8 * i);
    v &= (1n << BigInt(count)) - 1n;
    this.seqLog.push([count, v]);
    if (this.start === "jtag" && count === 16 && v === 0xe79en) this.armed = true;
    if (this.start === "dormant" && count === 8 && v === 0x1an && this.seqLog.some(([c]) => c === 128)) this.armed = true;
    // a line reset (>= 50 ones) after the selection
    if (this.armed && count >= 50 && v === (1n << BigInt(count)) - 1n) this.swd = true;
  }
  transfer(b, u32) {
    const n = b[2],
      out = [0x05, 0, 1];
    let p = 3;
    for (let i = 0; i < n; i++) {
      const req = b[p++];
      const ap = req & 1,
        read = req & 2,
        addr = req & 0x0c;
      let value = 0;
      if (!read) (value = u32(p)), (p += 4);
      const r = this.access(ap, read, addr, value);
      if (r.ack !== 1) {
        out[1] = i;
        out[2] = r.ack;
        return out;
      }
      if (read) out.push(r.value & 255, (r.value >>> 8) & 255, (r.value >>> 16) & 255, r.value >>> 24);
      out[1] = i + 1;
    }
    return out;
  }
  block(b, u32) {
    const n = b[2] | (b[3] << 8),
      req = b[4],
      out = [0x06, 0, 0, 1];
    for (let i = 0; i < n; i++) {
      const r = this.access(req & 1, req & 2, req & 0x0c, req & 2 ? 0 : u32(5 + 4 * i));
      if (r.ack !== 1) {
        out[1] = i & 255;
        out[2] = i >> 8;
        out[3] = r.ack;
        return out;
      }
      if (req & 2) out.push(r.value & 255, (r.value >>> 8) & 255, (r.value >>> 16) & 255, r.value >>> 24);
    }
    out[1] = n & 255;
    out[2] = n >> 8;
    return out;
  }
  access(ap, read, addr, value) {
    if (!this.swd) return { ack: 7 }; // no answer: SWD not selected
    if (!ap) {
      if (read) {
        if (addr === 0) return { ack: 1, value: 0x6ba02477 };
        if (addr === 4) return { ack: 1, value: this.power ? 0xf0000000 : 0 };
        return { ack: 1, value: 0 };
      }
      if (addr === 4) this.power = (value & 0x50000000) === 0x50000000;
      if (addr === 8) this.select = value >>> 0;
      return { ack: 1 };
    }
    if (!this.power) return { ack: 4 };
    const apsel = this.select >>> 24,
      reg = (this.select & 0xf0) | addr;
    if (apsel === 2) return this.ctrl(read, reg, value);
    if (apsel !== 0) return { ack: read ? 1 : 1, value: 0 };
    if (reg === 0x00) {
      if (read) return { ack: 1, value: (this.csw & ~0x40) | (this.locked ? 0 : 0x40) };
      this.csw = value;
      return { ack: 1 };
    }
    if (reg === 0x04) {
      if (read) return { ack: 1, value: this.tar };
      this.tar = value >>> 0;
      return { ack: 1 };
    }
    if (reg === 0x0c) {
      if (this.locked) return { ack: 4 };
      const a = this.tar;
      // auto-increment (CSW.AddrInc = single) wraps inside 1 KB like a minimal MEM-AP
      if ((this.csw & 0x30) === 0x10) this.tar = (a & ~0x3ff) | ((a + 4) & 0x3ff);
      if (read) return { ack: 1, value: this.read32(a) };
      return this.write32(a, value >>> 0);
    }
    return { ack: 1, value: 0 };
  }
  ctrl(read, reg, value) {
    if (reg === 0xfc) return { ack: 1, value: 0x32880000 };
    if (reg === 0x14) return { ack: 1, value: this.locked ? 0 : 3 };
    if (reg === 0x08) {
      if (this.eraseState === 2 && ++this.erasePolls > 3) {
        this.rram.fill(0xff);
        this.eraseState = 1;
        this.erased = true;
      }
      return { ack: 1, value: this.eraseState };
    }
    if (read) return { ack: 1, value: 0 };
    if (reg === 0x04) {
      if (value === 1 && this.eraseState === 0) (this.eraseState = 2), (this.erasePolls = 0);
      if (value === 0 && this.eraseState === 1) this.eraseState = 0;
    }
    if (reg === 0x00) {
      if (value === 2) this.ctrlReset = 2;
      else if (value === 0 && this.ctrlReset === 2) {
        this.ctrlReset = 0;
        this.reset();
        if (this.erased) this.locked = false; // erased UICR: debug access open
      }
    }
    return { ack: 1 };
  }
  reset() {
    this.resets++;
    this.halted = false;
    this.config = 0;
    this.line = null;
  }
  read32(a) {
    if (a + 4 <= RRAM_SIZE) return (this.rram[a] | (this.rram[a + 1] << 8) | (this.rram[a + 2] << 16) | (this.rram[a + 3] << 24)) >>> 0;
    if (a === 0x00ffc31c) return this.part;
    if (a === 0x00ffc32c) return 2036;
    if (a === 0x5004e400) return 1; // RRAMC.READY
    if (a === 0x5004e500) return this.config;
    if (a === 0xe000edf0) return this.halted ? 0x00030003 : 0x00010001;
    return 0;
  }
  write32(a, v) {
    if (a + 4 <= RRAM_SIZE) {
      if (!(this.config & 1)) return { ack: 4 }; // write without RRAMC.CONFIG.WEN: bus error
      if (!this.halted) this.haltedDuringWrite = false;
      this.writes++;
      const lineAddr = a & ~15;
      if (this.line && this.line.addr !== lineAddr) this.commit();
      this.line ||= { addr: lineAddr, bytes: this.rram.slice(lineAddr, lineAddr + 16), mask: 0 };
      for (let i = 0; i < 4; i++) {
        let byte = (v >>> (8 * i)) & 255;
        if (a + i === this.corruptAt) byte ^= 0x10;
        this.line.bytes[(a & 15) + i] = byte;
      }
      this.line.mask |= 0xf << (a & 15);
      if (this.line.mask === 0xffff) this.commit();
      return { ack: 1 };
    }
    if (a === 0x5004e500) this.config = v;
    else if (a === 0x5004e008 && v === 1) this.commit();
    else if (a === 0xe000edf0 && v >>> 16 === 0xa05f) this.halted = !!(v & 2) && !!(v & 1);
    else if (a === 0xe000ed0c && v === 0x05fa0004) this.reset();
    return { ack: 1 };
  }
  commit() {
    if (this.line) this.rram.set(this.line.bytes, this.line.addr);
    this.line = null;
  }
}
