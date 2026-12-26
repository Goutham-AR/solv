#!/bin/sh
# Golden-file tests for solv.
#
#   tests/<name>.slv   run as a script:       solv <name>.slv
#   tests/<name>.repl  typed into the REPL:   solv < <name>.repl
#
# stdout, stderr and the exit code are compared with <name>.expected.
#
# Usage: run_tests.sh <path-to-solv>

solv=$1
dir=$(cd "$(dirname "$0")" && pwd)

if [ ! -x "$solv" ]; then
    echo "Usage: $0 <path-to-solv>" >&2
    exit 2
fi

tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT

passed=0
failed=0
for input in "$dir"/*.slv "$dir"/*.repl; do
    [ -e "$input" ] || continue
    name=$(basename "$input")
    expected="${input%.*}.expected"

    case $input in
    *.repl) "$solv" < "$input" > "$tmp/out" 2> "$tmp/err" ;;
    *)      "$solv" "$input" > "$tmp/out" 2> "$tmp/err" ;;
    esac
    code=$?

    {
        echo "--- stdout"
        cat "$tmp/out"
        echo "--- stderr"
        cat "$tmp/err"
        echo "--- exit $code"
    } > "$tmp/actual"

    if diff -u "$expected" "$tmp/actual" > "$tmp/diff" 2>&1; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAIL $name"
        cat "$tmp/diff"
    fi
done

echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
