#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 1 ]]; then echo "Usage: $0 /dev/cu.wchusbserial..."; exit 64; fi
agent_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
python3 -m venv "$agent_dir/.venv"
"$agent_dir/.venv/bin/pip" install -r "$agent_dir/requirements.txt"
plist="$HOME/Library/LaunchAgents/com.thefaredge.system-inspector.plist"
mkdir -p "$(dirname "$plist")"
cat > "$plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>Label</key><string>com.thefaredge.system-inspector</string>
<key>ProgramArguments</key><array><string>$agent_dir/.venv/bin/python</string><string>$agent_dir/system_inspector_agent.py</string><string>--port</string><string>$1</string><string>--watch</string></array>
<key>RunAtLoad</key><true/><key>KeepAlive</key><true/>
</dict></plist>
EOF
launchctl bootout gui/"$(id -u)" "$plist" 2>/dev/null || true
launchctl bootstrap gui/"$(id -u)" "$plist"
echo "Installed as a per-user LaunchAgent."
