# Tests natifs

Meson déclare les tests dans src/meson.build et src/wfd/meson.build. Lancer `meson test -C build --print-errorlogs` après configuration. Les tests client-event couvrent les événements génériques, P2P et MICE. wfd-qos-segment vérifie les segments temporels. public-protocol teste les valeurs du contrat D-Bus, y compris les types factices. Ces tests ne nécessitent aucun téléviseur.
