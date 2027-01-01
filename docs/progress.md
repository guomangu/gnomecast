# État de la qualification

## Preview42

Base 407e515, HAP 1b34765, intégration 36f473c sur main. Qualification bloquée. Aucun RPM 42 produit. Voir le [profil et ses limites](audit-receiver-protocols.md).

- Go 1.27.5, module préparé hors ligne. go vet et scripts/check-hap.py réussis. Le test d’interopérabilité utilise le client Go2TV du module avec un overlay de test, deux modes d’appairage et une lecture chiffrée de /info sur net.Pipe. Les trois répétitions passent.
- Binaire du moteur compilé avec go test -race -c. Tests de premier niveau exécutés un par un avec les fixtures de state. 80 sur 106 réussissent, 26 rencontrent un refus de socket ou Netlink. Aucun test ignoré. TestAirPlayReceiverLoopback est bloqué avant l’ouverture du récepteur. Les tests sans réseau vérifient aussi les pistes des six sorties FFmpeg, le réordonnancement RTP, le rejet de paquets modifiés, le décodage ALAC et la séparation des commandes.
- msgfmt --check réussi. Contrôle cc -Wall -Werror -fsyntax-only sur les six unités C du récepteur et du relais avec en-têtes GTK 4.22 disponibles localement et configuration de test de preview41. Aucune validation graphique ou matérielle.
- La construction avec localhost/gnomecast-pack9:44 atteint la comparaison réussie du moteur reconstruit puis s’arrête pendant go test -race. TestAirPlay1Playback ne peut ouvrir de socket locale. Les tests du portail dans screencast/capture rencontrent le même refus système. screencast/internal/pipeline passe. Le répertoire d’exécution Podman est également en lecture seule. Les étapes rpmbuild et test-installed.sh n’ont pas été exécutées.

### Reprise automatisée

Depuis la racine du projet, lancer `packaging/qualify-preview42.sh`. La [procédure Fedora](../packaging/README.md) décrit les ressources locales. La session doit autoriser les sockets de boucle locale, la consultation des interfaces et Podman rootless. Le lanceur vérifie ces droits avant la préparation du module. Aucun réglage du réseau hôte n’est nécessaire.

Les 26 tests ont été relancés séparément et ont tous rencontré EPERM. Le diagnostic reproduit les refus sur TCP, UDP, Netlink et getpeername sur une paire Unix. Le répertoire Podman est en lecture seule. Avec un stockage temporaire vierge, la création de l’espace utilisateur est également refusée. Le contrôle s’arrête avant la publication du paquet. Ces résultats ne permettent pas de conclure sur les assertions restantes.

## Preview41

Le contrôle go vet passe après ajout de la libération du contexte dans la tâche de lecture IPC, en complément de l’arrêt par le contrôleur.

Base 29e8ba6, régression Cast intégrée à 5724859, moteur et application à fa42020, préparation hors dépôt à caa81c2. [Diagnostic et recette](audit-receiver-protocols.md#7-qualification-de-preview41). Aucun RPM 41 validé.

- Go 1.27.5, module hors ligne et fixtures de state. TestReceiverCastVLCRetries échoue avant correction puis passe sur net.Pipe. Exécution isolée de chaque test de premier niveau du binaire produit avec `go test -race -mod=vendor -c ./cmd/gnd-go2tv` et GND_MEDIA_FIXTURES pointant sur state/fixtures. 68 réussites, 25 refus de sockets sur 93. Aucun test ignoré. Les tests de lecture partagée et d’échec précoce FFmpeg passent. Les six conversions parallèles d’un MKV synthétique rejoint en cours de lecture donnent les pistes attendues dans FFprobe (HLS et TS, A/V, audio ou vidéo).
- Catalogue français validé. Contrôle `cc -fsyntax-only -Wall -Werror` des quatre unités C modifiées avec en-têtes locaux GTK 4.22, configuration de l’ancien build RTSP et identifiants de préversion. Compilation Meson complète et exécution GTK non vérifiées.
- La construction archive HEAD. Le moteur recompilé depuis le sous-ensemble des sources est identique. La suite obligatoire s’arrête sur TestAirPlay1Playback et les tests de capture du portail avec « operation not permitted ». Les tests du pipeline passent. Podman signale aussi un répertoire d’exécution en lecture seule. Aucun test du paquet installé ni essai sur appareil dans cette session.

Reprendre depuis la racine du projet avec un chemin de module neuf, les dépendances locales et une session Fedora 44 permettant les sockets de test et Podman. Ne pas ignorer un échec. Le dernier contrôle utilise uniquement le conteneur de recette.

```sh
set -eu
m=/tmp/go-mod-preview41
python3 scripts/prepare-go2tv.py ../../state/go2tv "$m"
cp -a ../../state/go-lot8aa/vendor "$m/"
find "$m/vendor/go2tv.app/screencast" -name 'gnomecast_*.go' -type f -delete
python3 scripts/bind-portal.py "$m"
msgfmt --check -o /dev/null po/fr.po
sdk=$(realpath ../../state/with-go-sdk)
export GND_MEDIA_FIXTURES=$(realpath ../../state/fixtures)
(cd "$m" && "$sdk" go test -race -mod=vendor ./cmd/gnd-go2tv go2tv.app/screencast/capture go2tv.app/screencast/internal/pipeline)
GNOMECAST_BUILD_IMAGE=localhost/gnomecast-pack9:44 "$sdk" packaging/build-preview.sh 44 "$m" dist/preview41-fc44
packaging/test-installed.sh 44 dist/preview41-fc44/x86_64
```

## Bases amont

Le dépôt dérive de GND 2b26c90. Le tag v3.0.0 de Go2TV est vérifié séparément. Voir [sources](upstream.md) et [écarts fonctionnels](parity.md).
La préparation Fedora 45 utilise [Podman](../build-aux/README.md) et la [matrice Meson](../scripts/README.md) sur une extraction de `git archive 2b26c90` puis sur main. Image construite. Aucun résultat matériel.

## Contrat public

Le commit 378e3f2 convertit les protocoles internes 3, 4 et 5 vers les identifiants publics 1, 2 et 3. Les types factices et inconnus donnent 0. Test Meson public-protocol réussi. Le code initial demande une capture au démarrage et autorise un repli X11 sur erreur du portail. Déplacer cette demande après sélection de la cible au lot 2.

## Prototypes au commit 69ac866

Les archives passent `python3 scripts/verify-upstream.py ../../state/go2tv`. Go 1.27.5 réussit `go mod download`, `go mod verify`, `go list ./...` et `go test ./soapcalls ./httphandlers ./devices ./castprotocol ./airplaycast`. Sur le poste, `go test ./...` signale libpipewire-0.3.pc manquant. Nouvelle vérification prévue dans l’image Go.

En Fedora 45, Avahi avec démon passe 5 tests amont puis 7 dans le dérivé, dont public-protocol et wfd-pattern. La mire synthétique et le son atteignent des sinks GStreamer factices deux fois avec horodatage valide. L’encodage et la réception RTSP sur téléviseur restent non vérifiés.

```sh
python3 scripts/prepare-go2tv.py ../../state/go2tv ../../state/go-lot1
cd ../../state/go-lot1
export GOTOOLCHAIN=go1.27.5 GOPROXY=off
go mod vendor
go build -mod=vendor -trimpath -buildvcs=false -o ../gnd-go2tv ./cmd/gnd-go2tv
python3 ../../workspace/gnomecast/tests/test-dlna.py ../gnd-go2tv
```

Essai DLNA local réussi avec et sans vendor. Le récepteur simulé contrôle les commandes SOAP, HEAD, Range et la fermeture du serveur après SIGTERM. Aucun décodage sur appareil. Les 268 dépendances du prototype n’incluent pas Fyne. Étape suivante, isoler les sessions et retarder la demande de capture.

## Découverte et sessions natives

Le checkout amont 2b26c90 réussit 5/5 avec Avahi, avec puis sans démon. Avec resolved, GCC échoue sur un appel à nd_nm_device_registry_update_has_adapters sans définition. Le commit 602fa5a le supprime car NdMetaProvider notifie déjà has-providers lors des ajouts et retraits. Le dérivé réussit ensuite 7/7 dans les deux variantes resolved.

Au commit dcb7f63, sous Fedora 45 sans réseau, `meson setup /tmp/b && meson compile -C /tmp/b -j2 && meson test -C /tmp/b --print-errorlogs --num-processes 2` réussit 9/9 avec Avahi et démon. Les tests couvrent la politique de refus, les générations obsolètes, les sinks effectifs et deux pannes PulseAudio consécutives. L’arrêt audio attend encore jusqu’à 250 ms pour confirmer le déchargement. Dialogue Wayland réel, B1 et B2 matériels restent à qualifier. Étape suivante, auxiliaire JSON et mode natif sans moteur.

## Contrôle indépendant des bases

`scripts/check-revision.sh 30bf06b` réussit 8/8 dans chacune des quatre variantes Meson Fedora 45. Cet instantané précède les derniers changements PulseAudio. Les 32 exécutions couvrent huit tests distincts.

Avec FFmpeg 8.1.4 sur le poste et Go2TV v3.0.0 intact, TestTorrentCaptionRegistrationWithMediaOrigin échoue en transcodage initial et après recherche. Le premier sous-titre apparaît à 5,023 s en AAC et 5,007 s en Opus au lieu des 5 s attendues. Reproduire par `GOTOOLCHAIN=go1.27.5 go test -count=1 ./internal/castsubtitles -run TestTorrentCaptionRegistrationWithMediaOrigin` dans Go2TV. Ne pas déduire une correction de l’absence de FFmpeg dans un conteneur. Reprendre ce cas lors de l’intégration des sous-titres.

## Auxiliaire privé au commit 75f83ff

Sous Fedora 45 sans réseau, Meson réussit 10/10 sans moteur et 11/11 avec moteur, dont go-client-real. Les instructions [de compilation](../scripts/README.md) couvrent la préparation hors ligne. Go 1.27.5 réussit `go test -mod=vendor -race ./cmd/gnd-go2tv`. Après installation temporaire, `python3 tests/test-dlna.py <binaire>` passe 4/4, contrôle le double arrêt, l’annulation, EOF et la confirmation de lecture par GetTransportInfo sur lecteur simulé. Le transport est encore limité à 127.0.0.1.

Le lancement intégral amont sur hôte donne 37 paquets réussis, 12 sans test et cinq en échec. Trois échecs concernent les en-têtes PipeWire (cmd/go2tv, internal/gui et internal/servermode). Deux concernent les sous-titres (internal/castsubtitles et internal/torrentstream, où TestBurnEmbeddedTorrentSubtitleTiming ne voit pas le texte à 2 s en Chromecast). Ces écarts restent à vérifier au portage. La matrice GND et les échecs de référence sont isolés du build du moteur.

## Essais GTK et dépendances

Dans l’image UI Fedora 45, Xvfb 1024×768 avec GSK_RENDERER=cairo, GTK_A11Y=none, G_DEBUG=fatal-criticals, NETWORK_DISPLAYS_WFD_PATTERN=1, bus privé et réseau désactivé. Sur la base f0b3a79, sélectionner la mire à 360×480 montre les codecs H.264 manquants et élargit la fenêtre à 420 px. Avec le correctif f3df3e6 seul, le même scénario reste à 360 px, Retour et fermeture réussissent. Au commit 0575a3e, la ligne de mire avec détails Miracast reste visible à 360×480. Aucun encodeur ni affichage Wayland réel testé. Le test Go internal/processutil exige ps et réussit après ajout de procps-ng.

## Découverte au commit e6290a5

Avahi avec moteur 12/12, resolved sans moteur 11/11, tests Go avec -race et simulations CLI/IPC 4/4 réussis sous Fedora 45. GTK dans Xvfb présente les deux appareils homonymes séparément et les détails DLNA sans ouvrir le portail. Le test de mire vérifie le retour après échec d’encodage. Les sondes actives couvrent les réponses unicast IPv4, dont les réponses mDNS fragmentées. Pas de test LAN matériel. IPv6 et annonces spontanées restent ouverts. Étape suivante, passer de l’affichage de la route à la lecture de fichiers.

Après limitation de CGO_CFLAGS_ALLOW au drapeau PipeWire -fno-strict-overflow, la seconde exécution Go isolée Fedora 45 donne 41 paquets réussis, 12 sans test, un en échec (utils, TestURLtoListenIPandPort sans route dans le conteneur). Le test utils passe sur l’hôte. La seconde image ne fournit pas FFmpeg. Les deux échecs multimédias observés sur l’hôte restent ouverts.

`scripts/media-fixtures.sh` vérifié avec FFmpeg 8.1.4. Les sept fichiers multimédias valides sont décodés localement. Les fixtures ne constituent aucune preuve de réception sur appareil.

## Vérification du flux RTSP

`scripts/check-rtsp.sh 6e2a9d9` sous Xvfb, GTK 360×480 et conteneur media Fedora 45 hors réseau. La mire sur le sink factice est reçue par un client RTSP standard. 214 paquets H.264 1920×1080 en 8,200 s et 387 paquets AAC en 8,256 s. Décodage strict des cinq premières secondes pour éviter la troncature du dernier paquet UDP à la coupure du test. Un réencapsulage intermédiaire ayant produit trois paquets audio seulement a été retiré. Le contrôle échoue si une piste dure moins de six secondes ou contient moins de 90 paquets. Les durées ne mesurent pas la synchronisation ni la latence. Ethernet, Wi-Fi Direct et récepteur externe non testés.

## Fichiers LAN au commit 796bcc8

Avahi avec moteur 12/12, resolved sans moteur 11/11, six scénarios DLNA et 30 lancements successifs avec lecture au-delà de 4 Gio sur le binaire installé en répertoire temporaire. `GND_MEDIA_FIXTURES=/chemin/mires go test -mod=vendor -race ./cmd/gnd-go2tv` passe notamment huit cas FFmpeg sous Fedora 45 (9.0.3, dont WebM et rejet du fichier tronqué). Les adaptateurs Cast et AirPlay utilisent des doubles de test. GTK sous Xvfb 480×680 valide sélection, demande PIN masquée, lecture, arrêt, relance et oubli avec un faux moteur AirPlay.

L’appairage reste en mémoire. Les mots de passe AirPlay ne sont pas gérés. DLNA sert le fichier directement. L’adaptation Cast et AirPlay peut nécessiter une copie temporaire avant démarrage. Aucun appareil physique, réseau domestique ou profil personnel n’a servi de preuve.

## Préversion locale RPM après le lot 5

La préversion gnomecast-0.1.0-0.1.preview5.fc44.x86_64.rpm est construite au commit 48f5a2e, sans signature. SHA-256 97061618565076edbe5ffcc9a49f9992169f6638474a3fc2c437b2e4eb996668. Les 12 tests Meson et six scénarios DLNA passent pendant la construction. Le premier contrôle a lu un fichier encore en cours d’écriture. Sur le fichier terminé, rpm -Kv confirme les deux empreintes. packaging/test-installed.sh vérifie en conteneur Fedora 44 installation DNF, rpm -V, réponse hello, fenêtre Gnomecast sous Xvfb, fermeture et désinstallation. Le binaire du paquet 0.97.0-3.fc44 reste inchangé. Simulation rpm -U --test réussie sur Ultramarine 44, sans installation. Cette préversion exclut les lots 6 à 10.

La variante fc45 au commit 20dd3ec (SHA-256 edebd473721ebbab83f7b8ec3f24850c7d4b5102760e633cce94b051c1a51a12) passe 11 tests Meson et six scénarios DLNA. rpm signale l’absence de signature OpenPGP, les empreintes SHA-256 de l’en-tête et du contenu sont valides. Les essais finaux de packaging/test-installed.sh sur les deux versions réussissent avec la politique DNF par défaut dans les conteneurs sans réseau. GNOME Network Displays 0.99.0-3.fc45 et 0.97.0-3.fc44 sont conservés.

## Miracast fichier au commit 6a72dde

13/13 tests Meson réussis sous Fedora 45, dont les essais du pont GStreamer avec annulation, pause de deux secondes, audio inactif, photo, audio seul et vidéo. Les parcours GTK de mire et de lecture avec faux moteur Go passent sous Xvfb. Le script scripts/check-file-rtsp.sh reçoit et décode les deux pistes du WebM de neuf secondes à trois reprises avec 20 ms de tampon local. À 150 ms une dernière trame AAC a été tronquée à la fermeture. Reprendre cette limite en testant le drainage des paquets avec des délais variables. Le trajet RTSP standard ne qualifie ni la négociation P2P/MICE ni la synchronisation sur téléviseur. Les commandes de piste et de recherche restent au lot 8.

## Bureau via le moteur privé au commit 490599e

Fedora 45, 14/14 tests Meson avec le moteur, 13/13 sans celui-ci. Six essais DLNA simulés, tests Go sous -race, HTTP TS et HLS en boucle locale et refus puis révocation du portail simulé sous Xvfb. Vérification du passage du socket sur FD 3. Encodage OpenH264 d'une mire synthétique sous Fedora 45 réussi. Il reste à vérifier les trames Wayland, le son système et la restitution physique.

La préversion 5 répond positivement à discover mais ferme immédiatement les deux sockets sur le Wi-Fi testé. Des requêtes indépendantes vers les deux groupes multicast ont reçu EPERM. Un pair Fire annonce WFD via NetworkManager. Ne pas confondre les deux chemins de découverte. Aucun réglage du réseau modifié.

## Découverte et encodage du bureau

Les corrections de découverte intégrées dans la révision 146f74b passent 14 tests Meson sur Fedora 45 avec moteur, les tests Go sous -race et trois parcours GTK sous Xvfb. Le scénario scripts/check-discovery-ui.sh injecte un refus, un rétablissement partiel puis complet. La présence d’un pair Fire avec informations WFD dans NetworkManager ne prouve pas l’établissement d’une session. La règle OpenSnitch d’autorisation du moteur apparaît dans le journal du poste. Origine du refus réseau non établie.

Sur Ultramarine 44, mires 1920×1080 à 30 images/s, deux secondes, six fichiers H.264. FFmpeg testsrc2 avec h264_vaapi (renderD128, nv12 puis hwupload), libx264 et libopenh264. GStreamer videotestsrc avec videoconvert, vah264enc, x264enc ou openh264enc puis h264parse au format byte-stream. ffprobe -count_frames relève 60 images décodées dans chaque fichier. Pas de mesure de latence ni de débit soutenu, vainfo absent.

## Préversion 7 et limites de la diffusion native

Le RPM local non signé fc44 issu de 146f74b a passé 14 tests Meson, six simulations DLNA, puis l’installation, le lancement, la suppression, la mise à jour depuis preview5 et le retour à cette version dans Fedora 44. La transaction à blanc sur l’hôte a réussi. Ces essais ne couvrent pas la confidentialité du flux Google Cast natif.

Dans preview5 et preview7, éviter Google Cast natif. Le serveur HTTP de ce trajet écoute sur toutes les interfaces et le contrôle du lecteur est désactivé dans le code hérité. Un tiers joignant le port pendant la session pourrait recevoir le média. À vérifier après correction avec un lecteur autorisé, une autre adresse, un mauvais chemin et un arrêt de session.

## Diagnostic de session et réutilisation du moteur

Révision bd4db68. Fedora 45, 14 tests Meson réussis, deux fermetures RTSP, trois passages Go -race. Xvfb et les doublures du portail et de l’auxiliaire distinguent l’attente du lecteur de la demande et du début d’envoi. Ni URL ni jeton dans le diagnostic. Les statuts indiquent les opérations observées par l’émetteur. Le décodage sur le téléviseur reste à constater.

Dans Fedora 44 isolé, tests/check-reuse.py a enchaîné 30 démarrages et arrêts ou annulations DLNA sur fichier synthétique. Après chaque fin, six descripteurs, 10 à 15 threads Go, aucune socket ni enfant, refus de connexion au port précédent, chemins de média distincts. Aucun test du cycle de vie de PipeWire ou de FFmpeg dans ce scénario.

## Serveur Google Cast natif après correction

À 67e6f4f, le serveur est limité à l’adresse locale du contrôle et au lecteur de la session, avec un chemin aléatoire de 24 octets. En boucle locale, tests/test-cc-http.c vérifie HEAD, le début du flux WebM, les refus d’une autre adresse et d’un deuxième lecteur, l’arrêt avec requête incomplète, le double arrêt et l’invalidation de l’ancienne URL. L’ancienne séquence de fermeture a déclenché un avertissement fatal au troisième passage. Après arrêt du pipeline avant fermeture du flux, 100 passages réussis sans avertissement ni URL ou jeton repéré dans les logs. Fedora 45 avec démon, 16/16 tests avec moteur et 15/15 sans. La communication reste en clair sur le LAN. Les adresses IPv6 natives et les routes sans index sont refusées. Aucun Chromecast physique ni contrôle réel de certificat testé.

## Préversion 8 au commit 43b72fd

RPM x86_64 locaux non signés. Les images Fedora 44 et 45 passent 16 tests Meson avec l’application seule, 30 répétitions de cc-http, six scénarios DLNA et les 30 cycles de tests/check-reuse.py. Installation, lancement GTK sous Xvfb, réponse du moteur, retrait, mise à jour depuis preview5 et retour arrière réussis sur les deux versions. Sous Fedora 44, mise à jour et retour depuis preview7 vérifiés également. Transaction rpm à blanc réussie sur l’hôte Ultramarine 44. Un essai sur le commit précédent 483e056 avait dépassé le délai du scénario go-client/stubborn sous charge, sans reproduction dans les deux constructions finales. Le délai du moteur est resté inchangé.

| Artefact | SHA-256 |
|---|---|
| gnomecast-0.1.0-0.3.preview8.fc44.x86_64.rpm | `209ac1c7e79b9c40423f86734eda3eb021c3631d92ab71ec621ae9a8ffce04d3` |
| gnomecast-0.1.0-0.3.preview8.fc45.x86_64.rpm | `70c6b48717f3832035bca48ce950738190f030a5d54c6e37b59af97f5b256cea` |
| gnomecast-43b72fd72db92a5c426c7bb4b32445c935b4a214-sources.tar.xz | `f64d674a2d1bd475a7fa0c49ac3b6c0a4080ea11774d89bab83730a0fad3fb5d` |

Les deux archives de sources sont identiques. Après extraction, le moteur reconstruit avec les mêmes outils est identique octet par octet au moteur avant traitement RPM. Les deux suites Go -race passent dans le module extrait. Les 23 composants recensés comprennent la chaîne Go et le module principal. L’audit de chaque source et licence reste à compléter.

Trois passages de scripts/check-pipewire.sh (ba87759) sur le moteur extrait du RPM fc44 ont reçu un flux MPEG-TS avec vingt images animées H.264 640×360 décodées et une tonalité de 440 Hz décodée depuis AAC. Le socket de session PipeWire vient du serveur isolé, le lecteur DLNA est simulé. La commande Stop, la fin du processus et la fermeture du port sont vérifiées. Ni boîte GNOME réelle, ni sortie sonore physique, ni écran utilisateur, ni Freebox ne participent au test. Les améliorations du portail natif du lot 8c sont postérieures aux deux RPM.

## Échecs de capture native après la préversion 8

À 67886a2, Fedora 45 avec démon, 17/17 avec Go et 16/16 sans. Cinq essais de préparation et libération de sources PipeWire et X11 dans l’image runtime. Sous Xvfb, la même fenêtre reste utilisable après refus, réponse avec plusieurs flux, descripteur invalide et révocation pendant l’ouverture. Le test confirme la fermeture du descripteur. Les deux essais RTSP en boucle locale ont décodé les pistes H.264/AAC de la mire et du fichier. Le portail GNOME réel et les récepteurs ne sont pas qualifiés.

## Matrice de compilation hors ligne

scripts/check-matrix.sh sur la révision 4e8fbfa sous Fedora 45 a terminé les huit variantes Avahi ou resolved, démon présent ou absent, moteur présent ou absent. Quatre suites de 14 tests Meson sans moteur et quatre de 15 avec moteur réussies. Les quatre variantes Go ont chacune passé six scénarios DLNA et trente cycles du même moteur. Matrice antérieure au renforcement du test cc-http et aux corrections de fermeture des lots 8b et 8c. Les contrôles ciblés des révisions suivantes sont séparés ci-dessus.

## Retour utilisateur et vérifications locales du 31 décembre 2026

La preview7 fc44 est installée au moment du retour. L’utilisateur confirme une diffusion de l’écran ou d’une fenêtre avec le son par DLNA. Le récepteur, la durée, le nombre de sessions et les mesures de synchronisation ne sont pas établis. Le Fire TV Stick et la cible AirPlay apparaissent puis la connexion échoue.

- Le journal Gnomecast contient un dépassement de délai du pare-feu. Sur le poste, la zone P2P-WiFi-Display existe. Trois lectures D-Bus de getZoneSettings ont duré 2,39 s, 14,06 s et 11,79 s, contre une échéance applicative de 500 ms. Pas de preuve que cette attente soit la seule cause.
- Le service AirPlay de la Freebox Révolution annonce le port 7000, le profil AppleTV3,2 et le masque de capacités `0x12BFFEBB`. La classification de go2tv.app/go2tv/v3/airplay au commit d0fcfc5 correspond à FamilyLegacyVideo. Le client airplaycast est conçu pour AirPlay 2. Tester la commande vidéo de première génération sans dégrader les contrôles d’accès ou réessayer un refus par un autre mécanisme. Voir [les échanges vidéo AirPlay 1 documentés par OpenAirPlay](https://openairplay.github.io/airplay-spec/video/http_requests.html), référence communautaire consultée le 31 décembre 2026.
- GNOME Shell 50.7, Wayland, xdg-desktop-portal 1.22.2 et portail GNOME 50.0. ScreenCast v5 expose le masque 7. Selon le [contrat ScreenCast](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.ScreenCast.html), il permet écran, fenêtre et nouvel écran virtuel. Un espace de travail GNOME numéroté persistant à travers les changements de bureau reste indisponible. L’utilisateur conserve uniquement les sources du portail. L’onglet Fenêtres répond à son besoin, aucun sélecteur supplémentaire ni extension Shell.

## Connexion et délais après le retour sur Fire TV

48549fa, Fedora 45 avec démon, 19/19 avec moteur et 18/18 sans, Go -race. La lecture firewalld est asynchrone, annulable, sans écriture ni configuration automatique. Le délai est porté à 25 s. Six cas sur bus privé et une réponse tardive ne pouvant activer la tentative suivante sont testés. Délais de connexion de 15 s en LAN et 45 s en Wi-Fi Direct, hors sélection et saisie du code. Deux expirations Xvfb sans reprise automatique. En environnement isolé, vérification du serveur HTTP et de FFmpeg à la lecture, en absence de GET, après EOF et après terminaison forcée du moteur. Le Fire TV reste à réessayer sur matériel.

## Cadrage et reprise

Préversion 9, code f1006da. Le dialogue de fenêtre a été testé sous Xvfb pour les deux cadrages et l’annulation. Meson Fedora 45 avec démon, 19/19 avec Go et 18/18 sans Go. Tests Go avec détection des courses. En complément du recadrage 16/9, le moteur Go exploite VideoCrop de [Mutter 50.7](https://raw.githubusercontent.com/GNOME/mutter/50.7/src/backends/meta-screen-cast-window-stream-src.c) consulté le 31 décembre 2026. Les images signalées vides sont ignorées. La pause de trois secondes du générateur synthétique conserve une image puis le mouvement reprend. Si le compositeur envoie des pixels noirs valides, ceux-ci sont retransmis. Le changement réel de bureau reste à tester.

### Contrôle du RPM interne

Révision f1006da avant la file de médias. Images de construction avec dbus-daemon et encodeurs GStreamer. Préversion 9, Fedora 44 et 45, installation et retrait en conteneur, mise à jour et retour arrière depuis les préversions 5 et 8, également 7 sur Fedora 44. Sur le poste Ultramarine 44, rpm -U --test uniquement. Les archives sources ont la même empreinte. Le contrôle à 24d30d9 élimine le dernier paquet PES incomplet de chaque piste de l’extrait DLNA et impose le décodage strict. Les quatre modes stop, fill, suspend et airplay1 passent avec le moteur extrait du RPM fc44. Aucun essai de la préversion 9 sur un téléviseur. Livraison demandée après intégration et fiabilisation, Fedora 44 prioritaire.

## Pistes de la file locale

File locale et enchaînement sur fin confirmée à 50e9c13, conservation sur arrêt ou fin distante ambiguë. Choix audio par élément, tests Fedora 45 avec et sans moteur (20 et 19), 20 tests natifs Fedora 44 à 4e05884. Le test check-audio-selection.py décode les réponses HTTP de DLNA et AirPlay 1 sur la boucle locale. Les 12 cas couvrent MKV et MP4, 440 et 660 Hz et refus de la piste 3 absente. Les essais automatisés du sélecteur GTK ont révélé des délais intermittents sous Xvfb. Aucune preuve de lecture sur récepteur physique.

## Sous-titres et priorité B1–B4

8148a89, Fedora 44 et 45, Meson 21/21 sur chaque cible après correction des décalages intégrés +500, −900 et −2100 ms. Contrôle GTK sous Xvfb. Check-audio-selection avec et sans --subtitles, 17 cas réussis sur boucle locale avec le moteur de dd30082 et FFmpeg Fedora 44 OpenH264. Revue visuelle séparée français et arabe sur hôte. Les styles SSA/ASS peuvent être simplifiés en Miracast. Les sous-titres bitmap restent hors du lecteur texte.

La demande en cours donne priorité aux fenêtres et bureaux sur les quatre protocoles et au RPM Fedora 44 de test au terme de cette session. La préversion 9 reste interne.

## Préversion 10 Fedora 44

Code aec2f1a. Le portail GNOME est la seule source, y compris sur X11. Les quatre protocoles peuvent demander écran, fenêtre ou moniteur virtuel si proposé. Cadrage natif avant intervideo et maintien de 40 trames de test. Les 22 tests Meson et les 9 scénarios GTK sur doublures passent sous Fedora 44 et 45. README locaux revus. Dans la vérification à 232663c, l’alerte et la fermeture du descripteur doivent toutes deux précéder le prochain essai, leur ordre relatif étant asynchrone.

RPM local non signé, empreinte SHA-256 1c93b9d5bca76c18b1141afe0e3e57801f2eab4f3d5116b342c2b8528beefdaf. Installation et retrait en conteneur, mise à jour et retour arrière depuis les versions 5, 7 et 8. Sur l’hôte, rpm -U --test. Binaire extrait validé avec check-desktop-ui.sh en mode rpm sur 9 parcours, check-pipewire.sh sur 10 modes, check-rtsp.sh sur la mire locale 1920×1080 H.264/AAC pendant plus de 8 s, 5 s décodées en mode strict. Sur un essai précédent avec un autre binaire, avertissement PPS au démarrage, absent au contrôle final. Ni négociation Wi-Fi Direct ni matériel ni changement réel d’espace de travail validés. Refaire le contrôle de démarrage en charge.

## Reprise du partage après la préversion 10

À f10a7ef, 22 tests réussis par version Fedora 44 et 45. Trois essais RTSP locaux Fedora 44 avec mire, pause et reprise de cinq secondes ont donné 149 à 150 images et 234 à 235 blocs audio après reprise, sans perte RTP. La première image clé après reprise arrive entre 262 et 469 ms. Le test ne couvre ni la découverte ni la négociation Wi-Fi Direct. Deux lectures VP8 successives simulées sur le chemin Google Cast natif.

## Choix du son système

À 3655a26, Fedora 44 et 45 passent chacune 22 tests Meson, 10 scénarios GTK de partage et le parcours fichiers avec reprise. Un avertissement GDK de synchronisation est apparu sous Fedora 45 sans échec du parcours. Le test Go avec détection de concurrence passe. La source silencieuse native est vérifiée à 48 kHz. Les trois transports du moteur Go passent le décodage vidéo seule en présence d’une tonalité locale de 440 Hz. Les sources et les récepteurs sont simulés.

## Fenêtres de dimensions impaires

À 3bd3b3c, 22 tests par Fedora et 30 contrôles répétés réussis au total sur Fedora 44 et 45. Le recadrage appliqué au redimensionnement et celui de FFmpeg utilisent la même origine entière. Les deux mires de test ne présentent plus les 499 pixels noirs observés sur chacune. Les essais natifs vérifient les proportions et la reprise du mouvement. Aucun téléviseur physique.

## Changement direct de bureau

À 5622522, seules les fenêtres signalées par le portail utilisent la temporisation de 120 ms. Les images entièrement noires très brèves, y compris les transitions volontaires, peuvent disparaître. Une première image noire, un changement de zone de capture ou une image sombre avec un pixel non noir ne justifient pas de retenir la trame précédente.

Sur les mires du moteur Go, le témoin antérieur 3655a26, avec la requête sans champ window, a transmis 10 images noires sur 179 en DLNA et 2 sur 30 dans chaque segment HLS Cast et AirPlay 1. Avec la correction, 0/179 en DLNA et 0/30 dans les deux segments HLS. Le témoin écran conserve 10/180 et le noir durable en fenêtre 122/176. Ce protocole reproduit un signal possible du compositeur, sans établir la cause sur le poste réel.

Fedora 44 et 45 passent chacune 22 tests Meson et 10 scénarios GTK simulés. AddressSanitizer sans détection de fuites couvre le filtre natif. Le détecteur de concurrence Go couvre le moteur et la capture. Pour reproduire, voir les [modes de test](../scripts/README.md).

## RPM Fedora 44 préversion 11

À 5622522, contrôle des empreintes, installation et retrait DNF isolés, mise à niveau et retour arrière depuis les préversions 5, 7, 8 et 10. Sur les binaires extraits, 24 essais PipeWire et 10 scénarios GTK, 12 sélections audio et 5 essais de sous-titres réussis. Aucun flash transmis en mode fenêtre dans les trois simulations. RTSP local 1080p avec son, 150 images et 235 blocs audio après reprise, aucune perte RTP. Ce test commence après ouverture du serveur et ne mesure pas la négociation Wi-Fi Direct.

## Fire TV et Wi-Fi Direct

Deux tentatives avant la correction ont quitté la phase de configuration après 32,6 s et 28,7 s avec le motif NetworkManager user-requested, sans attribution IP observée. Ce motif ne permet pas de distinguer un arrêt de l’application d’une action humaine. Les rejets de balayage apparaissent à la fin des essais et entre les tentatives. Aucune cause unique établie.

À cfbcf4b, trois exécutions du contrôle C sur le service local ont identifié la zone en 37 à 50 ms sans dialogue. La méthode et la politique dépendent du système, voir les [références](upstream.md). Les tests de profil et d’activation utilisent des objets simulés. Fedora 44 et 45 passent chacune 24 tests Meson et 10 parcours GTK. Le mot de passe, la négociation radio et le rendu sur le Fire Stick restent hors simulation.

## RPM Fedora 44 préversion 12

Paquet local non signé cfbcf4b. Installation, retrait et aller-retour DNF isolés depuis les préversions 5, 7, 8, 10 et 11. Empreintes vérifiées. Sur les exécutables extraits, 24 scénarios PipeWire, 10 parcours GTK, 12 essais de pistes et 5 de sous-titres réussis. RTSP 1080p local avec 149 images et 234 blocs audio après reprise, sans perte RTP. Reste à confirmer sur le Fire TV Stick et en changeant directement de bureau GNOME.

## Profils après la préversion 12

À c8cf9b1, le profil Économie limite la résolution du moteur Go et du Google Cast natif. Miracast cherche un couple codec et résolution progressive annoncé par le lecteur. Les tests sur Fedora 44 et 45 incluent 24 tests Meson, 10 parcours GTK par version, puis une vérification WFD ciblée après ajout du choix multi-codec. La capture et le moteur Go passent le détecteur de concurrence. Limite à traiter pour les lecteurs High uniquement, la fabrique native peut encore imposer Baseline avec OpenH264. Aucun test sur téléviseur.

### Mesures des profils sur Ultramarine 44

Trois essais successifs par mode avec alternance de l’ordre et une mire 1080p30, moteur Go de 8a652e2, scripts/check-pipewire.sh. Médiane des équivalents cœurs de FFmpeg sur cinq secondes et de sa mémoire résidente finale en Mio. Les deux colonnes de sortie ont été vérifiées par décodage avec audio à 440 Hz.

| Transport simulé | Automatique 1080p, CPU / Mio | Économie 720p, CPU / Mio |
| --- | --- | --- |
| DLNA, écran | 1,51 / 145,2 | 0,78 / 111,1 |
| Google Cast HLS, fenêtre recadrée | 1,40 / 149,0 | 0,83 / 114,6 |
| AirPlay 1, fenêtre entière | 1,46 / 145,7 | 0,85 / 111,6 |

Le premier prototype 720p avec deux filtres de mise à l’échelle utilisait 2,43 à 2,69 cœurs. Les mesures finales utilisent un redimensionnement bilinéaire unique. La première mire Cast avait planté après déconnexion du récepteur. Les 18 essais retenus isolent ses tampons et contrôlent sa sortie. La charge de fond du poste peut varier. Aucune mesure de batterie ou de latence sur un téléviseur.

## Profils H.264 et appairage

À 4c1aa53, quatre tests ciblés passent sur chaque Fedora. Le lecteur WFD simulé obtient 228 images 720p et 356 paquets AAC en High sur Fedora 44 et en Constrained Baseline sur Fedora 45. Un profil entrelacé seul est refusé. Le repli logiciel précède la capture. Une panne après le démarrage reste à traiter.

Sur le poste, vainfo 2.23.0 extrait du RPM Fedora signé, pilote Intel iHD 26.1.5. Les encodeurs vah264enc, x264enc et openh264enc ont chacun fourni 60 images 720p décodées par profil High et Constrained Baseline. Les six encodeurs du script check-encoders.py ont fourni 60 images 1080p et 15 images UHD chacun. Ces mires ne valident pas la diffusion 4K en direct.

Avec la préversion 12, un Fire Stick reste sans réaction lors de la duplication et NetworkManager quitte la configuration après 45 s avant IPv4. La négociation vidéo simulée ne couvre pas cette phase radio.

## Diagnostic Wi-Fi Direct

À d2617af, sept tests Meson ciblés et quatre scénarios GTK sous Xvfb passent par version Fedora 44 et 45. Expiration, perte du lien, erreur et annulation donnent un compte rendu sélectionnable, conservé au retour à la liste puis effacé lors du nouvel essai. Le récepteur de test ne démarre pas le serveur vidéo, d’où un avertissement sur la liste des codecs. Le test ne démontre pas une connexion radio. La vérification du pair et la connexion passent uniquement par NetworkManager.

## RPM Fedora 44 préversion 13

Construit à d2617af, installation et retrait isolés, mise à jour et retour arrière depuis les préversions 5, 7, 8, 10, 11 et 12. Le test GTK sur mire avec la temporisation normale rapporte 00:45 et conserve le résultat jusqu’à la tentative suivante. Le binaire extrait passe les deux négociations WFD simulées 720p avec 228 images chacune et le rejet du mode entrelacé seul. RTSP standard 1080p et reprise sans perte, 10 parcours GTK, 12 contrôles de piste et 5 sous-titres réussis.

Sur 30 scénarios PipeWire, 25 réussis au premier passage. Les cinq générateurs de flash Python ont hérité du signal SIGINT ignoré en arrière-plan. Les cinq essais passent au premier plan avec le même RPM. Un contrôle supplémentaire en arrière-plan valide le changement du lanceur à 6243b42 après construction. Les binaires distribués restent identiques. La connexion radio au Fire Stick reste à vérifier.

## Encodage du bureau après la préversion 13

Avec le moteur intégré à 42f5657, les neuf essais de `scripts/check-pipewire.sh` combinant dlna, cast et airplay1 avec software, fallback et openh264 passent. Une sonde QSV simulée en échec conduit à une seule exécution vidéo libx264. Les deux modes logiciels lancent directement libx264 ou libopenh264. La valeur annoncée correspond à la commande observée. Décodage vidéo, tonalité AAC et fermeture vérifiés. Les contrôles dlna-eco, cast-flash (0 image noire sur 30 après injection synthétique) et airplay1-silent passent aussi. Ces essais utilisent un graphe PipeWire isolé avec récepteurs simulés. Ils ne reproduisent ni le changement de bureau dans GNOME ni la radio du Fire TV.

Contrôles complémentaires sur Fedora 44 et 45 réussis avec 24 tests Meson par version, dix parcours GTK Bureau et le parcours Fichiers sous Xvfb. Tests Go avec détection de courses réussis pour le moteur, la capture et le pipeline.

## Pause et reprise après la préversion 13

À ba4e168, Fedora 44 et 45 passent les 24 tests Meson et GTK Fichiers. Go avec détection de courses réussi. Sept scénarios test-controls réussis après reconstruction, dont refus AirPlay 1, remplacement DLNA et arrêt immédiat après remplacement Cast. Simulations uniquement.

## Appairage après la préversion 13

Voir [audit Fire TV](audit-fire-tv.md). Délais séparés et cause NetworkManager à 2134e90. Sur Fedora 44 et 45, huit tests Meson ciblés et sept parcours GTK simulés réussis par version. Les doublures GTK avertissent que la liste de codecs est absente. Aucune nouvelle association réelle validée.

## IPv4 facultative

À 6247aea, huit tests Meson ciblés et neuf scénarios GTK par version Fedora 44 et 45. Validation libnm et retour au mode automatique, sans activation réelle.

## Interface de groupe et motif nftables

Code à 61fe2ac et simulations à 7b5837f. Fedora 44 et 45 ont chacune validé huit tests Meson ciblés et onze scénarios GTK sous Xvfb, dont le groupe observé, le partage, la persistance du rapport et sa réinitialisation. Aucun avertissement Gnomecast dans cette dernière série. En espace réseau isolé, des interfaces factices du noyau ont confirmé que le résolveur ignore un groupe préexistant et une autre carte, écarte deux candidats ambigus et accepte le nom confirmé par NetworkManager simulé. Le symbole nftables et les compteurs sont détaillés dans [l’audit](audit-fire-tv.md). Aucun changement de nom sur l’hôte.

## RPM Fedora 44 preview14

Produit 61fe2ac. Les archives hors ligne incluent les tests de sélection d’encodeur et réussissent la comparaison du moteur reconstruit. RPM local non signé, empreintes vérifiées. DNF en environnement isolé avec installation, suppression, mises à jour et retours depuis les versions 5, 7, 8, 10, 11, 12 et 13. Simulation RPM sur le poste sans installation.

Les 24 tests Meson et 30 répétitions cc-http passent. Sur les binaires extraits, dix scénarios GTK Bureau, 39 essais PipeWire, sept commandes ou remplacements de média, douze choix audio et cinq contrôles de sous-titres réussissent. RTSP local et négociation simulée 720p avec AAC et H.264 Baseline contraint ou High, mode incompatible refusé. Le guide et les fragments nftables accompagnent le RPM. La liaison réelle Fire TV reste à qualifier avec cette version.

## Progression et déplacement dans les fichiers après la préversion 14

À 99d4db9, dix tests Meson ciblés et parcours GTK sur Fedora 44 et 45. Onze essais du moteur Go instrumenté avec -race sur boucle locale, dont DLNA en lecture seule, avance, retour à zéro, maintien de la pause et commande non confirmée. Reconstruction hors ligne identique à f667cb3, suivie uniquement de changements documentaires. Cast estime la capacité avant confirmation, AirPlay 2 utilise des secondes entières. AirPlay 1, DLNA et Cast ont été simulés. La recherche sur le transport Miracast reste à intégrer.

## Recherche dans un fichier Miracast

À 1467778 et tests complétés à f904d2b, Fedora 44 et 45 ont chacune validé douze tests Meson ciblés, le parcours GTK fichiers et onze scénarios GTK P2P. En boucle locale, la mire 1080p décodée après trois sauts (8, 1 puis 10 secondes) montre des images clés et des DTS continus, sans paquets perdus ou tardifs. Les changements de tonalité détectés sur les trames AAC reçues suivent l’image de 93, 88 et 77 ms sous Fedora 44 et 96, 91 et 82 ms sous 45. Mesure indicative sur la mire, sans téléviseur. La reprise des sous-titres intégrés MKV est vérifiée par comparaison des pixels. Avec un fichier de sous-titres externe, la recherche est désactivée.

### 8z — Volume et sourdine sur fichier
Contrôles séparés Cast et DLNA, sans écriture initiale. AirPlay indisponible faute de mesure fiable. À 6f04a3a, 15 scénarios locaux, Go -race, 10 tests Meson et parcours GTK par Fedora 44 et 45 réussis. Aucun essai matériel.

### 8aa — Diagnostic du direct sur Fire TV
À f0bedd0, erreurs de commande distinctes des requêtes HEAD, rejet, playlist seule et GET sans données. Go -race et 10 tests ciblés sur chacune des Fedora 44 et 45 réussis. Voir [audit Fire TV](audit-fire-tv.md) pour les deux essais matériels réussis avec la preview14.

### 8ab — Orientation vers DLNA
À d1592b4, conseil manuel limité au délai de commande du direct AirPlay. 18 scénarios de diagnostic par Fedora 44 et 45, catalogues français contrôlés. Manuel, README des sources et guide de construction revus.
