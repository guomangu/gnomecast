# Vérifications locales

Après construction de [l’image Fedora](../build-aux/README.md), exécuter depuis la racine du dépôt dans un conteneur neuf.

```sh
podman run --rm --network none --security-opt label=disable -v "$PWD:/src:ro" -w /src localhost/gnomecast:45 bash scripts/check-native.sh
```

Les quatre constructions Meson combinent Avahi ou resolved avec ou sans démon. Les sorties sous /tmp disparaissent à la sortie. Le script uncrustify.sh applique le style C amont.

## Vérification des archives

Depuis la racine, lancer `python3 scripts/verify-upstream.py /chemin/vers/go2tv`.
Les deux dépôts doivent déjà contenir les commits de `upstream.lock`.
Le script compare hors ligne le SHA-256 des archives tar Git aux empreintes
attendues. Il ignore les modifications locales et la branche active.
Un code non nul indique une erreur. Pour tester le refus d'un dépôt incorrect,
remplacer le chemin Go2TV par `.` dans un clone GND sans objets Go2TV.

