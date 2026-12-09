// Sound level meter on the on-board PDM microphone (MSM261, powered from the nPM1300 LDO1 -
// the firmware switches it on before the first capture). Microphone.Level(mic, samples) is the
// RMS of the next `samples` samples with the DC offset removed, 0..32767; Microphone.Open's
// fourth argument is the gain, -20..20 dB in 0.5 dB steps (ArgumentOutOfRangeException outside).
// Speak, clap or tap the board; Stop to end. The gain steps down every 3 seconds.
// The firmware captures on its own thread in 10 ms blocks; the meter averages 100 ms per line only
// to keep the console readable. No audio at all from the PDM driver throws TimeoutException.
if (!Hal.Has("Microphone")) { Console.WriteLine("no microphone in this firmware"); return; }

int rate = 16000;
int window = 1600;                             // 100 ms per reading
int[] gains = new[] { 20, 10, 0 };          // dB; the MSM261 is quiet, start loud
int peak = 0;
int round = 0;
while (true) {
    int gain = gains[round % gains.Length];
    round++;
    Microphone.Open(0, rate, 1, gain);
    try { Microphone.Level(0, 480); }          // drop 30 ms: the microphone's start-up
    catch (TimeoutException) { Console.WriteLine("no audio from the PDM driver (run mic_raw.cs)"); Microphone.Close(0); return; }
    Console.WriteLine($"--- gain {gain} dB");
    for (int i = 0; i < 30; i++) {
        int level = Microphone.Level(0, window);
        if (level > peak) peak = level;
        double db = level > 0 ? 20 * Math.Log10(level / 32767.0) : -96;   // dBFS
        int bars = Math.Clamp((int)((db + 72) / 2), 0, 36);                  // -72..0 dBFS
        Console.WriteLine($"{level,6} {db,6:F1} dBFS |{new string('#', bars)}{new string(' ', 36 - bars)}| peak {peak}");
    }
    Microphone.Close(0);
}
