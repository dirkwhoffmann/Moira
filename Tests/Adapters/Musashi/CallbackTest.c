// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

/* Callback test for the Musashi adapter
 *
 * This program is linked twice: Against Musashi and against Moira's Musashi
 * adapter. It runs a couple of small 68k programs and prints every callback
 * the CPU makes, together with the CPU state at the end of each program. The
 * test passes if both executables print the same log.
 *
 * Program space and data space are separate memories (the CPU selects them
 * via the function code callback). The exception vectors live in data space,
 * the code in program space.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m68k.h"

// Registration functions that m68k.h doesn't declare
void m68k_set_cmpild_instr_callback(void (*callback)(unsigned int, int));
void m68k_set_rte_instr_callback(void (*callback)(void));


//
// Memory
//

static unsigned char prog[0x10000];         // Program space
static unsigned char data[0x10000];         // Data space
static unsigned int fc;                     // Value of the function code pins

static const char *scenario = "";
static int counter;                         // Counts callback invocations within a scenario

// I/O ports in data space (addresses $FFFFxx)
#define PORT_LOG        0xF0                // Logs the written value
#define PORT_IRQ        0xF2                // Sets the interrupt level
#define PORT_END_SLICE  0xF6                // Ends the timeslice

static int isPort(unsigned int addr) { return (addr & 0xFFFF00) == 0xFFFF00; }
static int isProgram(void) { return fc & 2; }

static unsigned int peek8(unsigned int addr) { return (isProgram() ? prog : data)[addr & 0xFFFF]; }

static void portWrite(unsigned int addr, unsigned int value)
{
    switch (addr & 0xFF) {

        case PORT_LOG:          printf("%s: log %u\n", scenario, value); break;
        case PORT_IRQ:          m68k_set_irq(value); break;
        case PORT_END_SLICE:    printf("%s: end timeslice\n", scenario); m68k_end_timeslice(); break;
        default:                printf("%s: unknown port %x\n", scenario, addr); break;
    }
}

static void poke8(unsigned int addr, unsigned int value)
{
    if (isProgram()) { printf("%s: write to program space %x\n", scenario, addr); return; }
    if (isPort(addr)) return;
    data[addr & 0xFFFF] = (unsigned char)value;
}

unsigned int m68k_read_memory_8(unsigned int addr) { return peek8(addr); }
unsigned int m68k_read_memory_16(unsigned int addr) { return peek8(addr) << 8 | peek8(addr + 1); }
unsigned int m68k_read_memory_32(unsigned int addr) { return m68k_read_memory_16(addr) << 16 | m68k_read_memory_16(addr + 2); }
unsigned int m68k_read_disassembler_16(unsigned int addr) { return prog[addr & 0xFFFF] << 8 | prog[(addr + 1) & 0xFFFF]; }
unsigned int m68k_read_disassembler_32(unsigned int addr) { return m68k_read_disassembler_16(addr) << 16 | m68k_read_disassembler_16(addr + 2); }

void m68k_write_memory_8(unsigned int addr, unsigned int value)
{
    if (isPort(addr)) portWrite(addr, value & 0xFF);
    poke8(addr, value);
}

void m68k_write_memory_16(unsigned int addr, unsigned int value)
{
    if (isPort(addr)) { portWrite(addr, value & 0xFFFF); return; }
    poke8(addr, value >> 8);
    poke8(addr + 1, value);
}

void m68k_write_memory_32(unsigned int addr, unsigned int value)
{
    m68k_write_memory_16(addr, value >> 16);
    m68k_write_memory_16(addr + 2, value & 0xFFFF);
}

// The Musashi copy in ThirdParty reads the reset vectors via these functions (from supervisor program space)
int read_sp_on_reset(void) { fc = 6; return (int)m68k_read_memory_32(0); }
int read_pc_on_reset(void) { fc = 6; return (int)m68k_read_memory_32(4); }


//
// Callbacks
//

static int intAck(int level)
{
    printf("%s: int ack %d\n", scenario, level);

    switch (level) {

        case 4:  return 0x40;                           // User vector
        case 5:  return (int)M68K_INT_ACK_SPURIOUS;     // Spurious interrupt
        default: return (int)M68K_INT_ACK_AUTOVECTOR;   // Autovector
    }
}

static void bkptAck(unsigned int value) { printf("%s: bkpt ack %u\n", scenario, value); }
static void resetInstr(void) { printf("%s: reset\n", scenario); }
static void cmpildInstr(unsigned int value, int reg) { printf("%s: cmpild %08x d%d\n", scenario, value, reg); }
static void rteInstr(void) { printf("%s: rte\n", scenario); }

// The first TAS is rejected, the following ones are accepted
static int tasInstr(void)
{
    printf("%s: tas\n", scenario);
    return counter++ > 0;
}

// 1st call: handled, 2nd call: exception, 3rd call: redirected to $1100, then: exception
static int illgInstr(int opcode)
{
    printf("%s: illegal %04x pc %x\n", scenario, opcode, m68k_get_reg(NULL, M68K_REG_PC));

    switch (counter++) {

        case 0:  return 1;
        case 2:  m68k_set_reg(M68K_REG_PC, 0x1100); return 1;
        default: return 0;
    }
}

// TRAP #3: handled, TRAP #5: redirected to $1100, others: exception
static int trapInstr(int trap)
{
    printf("%s: trap %d pc %x\n", scenario, trap, m68k_get_reg(NULL, M68K_REG_PC));

    switch (trap) {

        case 3:  return 1;
        case 5:  m68k_set_reg(M68K_REG_PC, 0x1100); return 1;
        default: return 0;
    }
}

static void pcChanged(unsigned int pc) { printf("%s: pc changed %x\n", scenario, pc); }
static void setFc(unsigned int value) { fc = value; }
static void instrHook(unsigned int pc) { printf("%s: hook %x\n", scenario, pc); }


//
// Test programs
//

typedef struct {

    const char *name;
    unsigned int cpuType;
    const unsigned short *code;
    int words;

} Program;

// Writes a word into program space
static void put16(unsigned int addr, unsigned int value)
{
    prog[addr & 0xFFFF] = (unsigned char)(value >> 8);
    prog[(addr + 1) & 0xFFFF] = (unsigned char)value;
}

/* Sets up the memory. The reset vectors point to the code at $1000. Each
 * exception vector N points to a handler at $3000 + 16 * N that writes N to
 * the log port and returns. The handlers of exceptions caused by an
 * instruction that would be executed again skip that instruction. The
 * handlers of interrupts clear the interrupt level. The handler of TRAP #15
 * returns in supervisor mode.
 */
static void setup(const Program *p)
{
    memset(prog, 0, sizeof(prog));
    memset(data, 0, sizeof(data));

    // Reset vectors (program space)
    put16(0, 0x0000); put16(2, 0x8000);
    put16(4, 0x0000); put16(6, 0x1000);

    for (unsigned int v = 2; v < 256; v++) {

        unsigned int handler = 0x3000 + 16 * v;

        // Exception vector (data space)
        data[4 * v + 2] = (unsigned char)(handler >> 8);
        data[4 * v + 3] = (unsigned char)handler;

        put16(handler, 0x31FC); put16(handler + 2, v); put16(handler + 4, 0xFF00 | PORT_LOG);  // MOVE.W #v,$FFF0.W
        handler += 6;

        if (v == 4 || v == 8 || v == 10 || v == 11) {
            put16(handler, 0x54AF); put16(handler + 2, 0x0002);                                // ADDQ.L #2,2(A7)
            handler += 4;
        }
        if ((v >= 24 && v <= 31) || v == 0x40) {
            put16(handler, 0x31FC); put16(handler + 2, 0); put16(handler + 4, 0xFF00 | PORT_IRQ); // MOVE.W #0,$FFF2.W
            handler += 6;
        }
        if (v == 47) {
            put16(handler, 0x3EBC); put16(handler + 2, 0x2700);                                // MOVE.W #$2700,(A7)
            handler += 4;
        }
        put16(handler, 0x4E73);                                                                // RTE
    }

    // Code
    for (int i = 0; i < p->words; i++) put16(0x1000 + 2 * i, p->code[i]);

    // Code at $1100 (the target of redirections): MOVEQ #9,D4, STOP #$2700
    put16(0x1100, 0x7809); put16(0x1102, 0x4E72); put16(0x1104, 0x2700);

    // Data
    data[0x2000] = 0x12;
}

static void dumpState(void)
{
    printf("%s:", scenario);
    for (int r = M68K_REG_D0; r <= M68K_REG_A7; r++) printf(" %08x", m68k_get_reg(NULL, (m68k_register_t)r));
    printf("\n%s: pc %08x sr %04x usp %08x isp %08x\n", scenario,
           m68k_get_reg(NULL, M68K_REG_PC), m68k_get_reg(NULL, M68K_REG_SR),
           m68k_get_reg(NULL, M68K_REG_USP), m68k_get_reg(NULL, M68K_REG_ISP));

    unsigned int sum = 0;
    for (int i = 0; i < 0x10000; i++) sum = sum * 31 + data[i];
    printf("%s: data %08x\n", scenario, sum);
}

static void start(const Program *p)
{
    scenario = p->name;
    counter = 0;

    printf("\n%s:\n", scenario);
    setup(p);

    m68k_set_cpu_type(p->cpuType);
    m68k_pulse_reset();
}

static void run(const Program *p, int slices)
{
    start(p);
    for (int i = 0; i < slices; i++) m68k_execute(10000);
    dumpState();
}


//
// Programs
//

#define PROGRAM(name, type, code) { name, type, code, (int)(sizeof(code) / sizeof(code[0])) }

// TAS, CMPI.L #<data>,Dn, RTE, RESET and RTE in user mode
static const unsigned short misc[] = {

    0x41F8, 0x2000,                     // $1000: LEA     $2000.W,A0
    0x4AD0,                             // $1004: TAS     (A0)          (rejected)
    0x4AD0,                             // $1006: TAS     (A0)
    0x1210,                             // $1008: MOVE.B  (A0),D1
    0x7605,                             // $100A: MOVEQ   #5,D3
    0x0C83, 0x1122, 0x3344,             // $100C: CMPI.L  #$11223344,D3
    0x0C90, 0x0000, 0x0001,             // $1012: CMPI.L  #1,(A0)
    0x0C43, 0x0005,                     // $1018: CMPI.W  #5,D3
    0x4E40,                             // $101C: TRAP    #0
    0x4E70,                             // $101E: RESET
    0x46FC, 0x0000,                     // $1020: MOVE    #$0000,SR
    0x4E73,                             // $1024: RTE                   (privilege violation)
    0x4E4F,                             // $1026: TRAP    #15           (back to supervisor mode)
    0x4E72, 0x2700                      // $1028: STOP    #$2700
};

// Illegal instructions
static const unsigned short illegal[] = {

    0x4AFC,                             // $1000: ILLEGAL               (handled)
    0x7407,                             // $1002: MOVEQ   #7,D2
    0x4AFC,                             // $1004: ILLEGAL               (exception)
    0x4AFC,                             // $1006: ILLEGAL               (redirected)
    0x4E71,                             // $1008: NOP
};

// Line A and line F instructions
static const unsigned short lineAF[] = {

    0xA000,                             // $1000: Line A
    0xF000,                             // $1002: Line F
    0x4E72, 0x2700                      // $1004: STOP    #$2700
};

// TRAP instructions
static const unsigned short trap[] = {

    0x4E43,                             // $1000: TRAP    #3            (handled)
    0x7401,                             // $1002: MOVEQ   #1,D2
    0x4E44,                             // $1004: TRAP    #4            (exception)
    0x4E45,                             // $1006: TRAP    #5            (redirected)
    0x4E71                              // $1008: NOP
};

// Interrupts. The program raises the interrupt and waits for it with STOP. (Musashi only checks for
// interrupts when m68k_execute() is called or the status register changes. Moira samples the IPL
// pins like the real CPU, which may delay an interrupt by an instruction.)
static const unsigned short irq[] = {

    0x31FC, 0x0003, 0xFFF2,             // $1000: MOVE.W  #3,$FFF2.W    (autovector)
    0x4E72, 0x2000,                     // $1006: STOP    #$2000
    0x46FC, 0x2700,                     // $100A: MOVE    #$2700,SR
    0x31FC, 0x0004, 0xFFF2,             // $100E: MOVE.W  #4,$FFF2.W    (user vector)
    0x4E72, 0x2000,                     // $1014: STOP    #$2000
    0x46FC, 0x2700,                     // $1018: MOVE    #$2700,SR
    0x31FC, 0x0005, 0xFFF2,             // $101C: MOVE.W  #5,$FFF2.W    (spurious)
    0x4E72, 0x2000,                     // $1022: STOP    #$2000
    0x4E72, 0x2700,                     // $1026: STOP    #$2700        (the host raises an NMI)
    0x7E07,                             // $102A: MOVEQ   #7,D7
    0x4E72, 0x2700                      // $102C: STOP    #$2700
};

// Runs the interrupt program. When the CPU waits at $1026, the host raises an NMI.
static void testIrq(void)
{
    Program p = PROGRAM("irq", M68K_CPU_TYPE_68000, irq);
    start(&p);

    int raised = 0;
    for (int i = 0; i < 10; i++) {

        m68k_execute(10000);

        if (!raised && m68k_get_reg(NULL, M68K_REG_PC) == 0x102A) {

            printf("%s: nmi\n", scenario);
            m68k_set_irq(7);
            raised = 1;
        }
    }
    dumpState();
}

// Interrupts that are raised before the program starts
static const unsigned short virq[] = {

    0x4E72, 0x2000,                     // $1000: STOP    #$2000
    0x7E01,                             // $1004: MOVEQ   #1,D7
    0x4E72, 0x2700                      // $1006: STOP    #$2700
};

// Changes of the program counter
static const unsigned short flow[] = {

    0x6002,                             // $1000: BRA.S   $1004
    0x4E71,                             // $1002: NOP
    0x4EF9, 0x0000, 0x100C,             // $1004: JMP     $100C.L
    0x4E71,                             // $100A: NOP
    0x6100, 0x0012,                     // $100C: BSR.W   $1020
    0x7201,                             // $1010: MOVEQ   #1,D1
    0x51C9, 0xFFFE,                     // $1012: DBRA    D1,$1012
    0x4E72, 0x2700,                     // $1016: STOP    #$2700
    0x4E71, 0x4E71, 0x4E71, 0x4E71,     // $101A: NOP (4x)
    0x4EB9, 0x0000, 0x1030,             // $1020: JSR     $1030.L
    0x4E75,                             // $1026: RTS
    0x4E71, 0x4E71, 0x4E71, 0x4E71,     // $1028: NOP (4x)
    0x4E75                              // $1030: RTS
};

// A 32-bit branch (68020)
static const unsigned short flow020[] = {

    0x60FF, 0x0000, 0x0006,             // $1000: BRA.L   $1008
    0x4E71,                             // $1006: NOP
    0x4E72, 0x2700                      // $1008: STOP    #$2700
};

// BKPT
static const unsigned short bkpt[] = {

    0x484B,                             // $1000: BKPT    #3
    0x4E72, 0x2700                      // $1002: STOP    #$2700
};

// Timeslices
static const unsigned short slices[] = {

    0x7001,                             // $1000: MOVEQ   #1,D0
    0x5280,                             // $1002: ADDQ.L  #1,D0
    0x31FC, 0x0001, 0xFFF6,             // $1004: MOVE.W  #1,$FFF6.W    (end timeslice)
    0x5280,                             // $100A: ADDQ.L  #1,D0
    0x4E72, 0x2700                      // $100C: STOP    #$2700
};

static void testTimeslices(void)
{
    Program p = PROGRAM("slices", M68K_CPU_TYPE_68000, slices);
    start(&p);

    // Runs until the timeslice is ended
    m68k_execute(10000);
    printf("%s: d0 %u\n", scenario, m68k_get_reg(NULL, M68K_REG_D0));

    // Saves the context
    void *context = malloc(m68k_context_size());
    m68k_get_context(context);
    printf("%s: context d0 %u pc %x\n", scenario,
           m68k_get_reg(context, M68K_REG_D0), m68k_get_reg(context, M68K_REG_PC));

    // Runs until STOP
    m68k_execute(10000);
    printf("%s: d0 %u\n", scenario, m68k_get_reg(NULL, M68K_REG_D0));

    // A halted CPU consumes the timeslice
    m68k_pulse_halt();
    printf("%s: halted cycles %d\n", scenario, m68k_execute(1000));

    // Restores the context and runs again until STOP
    m68k_set_context(context);
    printf("%s: restored d0 %u pc %x\n", scenario, m68k_get_reg(NULL, M68K_REG_D0), m68k_get_reg(NULL, M68K_REG_PC));
    m68k_execute(10000);
    printf("%s: d0 %u\n", scenario, m68k_get_reg(NULL, M68K_REG_D0));
    free(context);

    dumpState();
}

static void testVirq(void)
{
    Program p = PROGRAM("virq", M68K_CPU_TYPE_68000, virq);
    start(&p);

    m68k_set_virq(2, 1);
    m68k_set_virq(5, 1);
    m68k_set_virq(5, 0);
    printf("%s: virq %u %u %u\n", scenario, m68k_get_virq(2), m68k_get_virq(5), m68k_get_virq(6));

    for (int i = 0; i < 4; i++) m68k_execute(10000);
    dumpState();
}

int main(void)
{
    m68k_init();

    m68k_set_int_ack_callback(intAck);
    m68k_set_bkpt_ack_callback(bkptAck);
    m68k_set_reset_instr_callback(resetInstr);
    m68k_set_cmpild_instr_callback(cmpildInstr);
    m68k_set_rte_instr_callback(rteInstr);
    m68k_set_tas_instr_callback(tasInstr);
    m68k_set_illg_instr_callback(illgInstr);
    m68k_set_trap_instr_callback(trapInstr);
    m68k_set_pc_changed_callback(pcChanged);
    m68k_set_fc_callback(setFc);
    m68k_set_instr_hook_callback(instrHook);

    Program programs[] = {

        PROGRAM("misc", M68K_CPU_TYPE_68000, misc),
        PROGRAM("illegal", M68K_CPU_TYPE_68000, illegal),
        PROGRAM("lineaf", M68K_CPU_TYPE_68000, lineAF),
        PROGRAM("trap", M68K_CPU_TYPE_68000, trap),
        PROGRAM("flow", M68K_CPU_TYPE_68000, flow),
        PROGRAM("flow020", M68K_CPU_TYPE_68020, flow020),
        PROGRAM("bkpt000", M68K_CPU_TYPE_68000, bkpt),
        PROGRAM("bkpt010", M68K_CPU_TYPE_68010, bkpt),
        PROGRAM("bkpt020", M68K_CPU_TYPE_68020, bkpt),
    };

    for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) run(&programs[i], 10);

    testIrq();
    testVirq();
    testTimeslices();

    return 0;
}
