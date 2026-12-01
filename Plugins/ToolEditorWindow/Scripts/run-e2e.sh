#!/usr/bin/env bash
# End-to-end test between two headless editors (host + guest, separate processes, no GPU needed).
# Usage: run-e2e.sh <path to UnrealEngine root> <path to .uproject> [--bus | --relay [IP:port]]
#   --relay alone starts a local relay; with an address, goes through that one (e.g. the real server).
set -uo pipefail
ENGINE="${1:?engine root}"
PROJECT="${2:?.uproject}"
EXTRA=""
MODE=""
[[ "${3:-}" == "--bus" ]] && EXTRA="-CollabBus" && MODE=" over the Message Bus"
if [[ "${3:-}" == "--relay" ]]; then
	RELAY="${4:-}"
	if [[ -z "$RELAY" ]]; then
		RELAY="127.0.0.1:47915"
		node "$(dirname "$0")/../Relay/collab-relay.js" --host 127.0.0.1 --port 47915 --quiet & RELAY_PID=$!
		trap 'kill $RELAY_PID 2>/dev/null' EXIT
	fi
	EXTRA="-CollabRelay=$RELAY"
	MODE=" through the relay $RELAY"
fi
EDITOR="$ENGINE/Engine/Binaries/Linux/UnrealEditor"
DIR="$(mktemp -d -t collab-e2e.XXXXXX)"
rm -f "$(dirname "$PROJECT")/Saved/CollabE2E/link.txt"

# Two editors on one project would both write the asset registry cache: only read it
run() {
	"$EDITOR" "$PROJECT" -ExecCmds="Automation RunTests Collab.E2E.$1" -TestExit="Automation Test Queue Empty" \
		-CollabE2E $EXTRA -NoAssetRegistryCacheWrite -unattended -nullrhi -nosplash -nopause -nosound -stdout -FullStdOutLogOutput > "$DIR/$1.log" 2>&1
}

run Host & HOST_PID=$!
run Guest & GUEST_PID=$!
wait $HOST_PID; wait $GUEST_PID

FAILED=0
for ROLE in Host Guest; do
	grep -E "\[CollabE2E\]|Test Completed|Error: (Expected|Timed out)" "$DIR/$ROLE.log" | sed -E "s/^\[[^]]*\]\[[^]]*\]/$ROLE:/"
	grep -q "Result={Success} Name={$ROLE}" "$DIR/$ROLE.log" || FAILED=1
done
if [[ $FAILED -ne 0 ]]; then echo "FAILED (logs: $DIR)"; exit 1; fi
echo "End-to-end test passed${MODE}."
