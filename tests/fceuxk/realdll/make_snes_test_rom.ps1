<#
.SYNOPSIS
Writes a minimal SNES LoROM test image with battery SRAM, and a matching .srm, for the Snes9x++
Kaillera speed test (run_snes9xpp_speed.ps1). Tests only; the image is generated, not copied.

.DESCRIPTION
The 64 KB LoROM image declares ROM+RAM+battery with -SramKB KB of SRAM (header at $7FC0,
valid checksum). Its code enters native mode, fills -WramFill bytes of WRAM from $7E:2000 with a
16-bit LCG (so savestates hold varied data) and then loops, incrementing a WRAM counter. The .srm
is -SramKB KB: the first -SramRandom bytes are pseudo-random (seeded by -Seed), the rest zero,
like the 32 KB battery (24 KB random) of the FCEUXK Kaillera tests.

.EXAMPLE
.\make_snes_test_rom.ps1 -Rom 'C:\tmp\Roms\Kaillera Speed.sfc' -Srm 'C:\tmp\Saves\Kaillera Speed.srm'
#>
param(
	[Parameter(Mandatory = $true)][string]$Rom,
	[string]$Srm = '',
	[int]$SramKB = 32,
	[int]$SramRandom = 24576,
	[int]$WramFill = 2048,
	[int]$Seed = 1,
	[string]$Title = 'FCEUXK KSPEED TEST'
)
$ErrorActionPreference = 'Stop'
if ($SramKB -notin 2, 4, 8, 16, 32, 64, 128) { throw '-SramKB must be a power of two, 2-128' }
if ($WramFill -lt 2 -or $WramFill -gt 0xC000 -or ($WramFill % 2)) { throw '-WramFill must be even, 2-49152' }

$img = New-Object byte[] 65536   # Snes9x++ lists ROMs of 64 KB and more
$code = New-Object System.Collections.Generic.List[byte]
function Emit([int[]]$b) { foreach ($x in $b) { $code.Add([byte]$x) } }
Emit 0x78                    # sei
Emit 0x18, 0xFB              # clc; xce (native mode)
Emit 0xC2, 0x30              # rep #$30 (16-bit A, X, Y)
Emit 0xA2, 0xFF, 0x1F        # ldx #$1FFF
Emit 0x9A                    # txs
Emit 0xA9, 0xE1, 0xAC        # lda #$ACE1
Emit 0xA2, 0x00, 0x00        # ldx #0
$loop = $code.Count
Emit 0x85, 0x00              # sta $00
Emit 0x0A, 0x0A              # asl; asl
Emit 0x18, 0x65, 0x00        # clc; adc $00      (a * 5)
Emit 0x18, 0x69, 0x19, 0x36  # clc; adc #$3619
Emit 0x9F, 0x00, 0x20, 0x7E  # sta $7E2000,x
Emit 0xE8, 0xE8              # inx; inx
Emit 0xE0, ($WramFill -band 0xFF), ($WramFill -shr 8)   # cpx #fill
Emit 0xD0, ((($loop - ($code.Count + 2)) + 256) % 256)  # bne loop
$forever = $code.Count
Emit 0xE6, 0x02              # inc $02
Emit 0x80, ((($forever - ($code.Count + 2)) + 256) % 256)  # bra forever
$rti = $code.Count
Emit 0x40                    # rti (NMI/IRQ/BRK, never enabled)
for ($i = 0; $i -lt $code.Count; $i++) { $img[$i] = $code[$i] }

$t = [Text.Encoding]::ASCII.GetBytes($Title.PadRight(21).Substring(0, 21))
[Array]::Copy($t, 0, $img, 0x7FC0, 21)
$img[0x7FD5] = 0x20          # LoROM, SlowROM
$img[0x7FD6] = 0x02          # ROM + RAM + battery
$img[0x7FD7] = 0x06          # 64 KB ROM
$img[0x7FD8] = [byte][Math]::Log($SramKB, 2)   # SRAM: 1 KB << n
$img[0x7FD9] = 0x01          # North America
$img[0x7FDA] = 0x00
$img[0x7FDB] = 0x00          # version 1.0
$rtiAddr = 0x8000 + $rti
foreach ($v in 0x7FE4, 0x7FE6, 0x7FE8, 0x7FEA, 0x7FEE, 0x7FF4, 0x7FF8, 0x7FFA, 0x7FFE) { $img[$v] = $rtiAddr -band 0xFF; $img[$v + 1] = $rtiAddr -shr 8 }
$img[0x7FFC] = 0x00; $img[0x7FFD] = 0x80   # reset -> $8000
$img[0x7FDC] = 0xFF; $img[0x7FDD] = 0xFF; $img[0x7FDE] = 0; $img[0x7FDF] = 0
$sum = 0
foreach ($b in $img) { $sum = ($sum + $b) -band 0xFFFF }
$img[0x7FDE] = $sum -band 0xFF; $img[0x7FDF] = $sum -shr 8
$c = $sum -bxor 0xFFFF
$img[0x7FDC] = $c -band 0xFF; $img[0x7FDD] = $c -shr 8
$null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent ([IO.Path]::GetFullPath($Rom)))
[IO.File]::WriteAllBytes([IO.Path]::GetFullPath($Rom), $img)

if ($Srm) {
	$sram = New-Object byte[] ($SramKB * 1024)
	$x = [uint64](($Seed * [uint64]2654435761 + 12345) % 4294967296)
	for ($k = 0; $k -lt [Math]::Min($SramRandom, $sram.Length); $k++) { $x = ($x * 1664525 + 1013904223) % 4294967296; $sram[$k] = [byte]($x -shr 24) }
	$null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent ([IO.Path]::GetFullPath($Srm)))
	[IO.File]::WriteAllBytes([IO.Path]::GetFullPath($Srm), $sram)
}
"rom $Rom checksum 0x$('{0:X4}' -f $sum)$(if ($Srm) { ", srm $Srm" })"
