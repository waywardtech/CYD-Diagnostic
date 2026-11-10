<#
.SYNOPSIS
  System Inspector host agent for Windows, with nothing to install.

.DESCRIPTION
  Speaks the same newline-delimited JSON protocol (v2) as the Python agent in
  ../inspector, using only what ships with Windows 10 and 11: Windows
  PowerShell 5.1, CIM, and .NET's SerialPort. No Python, no psutil, no
  pyserial, no administrator rights, and nothing is written to disk. Close the
  window (or press Ctrl+C) and nothing is left behind.

  It sends `hello` and a `snapshot` once a second. It does not send the device
  inventory or the diagnostic sweep; those screens on the panel stay empty
  with a prompt, exactly as for a v1 agent. Use the Python agent when you want
  them.

.PARAMETER Port
  COM port of the CYD, for example COM5. Detected automatically when omitted.

.PARAMETER Interval
  Seconds between snapshots (0.5 to 60). Default 1.

.PARAMETER Stdout
  Print the records instead of sending them, for checking the agent without a
  CYD attached.

.PARAMETER Count
  With -Stdout, stop after this many snapshots.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File cyd-agent.ps1

.NOTES
  If Windows shows no new COM port when the CYD is plugged in, the board's
  USB-serial chip (CH340 or CP210x) has no driver yet. Windows Update installs
  one automatically on most machines; otherwise install the vendor driver once.
#>
[CmdletBinding()]
param(
  [string]$Port = '',
  [double]$Interval = 1.0,
  [switch]$Stdout,
  [int]$Count = 0
)

$ErrorActionPreference = 'Stop'
# Missing counters or classes are normal on some machines; they become null.
$PSDefaultParameterValues['Get-CimInstance:ErrorAction'] = 'SilentlyContinue'
$AgentVersion = '0.3.0-portable'
$Baud = 115200
$MaxLine = 900

# USB-serial bridges a CYD (or any ESP32 or Arduino board) presents as.
$KnownVids = 'VID_1A86', 'VID_10C4', 'VID_0403', 'VID_303A', 'VID_2341', 'VID_239A'

function Limit([object]$Text, [int]$Length) {
  if ($null -eq $Text) { return '' }
  $s = ([string]$Text).Trim()
  if ($s.Length -gt $Length) { return $s.Substring(0, $Length) }
  return $s
}

function Json($Record) { return (ConvertTo-Json -InputObject $Record -Compress -Depth 6) }

# --------------------------------------------------------------------- hello

function Get-HelloRecord {
  $os = Get-CimInstance Win32_OperatingSystem
  $cs = Get-CimInstance Win32_ComputerSystem
  $cpu = @(Get-CimInstance Win32_Processor)
  $bios = Get-CimInstance Win32_BIOS
  $nic = Get-CimInstance Win32_NetworkAdapterConfiguration | Where-Object { $_.IPEnabled -and $_.MACAddress } | Select-Object -First 1
  $mac = ''
  $addresses = @()
  foreach ($n in @(Get-CimInstance Win32_NetworkAdapterConfiguration | Where-Object { $_.IPEnabled })) {
    if (-not $mac -and $n.MACAddress) { $mac = $n.MACAddress }
    foreach ($a in @($n.IPAddress)) { if ($a -match '^\d+\.\d+\.\d+\.\d+$') { $addresses += $a } }
  }

  $sha = [System.Security.Cryptography.SHA256]::Create()
  $seed = '{0}|{1}|{2}' -f $env:COMPUTERNAME, $cs.Model, $mac
  $hash = $sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($seed))
  $id = (($hash | ForEach-Object { $_.ToString('x2') }) -join '').Substring(0, 16)

  $chassis = 'desktop'
  $types = @((Get-CimInstance Win32_SystemEnclosure).ChassisTypes)
  if ($types | Where-Object { $_ -in 8, 9, 10, 14, 30, 31, 32 }) { $chassis = 'laptop' }
  elseif ($types | Where-Object { $_ -in 17, 23, 28 }) { $chassis = 'server' }
  elseif ($types | Where-Object { $_ -in 11, 12 }) { $chassis = 'tablet' }

  $virtual = ''
  if ($cs.HypervisorPresent -and $cs.Model -match 'Virtual|VMware|KVM|QEMU|Hyper-V') { $virtual = Limit $cs.Model 24 }

  $logical = 0; $physical = 0
  foreach ($c in $cpu) { $logical += [int]$c.NumberOfLogicalProcessors; $physical += [int]$c.NumberOfCores }
  $arch = switch ($env:PROCESSOR_ARCHITECTURE) { 'AMD64' { 'x86_64' } 'ARM64' { 'aarch64' } 'x86' { 'x86' } default { Limit $env:PROCESSOR_ARCHITECTURE 12 } }
  $caption = (Limit $os.Caption 60) -replace '^Microsoft\s+', ''
  $uptime = 0
  if ($os.LastBootUpTime) { $uptime = [int]((Get-Date) - $os.LastBootUpTime).TotalSeconds }

  $hostInfo = [ordered]@{
    id = $id
    name = Limit $env:COMPUTERNAME 32
    os = $caption
    os_id = 'windows'
    os_version = Limit $os.Version 24
    kernel = 'NT ' + (Limit $os.Version 16)
    platform = 'windows'
    arch = $arch
    model = Limit $cs.Model 40
    vendor = Limit $cs.Manufacturer 24
    chassis = $chassis
    firmware = Limit $bios.SMBIOSBIOSVersion 20
    cpu_model = Limit ($cpu[0].Name -replace '\s+', ' ') 40
    cpu_logical = $logical
    cpu_physical = $physical
    mem_total_b = [int64]$cs.TotalPhysicalMemory
    uptime_s = $uptime
    virtual = $virtual
    agent = $AgentVersion
    privileged = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
  }
  $record = [ordered]@{
    v = 2; type = 'hello'; host = $hostInfo
    network = [ordered]@{ addresses = @($addresses | Select-Object -First 8) }
    caps = @('snapshot', 'commands')
  }
  # The firmware's line buffer is the contract. Shed the optional text first.
  foreach ($drop in 'firmware', 'virtual', 'kernel', 'os_version', 'cpu_model') {
    if ((Json $record).Length -lt $MaxLine) { break }
    $hostInfo.Remove($drop)
  }
  return $record
}

# ------------------------------------------------------------------ snapshot

# Some CIM classes cost a second or more per query (Win32_Processor alone is
# about one), and the values they return barely move. Ask for those rarely so
# the fast ones can keep a one-second beat.
$script:Slow = @{}
function Cached([string]$Key, [double]$Seconds, [scriptblock]$Fetch) {
  $now = [DateTime]::UtcNow
  $entry = $script:Slow[$Key]
  if ($null -eq $entry -or ($now - $entry.At).TotalSeconds -ge $Seconds) {
    $entry = @{ At = $now; Value = (& $Fetch) }
    $script:Slow[$Key] = $entry
  }
  return $entry.Value
}

function Get-Snapshot {
  $m = [ordered]@{}
  $os = Get-CimInstance Win32_OperatingSystem
  $cpu = Get-CimInstance Win32_PerfFormattedData_PerfOS_Processor -Filter "Name='_Total'"
  $m.cpu_pct = if ($cpu) { [math]::Round([double]$cpu.PercentProcessorTime, 1) } else { $null }
  $m.cpu_freq_mhz = Cached 'freq' 20 {
    $p = Get-CimInstance Win32_Processor | Select-Object -First 1
    if ($p.CurrentClockSpeed) { [int]$p.CurrentClockSpeed } else { $null }
  }
  $m.load_1m = $null
  if ($os) {
    $total = [double]$os.TotalVisibleMemorySize * 1KB
    $used = $total - ([double]$os.FreePhysicalMemory * 1KB)
    $m.mem_pct = [math]::Round(100.0 * $used / $total, 1)
    $m.mem_used_b = [int64]$used
    $m.mem_total_b = [int64]$total
  }
  $m.swap_pct = Cached 'swap' 10 {
    $page = @(Get-CimInstance Win32_PageFileUsage)
    $alloc = ($page | Measure-Object -Property AllocatedBaseSize -Sum).Sum
    $cur = ($page | Measure-Object -Property CurrentUsage -Sum).Sum
    if ($alloc -gt 0) { [math]::Round(100.0 * $cur / $alloc, 1) } else { $null }
  }
  $drive = New-Object System.IO.DriveInfo ($env:SystemDrive)
  if ($drive.IsReady) {
    $used = $drive.TotalSize - $drive.TotalFreeSpace
    $m.disk_pct = [math]::Round(100.0 * $used / $drive.TotalSize, 1)
    $m.disk_used_b = [int64]$used
    $m.disk_total_b = [int64]$drive.TotalSize
  }
  # The formatted perf classes are already per-second rates, and unlike the
  # PerformanceCounter category names they are not localised.
  $rx = 0.0; $tx = 0.0; $seen = $false
  foreach ($n in @(Get-CimInstance Win32_PerfFormattedData_Tcpip_NetworkInterface)) {
    if ($n.Name -match 'Loopback|isatap|Teredo|Pseudo') { continue }
    $rx += [double]$n.BytesReceivedPersec; $tx += [double]$n.BytesSentPersec; $seen = $true
  }
  $m.net_rx_bps = if ($seen) { [int64]$rx } else { $null }
  $m.net_tx_bps = if ($seen) { [int64]$tx } else { $null }
  $disk = Get-CimInstance Win32_PerfFormattedData_PerfDisk_PhysicalDisk -Filter "Name='_Total'"
  $m.disk_read_bps = if ($disk) { [int64]$disk.DiskReadBytesPersec } else { $null }
  $m.disk_write_bps = if ($disk) { [int64]$disk.DiskWriteBytesPersec } else { $null }

  # Most PCs expose no readable temperature without administrator rights, and
  # the panel draws "---" for null rather than a cold zero.
  $m.cpu_temp_c = Cached 'temp' 30 {
    $zone = Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature | Select-Object -First 1
    $c = $null
    if ($zone -and $zone.CurrentTemperature) {
      $k = ([double]$zone.CurrentTemperature / 10.0) - 273.15
      if ($k -gt 0 -and $k -lt 130) { $c = [math]::Round($k, 1) }
    }
    $c
  }
  $bat = Get-CimInstance Win32_Battery | Select-Object -First 1
  $m.battery_pct = $null; $m.battery_plugged = $null
  if ($bat) {
    $m.battery_pct = [int]$bat.EstimatedChargeRemaining
    $m.battery_plugged = ($bat.BatteryStatus -in 2, 3, 6, 7, 8, 9, 11)
  }
  $m.procs = Cached 'procs' 5 {
    $sys = Get-CimInstance Win32_PerfFormattedData_PerfOS_System
    if ($sys) { [int]$sys.Processes } else { $null }
  }

  return [ordered]@{
    v = 2; type = 'snapshot'
    ts = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
    metrics = $m
    health = @()
  }
}

# -------------------------------------------------------------------- serial

function Find-CydPort {
  $best = $null
  foreach ($d in @(Get-CimInstance Win32_PnPEntity | Where-Object { $_.Name -match '\((COM\d+)\)' })) {
    $com = [regex]::Match($d.Name, '\((COM\d+)\)').Groups[1].Value
    $score = 0
    foreach ($vid in $KnownVids) { if ($d.DeviceID -match $vid) { $score += 10 } }
    if ($d.DeviceID -like 'USB*') { $score += 3 }
    if ($d.Name -match 'CH340|CP210|USB-SERIAL|USB Serial|Silicon') { $score += 2 }
    if ($d.DeviceID -like 'ACPI*' -or $d.Name -match 'Bluetooth|Intel\(R\) Active Management') { $score -= 20 }
    if ($score -gt 0 -and ($null -eq $best -or $score -gt $best.Score)) {
      $best = [pscustomobject]@{ Port = $com; Score = $score; Name = $d.Name }
    }
  }
  return $best
}

function Open-Link([string]$Name) {
  $sp = New-Object System.IO.Ports.SerialPort $Name, $Baud, ([System.IO.Ports.Parity]::None), 8, ([System.IO.Ports.StopBits]::One)
  # The CYD's auto-reset circuit hangs off DTR and RTS. Leaving both low means
  # opening the port does not reboot the board mid-conversation.
  $sp.DtrEnable = $false
  $sp.RtsEnable = $false
  $sp.ReadTimeout = 50
  $sp.WriteTimeout = 1000
  $sp.NewLine = "`n"
  $sp.Open()
  return $sp
}

$script:Link = $null
$script:Buffer = ''

function Send([hashtable]$Record) {
  $line = Json $Record
  if ($Stdout) { Write-Output $line; return }
  if ($line.Length -ge $MaxLine) { return }
  try { $script:Link.Write($line + "`n") } catch { throw }
}

function Read-Commands {
  if ($Stdout -or $null -eq $script:Link) { return @() }
  $commands = @()
  if ($script:Link.BytesToRead -gt 0) {
    $script:Buffer += $script:Link.ReadExisting()
    if ($script:Buffer.Length -gt 4096) { $script:Buffer = '' }
  }
  while (($i = $script:Buffer.IndexOf("`n")) -ge 0) {
    $line = $script:Buffer.Substring(0, $i).Trim()
    $script:Buffer = $script:Buffer.Substring($i + 1)
    if ($line.StartsWith('{')) {
      try { $commands += , (ConvertFrom-Json $line) } catch { }
    }
  }
  return $commands
}

function Ack([string]$Cmd, [bool]$Ok, [string]$Note = '') {
  $r = [ordered]@{ v = 2; type = 'ack'; cmd = $Cmd; ok = $Ok }
  if ($Note) { $r.note = $Note }
  Send $r
}

# ---------------------------------------------------------------------- main

if ($Interval -lt 0.5) { $Interval = 0.5 }
if ($Interval -gt 60) { $Interval = 60 }

function Run-Session {
  if ($Stdout) {
    Send (Get-HelloRecord)
    for ($n = 0; $Count -le 0 -or $n -lt $Count; $n++) {
      Send (Get-Snapshot)
      Start-Sleep -Milliseconds ([int]($Interval * 1000))
    }
    return
  }

  while ($true) {
    $name = $Port
    if (-not $name) {
      $found = Find-CydPort
      if ($found) { $name = $found.Port; Write-Host ("Found {0} on {1}" -f $found.Name, $found.Port) }
    }
    if (-not $name) {
      Write-Host 'Waiting for a CYD. Plug it in; if no COM port appears, the USB-serial driver is missing.'
      Start-Sleep -Seconds 3
      continue
    }
    try {
      $script:Link = Open-Link $name
      $script:Buffer = ''
    } catch {
      Write-Host ("Could not open {0}: {1}" -f $name, $_.Exception.Message)
      Start-Sleep -Seconds 3
      continue
    }
    Write-Host ("Sending to {0} at {1} baud. Ctrl+C to stop." -f $name, $Baud)
    try {
      Send (Get-HelloRecord)
      $next = [DateTime]::UtcNow
      while ($true) {
        foreach ($cmd in (Read-Commands)) {
          switch ($cmd.cmd) {
            'hello' { Send (Get-HelloRecord); Ack 'hello' $true }
            'ping' { Ack 'ping' $true }
            'sample_interval' {
              $s = [double]$cmd.seconds
              if ($s -lt 0.5) { $s = 0.5 }
              if ($s -gt 60) { $s = 60 }
              $script:Interval = $s; $Interval = $s
              Ack 'sample_interval' $true
            }
            default { if ($cmd.cmd) { Ack ([string]$cmd.cmd) $false 'not in the portable agent' } }
          }
        }
        if ([DateTime]::UtcNow -ge $next) {
          Send (Get-Snapshot)
          $next = [DateTime]::UtcNow.AddSeconds($Interval)
        }
        Start-Sleep -Milliseconds 100
      }
    } catch {
      Write-Host ("Link lost: {0}" -f $_.Exception.Message)
    } finally {
      if ($script:Link) { try { $script:Link.Close() } catch { }; $script:Link = $null }
    }
    Start-Sleep -Seconds 2
  }
}

Run-Session
