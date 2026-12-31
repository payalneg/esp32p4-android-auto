/* SPL leaves UART0 already configured. No writes to storage or MMIO.
 * Only exact "TF49!" during the bounded window selects the stock kernel.
 * The original kernel and r0..r2 remain unchanged on normal boot. */
.syntax unified
.arm
.global _start
_start:
    ldr r3, =0x02500000
    ldr r4, =16000000
    adr r5, token
    mov r6, #0
poll:
    subs r4,r4,#1
    beq normal
    ldr r7,[r3,#20]
    tst r7,#1
    beq poll
    ldr r7,[r3]
    and r7,r7,#255
    ldrb r8,[r5,r6]
    cmp r7,r8
    movne r6,#0
    bne poll
    add r6,r6,#1
    cmp r6,#5
    bne poll
    ldr r2,=0x41700000
    ldr r9,=0x41500000
    bx r9
normal:
    ldr r9,=0x41000000
    bx r9
token:
    .ascii "TF49!"
    .align 2
    .ltorg
