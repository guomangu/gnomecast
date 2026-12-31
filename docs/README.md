# Documentation de Gnomecast

- [Sources amont](upstream.md) fixe les références utilisées lors du portage.
- [Contrat JSONL](../protocol/v1/README.md) décrit les échanges privés avec le moteur Go.
- [Parité](parity.md) situe chaque fonction et les vérifications attendues.
- [Progression](progress.md) rassemble les commandes exécutées, leurs résultats et les limites de la recette.

À chaque mise à jour des sources, vérifier les chemins avec `git cat-file -e <révision>:<chemin>` dans le dépôt concerné. Documenter séparément essais simulés et mesures sur appareils.

[Recette](validation.csv) sépare les huit parcours matériels des essais SIM. Une cellule vide indique une mesure absente. Ajouter une ligne par essai avec révision, environnement, durée, résultat et preuve sans identifiant sensible.
