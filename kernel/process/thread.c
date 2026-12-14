#include "thread.h"

#include "../memory/heap.h"



/*
    extern : implementee en assembleur dans
    context_switch.asm. Sauvegarde le contexte du
    thread courant et restaure celui du suivant.
*/

extern void context_switch(u64** old_sp_store, u64* new_sp);



static thread threads[MAX_THREAD];

static u32 thread_count = 0;


/* thread actuellement elu par le round-robin */

static u32 current_index = 0;

static thread* running_thread = 0;


/*
    Thread "noyau" implicite : represente le contexte
    d'origine (celui qui existait avant tout thread_create),
    utilise comme point de depart du round-robin.
*/

static thread kernel_thread;



/*
    Point d'entree commun a tous les threads crees par
    thread_create(). Appele via "ret" a la fin du premier
    context_switch() vers ce thread.
*/

void thread_trampoline()
{

/*
    Correctif stabilite (course rare, clavier fige) :
    context_switch() (context_switch.asm) ne sauvegarde/
    restaure que les registres callee-saved (rbp, rbx,
    r12-r15) -- jamais le registre RFLAGS et donc jamais le
    bit IF (interruptions CPU). Seul un iretq restaure IF.

    thread_trampoline() est atteint par un simple "ret" a la
    fin du tout premier context_switch() vers un thread donne
    (voir thread_create()), jamais par un iretq. Deux chemins
    peuvent declencher ce premier switch :

    1. L'appel cooperatif direct depuis scheduler_run()
       (kernel/process/scheduler.c) : IF vaut deja 1 (irq_enable()
       a ete appelee plus tot), et n'est pas touche par ce chemin
       -- correct.

    2. Une preemption par le timer (IRQ0) qui arriverait par pur
       hasard de timing juste apres thread_create() et juste
       avant que scheduler_run() n'appelle lui-meme thread_yield()
       une premiere fois : dans ce cas le switch a lieu depuis
       l'interieur de irq_handler(), atteint via une "interrupt
       gate" (voir kernel/cpu/idt.c, GATE(...,0x8E)) qui a
       automatiquement mis IF a 0 en entrant. Ce thread
       demarrerait alors avec les interruptions desactivees
       en permanence -- plus aucune frappe clavier (IRQ1) ni
       aucune preemption ulterieure, un gel silencieux et
       difficile a reproduire.

    On force donc explicitement IF a 1 ici, au tout debut de
    tout nouveau thread, quel que soit le chemin par lequel il
    a ete lance. Sans effet si IF valait deja 1 (cas normal).
*/

asm volatile("sti");


thread* self = running_thread;


if (self && self->function)
{

self->function();

}


if (self)
{

self->state = THREAD_TERMINATED;

self->active = 0;

}


/*
    Un thread termine ne doit jamais "tomber" dans du
    code arbitraire : on cede indefiniment le CPU aux
    threads restants.
*/

while (1)
{

thread_yield();

}

}



/* Image fxsave "propre" : FCW = 0x037F, MXCSR = 0x1F80. */
static void fpu_reset_area(u8* area)
{
    for (int i = 0; i < 512; i++)
    {
        area[i] = 0;
    }

    area[0] = 0x7F;
    area[1] = 0x03;
    area[24] = 0x80;
    area[25] = 0x1F;
}


void thread_init()
{


for (int i = 0; i < MAX_THREAD; i++)
{

threads[i].active = 0;

threads[i].state = THREAD_TERMINATED;

}


thread_count = 0;

current_index = 0;


kernel_thread.id = 0;

kernel_thread.active = 1;

kernel_thread.state = THREAD_RUNNING;

kernel_thread.function = (void*)0;

kernel_thread.stack_base = (void*)0;

kernel_thread.stack_pointer = (void*)0;


running_thread = &kernel_thread;


}



thread* thread_create(
void (*function)()
)
{


/*
    Les emplacements des threads termines (fenetres fermees) sont
    reutilises, avec leur pile. Sans cela, chaque ouverture
    d'application consommait un thread et 16 Ko de tas pour toujours :
    apres une soixantaine d'ouvertures, plus rien ne se lancait.
*/
u32 index = thread_count;

for (u32 i = 0; i < thread_count; i++)
{
    if (!threads[i].active && &threads[i] != running_thread)
    {
        index = i;
        break;
    }
}

if (index >= MAX_THREAD)
{

return 0;

}


thread* t = &threads[index];


t->id = index + 1;

t->function = function;

t->active = 1;

t->state = THREAD_READY;


if (index == thread_count || t->stack_base == 0)
{
    t->stack_base = (u8*)mk_malloc(THREAD_STACK_SIZE);
}


if (t->stack_base == 0)
{

/* Plus de memoire disponible pour ce thread. */

t->active = 0;

return 0;

}


u64* sp = (u64*)(((u64)(t->stack_base + THREAD_STACK_SIZE)) & ~(u64)0xF);

/* Marge : apres le 'ret' vers thread_trampoline, rsp doit valoir 8 (mod 16), comme apres un 'call'. */
sp -= 1;
*sp = 0;


/*
    On construit une pile initiale que context_switch()
    saura "depiler" comme si le thread avait deja ete
    interrompu une premiere fois : 6 registres callee-saved
    (mis a zero) puis une adresse de retour qui pointe vers
    thread_trampoline().
*/

sp -= 1;
*sp = (u64)thread_trampoline;   /* adresse de retour (ret) */

sp -= 1; *sp = 0; /* rbp */
sp -= 1; *sp = 0; /* rbx */
sp -= 1; *sp = 0; /* r12 */
sp -= 1; *sp = 0; /* r13 */
sp -= 1; *sp = 0; /* r14 */
sp -= 1; *sp = 0; /* r15 */


t->stack_pointer = sp;

fpu_reset_area(t->fpu);

if (index == thread_count)
{
    thread_count++;
}


return t;


}



thread* thread_current()
{

return running_thread;

}



static void thread_yield_locked()
{


if (thread_count == 0)
{

/* Aucun thread cree : rien a ordonnancer. */

return;

}


thread* previous = running_thread;


/*
    Recherche round-robin du prochain thread actif et
    non termine, en repartant juste apres celui en cours.
*/

u32 tries = 0;

thread* next = 0;


while (tries < thread_count)
{

current_index = (current_index + 1) % thread_count;

thread* candidate = &threads[current_index];


if (candidate->active && candidate->state != THREAD_TERMINATED)
{

next = candidate;

break;

}


tries++;

}


if (next == 0 || next == previous)
{

/* Aucun autre thread pret : on continue sur place. */

return;

}


if (previous && previous->state != THREAD_TERMINATED)
{

previous->state = THREAD_READY;

}


next->state = THREAD_RUNNING;

running_thread = next;


/*
    kernel_thread possede elle aussi un champ
    stack_pointer (initialise a 0) : context_switch()
    le remplit lui-meme via "mov [rdi], rsp" au premier
    appel, donc aucun cas particulier n'est necessaire.
*/

asm volatile("fxsave64 (%0)" : : "r"(previous->fpu) : "memory");

asm volatile("fxrstor64 (%0)" : : "r"(next->fpu));

context_switch(&previous->stack_pointer, next->stack_pointer);


}


/*
    Correctif (blocages/affichage corrompu sous QEMU) : thread_yield()
    est appele a la fois depuis le gestionnaire du minuteur (IRQ0,
    interruptions deja masquees) ET depuis du code ordinaire
    (scheduler_run, boucles du bureau) avec interruptions ACTIVES.
    Dans ce second cas, un tic du minuteur survenant entre le choix du
    prochain thread et context_switch() relancait thread_yield() au
    milieu de la premiere, corrompant running_thread et les piles.
    On masque donc les interruptions pendant toute la commutation et on
    restaure ensuite l'etat d'origine du drapeau IF.
*/
void thread_yield()
{
    u64 flags;
    asm volatile("pushfq; pop %0; cli" : "=r"(flags) : : "memory");

    thread_yield_locked();

    if (flags & 0x200)
    {
        asm volatile("sti" : : : "memory");
    }
}
