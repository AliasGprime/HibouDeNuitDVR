#!/usr/bin/env python3
"""Fausse caméra RTSP : des images numérotées et datées (sans vraie vidéo), pour essayer le DVR.

fausse_camera.py PORT [--h265] [--ips 30] [--cle 60] [--max 4] [--muette-apres S]
Chemins /stream1 et /stream2, compte essai / essai (Digest).
"""
import argparse, asyncio, base64, hashlib, os, time

a = argparse.ArgumentParser()
a.add_argument('port', type=int)
a.add_argument('--h265', action='store_true')
a.add_argument('--ips', type=int, default=30)
a.add_argument('--cle', type=int, default=60)
a.add_argument('--max', type=int, default=99)
a.add_argument('--taille', type=int, default=7000)
a.add_argument('--muette-apres', type=float, default=0)
a = a.parse_args()
md5 = lambda s: hashlib.md5(s.encode()).hexdigest()
ouverts = 0
SPS = bytes.fromhex('420101016000000300900000030000030078a0') if a.h265 else bytes.fromhex('6764001facd9')
PARAMS = [b'\x40\x01\x0c\x01', SPS, b'\x44\x01\xc1\x72'] if a.h265 else [SPS, b'\x68\xeb\xe3\xcb']


def image(n, cle, taille):
    tete = (bytes([19 << 1, 1]) if cle else bytes([1 << 1, 1])) if a.h265 else (b'\x65' if cle else b'\x41')
    corps = b'HIBO%012x%012x' % (n, int(time.time() * 1000)) + REMPLI[:taille * (8 if cle else 1)]
    x = 0
    for o in corps:
        x = (x * 3 + o) & 255
    return tete + corps + bytes([x | 1])


REMPLI = bytes(1 + b % 255 for b in os.urandom(200000))


def paquets(nal, fin, etat):
    sortie = []
    def p(charge, marque):
        etat['seq'] = (etat['seq'] + 1) & 0xffff
        r = bytes([0x80, 96 | (0x80 if marque else 0)]) + etat['seq'].to_bytes(2, 'big') + etat['ts'].to_bytes(4, 'big') + b'FAUX'
        sortie.append(b'$\0' + (len(r) + len(charge)).to_bytes(2, 'big') + r + charge)
    if len(nal) <= 1400:
        p(nal, fin)
        return sortie
    h = 2 if a.h265 else 1
    morceaux = [nal[i:i + 1390] for i in range(h, len(nal), 1390)]
    for i, m in enumerate(morceaux):
        bord = (0x80 if i == 0 else 0) | (0x40 if i == len(morceaux) - 1 else 0)
        if a.h265:
            t = bytes([(nal[0] & 0x81) | 49 << 1, nal[1], bord | (nal[0] >> 1 & 63)])
        else:
            t = bytes([(nal[0] & 0xE0) | 28, bord | (nal[0] & 31)])
        p(t + m, fin and i == len(morceaux) - 1)
    return sortie


async def video(w, taille):
    etat = {'seq': 0, 'ts': 12345}
    debut, n = time.monotonic(), 0
    while True:
        if a.muette_apres and time.monotonic() - debut > a.muette_apres:
            await asyncio.sleep(3600)
        cle = n % a.cle == 0
        nals = (PARAMS if cle else []) + [image(n, cle, taille)]
        for i, nal in enumerate(nals):
            w.write(b''.join(paquets(nal, i == len(nals) - 1, etat)))
        await w.drain()
        n += 1
        etat['ts'] = (etat['ts'] + 90000 // a.ips) & 0xffffffff
        await asyncio.sleep(max(0, debut + n / a.ips - time.monotonic()))


async def client(r, w):
    global ouverts
    tache, compte, taille = None, False, a.taille
    try:
        while True:
            req = (await r.readuntil(b'\r\n\r\n')).decode()
            lignes = req.split('\r\n')
            methode, url = lignes[0].split(' ')[:2]
            e = {l.split(':', 1)[0].lower(): l.split(':', 1)[1].strip() for l in lignes[1:] if ':' in l}
            def rep(statut, plus='', corps=''):
                w.write(f"RTSP/1.0 {statut}\r\nCSeq: {e.get('cseq', '0')}\r\n{plus}Content-Length: {len(corps)}\r\n\r\n{corps}".encode())
            auth = e.get('authorization', '')
            champ = lambda k: auth.split(k + '="')[1].split('"')[0]
            if not auth or champ('response') != md5(f"{md5('essai:faux:essai')}:abc:{md5(methode + ':' + champ('uri'))}"):
                rep('401 Unauthorized', 'WWW-Authenticate: Digest realm="faux", nonce="abc"\r\n')
                continue
            if methode == 'DESCRIBE':
                if '/stream2' in url:
                    taille = a.taille // 6
                b = [base64.b64encode(p).decode() for p in PARAMS]
                f = f'sprop-vps={b[0]};sprop-sps={b[1]};sprop-pps={b[2]}' if a.h265 else f'packetization-mode=1;sprop-parameter-sets={b[0]},{b[1]}'
                rep('200 OK', 'Content-Type: application/sdp\r\n', f"v=0\r\nm=video 0 RTP/AVP 96\r\na=rtpmap:96 {'H265' if a.h265 else 'H264'}/90000\r\na=fmtp:96 {f}\r\na=control:track1\r\n")
            elif methode == 'SETUP':
                if ouverts >= a.max:
                    rep('453 Not Enough Bandwidth')
                    continue
                ouverts += 1
                compte = True
                rep('200 OK', 'Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\nSession: 1;timeout=60\r\n')
            elif methode == 'PLAY':
                rep('200 OK')
                tache = asyncio.create_task(video(w, taille))
            else:
                rep('200 OK')
    except (asyncio.IncompleteReadError, ConnectionError):
        pass
    finally:
        if tache:
            tache.cancel()
        if compte:
            ouverts -= 1
        w.close()


async def principal():
    s = await asyncio.start_server(client, '0.0.0.0', a.port)
    async with s:
        await s.serve_forever()

asyncio.run(principal())
