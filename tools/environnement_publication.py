#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Contrôle des règles de l'environnement GitHub « publication », qui garde la clé privée.

    python3 -I tools/environnement_publication.py <environnement.json> <politiques.json>
    python3 -I tools/environnement_publication.py --essai

Les deux fichiers sont les réponses de l'API de GitHub, lues par le flux
(.github/workflows/publication.yml) avec `gh api` :

    repos/<dépôt>/environments/publication
    repos/<dépôt>/environments/publication/deployment-branch-policies

Pourquoi : un secret d'environnement est remis à toute tâche de tout fichier de flux, sur toute
branche, qui écrit « environment: publication ». Seules les règles de l'environnement le gardent,
pas le flux de publication. Sans relecteur obligatoire, ou sans restriction aux étiquettes « v* »,
une personne qui peut pousser une branche obtient la clé privée. Le flux refuse donc de se servir
de la clé tant que ces règles ne sont pas posées (docs/publication.md § 2), et l'oubli se voit au
premier lancement.

Règles exigées :
  - une règle « required_reviewers » avec au moins un relecteur ;
  - les administrateurs ne passent pas outre (« can_admins_bypass » à faux) ;
  - déploiement limité à des références choisies (« custom_branch_policies »), toutes des
    étiquettes dont le motif commence par « v » (par exemple « v* ») ; aucune branche.

Ce contrôle ne protège que le flux légitime : un flux écrit par quelqu'un d'autre ne le lance pas.
Il sert à voir un oubli, pas à le remplacer. Code 0 si tout est en place, 1 sinon (raisons sur la
sortie d'erreur). Aucune bibliothèque hors de la distribution standard de Python.
"""
import json
import sys
from pathlib import Path


def defauts(environnement, politiques):
    """Liste des règles manquantes (vide : l'environnement est protégé) et résumé de ce qui est vu."""
    d, vu = [], []
    if not isinstance(environnement, dict) or not isinstance(politiques, dict):
        return ["réponse de GitHub illisible (objet JSON attendu)"], vu
    regles = environnement.get("protection_rules")
    relecteurs = []
    if isinstance(regles, list):
        for r in regles:
            if isinstance(r, dict) and r.get("type") == "required_reviewers" and isinstance(r.get("reviewers"), list):
                relecteurs += [x for x in r["reviewers"] if isinstance(x, dict) and isinstance(x.get("reviewer"), dict)]
    if not relecteurs:
        d.append("aucun relecteur obligatoire (« Required reviewers ») : toute tâche qui nomme cet environnement "
                 "recevrait la clé privée sans accord")
    else:
        vu.append(f"{len(relecteurs)} relecteur(s) obligatoire(s)")
    if environnement.get("can_admins_bypass") is not False:
        d.append("les administrateurs peuvent passer outre les règles (décocher « Allow administrators to bypass "
                 "configured protection rules »)")
    politique = environnement.get("deployment_branch_policy")
    if not isinstance(politique, dict) or politique.get("custom_branch_policies") is not True \
            or politique.get("protected_branches") is not False:
        d.append("déploiement ouvert à toutes les branches ou aux branches protégées : choisir « Selected branches "
                 "and tags » et n'y mettre que les étiquettes « v* »")
    else:
        liste = politiques.get("branch_policies")
        if not isinstance(liste, list) or not liste:
            d.append("aucune référence autorisée : ajouter la règle d'étiquette « v* »")
        else:
            for p in liste:
                nom = p.get("name") if isinstance(p, dict) else None
                genre = p.get("type") if isinstance(p, dict) else None
                if genre != "tag":
                    d.append(f"référence autorisée « {nom} » : ce n'est pas une étiquette (type « {genre} ») ; "
                             "aucune branche ne doit recevoir la clé")
                elif not isinstance(nom, str) or not nom.startswith("v") or nom in ("v", ) or "/" in nom:
                    d.append(f"étiquette autorisée « {nom} » : seules les étiquettes de publication « v* » sont attendues")
                else:
                    vu.append(f"étiquettes « {nom} »")
    return d, vu


def essai():
    """Chaque règle : l'environnement bien réglé passe, chaque oubli est refusé avec sa raison."""
    relecteur = {"type": "User", "reviewer": {"login": "exemple", "id": 1}}
    bon = {
        "name": "publication",
        "can_admins_bypass": False,
        "protection_rules": [{"id": 1, "type": "required_reviewers", "prevent_self_review": False, "reviewers": [relecteur]}],
        "deployment_branch_policy": {"protected_branches": False, "custom_branch_policies": True},
    }
    bonnes = {"total_count": 1, "branch_policies": [{"id": 1, "name": "v*", "type": "tag"}]}

    def avec(base, **change):
        return {**base, **change}

    cas = [
        ("environnement protégé", bon, bonnes, None),
        ("deux relecteurs, attente en plus", avec(bon, protection_rules=[{"type": "wait_timer", "wait_timer": 5}, {
            "type": "required_reviewers", "reviewers": [relecteur, relecteur]}]), bonnes, None),
        ("deux motifs d'étiquette", bon, {"branch_policies": [{"name": "v*", "type": "tag"}, {"name": "v[0-9]*", "type": "tag"}]}, None),
        ("environnement créé vide par GitHub", {"name": "publication", "can_admins_bypass": True, "protection_rules": [],
                                                "deployment_branch_policy": None}, {"total_count": 0, "branch_policies": []},
         "aucun relecteur obligatoire"),
        ("aucune règle", avec(bon, protection_rules=[]), bonnes, "aucun relecteur obligatoire"),
        ("attente seule, sans relecteur", avec(bon, protection_rules=[{"type": "wait_timer", "wait_timer": 30}]), bonnes,
         "aucun relecteur obligatoire"),
        ("règle de relecture sans relecteur", avec(bon, protection_rules=[{"type": "required_reviewers", "reviewers": []}]), bonnes,
         "aucun relecteur obligatoire"),
        ("administrateurs passent outre", avec(bon, can_admins_bypass=True), bonnes, "administrateurs peuvent passer outre"),
        ("champ des administrateurs absent", {k: v for k, v in bon.items() if k != "can_admins_bypass"}, bonnes,
         "administrateurs peuvent passer outre"),
        ("toutes les branches", avec(bon, deployment_branch_policy=None), bonnes, "déploiement ouvert"),
        ("branches protégées", avec(bon, deployment_branch_policy={"protected_branches": True, "custom_branch_policies": False}),
         bonnes, "déploiement ouvert"),
        ("références choisies, liste vide", bon, {"total_count": 0, "branch_policies": []}, "aucune référence autorisée"),
        ("une branche autorisée", bon, {"branch_policies": [{"name": "v*", "type": "tag"}, {"name": "main", "type": "branch"}]},
         "ce n'est pas une étiquette"),
        ("motif « v* » posé sur les branches", bon, {"branch_policies": [{"name": "v*", "type": "branch"}]}, "ce n'est pas une étiquette"),
        ("toutes les étiquettes", bon, {"branch_policies": [{"name": "*", "type": "tag"}]}, "seules les étiquettes de publication"),
        ("autre étiquette", bon, {"branch_policies": [{"name": "essai-*", "type": "tag"}]}, "seules les étiquettes de publication"),
        ("réponse qui n'est pas un objet", [], bonnes, "illisible"),
        ("politiques illisibles", bon, [], "illisible"),
        ("erreur de l'API", {"message": "Not Found", "status": "404"}, {"message": "Not Found"}, "aucun relecteur obligatoire"),
    ]
    fautes = 0
    for nom, environnement, politiques, attendu in cas:
        d, _ = defauts(environnement, politiques)
        bon_cas = (not d) if attendu is None else any(attendu in x for x in d)
        if not bon_cas:
            fautes += 1
            print(f"essai « {nom} » : attendu {attendu!r}, obtenu {d!r}")
        else:
            print(f"  ok  {nom} : " + ("accepté" if not d else f"refusé ({len(d)} raison(s))"))
    print(f"essai du contrôle de l'environnement de publication : {len(cas)} cas, " + ("ok" if not fautes else f"{fautes} faux"))
    return 1 if fautes else 0


def main():
    args = sys.argv[1:]
    if args == ["--essai"]:
        return essai()
    if len(args) != 2:
        print("usage : environnement_publication.py <environnement.json> <politiques.json> | --essai", file=sys.stderr)
        return 2
    lus = []
    for chemin in args:
        try:
            lus.append(json.loads(Path(chemin).read_text(encoding="utf-8")))
        except (OSError, ValueError) as e:
            print(f"REFUS : {chemin} illisible ({e})", file=sys.stderr)
            return 1
    d, vu = defauts(*lus)
    for x in d:
        print(f"REFUS : environnement « publication » : {x}", file=sys.stderr)
    if d:
        print("La clé privée n'est pas utilisée tant que l'environnement n'est pas protégé (docs/publication.md § 2).", file=sys.stderr)
        return 1
    print("environnement « publication » protégé : " + ", ".join(vu) + ", administrateurs soumis aux règles")
    return 0


if __name__ == "__main__":
    sys.exit(main())
