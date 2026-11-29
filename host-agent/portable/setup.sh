#!/usr/bin/env bash
# CYD System Inspector: one-time setup for macOS and Linux. No root needed.
#
# Served by the CYD itself and run once, on a computer that can reach the CYD
# (the same Wi-Fi, or the CYD's own hotspot). The CYD shows the line to paste,
# with its address and a six-digit code in it, and it works from a shell with no
# browser at all:
#
#   curl -fsSL http://<address>/<code>/i | bash
#   wget -qO- http://<address>/<code>/i | bash        (if there is no curl)
#
# What it does, and nothing else:
#   1. downloads cyd-agent.sh from the CYD to ~/.local/share/cyd-inspector
#   2. has it start at login: a systemd user service on Linux (an autostart
#      entry where there is no systemd), a LaunchAgent on macOS
#   3. starts it now
#   4. writes uninstall.sh next to it, which undoes 1 to 3
#
# The agent waits for the CYD on USB, reconnects after an unplug, and only
# reads CPU, memory, storage, network and the machine's name. It sends nothing
# anywhere but the USB cable.
#
# The whole script is one function that runs on the last line, so a download
# that stops half way does nothing.
#
# For testing: CYD_BASE (where to download from), CYD_DIR (where to install),
# CYD_DRY_RUN=1 (download only, register and start nothing), CYD_REMOVE=1.

main() {
  # The CYD fills in its own address and code where the next line says BASE as
  # it sends this file. A copy that did not come from a CYD has no address.
  local BASE="${CYD_BASE:-@@CYD_BASE@@}"
  BASE="${BASE%/}"
  case "$BASE" in
    @@*) echo "This copy has no CYD address. Run the line the CYD shows." >&2; exit 1 ;;
  esac
  local DIR="${CYD_DIR:-$HOME/.local/share/cyd-inspector}"
  local DRY="${CYD_DRY_RUN:-0}"
  local OS
  OS="${CYD_OS:-$(uname -s)}"
  local AGENT="$DIR/cyd-agent.sh"
  local UNIT_DIR="$HOME/.config/systemd/user"
  local UNIT="$UNIT_DIR/cyd-inspector.service"
  local DESKTOP="$HOME/.config/autostart/cyd-inspector.desktop"
  local LABEL="com.cyd-inspector.agent"
  local PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"

  say() { printf '  %s\n' "$*"; }
  die() { printf '\n  %s\n\n' "$*" >&2; exit 1; }

  case "$OS" in
    Darwin|Linux) ;;
    *) die "This is for macOS and Linux. On Windows use setup.ps1." ;;
  esac

  stop_agent() {
    # Only the copy started from the install directory.
    pkill -f "$AGENT" 2>/dev/null || true
  }

  remove_autostart() {
    if [ "$OS" = Darwin ]; then
      launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || launchctl unload "$PLIST" 2>/dev/null || true
      rm -f "$PLIST"
    else
      if command -v systemctl >/dev/null 2>&1; then
        systemctl --user disable --now cyd-inspector.service 2>/dev/null || true
        rm -f "$UNIT"
        systemctl --user daemon-reload 2>/dev/null || true
      fi
      rm -f "$DESKTOP"
    fi
  }

  if [ "${CYD_REMOVE:-0}" = 1 ]; then
    printf '\nRemoving the CYD System Inspector agent\n'
    if [ "$DRY" != 1 ]; then
      remove_autostart
      stop_agent
      rm -rf "$DIR"
    fi
    say "Removed. The CYD will show NO AGENT until it is installed again."
    return 0
  fi

  printf '\nCYD System Inspector: setting up this computer\n'

  # ---- 1. fetch the agent --------------------------------------------------
  mkdir -p "$DIR" || die "Could not create $DIR."
  local tmp="$DIR/cyd-agent.sh.new"
  if command -v curl >/dev/null 2>&1; then
    curl -fsS --max-time 20 "$BASE/cyd-agent.sh" -o "$tmp" || rm -f "$tmp"
  elif command -v wget >/dev/null 2>&1; then
    wget -q -T 20 -O "$tmp" "$BASE/cyd-agent.sh" || rm -f "$tmp"
  else
    die "Neither curl nor wget is installed."
  fi
  [ -s "$tmp" ] || die "Could not download the agent from the CYD. Is this computer on the same network, or joined to the CYD's hotspot?"
  if [ "$(wc -c < "$tmp")" -lt 5000 ] || ! head -n 1 "$tmp" | grep -q '^#!'; then
    rm -f "$tmp"
    die "What came back was not the CYD agent, so nothing was installed."
  fi
  stop_agent
  mv -f "$tmp" "$AGENT"
  chmod 755 "$AGENT"
  say "Agent copied to $DIR"

  # ---- 2. uninstaller ------------------------------------------------------
  cat > "$DIR/uninstall.sh" <<EOF
#!/usr/bin/env bash
# Removes the CYD System Inspector agent from this computer.
if [ "\$(uname -s)" = Darwin ]; then
  launchctl bootout "gui/\$(id -u)/$LABEL" 2>/dev/null || launchctl unload "$PLIST" 2>/dev/null
  rm -f "$PLIST"
else
  systemctl --user disable --now cyd-inspector.service 2>/dev/null
  rm -f "$UNIT" "$DESKTOP"
  systemctl --user daemon-reload 2>/dev/null
fi
pkill -f "$AGENT" 2>/dev/null
rm -rf "$DIR"
echo "CYD System Inspector agent removed."
EOF
  chmod 755 "$DIR/uninstall.sh"

  if [ "$DRY" = 1 ]; then
    say "[dry run] not registering or starting anything"
    return 0
  fi

  # ---- 3. start at login, and 4. start now ---------------------------------
  if [ "$OS" = Darwin ]; then
    mkdir -p "$HOME/Library/LaunchAgents"
    cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>$LABEL</string>
  <key>ProgramArguments</key><array><string>/bin/bash</string><string>$AGENT</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>ProcessType</key><string>Background</string>
  <key>StandardOutPath</key><string>/dev/null</string>
  <key>StandardErrorPath</key><string>/dev/null</string>
</dict></plist>
EOF
    launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
    launchctl bootstrap "gui/$(id -u)" "$PLIST" 2>/dev/null || launchctl load -w "$PLIST" 2>/dev/null || true
    say "Registered to start when you log in (LaunchAgent)"
    say "Agent started"
  else
    local started=0
    if command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then
      mkdir -p "$UNIT_DIR"
      cat > "$UNIT" <<EOF
[Unit]
Description=CYD System Inspector agent

[Service]
ExecStart=/bin/bash $AGENT
Restart=always
RestartSec=5

[Install]
WantedBy=default.target
EOF
      systemctl --user daemon-reload
      if systemctl --user enable --now cyd-inspector.service >/dev/null 2>&1; then
        started=1
        say "Registered to start when you log in (systemd user service)"
        # Lets it run on a machine nobody is logged in to, such as a Pi. Many
        # systems refuse this without a password, which is fine.
        loginctl enable-linger "$USER" >/dev/null 2>&1 || true
      fi
    fi
    if [ "$started" = 0 ]; then
      mkdir -p "$(dirname "$DESKTOP")"
      cat > "$DESKTOP" <<EOF
[Desktop Entry]
Type=Application
Name=CYD System Inspector
Exec=/bin/bash $AGENT
Terminal=false
X-GNOME-Autostart-enabled=true
EOF
      nohup /bin/bash "$AGENT" >/dev/null 2>&1 &
      say "Registered to start when you log in (autostart entry)"
    fi
    say "Agent started"

    # The serial port belongs to a group on Linux. Say so rather than sudo.
    if ! id -nG 2>/dev/null | tr ' ' '\n' | grep -qxE 'dialout|uucp'; then
      printf '\n  One more step on Linux: this user cannot open USB serial ports yet. Run\n'
      printf '      sudo usermod -aG dialout "$USER"\n'
      printf '  (the group is "uucp" on Arch), then log out and back in.\n'
    fi
  fi

  printf '\nDone. Rejoin your usual Wi-Fi if you like; the CYD talks over the USB cable.\n'
  printf 'The panel should go live within a few seconds.\n'
  printf 'To remove it:  bash %s/uninstall.sh\n\n' "$DIR"
}

main "$@"
