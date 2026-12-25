#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

CC_BIN="${CC:-cc}"
WASM_CC="${WASM_CC:-clang}"
WASM_LD="${WASM_LD:-wasm-ld}"
wasi_sysroot_flags=()
if [ -n "${WASI_SYSROOT:-}" ]; then
    wasi_sysroot_flags+=(--sysroot="$WASI_SYSROOT")
fi

# Prefer the current wasm32-wasip1 triple; fall back to the legacy
# wasm32-wasi name when the installed runtime libraries only use it.
if [ -z "${WASI_TARGET:-}" ]; then
    probe_dir="$(mktemp -d)"
    printf 'int main(void) { return 0; }\n' > "$probe_dir/probe.c"
    WASI_TARGET=wasm32-wasi
    if "$WASM_CC" --target=wasm32-wasip1 ${wasi_sysroot_flags[@]+"${wasi_sysroot_flags[@]}"} \
            -o "$probe_dir/probe.wasm" "$probe_dir/probe.c" >/dev/null 2>&1; then
        WASI_TARGET=wasm32-wasip1
    fi
    rm -rf "$probe_dir"
fi
wasi_flags=(--target="$WASI_TARGET" ${wasi_sysroot_flags[@]+"${wasi_sysroot_flags[@]}"} -Iwasm-rtos/program -Ilibraries/devices)
echo "WASI target: $WASI_TARGET"
failed=0
found=0

# SANITIZE=1 builds the native runners with AddressSanitizer and
# UndefinedBehaviorSanitizer; memory errors then fail the test.
sanitize_flags=()
if [ "${SANITIZE:-0}" = "1" ]; then
    sanitize_flags=(-g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined)
fi

if [ -d tests/support ]; then
    echo "FAIL tests/support is forbidden; every test must be self-contained"
    exit 1
fi

# LOOP=place runs the programs in the interpreter's loop in place, where a
# test's list of parts says &LOOP; the tape without it.
loop_flags=("-DLOOP=wm_loop_${LOOP:-tape}")

for dir in tests/*; do
    [ -d "$dir" ] || continue

    name="$(basename "$dir")"
    # TESTS="a b" runs only the named tests.
    if [ -n "${TESTS:-}" ] && [[ " $TESTS " != *" $name "* ]]; then
        continue
    fi
    found=1
    source="$dir/$name.c"
    # An Arduino sketch instead of C: built with the kernel's Arduino core.
    if [ -f "$dir/$name.ino" ]; then
        source="$dir/$name.ino"
    fi
    main="$dir/main.c"
    wasm="$dir/$name.wasm"
    runner="$dir/$name.runner"
    log="$dir/$name.log"
    build_log="$dir/.build.log"

    echo "=== $name ==="
    rm -f "$wasm" "$runner" "$build_log"
    : > "$log"

    if [ ! -f "$main" ]; then
        echo "FAIL missing $main" | tee "$log"
        failed=1
        continue
    fi

    if [ ! -f "$source" ]; then
        echo "FAIL missing $source" | tee "$log"
        failed=1
        continue
    fi

    # Link options a test needs for its own guest module.
    guest_flags=()
    if [ "$name" = "custom_page_size" ]; then
        guest_flags=(-Wl,--page-size=1 -Wl,-z,stack-size=4096)
    fi
    if [ "$name" = "task_store" ]; then
        # One page of at most 64: main.c counts the pages memory.grow gives.
        guest_flags=(-Wl,-z,stack-size=4096 -Wl,--initial-memory=65536 -Wl,--max-memory=4194304)
    fi
    if [ "$name" = "page_clean" ]; then
        # 4 KB of stack keeps the sleeper's memory at two pages (32 frames).
        guest_flags=(-Wl,-z,stack-size=4096)
    fi

    if [[ "$source" == *.ino ]]; then
        if ! CXX="${WASM_CXX:-${WASM_CC}++}" WASI_TARGET="$WASI_TARGET" \
                WASM_RTOS=wasm-rtos bash libraries/arduino/build.sh "$source" -o "$wasm" >"$build_log" 2>&1; then
            { echo "FAIL building Arduino sketch $source"; cat "$build_log"; } | tee "$log"
            failed=1
            continue
        fi
    elif grep -Eq '#include <(stdio|stdlib|wasi)|__wasi_|proc_exit|fd_write' "$source" || [[ "$name" == wasi_* ]]; then
        if ! "$WASM_CC" "${wasi_flags[@]}" -O0 ${guest_flags[@]+"${guest_flags[@]}"} -o "$wasm" "$source" >"$build_log" 2>&1; then
            { echo "FAIL building $wasm"; cat "$build_log"; } | tee "$log"
            failed=1
            continue
        fi
    else
        exports=()
        while IFS= read -r export_name; do
            exports+=("$export_name")
        done < <(grep -Eo 'app_main[A-Za-z0-9_]*[[:space:]]*\(' "$source" | sed -E 's/[[:space:]]*\($//' | sort -u)
        [ "${#exports[@]}" -gt 0 ] || exports=(app_main)
        export_flags=()
        for export_name in "${exports[@]}"; do
            export_flags+=("-Wl,--export=$export_name")
        done

        if ! "$WASM_CC" --target=wasm32 -nostdlib -Iwasm-rtos/program -Ilibraries/devices -Wl,--no-entry -O0 "${export_flags[@]}" ${guest_flags[@]+"${guest_flags[@]}"} -o "$wasm" "$source" >"$build_log" 2>&1; then
            { echo "FAIL building $wasm"; cat "$build_log"; } | tee "$log"
            failed=1
            continue
        fi
    fi

    if [ ! -s "$wasm" ]; then
        echo "FAIL generated WASM is missing or empty: $wasm" | tee "$log"
        failed=1
        continue
    fi

    native_flags=()
    if [ "$name" = "preempt_memory_grow" ]; then
        native_flags+=(-DOS_TASK_SLICE_FUEL=1ULL)
    elif [ "$name" = "task_memory_usage" ] || [ "$name" = "task_store" ]; then
        native_flags+=(-DWM_STORE_BYTES=1)
    elif [ "$name" = "snapshot_portable" ]; then
        # Short slices stop the program in many places.
        native_flags+=(-DOS_TASK_SLICE_FUEL=997ULL)
    fi

    if ! "$CC_BIN" ${sanitize_flags[@]+"${sanitize_flags[@]}"} -std=c11 -Wall -Wextra -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L "${loop_flags[@]}" ${native_flags[@]+"${native_flags[@]}"} \
        -Iwasm-rtos/include -Iwasm-rtos/hw/include -Iwasm-rtos/vm/include -Iwasm-rtos/source -Iwasm-rtos/hw/source \
        "$main" wasm-rtos/source/*.c wasm-rtos/hw/source/*.c wasm-rtos/vm/source/*.c \
        -lm -o "$runner" >>"$build_log" 2>&1; then
        { echo "FAIL building $runner"; cat "$build_log"; } | tee "$log"
        failed=1
        continue
    fi

    if ! (cd "$dir" && "./$name.runner"); then
        failed=1
    fi

    if [ ! -s "$log" ]; then
        echo "FAIL generated log is missing or empty: $log"
        failed=1
    fi

    rm -f "$runner" "$build_log"
    # clang on macOS leaves debug info next to sanitizer builds.
    rm -rf "$runner.dSYM"
done

if [ "$found" -eq 0 ]; then
    echo "FAIL no test directories found"
    exit 1
fi

exit "$failed"
