# Captures one window (even when covered) with PrintWindow. Usage: shotwin.ps1 <pid> <title regex> <out.png>
param([int]$ProcessId, [string]$Title, [string]$Out)
Add-Type -AssemblyName System.Drawing
if (-not ('KShot' -as [type])) {
Add-Type -ReferencedAssemblies System.Drawing @"
using System;
using System.Runtime.InteropServices;
using System.Collections.Generic;
public class KShot {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder s, int n);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  public static IntPtr Find(uint pid, string re) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, p) => { uint q; GetWindowThreadProcessId(h, out q);
      if (q == pid && IsWindowVisible(h)) { var s = new System.Text.StringBuilder(512); GetWindowText(h, s, 512);
        if (System.Text.RegularExpressions.Regex.IsMatch(s.ToString(), re)) { found = h; return false; } }
      return true; }, IntPtr.Zero);
    return found;
  }
  public static void Save(IntPtr h, string path) {
    RECT r; GetWindowRect(h, out r);
    using (var b = new System.Drawing.Bitmap(r.R - r.L, r.B - r.T)) {
      using (var g = System.Drawing.Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
      b.Save(path, System.Drawing.Imaging.ImageFormat.Png);
    }
  }
}
"@
}
$h = [KShot]::Find([uint32]$ProcessId, $Title)
if ($h -eq [IntPtr]::Zero) { "no window '$Title'"; exit 1 }
[KShot]::Save($h, $Out)
"saved $Out"
