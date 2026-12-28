#!/usr/bin/env bash
# Builds NightsilkStats.xex and runs every check. Used by the GitHub workflow.
#
#   tools/ci.sh <xenon-forge checkout> <output folder>
#
# Needs: clang, ld.lld and llvm-objdump with the PowerPC target (LLVM 18),
# a C compiler for this computer, Xenon Forge's xex-link and
# xbox360-asm-rewrite already built, and Python 3 with unicorn and capstone.
#
# Every step writes its output to <output>/logs/<step>.log and one line to
# <output>/REPORT.txt. A failed step does not stop the later ones, so one
# run shows everything that is wrong.
set -u
cd "$(dirname "$0")/.."

FORGE=${1:?usage: tools/ci.sh <xenon-forge checkout> <output folder>}
OUT=${2:?usage: tools/ci.sh <xenon-forge checkout> <output folder>}
FORGE=$(cd "$FORGE" && pwd)
mkdir -p "$OUT/logs" "$OUT/build"
OUT=$(cd "$OUT" && pwd)
B=$OUT/build

CLANG=${CLANG:-clang-18}
LLD=${LLD:-ld.lld-18}
OBJDUMP=${OBJDUMP:-llvm-objdump-18}
HOSTCC=${HOSTCC:-gcc}
PYTHON=${PYTHON:-python3}
XEX_LINK=${XEX_LINK:-$FORGE/target/release/xex-link}
ASM_REWRITE=${ASM_REWRITE:-$FORGE/target/release/xbox360-asm-rewrite}

SDK=$FORGE/src/sdk
THUNKS=$FORGE/src/crates/xbox360-sys/thunks
MANIFEST=plugin/xex.toml
LOAD_ADDRESS=$(sed -n 's/^load_address *= *\(0x[0-9a-fA-F]*\).*/\1/p' "$MANIFEST")
NAME=NightsilkStats

# Which stage the .xex is built as. 1: start, wait, write one log line and
# finish. 2: sensors and files. The logic tests always cover both.
STAGE=${STAGE:-2}
case "$STAGE" in
1) SOURCES="ns_core ns_x360 ns_rt" EMULATOR=tests/emu/run_emu_stage1.py ;;
2) SOURCES="ns_core ns_stage2 ns_x360 ns_rt" EMULATOR=tests/emu/run_emu.py ;;
*) echo "STAGE must be 1 or 2" >&2; exit 2 ;;
esac

REPORT=$OUT/REPORT.txt
: > "$REPORT"
FAILED=0

step() {
	local name=$1
	shift
	echo "::group::$name"
	# A subshell with -e: the step stops at its first failing command.
	(
		set -e
		"$@"
	) > "$OUT/logs/$name.log" 2>&1
	if [ $? -eq 0 ]; then
		echo "PASS  $name" >> "$REPORT"
	else
		echo "FAIL  $name" >> "$REPORT"
		FAILED=1
	fi
	tail -n 60 "$OUT/logs/$name.log"
	echo "::endgroup::"
}

versions() {
	echo "commit: $(git rev-parse HEAD 2>/dev/null || echo unknown)"
	echo "xenon-forge: $(git -C "$FORGE" rev-parse HEAD)"
	"$CLANG" --version | head -1
	"$LLD" --version
	"$HOSTCC" --version | head -1
	"$PYTHON" -c 'import unicorn, capstone; print("unicorn", unicorn.__version__, "capstone", capstone.__version__)'
	echo "load address: $LOAD_ADDRESS"
	echo "stage: $STAGE"
}

# The portable logic against a pretend console, on this computer.
host_tests_sanitized() {
	"$CLANG" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iplugin/src tests/host/test_stage1.c plugin/src/ns_core.c -o "$B/host_tests_sanitized"
	"$B/host_tests_sanitized"
	"$CLANG" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Iplugin/src tests/host/test_stage2.c plugin/src/ns_core.c plugin/src/ns_stage2.c -o "$B/host_tests2_sanitized"
	"$B/host_tests2_sanitized"
}

host_tests_optimized() {
	"$HOSTCC" -std=c11 -O2 -Wall -Wextra -Werror \
		-Iplugin/src tests/host/test_stage1.c plugin/src/ns_core.c -o "$B/host_tests_optimized"
	"$B/host_tests_optimized"
	"$HOSTCC" -std=c11 -O2 -Wall -Wextra -Werror \
		-Iplugin/src tests/host/test_stage2.c plugin/src/ns_core.c plugin/src/ns_stage2.c -o "$B/host_tests2_optimized"
	"$B/host_tests2_optimized"
}

compile_plugin() {
	local target=--target=powerpc-unknown-none-eabi
	local flags="$target -O2 -ffreestanding -fno-builtin -msoft-float -fno-stack-protector \
 -ffunction-sections -fdata-sections -Wall -Wextra -DNS_STAGE=$STAGE -I$SDK/include -Iplugin/src"
	rm -f "$B"/*.o
	for source in $SOURCES; do
		"$CLANG" $flags -c "plugin/src/$source.c" -o "$B/$source.o"
	done
	# Our thread entry, Xenon Forge's DLL entry (_start calls DllMain) and its import stubs.
	"$CLANG" $target -I"$SDK/crt" -c plugin/src/ns_entry.S -o "$B/ns_entry.o"
	"$CLANG" $target -I"$SDK/crt" -c "$SDK/crt/dll.S" -o "$B/forge_dll.o"
	"$CLANG" $target -I"$THUNKS" -c "$THUNKS/ppc32.S" -o "$B/forge_thunks.o"
}

link_plugin() {
	"$XEX_LINK" link-script "$B/link.x" --manifest "$MANIFEST"
	cat "$B/link.x"
	"$LLD" "$B"/*.o --gc-sections -z norelro -T "$B/link.x" --no-rosegment -Map="$OUT/$NAME.map" -o "$B/$NAME.elf"
	"$OBJDUMP" -h "$B/$NAME.elf"
	"$OBJDUMP" -d --no-show-raw-insn "$B/$NAME.elf" > "$OUT/$NAME.disassembly.txt"
}

# Xenon Forge's scan for atomics the console's loader objects to.
reservations() {
	"$ASM_REWRITE" reservations "$B/$NAME.elf"
	echo "no unprotected reservations"
}

check_code() {
	"$PYTHON" tools/check_code.py "$B/$NAME.elf"
}

pack_xex() {
	"$XEX_LINK" "$B/$NAME.elf" "$B/$NAME.linked.xex" --manifest "$MANIFEST"
	# A title DLL carries no execution info header; xex-link always writes one.
	"$PYTHON" tools/strip_exec_info.py "$B/$NAME.linked.xex" "$OUT/$NAME.xex"
	ls -l "$OUT/$NAME.xex"
	(cd "$OUT" && sha256sum "$NAME.xex" | tee "$NAME.xex.sha256")
}

check_xex() {
	"$XEX_LINK" imports "$OUT/$NAME.xex" > "$B/imports.txt"
	"$PYTHON" tools/check_xex.py "$OUT/$NAME.xex" "$B/$NAME.elf" "$B/imports.txt" "$LOAD_ADDRESS" "$STAGE"
}

# The tools that change a copy of a .xex: one adds a title id (tried on
# made-up headers and on the .xex just built), one removes a development
# kit's signature and encryption (tried on made-up files).
header_tool() {
	openssl version
	"$PYTHON" tools/xex_add_title.py --self-test "$OUT/$NAME.xex"
	"$PYTHON" tools/xex_unprotect.py --self-test
}

# The real PowerPC code, run in an emulator against a pretend kernel.
emulation() {
	"$PYTHON" "$EMULATOR" "$B/$NAME.elf"
}

# The Aurora scripts of stage 3 against a pretend Aurora, under every Lua
# from 5.1 to 5.4 (Aurora's own is 5.2 or later: its stock scripts use goto).
scripts_tests() {
	local lua bad=0
	for lua in lua5.1 lua5.2 lua5.3 lua5.4; do
		"$lua" -v
		# Every version runs even after one fails, so one build shows them all.
		"$lua" tests/lua/run.lua || bad=1
	done
	return $bad
}

step versions versions
step host_tests_sanitized host_tests_sanitized
step host_tests_optimized host_tests_optimized
step compile_plugin compile_plugin
step link_plugin link_plugin
step reservations reservations
step check_code check_code
step pack_xex pack_xex
step check_xex check_xex
step header_tool header_tool
step emulation emulation
step scripts_tests scripts_tests

# A .xex that did not pass everything must not look usable.
if [ "$FAILED" != 0 ] && [ -f "$OUT/$NAME.xex" ]; then
	mv "$OUT/$NAME.xex" "$OUT/$NAME.FAILED-CHECKS.xex"
	rm -f "$OUT/$NAME.xex.sha256"
fi
[ -f "$B/$NAME.elf" ] && mv "$B/$NAME.elf" "$OUT/$NAME.elf"
rm -rf "$B"

echo
echo "==== REPORT"
cat "$REPORT"
exit "$FAILED"
