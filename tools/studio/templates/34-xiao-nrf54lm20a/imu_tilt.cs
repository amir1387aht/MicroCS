// Tilt from the on-board IMU's accelerometer (LSM6DS3TR-C; LSM6DSV16X on late V1 and V2 boards).
// The C# `Imu` class is a MicroCS driver (docs/guides/ZEPHYR.md), not one of the fixed
// Hal.Has(...) capabilities, so check it with Drivers.Has("imu"). The firmware switches the
// IMU's supply (nPM1300 LDO1) on and probes the chip at start-up, and the first reading sets
// +-4 g / +-500 dps at 104 Hz (120 Hz on the LSM6DSV16X) unless you call Imu.Configure.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware (or the IMU did not answer)"); return; }
Console.WriteLine($"IMU: {Imu.Name}  - tilt the board, Stop to end");
while (true) {
    double[] a = Imu.Accel();                  // ax, ay, az in m/s^2 (about 9.81 on one axis at rest)
    double[] g = Imu.Gyro();                   // gx, gy, gz in rad/s
    double pitch = Math.Atan2(a[0], Math.Sqrt(a[1] * a[1] + a[2] * a[2])) * 180.0 / Math.PI;
    double roll = Math.Atan2(a[1], a[2]) * 180.0 / Math.PI;
    double total = Math.Sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    Console.WriteLine($"accel {a[0],6:F2} {a[1],6:F2} {a[2],6:F2} |{total,5:F2}|  gyro {g[0],6:F2} {g[1],6:F2} {g[2],6:F2}  pitch {pitch,6:F1} roll {roll,6:F1}");
    Thread.Sleep(200);
}
