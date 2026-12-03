#!/bin/bash
# Installs the Rain Glass GNOME Shell extension for the current user.
set -euo pipefail
UUID="rain-glass@ravindrakapse.github.io"
SRC="$(cd "$(dirname "$0")" && pwd)/$UUID"
DEST="$HOME/.local/share/gnome-shell/extensions/$UUID"
rm -rf "$DEST"
mkdir -p "$(dirname "$DEST")"
cp -r "$SRC" "$DEST"
glib-compile-schemas "$DEST/schemas"
echo "Installed to $DEST"
if [ "${XDG_SESSION_TYPE:-}" = "wayland" ]; then
    echo "Log out and back in once (GNOME on Wayland only loads new extensions at login), then run:"
else
    echo "Press Alt+F2, type r, press Enter to restart GNOME Shell, then run:"
fi
echo "    gnome-extensions enable $UUID"
echo "Then press Ctrl+Alt+R."
