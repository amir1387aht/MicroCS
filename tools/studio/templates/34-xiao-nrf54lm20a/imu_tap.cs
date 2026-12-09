// Single and double taps from the on-board IMU's tap engine (LSM6DS3TR-C). Tap(mode) arms it:
// Imu.TapSingle, Imu.TapDouble, or both. With both, a double tap is never also reported as a
// single tap - a single arrives ~0.5 s later, once no second tap followed. Optional: the
// threshold in g (0.75) and the double-tap window in ms (500): Imu.Tap(mode, 1.0, 400).
// Taps queue up in the firmware, so nothing is lost while the script is busy. The RGB LED
// flashes blue for a single tap and green for a double tap. Tap the board; Stop to end.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware (or the IMU did not answer)"); return; }
try { Imu.Tap(Imu.TapSingle | Imu.TapDouble); }
catch (NotSupportedException e) { Console.WriteLine(e.Message); return; }
Imu.SetPower(true, false);                     // taps need only the accelerometer
Console.WriteLine($"tap detection on ({Imu.Name}) - tap the board");

void Flash(int ch) { PWM.Set(ch, 1000, 1.0); Thread.Sleep(80); PWM.Set(ch, 1000, 0.0); }
int singles = 0, doubles = 0;
while (true) {
    int t = Imu.ReadTap();
    if (t == Imu.TapSingle) { singles++; Console.WriteLine($"single tap {Imu.TapDirection}   ({singles} single, {doubles} double)"); Flash(1); }
    else if (t == Imu.TapDouble) { doubles++; Console.WriteLine($"DOUBLE tap {Imu.TapDirection}   ({singles} single, {doubles} double)"); Flash(2); }
    else Thread.Sleep(20);
}
