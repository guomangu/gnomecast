# Application GTK

nd-window.c associe le modèle nd-sink-list-model à la fenêtre et pilote le portail et PulseAudio. nd-codec-install traite les composants absents. Vérifier sur une session graphique le choix de cible, le refus du portail et l’arrêt avant une deuxième connexion. La compilation seule ne couvre pas ces interactions.

Pour essayer la mire, fermer toute instance puis lancer `NETWORK_DISPLAYS_WFD_PATTERN=1 build/src/gnome-network-displays`. Sélectionner « Dummy WFD Test Pattern » puis connecter un lecteur WFD local à `rtsp://127.0.0.1:7236/wfd1.0`. Ce mode ignore la découverte réelle, le portail, X11 et PulseAudio. Il exige les plugins GStreamer de base et les encodeurs WFD. Arrêter dans GTK puis relancer sans la variable pour revenir au bureau.
