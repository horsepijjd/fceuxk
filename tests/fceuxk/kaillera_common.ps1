# Shared helpers for the Kaillera Win32 tests (dot-source this file).
# Runs in Windows PowerShell 5.1 and PowerShell 7.

Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class FkKUser32 {
	public delegate bool EnumProc(IntPtr h, IntPtr l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string cls, string title);
	[DllImport("user32.dll")] public static extern IntPtr PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
	[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
	[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
}
'@

$script:WM_COMMAND = 0x111; $script:WM_CLOSE = 0x10; $script:WM_CHAR = 0x102; $script:WM_KEYDOWN = 0x100
$script:ID_FK_KAILLERA = 46002; $script:ID_FK_DISCONNECT = 46009; $script:ID_FK_SEND_CHAT = 46006
$script:MENU_LOADSTATE = 40343; $script:MENU_SAVESTATE = 40344

function Get-WindowTitle([IntPtr]$h) { $sb = New-Object Text.StringBuilder 512; [void][FkKUser32]::GetWindowText($h, $sb, 512); $sb.ToString() }

# Visible top-level windows of a process.
function Get-ProcessWindows([int]$processId) {
	$list = New-Object System.Collections.Generic.List[IntPtr]
	$cb = [FkKUser32+EnumProc]{ param($h, $l) $p = [uint32]0; [void][FkKUser32]::GetWindowThreadProcessId($h, [ref]$p); if ($p -eq $processId -and [FkKUser32]::IsWindowVisible($h)) { $list.Add($h) }; return $true }
	[void][FkKUser32]::EnumWindows($cb, [IntPtr]::Zero)
	return $list
}

# iNES MMC1 game with battery RAM. Reset: wait two frames, copy $6000 to $08, enable NMI, loop.
# NMI: count frames ($00), read 24 bits from $4016/$4017 (pads 1-4 with the Four Score) into
# $01-$06, mix them with the battery byte into $07, store $07 in $0200+frame and in $6000.
# The RAM therefore depends on every player's input and on player 1's battery save.
function New-KailleraTestRom([byte]$tag) {
	$rom = New-Object byte[] (16 + 32768 + 8192)
	[byte[]]$header = 0x4E, 0x45, 0x53, 0x1A, 2, 1, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0
	[Array]::Copy($header, $rom, 16)
	[byte[]]$reset = 0x78, 0xD8, 0xA2, 0xFF, 0x9A,
		0x2C, 0x02, 0x20, 0x10, 0xFB,
		0x2C, 0x02, 0x20, 0x10, 0xFB,
		0xAD, 0x00, 0x60, 0x85, 0x08,
		0xA9, 0x80, 0x8D, 0x00, 0x20,
		0x4C, 0x19, 0xC0
	[byte[]]$nmi = 0x48, 0x8A, 0x48, 0xE6, 0x00,
		0xA9, 0x01, 0x8D, 0x16, 0x40, 0xA9, 0x00, 0x8D, 0x16, 0x40,
		0xA2, 0x18,
		0xAD, 0x16, 0x40, 0x4A, 0x26, 0x01, 0x26, 0x02, 0x26, 0x03,
		0xAD, 0x17, 0x40, 0x4A, 0x26, 0x04, 0x26, 0x05, 0x26, 0x06,
		0xCA, 0xD0, 0xE9,
		0xA5, 0x01, 0x45, 0x04, 0x18, 0x65, 0x07, 0x65, 0x08, 0x85, 0x07,
		0xA6, 0x00, 0x9D, 0x00, 0x02, 0x8D, 0x00, 0x60,
		0x68, 0xAA, 0x68, 0x40
	$prg = 16
	[Array]::Copy($reset, 0, $rom, $prg + 0x4000, $reset.Length)          # $C000
	[Array]::Copy($nmi, 0, $rom, $prg + 0x4020, $nmi.Length)              # $C020
	$rom[$prg + 0x7FFA] = 0x20; $rom[$prg + 0x7FFB] = 0xC0                 # NMI   $C020
	$rom[$prg + 0x7FFC] = 0x00; $rom[$prg + 0x7FFD] = 0xC0                 # RESET $C000
	$rom[$prg + 0x7FFE] = 0x5E; $rom[$prg + 0x7FFF] = 0xC0                 # IRQ   $C05E (RTI)
	$rom[$prg + 0x100] = $tag
	return ,$rom
}

# Scratch folder with the executable, its DLLs and a ROM folder.
function New-KailleraTestDir([string]$exe, [string]$dir) {
	if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
	$null = New-Item -ItemType Directory -Path $dir, (Join-Path $dir 'roms\sub'), (Join-Path $dir 'movies'), (Join-Path $dir 'sav')
	Get-ChildItem (Split-Path $exe) -File | Where-Object { $_.Extension -in '.exe', '.dll' } | Copy-Item -Destination $dir
	return (Join-Path $dir (Split-Path $exe -Leaf))
}

function Start-Fceuxk([string]$exe, [string]$rom, [string]$dir) {
	$p = Start-Process -FilePath $exe -ArgumentList "`"$rom`"" -WorkingDirectory $dir -PassThru
	$end = [DateTime]::Now.AddSeconds(20)
	while ($p.MainWindowHandle -eq [IntPtr]::Zero -and [DateTime]::Now -lt $end) { Start-Sleep -Milliseconds 200; $p.Refresh() }
	return $p
}

function Wait-File([string]$path, [string]$pattern, [int]$seconds) {
	$end = [DateTime]::Now.AddSeconds($seconds)
	do {
		if ((Test-Path $path) -and ((Get-Content -Raw $path) -match $pattern)) { return $true }
		Start-Sleep -Milliseconds 250
	} while ([DateTime]::Now -lt $end)
	return $false
}
