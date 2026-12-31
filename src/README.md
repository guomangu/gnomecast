# Cœur natif

Les fournisseurs annoncent des NdSink agrégés par nd-meta-provider. Le consommateur doit brancher les fabriques audio et vidéo sur le sink renvoyé par nd_sink_start_stream. Les identifiants internes ne sont pas ceux de D-Bus. nd-public-protocol.h traduit le champ protocol exposé par nd-manager.c.

- [Application](app/README.md) et [démon](daemon/README.md) avec son [processus de flux](stream/README.md).
- [Miracast](wfd/README.md) et [Google Cast](cc/README.md).

Vérifier les deux mécanismes de découverte via la [matrice Fedora](../scripts/README.md) et les [tests](../tests/README.md).

Le constructeur nd_dummy_provider_new_pattern expose uniquement le récepteur WFD de test sur la boucle locale. Ses signaux create-source et create-audio-source produisent deux éléments GStreamer indépendants à pad src statique. Le serveur les demande à la création du média RTSP, sur le chemin de traitement GStreamer, sans accès GTK. L’audio dépend du profil négocié. Voir la [commande de test GTK](app/README.md).

Dans GTK, nd-source-spec conserve le type de source et la référence GFile éventuelle, y compris hors du système de fichiers local. nd-cast-session détient la cible demandée et le sink effectif retourné par start_stream. Chaque tentative reçoit une génération, un UUID et un GCancellable. Les callbacks vérifient la génération avant de modifier la fenêtre. L’arrêt invalide la génération, débranche les fabriques et libère la cible. Les transports doivent demander la première source après le retour de start_stream. nd-capture-policy limite le repli X11 aux erreurs d’indisponibilité du portail sur une session X11.

nd-pulseaudio ne décharge que le module créé par son instance. Après la demande, il attend la confirmation pendant 250 ms au maximum. Un serveur déconnecté peut empêcher cette confirmation.

nd-go-client lance un seul auxiliaire par instance depuis un chemin absolu avec `--ipc`. Brancher ready, message et closed avant start, sur le contexte GTK par défaut. Attendre ready avant send, appeler stop avant de libérer sa référence. Le client réserve l’identifiant 1 pour hello, limite les lignes à 256 Kio hors LF et les écritures à 16 messages. Il filtre stderr en le vidant sans journalisation. Une fermeture volontaire envoie EOF puis attend trois secondes avant de forcer la fin du seul enfant. Une raison closed vide indique un arrêt demandé. La validation du contenu métier et des générations appartient au consommateur.

nd-route indexe les événements du moteur Go par protocole, identifiant et interface. Un changement remplace la route et un retrait ne doit pas invalider une copie déjà sélectionnée. Pour Cast, Avahi et resolved exposent le TXT id normalisé sur le sink. Seul un identifiant hexadécimal de 128 bits non nul et une interface identique autorisent le rapprochement avec une route Go. Le nom, l’IP et l’UUID local aléatoire ne suffisent pas.
