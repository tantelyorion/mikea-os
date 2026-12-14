#ifndef MIKEA_MEDIA_H
#define MIKEA_MEDIA_H

/*
    Chargeur du module FFmpeg natif (media/ffmpeg.mod) et des fichiers
    multimedia places sur le disque de demarrage (tools/pack_media.py).
*/

#include "../../include/types.h"
#include "../../media/module/media_api.h"

#define MEDIA_PAK_LBA      2048
#define MEDIA_NAME_LEN     48
#define MEDIA_PAK_ENTRIES  72

/*
    Ouvre un fichier (pack media, sinon MikeaFS). Le decodeur n'accepte
    qu'une session a la fois. Renvoie 0, ou -1 (voir media_error()).
*/
int media_open(const char* name, media_info* info);

/* MEDIA_VIDEO, MEDIA_AUDIO, MEDIA_EOF ou MEDIA_ERROR. */
int media_next(media_chunk* chunk, int max_w, int max_h, int bytes_per_pixel);

void media_close(void);

const char* media_error(void);

/* Version de FFmpeg, ou NULL si le module est indisponible. */
const char* media_version(void);

/* Affiche la liste des fichiers du pack media. */
void media_list(void);

void media_write_number(u64 value);

/* Commandes du shell. */
void cmd_ffmpeg(void);
void cmd_ffprobe(const char* name);

#endif
