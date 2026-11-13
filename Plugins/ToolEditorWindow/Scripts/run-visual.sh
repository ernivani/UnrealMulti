#!/usr/bin/env bash
# Renders what a participant looks like (camera, name, selection tint, preview inset, follow) into
# <project>/Saved/CollabVisual/*.png for a human to check. Needs a GPU, renders offscreen.
# Usage: run-visual.sh <path to UnrealEngine root> <path to .uproject>
set -uo pipefail
ENGINE="${1:?engine root}"
PROJECT="${2:?.uproject}"
LOG="$(mktemp -t collab-visual.XXXXXX.log)"

"$ENGINE/Engine/Binaries/Linux/UnrealEditor" "$PROJECT" \
	-ExecCmds="Scalability 0,Automation RunTests Collab.Visual" -TestExit="Automation Test Queue Empty" \
	-CollabVisual -RenderOffscreen -NoAssetRegistryCacheWrite -unattended -nosplash -nosound -stdout -FullStdOutLogOutput > "$LOG" 2>&1

grep -E "\[CollabE2E\]|Test Completed|Error: (Expected|Timed out)" "$LOG"
ls "$(dirname "$PROJECT")/Saved/CollabVisual/" 2>/dev/null && echo "Screenshots in $(dirname "$PROJECT")/Saved/CollabVisual/" || { echo "FAILED (log: $LOG)"; exit 1; }
