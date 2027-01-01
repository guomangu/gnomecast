# JSONL v1

Un auxiliaire privé par session. Le parent lance `gnd-go2tv --ipc` sans shell. Chaque ligne UTF-8 sur stdin et stdout contient un objet JSON, limité à 262144 octets avant LF. stderr reste réservé au diagnostic. Aucun contenu média, jeton HTTP, secret ou code d’appairage dans les traces.

[requests.jsonl](requests.jsonl) est un dialogue au repos, dans l’ordre d’envoi. Chaque requête porte `v`, un `id` chaîne unique et une `op`. Le moteur répond par `{"v":1,"reply":"1","ok":true,"features":["files","discover"]}` au premier hello. Le client vérifie cette réponse avant les autres échanges. Une erreur de commande renvoie `ok:false` et un code `error`. Ignorer les champs supplémentaires. Refuser une autre version majeure.

[start.jsonl](start.jsonl) décrit une session DLNA simulée. Le test remplace le chemin local et l’adresse du lecteur. Les tests utilisent la boucle locale. Pour un récepteur distant, fournir l’adresse IPv4 privée ou locale au lien et l’interface correspondante. Seul le parent choisit le fichier. L’acceptation de start ne garantit pas la lecture. Les événements portent `event`, `session`, `generation` et `seq`. Ignorer les générations obsolètes. Le moteur attend l’état PLAYING du lecteur avant de signaler `state:"playing"`.

`status` interroge le moteur. `stop` et `cancel` sont idempotents. EOF arrête la session. Le client laisse trois secondes au processus pour quitter avant de forcer son arrêt. Une réponse d’appairage hors demande renvoie UNAVAILABLE. `stop_discovery` est sans effet au repos.

## Lecture des fichiers

`start` porte une route et sa source de type file avec un chemin absolu. Pour un fichier, le champ optionnel `source.audio_track` est un entier de 0 à 64. Zéro ou omission laisse le choix automatique. Les valeurs de 1 à 64 numérotent uniquement les flux audio dans l’ordre du conteneur. Une piste demandée indisponible produit `AUDIO_TRACK_UNAVAILABLE` sans repli. Un seul média est actif par processus. Les états connecting, preparing, connecting puis playing peuvent se succéder. Le moteur peut omettre preparing en lecture directe. L’événement error transmet un code tel que TRANSCODER_FAILED, PAIRING_REJECTED, UNSUPPORTED_ROUTE ou PLAYBACK_FAILED. L’événement ended libère la session pour un prochain démarrage. Seul le booléen `completed` vrai après playing confirme la fin naturelle d’un fichier. Une valeur absente, un arrêt local en cours ou une fin ambiguë interdit l’enchaînement. En DLNA, un état STOPPED exige une position finale égale à la durée positive et, si le lecteur la fournit, la même URI.

L’objet facultatif `source.subtitle` s’applique uniquement à un fichier. Il contient soit `track` (piste de sous-titre intégrée de 1 à 64), soit `path` (chemin absolu du fichier local SRT, VTT, ASS ou SSA en UTF-8, 8 Mio maximum). Le décalage entier `offset_ms` vaut zéro par défaut et accepte ±600 000 ms. Une valeur positive retarde le texte. L’interface doit obtenir le consentement explicite à l’incrustation avant d’envoyer `burn: true`. Un choix invalide est rejeté, une piste impossible à préparer produit `SUBTITLE_UNAVAILABLE`. Omettre tout l’objet pour désactiver la sélection. `audio_track` est indépendant.

Les commandes `pause` et `resume` portent `v`, `id`, `op`, `session` et `generation`. Elles concernent uniquement un fichier actif. Envoyer `pause` depuis `playing` et `resume` depuis `paused`. Une seule commande de lecture peut être en attente. Un rejet immédiat renvoie `ok=false` et `error` parmi STALE_SESSION, INVALID_STATE, BUSY ou UNAVAILABLE pour le bureau.

Une réponse `ok=true` indique que le moteur a reçu la commande. Attendre ensuite `event=state` et `state=paused` ou `state=playing` de la même génération avec une séquence supérieure. Si le lecteur refuse ou ne confirme pas la demande, `event=control_failed` conserve le dernier état confirmé avec `code=CONTROL_FAILED`. Un arrêt ou une fin de session peut interrompre cette attente sans autre notification de contrôle. Ne jamais interpréter un refus ou une pause comme la fin du fichier.

Quand AirPlay émet pairing_required, envoyer `pair_reply` avec l’identifiant de session, la génération et le champ pin de quatre chiffres sous forme de chaîne. Ne jamais journaliser la requête. La demande expire après 90 secondes. Un arrêt annule la demande. L’opération `forget` efface les clés en mémoire au repos et renvoie BUSY pendant la lecture. Les clés sont aussi perdues à la fermeture du processus auxiliaire. Elles ne sont ni synchronisées ni écrites dans un fichier Go2TV.

## Découverte

`{"v":1,"id":"d1","op":"discover","interface":"wlan0"}` impose une interface. La chaîne vide demande la sélection automatique. En l’absence d’interface éligible, le moteur répond INTERFACE_UNAVAILABLE. Un deuxième démarrage actif renvoie BUSY. L’arrêt retire les routes avant de répondre. Chaque événement device_added, device_changed ou device_removed fournit la route, identifiée par le triplet protocol, device et interface.

```json
{"v":1,"event":"device_added","route":{"protocol":"cast","device":"00112233445566778899aabbccddeeff","interface":"wlan0","name":"Salon","location":"192.0.2.1:8009","audio_only":false}}
```

Les protocoles sont cast, airplay et dlna. Une adresse de contrôle DLNA est une URL HTTP, les deux autres utilisent hôte et port. Ces valeurs sont non fiables, jamais des chemins de fichiers. Voir les [limites des sondes IPv4](../../engine/cmd/gnd-go2tv/README.md).

Vérifier les exemples avec `python3 tests/test-dlna.py /chemin/gnd-go2tv`. Les chemins GTK, les lecteurs réels et le décodage ne sont pas couverts.

### État des sondes

La réponse positive à discover confirme la prise en compte de la demande. Chaque couple interface et sonde envoie séparément son premier état puis ses transitions. L’arrêt abandonne les notifications en attente du balayage précédent.

```json
{"v":1,"event":"discovery_status","interface":"wlo1","probe":"mdns","state":"blocked","code":"EPERM"}
```

Les sondes sont `mdns` et `ssdp`. L’état `blocked` précise `EPERM` ou `EACCES`, `unavailable` indique `IO`, et `active` utilise un code vide. Ce dernier signale une sonde opérationnelle, sans garantir une réponse du réseau ni la présence d’un lecteur.

## Bureau autorisé

Le processus dédié `--ipc-desktop` reçoit le socket PipeWire UNIX connecté sur le descripteur 3 dès le lancement. Le portail appartient à GTK. Un numéro de nœud seul ne donne aucun accès. La réponse à hello doit annoncer la capacité `desktop`. La découverte et les fichiers restent réservés à `--ipc`.

```json
{"v":1,"id":"2","op":"start","session":"demo","generation":1,"route":{"protocol":"cast","device":"unit","interface":"lo","location":"127.0.0.1:8009","name":"Simulation"},"source":{"kind":"desktop","node":42,"audio":true}}
```

L’exemple suppose un portail simulé et une cible locale. Le processus n’accepte qu’une session. Un nœud nul, une source ambiguë, un récepteur audio seul ou une seconde session sont refusés. Pour une source `desktop`, `source.audio` est un booléen facultatif. Une omission ou `true` demande le moniteur de sortie système. Avec `false`, les transports TS et HLS ne recherchent ni n’ouvrent de source audio. Aucun microphone ne sert de repli. Toute valeur nulle ou non booléenne et toute présence du champ sur une source fichier entraînent `INVALID_REQUEST`. Sur l’événement de lecture, `detail` vaut `live` quand le moniteur audio a été ouvert ou `video_only` en vidéo seule. Une erreur de capture remonte `CAPTURE_FAILED`. À la révocation, GTK ferme l’entrée du processus et libère la session. Une nouvelle diffusion requiert une nouvelle autorisation.

## Diagnostic du transport bureau

```json
{"v":1,"event":"transport","session":"demo","generation":1,"seq":2,"port":45678,"phase":"listening"}
```

Le moteur émet au plus trois transitions ordonnées pour un même port HTTP de 1 à 65535. `listening` indique l’ouverture locale, `requested` le premier GET autorisé avec réponse 200 ou 206, `sending` une première écriture réussie de données média suivie d’un vidage du tampon HTTP. HEAD et les accès refusés ne font pas avancer le diagnostic. En HLS, la playlist peut déclencher requested mais seul un segment peut déclencher sending. Ces événements partagent la séquence de la session. Pour le bureau, le moteur émet playing après confirmation du lecteur et premier envoi de média. Le délai du moteur est de 15 secondes à partir de l’écoute. Le code d’erreur tient compte de la réponse du récepteur et des requêtes du seul pair attendu. La saisie du PIN suspend ce délai. Aucun de ces signaux ne prouve que l’écran du récepteur affiche la vidéo.

Pour AirPlay vidéo classique, `route.airplay1` et `route.airplay1_hls` sont des booléens optionnels, faux par défaut. GTK recopie ces capacités de découverte dans start, après validation de la route courante. Le second exige le premier, incompatible avec audio_only et les autres protocoles. Le partage du bureau exige les deux. AIRPLAY_AUTH_REQUIRED termine la session sans nouvel essai sur une autre famille de récepteur.

Le booléen facultatif `source.software` est réservé à `desktop`. Une omission ou `false` conserve le choix automatique. Avec `true`, le moteur choisit libx264 ou, à défaut, libopenh264, sans énumérer les périphériques graphiques ni lancer de sonde GPU. Une valeur nulle, un autre type ou la présence du champ pour un fichier entraînent `INVALID_REQUEST`. Le choix automatique teste les encodeurs matériels sur des images synthétiques et revient au logiciel si aucune sonde ne réussit. Il ne redemande pas l’accès au bureau.

Sur le seul événement `transport` de phase `sending`, le champ facultatif `encoder` désigne le codec du plan FFmpeg. Les valeurs reconnues sont `libx264`, `libopenh264`, `h264_vaapi`, `h264_qsv`, `h264_nvenc` et `h264_v4l2m2m`. Aucun chemin de périphérique n’est transmis.

Le booléen facultatif `source.economy` vaut faux par défaut. Sur le bureau, vrai limite l’encodage vidéo à 1280 × 720 après le cadrage, sans agrandissement. Le rapport d’image, la cadence et le choix du son restent inchangés. Une valeur nulle, un autre type ou la présence du champ sur un fichier entraînent `INVALID_REQUEST`.

GTK transmet explicitement `window` pour chaque source `desktop`. Ce booléen vaut vrai uniquement pour une fenêtre du portail (type 2), même en mode fenêtre entière. Il vaut faux pour un moniteur ou un écran virtuel. Son omission vaut faux pour les anciens clients. Une valeur nulle, un autre type ou sa présence hors de `desktop` entraînent `INVALID_REQUEST`.

Pour une source `desktop`, `fill` est un booléen facultatif, faux par défaut. GTK transmet vrai uniquement pour une fenêtre dont le partage a été confirmé en mode remplissage. Le cadrage est centré en 16:9 et peut retirer des pixels aux bords. Une valeur nulle, un autre type ou la présence du champ pour un fichier entraînent INVALID_REQUEST. Cette option ne modifie ni la cible ni l’autorisation du portail.

## Position d’un fichier

Le champ booléen facultatif `progress` à la racine de `start` active les événements de position pour les fichiers. En son absence, aucun événement supplémentaire n’est envoyé. La capture du bureau ne prend pas en charge cette option.

```json
{"v":1,"event":"progress","session":"s1","generation":1,"seq":5,"state":"paused","position_ms":2000,"duration_ms":120000,"seekable":true}
{"v":1,"id":"7","op":"seek","session":"s1","generation":1,"position_ms":30000}
{"v":1,"reply":"7","ok":true}
{"v":1,"event":"seeked","session":"s1","generation":1,"seq":6,"state":"paused","position_ms":30000,"duration_ms":120000,"seekable":true}
```

Les positions sont absolues, en millisecondes entières. Une valeur de −1 représente une mesure inconnue. Si `seekable=false`, le code `SEEK_UNAVAILABLE` signale une capacité absente ou non vérifiable. Les événements portent la session, la génération, la séquence et l’état courant.

Envoyer `seek` seulement en lecture ou en pause, lorsque le lecteur a signalé la capacité. La cible doit être positive ou nulle et strictement inférieure à la durée. Les erreurs immédiates incluent `INVALID_POSITION`, `INVALID_STATE`, `UNAVAILABLE`, `BUSY` et `STALE_SESSION`. Après acceptation, attendre `seeked` avec la position effectivement observée ou `control_failed` avec `CONTROL_FAILED`. Une différence allant jusqu’à 1 500 ms est admise pour les arrondis du lecteur et la progression naturelle. Arrêt et fin de session annulent cette attente.

## Volume et sourdine du récepteur

Sur un fichier, ajouter `"mixer":true` à la racine de `start` pour demander une lecture du niveau et des capacités. Aucune écriture à l’ouverture ou à la reprise. Sans cette option, le moteur ne publie aucun événement audio et refuse les commandes correspondantes.

```json
{"v":1,"event":"mixer","session":"s1","generation":1,"seq":7,"state":"playing","volume":0.4,"mute":false,"can_volume":true,"can_mute":true}
{"v":1,"id":"8","op":"mute","session":"s1","generation":1,"mute":true}
{"v":1,"reply":"8","ok":true}
{"v":1,"event":"mixer_changed","session":"s1","generation":1,"seq":8,"state":"playing","volume":0.4,"mute":true,"can_volume":true,"can_mute":true}
{"v":1,"id":"9","op":"volume","session":"s1","generation":1,"volume":0}
```

Chaque commande modifie un seul champ. Le niveau est un nombre entre 0 et 1 inclus, la sourdine un booléen. Une mesure de volume inconnue vaut −1. Vérifier séparément `can_volume` et `can_mute`, sans déduire une capacité du niveau. Si aucune opération n’est disponible, le code est `MIXER_UNAVAILABLE`.

Les réponses négatives comprennent `INVALID_VOLUME`, `INVALID_MUTE`, `UNAVAILABLE`, `BUSY`, `INVALID_STATE` et `STALE_SESSION`. Après acceptation, attendre `mixer_changed` avec la mesure relue, ou `control_failed`. Une nouvelle mesure `mixer` peut ensuite désactiver la commande refusée. L’arrêt interrompt toute attente.

## Échec du direct

Les codes de l’événement `error` précèdent `ended`. L’ouverture locale du port ne prouve pas que le récepteur a accepté la commande. Les événements ne contiennent aucune adresse, URL, réponse brute ni clé.

| Code | Observation |
|---|---|
| PLAY_REJECTED | Le récepteur AirPlay 1 a refusé /play. Une authentification demandée explicitement garde son code dédié. |
| PLAY_FAILED | Échec de la commande de lecture. |
| PLAY_TIMEOUT | Le lecteur n’a pas répondu ou confirmé la lecture à temps. |
| HTTP_UNREACHABLE | Aucune demande du pair n’a été observée après acceptation de la commande. |
| HTTP_HEAD_ONLY | Le lecteur a seulement vérifié les en-têtes. |
| HTTP_REJECTED | Une demande du pair a été refusée. |
| HTTP_PLAYLIST_ONLY | Le lecteur a demandé la liste HLS sans recevoir de segment média. |
| HTTP_NO_DATA | Une demande de média a été acceptée sans envoi confirmé d’octets. |
| HTTP_INTERRUPTED | Un premier envoi a réussi avant l’interruption du transfert. |

## Récepteur et relais universel (`--ipc-receiver`)

Le processus dédié `--ipc-receiver` transforme Gnomecast en récepteur multi-protocoles avec relais selon les capacités de chaque cible. La réponse à `hello` annonce les capacités `["receiver","relay"]`.

- `start_receiver` démarre les services d’écoute (AirPlay HTTP/mirroring, DLNA/UPnP MediaRenderer + SSDP, Google Cast V2 TLS, Miracast WFD/RTSP et compagnon Web/QR) sur l’interface et les ports demandés, puis émet `receiver_ready` avec `ip`, `port`, `cast_port`, `miracast_port`, `web_url` et `protocols`.
- `receiver_ready` fournit aussi `air_device`, `air_pi` et `air_key` (clé publique Ed25519 hexadécimale, vide si AirPlay est désactivé). Avahi réutilise ces valeurs.
- `airplay_pin` contient `pin`, chaîne de quatre chiffres à afficher localement pendant deux minutes. Ne pas la journaliser ni la stocker.
- `incoming_control` porte `stream_id`, `action` et éventuellement `value` (secondes, volume de 0 à 100 ou booléen). GTK vérifie l’identité du lecteur avant toute action.
- `incoming_stream` signale l’arrivée d’un flux (`protocol`, `kind`, `title`, `sender`, `media_url`, `content_type`, `live`) exposé localement sur `/relay/stream/<id>` pour le relais Go2TV ou natif C (`NdRelayStream`).
- `relay_start` et `relay_stop` pilotent la redirection vers une route Go2TV (DLNA, Google Cast, AirPlay) et émettent `relay_state` (`idle`, `connecting`, `relaying`, `error`).
- `stop_receiver` ou EOF ferme proprement tous les sockets, annonces mDNS/SSDP et relais actifs.
