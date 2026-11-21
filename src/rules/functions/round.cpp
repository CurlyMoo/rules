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
#include "../rounding.h"
#include "../../common/log.h"
#include "../../common/mem.h"
#include "../function.h"
#include "../rules.h"

int8_t rule_function_round_callback(void) {
  float x = 0, z = 0;
  int32_t dec = 0;
  uint8_t nr = rules_gettop(), y = nr;

  if(nr > 2) {
    while(nr > 0) {
      rules_remove(nr--);
    }
    return -1;
  } else if(nr == 2) {
    switch(rules_type(nr)) {
      case VINTEGER: {
        dec = rules_tointeger(nr);
        if(dec < 0 || dec > 9) {
          logprintf_P(F("ERROR: round precision must be between 0 and 9"));
          while(nr > 0) {
            rules_remove(nr--);
          }
          rules_pushnil();
          return -1;
        }
      } break;
      default: {
        logprintf_P(F("ERROR: round 2nd argument can only be an integer"));
        while(nr > 0) {
          rules_remove(nr--);
        }
        rules_pushnil();
        return -1;
      } break;
    }
    rules_remove(nr--);
  }

  switch(rules_type(nr)) {
    case VNULL: {
      rules_remove(nr--);
      rules_pushnil();
      return 0;
    } break;
    case VINTEGER: {
      x = (float)rules_tointeger(nr);
    } break;
    case VFLOAT: {
      x = rules_tofloat(nr);
    } break;
    default: {
      logprintf_P(F("ERROR: round 1st argument can only be a number"));
      while(nr > 0) {
        rules_remove(nr--);
      }
      rules_pushnil();
      return -1;
    } break;
  }
  rules_remove(nr--);

  if(modff(x, &z) == 0 && rules_round_result_fits_int((double)x)) {
#ifdef DEBUG
    printf("\tround = %d\n", (int)roundf(x));
#endif
    rules_pushinteger(roundf(x));
  } else {
    if(y == 2) {
      int needed = snprintf(NULL, 0, "%.*f", dec, (double)x);
      /* LCOV_EXCL_START*/
      if(needed < 0) {
        rules_pushnil();
        return -1;
      }
      /* LCOV_EXCL_STOP*/
      size_t size = (size_t)needed + 1;
      char *buf = (char *)MALLOC(size);
      /* LCOV_EXCL_START*/
      if(buf == NULL) {
        OUT_OF_MEMORY
      }
      /* LCOV_EXCL_STOP*/
      memset(buf, 0, size);
      snprintf((char *)buf, size, "%.*f", dec, (double)x);
#ifdef DEBUG
      printf("\tround = %f\n", atof(buf));
#endif
      rules_pushfloat(atof(buf));
      FREE(buf);
    } else {
      float result = roundf(x);
#ifdef DEBUG
      if(rules_round_result_fits_int((double)result)) {
        printf("\tround = %d\n", (int)result);
      } else {
        printf("\tround = %f\n", (double)result);
      }
#endif
      /* A result that does not fit an integer stays a float */
      if(rules_round_result_fits_int((double)result)) {
        rules_pushinteger((int32_t)result);
      } else {
        rules_pushfloat(result);
      }
    }
  }

  return 0;
}
