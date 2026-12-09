// The lowest power state of the XIAO nRF54LM20A: the nPM1300 PMIC switches every regulator
// off - the nRF54, IMU, microphone, flash and (V1) the on-board USB debugger lose power, only the
// PMIC's timer runs. After the time it powers the board up again: a full new boot (boot.cs /
// main.cs run). Plugging USB in also wakes it. On battery only: with USB connected the PMIC
// cannot hibernate and this throws. For a sleep that keeps the rails, see deep_sleep_tap.cs.
if (!Drivers.Has("charger")) { Console.WriteLine("no PMIC driver in this firmware"); return; }
Console.WriteLine($"battery {Charger.BatteryVoltage:F2} V, USB {(Charger.VBusPresent ? "connected" : "not connected")}");
try {
    Console.WriteLine("hibernating for 30 s ...");
    Thread.Sleep(200);
    Pmic.Hibernate(30000);
} catch (InvalidOperationException e) {
    Console.WriteLine(e.Message);              // USB connected: unplug and run from the battery
}
