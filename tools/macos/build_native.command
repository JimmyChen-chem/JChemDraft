#!/bin/bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# Build + 13 regression suites + JChemDraft.app + dist/JChemDraft-<ver>-macOS-arm64.dmg (log: logs/build_native.log)
HERE="$(cd "$(dirname "$0")" && pwd)"; PROJ="$(cd "$HERE/../.." && pwd)"; mkdir -p "$HERE/logs"
export MAMBA_ROOT_PREFIX="$HOME/micromamba"
hdiutil detach /Volumes/JChemDraft -quiet 2>/dev/null
{
  echo "== start $(date)"
  cd "$PROJ" && /usr/bin/python3 packaging/build_macos_native.py
  rc=$?
  echo "== exit=$rc $(date)"
  exit $rc
} > "$HERE/logs/build_native.log" 2>&1
exit $?
