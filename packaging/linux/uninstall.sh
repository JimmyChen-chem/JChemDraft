#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# Removes JChemDraft installed by install.sh (also works for a custom --prefix) — Author: Jimmy
#   ./uninstall.sh                  remove the installation recorded by install.sh
#   ./uninstall.sh --prefix /custom remove the installation in a specific folder
set -eu
CUSTOM_DEST=""
while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) shift; CUSTOM_DEST="${1:-}" ;;
        -h|--help) sed -n '2,4p' "$0"; exit 0 ;;
    esac
    shift || true
done
if [ "$(id -u)" -eq 0 ]; then
    DEST=/opt/JChemDraft; SHARE=/usr/share; BIN=/usr/local/bin
else
    DEST="$HOME/JChemDraft"; SHARE="${XDG_DATA_HOME:-$HOME/.local/share}"; BIN="$HOME/.local/bin"
fi
# Prefer the folder that install.sh linked (covers custom --prefix installs)
if [ -z "$CUSTOM_DEST" ] && [ -L "$BIN/jchemdraft" ]; then
    LINKED="$(readlink -f "$BIN/jchemdraft" 2>/dev/null || true)"
    [ -n "$LINKED" ] && DEST="$(dirname "$LINKED")"
fi
[ -n "$CUSTOM_DEST" ] && DEST="$CUSTOM_DEST"
rm -f "$BIN/jchemdraft" "$SHARE/applications/jchemdraft.desktop" "$SHARE/mime/packages/jchemdraft.xml"
rm -f "$SHARE"/icons/hicolor/*/apps/jchemdraft.png "$SHARE"/icons/hicolor/*/mimetypes/chemical-x-cdxml.png
DESK="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")"
rm -f "$DESK/JChemDraft.desktop"
command -v update-mime-database    >/dev/null && update-mime-database "$SHARE/mime" >/dev/null 2>&1 || true
command -v update-desktop-database >/dev/null && update-desktop-database "$SHARE/applications" >/dev/null 2>&1 || true
command -v gtk-update-icon-cache   >/dev/null && gtk-update-icon-cache -f -t "$SHARE/icons/hicolor" >/dev/null 2>&1 || true
# Only delete the program folder if it really is a JChemDraft installation
if [ -f "$DEST/jchemdraft" ] && [ -f "$DEST/share/jchemdraft.desktop.in" ]; then
    rm -rf "$DEST"
else
    echo "Note: '$DEST' does not look like a JChemDraft folder; left untouched." >&2
fi
if [ "$(id -u)" -ne 0 ] && [ -d "$HOME/.local/opt/JChemDraft" ]; then
    rm -rf "$HOME/.local/opt/JChemDraft"
fi
echo "JChemDraft removed."
