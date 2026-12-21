#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Oracles de parité de la Station figés (sortie du Rust, étapes 5 à 8 : station/gel-oracles/README.md).
#
#   station/gel_oracles.sh rejouer <BUILD> <dossier du gel> [préfixe]
#       sans Rust : pour chaque oracle figé, le générateur C refait la colonne des entrées, le
#       programme d'essai C calcule les sorties, et tools/gel_sommes.py compare, fonction par
#       fonction, entrées et sorties aux sommes figées de l'oracle Rust (et le fichier entier).
#       [préfixe] : lanceur des programmes d'essai (valgrind…).
#   station/gel_oracles.sh corpus <BUILD> <dossier du gel> <oracles Rust> <sortie> <oracle>
#       avec Rust : corpus de l'oracle Rust, dans l'ordre de l'oracle, avec les mêmes horloges que
#       le rejeu (gel : deux fois, comparés par tools/gel_sommes.py).
#
# Horloges : l'oracle de la tranche 2 (station-rinex) lit l'horloge du système dans trois familles.
# srx_declare tourne, aux deux temps, sous une horloge murale figée (libfaketime, FAKETIME absolu,
# horloge monotone vraie) ; srx_sigqual et srx_run, au gel, sous une horloge murale qui part d'un
# instant fixe ; leurs instants (et le numéro de processus de srx_sigqual) sont relevés dans le
# corpus figé (station-rinex.instants) et redonnés au générateur ; le programme d'essai C cale son
# horloge sur ces instants (srx_run) ou ne dépend que des époques des trames (srx_sigqual).
#
# Socle (station-socle : station-oracle, test_station) : trois morceaux, dans l'ordre des familles
# de l'oracle ; la famille `etats` (instant de chaque ligne écrite) tourne, au gel comme au rejeu,
# sous l'horloge figée. Deux familles (ubx_backup_load, secret) écrivent sous un dossier nommé
# d'après le numéro de processus : l'oracle Rust tourne dans un espace de processus à part
# (unshare -p -f : numéro 1), et le générateur C écrit ces chemins avec le numéro 1. Avant le
# rejeu, les fichiers lus en place par le générateur sont vérifiés contre station-socle.lus.
#
# Mises à jour (station-majour : station-majour-oracle, test_station_majour) : trois morceaux, dans
# l'ordre des familles de l'oracle ; la famille `rxjob` (dates de run_pending tirées de l'horloge
# murale) tourne, au gel comme au rejeu, sous l'horloge figée (en UTC), et le générateur C prend les mêmes
# dates. Le faux exécutable que l'oracle compile (cc) est relu par le générateur depuis
# station-majour/tests/gel-majour/faux-exe.bin, vérifié contre station-majour.lus avant le rejeu.
# Dossiers de scène sous TMPDIR=/tmp/essai-0 aux deux temps, comme `make test-station-majour`.
set -eu

mode=$1
B=$2
G=$3
FT=""
for f in /usr/lib/x86_64-linux-gnu/faketime/libfaketimeMT.so.1 /usr/lib/*/faketime/libfaketimeMT.so.1; do
    if [ -f "$f" ]; then FT=$f; break; fi
done
[ -n "$FT" ] || { echo "libfaketime absente (paquet faketime) : nécessaire au gel des oracles de la Station" >&2; exit 1; }
FIGE="2026-12-17 12:30:00"
DEPART="@2026-12-17 12:00:00"
HERE=$(cd "$(dirname "$0")/.." && pwd)
export ST_FAUX_RCLONE="$HERE/station-rinex/banc/faux-rclone"
# Diagnostic (station-diag) : faux rclone des sauvegardes, et sd_storage mesuré sur un petit tmpfs
# propre à l'appel (station-diag/tests/mesure-fixe.sh), aux deux temps.
export ST_FAUX_RCLONE_SAUVEGARDE="$HERE/station-diag/banc/faux-rclone"
MESURE="sh $HERE/station-diag/tests/mesure-fixe.sh"
SOCLE_AVANT=json,backoff,capacity,redact,reports,unicode,rapport,state,autonomous,sky,flux,sigqual
SOCLE_ETATS=etats
SOCLE_APRES=lifecycle,toml,config,valid,garde,position,files,ubx,mode,secret,records,correction,tedit,reecriture,settings,url,intent,keyrot,rinex
MAJOUR_AVANT=update,manualupd,firmware
MAJOUR_HORLOGE=rxjob
MAJOUR_APRES=unicore
MJTMP=/tmp/essai-0
export ST_GEL_SOCLE="$HERE/station/tests/gel-socle"
export ST_GEL_RACINE="$(cd "$HERE/.." && pwd)"

# lancer <journal> <commande…> : lance le programme d'essai (sous le lanceur [préfixe], valgrind…),
# sortie dans <journal>.sortie, erreurs dans <journal> ; affiche la dernière ligne de la sortie (le
# bilan). Le code de sortie du programme est gardé : s'il échoue (contrôle en échec, erreur de
# valgrind avec --error-exitcode, plantage), la fin de la sortie et le journal sont affichés et le
# rejeu s'arrête en échec. (Avant : sortie du programme passée à « tail -1 » sous sh, sans
# pipefail : seul le code de tail comptait, et le journal était effacé avec le dossier de travail.)
lancer() {
    j=$1
    shift
    c=0
    "$@" >"$j.sortie" 2>"$j" || c=$?
    tail -1 "$j.sortie"
    if [ "$c" -ne 0 ]; then
        echo "programme d'essai en échec (code $c) : $*" >&2
        echo "--- fin de la sortie ($j.sortie)" >&2
        tail -20 "$j.sortie" >&2
        echo "--- fin du journal ($j)" >&2
        tail -200 "$j" >&2
        exit 1
    fi
}

# generer <commande…> : le générateur C écrit les entrées d'un oracle (GC_GEL_GENERER) ; en échec
# (disque plein…), le dire et arrêter le rejeu (avant : arrêt de « set -e » sans un mot).
generer() {
    c=0
    "$@" >/dev/null || c=$?
    if [ "$c" -ne 0 ]; then
        echo "générateur en échec (code $c) : $*" >&2
        df -h "$T" >&2 || true
        exit 1
    fi
}

horloge_figee() {
    env LD_PRELOAD="$FT${LD_PRELOAD:+:$LD_PRELOAD}" FAKETIME_DONT_FAKE_MONOTONIC=1 FAKETIME="$FIGE" \
        ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}verify_asan_link_order=0" "$@"
}

case $mode in
rejouer)
    PRE=${4:-}
    T="$B/gel-oracles"
    rm -rf "$T"
    mkdir -p "$T"
    for o in ${GO_ORACLES:-station-miseenroute station-appairage station-rinex station-cli station-chaines station-diag station-reseau station-socle station-majour}; do
        prog="$B/test_$(echo "$o" | tr - _)"
        [ "$o" = station-socle ] && prog="$B/test_station"
        echo "== oracle figé : $o"
        if [ "$o" = station-socle ]; then
            (cd "$ST_GEL_RACINE" && sha256sum --quiet --strict -c "$G/station-socle.lus") ||
                { echo "fichiers lus en place par le générateur du socle changés (station-socle.lus)" >&2; exit 1; }
            : >"$T/$o-sorties.txt"
            for p in "$SOCLE_AVANT" "$SOCLE_ETATS" "$SOCLE_APRES"; do
                q=$(echo "$p" | cut -d, -f1)
                generer env GC_GEL_GENERER="$T/$o-$q.txt" ST_GEL_SEULS=$p $PRE "$prog" /dev/null
                if [ "$p" = "$SOCLE_ETATS" ]; then
                    lancer "$T/$o-$q.log" horloge_figee env GC_HARNESS_PARTIEL=1 GC_HARNESS_SORTIES="$T/$o-$q.sorties" \
                        $PRE "$prog" -q "$T/$o-$q.txt"
                else
                    lancer "$T/$o-$q.log" env GC_HARNESS_PARTIEL=1 GC_HARNESS_SORTIES="$T/$o-$q.sorties" \
                        $PRE "$prog" -q "$T/$o-$q.txt"
                fi
                cat "$T/$o-$q.sorties" >>"$T/$o-sorties.txt"
                rm -f "$T/$o-$q.txt" "$T/$o-$q.sorties" "$T/$o-$q.log.sortie" "$T/$o-$q.log"
            done
        elif [ "$o" = station-majour ]; then
            (cd "$ST_GEL_RACINE" && sha256sum --quiet --strict -c "$G/station-majour.lus") ||
                { echo "fichiers lus en place par le générateur des mises à jour changés (station-majour.lus)" >&2; exit 1; }
            mkdir -p "$MJTMP"
            : >"$T/$o-sorties.txt"
            for p in "$MAJOUR_AVANT" "$MAJOUR_HORLOGE" "$MAJOUR_APRES"; do
                q=$(echo "$p" | cut -d, -f1)
                generer env GC_GEL_GENERER="$T/$o-$q.txt" ST_GEL_SEULS=$p $PRE "$prog" /dev/null
                if [ "$p" = "$MAJOUR_HORLOGE" ]; then
                    lancer "$T/$o-$q.log" horloge_figee env TZ=UTC TMPDIR="$MJTMP" GC_HARNESS_PARTIEL=1 \
                        GC_HARNESS_SORTIES="$T/$o-$q.sorties" $PRE "$prog" -q "$T/$o-$q.txt"
                else
                    lancer "$T/$o-$q.log" env TMPDIR="$MJTMP" GC_HARNESS_PARTIEL=1 GC_HARNESS_SORTIES="$T/$o-$q.sorties" \
                        $PRE "$prog" -q "$T/$o-$q.txt"
                fi
                cat "$T/$o-$q.sorties" >>"$T/$o-sorties.txt"
                rm -f "$T/$o-$q.txt" "$T/$o-$q.sorties" "$T/$o-$q.log.sortie" "$T/$o-$q.log"
            done
        elif [ "$o" = station-rinex ]; then
            : >"$T/$o-sorties.txt"
            for p in loops declare run; do
                generer env GC_GEL_GENERER="$T/$o-$p.txt" ST_GEL_SEULS=$p ST_GEL_INSTANTS="$G/station-rinex.instants" \
                    $PRE "$prog" /dev/null
                if [ $p = declare ]; then
                    lancer "$T/$o-$p.log" horloge_figee env GC_HARNESS_PARTIEL=1 GC_HARNESS_SORTIES="$T/$o-$p.sorties" \
                        $PRE "$prog" -q "$T/$o-$p.txt"
                else
                    lancer "$T/$o-$p.log" env GC_HARNESS_PARTIEL=1 GC_HARNESS_SORTIES="$T/$o-$p.sorties" \
                        $PRE "$prog" -q "$T/$o-$p.txt"
                fi
                cat "$T/$o-$p.sorties" >>"$T/$o-sorties.txt"
                rm -f "$T/$o-$p.txt" "$T/$o-$p.sorties" "$T/$o-$p.log.sortie" "$T/$o-$p.log"
            done
        elif [ "$o" = station-diag ]; then
            # sd_bk_archive mis à part (clés et archive tirées au hasard par l'oracle Rust : vérifiée
            # par l'aller-retour C de c_bk_archive.c) ; sd_bk_run jugée sur ses sorties seules.
            generer env GC_GEL_GENERER="$T/$o-entrees.txt" $PRE "$prog" /dev/null
            lancer "$T/$o.log" env GC_HARNESS_MIS_A_PART=sd_bk_archive GC_HARNESS_SORTIES="$T/$o-sorties.txt" \
                $MESURE $PRE "$prog" -q "$T/$o-entrees.txt"
        else
            generer env GC_GEL_GENERER="$T/$o-entrees.txt" $PRE "$prog" /dev/null
            lancer "$T/$o.log" env GC_HARNESS_SORTIES="$T/$o-sorties.txt" $PRE "$prog" -q "$T/$o-entrees.txt"
        fi
        SS=""
        [ "$o" = station-diag ] && SS="--sorties-seules sd_bk_run"
        [ "$o" = station-socle ] && SS="--sorties-seules st_garde_oubli"
        python3 -I "$HERE/tools/gel_sommes.py" $SS --blocs "$G/$o.blocs.tsv" --verifier "$G/$o.sommes.tsv" "$T/$o-sorties.txt"
        # oracle identique : ses fichiers (jusqu'à 2 Go pour le socle) sont effacés tout de suite ; tous
        # gardés jusqu'à la fin, ils prenaient près de 6 Go et remplissaient le disque d'une machine
        # partagée (arrêt sans message de l'oracle des mises à jour, le dernier). En échec, set -e
        # arrête le rejeu avant : les fichiers restent pour l'enquête.
        rm -f "$T/$o"-*
    done
    rm -rf "$T"
    ;;
corpus)
    R=$4
    S=$5
    o=$6
    case $o in
    station-rinex)
        tmp=$(mktemp -d "$B/rinex-gel.XXXXXX")
        env LD_PRELOAD="$FT" FAKETIME_DONT_FAKE_MONOTONIC=1 FAKETIME="$DEPART" ST_ORACLE_SEULS=loops,run \
            "$R/station-rinex-oracle" >"$tmp/lr.txt"
        env LD_PRELOAD="$FT" FAKETIME_DONT_FAKE_MONOTONIC=1 FAKETIME="$FIGE" ST_ORACLE_SEULS=declare \
            "$R/station-rinex-oracle" >"$tmp/d.txt"
        grep -aP '^srx_(fluxhist|etats|sigqual)\t' "$tmp/lr.txt" >"$S"
        cat "$tmp/d.txt" >>"$S"
        grep -aP '^srx_run(_long)?\t' "$tmp/lr.txt" >>"$S"
        rm -rf "$tmp"
        ;;
    station-diag)
        $MESURE "$R/$o-oracle" >"$S"
        ;;
    station-socle)
        # Numéro de processus 1 : espace de processus à part (root, sinon avec un espace
        # d'utilisateurs). Morceaux 1 et 3 sous l'horloge de l'appelant (+25 h au second passage),
        # `etats` sous l'horloge figée.
        PID1="unshare -p -f"
        $PID1 true 2>/dev/null || PID1="unshare -r -p -f"
        : >"$S"
        for p in "$SOCLE_AVANT" "$SOCLE_ETATS" "$SOCLE_APRES"; do
            if [ "$p" = "$SOCLE_ETATS" ]; then
                env LD_PRELOAD="$FT" FAKETIME_DONT_FAKE_MONOTONIC=1 FAKETIME="$FIGE" ST_ORACLE_SEULS=$p \
                    $PID1 "$R/station-oracle" >>"$S"
            else
                env ST_ORACLE_SEULS=$p $PID1 "$R/station-oracle" >>"$S"
            fi
        done
        ;;
    station-majour)
        # Morceaux 1 et 3 sous l'horloge de l'appelant (+25 h au second passage), `rxjob` sous
        # l'horloge figée.
        mkdir -p "$MJTMP"
        : >"$S"
        for p in "$MAJOUR_AVANT" "$MAJOUR_HORLOGE" "$MAJOUR_APRES"; do
            if [ "$p" = "$MAJOUR_HORLOGE" ]; then
                env LD_PRELOAD="$FT" FAKETIME_DONT_FAKE_MONOTONIC=1 FAKETIME="$FIGE" TZ=UTC TMPDIR="$MJTMP" ST_ORACLE_SEULS=$p \
                    "$R/$o-oracle" >>"$S"
            else
                env TMPDIR="$MJTMP" ST_ORACLE_SEULS=$p "$R/$o-oracle" >>"$S"
            fi
        done
        ;;
    *)
        "$R/$o-oracle" >"$S"
        ;;
    esac
    ;;
*)
    echo "usage : $0 rejouer|corpus …" >&2
    exit 2
    ;;
esac
