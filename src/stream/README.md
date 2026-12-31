# Processus de flux

nd-stream.c gère le flux lancé par le démon. La cible gnome-network-displays-stream est installée sous libexec avec -Dbuild_daemon=true. Tester le démarrage puis la fermeture depuis le gestionnaire et contrôler la libération de la capture.

Sans sortie PulseAudio disponible, la fabrique audio retourne NULL. Vérifier le cas hors ligne avec le test Meson pulse-offline.
