#!/bin/sh
# Golden-file tests for solv.
#
#   tests/<name>.slv             run as a script:      solv <name>.slv
#   tests/<name>.repl            typed into the REPL:  solv < <name>.repl
#   tests/check/<name>.slv       checked:              solv check <name>.slv
#                                If that finds no errors, it is also run. If it
#                                does, running it has to give the same errors.
#   examples/<name>.slv          the same, compared with tests/examples/<name>.expected
#   tests/modules/<name>/        a program of several files: main.slv is checked and run
#                                like those in tests/check, and session.repl is typed into
#                                a REPL that starts in this folder. One of them is enough.
#   examples/<name>/main.slv     the same, compared with tests/examples/<name>.expected
#   tests/library/<name>.slv     the same as in tests/check, but in an empty folder with only
#                                given/ in it, see make_given. That has to look the same
#                                afterwards. <name>.args has what comes after the file name,
#                                and <name>.input is what it reads. With <name>.no_given.expected,
#                                it also runs in an empty folder without given/. A test can
#                                have only that one.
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
    awk '/^\[line [0-9]+( of [^]]+)?\] in / && before !~ /^\[line [0-9]+( of [^]]+)?\] in |^\.\.\. [0-9]+ more calls$/ { print before }
         { before = $0 }' "$tmp/err" |
        grep -Ev \
            -e "^There is no position .* in a list of length [0-9]+$" \
            -e "^The position in a list must be a whole number$" \
            -e "^This map has no key " \
            -e "^The result of 0 / 0 can't be a map key" \
            -e "^Undefined variable '" \
            -e "^Stack overflow$" \
            -e "^(lists|maps|strings|system|time)\.[a-z_]+: " \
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

# Checks a file in the current folder and runs it, and leaves the result in $tmp/actual.
check_and_run() {
    "$solv" check "$1" > "$tmp/out" 2> "$tmp/err"
    code=$?
    show_result $code > "$tmp/actual"
    "$solv" "$1" > "$tmp/out" 2> "$tmp/err"
    show_result $? > "$tmp/run"
    if [ $code -eq 0 ]; then
        { echo "=== run"; cat "$tmp/run"; show_type_errors "^$"; } >> "$tmp/actual"
    elif ! cmp -s "$tmp/actual" "$tmp/run"; then
        { echo "=== running it gives something else"; cat "$tmp/run"; } >> "$tmp/actual"
    fi
}

for input in "$dir"/check/*.slv "$dir"/../examples/*.slv; do
    file=$(basename "$input")
    # It makes so many objects that it would never end if each one started a garbage collection.
    case $input:$solv in */gc_stress.slv:*stress*) continue ;; esac
    case $input in
    "$dir"/check/*) expected=$dir/check/${file%.*}.expected ;;
    *)              expected=$dir/examples/${file%.*}.expected ;;
    esac
    cd "$(dirname "$input")" || exit 2 # the output has the path as it was given
    check_and_run "$file"
    compare "check $file" "$expected"
done

# The folder that a test of std.files finds: files, a folder with something in it, and
# a file and a folder that can't be read.
make_given() {
    mkdir -p given/inner given/locked
    printf 'first line\nsecond line\n' > given/a.txt
    : > given/empty.txt
    printf 'inside\n' > given/inner/c.txt
    printf 'secret\n' > given/secret.txt
    chmod 000 given/secret.txt given/locked
}

# Runs the test `name` of tests/library, with given/ if $2 is "given", and compares
# the result with `expected`.
run_library() {
    name=$1
    rm -rf "$tmp/work" && mkdir "$tmp/work" && cd "$tmp/work" || exit 2
    cp "$dir/library/$name.slv" . || exit 2
    if [ "$2" = given ]; then make_given; fi
    ls -lR given > "$tmp/given_before" 2>&1
    args=; [ -f "$dir/library/$name.args" ] && args=$(cat "$dir/library/$name.args")
    stdin=/dev/null; [ -f "$dir/library/$name.input" ] && stdin=$dir/library/$name.input
    "$solv" check "$name.slv" > "$tmp/out" 2> "$tmp/err"
    code=$?
    show_result $code > "$tmp/actual"
    # shellcheck disable=SC2086 # the arguments are split at spaces
    "$solv" "$name.slv" $args < "$stdin" > "$tmp/out" 2> "$tmp/err"
    show_result $? > "$tmp/run"
    if [ $code -eq 0 ]; then
        { echo "=== run"; cat "$tmp/run"; show_type_errors "^$"; } >> "$tmp/actual"
    elif ! cmp -s "$tmp/actual" "$tmp/run"; then
        { echo "=== running it gives something else"; cat "$tmp/run"; } >> "$tmp/actual"
    fi
    ls -lR given > "$tmp/given_after" 2>&1
    cmp -s "$tmp/given_before" "$tmp/given_after" || echo "=== given/ has changed" >> "$tmp/actual"
    if [ "$2" = given ]; then
        left=$(ls -A | grep -v -e "^$name.slv\$" -e '^given$')
    else
        left=$(ls -A | grep -v -e "^$name.slv\$")
    fi
    [ -z "$left" ] || { echo "=== left behind:"; echo "$left"; } >> "$tmp/actual"
    [ -d given ] && chmod -R u+rwx given
    compare "$3" "$4"
}

for input in "$dir"/library/*.slv; do
    name=$(basename "$input" .slv)
    expected=$dir/library/$name.expected
    [ -f "$expected" ] || [ ! -f "$dir/library/$name.no_given.expected" ] && run_library "$name" given "library $name" "$expected"
    expected=$dir/library/$name.no_given.expected
    [ -f "$expected" ] && run_library "$name" none "library $name without given/" "$expected"
done
cd "$dir" || exit 2

for input in "$dir"/modules/*/ "$dir"/../examples/*/; do
    [ -d "$input" ] || continue
    name=$(basename "$input")
    case $input in
    "$dir"/modules/*) expected=$dir/modules/$name.expected ;;
    *)                expected=$dir/examples/$name.expected ;;
    esac
    cd "$input" || exit 2
    : > "$tmp/actual"
    [ -f main.slv ] && check_and_run main.slv
    if [ -f session.repl ]; then
        "$solv" < session.repl > "$tmp/out" 2> "$tmp/err"
        { echo "=== repl"; show_result $?; show_type_errors "^$"; } >> "$tmp/actual"
    fi
    compare "modules $name" "$expected"
done

# Modules are looked for next to the main file, wherever solv is started.
cd "$dir" || exit 2
check_and_run modules/paths/main.slv
compare "modules paths from another folder" "$dir/modules/paths_from_another_folder.expected"

# A file with two names, because one is a link to the other, is one module.
mkdir "$tmp/linked" && cd "$tmp/linked" || exit 2
printf 'print("runs once");\npub struct S { x: number }\n' > one.slv
ln -s one.slv two.slv
printf 'use one;\nuse two;\ndef s: one.S = two.S { x: 1 };\nprint(s.x);\n' > main.slv
check_and_run main.slv
compare "modules linked file" "$dir/modules/linked_file.expected"

# As many files in a row as there can be, where each uses the next, and one more.
mkdir "$tmp/row" && cd "$tmp/row" || exit 2
for count in 1000 1001; do
    awk -v count=$count 'BEGIN {
        print "use m1;\nprint(m1.f());" > "main.slv"
        for (i = 1; i <= count; i++) {
            file = "m" i ".slv"
            if (i < count) printf "use m%d;\npub def f() = m%d.f() + 1;\n", i + 1, i + 1 > file
            else           print "pub def f() = 1;" > file
            close(file)
        }
    }'
    check_and_run main.slv
    compare "modules $count files in a row" "$dir/modules/row_of_$count.expected"
done
cd "$dir" || exit 2

if [ -n "$unchecked" ]; then
    for input in "$dir"/unchecked/*.repl; do
        "$unchecked" < "$input" > "$tmp/out" 2> "$tmp/err"
        show_result $? > "$tmp/actual"
        compare "unchecked $(basename "$input")" "${input%.*}.expected"
    done
fi

echo "$passed passed, $failed failed"
[ "$failed" -eq 0 ] && [ "$passed" -gt 0 ]
