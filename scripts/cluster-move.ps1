# Moves a node into another node's cluster over the network, so that the cluster's settings and
# show win (the joining node takes them; its own are replaced). For a node that can't be added from
# the page's Nodes list (on another access point's channel). Asks for the admin password; never
# prints keys or passwords.
#
#   .\scripts\cluster-move.ps1 check 10.10.0.164 10.10.0.208   both nodes' cluster state (no password)
#   .\scripts\cluster-move.ps1 leave 10.10.0.164 10.10.0.208   the member leaves its cluster (keeps its lights)
#   .\scripts\cluster-move.ps1 join  10.10.0.164 10.10.0.208   the member joins the first node's cluster
#
# Order when the member holds older settings with a newer version number: leave, update both to
# 0.36.0 or later, then join. (A member that joins takes the cluster's version; one still in the
# cluster when the two first hear each other may hand out its own as the newest.)
param(
  [Parameter(Mandatory = $true, Position = 0)][ValidateSet('check', 'leave', 'join', 'bump')][string]$Step,
  [Parameter(Mandatory = $true, Position = 1)][string]$Leader,
  [Parameter(Mandatory = $true, Position = 2)][string]$Member,
  # The leader's cluster priority after the join (lower leads; the member keeps 100)
  [int]$LeaderPriority = 50
)
$ErrorActionPreference = 'Stop'

function Show-Node([string]$ip) {
  try {
    $s = Invoke-RestMethod "http://$ip/api/status" -TimeoutSec 8
  } catch {
    Write-Host "$ip`: no answer"
    return
  }
  $c = $s.cluster
  if (-not $c) {
    Write-Host ("{0} {1} ({2}): not in a cluster, {3} lights" -f $ip, $s.name, $s.firmware, @($s.lights).Count)
    return
  }
  $names = (@($c.members) | ForEach-Object { $_.name }) -join ', '
  if (-not $names) { $names = 'none' }
  Write-Host ("{0} {1} ({2}): cluster {3}, {4}, members: {5}, version {6}, net in/out {7}/{8}, Wi-Fi channel {9}, {10} lights" -f `
      $ip, $s.name, $s.firmware, $c.name, $c.role, $names, $c.version, $c.netIn, $c.netOut, $c.wifiChannel, @($s.lights).Count)
}

function Get-Auth([string]$who) {
  $secure = Read-Host "Admin password ($who)" -AsSecureString
  $plain = [System.Net.NetworkCredential]::new('', $secure).Password
  return 'Basic ' + [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes("admin:$plain"))
}

function Send-Post([string]$url, $auth, [string]$body) {
  return Invoke-RestMethod $url -Method Post -Headers @{ Authorization = $auth } -ContentType 'application/json' -Body $body -TimeoutSec 15
}

switch ($Step) {
  'check' {
    Show-Node $Leader
    Show-Node $Member
  }
  'bump' {
    # The leader publishes its settings and show again as a new version of its own, which it then
    # sends: a version made on a member that no longer holds it is sent by nobody (0.36.0). Changes
    # the group-send kind (unused while group send is off) and puts it back.
    $auth = Get-Auth $Leader
    $kind = (Invoke-RestMethod "http://$Leader/api/config" -Headers @{ Authorization = $auth } -TimeoutSec 8).bulbGroupKind
    Send-Post "http://$Leader/api/config" $auth (@{ bulbGroupKind = (($kind + 1) % 16) } | ConvertTo-Json -Compress) | Out-Null
    Start-Sleep -Seconds 4
    Send-Post "http://$Leader/api/config" $auth (@{ bulbGroupKind = $kind } | ConvertTo-Json -Compress) | Out-Null
    Write-Host "$Leader published its settings and show again. Waiting for the member to take them..."
    Start-Sleep -Seconds 20
    Show-Node $Leader
    Show-Node $Member
  }
  'leave' {
    $auth = Get-Auth $Member
    Send-Post "http://$Member/api/cluster/leave" $auth '{}' | Out-Null
    Write-Host "$Member left its cluster (it keeps its lights and show)."
    Show-Node $Member
  }
  'join' {
    $auth = Get-Auth 'both nodes'
    $inv = Invoke-RestMethod "http://$Leader/api/cluster/invite" -Headers @{ Authorization = $auth } -TimeoutSec 8
    $body = @{ name = $inv.name; key = $inv.key; channel = $inv.channel } | ConvertTo-Json -Compress
    $inv = $null
    # Each node sends to the other's address directly too (a network that blocks broadcasts
    # between access points), and the leader leads
    Send-Post "http://$Leader/api/config" $auth (@{ clusterPriority = $LeaderPriority; clusterPeers = $Member } | ConvertTo-Json -Compress) | Out-Null
    Write-Host "$Leader`: cluster priority $LeaderPriority (it leads), sends to $Member directly too."
    $mauth = $auth
    try {
      Send-Post "http://$Member/api/config" $mauth (@{ clusterPeers = $Leader } | ConvertTo-Json -Compress) | Out-Null
    } catch {
      if ($_.Exception.Response -and [int]$_.Exception.Response.StatusCode -in 401, 403) {
        $mauth = Get-Auth $Member
        Send-Post "http://$Member/api/config" $mauth (@{ clusterPeers = $Leader } | ConvertTo-Json -Compress) | Out-Null
      } else { throw }
    }
    Write-Host "$Member`: sends to $Leader directly too."
    Send-Post "http://$Member/api/cluster/join" $mauth $body | Out-Null
    $body = $null
    Write-Host "$Member joined. It takes the cluster's settings and show within a few seconds."
    Start-Sleep -Seconds 15
    Show-Node $Leader
    Show-Node $Member
  }
}
