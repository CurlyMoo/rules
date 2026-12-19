#!/bin/sh
# usage: sync.sh [<unpacked lua-5.1.5 directory>]
#
# Copies this library and bench_cases.h into the sketch folder bench_rules, and with a Lua directory also the Lua 5.1.5
# sources (base, string and math libraries only) into bench_lua. The log output of the library goes to the serial
# port while loading, which would be part of the load time: it is muted for the benchmark.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root="$here/../.."

d="$here/bench_rules"
rm -rf "$d/src"
mkdir -p "$d/src"
cp -r "$root/src/rules" "$root/src/common" "$d/src/"
find "$d/src" -name CMakeLists.txt -delete
cp "$root/benchmark/bench_cases.h" "$d/"
sed -i 's/^  Serial.println(msg);/  if(!bench_quiet) Serial.println(msg);/; s/^void _logprintln(/extern volatile unsigned char bench_quiet;\nvoid _logprintln(/' "$d/src/common/log.cpp"
grep -q bench_quiet "$d/src/common/log.cpp" || { echo "log.cpp changed, update sync.sh"; exit 1; }
echo "synced bench_rules"

if [ -n "$1" ]; then
  S="$1/src"
  d="$here/bench_lua"
  rm -rf "$d/src"
  mkdir -p "$d/src/lua"
  for f in lapi lcode ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate lstring ltable ltm lundump lvm lzio lauxlib lbaselib lmathlib lstrlib; do
    cp "$S/$f.c" "$d/src/lua/"
  done
  cp "$S"/*.h "$d/src/lua/"
  cp "$root/benchmark/bench_cases.h" "$d/"
  echo "synced bench_lua"
fi
