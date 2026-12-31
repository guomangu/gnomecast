# Matrice fonctionnelle de Gnomecast

Inspection de [Go2TV v3.0.0](https://github.com/alexballas/go2tv/tree/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc) et [GND](https://github.com/GNOME/gnome-network-displays/tree/2b26c9093e8a58e71bce024ca9f98ece5c81bea1). Les chemins sous `src/` relèvent de GND, les autres de Go2TV. Les références à Fyne indiquent où étudier la logique à extraire. La fenêtre reste en GTK.

Les huit parcours sont présents dans les sources. Aucun n’est qualifié sur téléviseur. Les [résultats locaux](progress.md) distinguent simulations, essais de codecs et mesures de bout en bout. Le [tableau de recette](validation.csv) reste ouvert pour chaque appareil. Pour les fonctions P1 à P3, les colonnes décrivent le travail cible sauf mention explicite de validation.

## P0

| Parcours | Entrée amont | Composant et état | Test attendu |
|---|---|---|---|
| B1 | `src/nd-wfd-p2p-sink.c`, `src/nd-wfd-mice-sink.c` | WFD natif | Changer d’écran, vérifier son et arrêt sur Fire TV compatible |
| B2 | `src/nd-cc-sink.c`, `internal/gui/actions.go` | CC natif, option Go2TV HLS simulée | Une capture unique, aucun secours après refus |
| B3 | `internal/gui/dlna_screencast.go` startDLNAScreencast | TS Go2TV et FFmpeg, contrôle DLNA simulé | Lecture continue, arrêt du processus |
| B4 | `internal/gui/airplay_screencast.go` newAirPlayScreencastJob | HLS, contrôle AirPlay simulé | Mesurer retard A/V, exclure les enceintes |
| F1 | `src/app/nd-window.c` | Pont GStreamer testé en boucle RTSP | Changer de bureau sans fuite, image neutre en audio, photo fixe |
| F2 | `cmd/go2tv/go2tv.go` runChromecastCLI | `castprotocol` intégré, contrôle simulé | Lecture directe puis adaptée, pause et reprise |
| F3 | `cmd/go2tv/go2tv.go` run | `soapcalls` et serveur HTTP privé, essai local | Plages HTTP, fin de piste et accès refusé après arrêt |
| F4 | `cmd/go2tv/go2tv.go` airplayConfig | `airplaycast` intégré, contrôle simulé | Reconnexion après appairage |
| Écran, fenêtre, son | `src/app/nd-window.c`, `src/nd-pulseaudio.c` | Portail GTK unique, socket PipeWire privé testé avec doublure | Refuser puis accepter, restaurer le routage initial |
| Fichier | `internal/gui/file_picker_desktop.go` | Sélecteur GTK testé sous Xvfb | Vidéo, audio et photo par protocole, y compris via portail |
| Découverte et choix manuel | `internal/gui/device_discovery.go`, `devices` | Routes à réunir dans `src/nd-meta-provider.c` | Distinguer homonymes et respecter interface et protocole imposés |
| Appairage | `internal/gui/airplay_pairing.go`, `airplaycreds` | Dialogue GTK et libsecret à intégrer | Code erroné, annulation, aucun secret journalisé |
| Annulation et arrêt | `internal/gui/shutdown.go`, `src/nd-sink.c` | Arrêt natif à étendre au moteur | Double arrêt, relance, 30 cycles sans fuite |

## P1 à P3

| Priorité et fonction | Entrée amont | Composant à réaliser ou adapter | Test attendu |
|---|---|---|---|
| P1 Sélection multiple, dossier, file | `internal/gui/media_selection.go`, `internal/gui/actions.go` | File GTK par session, vérifiée sous Xvfb | Ajouter, retirer, réordonner et lire dans l’ordre |
| P1 Pistes et conversion | `internal/gui/audio_tracks.go`, `internal/playback` | Choix par entrée GTK, identifiant GStreamer ou remux FFmpeg, contrôle des deux fréquences synthétiques | Vérifier le changement de piste sur appareil réel et la conversion selon ses codecs |
| P1 Sous-titres | `internal/gui/subtitles.go`, `internal/mkvsubs`, `castsubtitles` | Extraction et adaptation | MKV intégré et SRT/VTT/ASS/SSA externes |
| P1 Photos | `internal/gui/image_autoskip.go` | Minuterie de diaporama | JPEG puis PNG, arrêt pendant transition |
| P1 URL et radio | `httphandlers`, `internal/radiobrowser`, `internal/gui/radio_selection.go` | Relais HTTP(S), recherche et favoris | URL locale de test, station interrompue, retrouver un favori |
| P1 Métadonnées et jaquettes | `metadata`, `internal/mediaartwork`, `internal/radiometadata` | Informations du média actif | Changer de titre avec puis sans illustration |
| P1 Répétition et enchaînement | `internal/gui/actions.go`, `soapcalls` | Boucle, lecture automatique, continuité DLNA | Deux pistes, transition sans interruption si prise en charge |
| P1 Avance, volume, reprise | `internal/gui/seek_restart.go`, `internal/gui/actions.go`, `internal/gui/resume_desktop.go` | Commandes conditionnelles | Saut, volume, sourdine et reprise, motif si refus |
| P2 CLI et entrée standard | `cmd/go2tv/go2tv.go` stdinMedia et processflags | Client du gestionnaire commun | Fin du tube et arrêt depuis GTK |
| P2 Torrent autorisé | `internal/torrentstream`, `torrentstream` | Activation explicite | Aucun pair par défaut, fixture autorisée en réseau isolé |
| P2 Web et bibliothèque | `internal/servermode`, `internal/webui`, `internal/library` | Accès optionnel aux racines choisies | Aucun port par défaut, refuser les chemins hors racine |
| P2 RTMP vers Cast | `rtmp` | Entrée facultative à isoler | Source synthétique locale, fermeture du port |
| P3 Simultanéité et multidiffusion | `internal/managedsession`, `src/nd-manager.c` | Gestion des sessions et partage de source à concevoir | Deux cibles, arrêter la première sans perturber la seconde |
| P3 MPRIS | `internal/mpris`, `internal/gui/mpris_linux.go` | Contrôles D-Bus | Pause sur la bonne session dans un bus isolé |
| P3 Fichiers | `src/app/main.c` | Ouverture GApplication à ajouter | Ouvrir depuis Fichiers avec espaces et Unicode |
| P3 Diagnostic | `internal/gui/diagnostics_desktop.go` | Export expurgé | Vérifier absence de secrets, chemins privés et jetons |
| P3 Paquets secondaires | `meson.build` (GND) | Flatpak et AppImage à qualifier après RPM | Installation isolée, mise à jour et retour arrière |

Cette matrice couvre les priorités du cahier. Les clients mobiles, la fenêtre Fyne et les intégrations propres aux autres systèmes ne sont pas portés. Un inventaire des options restantes du tag et leur validation par appareil restent nécessaires avant toute déclaration de parité.
