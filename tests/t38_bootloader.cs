// args: --sim --sim-virtual
// Hal.Bootloader (HAL v7): the simulated board has no bootloader to restart into
Console.WriteLine($"bootloader={Hal.Has("Bootloader")} reset={Hal.Has("Reset")}");
try { Hal.Bootloader(); } catch (NotSupportedException e) { Console.WriteLine(e.Message); }
