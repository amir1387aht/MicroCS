// Battery charger status on the XIAO nRF54LM20A's on-board nPM1300 PMIC: the C# `Charger`
// class is a MicroCS driver (docs/guides/ZEPHYR.md), not one of the fixed Hal.Has(...)
// capabilities, so check it with Drivers.Has("charger") - true only on a build with
// CONFIG_MICROCS_NPM1300_CHARGER=y and this board's charger devicetree node.
if (!Drivers.Has("charger")) { Console.WriteLine("no Charger driver in this firmware"); return; }
for (int i = 0; i < 20; i++) {
    Console.WriteLine($"{Charger.Status,-15} VBUS={Charger.VBusPresent} " +
        $"{Charger.BatteryVoltage:F2} V  {Charger.BatteryCurrent * 1000:F0} mA  die {Charger.DieTemperature:F1} C");
    if (Charger.Error != 0) Console.WriteLine($"  error reason: 0x{Charger.Error:X2}");
    Thread.Sleep(500);
}
