// Every IMU sample, no gaps: Imu.StartStream(rateHz) runs accelerometer and gyroscope together
// through the chip's own FIFO; the firmware's IMU thread empties it into a buffer, so the script
// can pause (here 200 ms) without losing samples. Imu.ReadSamples() returns ax ay az (m/s^2)
// gx gy gz (rad/s) per sample, oldest first. Prints the sample rate actually achieved and the
// average of each block. Stop to end.
if (!Drivers.Has("imu")) { Console.WriteLine("no Imu driver in this firmware (or the IMU did not answer)"); return; }
double rate;
try { rate = Imu.StartStream(416); }
catch (NotSupportedException e) { Console.WriteLine(e.Message); return; }
Console.WriteLine($"streaming at {rate} Hz ({Imu.Name})");
var sw = Stopwatch.StartNew();
int total = 0;
while (true) {
    Thread.Sleep(200);                         // busy elsewhere: the samples wait in the buffer
    int n = 0;
    double ax = 0, ay = 0, az = 0, gz = 0;
    while (true) {
        double[] s = Imu.ReadSamples();
        if (s.Length == 0) break;
        for (int i = 0; i < s.Length; i += 6) { ax += s[i]; ay += s[i + 1]; az += s[i + 2]; gz += s[i + 5]; n++; }
    }
    total += n;
    if (n == 0) continue;
    double secs = sw.ElapsedMilliseconds / 1000.0;
    Console.WriteLine($"{n,4} samples ({total / secs:F0}/s, dropped {Imu.StreamDropped})  a = {ax / n:F2} {ay / n:F2} {az / n:F2}  gz = {gz / n:F3}");
}
