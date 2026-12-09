// Proprietary 2.4 GHz radio, receiver side (ESB): every packet is acknowledged by the radio
// itself 130 us after it arrives, whatever the script is doing, and waits in a queue for
// Radio.Receive. Radio.SetAckPayload puts up to 32 bytes into the next acknowledgement - the
// reply the sender reads from Radio.AckData. Pair it with radio_ping.cs on another board.
if (!Drivers.Has("radio")) { Console.WriteLine("no Radio driver in this firmware"); return; }
Radio.Address = new byte[] { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 };
Radio.Open(40, Radio.Rate2M);
Radio.StartListening();
int n = 0;
Console.WriteLine("listening on channel 40 (2440 MHz)");
while (true) {
    byte[] p = Radio.Receive(1000);
    if (p == null) { Console.WriteLine("..."); continue; }
    n++;
    Console.WriteLine($"got \"{Encoding.UTF8.GetString(p)}\" ({p.Length} bytes, rssi {Radio.Rssi} dBm, dropped {Radio.Dropped})");
    Radio.SetAckPayload(Encoding.UTF8.GetBytes($"pong {n}"));
}
