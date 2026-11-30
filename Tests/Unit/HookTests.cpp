// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

/* Host hooks
 *
 * Delegates that let the host system alter the behavior of the CPU in ways
 * that some systems require (e.g., a bus without read-modify-write cycles).
 */

#include "doctest.h"
#include "Moira.h"
#include <vector>

using namespace moira;

namespace {

TEST_SUITE_BEGIN("Hooks");

class HookCPU : public Moira {

public:

    mutable std::vector<u8> ram = std::vector<u8>(1 << 20);

    static constexpr u32 codeStart = 0x1000;
    static constexpr u32 stackStart = 0x0F00;
    static constexpr u32 data = 0x2000;

    u8 read8(u32 addr) const override { return ram[addr & 0xFFFFF]; }
    u16 read16(u32 addr) const override { reads.push_back(addr); return u16(read8(addr) << 8 | read8(addr + 1)); }
    u32 read32(u32 addr) const override { return u32(read16(addr)) << 16 | read16(addr + 2); }
    void write8(u32 addr, u8 val) const override { writes++; ram[addr & 0xFFFFF] = val; }
    void write16(u32 addr, u16 val) const override { write8(addr, u8(val >> 8)); write8(addr + 1, u8(val)); }
    void write32(u32 addr, u32 val) const override { write16(addr, u16(val >> 16)); write16(addr + 2, u16(val)); }

    // TAS write cycles
    bool acceptTas = true;
    mutable std::vector<u32> tasWrites;
    mutable int writes = 0;

    bool acceptsTasWrite(u32 addr) const override { tasWrites.push_back(addr); return acceptTas; }

    // Illegal instructions and traps
    struct Call { u16 code; u32 pc; };
    std::vector<Call> illegalCalls, trapCalls;
    bool handle = false;        // Answer of the delegates
    u32 redirect = 0;           // If nonzero, the delegates redirect the program to this address

    bool handleIllegal(u16 opcode, u32 &pc) override
    {
        illegalCalls.push_back({ opcode, pc });
        if (handle && redirect) pc = redirect;
        return handle;
    }
    bool handleTrap(u8 nr, u32 &pc) override
    {
        trapCalls.push_back({ nr, pc });
        if (handle && redirect) pc = redirect;
        return handle;
    }

    // Program counter changes and the word reads around them
    struct Change { u32 addr; size_t reads; };
    std::vector<Change> changes;
    mutable std::vector<u32> reads;

    void didChangePC(u32 addr) override { changes.push_back({ addr, reads.size() }); }

    std::vector<u32> pcChanges() const
    {
        std::vector<u32> result;
        for (auto &c : changes) result.push_back(c.addr);
        return result;
    }

    // Checks that the CPU reads from the reported address right after each report. The 68020
    // family fetches longwords, which may start with the word in front of the target.
    bool fetchesAfterChange() const
    {
        for (auto &c : changes) {

            bool first = c.reads < reads.size() && reads[c.reads] == c.addr;
            bool second = c.reads + 1 < reads.size() && reads[c.reads + 1] == c.addr;
            if (!first && !second) return false;
        }
        return true;
    }

    // Exception handlers
    static constexpr u32 illegalHandler = 0x3000;
    static constexpr u32 trapHandler = 0x3100;
    static constexpr u32 redirected = 0x1100;

    HookCPU(CPUModel model, std::initializer_list<u16> code)
    {
        setModel(model);

        write32(0, stackStart);
        write32(4, codeStart);
        write32(4 * 4, illegalHandler);
        for (int i = 32; i < 48; i++) write32(4 * i, trapHandler);

        // Each handler (and the redirection target) loads its own marker into D7
        write16(illegalHandler, 0x7E01);        // MOVEQ #1,D7
        write16(trapHandler, 0x7E02);           // MOVEQ #2,D7
        write16(redirected, 0x7E03);            // MOVEQ #3,D7

        u32 addr = codeStart;
        for (u16 w : code) { write16(addr, w); addr += 2; }
        reset();

        writes = 0;
        changes.clear();
        reads.clear();
    }

    void run(int instructions) { for (int i = 0; i < instructions; i++) execute(); }
};

constexpr CPUModel models[] = {

    CPUModel::M68000, CPUModel::M68010, CPUModel::M68EC020, CPUModel::M68030, CPUModel::M68040
};

TEST_CASE("TAS write cycles can be rejected")
{
    for (auto model : models) {

        CAPTURE(model);

        i64 cycles[2];

        for (bool accept : { true, false }) {

            HookCPU cpu(model, { 0x4AD0 });     // TAS (A0)
            cpu.acceptTas = accept;
            cpu.ram[HookCPU::data] = 0x12;
            cpu.setA(0, HookCPU::data);

            auto start = cpu.getClock();
            cpu.run(1);
            cycles[accept] = cpu.getClock() - start;

            // The CPU passes the effective address of the operand
            CHECK(cpu.tasWrites == std::vector<u32> { HookCPU::data });
            CHECK(cpu.writes == (accept ? 1 : 0));
            CHECK(cpu.ram[HookCPU::data] == (accept ? 0x92 : 0x12));

            // The condition codes reflect the read value either way
            CHECK(cpu.getCCR() == 0);
        }

        // The rejected write cycle takes the same time
        CHECK(cycles[0] == cycles[1]);
    }
}

TEST_CASE("TAS on a data register doesn't consult the host")
{
    for (auto model : models) {

        CAPTURE(model);

        HookCPU cpu(model, { 0x4AC0 });         // TAS D0
        cpu.acceptTas = false;
        cpu.setD(0, 0x80);
        cpu.run(1);

        CHECK(cpu.tasWrites.empty());
        CHECK(cpu.getD(0) == 0x80);
        CHECK(cpu.getCCR() == CCR::N);
    }
}

TEST_CASE("A rejected TAS write keeps the data cache coherent")
{
    for (bool accept : { true, false }) {

        HookCPU cpu(CPUModel::M68030, { 0x1210,     // MOVE.B (A0),D1
                                        0x4AD0,     // TAS    (A0)
                                        0x1410 });  // MOVE.B (A0),D2
        cpu.acceptTas = accept;
        cpu.ram[HookCPU::data] = 0x12;
        cpu.setA(0, HookCPU::data);
        cpu.setCACR(CACR::ED);
        cpu.run(3);

        CHECK(cpu.ram[HookCPU::data] == (accept ? 0x92 : 0x12));
        CHECK(cpu.getD(1) == 0x12);
        CHECK(cpu.getD(2) == (accept ? 0x92 : 0x12));
    }
}

/* Runs an instruction that ends up in handleIllegal() or handleTrap(), followed
 * by MOVEQ #4,D7. Afterwards, D7 tells where the program has continued.
 */
static void runHooked(HookCPU &cpu, bool handle, u32 redirect)
{
    cpu.handle = handle;
    cpu.redirect = redirect;
    cpu.run(2);
}

static constexpr u32 continued = 4, illegalTaken = 1, trapTaken = 2, redirectTaken = 3;

TEST_CASE("Illegal instructions can be handled by the host")
{
    for (auto model : models) {

        CAPTURE(model);

        struct { bool handle; u32 redirect; u32 marker; } cases[] = {

            { false, 0, illegalTaken },
            { true, 0, continued },
            { true, HookCPU::redirected, redirectTaken }
        };

        for (auto &c : cases) {

            HookCPU cpu(model, { 0x4AFC, 0x7E04 });     // ILLEGAL, MOVEQ #4,D7
            runHooked(cpu, c.handle, c.redirect);

            REQUIRE(cpu.illegalCalls.size() == 1);
            CHECK(cpu.illegalCalls[0].code == 0x4AFC);
            CHECK(cpu.illegalCalls[0].pc == HookCPU::codeStart + 2);
            CHECK(cpu.getD(7) == c.marker);

            // A handled instruction doesn't touch the stack
            if (c.handle) CHECK(cpu.getA(7) == HookCPU::stackStart);
        }
    }
}

TEST_CASE("Unimplemented opcodes are passed to the host")
{
    // MOVEC doesn't exist on the 68000
    HookCPU cpu1(CPUModel::M68000, { 0x4E7A, 0x7E04 });
    runHooked(cpu1, true, 0);
    REQUIRE(cpu1.illegalCalls.size() == 1);
    CHECK(cpu1.illegalCalls[0].code == 0x4E7A);
    CHECK(cpu1.illegalCalls[0].pc == HookCPU::codeStart + 2);
    CHECK(cpu1.getD(7) == continued);

    // MOVEC with an invalid control register has read its extension word
    HookCPU cpu2(CPUModel::M68010, { 0x4E7A, 0x0FFF, 0x7E04 });
    runHooked(cpu2, true, 0);
    REQUIRE(cpu2.illegalCalls.size() == 1);
    CHECK(cpu2.illegalCalls[0].pc == HookCPU::codeStart + 4);
    CHECK(cpu2.getD(7) == continued);

    // Line A and line F opcodes raise their own exceptions
    HookCPU cpu3(CPUModel::M68000, { 0xA000, 0x7E04 });
    runHooked(cpu3, true, 0);
    CHECK(cpu3.illegalCalls.empty());
}

TEST_CASE("BKPT is passed to the host after the breakpoint acknowledge cycle")
{
    for (auto model : models) {

        CAPTURE(model);

        for (bool handle : { false, true }) {

            HookCPU cpu(model, { 0x484B, 0x7E04 });     // BKPT #3, MOVEQ #4,D7
            runHooked(cpu, handle, 0);

            // BKPT doesn't exist on the 68000 and is an illegal opcode there
            REQUIRE(cpu.illegalCalls.size() == 1);
            CHECK(cpu.illegalCalls[0].code == 0x484B);
            CHECK(cpu.illegalCalls[0].pc == HookCPU::codeStart + 2);
            CHECK(cpu.getD(7) == (handle ? continued : illegalTaken));
        }
    }
}

TEST_CASE("TRAP instructions can be handled by the host")
{
    for (auto model : models) {

        CAPTURE(model);

        struct { bool handle; u32 redirect; u32 marker; } cases[] = {

            { false, 0, trapTaken },
            { true, 0, continued },
            { true, HookCPU::redirected, redirectTaken }
        };

        for (auto &c : cases) {

            HookCPU cpu(model, { 0x4E43, 0x7E04 });     // TRAP #3, MOVEQ #4,D7
            runHooked(cpu, c.handle, c.redirect);

            REQUIRE(cpu.trapCalls.size() == 1);
            CHECK(cpu.trapCalls[0].code == 3);
            CHECK(cpu.trapCalls[0].pc == HookCPU::codeStart + 2);
            CHECK(cpu.getD(7) == c.marker);
            CHECK(cpu.illegalCalls.empty());

            if (c.handle) CHECK(cpu.getA(7) == HookCPU::stackStart);
        }
    }
}

TEST_CASE("Program counter changes are reported")
{
    for (auto model : models) {

        CAPTURE(model);

        HookCPU cpu(model, { 0x4E71,                    // $1000: NOP
                             0x6002,                    // $1002: BRA.S $1006
                             0x4E71,                    // $1004: NOP
                             0x4EB9, 0x0000, 0x1100,    // $1006: JSR $1100
                             0x4E43 });                 // $100C: TRAP #3
        cpu.write16(HookCPU::redirected, 0x4E75);       // $1100: RTS
        cpu.run(5);

        CHECK(cpu.pcChanges() == std::vector<u32> { 0x1006, 0x1100, 0x100C, HookCPU::trapHandler });
        CHECK(cpu.fetchesAfterChange());
        CHECK(cpu.getPC() == HookCPU::trapHandler);
    }
}

TEST_CASE("Resets and jump() report the program counter")
{
    for (auto model : models) {

        CAPTURE(model);

        HookCPU cpu(model, { 0x4E71 });
        cpu.reset();
        CHECK(cpu.pcChanges() == std::vector<u32> { HookCPU::codeStart });

        cpu.jump(HookCPU::redirected);
        CHECK(cpu.pcChanges() == std::vector<u32> { HookCPU::codeStart, HookCPU::redirected });
        CHECK(cpu.fetchesAfterChange());
    }
}

TEST_SUITE_END();

}
