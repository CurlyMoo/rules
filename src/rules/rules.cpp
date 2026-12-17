/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

#if defined(ESP8266) || defined(ESP32)
  #pragma GCC diagnostic warning "-fpermissive"
#endif

#if !defined(ESP8266) && !defined(ESP32)
  #include <stdio.h>
  #include <stdlib.h>
  #include <stdarg.h>
  #include <unistd.h>
  #include <fcntl.h>
  #include <limits.h>
  #include <errno.h>
  #include <time.h>
  #include <sys/time.h>
  #include <math.h>
  #include <string.h>
  #include <ctype.h>
  #include <stdint.h>
#else
  #include <Arduino.h>
#endif
#undef NDEBUG
#include <assert.h>

#include "../common/mem.h"
#include "../common/log.h"
#include "../common/uint32float.h"
#include "../common/strnicmp.h"
#include "rules.h"
#include "operator.h"
#include "integer.h"
#include "function.h"

#define EPSILON 0.000001f
#define JMPSIZE 37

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

#define is_math(a) (a >= 9 && a <= 14)
#define is_op_and_math(a) (a >= 1 && a <= 14)
#define rule_max_var_bytes() 4
#define gettype(a) (getval(a) & 0x1F)
#define get_group(a) ((getval(a) & 0xE0) >> 5)
#define set_group(a, b) (setval(a, gettype(a) | (b << 5)))

/*
 * The c operand of OP_PUSH and OP_SETVAL tells where the value is: in the heap,
 * or a string in the variable stack. The location itself has no sign to tell it.
 * OP_SETVAL with a value in the heap can also take the value on top of the stack.
 */
#define VM_VALUE_HEAP 0
#define VM_VALUE_STRING 1

typedef struct vm_top_t {
  uint8_t type;
  int8_t a;
  int8_t b;
  int8_t c;
} __attribute__((aligned(4))) vm_top_t;

static_assert(sizeof(vm_top_t) == 4, "A bytecode instruction must occupy 4 bytes");

typedef struct vm_vchar_t {
  uint8_t type;
  uint8_t fixed;
  uint8_t len;
  uint8_t ref;
  char *value;
#if defined(ESP8266) || defined(ESP32)
} __attribute__((packed, aligned(4))) vm_vchar_t;
#else
} __attribute__((aligned(4))) vm_vchar_t;
#endif

typedef struct vm_vptr_t {
  uint8_t type;
  uint16_t value;
} __attribute__((aligned(4))) vm_vptr_t;

typedef struct vm_vnull_t {
  uint8_t type;
} __attribute__((aligned(4))) vm_vnull_t;

typedef struct vm_vinteger_t {
  uint8_t type;
  uint8_t value[3];
} __attribute__((aligned(4))) vm_vinteger_t;

typedef struct vm_vfloat_t {
  uint8_t type;
  uint8_t value[3];
} __attribute__((aligned(4))) vm_vfloat_t;

static void *jmptbl[JMPSIZE] = { NULL };

/*
 * This additional category is needed to seperate
 * the event that is used to define a new function
 * block and when calling an event.
 */
#define TCEVENT 30

/*
 * Validate the operands of every bytecode instruction before it is executed.
 * These checks were compiled in for DEBUG builds only, which left release
 * builds with out-of-bounds reads whenever the bytecode did not match the
 * variable stack. Set to 0 to save a little flash.
 */
#ifndef RULES_VALIDATE_BYTECODE
#define RULES_VALIDATE_BYTECODE 1
#endif

#if defined(DEBUG) || defined(COVERALLS)
uint16_t memused = 0;
#endif

#ifdef DEBUG
struct {
  const char *name;
} token_names[] = {
  "",
  "TOPERATOR",
  "TFUNCTION",
  "TSTRING",
  "TNUMBER",
  "TNUMBER1",
  "TNUMBER2",
  "TNUMBER3",
  "TEOF",
  "LPAREN",
  "RPAREN",
  "TCOMMA",
  "TIF",
  "TELSE",
  "TELSEIF",
  "TTHEN",
  "TEVENT",
  "TEND",
  "TVAR",
  "TASSIGN",
  "TSEMICOLON",
  "TTRUE",
  "TFALSE",
  "TSTART",
  "TVALUE",
  "VCHAR",
  "VPTR",
  "VINTEGER",
  "VFLOAT",
  "VNULL",
  "TCEVENT"
};

struct {
  const char *name;
} op_names[] = {
  "",
  "OP_EQ",
  "OP_NE",
  "OP_LT",
  "OP_LE",
  "OP_GT",
  "OP_GE",
  "OP_AND",
  "OP_OR",
  "OP_SUB",
  "OP_ADD",
  "OP_DIV",
  "OP_MUL",
  "OP_POW",
  "OP_MOD",
  "OP_TEST",
  "OP_JMP",
  "OP_SETVAL",
  "OP_GETVAL",
  "OP_PUSH",
  "OP_CALL",
  "OP_CLEAR",
  "OP_RET"
};
#endif

/*LCOV_EXCL_START*/
#ifdef DEBUG
static void print_heap(struct rules_t *obj);
static void print_stack(struct rules_t *obj);
static void print_varstack(void);
static void print_bytecode(struct rules_t *obj);
#endif
/*LCOV_EXCL_STOP*/

#if !defined(ESP8266)
/*LCOV_EXCL_START*/
uint8_t mmu_set_uint8(void *ptr, uint8_t src) { *(uint8_t *)ptr = src; return src; }
uint8_t mmu_get_uint8(void *ptr) { return *(uint8_t *)ptr; }
uint16_t mmu_set_uint16(void *ptr, uint16_t src) { *(uint16_t *)ptr = src; return src; }
uint16_t mmu_get_uint16(void *ptr) { return (*(uint16_t *)ptr); }
/*LCOV_EXCL_STOP*/
#endif

typedef struct rule_timer_t {
#if defined(ESP8266) || defined(ESP32)
  uint32_t first;
  uint32_t second;
#else
  struct timespec first;
  struct timespec second;
#endif
} __attribute__((aligned(4))) rule_timer_t;

static struct rule_stack_t *varstack = NULL;
static struct rule_stack_t *stack = NULL;
/*
 * The VM stack is not reserved in the mempool, it grows into the free memory
 * behind the heap. stack_capacity is the number of bytes that are really
 * available (up to the end of the pool or the rules that are still to be
 * parsed). A push beyond it sets stack_overflow instead of writing.
 */
static uint16_t stack_capacity = 0xFFFF;
static uint8_t stack_overflow = 0;
/*
 * The lexer predicts the size of the bytecode and the buffer has that size.
 * An opcode that does not fit is not written, bc_overflow is set and the rule
 * is refused. A debug or coverage build stops at the assert instead, so the
 * tests and the fuzzer see a wrong prediction.
 */
static uint8_t bc_overflow = 0;
static struct rule_timer_t timestamp;

static uint8_t group = 1;

// static uint32_t align(uint32_t p, uint8_t b) {
  // return (p + b) - ((p + b) % b);
// }

// Veltkamp-Dekker algorithm
static float float32to27(float f) {
  uint8_t bits = 5; // remove 8 bits
  float factor = (float)((1u << bits) + 1u);
  float c = factor * f;
  return (c-(c-f));
}

const char *rule_by_nr(struct rules_t **rules, uint8_t nrrules, uint8_t nr) {
  if(nr >= nrrules) {
    return NULL;
  }
  struct rules_t *obj = rules[nr];

  return obj->name;
}

int8_t rule_by_name(struct rules_t **rules, uint8_t nrrules, char *name) {
  uint8_t a = 0;

  for(a=0;a<nrrules;a++) {
    struct rules_t *obj = rules[a];
    if(obj->name != NULL &&
       strlen(name) == strlen(obj->name) &&
       strnicmp(name, obj->name, strlen(obj->name)) == 0) {
      return a;
    }
  }

  return -1;
}

/* The call of a method is stored as one byte for the object and one for the method */
#define RULE_MAX_METHODS 255
#define RULE_MAX_OBJECTS 255
/* The method of an OP_CALL that is the call of an event */
#define RULE_CALL_EVENT 255

/* Is this the name of a function, or of an object or a method of an object (case insensitive) */
static uint8_t is_call_name(char *text, uint16_t pos, uint16_t size, const char *name) {
  uint16_t x = 0;

  if(strlen(name) != size) {
    return 0;
  }
  for(x=0;x<size;x++) {
    if(tolower((unsigned char)getval(text[pos+x])) != tolower((unsigned char)name[x])) {
      return 0;
    }
  }
  return 1;
}

static int16_t is_method(char *text, uint16_t pos, uint16_t size, struct rule_function_t *methods, uint16_t nrmethods) {
  uint16_t i = 0;

  for(i=0;i<nrmethods && i<RULE_MAX_METHODS;i++) {
    if(is_call_name(text, pos, size, methods[i].name)) {
      return i;
    }
  }
  return -1;
}

/*
 * Returns the object (the high byte) and the method (the low byte) of
 * "function" or "Object.method".
 */
static int32_t is_function(char *text, uint16_t *pos, uint16_t size) {
  uint16_t i = 0, dot = 0;
  int16_t method = -1;

  /* The name of a function is at least three characters, see the lexer */
  if(size < 3) {
    return -1;
  }

  if((method = is_method(text, *pos, size, rule_functions, nr_rule_functions)) > -1) {
    return method;
  }

  for(dot=1;dot<size-1;dot++) {
    if(getval(text[*pos+dot]) == '.') {
      break;
    }
  }
  if(dot >= size-1) {
    return -1;
  }
  for(i=0;i<nr_rule_objects && i<RULE_MAX_OBJECTS;i++) {
    if(is_call_name(text, *pos, dot, rule_objects[i].name) &&
       (method = is_method(text, *pos+dot+1, size-dot-1, rule_objects[i].methods, rule_objects[i].nrmethods)) > -1) {
      return ((i+1) << 8) | method;
    }
  }

  return -1;
}

static int32_t is_operator(char *text, uint16_t *pos, uint16_t size) {
  uint16_t i = 0, len = 0;
  for(i=0;i<nr_rule_operators;i++) {
    len = strlen(rule_operators[i].name);
    if(size == len) {
      uint16_t x = 0;
      for(x=0;x<len;x++) {
        char cpy = getval(text[*pos+x]);
        if(tolower((unsigned char)cpy) != tolower((unsigned char)rule_operators[i].name[x])) {
          break;
        }
      }
      if(x == len) {
        return i;
      }
    }
  }

  return -1;
}

/*
 * The only caller starts at a digit or at a '-' that is followed by a digit,
 * with at least one character left.
 */
static void lexer_parse_number(char *text, uint16_t len, uint16_t *pos) {
  uint16_t i = 0, nrdot = 0;
  char current = getval(text[*pos]);

  /*
   * The dot cannot be the first character
   * and we cannot have more than 1 dot
   */
  while(*pos < len &&
      (
        isdigit((unsigned char)current) ||
        (i == 0 && current == '-') ||
        (i > 0 && nrdot == 0 && current == '.')
      )
    ) {
    if(current == '.') {
      nrdot++;
    }
    (*pos)++;
    current = getval(text[*pos]);
    i++;
  }
}

/*
 * A keyword (if, then, else, elseif, end, on, null) is only a keyword when it
 * is not the start of a longer word. Otherwise `oncat(` is read as `on cat(`,
 * `ifon` as `if on` and `endend` as `end end`.
 */
static uint8_t lexer_keyword_end(char *text, uint16_t len, uint16_t pos) {
  if(pos >= len) {
    return 1;
  }
  char current = getval(text[pos]);
  return !((current >= 'a' && current <= 'z') ||
           (current >= 'A' && current <= 'Z') ||
           (current >= '0' && current <= '9') ||
           current == '_');
}

/*
 * Names (events) are stored as plain characters in the token buffer and are
 * terminated by the type byte of the next token. lexer_peek() therefore only
 * accepts printable characters in them, so reject anything else, and an empty
 * name, before it desynchronizes the token stream.
 */
static uint8_t lexer_valid_name(char *text, uint16_t start, uint16_t end) {
  uint16_t i = 0;

  if(end <= start || end - start > UINT8_MAX) {
    return 0;
  }
  for(i=start;i<end;i++) {
    unsigned char c = getval(text[i]);
    if(c <= 32 || c >= 127) {
      return 0;
    }
  }
  return 1;
}

static uint16_t lexer_parse_string(char *text, uint16_t len, uint16_t *pos) {
  if(*pos >= len) {
    return 0;
  }

  char current = getval(text[*pos]);

  while(*pos < len &&
      (current != ' ' &&
      current != ',' &&
      current != ';' &&
      current != '(' &&
      current != ')')) {
    (*pos)++;
    if(*pos >= len) {
      break;
    }
    current = getval(text[*pos]);
  }

  return 0;
}

static int8_t lexer_parse_quoted_string(char *text, uint16_t len, uint16_t *pos) {
  uint8_t start = 0;
  /* The only caller starts at a quote that lies inside the text. */
  unsigned char current = getval(text[*pos]);

  while(*pos < len) {
    if((current < 9 || current > 10) && (current < 32 || current > 127)) {
      return -2;
    } else if(current == '\\') {
      if((*pos + 1) >= len) {
        return -1;
      }
      if(getval(text[(*pos+1)]) == start) {
        (*pos)+=2;
        if(*pos >= len) {
          break;
        }
        current = getval(text[*pos]);
        continue;
      }
    } else if(start == current) {
      (*pos)--;
      break;
    }
    if(current == '"' || current == '\'') {
      start = current;
    }
    ++(*pos);
    current = getval(text[(*pos)]);
  }
  if(*pos == len) {
    return -1;
  }

  return 0;
}

static int8_t lexer_parse_skip_characters(char *text, uint16_t len, uint16_t *pos) {
  if(*pos >= len) {
    return 0;
  }

  char current = getval(text[*pos]);

  while(*pos < len &&
      (current == ' ' ||
      current == '\n' ||
      current == '\t' ||
      current == '\r')) {

    (*pos)++;

    if(*pos >= len) {
      break;
    }
    current = getval(text[*pos]);
  }

  return 0;
}

/*
 * A group that holds nothing but one constant, for example "(10)", "( 1.5 )",
 * "(-3)", "('x')" or "((4))". Such a group is the same as the constant itself,
 * so the tokenizer drops its parentheses.
 */
static uint8_t lexer_const_group(char *text, uint16_t len, uint16_t pos) {
  uint16_t i = pos, layers = 0, digits = 0;
  char c = 0;

  while(i < len && getval(text[i]) == '(') {
    layers++;
    i++;
    while(i < len && isspace(getval(text[i]))) {
      i++;
    }
  }
  /* The caller starts at a '(', so there is at least one layer */
  if(i >= len) {
    return 0;
  }
  c = getval(text[i]);
  if(c == '\'' || c == '"') {
    i++;
    while(i < len && getval(text[i]) != c) {
      if(getval(text[i]) == '\\' && i+1 < len) {
        i++;
      }
      i++;
    }
    if(i >= len) {
      return 0;
    }
    i++;
  } else if(tolower(c) == 'n' && i+3 < len && tolower(getval(text[i+1])) == 'u' &&
            tolower(getval(text[i+2])) == 'l' && tolower(getval(text[i+3])) == 'l' &&
            lexer_keyword_end(text, len, i+4)) {
    i += 4;
  } else {
    if(c == '-') {
      i++;
    }
    while(i < len && isdigit(getval(text[i]))) {
      i++;
      digits++;
    }
    if(i < len && getval(text[i]) == '.') {
      i++;
      while(i < len && isdigit(getval(text[i]))) {
        i++;
        digits++;
      }
    }
    if(digits == 0) {
      return 0;
    }
  }
  while(layers > 0) {
    while(i < len && isspace(getval(text[i]))) {
      i++;
    }
    if(i >= len || getval(text[i]) != ')') {
      return 0;
    }
    i++;
    layers--;
  }
  return 1;
}

/*
 * The condition of an if can be one group: "if ($a) then" or "if ($a + 1) then".
 * The parentheses around the whole condition mean nothing, so they are not written
 * as tokens. That makes it the same as "if $a then" and "if $a + 1 then".
 * pos is the position behind the `if`. The layers of parentheses are an unbroken row
 * of '(' behind the `if` and an unbroken row of ')' in front of the `then`. The
 * number of layers is returned, with the position of the closing parenthesis of the
 * innermost layer and of the outermost layer. Every ')' from the first to the
 * last position is one of them.
 */
static uint16_t lexer_group_end(char *text, uint16_t len, uint16_t start) {
  uint16_t i = start;
  int16_t depth = 0;

  for(;i<len;i++) {
    char c = getval(text[i]);
    if(c == '\'' || c == '"') {
      i++;
      while(i < len && getval(text[i]) != c) {
        if(getval(text[i]) == '\\' && i+1 < len) {
          i++;
        }
        i++;
      }
    } else if(c == '(') {
      depth++;
    } else if(c == ')') {
      depth--;
      if(depth == 0) {
        return i;
      }
    }
  }
  return 0;
}

static uint16_t lexer_outer_group(char *text, uint16_t len, uint16_t pos, int32_t *inner_close, int32_t *outer_close, uint8_t start_of_rule) {
  uint16_t nr = 0, end = 0;

  /*
   * "if(" at the start of a rule is a call and not an if, that stays an error.
   * Further on in a rule it is the same as "if (".
   */
  if(pos >= len || (start_of_rule == 1 && !isspace(getval(text[pos])))) {
    return 0;
  }
  lexer_parse_skip_characters(text, len, &pos);
  if(pos >= len || getval(text[pos]) != '(') {
    return 0;
  }
  uint16_t last = lexer_group_end(text, len, pos);
  if(last == 0) {
    return 0;
  }
  end = last+1;
  lexer_parse_skip_characters(text, len, &end);
  if(!(end+3 < len &&
       tolower(getval(text[end])) == 't' && tolower(getval(text[end+1])) == 'h' &&
       tolower(getval(text[end+2])) == 'e' && tolower(getval(text[end+3])) == 'n' &&
       lexer_keyword_end(text, len, end+4))) {
    return 0;
  }
  *outer_close = last;
  while(1) {
    nr++;
    *inner_close = last;
    /* Is there another group that takes all of this one? */
    uint16_t inner = pos+1;
    lexer_parse_skip_characters(text, len, &inner);
    if(inner >= len || getval(text[inner]) != '(') {
      break;
    }
    /* The group at 'pos' is closed, so this group inside it is closed too */
    uint16_t inner_last = lexer_group_end(text, len, inner);
    uint16_t after = inner_last+1;
    lexer_parse_skip_characters(text, len, &after);
    if(after != last) {
      break;
    }
    pos = inner;
    last = inner_last;
  }
  return nr;
}

/*
 * Finding token number "skip" means walking over all tokens in front of it. The
 * parser asks for one token after the other, so the walk would start again at
 * the first token every time. The position behind the last token that was found
 * is remembered, and the next call continues there when it asks for the same
 * token or one further on. The parser also looks at the token in front of the
 * one it just asked for, so the start of that token is remembered too.
 *
 * Only the position is kept, no token data. It stays right as long as the tokens
 * in front of it keep their size, which is true while the tokens are made and
 * while the parser replaces a token by another of the same size. Moving tokens
 * (lexer_clear) and starting on a text (rule_prepare, rule_create) forget it.
 */
static struct {
  char *text;
  /*
   * Two entries: the position behind the token that was asked for, and the
   * position of the token in front of that one. The parser often asks for a
   * token and then for the one before it, which the second entry answers
   * without a walk from the first token. "last" is where the token in front of
   * "pos" starts, or 0xFFFF when that is not known.
   */
  uint16_t nr[2];
  uint16_t pos[2];
  uint16_t last[2];
} peek_cache = { NULL, { 0, 0xFFFF }, { 0, 0 }, { 0xFFFF, 0xFFFF } };

static void lexer_peek_reset(void) {
  peek_cache.text = NULL;
  peek_cache.nr[0] = 0;
  peek_cache.nr[1] = 0xFFFF;
  peek_cache.pos[0] = 0;
  peek_cache.pos[1] = 0;
  peek_cache.last[0] = 0xFFFF;
  peek_cache.last[1] = 0xFFFF;
}

static int16_t lexer_peek_walk(char **text, uint16_t skip, uint8_t *type, uint16_t *start, uint16_t *len, uint8_t cached) {
  uint16_t i = 0, nr = 0;
  uint8_t loop = 1;

  /*
   * "last" is where the token in front of the one that is read next starts.
   */
  uint16_t last = 0xFFFF;
  if(cached == 1 && peek_cache.text == *text) {
    if(peek_cache.nr[0] <= skip) {
      i = peek_cache.pos[0];
      nr = peek_cache.nr[0];
      last = peek_cache.last[0];
    } else if(peek_cache.nr[1] <= skip) {
      i = peek_cache.pos[1];
      nr = peek_cache.nr[1];
      last = peek_cache.last[1];
    }
  }

  while(loop) {
#ifdef ESP8266
    ESP.wdtFeed();;
#endif
    *type = getval((*text)[i]);
    *start = i;
    *len = 0;
    switch(*type) {
      case TELSEIF:
      case TIF:{
        i += 2;
        *len = 2;
      } break;
      case VNULL:
      case TSEMICOLON:
      case TEND:
      case TASSIGN:
      case RPAREN:
      case TCOMMA:
      case LPAREN:
      case TELSE:
      case TTHEN: {
        i += 1;
        *len = 1;
      } break;
      case TNUMBER1: {
        *len = 1;
        i += 2;
      } break;
      case TNUMBER2: {
        *len = 2;
        i += 3;
      } break;
      case TNUMBER3: {
        *len = 3;
        i += 4;
      } break;
      case VINTEGER: {
        /*
         * Sizeof should reflect
         * sizeof of vm_vinteger_t
         * value
         */
        *len = sizeof(uint32_t);
        i += 1+sizeof(uint32_t);
      } break;
      case VFLOAT: {
        /*
         * Sizeof should reflect
         * sizeof of vm_vfloat_t
         * value
         */
        *len = sizeof(float);
        i += 1+sizeof(float);
      } break;
      case VPTR: {
        *len = sizeof(struct vm_vptr_t);
        i += sizeof(struct vm_vptr_t);
      } break;
      case TFUNCTION: {
        /* The object and the method */
        *len = 3;
        i += 3;
      } break;
      case TOPERATOR: {
        *len = 2;
        i += 2;
      } break;
      case TEOF: {
        *len = 1;
        i += 1;
        loop = 0;
      } break;
      case TSTRING:
      case TEVENT:
      case TVAR: {
        i++;
        uint8_t current = getval((*text)[i]);

        /*
         * Consider tokens above 31 as regular characters
         */
        while(current >= 32 && current <= 128) {
          ++i;
          current = getval((*text)[i]);
        }
        *len = i - *start - 1;
      } break;
      /* LCOV_EXCL_START*/
      default: {
        /*
         * Only reachable with a token stream that is not valid.
         */
        logprintf_P(F("ERROR: Invalid token in rule"));
        return -1;
      } break;
      /* LCOV_EXCL_STOP*/
    }
    if(skip == nr++) {
      if(*type != TEOF && cached == 1) {
        peek_cache.text = *text;
        peek_cache.nr[0] = nr;
        peek_cache.pos[0] = i;
        peek_cache.last[0] = *start;
        if(nr == 1) {
          /* The first token starts at 0 and nothing is in front of it. */
          peek_cache.nr[1] = 0;
          peek_cache.pos[1] = 0;
          peek_cache.last[1] = 0xFFFF;
        } else if(last != 0xFFFF) {
          peek_cache.nr[1] = nr-2;
          peek_cache.pos[1] = last;
          peek_cache.last[1] = 0xFFFF;
        } else {
          peek_cache.nr[1] = 0xFFFF;
        }
      }
      return i;
    }
    last = *start;
  }
  return -1;
}

/*
 * Compile with RULES_PEEK_VERIFY to check every answer of the cache against the
 * walk from the first token.
 */

/* LCOV_EXCL_START*/
static int16_t lexer_peek(char **text, uint16_t skip, uint8_t *type, uint16_t *start, uint16_t *len) {
  int16_t ret = lexer_peek_walk(text, skip, type, start, len, 1);
#ifdef RULES_PEEK_VERIFY
  uint8_t type1 = 0;
  uint16_t start1 = 0, len1 = 0;
  int16_t ret1 = lexer_peek_walk(text, skip, &type1, &start1, &len1, 0);
  if(ret1 != ret || (ret >= 0 && (type1 != *type || start1 != *start || len1 != *len))) {
    fprintf(stderr, "PEEK CACHE MISMATCH skip %d: %d/%d %d/%d %d/%d %d/%d\n", skip, ret, ret1, *type, type1, *start, start1, *len, len1);
    abort();
  }
#endif
  return ret;
}
/* LCOV_EXCL_STOP*/

/* Discard variable entries appended while compiling a rule that failed. */
static void varstack_rollback(uint16_t nrbytes) {
  /*
   * The checkpoint is taken after the variable stack was allocated and the
   * stack only grows while a rule is created, so this can not happen. It is
   * kept so a wrong checkpoint can not make the loop below run past zero.
   */
  /* LCOV_EXCL_START*/
  if(varstack == NULL || nrbytes > getval(varstack->nrbytes)) {
    return;
  }
  /* LCOV_EXCL_STOP*/

  uint16_t current = getval(varstack->nrbytes);

  while(current > nrbytes) {
    struct vm_vchar_t *value = (struct vm_vchar_t *)&varstack->buffer[current - sizeof(struct vm_vchar_t)];

    FREE(value->value);
    memset(value, 0, sizeof(struct vm_vchar_t));
    current -= sizeof(struct vm_vchar_t);
  }

  setval(varstack->nrbytes, nrbytes);
}

static int32_t varstack_find(char **text, uint16_t start, uint16_t len) {
  uint32_t a = varstack->nrbytes;
  uint32_t i = 0, x = 0;

  for(i=0;i<a;i++) {
    if(gettype(varstack->buffer[i]) == VCHAR) {
      struct vm_vchar_t *old = (struct vm_vchar_t *)&varstack->buffer[i];
      /*
       * A released entry has no string anymore and must not match an empty one.
       */
      if(len == old->len && old->value != NULL) {
        for(x=0;x<len;x++) {
          if(getval(old->value[x]) != getval((*text)[start+x])) {
            break;
          }
        }
        if(x == old->len) {
          return i;
        }
      }
      i += sizeof(struct vm_vchar_t)-1;
    }
  }
  return -1;
}

static uint16_t varstack_add(char **text, uint16_t start, uint16_t len, uint8_t fixed) {
  uint16_t a = varstack->nrbytes;
  int32_t i = -1;

  struct vm_vchar_t *value = (struct vm_vchar_t *)&varstack->buffer[a];

#ifdef DEBUG
  assert(a/sizeof(struct vm_vchar_t) <= UINT8_MAX);
#endif

  i = varstack_find(text, start, len);

  if(i > -1) {
    return i;
  }

  if(fixed == 0) {
    for(i=0;i<a;i++) {
      if(gettype(varstack->buffer[i]) == VCHAR) {
        struct vm_vchar_t *old = (struct vm_vchar_t *)&varstack->buffer[i];
        if(getval(old->fixed) == 0 && getval(old->ref) == 0) {
          break;
        }
        i += sizeof(struct vm_vchar_t)-1;
      }
    }
    if(i == a) {
      i = -1;
    }
    if(i > -1) {
      a = i;
      value = (struct vm_vchar_t *)&varstack->buffer[a];
    }
  }
  if(i == -1) {
    if(a+sizeof(struct vm_vchar_t) > varstack->bufsize) {
      void *oldptr = (void *)varstack->buffer;

      if((varstack->buffer = (unsigned char *)REALLOC(varstack->buffer, varstack->bufsize+sizeof(struct vm_vchar_t))) == NULL) {
        /* LCOV_EXCL_START*/
        OUT_OF_MEMORY
        /* LCOV_EXCL_STOP*/
      }
      memset(&varstack->buffer[varstack->bufsize], 0, sizeof(struct vm_vchar_t));
      varstack->bufsize += sizeof(struct vm_vchar_t);

#if defined(DEBUG) || defined(COVERALLS)
      memused += sizeof(struct vm_vchar_t);
#endif

      if(varstack->buffer != oldptr) {
        value = (struct vm_vchar_t *)&varstack->buffer[a];
      }
    }
  }

  if(i != -1 && value->value != NULL) {
    /*
     * A recycled entry still owns the string of its previous use.
     */
#if defined(DEBUG) || defined(COVERALLS)
    memused -= getval(value->len)+1;
#endif
    FREE(value->value);
    value->value = NULL;
  }
  if((value->value = (char *)MALLOC(len+1)) == NULL) {
    /* LCOV_EXCL_START*/
    OUT_OF_MEMORY;
    /* LCOV_EXCL_STOP*/
  }
  memset(value->value, 0, len+1);
  for(uint16_t x=0;x<len;x++) {
    if(((uint8_t)getval((*text)[start+x])) == 127) {
      setval(value->value[x], 9);
    } else if(((uint8_t)getval((*text)[start+x])) == 128) {
      setval(value->value[x], 10);
    } else {
      setval(value->value[x], getval((*text)[start+x]));
    }
  }
  setval(value->value[len], 0);
  setval(value->type, VCHAR);
  setval(value->len, len);
  setval(value->ref, 0);
  setval(value->fixed, fixed);
  if(i == -1) {
    setval(varstack->nrbytes, a+sizeof(struct vm_vchar_t));
  }

#if defined(DEBUG) || defined(COVERALLS)
  memused += len+1;
#endif

  return a;
}

static int8_t rule_prepare(char **text,
  uint16_t *bcsize, uint16_t *heapsize, uint16_t *stacksize,
  uint16_t *memsize, uint16_t *len) {

  lexer_peek_reset();

  uint16_t pos = 0, nrblocks = 0, tpos = 0;
  uint16_t nrtokens = 0, l_func_pos = 0, l_lparen_pos = 0;
  /*
   * Token number of the last function or event name, and which of the open
   * parentheses belong to a call. An operator inside the arguments of a call
   * does not make the condition of an if a comparison: "if max(1 + 2) then"
   * still needs an OP_TEST for the result of the call.
   */
  uint16_t func_token_nr = 0;
  uint32_t call_mask = 0;
  /*
   * Which of the open parentheses are written as token. The parentheses around one
   * character, "(4)", are dropped, so a ')' has to know if its own '(' was dropped:
   * the last '(' is not the one that belongs to it in "max(1, (3))" and "((3) + 1)".
   */
  uint32_t paren_mask = 0;
  /*
   * Which of the open blocks has an `else`: an `elseif` or a second `else`
   * is not allowed behind it
   */
  uint32_t else_seen = 0;
  uint8_t ctx = 0, do_clear = 1;
  /* The variables at the start of a statement, see the variable token */
  uint8_t lst_cnt = 0, lst_open = 0, lst_unseen = 0;
  /*
   * The operators on the top level of the condition of an `if`: 0 is none, 1 only
   * arithmetic ones ("if $a + $b then"), 2 at least one comparison or logical
   * operator. Only a condition with arithmetic operators needs an OP_TEST.
   */
  uint8_t cond_op = 0, cond_active = 0;
  int8_t nrhooks = 0, do_test = 1;
  /* The layers of parentheses around a whole condition that are not written as token */
  int32_t outer_in = -1, outer_out = -1;
  uint16_t nrouter = 0, outer_left = 0;
  char current = 0, next = 0;

  while(pos < *len) {
    lexer_parse_skip_characters(*text, *len, &pos);

    /*
     * Only whitespace was left: there is no token to parse. Continuing would
     * read past the end of the text and underflow the token length below.
     * Every token skips the whitespace behind it and the first iteration is
     * not reached for whitespace only, so this is a guard that is not reached.
     */
    /* LCOV_EXCL_START*/
    if(pos >= *len) {
      break;
    }
    /* LCOV_EXCL_STOP*/

    next = 0;

    current = getval((*text)[pos]);
    if(pos < *len) {
      next = getval((*text)[pos+1]);
    }

    if(current == '\'' || current == '"') {
      uint16_t s = pos;
      int8_t ret = 0;
      ret = lexer_parse_quoted_string((*text), *len, &pos);
      if(ret < 0) {
        if(ret == -1) {
          if((*len - pos) > 5) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("ERROR: no ending quotes found for '%.5s...'"), &(*text)[s]);
            /* LCOV_EXCL_STOP*/
          } else {
            logprintf_P(F("ERROR: no ending quotes found for '%.5s'"), &(*text)[s]);
          }
        } else if(ret == -2) {
          if((*len - pos) > 5) {
            logprintf_P(F("ERROR: found invalid ASCII at '%.5s...'"), &(*text)[s]);
          } else {
            /* LCOV_EXCL_START*/
            logprintf_P(F("ERROR: found invalid ASCII at '%.5s'"), &(*text)[s]);
            /* LCOV_EXCL_STOP*/
          }
        }
        return -1;
      } else {
        uint16_t len = pos - s;

        /* The length of a varstack entry is stored in a single byte */
        if(len > UINT8_MAX) {
          logprintf_P(F("ERROR: a string can be at most %d characters long"), UINT8_MAX);
          return -1;
        }
        nrtokens++;

        if(varstack_find(text, s+1, len) == -1) {
          *stacksize += sizeof(struct vm_vchar_t);
          *memsize += len+1;
        }

#ifdef DEBUG
        printf("[STACK] VCHAR: %lu\n", sizeof(struct vm_vchar_t));
#endif
        /*
         * Skip the start quote
         */
        s++;
        uint16_t x = 0;
        uint8_t current = 0, next = 0, next2 = 0;
        setval((*text)[tpos], TSTRING); tpos++;
        for(x=0;x<len;x++) {
          current = getval((*text)[s+x]);
          if((x+1) < len) {
            next = getval((*text)[s+x+1]);
          }
          if((x+2) < len) {
            next2 = getval((*text)[s+x+2]);
          }
          /*
           * Remove escape characters
           */
          if(current == '\\' && (next == '"' || next == '\'')) {
            s++;
            len--;
          /*
           * Keep the literal '\n'
           */
          } else if(current == '\\' && next == '\\' && next2 == 'n') {
            s++;
            len--;
            setval((*text)[tpos+x], '\\');
            current = 'n';
          /*
           * Keep the literal '\t'
           */
          } else if(current == '\\' && next == '\\' && next2 == 't') {
            s++;
            len--;
            setval((*text)[tpos+x], '\\');
            current = 't';
          } else if(current == '\\' && next == 'n') {
            s++;
            len--;
            current = 10;
          } else if(current == '\\' && next == 't') {
            s++;
            len--;
            current = 9;
          }
          /*
           * Put ASCII TAB in ASCII DEL position
           * Put ASCII newline in ASCII EURO position
           */
          if(current == 9) {
            setval((*text)[tpos+x], 127);
          } else if(current == 10) {
            setval((*text)[tpos+x], 128);
          } else {
            setval((*text)[tpos+x], getval((*text)[s+x]));
          }
        }
        tpos += len;
        /*
         * Skip the end quote
         */
        pos+=2;
      }
    } else if(isdigit(current) || (current == '-' && pos < *len && isdigit(next))) {
      if(ctx == TCEVENT) {
        /* FIXME */
        if((*len - pos) > 5) {
          logprintf_P(F("ERROR: event arguments can only contain variables at '%.5s...'"), &(*text)[pos]);
        } else {
          logprintf_P(F("ERROR: event arguments can only contain variables at '%.5s'"), &(*text)[pos]);
        }
        return -1;
      }
      uint16_t newlen = 0;
      lexer_parse_number(&(*text)[pos], *len-pos, &newlen);

      /*
       * The tokens are written over the rule text. A number is stored as
       * one token byte plus its digits, one byte more than the text it
       * replaces, so the token write position must be behind the read
       * position. Without any whitespace in front (a rule starting with
       * `if(1 == 1)`) the token overwrites the first digit and the number
       * silently becomes a different value.
       */
      if(tpos >= pos) {
        logprintf_P(F("ERROR: Missing whitespace in front of '%.5s', for example after 'if'"), &(*text)[pos]);
        return -1;
      }

#if defined(DEBUG)
      assert(pos + newlen <= *len);
#endif

      char tmp = 0;
      float var = 0;
      tmp = getval((*text)[pos+newlen]);
      setval((*text)[pos+newlen], 0);
      char *cpy = (char *)MALLOC(newlen+1);
      if(cpy == NULL) {
        /* LCOV_EXCL_START*/
        OUT_OF_MEMORY;
        /* LCOV_EXCL_STOP*/
      }
      memset(cpy, 0, newlen+1);
      for(uint16_t x=0;x<newlen;x++) {
        cpy[x] = getval((*text)[pos+x]);
      }
      var = atof(cpy);
      FREE(cpy);

      float nr = 0;
      {
        uint16_t y = 0, start = 0, len = 0;
        uint8_t type = 0, match = 0;
        /*
         * Check if space for this variable
         * was already accounted for. However,
         * don't look past the tokens not
         * already parsed, because that is where
         * the actual unparsed rule lives. This
         * is exactly why we count the nr of
         * tokens while parsing.
         *
         */

        while(lexer_peek(text, y, &type, &start, &len) >= 0 && ++y < nrtokens && match == 0) {
          if(type == TNUMBER1 || type == TNUMBER2 || type == TNUMBER3 ||
             type == TNUMBER || type == VFLOAT || type == VINTEGER) {
            switch(type) {
              case VFLOAT:
              case VINTEGER: {
                uint32_t val = 0;
                val |= (getval((*text)[start+1]) & 0xFF) << 24;
                val |= (getval((*text)[start+2]) & 0xFF) << 16;
                val |= (getval((*text)[start+3]) & 0xFF) << 8;
                val |= (getval((*text)[start+4]) & 0xFF);
                /*
                 * An earlier integer only matches a number that is an
                 * integer itself. (uint32_t)99.34 is 99, but 99.34 is stored
                 * as a float and needs a heap slot of its own.
                 */
                if(type == VINTEGER && modff(var, &nr) == 0 && fabsf(var) < 2147483648.0f && val == (uint32_t)(int32_t)var) {
                  match = 1;
                } else if(type == VFLOAT) {
                  float var1 = 0;
                  uint322float(val, &var1);
                  if(fabsf(var-var1) < EPSILON) {
                    match = 1;
                  }
                }
              } break;
              case TNUMBER:
              case TNUMBER1:
              case TNUMBER2:
              case TNUMBER3: {
                char tmp = 0;
                float var1 = 0;
                tmp = getval((*text)[start+1+len]);
                setval((*text)[start+1+len], 0);
                char *cpy = (char *)MALLOC(len + 1);
                if(cpy == NULL) {
                  /* LCOV_EXCL_START*/
                  OUT_OF_MEMORY;
                  /* LCOV_EXCL_STOP*/
                }
                memset(cpy, 0, len+1);
                for(uint16_t x=0;x<len;x++) {
                  cpy[x] = getval((*text)[start+1+x]);
                }
                var1 = atof(cpy);
                FREE(cpy);
                setval((*text)[start+1+len], tmp);

                if(modff(var1, &nr) == 0) {
                  if(var == (int32_t)var1) {
                    match = 1;
                  }
                } else {
                  if(fabsf(var-var1) < EPSILON) {
                    match = 1;
                  }
                }
              } break;
              /* LCOV_EXCL_START*/
              default: {
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
              } break;
              /* LCOV_EXCL_STOP*/
            }
          }
        }
        if(match == 0) {
          if(modff(var, &nr) == 0) {
            /*
             * This range of integers
             * take less bytes when stored
             * as ascii characters.
             */
            if(var < 100 && var > -9) {
#ifdef DEBUG
              printf("[HEAP] VINTEGER: %lu\n", sizeof(struct vm_vinteger_t));
#endif
              *heapsize += sizeof(struct vm_vinteger_t);
            } else {
#ifdef DEBUG
              printf("[HEAP] VINTEGER: %lu\n", sizeof(struct vm_vinteger_t));
#endif
              *heapsize += sizeof(struct vm_vinteger_t);
            }
          } else {
#ifdef DEBUG
            printf("[HEAP] VFLOAT: %lu\n", sizeof(struct vm_vfloat_t));
#endif
            *heapsize += sizeof(struct vm_vfloat_t);
          }
        }
      }

      nrtokens++;
      if(newlen < 4) {
        switch(newlen) {
          case 1: {
            setval((*text)[tpos], TNUMBER1); tpos++;
          } break;
          case 2: {
            setval((*text)[tpos], TNUMBER2); tpos++;
          } break;
          case 3: {
            setval((*text)[tpos], TNUMBER3); tpos++;
          } break;
        }

        for(uint16_t x=0;x<newlen;x++) {
          setval((*text)[tpos+x], getval((*text)[pos+x]));
        }
        tpos += newlen;
      } else {
        uint32_t x = 0;
        if(modff(var, &nr) == 0) {
          /*
           * This range of integers
           * take less bytes when stored
           * as ascii characters.
           */
          setval((*text)[tpos], VINTEGER); tpos++;
          x = (uint32_t)var;
          if((var < 0 && var < RULES_INTEGER_MIN) || (var > RULES_INTEGER_MAX)) {
            logprintf_P(F("ERROR: Number %g is out of range (%ld to %ld)"), (double)var, (long)RULES_INTEGER_MIN, (long)RULES_INTEGER_MAX);
            return -1;
          }
        } else {
          float2uint32(var, &x);
          setval((*text)[tpos], VFLOAT); tpos++;
          /*
           * FIXME: Check if float is out of range
           */
        }
        setval((*text)[tpos], (x >> 24) & 0xFF); tpos++;
        setval((*text)[tpos], (x >> 16) & 0xFF); tpos++;
        setval((*text)[tpos], (x >> 8) & 0xFF); tpos++;
        setval((*text)[tpos], x & 0xFF); tpos++;
      }

      setval((*text)[pos+newlen], tmp);
      pos += newlen;
/*    } else if(tolower(current) == 's' && tolower(next) == 'y' &&
              pos+5 < *len &&
              (
                tolower(getval((*text)[pos+2])) == 'n' &&
                tolower(getval((*text)[pos+3])) == 'c' &&
                tolower(getval((*text)[pos+4])) == ' ' &&
                tolower(getval((*text)[pos+5])) == 'i' &&
                tolower(getval((*text)[pos+6])) == 'f'
              )
            ) {
      nrtokens++;

      setval((*text)[tpos], TIF); tpos++;
      setval((*text)[tpos], 1); tpos++;

      ctx = TIF;

      pos += 7;
      nrblocks++;*/
    } else if(tolower(current) == 'i' && tolower(next) == 'f' && lexer_keyword_end((*text), *len, pos+2)) {
      nrtokens++;
      *bcsize += sizeof(struct vm_top_t);

#ifdef DEBUG
      printf("[BC] OP_JMP: %lu\n", sizeof(struct vm_top_t));
#endif
      setval((*text)[tpos], TIF); tpos++;
      setval((*text)[tpos], 0); tpos++;

      do_test = 1;
      cond_op = 0;
      cond_active = 1;
      ctx = TIF;
      pos += 2;
      nrblocks++;
      if(nrblocks < 32) {
        else_seen &= ~(1U << nrblocks);
      }
      nrouter = lexer_outer_group((*text), *len, pos, &outer_in, &outer_out, (nrtokens == 1) ? 1 : 0);
      outer_left = 0;
    } else if(tolower(current) == 'e' && tolower(next) == 'l' &&
              pos+5 < *len &&
              (
                tolower(getval((*text)[pos+2])) == 's' &&
                tolower(getval((*text)[pos+3])) == 'e' &&
                tolower(getval((*text)[pos+4])) == 'i' &&
                tolower(getval((*text)[pos+5])) == 'f'
              ) && lexer_keyword_end((*text), *len, pos+6)
            ) {
      if(nrblocks < 32 && (else_seen & (1U << nrblocks)) != 0) {
        logprintf_P(F("ERROR: 'elseif' is not allowed behind an 'else'"));
        return -1;
      }
      *bcsize += sizeof(struct vm_top_t);
      *bcsize += sizeof(struct vm_top_t);

#ifdef DEBUG
      printf("[BC] OP_JMP: %lu\n", sizeof(struct vm_top_t));
      printf("[BC] OP_JMP: %lu\n", sizeof(struct vm_top_t));
#endif

      setval((*text)[tpos], TELSEIF); tpos++;
      setval((*text)[tpos], 0); tpos++;

      do_test = 1;
      cond_op = 0;
      cond_active = 1;

      pos+=6;
      nrouter = lexer_outer_group((*text), *len, pos, &outer_in, &outer_out, 0);
      outer_left = 0;
    } else if(tolower(current) == 'o' && tolower(next) == 'n' && lexer_keyword_end((*text), *len, pos+2)) {
      if(nrtokens > 0) {
        /* The 'on' keyword can only start a rule, it is not a call */
        logprintf_P(F("ERROR: 'on' is only allowed at the start of a rule"));
        return -1;
      }
      do_test = 0;
      nrtokens++;
      pos+=2;
      if(pos < *len) {
        lexer_parse_skip_characters((*text), *len, &pos);
      }
      uint16_t s = pos;
      lexer_parse_string((*text), *len, &pos);

      if(!lexer_valid_name((*text), s, pos)) {
        logprintf_P(F("ERROR: missing, invalid or too long (max 255) event name after 'on'"));
        return -1;
      }

      ctx = TCEVENT;

      {
        uint16_t len = pos - s;
        uint16_t x = 0;

        setval((*text)[tpos], TEVENT); tpos++;
        for(x=0;x<len;x++) {
          setval((*text)[tpos+x], getval((*text)[s+x]));
        }
        if(varstack_find(text, tpos, len) == -1) {
          *stacksize += sizeof(struct vm_vchar_t);
          *memsize += len+1;
        }
        tpos += len;
      }

#ifdef DEBUG
      printf("[STACK] VCHAR: %lu\n", sizeof(struct vm_vchar_t));
#endif
      nrblocks++;
    } else if(tolower(current) == 'e' && tolower(next) == 'l' &&
              pos+3 < *len &&
              (
                tolower(getval((*text)[pos+2])) == 's' &&
                tolower(getval((*text)[pos+3])) == 'e'
              ) && lexer_keyword_end((*text), *len, pos+4)
            ) {
      if(nrblocks < 32) {
        if((else_seen & (1U << nrblocks)) != 0) {
          logprintf_P(F("ERROR: only one 'else' is allowed in an 'if'"));
          return -1;
        }
        else_seen |= (1U << nrblocks);
      }
      nrtokens++;
      *bcsize += sizeof(struct vm_top_t);
#ifdef DEBUG
      printf("[BC] OP_JMP: %lu\n", sizeof(struct vm_top_t));
#endif
      pos+=4;
      setval((*text)[tpos], TELSE); tpos++;
    } else if(tolower(current) == 't' && tolower(next) == 'h' &&
              pos+3 < *len &&
              (
                tolower(getval((*text)[pos+2])) == 'e' &&
                tolower(getval((*text)[pos+3])) == 'n'
              ) && lexer_keyword_end((*text), *len, pos+4)
            ) {
      if(do_test == 1) {
        do_test = 0;
        *bcsize += sizeof(struct vm_top_t);
#ifdef DEBUG
        printf("[BC] OP_TEST: %lu\n", sizeof(struct vm_top_t));
#endif
      } else if(cond_active == 1 && cond_op == 1) {
        *bcsize += sizeof(struct vm_top_t);
#ifdef DEBUG
        printf("[BC] OP_TEST: %lu\n", sizeof(struct vm_top_t));
#endif
      }
      cond_active = 0;
      nrtokens++;
      pos+=4;
      setval((*text)[tpos], TTHEN); tpos++;
      lst_open = 0;
      ctx = TTHEN;
    } else if(tolower(current) == 'e' && tolower(next) == 'n' &&
              pos+2 < *len && tolower(getval((*text)[pos+2])) == 'd' &&
              lexer_keyword_end((*text), *len, pos+3)) {
      nrtokens++;
      pos+=3;
      nrblocks--;
      mmu_set_uint8(&(*text)[tpos], TEND); tpos++;
    } else if(tolower(current) == 'n' && tolower(next) == 'u' &&
              pos+3 < *len &&
              (
                tolower(getval((*text)[pos+2])) == 'l' &&
                tolower(getval((*text)[pos+3])) == 'l'
              ) && lexer_keyword_end((*text), *len, pos+4)
            ) {
      nrtokens++;
      *heapsize += sizeof(struct vm_vnull_t);

#ifdef DEBUG
      printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
#endif
      setval((*text)[tpos], VNULL); tpos++;
      pos+=4;
    } else if(current == ',') {
      nrtokens++;
      *heapsize += sizeof(struct vm_vnull_t);
      if(ctx != TCEVENT) {
        *bcsize += sizeof(struct vm_top_t);
      }

#ifdef DEBUG
      if(ctx != TCEVENT) {
        printf("[BC] OP_PUSH: %lu\n", sizeof(struct vm_top_t));
      }
      printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
#endif

      setval((*text)[tpos], TCOMMA); tpos++;
      pos++;
    } else if(current == '(' && nrouter > 0) {
      /* The first parentheses behind the `if` */
      nrouter--;
      outer_left++;
      pos++;
    } else if(current == ')' && outer_left > 0 && (int32_t)pos >= outer_in && (int32_t)pos <= outer_out) {
      pos++;
    } else if(current == '(') {
      if(nrhooks >= 0 && nrhooks < 32) {
        if(func_token_nr > 0 && func_token_nr == nrtokens) {
          call_mask |= (1UL << nrhooks);
        } else {
          call_mask &= ~(1UL << nrhooks);
        }
      }
      /* The '(' of a call: only whitespace is allowed between the name and the parenthesis */
      uint16_t fpos = l_func_pos;
      if(fpos > 0) {
        while(fpos < pos && isspace(getval((*text)[fpos]))) {
          fpos++;
        }
      }
      if((l_func_pos > 0 && fpos == pos) ||
         (pos+2 < *len && getval((*text)[pos+2]) != ')' &&
          lexer_const_group((*text), *len, pos) == 0)) {
        nrtokens++;
        setval((*text)[tpos], LPAREN); tpos++;
        l_lparen_pos = pos;
        if(nrhooks >= 0 && nrhooks < 32) {
          paren_mask |= (1UL << nrhooks);
        }
      } else {
        /*
         * A group that is dropped may not be empty: only a call can have
         * "()". Without this check "max(1 ())" and "(4 ())" lost the "()".
         */
        uint16_t k = pos+1;
        while(k < *len && isspace(getval((*text)[k]))) {
          k++;
        }
        if(k < *len && getval((*text)[k]) == ')') {
          logprintf_P(F("ERROR: Empty parentheses (%d)"), pos);
          return -1;
        }
        /*
         * A group of one character is dropped, so that character can only be a
         * number. Otherwise "$a(;)end" lost its parentheses and the ';' started
         * a statement in the middle of the group.
         */
        if(pos+2 < *len && getval((*text)[pos+2]) == ')' && !isdigit(getval((*text)[pos+1]))) {
          logprintf_P(F("ERROR: Unexpected token inside parentheses (%d)"), pos);
          return -1;
        }
        l_lparen_pos = 0;
        if(nrhooks >= 0 && nrhooks < 32) {
          paren_mask &= ~(1UL << nrhooks);
        }
      }
      nrhooks++;
      pos++;
    } else if(current == ')') {
      /*
       * The '(' of this ')' was written as token, unless it was dropped. Only the
       * parentheses without content, "()", are not written as a pair.
       */
      uint8_t lparen_written = (l_lparen_pos > 0);
      if(nrhooks > 0 && nrhooks <= 32) {
        lparen_written = ((paren_mask >> (nrhooks-1)) & 1UL) != 0;
      }
      if(lparen_written && (l_lparen_pos == 0 || (pos-l_lparen_pos) >= 2 || l_lparen_pos == l_func_pos)) {
        nrtokens++;
        setval((*text)[tpos], RPAREN); tpos++;
      }
      nrhooks--;
      if(nrhooks < 0) {
        /* FIXME */
        if((*len - pos) > 5) {
          logprintf_P(F("ERROR: missing matching '(' at '%.5s...'"), &(*text)[pos]);
        } else {
          logprintf_P(F("ERROR: missing matching '(' at '%.5s'"), &(*text)[pos]);
        }
        return -1;
      }
      pos++;
    } else if(current == '=' && next != '=') {
      nrtokens++;
      pos++;
      mmu_set_uint8(&(*text)[tpos], TASSIGN); tpos++;

      if(lst_open == 1 && lst_cnt > 1) {
        /*
         * "$a, $b = foo();": no value is pushed for the commas, the variables
         * take the values from the stack, and an OP_CLEAR drops what is left.
         */
        *bcsize = *bcsize + sizeof(struct vm_top_t) - (lst_cnt-1)*sizeof(struct vm_top_t);
        *heapsize -= (lst_cnt-1)*sizeof(struct vm_vnull_t);
      }
      lst_open = 0;
      ctx = TASSIGN;
      do_clear = 0;
    } else if(current == ';') {
      nrtokens++;
      pos++;
      setval((*text)[tpos], TSEMICOLON); tpos++;
      if(lst_open == 1) {
        /*
         * Only variables in front of the ';', the return value(s) of an event when
         * the `end` follows: OP_GETVAL and OP_PUSH for each of them and a temporary
         * slot in the heap instead of the OP_SETVAL.
         */
        uint16_t e = pos;
        while(e < *len && isspace(getval((*text)[e]))) { e++; }
        if((*len - e) >= 3 && tolower(getval((*text)[e])) == 'e' &&
           tolower(getval((*text)[e+1])) == 'n' && tolower(getval((*text)[e+2])) == 'd' &&
           lexer_keyword_end((*text), *len, e+3)) {
          *bcsize += sizeof(struct vm_top_t);
          *heapsize = *heapsize + sizeof(struct vm_vnull_t) - lst_unseen*sizeof(struct vm_vnull_t);
        }
        lst_open = 0;
        do_clear = 0;
      }
      if(do_clear == 1) {
        *bcsize += sizeof(struct vm_top_t);
#ifdef DEBUG
        printf("[BC] OP_CLEAR: %lu\n", sizeof(struct vm_top_t));
#endif
      }
      ctx = TSEMICOLON;
      do_clear = 1;
    } else {
      uint16_t a = 0, b = *len-(pos)-1;
      char chr = getval((*text)[a]);

      int16_t len1 = 0;
      int32_t fn = 0;
      for(a=(pos);a<*len;a++) {
        chr = getval((*text)[a]);
        if(chr == ' ' || chr == '(' || chr == ')' || chr == ',' || chr == ';') {
          b = a-(pos);
          break;
        }
      }
      /* Names are stored in a varstack entry, which has a one byte length */
      if(b > UINT8_MAX) {
        logprintf_P(F("ERROR: a name can be at most %d characters long"), UINT8_MAX);
        return -1;
      }
      char *cpy = (char *)MALLOC(b+1);
      if(cpy == NULL) {
        /* LCOV_EXCL_START*/
        OUT_OF_MEMORY;
        /* LCOV_EXCL_STOP*/
      }
      memset(cpy, 0, b+1);
      for(a=0;a<b;a++) {
        cpy[a] = getval((*text)[pos+a]);
      }

      if((fn = is_function((*text), &pos, b)) > -1) {
        /*
         * A function name without arguments, as in "$a = round;", would be
         * counted as a call below but is not one.
         */
        {
          uint16_t q = pos + b;
          while(q < *len && isspace(getval((*text)[q]))) {
            q++;
          }
          if(q >= *len || getval((*text)[q]) != '(') {
            logprintf_P(F("ERROR: Function '%s' needs parentheses"), cpy);
            FREE(cpy);
            return -1;
          }
        }
        *heapsize += sizeof(struct vm_vnull_t);
        *bcsize += sizeof(struct vm_top_t);
        *bcsize += sizeof(struct vm_top_t);

        if(ctx != TASSIGN) {
          ctx = TFUNCTION;
        }

#ifdef DEBUG
        printf("[BC] OP_PUSH: %lu\n", sizeof(struct vm_top_t));
        printf("[BC] OP_CALL: %lu\n", sizeof(struct vm_top_t));
        printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
#endif

        nrtokens++;
        setval((*text)[tpos], TFUNCTION); tpos++;
        setval((*text)[tpos], (fn >> 8) & 0xFF); tpos++;
        setval((*text)[tpos], fn & 0xFF); tpos++;
        if(ctx != TASSIGN) {
          do_clear = 1;
        }
        l_func_pos = pos+b;
        func_token_nr = nrtokens;
        pos += b;
      } else if((len1 = is_operator((*text), &pos, b)) > -1) {
        nrtokens++;
        if(nrhooks < 0 || nrhooks >= 32 || (call_mask & ((1UL << nrhooks) - 1)) == 0) {
          do_test = 0;
        }
        if(cond_active == 1 && nrhooks == 0) {
          if(rule_operators[len1].opcode >= OP_SUB && rule_operators[len1].opcode <= OP_MOD) {
            if(cond_op == 0) {
              cond_op = 1;
            }
          } else {
            cond_op = 2;
          }
        }
        *bcsize += sizeof(struct vm_top_t);
        *heapsize += sizeof(struct vm_vnull_t);

#ifdef DEBUG
        printf("[BC] OP_OP: %lu\n", sizeof(struct vm_top_t));
        printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
#endif
        pos += b;

        setval((*text)[tpos], TOPERATOR); tpos++;
        setval((*text)[tpos], len1); tpos++;
      } else if(rule_options.is_variable_cb != NULL && (len1 = rule_options.is_variable_cb(cpy, b)) > -1) {
        /*
         * Check for double vars
         */
        {
          uint16_t y = 0, start = 0, len = 0;
          uint8_t type = 0, match = 0;
          /*
           * Check if space for this variable
           * was already accounted for. However,
           * don't look past the tokens not
           * already parsed, because that is where
           * the actual unparsed rule lives. This
           * is exactly why we count the nr of
           * tokens while parsing.
           */
          while(lexer_peek(text, y, &type, &start, &len) >= 0 && ++y < nrtokens && match == 0) {
            if(type == TVAR) {
              uint16_t a = 0;
              if(len == len1) {
                for(a=0;a<len;a++) {
                  if(getval((*text)[start+1+a]) != getval((*text)[pos+a])) {
                    break;
                  }
                }
                if(a == len1) {
                  match = 1;
                }
              }
            }
          }

          if(match == 0) {
            if(varstack_find(text, pos, len1) == -1) {
              *stacksize += sizeof(struct vm_vchar_t);
              *memsize += len1+1;
            }
            if(ctx == TIF || ctx == TASSIGN) {
              do_clear = 0;
              *bcsize += sizeof(struct vm_top_t);
            }
            if(ctx == TSEMICOLON) {
              *bcsize += sizeof(struct vm_top_t);
            }
            if(ctx == TCEVENT) {
              do_clear = 0;
            }
            if(ctx == TTHEN || ctx == TCEVENT) {
              *bcsize += sizeof(struct vm_top_t);
            }
            *heapsize += sizeof(struct vm_vnull_t);
#ifdef DEBUG
            printf("[STACK] VCHAR: %lu\n", sizeof(struct vm_vchar_t));
            printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
            if(ctx == TIF || ctx == TASSIGN || ctx == TSEMICOLON) {
              printf("[BC] OP_SETVAL: %lu\n", sizeof(struct vm_top_t));
            }
            if(ctx == TTHEN || ctx == TCEVENT) {
              printf("[BC] OP_SETVAL: %lu\n", sizeof(struct vm_top_t));
            }
#endif
          } else {
            if(ctx == TIF) {
              *bcsize += sizeof(struct vm_top_t);
              *heapsize += sizeof(struct vm_vnull_t);

#ifdef DEBUG
              printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
              printf("[BC] OP_GETVAL: %lu\n", sizeof(struct vm_top_t));
#endif

            } else if(ctx == TASSIGN || ctx == TSEMICOLON) {
              do_clear = 0;
              *bcsize += sizeof(struct vm_top_t);
              if(ctx == TASSIGN) {
                /*
                 * A variable that is read on the right hand side of an
                 * assignment is loaded into its own heap slot, even when
                 * the variable was seen before. Without this "$a = $a" in
                 * a rule that already used $a overran the heap.
                 */
                *heapsize += sizeof(struct vm_vnull_t);
              }

#ifdef DEBUG
              printf("[BC] OP_SETVAL: %lu\n", sizeof(struct vm_top_t));
#endif

            } else if(ctx == TTHEN) {
              do_clear = 0;
              *bcsize += sizeof(struct vm_top_t);

#ifdef DEBUG
              printf("[BC] OP_SETVAL: %lu\n", sizeof(struct vm_top_t));
#endif

            } else if(ctx == TCEVENT) {
#ifdef DEBUG
              /* LCOV_EXCL_START*/
              printf("[BC] OP_SETVAL: %lu\n", sizeof(struct vm_top_t));
#endif
              *bcsize += sizeof(struct vm_top_t);
              /* LCOV_EXCL_STOP*/
            }
          }
          if(ctx == TFUNCTION || ctx == TEVENT) {
            *bcsize += sizeof(struct vm_top_t);

#ifdef DEBUG
            printf("[BC] OP_GETVAL: %lu\n", sizeof(struct vm_top_t));
#endif
          }
          if(ctx == TTHEN || ctx == TSEMICOLON) {
            /*
             * The variables at the start of a statement: "$a = 1;", "$a, $b = foo();"
             * or the return value(s) of an event "$a, $b; end". What they cost is
             * settled at the '=' or at the ';'.
             */
            if(lst_open == 0) {
              lst_open = 1;
              lst_cnt = 0;
              lst_unseen = 0;
            }
            if(lst_cnt < UINT8_MAX) {
              lst_cnt++;
            }
            if(match == 0 && lst_unseen < UINT8_MAX) {
              lst_unseen++;
            }
          }
        }

        setval((*text)[tpos], TVAR); tpos++;
        uint16_t a = 0;
        for(a=0;a<len1;a++) {
          setval((*text)[tpos+a], getval((*text)[pos+a]));
        }
        nrtokens++;
        tpos += len1;
        pos += len1;
      } else if(rule_options.is_event_cb != NULL && (len1 = rule_options.is_event_cb(cpy, b)) > -1) {
        nrtokens++;
        /*
         * The first characters that are not whitespace behind the name: "sub( )"
         * has no arguments either.
         */
        char start = 0, end = 0;
        {
          uint16_t k = pos+b;
          while(k < *len && isspace(getval((*text)[k]))) {
            k++;
          }
          if(k < *len) {
            start = getval((*text)[k]);
            k++;
            while(k < *len && isspace(getval((*text)[k]))) {
              k++;
            }
            if(k < *len) {
              end = getval((*text)[k]);
            }
          }
        }

        if(pos < *len) {
          lexer_parse_skip_characters((*text), *len, &pos);
        }
        int16_t s = pos;
        lexer_parse_string((*text), *len, &pos);

        if(!lexer_valid_name((*text), s, pos)) {
          logprintf_P(F("ERROR: invalid event name"));
          FREE(cpy);
          return -1;
        }

        {
          uint16_t len = pos - s;

          if(tpos >= s) {
            logprintf_P(F("ERROR: Missing whitespace in front of '%.5s'"), &(*text)[s]);
            FREE(cpy);
            return -1;
          }
          setval((*text)[tpos], TEVENT); tpos++;
          uint16_t a = 0;
          for(a=0;a<len;a++) {
            setval((*text)[tpos+a], getval((*text)[s+a]));
          }
          if(varstack_find(text, tpos, len) == -1) {
            *stacksize += sizeof(struct vm_vchar_t);
            *memsize += len+1;
          }
          l_func_pos = pos;
          func_token_nr = nrtokens;
          tpos += len;
        }

        *heapsize += sizeof(struct vm_vnull_t);
        *bcsize += sizeof(struct vm_top_t);

        if(!(start == '(' && end == ')')) {
          *bcsize += sizeof(struct vm_top_t);
        }

#ifdef DEBUG
        if(!(start == '(' && end == ')')) {
          printf("[BC] OP_PUSH: %lu\n", sizeof(struct vm_top_t));
        }
        printf("[BC] OP_CALL: %lu\n", sizeof(struct vm_top_t));
        printf("[HEAP] VNULL: %lu\n", sizeof(struct vm_vnull_t));
#endif
        if(ctx != TASSIGN) {
          do_clear = 1;
          ctx = TEVENT;
        }
      } else {
        if((*len - pos) > 5) {
          logprintf_P(F("ERROR: unknown token '%.5s...'"), &(*text)[pos]);
        } else {
          logprintf_P(F("ERROR: unknown token '%.5s'"), &(*text)[pos]);
        }
        FREE(cpy);
        return -1;
      }
      FREE(cpy);
    }

    if(nrblocks == 0) {
      if(nrhooks > 0) {
        /* FIXME */
        logprintf_P(F("ERROR: missing matching ')'"), &(*text)[pos]);
        return -1;
      }

      nrtokens++;
      *bcsize += sizeof(struct vm_top_t);
#ifdef DEBUG
      printf("[BC] OP_RET: %lu\n", sizeof(struct vm_top_t));
#endif

      setval((*text)[tpos], TEOF); tpos++;

      uint16_t oldpos = pos;
      if(pos < *len) {
        lexer_parse_skip_characters((*text), *len, &pos);
      }
      if(*len == pos) {
        return 0;
      }

      *len = oldpos;
      return 0;
    }
    if(pos < *len) {
      lexer_parse_skip_characters((*text), *len, &pos);
    }
  }

  if(nrhooks > 0) {
    /* FIXME */
    logprintf_P(F("ERROR: missing matching ')'"), &(*text)[pos]);
    return -1;
  }

  *bcsize += sizeof(struct vm_top_t);
#ifdef DEBUG
  printf("[BC] OP_RET: %lu\n", sizeof(struct vm_top_t));
#endif
  setval((*text)[tpos], TEOF); tpos++;

  return 0;
}

/*
 * Reference counting of strings. A string that is returned by a function or
 * read from a variable is referenced by every stack entry and every heap slot
 * that points to it. The string is released when the last reference is
 * dropped, so a string that is still needed can't be recycled by the next
 * function call, as in concat(concat('x', 1), concat('y', 2)).
 */
static void varstack_ref_at(uint16_t pos) {
  /*
   * The position comes from a pointer that was made from the variable stack,
   * so this does not happen. It protects against a wrong pointer in the
   * bytecode.
   */
  /* LCOV_EXCL_START*/
  if(varstack == NULL || (uint32_t)pos + sizeof(struct vm_vchar_t) > getval(varstack->nrbytes)) {
    return;
  }
  /* LCOV_EXCL_STOP*/
  struct vm_vchar_t *node = (struct vm_vchar_t *)&varstack->buffer[pos];
  if(gettype(varstack->buffer[pos]) == VCHAR && getval(node->fixed) == 0 && getval(node->ref) < 255) {
    setval(node->ref, getval(node->ref)+1);
  }
}

static void varstack_unref_at(uint16_t pos) {
  /*
   * The position comes from a pointer that was made from the variable stack,
   * so this does not happen. It protects against a wrong pointer in the
   * bytecode.
   */
  /* LCOV_EXCL_START*/
  if(varstack == NULL || (uint32_t)pos + sizeof(struct vm_vchar_t) > getval(varstack->nrbytes)) {
    return;
  }
  /* LCOV_EXCL_STOP*/
  struct vm_vchar_t *node = (struct vm_vchar_t *)&varstack->buffer[pos];
  if(gettype(varstack->buffer[pos]) == VCHAR && getval(node->fixed) == 0 && getval(node->ref) > 0) {
    setval(node->ref, getval(node->ref)-1);
    if(getval(node->ref) == 0) {
#if defined(DEBUG) || defined(COVERALLS)
      memused -= getval(node->len)+1;
#endif
      FREE(node->value);
      node->value = NULL;
      setval(node->len, 0);
    }
  }
}

static uint32_t vm_stack_push(uint16_t pos, unsigned char *in) {
  uint8_t type = 0, i = 0;
  uint16_t size = 0, ret = 0;

  ret = getval(stack->nrbytes);

  if((uint32_t)ret + rule_max_var_bytes() > stack_capacity) {
    stack_overflow = 1;
    return ret;
  }

  type = gettype(in[0]);

#ifdef DEBUG
  printf("%s %d %d\n", __FUNCTION__, __LINE__, ret);
#endif

  size = ret+rule_max_var_bytes();
  setval(stack->nrbytes, size);
  setval(stack->bufsize, MAX(getval(stack->bufsize), size));

  if(type == VCHAR) {
    struct vm_vptr_t *value = (struct vm_vptr_t *)&stack->buffer[ret];
    setval(value->type, VPTR);
    setval(value->value, pos/sizeof(struct vm_top_t));
    varstack_ref_at(pos);
  } else {
    for(i=0;i<4;i++) {
      setval(stack->buffer[ret+i], getval(in[i]));
    }
    if(type == VPTR) {
      /* The result of a call that is kept in a heap slot. */
      varstack_ref_at(getval(((struct vm_vptr_t *)in)->value)*sizeof(struct vm_top_t));
    }
  }

  return ret;
}


static uint16_t vm_stack_del(uint16_t idx) {
#ifdef DEBUG
  printf("%s %d %d\n", __FUNCTION__, __LINE__, idx);
#endif

  uint16_t ret = rule_max_var_bytes(), i = 0;
  uint16_t nrbytes = getval(stack->nrbytes);
  if(getval(stack->buffer[idx]) == VPTR) {
    struct vm_vptr_t *node = (struct vm_vptr_t *)&stack->buffer[idx];
    varstack_unref_at(getval(node->value)*sizeof(struct vm_top_t));
  }
  for(i=0;i<nrbytes-idx-ret;i++) {
    setval(stack->buffer[idx+i], getval(stack->buffer[idx+ret+i]));
  }

  nrbytes -= ret;

  setval(stack->nrbytes, nrbytes);
  setval(stack->bufsize, MAX(getval(stack->bufsize), nrbytes));

  return ret;
}

/*
 * Empty the stack and drop the references of the strings on it.
 */
static void vm_stack_clear(void) {
  uint16_t size = getval(stack->nrbytes);
  for(uint16_t i=4;i<size;i+=rule_max_var_bytes()) {
    if(getval(stack->buffer[i]) == VPTR) {
      struct vm_vptr_t *node = (struct vm_vptr_t *)&stack->buffer[i];
      varstack_unref_at(getval(node->value)*sizeof(struct vm_top_t));
    }
  }
  memset(stack->buffer, 0, getval(stack->bufsize));
  setval(stack->nrbytes, 4);
}

/*
 * A heap slot that holds the string result of a call references that string
 * until the slot is overwritten. The new string is referenced first, because
 * it can be the string the slot already points to.
 */
static void vm_heap_setptr(struct vm_vptr_t *slot, uint16_t value) {
  uint8_t oldtype = gettype(slot->type);
  uint16_t oldvalue = getval(slot->value);
  varstack_ref_at(value*sizeof(struct vm_top_t));
  if(oldtype == VPTR) {
    varstack_unref_at(oldvalue*sizeof(struct vm_top_t));
  }
  setval(slot->type, VPTR);
  setval(slot->value, value);
}

/*
 * Drop the strings the heap slots of a rule that is done still reference.
 */
static void vm_heap_release(struct rules_t *obj) {
  uint16_t size = getval(obj->heap->nrbytes);
  for(uint16_t i=4;i<size;i+=rule_max_var_bytes()) {
    if(gettype(obj->heap->buffer[i]) == VPTR) {
      struct vm_vptr_t *slot = (struct vm_vptr_t *)&obj->heap->buffer[i];
      varstack_unref_at(getval(slot->value)*sizeof(struct vm_top_t));
      setval(slot->type, VNULL);
      setval(slot->value, 0);
    }
  }
}

/*
 * A heap slot is reused for the result of other operations. Drop the string it
 * references before that value is overwritten.
 */
static void vm_heap_drop(struct rules_t *obj, uint16_t a) {
  if(gettype(obj->heap->buffer[a]) == VPTR) {
    struct vm_vptr_t *slot = (struct vm_vptr_t *)&obj->heap->buffer[a];
    varstack_unref_at(getval(slot->value)*sizeof(struct vm_top_t));
    setval(slot->type, VNULL);
    setval(slot->value, 0);
  }
}

static int16_t vm_val_pos(int8_t pos) {
  if(pos < 0) {
    return (((pos*-1)-1)*rule_max_var_bytes())+4;
  } else if(pos == 0) {
    return 4;
  } else {
    return ((pos-1)*rule_max_var_bytes())+4;
  }
}

/*
 * The offset of a value in the heap is a number of bytes, not a slot number.
 * It was passed as an int8_t, so from the 32nd heap slot on (offset 128) the
 * offset wrapped around to a negative number and the slot number came out
 * positive: a constant then looked like the result of a math operation, and
 * the bytecode of the rule was wrong ("FATAL: Internal error in rule_run_impl"
 * for a sum of 31 different numbers, or a rotation that never ended).
 *
 * The slot number is stored in one byte of the bytecode: slot -128 is the
 * last one that can be addressed.
 */
#define VM_HEAP_SLOT_MIN INT8_MIN

static int32_t vm_val_posr(int16_t pos) {
  return ((pos-4)/rule_max_var_bytes()*-1)-1;
}

uint8_t rules_type(int8_t pos) {
  int16_t offset = vm_val_pos(pos);
  if(pos < 0) {
    offset = getval(stack->nrbytes)-offset;
  }
  if(offset >= 4) {
    if(getval(stack->buffer[offset]) == VPTR) {
      return VCHAR;
    } else {
      return getval(stack->buffer[offset]) & 0x1F;
    }
  } else {
    return 0;
  }
}

void rules_pushnil(void) {
  unsigned char *val = (unsigned char *)MALLOC(rule_max_var_bytes());
  if(val == NULL) {
    /* LCOV_EXCL_START*/
    OUT_OF_MEMORY
    /* LCOV_EXCL_STOP*/
  }
  memset(val, 0, rule_max_var_bytes());
  struct vm_vnull_t *node = (struct vm_vnull_t *)val;
  node->type = VNULL;

  vm_stack_push(0, val);
  FREE(val);
}

void rules_pushinteger(int nr) {
  unsigned char *val = (unsigned char *)MALLOC(rule_max_var_bytes());
  if(val == NULL) {
    /* LCOV_EXCL_START*/
    OUT_OF_MEMORY
    /* LCOV_EXCL_STOP*/
  }
  memset(val, 0, rule_max_var_bytes());
  struct vm_vinteger_t *node = (struct vm_vinteger_t *)val;
  node->type = VINTEGER;
  setval(node->value[0], ((uint32_t)nr >> 16) & 0xFF);
  setval(node->value[1], ((uint32_t)nr >> 8) & 0xFF);
  setval(node->value[2], ((uint32_t)nr) & 0xFF);

  vm_stack_push(0, val);
  FREE(val);
}

void rules_pushfloat(float nr) {
  float f = float32to27(nr);
  uint32_t x = 0;
  float2uint32(f, &x);

  unsigned char *val = (unsigned char *)MALLOC(rule_max_var_bytes());
  if(val == NULL) {
    /* LCOV_EXCL_START*/
    OUT_OF_MEMORY
    /* LCOV_EXCL_STOP*/
  }
  memset(val, 0, rule_max_var_bytes());
  struct vm_vfloat_t *node = (struct vm_vfloat_t *)val;

  setval(node->type, VFLOAT | ((((uint32_t)x >> 29) & 0x7) << 5));
  setval(node->value[0], ((uint32_t)x >> 21) & 0xFF);
  setval(node->value[1], ((uint32_t)x >> 13) & 0xFF);
  setval(node->value[2], ((uint32_t)x >> 5) & 0xFF);

  vm_stack_push(0, val);
  FREE(val);
}

void rules_pushstring(char *str) {
  uint16_t c = varstack_add(&str, 0, strlen(str), 0);
  assert(c >= 0);

  unsigned char *val = (unsigned char *)MALLOC(rule_max_var_bytes());
  if(val == NULL) {
    /* LCOV_EXCL_START*/
    OUT_OF_MEMORY
    /* LCOV_EXCL_STOP*/
  }
  memset(val, 0, rule_max_var_bytes());
  struct vm_vptr_t *node = (struct vm_vptr_t *)val;

  setval(node->type, VPTR);
  setval(node->value, c/sizeof(struct vm_top_t));

  vm_stack_push(0, val);
  FREE(val);
}

/*
 * The host usually passes the pointer it got from rules_tostring(), which is
 * the string of the entry itself. Comparing pointers is much cheaper than
 * comparing the contents of every entry.
 */
static int32_t varstack_find_ptr(const char *str) {
  uint32_t a = varstack->nrbytes;
  for(uint32_t i=0;i<a;i++) {
    if(gettype(varstack->buffer[i]) == VCHAR) {
      struct vm_vchar_t *old = (struct vm_vchar_t *)&varstack->buffer[i];
      if(old->value == str) {
        return i;
      }
      i += sizeof(struct vm_vchar_t)-1;
    }
  }
  return -1;
}

static int32_t varstack_find_str(const char *str) {
  int32_t c = varstack_find_ptr(str);
  if(c == -1) {
    /* A copy of the string, so compare the contents. */
    c = varstack_find((char **)&str, 0, strlen(str));
  }
  return c;
}

void rules_ref(const char *str) {
  /* rules_tostring() returns NULL when the stack doesn't hold a string */
  if(str == NULL || varstack == NULL) {
    return;
  }
  int32_t c = varstack_find_str(str);
  if(c == -1) {
    return;
  }

  struct vm_vchar_t *node = (struct vm_vchar_t *)&varstack->buffer[c];
  if(getval(node->fixed) == 0) {
    setval(node->ref, getval(node->ref)+1);
  }
}

void rules_unref(const char *str) {
  if(str == NULL || varstack == NULL) {
    return;
  }
  int32_t c = varstack_find_str(str);
  if(c == -1) {
    return;
  }

  struct vm_vchar_t *node = (struct vm_vchar_t *)&varstack->buffer[c];
  if(getval(node->fixed) == 0 && getval(node->ref) > 0) {
    setval(node->ref, getval(node->ref)-1);
    if(getval(node->ref) == 0) {
      FREE(node->value);
#if defined(DEBUG) || defined(COVERALLS)
      memused -= node->len+1;
#endif
      node->value = NULL;
      setval(node->len, 0);
    }
  }
}

const char *rules_tostring(int8_t pos) {
  int16_t offset = vm_val_pos(pos);
  if(pos < 0) {
    offset = getval(stack->nrbytes)-offset;
  }
  if(offset >= 4) {
    if(getval(stack->buffer[offset]) == VPTR) {
      struct vm_vptr_t *node = (struct vm_vptr_t *)&stack->buffer[offset];
      uint16_t pos = getval(node->value)*sizeof(struct vm_top_t);
      struct vm_vchar_t *var = (struct vm_vchar_t *)&varstack->buffer[pos];

      return (const char *)var->value;
    }
  }
  return NULL;
}

int rules_tointeger(int8_t pos) {
  int16_t offset = vm_val_pos(pos);
  if(pos < 0) {
    offset = getval(stack->nrbytes)-offset;
  }
  if(offset >= 4) {
    if(getval(stack->buffer[offset]) == VINTEGER) {
      struct vm_vinteger_t *node = (struct vm_vinteger_t *)&stack->buffer[offset];
      int val = 0;
      val |= getval(node->value[0]) << 16;
      val |= getval(node->value[1]) << 8;
      val |= getval(node->value[2]);

      /*
       * Correctly restore sign
       */
      if(val & RULES_INTEGER_SIGN_BIT) {
        val |= RULES_INTEGER_SIGN_EXTEND_MASK;
      }

      return val;
    }
  }
  return 0;
}

float rules_tofloat(int8_t pos) {
  int16_t offset = vm_val_pos(pos);
  if(pos < 0) {
    offset = getval(stack->nrbytes)-offset;
  }
  if(offset >= 4) {
    if((getval(stack->buffer[offset]) & 0x1F) == VFLOAT) {
      struct vm_vfloat_t *node = (struct vm_vfloat_t *)&stack->buffer[offset];
      uint32_t val = 0;

      val |= (getval(node->type) >> 5) << 29;
      val |= getval(node->value[0]) << 21;
      val |= getval(node->value[1]) << 13;
      val |= getval(node->value[2]) << 5;

      float f = 0;
      uint322float(val, &f);

      return f;
    }
  }
  return 0;
}

uint8_t rules_gettop(void) {
  return (getval(stack->nrbytes)-4) / rule_max_var_bytes();
}

void rules_remove(int8_t pos) {
  int16_t offset = vm_val_pos(pos);
  if(pos < 0) {
    offset = getval(stack->nrbytes)-offset;
  }
  vm_stack_del(offset);
}

static uint16_t bc_parent(struct rules_t *obj, uint8_t type, int16_t a, int16_t b, int16_t c) {
  uint16_t ret = 0, size = 0;
  ret = getval(obj->bc.nrbytes);

  size = ret+sizeof(struct vm_top_t);

  if(size > getval(obj->bc.bufsize)) {
    /* LCOV_EXCL_START*/
    logprintf_P(F("FATAL #%d: bytecode larger than predicted"), __LINE__);
#if defined(DEBUG) || defined(COVERALLS)
    assert(size <= getval(obj->bc.bufsize));
#endif
    bc_overflow = 1;
    /*
     * The callers use the position that is returned to change the opcode
     * afterwards. Return a position that lies inside the buffer, the rule is
     * refused when the parser is done with it.
     */
    return 0;
    /* LCOV_EXCL_STOP*/
  }
  struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[ret];
  setval(node->type, type);
  setval(node->a, a);
  setval(node->b, b);
  setval(node->c, c);
  setval(obj->bc.nrbytes, size);

  return ret;
}

int32_t bc_before(uint16_t step) {
  int32_t i = step;

  i -= sizeof(struct vm_top_t);

  if(i < 0) {
    return -1;
  }
  return i;
}

int32_t bc_next(struct rules_t *obj, uint16_t step) {
  uint16_t i = step;
  uint16_t nrbytes = getval(obj->bc.nrbytes);

  i += sizeof(struct vm_top_t);

  if(i >= nrbytes) {
    return -1;
  }
  return i;
}

void bc_group(struct rules_t *obj, uint16_t start, uint16_t end) {
  uint16_t i = 0;

  if(start < end) {
    if(++group > 2) {
      group = 1;
    }
    for(i=start;i<end;i = bc_next(obj, i)) {
      set_group(obj->bc.buffer[i], group);
    }
  }
}

static int32_t vm_heap_push(struct rules_t *obj, uint8_t type, char **text, uint16_t start, uint16_t len, uint8_t forced) {
  uint16_t size = 0, ret = 0;
  uint16_t i = 0;

  ret = getval(obj->heap->nrbytes);

#ifdef DEBUG
  printf("%s %d %d\n", __FUNCTION__, __LINE__, ret);
#endif

  switch(type) {
    case TNUMBER:
    case TNUMBER1:
    case TNUMBER2:
    case TNUMBER3: {
      char tmp = 0;
      float var = 0;
      tmp = getval((*text)[start+1+len]);
      setval((*text)[start+1+len], 0);
      char *cpy = (char *)MALLOC(len+1);
      if(cpy == NULL) {
        /* LCOV_EXCL_START*/
        OUT_OF_MEMORY;
        /* LCOV_EXCL_STOP*/
      }
      memset(cpy, 0, len+1);
      for(uint16_t x=0;x<len;x++) {
        cpy[x] = (char)getval((*text)[start+1+x]);
      }
      var = atof(cpy);
      FREE(cpy);
      setval((*text)[start+1+len], tmp);

      float nr = 0;
      if(modff(var, &nr) == 0) {
        for(i=4;i<ret;i+=rule_max_var_bytes()) {
          if(gettype(obj->heap->buffer[i]) == VINTEGER) {
            struct vm_vinteger_t *old = (struct vm_vinteger_t *)&obj->heap->buffer[i];
            if(
              getval(old->value[0]) == (((uint32_t)var >> 16) & 0xFF) &&
              getval(old->value[1]) == (((uint32_t)var >> 8) & 0xFF) &&
              getval(old->value[2]) == (((uint32_t)var) & 0xFF)
            ) {
              return i;
            }
          }
        }

        size = ret+rule_max_var_bytes();
        struct vm_vinteger_t *value = (struct vm_vinteger_t *)&obj->heap->buffer[ret];
        setval(value->type, VINTEGER);
        setval(value->value[0], ((uint32_t)var >> 16) & 0xFF);
        setval(value->value[1], ((uint32_t)var >> 8) & 0xFF);
        setval(value->value[2], ((uint32_t)var) & 0xFF);

        setval(obj->heap->nrbytes, size);
        setval(obj->heap->bufsize, size);
      } else {
        float f = float32to27(var);
        uint32_t x = 0;
        float2uint32(f, &x);

        for(i=4;i<ret;i+=rule_max_var_bytes()) {
          if(gettype(obj->heap->buffer[i]) == VFLOAT) {
            struct vm_vfloat_t *old = (struct vm_vfloat_t *)&obj->heap->buffer[i];

            if(
              ((getval(old->type) & 0xE0) >> 5) == (((uint32_t)x >> 29) & 0x7) &&
              getval(old->value[0]) == (((uint32_t)x >> 21) & 0xFF) &&
              getval(old->value[1]) == (((uint32_t)x >> 13) & 0xFF) &&
              getval(old->value[2]) == (((uint32_t)x >> 5) & 0xFF)
            ) {
              return i;
            }
          }
        }

        size = ret+rule_max_var_bytes();
        struct vm_vfloat_t *value = (struct vm_vfloat_t *)&obj->heap->buffer[ret];

        setval(value->type, VFLOAT | ((((uint32_t)x >> 29) & 0x7) << 5));
        setval(value->value[0], ((uint32_t)x >> 21) & 0xFF);
        setval(value->value[1], ((uint32_t)x >> 13) & 0xFF);
        setval(value->value[2], ((uint32_t)x >> 5) & 0xFF);

        setval(obj->heap->nrbytes, size);
        setval(obj->heap->bufsize, size);
      }
    } break;
    case VINTEGER: {
      uint32_t val = 0;
      val |= (getval((*text)[start+1]) & 0xFF) << 24;
      val |= (getval((*text)[start+2]) & 0xFF) << 16;
      val |= (getval((*text)[start+3]) & 0xFF) << 8;
      val |= (getval((*text)[start+4]) & 0xFF);

      for(i=4;i<ret;i+=rule_max_var_bytes()) {
        if(gettype(obj->heap->buffer[i]) == VINTEGER) {
          struct vm_vinteger_t *old = (struct vm_vinteger_t *)&obj->heap->buffer[i];
          if(
            getval(old->value[0]) == ((val >> 16) & 0xFF) &&
            getval(old->value[1]) == ((val >> 8) & 0xFF) &&
            getval(old->value[2]) == (val & 0xFF)
          ) {
            return i;
          }
        }
      }

      size = ret+rule_max_var_bytes();

      struct vm_vinteger_t *value = (struct vm_vinteger_t *)&obj->heap->buffer[ret];
      setval(value->type, VINTEGER);

      setval(value->value[0], ((uint32_t)val >> 16) & 0xFF);
      setval(value->value[1], ((uint32_t)val >> 8) & 0xFF);
      setval(value->value[2], ((uint32_t)val) & 0xFF);

      setval(obj->heap->nrbytes, size);
      setval(obj->heap->bufsize, size);
    } break;
    case VFLOAT: {
      uint32_t tmp = 0;

      tmp |= (getval((*text)[start+1]) & 0xFF) << 24;
      tmp |= (getval((*text)[start+2]) & 0xFF) << 16;
      tmp |= (getval((*text)[start+3]) & 0xFF) << 8;
      tmp |= (getval((*text)[start+4]) & 0xFF);

      for(i=4;i<ret;i+=rule_max_var_bytes()) {
        if(gettype(obj->heap->buffer[i]) == VFLOAT) {
          struct vm_vfloat_t *old = (struct vm_vfloat_t *)&obj->heap->buffer[i];
          if(
              ((getval(old->type) & 0xE0) >> 5) == (((uint32_t)tmp >> 29) & 0x7) &&
              getval(old->value[0]) == (((uint32_t)tmp >> 21) & 0xFF) &&
              getval(old->value[1]) == (((uint32_t)tmp >> 13) & 0xFF) &&
              getval(old->value[2]) == (((uint32_t)tmp >> 5) & 0xFF)
            ) {
            return i;
          }
        }
      }

      size = ret+rule_max_var_bytes();
      struct vm_vfloat_t *value = (struct vm_vfloat_t *)&obj->heap->buffer[ret];

      setval(value->type, VFLOAT | ((((uint32_t)tmp >> 29) & 0x7) << 5));
      setval(value->value[0], ((uint32_t)tmp >> 21) & 0xFF);
      setval(value->value[1], ((uint32_t)tmp >> 13) & 0xFF);
      setval(value->value[2], ((uint32_t)tmp >> 5) & 0xFF);

      setval(obj->heap->nrbytes, size);
      setval(obj->heap->bufsize, size);
    } break;
    case VNULL: {
      size = ret+rule_max_var_bytes();

      if(forced == 0) {
        for(i=4;i<ret;i+=rule_max_var_bytes()) {
          if(gettype(obj->heap->buffer[i]) == VNULL) {
            /*
             * A literal NULL (start 1) reuses a slot of group 1 and a
             * temporary (start 0) a slot of group 0. Only literals are pushed
             * without being forced, so no test or rule gets to the second one.
             */
            if((start == 1 && get_group(obj->heap->buffer[i]) > 0) ||
               /* LCOV_EXCL_START*/
               (start == 0 && get_group(obj->heap->buffer[i]) == 0)) {
               /* LCOV_EXCL_STOP*/
              return i;
            }
          }
        }
      }

      struct vm_vnull_t *value = (struct vm_vnull_t *)&obj->heap->buffer[ret];
      setval(value->type, VNULL);
      setval(obj->heap->nrbytes, size);
      setval(obj->heap->bufsize, size);
      if(start == 1) {
        set_group(obj->heap->buffer[ret], 1);
      }
    } break;
    /* LCOV_EXCL_START*/
    default: {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      return -1;
    } break;
    /* LCOV_EXCL_STOP*/
  }

  return ret;
}

static int32_t vm_heap_next(struct rules_t *obj, uint8_t type, uint8_t skip) {
  uint16_t ret = 0, cnt = 0;
  uint16_t i = 0;

  ret = getval(obj->heap->nrbytes);

#ifdef DEBUG
  printf("%s %d %d\n", __FUNCTION__, __LINE__, ret);
#endif

  switch(type) {
    case VNULL: {
      for(i=4;i<ret;i+=rule_max_var_bytes()) {
        /*
         * Only group 0 slots are temporary slots. A literal
         * NULL constant is a VNULL slot in group 1 and must
         * not be counted, else the skip count is off by one
         * and two values get the same slot.
         */
        if(gettype(obj->heap->buffer[i]) == VNULL &&
           get_group(obj->heap->buffer[i]) == 0) {
          if(cnt >= skip) {
            return i;
          }
          cnt++;
        }
      }
    } break;
    /* LCOV_EXCL_START*/
    default: {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      return -1;
    } break;
    /* LCOV_EXCL_STOP*/
  }

  return -1;
}

static int32_t bc_whatfirst(char **text, uint16_t pos, uint8_t token) {
  uint16_t start = 0, len = 0, has_paren = 0, last_paren = -1;
  uint8_t type = 0;
  int8_t nrhooks = 0;

  while(1) {
    /*
     * Start looking for the furthest
     * nestable token, so we can cache
     * it first.
     */
    /* LCOV_EXCL_START*/
    if(lexer_peek(text, pos, &type, &start, &len) < 0) {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      break;
    }
    /* LCOV_EXCL_STOP*/
    if(type == TEOF || type == token) {
      break;
    }
    if(type == LPAREN) {
      nrhooks++;
      if(pos > has_paren) {
        has_paren = pos;
      }
    }
    if(type == RPAREN) {
      break;
    }
    pos++;
  }
  pos--;
  nrhooks = 0;
  last_paren = has_paren;
  /*
   * Walking back is only done to find the group that encloses the token, so it
   * is only needed when a group was seen. Without one the walk always ran down
   * to the first token for nothing, and every lexer_peek() of that walk starts
   * at the first token again.
   */
  while(has_paren > 0) {
    /* LCOV_EXCL_START*/
    if(lexer_peek(text, pos, &type, &start, &len) < 0) {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      break;
    }
    /* LCOV_EXCL_STOP*/
    /*
     * The first token is an 'if' or an 'on' and the parentheses are balanced,
     * so the matching '(' is found before this. It stops pos from running
     * below zero.
     */
    /* LCOV_EXCL_START*/
    if(pos == 0) {
      break;
    }
    /* LCOV_EXCL_STOP*/
    if(type == LPAREN) {
      nrhooks--;
    }
    if(has_paren > 0 && nrhooks < 0) {
      has_paren = last_paren;
      break;
    }
    pos--;
  }
  if(has_paren > 0) {
    /* LCOV_EXCL_START*/
    if(lexer_peek(text, has_paren-1, &type, &start, &len) < 0) {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      return -1;
    }
    /* LCOV_EXCL_STOP*/

    if(type == TFUNCTION || type == TEVENT) {
      has_paren--;
    }
  }

  return has_paren;
}

static int8_t bc_assign_slots(struct rules_t *obj) {
  int32_t a = 0, c = 0;
  uint16_t start = 0, end = 0;
  uint8_t vars = 0, min = 0, max = 0, changed = 0;

  while(1) {
    vars = 0, min = 0, max = 0, a = 0, c = 0, start = 0;
    for(a=end;a<getval(obj->bc.nrbytes);a = bc_next(obj, a)) {
      if(gettype(obj->bc.buffer[a]) != OP_JMP) {
        break;
      }
    }
    end = a;
    start = end;

    for(a=end;a<getval(obj->bc.nrbytes);a = bc_next(obj, a)) {
      if(a == -1) {
        return 0;
      }
      struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[a];
      if(max == 0) {
        /*
         * The number of a pushed string (c is VM_VALUE_STRING) is a position in the variable
         * stack, and can be larger than 127.
         */
        if(((int8_t)getval(node->a) > 0 || (gettype(obj->bc.buffer[a]) == OP_PUSH && getval(node->c) == VM_VALUE_STRING)) &&
           gettype(obj->bc.buffer[a]) != OP_JMP &&
           gettype(obj->bc.buffer[a]) != OP_SETVAL) {
          if(!(gettype(obj->bc.buffer[a]) == OP_PUSH && getval(node->c) == VM_VALUE_STRING)) {
            max = MAX(max, (int8_t)getval(node->a));
          } else {
            max = 1;
          }
          start = a;
        }
      } else {
        if(gettype(obj->bc.buffer[a]) != OP_JMP &&
           gettype(obj->bc.buffer[a]) != OP_SETVAL &&
           !(gettype(obj->bc.buffer[a]) == OP_PUSH && getval(node->c) == VM_VALUE_STRING)
          ) {
          max = MAX(max, (int8_t)getval(node->a));
        }
        if(((c = bc_before(a)) >= 0) &&
           ((((int8_t)getval(node->a) < 0 && gettype(obj->bc.buffer[a]) != OP_PUSH && gettype(obj->bc.buffer[a]) != OP_SETVAL)) ||
           gettype(obj->bc.buffer[a]) == OP_JMP ||
           gettype(obj->bc.buffer[a]) == OP_TEST ||
           gettype(obj->bc.buffer[a]) == OP_RET)) {
          end = c;
          break;
        } else if(gettype(obj->bc.buffer[a]) == OP_SETVAL ||
                  gettype(obj->bc.buffer[a]) == OP_CLEAR) {
          /*
           * An assignment or a call statement closes an
           * independent statement. Without this split the
           * temporary slot counter of the next pass runs
           * negative over several statements and collides
           * with the heap slots of constants
           * (heishamon/HeishaMon#1006).
           */
          end = a;
          break;
        }
      }
    }

    vars = max*2;
    min = vars;

    /*
     * Number the temporary results of this statement.
     *
     * Every operation that produces a result (a variable load, a math
     * operation, a call that returns a value) carries the number of its
     * position. They are handed a slot one by one, in the order of the
     * operations: a result takes the lowest slot that no earlier result still
     * needs, and the operations that read it get the same number. The numbers
     * of the slots count down from vars; they are higher than every number of a
     * position, so a number that is renamed can never be mistaken for a number
     * that is not renamed yet.
     *
     * A slot is still needed behind an operation when
     * - a later operation reads it, or
     * - it holds a result that can be a string, and it was pushed as an argument
     *   and no call has taken the arguments yet. A call takes everything that
     *   was pushed, and its result can use the slot of an argument. The result
     *   of a math operation is a number: a push copies it, so it is free again.
     *
     * The slot of an operand that is read for the last time by an operation is
     * free for the result of that operation. An OP_TEST reads the first slot of
     * the statement in front of it, so it is numbered like a result of its own.
     * The order of the operations does not matter for the outcome, only the
     * order in which results are made and read.
     *
     * min is the lowest number that is in use.
     */
    if(max > 63) {
      logprintf_P(F("ERROR: Expression too complex (%d)"), max);
      return -1;
    }
    for(a=start;a<=end;a = bc_next(obj, a)) {
      /*
       * 'end' is an operation of this statement, so the operations up to it
       * are all valid. This stops a wrong operation in the bytecode from
       * becoming an index.
       */
      /* LCOV_EXCL_START*/
      if(a == -1) {
        break;
      }
      /* LCOV_EXCL_STOP*/

      struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[a];
      int8_t d = (int8_t)getval(x->a);

      if(!(gettype(x->type) == OP_GETVAL || is_op_and_math(gettype(x->type)) ||
           ((gettype(x->type) == OP_CALL || gettype(x->type) == OP_TEST) && d > 0))) {
        continue;
      }

      uint8_t s = 0;
      int8_t n = 0;
      int32_t k = 0, q = 0;
      uint8_t busy = 1;
      while(busy == 1) {
        n = (int8_t)(vars - s);
        busy = 0;
        for(k=bc_next(obj, a);busy == 0 && k != -1 && k<=end;k = bc_next(obj, k)) {
          struct vm_top_t *y = (struct vm_top_t *)&obj->bc.buffer[k];
          if(is_op_and_math(gettype(y->type))) {
            busy = ((int8_t)getval(y->b) == n || (int8_t)getval(y->c) == n);
          } else if(gettype(y->type) == OP_SETVAL && getval(y->c) == VM_VALUE_HEAP) {
            busy = ((int8_t)getval(y->b) == n);
          } else if(gettype(y->type) == OP_PUSH && getval(y->c) == VM_VALUE_HEAP) {
            busy = ((int8_t)getval(y->a) == n);
          }
        }
        for(k=start;busy == 0 && k<a;k = bc_next(obj, k)) {
          struct vm_top_t *y = (struct vm_top_t *)&obj->bc.buffer[k];
          if(gettype(y->type) == OP_PUSH && getval(y->c) == VM_VALUE_HEAP && (int8_t)getval(y->a) == n) {
            busy = 1;
            for(q=bc_next(obj, k);q != -1 && q<=a;q = bc_next(obj, q)) {
              if(gettype(obj->bc.buffer[q]) == OP_CALL) {
                busy = 0;
                break;
              }
            }
            /*
             * The result of a math operation is a number, and a push copies a
             * number to the stack: its slot is free behind the push. The other
             * results can be a string, and a pushed string points to its slot
             * until a call has taken it. The result in the slot is the last one
             * that was made in front of the push.
             */
            for(q=bc_before(k);busy == 1 && q != -1 && q>=start;q = bc_before(q)) {
              struct vm_top_t *z = (struct vm_top_t *)&obj->bc.buffer[q];
              if((gettype(z->type) == OP_GETVAL || is_op_and_math(gettype(z->type)) ||
                  ((gettype(z->type) == OP_CALL || gettype(z->type) == OP_TEST) && (int8_t)getval(z->a) > 0)) &&
                 (int8_t)getval(z->a) == n) {
                if(is_op_and_math(gettype(z->type))) {
                  busy = 0;
                }
                break;
              }
            }
          }
        }
        if(busy == 1) {
          s++;
          /* the numbers of the slots must stay above the numbers of the positions */
          if(vars - s <= max) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("ERROR: Expression too complex (%d temporary results)"), s);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
        }
      }

      setval(x->a, n);
      min = MIN(min, (uint8_t)n);

      /*
       * Rename the operations that read this result, up to the next
       * operation that makes a result with the same number of position.
       */
      for(k=bc_next(obj, a);k != -1 && k<=end;k = bc_next(obj, k)) {
        struct vm_top_t *y = (struct vm_top_t *)&obj->bc.buffer[k];
        uint8_t type = gettype(y->type);
        if(type == OP_GETVAL || is_op_and_math(type) ||
           ((type == OP_CALL || type == OP_TEST) && (int8_t)getval(y->a) > 0)) {
          /*
           * Every result of a statement has its own number of position, so
           * no test, rule or random expression gets here. It keeps a repeated
           * number from renaming the readers of the next result.
           */
          /* LCOV_EXCL_START*/
          if((int8_t)getval(y->a) == d) {
            break;
          }
          /* LCOV_EXCL_STOP*/
        }
        if(is_op_and_math(type)) {
          if((int8_t)getval(y->b) == d) {
            setval(y->b, n);
          }
          if((int8_t)getval(y->c) == d) {
            setval(y->c, n);
          }
        } else if(type == OP_SETVAL && getval(y->c) == VM_VALUE_HEAP) {
          if((int8_t)getval(y->b) == d) {
            setval(y->b, n);
          }
        } else if(type == OP_PUSH && getval(y->c) == VM_VALUE_HEAP) {
          if((int8_t)getval(y->a) == d) {
            setval(y->a, n);
          }
        }
      }
    }

    /*
     * Reassign NULL slots to heap slots
     */
    uint8_t offset = 0, first = 1;
    int32_t e = 0;
    for(a=start;a<=end;a = bc_next(obj, a)) {
      /*
       * 'end' is an operation of this statement, so the operations up to it
       * are all valid. This stops a wrong operation in the bytecode from
       * becoming an index.
       */
      /* LCOV_EXCL_START*/
      if(a == -1) {
        break;
      }
      /* LCOV_EXCL_STOP*/

      struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[a];

      int8_t d = (int8_t)getval(x->a);

      /*
       * A pushed string is a number in the variable stack, not a temporary
       * result: it must not reserve a heap slot (it was reserved, and never
       * used, when its number was in the range of the temporaries).
       */
      if(!is_op_and_math(gettype(obj->bc.buffer[a])) &&
         gettype(obj->bc.buffer[a]) != OP_GETVAL &&
         (gettype(obj->bc.buffer[a]) == OP_PUSH && (d < 0 || getval(x->c) == VM_VALUE_STRING))) {
        continue;
      }
      if(a == end && gettype(obj->bc.buffer[a]) == OP_SETVAL) {
        continue;
      }
      if(gettype(obj->bc.buffer[a]) == OP_CLEAR) {
        continue;
      }
      if(gettype(obj->bc.buffer[a]) == OP_CALL && getval(x->a) == 0) {
        continue;
      }
      if(d >= min && gettype(obj->bc.buffer[a]) == OP_TEST && (c = bc_before(a)) >= 0 &&
         (gettype(obj->bc.buffer[c]) == OP_GETVAL || gettype(obj->bc.buffer[c]) == OP_CALL ||
          is_op_and_math(gettype(obj->bc.buffer[c]))) &&
         (int8_t)getval(((struct vm_top_t *)&obj->bc.buffer[c])->a) < 0) {
        /*
         * An OP_TEST reads the result of the operation in front of it. That
         * operation can have been moved to another slot, to keep the NULL
         * literal that it reads intact: "if 1 == 1 then if NULL + 1 then".
         */
        setval(x->a, getval(((struct vm_top_t *)&obj->bc.buffer[c])->a));
      } else if(d >= min) {
        if(gettype(obj->bc.buffer[a]) == OP_CALL) {
          /*
           * The result of a call has its own number, and shares the slot of an
           * argument only when that argument is not read anymore. No slot has
           * to be skipped for it.
           */
        } else if(gettype(obj->bc.buffer[a]) != OP_PUSH && gettype(obj->bc.buffer[a]) != OP_TEST) {
          /*
           * An OP_TEST has no b and c operand (both 0). Reading them as heap
           * slots hit the first slot of the heap, and reserved an extra slot
           * (and overran the predicted heap) when that slot was a NULL
           * literal: "if $a then $a = NULL; end".
           */
          int16_t b = vm_val_pos((int8_t)getval(x->b));
          int16_t c = vm_val_pos((int8_t)getval(x->c));

          /*
           * If NULL was meant as a variable,
           * make sure it is preserved as NULL
           */
          if((gettype(obj->heap->buffer[b]) == VNULL || gettype(obj->heap->buffer[c]) == VNULL) && first == 1) {
            offset++;
          }
        }
        e = vm_heap_next(obj, VNULL, offset);
        if(e == -1) {
          e = vm_heap_push(obj, VNULL, NULL, 0, 0, 1);
        }
        first = 0, changed = 0;
        e = vm_val_posr(e);
        if(e < VM_HEAP_SLOT_MIN) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("ERROR: Too many values in the rule (a value does not fit in the heap)"));
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        for(c=start;c<=end;c = bc_next(obj, c)) {
          /* 'end' is an operation of this statement, see the loops above */
          /* LCOV_EXCL_START*/
          if(c == -1) {
            break;
          }
          /* LCOV_EXCL_STOP*/
          struct vm_top_t *z = (struct vm_top_t *)&obj->bc.buffer[c];
          if(gettype(obj->bc.buffer[c]) != OP_SETVAL &&
             gettype(obj->bc.buffer[c]) != OP_CLEAR &&
             !(gettype(obj->bc.buffer[c]) == OP_PUSH && getval(z->c) == VM_VALUE_STRING)) {
            if((int8_t)getval(z->a) == d) {
              changed = 1;
              setval(z->a, e);
            }
          }
          if(gettype(obj->bc.buffer[c]) != OP_GETVAL &&
             gettype(obj->bc.buffer[c]) != OP_CALL &&
             gettype(obj->bc.buffer[c]) != OP_CLEAR &&
             gettype(obj->bc.buffer[c]) != OP_PUSH &&
             !(gettype(obj->bc.buffer[c]) == OP_SETVAL && getval(z->c) == VM_VALUE_STRING)) {
            if((int8_t)getval(z->b) == d) {
              changed = 1;
              setval(z->b, e);
            }
          }
          if(gettype(obj->bc.buffer[c]) != OP_SETVAL &&
             gettype(obj->bc.buffer[c]) != OP_GETVAL &&
             gettype(obj->bc.buffer[c]) != OP_CALL &&
             gettype(obj->bc.buffer[c]) != OP_CLEAR &&
             gettype(obj->bc.buffer[c]) != OP_PUSH) {
            if((int8_t)getval(z->c) == d) {
              changed = 1;
              setval(z->c, e);
            }
          }
        }
        if(changed == 1) {
          offset++;
        }
      }
    }
    end = bc_next(obj, end);
  }

  return 0;
}

static int16_t bc_find_math_dep(struct rules_t *obj, uint16_t start, uint16_t a) {
  struct vm_top_t *tmp = NULL;
  int32_t pos = start;
  while((pos = bc_before(pos)) != -1) {
    tmp = (struct vm_top_t *)&obj->bc.buffer[pos];
    if(a == getval(tmp->a)) {
      break;
    }
  }
  return pos;
}

/*
 * bc_math_move_closest swaps the type and operands of two neighbouring operations
 * and renames the temporary values that refer to them. That is only possible for
 * operations that produce a plain value: math operations and OP_GETVAL. The
 * arguments of a function call (OP_PUSH) and the call itself (OP_CALL) have a
 * different meaning of the 'a' operand, so they are a barrier: an operation can
 * not be moved over them. Swapping them corrupted the bytecode, e.g. for
 * "(2 + 4) ^ max($a, 3) ^ 1".
 */
static uint8_t bc_math_movable(uint8_t type) {
  return is_op_and_math(type) || type == OP_GETVAL;
}

/*
 * The temporary values xA and yA of two swapped operations change place: rename
 * all the references to them. A reference is an operand of a math operation or
 * the value that is pushed as argument of a function (OP_PUSH with c == 0).
 * The c operand of the other push is a flag, so it can not be renamed.
 */
static void bc_math_rename(struct rules_t *obj, int16_t limit, int8_t xA, int8_t yA) {
  int32_t pos = limit;
  while(pos != -1) {
    struct vm_top_t *z = (struct vm_top_t *)&obj->bc.buffer[pos];

    if(gettype(z->type) == OP_PUSH) {
      if(getval(z->c) == VM_VALUE_HEAP) {
        if((int8_t)getval(z->a) == xA) {
          /*
           * An operation is followed by the push of its result, and a push can
           * not be moved, so only the result of the second operation is pushed
           * (see the case below). The swap is kept symmetrical.
           */
          /* LCOV_EXCL_START*/
          setval(z->a, yA);
          /* LCOV_EXCL_STOP*/
        } else if((int8_t)getval(z->a) == yA) {
          setval(z->a, xA);
        }
      }
    } else if(gettype(z->type) != OP_GETVAL && gettype(z->type) != OP_CALL) {
      if(getval(z->c) == xA) {
        setval(z->c, yA);
      } else if(getval(z->c) == yA) {
        setval(z->c, xA);
      }
      if(getval(z->b) == xA) {
        setval(z->b, yA);
      } else if(getval(z->b) == yA) {
        setval(z->b, xA);
      }
    }
    pos = bc_next(obj, pos);
  }
}

/*
 * A group or call that was compiled before is referred to by a VPTR token that holds
 * the position of its last operation. When two operations change place, the tokens
 * that are still waiting to be used have to follow them.
 */
static void bc_vptr_swap(char **text, uint16_t x, uint16_t y) {
  uint16_t pos = 0, start = 0, len = 0;
  uint8_t type = 0;

  while(lexer_peek(text, pos, &type, &start, &len) >= 0) {
    if(type == VPTR) {
      uint16_t p = ((getval((*text)[start+sizeof(uint8_t)]) & 0xFF) << 8);
      p |= getval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)]) & 0xFF;
      uint16_t n = p;
      if(p == x) {
        n = y;
      } else if(p == y) {
        n = x;
      }
      if(n != p) {
        setval((*text)[start+sizeof(uint8_t)], (n >> 8) & 0xFF);
        setval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)], n & 0xFF);
      }
    }
    if(type == TEOF) {
      break;
    }
    pos++;
  }
}

/*
 * Two operations changed place. The tokens that wait for them and the position that
 * the caller follows have to change with them.
 */
static void bc_math_swapped(char **text, int32_t *track, uint16_t x, uint16_t y) {
  bc_vptr_swap(text, x, y);
  if(track != NULL) {
    if(*track == x) {
      *track = y;
    } else if(*track == y) {
      *track = x;
    }
  }
}

static void bc_math_move_closest(struct rules_t *obj, char **text, int16_t limit, int32_t *track) {
  int16_t tmp1 = -1, tmp1B = -1, tmp1C = -1;
  uint16_t nrbytes = bc_before(getval(obj->bc.nrbytes));

  while(nrbytes > limit) {
    struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[nrbytes];

    if(gettype(x->type) == OP_GETVAL) {
      tmp1 = nrbytes;
      tmp1B = -1;

      if(getval(x->a) >= 0) {
        tmp1B = tmp1;
        while((tmp1B = bc_before(tmp1B)) != -1 && tmp1B >= limit) {
          struct vm_top_t *xB = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
          if(gettype(xB->type) == OP_GETVAL || gettype(xB->type) == OP_CALL) {
            continue;
          }
          if(getval(x->a) == getval(xB->c) && gettype(xB->type) != OP_GETVAL) {
            break;
          }
        }
      }

      if(tmp1B != -1 && tmp1B >= limit) {
        while(tmp1B < tmp1) {
          struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[tmp1B];

          if((tmp1B = bc_next(obj, tmp1B)) == -1) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d %d"), __FUNCTION__, __LINE__);
            exit(-1);
            /* LCOV_EXCL_STOP*/
          }

          /* tmp1B only moves forward from a position that is not below limit */

          struct vm_top_t *y = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
          /*
           * Only operations and the loading of a variable stand between the two
           * operations. Anything else must stay where it is.
           */
          /* LCOV_EXCL_START*/
          if(!bc_math_movable(gettype(y->type))) {
            break;
          }
          /* LCOV_EXCL_STOP*/
          int8_t xT = getval(x->type), xA = getval(x->a), xB = getval(x->b), xC = getval(x->c);
          int8_t yA = getval(y->a);

          setval(x->type, getval(y->type));
          setval(x->b, getval(y->b));
          setval(x->c, getval(y->c));

          setval(y->type, xT);
          setval(y->b, xB);
          setval(y->c, xC);

          bc_math_rename(obj, limit, xA, yA);
          bc_math_swapped(text, track, (uint16_t)((uint8_t *)x - (uint8_t *)obj->bc.buffer), (uint16_t)((uint8_t *)y - (uint8_t *)obj->bc.buffer));
        }
      }
    }

    x = (struct vm_top_t *)&obj->bc.buffer[nrbytes];
    if(is_op_and_math(gettype(x->type))) {
      tmp1 = nrbytes;
      tmp1C = -1;
      if(getval(x->c) >= 0) {
        tmp1C = tmp1;
        while((tmp1C = bc_before(tmp1C)) != -1) {
          struct vm_top_t *xC = (struct vm_top_t *)&obj->bc.buffer[tmp1C];

          if(getval(x->c) == getval(xC->a)) {
            break;
          }
        }
      }

      if(tmp1C != -1 && tmp1B >= limit) {
        tmp1B = bc_find_math_dep(obj, tmp1, getval(x->b));
        struct vm_top_t *xC = (struct vm_top_t *)&obj->bc.buffer[tmp1C];
        struct vm_top_t *xB = NULL;
        if(tmp1B != -1) {
          xB = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
        }

        if(xB == NULL || gettype(xC->type) == OP_GETVAL || (((int8_t)getval(xB->b) >= 0)+((int8_t)getval(xB->c) >= 0) < ((int8_t)getval(xC->b) >= 0)+((int8_t)getval(xC->c) >= 0))) {
          while(tmp1C < tmp1) {
            struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[tmp1C];
            if(!is_op_and_math(gettype(x->type)) && gettype(x->type) != OP_GETVAL) {
              break;
            }

            if((tmp1C = bc_next(obj, tmp1C)) == -1) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d %d"), __FUNCTION__, __LINE__);
              exit(-1);
              /* LCOV_EXCL_STOP*/
            }

            if(tmp1C == tmp1 || tmp1C < limit) {
              break;
            }

            struct vm_top_t *y = (struct vm_top_t *)&obj->bc.buffer[tmp1C];
            if(!bc_math_movable(gettype(y->type))) {
              break;
            }
            int8_t xT = getval(x->type), xA = getval(x->a), xB = getval(x->b), xC = getval(x->c);
            int8_t yA = getval(y->a);

            setval(x->type, getval(y->type));
            setval(x->b, getval(y->b));
            setval(x->c, getval(y->c));

            setval(y->type, xT);
            setval(y->b, xB);
            setval(y->c, xC);

            bc_math_rename(obj, limit, xA, yA);
            bc_math_swapped(text, track, (uint16_t)((uint8_t *)x - (uint8_t *)obj->bc.buffer), (uint16_t)((uint8_t *)y - (uint8_t *)obj->bc.buffer));
          }
        }
      }
    }

    x = (struct vm_top_t *)&obj->bc.buffer[nrbytes];
    if(is_op_and_math(gettype(x->type))) {
      tmp1 = nrbytes;
      tmp1B = -1;

      if(getval(x->b) >= 0) {
        tmp1B = tmp1;
        while((tmp1B = bc_before(tmp1B)) != -1) {
          struct vm_top_t *xB = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
          if(getval(x->b) == getval(xB->a)) {
            break;
          }
        }
      }

      if(tmp1B != -1 && tmp1B >= limit) {
        tmp1C = bc_find_math_dep(obj, tmp1, getval(x->c));
        struct vm_top_t *xB = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
        struct vm_top_t *xC = NULL;
        if(tmp1C != -1) {
          xC = (struct vm_top_t *)&obj->bc.buffer[tmp1C];
        }

        if(xC == NULL || gettype(xB->type) == OP_GETVAL || (((int8_t)getval(xB->b) >= 0)+((int8_t)getval(xB->c) >= 0) < ((int8_t)getval(xC->b) >= 0)+((int8_t)getval(xC->c) >= 0))) {
          while(tmp1B < tmp1) {
            struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
            if(!is_op_and_math(gettype(x->type)) && gettype(x->type) != OP_GETVAL) {
              break;
            }

            if((tmp1B = bc_next(obj, tmp1B)) == -1) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d %d"), __FUNCTION__, __LINE__);
              exit(-1);
              /* LCOV_EXCL_STOP*/
            }

            if(tmp1B == tmp1 || tmp1B < limit) {
              break;
            }

            struct vm_top_t *y = (struct vm_top_t *)&obj->bc.buffer[tmp1B];
            if(!bc_math_movable(gettype(y->type))) {
              break;
            }
            int8_t xT = getval(x->type), xA = getval(x->a), xB = getval(x->b), xC = getval(x->c);
            int8_t yA = getval(y->a);

            setval(x->type, getval(y->type));
            setval(x->b, getval(y->b));
            setval(x->c, getval(y->c));

            setval(y->type, xT);
            setval(y->b, xB);
            setval(y->c, xC);

            bc_math_rename(obj, limit, xA, yA);
            bc_math_swapped(text, track, (uint16_t)((uint8_t *)x - (uint8_t *)obj->bc.buffer), (uint16_t)((uint8_t *)y - (uint8_t *)obj->bc.buffer));
          }
        }
      }
    }

    nrbytes = bc_before(nrbytes);
  }
}

static int32_t bc_parse_math_order(char **text, struct rules_t *obj, uint16_t *pos, uint8_t *cnt) {
  uint16_t start = 0, len = 0;
  int32_t first = 0, step = 0, bc_in = 0, heap_in = 0, limit = 0;
  int16_t d = 0;
  uint8_t a = 0, b = 0, c = 0;

  if(lexer_peek(text, (*pos), &a, &start, &len) < 0) {
    /* LCOV_EXCL_START*/
    logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
    return -1;
    /* LCOV_EXCL_STOP*/
  }

  switch(a) {
    case VPTR: {
      /*
       * This is the only way to retrieve a VPTR
       * in the (*text) variable.
       */

      uint16_t p = ((getval((*text)[start+sizeof(uint8_t)]) & 0xFF) << 8);
      p |= getval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)]) & 0xFF;

      struct vm_top_t *op = (struct vm_top_t *)&obj->bc.buffer[p];
      first = p;
      heap_in = (int8_t)getval(op->a);
      bc_in = p;

      (*pos)++;
    } break;
    case TVAR:
    case VNULL:
    case VINTEGER:
    case VFLOAT:
    case TNUMBER1:
    case TNUMBER2:
    case TNUMBER3: {
      if(a == TVAR) {
        uint16_t x = varstack_add(text, start+1, len, 1);
        heap_in = ++(*cnt);
        bc_in = first = bc_parent(obj, OP_GETVAL, heap_in, x/sizeof(struct vm_vchar_t), 0);
      } else {
        if(a == VNULL) {
          heap_in = vm_heap_push(obj, a, text, 1, 0, 0);
        } else {
          heap_in = vm_heap_push(obj, a, text, start, len, 0);
        }
        heap_in = vm_val_posr(heap_in);
        if(heap_in < VM_HEAP_SLOT_MIN) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("ERROR: Too many values in the rule (a value does not fit in the heap)"));
          return -1;
          /* LCOV_EXCL_STOP*/
        }
        bc_in = heap_in;
      }
      (*pos)++;
    } break;
    /* LCOV_EXCL_START*/
    default: {
      logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
      return -1;
    /* LCOV_EXCL_STOP*/
    }
  }

  while(1) {
    if(lexer_peek(text, (*pos), &b, &start, &len) < 0 || b != TOPERATOR) {
      break;
    }
    uint8_t idx = getval((*text)[start+1]);

    /* LCOV_EXCL_START*/
    if(idx > nr_rule_operators) {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      return -1;
    }
    /* LCOV_EXCL_STOP*/

    (*pos)++;
    if(lexer_peek(text, (*pos), &c, &start, &len) >= 0) {
      switch(c) {
        case VPTR: {
          /*
           * This is the only way to retrieve a VPTR
           * in the (*text) variable.
           */

          uint16_t p = ((getval((*text)[start+sizeof(uint8_t)]) & 0xFF) << 8);
          p |= getval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)]) & 0xFF;

          struct vm_top_t *op = (struct vm_top_t *)&obj->bc.buffer[p];
          d = (int8_t)getval(op->a);
          b = p;

          (*pos)++;
        } break;
        case TVAR:
        case VNULL:
        case TSTRING:
        case TNUMBER1:
        case TNUMBER2:
        case TNUMBER3:
        case VINTEGER:
        case VFLOAT: {
          (*pos)++;
          uint16_t a = 0;
          if(c == TVAR) {
            a = varstack_add(text, start+1, len, 1);
            b = ++(*cnt);
            bc_parent(obj, OP_GETVAL, b, a/sizeof(struct vm_vchar_t), 0);
            d = b;
          } else {
            if(c == VNULL) {
              d = vm_heap_push(obj, c, text, 1, 0, 0);
            } else {
              d = vm_heap_push(obj, c, text, start, len, 0);
            }
            d = vm_val_posr(d);
            if(d < VM_HEAP_SLOT_MIN) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("ERROR: Too many values in the rule (a value does not fit in the heap)"));
              return -1;
              /* LCOV_EXCL_STOP*/
            }
          }
        } break;
        default: {
          logprintf_P(F("ERROR: Expected a parenthesis block, function, number or variable"));
          return -1;
        } break;
      }
    }

    step = bc_parent(obj, rule_operators[idx].opcode, ++(*cnt), heap_in, d);

    if(*cnt > (INT8_MAX/2)) {
      logprintf_P(F("ERROR: Too many stacked conditions"));
      return -1;
    }

    uint16_t nrbytes = getval(obj->bc.nrbytes);
    while(nrbytes > 0) {
      struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[nrbytes];
      if(getval(x->a) == 1) {
        limit = nrbytes;
        break;
      }
      nrbytes = bc_before(nrbytes);
    }

    if(step >= 0 && bc_in >= 0 && bc_in >= first && step >= first) {
      int16_t a_is_op = -1, b_is_op = -1, i = 0;
      uint8_t a_type = gettype(obj->bc.buffer[step]);
      uint8_t b_type = gettype(obj->bc.buffer[bc_in]);
      uint8_t a_immu = get_group(obj->bc.buffer[step]);
      uint8_t b_immu = get_group(obj->bc.buffer[bc_in]);

      if(is_op_and_math(b_type) && is_op_and_math(a_type) && a_immu == 0 && b_immu == 0) {
        for(i=0;i<nr_rule_operators;i++) {
          if(a_type == rule_operators[i].opcode) {
            a_is_op = i;
            break;
          }
        }

        for(i=0;i<nr_rule_operators;i++) {
          if(b_type == rule_operators[i].opcode) {
            b_is_op = i;
            break;
          }
        }

        uint8_t b_p = rule_operators[b_is_op].precedence;
        uint8_t a_p = rule_operators[a_is_op].precedence;
        uint8_t a_a = rule_operators[a_is_op].associativity;

        if(a_p > b_p || (b_p == a_p && a_a == 2)) {
          int32_t tmp1 = bc_in, tmp2 = step, tmp2B = -1;

          if(a_a == 1) {
            tmp1 = step, tmp2 = step;

            tmp1 = bc_before(tmp2);
            while(tmp2 >= limit && tmp1 >= limit) {

              struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[tmp2];

              if(gettype(x->type) != OP_GETVAL) {
                int8_t a = (int8_t)getval(x->type), d = (int8_t)getval(x->c);

                tmp2B = bc_find_math_dep(obj, tmp2, getval(x->b));
                if(tmp2B == -1) {
                  break;
                }

                struct vm_top_t *z = (struct vm_top_t *)&obj->bc.buffer[tmp2B];
                if(is_op_and_math(gettype(x->type)) && is_op_and_math(gettype(z->type))) {
                  for(i=0;i<nr_rule_operators;i++) {
                    if(gettype(x->type) == rule_operators[i].opcode) {
                      a_is_op = i;
                      break;
                    }
                  }

                  for(i=0;i<nr_rule_operators;i++) {
                    if(gettype(z->type) == rule_operators[i].opcode) {
                      b_is_op = i;
                      break;
                    }
                  }

                  b_p = rule_operators[b_is_op].precedence;
                  a_p = rule_operators[a_is_op].precedence;
                  a_a = rule_operators[a_is_op].associativity;

                  if(get_group(obj->bc.buffer[tmp2B]) != 0) {
                    break;
                  }

                  if(!(a_p > b_p || (b_p == a_p && a_a == 2))) {
                    break;
                  }

                  setval(x->type, getval(z->type));
                  setval(x->b, getval(z->b));
                  setval(x->c, getval(z->a));

                  setval(z->type, a);
                  setval(z->b, getval(z->c));
                  setval(z->c, d);

                  bc_math_move_closest(obj, text, limit, &tmp2B);

                  tmp2 = tmp2B;
                } else {
                  tmp2 = tmp1;
                }
              } else {
                tmp2 = tmp1;
              }
              tmp1 = bc_before(tmp2);
            }
          } else {
            tmp1 = step, tmp2 = step;
            tmp1 = bc_before(tmp2);
            while(tmp2 >= limit && tmp1 >= limit) {
              struct vm_top_t *x = (struct vm_top_t *)&obj->bc.buffer[tmp2];

              if(is_op_and_math(gettype(x->type))) {
                for(i=0;i<nr_rule_operators;i++) {
                  if(gettype(x->type) == rule_operators[i].opcode) {
                    a_is_op = i;
                    break;
                  }
                }

                a_a = rule_operators[a_is_op].associativity;
                if(a_a == 2) {
                  int8_t a = (int8_t)getval(x->type), d = (int8_t)getval(x->c);

                  tmp2B = bc_find_math_dep(obj, tmp2, getval(x->b));
                  if(tmp2B == -1) {
                    tmp2 = tmp1;
                    tmp1 = bc_before(tmp2);
                    continue;
                  }

                  struct vm_top_t *z = (struct vm_top_t *)&obj->bc.buffer[tmp2B];

                  if(get_group(obj->bc.buffer[tmp2B]) != 0) {
                    tmp2 = tmp1;
                    tmp1 = bc_before(tmp2);
                    continue;
                  }

                  if(getval(z->type) == OP_GETVAL) {
                    /*
                     * The left operand is a variable, there is nothing to
                     * rotate with. Continue with the operation in front of
                     * this one, like for a constant, instead of stopping:
                     * the right side of "$a ^ b ^ c ^ d" still had to be
                     * rotated, so it was evaluated as $a ^ ((b ^ c) ^ d).
                     */
                    tmp2 = tmp1;
                    tmp1 = bc_before(tmp2);
                    continue;
                  }

                  setval(x->type, getval(z->type));
                  setval(x->b, getval(z->b));
                  setval(x->c, getval(z->a));

                  setval(z->type, a);
                  setval(z->b, getval(z->c));
                  setval(z->c, d);

                  bc_math_move_closest(obj, text, limit, NULL);
                } else {
                  tmp2 = tmp1;
                }
              } else {
                tmp2 = tmp1;
              }
              tmp1 = bc_before(tmp2);
            }
          }
        }
      }
    }
    heap_in = (*cnt);
    bc_in = step;
  }

  return step;
}

uint16_t lexer_clear(struct rules_t *obj, char **text, uint16_t start, uint16_t end) {
  lexer_peek_reset();
  uint16_t i = 0, nr = 0, x = 0, y = 0;
  uint16_t pos = 0;
  uint8_t loop = 1, type = 0;


  while(loop) {
    type = getval((*text)[i]);
    if(nr == start) {
      y = i;
    }
    switch(type) {
      case TELSEIF:
      case TIF:{
        /*
         * The range is an expression and an expression holds no 'if', so this
         * is not reached. The size is kept for the move below.
         */
        /* LCOV_EXCL_START*/
        if(nr >= start && nr <= end) {
          x += 2;
        }
        /* LCOV_EXCL_STOP*/
        i += 2;
      } break;
      case VNULL:
      case TSEMICOLON:
      case TEND:
      case TASSIGN:
      case RPAREN:
      case TCOMMA:
      case LPAREN:
      case TELSE:
      case TTHEN: {
        if(nr >= start && nr <= end) {
          x += 1;
        }
        i += 1;
      } break;
      case TNUMBER1: {
        if(nr >= start && nr <= end) {
          x += 2;
        }
        i += 2;
      } break;
      case TNUMBER2: {
        if(nr >= start && nr <= end) {
          x += 3;
        }
        i += 3;
      } break;
      case TNUMBER3: {
        if(nr >= start && nr <= end) {
          x += 4;
        }
        i += 4;
      } break;
      case VINTEGER: {
        /*
         * Sizeof should reflect
         * sizeof of vm_vinteger_t
         * value
         */
        if(nr >= start && nr <= end) {
          x += 1+sizeof(uint32_t);
        }
        i += 1+sizeof(uint32_t);
      } break;
      case VFLOAT: {
        /*
         * sizeof should reflect
         * sizeof of vm_vfloat_t
         * value
         */
        if(nr >= start && nr <= end) {
          x += 1+sizeof(uint32_t);
        }
        i += 1+sizeof(float);
      } break;
      case VPTR: {
        if(nr >= start && nr <= end) {
          x += sizeof(struct vm_vptr_t);
        }
        i += sizeof(struct vm_vptr_t);
      } break;
      case TFUNCTION: {
        if(nr >= start && nr <= end) {
          x += 3;
        }
        i += 3;
      } break;
      case TOPERATOR: {
        if(nr >= start && nr <= end) {
          x += 2;
        }
        i += 2;
      } break;
      case TEOF: {
        /* A rule ends with 'end', so the end of the text is not in the range */
        /* LCOV_EXCL_START*/
        if(nr >= start && nr <= end) {
          x += 1;
        }
        /* LCOV_EXCL_STOP*/
        i += 1;
        loop = 0;
      } break;
      case TSTRING:
      case TEVENT:
      case TVAR: {
        if(nr >= start && nr <= end) {
          x++;
        }
        i++;
        uint8_t current = getval((*text)[i]);

        /*
         * Consider tokens above 31 as regular characters
         */
        while(current >= 32 && current <= 128) {
          if(nr >= start && nr <= end) {
            ++x;
          }
          ++i;
          current = getval((*text)[i]);
        }
      } break;
      /* LCOV_EXCL_START*/
      default: {
        logprintf_P(F("FATAL: Internal error in %s #%d %d"), __FUNCTION__, __LINE__);
      } break;
      /* LCOV_EXCL_STOP*/
    }
    nr++;
  }
  /*
   * Check if we can move this upwards instead of downwards
   */
  for(pos=0;pos<i-(y+x);pos++) {
    setval((*text)[y+sizeof(struct vm_vptr_t)+pos], getval((*text)[y+x+pos]));
  }
  for(pos=0;pos<sizeof(struct vm_vptr_t);pos++) {
    setval((*text)[y+pos], 0);
  }

  {
    int32_t tmp = bc_before(getval(obj->bc.nrbytes));
    if(tmp >= 0) {
      /*
       * This is the only way to store a VPTR
       * in the (*text) variable.
       */
      setval((*text)[y], VPTR);
      y += sizeof(uint8_t);
      setval((*text)[y], (tmp >> 8) & 0xFF);
      y += sizeof(uint8_t);
      setval((*text)[y], tmp & 0xFF);
    } else {
      /* LCOV_EXCL_START*/
        logprintf_P(F("FATAL: Internal error in %s #%d %d"), __FUNCTION__, __LINE__);
      /* LCOV_EXCL_STOP*/
    }
  }

  return pos;
}

static int16_t rule_create(char **text, struct rules_t *obj) {
  lexer_peek_reset();
  bc_overflow = 0;
  int32_t rewind = -1, in_child = -1;
  uint16_t start = 0, len = 0, pos = 0, ret = 0, val = 0;
  uint16_t loop = 1, paren[2] = { 0 };
  uint8_t type = 0, go = 0, mathcnt = 0, depth = 1, nrret = 0;
  /* The token of the call whose values are assigned to more variables, or -1 */
  int32_t multi_call = -1;
  int32_t if_pos = -1;

#ifdef DEBUG
  {
    uint16_t pos1 = 0, start1 = 0, len1 = 0;
    uint8_t type1 = 0;
    while(lexer_peek(text, pos1, &type1, &start1, &len1) >= 0) {
      printf("%d %s %d\n", pos1, token_names[type1].name, len1);
      pos1++;
    }
  }
#endif

  /* LCOV_EXCL_START*/
  if(lexer_peek(text, 0, &type, &start, &len) < 0) {
    logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
    return -1;
  }
  /* LCOV_EXCL_STOP*/

  if(type != TIF && type != TEVENT) {
    logprintf_P(F("ERROR: Expected an 'if' or an 'on' statement"));
    return -1;
  }

  go = type;

  {
    /*
     * A rule must be closed by an `end` and can never have more `end`s than
     * there are `on` (at the start of a rule; elsewhere an event is a call)
     * and `if` statements, and every one of them needs its own `end`.
     */
    int16_t blocks = 0;
    uint8_t prev = TEOF, prevprev = TEOF, need_then = 0;
    uint8_t paren_depth = 0;
    uint32_t paren_call = 0;
    uint8_t in_header = 0;
    int32_t lhs_first = -1, lhs_last = -1;
    uint8_t lhs_after = 0;
    while(lexer_peek(text, pos, &type, &start, &len) >= 0) {
      if(pos == 0 && type == TEVENT) {
        in_header = 1;
      }
      if(in_header == 1) {
        /* The header of an `on` block is: name [ '(' $variable [, $variable]... ')' ] then */
        switch(type) {
          case TEVENT:
          case LPAREN:
          case RPAREN:
          case TVAR:
          case TCOMMA:
          case TTHEN: {
          } break;
          default: {
            logprintf_P(F("ERROR: Only variables are allowed in the arguments of an event (%d)"), pos);
            return -1;
          } break;
        }
        if(type == TTHEN) {
          in_header = 0;
        }
      }
      if(type == RPAREN && prev == TCOMMA) {
        logprintf_P(F("ERROR: Unexpected ',' before ')' (%d)"), pos);
        return -1;
      }
      if((type == TEVENT && pos == 0) || type == TIF) {
        blocks++;
      } else if(type == TEND) {
        blocks--;
      }
      if(blocks < 0 || (type == TEOF && (prev != TEND || blocks != 0))) {
        logprintf_P(F("ERROR: Unbalanced or missing 'end' statement"));
        return -1;
      }

      /*
       * The condition of an `if` / `else if` and the header of an `on` block
       * are closed by a `then`, and a `then` is only valid there.
       */
      if(type == TTHEN) {
        if(need_then == 0) {
          logprintf_P(F("ERROR: Unexpected 'then'"));
          return -1;
        }
        need_then = 0;
      } else if(need_then == 1) {
        switch(type) {
          case TSEMICOLON:
          case TEND:
          case TELSE:
          case TELSEIF:
          case TIF:
          case TEOF: {
            logprintf_P(F("ERROR: Missing 'then'"));
            return -1;
          } break;
          default: break;
        }
      }
      if((type == TEVENT && pos == 0) || type == TIF || type == TELSEIF) {
        need_then = 1;
      }

      /*
       * Two values can't follow each other ("$a $b", "1 2", "(1) 2"), and a
       * statement starts with an assignment target, a function / event call,
       * an `if` or one of the block keywords.
       */
      {
        uint8_t operand_end = 0, operand_start = 0;
        switch(prev) {
          case TNUMBER1:
          case TNUMBER2:
          case TNUMBER3:
          case TSTRING:
          case TVAR:
          case TEVENT:
          case RPAREN:
          case VPTR:
          case VCHAR:
          case VINTEGER:
          case VFLOAT:
          case VNULL: {
            operand_end = 1;
          } break;
          default: break;
        }
        switch(type) {
          case TNUMBER1:
          case TNUMBER2:
          case TNUMBER3:
          case TSTRING:
          case TVAR:
          case TEVENT:
          case TFUNCTION:
          case LPAREN:
          case VPTR:
          case VCHAR:
          case VINTEGER:
          case VFLOAT:
          case VNULL: {
            operand_start = 1;
          } break;
          default: break;
        }
        /* An event that is followed by a parenthesis is a call, not a value */
        if(operand_end == 1 && operand_start == 1 && !(prev == TEVENT && type == LPAREN)) {
          logprintf_P(F("ERROR: Missing operator or ';' before token %d"), pos);
          return -1;
        }
        if(prev == TTHEN || prev == TSEMICOLON || prev == TELSE || prev == TEND) {
          switch(type) {
            case TVAR:
            case TFUNCTION:
            case TEVENT:
            case TIF:
            case TELSE:
            case TELSEIF:
            case TEND:
            case TEOF: {
            } break;
            default: {
              logprintf_P(F("ERROR: Unexpected token at the start of a statement (%d)"), pos);
              return -1;
            } break;
          }
        }
        if((type == TFUNCTION || type == TEVENT) && (prev == TTHEN || prev == TSEMICOLON || prev == TELSE || prev == TEND)) {
          /* A call as statement ends with its ';', "foo(1) * 3;" has no meaning */
          uint8_t t1 = 0;
          uint16_t s1 = 0, l1 = 0;
          uint16_t i = pos+1;
          if(lexer_peek(text, i, &t1, &s1, &l1) >= 0 && t1 == LPAREN) {
            uint16_t depth = 0;
            while(lexer_peek(text, i, &t1, &s1, &l1) >= 0) {
              if(t1 == LPAREN) {
                depth++;
              } else if(t1 == RPAREN) {
                depth--;
                if(depth == 0) {
                  break;
                }
              }
              i++;
            }
            if(lexer_peek(text, i+1, &t1, &s1, &l1) >= 0 && t1 != TSEMICOLON) {
              logprintf_P(F("ERROR: Expected ';' after the call at the start of a statement (%d)"), pos);
              return -1;
            }
          }
        }
        if(type == TVAR && (prev == TTHEN || prev == TSEMICOLON || prev == TELSE || prev == TEND)) {
          /*
           * A statement that starts with a variable is an assignment, "$a = 1;",
           * an assignment of the values of a call, "$a, $b = foo();", or, as
           * last statement of an `on` block, the return value(s) of the event:
           * "$a;" or "$a, $b;".
           */
          lhs_first = pos;
          lhs_last = pos;
          lhs_after = 0;
          {
            uint8_t t1 = 0, t2 = 0;
            uint16_t s1 = 0, l1 = 0;
            uint16_t i = pos;
            while(lexer_peek(text, i+1, &t1, &s1, &l1) >= 0 && t1 == TCOMMA &&
                  lexer_peek(text, i+2, &t2, &s1, &l1) >= 0 && t2 == TVAR) {
              i += 2;
            }
            lhs_last = i;
            if(lexer_peek(text, i+1, &t1, &s1, &l1) >= 0) {
              lhs_after = t1;
            }
          }
          int8_t lhs_ok = 0;
          if(lhs_after == TASSIGN) {
            lhs_ok = 1;
            if(lhs_last > lhs_first) {
              /* More variables: the right hand side is one call, "$a, $b = foo(1);" */
              uint8_t t1 = 0;
              uint16_t s1 = 0, l1 = 0;
              uint16_t i = lhs_last+2;
              lhs_ok = 0;
              if(lexer_peek(text, i, &t1, &s1, &l1) >= 0 && (t1 == TFUNCTION || t1 == TEVENT) &&
                 lexer_peek(text, i+1, &t1, &s1, &l1) >= 0 && t1 == LPAREN) {
                uint16_t depth = 0;
                i++;
                while(lexer_peek(text, i, &t1, &s1, &l1) >= 0) {
                  if(t1 == LPAREN) {
                    depth++;
                  } else if(t1 == RPAREN) {
                    depth--;
                    if(depth == 0) {
                      break;
                    }
                  }
                  i++;
                }
                if(lexer_peek(text, i+1, &t1, &s1, &l1) >= 0 && t1 == TSEMICOLON) {
                  lhs_ok = 1;
                }
              }
              if(lhs_ok == 0) {
                logprintf_P(F("ERROR: Only the call of a function or event can be assigned to more variables (%d)"), pos);
                return -1;
              }
            }
          } else if(lhs_after == TSEMICOLON) {
            uint8_t ft = 0, nt = 0;
            uint16_t fs = 0, fl = 0;
            if(blocks == 1 && pos > 1 &&
               lexer_peek(text, 0, &ft, &fs, &fl) >= 0 && ft == TEVENT &&
               lexer_peek(text, lhs_last+2, &nt, &fs, &fl) >= 0 && nt == TEND) {
              lhs_ok = 1;
            }
          }
          if(lhs_ok == 0) {
            logprintf_P(F("ERROR: Expected '=' after a variable at the start of a statement (%d)"), pos);
            return -1;
          }
        }
        if(type == TASSIGN && !(prev == TVAR && lhs_last >= 0 && pos == (uint16_t)lhs_last+1 && lhs_after == TASSIGN)) {
          /* An assignment is only valid directly after the variable at the start of a statement. */
          logprintf_P(F("ERROR: Unexpected '=' (%d)"), pos);
          return -1;
        }
        if(type == TSEMICOLON) {
          switch(prev) {
            case TTHEN:
            case TELSE:
            case TSEMICOLON:
            case TASSIGN:
            case TOPERATOR:
            case TEVENT:
            case TEOF: {
              logprintf_P(F("ERROR: Empty statement"));
              return -1;
            } break;
            default: break;
          }
        }
        if(type == RPAREN && prev == LPAREN && prevprev == TFUNCTION) {
          logprintf_P(F("ERROR: Function call without arguments (%d)"), pos);
          return -1;
        }
        if(type == RPAREN && prev == LPAREN && prevprev != TEVENT) {
          /*
           * Only an event call can have empty parentheses. A group such as
           * "(\n )" would otherwise reach the parser without an expression.
           */
          logprintf_P(F("ERROR: Empty parentheses (%d)"), pos);
          return -1;
        }
        if(type == TTHEN && prev != TEVENT && operand_end == 0) {
          logprintf_P(F("ERROR: Unexpected 'then'"));
          return -1;
        }
        if(type == TCOMMA && operand_end == 0) {
          logprintf_P(F("ERROR: Unexpected ','"));
          return -1;
        }
        if(type == TOPERATOR && operand_end == 0) {
          logprintf_P(F("ERROR: Operator without left operand (%d)"), pos);
          return -1;
        }
        if((type == TOPERATOR && prev == TSTRING) || (type == TSTRING && prev == TOPERATOR)) {
          /*
           * Operators only work on numbers. A string literal next to one
           * would only fail when the rule runs, deep inside the VM.
           */
          logprintf_P(F("ERROR: Operators do not support strings (%d)"), pos);
          return -1;
        }
      }

      /*
       * Parentheses must match and a ',' is only valid between the arguments
       * of a function or event call, never in a plain `(...)` group.
       */
      if(paren_depth > 0 && (type == TSEMICOLON || type == TIF || type == TTHEN || type == TELSE || type == TELSEIF || type == TEND)) {
        /* Statements and blocks cannot start or end inside an open parenthesis. */
        logprintf_P(F("ERROR: Unexpected statement keyword or ';' inside parentheses (%d)"), pos);
        return -1;
      }
      if(type == LPAREN) {
        if(paren_depth >= 32) {
          logprintf_P(F("ERROR: Parentheses are nested too deep"));
          return -1;
        }
        if(prev == TFUNCTION || prev == TEVENT) {
          paren_call |= (1UL << paren_depth);
        } else {
          paren_call &= ~(1UL << paren_depth);
        }
        paren_depth++;
      } else if(type == RPAREN) {
        /* The tokenizer refuses a ')' without a '(' */
        if(paren_depth > 0) {
          paren_depth--;
        }
      } else if(type == TCOMMA) {
        if(paren_depth == 0 && lhs_first >= 0 && (int32_t)pos > lhs_first && (int32_t)pos < lhs_last) {
          /* a comma between the variables of "$a, $b = foo();" */
        } else if(paren_depth == 0 || (paren_call & (1UL << (paren_depth-1))) == 0) {
          logprintf_P(F("ERROR: Unexpected ',' outside a function call"));
          return -1;
        }
      }

      prevprev = prev;
      prev = type;
      pos++;
    }
  }

  /* Only commit variable names after the structural validation succeeds. */
  pos = 0;
  while(lexer_peek(text, pos, &type, &start, &len) >= 0) {
    if(type == TVAR || type == TEVENT) {
      varstack_add(text, start+1, len, 1);
    }
    pos++;
  }
  pos = 0;

  while(loop) {
    if(bc_overflow == 1) {
      /* LCOV_EXCL_START*/
      return -1;
      /* LCOV_EXCL_STOP*/
    }
#ifdef ESP8266
    ESP.wdtFeed();
#endif
#ifdef DEBUG
    printf("%s %d %d %d %d %s\n", __FUNCTION__, __LINE__, depth, pos, getval(obj->bc.nrbytes), token_names[go].name);
#endif

    switch(go) {
      case TTHEN:
      case TELSE:
      case TELSEIF: {
        uint8_t a = 0;
        if(go == TTHEN) {
          if(pos == 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          uint16_t tmp = pos-1;
          while(tmp > 0 && lexer_peek(text, tmp, &a, &start, &len) > 0 && a != TIF && a != TELSEIF) {
            tmp--;
          }
        }
        if(a != TELSEIF) {
          int32_t lastjmp = getval(obj->bc.nrbytes);
          if(lastjmp > 0) {
            struct vm_top_t *jmp = NULL;

            while((lastjmp = bc_before(lastjmp))) {
              if(gettype(obj->bc.buffer[lastjmp]) == OP_JMP) {
                jmp = (struct vm_top_t *)&obj->bc.buffer[lastjmp];
                if((int8_t)getval(jmp->b) == depth) {
                  int16_t step = getval(obj->bc.nrbytes);
                  if(((step-lastjmp)/sizeof(struct vm_top_t))+1 > UINT8_MAX) {
                    logprintf_P(F("ERROR: Block too long (a jump over more than %d operations)"), UINT8_MAX);
                    return -1;
                  }
                  setval(jmp->a, ((step-lastjmp)/sizeof(struct vm_top_t))+1);
                  setval(jmp->b, 0);
                  break;
                }
              }
            }
          }
        }

        mathcnt = 0;
        if(ret != TEVENT) {
          bc_parent(obj, OP_JMP, 0, depth, 0);
        }

        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }
        switch(type) {
          case TELSEIF: {
            if(go == TTHEN) {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            }
            go = TIF;
            ret = go;
          } break;
          case TEVENT:
          case TFUNCTION:
          case TIF:
          case TVAR: {
            ret = go;
            go = type;
          } break;
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
        }
      } break;
      case TEVENT: {
        if(pos == 0) {
          if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }

          uint16_t idx = varstack_add(text, start+1, len, 1);
          struct vm_vchar_t *chr = (struct vm_vchar_t *)&varstack->buffer[idx];
          obj->name = (char *)chr->value;

          if(lexer_peek(text, pos+1, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          switch(type) {
            case LPAREN: {
              in_child = pos;
              rewind = pos;
              go = TFUNCTION;
              ret = TEVENT;
              pos++;
            } break;
            case TEVENT:
            case TTHEN:
            case TEND: {
              go = TTHEN;
              ret = TEVENT;
              pos += 2;
            } break;
            /*
             * Everything else behind the name of an event is refused before,
             * by the check of the arguments of an event and the check for two
             * values that follow each other.
             */
            /* LCOV_EXCL_START*/
            default: {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            } break;
            /* LCOV_EXCL_STOP*/
          }
        } else {
          if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          switch(type) {
            case LPAREN:
            case RPAREN:
            case TCOMMA:
            case TEND:
            case TEVENT:
            case TOPERATOR:
            case TTHEN: {
              go = TFUNCTION;
              ret = TEVENT;
            } break;
            case TSEMICOLON: {
              go = TIF;
              ret = TEVENT;
            } break;
            /* LCOV_EXCL_START*/
            default: {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            } break;
           /* LCOV_EXCL_STOP*/
          }
        }
      } break;
      case TIF: {
        /*
         * Check if we've entered a nested if/else block
         */
        if(go == TIF && lexer_peek(text, pos, &type, &start, &len) >= 0 && type == TIF &&
           (if_pos == -1 || if_pos != pos)) {
          /*
           * The nesting level is counted once for each `if` token. This state is also
           * entered again for the same token when the condition is a group, like in
           * "if ($a == 1) then", which used to leave the level too low.
           */
          if_pos = pos;
          depth++;
        }

        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        /*
         * An `if` or `else if` must be followed by a condition
         */
        if(type == TIF || type == TELSEIF) {
          uint8_t next = 0;
          uint16_t nstart = 0, nlen = 0;
          if(lexer_peek(text, pos+1, &next, &nstart, &nlen) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          switch(next) {
            case TNUMBER1:
            case TNUMBER2:
            case TNUMBER3:
            case TSTRING:
            case TVAR:
            case TFUNCTION:
            case TEVENT:
            case VPTR:
            case VCHAR:
            case VINTEGER:
            case VFLOAT:
            case VNULL:
            case LPAREN: {
            } break;
            /*
             * Every other token is refused by the lexer.
             */
            /* LCOV_EXCL_START*/
            default: {
              logprintf_P(F("ERROR: Expected a condition after 'if'"));
              return -1;
            } break;
            /* LCOV_EXCL_STOP*/
          }
        }

        switch(type) {
          case TELSEIF:
          case TEND:
          case TIF:
          case TSEMICOLON:
          case TTHEN:
          case TFUNCTION:
          case TEVENT:
          case TVAR: {
          } break;
          /* The lexer refuses every other token */
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }

        uint16_t tmp = pos;
        if(type != TSEMICOLON) {
          paren[0] = getval(obj->bc.nrbytes);
          int32_t pos1 = bc_whatfirst(text, pos, TTHEN);
          if(pos1 == -1) {
            /* LCOV_EXCL_START*/
            return -1;
            /* LCOV_EXCL_STOP*/
          } else {
            pos = pos1;
          }
        }
        if(type != TSEMICOLON && pos > 0) {
          in_child = pos;
          if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          switch(type) {
            case TEVENT:
            case TFUNCTION:
            case LPAREN: {
              go = type;
            } break;
            /* LCOV_EXCL_START*/
            default: {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            } break;
            /* LCOV_EXCL_STOP*/
          }
        } else {
          pos = tmp;

          if(lexer_peek(text, pos+2, &type, &start, &len) >= 0 && type == TOPERATOR) {
            pos++;
            go = TOPERATOR;
            ret = TIF;
            // continue;
          } else if(lexer_peek(text, pos, &type, &start, &len) <= 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          } else {
            switch(ret) {
              /*
               * In case of single token IF conditions:
               * if 3 then ...
               * if $a then ...
               * if max(0) then ...
               */
              case TEVENT:
              case TFUNCTION:
              case TSTRING:
              case TNUMBER: {
                /*
                 * Make sure we are inside IF and TELSEIF
                 */
                uint16_t tmp = pos;
                uint8_t a = 0;
                while(tmp > 0 && lexer_peek(text, --tmp, &a, &start, &len) >= 0) {
                  if(a == TTHEN || a == TELSE || a == TELSEIF || a == TIF) {
                    break;
                  }
                }
                if(a == TIF || a == TELSEIF) {
                  /*
                   * A string is no number and has no outcome of its own, use a
                   * function that gives a number or a comparison.
                   */
                  if(ret == TSTRING) {
                    logprintf_P(F("ERROR: A string is no condition (%d)"), __LINE__);
                    return -1;
                  }
                  bc_parent(obj, OP_TEST, val, 0, 0);
                }
              } break;
            }
          }
        }

        switch(type) {
          case TSEMICOLON: {
            uint16_t a  = bc_parent(obj, OP_CLEAR, 0, 0, 0);
            {
              struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[bc_before(a)];
              setval(node->a, 0);
            }
            pos++;

            if(lexer_peek(text, pos, &type, &start, &len) <= 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            switch(type) {
              case TELSE: {
                go = TELSE;
                ret = TIF;
                pos++;
                continue;
              } break;
              case TELSEIF:
              case TIF:
              case TEVENT:
              case TFUNCTION:
              case LPAREN: {
                /*
                 * A call/expression statement is followed by a sibling
                 * statement (nested if, event, or function call) rather
                 * than closing the block. Reset mathcnt here too, for the
                 * same reason as the TEND case below (#894): otherwise it
                 * leaks into the next statement's slot allocation.
                 */
                mathcnt = 0;
                go = type;
                ret = TIF;
                continue;
              } break;
              case TEND: {
                if(lexer_peek(text, pos-1, &type, &start, &len) <= 0) {
                  /* LCOV_EXCL_START*/
                  logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                  return -1;
                  /* LCOV_EXCL_STOP*/
                }
                if(type != TSEMICOLON) {
                  /* LCOV_EXCL_START*/
                  logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
                  return -1;
                  /* LCOV_EXCL_STOP*/
                }
                /*
                 * A call/expression statement closes this if-block. Reset the
                 * temporary slot counter so a following sibling if-condition
                 * starts fresh. Otherwise mathcnt leaks across the block and
                 * bc_parse_math_order's backward slot search overshoots into
                 * this block, relocating its trailing logical operator (#894).
                 */
                mathcnt = 0;
                go = TEND;
                ret = TIF;
                continue;
              } break;
              case TVAR: {
                /*
                 * Same as for the other statements that can follow a call
                 * (see above): without this reset the numbering of the
                 * operations of "foo(); $a = ..." continues behind the call,
                 * the marker of the first operation (number 1) of the
                 * expression is missing, bc_parse_math_order searches back
                 * to the start of the rule and the reordering rotated over
                 * the operations of the statements in front of it, forever
                 * for some chains of ^ operators.
                 */
                mathcnt = 0;
                go = TVAR;
                ret = TIF;
                continue;
              } break;
              /* LCOV_EXCL_START*/
              default: {
                logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
                return -1;
              } break;
              /* LCOV_EXCL_STOP*/
            }
          } break;
          /*
           * ret is only set to TVAR when an assignment starts. No test and none
           * of 1500 random rules of ifs, assignments and calls is in the state
           * of an if-condition with that value.
           */
          /* LCOV_EXCL_START*/
          case TVAR: {
            go = TVAR;
            ret = TIF;
            continue;
          } break;
          /* LCOV_EXCL_STOP*/
          case TEVENT:
          case TFUNCTION:
          case LPAREN: {
            rewind = tmp;
            go = type;
            ret = TIF;
            continue;
          } break;
          case TTHEN: {
            pos++;
            ret = go;
            go = type;
            continue;
          } break;
          case TELSEIF:
          case TIF:
          case TOPERATOR: {
          } break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        } /* LCOV_EXCL_LINE*/
        if(lexer_peek(text, pos+1, &type, &start, &len) <= 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }
        switch(type) {
          case VPTR: {
            uint16_t p = ((getval((*text)[start+sizeof(uint8_t)]) & 0xFF) << 8);
            p |= getval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)]) & 0xFF;
            struct vm_top_t *op = (struct vm_top_t *)&obj->bc.buffer[p];

            if(gettype(op->type) == OP_CALL) {
              pos+=2;
              ret = TFUNCTION;
              go = TIF;
            } else {
              /*
               * A condition that is one group is written without it, so the
               * only value that can be a pointer behind an `if` is a call. It
               * cannot be reached, a pointer to another opcode means that the
               * bytecode is wrong.
               */
              /* LCOV_EXCL_START*/
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
          } break;
          case TVAR: {
            pos++;
            go = TVAR;
            ret = TIF;
            goto TVAR_AS_VALUE;
          } break;
          case VNULL:
          case VINTEGER:
          case VFLOAT:
          case TSTRING:
          case TNUMBER1:
          case TNUMBER2:
          case TNUMBER3:{
            pos++;
            go = TNUMBER1;
            ret = TIF;
          } break;
          case TTHEN:
          case TASSIGN:
          case TEOF:
          case TEND:
          case TOPERATOR: {
          } break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          /* LCOV_EXCL_STOP*/
          } break;
        }
      } break;
      case VNULL:
      case VINTEGER:
      case VFLOAT:
      case TSTRING:
      case TNUMBER1:
      case TNUMBER2:
      case TNUMBER3:{
      TVAR_AS_VALUE:
        if(lexer_peek(text, pos+1, &type, &start, &len) >= 0 && type == TOPERATOR) {
        } else if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        if(type == TOPERATOR) {
          /*
           * The callers already look ahead for an operator and then set
           * `go` to TOPERATOR themselves. Kept as safe-guard.
           * Note that `type` can never be RPAREN here: it is either the
           * TOPERATOR found at `pos+1` or the value token at `pos`.
           */
          /* LCOV_EXCL_START*/
          go = TOPERATOR;
          ret = TNUMBER1;
          /* LCOV_EXCL_STOP*/
        } else {
          go = ret;
          ret = TNUMBER;

          int32_t a = 0;
          if(in_child > -1) {
            if(lexer_peek(text, in_child, &type, &start, &len) < 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            a = type;
          }

          if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }

          if(a == TEVENT && in_child == 0) {
            if(type == TVAR) {
              uint16_t c = varstack_add(text, start+1, len, 1);
              uint16_t d = bc_parent(obj, OP_SETVAL, c/sizeof(struct vm_vchar_t), 0, 0);
              int32_t e = bc_before(d);
              if(e >= 0 && gettype(obj->bc.buffer[e]) != OP_GETVAL) {
                mathcnt = 0;
              }
            } else {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
          } else {
            if(type == TSTRING) {
              uint16_t c = varstack_add(text, start+1, len, 1);
              a = (c/sizeof(struct vm_vchar_t))+1;
              ret = TSTRING;
            } else if(type == TVAR) {
              uint16_t c = varstack_add(text, start+1, len, 1);
              // a = vm_heap_push(obj, VNULL, NULL, 0, 0, 0);
              // a = vm_val_posr(a);
              a = ++mathcnt;
              bc_parent(obj, OP_GETVAL, a, c/sizeof(struct vm_vchar_t), 0);
            } else {
              if(type == VNULL) {
                a = vm_heap_push(obj, type, text, 1, 0, 0);
              } else {
                a = vm_heap_push(obj, type, text, start, len, 0);
              }
              a = vm_val_posr(a);
              if(a < VM_HEAP_SLOT_MIN) {
                logprintf_P(F("ERROR: Too many values in the rule (a value does not fit in the heap)"));
                return -1;
              }
            }
          }

          if(lexer_peek(text, pos+1, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          switch(type) {
            case TCOMMA:
            case TSEMICOLON:
            case TTHEN:
            case RPAREN: {
            } break;
            default: {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            } break;
          }

          val = a;
          pos++;
        }
      } break;
      case TASSIGN: {
        /*
         * An assignment needs a value: `$a = ;` is invalid
         */
        {
          uint8_t a = 0, b = 0;
          uint16_t astart = 0, alen = 0;
          uint16_t apos = pos;
          if(lexer_peek(text, apos, &a, &astart, &alen) >= 0 && a != TASSIGN) {
            apos++;
          }
          if(lexer_peek(text, apos, &a, &astart, &alen) >= 0 && a == TASSIGN &&
             lexer_peek(text, apos+1, &b, &astart, &alen) >= 0) {
            switch(b) {
              case TSEMICOLON:
              case TEND:
              case TEOF:
              case TTHEN:
              case TELSE:
              case TELSEIF:
              case TIF: {
                logprintf_P(F("ERROR: Expected a value after '='"));
                return -1;
              } break;
              default: break;
            }
          }
        }
        uint16_t tmp = pos;
        paren[0] = getval(obj->bc.nrbytes);
        int32_t pos1 = bc_whatfirst(text, pos, TSEMICOLON);
        if(pos1 == -1) {
          /* LCOV_EXCL_START*/
          return -1;
          /* LCOV_EXCL_STOP*/
        } else {
          pos = pos1;
        }
        if(pos > 0) {
          in_child = pos;
          if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          go = type;
        } else {
          pos = tmp;
          if(lexer_peek(text, pos+1, &type, &start, &len) >= 0 && type == LPAREN) {
          } else if(lexer_peek(text, pos+2, &type, &start, &len) >= 0 && type == TOPERATOR) {
            pos++;
          } else if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
        }

        switch(type) {
          case TASSIGN: {
            pos++;
          } break;
          case TEVENT:
          case TFUNCTION: {
            rewind = tmp;
            ret = go;
            go = type;
            pos++;
          } break;
          case TSEMICOLON: {
            ret = go;
            go = TVAR;
          } break;
          case VPTR: {
            pos++;
            go = TVAR;
            ret = TASSIGN;
          } break;
          case LPAREN: {
            rewind = tmp;
          } break;
          case TVAR: {
            ret = go;
            go = type;
            goto TVAR_AS_VALUE;
          }
          case TSTRING:
          case TNUMBER1:
          case TNUMBER2:
          case TNUMBER3:
          case TOPERATOR:
          case VFLOAT:
          case VINTEGER:
          case VNULL: {
            ret = go;
            go = type;
          } break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }
      } break;
      case TVAR: {
        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        /*
         * A statement that starts with more variables: the last statement of an
         * `on` block, "$a, $b;", returns their values and "$a, $b = foo();" assigns
         * the values of a call.
         */
        if(type == TVAR) {
          uint8_t nt = 0, nt2 = 0;
          uint16_t ns = 0, nl = 0, last = pos;
          while(lexer_peek(text, last+1, &nt, &ns, &nl) >= 0 && nt == TCOMMA &&
                lexer_peek(text, last+2, &nt2, &ns, &nl) >= 0 && nt2 == TVAR) {
            last += 2;
          }
          if(lexer_peek(text, last+1, &nt, &ns, &nl) >= 0 && nt == TSEMICOLON &&
             lexer_peek(text, last+2, &nt2, &ns, &nl) >= 0 && nt2 == TEND) {
            /*
             * The lexer only accepts this behind the last statement of an `on` block:
             * the variables are the return value(s) of the event.
             */
            mathcnt = 0;
            nrret = 0;
            for(uint16_t i=pos;i<=last;i+=2) {
              if(lexer_peek(text, i, &nt, &ns, &nl) < 0) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }
              uint16_t c = varstack_add(text, ns+1, nl, 1);
              uint8_t a = ++mathcnt;
              bc_parent(obj, OP_GETVAL, a, c/sizeof(struct vm_vchar_t), 0);
              bc_parent(obj, OP_PUSH, a, 0, VM_VALUE_HEAP);
              nrret++;
            }
            mathcnt = 0;
            pos = last+2;
            go = TEND;
            ret = TIF;
            continue;
          } else if(last > pos) {
            /* "$a, $b = foo();", the values are assigned behind the call, at the ';' */
            multi_call = last+2;
            pos = last;
          }
        }

        switch(type) {
          case TVAR: {
            pos++;
          } break;
          case TASSIGN: {
            go = TASSIGN;
            ret = TVAR;
          } break;
          case TSEMICOLON: {
            uint16_t tmp = pos;
            while(lexer_peek(text, tmp, &type, &start, &len) > 0 && type != TASSIGN) {
              tmp--;
            }
            if(lexer_peek(text, tmp-1, &type, &start, &len) < 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            if(type != TVAR) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }

            uint16_t a = varstack_add(text, start+1, len, 1);

            /*
             * A string is a value of the variable stack. Its number is positive
             * just like a temporary result before the slots are assigned, so
             * c tells them apart: VM_VALUE_STRING is a value of the variable stack.
             */
            uint8_t valtype = VM_VALUE_HEAP, prevtype = 0;
            uint16_t prevstart = 0, prevlen = 0;
            if(lexer_peek(text, pos-1, &prevtype, &prevstart, &prevlen) >= 0 && prevtype == TSTRING) {
              valtype = VM_VALUE_STRING;
            }
            uint16_t b = 0;
            if(multi_call >= 0) {
              /*
               * The values of the call are on the stack, every variable takes the
               * first one that is left (b is 0), or NULL when there are no more. An
               * OP_CLEAR drops the values that are left.
               */
              uint16_t j = tmp-1;
              while(j >= 2 && lexer_peek(text, j-1, &type, &start, &len) >= 0 && type == TCOMMA) {
                j -= 2;
              }
              for(;j<tmp;j+=2) {
                if(lexer_peek(text, j, &type, &start, &len) < 0) {
                  /* LCOV_EXCL_START*/
                  logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                  return -1;
                  /* LCOV_EXCL_STOP*/
                }
                uint16_t v = varstack_add(text, start+1, len, 1);
                bc_parent(obj, OP_SETVAL, v/sizeof(struct vm_vchar_t), 0, VM_VALUE_HEAP);
              }
              b = bc_parent(obj, OP_CLEAR, 0, 0, 0);
              multi_call = -1;
            } else {
              b = bc_parent(obj, OP_SETVAL, a/sizeof(struct vm_vchar_t), val, valtype);
            }
            int32_t c = bc_before(b);
            if(c >= 0 && gettype(obj->bc.buffer[c]) != OP_GETVAL) {
              mathcnt = 0;
            }
            pos++;

            if(lexer_peek(text, pos, &type, &start, &len) < 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            if(type == TELSE) {
              pos++;
            }
            ret = go;
            go = type;
          } break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }

      } break;
      case TFUNCTION: {
        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }
        switch(type) {
          case TEVENT:
          case TFUNCTION: {
            if(rewind == -1) {
              rewind = pos;
            }
            in_child = pos;
            paren[0] = getval(obj->bc.nrbytes);
            int32_t pos1 = bc_whatfirst(text, pos, TSEMICOLON);
            if(pos1 == -1) {
              /* LCOV_EXCL_START*/
              return -1;
              /* LCOV_EXCL_STOP*/
            } else {
              pos = pos1;
            }
            if(pos > 0) {
              in_child = pos;
              if(lexer_peek(text, pos, &type, &start, &len) < 0) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }
              if(type != LPAREN) {
                pos++;
              }
              go = type;
              ret = TFUNCTION;
            } else {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            }
          } break;
          case RPAREN: {
            if(in_child == -1) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            if(lexer_peek(text, in_child, &type, &start, &len) < 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }

            if(type == TEVENT) {
              if(in_child > 0) {
                uint16_t idx = varstack_add(text, start+1, len, 1);
                bc_parent(obj, OP_CALL, ++mathcnt, idx/sizeof(struct vm_vchar_t), RULE_CALL_EVENT);
                val = mathcnt;
              }
            } else {
              /* The object and the method of the function */
              uint8_t object = getval((*text)[start+1]), method = getval((*text)[start+2]);
              bc_parent(obj, OP_CALL, ++mathcnt, object, method);
              val = mathcnt;
            }

            go = RPAREN;
            ret = TFUNCTION;
          } break;
          case LPAREN: {
            go = LPAREN;
            ret = TFUNCTION;
          } break;
          case TCOMMA: {
            uint8_t next = 0;
            pos++;
            if(lexer_peek(text, pos+1, &next, &start, &len) >= 0 && next == TOPERATOR) {
              /*
               * The next argument is a group of operators: the operand is at `pos`
               * and the operator behind it. This is the same as the lookahead of
               * LPAREN, which is skipped when a call as argument comes first:
               * max(max(1, 2), max(3, 4) - $a, 2 - $a, 3)
               */
              go = TOPERATOR;
              ret = LPAREN;
            } else {
              go = LPAREN;
              ret = TFUNCTION;
            }
          } break;
          /* The lexer refuses every other token */
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }
      } break;
      case TOPERATOR: {
        /*
         * The return value is the positition
         * of the root operator
         */
        int32_t step = bc_parse_math_order(text, obj, &pos, &mathcnt);
        if(step == -1) {
          return -1;
        }
        struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[step];
        val = getval(node->a);

        /*
         * A condition that ends in an arithmetic operation, like "if $a + $b then",
         * has no comparison that sets the result of the test: the condition used the
         * result of an earlier test. Test the value of the operation like the value
         * of a single token condition: "if $a then".
         */
        {
          uint8_t next = 0;
          uint16_t nstart = 0, nlen = 0;
          if(gettype(node->type) >= OP_SUB && gettype(node->type) <= OP_MOD &&
             lexer_peek(text, pos, &next, &nstart, &nlen) >= 0 && next == TTHEN) {
            uint16_t tmp = pos;
            uint8_t a = 0;
            while(tmp > 0 && lexer_peek(text, --tmp, &a, &nstart, &nlen) >= 0) {
              if(a == TTHEN || a == TELSE || a == TELSEIF || a == TIF || a == TSEMICOLON) {
                break;
              }
            }
            if(a == TIF || a == TELSEIF) {
              bc_parent(obj, OP_TEST, val, 0, 0);
            }
          }
        }

        go = ret;
        ret = TOPERATOR;
      } break;
      case RPAREN: {
        if(in_child == -1) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        if(lexer_peek(text, pos+1, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        switch(type) {
          case TCOMMA:
          case TSEMICOLON:
          case TOPERATOR:
          case RPAREN:
          case TTHEN: {
          } break;
          /* The lexer refuses every other token */
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }

        lexer_clear(obj, text, in_child, pos);
        paren[1] = getval(obj->bc.nrbytes);
        bc_group(obj, paren[0], paren[1]);

        pos = rewind;
        rewind = -1;
        in_child = -1;
        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }
        switch(type) {
          case TELSEIF: {
            ret = go;
            go = TIF;
          } break;
          case TASSIGN:
          case TEVENT:
          case TFUNCTION:
          case TIF:
          case TVAR:
          case VPTR: {
            ret = go;
            go = type;
          } break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }
      } break;
      case VPTR: {
        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }
        /*
         * This is the only way to retrieve a VPTR
         * in the (*text) variable.
         */
        uint16_t p = ((getval((*text)[start+sizeof(uint8_t)]) & 0xFF) << 8);
        p |= getval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)]) & 0xFF;

        struct vm_top_t *op = (struct vm_top_t *)&obj->bc.buffer[p];

        if(in_child == -1) {
          if(lexer_peek(text, 0, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
        } else {
          if(lexer_peek(text, in_child, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }
        }

        switch(type) {
          case LPAREN:
          case TEVENT:
          case TFUNCTION:
          case TIF:
          case VPTR:
          break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }

        if(type == VPTR && in_child == -1) {
          if(pos == 0) {
            /*
             * The arguments of the event are done: "on foo($a) then ...". Continue
             * after the `then` like an event without arguments does. Entering
             * the `if` state here made the first statement look for groups in
             * the whole rest of the rule, because it stops at a `then`, so the
             * group of a later statement was compiled before the statements in
             * front of it.
             */
            go = TTHEN;
            ret = TEVENT;
            pos+=2;
          } else {
            go = TIF;
            ret = LPAREN;
            pos++;
          }
        } else if(type == TFUNCTION || type == TEVENT) {
          ret = LPAREN;
          go = type;
          pos++;
        } else if(gettype(op->type) == OP_CALL) {
          pos++;
          ret = TFUNCTION;
          go = type;
        } else {
          pos++;
          ret = LPAREN;
          go = type;
        }
      } break;
      case LPAREN: {
        if(lexer_peek(text, pos+2, &type, &start, &len) >= 0 && type == TOPERATOR) {
          uint8_t a = type;
          /*
           * TOPERATOR is outside of LPAREN / RPAREN set
           * ((1 + 2) / (2 + 3)) + 2
           *                     ^
           */
          if(lexer_peek(text, pos+1, &type, &start, &len) >= 0 && type == RPAREN) {
            /*
             * Check if this is a single argument function call:
             * $a = max(5);
             */
            if(lexer_peek(text, pos-1, &type, &start, &len) >= 0 && type == LPAREN) {
              if(lexer_peek(text, pos, &type, &start, &len) < 0) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }
            } else {
              /*
               * If all previous isn't the case, continue normally
               */
              if(lexer_peek(text, pos, &type, &start, &len) < 0) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }
            }
          } else {
            if(lexer_peek(text, pos, &type, &start, &len) >= 0 && type == TCOMMA) {
              bc_parent(obj, OP_PUSH, val, 0, (ret == TSTRING) ? VM_VALUE_STRING : VM_VALUE_HEAP);
            }
            type = a;
            pos++;
          }
        } else if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        switch(type) {
          case TOPERATOR: {
            go = TOPERATOR;
            ret = LPAREN;
          } break;
          case RPAREN: {
            if(in_child == -1) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            if(lexer_peek(text, in_child, &type, &start, &len) < 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }

            if(ret == TNUMBER || ret == TOPERATOR || ret == TSTRING) {
              if(type == TFUNCTION || (type == TEVENT && in_child > 0)) {
                if(ret == TSTRING) {
                  bc_parent(obj, OP_PUSH, val, 0, VM_VALUE_STRING);
                } else {
                  bc_parent(obj, OP_PUSH, val, 0, VM_VALUE_HEAP);
                }
              }
            }

            /*
             * Don't go back to `in_child` if we are
             * inside a simple hook set: if (3 == 3) then
             *                              ^      ^
             * instead of: $a = max(3, 3)
             * where we can return to TFUNCTION
             */
            if(type == LPAREN) {
              go = RPAREN;
              ret = LPAREN;
            } else {
              ret = go;
              go = type;
            }
          } break;
          case TVAR: {
            ret = go;
            go = type;
            goto TVAR_AS_VALUE;
          } break;
          case LPAREN: {
            pos++;
            if(lexer_peek(text, pos, &type, &start, &len) < 0) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
            if(type == TTHEN) {
              /* LCOV_EXCL_START*/
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
              /* LCOV_EXCL_STOP*/
            }
          } break;
          case VNULL:
          case VINTEGER:
          case VFLOAT:
          case TSTRING:
          case TNUMBER1:
          case TNUMBER2:
          case TNUMBER3: {
            ret = LPAREN;
            go = type;
          } break;
          case TCOMMA: {
            if(ret == TNUMBER || ret == TSTRING) {
              uint8_t a = 0;
              if(in_child == -1) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }
              if(lexer_peek(text, in_child, &a, &start, &len) < 0) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }

              if(a == TFUNCTION || (a == TEVENT && in_child > 0)) {
                if(ret == TSTRING) {
                  bc_parent(obj, OP_PUSH, val, 0, VM_VALUE_STRING);
                } else {
                  bc_parent(obj, OP_PUSH, val, 0, VM_VALUE_HEAP);
                }
              }
            } else if(ret == TOPERATOR) {
              bc_parent(obj, OP_PUSH, val, 0, VM_VALUE_HEAP);
            }

            ret = LPAREN;
            go = TFUNCTION;
          } break;
          case VPTR: {
            if(ret == TFUNCTION) {
              uint8_t a = 0;
              if(in_child == -1) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }
              if(lexer_peek(text, in_child, &a, &start, &len) < 0) {
                /* LCOV_EXCL_START*/
                logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                return -1;
                /* LCOV_EXCL_STOP*/
              }

              if(a == TFUNCTION || a == TEVENT) {
                if(lexer_peek(text, pos, &a, &start, &len) < 0) {
                  /* LCOV_EXCL_START*/
                  logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
                  return -1;
                  /* LCOV_EXCL_STOP*/
                }

                /*
                 * This is the only way to retrieve a VPTR
                 * in the (*text) variable.
                 */
                uint16_t p = ((getval((*text)[start+sizeof(uint8_t)]) & 0xFF) << 8);
                p |= getval((*text)[start+sizeof(uint8_t)+sizeof(uint8_t)]) & 0xFF;

                struct vm_top_t *op = (struct vm_top_t *)&obj->bc.buffer[p];

                bc_parent(obj, OP_PUSH, getval(op->a), 0, 0);
              }
            }

            go = VPTR;
            ret = LPAREN;
          } break;
          /* LCOV_EXCL_START*/
          default: {
            logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
            return -1;
          } break;
          /* LCOV_EXCL_STOP*/
        }
      } break;
      case TEOF:
      case TEND: {
        int32_t lastjmp = getval(obj->bc.nrbytes);
        if(lexer_peek(text, pos, &type, &start, &len) < 0) {
          /* LCOV_EXCL_START*/
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }

        if(type == TEOF) {
          bc_parent(obj, OP_RET, nrret, 0, 0);

          /* The last opcode may be the one that did not fit, the bytecode is not complete then */
          if(bc_overflow == 1) {
            /* LCOV_EXCL_START*/
            return -1;
            /* LCOV_EXCL_STOP*/
          }
          if(bc_assign_slots(obj) < 0) {
            return -1;
          }

          loop = 0;
        } else if(type == TEND) {
          pos++;
          if(lexer_peek(text, pos, &type, &start, &len) < 0) {
            /* LCOV_EXCL_START*/
            logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
            return -1;
            /* LCOV_EXCL_STOP*/
          }

          int16_t step = getval(obj->bc.nrbytes);
          struct vm_top_t *jmp = NULL;

          while((lastjmp = bc_before(lastjmp))) {
            if(gettype(obj->bc.buffer[lastjmp]) == OP_JMP) {
              jmp = (struct vm_top_t *)&obj->bc.buffer[lastjmp];
              if((int8_t)getval(jmp->b) == depth) {
                if(((step-lastjmp)/sizeof(struct vm_top_t)) > UINT8_MAX) {
                  logprintf_P(F("ERROR: Block too long (a jump over more than %d operations)"), UINT8_MAX);
                  return -1;
                }
                setval(jmp->b, 0);
                setval(jmp->a, ((step-lastjmp)/sizeof(struct vm_top_t)));
              }
            }
          }

          switch(type) {
            case TELSE: {
              pos++;
            } break;
            case TEND:
            case TEOF:
            case TIF:
            case TVAR:
            case TFUNCTION:
            case TEVENT:
            case TELSEIF: {
            } break;
            /* LCOV_EXCL_START*/
            default: {
              logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
              return -1;
            } break;
            /* LCOV_EXCL_STOP*/
          }

          ret = TIF;
          go = type;
          depth--;
        } else {
          /* LCOV_EXCL_START*/
          logprintf_P(F("ERROR: Unexpected token (%d)"), __LINE__);
          return -1;
          /* LCOV_EXCL_STOP*/
        }
      } break;
    }
  }

  return 0;
}

/*
 * Move the first value on the stack into heap slot (offset) a of the rule and
 * clear the stack: more values are dropped. Used for the result of a function
 * and for the value an event returns.
 */
/*
 * The values of a call that is assigned to more variables stay on the stack:
 * it is followed by an OP_SETVAL that takes its value from the stack (b is 0).
 * That opcode is only generated behind such a call. The bytecode always ends
 * with an OP_RET, so there is always an opcode behind a call.
 */
static uint8_t vm_values_kept(struct rules_t *obj, uint16_t pos) {
  struct vm_top_t *next = (struct vm_top_t *)&obj->bc.buffer[pos];

  return gettype(next->type) == OP_SETVAL && getval(next->b) == 0 && getval(next->c) == VM_VALUE_HEAP;
}

static int8_t vm_store_result(struct rules_t *obj, int16_t a) {
    switch(rules_type(1)) {
      case VNULL: {
        vm_heap_drop(obj, a);
        struct vm_vnull_t *upd = (struct vm_vnull_t *)&obj->heap->buffer[a];
        setval(upd->type, VNULL);
      } break;
      case VINTEGER: {
        int32_t x = rules_tointeger(1);
        vm_heap_drop(obj, a);
        struct vm_vinteger_t *upd = (struct vm_vinteger_t *)&obj->heap->buffer[a];
        setval(upd->type, VINTEGER);
        setval(upd->value[0], ((uint32_t)x >> 16) & 0xFF);
        setval(upd->value[1], ((uint32_t)x >> 8) & 0xFF);
        setval(upd->value[2], ((uint32_t)x) & 0xFF);
      } break;
      case VCHAR: {
        /*
         * rules_type only returns VCHAR for a VPTR at a valid position of the stack
         */
        int16_t offset = vm_val_pos(1);
        struct vm_vptr_t *node = (struct vm_vptr_t *)&stack->buffer[offset];

        struct vm_vptr_t *upd = (struct vm_vptr_t *)&obj->heap->buffer[a];
        vm_heap_setptr(upd, getval(node->value));
      } break;
      case VFLOAT: {
        float f = rules_tofloat(1);
        uint32_t x = 0;
        float2uint32(f, &x);

        vm_heap_drop(obj, a);
        struct vm_vfloat_t *upd = (struct vm_vfloat_t *)&obj->heap->buffer[a];

        setval(upd->type, VFLOAT | ((((uint32_t)x >> 29) & 0x7) << 5));
        setval(upd->value[0], ((uint32_t)x >> 21) & 0xFF);
        setval(upd->value[1], ((uint32_t)x >> 13) & 0xFF);
        setval(upd->value[2], ((uint32_t)x >> 5) & 0xFF);
      } break;
      /* LCOV_EXCL_START*/
      default: {
        logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
        return -1;
      } break;
      /* LCOV_EXCL_STOP*/
    }

  while(rules_gettop() > 0) {
    rules_remove(1);
  }
  return 0;
}

static int8_t rule_run_impl(struct rules_t *obj, uint8_t validate) {
  uint16_t pos = 0;
  uint8_t t = 0;

  /*
   * This approach is much faster than a switch
   * Initialize once for even better performance
   */

  if(jmptbl[1] == NULL) {
    void *tmp[JMPSIZE] = {
      NULL,             //                0
      &&STEP_OP_MATH,   // OP_EQ,         1
      &&STEP_OP_MATH,   // OP_NE,         2
      &&STEP_OP_MATH,   // OP_LT,         3
      &&STEP_OP_MATH,   // OP_LE,         4
      &&STEP_OP_MATH,   // OP_GT,         5
      &&STEP_OP_MATH,   // OP_GE,         6
      &&STEP_OP_MATH,   // OP_AND,        7
      &&STEP_OP_MATH,   // OP_OR,         8
      &&STEP_OP_MATH,   // OP_SUB,        9
      &&STEP_OP_MATH,   // OP_ADD,        10
      &&STEP_OP_MATH,   // OP_DIV,        11
      &&STEP_OP_MATH,   // OP_MUL,        12
      &&STEP_OP_MATH,   // OP_POW,        13
      &&STEP_OP_MATH,   // OP_MOD,        14
      &&STEP_TEST,      // OP_JMP,        15
      &&STEP_JMP,       // OP_JMP,        15
      &&STEP_SETVAL,    // OP_SETVAL,     16
      &&STEP_GETVAL,    // OP_GETVAL,     17
      &&STEP_PUSH,      // OP_PUSH,       18
      &&STEP_CALL,      // OP_CALL,       19
      &&STEP_CLEAR,     // OP_CLEAR,      20
      &&STEP_RET,       // OP_RET         21
      &&STEP_OP_EQ,     // OP_EQ          22
      &&STEP_OP_NE,     // OP_NE          23
      &&STEP_OP_LT,     // OP_LT          24
      &&STEP_OP_LE,     // OP_LE          25
      &&STEP_OP_GT,     // OP_GT          26
      &&STEP_OP_GE,     // OP_GE          27
      &&STEP_OP_AND,    // OP_AND         28
      &&STEP_OP_OR,     // OP_OR          29
      &&STEP_OP_SUB,    // OP_SUB         30
      &&STEP_OP_ADD,    // OP_ADD         31
      &&STEP_OP_DIV,    // OP_DIV         32
      &&STEP_OP_MUL,    // OP_MUL         33
      &&STEP_OP_POW,    // OP_POW         34
      &&STEP_OP_MOD,    // OP_MOD         35
    };
    memcpy(&jmptbl, &tmp, sizeof(tmp));
  }

  vm_stack_clear();

/*****************/
  BEGIN:
    if(stack_overflow == 1) {
      stack_overflow = 0;
      logprintf_P(F("ERROR: stack overflow, the rule needs more stack than the memory pool has left"));
      vm_stack_clear();
      return -1;
    }
    uint8_t type = gettype(obj->bc.buffer[pos]);
#ifdef DEBUG
    printf("rule #%d, pos: %lu, op_id: %d, op: %s\n", obj->nr, pos/sizeof(struct vm_top_t), type, op_names[type].name);
#endif
    goto *jmptbl[type];
/*****************/

/*****************/
  STEP_OP_MATH: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];
    int16_t a = vm_val_pos((int8_t)getval(node->a));
    int16_t b = vm_val_pos((int8_t)getval(node->b));
    int16_t c = vm_val_pos((int8_t)getval(node->c));

#if RULES_VALIDATE_BYTECODE
    if((int8_t)getval(node->a) >= 0) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if((int8_t)getval(node->b) >= 0) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if((int8_t)getval(node->c) >= 0) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if(b > getval(obj->heap->nrbytes)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if(c > getval(obj->heap->nrbytes)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
#endif

    float nr = 0, var = 0;
    float x = 0, y = 0;
    uint8_t x_type = gettype(obj->heap->buffer[b]);
    uint8_t y_type = gettype(obj->heap->buffer[c]);

    if(x_type == VINTEGER) {
      struct vm_vinteger_t *node1 = (struct vm_vinteger_t *)&obj->heap->buffer[b];
      uint32_t val = 0;

      val |= getval(node1->value[0]) << 16;
      val |= getval(node1->value[1]) << 8;
      val |= getval(node1->value[2]);

      /*
       * Correctly restore sign
       */
      if(val & RULES_INTEGER_SIGN_BIT) {
        val |= RULES_INTEGER_SIGN_EXTEND_MASK;
        x = ((float)(val*-1))*-1;
      } else {
        x = (float)val;
      }
    } else if(x_type == VFLOAT) {
      struct vm_vfloat_t *node = (struct vm_vfloat_t *)&obj->heap->buffer[b];
      uint32_t val = 0;

      val |= (getval(node->type) >> 5) << 29;
      val |= getval(node->value[0]) << 21;
      val |= getval(node->value[1]) << 13;
      val |= getval(node->value[2]) << 5;

      uint322float(val, &x);
    } else if(x_type == VNULL) {
#ifndef DEBUG
      goto STEP_IS_NULL;
#endif
    } else if(is_math(type)) {
      uint8_t i = 0;
      const char *op = NULL;
      for(i=0;i<nr_rule_operators;i++) {
        if(rule_operators[i].opcode == type) {
          op = rule_operators[i].name;
          break;
        }
      }
      logprintf_P(F("ERROR: cannot compute %s with a left char value"), op);
      return -1;
    } else if(is_op_and_math(type)) {
      uint8_t i = 0;
      const char *op = NULL;
      for(i=0;i<nr_rule_operators;i++) {
        if(rule_operators[i].opcode == type) {
          op = rule_operators[i].name;
          break;
        }
      }
      logprintf_P(F("ERROR: cannot compare %s with a left char value"), op);
      return -1;
    }
    if(y_type == VINTEGER) {
      struct vm_vinteger_t *node1 = (struct vm_vinteger_t *)&obj->heap->buffer[c];
      uint32_t val = 0;
      val |= getval(node1->value[0]) << 16;
      val |= getval(node1->value[1]) << 8;
      val |= getval(node1->value[2]);

      /*
       * Correctly restore sign
       */
      if(val & RULES_INTEGER_SIGN_BIT) {
        val |= RULES_INTEGER_SIGN_EXTEND_MASK;
        y = ((float)(val*-1))*-1;
      } else {
        y = (float)val;
      }
    } else if(y_type == VFLOAT) {
      struct vm_vfloat_t *node = (struct vm_vfloat_t *)&obj->heap->buffer[c];
      uint32_t val = 0;

      val |= (getval(node->type) >> 5) << 29;
      val |= getval(node->value[0]) << 21;
      val |= getval(node->value[1]) << 13;
      val |= getval(node->value[2]) << 5;

      uint322float(val, &y);
    } else if(y_type == VNULL) {
      goto STEP_IS_NULL;
    } else if(is_math(type)) {
      uint8_t i = 0;
      const char *op = NULL;
      for(i=0;i<nr_rule_operators;i++) {
        if(rule_operators[i].opcode == type) {
          op = rule_operators[i].name;
          break;
        }
      }
      logprintf_P(F("ERROR: cannot compute %s with a right char value"), op);
      return -1;
    } else if(is_op_and_math(type)) {
      uint8_t i = 0;
      const char *op = NULL;
      for(i=0;i<nr_rule_operators;i++) {
        if(rule_operators[i].opcode == type) {
          op = rule_operators[i].name;
          break;
        }
      }
      logprintf_P(F("ERROR: cannot compare %s with a right char value"), op);
      return -1;
    }
#ifdef DEBUG
    if(x_type == VNULL) {
      goto STEP_IS_NULL;
    }
#endif

    goto *jmptbl[type+22];

    STEP_OP_ADD:
      var = x+y;
      goto STEP_MATH_RESULT;
    STEP_OP_DIV:
      var = x/y;
      goto STEP_MATH_RESULT;
    STEP_OP_SUB:
      var = x-y;
      goto STEP_MATH_RESULT;
    STEP_OP_MUL:
      var = x*y;
      goto STEP_MATH_RESULT;
    STEP_OP_POW:
      var = powf(x, y);
      goto STEP_MATH_RESULT;
    STEP_OP_MOD:
      var = fmodf(x, y);
      goto STEP_MATH_RESULT;
    STEP_OP_EQ:
      t = var = (fabsf(x - y) < EPSILON);
      goto STEP_OP_RESULT;
    STEP_OP_NE:
      t = var = (fabsf(x - y) >= EPSILON);
      goto STEP_OP_RESULT;
    STEP_OP_OR:
      t = var = (x > 0 || y > 0);
      goto STEP_OP_RESULT;
    STEP_OP_AND:
      t = var = (x > 0 && y > 0);
      goto STEP_OP_RESULT;
    STEP_OP_LT:
      t = var = (x < y);
      goto STEP_OP_RESULT;
    STEP_OP_LE:
      t = var = (x <= y);
      goto STEP_OP_RESULT;
    STEP_OP_GT:
      t = var = (x > y);
      goto STEP_OP_RESULT;
    STEP_OP_GE:
      t = var = (x >= y);
      goto STEP_OP_RESULT;

    t = 1;

    STEP_IS_NULL: {
#ifdef DEBUG
    {
      const char *op = NULL;
      uint8_t i = 0;
      for(i=0;i<nr_rule_operators;i++) {
        if(rule_operators[i].opcode == type) {
          op = rule_operators[i].name;
          break;
        }
      }

      if(x_type != VNULL && y_type != VNULL) {
        /* LCOV_EXCL_START*/
        printf("\t%g %s %g = %g -> %d\n", (double)x, op, (double)y, (double)var, vm_val_posr(a));
        /* LCOV_EXCL_STOP*/
      } else if(x_type != VNULL && y_type == VNULL) {
        printf("\t%g %s NULL = %g -> %d\n", (double)x, op, (double)var, vm_val_posr(a));
      } else if(x_type == VNULL && y_type != VNULL) {
        printf("\tNULL %s %g = %g -> %d\n", op, (double)y, (double)var, vm_val_posr(a));
      } else {
        printf("\tNULL %s NULL = NULL -> %d\n", op, vm_val_posr(a));
      }
    }
#endif

      /*
       * A comparison with NULL is not true. t holds the outcome of the last
       * comparison, so it can't be left as the previous operation made it:
       * "if NULL <= (1 && 1) then".
       */
      if(!is_math(type)) {
        t = 0;
      }

      vm_heap_drop(obj, a);
      struct vm_vnull_t *value = (struct vm_vnull_t *)&obj->heap->buffer[a];
      setval(value->type, VNULL);

      pos += sizeof(struct vm_top_t);
      goto BEGIN;
    }

    STEP_OP_RESULT: {
#ifdef DEBUG
      {
        const char *op = NULL;
        uint8_t i = 0;
        for(i=0;i<nr_rule_operators;i++) {
          if(rule_operators[i].opcode == type) {
            op = rule_operators[i].name;
            break;
          }
        }

        if(x_type == VNULL && y_type == VNULL) {
          /* LCOV_EXCL_START*/
          printf("\tNULL %s %g = %g -> %d\n", op, (double)y, (double)var, vm_val_posr(a));
        } else if(x_type != VNULL && y_type == VNULL) {
          printf("\tNULL %s %g = %g -> %d\n", op, (double)x, (double)var, vm_val_posr(a));
          /* LCOV_EXCL_STOP*/
        } else if(x_type != VNULL && y_type != VNULL) {
          printf("\t%g %s %g = %g -> %d\n", (double)x, op, (double)y, (double)var, vm_val_posr(a));
        } else {
          /* LCOV_EXCL_START*/
          printf("\tNULL %s NULL = NULL -> %d\n", op, vm_val_posr(a));
          /* LCOV_EXCL_STOP*/
        }
      }
#endif
      vm_heap_drop(obj, a);
      struct vm_vinteger_t *value = (struct vm_vinteger_t *)&obj->heap->buffer[a];
      setval(value->type, VINTEGER);
      setval(value->value[0], 0);
      setval(value->value[1], 0);
      setval(value->value[2], var);

      pos += sizeof(struct vm_top_t);
      goto BEGIN;
    }

    STEP_MATH_RESULT: {
#ifdef DEBUG
      {
        const char *op = NULL;
        uint8_t i = 0;
        for(i=0;i<nr_rule_operators;i++) {
          if(rule_operators[i].opcode == type) {
            op = rule_operators[i].name;
            break;
          }
        }

        if(x_type == VNULL && y_type == VNULL) {
          /* LCOV_EXCL_START*/
          printf("\tNULL %s %g = %g -> %d\n", op, (double)y, (double)var, vm_val_posr(a));
        } else if(x_type != VNULL && y_type == VNULL) {
          printf("\tNULL %s %g = %g -> %d\n", op, (double)x, (double)var, vm_val_posr(a));
          /* LCOV_EXCL_STOP*/
        } else if(x_type != VNULL && y_type != VNULL) {
          printf("\t%g %s %g = %g -> %d\n", (double)x, op, (double)y, (double)var, vm_val_posr(a));
        } else {
          /* LCOV_EXCL_START*/
          printf("\tNULL %s NULL = NULL -> %d\n", op, vm_val_posr(a));
          /* LCOV_EXCL_STOP*/
        }
      }
#endif
      if(modff(var, &nr) == 0 && var >= -8388608.0f && var <= 8388607.0f) {
        vm_heap_drop(obj, a);
        struct vm_vinteger_t *value = (struct vm_vinteger_t *)&obj->heap->buffer[a];
        setval(value->type, VINTEGER);
        setval(value->value[0], ((uint32_t)var >> 16) & 0xFF);
        setval(value->value[1], ((uint32_t)var >> 8) & 0xFF);
        setval(value->value[2], ((uint32_t)var) & 0xFF);
      } else {
        float f = float32to27(var);
        uint32_t x = 0;
        float2uint32(f, &x);

        vm_heap_drop(obj, a);
        struct vm_vfloat_t *value = (struct vm_vfloat_t *)&obj->heap->buffer[a];
        setval(value->type, VFLOAT | ((((uint32_t)x >> 29) & 0x7) << 5));
        setval(value->value[0], ((uint32_t)x >> 21) & 0xFF);
        setval(value->value[1], ((uint32_t)x >> 13) & 0xFF);
        setval(value->value[2], ((uint32_t)x >> 5) & 0xFF);
      }

      pos += sizeof(struct vm_top_t);
      goto BEGIN;
    }
  }
/*****************/

/*****************/
  STEP_JMP: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];
#if RULES_VALIDATE_BYTECODE
    /* LCOV_EXCL_START*/
    if((uint8_t)getval(node->a) <= 0) {
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
    }
    /* LCOV_EXCL_STOP*/
#endif

    if(t == 1 || validate == 1) {
      pos += sizeof(struct vm_top_t);
    } else {
      /*
       * A jump is always forward and its distance is an unsigned byte (the
       * check above reads it that way). Reading it as an int8_t sent a jump
       * over more than 127 operations backwards, outside of the bytecode.
       */
      pos += (sizeof(struct vm_top_t)*(uint8_t)getval(node->a));
    }

    t = 0;

    goto BEGIN;
  }
/*****************/

/*****************/
  STEP_TEST: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];
    int16_t a = vm_val_pos((int8_t)getval(node->a));

    float x = 0;
    uint8_t x_type = gettype(obj->heap->buffer[a]);

    if(x_type == VINTEGER) {
      struct vm_vinteger_t *node1 = (struct vm_vinteger_t *)&obj->heap->buffer[a];
      uint32_t val = 0;

      val |= getval(node1->value[0]) << 16;
      val |= getval(node1->value[1]) << 8;
      val |= getval(node1->value[2]);

      /*
       * Correctly restore sign
       */
      if(val & RULES_INTEGER_SIGN_BIT) {
        val |= RULES_INTEGER_SIGN_EXTEND_MASK;
        x = ((float)(val*-1))*-1;
      } else {
        x = (float)val;
      }
      t = (x > 0);
    } else if(x_type == VFLOAT) {
      struct vm_vfloat_t *node = (struct vm_vfloat_t *)&obj->heap->buffer[a];
      uint32_t val = 0;

      val |= (getval(node->type) >> 5) << 29;
      val |= getval(node->value[0]) << 21;
      val |= getval(node->value[1]) << 13;
      val |= getval(node->value[2]) << 5;

      uint322float(val, &x);
      t = (x > 0);
    } else if(x_type == VNULL) {
      t = 0;
    } else if(x_type == VCHAR || x_type == VPTR) {
      /*
       * Only a variable or the result of a function can be a string here, as
       * a pointer to the string. A string is no condition, the result of the
       * test before would stay.
       */
      logprintf_P(F("ERROR: A string is no condition (%d)"), __LINE__);
      return -1;
    }

#ifdef DEBUG
    if(t == 1) {
      printf("\t= TRUE\n");
    } else {
      printf("\t= FALSE\n");
    }
#endif


    pos += sizeof(struct vm_top_t);
    goto BEGIN;
  }
/*****************/

/*****************/
  STEP_GETVAL: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];

    /* b is a position in the variable stack, and has no sign */
    uint16_t b = (uint8_t)getval(node->b)*sizeof(struct vm_vchar_t);
    int16_t a = vm_val_pos(getval(node->a));

#if RULES_VALIDATE_BYTECODE
    if((int8_t)getval(node->a) >= 0 || b + sizeof(struct vm_vchar_t) > varstack->nrbytes) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if(a > getval(obj->heap->nrbytes)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if(b + sizeof(struct vm_vchar_t) > varstack->nrbytes) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
#endif

    vm_stack_push(b, &varstack->buffer[b]);

    {
      uint8_t top = rules_gettop();
      rule_options.vm_value_get(obj);
      /*
       * The callback must push exactly one value on top of the name. A host
       * that has nothing to return for a known name (a sensor that is not
       * there, a topic without data) may return without pushing anything. That
       * is the same as no value, so it becomes NULL instead of an error.
       */
      if(rules_gettop() == top) {
        rules_pushnil();
      }
    }

#if RULES_VALIDATE_BYTECODE
    /* LCOV_EXCL_START*/
    if(rules_gettop() < 2) {
      logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
      return -1;
    }
#endif

    /* LCOV_EXCL_STOP*/
    switch(rules_type(-1)) {
      case VNULL: {
        vm_heap_drop(obj, a);
        struct vm_vnull_t *upd = (struct vm_vnull_t *)&obj->heap->buffer[a];
        setval(upd->type, VNULL);
      } break;
      case VINTEGER: {
        int32_t x = rules_tointeger(-1);
        vm_heap_drop(obj, a);
        struct vm_vinteger_t *upd = (struct vm_vinteger_t *)&obj->heap->buffer[a];
        setval(upd->type, VINTEGER);
        setval(upd->value[0], ((uint32_t)x >> 16) & 0xFF);
        setval(upd->value[1], ((uint32_t)x >> 8) & 0xFF);
        setval(upd->value[2], ((uint32_t)x) & 0xFF);
      } break;
      case VCHAR: {
        /*
         * rules_type only returns VCHAR for a VPTR at a valid position of the stack
         */
        int16_t offset = getval(stack->nrbytes)-vm_val_pos(-1);
        struct vm_vptr_t *node = (struct vm_vptr_t *)&stack->buffer[offset];

        struct vm_vptr_t *upd = (struct vm_vptr_t *)&obj->heap->buffer[a];
        vm_heap_setptr(upd, getval(node->value));
      } break;
      case VFLOAT: {
        float f = rules_tofloat(-1);
        uint32_t x = 0;
        float2uint32(f, &x);

        vm_heap_drop(obj, a);
        struct vm_vfloat_t *upd = (struct vm_vfloat_t *)&obj->heap->buffer[a];

        setval(upd->type, VFLOAT | ((((uint32_t)x >> 29) & 0x7) << 5));
        setval(upd->value[0], ((uint32_t)x >> 21) & 0xFF);
        setval(upd->value[1], ((uint32_t)x >> 13) & 0xFF);
        setval(upd->value[2], ((uint32_t)x >> 5) & 0xFF);

      } break;
      /* LCOV_EXCL_START*/
      default: {
        /*
         * Only reachable with a token stream that is not valid.
         */
        logprintf_P(F("ERROR: Invalid token in rule"));
        return -1;
      } break;
      /* LCOV_EXCL_STOP*/
    }

    rules_remove(-1);
    rules_remove(-1);

    pos += sizeof(struct vm_top_t);

    goto BEGIN;
  }
/*****************/

/*****************/
  STEP_SETVAL: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];

#if RULES_VALIDATE_BYTECODE
    if(getval(node->c) > VM_VALUE_STRING ||
       ((uint8_t)getval(node->a)+1)*sizeof(struct vm_vchar_t) > varstack->nrbytes ||
       (getval(node->c) == VM_VALUE_HEAP && (int8_t)getval(node->b) > 0) ||
       (getval(node->c) == VM_VALUE_STRING && getval(node->b) == 0)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
#endif

    /*
     * c is VM_VALUE_STRING when b is a position in the variable stack. Otherwise b is a slot
     * of the heap (< 0) or 0 for the value on top of the stack.
     */
    if(getval(node->c) == VM_VALUE_HEAP && (int8_t)getval(node->b) < 0) {
      uint16_t a = (uint8_t)getval(node->a)*sizeof(struct vm_vchar_t);
      int16_t b = vm_val_pos((int8_t)getval(node->b));

#if RULES_VALIDATE_BYTECODE
      if(b > getval(obj->heap->nrbytes)) {
        /* LCOV_EXCL_START*/
        logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
        return -1;
        /* LCOV_EXCL_STOP*/
      }
#endif

#ifdef DEBUG
      struct vm_vchar_t *var = (struct vm_vchar_t *)&varstack->buffer[a];
      switch(gettype(obj->heap->buffer[b])) {
        case VINTEGER: {
          struct vm_vinteger_t *out = (struct vm_vinteger_t *)&obj->heap->buffer[b];
          uint32_t val = 0;
          val |= getval(out->value[0]) << 16;
          val |= getval(out->value[1]) << 8;
          val |= getval(out->value[2]);

          /*
           * Correctly restore sign
           */
          if(val & RULES_INTEGER_SIGN_BIT) {
            val |= RULES_INTEGER_SIGN_EXTEND_MASK;
          }
          printf("%s = %d\n", (const char *)var->value, val);
        } break;
        case VNULL: {
          printf("%s = NULL\n", (const char *)var->value);
        } break;
      }
#endif
      vm_stack_push(a, &varstack->buffer[a]);
      vm_stack_push(b, &obj->heap->buffer[b]);

      rule_options.vm_value_set(obj);

      rules_remove(-1);
      rules_remove(-1);

      vm_stack_clear();
    } else if(getval(node->c) == VM_VALUE_STRING) {
      uint16_t a = (uint8_t)getval(node->a)*sizeof(struct vm_vchar_t);
      uint16_t b = (uint8_t)(getval(node->b)-1)*sizeof(struct vm_vchar_t);

#if RULES_VALIDATE_BYTECODE
      if(b + sizeof(struct vm_vchar_t) > varstack->nrbytes) {
        /* LCOV_EXCL_START*/
        logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
        return -1;
        /* LCOV_EXCL_STOP*/
      }
#endif

      vm_stack_push(a, &varstack->buffer[a]);
      vm_stack_push(b, &varstack->buffer[b]);

      rule_options.vm_value_set(obj);

      rules_remove(-1);
      rules_remove(-1);

      vm_stack_clear();
    } else { // node->b == 0
      uint16_t a = (uint8_t)getval(node->a)*sizeof(struct vm_vchar_t);
      uint16_t b = ((int8_t)getval(node->b)+1)*rule_max_var_bytes();

      if(rules_gettop() >= 1) {
        vm_stack_push(a, &varstack->buffer[a]);
        vm_stack_push(b, &stack->buffer[b]);
        rules_remove((int8_t)getval(node->b)+1);
      } else {
        vm_stack_push(a, &varstack->buffer[a]);
        rules_pushnil();
      }

      rule_options.vm_value_set(obj);

      rules_remove(-1);
      rules_remove(-1);
    }
    /*
     * A comparison that is used as a value leaves t set. The jump at the end
     * of a branch relies on t being 0, so the statement must not leave it.
     */
    t = 0;
    pos += sizeof(struct vm_top_t);

    goto BEGIN;
  }

  STEP_PUSH: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];

#if RULES_VALIDATE_BYTECODE
    if(getval(node->c) > VM_VALUE_STRING ||
       (getval(node->c) == VM_VALUE_HEAP && (int8_t)getval(node->a) >= 0) ||
       (getval(node->c) == VM_VALUE_STRING && getval(node->a) == 0)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
#endif

    /* c is VM_VALUE_STRING when a is a position in the variable stack, otherwise a slot of the heap */
    if(getval(node->c) == VM_VALUE_HEAP) {
      int16_t a = vm_val_pos((int8_t)getval(node->a));

#if RULES_VALIDATE_BYTECODE
      if(a > getval(obj->heap->nrbytes)) {
        /* LCOV_EXCL_START*/
        logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
        return -1;
        /* LCOV_EXCL_STOP*/
      }
#endif

      vm_stack_push(a, &obj->heap->buffer[a]);
    } else {
      uint16_t a = (uint8_t)(getval(node->a)-1)*sizeof(struct vm_vchar_t);

#if RULES_VALIDATE_BYTECODE
      if(a + sizeof(struct vm_vchar_t) > varstack->nrbytes) {
        /* LCOV_EXCL_START*/
        logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
        return -1;
        /* LCOV_EXCL_STOP*/
      }
#endif

      vm_stack_push(a, &varstack->buffer[a]);
    }

    pos += sizeof(struct vm_top_t);

    goto BEGIN;
  }
/*****************/

/*****************/
  STEP_CALL: {
    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[pos];
    int16_t a = vm_val_pos((int8_t)getval(node->a));
    /*
     * b is the object and c the method of a function. For an event c is
     * RULE_CALL_EVENT, and b is the position of the name of the event in the
     * variable stack.
     */
    uint16_t b = (uint8_t)getval(node->b);
    uint16_t c = (uint8_t)getval(node->c);
    /*
     * When the values of the call are assigned to more variables, the call is
     * followed by OP_SETVALs that take them from the stack. They stay there.
     */
    uint8_t keep = vm_values_kept(obj, pos+sizeof(struct vm_top_t));

#if RULES_VALIDATE_BYTECODE
    if((int8_t)getval(node->a) > 0) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if((c != RULE_CALL_EVENT && b == 0 && c >= nr_rule_functions) ||
       (c != RULE_CALL_EVENT && b > 0 && (b > nr_rule_objects || c >= rule_objects[b-1].nrmethods)) ||
       (c == RULE_CALL_EVENT && (b+1)*sizeof(struct vm_vchar_t) > varstack->nrbytes)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
    if(a > getval(obj->heap->nrbytes)) {
      /* LCOV_EXCL_START*/
      logprintf_P(F("FATAL: Internal error in %s #%d pos (%d)"), __FUNCTION__, __LINE__, pos/4);
      return -1;
      /* LCOV_EXCL_STOP*/
    }
#endif

    if(c != RULE_CALL_EVENT) {
      struct rule_function_t *method = (b == 0) ? &rule_functions[c] : &rule_objects[b-1].methods[c];
      if(method->callback() != 0) {
        logprintf_P(F("FATAL: function call '%s' failed"), method->name);
        return -1;
      }
      /*
       * A call without a result slot has "a" 0. That also maps to heap offset 4,
       * which is the offset of the first heap slot (-1), so the offset can't be
       * used to tell the two apart: the result of the first call of a rule,
       * for example "$s = concat('x', 'y');", was dropped.
       */
      if(keep == 0 && rules_gettop() >= 1 && (int8_t)getval(node->a) != 0) {
        if(vm_store_result(obj, a) < 0) {
          /* LCOV_EXCL_START*/
          return -1;
          /* LCOV_EXCL_STOP*/
        }
      }
    } else {
      struct vm_vchar_t *var = (struct vm_vchar_t *)&varstack->buffer[b*sizeof(struct vm_vchar_t)];
      int8_t cbret = rule_options.event_cb(obj, var->value);
      if(cbret == 1) {
        /*
         * The callback only tells us which rule to call (ctx.go). We link the
         * called rule to its caller (ctx.ret) ourselves, but only after
         * checking that the called rule isn't already part of the active call
         * chain. That makes direct (foo -> foo) and mutual (foo -> bar -> foo)
         * recursion impossible, instead of a hang. The chain length is bounded
         * as an extra safety net.
         */
        struct rules_t *target = obj->ctx.go;
        uint16_t depth = 0;
        if(target != NULL) {
          for(struct rules_t *c = obj; c != NULL; c = c->ctx.ret) {
            if(c == target || depth >= UINT8_MAX) {
              logprintf_P(F("ERROR: Recursive rule call"));
              target = NULL;
              break;
            }
            depth++;
          }
        }
        if(target == NULL) {
          obj->ctx.go = NULL;
          cbret = -1;
        }
      }

      if(cbret == 1) {
        setval(obj->cont, pos+sizeof(struct vm_top_t));

        obj->ctx.go->ctx.ret = obj;
        obj = obj->ctx.go;
        pos = 0;

#ifdef DEBUG
        printf("\n");
#endif

        goto BEGIN;
      } else {
        while(rules_gettop() > 0) {
          rules_remove(1);
        }
      }
    }

    /* See STEP_SETVAL. */
    t = 0;
    pos += sizeof(struct vm_top_t);

    goto BEGIN;
  }
/*****************/

/*****************/
  STEP_CLEAR: {

    vm_stack_clear();
    pos += sizeof(struct vm_top_t);

    goto BEGIN;
  }

  STEP_RET: {
    if(rule_options.done_cb != NULL) {
      rule_options.done_cb(obj);
    }
    /*
     * The values an event returns are the last values on the stack, the
     * arguments that are left below them are dropped.
     */
    uint8_t nrret = getval(((struct vm_top_t *)&obj->bc.buffer[pos])->a);
    while(rules_gettop() > nrret) {
      rules_remove(1);
    }
    vm_heap_release(obj);
    if(obj->ctx.ret != NULL) {
      struct rules_t *newctx = obj->ctx.ret;
      obj->ctx.ret = NULL;
      obj->ctx.go = NULL;

      obj = newctx;
      pos = getval(obj->cont);
      /*
       * The result of the call is in the heap slot of the OP_CALL in front of
       * the position to continue at.
       */
      struct vm_top_t *call = (struct vm_top_t *)&obj->bc.buffer[pos-sizeof(struct vm_top_t)];
      if(vm_values_kept(obj, pos) > 0) {
        /* The values stay on the stack for the variables that are assigned */
      } else if((int8_t)getval(call->a) != 0) {
        if(nrret >= 1) {
          if(vm_store_result(obj, vm_val_pos((int8_t)getval(call->a))) < 0) {
            /* LCOV_EXCL_START*/
            return -1;
            /* LCOV_EXCL_STOP*/
          }
        } else {
          int16_t a = vm_val_pos((int8_t)getval(call->a));
          vm_heap_drop(obj, a);
          struct vm_vnull_t *upd = (struct vm_vnull_t *)&obj->heap->buffer[a];
          setval(upd->type, VNULL);
        }
      }

#ifdef DEBUG
      printf("\n");
#endif

    } else {
      while(rules_gettop() > 0) {
        rules_remove(1);
      }
      setval(obj->cont, 0);

      return 0;
    }
    goto BEGIN;
  }
}

/* The VM uses shared global state; reject recursive entry into the interpreter.
 *
 * This is a non-blocking guard: a caller that finds the interpreter active
 * receives -1 instead of waiting. On the ESP8266 (Xtensa lx106) the core has
 * no atomic read-modify-write instruction and the GCC __sync builtins are not
 * guaranteed to be available, so a plain flag is used there. The ESP8266 runs
 * a single thread of execution, which makes the flag sufficient to reject a
 * recursive call from a callback. Everywhere else the guard is atomic.
 */

static volatile int rule_run_active = 0;

#if defined(ESP8266)
  #define RULE_RUN_ENTER() (rule_run_active ? 1 : ((rule_run_active = 1), 0))
  #define RULE_RUN_LEAVE() do { rule_run_active = 0; } while(0)
#else
  #define RULE_RUN_ENTER() __sync_lock_test_and_set(&rule_run_active, 1)
  #define RULE_RUN_LEAVE() __sync_lock_release(&rule_run_active)
#endif

int8_t rule_run(struct rules_t *obj, uint8_t validate) {
  if(RULE_RUN_ENTER()) {
    return -1;
  }

  int8_t result = rule_run_impl(obj, validate);
  RULE_RUN_LEAVE();
  return result;
}

#ifdef DEBUG
static void print_heap(struct rules_t *obj) {
  uint16_t size = getval(obj->heap->nrbytes), i = 0;

  for(i=4;i<size;i+=rule_max_var_bytes()) {
    uint8_t type = gettype(obj->heap->buffer[i]);
    printf("%2lu\t", i/sizeof(struct vm_top_t));
    switch(type) {
      case VPTR: {
        struct vm_vptr_t *node = (struct vm_vptr_t *)&obj->heap->buffer[i];
        printf("VPTR\t\t%d\n", getval(node->value));
      } break;
      case VINTEGER: {
        struct vm_vinteger_t *node = (struct vm_vinteger_t *)&obj->heap->buffer[i];
        uint32_t val = 0;
        val |= getval(node->value[0]) << 16;
        val |= getval(node->value[1]) << 8;
        val |= getval(node->value[2]);

        /*
         * Correctly restore sign
         */
        if(val & RULES_INTEGER_SIGN_BIT) {
          val |= RULES_INTEGER_SIGN_EXTEND_MASK;
        }

        printf("VINTEGER\t%d\n", val);
      } break;
      case VFLOAT: {
        struct vm_vfloat_t *node = (struct vm_vfloat_t *)&obj->heap->buffer[i];
        uint32_t val = 0;

        val |= (getval(node->type) >> 5) << 29;
        val |= getval(node->value[0]) << 21;
        val |= getval(node->value[1]) << 13;
        val |= getval(node->value[2]) << 5;

        float f = 0;
        uint322float(val, &f);
        printf("VFLOAT\t\t%g\n", (double)f);
      } break;
      case VNULL: {
        printf("VNULL\n");
      } break;
    }
  }
}

static void print_varstack(void) {
  uint16_t i = 0;

  for(i=0;i<varstack->nrbytes;i++) {
    printf("%2lu ", i/sizeof(struct vm_vchar_t));

    switch(varstack->buffer[i]) {
      case VCHAR: {
        struct vm_vchar_t *node = (struct vm_vchar_t *)&varstack->buffer[i];
        printf("%d %d", node->fixed, node->ref);
        if(node->value != NULL) {
          printf("\t%s\n", node->value);
        } else {
          /* LCOV_EXCL_START*/
          printf("\n");
          /* LCOV_EXCL_STOP*/
        }
      } break;
      /* LCOV_EXCL_START*/
      default: {
        logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
        return;
      } break;
      /* LCOV_EXCL_STOP*/
    }
    i += sizeof(struct vm_vchar_t)-1;
  }
}

/* LCOV_EXCL_START*/
static void print_stack(struct rules_t *obj) {
  uint16_t size = getval(stack->nrbytes), i = 0;

  for(i=4;i<size;i+=rule_max_var_bytes()) {
    uint8_t type = getval(stack->buffer[i]);
    printf("%2d\t", vm_val_posr(i*-1));
    switch(type) {
      case VINTEGER: {
        struct vm_vinteger_t *node = (struct vm_vinteger_t *)&stack->buffer[i];
        uint32_t val = 0;
        val |= getval(node->value[0]) << 16;
        val |= getval(node->value[1]) << 8;
        val |= getval(node->value[2]);
/* LCOV_EXCL_STOP*/

        /*
         * Correctly restore sign
         */
        /* LCOV_EXCL_START*/
        if(val & RULES_INTEGER_SIGN_BIT) {
          val |= RULES_INTEGER_SIGN_EXTEND_MASK;
        /* LCOV_EXCL_STOP*/
        }

        /* LCOV_EXCL_START*/
        printf("VINTEGER\t%d\n", val);
      } break;
      case VFLOAT: {
        struct vm_vfloat_t *node = (struct vm_vfloat_t *)&stack->buffer[i];
        uint32_t val = 0;

        val |= (getval(node->type) >> 5) << 29;
        val |= getval(node->value[0]) << 21;
        val |= getval(node->value[1]) << 13;
        val |= getval(node->value[2]) << 5;

        float f = 0;
        uint322float(val, &f);

        printf("VFLOAT\t\t%g\n", (double)f);
      } break;
      case VNULL: {
        printf("VNULL\n");
      } break;
      case VPTR: {
        struct vm_vptr_t *node = (struct vm_vptr_t *)&stack->buffer[i];
        uint16_t pos = getval(node->value)*sizeof(struct vm_top_t);
        struct vm_vchar_t *val = (struct vm_vchar_t *)&varstack->buffer[pos];
        printf("VCHAR\t%s\n", val->value);
      } break;
        /* LCOV_EXCL_STOP*/
      /* LCOV_EXCL_START*/
      default: {
        logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
        return;
      } break;
      /* LCOV_EXCL_STOP*/
    }
  }
}

static void print_bytecode(struct rules_t *obj) {
  uint16_t i = 0;
  uint16_t nrbytes = getval(obj->bc.nrbytes);
  uint8_t type = 0;
  for(i=0;i<nrbytes;i = bc_next(obj, i)) {
    printf("%2lu\t", i/sizeof(struct vm_top_t));
    type = gettype(obj->bc.buffer[i]);

    struct vm_top_t *node = (struct vm_top_t *)&obj->bc.buffer[i];
    printf("%s\t", op_names[type].name);
    if(strlen(op_names[type].name) < 8) {
      printf("\t");
    }
    if(type == OP_JMP) {
      printf("%lu\t", (uint8_t)getval(node->a)+(i/sizeof(struct vm_top_t)));
    } else {
      printf("%d\t", (int8_t)getval(node->a));
    }
    printf("%d\t", (int8_t)getval(node->b));
    printf("%d\t", (int8_t)getval(node->c));
    if(get_group(obj->bc.buffer[i])) {
      printf(" // %d", get_group(obj->bc.buffer[i]));
    }
    printf("\n");
  }
}
#endif

#if defined(DEBUG) || defined(COVERALLS)
uint16_t rules_memused(void) {
  return memused;
}
#endif

#ifndef ESP8266
uint16_t rules_test_varstack_nrbytes(void) {
  return (varstack == NULL) ? 0 : varstack->nrbytes;
}
#endif

void rules_gc(struct rules_t ***rules, uint8_t *nrrules) {
  uint16_t i = 0;

  FREE(*rules);
  *rules = NULL;
  *nrrules = 0;

  if(varstack != NULL) {
    for(i=0;i<varstack->nrbytes;i++) {
      switch(varstack->buffer[i]) {
        case VCHAR: {
          struct vm_vchar_t *node = (struct vm_vchar_t *)&varstack->buffer[i];
          FREE(node->value);
        } break;
        /* LCOV_EXCL_START*/
        default: {
          logprintf_P(F("FATAL: Internal error in %s #%d"), __FUNCTION__, __LINE__);
          return;
        } break;
        /* LCOV_EXCL_STOP*/
      }
      i += sizeof(struct vm_vchar_t)-1;
    }
    if(varstack->buffer != NULL) {
      FREE(varstack->buffer);
      varstack->buffer = NULL;
      varstack->bufsize = 0;
    }
    FREE(varstack);
  }

  if(stack != NULL) {
    stack->bufsize = 0;
    stack->nrbytes = 0;
    stack = NULL;
    stack_capacity = 0xFFFF;
    stack_overflow = 0;
  }

  varstack = NULL;

#if defined(DEBUG) || defined(COVERALLS)
  memused = 0;
#endif
}

int8_t rule_initialize(struct pbuf *input, struct rules_t ***rules, uint8_t *nrrules, struct pbuf *mempool, void *userdata) {
  struct pbuf *mempool_rule = NULL;
  uint16_t newlen = getval(input->tot_len), max_varstack_size = 4;
  uint16_t heapsize = 4, bcsize = 0, varsize = 0, memsize = 0;
  if(varstack == NULL) {
    if((varstack = (struct rule_stack_t *)MALLOC(sizeof(struct rule_stack_t))) == NULL) {
      /* LCOV_EXCL_START*/
      OUT_OF_MEMORY
      /* LCOV_EXCL_STOP*/
    }
    memset(varstack, 0, sizeof(struct rule_stack_t));
#if defined(DEBUG) || defined(COVERALLS)
    memused += sizeof(struct rule_stack_t);
#endif
  }

  if(stack != NULL) {
    if(getval(stack->bufsize) > max_varstack_size) {
      max_varstack_size = getval(stack->bufsize);
    }
  }

  if(newlen == 0) {
    return 1;
  }

  if(getval(((char *)input->payload)[0]) == 0) {
    return 1;
  }

  /*
   * Input consisting of whitespace only holds no rule either
   */
  {
    uint16_t skip = 0;
    lexer_parse_skip_characters((char *)input->payload, newlen, &skip);
    if(skip >= newlen) {
      return 1;
    }
  }

  {
    char *a = (char *)input->payload;
    while(mempool) {
      char *b = (char *)mempool->payload;
      /*
       * Check if input is location inside this mempool
       */
      if(&a[0] >= &b[0] && &a[0] <= &b[mempool->tot_len]) {
        if((mempool->len+sizeof(struct rules_t)) >= input->len) {
          mempool = mempool->next;
          continue;
        }
      }
      if((mempool->len+sizeof(struct rules_t)) >= mempool->tot_len) {
        mempool = mempool->next;
        continue;
      } else {
        break;
      }
    }
    if(mempool == NULL) {
      logprintf_P(F("FATAL #%d: ruleset too large, out of memory"), __LINE__);
      return -1;
    }
  }

  mempool_rule = mempool;
  uint16_t mempool_rule_checkpoint = mempool_rule->len;
  if((*rules = (struct rules_t **)REALLOC(*rules, sizeof(struct rules_t **)*((*nrrules)+1))) == NULL) {
    /* LCOV_EXCL_START*/
    OUT_OF_MEMORY
    /* LCOV_EXCL_STOP*/
  }
  (*rules)[*nrrules] = (struct rules_t *)&((unsigned char *)mempool->payload)[mempool->len];
  memset((*rules)[*nrrules], 0, sizeof(struct rules_t));
  mempool->len += sizeof(struct rules_t);

  (*rules)[*nrrules]->userdata = userdata;
  struct rules_t *obj = (*rules)[*nrrules];
#if defined(DEBUG) || defined(COVERALLS)
  memused += sizeof(struct rules_t **);
  memused += sizeof(struct rule_timer_t);
#endif

  setval(obj->nr, (*nrrules)+1);

  (*nrrules)++;

  obj->ctx.go = NULL;
  obj->ctx.ret = NULL;
  obj->name = NULL;

/*LCOV_EXCL_START*/
#if defined(ESP8266) || defined(ESP32)
  timestamp.first = micros();
#else
  clock_gettime(CLOCK_MONOTONIC, &timestamp.first);
#endif
/*LCOV_EXCL_STOP*/

  if(rule_prepare((char **)&input->payload, &bcsize, &heapsize, &varsize, &memsize, &newlen) == -1 ||
    (varsize/sizeof(struct vm_vchar_t)) > UINT8_MAX ||
    ((varstack->nrbytes + varsize) / sizeof(struct vm_vchar_t)) > UINT8_MAX) {
    if(varsize/sizeof(struct vm_vchar_t) > UINT8_MAX) {
      logprintf_P(F("ERROR: maximum number of 255 variables reached"));
    }
    if((varstack->nrbytes + varsize) / sizeof(struct vm_vchar_t) > UINT8_MAX) {
      logprintf_P(F("ERROR: maximum number of 255 variables reached"));
    }
    if((*rules = (struct rules_t **)REALLOC(*rules, sizeof(struct rules_t **)*((*nrrules)))) == NULL) {
      /* LCOV_EXCL_START*/
      OUT_OF_MEMORY
      /* LCOV_EXCL_STOP*/
    }
    mempool_rule->len -= sizeof(struct rules_t);
    (*nrrules)--;
#if defined(DEBUG) || defined(COVERALLS)
    memused = 0;
#endif
    return -1;
  }

/*LCOV_EXCL_START*/
#if defined(ESP8266) || defined(ESP32)
  timestamp.second = micros();

  logprintf_P(F("rule #%d was prepared in %d microseconds"), mmu_get_uint8(&obj->nr), timestamp.second - timestamp.first);
#else
  clock_gettime(CLOCK_MONOTONIC, &timestamp.second);

  printf("rule #%d was prepared in %.6f seconds\n", obj->nr,
    ((double)timestamp.second.tv_sec + 1.0e-9*timestamp.second.tv_nsec) -
    ((double)timestamp.first.tv_sec + 1.0e-9*timestamp.first.tv_nsec));
#endif
/*LCOV_EXCL_STOP*/

#if defined(ESP8266) || defined(ESP32)
  if((heapsize % 4) != 0) {
    Serial.println("Rules bytecode not 4 byte aligned!");
    exit(-1);
  }
  if((bcsize % 4) != 0) {
    Serial.println("Rules bytecode not 4 byte aligned!");
    exit(-1);
  }
  if((varsize % 4) != 0) {
    Serial.println("Rules bytecode not 4 byte aligned!");
    exit(-1);
  }
#endif

  {
    {
      char *a = (char *)input->payload;
      /*
       * The bytecode and the heap, and the headers of the heap and the stack.
       * The headers are written before the rule is parsed, so they may not
       * overwrite the text of the rule or lie outside of the pool.
       */
      uint32_t need = (uint32_t)bcsize + heapsize + 2*sizeof(struct rule_stack_t);
      while(mempool) {
        char *b = (char *)mempool->payload;
        /*
         * Check if input is location inside this mempool
         */
        if(&a[0] >= &b[0] && &a[0] <= &b[mempool->tot_len]) {
          if((mempool->len+need) >= input->len) {
            mempool = mempool->next;
            continue;
          }
        }
        if((mempool->len+need) >= mempool->tot_len) {
          mempool = mempool->next;
          continue;
        } else {
          break;
        }
      }
      if(mempool == NULL) {
        logprintf_P(F("FATAL #%d: ruleset too large, out of memory"), __LINE__);
        if((*rules = (struct rules_t **)REALLOC(*rules, sizeof(struct rules_t **)*((*nrrules)))) == NULL) {
          /* LCOV_EXCL_START*/
          OUT_OF_MEMORY
          /* LCOV_EXCL_STOP*/
        }
        mempool_rule->len -= sizeof(struct rules_t);
        (*nrrules)--;
#if defined(DEBUG) || defined(COVERALLS)
        memused = 0;
#endif
        return -1;
      }
    }

    /* Keep the pool checkpoint so a failed compile can release its reservation. */
    struct pbuf *mempool_code = mempool;
    uint16_t mempool_code_checkpoint = mempool_code->len;

    setval(obj->bc.bufsize, bcsize);

    obj->bc.buffer = (unsigned char *)&((unsigned char *)mempool->payload)[mempool->len];

    mempool->len += bcsize;
    memset(obj->bc.buffer, 0, bcsize);

    obj->heap = (struct rule_stack_t *)&((unsigned char *)mempool->payload)[mempool->len];
    setval(obj->heap->nrbytes, 4);
    setval(obj->heap->bufsize, 4);
    obj->heap->buffer = &((unsigned char *)mempool->payload)[mempool->len+sizeof(struct rule_stack_t)];

    mempool->len += heapsize+sizeof(struct rule_stack_t);

    stack = (struct rule_stack_t *)&((unsigned char *)mempool->payload)[mempool->len];
    {
      /*
       * The stack lives in the free part of the pool, behind this rule. Stop
       * before the end of the pool and before the text of the rules that are
       * still to be parsed when that text is located in this pool.
       */
      uint32_t off = (uint32_t)mempool->len + sizeof(struct rule_stack_t);
      uint32_t end = mempool->tot_len;
      char *a = (char *)input->payload, *b = (char *)mempool->payload;
      if(&a[0] >= &b[0] && &a[0] <= &b[mempool->tot_len] && getval(input->tot_len) > newlen) {
        uint32_t next = (uint32_t)getval(input->len) + newlen;
        if(next < end) {
          end = next;
        }
      }
      stack_capacity = (end > off) ? (uint16_t)MIN(end - off, 0xFFFFU) : 0;
      stack_overflow = 0;
      if(stack_capacity < max_varstack_size + 2*rule_max_var_bytes()) {
        /*
         * The pool holds the rule but leaves less room than the stack needs
         * at least: the header and the two values that the assignment of a
         * variable pushes.
         */
        logprintf_P(F("FATAL #%d: ruleset too large, out of memory"), __LINE__);
        mempool_code->len = mempool_code_checkpoint;
        mempool_rule->len = mempool_rule_checkpoint;
        if((*rules = (struct rules_t **)REALLOC(*rules, sizeof(struct rules_t **)*((*nrrules)))) == NULL) {
          /* LCOV_EXCL_START*/
          OUT_OF_MEMORY
          /* LCOV_EXCL_STOP*/
        }
        (*nrrules)--;
#if defined(DEBUG) || defined(COVERALLS)
        memused = 0;
#endif
        return -1;
      }
    }
    setval(stack->bufsize, max_varstack_size);
    setval(stack->nrbytes, 4);
    stack->buffer = &((unsigned char *)mempool->payload)[mempool->len+sizeof(struct rule_stack_t)];

    if(varsize > 0) {
      if((varstack->buffer = (unsigned char *)REALLOC(varstack->buffer, varstack->bufsize+varsize)) == NULL) {
        /* LCOV_EXCL_START*/
        OUT_OF_MEMORY
        /* LCOV_EXCL_STOP*/
      }
      memset(&varstack->buffer[varstack->bufsize], 0, varsize);
      varstack->bufsize += varsize;
#if defined(DEBUG) || defined(COVERALLS)
      memused += varsize;
#endif
    }

    /*LCOV_EXCL_START*/
#if defined(ESP8266) || defined(ESP32)
    timestamp.first = micros();
#else
    clock_gettime(CLOCK_MONOTONIC, &timestamp.first);
#endif
    /*LCOV_EXCL_STOP*/
    uint16_t varstack_checkpoint = getval(varstack->nrbytes);
    if(rule_create((char **)&input->payload, obj) == -1) {
      varstack_rollback(varstack_checkpoint);
      mempool_code->len = mempool_code_checkpoint;
      mempool_rule->len = mempool_rule_checkpoint;
      if((*rules = (struct rules_t **)REALLOC(*rules, sizeof(struct rules_t **)*((*nrrules)))) == NULL) {
        /* LCOV_EXCL_START*/
        OUT_OF_MEMORY
        /* LCOV_EXCL_STOP*/
      }
      (*nrrules)--;
#if defined(DEBUG) || defined(COVERALLS)
      memused = 0;
#endif
      return -1;
    }

/*LCOV_EXCL_START*/
#if defined(ESP8266) || defined(ESP32)
    timestamp.second = micros();

    logprintf_P(F("rule #%d bytecode was created in %d microseconds"), getval(obj->nr), timestamp.second - timestamp.first);
    logprintf_P(F("bytecode: %d/%d, heap: %d/%d, stack: %d/%d bytes, varstack: %d/%d bytes, varstack slots: %d/255"),
      getval(obj->bc.nrbytes),
      getval(obj->bc.bufsize),
      getval(obj->heap->nrbytes),
      getval(obj->heap->bufsize),
      ((stack == NULL) ? 0 : getval(stack->nrbytes)),
      ((stack == NULL) ? 0 : getval(stack->bufsize)),
      ((varstack->nrbytes == 0) ? 0 : varstack->nrbytes),
      (varstack->bufsize),
      varstack->nrbytes / sizeof(struct vm_vchar_t)
    );
#else
    clock_gettime(CLOCK_MONOTONIC, &timestamp.second);

    printf("rule #%d bytecode was created in %.6f seconds\n", obj->nr,
      ((double)timestamp.second.tv_sec + 1.0e-9*timestamp.second.tv_nsec) -
      ((double)timestamp.first.tv_sec + 1.0e-9*timestamp.first.tv_nsec));

    printf("bytecode: %d/%d, heap: %d/%d, stack: %d/%d bytes, varstack: %d/%d bytes, varstack slots: %lu/255\n",
      getval(obj->bc.nrbytes),
      getval(obj->bc.bufsize),
      getval(obj->heap->nrbytes),
      getval(obj->heap->bufsize),
      ((stack == NULL) ? 0 : getval(stack->nrbytes)),
      ((stack == NULL) ? 0 : getval(stack->bufsize)),
      ((varstack->nrbytes == 0) ? 0 : varstack->nrbytes),
      (varstack->bufsize),
      varstack->nrbytes / sizeof(struct vm_vchar_t)
    );
#endif
/*LCOV_EXCL_STOP*/

    setval(input->len, getval(input->len) + newlen);
    if(getval(((char *)input->payload)[newlen]) == 0) {
      setval(input->len, getval(input->len) + 1);
    }
    setval(input->tot_len, getval(input->tot_len) - newlen);
  }

/*LCOV_EXCL_START*/
#ifdef DEBUG
  #if !defined(ESP8266) && !defined(ESP32)
    print_bytecode(obj);
    printf("\n");
    print_heap(obj);
    printf("\n");
    print_varstack();
    printf("\n");
  #endif
#endif

#if defined(DEBUG) or defined(COVERALLS)
  printf("varstack: %d, memsize: %d\n", varsize, memsize);
  printf("heap expected %d, got %d\n", heapsize, getval(obj->heap->nrbytes));
  assert(heapsize >= getval(obj->heap->nrbytes));
  printf("bc expected %d, got %d\n", bcsize, getval(obj->bc.nrbytes));
  assert(bcsize == getval(obj->bc.nrbytes));
  printf("bcsize: %d, heapsize: %d\n", getval(obj->bc.nrbytes), getval(obj->heap->nrbytes));
#endif
/*LCOV_EXCL_STOP*/

/*LCOV_EXCL_START*/
#if defined(ESP8266) || defined(ESP32)
  timestamp.first = micros();
#else
  clock_gettime(CLOCK_MONOTONIC, &timestamp.first);
#endif
/*LCOV_EXCL_STOP*/

  if(rule_run(obj, 1) == -1) {
    return -1;
  }

/*LCOV_EXCL_START*/
#if defined(ESP8266) || defined(ESP32)
  timestamp.second = micros();

  logprintf_P(F("rule #%d was executed in %d microseconds"), getval(obj->nr), timestamp.second - timestamp.first);
  logprintf_P(F("bytecode: %d/%d, heap: %d/%d, stack: %d/%d bytes, varstack: %d/%d bytes, varstack slots: %d/255"),
    getval(obj->bc.nrbytes),
    getval(obj->bc.bufsize),
    getval(obj->heap->nrbytes),
    getval(obj->heap->bufsize),
    ((stack == NULL) ? 0 : getval(stack->nrbytes)),
    ((stack == NULL) ? 0 : getval(stack->bufsize)),
    ((varstack->nrbytes == 0) ? 0 : varstack->nrbytes),
    (varstack->bufsize),
    varstack->nrbytes / sizeof(struct vm_vchar_t)
  );
#else
  clock_gettime(CLOCK_MONOTONIC, &timestamp.second);

  printf("rule #%d was executed in %.6f seconds\n", obj->nr,
    ((double)timestamp.second.tv_sec + 1.0e-9*timestamp.second.tv_nsec) -
    ((double)timestamp.first.tv_sec + 1.0e-9*timestamp.first.tv_nsec));

  printf("bytecode: %d/%d, heap: %d/%d, stack: %d/%d bytes, varstack: %d/%d bytes, varstack slots: %lu/255\n",
    getval(obj->bc.nrbytes),
    getval(obj->bc.bufsize),
    getval(obj->heap->nrbytes),
    getval(obj->heap->bufsize),
    ((stack == NULL) ? 0 : getval(stack->nrbytes)),
    ((stack == NULL) ? 0 : getval(stack->bufsize)),
    ((varstack->nrbytes == 0) ? 0 : varstack->nrbytes),
    (varstack->bufsize),
    varstack->nrbytes / sizeof(struct vm_vchar_t)
  );
#endif
/*LCOV_EXCL_STOP*/

  if(stack != NULL) {
/*LCOV_EXCL_START*/
    if((getval(stack->bufsize) % 4) != 0) {
#if defined(ESP8266) || defined(ESP32)
      Serial.printf("Rules AST not 4 byte aligned!\n");
#else
      printf("Rules AST not 4 byte aligned!\n");
#endif
      exit(-1);
/*LCOV_EXCL_STOP*/
    }
  }

  return 0;
}
