// The XIAO nRF54LM20A's external SPI-NOR flash as a second file system at "/ext": 8 MB PY25Q64
// on V1 boards, 16 MB PY25Q128 on V2. "/" is the internal RRAM (996 KB, the 1 MB after the
// firmware) - see the Files templates for that one. "/ext" is formatted on first use and keeps
// its files across resets and firmware updates, like "/".
//
// Buffers stay small on purpose: every array element is one MicroCS value (8 bytes), so a
// byte[65536] would need 512 KB of heap. 4 KB chunks match the file system's cache.
string Dir = "/ext";
bool found = false;
foreach (var drive in DriveInfo.GetDrives()) {      // every mount: "/" (RRAM) and "/ext"
    Console.WriteLine($"{drive.Name,-5} {drive.DriveFormat}, {drive.TotalSize / 1024} KB");
    if (drive.Name == Dir) found = true;
}
if (!found) { Console.WriteLine("no /ext in this firmware (external flash not found)"); return; }

var d = new DriveInfo(Dir);
Console.WriteLine($"{Dir}: {d.DriveFormat}, {d.TotalSize / 1024} KB total, {d.AvailableFreeSpace / 1024} KB free");

File.WriteAllText(Dir + "/hello.txt", "hello from the external flash\n");
Console.Write(File.ReadAllText(Dir + "/hello.txt"));

// 1 MB in 4 KB chunks. Only the Write / Read calls are timed: filling and checking 4096 bytes
// element by element runs in the interpreter and would hide the flash's own speed. Each chunk
// starts with its number, the rest is a fixed pattern, so the check stays cheap.
int Chunk = 4096;
int Chunks = 256;                              // 256 * 4 KB = 1 MB
byte[] buf = new byte[Chunk];
for (int i = 0; i < Chunk; i++) buf[i] = (byte)(i * 7 + 3);
var sw = new Stopwatch();
using (var f = new FileStream(Dir + "/big.bin", FileMode.Create, FileAccess.Write)) {
    for (int c = 0; c < Chunks; c++) {
        buf[0] = (byte)c; buf[1] = (byte)(c >> 8);
        sw.Start(); f.Write(buf, 0, Chunk); sw.Stop();
    }
    sw.Start(); f.Flush(); sw.Stop();
}
int wms = (int)sw.ElapsedMilliseconds;
Console.WriteLine($"wrote {File.GetLength(Dir + "/big.bin") / 1024} KB in {wms} ms ({1024 * 1000 / Math.Max(1, wms)} KB/s)");

sw.Reset();
int bad = 0;
using (var f = new FileStream(Dir + "/big.bin", FileMode.Open, FileAccess.Read)) {
    for (int c = 0; c < Chunks; c++) {
        sw.Start(); int n = f.Read(buf, 0, Chunk); sw.Stop();
        // chunk number + a few bytes of the pattern (start, middle, end)
        if (n != Chunk || buf[0] != (byte)c || buf[1] != (byte)(c >> 8) || buf[2] != (byte)17 ||
            buf[2048] != (byte)(2048 * 7 + 3) || buf[Chunk - 1] != (byte)((Chunk - 1) * 7 + 3)) bad++;
    }
}
int rms = (int)sw.ElapsedMilliseconds;
Console.WriteLine($"read back in {rms} ms ({1024 * 1000 / Math.Max(1, rms)} KB/s), {(bad == 0 ? "all chunks match" : bad + " chunks differ")}");
// SPI-NOR writes are bounded by the chip: erasing 64 KB blocks and programming 256-byte pages
// (~0.5 ms each). Reads run at the 32 MHz SPI clock.

Console.WriteLine($"free now {new DriveInfo(Dir).AvailableFreeSpace / 1024} KB");
File.Delete(Dir + "/big.bin");
File.Delete(Dir + "/hello.txt");
Console.WriteLine($"cleaned up: {new DriveInfo(Dir).AvailableFreeSpace / 1024} KB free");
