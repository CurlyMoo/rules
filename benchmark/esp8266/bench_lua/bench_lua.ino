/*
  Benchmark of stock Lua 5.1.5 on an ESP8266, with the cases of bench_cases.h, built with the same toolchain as
  bench_rules. See benchmark/README.md. Run benchmark/esp8266/sync.sh <lua-5.1.5 directory> first.
  This is plain Lua 5.1.5 (numbers are double), not NodeMCU, which is a modified Lua 5.1: see benchmark/nodemcu.
*/
#include <Arduino.h>
extern "C" {
#include "src/lua/lua.h"
#include "src/lua/lauxlib.h"
#include "src/lua/lualib.h"
}
#include "bench_cases.h"

#ifndef ITER
#define ITER 2000
#endif

static size_t used = 0;

static void *counting_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
  (void)ud;
  if(nsize == 0) {
    used -= ptr != NULL ? osize : 0;
    free(ptr);
    return NULL;
  }
  used += nsize - (ptr != NULL ? osize : 0);
  return realloc(ptr, nsize);
}

static void open_lib(lua_State *L, const char *name, lua_CFunction f) {
  lua_pushcfunction(L, f);
  lua_pushstring(L, name);
  lua_call(L, 1, 0);
}

static void bench(void) {
  Serial.printf("\nLua 5.1.5, %d MHz, %d runs per case\n", (int)ESP.getCpuFreqMHz(), ITER);
  Serial.printf("%-14s %9s %9s %9s\n", "case", "load us", "us/run", "heap B");
  lua_State *L = lua_newstate(counting_alloc, NULL);
  if(L == NULL) {
    Serial.println("out of memory");
    return;
  }
  open_lib(L, "", luaopen_base);
  open_lib(L, LUA_STRLIBNAME, luaopen_string);
  open_lib(L, LUA_MATHLIBNAME, luaopen_math);

  for(unsigned i=0;i<BENCH_NR_CASES;i++) {
    const struct bench_case_t *bc = &bench_cases[i];

    ESP.wdtFeed();
    lua_gc(L, LUA_GCCOLLECT, 0);
    size_t m0 = used;
    uint32_t t0 = micros();
    if(luaL_loadstring(L, bc->lua) != 0 || lua_pcall(L, 0, 0, 0) != 0) {
      Serial.printf("%s: %s\n", bc->name, lua_tostring(L, -1));
      lua_pop(L, 1);
      continue;
    }
    uint32_t t1 = micros();
    size_t m1 = used;

    lua_getglobal(L, "setup");
    lua_pcall(L, 0, 0, 0);
    for(int k=0;k<20;k++) {
      lua_getglobal(L, "run");
      lua_pcall(L, 0, 0, 0);
    }
    uint32_t total = 0;
    for(int blk=0;blk<ITER/100;blk++) {
      ESP.wdtFeed();
      uint32_t r0 = micros();
      for(int k=0;k<100;k++) {
        lua_getglobal(L, "run");
        if(lua_pcall(L, 0, 0, 0) != 0) {
          Serial.println("run failed");
          return;
        }
      }
      total += micros() - r0;
    }
    Serial.printf("%-14s %9u %9.1f %9u\n", bc->name, (unsigned)(t1-t0), (double)total/ITER, (unsigned)(m1-m0));
  }
  lua_close(L);
}

void setup() {
  Serial.begin(115200);
}

void loop() {
  delay(3000);
  bench();
  delay(7000);
}
