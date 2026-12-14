/*
    Couche d'adaptation : ce que FFmpeg/musl attendent d'un systeme
    d'exploitation, sans aucun appel systeme.

    - allocateur sur le tas fixe MEDIA_HEAP_ADDR ;
    - errno de musl : bloc "par thread" installe par media_entry() ;
    - abort()/exit() : retour a l'appelant (longjmp) au lieu d'arreter ;
    - le reste (E/S, horloge, environnement) renvoie "indisponible".
*/
#include <errno.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "media/module/media_api.h"

/* ---------------------------------------------------------------- tas --- */

typedef struct block
{
    size_t size;                /* octets utiles */
    size_t free;
    struct block* next;         /* ordre des adresses */
    struct block* prev;
    unsigned char pad[32];      /* en-tete de 64 octets : donnees alignees 64 */
} block;

static block* heap_head;

static void heap_reset(void)
{
    heap_head = (block*)MEDIA_HEAP_ADDR;
    heap_head->size = MEDIA_HEAP_SIZE - sizeof(block);
    heap_head->free = 1;
    heap_head->next = 0;
    heap_head->prev = 0;
}

static void split(block* b, size_t size)
{
    if (b->size - size < sizeof(block) + 64)
    {
        return;
    }
    block* rest = (block*)((unsigned char*)(b + 1) + size);
    rest->size = b->size - size - sizeof(block);
    rest->free = 1;
    rest->prev = b;
    rest->next = b->next;
    if (rest->next)
    {
        rest->next->prev = rest;
    }
    b->next = rest;
    b->size = size;
}

static void merge_next(block* b)
{
    block* n = b->next;
    if (n && n->free)
    {
        b->size += sizeof(block) + n->size;
        b->next = n->next;
        if (b->next)
        {
            b->next->prev = b;
        }
    }
}

void* malloc(size_t size)
{
    if (!heap_head)
    {
        heap_reset();
    }
    if (size > MEDIA_HEAP_SIZE)
    {
        errno = ENOMEM;
        return 0;
    }
    size = size ? (size + 63) & ~(size_t)63 : 64;

    for (block* b = heap_head; b; b = b->next)
    {
        if (b->free && b->size >= size)
        {
            split(b, size);
            b->free = 0;
            return b + 1;
        }
    }
    errno = ENOMEM;
    return 0;
}

void free(void* p)
{
    if (!p)
    {
        return;
    }
    block* b = (block*)p - 1;
    b->free = 1;
    merge_next(b);
    if (b->prev && b->prev->free)
    {
        merge_next(b->prev);
    }
}

void* calloc(size_t n, size_t size)
{
    if (size && n > MEDIA_HEAP_SIZE / size)
    {
        return 0;
    }
    void* p = malloc(n * size);
    if (p)
    {
        memset(p, 0, n * size);
    }
    return p;
}

void* realloc(void* p, size_t size)
{
    if (!p)
    {
        return malloc(size);
    }
    block* b = (block*)p - 1;
    if (size <= b->size)
    {
        return p;
    }
    void* q = malloc(size);
    if (q)
    {
        memcpy(q, p, b->size);
        free(p);
    }
    return q;
}

/* Tous les blocs sont alignes sur 64 octets, ce qui couvre FFmpeg sans AVX-512. */
int posix_memalign(void** out, size_t align, size_t size)
{
    if (align > 64)
    {
        return EINVAL;
    }
    void* p = malloc(size);
    if (!p)
    {
        return ENOMEM;
    }
    *out = p;
    return 0;
}

void* memalign(size_t align, size_t size)
{
    void* p = 0;
    return posix_memalign(&p, align, size) == 0 ? p : 0;
}

void* aligned_alloc(size_t align, size_t size)
{
    return memalign(align, size);
}

/* ------------------------------------------------ erreurs fatales -------- */

jmp_buf media_panic_env;
int media_panic_armed;

_Noreturn static void media_panic(void)
{
    if (media_panic_armed)
    {
        longjmp(media_panic_env, 1);
    }
    for (;;)
    {
        __asm__ volatile("hlt");
    }
}

_Noreturn void abort(void) { media_panic(); }
_Noreturn void exit(int code) { (void)code; media_panic(); }
_Noreturn void _Exit(int code) { (void)code; media_panic(); }
_Noreturn void __assert_fail(const char* e, const char* f, int l, const char* fn)
{
    (void)e; (void)f; (void)l; (void)fn;
    media_panic();
}

/* --------------------------------------------------- services absents ---- */

char* getenv(const char* n) { (void)n; return 0; }
int isatty(int fd) { (void)fd; return 0; }
int usleep(useconds_t us) { (void)us; return 0; }
long sysconf(int n) { (void)n; return -1; }
int clock_gettime(clockid_t c, struct timespec* t) { (void)c; t->tv_sec = 0; t->tv_nsec = 0; return 0; }
int __clock_gettime(clockid_t c, struct timespec* t) { return clock_gettime(c, t); }
time_t time(time_t* t) { if (t) { *t = 0; } return 0; }

/* ------------------------------------------- appels systeme de musl ------ */
/*
    Definis ici, ces symboles empechent l'editeur de liens de prendre les
    versions de musl, qui executeraient "syscall". FFmpeg les reference
    (fichiers, horloge, memoire mappee) mais le module n'en a pas besoin :
    tout passe par la memoire. media/build_ffmpeg.sh verifie qu'aucun
    appel systeme ne subsiste.
*/
#define NOSYS(ret, name, value) ret nosys_##name(void) __asm__(#name); ret nosys_##name(void) { errno = ENOSYS; return value; }

NOSYS(int, open, -1)
NOSYS(int, fcntl, -1)
NOSYS(int, socket, -1)
NOSYS(long, lseek, -1)
NOSYS(long, __lseek, -1)
NOSYS(int, fstat, -1)
NOSYS(int, stat, -1)
NOSYS(int, lstat, -1)
NOSYS(int, fstatat, -1)
NOSYS(int, __fstat, -1)
NOSYS(int, __fstatat, -1)
NOSYS(void*, fopen, 0)
NOSYS(void*, fdopen, 0)
NOSYS(void*, __fdopen, 0)
NOSYS(void*, opendir, 0)
NOSYS(void*, readdir, 0)
NOSYS(unsigned, getuid, 0)
NOSYS(void*, mmap, (void*)-1)
NOSYS(void*, __mmap, (void*)-1)
NOSYS(int, munmap, -1)
NOSYS(int, __munmap, -1)
NOSYS(const char*, __map_file, 0)
NOSYS(long, __syscall_cp_c, -ENOSYS)

/* Flux stdio : rien n'est jamais ecrit ni lu. */
size_t __stdio_write(FILE* f, const unsigned char* b, size_t n) { (void)f; (void)b; return n; }
size_t __stdio_read(FILE* f, unsigned char* b, size_t n) { (void)f; (void)b; (void)n; return 0; }
int __stdio_close(FILE* f) { (void)f; return 0; }

/* Un seul thread : les verrous ne servent a rien. */
void __lock(volatile int* l) { (void)l; }
void __unlock(volatile int* l) { (void)l; }
int __lockfile(FILE* f) { (void)f; return 0; }
void __unlockfile(FILE* f) { (void)f; }

/* Allocations internes de musl : meme tas. */
void* __libc_malloc(size_t n) { return malloc(n); }
void* __libc_malloc_impl(size_t n) { return malloc(n); }
void* __libc_calloc(size_t n, size_t s) { return calloc(n, s); }
void* __libc_realloc(void* p, size_t n) { return realloc(p, n); }
void __libc_free(void* p) { free(p); }
