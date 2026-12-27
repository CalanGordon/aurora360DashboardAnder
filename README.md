# Nightsilk Stats

A small Xbox 360 module that records system stats while games run, for the
Nightsilk Aurora scripts. It is a title DLL for the DLL sideloading of the
[PeerPressure](https://github.com/grimdoomer/Xbox360PeerPressure) softmod,
which loads it into one game when that game starts. Built with
open-source tools only (clang, LLD and [Xenon Forge](https://github.com/landaire/xenon-forge));
no Microsoft SDK.

**Status: sideload stage 1 ran on the console on 27 December 2026 and did its job, including being left while its thread was alive. Sideload stage 2 ran on the console the same day for 27 minutes: all four sensors answered and `games.txt` and `now.txt` were written as designed (`release/sideload-stage2/INSTALL.txt`). Stage 3, the Aurora scripts, is written and passes its tests on GitHub; it has not run in Aurora yet (`release/stage3-scripts/INSTALL.txt`).**

It began as a DashLaunch plugin (stages 1 and 2 below). On 27 December 2026
the target console turned out to run PeerPressure, which has no DashLaunch
and does not load its plugins, so it was rebuilt as a sideload DLL and
started again from a load-only stage.

| Form | Stage | What it does | State |
|---|---|---|---|
| Sideload DLL | 1 | Loads with one game, waits 30 seconds, writes one log line, finishes | ran on the console three times: loaded, wrote its log line, cleared its count at two minutes, unloaded with the app, also when left after one minute with its thread still alive |
| Sideload DLL | 2 | Reads the sensors every 5 seconds; one write a minute: the game's line in `games.txt`, or `now.txt` every tenth minute. Stage 2c (`release/sideload-stage2c`, not yet run on the console) also keeps the last ten minutes, one point every 10 seconds, and writes `now.txt` (5,600 bytes) every second minute. Does not touch Aurora's ticker file | ran on the console once, 27 minutes inside WeatherGuru 360: all four sensors answered, memory and temperatures agree with the app's own log, the app kept 59.9 frames a second while idle, no fault |
| Aurora scripts | 3 | System Monitor: past games with real names, last reading, choosing which games are recorded (one PeerPressure settings file each), recorder status, ticker with backup and undo. Optional `Main.lua`: one notification when you come back from a recorded game | 27,341 checks pass under Lua 5.1 to 5.4 against a pretend Aurora; not yet run in Aurora. The ticker cannot work on this console: NOVA, whose web server it needs, does not load under PeerPressure |
| DashLaunch plugin | 1, 2 | The same, loaded by DashLaunch | built and tested off-console; never run; kept as a record |

## Safety rules the plugin keeps

- Read-only toward the system: no hooks, no patches, no memory writes
  outside the plugin, no network server, no drawing.
- `DllMain` only starts one thread and always reports success. It is a title
  thread, which the console stops when the game ends, before it unloads the
  module. A system thread would outlive the module.
- The thread does nothing for 30 seconds.
- Boot guard: `boot.txt` counts starts that did not reach two good minutes.
  After two in a row the plugin does nothing until `boot.txt` is deleted.
- A file called `off.txt` in `Hdd1:\Nightsilk\` switches it off.
- Integer maths only, no compiler atomics, fixed-size files.
- The only SMC message ever sent is the temperature query, 0x07.
- Each sensor's first call is marked in `sens.txt` beforehand; a call that
  never returns switches that sensor off at the next start.
- During a game: at most one write of 160 bytes a minute.

## Layout

- `plugin/src/ns_core.c` - start-up, boot guard and log; plain C that also builds on a PC
- `plugin/src/ns_stage2.c` - readings, sessions and the files; also plain C
- `plugin/src/ns_x360.c` - `DllMain`, the thread and the kernel calls
- `plugin/xex.toml` - load address and flags for `xex-link` (a title DLL at 0x8A5D0000)
- `tests/host/` - the logic against a pretend console
- `tests/lua/` - the Aurora scripts against a pretend Aurora (`fake_aurora.lua`), with the console's own recorder files as test data
- `tests/emu/run_emu_stage1.py`, `tests/emu/run_emu.py` - the real PowerPC code of stage 1 and of stage 2 in the unicorn emulator
- `tools/check_code.py`, `tools/check_xex.py` - checks on the finished code and file
- `tools/ci.sh`, `.github/workflows/build.yml` - build and run everything; `STAGE` in `ci.sh` picks which stage the `.xex` is
- `release/sideload-stage1b/` - install steps, the sideload settings file and the test report of the current build
- `release/sideload-stage1/` - the first sideload build's, which did not load
- `tools/strip_exec_info.py` - takes the execution info header out of the `.xex` after `xex-link`
- `release/stage1/`, `release/stage2/` - the DashLaunch form's install steps and test reports

## Building and testing

Every push to `main` is built and tested by GitHub Actions. The results,
the logs and the built `NightsilkStats.xex` are published to the
[`ci-results`](../../tree/ci-results) branch. `REPORT.txt` there has one
PASS or FAIL line per step. If any step fails, the file is published as
`NightsilkStats.FAILED-CHECKS.xex` instead and must not be used.

## What the tests can and cannot show

They show that the logic handles a first boot, later boots, a missing hard
drive, failed kernel calls, damaged files and two failed starts; that the
compiled PowerPC code behaves the same with big-endian 32-bit pointers and
writes no memory but its own; and that the `.xex` has the load address,
flags and imports intended.

They cannot show how a real console's loader and kernel and PeerPressure
treat the file, or that the console stops the module's thread when the game
ends. The pretend kernel follows the Xenon Forge headers. Only a test
on a console can settle that, which is why each stage stops for one.
