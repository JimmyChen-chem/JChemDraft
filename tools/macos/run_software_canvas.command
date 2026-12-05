#!/bin/bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# Launch the INSTALLED app on the QPainter software canvas (bypasses Vulkan/MoltenVK). Log: logs/run_software.log
HERE="$(cd "$(dirname "$0")" && pwd)"; mkdir -p "$HERE/logs"
APP=/Applications/JChemDraft.app
pkill -f "$APP/Contents/MacOS/JChemDraft" 2>/dev/null; sleep 1
open -n -a "$APP" --stdout "$HERE/logs/run_software.log" --stderr "$HERE/logs/run_software.log" --args --software-canvas
exit 0
