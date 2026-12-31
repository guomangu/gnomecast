# Google Cast natif

`cc-ctrl.c` pilote le canal Cast, `cc-http-server.c` sert le flux de `cc-media-factory.c`. Préserver les fichiers protobuf générés. Ne jamais journaliser les trames, leur contenu JSON ou l’URL du média.

`cc-network.c` vérifie les IPv4 privées ou de lien local, y compris les IPv4 mappées en IPv6, sur le sous-réseau de l’interface découverte. La boucle locale est réservée aux connexions locales sur lo. Les adresses IPv6 natives et les routes sans index sont refusées. Le filtre écarte les tunnels courants sans garantir la détection de tous les VPN.

Un partage du bureau exige une piste vidéo. Si sa création échoue, la fabrique refuse le démarrage et le serveur libère le port. Un profil audio seul doit être demandé explicitement. Vérifier avec le cas /cc/http/revoked.

Le serveur écoute seulement sur l’adresse source du contrôle, sur un port attribué par le noyau. Chaque démarrage génère 24 octets aléatoires avec getrandom. Le serveur compare le chemin fourni par libsoup, l’hôte et les deux adresses, refuse les paramètres et limite la lecture à un GET actif. HEAD ne démarre pas la capture. L’arrêt invalide le chemin, ferme les sockets et libère le pipeline.

Le média circule en HTTP clair. Les contrôles de route et le chemin imprévisible ne garantissent ni la confidentialité ni l’identité matérielle du récepteur. La politique de certificat Cast amont reste inchangée. Utiliser un réseau de confiance. Vérifier avec `meson test -C build cc-network cc-http --print-errorlogs` puis valider lecture et arrêt sur un récepteur autorisé.

Le remplissage d’une fenêtre ajoute aspectratiocrop avant videoscale, au format 16:9. Sans ce plugin, la fenêtre reste entière. Les pixels de sortie sont carrés. Les bandes préservent les proportions en mode entier. Le remplissage désactive les bandes seulement quand le filtre de recadrage est présent. Le test `/cc/fill` mesure le rendu après trois changements de taille.

Le partage vidéo privilégie H.264. En l’absence de profil H.264 utilisable, le moteur essaie VP8 profil 0 dans WebM avec Opus, Vorbis ou sans son. Chaque GET reçoit les en-têtes et attend une image clé. Le test `/cc/http/vp8` décode deux connexions successives sur boucle locale avec deux décodeurs indépendants.

Pour le bureau en mode Économie, la fabrique cible 1280 × 720 à 30 images/s et règle la cible VP8 à 1,8 Mbit/s. Le profil automatique conserve 1920 × 1080 et 3 Mbit/s. Le test `/cc/fill` mesure les pixels avec et sans recadrage sur les deux profils pendant les changements de taille.

En automatique, un candidat VA est essayé sur une mire noire dans une fabrique isolée avant la connexion Cast. Le fil GTK ignore le résultat si la session a changé. En cas d’échec de cette sonde, une sélection logicielle retient x264 ou VP8/WebM selon les éléments installés. Le choix explicite du logiciel exclut VA dès la recherche. Le test `/cc/software` vérifie la sélection logicielle et une sonde VP8 sans source utilisateur.
