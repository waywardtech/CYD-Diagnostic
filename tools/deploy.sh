#!/usr/bin/env bash
# Install the agent on a remote host and flash the CYD that is plugged into it.
#
# The CYD is a USB *device*, so it is flashed by whatever machine it is cabled
# to. When that machine is the one being inspected -- a Libre La Frite, a Pi, a
# headless server -- the firmware has to travel to the host and be written from
# there. That is all this script does.
#
#   tools/deploy.sh user@host                 # probe, install, flash, run
#   tools/deploy.sh user@host --probe-only    # identify the board, change nothing
#   tools/deploy.sh user@host --no-flash      # agent only, leave the CYD alone
#   tools/deploy.sh user@host --port /dev/ttyUSB0
#   tools/deploy.sh user@host --key ~/.ssh/id_ed25519
#
# Everything it installs lives under ~/cyd-inspector on the remote host, and
# --probe-only writes nothing at all.
set -euo pipefail

TARGET="${1:-}"
if [ -z "$TARGET" ]; then
  echo "usage: $0 user@host [--probe-only] [--no-flash] [--port DEV] [--env ENV] [--key FILE]" >&2
  exit 2
fi
shift

PROBE_ONLY=0
FLASH=1
PORT=""
ENVIRONMENT="cyd_ili9341"
KEY="${SSH_KEY:-}"
while [ $# -gt 0 ]; do
  case "$1" in
    --probe-only) PROBE_ONLY=1; FLASH=0 ;;
    --no-flash) FLASH=0 ;;
    --port) PORT="${2:-}"; shift ;;
    --env) ENVIRONMENT="${2:-}"; shift ;;
    --key) KEY="${2:-}"; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REMOTE_DIR="cyd-inspector"
SSH_OPTS="-o ConnectTimeout=10 -o StrictHostKeyChecking=accept-new -o BatchMode=yes"
# An explicit key also means IdentitiesOnly, so the agent cannot offer a
# different one first and exhaust the server's auth attempts.
[ -n "$KEY" ] && SSH_OPTS="$SSH_OPTS -i $KEY -o IdentitiesOnly=yes"
# shellcheck disable=SC2086
run() { ssh $SSH_OPTS "$TARGET" "$@"; }

say() { printf '\n\033[1m== %s\033[0m\n' "$1"; }

# --------------------------------------------------------------------------
# 1. Identify the machine. This runs before anything is written, so it is also
#    the useful half of --probe-only.
# --------------------------------------------------------------------------
say "Identifying $TARGET"
run 'sh -s' <<'PROBE'
set -u
show() { printf '%-16s %s\n' "$1" "$2"; }
first() { for f in "$@"; do [ -r "$f" ] && tr -d '\0' < "$f" | head -1 && return; done; }

show hostname "$(hostname)"
show kernel   "$(uname -srm)"
show model    "$(first /proc/device-tree/model /sys/firmware/devicetree/base/model /sys/devices/virtual/dmi/id/product_name || echo unknown)"
show compat   "$(first /proc/device-tree/compatible | tr '\0' ' ' || echo -)"
show soc      "$(awk -F': ' '/^(model name|Hardware|Processor)/ {print $2; exit}' /proc/cpuinfo || echo -)"
show cores    "$(nproc 2>/dev/null || echo -)"
show memory   "$(awk '/MemTotal/ {printf "%.1f GiB\n", $2/1048576}' /proc/meminfo)"
[ -r /etc/os-release ] && . /etc/os-release && show os "${PRETTY_NAME:-$NAME}"
show python   "$(command -v python3 >/dev/null && python3 -V 2>&1 || echo 'MISSING')"
show pip      "$(python3 -c 'import pip,sys;print(pip.__version__)' 2>/dev/null || echo 'MISSING')"
show venv     "$(python3 -c 'import venv' 2>/dev/null && echo ok || echo 'MISSING (apt install python3-venv)')"

echo
echo "serial ports:"
found=0
for d in /dev/ttyUSB* /dev/ttyACM*; do
  [ -e "$d" ] || continue
  found=1
  # Walk up to the USB device node for the vendor:product of the bridge.
  base="$(basename "$d")"
  link="$(readlink -f "/sys/class/tty/$base/device" 2>/dev/null || true)"
  ids="-"
  while [ -n "$link" ] && [ "$link" != "/" ]; do
    if [ -r "$link/idVendor" ] && [ -r "$link/idProduct" ]; then
      ids="$(cat "$link/idVendor"):$(cat "$link/idProduct")"
      [ -r "$link/product" ] && ids="$ids  $(cat "$link/product")"
      break
    fi
    link="$(dirname "$link")"
  done
  printf '  %-14s %s\n' "$d" "$ids"
done
[ "$found" -eq 0 ] && echo "  none -- is the CYD plugged in, with a DATA-capable cable?"

echo
echo "serial group access:"
id -nG | tr ' ' '\n' | grep -qx dialout && echo "  in dialout: yes" || echo "  in dialout: NO (sudo usermod -aG dialout \$USER, then log out and in)"
PROBE

if [ "$PROBE_ONLY" -eq 1 ]; then
  say "Probe only -- nothing was written"
  exit 0
fi

# --------------------------------------------------------------------------
# 2. Copy the agent and the merged firmware image.
# --------------------------------------------------------------------------
MERGED="$ROOT/dist/$ENVIRONMENT-merged.bin"
if [ "$FLASH" -eq 1 ] && [ ! -f "$MERGED" ]; then
  echo "missing $MERGED -- run tools/build-image.sh first" >&2
  exit 1
fi

say "Copying the agent to ~/$REMOTE_DIR"
run "mkdir -p '$REMOTE_DIR'"
# shellcheck disable=SC2086
tar -C "$ROOT" -czf - host-agent | ssh $SSH_OPTS "$TARGET" "tar -C '$REMOTE_DIR' -xzf -"
if [ "$FLASH" -eq 1 ]; then
  # shellcheck disable=SC2086
  scp $SSH_OPTS -q "$MERGED" "$TARGET:$REMOTE_DIR/firmware.bin"
fi

# The agent needs psutil and pyserial and nothing else. Distributions that
# package both -- Armbian and Raspberry Pi OS do -- can run it on the system
# interpreter with no virtualenv at all, which matters because Debian ships
# python3-venv separately and a 1 GiB SBC should not be building psutil from
# source. A venv is the fallback here, not the default.
say "Resolving the Python interpreter"
PYTHON=$(run "cd '$REMOTE_DIR' && \
  if python3 -c 'import psutil, serial' 2>/dev/null; then echo python3; \
  elif [ -x .venv/bin/python ] && .venv/bin/python -c 'import psutil, serial' 2>/dev/null; then echo \"\$PWD/.venv/bin/python\"; \
  elif python3 -m venv .venv 2>/dev/null && .venv/bin/pip -q install -r host-agent/requirements.txt 2>/dev/null; then echo \"\$PWD/.venv/bin/python\"; \
  else echo NONE; fi")

if [ "$PYTHON" = "NONE" ]; then
  cat >&2 <<EOF

Could not find or build a Python with psutil and pyserial on $TARGET.
Install them from the distribution -- faster, and it needs no compiler:

  ssh $TARGET 'sudo apt install python3-psutil python3-serial'

EOF
  exit 1
fi
echo "using $PYTHON"

# --------------------------------------------------------------------------
# 3. Flash. esptool resets the board over DTR/RTS, so no button press.
# --------------------------------------------------------------------------
if [ "$FLASH" -eq 1 ]; then
  say "Flashing the CYD"
  # esptool is a dependency of this step only, not of the agent, so it is
  # looked up rather than installed. Debian packages it; so does pip.
  ESPTOOL=$(run "command -v esptool.py || command -v esptool || \
                 ([ -x '$REMOTE_DIR/.venv/bin/esptool.py' ] && echo \"\$HOME/$REMOTE_DIR/.venv/bin/esptool.py\") || \
                 echo NONE")
  if [ "$ESPTOOL" = "NONE" ]; then
    cat >&2 <<EOF

esptool is not installed on $TARGET, and it is the only thing that can write
the firmware -- the CYD is a USB device, so only the machine it is cabled to
can flash it. Install it from the distribution and re-run:

  ssh $TARGET 'sudo apt install esptool'
  $0 $TARGET --env $ENVIRONMENT

The agent itself is already installed; re-running this is cheap and idempotent.
EOF
    exit 1
  fi
  # Debian ships esptool as +dfsg with the prebuilt flasher stubs removed, so
  # run_stub() dies on a missing stub_flasher_32.json. The ROM loader can do
  # the whole job without them; it is slower and it wants a calmer baud.
  # Test for the one stub this chip needs, not for any stub at all: Debian
  # keeps the RISC-V stubs and drops stub_flasher_32.json, so the directory
  # looks healthy right up to the moment esptool opens that exact file.
  STUB=$(run "P=\$(python3 -c 'import esptool, os; print(os.path.dirname(esptool.__file__))' 2>/dev/null); \
              if [ -n \"\$P\" ] && [ ! -f \"\$P/targets/stub_flasher/stub_flasher_32.json\" ]; then echo no; else echo yes; fi")
  NOSTUB=""
  BAUD=460800
  if [ "$STUB" = "no" ]; then
    echo "flasher stubs absent (Debian +dfsg build) -- falling back to the ROM loader"
    NOSTUB="--no-stub"
    BAUD=115200
  fi
  run "cd '$REMOTE_DIR' && \
       PORT='${PORT}'; \
       if [ -z \"\$PORT\" ]; then PORT=\$(ls /dev/ttyUSB* /dev/ttyACM* 2>/dev/null | head -1); fi; \
       if [ -z \"\$PORT\" ]; then echo 'no serial port found' >&2; exit 1; fi; \
       echo \"using \$PORT\"; \
       '$ESPTOOL' --chip esp32 --port \"\$PORT\" --baud $BAUD $NOSTUB \
         write_flash -z --flash_mode dio --flash_freq 40m --flash_size 4MB 0x0 firmware.bin"
fi

# --------------------------------------------------------------------------
# 4. Prove the agent works on this machine before leaving it running.
# --------------------------------------------------------------------------
say "Agent self-test"
run "cd '$REMOTE_DIR/host-agent' && '$PYTHON' system_inspector_agent.py --self-test"

say "Done"
cat <<EOF

Start the agent against the display with:

  ssh $TARGET 'cd $REMOTE_DIR/host-agent && $PYTHON system_inspector_agent.py --port auto --watch'

or install it as a service with the scripts in host-agent/install.
EOF
