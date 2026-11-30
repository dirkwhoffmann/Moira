---
title: "Overview"
---
# Overview

The whole public API hangs off a single object of class [moira::Moira](/api/moira-Moira). The class is abstract: to use it, derive your own CPU class and connect it to your memory by implementing the memory access functions. See [Integrating the CPU Core](/guides/howto/HowToUseTheCpu) for a walk-through.

All symbols live in the namespace `moira`. The name can be changed at compile time with the option `MOIRA_NAMESPACE`, which makes it possible to link several differently configured CPU cores into one program (see the [configuration options](/api/ConfigOptions)).

## Classes

| Class | Purpose |
|:------|:--------|
| [moira::Moira](/api/moira-Moira) | The CPU: configuration, execution, registers, disassembler. |
| [moira::Debugger](/api/moira-Debugger) | Breakpoints, watchpoints, catchpoints, software traps, single-stepping and instruction logging. Available as `Moira::debugger`. |
| [moira::Guards](/api/moira-Guards) | Base class of [Breakpoints](/api/moira-Breakpoints), [Watchpoints](/api/moira-Watchpoints) and [Catchpoints](/api/moira-Catchpoints). |
| [moira::SoftwareTraps](/api/moira-SoftwareTraps) | A table of software traps. |
| [moira::FPU](/api/moira-FPU) | The floating-point unit (68881, 68882 and the FPU of the 68040): registers and arithmetic. |
| [moira::FpuEnv](/api/moira-FpuEnv) | The floating-point environment: rounding mode, precision, exception flags and the rounded arithmetic. |
| [moira::MFloat80](/api/moira-MFloat80) | The 80-bit extended precision value type. |
| [moira::FpuFormats](/api/moira-FpuFormats) | Conversions between `MFloat80` and the memory formats of the FPU. |
| [moira::MMU](/api/moira-MMU) | The memory management unit. Dispatches to [MMU030](/api/moira-MMU030) or [MMU040](/api/moira-MMU040). |
| [moira::ByteWriter](/api/moira-ByteWriter), [moira::ByteReader](/api/moira-ByteReader) | Archives that write a snapshot into a byte buffer and read it back. See [Snapshots](/api/Snapshots). |
| [moira::Checksummer](/api/moira-Checksummer) | An archive that computes a checksum of the CPU state. |

## Delegates

The functions the CPU calls to communicate with your application are protected member functions of [moira::Moira](/api/moira-Moira). They are virtual unless `MOIRA_VIRTUAL_API` is disabled:

- **Memory access.** `read8`, `read16`, `read32`, `write8`, `write16`, `write32` are required. The functions `read16OnReset`, `read16Dasm`, `dsack`, `ciin`, `acceptsTasWrite` and `readIrqVector` are optional refinements.
- **Notifications.** `didResetCPU`, `didHaltCPU`, `willExecute`, `didExecute`, `willInterrupt`, `didJumpToVector`, `didChangePC`, `didChangeCACR` and others inform you about what the CPU is doing. They do nothing by default. See [Using the Delegation System](/guides/howto/HowToUseDelegates).
- **Host handlers.** `handleIllegal` and `handleTrap` let you handle illegal opcodes and `TRAP` instructions instead of raising an exception. See [Using the Delegation System](/guides/howto/HowToUseDelegates).
- **Debugger events.** `didReachBreakpoint`, `didReachWatchpoint`, `didReachCatchpoint`, `didReachSoftstop`, `didReachSoftwareTrap` and `didLogInstruction` report debugger events. The CPU doesn't stop on its own. See [Using the Debugger](/guides/howto/HowToUseTheDebugger).

## Types

The data types of the API are collected on a single page, [Types and Enumerations](/api/moira). The most important ones are:

| Type | Purpose |
|:-----|:--------|
| [CPUModel](/api/enum-CPUModel) | The emulated CPU model. |
| [Registers](/api/moira-Registers) | The register set, as returned by the debugger's log. |
| [Syntax](/api/enum-Syntax), [LetterCase](/api/enum-LetterCase), [DasmStyle](/api/moira-DasmStyle) | Disassembler configuration. |
| [Instr](/api/enum-Instr), [Mode](/api/enum-Mode), [InstrInfo](/api/moira-InstrInfo) | Description of instructions. |
| [M68kException](/api/enum-M68kException) | The exceptions of the 68k family. |

## Conventions

| Pattern | Meaning |
|:--------|:--------|
| `getX()` / `setX(...)` | Read and change a register or a setting. |
| `xxxAt(addr)` | Variant of a function that identifies an object by its address instead of its index (guards). |
| `willXxx` / `didXxx` | Delegate that is called before or after an event. |
