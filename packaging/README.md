# Préversion Fedora x86_64

La [qualification preview42](../docs/progress.md#preview42) ajoute le test client HAP avant la suite réseau. Ne distribuer aucun paquet avant réussite des tests du module, de la construction et de la recette du RPM.

Depuis la racine du dépôt principal, exécuter `packaging/qualify-preview42.sh --check` pour le diagnostic seul ou `packaging/qualify-preview42.sh` pour la chaîne complète. Le lanceur exige une révision propre, les ressources locales de `../../state` et les deux images Fedora 44. Les appels Podman utilisent `--network none --pull=never`. Le dossier `dist/preview42-fc44` reçoit le RPM, les sources, le journal Go et les empreintes uniquement après la recette du paquet. Un dossier de sortie non vide est conservé et bloque la relance. Les inventaires de dépendances et de licences utilisent go list -buildvcs=false sur le module préparé hors dépôt. La révision provient de git archive.

Choisir le RPM correspondant à la version affichée par `rpm -E %fedora`. Vérifier la provenance du paquet local et son empreinte SHA-256 avant toute installation. Remplacer le nom d’exemple par le nom du fichier reçu.

```sh
rpm -qpi ./gnomecast-version.x86_64.rpm
sudo dnf install ./gnomecast-version.x86_64.rpm
gnomecast
```

Suivre les [essais Bureau et Fichier](../README.md#essayer-la-préversion-rpm). Le RPM installe un lanceur propre, un moteur privé et les traductions disponibles sous le domaine `gnomecast`. Il ne crée ni zone de pare-feu ni service de diffusion. Le bureau dépend des codecs GStreamer disponibles et de la prise en charge du matériel. Préférer un fichier MP4 H.264/AAC directement compatible. Une conversion temporaire peut solliciter le processeur et le disque, ou échouer si FFmpeg ne dispose pas des encodeurs requis.

Pour retirer la préversion, fermer Gnomecast puis exécuter `sudo dnf remove gnomecast`. Examiner la transaction proposée avant de la confirmer.

## Construction locale

Depuis un checkout propre, utiliser le [module Go préparé avec vendor](../scripts/README.md), pipewire-devel sur l’hôte, Go 1.27.5 et une image Podman locale `localhost/gnomecast:44` avec les dépendances de compilation, pipewire-libs, dbus-daemon pour le bus privé, gstreamer1-plugin-openh264, gstreamer1-plugin-libav, gstreamer1-plugins-bad-free-extras pour la mire WFD et rpmbuild. La variable GNOMECAST_BUILD_IMAGE permet de choisir une autre image locale. Pour Fedora 45, remplacer 44 par 45 dans l’image et la commande.

```sh
PATH="$(GOTOOLCHAIN=go1.27.5 go env GOROOT)/bin:$PATH" packaging/build-preview.sh 44 /module/avec/vendor /destination
```

Le script archive HEAD. La spec installe les fichiers renommés et le lanceur `org.gnomecast.Preview.desktop`. Pour vérifier séparément la collecte hors ligne, choisir une destination neuve et exécuter avec la même chaîne Go.

```sh
PATH="$(GOTOOLCHAIN=go1.27.5 go env GOROOT)/bin:$PATH" python3 packaging/collect-go-licenses.py /module/avec/vendor /staging/licences
```

Consulter `manifest.json` pour les composants et les empreintes des textes copiés. Cette collecte ne couvre pas l’analyse individuelle des en-têtes de chaque fichier source.

## Essai isolé du paquet

Avec une image propre et GNOME Network Displays déjà installé, le script installe le RPM local sans réseau, vérifie les fichiers, la réponse du moteur privé et le titre GTK sous Xvfb. Il retire le paquet et vérifie la version et le binaire de GNOME Network Displays. Remplacer 44 par 45 pour le deuxième environnement.

```sh
podman build --build-arg FEDORA=44 -t localhost/gnomecast-runtime:44 -f packaging/Containerfile.runtime packaging
packaging/test-installed.sh 44 /destination/x86_64
```

Ces paquets de préversion locaux ne sont pas signés. La compilation assemble le code C extrait de Git et le binaire Go issu du module préparé hors ligne. Elle ne fournit pas de garantie de reproductibilité bit à bit.

La série preview7 ajoute le bureau via le moteur privé et les fichiers via Miracast. Pour le test de mise à jour, fermer la fenêtre précédente avant installation et vérifier le nouveau numéro avec `rpm -q gnomecast`. Les dépendances ELF du moteur sont détectées par rpmbuild, y compris libpipewire.

La preview8 limite le service HTTP Google Cast natif à la route sélectionnée et exige une URL aléatoire par session. Le contrôle RPM répète trente fois la lecture HTTP locale Cast avec arrêt et nouvelle session. Il inclut aussi trente démarrages et arrêts DLNA simulés dans le même processus.

Pour vérifier la mise à jour et le retour arrière dans le conteneur de test, utiliser `packaging/test-upgrade.sh 44 /ancien.rpm /nouveau.rpm`. À chaque étape, le script vérifie la version installée, les fichiers, le dialogue avec le moteur et la conservation du binaire GNOME Network Displays.

## Archive des sources Linux

La construction produit aussi `gnomecast-<révision>-sources.tar.xz` dans un dossier de sortie neuf. Le script source-bundle.py ajoute à l’archive Git le sous-ensemble de Go2TV et de vendor utilisé pour la cible Linux et ses tests, les avis de licence et leur inventaire. Il inclut les fichiers spécifiques au détecteur de courses, exécute les tests Go du moteur, de la capture et de la sélection d’encodeur avec `-race` et compare octet par octet deux constructions du moteur avant traitement RPM. Les outils hôte et bibliothèques système restent externes. Cette vérification ne garantit pas la reproductibilité du paquet complet.

Depuis la racine extraite, avec la même chaîne Go, les en-têtes PipeWire et les dépendances natives du [guide Fedora](../build-aux/README.md), exécuter `meson setup build -Dgnomecast_preview=true -Dgo2tv_module="$PWD/go-module"`, puis `meson compile -C build` et `meson test -C build --print-errorlogs`. Le sous-ensemble ne permet pas de régénérer vendor pour toutes les commandes Go2TV. Pour changer la cible, repartir de la révision amont verrouillée.

La recommandation google-noto-sans-arabic-vf-fonts fournit les glyphes arabes pour les sous-titres. Vérifier la couverture installée avec `fc-list :lang=ar family`.

Pour tester la preview15, privilégier Fedora 44 x86_64 et vérifier la mise à jour depuis les preview8, preview10, preview11, preview12, preview13 et preview14 dans une image isolée. Contrôler le moteur extrait via les scénarios PipeWire, les commandes de lecture et les sous-titres avant livraison.
