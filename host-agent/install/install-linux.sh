#!/usr/bin/env bash
set -euo pipefail
if [[ $# -ne 1 ]]; then echo "Usage: sudo $0 /dev/ttyUSB0"; exit 64; fi
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
user_name="${SUDO_USER:-$USER}"
python3 -m venv "$script_dir/.venv"
"$script_dir/.venv/bin/pip" install -r "$script_dir/requirements.txt"
sudo usermod -aG dialout "$user_name" || true
sed -e "s|REPLACE_WITH_USERNAME|$user_name|g" -e "s|REPLACE_WITH_AGENT_DIRECTORY|$script_dir|g" -e "s|REPLACE_WITH_SERIAL_PORT|$1 --watch|g" "$script_dir/install/system-inspector.service" | sudo tee /etc/systemd/system/system-inspector.service >/dev/null
sudo systemctl daemon-reload
sudo systemctl enable --now system-inspector.service
echo "Installed. Log out/in once if this is the first time the user joined dialout. Check with: systemctl status system-inspector"
