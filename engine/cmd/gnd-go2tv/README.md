# Essai de lecture DLNA

Dans la copie préparée de Go2TV v3.0.0, lancer `go build ./cmd/gnd-go2tv`, puis `./gnd-go2tv --device http://127.0.0.1:9000/description.xml --file /chemin/film.mp4` avec un récepteur simulé sur le port indiqué. Vérifier avec `go list -deps ./cmd/gnd-go2tv` l’absence de Fyne et de refyne.

Seule la boucle locale IPv4 est admise. Le service AVTransport doit partager l’origine de la description. Le moteur appelle SetAVTransportURI puis Play. SIGINT ou SIGTERM ferme le serveur de fichier et demande Stop. Le lecteur peut tester HEAD, GET et les plages d’octets. Aucune découverte, adaptation de format ou détection de fin de piste à ce stade.

## Mode privé

`--ipc` utilise JSONL v1 sur les flux standard. Après `hello`, une session accepte un fichier local absolu et une route DLNA sur 127.0.0.1 (interface vide ou `lo`). La réponse à `start` précède `connecting`. Seul un GetTransportInfo indiquant PLAYING confirme `playing`. Utiliser la session et sa génération pour `status`, `cancel` ou `stop`, puis attendre `ended` avant de réutiliser le processus. EOF arrête la session. La découverte et l’appairage renvoient UNAVAILABLE.

La file admet huit commandes. Au-delà de 256 Kio, une ligne peut interrompre la lecture du flux. Vérifier avec `go test -race ./cmd/gnd-go2tv` depuis le module préparé.
