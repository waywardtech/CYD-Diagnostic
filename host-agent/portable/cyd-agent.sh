#!/usr/bin/env bash
# System Inspector host agent for macOS and Linux, with nothing to install.
#
# Speaks the same newline-delimited JSON protocol (v2) as the Python agent in
# ../inspector, using only tools every macOS and Linux install already has:
# bash, awk, sed, stty, df, ps, plus sysctl/vm_stat/pmset/netstat on macOS and
# /proc and /sys on Linux. No Python, no psutil, no pyserial, no root, and
# nothing is written to disk. Ctrl+C and nothing is left behind.
#
# It sends `hello` and a `snapshot` about once a second. It does not send the
# device inventory or the diagnostic sweep; those screens on the panel stay
# empty with a prompt, as for a v1 agent. Use the Python agent for them.
#
#   bash cyd-agent.sh                 detect the CYD and send to it
#   bash cyd-agent.sh /dev/ttyUSB0    name the port yourself
#   bash cyd-agent.sh --stdout        print records instead (no CYD needed)
#   bash cyd-agent.sh --stdout --count 3
#
# Linux: the serial port belongs to the `dialout` group (or `uucp` on Arch).
# If opening it says "permission denied", run once:
#   sudo usermod -aG dialout "$USER"      # then log out and back in
# macOS needs nothing, and the CP210x/CH34x drivers are the only thing that can
# be missing there: if no /dev/cu.usbserial-* appears, install the vendor driver.

AGENT_VERSION="0.3.0-portable"
BAUD=115200
MAX_LINE=900
INTERVAL=1
STDOUT=0
COUNT=0
PORT=""

while [ $# -gt 0 ]; do
  case "$1" in
    --stdout) STDOUT=1 ;;
    --count) shift; COUNT="${1:-0}" ;;
    --interval) shift; INTERVAL="${1:-1}" ;;
    -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) PORT="$1" ;;
  esac
  shift
done

OS="$(uname -s)"
case "$OS" in
  Darwin) PLATFORM=macos ;;
  Linux) PLATFORM=linux ;;
  *) echo "Unsupported OS: $OS (use cyd-agent.ps1 on Windows)" >&2; exit 1 ;;
esac

# ------------------------------------------------------------------- helpers

esc() {  # JSON-escape $1 into $REPLY
  local s="$1"
  s="${s//\\/\\\\}"
  s="${s//\"/\\\"}"
  s="${s//$'\t'/ }"
  s="${s//$'\r'/}"
  s="${s//$'\n'/ }"
  REPLY="$s"
}

str() {  # a JSON string, truncated to $2 characters
  esc "${1:0:${2:-40}}"
  printf '"%s"' "$REPLY"
}

num() {  # a JSON number, or null when empty or not numeric
  case "$1" in
    ''|*[!0-9.-]*) printf null ;;
    *) printf '%s' "$1" ;;
  esac
}

tenths() {  # integer tenths -> "12.3"
  local t="$1"
  if [ "$t" -lt 0 ]; then t=0; fi
  printf '%d.%d' $((t / 10)) $((t % 10))
}

now_ms() {
  if [ -n "${EPOCHREALTIME:-}" ]; then
    local t="${EPOCHREALTIME/[.,]/}"
    echo $((t / 1000))
  elif [ "$PLATFORM" = linux ]; then
    echo $(($(date +%s%N) / 1000000))
  else
    perl -MTime::HiRes=time -e 'printf "%d", time()*1000' 2>/dev/null || echo $(($(date +%s) * 1000))
  fi
}

utc_now() { date -u +%Y-%m-%dT%H:%M:%SZ; }

sha_prefix() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum | cut -c1-16
  else shasum -a 256 | cut -c1-16; fi
}

first_line() { sed -n '1p'; }

# --------------------------------------------------------------------- hello

hello() {
  local name os os_id os_version kernel arch model vendor chassis cpu_model
  local logical physical mem_total uptime virt addresses mac
  kernel="$(uname -sr)"
  arch="$(uname -m)"
  if [ "$PLATFORM" = linux ]; then
    name="$(hostname 2>/dev/null)"
    os="Linux"; os_id=linux; os_version=""
    if [ -r /etc/os-release ]; then
      os="$(. /etc/os-release; echo "${PRETTY_NAME:-Linux}")"
      os_id="$(. /etc/os-release; echo "${ID:-linux}")"
      os_version="$(. /etc/os-release; echo "${VERSION_ID:-}")"
    fi
    model="$(tr -d '\0' </proc/device-tree/model 2>/dev/null)"
    [ -z "$model" ] && model="$(cat /sys/class/dmi/id/product_name 2>/dev/null)"
    vendor="$(cat /sys/class/dmi/id/sys_vendor 2>/dev/null)"
    case "$(cat /sys/class/dmi/id/chassis_type 2>/dev/null)" in
      8|9|10|14|30|31|32) chassis=laptop ;;
      17|23|28) chassis=server ;;
      *) chassis="" ;;
    esac
    if [ -z "$chassis" ]; then
      case "$model" in *Raspberry*|*Libre*|*Orange*|*Rock*|*Banana*|*Odroid*) chassis="single-board computer" ;; *) chassis=desktop ;; esac
    fi
    cpu_model="$(awk -F': *' '/^model name|^Model name|^Hardware/ {print $2; exit}' /proc/cpuinfo 2>/dev/null)"
    [ -z "$cpu_model" ] && cpu_model="$(lscpu 2>/dev/null | awk -F': *' '/Model name/ {print $2; exit}')"
    logical="$(grep -c '^processor' /proc/cpuinfo 2>/dev/null)"
    physical="$(awk -F': *' '/^cpu cores/ {print $2; exit}' /proc/cpuinfo 2>/dev/null)"
    [ -z "$physical" ] && physical="$logical"
    mem_total="$(awk '/^MemTotal/ {print $2*1024}' /proc/meminfo 2>/dev/null)"
    uptime="$(cut -d. -f1 /proc/uptime 2>/dev/null)"
    virt="$(systemd-detect-virt 2>/dev/null)"; [ "$virt" = none ] && virt=""
    addresses="$(hostname -I 2>/dev/null)"
    [ -z "$addresses" ] && addresses="$(ip -4 -o addr show scope global 2>/dev/null | awk '{sub("/.*","",$4); print $4}')"
    mac="$(cat /sys/class/net/*/address 2>/dev/null | grep -v '^00:00:00:00:00:00$' | first_line)"
  else
    name="$(scutil --get ComputerName 2>/dev/null)"
    [ -z "$name" ] && name="$(hostname -s 2>/dev/null)"
    os="macOS $(sw_vers -productVersion 2>/dev/null)"; os_id=macos
    os_version="$(sw_vers -productVersion 2>/dev/null)"
    model="$(system_profiler SPHardwareDataType 2>/dev/null | awk -F': *' '/Model Name/ {print $2; exit}')"
    [ -z "$model" ] && model="$(sysctl -n hw.model 2>/dev/null)"
    vendor="Apple Inc."
    case "$(sysctl -n hw.model 2>/dev/null)" in MacBook*) chassis=laptop ;; *) chassis=desktop ;; esac
    cpu_model="$(sysctl -n machdep.cpu.brand_string 2>/dev/null)"
    logical="$(sysctl -n hw.logicalcpu 2>/dev/null)"
    physical="$(sysctl -n hw.physicalcpu 2>/dev/null)"
    mem_total="$(sysctl -n hw.memsize 2>/dev/null)"
    local boot; boot="$(sysctl -n kern.boottime 2>/dev/null | sed -n 's/.*sec = \([0-9]*\).*/\1/p')"
    if [ -n "$boot" ]; then uptime=$(($(date +%s) - boot)); fi
    virt=""
    addresses="$(ifconfig 2>/dev/null | awk '/inet / && $2 != "127.0.0.1" {print $2}')"
    mac="$(ifconfig en0 2>/dev/null | awk '/ether/ {print $2; exit}')"
  fi
  [ "$arch" = arm64 ] && arch=aarch64
  local id; id="$(printf '%s|%s|%s' "$name" "$model" "$mac" | sha_prefix)"
  local addr_json="" a n=0
  for a in $addresses; do
    case "$a" in *[!0-9.]*) continue ;; esac
    [ $n -ge 8 ] && break
    addr_json="$addr_json${addr_json:+,}\"$a\""; n=$((n + 1))
  done
  local priv=false; [ "$(id -u)" = 0 ] && priv=true

  # Build with the optional text last, and shed it if the line is too long:
  # the firmware's input buffer is the contract.
  local opt_cpu opt_os_ver opt_kernel
  opt_cpu=",\"cpu_model\":$(str "$cpu_model" 40)"
  opt_os_ver=",\"os_version\":$(str "$os_version" 24)"
  opt_kernel=",\"kernel\":$(str "$kernel" 24)"
  local line
  build() {
    line="{\"v\":2,\"type\":\"hello\",\"host\":{\"id\":\"$id\",\"name\":$(str "$name" 32),\"os\":$(str "$os" 60),\"os_id\":\"$os_id\",\"platform\":\"$PLATFORM\",\"arch\":$(str "$arch" 12),\"model\":$(str "$model" 40),\"vendor\":$(str "$vendor" 24),\"chassis\":$(str "$chassis" 24),\"cpu_logical\":$(num "$logical"),\"cpu_physical\":$(num "$physical"),\"mem_total_b\":$(num "$mem_total"),\"uptime_s\":$(num "$uptime"),\"virtual\":$(str "$virt" 24),\"agent\":\"$AGENT_VERSION\",\"privileged\":$priv$opt_os_ver$opt_kernel$opt_cpu},\"network\":{\"addresses\":[$addr_json]},\"caps\":[\"snapshot\",\"commands\"]}"
  }
  build
  [ ${#line} -ge $MAX_LINE ] && { opt_kernel=""; build; }
  [ ${#line} -ge $MAX_LINE ] && { opt_os_ver=""; build; }
  [ ${#line} -ge $MAX_LINE ] && { opt_cpu=""; build; }
  printf '%s' "$line"
}

# ------------------------------------------------------------------ snapshot

P_CPU_TOTAL=""; P_CPU_IDLE=""
P_NET_RX=""; P_NET_TX=""; P_DK_R=""; P_DK_W=""; P_T=""
SLOW_AT=0; S_FREQ=""; S_TEMP=""; S_PROCS=""

snapshot() {
  local t; t="$(now_ms)"
  local dt=$(( t - ${P_T:-0} )); [ "$dt" -lt 200 ] && dt=1000
  local cpu="" freq="" load="" mem_pct="" mem_used="" mem_total="" swap="" disk_pct="" disk_used="" disk_total=""
  local rx="" tx="" dr="" dw="" temp="" bat="" plugged="" procs=""

  # Slow or rarely-changing values are refreshed every 5 seconds.
  local refresh=0
  if [ $((t - SLOW_AT)) -ge 5000 ]; then refresh=1; SLOW_AT=$t; fi

  if [ "$PLATFORM" = linux ]; then
    local u n s i w q sq st rest
    read -r _ u n s i w q sq st rest </proc/stat
    local total=$((u + n + s + i + w + q + sq + st)) idle=$((i + w))
    if [ -n "$P_CPU_TOTAL" ] && [ $((total - P_CPU_TOTAL)) -gt 0 ]; then
      cpu="$(tenths $(( (1000 * ((total - P_CPU_TOTAL) - (idle - P_CPU_IDLE))) / (total - P_CPU_TOTAL) )))"
    fi
    P_CPU_TOTAL=$total; P_CPU_IDLE=$idle
    if [ $refresh = 1 ]; then
      S_FREQ="$(awk '{printf "%d", $1/1000}' /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq 2>/dev/null)"
      S_TEMP=""
      local z v
      for z in /sys/class/thermal/thermal_zone*/temp; do
        [ -r "$z" ] || continue
        v="$(cat "$z" 2>/dev/null)"
        case "$v" in ''|*[!0-9]*) continue ;; esac
        S_TEMP="$(tenths $((v / 100)))"; break
      done
      S_PROCS="$(ls -d /proc/[0-9]* 2>/dev/null | wc -l | tr -d ' ')"
    fi
    freq="$S_FREQ"; temp="$S_TEMP"; procs="$S_PROCS"
    load="$(cut -d' ' -f1 /proc/loadavg 2>/dev/null)"
    eval "$(awk '/^MemTotal/ {t=$2} /^MemAvailable/ {a=$2} /^SwapTotal/ {st=$2} /^SwapFree/ {sf=$2}
      END { if (a=="") a=0; printf "mem_total=%d mem_used=%d mem_pct=%.1f swap=%.1f", t*1024, (t-a)*1024, (t>0 ? 100*(t-a)/t : 0), (st>0 ? 100*(st-sf)/st : 0) }' /proc/meminfo)"
    local nr nt
    read -r nr nt <<EOF
$(awk -F'[: ]+' 'NR>2 && $2 != "lo" {rx+=$3; tx+=$11} END {printf "%d %d", rx, tx}' /proc/net/dev)
EOF
    local rr ww
    read -r rr ww <<EOF
$(awk '$3 ~ /^(sd[a-z]+|vd[a-z]+|xvd[a-z]+|nvme[0-9]+n[0-9]+|mmcblk[0-9]+)$/ {r+=$6; w+=$10} END {printf "%d %d", r*512, w*512}' /proc/diskstats 2>/dev/null)
EOF
    if [ -n "$P_NET_RX" ]; then
      rx=$(( (nr - P_NET_RX) * 1000 / dt )); tx=$(( (nt - P_NET_TX) * 1000 / dt ))
      dr=$(( (rr - P_DK_R) * 1000 / dt )); dw=$(( (ww - P_DK_W) * 1000 / dt ))
      [ "$rx" -lt 0 ] && rx=0; [ "$tx" -lt 0 ] && tx=0; [ "$dr" -lt 0 ] && dr=0; [ "$dw" -lt 0 ] && dw=0
    fi
    P_NET_RX=$nr; P_NET_TX=$nt; P_DK_R=$rr; P_DK_W=$ww
    local b
    for b in /sys/class/power_supply/BAT*; do
      [ -r "$b/capacity" ] || continue
      bat="$(cat "$b/capacity")"
      case "$(cat "$b/status" 2>/dev/null)" in Discharging) plugged=false ;; *) plugged=true ;; esac
      break
    done
  else
    # top's first sample is an average since boot, so take two and read the
    # second. It costs about a second, which is this platform's tick.
    cpu="$(top -l 2 -n 0 -s 1 2>/dev/null | awk '/CPU usage/ {u=$3+$5} END {printf "%.1f", u}' | tr -d '%')"
    load="$(sysctl -n vm.loadavg 2>/dev/null | awk '{print $2}')"
    if [ $refresh = 1 ]; then
      S_FREQ="$(sysctl -n hw.cpufrequency 2>/dev/null | awk '{printf "%d", $1/1000000}')"
      S_PROCS="$(ps -A 2>/dev/null | wc -l | tr -d ' ')"; S_PROCS=$((S_PROCS - 1))
    fi
    freq="$S_FREQ"; procs="$S_PROCS"
    mem_total="$(sysctl -n hw.memsize 2>/dev/null)"
    eval "$(vm_stat 2>/dev/null | awk -v total="$mem_total" '
      /page size of/ {for (k=1;k<=NF;k++) if ($k ~ /^[0-9]+$/ && $(k+1) ~ /^bytes/) ps=$k}
      /Pages active/ {a=$3} /Pages wired down/ {w=$4} /occupied by compressor/ {c=$NF}
      END { gsub(/\./,"",a); gsub(/\./,"",w); gsub(/\./,"",c); used=(a+w+c)*ps;
            if (total>0) printf "mem_used=%d mem_pct=%.1f", used, 100*used/total }')"
    swap="$(sysctl -n vm.swapusage 2>/dev/null | awk '{t=$3; u=$6; gsub(/M/,"",t); gsub(/M/,"",u); if (t>0) printf "%.1f", 100*u/t; else printf "0.0"}')"
    local nr nt
    read -r nr nt <<EOF
$(netstat -ibn 2>/dev/null | awk '$3 ~ /^<Link#/ && $1 != "lo0" { if (NF>=11) {rx+=$7; tx+=$10} else if (NF==10) {rx+=$6; tx+=$9} } END {printf "%d %d", rx, tx}')
EOF
    if [ -n "$P_NET_RX" ]; then
      rx=$(( (nr - P_NET_RX) * 1000 / dt )); tx=$(( (nt - P_NET_TX) * 1000 / dt ))
      [ "$rx" -lt 0 ] && rx=0; [ "$tx" -lt 0 ] && tx=0
    fi
    P_NET_RX=$nr; P_NET_TX=$nt
    local batt; batt="$(pmset -g batt 2>/dev/null)"
    bat="$(printf '%s' "$batt" | sed -n 's/.*[[:space:]]\([0-9][0-9]*\)%.*/\1/p' | first_line)"
    case "$batt" in *"AC Power"*) plugged=true ;; *"Battery Power"*) plugged=false ;; esac
  fi

  local root=/
  [ "$PLATFORM" = macos ] && [ -d /System/Volumes/Data ] && root=/System/Volumes/Data
  eval "$(df -kP "$root" 2>/dev/null | awk 'NR==2 {printf "disk_total=%d disk_used=%d disk_pct=%.1f", $2*1024, $3*1024, ($2>0 ? 100*$3/$2 : 0)}')"

  P_T=$t
  # Assigned, not printed: this must run in the caller's shell, or the
  # counters it keeps between calls are lost with the subshell.
  printf -v REC '{"v":2,"type":"snapshot","ts":"%s","metrics":{"cpu_pct":%s,"cpu_freq_mhz":%s,"load_1m":%s,"mem_pct":%s,"mem_used_b":%s,"mem_total_b":%s,"swap_pct":%s,"disk_pct":%s,"disk_used_b":%s,"disk_total_b":%s,"net_rx_bps":%s,"net_tx_bps":%s,"disk_read_bps":%s,"disk_write_bps":%s,"cpu_temp_c":%s,"battery_pct":%s,"battery_plugged":%s,"procs":%s},"health":[]}' \
    "$(utc_now)" "$(num "$cpu")" "$(num "$freq")" "$(num "$load")" "$(num "$mem_pct")" "$(num "$mem_used")" \
    "$(num "$mem_total")" "$(num "$swap")" "$(num "$disk_pct")" "$(num "$disk_used")" "$(num "$disk_total")" \
    "$(num "$rx")" "$(num "$tx")" "$(num "$dr")" "$(num "$dw")" "$(num "$temp")" "$(num "$bat")" \
    "${plugged:-null}" "$(num "$procs")"
}

# -------------------------------------------------------------------- serial

find_port() {
  local p
  if [ "$PLATFORM" = macos ]; then
    for p in /dev/cu.usbserial-* /dev/cu.wchusbserial* /dev/cu.SLAB_USBtoUART* /dev/cu.usbmodem*; do
      [ -e "$p" ] && { echo "$p"; return 0; }
    done
  else
    for p in /dev/ttyUSB* /dev/ttyACM*; do
      [ -e "$p" ] && { echo "$p"; return 0; }
    done
  fi
  return 1
}

set_raw() {
  if [ "$PLATFORM" = macos ]; then
    stty -f "$1" "$BAUD" cs8 -parenb -cstopb raw -echo -hupcl 2>/dev/null
  else
    stty -F "$1" "$BAUD" cs8 -parenb -cstopb raw -echo -hupcl 2>/dev/null
  fi
}

emit() {  # send one record
  if [ "$STDOUT" = 1 ]; then printf '%s\n' "$1"; return 0; fi
  [ ${#1} -ge $MAX_LINE ] && return 0
  printf '%s\n' "$1" >&3
}

ack() {  # ack <cmd> <true|false> [note]
  esc "$1"; local c="$REPLY"
  if [ -n "$3" ]; then esc "$3"; emit "{\"v\":2,\"type\":\"ack\",\"cmd\":\"$c\",\"ok\":$2,\"note\":\"$REPLY\"}"
  else emit "{\"v\":2,\"type\":\"ack\",\"cmd\":\"$c\",\"ok\":$2}"; fi
}

handle() {  # one line from the CYD
  local cmd
  cmd="$(printf '%s' "$1" | sed -n 's/.*"cmd" *: *"\([a-z_]*\)".*/\1/p')"
  case "$cmd" in
    hello) emit "$(hello)"; ack hello true ;;
    ping) ack ping true ;;
    sample_interval)
      local s; s="$(printf '%s' "$1" | sed -n 's/.*"seconds" *: *\([0-9.]*\).*/\1/p')"
      [ -n "$s" ] && INTERVAL="$(awk -v s="$s" 'BEGIN {if (s<1) s=1; if (s>60) s=60; printf "%d", s}')"
      ack sample_interval true ;;
    "") ;;
    *) ack "$cmd" false "not in the portable agent" ;;
  esac
}

session() {
  local port="$1" line n=0
  if ! exec 3<>"$port"; then
    echo "Could not open $port." >&2
    [ "$PLATFORM" = linux ] && echo "If it says permission denied: sudo usermod -aG dialout \"\$USER\", then log out and in." >&2
    return 1
  fi
  set_raw "$port"
  echo "Sending to $port at $BAUD baud. Ctrl+C to stop." >&2
  emit "$(hello)" || { exec 3>&-; return 1; }
  snapshot   # prime the counters so the first record has rates
  sleep 1
  while true; do
    snapshot
    emit "$REC" 2>/dev/null || break
    # Wait out the rest of the interval, answering the CYD as it asks. Lines
    # that arrive together are all answered before the next snapshot.
    local deadline=$((SECONDS + INTERVAL))
    while [ "$SECONDS" -lt "$deadline" ]; do
      if read -r -t 1 -u 3 line 2>/dev/null; then handle "$line"; fi
    done
    [ -e "$port" ] || break
  done
  exec 3>&-
  return 1
}

cleanup() { exec 3>&- 2>/dev/null; exit 0; }
trap cleanup INT TERM

if [ "$STDOUT" = 1 ]; then
  hello; echo
  snapshot   # prime the counters so the first record has rates
  sleep 1
  n=0
  while [ "$COUNT" = 0 ] || [ "$n" -lt "$COUNT" ]; do
    snapshot; printf '%s
' "$REC"
    n=$((n + 1))
    [ "$COUNT" = 0 ] || [ "$n" -lt "$COUNT" ] && sleep "$INTERVAL"
  done
  exit 0
fi

while true; do
  target="$PORT"
  [ -z "$target" ] && target="$(find_port)"
  if [ -z "$target" ]; then
    echo "Waiting for a CYD. Plug it in; if no port appears, the USB-serial driver is missing." >&2
    sleep 3
    continue
  fi
  session "$target"
  sleep 2
done
