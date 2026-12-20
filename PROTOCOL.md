# Protocole du DVR Swann SWDVR-81250H (modèle interne DVR5208)

Décodé à partir d'une capture du plugin Firefox `npDvrOcx02.dll` (2013), puis vérifié avec un client de test.

## Ports
| Port | Usage |
|------|-------|
| 9000/TCP | Commandes + vidéo (protocole ci-dessous) |
| 85/TCP | Page web qui charge le plugin (`NPClient.html`, `DvrWebClient.exe`) |
| 23/TCP | Telnet |

Pas de RTSP, pas d'ONVIF actif.

## Trame
Tous les entiers sont en **little-endian**. Chaque message = en-tête de 20 octets + corps.

| Offset | Type | Champ |
|-------:|------|-------|
| 0 | u32 | magic `0x0ABCDEF0` (octets `f0 de bc 0a`) |
| 4 | u32 | commande |
| 8 | u32 | longueur du corps |
| 12 | u32 | seq (choisi par le client ; la réponse et le flux vidéo reprennent ce numéro) |
| 16 | u32 | client : 0 — serveur : statut (`200` = OK) |

Le DVR n'envoie rien tant que le client n'a pas parlé.

## Commandes
| Cmd | Sens | Corps |
|----:|------|-------|
| `0x01` | login | 1792 octets. `[0..31]` = MD5(identifiant) en hex **majuscules**, tronqué à 31 caractères + NUL. `[32..63]` = idem pour le mot de passe. Le reste = 0. Réponse : statut 200 + 1812 octets d'infos (nom du modèle `DVR5208` à l'offset 60, capacités). |
| `0x03` | démarrer le direct | 16 octets : u32 canal (0..7), u32 **identifiant de flux**, puis 8 octets à 0. L'identifiant doit être **unique et non nul** pour chaque flux de la connexion (le plugin utilise `0x000308b4 + 2×canal`). S'il est identique, chaque demande remplace la précédente et une seule caméra reçoit des images. Réponse : écho (16 octets), puis `0x06`, puis la vidéo en `0x03` avec le même seq. |
| `0x04` | arrêter le direct | même corps que `0x03` (même canal et même identifiant), avec le seq du flux à arrêter |
| `0x06` | info du flux (serveur) | `"1001"`, u32 32, u32 largeur (352), u32 hauteur (240), … |
| `0x36` | config d'une caméra | requête 8736 octets : u32 `0x36`, u32 canal. Réponse : nom à l'offset 8 (`Camera1`…). |
| `0x5b`, `0x5c` | état poussé par le serveur après le login | ignorés |
| `0x02` | envoyé par le plugin à la fermeture | — |

## Vidéo (cmd `0x03`, corps > 16 octets)
| Offset | Champ |
|-------:|-------|
| 0 | 4 car. `Nkdc` : N = chiffre du canal, k = `0` image clé / `1` image P |
| 4 | `H264` |
| 8 | u32 longueur des données H.264 |
| 12 | u32 longueur de l'extension (8 sur les images clés, sinon 0) |
| 16 | u32 horodatage en µs (33 333 µs entre images → 30 i/s) |
| 20 | u32 0 |
| 24 | extension, puis données H.264 Annex-B (SPS/PPS inclus dans les images clés), complétées par des zéros jusqu'à un multiple de 8 |

Les grosses images sont coupées sur plusieurs messages `0x03` du même seq, dont **les suivants n'ont pas d'en-tête d'image** : il faut concaténer jusqu'à atteindre la longueur annoncée.

Flux observé : H.264 Baseline, 352×240 (CIF NTSC, à afficher en 4:3), 30 i/s, une image clé par seconde, environ 1 Mbit/s par caméra. Un flux démarre toujours par une image clé, environ 50 ms après la demande.

## Implémentations
- Android : [`android/app/src/main/java/net/dvrlive/DvrClient.kt`](android/app/src/main/java/net/dvrlive/DvrClient.kt)
- Windows : [`windows/src/dvr_client.cpp`](windows/src/dvr_client.cpp)
