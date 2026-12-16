/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#if defined(ESP8266) || defined(ESP32)
  #include <Arduino.h>
#endif

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <assert.h>
#include <math.h>

#include "src/common/mem.h"
#include "src/common/strnicmp.h"
#include "src/common/uint32float.h"
#include "src/rules/rounding.h"
#include "src/rules/rules.h"
#include "src/rules/stack.h"

#if defined(ESP8266) || defined(ESP32)
  #include <Arduino.h>
#endif

#if defined(ESP32)
/*LCOV_EXCL_START*/
static uint8_t mmu_set_uint8(void *ptr, uint8_t src) { *(uint8_t *)ptr = src; return src; }
static uint8_t mmu_get_uint8(void *ptr) { return *(uint8_t *)ptr; }
static uint16_t mmu_set_uint16(void *ptr, uint16_t src) { *(uint16_t *)ptr = src; return src; }
static uint16_t mmu_get_uint16(void *ptr) { return (*(uint16_t *)ptr); }
/*LCOV_EXCL_STOP*/
#endif

#define OUTPUT_SIZE 512

#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  #define getval(a) \
    (((void *)(&a) >= (void *)MMU_SEC_HEAP) ? \
      (sizeof(a) == 1) ? mmu_get_uint8((uint8_t *)&a) : \
        (sizeof(a) == 2) ? mmu_get_uint16((uint16_t *)&a) : a : a)

  #define setval(a, b) \
    (((void *)&a >= (void *)MMU_SEC_HEAP) ? \
      (sizeof(a) == 1) ? mmu_set_uint8((uint8_t *)&a, b) : \
        (sizeof(a) == 2) ? mmu_set_uint16((uint16_t *)&a, b) : a = b : a = b)
#else
  #define getval(a) a
  #define setval(a, b) a = b
#endif

static struct rules_t **rules = NULL;
static uint8_t nrrules = 0;
static char out[OUTPUT_SIZE];

#if !defined(ESP8266) && !defined(ESP32)
struct serial_t Serial;
#endif
#ifndef ESP8266
void *MMU_SEC_HEAP = NULL;
#endif

struct rule_options_t rule_options;

typedef struct rule_timer_t {
#ifdef ESP8266
  uint32_t first;
  uint32_t second;
#else
  struct timespec first;
  struct timespec second;
#endif
} __attribute__((aligned(4))) rule_timer_t;

#ifdef DEBUG
static struct rule_timer_t timestamp;
#endif

#ifndef PROGMEM
#define PROGMEM
#endif

/*
 * On the host there is no separate flash address space,
 * so the _P accessors map to their regular counterparts.
 */
#ifndef ESP8266
  #ifndef strlen_P
    #define strlen_P(a) strlen(a)
  #endif
  #ifndef strcmp_P
    #define strcmp_P(a, b) strcmp(a, b)
  #endif
  #ifndef strncpy_P
    #define strncpy_P(a, b, n) strncpy(a, b, n)
  #endif
  #ifndef pgm_read_byte
    #define pgm_read_byte(a) (*(const uint8_t *)(a))
  #endif
#endif


typedef struct array_t {
  const char *key;
  union {
    int i;
    float f;
    void *n;
    const char *s;
  } val;
  uint8_t type;
  uint8_t owned;
} array_t;

typedef struct varstack_t {
  struct array_t *array;
  uint16_t nr;
} varstack_t;

#define RULES_TEST_STRING_127 "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
#define RULES_TEST_STRING_128 "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
#define RULES_TEST_STRING_255 RULES_TEST_STRING_127 RULES_TEST_STRING_128

struct unittest_t {
  const char *rule;
  struct {
    const char *output;
    uint16_t bytes;
  } validate[3];
  struct {
    const char *output;
    uint16_t bytes;
  } run[3];
  int8_t dofail;
};

/*
 * The tests are generated from tests.txt by gen_tests.py. The strings are
 * PROGMEM arrays, read them with the _P functions.
 */
#include "tests.h"

static int8_t is_variable(char *text, uint16_t size) {
  uint16_t i = 1;

  if(size == 7 && strncmp(text, "foo#bar", 7) == 0) {
    return 7;
  } else if(text[0] == '$' || text[0] == '@') {
    while(isalpha(text[i])) {
      i++;
    }
    return i;
  }
  return -1;
}

static int8_t is_event(char *text, uint16_t size) {
  if(size == 3 &&
    (strnicmp(text, "foo", 3) == 0 || strnicmp(text, "bar", 3) == 0)) {
    return 0;
  } else if(size == 4 &&
    (strnicmp(text, "sub1", 4) == 0 || strnicmp(text, "sub2", 4) == 0)) {
    return 0;
  }
  return -1;
}

/*
 * A string is either a reference counted string of the rules library, or a copy
 * made by rule_done_cb that is owned by this table and never was referenced.
 */
static void array_release_string(struct array_t *array) {
  if(array->type == VCHAR && array->val.s != NULL) {
    if(array->owned == 1) {
      free((void *)array->val.s);
    } else {
      rules_unref(array->val.s);
    }
  }
  array->owned = 0;
}

static int8_t vm_value_set(struct rules_t *obj) {
  struct varstack_t *table = (struct varstack_t *)obj->userdata;
  uint16_t x = 0;
  uint8_t type = 0;

  if(rules_gettop() < 2) {
    return -1;
  }
  type = rules_type(-1);

  if(rules_type(-2) != VCHAR ||
    (type != VINTEGER && type != VFLOAT && type != VNULL && type != VCHAR)) {
    return -1;
  }

  const char *key = rules_tostring(-2);

  if(table == NULL) {
    if((table = (struct varstack_t *)MALLOC(sizeof(struct varstack_t))) == NULL) {
      OUT_OF_MEMORY
    }
    memset(table, 0, sizeof(struct varstack_t));
    obj->userdata = table;
  }

  struct array_t *array = NULL;
  for(x=0;x<table->nr;x++) {
    if(strcmp(table->array[x].key, key) == 0) {
      array = &table->array[x];
      break;
    }
  }

  if(array == NULL) {
    if((table->array = (struct array_t *)REALLOC(table->array, sizeof(struct array_t)*(table->nr+1))) == NULL) {
      OUT_OF_MEMORY
    }
    array = &table->array[table->nr];
    memset(array, 0, sizeof(struct array_t));
    table->nr++;
    rules_ref(key);
  }

  array->key = key;

  switch(type) {
    case VINTEGER: {
      array_release_string(array);
      array->val.i = rules_tointeger(-1);
      array->type = VINTEGER;

#ifdef DEBUG
      printf("%s %s = %d\n", __FUNCTION__, array->key, array->val.i);
#endif
    } break;
    case VFLOAT: {
      array_release_string(array);
      array->val.f = rules_tofloat(-1);
      array->type = VFLOAT;

#ifdef DEBUG
      printf("%s %s = %g\n", __FUNCTION__, array->key, (double)array->val.f);
#endif
    } break;
    case VCHAR: {
      array_release_string(array);

      array->val.s = rules_tostring(-1);
      array->type = VCHAR;
      rules_ref(array->val.s);
      if(array->val.s != NULL && strcmp(key, "$cp") == 0) {
        /*
         * A host that passes a copy of the string instead of the pointer it got
         * from rules_tostring(): found by content, the net effect is nothing.
         */
        char *copy = (char *)MALLOC(strlen(array->val.s)+1);
        strcpy(copy, array->val.s);
        rules_ref(copy);
        rules_unref(copy);
        FREE(copy);
      }

#ifdef DEBUG
      printf("%s %s = %s\n", __FUNCTION__, array->key, array->val.s);
#endif
    } break;
    case VNULL: {
      array_release_string(array);
      array->val.n = NULL;
      array->type = VNULL;

#ifdef DEBUG
      printf("%s %s = NULL\n", __FUNCTION__, array->key);
#endif
    } break;
  }

  return 0;
}


static int8_t vm_value_get(struct rules_t *obj) {
  struct varstack_t *table = (struct varstack_t *)obj->userdata;
  int16_t x = 0;

  if(rules_gettop() < 1) {
    return -1;
  }
  if(rules_type(-1) != VCHAR) {
    return -1;
  }

  const char *key = rules_tostring(-1);

  /* A host that has no value for a name and returns without pushing one. */
  if(strcmp(key, "$nopush") == 0) {
    return 0;
  }

  if(table == NULL) {
    if(strcmp(key, "$a") == 0) {
      rules_pushinteger(1);
    } else if(strcmp(key, "$b") == 0) {
      rules_pushinteger(2);
    } else if(strcmp(key, "$c") == 0) {
      rules_pushinteger(3);
    } else if(strcmp(key, "foo#bar") == 0) {
      rules_pushinteger(3);
    } else if(strcmp(key, "$d") == 0) {
      rules_pushinteger(0);
    } else {
      rules_pushnil();

#ifdef DEBUG
      printf("%s %s = NULL\n", __FUNCTION__, key);
#endif
    }
  } else {
    struct array_t *array = NULL;
    for(x=0;x<table->nr;x++) {
      if(strcmp(table->array[x].key, key) == 0) {
        array = &table->array[x];
        break;
      }
    }
    if(array == NULL) {
      rules_pushnil();
    } else {
      switch(array->type) {
        case VINTEGER: {
          rules_pushinteger(array->val.i);

#ifdef DEBUG
          printf("%s %s = %d\n", __FUNCTION__, array->key, array->val.i);
#endif
        } break;
        case VFLOAT: {
          rules_pushfloat(array->val.f);

#ifdef DEBUG
          printf("%s %s = %g\n", __FUNCTION__, array->key, (double)array->val.f);
#endif
        } break;
        case VCHAR: {
          rules_pushstring((char *)array->val.s);

#ifdef DEBUG
          printf("%s %s = %s\n", __FUNCTION__, array->key, array->val.s);
#endif
        } break;
        case VNULL: {
          rules_pushnil();

#ifdef DEBUG
          printf("%s %s = NULL\n", __FUNCTION__, array->key);
#endif
        } break;
      }
    }
  }

  return 0;
}

static int8_t event_cb(struct rules_t *obj, char *name) {
  int8_t nr = rule_by_name(rules, nrrules, name);
  if(nr == -1) {
    return -1;
  }

  obj->ctx.go = rules[nr];

  return 1;
}

/*
 * Release builds have no assert() on the sizes the parser predicted. Every
 * region of a rule has to be filled within the size that was reserved for it,
 * otherwise the parser wrote into the memory behind it (the next region of the
 * pool or the text of the next rule) without any error.
 */
static void check_rule_bounds(struct rules_t *rule, struct pbuf *mem) {
  if(rule == NULL) {
    return;
  }
  /*
   * bufsize of the heap is a high water mark, not the reserved size. The
   * rule that was loaded last ends where the used part of the mempool ends,
   * which is also where its heap has to end (the shared stack is placed behind it).
   */
  int heap_overrun = 0;
  if(rule->heap != NULL && mem != NULL) {
    unsigned char *start = (unsigned char *)mem->payload;
    unsigned char *heap_end = rule->heap->buffer + getval(rule->heap->nrbytes);
    if(rule->heap->buffer >= start && rule->heap->buffer < start + mem->tot_len) {
      heap_overrun = (heap_end > start + mem->len);
    }
  }
  if(getval(rule->bc.nrbytes) > getval(rule->bc.bufsize) || heap_overrun) {
    fprintf(stderr, "rule #%d overran its memory: bytecode %d/%d, heap used %d%s\n", getval(rule->nr),
      getval(rule->bc.nrbytes), getval(rule->bc.bufsize),
      (rule->heap != NULL) ? getval(rule->heap->nrbytes) : 0, heap_overrun ? " (behind the reserved heap)" : "");
    exit(-1);
  }
}

/*
 * The free part of the mempool is pre-filled with a canary. The shared VM stack
 * lives behind the used part of the pool and may only grow up to its (limited)
 * high water mark. Anything written beyond that, below the text of the rules
 * that was placed at the end of the pool, is silent corruption that no sanitizer sees,
 * because it all happens inside one allocation.
 */
#define POOL_CANARY 0xA5
#define POOL_CANARY32 0xA5A5A5A5UL

/*
 * On the ESP8266 the mempool can live in the second heap (IRAM), which only
 * allows 32 bit accesses unless the non32xfer handler is active. That is why
 * the pool is filled and checked per word, never per byte (so no memset and
 * no *p). A last, partly used word before textstart is not checked.
 */
static void fill_pool_canary(unsigned char *pool, uint16_t len) {
  uint32_t *p = (uint32_t *)pool;
  uint16_t i = 0;
  for(i=0;i<len/4;i++) {
    p[i] = POOL_CANARY32;
  }
}

static void check_pool_canary(unsigned char *pool, struct pbuf *mem, uint16_t textstart, unsigned char **hw) {
  struct rule_stack_t *st = (struct rule_stack_t *)&pool[mem->len];
  unsigned char *end = (unsigned char *)st->buffer + getval(st->bufsize);
  unsigned char *limit = &pool[textstart];
  if(end > *hw) {
    *hw = end;
  }
  /* Whole words after the high water mark, a partly used word is skipped */
  uint32_t *p = (uint32_t *)(((uintptr_t)*hw + 3) & ~(uintptr_t)3);
  for(;(unsigned char *)(p+1)<=limit;p++) {
    if(*p != POOL_CANARY32) {
      /*LCOV_EXCL_START*/
#ifdef ESP8266
      Serial.printf("mempool corrupted at offset %d: stack high water mark ends at %d, the rule text starts at %d\n",
        (int)((unsigned char *)p-pool), (int)(*hw-pool), (int)(limit-pool));
#else
      fprintf(stderr, "mempool corrupted at offset %d: stack high water mark ends at %d, the rule text starts at %d\n",
        (int)((unsigned char *)p-pool), (int)(*hw-pool), (int)(limit-pool));
#endif
      exit(-1);
      /*LCOV_EXCL_STOP*/
    }
  }
}

#ifndef ESP8266
static uint8_t test_reentrant_guard = 0;
static uint8_t test_reentrant_pending = 1;
static int8_t test_reentrant_result = 0;
#endif

static void rule_done_cb(struct rules_t *obj) {
  struct varstack_t *table = (struct varstack_t *)obj->userdata;
  int16_t x = 0;

  struct array_t *array = NULL;

  if(table != NULL) {
    for(x=0;x<table->nr;x++) {
      array = &table->array[x];
      switch(array->type) {
        case VCHAR: {
          if(array->owned == 0 && array->val.s != NULL) {
            char *tmp = strdup(array->val.s);
            rules_unref(array->val.s);
            array->val.s = tmp;
            array->owned = 1;
          }
        } break;
      }
    }
  }
#ifndef ESP8266
  if(test_reentrant_guard) {
    test_reentrant_guard = 0;
    test_reentrant_result = rule_run(obj, 0);
  }
#endif
  return;
}

void run_test(int *i, unsigned char *mempool, uint16_t size) {

  if(*i == 0) {
#ifdef ESP8266
    Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
    Serial.printf("[ %-*s Running regular test %-*s ]\n", 22, " ", 23, " ");
    Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#else
    printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
    printf("[ %-*s Running regular test %-*s ]\n", 22, " ", 25, " ");
    printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#endif
  }

  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  struct unittest_t unittest;
  memset(&unittest, 0, sizeof(struct unittest_t));

  int nrtests = sizeof(unittests)/sizeof(struct unittest_t);
#ifdef ESP8266
  /*LCOV_EXCL_START*/
  if(*i >= nrtests) {
    delay(3);
    *i = 0;
  }
  /*LCOV_EXCL_STOP*/
#endif

#ifdef ESP8266
  memcpy_P(&unittest, &unittests[(*i)], sizeof(struct unittest_t));
#else
  memcpy(&unittest, &unittests[(*i)], sizeof(struct unittest_t));
#endif

  int len = strlen_P(unittest.rule), oldoffset = 0;
  int ret = 0;

  struct pbuf mem;
  struct pbuf input;
  memset(&mem, 0, sizeof(struct pbuf));
  memset(&input, 0, sizeof(struct pbuf));

  mem.payload = mempool;
  mem.len = 0;
  mem.tot_len = size;

  uint16_t y = 0;
  uint16_t txtoffset = alignedbuffer(size-len-5);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mempool >= (void *)MMU_SEC_HEAP) {
    for(y=0;y<len;y++) {
      mmu_set_uint8((void *)&(mempool[txtoffset+y]), (uint8_t)pgm_read_byte(&unittest.rule[y]));
    }
  } else {
#endif
    for(y=0;y<len;y++) {
      mempool[txtoffset+y] = (uint8_t)pgm_read_byte(&unittest.rule[y]);
    }
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif
  input.payload = &mempool[txtoffset];
  input.len = txtoffset;
  input.tot_len = len;

  unsigned char *cpytxt = (unsigned char *)MALLOC(len+1);
  if(cpytxt == NULL) {
    OUT_OF_MEMORY
  }
  memset(cpytxt, 0, len+1);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mempool >= (void *)MMU_SEC_HEAP) {
    for(uint16_t k=0;k<len;k++) {
      cpytxt[k] = mmu_get_uint8(&((unsigned char *)input.payload)[k]);
    }
  } else {
#endif
    memcpy(cpytxt, input.payload, len);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif
  oldoffset = txtoffset;

  fill_pool_canary(mempool, txtoffset);
  unsigned char *canary_hw = mempool;

  while((ret = rule_initialize(&input, &rules, &nrrules, &mem, NULL)) == 0) {
    check_rule_bounds(rules[nrrules-1], &mem);
    uint16_t size = getval(input.len) - oldoffset;
    uint8_t rule_nr = getval(rules[nrrules-1]->nr);

    if(size > 49) {
      size = MIN(size, 45);
      printf("Rule %.2d.%d / %.2d: [ %.*s ... %-*s ]\n", (*i)+1, getval(rules[nrrules-1]->nr), nrtests, size, cpytxt, 46-size, " ");
    } else {
      size = MIN(size, 50);
      printf("Rule %.2d.%d / %.2d: [ %.*s %-*s ]\n", (*i)+1, getval(rules[nrrules-1]->nr), nrtests, size, cpytxt, 50-size, " ");
    }

    uint8_t x = 0, y = 0, z = 0;
    memset(&out, 0, 255);
    for(y=0;y<nrrules;y++) {
      struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
      if(table != NULL) {
        for(z=0;z<table->nr;z++) {
          struct array_t *array = &table->array[z];
          switch(array->type) {
            case VINTEGER: {
              x += snprintf(&out[x], 255-x, "[%d]%s = %d", y+1, array->key, array->val.i);
            } break;
            case VFLOAT: {
              x += snprintf(&out[x], 255-x, "[%d]%s = %g", y+1, array->key, (double)array->val.f);
            } break;
            case VCHAR: {
              x += snprintf(&out[x], 255-x, "[%d]%s = %s", y+1, array->key, array->val.s);
              array_release_string(array);
            } break;
            case VNULL: {
               x += snprintf(&out[x], 255-x, "[%d]%s = NULL", y+1, array->key);
            } break;
          }
        }
        FREE(table->array);
        FREE(table);
        rules[y]->userdata = NULL;
      }
    }

    if(unittest.dofail == 0 && unittest.validate[rule_nr-1].output != NULL && strcmp_P(out, unittest.validate[rule_nr-1].output) != 0) {
#ifdef ESP8266
      Serial.print("Expected: ");
      Serial.println((const __FlashStringHelper *)unittest.validate[rule_nr-1].output);
      Serial.print("Was: ");
      Serial.println(out);
      exit(-1);
#else
      /*LCOV_EXCL_START*/
      printf("Expected: %s\n", unittest.validate[rule_nr-1].output);
      printf("Was: %s\n", out);
      exit(-1);
      /*LCOV_EXCL_STOP*/
#endif
    }

#if !defined(ESP8266) && (defined(DEBUG) || defined(COVERALLS))
    /* Zero disables byte accounting for boundary tests with transient allocations. */
    /*LCOV_EXCL_START*/
    if(unittest.validate[rules[nrrules-1]->nr-1].bytes != 0 && (uint16_t)(rules[nrrules-1]->bc.nrbytes + (rules[nrrules-1]->heap->nrbytes) + rules_memused()) != unittest.validate[rules[nrrules-1]->nr-1].bytes) {
      printf("Expected: %d\n", unittest.validate[rules[nrrules-1]->nr-1].bytes);
      printf("Was: %d\n", rules[nrrules-1]->bc.nrbytes + (rules[nrrules-1]->heap->nrbytes) + rules_memused());

      exit(-1);
    }
    /*LCOV_EXCL_STOP*/
#endif

    for(x=0;x<5;x++) {
#if defined(DEBUG) && !defined(ESP8266)
      clock_gettime(CLOCK_MONOTONIC, &timestamp.first);
#endif
      if(rule_run(rules[nrrules-1], 0) == -1) {
        /*LCOV_EXCL_START*/
        exit(-1);
        /*LCOV_EXCL_STOP*/
      }
#if defined(DEBUG) && !defined(ESP8266)
      clock_gettime(CLOCK_MONOTONIC, &timestamp.second);

      printf("rule #%d was executed in %.6f seconds\n", rules[nrrules-1]->nr,
        ((double)timestamp.second.tv_sec + 1.0e-9*timestamp.second.tv_nsec) -
        ((double)timestamp.first.tv_sec + 1.0e-9*timestamp.first.tv_nsec));

      printf("bytecode is %d bytes\n", rules[nrrules-1]->bc.nrbytes + rules[nrrules-1]->heap->nrbytes);
#endif

#if !defined(ESP8266) && (defined(DEBUG) || defined(COVERALLS))
      /*LCOV_EXCL_START*/
      if(unittest.validate[rules[nrrules-1]->nr-1].bytes != 0 && (uint16_t)(rules[nrrules-1]->bc.nrbytes + (rules[nrrules-1]->heap->nrbytes) + rules_memused()) != unittest.validate[rules[nrrules-1]->nr-1].bytes) {
        printf("Expected: %d\n", unittest.validate[rules[nrrules-1]->nr-1].bytes);
        printf("Was: %d\n", rules[nrrules-1]->bc.nrbytes + (rules[nrrules-1]->heap->nrbytes) + rules_memused());

        exit(-1);
      }
      /*LCOV_EXCL_STOP*/
#endif

      uint8_t x = 0, y = 0, z = 0;
      memset(&out, 0, 255);
      for(y=0;y<nrrules;y++) {
        struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
        if(table != NULL) {
          for(z=0;z<table->nr;z++) {
            struct array_t *array = &table->array[z];
            switch(array->type) {
              case VINTEGER: {
                x += snprintf(&out[x], 255-x, "[%d]%s = %d", y+1, array->key, array->val.i);
              } break;
              case VFLOAT: {
                x += snprintf(&out[x], 255-x, "[%d]%s = %g", y+1, array->key, (double)array->val.f);
              } break;
              case VCHAR: {
                if(strcmp(array->key, "boundary") == 0 && strlen(array->val.s) != strlen(RULES_TEST_STRING_255)) {
                  printf("Expected string length: %lu\nWas: %lu\n", (unsigned long)strlen(RULES_TEST_STRING_255), (unsigned long)strlen(array->val.s));
                  exit(-1);
                }
                x += snprintf(&out[x], 255-x, "[%d]%s = %s", y+1, array->key, array->val.s);
                array_release_string(array);
              } break;
              case VNULL: {
                 x += snprintf(&out[x], 255-x, "[%d]%s = NULL", y+1, array->key);
              } break;
            }
          }
          FREE(table->array);
          FREE(table);
          rules[y]->userdata = NULL;
        }
      }


      if(unittest.dofail == 0 && unittest.run[rule_nr-1].output != NULL && strcmp_P(out, unittest.run[rule_nr-1].output) != 0) {
#ifdef ESP8266
        Serial.print("Expected: ");
        Serial.println((const __FlashStringHelper *)unittest.run[rule_nr-1].output);
        Serial.print("Was: ");
        Serial.println(out);
        exit(-1);
#else
        /*LCOV_EXCL_START*/
        printf("Expected: %s\n", unittest.run[rule_nr-1].output);
        printf("Was: %s\n", out);
        exit(-1);
        /*LCOV_EXCL_STOP*/
#endif
      }
      fflush(stdout);

    }

    check_pool_canary(mempool, &mem, txtoffset, &canary_hw);

    FREE(cpytxt);
    input.payload = &mempool[getval(input.len)];
    oldoffset = getval(input.len);
    len = getval(input.tot_len);

    if(len == 0) {
      break;
    }
    cpytxt = (unsigned char *)MALLOC(len+1);
    if(cpytxt == NULL) {
      OUT_OF_MEMORY
    }
    memset(cpytxt, 0, len+1);
    for(uint16_t k=0;k<len;k++) {
      cpytxt[k] = mmu_get_uint8(&((unsigned char *)input.payload)[k]);
    }
  }

  if(unittest.dofail != ret) {
    /*LCOV_EXCL_START*/
    printf("error %d\n", __LINE__);
    exit(-1);
    /*LCOV_EXCL_STOP*/
  }

  if(ret == -1) {
    char rule[51];
    int size = strlen_P(unittest.rule);
    memset(&rule, 0, sizeof(rule));
    strncpy_P(rule, unittest.rule, sizeof(rule)-1);
#ifdef ESP8266
    char str[OUTPUT_SIZE];
    /*LCOV_EXCL_START*/
    memset(&str, 0, OUTPUT_SIZE);
    if(size > 49) {
      size = MIN(size, 45);
      snprintf((char *)&str, OUTPUT_SIZE, "Rule %.2d.%d / %.2d: [ %.*s ... %-*s ]", (*i)+1, 1, nrtests, size, rule, 46-size, " ");
    } else {
      size = MIN(size, 50);
      snprintf((char *)&str, OUTPUT_SIZE, "Rule %.2d.%d / %.2d: [ %-*s %-*s ]", (*i)+1, 1, nrtests, size, rule, 50-size, " ");
    }
    Serial.println(str);
    /*LCOV_EXCL_STOP*/
#else
    if(size > 49) {
      size = MIN(size, 45);
      printf("Rule %.2d.%d / %.2d: [ %.*s ... %-*s ]\n", (*i)+1, 1, nrtests, size, rule, 46-size, " ");
    } else {
      size = MIN(size, 50);
      printf("Rule %.2d.%d / %.2d: [ %.*s %-*s ]\n", (*i)+1, 1, nrtests, size, rule, 50-size, " ");
    }
#endif
  }

  FREE(cpytxt);
  for(y=0;y<nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      rules[y]->userdata = NULL;
    }
  }
  rules_gc(&rules, &nrrules);
}

void check_rule_by_name(unsigned char *mempool, uint16_t size) {
#ifdef ESP8266
  Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
  Serial.printf("[ %-*s Retrieving rule id %-*s ]\n", 23, " ", 26, " ");
  Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#else
  printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
  printf("[ %-*s Retrieving rule id %-*s ]\n", 23, " ", 26, " ");
  printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#endif

  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  const char *rule = "on timer=1 then $a = 1; end on timer=11 then $a = 2; end";

  int len = strlen(rule);
  int ret = 0;

  struct pbuf mem;
  struct pbuf input;
  memset(&mem, 0, sizeof(struct pbuf));
  memset(&input, 0, sizeof(struct pbuf));

  mem.payload = mempool;
  mem.len = 0;
  mem.tot_len = size;

  uint8_t y = 0;
  uint16_t txtoffset = alignedbuffer(size-len-5);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mempool >= (void *)MMU_SEC_HEAP) {
    for(y=0;y<len;y++) {
      mmu_set_uint8((void *)&(mempool[txtoffset+y]), (uint8_t)rule[y]);
    }
  } else {
#endif
    for(y=0;y<len;y++) {
      mempool[txtoffset+y] = (uint8_t)rule[y];
    }
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif

  input.payload = &mempool[txtoffset];
  input.len = txtoffset;
  input.tot_len = len;

  unsigned char *cpytxt = (unsigned char *)MALLOC(len+1);
  if(cpytxt == NULL) {
    OUT_OF_MEMORY
  }
  memset(cpytxt, 0, len+1);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mempool >= (void *)MMU_SEC_HEAP) {
    for(uint16_t k=0;k<len;k++) {
      cpytxt[k] = mmu_get_uint8(&((unsigned char *)input.payload)[k]);
    }
  } else {
#endif
    memcpy(cpytxt, input.payload, len);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif

  while((ret = rule_initialize(&input, &rules, &nrrules, &mem, NULL)) == 0) {
    check_rule_bounds(rules[nrrules-1], &mem);
    FREE(cpytxt);
    input.payload = &mempool[getval(input.len)];
    len = getval(input.tot_len);

    if(len == 0) {
      break;
    }
    cpytxt = (unsigned char *)MALLOC(len+1);
    if(cpytxt == NULL) {
      OUT_OF_MEMORY
    }
    memset(cpytxt, 0, len+1);
    for(uint16_t k=0;k<len;k++) {
      cpytxt[k] = mmu_get_uint8(&((unsigned char *)input.payload)[k]);
    }
  }

  uint8_t a = rule_by_name(rules, nrrules, (char *)"timer=1");
  uint8_t b = rule_by_name(rules, nrrules, (char *)"timer=11");
  if(a != 0 || b != 1) {
    /*LCOV_EXCL_START*/
    exit(-1);
    /*LCOV_EXCL_STOP*/
  }

  FREE(cpytxt);
  for(y=0;y<nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      rules[y]->userdata = NULL;
    }
  }
  rules_gc(&rules, &nrrules);
}

void check_rule_by_id(unsigned char *mempool, uint16_t size) {
  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

#ifdef ESP8266
  Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
  Serial.printf("[ %-*s Retrieving rule name %-*s ]\n", 23, " ", 24, " ");
  Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#else
  printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
  printf("[ %-*s Retrieving rule name %-*s ]\n", 23, " ", 24, " ");
  printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#endif

  const char *rule = "on foo then $a = 1; end";

  int len = strlen(rule);
  int ret = 0;

  struct pbuf mem;
  struct pbuf input;
  memset(&mem, 0, sizeof(struct pbuf));
  memset(&input, 0, sizeof(struct pbuf));

  mem.payload = mempool;
  mem.len = 0;
  mem.tot_len = size;

  uint8_t y = 0;
  uint16_t txtoffset = alignedbuffer(size-len-5);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mempool >= (void *)MMU_SEC_HEAP) {
    /*LCOV_EXCL_START*/
    for(y=0;y<len;y++) {
      mmu_set_uint8((void *)&(mempool[txtoffset+y]), (uint8_t)rule[y]);
    }
    /*LCOV_EXCL_STOP*/
  } else {
#endif
    for(y=0;y<len;y++) {
      mempool[txtoffset+y] = (uint8_t)rule[y];
    }
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif

  input.payload = &mempool[txtoffset];
  input.len = txtoffset;
  input.tot_len = len;

  unsigned char *cpytxt = (unsigned char *)MALLOC(len+1);
  if(cpytxt == NULL) {
    OUT_OF_MEMORY
  }
  memset(cpytxt, 0, len+1);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mempool >= (void *)MMU_SEC_HEAP) {
    /*LCOV_EXCL_START*/
    for(uint16_t k=0;k<len;k++) {
      cpytxt[k] = mmu_get_uint8(&((unsigned char *)input.payload)[k]);
    }
    /*LCOV_EXCL_STOP*/
  } else {
#endif
    memcpy(cpytxt, input.payload, len);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif

  while((ret = rule_initialize(&input, &rules, &nrrules, &mem, NULL)) == 0);
  assert(ret == 1);

  const char *cpy = rule_by_nr(rules, nrrules, 0);
  if(strcmp(cpy, "foo") != 0) {
    /*LCOV_EXCL_START*/
    exit(-1);
    /*LCOV_EXCL_STOP*/
  }

  for(y=0;y<nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      rules[y]->userdata = NULL;
    }
  }

  FREE(cpytxt);
  rules_gc(&rules, &nrrules);
}

int8_t run_two_mempools(struct pbuf *mem) {
  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

#ifdef ESP8266
  Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
  Serial.printf("[ %-*s Running two mempools test %-*s ]\n", 20, " ", 22, " ");
  Serial.printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mem->payload >= (void *)MMU_SEC_HEAP) {
    Serial.printf("[ %-*s Mempool 1 in second heap %-*s ]\n", 20, " ", 23, " ");
  } else {
    Serial.printf("[ %-*s Mempool 1 in first heap %-*s ]\n", 20, " ", 24, " ");
#else
    Serial.printf("[ %-*s Mempool 1 in first heap %-*s ]\n", 20, " ", 24, " ");
#endif
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mem->next->payload >= (void *)MMU_SEC_HEAP) {
    Serial.printf("[ %-*s Mempool 2 in second heap %-*s ]\n", 20, " ", 23, " ");
  } else {
    Serial.printf("[ %-*s Mempool 2 in first heap %-*s ]\n", 20, " ", 24, " ");
#else
    Serial.printf("[ %-*s Mempool 2 in first heap %-*s ]\n", 20, " ", 24, " ");
#endif
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif
#else
  printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
  printf("[ %-*s Running two mempools test %-*s ]\n", 20, " ", 22, " ");
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mem->payload >= (void *)MMU_SEC_HEAP) {
    printf("[ %-*s Mempool 1 in second heap %-*s ]\n", 20, " ", 23, " ");
  } else {
    printf("[ %-*s Mempool 1 in first heap %-*s ]\n", 20, " ", 24, " ");
#else
    printf("[ %-*s Mempool 1 in first heap %-*s ]\n", 20, " ", 24, " ");
#endif
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mem->next->payload >= (void *)MMU_SEC_HEAP) {
    printf("[ %-*s Mempool 2 in second heap %-*s ]\n", 20, " ", 23, " ");
  } else {
    printf("[ %-*s Mempool 2 in first heap %-*s ]\n", 20, " ", 24, " ");
#else
    printf("[ %-*s Mempool 2 in first heap %-*s ]\n", 20, " ", 24, " ");
#endif
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif
  printf("[ %-*s                    %-*s ]\n", 24, " ", 25, " ");
#endif

  const char *rule = "on foo then if 1 == 1 then $a = 1; $b = 1.25; $c = 10; $d = 100; else $a = 1; end end on bar then $e = NULL; $f = max(1, 2); $g = 1 + 1.25; foo(); end";

  int len = strlen(rule);

  int ret = 0;
  struct pbuf input;
  memset(&input, 0, sizeof(struct pbuf));

  uint8_t y = 0;
  uint16_t txtoffset = alignedbuffer(mem->tot_len-len-5);

#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mem->payload >= (void *)MMU_SEC_HEAP) {
    for(y=0;y<len;y++) {
      mmu_set_uint8((void *)&(((unsigned char *)mem->payload)[txtoffset+y]), (uint8_t)rule[y]);
    }
  } else {
#endif
    for(y=0;y<len;y++) {
      ((unsigned char *)mem->payload)[txtoffset+y] = (uint8_t)rule[y];
    }
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif

  input.payload = &((unsigned char *)mem->payload)[txtoffset];
  input.len = txtoffset;
  input.tot_len = len;

  unsigned char *cpytxt = (unsigned char *)MALLOC(len+1);
  if(cpytxt == NULL) {
    OUT_OF_MEMORY
  }
  memset(cpytxt, 0, len+1);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  if((void *)mem->payload >= (void *)MMU_SEC_HEAP) {
    for(uint16_t k=0;k<len;k++) {
      cpytxt[k] = mmu_get_uint8(&((unsigned char *)input.payload)[k]);
    }
  } else {
#endif
    memcpy(cpytxt, input.payload, len);
#if (!defined(NON32XFER_HANDLER) && defined(MMU_SEC_HEAP)) || defined(COVERALLS)
  }
#endif

  while((ret = rule_initialize(&input, &rules, &nrrules, mem, NULL)) == 0) {
    check_rule_bounds(rules[nrrules-1], mem);
    check_rule_bounds(rules[nrrules-1], mem->next);
    input.payload = &((unsigned char *)mem->payload)[input.len];
  }

  if(ret == 1 && nrrules == 2) {
    const char *cpy = rule_by_nr(rules, nrrules, 0);
    if(strcmp(cpy, "foo") != 0) {
      /*LCOV_EXCL_START*/
      exit(-1);
      /*LCOV_EXCL_STOP*/
    }
  }

  {
    int size = strlen(rule);
#ifdef ESP8266
    char str[OUTPUT_SIZE];
    /*LCOV_EXCL_START*/
    memset(&str, 0, OUTPUT_SIZE);
    if(size > 49) {
      size = MIN(size, 45);
      snprintf((char *)&str, OUTPUT_SIZE, "Rule %.2d.%d / %.2d: [ %.*s ... %-*s ]", 0, 1, 0, size, rule, 46-size, " ");
    } else {
      size = MIN(size, 50);
      snprintf((char *)&str, OUTPUT_SIZE, "Rule %.2d.%d / %.2d: [ %-*s %-*s ]", 0, 1, 0, size, rule, 50-size, " ");
    }
    Serial.println(str);
    /*LCOV_EXCL_STOP*/
#else
    if(size > 49) {
      size = MIN(size, 45);
      printf("Rule %.2d.%d / %.2d: [ %.*s ... %-*s ]\n", 0, 1, 0, size, rule, 46-size, " ");
    } else {
      size = MIN(size, 50);
      printf("Rule %.2d.%d / %.2d: [ %.*s %-*s ]\n", 0, 1, 0, size, rule, 50-size, " ");
    }
#endif
  }

  if(ret == 1) {
#if defined(DEBUG) && !defined(ESP8266)
    clock_gettime(CLOCK_MONOTONIC, &timestamp.first);
#endif

#ifndef ESP8266
    if(test_reentrant_pending) {
      test_reentrant_pending = 0;
      test_reentrant_guard = 1;
      test_reentrant_result = 0;
    }
#endif
    ret = rule_run(rules[nrrules-1], 0);
#ifndef ESP8266
    if(test_reentrant_result != -1) {
      fprintf(stderr, "re-entrant rule_run was not rejected (result=%d)\n", test_reentrant_result);
      exit(-1);
    }
#endif

#if defined(DEBUG) && !defined(ESP8266)
  clock_gettime(CLOCK_MONOTONIC, &timestamp.second);

  printf("rule #%d was executed in %.6f seconds\n", 0,
    ((double)timestamp.second.tv_sec + 1.0e-9*timestamp.second.tv_nsec) -
    ((double)timestamp.first.tv_sec + 1.0e-9*timestamp.first.tv_nsec));
#endif
  }

  for(y=0;y<nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      rules[y]->userdata = NULL;
    }
  }

  FREE(cpytxt);
  rules_gc(&rules, &nrrules);

  return ret;
}

#if !defined(ESP8266) && !defined(ESP32)
/*
 * The VM stack grows in the free part of the mempool. A valid rule with many
 * function arguments used to overwrite the text of the rules behind it
 * (silently dropping them) or write past the end of the pool. The pool is
 * allocated with its exact size so AddressSanitizer reports a write behind it.
 */
static void test_stack_limit(const char *rule, uint16_t poolsize, int8_t expect_first, uint8_t expect_nr) {
  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  int len = strlen(rule);
  unsigned char *pool = (unsigned char *)MALLOC(poolsize);
  if(pool == NULL) {
    OUT_OF_MEMORY
  }
  memset(pool, 0, poolsize);
  MMU_SEC_HEAP = &pool[poolsize-1];

  struct pbuf mem, input;
  memset(&mem, 0, sizeof(struct pbuf));
  memset(&input, 0, sizeof(struct pbuf));
  mem.payload = pool;
  mem.len = 0;
  mem.tot_len = poolsize;

  uint16_t txtoffset = alignedbuffer(poolsize-len-5);
  memcpy(&pool[txtoffset], rule, len);
  input.payload = &pool[txtoffset];
  input.len = txtoffset;
  input.tot_len = len;

  int ret = 0, first = 99;
  while((ret = rule_initialize(&input, &rules, &nrrules, &mem, NULL)) == 0) {
    check_rule_bounds(rules[nrrules-1], &mem);
    input.payload = &pool[getval(input.len)];
  }
  /* ret is 1 when all rules are loaded, -1 when one of them failed */
  first = ret;

  for(uint8_t y=0;y<nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      rules[y]->userdata = NULL;
    }
  }
  uint8_t nr = nrrules;
  rules_gc(&rules, &nrrules);
  FREE(pool);

  if(first != expect_first || nr != expect_nr) {
    fprintf(stderr, "stack limit test failed: ret=%d (expected %d) rules=%d (expected %d)\n", first, expect_first, nr, expect_nr);
    exit(-1);
  }
}

/*
 * A rule with the text at the end of a pool of every size. The bytecode, the
 * heap and the headers of the heap and the stack are written in front of that
 * text before it is parsed. A rule that does not fit has to be refused, in
 * stead of overwriting its own text or the end of the pool. The pool is exactly
 * as large as its size, so a sanitizer sees a write behind it.
 */
static void free_test_rules(struct rules_t ***rules, uint8_t *nrrules);

static void test_pool_scan(const char *rule, uint16_t maxsize, int valid) {
  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  int len = strlen(rule);
  uint16_t poolsize = 0, refused = 0, accepted = 0, ref_bc = 0, ref_heap = 0;
  /* The largest pool comes first and is the reference of the rule that was created */
  for(poolsize=maxsize;poolsize>=len+6;poolsize--) {
    unsigned char *pool = (unsigned char *)MALLOC(poolsize);
    if(pool == NULL) {
      OUT_OF_MEMORY
    }
    memset(pool, 0, poolsize);
    MMU_SEC_HEAP = &pool[poolsize-1];

    struct pbuf mem, input;
    memset(&mem, 0, sizeof(struct pbuf));
    memset(&input, 0, sizeof(struct pbuf));
    mem.payload = pool;
    mem.len = 0;
    mem.tot_len = poolsize;

    uint16_t txtoffset = alignedbuffer(poolsize-len-5);
    memcpy(&pool[txtoffset], rule, len);
    input.payload = &pool[txtoffset];
    input.len = txtoffset;
    input.tot_len = len;

    int ret = 0;
    while((ret = rule_initialize(&input, &rules, &nrrules, &mem, NULL)) == 0) {
      check_rule_bounds(rules[nrrules-1], &mem);
      input.payload = &pool[getval(input.len)];
    }
    if(ret == 1) {
      /* The rule is the same as the one of the largest pool, whatever the room left */
      if(nrrules != 1 ||
         (accepted > 0 && (getval(rules[0]->bc.nrbytes) != ref_bc || getval(rules[0]->heap->nrbytes) != ref_heap))) {
        fprintf(stderr, "pool scan test failed: the rule of a pool of %d bytes is not the rule of the largest pool\n", poolsize);
        exit(-1);
      }
      ref_bc = getval(rules[0]->bc.nrbytes);
      ref_heap = getval(rules[0]->heap->nrbytes);
      accepted++;
    } else {
      refused++;
    }
    free_test_rules(&rules, &nrrules);
    FREE(pool);
  }
  if(refused == 0 || (valid == 1 && accepted == 0) || (valid == 0 && accepted > 0)) {
    fprintf(stderr, "pool scan test failed: %d refused, %d accepted\n", refused, accepted);
    exit(-1);
  }
}

static int test_varstack_rollback_edge_case(void) {
  struct rules_t **test_rules = NULL;
  uint8_t test_nrrules = 0;
  unsigned char pool[MEMPOOL_SIZE];
  struct pbuf mem;
  memset(pool, 0, sizeof(pool));
  memset(&mem, 0, sizeof(mem));
  mem.payload = pool;
  mem.tot_len = sizeof(pool);

  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  char good[] = "if 1 == 1 then $baselineprobe = 1; end";
  struct pbuf input;
  memset(&input, 0, sizeof(input));
  input.payload = good;
  input.tot_len = strlen(good);
  if(rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL) != 0) {
    fprintf(stderr, "rollback edge test: baseline rule failed\n");

    int y = 0;
    for(y=0;y<test_nrrules;y++) {
      struct varstack_t *table = (struct varstack_t *)test_rules[y]->userdata;
      if(table != NULL) {
        FREE(table->array);
        FREE(table);
        test_rules[y]->userdata = NULL;
      }
    }

    rules_gc(&test_rules, &test_nrrules);
    return 1;
  }
  uint16_t before = rules_test_varstack_nrbytes();
  uint16_t pool_before = mem.len;

  /* A block that is too long is only refused when the end of the block is parsed */
  char bad[8192] = "if 1 == 1 then";
  for(int n = 0; n < 300; n++) {
    strcat(bad, " $rollbackprobe = 1;");
  }
  strcat(bad, " end");
  memset(&input, 0, sizeof(input));
  input.payload = bad;
  input.tot_len = strlen(bad);
  int8_t ret = rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL);
  uint16_t after = rules_test_varstack_nrbytes();
  uint16_t pool_after = mem.len;
  printf("rollback edge test: ret=%d varstack before=%u after=%u pool before=%u after=%u\n", ret, before, after, pool_before, pool_after);
  int failed = (ret != -1 || before != after || pool_before != pool_after);

  int y = 0;
  for(y=0;y<test_nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)test_rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      test_rules[y]->userdata = NULL;
    }
  }

  rules_gc(&test_rules, &test_nrrules);
  return failed;
}

extern int8_t rule_function_round_callback(void);
extern int8_t rule_function_ceil_callback(void);
extern int8_t rule_function_floor_callback(void);

static int check_callback_error_stack(int8_t (*callback)(void), uint8_t argc) {

  for(uint8_t i = 0; i < argc; i++) {
    rules_pushinteger((int32_t)i + 1);
  }

  int8_t ret = callback();
  uint8_t top = rules_gettop();

  printf("callback stack test: ret=%d top=%u\n", ret, top);

  while(rules_gettop() > 0) {
    rules_remove(1);
  }

  return (ret != -1 || top != 0);
}

static int test_callback_failure_stack(void) {
  struct rules_t **test_rules = NULL;
  uint8_t test_nrrules = 0;
  unsigned char pool[MEMPOOL_SIZE];
  struct pbuf mem;

  memset(pool, 0, sizeof(pool));
  memset(&mem, 0, sizeof(mem));
  mem.payload = pool;
  mem.tot_len = sizeof(pool);

  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  char source[] = "if 1 == 1 then $probe = 1; end";
  struct pbuf input;
  memset(&input, 0, sizeof(input));
  input.payload = source;
  input.tot_len = strlen(source);

  if(rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL) != 0) {
    fprintf(stderr, "callback stack test: rule init failed\n");
    int y = 0;
    for(y=0;y<test_nrrules;y++) {
      struct varstack_t *table = (struct varstack_t *)test_rules[y]->userdata;
      if(table != NULL) {
        FREE(table->array);
        FREE(table);
        test_rules[y]->userdata = NULL;
      }
    }
    rules_gc(&test_rules, &test_nrrules);
    return 1;
  }

  int failed = 0;
  failed |= check_callback_error_stack(rule_function_round_callback, 3);
  failed |= check_callback_error_stack(rule_function_ceil_callback, 2);
  failed |= check_callback_error_stack(rule_function_floor_callback, 2);

  int y = 0;
  for(y=0;y<test_nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)test_rules[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      test_rules[y]->userdata = NULL;
    }
  }
  rules_gc(&test_rules, &test_nrrules);
  return failed;
}

static void test_rounding_int_range(void) {
  assert(rules_round_result_fits_int((double)RULES_INTEGER_MIN));
  assert(rules_round_result_fits_int((double)RULES_INTEGER_MAX));
  assert(!rules_round_result_fits_int((double)RULES_INTEGER_MIN - 1.0));
  assert(!rules_round_result_fits_int((double)RULES_INTEGER_MAX + 1.0));
  assert(!rules_round_result_fits_int(INFINITY));
  assert(!rules_round_result_fits_int(-INFINITY));
  assert(!rules_round_result_fits_int(NAN));
}

static int test_ref_null(void) {
  /* No varstack allocated at this point, and a NULL string: must be a no-op */
  rules_ref(NULL);
  rules_unref(NULL);
  rules_ref("not tracked");
  rules_unref("not tracked");
  return 0;
}

static void free_test_rules(struct rules_t ***rules, uint8_t *nrrules) {
  int y = 0;
  for(y=0;y<*nrrules;y++) {
    struct varstack_t *table = (struct varstack_t *)(*rules)[y]->userdata;
    if(table != NULL) {
      FREE(table->array);
      FREE(table);
      (*rules)[y]->userdata = NULL;
    }
  }
  rules_gc(rules, nrrules);
}

/*
 * The memory pools of a ruleset are a chain, a pool that is too small is
 * skipped, and the accessors of the stack refuse a position that is not
 * there or a value of another type.
 */
static int test_api_edges(void) {
  struct rules_t **test_rules = NULL;
  uint8_t test_nrrules = 0;
  unsigned char pool[MEMPOOL_SIZE], pool2[MEMPOOL_SIZE], tiny[8];
  struct pbuf mem, mem2, small;

  memset(pool, 0, sizeof(pool));
  memset(tiny, 0, sizeof(tiny));
  memset(&mem, 0, sizeof(mem));
  memset(&small, 0, sizeof(small));
  memset(pool2, 0, sizeof(pool2));
  memset(&mem2, 0, sizeof(mem2));
  mem2.payload = pool2;
  mem2.tot_len = sizeof(pool2);
  mem.payload = pool;
  mem.tot_len = sizeof(pool);
  small.payload = tiny;
  small.tot_len = sizeof(tiny);

  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  /* strnicmp refuses a missing string and compares nothing for a length of 0 */
  if(strnicmp(NULL, "a", 1) != -1 || strnicmp("a", NULL, 1) != -1 ||
     strnicmp("a", "b", 0) != 0 || strnicmp("abc", "ABD", 2) != 0 ||
     strnicmp("abc", "ABD", 3) >= 0 || strnicmp("a", "A", 5) != 0) {
    return __LINE__;
  }

  char source[] = "on foo then $probe = 1; end";
  struct pbuf input;
  memset(&input, 0, sizeof(input));
  input.payload = source;
  input.tot_len = strlen(source);

  /*
   * No pool is large enough. The rule must lie outside of the pool, a rule
   * that lies in a pool makes that pool being skipped for another reason.
   */
  static char outside[] = "on foo then $probe = 1; end";
  input.payload = outside;
  if(rule_initialize(&input, &test_rules, &test_nrrules, &small, NULL) != -1) {
    return __LINE__;
  }
  free_test_rules(&test_rules, &test_nrrules);
  input.payload = source;

  /*
   * The stack lives in what is left of the pool behind the rule. A pool that
   * only just holds the rule leaves less room than the stack needs at least,
   * so the stack gets what is left. Which size of the pool that is differs
   * per platform, so try them all.
   */
  {
    uint16_t sz = 0, refused = 0, accepted = 0;
    for(sz=1;sz<MEMPOOL_SIZE;sz++) {
      memset(pool, 0, sizeof(pool));
      memcpy(outside, "on foo then $probe = 1; end", 28);
      memset(&mem, 0, sizeof(mem));
      mem.payload = pool;
      mem.tot_len = sz;
      input.payload = outside;
      input.tot_len = strlen(outside);
      if(rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL) == 0) {
        accepted++;
      } else {
        refused++;
      }
      free_test_rules(&test_rules, &test_nrrules);
    }
    if(refused == 0 || accepted == 0) {
      return __LINE__;
    }
    memset(&mem, 0, sizeof(mem));
    mem.payload = pool;
    mem.tot_len = sizeof(pool);
    memset(pool, 0, sizeof(pool));
    memcpy(outside, "on foo then $probe = 1; end", 28);
    input.payload = source;
    input.tot_len = strlen(source);
  }

  /* Input that holds no rule */
  input.tot_len = 0;
  if(rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL) != 1) {
    return __LINE__;
  }
  input.tot_len = strlen(source);
  source[0] = 0;
  if(rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL) != 1) {
    return __LINE__;
  }
  source[0] = 'o';

  /* The first pool is too small, the second one is used */
  small.next = &mem;
  input.payload = outside;
  if(rule_initialize(&input, &test_rules, &test_nrrules, &small, NULL) != 0) {
    return __LINE__;
  }
  if(test_nrrules != 1 || rule_by_nr(test_rules, test_nrrules, 0) == NULL ||
     strcmp(rule_by_nr(test_rules, test_nrrules, 0), "foo") != 0 ||
     rule_by_nr(test_rules, test_nrrules, 1) != NULL) {
    return __LINE__;
  }

  free_test_rules(&test_rules, &test_nrrules);

  /* The input lies in a pool that has no room for the rule next to it */
  memcpy(&pool[64], "on foo then $probe = 1; end", 28);
  input.tot_len = 27;
  input.payload = &pool[64];
  input.len = 0;
  mem.next = &mem2;
  if(rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL) != 0) {
    return __LINE__;
  }
  if(test_nrrules != 1) {
    return __LINE__;
  }

  /* A position that is not on the stack, and a value of another type */
  rules_ref("not a string of a rule");
  rules_unref("not a string of a rule");
  if(rules_type(0) != 0 || rules_tostring(0) != NULL ||
     rules_tointeger(0) != 0 || rules_tofloat(0) != 0) {
    return __LINE__;
  }
  rules_pushinteger(5);
  rules_pushfloat(1.5f);
  if(rules_tostring(1) != NULL || rules_tointeger(2) != 0 || rules_tofloat(1) != 0) {
    return __LINE__;
  }
  rules_pushstring((char *)"abc");
  if(rules_type(3) != VCHAR || rules_tointeger(3) != 0 || rules_tofloat(3) != 0 ||
     strcmp(rules_tostring(3), "abc") != 0) {
    return __LINE__;
  }
  while(rules_gettop() > 0) {
    rules_remove(1);
  }

  /* A position that is not on the stack has no type */
  if(rules_type(-1) != 0 || rules_type(-3) != 0) {
    return __LINE__;
  }

  /*
   * A string that does not fit on a full stack is not referenced by anything.
   * The next string recycles its entry and has to free that string first.
   */
  for(int k=0;k<20000;k++) {
    rules_pushinteger(k);
  }
  rules_pushstring((char *)"does not fit");
  rules_pushstring((char *)"recycles it");
  while(rules_gettop() > 0) {
    rules_remove(1);
  }

  free_test_rules(&test_rules, &test_nrrules);
  return 0;
}

/*
 * The library takes any name the host accepts as an event, but a name that
 * holds a control character can not be stored in the bytecode.
 */
static int8_t is_event_control_character(char *text, uint16_t size) {
  if(size == 3 && text[0] == 'e' && text[1] == 1 && text[2] == 'v') {
    return 0;
  }
  return -1;
}

static int test_invalid_event_name(void) {
  struct rules_t **test_rules = NULL;
  uint8_t test_nrrules = 0;
  unsigned char pool[MEMPOOL_SIZE];
  struct pbuf mem, input;
  char source[] = "on foo then e\1v; end";

  memset(pool, 0, sizeof(pool));
  memset(&mem, 0, sizeof(mem));
  memset(&input, 0, sizeof(input));
  mem.payload = pool;
  mem.tot_len = sizeof(pool);
  input.payload = source;
  input.tot_len = strlen(source);

  memset(&rule_options, 0, sizeof(struct rule_options_t));
  rule_options.is_variable_cb = is_variable;
  rule_options.is_event_cb = is_event_control_character;
  rule_options.done_cb = rule_done_cb;
  rule_options.vm_value_set = vm_value_set;
  rule_options.vm_value_get = vm_value_get;
  rule_options.event_cb = event_cb;

  int ret = rule_initialize(&input, &test_rules, &test_nrrules, &mem, NULL);
  free_test_rules(&test_rules, &test_nrrules);
  return ret == -1 ? 0 : __LINE__;
}

int main(void) {
  test_rounding_int_range();
  int nrtests = sizeof(unittests)/sizeof(unittests[0]), i = 0;

  unsigned char *mempool = (unsigned char *)MALLOC(MEMPOOL_SIZE*2);
  if(mempool == NULL) {
    /*LCOV_EXCL_START*/
    fprintf(stderr, "OUT_OF_MEMORY\n");
    assert(1 == 0);
    exit(-1);
    /*LCOV_EXCL_STOP*/
  }
  MMU_SEC_HEAP = &mempool[MEMPOOL_SIZE];

  for(i=0;i<nrtests;i++) {
    memset(mempool, 0, MEMPOOL_SIZE*2);
    run_test(&i, &mempool[MEMPOOL_SIZE], MEMPOOL_SIZE);
  }
  FREE(mempool);

  mempool = (unsigned char *)MALLOC(MEMPOOL_SIZE*2);
  if(mempool == NULL) {
    /*LCOV_EXCL_START*/
    fprintf(stderr, "OUT_OF_MEMORY\n");
    assert(1 == 0);
    exit(-1);
    /*LCOV_EXCL_STOP*/
  }
  MMU_SEC_HEAP = &mempool[MEMPOOL_SIZE];

  for(i=0;i<nrtests;i++) {
    memset(mempool, 0, MEMPOOL_SIZE*2);
    run_test(&i, &mempool[0], MEMPOOL_SIZE);
  }

  {
    /* 60 arguments need 244 bytes of stack, the second rule must survive or the first must fail loudly */
    const char *many = "if 1 == 1 then $a = max(1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 1, 2, 3, 4, 5, 6); end on foo then $b = 7; end";
    char rule[512];
    snprintf(rule, sizeof(rule), "%s", many);
    /* Enough room: both rules are loaded */
    test_stack_limit(rule, 2000, 1, 2);
    /* Not enough room for the stack: the first rule fails with an error, nothing is written outside the pool */
    test_stack_limit(rule, 900, -1, 1);
    /* Rules without and with variables, the text at the end of a pool of every size */
    test_pool_scan("if max(1) ^ 1 ^ 1128.1 ^ min(1 + 2) then $a = 1; end", 400, 1);
    test_pool_scan("if 1 == 1 then $a = 1; end", 400, 1);
    /* A syntax error is refused in every pool, it does not read its own overwritten text */
    test_pool_scan("if max(1) ^ 1 ^ 1128.1- ^ min(1 + 2) then end", 400, 0);
  }

  memset(mempool, 0, MEMPOOL_SIZE*2);
  check_rule_by_id(&mempool[0], MEMPOOL_SIZE);

  memset(mempool, 0, MEMPOOL_SIZE*2);
  check_rule_by_name(&mempool[0], MEMPOOL_SIZE);

  FREE(mempool);

  {
    uint8_t nrtests = 6;
    struct {
      uint16_t size[2];
      uint16_t used[2];
      uint8_t loc[2];
      int8_t ret;
    } tests[nrtests] = {
      { { 750, 500 }, { 340, 0 }, {1, 0}, 0 },
      { { 300, 300 }, { 144, 196 }, {0, 1}, 0 },
      { { 300, 300 }, { 144, 196 }, {1, 0}, 0 },
      { { 300, 300 }, { 144, 196 }, {1, 1}, 0 },
      { { 300, 300 }, { 144, 196 }, {0, 0}, 0 },
      { { 175, 175 }, { 0, 164 }, {0, 0}, -1 }
    };

    for(uint8_t i=0;i<nrtests;i++) {
      struct pbuf mem;
      struct pbuf mem1;
      memset(&mem, 0, sizeof(struct pbuf));
      memset(&mem1, 0, sizeof(struct pbuf));

      unsigned char *mempool = (unsigned char *)MALLOC(1000*5);
      if(mempool == NULL) {
        /*LCOV_EXCL_START*/
        fprintf(stderr, "OUT_OF_MEMORY\n");
        assert(1 == 0);
        exit(-1);
        /*LCOV_EXCL_STOP*/
      }
      memset(mempool, 0, 1000*5);

      MMU_SEC_HEAP = &mempool[2000];

      if(tests[i].loc[0] == 1) {
        mem.payload = &mempool[3000];
      } else {
        mem.payload = &mempool[0];
      }

      mem.len = 0;
      mem.tot_len = tests[i].size[0];

      if(tests[i].loc[1] == 1) {
        mem1.payload = &mempool[2000];
      } else {
        mem1.payload = &mempool[1000];
      }

      mem1.len = 0;
      mem1.tot_len = tests[i].size[1];

      mem.next = &mem1;

      int8_t ret = run_two_mempools(&mem);

      if(ret != tests[i].ret || (ret == 0 && (mem.len != tests[i].used[0] || mem1.len != tests[i].used[1]))) {
        /*LCOV_EXCL_START*/
        fprintf(stderr, "error\n");
        assert(1 == 0);
        exit(-1);
        /*LCOV_EXCL_STOP*/
      }
      FREE(mempool);
    }
  }

  /* Run the varstack rollback regression after the regular suite. */
  if(test_varstack_rollback_edge_case() != 0) {
    fprintf(stderr, "FAIL: varstack rollback edge case\n");
    return 1;
  }

  if(test_callback_failure_stack() != 0) {
    fprintf(stderr, "FAIL: callback stack invariant\n");
    return 1;
  }

  if(test_ref_null() != 0) {
    fprintf(stderr, "FAIL: rules_ref / rules_unref with NULL\n");
    return 1;
  }

  int api = test_api_edges();
  if(api != 0) {
    fprintf(stderr, "FAIL: pool chain and stack accessors (line %d)\n", api);
    return 1;
  }

  int name = test_invalid_event_name();
  if(name != 0) {
    fprintf(stderr, "FAIL: event name with a control character (line %d)\n", name);
    return 1;
  }

  printf("All test done\n");
  return 0;
}
#endif