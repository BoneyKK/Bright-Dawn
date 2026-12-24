@ The code Bright Dawn puts where the DS main processor's BIOS would be.
@
@ This is not Nintendo's BIOS and contains none of it. It is the small part of
@ a BIOS that has to run as code on the processor, because the program's own
@ code runs in the middle of it: the interrupt entry and the three calls that
@ wait for an interrupt (the program's interrupt handler), and the three
@ calls that unpack data they get from functions of the program. Every other
@ BIOS call is done natively (src/nds/bios.cpp) and never comes here.
@
@ Assembled for address 0xFFFF0000.
        .syntax unified
        .arm
        .text
vectors:
        b       unexpected              @ 00  reset
        b       unexpected              @ 04  undefined instruction
        b       call_entry              @ 08  software interrupt
        b       unexpected              @ 0C  prefetch abort
        b       unexpected              @ 10  data abort
        b       unpack_entry            @ 14  (unused by the processor: the calls that unpack)
        b       interrupt_entry         @ 18  interrupt
        b       unexpected              @ 1C  fast interrupt

@ Nothing should arrive here. An undefined instruction stops the run with
@ this address in the report.
unexpected:
        .word   0xE7F000F0

@ --- An interrupt ---------------------------------------------------------
@ IRQ mode, interrupts masked, lr = where to return + 4. The program keeps
@ the address of its handler in the last word of the data memory; it is
@ called as a function, and may use r0-r3 and r12.
interrupt_entry:
        stmdb   sp!, {r0-r3, r12, lr}
        mrc     p15, 0, r0, c9, c1, 0   @ where the data memory is...
        mov     r0, r0, lsr #12
        mov     r0, r0, lsl #12
        add     r0, r0, #0x4000         @ ...and where it ends
        add     lr, pc, #0              @ the handler returns to the ldmia
        ldr     pc, [r0, #-4]
        ldmia   sp!, {r0-r3, r12, lr}
        subs    pc, lr, #4

@ --- A BIOS call that waits -------------------------------------------------
@ Supervisor mode, interrupts masked, lr = the instruction after the call.
@ The call runs in System mode, on the caller's stack and with interrupts as
@ the caller had them.
call_entry:
        stmdb   sp!, {r11, r12, lr}
        ldrb    r12, [lr, #-2]          @ the call's number, in both instruction sets
        mrs     r11, spsr
        stmdb   sp!, {r11}
        and     r11, r11, #0x80
        orr     r11, r11, #0x1F
        msr     cpsr_c, r11
        stmdb   sp!, {lr}
        cmp     r12, #6
        bleq    halt
        cmp     r12, #5
        moveq   r0, #1                  @ VBlankIntrWait is IntrWait(1, 1)
        moveq   r1, #1
        moveq   r12, #4
        cmp     r12, #4
        bleq    interrupt_wait
call_done:
        ldmia   sp!, {lr}
        mov     r12, #0xD3
        msr     cpsr_c, r12
        ldmia   sp!, {r11}
        msr     spsr_fc, r11
        ldmia   sp!, {r11, r12, lr}
        movs    pc, lr

@ Halt (6): sleep until an enabled interrupt is requested.
halt:
        mov     r0, #0
        mcr     p15, 0, r0, c7, c0, 4
        mov     r12, #0                 @ not 4, 5 or 6: nothing more to do
        bx      lr

@ IntrWait (4): r0 = 1 to discard what was already flagged, r1 = the
@ interrupts to wait for. The program's handler records each interrupt it
@ has dealt with in the word before its own address; this waits until one of
@ the wanted ones is recorded there, and clears it.
@
@ As on the console's main processor, r0 = 0 does not return at once when a
@ wanted interrupt is already recorded: at least one interrupt is waited for.
@
@ The call turns the interrupt master switch on (GBATEK: "forcefully sets
@ IME=1").
interrupt_wait:
        stmdb   sp!, {r4, r5, lr}
        mov     r5, r1
        mrc     p15, 0, r4, c9, c1, 0
        mov     r4, r4, lsr #12
        mov     r4, r4, lsl #12
        add     r4, r4, #0x4000         @ the record is at [r4, #-8]
        mov     r2, #0x04000000
        mov     r3, #1
        str     r3, [r2, #0x208]        @ the master switch is turned on
        cmp     r0, #0
        beq     1f
        mrs     r12, cpsr               @ discard: clear the wanted ones,
        orr     r3, r12, #0x80          @ with interrupts masked meanwhile
        msr     cpsr_c, r3
        ldr     r2, [r4, #-8]
        bic     r2, r2, r5
        str     r2, [r4, #-8]
        msr     cpsr_c, r12
1:      mov     r0, #0
        mcr     p15, 0, r0, c7, c0, 4   @ sleep; the interrupt is taken on waking
        mrs     r12, cpsr
        orr     r3, r12, #0x80
        msr     cpsr_c, r3
        ldr     r2, [r4, #-8]
        ands    r3, r2, r5
        bicne   r2, r2, r5
        strne   r2, [r4, #-8]
        msr     cpsr_c, r12             @ (the control field only: the flags stay)
        beq     1b
        mov     r12, #0
        ldmia   sp!, {r4, r5, pc}

@ --- The BIOS calls that unpack what the program hands them -------------------
@ LZ77UnCompVram (0x12), HuffUnComp (0x13) and RLUnCompVram (0x15). Entered as
@ call_entry is, but at an address of its own, so that the code above stays
@ where it was.
unpack_entry:
        stmdb   sp!, {r11, r12, lr}
        ldrb    r12, [lr, #-2]
        mrs     r11, spsr
        stmdb   sp!, {r11}
        and     r11, r11, #0x80
        orr     r11, r11, #0x1F
        msr     cpsr_c, r11
        stmdb   sp!, {lr}
        bl      unpack
        b       call_done

@ r0 = source, r1 = destination, r2 = a value for the program's "open" (for
@ HuffUnComp a buffer of up to 0x200 bytes, which the tree is put in), r3 =
@ the addresses of five functions of the program, ARM or Thumb:
@   +0   open(source, destination, value): the data's first word, which holds
@        the unpacked size in its top 24 bits, or a negative number to give up
@   +4   close(source): a negative number is an error; 0 for no such function
@   +8   the byte at source;  +12 not used;  +16  the word at source
@ Returns the unpacked size, or the error. (GBATEK, "NDS/DSi Decompression
@ Callbacks".)
@
@ While at work: r4 = source, r5 = destination, r6 = bytes still to be written,
@ r7 = the functions, r8 = what waits to be written. The stack stays aligned
@ to 8 bytes for the program's functions.
unpack:
        stmdb   sp!, {r4-r11, lr}
        mov     r4, r0
        mov     r5, r1
        mov     r10, r2
        mov     r7, r3
        mov     r11, r12                @ the call's number
        mov     r8, #0
        ldr     r12, [r7]
        blx     r12
        cmp     r0, #0
        ldmialt sp!, {r4-r11, pc}
        mov     r6, r0, lsr #8
        add     r4, r4, #4
        stmdb   sp!, {r0, r6}           @ the first word and the size
        cmp     r11, #0x13
        beq     huffman
        cmp     r11, #0x15
        beq     run_length

@ A byte of eight flags, then for each: 0, a byte as it is; 1, a run copied
@ from earlier in the result (two bytes: length - 3 and distance - 1).
lz77:
        cmp     r6, #0
        beq     flush
        bl      get_byte
        mov     r9, r0, lsl #24
        mov     r10, #8
1:      movs    r9, r9, lsl #1
        bcs     2f
        bl      get_byte
        bl      put_byte
        b       4f
2:      bl      get_byte
        mov     r11, r0
        bl      get_byte
        and     r1, r11, #15
        orr     r1, r0, r1, lsl #8
        mov     r3, r11, lsr #4
        add     r3, r3, #3
3:      sub     r0, r5, r1              @ (at distance 1 this can be a byte that
        ldrb    r0, [r0, #-1]           @ still waits in r8: as on the console,
        bl      put_byte                @ what memory held before is read)
        subs    r3, r3, #1
        cmpne   r6, #0
        bne     3b
4:      cmp     r6, #0
        beq     flush
        subs    r10, r10, #1
        bne     1b
        b       lz77

@ A flag byte: bit 7 set, one byte repeated (its low 7 bits) + 3 times; clear,
@ that many + 1 bytes as they are.
run_length:
        cmp     r6, #0
        beq     flush
        bl      get_byte
        and     r9, r0, #0x7F
        tst     r0, #0x80
        beq     2f
        add     r9, r9, #3
        bl      get_byte
        mov     r10, r0
1:      mov     r0, r10
        bl      put_byte
        subs    r9, r9, #1
        cmpne   r6, #0
        bne     1b
        b       run_length
2:      add     r9, r9, #1
3:      bl      get_byte
        bl      put_byte
        subs    r9, r9, #1
        cmpne   r6, #0
        bne     3b
        b       run_length

@ The tree (its size byte, then its nodes), then the codes in words, highest
@ bit first. The result is put together from its lowest bits up and written
@ in words.
@ r9 = codes, r10 = the tree, r11 = the node, as an offset from r10.
huffman:
        bl      get_byte
        strb    r0, [r10]
        mov     r9, r0, lsl #1          @ (size + 1) * 2 bytes, this one included
        add     r9, r9, #1
        mov     r11, #1
1:      bl      get_byte
        strb    r0, [r10, r11]
        add     r11, r11, #1
        subs    r9, r9, #1
        bne     1b
        ldr     r0, [sp]
        and     r0, r0, #15             @ bits in a unit of data
        str     r0, [sp]
        mov     r11, #1                 @ the root
        mov     r8, #0x80000000         @ this bit falls out when the word is full
2:      cmp     r6, #0
        ble     close
        ldr     r12, [r7, #16]
        mov     r0, r4
        add     r4, r4, #4
        blx     r12
        mov     r9, r0
        ldr     r2, [sp]
        rsb     r12, r2, #32
        mov     r3, #32
3:      ldrb    r0, [r10, r11]
        and     r1, r0, #0x3F
        bic     r11, r11, #1
        add     r11, r11, r1, lsl #1
        add     r11, r11, #2
        movs    r9, r9, lsl #1
        addcs   r11, r11, #1
        movcs   r0, r0, lsl #1          @ bit 7 (6 for the second child): data follows
        tst     r0, #0x80
        beq     4f
        ldrb    r0, [r10, r11]
        mov     r11, #1
        movs    r8, r8, lsr r2
        orr     r8, r8, r0, lsl r12
        bcc     4f
        str     r8, [r5], #4
        mov     r8, #0x80000000
        subs    r6, r6, #4
        ble     close
4:      subs    r3, r3, #1
        bne     3b
        b       2b

@ The next byte of the data, in r0. Changes r0-r3 and r12.
get_byte:
        stmdb   sp!, {r12, lr}
        ldr     r12, [r7, #8]
        mov     r0, r4
        add     r4, r4, #1
        blx     r12
        and     r0, r0, #0xFF
        ldmia   sp!, {r12, pc}

@ Puts the byte in r0 out, in halves of a word, as video memory needs it: every
@ first byte waits in r8 for the second.
put_byte:
        tst     r5, #1
        moveq   r8, r0
        orrne   r8, r8, r0, lsl #8
        strhne  r8, [r5, #-1]
        add     r5, r5, #1
        sub     r6, r6, #1
        bx      lr

@ An odd size leaves a byte waiting. It is written with the byte that is
@ already there after it. (What a console does then is not known here; the
@ documentation asks for sizes that are multiples of four.)
flush:
        tst     r5, #1
        ldrbne  r0, [r5]
        orrne   r8, r8, r0, lsl #8
        strhne  r8, [r5, #-1]
close:
        ldr     r12, [r7, #4]
        mov     r0, #0
        cmp     r12, #0
        movne   r0, r4
        blxne   r12
        ldmia   sp!, {r1, r2}
        cmp     r0, #0
        movge   r0, r2
        ldmia   sp!, {r4-r11, pc}
