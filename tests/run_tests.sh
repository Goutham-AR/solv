#!/bin/sh
# Golden-file tests for solv.
#
#   tests/<name>.slv             run as a script:      solv <name>.slv
#   tests/<name>.repl            typed into the REPL:  solv < <name>.repl
#   tests/check/<name>.slv       checked:              solv check <name>.slv
#                                If that finds no errors, it is also run. If it
#                                does, running it has to give the same errors.
#   examples/<name>.slv          the same, compared with tests/examples/<name>.expected
#   tests/unchecked/<name>.repl  typed into a REPL without the type checker, if there is
#                                one to test: solv_unchecked < <name>.repl
#
# stdout, stderr and the exit code are compared with <name>.expected. The type checker
# has seen everything that runs, except in tests/unchecked, so a type error may never
# show up while something runs.
#
# Usage: run_tests.sh <path-to-solv> [<path-to-solv_unchecked>]

dir=$(cd "$(dirname "$0")" && pwd)

if [ ! -x "$1" ] || { [ $# -gt 1 ] && [ ! -x "$2" ]; }; then
    echo "Usage: $0 <path-to-solv> [<path-to-solv_unchecked>]" >&2
    exit 2
fi
solv=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
[ $# -gt 1 ] && unchecked=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")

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

# Prints every runtime error in $tmp/err that types should have ruled out. $1 is an
# extended regular expression for others that are fine. A runtime error is the line
# before the first '[line ...] in ...' of those that tell where it was.
type_errors_while_running() {
    awk '/^\[line [0-9]+\] in / && before !~ /^\[line [0-9]+\] in |^\.\.\. [0-9]+ more calls$/ { print before }
         { before = $0 }' "$tmp/err" |
        grep -Ev \
            -e "^There is no position .* in a list of length [0-9]+$" \
            -e "^The position in a list must be a whole number$" \
            -e "^This map has no key " \
            -e "^The result of 0 / 0 can't be a map key" \
            -e "^Undefined variable '" \
            -e "^Stack overflow$" \
            -e "$1" > "$tmp/stops"
    # What is left can only be a failed `needs`
    grep -E "^(push needs a list to|len needs a list,|has needs a map to|[^ ]+ needs [0-9]+ values? but got) " "$tmp/stops"
    grep -Ev "^(anonymous function|[A-Za-z_0-9.]+) needs " "$tmp/stops"
}

# The end of a result: nothing if all is well.
show_type_errors() {
    type_errors_while_running "$1" > "$tmp/type_errors"
    if [ -s "$tmp/type_errors" ]; then
        echo "The checker must not accept this:"
        cat "$tmp/type_errors"
    fi
}

for input in "$dir"/*.slv; do
    "$solv" "$input" > "$tmp/out" 2> "$tmp/err"
    { show_result $?; show_type_errors "^$"; } > "$tmp/actual"
    compare "$(basename "$input")" "${input%.*}.expected"
done

# After a runtime error, methods can be missing that come after it in the same line.
for input in "$dir"/*.repl; do
    "$solv" < "$input" > "$tmp/out" 2> "$tmp/err"
    { show_result $?; show_type_errors "^[A-Z][A-Za-z]* has no (field or |variant or )?method called "; } > "$tmp/actual"
    compare "$(basename "$input")" "${input%.*}.expected"
done

for input in "$dir"/check/*.slv "$dir"/../examples/*.slv; do
    file=$(basename "$input")
    # It makes so many objects that it would never end if each one started a garbage collection.
    case $input:$solv in */gc_stress.slv:*stress*) continue ;; esac
    case $input in
    "$dir"/check/*) expected=$dir/check/${file%.*}.expected ;;
    *)              expected=$dir/examples/${file%.*}.expected ;;
    esac
    cd "$(dirname "$input")" || exit 2 # the output has the path as it was given
    "$solv" check "$file" > "$tmp/out" 2> "$tmp/err"
    code=$?
    show_result $code > "$tmp/actual"
    "$solv" "$file" > "$tmp/out" 2> "$tmp/err"
    show_result $? > "$tmp/run"
    if [ $code -eq 0 ]; then
        { echo "=== run"; cat "$tmp/run"; show_type_errors "^$"; } >> "$tmp/actual"
    elif ! cmp -s "$tmp/actual" "$tmp/run"; then
        { echo "=== running it gives something else"; cat "$tmp/run"; } >> "$tmp/actual"
    fi
    compare "check $file" "$expected"
done

if [ -n "$unchecked" ]; then
    for input in "$dir"/unchecked/*.repl; do
        "$unchecked" < "$input" > "$tmp/out" 2> "$tmp/err"
        show_result $? > "$tmp/actual"
        compare "unchecked $(basename "$input")" "${input%.*}.expected"
    done
fi

echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
