#!/bin/bash
# Runs a command that fetches what it needs (cmake's configure, Gradle), and again where it failed for
# a refused or dropped request: three times in all, with a growing pause. Any other failure is the
# command's own and ends it at once.
#   tools/retry.sh <command> [arguments...]
set -uo pipefail
[ $# -ge 1 ] || { echo "usage: $0 <command> [arguments...]" >&2; exit 2; }
log=$(mktemp)
trap 'rm -f "$log"' EXIT
for pause in ${QILIN_RETRY_PAUSES:-20 60} last; do
    "$@" 2>&1 | tee "$log"
    code=${PIPESTATUS[0]}
    [ "$code" -ne 0 ] || exit 0
    grep -qiE "status code:? '?(429|5[0-9][0-9])|HTTP response code said error|returned error: (429|5[0-9][0-9])|Too Many Requests|Service Unavailable|timed? ?out|could(n't| not) (resolve|connect)|connection (was )?(reset|refused|closed)|unexpected disconnect|early EOF|failed to (connect|clone)|can't download" "$log" || exit "$code"
    [ "$pause" != last ] || exit "$code"
    echo "$1 couldn't fetch something: again in $pause s" >&2
    sleep "$pause"
done
