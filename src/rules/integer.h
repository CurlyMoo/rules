/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#ifndef _RULE_INTEGER_H_
#define _RULE_INTEGER_H_

#include <stdint.h>

/* The VM stores integers in 24 bits. Keep all derived limits in one place. */
#define RULES_INTEGER_BITS 24U
#define RULES_INTEGER_SIGN_BIT (1UL << (RULES_INTEGER_BITS - 1U))
#define RULES_INTEGER_MIN (-((int32_t)RULES_INTEGER_SIGN_BIT))
#define RULES_INTEGER_MAX ((int32_t)(RULES_INTEGER_SIGN_BIT - 1UL))
#define RULES_INTEGER_UNSIGNED_MAX ((1UL << RULES_INTEGER_BITS) - 1UL)
#define RULES_INTEGER_SIGN_EXTEND_MASK (~((uint32_t)RULES_INTEGER_UNSIGNED_MAX))

#endif