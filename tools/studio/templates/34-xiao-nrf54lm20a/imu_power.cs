// Switching the on-board IMU on and off at run time. Sleep() powers the accelerometer and the
// gyro down (the chip keeps its settings and draws a few uA); Wake() restores the last range and
// rate. SetPower(accel, gyro) switches them separately - the gyro takes most of the current, so
// SetPower(true, false) is the cheap way to keep tilt / tap detection. Reading a sensor that is
// off throws InvalidOperationException.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware (or the IMU did not answer)"); return; }

void Show(string what) {
    Console.WriteLine($"{what,-26} accel {(Imu.AccelOn ? "on " : "off")}  gyro {(Imu.GyroOn ? "on " : "off")}");
}

Show("at start");
double[] a = Imu.Accel();
Console.WriteLine($"  accel {a[0]:F2} {a[1]:F2} {a[2]:F2} m/s^2");

Imu.SetPower(true, false);                     // gyro off, accelerometer keeps running
Show("SetPower(true, false)");
a = Imu.Accel();
Console.WriteLine($"  accel {a[0]:F2} {a[1]:F2} {a[2]:F2} m/s^2");
try { Imu.Gyro(); } catch (InvalidOperationException e) { Console.WriteLine("  Gyro(): " + e.Message); }

Imu.Sleep();                                   // everything off
Show("Sleep()");
Thread.Sleep(2000);                            // ... the board does something else ...

var sw = Stopwatch.StartNew();
Imu.Wake();                                    // back on; the next reading waits for a fresh sample
double[] r = Imu.Read();
Show("Wake()");
Console.WriteLine($"  first reading after {sw.ElapsedMilliseconds} ms: accel {r[0]:F2} {r[1]:F2} {r[2]:F2}  gyro {r[3]:F3} {r[4]:F3} {r[5]:F3}");
