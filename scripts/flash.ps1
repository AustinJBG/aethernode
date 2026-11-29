<#
.SYNOPSIS
Flashes an AetherNode full image (aethernode-<version>-<board>.bin) to a board over USB.

.DESCRIPTION
For when the web installer can't be used. Writes the image at 0x0 with esptool, which wipes the
node's settings (Wi-Fi, passwords, lights, mesh key). For a node already on the network, update
over Wi-Fi instead: it keeps everything.

Needs Python 3 and esptool:  py -m pip install "esptool>=4.7,<5"
Nothing here needs admin. Find the port in Device Manager > Ports (COM & LPT).

.EXAMPLE
.\flash.ps1 -Image .\aethernode-0.14.0-esp32dev.bin -Port COM5

.EXAMPLE
.\flash.ps1 .\aethernode-0.14.0-wt32-eth01.bin COM7 -Erase
#>
param(
    [Parameter(Mandatory = $true, Position = 0)][string]$Image,
    [Parameter(Mandatory = $true, Position = 1)][string]$Port,
    [int]$Baud = 460800,
    # Erase the whole flash first (also clears the stored looks and cues)
    [switch]$Erase
)
$ErrorActionPreference = 'Stop'

if (-not (Test-Path -LiteralPath $Image -PathType Leaf)) { throw "No such file: $Image" }
$bytes = [System.IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Image))
if ($bytes.Length -gt 0 -and $bytes[0] -eq 0xE9) {
    throw "$Image is the Wi-Fi update file (the app alone). Over USB, flash the full image (aethernode-<version>-<board>.bin, without -ota)."
}
if ($bytes.Length -le 0x1000 -or $bytes[0x1000] -ne 0xE9) {
    throw "$Image doesn't look like an AetherNode full image (no bootloader at 0x1000)."
}

# Windows PowerShell 5.1 too, so no ?? here
$py = Get-Command py -ErrorAction SilentlyContinue
if (-not $py) { $py = Get-Command python -ErrorAction SilentlyContinue }
if (-not $py) { throw 'Python 3 is needed: install it from python.org, then: py -m pip install "esptool>=4.7,<5"' }
# No 2>$null: Windows PowerShell 5.1 turns redirected stderr into an error under 'Stop'
& $py.Source -c "import importlib.util, sys; sys.exit(0 if importlib.util.find_spec('esptool') else 1)"
if ($LASTEXITCODE) { throw "esptool isn't installed. Run: $($py.Name) -m pip install `"esptool>=4.7,<5`"" }

$base = @('-m', 'esptool', '--chip', 'esp32', '--port', $Port, '--baud', "$Baud")
if ($Erase) {
    & $py.Source @base erase_flash
    if ($LASTEXITCODE) { throw 'Erasing failed: see the message above.' }
}
& $py.Source @base write_flash 0x0 $Image
if ($LASTEXITCODE) {
    throw 'Flashing failed. Check the port, hold BOOT while it connects, or try -Baud 115200. A WT32-ETH01 needs IO0 to GND at power-up.'
}
Write-Host ''
Write-Host 'Done. Power the board up again (WT32-ETH01: IO0 off GND first), join its Wi-Fi network aethernode-xxxx (password aethernode) and browse to http://192.168.4.1 to set it up.'
