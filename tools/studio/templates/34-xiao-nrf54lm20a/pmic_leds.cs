// The nPM1300's LED drivers. On the XIAO nRF54LM20A only LED1 has an LED: the small red one
// (through 10 kOhm, so it is dim). LED0 and LED2 are not connected. The firmware leaves LED1 as
// the charging light (lit while the battery charges); a script can take it over in host mode
// with Pmic.Led and hand it back with Pmic.LedMode(1, Pmic.LedCharging).
if (!Drivers.Has("charger")) { Console.WriteLine("no PMIC driver in this firmware"); return; }
string[] names = { "error", "charging", "host" };
for (int i = 0; i < 3; i++) Console.WriteLine($"LED{i}: {names[Pmic.GetLedMode(i)]}");
Pmic.LedMode(1, Pmic.LedHost);                 // the script drives LED1 now
Console.WriteLine("LED1 blinks for 5 s");
for (int i = 0; i < 20; i++) { Pmic.Led(1, i % 2 == 0); Thread.Sleep(250); }
Pmic.Led(1, false);
Pmic.LedMode(1, Pmic.LedCharging);             // back to the charging light
Console.WriteLine("LED1 is the charging light again");
