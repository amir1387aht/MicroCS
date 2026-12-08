// Record 1 second from the PDM microphone into a WAV file (/rec.wav, 16 kHz, 16-bit mono).
// Download it with Studio's file browser and play it on the PC.
if (!Hal.Has("Microphone") || !Hal.Has("Filesystem.Streams")) { Console.WriteLine("needs Microphone and file streams"); return; }
const int Rate = 16000;
const int Bytes = Rate * 2;                     // one second of 16-bit mono
byte[] header = new byte[44];
void Text(int at, string s) { for (int i = 0; i < s.Length; i++) header[at + i] = (byte)s[i]; }
void Num(int at, int v, int n) { for (int b = 0; b < n; b++) header[at + b] = (byte)(v >> (8 * b)); }
Text(0, "RIFF"); Num(4, 36 + Bytes, 4); Text(8, "WAVEfmt ");
Num(16, 16, 4); Num(20, 1, 2); Num(22, 1, 2); Num(24, Rate, 4); Num(28, Rate * 2, 4); Num(32, 2, 2); Num(34, 16, 2);
Text(36, "data"); Num(40, Bytes, 4);
var file = File.Create("/rec.wav");
try
{
    file.Write(header, 0, header.Length);
    Microphone.Open(0, Rate);
    int left = Bytes;
    while (left > 0)
    {
        byte[] pcm = Microphone.ReadBytes(0, left < 256 ? left : 256);   // 256 bytes = 8 ms
        if (pcm.Length == 0) break;
        file.Write(pcm, 0, pcm.Length);
        left -= pcm.Length;
    }
    Microphone.Close(0);
    Console.WriteLine($"wrote /rec.wav ({file.Length} bytes)");
}
finally { file.Dispose(); }
