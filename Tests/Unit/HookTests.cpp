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
    u16 read16(u32 addr) const override { return u16(read8(addr) << 8 | read8(addr + 1)); }
    u32 read32(u32 addr) const override { return u32(read16(addr)) << 16 | read16(addr + 2); }
    void write8(u32 addr, u8 val) const override { writes++; ram[addr & 0xFFFFF] = val; }
    void write16(u32 addr, u16 val) const override { write8(addr, u8(val >> 8)); write8(addr + 1, u8(val)); }
    void write32(u32 addr, u32 val) const override { write16(addr, u16(val >> 16)); write16(addr + 2, u16(val)); }

    // TAS write cycles
    bool acceptTas = true;
    mutable std::vector<u32> tasWrites;
    mutable int writes = 0;

    bool acceptsTasWrite(u32 addr) const override { tasWrites.push_back(addr); return acceptTas; }

    HookCPU(CPUModel model, std::initializer_list<u16> code)
    {
        setModel(model);

        write32(0, stackStart);
        write32(4, codeStart);

        u32 addr = codeStart;
        for (u16 w : code) { write16(addr, w); addr += 2; }
        reset();

        writes = 0;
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

TEST_SUITE_END();

}
