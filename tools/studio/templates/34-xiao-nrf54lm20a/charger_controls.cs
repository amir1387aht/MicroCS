// The nPM1300 charger's controls: battery percentage (a voltage estimate - read at rest), charging
// on / off, the charge current and the USB input current limit, and what the USB port offers.
if (!Drivers.Has("charger")) { Console.WriteLine("no Charger driver in this firmware"); return; }
Console.WriteLine($"battery {Charger.BatteryVoltage:F2} V, about {Charger.BatteryPercent} %, status {Charger.Status}");
Console.WriteLine($"USB {(Charger.VBusPresent ? "connected" : "not connected")}, port offers {Charger.VBusAvailable} mA, limit {Charger.VBusLimit} mA");
Console.WriteLine($"charging {(Charger.Enabled ? "allowed" : "off")}, charge current {Charger.ChargeCurrent} mA");
Charger.ChargeCurrent = 100;                   // mA, 32 .. 800 in 2 mA steps (the cell's limit!)
Charger.VBusLimit = 500;                       // mA from USB, 100 .. 1500 in 100 mA steps
Console.WriteLine($"now {Charger.ChargeCurrent} mA charge current, {Charger.VBusLimit} mA USB limit");
Charger.Enabled = false;
Thread.Sleep(2000);
Console.WriteLine($"charging off: {Charger.Status}, {Charger.BatteryCurrent * 1000:F0} mA");
Charger.Enabled = true;                        // also clears a charger error
Thread.Sleep(2000);
Console.WriteLine($"charging on:  {Charger.Status}, {Charger.BatteryCurrent * 1000:F0} mA");
