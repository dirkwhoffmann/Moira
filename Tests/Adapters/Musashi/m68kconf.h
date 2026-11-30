// -----------------------------------------------------------------------------
// This file is part of Moira - A Motorola 68k emulator
//
// Copyright (C) Dirk W. Hoffmann. www.dirkwhoffmann.de
// Published under the terms of the MIT License
// -----------------------------------------------------------------------------

/* Musashi configuration of the callback test
 *
 * Musashi and the adapter are compiled with this file (via MUSASHI_CNF). All
 * callbacks are enabled and registered at runtime. The file defines the
 * option values with both names: OPT_... (used by the Musashi copy in
 * ThirdParty) and M68K_OPT_... (used by the current Musashi API).
 */

#ifndef M68KCONF__HEADER
#define M68KCONF__HEADER

#define OPT_OFF                     0
#define OPT_ON                      1
#define OPT_SPECIFY_HANDLER         2

#define M68K_OPT_OFF                OPT_OFF
#define M68K_OPT_ON                 OPT_ON
#define M68K_OPT_SPECIFY_HANDLER    OPT_SPECIFY_HANDLER

#define M68K_COMPILE_FOR_MAME       OPT_OFF

#define M68K_EMULATE_010            OPT_ON
#define M68K_EMULATE_EC020          OPT_ON
#define M68K_EMULATE_020            OPT_ON
#define M68K_EMULATE_030            OPT_ON
#define M68K_EMULATE_040            OPT_ON

#define M68K_SEPARATE_READS         OPT_OFF
#define M68K_SIMULATE_PD_WRITES     OPT_OFF

#define M68K_EMULATE_INT_ACK        OPT_ON
#define M68K_EMULATE_BKPT_ACK       OPT_ON
#define M68K_EMULATE_TRACE          OPT_ON
#define M68K_EMULATE_RESET          OPT_ON
#define M68K_CMPILD_HAS_CALLBACK    OPT_ON
#define M68K_RTE_HAS_CALLBACK       OPT_ON
#define M68K_TAS_HAS_CALLBACK       OPT_ON
#define M68K_ILLG_HAS_CALLBACK      OPT_ON
#define M68K_TRAP_HAS_CALLBACK      OPT_ON
#define M68K_EMULATE_FC             OPT_ON
#define M68K_MONITOR_PC             OPT_ON
#define M68K_INSTRUCTION_HOOK       OPT_ON

#define M68K_EMULATE_PREFETCH       OPT_OFF
#define M68K_EMULATE_ADDRESS_ERROR  OPT_OFF

#define M68K_LOG_ENABLE             OPT_OFF
#define M68K_LOG_1010_1111          OPT_OFF
#define M68K_LOG_TRAP               OPT_OFF
#define M68K_LOG_FILEHANDLE         stdout

#define M68K_EMULATE_PMMU           OPT_ON
#define M68K_USE_64_BIT             OPT_ON

#endif
