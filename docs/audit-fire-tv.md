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

## Filtrage nftables avant la file OpenSnitch

Dans les chaînes fournies, une sortie IPv4 qui ne bénéficie d’aucune exception et ne porte pas l’adresse source imposée est rejetée avant la file OpenSnitch. Une décision dans l’éditeur ne peut récupérer ce paquet. Le LAN autorisé ne couvre pas nécessairement le groupe P2P. Les requêtes DHCP sortantes vers 67 sont déjà acceptées, tout comme les flux établis. Le mode automatique peut aussi placer le PC du côté serveur DHCP.

Le [manuel nftables](https://netfilter.org/projects/nftables/manpage.html) permet une étoile terminale avec iifname et oifname. Exemple de fragments à intégrer dans les chaînes existantes du gestionnaire de règles, sans remplacer la table. Ne pas charger ce document comme un fichier nft. Aucune règle n’a été installée sur l’hôte.

Dans filter_input, avant le rejet final par défaut, pour le contrôle RTSP et les deux rôles DHCP possibles.

```nft
iifname "p2p-wlo1-*" tcp dport 7236 counter accept
iifname "p2p-wlo1-*" udp sport 67 udp dport 68 counter accept
iifname "p2p-wlo1-*" udp sport 68 udp dport 67 counter accept
```

Dans mangle_output, avant le rejet sur l’adresse source, pour la réponse du serveur DHCP et le flux multimédia. Adapter 1000 au résultat de `id -u` sur le poste.

```nft
oifname "p2p-wlo1-*" udp sport 67 udp dport 68 counter accept
oifname "p2p-wlo1-*" meta skuid 1000 udp dport 1024-65535 counter accept
```

La dernière ligne autorise les programmes de cet utilisateur sur tous les groupes correspondant au préfixe, en contournant la file de sortie pour ces ports. Pour une règle plus étroite, limiter au récepteur et aux ports effectivement négociés une fois connus. Le port RTP initial de 16384 peut changer selon wfd_client_rtp_ports dans src/wfd/wfd-params.c. Une autre chaîne de base peut encore bloquer les paquets. Cette configuration ne traite que le trafic IP après association.

Le 1er janvier 2027, nft 1.1.6 a validé les fragments dans une table de test avec règles de rejet. Dans deux espaces réseau isolés, une paire veth et un UID de test remappé, les compteurs TCP 7236 entrant et UDP 16384 sortant sont passés chacun de 1 à 2 en renommant p2p-wlo1-14 en p2p-wlo1-15. Ils sont restés à 2 après renommage en wlo1 et la sortie a été refusée. Ce test ne couvre ni DHCP réel ni les autres chaînes du poste.

Pour disposer d’un nom stable dans un fichier de configuration nft, déclarer `define miracast = "p2p-wlo1-*"` avant la table, puis utiliser `iifname $miracast` et `oifname $miracast` à la place du motif littéral. Ce symbole du fichier de règles ne renomme pas la carte. La syntaxe a été validée par nft --check. Les deux sens de ports UDP 67 et 68 en entrée ont aussi été vérifiés avec des datagrammes synthétiques sur les deux noms.

## Constat sur la préversion 14 installée

Le 1er janvier 2027, trois activations ont quitté config pour failed avec le motif supplicant-timeout, au bout de 45,725 s, 45,329 s et 45,084 s depuis prepare. Le rapport GTK rejoint le journal NetworkManager. Le nom affiché pour le dernier retour est p2p-wlo1-17. Ce nom identifie une interface apparue pendant la tentative, sans prouver que l’association est terminée. Les dix-neuf annonces Fire TV de la période observée comportaient group_capab=0xab. Aucun motif de rejet du Fire TV n’a été obtenu.

Le choix retenu est NetworkManager standard et le motif stable, sans modification système. Le [manuel nftables](https://netfilter.org/projects/nftables/manpage.html) confirme le joker final pour iifname et oifname. Le [test reproductible](../scripts/check-p2p-nft.sh) utilise deux espaces réseau isolés et les suffixes 17 et 18. Les deux compteurs progressent de 1 à 2 et restent à 2 après renommage en wlo1. Ce test ne lit pas les règles réelles. Le délai avant IP reste indépendant de la correspondance des noms dans ces règles de filtrage IP.

## Contre-essai avec autorisation par motif et par nom

L’utilisateur indique avoir essayé les deux sélections dans nftables sans succès. Une quatrième tentative réelle sous preview14, du 1er janvier 2027 à 00 h 44 min 37 s, a échoué en configuration après 45,499 s avec supplicant-timeout. Les quinze annonces Fire TV relevées entre la fin du troisième essai et ce contrôle indiquent encore group_capab=0xab. Aucun groupe établi ni échec WPS explicite n’apparaît dans les messages accessibles de cette période. L’ordre et les compteurs des règles actives n’ont pas été lus. L’erreur ne justifie pas d’assouplir davantage les règles IP ni de réessayer avec une adresse fixe.

La [fiche de dépannage Amazon](https://digprjsurvey.amazon.com/csad/help/node/GA7K5AML6222YDEW) propose de vérifier la prise en charge de la duplication et le Wi-Fi commun. Si ces vérifications et un redémarrage du Stick ne changent rien, le contrôle le plus discriminant consiste à comparer le même Stick avec un autre émetteur Miracast et ce PC avec une autre cible Miracast. Distinguer les essais Google Cast ou DLNA. Pour un essai de diffusion sur le réseau existant, [AirScreen](https://airscreen.app/) annonce la réception Cast et DLNA. Vérifier sa disponibilité pour le modèle exact avant usage. Aucun test de cette application sur cette clé. Aucun logiciel tiers installé.

## Distinguer un joker d’une étoile littérale

Pour nftables 1.1.6, la sortie brute de `nft list ruleset` distingue `"p2p-wlo1-*"` (préfixe) et `"p2p-wlo1-\*"` (étoile littérale). La transcription par messagerie peut échapper les astérisques. Le [constructeur d’interface OpenSnitch 1.8.0](https://github.com/evilsocket/opensnitch/blob/v1.8.0/daemon/firewall/nftables/exprs/iface.go#L22-L31) supprime le dernier astérisque pour former une comparaison de préfixe. Le comportement effectif dépend des octets réellement transmis. Le test isolé place les règles littérales avant les règles préfixes. Seules les secondes comptent les paquets des interfaces 17 et 18.

Lecture locale des règles, si l’administrateur souhaite confirmer l’échappement sans diffuser le reste de la table.

```sh
sudo nft list table inet opensnitch | awk '/p2p-wlo1-/{print $1, index($0,sprintf("%c%c",92,42)) ? "LITTERAL" : (index($0,sprintf("%c",42)) ? "JOKER" : "NOM EXACT")}'
```

Le contrôle effectué par l’utilisateur sur la table active le 1er janvier 2027 a renvoyé **iifname JOKER** et **oifname JOKER**. Les deux règles utilisent donc le préfixe attendu. L’antislash de la transcription ne figurait pas dans la sortie brute. Cette preuve écarte le problème d’échappement sur cette table. Elle ne vérifie pas les autres chaînes ni les compteurs sur le réseau réel. Ne pas élargir ces autorisations pour un supplicant-timeout.

## FastCast sur Fire TV le 1er janvier 2027

**Choisir FastCast en DLNA** pour tester le partage. Ouvrir FastCast, actualiser la liste après chaque redémarrage et vérifier le protocole. Le port peut changer. Le récepteur DLNA AirScreen présent sur la même adresse est un autre service.

Le moteur installé de la preview14 a envoyé une mire MP4 H.264 muette de huit secondes puis un direct MPEG-TS issu de PipeWire isolé avec une balle animée, en mode fenêtre sans son. Le moteur a observé la demande du flux puis son envoi et l’état de lecture. L’utilisateur a confirmé les deux images animées sur le Fire Stick. Une vraie fenêtre du portail, l’audio et une session longue restent à vérifier sur ce récepteur.

[FastCast](https://fastcast.cn/) annonce AirPlay. Sur cet exemplaire, les connexions TCP au port vidéo annoncé ont abouti avant et après réouverture. Les lectures HTTP de métadonnées sont restées sans réponse. Le port audio a répondu à OPTIONS. Deux essais de la mire HLS via POST /play (texte puis plist binaire) ont expiré après huit secondes sans réponse ni récupération observée. Ces mesures ne permettent pas de conclure à un défaut matériel ou à une panne de tout le réseau. Elles ne valident ni la duplication AirPlay native ni Google Cast. Le blocage Wi-Fi Direct décrit plus haut est indépendant du trajet DLNA sur le réseau local.
