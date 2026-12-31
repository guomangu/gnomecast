# Capture PipeWire autorisée par GTK

Le script [bind-portal.py](../../scripts/bind-portal.py) s’applique après `go mod vendor` dans la copie de travail jetable de Go2TV. Il vérifie le SHA-256 de capture_linux.go, supprime la demande de portail interne au moteur puis ajoute les fichiers Go de ce dossier. Le cache Go et le dépôt amont ne sont jamais modifiés. Si l’empreinte diffère, réexaminer la révision du module avant de régénérer vendor.

Le processus de diffusion reçoit un socket UNIX connecté et le numéro du nœud autorisé par GTK. En cas de succès de `release, err := capture.BindPortal(fd, node)`, appeler `defer release()`. Un seul appel à capture.Open peut consommer ce socket. Après échec de BindPortal, le descripteur reste à la charge de l’appelant. GTK conserve la session du portail et doit arrêter la diffusion à sa fermeture.

Depuis le module préparé, lancer `go test -mod=vendor -race go2tv.app/screencast/capture`. Les tests emploient des sockets anonymes et ne prouvent pas la réception de trames PipeWire.

Le script vérifie aussi le plan d’encodage par empreinte. Si FFmpeg annonce libopenh264 sans libx264, la voie logicielle utilise OpenH264. Les essais matériels restent prioritaires. Le mode `--check` ne modifie rien. `capture.HasMonitor()` indique l’ouverture du flux audio, sans vérifier la présence de son audible.

`BindPortalWithFit(fd, node, true)` active le recadrage central 16/9 avant la limitation à 1080p. Après redimensionnement, ResizeWindow et le filtre FFmpeg utilisent la même origine entière, arrondie vers le bas pour une marge impaire. Le script vérifie également prepare.go.

window.go.in est copié dans le paquet PipeWire du module préparé. Il limite les pixels aux coordonnées VideoCrop et réadapte la fenêtre redimensionnée au format fixé au démarrage.

Seul le paramètre `window=true` active le filtrage des éclairs noirs. Après une image visible, WindowGate attend 120 ms avant de transmettre une trame entièrement noire. Une image visible arrivée entre-temps annule cette attente. Une trame noire isolée est publiée par minuteur. Le premier noir, même après changement de cadrage, et toute image comportant un canal RVB non nul passent immédiatement. Le filtre ne conserve aucune image visible et cesse de publier à la révocation ou à l’arrêt. `TestWindowBlackGate` utilise des pixels synthétiques.

`BindPortalWithEconomy(fd, node, fill, window, economy)` conserve les options de fenêtre du portail et permet de plafonner la vidéo à 1280 × 720. DesktopFilter adapte le filtre de taille commun aux sondes et à l’encodage. Après le recadrage éventuel, un seul passage bilinéaire produit des dimensions paires en conservant le rapport de forme. Vérifier le cadrage, le portrait et les petites sources avec `TestDesktopEconomy` et FFmpeg.

`BindPortalWithEncoder` ajoute le choix logiciel à la même autorisation. Le script adapte la sélection avant toute énumération de GPU et copie `encoder_test.go.in` dans le paquet pipeline. Tester aussi `go test -mod=vendor -race go2tv.app/screencast/internal/pipeline` pour vérifier le repli et le nombre de sondes simulées. Le codec est associé à l’autorisation courante, sans étiquette de périphérique.

Les deux modèles cast_seek.go.in et cast_application_seek.go.in ajoutent à Cast une commande de déplacement portant explicitement le numéro de session média et le mode de reprise. scripts/bind-portal.py contrôle les empreintes des fichiers amont avant installation dans castprotocol et castprotocol/v2/application. Le mode --check vérifie aussi ces deux ajouts.

Les modèles cast_mixer.go.in et cast_application_mixer.go.in exposent le niveau et la sourdine confirmés par le récepteur. Les champs optionnels distinguent un niveau zéro d’un niveau absent. La commande transmet uniquement le réglage demandé.
