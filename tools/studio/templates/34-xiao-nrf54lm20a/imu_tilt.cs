// Tilt from the on-board LSM6DS3TR-C accelerometer: the C# `Imu` class is a MicroCS driver
// (docs/guides/ZEPHYR.md), not one of the fixed Hal.Has(...) capabilities, so check it with
// Drivers.Has("imu") - true only on a build with CONFIG_MICROCS_IMU=y and this board's IMU
// devicetree alias (imu0).
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware"); return; }
for (int i = 0; i < 30; i++) {
    double[] a = Imu.Accel();                  // ax, ay, az in m/s^2 (gravity ~9.81 on one axis at rest)
    double[] g = Imu.Gyro();                    // gx, gy, gz in rad/s
    double pitch = Math.Atan2(a[0], Math.Sqrt(a[1] * a[1] + a[2] * a[2])) * 180.0 / Math.PI;
    double roll = Math.Atan2(a[1], a[2]) * 180.0 / Math.PI;
    Console.WriteLine($"accel {a[0],6:F2} {a[1],6:F2} {a[2],6:F2}  gyro {g[0],6:F2} {g[1],6:F2} {g[2],6:F2}  pitch {pitch,6:F1} roll {roll,6:F1}");
    Thread.Sleep(100);
}
