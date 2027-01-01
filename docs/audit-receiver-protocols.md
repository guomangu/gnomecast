# Audit profond — Récepteur universel & Relais Gnomecast (`preview40`)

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
