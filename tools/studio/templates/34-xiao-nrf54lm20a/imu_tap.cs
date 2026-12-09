// Single and double taps from the on-board IMU's tap engine (LSM6DS3TR-C, or the LSM6DSV16X on
// late boards). The chip's INT1 line wakes the firmware's IMU thread, which tells single from
// double taps (Seeed's scheme) and calls Imu.OnTap on this script's thread - no polling loop.
// With both modes a single tap arrives ~0.55 s after the tap, once no second tap followed; a
// double tap is never also a single. Optional: the threshold in g (0.75) and the double-tap
// window in ms (500): Imu.Tap(mode, 1.0, 400). The RGB LED flashes blue for a single tap and
// green for a double tap. Tap the board; Stop to end.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware (or the IMU did not answer)"); return; }

void Flash(int ch) { PWM.Set(ch, 1000, 1.0); Thread.Sleep(80); PWM.Set(ch, 1000, 0.0); }
int singles = 0, doubles = 0;
Imu.OnTap((type, dir) => {
    if (type == Imu.TapSingle) { singles++; Console.WriteLine($"single tap {Imu.DirectionName(dir)}   ({singles} single, {doubles} double)"); Flash(1); }
    else { doubles++; Console.WriteLine($"DOUBLE tap {Imu.DirectionName(dir)}   ({singles} single, {doubles} double)"); Flash(2); }
});
try { Imu.Tap(Imu.TapSingle | Imu.TapDouble); }
catch (NotSupportedException e) { Console.WriteLine(e.Message); return; }
Imu.SetPower(true, false);                     // taps need only the accelerometer
Console.WriteLine($"tap detection on ({Imu.Name}) - tap the board");
Hal.Run();                                     // runs the callbacks until Stop
