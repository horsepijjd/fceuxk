# Dot-source: watches emulator window titles on a background thread and sends every change as a
# UDP mark ("title <name> <text>") to kaillera_delay_proxy.py --mark-port, so the titles share the
# relay's clock with the captured Kaillera traffic (tests only).
#   [FkTitleMarks]::Start('172.30.52.147', 27999)
#   [FkTitleMarks]::Watch($hwnd, 'p1')
#   [FkTitleMarks]::Mark('load-state p1')
#   [FkTitleMarks]::Stop()
# GetWindowText on another process's window reads the stored caption without sending it a
# message, so a busy emulator thread does not delay the poll. Polls every 2 ms.
if (-not ('FkTitleMarks' -as [type])) {
Add-Type @"
using System;
using System.Collections.Generic;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
public static class FkTitleMarks {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint p);
  static UdpClient udp;
  static string host; static int port;
  static readonly List<IntPtr> wins = new List<IntPtr>();
  static readonly List<string> names = new List<string>();
  static readonly List<string> last = new List<string>();
  static volatile bool run;
  static Thread thread;
  public static readonly List<string> Seen = new List<string>();
  public static void Start(string h, int p) {
    host = h; port = p; udp = new UdpClient(); run = true;
    timeBeginPeriod(1);
    thread = new Thread(Loop); thread.IsBackground = true; thread.Start();
  }
  public static void Watch(IntPtr h, string name) { lock (wins) { wins.Add(h); names.Add(name); last.Add(null); } }
  public static void Mark(string text) {
    byte[] b = Encoding.UTF8.GetBytes(text);
    lock (Seen) Seen.Add(DateTime.Now.ToString("HH:mm:ss.fff") + " " + text);
    if (udp != null) udp.Send(b, b.Length, host, port);
  }
  public static string Text(IntPtr h) { var sb = new StringBuilder(1024); GetWindowText(h, sb, 1024); return sb.ToString(); }
  public static void Stop() { run = false; if (thread != null) thread.Join(1000); if (udp != null) udp.Close(); udp = null; }
  static void Loop() {
    var sb = new StringBuilder(1024);
    while (run) {
      lock (wins) {
        for (int i = 0; i < wins.Count; i++) {
          sb.Length = 0; GetWindowText(wins[i], sb, 1024);
          string t = sb.ToString();
          if (t != last[i]) { last[i] = t; Mark("title " + names[i] + " " + t); }
        }
      }
      Thread.Sleep(2);
    }
  }
}
"@
}
