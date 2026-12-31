# Application GTK

nd-window.c associe le modèle nd-sink-list-model à la fenêtre et pilote le portail et PulseAudio. nd-codec-install traite les composants absents. Vérifier sur une session graphique le choix de cible, le refus du portail et l’arrêt avant une deuxième connexion. La compilation seule ne couvre pas ces interactions.

Pour essayer la mire, fermer toute instance puis lancer `NETWORK_DISPLAYS_WFD_PATTERN=1 build/src/gnome-network-displays`. Sélectionner « Dummy WFD Test Pattern » puis connecter un lecteur WFD local à `rtsp://127.0.0.1:7236/wfd1.0`. Ce mode ignore la découverte réelle, le portail, X11 et PulseAudio. Il exige les plugins GStreamer de base et les encodeurs WFD. Arrêter dans GTK puis relancer sans la variable pour revenir au bureau.

Le choix d’une cible bureau crée une génération NdCastSession. GTK demande alors le portail avec la fenêtre parente, puis prépare la sortie audio privée avant de lancer le transport. Seule une indisponibilité à la création du portail en session X11 avec affichage X11 permet le repli. Un refus ou une fermeture arrête le parcours. Tester aussi l’annulation pendant la sélection, une nouvelle cible immédiatement après et la fermeture de GTK avec demande en cours. Les réponses tardives doivent libérer leurs ressources sans relancer la diffusion.
