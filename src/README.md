# Cœur natif

Les fournisseurs annoncent des NdSink agrégés par nd-meta-provider. Le consommateur doit brancher les fabriques audio et vidéo sur le sink renvoyé par nd_sink_start_stream. Les identifiants internes ne sont pas ceux de D-Bus. nd-public-protocol.h traduit le champ protocol exposé par nd-manager.c.

- [Application](app/README.md) et [démon](daemon/README.md) avec son [processus de flux](stream/README.md).
- [Miracast](wfd/README.md) et [Google Cast](cc/README.md).

Vérifier les deux mécanismes de découverte via la [matrice Fedora](../scripts/README.md) et les [tests](../tests/README.md).

Le constructeur nd_dummy_provider_new_pattern expose uniquement le récepteur WFD de test sur la boucle locale. Ses signaux create-source et create-audio-source produisent deux éléments GStreamer indépendants à pad src statique. Le serveur les demande à la création du média RTSP, sur le chemin de traitement GStreamer, sans accès GTK. L’audio dépend du profil négocié. Voir la [commande de test GTK](app/README.md).

nd-media-queue conserve en mémoire jusqu’à 1 000 fichiers par fenêtre. Chaque ajout asynchrone est atomique et trié par nom puis chemin en ordre binaire, en conservant les doublons. Le mode dossier examine le premier niveau, ignore fichiers cachés et liens symboliques et sélectionne les extensions audio, image et vidéo reconnues. La détection du format réel reste à la charge du lecteur. Le numéro audio suit chaque entrée lors des déplacements, même pour deux occurrences du même fichier. Voir le test Meson media-queue.

Dans GTK, nd-source-spec conserve le type de source et la référence GFile éventuelle, y compris hors du système de fichiers local. nd-cast-session détient la cible demandée et le sink effectif retourné par start_stream. Chaque tentative reçoit une génération, un UUID et un GCancellable. Les callbacks vérifient la génération avant de modifier la fenêtre. L’arrêt invalide la génération, débranche les fabriques et libère la cible. Les transports doivent demander la première source après le retour de start_stream. nd-capture-policy limite le repli X11 aux erreurs d’indisponibilité du portail sur une session X11.

Pour le bureau natif, nd-capture-source prépare les éléments sur le fil principal sans les démarrer. Il exige un seul flux cohérent et une socket Unix de type flux connectée pour PipeWire. Chaque génération possède son propre canal intervideo. Une piste peut être transférée une seule fois, même en cas de demandes concurrentes. Le descripteur reste attaché à la source GStreamer jusqu’à sa destruction. Les callbacks en cours gardent leur propriétaire vivant pendant l’arrêt.

nd-pulseaudio ne décharge que le module créé par son instance. Après la demande, il attend la confirmation pendant 250 ms au maximum. Un serveur déconnecté peut empêcher cette confirmation.

nd-go-client lance un seul auxiliaire par instance depuis un chemin absolu avec `--ipc` pour les fichiers et la découverte. Pour le bureau, nd_go_client_new_desktop prend possession du descripteur de capture et le transmet sur FD 3 à un processus `--ipc-desktop` à usage unique. Brancher ready, message et closed avant start, sur le contexte GTK par défaut. Attendre ready avant send, appeler stop avant de libérer sa référence. Le client réserve l’identifiant 1 pour hello, limite les lignes à 256 Kio hors LF et les écritures à 16 messages. Il filtre stderr en le vidant sans journalisation. Une fermeture volontaire envoie EOF puis attend trois secondes avant de forcer la fin du seul enfant. Une raison closed vide indique un arrêt demandé. La validation du contenu métier et des générations appartient au consommateur.

nd-route indexe les événements du moteur Go par protocole, identifiant et interface. Un changement remplace la route et un retrait ne doit pas invalider une copie déjà sélectionnée. Pour Cast, Avahi et resolved exposent le TXT id normalisé sur le sink. Seul un identifiant hexadécimal de 128 bits non nul et une interface identique autorisent le rapprochement avec une route Go. Le nom, l’IP et l’UUID local aléatoire ne suffisent pas.

En mode fichier Miracast, nd-file-info lance GstDiscoverer sur un thread GTask avec délai de huit secondes. Les fichiers spéciaux et URI distantes sont refusés avant l’analyse. Les pistes audio sont numérotées de 1 à 64 par ordre de flux GStreamer, avec la langue si disponible. Le choix 0 conserve la première piste ou la vidéo muette. Vérifier la correspondance avec FFmpeg sur le MKV bilingue (français puis arabe). Une piste absente est refusée sans modifier le choix précédent. Le producteur mémorise l’identifiant choisi au démarrage. Une vidéo animée prime sur la pochette. nd-file-stream démarre un producteur uridecodebin3 unique à la première demande de données du transport. Il sélectionne les flux par identifiant et relie leurs pads vérifiés aux appsink. Chaque appsrc possède son propre parent WFD. GStreamer App 1.20 ou ultérieur est requis.

Le pont utilise des segments en temps courant, une origine commune et des files limitées à 500 ms ou 16 tampons côté appsrc. Le producteur ralentit quand la sortie est pleine. Une piste audio non négociée est consommée sans être envoyée. La pause suspend la lecture locale et alimente le transport en image fixe et silence. À la fin, GTK accorde au transport jusqu’à 1,5 seconde pour terminer avant sa fermeture. L’arrêt manuel interrompt cette attente.

Le registre attend la fin de l’initialisation NetworkManager, s’abonne aux changements et récupère les périphériques déjà présents. Le filtre Wi-Fi Direct reconnaît une égalité exacte ou le nom complet après le préfixe `p2p-dev-`. Il ne rapproche pas wlo1 et wlo10. Voir les tests de route avec le fournisseur factice.

Les diagnostics natifs de nd-route interrogent le serveur RTSP ou les sockets HTTP Cast en écoute. Un port nul indique une valeur indisponible. Pour Wi-Fi Direct, le nom d’interface IP est préféré au nom du périphérique. Pour Cast et MICE, l’index provient de la découverte. Aucun identifiant de connexion ou chemin HTTP n’est affiché par ce diagnostic.

Le [serveur Cast natif](cc/README.md) utilise l’index d’interface jusque dans la sérialisation destinée au daemon. Redécouvrir les appareils pour remplacer les anciennes URI Cast sans index. La cible factice reste sur la boucle locale et suit les mêmes contrôles HTTP.

Avant la connexion Wi-Fi Direct, nd-firewalld lit getZoneSettings sur le bus système avec un délai de 25 secondes. L’application ne crée ni ne recharge de zone. Elle conserve le comportement amont si le service est absent. Une zone manquante et un échec de lecture ont des diagnostics distincts. Chaque tentative P2P possède son propre GCancellable. Les réponses tardives sont ignorées et une activation NetworkManager tardive est désactivée uniquement par son propre objet.

NdRoute conserve les capacités AirPlay 1 vidéo et HLS annoncées. Le registre refuse les combinaisons incohérentes et réévalue une route dont les capacités changent. Le test Meson route couvre ce comportement.

Le choix de cadrage d’une fenêtre est transmis une seule fois au transport. Les fabriques natives lisent la marque `nd-fill` sur le bin vidéo préparé par NdCaptureSource. GTK sérialise le même choix pour le [lecteur externe](../protocol/v1/README.md).
