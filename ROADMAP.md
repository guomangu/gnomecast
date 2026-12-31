# Roadmap — gnomecast

_Dernière mise à jour : 2026-12-31T21:01:07+01:00_

Cette page contient uniquement les objectifs ouverts. L'historique détaillé se consulte dans Git.

- [ ] **Lot 0 — Bases amont** (`IN_PROGRESS` — 2026-12-31T21:01:07+01:00)
  - Archives validées, 5 paquets Go réussis. Matrice Fedora et suite Go complète en cours.
- [ ] **Lot 1 — Après 0, deux prototypes indépendants. Injecter une mire WFD et démarrer un fichier DLNA depuis un petit binaire Go sans Fyne** (`IN_PROGRESS` — 2026-12-31T21:01:07+01:00)
  - Prototypes isolés pendant la compilation de référence, sans validation matérielle.
- [ ] **Lot 2 — Extraire NdCastSession et NdSourceSpec. Garder l’interface actuelle pendant ce refactoring** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - B1 et B2 sans régression, annulation et deuxième lancement testés
- [ ] **Lot 3 — Ajouter option Meson, intégration du module Go, protocole privé et faux auxiliaire** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - hello, arrêt, crash et mauvaise version testés, application utilisable sans auxiliaire
- [ ] **Lot 4 — Unifier découverte et sélection de route. Brancher la liste GTK et les capacités** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - appareils homonymes séparés, doublons Cast regroupés, interface imposée respectée
- [ ] **Lot 5 — Brancher F3 puis F2 et F4. Intégrer HTTP, appairage et gestion des secrets** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - média joué jusqu’au bout, arrêt, nouvelle lecture et erreurs remontées
- [ ] **Lot 6 — Finaliser F1 à partir du prototype et du lot 2** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - film autonome, aucune capture du bureau, pause et fin de piste propres
- [ ] **Lot 7 — Extraire Cast Desktop pour B3 et B4 puis secours B2** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - un seul portail, audio validé, refus respecté, retard mesuré
- [ ] **Lot 8 — Réaliser P1, réglages, diagnostics et accélération** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - matrice des pistes, formats et profils complétée, repli logiciel prouvé
- [ ] **Lot 9 — Réaliser P2 puis P3 par fonctionnalités indépendantes, derrière options si nécessaire** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - rapport de parité, isolation des sessions, arrêt indépendant, aucun serveur facultatif actif par défaut
- [ ] **Lot 10 — Paquets, campagnes matérielles, documentation et contrôle des licences** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - installation propre, mise à jour, retour arrière, rapport final et artefacts reproductibles
