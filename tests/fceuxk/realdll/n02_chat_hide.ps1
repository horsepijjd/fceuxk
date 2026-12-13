<#
.SYNOPSIS
Which game-chat lines does the real n02 v0.18 kailleraclient.dll hide in its room window?

.DESCRIPTION
Two kdllbench processes (build_tools.ps1) join one game on a Kaillera server; player 1 sends the
chat lines of kdllbench.cpp's chatTests (candidate hidden prefixes such as "\r\nDA", "\r\nFKN"),
then both keep playing at 60 calls/s. The script captures both n02 windows while the game runs
(PNG files in -OutDir) and prints what each chatReceivedCallback got. Compare the visible lines
in the PNGs with the list: a line missing from the window is hidden by n02.

.EXAMPLE
.\n02_chat_hide.ps1 -Server 172.30.52.147:27889 -Archs x64,x86
#>
param(
	[string]$Server = '127.0.0.1:27888',
	[string[]]$Archs = @('x64', 'x86'),
	[int]$Seconds = 14,
	# kdllbench chatTests to send (1-based, in this order); default all
	[string]$Lines = '',
	[string]$OutDir = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll\chathide'),
	[string]$Tools = (Join-Path ([IO.Path]::GetTempPath()) 'fceuxk-realdll-tools')
)
$ErrorActionPreference = 'Stop'
$Archs = @($Archs | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$ui = Join-Path $PSScriptRoot 'n02_ui.ps1'
$shot = Join-Path $PSScriptRoot 'window_shot.ps1'
if (Test-Path $OutDir) { Remove-Item -Recurse -Force $OutDir }
$procs = @()
$i = 0
$suffix = Get-Random -Maximum 9999
foreach ($a in $Archs) {
	$i++
	$d = Join-Path $OutDir "c$i-$a"
	$null = New-Item -ItemType Directory -Force $d
	$bits = if ($a -eq 'x64') { '64' } else { '32' }
	Copy-Item (Join-Path $repo "kaillera\$a\kailleraclient.dll") $d -Force
	Copy-Item (Join-Path $Tools "kdllbench$bits.exe"), (Join-Path $Tools "kvirt$bits.dll") $d -Force
	Set-Content -Encoding ASCII -Path (Join-Path $d 'n02.ini') -Value @('[license]', 'accepted=1', '[kaillera]', "ip=$Server", 'connection=1',
		'servers_ip_count=0', 'servers_name_count=0', "nick=C$i$a-$suffix", '[transport]', 'active=n02.kaillera')
	$env:KDLLBENCH_CHATTEST = "$Seconds"; $env:KDLLBENCH_CHATLINES = $Lines
	try {
		$p = Start-Process -PassThru -WorkingDirectory $d (Join-Path $d "kdllbench$bits.exe") -ArgumentList (Join-Path $d 'kailleraclient.dll'), (Join-Path $d 'chat.log'), '1', 'chathide'
	} finally { Remove-Item Env:KDLLBENCH_CHATTEST, Env:KDLLBENCH_CHATLINES -ErrorAction SilentlyContinue }
	$procs += @{ P = $p; D = $d }
}
function Wait-Win($p, [string]$re, [int]$sec = 30) {
	$end = (Get-Date).AddSeconds($sec)
	while ((Get-Date) -lt $end) { if (& $ui list $p.Id 2>$null | Where-Object { $_ -match "'$re" }) { return $true }; Start-Sleep -Milliseconds 300 }
	return $false
}
foreach ($x in $procs) {
	if (Wait-Win $x.P 'License' 20) { Start-Sleep -Milliseconds 500; & $ui click $x.P.Id 'License' 422 326 | Out-Null }
	if (-not (Wait-Win $x.P 'n02')) { throw 'no n02 window' }
	Start-Sleep -Milliseconds 500
	& $ui click $x.P.Id 'n02' 364 118 | Out-Null
	if (-not (Wait-Win $x.P 'Connected')) { throw "not connected to $Server" }
}
Start-Sleep 1
& $ui click $procs[0].P.Id 'Connected' 501 385 | Out-Null   # new game (the only one in the list)
Start-Sleep 2
for ($k = 1; $k -lt $procs.Count; $k++) { & $ui click $procs[$k].P.Id 'Connected' 100 437 double | Out-Null; Start-Sleep 2 }
& $ui click $procs[0].P.Id 'Connected' 449 380 | Out-Null   # start
Start-Sleep ([Math]::Max(8, $Seconds - 4))
foreach ($x in $procs) {
	& $ui list $x.P.Id
	$n = 0
	foreach ($l in (& $ui list $x.P.Id)) {
		if ($l -match "^\d+ '([^']*)' JUCE") { $n++; & $shot $x.P.Id ([regex]::Escape($Matches[1])) (Join-Path $x.D "window$n.png") }
	}
}
Start-Sleep 6
foreach ($x in $procs) {
	"==== $($x.D)"
	if (Test-Path (Join-Path $x.D 'chat.log')) { Get-Content (Join-Path $x.D 'chat.log') }
	# leave the room, then close the client
	& $ui click $x.P.Id 'Connected' 707 171 | Out-Null
}
Start-Sleep 2
foreach ($x in $procs) { if (-not $x.P.HasExited) { Stop-Process -Id $x.P.Id -ErrorAction SilentlyContinue } }
"screenshots in $OutDir"
