# Tests natifs

hap-client.go et hap-interop_test.go sont injectés uniquement dans le test en mémoire de scripts/check-hap.py. Le premier donne accès aux fonctions du client Go2TV épinglé. Le second vérifie le serveur complet jusqu’à /info chiffré.

Meson déclare les tests dans src/meson.build et src/wfd/meson.build. Lancer `meson test -C build --print-errorlogs` après configuration. Les tests client-event couvrent les événements génériques, P2P et MICE. wfd-qos-segment vérifie les segments temporels. public-protocol teste les valeurs du contrat D-Bus, y compris les types factices. Ces tests ne nécessitent aucun téléviseur.

`meson test -C build wfd-pattern --print-errorlogs` sollicite les signaux du récepteur factice et vérifie deux cycles avec vidéo 640×360 à 30 images/s et audio stéréo 48 kHz à faible volume vers fakesink. Nécessite les plugins GStreamer de base. Ce contrôle ne couvre ni RTSP, ni les encodeurs, ni le rendu sur téléviseur.

Avec le [moteur préparé](../scripts/README.md), lancer `python3 tests/test-dlna.py /chemin/gnd-go2tv`. Le lecteur simulé sur boucle locale vérifie les commandes SOAP, HEAD, une plage HTTP, SIGTERM et la fermeture du serveur. Il ne décode pas le média.

`python3 tests/test-controls.py HELPER 'mire été.mp4'` utilise la boucle locale, Python avec protobuf et OpenSSL. Il vérifie la pause, la reprise, les refus et les changements de média sur des récepteurs simulés. Pour GTK, fake-file-ui.c examine l’état du bouton et la conservation de la file dans check-file-ui.sh.


Le test DLNA vérifie aussi le corps entier, les plages hors limites (416), les chemins et requêtes non autorisés (404) et le refus de POST (405).

`meson test -C build cast-session --print-errorlogs` utilise un NdSink factice pour distinguer la cible sélectionnée du transport effectif, émettre la première demande de source et contrôler les générations après interruption et relance. Il simule aussi la révocation pendant un callback RTSP, suivie du démarrage d’une nouvelle génération. Le scénario X11 sans portail est couvert par `scripts/check-desktop-ui.sh`.

Le test Meson `capture-source` vérifie les variantes du portail, les erreurs de descripteur et la suppression du plugin PipeWire dans un sous-processus. Les cas positifs X11 et PipeWire nécessitent ximagesrc, pipewiresrc et les éléments intervideo. Vérifier les éventuels SKIP avec `build/src/test-capture-source`. Les sources restent à l’état NULL et les transferts concurrents sont testés sans capturer le bureau. La boîte de dialogue du portail et le routage du son exigent une session graphique distincte.

Le test pulse-offline force un socket absent et vérifie deux initialisations et libérations, sans modifier le serveur utilisateur.

`meson test -C build go-client --print-errorlogs` lance fake-go.py en sous-processus. Il vérifie notamment la négociation, l’annulation, les files bornées, le délai de réponse et les ruptures du flux. Python 3 est nécessaire. Les scénarios desktop utilisent une paire de sockets Unix pour vérifier la transmission du descripteur 3 avec le nœud 42 et sa fermeture après arrêt, refus de version, absence de capacité desktop ou annulation préalable. Ils ne sollicitent ni portail ni serveur PipeWire. Le scénario DLNA utilise aussi le moteur Go en mode privé et les [exemples JSONL](../protocol/v1/README.md). Il exige une confirmation GetTransportInfo avant l’événement playing et vérifie les arrêts sur EOF, stop et cancel. Un ordre d’arrêt d’une génération obsolète doit être refusé, un arrêt répété doit réussir.

Lorsque go2tv_module est renseigné, go-client-real relie le client GLib au binaire Go construit par Meson. Il vérifie hello, status au repos et la fermeture.

`meson test -C build route --print-errorlogs` couvre les homonymes, retraits, annonces invalides et le rapprochement de Cast à travers un NdMetaSink. Les trames mDNS et SSDP, leurs durées de vie et les fragments contradictoires sont testés par `go test -mod=vendor -race ./cmd/gnd-go2tv` dans le module préparé.

Pour la recette GTK, dans le conteneur UI Fedora avec `--network none`, monter tests/fake-discovery.py en lecture seule à la place de /usr/local/libexec/gnd-go2tv. Lancer la fenêtre sans variable de mire sous Xvfb avec D-Bus privé. À 360 × 480, vérifier deux lignes Salon (DLNA, AirPlay audio seul) et une ligne Bureau (Cast). Cliquer sur Salon doit expliquer l’indisponibilité de la capture et ne pas demander le portail. Ne jamais installer cette fixture sur le poste.

`python3 tests/test-large-media.py /chemin/gnd-go2tv` exécute 30 processus successifs contre le lecteur local. Chacun lit neuf octets au-delà de 4 Gio sur un fichier creux, puis contrôle Stop, la sortie du processus et la fermeture du port. Ce test ne mesure pas les ressources d’une session graphique.

`fake-file-player.py` émet une route AirPlay simulée, une fin obsolète et une demande de code artificiel. Ne le lancer que via le [contrôle GTK isolé](../scripts/README.md). Les tests Go remote_adapters utilisent des doubles de sessions Cast et AirPlay. Le lecteur DLNA contrôle aussi la fin naturelle, le redémarrage et le refus d’une origine de contrôle différente.

Pour la [préversion Fedora](../packaging/README.md), configurer Meson avec `-Dgnomecast_preview=true` puis lancer `python3 tests/check-preview.py build` pour comparer le nom, le domaine gettext et l’identité GTK au lanceur.

Pour la position Miracast, vérifier la durée détectée, la recherche pendant la lecture et la pause, la continuité des horodatages et la fin de piste après reprise.

Pour Miracast fichier, lancer `meson test -C build file-info file-stream --print-errorlogs`. Sans données externes, ces tests couvrent le refus des répertoires, périphériques et URI distantes, l’annulation et un WAV synthétique avec pause de deux secondes, reprise, audio inactif et arrêt. Pour inclure les formats vidéo, photo et musique, générer les [médias de test](../scripts/README.md) puis préfixer la commande par `GND_MEDIA_FIXTURES=/chemin/absolu`. Les sorties fakesink vérifient les horodatages monotones et un écart inférieur à 250 ms aux extrémités des pistes. Le test RTSP indépendant utilise rtsp-file-receiver.py. Il exige la fin de flux sans erreur, contrôle les compteurs RTP de retard et perte, puis décode le TS entier, dernier paquet inclus.

Les doublures fake-desktop-portal.c et fake-desktop-player.py servent au [test GTK de bureau](../scripts/README.md) en conteneur isolé. Le portail factice conserve sa session sans bus jusqu’à la sortie du processus. Le test observe les appels et la fermeture du descripteur sans simuler la négociation des trames PipeWire.

`meson test -C build route --print-errorlogs` vérifie aussi le nom de la carte Wi-Fi Direct, le chargement initial des cibles, les doublons, les retraits et le remplacement du fournisseur. Les tests Go de discovery_status_test.go remplacent les sockets UDP et injectent les refus d’envoi sans trafic LAN.

Le [test GTK de découverte](../scripts/README.md) utilise fake-probes.py et probe-inspector.c pour observer les états du bouton et le contenu du dialogue sous Xvfb.

`python3 tests/check-reuse.py /chemin/gnd-go2tv` exerce 30 cycles de lecture dans un même moteur Linux sur la boucle locale. Le lecteur simulé alterne arrêt et annulation. Après chaque fin, le test vérifie le refus de connexion, les descripteurs, threads, sockets et enfants du processus dans /proc. Les ressources du runtime Go peuvent se stabiliser après démarrage. Aucune session de portail ou de Wi-Fi Direct dans cet essai.

Dans un conteneur isolé disposant des encodeurs WFD et du port local 7236 libre, `GND_TEST_WFD_PORT=1 meson test -C build route --print-errorlogs` vérifie deux ouvertures et fermetures RTSP. Le scénario GTK de bureau valide séparément la progression des diagnostics, l’absence d’URL ou de jeton dans les libellés et le temps écoulé.

Dans un conteneur sans réseau avec les plugins GStreamer audiotestsrc, videotestsrc, Vorbis, WebM, vp8enc, vp8dec et multisocketsink, exécuter `meson test -C build cc-network cc-http --print-errorlogs`. Les tests couvrent la sélection d’interface, les requêtes de deux clients sur la boucle locale, le décodage VP8 par deux lecteurs successifs, l’arrêt et le renouvellement du chemin. Ils ne simulent pas le canal de contrôle TLS d’un Chromecast.

Le test `pipewire-live.py` s’exécute exclusivement via [check-pipewire.sh](../scripts/README.md). Il fournit une mire BGRA animée et un son de 440 Hz sur un moniteur virtuel, passe un socket PipeWire sur FD 3 à l’auxiliaire Linux et vérifie le flux TS reçu par un MediaRenderer simulé, les événements et la fermeture du port. Il décode vingt images et mesure les passages à zéro du son AAC. La permission GNOME, le réseau physique et le rendu du téléviseur ne font pas partie de cet essai.

`meson test -C build firewalld p2p-discovery p2p-profile p2p-client-event desktop-timeout --print-errorlogs` utilise un bus privé avec dbus-daemon et un moteur JSONL factice. Vérifier la lecture lente (650 ms), le refus, la liste vide et l’absence du nom exact de zone, la réponse tardive à une ancienne tentative, le lecteur sans GET et la suspension pendant la saisie du PIN. Les doubles P2P contrôlent la sérialisation des recherches, les paramètres privés du profil, les notifications NetworkManager, le refus, l’annulation et la liaison RTSP après attribution IPv4. Le test de profil intercepte l’attachement du serveur avant toute ouverture de socket. Seule la cible de test injecte un délai de 600 ms et le chemin du faux auxiliaire. Les essais de processus et de transport isolés figurent dans le [guide des scripts](../scripts/README.md).

`airplay-loop.py` simule un lecteur AirPlay 1 pour `pipewire-live.py`. Lancer via `scripts/check-pipewire.sh /chemin/du/helper airplay1`.

Les tests Meson route et desktop-timeout couvrent les capacités AirPlay 1 et la transmission du refus d’authentification à GTK. Le faux récepteur de `airplay-loop.py` est réservé au scénario isolé `scripts/check-pipewire.sh /chemin/gnd-go2tv airplay1`. Le profil TXT de la Freebox est une donnée de test, sans preuve de restitution physique.

Les modes fill et suspend vérifient respectivement les bords de la vidéo décodée et une pause de trois secondes du producteur synthétique suivie de sa reprise.

Pour le cadrage, vérifier `meson test -C build capture-source wfd-pattern cc-http desktop-timeout`, puis le [scénario GTK](../scripts/README.md) sous Xvfb. Les tests de fabrique `/wfd/fill` et `/cc/fill` utilisent `framing.h` pour mesurer les pixels de la sortie 1920×1080 après trois changements de taille via intervideo (portrait, format ultra-large puis 319×239). La doublure du portail distingue fenêtre et moniteur et le lecteur vérifie le booléen reçu.

`meson test -C build media-queue --print-errorlogs` vérifie le tri et l’ajout atomique de sélections et de dossiers locaux, le filtrage, l’annulation, les erreurs et les opérations sur les pistes futures. Les fichiers temporaires sont vides, aucun décodage n’est attendu. Dans `test-dlna.py`, le lecteur simulé rapporte quatre secondes sur quatre via GetPositionInfo. Seule la fin naturelle doit produire `ended.completed=true` et permettre l’enchaînement.

Pour les pistes audio, lancer `GND_MEDIA_FIXTURES=/chemin/fixtures meson test -C build file-info file-stream media-queue --print-errorlogs` avec les fichiers de `scripts/media-fixtures.sh`. Sur le MKV bilingue, les scénarios `/stream/mkv` et `/stream/mkv-second` comptent les passages positifs du signal décodé sur deux secondes, après 500 ms d’amorçage. Attendu à ±3 Hz, 440 Hz en automatique et 660 Hz sur la seconde piste. Les autres contrôles vérifient les langues, les pistes absentes, le retour au choix automatique et l’indépendance des doublons après déplacement.

Après scripts/media-fixtures.sh, lancer `python3 tests/check-audio-selection.py /chemin/gnd-go2tv /dossier/fixtures`. Deux récepteurs locaux vérifient par décodage la sortie MKV et MP4, pistes 440 et 660 Hz et rejet de la troisième piste absente. FFmpeg et FFprobe requis.

Le test `/subtitle/seek` compare le même MKV avec et sans piste intégrée après un saut à 2,2 s. La zone entre les répliques doit rester vide, puis le texte arabe doit apparaître en bas de l’image. Les tests `/stream/seek` et `/stream/seek-stop` utilisent test.webm et vérifient les discontinuités, les demandes d’image clé et l’arrêt.

Avec `GND_MEDIA_FIXTURES` défini, le test `/subtitle/pixels` compare cinq images du MKV témoin aux mêmes images avec sous-titres intégrés ou externes (SRT, WebVTT, ASS et SSA). Il contrôle la variation de luminance en bas de l’image pendant les deux répliques en français et en arabe, leur intervalle, un retard de 500 ms et les avances de 900 ms et 2 100 ms qui coupent ou suppriment la première réplique. Il ne vérifie pas la forme des glyphes. Le test de file contrôle le déplacement et la désactivation des choix indépendants sur deux occurrences du même fichier.

Avec `--subtitles`, le script `check-audio-selection.py` utilise un fond noir, la piste audio 2 et deux répliques. La mesure à 20 images/s contrôle apparition et disparition en DLNA simulé pour MKV intégré, SRT +200 ms, VTT −200 ms, ASS et SSA. Vérifier séparément la lisibilité des glyphes.

Le test `capture-crop` vérifie des trames synthétiques RGB et 4:2:0. Le cas `/capture/resize-privacy` change vingt fois la zone ou le format en cours de lecture et compare les octets visibles, la chrominance et le remplissage. Il vérifie le changement de rectangle, le rejet des zones invalides et la restitution de l’image complète sans métadonnée. Le pont intervideo doit reproduire 40 fois les pixels recadrés quand le producteur suspend ses envois. Cette simulation ne couvre pas le comportement du compositeur lors d’un changement de bureau.

cast-loop.py répond aux commandes Cast V2 sur la boucle locale du test PipeWire. Le scénario cast vérifie la demande de direct et décode le segment HLS. Aucun appareil Google ni service externe ne participe.

rtsp-start.py mesure sur la mire le premier tampon MPEG-TS reçu puis la première image et le premier tampon audio décodés. Les horloges partent de la mise en lecture du récepteur de test, après démarrage du serveur. Vérifier aussi les compteurs RTP.

Dans les essais HLS de suspension, le lecteur vérifie trois segments distincts avant, pendant et après la pause. La mire doit rester visible et immobile pendant la pause et le son doit continuer. Les modes silencieux contrôlent une seule piste H.264 malgré le son émis par le système isolé.

Le test capture-source contrôle également les échantillons du silence de remplacement sur la voie native. Le faux portail vérifie que le choix sans son précède le démarrage de la capture.

Pour les fenêtres en 641×1139 et 1281×361, le test PipeWire attend respectivement 608×1080 et 1280×360 en entier et 640×360 sans bordure en remplissage.

La mire du test de clignotement injecte deux images noires consécutives par seconde à 30 images/s. Le témoin écran doit les restituer, la fenêtre doit les absorber et le noir prolongé doit rester visible. Le test observe les images décodées, sans piloter les espaces de travail.

Les scénarios de profils HD et économie de pipewire-live.py vérifient la définition H.264 décodée, le mouvement et la tonalité de 440 Hz. Ils simulent un écran DLNA, une fenêtre entière AirPlay 1 et une fenêtre recadrée Google Cast. Les mesures CPU et mémoire utilisent le système de fichiers /proc privé du test.

Le récepteur synthétique wfd-receiver.py échange les messages M1 à M5 avec la mire puis reçoit le MPEG-TS sur la boucle locale du conteneur. Les tests wfd-pattern injectent des échecs de sonde et vérifient les limites des tentatives, les doublons et les annonces High seules.

Les tests P2P remplacent les interfaces système par des noms synthétiques et simulent les propriétés de NetworkManager. Vérifier notamment le rejet d’un ancien groupe, la sélection d’un nouveau groupe unique, le cas ambigu et la priorité donnée au nom confirmé.

Le test p2p-profile inspecte les objets libnm sans activer le réseau. Il vérifie la portée par cible, les bornes CIDR privées et le retour à la configuration automatique. Le scénario IPv4 de check-p2p-ui.sh utilise la mire et un dialogue GTK sous Xvfb.

`python3 tests/test-audit-p2p.py` valide le résumé anonyme des phases NetworkManager.

Les doublures de p2p-profile simulent aussi le retrait ou le remplacement d’un pair avant l’activation, la perte du lien, les expirations du supplicant, les échecs DHCP et les réponses tardives. Le test p2p-client-event vérifie la conservation de la phase pendant l’erreur. Le pilote GTK fake-p2p-ui.c est chargé uniquement dans le conteneur de check-p2p-ui.sh.

Le générateur Python des essais flash traite explicitement SIGINT pour fermer sa pipeline quand la suite tourne en arrière-plan. Vérifier la fin du générateur après la fermeture du moteur, y compris avec un lanceur qui ignore SIGINT.

Le test d’accélération PipeWire simule une liste d’encodeurs FFmpeg et fait échouer la sonde QSV. Il contrôle l’absence de sonde en mode logiciel, le lancement unique de l’encodeur logiciel attendu et le nom communiqué à GTK. Le flux est réellement encodé et décodé. Le choix OpenH264 simule un poste sans libx264. Aucun périphérique physique n’est monté.

Pour la position de lecture, test-controls.py compare les commandes réelles et les événements JSONL de récepteurs simulés. La doublure GTK de check-file-ui.sh couvre la capacité indisponible, le refus, la pause maintenue, la reprise et l’arrêt pendant une demande.

Pour le saut RTSP fichier, `seek-file-ui.c` pilote la barre GTK dans le conteneur. `check-seek-media.py` mesure les changements de couleur et de fréquence dans le flux reçu. Lancer `GND_TEST_FILE_SEEK=1 scripts/check-file-rtsp.sh HEAD` depuis la racine. Le test ne couvre pas la négociation Wi-Fi Direct. La variante `GND_TEST_FILE_SEEK=reverse` vérifie aussi le retour en arrière, la reprise des deux pistes et la présence d’une image clé à chaque transition.

Pour les fichiers Go2TV, check-file-ui.sh vérifie l’absence de commande audio automatique, un refus de changement de niveau, sa confirmation et les capacités distinctes de la sourdine. test-controls.py contrôle le niveau zéro, la sourdine conservée et le remplacement du média sur les lecteurs simulés.

Pour les diagnostics du direct, lancer le test Meson desktop-timeout et les tests Go TestPlaybackCodes, TestLive et TestHTTP avec le détecteur de courses. Les scénarios séparent réponse du lecteur, requêtes du pair et transmission des premiers octets.
