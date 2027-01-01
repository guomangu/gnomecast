# Diffuser avec Gnomecast

Les parcours de diffusion historiques concernent la préversion 15. La réception AirPlay ci-dessous concerne le code de preview42, encore en validation. Pour installer ou retirer le RPM, voir [le guide Fedora](../packaging/README.md). Fermez la fenêtre de l’ancienne version avant la mise à jour puis relancez **Gnomecast**. Évitez Google Cast natif dans les préversions 5 et 7 en raison des [limites du serveur multimédia](progress.md).

## Recevoir AirPlay sur le PC

Activez le récepteur AirPlay sur un réseau de confiance. Si un code est demandé, utilisez celui affiché pendant deux minutes dans la zone de connexion de Gnomecast. Certains émetteurs utilisent le mode temporaire sans code à saisir. L’arrêt du récepteur efface les appairages en mémoire.

Pour un premier essai, envoyez une URL vidéo accessible ou du son stéréo. Vérifiez l’aperçu, puis cochez les appareils de sortie. Chaque ligne permet de choisir les pistes pour le prochain relais. Le mode automatique reprend le choix général. Le panneau de diagnostic distingue les demandes de lecture et les erreurs. Les contenus protégés et certains modes de diffusion Apple restent incompatibles. Voir les [limites de la réception](audit-receiver-protocols.md).

## Partager une application, un écran ou le bureau

1. Préparez le téléviseur. Pour un premier essai, ouvrez une fenêtre contenant uniquement une mire ou un contenu que vous voulez partager.
2. Dans **Gnomecast**, choisissez **Bureau**. Laissez **Toutes les interfaces**, effacez le champ de recherche et actualisez la liste. Repérez le nom et le protocole.
3. Le **Son système** est activé par défaut. Décochez-le avant de choisir le récepteur pour partager uniquement l’image. Si le récepteur exige une piste audio, Gnomecast peut fournir du silence. Choisissez le récepteur. Lorsque GNOME demande quoi partager, ouvrez l’onglet **Fenêtres** puis sélectionnez une fenêtre pour montrer uniquement cette fenêtre, ou **un écran** pour inclure les changements de fenêtre sur cet écran. Le portail détermine les choix disponibles. Une fenêtre ne couvre pas automatiquement toutes celles de l’application.
4. Confirmez dans GNOME. Pour une fenêtre, choisissez **Remplir l’écran** pour recadrer au centre en 16/9, ou **Afficher en entier** pour conserver tous les menus. Le recadrage peut couper les bords. Les bandes intégrées à une vidéo peuvent subsister. Vérifiez sur le téléviseur l’image, le mouvement et le son. Le partage d’une fenêtre ne limite pas le son à cette application. Le son système peut inclure d’autres programmes. Fermez les sources sonores privées.
5. Pour terminer, utilisez la commande d’arrêt dans Gnomecast ou révoquez le partage depuis GNOME. Vérifiez que l’indicateur de partage disparaît.

Avant de choisir un récepteur, laissez **Économie · 720p** décoché pour la qualité automatique. Cochez-le si le PC ralentit pendant le partage. Le réglage concerne les écrans et les fenêtres, y compris les écrans virtuels. Il ne réduit pas la qualité des fichiers. Miracast choisit un format progressif annoncé par le récepteur et peut dépasser 720p si nécessaire. Un lecteur HLS peut conserver plusieurs secondes de retard. Pour changer le réglage, arrêtez la diffusion et relancez-la.

**Encodage.** Dans Bureau, cochez **Encodage logiciel** avant de démarrer si vous soupçonnez un problème d’accélération vidéo. Ce choix évite les essais matériels et peut augmenter la charge du processeur. Laissez la case décochée pour la sélection automatique. Le choix concerne les écrans et les fenêtres. Il ne modifie pas l’appairage Wi-Fi Direct.

En mode **Fenêtres**, Gnomecast conserve la dernière image visible si le portail transmet un noir uniforme pendant moins de 120 ms, à cadrage constant. Une coupure volontaire au noir très brève peut donc disparaître. Un noir prolongé reste visible. Le partage d’écran entier ne reçoit pas ce traitement.

Pour vérifier le changement de bureau, partagez une fenêtre animée, passez directement au bureau voisin puis revenez. Refaites le trajet par la vue d’ensemble GNOME. Comparez les deux trajets avec le même cadrage. Le passage par la vue d’ensemble peut éviter le clignotement.

Si le téléviseur devient noir au changement de bureau, revenez sur la fenêtre partagée. Appuyez sur **Alt + Espace** et cochez **Toujours sur l’espace de travail visible**. Gardez la fenêtre ouverte, même derrière une autre. Vérifiez que la vidéo continue sur le téléviseur. Cette option rend la fenêtre présente sur chaque bureau du PC. Décochez-la pour annuler ce comportement. La diffusion dépend des images que GNOME continue à produire.

Le portail ne propose pas de verrouiller la diffusion sur un espace de travail GNOME numéroté. Si vous partagez un écran, changer d’espace modifie ce que voit le téléviseur. Un nouvel écran virtuel, si GNOME le propose, est une surface supplémentaire.

Après un refus, choisissez à nouveau le récepteur si vous souhaitez partager. Pendant une connexion, **Annuler** met fin à la tentative. Une cible audio seule ne peut pas recevoir le bureau.

## Essayer les récepteurs

**FastCast sur Fire TV Stick.** Si le délai de connexion expire pendant le partage du bureau en direct avec AirPlay, ouvrez **FastCast** sur la clé, actualisez la liste dans Gnomecast puis sélectionnez le même récepteur en **DLNA** si cette option apparaît. Gnomecast ne change pas automatiquement de protocole. Sur la clé testée, l’utilisateur a confirmé la lecture d’un fichier MP4 et la diffusion du bureau en direct sans son via DLNA.

**Fire TV Stick.** Si la clé propose la duplication d’écran, ouvrez ce mode et restez sur l’écran d’attente. Cherchez la ligne **Miracast · P2P**. Gardez le Wi-Fi activé sur le PC même si la connexion Internet passe par Ethernet. Ce parcours emploie Wi-Fi Direct. Les réglages multicast du réseau local ne suffisent pas à le tester.

Gnomecast confie la connexion Wi-Fi Direct à NetworkManager. Il ne commande pas directement le service Wi-Fi. Pour vérifier le pare-feu, Gnomecast lit uniquement les noms des zones disponibles. Cette opération ne modifie aucune règle. Attendez la fin de la tentative, même si le téléviseur ne réagit pas immédiatement. En cas de blocage, notez la dernière étape affichée et le temps écoulé. Si le Fire Stick reste en attente, quittez le mode duplication, rouvrez-le, actualisez la liste puis lancez une seule tentative. Une demande du système peut apparaître selon la politique du poste. Gnomecast ne demande jamais de saisir le mot de passe administrateur dans sa fenêtre.

Les limites de Gnomecast sont de 75 s pour trouver le pair et négocier, 60 s pour obtenir une adresse puis 15 s pour RTSP. NetworkManager peut interrompre une étape plus tôt. Voir aussi [l’audit Fire TV](audit-fire-tv.md).

Après un échec, sélectionnez le compte rendu **Miracast** qui reste visible au retour à la liste. Copiez-le avant le prochain essai. Si la dernière étape est **Appairage Wi-Fi Direct**, le lien radio reste à établir. Changer de qualité vidéo ne corrige pas cette étape. Si la dernière étape mentionne RTSP, la connexion réseau a progressé jusqu’au démarrage du lecteur.

**Interface du groupe Wi-Fi Direct.** Pendant la connexion ou la diffusion, sélectionnez le texte dans les détails Miracast pour le copier. Après un échec, le compte rendu garde ces informations jusqu’au prochain essai.

- Le **groupe Wi-Fi Direct** désigne l’interface observée pendant la tentative. Par exemple, `p2p-wlo1-3` peut devenir `p2p-wlo1-4` la fois suivante. Si le nom reste indéterminé ou ambigu, aucune interface précise n’a pu être attribuée. Le périphérique de contrôle `p2p-dev-wlo1` ne transporte pas le flux.
- Le **motif nftables** désigne les groupes possibles sur cette carte. Par exemple, `p2p-wlo1-*` couvre tous les groupes de `wlo1`, y compris ceux d’autres récepteurs. Il reste le même quand le numéro change. Sa présence ne confirme ni la création d’un groupe ni le démarrage du flux.

NetworkManager et le service Wi-Fi déterminent le nom. Gnomecast ne renomme aucune interface et ne crée aucune règle. Voir [la portée du motif nftables](audit-fire-tv.md#filtrage-nftables-avant-la-file-opensnitch).

**IPv4 fixe pour Miracast.** Laissez la configuration automatique si vous ne connaissez pas le sous-réseau du groupe Wi-Fi Direct. Une adresse fixe intervient après l’appairage et ne corrige pas une négociation radio bloquée.

Pour le Bureau ou les Fichiers, activez le réglage avancé IPv4 avant de sélectionner le récepteur Wi-Fi Direct. Saisissez l’adresse du **PC** au format `adresse/préfixe`. Elle doit être libre et appartenir au même sous-réseau que le récepteur. Gnomecast accepte les sous-réseaux inclus dans `10.0.0.0/8`, `172.16.0.0/12` ou `192.168.0.0/16`, jusqu’à /30. Les adresses de réseau et de diffusion sont exclues.

Choisissez le mode automatique dans le dialogue pour laisser NetworkManager attribuer l’adresse. Le réglage manuel ne crée aucune passerelle, aucun DNS et aucune route par défaut. Le système choisit le nom de l’interface. Le profil est temporaire.

**Direct avec une application de réception.** Si le lecteur refuse la commande ou ne répond pas, vérifiez que son mode de réception vidéo est actif. Un test HEAD ou le téléchargement de la seule liste HLS indique que le lecteur a bien contacté le PC. Essayez alors un autre protocole compatible avec le direct. Si une demande de média est acceptée sans envoi, vérifiez l’encodeur. Une absence de requête ne suffit pas pour conclure à un blocage du pare-feu.

**Freebox Révolution.** Allumez le Player et vérifiez les fonctions de réception activées. Cherchez une cible vidéo DLNA ou AirPlay. Une Freebox proposant un partage de fichiers ou une sortie audio seule ne démontre pas la réception vidéo. Si un fichier court fonctionne et que le bureau reste noir, le lecteur peut refuser le direct MPEG-TS ou HLS. Relevez la dernière étape affichée avant de changer de protocole.

**Google Cast.** Sur une ligne regroupée, le clic sur la ligne choisit le moteur GND. Le bouton **Go2TV** choisit HLS, avec un retard possible de plusieurs secondes. Pour changer de moteur, terminez la tentative, puis faites un nouveau choix. Le serveur natif de la préversion 15 requiert une interface IPv4 locale identifiable. Actualisez la liste si votre réseau a changé.

**AirPlay.** La préversion 15 prend en charge les récepteurs vidéo AirPlay 1 annonçant HLS sans protection. Les appareils protégés de cette génération restent incompatibles. Pour AirPlay 2, entrez dans Gnomecast le code à quatre chiffres affiché sur le récepteur si demandé. Utilisez la commande d’oubli des appairages quand la lecture est arrêtée. Les données d’appairage restent en mémoire et peuvent être redemandées à la session suivante.

## Lire un fichier sans montrer le bureau

Cliquez sur le bouton de sélection de fichier, ouvrez une courte vidéo MP4 H.264/AAC locale et choisissez le lecteur. GNOME ne doit pas demander le partage d’écran. Changez de fenêtre sur le PC pour vérifier que seule la vidéo est visible. Pour Miracast, vous pouvez aussi régler la durée des photos, mettre en pause puis reprendre. Pour DLNA, Cast et AirPlay, attendez la confirmation du lecteur après **Pause** ou **Reprendre**. En cas de refus, la file est conservée. Avec un fichier audio seul, l’image Miracast reste noire. Cast et AirPlay peuvent nécessiter une copie convertie temporaire et de l’espace libre. Pour revenir à une capture du bureau, sélectionnez explicitement **Bureau**.

**Avancer ou reculer dans un fichier.** Sur DLNA, Google Cast et AirPlay, déplacez le curseur si le lecteur indique une durée et permet le déplacement. Attendez la confirmation du lecteur. En pause, le fichier reste en pause. Certains appareils arrondissent à la seconde. Si le lecteur refuse, la barre revient à la dernière position connue. Vous pouvez toujours arrêter la diffusion. Sur Miracast, la même barre déplace la lecture locale sans rouvrir la connexion. En pause, la nouvelle image reste fixe et le son est silencieux. Le curseur est désactivé pour les photos, les sources de durée inconnue ou non positionnables et les sous-titres externes incrustés par le lecteur Miracast. Le partage du bureau ne possède pas de barre de lecture.

**Volume du récepteur.** Pendant la lecture d’un fichier sur Google Cast ou DLNA, le curseur indique le niveau mesuré sur le récepteur. Le réglage peut concerner l’ensemble du téléviseur. Le bouton de sourdine agit séparément. L’ouverture et la reprise ne changent pas le volume. Si une commande reste grisée, utilisez la télécommande du récepteur. AirPlay ne fournit pas ici de confirmation fiable du niveau. Ces commandes ne règlent ni le son du PC ni le partage du bureau ou la diffusion Miracast native.

## Interpréter les diagnostics

| Symptôme | Vérification utile |
|---|---|
| Aucun appareil | Vérifiez le filtre, l’interface, le mode de réception et l’isolation éventuelle du Wi-Fi invité. |
| Recherche bloquée ou partielle | Ouvrez **Diagnostic réseau**. Relevez l’interface, la sonde et le code. EPERM et EACCES indiquent un refus local. Ils n’identifient pas le logiciel responsable. |
| Le portail Wayland n’apparaît pas | Vérifiez que vous êtes en mode Bureau, que la cible prend la vidéo et que la session GNOME dispose du portail et de PipeWire. |
| Attente de la requête du lecteur | La commande est partie. Vérifiez que le lecteur peut joindre l’adresse de la carte choisie et le port de session affiché. |
| Données envoyées, écran noir | Relevez le protocole et le moteur. Vérifiez si le lecteur accepte ce format en direct. L’envoi ne prouve pas le décodage. |
| Vidéo sans son | Vérifiez la sortie audio système active, le volume du récepteur et les éventuels codecs manquants. |

Pour OpenSnitch, vérifiez les destinations **UDP sortantes** du moteur `/usr/libexec/gnomecast/gnd-go2tv` sur le réseau de confiance. mDNS utilise `224.0.0.251:5353` et SSDP utilise `239.255.255.250:1900`. Avahi utilise aussi mDNS. Les connexions de contrôle et le retour du lecteur vers le port multimédia sont distincts. Ne désactivez pas le pare-feu ou le VPN. Le diagnostic ne change aucune règle. Les flux locaux peuvent circuler en clair.

Pour signaler un échec, indiquez la version du RPM, le modèle du récepteur, le moteur, le protocole, la source choisie et la dernière étape observée. Ne communiquez ni code d’appairage, ni URL de média, ni fichier personnel.
