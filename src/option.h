//
//  Copyright (C) 2022-2025  Nick Gasson
//
//  This program is free software: you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//

#ifndef _OPTION_H
#define _OPTION_H

#include "prim.h"

#include <stdbool.h>

typedef enum {
   OPT_RT_STATS,
   OPT_PLI_TRACE,
   OPT_DUMP_LLVM,
   OPT_OPTIMISE,
   OPT_BOOTSTRAP,
   OPT_STOP_DELTA,
   OPT_UNIT_TEST,
   OPT_MAKE_DEPS_ONLY,
   OPT_LOWER_VERBOSE,
   OPT_IGNORE_TIME,
   OPT_VERBOSE,
   OPT_RT_TRACE,
   OPT_MISSING_BODY,
   OPT_IEEE_WARNINGS,
   OPT_IEEE_WARN_LIMIT,
   OPT_ARENA_SIZE,
   OPT_DUMP_ARRAYS,
   OPT_GC_VERBOSE,
   OPT_EVAL_VERBOSE,
   OPT_ELAB_VERBOSE,
   OPT_HEAP_SIZE,
   OPT_OBJECT_VERBOSE,
   OPT_GC_STRESS,
   OPT_RELAXED,
   OPT_JIT_VERBOSE,
   OPT_JIT_LOG,
   OPT_NO_SAVE,
   OPT_LLVM_VERBOSE,
   OPT_JIT_THRESHOLD,
   OPT_JIT_REOPT_THRESHOLD,
   OPT_JIT_HOST_CPU,
   OPT_JIT_BEHAV_OPT,
   OPT_JIT_BEHAV_REOPT,
   OPT_ASM_VERBOSE,
   OPT_JIT_ASYNC,
   OPT_JIT_WORKERS,
   OPT_PERF_MAP,
   OPT_LIB_VERBOSE,
   OPT_PSL_VERBOSE,
   OPT_PSL_COMMENTS,
   OPT_NO_COLLAPSE,
   OPT_COVER_VERBOSE,
   OPT_COVER_TIMESTAMP,
   OPT_COVER_VERSION,
   OPT_DRIVER_VERBOSE,
   OPT_JIT_INTRINSICS,
   OPT_VECTOR_INTRINSICS,
   OPT_SHUFFLE_PROCS,
   OPT_PLI_DEBUG,
   OPT_SERVER_PORT,
   OPT_STDERR_LEVEL,
   OPT_CHECK_SYNTHESIS,
   OPT_MISSING_WAIT,
   OPT_LAYOUT_VERBOSE,
   OPT_SINGLE_UNIT,
   OPT_PRESERVE_CASE,
   OPT_GVN_VERBOSE,
   OPT_DCE_VERBOSE,
   OPT_CFG_VERBOSE,
   OPT_RANDOM_SEED,
   OPT_RANDOM_SEED_GIVEN,
   OPT_ELAB_STATS,
   OPT_DEBUG_STMTS,
   OPT_RELATIVE_PATH,
   OPT_RA_VERBOSE,
   OPT_EXCL_VERBOSE,
   OPT_LOWER_MIR,
   OPT_BLACK_BOX,
   OPT_BLACK_BOX_LIBS,
   OPT_LINT,
   OPT_JIT_CACHE,
   OPT_JIT_CACHE_DIR,
   OPT_JIT_CACHE_LIMIT,
   OPT_RTL_ISLANDS,
   OPT_ISLAND_FAST,
   OPT_DUMP_ISLANDS,
   OPT_TWO_STATE,
   OPT_ISLAND_SPEC,
   OPT_SIM_THREADS,
   OPT_REPORT_ORDER,
   OPT_SV_ENGINE,
   OPT_VHDL_ENGINE,
   OPT_LOWER_THREADS,
   OPT_TWO_STATE_TIME0,
   OPT_NO_SPECIFY,
   OPT_NO_TIMING_CHECKS,
   OPT_STRICT_TIMING_CHECKS,
   OPT_DELAY_SELECT,
   OPT_SDF_CLI,
   OPT_DUMP_ARRAYS_BITS,
   OPT_SPARSE_THRESHOLD,
   OPT_FORMAL_LV_SLOTS,
   OPT_FAST_COMPILE,
   OPT_JIT_TIER2,

   OPT_LAST_NAME
} opt_name_t;

typedef enum {
   JIT_TIER2_OFF  = 0,
   JIT_TIER2_AUTO = 1,
   JIT_TIER2_ON   = 2,
} jit_tier2_mode_t;

typedef enum {
   RTL_ISLANDS_OFF = 0,
   RTL_ISLANDS_MODULE = 1,
   RTL_ISLANDS_HIER = 2,
} rtl_islands_mode_t;

// Library meta value of rtl_islands for --rtl-islands=hier with
// --sv-engine=fast: the spare value of the two-bit field, so the library
// format does not change.  Never a value of OPT_RTL_ISLANDS.
#define RTL_ISLANDS_META_SVSIM 3

typedef enum {
   SV_ENGINE_ISLANDS = 0,
   SV_ENGINE_FAST = 1,
   SV_ENGINE_AUTO = 2,      // svsim or islands per Verilog subtree
   SV_ENGINE_CORE = 3,      // flat word-level 4-state core engine
} sv_engine_t;

typedef enum {
   VHDL_ENGINE_OFF     = 0,
   VHDL_ENGINE_ISLANDS = 1,
   VHDL_ENGINE_AUTO    = 2,   // core for >= 64 RTL processes, else islands
   VHDL_ENGINE_CORE    = 3,   // forced core engine (threshold = 1)
} vhdl_engine_t;

typedef enum {
   TWO_STATE_OFF = 0,
   TWO_STATE_ISLANDS = 1,
   TWO_STATE_ALL = 2,
} two_state_mode_t;

typedef enum {
   IEEE_WARNINGS_OFF,
   IEEE_WARNINGS_ON,
   IEEE_WARNINGS_OFF_AT_0
} ieee_warnings_t;

void opt_set_int(opt_name_t name, int val);
void opt_set_size(opt_name_t name, size_t val);
void opt_set_str(opt_name_t name, const char *val);
int opt_get_int(opt_name_t name);
int opt_verilog_seed(void);
size_t opt_get_size(opt_name_t name);
const char *opt_get_str(opt_name_t name);

// True if --black-box-missing applies to units of this library: it was given
// without a list of libraries or the list has the library in it
bool opt_black_box_allowed(const char *lib);
bool opt_get_verbose(opt_name_t name, const char *filter);

void set_default_options(void);

#endif  // _OPTION_H
