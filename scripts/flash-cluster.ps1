# Updates every node of an AetherNode cluster over the network, members first and the leader last.
#
#   .\scripts\flash-cluster.ps1 10.0.0.21 10.0.0.22 10.0.0.23
#   .\scripts\flash-cluster.ps1 -Nodes 10.0.0.21,10.0.0.22 -Bin .\aethernode-0.20.0-esp32dev-ota.bin -Want "0.20.0 InDev"
#
# It asks for the admin password once (typed here, never stored or shown). For each node it uploads
# the image, waits until the node reports the new version with its trial over, then waits two
# minutes before the next, so the cluster settles and only one node is away at a time. It stops at
# the first node that doesn't take the image or doesn't come back: the rest are left untouched.
#
# Every node named gets the same image, so name nodes of one board type only. Without -Bin it
# uses the esp32dev image PlatformIO built in this checkout, and without -Want the version in
# version.h. Needs curl.exe (part of Windows 10 and later).
param(
  [Parameter(Mandatory = $true, Position = 0, ValueFromRemainingArguments = $true)]
  [string[]]$Nodes,
  [string]$Bin = (Join-Path $PSScriptRoot "..\firmware\.pio\build\esp32dev\firmware.bin"),
  [string]$Want = "",
  # After the first node is on the new version, prove that version still takes a firmware upload
  # (a 64-byte file that can't be firmware: the node must reach its update code and say why not).
  # If it won't, stop there: the other nodes stay on a version that can be updated.
  [switch]$ProveUploads,
  # Seconds to wait between nodes
  [int]$Settle = 110
)
$ErrorActionPreference = "Stop"
$Nodes = @($Nodes | ForEach-Object { $_ -split "," } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if (-not (Test-Path $Bin)) { Write-Host "No image at $Bin"; exit 1 }
if (-not $Want) {
  $header = Join-Path $PSScriptRoot "..\firmware\lib\aether_core\src\aether\version.h"
  if (-not (Test-Path $header)) { Write-Host "Say which version the nodes should report: -Want ""0.20.0 InDev"""; exit 1 }
  $text = Get-Content $header -Raw
  $version = [regex]::Match($text, '#define AETHER_FW_VERSION "([^"]+)"').Groups[1].Value
  $stage = [regex]::Match($text, '#define AETHER_FW_STAGE "([^"]*)"').Groups[1].Value
  $Want = ("$version $stage").Trim()
}
Write-Host "Image: $Bin"
Write-Host "Each node should then report: $Want"

# Who each node is, and who leads right now (the leader goes last)
$list = @()
foreach ($ip in $Nodes) {
  $n = @{ ip = $ip; name = $ip; role = "?" }
  try {
    $s = Invoke-RestMethod "http://$ip/api/status" -TimeoutSec 6
    $n.name = $s.name
    if ($s.cluster) { $n.role = $s.cluster.role } else { $n.role = "standalone" }
  } catch {
    Write-Host "No answer from $ip. Nothing was sent."
    exit 1
  }
  $list += $n
}
$order = @($list | Where-Object { $_.role -ne "leader" }) + @($list | Where-Object { $_.role -eq "leader" })
Write-Host ("Order: " + (($order | ForEach-Object { "$($_.name) ($($_.role))" }) -join ", "))

$secure = Read-Host "Admin password" -AsSecureString
$password = [System.Net.NetworkCredential]::new("", $secure).Password

for ($k = 0; $k -lt $order.Count; $k++) {
  $n = $order[$k]
  Write-Host "== $($n.name): uploading (up to a minute)"
  $answer = & curl.exe -s -m 150 -u "admin:$password" -F "firmware=@$Bin" "http://$($n.ip)/api/update"
  if ($answer -notmatch '"ok":true') {
    Write-Host "   STOPPED: $($n.name) did not take it (answer: '$answer'). Wrong password, or the node refused. Nothing further was sent."
    exit 1
  }
  Write-Host "   accepted, restarting"
  $healthy = $false
  for ($i = 0; $i -lt 40; $i++) {
    Start-Sleep -Seconds 5
    try {
      $s = Invoke-RestMethod "http://$($n.ip)/api/status" -TimeoutSec 4
      if ($s.firmware -eq $Want -and -not $s.updateTrial) { $healthy = $true; break }
    } catch { }
  }
  if (-not $healthy) {
    Write-Host "   STOPPED: $($n.name) hasn't come back on $Want with its trial over after 200 s. Nothing further was sent."
    exit 1
  }
  Write-Host "   on $Want, trial passed"
  if ($ProveUploads -and $k -eq 0) {
    $probe = Join-Path $env:TEMP "aethernode-not-firmware.bin"
    [System.IO.File]::WriteAllBytes($probe, (New-Object byte[] 64))
    $code = & curl.exe -s -m 30 -o NUL -w "%{http_code}" -u "admin:$password" -F "firmware=@$probe" "http://$($n.ip)/api/update"
    Remove-Item $probe -ErrorAction SilentlyContinue
    if ($code -in @("000", "401", "403", "413", "415", "423", "431")) {
      Write-Host "   STOPPED: $($n.name) on $Want refused a firmware upload from a logged-in admin (HTTP $code)."
      Write-Host "   The other nodes were not touched and can still be updated. $($n.name) needs a pull update (Setup > System > Updates) or USB."
      exit 1
    }
    Write-Host "   upload check: the new version still takes a firmware upload (it turned down the test file with HTTP $code, as it should)"
    Start-Sleep -Seconds 5
  }
  if ($k -lt $order.Count - 1) {
    Write-Host "   waiting before the next node"
    Start-Sleep -Seconds $Settle
  }
}
Write-Host "All $($order.Count) are on $Want."
