# Cœur natif

Les fournisseurs annoncent des NdSink agrégés par nd-meta-provider. Le consommateur doit brancher les fabriques audio et vidéo sur le sink renvoyé par nd_sink_start_stream. Les identifiants internes ne sont pas ceux de D-Bus. nd-public-protocol.h traduit le champ protocol exposé par nd-manager.c.

- [Application](app/README.md) et [démon](daemon/README.md) avec son [processus de flux](stream/README.md).
- [Miracast](wfd/README.md) et [Google Cast](cc/README.md).

Vérifier les deux mécanismes de découverte via la [matrice Fedora](../scripts/README.md) et les [tests](../tests/README.md).
