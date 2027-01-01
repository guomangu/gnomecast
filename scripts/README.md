# Vérifications locales

Depuis la racine, exécuter `../../state/with-go-sdk python3 scripts/check-hap.py /tmp/go-mod-preview42` sur le module préparé. L’overlay de tests reste temporaire et indépendant de la construction.

build-go2tv.py vérifie la copie du moteur et le raccordement au portail. Sur le module préparé sans métadonnées Git, go list et go build désactivent le marquage VCS. Voir la [qualification](../docs/progress.md#preview41).

Après construction de [l’image Fedora](../build-aux/README.md), exécuter depuis la racine du dépôt dans un conteneur neuf.

```sh
podman run --rm --network none --security-opt label=disable -v "$PWD:/src:ro" -w /src localhost/gnomecast:45 bash scripts/check-native.sh
```

Les quatre constructions Meson combinent Avahi ou resolved avec ou sans démon. Les sorties sous /tmp disparaissent à la sortie. Le script uncrustify.sh applique le style C amont.

## Vérification des archives

Depuis la racine, lancer `python3 scripts/verify-upstream.py /chemin/vers/go2tv`.
Les deux dépôts doivent déjà contenir les commits de `upstream.lock`.
Le script compare hors ligne le SHA-256 des archives tar Git aux empreintes
attendues. Il ignore les modifications locales et la branche active.
Un code non nul indique une erreur. Pour tester le refus d'un dépôt incorrect,
remplacer le chemin Go2TV par `.` dans un clone GND sans objets Go2TV.

## Préparation du moteur

Avec Python 3.12 ou ultérieur, lancer depuis la racine
`python3 scripts/prepare-go2tv.py /chemin/vers/go2tv /chemin/neuf/module`.
Le parent de la destination doit exister. Le script vérifie hors ligne
l’archive de Go2TV avant extraction et ajoute les fichiers Go de
`engine/cmd/gnd-go2tv` au module. Conserver ce dossier généré hors du dépôt.
Les dépendances et la chaîne Go doivent être fournies séparément pour
compiler hors ligne. Une deuxième exécution sur le même dossier doit échouer.

Pour qualifier une révision immuable, utiliser `scripts/check-revision.sh HEAD` ou remplacer HEAD par un SHA contenant check-native.sh. Le répertoire temporaire est supprimé à la sortie.

## Construction privée facultative

Dans le module préparé, fournir les dépendances par `go mod vendor` lors de
la phase de récupération puis rendre Go 1.27.5 disponible dans le PATH.
Installer pipewire-devel et lancer `python3 scripts/bind-portal.py /chemin/neuf/module` depuis le dépôt. Le build hors ligne vérifie cette adaptation en lecture seule.
Depuis le dépôt, lancer `meson setup build -Dgo2tv_module=/chemin/neuf/module`
puis `meson compile -C build`. Chaque compilation vérifie les fichiers Go
du moteur et les dépendances sans accès au proxy Go ni téléchargement
de chaîne. Récréer le module si les sources changent. Meson installe
`gnd-go2tv` dans libexec. L’option vide conserve la compilation native seule.

`bash scripts/check-go-upstream.sh /chemin/go2tv /chemin/cache-dédié` utilise l’image de test GTK et le cache de modules Go prérempli pour linux-amd64. Préparer Go 1.27.5 via GOTOOLCHAIN et exécuter go mod download, go mod verify dans le dépôt Go2TV. Le test accepte uniquement le drapeau supplémentaire -fno-strict-overflow de libpipewire-0.3. L’absence de route réseau dans le conteneur empêche TestURLtoListenIPandPort, à comparer au résultat hôte. Les essais qui demandent FFmpeg peuvent être ignorés par la suite amont dans cette image.

`scripts/media-fixtures.sh /chemin/nouveau-dossier` génère des mires de quatre secondes et des sons synthétiques à faible volume. Prévoir FFmpeg et ffprobe avec libx264, AAC, libvpx et libopus. Le dossier privé doit être neuf et extérieur au dépôt. Il inclut un MKV bilingue de test, SRT UTF-8, WebM, MP4, FLAC, JPEG, PNG, un WebM tronqué et un fichier creux de 4 Gio + 16 octets. Préserver les trous si ce dernier est copié.

`scripts/check-rtsp.sh HEAD` exécute la mire GTK sous Xvfb dans l’image media isolée, sélectionne la ligne de test à 360×480 puis reçoit le flux UDP par RTSP pendant neuf secondes. Adapter les coordonnées si la disposition change. FFmpeg et ffprobe sur l’hôte contrôlent le TS temporaire supprimé à la sortie. Ce récepteur local utilise la branche RTSP standard de WfdClient, sans négociation Miracast.

`scripts/check-queue-ui.sh` compile le dialogue sous Fedora, génère un MKV bilingue de test avec du texte français et arabe et vérifie sous Xvfb le verrouillage du média actif, le choix de la piste audio 2 pour un élément futur, son déplacement et sa suppression. Le même scénario contrôle l’annulation, le consentement à l’incrustation, le décalage et la désactivation des sous-titres sans perdre le choix audio.

`scripts/check-file-ui.sh /chemin/build/src/gnome-network-displays` lance le binaire construit pour le préfixe /usr/local sous Xvfb, sans réseau. Il vérifie dans une fenêtre de 480 × 680 l’ajout d’un dossier, la sélection audio du second fichier et sa transmission par IPC à la seule lecture correspondante, la demande de code simulée, une pause refusée, la pause et la reprise confirmées, l’arrêt pendant une commande en attente, le rejet d’une notification périmée, l’arrêt explicite, la relance, le passage au second fichier puis l’oubli. Le test clique à des coordonnées fixes et contrôle la suite des commandes envoyées à la doublure. Il n’utilise ni récepteur ni média personnel.

`scripts/check-file-rtsp.sh HEAD` crée un WebM VP8/Vorbis synthétique de neuf secondes avec FFmpeg (libvpx et libvorbis), puis teste la source fichier GTK dans le même environnement RTSP isolé. Le port 7236 doit se fermer spontanément, le lecteur Python avec PyGObject et GStreamer doit recevoir EOS sans perte RTP et la fenêtre rester active. La latence de réception UDP est de 200 ms. ffprobe vérifie les pistes H.264/AAC et leurs durées, puis FFmpeg décode le flux reçu. Un second argument facultatif désigne un binaire natif déjà compilé compatible avec l’image media, dont la révision reste à vérifier séparément. Ce test ne négocie pas de session Wi-Fi Direct.

Après préparation de vendor, `python3 scripts/bind-portal.py /module` adapte la [capture Linux](../engine/portal/README.md) dans ce module temporaire. Lancer cette commande à nouveau après chaque régénération de vendor.

`scripts/check-desktop-ui.sh /chemin/build/src/gnome-network-displays` utilise un binaire au préfixe /usr/local avec Xvfb et deux doublures locales du portail et de l’auxiliaire. Il vérifie le refus sans ouverture de flux et la révocation après transfert du FD 3. Les routes AirPlay, Cast et DLNA transmettent le nœud unique d’un écran virtuel simulé, sans cadrage de fenêtre. La même fenêtre native enchaîne ensuite cinq tentatives sur une cible factice sous X11. Le test vérifie les alertes après refus, retour de deux flux, descripteur invalide, révocation pendant l’ouverture puis indisponibilité du portail sans repli. Il observe la fermeture de la socket distante. La simulation ne lit aucune image du bureau.

`scripts/check-discovery-ui.sh /chemin/build/src/gnome-network-displays` utilise Xvfb en 480 × 680 et un auxiliaire simulé au préfixe /usr/local. Le test vérifie les diagnostics de refus, le dialogue d’aide, le rétablissement partiel puis complet, sans connexion au réseau local.

`scripts/check-encoders.py --require libopenh264 --require openh264enc` génère 60 trames BGRA 1080p30 et vérifie leur encodage puis leur décodage avec FFmpeg et GStreamer. `--uhd` remplace la mire par 15 trames 3840×2160. Prévoir 650 Mio temporaires, GNU time, timeout, ffprobe et les éléments GStreamer rawvideoparse et h264parse. `--device` choisit le nœud VA-API de FFmpeg. GStreamer choisit son propre périphérique. Le CSV sur stdout sépare chaque encodeur, le détail des erreurs va sur stderr. Le script échoue si aucun encodeur ne réussit ou si un encodeur exigé échoue. Mesure locale sans portail ni transport réseau, avec préréglages propres à chaque encodeur.

Le scénario GTK de bureau attend chaque phase du diagnostic AirPlay simulé à 480 × 680, avec confirmation du lecteur avant la première demande HTTP. Il vérifie que le compteur avance et que le jeton factice ne figure jamais dans les libellés.

`scripts/check-matrix.sh /module/préparé /sortie/neuve` vérifie en mode hors ligne les deux ensembles de tests Go avec le détecteur de courses et les huit constructions Avahi ou resolved, avec ou sans démon, avec ou sans moteur. Les quatre variantes avec moteur testent aussi le contrôle DLNA et les 30 cycles en boucle locale. Utiliser une image de test Fedora avec les en-têtes PipeWire, le compilateur Go verrouillé sur PATH et le réseau isolé. Chaque dossier de sortie conserve ses journaux Meson.

`scripts/check-pipewire.sh /chemin/gnd-go2tv` lance un serveur PipeWire, WirePlumber en mode policy, un bus privé et un faux lecteur dans un bac à sable Bubblewrap. Fedora x86_64, bwrap, dbus-run-session, pw-cli, pw-play, pw-dump, gst-launch-1.0 avec pipewiresink, FFmpeg H.264/AAC et ffprobe sont nécessaires. Le montage exclut les périphériques physiques et le répertoire de session hôte. Sans réseau externe, toute la lecture s’effectue en boucle locale. Des avertissements dus à l’absence du bus système, de FUSE et de RTKit sont attendus. Ne jamais exécuter le programme Python seul.

Sur le moteur DLNA simulé, le second argument de `scripts/check-pipewire.sh` peut être `no-get`, `eof` ou `kill`. Vérifier la fermeture du port et la disparition du processus FFmpeg après absence de requête, fermeture du canal de commande ou arrêt brutal du moteur.

Pour tester deux expirations successives sous Xvfb, créer un build dédié avec `meson setup build-timeout -Dbuild_daemon=false -Dc_args=-DND_TEST_CONNECT_MS=1200`, compiler puis exécuter `scripts/check-connect-timeout.sh build-timeout/src/gnome-network-displays`. Ce binaire de test active le délai court sur la mire. Le script vérifie les sockets sur la boucle locale et l’absence de reconnexion spontanée. Ne pas distribuer ce build.

Le mode `airplay1` de check-pipewire.sh utilise uniquement le récepteur HLS simulé dans la bulle réseau.

Les modes fill et suspend utilisent uniquement le générateur vidéo isolé. Le test suspend ne pilote aucun espace de travail GNOME.

Le scénario check-desktop-ui.sh vérifie aussi les trois réponses du dialogue de cadrage d’une fenêtre simulée. Le remplissage est le choix initial, l’affichage en entier désactive le recadrage et l’annulation interdit toute ouverture de flux.

Les contrôles GTK, RTSP et check-revision.sh acceptent GNOMECAST_TEST_IMAGE pour sélectionner une image locale. Pour Fedora 44, utiliser localhost/gnomecast-media:44 du [guide de construction](../build-aux/README.md).

Pour la qualification multimédia de la matrice, monter le dossier synthétique en lecture seule et définir GND_MEDIA_FIXTURES dans le conteneur. Les huit configurations utilisent les fixtures. La première avec moteur vérifie aussi les pistes audio reçues et les sous-titres chronométrés sur la boucle locale. Sans cette variable, la matrice ne prouve pas le décodage de ces médias.

Le mode cast de check-pipewire.sh utilise Python protobuf et la commande openssl dans le bac à sable. Le certificat local éphémère reste dans le tmpfs.

Pour qualifier la mire du binaire installé ou extrait du RPM, fournir le chemin absolu en second argument de check-rtsp.sh, après la révision. Le script attend le port RTSP en boucle locale. Il ne négocie pas le Wi-Fi Direct.

Le second argument rpm de check-desktop-ui.sh cible le titre et le préfixe du binaire extrait de la préversion. Seule la doublure du moteur est montée dans le conteneur pour ce scénario.

Le contrôle check-rtsp.sh requiert Python GI, un décodeur H.264 et un décodeur AAC dans le conteneur. RTSP_START donne les temps de démarrage locaux en millisecondes et les paquets reçus, perdus ou tardifs.

Définir GND_RTSP_RESUME=1 pour ajouter une pause de 800 ms et cinq secondes de reprise à check-rtsp.sh. Chaque phase doit produire au moins 30 tampons décodés de chaque piste et une image clé.

Les modes `dlna-silent`, `cast-silent` et `airplay1-silent` de check-pipewire.sh maintiennent la tonalité locale et coupent sa transmission. Pour interrompre uniquement le producteur vidéo, utiliser `suspend` en DLNA, `cast-suspend` ou `airplay1-suspend` en HLS.

Le scénario GTK muted contrôle le choix sans son et la transmission du paramètre au moteur. Les essais de capture native interceptent toute tentative d’initialisation PulseAudio lorsque le son est désactivé.

Les modes `portrait` et `wide` vérifient le format entier du flux H.264 (hauteur plafonnée à 1080). Les variantes `portrait-fill` et `wide-fill` doivent supprimer les marges ajoutées à la mire centrale.

Les modes `flash`, `flash-long`, `flash-screen`, `cast-flash` et `airplay1-flash` utilisent PyGObject et GStreamer pour produire des passages au noir. Comparer une fenêtre et un écran avec le même générateur. Les modes HLS contrôlent le dernier segment complet.

Comparer `dlna-hd`, `cast-hd`, `airplay1-hd` et leurs variantes `-eco` via check-pipewire.sh avec le même moteur. Le générateur fournit une mire 1080p30 avec son. Le test Cast ajoute des marges pour vérifier le remplissage. La ligne ENCODER donne le temps processeur en équivalents cœurs sur environ cinq secondes et la mémoire résidente finale du seul processus FFmpeg. Utiliser des exécutions successives à charge comparable. La consommation électrique et le coût total du bureau ne sont pas mesurés.

Pour une négociation Miracast complète sur boucle locale, lancer `GND_WFD_PROFILE=baseline scripts/check-rtsp.sh HEAD`. La valeur `high` demande un encodeur High réel. La valeur `reject` annonce seulement une résolution entrelacée et exige une fermeture avant SETUP. Sans ce paramètre, le contrôle RTSP standard reste actif.

`GNOMECAST_TEST_IMAGE=localhost/gnomecast-media:44 scripts/check-p2p-ui.sh` compile dans un conteneur sans réseau une mire qui simule les étapes de connexion Wi-Fi Direct. Les options de compilation ND_TEST_P2P_TIMEOUT et ND_TEST_CONNECT_MS réduisent chaque délai à 1,2 s dans cette construction uniquement. Le script accepte aussi le chemin de ce binaire de test en argument. Les scénarios couvrent les expirations locales, les erreurs de NetworkManager, la déconnexion et l’annulation sous Xvfb. Aucun bus système de l’hôte n’est monté.

Pour vérifier le choix d’accélération dans la bulle PipeWire, combiner `dlna`, `cast` ou `airplay1` avec `-software`, `-fallback` ou `-openh264`. Ces scénarios exigent FFmpeg avec libx264 ou, pour le dernier, libopenh264. Le générateur et le décodeur restent indépendants du moteur sous test.

## Diagnostic Wi-Fi Direct

`python3 scripts/audit-p2p.py --since "15 min ago"` lit uniquement les transitions NetworkManager du démarrage courant. Les résultats regroupent tous les clients P2P du poste, sans adresse ni nom. La durée part de prepare et peut différer de quelques millisecondes du temps de configuration. Une fin absente ne confirme pas que le lien reste actif. Un arrêt user-requested peut venir de l’application. Voir [l’audit Fire TV](../docs/audit-fire-tv.md).

`scripts/check-p2p-ui.sh` couvre également la saisie IPv4 manuelle et le retour au mode automatique sur récepteur simulé. Il contrôle la distinction entre nom de groupe et motif nftables dans le diagnostic GTK.

Le contrôle check-file-ui.sh vérifie aussi la barre de position, le déplacement en pause et son refus. Pour les moteurs mis à jour, relancer bind-portal.py sur le module préparé afin d’installer les deux adaptateurs de session Cast puis vérifier avec --check.

`scripts/check-p2p-nft.sh` vérifie les compteurs des variantes littérale et joker en TCP entrant et UDP sortant sur deux noms successifs, puis un nom exclu. Il faut Bash, Python 3, util-linux, iproute, nft et les espaces de noms utilisateur Linux autorisés. Le script isole les interfaces et les règles du poste. Ne pas le lancer avec sudo. Voir [l’audit](../docs/audit-fire-tv.md).

Avec `GND_TEST_FILE_SEEK=1 scripts/check-file-rtsp.sh HEAD`, le fichier dure treize secondes et passe du bleu au rouge, de 440 à 880 Hz, à six secondes. La sonde GTK demande un saut de 2,5 s vers 8 s. Le contrôle décode le MPEG-TS reçu et vérifie la transition anticipée, les horodatages, une image clé et la fin du transport. Le mode `GND_TEST_FILE_SEEK=reverse` enchaîne trois cibles à 8, 1 puis 10 secondes, sans rouvrir le transport.

check-file-ui.sh vérifie les réglages audio sur une doublure de récepteur, sans accès au volume du système. Le montage du module hors ligne inclut aussi les adaptateurs Cast pour lire et modifier séparément volume et sourdine.
