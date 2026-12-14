# media/

- `ffmpeg.mod` — module FFmpeg 7.1.1 pré-compilé (chargé par `kernel/media/media.c`).
- `files/` — vos fichiers multimédias, placés dans l'image de démarrage par `make`.
- `build_ffmpeg.sh` — reconstruit `ffmpeg.mod` (`make ffmpeg`, Linux/WSL, `musl-tools` requis).
- `module/` — code du module : `module.c` (démultiplexage/décodage/conversion), `shim.c`
  (tas, erreurs fatales, appels système neutralisés), `module.ld`, `media_api.h` (interface avec le noyau,
  carte mémoire).

`files/` contient des échantillons générés avec FFmpeg (mire de test et sinusoïdes), sans droits d'auteur.
