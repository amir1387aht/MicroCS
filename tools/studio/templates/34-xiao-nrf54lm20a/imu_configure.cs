// Custom range and sample rate for the on-board IMU: Imu.Configure(accelRangeG, accelRateHz,
// gyroRangeDps, gyroRateHz) - an argument <= 0 keeps that setting. Every value is the sensor
// driver's own (Zephyr's SENSOR_ATTR_FULL_SCALE / SENSOR_ATTR_SAMPLING_FREQUENCY) and only its
// documented discrete codes are accepted: the LSM6DS3TR-C runs 12.5/26/52/104/208/416/833.. Hz,
// the LSM6DSV16X (late V1 and V2 boards) 7.5/15/30/60/120/240/480.. Hz. An unsupported value
// throws ArgumentException instead of being rounded.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware (or the IMU did not answer)"); return; }
Console.WriteLine($"IMU: {Imu.Name}");

void Show(string what) {
    double[] r = Imu.Read();                   // ax ay az (m/s^2), gx gy gz (rad/s) from one sample
    Console.WriteLine($"{what,-22} accel {r[0],6:F2} {r[1],6:F2} {r[2],6:F2}  gyro {r[3],6:F3} {r[4],6:F3} {r[5],6:F3}");
}
bool TrySet(double g, double hz, double dps) {
    try { Imu.Configure(g, hz, dps, hz); return true; }
    catch (ArgumentException) { return false; }
}

Show("default (4 g, 500 dps)");
foreach (int g in new[] { 2, 8, 16 }) {
    // 104 Hz on the LSM6DS3TR-C, 120 Hz on the LSM6DSV16X
    if (TrySet(g, 104, 1000) || TrySet(g, 120, 1000)) Show($"+-{g} g, +-1000 dps");
    else Console.WriteLine($"+-{g} g rejected by this chip");
    Thread.Sleep(100);
}
try { Imu.Configure(3, 0, 0, 0); } catch (ArgumentException e) { Console.WriteLine("3 g rejected: " + e.Message); }
if (!TrySet(4, 104, 500)) TrySet(4, 120, 500);   // back to the default
Console.WriteLine("back to +-4 g / +-500 dps");
