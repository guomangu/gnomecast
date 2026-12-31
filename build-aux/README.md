# Construction isolée

Depuis la racine, construire avec `podman build -t localhost/gnomecast:45 -f build-aux/Containerfile.fedora45 build-aux`.
Pour un RPM Fedora 44, ajouter `--build-arg FEDORA=44` et utiliser le nom `localhost/gnomecast:44`. Les deux images incluent pipewire-libs pour exécuter le moteur pendant les essais RPM. L’image locale par défaut fournit les dépendances de développement Fedora 45. Elle ne modifie pas les paquets du poste. Le dossier flatpak conserve les manifestes amont.

Pour les tests Go2TV amont, ajouter les en-têtes PipeWire et X11 avec `podman build -f build-aux/Containerfile.go -t localhost/gnomecast-go:45 build-aux`. Préparer Go 1.27.5 et le cache de modules avant les essais hors ligne.

L’image `podman build -f build-aux/Containerfile.ui -t localhost/gnomecast-ui:45 build-aux` ajoute Xvfb, les outils de test GTK et procps-ng. Utiliser un serveur X virtuel, un bus privé et `--network none`. Les tests natifs utilisent un bus privé et un encodeur H.264.

Pour le test RTSP, construire `podman build -t localhost/gnomecast-media:45 -f build-aux/Containerfile.media build-aux`. Cette image ajoute les codecs disponibles chez Fedora et OpenH264. Vérifier les éléments GStreamer requis avec gst-inspect-1.0 avant de qualifier une nouvelle version.

Le travail GitLab facultatif `gnomecast-offline` attend une image de compilation locale définie par GNOMECAST_BUILD_IMAGE et un module déjà préparé, monté en lecture seule au chemin GNOMECAST_GO_MODULE dans le runner. Le travail natif lance également les tests Meson. Voir [la matrice](../scripts/README.md).

Pour la qualification Fedora 44, construire la base 44 puis lancer `podman build -t localhost/gnomecast-media:44 -f build-aux/Containerfile.integration build-aux`. Cette image réunit les dépendances GTK, PipeWire et multimédias sans les dépendances de développement Fyne. Pour une autre base locale, préciser `--build-arg BASE=localhost/gnomecast:45` et adapter le nom de sortie. Employer `GNOMECAST_TEST_IMAGE=localhost/gnomecast-media:44` avec les scripts GTK et RTSP. Le moteur Go et les fixtures restent externes.

Pour contrôler les sous-titres en arabe, la cible intégration inclut Noto Sans Arabic. Vérifier avec `fc-list :lang=ar family` avant la revue des glyphes.
