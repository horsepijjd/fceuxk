<#
.SYNOPSIS
Creates throwaway certificates for the netplay certificate and TLS directory tests with OpenSSL
(Git for Windows ships one): a root CA, an intermediate CA, a server certificate for 127.0.0.1
and localhost signed by the intermediate, its full chain, a self-signed server certificate, and
an unusable "certificate". Every key is new and the root's name carries a random tag. The
certificates are valid for three days.

.OUTPUTS
A hashtable with the file paths and fingerprints: Root, Leaf, LeafKey, Chain (leaf +
intermediate), Combined (chain + key in one file), SelfSigned, SelfSignedKey, Broken,
LeafFingerprint and SelfSignedFingerprint (SHA-256 of the DER, lower-case hex, as FCEUXK shows
them), RootThumbprint (SHA-1, as the Windows certificate store shows it), RootName.
#>
param(
	[Parameter(Mandatory = $true)][string]$Dir,
	[string]$OpenSsl = ''
)
$ErrorActionPreference = 'Stop'
if (-not $OpenSsl) {
	foreach ($c in @('C:\Program Files\Git\mingw64\bin\openssl.exe', 'C:\Program Files\Git\usr\bin\openssl.exe')) { if (Test-Path $c) { $OpenSsl = $c; break } }
	if (-not $OpenSsl) { $cmd = Get-Command openssl -ErrorAction SilentlyContinue; if ($cmd) { $OpenSsl = $cmd.Source } }
}
if (-not $OpenSsl) { throw 'OpenSSL not found (install Git for Windows or pass -OpenSsl).' }
$null = New-Item -ItemType Directory -Force -Path $Dir
$tag = [Guid]::NewGuid().ToString('N').Substring(0, 8)
# OpenSSL runs in an ASCII scratch folder; the results are copied to $Dir (which may be non-ASCII).
$work = Join-Path ([IO.Path]::GetTempPath()) "fk-certs-$tag"
$null = New-Item -ItemType Directory -Force -Path $work

function Ssl([string[]]$a) {
	# OpenSSL reports progress on stderr; Windows PowerShell would turn that into an error.
	$ErrorActionPreference = 'Continue'
	$out = & $OpenSsl @a 2>&1
	if ($LASTEXITCODE -ne 0) { throw "openssl $($a -join ' ') failed: $out" }
}
function W([string]$name) { Join-Path $work $name }
function Write-Ascii([string]$path, [string]$text) { [IO.File]::WriteAllText($path, $text, (New-Object Text.ASCIIEncoding)) }

Write-Ascii (W 'ca.ext') "basicConstraints=critical,CA:TRUE`nkeyUsage=critical,keyCertSign,cRLSign`nsubjectKeyIdentifier=hash`n"
Write-Ascii (W 'inter.ext') "basicConstraints=critical,CA:TRUE,pathlen:0`nkeyUsage=critical,keyCertSign,cRLSign`nsubjectKeyIdentifier=hash`nauthorityKeyIdentifier=keyid`n"
Write-Ascii (W 'leaf.ext') "basicConstraints=critical,CA:FALSE`nkeyUsage=critical,digitalSignature`nextendedKeyUsage=serverAuth`nsubjectAltName=IP:127.0.0.1,DNS:localhost`nsubjectKeyIdentifier=hash`nauthorityKeyIdentifier=keyid`n"
Write-Ascii (W 'self.ext') "basicConstraints=critical,CA:FALSE`nkeyUsage=critical,digitalSignature`nextendedKeyUsage=serverAuth`nsubjectAltName=IP:127.0.0.1,DNS:localhost`n"

foreach ($k in 'ca', 'inter', 'leaf', 'self') {
	Ssl @('genpkey', '-algorithm', 'EC', '-pkeyopt', 'ec_paramgen_curve:P-256', '-out', (W "$k.key"))
}
$subjects = @{ ca = "/CN=FCEUXK Test Root $tag/O=FCEUXK tests"; inter = "/CN=FCEUXK Test Intermediate $tag/O=FCEUXK tests"
               leaf = '/CN=127.0.0.1/O=FCEUXK tests'; self = '/CN=FCEUXK custom test host/O=FCEUXK tests' }
foreach ($k in $subjects.Keys) { Ssl @('req', '-new', '-key', (W "$k.key"), '-subj', $subjects[$k], '-out', (W "$k.csr")) }
Ssl @('x509', '-req', '-in', (W 'ca.csr'), '-signkey', (W 'ca.key'), '-days', '3', '-sha256', '-extfile', (W 'ca.ext'), '-set_serial', '1', '-out', (W 'ca.pem'))
Ssl @('x509', '-req', '-in', (W 'inter.csr'), '-CA', (W 'ca.pem'), '-CAkey', (W 'ca.key'), '-days', '3', '-sha256', '-extfile', (W 'inter.ext'), '-set_serial', '2', '-out', (W 'inter.pem'))
Ssl @('x509', '-req', '-in', (W 'leaf.csr'), '-CA', (W 'inter.pem'), '-CAkey', (W 'inter.key'), '-days', '3', '-sha256', '-extfile', (W 'leaf.ext'), '-set_serial', '3', '-out', (W 'leaf.pem'))
Ssl @('x509', '-req', '-in', (W 'self.csr'), '-signkey', (W 'self.key'), '-days', '3', '-sha256', '-extfile', (W 'self.ext'), '-set_serial', '4', '-out', (W 'self.pem'))

function Fingerprint([string]$pem, [string]$algorithm) {
	$der = W 'fp.der'
	Ssl @('x509', '-in', $pem, '-outform', 'DER', '-out', $der)
	$h = [Security.Cryptography.HashAlgorithm]::Create($algorithm).ComputeHash([IO.File]::ReadAllBytes($der))
	return (($h | ForEach-Object { $_.ToString('x2') }) -join '')
}

$read = { param($n) [IO.File]::ReadAllText((W $n)) }
$r = @{}
$files = @{
	Root = @('root-ca.pem', (& $read 'ca.pem'))
	Leaf = @('server.pem', (& $read 'leaf.pem'))
	LeafKey = @('server.key', (& $read 'leaf.key'))
	Chain = @('fullchain.pem', ((& $read 'leaf.pem') + (& $read 'inter.pem')))
	Combined = @('fullchain-and-key.pem', ((& $read 'leaf.pem') + (& $read 'inter.pem') + (& $read 'leaf.key')))
	SelfSigned = @('custom.pem', (& $read 'self.pem'))
	SelfSignedKey = @('custom.key', (& $read 'self.key'))
	Broken = @('broken.pem', "-----BEGIN CERTIFICATE-----`nnot a certificate`n-----END CERTIFICATE-----`n")
}
foreach ($k in $files.Keys) {
	$path = Join-Path $Dir $files[$k][0]
	[IO.File]::WriteAllText($path, $files[$k][1], (New-Object Text.ASCIIEncoding))
	$r[$k] = $path
}
$r.LeafFingerprint = Fingerprint (W 'leaf.pem') 'SHA256'
$r.SelfSignedFingerprint = Fingerprint (W 'self.pem') 'SHA256'
$r.RootThumbprint = (Fingerprint (W 'ca.pem') 'SHA1').ToUpperInvariant()
$r.RootName = "FCEUXK Test Root $tag"
Remove-Item -Recurse -Force $work
return $r
