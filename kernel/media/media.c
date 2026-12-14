#include "media.h"

#include "../../boot/installer/installer.h"
#include "../../filesystem/file.h"
#include "../../filesystem/inode.h"
#include "../../libc/string.h"
#include "../../security/permission.h"
#include "../../security/user.h"

void console_write(const char* text);

typedef struct
{
    char name[MEDIA_NAME_LEN];
    u32 sector;                 /* relatif au debut du pack */
    u32 size;
} __attribute__((packed)) media_entry_t;

typedef struct
{
    u32 magic;                  /* "MKMP" */
    u32 version;
    u32 count;
    u32 module_sector;
    u32 module_size;
    u32 reserved[3];
    media_entry_t entries[MEDIA_PAK_ENTRIES];
} __attribute__((packed)) media_pak;

#define MEDIA_PAK_MAGIC 0x504D4B4Du
#define PAK_HEADER_SECTORS 8

static union
{
    media_pak pak;
    u8 raw[PAK_HEADER_SECTORS * 512];
} g_header;

static const media_api* g_api;
static volatile int g_busy;
static const char* g_error = "";

static int pak_load(void)
{
    if (g_header.pak.magic == MEDIA_PAK_MAGIC)
    {
        return 0;
    }

    if (installer_read_boot_sectors(MEDIA_PAK_LBA, PAK_HEADER_SECTORS, g_header.raw) != 0
        || g_header.pak.magic != MEDIA_PAK_MAGIC || g_header.pak.version != 1
        || g_header.pak.count > MEDIA_PAK_ENTRIES)
    {
        g_header.pak.magic = 0;
        g_error = "pack media absent du disque de demarrage";
        return -1;
    }

    return 0;
}

/* Meme lecture du CMOS que le double buffering (graphics.c). */
static u64 ram_bytes(void)
{
    u8 lo, hi;

    asm volatile("outb %0, %1" : : "a"((u8)0x34), "Nd"((u16)0x70));
    asm volatile("inb %1, %0" : "=a"(lo) : "Nd"((u16)0x71));
    asm volatile("outb %0, %1" : : "a"((u8)0x35), "Nd"((u16)0x70));
    asm volatile("inb %1, %0" : "=a"(hi) : "Nd"((u16)0x71));

    return 16ULL * 1024 * 1024 + (((u64)hi << 8) | lo) * 65536ULL;
}

static int module_load(void)
{
    if (g_api)
    {
        return 0;
    }

    if (ram_bytes() < MEDIA_RAM_NEEDED)
    {
        g_error = "FFmpeg demande au moins 256 Mo de RAM (QEMU : -m 256M)";
        return -1;
    }

    if (pak_load() != 0)
    {
        return -1;
    }

    u32 size = g_header.pak.module_size;

    if (size < sizeof(media_header) || size > MEDIA_LOAD_MAX)
    {
        g_error = "module FFmpeg absent (media/ffmpeg.mod)";
        return -1;
    }

    if (installer_read_boot_sectors(MEDIA_PAK_LBA + g_header.pak.module_sector,
                                    (size + 511) / 512, (u8*)MEDIA_LOAD_ADDR) != 0)
    {
        g_error = "erreur de lecture du module FFmpeg";
        return -1;
    }

    const media_header* h = (const media_header*)MEDIA_LOAD_ADDR;

    if (h->magic != MEDIA_MAGIC || h->abi != MEDIA_ABI
        || h->image_end < MEDIA_LOAD_ADDR || h->bss_end < h->image_end
        || h->bss_end > MEDIA_LOAD_ADDR + MEDIA_LOAD_MAX)
    {
        g_error = "module FFmpeg invalide ou d'une autre version";
        return -1;
    }

    for (u8* p = (u8*)h->image_end; p < (u8*)h->bss_end; p++)
    {
        *p = 0;
    }

    g_api = h->entry();

    return 0;
}

/*
    FFmpeg utilise bien plus de pile que les 16 Ko d'un thread : chaque
    appel au module se fait sur sa pile dediee (1 Mo).
*/
typedef struct
{
    int (*fn)(void*);
    void* arg;
} stack_call;

static int call_on_media_stack(int (*fn)(void*), void* arg)
{
    u64 result;
    u64 top = MEDIA_STACK_ADDR + MEDIA_STACK_SIZE;

    asm volatile(
        "mov %%rsp, %%r12\n\t"
        "mov %[top], %%rsp\n\t"
        "call *%[fn]\n\t"
        "mov %%r12, %%rsp\n\t"
        : "=a"(result), "+D"(arg)
        : [fn] "r"(fn), [top] "r"(top)
        : "r12", "rcx", "rdx", "rsi", "r8", "r9", "r10", "r11", "cc", "memory");

    return (int)result;
}

typedef struct
{
    const u8* data;
    u64 size;
    media_info* info;
} open_args;

typedef struct
{
    media_chunk* chunk;
    int w, h, bytes;
} next_args;

static int do_open(void* p)
{
    open_args* a = (open_args*)p;
    return g_api->open(a->data, a->size, a->info);
}

static int do_next(void* p)
{
    next_args* a = (next_args*)p;
    return g_api->next(a->chunk, a->w, a->h, a->bytes);
}

static int do_close(void* p)
{
    (void)p;
    g_api->close();
    return 0;
}

static int claim(void)
{
    u64 flags;
    int ok;

    asm volatile("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    ok = !g_busy;
    g_busy = 1;

    if (flags & 0x200)
    {
        asm volatile("sti" : : : "memory");
    }

    return ok;
}

/* Copie le fichier en RAM ; renvoie sa taille, 0 si introuvable. */
static u64 load_file(const char* name)
{
    u8* dest = (u8*)MEDIA_FILE_ADDR;

    if (pak_load() == 0)
    {
        for (u32 i = 0; i < g_header.pak.count; i++)
        {
            const media_entry_t* e = &g_header.pak.entries[i];

            if (mk_strncmp(e->name, name, MEDIA_NAME_LEN) != 0)
            {
                continue;
            }

            if (e->size > MEDIA_FILE_MAX - 512
                || installer_read_boot_sectors(MEDIA_PAK_LBA + e->sector, (e->size + 511) / 512, dest) != 0)
            {
                g_error = "lecture du fichier impossible";
                return 0;
            }

            return e->size;
        }
    }

    user* u = user_get_current();
    inode* node = inode_find((char*)name);

    if (node && !node->deleted && !node->is_directory
        && (!u || check_permission((int)u->id, PERMISSION_READ)))
    {
        u32 size = file_read_bin((char*)name, dest, MEDIA_FILE_MAX);

        if (size > 0)
        {
            return size;
        }
    }

    g_error = "fichier introuvable ou vide (liste : ffmpeg)";
    return 0;
}

int media_open(const char* name, media_info* info)
{
    if (!claim())
    {
        g_error = "FFmpeg est deja utilise (fermez le lecteur)";
        return -1;
    }

    if (module_load() == 0)
    {
        open_args a;
        a.data = (const u8*)MEDIA_FILE_ADDR;
        a.size = load_file(name);
        a.info = info;

        if (a.size > 0)
        {
            if (call_on_media_stack(do_open, &a) == 0)
            {
                return 0;
            }

            g_error = g_api->last_error();
            call_on_media_stack(do_close, (void*)0);
        }
    }

    g_busy = 0;
    return -1;
}

int media_next(media_chunk* chunk, int max_w, int max_h, int bytes_per_pixel)
{
    next_args a = { chunk, max_w, max_h, bytes_per_pixel };
    int result = call_on_media_stack(do_next, &a);

    if (result < 0)
    {
        g_error = g_api->last_error();
    }

    return result;
}

void media_close(void)
{
    if (g_busy && g_api)
    {
        call_on_media_stack(do_close, (void*)0);
    }

    g_busy = 0;
}

const char* media_error(void)
{
    return g_error;
}

const char* media_version(void)
{
    if (!claim())
    {
        return g_api ? g_api->version() : (const char*)0;
    }

    int failed = module_load();
    g_busy = 0;

    return failed ? (const char*)0 : g_api->version();
}

void media_write_number(u64 value)
{
    char digits[24];
    int i = 23;

    digits[i] = 0;

    do
    {
        digits[--i] = (char)('0' + value % 10);
        value /= 10;
    }
    while (value > 0);

    console_write(&digits[i]);
}

void media_list(void)
{
    if (pak_load() != 0)
    {
        console_write(g_error);
        console_write("\n");
        return;
    }

    for (u32 i = 0; i < g_header.pak.count; i++)
    {
        char name[MEDIA_NAME_LEN + 1];
        mk_memcpy(name, g_header.pak.entries[i].name, MEDIA_NAME_LEN);
        name[MEDIA_NAME_LEN] = 0;

        console_write("  ");
        console_write(name);
        console_write("  (");
        media_write_number((g_header.pak.entries[i].size + 1023) / 1024);
        console_write(" Ko)\n");
    }
}

void cmd_ffmpeg(void)
{
    const char* version = media_version();

    if (!version)
    {
        console_write(g_error);
        console_write("\n");
        return;
    }

    console_write("FFmpeg ");
    console_write(version);
    console_write(" (module natif MikeaOS)\n");
    console_write("ffprobe <fichier> : informations\n");
    console_write("ffplay <fichier>  : lecture\n");
    console_write("Fichiers :\n");
    media_list();
}

static void write_field(const char* label, u64 value, const char* unit)
{
    console_write(label);
    media_write_number(value);
    console_write(unit);
}

void cmd_ffprobe(const char* name)
{
    static media_info info;

    if (media_open(name, &info) != 0)
    {
        console_write(g_error);
        console_write("\n");
        return;
    }

    console_write("Format : ");
    console_write(info.format);
    console_write("\n");

    if (info.duration_ms >= 0)
    {
        write_field("Duree  : ", (u64)info.duration_ms / 1000, ".");
        write_field("", (u64)info.duration_ms % 1000 / 100, " s\n");
    }

    if (info.has_video)
    {
        console_write("Video  : ");
        console_write(info.vcodec);
        write_field(", ", (u64)info.width, "x");
        write_field("", (u64)info.height, "");

        if (info.fps_x100 > 0)
        {
            write_field(", ", (u64)(info.fps_x100 + 50) / 100, " images/s");
        }

        console_write("\n");
    }

    if (info.has_audio)
    {
        console_write("Audio  : ");
        console_write(info.acodec);
        write_field(", ", (u64)info.sample_rate, " Hz, ");
        write_field("", (u64)info.channels, " canal(aux)\n");
    }

    media_close();
}
