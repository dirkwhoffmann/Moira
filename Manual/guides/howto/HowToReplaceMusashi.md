# Replacing Musashi

[Musashi](https://github.com/kstenerud/Musashi) is a widely used 68k emulator with a C API. Moira comes with an adapter that implements this API on top of Moira. Applications written for Musashi can switch to Moira without changing their code: They keep calling `m68k_execute()`, `m68k_set_irq()` and the other functions of `m68k.h`, and they keep providing `m68k_read_memory_8()` and the other memory functions.

The adapter consists of two files in the `Adapters/Musashi` folder:

| File | Purpose |
|:-----|:--------|
| `m68k.h` | The public header of Musashi (unchanged) |
| `MusashiAdapter.cpp` | The implementation of the Musashi API |

## Switching to Moira

Remove the Musashi sources (`m68kcpu.c`, `m68kops.c`, `m68kdasm.c`, `m68kfpu.c` and the generated files) from your project and link against the library `moira_musashi` instead. With CMake, this is all it takes:

```cmake
add_executable(sim sim.c osd_linux.c)
target_include_directories(sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sim PRIVATE moira_musashi)
```

The directory that contains your `m68kconf.h` has to be on the include path (or selected with `MUSASHI_CNF`, as with Musashi). The library compiles `MusashiAdapter.cpp` as part of your application, because the adapter evaluates your configuration file.

Without CMake, compile the Moira sources and `MusashiAdapter.cpp` with the following definitions, which the adapter relies on:

```text
MOIRA_NAMESPACE=moira_musashi
MOIRA_VIRTUAL_API=false
MOIRA_COMPATIBILITY=MUSASHI
MOIRA_PRECISE_TIMING=false
MOIRA_EMULATE_ADDRESS_ERROR=true
MOIRA_NOTIFY_PC=true
MOIRA_WILL_EXECUTE=I==Instr::STOP||I==Instr::TAS||I==Instr::BKPT||I==Instr::RTE||(I==Instr::CMPI&&M==Mode::DN&&S==Long)
```

The interface functions of Moira are not virtual. The adapter defines them and forwards the memory accesses and events to your Musashi callbacks. Moira uses its Musashi compatibility mode, which adopts the timing of Musashi (see [Compatibility Modes](/guides/concepts/CompatibilityModes)). A namespace of its own lets the adapter coexist with other Moira builds in the same program.

## The Example Program

Musashi comes with an example program that emulates a small computer with a ROM, a RAM, an input device, an output device and a non-maskable interrupt. The program echoes the keys you type, one per second, and the `~` key triggers a non-maskable interrupt, which makes the program reset itself. `Examples/MusashiSim` contains this program, taken unchanged from Musashi, built against the adapter:

```bash
./build/Examples/MusashiSim/sim Examples/MusashiSim/program.bin
```

Press `ESC` to quit. The example uses most of the adapter: ROM and RAM share the same addresses and are told apart by the function code callback, the devices answer the interrupt acknowledge callback, and the `RESET` instruction calls the reset callback.

## Configuration

The adapter evaluates your `m68kconf.h` like Musashi does. Each callback is invoked via the macro of your configuration file (`M68K_OPT_SPECIFY_HANDLER`), via the function registered with the corresponding `m68k_set_..._callback()` function (`M68K_OPT_ON`), or not at all (`M68K_OPT_OFF`).

| Option | Callback | Called... |
|:-------|:---------|:----------|
| `M68K_EMULATE_INT_ACK` | Interrupt acknowledge | ...when an interrupt is processed. The callback returns a vector number, `M68K_INT_ACK_AUTOVECTOR` or `M68K_INT_ACK_SPURIOUS`. |
| `M68K_EMULATE_BKPT_ACK` | Breakpoint acknowledge | ...when `BKPT` is executed (68010 and later). The breakpoint number is passed on the 68020 and later, 0 on the 68010. |
| `M68K_EMULATE_RESET` | Reset instruction | ...when `RESET` is executed. |
| `M68K_CMPILD_HAS_CALLBACK` | CMPI.L | ...when `CMPI.L #<data>,Dn` is executed. |
| `M68K_RTE_HAS_CALLBACK` | RTE | ...when `RTE` is executed in supervisor mode. |
| `M68K_TAS_HAS_CALLBACK` | TAS | ...before `TAS` writes to memory. The write is skipped unless the callback returns 1. |
| `M68K_ILLG_HAS_CALLBACK` | Illegal instruction | ...before an illegal instruction exception is raised (including `BKPT`). If the callback returns a value other than 0, the exception is skipped. |
| `M68K_TRAP_HAS_CALLBACK` | Trap | ...before the exception of `TRAP #n` is raised. If the callback returns a value other than 0, the exception is skipped. |
| `M68K_EMULATE_FC` | Function code | ...before each memory access. |
| `M68K_MONITOR_PC` | PC changed | ...when the program counter changes by a jump, a subroutine call or return, `RTE`, an exception or a reset. |
| `M68K_INSTRUCTION_HOOK` | Instruction hook | ...before each instruction. |

Inside the illegal instruction and the trap callback, `m68k_set_reg(M68K_REG_PC, ...)` sets the address where execution continues if the callback returns a value other than 0.

With `M68K_SEPARATE_READS`, accesses in program space use `m68k_read_immediate_16()` and `m68k_read_immediate_32()` for words and long words and `m68k_read_pcrelative_8()` for bytes. The disassembler reads with `m68k_read_disassembler_16()`.

The following options don't apply to the adapter:

| Option | Behavior of the adapter |
|:-------|:-----------------------|
| `M68K_EMULATE_010` ... `M68K_EMULATE_040` | All CPU models are available. |
| `M68K_EMULATE_PREFETCH` | Moira always emulates the prefetch queue. |
| `M68K_EMULATE_ADDRESS_ERROR` | Moira always emulates address errors. |
| `M68K_EMULATE_TRACE` | Moira always emulates the trace modes. |
| `M68K_EMULATE_PMMU` | The MMU is part of the 68030 and the 68040 models. |
| `M68K_SIMULATE_PD_WRITES` | Moira writes long words in the order of the real CPU. `m68k_write_memory_32_pd()` isn't used. |
| `M68K_LOG_ENABLE` | No log output. |
| `M68K_COMPILE_FOR_MAME` | Not supported. |

## Differences to Musashi

The adapter has been compared with Musashi (see below). The following differences remain. Most of them exist because Moira emulates the real CPU more closely:

- **Interrupts.** Musashi only checks for interrupts when `m68k_execute()` is called and when the status register changes. Moira samples the interrupt lines like the real CPU. An interrupt may therefore be processed an instruction earlier or later.
- **Halting.** `m68k_pulse_halt()` ends the current timeslice. Musashi continues until the timeslice is used up.
- **Bus errors.** `m68k_pulse_bus_error()` is only honored inside a memory callback. The access is aborted when the callback returns.
- **Timing.** The cycle counts are Moira's. The Musashi compatibility mode adopts Musashi's timing for a few instructions, but the 68020 and later models follow Moira's own timing.
- **Long words.** On the 68000 and 68010, Moira splits long word accesses into two word accesses. `m68k_read_memory_32()` and `m68k_write_memory_32()` are only used by the 68020 and later.
- **CPU models.** The 68EC040 and the 68LC040 have no FPU, as on the real chips (Musashi equips all models from the 68030 on with an FPU). The SCC68070 is emulated as a 68010.
- **Changing the model.** `m68k_set_cpu_type()` resets parts of the CPU state. Select the model before calling `m68k_pulse_reset()`.
- **Contexts.** `m68k_get_context()` stores a Moira snapshot. Applications that treat the context as an opaque block of `m68k_context_size()` bytes are not affected.
- **Registers.** `M68K_REG_PREF_ADDR` and `M68K_REG_PREF_DATA` describe the prefetch queue of Moira: the address and the content of the word that follows the next instruction word.
- **Program counter.** `m68k_set_reg(M68K_REG_PC, ...)` outside of a callback takes effect when the CPU continues, i.e. with the next call to `m68k_execute()`. Then, the prefetch queue is refilled.
- **PC changed callback.** Like Musashi, the adapter doesn't report branches with an 8-bit or 16-bit displacement and `DBcc`. A few instructions report the address of the next sequential instruction, e.g. `DBcc` on the 68000 when the loop ends.

## Testing the Adapter

The callback test in `Tests/Adapters/Musashi` runs a set of small programs twice: on Musashi and on the adapter. Both runs print every callback, every executed instruction and the CPU state at the end of each program. The CTest `MusashiCallbacks` passes if both logs are identical:

```bash
cd build
ctest -L adapter
```
