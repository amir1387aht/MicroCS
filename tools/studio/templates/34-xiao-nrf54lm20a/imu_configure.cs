// Custom configuration for the on-board LSM6DS3TR-C: Imu.Configure(accelRangeG, accelRateHz,
// gyroRangeDps, gyroRateHz) - any argument <= 0 keeps that setting as it is. Every value is the
// sensor driver's own (Zephyr's generic SENSOR_ATTR_FULL_SCALE / SENSOR_ATTR_SAMPLING_FREQUENCY):
// the LSM6DSx family only accepts its documented discrete codes, so an unsupported combination
// throws ArgumentException rather than silently rounding.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware"); return; }

double[] before = Imu.Accel();
Console.WriteLine($"default range: {before[0]:F2} {before[1]:F2} {before[2]:F2} m/s^2");

try {
    Imu.Configure(4, 104, 500, 104);         // +-4 g, +-500 dps, both sampled at 104 Hz
    Console.WriteLine("configured: +-4 g / +-500 dps / 104 Hz");
} catch (ArgumentException e) {
    Console.WriteLine("rejected: " + e.Message);
} catch (NotSupportedException) {
    Console.WriteLine("this sensor driver does not support Configure");
}

double[] after = Imu.Accel();
Console.WriteLine($"after:         {after[0]:F2} {after[1]:F2} {after[2]:F2} m/s^2");
