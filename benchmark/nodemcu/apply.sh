#!/bin/sh
# usage: apply.sh <nodemcu-firmware checkout>
# Adds the module "bench" (bench.c and bench_cases.h) to the firmware and enables it in user_modules.h.
set -e
F="$1"; here=$(cd "$(dirname "$0")" && pwd)
[ -f "$F/app/include/user_modules.h" ] || { echo "not a nodemcu-firmware checkout: $F"; exit 1; }
cp "$here/bench.c" "$F/app/modules/bench.c"
cp "$here/../bench_cases.h" "$F/app/modules/bench_cases.h"
grep -q "LUA_USE_MODULES_BENCH" "$F/app/include/user_modules.h" || \
  sed -i 's|^#define LUA_USE_MODULES_NODE$|#define LUA_USE_MODULES_BENCH\n#define LUA_USE_MODULES_NODE|' "$F/app/include/user_modules.h"
grep -n "MODULES_BENCH" "$F/app/include/user_modules.h"
