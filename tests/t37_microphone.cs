// args: --sim --sim-virtual
// Microphone (PDM, HAL v7) on the simulated board: a 1 kHz tone, amplitude 8000, DC +100
Console.WriteLine($"api {Hal.ApiVersion} mic={Hal.Has("Microphone")} count={Microphone.Count}");
Microphone.Open(0, 16000);
int[] s = Microphone.Read(0, 8);
Console.WriteLine("mono " + string.Join(",", s));
Console.WriteLine($"level {Microphone.Level(0, 256)}");
byte[] raw = Microphone.ReadBytes(0, 4);
Console.WriteLine($"bytes {raw.Length} {raw[0]} {raw[1]}");
Microphone.Close(0);
try { Microphone.Read(0, 4); } catch (IOException e) { Console.WriteLine("closed: " + e.GetType().Name); }
Microphone.Open(0, 16000, 2);
Console.WriteLine("stereo " + string.Join(",", Microphone.Read(0, 6)));
Microphone.Close(0);
try { Microphone.Open(0, 500); } catch (ArgumentOutOfRangeException) { Console.WriteLine("rate rejected"); }
try { Microphone.Open(0, 16000, 3); } catch (ArgumentOutOfRangeException) { Console.WriteLine("channels rejected"); }
try { Microphone.Open(1, 16000); } catch (ArgumentOutOfRangeException) { Console.WriteLine("mic 1 rejected"); }
