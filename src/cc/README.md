# Google Cast natif

cc-ctrl.c pilote le canal Cast et cc-http-server.c le service média de cc-media-factory.c. Préserver les fichiers protobuf générés. Construire avec Meson et vérifier sur récepteur la connexion, la lecture et la fermeture HTTP.

Le port du diagnostic est lu sur un socket ouvert. Les sinks libèrent leur référence au serveur lors de l’arrêt. Le serveur déconnecte alors ses écouteurs Soup. Vérifier fermeture et réouverture sans réutiliser un ancien port dans l’interface.
