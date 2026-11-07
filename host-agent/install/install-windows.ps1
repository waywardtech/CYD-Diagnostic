param([Parameter(Mandatory=$true)][string]$Port)
$AgentDir = Split-Path -Parent $PSScriptRoot
py -3 -m venv "$AgentDir\.venv"
& "$AgentDir\.venv\Scripts\python.exe" -m pip install -r "$AgentDir\requirements.txt"
$Action = New-ScheduledTaskAction -Execute "$AgentDir\.venv\Scripts\python.exe" -Argument "`"$AgentDir\system_inspector_agent.py`" --port $Port --watch"
$Trigger = New-ScheduledTaskTrigger -AtLogOn
$Principal = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName "CYD System Inspector" -Action $Action -Trigger $Trigger -Principal $Principal -Force | Out-Null
Start-ScheduledTask -TaskName "CYD System Inspector"
Write-Host "Installed CYD System Inspector task."
