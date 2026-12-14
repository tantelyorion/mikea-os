; ============================================================
;
;              Mikea OS Kernel Entry
;
;              Architecture : x86_64
;              Language    : Assembly (NASM)
;
;              Developer :
;              Tantely Orion
;
;              Version :
;              Mikea OS 0.3.0
;
; ============================================================


[BITS 64]


global _start
extern __bss_start
extern __bss_end


extern kernel_start



section .text



; ============================================================
; Kernel Entry Point
; ============================================================


_start:

    cli

    ; Correctif (affichage/execution sous QEMU) : kernel.bin est
    ; produit par "objcopy -O binary", qui N'INCLUT PAS la section
    ; .bss (NOBITS). Rien n'initialisait donc a zero les variables
    ; statiques non initialisees (curseur, drapeaux, etats des
    ; pilotes...) : elles contenaient ce que la RAM contenait deja
    ; a cet endroit. On efface le BSS ici, AVANT de configurer la
    ; pile (qui est elle-meme dans le BSS).

    lea rdi,[rel __bss_start]
    lea rcx,[rel __bss_end]
    sub rcx,rdi
    xor eax,eax
    cld
    rep stosb

    ; --------------------------------------------------------
    ; Initialisation des segments
    ; --------------------------------------------------------


    mov ax,0x10

    mov ds,ax
    mov es,ax
    mov ss,ax



    ; --------------------------------------------------------
    ; Initialiser la pile Kernel
    ; --------------------------------------------------------


    lea rsp,[rel stack_top]


    ; Alignement 16 bytes obligatoire ABI x86_64

    and rsp,-16



    ; --------------------------------------------------------
    ; Effacer direction flag
    ; --------------------------------------------------------


    cld



    ; --------------------------------------------------------
    ; Appel du kernel C
    ;
    ; Fonction :
    ;
    ; void kernel_start();
    ;
    ; --------------------------------------------------------


    ; Activer x87/SSE (module multimedia FFmpeg). Le noyau reste
    ; compile avec -mno-sse ; l'etat est sauvegarde par thread.
    mov rax,cr0
    and rax,~(1 << 2)           ; CR0.EM = 0
    and rax,~(1 << 3)           ; CR0.TS = 0
    or rax,(1 << 1) | (1 << 5)  ; CR0.MP, CR0.NE
    mov cr0,rax
    mov rax,cr4
    or rax,(1 << 9) | (1 << 10) ; CR4.OSFXSR, CR4.OSXMMEXCPT
    mov cr4,rax
    fninit

    call kernel_start



; ============================================================
; Si le kernel retourne
; ============================================================


kernel_halt:


    cli


.halt_loop:


    hlt

    jmp .halt_loop






; ============================================================
; Kernel Stack
; ============================================================


section .bss



align 16



stack_bottom:


resb 16384


stack_top: