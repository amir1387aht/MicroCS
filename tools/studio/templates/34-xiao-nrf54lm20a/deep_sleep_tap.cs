// Deep sleep (System OFF) until the board is tapped - or 60 s pass. Before System OFF the
// firmware powers the IMU's gyro down (the accelerometer and the tap engine keep running, so the
// tap can raise INT1), stops the microphone and puts the 8 MB flash into deep power-down. A wake
// is a reset: the script ends here, and after the wake the board boots again (boot.cs /
// main.cs run). Studio loses the connection while the board sleeps; reconnect afterwards.
if (!Drivers.Has("imu") || !Hal.Has("Power.DeepSleep.Pin")) { Console.WriteLine("needs the IMU and Power.DeepSleep"); return; }
Imu.Tap(Imu.TapSingle);
Imu.SetPower(true, false);
Console.WriteLine($"tap the board to wake it (INT1 = pin {Imu.TapPin}), or wait 60 s - sleeping in 3 s");
Thread.Sleep(3000);
while (Imu.ReadTap() != 0) { }                 // forget taps from before
Power.SetWakePin(Imu.TapPin, true);            // INT1 goes high on a tap
try { Power.DeepSleep(60000); }               // tap or 60 s
catch (NotSupportedException) { Power.DeepSleep(0); }   // firmware without the GRTC timer wake: tap only
