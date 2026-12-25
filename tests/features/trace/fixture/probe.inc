%macro ASM_SAVE 1
%%retry:
        push    %1
        jc      %%retry
        call    asmHelper
%endmacro
%define ASM_WIDE(a, b) \
        (a + b)
%assign ASM_STEP 4

struc AsmBlock
.size:  resq 1
endstruc

asmBuffer times 64 db 0
