<#
.SYNOPSIS
UDP relay that logs every datagram in both directions (for comparing Kaillera / n02 peer-to-peer
implementations on the wire).

.DESCRIPTION
Listens on -Listen (the address the connecting peer is given) and forwards to -Target; replies
from the target go back to the last sender. Each line of -Log: milliseconds since start,
"C>T" (client to target) or "T>C", length, hex bytes. Stops after -Seconds. -DelayMs holds every datagram that long (both directions).

.EXAMPLE
.\udp_relay.ps1 -Listen 27990 -Target 127.0.0.1:27886 -Log relay.txt -Seconds 60
#>
param(
	[int]$Listen = 27990,
	[string]$Target = '127.0.0.1:27886',
	[string]$Log = 'relay.txt',
	[int]$Seconds = 60,
	# added one-way delay in each direction (ms)
	[int]$DelayMs = 0
)
$ErrorActionPreference = 'Stop'
if (-not ('FkUdpRelay' -as [type])) {
Add-Type @"
using System;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
public static class FkUdpRelay {
  public static void Run(int listen, string targetHost, int targetPort, string log, int seconds, int delayMs) {
    var queue = new System.Collections.Generic.List<Tuple<long, bool, byte[]>>();
    var front = new UdpClient(new IPEndPoint(IPAddress.Any, listen));
    var back = new UdpClient(new IPEndPoint(IPAddress.Any, 0));
    var target = new IPEndPoint(IPAddress.Parse(targetHost), targetPort);
    // Windows reports ICMP port unreachable as a receive error (WSAECONNRESET); ignore it.
    const int SIO_UDP_CONNRESET = -1744830452;
    front.Client.IOControl(SIO_UDP_CONNRESET, new byte[] { 0 }, null);
    back.Client.IOControl(SIO_UDP_CONNRESET, new byte[] { 0 }, null);
    IPEndPoint client = null;
    var sw = System.Diagnostics.Stopwatch.StartNew();
    using (var w = new StreamWriter(log, false)) {
      w.AutoFlush = true;
      while (sw.Elapsed.TotalSeconds < seconds) {
        bool any = false;
        if (front.Available > 0) {
          IPEndPoint from = new IPEndPoint(IPAddress.Any, 0);
          byte[] d = front.Receive(ref from);
          client = from;
          w.WriteLine(Line(sw, "C>T " + from, d));
          queue.Add(Tuple.Create(sw.ElapsedMilliseconds + delayMs, true, d));
          any = true;
        }
        if (back.Available > 0) {
          IPEndPoint from = new IPEndPoint(IPAddress.Any, 0);
          byte[] d = back.Receive(ref from);
          w.WriteLine(Line(sw, "T>C", d));
          queue.Add(Tuple.Create(sw.ElapsedMilliseconds + delayMs, false, d));
          any = true;
        }
        while (queue.Count > 0 && queue[0].Item1 <= sw.ElapsedMilliseconds) {
          var q = queue[0]; queue.RemoveAt(0);
          if (q.Item2) back.Send(q.Item3, q.Item3.Length, target);
          else if (client != null) front.Send(q.Item3, q.Item3.Length, client);
          any = true;
        }
        if (!any) System.Threading.Thread.Sleep(1);
      }
    }
  }
  static string Line(System.Diagnostics.Stopwatch sw, string dir, byte[] d) {
    var sb = new StringBuilder();
    sb.Append(sw.ElapsedMilliseconds).Append(' ').Append(dir).Append(' ').Append(d.Length).Append(' ');
    foreach (byte b in d) sb.Append(b.ToString("x2"));
    return sb.ToString();
  }
}
"@
}
$h, $p = $Target -split ':'
[FkUdpRelay]::Run($Listen, $h, [int]$p, [IO.Path]::GetFullPath($Log), $Seconds, $DelayMs)
