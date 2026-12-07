; SPDX-License-Identifier: MIT
; Copyright (c) 2026 Kyle Tucker. See LICENSE.
; chkstk_msvc.asm - the stack probe Microsoft's x64 compiler calls for frames over 4 KiB (MSVC builds only; GCC's,
; ___chkstk_ms, is in rt.c). The same as rt.c's: in rax the frame's size; every 4 KiB page between the stack
; pointer and the frame's end is touched in turn, so the guard page grows the stack in order; no register changes
; (the caller moves the stack pointer itself).

.code

__chkstk PROC
    push    rcx
    push    rax
    cmp     rax, 1000h
    lea     rcx, [rsp + 24]
    jb      last
probe:
    sub     rcx, 1000h
    or      qword ptr [rcx], 0
    sub     rax, 1000h
    cmp     rax, 1000h
    ja      probe
last:
    sub     rcx, rax
    or      qword ptr [rcx], 0
    pop     rax
    pop     rcx
    ret
__chkstk ENDP

END
