# HibouDeNuitDVR

Visionneuse en direct pour un vieux DVR Swann **SWDVR-81250H** (modèle interne DVR5208, 8 canaux, vers 2013), pour **Android** et **Windows**. Elle affiche les 8 caméras à 30 i/s, sans délai perceptible.

L'application officielle n'existe qu'en 32 bits et ne s'installe plus sur les téléphones récents. Le client web exige un plugin NPAPI 32 bits qui ne tourne que dans une ancienne version de Firefox. Les applications génériques comme TinyCam ajoutent un tampon et du délai.

## Télécharger
Les deux applications sont publiées ensemble, avec le même numéro de version, dans les [versions GitHub](https://github.com/AliasGprime/HibouDeNuitDVR/releases/latest) :

- **HibouDeNuitDVR.apk** — Android 8.0 ou plus récent.
- **HibouDeNuitDVR.exe** — Windows 10 ou 11, 64 bits. Portable : aucun installateur. Les réglages sont enregistrés dans `HibouDeNuitDVR.ini`, à côté du programme (ou dans `%APPDATA%\HibouDeNuitDVR` si ce dossier est en lecture seule). Le mot de passe y est chiffré avec DPAPI : il ne peut être lu que par ta session Windows.

## Mises à jour
Au démarrage, chaque application regarde s'il existe une version plus récente sur GitHub et propose de l'installer.

- **Windows** : le programme se télécharge, vérifie l'empreinte SHA-256 publiée par GitHub, se remplace lui-même et redémarre.
- **Android** : l'APK est téléchargé et vérifié de la même façon, puis Android demande de confirmer l'installation. La première fois, Android demande aussi d'autoriser HibouDeNuitDVR à installer des applications, et Play Protect peut proposer d'analyser l'application.

On peut désactiver la vérification dans les réglages, ou ignorer une version précise.

## Fonctionnalités
- Grille de toutes les caméras (2 colonnes en portrait, 4 en paysage). Toucher ou cliquer une caméra l'affiche seule ; Retour ou Échap revient à la grille. Pendant ce temps, les autres caméras ne sont plus demandées au DVR.
- Décodage H.264 sans tampon : chaque image est affichée dès qu'elle est décodée. Si le décodeur prend plus d'environ 330 ms de retard, l'application repart à la prochaine image clé plutôt que d'accumuler du délai.
- Cadence affichée par caméra.
- Caméras désactivables dans les réglages : une caméra décochée n'est jamais demandée au DVR et n'utilise aucune bande passante.
- Reconnexion automatique.
- Windows : F11 ou double-clic pour le plein écran, clic droit pour le menu, position de la fenêtre mémorisée.
- Aucune dépendance externe : le SDK Android d'un côté, les API de Windows de l'autre (Media Foundation, Direct2D, WinHTTP).

## Protocole
Le DVR ne parle ni RTSP ni ONVIF. Son protocole propriétaire sur le port TCP 9000 a été décodé à partir d'une capture réseau du plugin officiel. Il est décrit dans **[PROTOCOL.md](PROTOCOL.md)**. D'autres DVR de la même famille, au firmware de même origine, utilisent probablement le même protocole.

## Organisation
| Dossier | Contenu |
|---|---|
| `android/` | Application Android (Kotlin) |
| `windows/` | Application Windows (C++17, Win32) |
| `VERSION` | Numéro de version commun aux deux applications |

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

Le programme est produit dans `windows\HibouDeNuitDVR.exe`. Il est autonome (bibliothèque C++ liée statiquement).

**Publier une version** — changer `VERSION`, compiler les deux applications, puis créer sur GitHub une version `vX.Y.Z` qui contient `HibouDeNuitDVR.apk` et `HibouDeNuitDVR.exe`. Ces noms de fichiers sont ceux que cherchent les mises à jour automatiques.

## Utilisation
Au premier lancement, entre l'adresse du DVR, le port (9000), l'identifiant et le mot de passe, ainsi que le nombre de caméras. La roue dentée en bas à droite rouvre les réglages.

Le protocole du DVR n'est pas chiffré : à n'utiliser que sur un réseau local de confiance, ou à travers un VPN.

## Avertissement
Projet indépendant, sans lien avec Swann.
