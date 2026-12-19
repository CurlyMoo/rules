/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

/*
  Host benchmark of this library: per case the time to load a rule (parse, bytecode and the validation run), the
  time to run it, and its memory. See benchmark/README.md.

  usage: bench_rules [<iterations> [<case number, 1 ...>]]
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <malloc.h>

#include "src/rules/rules.h"
#include "src/rules/function.h"
#include "src/common/strnicmp.h"
#include "src/common/mem.h"
#include "src/rules/stack.h"

#include "bench_cases.h"

struct rule_options_t rule_options;

/* The variables of the host: a small table, filled before a rule is loaded */
#define NVARS 8
struct var_t { char name[8]; int type; double n; char *s; };
static struct var_t vars[NVARS];
static int nvars = 0;

static struct var_t *var_find(const char *name, int create) {
  for(int i=0;i<nvars;i++) {
    if(strcmp(vars[i].name, name) == 0) {
      return &vars[i];
    }
  }
  if(!create || nvars == NVARS) {
    return NULL;
  }
  snprintf(vars[nvars].name, sizeof(vars[nvars].name), "%s", name);
  vars[nvars].type = VNULL;
  return &vars[nvars++];
}

static int8_t is_variable(char *text, uint16_t size) {
  (void)size;
  uint16_t i = 1;
  if(text[0] == '$') {
    while(isalpha(text[i])) {
      i++;
    }
    return i;
  }
  return -1;
}

static int8_t is_event(char *text, uint16_t size) {
  return (size == 3 && strnicmp(text, "foo", 3) == 0) ? 0 : -1;
}

static int8_t vm_value_set(struct rules_t *obj) {
  (void)obj;
  struct var_t *v = var_find(rules_tostring(-2), 1);
  if(v == NULL) {
    return -1;
  }
  free(v->s);
  v->s = NULL;
  switch(rules_type(-1)) {
    case VINTEGER: v->type = VINTEGER; v->n = rules_tointeger(-1); break;
    case VFLOAT: v->type = VFLOAT; v->n = rules_tofloat(-1); break;
    case VCHAR: v->type = VCHAR; v->s = strdup(rules_tostring(-1)); break;
    default: v->type = VNULL; break;
  }
  return 0;
}

static int8_t vm_value_get(struct rules_t *obj) {
  (void)obj;
  struct var_t *v = var_find(rules_tostring(-1), 0);
  if(v == NULL) {
    rules_pushnil();
    return 0;
  }
  switch(v->type) {
    case VINTEGER: rules_pushinteger((int)v->n); break;
    case VFLOAT: rules_pushfloat((float)v->n); break;
    case VCHAR: rules_pushstring(v->s); break;
    default: rules_pushnil(); break;
  }
  return 0;
}

static struct rules_t **rules = NULL;
static uint8_t nrrules = 0;

static int8_t event_cb(struct rules_t *obj, char *name) {
  int8_t nr = rule_by_name(rules, nrrules, name);
  if(nr == -1) {
    return -1;
  }
  rules[nr]->ctx.ret = obj;
  obj->ctx.go = rules[nr];
  return 1;
}

static double now_ns(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e9 + t.tv_nsec;
}

static unsigned char mem[16384];

int main(int argc, char **argv) {
  long iter = argc > 1 ? atol(argv[1]) : 200000;
  int only = argc > 2 ? atoi(argv[2]) : 0;

  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  printf("%-14s %9s %9s %8s %8s %9s\n", "case", "load us", "ns/run", "bytecode", "heap", "malloc B");
  for(unsigned c=0;c<BENCH_NR_CASES;c++) {
    if(only != 0 && (int)c != only-1) {
      continue;
    }
    const struct bench_case_t *bc = &bench_cases[c];

    for(int i=0;i<nvars;i++) {
      free(vars[i].s);
    }
    memset(vars, 0, sizeof(vars));
    nvars = 0;
    for(const struct bench_var_t *v = bc->vars; v->name != NULL; v++) {
      struct var_t *x = var_find(v->name, 1);
      x->type = v->type == BENCH_INT ? VINTEGER : VFLOAT;
      x->n = v->value;
    }

    size_t len = strlen(bc->rule);
    memset(mem, 0, sizeof(mem));
    struct pbuf mempool, input;
    memset(&mempool, 0, sizeof(mempool));
    memset(&input, 0, sizeof(input));
    mempool.payload = mem;
    mempool.len = 0;
    mempool.tot_len = sizeof(mem);
    uint16_t txtoffset = alignedbuffer(sizeof(mem)-len-5);
    memcpy(&mem[txtoffset], bc->rule, len);
    input.payload = &mem[txtoffset];
    input.len = txtoffset;
    input.tot_len = len;
    rules = NULL;
    nrrules = 0;

    /* The library prints statistics while loading, which is not part of the load time */
    fflush(stdout);
    int saved = dup(1), devnull = open("/dev/null", O_WRONLY);
    dup2(devnull, 1);
    close(devnull);

    struct mallinfo2 m0 = mallinfo2();
    double t0 = now_ns();
    int8_t ret = 0;
    while((ret = rule_initialize(&input, &rules, &nrrules, &mempool, NULL)) == 0) {
      input.payload = &mem[input.len];
    }
    double t1 = now_ns();
    struct mallinfo2 m1 = mallinfo2();

    fflush(stdout);
    dup2(saved, 1);
    close(saved);

    if(ret < 0 || nrrules == 0) {
      printf("%-14s load failed (%d)\n", bc->name, ret);
      continue;
    }

    /* The last rule is the one that does the work, for the event case it calls the event of the first */
    struct rules_t *last = rules[nrrules-1];
    for(long i=0;i<1000;i++) {
      rule_run(last, 0);
    }
    double r0 = now_ns();
    for(long i=0;i<iter;i++) {
      if(rule_run(last, 0) < 0) {
        printf("run failed\n");
        return 1;
      }
    }
    double r1 = now_ns();
    printf("%-14s %9.1f %9.0f %8d %8d %9ld\n", bc->name, (t1-t0)/1e3, (r1-r0)/iter,
           (int)last->bc.nrbytes, (int)last->heap->nrbytes, (long)(m1.uordblks - m0.uordblks));
  }
  return 0;
}
