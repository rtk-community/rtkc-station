#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Sur un Mac : signe localement (« ad hoc », sans compte Apple) le paquet fait par assembler.py.
#   sh livraison/macos.sh trouver-ma-station-macos-non-signe.zip trouver-ma-station-macos.zip
# Cette signature permet au programme de se lancer ; elle n'évite pas le blocage au premier lancement.
set -eu
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
ditto -x -k "$1" "$t"
app="$t/Trouver ma Station.app"
plutil -lint "$app/Contents/Info.plist"
codesign --force --sign - "$app"
codesign --verify --strict --verbose=2 "$app"
lipo -archs "$app/Contents/MacOS/trouver-ma-station"
rm -f "$2"
ditto -c -k --keepParent "$app" "$2"
