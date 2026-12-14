/*
    Interface entre le noyau et le module FFmpeg natif (media/ffmpeg.mod).
    Le module est une image binaire liee a MEDIA_LOAD_ADDR ; son en-tete
    (media_header) est au tout debut.
*/
#ifndef MIKEA_MEDIA_API_H
#define MIKEA_MEDIA_API_H

#define MEDIA_MAGIC      0x4D46464Du      /* "MFFM" */
#define MEDIA_ABI        1

/*
    Carte memoire (identite, voir stage2.asm). Le module a environ 18 Mo de
    BSS (tables FFT de libavutil). Il faut 256 Mo de RAM.
*/
#define MEDIA_LOAD_ADDR  0x04000000UL     /* code + donnees + bss du module  */
#define MEDIA_LOAD_MAX   0x02000000UL     /* 32 Mo                           */
#define MEDIA_STACK_ADDR 0x06000000UL     /* pile dediee                     */
#define MEDIA_STACK_SIZE 0x00100000UL     /* 1 Mo                            */
#define MEDIA_HEAP_ADDR  0x06100000UL     /* tas du module                   */
#define MEDIA_HEAP_SIZE  0x03000000UL     /* 48 Mo                           */
#define MEDIA_FILE_ADDR  0x09100000UL     /* fichier media en cours          */
#define MEDIA_FILE_MAX   0x02000000UL     /* 32 Mo                           */
#define MEDIA_RAM_NEEDED 0x0D000000UL     /* 208 Mo (images d'avance incluses) */

#define MEDIA_AUDIO_RATE 22050            /* sortie : 8 bits mono (SB16)     */

enum { MEDIA_EOF = 0, MEDIA_VIDEO = 1, MEDIA_AUDIO = 2, MEDIA_ERROR = -1 };

typedef struct
{
    char format[64];
    char vcodec[32];
    char acodec[32];
    long long duration_ms;                /* -1 si inconnue                  */
    long long bit_rate;
    int has_video, width, height, fps_x100;
    int has_audio, sample_rate, channels;
} media_info;

typedef struct
{
    const unsigned char* data;            /* pixels BGR(X) ou PCM u8         */
    int size;                             /* octets                          */
    int width, height;                    /* video                           */
    long long pts_ms;                     /* video ; -1 si inconnu           */
} media_chunk;

typedef struct
{
    const char* (*version)(void);
    int (*open)(const unsigned char* data, unsigned long size, media_info* info);
    /* L'image est mise a l'echelle dans max_w x max_h (proportions gardees). */
    int (*next)(media_chunk* out, int max_w, int max_h, int bytes_per_pixel);
    void (*close)(void);
    const char* (*last_error)(void);
} media_api;

typedef struct
{
    unsigned int magic;
    unsigned int abi;
    unsigned long image_end;              /* fin des octets presents dans le fichier */
    unsigned long bss_end;                /* fin de la memoire a mettre a zero       */
    const media_api* (*entry)(void);
} media_header;

#endif
