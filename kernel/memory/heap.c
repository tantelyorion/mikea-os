#include "heap.h"



/*
    ============================================================
    CORRECTIF CRITIQUE
    ============================================================

    HEAP_START valait auparavant 0x100000 -- exactement
    KERNEL_BASE dans linker.ld, l'adresse physique OU LE NOYAU
    LUI-MEME EST CHARGE (.text/.rodata/.data/.bss). Le tas
    demarrait donc au tout debut de l'image du noyau en cours
    d'execution, pas apres. Des le premier mk_malloc() (le test
    memoire de kernel_start(), quelques lignes apres
    heap_init()), l'ecriture "MIKEA OS" partait droit dans le
    code/donnees du noyau -- une corruption memoire quasi
    immediate et non deterministe, bien avant meme d'atteindre
    le shell.

    Le tas doit commencer APRES la fin de l'image chargee du
    noyau. "__kernel_end" est deja fourni par linker.ld
    (section .bss finale) : on s'en sert ici comme point de
    depart reel, aligne sur une frontiere de page (4096
    octets) par simple hygiene (pas une obligation stricte
    pour ce tas, mais evite tout partage de page avec le
    noyau).
*/

extern u8 __kernel_end;


#define HEAP_SIZE 0x100000


/*
    En-tete place devant chaque bloc alloue.
    Les blocs liberes restent dans la liste et sont
    reutilises (first-fit) au lieu d'etre perdus.
*/

typedef struct block_header
{

    u32 size;

    int free;

    struct block_header* next;

} __attribute__((aligned(16))) block_header;



static u8* heap_pointer;

static u8* heap_start;

static u8* heap_end;

static block_header* block_list;



void heap_init()
{

    u64 raw = (u64)&__kernel_end;

    /* Aligne vers le haut sur une frontiere de 4096 octets. */

    u64 aligned = (raw + 0xFFF) & ~((u64)0xFFF);

    heap_start = (u8*)aligned;

    heap_pointer = heap_start;

    heap_end = heap_start + HEAP_SIZE;

    block_list = (void*)0;

}



/*
    La liste est triee par adresse (block_list = premier bloc), ce qui
    permet de fusionner deux blocs libres voisins. Le multitache est
    preemptif (le timer appelle thread_yield()) : les operations sur
    la liste se font interruptions masquees.
*/
static u64 heap_lock(void)
{
    u64 flags;
    asm volatile("pushfq; pop %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void heap_unlock(u64 flags)
{
    if (flags & 0x200)
    {
        asm volatile("sti" : : : "memory");
    }
}

#define HEAP_ALIGN 16u

static void* heap_alloc_locked(u32 size)
{
    block_header* last = (void*)0;

    for (block_header* b = block_list; b; b = b->next)
    {
        last = b;

        if (!b->free || b->size < size)
        {
            continue;
        }

        /* Decoupe : le reste redevient un bloc libre. */
        if (b->size - size >= sizeof(block_header) + HEAP_ALIGN)
        {
            block_header* rest = (block_header*)((u8*)(b + 1) + size);
            rest->size = b->size - size - (u32)sizeof(block_header);
            rest->free = 1;
            rest->next = b->next;
            b->size = size;
            b->next = rest;
        }

        b->free = 0;
        return (void*)(b + 1);
    }

    u32 total = (u32)sizeof(block_header) + size;

    if (total > (u32)(heap_end - heap_pointer))
    {
        return (void*)0;
    }

    block_header* block = (block_header*)heap_pointer;
    heap_pointer += total;
    block->size = size;
    block->free = 0;
    block->next = (void*)0;

    if (last)
    {
        last->next = block;
    }
    else
    {
        block_list = block;
    }

    return (void*)(block + 1);
}

void* mk_malloc(u32 size)
{
    /* Le test de borne vient AVANT l'arrondi pour eviter tout debordement. */
    if (size == 0 || size > HEAP_SIZE - sizeof(block_header) - HEAP_ALIGN)
    {
        return (void*)0;
    }

    size = (size + HEAP_ALIGN - 1) & ~(HEAP_ALIGN - 1);

    u64 flags = heap_lock();
    void* result = heap_alloc_locked(size);
    heap_unlock(flags);

    return result;
}

void mk_free(void* ptr)
{
    if (ptr == (void*)0)
    {
        return;
    }

    u64 flags = heap_lock();

    block_header* prev = (void*)0;

    for (block_header* b = block_list; b; prev = b, b = b->next)
    {
        if ((void*)(b + 1) != ptr)
        {
            continue;
        }

        b->free = 1;

        if (b->next && b->next->free)
        {
            b->size += (u32)sizeof(block_header) + b->next->size;
            b->next = b->next->next;
        }

        if (prev && prev->free)
        {
            prev->size += (u32)sizeof(block_header) + b->size;
            prev->next = b->next;
        }

        break;
    }

    heap_unlock(flags);
}


/*
====================================================
HEAP STATS (voir heap.h)
====================================================
*/


void heap_stats(u32* used_out, u32* total_out)
{

if (total_out != (void*)0)
{

*total_out = HEAP_SIZE;

}


if (used_out == (void*)0)
{

return;

}


u32 used = 0;

block_header* current = block_list;

while (current != (void*)0)
{

if (!current->free)
{

used += current->size;

}

current = current->next;

}


*used_out = used;

}
