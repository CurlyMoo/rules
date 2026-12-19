# Benchmarks

Five small rules, taken from the style of the unit tests, are measured on the host and on an ESP8266, and compared with
the same logic in Lua 5.1. The results are in the main [README](../README.md#benchmarks).

| case | rule |
|---|---|
| arithmetic | `if 1 == 1 then $x = 1 + 2 * $b / $c ^ $b * $c ^ 2; end` |
| conditions | `if $t < 20 && $h > 50 \|\| $t > 30 then $r = 1; elseif $t < 10 then $r = 2; else $r = 3; end` |
| functions | `if 1 == 1 then $x = max(min($a, 10), round($b / 3)); end` |
| strings | `if 1 == 1 then $s = concat('temp=', $a); $p, $q = split('1,2', ','); end` |
| event+return | `on foo($a) then $b = $a * 2; $b; end if 1 == 1 then $x = foo($y); end` |

All of them are defined once, in `bench_cases.h`: the text of the rule, the variables the host sets, and the Lua code.
Every harness includes that file. To add a case, add it there.

What is measured:

- **load**: the time `rule_initialize` takes: parsing, creating the bytecode and the validation run (a rule is run once
  when it is loaded). The statistics that the library prints while loading are not part of it.
- **run**: the mean time of one `rule_run` of the last rule, after a warm-up. For Lua: one `lua_pcall` of a global function.
- **bytecode, heap**: the bytes of the rule (rules only). **malloc**: what the load asked from `malloc` (host), or the
  free heap it took (ESP). **heap B** (Lua): what defining the case in Lua took, from a counting allocator or `collectgarbage`.

Variables are callbacks of the host in the rules (`vm_value_get` and `vm_value_set`, a small table) and globals in Lua.

## Host

    mkdir build && cd build
    cmake -DBENCHMARK=ON ..
    make bench_rules
    ./bench_rules [<iterations> [<case number>]]

To compare with Lua 5.1 as well, unpack the Lua 5.1.5 source (https://www.lua.org/ftp/lua-5.1.5.tar.gz), which is not part
of this library, and give its location:

    cmake -DBENCHMARK=ON -DLUA51_SRC=/path/to/lua-5.1.5 ..   # or the src directory in it, or a path relative to the build directory
    make bench_lua
    ./bench_lua [<iterations>]

Use a Release build and run it a few times: the numbers differ from run to run, and the first case is the slowest because
of cold caches. Compare the ratios per case instead of the absolute numbers of different machines.

## ESP8266, the rules and stock Lua 5.1.5 (Arduino)

With arduino-cli and the ESP8266 core installed (`arduino-cli core install esp8266:esp8266`, with the board index of the
ESP8266 core as additional URL), one command builds them:

    esp8266/build.sh [-l <unpacked lua-5.1.5 directory>] [-f 80|160] [-n <runs>] [-b <fqbn>] [-p <port> [-m]] [rules|lua]

It runs `sync.sh` (which copies the library, `bench_cases.h` and, with `-l`, the Lua 5.1.5 sources into the sketch folders
`esp8266/bench_rules` and `esp8266/bench_lua`), compiles `bench_rules` and, with `-l`, `bench_lua` for the board (default
`esp8266:esp8266:nodemcuv2`) at 80 MHz or 160 MHz, and writes the binaries to `esp8266/build/`. With `-p <port>` it flashes
one of them (`rules`, the default, or `lua`) and with `-m` it then opens the serial monitor:

    esp8266/build.sh -l ~/lua-5.1.5 -f 80 -p /dev/ttyUSB0 -m rules

Without arduino-cli the sketches can be opened in the Arduino IDE after `esp8266/sync.sh [<lua directory>]`: board NodeMCU
1.0, CPU 80 MHz (160 MHz for a second series).

The table appears on the serial port (115200 baud) every 10 seconds, the first one is cold, take the second. `-n` (a multiple
of 100, default 2000) sets the runs per case. `sync.sh` also mutes the log output of the library, which is written to the
serial port while loading and would be part of the load time. Stock Lua uses `double`, the rules use 27 bit floats.

## ESP8266, NodeMCU Lua

NodeMCU is a modified Lua 5.1, so stock Lua is not the same thing. `nodemcu/bench.c` is a module for the NodeMCU firmware
that runs the cases from C while the firmware starts (3 rounds, take the last one), so nothing has to be uploaded:

    git clone --recurse-submodules https://github.com/nodemcu/nodemcu-firmware.git
    nodemcu/apply.sh nodemcu-firmware
    cd nodemcu-firmware && make          # downloads the toolchain, Linux x86_64; or use the Docker image marcelstoer/nodemcu-build

Flash `bin/0x00000.bin` at 0x00000 and `bin/0x10000.bin` at 0x10000 (erase the flash first), and open a terminal at
115200 baud. Keep the default float build. Output is tab separated, because the ROM printf has no field widths.
`bench.run()` runs it again from the console.
