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

TEST_SUITE_BEGIN("Serialization");

/* A minimal system with 1 MB of RAM running a small loop that modifies data
 * registers, memory and an FPU register
 */
class TestCPU : public Moira {

public:

    using Moira::reg;
    using Moira::flags;

    mutable std::vector<u8> ram = std::vector<u8>(1 << 20);

    static constexpr u32 codeStart = 0x1000;
    static constexpr u32 stackStart = 0x0F00;

    u8 read8(u32 addr) const override { return ram[addr & 0xFFFFF]; }
    u16 read16(u32 addr) const override { return u16(read8(addr) << 8 | read8(addr + 1)); }
    u32 read32(u32 addr) const override { return u32(read16(addr)) << 16 | read16(addr + 2); }
    void write8(u32 addr, u8 val) const override { ram[addr & 0xFFFFF] = val; }
    void write16(u32 addr, u16 val) const override { write8(addr, u8(val >> 8)); write8(addr + 1, u8(val)); }
    void write32(u32 addr, u32 val) const override { write16(addr, u16(val >> 16)); write16(addr + 2, u16(val)); }

    TestCPU(CPUModel model = CPUModel::M68030, CPModel cp = CPModel::M68882)
    {
        setModel(model);
        setCPModel(cp);

        write32(0, stackStart);
        write32(4, codeStart);

        u32 addr = codeStart;
        for (u16 w : { 0x5280,              // loop: ADDQ.L  #1,D0
                       0xD280,              //       ADD.L   D0,D1
                       0x20C1,              //       MOVE.L  D1,(A0)+
                       0xF200, 0x4000,      //       FMOVE.L D0,FP0
                       0x51CA, 0xFFF4,      //       DBRA    D2,loop
                       0x60F0 }) {          //       BRA     loop
            write16(addr, w);
            addr += 2;
        }
        reset();

        reg.a[0] = 0x20000;
        reg.d[2] = 0xFFFF;
        setCACR(model >= CPUModel::M68EC030 ? (CACR::E | CACR::ED) : 0);
    }

    void run(int instructions) { for (int i = 0; i < instructions; i++) execute(); }
};

TEST_CASE("Round trip")
{
    TestCPU cpu1;
    cpu1.run(1000);

    // The program loops without raising exceptions (the FPU is in use)
    CHECK(cpu1.getPC() >= TestCPU::codeStart);
    CHECK(cpu1.getPC() < TestCPU::codeStart + 16);
    CHECK(cpu1.getD(0) == 200);

    ByteWriter writer;
    cpu1.serialize(writer);

    // Restore the snapshot in a CPU with a different configuration
    TestCPU cpu2(CPUModel::M68000, CPModel::NONE);
    cpu2.ram = cpu1.ram;

    ByteReader reader(writer.data());
    cpu2.serialize(reader);

    CHECK(reader.consumed() == writer.size());
    CHECK(cpu2.getModel() == CPUModel::M68030);
    CHECK(cpu2.getDasmModel() == CPUModel::M68030);
    CHECK(cpu2.getCPModel() == CPModel::M68882);
    CHECK(cpu2.getClock() == cpu1.getClock());
    CHECK(cpu2.checksum() == cpu1.checksum());

    // Both CPUs continue identically
    cpu1.run(1000);
    cpu2.run(1000);
    CHECK(cpu2.getClock() == cpu1.getClock());
    CHECK(cpu2.getD(0) == cpu1.getD(0));
    CHECK(cpu2.getD(1) == cpu1.getD(1));
    CHECK(cpu2.checksum() == cpu1.checksum());
    CHECK(cpu2.ram == cpu1.ram);
}

TEST_CASE("Copying")
{
    TestCPU cpu1;
    cpu1.run(500);

    TestCPU cpu2(CPUModel::M68010, CPModel::NONE);
    cpu2.ram = cpu1.ram;
    cpu2.copyState(cpu1);

    CHECK(cpu2.getModel() == CPUModel::M68030);
    CHECK(cpu2.checksum() == cpu1.checksum());

    cpu1.run(500);
    cpu2.run(500);
    CHECK(cpu2.checksum() == cpu1.checksum());

    // The checksum reflects state changes
    auto before = cpu1.checksum();
    cpu1.run(1);
    CHECK(cpu1.checksum() != before);
}

TEST_CASE("Debugger items are not part of the state")
{
    TestCPU cpu1;
    cpu1.run(100);

    auto checksum = cpu1.checksum();
    cpu1.debugger.breakpoints.setAt(0x2000);
    CHECK((cpu1.flags & State::CHECK_BP) != 0);
    CHECK(cpu1.checksum() == checksum);

    // Restoring the state keeps the debugger flags of the receiving instance
    TestCPU cpu2;
    cpu2.copyState(cpu1);
    CHECK((cpu2.flags & State::CHECK_BP) == 0);

    cpu2.debugger.watchpoints.setAt(0x3000);
    cpu2.copyState(cpu1);
    CHECK((cpu2.flags & State::CHECK_WP) != 0);
    CHECK(cpu2.checksum() == cpu1.checksum());
}

TEST_CASE("Invalid snapshots")
{
    TestCPU cpu;
    cpu.run(10);

    ByteWriter writer;
    cpu.serialize(writer);

    // A different version is rejected
    auto data = writer.data();
    data[3] ^= 1;   // Least significant byte of the major version
    {
        TestCPU other;
        ByteReader reader(data);
        CHECK_THROWS_AS(other.serialize(reader), SnapshotError);
    }

    // An invalid configuration is rejected
    data = writer.data();
    data[16] = 0xFF;   // CPU model (behind four 32-bit version numbers)
    {
        TestCPU other;
        ByteReader reader(data);
        CHECK_THROWS_AS(other.serialize(reader), SnapshotError);
    }

    // Truncated data is rejected
    data = writer.data();
    data.resize(data.size() - 1);
    {
        TestCPU other;
        ByteReader reader(data);
        CHECK_THROWS_AS(other.serialize(reader), SnapshotError);
    }
}

TEST_CASE("Power-up state")
{
    // A used CPU behaves like a new one after clearing its state
    TestCPU cpu1;
    cpu1.run(1000);
    cpu1.ram = TestCPU().ram;
    cpu1.clearState();
    CHECK(cpu1.getClock() == 0);
    cpu1.reset();

    // A new CPU that has been reset with a clock starting at 0
    TestCPU cpu2;
    cpu2.setClock(0);
    cpu2.reset();
    CHECK(cpu1.checksum() == cpu2.checksum());
}

TEST_CASE("Archives")
{
    u8 a = 0x12; u16 b = 0x3456; u32 c = 0x789ABCDE; u64 d = 0x0123456789ABCDEF;
    i8 e = -1; i16 f = -2; i32 g = -3; i64 h = -4; bool t = true;

    ByteWriter writer;
    writer << a << b << c << d << e << f << g << h << t;
    CHECK(writer.size() == 1 + 2 + 4 + 8 + 1 + 2 + 4 + 8 + 1);

    // Values are stored in big-endian byte order
    CHECK(writer.data()[1] == 0x34);
    CHECK(writer.data()[2] == 0x56);

    u8 a2 = 0; u16 b2 = 0; u32 c2 = 0; u64 d2 = 0;
    i8 e2 = 0; i16 f2 = 0; i32 g2 = 0; i64 h2 = 0; bool t2 = false;

    ByteReader reader(writer.data());
    reader << a2 << b2 << c2 << d2 << e2 << f2 << g2 << h2 << t2;
    CHECK(a2 == a); CHECK(b2 == b); CHECK(c2 == c); CHECK(d2 == d);
    CHECK(e2 == e); CHECK(f2 == f); CHECK(g2 == g); CHECK(h2 == h); CHECK(t2 == t);

    // The checksum depends on the values and their order
    Checksummer s1, s2, s3;
    s1 << a << b;
    s2 << a << b;
    s3 << b << a;
    CHECK(s1.checksum() == s2.checksum());
    CHECK(s1.checksum() != s3.checksum());
}

TEST_SUITE_END();

}
