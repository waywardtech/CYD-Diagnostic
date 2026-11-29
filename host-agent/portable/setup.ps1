# CYD System Inspector: one-time setup for Windows. No administrator rights.
#
# Served by the CYD itself and run once, from PowerShell, on a PC that can reach
# the CYD (the same Wi-Fi, or the CYD's own hotspot). The CYD shows the line to
# paste, with its address and a six-digit code in it:
#
#   powershell -NoProfile -ExecutionPolicy Bypass -Command "irm http://<address>/<code>/setup.ps1 | iex"
#
# What it does, and nothing else:
#   1. downloads cyd-agent.ps1 from the CYD to %LOCALAPPDATA%\CYD-Inspector
#   2. registers a per-user scheduled task that starts it at sign-in
#   3. starts it now, hidden
#   4. writes uninstall.ps1 next to it, which undoes 1 to 3
#
# The agent waits for the CYD on USB, reconnects after an unplug, and only
# reads CPU, memory, storage, network and the machine's name. It sends nothing
# anywhere but the USB cable.
#
# This file takes no parameters because it is run through `iex`. For testing,
# set CYD_BASE (where to download from), CYD_DIR (where to install),
# CYD_DRY_RUN=1 (download only, register and start nothing) or CYD_REMOVE=1.

$ErrorActionPreference = 'Stop'

# The CYD fills in its own address and code where the next line says BASE as it
# sends this file. A copy that did not come from a CYD has no address to use.
$Base = if ($env:CYD_BASE) { $env:CYD_BASE.TrimEnd('/') } else { '@@CYD_BASE@@' }
if ($Base -like '@@*') {
  throw 'This copy has no CYD address. Run the line the CYD shows, so it can fill it in.'
}
$Dir = if ($env:CYD_DIR) { $env:CYD_DIR } else { Join-Path $env:LOCALAPPDATA 'CYD-Inspector' }
$DryRun = $env:CYD_DRY_RUN -eq '1'
$Remove = $env:CYD_REMOVE -eq '1'
$TaskName = 'CYD System Inspector'
$RunKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$Agent = Join-Path $Dir 'cyd-agent.ps1'

function Say([string]$Text) { Write-Host ('  ' + $Text) }

# Stops any copy of the agent that was started from the install directory.
function Stop-Agent {
  foreach ($p in @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction SilentlyContinue)) {
    if ($p.CommandLine -and $p.CommandLine -match [regex]::Escape($Agent)) {
      try { Stop-Process -Id $p.ProcessId -Force -ErrorAction Stop } catch { }
    }
  }
}

function Remove-Autostart {
  try { Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction Stop } catch { }
  try { Remove-ItemProperty -Path $RunKey -Name 'CYD System Inspector' -ErrorAction Stop } catch { }
}

if ($Remove) {
  Write-Host ''
  Write-Host 'Removing the CYD System Inspector agent'
  if (-not $DryRun) {
    Stop-Agent
    Remove-Autostart
    if (Test-Path $Dir) { Remove-Item -Recurse -Force $Dir }
  }
  Say 'Removed. The CYD will show NO AGENT until it is installed again.'
  return
}

Write-Host ''
Write-Host 'CYD System Inspector: setting up this PC'

# ---- 1. fetch the agent ----------------------------------------------------
if (-not (Test-Path $Dir)) { New-Item -ItemType Directory -Path $Dir | Out-Null }
$temp = Join-Path $Dir 'cyd-agent.ps1.new'
try {
  Invoke-WebRequest -UseBasicParsing -Uri "$Base/cyd-agent.ps1" -OutFile $temp -TimeoutSec 20
} catch {
  throw "Could not download the agent from the CYD. Is this PC on the same network, or joined to the CYD's hotspot? ($($_.Exception.Message))"
}
$text = Get-Content -Raw -Path $temp
if (-not $text -or $text.Length -lt 5000 -or $text -notmatch 'CYD') {
  Remove-Item -Force $temp
  throw 'What came back was not the CYD agent, so nothing was installed.'
}
Stop-Agent
Move-Item -Force $temp $Agent
Say "Agent copied to $Dir"

# ---- 2. uninstaller --------------------------------------------------------
$uninstall = @"
# Removes the CYD System Inspector agent from this PC.
`$TaskName = '$TaskName'
`$RunKey = '$RunKey'
`$Agent = '$Agent'
foreach (`$p in @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe'")) {
  if (`$p.CommandLine -and `$p.CommandLine -match [regex]::Escape(`$Agent) -and `$p.ProcessId -ne `$PID) {
    try { Stop-Process -Id `$p.ProcessId -Force } catch { }
  }
}
try { Unregister-ScheduledTask -TaskName `$TaskName -Confirm:`$false -ErrorAction Stop } catch { }
try { Remove-ItemProperty -Path `$RunKey -Name 'CYD System Inspector' -ErrorAction Stop } catch { }
Write-Host 'CYD System Inspector agent removed.'
Start-Sleep -Seconds 1
Remove-Item -Recurse -Force '$Dir' -ErrorAction SilentlyContinue
"@
Set-Content -Path (Join-Path $Dir 'uninstall.ps1') -Value $uninstall -Encoding ASCII

if ($DryRun) {
  Say '[dry run] not registering or starting anything'
  return
}

# ---- 3. start at sign-in ---------------------------------------------------
$argument = '-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + $Agent + '"'
$registered = $false
try {
  $action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument $argument
  $user = "$env:USERDOMAIN\$env:USERNAME"
  $trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
  # The default limit stops a task after 72 hours. This one runs for as long as
  # the PC is on, so it has none.
  $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -StartWhenAvailable -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 5 `
    -RestartInterval (New-TimeSpan -Minutes 1)
  $principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
  Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger `
    -Settings $settings -Principal $principal -Force | Out-Null
  $registered = $true
  Say 'Registered to start when you sign in'
} catch {
  # Some managed PCs block scheduled tasks; a Run key needs no rights at all.
  try {
    Set-ItemProperty -Path $RunKey -Name 'CYD System Inspector' `
      -Value ('powershell.exe ' + $argument)
    Say 'Registered to start when you sign in (Run key)'
  } catch {
    Say 'Could not register it to start at sign-in; it will run this once only.'
  }
}

# ---- 4. run it now ---------------------------------------------------------
if ($registered) {
  try { Start-ScheduledTask -TaskName $TaskName } catch { $registered = $false }
}
if (-not $registered) {
  Start-Process -FilePath 'powershell.exe' -ArgumentList $argument -WindowStyle Hidden
}
Say 'Agent started'

Write-Host ''
Write-Host 'Done. Rejoin your usual Wi-Fi if you like; the CYD talks over the USB cable.'
Write-Host 'The panel should go live within a few seconds.'
Write-Host ('To remove it:  powershell -ExecutionPolicy Bypass -File "' + (Join-Path $Dir 'uninstall.ps1') + '"')
Write-Host ''
