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

#ifndef _SVSIM_MT_H
#define _SVSIM_MT_H

#include "array.h"
#include "jit/jit.h"
#include "prim.h"
#include "rt/model.h"
#include "svsim/svsim-rt.h"
#include "thread.h"

#include <stdbool.h>
#include <stdint.h>

#if defined(__MINGW32__)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif !defined(__linux__)
#include <pthread.h>
#endif

#define SVSIM_MT_MAX_TILES            16u
#define SVSIM_MT_SPIN_ITERS           8000
#define SVSIM_MT_BARRIER_SPIN         4000
#define SVSIM_MT_MIN_STAGES_PER_TILE  1000u
#define SVSIM_MT_ADAPT_WARMUP         16384u
#define SVSIM_MT_ADAPT_WINDOW         65536u

typedef struct _svsim_mt      svsim_mt_t;
typedef struct _svsim_mt_tile svsim_mt_tile_t;

// Zero-delay undirected edge between two global nets (must stay in same tile)
typedef struct {
   uint32_t u;
   uint32_t v;
} svsim_mt_zedge_t;

typedef A(uint32_t) svsim_mt_u32_list_t;
typedef A(svsim_mt_zedge_t) svsim_mt_zedge_list_t;

// Positive-delay directed stage edge (candidate cut edge)
typedef struct {
   uint32_t src_net;
   uint32_t dst_net;
   uint64_t d_min;      // Minimum delay across all transitions/paths (fs)
} svsim_mt_pedge_t;

// Graph exported by svsim-rt.c to the YAWNS partitioner in svsim-mt.c
typedef struct {
   uint32_t          nnets;
   uint32_t          ncomb;
   uint32_t          nstages;
   uint32_t          dly_cnt;
   uint32_t          dly_cap;
   uint32_t         *net_weight;    // [nnets] work weight per net
   uint8_t          *net_bdy;       // [nnets] 1 if net has active kernel boundary
   uint32_t         *comb_net;      // [ncomb] representative net per comb cone
   uint32_t         *dly_q_net;     // [dly_cnt] global net id or SVSIM_NONE
   svsim_mt_zedge_t *zedges;
   uint32_t          n_zedges;
   svsim_mt_pedge_t *pedges;
   uint32_t          n_pedges;
} svsim_mt_graph_t;

// Cross-tile delayed update message (sent lock-free during an epoch)
typedef struct {
   uint64_t src_now;    // Source tile's local timestamp when scheduled
   int64_t  after;      // Delay in fs (>= delta_cut)
   int64_t  reject;     // Pulse reject limit in fs
   uint32_t q;          // Target delay queue id (owned by dst tile)
   uint8_t  bits;       // 4-state value (b << 1 | a)
   uint8_t  pad[3];
} svsim_mt_msg_t;

// Deferred timing check violation (reported deterministically on thread 0)
typedef struct {
   uint64_t now;
   int64_t  stamp;
   int64_t  limit;
   uint32_t stage_idx;
   uint32_t check_idx;
} svsim_mt_viol_t;

// Per-tile delay queue slot
typedef struct _svsim_mt_dslot {
   uint64_t     when;
   uint64_t     min_safe;        // Min (when + dly_safe[q]) over non-bdy q in nets
   bool         has_bdy;
   A(uint32_t)  nets;
   struct _svsim_mt_dslot *next;  // Next exact time in the same wheel bucket
} svsim_mt_dslot_t;

// Per-tile lazy min-heap entry for exact dynamic safe-horizon lookahead
typedef struct {
   uint64_t     safe_when;
   uint64_t     when;
} svsim_mt_safe_ent_t;

typedef struct {
   uint64_t          key;
   svsim_mt_dslot_t *val;
} svsim_mt_dslot_ent_t;

// Per-tile 4096-slot hierarchical bitmap timing wheel for near-horizon
// delayed updates (same layout as the single-thread wheel in svsim-rt.c).
#define SVSIM_MT_WHEEL_BITS    12u
#define SVSIM_MT_WHEEL_SHIFT   13u
#define SVSIM_MT_WHEEL_SIZE    (1u << SVSIM_MT_WHEEL_BITS)
#define SVSIM_MT_WHEEL_HORIZON ((uint64_t)SVSIM_MT_WHEEL_SIZE << SVSIM_MT_WHEEL_SHIFT)

typedef struct {
   uint64_t        base_time;
   uint64_t        l0_map;
   uint64_t        l1_map[64];
   svsim_mt_dslot_t *slots[SVSIM_MT_WHEEL_SIZE];
} svsim_mt_twheel_t;

// Per-tile private delay overflow node
typedef struct {
   uint64_t due;
   uint32_t next;       // 1-based index in tile->dly_ovf[], or 0
   uint8_t  bits;
   uint8_t  pad[3];
} svsim_mt_ovf_t;

// 64B-aligned SPSC outbox from src tile to dst tile
typedef struct __attribute__((aligned(64))) {
   svsim_mt_msg_t *items;
   uint32_t        count;
   uint32_t        cap;
} svsim_mt_outbox_t;

// 64B-aligned per-tile private execution state (zero false sharing)
struct __attribute__((aligned(64))) _svsim_mt_tile {
   svsim_mt_t          *mt;
   rt_svsim_mgr_t      *mgr;
   nvc_thread_t        *thread;
   tlab_t              *tlab;
   jit_scalar_t         batch_args[8];
   uint32_t             tid;
   uint32_t             serial;
   uint32_t             cur_ff;
   uint32_t             n_comb;
   uint64_t             cur_now;
   uint64_t             max_exec_now;
   bool                 sample_quiet;
   bool                 hit_error;
   bool                 active_in_epoch;

   // Private local combinational dirty bitset (indexed by comb_to_local[])
   uint64_t            *l0_w;
   uint64_t            *l0_s;
   uint32_t             l0_nw;
   uint32_t             l0_lo;
   uint32_t            *local_to_comb;

   // Private local queues
   svsim_mt_u32_list_t  trig_a;
   svsim_mt_u32_list_t  trig_b;
   svsim_mt_u32_list_t *trig_cur;
   svsim_mt_u32_list_t *trig_next;
   A(uint32_t)          ff_chg;
   A(uint32_t)          commits;
   A(uint32_t)          sequdp_chg;
   A(uint32_t)          stage_q;
   A(uint32_t)          tc_dirty;
   A(uint32_t)          pubq;
   A(uint32_t)          self_snap;
   A(svsim_mt_viol_t)   viols;

   // Private delay priority queue (wheel + overflow min-heap + lookup + pool)
   svsim_mt_twheel_t   *twheel;
   svsim_mt_dslot_t   **dly_heap;
   uint32_t             dly_heap_cnt;
   uint32_t             dly_heap_cap;
   svsim_mt_dslot_t   **dly_pool;
   uint32_t             dly_pool_cnt;
   uint32_t             dly_pool_cap;
   svsim_mt_dslot_t    *dly_last_slot;
   svsim_mt_dslot_ent_t *dly_slot_map;
   uint32_t             dly_slot_cap;
   uint32_t             dly_slot_cnt;

   // Private min-heap of boundary timestamps (for O(1) t_bdy query)
   uint64_t            *bdy_heap;
   uint32_t             bdy_heap_cnt;
   uint32_t             bdy_heap_cap;

   // Private lazy min-heap of safe-horizon timestamps (exact dynamic lookahead)
   svsim_mt_safe_ent_t *safe_heap;
   uint32_t             safe_heap_cnt;
   uint32_t             safe_heap_cap;
   uint64_t             safe_done_before;
   bool                 sent_msg;

   // Private delay overflow node pool
   svsim_mt_ovf_t      *dly_ovf;
   uint32_t             dly_ovf_cnt;
   uint32_t             dly_ovf_cap;
   uint32_t             dly_ovf_free;

   // Per-destination cross-tile outboxes (64B-aligned each)
   svsim_mt_outbox_t    outbox[SVSIM_MT_MAX_TILES];

   // Per-epoch private statistics (flushed on thread 0 after epoch)
   uint64_t             st_visits;
   uint64_t             st_lut_evals;
   uint64_t             st_ff_runs;
   uint64_t             st_ff_skips;
   uint64_t             st_fflut_evals;
   uint64_t             st_fflut_skip;
   uint64_t             st_dly_sched;
   uint64_t             st_dly_cancel;
   uint64_t             st_dly_commit;
   uint64_t             st_dly_after0;
   uint64_t             st_dly_deep;
   uint64_t             st_stage_path;
   uint64_t             st_stage_net;
   uint64_t             st_fwd;
   uint64_t             st_steps;
   uint64_t             st_cross_msgs;
};

struct _svsim_mt {
   rt_svsim_mgr_t      *mgr;
   jit_t               *jit;
   uint32_t             n_tiles;
   uint64_t             delta_cut;
   uint32_t             n_cut_edges;
   uint32_t             n_bdy_nets;
   uint32_t             dly_cap;
   uint8_t             *net_tile;       // [nnets]
   uint8_t             *dly_tile;       // [dly_cap]
   uint8_t             *dly_bdy;        // [dly_cap] true kernel boundary only
   uint64_t            *dly_safe;       // [dly_cap] min delay to cut edge or true bdy (fs)
   uint64_t             tile_min_cut[SVSIM_MT_MAX_TILES];
   uint32_t            *comb_to_local;  // [ncomb]
   uint32_t            *tile_weights;   // [n_tiles] for stats
   svsim_mt_tile_t     *tiles;          // [n_tiles], 64B-aligned

   // Cache-line isolated hot synchronization words
   __attribute__((aligned(64))) uint32_t epoch_seq;
   uint32_t                              parked_count;
   uint32_t                              stop;
   uint64_t                              epoch_horizon;

   __attribute__((aligned(64))) uint32_t phase1_rem;
   uint32_t                              phase1_seq;
   uint32_t                              phase1_waiters;

   __attribute__((aligned(64))) uint32_t workers_rem;
   uint32_t                              workers_waiters;

   __attribute__((aligned(64))) uint32_t epoch_has_msgs;

#if defined(__MINGW32__)
   CRITICAL_SECTION     park_mtx;
   CONDITION_VARIABLE   park_cv;
#elif !defined(__linux__)
   pthread_mutex_t      park_mtx;
   pthread_cond_t       park_cv;
#endif

   // Run-time epoch statistics & adaptive work-per-epoch guardrail
   uint64_t             n_epochs;
   uint64_t             n_par_epochs;
   uint64_t             n_single_epochs;
   uint64_t             n_steps_coalesced;
   uint64_t             n_cross_msgs;
   uint64_t             n_adv_calls;
   uint64_t             n_bdy_stops;
   uint64_t             n_kern_stops;
   uint64_t             n_zero_msg_epochs;
   uint64_t             n_worker_parks;
   uint64_t             n_p1_futex;
   uint64_t             n_w_futex;
   uint64_t             n_cut_clamped;
   uint64_t             n_bdy_clamped;
   uint64_t             n_kern_clamped;
   uint64_t             horizon_sum_fs;
   uint64_t             adapt_epochs;
   uint64_t             adapt_par_epochs;
   uint64_t             adapt_par_work;
   bool                 force_mt;
   bool                 adapt_done;
   bool                 demoted;
   bool                 stats_on;
};

// Internal tile-local helpers in svsim-mt.c
svsim_mt_t *svsim_mt_create(rt_svsim_mgr_t *mgr, jit_t *jit,
                            const svsim_mt_graph_t *g, uint32_t req_threads);
void svsim_mt_destroy(svsim_mt_t *mt);
void svsim_mt_reset(svsim_mt_t *mt);
void svsim_mt_print_stats(const svsim_mt_t *mt);

svsim_mt_dslot_t *svsim_mt_dslot_get_slow(svsim_mt_tile_t *tile,
                                         uint64_t when, bool is_bdy,
                                         uint64_t now);
void svsim_mt_dslot_set_bdy(svsim_mt_tile_t *tile, svsim_mt_dslot_t *ds,
                            uint64_t when);
void svsim_mt_safe_heap_push(svsim_mt_tile_t *tile, uint64_t safe_when,
                             uint64_t when);
void svsim_mt_mark_popped(svsim_mt_t *mt, uint64_t up_to_inclusive);
static inline svsim_mt_dslot_t *svsim_mt_dslot_get(svsim_mt_tile_t *tile,
                                                   uint64_t when, bool is_bdy,
                                                   uint64_t now)
{
   svsim_mt_twheel_t *w = tile->twheel;
   if (likely(w != NULL && w->l0_map != 0)) {
      const uint64_t base = w->base_time;
      if (likely(when >= now && when >= base && when - base < SVSIM_MT_WHEEL_HORIZON)) {
         const uint32_t idx = (uint32_t)((when - base) >> SVSIM_MT_WHEEL_SHIFT);
         svsim_mt_dslot_t **pp = &(w->slots[idx]);
         svsim_mt_dslot_t *ds = *pp;
         if (likely(ds == NULL)) {
            if (likely(tile->dly_pool_cnt > 0))
               ds = tile->dly_pool[--tile->dly_pool_cnt];
            else
               ds = xcalloc(sizeof(svsim_mt_dslot_t));
            ds->when = when;
            ds->min_safe = TIME_HIGH;
            ds->has_bdy = is_bdy;
            ds->nets.count = 0;
            ds->next = NULL;
            *pp = ds;
            const uint32_t g = idx >> 6;
            w->l1_map[g] |= UINT64_C(1) << (idx & 63);
            w->l0_map |= UINT64_C(1) << g;
            if (unlikely(is_bdy))
               svsim_mt_dslot_set_bdy(tile, ds, when);
            return ds;
         }
         if (likely(ds->when == when)) {
            if (unlikely(is_bdy && !ds->has_bdy))
               svsim_mt_dslot_set_bdy(tile, ds, when);
            return ds;
         }
      }
   }
   return svsim_mt_dslot_get_slow(tile, when, is_bdy, now);
}
static inline void svsim_mt_dslot_push_q(svsim_mt_tile_t *tile,
                                         svsim_mt_dslot_t *ds,
                                         uint32_t q, uint64_t when)
{
   APUSH(ds->nets, q);
   if (likely(!tile->mt->dly_bdy[q])) {
      const uint64_t sd = tile->mt->dly_safe[q];
      if (sd != TIME_HIGH) {
         const uint64_t sw = (when >= (uint64_t)TIME_HIGH
                              || sd > (uint64_t)TIME_HIGH - when)
            ? (uint64_t)TIME_HIGH : (when + sd);
         if (sw < ds->min_safe) {
            ds->min_safe = sw;
            svsim_mt_safe_heap_push(tile, sw, when);
         }
      }
   }
}
svsim_mt_dslot_t *svsim_mt_dheap_pop(svsim_mt_tile_t *tile);
svsim_mt_dslot_t *svsim_mt_dslot_pop(svsim_mt_tile_t *tile);
bool svsim_mt_tile_next_when(const svsim_mt_tile_t *tile, uint64_t *when_out);
const svsim_mt_dslot_t *svsim_mt_tile_next_slot(const svsim_mt_tile_t *tile);
void svsim_mt_dslot_recycle(svsim_mt_tile_t *tile, svsim_mt_dslot_t *ds);
uint32_t svsim_mt_ovf_alloc(svsim_mt_tile_t *tile);
void svsim_mt_ovf_free_chain(svsim_mt_tile_t *tile, uint32_t head);
void svsim_mt_outbox_push(svsim_mt_tile_t *src, uint32_t dst_tid,
                          const svsim_mt_msg_t *msg);
bool svsim_mt_global_next_due(const svsim_mt_t *mt, uint64_t *when_out);
bool svsim_mt_advance_loop(rt_model_t *m, rt_svsim_mgr_t *mgr,
                           svsim_mt_t *mt, uint64_t stop_time,
                           uint32_t *serial_io);

static inline void svsim_mt_l0_set(svsim_mt_tile_t *tile, uint32_t loc)
{
   const uint32_t w = loc >> 6;
   tile->l0_w[w] |= UINT64_C(1) << (loc & 63);
   tile->l0_s[w >> 6] |= UINT64_C(1) << (w & 63);
   if (w < tile->l0_lo)
      tile->l0_lo = w;
}

// Callbacks implemented in svsim-rt.c and called by svsim-mt.c
void svsim_mt_rt_exec_tile_epoch(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                                 uint64_t horizon);
void svsim_mt_rt_sched_local(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                             uint32_t q, uint8_t bits, uint64_t now,
                             int64_t after, int64_t reject);
void svsim_mt_rt_flush_stats(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile);
void svsim_mt_rt_flush_pubq(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile);
void svsim_mt_rt_arm_earliest(rt_svsim_mgr_t *mgr);
void svsim_mt_rt_disarm_dly(rt_svsim_mgr_t *mgr);
void svsim_mt_rt_clear_tls(void);
void svsim_mt_rt_clear_tile_queued(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile);
void svsim_mt_rt_report_viol(rt_model_t *m, const svsim_mt_viol_t *v);
bool svsim_mt_rt_can_advance(rt_svsim_mgr_t *mgr);
rt_event_fn_t svsim_mt_rt_timeout_fn(void);

#endif  // _SVSIM_MT_H
