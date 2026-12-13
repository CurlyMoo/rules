/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#if defined(ESP8266) || defined(ESP32)
  #include <Arduino.h>
#else
  #define strcpy_P strcpy
  #define strncpy_P strncpy
  #define strlen_P strlen
  #define F
  #define PSTR
  #define PGM_P char *
  #define __FlashStringHelper char
#endif

#include "mem.h"

void _logprintln(const char *file, unsigned int line, char *msg) {
#ifdef ESP8266
  Serial.println(msg);
#else
  printf("%s\n", msg);
#endif
}

/*
 * A log message must never need the heap: it is also used when the heap is
 * exhausted, and then an allocation here would abort without the message ever
 * being printed. The message is formatted on the stack and truncated if it is
 * longer than the buffer.
 */
#define LOG_FMT_MAX 128
#define LOG_MSG_MAX 192

void _logprintf(const char *file, unsigned int line, char *fmt, ...) {
  char str[LOG_MSG_MAX];

  va_list ap;
  va_start(ap, fmt);
  int bytes = vsnprintf(str, sizeof(str), fmt, ap);
  va_end(ap);

  if(bytes < 0) {
    return;
  }

  _logprintln(file, line, str);
}

void _logprintln_P(const char *file, unsigned int line, const __FlashStringHelper *msg) {
  char str[LOG_MSG_MAX];

  strncpy_P(str, (PGM_P)msg, sizeof(str)-1);
  str[sizeof(str)-1] = '\0';

  _logprintln(file, line, str);
}

void _logprintf_P(const char *file, unsigned int line, const __FlashStringHelper *fmt, ...) {
  char foo[LOG_FMT_MAX];
  char str[LOG_MSG_MAX];

  strncpy_P(foo, (PGM_P)fmt, sizeof(foo)-1);
  foo[sizeof(foo)-1] = '\0';

  va_list ap;
  va_start(ap, fmt);
  int bytes = vsnprintf(str, sizeof(str), foo, ap);
  va_end(ap);

  if(bytes < 0) {
    return;
  }

  _logprintln(file, line, str);
}
