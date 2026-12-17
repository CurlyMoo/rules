/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#ifndef _RULE_FUNCTION_H_
#define _RULE_FUNCTION_H_

#include "rules.h" /* rewrite */

struct rule_function_t {
  const char *name;
  int8_t (*callback)(void);
} __attribute__((packed));

/*
 * A call is made of an object and a method: "Object.method(...)". The
 * functions without an object ("max(...)") are the methods of object 0.
 *
 * - rule_functions[] are the methods of object 0.
 * - rule_objects[] are the objects 1 and up, so the first entry is object 1.
 *
 * There can be 255 objects next to object 0, and every object has at most 255
 * methods.
 */
struct rule_object_t {
  const char *name;
  struct rule_function_t *methods;
  uint16_t nrmethods;
} __attribute__((packed));

extern struct rule_function_t rule_functions[];
extern uint16_t nr_rule_functions;
extern struct rule_object_t rule_objects[];
extern uint16_t nr_rule_objects;

#endif
