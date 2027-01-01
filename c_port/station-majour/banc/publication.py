# SPDX-License-Identifier: AGPL-3.0-or-later
"""Deux clés indépendantes. La clé de publication ne vit que le temps de l'essai."""
import base64
import json

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

PROJET = Ed25519PrivateKey.generate()
PUBLIQUE = 'ed25519:' + base64.b64encode(PROJET.public_key().public_bytes(
    serialization.Encoding.Raw, serialization.PublicFormat.Raw)).decode()


def publication(m, **autres):
    p = {k: m[k] for k in ('edition', 'version', 'arch', 'size', 'sha256')}
    p.update(severity='normal', archive_size=p['size'], archive_sha256=p['sha256'],
             notes={'fr': ['Mise à jour de la Station.'], 'en': ['Station update.']})
    p.update(autres)
    texte = json.dumps(p, sort_keys=True, separators=(',', ':'), ensure_ascii=False).encode()
    return {'manifest': p, 'signature': 'ed25519:' + base64.b64encode(PROJET.sign(texte)).decode()}
