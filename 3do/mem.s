; MK3 3DO port: word-wise memcpy (the library one copies bytes, and the floor
; code copies ~27 KB from unaligned sources every frame)
        AREA    |C$$code|, CODE, READONLY
        EXPORT  sci_memcpy
sci_memcpy
        STMFD   sp!, {r0, r4-r11, lr}
        CMP     r2, #8
        BLT     tail
dalign  TST     r0, #3
        BEQ     daligned
        LDRB    r3, [r1], #1
        STRB    r3, [r0], #1
        SUB     r2, r2, #1
        B       dalign
daligned
        ANDS    r12, r1, #3
        BNE     misal
al32    CMP     r2, #32
        BLT     al4
        LDMIA   r1!, {r3-r9, lr}
        STMIA   r0!, {r3-r9, lr}
        SUB     r2, r2, #32
        B       al32
al4     CMP     r2, #4
        BLT     tail
        LDR     r3, [r1], #4
        STR     r3, [r0], #4
        SUB     r2, r2, #4
        B       al4
misal                                   ; big-endian: next word = (w0 << 8k) | (w1 >> (32-8k))
        BIC     r1, r1, #3
        MOV     r12, r12, LSL #3
        RSB     lr, r12, #32
        LDR     r3, [r1], #4
m16     CMP     r2, #16
        BLT     mloop
        LDMIA   r1!, {r4-r7}
        MOV     r8, r3, LSL r12
        ORR     r8, r8, r4, LSR lr
        MOV     r9, r4, LSL r12
        ORR     r9, r9, r5, LSR lr
        MOV     r10, r5, LSL r12
        ORR     r10, r10, r6, LSR lr
        MOV     r11, r6, LSL r12
        ORR     r11, r11, r7, LSR lr
        STMIA   r0!, {r8-r11}
        MOV     r3, r7
        SUB     r2, r2, #16
        B       m16
mloop   CMP     r2, #4
        BLT     mdone
        LDR     r4, [r1], #4
        MOV     r5, r3, LSL r12
        ORR     r5, r5, r4, LSR lr
        STR     r5, [r0], #4
        MOV     r3, r4
        SUB     r2, r2, #4
        B       mloop
mdone   SUB     r1, r1, #4
        ADD     r1, r1, r12, LSR #3
tail    SUBS    r2, r2, #1
        LDRGEB  r3, [r1], #1
        STRGEB  r3, [r0], #1
        BGT     tail
        LDMFD   sp!, {r0, r4-r11, pc}

        END
