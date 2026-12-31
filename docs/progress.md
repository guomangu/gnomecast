# État de la qualification

## Bases amont

Le dépôt dérive de GND 2b26c90. Le tag v3.0.0 de Go2TV est vérifié séparément. Voir [sources](upstream.md) et [écarts fonctionnels](parity.md).
La préparation Fedora 45 utilise [Podman](../build-aux/README.md) et la [matrice Meson](../scripts/README.md) sur une extraction de `git archive 2b26c90` puis sur main. Construction de l’image en cours. Aucun résultat matériel.

## Contrat public

Le commit 378e3f2 convertit les protocoles internes 3, 4 et 5 vers les identifiants publics 1, 2 et 3. Les types factices et inconnus donnent 0. Test Meson public-protocol en attente de compilation. Le code initial demande une capture au démarrage et autorise un repli X11 sur erreur du portail. Déplacer cette demande après sélection de la cible au lot 2.
