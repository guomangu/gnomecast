# Audit profond — Récepteur universel & Relais Gnomecast (`preview40–42`)

## Preview42 — profil AirPlay pris en charge

Les sections 1 à 6 décrivent la base preview40 et la section 7 les corrections de preview41. La présente section remplace leurs indications sur HAP, RAOP et les capacités publiées. Les essais sur des émetteurs physiques restent ouverts. Les versions Android, iOS, macOS et les téléviseurs ne peuvent pas être déclarés compatibles sur la seule base des simulations.

| Parcours | Mise en œuvre | Preuve ou limite |
|---|---|---|
| HAP temporaire | SRP-6a 3072 bits, SHA-512, M1 à M4 avec le code de protocole 3939 | Échange Go2TV en mémoire puis requête RTSP chiffrée. Ce mode ne contrôle pas l’identité d’une personne. |
| Appairage par code | M1 à M6, code aléatoire à quatre chiffres, vérification X25519 et signatures Ed25519 sur une autre connexion | Test Go2TV avec identité en mémoire. L’arrêt du récepteur oublie ses clés et ses associations. |
| Contrôle et événements | Clés séparées dérivées par HKDF-SHA512, enregistrements ChaCha20-Poly1305, bascule après la dernière réponse en clair | Tests de fragmentation, authentification et transition RTSP. Port TCP d’événements et horloge NTP à vérifier sur le LAN. |
| Vidéo AirPlay 2 | Flux de contrôle 130, /command avec plist imbriqué, URL HTTP/HTTPS, remplacement de l’élément actif, pause, reprise, retrait, position et événements | Test des commandes en mémoire. L’état décrit l’acceptation de la commande, sans preuve de décodage à distance. Une URL doit être accessible au récepteur. |
| RAOP historique | ANNOUNCE SDP, SETUP UDP, RECORD, PAUSE, FLUSH, TEARDOWN, paramètres de volume. L16 stéréo 44,1 ou 48 kHz et Apple Lossless stéréo 16 bits 44,1 kHz | Entrée non chiffrée. Pas de déchiffrement propriétaire RSA/AES. |
| AirPlay 2 audio | Flux temps réel 96, ALAC stéréo 44,1 kHz, clé de session fournie dans SETUP chiffré, contrôle des paquets RTP et retransmission bornée | Comparaison des échantillons via FFmpeg pour PCM, trames ALAC littérales chiffrées et ALAC compressé. Pas de flux tamponné 103, de synchronisation multiroom PTP ou de garantie de latence. |
| Protection des contenus | Aucun contournement de FairPlay, des DRM ou des certificats matériels | Les commandes HAP seules ne rendent pas la recopie d’écran protégée compatible. |

Le moteur publie la même identité AirPlay dans /info, Avahi et son annonce Go. Les bits additionnels 38, 48 et 49 correspondent aux chemins de contrôle implémentés. Les annonces RAOP se limitent à PCM et ALAC. Les ports de données, contrôle, horloge et événements sont négociés dynamiquement sur l’IPv4 de la connexion. La réception filtre les paquets selon le pair. La fenêtre de réordonnancement couvre jusqu’à 16 paquets manquants et 60 ms. La synchronisation se limite à une sonde NTP et à l’horodatage RTP du flux local.

### Fiabilité et recette

Les commandes GTK sont filtrées par identifiant de flux puis par URI de l’aperçu. Le volume concerne la lecture locale. Une pause du lecteur local ne garantit pas que chaque téléviseur interrompe son propre tampon. L’arrêt DLNA ou AirPlay sans session active ne doit jamais supprimer un autre flux. Le compagnon Web arrête le dernier flux Web de la même adresse source. Plusieurs onglets partageant cette adresse ne sont pas distingués. Les doublons BrowserChannel sont filtrés et une relance DIAL après DELETE ouvre une nouvelle session sans exposer le jeton Lounge dans le XML. Miracast ignore les paquets UDP étrangers et les charges TS tronquées.

1. Exécuter la [validation Fedora](progress.md#preview42). Garder le test TestAirPlayReceiverLoopback obligatoire. Il utilise le client Go2TV, un flux vidéo de contrôle et un flux audio simultanés.
2. Sur le LAN de test, vérifier la cohérence de l’identité annoncée et des ports. Tester URL vidéo puis audio depuis iOS et macOS, d’abord séparément, ensuite avec un second émetteur. Noter le type de SETUP et le premier refus éventuel. Ne jamais enregistrer les clés, codes, jetons ou corps de SETUP.
3. Refaire les essais VLC, DLNA, YouTube, Music, QR Web et MICE de la section 7. Confirmer l’image et le son sur les sorties physiques, l’arrêt indépendant et les reprises après perte de connexion. Aucun changement de configuration réseau de la machine n’est requis par le code.

Références techniques consultées le 1er janvier 2027 : client Go2TV v3.0.0 épinglé dans upstream.lock (airplay/pairing.go, session.go, audio.go, audiopacket.go), [RFC 3550, RTP, juillet 2003](https://www.rfc-editor.org/rfc/rfc3550.html), [Shairport Sync](https://github.com/mikebrady/shairport-sync) et [RPiPlay](https://github.com/FD-/RPiPlay) comme points de comparaison. Les deux derniers projets ne sont pas intégrés.

Cet audit documente les causes racines identifiées sur chaque technologie de cast lors de l'analyse complète du moteur Go (`engine/cmd/gnd-go2tv/`), de la découverte réseau (Avahi / SSDP), du lecteur local Fedora 44 (`NdLocalPlayer`), du relais natif (`NdRelayStream`) et du relais Go2TV (`receiver_relay.go`), ainsi que les correctifs profonds appliqués.

## 1. Google Cast V2 (`receiver_cast.go`)
- **Causes racines identifiées** :
  1. `LOAD` ne lisait que `media.contentId` et ignorait `media.contentUrl` (utilisé par GNOME Network Displays `CcCtrl` et les clients Cast modernes) → flux silencieusement abandonné.
  2. Le namespace binaire `urn:x-cast:com.google.cast.tp.deviceauth` (`AuthChallenge` / `AuthResponse`) n'était ni décodé (champ protobuf 7 `payload_binary` absent) ni géré, et le certificat TLS utilisait ECDSA au lieu de RSA-2048 (`RSASSA_PKCS1v15`).
  3. `LAUNCH` renvoyait toujours l'`appId` codé en dur `"CC1AD845"`, empêchant les émetteurs lançant une autre application de progresser vers `LOAD`.
  4. `CLOSE` sur `transportId` fermait toute la connexion TCP au lieu de fermer uniquement la session applicative ; délai de lecture trop court (30 s).
- **Correctifs** :
  - Certificat TLS RSA-2048 éphémère + codec protobuf complet (champ 7 `payload_binary`).
  - Implémentation complète de `urn:x-cast:com.google.cast.tp.deviceauth` (signature RSA sur `sender_nonce || cert_der`).
  - Écho dynamique de l'`appId` lancé, `sessionId`/`transportId` uniques, `RECEIVER_STATUS` & `MEDIA_STATUS` complets, prise en charge de `contentUrl` et `contentId`, fermeture scopée par `transportId` et timeout de lecture à 90 s.
  - *Note protocole* : les applications Google propriétaires (Chrome / Android Cast SDK officiel) épinglent la chaîne CA matérielle Google lors de `deviceauth` (DRM matériel non reproductible en logiciel libre) ; les émetteurs Cast ouverts (VLC, GNOME Network Displays, Go2TV, PyChromecast, Catt) fonctionnent désormais nativement, et YouTube / YouTube Music passent par DIAL + Lounge API ci-dessous.

## 2. YouTube & YouTube Music — DIAL + Lounge API (`receiver_lounge.go`, `receiver_dlna.go`)
- **Cause racine identifiée** :
  - Les applications mobiles YouTube et YouTube Music n'envoient presque jamais `v=<videoId>` dans `POST /apps/YouTube` ; elles envoient `pairingCode=<uuid>` et attendent que le récepteur s'enregistre auprès de l'API YouTube Lounge (`generate_screen_id` → `get_lounge_token_batch` → `register_pairing_code` → long-poll BrowserChannel `bc/bind`) pour recevoir les commandes `setPlaylist` / `play` / `pause` / `seekTo` / `stopVideo`.
- **Correctif** :
  - Module dédié `receiver_lounge.go` implémentant le cycle complet DIAL 2.2 + YouTube Lounge API (`<additionalData><screenId>`, `bc/bind`, `setPlaylist`, `nowPlaying`, `onStateChange`) + résolution du titre réel et du flux direct via `yt-dlp` (ajouté en `Recommends: yt-dlp` dans le paquet Fedora).

## 3. AirPlay (`receiver_airplay.go`, `receiver_rtsp_http.go`)
- **Causes racines identifiées** :
  1. `net/http.Server` sur le port `7000` rejetait immédiatement toute requête `RTSP/1.0` (`GET /info RTSP/1.0`, `OPTIONS`, `SETUP`, `TEARDOWN`, etc.) avec `400 Bad Request` avant même d'atteindre nos gestionnaires.
  2. Le masque `features=0x5A7FFFF7,0x1E` annonçait FairPlay DRM (bits 2, 12, 14) et AirPlay 2 HAP Pairing (bits 38, 48) non implémentés, forçant les clients vers `/fp-setup` (501) au lieu d'AirPlay 1 vidéo/photo/HLS ouvert.
  3. Absence d'écho de `X-Apple-Session-ID` et position figée dans `/playback-info` et `/scrub`.
- **Correctifs** :
  - Multiplexeur TCP `rtspHTTPListener` (`receiver_rtsp_http.go`) traduisant de manière transparente `RTSP/1.0` ↔ `HTTP/1.1` avec préservation exacte du `CSeq`, tout en laissant passer `HTTP/1.1` et WebSocket sans surcharge.
  - Masque de capacités honnête et cohérent (`features=0x3ABBB`, `model=AppleTV2,1`, `flags=0x4`) compatible AirPlay 1 vidéo, photo, HLS et Go2TV (`playAirPlay1`), écho systématique de `X-Apple-Session-ID`, support des corps `text/parameters`, XML plist et bplist (`Content-Location`, `url`, `item`/`items`).
  - *Note protocole* : la recopie d'écran iOS chiffrée FairPlay (FPSAP) exige des clés propriétaires Apple ; l'interface Web Companion (QR code) et AirPlay 1 non chiffré restent disponibles sans DRM.

## 4. DLNA / UPnP MediaRenderer (`receiver_dlna.go`)
- **Causes racines identifiées** :
  1. Les documents SCPD (`/dlna/avtransport.xml`, `rendering.xml`, `connection.xml`) n'avaient ni `<argumentList>` ni `<serviceStateTable>`, provoquant le rejet par les contrôleurs UPnP stricts (BubbleUPnP, Cling, Windows, GUPnP).
  2. `handleMSearch` répondait sur un socket UDP non lié à l'IPv4 LAN (`nil`), susceptible de sortir par la mauvaise interface (ex. tunnel VPN) ; absence de `<dlna:X_DLNADOC>DMR-1.50</dlna:X_DLNADOC>`.
  3. `SUBSCRIBE` GENA n'envoyait jamais le `NOTIFY` initial (`LastChange`), et le type MIME n'était pas extrait du `protocolInfo` DIDL-Lite pour les URL sans extension.
- **Correctifs** :
  - Générateur SCPD UPnP 1.0 complet, descripteur `DMR-1.50`, réponses SSDP épinglées sur l'IPv4 LAN avec `BOOTID.UPNP.ORG`/`CONFIGID.UPNP.ORG`, extraction MIME DIDL-Lite, isolation par `streamID`, et notifications GENA `NOTIFY` (`LastChange`).

## 5. Miracast / MS-MICE (`receiver_miracast.go`, `src/nd-wfd-mice-provider.c`)
- **Causes racines identifiées** :
  1. Architecture inversée : en MS-MICE (`_display._tcp`), le récepteur doit écouter la signalisation binaire sur **TCP `7250`**, recevoir `SOURCE_READY` (nom UTF-16 + port RTSP source), puis **se connecter en client RTSP WFD 1.0** vers la source (M1→M7 + M16 keep-alive) pour recevoir le flux MPEG-TS/RTP UDP.
  2. `NdWFDMiceProvider` dans `src/nd-wfd-mice-provider.c` occupait déjà le port `7250` avec un stub inachevé (comportant en outre un `GError *` non initialisé), empêchant le récepteur d'ouvrir `7250`.
- **Correctifs** :
  - Suppression de l'écoute inutilisée dans `NdWFDMiceProvider` + filtrage `gnomecast=1` directement dans `NdCCProvider` et `NdWFDMiceProvider`.
  - Serveur de signalisation MS-MICE sur TCP `7250` + client RTSP WFD 1.0 complet (M1–M7 & M16), tout en conservant le serveur RTSP direct sur TCP `7236`.

## 6. Réseau Avahi / Fedora, Aperçu local (`NdLocalPlayer`) & Relais (`receiver_relay.go`, `nd-relay-stream.c`)
- **Avahi IPv4 ciblé** (`src/nd-avahi-publisher.c`) : publication épinglée sur l'interface résolue par le récepteur (ex. `wlo1`) en `AVAHI_PROTO_INET` uniquement — ne divulgue plus `127.0.0.1`, les tunnels VPN ni des adresses IPv6 filtrées par pare-feu.
- **Proxy HTTP & Relais** (`receiver_relay.go`) : flush immédiat sur les flux live/chunked (VLC), réécriture des URI relatives dans les playlists HLS `.m3u8`, diffusion MPEG-TS DLNA via `liveBroadcaster` multi-lecteurs (résistant aux `HEAD` + double `GET` des TV), capture de `stderr` FFmpeg, détection rapide d'erreur FFmpeg avant lancement du relais, et dimensions paires forcées pour `libopenh264` sur Fedora 44.
- **Aperçu local Fedora 44** (`src/app/nd-local-player.c`) : `sync=FALSE` sur `appsink` pour les flux en direct, affichage clair d'un état audio/mise en tampon (`GtkStack`) pour les flux audio seuls (YouTube Music, MP3, FLAC), et gestion des tags/erreurs GStreamer.
- **Relais natif GStreamer** (`src/nd-relay-stream.c`) : caps normalisées (`I420` / `S16LE 48 kHz stéréo`) et horodatage `do-timestamp=TRUE` pour compatibilité `WfdMediaFactory` et `CcMediaFactory`.
- **Diagnostics en direct** (`src/app/nd-receiver-page.c`) : panneau repliable « Activité du récepteur et diagnostics » + affichage complet des ports TCP/UDP actifs (incluant `7250 Miracast MICE`).

## 7. Qualification de preview41

Les résultats de preview40 ci-dessus décrivent le code et les simulations. Les observations sur appareils restent partielles. Une série de messages « Flux reçu » avec un même titre est compatible avec des commandes LOAD répétées. Seules des trames permettraient de confirmer leur identité. Une annulation du lecteur HTTP peut produire « context canceled » même si VLC reste joignable. La ligne « Relais … » indique le début de la tentative.

### Défauts reproduits et corrections

- Huit LOAD VLC pour une même session produisaient des remplacements et coupaient les relais. Le test par trames échoue sur 29e8ba6. La même URL active sous /chromecast/, avec les mêmes paramètres et le même émetteur, conserve désormais le flux. Une nouvelle URL ou un STOP permet une nouvelle lecture.
- Pour le direct Matroska de VLC, le premier GET démarre une lecture commune. HEAD reste local. Une cible tardive reçoit les données initiales et jusqu’à deux clusters (environ 1 Mio d’initialisation et 8 Mio de données au maximum). Le dernier cluster peut ne contenir aucune image clé, cas reproduit par la mire. La recherche des signatures de cluster reste heuristique. Un GOP très long peut retarder l’image. Un lecteur saturé est déconnecté pour préserver les autres. La source reste ouverte jusqu’à la fin du flux ou son arrêt, même sans lecteur.
- L’aperçu et le relais natif cadencent le Matroska sur l’horloge GStreamer. Les fabriques connectées avec G_CONNECT_SWAPPED reçoivent le NdRelayStream avant le NdSink. Pour l’audio seul, la sortie native conserve une piste noire synthétique pour la négociation vidéo. Elle requiert videotestsrc et une cible acceptant le son.
- Le relais HLS attendait deux fois le résultat de FFmpeg lors d’un échec précoce. Le signal de fin peut maintenant être observé plusieurs fois. Le panneau distingue le transcodage, la disponibilité HLS, la confirmation du lecteur et une erreur avec la fin de stderr. La confirmation du protocole ne garantit pas une image à l’écran.
- Les sorties Go2TV gardent leurs paramètres de pistes. Pour une enceinte AirPlay, le lecteur PCM reçoit le chemin du proxy local. L’entrée AirPlay 2 HAP et RAOP reste à qualifier séparément. Le journal VLC fourni ne montre aucune demande d’appairage Apple.

### Recette sur appareils après validation du paquet

1. Activer le récepteur et « Activité du récepteur et diagnostics ». Noter le protocole, les versions, les heures et le premier symptôme. Pour capter stderr dans une session de test, lancer une seule instance avec `GST_DEBUG=2 gnomecast 2>gnomecast-reception.log`. Masquer URL signées, PIN, identifiants et noms privés avant tout partage.
2. Depuis VLC, lire un MP4 avec son pendant une minute, puis ajouter une cible sans redémarrer le film. Comparer le nombre de démarrages, la fluidité et le décalage A/V. Désactiver puis réactiver l’aperçu. Arrêter, relancer le même média, puis en changer.
3. Tester séparément la TV en AirPlay puis en DLNA. Cocher une cible par protocole à la fois pour la même TV. Ajouter un Chromecast et une cible native Miracast si disponibles. Le sélecteur de chaque ligne cochée prévaut sur le réglage général au prochain lancement. Tester A/V, vidéo et audio séparément, puis arrêter un seul relais. La sélection native reste limitée à une cible à la fois.
4. Répéter avec YouTube et YouTube Music (DIAL puis résolution), BubbleUPnP (URI et lecture), AirPlay vidéo puis audio (relever la première étape refusée), Miracast MICE et QR Web (fichier puis direct). Distinguer découverte, réception locale, requête de la TV, lecture confirmée et restitution visible ou audible. Pour une panne iOS/macOS, relever modèle et requêtes /pair-setup ou /pair-verify sans leur contenu sensible.
