/*
    Module FFmpeg de MikeaOS : demultiplexage, decodage, mise a l'echelle et
    reechantillonnage, depuis un fichier deja charge en memoire.
    Une seule session a la fois (le noyau le garantit).
*/
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include "media/module/media_api.h"

extern jmp_buf media_panic_env;
extern int media_panic_armed;
extern char __image_end[], __bss_end[];

static struct
{
    const unsigned char* data;
    unsigned long size, pos;

    AVIOContext* io;
    AVFormatContext* fmt;
    AVCodecContext* vdec;
    AVCodecContext* adec;
    int vstream, astream;

    AVPacket* pkt;
    AVFrame* frame;
    struct SwsContext* sws;
    SwrContext* swr;

    unsigned char* pixels;
    unsigned long pixels_cap;
    unsigned char audio[65536];

    AVCodecContext* pending;   /* decodeur qui a peut-etre encore des images */
    int draining;              /* 0 lecture, 1 vidage video, 2 vidage audio */
} S;

static char g_error[160];

static void set_error(const char* what, int code)
{
    char reason[96] = "";
    if (code < 0)
    {
        av_strerror(code, reason, sizeof(reason));
    }
    snprintf(g_error, sizeof(g_error), "%s%s%s", what, reason[0] ? " : " : "", reason);
}

static void quiet_log(void* a, int level, const char* f, va_list ap)
{
    (void)a; (void)level; (void)f; (void)ap;
}

/* ---- lecture depuis la memoire ------------------------------------------ */

static int mem_read(void* o, uint8_t* buf, int size)
{
    (void)o;
    unsigned long left = S.size - S.pos;
    if (left == 0)
    {
        return AVERROR_EOF;
    }
    if ((unsigned long)size > left)
    {
        size = (int)left;
    }
    memcpy(buf, S.data + S.pos, size);
    S.pos += size;
    return size;
}

static int64_t mem_seek(void* o, int64_t off, int whence)
{
    (void)o;
    if (whence == AVSEEK_SIZE)
    {
        return (int64_t)S.size;
    }
    whence &= ~AVSEEK_FORCE;
    if (whence == SEEK_CUR)
    {
        off += (int64_t)S.pos;
    }
    else if (whence == SEEK_END)
    {
        off += (int64_t)S.size;
    }
    if (off < 0 || off > (int64_t)S.size)
    {
        return AVERROR(EINVAL);
    }
    S.pos = (unsigned long)off;
    return off;
}

/* ---- session ------------------------------------------------------------ */

static void m_close(void)
{
    sws_freeContext(S.sws);
    swr_free(&S.swr);
    avcodec_free_context(&S.vdec);
    avcodec_free_context(&S.adec);
    av_frame_free(&S.frame);
    av_packet_free(&S.pkt);
    avformat_close_input(&S.fmt);
    if (S.io)
    {
        av_freep(&S.io->buffer);
        avio_context_free(&S.io);
    }
    av_freep(&S.pixels);
    memset(&S, 0, sizeof(S));
}

static AVCodecContext* open_decoder(int index)
{
    AVCodecParameters* par = S.fmt->streams[index]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(par->codec_id);
    if (!codec)
    {
        return NULL;
    }
    AVCodecContext* c = avcodec_alloc_context3(codec);
    if (!c)
    {
        return NULL;
    }
    c->thread_count = 1;
    c->max_pixels = 1920 * 1088;
    if (avcodec_parameters_to_context(c, par) < 0 || avcodec_open2(c, codec, NULL) < 0)
    {
        avcodec_free_context(&c);
    }
    return c;
}

static int open_session(const unsigned char* data, unsigned long size, media_info* info)
{
    int r;

    S.data = data;
    S.size = size;
    S.vstream = S.astream = -1;

    unsigned char* iobuf = av_malloc(32768);
    if (!iobuf)
    {
        set_error("memoire insuffisante", 0);
        return -1;
    }
    S.io = avio_alloc_context(iobuf, 32768, 0, NULL, mem_read, NULL, mem_seek);
    S.fmt = avformat_alloc_context();
    if (!S.io || !S.fmt)
    {
        set_error("memoire insuffisante", 0);
        return -1;
    }
    S.fmt->pb = S.io;

    if ((r = avformat_open_input(&S.fmt, NULL, NULL, NULL)) < 0)
    {
        set_error("format non reconnu", r);
        return -1;
    }
    if ((r = avformat_find_stream_info(S.fmt, NULL)) < 0)
    {
        set_error("flux illisibles", r);
        return -1;
    }

    memset(info, 0, sizeof(*info));
    snprintf(info->format, sizeof(info->format), "%s", S.fmt->iformat->name);
    info->duration_ms = S.fmt->duration == AV_NOPTS_VALUE ? -1 : S.fmt->duration / 1000;
    info->bit_rate = S.fmt->bit_rate;

    for (unsigned i = 0; i < S.fmt->nb_streams; i++)
    {
        AVStream* st = S.fmt->streams[i];
        AVCodecParameters* p = st->codecpar;

        if (p->codec_type == AVMEDIA_TYPE_VIDEO && !info->has_video)
        {
            info->has_video = 1;
            info->width = p->width;
            info->height = p->height;
            if (st->avg_frame_rate.den)
            {
                info->fps_x100 = (int)((int64_t)st->avg_frame_rate.num * 100 / st->avg_frame_rate.den);
            }
            snprintf(info->vcodec, sizeof(info->vcodec), "%s", avcodec_get_name(p->codec_id));
            if ((S.vdec = open_decoder((int)i)))
            {
                S.vstream = (int)i;
            }
        }
        else if (p->codec_type == AVMEDIA_TYPE_AUDIO && !info->has_audio)
        {
            info->has_audio = 1;
            info->sample_rate = p->sample_rate;
            info->channels = p->ch_layout.nb_channels;
            snprintf(info->acodec, sizeof(info->acodec), "%s", avcodec_get_name(p->codec_id));
            if ((S.adec = open_decoder((int)i)))
            {
                S.astream = (int)i;
            }
        }
    }

    S.pkt = av_packet_alloc();
    S.frame = av_frame_alloc();
    if (!S.pkt || !S.frame)
    {
        set_error("memoire insuffisante", 0);
        return -1;
    }
    return 0;
}

/* ---- conversion des images ---------------------------------------------- */

static int emit_video(media_chunk* out, int max_w, int max_h, int bytes)
{
    AVFrame* f = S.frame;
    if (f->width <= 0 || f->height <= 0 || max_w < 2 || max_h < 2 || (bytes != 3 && bytes != 4))
    {
        return MEDIA_ERROR;
    }

    int w = max_w;
    int h = (int)((int64_t)f->height * max_w / f->width);
    if (h > max_h)
    {
        h = max_h;
        w = (int)((int64_t)f->width * max_h / f->height);
    }
    w = w < 2 ? 2 : w;
    h = h < 2 ? 2 : h;

    /* swscale peut ecrire quelques octets au-dela de la ligne : marge de 64. */
    unsigned long need = (unsigned long)(w * bytes + 64) * (unsigned long)h;
    if (need > S.pixels_cap)
    {
        av_freep(&S.pixels);
        S.pixels = av_malloc(need);
        S.pixels_cap = S.pixels ? need : 0;
    }
    S.sws = sws_getCachedContext(S.sws, f->width, f->height, f->format, w, h,
                                 bytes == 4 ? AV_PIX_FMT_BGR0 : AV_PIX_FMT_BGR24,
                                 SWS_BILINEAR, NULL, NULL, NULL);
    if (!S.pixels || !S.sws)
    {
        set_error("conversion d'image impossible", 0);
        return MEDIA_ERROR;
    }

    int stride = w * bytes + 64;
    uint8_t* dst[4] = { S.pixels };
    int dst_stride[4] = { stride };
    sws_scale(S.sws, (const uint8_t* const*)f->data, f->linesize, 0, f->height, dst, dst_stride);

    /* Compactage : le noyau attend des lignes contigues. */
    for (int y = 1; y < h; y++)
    {
        memmove(S.pixels + y * w * bytes, S.pixels + y * stride, (size_t)w * bytes);
    }

    out->data = S.pixels;
    out->width = w;
    out->height = h;
    out->size = w * h * bytes;
    out->pts_ms = -1;
    if (f->best_effort_timestamp != AV_NOPTS_VALUE)
    {
        AVRational tb = S.fmt->streams[S.vstream]->time_base;
        out->pts_ms = av_rescale_q(f->best_effort_timestamp, tb, (AVRational){1, 1000});
    }
    return MEDIA_VIDEO;
}

/* f == NULL : vide les echantillons retenus par le reechantillonneur. */
static int emit_audio(media_chunk* out, const AVFrame* f)
{
    if (!S.swr)
    {
        AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO, in = {0};
        if (!f)
        {
            return 0;
        }
        if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
        {
            av_channel_layout_default(&in, f->ch_layout.nb_channels);
        }
        else
        {
            av_channel_layout_copy(&in, &f->ch_layout);
        }
        int r = swr_alloc_set_opts2(&S.swr, &mono, AV_SAMPLE_FMT_U8, MEDIA_AUDIO_RATE,
                                    &in, f->format, f->sample_rate, 0, NULL);
        av_channel_layout_uninit(&in);
        if (r < 0 || swr_init(S.swr) < 0)
        {
            swr_free(&S.swr);
            set_error("reechantillonnage impossible", r);
            return MEDIA_ERROR;
        }
    }

    uint8_t* dst[1] = { S.audio };
    int n = swr_convert(S.swr, dst, sizeof(S.audio),
                        f ? (const uint8_t**)f->extended_data : NULL, f ? f->nb_samples : 0);
    if (n < 0)
    {
        set_error("reechantillonnage", n);
        return MEDIA_ERROR;
    }
    if (n == 0)
    {
        return 0;
    }
    out->data = S.audio;
    out->size = n;
    out->pts_ms = -1;
    return MEDIA_AUDIO;
}

/* ---- boucle de decodage -------------------------------------------------- */

static int decode_next(media_chunk* out, int max_w, int max_h, int bytes)
{
    int bad = 0;

    memset(out, 0, sizeof(*out));

    if (!S.fmt || (!S.vdec && !S.adec))
    {
        set_error("aucun decodeur disponible pour ce fichier", 0);
        return MEDIA_ERROR;
    }

    for (;;)
    {
        if (S.pending)
        {
            int r = avcodec_receive_frame(S.pending, S.frame);
            if (r == 0)
            {
                r = S.pending == S.vdec ? emit_video(out, max_w, max_h, bytes)
                                        : emit_audio(out, S.frame);
                av_frame_unref(S.frame);
                if (r != 0)
                {
                    return r;
                }
                continue;
            }
            S.pending = NULL;
        }

        if (S.draining == 1)
        {
            S.draining = 2;
            if (S.adec && avcodec_send_packet(S.adec, NULL) >= 0)
            {
                S.pending = S.adec;
            }
            continue;
        }
        if (S.draining == 2)
        {
            int r = emit_audio(out, NULL);
            return r != 0 ? r : MEDIA_EOF;
        }

        if (av_read_frame(S.fmt, S.pkt) < 0)
        {
            S.draining = 1;
            if (S.vdec && avcodec_send_packet(S.vdec, NULL) >= 0)
            {
                S.pending = S.vdec;
            }
            continue;
        }

        AVCodecContext* dec = S.pkt->stream_index == S.vstream ? S.vdec
                            : S.pkt->stream_index == S.astream ? S.adec : NULL;
        if (dec)
        {
            if (avcodec_send_packet(dec, S.pkt) >= 0)
            {
                S.pending = dec;
            }
            else if (++bad > 200)
            {
                av_packet_unref(S.pkt);
                set_error("trop de paquets corrompus", 0);
                return MEDIA_ERROR;
            }
        }
        av_packet_unref(S.pkt);
    }
}

/* ---- points d'entree ----------------------------------------------------- */

/* Une assertion de FFmpeg revient ici : le noyau rechargera le module. */
#define GUARD(call)                                      \
    do {                                                 \
        if (setjmp(media_panic_env))                     \
        {                                                \
            media_panic_armed = 0;                       \
            set_error("erreur interne FFmpeg", 0);       \
            return MEDIA_ERROR;                          \
        }                                                \
        media_panic_armed = 1;                           \
        int result_ = (call);                            \
        media_panic_armed = 0;                           \
        return result_;                                  \
    } while (0)

static int m_open(const unsigned char* data, unsigned long size, media_info* info)
{
    g_error[0] = 0;
    GUARD(open_session(data, size, info) == 0 ? 0 : MEDIA_ERROR);
}

static int m_next(media_chunk* out, int max_w, int max_h, int bytes)
{
    GUARD(decode_next(out, max_w, max_h, bytes));
}

static const char* m_version(void) { return av_version_info(); }
static const char* m_error(void) { return g_error; }

static const media_api API = { m_version, m_open, m_next, m_close, m_error };

const media_api* media_entry(void)
{
    /*
        musl lit quelques champs "par thread" via le registre FS (locale
        dans vsnprintf) : on lui fournit un bloc vide.
    */
    static unsigned long tcb[64] __attribute__((aligned(64)));
    unsigned long base = (unsigned long)tcb;
    tcb[0] = base;
    __asm__ volatile("wrmsr" : : "c"(0xC0000100u), "a"((unsigned)base), "d"((unsigned)(base >> 32)));

    av_log_set_callback(quiet_log);
    return &API;
}

__attribute__((section(".media_header"), used))
static const media_header HEADER =
{
    MEDIA_MAGIC, MEDIA_ABI,
    (unsigned long)__image_end, (unsigned long)__bss_end,
    media_entry
};
