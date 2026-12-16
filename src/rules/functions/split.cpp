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

#include "../../common/log.h"
#include "../../common/mem.h"
#include "../function.h"
#include "../rules.h"

/* The number of values split() gives at most: the last one holds the rest of the string */
#define RULE_SPLIT_MAX 8

/*
 * split(string, separator) leaves the parts of the string on the stack, for
 * "$a, $b, $c = split('1,2,3', ',');". Both arguments should be a string
 * and the separator may not be empty, otherwise the result is NULL.
 */
int8_t rule_function_split_callback(void) {
  uint8_t nr = rules_gettop();

  if(nr != 2 || rules_type(1) != VCHAR || rules_type(2) != VCHAR) {
    logprintf_P(F("ERROR: split needs a string and a separator"));
    while(nr > 0) {
      rules_remove(nr--);
    }
    rules_pushnil();
    return 0;
  }

  size_t len = strlen(rules_tostring(1));
  size_t seplen = strlen(rules_tostring(2));
  if(seplen == 0) {
    logprintf_P(F("ERROR: split needs a separator"));
    while(nr > 0) {
      rules_remove(nr--);
    }
    rules_pushnil();
    return 0;
  }

  /* The arguments are removed from the stack, so work on a copy */
  char *copy = (char *)MALLOC(len+seplen+2);
  /* LCOV_EXCL_START*/
  if(copy == NULL) {
    OUT_OF_MEMORY
  }
  /* LCOV_EXCL_STOP*/
  memcpy(copy, rules_tostring(1), len+1);
  char *sep = copy+len+1;
  memcpy(sep, rules_tostring(2), seplen+1);

  while(nr > 0) {
    rules_remove(nr--);
  }

  char *part = copy;
  uint8_t parts = 0;
  while(1) {
    char *found = NULL;
    if(parts < RULE_SPLIT_MAX-1) {
      found = strstr(part, sep);
    }
    if(found != NULL) {
      *found = 0;
    }
    rules_pushstring(part);
    parts++;
    if(found == NULL) {
      break;
    }
    part = found+seplen;
  }

  FREE(copy);
  return 0;
}
