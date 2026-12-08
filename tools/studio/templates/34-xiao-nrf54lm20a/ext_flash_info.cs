// File system space on the XIAO nRF54LM20A: 996 KB of RRAM by default, or the board's 8 MB
// PY25Q64 SPI-NOR flash when built with xiao_nrf54lm20a-extflash.overlay / .conf (V1 boards).
var d = new DriveInfo("/");
bool big = d.AvailableFreeSpace > 1100 * 1024;
Console.WriteLine($"{d.DriveFormat}: {d.TotalSize / 1024} KB total, {d.AvailableFreeSpace / 1024} KB free");

File.WriteAllText("/hello.txt", "hello from the file system\n");
Console.WriteLine(File.ReadAllText("/hello.txt"));

// a 1 MB file needs the external flash; on the 996 KB RRAM layout the write stops with IOException
byte[] chunk = new byte[65536];
for (int i = 0; i < chunk.Length; i++) chunk[i] = (byte)i;
if (!big) { Console.WriteLine("less than 1.1 MB free: skipping the 1 MB file (RRAM layout)"); File.Delete("/hello.txt"); return; }
using (var f = new FileStream("/big.bin", FileMode.Create, FileAccess.Write)) {
    for (int i = 0; i < 16; i++) f.Write(chunk, 0, chunk.Length);     // 16 * 64 KB = 1 MB
}
Console.WriteLine($"/big.bin: {File.GetLength("/big.bin") / 1024} KB written");
File.Delete("/big.bin");
File.Delete("/hello.txt");
