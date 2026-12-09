// Raw samples from the on-board PDM microphone: the first check when the level meter shows 0.
// Mono reads the left PDM channel (the one the MSM261 drives on this board); stereo shows both,
// so a microphone wired to the other channel is easy to spot. Make some noise while it runs.
// The firmware captures on its own thread into a buffer, so Microphone.Read(mic, n) takes any
// count; a stream that delivers no audio at all throws TimeoutException.
if (!Hal.Has("Microphone")) { Console.WriteLine("no microphone in this firmware"); return; }

void Stats(string what, int[] s, int start, int step) {
    int n = 0, min = 32767, max = -32768;
    int sum = 0;
    for (int i = start; i < s.Length; i += step) { int v = s[i]; if (v < min) min = v; if (v > max) max = v; sum += v; n++; }
    if (n == 0) { Console.WriteLine($"{what}: no samples"); return; }
    Console.WriteLine($"{what}: {n} samples, min {min}, max {max}, mean {sum / n}, span {max - min}");
}

try {
    Microphone.Open(0, 16000, 1, 20);
    Microphone.Read(0, 1600);                      // drop 100 ms of start-up
    int[] mono = Microphone.Read(0, 1600);         // 100 ms
    Microphone.Close(0);
    Stats("mono (left)", mono, 0, 1);
    string first = "";
    for (int i = 0; i < 16 && i < mono.Length; i++) first += mono[i] + " ";
    Console.WriteLine("first samples: " + first);

    Microphone.Open(0, 16000, 2, 20);
    Microphone.Read(0, 3200);
    int[] st = Microphone.Read(0, 3200);           // 100 ms, interleaved L R L R ...
    Microphone.Close(0);
    Stats("stereo left ", st, 0, 2);
    Stats("stereo right", st, 1, 2);
    Console.WriteLine("span 0 = the channel carries no sound (unpowered, or the other channel)");
} catch (TimeoutException) {
    Microphone.Close(0);
    Console.WriteLine("no audio from the PDM driver at all: the stream never delivered a block");
}
