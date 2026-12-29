#!/bin/sh
# The one test of std.http that needs the internet: a request over https. Without the
# internet it is skipped, with exit code 77, which ctest shows as skipped.
#
# Usage: http_https.sh <path-to-solv>

work=$(mktemp -d) || exit 2
trap 'rm -rf "$work"' EXIT
cat > "$work/https.slv" <<'SOLV'
use std.http;
use std.result { Result };
use std.strings;

match http.get("https://example.com/", 20) {
  Result.Ok(r) => print("status " + strings.from(r.status) + ", html " + strings.from(strings.find(r.body, "<html") != nil)),
  Result.Err(problem) => print("Err " + problem),
}
SOLV
out=$("$1" "$work/https.slv" 2>&1)
case $out in
"status 200, html True") echo "$out"; exit 0 ;;
"Err could not find the address of"* | "Err could not reach"* | "Err https://example.com/ did not answer"*)
    echo "skipped, as there is no internet: $out"; exit 77 ;;
*) echo "FAIL $out"; exit 1 ;;
esac
