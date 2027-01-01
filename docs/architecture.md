# Architecture de Gnomecast

## Frontières de processus

La fenêtre [GTK](../src/app/README.md) détient les choix de l’utilisateur, le portail ScreenCast et la durée de vie de la diffusion. Le [cœur C](../src/README.md) conserve NetworkManager, Avahi ou resolved, les transports natifs GND et les fabriques GStreamer. Le [moteur Go](../engine/README.md) est un exécutable privé dans libexec. GTK le lance sans shell. L’installation RPM de préversion reste distincte de GND. Elle ne fournit pas de service de contrôle distant.

```text
GTK ── NdSourceSpec et NdCastSession ── NdSink effectif ── GStreamer
 │                                          ├── WFD RTSP/RTP
 │                                          └── Google Cast et HTTP
 ├── NdGoClient de découverte ── JSONL ── sondes mDNS et SSDP
 └── NdFilePlayer ── NdGoClient de lecture ── JSONL ── Go2TV
                          └── FD 3 pour le bureau       ├── DLNA
                                                       ├── Google Cast
                                                       └── AirPlay
```

Le processus de découverte et celui de lecture ont des durées de vie distinctes. Le lecteur de fichiers est réutilisable et garde l’appairage en mémoire. Le processus de bureau Go accepte une seule autorisation. Le [contrat v1](../protocol/v1/README.md) transporte commandes et événements. Les images et le son passent par PipeWire, GStreamer ou FFmpeg.

## Sélection et autorisation

L’identité d’une route Go associe protocole, identifiant et interface. Le rapprochement avec une cible Cast native exige aussi un identifiant Cast normalisé sur la même interface. Une ligne regroupée offre un choix explicite de moteur. Pour Wi-Fi Direct, le filtre associe le périphérique P2P à sa carte par correspondance complète du nom. Le diagnostic distingue les refus mDNS et SSDP de la découverte P2P.

Chaque tentative porte une génération. La sélection du récepteur précède la demande au portail. Une réponse obsolète ne doit jamais relancer la capture. GTK arrête la session à la révocation. Les quatre routes GTK exigent le portail, même sous X11. Elles acceptent un seul écran, une fenêtre ou un écran virtuel proposé par le portail. Les espaces de travail GNOME numérotés ne sont pas des sources de capture. Le [complément Linux](../engine/portal/README.md) consomme une fois le socket autorisé et le nœud remis par GTK. Un refus ne déclenche pas de seconde demande automatique.

## Transport des sources

| Source | Miracast | Google Cast | DLNA | AirPlay vidéo |
|---|---|---|---|---|
| Bureau ou fenêtre | GStreamer, WFD P2P ou MICE | GND natif ou Go2TV HLS | Go2TV MPEG-TS en direct | Go2TV HLS |
| Fichier local | NdFileInfo, NdFileStream et WFD | Go2TV, adaptation FFmpeg selon média | Go2TV, HTTP avec plages et AVTransport | Go2TV, adaptation selon média |

La voie fichier ne demande pas le partage du bureau. GTK analyse le média Miracast de façon asynchrone et branche les fabriques sur le sink effectif renvoyé par le démarrage. Le pont GStreamer sépare audio et vidéo du même fichier. Les lecteurs Go reçoivent un chemin local et la route copiée. Les conversions utilisent des fichiers temporaires privés. Une interruption forcée peut laisser une sortie temporaire.

## Arrêt et observabilité

Le client GLib lit les réponses et draine stderr sans bloquer GTK. Les événements du lecteur sont filtrés par session, génération et séquence. Un accusé de commande confirme la prise en charge. La connexion de contrôle, la demande d’un segment et l’envoi de données sont des étapes distinctes. Seule la recette physique prouve la restitution de l’image et du son. L’arrêt ferme l’entrée de l’auxiliaire avec un délai de grâce de trois secondes avant terminaison forcée. Le nettoyage des descendants doit être validé pour chaque mode d’encodage.

Les serveurs de média exposent un flux pendant la lecture. Les protocoles ne garantissent pas tous le chiffrement. Consulter les [limites des préversions](progress.md), notamment pour Google Cast natif. La [matrice de recette](validation.csv) distingue les essais locaux des huit parcours sur appareils.

## Récepteur et relais universel

Le mode **Récepteur / Relais** ajoute un processus auxiliaire dédié (`gnd-go2tv --ipc-receiver`, piloté par `NdCastReceiver` et affiché dans `NdReceiverPage`). Il annonce Gnomecast sur le réseau local en AirPlay (`_airplay._tcp`, `_raop._tcp`), Google Cast V2 (`_googlecast._tcp`, TLS), DLNA/UPnP MediaRenderer (SSDP + SOAP), Miracast WFD/MICE (`_display._tcp`, RTSP/UDP) et expose un portail Web compagnon accessible via IP:port et QR code natif (`NdQrWidget`).

Tout flux entrant est normalisé sur un point de relais HTTP local (`/relay/stream/<id>`) puis redirigé vers la cible choisie :
- **Chromecast / Android TV, DLNA, AirPlay** : relais direct ou remux/transcodage FFmpeg temps réel (HLS ou MPEG-TS) dans le moteur Go.
- **Miracast (WFD P2P / MICE) et Cast natif** : pont GStreamer `NdRelayStream` branché sur `NdCastSession`.
