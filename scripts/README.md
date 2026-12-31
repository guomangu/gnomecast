# Vérifications locales

Après construction de [l’image Fedora](../build-aux/README.md), exécuter depuis la racine du dépôt dans un conteneur neuf.

```sh
podman run --rm --network none --security-opt label=disable -v "$PWD:/src:ro" -w /src localhost/gnomecast:45 bash scripts/check-native.sh
```

Les quatre constructions Meson combinent Avahi ou resolved avec ou sans démon. Les sorties sous /tmp disparaissent à la sortie. Le script uncrustify.sh applique le style C amont.
