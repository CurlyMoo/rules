/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

/*
  Host benchmark of Lua 5.1 with the same cases as rules.cpp. It is built against a Lua 5.1.5 source tree that is
  not part of this library: see benchmark/README.md.

  usage: bench_lua [<iterations>]
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include "bench_cases.h"

static size_t used = 0;

/* An allocator that counts, to see what a case costs in memory */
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

static double now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e9 + t.tv_nsec;
}

int main(int argc, char **argv) {
  long iter = argc > 1 ? atol(argv[1]) : 200000;

  lua_State *L = lua_newstate(counting_alloc, NULL);
  luaL_openlibs(L);

  printf("%-14s %9s %9s %9s\n", "case", "load us", "ns/run", "heap B");
  for(unsigned i=0;i<BENCH_NR_CASES;i++) {
    const struct bench_case_t *bc = &bench_cases[i];

    lua_gc(L, LUA_GCCOLLECT, 0);
    size_t m0 = used;
    double t0 = now_ns();
    if(luaL_loadstring(L, bc->lua) != 0 || lua_pcall(L, 0, 0, 0) != 0) {
      printf("%s: %s\n", bc->name, lua_tostring(L, -1));
      return 1;
    }
    double t1 = now_ns();
    size_t m1 = used;

    lua_getglobal(L, "setup");
    lua_pcall(L, 0, 0, 0);
    for(long k=0;k<1000;k++) {
      lua_getglobal(L, "run");
      lua_pcall(L, 0, 0, 0);
    }
    double r0 = now_ns();
    for(long k=0;k<iter;k++) {
      lua_getglobal(L, "run");
      if(lua_pcall(L, 0, 0, 0) != 0) {
        printf("run failed: %s\n", lua_tostring(L, -1));
        return 1;
      }
    }
    double r1 = now_ns();
    printf("%-14s %9.1f %9.0f %9ld\n", bc->name, (t1 - t0) / 1e3, (r1 - r0) / iter, (long)(m1 - m0));
  }
  lua_close(L);
  return 0;
}
