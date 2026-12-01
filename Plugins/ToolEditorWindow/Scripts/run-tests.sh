#!/usr/bin/env bash
# Runs the Collab Presence automation tests in a headless editor (no GPU needed).
# Usage: run-tests.sh <path to UnrealEngine root> <path to .uproject>
set -euo pipefail
ENGINE="${1:?engine root}"
PROJECT="${2:?.uproject}"
LOG="$(mktemp -t collab-tests.XXXXXX.log)"

# Local relay for Collab.Session.Relay (skipped without node)
RELAY_ARG=""
if command -v node >/dev/null; then
	RELAY_PORT=47914
	node "$(dirname "$0")/../Relay/collab-relay.js" --host 127.0.0.1 --port $RELAY_PORT --quiet & RELAY_PID=$!
	trap 'kill $RELAY_PID 2>/dev/null' EXIT
	RELAY_ARG="-CollabRelay=127.0.0.1:$RELAY_PORT"
fi

"$ENGINE/Engine/Binaries/Linux/UnrealEditor" "$PROJECT" \
	-ExecCmds="Automation RunTests Collab" -TestExit="Automation Test Queue Empty" $RELAY_ARG \
	-unattended -nullrhi -nosplash -nopause -nosound -stdout -FullStdOutLogOutput > "$LOG" 2>&1 || true

grep -E "Test Completed|Expected" "$LOG" | sed -E 's/^.*(Result=\{[A-Za-z]+\}|Error: Expected.*)/\1/'
if grep -q "Result={Fail}" "$LOG" || ! grep -q "Test Completed" "$LOG"; then
	echo "FAILED (full log: $LOG)"
	exit 1
fi
echo "All Collab tests passed."
