#!/usr/bin/env bash
# Runs the Collab Presence automation tests in a headless editor (no GPU needed).
# Usage: run-tests.sh <path to UnrealEngine root> <path to .uproject>
set -euo pipefail
ENGINE="${1:?engine root}"
PROJECT="${2:?.uproject}"
LOG="$(mktemp -t collab-tests.XXXXXX.log)"

"$ENGINE/Engine/Binaries/Linux/UnrealEditor" "$PROJECT" \
	-ExecCmds="Automation RunTests Collab" -TestExit="Automation Test Queue Empty" \
	-unattended -nullrhi -nosplash -nopause -nosound -stdout -FullStdOutLogOutput > "$LOG" 2>&1 || true

grep -E "Test Completed|Expected" "$LOG" | sed -E 's/^.*(Result=\{[A-Za-z]+\}|Error: Expected.*)/\1/'
if grep -q "Result={Fail}" "$LOG" || ! grep -q "Test Completed" "$LOG"; then
	echo "FAILED (full log: $LOG)"
	exit 1
fi
echo "All Collab tests passed."
