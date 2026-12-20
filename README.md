# HibouDeNuitDVR

Application Android pour regarder en direct les caméras d'un vieux DVR Swann **SWDVR-81250H** (modèle interne DVR5208, 8 canaux, vers 2013). Elle affiche les 8 caméras à 30 i/s, sans délai perceptible.

L'application officielle n'existe qu'en 32 bits et ne s'installe plus sur les téléphones récents. Le client web exige un plugin NPAPI 32 bits qui ne tourne que dans une ancienne version de Firefox. Les applications génériques comme TinyCam ajoutent un tampon et du délai.

## Fonctionnalités
- Grille de toutes les caméras (2 colonnes en portrait, 4 en paysage). Toucher une caméra l'affiche en plein écran, Retour revient à la grille.
- Décodage H.264 matériel (MediaCodec) sans tampon : chaque image est affichée dès qu'elle est décodée. Si le décodeur prend plus d'environ 330 ms de retard, l'application repart à la prochaine image clé plutôt que d'accumuler du délai.
- Repli automatique sur le décodeur logiciel si le décodeur matériel refuse une instance de plus.
- Cadence affichée par caméra.
- Caméras désactivables dans les réglages : une caméra décochée n'est jamais demandée au DVR et n'utilise donc aucune bande passante.
- Reconnexion automatique.
- Aucune dépendance externe : seulement le SDK Android.

## Protocole
Le DVR ne parle ni RTSP ni ONVIF. Son protocole propriétaire sur le port TCP 9000 a été décodé à partir d'une capture réseau du plugin officiel. Il est décrit dans **[PROTOCOL.md](PROTOCOL.md)**. D'autres DVR de la même famille, au firmware de même origine, utilisent probablement le même protocole.

## Compiler
Il faut Android Studio, ou le SDK Android avec un JDK 17 ou plus récent.

```
gradlew assembleRelease
```

L'APK est produit dans `app/build/outputs/apk/release/`. Il est signé avec la clé de débogage, ce qui suffit pour un usage personnel. Android 8.0 (API 26) ou plus récent est requis.

## Utilisation
Au premier lancement, entre l'adresse du DVR, le port (9000), l'identifiant et le mot de passe, ainsi que le nombre de caméras. La clé en bas à droite rouvre les réglages.

Le mot de passe est enregistré dans les préférences privées de l'application. Le protocole du DVR n'est pas chiffré : à n'utiliser que sur un réseau local de confiance, ou à travers un VPN.

## Avertissement
Projet indépendant, sans lien avec Swann.
