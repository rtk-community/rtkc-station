# SPDX-License-Identifier: AGPL-3.0-or-later
"""Empreinte d'un mot de passe, au format de secrets/ui-password."""
import base64
import hashlib


def empreinte(mdp):
    sel = b"sel-de-l-essai-1"
    h = hashlib.pbkdf2_hmac("sha256", mdp.encode(), sel, 100000)
    return f"pbkdf2-sha256$100000${base64.b64encode(sel).decode()}${base64.b64encode(h).decode()}\n"
