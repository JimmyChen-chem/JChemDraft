#!/bin/bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# If JChemDraft freezes / beach-balls: dump 3 s of call stacks of every thread to logs/sample.txt
HERE="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "$HERE/logs"
PID=$(pgrep -f "JChemDraft.app/Contents/MacOS/JChemDraft" | head -1)
{ echo "pid=$PID"; ps -o pid,stat,%cpu,etime,command -p "$PID"; } > "$HERE/logs/sample.txt" 2>&1
[ -n "$PID" ] && /usr/bin/sample "$PID" 3 -mayDie >> "$HERE/logs/sample.txt" 2>&1
exit 0
