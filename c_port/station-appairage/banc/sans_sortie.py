"""Lance une commande dans un espace de noms réseau sans sortie (boucle locale seule).

    python3 -I station-appairage/banc/sans_sortie.py commande arg…

À lancer sous `unshare -rn` (fait ici si besoin) : la boucle locale est montée par ioctl
(SIOCSIFFLAGS, sans l'outil `ip`), puis la commande remplace ce processus. Toute connexion vers
une autre adresque que 127.0.0.1/::1 échoue (« Network is unreachable »).
"""
import fcntl
import os
import socket
import struct
import sys

SIOCGIFFLAGS = 0x8913
SIOCSIFFLAGS = 0x8914
IFF_UP = 0x1


def lo_up():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        ifr = struct.pack("16sh", b"lo", 0)
        flags = struct.unpack("16sh", fcntl.ioctl(s.fileno(), SIOCGIFFLAGS, ifr))[1]
        fcntl.ioctl(s.fileno(), SIOCSIFFLAGS, struct.pack("16sh", b"lo", flags | IFF_UP))
    finally:
        s.close()


def main():
    if len(sys.argv) < 2:
        sys.exit("usage : sans_sortie.py commande arg…")
    if os.environ.get("ST_SANS_SORTIE") != "1":
        os.environ["ST_SANS_SORTIE"] = "1"
        os.execvp("unshare", ["unshare", "-rn", sys.executable, "-I", os.path.abspath(__file__)] + sys.argv[1:])
    lo_up()
    os.execvp(sys.argv[1], sys.argv[1:])


main()
