//
//  Copyright (C) 2026  Christos Gentsos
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

#ifndef _MIR_PERSIST_H
#define _MIR_PERSIST_H

#include "prim.h"
#include "svsim/svsim-plan.h"

#include <stdbool.h>
#include <stdint.h>

#define NVC_MIR_PERSIST_ABI 7

enum {
   MIR_FP_ISLAND_SPEC   = (1u << 0),
   MIR_FP_DEBUG_STMTS   = (1u << 1),
   MIR_FP_ISLAND_FAST   = (1u << 2),
   MIR_FP_NO_COLLAPSE   = (1u << 3),
   MIR_FP_DUMP_ISLANDS  = (1u << 4),
   MIR_FP_SV_AUTO_KEPT  = (1u << 5),
   MIR_FP_HAS_COVER     = (1u << 6),
   MIR_FP_ACCESS_FULL   = (1u << 7),
   MIR_FP_ACCESS_SPECS  = (1u << 8),
   MIR_FP_SVSIM_2S      = (1u << 9),
   MIR_FP_SVSIM_STATS   = (1u << 10),
   MIR_FP_SVSIM_STRICT  = (1u << 11),
   MIR_FP_LOWER_VERBOSE = (1u << 12),
   MIR_FP_2STATE_TIME0  = (1u << 13),
   MIR_FP_NO_LEAF_DESC  = (1u << 14),
};

typedef struct {
   uint32_t svsim_abi;
   uint32_t rtl_islands;
   uint32_t sv_engine;
   uint32_t vhdl_engine;
   uint32_t two_state;
   uint32_t sim_threads_gt1;
   uint32_t opt_flags;
   int64_t  design_precision;
   int32_t  svsim_merge;
   int32_t  svsim_census;
   int32_t  svsim_trace;
   uint8_t  build_id_sha256[32];
   uint8_t  env_strings_sha256[32];
} mir_persist_fp_t;

// Env kill-switch (NVC_ELAB_MIR=0 disables reading and writing .elab.mir)
bool mir_persist_enabled(void);

// Collect the active lowering/visibility fingerprint
void mir_persist_fp_collect(mir_persist_fp_t *fp, uint8_t digest[32],
                            tree_t top, cover_data_t *cover, bool elab_default);

// Save captured svsim_plan kernel records and fingerprint onto an elaborated
// MIR context (used both for -e -r in-memory reuse and mir_persist_write)
void mir_persist_attach_elab_meta(mir_context_t *mc,
                                  const svsim_plan_kernel_rec_t *recs,
                                  unsigned nrecs, const mir_persist_fp_t *fp,
                                  const uint8_t fp_digest[32]);

// True if mc carries attached elaboration metadata (i.e. post-sv_auto Verilog
// lowering ran during elab)
bool mir_persist_has_elab_meta(mir_context_t *mc);

// Check whether an in-memory elaborated MIR context matches the active -r
// options and visibility
bool mir_persist_fp_matches_context(mir_context_t *mc, tree_t top,
                                    cover_data_t *cover);

// Replay saved svsim_plan_set_kernel records from an in-memory MIR context
void mir_replay_svsim_plan(mir_context_t *mc, svsim_plan_t *plan);

// Persist all lowered MIR units, shapes, deferred descriptors, svsim_plan
// kernel records, and vlog lowering side tables to <WORK>.<TOP>.elab.mir.
// Returns true on success (false if ineligible, disabled, or non-persistent
// object encountered — caller continues cleanly).
bool mir_persist_write(lib_t work, tree_t top, mir_context_t *mc);
bool mir_persist_write_release(lib_t work, tree_t top, mir_context_t *mc);

// Remove any stale <WORK>.<TOP>.elab.mir companion file
void mir_persist_unlink(lib_t work, tree_t top);

// Low-level write/load helpers taking an explicit file path (for unit tests)
bool mir_persist_write_file(const char *path, tree_t top, mir_context_t *mc,
                            const mir_persist_fp_t *fp,
                            const uint8_t fp_digest[32]);
bool mir_persist_load_file(const char *path, mir_context_t *mc, tree_t top,
                           const mir_persist_fp_t *expect_fp,
                           const uint8_t expect_digest[32],
                           bool check_fp, bool check_checksum);

// Try loading <WORK>.<TOP>.elab.mir at -r (`reheat`).  Returns true if all
// validation checks passed and MIR + svsim_plan + vlog state were loaded.
bool mir_persist_try_load(lib_t work, tree_t top, mir_context_t *mc,
                          cover_data_t *cover);

// Reopen a freshly persisted <WORK>.<TOP>.elab.mir into a released MIR
// context so deferred precompile can materialize only hinted hot units.
bool mir_persist_open(lib_t work, tree_t top, mir_context_t *mc);

// The lowering of a run whose options differ from the elaboration (--wave
// with the static engine, NVC_2STATE, --load, --access, ...) is kept next
// to <WORK>.<TOP>.elab.mir as <WORK>.<TOP>.elab.mir.v<hash> so that the
// next run with the same options loads it instead of lowering the design
// again.  A few such files are kept for each design; they are removed when
// the design is elaborated again.

typedef enum {
   MIR_PROBE_NONE,       // Nothing was kept by the elaboration
   MIR_PROBE_USABLE,     // Its lowering or a variant fits this run
   MIR_PROBE_MISMATCH,   // Its lowering does not fit: make a variant
   MIR_PROBE_DISABLED,   // Likewise, but variants are turned off
} mir_probe_t;

// What a run finds for its options before it loads anything; WHY says
// what differs from the elaboration
mir_probe_t mir_persist_probe(lib_t work, tree_t top, cover_data_t *cover,
                              text_buf_t *why);

// Write the MIR context lowered for this run (reheat_lower_run_variant) as
// the variant of its options
bool mir_persist_write_variant(lib_t work, tree_t top, mir_context_t *mc);

// Diagnostic stats on persisted/lazy MIR (used by tests)
typedef struct {
   bool     loaded;
   bool     variant;
   unsigned total_units;
   unsigned eager_units;
   unsigned lazy_stubs;
   unsigned lazy_materialized;
   unsigned recovered_units;
} mir_persist_stats_t;

void mir_persist_get_stats(mir_context_t *mc, mir_persist_stats_t *out);

// Evict a lazily materialized persisted unit back to its on-disk stub so
// cold units do not accumulate in RAM; returns true if evicted.
bool mir_persist_evict_unit(mir_context_t *mc, ident_t name);

#endif  // _MIR_PERSIST_H
