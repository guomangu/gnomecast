# Documentation de Gnomecast

La section preview42 de l’audit précise les capacités HAP, les formats audio, les tests hors réseau et la recette physique.

- [Récepteur et relais](audit-receiver-protocols.md) couvre les protocoles entrants, la reproduction VLC et les essais sur téléviseurs.

- [Audit Fire TV](audit-fire-tv.md) distingue association Wi-Fi Direct, adressage et filtrage.
- [Manuel français](manuel.md) explique le partage de fenêtre, les contrôles et les diagnostics.
- [Architecture](architecture.md) décrit les processus, les sources et le cycle des sessions.
- [Sources amont](upstream.md) fixe les références utilisées lors du portage.
- [Contrat JSONL](../protocol/v1/README.md) décrit les échanges privés avec le moteur Go.
- [Parité](parity.md) situe chaque fonction et les vérifications attendues.
- [Progression](progress.md) rassemble les commandes exécutées, leurs résultats et les limites de la recette.

À chaque mise à jour des sources, vérifier les chemins avec `git cat-file -e <révision>:<chemin>` dans le dépôt concerné. Documenter séparément essais simulés et mesures sur appareils.

[Recette](validation.csv) sépare les huit parcours matériels des essais SIM. Une cellule vide indique une mesure absente. Ajouter une ligne par essai avec révision, environnement, durée, résultat et preuve sans identifiant sensible.

[Encodage synthétique](encoders.csv) contient les mesures de `scripts/check-encoders.py` et de sa variante `--uhd` sur Ultramarine 44, FFmpeg 8.1.4 et GStreamer 1.28.10. Temps écoulé et CPU en secondes, pic de mémoire résidente en Mio et taille du flux en octets. Chaque ligne inclut le démarrage de l’encodeur et la conversion BGRA, exclut la génération et la vérification par décodage. Les préréglages diffèrent. Les tests courts ne mesurent ni la qualité équivalente ni la cadence soutenue.
