.syntax unified
.arm
.global _start
_start:
 mov r3,#0x02500000
 ldr r4,=16000000
 mov r5,#0
1:
 subs r4,r4,#1
 beq normal
 ldr r7,[r3,#20]
 tst r7,#1
 beq 1b
 ldr r7,[r3]
 and r7,r7,#255
 cmp r7,#33
 bne 2f
 ldr r8,=0x54463439
 cmp r5,r8
 ldreq r2,=0x41700000
 ldreq pc,=0x41500000
 ldr r8,=0x54465553
 cmp r5,r8
 ldreq r2,=0x41730000
 ldreq pc,=0x41740000
2:
 orr r5,r7,r5,lsl #8
 b 1b
normal:
 ldr pc,=0x41000000
.ltorg
