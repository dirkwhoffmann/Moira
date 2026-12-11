// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

#include "doctest.h"
#include "Moira.h"
#include <cctype>
#include <cstdlib>
#include <vector>

using namespace moira;

namespace {

TEST_SUITE_BEGIN("MMU");

/* A minimal system consisting of 1 MB of RAM
 */
class TestCPU : public Moira {

public:

    using Moira::reg;
    using Moira::mmu;

    mutable std::vector<u8> ram = std::vector<u8>(1 << 20);

    int enabled = 0;
    int disabled = 0;

    // Bus statistics (data region only, i.e., addresses >= 0x20000)
    mutable std::vector<u32> longReads;
    mutable int smallReads = 0;
    u8 portDsack = DSACK_16;

    // The host signals a bus error when a long word is read from this address
    // (the MMU reads its descriptors with read32), optionally with its own frame
    // or, with berrWrite, when a word is written to it (the MMU updates the
    // U and M bits of a descriptor with write16)
    u32 berrAddr = 0xFFFFFFFF;
    bool berrWrite = false;
    bool berrCustom = false;
    StackFrame berrFrame = {};

    // Physical address that signals a bus error on any read or write
    u32 faultAddr = 0xFFFFFFFF;

    // The host asserts CIIN for this 4 KB page (physical address)
    u32 ciinPage = 0xFFFFFFFF;

    u8 dsack(u32 addr) const override { return portDsack; }
    bool ciin(u32 addr) const override { return (addr & 0xFFFFF000) == ciinPage; }
    u8 read8(u32 addr) const override { if (addr == faultAddr) throw BusError(addr); if ((addr & 0xFFFFF) >= 0x20000) smallReads++; return ram[addr & 0xFFFFF]; }
    u16 read16(u32 addr) const override { return read8(addr) << 8 | read8(addr + 1); }
    u32 read32(u32 addr) const override
    {
        if ((addr & 0xFFFFF) == berrAddr && !berrWrite) {
            if (berrCustom) throw BusError(berrFrame);
            throw BusError(addr);
        }
        if (addr == faultAddr) throw BusError(addr);
        if ((addr & 0xFFFFF) >= 0x20000) longReads.push_back(addr & 0xFFFFF);
        return ram[addr & 0xFFFFF] << 24 | ram[(addr + 1) & 0xFFFFF] << 16 | ram[(addr + 2) & 0xFFFFF] << 8 | ram[(addr + 3) & 0xFFFFF];
    }
    void write8(u32 addr, u8 val) const override { if (addr == faultAddr) throw BusError(addr); ram[addr & 0xFFFFF] = val; }
    void write16(u32 addr, u16 val) const override
    {
        if ((addr & 0xFFFFF) == berrAddr && berrWrite) throw BusError(addr);
        write8(addr, val >> 8); write8(addr + 1, val & 0xFF);
    }
    void write32(u32 addr, u32 val) const override { write16(addr, val >> 16); write16(addr + 2, val & 0xFFFF); }

    void didEnableMMU() override { enabled++; }
    void didDisableMMU() override { disabled++; }

    static constexpr u32 codeStart = 0x1000;
    static constexpr u32 stackStart = 0x0F00;

    TestCPU(CPUModel cpuModel = CPUModel::M68030)
    {
        setModel(cpuModel);

        // Reset vector
        write32(0, stackStart);
        write32(4, codeStart);
        reset();
    }

    // Continues the program at a given address
    void jump(u32 addr) { debugger.jump(addr); }

    // Executes a sequence of words as a program
    void run(std::initializer_list<u16> words, int instructions = 1)
    {
        u32 addr = codeStart;
        for (auto w : words) { write16(addr, w); addr += 2; }
        write16(addr, 0x4E71);     // NOP
        write16(addr + 2, 0x4E71);

        debugger.jump(codeStart);
        for (int i = 0; i < instructions; i++) execute();
    }
};


//
// Translation tables
//

/* Page size is 4 KB with a two-level table structure (10 + 10 index bits):
 *
 *      Logical    Physical
 *      0x0000     0x0000    (vectors, stack)
 *      0x1000     0x1000    (code)
 *      0x2000     0x5000    (relocated)
 *      0x3000     ---       (invalid)
 *      0x4000     0x6000    (write protected)
 *      0x5000     0x7000
 */
constexpr u32 tableA = 0x10000;
constexpr u32 tableB = 0x11000;

constexpr u32 TC_E     = 1 << 31;
constexpr u32 TC_SRE   = 1 << 25;
constexpr u32 TC_4K_2L = 0xC << 20 | 0xA << 12 | 0xA << 8;   // PS = 12, IS = 0, TIA = 10, TIB = 10

u64 rootPointer(u32 table, int dt, u16 limit = 0x7FFF, bool lu = false)
{
    return u64(lu) << 63 | u64(limit & 0x7FFF) << 48 | u64(dt) << 32 | table;
}

void setupShortTables(TestCPU &cpu)
{
    cpu.write32(tableA, tableB | 2);                // Table descriptor (short)
    cpu.write32(tableB + 4 * 0, 0x0000 | 1);        // Page descriptors (short)
    cpu.write32(tableB + 4 * 1, 0x1000 | 1);
    cpu.write32(tableB + 4 * 2, 0x5000 | 1);
    cpu.write32(tableB + 4 * 3, 0);                 // Invalid
    cpu.write32(tableB + 4 * 4, 0x6000 | 1 | 4);    // Write protected
    cpu.write32(tableB + 4 * 5, 0x7000 | 1);

    cpu.mmu.mmu030.crp = rootPointer(tableA, 2);
    cpu.mmu.mmu030.srp = cpu.mmu.mmu030.crp;
    cpu.mmu.mmu030.setTC(TC_E | TC_4K_2L);

    // Bus error vector
    cpu.write32(2 * 4, 0x1800);
}

TEST_CASE("Disabled")
{
    TestCPU cpu;
    setupShortTables(cpu);
    cpu.mmu.mmu030.setTC(TC_4K_2L);                          // E bit is cleared

    // Without the E bit, logical addresses are physical addresses
    cpu.write32(0x2004, 0xCAFEBABE);
    cpu.reg.a[0] = 0x2004;
    cpu.run({ 0x2010 });                            // MOVE.L (A0),D0
    CHECK(cpu.reg.d[0] == 0xCAFEBABE);
}

TEST_CASE("Transparent cache inhibition with TC.E clear")
{
    for (bool second : { false, true }) {
        for (bool inhibit : { false, true }) {
            CAPTURE(second);
            CAPTURE(inhibit);
            TestCPU cpu;
            cpu.setCACR(CACR::ED);
            // Match supervisor data reads at 0x00xxxxxx (MC68030UM 9.7.3).
            u32 tt = 0x8250 | (inhibit ? 0x400 : 0);
            if (second) cpu.mmu.mmu030.setTT1(tt); else cpu.mmu.mmu030.setTT0(tt);

            cpu.setA(0, 0x20000);
            cpu.write32(0x20000, 0x11223344);
            cpu.run({ 0x2010 });                    // MOVE.L (A0),D0
            REQUIRE(cpu.getD(0) == 0x11223344);
            cpu.write32(0x20000, 0x55667788);       // External writer
            cpu.run({ 0x2010 });
            CHECK(cpu.getD(0) == (inhibit ? 0x55667788 : 0x11223344));
        }
    }
}

TEST_CASE("Short Tables")
{
    TestCPU cpu;
    setupShortTables(cpu);

    // Read from a relocated page
    cpu.write32(0x5004, 0xCAFEBABE);
    cpu.reg.a[0] = 0x2004;
    cpu.run({ 0x2010 });                            // MOVE.L (A0),D0
    CHECK(cpu.reg.d[0] == 0xCAFEBABE);

    // The page offset is preserved
    cpu.write32(0x5FFC, 0x12345678);
    cpu.reg.a[0] = 0x2FFC;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x12345678);

    // Write to a relocated page
    cpu.reg.d[1] = 0xDEADBEEF;
    cpu.reg.a[0] = 0x2008;
    cpu.run({ 0x2081 });                            // MOVE.L D1,(A0)
    CHECK(cpu.read32(0x5008) == 0xDEADBEEF);
    CHECK(cpu.read32(0x2008) == 0);

    // Reading from an identity mapped page
    cpu.write32(0x1900, 0x0BADF00D);
    cpu.reg.a[0] = 0x1900;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x0BADF00D);
}

TEST_CASE("Update Bits")
{
    TestCPU cpu;
    setupShortTables(cpu);

    // A read access sets the U bit of the page descriptor
    cpu.reg.a[0] = 0x5000;
    cpu.run({ 0x2010 });
    CHECK((cpu.read32(tableB + 4 * 5) & 0x18) == 0x08);

    // A write access sets the U and the M bit
    cpu.reg.a[0] = 0x5000;
    cpu.run({ 0x2081 });
    CHECK((cpu.read32(tableB + 4 * 5) & 0x18) == 0x18);

    // The table descriptor has been marked as used, too
    CHECK((cpu.read32(tableA) & 0x08) == 0x08);
}

TEST_CASE("Faults")
{
    // Access to an invalid page
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(0x3000, 0x11223344);
        cpu.reg.a[0] = 0x3000;
        cpu.reg.d[0] = 0;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.pc0 == 0x1800);               // The CPU jumped to the bus error handler
        CHECK(cpu.reg.d[0] == 0);
    }

    // Write access to a write protected page
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(0x6000, 0x11111111);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read32(0x6000) == 0x11111111);
    }

    // Read access to a write protected page
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(0x6004, 0x55667788);
        cpu.reg.a[0] = 0x4004;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.pc0 != 0x1800);
        CHECK(cpu.reg.d[0] == 0x55667788);
    }

    // Access to an address that is not covered by the table
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.reg.a[0] = 0x00400000;                  // Index 1 of table A is invalid
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.pc0 == 0x1800);
    }

    // Table index exceeds the limit of the root pointer
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(tableA + 4, tableB | 2);        // Make index 1 valid ...
        cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(tableA, 2, 0);   // ... but limit the index to 0
        cpu.reg.a[0] = 0x00400000;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.pc0 == 0x1800);
    }
}

TEST_CASE("Early Termination")
{
    TestCPU cpu;
    setupShortTables(cpu);

    // The root pointer terminates the lookup: Physical = Table address + Logical address
    cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(0x20000, 1);
    cpu.mmu.mmu030.setTC(TC_E | TC_4K_2L);

    // Move the code and the stack to the new location
    cpu.write16(0x20000 + TestCPU::codeStart, 0x2010);
    cpu.write16(0x20000 + TestCPU::codeStart + 2, 0x4E71);
    cpu.write16(0x20000 + TestCPU::codeStart + 4, 0x4E71);
    cpu.write32(0x30004, 0xCAFEBABE);
    cpu.reg.a[0] = 0x10004;                         // Physical address 0x30004
    // Debugger::jump prefetches without translation, so mirror the first words
    cpu.write16(TestCPU::codeStart, 0x2010);
    cpu.write16(TestCPU::codeStart + 2, 0x4E71);
    cpu.debugger.jump(TestCPU::codeStart);
    cpu.execute();
    CHECK(cpu.reg.d[0] == 0xCAFEBABE);
}

TEST_CASE("Long Tables")
{
    TestCPU cpu;
    setupShortTables(cpu);

    static constexpr u32 longA = 0x12000;
    static constexpr u32 longB = 0x13000;

    // Long descriptors are 8 bytes wide. Table descriptors: DT = 3
    cpu.write32(longA,     0x7FFF0003);             // Limit = 0x7FFF, upper limit
    cpu.write32(longA + 4, longB);

    // Page descriptors
    auto page = [&](int idx, u32 phys, u32 flags) {
        cpu.write32(longB + 8 * idx,     flags | 1);
        cpu.write32(longB + 8 * idx + 4, phys);
    };
    page(0, 0x0000, 0);
    page(1, 0x1000, 0);
    page(2, 0x5000, 0);
    page(4, 0x6000, 0x04);                          // Write protected
    page(5, 0x7000, 0x100);                         // Supervisor only

    cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(longA, 3);

    // Read from a relocated page
    cpu.write32(0x5004, 0xCAFEBABE);
    cpu.reg.a[0] = 0x2004;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0xCAFEBABE);

    // Write to a relocated page
    cpu.reg.d[1] = 0xDEADBEEF;
    cpu.reg.a[0] = 0x2008;
    cpu.run({ 0x2081 });
    CHECK(cpu.read32(0x5008) == 0xDEADBEEF);

    // Write to a write protected page
    cpu.write32(0x6000, 0x11111111);
    cpu.reg.a[0] = 0x4000;
    cpu.reg.d[1] = 0x22222222;
    cpu.run({ 0x2081 });
    CHECK(cpu.reg.pc0 == 0x1800);
    CHECK(cpu.read32(0x6000) == 0x11111111);
}

TEST_CASE("Supervisor Root Pointer")
{
    TestCPU cpu;
    setupShortTables(cpu);

    // With SRE set, the supervisor uses the SRP and the user uses the CRP.
    // The user map is empty.
    cpu.mmu.mmu030.setTC(TC_E | TC_SRE | TC_4K_2L);
    cpu.mmu.mmu030.crp = rootPointer(tableA + 0x800, 2);   // Table without valid descriptors

    // Supervisor mode
    cpu.write32(0x5004, 0xCAFEBABE);
    cpu.reg.a[0] = 0x2004;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0xCAFEBABE);
}

TEST_CASE("PMove")
{
    TestCPU cpu;
    cpu.reg.a[0] = 0x2000;

    // PMOVE (A0),CRP
    cpu.write32(0x2000, 0x7FFF0002);
    cpu.write32(0x2004, 0x00012340);
    cpu.run({ 0xF010, 0x4C00 });
    CHECK(cpu.mmu.mmu030.crp == 0x7FFF000200012340ULL);

    // PMOVE CRP,(A0)
    cpu.reg.a[0] = 0x2100;
    cpu.run({ 0xF010, 0x4E00 });
    CHECK((cpu.read32(0x2100) == 0x7FFF0002 && cpu.read32(0x2104) == 0x00012340));

    // PMOVE (A0),SRP and PMOVE SRP,(A0)
    cpu.reg.a[0] = 0x2000;
    cpu.write32(0x2000, 0x80010001);
    cpu.write32(0x2004, 0x00004560);
    cpu.run({ 0xF010, 0x4800 });
    CHECK(cpu.mmu.mmu030.srp == 0x8001000100004560ULL);
    cpu.reg.a[0] = 0x2200;
    cpu.run({ 0xF010, 0x4A00 });
    CHECK((cpu.read32(0x2200) == 0x80010001 && cpu.read32(0x2204) == 0x00004560));

    // PMOVE (A0),TT0 / TT1 and back
    cpu.reg.a[0] = 0x2300;
    cpu.write32(0x2300, 0x1234ABCD);
    cpu.run({ 0xF010, 0x0800 });
    CHECK(cpu.mmu.mmu030.tt0 == 0x1234ABCD);
    cpu.run({ 0xF010, 0x0C00 });
    CHECK(cpu.mmu.mmu030.tt1 == 0x1234ABCD);
    cpu.reg.a[0] = 0x2310;
    cpu.run({ 0xF010, 0x0A00 });
    CHECK(cpu.read32(0x2310) == 0x1234ABCD);
    cpu.reg.a[0] = 0x2320;
    cpu.run({ 0xF010, 0x0E00 });
    CHECK(cpu.read32(0x2320) == 0x1234ABCD);

    // PMOVE (A0),MMUSR and back
    cpu.reg.a[0] = 0x2400;
    cpu.write16(0x2400, 0xA5A5);
    cpu.run({ 0xF010, 0x6000 });
    CHECK(cpu.mmu.mmu030.mmusr == 0xA5A5);
    cpu.reg.a[0] = 0x2410;
    cpu.run({ 0xF010, 0x6200 });
    CHECK(cpu.read16(0x2410) == 0xA5A5);
}

TEST_CASE("Enable Disable")
{
    TestCPU cpu;
    cpu.reg.a[0] = 0x2000;

    // PMOVE (A0),TC: Enable the MMU with an identity mapping (early termination)
    cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(0, 1);
    cpu.write32(0x2000, TC_E | TC_4K_2L);
    cpu.run({ 0xF010, 0x4000 });
    CHECK(cpu.mmu.mmu030.tc == (TC_E | TC_4K_2L));
    CHECK((cpu.enabled == 1 && cpu.disabled == 0));

    // The MMU is active: Redirect the root pointer
    cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(0x20000, 1);
    cpu.write32(0x20000 + 0x2000, 0);
    cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(0, 1);

    // PMOVE (A0),TC: Disable the MMU
    cpu.write32(0x2000, TC_4K_2L);
    cpu.run({ 0xF010, 0x4000 });
    CHECK(cpu.mmu.mmu030.tc == TC_4K_2L);
    CHECK((cpu.enabled == 1 && cpu.disabled == 1));

    // PMOVE TC,(A0)
    cpu.reg.a[0] = 0x2100;
    cpu.run({ 0xF010, 0x4200 });
    CHECK(cpu.read32(0x2100) == TC_4K_2L);

    // RESET disables the MMU
    cpu.mmu.mmu030.setTC(TC_E | TC_4K_2L);
    cpu.mmu.mmu030.crp = cpu.mmu.mmu030.srp = rootPointer(0, 1);
    cpu.run({ 0x4E70 });
    CHECK(!(cpu.mmu.mmu030.tc & TC_E));
}

TEST_CASE("Transparent Translation")
{
    TestCPU cpu;
    cpu.reg.a[0] = 0x2000;

    // TT0: Match addresses 0x20xxxxxx, ignore R/W, function code = 1 (user data)
    cpu.mmu.mmu030.tt0 = 0x20000000 | 1 << 15 | 1 << 8 | 1 << 4;

    // PTESTR #1,(A0),#0 with a matching address
    cpu.reg.a[0] = 0x20001234;
    cpu.run({ 0xF010, 0x8000 | 1 << 9 | 0x11 });
    CHECK((cpu.mmu.mmu030.mmusr & 0x40));

    // Non-matching address
    cpu.reg.a[0] = 0x30001234;
    cpu.run({ 0xF010, 0x8000 | 1 << 9 | 0x11 });
    CHECK(!(cpu.mmu.mmu030.mmusr & 0x40));
}

TEST_CASE("Translation Bypass")
{
    TestCPU cpu;
    setupShortTables(cpu);
    cpu.write32(0x2004, 0x11111111);
    cpu.write32(0x5004, 0x22222222);
    cpu.reg.a[0] = 0x2004;

    // Without TT, the page is relocated
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x22222222);

    // TT0: Address 0x00xxxxxx, any function code, read and write
    cpu.mmu.mmu030.tt0 = 1 << 15 | 1 << 8 | 7;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x11111111);

    // A different address base doesn't match
    cpu.mmu.mmu030.tt0 = 0x20000000 | 1 << 15 | 1 << 8 | 7;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x22222222);

    // Ignoring all address bits matches everything
    cpu.mmu.mmu030.tt0 = 0x20000000 | 0xFF << 16 | 1 << 15 | 1 << 8 | 7;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x11111111);

    // TT1 works the same way, and a read-only TT (RWM = 0, RW = 1) ignores writes
    cpu.mmu.mmu030.tt0 = 0;
    cpu.mmu.mmu030.tt1 = 1 << 15 | 1 << 9 | 0xFF << 16 | 7;
    cpu.run({ 0x2010 });
    CHECK(cpu.reg.d[0] == 0x11111111);
    cpu.reg.d[1] = 0xDEADBEEF;
    cpu.run({ 0x2081 });                        // MOVE.L D1,(A0) is translated
    CHECK(cpu.read32(0x5004) == 0xDEADBEEF);

    // Function code mismatch
    cpu.mmu.mmu030.tt1 = 1 << 15 | 1 << 8 | 0xFF << 16 | 1 << 4;   // User data only
    cpu.run({ 0x2010 });                        // Supervisor data access
    CHECK(cpu.reg.d[0] == 0xDEADBEEF);
}

TEST_CASE("PTest")
{
    TestCPU cpu;
    setupShortTables(cpu);
    cpu.mmu.mmu030.setTC(TC_E | TC_4K_2L);

    // PTESTR #1,(A0),#2,A1 (user data, level 2, return the descriptor address)
    auto ptest = [&](u32 addr, bool read, int level, bool a) {
        cpu.reg.a[0] = addr;
        cpu.reg.a[1] = 0xDEAD0000;
        cpu.run({ 0xF010, u16(0x8000 | level << 10 | read << 9 | a << 8 | a << 5 | 0x11) });
    };

    // Valid page: Two levels, no error bits
    ptest(0x2000, true, 2, true);
    CHECK((cpu.mmu.mmu030.mmusr & 0xEE07) == 2);
    CHECK(cpu.reg.a[1] == tableB + 4 * 2);

    // Level 1 stops at the table descriptor
    ptest(0x2000, true, 1, true);
    CHECK((cpu.mmu.mmu030.mmusr & 0xEE07) == 1);
    CHECK(cpu.reg.a[1] == tableA);

    // Invalid page
    ptest(0x3000, true, 7, true);
    CHECK((cpu.mmu.mmu030.mmusr & 0x0400) == 0x0400);
    CHECK(cpu.reg.a[1] == tableB + 4 * 3);

    // Write-protected page
    ptest(0x4000, false, 7, false);
    CHECK((cpu.mmu.mmu030.mmusr & 0x0800) == 0x0800);
    CHECK(cpu.reg.a[1] == 0xDEAD0000);              // A bit not set

    // PTEST doesn't modify the tables
    u32 before = cpu.read32(tableB + 4 * 5);
    ptest(0x5000, false, 7, false);
    CHECK(cpu.read32(tableB + 4 * 5) == before);

    // Level 0 without TT: The ATC is empty
    ptest(0x2000, true, 0, false);
    CHECK((cpu.mmu.mmu030.mmusr & 0x0400) == 0x0400);

    // The A bit is illegal for level 0
    cpu.write32(4 * 4, 0x1900);                     // Illegal instruction vector
    cpu.write32(11 * 4, 0x1900);                    // Line F vector
    ptest(0x2000, true, 0, true);
    CHECK(cpu.reg.pc0 == 0x1900);
}

TEST_CASE("ATC")
{
    TestCPU cpu;
    setupShortTables(cpu);
    cpu.write32(0x5004, 0x11111111);
    cpu.write32(0x6004, 0x22222222);

    auto load = [&](u32 addr) { cpu.reg.a[0] = addr; cpu.run({ 0x2010 }); return cpu.reg.d[0]; };
    auto ptest0 = [&](u32 addr, int fc) {
        cpu.reg.a[0] = addr;
        cpu.run({ 0xF010, u16(0x8000 | 1 << 9 | 0x10 | fc) });
        return cpu.mmu.mmu030.mmusr;
    };

    // Before the first access, the ATC doesn't know the page
    CHECK(ptest0(0x2000, 5) == 0x0400);

    // Translation creates an ATC entry (supervisor data, FC = 5)
    CHECK(load(0x2004) == 0x11111111);
    CHECK(ptest0(0x2000, 5) == 0);
    CHECK(ptest0(0x2000, 1) == 0x0400);

    // Changing the table has no effect while the entry is cached
    cpu.write32(tableB + 4 * 2, 0x6000 | 1);
    CHECK(load(0x2004) == 0x11111111);

    // PFLUSHA drops the entry
    cpu.run({ 0xF000, 0x2400 });
    CHECK(ptest0(0x2000, 5) == 0x0400);
    CHECK(load(0x2004) == 0x22222222);

    // PFLUSH #5,#7,(A0) flushes a single page ...
    cpu.write32(tableB + 4 * 2, 0x5000 | 1);
    cpu.reg.a[0] = 0x2000;
    cpu.run({ 0xF010, 0x3800 | 7 << 5 | 0x10 | 5 });
    CHECK(load(0x2004) == 0x11111111);

    // ... and PFLUSH #1,#7 flushes by function code only (nothing to flush here)
    cpu.write32(tableB + 4 * 2, 0x6000 | 1);
    cpu.run({ 0xF000, 0x3000 | 7 << 5 | 0x10 | 1 });
    CHECK(load(0x2004) == 0x11111111);
    cpu.run({ 0xF000, 0x3000 | 7 << 5 | 0x10 | 5 });
    CHECK(load(0x2004) == 0x22222222);

    // PMOVE to a translation register flushes the ATC
    cpu.write32(tableB + 4 * 2, 0x5000 | 1);
    cpu.reg.a[0] = 0x1800;                          // (identity mapped)
    cpu.write32(0x1800, 0x7FFF0002);
    cpu.write32(0x1804, tableA);
    cpu.run({ 0xF010, 0x4C00 });                    // PMOVE (A0),CRP
    CHECK(load(0x2004) == 0x11111111);

    // PLOAD creates an entry, including the write-protect state
    cpu.run({ 0xF000, 0x2400 });
    cpu.reg.a[0] = 0x4000;
    cpu.run({ 0xF010, 0x2000 | 0x10 | 5 });         // PLOADW #5,(A0)
    CHECK(ptest0(0x4000, 5) == 0x0800);

    // Invalid pages are cached, too
    cpu.run({ 0xF000, 0x2400 });
    cpu.write32(0x3004, 0);
    cpu.reg.a[0] = 0x3004;
    cpu.write32(2 * 4, 0x1800);
    cpu.run({ 0x2010 });                            // Bus error
    CHECK(ptest0(0x3000, 5) == 0x8400);
}


TEST_CASE("Bus Fault Frames")
{
    // A read fault pushes a long bus fault frame (format $B)
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.reg.a[0] = 0x3000;
        cpu.run({ 0x2018, 0xABCD, 0xEF01 });        // MOVE.L (A0)+,D0

        u32 sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 92);
        CHECK(cpu.read32(sp + 0x18) == 0);                              // Data output buffer
        CHECK(cpu.read16(sp + 0x0C) == 0xABCD);                         // Instruction pipe stage C
        CHECK(cpu.read16(sp + 0x0E) == 0xEF01);                         // Instruction pipe stage B
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart);                // Restart address
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::RW | SSW030::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x3000);                         // Fault address
        CHECK(cpu.reg.a[0] == 0x3000);                                  // A0 has been rolled back
    }

    // A write fault pushes a short bus fault frame (format $A)
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x20C1, 0x1234, 0x5678 });        // MOVE.L D1,(A0)+

        u32 sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 32);
        CHECK(cpu.read32(sp + 0x18) == 0x22222222);                     // Data output buffer
        CHECK(cpu.read16(sp + 0x0C) == 0x1234);                         // Instruction pipe stage C
        CHECK(cpu.read16(sp + 0x0E) == 0x5678);                         // Instruction pipe stage B
        CHECK(cpu.read16(sp + 6) == (0xA000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x4000);
        CHECK(cpu.reg.a[0] == 0x4000);
    }

    // A byte access reports its size
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.reg.a[0] = 0x3001;
        cpu.run({ 0x1010 });                        // MOVE.B (A0),D0
        CHECK((cpu.read16(cpu.reg.sp + 0x0A) & 0x30) == SSW030::SIZ_B);
    }

    // The instruction is restarted when the handler returns with RTE
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(0x8004, 0xCAFEBABE);
        cpu.write16(0x1800, 0x4E73);                // RTE
        cpu.reg.a[0] = 0x3004;
        cpu.reg.sr.ipl = 0;
        cpu.run({ 0x2018 });                        // MOVE.L (A0)+,D0
        CHECK(cpu.reg.pc0 == 0x1800);

        // Map the page and return
        cpu.write32(tableB + 4 * 3, 0x8000 | 1);
        cpu.mmu.mmu030.atcFlush();
        cpu.execute();                              // RTE
        CHECK(cpu.reg.sp == TestCPU::stackStart);
        CHECK(cpu.reg.pc0 == TestCPU::codeStart);
        cpu.execute();                              // MOVE.L (A0)+,D0
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);
        CHECK(cpu.reg.a[0] == 0x3008);
    }

    // A fault while prefetching the next instruction aborts the current one
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(tableB + 4 * 5, 0x7000 | 1);
        cpu.write16(0x7FFC, 0x5291);                // ADDQ.L #1,(A1) at logical address 0x5FFC
        cpu.write16(0x7FFE, 0x4E71);                // Followed by a NOP in the same page
        cpu.write32(0x5000, 41);                    // Logical address 0x2000
        cpu.write16(0x1800, 0x4E73);                // RTE
        cpu.reg.a[1] = 0x2000;
        cpu.jump(0x5FFC);                           // The next page (0x6000) is invalid
        cpu.execute();

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));
        CHECK(cpu.read32(sp + 2) == 0x5FFC);        // Restart address
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::FB | SSW030::RB | SSW030::RW | SSW030::SIZ_W | FC::SUPERVISOR_PROG));
        CHECK(cpu.read32(sp + 0x10) == 0x6000);
        CHECK(cpu.read32(0x5000) == 41);            // The memory is still untouched

        // Map the page and return. The memory is updated exactly once.
        cpu.write32(tableB + 4 * 6, 0x9000 | 1);
        cpu.mmu.mmu030.atcFlush();
        cpu.execute();                              // RTE
        cpu.execute();                              // ADDQ.L #1,(A1)
        CHECK(cpu.read32(0x5000) == 42);
        CHECK(cpu.reg.pc0 == 0x5FFE);
    }
}

TEST_CASE("Models")
{
    // The MMU is part of the CPU. Only the 68030, 68LC040 and 68040 have one.
    CHECK(!TestCPU(CPUModel::M68000).hasMMU());
    CHECK(!TestCPU(CPUModel::M68020).hasMMU());
    CHECK(!TestCPU(CPUModel::M68EC030).hasMMU());
    CHECK(TestCPU(CPUModel::M68030).hasMMU());
    CHECK(!TestCPU(CPUModel::M68EC040).hasMMU());
    CHECK(TestCPU(CPUModel::M68LC040).hasMMU());
    CHECK(TestCPU(CPUModel::M68040).hasMMU());

    // The MMU type follows the CPU model
    CHECK(TestCPU(CPUModel::M68030).mmu.getModel() == MMUModel::M68030);
    CHECK(TestCPU(CPUModel::M68LC040).mmu.getModel() == MMUModel::M68040);
    CHECK(TestCPU(CPUModel::M68040).mmu.getModel() == MMUModel::M68040);
    CHECK(TestCPU(CPUModel::M68020).mmu.getModel() == MMUModel::NONE);

    // Changing the CPU model changes the MMU
    TestCPU cpu(CPUModel::M68030);
    CHECK(cpu.hasMMU());
    cpu.setModel(CPUModel::M68EC030);
    CHECK(!cpu.hasMMU());
    cpu.setModel(CPUModel::M68040);
    CHECK(cpu.mmu.getModel() == MMUModel::M68040);
    cpu.setModel(CPUModel::M68020);
    CHECK(!cpu.hasMMU());
}

/* The 68EC030 has no MMU, but it does not trap the MMU instructions either.
 * Like UAE, Moira executes them without translating any addresses.
 */
TEST_CASE("68EC030")
{
    SUBCASE("PMOVE stores and reloads the registers") {

        TestCPU cpu(CPUModel::M68EC030);

        // PMOVE (A0),TT0 / TT1 and back (AC0 / AC1 on the 68EC030)
        cpu.reg.a[0] = 0x2300;
        cpu.write32(0x2300, 0x1234ABCD);
        cpu.run({ 0xF010, 0x0800 });
        CHECK(cpu.mmu.mmu030.tt0 == 0x1234ABCD);
        cpu.run({ 0xF010, 0x0C00 });
        CHECK(cpu.mmu.mmu030.tt1 == 0x1234ABCD);
        cpu.reg.a[0] = 0x2310;
        cpu.run({ 0xF010, 0x0E00 });
        CHECK(cpu.read32(0x2310) == 0x1234ABCD);

        // PMOVE (A0),CRP and back
        cpu.reg.a[0] = 0x2000;
        cpu.write32(0x2000, 0x7FFF0002);
        cpu.write32(0x2004, 0x00012340);
        cpu.run({ 0xF010, 0x4C00 });
        CHECK(cpu.mmu.mmu030.crp == 0x7FFF000200012340ULL);
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0xF010, 0x4E00 });
        CHECK((cpu.read32(0x2100) == 0x7FFF0002 && cpu.read32(0x2104) == 0x00012340));

        // PMOVE (A0),MMUSR and back
        cpu.reg.a[0] = 0x2400;
        cpu.write16(0x2400, 0xA5A5);
        cpu.run({ 0xF010, 0x6000 });
        cpu.reg.a[0] = 0x2410;
        cpu.run({ 0xF010, 0x6200 });
        CHECK(cpu.read16(0x2410) == 0xA5A5);
    }

    SUBCASE("Setting the E bit does not enable address translation") {

        TestCPU cpu(CPUModel::M68EC030);
        setupShortTables(cpu);                      // Maps 0x2000 to 0x5000 on a 68030
        cpu.mmu.mmu030.setTC(0);

        // PMOVE (A0),TC
        int enabled = cpu.enabled;
        cpu.reg.a[0] = 0x2800;
        cpu.write32(0x2800, TC_E | TC_4K_2L);
        cpu.run({ 0xF010, 0x4000 });
        CHECK(cpu.mmu.mmu030.tc == (TC_E | TC_4K_2L));
        CHECK(cpu.enabled == enabled);
        CHECK(!cpu.mmu.isEnabled());

        // PMOVE TC,(A0)
        cpu.reg.a[0] = 0x2810;
        cpu.run({ 0xF010, 0x4200 });
        CHECK(cpu.read32(0x2810) == (TC_E | TC_4K_2L));

        // Logical addresses are physical addresses
        cpu.write32(0x2004, 0xCAFEBABE);
        cpu.write32(0x5004, 0xDEADBEEF);
        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);
    }

    SUBCASE("PTEST clears MMUSR, PLOAD and PFLUSH have no effect") {

        TestCPU cpu(CPUModel::M68EC030);
        setupShortTables(cpu);
        cpu.mmu.mmu030.setTC(0);
        cpu.mmu.mmu030.tc = TC_E | TC_4K_2L;

        // PTESTR #1,(A0),#7,A1
        cpu.mmu.mmu030.mmusr = 0xFFFF;
        cpu.reg.a[0] = 0x2000;
        cpu.reg.a[1] = 0xDEAD0000;
        cpu.run({ 0xF010, u16(0x8000 | 7 << 10 | 1 << 9 | 1 << 8 | 1 << 5 | 0x11) });
        CHECK(cpu.mmu.mmu030.mmusr == 0);
        CHECK(cpu.reg.a[1] == 0xDEAD0000);
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);

        // PLOADR #1,(A0)
        cpu.run({ 0xF010, 0x2211 });
        for (auto &e : cpu.mmu.mmu030.atc) CHECK(!e.valid);
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);

        // PFLUSHA
        cpu.run({ 0xF000, 0x2400 });
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
    }

    SUBCASE("Invalid encodings raise a Line-F exception") {

        TestCPU cpu(CPUModel::M68EC030);
        cpu.write32(4 * 4, 0x1900);                 // Illegal instruction vector
        cpu.write32(11 * 4, 0x1900);                // Line F vector

        // PMOVE D0,TT0 (data register direct is not allowed)
        cpu.run({ 0xF000, 0x0800 });
        CHECK(cpu.reg.pc0 == 0x1900);
    }

    SUBCASE("The disassembler decodes the MMU instructions") {

        TestCPU cpu(CPUModel::M68EC030);
        cpu.write16(0x1000, 0xF010);
        cpu.write16(0x1002, 0x0800);
        std::string s = cpu.disassemble("%i", 0x1000);
        for (auto &c : s) c = char(std::tolower(c));
        CHECK(s.find("pmove") != std::string::npos);
    }
}

constexpr u32 dataBase = 0x20000;

TEST_CASE("Partial write allocation across user and supervisor tags")
{
    for (bool word : { false, true }) {
        for (bool allocate : { false, true }) {
            CAPTURE(word);
            CAPTURE(allocate);
            TestCPU cpu;
            cpu.setCACR(CACR::ED | (allocate ? CACR::WA : 0));
            cpu.setA(0, dataBase);
            cpu.setD(1, 0xAABB);
            cpu.write32(dataBase, 0x11223344);
            cpu.run({ 0x2010 });                    // Supervisor fills the cache
            REQUIRE(cpu.getD(0) == 0x11223344);

            auto sr = cpu.getSR();
            cpu.setSR(sr & ~0x2000);
            cpu.run({ u16(word ? 0x3081 : 0x1081) });  // MOVE.W/B D1,(A0)
            cpu.setSR(sr);
            u32 updated = word ? 0xAABB3344 : 0xBB223344;
            REQUIRE(cpu.read32(dataBase) == updated);
            cpu.run({ 0x2010 });
            CHECK(cpu.getD(0) == (allocate ? updated : 0x11223344));
        }
    }
}

TEST_CASE("Data Cache")
{
    // Without a cache, data accesses always reach the bus
    {
        TestCPU cpu;
        cpu.write32(dataBase, 0x11223344);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010, 0x2010 }, 2);             // MOVE.L (A0),D0 (twice)
        CHECK(cpu.reg.d[0] == 0x11223344);
        CHECK(cpu.smallReads == 8);
    }

    // With the cache enabled, the second access is a hit
    {
        TestCPU cpu;
        cpu.write32(dataBase, 0x11223344);
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010, 0x2010 }, 2);
        CHECK(cpu.reg.d[0] == 0x11223344);
        CHECK(cpu.smallReads == 4);                 // One longword fetch via a 16-bit port

        // Subword accesses are served from the cached longword
        cpu.run({ 0x1028, 0x0003 }, 1);             // MOVE.B 3(A0),D0
        CHECK((cpu.reg.d[0] & 0xFF) == 0x44);
        CHECK(cpu.smallReads == 4);
    }

    // Write-through: Memory is updated, a cached longword is updated, too
    {
        TestCPU cpu;
        cpu.write32(dataBase, 0x11223344);
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010 });                        // Fill
        cpu.reg.d[1] = 0xAA;
        cpu.run({ 0x1141, 0x0001 });                // MOVE.B D1,1(A0)
        CHECK(cpu.ram[dataBase + 1] == 0xAA);
        int reads = cpu.smallReads;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x11AA3344);
        CHECK(cpu.smallReads == reads);
    }

    // A write miss does not allocate, unless WA is set
    {
        TestCPU cpu;
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = dataBase;
        cpu.reg.d[1] = 0x55667788;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)
        cpu.run({ 0x2010 });
        CHECK(cpu.smallReads == 4);

        TestCPU cpu2;
        cpu2.setCACR(CACR::ED | CACR::WA);
        cpu2.reg.a[0] = dataBase;
        cpu2.reg.d[1] = 0x55667788;
        cpu2.run({ 0x2081 });
        cpu2.run({ 0x2010 });
        CHECK(cpu2.smallReads == 0);
        CHECK(cpu2.reg.d[0] == 0x55667788);
    }

    // Clearing and freezing
    {
        TestCPU cpu;
        cpu.write32(dataBase, 0x11223344);
        cpu.setCACR(CACR::ED | CACR::FD);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010, 0x2010 }, 2);
        CHECK(cpu.smallReads == 8);                 // Frozen: no allocation

        cpu.setCACR(CACR::ED);
        cpu.run({ 0x2010, 0x2010 }, 2);
        CHECK(cpu.smallReads == 12);
        cpu.setCACR(CACR::ED | CACR::CD);           // Clear
        cpu.run({ 0x2010 });
        CHECK(cpu.smallReads == 16);

        cpu.setCACR(CACR::ED | CACR::CED);          // Clear entry selected by CAAR
        cpu.setCAAR(dataBase);
        cpu.setCACR(CACR::ED | CACR::CED);
        cpu.run({ 0x2010 });
        CHECK(cpu.smallReads == 20);
    }

    // Logical tagging: A hit does not involve the MMU
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(0x5000, 0xCAFEBABE);            // Physical page of logical 0x2000
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = 0x2000;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);

        // Invalidate the page, the cached longword is still reachable
        cpu.write32(tableB + 4 * 2, 0);
        cpu.mmu.mmu030.atcFlush();
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);
        CHECK(cpu.reg.sp == TestCPU::stackStart);   // No exception
    }

    // Cache-inhibited pages bypass the cache
    {
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(tableB + 4 * 2, 0x5000 | 1 | 0x40);     // CI bit
        cpu.write32(0x5000, 0xCAFEBABE);
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = 0x2000;
        cpu.run({ 0x2010, 0x2010 }, 2);
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);
        CHECK(cpu.smallReads == 0);                 // (data region only counts >= 0x20000)
        cpu.write32(0x5000, 0x01020304);
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x01020304);          // Not cached
    }

    // Burst fills: with a 32-bit port, a miss fetches the entire line in wrap-around order
    {
        TestCPU cpu;
        cpu.portDsack = DSACK_32;
        for (int i = 0; i < 4; i++) cpu.write32(dataBase + 4 * i, 0x01010101 * (i + 1));

        // Without DBE: one longword
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = dataBase + 8;
        cpu.run({ 0x2010 });
        CHECK(cpu.longReads.size() == 1);

        // With DBE: four longwords, starting with the missed one
        TestCPU cpu2;
        cpu2.portDsack = DSACK_32;
        for (int i = 0; i < 4; i++) cpu2.write32(dataBase + 4 * i, 0x01010101 * (i + 1));
        cpu2.setCACR(CACR::ED | CACR::DBE);
        cpu2.reg.a[0] = dataBase + 8;
        cpu2.run({ 0x2010 });
        CHECK(cpu2.longReads.size() == 4);
        if (cpu2.longReads.size() == 4) {
            CHECK(cpu2.longReads[0] == dataBase + 8);
            CHECK(cpu2.longReads[1] == dataBase + 12);
            CHECK(cpu2.longReads[2] == dataBase + 0);
            CHECK(cpu2.longReads[3] == dataBase + 4);
        }
        cpu2.reg.a[0] = dataBase + 4;
        cpu2.run({ 0x2010 });
        CHECK(cpu2.longReads.size() == 4);          // Hit
        CHECK(cpu2.reg.d[0] == 0x02020202);

        // No burst through a 16-bit port
        TestCPU cpu3;
        cpu3.setCACR(CACR::ED | CACR::DBE);
        cpu3.reg.a[0] = dataBase + 8;
        cpu3.run({ 0x2010 });
        CHECK(cpu3.smallReads == 4);
    }

    // External cache inhibit (CIIN): read misses bypass the cache
    {
        TestCPU cpu;
        cpu.ciinPage = dataBase;
        cpu.write32(dataBase, 0x11223344);
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010, 0x2010 }, 2);             // MOVE.L (A0),D0 (twice)
        CHECK(cpu.reg.d[0] == 0x11223344);
        CHECK(cpu.smallReads == 8);                 // Not cached

        // The access keeps its size (no longword fill)
        cpu.run({ 0x1028, 0x0003 });                // MOVE.B 3(A0),D0
        CHECK((cpu.reg.d[0] & 0xFF) == 0x44);
        CHECK(cpu.smallReads == 9);

        // Other pages are cached
        cpu.reg.a[0] = dataBase + 0x1000;
        cpu.run({ 0x2010, 0x2010 }, 2);
        CHECK(cpu.smallReads == 13);
    }

    // CIIN does not affect cache hits
    {
        TestCPU cpu;
        cpu.write32(dataBase, 0x11223344);
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010 });                        // Fill
        cpu.ciinPage = dataBase;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x11223344);
        CHECK(cpu.smallReads == 4);                 // Hit
    }

    // Writes ignore CIIN (write allocate fills the entry)
    {
        TestCPU cpu;
        cpu.ciinPage = dataBase;
        cpu.setCACR(CACR::ED | CACR::WA);
        cpu.reg.a[0] = dataBase;
        cpu.reg.d[1] = 0x55667788;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)
        cpu.run({ 0x2010 });
        CHECK(cpu.smallReads == 0);
        CHECK(cpu.reg.d[0] == 0x55667788);
    }

    // CIIN prevents burst fills
    {
        TestCPU cpu;
        cpu.portDsack = DSACK_32;
        cpu.ciinPage = dataBase;
        cpu.setCACR(CACR::ED | CACR::DBE);
        cpu.reg.a[0] = dataBase + 8;
        cpu.run({ 0x2010 });
        CHECK(cpu.longReads.size() == 1);
    }

    // The 68020 has no data cache
    {
        TestCPU cpu(CPUModel::M68020);
        cpu.write32(dataBase, 0x11223344);
        cpu.setCACR(0x3313);
        cpu.reg.a[0] = dataBase;
        cpu.run({ 0x2010, 0x2010 }, 2);
        CHECK(cpu.smallReads == 8);
    }

    // The instruction cache of the 68030 holds four longwords per line, the 68020 one
    {
        TestCPU cpu;
        CHECK(cpu.iCache.numLongs() == 4);
        CHECK(cpu.iCache.numLines() == 16);
        cpu.setModel(CPUModel::M68020);
        CHECK(cpu.iCache.numLongs() == 1);
        CHECK(cpu.iCache.numLines() == 64);
    }
}


//
// 68040 MMU
//

/* Page size is 4 KB with the fixed three-level table structure:
 *
 *      Logical    Physical
 *      0x0000     0x0000    (vectors, stack)
 *      0x1000     0x1000    (code)
 *      0x2000     0x5000    (relocated)
 *      0x3000     ---       (invalid)
 *      0x4000     0x6000    (write protected)
 *      0x5000     0x7000
 */
constexpr u32 rootTable    = 0x10000;
constexpr u32 pointerTable = 0x10200;
constexpr u32 pageTable    = 0x10400;

constexpr u32 TC40_E = 1 << 15;
constexpr u32 TC40_P = 1 << 14;

void setupTables040(TestCPU &cpu, bool page8k = false)
{
    cpu.write32(rootTable, pointerTable | 2);
    cpu.write32(pointerTable, pageTable | 2);

    if (page8k) {

        // 8K pages: Logical 0x2000 -> 0x6000
        cpu.write32(pageTable + 4 * 0, 0x0000 | 1);
        cpu.write32(pageTable + 4 * 1, 0x6000 | 1);
        cpu.write32(pageTable + 4 * 2, 0xA000 | 1);

    } else {

        cpu.write32(pageTable + 4 * 0, 0x0000 | 1);
        cpu.write32(pageTable + 4 * 1, 0x1000 | 1);
        cpu.write32(pageTable + 4 * 2, 0x5000 | 1);
        cpu.write32(pageTable + 4 * 3, 0);                 // Invalid
        cpu.write32(pageTable + 4 * 4, 0x6000 | 1 | 4);    // Write protected
        cpu.write32(pageTable + 4 * 5, 0x7000 | 1);
    }

    cpu.mmu.mmu040.urp = rootTable;
    cpu.mmu.mmu040.srp = rootTable;
    cpu.mmu.mmu040.setTC(TC40_E | (page8k ? TC40_P : 0));

    // Bus error vector
    cpu.write32(2 * 4, 0x1800);
    cpu.reg.dfc = FC::SUPERVISOR_DATA;
    cpu.reg.sfc = FC::SUPERVISOR_DATA;
}

TEST_CASE("MMU040")
{
    // Address translation
    {
        TestCPU cpu(CPUModel::M68040);
        CHECK(cpu.mmu.getModel() == MMUModel::M68040);
        CHECK(!cpu.mmu.isEnabled());
        setupTables040(cpu);
        CHECK(cpu.mmu.isEnabled());
        CHECK(cpu.enabled == 1);

        // Read from a relocated page
        cpu.write32(0x5004, 0xCAFEBABE);
        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);

        // The U bit has been set in all three levels
        CHECK((cpu.read32(rootTable) & 8) == 8);
        CHECK((cpu.read32(pointerTable) & 8) == 8);
        CHECK((cpu.read32(pageTable + 4 * 2) & 0x18) == 0x08);

        // A write access sets the M bit, too (although the page is in the ATC)
        cpu.reg.d[1] = 0xDEADBEEF;
        cpu.reg.a[0] = 0x2008;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)
        CHECK(cpu.read32(0x5008) == 0xDEADBEEF);
        CHECK(cpu.read32(0x2008) == 0);
        CHECK((cpu.read32(pageTable + 4 * 2) & 0x18) == 0x18);

        // The page offset is preserved
        cpu.write32(0x5FFC, 0x12345678);
        cpu.reg.a[0] = 0x2FFC;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x12345678);

        // Disabling translation
        cpu.mmu.mmu040.setTC(0);
        CHECK(!cpu.mmu.isEnabled());
        CHECK(cpu.disabled == 1);
        cpu.write32(0x2004, 0x11111111);
        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x11111111);
    }

    // 8K pages
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu, true);
        CHECK(cpu.mmu.mmu040.pageMask() == 0x1FFF);

        cpu.write32(0x7004, 0xCAFEBABE);            // Logical 0x3004
        cpu.reg.a[0] = 0x3004;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);
    }

    // Faults (format $7)
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.a[0] = 0x3000;
        cpu.run({ 0x2018 });                        // MOVE.L (A0)+,D0

        u32 sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK(cpu.read16(sp + 6) == (0x7000 | 2 * 4));
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x3000);     // Fault address
        CHECK(cpu.read16(sp + 0x0E) == 0);          // No write-back
        CHECK(cpu.reg.a[0] == 0x3000);              // A0 has been rolled back
    }
    {
        // Write to a write protected page
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x20C1 }, 2);                     // MOVE.L D1,(A0)+, access error

        u32 sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read16(sp + 0x0E) == (0x80 | FC::SUPERVISOR_DATA));     // Write-back 3 status
        CHECK(cpu.read32(sp + 0x14) == 0x4000);
        CHECK(cpu.read32(sp + 0x18) == 0x4000);     // WB3A
        CHECK(cpu.read32(sp + 0x1C) == 0x22222222); // WB3D
        CHECK(cpu.read32(0x6000) == 0);

        // Reading the page is fine
        cpu.reg.a[0] = 0x4000;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0);
    }
    {
        // The instruction is restarted when the handler returns with RTE
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32(0x8004, 0xCAFEBABE);
        cpu.write16(0x1800, 0x4E73);                // RTE
        cpu.reg.a[0] = 0x3004;
        cpu.reg.sr.ipl = 0;
        cpu.run({ 0x2018 });                        // MOVE.L (A0)+,D0
        CHECK(cpu.reg.pc0 == 0x1800);

        cpu.write32(pageTable + 4 * 3, 0x8000 | 1);
        cpu.mmu.mmu040.atcFlush();
        cpu.execute();                              // RTE
        CHECK(cpu.reg.sp == TestCPU::stackStart);
        CHECK(cpu.reg.pc0 == TestCPU::codeStart);
        cpu.execute();                              // MOVE.L (A0)+,D0
        CHECK(cpu.reg.d[0] == 0xCAFEBABE);
        CHECK(cpu.reg.a[0] == 0x3008);
    }

    // Supervisor-only pages
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32(pageTable + 4 * 5, 0x7000 | 1 | 0x80);
        cpu.write32(0x7000, 0x600DF00D);
        cpu.reg.a[0] = 0x5000;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x600DF00D);

        cpu.mmu.mmu040.atcFlush();
        cpu.write32(pageTable + 4 * 5, 0x7000 | 1 | 0x80);
        auto &mmu = cpu.mmu.mmu040;
        CHECK(!mmu.translate(0x5000, FC::USER_DATA, false).has_value());
        CHECK(mmu.translate(0x5000, FC::SUPERVISOR_DATA, false).has_value());
    }

    // Write protection is inherited from the upper levels
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32(pointerTable, pageTable | 2 | 4);
        auto &mmu = cpu.mmu.mmu040;
        CHECK(mmu.translate(0x2000, FC::SUPERVISOR_DATA, false) == 0x5000);
        CHECK(!mmu.translate(0x2000, FC::SUPERVISOR_DATA, true).has_value());
    }

    // Indirect page descriptors
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32(0x10800, 0x9000 | 1);
        cpu.write32(pageTable + 4 * 2, 0x10800 | 2);
        CHECK(cpu.mmu.mmu040.translate(0x2123, FC::SUPERVISOR_DATA, false) == 0x9123);
    }

    // Transparent translation
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        auto &mmu = cpu.mmu.mmu040;

        // Address range 0x00xxxxxx, any privilege level
        mmu.setDTT0(0x00FF8000 | 0x4000);
        cpu.write32(0x3000, 0xFEEDFACE);
        cpu.reg.a[0] = 0x3000;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0xFEEDFACE);

        // Instruction fetches are not affected by the DTT registers
        CHECK(!mmu.translate(0x3000, FC::SUPERVISOR_PROG, false).has_value());
        mmu.setITT1(0x00FF8000 | 0x4000);
        CHECK(mmu.translate(0x3000, FC::SUPERVISOR_PROG, false) == 0x3000);

        // The supervisor field selects the privilege level
        mmu.setDTT0(0x00FF8000 | 0x2000);           // Supervisor only
        CHECK(mmu.translate(0x3000, FC::SUPERVISOR_DATA, false) == 0x3000);
        CHECK(!mmu.translate(0x3000, FC::USER_DATA, false).has_value());

        // The W bit makes writes fault
        mmu.setDTT0(0x00FF8000 | 0x4000 | 0x4);
        CHECK(mmu.translate(0x3000, FC::SUPERVISOR_DATA, false) == 0x3000);
        CHECK(!mmu.translate(0x3000, FC::SUPERVISOR_DATA, true).has_value());

        // Cache mode
        mmu.setDTT0(0x00FF8000 | 0x4000 | 0x40);
        bool ci = false;
        CHECK(mmu.translate(0x3000, FC::SUPERVISOR_DATA, false, &ci) == 0x3000);
        CHECK(ci);

        // Reserved bits are not writable
        mmu.setDTT1(0xFFFFFFFF);
        CHECK(mmu.dtt1 == 0xFFFFE364);
    }

    // PTEST
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        auto &mmu = cpu.mmu.mmu040;

        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0xF568 });                        // PTESTR (A0)
        CHECK(mmu.mmusr == (0x5000 | MMUSR040_RESIDENT));

        cpu.run({ 0xF548 });                        // PTESTW (A0)
        CHECK(mmu.mmusr == (0x5000 | MMUSR040_RESIDENT | MMUSR040_MODIFIED));

        cpu.reg.a[0] = 0x3000;                      // Invalid
        cpu.run({ 0xF568 });
        CHECK(mmu.mmusr == 0);

        cpu.reg.a[0] = 0x4000;                      // Write protected
        cpu.run({ 0xF568 });
        CHECK(mmu.mmusr == (0x6000 | MMUSR040_WRITE_PROTECTED | MMUSR040_RESIDENT));

        mmu.setDTT0(0x00FF8000 | 0x4000);           // Transparent
        cpu.reg.a[0] = 0x3000;
        cpu.run({ 0xF568 });
        CHECK(mmu.mmusr == (MMUSR040_TRANSPARENT | MMUSR040_RESIDENT));
    }

    // PFLUSH
    {
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);

        auto readA0 = [&](u32 addr) {
            cpu.reg.a[0] = addr;
            cpu.run({ 0x2010 });
            return cpu.reg.d[0];
        };
        cpu.write32(0x5000, 1);
        cpu.write32(0x9000, 2);
        CHECK(readA0(0x2000) == 1);

        // The ATC still serves the old translation
        cpu.write32(pageTable + 4 * 2, 0x9000 | 1);
        CHECK(readA0(0x2000) == 1);

        // PFLUSH (A0)
        cpu.reg.a[0] = 0x2000;
        cpu.run({ 0xF508 });
        CHECK(readA0(0x2000) == 2);

        // PFLUSHA
        cpu.write32(pageTable + 4 * 2, 0x5000 | 1);
        cpu.run({ 0xF518 });
        CHECK(readA0(0x2000) == 1);

        // Global entries survive PFLUSHAN and PFLUSHN, but not PFLUSHA and PFLUSH
        cpu.write32(pageTable + 4 * 2, 0x9000 | 1 | 0x400);
        cpu.run({ 0xF518 });
        CHECK(readA0(0x2000) == 2);
        cpu.write32(pageTable + 4 * 2, 0x5000 | 1);
        cpu.run({ 0xF510 });                        // PFLUSHAN
        CHECK(readA0(0x2000) == 2);
        cpu.reg.a[0] = 0x2000;
        cpu.run({ 0xF500 });                        // PFLUSHN (A0)
        CHECK(readA0(0x2000) == 2);
        cpu.reg.a[0] = 0x2000;
        cpu.run({ 0xF508 });                        // PFLUSH (A0)
        CHECK(readA0(0x2000) == 1);
    }

    // Control registers
    {
        TestCPU cpu(CPUModel::M68040);
        cpu.write32(2 * 4, 0x1800);
        cpu.write32(4 * 4, 0x1900);

        // Only the E and the P bit are writable (E stays clear here, because
        // the tables do not exist)
        cpu.reg.d[0] = 0x7FFF;
        cpu.run({ 0x4E7B, 0x0003 });                // MOVEC D0,TC
        CHECK(cpu.mmu.mmu040.tc == 0x4000);
        CHECK(!cpu.mmu.isEnabled());

        cpu.run({ 0x4E7A, 0x1003 });                // MOVEC TC,D1
        CHECK(cpu.reg.d[1] == 0x4000);

        cpu.reg.d[0] = 0x12345678;
        cpu.run({ 0x4E7B, 0x0806 });                // MOVEC D0,URP
        cpu.run({ 0x4E7B, 0x0807 });                // MOVEC D0,SRP
        cpu.run({ 0x4E7B, 0x0805 });                // MOVEC D0,MMUSR
        cpu.run({ 0x4E7B, 0x0004 });                // MOVEC D0,ITT0
        cpu.run({ 0x4E7B, 0x0007 });                // MOVEC D0,DTT1
        CHECK(cpu.mmu.mmu040.urp == 0x12345678);
        CHECK(cpu.mmu.mmu040.srp == 0x12345678);
        CHECK(cpu.mmu.mmu040.mmusr == 0x12345678);
        CHECK(cpu.mmu.mmu040.itt0 == (0x12345678 & 0xFFFFE364));
        CHECK(cpu.mmu.mmu040.dtt1 == (0x12345678 & 0xFFFFE364));

        cpu.run({ 0x4E7A, 0x2806 });                // MOVEC URP,D2
        CHECK(cpu.reg.d[2] == 0x12345678);

        // The CAAR does not exist
        cpu.run({ 0x4E7B, 0x0802 });
        CHECK(cpu.reg.pc0 == 0x1900);

        // Enabling translation
        cpu.mmu.mmu040.setTC(0);
        cpu.mmu.mmu040.setTC(0xC000);
        CHECK(cpu.mmu.isEnabled());
    }

    // The 68EC040 has no MMU, but transparent translation registers
    {
        TestCPU cpu(CPUModel::M68EC040);
        CHECK(!cpu.mmu.isPresent());
        cpu.reg.d[0] = 0xFFFFFFFF;
        cpu.run({ 0x4E7B, 0x0003 });
        CHECK(cpu.mmu.mmu040.tc == 0);
        cpu.run({ 0x4E7B, 0x0006 });
        CHECK(cpu.mmu.mmu040.dtt0 == 0xFFFFE364);
    }
}

/* A bus error during a table search ends the search like an invalid
 * descriptor. The ATC entry records it (B bit on the 68030, not resident on
 * the 68040), and the access takes a bus error with its logical address
 * (MC68030UM 9.4, MC68040UM 8.2.1 and 8.4.6.2).
 */
TEST_CASE("MMU040 ATC organization")
{
    // The ATCs are four-way set-associative with 16 sets (MC68040UM 3.3)
    constexpr u8 fc = FC::SUPERVISOR_DATA;
    constexpr u32 R = MMUSR040_RESIDENT;

    TestCPU cpu(CPUModel::M68040);
    setupTables040(cpu);
    auto &mmu = cpu.mmu.mmu040;
    auto line = [&](const Atc040Entry *e) { return int(e - mmu.datc); };

    SUBCASE("The set is selected by the bits above the page offset") {

        CHECK(line(&mmu.atcInsert(0x00003000, fc, 0x3000, R)) / 4 == 3);
        CHECK(line(&mmu.atcInsert(0x7654F000, fc, 0x4000, R)) / 4 == 15);

        mmu.setTC(TC40_E | TC40_P);
        CHECK(line(&mmu.atcInsert(0x00006000, fc, 0x6000, R)) / 4 == 3);
    }

    SUBCASE("Each ATC access advances the replacement counter") {

        mmu.atcInsert(0x00042000, fc, 0x2000, R | MMUSR040_MODIFIED);
        u8 before = mmu.dcounter;
        CHECK(mmu.translate(0x00042000, fc, false) == 0x2000);
        CHECK(mmu.translate(0x00042004, fc, true) == 0x2004);
        CHECK(mmu.dcounter == ((before + 2) & 3));
        CHECK(mmu.icounter == 0);

        // Transparent translation and PEEK do not access the ATC
        mmu.setDTT0(0x00FFC000);
        CHECK(mmu.translate(0x00042000, fc, false) == 0x00042000);
        CHECK(mmu.peek(0x00042000, fc) == 0x00042000);
        CHECK(mmu.dcounter == ((before + 2) & 3));
    }

    SUBCASE("Invalid entries are replaced first, then the counter decides") {

        // Five pages in set 2
        u32 pages[] = { 0x02000, 0x12000, 0x22000, 0x32000, 0x42000 };

        for (int i = 0; i < 4; i++) CHECK(line(&mmu.atcInsert(pages[i], fc, pages[i], R)) == 8 + i);

        mmu.dcounter = 2;
        CHECK(line(&mmu.atcInsert(pages[4], fc, pages[4], R)) == 8 + 2);
        CHECK(mmu.atcFind(pages[2], fc) == nullptr);
        CHECK(mmu.atcFind(pages[4], fc) != nullptr);

        // Flushing a page frees its entry, which is taken next
        mmu.atcFlushPage(pages[1], true, true);
        mmu.dcounter = 0;
        CHECK(line(&mmu.atcInsert(pages[2], fc, pages[2], R)) == 8 + 1);
    }

    SUBCASE("The first write to a page overwrites the entry of the read") {

        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        auto *e = mmu.atcFind(0x2004, fc);
        REQUIRE(e != nullptr);
        CHECK(!(e->status & MMUSR040_MODIFIED));

        // Occupy the other ways of set 2, so that a new entry would go elsewhere
        for (u32 page : { 0x12000, 0x22000, 0x32000 }) mmu.atcInsert(page, fc, page, R);

        cpu.reg.a[0] = 0x2008;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)
        CHECK(mmu.atcFind(0x2008, fc) == e);
        CHECK((e->status & MMUSR040_MODIFIED) != 0);
        for (u32 page : { 0x12000, 0x22000, 0x32000 }) CHECK(mmu.atcFind(page, fc) != nullptr);
    }
}

TEST_CASE("Bus errors during a table search")
{
    SUBCASE("68030 read") {

        TestCPU cpu;
        setupShortTables(cpu);
        cpu.berrAddr = tableB + 4 * 2;              // Page descriptor of logical 0x2000
        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::RW | SSW030::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x2004);    // Logical fault address

        // PTESTR #5,(A0),#0 finds the ATC entry with the B bit set
        cpu.run({ 0xF010, 0x8215 });
        CHECK(cpu.mmu.mmu030.mmusr == 0x8400);
    }

    SUBCASE("68030 write") {

        TestCPU cpu;
        setupShortTables(cpu);
        cpu.berrAddr = tableB + 4 * 2;
        cpu.reg.a[0] = 0x2008;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0xA000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x2008);
        CHECK(cpu.read32(0x5008) == 0);
    }

    SUBCASE("68040 read") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.berrAddr = pageTable + 4 * 2;
        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read16(sp + 6) == (0x7000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2004);
    }

    SUBCASE("68040 write") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.berrAddr = pageTable + 4 * 2;
        cpu.reg.a[0] = 0x2008;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x2081 }, 2);                     // MOVE.L D1,(A0), access error

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2008);
        CHECK(cpu.read32(0x5008) == 0);
    }

    SUBCASE("The update of the U and M bits") {

        // The U bit of the page descriptor is written during the search
        TestCPU cpu030;
        setupShortTables(cpu030);
        cpu030.berrAddr = tableB + 4 * 2 + 2;
        cpu030.berrWrite = true;
        cpu030.reg.a[0] = 0x2004;
        cpu030.run({ 0x2010 });                     // MOVE.L (A0),D0

        u32 sp = cpu030.reg.sp;
        CHECK(cpu030.reg.pc0 == 0x1800);
        CHECK(cpu030.read32(sp + 0x10) == 0x2004);
        CHECK(cpu030.read32(tableB + 4 * 2) == (0x5000 | 1));
        cpu030.run({ 0xF010, 0x8215 });             // PTESTR #5,(A0),#0
        CHECK(cpu030.mmu.mmu030.mmusr == 0x8400);

        // A write access sets U and M
        TestCPU cpu030w;
        setupShortTables(cpu030w);
        cpu030w.berrAddr = tableB + 4 * 2 + 2;
        cpu030w.berrWrite = true;
        cpu030w.reg.a[0] = 0x2008;
        cpu030w.run({ 0x2081 });                    // MOVE.L D1,(A0)

        sp = cpu030w.reg.sp;
        CHECK(cpu030w.reg.pc0 == 0x1800);
        CHECK(cpu030w.read32(sp + 0x10) == 0x2008);

        TestCPU cpu040(CPUModel::M68040);
        setupTables040(cpu040);
        cpu040.berrAddr = pageTable + 4 * 2 + 2;
        cpu040.berrWrite = true;
        cpu040.reg.a[0] = 0x2004;
        cpu040.run({ 0x2010 });                     // MOVE.L (A0),D0

        sp = cpu040.reg.sp;
        CHECK(cpu040.reg.pc0 == 0x1800);
        CHECK(cpu040.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu040.read32(sp + 0x14) == 0x2004);

        TestCPU cpu040w(CPUModel::M68040);
        setupTables040(cpu040w);
        cpu040w.berrAddr = pageTable + 4 * 2 + 2;
        cpu040w.berrWrite = true;
        cpu040w.reg.a[0] = 0x2008;
        cpu040w.reg.d[1] = 0x22222222;
        cpu040w.run({ 0x2081 }, 2);                 // MOVE.L D1,(A0), access error

        sp = cpu040w.reg.sp;
        CHECK(cpu040w.reg.pc0 == 0x1800);
        CHECK(cpu040w.read16(sp + 0x0C) == (SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu040w.read32(sp + 0x14) == 0x2008);
        CHECK(cpu040w.read32(0x5008) == 0);
    }

    SUBCASE("The upper table levels") {

        // The descriptor is read (first pass), or its U bit is written (second pass)
        for (bool write : { false, true }) {

            // Table descriptor of logical 0x400000
            TestCPU cpu030;
            setupShortTables(cpu030);
            cpu030.write32(tableA + 4, tableB | 2);
            cpu030.berrAddr = tableA + 4 + (write ? 2 : 0);
            cpu030.berrWrite = write;
            cpu030.reg.a[0] = 0x402004;
            cpu030.run({ 0x2010 });                 // MOVE.L (A0),D0

            CHECK(cpu030.reg.pc0 == 0x1800);
            CHECK(cpu030.read32(cpu030.reg.sp + 0x10) == 0x402004);
            cpu030.run({ 0xF010, 0x8215 });         // PTESTR #5,(A0),#0
            CHECK(cpu030.mmu.mmu030.mmusr == 0x8400);

            // Root descriptor of logical 0x2000000
            TestCPU root040(CPUModel::M68040);
            setupTables040(root040);
            root040.write32(rootTable + 4, pointerTable | 2);
            root040.berrAddr = rootTable + 4 + (write ? 2 : 0);
            root040.berrWrite = write;
            root040.reg.a[0] = 0x2002004;
            root040.run({ 0x2010 });

            u32 sp = root040.reg.sp;
            CHECK(root040.reg.pc0 == 0x1800);
            CHECK(root040.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
            CHECK(root040.read32(sp + 0x14) == 0x2002004);

            // Pointer descriptor of logical 0x40000
            TestCPU pointer040(CPUModel::M68040);
            setupTables040(pointer040);
            pointer040.write32(pointerTable + 4, pageTable | 2);
            pointer040.berrAddr = pointerTable + 4 + (write ? 2 : 0);
            pointer040.berrWrite = write;
            pointer040.reg.a[0] = 0x42004;
            pointer040.run({ 0x2010 });

            sp = pointer040.reg.sp;
            CHECK(pointer040.reg.pc0 == 0x1800);
            CHECK(pointer040.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
            CHECK(pointer040.read32(sp + 0x14) == 0x42004);
        }
    }

    SUBCASE("The entry stays in the ATC") {

        TestCPU cpu030;
        setupShortTables(cpu030);
        cpu030.write32(0x5004, 0xCAFEBABE);
        cpu030.berrAddr = tableB + 4 * 2;
        cpu030.reg.a[0] = 0x2004;
        cpu030.run({ 0x2010 });                     // MOVE.L (A0),D0
        CHECK(cpu030.reg.pc0 == 0x1800);

        // The next access faults on the entry, without a new search
        cpu030.berrAddr = 0xFFFFFFFF;
        cpu030.run({ 0x2010 });
        CHECK(cpu030.reg.pc0 == 0x1800);
        CHECK(cpu030.read32(cpu030.reg.sp + 0x10) == 0x2004);

        // After PFLUSHA, the tables are searched again
        cpu030.run({ 0xF000, 0x2400 });
        cpu030.run({ 0x2010 });
        CHECK(cpu030.reg.d[0] == 0xCAFEBABE);

        TestCPU cpu040(CPUModel::M68040);
        setupTables040(cpu040);
        cpu040.write32(0x5004, 0xCAFEBABE);
        cpu040.berrAddr = pageTable + 4 * 2;
        cpu040.reg.a[0] = 0x2004;
        cpu040.run({ 0x2010 });
        CHECK(cpu040.reg.pc0 == 0x1800);

        cpu040.berrAddr = 0xFFFFFFFF;
        cpu040.run({ 0x2010 });
        CHECK(cpu040.reg.pc0 == 0x1800);
        CHECK(cpu040.read32(cpu040.reg.sp + 0x14) == 0x2004);

        cpu040.run({ 0xF518 });                     // PFLUSHA
        cpu040.run({ 0x2010 });
        CHECK(cpu040.reg.d[0] == 0xCAFEBABE);
    }

    SUBCASE("68030 pipe stages") {

        /* The bus fault frame of the 68030 carries the pipe stages C and B.
         * The access to the invalid page 0x3000 faults while stage B (0x2000)
         * lies on the page whose descriptor takes the bus error.
         */
        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write16(0x1FFC, 0x2010);                // MOVE.L (A0),D0
        cpu.write16(0x1FFE, 0x4E71);
        cpu.write16(0x5000, 0x4E71);
        cpu.berrAddr = tableB + 4 * 2;
        cpu.reg.a[0] = 0x3004;
        cpu.jump(0x1FFC);
        cpu.execute();

        u32 sp = cpu.reg.sp;
        CHECK(!cpu.isHalted());
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));
        CHECK(cpu.read32(sp + 0x10) == 0x3004);
        CHECK(cpu.read16(sp + 0x0C) == 0x4E71);     // Stage C
        CHECK(cpu.read16(sp + 0x0E) == 0);          // Stage B

        // PTESTR #6,(A0),#0 finds the entry of the stage's page
        cpu.reg.a[0] = 0x2000;
        cpu.run({ 0xF010, 0x8216 });
        CHECK(cpu.mmu.mmu030.mmusr == 0x8400);
    }

    SUBCASE("MMU::translate") {

        TestCPU cpu030;
        setupShortTables(cpu030);
        cpu030.berrAddr = tableB + 4 * 2;
        CHECK(!cpu030.mmu.translate(0x2004, FC::SUPERVISOR_DATA, false).has_value());

        TestCPU cpu040(CPUModel::M68040);
        setupTables040(cpu040);
        cpu040.berrAddr = pageTable + 4 * 2;
        CHECK(!cpu040.mmu.translate(0x2004, FC::SUPERVISOR_DATA, false).has_value());
    }

    SUBCASE("A frame supplied by the host is passed on") {

        TestCPU cpu030;
        setupShortTables(cpu030);
        cpu030.berrAddr = tableB + 4 * 2;
        cpu030.berrCustom = true;
        cpu030.berrFrame.addr = 0xABCDE;
        cpu030.berrFrame.ssw = SSW030::DF | SSW030::RW | SSW030::SIZ_B | FC::USER_DATA;
        cpu030.reg.a[0] = 0x2004;
        cpu030.run({ 0x2010 });                     // MOVE.L (A0),D0

        u32 sp = cpu030.reg.sp;
        CHECK(cpu030.read16(sp + 0x0A) == (SSW030::DF | SSW030::RW | SSW030::SIZ_B | FC::USER_DATA));
        CHECK(cpu030.read32(sp + 0x10) == 0xABCDE);

        TestCPU cpu040(CPUModel::M68040);
        setupTables040(cpu040);
        cpu040.berrAddr = pageTable + 4 * 2;
        cpu040.berrCustom = true;
        cpu040.berrFrame.addr = 0xABCDE;
        cpu040.berrFrame.ssw = SSW040::RW | SSW040::SIZ_B | FC::USER_DATA;
        cpu040.reg.a[0] = 0x2004;
        cpu040.run({ 0x2010 });                     // MOVE.L (A0),D0

        sp = cpu040.reg.sp;
        CHECK(cpu040.read16(sp + 0x0C) == (SSW040::RW | SSW040::SIZ_B | FC::USER_DATA));
        CHECK(cpu040.read32(sp + 0x14) == 0xABCDE);
    }
}

/* The host signals a bus error at a physical address. The 68040 stacks the
 * logical address of the access in the fault address field. It is a physical
 * address only for cache pushes (MC68040UM 8.4.6.4).
 */
TEST_CASE("Host bus errors stack the logical address (68040)")
{
    SUBCASE("Data read") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.faultAddr = 0x5100;                     // Logical 0x2100
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0x7000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::RW | SSW040::SIZ_W | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x08) == 0x2100);     // Effective address
        CHECK(cpu.read32(sp + 0x14) == 0x2100);     // Fault address
    }

    SUBCASE("Byte read") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.faultAddr = 0x5100;
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x1010 });                        // MOVE.B (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::RW | SSW040::SIZ_B | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2100);     // Fault address
    }

    SUBCASE("Data read (68LC040)") {

        TestCPU cpu(CPUModel::M68LC040);
        setupTables040(cpu);
        cpu.faultAddr = 0x5100;
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::RW | SSW040::SIZ_W | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2100);     // Fault address
    }

    SUBCASE("Data write") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.faultAddr = 0x5100;
        cpu.reg.a[0] = 0x2100;
        cpu.reg.d[1] = 0x1234;
        cpu.run({ 0x3081 });                        // MOVE.W D1,(A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::SIZ_W | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2100);     // Fault address
        CHECK(cpu.read32(sp + 0x18) == 0x2100);     // WB3A
        CHECK(cpu.read32(sp + 0x1C) == 0x1234);     // WB3D
    }

    SUBCASE("Instruction fetch") {

        // The FA field contains the logical address of the prefetch (MC68040UM 8.4.6.7)
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.faultAddr = 0x5100;
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x4ED0 });                        // JMP (A0), the fetch at the target fails

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::RW | SSW040::SIZ_W | FC::SUPERVISOR_PROG));
        CHECK(cpu.read32(sp + 0x14) == 0x2100);     // Fault address
    }

    SUBCASE("Table search") {

        // The bus error hits the page descriptor of logical page 0x2000
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.faultAddr = pageTable + 4 * 2;
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0

        CHECK(cpu.read32(cpu.reg.sp + 0x14) == 0x2100);
    }

    // Moira splits an access to a narrow port into several bus cycles (the 68040
    // itself has no dynamic bus sizing, MC68040UM 7.2). The fault address stays
    // the initial address of the access (MC68040UM 8.4.6.4).
    SUBCASE("8-bit port") {

        TestCPU cpu(CPUModel::M68040);
        cpu.write32(2 * 4, 0x1800);
        cpu.portDsack = DSACK_8;
        cpu.faultAddr = 0x2101;
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0, the second byte fails

        CHECK(cpu.read32(cpu.reg.sp + 0x14) == 0x2100);
    }

    SUBCASE("16-bit port") {

        TestCPU cpu(CPUModel::M68040);
        cpu.write32(2 * 4, 0x1800);
        cpu.faultAddr = 0x2102;
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0, the second word fails

        CHECK(cpu.read32(cpu.reg.sp + 0x14) == 0x2100);
    }
}

/* The 68040 does not abort an instruction if the MMU rejects one of its
 * writes. The instruction ends, and the access error frame holds the address
 * of the next instruction and the "pending write-backs that the access error
 * exception handler must complete" (MC68040UM 8.4.6). A handler that
 * completes the write-back and returns must not see the instruction a second
 * time. A read fault restarts the instruction as before.
 *
 * The handler used here completes write-back 3 (and write-back 2 before, if
 * requested) and returns.
 */
static void installWriteBackHandler(TestCPU &cpu, bool wb2 = false)
{
    u32 addr = 0x1800;

    if (wb2) {
        for (u16 w : { 0x226F, 0x0020,              // MOVEA.L $20(A7),A1  (WB2A)
                       0x22AF, 0x0024 }) {          // MOVE.L  $24(A7),(A1) (WB2D)
            cpu.write16(addr, w); addr += 2;
        }
    }
    for (u16 w : { 0x226F, 0x0018,                  // MOVEA.L $18(A7),A1  (WB3A)
                   0x22AF, 0x001C,                  // MOVE.L  $1C(A7),(A1) (WB3D)
                   0x4E73 }) {                      // RTE
        cpu.write16(addr, w); addr += 2;
    }
}

// Removes the write protection of logical page 0x4000
static void unprotect040(TestCPU &cpu)
{
    cpu.write32(pageTable + 4 * 4, 0x6000 | 1);
    cpu.mmu.mmu040.atcFlush();
}

TEST_CASE("A faulted write does not restart the instruction (68040)")
{
    SUBCASE("Read-modify-write operand") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        installWriteBackHandler(cpu);
        cpu.write32(0x6004, 0x00000550);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0xC0000000;
        cpu.run({ 0xD3A8, 0x0004 });                // ADD.L D1,4(A0)

        // The instruction has ended, the write is pending
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
        CHECK(cpu.reg.sp == TestCPU::stackStart);
        CHECK(cpu.reg.sr.n);
        CHECK(cpu.read32(0x6004) == 0x00000550);

        // The access error is taken at the instruction boundary
        cpu.execute();
        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK((cpu.read16(sp) & 0x08) == 0x08);                         // N flag of the result
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart + 4);            // Next instruction
        CHECK(cpu.read16(sp + 6) == (0x7000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read16(sp + 0x0E) == (0x80 | FC::SUPERVISOR_DATA));   // WB3S
        CHECK(cpu.read16(sp + 0x10) == 0);                              // WB2S
        CHECK(cpu.read16(sp + 0x12) == 0);                              // WB1S
        CHECK(cpu.read32(sp + 0x14) == 0x4004);                         // Fault address
        CHECK(cpu.read32(sp + 0x18) == 0x4004);                         // WB3A
        CHECK(cpu.read32(sp + 0x1C) == 0xC0000550);                     // WB3D

        // The handler completes the write-back and returns
        unprotect040(cpu);
        for (int i = 0; i < 3; i++) cpu.execute();
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
        CHECK(cpu.reg.sp == TestCPU::stackStart);
        CHECK(cpu.read32(0x6004) == 0xC0000550);

        // The instruction is not executed again
        cpu.execute();                              // NOP
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 6);
        CHECK(cpu.read32(0x6004) == 0xC0000550);
    }

    SUBCASE("Postincrement") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x20C1 }, 2);                     // MOVE.L D1,(A0)+, access error

        CHECK(cpu.read32(cpu.reg.sp + 2) == TestCPU::codeStart + 2);
        CHECK(cpu.reg.a[0] == 0x4004);              // A0 is not rolled back
        CHECK(cpu.read32(0x6000) == 0);
    }

    SUBCASE("A read fault restarts the instruction") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write16(0x1800, 0x4E73);                // RTE
        cpu.write32(0x8004, 0x00000550);
        cpu.reg.a[0] = 0x3000;
        cpu.reg.d[1] = 0xC0000000;
        cpu.run({ 0xD3A8, 0x0004 });                // ADD.L D1,4(A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart);
        CHECK(cpu.read16(sp + 0x0E) == 0);          // No write-back

        cpu.write32(pageTable + 4 * 3, 0x8000 | 1);
        cpu.mmu.mmu040.atcFlush();
        cpu.execute();                              // RTE
        cpu.execute();                              // ADD.L D1,4(A0)
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
        CHECK(cpu.read32(0x8004) == 0xC0000550);
    }

    SUBCASE("Two faulted writes") {

        // The first write is in write-back 2, the second one in write-back 3
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        installWriteBackHandler(cpu, true);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[0] = 0x11111111;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x48D0, 0x0003 }, 2);             // MOVEM.L D0-D1,(A0), access error

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart + 4);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read16(sp + 0x0E) == (0x80 | FC::SUPERVISOR_DATA));   // WB3S
        CHECK(cpu.read16(sp + 0x10) == (0x80 | FC::SUPERVISOR_DATA));   // WB2S
        CHECK(cpu.read32(sp + 0x14) == 0x4000);                         // Fault address
        CHECK(cpu.read32(sp + 0x18) == 0x4004);                         // WB3A
        CHECK(cpu.read32(sp + 0x1C) == 0x22222222);                     // WB3D
        CHECK(cpu.read32(sp + 0x20) == 0x4000);                         // WB2A
        CHECK(cpu.read32(sp + 0x24) == 0x11111111);                     // WB2D

        unprotect040(cpu);
        for (int i = 0; i < 5; i++) cpu.execute();
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
        CHECK(cpu.read32(0x6000) == 0x11111111);
        CHECK(cpu.read32(0x6004) == 0x22222222);
    }

    SUBCASE("Three faulted writes") {

        // Only two writes can be kept. The third one aborts the instruction,
        // which is restarted when the handler returns.
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        installWriteBackHandler(cpu);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[0] = 0x11111111;
        cpu.reg.d[1] = 0x22222222;
        cpu.reg.d[2] = 0x33333333;
        cpu.run({ 0x48D0, 0x0007 });                // MOVEM.L D0-D2,(A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart);
        CHECK(cpu.read16(sp + 0x0E) == (0x80 | FC::SUPERVISOR_DATA));   // WB3S
        CHECK(cpu.read16(sp + 0x10) == 0);                              // WB2S
        CHECK(cpu.read32(sp + 0x14) == 0x4008);                         // Fault address
        CHECK(cpu.read32(sp + 0x18) == 0x4008);                         // WB3A
        CHECK(cpu.read32(sp + 0x1C) == 0x33333333);                     // WB3D

        unprotect040(cpu);
        for (int i = 0; i < 4; i++) cpu.execute();  // Handler, MOVEM.L D0-D2,(A0)
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
        CHECK(cpu.reg.sp == TestCPU::stackStart);
        CHECK(cpu.read32(0x6000) == 0x11111111);
        CHECK(cpu.read32(0x6004) == 0x22222222);
        CHECK(cpu.read32(0x6008) == 0x33333333);

        // No access error is left behind
        cpu.execute();                              // NOP
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 6);
    }

    SUBCASE("An aborted instruction leaves no write-back behind") {

        // The instruction is the last one of logical page 0x2000. Its write
        // faults, and so does the prefetch from the invalid page 0x3000,
        // which aborts the instruction.
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write16(0x1800, 0x4E73);                // RTE
        cpu.write16(0x5FFC, 0x2081);                // MOVE.L D1,(A0)
        cpu.write16(0x5FFE, 0x4E71);                // NOP
        cpu.write32(0x8000, 0x4E714E71);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.jump(0x2FFC);
        cpu.execute();

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read32(sp + 2) == 0x2FFC);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_W | FC::SUPERVISOR_PROG));
        CHECK(cpu.read16(sp + 0x0E) == 0);          // No write-back
        CHECK(cpu.read32(sp + 0x14) == 0x3000);     // Fault address

        // The handler maps the page. The restarted instruction ends, and its
        // write faults again.
        cpu.write32(pageTable + 4 * 3, 0x8000 | 1);
        cpu.mmu.mmu040.atcFlush();
        cpu.execute();                              // RTE
        CHECK(cpu.reg.sp == TestCPU::stackStart);
        cpu.execute();                              // MOVE.L D1,(A0)
        CHECK(cpu.reg.pc0 == 0x2FFE);
        cpu.execute();                              // Access error

        sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK(cpu.read32(sp + 2) == 0x2FFE);
        CHECK(cpu.read16(sp + 0x0E) == (0x80 | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x18) == 0x4000);     // WB3A
    }

    SUBCASE("Pending trace exception") {

        // The access error is taken first and marked by CT. The trace
        // exception follows when the handler returns (MC68040UM 8.4.6.2).
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        installWriteBackHandler(cpu);
        cpu.write32(9 * 4, 0x1900);                 // Trace vector
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.setSR(cpu.getSR() | 0x8000);
        cpu.run({ 0x2081 }, 2);                     // MOVE.L D1,(A0), access error

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK((cpu.read16(sp) & 0x8000) == 0x8000);
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart + 2);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::CT | SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));

        unprotect040(cpu);
        for (int i = 0; i < 3; i++) cpu.execute();
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2);
        CHECK(cpu.read32(0x6000) == 0x22222222);

        cpu.execute();                              // Trace exception
        sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1900);
        CHECK(cpu.read16(sp + 6) == (0x2000 | 9 * 4));
        CHECK(cpu.read32(sp + 2) == TestCPU::codeStart + 2);
    }

    SUBCASE("Pending interrupt") {

        // The access error is taken in front of the interrupt
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32((24 + 4) * 4, 0x1900);          // Level 4 autovector
        cpu.reg.a[0] = 0x4000;
        cpu.reg.sr.ipl = 0;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)

        // An interrupt has been recognized during the instruction
        cpu.setIPL(4);
        cpu.reg.ipl = 4;

        cpu.execute();                              // Access error
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read16(cpu.reg.sp + 6) == (0x7000 | 2 * 4));

        cpu.execute();                              // Interrupt
        CHECK(cpu.reg.pc0 == 0x1900);
        CHECK(cpu.read32(cpu.reg.sp + 2) == 0x1800);
    }

    SUBCASE("A fault while the frame is stacked halts the CPU") {

        // The supervisor stack is located in the write protected page
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.sp = 0x4100;
        cpu.reg.a[0] = 0x4000;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)
        CHECK(!cpu.isHalted());
        cpu.execute();
        CHECK(cpu.isHalted());

        TestCPU cpu2(CPUModel::M68040);
        setupTables040(cpu2);
        cpu2.reg.sp = 0x4100;
        cpu2.reg.a[0] = 0x3000;
        cpu2.run({ 0x2010 });                       // MOVE.L (A0),D0
        CHECK(cpu2.isHalted());
    }

    SUBCASE("A bus error of the host aborts the instruction") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.faultAddr = 0x5100;                     // Logical 0x2100
        cpu.reg.a[0] = 0x2100;
        cpu.reg.d[1] = 0x1234;
        cpu.run({ 0x30C1 });                        // MOVE.W D1,(A0)+

        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read32(cpu.reg.sp + 2) == TestCPU::codeStart);
        CHECK(cpu.reg.a[0] == 0x2100);
    }

    SUBCASE("A pending write-back is part of a snapshot") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.a[0] = 0x4000;
        cpu.reg.d[1] = 0x22222222;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)

        ByteWriter writer;
        cpu.serialize(writer);

        TestCPU cpu2(CPUModel::M68040);
        cpu2.ram = cpu.ram;
        ByteReader reader(writer.data());
        cpu2.serialize(reader);

        cpu2.execute();                             // Access error
        u32 sp = cpu2.reg.sp;
        CHECK(cpu2.reg.pc0 == 0x1800);
        CHECK(cpu2.read32(sp + 2) == TestCPU::codeStart + 2);
        CHECK(cpu2.read32(sp + 0x18) == 0x4000);    // WB3A
        CHECK(cpu2.read32(sp + 0x1C) == 0x22222222);// WB3D
    }
}

/* The 68030 stacks the logical address of the faulted bus cycle. A handler
 * accesses "the location indicated by the data fault address in the address
 * space defined by the SSW", and it completes the cycle by clearing DF
 * (MC68030UM 8.2.2).
 */
TEST_CASE("Host bus errors stack the logical address (68030)")
{
    SUBCASE("Data read") {

        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);
        cpu.faultAddr = 0x5100;                     // Logical 0x2100
        cpu.reg.a[0] = 0x2100;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::RW | SSW030::SIZ_W | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x2100);     // Fault address
    }

    SUBCASE("Data write") {

        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);
        cpu.faultAddr = 0x5100;
        cpu.reg.a[0] = 0x2100;
        cpu.reg.d[1] = 0x1234;
        cpu.run({ 0x3081 });                        // MOVE.W D1,(A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0xA000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::SIZ_W | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x2100);     // Fault address
        CHECK(cpu.read32(sp + 0x18) == 0x1234);     // Data output buffer
    }

    SUBCASE("Second word of a long word") {

        // Unlike the 68040, the 68030 reports the address of the failed bus cycle
        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);
        cpu.faultAddr = 0x5104;                     // Logical 0x2104
        cpu.reg.a[0] = 0x2102;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        CHECK(cpu.read32(cpu.reg.sp + 0x10) == 0x2104);
    }

    SUBCASE("The handler completes the cycle") {

        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);

        u32 addr = 0x1800;
        for (u16 w : { u16(0x5287),                                 // ADDQ.L #1,D7
                       u16(0x026F), u16(0xFEFF), u16(0x000A),       // ANDI.W #$FEFF,$A(A7)   (clear DF)
                       u16(0x2F7C), u16(0xDEAD), u16(0xF00D), u16(0x002C), // MOVE.L #$DEADF00D,$2C(A7) (DIB)
                       u16(0x4E73) }) {                             // RTE
            cpu.write16(addr, w); addr += 2;
        }
        cpu.faultAddr = 0x5100;
        cpu.reg.a[0] = 0x2100;
        cpu.reg.d[7] = 0;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        for (int i = 0; i < 4; i++) cpu.execute();  // Handler; RTE ends MOVE.L (A0),D0

        CHECK(cpu.reg.d[7] == 1);                   // A single bus error
        CHECK(cpu.reg.d[0] == 0xDEADF00D);
        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2);
    }
}

/* A fault detected by the MMU marks a read-modify-write cycle like a fault
 * signaled by the host. If the handler clears DF, RTE regards the entire
 * instruction as done (MC68030UM 8.2.2).
 */
TEST_CASE("The MMU marks read-modify-write cycles (68030)")
{
    TestCPU cpu(CPUModel::M68030);
    setupShortTables(cpu);

    u32 addr = 0x1800;
    for (u16 w : { u16(0x5287),                                 // ADDQ.L #1,D7
                   u16(0x026F), u16(0xFEFF), u16(0x000A),       // ANDI.W #$FEFF,$A(A7)   (clear DF)
                   u16(0x4E73) }) {                             // RTE
        cpu.write16(addr, w); addr += 2;
    }
    cpu.reg.a[0] = 0x3000;                          // Invalid page
    cpu.reg.d[7] = 0;
    cpu.run({ 0x4AD0 });                            // TAS (A0)

    u32 sp = cpu.reg.sp;
    CHECK(cpu.reg.pc0 == 0x1800);
    CHECK((cpu.read16(sp + 0x0A) & SSW030::RM) != 0);
    CHECK(cpu.read32(sp + 0x10) == 0x3000);

    for (int i = 0; i < 3; i++) cpu.execute();      // Handler

    CHECK(cpu.reg.d[7] == 1);                       // A single bus error
    CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2);   // Behind TAS
}

/* The MMU treats both cycles of a read-modify-write operation as a write:
 * "a write access or a read-modify-write access to the logical address
 * corresponding to this entry causes a bus error exception to be taken
 * immediately" (MC68030UM 9.4, WP), and "an access is considered to be a write
 * for updating purposes if either the R/W or RMC signal is low" (9.5.1.1).
 */
TEST_CASE("Read-modify-write cycles count as writes (68030)")
{
    SUBCASE("Write protection") {

        // The fault is taken in the read cycle, before the operand is tested
        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);
        cpu.write8(0x6000, 0x00);                   // Logical 0x4000 (write protected)
        cpu.reg.a[0] = 0x4000;
        cpu.reg.sr.z = false;
        cpu.run({ 0x4AD0 });                        // TAS (A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));          // Long format (read cycle)
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::RM | SSW030::RW | SSW030::SIZ_B | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x4000);
        CHECK(cpu.read8(0x6000) == 0x00);
    }

    SUBCASE("Write protection (cached operand)") {

        // "The read portion of a read-modify-write operation is forced to miss
        // in the data cache" (7.3.3), so the cached operand does not hide the fault
        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);
        cpu.setCACR(CACR::ED);
        cpu.reg.a[0] = 0x4000;                      // Write protected
        cpu.run({ 0x2010, 0x4AD0 }, 2);             // MOVE.L (A0),D0; TAS (A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.reg.pc0 == 0x1800);
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));          // Long format (read cycle)
        CHECK((cpu.read16(sp + 0x0A) & (SSW030::RM | SSW030::RW)) == (SSW030::RM | SSW030::RW));
    }

    SUBCASE("Modified bit") {

        // A CAS that does not write still marks the page as modified
        TestCPU cpu(CPUModel::M68030);
        setupShortTables(cpu);
        cpu.write32(0x7000, 0x11111111);            // Logical 0x5000
        cpu.reg.a[0] = 0x5000;
        cpu.reg.d[1] = 0x22222222;                  // Compare operand (differs)
        cpu.run({ 0x0ED0, 0x0081 });                // CAS.L D1,D2,(A0)

        CHECK(cpu.reg.pc0 == TestCPU::codeStart + 4);
        CHECK((cpu.read32(tableB + 4 * 5) & 0x10) != 0);        // M
    }

    SUBCASE("Transparent translation") {

        // "The read/write mask bit (RWM) must be set for transparent translation
        // of addresses used by instructions that execute read-modify-write
        // operations. Otherwise, neither the read nor write portions of
        // read-modify-write operations are mapped transparently" (9.3).
        for (bool rwm : { false, true }) {

            TestCPU cpu(CPUModel::M68030);
            setupShortTables(cpu);
            cpu.write8(0x2100, 0x01);               // Transparent
            cpu.write8(0x5100, 0x02);               // Logical 0x2100 through the tables

            // TT0 matches supervisor data reads in 0x00xxxxxx
            cpu.mmu.mmu030.tt0 = 0x8000 | 0x0200 | (rwm ? 0x0100 : 0) | FC::SUPERVISOR_DATA << 4;
            cpu.reg.a[0] = 0x2100;
            cpu.run({ 0x4AD0 });                    // TAS (A0)

            CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2);
            CHECK(cpu.read8(0x2100) == (rwm ? 0x81 : 0x01));
            CHECK(cpu.read8(0x5100) == (rwm ? 0x02 : 0x82));
        }
    }
}

/* Only the operand cycles of CAS, CAS2, and TAS are read-modify-write cycles
 * (MC68030UM 7.3.3). The instructions are fetched with ordinary reads: they may
 * reside in a write-protected page, they do not modify it, and a transparent
 * translation register matches them without RWM.
 */
TEST_CASE("Instruction fetches are no read-modify-write cycles (68030)")
{
    // Runs an instruction in logical page 0x1000
    auto runWords = [](TestCPU &cpu, const std::vector<u16> &words) {

        u32 addr = TestCPU::codeStart;
        for (auto w : words) { cpu.write16(addr, w); addr += 2; }
        for (int i = 0; i < 4; i++) { cpu.write16(addr, 0x4E71); addr += 2; }

        cpu.reg.a[0] = 0x5000;
        cpu.jump(TestCPU::codeStart);
        cpu.execute();
    };

    // TAS (A0), TAS (bd.L,A0), CAS.L D1,D2,(A0), CAS.L D1,D2,xxx.L, CAS2.L D0:D1,D2:D2,(A0):(A0)
    std::vector<std::vector<u16>> programs = {

        { 0x4AD0 }, { 0x4AF0, 0x1170, 0x0000, 0x0000 },
        { 0x0ED0, 0x0081 }, { 0x0EF9, 0x0081, 0x0000, 0x5000 }, { 0x0EFC, 0x8080, 0x8081 }
    };

    SUBCASE("Write protection") {

        // A program may run in write-protected memory
        for (auto &words : programs) {

            CAPTURE(words[0]);
            TestCPU cpu(CPUModel::M68030);
            setupShortTables(cpu);
            cpu.write32(tableB + 4 * 1, 0x1000 | 1 | 4);        // Code page (write protected)
            cpu.mmu.mmu030.atcFlush();
            runWords(cpu, words);

            CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2 * words.size());
            CHECK((cpu.read32(tableB + 4 * 5) & 0x10) != 0);    // M (operand)
        }
    }

    SUBCASE("Modified bit") {

        // Fetching an instruction does not modify the page
        for (auto &words : programs) {

            CAPTURE(words[0]);
            TestCPU cpu(CPUModel::M68030);
            setupShortTables(cpu);
            runWords(cpu, words);

            CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2 * words.size());
            CHECK((cpu.read32(tableB + 4 * 1) & 0x18) == 0x08); // U, but not M
        }
    }

    SUBCASE("Transparent translation") {

        // The code page is invalid in the tables. It can only be accessed through TT0,
        // which matches supervisor program reads in 0x00xxxxxx
        for (auto &words : programs) {

            CAPTURE(words[0]);
            TestCPU cpu(CPUModel::M68030);
            setupShortTables(cpu);
            cpu.write32(tableB + 4 * 1, 0);
            cpu.mmu.mmu030.tt0 = 0x8000 | 0x0200 | FC::SUPERVISOR_PROG << 4;
            runWords(cpu, words);

            CHECK(cpu.reg.pc0 == TestCPU::codeStart + 2 * words.size());
        }
    }
}

/* peek() translates an address like the CPU, but without side effects. It is
 * meant for debuggers, which must not change the state of the emulated machine.
 */

static bool atcEmpty030(TestCPU &cpu)
{
    for (auto &e : cpu.mmu.mmu030.atc) if (e.valid) return false;
    return true;
}

TEST_CASE("Peek (68030)")
{
    SUBCASE("Translation") {

        TestCPU cpu;
        setupShortTables(cpu);

        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_DATA) == 0x5004);
        CHECK(cpu.mmu.peek(0x5FFC, FC::USER_DATA) == 0x7FFC);
        CHECK(!cpu.mmu.peek(0x3000, FC::SUPERVISOR_DATA));               // Invalid
        CHECK(cpu.mmu.peek(0x4000, FC::SUPERVISOR_DATA) == 0x6000);      // Write protected, read
        CHECK(!cpu.mmu.peek(0x4000, FC::SUPERVISOR_DATA, true));         // Write protected, write
        CHECK(cpu.mmu.peek(0x2004, 7) == 0x2004);                        // CPU space
    }

    SUBCASE("No side effects") {

        TestCPU cpu;
        setupShortTables(cpu);

        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_DATA, true) == 0x5004);

        CHECK((cpu.read32(tableA) & 0x08) == 0);                         // U bit not set
        CHECK((cpu.read32(tableB + 4 * 2) & 0x18) == 0);                 // U and M bits not set
        CHECK(atcEmpty030(cpu));
    }

    SUBCASE("ATC") {

        TestCPU cpu;
        setupShortTables(cpu);

        // A read loads the page into the ATC
        cpu.reg.a[0] = 0x2004;
        cpu.run({ 0x2010 });                                             // MOVE.L (A0),D0

        // The descriptor is changed without flushing the ATC. The CPU still uses the old mapping.
        cpu.write32(tableB + 4 * 2, 0x7000 | 1);
        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_DATA) == 0x5004);
    }

    SUBCASE("Disabled") {

        TestCPU cpu;
        setupShortTables(cpu);
        cpu.mmu.mmu030.setTC(TC_4K_2L);

        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_DATA) == 0x2004);
    }
}

TEST_CASE("Peek (68040)")
{
    SUBCASE("Translation") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);

        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_DATA) == 0x5004);
        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_PROG) == 0x5004);
        CHECK(!cpu.mmu.peek(0x3000, FC::SUPERVISOR_DATA));               // Invalid
        CHECK(cpu.mmu.peek(0x4000, FC::SUPERVISOR_DATA) == 0x6000);
        CHECK(!cpu.mmu.peek(0x4000, FC::SUPERVISOR_DATA, true));         // Write protected
    }

    SUBCASE("No side effects") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);

        CHECK(cpu.mmu.peek(0x2004, FC::SUPERVISOR_DATA, true) == 0x5004);

        CHECK((cpu.read32(rootTable) & 8) == 0);
        CHECK((cpu.read32(pointerTable) & 8) == 0);
        CHECK((cpu.read32(pageTable + 4 * 2) & 0x18) == 0);
        for (auto &e : cpu.mmu.mmu040.datc) CHECK(!e.valid);
        for (auto &e : cpu.mmu.mmu040.iatc) CHECK(!e.valid);
    }
}

TEST_CASE("MOVEP instruction timing" * doctest::skip(!MOIRA_EMULATE_ICACHE))
{
    for (auto model : { CPUModel::M68020, CPUModel::M68EC030, CPUModel::M68030 }) {
        for (bool write : { false, true }) {
            for (bool longword : { false, true }) {
                CAPTURE(int(model));
                CAPTURE(write);
                CAPTURE(longword);
                TestCPU cpu(model);
                cpu.portDsack = DSACK_32;
                cpu.setCACR(CACR::E);
                cpu.setA(0, dataBase);
                u16 opcode = 0x0108 | (write ? 0x80 : 0) | (longword ? 0x40 : 0);
                cpu.run({ opcode, 0 });             // Warm the instruction cache
                auto start = cpu.getClock();
                for (int i = 0; i < 2; i++) {
                    cpu.jump(TestCPU::codeStart);
                    cpu.execute();
                }
                int clocks = longword ? 14 : 10;    // MC68030UM 11.6.7
                if (model == CPUModel::M68020) clocks = (longword ? 18 : 12) - int(write);
                CHECK(cpu.getClock() - start == 2 * clocks);
            }
        }
    }
}

TEST_CASE("Instruction cache and CIIN" * doctest::skip(!MOIRA_EMULATE_ICACHE))
{
    // Executes four NOPs at dataBase twice and returns the longword reads of the second pass
    auto secondPass = [](CPUModel model, bool ciin) {

        TestCPU cpu(model);
        cpu.portDsack = DSACK_32;
        if (ciin) cpu.ciinPage = dataBase;
        for (int i = 0; i < 8; i++) cpu.write16(dataBase + 2 * i, 0x4E71);
        cpu.setCACR(CACR::E);

        cpu.jump(dataBase);
        for (int i = 0; i < 4; i++) cpu.execute();
        auto reads = cpu.longReads.size();
        cpu.jump(dataBase);
        for (int i = 0; i < 4; i++) cpu.execute();
        return cpu.longReads.size() - reads;
    };

    // On the 68030, CIIN keeps instructions out of the cache
    CHECK(secondPass(CPUModel::M68030, false) == 0);
    CHECK(secondPass(CPUModel::M68030, true) > 0);

    // The 68020 has no CIIN input
    CHECK(secondPass(CPUModel::M68020, true) == 0);
}

TEST_CASE("CMP and CMPA effective address timing" * doctest::skip(!MOIRA_EMULATE_ICACHE))
{
    for (auto model : { CPUModel::M68020, CPUModel::M68EC030, CPUModel::M68030 }) {
        const bool m030 = model != CPUModel::M68020;
        // The instruction cache is warm. The data cache is disabled (MC68030UM 11.6).
        struct EA { u16 bits; int clocks020, clocks030; }; // Fetch effective address
        for (EA ea : { EA{0x10, 4, 3}, EA{0x18, 4, 3}, EA{0x20, 5, 4}, // (An), (An)+, -(An)
                       EA{0x28, 5, 4}, EA{0x30, 7, 6},                 // (d16,An), (d8,An,Xn)
                       EA{0x3A, 5, 4}, EA{0x3B, 7, 6}, EA{0x38, 4, 4} }) { // PC-relative, abs.W
            for (u16 base : { 0xB040, 0xB0C0 }) { // CMP.W or CMPA.W
                CAPTURE(int(model));
                CAPTURE(ea.bits);
                CAPTURE(base);
                TestCPU cpu(model);
                cpu.portDsack = DSACK_32;
                cpu.setCACR(CACR::E);
                cpu.setA(0, dataBase);
                cpu.setD(0, 0);
                cpu.run({ u16(base | ea.bits), 0x0000, 0x4E71 }, 1);

                // syncCyclePenalty carries odd clocks into the next instruction.
                auto start = cpu.getClock();
                for (int i = 0; i < 2; i++) {
                    cpu.jump(TestCPU::codeStart);
                    cpu.execute();
                }
                int operation = base == 0xB040 ? 2 : 4;
                CHECK(cpu.getClock() - start == 2 * (operation + (m030 ? ea.clocks030 : ea.clocks020)));
            }
        }
    }
}

TEST_CASE("Instruction cache hits keep the 68020 table timing" * doctest::skip(!MOIRA_EMULATE_ICACHE))
{
    for (auto model : { CPUModel::M68020, CPUModel::M68030 }) {
        for (bool cached : { false, true }) {
            CAPTURE(int(model));
            CAPTURE(cached);
            TestCPU cpu(model);
            cpu.portDsack = DSACK_32;
            cpu.setCACR(cached ? CACR::E : 0);
            cpu.setD(0, 200);

            // Put the loop in the region where TestCPU counts host bus reads.
            for (int i = 0; i < 8; i++) cpu.write16(dataBase + 2 * i, 0x4E71);
            cpu.write16(dataBase + 16, 0x51C8);  // DBF D0,loop
            cpu.write16(dataBase + 18, 0xFFEE);
            cpu.jump(dataBase);
            for (int i = 0; i < 9; i++) cpu.execute();
            REQUIRE(cpu.getPC0() == dataBase);

            cpu.longReads.clear();
            auto start = cpu.getClock();
            for (int i = 0; i < 100 * 9; i++) cpu.execute();
            REQUIRE(cpu.getPC0() == dataBase);
            CHECK(cpu.getD(0) == 99);
            // MC68020UM 8.2.15-16: eight NOPs at 2 clocks, taken DBF at 6.
            // With the cache disabled this aligned loop fills five longwords.
            CHECK(cpu.longReads.size() == (cached ? 0 : 100 * 5));
            CHECK(cpu.getClock() - start == 100 * (8 * 2 + 6 + (cached ? 0 : 5 * 2)));
        }
    }
}

TEST_CASE("JSR, BSR and RTS instruction-cache timing" * doctest::skip(!MOIRA_EMULATE_ICACHE))
{
    const u32 pc = TestCPU::codeStart;
    const u32 sub = pc + 0x40;
    for (auto model : { CPUModel::M68020, CPUModel::M68EC030, CPUModel::M68030 }) {
        const bool m030 = model != CPUModel::M68020;
        struct Call { u16 opcode, ext1, ext2; int length, clocks020, clocks030; };
        for (Call call : {
            Call{0x4E90, 0, 0, 2, 4, 6},                 // JSR (A0)
            Call{0x4EA8, 0, 0, 4, 5, 8},                 // JSR (0,A0)
            Call{0x4EB0, 0, 0, 4, 7, 10},                // JSR (0,A0,D0.W)
            Call{0x4EB8, u16(sub), 0, 4, 4, 6},          // JSR abs.W
            Call{0x4EB9, 0, u16(sub), 6, 4, 6},          // JSR abs.L
            Call{0x4EBA, 0x003E, 0, 4, 5, 8},            // JSR (d16,PC)
            Call{0x4EBB, 0x003E, 0, 4, 7, 10},           // JSR (d8,PC,D0.W)
            Call{0x613E, 0, 0, 2, 7, 6},                 // BSR.B
            Call{0x6100, 0x003E, 0, 4, 7, 6},            // BSR.W
            Call{0x61FF, 0, 0x003E, 6, 7, 6}             // BSR.L
        }) {
            CAPTURE(int(model));
            CAPTURE(call.opcode);
            TestCPU cpu(model);
            cpu.portDsack = DSACK_32;
            cpu.setCACR(CACR::E);
            cpu.setA(0, sub);
            cpu.setD(0, 0);
            cpu.write16(sub, 0x4E75);                    // RTS
            cpu.run({ call.opcode, call.ext1, call.ext2 }, 2);
            // Measure two calls and two returns so an odd clock carried by
            // syncCyclePenalty is included in the observed elapsed time.
            auto start = cpu.getClock();
            for (int i = 0; i < 2; i++) {
                cpu.jump(pc);
                cpu.execute();
                REQUIRE(cpu.getPC0() == sub);
            }
            CHECK(cpu.getClock() - start == 2 * (m030 ? call.clocks030 : call.clocks020));
            start = cpu.getClock();
            for (int i = 0; i < 2; i++) {
                cpu.jump(sub);
                cpu.execute();
                REQUIRE(cpu.getPC0() == pc + call.length);
            }
            CHECK(cpu.getClock() - start == 2 * (m030 ? 9 : 10));
        }
    }
}

TEST_CASE("An expired DBcc refills from the instruction cache")
{
    enum { Warm, Cold, Disabled };

    for (auto model : { CPUModel::M68020, CPUModel::M68EC020, CPUModel::M68030, CPUModel::M68EC030 }) {
        for (u8 port : { DSACK_32, DSACK_16 }) {
            for (u32 dbf : { dataBase + 2, dataBase + 4 }) {
                for (int cache : { Warm, Cold, Disabled }) {
                    CAPTURE(int(model));
                    CAPTURE(int(port));
                    CAPTURE(dbf);
                    CAPTURE(cache);
                    TestCPU cpu(model);
                    cpu.portDsack = port;
                    cpu.setCACR(cache == Disabled ? 0 : CACR::E);

                    // (NOP;) MOVEQ #count,D0; DBF D0,*; NOP; BRA.S back
                    for (u32 a = dataBase; a < dbf - 2; a += 2) cpu.write16(a, 0x4E71);
                    cpu.write16(dbf - 2, cache == Cold ? 0x7000 : 0x7001);
                    cpu.write16(dbf, 0x51C8);
                    cpu.write16(dbf + 2, 0xFFFE);
                    cpu.write16(dbf + 4, 0x4E71);
                    cpu.write16(dbf + 6, u16(0x6000 | u8(dataBase - (dbf + 8))));
                    cpu.jump(dataBase);

                    // Run up to the expired DBF: in the first pass if the cache
                    // shall be cold, after one pass through the program otherwise
                    int nops = (dbf - 2 - dataBase) / 2;
                    int steps = cache == Cold ? nops + 1 : 2 * nops + 7;
                    for (int i = 0; i < steps; i++) cpu.execute();
                    REQUIRE(cpu.getPC0() == dbf);
                    REQUIRE(cpu.getD(0) == 0);

                    cpu.longReads.clear();
                    cpu.smallReads = 0;
                    auto clock = cpu.getClock();
                    cpu.execute();
                    REQUIRE(cpu.getPC0() == dbf + 4);

                    // The extra access is a pipeline refill (MC68030UM 12.7.1), which
                    // the tables count as an instruction access: (0/3/0), and none in
                    // the cache case (MC68020UM 8.2.15, MC68030UM 11.6.15). Without a
                    // cache hit, the word comes from the latch at 4n+2 (MC68020UM 1.6,
                    // MC68030UM 11.2.2) and from the bus at 4n. The refetch reads that
                    // longword again if the cache is disabled.
                    size_t fetches = cache == Warm ? 0 : cache == Cold ? 1 : 2;

                    if (port == DSACK_32) {
                        CHECK(cpu.longReads.size() == fetches);
                        CHECK(cpu.smallReads == 0);
                        if (cache == Disabled && (dbf & 3) == 0 && cpu.longReads.size() == 2) {
                            CHECK(cpu.longReads[0] == dbf + 4);
                            CHECK(cpu.longReads[1] == dbf + 4);
                        }
                    } else {
                        CHECK(cpu.longReads.empty());
                        CHECK(cpu.smallReads == 4 * int(fetches));
                    }

                    // MC68020UM 8.2.15: 10 clocks, in the worst case too. The 68030
                    // figure without a cache hit (13, MC68030UM 11.6.15) is not modelled.
                    CHECK(cpu.getClock() - clock == 10);
                }
            }
        }
    }
}

/* A misaligned operand may start in one page and end in the next one. The two
 * pages are translated independently, as they may be mapped anywhere. In the
 * tables used here, logical 0x1000 is mapped to 0x1000 and logical 0x2000 to
 * 0x5000, so an operand at 0x1FFE continues at physical 0x5000.
 */
static void fillPages(TestCPU &cpu)
{
    cpu.write32(0x1FFC, 0x11223344);                // End of logical page 0x1000
    cpu.write32(0x2000, 0xAABBCCDD);                // Physical neighbor (logical 0x2000 is elsewhere)
    cpu.write32(0x5000, 0x55667788);                // Start of logical page 0x2000
}

TEST_CASE("A misaligned operand that crosses a page is translated page by page (68040)")
{
    SUBCASE("Read") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        fillPages(cpu);

        cpu.reg.a[0] = 0x1FFD;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        CHECK(cpu.reg.d[0] == 0x22334455);
        cpu.reg.a[0] = 0x1FFE;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x33445566);
        cpu.reg.a[0] = 0x1FFF;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x44556677);
        cpu.reg.a[0] = 0x1FFF;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0
        CHECK((cpu.reg.d[0] & 0xFFFF) == 0x4455);

        // An operand that ends at the boundary is not affected
        cpu.reg.a[0] = 0x1FFC;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x11223344);
    }

    SUBCASE("Write") {

        for (u32 addr : { 0x1FFD, 0x1FFE, 0x1FFF }) {

            TestCPU cpu(CPUModel::M68040);
            setupTables040(cpu);
            fillPages(cpu);

            cpu.reg.a[0] = addr;
            cpu.reg.d[1] = 0xDEADBEEF;
            cpu.run({ 0x2081 });                    // MOVE.L D1,(A0)

            u32 n = 0x2000 - addr;
            u32 lo = (0x11223344 & ~(0xFFFFFFFF >> 8 * (4 - n))) | (0xDEADBEEF >> 8 * (4 - n));
            u32 hi = (0x55667788 & (0xFFFFFFFF >> 8 * (4 - n))) | (0xDEADBEEF << 8 * n);
            CHECK(cpu.read32(0x1FFC) == lo);
            CHECK(cpu.read32(0x5000) == hi);
            CHECK(cpu.read32(0x2000) == 0xAABBCCDD);
        }

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        fillPages(cpu);

        cpu.reg.a[0] = 0x1FFF;
        cpu.reg.d[1] = 0xBEEF;
        cpu.run({ 0x3081 });                        // MOVE.W D1,(A0)
        CHECK(cpu.read32(0x1FFC) == 0x112233BE);
        CHECK(cpu.read32(0x5000) == 0xEF667788);
        CHECK(cpu.read32(0x2000) == 0xAABBCCDD);
    }

    SUBCASE("8K pages") {

        // Logical 0x2000 - 0x3FFF is mapped to 0x6000, logical 0x4000 to 0xA000
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu, true);
        cpu.write32(0x6FFC, 0x01020304);
        cpu.write32(0x7000, 0x05060708);
        cpu.write32(0x7FFC, 0x11223344);
        cpu.write32(0x8000, 0xAABBCCDD);
        cpu.write32(0xA000, 0x55667788);

        // No page boundary at 0x3000
        cpu.reg.a[0] = 0x2FFE;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        CHECK(cpu.reg.d[0] == 0x03040506);

        cpu.reg.a[0] = 0x3FFE;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x33445566);
    }

    /* "MA is set if an ATC fault occurs for second-page access that spans two
     * pages in memory", and the fault address "contains the address of the
     * first byte of the transfer, regardless of which of the two or three bus
     * transfers for the misaligned access was faulted" (MC68040UM 8.4.6.2,
     * 8.4.6.4).
     */
    SUBCASE("Read fault in the second page") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.a[0] = 0x2FFE;                      // Logical 0x3000 is invalid
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::MA | SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2FFE);     // Fault address
    }

    SUBCASE("Write fault in the second page") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32(0x5FFC, 0x11223344);
        cpu.write16(0x1800, 0x4E71);                // NOP
        cpu.reg.a[0] = 0x2FFF;
        cpu.reg.d[1] = 0xDEADBEEF;
        cpu.run({ 0x2081 }, 2);                     // MOVE.L D1,(A0), and one more step

        // The frame is examined inside the handler, whether the access error
        // has been taken during the instruction or at its end
        u32 sp = cpu.reg.sp;
        CHECK(sp == TestCPU::stackStart - 60);
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::MA | SSW040::ATC | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x2FFF);     // Fault address
        CHECK(cpu.read32(sp + 0x18) == 0x2FFF);     // WB3A
        CHECK(cpu.read32(sp + 0x1C) == 0xDEADBEEF); // WB3D

        // Nothing has been written to the first page
        CHECK(cpu.read32(0x5FFC) == 0x11223344);
    }

    SUBCASE("Fault in the first page") {

        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.reg.a[0] = 0x3FFE;                      // Logical 0x3000 is invalid, 0x4000 is valid
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 0x0C) == (SSW040::ATC | SSW040::RW | SSW040::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x14) == 0x3FFE);
    }

    SUBCASE("The second page is faulted in") {

        // The handler maps the page and returns. The instruction is restarted.
        TestCPU cpu(CPUModel::M68040);
        setupTables040(cpu);
        cpu.write32(0x5FFC, 0x11223344);
        cpu.write32(0x8000, 0x55667788);
        cpu.write16(0x1800, 0x4E73);                // RTE
        cpu.reg.a[0] = 0x2FFE;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        CHECK(cpu.reg.pc0 == 0x1800);

        cpu.write32(pageTable + 4 * 3, 0x8000 | 1);
        cpu.mmu.mmu040.atcFlush();
        cpu.execute();                              // RTE
        cpu.execute();                              // MOVE.L (A0),D0
        CHECK(cpu.reg.d[0] == 0x33445566);
    }
}

TEST_CASE("A misaligned operand that crosses a page is translated page by page (68030)")
{
    SUBCASE("Read") {

        TestCPU cpu;
        setupShortTables(cpu);
        fillPages(cpu);

        cpu.reg.a[0] = 0x1FFD;
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0
        CHECK(cpu.reg.d[0] == 0x22334455);
        cpu.reg.a[0] = 0x1FFE;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x33445566);
        cpu.reg.a[0] = 0x1FFF;
        cpu.run({ 0x2010 });
        CHECK(cpu.reg.d[0] == 0x44556677);
        cpu.reg.a[0] = 0x1FFF;
        cpu.run({ 0x3010 });                        // MOVE.W (A0),D0
        CHECK((cpu.reg.d[0] & 0xFFFF) == 0x4455);
    }

    SUBCASE("Read with the data cache") {

        TestCPU cpu;
        setupShortTables(cpu);
        fillPages(cpu);
        cpu.setCACR(CACR::ED);

        cpu.reg.a[0] = 0x1FFE;
        cpu.run({ 0x2010, 0x2010 }, 2);             // MOVE.L (A0),D0 (twice)
        CHECK(cpu.reg.d[0] == 0x33445566);
    }

    SUBCASE("Write") {

        for (bool cache : { false, true }) {

            TestCPU cpu;
            setupShortTables(cpu);
            fillPages(cpu);
            if (cache) cpu.setCACR(CACR::ED);

            cpu.reg.a[0] = 0x1FFF;
            cpu.reg.d[1] = 0xDEADBEEF;
            cpu.run({ 0x2081, 0x2010 }, 2);         // MOVE.L D1,(A0), MOVE.L (A0),D0
            CHECK(cpu.read32(0x1FFC) == 0x112233DE);
            CHECK(cpu.read32(0x5000) == 0xADBEEF88);
            CHECK(cpu.read32(0x2000) == 0xAABBCCDD);
            CHECK(cpu.reg.d[0] == 0xDEADBEEF);
        }
    }

    // The 68030 reports the address of the bus cycle that has faulted. A
    // handler that maps the page and reruns the cycle needs this address.
    SUBCASE("Read fault in the second page") {

        TestCPU cpu;
        setupShortTables(cpu);
        cpu.reg.a[0] = 0x2FFE;                      // Logical 0x3000 is invalid
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0xB000 | 2 * 4));
        CHECK(cpu.read16(sp + 0x0A) == (SSW030::DF | SSW030::RW | SSW030::SIZ_L | FC::SUPERVISOR_DATA));
        CHECK(cpu.read32(sp + 0x10) == 0x3000);     // Fault address
    }

    SUBCASE("Write fault in the second page") {

        TestCPU cpu;
        setupShortTables(cpu);
        cpu.write32(0x5FFC, 0x11223344);
        cpu.reg.a[0] = 0x2FFF;
        cpu.reg.d[1] = 0xDEADBEEF;
        cpu.run({ 0x2081 });                        // MOVE.L D1,(A0)

        u32 sp = cpu.reg.sp;
        CHECK(cpu.read16(sp + 6) == (0xA000 | 2 * 4));
        CHECK(cpu.read32(sp + 0x10) == 0x3000);     // Fault address
        CHECK(cpu.read32(0x5FFC) == 0x11223344);
    }

    SUBCASE("Fault in the first page") {

        TestCPU cpu;
        setupShortTables(cpu);
        cpu.reg.a[0] = 0x3FFE;                      // Logical 0x3000 is invalid, 0x4000 is valid
        cpu.run({ 0x2010 });                        // MOVE.L (A0),D0

        CHECK(cpu.read32(cpu.reg.sp + 0x10) == 0x3FFE);
    }
}

TEST_SUITE_END();

}
