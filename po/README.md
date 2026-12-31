# Traductions

POTFILES.in recense les sources gettext de l’application. Ajouter chaque nouveau fichier contenant des textes traduisibles. LINGUAS active les catalogues. Vérifier avec `msgfmt --check -o /dev/null po/fr.po` puis construire la cible Meson gnome-network-displays-pot. Le RPM de préversion installe le catalogue sous le domaine gnomecast.
