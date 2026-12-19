#!/bin/sh
#
# Builds (and flashes) the ESP8266 benchmarks with arduino-cli. It needs arduino-cli and the ESP8266 core:
#   arduino-cli core update-index --additional-urls https://arduino.esp8266.com/stable/package_esp8266com_index.json
#   arduino-cli core install esp8266:esp8266 --additional-urls https://arduino.esp8266.com/stable/package_esp8266com_index.json
#
# usage: build.sh [-l <unpacked lua-5.1.5 directory>] [-f <80|160>] [-n <runs per case>] [-b <fqbn>] [-p <port>] [-m] [<rules|lua>]
#   -l  also build the benchmark of stock Lua 5.1.5 (bench_lua), from this Lua source tree
#   -f  CPU frequency in MHz, 80 (default) or 160
#   -n  runs per case, a multiple of 100 (default 2000)
#   -b  board, default esp8266:esp8266:nodemcuv2
#   -p  flash the benchmark to this port after building (give rules or lua to choose which, rules is the default)
#   -m  open the serial monitor (115200 baud) after flashing
# The binaries are written to build/ next to this script.
set -e

here=$(cd "$(dirname "$0")" && pwd)
lua=""
freq=80
iter=2000
board="esp8266:esp8266:nodemcuv2"
port=""
monitor=0

while getopts "l:f:n:b:p:m" opt; do
  case "$opt" in
    l) lua="$OPTARG" ;;
    f) freq="$OPTARG" ;;
    n) iter="$OPTARG" ;;
    b) board="$OPTARG" ;;
    p) port="$OPTARG" ;;
    m) monitor=1 ;;
    *) sed -n '2,/^set -e/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 1 ;;
  esac
done
shift $((OPTIND - 1))
flash="${1:-rules}"

die() { echo "error: $1" >&2; exit 1; }

command -v arduino-cli >/dev/null 2>&1 || die "arduino-cli not found, see https://arduino.github.io/arduino-cli/"
arduino-cli core list 2>/dev/null | grep -q "^esp8266:esp8266" || die "the ESP8266 core is not installed: arduino-cli core install esp8266:esp8266 (see the top of this script)"
case "$freq" in 80|160) ;; *) die "the frequency is 80 or 160" ;; esac
case "$iter" in ''|*[!0-9]*) die "-n is a number" ;; esac
[ $((iter % 100)) -eq 0 ] || die "-n is a multiple of 100"
case "$flash" in rules|lua) ;; *) die "give rules or lua to flash" ;; esac
[ "$flash" = lua ] && [ -z "$lua" ] && die "flashing the Lua benchmark needs -l"
[ -z "$lua" ] || [ -f "$lua/src/lua.h" ] || die "$lua has no src/lua.h: give the unpacked Lua 5.1.5 directory"

# The library and bench_cases.h (and Lua) go into the sketch folders
if [ -n "$lua" ]; then
  "$here/sync.sh" "$lua"
else
  "$here/sync.sh"
fi

# -DITER goes in compiler.*.extra_flags: build.extra_flags holds -DESP8266 and must not be replaced
fqbn="$board:xtal=$freq"
flags="-DITER=$iter"

build() {
  echo "building $1 ($fqbn, $iter runs per case)"
  arduino-cli compile --fqbn "$fqbn" \
    --build-property "compiler.cpp.extra_flags=$flags" \
    --build-property "compiler.c.extra_flags=$flags" \
    --output-dir "$here/build/$1" "$here/$1"
}

build bench_rules
[ -z "$lua" ] || build bench_lua

if [ -n "$port" ]; then
  echo "flashing bench_$flash to $port"
  arduino-cli upload --fqbn "$fqbn" -p "$port" --input-dir "$here/build/bench_$flash"
  if [ "$monitor" -eq 1 ]; then
    arduino-cli monitor -p "$port" -c baudrate=115200
  fi
fi
