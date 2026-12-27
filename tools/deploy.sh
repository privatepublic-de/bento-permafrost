#!/bin/sh
# deploy.sh plugin.elf /Volumes/CARD CREATOR : copies the plugin to a Bento microSD card (macOS).
# Touches only its own file. Refuses anything that does not look like a Bento card.
set -eu
elf=$1 card=${2%/} dir=$3
[ -f "$elf" ] || { echo "no plugin at $elf"; exit 1; }
[ -n "$card" ] || { echo "CARD=/Volumes/NAME is missing. Mounted now:"; ls /Volumes; exit 1; }
[ -d "$card/Plugins" ] || { echo "$card has no Plugins folder. If it is the Bento card, create that folder first."; exit 1; }
to="$card/Plugins/$dir/permafrost"
# A second copy in another creator's folder has the same ids: the Bento would refuse one of the two.
for old in "$card"/Plugins/*/permafrost/plugin.elf; do
  [ -f "$old" ] && [ "$old" != "$to/plugin.elf" ] && { echo "Another copy is on the card: $old. Remove it first."; exit 1; }
done
mkdir -p "$to"
[ -f "$to/plugin.elf" ] && cp "$to/plugin.elf" "${elf%.elf}.previous.elf"
cp -X "$elf" "$to/plugin.elf"
cmp "$elf" "$to/plugin.elf"
sync
echo "installed $to/plugin.elf - eject the card, then restart the Bento"
