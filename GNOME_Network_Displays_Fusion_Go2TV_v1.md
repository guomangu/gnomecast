# GNOME Network Displays — Intégration des fonctions de Go2TV

Cahier des charges et guide d’exécution autonome · v1.0 · 31 décembre 2026  
Cible de référence — Fedora 45 et Ultramarine GNOME, Wayland, PipeWire, Dell XPS 13 Intel Iris Xe, plusieurs écrans et récepteurs réseau dont Fire TV Stick.

## 1. Mandat à donner à l’agent

Travaille dans un dérivé de GNOME Network Displays (GND). Conserve son historique, son application GTK4/libadwaita, sa construction Meson, son fonctionnement Miracast et Chromecast, ses traductions et ses tests. Ajoute dans cette application les fonctions d’émission de Go2TV. L’utilisateur installe un paquet, ouvre une fenêtre, sélectionne une source et un appareil, puis garde la main sur la lecture. Il ne doit ni lancer Go2TV séparément ni saisir de commande.

Mène le projet de l’inventaire jusqu’aux paquets testés. Livre par incréments compilables. À chaque étape, mets à jour docs/progress.md avec le commit, les commandes réellement exécutées, les résultats, les limitations et la prochaine action. Continue les travaux indépendants si un téléviseur, un pilote ou une autorisation manque. Distingue « testé sur matériel », « simulé », « non vérifié » et « incompatible observé ». Ne déclare pas la parité atteinte sur la seule base de la compilation.

**Résultat prioritaire** — diffuser le bureau Wayland avec son et lire un fichier sans partager le bureau, chacun via Miracast, Google Cast, DLNA/UPnP et AirPlay vidéo. Les huit parcours sont obligatoires pour la recette complète. Préserver X11 si disponible. Le transport dépend de la source et des capacités réellement négociées.

**Limites du produit** — application émettrice Linux. Un Fire TV Stick qui reçoit uniquement Miracast ne devient pas un Chromecast. Tester les autres protocoles avec une application réceptrice compatible ou des appareils distincts. Ne promettre ni prise en charge universelle des DRM ni latence identique sur les quatre transports. La création d’un récepteur Android, Sunshine, Moonlight, un module Endmii et une extension Shell relèvent de projets séparés. Préserver une interface locale extensible.

## 2. Contrat fonctionnel et choix du moteur

| ID | Source | Destination | Parcours par défaut | Preuve décisive |
|---|---|---|---|---|
| B1 | Bureau | Miracast | GND WFD P2P ou MICE si annoncé | écran choisi, son, arrêt propre |
| B2 | Bureau | Google Cast | GND CC, Go2TV en secours | une seule capture active, image et son |
| B3 | Bureau | DLNA | Go2TV Cast Desktop et FFmpeg | lecture continue sur un lecteur acceptant le direct |
| B4 | Bureau | AirPlay | Go2TV Cast Desktop, flux vidéo en direct | appairage, image, son, retard mesuré |
| F1 | Fichier | Miracast | nouvelle source GStreamer dans GND | le film continue quand on change de bureau |
| F2 | Fichier | Google Cast | Go2TV, diffusion directe ou adaptation | lecture, pause et reprise si disponibles |
| F3 | Fichier | DLNA | Go2TV, HTTP et contrôle UPnP | requêtes du lecteur et fin de piste |
| F4 | Fichier | AirPlay | Go2TV, mode adapté au récepteur | lecture et reconnexion après appairage |

Pour B1 à B4 inclure l’écran et la fenêtre quand le portail les propose. Pour F1 à F4 couvrir vidéo, audio seul et images. Une enceinte sans vidéo ne satisfait pas B4. Pour Miracast audio seul, générer une image neutre, pour une photo produire une trame fixe à cadence négociée. Si la cible n’accepte pas une fonction, l’expliquer avant la connexion et proposer la meilleure autre route.

### Parité avec Go2TV

Construire docs/parity.md à partir du tag réellement importé. Pour chaque fonction inscrire son point d’entrée amont, le composant repris, l’état, le test et le résultat. Traiter les fonctions suivantes dans les lots indiqués.

- **P0** — huit parcours, choix de l’écran, sélection du fichier, son système, découverte et sélection manuelle du protocole, appairage, arrêt et annulation.
- **P1** — fichiers multiples, dossier et file ordonnée, pistes audio, sous-titres intégrés et externes, photos, URL HTTP(S), radio, métadonnées et jaquettes, répétition, avance, volume et reprise. Réaliser les fonctions disponibles par protocole. Si une commande est impossible, la désactiver avec motif.
- **P2** — reprendre les fonctions restantes du tag dans leur contexte pertinent, y compris entrée standard par outil local, lecture de torrents autorisés sur demande explicite, contrôle en ligne de commande et accès web facultatif. Les entrées CLI et web pilotent le même gestionnaire de sessions. Garder le réseau pair-à-pair et le serveur web inactifs par défaut. Documenter tout écart avec le tag avant de parler de parité complète.
- **P3** — sessions simultanées, diffusion d’une source vers plusieurs appareils, MPRIS, ouverture depuis Fichiers, diagnostic exportable et paquets secondaires. Ne pas conditionner les huit parcours de base à ces extensions.

## 3. Carte du code et des briques à réutiliser

Les chemins ci-dessous ont été repérés dans les sources amont consultées. Les nouveaux noms de classes et de messages proposés dans la suite sont des choix de conception. Vérifier les signatures contre les révisions figées avant toute modification.

### 3.1 GNOME Network Displays, dépôt principal

| Repère amont | Travail |
|---|---|
| [src/meson.build](https://github.com/GNOME/gnome-network-displays/blob/HEAD/src/meson.build) | conserver les cibles app, daemon et stream lorsqu’elles sont activées. Ajouter les sources partagées et le binaire Go dans libexec |
| src/app/nd-window.c | extraire progressivement la sélection de source, les demandes de portail et la durée de vie de stream_sink dans un objet par session |
| src/app/nd-sink-list-model.c et nd-sink-row.c | afficher appareils, protocoles, état et incompatibilités dans le modèle GTK existant |
| src/nd-provider.c, nd-meta-provider.c, nd-meta-sink.c | agréger les découvertes, conserver les routes distinctes derrière un appareil |
| src/nd-sink.h et nd-sink.c | conserver start_stream, stop_stream et to_uri. Les signaux create-source et create-audio-source renvoient chacun un GstElement sans argument additionnel |
| src/nd-wfd-p2p-*, nd-nm-device-registry.c | conserver découverte P2P et cycle de connexion NetworkManager |
| src/nd-wfd-mice-*, src/wfd/ | conserver les sessions Miracast sur infrastructure, négociation, RTSP et chaîne d’encodage |
| src/nd-cc-*, src/cc/ | préserver Google Cast natif et les tests existants |
| src/nd-sd-*, option systemd_resolved | tester la variante systemd-resolved et la variante Avahi de la découverte |
| src/nd-pulseaudio.c, nd-firewalld.c | vérifier la compatibilité avec pipewire-pulse et conserver le comportement existant sans modifier globalement le réseau |
| src/nd-manager.c, src/org.gnome.NetworkDisplays.Manager.xml | préserver Displays, StartStream(sink_uuid) et StopStream(stream_unit_name). Ne pas changer les valeurs publiques des protocoles |
| src/nd-dummy-*, tests/ | réutiliser les doubles WFD et CC. Ajouter un faux moteur Go et des lecteurs de test |

Attention aux énumérations. Les entiers internes de NdSinkProtocol incluent des valeurs factices. La représentation D-Bus documente 1 pour P2P, 2 pour MICE et 3 pour Chromecast. Utiliser une conversion explicite couverte par tests. Pour les nouvelles fonctions, ajouter une interface versionnée distincte si l’API publique est étendue.

### 3.2 Go2TV, moteur auxiliaire

Le [go.mod](https://github.com/alexballas/go2tv/blob/HEAD/go.mod) consulté déclare go2tv.app/go2tv/v3, Go 1.27.5 et go2tv.app/screencast. Relire les exigences après verrouillage. Le point d’entrée [cmd/go2tv/go2tv.go](https://github.com/alexballas/go2tv/blob/HEAD/cmd/go2tv/go2tv.go) importe les paquets suivants. Leur présence ne garantit pas que leur API soit autonome.

| Paquets à examiner | Stratégie de reprise |
|---|---|
| devices, internal/devicelist | découverte, identifiants, description des appareils et événements de disparition |
| castprotocol, soapcalls | suivre les appels réels de contrôle Cast et UPnP depuis la CLI |
| httphandlers | serveur de médias, gestion des plages d’octets, flux et arrêt |
| internal/playback | isoler commandes de lecture, état, progression et annulation |
| airplaycreds, internal/airplaycli | remplacer la saisie terminal par un événement GTK, adapter la persistance des secrets |
| metadata, internal/castsubtitles, internal/cliartwork | conserver les traitements sans dépendance graphique |
| internal/gui, go2tv.app/screencast | localiser Cast Desktop, extraire seulement la logique sans importer la fenêtre Fyne |
| internal/servermode, internal/torrentstream | réutilisation en P2 après audit des accès réseau et du stockage |

Créer cmd/gnd-go2tv dans une copie figée du module Go2TV pour respecter les règles d’importation des paquets internal de Go. Préférer une archive source vérifiée et une série de correctifs suivis dans le dépôt principal. Si tous les paquets utiles sont devenus publics, importer directement le module. Ne pas analyser le texte de la CLI ni automatiser la fenêtre Fyne. Ne pas importer le serveur web pour piloter le bureau.

### 3.3 Dépendances transversales

| Besoin | Briques et règles |
|---|---|
| Interface | GTK4, libadwaita, GLib/GIO, GObject, gettext, GSettings, Meson et Ninja déjà utilisés par GND |
| Capture | [libportal](https://github.com/flatpak/libportal), [portail ScreenCast](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.ScreenCast.html), [PipeWire](https://pipewire.org/), [screencast](https://github.com/alexballas/screencast). Choisir un seul propriétaire par capture |
| Audio | routage existant GND, PipeWire, compatibilité PulseAudio. Examiner WirePlumber seulement pour la sélection avancée |
| Média | [GStreamer](https://gstreamer.freedesktop.org/documentation/), GstDiscoverer, gst-rtsp-server, [FFmpeg et ffprobe](https://ffmpeg.org/documentation.html). Garder le transcodage dans le moteur concerné |
| Réseau | libnm, Avahi ou resolved, découverte Go2TV mDNS et SSDP. Ajouter GSSDP/GUPnP uniquement si un manque est démontré |
| Identifiants | [libsecret](https://gnome.pages.gitlab.gnome.org/libsecret/) et service Secret Service de la session utilisateur |
| Tests | GLib g_test, GstHarness ou GstTestClock, go test, httptest, bus D-Bus isolé, récepteurs simulés et matériels |

## 4. Architecture cible

La fenêtre GTK reste l’unique interface. Le cœur GLib choisit un appareil, une route et une source. Les moteurs natifs restent en C. Un exécutable Go privé expose les traitements de Go2TV. Éviter une troisième pile Rust, un service système obligatoire et une seconde base de préférences.

1. **NdSourceSpec** contient type, référence de fichier ou URI, piste, sous-titres, options de capture et durée éventuelle. Le sélecteur de fichier fournit un GFile. Ne pas supposer qu’un chemin local existe.
2. **NdRoute** contient moteur, protocole, identifiant amont, interface, adresse et capacités connues. Distinguer inconnu, pris en charge et refusé.
3. **NdDevice** regroupe plusieurs routes confirmées. Conserver les détails d’origine, même après regroupement.
4. **NdCastSession** possède un UUID, une génération, un GCancellable, la route, la source, les signaux, le processus éventuel et les ressources de nettoyage. La fenêtre observe son état.
5. **NdGoProvider et NdGoSink** adaptent la découverte et les sessions Go au modèle GND. Dissocier la sélection d’une route du choix automatique de NdMetaSink. Ne jamais lancer le premier moteur disponible sans vérifier sa compatibilité.
6. **NdFileSource** fournit les éléments GStreamer à WFD. Le code de capture d’écran existant reste disponible dans un fournisseur séparé.

Les noms sont proposés. Adapter les conventions de nommage du dépôt. Ne pas modifier la signature publique de start_stream pour y passer un chemin. Configurer la session avant le démarrage, puis connecter les fabriques au sink effectif renvoyé par nd_sink_start_stream selon le cycle existant. Vérifier par test que le premier signal ne peut être manqué. Les signaux utilisent first_wins, donc un seul gestionnaire de source par type et par flux.

### 4.1 Interface privée GTK ↔ Go

Démarrer le binaire depuis libexec avec GSubprocess, sans shell. Un processus de découverte partagé et un processus par session constituent le premier modèle d’isolation. Lors du démarrage d’une session, transmettre la description de route nécessaire à sa résolution sans dépendre d’un objet en mémoire du processus de découverte. Éviter un deuxième balayage complet. Utiliser stdin/stdout en JSON UTF-8 délimité par retour à la ligne, stderr réservé aux diagnostics filtrés. Aucune donnée vidéo brute dans JSON.

Exemple de contrat à implémenter, dans l’ordre des échanges. Chaque ligne est un message indépendant.

```jsonl
{"v":1,"id":"1","op":"hello","features":["files","desktop"]}
{"v":1,"reply":"1","ok":true,"features":["files","desktop","pairing"]}
{"v":1,"id":"2","op":"start","session":"s1","generation":1,"route":{"protocol":"dlna","device":"uuid:demo","interface":"wlan0","location":"http://192.0.2.10:8080/device.xml"},"source":{"kind":"file","path":"/example/film.mp4"}}
{"v":1,"reply":"2","ok":true,"session":"s1"}
{"v":1,"event":"state","session":"s1","generation":1,"seq":1,"state":"connecting"}
{"v":1,"event":"state","session":"s1","generation":1,"seq":2,"state":"playing"}
{"v":1,"id":"3","op":"stop","session":"s1","generation":1}
```

- Méthodes obligatoires — hello, discover, stop_discovery, start, cancel, stop, status, pair_reply. Ajouter pause, resume, seek, volume et sélection de piste quand disponibles. Exprimer les temps en millisecondes, volume entre 0 et 1.
- Événements — device_added, device_changed, device_removed, pairing_required, state, progress, warning, error, ended. Une réponse positive à start signifie « ordre accepté ». Attendre une preuve de lecture pour afficher « En cours ».
- Plafonner chaque ligne à 256 Kio, refuser version majeure inconnue, ignorer les champs optionnels inconnus, imposer une file bornée. Ne pas bloquer la boucle principale GTK. Lire stderr en continu. Regrouper les progressions à quatre mises à jour par seconde.
- Pour un chemin non accessible, transmettre un descripteur hérité à la création du processus via GSubprocessLauncher ou préparer une copie temporaire privée après vérification de l’espace et information de l’utilisateur. Ne jamais ouvrir un chemin donné par un appareil distant.
- EOF du parent implique arrêt de la session et des enfants FFmpeg. Après stop, attendre 3 s puis terminer uniquement les processus possédés encore vivants. Attendre leur fin et fermer les descripteurs. stop répété doit réussir sans effet secondaire.

### 4.2 Cycle de vie et erreurs

Trajet nominal — préparation, autorisation si nécessaire, connexion, appairage éventuel, mise en mémoire tampon, lecture, arrêt, terminé. Autoriser pause et reprise selon capacités. De tout état actif, accepter annulation et erreur. Séparer l’état utilisateur des états réseau historiques de NdSink. Les notifications obsolètes d’une ancienne génération doivent rester sans effet.

| Code proposé | Action du programme |
|---|---|
| PORTAL_DENIED ou PORTAL_CLOSED | arrêter sans relancer la capture. Ne jamais basculer vers une capture X11 après refus |
| NO_ROUTE ou DEVICE_LOST | conserver la position du média, vérifier l’interface et proposer une reconnexion |
| PAIRING_REQUIRED ou PAIRING_REJECTED | afficher une boîte attachée à la fenêtre. Ne pas répéter un code refusé |
| CODEC_MISSING ou TRANSCODER_FAILED | indiquer le composant absent, essayer une fois le profil logiciel si possible |
| HTTP_UNREACHABLE | indiquer adresse et interface locales, premier accès du lecteur et état du serveur sans publier le jeton |
| UNSUPPORTED_LIVE ou UNSUPPORTED_MEDIA | décrire la contrainte du lecteur, proposer adaptation ou autre route explicitement compatible |
| HELPER_CRASH ou IPC_MISMATCH | libérer les ressources, conserver GND natif, signaler la version du composant |
| SOURCE_CHANGED ou ACCESS_REVOKED | interrompre la lecture et demander une nouvelle sélection |

Valeurs initiales à ajuster après mesures — 3 s pour hello, 15 s pour connexion LAN, 45 s pour négociation P2P. Suspendre les délais techniques pendant la décision du portail ou la saisie du PIN. Sur perte transitoire, deux essais espacés de 2 puis 5 s pour un fichier sur le même appareil confirmé. Pour une capture, ne reprendre que si la session du portail est encore autorisée, la cible identique et la reprise activée. Jamais de bascule silencieuse vers un autre écran ou appareil.

## 5. Implémentation des parcours multimédias

### 5.1 Bureau Wayland

1. Choisir le moteur avant la demande de capture. GND conserve sa session libportal pour B1 et B2. Pour B3 et B4 extraire le chemin Cast Desktop de Go2TV et vérifier qui ouvre le portail. Une seule boîte de sélection par démarrage.
2. Vérifier le parent de la boîte sous Wayland, la propagation de l’annulation, le nœud PipeWire et les dimensions effectives. Si le moteur Go ne sait pas transmettre le parent, adapter la couche de capture ou confier le portail à GTK et transmettre le FD distant et les identifiants de nœuds à un moteur capable de les consommer. Un identifiant de nœud seul ne suffit pas.
3. Tester écran 4K à 200 %, écran secondaire à 100 %, fenêtre redimensionnée, rotation, station d’accueil retirée et écran débranché. Recalculer l’échelle avec le format négocié, conserver le ratio, borner les files vidéo et abandonner les trames anciennes en direct.
4. Vérifier séparément l’audio pour chaque moteur. Capturer le moniteur de la sortie sélectionnée avec la couche audio disponible. Ne pas prendre le microphone par défaut. Si la capture Go fournit seulement l’image, ajouter une entrée audio à FFmpeg, aligner les horodatages et surveiller la dérive. Proposer la vidéo seule si le son est indisponible.
5. À la fermeture du portail, arrêter immédiatement le transport, restaurer le routage audio modifié par la session et afficher la cause. Ne pas écraser un changement de sortie effectué entre-temps par l’utilisateur.

Go2TV décrit AirPlay Desktop comme une diffusion en direct avec plusieurs secondes de retard possibles. Afficher cet avertissement. Pour DLNA, certains lecteurs exigent une taille connue ou refusent le direct. Ne pas inventer une durée, un Content-Length ou une capacité de recherche.

### 5.2 Fichier vers Miracast, chantier spécifique

Réaliser une preuve de faisabilité dès le premier cycle de développement. L’acceptation exige un démarrage sans portail ScreenCast et sans capture de la sortie audio du bureau.

1. Tracer les signaux create-source et create-audio-source depuis src/app/nd-window.c jusqu’au producteur WFD. Relever les caps, la présence de pads statiques, les threads, les changements d’état et le moment de création du média RTSP. Chercher aussi les demandes de portail anticipées à l’initialisation de la fenêtre.
2. Ajouter une fabrique de test qui expose videotestsrc et audiotestsrc à faible volume. Valider la négociation et l’arrêt avec le faux sink puis un lecteur réel. Le choix source fichier doit contourner toute ouverture du portail de bureau et tout routage du son système.
3. Utiliser GstDiscoverer de façon asynchrone, puis un seul démultiplexage et un seul décodage du média. Sélectionner les pistes par identifiant de flux. Avec uridecodebin3 ou decodebin3, brancher les pads dynamiques après examen des caps. Ignorer proprement les pistes non retenues.
4. Préférer un bin commun si le pipeline WFD accepte deux pads fantômes dans le même parent. Si les deux signaux exigent des éléments indépendants, construire un pipeline producteur unique avec deux appsink et deux appsrc consommateurs. Ne jamais ajouter deux fois le même GstElement à des parents différents.
5. Vidéo — queue, conversion, rotation selon métadonnées, mise à l’échelle et cadence selon la négociation, composition des sous-titres avant encodage. Audio — queue, audioconvert, audioresample et format demandé. Conserver le muxeur, le serveur RTSP et les encodeurs WFD existants. Ne pas encoder une première fois dans FFmpeg.
6. En mode pont, convertir PTS et segments des deux pistes vers une origine commune de running time. Préserver les durées et la synchronisation. Bornes initiales de 500 ms de tampon par piste à affiner. Aucune attente bloquante dans le thread GTK. En lecture de fichier, appliquer une contre-pression contrôlée plutôt que perdre les trames.
7. Pour pause locale, maintenir le transport vivant avec image figée et silence si nécessaire. Pour seek, purger les files, incrémenter la génération, effectuer une recherche avec flush, rebaser les timestamps sans recul sur le transport et demander une image clé. Désactiver la recherche sur une source non positionnable.
8. Pour vidéo muette, omettre l’audio ou générer du silence selon le profil. Pour photo, imagefreeze et durée configurable. Pour musique, image neutre ou pochette. À EOS, vider les tampons, passer au fichier suivant ou arrêter. À l’annulation, débloquer les files et ramener les pipelines à NULL.
9. Vérifier sur le téléviseur qu’une notification, un changement de fenêtre, le microphone et une autre musique du PC ne sont jamais diffusés. Exécuter cette vérification avec une mire et un son de test inoffensifs.

### 5.3 Fichiers, URL et sous-titres vers Go2TV

- Examiner conteneur, codecs, profil, canaux, pistes, débit et rotation. Préférer successivement lecture directe, changement de conteneur sans réencodage, conversion de la piste incompatible puis transcodage complet. Conserver le fichier original en lecture seule.
- Réutiliser la gestion HTTP de Go2TV. Pour un média fini positionnable, vérifier HEAD et GET, type MIME, longueur exacte, plages valides avec 206 et Content-Range, plages hors limites avec 416. Désactiver la recherche quand la sortie ne peut pas être repositionnée.
- Choisir les sous-titres natifs quand disponibles. Sinon convertir dans un format accepté ou incruster après accord, avec indication du coût vidéo. Tester accents français, caractères arabes, pistes multiples et décalages.
- Traiter les URL avec authentification côté émetteur si nécessaire. Ne pas fournir de cookies, clés S3 ni URL privées à un téléviseur. Limiter les redirections et réévaluer chaque destination. Pour une future source chiffrée Endmii, consommer un flux local autorisé et ne conserver aucun fichier déchiffré durable.
- File d’attente par session. L’ajout, le réordonnancement et le retrait d’un élément futur ne doivent pas interrompre la piste courante. Préparer l’élément suivant sans ouvrir un second transport incompatible.

### 5.4 Performances et qualité

Débuter avec le profil compatible négocié, viser 1080p30 sur le Dell si accepté. Ne proposer 1080p60 ou 4K qu’après vérification de bout en bout. Vérifier Intel VA-API avec vainfo, gst-inspect-1.0 et un encodage réel. Tester les encodeurs disponibles dans chaque environnement de distribution. FFmpeg et GStreamer peuvent exposer des capacités différentes. Garder une voie logicielle. Ne pas imposer H.264/AAC à une session qui négocie autre chose.

Mesurer démarrage, latence par mire horodatée, CPU, mémoire, débit, trames perdues, dérive audio/vidéo et coût de conversion BGRA en 4K. Comparer à GND et Go2TV d’origine sur la même machine. Viser moins de 150 ms de décalage son/image sur 30 minutes, distinct du retard global du direct. Publier les mesures avant optimisation. En session multiple, partager la capture seulement avec accord explicite et profil compatible. Un échec d’une cible ne doit pas arrêter les autres.

## 6. Découverte, réseau et protection des données

- Utiliser les identifiants de protocole et l’interface pour identifier une route. Pour un rapprochement interprotocole, exiger une identité commune fiable ou confirmation manuelle. Une IP et un nom identiques ne suffisent pas. Conserver un moyen de séparer deux appareils.
- Dédupliquer les annonces Cast de GND et Go2TV en conservant les deux moteurs. Respecter les durées de vie des annonces, gérer leur retrait et le retour de veille. Sur disparition d’une annonce, vérifier l’état du transport actif avant de l’arrêter.
- Sélectionner l’adresse source selon la route réellement utilisée vers le lecteur. Tester Ethernet, Wi-Fi, IPv4, IPv6 avec portée locale, VPN et Wi-Fi Direct. Ne pas annoncer localhost ou une adresse du tunnel au lecteur LAN. Respecter le coupe-circuit et les restrictions du VPN.
- Diagnostiquer mDNS UDP 5353, SSDP UDP 1900, les connexions de contrôle négociées et les connexions entrantes du téléviseur au serveur de médias. Ce sont des indices de diagnostic et non une liste exhaustive de ports. Ne pas désactiver nftables ou firewalld. Ne pas injecter de règles permanentes. Afficher les sockets réellement ouverts, l’interface et la durée de session.
- Limiter le service HTTP à l’interface requise et aux ressources de la session. Utiliser une URL imprévisible éphémère par ressource, interdire le parcours de répertoires, borner les requêtes et invalider l’accès à l’arrêt. Éviter tout serveur généraliste accessible sur le LAN. Informer que les transports locaux ne garantissent pas tous le chiffrement.
- Traiter les descriptions SSDP, XML, métadonnées, noms d’appareil et URLs comme données non fiables. Délais et tailles bornés, aucune entité externe, aucune exécution shell. Séparer le traitement d’un service LAN annoncé de celui d’une URL Internet fournie par l’utilisateur.
- Pour AirPlay, examiner airplaycreds avant le premier essai. Le README Go2TV indique que son fichier d’appairage peut contenir des clés et mots de passe en clair. Fournir un stockage Secret Service ou garder les secrets uniquement en mémoire. Ne jamais lire ou migrer les fichiers personnels Go2TV sans action explicite. Proposer « Oublier cet appareil ».
- Pour le mode web facultatif, lier à la boucle locale par défaut, authentifier la session, vérifier origine et requêtes de modification, ne publier que les dossiers explicitement choisis. Aucune écoute réseau par défaut au lancement de GTK hors découverte nécessaire.

## 7. Interface utilisateur

1. **Source** — boutons Écran, Fenêtre, Fichier, URL et File. Afficher le nom du média et sa durée. Le bouton Écran ne doit lancer la demande de capture qu’après sélection de la cible et action de diffusion.
2. **Destination** — recherche, appareils récents, symboles de protocoles, filtre d’interface et choix Automatique ou explicite. Montrer l’explication d’une incompatibilité et le moteur choisi dans les détails.
3. **Options** — son système en mode bureau, piste du média en mode fichier, sous-titres, qualité automatique, profil économie et accélération. Afficher la conversion prévue et la latence éventuelle.
4. **Session** — aperçu de la source sous forme de libellé, destination, état, volume, lecture, barre de progression si possible et bouton Arrêter toujours accessible. Distinguer « connecté », « en attente du téléviseur » et « lecture confirmée ».
5. **Diagnostic** — moteur, protocole, interface, codec, raison du repli, erreurs et export expurgé. Supprimer clés, chemins personnels, PIN, jetons, identifiants et adresses sensibles de l’export par défaut.
6. **Accessibilité** — navigation au clavier, lecteurs d’écran, libellés explicites, états autres que par couleur, mode sombre et traduction française. Garder l’application fonctionnelle à petite largeur. Fermer la fenêtre stoppe la capture par défaut. Pour continuer en arrière-plan exiger un choix clair et fournir une commande d’arrêt persistante.

## 8. Workflow de développement autonome

### Lot 0 — Reproduire les bases

Lire les instructions du dépôt. S’il existe un projet local, examiner git status et les remotes, préserver les modifications et travailler dans une branche ou un worktree isolé. Pour un répertoire neuf, exemple de préparation sans installation système automatique :

```bash
git clone https://gitlab.gnome.org/GNOME/gnome-network-displays.git gnd
git clone https://github.com/alexballas/go2tv.git go2tv
git -C gnd rev-parse HEAD
git -C go2tv rev-parse HEAD
git -C gnd describe --tags --always
git -C go2tv describe --tags --always
git -C gnd switch -c feature/go2tv-integration
```

Choisir des versions qui contiennent effectivement les fonctions requises. Consigner les deux SHA, les tags, les empreintes des archives, les licences, les versions Go et Meson et la configuration dans upstream.lock. Remplacer les liens mobiles de cette spécification par des permaliens dans docs/upstream.md. Comparer la version Fedora et l’amont. Pour Fedora, si l’environnement autorise l’installation des dépendances, utiliser dnf builddep gnome-network-displays avec les dépôts de sources appropriés. Vérifier les dépendances supplémentaires dans Meson et go.mod.

```bash
cd gnd
meson setup build-baseline --buildtype=debugoptimized
meson configure build-baseline
meson compile -C build-baseline
meson test -C build-baseline --print-errorlogs
git grep -nE 'create-source|create-audio-source|nd_sink_start_stream|xdp_portal_create_screencast'
cd ../go2tv
go version
go mod download
go mod verify
go list ./...
git grep -nE 'Cast Desktop|screencast|airplaycreds|exec.CommandContext' -- '*.go'
go test ./...
```

Ces commandes sont un point de départ. Identifier les options Meson effectivement disponibles et les tests nécessitant un affichage. Sauvegarder les échecs initiaux, reproduire les cas avec les programmes d’origine et distinguer les régressions. Ne pas désactiver les vérifications TLS ou les tests pour obtenir un résultat vert.

### Lots 1 à 10 — Un incrément vérifiable par lot

| Lot | Travail et dépendances | Condition de sortie |
|---|---|---|
| 1 | Après 0, deux prototypes indépendants. Injecter une mire WFD et démarrer un fichier DLNA depuis un petit binaire Go sans Fyne | démontrer les deux chemins, identifier les dépendances cachées, documenter le premier point bloquant éventuel |
| 2 | Extraire NdCastSession et NdSourceSpec. Garder l’interface actuelle pendant ce refactoring | B1 et B2 sans régression, annulation et deuxième lancement testés |
| 3 | Ajouter option Meson, intégration du module Go, protocole privé et faux auxiliaire | hello, arrêt, crash et mauvaise version testés, application utilisable sans auxiliaire |
| 4 | Unifier découverte et sélection de route. Brancher la liste GTK et les capacités | appareils homonymes séparés, doublons Cast regroupés, interface imposée respectée |
| 5 | Brancher F3 puis F2 et F4. Intégrer HTTP, appairage et gestion des secrets | média joué jusqu’au bout, arrêt, nouvelle lecture et erreurs remontées |
| 6 | Finaliser F1 à partir du prototype et du lot 2 | film autonome, aucune capture du bureau, pause et fin de piste propres |
| 7 | Extraire Cast Desktop pour B3 et B4 puis secours B2 | un seul portail, audio validé, refus respecté, retard mesuré |
| 8 | Réaliser P1, réglages, diagnostics et accélération | matrice des pistes, formats et profils complétée, repli logiciel prouvé |
| 9 | Réaliser P2 puis P3 par fonctionnalités indépendantes, derrière options si nécessaire | rapport de parité, isolation des sessions, arrêt indépendant, aucun serveur facultatif actif par défaut |
| 10 | Paquets, campagnes matérielles, documentation et contrôle des licences | installation propre, mise à jour, retour arrière, rapport final et artefacts reproductibles |

À chaque lot, exécuter les tests concernés puis la suite de régression. Si un défaut amont existe, le documenter et l’isoler. En cas de blocage matériel, livrer un scénario reproductible et conserver le statut « non vérifié ». Ne pas publier ni pousser vers les dépôts amont sans demande.

### Arborescence proposée des ajouts

```text
src/nd-cast-session.[ch]
src/nd-source-spec.[ch]
src/nd-route.[ch]
src/nd-go-provider.[ch]
src/nd-go-sink.[ch]
src/nd-go-client.[ch]
src/nd-file-source.[ch]
src/app/nd-source-picker.[ch]
src/app/nd-session-view.[ch]
subprojects/go2tv.wrap
subprojects/packagefiles/go2tv/
protocol/v1/
tests/fixtures/
tests/integration/
packaging/
docs/
upstream.lock
```

Pour la construction Go, préparer une étape explicite de récupération vérifiée puis une compilation hors ligne avec les dépendances nécessaires. Ne pas télécharger une toolchain à l’exécution. Dans le module préparé incluant cmd/gnd-go2tv, contrôler go list -deps ./cmd/gnd-go2tv, lancer go test -race sur les paquets modifiés si la cible le permet, puis go build -mod=vendor -trimpath -buildvcs=false -o "$OUT/gnd-go2tv" ./cmd/gnd-go2tv avec OUT absolu et vendor préparé. Ne pas importer la GUI Fyne dans la fermeture des dépendances du moteur. Garder les modifications amont sous forme de correctifs réapplicables. Tester leur réapplication dans un répertoire vide.

## 9. Tests, mesures et critères de réception

### Automatisation continue

- Matrice Meson avec et sans auxiliaire, variantes Avahi et resolved si les dépendances existent, application seule puis application avec daemon. Exécuter les tests historiques dont les événements client WFD. Contrôler l’interface D-Bus par introspection.
- Tests GLib de sélection de route, déduplication, expiration, transitions, arrêt idempotent, réponse tardive et sélection explicite. Tester le cas où le sink effectif diffère du sink sélectionné.
- Tests croisés C et Go lisant les mêmes exemples JSON. Inclure ligne partielle, JSON invalide, dépassement, ordre d’événements, EOF, processus arrêté, erreur d’appairage, minuterie et reprise.
- Générer localement des fixtures libres avec mires et sons synthétiques. Inclure MP4 H.264/AAC, MKV avec deux pistes et sous-titres, WebM, FLAC, JPEG, PNG, fichier tronqué, nom Unicode, chemin avec espaces et fichier supérieur à 4 Gio pour les plages. Adapter les encodeurs selon le laboratoire et noter les absences.
- Utiliser un serveur et un lecteur HTTP de test, un faux périphérique SSDP/UPnP, des faux événements Cast et AirPlay, une horloge contrôlée GStreamer et les sinks factices GND. Tester l’accès refusé après stop et l’absence de secrets dans les logs.
- Tester le changement de protocole, le redémarrage de l’auxiliaire et la disparition de FFmpeg. Vérifier qu’un échec de la fonction Go n’empêche pas la sélection de Miracast natif.
- Lancer les vérifications mémoire C avec les outils disponibles, les tests de concurrence Go et 30 cycles démarrage/arrêt. Vérifier le nombre de fichiers ouverts, threads, processus FFmpeg, ports d’écoute, sessions portail et connexions P2P. Aucune ressource de session ne doit subsister.

### Recette physique

Prévoir un Fire TV Stick avec mode de partage d’écran confirmé pour B1 et F1, un vrai récepteur Google Cast, un lecteur DLNA acceptant le direct et une cible AirPlay vidéo. Tester séparément les applications réceptrices tierces. Relever modèle, version du système et version de l’application. Sur le Fire TV, ouvrir le mode de duplication avant B1 ou F1 lorsque le modèle le requiert. Ne pas confondre absence de ce mode et bogue de l’émetteur.

1. Pour chaque parcours B1 à F4, lancer trois sessions à froid, relever le temps de première image et de premier son, puis maintenir une session de 30 minutes. Examiner la mire et une référence de synchronisation. Arrêter depuis GTK puis depuis la cible.
2. Faire une session longue de deux heures sur chaque moteur principal. Tester 100 %, 150 % et 200 % de mise à l’échelle, deux écrans et un dock. Comparer capture d’écran et de fenêtre.
3. Débrancher le réseau, mettre en veille, refuser le portail, retirer le téléviseur, changer de Wi-Fi, activer le VPN et exécuter un test avec pare-feu restrictif. Vérifier le respect des règles réseau et la précision des diagnostics.
4. En mode fichier, déclencher un changement de bureau et un son local distinct. Vérifier qu’ils ne sont ni vus ni entendus sur la cible. En mode fenêtre, déplacer une autre fenêtre devant la sélection. Consigner le comportement du portail.
5. Avec deux récepteurs, démarrer deux médias différents, mettre le premier en pause, ajouter un fichier au second et arrêter le premier. Vérifier que le deuxième reste actif. Une synchronisation parfaite entre protocoles n’est pas exigée.
6. Après chaque test, vérifier que le routage audio et l’état réseau de départ sont restaurés. Tester également avec un fichier sélectionné via le portail Flatpak.

Dans docs/validation.csv, conserver au minimum les champs suivants.

```csv
id,commit_gnd,commit_go2tv,paquet,os,session,recepteur,firmware,interface,source,protocole,moteur,codec,resolution,fps,demarrage_ms,latence_ms,ecart_av_ms,duree_min,cpu_pct,rss_mio,resultat,preuve,anomalie
```

**Critères bloquants** — capture après refus ou arrêt, diffusion à une autre cible, fuite de secret, exposition du bureau en mode fichier, perte de données, blocage de GTK, processus de capture orphelin ou régression des fonctions initiales. Corriger avant livraison stable. Une recette incomplète peut donner lieu à une préversion accompagnée de la liste des essais manquants.

## 10. Distribution, maintenance et livraison

- **RPM Fedora en premier.** Installer le moteur dans libexec avec l’application, déclarer précisément les dépendances d’exécution. Vérifier install et désinstallation dans un environnement propre. Définir une identité de développement distincte pour éviter les collisions de fichiers, schémas, bus et unités avec la version système. Ne pas usurper l’identité du projet amont lors d’une publication indépendante.
- **Flatpak ensuite.** Inclure le moteur et ses bibliothèques dans le même bac à sable. Vérifier les codecs, le portail des fichiers, le réseau et les interfaces D-Bus réellement nécessaires. Documenter le minimum de permissions. Si Wi-Fi Direct est inaccessible, fournir un diagnostic et conserver les transports LAN. Évaluer un composant hôte facultatif seulement après avoir établi la cause.
- **AppImage enfin.** Vérifier les chemins libexec, ressources GTK, schémas, traductions et greffons multimédias sur une machine propre. Inventorier les services hôte nécessaires. Ne pas présenter le paquet comme autonome pour les pilotes ou NetworkManager.
- **Licences.** Vérifier chaque fichier et dépendance au SHA livré. Conserver la licence de GND et les avis d’origine. Les en-têtes examinés de NdSink indiquent GPL-3.0-or-later. Go2TV annonce MIT. Conserver l’avis MIT avec les copies et adaptations. Auditer séparément les options de construction FFmpeg, les codecs, les dépendances Go et les contenus redistribués. Produire la nomenclature des composants, les textes et les sources correspondantes nécessaires. Ne pas déduire la licence d’un paquet de celle du seul code Go.
- **Mises à jour.** Pour chaque nouveau tag, comparer go.mod, la capture, les handlers HTTP, l’appairage, les interfaces NdSink et le XML D-Bus. Réappliquer les correctifs, rejouer les huit parcours, conserver la version précédente jusqu’à validation. Prévoir une désactivation du moteur Go au démarrage et tester le retour au comportement natif.

### Livrables de l’agent

- Code du dérivé, historique lisible, sources du moteur Go et correctifs, upstream.lock, scripts de construction et pipeline CI.
- Manuel utilisateur français avec exemples Fire TV, duplication du bureau, lecture autonome, appairage et dépannage Wayland, VPN et pare-feu.
- docs/architecture.md, docs/upstream.md, docs/parity.md, docs/progress.md, contrat JSON versionné et exemples exécutés par les tests.
- Rapport de tests, docs/validation.csv, mesures comparatives, défauts connus, fonctionnalités non validées et procédure de retour arrière.
- RPM, Flatpak et AppImage selon état réel, sommes de contrôle, inventaire des dépendances et licences. Si un format est bloqué, préciser la cause et fournir les scripts et résultats disponibles.

### Références de départ

- [GNOME Network Displays, dépôt canonique](https://gitlab.gnome.org/GNOME/gnome-network-displays) et [miroir GitHub](https://github.com/GNOME/gnome-network-displays).
- [Interface NdSink](https://github.com/GNOME/gnome-network-displays/blob/HEAD/src/nd-sink.h), [signaux GObject](https://github.com/GNOME/gnome-network-displays/blob/HEAD/src/nd-sink.c), [fenêtre GTK](https://github.com/GNOME/gnome-network-displays/blob/HEAD/src/app/nd-window.c), [contrat Manager](https://github.com/GNOME/gnome-network-displays/blob/HEAD/src/org.gnome.NetworkDisplays.Manager.xml).
- [Go2TV, fonctionnalités et Cast Desktop](https://github.com/alexballas/go2tv), [versions](https://github.com/alexballas/go2tv/releases), [construction](https://github.com/alexballas/go2tv/blob/HEAD/Makefile).
- [Fedora, paquet GND](https://packages.fedoraproject.org/pkgs/gnome-network-displays/gnome-network-displays/), [Flathub, Go2TV](https://flathub.org/apps/app.go2tv.go2tv).
- [GStreamer appsrc](https://gstreamer.freedesktop.org/documentation/app/appsrc.html), [appsink](https://gstreamer.freedesktop.org/documentation/app/appsink.html), [RTSP Server](https://gstreamer.freedesktop.org/documentation/gst-rtsp-server/).

Cette spécification repose sur une lecture ciblée du code et de la documentation amont. Elle ne constitue ni un correctif déjà appliqué ni une certification matérielle. La première tâche de l’agent reste de figer et reproduire les versions effectivement retenues.
