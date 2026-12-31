# Construction isolée

Depuis la racine, construire avec `podman build -t localhost/gnomecast:45 -f build-aux/Containerfile.fedora45 build-aux`.
L’image locale fournit les dépendances de développement Fedora 45. Elle ne modifie pas les paquets du poste. Le dossier flatpak conserve les manifestes amont.
