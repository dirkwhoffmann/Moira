// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

/* Musashi adapter
 *
 * This file implements the C API of the Musashi emulator (m68k.h) on top of
 * Moira. Applications written for Musashi replace m68kcpu.c, m68kops.c,
 * m68kdasm.c and m68kfpu.c by this file and link against the moira_musashi
 * library. Their m68kconf.h is used as is: The file is compiled as part of
 * the application and evaluates the options and callback macros the same
 * way Musashi does.
 *
 * Moira is compiled with a fixed configuration (see CMakeLists.txt). Most
 * notably, the interface functions are not virtual. They are defined in this
 * file and forward the memory accesses and events to the Musashi callbacks.
 */

#include "Moira.h"
#include "m68k.h"

#include <cstddef>
#include <cstring>

using namespace MOIRA_NAMESPACE;

static_assert(!MOIRA_VIRTUAL_API, "The adapter defines the interface functions directly");
static_assert(MOIRA_NOTIFY_PC, "The adapter needs didChangePC() for the PC changed callback");


//
// Callbacks
//

namespace {

// Callbacks that are registered with the m68k_set_..._callback() functions
struct Callbacks {

    int  (*intAck)(int level);
    void (*bkptAck)(unsigned int data);
    void (*resetInstr)(void);
    void (*cmpildInstr)(unsigned int value, int reg);
    void (*rteInstr)(void);
    int  (*tasInstr)(void);
    int  (*illgInstr)(int opcode);
    int  (*trapInstr)(int trap);
    void (*pcChanged)(unsigned int pc);
    void (*setFc)(unsigned int fc);
    void (*instrHook)(unsigned int pc);
};

int  defaultIntAck(int) { return int(M68K_INT_ACK_AUTOVECTOR); }
void defaultBkptAck(unsigned int) { }
void defaultResetInstr(void) { }
void defaultCmpildInstr(unsigned int, int) { }
void defaultRteInstr(void) { }
int  defaultTasInstr(void) { return 1; }
int  defaultIllgInstr(int) { return 0; }
int  defaultTrapInstr(int) { return 0; }
void defaultPcChanged(unsigned int) { }
void defaultSetFc(unsigned int) { }
void defaultInstrHook(unsigned int) { }

constexpr Callbacks defaultCallbacks = {

    defaultIntAck, defaultBkptAck, defaultResetInstr, defaultCmpildInstr,
    defaultRteInstr, defaultTasInstr, defaultIllgInstr, defaultTrapInstr,
    defaultPcChanged, defaultSetFc, defaultInstrHook
};

// The state of the adapter that belongs to the CPU context
struct State {

    unsigned int cpuType = M68K_CPU_TYPE_68000;
    unsigned int virqState = 0;

    // Previous program counter and instruction register (M68K_REG_PPC, M68K_REG_IR)
    u32 ppc = 0;
    u16 ir = 0;

    // Set by m68k_pulse_halt(), cleared by m68k_pulse_reset()
    bool halted = false;

    // A program counter set with m68k_set_reg() is applied when execution continues
    bool jumpPending = false;
    u32 jumpTarget = 0;

    // Cycles of the last reset, consumed by the next call to m68k_execute()
    int resetCycles = 0;

    Callbacks callbacks = defaultCallbacks;
};

State state;

// The current timeslice
bool inSlice = false;
i64 sliceStart = 0;
i64 sliceEnd = 0;
i64 lastStart = 0;
i64 lastEnd = 0;

// Set while a memory callback is executed. m68k_pulse_bus_error() is only honored in this case.
int accessDepth = 0;
bool busErrorPending = false;

// Set while the illegal instruction or trap callback runs. m68k_set_reg(M68K_REG_PC) redirects the program.
u32 *handlerPC = nullptr;

// Set while the CPU processes an exception or is redirected from outside. Every change of the program counter is reported then.
bool reportAllJumps = false;

// Instruction bytes for m68k_disassemble_raw()
const unsigned char *rawData = nullptr;
u32 rawBase = 0;

// The CPU
Moira &cpu()
{
    static Moira instance;
    return instance;
}

}

// The callbacks are invoked as Musashi does: Via the macro from m68kconf.h
// (M68K_OPT_SPECIFY_HANDLER), via the registered function (M68K_OPT_ON), or
// not at all (M68K_OPT_OFF).

#if M68K_EMULATE_INT_ACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_INT_ACK(level) M68K_INT_ACK_CALLBACK(level)
#elif M68K_EMULATE_INT_ACK == M68K_OPT_ON
#define CALL_INT_ACK(level) state.callbacks.intAck(level)
#else
#define CALL_INT_ACK(level) int(M68K_INT_ACK_AUTOVECTOR)
#endif

#if M68K_EMULATE_BKPT_ACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_BKPT_ACK(data) M68K_BKPT_ACK_CALLBACK(data)
#elif M68K_EMULATE_BKPT_ACK == M68K_OPT_ON
#define CALL_BKPT_ACK(data) state.callbacks.bkptAck(data)
#else
#define CALL_BKPT_ACK(data)
#endif

#if M68K_EMULATE_RESET == M68K_OPT_SPECIFY_HANDLER
#define CALL_RESET() M68K_RESET_CALLBACK()
#elif M68K_EMULATE_RESET == M68K_OPT_ON
#define CALL_RESET() state.callbacks.resetInstr()
#else
#define CALL_RESET()
#endif

#if M68K_CMPILD_HAS_CALLBACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_CMPILD(value, reg) M68K_CMPILD_CALLBACK(value, reg)
#elif M68K_CMPILD_HAS_CALLBACK == M68K_OPT_ON
#define CALL_CMPILD(value, reg) state.callbacks.cmpildInstr(value, reg)
#else
#define CALL_CMPILD(value, reg)
#endif

#if M68K_RTE_HAS_CALLBACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_RTE() M68K_RTE_CALLBACK()
#elif M68K_RTE_HAS_CALLBACK == M68K_OPT_ON
#define CALL_RTE() state.callbacks.rteInstr()
#else
#define CALL_RTE()
#endif

#if M68K_TAS_HAS_CALLBACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_TAS() M68K_TAS_CALLBACK()
#elif M68K_TAS_HAS_CALLBACK == M68K_OPT_ON
#define CALL_TAS() state.callbacks.tasInstr()
#else
#define CALL_TAS() 1
#endif

#if M68K_ILLG_HAS_CALLBACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_ILLG(opcode) M68K_ILLG_CALLBACK(opcode)
#elif M68K_ILLG_HAS_CALLBACK == M68K_OPT_ON
#define CALL_ILLG(opcode) state.callbacks.illgInstr(opcode)
#else
#define CALL_ILLG(opcode) 0
#endif

#if M68K_TRAP_HAS_CALLBACK == M68K_OPT_SPECIFY_HANDLER
#define CALL_TRAP(trap) M68K_TRAP_CALLBACK(trap)
#elif M68K_TRAP_HAS_CALLBACK == M68K_OPT_ON
#define CALL_TRAP(trap) state.callbacks.trapInstr(trap)
#else
#define CALL_TRAP(trap) 0
#endif

#if M68K_MONITOR_PC == M68K_OPT_SPECIFY_HANDLER
#define CALL_PC_CHANGED(pc) M68K_SET_PC_CALLBACK(pc)
#elif M68K_MONITOR_PC == M68K_OPT_ON
#define CALL_PC_CHANGED(pc) state.callbacks.pcChanged(pc)
#else
#define CALL_PC_CHANGED(pc)
#endif

#if M68K_EMULATE_FC == M68K_OPT_SPECIFY_HANDLER
#define CALL_SET_FC(fc) M68K_SET_FC_CALLBACK(fc)
#elif M68K_EMULATE_FC == M68K_OPT_ON
#define CALL_SET_FC(fc) state.callbacks.setFc(fc)
#else
#define CALL_SET_FC(fc)
#endif

#if M68K_INSTRUCTION_HOOK == M68K_OPT_SPECIFY_HANDLER
#define CALL_INSTR_HOOK(pc) M68K_INSTRUCTION_CALLBACK(pc)
#elif M68K_INSTRUCTION_HOOK == M68K_OPT_ON
#define CALL_INSTR_HOOK(pc) state.callbacks.instrHook(pc)
#else
#define CALL_INSTR_HOOK(pc)
#endif

// With M68K_SEPARATE_READS, program space accesses use the immediate and PC-relative functions
#if M68K_SEPARATE_READS == M68K_OPT_ON
#define READ_8(addr, prog)  ((prog) ? m68k_read_pcrelative_8(addr) : m68k_read_memory_8(addr))
#define READ_16(addr, prog) ((prog) ? m68k_read_immediate_16(addr) : m68k_read_memory_16(addr))
#define READ_32(addr, prog) ((prog) ? m68k_read_immediate_32(addr) : m68k_read_memory_32(addr))
#else
#define READ_8(addr, prog)  m68k_read_memory_8(addr)
#define READ_16(addr, prog) m68k_read_memory_16(addr)
#define READ_32(addr, prog) m68k_read_memory_32(addr)
#endif


//
// Helpers
//

namespace {

// Translates a Musashi CPU type. Returns false for unknown types.
bool translate(unsigned int type, CPUModel &model, CPModel &cp)
{
    cp = CPModel::NONE;

    switch (type) {

        case M68K_CPU_TYPE_68000:   model = CPUModel::M68000; return true;
        case M68K_CPU_TYPE_SCC68070:
        case M68K_CPU_TYPE_68010:   model = CPUModel::M68010; return true;
        case M68K_CPU_TYPE_68EC020: model = CPUModel::M68EC020; return true;
        case M68K_CPU_TYPE_68020:   model = CPUModel::M68020; return true;
        case M68K_CPU_TYPE_68EC030: model = CPUModel::M68EC030; cp = CPModel::M68882; return true;
        case M68K_CPU_TYPE_68030:   model = CPUModel::M68030; cp = CPModel::M68882; return true;
        case M68K_CPU_TYPE_68EC040: model = CPUModel::M68EC040; return true;
        case M68K_CPU_TYPE_68LC040: model = CPUModel::M68LC040; return true;
        case M68K_CPU_TYPE_68040:   model = CPUModel::M68040; return true;

        default:
            return false;
    }
}

// Returns the model that disassembles the instructions of a Musashi CPU type (as m68kdasm.c does)
bool dasmModel(unsigned int type, CPUModel &model, u32 &mask)
{
    switch (type) {

        case M68K_CPU_TYPE_68000:   model = CPUModel::M68000; mask = 0xFFFFFF; return true;
        case M68K_CPU_TYPE_68010:   model = CPUModel::M68010; mask = 0xFFFFFF; return true;
        case M68K_CPU_TYPE_68EC020: model = CPUModel::M68020; mask = 0xFFFFFF; return true;
        case M68K_CPU_TYPE_68020:   model = CPUModel::M68020; mask = 0xFFFFFFFF; return true;
        case M68K_CPU_TYPE_68EC030:
        case M68K_CPU_TYPE_68030:   model = CPUModel::M68030; mask = 0xFFFFFFFF; return true;
        case M68K_CPU_TYPE_68EC040:
        case M68K_CPU_TYPE_68LC040:
        case M68K_CPU_TYPE_68040:   model = CPUModel::M68040; mask = 0xFFFFFFFF; return true;

        default:
            return false;
    }
}

// Applies a program counter that has been set with m68k_set_reg()
void applyPendingJump()
{
    if (state.jumpPending) {

        state.jumpPending = false;
        reportAllJumps = true;
        cpu().jump(state.jumpTarget);
        reportAllJumps = false;
    }
}

// Musashi doesn't report the program counter changes of these instructions
bool isQuietBranch(u16 opcode, CPUModel model)
{
    // Bcc, BRA, BSR with an 8-bit or 16-bit displacement (a 32-bit displacement exists on the 68020 and later)
    if ((opcode & 0xF000) == 0x6000) return (opcode & 0xFF) != 0xFF || model < CPUModel::M68EC020;

    // DBcc
    if ((opcode & 0xF0F8) == 0x50C8) return true;

    // FBcc, FDBcc
    if ((opcode & 0xFF80) == 0xF280 || (opcode & 0xFFF8) == 0xF248) return true;

    return false;
}

// Wraps a memory callback. A bus error signaled inside the callback aborts the access.
template <typename F> auto access(u32 addr, F callback)
{
    accessDepth++;
    auto result = callback();
    accessDepth--;

    if (busErrorPending) {

        busErrorPending = false;
        throw BusError(addr);
    }
    return result;
}

template <typename F> void accessVoid(u32 addr, F callback)
{
    access(addr, [&]() { callback(); return 0; });
}

// Reads a register from the running CPU
unsigned int readRegister(m68k_register_t reg)
{
    auto &c = cpu();

    switch (reg) {

        case M68K_REG_D0: case M68K_REG_D1: case M68K_REG_D2: case M68K_REG_D3:
        case M68K_REG_D4: case M68K_REG_D5: case M68K_REG_D6: case M68K_REG_D7:

            return c.getD(reg - M68K_REG_D0);

        case M68K_REG_A0: case M68K_REG_A1: case M68K_REG_A2: case M68K_REG_A3:
        case M68K_REG_A4: case M68K_REG_A5: case M68K_REG_A6: case M68K_REG_A7:

            return c.getA(reg - M68K_REG_A0);

        case M68K_REG_PC:

            if (handlerPC) return *handlerPC;
            if (state.jumpPending) return state.jumpTarget;
            return c.getPC();

        case M68K_REG_SR:           return c.getSR();
        case M68K_REG_SP:           return c.getSP();
        case M68K_REG_USP:          return c.getUSP();
        case M68K_REG_ISP:          return c.getISP();
        case M68K_REG_MSP:          return c.getMSP();
        case M68K_REG_SFC:          return c.getSFC();
        case M68K_REG_DFC:          return c.getDFC();
        case M68K_REG_VBR:          return c.getVBR();
        case M68K_REG_CACR:         return c.getCACR();
        case M68K_REG_CAAR:         return c.getCAAR();
        case M68K_REG_PREF_ADDR:    return c.getPC() + 2;
        case M68K_REG_PREF_DATA:    return c.getIRC();
        case M68K_REG_PPC:          return state.ppc;
        case M68K_REG_IR:           return state.ir;
        case M68K_REG_CPU_TYPE:     return state.cpuType;

        default:
            return 0;
    }
}

// The CPU context (see m68k_get_context())
struct Context {

    // Adapter state
    State state;

    // Register values for m68k_get_reg()
    unsigned int registers[M68K_REG_CPU_TYPE + 1];

    // Size and contents of the Moira snapshot
    u32 size;
    u8 snapshot[1];
};

// Returns the size of a Moira snapshot (it is the same for all CPU models)
u32 snapshotSize()
{
    static u32 size = [] { ByteWriter writer; cpu().serialize(writer); return u32(writer.size()); }();
    return size;
}

u32 contextSize()
{
    return u32(offsetof(Context, snapshot) + snapshotSize());
}

}


//
// Interface functions of Moira
//

namespace MOIRA_NAMESPACE {

void
Moira::sync(int cycles)
{
    clock += cycles;
}

u8
Moira::read8(u32 addr) const
{
    CALL_SET_FC(getFC());

    return u8(access(addr, [&]() { return READ_8(addr, getFC() & 2); }));
}

u16
Moira::read16(u32 addr) const
{
    CALL_SET_FC(getFC());

    return u16(access(addr, [&]() { return READ_16(addr, getFC() & 2); }));
}

u32
Moira::read32(u32 addr) const
{
    CALL_SET_FC(getFC());

    return u32(access(addr, [&]() { return READ_32(addr, getFC() & 2); }));
}

u16
Moira::read16OnReset(u32 addr) const
{
    // Musashi reads the reset vectors from supervisor program space
    CALL_SET_FC(6);

    return u16(READ_16(addr, true));
}

u16
Moira::read16Dasm(u32 addr) const
{
    if (rawData) {

        u32 offset = addr - rawBase;
        return u16(rawData[offset] << 8 | rawData[offset + 1]);
    }
    return u16(m68k_read_disassembler_16(addr));
}

void
Moira::write8(u32 addr, u8 val) const
{
    CALL_SET_FC(getFC());
    accessVoid(addr, [&]() { m68k_write_memory_8(addr, val); });
}

void
Moira::write16(u32 addr, u16 val) const
{
    CALL_SET_FC(getFC());
    accessVoid(addr, [&]() { m68k_write_memory_16(addr, val); });
}

void
Moira::write32(u32 addr, u32 val) const
{
    CALL_SET_FC(getFC());
    accessVoid(addr, [&]() { m68k_write_memory_32(addr, val); });
}

u8
Moira::dsack(u32 addr) const
{
    // Musashi accesses long words with a single call on the 68020 and later
    return cpuModel >= CPUModel::M68EC020 ? DSACK_32 : DSACK_16;
}

bool
Moira::ciin(u32 addr) const
{
    return false;
}

bool
Moira::acceptsTasWrite(u32 addr) const
{
    return CALL_TAS() == 1;
}

bool
Moira::handleIllegal(u16 opcode, u32 &pc)
{
    if constexpr (M68K_ILLG_HAS_CALLBACK == M68K_OPT_OFF) return false;

    handlerPC = &pc;
    bool handled = CALL_ILLG(opcode) != 0;
    handlerPC = nullptr;
    return handled;
}

bool
Moira::handleTrap(u8 nr, u32 &pc)
{
    if constexpr (M68K_TRAP_HAS_CALLBACK == M68K_OPT_OFF) return false;

    handlerPC = &pc;
    bool handled = CALL_TRAP(nr) != 0;
    handlerPC = nullptr;
    return handled;
}

IrqMode
Moira::readIrqVector(u8 level, u8 *vector) const
{
    auto v = (unsigned int)CALL_INT_ACK(level);

    if (v == M68K_INT_ACK_AUTOVECTOR) return IrqMode::AUTO;
    if (v == M68K_INT_ACK_SPURIOUS) return IrqMode::SPURIOUS;

    *vector = u8(v);
    return IrqMode::USER;
}

void Moira::didResetCPU() { }
void Moira::didHaltCPU() { }
void Moira::didEnableMMU() { }
void Moira::didDisableMMU() { }

void
Moira::willExecute(const char *func, Instr I, Mode M, Size S, u16 opcode)
{
    switch (I) {

        case Instr::CMPI:
        {
            // CMPI.L #<data>,Dn (the immediate value hasn't been read yet)
            u32 value = u32(read16Dasm(reg.pc0 + 2)) << 16 | read16Dasm(reg.pc0 + 4);
            CALL_CMPILD(value, opcode & 7);
            (void)value;
            break;
        }
        case Instr::RTE:

            if (reg.sr.s) CALL_RTE();
            break;

        default:
            break;
    }
}

void
Moira::didExecute(const char *func, Instr I, Mode M, Size S, u16 opcode)
{
    if (I == Instr::RESET) CALL_RESET();
}

void Moira::willAccessBus(u32 addr, Size size, bool write) { }
void
Moira::willExecute(M68kException exc, u16 vector)
{
    reportAllJumps = true;
}
void Moira::didExecute(M68kException exc, u16 vector) { }
void
Moira::willInterrupt(u8 level)
{
    reportAllJumps = true;
}
void Moira::didJumpToVector(int nr, u32 addr) { }

void
Moira::didChangePC(u32 addr)
{
    // While an instruction is executed, IRD holds its opcode
    if (reportAllJumps || !isQuietBranch(queue.ird, cpuModel)) CALL_PC_CHANGED(addr);
}

void
Moira::willExecute(CpuSpaceType type, u8 arg)
{
    // Musashi passes the breakpoint number on the 68020 and later only
    if (type == CpuSpaceType::BREAKPOINT) {
        CALL_BKPT_ACK(cpuModel >= CPUModel::M68EC020 ? arg : 0);
    }
}

void Moira::didExecute(CpuSpaceType type, u8 arg) { }
void Moira::didChangeCACR(u32 value) { }
void Moira::didChangeCAAR(u32 value) { }
void Moira::didReachSoftstop(u32 addr) { }
void Moira::didReachBreakpoint(u32 addr) { }
void Moira::didReachWatchpoint(u32 addr) { }
void Moira::didReachCatchpoint(u8 vector) { }
void Moira::didReachSoftwareTrap(u32 addr) { }
void Moira::didLogInstruction(const Registers &reg) { }

}


//
// Musashi API
//

extern "C" {

void m68k_set_int_ack_callback(int (*callback)(int))
{
    state.callbacks.intAck = callback ? callback : defaultIntAck;
}

void m68k_set_bkpt_ack_callback(void (*callback)(unsigned int))
{
    state.callbacks.bkptAck = callback ? callback : defaultBkptAck;
}

void m68k_set_reset_instr_callback(void (*callback)(void))
{
    state.callbacks.resetInstr = callback ? callback : defaultResetInstr;
}

void m68k_set_cmpild_instr_callback(void (*callback)(unsigned int, int))
{
    state.callbacks.cmpildInstr = callback ? callback : defaultCmpildInstr;
}

void m68k_set_rte_instr_callback(void (*callback)(void))
{
    state.callbacks.rteInstr = callback ? callback : defaultRteInstr;
}

void m68k_set_tas_instr_callback(int (*callback)(void))
{
    state.callbacks.tasInstr = callback ? callback : defaultTasInstr;
}

void m68k_set_illg_instr_callback(int (*callback)(int))
{
    state.callbacks.illgInstr = callback ? callback : defaultIllgInstr;
}

void m68k_set_trap_instr_callback(int (*callback)(int))
{
    state.callbacks.trapInstr = callback ? callback : defaultTrapInstr;
}

void m68k_set_pc_changed_callback(void (*callback)(unsigned int))
{
    state.callbacks.pcChanged = callback ? callback : defaultPcChanged;
}

void m68k_set_fc_callback(void (*callback)(unsigned int))
{
    state.callbacks.setFc = callback ? callback : defaultSetFc;
}

void m68k_set_instr_hook_callback(void (*callback)(unsigned int))
{
    state.callbacks.instrHook = callback ? callback : defaultInstrHook;
}

void m68k_set_cpu_type(unsigned int cpu_type)
{
    CPUModel model; CPModel cp;
    if (!translate(cpu_type, model, cp)) return;

    state.cpuType = cpu_type;
    cpu().setModel(model);
    cpu().setCPModel(cp);
}

void m68k_init(void)
{
    // Create the CPU and register the default callbacks
    (void)cpu();
    state.callbacks = defaultCallbacks;
}

void m68k_pulse_reset(void)
{
    auto &c = cpu();

    // Clear the halt state, the interrupt lines and a pending jump
    state.halted = false;
    state.virqState = 0;
    state.jumpPending = false;
    c.setIPL(0);

    // Musashi keeps the data and address registers (as the real CPU does)
    u32 d[8], a[7];
    for (int i = 0; i < 8; i++) d[i] = c.getD(i);
    for (int i = 0; i < 7; i++) a[i] = c.getA(i);

    // Musashi reports address 0 before it reads the reset vectors
    CALL_PC_CHANGED(0);

    // Reset the CPU. The next call to m68k_execute() accounts for the elapsed cycles.
    auto start = c.getClock();
    reportAllJumps = true;
    c.reset();
    reportAllJumps = false;
    state.resetCycles = int(c.getClock() - start);
    state.ppc = c.getPC();

    for (int i = 0; i < 8; i++) c.setD(i, d[i]);
    for (int i = 0; i < 7; i++) c.setA(i, a[i]);

    // End the current timeslice
    if (inSlice) sliceEnd = c.getClock();
}

int m68k_execute(int num_cycles)
{
    auto &c = cpu();

    // Eat up the reset cycles
    if (state.resetCycles) {

        int cycles = state.resetCycles;
        state.resetCycles = 0;
        num_cycles -= cycles;
        if (num_cycles <= 0) return cycles;
    }

    applyPendingJump();

    sliceStart = c.getClock();
    sliceEnd = sliceStart + num_cycles;
    inSlice = true;

    // Execute at least one instruction (as Musashi does)
    do {

        // A halted CPU consumes the timeslice
        if (state.halted) break;

        bool idle = c.isStopped() || c.isHalted();

        if (!idle) {

            CALL_INSTR_HOOK(c.getPC());
            state.ppc = c.getPC();
            state.ir = c.getIRD();
        }

        reportAllJumps = false;
        c.execute();

        // A stopped CPU consumes the timeslice. Interrupts are checked on the next call.
        if (c.isStopped() || c.isHalted()) break;

    } while (c.getClock() < sliceEnd);

    if (c.getClock() < sliceEnd && (state.halted || c.isStopped() || c.isHalted())) {
        c.setClock(sliceEnd);
    }

    inSlice = false;
    lastStart = sliceStart;
    lastEnd = sliceEnd;

    return int(c.getClock() - sliceStart);
}

int m68k_cycles_run(void)
{
    return int(cpu().getClock() - (inSlice ? sliceStart : lastStart));
}

int m68k_cycles_remaining(void)
{
    return int((inSlice ? sliceEnd : lastEnd) - cpu().getClock());
}

void m68k_modify_timeslice(int cycles)
{
    if (inSlice) sliceEnd += cycles; else lastEnd += cycles;
}

void m68k_end_timeslice(void)
{
    if (inSlice) sliceEnd = cpu().getClock();
}

void m68k_set_irq(unsigned int int_level)
{
    cpu().setIPL(u8(int_level & 7));
}

void m68k_set_virq(unsigned int level, unsigned int active)
{
    if (active) state.virqState |= 1 << level; else state.virqState &= ~(1 << level);

    unsigned int highest = 7;
    while (highest > 0 && !(state.virqState & (1 << highest))) highest--;
    m68k_set_irq(highest);
}

unsigned int m68k_get_virq(unsigned int level)
{
    return (state.virqState & (1 << level)) ? 1 : 0;
}

void m68k_pulse_halt(void)
{
    state.halted = true;
    if (inSlice) sliceEnd = cpu().getClock();
}

void m68k_pulse_bus_error(void)
{
    // Only supported while the CPU accesses memory (the access is aborted when the callback returns)
    if (accessDepth > 0) busErrorPending = true;
}

unsigned int m68k_context_size(void)
{
    return contextSize();
}

unsigned int m68k_get_context(void *dst)
{
    if (dst) {

        auto *ctx = (Context *)dst;
        std::memcpy(&ctx->state, &state, sizeof(state));
        for (int r = 0; r <= M68K_REG_CPU_TYPE; r++) ctx->registers[r] = readRegister(m68k_register_t(r));

        ByteWriter writer;
        cpu().serialize(writer);
        ctx->size = u32(writer.size());
        std::memcpy(ctx->snapshot, writer.data().data(), writer.size());
    }
    return contextSize();
}

void m68k_set_context(void *src)
{
    if (src) {

        auto *ctx = (Context *)src;

        try {

            ByteReader reader(ctx->snapshot, ctx->size);
            cpu().serialize(reader);
            std::memcpy(&state, &ctx->state, sizeof(state));

        } catch (const SnapshotError &) { }
    }
}

void m68k_state_register(const char *type, int index)
{
    // Only used by MAME
    (void)type; (void)index;
}

unsigned int m68k_get_reg(void *context, m68k_register_t reg)
{
    if (context) {

        auto *ctx = (Context *)context;
        return reg <= M68K_REG_CPU_TYPE ? ctx->registers[reg] : 0;
    }
    return readRegister(reg);
}

void m68k_set_reg(m68k_register_t reg, unsigned int value)
{
    auto &c = cpu();

    switch (reg) {

        case M68K_REG_D0: case M68K_REG_D1: case M68K_REG_D2: case M68K_REG_D3:
        case M68K_REG_D4: case M68K_REG_D5: case M68K_REG_D6: case M68K_REG_D7:

            c.setD(reg - M68K_REG_D0, value);
            break;

        case M68K_REG_A0: case M68K_REG_A1: case M68K_REG_A2: case M68K_REG_A3:
        case M68K_REG_A4: case M68K_REG_A5: case M68K_REG_A6: case M68K_REG_A7:

            c.setA(reg - M68K_REG_A0, value);
            break;

        case M68K_REG_PC:

            // Inside the illegal instruction or trap callback, the program continues here
            if (handlerPC) { *handlerPC = value; break; }

            // Otherwise, the prefetch queue is refilled when execution continues
            state.jumpPending = true;
            state.jumpTarget = value;
            break;

        case M68K_REG_SR:           c.setSR(u16(value)); break;
        case M68K_REG_SP:           c.setSP(value); break;
        case M68K_REG_USP:          c.setUSP(value); break;
        case M68K_REG_ISP:          c.setISP(value); break;
        case M68K_REG_MSP:          c.setMSP(value); break;
        case M68K_REG_SFC:          c.setSFC(u8(value & 7)); break;
        case M68K_REG_DFC:          c.setDFC(u8(value & 7)); break;
        case M68K_REG_VBR:          c.setVBR(value); break;
        case M68K_REG_CACR:         c.setCACR(value); break;
        case M68K_REG_CAAR:         c.setCAAR(value); break;
        case M68K_REG_PPC:          state.ppc = value; break;
        case M68K_REG_IR:           state.ir = u16(value); break;
        case M68K_REG_CPU_TYPE:     m68k_set_cpu_type(value); break;

        default:
            break;
    }
}

unsigned int m68k_is_valid_instruction(unsigned int instruction, unsigned int cpu_type)
{
    CPUModel model; u32 mask;
    if (!dasmModel(cpu_type, model, mask)) return 0;

    auto &c = cpu();
    if (c.getDasmModel() != model) c.setDasmModel(model);

    return c.getInstrInfo(u16(instruction)).I != Instr::ILLEGAL;
}

unsigned int m68k_disassemble(char *str_buff, unsigned int pc, unsigned int cpu_type)
{
    CPUModel model; u32 mask;
    if (!dasmModel(cpu_type, model, mask)) return 0;

    auto &c = cpu();
    if (c.getDasmModel() != model) c.setDasmModel(model);

    // Use the syntax of Musashi
    static bool styled = false;
    if (!styled) {

        auto style = c.getDasmStyle();
        style.syntax = Syntax::MUSASHI;
        style.letterCase = LetterCase::MIXED_CASE;
        style.numberFormat = { .prefix = "$", .radix = 16 };
        c.setDasmStyle(style);
        styled = true;
    }

    int len = 0;
    auto text = c.disassemble("%i", rawData ? pc : (pc & mask), &len);
    std::strcpy(str_buff, text.c_str());
    return (unsigned int)len;
}

unsigned int m68k_disassemble_raw(char *str_buff, unsigned int pc, const unsigned char *opdata,
                                  const unsigned char *argdata, unsigned int cpu_type)
{
    // Musashi reads all instruction bytes from opdata
    (void)argdata;

    rawData = opdata;
    rawBase = pc;
    auto result = m68k_disassemble(str_buff, pc, cpu_type);
    rawData = nullptr;
    return result;
}

}
