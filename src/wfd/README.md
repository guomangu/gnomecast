# Miracast

wfd-server.c gère le serveur RTSP. wfd-client.c négocie les capacités et wfd-media-factory.c assemble les sources et les encodeurs. Exécuter le test wfd-qos-segment puis contrôler séparément son et image sur un récepteur P2P ou MICE.

Une source vidéo révoquée, un élément indisponible ou un échec de liaison invalident la construction du média RTSP. Le test wfd-pattern inclut un cas sans source vidéo.

La vidéo issue du pont appsrc passe par videorate avant la mise à l’échelle et le filtre négocié. La capture du bureau et la mire gardent leur chemin direct. Le test `scripts/check-file-rtsp.sh HEAD` valide le profil RTSP local, sans négociation P2P ou MICE.

Le remplissage d’une fenêtre ajoute aspectratiocrop avant videoscale. Le recadrage centré démarre en 16:9 puis suit la résolution négociée. Si ce plugin est absent, la fenêtre reste entière. Les pixels de sortie sont carrés. Les bandes préservent les proportions en mode entier. Le remplissage désactive les bandes seulement quand le filtre de recadrage est présent. Le test `/wfd/fill` mesure le rendu après trois changements de taille.

Le serveur garde RESET pour négocier les pistes après DESCRIBE, puis maintient le pipeline en pause pour préserver l’horloge lors de PAUSE et PLAY. Le multiplexeur dispose de 150 ms pour annoncer ensemble les deux pistes. À chaque PLAY, le client demande une image clé à l’encodeur compatible. La distance maximale entre images clés correspond à une demi-seconde à cadence nominale. Le parseur répète SPS et PPS pour chaque IDR. Cette distance ne garantit pas un délai de décodage sous charge.

Mesurer la mire sur boucle locale avec `GND_RTSP_RESUME=1 GNOMECAST_TEST_IMAGE=localhost/gnomecast-media:44 scripts/check-rtsp.sh HEAD`. Contrôler les délais, l’arrivée des deux pistes et les pertes RTP. Les tests sans récepteur physique ne valident pas la négociation Wi-Fi Direct.

Le profil économie est copié au démarrage du partage et transmis à chaque client RTSP. Les codecs sans mode progressif sont écartés. Un codec proposant un mode économique passe avant un codec exigeant un repli, puis le profil demandé est prioritaire. Après négociation WFD, il choisit la plus grande surface progressive annoncée par le codec retenu dans la limite de 1280×720, puis la cadence la plus proche de 30 Hz à surface égale. Sans mode économique admissible, il revient au choix automatique. Celui-ci retient la taille progressive annoncée la plus proche de 1920×1080, puis la cadence la plus proche de 30 Hz. Une liste vide ou entièrement entrelacée interrompt la négociation. Le RTSP simple conserve 1080p30 par défaut. Le test `/wfd/economy` couvre les masques CEA, VESA et HH. Une mire RTSP explicitement marquée utilise 720p30 sans négociation.

Avant SETUP, le client RTSP vérifie le couple profil H.264 et mode progressif hors du fil GTK. Il considère au plus 64 descripteurs et huit couples distincts. Après trois secondes, aucune nouvelle sonde ne démarre. Chaque tentative utilise une trame noire locale et attend au plus une seconde le résultat du bus GStreamer. La résolution, la cadence et le profil dans le SPS doivent correspondre. Un échec VA permet un essai logiciel sur le même mode avant ouverture des sources. OpenH264 ne sert le profil High que si son flux de test émet effectivement ce profil. L’index choisi appartient au client. Une panne après démarrage ne relance aucune capture.

Le mode logiciel du serveur exclut VA et VA-API dès la recherche des plugins et pendant la sonde RTSP ou WFD. Le client conserve le nom statique du plugin retenu dans `nd-encoder`. Le test `/wfd/software-policy` simule un échec matériel puis un succès logiciel sur les profils Baseline et High. Il vérifie aussi l’absence de consultation VA en mode logiciel et la sélection AAC à 720p.
