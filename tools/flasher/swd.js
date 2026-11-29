// SWD programming of nRF54L chips over a CMSIS-DAP v2 debugger with WebUSB: the on-board
// SAMD11 debugger of the Seeed Studio XIAO nRF54LM20A, or any CMSIS-DAP v2 probe (Raspberry Pi
// Debug Probe, DAPLink, a XIAO SAMD21 / RP2040 running DAPLink) wired to SWDIO / SWCLK / GND.
//
//   CmsisDap   the probe: DAP commands as USB bulk packets (CMSIS-DAP v2, vendor interface
//              whose name contains "CMSIS-DAP")
//   Swd        ADIv5 debug port / access ports through DAP_Transfer and DAP_TransferBlock
//   Nrf54lSwd  identify the chip (CTRL-AP IDR, FICR part code), unlock it only when the user
//              agrees (CTRL-AP ERASEALL), halt the CPU, write RRAM through the RRAM controller,
//              read everything back, reset
//
// RRAM needs no erase: with RRAMC.CONFIG.WEN set, word writes over the AHB-AP program it
// directly (buffered one 128-bit line at a time, committed at the end) - the sequence of Zephyr's
// boards/seeed/common/openocd_nrf54l.cfg. Only the image's own bytes are written: the file
// system at 0x100000 stays. Register addresses: nRF54LM20A MDK (nrfx), pyOCD target_nRF54L.py.
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const hex = (n) => `0x${(n >>> 0).toString(16).padStart(8, "0")}`;

export const DAP = {
  INFO: 0x00,
  CONNECT: 0x02,
  DISCONNECT: 0x03,
  TRANSFER_CONFIGURE: 0x04,
  TRANSFER: 0x05,
  TRANSFER_BLOCK: 0x06,
  WRITE_ABORT: 0x08,
  SWJ_CLOCK: 0x11,
  SWJ_SEQUENCE: 0x12,
  SWD_CONFIGURE: 0x13,
};
export const ACK = { OK: 1, WAIT: 2, FAULT: 4 };
// DP registers (A[3:2]) and AP registers (A[7:0], bank in SELECT)
export const DP = { DPIDR: 0x0, ABORT: 0x0, CTRL_STAT: 0x4, SELECT: 0x8, RDBUFF: 0xc };
export const AP = { CSW: 0x00, TAR: 0x04, DRW: 0x0c, IDR: 0xfc };
// nRF54L access ports: AHB-AP (application core), AUX-AP, CTRL-AP (erase / reset / status)
export const NRF54L = {
  AHB_AP: 0,
  CTRL_AP: 2,
  CTRL_IDR: 0x32880000,
  CTRL_RESET: 0x000,
  CTRL_ERASEALL: 0x004,
  CTRL_ERASEALLSTATUS: 0x008,
  CTRL_APPROTECTSTATUS: 0x014,
  FICR_PART: 0x00ffc31c,
  FICR_RRAM_KB: 0x00ffc32c,
  RRAMC: 0x5004e000,
  RRAMC_COMMITWRITEBUF: 0x5004e008,
  RRAMC_READY: 0x5004e400,
  RRAMC_CONFIG: 0x5004e500,
  RRAMC_CONFIG_WRITE: 0x101, // WEN, WRITEBUFSIZE = 1 line (openocd_nrf54l.cfg)
  DHCSR: 0xe000edf0,
  DEMCR: 0xe000edfc,
  AIRCR: 0xe000ed0c,
};
// MEM-AP CSW: 32-bit, auto-increment, debugger master, privileged data, secure (HNONSEC = 0)
export const CSW_WORD = 0x23000052;
const CSW_DEVICEEN = 0x40;
const PART_NAMES = { 0x054bc20a: "nRF54LM20A", 0x054bc20b: "nRF54LM20B" };

export { SWD_USB_FILTERS } from "./core.js";


function u32(bytes, o) {
  return (bytes[o] | (bytes[o + 1] << 8) | (bytes[o + 2] << 16) | (bytes[o + 3] << 24)) >>> 0;
}
function putU32(out, v) {
  out.push(v & 255, (v >>> 8) & 255, (v >>> 16) & 255, (v >>> 24) & 255);
}
// DAP_Transfer request byte: APnDP, RnW, A[3:2]
export const request = (ap, read, addr) => (ap ? 1 : 0) | (read ? 2 : 0) | (addr & 0x0c);
// Bit sequences for DAP_SWJ_Sequence (LSB first): 1-bits of the line reset, JTAG-to-SWD 0xE79E,
// and the ADIv5.2 dormant wake-up for SWD ports that start dormant (multi-drop DPv2).
export function bits(count, value) {
  const out = [];
  for (let i = 0; i < count; i += 8) out.push(Number((BigInt(value) >> BigInt(i)) & 0xffn));
  return { count, bytes: out };
}
export const ones = (n) => bits(n, (1n << BigInt(n)) - 1n);
export const SWD_SELECT = [ones(56), bits(16, 0xe79e), ones(56), bits(8, 0)];
// Selection alert: 128 bits sent LSB first per 32-bit word, first word first (ADIv5.2 B5.3.4;
// the same bytes as OpenOCD's swd_seq_dormant_to_swd)
const SELECTION_ALERT = {
  count: 128,
  bytes: [0x6209f392, 0x86852d95, 0xe3ddafe9, 0x19bc0ea2].flatMap((w) => [w & 255, (w >>> 8) & 255, (w >>> 16) & 255, w >>> 24]),
};
export const SWD_DORMANT_WAKE = [
  ones(56),
  bits(16, 0xe3bc), // SWD -> dormant (ignored unless the port was in SWD)
  ones(8),
  bits(31, 0x33bbbbba), // JTAG -> dormant (ignored unless it was in JTAG)
  ones(8),
  SELECTION_ALERT,
  bits(4, 0),
  bits(8, 0x1a), // SWD activation code
  ones(56),
  bits(8, 0),
];

// ------------------------------------------------------------------ the probe (WebUSB)
export class CmsisDap {
  constructor(device, log = () => {}) {
    this.device = device;
    this.log = log;
    this.packetSize = 64;
  }
  // The CMSIS-DAP v2 interface: vendor class, two bulk endpoints, a name with "CMSIS-DAP".
  static findInterface(configuration) {
    let fallback = null;
    for (const iface of configuration?.interfaces || [])
      for (const alt of iface.alternates || []) {
        const bulk = (dir) => alt.endpoints?.find((e) => e.type === "bulk" && e.direction === dir);
        if (alt.interfaceClass !== 0xff || !bulk("in") || !bulk("out")) continue;
        const pick = { number: iface.interfaceNumber, alternate: alt.alternateSetting, in: bulk("in").endpointNumber, out: bulk("out").endpointNumber };
        if (/CMSIS-DAP/i.test(alt.interfaceName || "")) return pick;
        fallback ||= pick;
      }
    return fallback;
  }
  async open() {
    const d = this.device;
    await d.open();
    if (!d.configuration) await d.selectConfiguration(1);
    const pick = CmsisDap.findInterface(d.configuration);
    if (!pick || (!/CMSIS-DAP/i.test(d.productName || "") && !d.configuration.interfaces.some((i) => i.alternates.some((a) => /CMSIS-DAP/i.test(a.interfaceName || "")))))
      throw new Error(
        "This USB device is not a CMSIS-DAP v2 debugger. Choose the XIAO's debugger (or your CMSIS-DAP probe). Nothing was written.",
      );
    try {
      await d.claimInterface(pick.number);
    } catch (e) {
      throw new Error(
        `The debugger is in use (${e.message}). Close OpenOCD, pyOCD, other flasher tabs and Studio's debugger, then retry. On Linux, allow WebUSB access with a udev rule for this probe.`,
      );
    }
    if (pick.alternate) await d.selectAlternateInterface(pick.number, pick.alternate);
    this.iface = pick;
    const size = await this.info(0xff);
    if (size.length >= 2) this.packetSize = Math.max(64, size[0] | (size[1] << 8));
    const name = new TextDecoder().decode(await this.info(0x04)).replace(/\0.*$/, "");
    this.log(`Debugger: ${d.productName || "CMSIS-DAP"} (${hex(d.vendorId).slice(6)}:${hex(d.productId).slice(6)}), CMSIS-DAP ${name || "?"}, ${this.packetSize}-byte packets.`);
  }
  async command(bytes) {
    const out = bytes instanceof Uint8Array ? bytes : Uint8Array.from(bytes);
    if (out.length > this.packetSize) throw new Error(`DAP packet of ${out.length} bytes exceeds ${this.packetSize}`);
    const w = await this.device.transferOut(this.iface.out, out);
    if (w.status !== "ok") throw new Error(`USB write failed (${w.status}).`);
    const r = await this.device.transferIn(this.iface.in, Math.max(this.packetSize, 64));
    if (r.status !== "ok") throw new Error(`USB read failed (${r.status}).`);
    const res = new Uint8Array(r.data.buffer, r.data.byteOffset, r.data.byteLength);
    if (res[0] !== out[0]) throw new Error(`The debugger does not support DAP command ${out[0]}.`);
    return res;
  }
  async info(id) {
    const r = await this.command([DAP.INFO, id]);
    return r.slice(2, 2 + r[1]);
  }
  async close() {
    try {
      if (this.iface) await this.command([DAP.DISCONNECT]);
    } catch {}
    try {
      if (this.iface) await this.device.releaseInterface(this.iface.number);
    } catch {}
    await this.device.close?.().catch?.(() => {});
  }
}

// ------------------------------------------------------------------ SWD / ADIv5
export class SwdError extends Error {}
export class Swd {
  constructor(dap, log = () => {}) {
    this.dap = dap;
    this.log = log;
    this.select = -1;
    this.csw = -1;
  }
  async sequence(seqs) {
    for (const s of seqs) {
      for (let i = 0; i < s.count; i += 256) {
        const n = Math.min(256, s.count - i);
        const r = await this.dap.command([DAP.SWJ_SEQUENCE, n & 255, ...s.bytes.slice(i / 8, (i + n + 7) / 8)]);
        if (r[1] !== 0) throw new SwdError("SWJ sequence failed");
      }
    }
  }
  async connect(clock = 1000000) {
    const r = await this.dap.command([DAP.CONNECT, 1]);
    if (r[1] !== 1) throw new SwdError("The debugger cannot do SWD.");
    const c = [];
    putU32(c, clock);
    await this.dap.command([DAP.SWJ_CLOCK, ...c]);
    // idle cycles 0, WAIT retries 0xFFFF (RRAM writes stall the bus), match retries 0
    await this.dap.command([DAP.TRANSFER_CONFIGURE, 0, 0xff, 0xff, 0, 0]);
    await this.dap.command([DAP.SWD_CONFIGURE, 0]);
    for (const seq of [SWD_SELECT, SWD_DORMANT_WAKE]) {
      await this.sequence(seq);
      this.select = -1;
      try {
        this.dpidr = await this.dpRead(DP.DPIDR);
        if (((this.dpidr >>> 1) & 0x7ff) === 0x23b) break; // designer: Arm
      } catch (e) {
        if (!(e instanceof SwdError)) throw e;
        this.dpidr = undefined;
      }
    }
    if (this.dpidr === undefined)
      throw new SwdError(
        "No SWD answer from the chip. Check the USB cable (a probe: SWDIO, SWCLK, GND and the board powered), press RESET on the board and retry.",
      );
    await this.dpWrite(DP.ABORT, 0x1e);
    await this.powerUp();
    return this.dpidr;
  }
  async powerUp() {
    await this.dpWrite(DP.SELECT, 0);
    this.select = 0;
    await this.dpWrite(DP.CTRL_STAT, 0x50000000); // CSYSPWRUPREQ | CDBGPWRUPREQ
    for (const end = Date.now() + 1000; Date.now() < end; ) {
      if (((await this.dpRead(DP.CTRL_STAT)) & 0xa0000000) >>> 0 === 0xa0000000) return; // CSYSPWRUPACK | CDBGPWRUPACK
      await sleep(5);
    }
    throw new SwdError("The chip's debug port did not power up.");
  }
  // One DAP_Transfer: [{ap, read, addr, value}] -> read values
  async transfer(list) {
    const out = [DAP.TRANSFER, 0, list.length];
    for (const t of list) {
      out.push(request(t.ap, t.read, t.addr));
      if (!t.read) putU32(out, t.value >>> 0);
    }
    const r = await this.dap.command(out);
    const ack = r[2] & 7;
    if (r[1] !== list.length || ack !== ACK.OK || r[2] & 8) await this.fault(ack, r[2] & 8);
    const values = [];
    for (let i = 0, o = 3; i < list.length; i++) if (list[i].read) values.push(u32(r, o)), (o += 4);
    return values;
  }
  async fault(ack, parity) {
    this.select = -1;
    this.csw = -1;
    let detail = parity ? "parity error" : ack === ACK.WAIT ? "WAIT" : ack === ACK.FAULT ? "FAULT" : "no answer";
    if (ack === ACK.FAULT)
      try {
        const r = await this.dap.command([DAP.WRITE_ABORT, 0, 0x1e, 0, 0, 0]);
        detail += r[1] === 0 ? ", cleared" : "";
      } catch {}
    throw new SwdError(`SWD transfer failed (${detail}).`);
  }
  dpRead(addr) {
    return this.transfer([{ ap: false, read: true, addr }]).then((v) => v[0]);
  }
  dpWrite(addr, value) {
    return this.transfer([{ ap: false, read: false, addr, value }]);
  }
  selectFor(ap, reg) {
    const want = ((ap & 0xff) << 24) | (reg & 0xf0);
    if (want === this.select) return [];
    this.select = want;
    return [{ ap: false, read: false, addr: DP.SELECT, value: want }];
  }
  async apRead(ap, reg) {
    const v = await this.transfer([...this.selectFor(ap, reg), { ap: true, read: true, addr: reg }]);
    return v[0];
  }
  async apWrite(ap, reg, value) {
    if (ap === 0 && reg === AP.CSW) this.csw = value;
    await this.transfer([...this.selectFor(ap, reg), { ap: true, read: false, addr: reg, value }]);
  }
  // ---------------- memory through MEM-AP 0
  setup(addr) {
    const pre = this.selectFor(0, AP.CSW);
    if (this.csw !== CSW_WORD) {
      pre.push({ ap: true, read: false, addr: AP.CSW, value: CSW_WORD });
      this.csw = CSW_WORD;
    }
    pre.push({ ap: true, read: false, addr: AP.TAR, value: addr });
    return pre;
  }
  async read32(addr) {
    return (await this.transfer([...this.setup(addr), { ap: true, read: true, addr: AP.DRW }]))[0];
  }
  async write32(addr, value) {
    await this.transfer([...this.setup(addr), { ap: true, read: false, addr: AP.DRW, value }]);
  }
  // TAR auto-increment is only guaranteed inside 1 KB: every run restarts at a 1 KB boundary
  async writeBlock(addr, bytes, onChunk = () => {}) {
    if (addr % 4 || bytes.length % 4) throw new Error("writeBlock: word-aligned data only");
    const per = Math.floor((this.dap.packetSize - 5) / 4);
    for (let off = 0; off < bytes.length; ) {
      const a = addr + off,
        run = Math.min(bytes.length - off, 1024 - (a % 1024));
      await this.transfer(this.setup(a));
      for (let o = 0; o < run; ) {
        const n = Math.min(per, (run - o) / 4);
        const out = [DAP.TRANSFER_BLOCK, 0, n & 255, n >> 8, request(true, false, AP.DRW)];
        for (let i = 0; i < n * 4; i++) out.push(bytes[off + o + i]);
        const r = await this.dap.command(out);
        if (((r[1] | (r[2] << 8)) !== n) || (r[3] & 7) !== ACK.OK) await this.fault(r[3] & 7, r[3] & 8);
        o += n * 4;
      }
      off += run;
      onChunk(off);
    }
  }
  async readBlock(addr, length, onChunk = () => {}) {
    if (addr % 4 || length % 4) throw new Error("readBlock: word-aligned data only");
    const out = new Uint8Array(length),
      per = Math.floor((this.dap.packetSize - 4) / 4);
    for (let off = 0; off < length; ) {
      const a = addr + off,
        run = Math.min(length - off, 1024 - (a % 1024));
      await this.transfer(this.setup(a));
      for (let o = 0; o < run; ) {
        const n = Math.min(per, (run - o) / 4);
        const r = await this.dap.command([DAP.TRANSFER_BLOCK, 0, n & 255, n >> 8, request(true, true, AP.DRW)]);
        if (((r[1] | (r[2] << 8)) !== n) || (r[3] & 7) !== ACK.OK) await this.fault(r[3] & 7, r[3] & 8);
        out.set(r.subarray(4, 4 + n * 4), off + o);
        o += n * 4;
      }
      off += run;
      onChunk(off);
    }
    return out;
  }
}

// ------------------------------------------------------------------ nRF54L
export class Nrf54lSwd {
  constructor(dap, log = () => {}) {
    this.swd = new Swd(dap, log);
    this.log = log;
  }
  // allowRecover(): asked only when the chip is protected (APPROTECT); a full erase deletes
  // everything on it, so it must come from the user.
  async connect(board, allowRecover = async () => false) {
    const swd = this.swd;
    const dpidr = await swd.connect();
    this.log(`SWD connected, DPIDR ${hex(dpidr)}.`);
    const idr = await swd.apRead(NRF54L.CTRL_AP, AP.IDR);
    if (idr !== NRF54L.CTRL_IDR)
      throw new Error(`This is not an nRF54L chip (CTRL-AP IDR ${hex(idr)}). Nothing was written.`);
    if (!(await this.unlocked())) {
      const status = await swd.apRead(NRF54L.CTRL_AP, NRF54L.CTRL_APPROTECTSTATUS).catch(() => 0);
      this.log(`The chip's debug access is locked (APPROTECTSTATUS ${hex(status)}).`);
      if (!(await allowRecover()))
        throw new Error(
          "The nRF54 is protected (APPROTECT): only a full chip erase unlocks it, and you did not allow it. Nothing was erased.",
        );
      await this.recover();
      if (!(await this.unlocked())) throw new Error("The chip stays locked after the full erase.");
    }
    const part = await swd.read32(NRF54L.FICR_PART),
      rram = await swd.read32(NRF54L.FICR_RRAM_KB);
    const name = PART_NAMES[part] || `part ${hex(part)}`;
    if (!board.swd.parts.includes(part))
      throw new Error(`Wrong MCU: this board has an ${name}; the selected firmware is for ${board.label}. Nothing was written.`);
    this.log(`${name} with ${rram} KB RRAM.`);
    await this.halt();
    this.board = board;
    return { part, name, rram };
  }
  async unlocked() {
    try {
      return !!((await this.swd.apRead(NRF54L.AHB_AP, AP.CSW)) & CSW_DEVICEEN);
    } catch (e) {
      if (e instanceof SwdError) return false;
      throw e;
    }
  }
  // CTRL-AP ERASEALL (Nordic nWP-027; pyOCD / openocd_nrf54l.cfg): erases RRAM, UICR and the key
  // storage, then resets. Everything on the chip is gone, including files and bootloaders.
  async recover() {
    const swd = this.swd,
      ctrl = NRF54L.CTRL_AP;
    this.log("Erasing the whole chip (CTRL-AP ERASEALL)…");
    await swd.apWrite(ctrl, NRF54L.CTRL_ERASEALL, 0);
    await swd.apWrite(ctrl, NRF54L.CTRL_ERASEALL, 1);
    let state = 0,
      busy = false;
    for (const end = Date.now() + 30000; Date.now() < end; await sleep(100)) {
      state = await swd.apRead(ctrl, NRF54L.CTRL_ERASEALLSTATUS);
      if (state === 3) throw new Error("The full chip erase failed (ERASEALLSTATUS ERROR).");
      if (state === 2) busy = true;
      if (state === 1) break; // READYTORESET
    }
    if (state !== 1) throw new Error(`The full chip erase did not finish (${busy ? "busy" : "never started"}).`);
    await swd.apWrite(ctrl, NRF54L.CTRL_RESET, 2);
    await sleep(10);
    await swd.apWrite(ctrl, NRF54L.CTRL_RESET, 0);
    await swd.apWrite(ctrl, NRF54L.CTRL_ERASEALL, 0);
    await sleep(200);
    swd.select = -1;
    swd.csw = -1;
    await swd.dpWrite(DP.ABORT, 0x1e);
    await swd.powerUp();
    this.log("Chip erased and unlocked.");
  }
  async halt() {
    const swd = this.swd;
    await swd.write32(NRF54L.DHCSR, 0xa05f0003); // DBGKEY | C_HALT | C_DEBUGEN
    for (const end = Date.now() + 1000; Date.now() < end; await sleep(10))
      if ((await swd.read32(NRF54L.DHCSR)) & 0x20000) return; // S_HALT
    throw new Error("The CPU did not halt. Press RESET on the board and retry.");
  }
  async rramReady(ms = 2000) {
    for (const end = Date.now() + ms; Date.now() < end; await sleep(1))
      if ((await this.swd.read32(NRF54L.RRAMC_READY)) & 1) return;
    throw new Error("The RRAM controller stays busy.");
  }
  // Writes `bytes` at `base`; padded with 0xFF to whole 16-byte RRAM lines (write-block size).
  async flash(bytes, progress = () => {}, base = 0) {
    const limit = this.board?.swd?.limit ?? 0;
    const length = Math.ceil(bytes.length / 16) * 16;
    if (!this.board || base % 16 || base + length > limit)
      throw new Error("The firmware does not fit the firmware area. Nothing was written.");
    const image = new Uint8Array(length).fill(0xff);
    image.set(bytes);
    const swd = this.swd;
    this.log(`Writing ${bytes.length} bytes at ${hex(base)} (the file system from ${hex(limit)} is kept). Do not unplug the board.`);
    await this.rramReady();
    await swd.write32(NRF54L.RRAMC_CONFIG, NRF54L.RRAMC_CONFIG_WRITE);
    try {
      // No per-chunk readiness poll: DAP_TransferConfigure's WAIT-ack retry (0xFFFF, set in
      // Swd.connect) already absorbs the RRAM controller's write stall on every single SWD
      // transfer, exactly as Zephyr's own openocd_nrf54l.cfg relies on it with zero polling
      // between words. Polling here would only add USB round trips, not safety.
      for (let off = 0; off < length; off += 4096) {
        const part = image.subarray(off, Math.min(length, off + 4096));
        await swd.writeBlock(base + off, part);
        progress((75 * (off + part.length)) / length, "Writing");
      }
      await swd.write32(NRF54L.RRAMC_COMMITWRITEBUF, 1);
      await this.rramReady();
    } finally {
      await swd.write32(NRF54L.RRAMC_CONFIG, 0).catch(() => {});
    }
    this.log("Reading the firmware back…");
    const back = await swd.readBlock(base, length, (n) => progress(75 + (20 * n) / length, "Verifying"));
    const bad = back.findIndex((b, i) => b !== image[i]);
    if (bad >= 0)
      throw new Error(`Verification failed at ${hex(base + bad)}: RRAM holds ${back[bad]}, the image ${image[bad]}. Retry the installation.`);
    this.log(`Verified: all ${length} bytes read back equal.`);
    progress(96, "Verified");
  }
  async reset() {
    const swd = this.swd;
    try {
      await swd.write32(NRF54L.DEMCR, 0); // no reset vector catch
      await swd.write32(NRF54L.DHCSR, 0xa05f0000); // release the halt
      await swd.write32(NRF54L.AIRCR, 0x05fa0004); // SYSRESETREQ
    } catch (e) {
      // the reset may cut the answer to the AIRCR write; the CTRL-AP reset always works
      this.log(`Reset through the CPU: ${e.message} Using the CTRL-AP reset.`);
      swd.select = -1;
      await swd.dpWrite(DP.ABORT, 0x1e).catch(() => {});
      await swd.apWrite(NRF54L.CTRL_AP, NRF54L.CTRL_RESET, 2);
      await sleep(10);
      await swd.apWrite(NRF54L.CTRL_AP, NRF54L.CTRL_RESET, 0);
    }
  }
}
