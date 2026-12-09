// The nPM1300's own LED drivers (LED0..LED2). Each runs in a mode: Pmic.LedError (lights on a
// charger error), Pmic.LedCharging (lights while charging) or Pmic.LedHost (the script switches
// it with Pmic.Led). Which pins have an LED fitted depends on the board. The mode set here lasts
// until the next reset.
if (!Drivers.Has("charger")) { Console.WriteLine("no PMIC driver in this firmware"); return; }
string[] names = { "error", "charging", "host" };
for (int i = 0; i < 3; i++) Console.WriteLine($"LED{i}: {names[Pmic.GetLedMode(i)]}");
Pmic.LedMode(1, Pmic.LedCharging);             // LED1 shows charging by itself
Pmic.LedMode(2, Pmic.LedHost);
Console.WriteLine("LED1 = charging indicator, LED2 blinks");
for (int i = 0; i < 20; i++) { Pmic.Led(2, i % 2 == 0); Thread.Sleep(250); }
Pmic.Led(2, false);
