/*
  Benchmark of this library on an ESP8266, with the cases of bench_cases.h. See benchmark/README.md.
  Run benchmark/esp8266/sync.sh first, it copies the library and bench_cases.h into this folder.
  The result goes to the serial port (115200 baud) every 10 seconds, the first table is cold.
*/
#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

#include "src/rules/rules.h"
#include "src/rules/function.h"
#include "src/common/strnicmp.h"
#include "src/common/mem.h"
#include "src/rules/stack.h"
#include "bench_cases.h"

#ifndef ITER
#define ITER 2000
#endif

struct rule_options_t rule_options;
volatile unsigned char bench_quiet = 1; /* used by src/common/log.cpp, set by sync.sh */

#define NVARS 8
struct var_t { char name[8]; int type; float n; char s[24]; };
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
  struct var_t *v = var_find(rules_tostring(-2), 1);
  if(v == NULL) {
    return -1;
  }
  switch(rules_type(-1)) {
    case VINTEGER: v->type = VINTEGER; v->n = rules_tointeger(-1); break;
    case VFLOAT: v->type = VFLOAT; v->n = rules_tofloat(-1); break;
    case VCHAR: v->type = VCHAR; snprintf(v->s, sizeof(v->s), "%s", rules_tostring(-1)); break;
    default: v->type = VNULL; break;
  }
  return 0;
}

static int8_t vm_value_get(struct rules_t *obj) {
  struct var_t *v = var_find(rules_tostring(-1), 0);
  if(v == NULL) {
    rules_pushnil();
    return 0;
  }
  switch(v->type) {
    case VINTEGER: rules_pushinteger((int)v->n); break;
    case VFLOAT: rules_pushfloat(v->n); break;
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

static unsigned char mem[4096];

static void bench(void) {
  Serial.printf("\nrules library, %d MHz, %d runs per case\n", (int)ESP.getCpuFreqMHz(), ITER);
  Serial.printf("%-14s %9s %9s %8s %8s %9s\n", "case", "load us", "us/run", "bytecode", "heap", "malloc B");
  for(unsigned c=0;c<BENCH_NR_CASES;c++) {
    const struct bench_case_t *bc = &bench_cases[c];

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

    ESP.wdtFeed();
    uint32_t f0 = ESP.getFreeHeap();
    uint32_t t0 = micros();
    int8_t ret = 0;
    while((ret = rule_initialize(&input, &rules, &nrrules, &mempool, NULL)) == 0) {
      input.payload = &mem[input.len];
      yield();
    }
    uint32_t t1 = micros();
    uint32_t f1 = ESP.getFreeHeap();
    if(ret < 0 || nrrules == 0) {
      Serial.printf("%-14s load failed (%d)\n", bc->name, ret);
      continue;
    }

    struct rules_t *last = rules[nrrules-1];
    for(int i=0;i<20;i++) {
      rule_run(last, 0);
    }
    /* In blocks of 100, so the watchdog is fed outside the measured time */
    uint32_t total = 0;
    for(int blk=0;blk<ITER/100;blk++) {
      ESP.wdtFeed();
      uint32_t r0 = micros();
      for(int i=0;i<100;i++) {
        if(rule_run(last, 0) < 0) {
          Serial.println("run failed");
          return;
        }
      }
      total += micros() - r0;
    }
    Serial.printf("%-14s %9u %9.1f %8d %8d %9d\n", bc->name, (unsigned)(t1-t0), (double)total/ITER,
                  (int)last->bc.nrbytes, (int)last->heap->nrbytes, (int)(f0-f1));
  }
}

void setup() {
  Serial.begin(115200);
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;
}

void loop() {
  delay(3000);
  bench();
  delay(7000);
}
