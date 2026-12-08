// Sound level meter on a PDM microphone (C# Microphone): the Seeed XIAO nRF54LM20A has one on
// board (PDM20), the nRF54LM20 DK takes an external one (nrf54lm20dk-pdm.overlay).
// Level = RMS of 1/16 s of audio, 0..32767 (signed 16-bit PCM, DC offset removed).
if (!Hal.Has("Microphone")) { Console.WriteLine("no microphone in this firmware"); return; }
Microphone.Open(0, 16000);          // 16 kHz mono; Microphone.Open(0, 16000, 2) for stereo
for (int i = 0; i < 20; i++) {
    int level = Microphone.Level(0, 1000);
    int bars = level / 512;
    Console.WriteLine($"{level,6} " + new string('#', bars > 40 ? 40 : bars));
    Thread.Sleep(50);
}
Microphone.Close(0);
