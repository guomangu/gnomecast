# Outils du dépôt

Depuis la racine, lancer `python3 scripts/verify-upstream.py /chemin/vers/go2tv`.
Les deux dépôts doivent déjà contenir les commits de `upstream.lock`.
Le script compare hors ligne le SHA-256 des archives tar Git aux empreintes
attendues. Il ignore les modifications locales et la branche active.
Un code non nul indique une erreur. Pour tester le refus d'un dépôt incorrect,
remplacer le chemin Go2TV par `.` dans un clone GND sans objets Go2TV.

`uncrustify.sh` et `uncrustify.cfg` gèrent le formatage C amont.
