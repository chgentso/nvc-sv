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

#ifndef _SVCORE_CORE_MT_H
#define _SVCORE_CORE_MT_H

#include "prim.h"
#include "jit/jit.h"
#include "thread.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SVCORE_MT_MAX_THREADS        16u
#define SVCORE_MT_MAX_TASKS          64u   // Fits in a single uint64_t DAG mask
#define SVCORE_MT_ACT_BITS           5u    // Active thread count packed in epoch_seq (1..16)
#define SVCORE_MT_ACT_MASK           ((1u << SVCORE_MT_ACT_BITS) - 1u)
_Static_assert(SVCORE_MT_MAX_THREADS <= SVCORE_MT_ACT_MASK,
               "active_threads must fit in SVCORE_MT_ACT_BITS");
_Static_assert(SVCORE_MT_MAX_THREADS <= 32u,
               "parked_mask must fit in uint32_t");
#define SVCORE_MT_SPIN_NS            100000ULL // ~100 us busy-spin before futex park
#define SVCORE_MT_BARRIER_SPIN_ITERS 2048u     // ~40-80 us spin before sched_yield inside an epoch
#define SVCORE_MT_STEAL_GRACE_ITERS  24u       // Brief owner-tile affinity grace before steal
#define SVCORE_MT_WARMUP_EPOCHS      64u       // ST warmup epochs before lazy probe/create
#define SVCORE_MT_PROBE_SAMPLES      64u       // Median probe window (ST and MT)
#define SVCORE_MT_MIN_NBA_NS         16000     // Adaptive ST bypass threshold (16 us)

// Lightweight per-region lazy creation & ST-probe state (avoids building the
// MT schedule or spawning workers on short/tiny regions).
typedef struct {
   uint64_t st_epochs;
   uint64_t ewma_nba_ns;
   uint32_t probe_ns[SVCORE_MT_PROBE_SAMPLES];
   uint32_t st_samples;
   uint32_t invalid_epochs;
   uint8_t  eligible;
   uint8_t  tried;
   uint8_t  force;
   uint8_t  bypassed;
} svcore_mt_lazy_t;

typedef struct _core_rt_region core_rt_region_t;
typedef struct _rt_svcore_mgr  rt_svcore_mgr_t;
typedef struct _svcore_mt_pool svcore_mt_pool_t;

// Immutable static macro-task descriptor (built once at region init)
typedef struct {
   uint16_t  id;               // 0 .. n_tasks - 1 (topological order)
   uint16_t  owner_tile;       // 0 .. n_tiles - 1 (L2 cache affinity owner)
   uint32_t  step_off;         // Slice in mt_reg->task_steps[]
   uint32_t  step_cnt;         // Steps in ascending si order
   uint32_t  todo_words;       // (step_cnt + 63) / 64
   uint16_t  static_indeg;     // Number of predecessor mtasks in condensed DAG
   uint16_t  succ_cnt;         // Number of successor mtasks
   uint64_t  succ_mask;        // Bitmask of successor mtasks (v > id)
   uint32_t  est_irs;          // Sum of est_irs across member steps
   uint32_t  slab_off;         // Offset into task_todo_slab when todo_words > 7
   uint16_t  succ_ids[SVCORE_MT_MAX_TASKS];
} svcore_mt_task_t;

// Mutable per-macro-task runtime state: ONE 64-byte cache line per mtask
typedef struct __attribute__((aligned(64))) {
   uint32_t  pending_preds;    // Atomic countdown from static_indeg -> 0
   uint32_t  dirty_any;        // Atomic flag: != 0 if any step in mtask is dirty
   uint64_t  local_todo[7];    // Up to 448 steps inline; else slab[slab_off..]
} svcore_mt_task_rt_t;

_Static_assert(sizeof(svcore_mt_task_rt_t) == 64, "1 cache line per mtask rt");

// Registered Affinity Tile (1 per worker thread: 0 .. n_tiles - 1)
typedef struct {
   uint32_t *ff_banks;           // Owned FF bank IDs (sorted ascending)
   uint32_t  n_ff_banks;
   uint32_t *root_presample_ffs; // Subset of owned FFs eligible for presample
   uint32_t  n_root_presample_ffs;
   uint64_t *ff_bank_mask;       // [ff_mask_words] bitmask of owned FF banks
   uint64_t *presample_mask;     // [ff_mask_words] bitmask of owned presample FFs
   uint64_t  affinity_mask;      // Bitmask of all mtasks owned by this tile
   uint64_t  root_mtask_mask;    // Owned mtasks with static_indeg == 0
} svcore_mt_tile_t;

// Per-worker thread-local execution state (64B-aligned, zero false sharing)
typedef struct __attribute__((aligned(64))) {
   svcore_mt_pool_t       *pool;
   nvc_thread_t           *thread;
   tlab_t                 *tlab;
   jit_scalar_t            batch_args[8];
   uint32_t                tid;            // 0 = main sim thread, 1..T-1 = workers
   uint32_t                pad0;

   // Per-epoch private accumulators (reduced by tid 0 after epoch completes)
   uint64_t                mw_dirty_acc;
   uint64_t               *ff_dirty_acc;     // [ff_mw_cap] lock-free private dirty FF mask
   uint64_t               *ran_steps_acc;    // [smw_cap]
   uint64_t               *back_todo_acc;    // [smw_cap]
   uint64_t               *presampled_acc;   // [ff_mw_cap]
   uint32_t                smw_cap;
   uint32_t                ff_mw_cap;

   uint64_t               *wdirty_bmap;      // Private wave-dirty bitmap
   uint32_t               *wdirty_list;      // Private wave-dirty slot list
   uint32_t                wdirty_nsw_cap;
   uint32_t                pad1;

   uint32_t               *changed_ff_hits;  // Changed output-feeding FF banks
   uint32_t                n_changed_ff_hits;
   uint32_t                changed_ff_cap;

   uint32_t               *astar_step_hits;  // Steps hitting unfired astars
   uint32_t                n_astar_step_hits;
   uint32_t                astar_step_cap;

   uint32_t               *astar_ff_hits;    // FF banks hitting unfired astars
   uint32_t                n_astar_ff_hits;
   uint32_t                astar_ff_cap;

   bool                    any_state_changed;
   bool                    any_step_changed;
   bool                    out_pub_dirty;
   bool                    deriv_clk_ff_chg;
   bool                    deriv_arst_ff_chg;
   bool                    deriv_clk_step_chg;
   bool                    deriv_arst_step_chg;
   bool                    hit_back_edge;

   // Stats counters (flushed once per epoch)
   uint64_t                st_comb_2s, st_comb_4s, st_comb_bails, st_comb_ran;
   uint64_t                st_latch_2s, st_latch_4s, st_latch_bails;
   uint64_t                st_ff_2s, st_ff_4s, st_ff_bails, st_ff_unchg;
   uint64_t                st_steals;
} svcore_mt_worker_t;

// Per-region 2-level schedule & lookahead state
typedef struct _svcore_mt_reg {
   core_rt_region_t    *reg;
   uint32_t             n_tiles;
   uint32_t             n_tasks;
   uint32_t             n_steps;
   uint32_t             n_ff_banks;
   uint32_t             smw;
   uint32_t             ff_mask_words;

   svcore_mt_tile_t    *tiles;             // [n_tiles]
   svcore_mt_task_t    *tasks;             // [n_tasks]
   svcore_mt_task_rt_t *task_rt;           // [n_tasks], 64B-aligned
   uint64_t            *task_todo_slab;    // Overflow words when todo_words > 7
   uint32_t            *task_steps;        // Flattened step IDs per mtask
   uint16_t            *step_to_task;      // [n_steps] -> mtask id
   uint32_t            *step_local_idx;    // [n_steps] -> index within mtask
   uint16_t            *ff_to_tile;        // [n_ff_banks] -> tile id
   uint8_t             *step_prev_x;       // [n_steps] cached X-state
   uint8_t             *ff_prev_x;         // [n_ff_banks] cached X-state
   uint64_t             all_root_mask;     // Bitmask of all static_indeg == 0 mtasks

   // Exact 1-cycle lookahead pre-sample tracking
   bool                 presample_elig_init;
   bool                 presample_enabled;
   bool                 presample_checked;
   bool                 has_presampled;
   uint64_t            *pending_ff_mask;   // [ff_mask_words]: pending FFs this epoch
   uint64_t            *presampled_ff;     // [ff_mask_words]: next_a/b valid
   uint8_t             *presample_4s;      // [n_ff_banks]
   uint8_t             *presample_has_x;   // [n_ff_banks]
   uint8_t             *ff_presample_elig; // [n_ff_banks]

   // Adaptive ST-vs-MT runtime self-calibration guard
   // cal_phase: 0 = ST warmup (0..31), 1 = timed ST probe (32..95),
   //            2 = timed MT probe (96..159), 3 = calibrated
   uint64_t             ewma_nba_ns;
   uint64_t             st_probe_ns;
   uint64_t             mt_probe_ns;
   uint32_t             probe_ns[SVCORE_MT_PROBE_SAMPLES];
   uint64_t             epoch_count;
   uint64_t             mt_epochs;
   uint64_t             presample_hits;
   uint64_t             presample_misses;
   uint64_t             total_steals;
   uint32_t             build_us;
   uint32_t             cal_samples;
   uint8_t              cal_phase;
   bool                 mt_bypass;         // Auto-true if ST beats MT or < min_ns
   bool                 ewma_calibrated;
} svcore_mt_reg_t;

typedef enum {
   SVCORE_EPOCH_NONE = 0,
   SVCORE_EPOCH_ACTIVE_SAMPLE,    // Parallel sample when presample miss >= 16 banks
   SVCORE_EPOCH_NBA_FUSED,        // FF commit + 300ns sync + MTask DAG + hot FF presample
   SVCORE_EPOCH_COMB_ONLY,        // Pure combinational settle
} svcore_epoch_kind_t;

// Process-wide svcore spin-futex worker pool (shared across regions in mgr)
struct _svcore_mt_pool {
   rt_svcore_mgr_t     *mgr;
   jit_t               *jit;
   uint32_t             nthreads;          // Total threads T (tid 0 + T-1 workers)
   uint32_t             nworkers;          // T - 1 background threads
   svcore_mt_worker_t  *workers;           // [nthreads], 64B-aligned

   // Active sample worklist (for SVCORE_EPOCH_ACTIVE_SAMPLE)
   const uint32_t      *sample_banks;
   uint32_t             n_sample_banks;

   // Cache-line isolated hot synchronization words
   __attribute__((aligned(64))) uint32_t epoch_seq;     // Monotonic wakeup seq
   uint32_t                              parked_mask;   // Atomic sleeping worker bitmask
   uint32_t                              stop;          // Atomic shutdown flag
   uint32_t                              active_threads; // Participating threads this epoch
   svcore_epoch_kind_t                   epoch_kind;
   svcore_mt_reg_t                      *active_mt_reg;
   bool                                  epoch_f4;
   bool                                  epoch_wdirty;
   bool                                  epoch_do_presample;

   __attribute__((aligned(64))) uint32_t phase1_rem;    // Atomic FF-commit barrier
   uint32_t                              phase1_go;     // Atomic sense release

   __attribute__((aligned(64))) uint32_t phase2_rem;    // Atomic DAG-done barrier
   uint32_t                              phase2_go;     // Atomic sense release

   __attribute__((aligned(64))) uint64_t ready_mask;    // Atomic 64-bit ready mtask bitmask

   __attribute__((aligned(64))) uint32_t tasks_rem;     // Unresolved mtasks
   uint32_t                              workers_done;  // Epoch completion
   uint32_t                              sample_next;   // Atomic index for ACTIVE_SAMPLE
};

// Graph description passed from core-rt.c to build svcore_mt_reg_t
typedef struct {
   uint32_t        n_steps;
   uint32_t        n_ff_banks;
   uint32_t        smw;
   uint32_t        ff_mask_words;
   const uint32_t *step_irs;          // [n_steps] estimated work weight
   const uint32_t *ff_nwords;         // [n_ff_banks]
   const uint32_t *ff_clk_dom;        // [n_ff_banks]
   const uint8_t  *ff_presample_elig; // [n_ff_banks] 1 if primary root-clk eligible
   bool            presample_enabled;
   // Forward step->step edges (CSR, excluding backward latch edges)
   const uint32_t *step_succ_off;     // [n_steps + 1]
   const uint32_t *step_succ_pool;
   // FF bank -> fanout step edges (CSR)
   const uint32_t *ff_step_off;       // [n_ff_banks + 1]
   const uint32_t *ff_step_pool;
   // Step -> consumer FF bank edges (CSR)
   const uint32_t *step_ff_off;       // [n_steps + 1]
   const uint32_t *step_ff_pool;
} svcore_mt_graph_in_t;

// Pool lifecycle
svcore_mt_pool_t *svcore_mt_pool_new(rt_svcore_mgr_t *mgr, jit_t *jit,
                                     uint32_t nthreads);
void svcore_mt_pool_free(svcore_mt_pool_t *pool);

// Shared tile-cap formula so lazy pool sizing matches svcore_mt_reg_build()
static inline uint32_t svcore_mt_tile_count(uint32_t nthreads,
                                            uint32_t n_steps,
                                            uint32_t n_ff_banks)
{
   if (nthreads <= 1u || (n_steps < 32u && n_ff_banks < 16u))
      return 0u;
   const uint32_t useful = MAX(2u, MAX(n_steps / 48u, n_ff_banks / 96u));
   return MIN(MIN(nthreads, SVCORE_MT_MAX_THREADS), useful);
}

// Per-region schedule lifecycle
svcore_mt_reg_t *svcore_mt_reg_build(core_rt_region_t *reg,
                                     uint32_t nthreads,
                                     const svcore_mt_graph_in_t *g);
void svcore_mt_reg_free(svcore_mt_reg_t *mt);
void svcore_mt_reg_clear_state(svcore_mt_reg_t *mt);
void svcore_mt_reg_reset(svcore_mt_reg_t *mt);
void svcore_mt_invalidate_presample(svcore_mt_reg_t *mt);

// Lazy creation & adaptive ST-vs-MT runtime self-calibration guard
bool svcore_mt_lazy_force(void);
void svcore_mt_lazy_init(svcore_mt_lazy_t *lz, bool eligible);
bool svcore_mt_lazy_record_st(svcore_mt_lazy_t *lz, uint64_t dt_ns,
                              bool valid_sample, bool jit_ready);
void svcore_mt_seed_from_lazy(svcore_mt_reg_t *mt, const svcore_mt_lazy_t *lz);
bool svcore_mt_should_run(svcore_mt_reg_t *mt);
void svcore_mt_record_st_sample(svcore_mt_reg_t *mt, uint64_t dt_ns);
void svcore_mt_record_mt_sample(svcore_mt_reg_t *mt, uint64_t dt_ns);

// Epoch execution (called from core-rt.c on thread 0)
bool svcore_mt_run_nba_fused(svcore_mt_pool_t *pool, svcore_mt_reg_t *mt,
                             bool f4, bool wdirty, bool allow_presample,
                             bool *any_state_changed_out,
                             bool *any_step_changed_out);

void svcore_mt_run_active_sample(svcore_mt_pool_t *pool, svcore_mt_reg_t *mt,
                                 const uint32_t *banks, uint32_t n_banks,
                                 bool f4);

// Callbacks implemented in core-rt.c and called by core-mt.c
void svcore_rt_mt_init_tls(jit_t *jit, tlab_t *tlab, jit_scalar_t *args);
void svcore_rt_mt_commit_ff_bank(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                 svcore_mt_worker_t *w, uint32_t bkid,
                                 bool wdirty);
uint32_t svcore_rt_mt_eval_step(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                svcore_mt_worker_t *w, uint32_t si,
                                bool f4, bool wdirty,
                                uint64_t *local_todo_u, uint32_t cur_task_id,
                                uint64_t *cross_tasks_mask);
void svcore_rt_mt_presample_ff_bank(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                    svcore_mt_worker_t *w, uint32_t bkid,
                                    bool f4);
void svcore_rt_mt_sample_ff_bank(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                 svcore_mt_worker_t *w, uint32_t bkid,
                                 bool f4);
bool svcore_rt_mt_ff_is_pending(const core_rt_region_t *reg, uint32_t bkid);
bool svcore_rt_mt_ff_is_dirty_and_clear(core_rt_region_t *reg, uint32_t bkid);
void svcore_rt_mt_reduce_epoch(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                               svcore_mt_pool_t *pool, bool wdirty);
void svcore_rt_mt_seed_initial_dirty(core_rt_region_t *reg, svcore_mt_reg_t *mt);
void svcore_rt_mt_restore_presampled_to_dirty(core_rt_region_t *reg,
                                              const svcore_mt_reg_t *mt);
const uint64_t *svcore_rt_mt_ff_dirty_ptr(const core_rt_region_t *reg);
uint32_t svcore_rt_mt_state_words(const core_rt_region_t *reg);

// Helper called from core-rt.c to mark a downstream step dirty inside an MT epoch
static inline void svcore_mt_mark_task_step(svcore_mt_reg_t *mt,
                                            uint32_t target_task,
                                            uint32_t local_idx)
{
   svcore_mt_task_rt_t *rt = &(mt->task_rt[target_task]);
   const uint32_t w = local_idx >> 6;
   const uint64_t bit = UINT64_C(1) << (local_idx & 63u);
   uint64_t *slot = (mt->tasks[target_task].todo_words <= 7u)
      ? &(rt->local_todo[w])
      : &(mt->task_todo_slab[mt->tasks[target_task].slab_off + w]);
   if ((__atomic_load_n(slot, __ATOMIC_RELAXED) & bit) == 0)
      __atomic_fetch_or(slot, bit, __ATOMIC_RELEASE);
   if (__atomic_load_n(&rt->dirty_any, __ATOMIC_RELAXED) == 0u)
      __atomic_store_n(&rt->dirty_any, 1u, __ATOMIC_RELEASE);
}

#endif  // _SVCORE_CORE_MT_H
