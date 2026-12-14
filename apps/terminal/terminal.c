#include "terminal.h"

#include "../calculator/calculator.h"
#include "../media_player/media_player.h"
#include "../file_manager/file_manager.h"
#include "../session/session.h"
#include "../settings/settings.h"
#define TERM_FONT 3   /* police mono lissee (FONT_MONO, assets/fonts/font_ui.h) */

#include "../../gui/gui.h"

#include "../../gui/theme.h"
#include "../../gui/desktop.h"
#include "../../gui/window.h"
#include "../../kernel/drivers/graphics/graphics.h"
#include "../../kernel/drivers/mouse/mouse.h"
#include "../../kernel/console/console.h"
#include "../../libc/string.h"


void console_write(const char* text);

void keyboard_flush();

int keyboard_available();

char keyboard_getchar();

unsigned long timer_ticks();

void execute_command(char* command);

int mk_strcmp(const char* a, const char* b);


#define GFX_SCALE 2

#define TERM_MAX_LINES 200

#define TERM_LINE_WIDTH   100

#define TERM_LINE_H       16

#define TERM_CHAR_W       10   /* chasse de la police mono lissee */

#define TERM_INPUT_MAX 120

#define TERM_OUTPUT_CAPTURE 8192


/* Nombre de caracteres par ligne et de lignes, selon la taille de la fenetre. */
static int term_cols = 40;
static int term_rows = 13;


typedef struct
{

char text[TERM_LINE_WIDTH];

} term_line;


static void term_push_line(term_line* lines, int* count, const char* text)
{

if (*count >= TERM_MAX_LINES)
{

for (int i = 1; i < TERM_MAX_LINES; i++)
{

lines[i - 1] = lines[i];

}

*count = TERM_MAX_LINES - 1;

}


int i = 0;

while (text[i] != 0 && i < TERM_LINE_WIDTH - 1)
{

lines[*count].text[i] = text[i];

i++;

}

lines[*count].text[i] = 0;

(*count)++;

}


static void term_push_block(term_line* lines, int* count, const char* block)
{

char buf[TERM_LINE_WIDTH];

int bi = 0;

int i = 0;


while (block[i] != 0)
{

if (block[i] == '\n')
{

buf[bi] = 0;

term_push_line(lines, count, buf);

bi = 0;

}
else
{
    if (bi >= term_cols)
    {
        buf[bi] = 0;
        term_push_line(lines, count, buf);
        bi = 0;
    }

    buf[bi++] = block[i];
}

i++;

}


if (bi > 0)
{

buf[bi] = 0;

term_push_line(lines, count, buf);

}

}


static void term_draw(
int win_x, int win_y, int win_w, int win_h, int maximized,
term_line* lines, int line_count, const char* input_buf,
u32* close_bx, u32* close_by, u32* close_bsize,
u32* max_bx, u32* max_by, u32* max_bsize,
u32* min_bx, u32* min_by, u32* min_bsize
)
{

desktop_render_backdrop();

gui_draw_window(
win_x, win_y, win_w, win_h, "Terminal", theme_text_attr(),
close_bx, close_by, close_bsize,
max_bx, max_by, max_bsize, maximized,
min_bx, min_by, min_bsize
);


u32 px = (u32)win_x * 8 * GFX_SCALE;

u32 py = (u32)win_y * 8 * GFX_SCALE;

u32 pw = (u32)win_w * 8 * GFX_SCALE;

u32 ph = (u32)win_h * 8 * GFX_SCALE;

u32 titlebar_h = 8 * GFX_SCALE + 4;


gfx_fill_rect(px + 2, py + titlebar_h, pw - 4, ph - titlebar_h - 4, 0x000000);


gfx_color term_fg = 0xE0E0E0;

term_cols = ((int)pw - 20) / TERM_CHAR_W;
if (term_cols > TERM_LINE_WIDTH - 1) { term_cols = TERM_LINE_WIDTH - 1; }

term_rows = ((int)ph - (int)titlebar_h - 12) / TERM_LINE_H - 1;
if (term_rows < 1) { term_rows = 1; }

int visible = (line_count < term_rows) ? line_count : term_rows;

int start = line_count - visible;

for (int i = 0; i < visible; i++)
{
    gfx_draw_text_ui(px + 10, py + titlebar_h + 4 + (u32)i * TERM_LINE_H, lines[start + i].text, term_fg, TERM_FONT);
}

if (input_buf != 0)
{
    /* Seule la fin d'une saisie plus large que la fenetre est affichee. */
    char prompt_display[TERM_INPUT_MAX + 4];
    int len = (int)mk_strlen(input_buf);
    int room = term_cols - 2;
    const char* tail = input_buf + (len > room ? len - room : 0);

    prompt_display[0] = '$';
    prompt_display[1] = ' ';

    int pi = 2;
    while (*tail != 0 && pi < TERM_INPUT_MAX + 2)
    {
        prompt_display[pi++] = *tail++;
    }
    prompt_display[pi] = 0;

    gfx_draw_text_ui(px + 10, py + titlebar_h + 4 + (u32)term_rows * TERM_LINE_H, prompt_display, term_fg, TERM_FONT);
}

}


/*
    Etat de la commande en cours, pour redessiner le terminal pendant
    qu'elle s'execute (invites de mot de passe, confirmations...).
*/
static term_line* run_lines;
static int* run_count;
static int run_x, run_y, run_w, run_h, run_max;

static void term_live_refresh(const char* captured)
{
    static term_line live[TERM_MAX_LINES];
    int n = *run_count;
    u32 dummy_x, dummy_y, dummy_s;

    for (int i = 0; i < n; i++)
    {
        live[i] = run_lines[i];
    }

    term_push_block(live, &n, captured);

    term_draw(run_x, run_y, run_w, run_h, run_max, live, n, 0,
              &dummy_x, &dummy_y, &dummy_s, &dummy_x, &dummy_y, &dummy_s, &dummy_x, &dummy_y, &dummy_s);

    gfx_present();
}

static void term_live_clear(void)
{
    *run_count = 0;
}

/*
    Les applications graphiques doivent s'ouvrir dans leur propre fenetre.
    Lancees directement depuis le terminal, elles reprenaient SA fenetre
    et la fermaient en quittant.
*/
static int term_open_app(const char* command)
{
    void (*entry)() = 0;
    const char* title = 0;

    if (mk_strcmp(command, "calc") == 0) { entry = cmd_calc; title = "Calculatrice"; }
    else if (mk_strcmp(command, "files") == 0) { entry = cmd_files; title = "Fichiers"; }
    else if (mk_strcmp(command, "settings") == 0) { entry = cmd_settings; title = "Reglages"; }
    else if (mk_strcmp(command, "gui") == 0) { entry = cmd_gui; title = "Session"; }

    if (mk_strncmp(command, "ffplay ", 7) == 0)
    {
        media_player_set_file(command + 7);
        entry = cmd_media_player;
        title = "Lecteur";
    }

    if (entry == 0)
    {
        return 0;
    }

    int existing = gui_window_find_by_entry(entry);

    if (existing >= 0)
    {
        gui_window_focus(existing);
    }
    else
    {
        gui_window_open(title, entry);
    }

    return 1;
}


void cmd_terminal_app()
{


if (!gfx_available())
{

console_write("Le Terminal graphique necessite le mode graphique et une souris.\n");

return;

}


int slot = gui_window_claim_slot();

if (slot < 0)
{

return;

}


int win_x = 1, win_y = 2, win_w = 46, win_h = 20;

/* Bornage a l'ecran (640x480 = 40 x 30 cellules). */
int screen_cols = (int)(gfx_width() / (8 * GFX_SCALE));
int screen_rows = (int)(gfx_height() / (8 * GFX_SCALE));

if (win_w > screen_cols - 2) { win_w = screen_cols - 2; }
if (win_h > screen_rows - 8) { win_h = screen_rows - 8; }

int maximized = 0;

int saved_x = win_x, saved_y = win_y, saved_w = win_w, saved_h = win_h;


static term_line lines[TERM_MAX_LINES];

int line_count = 0;

term_push_line(lines, &line_count, "Terminal Mikea OS");

term_push_line(lines, &line_count, "Tapez 'help' pour la liste des commandes.");

term_push_line(lines, &line_count, "");


char input_buf[TERM_INPUT_MAX];

input_buf[0] = 0;


u32 close_bx = 0, close_by = 0, close_bsize = 0;

u32 max_bx = 0, max_by = 0, max_bsize = 0;

u32 min_bx = 0, min_by = 0, min_bsize = 0;


int redraw = 1;

int was_pressed = 0;

gui_drag drag;

drag.active = 0;


keyboard_flush();


while (1)
{


if (!gui_window_has_focus(slot))
{

redraw = 1;

gui_window_idle();

continue;

}


if (redraw)
{

term_draw(win_x, win_y, win_w, win_h, maximized, lines, line_count, input_buf, &close_bx, &close_by, &close_bsize, &max_bx, &max_by, &max_bsize, &min_bx, &min_by, &min_bsize);

was_pressed = mouse_left_pressed();

redraw = 0;

}


s32 mx = mouse_get_x();

s32 my = mouse_get_y();

gui_draw_cursor(mx, my);


int now_pressed = mouse_left_pressed();

int clicked = (now_pressed && !was_pressed);

was_pressed = now_pressed;


if (clicked)
{

/*
    Correctif (Dock macOS, voir gui/desktop.h) : la limite
    utilisee ici venait auparavant d'un calcul local suppose
    ("les 2 dernieres lignes de texte"), perime depuis le
    passage a un Dock flottant de hauteur fixe -- voir
    desktop_dock_top_px().
*/

if ((u32)my >= desktop_dock_top_px())
{

gui_cursor_erase();

gui_window_yield_click(slot);

continue;

}

}


if (!maximized && gui_drag_update(&drag, &win_x, &win_y, win_w, win_h, mx, my, now_pressed, close_bx, close_by, close_bsize))
{

redraw = 1;

}


if (clicked && gui_point_in_rect(close_bx, close_by, close_bsize, close_bsize, mx, my))
{

gui_cursor_erase();

gui_window_close(slot);

break;

}


else if (clicked && gui_point_in_rect(min_bx, min_by, min_bsize, min_bsize, mx, my))
{

gui_cursor_erase();

gui_window_minimize(slot);

continue;

}


else if (clicked && gui_point_in_rect(max_bx, max_by, max_bsize, max_bsize, mx, my))
{

if (!maximized)
{

saved_x = win_x; saved_y = win_y; saved_w = win_w; saved_h = win_h;

win_x = 0;

win_y = 0;

win_w = (int)(gfx_width() / (8 * GFX_SCALE));

win_h = (int)(gfx_height() / (8 * GFX_SCALE)) - 2;

maximized = 1;

}
else
{

win_x = saved_x; win_y = saved_y; win_w = saved_w; win_h = saved_h;

maximized = 0;

}

redraw = 1;

was_pressed = 0;

}


if (keyboard_available())
{

char c = keyboard_getchar();


if (c == '\n')
{


char echoed[TERM_INPUT_MAX + 4];

echoed[0] = '$';

echoed[1] = ' ';

int ei = 2, si = 0;

while (input_buf[si] != 0 && ei < TERM_INPUT_MAX + 2)
{

echoed[ei++] = input_buf[si++];

}

echoed[ei] = 0;

term_push_line(lines, &line_count, echoed);


if (mk_strcmp(input_buf, "exit") == 0)
{

gui_cursor_erase();

gui_window_close(slot);

break;

}


if (term_open_app(input_buf))
{
    input_buf[0] = 0;
    redraw = 1;
    continue;
}

static char output[TERM_OUTPUT_CAPTURE];

run_lines = lines;
run_count = &line_count;
run_x = win_x; run_y = win_y; run_w = win_w; run_h = win_h; run_max = maximized;

console_redirect_start(output, sizeof(output));
console_redirect_hooks(term_live_refresh, term_live_clear);

execute_command(input_buf);

console_redirect_hooks(0, 0);
console_redirect_stop();

term_push_block(lines, &line_count, output);


if (mk_strcmp(input_buf, "logout") == 0)
{

gui_cursor_erase();

gui_window_close(slot);

break;

}


input_buf[0] = 0;

redraw = 1;

}
else if (c == '\b')
{

u32 len = mk_strlen(input_buf);

if (len > 0)
{

input_buf[len - 1] = 0;

}

redraw = 1;

}
else if (c != 0)
{

u32 len = mk_strlen(input_buf);

if (len < TERM_INPUT_MAX - 1)
{

input_buf[len] = c;

input_buf[len + 1] = 0;

}

redraw = 1;

}

}


unsigned long frame_start = timer_ticks();

while (timer_ticks() - frame_start < 1)
{
}


}


}
