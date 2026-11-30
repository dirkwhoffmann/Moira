# Saving and Restoring Snapshots

Moira can save its configuration and its state and restore them later. This is the basis for snapshots, for cloning a CPU (e.g., to implement a run-ahead feature), and for comparing two CPUs by a checksum. Moira doesn't rely on an external serialization framework. All functions are part of the Moira class:

| Function | Purpose |
|:---------|:--------|
| `serialize(ar)` | Passes the configuration and the state to an archive. The archive decides whether the values are written, read or only inspected. |
| `copyState(other)` | Copies the configuration and the state of another instance. |
| `checksum()` | Computes a 64-bit checksum of the configuration and the state. |
| `clearState()` | Restores the power-up state. |

The [Snapshots](/api/Snapshots) page of the API reference describes the functions and archives in detail.

## Writing and Reading a Snapshot

`MoiraSerialization.h` provides two archives that store the values in a byte buffer:

```c++
// Save
ByteWriter writer;
cpu.serialize(writer);
saveToFile(writer.data());

// Restore
auto data = loadFromFile();
ByteReader reader(data);
cpu.serialize(reader);
```

The same function writes and reads, so the order of the items can never get out of sync. Values are stored in big-endian byte order, so snapshots can be exchanged between hosts.

The memory of your system is not part of the CPU state. Your application saves it separately.

## What a Snapshot Contains

`serialize()` passes the following items in this order:

1. The Moira version (`Version::major`, `minor`, `patch`, `beta`).
2. The configuration: the CPU model, the disassembler model and the coprocessor model.
3. The state: the clock, the registers, the prefetch queue, the timing state, the interrupt state, the restart information of faulted instructions, the contents of the caches, the MMU and the FPU.

When a snapshot is read, Moira applies a changed configuration before the state is restored. Derived data, such as the jump tables, the models of the MMU and the FPU or the state of the caches, is updated automatically.

A snapshot can only be restored by the Moira version that created it. If the versions differ, `serialize()` throws a `SnapshotError`. It also throws if the snapshot contains an invalid configuration, and `ByteReader` throws if the data ends prematurely.

The debugger (breakpoints, watchpoints, catchpoints, the instruction log) and the disassembler styles are not part of a snapshot. They belong to the session and keep their current values when a snapshot is restored.

## Using Your Own Archives

If your application has a serialization framework of its own, you can pass its archives to `serialize()` directly. An archive is any class that provides

```c++
A &operator<<(T &value);
```

for the types `bool`, `u8`, `u16`, `u32`, `u64`, `i8`, `i16`, `i32` and `i64`. A writing archive stores the value, a reading archive overwrites it, and an inspecting archive only looks at it. Moira converts all other types (enumerations, arrays, structures) into these types itself. vAmiga, for example, passes the workers of its own snapshot framework.

## Cloning a CPU

`copyState()` copies the configuration and the state of another instance:

```c++
CPU clone;
clone.copyState(cpu);
```

Both instances now behave identically, provided that they see the same memory. Internally, `copyState()` writes the other instance to a `ByteWriter` and reads it back with a `ByteReader`.

## Comparing CPUs

`checksum()` computes a 64-bit FNV-1a checksum of the items passed by `serialize()`. Two instances with the same checksum are in the same state. `Checksummer` is the archive behind it:

```c++
if (cpu1.checksum() != cpu2.checksum()) printf("The CPUs differ\n");
```

## Power-Up State

`clearState()` gives all state items their initial values, including the clock, which is set to 0. The configuration and the debugger are kept. A subsequent `reset()` then runs the reset sequence, so a used CPU behaves exactly like a new one:

```c++
cpu.clearState();
cpu.reset();
```

`reset()` alone emulates the RESET line and leaves items such as the clock untouched.
