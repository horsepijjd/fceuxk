# Drives n02's JUCE windows with posted messages plus the kvirt.dll virtual mouse (no real
# input, no focus change). The process must have kvirt loaded (kdllbench loads it, kinject for
# FCEUXK).
# ui.ps1 list <pid>
# ui.ps1 click <pid> <title regex> <x> <y> [double]      (client coordinates)
# ui.ps1 type <pid> <title regex> <text>
# ui.ps1 key <pid> <title regex> <vk>                    (e.g. 13 Enter, 9 Tab, 8 Backspace)
# ui.ps1 cmd <pid> <title regex> <id>                    (WM_COMMAND to a normal Win32 window)
param([string]$Cmd, [int]$ProcessId, [string]$Title = '.', [string]$A = '', [string]$B = '', [string]$Extra = '')
if (-not ('KUi' -as [type])) {
Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Collections.Generic;
public class KUi {
  public delegate bool EnumProc(IntPtr h, IntPtr p);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr p);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h, System.Text.StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  public static List<IntPtr> Of(uint pid) {
    var l = new List<IntPtr>();
    EnumWindows((h, p) => { uint q; GetWindowThreadProcessId(h, out q); if (q == pid && IsWindowVisible(h)) l.Add(h); return true; }, IntPtr.Zero);
    return l;
  }
  public static string Text(IntPtr h) { var s = new System.Text.StringBuilder(512); GetWindowText(h, s, 512); return s.ToString(); }
  public static string Cls(IntPtr h) { var s = new System.Text.StringBuilder(256); GetClassName(h, s, 256); return s.ToString(); }
}
"@
}
function Find-Win {
    foreach ($h in [KUi]::Of([uint32]$ProcessId)) { if ([KUi]::Text($h) -match $Title -and [KUi]::Cls($h) -like 'JUCE*') { return $h } }
    foreach ($h in [KUi]::Of([uint32]$ProcessId)) { if ([KUi]::Text($h) -match $Title) { return $h } }
    throw "no window matching '$Title' in process $ProcessId"
}
function MakeLParam([int]$x, [int]$y) { [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF)) }
function Set-Virtual($h, [int]$x, [int]$y, [int]$buttons) {
    $p = New-Object KUi+POINT; $p.X = $x; $p.Y = $y
    [void][KUi]::ClientToScreen($h, [ref]$p)
    $map = [System.IO.MemoryMappedFiles.MemoryMappedFile]::OpenExisting("Local\FKVirtualInput$ProcessId")
    $v = $map.CreateViewAccessor(0, 32)
    $v.Write(0, [int]$p.X); $v.Write(4, [int]$p.Y); $v.Write(8, [long]$h); $v.Write(16, [int]$buttons); $v.Write(20, [int]1)
    $v.Dispose(); $map.Dispose()
}
switch ($Cmd) {
    'list' {
        foreach ($h in [KUi]::Of([uint32]$ProcessId)) {
            $r = New-Object KUi+RECT; [void][KUi]::GetWindowRect($h, [ref]$r)
            $cr = New-Object KUi+RECT; [void][KUi]::GetClientRect($h, [ref]$cr)
            "$h '$([KUi]::Text($h))' $([KUi]::Cls($h)) window $($r.L),$($r.T) $($r.R-$r.L)x$($r.B-$r.T) client $($cr.R)x$($cr.B)"
        }
    }
    'click' {
        $h = Find-Win; $x = [int]$A; $y = [int]$B
        Set-Virtual $h $x $y 0
        [void][KUi]::PostMessage($h, 0x0200, [IntPtr]0, (MakeLParam $x $y)); Start-Sleep -Milliseconds 60
        Set-Virtual $h $x $y 1
        [void][KUi]::PostMessage($h, 0x0201, [IntPtr]1, (MakeLParam $x $y)); Start-Sleep -Milliseconds 90
        Set-Virtual $h $x $y 0
        [void][KUi]::PostMessage($h, 0x0202, [IntPtr]0, (MakeLParam $x $y))
        if ($Extra -eq 'double') {
            Start-Sleep -Milliseconds 60
            Set-Virtual $h $x $y 1
            [void][KUi]::PostMessage($h, 0x0201, [IntPtr]1, (MakeLParam $x $y)); Start-Sleep -Milliseconds 60
            Set-Virtual $h $x $y 0
            [void][KUi]::PostMessage($h, 0x0202, [IntPtr]0, (MakeLParam $x $y))
        }
        Start-Sleep -Milliseconds 100
        "clicked $h at $x,$y"
    }
    'slowclick' {
        $h = Find-Win; $x = [int]$A; $y = [int]$B
        for ($k = 0; $k -lt 6; $k++) { Set-Virtual $h $x $y 0; [void][KUi]::PostMessage($h, 0x0200, [IntPtr]0, (MakeLParam $x $y)); Start-Sleep -Milliseconds 80 }
        Set-Virtual $h $x $y 1; [void][KUi]::PostMessage($h, 0x0201, [IntPtr]1, (MakeLParam $x $y)); Start-Sleep -Milliseconds 300
        Set-Virtual $h $x $y 0; [void][KUi]::PostMessage($h, 0x0202, [IntPtr]0, (MakeLParam $x $y)); Start-Sleep -Milliseconds 300
        "slow-clicked $h at $x,$y"
    }
    'type' {
        $h = Find-Win
        foreach ($ch in $A.ToCharArray()) { [void][KUi]::PostMessage($h, 0x0102, [IntPtr][int]$ch, [IntPtr]1); Start-Sleep -Milliseconds 15 }
        "typed $($A.Length) chars"
    }
    'key' {
        $h = Find-Win; $vk = [int]$A
        [void][KUi]::PostMessage($h, 0x0100, [IntPtr]$vk, [IntPtr]1); Start-Sleep -Milliseconds 40
        [void][KUi]::PostMessage($h, 0x0101, [IntPtr]$vk, [IntPtr]0xC0000001)
        "key $vk"
    }
    'cmd' {
        $h = Find-Win
        [void][KUi]::PostMessage($h, 0x0111, [IntPtr][int]$A, [IntPtr]0)
        "command $A to $h"
    }
}
