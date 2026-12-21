"""Faux caster NTRIP du banc d'installation de la Station C (127.0.0.1 seulement).

    python3 -I faux_caster.py <port> <fichier.json>

Reçoit les sources (NTRIP 1 `SOURCE <mot> /<point>` ou NTRIP 2 `POST /<point>`), répond
`ICY 200 OK` (v1) ou `HTTP/1.1 200 OK` (v2), puis lit le flux : octets, trames RTCM à CRC juste
et types de messages par point de montage, connexions comptées. Le relevé est réécrit chaque
seconde dans <fichier.json>. Le mot de passe reçu n'est ni gardé ni écrit (seule sa présence).
Outil d'essai : n'ouvre aucune connexion sortante."""
import json
import os
import socket
import sys
import threading
import time


def crc24q(data):
    crc = 0
    for b in data:
        crc ^= b << 16
        for _ in range(8):
            crc <<= 1
            if crc & 0x1000000:
                crc ^= 0x1864CFB
    return crc & 0xFFFFFF


ETAT = {}
VERROU = threading.Lock()


def point(nom):
    return ETAT.setdefault(nom, {'connexions': 0, 'octets': 0, 'trames': 0, 'crc_faux': 0, 'types': {},
                                 'mot_de_passe_recu': False, 'derniere_ms': 0})


def servir(c):
    c.settimeout(30)
    h = b''
    while b'\r\n\r\n' not in h and b'\n\n' not in h and len(h) < 8192:
        x = c.recv(4096)
        if not x:
            return
        h += x
    tete, _, reste = h.partition(b'\r\n\r\n')
    premiere = tete.split(b'\r\n')[0].decode('latin-1').split()
    if len(premiere) >= 3 and premiere[0] == 'SOURCE':
        nom, mdp, v2 = premiere[2].lstrip('/'), premiere[1] != '', False
    elif len(premiere) >= 2 and premiere[0] == 'POST':
        nom, mdp, v2 = premiere[1].lstrip('/'), b'authorization:' in tete.lower(), True
    else:
        c.sendall(b'HTTP/1.1 400 Bad Request\r\n\r\n')
        return
    with VERROU:
        p = point(nom)
        p['connexions'] += 1
        p['mot_de_passe_recu'] = mdp
    c.sendall(b'HTTP/1.1 200 OK\r\n\r\n' if v2 else b'ICY 200 OK\r\n')
    tampon = bytearray(reste)
    while True:
        try:
            x = c.recv(65536)
        except OSError:
            return
        if not x:
            return
        tampon += x
        with VERROU:
            p['octets'] += len(x)
            p['derniere_ms'] = int(time.time() * 1000)
            # v2 : le corps est découpé en morceaux ; on cherche les trames dans le flux brut.
            while True:
                i = tampon.find(0xD3)
                if i < 0:
                    tampon.clear()
                    break
                del tampon[:i]
                if len(tampon) < 3:
                    break
                n = ((tampon[1] & 3) << 8) | tampon[2]
                if len(tampon) < n + 6:
                    break
                trame = bytes(tampon[:n + 6])
                if crc24q(trame[:n + 3]) == int.from_bytes(trame[n + 3:n + 6], 'big') and n >= 2:
                    t = (trame[3] << 4) | (trame[4] >> 4)
                    p['trames'] += 1
                    p['types'][str(t)] = p['types'].get(str(t), 0) + 1
                    del tampon[:n + 6]
                else:
                    p['crc_faux'] += 1
                    del tampon[:1]


def ecrire(chemin):
    while True:
        time.sleep(1)
        with VERROU:
            texte = json.dumps(ETAT, sort_keys=True)
        tmp = chemin + '.tmp'
        with open(tmp, 'w') as f:
            f.write(texte)
        os.replace(tmp, chemin)


def main():
    port, chemin = int(sys.argv[1]), sys.argv[2]
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('127.0.0.1', port))
    s.listen(16)
    threading.Thread(target=ecrire, args=(chemin,), daemon=True).start()
    while True:
        c, _ = s.accept()
        threading.Thread(target=lambda c=c: (servir(c), c.close()), daemon=True).start()


if __name__ == '__main__':
    main()
