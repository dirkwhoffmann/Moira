# -----------------------------------------------------------------------------
# This file is part of Moira - A Motorola 68k emulator
#
# Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
# Published under the terms of the MIT License
# -----------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

# The example program of the Musashi emulator, running on Moira's Musashi
# adapter. Apart from this file, all files are taken unchanged from Musashi
# (https://github.com/kstenerud/Musashi/tree/master/example).

if(WIN32)
    set(OSD_SRC osd_dos.c)
else()
    set(OSD_SRC osd_linux.c)
endif()

# Executable
add_executable(sim sim.c ${OSD_SRC})
target_include_directories(sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sim PRIVATE moira_musashi)
