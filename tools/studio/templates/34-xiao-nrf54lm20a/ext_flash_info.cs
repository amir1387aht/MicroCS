// The XIAO nRF54LM20A's external SPI-NOR flash as a second file system at "/ext": 8 MB PY25Q64
// on V1 boards, 16 MB PY25Q128 on V2. "/" is the internal RRAM (996 KB, the 1 MB after the
// firmware) - see the Files templates for that one. "/ext" is formatted on first use and keeps
// its files across resets and firmware updates, like "/".
//
// Buffers stay small on purpose: every array element is one MicroCS value (8 bytes), so a
// byte[65536] would need 512 KB of heap. 4 KB chunks are plenty for streaming.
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

// 1 MB write + read back + verify, with throughput
int Chunk = 4096;
int Chunks = 256;                              // 256 * 4 KB = 1 MB
byte[] buf = new byte[Chunk];
var sw = Stopwatch.StartNew();
using (var f = new FileStream(Dir + "/big.bin", FileMode.Create, FileAccess.Write)) {
    for (int c = 0; c < Chunks; c++) {
        for (int i = 0; i < Chunk; i++) buf[i] = (byte)(i + c);
        f.Write(buf, 0, Chunk);
    }
}
int wms = (int)sw.ElapsedMilliseconds;
Console.WriteLine($"wrote {File.GetLength(Dir + "/big.bin") / 1024} KB in {wms} ms ({1024 * 1000 / Math.Max(1, wms)} KB/s)");

sw.Restart();
int bad = 0;
using (var f = new FileStream(Dir + "/big.bin", FileMode.Open, FileAccess.Read)) {
    for (int c = 0; c < Chunks; c++) {
        int n = f.Read(buf, 0, Chunk);
        for (int i = 0; i < n; i++) if (buf[i] != (byte)(i + c)) bad++;
    }
}
int rms = (int)sw.ElapsedMilliseconds;
Console.WriteLine($"read back in {rms} ms ({1024 * 1000 / Math.Max(1, rms)} KB/s), {(bad == 0 ? "all bytes match" : bad + " bytes differ")}");

Console.WriteLine($"free now {new DriveInfo(Dir).AvailableFreeSpace / 1024} KB");
File.Delete(Dir + "/big.bin");
File.Delete(Dir + "/hello.txt");
Console.WriteLine($"cleaned up: {new DriveInfo(Dir).AvailableFreeSpace / 1024} KB free");
