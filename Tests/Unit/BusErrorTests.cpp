// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

#include "doctest.h"
#include "Moira.h"
#include <vector>

using namespace moira;

namespace {

TEST_SUITE_BEGIN("BusError");

/* A 68000 system with 1 MB of RAM that signals a bus error whenever the
 * CPU accesses a certain address. The CPU is only told the fault address.
 */
class TestCPU : public Moira {

public:

    mutable std::vector<u8> ram = std::vector<u8>(1 << 20);

    u32 faultAddr = 0xFFFFFFFF;
    bool faultOnRead = true;
    bool faultOnWrite = true;

    static constexpr u32 codeStart = 0x1000;
    static constexpr u32 stackStart = 0x0F00;
    static constexpr u32 handler = 0x4000;

    u8 read8(u32 addr) const override { check(addr, false); return ram[addr & 0xFFFFF]; }
    u16 read16(u32 addr) const override { check(addr, false); return ram[addr & 0xFFFFF] << 8 | ram[(addr + 1) & 0xFFFFF]; }
    void write8(u32 addr, u8 val) const override { check(addr, true); ram[addr & 0xFFFFF] = val; }
    u32 read32(u32 addr) const override { return read16(addr) << 16 | read16(addr + 2); }
    void write32(u32 addr, u32 val) const override { write16(addr, val >> 16); write16(addr + 2, val & 0xFFFF); }
    void write16(u32 addr, u16 val) const override { check(addr, true); ram[addr & 0xFFFFF] = val >> 8; ram[(addr + 1) & 0xFFFFF] = val & 0xFF; }

    // If set, the host supplies the complete stack frame itself
    bool customFrame = false;
    u16 customSR = 0;
    u32 customData = 0;

    void check(u32 addr, bool write) const
    {
        if ((addr & ~1u) != faultAddr) return;
        if (!(write ? faultOnWrite : faultOnRead)) return;
        if (customFrame) {
            StackFrame frame = {};
            frame.addr = addr;
            frame.sr = customSR;
            frame.data = customData;
            throw BusError(frame);
        }
        throw BusError(addr);
    }

    u16 peek16(u32 addr) const { return ram[addr] << 8 | ram[addr + 1]; }
    void poke16(u32 addr, u16 val) { ram[addr] = val >> 8; ram[addr + 1] = val & 0xFF; }
    void poke32(u32 addr, u32 val) { poke16(addr, val >> 16); poke16(addr + 2, val & 0xFFFF); }

    TestCPU(CPUModel model = CPUModel::M68000)
    {
        setModel(model);
        poke32(0, stackStart);
        poke32(4, codeStart);
        poke32(8, handler);       // Bus error vector
        poke16(handler, 0x4E71);
        poke32(12, aeHandler);    // Address error vector
        poke16(aeHandler, 0x4E71);
        poke32(0x24, traceHandler); // Trace vector
        poke16(traceHandler, 0x4E71);
        reset();
    }

    static constexpr u32 aeHandler = 0x4100;
    static constexpr u32 traceHandler = 0x4200;

    // Indicates whether the CPU is in loop mode (68010)
    bool looping() const { return flags & State::LOOPING; }

    // Executes a program in user mode and returns the bus error frame (if any)
    struct Frame { u16 code; u32 addr; u16 ird; u16 sr; u32 pc; };

    Frame run(std::initializer_list<u16> words)
    {
        u32 addr = codeStart;
        for (auto w : words) { poke16(addr, w); addr += 2; }
        for (int i = 0; i < 4; i++) { poke16(addr, 0x4E71); addr += 2; }

        debugger.jump(codeStart);
        setSR(0x0000);
        setISP(0x1F00);
        setUSP(0x8000);
        execute();

        REQUIRE(getPC() == handler);

        u32 sp = getSP();
        return { peek16(sp), u32(peek16(sp + 2) << 16 | peek16(sp + 4)), peek16(sp + 6),
                 peek16(sp + 8), u32(peek16(sp + 10) << 16 | peek16(sp + 12)) };
    }
};

TEST_CASE("Moira completes bus error frames (read)")
{
    TestCPU cpu;
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);

    // MOVE.W (A0),D0
    auto f = cpu.run({ 0x3010 });

    CHECK(f.addr == 0x2000);
    CHECK(f.ird == 0x3010);
    CHECK(f.pc == 0x1002);
    CHECK((f.code & 0x10) == 0x10);     // Read access
    CHECK((f.code & 0x7) == 1);         // Function code: user data
}

TEST_CASE("Moira completes bus error frames (write)")
{
    TestCPU cpu;
    cpu.faultAddr = 0x2000;
    cpu.faultOnRead = false;
    cpu.setA(0, 0x2000);

    // MOVE.W D0,(A0)
    auto f = cpu.run({ 0x3080 });

    CHECK(f.addr == 0x2000);
    CHECK((f.code & 0x10) == 0);        // Write access
    CHECK((f.code & 0x7) == 1);
    // The next opcode has been prefetched before the write cycle, but the
    // frame still holds the instruction that is being executed
    CHECK(f.pc == 0x1004);
    CHECK(f.ird == 0x3080);
}

TEST_CASE("A failed prefetch shows the flags that the instruction has set")
{
    TestCPU cpu;
    cpu.faultAddr = 0x1004;
    cpu.setD(0, 0x00008000);
    cpu.setD(1, 1);

    // LSL.W D1,D0 (MAME shows the flags of the unshifted operand while the prefetch is pending)
    auto f = cpu.run({ 0xE368 });

    CHECK((f.sr & 0x1F) == 0x08);                   // N set (operand is negative), Z, V, C clear
    CHECK((cpu.getSR() & 0x1F) == 0x08);
    CHECK(cpu.getD(0) == 0x00008000);               // The instruction has not been completed
}

TEST_CASE("Moira does not modify a stack frame supplied by the host")
{
    TestCPU cpu;
    cpu.faultAddr = 0x1004;
    cpu.customFrame = true;
    cpu.customSR = 0x0015;
    cpu.setD(0, 0x00008000);
    cpu.setD(1, 1);

    // The same failing prefetch as above, but the host provides the frame
    auto f = cpu.run({ 0xE368 });

    CHECK(f.sr == 0x0015);
}

TEST_CASE("Bus error frames follow the addressing mode")
{
    TestCPU cpu;
    cpu.faultAddr = 0x2000;

    // ADD.W -(A0),D0
    cpu.setA(0, 0x2002);
    auto f = cpu.run({ 0xD060 });
    CHECK(f.pc == 0x1004);

    // ADD.W 0(A0),D0
    cpu.setA(0, 0x2000);
    f = cpu.run({ 0xD068, 0x0000 });
    CHECK(f.pc == 0x1002);
}

/* The 68010 has a loop mode that speeds up tight DBcc loops. Faults that occur
 * in this mode need to be processed like faults of normal instructions.
 */

// MOVE.W (A0)+,(A1)+ followed by DBRA: A one-instruction loop of 41 iterations
static void loadLoop(TestCPU &cpu)
{
    const u16 prog[] = { 0x41F8, 0x3000,            // LEA $3000.w,A0
                         0x43F8, 0x5000,            // LEA $5000.w,A1
                         0x7028,                    // MOVEQ #40,D0
                         0x32D8,                    // loop: MOVE.W (A0)+,(A1)+
                         0x51C8, 0xFFFC,            //       DBRA D0,loop
                         0x4E71, 0x4E71, 0x4E71 };

    for (size_t i = 0; i < sizeof(prog) / 2; i++) cpu.poke16(TestCPU::codeStart + 2 * u32(i), prog[i]);
    cpu.debugger.jump(TestCPU::codeStart);
    cpu.setSR(0x2700);
    cpu.setISP(0x1F00);
}

TEST_CASE("Bus errors in loop mode are processed like other bus errors")
{
    for (u32 fault : { 0x3000u, 0x3002u, 0x3004u, 0x3010u, 0x3050u }) {

        INFO("Fault address ", fault);

        TestCPU cpu(CPUModel::M68010);
        cpu.faultAddr = fault;
        loadLoop(cpu);

        bool reached = false, loopBefore = false;

        for (int i = 0; i < 200 && !reached; i++) {

            loopBefore = cpu.looping();
            REQUIRE_NOTHROW(cpu.execute());                     // No exception may escape
            reached = cpu.getPC0() == TestCPU::handler;
        }

        REQUIRE(reached);
        CHECK(loopBefore == (fault >= 0x3002));                 // The first iteration runs normally
        CHECK_FALSE(cpu.looping());                             // The fault terminates loop mode

        // The CPU continues with the handler
        REQUIRE_NOTHROW(cpu.execute());
        CHECK(cpu.getPC0() == TestCPU::handler + 2);
    }
}

TEST_CASE("Address errors in loop mode are processed like other address errors")
{
    TestCPU cpu(CPUModel::M68010);
    loadLoop(cpu);

    // Run until the CPU has entered loop mode
    for (int i = 0; i < 20 && !cpu.looping(); i++) cpu.execute();
    REQUIRE(cpu.looping());

    // Make the next read access misaligned
    cpu.setA(0, 0x3001);

    bool reached = false;
    for (int i = 0; i < 5 && !reached; i++) {

        REQUIRE_NOTHROW(cpu.execute());
        reached = cpu.getPC0() == TestCPU::aeHandler;
    }

    REQUIRE(reached);
    CHECK_FALSE(cpu.looping());
    REQUIRE_NOTHROW(cpu.execute());
    CHECK(cpu.getPC0() == TestCPU::aeHandler + 2);
}

TEST_CASE("Trace exceptions terminate loop mode")
{
    TestCPU cpu(CPUModel::M68010);
    loadLoop(cpu);

    // Run until the CPU has entered loop mode
    for (int i = 0; i < 20 && !cpu.looping(); i++) cpu.execute();
    REQUIRE(cpu.looping());

    // Set the trace bit
    cpu.setSR(0xA700);

    bool reached = false;
    for (int i = 0; i < 5 && !reached; i++) {

        REQUIRE_NOTHROW(cpu.execute());
        reached = cpu.getPC0() == TestCPU::traceHandler;
    }

    REQUIRE(reached);
    CHECK_FALSE(cpu.looping());

    // The handler runs without trace and executes normally
    cpu.setSR(0x2700);
    REQUIRE_NOTHROW(cpu.execute());
    CHECK(cpu.getPC0() == TestCPU::traceHandler + 2);
}

/* The 68020, 68030 and 68040 report the cause of a fault in the special status word.
 * Moira builds it if the host only provides the fault address.
 */

static u32 peek32(TestCPU &cpu, u32 addr) { return u32(cpu.peek16(addr)) << 16 | cpu.peek16(addr + 2); }

TEST_CASE("68020 bus error frames of host-signaled faults")
{
    TestCPU cpu(CPUModel::M68020);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);

    // MC68020 User's Manual, section 6.2.1: DF, R/W, SIZE and FC.
    SUBCASE("Byte read") {

        cpu.run({ 0x1010 });                            // MOVE.B (A0),D0

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 6) == 0xB008);            // Long bus fault frame, vector 2
        CHECK(cpu.peek16(sp + 10) == 0x0151);           // DF, read, byte, user data
        CHECK(peek32(cpu, sp + 16) == 0x2000);
        CHECK(peek32(cpu, sp + 24) == 0);               // The data output buffer stays 0 for a read
    }

    SUBCASE("PC-relative operand") {

        cpu.run({ 0x103A, 0x0FFE });                    // MOVE.B ($0FFE,PC),D0
        CHECK(cpu.peek16(cpu.getSP() + 10) == 0x0152);  // DF, read, byte, user program
    }

    SUBCASE("Instruction fetch") {

        cpu.run({ 0x4ED0 });                            // JMP (A0)
        u16 ssw = cpu.peek16(cpu.getSP() + 10);
        CHECK((ssw & (SSW030::FB | SSW030::RB | SSW030::DF)) == (SSW030::FB | SSW030::RB));
    }

    // MC68020 User's Manual, section 6.2.2: the data output buffer at SP + $18 holds
    // the data of a faulted write. Byte and word operands are right justified.
    SUBCASE("Byte write") {

        cpu.faultOnRead = false;
        cpu.setD(0, 0x12345678);
        cpu.run({ 0x1080 });                            // MOVE.B D0,(A0)

        u32 sp = cpu.getSP();
        CHECK((cpu.peek16(sp + 6) & 0xFFF) == 8);       // Bus error vector
        CHECK(cpu.peek16(sp + 10) == 0x0111);           // DF, write, byte, user data
        CHECK(peek32(cpu, sp + 16) == 0x2000);
        CHECK(peek32(cpu, sp + 24) == 0x78);            // Data output buffer
    }

    SUBCASE("Word write") {

        cpu.faultOnRead = false;
        cpu.setD(0, 0x12345678);
        cpu.run({ 0x3080 });                            // MOVE.W D0,(A0)

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 10) == 0x0121);           // DF, write, word, user data
        CHECK(peek32(cpu, sp + 24) == 0x5678);
    }

    SUBCASE("Long word write") {

        cpu.faultOnRead = false;
        cpu.setD(0, 0x12345678);
        cpu.run({ 0x2080 });                            // MOVE.L D0,(A0)

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 10) == 0x0101);           // DF, write, long, user data
        CHECK(peek32(cpu, sp + 24) == 0x12345678);
    }

    // Only the operand byte is checked. The manual does not say what the upper bytes hold.
    SUBCASE("Byte write of a computed value") {

        cpu.faultOnRead = false;
        cpu.run({ 0x4610 });                            // NOT.B (A0), (A0) holds 0

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 10) == 0x0111);           // DF, write, byte, user data
        CHECK((peek32(cpu, sp + 24) & 0xFF) == 0xFF);
    }
}

TEST_CASE("A host-supplied 68020 frame keeps a zero special status word")
{
    TestCPU cpu(CPUModel::M68020);
    cpu.faultAddr = 0x2000;
    cpu.customFrame = true;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x3010 });
    CHECK(cpu.peek16(cpu.getSP() + 10) == 0);
}

TEST_CASE("A host-supplied 68020 frame of a read fault stacks no data output buffer")
{
    TestCPU cpu(CPUModel::M68020);
    cpu.faultAddr = 0x2000;
    cpu.customFrame = true;
    cpu.customData = 0xCAFEBABE;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0
    CHECK(peek32(cpu, cpu.getSP() + 24) == 0);
}

TEST_CASE("68030 bus error frames of host-signaled faults")
{
    SUBCASE("Data read") {

        TestCPU cpu(CPUModel::M68030);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x3010 });                            // MOVE.W (A0),D0

        u32 sp = cpu.getSP();
        CHECK((cpu.peek16(sp + 6) >> 12) == 0xB);          // Long bus fault frame
        CHECK(cpu.peek16(sp + 10) == (SSW030::DF | SSW030::RW | SSW030::SIZ_W | 1));
        CHECK(peek32(cpu, sp + 16) == 0x2000);
    }

    SUBCASE("Long word read") {

        TestCPU cpu(CPUModel::M68030);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x2010 });                            // MOVE.L (A0),D0

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 10) == (SSW030::DF | SSW030::RW | SSW030::SIZ_L | 1));
    }

    SUBCASE("Data write") {

        TestCPU cpu(CPUModel::M68030);
        cpu.faultAddr = 0x2000;
        cpu.faultOnRead = false;
        cpu.setA(0, 0x2000);
        cpu.setD(0, 0x1234);
        cpu.run({ 0x3080 });                            // MOVE.W D0,(A0)

        u32 sp = cpu.getSP();
        CHECK((cpu.peek16(sp + 6) >> 12) == 0xA);          // Short bus fault frame
        CHECK(cpu.peek16(sp + 10) == (SSW030::DF | SSW030::SIZ_W | 1));
        CHECK(peek32(cpu, sp + 16) == 0x2000);
        CHECK(peek32(cpu, sp + 24) == 0x1234);          // Data output buffer
    }

    SUBCASE("Instruction fetch") {

        TestCPU cpu(CPUModel::M68030);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x4ED0 });                            // JMP (A0), the fetch at the target fails

        u32 sp = cpu.getSP();
        CHECK((cpu.peek16(sp + 6) >> 12) == 0xB);
        CHECK(cpu.peek16(sp + 10) == (SSW030::FB | SSW030::RB | SSW030::RW | SSW030::SIZ_W | 2));
    }
}

TEST_CASE("68040 access error frames of host-signaled faults")
{
    SUBCASE("Data read") {

        TestCPU cpu(CPUModel::M68040);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x3010 });                            // MOVE.W (A0),D0

        u32 sp = cpu.getSP();
        CHECK((cpu.peek16(sp + 6) >> 12) == 0x7);          // Access error frame
        CHECK(cpu.peek16(sp + 12) == (SSW040::RW | SSW040::SIZ_W | 1));
        CHECK(peek32(cpu, sp + 20) == 0x2000);
    }

    SUBCASE("Data write") {

        TestCPU cpu(CPUModel::M68040);
        cpu.faultAddr = 0x2000;
        cpu.faultOnRead = false;
        cpu.setA(0, 0x2000);
        cpu.setD(0, 0x1234);
        cpu.run({ 0x3080 });                            // MOVE.W D0,(A0)

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 12) == (SSW040::SIZ_W | 1));
        CHECK(peek32(cpu, sp + 20) == 0x2000);
        CHECK(peek32(cpu, sp + 28) == 0x1234);          // Write-back 3 data
    }

    // The fault address of a misaligned access is the address of its first byte,
    // whichever of its bus cycles has failed (MC68040UM 8.4.6.4)
    SUBCASE("Misaligned data read") {

        TestCPU cpu(CPUModel::M68040);
        cpu.faultAddr = 0x2004;
        cpu.setA(0, 0x2002);
        cpu.run({ 0x2010 });                            // MOVE.L (A0),D0, the second word fails

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 12) == (SSW040::RW | SSW040::SIZ_L | 1));
        CHECK(peek32(cpu, sp + 20) == 0x2002);
    }

    SUBCASE("Misaligned data write") {

        TestCPU cpu(CPUModel::M68040);
        cpu.faultAddr = 0x2004;
        cpu.faultOnRead = false;
        cpu.setA(0, 0x2002);
        cpu.setD(0, 0x12345678);
        cpu.run({ 0x2080 });                            // MOVE.L D0,(A0), the second word fails

        u32 sp = cpu.getSP();
        CHECK(cpu.peek16(sp + 12) == (SSW040::SIZ_L | 1));
        CHECK(peek32(cpu, sp + 20) == 0x2002);
        CHECK(peek32(cpu, sp + 24) == 0x2002);          // Write-back 3 address
        CHECK(peek32(cpu, sp + 28) == 0x12345678);      // Write-back 3 data
    }
}

TEST_CASE("A frame supplied by the host keeps its special status word (68030)")
{
    TestCPU cpu(CPUModel::M68030);
    cpu.faultAddr = 0x2000;
    cpu.customFrame = true;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x3010 });                                // MOVE.W (A0),D0

    // The host frame carries no special status word
    CHECK(cpu.peek16(cpu.getSP() + 10) == 0);
}

/* The exception handler reads instruction words to fill in the stack frame.
 * If such a word lies at the faulting address, the host throws again. This
 * read is not a bus cycle of the CPU and must not cause a double bus fault.
 */
TEST_CASE("A failing prefetch is processed like any other bus error")
{
    for (auto model : { CPUModel::M68000, CPUModel::M68010, CPUModel::M68020,
                        CPUModel::M68030, CPUModel::M68040 }) {

        CAPTURE(int(model));

        TestCPU cpu(model);
        cpu.faultAddr = 0x1004;
        cpu.run({ 0x4E71 });                            // NOP, fetching the next word fails

        CHECK(!cpu.isHalted());
    }
}

TEST_CASE("An instruction is restarted after a failing prefetch")
{
    for (auto model : { CPUModel::M68020, CPUModel::M68030, CPUModel::M68040 }) {

        CAPTURE(int(model));

        TestCPU cpu(model);
        cpu.poke16(TestCPU::handler, 0x4E73);           // RTE
        cpu.faultAddr = 0x1004;
        cpu.run({ 0x5280, 0x5281 });                    // ADDQ.L #1,D0; ADDQ.L #1,D1

        // The handler removes the cause of the fault and returns
        cpu.faultAddr = 0xFFFFFFFF;
        cpu.execute();                                  // RTE
        while (cpu.getPC0() < 0x1004) cpu.execute();

        CHECK(!cpu.isHalted());
        CHECK(cpu.getD(0) == 1);                        // Executed once
        CHECK(cpu.getPC0() == 0x1004);
        cpu.execute();
        CHECK(cpu.getD(1) == 1);
    }
}

/* If the bus error handler clears the DF bit in the special status word, the
 * 68030 does not rerun the faulted data cycle. A read takes its value from the
 * data input buffer of the frame, and a write is regarded as done
 * (MC68030UM 8.2.1). The handlers below leave the cause of the fault in place.
 */
static void installCompletingHandler(TestCPU &cpu, u32 value)
{
    u32 addr = TestCPU::handler;
    for (u16 w : { u16(0x026F), u16(0xFEFF), u16(0x000A),       // ANDI.W #$FEFF,$A(A7)   (clear DF)
                   u16(0x2F7C), u16(value >> 16), u16(value & 0xFFFF), u16(0x002C), // MOVE.L #value,$2C(A7) (DIB)
                   u16(0x4E73) }) {                             // RTE
        cpu.poke16(addr, w); addr += 2;
    }
}

TEST_CASE("A 68030 bus error handler can complete a faulted read")
{
    SUBCASE("Long word") {

        TestCPU cpu(CPUModel::M68030);
        installCompletingHandler(cpu, 0xDEADF00D);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x2010 });                            // MOVE.L (A0),D0

        for (int i = 0; i < 3; i++) cpu.execute();      // Handler; RTE ends MOVE.L (A0),D0

        CHECK(!cpu.isHalted());
        CHECK(cpu.getD(0) == 0xDEADF00D);
        CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    }

    SUBCASE("Word (right-justified)") {

        TestCPU cpu(CPUModel::M68030);
        installCompletingHandler(cpu, 0xDEADF00D);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.setD(0, 0x11111111);
        cpu.run({ 0x3010 });                            // MOVE.W (A0),D0

        for (int i = 0; i < 3; i++) cpu.execute();      // Handler; RTE ends MOVE.W (A0),D0

        CHECK(cpu.getD(0) == 0x1111F00D);
        CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    }

    SUBCASE("The completion applies to the faulted access only") {

        TestCPU cpu(CPUModel::M68030);
        installCompletingHandler(cpu, 0xDEADF00D);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x2010, 0x2210 });                    // MOVE.L (A0),D0; MOVE.L (A0),D1

        for (int i = 0; i < 3; i++) cpu.execute();      // Handler; RTE ends MOVE.L (A0),D0
        CHECK(cpu.getD(0) == 0xDEADF00D);

        cpu.execute();                                  // MOVE.L (A0),D1 faults again
        CHECK(cpu.getPC() == TestCPU::handler);
    }
}

TEST_CASE("A 68030 bus error handler can complete a faulted write")
{
    TestCPU cpu(CPUModel::M68030);
    installCompletingHandler(cpu, 0);
    cpu.poke16(0x2000, 0x5555);
    cpu.faultAddr = 0x2000;
    cpu.faultOnRead = false;
    cpu.setA(0, 0x2000);
    cpu.setD(0, 0x1234);
    cpu.run({ 0x3080 });                                // MOVE.W D0,(A0)

    for (int i = 0; i < 3; i++) cpu.execute();          // Handler; RTE ends MOVE.W D0,(A0)

    CHECK(!cpu.isHalted());
    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    CHECK(cpu.peek16(0x2000) == 0x5555);                // No bus cycle has been performed
}

TEST_CASE("A 68030 reruns a faulted data cycle if DF is set")
{
    TestCPU cpu(CPUModel::M68030);
    cpu.poke16(TestCPU::handler, 0x4E73);               // RTE
    cpu.poke32(0x2000, 0x11223344);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    // The handler removes the cause of the fault and returns
    cpu.faultAddr = 0xFFFFFFFF;
    cpu.execute();                                      // RTE
    cpu.execute();                                      // MOVE.L (A0),D0 (restarted)

    CHECK(cpu.getD(0) == 0x11223344);
    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
}

/* Faults may nest. Below, the handler of the outer fault probes the faulting
 * address itself. Each handler clears DF or leaves it set, returns with RTE,
 * and counts its invocations.
 */
static void poke(TestCPU &cpu, u32 addr, std::initializer_list<u16> words)
{
    for (u16 w : words) { cpu.poke16(addr, w); addr += 2; }
}

static constexpr u32 innerHandler = 0x4400;

static void installNestedHandlers(TestCPU &cpu, bool outerClearsDF, bool innerClearsDF)
{
    poke(cpu, TestCPU::handler, {
        0x5278, 0x3000,                                 // ADDQ.W #1,$3000
        0x21FC, 0x0000, u16(innerHandler), 0x0008,      // MOVE.L #innerHandler,$8
        0x4A90,                                         // TST.L (A0) (inner fault)
        0x21FC, 0x0000, u16(TestCPU::handler), 0x0008,  // MOVE.L #handler,$8
        0x026F, u16(outerClearsDF ? 0xFEFF : 0xFFFF), 0x000A,   // ANDI.W #$FEFF,$A(A7) (clear DF)
        0x2F7C, 0xDEAD, 0xF00D, 0x002C,                 // MOVE.L #$DEADF00D,$2C(A7) (DIB)
        0x4E73 });                                      // RTE
    poke(cpu, innerHandler, {
        0x5278, 0x3002,                                 // ADDQ.W #1,$3002
        0x026F, u16(innerClearsDF ? 0xFEFF : 0xFFFF), 0x000A,   // ANDI.W #$FEFF,$A(A7) (clear DF)
        0x2F7C, 0x1234, 0x5678, 0x002C,                 // MOVE.L #$12345678,$2C(A7) (DIB)
        0x4E73 });                                      // RTE
}

static void runUntil(TestCPU &cpu, u32 pc0, int limit = 200)
{
    for (int i = 0; i < limit && cpu.getPC0() != pc0; i++) cpu.execute();
}

TEST_CASE("A 68030 bus error handler can complete a faulted cycle while handling another one")
{
    TestCPU cpu(CPUModel::M68030);
    installNestedHandlers(cpu, true, true);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    runUntil(cpu, TestCPU::codeStart + 2);

    CHECK(!cpu.isHalted());
    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    CHECK(cpu.getD(0) == 0xDEADF00D);
    CHECK(cpu.peek16(0x3000) == 1);                     // One outer fault
    CHECK(cpu.peek16(0x3002) == 1);                     // One inner fault
}

TEST_CASE("A nested fault that is rerun does not affect the completion of the outer fault")
{
    TestCPU cpu(CPUModel::M68030);
    installNestedHandlers(cpu, true, false);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    // The inner handler removes the cause of the fault and leaves DF set
    runUntil(cpu, innerHandler);
    cpu.faultAddr = 0xFFFFFFFF;
    runUntil(cpu, TestCPU::codeStart + 2);

    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    CHECK(cpu.getD(0) == 0xDEADF00D);
    CHECK(cpu.peek16(0x3000) == 1);
    CHECK(cpu.peek16(0x3002) == 1);
}

TEST_CASE("A nested fault does not prevent the rerun of the outer fault")
{
    TestCPU cpu(CPUModel::M68030);
    installNestedHandlers(cpu, false, true);
    cpu.poke32(0x2000, 0x11223344);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    // The outer handler removes the cause of the fault after its own probe
    runUntil(cpu, TestCPU::handler + 14);               // Behind TST.L (A0)
    cpu.faultAddr = 0xFFFFFFFF;
    runUntil(cpu, TestCPU::codeStart + 2);

    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    CHECK(cpu.getD(0) == 0x11223344);
    CHECK(cpu.peek16(0x3000) == 1);
    CHECK(cpu.peek16(0x3002) == 1);
}

TEST_CASE("A 68030 bus error handler can complete a faulted cycle from a copied frame")
{
    TestCPU cpu(CPUModel::M68030);
    poke(cpu, TestCPU::handler, {
        0x5278, 0x3000,                                 // ADDQ.W #1,$3000
        0x224F,                                         // MOVEA.L A7,A1
        0x347C, 0x1C00,                                 // MOVEA.W #$1C00,A2
        0x7E16,                                         // MOVEQ #22,D7 (92 bytes)
        0x24D9,                                         // MOVE.L (A1)+,(A2)+
        0x51CF, 0xFFFC,                                 // DBRA D7,*-2
        0x3E7C, 0x1C00,                                 // MOVEA.W #$1C00,A7
        0x026F, 0xFEFF, 0x000A,                         // ANDI.W #$FEFF,$A(A7)
        0x2F7C, 0xDEAD, 0xF00D, 0x002C,                 // MOVE.L #$DEADF00D,$2C(A7)
        0x4E73 });                                      // RTE
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    runUntil(cpu, TestCPU::codeStart + 2);

    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    CHECK(cpu.getD(0) == 0xDEADF00D);
    CHECK(cpu.peek16(0x3000) == 1);
}

TEST_CASE("A frame abandoned by the handler leaves no completion behind")
{
    TestCPU cpu(CPUModel::M68030);
    poke(cpu, TestCPU::handler, {
        0x5278, 0x3000,                                 // ADDQ.W #1,$3000
        0x3E7C, 0x1F00,                                 // MOVEA.W #$1F00,A7
        0x4EF8, 0x1002 });                              // JMP $1002
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010, 0x2210 });                        // MOVE.L (A0),D0; MOVE.L (A0),D1

    runUntil(cpu, TestCPU::codeStart + 2);
    cpu.execute();                                      // MOVE.L (A0),D1 faults again

    CHECK(cpu.getPC() == TestCPU::handler);
    cpu.execute();                                      // ADDQ.W #1,$3000
    CHECK(cpu.peek16(0x3000) == 2);
}

static void installCountingHandler(TestCPU &cpu, u32 value)
{
    poke(cpu, TestCPU::handler, {
        0x5278, 0x3000,                                 // ADDQ.W #1,$3000
        0x026F, 0xFEFF, 0x000A,                         // ANDI.W #$FEFF,$A(A7) (clear DF)
        0x2F7C, u16(value >> 16), u16(value & 0xFFFF), 0x002C,  // MOVE.L #value,$2C(A7) (DIB)
        0x4E73 });                                      // RTE
}

/* If the faulted cycle belongs to a read-modify-write instruction, the RM bit
 * is set in the special status word. If the handler clears DF, RTE regards the
 * entire instruction as done (MC68030UM 8.2.2).
 */
TEST_CASE("A 68030 bus error handler can complete a read-modify-write instruction")
{
    SUBCASE("TAS") {

        TestCPU cpu(CPUModel::M68030);
        installCountingHandler(cpu, 0);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x4AD0 });                            // TAS (A0)
        CHECK((cpu.peek16(cpu.getSP() + 0x0A) & 0x0080) != 0);     // RM

        runUntil(cpu, TestCPU::codeStart + 2);

        CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
        CHECK(cpu.peek16(0x3000) == 1);                 // No write cycle, no second fault
    }

    SUBCASE("TAS (faulted write)") {

        TestCPU cpu(CPUModel::M68030);
        installCountingHandler(cpu, 0);
        cpu.faultAddr = 0x2000;
        cpu.faultOnRead = false;
        cpu.setA(0, 0x2000);
        cpu.run({ 0x4AD0 });                            // TAS (A0)
        CHECK((cpu.peek16(cpu.getSP() + 6) >> 12) == 0xA);         // Short format
        CHECK((cpu.peek16(cpu.getSP() + 0x0A) & 0x0080) != 0);     // RM

        runUntil(cpu, TestCPU::codeStart + 2);

        CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
        CHECK(cpu.peek16(0x3000) == 1);                 // No second fault
    }

    SUBCASE("CAS") {

        TestCPU cpu(CPUModel::M68030);
        installCountingHandler(cpu, 0xDEADF00D);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.setD(1, 0xDEADF00D);                        // Compare operand (equal to the DIB)
        cpu.setD(2, 0x55555555);                        // Update operand
        cpu.run({ 0x0ED0, 0x0081 });                    // CAS.L D1,D2,(A0)

        runUntil(cpu, TestCPU::codeStart + 4);

        CHECK(cpu.getPC0() == TestCPU::codeStart + 4);
        CHECK(cpu.peek16(0x3000) == 1);                 // No write cycle, no second fault
    }

    SUBCASE("CAS2") {

        TestCPU cpu(CPUModel::M68030);
        installCountingHandler(cpu, 0);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.setA(1, 0x2800);
        cpu.run({ 0x0EFC, 0x80C1, 0x9102 });            // CAS2.L D1:D2,D3:D4,(A0):(A1)
        CHECK((cpu.peek16(cpu.getSP() + 0x0A) & 0x0080) != 0);     // RM

        runUntil(cpu, TestCPU::codeStart + 6);

        CHECK(cpu.getPC0() == TestCPU::codeStart + 6);
        CHECK(cpu.peek16(0x3000) == 1);
    }
}

/* If the handler has completed the data cycle, RTE resumes the instruction in
 * the middle of its execution. "Both trace and interrupt exceptions are
 * processed only at instruction boundaries" (MC68030UM 12.7.1), so they wait
 * until the resumed instruction has ended.
 */
static constexpr u32 irqHandler = 0x4600;
static constexpr u16 rteOffset = 18;            // Location of RTE inside the counting handler

static void installIrqHandler(TestCPU &cpu, int level)
{
    cpu.poke32(0x60 + 4 * level, irqHandler);
    poke(cpu, irqHandler, {
        0x5278, 0x3004,                                 // ADDQ.W #1,$3004
        0x4E73 });                                      // RTE
}

TEST_CASE("An interrupt waits until a resumed 68030 instruction has ended")
{
    // MOVE.L (A0),D0 and MOVE.L D0,(A0)
    for (u16 opcode : { 0x2010, 0x2080 }) for (u8 level : { 1, 6, 7 }) {

        CAPTURE(opcode);
        CAPTURE(int(level));

        TestCPU cpu(CPUModel::M68030);
        installCountingHandler(cpu, 0xDEADF00D);
        installIrqHandler(cpu, level);
        cpu.faultAddr = 0x2000;
        cpu.setA(0, 0x2000);
        cpu.setD(0, 0);
        cpu.run({ opcode });

        // The interrupt becomes pending while the handler executes RTE
        runUntil(cpu, TestCPU::handler + rteOffset);
        cpu.setIPL(level);
        // RTE ends the resumed instruction
        cpu.execute();
        CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
        CHECK(cpu.peek16(0x3004) == 0);

        // The interrupt is taken and returns to the next instruction
        cpu.execute();
        CHECK(cpu.getPC0() == irqHandler);
        CHECK(peek32(cpu, cpu.getSP() + 2) == TestCPU::codeStart + 2);
        cpu.setIPL(0);

        runUntil(cpu, TestCPU::codeStart + 2);
        CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
        CHECK(cpu.peek16(0x3000) == 1);                 // One fault
        CHECK(cpu.peek16(0x3004) == 1);                 // One interrupt
        CHECK(cpu.getD(0) == (opcode == 0x2010 ? 0xDEADF00D : 0));
    }
}

TEST_CASE("A traced 68030 instruction ends before the trace exception and the interrupt")
{
    TestCPU cpu(CPUModel::M68030);
    installCountingHandler(cpu, 0xDEADF00D);
    installIrqHandler(cpu, 6);
    poke(cpu, TestCPU::traceHandler, { 0x5278, 0x3006, 0x4E73 });   // ADDQ.W #1,$3006; RTE
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    // Trace the faulted instruction
    cpu.poke16(cpu.getSP(), 0x8000);
    runUntil(cpu, TestCPU::handler + rteOffset);
    cpu.setIPL(6);
    cpu.execute();                                      // RTE and MOVE.L (A0),D0 (resumed)
    CHECK(cpu.getD(0) == 0xDEADF00D);

    cpu.execute();                                      // Trace exception
    CHECK(cpu.getPC0() == TestCPU::traceHandler);
    CHECK(peek32(cpu, cpu.getSP() + 2) == TestCPU::codeStart + 2);
    cpu.execute();                                      // Interrupt
    CHECK(cpu.getPC0() == irqHandler);
    CHECK(cpu.peek16(0x3000) == 1);
}

TEST_CASE("A trace exception of RTE waits until the resumed 68030 instruction has ended")
{
    TestCPU cpu(CPUModel::M68030);
    poke(cpu, TestCPU::handler, {
        0x5278, 0x3000,                                 // ADDQ.W #1,$3000
        0x026F, 0xFEFF, 0x000A,                         // ANDI.W #$FEFF,$A(A7) (clear DF)
        0x2F7C, 0xDEAD, 0xF00D, 0x002C,                 // MOVE.L #$DEADF00D,$2C(A7) (DIB)
        0x007C, 0x8000,                                 // ORI #$8000,SR
        0x4E73 });                                      // RTE (traced)
    poke(cpu, TestCPU::traceHandler, { 0x5278, 0x3006, 0x4E73 });   // ADDQ.W #1,$3006; RTE
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    runUntil(cpu, TestCPU::traceHandler);
    CHECK(peek32(cpu, cpu.getSP() + 2) == TestCPU::codeStart + 2);
    CHECK(cpu.getD(0) == 0xDEADF00D);
    runUntil(cpu, TestCPU::codeStart + 2);
    CHECK(cpu.getPC0() == TestCPU::codeStart + 2);
    CHECK(cpu.peek16(0x3000) == 1);                     // One fault
    CHECK(cpu.peek16(0x3006) == 1);                     // One trace exception
}

TEST_CASE("A resumed 68030 instruction is recorded in the instruction log")
{
    TestCPU cpu(CPUModel::M68030);
    installCountingHandler(cpu, 0xDEADF00D);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010 });                                // MOVE.L (A0),D0

    runUntil(cpu, TestCPU::handler + rteOffset);
    cpu.debugger.enableLogging();
    cpu.execute();                                      // RTE and MOVE.L (A0),D0 (resumed)

    REQUIRE(cpu.debugger.loggedInstructions() == 2);
    CHECK(cpu.debugger.logEntryAbs(0).pc0 == TestCPU::handler + rteOffset);
    CHECK(cpu.debugger.logEntryAbs(1).pc0 == TestCPU::codeStart);
}

TEST_CASE("A completion that is not used does not outlive the resumed instruction")
{
    // The handler clears DF and returns to another instruction
    TestCPU cpu(CPUModel::M68030);
    installCountingHandler(cpu, 0xDEADF00D);
    installIrqHandler(cpu, 6);
    cpu.faultAddr = 0x2000;
    cpu.setA(0, 0x2000);
    cpu.run({ 0x2010, 0x4E71, 0x60FE });                // MOVE.L (A0),D0; NOP; BRA.S *
    cpu.poke32(cpu.getSP() + 2, TestCPU::codeStart + 4);

    runUntil(cpu, TestCPU::codeStart + 4);
    cpu.setIPL(6);
    cpu.execute();                                      // BRA.S * (polls the interrupt)
    cpu.execute();
    CHECK(cpu.getPC0() == irqHandler);
}

TEST_SUITE_END();

}
