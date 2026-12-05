#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later
# JChemDraft Linux installer — Author: Jimmy
# Registers the app menu entry, chick icon and .cdxml/.mol/.sdf association.
#
#   ./install.sh                    install for the current user  ($HOME/JChemDraft, no root needed)
#   ./install.sh --desktop          ...and also put a JChemDraft shortcut on the desktop
#   ./install.sh --prefix /custom   install into a custom directory
#   sudo ./install.sh               install system-wide           (/opt/JChemDraft, /usr/share)
set -euo pipefail

SRC="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
WANT_DESKTOP=0
CUSTOM_DEST=""

while [ $# -gt 0 ]; do
    case "$1" in
        --desktop) WANT_DESKTOP=1 ;;
        --prefix)
            shift
            CUSTOM_DEST="${1:-}"
            ;;
        -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
    esac
    shift || true
done

if [ "$(id -u)" -eq 0 ]; then
    DEST="${CUSTOM_DEST:-/opt/JChemDraft}"; SHARE=/usr/share; BIN=/usr/local/bin
else
    DEST="${CUSTOM_DEST:-$HOME/JChemDraft}"; SHARE="${XDG_DATA_HOME:-$HOME/.local/share}"; BIN="$HOME/.local/bin"
fi

echo "Installing JChemDraft to $DEST ..."
if [ "$SRC" != "$DEST" ]; then
    # Safety: only ever overwrite an empty/new folder or an earlier JChemDraft installation,
    # so a mistyped --prefix (e.g. ~/Documents) can never wipe someone's own files.
    case "$SRC/" in
        "$DEST"/*)
            echo "Error: the installer folder lives inside the target '$DEST'. Choose a different --prefix." >&2
            exit 1 ;;
    esac
    if [ -e "$DEST" ] && [ ! -d "$DEST" ]; then
        echo "Error: '$DEST' exists and is not a folder. Choose a different --prefix." >&2
        exit 1
    fi
    if [ -d "$DEST" ] && [ -n "$(ls -A "$DEST" 2>/dev/null)" ] && \
       [ ! -f "$DEST/jchemdraft" -o ! -f "$DEST/share/jchemdraft.desktop.in" ]; then
        echo "Error: '$DEST' is not empty and does not look like a JChemDraft installation." >&2
        echo "       Nothing was changed. Please choose a new or empty folder, e.g.:" >&2
        echo "       ./install.sh --prefix \"$DEST/JChemDraft\"" >&2
        exit 1
    fi
    rm -rf "$DEST"
    mkdir -p "$(dirname "$DEST")"
    cp -a "$SRC" "$DEST"
fi

mkdir -p "$BIN" "$SHARE/applications" "$SHARE/mime/packages"
ln -sf "$DEST/jchemdraft" "$BIN/jchemdraft"

# Chick icon in every standard size (app icon + document icon for .cdxml)
for d in "$DEST"/icons/hicolor/*/apps; do
    size="$(basename "$(dirname "$d")")"
    mkdir -p "$SHARE/icons/hicolor/$size/apps" "$SHARE/icons/hicolor/$size/mimetypes"
    cp -f "$d/jchemdraft.png" "$SHARE/icons/hicolor/$size/apps/jchemdraft.png"
    cp -f "$d/jchemdraft.png" "$SHARE/icons/hicolor/$size/mimetypes/chemical-x-cdxml.png"
done

sed "s|@EXEC@|$DEST/jchemdraft|g" "$DEST/share/jchemdraft.desktop.in" > "$SHARE/applications/jchemdraft.desktop"
chmod 644 "$SHARE/applications/jchemdraft.desktop"
cp -f "$DEST/share/jchemdraft-mime.xml" "$SHARE/mime/packages/jchemdraft.xml"

command -v update-mime-database    >/dev/null && update-mime-database "$SHARE/mime" >/dev/null 2>&1 || true
command -v update-desktop-database >/dev/null && update-desktop-database "$SHARE/applications" >/dev/null 2>&1 || true
command -v gtk-update-icon-cache   >/dev/null && gtk-update-icon-cache -f -t "$SHARE/icons/hicolor" >/dev/null 2>&1 || true
command -v xdg-mime                >/dev/null && xdg-mime default jchemdraft.desktop chemical/x-cdxml >/dev/null 2>&1 || true

if [ "$WANT_DESKTOP" -eq 1 ]; then
    DESK="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")"
    mkdir -p "$DESK"
    cp -f "$SHARE/applications/jchemdraft.desktop" "$DESK/JChemDraft.desktop"
    chmod +x "$DESK/JChemDraft.desktop"
    command -v gio >/dev/null && gio set "$DESK/JChemDraft.desktop" metadata::trusted true >/dev/null 2>&1 || true
    echo "Desktop shortcut: $DESK/JChemDraft.desktop"
fi

echo "Done. Launch JChemDraft from the application menu, or run: $DEST/jchemdraft"
