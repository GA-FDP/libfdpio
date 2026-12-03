#!/usr/bin/env bash
# Usage: with_fake_pelican.sh <python> <test-binary> [args...]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
py=$1; shift
fifo=$(mktemp -u); mkfifo "$fifo"
"$py" "$here/fake_pelican.py" > "$fifo" &
pid=$!
trap 'kill $pid 2>/dev/null; rm -f "$fifo"' EXIT
read -r port < "$fifo"
export FDPIO_TEST_FED="127.0.0.1:$port"
export FDPIO_DISCOVERY_SCHEME=http
export BEARER_TOKEN=testtoken
"$@"
