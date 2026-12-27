#!/bin/sh
# Golden-file tests for solv.
#
#   tests/<name>.slv        run as a script:       solv <name>.slv
#   tests/<name>.repl       typed into the REPL:   solv < <name>.repl
#   tests/check/<name>.slv  checked:               solv check <name>.slv
#                           and if that finds no errors, also run
#   examples/checked.slv, examples/generics.slv
#                           the same, with their .expected files in tests/check
#
# stdout, stderr and the exit code are compared with <name>.expected. In a program
# that the checker has accepted, no type error may show up while it runs.
#
# Usage: run_tests.sh <path-to-solv>

dir=$(cd "$(dirname "$0")" && pwd)

if [ ! -x "$1" ]; then
    echo "Usage: $0 <path-to-solv>" >&2
    exit 2
fi
solv=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")

tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT

passed=0
failed=0

# Prints what the last program did, whose output is in $tmp/out and $tmp/err.
show_result() {
    echo "--- stdout"
    cat "$tmp/out"
    echo "--- stderr"
    cat "$tmp/err"
    echo "--- exit $1"
}

# compare <name> <expected file>: compares it with $tmp/actual.
compare() {
    if diff -u "$2" "$tmp/actual" > "$tmp/diff" 2>&1; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        echo "FAIL $1"
        cat "$tmp/diff"
    fi
}

# Whether the error in $tmp/err is one that types can't rule out.
may_stop() {
    head -n 1 "$tmp/err" | grep -Eq \
        -e "^There is no position .* in a list of length " \
        -e "^The position in a list must be a whole number$" \
        -e "^This map has no key " \
        -e "^The result of 0 / 0 can't be a map key" \
        -e "^Undefined variable '" \
        -e "^Stack overflow$" && return 0
    head -n 1 "$tmp/err" | grep -Eq "^(anonymous function|[A-Za-z_0-9.]+) needs " &&
        ! head -n 1 "$tmp/err" | grep -Eq "^(push needs a list to|len needs a list,|has needs a map to|[^ ]+ needs [0-9]+ values? but got) "
}

for input in "$dir"/*.slv "$dir"/*.repl; do
    [ -e "$input" ] || continue
    case $input in
    *.repl) "$solv" < "$input" > "$tmp/out" 2> "$tmp/err" ;;
    *)      "$solv" "$input" > "$tmp/out" 2> "$tmp/err" ;;
    esac
    show_result $? > "$tmp/actual"
    compare "$(basename "$input")" "${input%.*}.expected"
done

for input in "$dir"/check/*.slv "$dir"/../examples/checked.slv "$dir"/../examples/generics.slv; do
    [ -e "$input" ] || continue
    file=$(basename "$input")
    cd "$(dirname "$input")" || exit 2 # the output has the path as it was given
    "$solv" check "$file" > "$tmp/out" 2> "$tmp/err"
    code=$?
    show_result $code > "$tmp/actual"
    if [ $code -eq 0 ]; then
        "$solv" "$file" > "$tmp/out" 2> "$tmp/err"
        code=$?
        {
            echo "=== run"
            show_result $code
            [ $code -eq 0 ] || may_stop || echo "The checker must not accept this program"
        } >> "$tmp/actual"
    fi
    compare "check $file" "$dir/check/${file%.*}.expected"
done

echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
