# Interface privée

Le [récepteur v1](v1/README.md) distingue la clé publique Avahi, les commandes ciblées et le code temporaire réservé à l’affichage.

Le [contrat v1](v1/README.md) relie le client GLib au moteur Go. Le serveur local de média et les lecteurs ne reçoivent jamais ces commandes. Un changement incompatible demande une version majeure distincte.
