// Proprietary 2.4 GHz radio, sender side: Enhanced ShockBurst (ESB), the packet format of the
// nRF24L01+ and of Nordic's `esb` library. Radio.Send waits for the receiver's acknowledgement
// and retransmits up to Radio.Retries times; it returns true once acknowledged. Run
// radio_listen.cs on a second board (same channel and address). The radio is shared with
// Bluetooth LE: one at a time, Ble.Disable() first if a script enabled it.
if (!Drivers.Has("radio")) { Console.WriteLine("no Radio driver in this firmware"); return; }
Radio.Address = new byte[] { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 };   // nRF24L01+ default (TX_ADDR)
Radio.TxPower = 0;                                             // dBm
Radio.Open(40, Radio.Rate2M);                                  // 2440 MHz, 2 Mbit/s, ESB
int ok = 0, sent = 0;
while (true) {
    string msg = $"ping {sent}";
    bool acked = Radio.Send(Encoding.UTF8.GetBytes(msg));
    sent++;
    if (acked) ok++;
    byte[] reply = Radio.AckData;                              // payload carried by the ACK
    string extra = reply != null ? " reply: " + Encoding.UTF8.GetString(reply) : "";
    Console.WriteLine($"{msg}: {(acked ? "ACK" : "lost")} after {Radio.Attempts} attempt(s), rssi {Radio.Rssi} dBm, {ok}/{sent}{extra}");
    Thread.Sleep(500);
}
