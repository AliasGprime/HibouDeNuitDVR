#!/usr/bin/env python3
"""Faux DVR Swann (PROTOCOL.md) : des images numérotées et datées, comme fausse_camera.py. faux_swann.py PORT [CONNEXIONS_MAX]"""
import hashlib, os, socket, struct, sys, threading, time

MAXI = int(sys.argv[2]) if len(sys.argv) > 2 else 99
MAGIE = 0x0ABCDEF0
REMPLI = bytes(1 + b % 255 for b in os.urandom(200000))
hache = lambda s: hashlib.md5(s.encode()).hexdigest().upper()[:31].encode() + b'\0'
ouverts = 0


def image(n, cle, canal):
    corps = b'HIBO%012x%012x' % (n, int(time.time() * 1000)) + REMPLI[:30000 if cle else 2000 + canal]
    x = 0
    for o in corps:
        x = (x * 3 + o) & 255
    d = (b'\0\0\0\1\x67\x42\x00\x1e\x95\0\0\0\1\x68\xce\x3c\x80\0\0\0\1\x65' if cle else b'\0\0\0\1\x41') + corps + bytes([x | 1])
    return d + bytes(-len(d) % 8)


def servir(c):
    global ouverts
    verrou, actifs = threading.Lock(), {}

    def envoyer(cmd, seq, corps, statut=200):
        with verrou:
            c.sendall(struct.pack('<IIIII', MAGIE, cmd, len(corps), seq, statut) + corps)

    def lire(n):
        b = b''
        while len(b) < n:
            d = c.recv(n - len(b))
            if not d:
                raise EOFError
            b += d
        return b

    def diffuser(canal, seq):
        n, t = 0, time.monotonic()
        try:
            while actifs.get(canal) == seq:
                cle = n % 30 == 0
                d = image(n, cle, canal)
                m = b'%d%ddcH264' % (canal % 10, 0 if cle else 1) + struct.pack('<IIII', len(d), 8 if cle else 0, n * 33333 & 0xffffffff, 0) + bytes(8 if cle else 0) + d
                for i in range(0, len(m), 16000):           # les grosses images sont coupées
                    envoyer(3, seq, m[i:i + 16000])
                n += 1
                time.sleep(max(0, t + n / 30 - time.monotonic()))
        except OSError:
            pass

    try:
        while True:
            _, cmd, lon, seq, _ = struct.unpack('<IIIII', lire(20))
            corps = lire(lon)
            if cmd == 1:
                bon = corps[:32] == hache('essai') and corps[32:64] == hache('essai')
                envoyer(1, 0, bytes(1812), 200 if bon else 401)
            elif cmd == 3:
                canal = struct.unpack_from('<I', corps)[0]
                envoyer(3, seq, corps)
                actifs[canal] = seq
                threading.Thread(target=diffuser, args=(canal, seq), daemon=True).start()
            elif cmd == 4:
                actifs.pop(struct.unpack_from('<I', corps)[0], None)
    except (EOFError, OSError):
        pass
    actifs.clear()
    c.close()
    ouverts -= 1


s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(('', int(sys.argv[1])))
s.listen(20)
while True:
    c, _ = s.accept()
    if ouverts >= MAXI:
        c.close()
        continue
    ouverts += 1
    threading.Thread(target=servir, args=(c,), daemon=True).start()
