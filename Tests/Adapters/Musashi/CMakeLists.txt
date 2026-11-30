# -----------------------------------------------------------------------------
# This file is part of Moira - A Motorola 68k emulator
#
# Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
# Published under the terms of the MIT License
# -----------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

# Callback test of the Musashi adapter
#
# CallbackTest.c is linked against Musashi (callbacksmusashi) and against the
# adapter (callbacksmoira). Both are configured with m68kconf.h in this
# directory. The test compares the logs of both executables.

set(MUSASHI_DIR ${CMAKE_SOURCE_DIR}/Tests/ThirdParty/Musashi)
set(MUSASHI_CONF ${CMAKE_CURRENT_SOURCE_DIR}/m68kconf.h)

# Musashi, configured for the test
add_library(musashicallbacks STATIC
    ${MUSASHI_DIR}/m68kcpu.c
    ${MUSASHI_DIR}/m68kdasm.c
    ${MUSASHI_DIR}/m68kops.c
    ${MUSASHI_DIR}/musashi_softfloat/musashi_softfloat.c)
target_include_directories(musashicallbacks PUBLIC ${MUSASHI_DIR})
target_compile_definitions(musashicallbacks PUBLIC MUSASHI_CNF="${MUSASHI_CONF}")
if(NOT MSVC)
    target_link_libraries(musashicallbacks PUBLIC m)
endif()

# The test program running on Musashi
add_executable(callbacksmusashi CallbackTest.c)
target_link_libraries(callbacksmusashi PRIVATE musashicallbacks)

# The test program running on the adapter
add_executable(callbacksmoira CallbackTest.c)
target_compile_definitions(callbacksmoira PRIVATE MUSASHI_CNF="${MUSASHI_CONF}")
target_link_libraries(callbacksmoira PRIVATE moira_musashi)

# Test
add_test(NAME MusashiCallbacks COMMAND ${CMAKE_COMMAND}
    -DREF=$<TARGET_FILE:callbacksmusashi>
    -DDUT=$<TARGET_FILE:callbacksmoira>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/Compare.cmake)
set_tests_properties(MusashiCallbacks PROPERTIES LABELS "adapter")
