# Nightsilk Stats

A small DashLaunch plugin for RGH/JTAG Xbox 360 consoles that records
system stats while games run, for the Nightsilk Aurora scripts. Built with
open-source tools only (clang, LLD and [Xenon Forge](https://github.com/landaire/xenon-forge));
no Microsoft SDK.

**Status: stage 2 of 3 built. Nothing here has run on a real console yet.**

**On hold (27 December 2026):** the target console turned out to run the
PeerPressure softmod, which has no DashLaunch and does not load DashLaunch
plugins. The plugin as built here has nothing to load it on that console.

| Stage | What it does | State |
|---|---|---|
| 1 | Loads, waits 30 seconds, writes one log line, exits | built and tested off-console; not yet run on a console |
| 2 | Temperatures, memory, network and game every 5 seconds; `games.txt`, `now.txt` | built and tested off-console |
| 3 | Aurora Lua scripts list past games from `games.txt` | not started |

## Safety rules the plugin keeps

- Read-only toward the system: no hooks, no patches, no memory writes
  outside the plugin, no network server, no drawing.
- `DllMain` only starts one system thread and always reports success.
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
- `plugin/xex.toml` - load address and flags for `xex-link`
- `tests/host/` - the logic against a pretend console
- `tests/emu/run_emu.py` - the real PowerPC code in the unicorn emulator
- `tools/check_code.py`, `tools/check_xex.py` - checks on the finished code and file
- `tools/ci.sh`, `.github/workflows/build.yml` - build and run everything
- `release/stage1/`, `release/stage2/` - install steps and test reports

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

They cannot show how a real console's loader, kernel and DashLaunch treat
the file. The pretend kernel follows the Xenon Forge headers. Only a test
on a console can settle that, which is why each stage stops for one.
