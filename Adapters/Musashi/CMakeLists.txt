# -----------------------------------------------------------------------------
# This file is part of Moira - A Motorola 68k emulator
#
# Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
# Published under the terms of the MIT License
# -----------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

# Musashi adapter
#
# The library moira_musashi lets Moira replace the Musashi emulator. It
# consists of Moira, compiled with a fixed configuration, and the adapter
# MusashiAdapter.cpp, which implements the Musashi API (m68k.h). The adapter is
# compiled as part of each application that links the library, because it
# depends on the application's m68kconf.h. The directory containing that file
# must be on the application's include path.
#
# Usage:
#   add_executable(sim sim.c ...)
#   target_include_directories(sim PRIVATE <directory of m68kconf.h>)
#   target_link_libraries(sim PRIVATE moira_musashi)

get_target_property(MOIRA_DIR moira SOURCE_DIR)
get_target_property(MOIRA_SOURCES moira SOURCES)
get_target_property(MOIRA_OPTIONS moira INTERFACE_COMPILE_OPTIONS)
list(TRANSFORM MOIRA_SOURCES PREPEND "${MOIRA_DIR}/")

add_library(moira_musashi STATIC ${MOIRA_SOURCES})
target_include_directories(moira_musashi PUBLIC ${MOIRA_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(moira_musashi PUBLIC ${MOIRA_OPTIONS})
target_compile_definitions(moira_musashi PUBLIC

    # A namespace of its own lets the adapter coexist with other Moira builds
    MOIRA_NAMESPACE=moira_musashi

    # The adapter defines the interface functions (no virtual function calls)
    MOIRA_VIRTUAL_API=false

    # Adopt the timing of Musashi
    MOIRA_COMPATIBILITY=MUSASHI
    MOIRA_PRECISE_TIMING=false

    # Musashi can emulate address errors (M68K_EMULATE_ADDRESS_ERROR)
    MOIRA_EMULATE_ADDRESS_ERROR=true

    # Needed for the PC changed callback (M68K_MONITOR_PC)
    MOIRA_NOTIFY_PC=true

    # Instructions that call willExecute(): The defaults plus RTE and CMPI.L #<data>,Dn
    # (needed for the RTE and CMPILD callbacks)
    "MOIRA_WILL_EXECUTE=I==Instr::STOP||I==Instr::TAS||I==Instr::BKPT||I==Instr::RTE||(I==Instr::CMPI&&M==Mode::DN&&S==Long)"
)
target_sources(moira_musashi INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/MusashiAdapter.cpp)
