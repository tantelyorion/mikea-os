/*
    Lecteur multimedia (ffplay) : le module FFmpeg decode, ce fichier
    affiche les images et envoie le son a la Sound Blaster 16.

    Images et sons sont synchronises sur le minuteur (100 Hz) ; quelques
    images sont decodees d'avance pour que le son ne soit pas a court.
    Espace : pause. La lecture est aussi suspendue si la fenetre perd le focus.
*/
#include "media_player.h"

#include "../../gui/gui.h"
#include "../../gui/theme.h"
#include "../../gui/desktop.h"
#include "../../gui/window.h"
#include "../../kernel/drivers/graphics/graphics.h"
#include "../../kernel/drivers/mouse/mouse.h"
#include "../../kernel/drivers/soundblaster/sb16.h"
#include "../../kernel/media/media.h"
#include "../../libc/string.h"

void keyboard_flush();
int keyboard_available();
char keyboard_getchar();
unsigned long timer_ticks();

#define CELL 16

/* Images decodees d'avance, au-dessus du fichier media (voir media_api.h). */
#define FRAME_COUNT 4
#define FRAME_BASE  (MEDIA_FILE_ADDR + MEDIA_FILE_MAX)
#define FRAME_SLOT  0x00780000UL

#define AUDIO_RING  65536
#define AUDIO_CHUNK 5512            /* 250 ms */

typedef struct
{
    int w, h;
    long long time_ms;
} frame_info;

static char g_file[MEDIA_NAME_LEN];
static volatile int g_reload;

static u8 g_audio[AUDIO_RING];
static u32 g_audio_head, g_audio_tail;

void media_player_set_file(const char* name)
{
    mk_strcpy(g_file, name, sizeof(g_file));
    g_reload = 1;
}

static u8* frame_pixels(int slot)
{
    return (u8*)(FRAME_BASE + (u64)slot * FRAME_SLOT);
}

static void put_time(char* line, int* n, long long ms)
{
    u32 s = (u32)(ms / 1000);
    u32 v[4] = { s / 600 % 10, s / 60 % 10, s % 60 / 10, s % 10 };

    line[(*n)++] = (char)('0' + v[0]);
    line[(*n)++] = (char)('0' + v[1]);
    line[(*n)++] = ':';
    line[(*n)++] = (char)('0' + v[2]);
    line[(*n)++] = (char)('0' + v[3]);
}

static void draw_status(u32 x, u32 y, u32 w, const char* state, long long pos, long long total)
{
    char line[128];
    int n = 0;

    for (const char* p = g_file; *p && n < 60; p++) { line[n++] = *p; }
    line[n++] = ' '; line[n++] = ' ';
    put_time(line, &n, pos);

    if (total > 0)
    {
        line[n++] = ' '; line[n++] = '/'; line[n++] = ' ';
        put_time(line, &n, total);
    }

    line[n++] = ' '; line[n++] = ' ';
    for (const char* p = state; *p && n < 126; p++) { line[n++] = *p; }
    line[n] = 0;

    gfx_fill_rect(x, y, w, 20, 0x202020);
    gfx_draw_text_ui(x + 8, y + 2, line, 0xE0E0E0, GFX_FONT_SMALL);
}

void cmd_media_player(void)
{
    int slot = gui_window_claim_slot();

    if (slot < 0)
    {
        return;
    }

    int win_x = 1, win_y = 2;
    int win_w = (int)(gfx_width() / CELL) - 2;
    int win_h = (int)(gfx_height() / CELL) - 8;

    u32 px = (u32)win_x * CELL + 2;
    u32 py = (u32)win_y * CELL + 2 * 8 + 4;
    u32 pw = (u32)win_w * CELL - 4;
    u32 ph = (u32)win_h * CELL - (2 * 8 + 4) - 4;

    int area_w = (int)pw;
    int area_h = (int)ph - 20;
    int bytes = (int)(gfx_bpp() / 8);

    static media_info info;
    static frame_info frames[FRAME_COUNT];

    int opened = 0, eof = 0, paused = 0, redraw = 1, was_pressed = 0;
    int head = 0, count = 0, shown = -1;
    unsigned long start = 0, paused_at = 0, audio_end = 0;
    long long first_pts = -1, position = 0, decoded = 0;
    const char* state = "";

    u32 close_bx = 0, close_by = 0, close_bs = 0;
    u32 max_bx = 0, max_by = 0, max_bs = 0;
    u32 min_bx = 0, min_by = 0, min_bs = 0;

    keyboard_flush();

    while (1)
    {
        if (!gui_window_has_focus(slot))
        {
            if (!paused && opened)
            {
                paused = 1;
                paused_at = timer_ticks();
                sb16_stop();
                state = "Pause (espace)";
            }
            redraw = 1;
            gui_window_idle();
            continue;
        }

        if (g_reload)
        {
            g_reload = 0;
            if (opened)
            {
                sb16_stop();
                media_close();
            }
            opened = (media_open(g_file, &info) == 0);
            state = opened ? "" : media_error();
            eof = !opened;
            paused = 0;
            head = count = 0;
            shown = -1;
            first_pts = -1;
            position = decoded = 0;
            g_audio_head = g_audio_tail = 0;
            start = audio_end = timer_ticks();
            redraw = 1;
        }

        if (redraw)
        {
            desktop_render_backdrop();
            gui_draw_window(win_x, win_y, win_w, win_h, "Lecteur FFmpeg", theme_text_attr(),
                            &close_bx, &close_by, &close_bs, &max_bx, &max_by, &max_bs, 0,
                            &min_bx, &min_by, &min_bs);
            gfx_fill_rect(px, py, pw, ph, 0x000000);

            if (shown >= 0)
            {
                gfx_write_rect(px + (u32)(area_w - frames[shown].w) / 2, py + (u32)(area_h - frames[shown].h) / 2,
                               (u32)frames[shown].w, (u32)frames[shown].h, frame_pixels(shown));
            }
            else if (opened && !info.has_video)
            {
                gfx_draw_text_ui(px + 16, py + 16, "Audio", 0xE0E0E0, GFX_FONT_TITLE);
                gfx_draw_text_ui(px + 16, py + 48, sb16_available() ? info.acodec : "Aucune carte son detectee", 0xA0A0A0, GFX_FONT_BODY);
            }

            draw_status(px, py + (u32)area_h, pw, state, position, opened ? info.duration_ms : 0);
            was_pressed = mouse_left_pressed();
            redraw = 0;
        }

        /* ---- decodage : un element par tour ------------------------------ */

        u32 queued = g_audio_head - g_audio_tail;

        if (opened && !eof && !paused && count < FRAME_COUNT - 1 && queued < AUDIO_RING - 16384)
        {
            media_chunk chunk;
            int type = media_next(&chunk, area_w, area_h, bytes);

            if (type == MEDIA_VIDEO)
            {
                /* L'emplacement affiche (shown) n'est jamais reecrit. */
                int s = (head + count) % FRAME_COUNT;
                u64 size = (u64)chunk.size;

                if (size <= FRAME_SLOT)
                {
                    mk_memcpy(frame_pixels(s), chunk.data, (u32)size);
                    frames[s].w = chunk.width;
                    frames[s].h = chunk.height;

                    long long t = chunk.pts_ms;
                    if (t < 0)
                    {
                        t = info.fps_x100 > 0 ? decoded * 100000 / info.fps_x100 : 0;
                    }
                    if (first_pts < 0)
                    {
                        first_pts = t;
                        start = timer_ticks();
                    }
                    frames[s].time_ms = t - first_pts;
                    decoded++;
                    count++;
                }
            }
            else if (type == MEDIA_AUDIO)
            {
                for (int i = 0; i < chunk.size && g_audio_head - g_audio_tail < AUDIO_RING; i++)
                {
                    g_audio[g_audio_head++ % AUDIO_RING] = chunk.data[i];
                }
            }
            else
            {
                eof = 1;
                if (type == MEDIA_ERROR)
                {
                    state = media_error();
                }
            }
        }

        /* ---- son --------------------------------------------------------- */

        queued = g_audio_head - g_audio_tail;

        if (!paused && (long)(timer_ticks() - audio_end) >= 0
            && (queued >= AUDIO_CHUNK || (eof && queued > 0)))
        {
            static u8 block[AUDIO_CHUNK];
            u32 n = queued < AUDIO_CHUNK ? queued : AUDIO_CHUNK;

            for (u32 i = 0; i < n; i++)
            {
                block[i] = g_audio[g_audio_tail++ % AUDIO_RING];
            }

            sb16_start_pcm(block, n, MEDIA_AUDIO_RATE);
            audio_end = timer_ticks() + (unsigned long)n * 100 / MEDIA_AUDIO_RATE;

            if (!info.has_video)
            {
                position += (long long)n * 1000 / MEDIA_AUDIO_RATE;
                draw_status(px, py + (u32)area_h, pw, state, position, info.duration_ms);
            }
        }

        /* ---- image ------------------------------------------------------- */

        if (!paused && count > 0 && (long long)(timer_ticks() - start) * 10 >= frames[head].time_ms)
        {
            shown = head;
            position = frames[head].time_ms;

            gui_cursor_erase();
            gfx_write_rect(px + (u32)(area_w - frames[shown].w) / 2, py + (u32)(area_h - frames[shown].h) / 2,
                           (u32)frames[shown].w, (u32)frames[shown].h, frame_pixels(shown));
            draw_status(px, py + (u32)area_h, pw, state, position, info.duration_ms);

            head = (head + 1) % FRAME_COUNT;
            count--;
        }

        if (opened && eof && count == 0 && g_audio_head == g_audio_tail
            && (long)(timer_ticks() - audio_end) >= 0 && state[0] == 0)
        {
            state = "Termine";
            sb16_stop();
            gui_cursor_erase();
            draw_status(px, py + (u32)area_h, pw, state, position, info.duration_ms);
        }

        /* ---- souris et clavier ------------------------------------------- */

        s32 mx = mouse_get_x();
        s32 my = mouse_get_y();
        gui_draw_cursor(mx, my);

        int pressed = mouse_left_pressed();
        int clicked = pressed && !was_pressed;
        was_pressed = pressed;

        if (clicked && (u32)my >= desktop_dock_top_px())
        {
            gui_cursor_erase();
            sb16_stop();
            gui_window_yield_click(slot);
            continue;
        }

        if (clicked && gui_point_in_rect(close_bx, close_by, close_bs, close_bs, mx, my))
        {
            break;
        }

        if (clicked && gui_point_in_rect(min_bx, min_by, min_bs, min_bs, mx, my))
        {
            gui_cursor_erase();
            sb16_stop();
            gui_window_minimize(slot);
            continue;
        }

        if (keyboard_available())
        {
            char c = keyboard_getchar();

            if (c == 'q' || c == 27)
            {
                break;
            }

            if (c == ' ' && opened)
            {
                paused = !paused;

                if (paused)
                {
                    paused_at = timer_ticks();
                    sb16_stop();
                    state = "Pause (espace)";
                }
                else
                {
                    start += timer_ticks() - paused_at;
                    audio_end = timer_ticks();
                    state = "";
                }

                gui_cursor_erase();
                draw_status(px, py + (u32)area_h, pw, state, position, info.duration_ms);
            }
        }

        if (paused || eof)
        {
            asm volatile("hlt");
        }
    }

    gui_cursor_erase();
    sb16_stop();

    if (opened)
    {
        media_close();
    }

    gui_window_close(slot);
}
