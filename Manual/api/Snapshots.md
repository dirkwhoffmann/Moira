# Snapshots

Moira saves and restores its configuration and its state without an external serialization framework. The functions are members of [moira::Moira](/api/moira-Moira). The archives that store the data are declared in `MoiraSerialization.h`. For a walk-through, see [Saving and Restoring Snapshots](/guides/howto/HowToSaveSnapshots).

## Functions

| Function | Purpose |
|:---------|:--------|
| `template <class A> void serialize(A &ar)` | Passes the configuration and the state to an archive. |
| `void copyState(const Moira &other)` | Copies the configuration and the state of another instance. |
| `u64 checksum() const` | Computes a 64-bit checksum of the configuration and the state. |
| `void clearState()` | Restores the power-up state. |

- `serialize(ar)`

  Passes all items of a snapshot to the archive `ar`. The same function writes, reads and inspects snapshots. The archive decides what happens to the values (see [Archives](#archives)). When a snapshot is read, a changed configuration is applied before the state is restored. Derived data, such as the jump tables, the models of the MMU and the FPU and the state of the caches, is updated automatically.

  Throws a `SnapshotError` if the snapshot was created with a different version of Moira or contains an invalid configuration. Archives may throw exceptions of their own. `ByteReader` throws a `SnapshotError` if the data ends prematurely.

- `copyState(other)`

  Copies the items passed by `serialize()` from `other`. Both instances then behave identically, provided that they see the same memory. This is the basis for cloning a CPU, e.g. to implement a run-ahead feature. Internally, the function writes `other` to a `ByteWriter` and reads it back with a `ByteReader`.

- `checksum()`

  Computes a 64-bit FNV-1a checksum of the items passed by `serialize()` with a `Checksummer`. Two instances with the same checksum are in the same state. The checksum is meant for comparing instances at runtime. Don't store it, because it changes when the snapshot format changes.

- `clearState()`

  Gives all state items their initial values. This includes the clock, which is set to 0. The configuration and the debugger are kept. A subsequent `reset()` runs the reset sequence, so that a used CPU behaves exactly like a new one.

## Contents of a Snapshot

`serialize()` passes the following items in this order:

| Item | Values | Description |
|:-----|:-------|:------------|
| Version | 4 × `i32` | `Version::major`, `Version::minor`, `Version::patch`, `Version::beta` |
| Configuration | 3 × `u8` | The CPU model, the disassembler model and the coprocessor model |
| State | | The clock, the registers, the prefetch queue, the cycle budget, the interrupt and function code state, the internal state flags, the restart information of faulted instructions (68020 and later), a pending data cycle (68030), the contents of the caches, the MMU and the FPU |

The following items are not part of a snapshot. They belong to the session and keep their current values when a snapshot is restored:

- The debugger: breakpoints, watchpoints, catchpoints, software traps, the instruction log and the corresponding state flags.
- The disassembler styles (`setDasmStyle()`, `setDataStyle()`). The disassembler model is part of the configuration.
- The memory of your system and all other components outside of the CPU. Your application saves them separately.

A snapshot can only be restored by the Moira version that created it. Moira doesn't convert snapshots of other versions.

## Archives

An archive is any class that provides

```c++
A &operator<<(T &value);
```

for the types `bool`, `u8`, `u16`, `u32`, `u64`, `i8`, `i16`, `i32` and `i64`. The operator receives a reference to each value:

| Kind | Behavior |
|:-----|:---------|
| Writing archive | Stores the value. |
| Reading archive | Overwrites the value. |
| Inspecting archive | Only looks at the value, e.g. to compute a checksum or to count the bytes. |

Moira converts all other types (enumerations, arrays, structures) into these types itself. Applications with a serialization framework of their own can pass their archives to `serialize()` directly. vAmiga, for example, passes the workers of its snapshot framework.

`MoiraSerialization.h` provides three archives:

| Class | Purpose |
|:------|:--------|
| [ByteWriter](/api/moira-ByteWriter) | Writes the values into a byte buffer. `data()` returns the buffer, `size()` its size. |
| [ByteReader](/api/moira-ByteReader) | Reads the values from a byte buffer, given as a pointer and a size or as a `std::vector<u8>`. `consumed()` returns the number of bytes read so far. Throws a `SnapshotError` if the buffer contains fewer bytes than requested. |
| [Checksummer](/api/moira-Checksummer) | Computes a 64-bit FNV-1a checksum of the values. `checksum()` returns the result. |

`ByteWriter` and `ByteReader` store each value in big-endian byte order, using as many bytes as the type has (one byte for a `bool`). A snapshot is therefore independent of the host and can be exchanged between machines. Its size doesn't depend on the CPU model, so all snapshots of a Moira version have the same size.

## Errors

| Class | Thrown... |
|:------|:----------|
| [SnapshotError](/api/moira-SnapshotError) | ...by `serialize()` if the snapshot was created with a different version of Moira or contains an invalid configuration, and by `ByteReader` if the data ends prematurely. |

`SnapshotError` is derived from `std::runtime_error`. `what()` describes the problem, e.g. the version that created the snapshot and the version that was expected. A version mismatch and an invalid configuration are detected before the CPU is modified. If the data ends prematurely, the CPU state may be incomplete. Restore another snapshot or call `clearState()` and `reset()` before you continue.

## Example

```c++
// Save
ByteWriter writer;
cpu.serialize(writer);
saveToFile(writer.data());

// Restore
try {

    auto data = loadFromFile();
    ByteReader reader(data);
    cpu.serialize(reader);

} catch (const SnapshotError &error) {

    printf("Cannot restore the snapshot: %s\n", error.what());
}
```
