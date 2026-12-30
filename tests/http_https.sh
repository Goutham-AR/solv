#!/bin/sh
# The one test of std.http that needs the internet: a request over https. Without the
# internet, or when a proxy (https_proxy) won't make the connection, it is skipped, with exit
# code 77, which ctest shows as skipped. Any other Err, or a wrong answer, fails.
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
# A proxy that refuses the tunnel (a status other than 200), closes it, or can't be found.
# The secure connection itself is made only after this, so no https bug looks like these.
"Err the connection to example.com broke: CONNECT tunnel failed"* | \
"Err the connection to example.com broke: proxy CONNECT aborted"* | \
"Err could not fetch https://example.com/: could not resolve proxy"*)
    echo "skipped, as the proxy won't connect: $out"; exit 77 ;;
*) echo "FAIL $out"; exit 1 ;;
esac
