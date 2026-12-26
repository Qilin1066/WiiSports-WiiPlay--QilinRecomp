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
    grep -qiE 'HTTP response code|status code[^0-9]{0,40}(429|5[0-9][0-9])|error: (429|5[0-9][0-9])|too many requests|service unavailable|timed? ?out|timeout was reached|could ?n.t (resolve|connect)|could not (resolve|connect|get|head) |can.t download|unable to access|failed to (connect|clone)|connection (was )?(reset|refused|closed)|unexpected disconnect|early EOF|temporary failure|IO exception while downloading|UnknownHostException|SocketException|SocketTimeoutException|SSLHandshakeException' "$log" || break
    [ "$pause" != last ] || break
    echo "$1 couldn't fetch something: again in $pause s" >&2
    sleep "$pause"
done
# (Where the output is thrown away, as sdkmanager's is, the reason is still shown.)
[ ! /dev/stdout -ef /dev/null ] || tail -n 20 "$log" >&2
exit "$code"
