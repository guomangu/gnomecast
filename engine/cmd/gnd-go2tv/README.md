# Essai de lecture DLNA

Dans la copie préparée de Go2TV v3.0.0, lancer `go build ./cmd/gnd-go2tv`, puis `./gnd-go2tv --device http://127.0.0.1:9000/description.xml --file /chemin/film.mp4` avec un récepteur simulé sur le port indiqué. Vérifier avec `go list -deps ./cmd/gnd-go2tv` l’absence de Fyne et de refyne.

Seule la boucle locale IPv4 est admise. Le service AVTransport doit partager l’origine de la description. Le moteur appelle SetAVTransportURI puis Play. SIGINT ou SIGTERM ferme le serveur de fichier et demande Stop. Le lecteur peut tester HEAD, GET et les plages d’octets. Aucune découverte, adaptation de format ou détection de fin de piste à ce stade.
