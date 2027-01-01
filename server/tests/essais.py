#!/usr/bin/env python3
"""Essais du DVR avec de fausses caméras, sans rien toucher d'autre. essais.py DOSSIER_COMPILATION [nom…]

Chaque essai a ses propres ports et son dossier : ils tournent tous en même temps (environ une minute).
"""
import concurrent.futures, hashlib, hmac, json, os, re, signal, socket, subprocess, sys, tempfile, time

ICI = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.abspath(sys.argv[1])
md5 = lambda s: hashlib.md5(s.encode()).hexdigest()


class Banc:
    def __init__(self, base):
        self.base, self.proc, self.dossier = base, [], tempfile.mkdtemp(prefix='hibou-essai-')
        self.port = base
        self.serveur = None
        open(self.dossier + '/journal', 'w').close()

    def camera(self, n, *options):
        p = subprocess.Popen([sys.executable, ICI + '/fausse_camera.py', str(self.base + n), *map(str, options)], stderr=subprocess.DEVNULL)
        self.proc.append(p)
        return p

    def swann(self, n, *options):
        p = subprocess.Popen([sys.executable, ICI + '/faux_swann.py', str(self.base + n), *map(str, options)], stderr=subprocess.DEVNULL)
        self.proc.append(p)
        return p

    def regler(self, cameras, swann=None):
        s = f"port={self.port}\nidentifiant=hibou\nempreinte={md5('hibou:HibouDeNuitDVR:secret-essai')}\n"
        for hote, n in cameras:
            s += f"[camera]\nnom=Cam {n}\nmarque=tapo\nadresse={hote}\nport={self.base + n}\nidentifiant=essai\nmot_de_passe=essai\n"
        if swann:
            s += f"[camera]\nnom=Swann\nmarque=swann\nadresse=127.0.0.3\nport={self.base + swann}\ncanaux=8\nidentifiant=essai\nmot_de_passe=essai\n"
        with open(self.dossier + '/conf', 'w') as f:
            f.write(s)

    def servir(self):
        self.journal = open(self.dossier + '/journal', 'a')
        self.serveur = subprocess.Popen([BIN + '/hibou-dvr', 'servir', self.dossier + '/conf', self.dossier + '/etat'], stdout=self.journal)
        self.proc.append(self.serveur)

    def attendre(self, flux):
        """Le DVR reçoit toutes ses caméras."""
        fin = time.time() + 15
        while open(self.dossier + '/journal').read().count('image reçue') < flux:
            assert time.time() < fin, 'caméras absentes'
            time.sleep(0.1)

    def client(self, hote, n, secondes, petit=0, relais='127.0.0.1', mdp='secret-essai', cachee=-9):
        p = subprocess.Popen([BIN + '/faux-client', relais, str(self.port), 'hibou', mdp, hote, str(self.base + n), str(petit), str(secondes), str(cachee)],
                             stdout=subprocess.PIPE, text=True)
        self.proc.append(p)
        return p

    def appareils(self):
        """Combien d'appareils passent vraiment par le DVR, d'après lui."""
        return sum(int(n) for n in re.findall(r'(\d+) appareil', open(self.dossier + '/etat').read()))

    def memoire(self):
        return int(re.search(r'VmRSS:\s+(\d+)', open(f'/proc/{self.serveur.pid}/status').read()).group(1))

    def cpu(self):
        v = open(f'/proc/{self.serveur.pid}/stat').read().split()
        return (int(v[13]) + int(v[14])) / os.sysconf('SC_CLK_TCK')

    def fin(self):
        for p in self.proc:
            if p.poll() is None:
                p.kill()
            p.wait()


def lignes(p):
    return [json.loads(l) for l in p.communicate()[0].splitlines()]


def verifier(l, ips=30, debut=3, fin=None):
    """Aucune image abîmée ni manquante, cadence tenue entre deux secondes."""
    m = l[debut:fin]
    assert l[-1]['abimees'] == 0 and l[-1]['trous'] == 0, l[-1]
    moyenne = sum(x['images'] for x in m) / len(m)
    assert abs(moyenne - ips) < 2, (moyenne, m)
    return sum(x['retard'] for x in m) / len(m)


def plusieurs(b):
    """Deux caméras (H.264, H.265), douze appareils."""
    b.camera(1)
    b.camera(2, '--h265', '--ips', 12, '--cle', 24, '--taille', 20000)
    b.regler([('127.0.0.1', 1), ('127.0.0.2', 2)])
    b.servir()
    b.attendre(4)
    cpu = b.cpu()
    c1 = [b.client('127.0.0.1', 1, 20, i % 2) for i in range(6)]
    c2 = [b.client('127.0.0.2', 2, 20, i % 2) for i in range(6)]
    direct = b.client('127.0.0.1', 1, 20, relais='-')
    time.sleep(12)
    assert b.appareils() == 12, b.appareils()
    r1 = [verifier(lignes(p)) for p in c1]
    l2 = [lignes(p) for p in c2]
    r2 = [verifier(l, 12) for l in l2]
    rd = verifier(lignes(direct))
    prem = max(l[-1]['premiere'] for l in l2)
    assert prem < 0.5, prem
    assert max(r1 + r2) < rd + 15, (r1, r2, rd)
    return f'retard {max(r1 + r2):.1f} ms contre {rd:.1f} en direct, première image {prem:.2f} s, processeur {(b.cpu() - cpu) / 20 * 100:.1f} %, mémoire {b.memoire()} ko'


def lent(b):
    """Un appareil trop lent et un autre qui ne lit plus rien ne gênent pas les autres."""
    b.camera(1, '--taille', 30000)
    b.regler([('127.0.0.1', 1)])
    b.servir()
    b.attendre(2)
    def ouvrir():
        s = socket.create_connection(('127.0.0.1', b.port))
        def q(m, url, plus=''):
            s.sendall(f'{m} {url} RTSP/1.0\r\nCSeq: 1\r\n{plus}\r\n'.encode())
            return s.recv(4096).decode('latin1')
        u = f'rtsp://127.0.0.1:{b.port}/127.0.0.1/1'
        nonce = re.search('nonce="(\\w+)"', q('DESCRIBE', u)).group(1)
        r = md5(f"{md5('hibou:HibouDeNuitDVR:secret-essai')}:{nonce}:{md5('DESCRIBE:' + u)}")
        assert ' 200 ' in q('DESCRIBE', u, f'Authorization: Digest username="hibou", realm="x", nonce="{nonce}", uri="{u}", response="{r}"\r\n')
        assert ' 200 ' in q('SETUP', u + '/trackID=0', 'Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n')
        s.sendall(f'PLAY {u} RTSP/1.0\r\nCSeq: 1\r\n\r\n'.encode())
        return s
    tortue, mort = ouvrir(), ouvrir()
    bons = [b.client('127.0.0.1', 1, 35) for _ in range(3)]
    time.sleep(6)
    assert b.appareils() == 5, b.appareils()
    avant = b.memoire()
    fin, lu = time.time() + 26, 0
    while time.time() < fin:
        lu += len(tortue.recv(20000))
        time.sleep(0.1)
    apres = b.memoire()
    for p in bons:
        r = verifier(lignes(p))
    assert apres - avant < 15000, (avant, apres)
    mort.settimeout(5)
    try:
        while mort.recv(1 << 20):
            pass
        ferme = True
    except ConnectionError:
        ferme = True
    except socket.timeout:
        ferme = False
    assert ferme, "l'appareil muet est encore servi"
    return f'les autres : retard {r:.1f} ms ; le lent a reçu {lu // 1000} ko ; mémoire {avant} puis {apres} ko'


def coupure(b):
    """La caméra s'éteint puis revient."""
    cam = b.camera(1)
    b.regler([('127.0.0.1', 1)])
    b.servir()
    b.attendre(2)
    p = b.client('127.0.0.1', 1, 45)
    time.sleep(8)
    cam.kill()
    time.sleep(12)
    b.camera(1)
    l = lignes(p)
    verifier(l, debut=2, fin=7)
    assert sum(x['images'] for x in l[10:18]) == 0
    retour = next(i for i in range(20, 45) if l[i]['images']) - 20
    verifier(l, debut=20 + retour + 2)
    assert retour <= 8, retour
    return f"image revenue environ {retour} s après la caméra"


def redemarrage(b):
    """Le DVR redémarre, puis disparaît (les appareils vont à la caméra), puis revient."""
    b.camera(1)
    b.regler([('127.0.0.1', 1)])
    b.servir()
    b.attendre(2)
    p = b.client('127.0.0.1', 1, 56)
    time.sleep(6)
    b.serveur.terminate(); assert b.serveur.wait(5) == 0
    b.servir()                                          # t = 6
    time.sleep(12)
    b.serveur.kill(); b.serveur.wait()                  # t = 18
    time.sleep(14)
    b.servir()                                          # t = 32
    time.sleep(21)
    avec = b.appareils()                                # t = 53
    l = lignes(p)
    a = next(i for i in range(7, 56) if l[i]['images'] > 20) - 6
    c = next(i for i in range(19, 56) if l[i]['images'] > 20) - 18
    assert a <= 6 and c <= 10, (a, c)
    assert sum(x['images'] for x in l[28:31]) > 80, l[28:31]
    assert avec == 1, avec
    verifier(l, debut=53)
    return f'redémarrage : {a} s ; DVR absent : image directe après {c} s, puis retour au DVR'


def refus(b):
    """Mauvais mot de passe, caméra inconnue du DVR, caméra pleine, mot de passe de caméra refusé."""
    b.camera(1, '--max', 2)
    b.camera(2)
    b.regler([('127.0.0.1', 1)])
    b.servir()
    b.attendre(2)
    faux = b.client('127.0.0.1', 1, 6, mdp='mauvais')
    inconnue = b.client('127.0.0.2', 2, 25)
    nombreux = [b.client('127.0.0.1', 1, 10, i % 2) for i in range(4)]
    l = lignes(faux)
    assert l[-1]['etat'].startswith('3 ') and not any(x['images'] for x in l), l[-1]
    for p in nombreux:
        verifier(lignes(p))
    verifier(lignes(inconnue), debut=2)                 # en direct, sans interruption
    j = open(b.dossier + '/journal').read()
    assert 'essai' not in j.replace('hibou-essai', ''), 'un mot de passe dans le journal'
    return 'refus net, caméra inconnue en direct sans coupure, 4 appareils sur une caméra qui en accepte 2'


def muette(b):
    """La caméra reste connectée mais n'envoie plus rien."""
    b.camera(1, '--muette-apres', 12)
    b.regler([('127.0.0.1', 1)])
    b.servir()
    b.attendre(2)
    p = b.client('127.0.0.1', 1, 55)
    l = lignes(p)
    total = sum(x['images'] for x in l)
    assert total > 2 * 12 * 30 * 0.8 and l[-1]['trous'] == 0, total
    return f'nouvelle connexion toute seule, {total} images en 55 s'


def swann(b):
    """Seize appareils sur les huit caméras d'un Swann qui n'accepte qu'une connexion, puis le Swann s'éteint et revient."""
    s = b.swann(1, 1)
    b.regler([], 1)
    b.servir()
    b.attendre(8)
    c = [b.client('127.0.0.3', 1, 45, f'c{1 + i % 8}') for i in range(16)]
    time.sleep(12)
    assert b.appareils() == 16, b.appareils()
    s.kill(); s.wait()                                  # t = 12
    time.sleep(8)
    b.swann(1, 1)                                       # t = 20
    l = [lignes(p) for p in c]
    r = max(verifier(x, debut=2, fin=10) for x in l)
    assert all(x[-1]['relais'] == 1 for x in l)
    retour = max(next(i for i in range(20, 45) if x[i]['images'] > 20) for x in l) - 20
    assert retour <= 9, retour
    for x in l:
        verifier(x, debut=32)
    return f"retard {r:.1f} ms, première image {max(x[-1]['premiere'] for x in l):.2f} s, revenu {retour} s après le Swann, mémoire {b.memoire()} ko"


def swann_repli(b):
    """Le DVR disparaît : les caméras du Swann sont prises sur lui, puis de nouveau par le DVR. Et un DVR qui ne connaît pas ce Swann."""
    b.swann(1)
    b.camera(2)
    b.regler([('127.0.0.1', 2)], 1)
    b.servir()
    b.attendre(10)
    p = [b.client('127.0.0.3', 1, 48, f'c{n}') for n in (1, 5)]
    inconnu = b.client('127.0.0.4', 1, 10, 'c2')
    direct = b.client('127.0.0.3', 1, 10, 'c3', relais='-')
    time.sleep(12)
    b.serveur.kill(); b.serveur.wait()                  # t = 12
    time.sleep(13)
    b.servir()                                          # t = 25
    for q in (inconnu, direct):
        x = lignes(q)
        verifier(x, debut=3)
        assert x[-1]['relais'] == 0, x[-1]
    for x in [lignes(q) for q in p]:
        verifier(x, debut=2, fin=10)
        assert x[9]['relais'] == 1 and x[23]['relais'] == 0 and x[-1]['relais'] == 1, x
        assert sum(y['images'] for y in x[21:24]) > 80, x[21:24]
        verifier(x, debut=40)
    return 'repli sur le Swann puis retour au DVR, Swann inconnu du DVR pris en direct'


def swann_cachee(b):
    """DVR absent : une caméra du Swann cachée puis remontrée. Le Swann est déjà connecté, et l'état affiché doit le dire."""
    b.swann(1)
    l = lignes(b.client('127.0.0.3', 1, 16, 'c1', cachee=7))
    assert l[5]['etat'].startswith('1 ') and sum(x['images'] for x in l[8:9]) == 0, l
    verifier(l, debut=12)
    assert l[-1]['etat'].startswith('1 '), 'images reçues, mais état ' + l[-1]['etat']
    return 'image et état de retour'


def liste(b):
    """Les caméras du relais données à un appareil : chiffrées, et seulement avec le bon mot de passe."""
    b.camera(1)
    b.regler([('127.0.0.1', 1), ('127.0.0.2', 2)], 3)
    with open(b.dossier + '/conf', 'a') as f:
        f.write('[camera]\nnom=Été = « 4 »\nmarque=autre\nadresse=127.0.0.9\nport=8000\nidentifiant=moi\nmot_de_passe= espace=et égal \nchemin=/live/ch0\nchemin_reduit=\n')
    b.servir()
    time.sleep(1)
    def demander(port, mdp='secret-essai'):
        r = subprocess.run([BIN + '/faux-client', 'liste', '127.0.0.1', str(port), 'hibou', mdp], capture_output=True, text=True, timeout=20).stdout.splitlines()
        return r[0], r[1:]
    code, l = demander(b.port)
    attendu = [f'Cam 1|tapo|127.0.0.1|{b.base + 1}|essai|essai||0', f'Cam 2|tapo|127.0.0.2|{b.base + 2}|essai|essai||0',
               f'Swann|swann|127.0.0.3|{b.base + 3}|essai|essai||8', 'Été = « 4 »|autre|127.0.0.9|8000|moi| espace=et égal |/live/ch0|0']
    assert code == '0' and l == attendu, (code, l)
    assert demander(b.port, 'mauvais') == ('2', []) and demander(b.base + 15) == ('1', [])
    # The same by hand, with other code: nothing readable on the wire, and nothing at all without the login.
    cle, nombre = md5('hibou:HibouDeNuitDVR:secret-essai'), 'ab' * 16
    s = socket.create_connection(('127.0.0.1', b.port), timeout=5)
    u = f'rtsp://127.0.0.1:{b.port}/'
    def q(plus=''):
        s.sendall(f'GET_PARAMETER {u} RTSP/1.0\r\nCSeq: 1\r\nX-Hibou-Cameras: {nombre}\r\n{plus}\r\n'.encode())
        r = b''
        while b'\r\n\r\n' not in r:
            r += s.recv(65536)
        t, c = r.split(b'\r\n\r\n', 1)
        n = re.search(rb'Content-Length: (\d+)', t)
        while n and len(c) < int(n.group(1)):
            c += s.recv(65536)
        return t.decode(), c
    t, c = q()
    nonce = re.search('nonce="(\\w+)"', t).group(1)
    assert ' 401 ' in t and not c, t
    t, c = q(f'Authorization: Digest username="hibou", realm="x", nonce="{nonce}", uri="{u}", response="{md5(cle + ":" + nonce + ":" + md5("GET_PARAMETER:" + u))}"\r\n')
    h = lambda k, m: hmac.new(k, m.encode() if isinstance(m, str) else m, hashlib.sha256).digest()
    brut = bytes.fromhex(c.decode())
    assert ' 200 ' in t and b'essai' not in brut and b'127.0' not in brut
    k = h(cle.encode(), f'hibou-cameras|{nonce}|{nombre}')
    cache = brut[32:]
    assert h(h(k, 'sceau'), cache) == brut[:32]
    masque = b''.join(h(h(k, 'chiffre'), str(i)) for i in range(len(cache) // 32 + 1))
    clair = bytes(x ^ y for x, y in zip(cache, masque)).decode()
    assert clair.count('[camera]') == 4 and 'mot_de_passe= espace=et égal \n' in clair, clair
    return f'4 caméras, {len(c)} caractères, rien de lisible en route'


def longtemps(b, secondes):
    """Mémoire sur la durée, avec des appareils qui vont et viennent."""
    b.camera(1)
    b.camera(2, '--h265', '--ips', 12, '--cle', 24, '--taille', 20000)
    b.regler([('127.0.0.1', 1), ('127.0.0.2', 2)])
    b.servir()
    time.sleep(5)
    fin, n, mem = time.time() + secondes, 0, []
    while time.time() < fin:
        c = [b.client(f'127.0.0.{1 + i % 2}', 1 + i % 2, 20, i // 2 % 2) for i in range(6)]
        for i, p in enumerate(c):
            verifier(lignes(p), 12 if i % 2 else 30)
        n += 6
        assert b.appareils() > 0
        mem.append(b.memoire())
        print(f'longtemps : {n} connexions, mémoire {mem[-1]} ko, processeur {b.cpu():.1f} s', flush=True)
    return f'mémoire {mem[0]} au début, {mem[-1]} à la fin, {max(mem)} au plus'


if __name__ == '__main__':
    if sys.argv[2:3] == ['longtemps']:
        b = Banc(21000)
        try:
            print(longtemps(b, int(sys.argv[3])))
        finally:
            b.fin()
        sys.exit()
    essais = [f for f in (plusieurs, lent, coupure, redemarrage, refus, muette, swann, swann_repli, swann_cachee, liste) if not sys.argv[2:] or f.__name__ in sys.argv[2:]]
    def lancer(i):
        b = Banc(20000 + 20 * i)
        try:
            return True, essais[i](b)
        except Exception as e:
            return False, f'{type(e).__name__} {str(e)[:900]}\n' + open(b.dossier + '/journal').read()[-800:]
        finally:
            b.fin()
    ok = True
    with concurrent.futures.ThreadPoolExecutor(len(essais)) as ex:
        for f, (bon, texte) in zip(essais, ex.map(lancer, range(len(essais)))):
            ok &= bon
            print('OK    ' if bon else 'ÉCHEC ', f.__name__, ':', texte, flush=True)
    sys.exit(0 if ok else 1)
