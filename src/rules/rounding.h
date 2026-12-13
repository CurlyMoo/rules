/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#ifndef _ROUNDING_H_
#define _ROUNDING_H_

#include <limits.h>
#include <math.h>
#include "integer.h"

/* True only when converting the rounded result to int is well-defined. */
static inline int rules_round_result_fits_int(double result) {
  return isfinite(result) &&
         result >= (double)RULES_INTEGER_MIN &&
         result <= (double)RULES_INTEGER_MAX;
}

#endif
