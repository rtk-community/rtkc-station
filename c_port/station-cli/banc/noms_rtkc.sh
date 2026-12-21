#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Renommage rtkc (docs/renommage-rtkc.md) : le programme C lancé sous ses noms d'appel.
#   rtkc-station             --version « RTKC Station x.y.z », aide au nom rtkc-station
#   rtkc-station        --version « Station de RTK Community x.y.z » (inchangé, décision D3)
#   rtkc-station-master --version « Station de RTK Community Master x.y.z » (inchangé, D3)
#   rtkc-station-master      contre-épreuve : pas un nom reconnu, texte de rtkc-station
# usage : noms_rtkc.sh <dossier du binaire C rtkc-station> [préfixe (valgrind…)]
set -eu
C="$1"; shift
PREFIXE="$*"
# Ancien et nouveau nom d'appel. Dans la copie publiée (rtkc-station), la marque a remplacé l'ancien
# par le nouveau : les deux sont égaux, la copie n'a pas d'ancien nom ; l'essai y vérifie les deux
# noms qui existent là (rtkc-station et le nom Master), sans la contre-épreuve propre aux deux noms.
ANCIEN=rtkc-station
NOUVEAU=rtkc-station
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
if [ "$ANCIEN" = "$NOUVEAU" ]; then
  echo "noms rtkc : copie publiée, pas d'ancien nom (seuls rtkc-station et le nom Master sont essayés)"
  NOMS="rtkc-station rtkc-station-master"
  CAS="rtkc-station|RTKC Station
rtkc-station-master|Station de RTK Community Master"
else
  NOMS="rtkc-station rtkc-station rtkc-station-master rtkc-station-master"
  CAS="rtkc-station|RTKC Station
rtkc-station|Station de RTK Community
rtkc-station-master|Station de RTK Community Master
rtkc-station-master|Station de RTK Community"
fi
for n in $NOMS; do
  ln -s "$C/rtkc-station" "$T/$n"
done
n=0; e=0
ok() { n=$((n + 1)); if [ "$2" = "$3" ]; then :; else e=$((e + 1)); echo "ÉCHEC $1 : « $2 » au lieu de « $3 »"; fi; }
lance() { (cd "$T" && env -i PATH=/usr/bin:/bin $PREFIXE "./$@"); }
while IFS= read -r x; do
  nom=${x%%|*}; attendu=${x#*|}
  v=$(lance "$nom" --version 2>/dev/null)
  ok "$nom --version" "${v% *}" "$attendu"
done <<FIN
$CAS
FIN
u=$(lance rtkc-station --option-inconnue 2>&1 >/dev/null | head -n 1 | cut -d' ' -f1-3) || true
ok "aide de rtkc-station" "$u" "usage : rtkc-station"
if [ "$ANCIEN" != "$NOUVEAU" ]; then
  u=$(lance rtkc-station --option-inconnue 2>&1 >/dev/null | head -n 1 | cut -d' ' -f1-3) || true
  ok "aide de rtkc-station" "$u" "usage : rtkc-station"
fi
echo "noms rtkc : $n vérifications, $e échec(s)"
[ "$e" -eq 0 ]
