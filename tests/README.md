# Tests natifs

Meson déclare les tests dans src/meson.build et src/wfd/meson.build. Lancer `meson test -C build --print-errorlogs` après configuration. Les tests client-event couvrent les événements génériques, P2P et MICE. wfd-qos-segment vérifie les segments temporels. public-protocol teste les valeurs du contrat D-Bus, y compris les types factices. Ces tests ne nécessitent aucun téléviseur.

`meson test -C build wfd-pattern --print-errorlogs` sollicite les signaux du récepteur factice et vérifie deux cycles avec vidéo 640×360 à 30 images/s et audio stéréo 48 kHz à faible volume vers fakesink. Nécessite les plugins GStreamer de base. Ce contrôle ne couvre ni RTSP, ni les encodeurs, ni le rendu sur téléviseur.

Avec le [moteur préparé](../scripts/README.md), lancer `python3 tests/test-dlna.py /chemin/gnd-go2tv`. Le lecteur simulé sur boucle locale vérifie les commandes SOAP, HEAD, une plage HTTP, SIGTERM et la fermeture du serveur. Il ne décode pas le média.

Le test DLNA vérifie aussi le corps entier, les plages hors limites (416), les chemins et requêtes non autorisés (404) et le refus de POST (405).

`meson test -C build cast-session --print-errorlogs` utilise un NdSink factice pour distinguer la cible sélectionnée du transport effectif, émettre la première demande de source et contrôler les générations après interruption et relance. La politique X11 est testée avec des erreurs synthétiques. La boîte de dialogue du portail et le routage du son exigent une session graphique distincte.

Le test pulse-offline force un socket absent et vérifie deux initialisations et libérations, sans modifier le serveur utilisateur.

`meson test -C build go-client --print-errorlogs` lance fake-go.py en sous-processus. Il vérifie notamment la négociation, l’annulation, les files bornées, le délai de réponse et les ruptures du flux. Python 3 est nécessaire. Le scénario DLNA utilise aussi le moteur Go en mode privé et les [exemples JSONL](../protocol/v1/README.md). Il exige une confirmation GetTransportInfo avant l’événement playing et vérifie les arrêts sur EOF, stop et cancel. Un ordre d’arrêt d’une génération obsolète doit être refusé, un arrêt répété doit réussir.

Lorsque go2tv_module est renseigné, go-client-real relie le client GLib au binaire Go construit par Meson. Il vérifie hello, status au repos et la fermeture.
