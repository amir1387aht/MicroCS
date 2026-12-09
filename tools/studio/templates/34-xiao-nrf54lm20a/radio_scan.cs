// A 2.4 GHz spectrum view with the proprietary radio: the strongest signal on every 2 MHz from
// 2400 to 2480 MHz (Radio.ChannelRssi), refreshed once a second. Wi-Fi channels 1 / 6 / 11
// show up around 2412 / 2437 / 2462 MHz, Bluetooth advertising at 2402 / 2426 / 2480.
if (!Drivers.Has("radio")) { Console.WriteLine("no Radio driver in this firmware"); return; }
Radio.Open(0, Radio.Rate1M, Radio.Raw);
while (true) {
    string line = "";
    for (int ch = 0; ch <= 80; ch += 2) {
        int best = -127;
        for (int k = 0; k < 4; k++) best = Math.Max(best, Radio.ChannelRssi(ch));
        line += best > -60 ? "#" : best > -75 ? "+" : best > -90 ? "." : " ";
    }
    Console.WriteLine($"2400 |{line}| 2480");
    Thread.Sleep(1000);
}
