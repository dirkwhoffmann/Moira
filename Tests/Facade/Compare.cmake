# -----------------------------------------------------------------------------
# This file is part of Moira - A Motorola 68k emulator
#
# Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
# Published under the terms of the MIT License
# -----------------------------------------------------------------------------

# Runs the callback test with Musashi (REF) and the facade (DUT) and compares
# the logs. Usage: cmake -DREF=<executable> -DDUT=<executable> -P Compare.cmake

execute_process(COMMAND ${REF} OUTPUT_VARIABLE refLog RESULT_VARIABLE refResult)
execute_process(COMMAND ${DUT} OUTPUT_VARIABLE dutLog RESULT_VARIABLE dutResult)

if(NOT refResult EQUAL 0 OR NOT dutResult EQUAL 0)
    message(FATAL_ERROR "The test program failed (Musashi: ${refResult}, facade: ${dutResult})")
endif()

if(NOT refLog STREQUAL dutLog)

    # Report the first line that differs
    string(REPLACE "\n" ";" refLines "${refLog}")
    string(REPLACE "\n" ";" dutLines "${dutLog}")
    list(LENGTH refLines refCount)
    list(LENGTH dutLines dutCount)

    set(line 0)
    while(line LESS refCount AND line LESS dutCount)
        list(GET refLines ${line} refLine)
        list(GET dutLines ${line} dutLine)
        if(NOT refLine STREQUAL dutLine)
            break()
        endif()
        math(EXPR line "${line} + 1")
    endwhile()

    math(EXPR lineNr "${line} + 1")
    if(line EQUAL refCount OR line EQUAL dutCount)
        message(FATAL_ERROR "The logs differ in length (Musashi: ${refCount} lines, facade: ${dutCount} lines)")
    endif()
    message(FATAL_ERROR "The logs differ in line ${lineNr}\n  Musashi: ${refLine}\n   Facade: ${dutLine}")
endif()

message(STATUS "The logs are identical")
