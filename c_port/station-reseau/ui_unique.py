"""Interface de la Station unique : remplacements appliqués par gen_ui.py aux fichiers de
l'interface Rust (crates/station-core/src/ui), que la Station C sert sinon octet pour octet. Le banc
api.py applique les mêmes remplacements à ce que sert le Rust avant de comparer.

Décision du propriétaire du 16/12/2026 : plus de mode simple/pro, tout est pro d'origine.
- Les réglages avancés (récepteurs ajoutés, secours, réglages experts) sont toujours affichés
  (`mode` de /api/settings vaut toujours « pro »).
- Plus de carte « Mode de la Station » dans la page Réglages.
- Le nom « Master » et « mode pro » disparaissent des textes affichés.
- Un récepteur branché n'est plus ajouté tout seul : il est seulement proposé, le rôle de chaque
  récepteur se choisit à la main dans Réglages.

Chaque remplacement doit trouver exactement le nombre d'occurrences attendu : si l'interface Rust
change, la construction s'arrête au lieu de servir une interface à moitié remplacée."""

ANCRE_MOT_DE_PASSE = '<div class="chain" data-sub="station"><h4>Mot de passe de la station'

AUTO_ANCIEN = '" · un récepteur branché est reconnu et ajouté tout seul"'
AUTO_NOUVEAU = '" · un récepteur branché est seulement proposé : vous choisissez son rôle dans Réglages"'
I18N_AUTO = (
    '  " · un récepteur branché est seulement proposé : vous choisissez son rôle dans Réglages": '
    '" · a plugged-in receiver is only suggested: you choose its role in Settings",\n'
)

REMPLACEMENTS = {
    'settings.js': [
        ('const master = d.edition === "master";', 'const master = d.mode === "pro";', 2),
        ('${d.edition === "master" ? `<details class="chain experts">',
         '${d.mode === "pro" ? `<details class="chain experts">', 1),
        ('"Autant de sorties que nécessaire (Master)."', '"Autant de sorties que nécessaire."', 1),
        ('" Réglable dans l\'édition Master."', '" Toujours réglable."', 1),
        (AUTO_ANCIEN, AUTO_NOUVEAU, 1),
    ],
    'i18n-en.js': [
        ('"Autant de sorties que nécessaire (Master).": "As many outputs as needed (Master).",',
         '"Autant de sorties que nécessaire.": "As many outputs as needed.",', 1),
        ('[/^Une chaîne par récepteur ; autant de sorties que nécessaire \\(Master\\)\\.$/, '
         '"One chain per receiver; as many outputs as needed (Master)."],',
         '[/^Une chaîne par récepteur ; autant de sorties que nécessaire\\.$/, '
         '"One chain per receiver; as many outputs as needed."],', 1),
        ('" Réglable dans l\'édition Master.": " Settable in the Master edition.",',
         '" Toujours réglable.": " Always settable.",\n' + I18N_AUTO, 1),
    ],
}


def unifier(nom, octets):
    regles = REMPLACEMENTS.get(nom)
    if not regles:
        return octets
    s = octets.decode('utf-8')
    for a, b, n in regles:
        if s.count(a) != n:
            raise SystemExit(f'ui_unique : « {a} » trouvé {s.count(a)} fois dans {nom} (attendu {n})')
        s = s.replace(a, b)
    return s.encode('utf-8')
