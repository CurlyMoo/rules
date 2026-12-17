/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#ifdef ESP8266
  #pragma GCC diagnostic warning "-fpermissive"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>
#include <sys/time.h>
#include <libgen.h>
#include <assert.h>
#include <math.h>

#include "rules.h"
#include "function.h"

#include "functions/max.h"
#include "functions/min.h"
#include "functions/coalesce.h"
#include "functions/round.h"
#include "functions/ceil.h"
#include "functions/floor.h"
#include "functions/concat.h"
#include "functions/print.h"
#include "functions/split.h"

struct rule_function_t rule_functions[] = {
  { "max", rule_function_max_callback },
  { "min", rule_function_min_callback },
  { "coalesce", rule_function_coalesce_callback },
  { "round", rule_function_round_callback },
  { "floor", rule_function_floor_callback },
  { "ceil", rule_function_ceil_callback },
  { "concat", rule_function_concat_callback },
  { "print", rule_function_print_callback },
  { "split", rule_function_split_callback }
};

uint16_t nr_rule_functions = sizeof(rule_functions)/sizeof(rule_functions[0]);

#ifndef RULES_TEST_OBJECTS
/*
 * The objects of the host. The functions above are object 0, so the first
 * entry here is object 1. For example:
 *
 *   static struct rule_function_t mqtt_methods[] = {
 *     { "publish", mqtt_publish_callback },
 *     { "subscribe", mqtt_subscribe_callback }
 *   };
 *   struct rule_object_t rule_objects[] = {
 *     { "MQTT", mqtt_methods, sizeof(mqtt_methods)/sizeof(mqtt_methods[0]) }
 *   };
 *
 * The rule "MQTT.publish('topic', 'payload');" calls the first method.
 */
struct rule_object_t rule_objects[] = {
  { NULL, NULL, 0 }
};

uint16_t nr_rule_objects = 0;
#else
/*
 * Objects for the tests: the edges of the tables. "Test" has a few methods,
 * "Big" has 255 methods, and there are 255 objects.
 */
#define TEST_NR_OBJECTS 255
#define TEST_NR_METHODS 255

static struct rule_function_t test_methods[] = {
  { "max", rule_function_max_callback },
  { "min", rule_function_min_callback },
  { "concat", rule_function_concat_callback },
  { "split", rule_function_split_callback }
};

static struct rule_function_t big_methods[TEST_NR_METHODS];
static char big_names[TEST_NR_METHODS][5];
static char dummy_names[TEST_NR_OBJECTS][5];
static struct rule_function_t last_methods[] = {
  { "max", rule_function_max_callback }
};

struct rule_object_t rule_objects[TEST_NR_OBJECTS];
uint16_t nr_rule_objects = TEST_NR_OBJECTS;

/*
 * Method "m<n>" of "Big" is max, min or concat, depending on n, so that a call
 * that ends up in the wrong method gives a different result.
 */
__attribute__((constructor)) static void test_objects_init(void) {
  int8_t (*cb[3])(void) = { rule_function_max_callback, rule_function_min_callback, rule_function_concat_callback };
  for(int i=0;i<TEST_NR_METHODS;i++) {
    snprintf(big_names[i], sizeof(big_names[i]), "m%d", i);
    big_methods[i].name = big_names[i];
    big_methods[i].callback = cb[i%3];
  }
  for(int i=0;i<TEST_NR_OBJECTS;i++) {
    snprintf(dummy_names[i], sizeof(dummy_names[i]), "x%d", i+1);
    rule_objects[i].name = dummy_names[i];
    rule_objects[i].methods = NULL;
    rule_objects[i].nrmethods = 0;
  }
  rule_objects[0].name = "Test";
  rule_objects[0].methods = test_methods;
  rule_objects[0].nrmethods = sizeof(test_methods)/sizeof(test_methods[0]);
  rule_objects[1].name = "Big";
  rule_objects[1].methods = big_methods;
  rule_objects[1].nrmethods = TEST_NR_METHODS;
  rule_objects[TEST_NR_OBJECTS-1].name = "Last";
  rule_objects[TEST_NR_OBJECTS-1].methods = last_methods;
  rule_objects[TEST_NR_OBJECTS-1].nrmethods = sizeof(last_methods)/sizeof(last_methods[0]);
}
#endif
