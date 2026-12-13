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
#include <math.h>

#include "../../common/uint32float.h"
#include "../../common/log.h"
#include "../../common/mem.h"
#include "../function.h"
#include "../rules.h"

int8_t rule_function_concat_callback(void) {
  size_t len = 0, offset = 0;
  uint8_t nr = rules_gettop();
  uint16_t y = 0;

  uint8_t invalid_length = 0;
  for(y=1;y<=nr && invalid_length == 0;y++) {
    size_t add = 0;
    switch(rules_type(y)) {
      case VNULL: {
        add = strlen("NULL");
      } break;
      case VINTEGER: {
        int needed = snprintf(NULL, 0, "%d", rules_tointeger(y));
        /* LCOV_EXCL_START*/
        if(needed < 0) {
          invalid_length = 1;
          break;
        }
        /* LCOV_EXCL_STOP*/
        add = (size_t)needed;
      } break;
      case VFLOAT: {
        int needed = snprintf(NULL, 0, "%g", (double)rules_tofloat(y));
        /* LCOV_EXCL_START*/
        if(needed < 0) {
          invalid_length = 1;
          break;
        }
        /* LCOV_EXCL_STOP*/
        add = (size_t)needed;
      } break;
      case VCHAR: {
        const char *value = rules_tostring(y);
        /* LCOV_EXCL_START*/
        if(value == NULL) {
          invalid_length = 1;
          break;
        }
        /* LCOV_EXCL_STOP*/
        add = strlen(value);
      } break;
    }
    if(add > (size_t)(UINT8_MAX) - len) {
      invalid_length = 1;
    } else {
      len += add;
    }
  }

  if(invalid_length == 1) {
    logprintf_P(F("ERROR: concat output length is invalid or too long"));
    while(nr > 0) {
      rules_remove(nr--);
    }
    rules_pushnil();
    return -1;
  }

  char *tmp = (char *)MALLOC(len+1);
  /* LCOV_EXCL_START*/
  if(tmp == NULL) {
    OUT_OF_MEMORY
  }
  /* LCOV_EXCL_STOP*/
  memset(tmp, 0, len+1);
  for(y=1;y<=nr;y++) {
    switch(rules_type(y)) {
      case VNULL: {
        int written = snprintf(&tmp[offset], len+1-offset, "NULL");
        /* LCOV_EXCL_START*/
        if(written < 0 || (size_t)written >= len+1-offset) {
          FREE(tmp);
          while(nr > 0) {
            rules_remove(nr--);
          }
          rules_pushnil();
          return -1;
        }
        /* LCOV_EXCL_STOP*/
        offset += (size_t)written;
      } break;
      case VINTEGER: {
        int written = snprintf(&tmp[offset], len+1-offset, "%d", rules_tointeger(y));
        /* LCOV_EXCL_START*/
        if(written < 0 || (size_t)written >= len+1-offset) {
          FREE(tmp);
          while(nr > 0) {
            rules_remove(nr--);
          }
          rules_pushnil();
          return -1;
        }
        /* LCOV_EXCL_STOP*/
        offset += (size_t)written;
      } break;
      case VFLOAT: {
        int written = snprintf(&tmp[offset], len+1-offset, "%g", (double)rules_tofloat(y));
        /* LCOV_EXCL_START*/
        if(written < 0 || (size_t)written >= len+1-offset) {
          FREE(tmp);
          while(nr > 0) {
            rules_remove(nr--);
          }
          rules_pushnil();
          return -1;
        }
        /* LCOV_EXCL_STOP*/
        offset += (size_t)written;
      } break;
      case VCHAR: {
        int written = snprintf(&tmp[offset], len+1-offset, "%s", rules_tostring(y));
        /* LCOV_EXCL_START*/
        if(written < 0 || (size_t)written >= len+1-offset) {
          FREE(tmp);
          while(nr > 0) {
            rules_remove(nr--);
          }
          rules_pushnil();
          return -1;
        }
        /* LCOV_EXCL_STOP*/
        offset += (size_t)written;
      } break;
    }
  }

  while(nr > 0) {
    rules_remove(nr--);
  }

  rules_pushstring(tmp);
  FREE(tmp);

  return 0;
}
