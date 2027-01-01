# THIS PROJECT WILL PROBABLY BE USELESS TO ANYONE EXCEPT FOR MYSELF. THIS IS A PERSONNAL PROJECT AND VERY SPECIFIC FOR MY OWN STUFF

# HibouDeNuitDVR

Visionneuse en direct pour un vieux DVR Swann **SWDVR-81250H** (modèle interne DVR5208, 8 canaux, vers 2013), pour **Android**, **Windows** et **Linux**. Elle affiche les 8 caméras à 30 i/s, sans délai perceptible.

L'application officielle n'existe qu'en 32 bits et ne s'installe plus sur les téléphones récents. Le client web exige un plugin NPAPI 32 bits qui ne tourne que dans une ancienne version de Firefox. Les applications génériques comme TinyCam ajoutent un tampon et du délai.

## Télécharger
Les trois applications sont publiées ensemble, avec le même numéro de version, dans les [versions GitHub](https://github.com/AliasGprime/HibouDeNuitDVR/releases/latest) :

- **HibouDeNuitDVR.apk** — Android 8.0 ou plus récent.
- **HibouDeNuitDVR.exe** — Windows 10 ou 11, 64 bits. Portable : aucun installateur. Les réglages sont enregistrés dans `HibouDeNuitDVR.ini`, à côté du programme (ou dans `%APPDATA%\HibouDeNuitDVR` si ce dossier est en lecture seule). Le mot de passe y est chiffré avec DPAPI : il ne peut être lu que par ta session Windows.
- **Linux** (CachyOS, Arch, Ubuntu 24.04 ou plus récent, Fedora…, PC 64 bits) — installation en une commande, dans un terminal :

  ```
  curl -fsSL https://github.com/AliasGprime/HibouDeNuitDVR/releases/latest/download/install-linux.sh | sh
  ```

  Le script installe le programme dans `~/.local/bin/hiboudenuitdvr` et l'ajoute au menu des applications, sans droits d'administrateur. Il faut Qt 6, déjà présent avec KDE Plasma (le bureau par défaut de CachyOS) ; s'il manque, le script l'installe avec le gestionnaire de paquets et demande alors le mot de passe administrateur. On peut aussi télécharger `HibouDeNuitDVR-linux-x86_64` à la main, le rendre exécutable et le lancer.

  Les réglages sont dans `~/.config/HibouDeNuitDVR/HibouDeNuitDVR.ini`, lisible seulement par ton compte. Le mot de passe y est encodé, pas chiffré. Pour désinstaller : `~/.local/bin/hiboudenuitdvr --uninstall` (les réglages restent).

## Mises à jour
Au démarrage, chaque application regarde s'il existe une version plus récente sur GitHub et propose de l'installer.

- **Windows** et **Linux** : le programme se télécharge, vérifie l'empreinte SHA-256 publiée par GitHub, se remplace lui-même et redémarre.
- **Android** : l'APK est téléchargé et vérifié de la même façon, puis Android demande de confirmer l'installation. La première fois, Android demande aussi d'autoriser HibouDeNuitDVR à installer des applications, et Play Protect peut proposer d'analyser l'application.

On peut désactiver la vérification dans les réglages, ou ignorer une version précise.

## Fonctionnalités
- Grille de caméras entièrement personnalisable : nombre de colonnes et de rangées, ordre des caméras, caméras agrandies sur plusieurs cases (par exemple la caméra 1 en grand, les autres autour), cases vides.
- Plusieurs dispositions nommées (« Salon », « Écran vertical », « Entrée seulement »…). Chacune peut être liée à l'orientation de l'écran : l'application passe d'elle-même à la disposition « horizontale » ou « verticale » quand l'écran ou la fenêtre change de forme. Par défaut : 4 colonnes à l'horizontale, 2 à la verticale.
- Seules les caméras affichées sont demandées au DVR.
- Toucher ou cliquer une caméra l'affiche seule ; Retour ou Échap revient à la grille. Un réglage permet d'exiger plutôt un double toucher ou un double-clic (pour ne pas agrandir une caméra par accident). Pendant ce temps, les autres caméras ne sont plus demandées au DVR.
- Décodage H.264 sans tampon : chaque image est affichée dès qu'elle est décodée. Si le décodeur prend plus d'environ 330 ms de retard, l'application repart à la prochaine image clé plutôt que d'accumuler du délai.
- Cadence affichée par caméra. Sous Windows et Linux, un réglage masque tous les textes sur les images (noms des caméras et cadence).
- Une seule fenêtre pour ajouter, modifier, renommer, cacher ou supprimer les caméras. Une caméra cachée n'est jamais demandée au DVR et n'utilise aucune bande passante.
- Caméras IP du réseau local (jusqu'à 16) : chacune dans sa case à côté des caméras du DVR, en RTSP, sans passer par le service en ligne du fabricant.
- Zoom dans l'image d'une caméra ou d'un stream affiché seul, à la molette ou avec deux doigts, sans bouger la caméra.
- Réglages d'image d'une caméra Tapo depuis l'application, et débit reçu affiché quand une caméra est seule à l'écran.
- Format d'image au choix pour chaque caméra : d'origine, 4:3, 16:9 ou toute la case, en étirant l'image ou en coupant ses bords.
- Widget « Performances » (Windows et Linux) : une case de la disposition peut afficher l'état de l'ordinateur à la place d'une caméra.
- Reconnexion automatique.
- Windows et Linux : F11 ou double-clic pour le plein écran (en mode double-clic, double-cliquer sur une case vide), clic droit pour le menu, Ctrl+E pour modifier la disposition, Ctrl+1 à 9 pour changer de disposition, position de la fenêtre mémorisée.
- Peu de dépendances : le SDK Android ; les API de Windows (Media Foundation, Direct2D, WinHTTP) ; sous Linux, Qt 6 du système et un FFmpeg réduit au décodeur H.264, intégré au programme.

## Protocole
Le DVR ne parle ni RTSP ni ONVIF. Son protocole propriétaire sur le port TCP 9000 a été décodé à partir d'une capture réseau du plugin officiel. Il est décrit dans **[PROTOCOL.md](PROTOCOL.md)**. D'autres DVR de la même famille, au firmware de même origine, utilisent probablement le même protocole.

## Organisation
| Dossier | Contenu |
|---|---|
| `android/` | Application Android (Kotlin) |
| `windows/` | Application Windows (C++17, Win32) |
| `linux/` | Application Linux (C++17, Qt 6). Elle reprend de `windows/src` le modèle des dispositions et du widget |
| `server/` | Le DVR maison (C++17, Linux sans bureau) : une seule connexion à chaque caméra IP, son image redonnée à tous les appareils. Il reprend la connexion aux caméras de `windows/src` |
| `VERSION` | Numéro de version commun aux trois applications |

## Compiler
**Android** — il faut Android Studio, ou le SDK Android avec un JDK 17 ou plus récent :

```
cd android
gradlew assembleRelease
```

L'APK est produit dans `android/app/build/outputs/apk/release/`. Il est signé avec la clé de débogage de la machine qui compile. Une mise à jour ne s'installe par-dessus l'application existante que si elle est signée avec la même clé.

**Windows** — il faut Visual Studio 2022 ou plus récent, avec la charge de travail « Développement Desktop en C++ » :

```
windows\build.bat
```

Le programme est produit dans `windows\HibouDeNuitDVR.exe`. Il est autonome (bibliothèque C++ liée statiquement). La première compilation fabrique aussi le décodeur H.265 de FFmpeg (code source téléchargé, empreinte vérifiée), ce qui demande WSL avec `sudo apt install make nasm curl xz-utils`, et télécharge le kit WebView2 de Microsoft (empreinte vérifiée). Les licences de ces composants sont dans `windows/THIRD-PARTY.md`.

**Linux** — il faut un compilateur C++, CMake, NASM, curl et les fichiers de développement de Qt 6 (sur Ubuntu : `sudo apt install build-essential cmake nasm curl qt6-base-dev qt6-webengine-dev` ; sur Arch/CachyOS : `sudo pacman -S --needed base-devel cmake nasm curl qt6-base qt6-webengine`) :

```
sh linux/build.sh
```

Le script télécharge le code source de FFmpeg (empreinte vérifiée), le compile avec les seuls décodeurs H.264 et H.265, puis produit `linux/HibouDeNuitDVR-linux-x86_64`. Les versions publiées sont compilées sur Ubuntu 24.04 : le programme demande alors glibc 2.39 et Qt 6.4 ou plus récents, et fonctionne sur les distributions plus récentes (CachyOS et Arch compris). Sous WSL, `HIBOU_BUILD_DIR=~/hibou-build sh linux/build.sh` compile beaucoup plus vite qu'à travers `/mnt`.

**Publier une version** — changer `VERSION`, compiler les trois applications, puis créer sur GitHub une version `vX.Y.Z` qui contient `HibouDeNuitDVR.apk`, `HibouDeNuitDVR.exe`, `HibouDeNuitDVR-linux-x86_64` et `install-linux.sh` (copie de `linux/install.sh`). Ces noms de fichiers sont ceux que cherchent les mises à jour automatiques et la commande d'installation.

## Le DVR maison
Pour un PC sous Debian 13 (ou une autre distribution récente avec systemd), sans bureau. Rien n'est recompressé : un processeur très modeste suffit (mesuré sur un AMD C-60 de 2011, deux caméras et huit appareils : environ 7 % d'un cœur et 5 Mo de mémoire).

Compiler avec `sh server/build.sh` (il faut `build-essential` et `cmake`), copier `server/hibou-dvr`, `server/hibou-dvr.service` et `server/install.sh` dans un même dossier du PC, puis :

```
sudo sh install.sh
sudo hibou-dvr configurer
```

La deuxième commande demande l'identifiant et le mot de passe du DVR, puis les caméras, et essaie chacune. `sudo hibou-dvr configurer` sert aussi à les changer, et `hibou-dvr etat` montre ce que le DVR reçoit et combien d'appareils regardent.

- Le DVR démarre avec le PC, sous son propre compte sans droits. Il se reconnecte seul à une caméra coupée ou muette, et systemd le relance s'il plante ou se fige.
- Les mots de passe des caméras sont dans `/etc/hibou-dvr/hibou-dvr.conf`, lisible seulement par ce compte. Le mot de passe du DVR n'y est pas, seulement son empreinte.
- Un nouvel appareil reçoit tout de suite la dernière image clé. Un appareil trop lent saute des images sans gêner les autres.
- Il écoute en RTSP sur le port 8554 et ne répond qu'au réseau local. Ne pas ouvrir ce port sur Internet : la vidéo n'y est pas chiffrée.
- Un DVR Swann s'ajoute dans le même questionnaire (marque 4) : une seule connexion à lui, pour toutes ses caméras.

Essais, avec de fausses caméras et sans rien installer : `python3 server/tests/essais.py server/build`.

## Utilisation
Au premier lancement, cliquer (ou toucher) le texte au milieu de l'écran ouvre « Gestion des caméras ». Ensuite, le menu est au clic droit sous Windows et Linux, et à la roue dentée en bas à droite sur Android.

**Gestion des caméras** — toutes les caméras dans une seule liste : chacune de celles du DVR Swann, les caméras IP, les streams et le relais.

- **Ajouter…** : une caméra IP, un DVR Swann, un relais (toutes ses caméras d'un coup, avec leur adresse) ou un stream live.
- **Éditer…** : l'adresse, le port, l'identifiant et le mot de passe ; pour une caméra du Swann, les réglages de tout le DVR ; pour un stream, son lien. L'adresse et le mot de passe d'une caméra venue du relais suivent ce qui est réglé sur lui.
- **Supprimer** : la caméra quitte l'application. Le relais, lui, la garde : Ajouter → Un relais la remet.
- **Renommer…**
- **Cacher / Afficher** : une caméra cachée reste dans la liste, mais n'est dans aucune disposition et n'est plus demandée.

**Modifier la disposition** — sur Android : roue dentée → Modifier la disposition ; sur Windows et Linux : clic droit → Modifier la disposition (ou Ctrl+E). Une barre apparaît en haut de l'écran :

- glisser une caméra sur une autre pour les échanger, ou sur une case vide pour l'y déplacer ;
- glisser le coin bleu ◢ d'une caméra pour l'agrandir ; les caméras recouvertes se déplacent dans les cases libres (ajouter une rangée s'il n'y a pas assez de place) ;
- × retire une caméra de la disposition ; toucher une case vide pour en ajouter une ;
- − / + pour le nombre de colonnes et de rangées ;
- « Auto » choisit l'orientation liée à la disposition (horizontale, verticale ou aucune) ;
- le bouton « Disposition » permet de changer de disposition, d'en créer une nouvelle (copie de l'actuelle), de la renommer ou de la supprimer.

Tout est enregistré dès qu'on touche « Terminé ».

**Format des images** — menu → Format des images, puis une caméra ou « Toutes les caméras » ; sous Windows et Linux, un clic droit sur une caméra propose directement son format. « Étirer » montre toute l'image mais la déforme ; « remplir » garde les proportions et coupe ce qui dépasse. « Toute la case » ne laisse aucune bande noire. Seul l'affichage change, pas les réglages du DVR ni des caméras.

**Orientation des images** — même menu, pour une caméra fixée à l'envers ou sur le côté : tourner à droite, à l'envers ou tourner à gauche. Les flèches d'une caméra motorisée suivent l'image telle qu'elle est affichée.

**Caméras IP** — Gestion des caméras → Ajouter → Une caméra IP, puis un nom, la marque, l'adresse de la caméra, son identifiant et son mot de passe. Pour une Tapo (TP-Link), c'est le compte créé dans la caméra, pas celui de TP-Link. Pour une autre marque que Tapo ou XiongMai (applications iCSee, XMEye…), indiquer le chemin RTSP (il est dans la documentation de la caméra). La vidéo peut être en H.264 ou en H.265, sans rien installer de plus. Dans le routeur, réserver l'adresse de la caméra pour qu'elle ne change pas.

**Relais** — une caméra IP n'accepte que quelques appareils à la fois. Un vieux PC sous Linux, toujours allumé, peut s'y connecter une seule fois et redonner l'image à tout le monde (voir « Le DVR maison »). Gestion des caméras → Ajouter → Un relais, puis l'adresse de ce PC, l'identifiant et le mot de passe choisis sur lui. Ses caméras s'ajoutent toutes, et la liste suit ensuite les changements faits sur lui ; il l'envoie chiffrée, avec les adresses et les mots de passe. Si le relais ne répond pas, ou ne connaît pas une caméra, l'application va la chercher directement, puis revient à lui dès qu'il répond. Les flèches et les réglages d'une caméra lui parlent toujours directement. Une caméra affichée seule indique en haut « relais » ou « lien direct ».

Sur Android, avec un relais, la qualité des caméras IP se choisit toute seule : la meilleure par le relais, l'image réduite en lien direct. L'image du DVR Swann est la même dans les deux cas.

**Streams live** — Gestion des caméras → Ajouter → Un stream live, puis coller le lien d'une vidéo YouTube ou d'une caméra Angelcam (`https://v.angelcam.com/iframe?v=…`) . Un direct joue en direct, une autre vidéo recommence sans fin, toujours sans le son. S'il reste bloqué, clic droit dessus (appui long sous Android) → « Actualiser le stream » le relance. On peut en ajouter plusieurs, les déplacer, les agrandir et les retirer d'une disposition (×) comme une caméra : ils restent dans la liste. Chaque disposition a ses propres cases : un stream ajouté à la disposition verticale n'est pas dans l'horizontale, mais une case vide de celle-ci le propose. La lecture passe par le lecteur officiel du site, affiché par WebView2 (Microsoft Edge, présent dans Windows 11), Android System WebView ou, sous Linux, Qt WebEngine (s'il manque, cliquer la case du stream propose de l'installer, avec le mot de passe demandé par le système ; sans lui, le reste de l'application fonctionne) : une vidéo que son propriétaire interdit de lire hors de YouTube ne s'affiche pas, et YouTube peut montrer des publicités. Sous Windows, son cache est dans `%LOCALAPPDATA%\HibouDeNuitDVR`.

**Zoom dans l'image** — afficher une caméra ou un stream seul, puis tourner la molette ou garder enfoncées les touches + et − (Windows et Linux), ou écarter deux doigts (Android). Glisser l'image pour la déplacer. De retour à la grille, la petite image montre toujours la partie agrandie, même après avoir fermé l'application. Pour revoir l'image entière : reculer le zoom, ou menu → « Image entière ». Ce zoom est numérique : il agrandit l'image reçue et ne bouge pas la caméra, ce qui permet de viser plus finement qu'avec les moteurs.

**Tourner et changer de lentille** (caméras XiongMai motorisées à deux lentilles) — afficher la caméra IP seule : les boutons apparaissent en bas à gauche. Sous Windows et Linux, bouger la souris les fait apparaître.

- Les flèches (ou les touches fléchées) tournent la caméra tant qu'on les garde enfoncées. Le bouton au milieu, ou la touche V, choisit leur vitesse : « Rapide », « Lent » ou « Fin » (un petit pas par toucher).
- + et − agrandissent l'image dans l'application, sans utiliser le zoom de la caméra.
- « Proche » et « Large », ou la touche L, changent de lentille. La caméra n'a pas de commande directe pour ça : l'application passe par les crans de son zoom, ce qui prend quelques secondes, et une dizaine la toute première fois. Plusieurs appareils peuvent s'en servir. Si la lentille affichée n'est pas celle du bouton bleu, parce qu'un autre appareil l'a changée, appuyer sur la lentille voulue ; si une autre application que HibouDeNuitDVR a zoomé, appuyer une deuxième fois.

Les commandes passent par le port 34567 de la caméra, sur le réseau local ; ne pas ouvrir ce port sur Internet.

**Régler une caméra Tapo** — afficher la caméra seule, puis « Réglages de la caméra » (ou la touche R sous Windows et Linux) : images par seconde, débit, taille, type de débit, qualité, contraste, netteté, couleur, WDR, balance des blancs, jour ou nuit, caméra fixée à l'envers. Chaque changement est envoyé tout de suite à la caméra, et un réglage qu'elle n'a pas gardé passe en rouge. La luminosité (Windows et Linux) est faite par l'application, donc propre à chaque appareil. L'application parle directement à la caméra (port 443 du réseau local, à ne pas ouvrir sur Internet), sans compte TP-Link. Vérifié sur une Tapo C110 ; d'autres modèles peuvent en offrir moins.

L'application ne se connecte qu'à l'adresse indiquée, mais elle n'empêche pas la caméra de joindre les serveurs de son fabricant : pour cela, bloquer l'accès Internet de la caméra dans le routeur. Le mot de passe RTSP circule sans chiffrement sur le réseau local.

**Widget « Performances »** (Windows et Linux) — il n'est pas affiché par défaut. Pour l'ajouter : modifier la disposition, cliquer une case vide, puis « Widget « Performances » » ; ou cocher le widget dans les réglages. Il se déplace, s'agrandit et se retire comme une caméra ; le décocher dans les réglages le retire de toutes les dispositions. Clic droit → Widget Performances… permet de choisir ce qu'il affiche :

- utilisation, température et fréquence du CPU ; mémoire RAM ;
- utilisation, mémoire, température et consommation de la carte graphique ;
- débit réseau, espace du disque système ;
- barres de progression de 0 à 100 % sous les pourcentages.

Dans la même fenêtre, glisser une ligne (ou les boutons « Monter » et « Descendre ») change l'ordre d'affichage, et « Couleur du fond… » change la couleur du widget (noir par défaut).

Les valeurs passent à l'orange, puis au rouge, quand elles sont élevées. « n/d » veut dire que l'ordinateur ne fournit pas cette information :

- **Température du CPU sous Windows** : Windows ne la donne pas sans pilote spécial. Le widget la lit quand [HWiNFO](https://www.hwinfo.com/) (avec l'option « Shared Memory Support ») ou [Core Temp](https://www.alcpu.com/CoreTemp/) est ouvert. Sous Linux, elle vient directement du système.
- **Carte graphique** : NVIDIA sur les deux systèmes ; les autres marques par les compteurs de Windows (sans la consommation), et AMD par le pilote `amdgpu` sous Linux. Les puces Intel ne sont pas prises en charge sous Linux.

Le protocole du DVR n'est pas chiffré : à n'utiliser que sur un réseau local de confiance, ou à travers un VPN.

## Avertissement
Projet indépendant, sans lien avec Swann.
