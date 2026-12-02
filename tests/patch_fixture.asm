option casemap:none

.code
PUBLIC hx_fixture_site
PUBLIC hx_fixture_leaf_poll

hx_fixture_site PROC FRAME
    .endprolog
    mov eax, 1
    ret
hx_fixture_site ENDP

; Explicit leaf-poll ABI: RCX points to {int64 hold, int64 inFlight}.
; No shadow space, stack/nonvolatile changes, SIMD, or external calls.
hx_fixture_leaf_poll PROC FRAME
    .endprolog
    lock inc qword ptr [rcx+8]
poll_wait:
    pause
    cmp qword ptr [rcx], 0
    jne poll_wait
    lock dec qword ptr [rcx+8]
    ret
hx_fixture_leaf_poll ENDP

END
