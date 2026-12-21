# SPDX-License-Identifier: AGPL-3.0-or-later
"""Bancs de la Station figés (sortie du Rust de la Station, étape 4).

Les bancs de la Station (`station-*/banc/*.py`) lancent deux programmes sur 127.0.0.1, l'un à la
place « Rust » (rang 0), l'autre à la place « C » (rang 1), leur envoient les mêmes requêtes et
appellent `comparer(nom, a, b)` à chaque point de mesure. Ce module coupe ce banc en deux temps,
sur le modèle du banc figé du hub (`c/rtkc-hub/banc/banc.py`, classe `Juge`) :

- **geler** (`BANC_GEL=geler`, avec le Rust) : la Station **Rust seule** tourne aux deux places ;
  chaque point de mesure est écrit dans la référence `BANC_GEL_REF` (JSON compressé, gzip sans
  date), sous la clé « nom du point #rang » : la valeur de la place Rust (`a`) et celle de la place
  C (`b`), toutes deux produites par le Rust.
- **gel** (`BANC_GEL=gel`, sans Rust) : la Station **C seule** tourne aux deux places ; chaque point
  est jugé contre la référence. Il réussit si les deux places sont d'accord entre elles (`a == b`,
  comme avant) **et** si la valeur de la place C est celle que le Rust a donnée à la même place
  (`b == b figé`) ou à la place Rust (`b == a figé`). La première forme couvre les points où le
  banc traite les deux places de la même façon ; la seconde, ceux où il ajuste la place Rust
  (interface unifiée, écarts voulus « tout pro ») ou compare le C à une constante.
- sans `BANC_GEL` : rien ne change (Rust contre C pas à pas, tant que le Rust est dans le dépôt).

Un point de la référence jamais rejoué, un point en plus, une référence absente ou abîmée (SHA-256
différente de celle du `LISEZ-MOI.md` du dossier de la référence) : défaut, le banc échoue.

Masquage, le même aux deux temps et aux deux places : les valeurs propres au passage (ports tirés
par le banc, dossiers de travail, numéro du processus, chemins des programmes) sont remplacées par
leur nom « ${NOM} » dans chaque valeur et dans chaque nom de point. Seules les valeurs d'au moins 4
caractères, bornées par des caractères non alphanumériques, sont remplacées (comme le hub).

Tout ce que le banc juge autrement que « même valeur que le Rust » (partie propre au C, point jugé
en direct, point qui ne dit quelque chose que du Rust, motif masqué, clé propre à la machine) est
déclaré, avec sa raison, dans `station/ecarts_c.json` (à part des références figées, comme
`banc/ecarts_c.json` du hub) : le banc écrit chaque déclaration qu'il applique ; une mise de côté non
déclarée, ou une déclaration que le rejeu du C n'a jamais servie, est un défaut."""
import base64
import contextlib
import gzip
import hashlib
import json
import os
import re
import sys

MODE = os.environ.get('BANC_GEL', '')
ECARTS_C = os.path.join(os.path.dirname(os.path.abspath(__file__)), os.pardir, 'station', 'ecarts_c.json')
if MODE not in ('', 'geler', 'gel'):
    raise SystemExit(f'BANC_GEL={MODE!r} inconnu (geler, gel ou rien)')


class Repr:
    """Valeur d'un type que la référence ne sait pas écrire : comparée par sa représentation."""

    def __init__(self, r):
        self.r = r

    def __eq__(self, o):
        return isinstance(o, Repr) and o.r == self.r

    def __hash__(self):
        return hash(self.r)

    def __repr__(self):
        return self.r


def somme(chemin):
    with open(chemin, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()


class Juge:
    def __init__(self, nom_banc, ref, actif=True):
        self.actif = actif and bool(MODE)
        self.nom = nom_banc
        self.ref_chemin = ref
        self.valeurs = {}
        self.pems = []
        self.motifs = []
        self._motif = (0, None)
        self.obs = {}
        self.rangs = {}
        self.ref = {}
        self.defauts = []
        self.compte = {'points': 0, 'meme_place': 0, 'place_rust': 0}
        self.declarations = {}
        self.servies = {}
        if self.actif:
            self._lire_declarations()
        if self.actif and MODE == 'gel':
            self._lire()

    # --- écarts déclarés (station/ecarts_c.json) -------------------------------------------------
    def _lire_declarations(self):
        try:
            with open(ECARTS_C, encoding='utf-8') as f:
                d = json.load(f)
        except (OSError, ValueError) as e:
            self.defauts.append(f'écarts déclarés illisibles ({ECARTS_C}) : {e}')
            return
        for e in d.get('declarations', []):
            if self.nom in e.get('bancs', []):
                if not (isinstance(e.get('raison'), str) and e['raison'].strip()):
                    self.defauts.append(f'écart déclaré sans raison : {e.get("genre")} « {e.get("nom")} »')
                self.declarations[(e.get('genre'), e.get('nom'))] = e

    def declarer(self, genre, nom):
        """Mise de côté `genre` « nom » appliquée par le banc : elle doit être déclarée, avec sa raison,
        dans station/ecarts_c.json pour ce banc. Écrite la première fois, jamais en silence."""
        if not self.actif:
            return None
        k = (genre, nom)
        if k not in self.servies:
            e = self.declarations.get(k)
            if e is None:
                self.defauts.append(f'{genre} « {nom} » appliqué sans être déclaré dans station/ecarts_c.json '
                                    f'(banc {self.nom})')
            else:
                print(f'  écart voulu déclaré ({genre}) : {nom} — {e["raison"]}')
            self.servies[k] = e['raison'] if e else ''
        return self.servies[k]

    # --- référence -------------------------------------------------------------------------------
    def _lisez(self):
        return os.path.join(os.path.dirname(self.ref_chemin), 'LISEZ-MOI.md')

    def _lire(self):
        if not os.path.exists(self.ref_chemin):
            self.defauts.append(f'référence figée absente : {self.ref_chemin}')
            return
        attendu = None
        try:
            with open(self._lisez(), encoding='utf-8') as f:
                for ligne in f:
                    m = re.match(r'^([0-9a-f]{64})  (\S+)$', ligne.strip())
                    if m and m.group(2) == os.path.basename(self.ref_chemin):
                        attendu = m.group(1)
        except OSError:
            pass
        if attendu is None:
            self.defauts.append(f'référence figée : SHA-256 de {os.path.basename(self.ref_chemin)} absente du LISEZ-MOI.md')
            return
        if somme(self.ref_chemin) != attendu:
            self.defauts.append(f'référence figée abîmée : SHA-256 de {os.path.basename(self.ref_chemin)} '
                                'différente de celle du LISEZ-MOI.md')
            return
        with open(self.ref_chemin, 'rb') as f:
            d = json.loads(gzip.decompress(f.read()).decode('utf-8'))
        self.ref = d['points']

    def _ecrire(self):
        d = {'banc': self.nom, 'points': self.obs,
             'masques_declares': sorted({f'{rx.pattern} -> {r} : {raison}' for rx, r, raison in self.motifs})}
        brut = json.dumps(d, ensure_ascii=False, sort_keys=True, separators=(',', ':')).encode('utf-8')
        os.makedirs(os.path.dirname(os.path.abspath(self.ref_chemin)), exist_ok=True)
        with open(self.ref_chemin + '.tmp', 'wb') as f:
            f.write(gzip.compress(brut, compresslevel=9, mtime=0))
        os.replace(self.ref_chemin + '.tmp', self.ref_chemin)

    # --- masquage --------------------------------------------------------------------------------
    def noter(self, nom, v):
        """Valeur propre au passage, remplacée par « ${nom} »."""
        if self.actif and v is not None and str(v) != '':
            self.valeurs.setdefault(str(v), nom)

    def _regex(self):
        if self._motif[0] != len(self.valeurs):
            vals = sorted((x for x in self.valeurs if len(x) >= 4), key=lambda x: (-len(x), x))
            motif = None
            if vals:
                # jamais dans un nombre décimal (« 29.38906 », « 38906.5 ») : un port tiré au hasard qui
                # tombait sur la partie décimale d'une mesure (fichier RINEX servi par le banc de l'API)
                # était masqué dans ce passage seulement : écart de hasard
                motif = ('(?<![A-Za-z0-9])(?<![0-9]\\.)(?:' + '|'.join(re.escape(x) for x in vals) +
                         ')(?![A-Za-z0-9])(?!\\.[0-9])')
            self._motif = (len(self.valeurs), motif and (re.compile(motif), re.compile(motif.encode('utf-8'))))
        return self._motif[1]

    PEM = re.compile(r'-----BEGIN CERTIFICATE-----[^-]*-----END CERTIFICATE-----')

    def noter_pem(self, nom, pem):
        """Certificat tiré par le banc (AC du banc…) : un bloc PEM qui est ce certificat, même après
        le masquage des ports que le banc fait dans tout le texte (« <port> » au milieu du base64),
        devient « ${nom} »."""
        if self.actif:
            for m in self.PEM.finditer(pem):
                self.pems.append((nom, m.group(0)))

    def masque_motif(self, motif, remplacement):
        """Motif propre au passage (valeur calculée à partir de ce que le banc tire au hasard, comme
        l'empreinte d'une invitation qui contient l'AC du banc) : remplacé par `remplacement` aux deux
        temps et aux deux places. Déclaré (genre « masque », nom = le motif) dans
        station/ecarts_c.json ; sa raison est aussi écrite dans la référence au gel."""
        if self.actif:
            self.motifs.append((re.compile(motif), remplacement, self.declarer('masque', motif)))

    def _pem(self, g):
        bloc = g.group(0)
        # le bloc peut être écrit tel quel ou échappé dans du JSON (« \n »)
        for forme in {bloc, bloc.replace('\\n', '\n')}:
            motif = re.compile(''.join('[0-9]+' if x == '<port>' else re.escape(x) for x in re.split('(<port>)', forme)))
            for nom, pem in self.pems:
                if motif.fullmatch(pem):
                    return '${' + nom + '}'
        return bloc

    def masquer_texte(self, x):
        for rx, rempl, _ in self.motifs:
            if isinstance(x, str):
                x = rx.sub(rempl, x)
            else:
                try:
                    s = x.decode('utf-8')
                    m = rx.sub(rempl, s)
                    if m != s:
                        x = m.encode('utf-8')
                except UnicodeDecodeError:
                    pass
        if self.pems:
            if isinstance(x, str):
                x = self.PEM.sub(self._pem, x)
            else:
                try:
                    s = x.decode('utf-8')
                    m = self.PEM.sub(self._pem, s)
                    if m != s:
                        x = m.encode('utf-8')
                except UnicodeDecodeError:
                    pass
        rx = self._regex()
        if rx is None:
            return x
        if isinstance(x, str):
            return rx[0].sub(lambda g: '${' + self.valeurs[g.group(0)] + '}', x)
        return rx[1].sub(lambda g: ('${' + self.valeurs[g.group(0).decode('utf-8')] + '}').encode('utf-8'), x)

    # Instants à moins de 48 h de l'heure du passage : fabriqués par le banc ou par la Station
    # pendant le passage (dates des fichiers préparés, heures des requêtes) ; écrits « ${INSTANT} ».
    INSTANT_ISO = re.compile(r'(?<![0-9])(20[0-9]{2})-([01][0-9])-([0-3][0-9])[T ]([0-2][0-9]):([0-5][0-9]):([0-6][0-9])'
                             r'(?:\.[0-9]{1,9})?(?:Z|[+-][0-9]{2}:?[0-9]{2})?(?![0-9])')

    # chemins des fichiers horaires écrits pendant le passage (« 20261217/08.rtcm3 » : jour, puis heure)
    INSTANT_CHEMIN = re.compile(r'(?<![0-9])(20[0-9]{2})([01][0-9])([0-3][0-9])/([0-2][0-9])(?=\.)')

    def _instant(self, g):
        import datetime
        try:
            d = datetime.datetime(*(int(x) for x in g.groups()), tzinfo=datetime.timezone.utc)
        except ValueError:
            return g.group(0)
        if abs(d.timestamp() - self.maintenant()) < 48 * 3600:
            return '${INSTANT}'
        return g.group(0)

    @staticmethod
    def maintenant():
        import time
        return time.time()

    def _instants(self, s):
        return self.INSTANT_CHEMIN.sub(self._instant, self.INSTANT_ISO.sub(self._instant, s))

    def masquer_instants(self, x):
        if isinstance(x, str):
            return self._instants(x)
        try:
            s = x.decode('utf-8')
        except UnicodeDecodeError:
            return x
        m = self._instants(s)
        return x if m == s else m.encode('utf-8')

    # Valeurs propres à la machine qui fait tourner le banc (nombre de cœurs, mémoire, charge et ce
    # qui en est déduit, date des listes de paquets d'apt de la machine) : le banc côte à côte les
    # lisait au même instant sur la même machine ; figées, elles changeraient d'une machine à l'autre.
    # Clés JSON remplacées par « <machine> », chacune déclarée dans station/ecarts_c.json.
    CLES_MACHINE = {'capacity', 'lists_unix', 'hostname', 'kernel', 'cpus'}

    @staticmethod
    def _hote():
        try:
            with open('/proc/sys/kernel/hostname', encoding='utf-8') as f:
                return f.read().strip()
        except OSError:
            return ''

    def _nom_machine(self, v):
        """Valeur égale, en entier, au nom de la machine du banc (nom SNMP de la Station…)."""
        h = self._hote()
        if h and (v == h or v == h.encode('utf-8')):
            self.declarer('valeur propre à la machine', 'nom de la machine')
            return True
        return False

    def _machine(self, k):
        if k in self.CLES_MACHINE:
            self.declarer('clé propre à la machine', k)
            return True
        return False

    # --- écriture et lecture des valeurs ---------------------------------------------------------
    def enc(self, v):
        if v is None or isinstance(v, bool):
            return v
        if isinstance(v, int):
            s = str(v)
            if s in self.valeurs and len(s) >= 4:
                return {'m': '${' + self.valeurs[s] + '}'}
            if self._est_instant(v):
                return {'m': '${INSTANT}'}
            return v
        if isinstance(v, float):
            return {'f': repr(v)}
        if isinstance(v, str):
            if self._nom_machine(v):
                return {'m': '<machine>'}
            return self.masquer_instants(self.masquer_texte(v))
        if isinstance(v, (bytes, bytearray)):
            b = bytes(v)
            if self._nom_machine(b):
                return {'m': '<machine>'}
            try:
                j = json.loads(b)
            except ValueError:
                j = None
            if isinstance(j, (dict, list)):
                j2 = self._sans_machine(j)
                if j2 != j:
                    b = json.dumps(j2, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
            return {'b': base64.b64encode(self.masquer_instants(self.masquer_texte(b))).decode('ascii')}
        if isinstance(v, tuple):
            return {'t': [self.enc(x) for x in v]}
        if isinstance(v, list):
            return [self.enc(x) for x in v]
        if isinstance(v, dict):
            return {'d': [[self.enc(k), '<machine>' if self._machine(k) else self.enc(x)] for k, x in v.items()]}
        if isinstance(v, (set, frozenset)):
            e = [self.enc(x) for x in v]
            return {'s': sorted(e, key=lambda x: json.dumps(x, sort_keys=True))}
        return {'r': self.masquer_texte(repr(v))}

    def _sans_machine(self, j):
        if isinstance(j, dict):
            return {k: '<machine>' if self._machine(k) else self._sans_machine(x) for k, x in j.items()}
        if isinstance(j, list):
            return [self._sans_machine(x) for x in j]
        if isinstance(j, int) and not isinstance(j, bool) and self._est_instant(j):
            return '${INSTANT}'
        return j

    def _est_instant(self, v):
        """Entier qui est un instant Unix (secondes ou millisecondes) à moins de 48 h du passage."""
        if isinstance(v, bool) or v < 10 ** 9:
            return False
        n = self.maintenant()
        return abs(v - n) < 48 * 3600 or abs(v / 1000 - n) < 48 * 3600

    @staticmethod
    def dec(e):
        if isinstance(e, list):
            return [Juge.dec(x) for x in e]
        if isinstance(e, dict):
            (k, x), = e.items()
            if k == 'm':
                return Repr(x)
            if k == 'f':
                return float(x)
            if k == 'b':
                return base64.b64decode(x)
            if k == 't':
                return tuple(Juge.dec(y) for y in x)
            if k == 'd':
                return {Juge.dec(a) if not isinstance(a, list) else tuple(a): Juge.dec(b) for a, b in x}
            if k == 's':
                return {Juge.dec(y) for y in x}
            if k == 'r':
                return Repr(x)
        return e

    @property
    def geler(self):
        """Vrai au gel (la Station Rust tient aussi la place C)."""
        return self.actif and MODE == 'geler'

    @property
    def rust_place_r(self):
        """Faux seulement au rejeu (gel) : la place Rust tient alors la Station C, et les
        ajustements que le banc fait à la réponse du Rust (interface unifiée…) ne s'appliquent pas."""
        return MODE != 'gel' or not self.actif

    # --- jugement --------------------------------------------------------------------------------
    def _nom_point(self, nom):
        n = self.masquer_texte(str(nom))
        # noms de points où le banc colle un port à un mot (« requetes45385 ») : ports seuls, bornés
        # par des caractères qui ne sont pas des chiffres
        ports = sorted((v for v, k in self.valeurs.items() if k.startswith('PORT') and v.isdigit() and len(v) >= 4),
                       key=lambda x: (-len(x), x))
        if ports:
            n = re.sub('(?<![0-9])(?:' + '|'.join(ports) + ')(?![0-9])', lambda g: '${' + self.valeurs[g.group(0)] + '}', n)
        return n

    def cle(self, nom):
        n = self._nom_point(nom)
        r = self.rangs.get(n, 0)
        self.rangs[n] = r + 1
        return f'{n} #{r}'

    def juger(self, nom, a, b):
        """Rend (attendu, obtenu) à comparer par le banc, au point `nom`."""
        if not self.actif:
            return a, b
        outil, self._outil = getattr(self, '_outil', None), None
        if getattr(self, '_muet', 0):
            return None, None
        if getattr(self, '_direct', 0):
            if getattr(self, '_fait_rust', 0):
                # fait du Rust dans une partie propre au C : jamais jouée au gel, rien à juger
                self.compte['faits_du_rust_sans_objet'] = self.compte.get('faits_du_rust_sans_objet', 0) + 1
                return None, None
            self.compte['propres_au_c'] = self.compte.get('propres_au_c', 0) + 1
            return (a, a) if MODE == 'geler' else (a, b)
        cle = self.cle(nom)
        ea, eb = self.enc(a), self.enc(b)
        self.compte['points'] += 1
        if MODE == 'geler':
            self.obs[cle] = {'a': ea, 'b': eb}
            return a, a
        self.obs[cle] = True
        if cle not in self.ref:
            return '<point absent de la référence figée>', b
        if getattr(self, '_fait_rust', 0):
            self.compte['faits_du_rust'] = self.compte.get('faits_du_rust', 0) + 1
            return self.dec(self.ref[cle]['a']), self.dec(self.ref[cle]['b'])
        va, vb = self.dec(ea), self.dec(eb)
        ra, rb = self.dec(self.ref[cle]['a']), self.dec(self.ref[cle]['b'])
        if va != vb:
            return (f'<les deux places du C ne sont pas d\'accord ; place Rust : {str(va)[:400]}>', vb)
        if outil is not None:
            # écart voulu (ecart) : l'outil du banc, appliqué comme en Rust contre C, au relevé du Rust
            # (place Rust de la référence) et au C ; ses contrôles sont jugés en direct. Compté « écart
            # voulu » seulement si l'outil a vérifié ou ramené quelque chose (un point où il n'y a rien
            # à faire, une ligne sans le nom par exemple, est jugé comme les autres)
            f, cmp = outil
            n = [0]

            def cmp_compte(*x):
                n[0] += 1
                return cmp(*x)
            self._direct = getattr(self, '_direct', 0) + 1
            try:
                r2, c2 = f(ra, vb, cmp_compte)
            finally:
                self._direct -= 1
            if n[0] or r2 != ra or c2 != vb:
                self.compte['ecarts_voulus'] = self.compte.get('ecarts_voulus', 0) + 1
            elif vb == rb:
                self.compte['meme_place'] += 1
            else:
                self._garder_ecart(cle, ra, rb, vb)
            return r2, c2
        if vb == rb:
            self.compte['meme_place'] += 1
            return vb, vb
        if vb == ra:
            self.compte['place_rust'] += 1
            return vb, vb
        self._garder_ecart(cle, ra, rb, vb)
        return rb, vb

    def _garder_ecart(self, cle, ra, rb, vb):
        """BANC_GEL_ECARTS=<dossier> : chaque écart écrit en entier (référence et C), pour le lire."""
        d = os.environ.get('BANC_GEL_ECARTS')
        if not d:
            return
        os.makedirs(d, exist_ok=True)
        n = len(os.listdir(d))
        with open(os.path.join(d, f'ecart-{n:03d}.txt'), 'w', encoding='utf-8') as f:
            f.write(f'{cle}\n--- référence, place Rust\n{ra!r}\n--- référence, place C\n{rb!r}\n--- C\n{vb!r}\n')

    def ecart(self, nom_ecart, outil, nom, a, b, cmp):
        """Point `nom` où le C a un écart voulu par rapport au Rust (nouveau nom, agent HTTP, page
        Vigie…), traité par `outil(r, c, cmp) -> (r', c')` : l'outil du banc vérifie l'écart (le Rust a
        exactement l'ancienne forme, le C exactement la nouvelle, autant de fois ; contrôles passés à
        `cmp`), puis rend le couple à comparer, tout le reste tel quel. `cmp` : `comparer` du banc.
        - Rust contre C (sans BANC_GEL) : l'outil est appliqué à (Rust, C), comme avant.
        - gel (Rust aux deux places) : rien à vérifier ni à ramener ; le point est écrit tel quel.
        - rejeu (C aux deux places) : les deux places du C doivent être d'accord, puis l'outil est
          appliqué au relevé du Rust (place Rust de la référence, même point) et au C, avec les mêmes
          contrôles, jugés en direct (absents de la référence) ; le couple rendu est comparé.
        Déclaré (genre « écart voulu », nom `nom_ecart`) dans station/ecarts_c.json."""
        if not self.actif:
            a, b = outil(a, b, cmp)
            return cmp(nom, a, b)
        self.declarer('écart voulu', nom_ecart)
        if MODE == 'gel':
            self._outil = (outil, cmp)
        try:
            return cmp(nom, a, b)
        finally:
            self._outil = None

    def reference(self, nom):
        """Au rejeu : valeur de la place Rust que la référence garde pour la prochaine occurrence du
        point `nom` (sans la consommer), ou None si la référence ne l'a pas. Pour un outil d'écart qui
        doit lire le relevé du Rust avant les points qu'il prépare (page Vigie à la racine)."""
        if not (self.actif and MODE == 'gel'):
            return None
        n = self._nom_point(nom)
        e = self.ref.get(f'{n} #{self.rangs.get(n, 0)}')
        return None if e is None else self.dec(e['a'])

    @contextlib.contextmanager
    def controles(self, nom_ecart):
        """Contrôles d'un écart voulu (genre « écart voulu ») faits par le banc lui-même avant les
        points qu'il prépare avec `ecart` (page Vigie à la racine : le relevé du Rust est lu avec
        `reference`) : jugés en direct, jamais écrits dans la référence."""
        self.declarer('écart voulu', nom_ecart)
        self._direct = getattr(self, '_direct', 0) + 1
        try:
            yield
        finally:
            self._direct -= 1

    @contextlib.contextmanager
    def auto_essai(self, nom):
        """Auto-essais d'un outil du banc (contre-épreuves sur des valeurs fabriquées par le banc, sans
        Station) : jugés en direct, jamais écrits dans la référence. Déclaré (genre « auto-essai »)."""
        self.declarer('auto-essai', nom)
        self._direct = getattr(self, '_direct', 0) + 1
        try:
            yield
        finally:
            self._direct -= 1

    @property
    def rejeu(self):
        """Vrai au rejeu (gel) : la Station C tient les deux places."""
        return self.actif and MODE == 'gel'

    @contextlib.contextmanager
    def fait_du_rust(self, nom):
        """Points qui ne disent quelque chose que du Rust (« route absente du Rust ») : au rejeu, la
        place Rust tient la Station C ; le point est alors jugé sur la référence seule (ce que le
        Rust a répondu au gel), et compté à part. Déclaré sous `nom` dans station/ecarts_c.json."""
        self.declarer('fait du Rust', nom)
        self._fait_rust = getattr(self, '_fait_rust', 0) + 1
        try:
            yield
        finally:
            self._fait_rust -= 1

    def valeur(self, nom, v):
        """Valeur de la place Rust dont le banc se sert pour continuer (réponse du Rust lue pour
        décider d'un ajustement) : écrite au gel, relue de la référence au rejeu."""
        if not self.actif:
            return v
        cle = self.cle(f'valeur : {nom}')
        if MODE == 'geler':
            self.obs[cle] = {'a': self.enc(v), 'b': None}
            return v
        self.obs[cle] = True
        if cle not in self.ref:
            self.defauts.append(f'valeur absente de la référence figée : {cle}')
            return v
        return self.dec(self.ref[cle]['a'])

    @contextlib.contextmanager
    def direct(self, nom):
        """Points jugés en direct seulement, comme dans une partie propre au C (corps que le banc
        remplace à la place Rust par celui du C : liste des bibliothèques C…). Déclaré sous `nom`."""
        self.declarer('jugé en direct', nom)
        self._direct = getattr(self, '_direct', 0) + 1
        try:
            yield
        finally:
            self._direct -= 1

    @contextlib.contextmanager
    def sans_jugement(self):
        """Ajustement que le banc fait d'habitude à la seule place C, refait au rejeu à la place Rust
        (qui tient alors le C) pour garder les deux places comparables : ses points ne sont ni écrits
        ni jugés (ils le sont à la place C)."""
        self._muet = getattr(self, '_muet', 0) + 1
        try:
            yield
        finally:
            self._muet -= 1

    def passer(self, point, nom, sauter, n=3):
        """Appel `point` que le banc ne joue pas dans certains passages (sous un lanceur comme
        valgrind, le démarrage dure plus que le premier pas du programme) : rend vrai s'il faut le
        jouer. Déclaré sous `nom` (genre « non joué sous un lanceur ») dans station/ecarts_c.json,
        servi à chaque passage, joué ou non. Non joué au rejeu : ses `n` points (statut, en-têtes,
        corps) sont comptés à part, comme vus ; jamais au gel (référence incomplète : défaut)."""
        if not self.actif:
            return not sauter
        self.declarer('non joué sous un lanceur', nom)
        if not sauter:
            return True
        if MODE == 'geler':
            self.defauts.append(f'« {point} » non joué pendant le gel : référence incomplète')
            return False
        for suffixe in (' : statut', ' : en-têtes', ' : corps')[:n]:
            self.obs[self.cle(point + suffixe)] = True
        self.compte['passes'] = self.compte.get('passes', 0) + n
        print(f'  point non joué sous un lanceur : {point}')
        return False

    def hors_reference(self, nom, f, *args, **kw):
        """Partie du banc ajoutée après le gel de la référence (scénario nouveau, joué en Rust contre C) :
        au gel, elle est jouée et écrite comme le reste, avec une marque ; au rejeu, si la référence a
        sa marque, elle est jugée comme le reste ; sinon elle est jouée et jugée en direct (les deux
        places du C d'accord, contrôles propres au C), et les ports qu'elle tire sont nommés à part
        (« ${PORT_HR…} ») pour ne pas décaler les noms des ports des parties suivantes. Déclarée (genre
        « pas encore dans la référence », nom `nom`) : la déclaration se retire au prochain gel, qui
        écrit la partie (sinon : déclaration jamais servie, défaut)."""
        if not self.actif:
            return f(*args, **kw)
        cle = self.cle(f'partie : {nom}')
        if MODE == 'geler' or cle in self.ref:
            self.obs[cle] = {'a': 'jouée', 'b': 'jouée'} if MODE == 'geler' else True
            return f(*args, **kw)
        self.declarer('pas encore dans la référence', nom)
        self.compte['hors_reference'] = self.compte.get('hors_reference', 0) + 1
        self._direct = getattr(self, '_direct', 0) + 1
        self._hors_ref = getattr(self, '_hors_ref', 0) + 1
        try:
            return f(*args, **kw)
        finally:
            self._direct -= 1
            self._hors_ref -= 1

    def nom_port(self):
        """Nom du prochain port tiré par le banc : « PORT<n> » dans l'ordre des tirages, ou
        « PORT_HR<n> » dans une partie hors de la référence au rejeu (hors_reference)."""
        if getattr(self, '_hors_ref', 0):
            return f'PORT_HR{len([v for v in self.valeurs.values() if v.startswith("PORT_HR")])}'
        return f'PORT{len([v for v in self.valeurs.values() if v.startswith("PORT") and not v.startswith("PORT_HR")])}'

    def propre_au_c(self, f, *args, **kw):
        """Partie du banc qui ne vérifie que le C (routes et réglages que le Rust n'a pas) : au gel,
        elle n'est pas jouée (la Station Rust n'y répond pas comme le C) ; au rejeu, elle est jouée
        et jugée en direct (les deux places du C doivent être d'accord, comme avant), sans
        référence. Hors gel, elle est jouée comme avant."""
        if not self.actif:
            return f(*args, **kw)
        self.declarer('propre au C', getattr(f, '__name__', str(f)))
        cle = self.cle(f'propre au C : {getattr(f, "__name__", f)}')
        self.obs[cle] = {'a': 'propre au C', 'b': 'propre au C'} if MODE == 'geler' else True
        if MODE == 'geler':
            return None
        self._direct = getattr(self, '_direct', 0) + 1
        try:
            return f(*args, **kw)
        finally:
            self._direct -= 1

    def fin(self, ecarts):
        """Fin du banc : écrit la référence (geler, sans écart ni défaut) ou contrôle les points
        jamais rejoués (gel). Rend le nombre de défauts de la référence."""
        if not self.actif:
            return 0
        if MODE == 'geler':
            if ecarts or self.defauts:
                self.defauts.append('référence non écrite : le banc a échoué pendant le gel')
            else:
                self._ecrire()
                print(f'gel {self.nom} : {len(self.obs)} points écrits dans {self.ref_chemin} '
                      f'(SHA-256 {somme(self.ref_chemin)})')
        else:
            jamais = sorted(set(self.ref) - set(self.obs))
            for c in jamais[:20]:
                self.defauts.append(f'point de la référence jamais rejoué : {c}')
            if len(jamais) > 20:
                self.defauts.append(f'… et {len(jamais) - 20} autres points jamais rejoués')
            en_plus = sorted(set(self.obs) - set(self.ref))
            if en_plus and self.ref:
                self.defauts.append(f'{len(en_plus)} points absents de la référence (premier : {en_plus[0]})')
            for g, n in sorted(set(self.declarations) - set(self.servies)):
                self.defauts.append(f'écart déclaré jamais servi au rejeu du C (à retirer de station/ecarts_c.json) : '
                                    f'{g} « {n} »')
            print(f'gel {self.nom} : {self.compte["points"]} points rejoués, {self.compte["meme_place"]} égaux à la '
                  f'même place du Rust, {self.compte["place_rust"]} à la place Rust, '
                  f'{self.compte.get("propres_au_c", 0)} propres au C jugés en direct, '
                  f'{self.compte.get("ecarts_voulus", 0)} écarts voulus jugés contre le relevé du Rust, '
                  f'{self.compte.get("faits_du_rust", 0)} faits du Rust lus dans la référence '
                  f'({self.compte.get("faits_du_rust_sans_objet", 0)} sans objet dans une partie propre au C), '
                  f'{self.compte.get("passes", 0)} non joués sous un lanceur, '
                  f'{self.compte.get("hors_reference", 0)} parties pas encore dans la référence, {len(jamais)} jamais rejoués')
        for d in self.defauts:
            print(f'DÉFAUT {d}')
        return len(self.defauts)


_JUGE = None


def juge(nom_banc, glob):
    """Juge du banc `nom_banc` (une seule fois par processus). Enveloppe `comparer` et `verifier`
    du module `glob` et note ses valeurs propres au passage (ports tirés, dossiers, programmes)."""
    global _JUGE
    if glob.get('__name__') != '__main__':
        # banc chargé par un autre banc pour ses définitions (rxjob.py, maintfw.py) : pas de juge
        return Juge(nom_banc, '', actif=False)
    if _JUGE is not None:
        return _JUGE
    ref = os.environ.get('BANC_GEL_REF', '')
    if MODE and not ref:
        raise SystemExit('BANC_GEL demande BANC_GEL_REF (fichier de la référence figée)')
    j = Juge(nom_banc, ref)
    _JUGE = j
    if not MODE:
        return j
    print(f'banc {nom_banc} : mode {MODE} ({"Rust seul aux deux places" if MODE == "geler" else "C seul aux deux places, jugé contre la référence"})')
    # numéro du processus sur 7 chiffres (forme des dossiers des bancs) : jamais le numéro nu, qui
    # peut valoir un nombre comparé (processus 1077 : le type de message RTCM 1077 devenait
    # « ${PID} » à une seule place, faux écart du rejeu sous clang-18 le 17/12/2026)
    j.noter('PID', f'{os.getpid():07d}')
    for k in ('RACINE', 'TMP', 'DOSSIER', 'BASE'):
        if isinstance(glob.get(k), str) and glob[k].startswith('/'):
            j.noter(k, glob[k])
    for i, a in enumerate(sys.argv[1:], 1):
        if a.startswith('/'):
            j.noter(f'ARG{i}', a)
            j.noter(f'ARG{i}_DOSSIER', os.path.dirname(a))
    for nom_f in ('port_libre', 'port_udp_libre', 'libre', 'port'):
        f = glob.get(nom_f)
        if callable(f) and not getattr(f, '_gel', False):
            def enveloppe(*args, _f=f, _n=nom_f, **kw):
                p = _f(*args, **kw)
                if isinstance(p, int):
                    j.noter(j.nom_port(), p)
                return p
            enveloppe._gel = True
            glob[nom_f] = enveloppe
    for nom_f in ('comparer',):
        f = glob.get(nom_f)
        if callable(f) and not getattr(f, '_gel', False):
            def comparer(nom, a, b, *args, _f=f, **kw):
                ra, rb = j.juger(nom, a, b)
                return _f(nom, ra, rb, *args, **kw)
            comparer._gel = True
            glob[nom_f] = comparer
    f = glob.get('verifier')
    if callable(f) and not getattr(f, '_gel', False):
        def verifier(nom, cond, *args, _f=f, **kw):
            ra, rb = j.juger(nom, bool(cond), True)
            return _f(nom, ra == rb, *args, **kw)
        verifier._gel = True
        glob['verifier'] = verifier
    return j
