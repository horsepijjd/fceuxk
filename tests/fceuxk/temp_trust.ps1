<#
.SYNOPSIS
Trusts a test root certificate for the current user only while a test runs (dot-source this
file): Add-FkTempRoot adds it to Cert:\CurrentUser\Root and answers the Windows "Security
Warning" confirmation itself; Remove-FkTempRoot deletes it again (Windows asks in a "Root Certificate Store" dialog, answered
the same way). No administrator rights and no machine-wide change.
Runs in Windows PowerShell 5.1 and PowerShell 7.
#>

if (-not ('FkTrustUi' -as [type])) {
	Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class FkTrustUi {
	public delegate bool EnumProc(IntPtr h, IntPtr l);
	[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc fn, IntPtr l);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
	[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
	[DllImport("user32.dll")] public static extern IntPtr PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
	[DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
	[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
	// The certificate store's confirmations: "Security Warning" (add) and "Root Certificate Store"
	// (delete), dialogs with a Yes button.
	public static IntPtr FindWarning() {
		IntPtr found = IntPtr.Zero;
		EnumWindows(delegate(IntPtr h, IntPtr l) {
			if (!IsWindowVisible(h)) return true;
			StringBuilder t = new StringBuilder(256); GetWindowText(h, t, 256);
			StringBuilder c = new StringBuilder(256); GetClassName(h, c, 256);
			string title = t.ToString();
			if (c.ToString() == "#32770" && (title == "Security Warning" || title == "Root Certificate Store") && GetDlgItem(h, 6) != IntPtr.Zero) { found = h; return false; }
			return true;
		}, IntPtr.Zero);
		return found;
	}
	public static string[] Dialogs() {
		System.Collections.Generic.List<string> list = new System.Collections.Generic.List<string>();
		EnumWindows(delegate(IntPtr h, IntPtr l) {
			StringBuilder t = new StringBuilder(256); GetWindowText(h, t, 256);
			StringBuilder c = new StringBuilder(256); GetClassName(h, c, 256);
			uint p; GetWindowThreadProcessId(h, out p);
			if (IsWindowVisible(h) && c.ToString() == "#32770") list.Add(p + ": " + t);
			return true;
		}, IntPtr.Zero);
		return list.ToArray();
	}
}
'@
}

# Runs $action (a script block taking $arg) in a separate process and presses Yes on the
# certificate store's confirmation while it runs. Returns the number of confirmations answered.
function Invoke-FkStoreChange([scriptblock]$action, $arg, [int]$seconds = 30) {
	$job = Start-Job -ScriptBlock $action -ArgumentList $arg
	$answered = 0
	$end = [DateTime]::Now.AddSeconds($seconds)
	while ($job.State -eq 'Running' -and [DateTime]::Now -lt $end) {
		$w = [FkTrustUi]::FindWarning()
		if ($w -ne [IntPtr]::Zero) {
			[void][FkTrustUi]::PostMessage($w, 0x111, [IntPtr]6, [IntPtr]::Zero)   # WM_COMMAND IDYES
			$answered++
			Start-Sleep -Milliseconds 500
		}
		Start-Sleep -Milliseconds 100
	}
	$out = Receive-Job $job -ErrorAction SilentlyContinue
	if ($job.State -eq 'Running') {
		Write-Host '  (the certificate store change did not finish; visible dialogs:)'
		[FkTrustUi]::Dialogs() | ForEach-Object { Write-Host "    $_" }
		Stop-Job $job
	}
	Remove-Job $job -Force
	return @{ Answered = $answered; Output = $out }
}

function Test-FkTempRoot([string]$thumbprint) {
	return [bool](Get-ChildItem Cert:\CurrentUser\Root | Where-Object { $_.Thumbprint -eq $thumbprint })
}

# Adds the PEM or DER root certificate to the current user's trusted roots. True when present.
function Add-FkTempRoot([string]$path, [string]$thumbprint) {
	$r = Invoke-FkStoreChange {
		param($p)
		$c = New-Object Security.Cryptography.X509Certificates.X509Certificate2 -ArgumentList $p
		$s = New-Object Security.Cryptography.X509Certificates.X509Store -ArgumentList 'Root', 'CurrentUser'
		$s.Open('ReadWrite'); $s.Add($c); $s.Close()
		'added'
	} $path
	Write-Host "  (temporary root: $($r.Answered) confirmation(s) answered, $($r.Output))"
	return (Test-FkTempRoot $thumbprint)
}

# Removes it again. True when it is gone.
function Remove-FkTempRoot([string]$thumbprint) {
	if (-not (Test-FkTempRoot $thumbprint)) { return $true }
	$r = Invoke-FkStoreChange {
		param($t)
		$s = New-Object Security.Cryptography.X509Certificates.X509Store -ArgumentList 'Root', 'CurrentUser'
		$s.Open('ReadWrite')
		foreach ($c in @($s.Certificates | Where-Object { $_.Thumbprint -eq $t })) { $s.Remove($c) }
		$s.Close()
		'removed'
	} $thumbprint
	Write-Host "  (temporary root removed: $($r.Answered) confirmation(s) answered, $($r.Output))"
	return -not (Test-FkTempRoot $thumbprint)
}
