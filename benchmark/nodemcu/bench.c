/*
  Module "bench" for the NodeMCU firmware: runs the Lua benchmark from C, like lua.c and esp8266/bench_lua,
  but inside the real NodeMCU Lua. It runs once while the firmware starts (luaopen_bench), so nothing has to be
  uploaded; bench.run() runs it again from the console. The output goes to the UART with dbg_printf.
  The cases are those of bench_cases.h, like all other benchmarks.
*/
#include "module.h"
#include "lauxlib.h"
#include "platform.h"
#include <stdint.h>
#include <string.h>
#include "user_interface.h"
#include "bench_cases.h"

#define BENCH_ITER   2000   /* runs per case, a multiple of 100 */
#define BENCH_ROUNDS 3      /* the first round is cold, take the last one */

static int bench_once(lua_State *L) {
  dbg_printf("\nLua on NodeMCU, %d MHz, %d runs per case, free heap %d\n",
             (int)system_get_cpu_freq(), BENCH_ITER, (int)system_get_free_heap_size());
  dbg_printf("case\tload us\tus/run\theap B\n");
  for(unsigned i=0;i<BENCH_NR_CASES;i++) {
    const struct bench_case_t *bc = &bench_cases[i];
    lua_gc(L, LUA_GCCOLLECT, 0);
    int m0 = lua_gc(L, LUA_GCCOUNT, 0) * 1024 + lua_gc(L, LUA_GCCOUNTB, 0);
    uint32_t t0 = system_get_time();
    if(luaL_loadstring(L, bc->lua) != 0 || lua_pcall(L, 0, 0, 0) != 0) {
      dbg_printf("%s: %s\n", bc->name, lua_tostring(L, -1));
      lua_pop(L, 1);
      continue;
    }
    uint32_t t1 = system_get_time();
    int m1 = lua_gc(L, LUA_GCCOUNT, 0) * 1024 + lua_gc(L, LUA_GCCOUNTB, 0);

    lua_getglobal(L, "setup");
    lua_pcall(L, 0, 0, 0);
    for(int k=0;k<20;k++) { lua_getglobal(L, "run"); lua_pcall(L, 0, 0, 0); }
    uint32_t total = 0;
    for(int blk=0;blk<BENCH_ITER/100;blk++) {
      system_soft_wdt_feed();
      uint32_t r0 = system_get_time();
      for(int k=0;k<100;k++) {
        lua_getglobal(L, "run");
        if(lua_pcall(L, 0, 0, 0) != 0) { dbg_printf("run failed: %s\n", lua_tostring(L, -1)); return 0; }
      }
      total += system_get_time() - r0;
    }
    /* the ROM printf has no field widths and no floating point: tabs and tenths of microseconds */
    uint32_t tenths = (uint32_t)(((uint64_t)total * 10) / BENCH_ITER);
    dbg_printf("%s\t%u\t%u.%u\t%d\n", bc->name, (unsigned)(t1 - t0), (unsigned)(tenths / 10), (unsigned)(tenths % 10), m1 - m0);
  }
  return 0;
}

static int bench_run(lua_State *L) {
  for(int r=0;r<BENCH_ROUNDS;r++) {
    bench_once(L);
  }
  return 0;
}

LROT_BEGIN(bench, NULL, 0)
  LROT_FUNCENTRY( run, bench_run )
LROT_END(bench, NULL, 0)

/* Runs while the firmware starts: no upload and no console needed */
static int luaopen_bench(lua_State *L) {
  bench_run(L);
  return 0;
}

NODEMCU_MODULE(BENCH, "bench", bench, luaopen_bench);
