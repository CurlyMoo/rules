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

int8_t rule_function_print_callback(void) {
  size_t len = 0, offset = 0;
  uint8_t nr = rules_gettop();
  uint16_t y = 0;

  int invalid_length = 0;
  for(y=1;y<=nr && !invalid_length;y++) {
    size_t add = 0;
    switch(rules_type(y)) {
      case VNULL: {
        add = 4;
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
    /* Keep room for the terminating NUL in size_t, including 16-bit targets. */
    if(len >= (size_t)0xFFFF || add > (size_t)0xFFFE - len) {
      /* LCOV_EXCL_START*/
      invalid_length = 1;
      /* LCOV_EXCL_STOP*/
    } else {
      len += add;
    }
  }

  /* LCOV_EXCL_START*/
  if(invalid_length) {
    logprintf_P(F("ERROR: print output length is invalid or too long"));
    while(nr > 0) {
      rules_remove(nr--);
    }

    return -1;
  }
  /* LCOV_EXCL_STOP*/

  if(len > 0) {
    len++;
    char *out = (char *)MALLOC(len);
    /* LCOV_EXCL_START*/
    if(out == NULL) {
      OUT_OF_MEMORY
    }
    /* LCOV_EXCL_STOP*/
    memset(out, 0, len);

    for(y=1;y<=nr;y++) {
      switch(rules_type(y)) {
        case VNULL: {
          int written = snprintf(&out[offset], len-offset, "NULL");
          /* LCOV_EXCL_START*/
          if(written < 0 || (size_t)written >= len-offset) {
            FREE(out);
            while(nr > 0) {
              rules_remove(nr--);
            }
            return -1;
          }
          /* LCOV_EXCL_STOP*/
          offset += (size_t)written;
        } break;
        case VINTEGER: {
          int written = snprintf(&out[offset], len-offset, "%d", rules_tointeger(y));
          /* LCOV_EXCL_START*/
          if(written < 0 || (size_t)written >= len-offset) {
            FREE(out);
            while(nr > 0) {
              rules_remove(nr--);
            }
            return -1;
          }
          /* LCOV_EXCL_STOP*/
          offset += (size_t)written;
        } break;
        case VFLOAT: {
          int written = snprintf(&out[offset], len-offset, "%g", (double)rules_tofloat(y));
          /* LCOV_EXCL_START*/
          if(written < 0 || (size_t)written >= len-offset) {
            FREE(out);
            while(nr > 0) {
              rules_remove(nr--);
            }
            return -1;
          }
          /* LCOV_EXCL_STOP*/
          offset += (size_t)written;
        } break;
        case VCHAR: {
          int written = snprintf(&out[offset], len-offset, "%s", rules_tostring(y));
          /* LCOV_EXCL_START*/
          if(written < 0 || (size_t)written >= len-offset) {
            FREE(out);
            while(nr > 0) {
              rules_remove(nr--);
            }
            return -1;
          }
          /* LCOV_EXCL_STOP*/
          offset += (size_t)written;
        } break;
      }
    }
    logprintln(out);
    FREE(out);
  }

  while(nr > 0) {
    rules_remove(nr--);
  }


  return 0;
}
