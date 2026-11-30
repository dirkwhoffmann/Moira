# Musashi Adapter

This folder contains an adapter that implements the C API of the [Musashi](https://github.com/kstenerud/Musashi) emulator on top of Moira. Applications written for Musashi can switch to Moira without changing their code.

The adapter contains no Musashi emulation code. Moira does not depend on it.

| File | Purpose |
|:-----|:--------|
| `m68k.h` | The public header of Musashi, taken unchanged, so that existing applications compile as they are |
| `MusashiAdapter.cpp` | The implementation of the Musashi API, forwarding to Moira |
| `CMakeLists.txt` | Builds the library `moira_musashi` |

See [Replacing Musashi](https://dirkwhoffmann.github.io/Moira/guides/howto/HowToReplaceMusashi) in the manual for details. `Examples/MusashiSim` contains Musashi's example program running on the adapter.
