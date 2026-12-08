// PDM microphone gain, Microphone.Open(mic, rate[, channels[, gainDb]]): the custom config this
// board's on-board MSM261 responds to besides rate/channels (HAL v7, docs/HAL.md). gainDb is
// -20..20; out of range throws ArgumentOutOfRangeException.
if (!Hal.Has("Microphone")) { Console.WriteLine("no microphone in this firmware"); return; }
foreach (int gain in new[] { -20, -10, 0, 10, 20 }) {
    Microphone.Open(0, 16000, 1, gain);
    int level = Microphone.Level(0, 800);      // RMS of 50 ms, DC removed, 0..32767
    Console.WriteLine($"gain {gain,3} dB -> level {level,6}");
    Microphone.Close(0);
    Thread.Sleep(50);
}
try { Microphone.Open(0, 16000, 1, 30); } catch (ArgumentOutOfRangeException) { Console.WriteLine("gain 30 dB rejected (range is -20..20)"); }
