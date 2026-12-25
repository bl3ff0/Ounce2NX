/* o2n-local. The helper process of o2n/lend.h: position-independent, no
   writable memory of its own but its heap and its thread's local region.
   Never run in the runtime's process: copied into the new one. */
    .section .rodata.o2n_lend_stub, "a"
    .balign 16
    .global o2n_lend_stub
    .global o2n_lend_params
    .global o2n_lend_stub_end
o2n_lend_stub:
    adr     x19, o2n_lend_params
    mrs     x21, tpidrro_el0
    mov     x23, #0             /* piece */
    mov     w25, #0             /* its handle */
    ldr     x1, [x19]
    svc     #0x01               /* SetHeapSize: w0 result, x1 the heap */
    mov     w22, w0
    mov     x20, x1
    adr     x1, 9f
    svc     #0x1F               /* ConnectToNamedPort: w1 the session */
    cbnz    w0, 5f
    mov     w24, w1
1:  mov     w25, #0
    ldr     w10, [x19, #8]
    cmp     w23, w10
    b.hs    2f                  /* after the last piece: a request the
                                   runtime never answers */
    cbnz    w22, 2f
    mov     x1, x20
    add     x9, x19, #16
    ldr     x26, [x9, x23, lsl #3]
    mov     x2, x26
    mov     w3, #0
    svc     #0x15               /* CreateTransferMemory: w1 the handle */
    mov     w22, w0
    cbnz    w0, 2f
    mov     w25, w1
    add     x20, x20, x26
2:  mov     w9, #4              /* a request, four data words, one handle */
    str     w9, [x21]
    mov     w9, #4
    orr     w9, w9, #0x80000000
    str     w9, [x21, #4]
    mov     w9, #2
    str     w9, [x21, #8]
    str     w25, [x21, #12]
    str     w23, [x21, #16]
    str     w22, [x21, #20]
    str     wzr, [x21, #24]
    str     wzr, [x21, #28]
    mov     w0, w24
    svc     #0x21               /* SendSyncRequest: fails once the runtime is
                                   gone, however it ended */
    cbnz    w0, 5f
    cbz     w25, 3f
    mov     w0, w25
    svc     #0x16               /* CloseHandle */
3:  add     x23, x23, #1
    b       1b
5:  svc     #0x07               /* ExitProcess: its memory goes back */
    b       5b
9:  .asciz  "o2nlend"
    .balign 16
o2n_lend_params:
    .quad   0                   /* heap bytes */
    .quad   0                   /* pieces */
    .fill   8, 8, 0             /* their sizes */
o2n_lend_stub_end:
