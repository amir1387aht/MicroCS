// Bluetooth LE and the proprietary radio in one firmware, one at a time: advertise over BLE for
// 10 s, switch the radio over to ESB and send for 10 s, and back. Ble.Disable() stops the
// Bluetooth controller and frees the radio; Radio.Close() hands it back. A BLE app (nRF Connect)
// sees "MicroCS-radio" only during the BLE phases.
if (!Drivers.Has("radio")) { Console.WriteLine("no Radio driver in this firmware"); return; }
if (!Hal.Has("Ble") || !Hal.Has("Ble.Advertise")) { Console.WriteLine("no Bluetooth LE in this firmware"); return; }
while (true) {
    Ble.Name = "MicroCS-radio";
    Ble.StartAdvertising();                    // enables Bluetooth LE, advertises the name
    Console.WriteLine("BLE: advertising for 10 s");
    Thread.Sleep(10000);
    Ble.StopAdvertising();
    Ble.Disable();

    Radio.Open(40, Radio.Rate2M);
    Console.WriteLine("ESB: sending for 10 s");
    int ok = 0;
    for (int i = 0; i < 20; i++) { if (Radio.Send(new byte[] { (byte)i })) ok++; Thread.Sleep(500); }
    Console.WriteLine($"ESB: {ok}/20 acknowledged");
    Radio.Close();
}
