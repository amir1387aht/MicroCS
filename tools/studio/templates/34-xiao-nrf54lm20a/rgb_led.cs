// The RGB LED of the XIAO nRF54LM20A on PWM20: PWM 0 = red (P1.22), PWM 1 = blue (P1.23),
// PWM 2 = green (P1.24). The LED is active low; the board devicetree marks the three channels
// inverted, so duty 1.0 is full brightness and 0.0 is off. One PWM instance drives all three, so
// they share one frequency - use the same Hz everywhere. Don't drive "LED0".."LED2" as GPIO
// pins while PWM uses them. Stop ends the script (the LED keeps its last colour).

// r, g, b 0.0 .. 1.0; squared, because the eye sees brightness roughly logarithmically
void Rgb(double r, double g, double b) {
    PWM.Set(0, 1000, r * r);
    PWM.Set(2, 1000, g * g);
    PWM.Set(1, 1000, b * b);
}
double Clip(double x) { return x < 0.0 ? 0.0 : x > 1.0 ? 1.0 : x; }

// 1. each channel on its own
string[] names = new[] { "red (PWM 0)", "blue (PWM 1)", "green (PWM 2)" };
for (int ch = 0; ch < 3; ch++) {
    Console.WriteLine(names[ch]);
    for (int c = 0; c < 3; c++) PWM.Set(c, 1000, c == ch ? 1.0 : 0.0);
    Thread.Sleep(600);
}
Console.WriteLine("white"); Rgb(1, 1, 1); Thread.Sleep(600);
Console.WriteLine("off");   Rgb(0, 0, 0); Thread.Sleep(300);

// 2. breathe: red fades in and out
Console.WriteLine("breathing red");
for (int i = 0; i <= 100; i++) { Rgb(i / 100.0, 0, 0); Thread.Sleep(8); }
for (int i = 100; i >= 0; i--) { Rgb(i / 100.0, 0, 0); Thread.Sleep(8); }

// 3. colour wheel: hue 0..1 -> red, yellow, green, cyan, blue, magenta, red
Console.WriteLine("rainbow - Stop to end");
double hue = 0;
while (true) {
    double h = hue * 6;
    Rgb(Clip(Math.Abs(h - 3) - 1), Clip(2 - Math.Abs(h - 2)), Clip(2 - Math.Abs(h - 4)));
    hue += 0.004;
    if (hue >= 1) hue -= 1;
    Thread.Sleep(20);
}
