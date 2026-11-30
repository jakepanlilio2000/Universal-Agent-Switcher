#!/bin/sh
set -eu

bundle=$1
test_home=$(mktemp -d)
trap 'rm -rf "$test_home"' EXIT
unset QT_PLUGIN_PATH
export HOME="$test_home" XDG_CONFIG_HOME="$test_home/config" XDG_DATA_HOME="$test_home/data"
if [ -z "${XDG_RUNTIME_DIR:-}" ]; then
    export XDG_RUNTIME_DIR="$test_home/runtime"
    mkdir -m 700 "$XDG_RUNTIME_DIR"
fi

"$bundle/bin/gemini-pool" --status
status=0
QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}" timeout 3s "$bundle/bin/UniversalAgentSwitcher" || status=$?
if [ "$status" -ne 124 ]; then
    echo "Desktop smoke test exited with code $status." >&2
    exit 1
fi
