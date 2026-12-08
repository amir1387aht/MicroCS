// Test fixture shared by tests/flasher/nrf.test.mjs and tools/flasher/browser-test.mjs.
import { createHash } from "node:crypto";

// A signed MCUboot image as imgtool writes it: header (0x800), payload, protected TLVs,
// TLV area with the SHA-256 of everything before it and an ED25519 signature entry.
export function mcubootImage(payload = 3000, { version = [1, 19, 0], corruptHash = false } = {}) {
  const hdr = 0x800,
    body = new Uint8Array(payload).map((_, i) => (i * 7 + 3) & 255);
  const prot = Uint8Array.of(0x08, 0x69, 12, 0, 0x50, 0, 4, 0, 1, 0, 0, 0);
  const head = new Uint8Array(hdr).fill(0xff),
    v = new DataView(head.buffer);
  v.setUint32(0, 0x96f3b83d, true);
  v.setUint32(4, 0, true);
  v.setUint16(8, hdr, true);
  v.setUint16(10, prot.length, true);
  v.setUint32(12, payload, true);
  v.setUint32(16, 0, true);
  head.set([version[0], version[1]], 20);
  v.setUint16(22, version[2], true);
  v.setUint32(24, 0, true);
  v.setUint32(28, 0, true);
  const signed = new Uint8Array(hdr + payload + prot.length);
  signed.set(head);
  signed.set(body, hdr);
  signed.set(prot, hdr + payload);
  const hash = createHash("sha256").update(signed).digest();
  if (corruptHash) hash[0] ^= 1;
  const tlv = new Uint8Array(4 + 4 + 32 + 4 + 64),
    t = new DataView(tlv.buffer);
  t.setUint16(0, 0x6907, true);
  t.setUint16(2, tlv.length, true);
  t.setUint16(4, 0x10, true);
  t.setUint16(6, 32, true);
  tlv.set(hash, 8);
  t.setUint16(40, 0x24, true);
  t.setUint16(42, 64, true);
  tlv.fill(7, 44);
  const out = new Uint8Array(signed.length + tlv.length);
  out.set(signed);
  out.set(tlv, signed.length);
  return out;
}

