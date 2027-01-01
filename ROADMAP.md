# Roadmap — gnomecast

_Dernière mise à jour : 2027-01-01T14:00:24+01:00_

Cette page contient uniquement les objectifs ouverts. L'historique détaillé se consulte dans Git.

- [ ] **Lot 8 — Réaliser P1, réglages, diagnostics et accélération** (`IN_PROGRESS` — 2027-01-01T01:13:31+01:00)
  - RPM 15 construit à d1592b4. 8ac volume et sourdine du direct Go2TV sans modifier le PC ni le récepteur.
- [ ] **Lot 9 — Réaliser P2 puis P3 par fonctionnalités indépendantes, derrière options si nécessaire** (`PENDING` — 2026-12-31T20:59:44+01:00)
  - rapport de parité, isolation des sessions, arrêt indépendant, aucun serveur facultatif actif par défaut
- [ ] **Lot 10 — Paquets, campagnes matérielles, documentation et contrôle des licences** (`PENDING` — 2027-01-01T00:44:15+01:00)
  - Préversion 14 installée, trois supplicant-timeout avant IP. Rester sous NetworkManager standard. Qualification matérielle à poursuivre, licences et paquets finaux après intégration.
- [-] **Preview42 — Réception HAP et RAOP** (`BLOCKED` — 2027-01-01T14:00:24+01:00)
  - Intégration 36f473c. 80/106 tests moteur réussis, 26 refus de sockets ou Netlink. Reprendre sous Fedora 44 avec sockets et Podman accessibles, valider la suite, le RPM et la recette physique VLC, AirPlay et multi-cibles de docs/progress.md.
