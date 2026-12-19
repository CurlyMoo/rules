/*
  Copyright (C) CurlyMo

  This Source Code Form is subject to the terms of the Mozilla Public
  License, v. 2.0. If a copy of the MPL was not distributed with this
  file, You can obtain one at http://mozilla.org/MPL/2.0/.
*/

/*
  The benchmark cases. Every harness (the host, the ESP8266 sketches and the NodeMCU module) includes this
  file, so all of them measure exactly the same thing: a rule of this library, and the same statements in Lua 5.1.

  - rule: the text of the rule. The rule is loaded once, and its last rule is run repeatedly.
  - vars: the variables the rule reads, set by the host before loading ($a ...). The end is a NULL name.
  - lua:  the same logic as a Lua chunk that defines setup() and run(); the variables are globals.
*/

#ifndef _BENCH_CASES_H_
#define _BENCH_CASES_H_

#define BENCH_INT   0
#define BENCH_FLOAT 1

struct bench_var_t {
  const char *name;
  int type;
  float value;
};

struct bench_case_t {
  const char *name;
  const char *rule;
  const struct bench_var_t *vars;
  const char *lua;
};

static const struct bench_var_t bench_vars_arithmetic[] = { { "$a", BENCH_INT, 2 }, { "$b", BENCH_INT, 2 }, { "$c", BENCH_INT, 3 }, { 0, 0, 0 } };
static const struct bench_var_t bench_vars_conditions[] = { { "$t", BENCH_FLOAT, 21.5f }, { "$h", BENCH_INT, 55 }, { 0, 0, 0 } };
static const struct bench_var_t bench_vars_functions[] = { { "$a", BENCH_FLOAT, 7.4f }, { "$b", BENCH_FLOAT, 31.0f }, { 0, 0, 0 } };
static const struct bench_var_t bench_vars_strings[] = { { "$a", BENCH_FLOAT, 21.5f }, { 0, 0, 0 } };
static const struct bench_var_t bench_vars_event[] = { { "$y", BENCH_INT, 21 }, { 0, 0, 0 } };

static const struct bench_case_t bench_cases[] = {
  { "arithmetic",
    "if 1 == 1 then $x = 1 + 2 * $b / $c ^ $b * $c ^ 2; end",
    bench_vars_arithmetic,
    "function setup() a = 2; b = 2; c = 3 end\n"
    "function run() x = 1 + 2 * b / c ^ b * c ^ 2 end" },
  { "conditions",
    "if $t < 20 && $h > 50 || $t > 30 then $r = 1; elseif $t < 10 then $r = 2; else $r = 3; end",
    bench_vars_conditions,
    "function setup() t = 21.5; h = 55 end\n"
    "function run() if t < 20 and h > 50 or t > 30 then r = 1 elseif t < 10 then r = 2 else r = 3 end end" },
  { "functions",
    "if 1 == 1 then $x = max(min($a, 10), round($b / 3)); end",
    bench_vars_functions,
    "function setup() a = 7.4; b = 31.0 end\n"
    "function run() x = math.max(math.min(a, 10), math.floor(b / 3 + 0.5)) end" },
  { "strings",
    "if 1 == 1 then $s = concat('temp=', $a); $p, $q = split('1,2', ','); end",
    bench_vars_strings,
    "function setup() a = 21.5 end\n"
    "function run() s = 'temp=' .. a; p, q = string.match('1,2', '([^,]*),(.*)') end" },
  { "event+return",
    "on foo($a) then $b = $a * 2; $b; end if 1 == 1 then $x = foo($y); end",
    bench_vars_event,
    "function setup() y = 21 end\n"
    "function foo(v) local w = v * 2; return w end\n"
    "function run() x = foo(y) end" },
};

#define BENCH_NR_CASES (sizeof(bench_cases)/sizeof(bench_cases[0]))

#endif
