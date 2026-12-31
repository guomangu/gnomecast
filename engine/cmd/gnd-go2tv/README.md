# Moteur Go2TV privé

## Essai de lecture DLNA

Dans la copie préparée de Go2TV v3.0.0, lancer `go build ./cmd/gnd-go2tv`, puis `./gnd-go2tv --device http://127.0.0.1:9000/description.xml --file /chemin/film.mp4` avec un récepteur simulé sur le port indiqué. Vérifier avec `go list -deps ./cmd/gnd-go2tv` l’absence de Fyne et de refyne.

En mode CLI de test, seule la boucle locale IPv4 est admise. Le service AVTransport doit partager l’origine de la description. Le moteur appelle SetAVTransportURI puis Play. SIGINT ou SIGTERM ferme le serveur de fichier et demande Stop. Le lecteur peut tester HEAD, GET et les plages d’octets. Aucune découverte, adaptation de format ou détection de fin de piste à ce stade.

## Mode privé

`--ipc` utilise JSONL v1 sur les flux standard. Après `hello`, une session accepte un fichier local absolu et une route DLNA, Cast ou AirPlay. Sur le LAN, préciser un identifiant et une interface active. L’adresse IPv4 numérique doit être privée ou locale au lien et appartenir au sous-réseau de la source choisie par le noyau. La boucle locale 127.0.0.1 reste réservée aux simulations. La réponse à `start` précède `connecting`. En DLNA, GetTransportInfo doit confirmer PLAYING, puis STOPPED ou NO_MEDIA_PRESENT termine la session. Utiliser la session et sa génération pour `status`, `cancel` ou `stop`, puis attendre `ended` avant de réutiliser le processus. EOF arrête la session. Après `pairing_required`, envoyer `pair_reply` avec session, génération et `pin` de quatre chiffres dans les 90 secondes. Au repos, `forget` vide les clés en mémoire.

Le serveur HTTP écoute sur l’adresse source retenue, sur un port éphémère, avec 16 connexions maximum. Seule l’adresse du récepteur peut lire le chemin aléatoire en GET ou HEAD. Cette restriction ne chiffre pas le média. Vérifier avec les tests simulés de `media_test.go`.

La file admet huit commandes. Au-delà de 256 Kio, une ligne peut interrompre la lecture du flux. Vérifier avec `go test -race ./cmd/gnd-go2tv` depuis le module préparé.

### Adaptation et transports

Pour une source `file`, `audio_track` absent ou égal à 0 conserve le choix automatique. Les entiers de 1 à 64 sélectionnent la piste dans l’ordre des flux audio ffprobe, avec `-map 0:a:N` où N vaut le numéro moins un. Toutes les routes, DLNA compris, préparent alors un fichier privé avec cette seule piste audio. Une cible audio exclut la vidéo. En cas de piste absente ou de préparation impossible, le moteur signale `AUDIO_TRACK_UNAVAILABLE` sans repli automatique. Le champ est interdit sur le bureau.

Une source fichier peut demander des sous-titres, par exemple `"subtitle":{"track":1,"offset_ms":-250,"burn":true}`. Remplacer `track` (1 à 64, ordre des pistes de sous-titres) par `path` pour un fichier local régulier UTF-8 SRT, VTT, ASS ou SSA de 8 Mio maximum. Le décalage facultatif accepte ±600 000 ms, positif pour retarder. Le consentement `burn:true` est obligatoire. Cast vidéo privilégie une piste WebVTT de 8 Mio maximum en mémoire. Une URL aléatoire sur le serveur du média la réserve au même lecteur, avec CORS pour les deux ressources. Le décalage coupe les légendes au début de la vidéo. La vidéo compatible reste directe ou remuxée selon le choix audio. Un échec local de préparation WebVTT avant connexion autorise le repli sur incrustation. Aucune relance après envoi au lecteur. Le rendu natif dépend du récepteur.

Sur DLNA, AirPlay ou en repli Cast, la vidéo est réencodée en H.264, avec conservation du choix audio. FFmpeg normalise le texte en ASS (8 Mio et 60 secondes maximum) puis le filtre `ass` de libass lit un descripteur privé. Les styles et polices dépendent du format et du système. Pas de sous-titres bitmap. Une préparation impossible produit `SUBTITLE_UNAVAILABLE`. Tester avec `TestSubtitle`, `TestCastSubtitle` et les mires.

`adapt.go` utilise ffprobe pour les sorties Cast et AirPlay vidéo. Il préserve les pistes H.264 et AAC compatibles, remuxe vers MP4 ou M4A et adapte les autres pistes avec FFmpeg, libx264 ou libopenh264 et AAC. Les photos deviennent des vidéos de trente secondes. Les fichiers temporaires sont préparés avant lecture dans un dossier privé et supprimés à la fin normale ou à l’annulation. La conversion est limitée aux trois quarts de l’espace libre initial. Une interruption forcée peut laisser des fichiers temporaires. Le test optatif `GND_MEDIA_FIXTURES=/chemin/mires go test -mod=vendor -race ./cmd/gnd-go2tv` utilise les [mires synthétiques](../../../scripts/README.md).

`main.go` dessert le fichier en lecture seule et pilote AVTransport. `remote.go` pilote castprotocol et airplaycast. L’appairage PIN utilise uniquement une mémoire du processus par interface, identité et adresse. Les mots de passe AirPlay ne sont pas gérés. En DLNA automatique le média reste direct et sa compatibilité dépend du lecteur. Les enceintes AirPlay nécessitent FFmpeg. `remote_adapters_test.go` simule les API de contrôle et ne certifie ni le dialogue réseau de ces deux protocoles ni le matériel.

### Découverte

`discover` accepte `interface` (nom exact ou chaîne vide pour la sélection automatique). Les sondes IPv4 utilisent la première adresse de chaque interface active multicast hors boucle locale, avec au plus 32 sockets. Elles émettent des requêtes SSDP et mDNS toutes les sept secondes et reçoivent les réponses unicast sur port éphémère. Le système filtre les réponses par interface entrante. Les requêtes ne partent qu’après commande explicite.

La route comprend protocole, identifiant, interface, nom, adresse et indicateur audio seul. DLNA conserve l’UUID USN et l’URL HTTP du même hôte. Cast conserve le TXT id et AirPlay le deviceid. Les deux utilisent l’IP source et le port SRV. Une sonde conserve au plus 128 instances mDNS pendant deux secondes ou jusqu’au premier TTL expiré. Les réponses TXT et SRV séparées doivent partager interface, IP source et nom d’instance. Les valeurs contradictoires bloquent le rapprochement pendant cette fenêtre. Les annonces spontanées, mandataires mDNS et IPv6 restent à qualifier. Un indicateur audio seul faux ne garantit pas la lecture vidéo.

La file accepte 32 annonces et le catalogue 256 routes distinctes. Les TTL sont plafonnés à une heure, avec retrait à expiration ou à réception d’un TTL nul complet. `stop_discovery` ferme les sockets puis retire les routes avant la réponse. Les tests emploient des trames construites en mémoire et une interface inexistante.

### Bureau autorisé par GTK

`--ipc-desktop` exige dès le lancement le socket UNIX connecté du portail PipeWire sur le descripteur 3. GTK conserve la session du portail et déclenche l’arrêt à sa fermeture. Après `hello`, ce processus accepte un seul démarrage avec par exemple `"source":{"kind":"desktop","node":42,"audio":true}`. Le booléen `audio` est réservé au bureau, actif par défaut. Avec `false`, la capture ne crée aucun flux audio PipeWire. Vérifier avec `go test -mod=vendor -run TestDesktopAudioJSONL ./cmd/gnd-go2tv`. La découverte et la lecture de fichier restent dans les processus `--ipc`. Un nouvel essai exige un nouveau processus et un nouveau descripteur autorisé.

`desktop.go` utilise MPEG-TS en direct pour DLNA et HLS pour les récepteurs vidéo Cast et AirPlay. La vidéo seule est indiquée par `detail=video_only` sur l’état `playing` si le moniteur PipeWire est absent ou si `audio=false`. La valeur `live` indique l’ouverture du moniteur. Mesurer séparément le son et le retard sur le récepteur. Le moteur ne tente aucune entrée microphone.

Préparer le module avec [l’adaptation du portail](../../portal/README.md) avant les tests Go. L’arrêt annule les requêtes de contrôle, ferme les connexions de diffusion et libère le pipeline. Si un démarrage natif ne répond plus, GTK force la fin du processus dédié après trois secondes. Le lanceur Linux de screencast configure FFmpeg pour s’arrêter si son parent disparaît.

Le serveur de direct limite les connexions à huit, vérifie l’adresse du lecteur et génère un nouveau préfixe aléatoire de 192 bits par session. Le TS accepte les sondes HEAD sans consommer la source et un seul lecteur GET sans recherche. En HLS, seule la playlist et les segments numérotés du répertoire de session sont accessibles. Les tests desktop_http, desktop_dlna et remote_adapters utilisent des requêtes locales et des doubles de lecteurs.

Chaque sonde de découverte signale son état indépendamment. Un refus d’ouverture, d’émission ou de lecture entraîne une nouvelle tentative après 2, 4, 8 puis 16 secondes au maximum. Une sonde saine continue pendant le blocage des autres. Vérifier les erreurs simulées et le rétablissement sans trafic réseau avec `go test -race ./cmd/gnd-go2tv -run TestDiscovery`.

transport.go suit l’ouverture et les premiers échanges HTTP du bureau. Une file bornée à trois transitions transmet ces observations au seul rédacteur JSONL. Vérifier avec `go test -race ./cmd/gnd-go2tv -run Transport`. Le [contrat](../../../protocol/v1/README.md) distingue envoi de données et confirmation du lecteur.

live_start.go accorde 15 secondes à la connexion au lecteur après démarrage du serveur HTTP. La saisie du PIN suspend le compteur. Une confirmation du lecteur et les premiers octets de média sont nécessaires. Les fichiers suivent leur propre chemin de préparation. Sous Linux, adapt.go conserve le thread créateur de ffprobe et FFmpeg jusqu’à Wait pour que le signal de mort du parent couvre toute la durée du processus. Tester avec `go test -race ./cmd/gnd-go2tv -run 'TestLive|TestMediaTool'`.

`airplay1.go` traite uniquement les annonces AirPlay vidéo classiques identifiées par les capacités TXT. Une protection annoncée retire la route classique. Le contrôle suit [la description communautaire du protocole vidéo](https://openairplay.github.io/airplay-spec/video/http_requests.html). Les requêtes /play, /playback-info et /stop utilisent le même identifiant éphémère, sans proxy ni redirection. Une réponse de contrôle est limitée à 64 Kio. Seule une API de statut indisponible permet la lecture de progression par /scrub. Un refus d’authentification termine la tentative.

Le bureau exige le bit HLS. Une sonde précédant l’acceptation de /play reçoit une playlist vide sans segment. Le moteur démarre la capture après acceptation. Vérifier avec `go test -race ./cmd/gnd-go2tv` et le lecteur simulé de check-pipewire.sh en mode airplay1.

En mode bureau, `desktop.go` passe séparément `source.fill`, `source.window`, `source.economy` et `source.software` à BindPortalWithEncoder. Seul `window` active le [filtre de fenêtre](../../portal/README.md). Le plafond à 720p et le choix logiciel sont indépendants. Le moteur transmet le codec connu à la phase `sending`. Les commandes fichier refusent ces champs. Vérifier avec `go test -mod=vendor -race go2tv.app/screencast/capture ./cmd/gnd-go2tv` après préparation du module.

Chaque lecture de fichier reçoit un canal de commandes privé dans controls.go. Le moteur laisse cinq secondes au moniteur pour prendre la demande. Le contrôle dispose ensuite de quatre secondes pour confirmer le nouvel état. DLNA vérifie TrackURI, Cast le MediaSessionID et AirPlay 2 la génération ItemID du client. AirPlay 1 utilise la session HTTP et la vitesse de lecture. Une réponse limitée à la progression ne confirme pas une pause. Certains lecteurs AirPlay ne signalent pas un changement distant de média. L’identification reste limitée aux informations que le récepteur et le client exposent.

La progression des fichiers est optionnelle. controls.go transporte une position absolue en millisecondes par contexte de session. dlna_seek.go exige une URI identique, une durée et l’action Seek annoncée. remote_seek.go contrôle la position et l’état de pause après la demande. Cast adresse le mediaSessionId vérifié. La bibliothèque ne fournit pas le masque des commandes prises en charge. On propose le déplacement sur un flux BUFFERED de durée connue et seule la mesure après commande le confirme. AirPlay 2 dépend de la plage annoncée et accepte des secondes entières. AirPlay 1 emploie la session HTTP et /scrub. Les tests de contrôles s’exécutent avec `go test -race -mod=vendor ./cmd/gnd-go2tv` dans le module préparé.
