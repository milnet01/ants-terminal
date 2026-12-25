; asmProbe is named in this comment only here.
%include "probe.inc"
        extern  asmHelper, asmOther:function
        global  asmProbe

        section .rodata
asmText:  db "asmProbe; not a comment", 0
          db 1
asmLen    equ $ - asmText

        section .text
; Reads one block.
asmProbe:
        push    rbx
        ASM_SAVE rdi
.again:
        call    asmHelper wrt ..plt
        dec     rbx
        jnz     .again
        mov     rcx, asmLen
        ret                     ; asmProbe ends here

; Two calls and a tail jump.
asmUser:
        call    asmProbe
        lea     rdi, [rel asmProbe]
        call    [rel asmProbe]
        jmp     short asmProbe
