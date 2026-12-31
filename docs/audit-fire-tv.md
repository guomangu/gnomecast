# Fire TV Stick et Wi-Fi Direct — audit du 1er janvier 2027

## Conclusion

La préversion 13 voit le Fire TV et lance la connexion. La négociation Wi-Fi Direct reste en configuration. Aucun passage à la phase IP, donc aucune session RTSP ni vidéo à diagnostiquer sur ces tentatives. L’absence d’adresse est attendue à ce stade. La cause radio précise reste ouverte.

## Essais observés sur le poste

Ultramarine 44, noyau 7.3.11-200.fc44, Intel Alder Lake-P avec iwlwifi, NetworkManager 1.56.1-3 et wpa_supplicant 2.12.1-1. Horaires locaux. La correspondance entre le pair découvert et la cible activée a été contrôlée sans conserver son adresse.

| Début de configuration | Durée | Dernière transition avant déconnexion |
|---|---:|---|
| 00 h 10 min 05 s | 41,410 s | config → deactivating |
| 00 h 11 min 56 s | 36,940 s | config → deactivating |
| 00 h 12 min 40 s | 44,983 s | config → deactivating |
| 00 h 13 min 45 s | 44,999 s | config → deactivating |

Les quatre activations sont acceptées. Les journaux indiquent user-requested, qui peut résulter d’un appel logiciel. Le processus de Gnomecast a demandé la désactivation lors du troisième essai. Aucune preuve que les deux premiers arrêts soient dus à la minuterie. Le client P2P du quatrième essai est DOWN et iw indique Not connected. Le message de réinitialisation du forwarding IPv4 intervient après la déconnexion.

## Hypothèses classées et tests discriminants

1. **Groupe déjà actif.** Les annonces du pair indiquent group_capab=0xab. Après les essais, le cache du noyau contient un réseau DIRECT du Fire TV avec le même BSSID que le pair, réponse WPS de type point d’accès, canal 11, signal −54 dBm. Le Wi-Fi principal est sur le même canal. Le [code de NetworkManager 1.56.1](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/supplicant/nm-supplicant-interface.c#L2717-L2734) transmet join=false. Le [contrat D-Bus](https://w1.fi/wpa_supplicant/devel/dbus.html) distingue négociation et rattachement. Le cache après essai ne prouve ni le rôle à chaque instant ni un refus explicite. Une correction durable à évaluer dans NetworkManager consiste à détecter un groupe actif du pair et à tester le rattachement dans ce seul cas. Le [profil public](https://networkmanager.dev/docs/api/latest/settings-wifi-p2p.html) ne fournit pas ce sélecteur. Aucun contournement direct du supplicant.
2. **Délais concurrents confirmés.** Dans la préversion 13, nd-window.c démarre une garde de 45 s. NetworkManager peut consacrer [10 s à la recherche puis 45 s à la connexion par bouton WPS](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/devices/wifi/nm-device-wifi-p2p.c#L345-L425). La garde locale peut masquer SUPPLICANT_TIMEOUT. Donner la priorité au motif NetworkManager et borner chaque phase indépendamment. Cette correction augmente la qualité du diagnostic. Elle ne change pas join.
3. **Ressources du poste.** À 00 h 11 min 08 s, entre deux essais, la recherche d’une allocation pour iwlwifi pendant remain_on_channel a déclenché le mécanisme de manque de mémoire du noyau. Un autre processus a été arrêté. Aucun événement semblable pendant les deux délais suivants. Refaire un essai sans compilation concomitante. Le pilote annonce la coexistence Wi-Fi et P2P sur deux canaux au maximum.
4. **Filtrage et IP.** Gnomecast demande la zone P2P-WiFi-Display et interdit la route par défaut. Le fichier installé par gnome-network-displays contient DHCP, DNS et TCP 7236. [NetworkManager transmet la zone à firewalld](https://firewalld.org/documentation/zone/connections-interfaces-and-sources.html). L’état des règles réelles et d’OpenSnitch après association reste à tester. [En mode automatique](https://github.com/NetworkManager/NetworkManager/blob/1.56.1/src/core/devices/wifi/nm-device-wifi-p2p.c#L584-L603), NetworkManager adapte l’adressage au rôle de groupe. Réserver la saisie manuelle au cas où le préfixe et une adresse libre réservée au PC sont connus. Ne pas déduire le sous-réseau de celui de la Freebox.

## Recette suivante

Faire un seul essai depuis l’écran Duplication fraîchement ouvert, sans fermer Gnomecast jusqu’au message final. Comparer le rôle annoncé, la raison NetworkManager et la première phase atteinte. Si possible, comparer le même PC sur un second récepteur Miracast et le même Stick avec un émetteur Miracast déjà fonctionnel. Une détection via une autre technologie ne valide pas Miracast. Ne vérifier DHCP et adressage qu’à partir de ip-config, puis le port RTSP 7236 après activation. Aucun changement de pare-feu, aucun privilège supplémentaire et aucune capture de contenu pendant cet audit.

## Règle de sortie OpenSnitch 1.8.0 pour ce poste

Le [service Wi-Fi génère le nom de groupe](https://android.googlesource.com/platform/external/wpa_supplicant_8/+/master/wpa_supplicant/p2p_supplicant.c#2243) avec un compteur. Le champ [connection.interface-name](https://networkmanager.dev/docs/api/latest/settings-connection.html) lie un profil à une interface. Il ne permet pas d’imposer le nom de cette interface de groupe. La zone firewalld reste stable.

Dans l’éditeur OpenSnitch, combiner dans une même règle de sortie le chemin de processus exact `/usr/bin/gnomecast` et le champ Interface réseau `^p2p-wlo1-[0-9]+$`. Le nom de l’interface Wi-Fi principale doit être adapté sur un autre poste. L’éditeur installé reconnaît automatiquement le motif. Sa branche de conversion a été exécutée en isolation. Elle produit le type regexp et l’opérande iface.out. Le [service 1.8.0](https://github.com/evilsocket/opensnitch/blob/v1.8.0/daemon/rule/operator.go#L376-L384) récupère le nom de sortie par son index. Voir aussi les [règles OpenSnitch](https://github.com/evilsocket/opensnitch/wiki/Rules).

Exemple de conditions combinées, sans activation automatique ni changement des priorités existantes.

```json
{
  "type": "list",
  "operand": "list",
  "list": [
    {"type": "simple", "operand": "process.path", "data": "/usr/bin/gnomecast", "sensitive": true},
    {"type": "regexp", "operand": "iface.out", "data": "^p2p-wlo1-[0-9]+$", "sensitive": true}
  ]
}
```

Ce motif englobe les groupes P2P de cette carte. Le chemin du programme limite la portée. Une autorisation de sortie ne valide ni le trafic entrant ni les flux d’autres processus. Vérifier les refus réels avant de modifier les règles. Aucun test sur le filtrage en production.
