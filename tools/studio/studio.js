"use strict";
/* ================================================================ utilities */
const $ = (id) => document.getElementById(id);
const enc = new TextEncoder();
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const icon = (name) => `<svg class="i"><use href="#i-${name}"/></svg>`;
const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
function fmtBytes(n) {
  if (n == null || isNaN(n)) return "—";
  if (n < 1024) return n + " B";
  if (n < 1024 * 1024) return (n / 1024).toFixed(n < 10240 ? 1 : 0) + " KB";
  if (n < 1024 * 1048576) return (n / 1048576).toFixed(n < 10485760 ? 2 : 1) + " MB";
  return (n / 1073741824).toFixed(1) + " GB";
}
function concat(a, b) { if (!a.length) return b; const r = new Uint8Array(a.length + b.length); r.set(a); r.set(b, a.length); return r; }
function findSeq(buf, seq, from = 0, last = false) {
  const n = buf.length - seq.length;
  if (last) { for (let i = n; i >= from; i--) { let k = 0; while (k < seq.length && buf[i + k] === seq[k]) k++; if (k === seq.length) return i; } return -1; }
  for (let i = from; i <= n; i++) { let k = 0; while (k < seq.length && buf[i + k] === seq[k]) k++; if (k === seq.length) return i; }
  return -1;
}
const joinPath = (dir, name) => (dir === "/" ? "" : dir) + "/" + name;
const baseName = (p) => p.slice(p.lastIndexOf("/") + 1);
const dirName = (p) => { const i = p.lastIndexOf("/"); return i <= 0 ? "/" : p.slice(0, i); };
const extOf = (p) => { const b = baseName(p), i = b.lastIndexOf("."); return i > 0 ? b.slice(i + 1).toLowerCase() : ""; };
function normPath(p) {
  const out = [];
  for (const s of String(p).trim().replace(/\\/g, "/").split("/")) { if (!s || s === ".") continue; if (s === "..") out.pop(); else out.push(s); }
  return "/" + out.join("/");
}
function isText(bytes) {
  if (bytes.length === 0) return true;
  const n = Math.min(bytes.length, 8192);
  for (let i = 0; i < n; i++) { const b = bytes[i]; if (b === 0 || (b < 8) || (b > 13 && b < 27 && b !== 4)) return false; }
  try { new TextDecoder("utf-8", { fatal: true }).decode(bytes); return true; } catch { return false; }
}
function download(name, bytes) {
  const a = document.createElement("a");
  a.href = URL.createObjectURL(new Blob([bytes]));
  a.download = name; a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 4000);
}

/* toasts, menus, dialogs */
function toast(msg, kind = "info", ms = 3200) {
  const t = document.createElement("div");
  t.className = "toast " + kind;
  t.innerHTML = icon(kind === "err" ? "x" : kind === "ok" ? "check" : "chip") + `<span>${esc(msg)}</span>`;
  $("toasts").appendChild(t);
  setTimeout(() => { t.style.transition = "opacity .3s"; t.style.opacity = "0"; setTimeout(() => t.remove(), 300); }, ms);
}
const Menu = {
  show(x, y, items) {
    const m = $("menu");
    m.innerHTML = "";
    for (const it of items) {
      if (it === "-") { m.appendChild(document.createElement("hr")); continue; }
      if (it.header) { const h = document.createElement("div"); h.className = "mh"; h.textContent = it.header; m.appendChild(h); continue; }
      const b = document.createElement("button");
      if (it.danger) b.className = "danger";
      b.innerHTML = (it.icon ? icon(it.icon) : "") + `<span>${esc(it.label)}</span>`;
      b.disabled = !!it.disabled;
      b.onclick = () => { Menu.hide(); it.run(); };
      m.appendChild(b);
    }
    m.style.display = "block";
    const r = m.getBoundingClientRect();
    m.style.left = Math.max(4, Math.min(x, innerWidth - r.width - 8)) + "px";
    m.style.top = Math.max(4, Math.min(y, innerHeight - r.height - 8)) + "px";
  },
  hide() { $("menu").style.display = "none"; },
  at(el, items) { const r = el.getBoundingClientRect(); Menu.show(r.left, r.bottom + 4, items); },
};
document.addEventListener("mousedown", (e) => { if (!$("menu").contains(e.target)) Menu.hide(); });
document.addEventListener("keydown", (e) => { if (e.key === "Escape") Menu.hide(); }, true);

function dialog({ title, text = "", value = null, ok = "OK", danger = false, select = null }) {
  return new Promise((resolve) => {
    const bg = $("modalBg"), m = $("modal");
    m.innerHTML = `<h3>${esc(title)}</h3>${text ? `<p>${esc(text)}</p>` : ""}` +
      (value !== null ? `<input id="dlgIn" spellcheck="false" autocomplete="off">` : "") +
      `<div class="acts"><button class="btn" id="dlgNo">Cancel</button><button class="btn ${danger ? "danger" : "primary"}" id="dlgOk">${esc(ok)}</button></div>`;
    bg.classList.add("show");
    const inp = $("dlgIn");
    const done = (v) => { bg.classList.remove("show"); document.removeEventListener("keydown", key, true); resolve(v); };
    const key = (e) => {
      if (e.key === "Escape") { e.preventDefault(); e.stopPropagation(); done(null); }
      else if (e.key === "Enter") { e.preventDefault(); e.stopPropagation(); done(inp ? inp.value : true); }
    };
    document.addEventListener("keydown", key, true);
    $("dlgNo").onclick = () => done(null);
    $("dlgOk").onclick = () => done(inp ? inp.value : true);
    bg.onmousedown = (e) => { if (e.target === bg) done(null); };
    if (inp) {
      inp.value = value; inp.focus();
      if (select) inp.setSelectionRange(select[0], select[1]); else inp.select();
    } else $("dlgOk").focus();
  });
}

/* ================================================================ device protocol
 * The MicroCS shell (modules/shell/mcs_shell.c, docs/STANDALONE.md):
 *   machine mode: one command per line; output, then a status line "\x04OK" / "\x04ERR msg"
 *   put <f> <len> <win> -> "\x04READY <w>", then <w> bytes / "\x04MORE" ... status (older firmware: "\x04READY", all bytes)
 *     get <f> -> "\x04DATA <len>", bytes, status
 *   Ctrl-A: machine mode from any state ("\x04OK")      Ctrl-C: stop a running script
 *   repl: the interactive C# prompt ("> ", "... ")     */
class TimeoutError extends Error {}
class Device {
  constructor() {
    this.port = null; this.writer = null; this.reader = null;
    this.buf = new Uint8Array(0);
    this.idlePartial = new Uint8Array(0);
    this.wake = null;
    this.epoch = 0; this.opEpoch = 0;
    this.mode = "unknown";            // "machine" | "repl" | "unknown"
    this.inOp = false;
    this.chain = Promise.resolve();
    this.pending = 0;
    this.running = false;             // a script started by `run` is executing
    this.backgroundRun = false;       // isolated application task, not owner of the serial queue
    this.dec = new TextDecoder();
    this.onText = () => {};           // device output that no command is waiting for
    this.onState = () => {};
    this.onLost = () => {};
    this.onNote = () => {};           // diagnostics for the console
    this.lastAutoReset = 0;
    this.rx = 0; this.readErrors = 0;
  }
  get connected() { return !!this.port; }

  async open(port, baud, opts = {}) {
    await port.open({ baudRate: baud, bufferSize: 65536 });
    this.port = port; this.closing = false; this.mode = "unknown"; this.buf = new Uint8Array(0); this.idlePartial = new Uint8Array(0);
    this.rx = 0; this.readErrors = 0;
    /* DTR/RTS are left as the browser sets them on open (both asserted). On ESP32
     * boards they drive EN/IO0 through the auto-reset circuit: changing them here
     * (Chrome applies DTR and RTS one after the other) would pass through
     * DTR=0/RTS=1 - "hold EN low" - and reset the board on every connect. The
     * CLI (mcs_remote.py) does not touch them either. Optional: release both. */
    if (opts.release) {
      try { await port.setSignals({ requestToSend: false }); await port.setSignals({ dataTerminalReady: false }); } catch {}
    }
    this.writer = port.writable.getWriter();
    this.loop();
  }
  async loop() {
    const port = this.port, gen = this.gen = (this.gen || 0) + 1;
    let ended = false, errs = 0;
    while (!this.closing && this.gen === gen && !ended) {
      if (!port.readable) {
        /* a fatal read error closes the stream; wait a moment for a new one */
        if (++errs > 20) break;
        await sleep(50); continue;
      }
      this.reader = port.readable.getReader();
      try {
        for (;;) {
          const { value, done } = await this.reader.read();
          if (done) { ended = true; break; }
          if (value && value.length) { this.rx += value.length; errs = 0; this.data(value); }
        }
      } catch (e) {
        if (this.closing || this.gen !== gen) break;
        /* framing / parity / overrun / break (the boot ROM at another baud,
         * a reset glitch): Chrome recreates the stream, keep reading */
        this.readErrors++;
        if (this.readErrors <= 5) this.onNote(`read error (${e.name || "Error"}${e.message ? ": " + e.message : ""}) - continuing`);
        if (e.name === "NetworkError" || /device has been lost|disconnected/i.test(e.message || "")) { if (++errs > 3) break; await sleep(100); }
      } finally { try { this.reader.releaseLock(); } catch {} }
    }
    if (!this.closing && this.gen === gen) this.lost();
  }
  lost() {
    const was = this.port;
    this.port = null; this.writer = null; this.mode = "unknown"; this.epoch++; this.kick();
    if (was) { try { this.closeP = was.close().catch(() => {}); } catch {} this.onLost(); }
  }
  async close() {
    if (!this.port) return;
    this.closing = true;
    const port = this.port;
    this.port = null; this.epoch++; this.kick();
    try { await this.reader?.cancel(); } catch {}
    try { this.writer?.releaseLock(); } catch {}
    try { await port.close(); } catch {}
    this.writer = null; this.mode = "unknown";
  }
  async resetBoard() {
    /* esptool's hard reset, for the usual two-transistor circuit (EN = RTS & !DTR)
     * and the native USB-Serial-JTAG: hold EN low with DTR=0/RTS=1, then release
     * with DTR=0/RTS=0 (IO0 stays high: normal boot). One signal per call, in
     * an order that never passes through DTR=1/RTS=0 (IO0 low = download mode).
     * The repeated DTR write is the usbser.sys (Windows CDC) work-around: RTS
     * changes are only sent together with a DTR change. */
    const p = this.port;
    await p.setSignals({ dataTerminalReady: false });
    await p.setSignals({ requestToSend: true });
    await p.setSignals({ dataTerminalReady: false });
    await sleep(120);
    await p.setSignals({ requestToSend: false });
    await p.setSignals({ dataTerminalReady: false });
    this.mode = "unknown";
  }
  /* reboot through the firmware (Hal.Reset: watchdog / esp_restart / NVIC reset). Works on
   * boards whose USB has no reset wiring (RP2040, STM32, ESP32-S3 native USB). true = the
   * board went away / stopped answering (rebooting); false = not supported (no HAL). */
  async softReset() {
    await this.write("exec Hal.Reset();\n");
    try {
      const r = await this.status({ idle: 1500 });
      return !r.status.startsWith("ERR") && r.status !== "OK" ? true : false;
    } catch { this.mode = "unknown"; return true; }
  }
  data(v) {
    if (this.inOp) { this.buf = concat(this.buf, v); this.kick(); }
    else this.emitIdle(v);
  }
  logFrame(status) {
    const m = /^LOG ([0-9a-f]*)$/.exec(status);
    if (!m || m[1].length % 2) return false;
    const bytes = new Uint8Array(m[1].length / 2);
    for (let i = 0; i < bytes.length; i++) bytes[i] = parseInt(m[1].slice(i * 2, i * 2 + 2), 16);
    this.emit(bytes);
    return true;
  }
  emitIdle(bytes) {
    this.idlePartial = concat(this.idlePartial, bytes);
    for (;;) {
      const i = this.idlePartial.indexOf(4);
      if (i < 0) { if (this.idlePartial.length) this.emit(this.idlePartial); this.idlePartial = new Uint8Array(0); return; }
      if (i) { this.emit(this.idlePartial.slice(0, i)); this.idlePartial = this.idlePartial.slice(i); }
      const end = this.idlePartial.indexOf(10);
      if (end < 0) return;
      const frame = this.idlePartial.slice(0, end + 1);
      const status = new TextDecoder().decode(frame.slice(1, -1)).replace(/\r$/, "");
      this.idlePartial = this.idlePartial.slice(end + 1);
      if (!this.logFrame(status)) this.emit(frame);
    }
  }
  emit(bytes) {
    const text = this.dec.decode(bytes, { stream: true });
    if (/C# REPL\./.test(text)) this.mode = "repl";   // the board was reset / started in the REPL
    if (text) this.onText(text.replace(/\x04/g, ""));
  }
  /* the link went away (or was reopened) since the running operation started */
  dead() { return !this.port || this.opEpoch !== this.epoch; }
  kick() { const w = this.wake; this.wake = null; if (w) w(); }
  waitData(ms) {
    return new Promise((res) => {
      let t = 0;
      this.wake = () => { clearTimeout(t); res(true); };
      if (ms > 0) t = setTimeout(() => { this.wake = null; res(false); }, ms);
    });
  }
  async write(data) {
    if (!this.writer) throw new Error("Not connected");
    await this.writer.write(typeof data === "string" ? enc.encode(data) : data);
  }
  /* run fn with the line to ourselves; calls are queued */
  op(fn) {
    this.pending++; this.onState();
    const run = async () => {
      if (!this.port) throw new Error("Not connected");
      this.inOp = true; this.opEpoch = this.epoch;
      if (this.idlePartial.length) { this.buf = concat(this.buf, this.idlePartial); this.idlePartial = new Uint8Array(0); }
      try { return await fn(); }
      finally {
        this.inOp = false;
        if (this.buf.length) { const b = this.buf; this.buf = new Uint8Array(0); this.emitIdle(b); }
      }
    };
    const p = this.chain.then(run, run).finally(() => { this.pending--; this.onState(); });
    this.chain = p.catch(() => {});
    return p;
  }
  /* output until the next status line. onOut streams output (bytes); idle = ms without data (0 = wait forever) */
  async status({ onOut = null, idle = 6000 } = {}) {
    let out = new Uint8Array(0);
    for (;;) {
      const i = this.buf.indexOf(4);
      if (i >= 0) {
        const j = this.buf.indexOf(10, i);
        if (j >= 0) {
          const pre = this.buf.slice(0, i);
          const st = new TextDecoder().decode(this.buf.slice(i + 1, j)).replace(/\r$/, "");
          this.buf = this.buf.slice(j + 1);
          if (onOut) { if (pre.length) onOut(pre); } else out = concat(out, pre);
          if (this.logFrame(st)) continue;
          return { status: st, out };
        }
      }
      if (onOut) { const k = i >= 0 ? i : this.buf.length; if (k) { onOut(this.buf.slice(0, k)); this.buf = this.buf.slice(k); } }
      if (this.dead()) throw new Error("Disconnected");
      if (!(await this.waitData(idle))) { this.mode = "unknown"; throw new TimeoutError("The device did not answer"); }
    }
  }
  /* Ctrl-C (stop a script / clear the line) + Ctrl-A (machine protocol), repeated
   * while the board is booting. Only a board sitting in the ROM bootloader
   * ("waiting for download") is reset - once - into the normal firmware. */
  async machine() {
    if (this.mode === "machine") return;
    let heard = new Uint8Array(0), didReset = false, booting = false;
    const t0 = Date.now(), rx0 = this.rx;
    for (let attempt = 0; ; attempt++) {
      if (this.dead()) break;
      await this.write(Uint8Array.of(3, 1));
      const end = Date.now() + (attempt < 2 ? 900 : 1300);
      for (;;) {
        const k = findSeq(this.buf, [4, 79, 75, 10], 0, true);
        if (k >= 0) {
          await sleep(30);                                 // a second OK may follow (Ctrl-C at the shell prompt is silent)
          const k2 = findSeq(this.buf, [4, 79, 75, 10], 0, true);
          const pre = new TextDecoder().decode(this.buf.slice(0, k2)).replace(/\x04[^\n]*\n/g, "");
          this.buf = this.buf.slice(k2 + 4);
          if (pre.replace(/\^C|> |\.\.\. |[\r\n ]/g, "").length) this.onText(pre);
          if (/Script aborted/.test(new TextDecoder().decode(heard) + pre))
            this.onNote("the script running on the board (e.g. /main.cs from boot) was stopped so Studio can talk to it - scheduled jobs keep running");
          this.mode = "machine";
          return;
        }
        const left = end - Date.now();
        if (left <= 0 || this.dead()) break;
        await this.waitData(left);
      }
      if (this.buf.length) {                               // show what the board says meanwhile (boot log…)
        const cut = this.buf.lastIndexOf(4) >= 0 ? this.buf.lastIndexOf(4) : this.buf.length;   // keep a half-received status
        const part = this.buf.slice(0, cut);
        this.buf = this.buf.slice(cut);
        if (part.length) { this.onText(new TextDecoder().decode(part).replace(/\x04/g, "")); heard = concat(heard, part); }
      }
      const text = new TextDecoder().decode(heard.slice(-4096));
      const rom = /waiting for download|\(DOWNLOAD|download mode/i.test(text);
      booting = booting || /ESP-ROM|rst:0x|boot:0x|I \(\d+\) |ets [A-Z][a-z]{2} /.test(text);
      if (rom && !didReset && this.port && Date.now() - this.lastAutoReset > 20000) {
        didReset = true; this.lastAutoReset = Date.now();
        this.onNote("the board is in its ROM bootloader (download mode): resetting it into the firmware");
        heard = new Uint8Array(0);
        await this.resetBoard();
        await sleep(600);
        if (this.dead()) throw new Error("The board restarted and its USB port went away - it will reconnect by itself.");
        continue;
      }
      /* give a booting board time (ROM + bootloader + LittleFS mount + MicroCS start) */
      const limit = booting || didReset ? 14000 : 5000;
      if (Date.now() - t0 > limit) break;
      if (attempt === 1 && !booting) this.onNote("waiting for MicroCS to answer…");
    }
    if (this.dead()) throw new Error("Disconnected");
    const got = this.rx - rx0;
    const said = new TextDecoder().decode(heard).replace(/\x04/g, "").trim();
    throw new Error(!got
      ? "No answer from the device (nothing was received). Check the port and baud rate, close other serial monitors (and the CLI), or press the board's RESET button - Studio keeps listening."
      : booting
        ? "The board booted (log above) but MicroCS did not answer on this port. If the firmware prints its console on another port (USB-Serial-JTAG vs. UART), connect that one; otherwise watch the log above for a crash."
        : `The device sent ${got} bytes, but no MicroCS answer${/[\uFFFD]/.test(said) ? " (garbled - wrong baud rate?)" : ""}. Is the MicroCS firmware running at this baud rate?`);
  }
  async cmd(line, opts = {}) {
    await this.machine();
    await this.write(line + "\n");
    return this.status(opts);
  }
  async check(line, opts) {
    const r = await this.cmd(line, opts);
    if (r.status !== "OK") throw new Error(r.status.replace(/^ERR /, ""));
    return r;
  }
  async put(path, data, onProgress, chunk = 1024, gap = 0) {
    await this.machine();
    await this.write(`put ${path} ${data.length} 1024\n`);   // ask for flow control (window of up to 1 KB)
    const r = await this.status();
    const win = /^READY (\d+)$/.exec(r.status);
    if (win) {                                  // the device acknowledges every window: nothing can overrun it
      const w = +win[1];
      for (let i = 0; i < data.length; i += w) {
        await this.write(data.subarray(i, Math.min(data.length, i + w)));
        if (onProgress) onProgress(Math.min(data.length, i + w), data.length);
        if (i + w < data.length) {
          const m = await this.status({ idle: 10000 });
          if (m.status !== "MORE") throw new Error(m.status.replace(/^ERR /, ""));
        }
      }
      const s = await this.status({ idle: 20000 });
      if (s.status !== "OK") throw new Error(s.status.replace(/^ERR /, ""));
      return;
    }
    if (r.status !== "READY") throw new Error(r.status.replace(/^ERR /, ""));
    for (let i = 0; i < data.length; i += chunk) {             // older firmware: stream, optionally paced
      await this.write(data.subarray(i, Math.min(data.length, i + chunk)));
      if (onProgress) onProgress(Math.min(data.length, i + chunk), data.length);
      if (gap) await sleep(gap);
    }
    const s = await this.status({ idle: 20000 });
    if (s.status !== "OK") throw new Error(s.status.replace(/^ERR /, ""));
  }
  async get(path, onProgress) {
    await this.machine();
    await this.write(`get ${path}\n`);
    const r = await this.status();
    if (!r.status.startsWith("DATA ")) throw new Error(r.status.replace(/^ERR /, ""));
    const n = parseInt(r.status.slice(5), 10);
    while (this.buf.length < n) {
      if (onProgress) onProgress(this.buf.length, n);
      if (this.dead()) throw new Error("Disconnected");
      if (!(await this.waitData(8000))) { this.mode = "unknown"; throw new TimeoutError("Download stalled"); }
    }
    const data = this.buf.slice(0, n);
    this.buf = this.buf.slice(n);
    const s = await this.status();
    if (s.status !== "OK") throw new Error(s.status.replace(/^ERR /, ""));
    return data;
  }
  async ls(dir) {
    const r = await this.check("ls " + dir);
    const items = [];
    for (const line of new TextDecoder().decode(r.out).split("\n")) {
      const m = /^([fd])\s+(\S+)\s(.+?)\r?$/.exec(line);
      if (m) items.push({ name: m[3], dir: m[1] === "d", size: m[1] === "d" ? null : +m[2] });
    }
    return items;
  }
  async repl() {
    if (this.mode === "repl") return;
    await this.machine();
    await this.write("repl\n");
    const r = await this.status();
    if (r.status !== "OK") throw new Error(r.status.replace(/^ERR /, ""));
    /* swallow the banner and the first prompt - the console shows its own */
    const end = Date.now() + 1500;
    for (;;) {
      const k = findSeq(this.buf, [62, 32]);
      if (k >= 0) { this.buf = this.buf.slice(k + 2); break; }
      const left = end - Date.now();
      if (left <= 0) { this.buf = new Uint8Array(0); break; }
      await this.waitData(left);
    }
    this.mode = "repl";
  }
  stop() { if (this.writer) return this.write(Uint8Array.of(3)).catch(() => {}); }
}

/* ================================================================ console renderer
 * A small terminal: \r, \n, \b, tabs and ANSI colours (ESP-IDF logs) */
class Term {
  constructor(el) {
    this.el = el; this.max = 5000; this.cells = []; this.col = 0; this.sgr = "";
    this.escBuf = null; this.lineEl = null; this.dirty = false; this.onLink = null;
    el.addEventListener("click", (e) => {
      const a = e.target.closest(".link");
      if (a && this.onLink) this.onLink(a.dataset.path, +a.dataset.line);
    });
  }
  get lineText() { return this.cells.map((c) => (c ? c.c : " ")).join(""); }
  write(text, cls = "") {
    for (const ch of text) {
      if (this.escBuf !== null) {
        this.escBuf += ch;
        if (this.escBuf.length === 1 && ch !== "[") { this.escBuf = null; continue; }
        if (/[@-~]/.test(ch) && this.escBuf.length > 1) { this.csi(this.escBuf.slice(1)); this.escBuf = null; }
        else if (this.escBuf.length > 24) this.escBuf = null;
        continue;
      }
      if (ch === "\x1b") { this.escBuf = ""; continue; }
      if (ch === "\n") { this.newline(); continue; }
      if (ch === "\r") { this.col = 0; continue; }
      if (ch === "\b") { if (this.col > 0) this.col--; continue; }
      if (ch === "\t") { do this.put(" ", cls); while (this.col % 8); continue; }
      if (ch < " " || ch === "\x7f") continue;
      this.put(ch, cls);
    }
    this.schedule();
  }
  put(c, cls) { this.cells[this.col++] = { c, k: cls || this.sgr }; }
  csi(s) {
    const cmd = s.slice(-1), args = s.slice(0, -1).split(";").map((x) => parseInt(x, 10) || 0);
    if (cmd === "m") {
      for (const a of args) {
        if (a === 0) this.sgr = "";
        else if (a === 1) this.sgr = (this.sgr + " bold").trim();
        else if ((a >= 30 && a <= 37) || (a >= 90 && a <= 97)) this.sgr = this.sgr.replace(/c\d\d/, "").trim() + " c" + (a >= 90 ? a - 60 : a);
      }
    } else if (cmd === "K") this.cells.length = this.col;
    else if (cmd === "D") this.col = Math.max(0, this.col - (args[0] || 1));
    else if (cmd === "C") this.col += args[0] || 1;
    else if (cmd === "J" && args[0] === 2) this.clear();
  }
  render(el) {
    let html = "", run = "", k = null;
    const flush = () => { if (run) html += k ? `<span class="${k}">${esc(run)}</span>` : esc(run); run = ""; };
    for (const c of this.cells) { const ck = c ? c.k : ""; if (ck !== k) { flush(); k = ck; } run += c ? c.c : " "; }
    flush();
    el.innerHTML = html;
  }
  newline() {
    if (!this.lineEl) this.lineEl = this.addLine();
    this.render(this.lineEl);
    this.linkify(this.lineEl);
    this.lineEl = null; this.cells = []; this.col = 0;
    while (this.el.childElementCount > this.max) this.el.firstElementChild.remove();
    this.dirty = true;
  }
  addLine() { const d = document.createElement("div"); d.className = "l"; this.el.appendChild(d); return d; }
  schedule() {
    if (this.raf) return;
    this.raf = requestAnimationFrame(() => {
      this.raf = 0;
      const stick = this.el.scrollHeight - this.el.scrollTop - this.el.clientHeight < 40;
      if (this.cells.length || this.col) { if (!this.lineEl) this.lineEl = this.addLine(); this.render(this.lineEl); }
      if (stick || this.dirty) this.el.scrollTop = this.el.scrollHeight;
      this.dirty = false;
    });
  }
  /* "file.cs(3,5): error ..." and "... in /file.cs:line 3" open the file at that line */
  linkify(el) {
    const t = el.textContent;
    const m = /(\/[^\s():]+?\.cs)\((\d+),\d+\)/.exec(t) || /in (\/[^\s:]+?\.cs):line (\d+)/.exec(t);
    if (m && !m[1].startsWith("/.studio")) { el.classList.add("link"); el.dataset.path = m[1]; el.dataset.line = m[2]; el.title = "Open " + m[1] + " at line " + m[2]; }
    else if (m) { el.classList.add("link"); el.dataset.path = ""; el.dataset.line = m[2]; }
  }
  line(text, cls) { if (this.cells.length) this.newline(); this.write(text + "\n", cls); }
  clear() { this.el.innerHTML = ""; this.cells = []; this.col = 0; this.lineEl = null; }
}

/* ================================================================ C# highlighting (Visual Studio classification) */
const KEYWORDS = new Set(("abstract as base bool break byte case catch char checked class const continue decimal default delegate do double else enum " +
  "event explicit extern false finally fixed float for foreach goto if implicit in int interface internal is lock long namespace new null object " +
  "operator out override params private protected public readonly ref return sbyte sealed short sizeof stackalloc static string struct switch this " +
  "throw true try typeof uint ulong unchecked unsafe ushort using virtual void volatile while var dynamic async await get set value yield record " +
  "init when where nameof and or not with partial global").split(" "));
/* Visual Studio paints flow-control keywords in a separate colour */
const CONTROL = new Set("if else switch case default for foreach while do break continue return throw try catch finally goto yield await".split(" "));
const KNOWN_TYPES = new Set(("Exception IOException TimeoutException NotSupportedException ArgumentException ArgumentOutOfRangeException " +
  "ArgumentNullException InvalidOperationException IndexOutOfRangeException KeyNotFoundException FormatException DivideByZeroException " +
  "NullReferenceException NotImplementedException OverflowException StackOverflowException MissingMemberException IDisposable IEnumerable " +
  "IComparable Object String Int32 Double Boolean Char Byte System Flags").split(" "));
const TOKEN_SRC = /(\/\/[^\n]*)|(\/\*[\s\S]*?(?:\*\/|$))|(\$@"|@\$"|@"|\$"|")|('(?:[^'\\\n]|\\.){0,8}'?)|(\b0[xX][0-9a-fA-F_]+[uUlL]*|\b0[bB][01_]+[uUlL]*|\b\d[\d_]*(?:\.\d+)?(?:[eE][+-]?\d+)?[fFdDmMuUlL]*|\.\d+(?:[eE][+-]?\d+)?[fFdDmM]?)|(^[ \t]*#[a-z]+[^\n]*)|(@?[A-Za-z_][A-Za-z0-9_]*)|([{}()[\]\]])|([-+*/%=<>!&|^~?:]+)/gm;
let API = window.MCS_API || {};
const isType = (t) => !!API[t] || KNOWN_TYPES.has(t);
const span = (cls, t) => `<span class="t-${cls}">${esc(t)}</span>`;
/* Balanced strings / interpolation cannot be tokenized with a quote-only regex:
 * a hole in $@"...{x ? "on" : "off"}..." contains its own quotes. */
function stringEnd(src, start, nesting = 0) {
  const prefix = /^(\$@"|@\$"|@"|\$"|")/.exec(src.slice(start));
  if (!prefix) return start;
  const verbatim = prefix[0].includes("@"), interp = prefix[0].includes("$");
  let i = start + prefix[0].length;
  while (i < src.length) {
    const c = src[i];
    if (!verbatim && (c === "\n" || c === "\r")) return i;
    if (!verbatim && c === "\\") { i += Math.min(2, src.length - i); continue; }
    if (c === '"') {
      if (verbatim && src[i + 1] === '"') { i += 2; continue; }
      return i + 1;
    }
    if (interp && c === "{") {
      if (src[i + 1] === "{") { i += 2; continue; }
      if (nesting >= 32) return src.length;
      i = holeEnd(src, i, nesting + 1).end; continue;
    }
    i++;
  }
  return i;
}
function holeEnd(src, start, nesting = 0) {
  let depth = 1, i = start + 1;
  while (i < src.length) {
    if (src.startsWith("//", i)) { const e = src.indexOf("\n", i + 2); i = e < 0 ? src.length : e + 1; continue; }
    if (src.startsWith("/*", i)) { const e = src.indexOf("*/", i + 2); i = e < 0 ? src.length : e + 2; continue; }
    const e = stringEnd(src, i, nesting);
    if (e > i) { i = e; continue; }
    if (src[i] === "'") {
      i++;
      while (i < src.length && src[i] !== "'") { if (src[i] === "\\") i++; i++; }
      if (i < src.length) i++;
      continue;
    }
    if (src[i] === "{") depth++;
    else if (src[i] === "}" && --depth === 0) return { end: i + 1, closed: true };
    i++;
  }
  return { end: i, closed: false };
}
/* string literal: escapes and interpolation holes */
function hlString(t, symbols) {
  const verbatim = /^(\$@|@\$|@)/.test(t), interp = t[0] === "$" || t[1] === "$";
  let out = "", buf = "", i = 0;
  const flush = () => { if (buf) { out += span("str", buf); buf = ""; } };
  while (i < t.length) {
    const c = t[i];
    if (!verbatim && c === "\\" && i + 1 < t.length) {
      const m = /^\\(u[0-9a-fA-F]{4}|x[0-9a-fA-F]{1,4}|.)/.exec(t.slice(i));
      flush(); out += span("esc", m[0]); i += m[0].length; continue;
    }
    if (interp && c === "{") {
      if (t[i + 1] === "{") { flush(); out += span("esc", "{{"); i += 2; continue; }
      const hole = holeEnd(t, i);
      const j = hole.end;
      flush();
      const inner = t.slice(i + 1, hole.closed ? j - 1 : j);
      const fm = /(,\s*-?\d+)?(:(?:[A-Za-z]{1,2}\d*|[#0.,%]+))?$/.exec(inner);     // {value,alignment:format}
      const cut = fm && fm[0] && fm.index > 0 ? fm.index : inner.length;
      out += span("br", "{") + highlight(inner.slice(0, cut), symbols) + (fm && fm[1] && cut < inner.length ? highlight(fm[1], symbols) : "") +
        (fm && fm[2] && cut < inner.length ? span("str", fm[2]) : "") + (hole.closed ? span("br", "}") : "");
      i = j; continue;
    }
    if (interp && c === "}" && t[i + 1] === "}") { flush(); out += span("esc", "}}"); i += 2; continue; }
    buf += c; i++;
  }
  flush();
  return out;
}
/* Token-derived symbols avoid casing guesses: `int Count` and `this.Count`
 * are identifiers, not classes. Strings/comments cannot declare fake types.
 * This is lexical classification, not a complete C# semantic compiler. */
function highlightSymbols(src) {
  const re = new RegExp(TOKEN_SRC.source, "gm");
  let m, last = 0, clean = "";
  while ((m = re.exec(src))) {
    clean += src.slice(last, m.index);
    if (m[3]) re.lastIndex = stringEnd(src, m.index);
    const text = src.slice(m.index, re.lastIndex);
    if (m[1] || m[2] || m[3] || m[4] || m[6]) clean += " ".repeat(text.length);
    else clean += text;
    last = re.lastIndex;
  }
  clean += src.slice(last);
  const types = new Set(), variables = new Set();
  for (const x of clean.matchAll(/\b(?:class|struct|interface|enum|record|new)\s+([A-Za-z_]\w*)/g)) types.add(x[1]);
  const primitive = /^(?:bool|byte|char|decimal|double|float|int|long|object|sbyte|short|string|uint|ulong|ushort|var|dynamic)$/;
  // Include explicit types, generic/array/nullable types and additional declarators.
  const declarations = /\b(@?[A-Za-z_]\w*)(?:\s*<[^;{}()=]*>)?(?:\s*\[\s*\])*(?:\s*\?)?\s+(@?[A-Za-z_]\w*)\s*(?=[=;,):{]|in\b|$)/g;
  for (const x of clean.matchAll(declarations)) {
    const type = x[1], name = x[2].replace(/^@/, "");
    if (KEYWORDS.has(type) && !primitive.test(type)) continue;
    variables.add(name);
    if (!primitive.test(type)) types.add(type);
    // int A = 1, B = 2; (not method arguments or generic lists)
    const tail = clean.slice(x.index + x[0].length).split(/[;{}\n]/, 1)[0];
    if (/^\s*(?:=|,)/.test(tail)) for (const more of tail.matchAll(/,\s*(@?[A-Za-z_]\w*)\s*(?==|,|$)/g)) variables.add(more[1].replace(/^@/, ""));
  }
  return { types, variables };
}
function highlight(src, symbols = highlightSymbols(src)) {
  const re = new RegExp(TOKEN_SRC.source, "gm");
  let html = "", last = 0, m, prevSig = "";
  while ((m = re.exec(src))) {
    if (m.index > last) { const gap = src.slice(last, m.index); html += esc(gap); if (gap.trim()) prevSig = gap.trim().slice(-1); }
    const t = m[0];
    let cls = null;
    if (m[1] || m[2]) cls = "com";
    else if (m[3]) {
      re.lastIndex = stringEnd(src, m.index);
      html += hlString(src.slice(m.index, re.lastIndex), symbols);
      last = re.lastIndex; prevSig = '"'; continue;
    }
    else if (m[4]) { html += t.length > 3 && t[1] === "\\" ? span("str", "'") + span("esc", t.slice(1, -1)) + span("str", "'") : span("str", t); last = re.lastIndex; prevSig = "'"; continue; }
    else if (m[5]) cls = "num";
    else if (m[6]) cls = "pp";
    else if (m[7]) {
      const id = t[0] === "@" ? t.slice(1) : t;
      const after = src.slice(re.lastIndex, re.lastIndex + 40);
      const dot = prevSig === ".";
      const knownType = isType(id) || symbols.types.has(id);
      const typeContext = /^(new|class|struct|interface|enum|record|typeof|as|is)$/.test(prevSig) ||
        (!dot && /^\s*(?:<[^;{}()=]*>)?(?:\s*\[\s*\])*(?:\s*\?)?\s+@?[A-Za-z_]\w*\s*(?:[=;,({)]|$)/.test(after));
      if (KEYWORDS.has(id) && t[0] !== "@") cls = CONTROL.has(id) ? "ctl" : "kw";
      else if (typeContext && (!dot || prevSig === "new")) cls = "ty";
      else if (/^\s*\(/.test(after)) cls = knownType && !dot && !symbols.variables.has(id) ? "ty" : "fn";
      else if (/^\s*<[^;{}()=]*>\s*\(/.test(after)) cls = "fn";
      else if (dot) cls = "loc"; // fields/properties use the same identifier color as declarations
      else if (knownType && !symbols.variables.has(id)) cls = "ty";
      else cls = "loc";
      if (cls === "ty" && /^I[A-Z][a-z]/.test(id)) cls = "if";
      prevSig = t;
    } else if (m[8]) cls = "br";
    else if (m[9]) cls = "op";
    if (!m[7]) prevSig = m[1] || m[2] ? prevSig : t;
    html += cls ? span(cls, t) : esc(t);
    last = re.lastIndex;
  }
  html += esc(src.slice(last));
  return html;
}
/* plain text files (.cfg, .txt, .csv...): # and // comments only */
function highlightPlain(src) {
  return src.split("\n").map((l) => /^\s*(#|\/\/)/.test(l) ? span("com", l) : esc(l)).join("\n");
}

/* ================================================================ editor */
/* signature rendering for completion, parameter info and hover (VS colours) */
function typeHtml(t) {
  if (!t) return "";
  return esc(t).replace(/\b([A-Za-z_]\w*)\b/g, (x) => (KEYWORDS.has(x) || x === "var" ? `<span class="t-kw">${x}</span>` : /^[A-Z]/.test(x) && x.length > 1 ? `<span class="t-ty">${x}</span>` : /^[TKVRAU]$/.test(x) ? `<span class="t-if">${x}</span>` : x));
}
function sigHtml(m, owner, active, recvType) {
  if (!m) return "";
  const ps = (m.params || []).map((p, i) => {
    const h = `${typeHtml(Lang.bindRet(p.type, recvType))} <span class="t-loc">${esc(p.name)}</span>${p.def ? " = " + esc(p.def) : ""}`;
    return i === active ? `<b class="act">${h}</b>` : h;
  });
  const own = owner ? `<span class="t-ty">${esc(String(owner).replace("Array_i", "T[]"))}</span>.` : "";
  if (m.kind === "ctor") return `<span class="t-kw">new</span> <span class="t-ty">${esc(owner || m.cls)}</span>(${ps.join(", ")})`;
  if (m.kind === "m") return `${m.ret ? typeHtml(Lang.bindRet(m.ret, recvType)) + " " : ""}${own}<span class="t-fn">${esc(m.name)}</span>(${m.params ? ps.join(", ") : "…"})`;
  if (m.kind === "c") return `<span class="t-kw">const</span> ${typeHtml(m.ret)} ${own}${esc(m.name)}`;
  return `${typeHtml(Lang.bindRet(m.ret, recvType))} ${own}${esc(m.name)} <span class="dim">{ get; }</span>`;
}
/* extra hints for well-known parameters */
function paramHint(m, p) {
  const n = p.name;
  if (n === "mode" && m.cls === "GPIO" || n === "mode" && m.cls === "Pin") return ` - <span class="dim">GPIO.Input, Output, InputPullUp, InputPullDown, OpenDrain, Analog</span>`;
  if (n === "edge") return ` - <span class="dim">GPIO.Rising, Falling, Both</span>`;
  if (n === "parity") return ` - <span class="dim">UART.ParityNone, ParityOdd, ParityEven</span>`;
  if (n === "direction") return ` - <span class="dim">I2S.Transmit, Receive, Duplex</span>`;
  if (n === "pin" || n === "csPin") return ` - <span class="dim">number or name: 13, "GPIO21", "PA5", "LED"</span>`;
  if (n === "duty") return ` - <span class="dim">0.0 … 1.0</span>`;
  if (n === "addr" || n === "address" && m.cls !== "QSPI") return ` - <span class="dim">7-bit, e.g. 0x3C</span>`;
  if (/Us$/.test(n)) return ` - <span class="dim">microseconds</span>`;
  if (/Ms$|^ms$/.test(n)) return ` - <span class="dim">milliseconds</span>`;
  return "";
}
class Editor {
  constructor() {
    this.ta = $("ta"); this.hl = $("hl"); this.gutter = $("gutterIn"); this.cur = $("curline"); this.errEl = $("errline");
    this.box = $("complete"); this.tab = null; this.lines = 0; this.errLine = 0;
    this.items = []; this.sel = 0; this.ctx = null;
    this.onChange = () => {}; this.onCursor = () => {};
    const ta = this.ta;
    ta.addEventListener("input", (e) => {
      this.refresh(); this.onChange();
      this.autoFormat(e);
      const ch = e.data || "";
      if (e.inputType === "insertText" && /[\w.]/.test(ch)) this.suggest(false);
      else if (e.inputType === "insertText" && ch === " " && /\b(new|using)\s$/.test(ta.value.slice(Math.max(0, ta.selectionStart - 7), ta.selectionStart))) this.suggest(true);
      else this.hideComplete();
      if (/^insert(Text|ReplacementText)?$/.test(e.inputType) && /^[(,]/.test(ch)) this.sigUpdate(true);
      else if (this.sig) this.sigUpdate(false);
    });
    ta.addEventListener("scroll", () => this.syncScroll());
    ta.addEventListener("keydown", (e) => this.key(e));
    ta.addEventListener("blur", () => setTimeout(() => { if (document.activeElement !== ta) { this.hideComplete(); this.sigHide(); } }, 150));
    for (const ev of ["click", "keyup", "select"]) ta.addEventListener(ev, () => this.cursorMoved());
    ta.addEventListener("click", () => { if (this.sig) this.sigUpdate(false); });
    ta.addEventListener("keyup", (e) => { if (this.sig && /^Arrow(Left|Right)$|^Home$|^End$/.test(e.key)) this.sigUpdate(false); });
    /* hover tooltips */
    this.tip = document.createElement("div"); this.tip.className = "hovertip"; $("code").appendChild(this.tip);
    this.sigEl = document.createElement("div"); this.sigEl.className = "sighelp"; $("code").appendChild(this.sigEl);
    this.docEl = document.createElement("div"); this.docEl.className = "cdoc"; $("code").appendChild(this.docEl);
    this.marks = $("marks");
    this.sigEl.addEventListener("mousedown", (e) => { e.preventDefault(); if (e.target.closest("[data-close]")) { this.sigHide(); return; } const a = e.target.closest("[data-d]"); if (a && this.sig) { this.sig.ov = (this.sig.ov + +a.dataset.d + this.sig.list.length) % this.sig.list.length; this.sig.pinned = true; this.sigDraw(); } });
    ta.addEventListener("mousemove", (e) => this.hoverMove(e));
    ta.addEventListener("mouseleave", () => this.hoverHide());
    ta.addEventListener("mousedown", () => { this.hoverHide(); this.sigHide(); });
    document.addEventListener("pointerdown", e => {
      if (!this.sigEl.contains(e.target)) this.sigHide();
      if (!this.box.contains(e.target)) this.hideComplete();
      if (!this.tip.contains(e.target)) this.hoverHide();
    }, true);
    document.addEventListener("keydown", e => { if (e.key === "Escape") { this.sigHide(); this.hoverHide(); this.hideComplete(); } }, true);
    addEventListener("blur", () => { this.sigHide(); this.hoverHide(); this.hideComplete(); });
    document.addEventListener("visibilitychange", () => { if (document.hidden) { this.sigHide(); this.hoverHide(); this.hideComplete(); } });
    this.box.addEventListener("mousedown", (e) => { const d = e.target.closest("div[data-i]"); if (d) { e.preventDefault(); this.sel = +d.dataset.i; this.accept(); } });
    new ResizeObserver(() => this.syncScroll()).observe(ta);
    this.measure();
  }
  measure() {
    const s = document.createElement("span");
    s.style.cssText = "position:absolute;visibility:hidden;white-space:pre;font:var(--fs)/var(--lh) var(--mono)";
    s.textContent = "x".repeat(100);
    document.body.appendChild(s);
    this.cw = s.getBoundingClientRect().width / 100;
    this.lh = parseFloat(getComputedStyle(document.documentElement).getPropertyValue("--lh")) || 19;
    s.remove();
  }
  open(tab) {
    if (this.tab) this.stash();
    this.tab = tab;
    this.hideComplete(); this.sigHide(); this.hoverHide();
    this.setError(0);
    this.ta.value = tab.text;
    this.ta.readOnly = !!tab.readOnly;
    this.refresh(true);
    // Claim focus now, not in a later frame that could steal a console/dialog
    // edit started after tab activation. Stale tab callbacks must not restore
    // another tab's caret either.
    this.ta.focus({ preventScroll: true });
    requestAnimationFrame(() => {
      if (this.tab !== tab || document.activeElement !== this.ta) return;
      this.ta.setSelectionRange(tab.sel?.[0] || 0, tab.sel?.[1] || 0);
      this.ta.scrollTop = tab.scroll?.[0] || 0; this.ta.scrollLeft = tab.scroll?.[1] || 0;
      this.syncScroll(); this.cursorMoved();
    });
  }
  stash() {
    if (!this.tab) return;
    this.tab.text = this.ta.value;
    this.tab.sel = [this.ta.selectionStart, this.ta.selectionEnd];
    this.tab.scroll = [this.ta.scrollTop, this.ta.scrollLeft];
  }
  get value() { return this.ta.value; }
  refresh(force) {
    const v = this.ta.value;
    if (this.tab) this.tab.text = v;
    if (this.raf && !force) return;
    const draw = () => {
      this.raf = 0;
      const val = this.ta.value;
      const nm = this.tab ? (this.tab.path || this.tab.name || "") : "";
      this.hl.innerHTML = (!nm || /\.cs$/i.test(nm) ? highlight(val) : highlightPlain(val)) + "\n";
      const n = val.split("\n").length;
      if (n !== this.lines || force) { this.lines = n; this.drawGutter(); }
      if (this.find?.open) this.findCompute(false);
      this.cursorMoved();
    };
    if (force) draw(); else this.raf = requestAnimationFrame(draw);
  }
  drawGutter() {
    let h = "";
    for (let i = 1; i <= this.lines; i++) h += `<div${i === this.errLine ? ' class="errl"' : ""}>${i}</div>`;
    this.gutter.innerHTML = h;
    this.curGut = null;
  }
  syncScroll() {
    const t = this.ta.scrollTop, l = this.ta.scrollLeft;
    this.hl.style.transform = `translate(${-l}px,${-t}px)`;
    if (this.marks) this.marks.style.transform = `translate(${-l}px,${-t}px)`;
    this.hoverHide();
    if (this.sig) this.sigPlace();
    this.gutter.style.transform = `translateY(${-t}px)`;
    this.placeLine(this.cur, this.curRow || 0);
    if (this.errLine) this.placeLine(this.errEl, this.errLine - 1);
    if (this.box.style.display === "block") this.placeBox();
  }
  placeLine(el, row) { el.style.transform = `translateY(${6 + row * this.lh - this.ta.scrollTop}px)`; }
  caret() {
    const p = this.ta.selectionStart, v = this.ta.value;
    const before = v.slice(0, p), row = before.split("\n").length - 1, col = p - before.lastIndexOf("\n") - 1;
    return { row, col, p };
  }
  cursorMoved() {
    const { row, col } = this.caret();
    this.curRow = row;
    this.placeLine(this.cur, row);
    const g = this.gutter.children[row];
    if (this.curGut !== g) { this.curGut?.classList.remove("cur"); g?.classList.add("cur"); this.curGut = g; }
    this.onCursor(row + 1, col + 1);
    this.drawMarks();
    if (this.sig) this.sigUpdate(false);
  }
  /* ---- overlay marks: find matches + matching bracket */
  blanked() { const v = this.ta.value; if (this._bv !== v) { this._bv = v; this._b = Lang.blank(v); } return this._b; }
  matchBracket(p) {
    const b = this.blanked(), pairs = { "(": ")", "[": "]", "{": "}" }, back = { ")": "(", "]": "[", "}": "{" };
    for (const at of [p - 1, p]) {
      const c = b[at];
      if (pairs[c]) { let d = 0; for (let i = at; i < b.length; i++) { if (b[i] === c) d++; else if (b[i] === pairs[c] && --d === 0) return [at, i]; } return [at, -1]; }
      if (back[c]) { let d = 0; for (let i = at; i >= 0; i--) { if (b[i] === c) d++; else if (b[i] === back[c] && --d === 0) return [i, at]; } return [-1, at]; }
    }
    return null;
  }
  posOf(off) {
    const v = this.ta.value, ls = v.lastIndexOf("\n", off - 1) + 1;
    if (this._lsv !== v) { this._lsv = v; this._ls = [0]; for (let i = v.indexOf("\n"); i >= 0; i = v.indexOf("\n", i + 1)) this._ls.push(i + 1); }
    let lo = 0, hi = this._ls.length - 1;                 // binary search: the row of `off`
    while (lo < hi) { const mid = (lo + hi + 1) >> 1; if (this._ls[mid] <= off) lo = mid; else hi = mid - 1; }
    const row = lo;
    let col = 0; for (let i = ls; i < off; i++) col = v[i] === "\t" ? col + 4 - (col % 4) : col + 1;
    return { row, col };
  }
  drawMarks() {
    if (!this.marks) return;
    let h = "";
    const box = (a, b, cls) => {
      const pa = this.posOf(a), w = Math.max(1, (b - a)) * this.cw;
      h += `<div class="${cls}" style="left:${12 + pa.col * this.cw}px;top:${6 + pa.row * this.lh}px;width:${w}px;height:${this.lh}px"></div>`;
    };
    const f = this.find;
    if (f && f.open && f.matches.length) {
      const top = this.ta.scrollTop, bot = top + this.ta.clientHeight;
      let n = 0;
      for (const [a, b] of f.matches) {
        const r = this.posOf(a).row * this.lh;
        if (r < top - this.lh || r > bot) continue;
        box(a, b, "fm" + (a === f.cur ? " cur" : ""));
        if (++n > 400) break;
      }
    }
    const p = this.ta.selectionStart;
    if (p === this.ta.selectionEnd && document.activeElement === this.ta) {
      const m = this.matchBracket(p);
      if (m) { if (m[0] >= 0) box(m[0], m[0] + 1, m[1] >= 0 ? "bm" : "bm bad"); if (m[1] >= 0) box(m[1], m[1] + 1, m[0] >= 0 ? "bm" : "bm bad"); }
    }
    this.marks.innerHTML = h;
  }
  setError(line) {
    this.errLine = line;
    this.errEl.style.display = line ? "block" : "none";
    this.drawGutter();
    if (line) this.placeLine(this.errEl, line - 1);
  }
  gotoLine(line) {
    const v = this.ta.value; let p = 0;
    for (let i = 1; i < line && p >= 0; i++) p = v.indexOf("\n", p) + 1;
    if (p < 0) p = v.length;
    const e = v.indexOf("\n", p);
    this.ta.focus();
    this.ta.setSelectionRange(p, e < 0 ? v.length : e);
    const top = (line - 1) * this.lh - this.ta.clientHeight / 3;
    this.ta.scrollTop = Math.max(0, top);
    this.cursorMoved();
  }
  /* insert keeping the browser's undo history */
  insert(text, selStart, selEnd) {
    const ta = this.ta;
    if (selStart != null) ta.setSelectionRange(selStart, selEnd);
    const previous = this.programmaticEdit; this.programmaticEdit = true;
    try {
      /* execCommand follows the browser's focused selection, not necessarily the
       * textarea range set above. Toolbar actions run while a button has focus,
       * so using it there could insert a formatted document at the old caret. */
      if (document.activeElement !== ta || !document.execCommand("insertText", false, text))
        ta.setRangeText(text, ta.selectionStart, ta.selectionEnd, "end");
    }
    finally { this.programmaticEdit = previous; }
    this.refresh();
  }
  lineRange() {
    const v = this.ta.value, s = this.ta.selectionStart, e = this.ta.selectionEnd;
    const a = v.lastIndexOf("\n", s - 1) + 1;
    let b = v.indexOf("\n", e > s && v[e - 1] === "\n" ? e - 1 : e); if (b < 0) b = v.length;
    return [a, b];
  }
  key(e) {
    const ta = this.ta, v = ta.value, s = ta.selectionStart, en = ta.selectionEnd;
    const mod = e.ctrlKey || e.metaKey;
    if (this.box.style.display === "block") {
      if (e.key === "ArrowDown") { e.preventDefault(); this.sel = (this.sel + 1) % this.items.length; this.drawBox(); return; }
      if (e.key === "ArrowUp") { e.preventDefault(); this.sel = (this.sel - 1 + this.items.length) % this.items.length; this.drawBox(); return; }
      if (e.key === "Enter" || e.key === "Tab") { e.preventDefault(); this.accept(); return; }
      if (e.key === "Escape") { e.preventDefault(); this.hideComplete(); return; }
      if (e.key === "PageDown" || e.key === "PageUp") { e.preventDefault(); this.sel = Math.max(0, Math.min(this.items.length - 1, this.sel + (e.key === "PageDown" ? 9 : -9))); this.drawBox(); return; }
    }
    if (this.sig) {
      if (e.key === "Escape") { e.preventDefault(); this.sigHide(); return; }
      if ((e.key === "ArrowDown" || e.key === "ArrowUp") && this.sig.list.length > 1 && !e.altKey && !e.shiftKey) {
        e.preventDefault(); this.sig.ov = (this.sig.ov + (e.key === "ArrowDown" ? 1 : -1) + this.sig.list.length) % this.sig.list.length; this.sig.pinned = true; this.sigDraw(); return;
      }
    }
    if (e.key === "Escape" && this.find?.open && !mod) { e.preventDefault(); this.onFindClose?.(); return; }
    if (mod && e.shiftKey && e.key === " ") { e.preventDefault(); this.sigUpdate(true); return; }
    if (mod && (e.key === "]" || e.code === "BracketRight")) { e.preventDefault(); const m = this.matchBracket(s); if (m && m[0] >= 0 && m[1] >= 0) { const to = s === m[0] || s === m[0] + 1 ? m[1] : m[0]; ta.setSelectionRange(to, to); this.cursorMoved(); } return; }
    if (ta.readOnly) return;
    if (e.altKey && !mod && (e.key === "ArrowUp" || e.key === "ArrowDown")) { e.preventDefault(); if (e.shiftKey) this.copyLines(e.key === "ArrowDown"); else this.moveLines(e.key === "ArrowUp" ? -1 : 1); return; }
    if (mod && e.shiftKey && (e.key === "K" || e.key === "k" || e.key === "L" || e.key === "l")) { e.preventDefault(); this.deleteLines(); return; }
    if (e.altKey && e.shiftKey && (e.key === "F" || e.key === "f")) { e.preventDefault(); this.formatDocument(); return; }
    if (mod && e.key === " ") { e.preventDefault(); this.suggest(true); return; }
    if (mod && e.key === "/") { e.preventDefault(); this.toggleComment(); return; }
    if (mod && (e.key === "d" || e.key === "D") && !e.shiftKey) {
      e.preventDefault(); const [a, b] = this.lineRange(); const t = v.slice(a, b);
      this.insert("\n" + t, b, b); ta.setSelectionRange(s + t.length + 1, en + t.length + 1); return;
    }
    if (e.key === "Tab") {
      e.preventDefault();
      if (s !== en && v.slice(s, en).includes("\n") || e.shiftKey) {
        const [a, b] = this.lineRange();
        const lines = v.slice(a, b).split("\n");
        const out = lines.map((l) => (e.shiftKey ? l.replace(/^( {1,4}|\t)/, "") : "    " + l)).join("\n");
        this.insert(out, a, b);
        ta.setSelectionRange(a, a + out.length);
      } else {
        const col = s - v.lastIndexOf("\n", s - 1) - 1;
        this.insert(" ".repeat(4 - (col % 4)));
      }
      return;
    }
    if (e.key === "Enter" && !mod && !e.altKey) {
      e.preventDefault();
      const ls = v.lastIndexOf("\n", s - 1) + 1;
      const ind = /^[ \t]*/.exec(v.slice(ls, s))[0];
      const prev = v.slice(ls, s).trimEnd(), next = v[en];
      const open = /[{([]$/.test(prev);
      if (open && "})]".includes(next || "x")) {
        this.insert("\n" + ind + "    " + "\n" + ind);
        const c = s + 1 + ind.length + 4; ta.setSelectionRange(c, c);
      } else this.insert("\n" + ind + (open ? "    " : ""));
      return;
    }
    if (e.key === "}" && s === en) {
      const ls = v.lastIndexOf("\n", s - 1) + 1;
      if (/^[ \t]+$/.test(v.slice(ls, s)) && v[s] !== "}") {
        e.preventDefault();
        const ind = v.slice(ls, s);
        this.insert(ind.slice(0, Math.max(0, ind.length - 4)) + "}", ls, s); return;
      }
    }
    const pairs = { "(": ")", "[": "]", "{": "}", '"': '"', "'": "'" };
    if (!mod && pairs[e.key]) {
      if (s !== en && e.key !== "'") { e.preventDefault(); const sel = v.slice(s, en); this.insert(e.key + sel + pairs[e.key]); ta.setSelectionRange(s + 1, s + 1 + sel.length); return; }
      const nx = v[s] || "", pv = v[s - 1] || "";
      if ((e.key === '"' || e.key === "'") && nx === e.key) { e.preventDefault(); ta.setSelectionRange(s + 1, s + 1); return; }
      if (e.key === "'" ) return;
      if (e.key === '"' && (/\w/.test(pv) || this.inString(s))) return;
      if (/^[\s)\]};,.]?$/.test(nx)) { e.preventDefault(); this.insert(e.key + pairs[e.key]); ta.setSelectionRange(s + 1, s + 1); if (e.key === "(") this.sigUpdate(true); return; }
    }
    if (!mod && ")]}".includes(e.key) && e.key.length === 1 && s === en && v[s] === e.key) { e.preventDefault(); ta.setSelectionRange(s + 1, s + 1); return; }
    if (e.key === "Backspace" && s === en && s > 0) {
      const a = v[s - 1], b = v[s];
      if (pairs[a] && pairs[a] === b) { e.preventDefault(); this.insert("", s - 1, s + 1); return; }
      const ls = v.lastIndexOf("\n", s - 1) + 1, before = v.slice(ls, s);
      if (before.length >= 4 && /^ +$/.test(before)) { e.preventDefault(); this.insert("", s - (before.length % 4 || 4), s); return; }
    }
  }
  moveLines(dir) {
    const ta = this.ta, v = ta.value, s = ta.selectionStart, en = ta.selectionEnd;
    const [a, b] = this.lineRange();
    if (dir < 0 && a === 0 || dir > 0 && b >= v.length) return;
    const block = v.slice(a, b);
    if (dir < 0) {
      const pa = v.lastIndexOf("\n", a - 2) + 1, prev = v.slice(pa, a - 1);
      this.insert(block + "\n" + prev, pa, b);
      ta.setSelectionRange(s - prev.length - 1, en - prev.length - 1);
    } else {
      let nb = v.indexOf("\n", b + 1); if (nb < 0) nb = v.length;
      const next = v.slice(b + 1, nb);
      this.insert(next + "\n" + block, a, nb);
      ta.setSelectionRange(s + next.length + 1, en + next.length + 1);
    }
    this.cursorMoved();
  }
  copyLines(down) {
    const ta = this.ta, v = ta.value, s = ta.selectionStart, en = ta.selectionEnd, [a, b] = this.lineRange(), t = v.slice(a, b);
    this.insert("\n" + t, b, b);
    if (down) ta.setSelectionRange(s + t.length + 1, en + t.length + 1); else ta.setSelectionRange(s, en);
  }
  deleteLines() {
    const ta = this.ta, v = ta.value, [a, b] = this.lineRange();
    const from = b < v.length ? a : Math.max(0, a - 1), to = b < v.length ? b + 1 : b;
    this.insert("", from, to);
    ta.setSelectionRange(Math.min(from, ta.value.length), Math.min(from, ta.value.length));
  }
  /* re-indent by braces / parentheses (4 spaces), trim trailing white space */
  formatDocument(quiet = false) {
    if (!this.tab || this.ta.readOnly || this.tab.binary || !/\.cs$/i.test(this.tab.path || this.tab.name || "")) return;
    const ta = this.ta, v = ta.value, start = ta.selectionStart, end = ta.selectionEnd;
    const out = Editor.format(v, { reflow: true });
    if (out === v) { if (!quiet) toast("Already formatted"); return; }
    this.formatting = true;
    try { this.insert(out, 0, v.length); ta.setSelectionRange(StudioFormat.mapOffset(v, out, start), StudioFormat.mapOffset(v, out, end)); }
    finally { this.formatting = false; }
    this.refresh(); this.onChange(); this.cursorMoved();
  }
  static format(src, options = { reflow: true }) { return StudioFormat.format(src, options); }
  autoFormat(e) {
    if (this.formatting || this.programmaticEdit || e.isComposing || this.ta.readOnly || !store.get("formatOnType", true) || !/\.cs$/i.test(this.tab?.path || this.tab?.name || "")) return;
    const pasted = e.inputType === "insertFromPaste";
    if (!pasted && !(e.inputType === "insertText" && /^[;}]$/.test(e.data || ""))) return;
    const ta = this.ta, v = ta.value, p = ta.selectionStart;
    if (!pasted && StudioFormat.lex(v).mask[p - 1] !== v[p - 1]) return;
    const out = Editor.format(v, { reflow: false }), row = v.slice(0, p).split("\n").length - 1;
    const lines = v.split("\n"), formatted = out.split("\n");
    if (!pasted) for (let i = 0; i < lines.length; i++) if (i !== row) formatted[i] = lines[i];
    const result = formatted.join("\n");
    if (v === result) return;
    this.formatting = true;
    try { this.insert(result, 0, v.length); const to = StudioFormat.mapOffset(v, result, p); ta.setSelectionRange(to, to); }
    finally { this.formatting = false; }
    this.refresh(); this.onChange();
  }
  inString(p) {
    return StudioFormat.lex(this.ta.value).ranges.some(r => p > r.start && p <= r.end);
  }
  toggleComment() {
    const ta = this.ta, v = ta.value, [a, b] = this.lineRange();
    const lines = v.slice(a, b).split("\n");
    const all = lines.filter((l) => l.trim()).every((l) => /^\s*\/\//.test(l));
    const ind = Math.min(...lines.filter((l) => l.trim()).map((l) => /^\s*/.exec(l)[0].length), 1e9);
    const out = lines.map((l) => (!l.trim() ? l : all ? l.replace(/^(\s*)\/\/ ?/, "$1") : l.slice(0, ind) + "// " + l.slice(ind))).join("\n");
    this.insert(out, a, b);
    ta.setSelectionRange(a, a + out.length);
  }

  /* ---- completion (Lang: docs.js signatures + symbols of open C# files) */
  model(src) { return App.languageSource(src, this.tab); }
  suggest(explicit) {
    const ta = this.ta, v = ta.value, p = ta.selectionStart;
    const model = this.model(v);
    if (p !== ta.selectionEnd) return this.hideComplete();
    const line = v.slice(v.lastIndexOf("\n", p - 1) + 1, p);
    if (this.inString(p) || /\/\//.test(line.replace(/"(?:[^"\\]|\\.)*"/g, ""))) return this.hideComplete();
    let prefix, items = [], member = false;
    const seen = new Set();
    const add = (it) => { const k = it.label + "|" + it.kind; if (!seen.has(k)) { seen.add(k); items.push(it); } };
    const um = /^\s*using\s+(static\s+)?([\w.]*)$/.exec(line);
    const mm = !um && /\.\s*(\w*)$/.exec(line);
    if (um) {
      prefix = um[2];
      for (const n of new Set([...Lang.NAMESPACES, ...App.workspaceNamespaces()])) add({ label: n, kind: "n", detail: "namespace" });
      if (um[1]) for (const c of Object.keys(Lang.classes)) if (!/_i$|^IEnumerable$/.test(c)) add({ label: c, kind: "c", detail: "class" });
    } else if (mm) {
      prefix = mm[1]; member = true;
      const dot = p - mm[0].length;
      const recv = Lang.receiverBefore(v, dot);
      if (!recv || /^\d+$/.test(recv)) return this.hideComplete();
      const type = Lang.typeOfExpr(recv, model, dot);
      const stat = !!(type && /^[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*$/.test(recv) && Lang.isClassName(recv, model, dot) && !Lang.varType(recv, model, dot));
      if (type) {
        const mem = Lang.membersOf(type, stat, model, p, recv === "base"), own = Lang.splitType(type)?.base || type;
        for (const name in mem) {
          const ov = mem[name], m0 = ov[0];
          if (stat && m0.kind === "m" && m0.inst) continue;
          add({ label: name, kind: m0.kind === "m" ? "m" : m0.kind === "c" ? "f" : "p", detail: (m0.ret ? Lang.bindRet(m0.ret, type) : "") + (ov.length > 1 ? `  (+${ov.length - 1})` : ""), mems: ov, owner: own === "Array_i" ? type : own, recvType: type });
        }
      } else if (explicit) {
        /* Explicit fallback only: do not flood unknown receivers while typing. */
        const names = new Set();
        for (const c of Object.values(Lang.classes)) for (const n in c.i) names.add(n);
        for (const c of Object.values(API)) for (const n of c.i || []) names.add(n);
        for (const n of [...names].sort()) add({ label: n, kind: "m", detail: "" });
      }
    } else {
      const w = /([A-Za-z_]\w*)$/.exec(line);
      prefix = w ? w[1] : "";
      const afterNew = /\bnew\s+\w*$/.test(line);
      if (!explicit && prefix.length < 2 && !afterNew && !/^[A-Z]$/.test(prefix)) return this.hideComplete();
      if (/^\d/.test(prefix)) return this.hideComplete();
      const sy = Lang.symbols(model);
      if (afterNew) {
        for (const c of Object.values(sy.user)) if (c.kind !== "enum" && Lang.resolveUser(c.shortName, model, p) === c) add({ label: c.shortName, kind: "c", detail: c.kind, cls: c.name });
        for (const c of Object.keys(Lang.classes)) if (Lang.classes[c].ctors.length) add({ label: c, kind: "c", detail: "class", cls: c });
        for (const c of ["List<int>", "List<string>", "Dictionary<string, int>", "Dictionary<string, string>", "HashSet<int>", "Queue<string>", "Stack<int>", "byte[]", "int[]", "string[]"]) add({ label: c, kind: "c", detail: "type" });
      } else {
        for (const [name, type] of Lang.locals(model, p)) if (name !== prefix) add({ label: name, kind: "l", detail: type || (Lang.varType(name, model, p) || "var"), local: true });
        const owner = Object.values(sy.user).filter(c => p > c.start && p < c.end).sort((a,b) => b.start-a.start)[0];
        if (owner) for (const [name, ov] of Object.entries({...Lang.membersOf(owner.name, true, model, p), ...Lang.membersOf(owner.name, false, model, p)})) {
          const m = ov[0]; add({ label: name, kind: m.kind === "m" ? "m" : "p", detail: m.ret, mems: ov, owner: owner.name });
        }
        for (const name of Object.keys(sy.funcs)) add({ label: name, kind: "m", detail: sy.funcs[name][0].ret, mems: sy.funcs[name], owner: "" });
        for (const c of Object.values(sy.user)) if (c.kind !== "enum" && Lang.resolveUser(c.shortName, model, p) === c) add({ label: c.shortName, kind: "c", detail: c.kind, cls: c.name });
        for (const name of Object.keys(sy.enums)) { const c=sy.user[name]; if(c && Lang.resolveUser(c.shortName,model,p)===c) add({label:c.shortName,kind:"e",detail:"enum"}); }
        for (const sn of SNIPPETS) add({ label: sn.label, kind: "s", detail: sn.detail, text: sn.text });
        for (const c of new Set([...Object.keys(Lang.classes), ...Object.keys(API)])) if (c !== "*" && !/_i$|^IEnumerable$/.test(c)) add({ label: c, kind: "c", detail: Lang.classes[c] ? "class" : "class", cls: c });
        for (const k of KEYWORDS) add({ label: k, kind: "k", detail: "keyword" });
        if (window.StudioLvgl && (/^lv/i.test(prefix) || StudioLvgl.mentions(v))) {      // LVGL: lv_* functions, LV_* constants (lvgl.js)
          if (StudioLvgl.ready()) for (const it of StudioLvgl.items(prefix, { afterNew })) add(it);
          else StudioLvgl.load(() => { if (ta.selectionStart === p && ta.value === v) this.suggest(explicit); });
        }
        // Suggestions come from declarations, not words in comments or strings.
      }
    }
    const lp = prefix.toLowerCase();
    const caps = prefix.replace(/[^A-Z]/g, "");
    const score = (it) => {
      const l = it.label.toLowerCase();
      if (it.label.startsWith(prefix)) return 0;
      if (l.startsWith(lp)) return 1;
      if (caps.length > 1 && it.label.replace(/[^A-Z]/g, "").startsWith(caps)) return 2;     // camel humps: "RL" -> ReadLine
      if (lp.length > 1 && l.includes(lp)) return 3;
      return 9;
    };
    let list = items.map((it) => ({ it, sc: score(it) })).filter((x) => x.sc < 9 && x.it.label !== prefix);
    const order = { l: 0, p: 1, m: 1, f: 1, e: 2, s: 3, c: 4, n: 4, k: 5, w: 6 };
    list.sort((a, b) => a.sc - b.sc || (member ? 0 : order[a.it.kind] - order[b.it.kind]) || (member ? a.it.label.localeCompare(b.it.label) : a.it.label.length - b.it.label.length || a.it.label.localeCompare(b.it.label)));
    list = list.slice(0, member ? 400 : 80).map((x) => x.it);
    if (!list.length || (!explicit && !member && list.length === 1 && list[0].label.toLowerCase() === lp)) return this.hideComplete();
    const prevLabel = this.box.style.display === "block" ? this.items[this.sel]?.label : null;
    this.items = list; this.ctx = { start: p - prefix.length, end: p, using: !!um };
    this.sel = 0;
    if (prevLabel) { const k = list.findIndex((x) => x.label === prevLabel); if (k >= 0 && list[k].label.toLowerCase().startsWith(lp)) this.sel = k; }
    this.drawBox(); this.placeBox();
  }
  typeOf(name, src) { return Lang.varType(name, this.model(src), this.ta.selectionStart); }
  drawBox() {
    const tag = { k: "K", c: "C", m: "M", w: "ab", s: "⇥", p: "P", f: "#", l: "L", e: "E", n: "{}" };
    this.box.innerHTML = this.items.map((it, i) => `<div data-i="${i}" class="${i === this.sel ? "on" : ""}"><i class="${it.kind}">${tag[it.kind]}</i>${esc(it.label)}<em>${esc(it.detail || "")}</em></div>`).join("");
    this.box.style.display = "block";
    this.box.children[this.sel]?.scrollIntoView({ block: "nearest" });
    this.drawDoc();
  }
  /* the documentation panel beside the completion list */
  docHtml(it) {
    if (!it) return "";
    if (it.mems) {
      const ov = it.mems;
      const own = it.owner && it.owner !== "object" ? it.owner : "";
      const sigs = ov.slice(0, 4).map((m) => `<code>${sigHtml(m, own, -1, it.recvType)}</code>`).join("");
      const doc = ov.find((m) => m.doc)?.doc || "";
      return sigs + (ov.length > 4 ? `<small>+${ov.length - 4} more overloads</small>` : "") + (doc ? `<p>${esc(doc)}</p>` : "");
    }
    if (it.kind === "c" && it.cls) {
      const c = Lang.classInfo(it.cls, this.ta.value);
      if (!c) return `<code><span class="t-kw">class</span> <span class="t-ty">${esc(it.cls)}</span></code>`;
      const ct = (c.ctors || []).slice(0, 3).map((m) => `<code>${sigHtml(m, it.cls, -1)}</code>`).join("");
      return `<code><span class="t-kw">${esc(c.kind || "class")}</span> <span class="t-ty">${esc(it.cls)}</span></code>${c.doc ? `<p>${esc(c.doc)}</p>` : ""}${ct}`;
    }
    if (it.kind === "l") return `<code>(local) ${typeHtml(it.detail)} <span class="t-loc">${esc(it.label)}</span></code>`;
    if (it.kind === "n") return `<code><span class="t-kw">namespace</span> ${esc(it.label)}</code><p>MicroCS has one global namespace: <i>using</i> lines are accepted and ignored, every class is always available.</p>`;
    if (it.kind === "s") return `<code>${esc(it.label)} - snippet</code><p>${esc(it.detail || "")}</p><pre>${esc((it.text || "").replace("$0", "").slice(0, 300))}</pre>`;
    if (it.kind === "k") return `<code><span class="t-kw">${esc(it.label)}</span></code><p>C# keyword</p>`;
    return "";
  }
  drawDoc() {
    const h = this.docHtml(this.items[this.sel]);
    if (!h) { this.docEl.style.display = "none"; return; }
    this.docEl.innerHTML = h; this.docEl.style.display = "block";
    this.placeDoc();
  }
  placeDoc() {
    if (this.docEl.style.display !== "block") return;
    const bx = this.box.offsetLeft, by = this.box.offsetTop, bw = this.box.offsetWidth, w = this.ta.clientWidth;
    let x = bx + bw + 2; const dw = Math.min(380, this.docEl.offsetWidth || 380);
    if (x + dw > w - 4) x = Math.max(4, bx - dw - 2);
    if (x < bx && x + dw > bx) { this.docEl.style.display = "none"; return; }
    this.docEl.style.left = x + "px"; this.docEl.style.top = by + "px";
  }
  placeBox() {
    const v = this.ta.value, p = this.ctx.start;
    const before = v.slice(0, p), row = before.split("\n").length - 1, col = p - before.lastIndexOf("\n") - 1;
    const x = 12 + col * this.cw - this.ta.scrollLeft, y = 6 + (row + 1) * this.lh - this.ta.scrollTop + 2;
    const w = this.ta.clientWidth, h = this.ta.clientHeight;
    this.box.style.left = Math.max(4, Math.min(x, w - 240)) + "px";
    const bh = Math.min(this.box.offsetHeight || 228, 230);
    this.box.style.top = (y + bh > h && y - this.lh - bh - 4 > 0 ? y - this.lh - bh - 4 : y) + "px";
    this.placeDoc();
  }
  hideComplete() { this.box.style.display = "none"; this.docEl.style.display = "none"; this.ctx = null; }
  accept() {
    const it = this.items[this.sel], c = this.ctx;
    this.hideComplete();
    if (!it || !c) return;
    if (it.text) {
      const v = this.ta.value, ls = v.lastIndexOf("\n", c.start - 1) + 1, ind = /^[ \t]*/.exec(v.slice(ls, c.start))[0];
      const text = it.text.replace(/\n/g, "\n" + ind), k = text.indexOf("$0");
      this.insert(text.replace("$0", ""), c.start, this.ta.selectionStart);
      const pos = c.start + (k < 0 ? text.length : k);
      this.ta.setSelectionRange(pos, pos);
    } else this.insert(it.label, c.start, this.ta.selectionStart);
    this.cursorMoved();
    if (this.sig) this.sigUpdate(false);
  }

  /* ---- signature help: parameter info while typing a call ("(" and ",", Ctrl+Shift+Space) */
  sigUpdate(trigger) {
    const ta = this.ta, v = ta.value, p = ta.selectionStart;
    const model = this.model(v);
    if (p !== ta.selectionEnd) return this.sigHide();
    const ctx = Lang.callContext(v, p);
    if (!ctx) return this.sigHide();
    if (!trigger && !this.sig) return;
    const list = Lang.signaturesFor(ctx, model);
    if (!list.length) return this.sigHide();
    const same = this.sig && this.sig.open === ctx.open;
    let ov = same ? this.sig.ov : 0;
    if (!same || !this.sig.pinned) {
      /* the first overload that has room for the current argument */
      const fit = list.findIndex((m) => (m.params || []).length > ctx.arg || (m.params || []).some((q) => /^params /.test(q.type)));
      ov = fit >= 0 ? fit : 0;
      if (same && this.sig.ov < list.length && (list[this.sig.ov].params || []).length > ctx.arg) ov = this.sig.ov;
    }
    this.sig = { open: ctx.open, list, ov: Math.min(ov, list.length - 1), arg: ctx.arg, pinned: same && this.sig.pinned, owner: ctx.recv ? Lang.typeOfExpr(ctx.recv, model, ctx.open) : null, isNew: ctx.isNew, name: ctx.name };
    this.sigDraw();
  }
  sigDraw() {
    const s = this.sig; if (!s) return;
    const m = s.list[s.ov];
    const own = s.isNew ? s.name : (m.cls === "IEnumerable" || m.cls === "Array_i") && s.owner ? s.owner : (s.owner ? (Lang.splitType(s.owner)?.base || "") : m.cls || "");
    let active = s.arg;
    const ps = m.params || [];
    if (active >= ps.length && ps.length && /^params /.test(ps[ps.length - 1].type)) active = ps.length - 1;
    const close = `<button class="sig-close" aria-label="Close parameter info" title="Close (Escape)" data-close>×</button>`;
    const nav = s.list.length > 1 ? `<span class="ov"><a data-d="-1">▲</a>${s.ov + 1} of ${s.list.length}<a data-d="1">▼</a></span>` : "";
    const pdoc = ps[active] ? `<div class="pd"><b>${esc(ps[active].name)}</b>: ${typeHtml(ps[active].type)}${ps[active].def ? ` <span class="dim">(optional, default ${esc(ps[active].def)})</span>` : ""}${paramHint(m, ps[active])}</div>` : "";
    this.sigEl.innerHTML = `<div class="sg">${close}${nav}<code>${sigHtml(m, own, active, s.owner)}</code></div>${m.doc ? `<div class="sd">${esc(m.doc)}</div>` : ""}${pdoc}`;
    this.sigEl.style.display = "block";
    this.sigPlace();
  }
  sigPlace() {
    const s = this.sig; if (!s) return;
    const pos = this.posOf(s.open);
    const cr = this.caret();
    const x = 12 + pos.col * this.cw - this.ta.scrollLeft - 40;
    const yTop = 6 + cr.row * this.lh - this.ta.scrollTop;
    const h = this.sigEl.offsetHeight;
    this.sigEl.style.left = Math.max(4, Math.min(x, this.ta.clientWidth - this.sigEl.offsetWidth - 8)) + "px";
    this.sigEl.style.top = (yTop - h - 4 >= 0 ? yTop - h - 4 : yTop + this.lh + (this.box.style.display === "block" ? 236 : 4)) + "px";
  }
  sigHide() { this.sig = null; if (this.sigEl) { this.sigEl.style.display = "none"; this.sigEl.innerHTML = ""; } }

  /* ---- find / replace (Ctrl+F, Ctrl+H, F3) */
  openFind(replace) {
    const f = this.find || (this.find = { open: false, matches: [], cur: -1, caseS: false, word: false, re: false });
    f.open = true;
    $("findbar").classList.add("show"); $("findbar").classList.toggle("rep", !!replace);
    const sel = this.ta.value.slice(this.ta.selectionStart, this.ta.selectionEnd);
    if (sel && !sel.includes("\n")) $("fFind").value = sel;
    $("fFind").focus(); $("fFind").select();
    this.findCompute(true);
  }
  closeFind() {
    if (!this.find) return;
    this.find.open = false; $("findbar").classList.remove("show"); this.drawMarks(); this.ta.focus();
  }
  findRegex() {
    const f = this.find, q = $("fFind").value;
    if (!q) return null;
    try {
      let src = f.re ? q : q.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
      if (f.word) src = `\\b${src}\\b`;
      return new RegExp(src, "g" + (f.caseS ? "" : "i") + "m");
    } catch { return undefined; }
  }
  findCompute(jump) {
    const f = this.find; if (!f || !f.open) return;
    const re = this.findRegex(), v = this.ta.value;
    f.matches = [];
    $("findbar").classList.toggle("bad", re === undefined);
    if (re) { let m; while ((m = re.exec(v)) && f.matches.length < 5000) { if (!m[0].length) { re.lastIndex++; continue; } f.matches.push([m.index, m.index + m[0].length]); } }
    if (jump) { const p = this.ta.selectionStart; const k = f.matches.findIndex(([a]) => a >= p); f.cur = f.matches.length ? f.matches[k >= 0 ? k : 0][0] : -1; if (f.cur >= 0) this.revealMatch(); }
    else if (!f.matches.some(([a]) => a === f.cur)) f.cur = -1;
    this.findStatus(); this.drawMarks();
  }
  findStatus() {
    const f = this.find, n = f.matches.length, k = f.matches.findIndex(([a]) => a === f.cur);
    $("fCount").textContent = !$("fFind").value ? "" : n ? `${k >= 0 ? k + 1 : "?"} of ${n}${n >= 5000 ? "+" : ""}` : "No results";
    $("fCase").classList.toggle("on", f.caseS); $("fWord").classList.toggle("on", f.word); $("fRe").classList.toggle("on", f.re);
  }
  findGo(dir) {
    const f = this.find; if (!f) return this.openFind(false);
    if (!f.matches.length) return this.findCompute(true);
    let k = f.matches.findIndex(([a]) => a === f.cur);
    if (k < 0) { const p = this.ta.selectionStart; k = f.matches.findIndex(([a]) => a >= p); if (dir < 0) k = (k < 0 ? f.matches.length : k) - 1; else if (k < 0) k = 0; }
    else k = (k + dir + f.matches.length) % f.matches.length;
    f.cur = f.matches[k][0];
    this.revealMatch(); this.findStatus(); this.drawMarks();
  }
  revealMatch() {
    const f = this.find, m = f.matches.find(([a]) => a === f.cur); if (!m) return;
    this.ta.setSelectionRange(m[0], m[1]);
    const pos = this.posOf(m[0]), top = pos.row * this.lh, h = this.ta.clientHeight;
    if (top < this.ta.scrollTop + this.lh || top > this.ta.scrollTop + h - 3 * this.lh) this.ta.scrollTop = Math.max(0, top - h / 3);
    const x = pos.col * this.cw;
    if (x < this.ta.scrollLeft || x > this.ta.scrollLeft + this.ta.clientWidth - 60) this.ta.scrollLeft = Math.max(0, x - 80);
    this.syncScroll(); this.cursorMoved();
  }
  replaceOne() {
    const f = this.find; if (!f || this.ta.readOnly) return;
    const m = f.matches.find(([a]) => a === f.cur);
    if (!m) return this.findGo(1);
    const re = this.findRegex(); const txt = this.ta.value.slice(m[0], m[1]);
    const rep = f.re ? txt.replace(new RegExp(re.source, re.flags.replace("g", "")), $("fRep").value) : $("fRep").value;
    this.ta.focus(); this.insert(rep, m[0], m[1]);
    f.cur = m[0] + rep.length; this.findCompute(false);
    const k = f.matches.findIndex(([a]) => a >= f.cur); f.cur = f.matches.length ? f.matches[k >= 0 ? k : 0][0] : -1;
    if (f.cur >= 0) this.revealMatch();
    this.findStatus(); this.drawMarks(); $("fRep").focus();
  }
  replaceAll() {
    const f = this.find; if (!f || this.ta.readOnly) return;
    const re = this.findRegex(); if (!re) return;
    const v = this.ta.value, n = f.matches.length; if (!n) return;
    const out = f.re ? v.replace(re, $("fRep").value) : v.replace(re, () => $("fRep").value);
    this.ta.focus(); this.insert(out, 0, v.length);
    this.findCompute(false); toast(`Replaced ${n} occurrence${n === 1 ? "" : "s"}`); $("fRep").focus();
  }
  wireFind() {
    $("fFind").addEventListener("input", () => this.findCompute(true));
    $("fFind").addEventListener("keydown", (e) => {
      if (e.key === "Enter") { e.preventDefault(); this.findGo(e.shiftKey ? -1 : 1); }
      else if (e.key === "Escape") { e.preventDefault(); this.closeFind(); }
    });
    $("fRep").addEventListener("keydown", (e) => {
      if (e.key === "Enter") { e.preventDefault(); if (e.ctrlKey || e.altKey) this.replaceAll(); else this.replaceOne(); }
      else if (e.key === "Escape") { e.preventDefault(); this.closeFind(); }
    });
    $("fPrev").onclick = () => this.findGo(-1); $("fNext").onclick = () => this.findGo(1);
    $("fClose").onclick = () => this.closeFind();
    $("fToggle").onclick = () => { $("findbar").classList.toggle("rep"); };
    $("fRepOne").onclick = () => this.replaceOne(); $("fRepAll").onclick = () => this.replaceAll();
    for (const [id, k] of [["fCase", "caseS"], ["fWord", "word"], ["fRe", "re"]]) $(id).onclick = () => { this.find[k] = !this.find[k]; this.findCompute(true); $("fFind").focus(); };
    this.onFindClose = () => this.closeFind();
  }

  /* ---- hover: signature / type / doc of the word under the mouse */
  hoverMove(e) {
    clearTimeout(this.hoverT);
    if (this.tip.style.display === "block") { const r = this.tip.dataset.k; if (r && r === this.wordKey(e)) return; this.hoverHide(); }
    this.hoverT = setTimeout(() => this.hoverShow(e), 450);
  }
  hoverAt(e) {
    const r = this.ta.getBoundingClientRect();
    const x = e.clientX - r.left + this.ta.scrollLeft - 12, y = e.clientY - r.top + this.ta.scrollTop - 6;
    if (x < 0 || y < 0) return null;
    const row = Math.floor(y / this.lh), col = Math.floor(x / this.cw);
    const v = this.ta.value; let ls = 0;
    for (let i = 0; i < row; i++) { ls = v.indexOf("\n", ls) + 1; if (ls === 0) return null; }
    let le = v.indexOf("\n", ls); if (le < 0) le = v.length;
    if (col >= le - ls) return null;
    const off = ls + col;
    if (!/\w/.test(v[off])) return null;
    let a = off, b = off; while (a > ls && /\w/.test(v[a - 1])) a--; while (b < le && /\w/.test(v[b])) b++;
    return { a, b, word: v.slice(a, b), row, colA: a - ls };
  }
  wordKey(e) { const w = this.hoverAt(e); return w ? w.a + ":" + w.word : ""; }
  hoverShow(e) {
    if (document.activeElement !== this.ta && document.activeElement !== document.body) return;
    const w = this.hoverAt(e); if (!w || /^\d/.test(w.word)) return;
    const v = this.ta.value;
    const b = this.blanked(); if (b[w.a] === " " && v[w.a] !== " ") return;      // inside a string / comment
    const html = this.describe(v, w);
    if (!html) return;
    this.tip.innerHTML = html; this.tip.dataset.k = w.a + ":" + w.word;
    this.tip.style.display = "block";
    const x = 12 + w.colA * this.cw - this.ta.scrollLeft, y = 6 + (w.row + 1) * this.lh - this.ta.scrollTop + 2;
    this.tip.style.left = Math.max(4, Math.min(x, this.ta.clientWidth - this.tip.offsetWidth - 8)) + "px";
    this.tip.style.top = (y + this.tip.offsetHeight > this.ta.clientHeight && y > this.tip.offsetHeight + this.lh ? y - this.lh - this.tip.offsetHeight - 4 : y) + "px";
  }
  describe(v, w) {
    const word = w.word;
    const model = this.model(v);
    let d = w.a; while (d > 0 && v[d - 1] === " ") d--;
    if (v[d - 1] === ".") {
      const recv = Lang.receiverBefore(v, d - 1);
      const type = recv && Lang.typeOfExpr(recv, model, d - 1);
      if (!type) return "";
      const stat = /^[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)*$/.test(recv) && Lang.isClassName(recv, model, d - 1) && !Lang.varType(recv, model, d - 1);
      const ov = Lang.membersOf(type, stat, model, w.a, recv === "base")[word];
      if (!ov) return "";
      const own = Lang.splitType(type)?.base || type;
      const doc = ov.find((m) => m.doc)?.doc || "";
      return ov.slice(0, 5).map((m) => `<code>${sigHtml(m, own === "Array_i" ? type : own, -1, type)}</code>`).join("") + (ov.length > 5 ? `<small>+${ov.length - 5} overloads</small>` : "") + (doc ? `<p>${esc(doc)}</p>` : "");
    }
    if (/\bnew\s+$/.test(v.slice(Math.max(0, w.a - 8), w.a))) {
      const ct = Lang.ctorsOf(word, model, w.a);
      if (ct.length) return ct.slice(0, 5).map((m) => `<code>${sigHtml(m, word, -1)}</code>`).join("") + (ct[0].doc || Lang.classInfo(word, model, w.a)?.doc ? `<p>${esc(Lang.classInfo(word, model, w.a)?.doc || ct[0].doc)}</p>` : "");
    }
    const sy = Lang.symbols(model);
    if (sy.funcs[word] && /^\s*\(/.test(v.slice(w.b))) return sy.funcs[word].map((m) => `<code>${sigHtml(m, "", -1)}</code>`).join("");
    if (window.StudioLvgl && /^(?:lv|LV|lvgl_host)_?/.test(word)) {
      if (!StudioLvgl.ready()) StudioLvgl.load();
      const lf = StudioLvgl.fn(word);
      if (lf && /^\s*\(/.test(v.slice(w.b))) return lf.map((m) => `<code>${sigHtml(m, "", -1)}</code>`).join("") + (lf[0].doc ? `<p>${esc(lf[0].doc)}</p>` : "");
      const lk = StudioLvgl.kindOf(word);
      if (lk) return `<code>(LVGL) <span class="t-loc">${esc(word)}</span>: ${esc(lk)}</code>`;
    }
    const vt = Lang.varType(word, model, w.a + word.length + 1);
    if (vt) return `<code>(variable) ${typeHtml(vt === "var" ? "var" : vt)} <span class="t-loc">${esc(word)}</span></code>`;
    if (Lang.isClassName(word, model, w.a)) {
      const c = Lang.classInfo(word, model, w.a);
      if (sy.enums[word]) return `<code><span class="t-kw">enum</span> <span class="t-if">${esc(word)}</span></code><p>${esc(sy.enums[word].join(", "))}</p>`;
      return `<code><span class="t-kw">${esc(c?.kind || "class")}</span> <span class="t-ty">${esc(word)}</span></code>${c?.doc ? `<p>${esc(c.doc)}</p>` : ""}`;
    }
    return "";
  }
  hoverHide() { clearTimeout(this.hoverT); if (this.tip && this.tip.style.display === "block") this.tip.style.display = "none"; }
}

/* ================================================================ serial plotter
 * Every line of device output with numbers is one sample: "temp:21.5 hum:40"
 * or "t=1 v=2" gives named series, "12 34.5" gives v1, v2 ...           */
class Plot {
  constructor(canvas) {
    this.cv = canvas; this.series = new Map(); this.t = 0; this.max = 600; this.partial = ""; this.paused = false; this.raf = 0;
    this.colors = ["#4fc1ff", "#f5a623", "#89d185", "#f14c4c", "#c586c0", "#dcdcaa", "#4ec9b0", "#ce9178"];
    canvas.addEventListener("click", () => { this.paused = !this.paused; this.draw(); });
    new ResizeObserver(() => this.draw()).observe(canvas);
  }
  feed(text) {
    this.partial += text;
    const lines = this.partial.split("\n"); this.partial = lines.pop();
    if (this.partial.length > 400) this.partial = "";
    let got = false;
    for (const l of lines) got = this.line(l.replace(/\x1b\[[0-9;]*[A-Za-z]/g, "")) || got;
    if (got) this.schedule();
  }
  line(l) {
    if (this.paused) return false;
    const named = [...l.matchAll(/([A-Za-z_][\w.]*)\s*[:=]\s*(-?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?)/g)];
    let vals;
    if (named.length) {
      /* "temp:21.5 hum:40%" - but not prose like "Directory: 3 files" */
      if (/[A-Za-z]{3,}/.test(l.replace(/([A-Za-z_][\w.]*)\s*[:=]\s*(-?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?)/g, ""))) return false;
      vals = named.map((m) => [m[1], +m[2]]);
    }
    else {
      /* only plain number lines: "12 34.5", "1,2,3", "1;2" */
      if (!/^\s*-?\d+(\.\d+)?([eE][-+]?\d+)?(\s*[,;\t ]\s*-?\d+(\.\d+)?([eE][-+]?\d+)?)*\s*[,;]?\s*$/.test(l)) return false;
      vals = l.match(/-?\d+(?:\.\d+)?(?:[eE][-+]?\d+)?/g).slice(0, 8).map((n, i) => ["v" + (i + 1), +n]);
    }
    if (!vals.length) return false;
    this.t++;
    for (const [name, v] of vals) {
      if (!isFinite(v)) continue;
      let sr = this.series.get(name);
      if (!sr) { if (this.series.size >= 8) continue; sr = { pts: [], color: this.colors[this.series.size % 8] }; this.series.set(name, sr); }
      sr.pts.push([this.t, v]);
      if (sr.pts.length > this.max) sr.pts.shift();
    }
    return true;
  }
  clear() { this.series.clear(); this.t = 0; this.partial = ""; this.draw(); }
  schedule() { if (!this.raf && this.visible) this.raf = requestAnimationFrame(() => { this.raf = 0; this.draw(); }); }
  draw() {
    const cv = this.cv, dpr = devicePixelRatio || 1, W = cv.clientWidth, H = cv.clientHeight;
    if (!W || !H) return;
    if (cv.width !== Math.round(W * dpr) || cv.height !== Math.round(H * dpr)) { cv.width = Math.round(W * dpr); cv.height = Math.round(H * dpr); }
    const g = cv.getContext("2d"); g.setTransform(dpr, 0, 0, dpr, 0, 0); g.clearRect(0, 0, W, H);
    $("plotHint").style.display = this.series.size ? "none" : "grid";
    if (!this.series.size) return;
    const css = getComputedStyle(document.documentElement);
    const fg = css.getPropertyValue("--fg3").trim() || "#888", grid = css.getPropertyValue("--line2").trim() || "#333";
    let lo = Infinity, hi = -Infinity;
    const t1 = this.t, t0 = Math.max(0, t1 - this.max);
    for (const sr of this.series.values()) for (const [t, v] of sr.pts) if (t > t0) { if (v < lo) lo = v; if (v > hi) hi = v; }
    if (!isFinite(lo)) return;
    if (lo === hi) { lo -= 1; hi += 1; }
    const pad = (hi - lo) * 0.08; lo -= pad; hi += pad;
    const L = 56, R = 10, T = 24, B = 18, pw = W - L - R, ph = H - T - B;
    const X = (t) => L + (t - t0) / Math.max(1, t1 - t0) * pw, Y = (v) => T + (hi - v) / (hi - lo) * ph;
    g.font = "11px " + (css.getPropertyValue("--mono").trim() || "monospace"); g.textBaseline = "middle"; g.lineWidth = 1;
    const step = niceStep((hi - lo) / 5);
    for (let v = Math.ceil(lo / step) * step; v <= hi; v += step) {
      const y = Math.round(Y(v)) + 0.5;
      g.strokeStyle = grid; g.beginPath(); g.moveTo(L, y); g.lineTo(W - R, y); g.stroke();
      g.fillStyle = fg; g.textAlign = "right"; g.fillText(fmtNum(v, step), L - 6, y);
    }
    g.lineWidth = 1.6;
    for (const sr of this.series.values()) {
      g.strokeStyle = sr.color; g.beginPath(); let first = true;
      for (const [t, v] of sr.pts) { if (t <= t0) continue; const x = X(t), y = Y(v); if (first) { g.moveTo(x, y); first = false; } else g.lineTo(x, y); }
      g.stroke();
    }
    /* legend with the latest values */
    let x = L; g.textAlign = "left";
    for (const [name, sr] of this.series) {
      const last = sr.pts[sr.pts.length - 1]; const txt = `${name} ${last ? fmtNum(last[1], step / 100) : ""}`;
      g.fillStyle = sr.color; g.fillRect(x, 8, 10, 3); g.fillStyle = fg; g.fillText(txt, x + 14, 10); x += g.measureText(txt).width + 30;
    }
    if (this.paused) { g.fillStyle = "#f5a623"; g.textAlign = "right"; g.fillText("❚❚ paused - click to resume", W - R, 10); }
  }
}
function niceStep(raw) { const p = Math.pow(10, Math.floor(Math.log10(raw || 1))), f = raw / p; return (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * p; }
function fmtNum(v, step) { const d = Math.max(0, Math.min(6, -Math.floor(Math.log10(step || 1)))); return (+v.toFixed(d)).toString(); }

/* ================================================================ app */
const dev = new Device();
const term = new Term($("term"));
const ed = new Editor();
const plot = new Plot($("plot"));
/* template gallery helpers: tags from what a template uses, search-hit highlighting */
/* Versioned capability report: querying it never turns radios on or probes buses. */
function parseCapabilities(text) {
  const lines = String(text).trim().split(/\r?\n/);
  if (lines.shift() !== "capabilities=1") return null;
  const caps = new Map();
  for (const line of lines) {
    const m = /^([A-Za-z][A-Za-z0-9.]*)=([01])$/.exec(line);
    if (!m || caps.has(m[1])) return null;
    caps.set(m[1], m[2] === "1");
  }
  return caps.size ? caps : null;
}
/* Three states: an absent legacy capability is unknown, never proof of support. */
function templateSupport(t, caps, connected, firmware = "") {
  if (!connected) return { state: "offline", label: "Not checked", missing: [], unknown: [], reason: "Connect a board to check firmware support." };
  const missing = [], unknown = [];
  for (const name of t.requires || []) {
    if (caps?.get(name) === false) missing.push(name);
    else if (caps?.get(name) !== true) unknown.push(name);
  }
  const version = /(?:MicroCS\s+)?(\d+)\.(\d+)\.(\d+)/.exec(firmware);
  if (t.minFirmware) {
    const required = t.minFirmware.split(".").map(Number), actual = version?.slice(1).map(Number);
    if (!actual) unknown.push("firmware >= " + t.minFirmware);
    else {
      let cmp = 0;
      for (let i = 0; i < 3 && !cmp; i++) cmp = Math.sign(actual[i] - required[i]);
      if (cmp < 0) missing.push("firmware >= " + t.minFirmware);
    }
  }
  const state = missing.length ? "unsupported" : unknown.length ? "unknown" : "supported";
  return { state, missing, unknown, label: state === "supported" ? "Requirements supported" : state === "unknown" ? "Support unknown" : "Not supported",
    reason: [missing.length ? "Unavailable: " + missing.join(", ") + "." : "", unknown.length ? "Not reported: " + unknown.join(", ") + "." : "",
      state === "supported" ? "Reported requirements are available; external hardware and API details still need checking." : "You can still open or copy this template; adding it does not run it."].filter(Boolean).join(" ") };
}
function templateCompatible(t, caps, connected, firmware = "") {
  return ["supported", "offline"].includes(templateSupport(t, caps, connected, firmware).state);
}
function legacyCapabilities(info) {
  const bits = /features=0x([0-9a-f]+)/i.exec(info), caps = new Map();
  // Compiler is an explicit feature bit. HAL/NET bits do not prove a peripheral.
  if (bits) caps.set("Compiler", (parseInt(bits[1], 16) & 1) !== 0);
  return caps;
}
const GH_TEMPLATES = "https://github.com/amir1387aht/MicroCS/blob/main/tools/studio/templates/";
const TAG_RULES = [
  ["power", /\bPower\./],
  ["Wi-Fi", /\b(Wifi|Http|HttpServer|TcpClient|TcpListener|UdpClient|WebSocket|DnsServer|Ntp|Mdns|Ping|Dns)\b\s*[.(]|new (HttpServer|TcpClient|TcpListener|UdpClient|WebSocket|DnsServer)\b/],
  ["ESP-NOW", /\bEspNow\./], ["BLE", /\bBle\.\w+|\bnew Ble(Service|Uart|Advertisement)\b/], ["OLED", /\b(?:new U8(?:g2|x8)\b|U8(?:g2|x8)\.(?:I2C|SPI|Parallel)\s*\()/], ["files", /\b(File|Directory)\.\w+\(/],
  ["jobs", /\bScheduler\./], ["threads", /\bThread\.(Run|RunOn|Every)\b/],
  ["DMA", /\bDmaBuffer\b|\w+Async\(/], ["input", /\bConsole\.ReadLine\b/],
];
function galTags(t) {
  if (!t.tags) t.tags = /\.cs$/.test(t.file) ? TAG_RULES.filter(([, re]) => re.test(t.text)).map(([n]) => n) : [t.file.split(".").pop()];
  return t.tags;
}
function galMark(text, words) {
  if (!words.length) return esc(text);
  const re = new RegExp("(" + words.map((w) => w.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")).join("|") + ")", "gi");
  return String(text).split(re).map((part, i) => (i % 2 ? `<mark>${esc(part)}</mark>` : esc(part))).join("");
}
// Web Serial baudRate is an unsigned 32-bit integer; hardware may support fewer rates.
function parseBaud(value) {
  if (typeof value !== "string" && typeof value !== "number") return null;
  const text = String(value).trim();
  if (!/^[0-9]+$/.test(text)) return null;
  const baud = Number(text);
  return Number.isInteger(baud) && baud >= 1 && baud <= 0xFFFFFFFF ? baud : null;
}
const store = {
  get(k, d) { try { const v = localStorage.getItem("mcs-studio." + k); return v == null ? d : JSON.parse(v); } catch { return d; } },
  set(k, v) { try { localStorage.setItem("mcs-studio." + k, JSON.stringify(v)); } catch {} },
};
const App = {
  projectMode: !!store.get("projectMode", false),
  projectFolder: store.get("projectRoot", "/"),
  cwd: "/", entries: [], tabs: [], active: null, consMode: store.get("consMode", "repl"),
  capabilities: null, capabilitiesKnown: false,
  history: store.get("history", []), hpos: -1, echoQ: "", untitled: 1, info: "",
  terminalHidden: !!store.get("terminalHidden", false),
  memExpanded: false, memReportText: "", memReportTitle: "",

  /* ---------- connection */
  selectedBaud() {
    const input = $("baud"), baud = parseBaud(input.value);
    input.setCustomValidity(baud === null ? "Enter a whole-number baud rate from 1 to 4294967295." : "");
    if (baud === null) input.reportValidity();
    return baud;
  },
  async connect() {
    if (dev.connected) return this.disconnect();
    if (this.autoReconnect && this.lastPort && $("btnConnect").querySelector("span").textContent === "Cancel") { this.autoReconnect = false; this.setConn("off", "Not connected"); return; }
    if (!("serial" in navigator)) { toast("Web Serial is not available - use Chrome or Edge on a desktop.", "err", 6000); return; }
    if (this.selectedBaud() === null) return;
    let port;
    try { port = await navigator.serial.requestPort(); } catch { return; }
    this.reopened = false;
    await this.openPort(port);
  },
  async openPort(port, again) {
    this.capabilities = null; this.capabilitiesKnown = false; this.compileCheck = null;
    this.treeDirs = new Map(); this.treeExpanded = new Set(["/"]); this.treeErrors = new Map();
    this.treeGeneration = (this.treeGeneration || 0) + 1;
    const baud = this.selectedBaud();
    if (baud === null) return false;
    try {
      this.setConn("busy", again ? "Reconnecting…" : "Connecting…");
      if (dev.closeP) { await dev.closeP; dev.closeP = null; }   // the old handle must be closed before reopening
      await dev.open(port, baud, { release: store.get("releaseLines", false) });
    } catch (e) {
      if (again) { this.setConn("busy", "Waiting for the device…"); return false; }   // the reconnect loop retries
      this.setConn("off", "Not connected"); toast("Could not open the port: " + e.message, "err", 6000); return false;
    }
    this.lastPort = port; this.autoReconnect = true;
    store.set("baud", baud);
    term.line(`— ${again ? "reconnected" : "connected"} at ${baud} baud —`, "sys");
    if (again) await sleep(800);       // let the board finish booting
    await this.afterConnect();
    return true;
  },
  /* after a reset / unplug: reopen the same USB device when it is back. Retries for a minute:
   * right after the "connect" event the port often cannot be opened yet. */
  async reconnectLoop() {
    if (this.reconnecting || !this.lastPort) return;
    this.reconnecting = true;
    const t0 = Date.now(), want = this.lastPort.getInfo?.() || {};
    const same = (p) => { const a = p.getInfo?.() || {}; return p === this.lastPort || (a.usbVendorId && a.usbVendorId === want.usbVendorId && a.usbProductId === want.usbProductId); };
    try {
      await sleep(400);
      while (this.autoReconnect && !dev.connected && Date.now() - t0 < 60000) {
        const ports = navigator.serial?.getPorts ? await navigator.serial.getPorts().catch(() => []) : [this.lastPort];
        const cand = ports.find((p) => p === this.lastPort) || ports.find(same);
        if (cand && (await this.openPort(cand, true))) return;
        await sleep(700);
      }
      if (!dev.connected && this.autoReconnect) {
        this.autoReconnect = false;
        this.setConn("off", "Not connected");
        term.line("— the device did not come back: press Connect —", "warn");
      }
    } finally { this.reconnecting = false; }
  },
  async afterConnect() {
    this.capabilities = null; this.capabilitiesKnown = false; this.compileCheck = null;
    try {
      await dev.op(() => dev.machine());
      const r = await dev.op(() => dev.cmd("info"));
      const rawInfo = new TextDecoder().decode(r.out).trim().split("\n")[0] || "MicroCS";
      this.info = rawInfo.replace(/ features=.*/, "");
      this.capabilities = legacyCapabilities(rawInfo);
      try {
        const report = await dev.op(() => dev.cmd("caps"));
        const caps = report.status === "OK" ? parseCapabilities(new TextDecoder().decode(report.out)) : null;
        if (caps) { this.capabilities = caps; this.capabilitiesKnown = true; }
      } catch { /* old firmware keeps working; never infer hardware from a feature bit */ }
      if (this.capabilities?.get("Runtime.AsyncRun") === true) {
        const task = await dev.op(async () => {
          await dev.check("logmode framed");
          return dev.cmd("runstat");
        });
        const line = /(?:^|\n)task (\d+) (?:starting|running|idle)\n/.exec(new TextDecoder().decode(task.out));
        if (task.status === "OK" && line) this.trackBackground(+line[1]);
      }
      if (!this.capabilitiesKnown) term.line("— older/custom firmware: templates remain visible; unreported requirements are marked unknown, not assumed supported —", "warn");
      if ($("galleryBg").classList.contains("show")) this.galRender();
      this.setConn("on", this.info);
      term.line(`${this.info} — ready`, "ok");
      this.memExpanded = false; this.memReportText = ""; this.memReportTitle = "";
      this.reopened = false;
    } catch (e) {
      /* the stream broke on a framing error (baud change while booting) and nothing usable came
       * after it: reopening the port once usually brings the data back */
      if (dev.readErrors && dev.connected && !this.reopened && this.lastPort) {
        this.reopened = true;
        term.line("— read errors on the port: reopening it —", "sys");
        const port = this.lastPort;
        await dev.close(); await sleep(300);
        return this.openPort(port, true);
      }
      this.setConn("on", "Connected (no answer)");
      term.line(e.message, "err");
      toast(e.message, "err", 7000);
    }
    this.enable(true);
    await this.refresh();
    $("cin").focus();
  },
  async disconnect() {
    this.autoReconnect = false;
    await dev.close();
    term.line("— disconnected —", "sys");
    this.setConn("off", "Not connected");
    this.enable(false);
  },
  setConn(state, text) {
    $("baud").disabled = state !== "off";
    $("connDot").className = "dot" + (state === "on" ? " on" : state === "busy" ? " busy" : "");
    $("connText").textContent = text;
    $("sbConn").textContent = state === "on" ? "Connected · " + text : state === "busy" ? text : "Offline";
    document.querySelector("footer").classList.toggle("off", state === "off");
    const b = $("btnConnect");
    b.classList.toggle("primary", state !== "on");
    b.querySelector("span").textContent = state === "on" ? "Disconnect" : state === "busy" && this.autoReconnect ? "Cancel" : "Connect";
  },
  enable(on) {
    for (const id of ["btnNewFile", "btnNewDir", "btnUpload", "btnRefresh", "btnReset", "btnCtrlC", "cin"]) $(id).disabled = !on;
    this.updateButtons();
    if ($("galleryBg").classList.contains("show")) this.galRender();
    if (!on) {
      this.projectRunning = false; this.entries = [];
      this.treeDirs = new Map(); this.treeErrors = new Map(); this.treeGeneration = (this.treeGeneration || 0) + 1;
      this.memExpanded = false; this.memReportText = ""; this.memReportTitle = "";
      this.renderFiles();
      $("stText").textContent = "—"; $("stBar").style.width = "0";
      $("memInfo").textContent = ""; $("memInfo").title = "";
      $("memInfo").classList?.remove("expandable", "expanded");
    }
  },
  updateButtons() {
    const t = this.tab(), c = dev.connected;
    const busy = !!this.workflowBusy && !dev.running, project = this.projectMode;
    $("btnSave").disabled = busy || (!t && !project) || (!c && !t?.local);
    $("btnRun").disabled = busy || !c || (!project && (!t || t.binary && extOf(t.path || "") !== "mcsb"));
    $("btnRunFile").disabled = busy || !c || !t || (t.binary && extOf(t.path || "") !== "mcsb");
    $("btnRun").innerHTML = icon("play") + (project ? "Run project" : "Run");
    $("btnRun").title = project ? "Save/upload and compile the project; start only jobs.cfg jobs (F5)" : "Save/build all open C# files and run the active file (F5)";
    $("btnStop").disabled = !c || !(dev.running || this.projectRunning);
    $("runMode").disabled = busy; $("btnProject").disabled = busy;
    $("sbBusy").textContent = busy && !dev.running ? "● save / build…" : this.projectRunning && !dev.running ? "▶ project jobs loaded" : dev.running ? "▶ running" : dev.pending ? "● working…" : "Ready";
    document.querySelector("footer").classList.toggle("run", !!(c && dev.running));     // orange while a script runs, like debugging in VS
  },
  async reset() {
    if (!dev.connected) return;
    this.projectRunning = false;
    term.line("— resetting the board —", "sys");
    if (dev.running) {                                   // the run holds the line: stop it first
      dev.stop();
      for (let i = 0; i < 40 && dev.running; i++) await sleep(100);
    }
    const epoch = dev.epoch;
    let soft = false;
    try { soft = await dev.op(async () => { await dev.machine(); return dev.softReset(); }); } catch {}
    try {
      if (!soft && dev.connected) await dev.op(() => dev.resetBoard());   // ESP32 auto-reset circuit (EN via RTS/DTR)
    } catch (e) { toast("Reset failed: " + e.message, "err"); return; }
    dev.mode = "unknown";
    await sleep(soft ? 1200 : 300);
    /* native USB ports vanish on reset: the auto-reconnect loop takes over (and reconnects) */
    if (dev.connected && dev.epoch === epoch) await this.afterConnect();
  },

  /* ---------- files */
  treeInit() {
    if (!this.treeDirs) this.treeDirs = new Map();
    if (!this.treeExpanded) this.treeExpanded = new Set(["/"]);
    if (!this.treeErrors) this.treeErrors = new Map();
  },
  treeItems(items) {
    return items.filter(e => e.name && e.name !== "." && e.name !== ".." &&
      !/[\/\\\x00-\x1f]/.test(e.name) && !e.name.endsWith(".part") && !e.name.startsWith(".studio"))
      .sort((a, b) => Number(!!b.dir) - Number(!!a.dir) || a.name.localeCompare(b.name));
  },
  async refresh(quiet) {
    if (!dev.connected) return;
    this.treeInit();
    const generation = this.treeGeneration = (this.treeGeneration || 0) + 1, epoch = dev.epoch;
    const dirs = new Map(), errors = new Map(), pending = [["/", 0]];
    while (pending.length) {
      const [path, depth] = pending.shift();
      if (!dev.connected || generation !== this.treeGeneration || epoch !== dev.epoch) return;
      if (dirs.size >= 128) { errors.set(path, "Explorer folder limit reached (128). Collapse folders and refresh."); break; }
      try {
        const items = this.treeItems(await dev.op(() => dev.ls(path)));
        if (!dev.connected || generation !== this.treeGeneration || epoch !== dev.epoch) return;
        dirs.set(path, items);
        for (const it of items) if (it.dir && this.treeExpanded.has(joinPath(path, it.name))) {
          const child = joinPath(path, it.name);
          if (depth < 31) pending.push([child, depth + 1]);
          else errors.set(child, "Explorer nesting limit reached (32).");
        }
      } catch (e) {
        if (!dev.connected || generation !== this.treeGeneration || epoch !== dev.epoch) return;
        dirs.set(path, []); errors.set(path, e.message);
        if (!quiet) toast("ls " + path + ": " + e.message, "err");
      }
    }
    if (!dev.connected || generation !== this.treeGeneration || epoch !== dev.epoch) return;
    this.treeDirs = dirs; this.treeErrors = errors;
    // A deleted/renamed selected folder must not remain an invisible upload target.
    if (!dirs.has(this.cwd)) this.cwd = "/";
    this.entries = dirs.get(this.cwd) || [];
    this.renderFiles();
    this.refreshStorage();
    await this.syncOpenTabs();
  },
  async toggleFolder(path) {
    this.treeInit();
    if (this.treeExpanded.has(path)) {
      this.treeExpanded.delete(path);
      if (this.cwd === path || this.cwd.startsWith(path + "/")) this.selectFolder(dirName(path));
      this.entries = this.treeDirs.get(this.cwd) || [];
      this.renderFiles();
    } else {
      this.treeExpanded.add(path); this.selectFolder(path);
      this.renderFiles();
      await this.refresh(true);
    }
    this.focusTree(path);
  },
  focusTree(path) {
    const rows = [...$("fileList").querySelectorAll('[role="treeitem"]')];
    const selected = rows.find(r => r.dataset.path === path) || rows[0];
    rows.forEach(r => r.tabIndex = r === selected ? 0 : -1);
    selected?.focus();
  },
  /* Size is not a change token: settings often change without changing length.
   * Read every clean device tab, even in collapsed/unselected directories. */
  async syncOpenTabs() {
    for (const t of this.tabs.slice()) {
      if (!dev.connected || dev.running) return;
      if (!t.path || t.local || t.dirty) continue;
      await this.reloadTab(t);
    }
  },
  async reloadTab(t, idle = false) {
    if (!dev.connected || dev.running || !t.path || t.local || t.dirty || t.reloading) return;
    const epoch = dev.epoch, path = t.path, saved = t.saved;
    const idleSafe = () => !dev.running && !this.workflowBusy && !this.workflowHandoff && dev.mode === "machine";
    t.reloading = true;
    try {
      const data = await dev.op(() => {
        // Recheck once we own the serial queue: never interrupt a new run/REPL.
        if (epoch !== dev.epoch || t.path !== path || dev.running || (idle && !idleSafe())) return null;
        return dev.get(path);
      });
      if (!data || !dev.connected || epoch !== dev.epoch || t.path !== path ||
          !this.tabs.includes(t) || t.saved !== saved) return;
      if (t === this.tab()) ed.stash();
      // Input may have arrived during the download. Do not overwrite drafts,
      // even if a caller has not recomputed the dirty flag yet.
      if (t.dirty || (!t.binary && t.text !== saved)) return;
      if (isText(data)) {
        const text = new TextDecoder().decode(data);
        if (!t.binary && text === t.saved) return;
        Object.assign(t, { text, saved: text, binary: null, readOnly: false });
      } else Object.assign(t, { binary: data, text: "", saved: "", readOnly: true });
      if (t === this.tab()) {
        // Updating a visible file must not steal focus from the console/dialog,
        // reset its caret/scroll, or stash the old editor text over the new copy.
        $("hex").style.display = t.binary ? "block" : "none";
        if (t.binary) $("hex").innerHTML = this.hexDump(t.binary, t.path);
        ed.ta.value = t.text; ed.ta.readOnly = !!t.readOnly;
        ed.refresh(true);
        ed.ta.setSelectionRange(Math.min(t.sel?.[0] || 0, t.text.length), Math.min(t.sel?.[1] || 0, t.text.length));
        ed.ta.scrollTop = t.scroll?.[0] || 0; ed.ta.scrollLeft = t.scroll?.[1] || 0;
        ed.syncScroll();
      }
      this.renderTabs();
    } catch { /* Deleted/unreadable files retain their last editor copy. */ }
    finally { delete t.reloading; }
  },
  async pollOpenFile(periodic = false) {
    if (periodic && !store.get("liveFileRefresh", false)) return;
    // Machine-mode reads let scheduled callbacks keep running. Never switch a
    // REPL/unknown connection to machine mode or interrupt a foreground script.
    if (document.hidden || !dev.connected || dev.running || dev.pending ||
        this.workflowBusy || this.workflowHandoff || dev.mode !== "machine") return;
    const t = this.tab();
    if (t) await this.reloadTab(t, true);
  },
  /* The upload target folder changed: the storage bar follows it at once (each mount -
   * "/" in RRAM, "/ext" on an SPI flash, "/SD:" ... - has its own size). */
  selectFolder(path) {
    if (this.cwd === path) return;
    this.cwd = path;
    this.refreshStorage();
  },
  async refreshStorage() {
    // Several folders can be clicked before the device answers: only the answer for the
    // folder selected last may update the bar (an older df would show the other drive).
    const dir = this.cwd, seq = (this.storageSeq = (this.storageSeq || 0) + 1);
    try {
      const r = await dev.op(() => dev.cmd("df " + dir));
      if (seq !== this.storageSeq || dir !== this.cwd) return;   // a newer refresh owns the bar
      const t = new TextDecoder().decode(r.out);
      const m = /^(\S+) (\S+) (\d+) KB total, (\d+) KB used, (\d+) KB free/m.exec(t);
      if (r.status === "OK" && m) {
        const total = +m[3] * 1024, used = +m[4] * 1024, pct = total ? (used / total) * 100 : 0;
        $("stLabel").textContent = `Storage · ${m[1]} · ${m[2]}`;   // mount and format: "/ext · littlefs"
        $("stText").textContent = `${fmtBytes(total - used)} free of ${fmtBytes(total)}`;
        $("stBar").style.width = Math.max(1, pct).toFixed(1) + "%";
        $("stBarWrap").classList.toggle("full", pct > 90);
        this.storage = { dir, free: total - used };
      } else { $("stLabel").textContent = "Storage"; $("stText").textContent = "size unknown"; this.storage = null; }
    } catch {}
    // Filesystem failure must not suppress memory telemetry.
    await this.refreshMemory();
  },
  memoryText(text) {
    const data = this.memoryData(text);
    return data ? data.detail : "Memory report unavailable";
  },
  memorySummary(text) {
    const data = this.memoryData(text);
    return data ? data.summary : "Memory report unavailable";
  },
  memoryData(text) {
    const policy = /^pool_policy (on_demand|acquire_at_start|static)$/m.exec(text);
    const budget = /^vm_budget (\d+) total, (\d+) used, (\d+) free, (\d+) growth_estimate/m.exec(text);
    const headroom = /^native_headroom (\d+) free, (\d+) reserve, (\d+) available, (\d+) largest_region/m.exec(text);
    const logical = /^heap (\d+) bytes in use, peak (\d+)/m.exec(text);
    const backing = /^pool_backing (\d+) committed, (\d+) limit, (\d+) regions/m.exec(text);
    const pool = /^pool (\d+) total, (\d+) used, (\d+) peak, (\d+) free, (\d+) largest/m.exec(text);
    const device = /^device_heap (\d+) total, (\d+) used, (\d+) free, (\d+) minimum_free, (\d+) largest/m.exec(text);
    const stack = /^stack (\d+) used, (\d+) allocated, (\d+) peak, (\d+) limit/m.exec(text);
    const frames = /^frames (\d+) used, (\d+) allocated, (\d+) peak, (\d+) limit/m.exec(text);
    const limit = /^vm_limit (\d+)/m.exec(text);
    if (!logical && !pool && !device) return null;
    const bytes = n => `${Number(n).toLocaleString("en-US")} B`;
    // Firmware combines backed space, reserve-aware growth and allocation cap.
    // Do not invent growth from device free or the configured cap on old firmware.
    const estimated = !!(budget && backing && (!policy || policy[1] === "on_demand"));
    const summary = policy && pool ? `VM heap: ${bytes(pool[2])} / ${bytes(pool[1])}` : budget
      ? `VM budget${estimated ? " (estimate)" : ""}: ${bytes(budget[2])} / ${bytes(budget[1])}`
      : pool ? `VM heap: ${bytes(pool[2])} / ${bytes(pool[1])}` : "VM heap capacity unavailable";
    const lines = ["Memory snapshot", summary];
    if (policy) lines.push(`Heap policy: ${{on_demand: "Grow on demand", acquire_at_start: "Acquire at startup (fixed owned capacity)", static: "Static buffer (fixed owned capacity)"}[policy[1]]}`,
      "Heap total is physically owned allocator space; total minus used equals Pool free. Main-VM allocation limits and contiguous-block requirements still apply.");
    if (budget) {
      lines.push(`Budget free${estimated ? " (estimate)" : ""}: ${bytes(budget[3])}`);
      if (estimated) lines.push(`Additional pool growth (estimate): ${bytes(budget[4])}`,
        "Growth is not reserved: native allocations, SDK overhead and fragmentation can reduce it.");
    } else if (pool && (!policy || policy[1] === "on_demand")) lines.push("Backed pool only: additional usable SRAM unknown. Update firmware and enable headroom telemetry.");
    if (headroom) lines.push(`Native growth guard: ${bytes(headroom[2])} · native free: ${bytes(headroom[1])}`,
      `Native backing headroom: ${bytes(headroom[3])} · largest next region: ${bytes(headroom[4])}`);
    if (pool) {
      lines.push(`Pool peak: ${bytes(pool[3])}`, `Pool free: ${bytes(pool[4])} · largest: ${bytes(pool[5])}`);
    } else lines.push("VM pool capacity unavailable (legacy/custom firmware)");
    if (logical) lines.push(`VM tracked: ${bytes(logical[1])} · peak: ${bytes(logical[2])}`);
    if (limit) lines.push(`VM allocation limit: ${+limit[1] ? bytes(limit[1]) : "unlimited"}`);
    if (stack) lines.push(`Stack slots: ${stack[1]} used · ${stack[2]} allocated · peak ${stack[3]} · max ${stack[4]}`);
    if (frames) lines.push(`Call frames: ${frames[1]} used · ${frames[2]} allocated · peak ${frames[3]} · max ${frames[4]}`);
    if (backing) lines.push(`Pool backing: ${bytes(backing[1])} committed · ceiling: ${bytes(backing[2])} · regions: ${backing[3]}`);
    if (device) lines.push(`Device heap: ${bytes(device[2])} / ${bytes(device[1])}`, `Device free: ${bytes(device[3])} · minimum: ${bytes(device[4])}`, `Device largest: ${bytes(device[5])}`, "Device includes reserved VM pool; not additive.");
    else lines.push("Device heap unavailable on this firmware");

    return { summary, detail: lines.join("\n") };
  },
  renderMemory(text, title) {
    const node = $("memInfo");
    this.memReportText = text || "";
    this.memReportTitle = title || "";
    if (!text) this.memExpanded = false;
    node.textContent = text ? (this.memExpanded ? this.memoryText(text) : this.memorySummary(text)) : "Memory report unavailable";
    node.title = text ? `${this.memExpanded ? "Click to collapse." : "Click to expand."} ${title}` : (title || "");
    node.classList?.toggle("expandable", !!text);
    node.classList?.toggle("expanded", !!text && this.memExpanded);
    if ("tabIndex" in node) node.tabIndex = text ? 0 : -1;
  },
  toggleMemoryInfo() {
    if (!this.memReportText) return;
    this.memExpanded = !this.memExpanded;
    this.renderMemory(this.memReportText, this.memReportTitle);
  },
  async refreshMemory() {
    if (!dev.connected) return;
    try {
      const mm = await dev.op(() => dev.cmd("mem"));
      if (!dev.connected) return;
      const title = "Snapshot: " + new Date().toLocaleTimeString() + ". With policy-aware firmware, VM heap is used / physically owned usable pool capacity: total minus used equals Pool free. Startup pools keep their capacity until runtime stop; on-demand pools may grow or trim. Estimated growth stays in expanded details and is not guaranteed. VM allocation limits also apply. Legacy reports show backed capacity only: Total minus used equals pool free. See expanded details for native guard, growth estimate and largest block. Free is aggregate allocator space, not single-object payload. Device heap includes SDK, drivers and pool backing, but not static RAM. Refresh to resample; this is not a live meter.";
      this.renderMemory(mm.status === "OK" ? new TextDecoder().decode(mm.out) : "", title);
    } catch {
      if (dev.connected) { this.renderMemory("", ""); $("memInfo").textContent = "Memory report unavailable (refresh failed)"; }
    }
  },
  renderFiles() {
    this.treeInit();
    const crumbs = $("crumbs"), parts = this.cwd.split("/").filter(Boolean);
    let html = `<a data-p="/" title="Upload / new-file target: device root">${icon("chip")}</a>`, acc = "";
    for (const p of parts) { acc += "/" + p; html += `<span>/</span><a data-p="${esc(acc)}">${esc(p)}</a>`; }
    crumbs.innerHTML = html;
    crumbs.querySelectorAll("a").forEach(a => a.onclick = () => this.cd(a.dataset.p));
    const list = $("fileList"), focused = list.querySelector(':focus')?.dataset.path;
    list.setAttribute("role", "tree"); list.setAttribute("aria-label", "Device files");
    if (!dev.connected) { list.innerHTML = `<div class="empty"><b>No device connected</b><br>Connect a board running MicroCS to browse its files.</div>`; return; }
    list.innerHTML = "";
    const append = (folder, depth) => {
      if (depth > 32) return;
      const items = this.treeDirs.get(folder) || [];
      for (const it of items) {
        const path = joinPath(folder, it.name), ext = extOf(it.name), expanded = it.dir && this.treeExpanded.has(path);
        const kind = it.dir ? "dir" : ext === "cs" ? "cs" : ext === "mcsb" ? "img" : "txt";
        const row = document.createElement("div");
        row.className = "file" + (this.tab()?.path === path ? " active" : "") + (it.dir && this.cwd === path ? " selected-folder" : "");
        row.dataset.path = path; row.dataset.dir = String(!!it.dir); row.dataset.parent = folder;
        row.setAttribute("role", "treeitem"); row.setAttribute("aria-level", depth + 1);
        row.setAttribute("aria-selected", String(this.tab()?.path === path));
        if (it.dir) row.setAttribute("aria-expanded", String(expanded));
        row.tabIndex = -1; row.title = path; row.style.paddingLeft = (4 + depth * 16) + "px";
        row.innerHTML = `<span class="twisty${it.dir ? " branch" : ""}" aria-hidden="true"></span>` +
          `<span class="ficon ${kind}">${icon(it.dir ? "folder" : kind === "cs" ? "code" : kind === "img" ? "chip" : "file")}</span>` +
          `<span class="name">${esc(it.name)}</span>` + (it.dir ? "" : `<span class="size">${fmtBytes(it.size)}</span>`) +
          `<span class="acts">${kind === "cs" || kind === "img" ? `<button data-a="run" title="Run">${icon("play")}</button>` : ""}` +
          (it.dir ? "" : `<button data-a="dl" title="Download">${icon("download")}</button>`) +
          `<button data-a="mv" title="Rename / move">${icon("edit")}</button><button data-a="rm" class="del" title="Delete">${icon("trash")}</button></span>`;
        row.onclick = e => {
          const action = e.target.closest("button")?.dataset.a;
          if (action === "run") this.runFilePath(path);
          else if (action === "dl") this.downloadPath(path);
          else if (action === "mv") this.rename(path);
          else if (action === "rm") this.remove(path, it.dir);
          else if (it.dir) this.toggleFolder(path);
          else { this.selectFolder(folder); this.entries = this.treeDirs.get(folder) || []; this.openPath(path, it.size); }
        };
        row.onfocus = () => { list.querySelectorAll('[role="treeitem"]').forEach(r => r.tabIndex = r === row ? 0 : -1); };
        row.onkeydown = e => {
          if (e.target !== row || !["ArrowUp", "ArrowDown", "ArrowLeft", "ArrowRight", "Home", "End", "Enter", " "].includes(e.key)) return;
          e.preventDefault();
          const rows = [...list.querySelectorAll('[role="treeitem"]')], i = rows.indexOf(row);
          if (e.key === "ArrowUp" || e.key === "ArrowDown") this.focusTree(rows[Math.max(0, Math.min(rows.length - 1, i + (e.key === "ArrowUp" ? -1 : 1)))].dataset.path);
          else if (e.key === "Home" || e.key === "End") this.focusTree(rows[e.key === "Home" ? 0 : rows.length - 1].dataset.path);
          else if (e.key === "ArrowRight") {
            if (it.dir && !expanded) this.toggleFolder(path);
            else if (it.dir && rows[i + 1]?.dataset.parent === path) this.focusTree(rows[i + 1].dataset.path);
          } else if (e.key === "ArrowLeft") {
            if (expanded) this.toggleFolder(path); else this.focusTree(folder);
          } else row.click();
        };
        row.oncontextmenu = e => { e.preventDefault(); this.fileMenu(e.clientX, e.clientY, path, it, kind); };
        list.appendChild(row);
        if (expanded) append(path, depth + 1);
      }
      if (this.treeErrors.has(folder)) {
        const error = document.createElement("div"); error.className = "tree-error";
        error.style.paddingLeft = (20 + depth * 16) + "px";
        error.textContent = this.treeErrors.get(folder) + " — Refresh to retry."; list.appendChild(error);
      }
    };
    append("/", 0);
    if (!list.children.length) list.innerHTML = `<div class="empty"><b>Device root is empty</b><br>Drop files here, or create one with the buttons above.</div>`;
    const rows = [...list.querySelectorAll('[role="treeitem"]')];
    const target = rows.find(r => r.dataset.path === focused) || rows.find(r => r.dataset.path === this.tab()?.path) || rows[0];
    if (target) { target.tabIndex = 0; if (focused) target.focus(); }
  },
  fileMenu(x, y, path, it, kind) {
    const items = [{ header: baseName(path) }];
    if (it.dir) items.push({ label: "Open folder", icon: "folder", run: () => this.cd(path) });
    else {
      items.push({ label: "Open in editor", icon: "edit", run: () => this.openPath(path, it.size) });
      if (kind === "cs" || kind === "img") items.push({ label: "Run file", icon: "play", run: () => this.runFilePath(path) });
      if (kind === "cs" && path !== "/main.cs") items.push({ label: "Run at boot (copy to /main.cs)", icon: "boot", run: () => this.copyTo(path, "/main.cs") });
      items.push({ label: "Download", icon: "download", run: () => this.downloadPath(path) });
      items.push({ label: "Duplicate", icon: "copy", run: () => this.duplicate(path) });
    }
    items.push({ label: "Rename / move", icon: "edit", run: () => this.rename(path) });
    items.push({ label: "Copy path", icon: "copy", run: () => navigator.clipboard?.writeText(path) });
    items.push("-", { label: "Delete", icon: "trash", danger: true, run: () => this.remove(path, it.dir) });
    Menu.show(x, y, items);
  },
  cd(path) {
    this.treeInit(); this.cwd = normPath(path);
    let folder = this.cwd;
    while (folder !== "/") { this.treeExpanded.add(folder); folder = dirName(folder); }
    this.refresh();
  },
  checkName(path) {
    if (/\s/.test(path)) { toast("Names cannot contain spaces (the shell protocol separates arguments with spaces).", "err", 5000); return false; }
    if (path.length > 100) { toast("Path too long.", "err"); return false; }
    return true;
  },
  /* a new file must not silently replace one on the device (Add template -> Save as main.cs) */
  async confirmReplace(path) {
    let list = null;
    try { list = await dev.op(() => dev.ls(dirName(path))); } catch { return true; }   // folder missing: put creates the file
    const e = (list || []).find((x) => x.name === baseName(path));
    if (!e) return true;
    if (e.dir) { toast(`${path} is a folder`, "err"); return false; }
    return !!(await dialog({ title: "Replace file?", text: `${path} already exists on the device (${e.size ?? "?"} bytes). Replace it?`, ok: "Replace", danger: true }));
  },
  async newFile() {
    const name = await dialog({ title: "New file", text: `Create a file in ${this.cwd}`, value: "app.cs", select: [0, 3], ok: "Create" });
    if (!name) return;
    const path = normPath(name.startsWith("/") ? name : joinPath(this.cwd, name));
    if (!this.checkName(path)) return;
    if (this.entries.some((e) => joinPath(this.cwd, e.name) === path)) return this.openPath(path);
    const text = extOf(path) === "cs" ? `// ${baseName(path)}\nConsole.WriteLine("Hello from ${baseName(path)}");\n` : "";
    try {
      await dev.op(() => dev.put(path, enc.encode(text)));
      await this.refresh(true);
      this.openTab({ path, text, saved: text });
    } catch (e) { toast("Create failed: " + e.message, "err"); }
  },
  async newDir() {
    const name = await dialog({ title: "New folder", text: `Create a folder in ${this.cwd}`, value: "scripts", ok: "Create" });
    if (!name) return;
    const path = normPath(name.startsWith("/") ? name : joinPath(this.cwd, name));
    if (!this.checkName(path)) return;
    try { await dev.op(() => dev.check("mkdir " + path)); this.refresh(); } catch (e) { toast("mkdir: " + e.message, "err"); }
  },
  async rename(path) {
    const to = await dialog({ title: "Rename / move", text: "New name or full path", value: path, select: [path.lastIndexOf("/") + 1, path.length - (extOf(path) ? extOf(path).length + 1 : 0)], ok: "Rename" });
    if (!to) return;
    const dst = normPath(to.startsWith("/") ? to : joinPath(dirName(path), to));
    if (dst === path || !this.checkName(dst)) return;
    try {
      await dev.op(() => dev.check(`mv ${path} ${dst}`));
      for (const t of this.tabs) if (t.path === path || t.path?.startsWith(path + "/")) t.path = dst + t.path.slice(path.length);
      if (this.cwd === path || this.cwd.startsWith(path + "/")) this.cwd = dst + this.cwd.slice(path.length);
      this.treeInit();
      this.treeExpanded = new Set([...this.treeExpanded].map(p => p === path || p.startsWith(path + "/") ? dst + p.slice(path.length) : p));
      let parent = dirName(dst);
      while (parent !== "/") { this.treeExpanded.add(parent); parent = dirName(parent); }
      this.renderTabs(); this.refresh();
      toast(`Renamed to ${dst}`, "ok");
    } catch (e) { toast("Rename failed: " + e.message, "err"); }
  },
  async remove(path, isDir) {
    // A foreground run owns the serial queue (LVGL examples commonly run
    // indefinitely). Do not silently interrupt it or queue a delete behind it.
    const runningAtPrompt = dev.running && !dev.backgroundRun, runAtPrompt = this.activeRunToken, epoch = dev.epoch;
    const detail = isDir ? `The folder ${path} and everything in it will be deleted from the device.` : `${path} will be deleted from the device.`;
    const text = detail + (runningAtPrompt ? " The running script will be stopped before deleting; scheduled jobs may continue." : "");
    const ok = await dialog({ title: `Delete ${baseName(path)}?`, text, ok: "Delete", danger: true });
    if (!ok) return;
    if (!dev.connected || dev.epoch !== epoch) { toast("Delete cancelled: device connection changed.", "err"); return; }
    // A different script may have started while the confirmation was open.
    if (dev.running && !dev.backgroundRun && (!runningAtPrompt || this.activeRunToken !== runAtPrompt)) { toast("Delete cancelled: a different script started. Try again to confirm stopping it.", "err"); return; }
    return this.workflow(async () => {
      try {
        // A run started outside a Studio workflow still needs to release the queue.
        await this.stopForUpload("deleting files");
        if (!dev.connected || dev.epoch !== epoch) throw new Error("Device connection changed");
        await dev.op(async () => {
          if (!dev.connected || dev.epoch !== epoch) throw new Error("Device connection changed");
          const rmTree = async (p, dir) => {
            if (!dev.connected || dev.epoch !== epoch) throw new Error("Device connection changed");
            if (dir) for (const c of await dev.ls(p)) await rmTree(joinPath(p, c.name), c.dir);
            await dev.check("rm " + p);
          };
          await rmTree(path, isDir);
        });
        for (const t of this.tabs) if (t.path === path || t.path?.startsWith(path + "/")) { t.dirty = true; t.saved = null; }
        this.renderTabs(); this.refresh();
        toast(`Deleted ${path}`, "ok");
      } catch (e) { this.refresh(true); throw new Error("Delete failed: " + e.message); }
    }, "deleting files");
  },
  async upload(files) {
    if (!dev.connected) return toast("Connect a device first.", "err");
    for (const f of files) {
      const name = f.name.replace(/\s+/g, "_");
      const path = joinPath(this.cwd, name);
      const data = new Uint8Array(await f.arrayBuffer());
      try {
        await this.transfer(`↑ ${name}`, (prog) => this.putReliable(path, data, prog));
        term.line(`uploaded ${path} (${fmtBytes(data.length)})`, "sys");
        const t = this.tabs.find((t) => t.path === path);
        if (t && !t.dirty && isText(data)) { t.text = t.saved = new TextDecoder().decode(data); if (t === this.tab()) ed.open(t); }
      } catch (e) { toast(`Upload of ${name} failed: ${e.message}`, "err", 6000); break; }
    }
    this.refresh(true);
  },
  /* refuse a write that cannot fit before sending it (the device checks too: `put` answers
   * "not enough space"). Free space comes from the last df; the file it replaces counts as free. */
  checkSpace(path, size) {
    const st = this.storage;
    if (!st || dirName(path) !== this.cwd || st.dir !== this.cwd) return;
    const old = this.entries.find((e) => !e.dir && e.name === baseName(path));
    const avail = st.free + (old ? old.size : 0) + 4096;   // flash filesystems report free space in whole blocks
    if (size > avail) throw new Error(`not enough space on the device: ${baseName(path)} needs ${fmtBytes(size)}, ${fmtBytes(Math.max(0, avail - 4096))} free. Delete some files first.`);
  },
  async stopForUpload(action = "uploading") {
    if (dev.backgroundRun) return; // application owns its own task, not this transfer
    if (!dev.running) return;
    term.line(`— stopping the running script before ${action} —`, "sys");
    await dev.stop();                 // out of band: the run owns the operation queue
    const end = Date.now() + 4000;
    while (dev.running && dev.connected && Date.now() < end) await sleep(20);
    if (!dev.connected) throw new Error("Disconnected");
    if (dev.running) throw new Error(`The script did not stop. Press Stop or reset the board before ${action}.`);
  },
  /* uploads go through the device's UART buffer: retry slower if bytes were lost */
  async putReliable(path, data, prog) {
    await this.stopForUpload();
    this.checkSpace(path, data.length);
    try { return await dev.op(() => dev.put(path, data, prog)); }
    catch (e) {
      if (/out of memory|I\/O error/i.test(e.message)) {
        // Saving normally preserves the app. Recovery is destructive to live
        // app state, so require explicit consent rather than resetting silently.
        if (this.capabilities?.get("Runtime.Replace") !== true) {
          throw new Error(e.message + ". Native filesystem memory may be exhausted. Reset the board or leave more native RAM; VM free space cannot fund native allocations.");
        }
        const retry = await dialog({ title: "Device upload failed", text: e.message + ". Unload the current application and retry once? This stops its timers, peripherals and globals, but preserves files and this connection. A fixed VM pool stays reserved; persistent native OOM requires more native headroom.", ok: "Unload app and retry" });
        if (!retry) throw e;
        await this.prepareRun();
        return dev.op(() => dev.put(path, data, prog));
      }
      if (!/timed out|did not answer|stalled/i.test(e.message)) throw e;
      term.line("upload stalled - retrying slower", "warn");
      return dev.op(() => dev.put(path, data, prog, 128, 12));
    }
  },
  async transfer(label, fn) {
    const x = $("xfer");
    $("xferName").textContent = label; $("xferPct").textContent = "0%"; $("xferBar").style.width = "0";
    x.classList.add("show");
    const prog = (a, b) => { const p = b ? Math.round((a / b) * 100) : 100; $("xferPct").textContent = `${fmtBytes(a)} · ${p}%`; $("xferBar").style.width = p + "%"; };
    try { return await fn(prog); } finally { setTimeout(() => x.classList.remove("show"), 500); }
  },
  async fetchFile(path) { return this.transfer(`↓ ${baseName(path)}`, (prog) => dev.op(() => dev.get(path, prog))); },
  async downloadPath(path) {
    try { download(baseName(path), await this.fetchFile(path)); } catch (e) { toast("Download failed: " + e.message, "err"); }
  },
  async copyTo(src, dst) {
    try {
      const t = this.tabs.find((t) => t.path === src);
      const data = t && !t.binary ? enc.encode(t.text) : await this.fetchFile(src);
      this.checkSpace(dst, data.length);
      await dev.op(() => dev.put(dst, data));
      toast(`Copied to ${dst}`, "ok"); this.refresh(true);
    } catch (e) { toast("Copy failed: " + e.message, "err"); }
  },
  async duplicate(path) {
    const e = extOf(path), stem = e ? path.slice(0, -(e.length + 1)) : path;
    const to = await dialog({ title: "Duplicate", text: "Copy to", value: `${stem}_copy${e ? "." + e : ""}`, ok: "Copy" });
    if (to) { const dst = normPath(to); if (this.checkName(dst)) this.copyTo(path, dst); }
  },

  /* ---------- tabs */
  languageSource(primary, active) {
    const extra = this.tabs.filter(t => t !== active && !t.binary && /\.cs$/i.test(t.path || t.name || ""))
      .map(t => t.text).filter(Boolean);
    return extra.length ? primary + Lang.FILE_BOUNDARY + extra.join(Lang.FILE_BOUNDARY) : primary;
  },
  workspaceNamespaces() {
    const out = new Set();
    for (const t of this.tabs) if (!t.binary && /\.cs$/i.test(t.path || t.name || ""))
      for (const ns of Lang.declaredNamespaces(t.text)) out.add(ns);
    return [...out];
  },
  tab() { return this.tabs.find((t) => t.id === this.active) || null; },
  openTab({ path = null, text = "", saved = null, binary = null, local = false, name = null }) {
    if (path && !local) {
      path = normPath(path);
      const have = this.tabs.find(t => !t.local && t.path && normPath(t.path) === path);
      if (have) { this.activate(have.id); return have; } // never replace an existing draft
    }
    const t = { id: Math.random().toString(36).slice(2), path, name, text, saved, binary, local, readOnly: !!binary, dirty: saved === null || saved !== text };
    if (binary) t.dirty = false;
    this.tabs.push(t);
    this.activate(t.id);
    return t;
  },
  activate(id) {
    if (this.tab()) ed.stash();
    this.active = id;
    const t = this.tab();
    $("welcome").style.display = t ? "none" : "grid";
    $("hex").style.display = t?.binary ? "block" : "none";
    if (t?.binary) $("hex").innerHTML = this.hexDump(t.binary, t.path);
    if (t) ed.open(t);
    this.renderTabs(); this.renderFiles(); this.updateButtons();
    $("sbFile").textContent = t ? (t.path || t.name || "untitled") + (t.local ? " (this computer)" : "") : "";
  },
  async closeTab(id) {
    const t = this.tabs.find((x) => x.id === id);
    if (!t) return;
    if (t.dirty && t.text.trim()) {
      const ok = await dialog({ title: "Discard changes?", text: `${t.path || t.name || "This file"} has unsaved changes.`, ok: "Discard", danger: true });
      if (!ok) return;
    }
    const i = this.tabs.indexOf(t);
    this.tabs.splice(i, 1);
    this.saveDrafts();
    if (this.active === id) { ed.tab = null; this.activate(this.tabs[Math.min(i, this.tabs.length - 1)]?.id || null); }
    else this.renderTabs();
  },
  renderTabs() {
    this.saveDrafts();
    const tl = $("tablist");
    tl.innerHTML = "";
    for (const t of this.tabs) {
      t.dirty = !t.binary && (t.saved === null || t.saved !== t.text);
      const d = document.createElement("div");
      d.className = "tab" + (t.id === this.active ? " active" : "") + (t.dirty ? " dirty" : "");
      const nm = t.path ? baseName(t.path) : t.name || "untitled";
      d.setAttribute("role", "tab"); d.setAttribute("aria-selected", String(t.id === this.active));
      d.tabIndex = t.id === this.active ? 0 : -1; d.dataset.tabId = t.id;
      d.onkeydown = e => {
        if (!["ArrowLeft", "ArrowRight", "Home", "End"].includes(e.key)) return;
        e.preventDefault(); const index = this.tabs.indexOf(t), n = this.tabs.length;
        const next = e.key === "Home" ? 0 : e.key === "End" ? n - 1 : (index + (e.key === "ArrowRight" ? 1 : n - 1)) % n;
        this.activate(this.tabs[next].id);
        tl.querySelector('[data-tab-id="' + this.active + '"]')?.focus();
      };
      d.title = (t.path || nm) + (t.local ? " (on this computer)" : "");
      d.innerHTML = `<span class="ficon ${t.binary ? "img" : "cs"}">${icon(t.binary ? "chip" : "code")}</span><span class="tname">${esc(nm)}</span><button class="x" title="Close" aria-label="Close ${esc(nm)}" tabindex="-1">${icon("x")}</button>`;
      d.onclick = (e) => { if (e.target.closest(".x")) this.closeTab(t.id); else { this.activate(t.id); this.pollOpenFile(); } };
      d.onauxclick = (e) => { if (e.button === 1) this.closeTab(t.id); };
      tl.appendChild(d);
    }
    document.dispatchEvent(new Event("studio:tabs"));
    this.updateButtons();
  },
  async openPath(path, size) {
    path = normPath(path);
    const epoch = dev.epoch, key = epoch + ":" + path;
    const opening = this.openingFiles || (this.openingFiles = new Map());
    if (opening.has(key)) return opening.get(key);
    // Install one in-flight operation for each canonical path and connection.
    // Repeated clicks share the dialog/download instead of queueing duplicates.
    const task = (async () => {
      const have = this.tabs.find(t => !t.local && t.path && normPath(t.path) === path);
      if (have) {
        this.activate(have.id);
        if (!have.dirty) await this.reloadTab(have);
        return have;
      }
      if (!dev.connected) return;
      if (size > 512 * 1024 && !(await dialog({ title: "Large file", text: `${baseName(path)} is ${fmtBytes(size)}. Downloading it over serial may take a while.`, ok: "Open anyway" }))) return;
      if (!dev.connected || dev.epoch !== epoch) return;
      try {
        const data = await this.fetchFile(path);
        if (!dev.connected || dev.epoch !== epoch) return; // stale device reply
        if (isText(data)) { const text = new TextDecoder().decode(data); return this.openTab({ path, text, saved: text }); }
        return this.openTab({ path, binary: data, text: "", saved: "" });
      } catch (e) { if (dev.connected && dev.epoch === epoch) toast(`Cannot open ${path}: ${e.message}`, "err"); }
    })();
    opening.set(key, task);
    try { return await task; }
    finally { if (opening.get(key) === task) opening.delete(key); }
  },
  hexDump(b, path) {
    const n = Math.min(b.length, 64 * 1024);
    let s = `<b>${esc(path || "")} · ${fmtBytes(b.length)} · ${extOf(path || "") === "mcsb" ? "MicroCS bytecode image - run it, or download it" : "binary file"}${n < b.length ? " · first 64 KB" : ""}</b>\n\n`;
    for (let i = 0; i < n; i += 16) {
      const row = b.subarray(i, Math.min(i + 16, n));
      const hex = [...row].map((x) => x.toString(16).padStart(2, "0")).join(" ").padEnd(48);
      const asc = [...row].map((x) => (x >= 32 && x < 127 ? String.fromCharCode(x) : ".")).join("");
      s += `<b>${i.toString(16).padStart(8, "0")}</b>  ${hex}  ${esc(asc)}\n`;
    }
    return s;
  },
  newScratch(tpl) {
    const name = tpl ? tpl.file : `untitled-${this.untitled++}.cs`;
    this.openTab({ name, text: tpl ? tpl.text : "", saved: null });
  },
  async saveOne(t = this.tab(), options = {}) {
    if (!t || t.binary) return false;
    ed.stash();
    if (t.local && !dev.connected) { download(t.name || "file.cs", enc.encode(t.text)); t.saved = t.text; this.renderTabs(); return true; }
    if (!dev.connected) { toast("Connect a device to save there (or use ⋯ → Download).", "err"); return false; }
    try { await this.stopForUpload(); }
    catch (e) { toast(e.message, "err", 6000); return false; }
    if (!t.path || t.local) {
      const sug = joinPath(options.project ? this.projectRoot() : this.cwd, (t.name || "app.cs").replace(/\s+/g, "_"));
      const ext = extOf(sug);
      const p = await dialog({ title: "Save to device", text: "Path on the device", value: sug, select: [sug.lastIndexOf("/") + 1, sug.length - (ext ? ext.length + 1 : 0)], ok: "Save" });
      if (!p) return false;
      const path = normPath(p.startsWith("/") ? p : joinPath(this.cwd, p));
      if (!this.checkName(path)) return false;
      if (this.tabs.some(other => other !== t && !other.local && other.path === path)) { toast("That path is already open in another tab: " + path, "err"); return false; }
      if (options.project && !this.inProject(path)) { toast("Save project files inside " + this.projectRoot(), "err"); return false; }
      if (!(await this.confirmReplace(path))) return false;
      t.path = path; t.local = false; t.name = null;
    }
    const text = t.text;
    try {
      await this.transfer(`↑ ${baseName(t.path)}`, (prog) => this.putReliable(t.path, enc.encode(text), prog));
      t.saved = text;
      this.renderTabs();
      $("sbFile").textContent = this.tab()?.path || t.path;
      if (options.refresh !== false && dirName(t.path) === this.cwd) this.refresh(true);
      return true;
    } catch (e) { toast("Save failed: " + e.message, "err", 6000); return false; }
  },

  setProjectMode(project) {
    this.projectMode = !!project;
    store.set("projectMode", this.projectMode); // best effort; never the live authority
    $("runMode").value = this.projectMode ? "project" : "file";
    this.updateButtons();
    // Switching controls future actions, not already scheduled jobs. Stop is explicit.
  },
  projectRoot() { return normPath(this.projectFolder); },
  projectConfig() { return joinPath(this.projectRoot(), "jobs.cfg"); },
  inProject(path) { const root = this.projectRoot(); return !!path && (root === "/" || path.startsWith(root + "/")); },
  async configureProject() {
    const root = await dialog({ title: "Project settings", text: "Device project folder. It must contain jobs.cfg with absolute .cs paths. F5 runs only those configured jobs; Run file stays independent.", value: this.projectRoot(), ok: "Use project" });
    if (root === null || root === false || !root) return;
    const path = normPath(root.startsWith("/") ? root : "/" + root);
    if (!this.checkName(path === "/" ? "/jobs.cfg" : path)) return;
    this.projectFolder = path; store.set("projectRoot", path); this.setProjectMode(true);
    this.updateButtons(); toast("Project: " + this.projectConfig());
  },
  async workflow(action, stopReason = "uploading") {
    if (this.workflowHandoff || this.workflowBusy && !dev.running) {
      toast("A save/build/run action is already in progress."); return false;
    }
    if (this.workflowBusy) {
      // Reserve the next action before interrupting the run. Keep busy true until
      // that action takes ownership: polling the old flag exposed a false-idle gap.
      this.workflowHandoff = true;
      const previous = this.workflowDone;
      try {
        await this.stopForUpload(stopReason);
        if (previous) await previous;
      } catch (e) {
        this.workflowHandoff = false;
        this.workflowBusy = !!this.workflowDone;
        this.updateButtons(); toast(e.message, "err"); return false;
      }
      this.workflowHandoff = false;
    }
    let complete;
    this.workflowDone = new Promise(resolve => { complete = resolve; });
    this.workflowCancelled = false;
    this.workflowBusy = true; this.updateButtons(); ed.sigHide(); ed.hoverHide(); ed.hideComplete();
    try { return await action(); }
    catch (e) { toast(e.message, "err", 7000); term.line("✗ " + e.message, "err"); return false; }
    finally {
      // Also resample after failed check/build/OOM and cancelled actions. A
      // success-only refresh left the previous (often much lower) peak visible.
      if (dev.connected && !dev.running) await this.refreshMemory?.();
      this.workflowDone = null;
      this.workflowBusy = !!this.workflowHandoff;
      this.updateButtons(); complete();
    }
  },
  async checkScripts(paths, requireCheck = false) {
    if (!paths.length) return;
    if (this.compileCheck === false) {
      if (requireCheck) throw new Error("Project mode requires compile-only checks. Update firmware, or use File mode.");
      term.line("— saved without compile-only validation: legacy firmware has no check command. Run compiles only the selected file —", "warn");
      return;
    }
    term.line(`— compiling ${paths.length} script${paths.length === 1 ? "" : "s"} (no execution) —`, "sys");
    for (const path of [...new Set(paths)].sort()) {
      if (this.workflowCancelled) throw new Error("Save/build cancelled.");
      const r = await dev.op(() => dev.cmd("check " + path, { idle: 0 }));
      if (r.status !== "OK") {
        const detail = new TextDecoder().decode(r.out).trim();
        if (/unknown command/i.test(r.status)) {
          this.compileCheck = false;
          if (requireCheck) throw new Error("Project mode requires compile-only checks. Update firmware, or use File mode.");
          term.line("— saved without compile-only validation: older firmware has no check command. No scripts were executed —", "warn");
          return;
        }
        const tab = this.tabs.find(t => !t.local && t.path === path);
        if (tab) { this.activate(tab.id); const m = /\((\d+),\d+\)/.exec(detail + r.status); if (m) ed.setError(+m[1]); }
        throw new Error("Build failed: " + path + "\n" + (detail || r.status.replace(/^ERR /, "")));
      }
    }
    this.compileCheck = true;
    term.line("✓ build checks passed", "ok");
  },
  async projectScripts() {
    const result = [], dirs = [this.projectRoot()], seen = new Set();
    while (dirs.length) {
      const dir = dirs.shift(); if (seen.has(dir)) continue; seen.add(dir);
      if (seen.size > 128) throw new Error("Project has too many folders (limit 128).");
      for (const f of await dev.op(() => dev.ls(dir))) {
        if (!f.name || f.name === "." || f.name === ".." || /[\/\\\r\n]/.test(f.name)) continue;
        const path = joinPath(dir, f.name);
        if (f.dir) { if (!f.name.startsWith(".")) dirs.push(path); }
        else if (/\.cs$/i.test(path) && !f.name.startsWith(".studio")) result.push(path);
        if (result.length > 512) throw new Error("Project has too many C# files (limit 512).");
      }
    }
    return result;
  },
  async prepareRun() {
    if (this.capabilities?.get("Runtime.Replace") !== true) {
      term.line("— legacy firmware: automatic app cleanup is unavailable; update firmware to release old timers, peripherals and globals on Run —", "warn");
      return;
    }
    await this.stopForUpload();
    // newapp ends the application task too; the Run that follows starts the new one
    if (dev.backgroundRun) this.releaseBackground();
    const r = await dev.op(() => dev.cmd("newapp", { idle: 0 }));
    if (r.status !== "OK") throw new Error("Cannot replace previous app: " + r.status.replace(/^ERR /, ""));
    this.projectRunning = false;
    term.line("— previous application unloaded; files and device connection preserved —", "sys");
  },
  async saveBuild(target = this.tab(), project = false, replaceApplication = false) {
    ed.stash();
    if (!dev.connected) {
      if (project || !target?.local) throw new Error("Connect a device before building/saving a project.");
      if (store.get("formatOnSave", true) && /\.cs$/i.test(target.path || target.name || "")) {
        if (ed.tab === target) ed.formatDocument(true);
        else target.text = Editor.format(target.text);
      }
      return this.saveOne(target);
    }
    await this.stopForUpload();
    const all = project || store.get("saveAllCs", true);
    const candidates = this.tabs.filter(t => !t.binary && !t.readOnly &&
      (t === target || all && /\.cs$/i.test(t.path || t.name || "") && (!project || !t.path || t.local || this.inProject(t.path)) || project && ((!t.local && t.path === this.projectConfig()) || (!t.path || t.local) && t.name === "jobs.cfg")));
    // Freeze membership, but saveOne snapshots each text only when its upload begins.
    const paths = new Set();
    for (const t of candidates) {
      if (store.get("formatOnSave", true) && /\.cs$/i.test(t.path || t.name || "")) {
        if (ed.tab === t) ed.formatDocument(true);
        else { t.text = Editor.format(t.text); t.dirty = t.saved !== t.text; }
      }
      // Verify against this device, not t.saved: reconnects, scripts and console
      // commands can replace/delete files without changing the editor's saved text.
      const text = t.text;
      let same = false;
      if (t.path && !t.local && (project || text === t.saved)) {
        try {
          const data = await dev.op(() => dev.get(t.path));
          const wanted = enc.encode(text);
          same = data.length === wanted.length && data.every((v, i) => v === wanted[i]);
        } catch (e) {
          if (!/no such|not found|enoent/i.test(e.message)) throw e;
        }
      }
      if (same) { t.saved = text; t.dirty = t.text !== text; this.renderTabs(); }
      else if (!(await this.saveOne(t, { refresh: false, project }))) return false;
      if (paths.has(t.path)) throw new Error("Two open files target the same device path: " + t.path);
      paths.add(t.path);
    }
    // File Run has one entrypoint. Saving other open tabs is independent:
    // checking them here can block this run and focus a different application.
    // The firmware resolves the target's actual namespace dependencies itself.
    const sources = project ? await this.projectScripts()
      : replaceApplication ? (target?.path && /\.cs$/i.test(target.path) ? [target.path] : [])
      : all ? [...paths].filter(p => /\.cs$/i.test(p)) : [];
    if (replaceApplication) await this.prepareRun();
    await this.checkScripts(sources, project);
    ed.stash();
    if (this.workflowCancelled) throw new Error("Save/build cancelled.");
    if (candidates.some(t => t.text !== t.saved)) throw new Error("A file changed during the build. Save/build again before running.");
    // Keep this workflow busy until its existing refresh has finished. Otherwise
    // a late read can replace a clean tab during the next Save/build snapshot.
    await this.refresh(true);
    return true;
  },
  async save(t = this.tab()) {
    const project = this.projectMode; // snapshot before a possible run -> Save handoff
    return this.workflow(() => this.saveBuild(t, project));
  },
  async runFilePath(path) {
    if (!dev.connected) return;
    return this.workflow(async () => {
      if (!(await this.saveBuild(this.tabs.find(t => !t.local && t.path === path) || null, false, true))) return false;
      await this.runPath(path); return true;
    });
  },

  /* ---------- running */
  async runCurrent(selectionOnly, forceFile = false) {
    const t = this.tab(), project = !forceFile && this.projectMode;
    if (!dev.connected || (!t && !project)) return;
    return this.workflow(async () => {
      ed.stash();
      if (selectionOnly) {
        if (!t || t.binary) return false;
        const s = ed.ta.selectionStart, e = ed.ta.selectionEnd;
        const code = s !== e ? ed.ta.value.slice(s, e) : ed.ta.value.slice(ed.lineRange()[0], ed.lineRange()[1]);
        const tmp = "/.studio_run.cs";
        await this.stopForUpload();
        await dev.op(() => dev.put(tmp, enc.encode(code)));
        // On async-LVGL firmware the shell VM has no LVGL: GUI code needs the application task.
        await this.runPath(tmp, "selection", async () => { try { await dev.check("rm " + tmp); } catch {} },
          { background: /\b(lv|LV)_\w/.test(code) });
        return true;
      }
      if (!(await this.saveBuild(project ? null : t, project, true))) return false;
      if (project) {
        await this.stopForUpload();
        const config = this.projectConfig();
        if (dev.backgroundRun) this.releaseBackground();   // the device replaces the running application
        const r = await dev.op(() => dev.cmd("project " + config, { idle: 0 }));
        if (r.status !== "OK") throw new Error("Cannot start " + config + ": " + r.status.replace(/^ERR /, "") + " (Project mode needs current MicroCS firmware.)");
        const out = new TextDecoder().decode(r.out);
        const task = /(?:^|\n)task (\d+)\s*(?:\n|$)/.exec(out);
        if (task) {          // async-LVGL firmware: the jobs run on the application task
          term.line("▶ project " + config + " — jobs.cfg jobs run on the application task", "info");
          const rest = out.slice(0, task.index) + out.slice(task.index + task[0].length);
          if (rest.trim()) term.write(rest);
          this.trackBackground(+task[1]);
        } else {
          this.projectRunning = true;
          term.line("▶ project " + config + " — only jobs.cfg jobs were scheduled", "info");
          term.write(out);
        }
        this.updateButtons();
      } else if (t?.path) await this.runPath(t.path);
      return true;
    });
  },
  async runPath(path, label, after, opts = {}) {
    const background = this.capabilities?.get("Runtime.AsyncRun") === true && (label !== "selection" || opts.background);
    // runbg replaces the running application on the device (it stops it and waits), so
    // Run / F5 while a GUI is up just restarts it, as Run does for a foreground script.
    if (background && dev.backgroundRun) this.releaseBackground();
    if (dev.running) { toast("A script is still running - Stop it first.", "err"); return; }
    if (background) return this.runBackground(path, label, after);
    ed.setError(0);
    const t0 = performance.now();
    const dec = new TextDecoder();
    const runToken = {}; this.activeRunToken = runToken;
    dev.running = true; this.updateButtons();
    $("btnStop").disabled = false;
    let st, tail = "";
    try {
      st = await dev.op(async () => {
        if (store.get("stopJobsOnRun", true)) {        // Scheduler.Every jobs outlive their script: do not stack them run after run
          try {
            const c = await dev.cmd("cancel scripts");
            const n = c.status === "OK" ? +((/cancelled (\d+)/.exec(new TextDecoder().decode(c.out)) || [])[1] || 0) : 0;
            if (n) term.line(`— stopped ${n} job${n > 1 ? "s" : ""} left running by an earlier script —`, "sys");
          } catch (e) { if (e instanceof TimeoutError) throw e; }
        }
        term.line(`▶ run ${label || path}`, "info");
        const r = await dev.cmd("run " + path + (label === "selection" ? " shared" : ""), { onOut: (b) => { const s = dec.decode(b, { stream: true }); tail = (tail + s).slice(-600); term.write(s); plot.feed(s); }, idle: 0 });
        if (after) await after();
        return r;
      });
    } catch (e) { st = { status: "ERR " + e.message }; }
    dev.running = false; if (this.activeRunToken === runToken) this.activeRunToken = null; this.updateButtons();
    const ms = Math.round(performance.now() - t0);
    if (st.status === "OK") term.line(`✓ finished in ${ms} ms`, "ok");
    else {
      const msg = st.status.replace(/^ERR /, "");
      const shown = msg.length > 8 && tail.includes(msg.slice(0, 60));    // the error text was already printed
      term.line(/aborted/i.test(msg) ? "■ stopped" : shown ? `✗ failed after ${ms} ms` : "✗ " + msg, /aborted/i.test(msg) ? "warn" : "err");
      const m = /\((\d+),\d+\)/.exec(msg) || /:line (\d+)/.exec(msg);
      const tab = this.tab();
      if (m && tab && (tab.path === path || label === "selection")) ed.setError(label === "selection" ? 0 : +m[1]);
    }
    await this.refresh(true);
  },
  async runBackground(path, label, after) {
    ed.setError(0);
    term.line(`▶ run ${label || path}`, "info");
    const r = await dev.op(async () => {
      await dev.check("logmode framed");
      return dev.cmd("runbg " + path, { idle: 8000 });   // stops a running application first (up to 3 s)
    });
    if (r.status !== "OK") throw new Error(r.status.replace(/^ERR /, ""));
    const text = new TextDecoder().decode(r.out);
    const m = /(?:^|\n)task (\d+)\s*(?:\n|$)/.exec(text);
    if (!m) throw new Error("Device did not report an application task");
    const startupOutput = text.slice(0, m.index) + text.slice(m.index + m[0].length);
    if (startupOutput.trim()) term.write(startupOutput);
    this.trackBackground(+m[1], after);
  },
  /* forget the tracked application task without waiting for it (it is being replaced) */
  releaseBackground() {
    this.activeRunToken = null; dev.backgroundRun = false; dev.running = false;
    this.updateButtons();
  },
  trackBackground(id, after) {
    const epoch = dev.epoch;
    const token = {}; this.activeRunToken = token;
    dev.backgroundRun = true; dev.running = true; this.updateButtons();
    const app = this;
    (async () => {
      let terminal = "";
      try {
        while (dev.connected && dev.epoch === epoch && app.activeRunToken === token) {
          await sleep(250);
          const state = await dev.op(() => dev.cmd("runstat"));
          if (state.status !== "OK") throw new Error(state.status.replace(/^ERR /, ""));
          const out = new TextDecoder().decode(state.out);
          const line = /(?:^|\n)task (\d+) (starting|running|idle|done|stopped|failed)(?: ([^\n]*))?\n/.exec(out);
          if (!line || +line[1] !== id) throw new Error("Application task status is unavailable");
          const extra = out.slice(0, line.index) + out.slice(line.index + line[0].length);
          if (extra.trim()) term.write(extra);
          if (line[2] === "done" || line[2] === "stopped" || line[2] === "failed") {
            terminal = line[2] === "failed" ? "✗ " + (line[3] || "application failed") :
              line[2] === "stopped" ? "■ stopped" : "✓ finished";
            break;
          }
        }
      } catch (e) { terminal = "✗ " + e.message; }
      finally {
        if (app.activeRunToken === token) {
          app.activeRunToken = null; dev.backgroundRun = false; dev.running = false;
          app.updateButtons();
          if (terminal) term.line(terminal, "sys");
          if (after && dev.connected && dev.epoch === epoch) await after();
          if (dev.connected && dev.epoch === epoch) await app.refresh(true);
        }
      }
    })();
  },
  async stop() {
    this.workflowCancelled = true;
    if (dev.backgroundRun) {
      // synchronous on the device: OK means the GUI is gone and its files are released
      try { await dev.op(() => dev.check("runstop", { idle: 8000 })); } catch (e) { toast(e.message, "err"); }
    } else dev.stop();
    term.line("^C", "warn");
    if (this.projectRunning && dev.connected) {
      try { await this.stopForUpload(); await dev.op(() => dev.check("cancel all")); this.projectRunning = false; term.line("■ project jobs stopped", "warn"); }
      catch (e) { toast("Stop project: " + e.message, "err"); }
      this.updateButtons();
    }
  },

  /* ---------- console */
  setConsMode(m) {
    this.consMode = m; store.set("consMode", m);
    $("consMode").querySelectorAll("button").forEach((b) => b.classList.toggle("on", b.dataset.m === m));
    $("ps").textContent = m === "repl" ? ">" : "$";
    $("cin").placeholder = m === "repl" ? "C# statement or expression — Enter runs, Shift+Enter new line, ↑ ↓ history" : "shell command: ls, cat <f>, run <f>, jobs, mem, df, help …";
  },
  async consoleSend() {
    const cin = $("cin"), text = dev.running ? cin.value : cin.value.replace(/\s+$/, "");
    if (!dev.connected) return;
    cin.value = ""; this.autosize();
    if (text) { this.history = this.history.filter((h) => h !== text); this.history.push(text); if (this.history.length > 200) this.history.shift(); store.set("history", this.history); }
    this.hpos = -1;
    if (dev.running && !dev.backgroundRun) { // synchronous run owns console input
      term.write(text + "\n", "in");
      try { await dev.write(text + "\n"); } catch (e) { term.line(e.message, "err"); }
      return;
    }
    if (this.consMode === "shell") {
      if (!text) return;
      term.line("", "");
      term.write("$ ", "in"); term.write(text + "\n", "in");
      const dec = new TextDecoder();
      try {
        const r = await dev.op(() => dev.cmd(text, { onOut: (b) => term.write(dec.decode(b, { stream: true })), idle: /^(run|exec)\b/.test(text) ? 0 : 8000 }));
        if (r.status.startsWith("ERR")) term.line(r.status.slice(4), "err");
        if (/^(rm|mv|mkdir|put)\b/.test(text)) this.refresh(true);
      } catch (e) { term.line(e.message, "err"); }
      finally { await this.syncOpenTabs(); await this.refreshMemory(); }
      return;
    }
    const lines = text.split("\n");
    try {
      await dev.op(async () => {
        await dev.repl();
        // Earlier queued machine operations may still flush a prompt/output.
        // Render and arm echo filtering only once this command owns the line,
        // after the REPL transition has consumed its banner and first prompt.
        const atPrompt = /^(> |\.\.\. )$/.test(term.lineText);
        if (term.cells.length && !atPrompt) term.newline();
        lines.forEach((l, i) => { if (!(i === 0 && atPrompt)) term.write(i ? "... " : "> ", "in"); term.write(l + "\n", "in"); });
        this.echoQ = lines.map((l) => l + "\r\n").join("");
        await dev.write(lines.map((l) => l + "\r").join(""));
      });
    } catch (e) { this.echoQ = ""; term.line(e.message, "err"); }
  },
  /* device text while nobody waits for a status: REPL output, script/job output, boot log */
  onDeviceText(text) {
    if (this.echoQ) {
      let i = 0, out = "";
      while (i < text.length) {
        if (!this.echoQ) { out += text.slice(i); break; }
        const c = text[i];
        if (c === this.echoQ[0]) { this.echoQ = this.echoQ.slice(1); i++; continue; }
        if (c === "\r" && this.echoQ[0] === "\n") { i++; continue; }
        if (c === "\n" && this.echoQ[0] === "\r") { this.echoQ = this.echoQ.slice(1); continue; }
        if (text.startsWith("... ", i)) { i += 4; continue; }
        this.echoQ = "";
      }
      text = out;
    }
    if (text) { term.write(text); plot.feed(text); }
  },
  autosize() { const c = $("cin"); c.style.height = "24px"; c.style.height = Math.min(160, c.scrollHeight) + "px"; },
  consoleKey(e) {
    const c = $("cin");
    if (e.key === "Enter" && !e.shiftKey) { e.preventDefault(); this.consoleSend(); return; }
    if (e.key === "c" && (e.ctrlKey || e.metaKey) && c.selectionStart === c.selectionEnd) { e.preventDefault(); this.stop(); c.value = ""; return; }
    if (e.key === "l" && e.ctrlKey) { e.preventDefault(); term.clear(); return; }
    const first = !c.value.slice(0, c.selectionStart).includes("\n"), last = !c.value.slice(c.selectionEnd).includes("\n");
    if (e.key === "ArrowUp" && first && this.history.length) {
      e.preventDefault();
      if (this.hpos < 0) { this.draft = c.value; this.hpos = this.history.length; }
      this.hpos = Math.max(0, this.hpos - 1); c.value = this.history[this.hpos]; this.autosize();
    } else if (e.key === "ArrowDown" && last && this.hpos >= 0) {
      e.preventDefault();
      this.hpos++;
      if (this.hpos >= this.history.length) { this.hpos = -1; c.value = this.draft || ""; } else c.value = this.history[this.hpos];
      this.autosize();
    }
  },

  /* ---------- misc */
  setTerminalVisible(visible, focus = true) {
    this.terminalHidden = !visible;
    store.set("terminalHidden", this.terminalHidden);
    const pane = $("consolePane"), hadFocus = pane.contains(document.activeElement);
    $("center").classList.toggle("console-hidden", !visible);
    $("btnTerminal").setAttribute("aria-expanded", String(visible));
    $("btnTerminal").title = (visible ? "Hide" : "Show") + " terminal (Ctrl+` / Ctrl+J)";
    plot.visible = visible && this.view === "plot";
    if (focus) {
      if (visible) ($("cin").disabled ? pane : $("cin")).focus();
      else if (hadFocus) (this.tab() && !this.tab().binary ? ed.ta : $("btnTerminal")).focus();
    }
    requestAnimationFrame(() => { ed.syncScroll(); if (plot.visible) plot.draw(); });
  },
  toggleTerminal() { this.setTerminalVisible(this.terminalHidden); },
  setView(v) {
    this.view = v; store.set("view", v);
    $("consView").querySelectorAll("button").forEach((b) => b.classList.toggle("on", b.dataset.v === v));
    document.querySelector(".console-pane").classList.toggle("plotting", v === "plot");
    plot.visible = !this.terminalHidden && v === "plot";
    if (plot.visible) requestAnimationFrame(() => plot.draw());
    $("btnClear").title = v === "plot" ? "Clear the chart" : "Clear the console";
  },
  /* unsaved editor text survives a reload / closed browser (localStorage) */
  saveDrafts() {
    clearTimeout(this.draftT);
    this.draftT = setTimeout(() => {
      const d = this.tabs.filter((t) => !t.binary && t.dirty && t.text.trim()).slice(0, 20).map((t) => ({ path: t.path, name: t.name, local: t.local, text: t.text.slice(0, 200000) }));
      store.set("drafts", d);
    }, 600);
  },
  restoreDrafts() {
    const d = store.get("drafts", []);
    if (!Array.isArray(d) || !d.length) return;
    for (const x of d) if (x && typeof x.text === "string") {
      const path = x.path && !x.local ? normPath(x.path) : x.path || null;
      const have = path && !x.local && this.tabs.find(t => !t.local && t.path === path);
      // Old sessions may contain two different drafts for one device path.
      // Keep the extra text as an untitled recovery copy, never silently drop it.
      if (have && have.text !== x.text) this.openTab({ name: "recovered-" + baseName(path), text: x.text, saved: null });
      else this.openTab({ path, name: x.name || (path ? null : "untitled.cs"), text: x.text, saved: null, local: !!x.local });
    }
    term.line(`— restored ${d.length} unsaved file${d.length === 1 ? "" : "s"} from the last session —`, "sys");
  },
  async gotoLineDialog() {
    if (!this.tab() || this.tab().binary) return;
    const n = ed.lines, cur = ed.caret().row + 1;
    const r = await dialog({ title: "Go To Line", text: `Line number (1 - ${n})`, value: String(cur), ok: "Go" });
    const k = parseInt(r, 10);
    if (k > 0) { ed.gotoLine(Math.min(k, n)); const p = ed.ta.selectionStart; ed.ta.setSelectionRange(p, p); }
  },
  /* ---------- template gallery ("Add New Item")
   * TEMPLATES comes from templates.js, generated from tools/studio/templates/<nn-category>/ */
  gallery(insertMode) {
    const g = this.gal || (this.gal = { cat: "All", sel: 0, list: [], q: "", supportedOnly: store.get("galSupportedOnly", true) !== false });
    $("galleryBg").classList.add("show");
    $("gSearch").value = g.q = "";
    this.galRender();
    setTimeout(() => (insertMode && !$("gInsert").disabled ? $("gInsert") : $("gSearch")).focus(), 0);
  },
  galClose() { $("galleryBg").classList.remove("show"); if (this.tab()) ed.ta.focus(); },
  galRecent() { const r = store.get("galRecent", []); return Array.isArray(r) ? r : []; },
  /* search: every word must appear somewhere; name / file hits rank above description and code */
  galScore(t, words) {
    if (!words.length) return 1;
    const name = t.name.toLowerCase(), file = t.file.toLowerCase(), desc = (t.desc + " " + t.cat + " " + galTags(t).join(" ") + " " + (t.requires || []).join(" ")).toLowerCase();
    let score = 0;
    for (const w of words) {
      const s = name.startsWith(w) ? 9 : name.includes(w) ? 6 : file.includes(w) ? 5 : desc.includes(w) ? 3 : t.lower.includes(w) ? 1 : 0;
      if (!s) return 0;
      score += s;
    }
    return score;
  },
  galRender() {
    const g = this.gal, words = g.q.toLowerCase().split(/\s+/).filter(Boolean);
    for (const t of TEMPLATES) if (t.lower === undefined) t.lower = t.text.toLowerCase();
    $("gSupportedOnly").checked = g.supportedOnly;
    // A legacy/rejected report cannot confirm peripherals. Keep unknown examples
    // browsable rather than hiding most/all categories behind the saved filter.
    const filterSupported = g.supportedOnly && this.capabilitiesKnown;
    $("gSupportedOnly").disabled = dev.connected && !this.capabilitiesKnown;
    $("gSupportedOnly").title = dev.connected && !this.capabilitiesKnown
      ? "Firmware capability report unavailable; all examples remain visible with their support status."
      : "Show only examples whose requirements the firmware confirms.";
    const available = filterSupported ? TEMPLATES.filter(t => templateCompatible(t, this.capabilities, dev.connected, this.info)) : TEMPLATES;
    const recent = this.galRecent().map((src) => available.find((t) => t.src === src)).filter(Boolean);
    const cats = ["All", ...(recent.length ? ["Recent"] : []), ...new Set(available.map((t) => t.cat))];
    const states = TEMPLATES.map(t => templateSupport(t, this.capabilities, dev.connected, this.info).state);
    $("gSupport").textContent = !dev.connected ? "Offline: all templates are visible. Connect a board to check support." :
      `${states.filter(x => x === "supported").length} requirements supported · ${states.filter(x => x === "unknown").length} unknown · ${states.filter(x => x === "unsupported").length} unsupported. ${!this.capabilitiesKnown ? "Firmware capability report unavailable. All templates are visible; unreported requirements are unknown, not incompatible. Supported only resumes when a valid report is available." : filterSupported ? "Showing only confirmed support; turn off Supported only to see unknown or unavailable examples." : "All templates are visible."} External hardware is not detected.`;
    if (!cats.includes(g.cat)) g.cat = "All";
    const pool = (c) => (c === "All" ? available : c === "Recent" ? recent : available.filter((t) => t.cat === c));
    const scored = (c) => pool(c).map((t) => [t, this.galScore(t, words)]).filter((x) => x[1] > 0);
    $("gCats").innerHTML = cats.map((c) => `<div data-c="${esc(c)}" class="${c === g.cat ? "on" : ""}${c === "Recent" ? " recent" : ""}" title="${esc(c)}"><span>${esc(c)}</span><small>${scored(c).length}</small></div>`).join("");
    const list = scored(g.cat);
    if (words.length) list.sort((a, b) => b[1] - a[1]);        // stable: ties keep the folder order
    g.list = list.map((x) => x[0]);
    if (g.sel >= g.list.length) g.sel = 0;
    const mark = (text) => galMark(text, words);
    $("gItems").innerHTML = g.list.length ? g.list.map((t, i) => {
      const cs = /\.cs$/.test(t.file), support = templateSupport(t, this.capabilities, dev.connected, this.info);
      return `<div class="item${i === g.sel ? " on" : ""}${cs ? "" : " cfg"}" data-i="${i}" role="option">${icon(cs ? "code" : "file")}<div><b>${mark(t.name)}</b><span>${mark(t.desc)}</span>` +
        `<small class="compat ${support.state}" title="${esc(support.reason)}">${esc(support.label)}</small><em>${esc(t.file)}${g.cat === "All" || g.cat === "Recent" || words.length ? ` · ${esc(t.cat)}` : ""}</em></div></div>`;
    }).join("") : `<div class="none">${filterSupported && dev.connected ? "No supported template matches. Turn off Supported only to see all examples." : `No template matches “${esc(g.q)}”.`}${g.cat !== "All" ? ` <a href="#" id="gAll">Search all categories</a>` : ""}</div>`;
    const all = $("gAll");
    if (all) all.onclick = (e) => { e.preventDefault(); g.cat = "All"; this.galRender(); };
    this.galPreview();
  },
  galPreview() {
    const t = this.gal.list[this.gal.sel], tab = this.tab();
    $("gItems").querySelectorAll(".item").forEach((x) => x.classList.toggle("on", +x.dataset.i === this.gal.sel));
    if (t) {
      const support = templateSupport(t, this.capabilities, dev.connected, this.info);
      const lines = t.text.replace(/\n$/, "").split("\n").length;
      const src = t.src ? `<a href="${GH_TEMPLATES}${encodeURI(t.src)}" target="_blank" rel="noopener" title="Open the source file on GitHub">templates/${esc(t.src)}</a>` : "";
      $("gInfo").innerHTML = `<div class="pt"><b>${esc(t.name)}</b><button class="btn icon" id="gCopy" title="Copy the code">${icon("copy")}</button></div>` +
        `<span>${esc(t.cat)} · ${esc(t.desc)}</span><div class="requirements">Requires: ${esc((t.requires || []).join(", ") || "none")}${t.minFirmware ? " · firmware >= " + esc(t.minFirmware) : ""}</div><div class="compat ${support.state}"><b>${esc(support.label)}</b>: ${esc(support.reason)}</div><div class="tags">${galTags(t).map((x) => `<i>${esc(x)}</i>`).join("")}<small>${lines} lines${src ? " · " + src : ""}</small></div>`;
      $("gCopy").onclick = () => navigator.clipboard?.writeText(t.text).then(() => toast("Copied " + t.file, "ok"), () => toast("Copy failed", "err"));
    } else $("gInfo").innerHTML = "";
    $("gPrev").innerHTML = t ? (/\.cs$/.test(t.file) ? highlight(t.text) : highlightPlain(t.text)) : "";
    $("gPrev").scrollTop = 0;
    $("gName").value = t ? this.uniqueName(t.file) : "";
    $("gAdd").disabled = !t;
    $("gInsert").disabled = !t || !tab || !!tab.binary || !!tab.readOnly;
    $("gItems").querySelector(".item.on")?.scrollIntoView({ block: "nearest" });
  },
  /* a name no open tab uses yet: blink.cs, blink-2.cs, ... */
  uniqueName(file) {
    const used = new Set(this.tabs.map((t) => (t.path ? baseName(t.path) : t.name)));
    if (!used.has(file)) return file;
    const dot = file.lastIndexOf("."), stem = dot > 0 ? file.slice(0, dot) : file, ext = dot > 0 ? file.slice(dot) : "";
    for (let i = 2; ; i++) if (!used.has(`${stem}-${i}${ext}`)) return `${stem}-${i}${ext}`;
  },
  galAdd(insert) {
    const t = this.gal.list[this.gal.sel];
    if (!t) return;
    if (insert && $("gInsert").disabled) return;
    if (t.src) store.set("galRecent", [t.src, ...this.galRecent().filter((s) => s !== t.src)].slice(0, 12));
    this.galClose();
    if (insert) { ed.ta.focus(); ed.insert(t.text); return; }
    const name = ($("gName").value.trim() || t.file).replace(/^\/+/, "").replace(/\s+/g, "_");
    this.newScratch({ ...t, file: name });
  },
  galMove(d) {
    const g = this.gal;
    if (!g.list.length) return;
    g.sel = Math.max(0, Math.min(g.list.length - 1, d === "home" ? 0 : d === "end" ? g.list.length - 1 : g.sel + d));
    this.galPreview();
  },
  galWire() {
    $("gSupportedOnly").onchange = () => {
      this.gal.supportedOnly = $("gSupportedOnly").checked;
      store.set("galSupportedOnly", this.gal.supportedOnly);
      this.gal.sel = 0; this.galRender();
    };
    $("gCats").onclick = (e) => { const d = e.target.closest("[data-c]"); if (d) { this.gal.cat = d.dataset.c; this.gal.sel = 0; this.galRender(); } };
    /* select without re-rendering the list: replacing the clicked element between the two clicks
     * of a double-click kept the browser from firing dblclick */
    $("gItems").onclick = (e) => {
      const d = e.target.closest("[data-i]");
      if (!d) return;
      this.gal.sel = +d.dataset.i;
      this.galPreview();
      if (e.detail === 2) this.galAdd(false);             // double-click = Add
    };
    let timer = 0;
    $("gSearch").oninput = () => { clearTimeout(timer); timer = setTimeout(() => { this.gal.q = $("gSearch").value.trim(); this.gal.sel = 0; this.galRender(); }, 60); };
    $("gClose").onclick = $("gCancel").onclick = () => this.galClose();
    $("gAdd").onclick = () => this.galAdd(false);
    $("gInsert").onclick = () => this.galAdd(true);
    $("galleryBg").onmousedown = (e) => { if (e.target === $("galleryBg")) this.galClose(); };
    $("galleryBg").addEventListener("keydown", (e) => {
      const inSearch = e.target.id === "gSearch", inName = e.target.id === "gName";
      const page = Math.max(1, Math.floor($("gItems").clientHeight / 64));
      if (e.key === "Escape") {
        e.preventDefault();
        if (inSearch && $("gSearch").value) { $("gSearch").value = this.gal.q = ""; this.galRender(); } else this.galClose();
      }
      else if (e.key === "ArrowDown" || e.key === "ArrowUp") { e.preventDefault(); this.galMove(e.key === "ArrowDown" ? 1 : -1); }
      else if (e.key === "PageDown" || e.key === "PageUp") { e.preventDefault(); this.galMove(e.key === "PageDown" ? page : -page); }
      else if ((e.key === "Home" || e.key === "End") && !inSearch && !inName) { e.preventDefault(); this.galMove(e.key === "Home" ? "home" : "end"); }
      else if (e.key === "Enter" && e.ctrlKey) { e.preventDefault(); this.galAdd(true); }
      else if (e.key === "Enter" && !["gInsert", "gCancel", "gClose", "gCopy", "gSupportedOnly"].includes(e.target.id) && e.target.tagName !== "A") { e.preventDefault(); this.galAdd(false); }
      else if (e.key.toLowerCase() === "e" && e.ctrlKey) { e.preventDefault(); $("gSearch").focus(); $("gSearch").select(); }
    });
  },
  moreMenu(anchor) {
    const t = this.tab();
    Menu.at(anchor, [
      { label: "New untitled file", icon: "file-plus", run: () => this.newScratch() },
      { label: "Templates and examples…", icon: "template", run: () => this.gallery() },
      { label: "Insert template at cursor…", icon: "code", disabled: !t || !!t.binary, run: () => this.gallery(true) },
      { label: "Open from this computer…", icon: "open", run: () => $("openLocal").click() },
      { label: "Download to this computer", icon: "download", disabled: !t, run: () => download(t.path ? baseName(t.path) : t.name || "file.cs", t.binary || enc.encode(t.text)) },
      { label: "Save as… (device)", icon: "save", disabled: !t || !!t.binary || !dev.connected, run: async () => { const old = t.path; t.path = null; if (!(await this.save(t)) && !t.path) t.path = old; } },
      "-",
      { label: (this.terminalHidden ? "Show" : "Hide") + " terminal  Ctrl+` / Ctrl+J", icon: "term", run: () => this.toggleTerminal() },
      { label: "Find / Replace…  Ctrl+H", icon: "edit", disabled: !t || !!t.binary, run: () => ed.openFind(true) },
      { label: "Go to line…  Ctrl+G", icon: "edit", disabled: !t || !!t.binary, run: () => this.gotoLineDialog() },
      { label: "Format document  Shift+Alt+F", icon: "code", disabled: !t || !!t.binary || t.readOnly, run: () => ed.formatDocument() },
      "-",
      { label: "Run active file  Ctrl+Enter", icon: "play", disabled: !t || !dev.connected, run: () => this.runCurrent(false, true) },
      { label: "Project settings…", icon: "folder", run: () => this.configureProject() },
      { label: (store.get("saveAllCs", true) ? "✓ " : "") + "Save/upload all open C# files and compile", icon: "save", run: () => { store.set("saveAllCs", !store.get("saveAllCs", true)); toast("Project mode always builds the whole project. File mode: " + (store.get("saveAllCs", true) ? "save/upload all enabled" : "single-file saving enabled")); } },
      { label: (store.get("formatOnType", true) ? "✓ " : "") + "Automatic format while typing/pasting", icon: "code", run: () => store.set("formatOnType", !store.get("formatOnType", true)) },
      { label: (store.get("formatOnSave", true) ? "✓ " : "") + "Format C# on save", icon: "code", run: () => store.set("formatOnSave", !store.get("formatOnSave", true)) },
      { label: (store.get("liveFileRefresh", false) ? "✓ " : "") + "Live device file refresh (uses serial bandwidth)", icon: "file", run: () => { const enabled = !store.get("liveFileRefresh", false); store.set("liveFileRefresh", enabled); toast(enabled ? "Live reads enabled every 2.5 seconds while idle. This uses device filesystem time and serial bandwidth." : "Live reads disabled. Files still refresh after runs and on demand."); } },
      { label: "Run selection / line", icon: "play", disabled: !t || !dev.connected, run: () => this.runCurrent(true) },
      { label: "Show running jobs", icon: "term", disabled: !dev.connected, run: () => { this.setTerminalVisible(true); this.setConsMode("shell"); $("cin").value = "jobs"; this.consoleSend(); } },
      { label: "Stop all jobs", icon: "stop", disabled: !dev.connected || dev.running, run: () => { this.setConsMode("shell"); $("cin").value = "cancel all"; this.consoleSend(); } },
      { label: (store.get("stopJobsOnRun", true) ? "✓ " : "") + "Stop script jobs before each Run", icon: "play", run: () => { const v = !store.get("stopJobsOnRun", true); store.set("stopJobsOnRun", v); toast(v ? "Run first cancels jobs left by earlier scripts (Scheduler.Every / After), so they do not pile up." : "Jobs from earlier runs keep running until you stop them (⋯ → Stop all jobs).", "info", 5000); } },
      "-",
      { label: (store.get("releaseLines", false) ? "✓ " : "") + "Release DTR/RTS on connect", icon: "plug", run: () => { const v = !store.get("releaseLines", false); store.set("releaseLines", v); toast(v ? "DTR and RTS will be released (low) when connecting - some boards need this, ESP32 boards may reset." : "DTR/RTS are left as the browser sets them (no reset on connect).", "info", 5000); } },
      { label: "Editor font larger", icon: "edit", run: () => this.font(1) },
      { label: "Editor font smaller", icon: "edit", run: () => this.font(-1) },
    ]);
  },
  font(d) {
    const fs = Math.max(10, Math.min(24, (store.get("fs", 13)) + d));
    store.set("fs", fs);
    document.documentElement.style.setProperty("--fs", fs + "px");
    document.documentElement.style.setProperty("--lh", Math.round(fs * 1.45) + "px");
    ed.measure(); ed.refresh(true); ed.syncScroll();
  },
  theme(toggle) {
    let light = store.get("light", matchMedia("(prefers-color-scheme: light)").matches);
    if (toggle) { light = !light; store.set("light", light); }
    document.documentElement.classList.toggle("light", light);
    $("btnTheme").innerHTML = icon(light ? "moon" : "sun");
  },
  splitters() {
    const drag = (el, onMove) => el.addEventListener("mousedown", (e) => {
      e.preventDefault(); el.classList.add("drag");
      const mv = (ev) => onMove(ev), up = () => { el.classList.remove("drag"); removeEventListener("mousemove", mv); removeEventListener("mouseup", up); ed.syncScroll(); };
      addEventListener("mousemove", mv); addEventListener("mouseup", up);
    });
    const side = store.get("side", 280), cons = store.get("cons", 250);
    $("main").style.setProperty("--side", side + "px");
    $("center").style.setProperty("--cons", cons + "px");
    drag($("splitSide"), (e) => { const w = Math.max(200, Math.min(560, e.clientX)); $("main").style.setProperty("--side", w + "px"); store.set("side", w); });
    drag($("splitCons"), (e) => { const r = $("center").getBoundingClientRect(); const h = Math.max(90, Math.min(r.height - 120, r.bottom - e.clientY)); $("center").style.setProperty("--cons", h + "px"); store.set("cons", h); });
  },

  init() {
    this.theme(false);
    if (store.get("fs", 13) !== 13) this.font(0);
    this.splitters();
    $("baud").value = String(parseBaud(store.get("baud", 115200)) ?? 115200);
    $("baud").oninput = () => $("baud").setCustomValidity("");
    this.setConsMode(this.consMode);
    if (!("serial" in navigator)) $("noSerial").innerHTML = `<div class="warnbox">This browser has no Web Serial. Open this file in <b>Chrome</b> or <b>Edge</b> on a desktop to talk to a device — the editor works here too.</div>`;
    dev.onText = (t) => this.onDeviceText(t);
    dev.onNote = (t) => term.line(`— ${t} —`, "sys");
    dev.onState = () => this.updateButtons();
    dev.onLost = () => {
      term.line("— device disconnected" + (this.autoReconnect ? " - waiting for it to come back —" : " —"), "warn");
      this.setConn(this.autoReconnect ? "busy" : "off", this.autoReconnect ? "Waiting for the device…" : "Not connected");
      this.enable(false);
      if (this.autoReconnect) { const b = $("btnConnect"); b.querySelector("span").textContent = "Cancel"; this.reconnectLoop(); }
    };
    /* native USB (ESP32-S3/C3/C6 USB-Serial-JTAG) disappears on every chip reset: reopen it when it comes back */
    if ("serial" in navigator) navigator.serial.addEventListener?.("connect", (e) => {
      if (dev.connected || !this.autoReconnect || !this.lastPort) return;
      this.reconnectLoop();
    });
    term.onLink = (path, line) => {
      if (path) { const t = this.tabs.find((x) => x.path === path); (t ? Promise.resolve(this.activate(t.id)) : this.openPath(path)).then(() => { ed.setError(line); ed.gotoLine(line); }); }
      else if (this.tab()) { ed.gotoLine(line); }
    };
    ed.onChange = () => { const t = this.tab(); if (!t) return; const was = t.dirty; t.dirty = t.saved === null || t.saved !== t.text; if (was !== t.dirty) this.renderTabs(); if (ed.errLine) ed.setError(0); this.saveDrafts(); };
    ed.wireFind();
    ed.onCursor = (l, c) => ($("sbPos").textContent = `Ln ${l}, Col ${c}`);

    $("btnConnect").onclick = () => this.connect();
    $("wConnect").onclick = () => this.connect();
    $("wNew").onclick = () => this.newScratch();
    $("wTemplates").onclick = () => this.gallery();
    $("wOpen").onclick = () => $("openLocal").click();
    $("btnTemplates").onclick = () => this.gallery();
    this.galWire();
    $("btnMore").onclick = (e) => this.moreMenu(e.currentTarget);
    $("btnReset").onclick = () => this.reset();
    $("btnTheme").onclick = () => this.theme(true);
    $("btnRefresh").onclick = () => this.refresh();
    $("btnNewFile").onclick = () => this.newFile();
    $("btnNewDir").onclick = () => this.newDir();
    $("btnUpload").onclick = () => $("fileInput").click();
    $("fileInput").onchange = (e) => { this.upload([...e.target.files]); e.target.value = ""; };
    $("btnOpenLocal").onclick = () => $("openLocal").click();
    $("openLocal").onchange = async (e) => {
      const f = e.target.files[0]; e.target.value = "";
      if (!f) return;
      const data = new Uint8Array(await f.arrayBuffer());
      if (isText(data)) { const text = new TextDecoder().decode(data); this.openTab({ name: f.name, text, saved: text, local: true }); }
      else this.openTab({ name: f.name, binary: data, local: true });
    };
    $("btnSave").onclick = () => this.save();
    $("btnRun").onclick = () => this.runCurrent(false);
    $("btnRunFile").onclick = () => this.runCurrent(false, true);
    $("runMode").value = this.projectMode ? "project" : "file";
    $("runMode").onchange = e => this.setProjectMode(e.target.value === "project");
    $("btnProject").onclick = () => this.configureProject();
    $("btnStop").onclick = () => this.stop();
    $("btnCtrlC").onclick = () => this.stop();
    $("btnTerminal").onclick = () => this.toggleTerminal();
    $("btnCloseTerminal").onclick = () => this.setTerminalVisible(false);
    $("btnClear").onclick = () => { if (this.view === "plot") plot.clear(); else term.clear(); };
    $("consView").onclick = (e) => { const v = e.target.closest("button")?.dataset.v; if (v) this.setView(v); };
    $("consMode").onclick = (e) => { const m = e.target.closest("button")?.dataset.m; if (m) { this.setConsMode(m); $("cin").focus(); } };
    $("memInfo").onclick = () => this.toggleMemoryInfo();
    $("memInfo").onkeydown = (e) => {
      if (e.key === "Enter" || e.key === " ") { e.preventDefault(); this.toggleMemoryInfo(); }
    };
    $("cin").addEventListener("keydown", (e) => this.consoleKey(e));
    $("cin").addEventListener("input", () => this.autosize());
    $("term").addEventListener("mouseup", () => { if (!getSelection().toString() && !$("cin").disabled) $("cin").focus(); });

    const files = $("files");
    files.addEventListener("dragover", (e) => { e.preventDefault(); files.classList.add("drag"); });
    files.addEventListener("dragleave", (e) => { if (!files.contains(e.relatedTarget)) files.classList.remove("drag"); });
    files.addEventListener("drop", (e) => { e.preventDefault(); files.classList.remove("drag"); if (e.dataTransfer.files.length) this.upload([...e.dataTransfer.files]); });
    addEventListener("dragover", (e) => e.preventDefault());
    addEventListener("drop", (e) => e.preventDefault());

    // Reserve Save Page before child/dialog handlers stop bubbling. Physical
    // KeyS also works with Persian/Cyrillic layouts; key is a legacy fallback.
    addEventListener("keydown", (e) => {
      if (!(e.ctrlKey || e.metaKey) || e.altKey ||
          !(e.code === "KeyS" || e.key.toLowerCase() === "s")) return;
      e.preventDefault(); e.stopImmediatePropagation();
      if (e.repeat || e.isComposing || $("modalBg").classList.contains("show") ||
          $("galleryBg").classList.contains("show") || !$("commandBg").hidden) return;
      if (!dev.connected) {
        toast("Connect a device to save there (or use ⋯ → Download).", "err");
        return;
      }
      this.save();
    }, true);

    // Capture before editor/REPL Tab handlers. The OS may reserve physical Alt+Tab;
    // Ctrl+` / Ctrl+J and the toolbar button remain available on those desktops.
    addEventListener("keydown", (e) => {
      if ((e.altKey && !e.ctrlKey && !e.metaKey && !e.shiftKey && e.key === "Tab") ||
          ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && (e.key.toLowerCase() === "j" || e.key === "`" || e.code === "Backquote"))) {
        e.preventDefault(); e.stopImmediatePropagation();
        if (!e.repeat) this.toggleTerminal();
      }
    }, true);
    addEventListener("keydown", (e) => {
      const mod = e.ctrlKey || e.metaKey;
      if (e.key === "F5" || (mod && e.key === "Enter")) { e.preventDefault(); this.runCurrent(e.shiftKey && mod, mod); }
      else if (e.altKey && e.key.toLowerCase() === "n") { e.preventDefault(); this.newScratch(); }
      else if (e.altKey && e.key.toLowerCase() === "t") { e.preventDefault(); this.gallery(); }
      else if (mod && e.key.toLowerCase() === "o") { e.preventDefault(); $("openLocal").click(); }
      else if (e.altKey && e.key.toLowerCase() === "w" && this.active) { e.preventDefault(); this.closeTab(this.active); }
      else if (mod && !e.shiftKey && (e.key === "f" || e.key === "F") && this.tab() && !this.tab().binary) { e.preventDefault(); ed.openFind(false); }
      else if (mod && !e.shiftKey && (e.key === "h" || e.key === "H") && this.tab() && !this.tab().binary) { e.preventDefault(); ed.openFind(true); }
      else if (e.key === "F3" && this.tab()) { e.preventDefault(); ed.findGo(e.shiftKey ? -1 : 1); }
      else if (mod && !e.shiftKey && (e.key === "g" || e.key === "G")) { e.preventDefault(); this.gotoLineDialog(); }
    });
    addEventListener("beforeunload", (e) => { if (this.tabs.some((t) => t.dirty && t.text.trim())) { e.preventDefault(); e.returnValue = ""; } });
    this.renderFiles(); this.renderTabs(); this.activate(null);
    this.setView(store.get("view", "text"));
    this.setTerminalVisible(!this.terminalHidden, false);
    this.restoreDrafts();
    // No recurring device traffic by default; live reads are explicitly opt-in.
    setInterval(() => this.pollOpenFile(true), 2500);
    addEventListener("focus", () => this.pollOpenFile());
    term.line("MicroCS Studio — connect a board running MicroCS (USB). Output of scripts, jobs and the REPL appears here.", "sys");
  },
};
App.init();
