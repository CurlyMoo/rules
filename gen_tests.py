#!/usr/bin/env python3
"""
Generate tests.h from tests.txt.

  gen_tests.py tests.txt tests.h

Format of tests.txt (everything after "key: " is taken literally, no escaping):

  # comment                  becomes a comment above the next test
  if: DEBUG                  tests until the matching endif: are only built when
  if: !ESP8266               DEBUG is defined / ESP8266 is not defined
  endif:

  rule: <rule text>          one test; the first line of a block is the rule
  | <more text>              continues the previous value after a newline
  validate: <bytes> <output> expected output and byte count after rule_create
  run: <bytes> <output>      same for rule_run
  fail: <n>                  between tests: the result rule_initialize must give for
                             all tests after it, until the next fail: line: 0 the
                             rules are created, -1 syntax error, 1 nothing to
                             parse. Before the first fail: line it is 0. Inside a
                             test it only applies to that test.

  - A test is ended by a blank line.
  - An empty output is written as "validate: 134", no output (NULL) as "validate: 134 ~".
  - A byte count of 0 disables the check.
  - ${STRING_127}, ${STRING_128} and ${STRING_255} insert the macros of main.cpp.

Every string becomes a PROGMEM array of its own, because a string literal
always ends up in RAM on the ESP8266, even in a PROGMEM table.
"""
import re
import sys

MACROS = {"STRING_127": "RULES_TEST_STRING_127",
          "STRING_128": "RULES_TEST_STRING_128",
          "STRING_255": "RULES_TEST_STRING_255"}

def die(n, msg):
    sys.exit("%s:%d: %s" % (sys.argv[1], n, msg))

def cstr(text):
    out = []
    prev = ""
    for b in text.encode("utf-8"):
        c = chr(b)
        if c == '"' or c == "\\":
            out.append("\\" + c)
        elif c == "\n":
            out.append("\\n")
        elif c == "\t":
            out.append("\\t")
        elif c == "?" and prev == "?":
            out.append("\\?")
        elif 32 <= b < 127:
            out.append(c)
        else:
            out.append("\\%03o" % b)
        prev = c
    return '"' + "".join(out) + '"'

def literal(text):
    """C expression for text, with the ${...} macros as adjacent literals."""
    parts = re.split(r"\$\{(\w+)\}", text)
    res = []
    for k, p in enumerate(parts):
        if k % 2:
            if p not in MACROS:
                raise ValueError("unknown macro ${%s}" % p)
            res.append(MACROS[p])
        elif p != "" or len(parts) == 1:
            res.append(cstr(p))
    return " ".join(res)

def guard_lines(guards):
    open_ = []
    for g in guards:
        open_.append("#ifndef " + g[1:] if g[0] == "!" else "#ifdef " + g)
    return open_

def parse(path):
    items = []      # ("comment", text) ("if", cond) ("endif",) ("test", dict)
    cur = None
    last = None     # list holding the text to continue: [dict, key]
    depth = 0
    default_fail = 0
    for n, line in enumerate(open(path, encoding="utf-8").read().split("\n"), 1):
        if line == "":
            cur = last = None
            continue
        m = re.match(r"(validate|run): (\d+)(?: (.*))?$", line)
        if m:
            if cur is None:
                die(n, "%s without rule" % m.group(1))
            text = m.group(3) or ""
            ent = {"bytes": int(m.group(2)), "out": None if text == "~" else text}
            cur[m.group(1)].append(ent)
            last = ent
            continue
        if line.startswith("rule: "):
            cur = {"rule": line[6:], "validate": [], "run": [], "fail": default_fail, "line": n}
            items.append(("test", cur))
            last = cur
            continue
        if line == "|" or line.startswith("| "):
            if last is None:
                die(n, "continuation without value")
            key = "rule" if "rule" in last else "out"
            if key == "out" and last["out"] is None:
                die(n, "continuation of a NULL output")
            last[key] += "\n" + line[2:]
            continue
        m = re.match(r"fail: (-?\d+)$", line)
        if m:
            val = int(m.group(1))
            if cur is None:
                default_fail = val
            else:
                cur["fail"] = val
            continue
        if cur is not None:
            die(n, "unexpected line in test: %r" % line)
        if line.startswith("#"):
            items.append(("comment", line[2:] if line.startswith("# ") else line[1:]))
        elif line.startswith("if: "):
            items.append(("if", line[4:].strip()))
            depth += 1
        elif line == "endif:":
            items.append(("endif",))
            depth -= 1
            if depth < 0:
                die(n, "endif without if")
        else:
            die(n, "unexpected line: %r" % line)
    if depth:
        die(0, "if without endif")
    return items

def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    items = parse(sys.argv[1])

    decls = []      # (guards, text)
    pool = {}
    table = []
    guards = []
    nr = 0
    for it in items:
        if it[0] == "if":
            guards.append(it[1])
            table.append("#ifdef " + it[1] if it[1][0] != "!" else "#ifndef " + it[1][1:])
        elif it[0] == "endif":
            guards.pop()
            table.append("#endif")
        elif it[0] == "comment":
            table.append("  // " + it[1] if it[1] else "  //")
        else:
            t = it[1]
            nr += 1
            try:
                name = "rule_%d" % nr
                decls.append((tuple(guards), "static const char %s[] PROGMEM = %s;" % (name, literal(t["rule"]))))
                fields = []
                for kind in ("validate", "run"):
                    ents = []
                    for e in t[kind]:
                        if e["out"] is None:
                            o = "NULL"
                        else:
                            lit = literal(e["out"])
                            key = (lit, tuple(guards))
                            if key not in pool:
                                pool[key] = "out_%d" % (len(pool) + 1)
                                decls.append((tuple(guards), "static const char %s[] PROGMEM = %s;" % (pool[key], lit)))
                            o = pool[key]
                        ents.append("{ %s, %d }" % (o, e["bytes"]))
                    fields.append("{ %s }" % ", ".join(ents) if ents else "{ }")
            except ValueError as err:
                die(t["line"], str(err))
            table.append("  { %s, %s, %s, %d }," % (name, fields[0], fields[1], t["fail"]))

    out = ["/* Generated from tests.txt by gen_tests.py, do not edit. */", ""]
    cur = None
    buf = []
    def flush():
        nonlocal buf
        if buf:
            out.extend(guard_lines(cur))
            out.extend(buf)
            out.extend(["#endif"] * len(cur))
            buf = []
    for g, text in decls:
        if g != cur:
            flush()
            cur = g
        buf.append(text)
    flush()
    out += ["", "struct unittest_t unittests[] PROGMEM = {"] + table + ["};", ""]
    open(sys.argv[2], "w", encoding="utf-8", newline="\n").write("\n".join(out))

main()
