# Sources de référence du 31 décembre 2026

Les chemins ci-dessous correspondent aux objets Git de [upstream.lock](../upstream.lock). Vérifier les empreintes à chaque changement de révision et reprendre les essais des huit parcours.

## GNOME Network Displays

Le poste de contrôle fournit localement `gnome-network-displays-0.97.0-3.fc44.x86_64` selon `rpm -q gnome-network-displays`. La base retenue est [0.99.0-37-g2b26c90](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/meson.build), soit 37 commits après le tag 0.99.0. Vérifier séparément le paquet Fedora 45 dans l’environnement de recette.

- [Configuration](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/meson_options.txt) et [cibles](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/meson.build). Meson ≥ 0.59.0, GIO ≥ 2.50, GTK ≥ 4.13, libadwaita ≥ 1.6, libportal-gtk4 ≥ 0.7, libnm ≥ 1.15 et libpulse-mainloop-glib. L’application et le démon sont activés par défaut. Tester Avahi puis `-Dsystemd_resolved=true` avec libsystemd ≥ 259.
- [Miracast](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/wfd/meson.build) utilise GStreamer vidéo, RTSP et serveur RTSP ≥ 1.14. [Chromecast](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/cc/meson.build) ajoute libprotobuf-c ≥ 1.0, JSON-GLib ≥ 1.0 et libsoup ≥ 3.0.
- La [fenêtre](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/app/nd-window.c) pilote [NdSink](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/nd-sink.h). Les [signaux](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/nd-sink.c) `create-source` et `create-audio-source` fournissent les éléments multimédias. Conserver les valeurs publiques du [contrat D-Bus](https://github.com/GNOME/gnome-network-displays/blob/2b26c9093e8a58e71bce024ca9f98ece5c81bea1/src/org.gnome.NetworkDisplays.Manager.xml) lors de toute modification interne.

## Go2TV v3.0.0

Le [module](https://github.com/alexballas/go2tv/blob/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc/go.mod) `go2tv.app/go2tv/v3` demande Go 1.27.5 et fixe `go2tv.app/screencast` à `v0.0.0-20261220125559-a6d8f21af3bf`. Consulter les [fonctions annoncées](https://github.com/alexballas/go2tv/blob/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc/README.md) et les [cibles amont](https://github.com/alexballas/go2tv/blob/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc/Makefile) pour reproduire la version d’origine.

La [commande](https://github.com/alexballas/go2tv/blob/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc/cmd/go2tv/go2tv.go) importe directement `internal/gui`, le serveur et la gestion des torrents. Placer le moteur privé dans le même module pour réutiliser `internal/playback` et `internal/devicelist`. Extraire la logique de [capture](https://github.com/alexballas/go2tv/blob/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc/internal/gui/airplay_screencast.go) et vérifier les [gestionnaires HTTP](https://github.com/alexballas/go2tv/blob/d0fcfc5cf8a4f8c30806a7ec9cc695b794f030bc/httphandlers/httphandlers.go) indépendamment. Après intégration, contrôler avec `go list -deps ./cmd/gnd-go2tv` que ni `internal/gui` ni `github.com/alexballas/refyne/v2` ni Fyne ne sont liés.

Le 31 décembre 2026, `dnf repoquery --latest-limit=1 gnome-network-displays` dans Fedora 45 renvoie 0.99.0-3.fc45.x86_64. La base Git est postérieure au tag 0.99.0. La compilation isolée utilise Meson 1.12.1 et GCC 16.2.1.

## Contrôle Miracast sous Fedora 44

Vérifié le 31 décembre 2026 avec NetworkManager 1.56.1, wpa_supplicant 2.12.1 et firewalld 2.4.4. La méthode [getZones de firewalld](https://firewalld.org/documentation/man-pages/firewalld.dbus.html) énumère les zones d’exécution. Dans cette installation, elle utilise la permission info alors que getZoneSettings exige config.info. La politique locale demande une authentification pour cette seconde opération. Une liste ne permet pas de conclure que les ports sont accessibles.

[NetworkManager 1.56.1](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/devices/wifi/nm-device-wifi-p2p.c#L417-L425) utilise la méthode WPS par bouton et accorde 45 secondes à la négociation. La [connexion au supplicant](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/supplicant/nm-supplicant-interface.c#L2717-L2734) ne demande pas explicitement de rejoindre un groupe existant. Cette observation ne permet pas de conclure à une incompatibilité du récepteur. Voir les [propriétés Wi-Fi P2P](https://networkmanager.dev/docs/api/latest/settings-wifi-p2p.html).

### Limite de la négociation de groupe

Le 31 décembre 2026, une clé Fire TV observée annonce le bit de propriétaire de groupe dans ses capacités Wi-Fi Direct. La documentation [D-Bus de wpa_supplicant](https://w1.fi/wpa_supplicant/devel/dbus.html) distingue joindre un groupe existant et négocier sa création. Dans [NetworkManager 1.56.1](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/supplicant/nm-supplicant-interface.c#L2727-L2734), la commande de connexion transmet join=false. La propriété Flags du [pair NetworkManager](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/devices/wifi/nm-wifi-p2p-peer.c#L594-L614) ne fournit pas ce diagnostic. Ces observations ne démontrent pas l’origine du délai. Le projet conserve NetworkManager comme unique gestionnaire de la connexion Wi-Fi Direct. Aucun accès privilégié au supplicant.
