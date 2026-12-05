#!/bin/bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# Diagnose the INSTALLED app: GPU probe + launch with Qt/Vulkan/MoltenVK logging.
# Output: logs/probe_gpu.log, logs/run.log (send these when reporting a macOS rendering problem)
HERE="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "$HERE/logs"
APP=/Applications/JChemDraft.app
pkill -f "$APP/Contents/MacOS/JChemDraft" 2>/dev/null; sleep 1
"$APP/Contents/MacOS/JChemDraft" --probe-gpu > "$HERE/logs/probe_gpu.log" 2>&1
open -n -a "$APP" --env QT_LOGGING_RULES="qt.vulkan=true" \
     --stdout "$HERE/logs/run.log" --stderr "$HERE/logs/run.log"
exit 0
