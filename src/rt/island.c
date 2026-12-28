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

#include "util.h"
#include "array.h"
#include "common.h"
#include "cov/cov-api.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit.h"
#include "object.h"
#include "option.h"
#include "psl/psl-node.h"
#include "rt/assert.h"
#include "rt/island.h"
#include "rt/model.h"
#include "rt/mspace.h"
#include "rt/structs.h"
#include "rt/sva.h"
#include "svcore/core-rt.h"
#include "svsim/svsim-rt.h"
#include "vhdl/vhdl-core-lower.h"
#include "thread.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/mman.h>
#endif
#ifdef __MINGW32__
#include <malloc.h>
#endif

#ifdef HAVE_PTHREAD
#include <pthread.h>
#elif defined __MINGW32__
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#error missing pthread or win32 thread support
#endif

#define RT_ISLAND_MT_FF_THRESHOLD    16u
#define RT_ISLAND_MT_DIRTY_THRESHOLD 8u
#define RT_ISLAND_MT_MIN_BATCH_NS    25000u
#define RT_SVA_MT_THRESHOLD          8u
#define RT_SVA_MT_MIN_BATCH_NS       12000u
#define RT_ISLAND_SPIN_ITERS         3000

STATIC_ASSERT(sizeof(rt_island_ff_desc_t) == 16);

typedef struct {
   uint32_t next_probe;
   uint32_t probes_done;
   bool     use_mt;
} rt_island_mt_gate_t;

static inline bool island_mt_gate_should_run(rt_island_mt_gate_t *g,
                                             bool *do_probe)
{
   if (g->next_probe == 0) {
      *do_probe = true;
      return false;
   }
   g->next_probe--;
   *do_probe = false;
   return g->use_mt;
}

static inline void island_mt_gate_record(rt_island_mt_gate_t *g,
                                         uint64_t dt_ns)
{
   g->use_mt = (dt_ns >= RT_ISLAND_MT_MIN_BATCH_NS);
   g->probes_done++;
   if (g->probes_done == 1)
      g->next_probe = 64u;
   else if (g->probes_done == 2)
      g->next_probe = 128u;
   else if (g->probes_done == 3)
      g->next_probe = 256u;
   else
      g->next_probe = 2048u;
}

#ifdef __MINGW32__
typedef CRITICAL_SECTION   island_mutex_t;
typedef CONDITION_VARIABLE island_cond_t;

static inline void island_mutex_init(island_mutex_t *m)
{
   InitializeCriticalSection(m);
}

static inline void island_mutex_destroy(island_mutex_t *m)
{
   DeleteCriticalSection(m);
}

static inline void island_mutex_lock(island_mutex_t *m)
{
   EnterCriticalSection(m);
}

static inline void island_mutex_unlock(island_mutex_t *m)
{
   LeaveCriticalSection(m);
}

static inline void island_cond_init(island_cond_t *c)
{
   InitializeConditionVariable(c);
}

static inline void island_cond_destroy(island_cond_t *c)
{
   (void)c;
}

static inline void island_cond_wait(island_cond_t *c, island_mutex_t *m)
{
   SleepConditionVariableCS(c, m, INFINITE);
}

static inline void island_cond_broadcast(island_cond_t *c)
{
   WakeAllConditionVariable(c);
}
#else
typedef pthread_mutex_t island_mutex_t;
typedef pthread_cond_t  island_cond_t;

static inline void island_mutex_init(island_mutex_t *m)
{
   pthread_mutex_init(m, NULL);
}

static inline void island_mutex_destroy(island_mutex_t *m)
{
   pthread_mutex_destroy(m);
}

static inline void island_mutex_lock(island_mutex_t *m)
{
   pthread_mutex_lock(m);
}

static inline void island_mutex_unlock(island_mutex_t *m)
{
   pthread_mutex_unlock(m);
}

static inline void island_cond_init(island_cond_t *c)
{
   pthread_cond_init(c, NULL);
}

static inline void island_cond_destroy(island_cond_t *c)
{
   pthread_cond_destroy(c);
}

static inline void island_cond_wait(island_cond_t *c, island_mutex_t *m)
{
   pthread_cond_wait(c, m);
}

static inline void island_cond_broadcast(island_cond_t *c)
{
   pthread_cond_broadcast(c);
}
#endif

typedef enum {
   ISLAND_TASK_NONE = 0,
   ISLAND_TASK_EVAL_FF,
   ISLAND_TASK_EVAL_DIRTY_CLUSTERS,
   ISLAND_TASK_EVAL_DIRTY_ISLANDS,
   ISLAND_TASK_EVAL_SVA,
} rt_island_task_kind_t;

typedef struct _rt_island_pool rt_island_pool_t;

typedef struct {
   nvc_thread_t     *thread;
   rt_island_pool_t *pool;
   tlab_t           *tlab;
   uint32_t          idx;
} __attribute__((aligned(64))) rt_island_worker_t;

struct _rt_island_pool {
   jit_t                *jit;
   rt_model_t           *model;
   rt_island_mgr_t      *mgr;
   uint32_t              nthreads;
   uint32_t              nworkers;
   rt_island_worker_t   *workers;
   island_mutex_t        park_mtx;
   island_cond_t         park_cv;
   uint64_t              epoch __attribute__((aligned(64)));
   bool                  stop;
   rt_island_task_kind_t task_kind;
   void *const          *items;
   uint32_t              n_items;
   uint32_t              chunk;
   uint32_t              n_parked __attribute__((aligned(64)));
   uint32_t              done_count __attribute__((aligned(64)));
   uint32_t              next_idx __attribute__((aligned(64)));
   uint32_t              failed __attribute__((aligned(64)));
};

struct _rt_super_island {
   uint32_t            id;
   rt_island_t       **islands;
   uint32_t            n_islands;
   rt_island_t       **dirty_in_list;
   uint32_t            n_dirty_in;
   uint32_t            min_dirty_pos;
   uint32_t            dirty_count;
   rt_super_island_t **comb_deps;
   uint32_t            n_comb_deps;
   uint32_t            mt_wave_tag;
   uint32_t            mt_sync_start;
   uint32_t            mt_sync_end;
   uint32_t            pending_vhdl_ff;
   bool                has_dirty;
   bool                has_dirty_inputs;
   bool                mt_eval_on_main;
   bool                mt_requeue;
   bool                is_vhdl;
   uint64_t           *dirty_bits;   // Bit per topo_pos: islands[k]->dirty
   uint32_t            n_dirty_words; // (see island_eval_cluster_bits)
};

typedef struct {
   void                *inst_ctx;
   uint8_t             *state;
   void                *ff_func;
   jit_fast_entry_fn_t  ff_fn;
   rt_island_domain_t  *dom;
   uint64_t             dirty_mask;
} rt_sdom_ff_entry_t;

// Packed commit program of a SystemVerilog super-domain
// (island_sdom_prog_build): the register runs of its plain domains as flat
// records grouped by size, the domains that need island_commit_domain in
// their order.  BIT is the domain whose island a change of the run marks
// dirty, or the spare bit n_doms.
typedef struct {
   uint64_t *dst;
   uint32_t  delta;    // Bytes from state to next_state
   uint32_t  bit;
} rt_sdom_run_t;

typedef struct {
   uint64_t *dst;
   uint32_t  delta;
   uint32_t  bit;
   uint32_t  nwords;
} rt_sdom_runn_t;

typedef struct {
   uint64_t *word;
   uint32_t  bit;
} rt_sdom_arm_t;

// A descriptor other than a run of a plain domain, committed in domain
// order, or with DESC NULL a domain committed by island_commit_domain
typedef struct {
   const rt_island_ff_desc_t *desc;
   uint32_t                   k;
} rt_sdom_item_t;

typedef struct {
   uint32_t        gen;        // rt_island_mgr_t.dom_prog_gen when built
   uint32_t        n_doms;
   uint32_t        n_plain;
   rt_sdom_run_t  *run1;       // One word
   uint32_t        n_run1;
   rt_sdom_run_t  *run2;       // Two words
   uint32_t        n_run2;
   rt_sdom_runn_t *runn;
   uint32_t        n_runn;
   uint64_t      **resets;     // Glitch log counts to clear
   uint32_t        n_resets;
   rt_sdom_arm_t  *arms;       // RT_ISIG_ARM_EVT words
   uint32_t        n_arms;
   rt_sdom_item_t *items;      // In domain order
   uint32_t        n_items;
   rt_island_t   **isls;       // Island of each plain domain
   rt_island_t   **shadow_isls; // Plain islands with C-cone shadows
   uint32_t        n_shadow_isls;
   rt_island_t   **dis_isls;    // Plain islands with internal C-cone disables
   uint32_t        n_dis_isls;
   uint64_t       *bits;       // n_doms + 1 bits
   uint32_t        n_words;
} rt_sdom_prog_t;

struct _rt_super_domain {
   rt_island_mgr_t     *mgr;
   rt_signal_t         *clk_sig;
   int32_t              clk_sig_offset;
   rt_signal_t         *rst_sig;
   int32_t              rst_sig_offset;
   bool                 clk_posedge;
   bool                 rst_posedge;
   uint8_t              edge_flags;
   uint8_t              prev_clk;
   uint8_t              prev_rst;
   bool                 in_sample_q;
   bool                 in_commit_q;
   bool                 vhdl_rst_skip;
   bool                 reset_clk_edge;
   bool                 reset_rst_edge;
   bool                 used_fast_sample;
   bool                 has_writes;
   rt_watch_t          *clk_watch;
   rt_watch_t          *rst_watch;
   rt_island_domain_t **doms;
   rt_sdom_ff_entry_t  *ff_entries;
   uint32_t             n_doms;
   rt_super_island_t  **clusters;
   uint32_t             n_clusters;
   rt_island_t        **solo_islands;
   uint32_t             n_solo_islands;
   struct _island_clk_group *clk_group;   // Clocked through a copy group
   uint32_t             n_orphans;   // Dissolved with a callback pending
   rt_sdom_prog_t      *prog;        // SV: packed commit program or NULL
   uint32_t             entries_gen; // SV: dom_prog_gen of ff_entries
};

static void island_sdom_prog_free(rt_super_domain_t *sd);

// A change of island state made by a VHDL force or release that the island
// processes must only see from the next delta cycle on
typedef struct {
   rt_island_t *isl;
   uint32_t     a_off;
   uint32_t     b_off;
   uint32_t     bytes;
   bool         has_b;
   uint8_t     *buf;   // Changed bits then new values, for a then b
} island_defer_put_t;

// A promotion or "$ah" recheck of an island due at a tick (min-heap
// ordered by tick then island number; stale entries are skipped)
typedef struct {
   uint64_t     tick;
   rt_island_t *isl;
} island_spec_ev_t;

// C-cone clock group: one edge watch per unique (clk_sig, offset, posedge)
// shared across all islands with concurrent SVA C-cones.
typedef struct _rt_ccone_clk_group {
   rt_island_mgr_t     *mgr;
   rt_signal_t         *clk_sig;
   int32_t              clk_sig_offset;
   bool                 clk_posedge;
   uint8_t              prev_clk;
   bool                 reset_clk_edge;
   bool                 in_pending_q;
   rt_watch_t          *clk_watch;
   rt_island_ccone_t  **ccones;
   uint32_t             n_ccones;
} rt_ccone_clk_group_t;

typedef struct {
   rt_signal_t *sig;
   uint8_t     *saved;
   uint32_t     size;
} island_rep_save_t;

struct _rt_island_mgr {
   rt_model_t             *model;
   hash_t                 *sig_map;
   hash_t                 *alias_map;
   hash_t                 *clk_copy_map;   // Signal -> island_clk_copy_t
   A(struct _island_clk_group *) clk_groups;
   bool                    clk_elide_pending;
   uint64_t                clk_elide_tried;
   uint32_t                n_taps;        // Clock copy outputs with a tap
   uint32_t                n_taps_made;   // Taps ever set up
   A(rt_island_t *)        islands;
   A(rt_island_t *)        dirty_q;
   A(rt_island_t *)        defer_dirty_q;
   A(rt_island_sig_t *)    defer_in_q;     // SV inputs deposited by blocking
                                           // assignments, seen next delta
   A(rt_island_t *)        defer_direct_q;
   A(island_defer_put_t)   defer_put_q;
   A(rt_island_domain_t *) ff_sample_q;
   A(rt_island_domain_t *) ff_commit_q;
   A(rt_island_domain_t *) report_hit_q;
   A(rt_island_t *)        comb_report_q;
   A(rt_proc_t *)          rep_wakes;
   A(island_rep_save_t)    rep_saves;
   A(rt_ccone_clk_group_t *) ccone_clk_groups;
   A(rt_ccone_clk_group_t *) ccone_pending_q;
   A(rt_island_t *)          dirty_shadow_in_q;
   A(rt_island_t *)          dis_check_q;
   A(rt_island_t *)          defer_dis_q;
   hash_t                   *verify_ccone_by_sva;
   bool                      has_ccones;
   bool                      ccone_groups_built;
   A(rt_super_island_t *)  clusters;
   A(rt_super_island_t *)  dirty_clusters;
   A(rt_super_domain_t *)  super_domains;
   A(rt_super_domain_t *)  super_sample_q;
   A(rt_super_domain_t *)  super_commit_q;
   bool                    checker_verify;
   bool                    in_mt_ff;
   uint32_t                mt_report_hit;
   rt_island_pool_t       *pool;
   A(rt_island_t *)        mt_ff_islands;
   A(rt_island_t *)        mt_ff_safe_q;
   A(rt_island_t *)        mt_isl_work_q;
   A(rt_island_t *)        mt_isl_wave_q;
   A(rt_island_t *)        mt_isl_rem_q;
   A(rt_island_t *)        mt_isl_safe_q;
   A(rt_super_island_t *)  mt_cl_work_q;
   A(rt_super_island_t *)  mt_cl_wave_q;
   A(rt_super_island_t *)  mt_cl_rem_q;
   A(rt_super_island_t *)  mt_cl_safe_q;
   A(void *)               mt_sva_ptrs;
   rt_island_mt_gate_t     mt_gate_cl;
   rt_island_mt_gate_t     mt_gate_isl;
   rt_island_mt_gate_t     mt_gate_ff;
   rt_island_mt_gate_t     mt_gate_sva;
   uint32_t                mt_wave_tag;
   uint32_t                eval_epoch;     // rt_island_eval_dirty calls
   uint32_t                n_forced_islands;
   uint32_t                n_vhdl_muted;
   uint32_t                dom_prog_gen;   // Bumped when a commit program
                                           // may be stale (rt_sdom_prog_t)
   bool                    hier_built;
   bool                    reset_done;
   hash_t                 *memrel_map;    // Signal -> island_memrel_t
   hash_t                 *port_mirror_map; // Child port sig -> rt_island_port_mirror_t*
   A(struct _island_big_state) big_states;   // Mapped island states
   A(struct _island_memrel *) memrel;
   uint32_t                memrel_live;   // Entries with released pages
   bool                    late_pending;
   bool                    in_ext_put;
   bool                    pub_pending;   // Dormant RT_ISIG_DIRECT_PUB
   bool                    mt_deps_built;
   bool                    mt_has_comb_deps;
   bool                    fast;
   bool                    has_vhdl;
   struct island_act_info *act_info;   // Indexed by isl_id, see island_init_act
   uint32_t                n_act_info;
   bool                    spec_on;      // Speculative Mode A switching
   uint64_t                spec_tick;    // Delta cycles seen
   uint64_t                spec_next;    // Tick of the next promotion sweep
   A(island_spec_ev_t)     spec_heap;    // Pending checks by tick
   bool                    spec_trace;   // NVC_ISLAND_SPEC_STATS=3
   uint32_t                spec_n_a;     // Islands in Mode A now
   uint32_t                spec_timeline[40];   // spec_n_a at tick 2^k
   uint32_t                spec_held_timeline[40];   // Of them holding
   uint32_t                n_spec_timeline;
   uint64_t                spec_sweeps;  // Statistics: promotion sweeps,
   uint64_t                spec_visits;  // islands they looked at,
   uint64_t                spec_tries;   // promotion attempts and
   uint64_t                spec_unsafe;  // attempts while not safe
   // Arena for the island objects made before the first reset (see
   // island_arena_alloc)
   A(uint8_t *)            arena_chunks;
   uint8_t                *arena_next;
   uint8_t                *arena_end;
   bool                    arena_on;
   // VHDL PSL C-cone NVC_CHECKER_VERIFY=1 lockstep tracking
   hash_t                 *psl_verify_map;
   A(rt_island_psl_t *)    psl_verify_active;
};

// Direct-wire diagnostics: NVC_ISLAND_WIRE_STATS=1 prints, at the end of the
// run, why each island-written signal is not a direct inter-island wire and
// how many input wakeups / syncs it causes.  Level 2 also prints the return
// addresses of the callers that attached observers.  Diagnostics only: the
// reason codes are recorded on the side and never influence an island
// decision.

typedef enum {
   WR_NONE,
   WR_DIRECT,           // wired directly
   WR_NO_CONSUMER,      // nothing outside the island reads it
   WR_OBSERVED_PRE,     // observed before the build (wave/VPI/VHPI/force)
   WR_MULTI_OWNER,      // several islands write overlapping slices
   WR_SPARSE_RAM,
   WR_POLL,             // SIG_F_POLL_WATCHED
   WR_EXT_READ,         // read by an unfused process / testbench code
   WR_SRC_NEXUS,        // nexus has other sources (extra driver, resolved)
   WR_PACKED,           // packed signal representation
   WR_SRC_SLICE,        // src nexus not 1:1 with the island signal
   WR_PORT_KIND,        // output chain is not a plain port connection
   WR_PORT_DEPTH,       // port chain deeper than the search limit
   WR_DST_SOURCES,      // destination port has != 1 source
   WR_DST_FORCED,       // destination forced or inout
   WR_DST_SLICE,        // destination port narrower/wider than the source
   WR_DST_RESOLVED,     // destination port resolved
   WR_DST_PACKED,       // destination signal packed
   WR_DST_POLL_EXT,     // destination polled or read by unfused code
   WR_DST_ISLAND_OWNED, // destination port itself written by an island
   WR_DST_NO_READER,    // destination port has no island reader
   WR_READER_PROC,      // a process waits on the signal
   WR_READER_WATCH,     // foreign watch (wave/VPI/VHPI/...)
   WR_READER_SAME_ISL,  // reader is in the writer's island
   WR_READER_SIG,       // reader reads through a different signal object
   WR_READER_OFFSET,    // reader reads a sub-range
   WR_READER_SHAPE,     // reader width/elements/size differ
   WR_READER_REPR,      // two-state / 9-state representation differs
   WR_CYCLE,            // rejected to break a combinational loop
   WR_DIRECT_PUB,       // direct to island readers, published for the others
   WR_MAX
} island_wire_reason_t;

typedef enum {
   WB_NONE,
   WB_EXT_DEPOSIT,
   WB_OBSERVER,
   WB_VPI_PUT,
   WB_ALIAS,
   WB_MAX
} island_wire_cause_t;

static const char *const island_wr_names[WR_MAX] = {
   "unclassified",
   "DIRECT",
   "no-consumer (island-internal)",
   "observed-before-build",
   "multi-owner",
   "sparse-ram",
   "sv-poll-watched",
   "ext-read (unfused reader)",
   "src-nexus-has-sources",
   "packed-signal",
   "src-sliced",
   "port-chain-not-port",
   "port-chain-too-deep",
   "dst-port-sources!=1",
   "dst-port-forced/inout",
   "dst-port-sliced",
   "dst-port-resolved",
   "dst-port-packed",
   "dst-port-poll/ext-read",
   "dst-port-island-owned (forwarding)",
   "dst-port-no-island-reader",
   "reader-is-process",
   "reader-is-foreign-watch",
   "reader-same-island",
   "reader-other-signal-object",
   "reader-sub-range",
   "reader-shape-mismatch",
   "reader-repr-mismatch",
   "comb-cycle",
   "DIRECT+published",
};

static const char *const island_wb_names[WB_MAX] = {
   "", "ext-deposit", "observer-attached", "vpi/vhpi-put", "alias-break",
};

typedef enum {
   RK_NONE,
   RK_ISLAND,    // driven by an island signal (attributed to its class)
   RK_PROC,      // driven by a non-island process
   RK_UNDRIVEN,
   RK_OTHER,
   RK_MAX
} island_reader_kind_t;

typedef struct {
   rt_island_sig_t *s;
   rt_island_sig_t *writer;
   uint8_t          reason;
   uint8_t          cause;
   uint8_t          rd_kind;
   uint64_t         wake;
   uint64_t         sync_in;
   uint64_t         sync_out;   // out-sync routine calls (diff checks)
   uint64_t         deposit;    // deposits actually scheduled
   const rt_signal_t *other_sig;   // offending signal of the reject reason
   ident_t          other_proc;    // offending process of the reject reason
   void            *observer_ra;   // caller that attached the first observer
} island_wstat_t;

// Process activity state of a VHDL island that the hot paths shared with
// Verilog islands never touch (see island_init_act)
typedef struct island_act_info {
   rt_island_act_t *sigs;        // NVC_ISLAND_ACT_CHECK: signals compared
   uint32_t         n_sigs;
   uint8_t         *shadow;      // NVC_ISLAND_ACT_CHECK: state copy
   uint64_t         calls;       // NVC_ISLAND_ACT_STATS counters
   uint64_t         all_calls;
   uint64_t         fb_reruns;
   bool             all;         // Run every process on the next call
   bool             every;       // Run every process on every call
} island_act_info_t;

static inline island_act_info_t *island_act_info(rt_island_t *isl)
{
   assert(isl->act_on && isl->isl_id < isl->mgr->n_act_info);
   return &(isl->mgr->act_info[isl->isl_id]);
}

static bool                   island_wstats_on = false;
static int                    island_wstats_level = 0;
static bool                   island_act_enabled = true;
static bool                   island_act_stats = false;
static bool                   island_act_check = false;
static hash_t                *island_wstats = NULL;
static A(island_wstat_t *)    island_wstat_list = AINIT;
static island_wire_reason_t   island_wire_why = WR_NONE;
static const rt_signal_t     *island_wire_obj_sig = NULL;
static ident_t                island_wire_obj_proc = NULL;
static island_wire_cause_t    island_wb_cur = WB_NONE;
static void                  *island_wb_ra = NULL;
static uint64_t               island_wstat_clk_cb = 0;
static uint64_t               island_wstat_rst_cb = 0;
static uint64_t               island_wstat_sclk_cb = 0;
static uint64_t               island_wstat_srst_cb = 0;

static inline bool island_wr_no(island_wire_reason_t r)
{
   island_wire_why = r;
   return false;
}

static inline bool island_wr_yes(island_wire_reason_t r)
{
   island_wire_why = r;
   return true;
}

static island_wstat_t *island_wstat_get(const rt_island_sig_t *s, bool create)
{
   if (island_wstats == NULL)
      return NULL;
   island_wstat_t *e = hash_get(island_wstats, s);
   if (e == NULL && create) {
      e = xcalloc(sizeof(island_wstat_t));
      e->s = (rt_island_sig_t *)s;
      hash_put(island_wstats, s, e);
      APUSH(island_wstat_list, e);
   }
   return e;
}

static void island_wstat_note(const rt_island_sig_t *s,
                              island_wire_reason_t r)
{
   island_wstat_t *e = island_wstat_get(s, true);
   if (e != NULL) {
      e->reason = r;
      if (r != WR_DIRECT) {
         e->other_sig = island_wire_obj_sig;
         e->other_proc = island_wire_obj_proc;
      }
   }
}

static void island_wstat_cause(const rt_island_sig_t *s,
                               island_wire_cause_t c)
{
   island_wstat_t *e = island_wstat_get(s, true);
   if (e != NULL && e->cause == WB_NONE) {
      e->cause = c;
      if (c == WB_OBSERVER)
         e->observer_ra = island_wb_ra;
   }
}

static void island_wstat_count(const rt_island_sig_t *s, int which)
{
   island_wstat_t *e = island_wstat_get(s, false);
   if (e == NULL)
      return;
   uint64_t *p = which == 0 ? &e->wake : which == 1 ? &e->sync_in
      : which == 2 ? &e->sync_out : &e->deposit;
   __atomic_fetch_add(p, 1, __ATOMIC_RELAXED);
}

static void island_wstat_report(const rt_island_mgr_t *mgr);
static void island_wstat_free(void);

#define WSTAT_COUNT(s, w) do {                          \
      if (unlikely(island_wstats_on))                   \
         island_wstat_count((s), (w));                  \
   } while (0)

// Evaluation census: NVC_ISLAND_STATS=1 prints, at the end of the run, how
// often islands are evaluated, how often one island runs more than once in
// a delta cycle or a time step, how many direct wires and outputs each
// evaluation touches, and which module bodies take the evaluations.
// Diagnostics only: never influences an island decision.

typedef struct {
   uint64_t evals;
   uint64_t rep_delta;   // Evaluated again in the same delta cycle
   uint64_t rep_step;    // Again in a later delta of the same time step
   int64_t  last_now;
   uint32_t last_delta;
   bool     seen;
} island_istat_t;

typedef struct {
   uint64_t        evals;
   uint64_t        rep_delta;
   uint64_t        rep_step;
   uint64_t        steps;         // Time steps with an evaluation
   uint64_t        deltas;        // Delta cycles with an evaluation
   uint64_t        wire_copies;   // Direct comb wires copied
   uint64_t        wire_changed;  // Of them changed (reader marked)
   uint64_t        ext_flushes;   // Output descriptors checked
   uint64_t        cl_evals;      // island_eval_cluster calls
   uint64_t        sd_samples;    // Super-domain edges sampled
   uint64_t        dom_samples;   // Island domains sampled
   uint64_t        dom_commits;   // Island domains committed
   uint64_t        dom_fast;      // Of them sampled from a packed entry
   uint64_t        dom_packed;    // Committed by a packed program
   int64_t         now;
   uint32_t        delta;
   island_istat_t *isl;
   uint32_t        n_isl;
} island_stats_t;

static bool           island_stats_on = false;
static island_stats_t island_stats;

#define ISTAT(stmt) do {                                \
      if (unlikely(island_stats_on)) { stmt; }          \
   } while (0)

__attribute__((noinline))
static void island_stats_eval(rt_island_t *isl)
{
   island_stats_t *st = &island_stats;
   unsigned delta = 0;
   const int64_t now = model_now(isl->model, &delta);
   if (now != st->now || st->steps == 0) {
      st->steps++;
      st->deltas++;
   }
   else if (delta != st->delta)
      st->deltas++;
   st->now = now;
   st->delta = delta;

   if (isl->isl_id >= st->n_isl) {
      const uint32_t n = MAX(isl->isl_id + 1u, st->n_isl * 2u);
      st->isl = xrealloc_array(st->isl, n, sizeof(island_istat_t));
      memset(st->isl + st->n_isl, 0, (n - st->n_isl) * sizeof(island_istat_t));
      st->n_isl = n;
   }
   island_istat_t *e = &(st->isl[isl->isl_id]);
   if (e->seen && e->last_now == now) {
      if (e->last_delta == delta) {
         e->rep_delta++;
         st->rep_delta++;
      }
      else {
         e->rep_step++;
         st->rep_step++;
      }
   }
   e->seen = true;
   e->last_now = now;
   e->last_delta = delta;
   e->evals++;
   st->evals++;
   st->ext_flushes += isl->n_ext_out_descs;   // Checked after this call
}

typedef struct {
   jit_handle_t handle;
   uint32_t     n_inst;
   uint32_t     nsigs;
   uint32_t     state_bytes;
   uint32_t     n_leaf;
   uint64_t     evals;
   uint64_t     reps;
} island_istat_body_t;

static int island_istat_body_cmp(const void *a, const void *b)
{
   const island_istat_body_t *x = a, *y = b;
   return x->evals < y->evals ? 1 : x->evals > y->evals ? -1 : 0;
}

static void island_stats_report(rt_island_mgr_t *mgr)
{
   island_stats_t *st = &island_stats;
   const unsigned n = mgr->islands.count;
   if (st->evals == 0 && st->dom_samples == 0 && !mgr->hier_built)
      return;   // Elaboration only

   // A leaf island: no other island lives in a scope below its instance
   hset_t *inner = hset_new(MAX(n, 16u));
   for (unsigned i = 0; i < n; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      if (isl->root_scope == NULL)
         continue;
      for (rt_scope_t *s = isl->root_scope->parent; s != NULL; s = s->parent) {
         if (hset_contains(inner, s))
            break;
         hset_insert(inner, s);
      }
   }

   uint64_t ev_tiny_leaf = 0, ev_leaf = 0, ev_comb_only = 0, ev_copy = 0;
   uint64_t ev_cl = 0;
   unsigned n_tiny_leaf = 0, n_leaf = 0, n_evald = 0;
   island_istat_body_t *bodies = xcalloc_array(MAX(n, 1u),
                                               sizeof(island_istat_body_t));
   unsigned n_bodies = 0;
   hash_t *bmap = hash_new(256);
   for (unsigned i = 0; i < n; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      const island_istat_t *e =
         isl->isl_id < st->n_isl ? &(st->isl[isl->isl_id]) : NULL;
      const uint64_t ev = e ? e->evals : 0;
      const bool leaf = isl->root_scope != NULL
         && !hset_contains(inner, isl->root_scope);
      // Proxy for a small cell: few signals and a state of at most four
      // cache lines (node counts are not known at run time)
      const bool tiny = isl->nsigs <= 16 && isl->state_bytes <= 256;
      bool is_copy = false;
      for (uint32_t c = 0; c < isl->n_copies; c++)
         is_copy |= isl->copies[c].exclusive;
      if (leaf) {
         n_leaf++;
         ev_leaf += ev;
      }
      if (leaf && tiny && !is_copy) {
         n_tiny_leaf++;
         ev_tiny_leaf += ev;
      }
      if (isl->ndomains == 0)
         ev_comb_only += ev;
      if (is_copy)
         ev_copy += ev;
      if (isl->cluster != NULL)
         ev_cl += ev;
      if (ev > 0)
         n_evald++;

      if (isl->eval_handle == JIT_HANDLE_INVALID)
         continue;
      void *key = (void *)(uintptr_t)(isl->eval_handle + 1u);
      island_istat_body_t *b = hash_get(bmap, key);
      if (b == NULL) {
         b = &(bodies[n_bodies++]);
         b->handle = isl->eval_handle;
         b->nsigs = isl->nsigs;
         b->state_bytes = isl->state_bytes;
         hash_put(bmap, key, b);
      }
      b->n_inst++;
      b->n_leaf += leaf;
      b->evals += ev;
      b->reps += e ? e->rep_delta + e->rep_step : 0;
   }

   const double evs = MAX(st->evals, 1u);
   const double steps = MAX(st->steps, 1u);
   unsigned n_cl_isl = 0;
   for (unsigned i = 0; i < mgr->clusters.count; i++)
      n_cl_isl += mgr->clusters.items[i]->n_islands;

   printf("ISLAND_STATS: %u islands (%u in %u clusters, %u evaluated), "
          "%u super-domains\n", n, n_cl_isl, mgr->clusters.count, n_evald,
          mgr->super_domains.count);
   printf("ISLAND_STATS: comb evaluations %" PRIu64 " in %" PRIu64 " time steps / %"
          PRIu64 " deltas: %.1f per step, %.1f per delta\n",
          st->evals, st->steps, st->deltas, st->evals / steps,
          st->evals / (double)MAX(st->deltas, 1u));
   printf("ISLAND_STATS: repeats: same delta %" PRIu64 " (%.1f%%), later delta of the "
          "same step %" PRIu64 " (%.1f%%)\n", st->rep_delta,
          100.0 * st->rep_delta / evs, st->rep_step,
          100.0 * st->rep_step / evs);
   printf("ISLAND_STATS: cluster passes %" PRIu64 ", evaluations in clusters %.1f%%, "
          "comb-only islands %.1f%%, clock copies %.1f%%\n", st->cl_evals,
          100.0 * ev_cl / evs, 100.0 * ev_comb_only / evs,
          100.0 * ev_copy / evs);
   printf("ISLAND_STATS: leaf islands %u take %.1f%%; tiny leaf (<= 16 signals, <= 256 "
          "state bytes, not a clock copy) %u take %.1f%%\n", n_leaf,
          100.0 * ev_leaf / evs, n_tiny_leaf, 100.0 * ev_tiny_leaf / evs);
   printf("ISLAND_STATS: per evaluation: %.2f direct wires copied (%.2f changed), "
          "%.2f outputs checked\n", st->wire_copies / evs,
          st->wire_changed / evs, st->ext_flushes / evs);
   printf("ISLAND_STATS: flip-flops: %" PRIu64 " super-domain edges sampling %" PRIu64
          " domains, %" PRIu64 " domain commits; per step %.1f islands "
          "evaluated, %.1f domains sampled\n", st->sd_samples,
          st->dom_samples, st->dom_commits,
          (st->evals - st->rep_delta - st->rep_step) / steps,
          st->dom_samples / steps);
   printf("ISLAND_STATS: packed domains: %.1f%% of samples, %.1f%% of commits\n",
          100.0 * st->dom_fast / MAX(st->dom_samples, 1u),
          100.0 * st->dom_packed / MAX(st->dom_commits, 1u));

   qsort(bodies, n_bodies, sizeof(island_istat_body_t), island_istat_body_cmp);
   jit_t *jit = rt_island_model_jit(mgr->model);
   const unsigned top = MIN(n_bodies, 15u);
   for (unsigned i = 0; i < top && bodies[i].evals > 0; i++) {
      const island_istat_body_t *b = &(bodies[i]);
      printf("ISLAND_STATS: %5.1f%% %8" PRIu64 " evals %5.1f%% repeats %5u inst "
             "(%u leaf) %4u sigs %6u B  %s\n", 100.0 * b->evals / evs,
             b->evals, 100.0 * b->reps / MAX(b->evals, 1u), b->n_inst,
             b->n_leaf, b->nsigs, b->state_bytes,
             istr(jit_get_name(jit, b->handle)));
   }
   fflush(stdout);

   hash_free(bmap);
   hset_free(inner);
   free(bodies);
   free(st->isl);
   memset(st, 0, sizeof(*st));
}

// Comb output in ext_out_sigs: not a direct wire, or one that is published
// too (RT_ISIG_DIRECT_PUB)
static inline bool island_sig_published(uint32_t flags)
{
   return !(flags & RT_ISIG_DIRECT_LINK) || (flags & RT_ISIG_DIRECT_PUB);
}

// NVC_ISLAND_DIRECT_PUB=0 turns RT_ISIG_DIRECT_PUB wires off (diagnosis)
static bool island_direct_pub_on = true;

// NVC_ISLAND_DIRECT_SLICE=0 turns VHDL sliced/sub-offset direct wires off
static bool island_direct_slice_on = true;

// NVC_ISLAND_LAZY_POISON=1: see island_poison_all
static bool island_poison_on = false;
static void island_poison_all(rt_island_mgr_t *mgr);

// NVC_ISLAND_PACK=0 turns the packed cluster representation off
// (island_eval_cluster_bits)
static bool island_pack_on = true;

// NVC_ISLAND_PACK_DOM=0 turns the packed SV super-domain sample entries and
// commit programs off (rt_sdom_prog_t)
static bool island_pack_dom_on = true;

static inline bool island_is_hier_mode(void)
{
   return opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER;
}

static inline uint64_t island_top_mask(uint32_t width)
{
   return (width & 63u) ? ((UINT64_C(1) << (width & 63u)) - 1u) : ~UINT64_C(0);
}

// A packed commit program of a super-domain may hold stale addresses or
// domain kinds (rt_sdom_prog_t)
static inline void island_dom_prog_stale(rt_island_mgr_t *mgr)
{
   mgr->dom_prog_gen++;
}

static inline bool island_vhdl_muted(const rt_island_t *isl)
{
   return isl->vhdl_muted != 0;
}

static inline void island_mark_dirty(rt_island_t *isl)
{
   if (isl->dirty)
      return;
   if (unlikely(isl->vhdl_muted))
      return;

   isl->dirty = true;
   if (isl->cluster != NULL) {
      rt_super_island_t *cl = isl->cluster;
      cl->dirty_count++;
      if (cl->dirty_bits != NULL)
         cl->dirty_bits[isl->topo_pos >> 6] |= UINT64_C(1) << (isl->topo_pos & 63);
      if (isl->topo_pos < cl->min_dirty_pos)
         cl->min_dirty_pos = isl->topo_pos;
      if (!cl->has_dirty) {
         cl->has_dirty = true;
         APUSH(isl->mgr->dirty_clusters, cl);
      }
   }
   else if (!isl->in_dirty_list) {
      APUSH(isl->mgr->dirty_q, isl);
      isl->in_dirty_list = true;
   }
}

static inline void island_clear_dirty(rt_island_t *isl)
{
   if (!isl->dirty)
      return;

   isl->dirty = false;
   if (isl->cluster != NULL) {
      rt_super_island_t *cl = isl->cluster;
      assert(cl->dirty_count > 0);
      cl->dirty_count--;
      if (cl->dirty_bits != NULL)
         cl->dirty_bits[isl->topo_pos >> 6] &=
            ~(UINT64_C(1) << (isl->topo_pos & 63));
   }
}

static inline void island_mark_in_dirty(rt_island_t *isl, uint32_t in_idx)
{
   if (likely(isl->n_in_sigs <= 64))
      isl->dirty_in_mask |= (UINT64_C(1) << in_idx);
   else
      isl->dirty_in_words[in_idx >> 6] |= (UINT64_C(1) << (in_idx & 63u));
}

static inline void island_clear_in_dirty(rt_island_t *isl)
{
   isl->dirty_in_mask = 0;
   if (unlikely(isl->dirty_in_words != NULL))
      memset(isl->dirty_in_words, 0, isl->dirty_in_nwords * sizeof(uint64_t));
}

static inline uint8_t std_logic_to_sv(uint8_t v)
{
   // _U,_X,_0,_1,_Z,_W,_L,_H,-
   static const uint8_t map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   return v < 9 ? map[v] : 3;
}

static inline uint8_t sv_to_std_logic(uint8_t v)
{
   static const uint8_t map[4] = { 2, 3, 4, 1 };
   return map[v & 3];
}

static inline uint8_t island_read_sv_bit(const rt_signal_t *sig,
                                         int32_t sig_offset)
{
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = sig_is4 ? src_a + sig_nw : NULL;
      const uint32_t sig_bit = sig_w - 1u - (uint32_t)sig_offset;
      const uint64_t a = (src_a[sig_bit / 64u] >> (sig_bit & 63u)) & 1u;
      const uint64_t b = src_b != NULL
         ? ((src_b[sig_bit / 64u] >> (sig_bit & 63u)) & 1u) : 0;
      return (uint8_t)((b << 1) | a);
   }

   const uint8_t raw = sig->shared.data[sig_offset];
   if (sig->shared.flags & SIG_F_STD_LOGIC)
      return std_logic_to_sv(raw);
   return raw & 3u;
}

static inline uint8_t island_read_last_sv_bit(const rt_signal_t *sig,
                                              int32_t sig_offset)
{
   const uint8_t *last_base = sig->shared.data + sig->shared.size;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)last_base;
      const uint64_t *src_b = sig_is4 ? src_a + sig_nw : NULL;
      const uint32_t sig_bit = sig_w - 1u - (uint32_t)sig_offset;
      const uint64_t a = (src_a[sig_bit / 64u] >> (sig_bit & 63u)) & 1u;
      const uint64_t b = src_b != NULL
         ? ((src_b[sig_bit / 64u] >> (sig_bit & 63u)) & 1u) : 0;
      return (uint8_t)((b << 1) | a);
   }

   const uint8_t raw = last_base[sig_offset];
   if (sig->shared.flags & SIG_F_STD_LOGIC)
      return std_logic_to_sv(raw);
   return raw & 3u;
}

static inline uint8_t island_initial_prev_sv_bit(const rt_model_t *m,
                                                 const rt_signal_t *sig,
                                                 int32_t sig_offset)
{
   if (sig == NULL)
      return 3u;
   if (rt_model_has_init_event(m, sig))
      return island_read_last_sv_bit(sig, sig_offset);
   return island_read_sv_bit(sig, sig_offset);
}

static inline bool island_edge_match(uint8_t old_v, uint8_t new_v, bool posedge)
{
   if (posedge)
      return (old_v == 0 && new_v != 0) || (old_v != 1 && new_v == 1);
   else
      return (old_v == 1 && new_v != 1) || (old_v != 0 && new_v == 0);
}

static inline bool island_sig_is_std(const rt_signal_t *sig, uint32_t sig_flags)
{
   return !!(sig->shared.flags & SIG_F_STD_LOGIC)
      || !!(sig_flags & RT_ISIG_STD_LOGIC_ELEM);
}

static inline uint8_t island_read_raw_bit(const rt_signal_t *sig,
                                          int32_t sig_offset)
{
   return sig->shared.data[sig_offset];
}

static inline uint8_t island_read_last_raw_bit(const rt_signal_t *sig,
                                               int32_t sig_offset)
{
   return sig->shared.data[sig->shared.size + sig_offset];
}

static inline uint8_t island_initial_prev_domain_bit(const rt_model_t *m,
                                                     const rt_signal_t *sig,
                                                     int32_t sig_offset,
                                                     uint8_t edge_flags)
{
   if (!(edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT
                       | RT_IEDGE_RST_LEVEL)))
      return island_initial_prev_sv_bit(m, sig, sig_offset);
   if (sig == NULL)
      return 0u;
   if (rt_model_has_init_event(m, sig))
      return island_read_last_raw_bit(sig, sig_offset);
   return island_read_raw_bit(sig, sig_offset);
}

static bool island_scope_is_cutout(rt_scope_t *s, rt_scope_t **cuts,
                                   unsigned n_cuts)
{
   for (rt_scope_t *p = s; p != NULL; p = p->parent) {
      if (vhdl_core_block_is_cutout(p->where))
         return true;
      for (unsigned i = 0; i < n_cuts; i++)
         if (cuts[i] != NULL && cuts[i] == p)
            return true;
   }
   return false;
}

static bool island_scope_under(rt_scope_t *s, rt_scope_t *root)
{
   for (rt_scope_t *p = s; p != NULL; p = p->parent)
      if (p == root)
         return true;
   return false;
}

void rt_island_attach_vhdl_mute(rt_model_t *m, rt_scope_t *root_scope,
                                uint8_t *flag, rt_scope_t **cutout_scopes,
                                unsigned n_cutouts)
{
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || root_scope == NULL || flag == NULL)
      return;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->root_scope == NULL)
         continue;
      if (!island_scope_under(isl->root_scope, root_scope))
         continue;
      if (island_scope_is_cutout(isl->root_scope, cutout_scopes, n_cutouts))
         continue;
      isl->vhdl_core_mute = flag;
      const uint8_t new_m = (*flag != 0) ? 1 : 0;
      if (isl->vhdl_muted != new_m) {
         isl->vhdl_muted = new_m;
         if (new_m)
            mgr->n_vhdl_muted++;
         else if (mgr->n_vhdl_muted > 0)
            mgr->n_vhdl_muted--;
      }
   }
}

static inline bool island_vhdl_clk_match(uint8_t old_v, uint8_t new_v,
                                         uint8_t edge_flags, bool is_std);
static inline void island_dom_enqueue_sample(rt_island_mgr_t *mgr,
                                             rt_island_domain_t *dom);

static bool island_sdom_all_muted(const rt_super_domain_t *sdom)
{
   for (uint32_t d = 0; d < sdom->n_doms; d++)
      if (!island_vhdl_muted(sdom->doms[d]->isl))
         return false;
   return sdom->n_doms > 0;
}

static bool island_sdom_same_mute_flag(const rt_super_domain_t *sdom,
                                       const uint8_t *flag)
{
   for (uint32_t d = 0; d < sdom->n_doms; d++)
      if (sdom->doms[d]->isl->vhdl_core_mute != flag)
         return false;
   return sdom->n_doms > 0;
}

static const rt_vhdl_edge_sig_t *find_edge_sig(const rt_signal_t *sig,
                                               int32_t bit_off,
                                               const rt_vhdl_edge_sig_t *sigs,
                                               unsigned n_sigs)
{
   if (sig == NULL)
      return NULL;
   for (unsigned i = 0; i < n_sigs; i++)
      if (sigs[i].sig == sig && sigs[i].bit_off == bit_off)
         return &sigs[i];
   return NULL;
}

static inline bool island_vhdl_rst_match(uint8_t cur, bool rst_posedge,
                                         bool is_std, bool two_state);
static inline int32_t dom_clk_off(const rt_island_domain_t *dom,
                                  const rt_island_sig_t *cs);
static inline int32_t dom_rst_off(const rt_island_domain_t *dom,
                                  const rt_island_sig_t *rs);
static void island_sync_in_sig_raw(rt_island_t *isl, const rt_island_sig_t *s);
static inline void island_act_invalidate(rt_island_t *isl);
static void island_settle_pre_edge_comb_ex(jit_t *jit, rt_model_t *m,
                                           rt_island_t *isl, bool exact_act);
static inline bool island_call_comb(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                                    tlab_t *tlab);
static void island_write_bits_slice_mode(rt_island_t *isl, rt_island_sig_t *s,
                                        uint32_t local_off, uint32_t local_cnt,
                                        const uint8_t *bytes,
                                        const uint64_t *a_words,
                                        const uint64_t *b_words,
                                        bool is_packed_src, uint32_t total_src_w,
                                        bool is_force, int act_mode);
static void island_write_bits_slice_ex(rt_island_t *isl, rt_island_sig_t *s,
                                       uint32_t local_off, uint32_t local_cnt,
                                       const uint8_t *bytes,
                                       const uint64_t *a_words,
                                       const uint64_t *b_words,
                                       bool is_packed_src, uint32_t total_src_w,
                                       bool is_force, bool exact_act)
{
   island_write_bits_slice_mode(isl, s, local_off, local_cnt, bytes, a_words,
                                b_words, is_packed_src, total_src_w, is_force,
                                exact_act ? 1 : 0);
}
static inline void island_write_bits_slice(rt_island_t *isl, rt_island_sig_t *s,
                                           uint32_t local_off,
                                           uint32_t local_cnt,
                                           const uint8_t *bytes,
                                           const uint64_t *a_words,
                                           const uint64_t *b_words,
                                           bool is_packed_src,
                                           uint32_t total_src_w, bool is_force)
{
   island_write_bits_slice_ex(isl, s, local_off, local_cnt, bytes,
                              a_words, b_words, is_packed_src, total_src_w,
                              is_force, false);
}

static bool island_sig_in_ptr_list(const rt_signal_t *sig,
                                   rt_signal_t *const *list, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      if (list[i] == sig)
         return true;
   }
   return false;
}

static void island_sync_pre_edge_inputs_ex(rt_island_t *isl,
                                           const rt_vhdl_pre_in_t *pre_ins,
                                           unsigned n_pre_ins, bool exact_act)
{
   for (uint32_t k = 0; k < isl->nsigs; k++) {
      rt_island_sig_t *s = &(isl->sigs[k]);
      if (s->sig == NULL || !(s->flags & RT_ISIG_IN))
         continue;
      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_cnt = s->width * s->nelems;
      const uint32_t s_end = s_start + s_cnt;
      bool any_match = false;
      bool full_match = false;
      for (unsigned p = 0; p < n_pre_ins; p++) {
         const rt_vhdl_pre_in_t *pi = &(pre_ins[p]);
         if (pi->sig != s->sig || pi->count == 0)
            continue;
         const uint32_t p_end = pi->offset + pi->count;
         if (pi->offset < s_end && p_end > s_start) {
            any_match = true;
            if (pi->offset <= s_start && p_end >= s_end) {
               full_match = true;
               break;
            }
         }
      }
      if (!full_match) {
         island_sync_in_sig_raw(isl, s);
      }
      if (!any_match)
         continue;
      const size_t step = (s->flags & RT_ISIG_STD_LOGIC9) ? s->elem_size : 1u;
      for (unsigned p = 0; p < n_pre_ins; p++) {
         const rt_vhdl_pre_in_t *pi = &(pre_ins[p]);
         if (pi->sig != s->sig || pi->count == 0)
            continue;
         const uint32_t p_end = pi->offset + pi->count;
         const uint32_t r_start = MAX(pi->offset, s_start);
         const uint32_t r_end = MIN(p_end, s_end);
         if (r_start >= r_end)
            continue;
         island_write_bits_slice_mode(
            isl, s, r_start - s_start, r_end - r_start,
            pi->bytes + (size_t)(r_start - pi->offset) * step,
            NULL, NULL, false, 0, false, (exact_act && isl->act_on) ? 2 : 0);
      }
   }
}

void rt_island_vhdl_mute(rt_model_t *m, uint8_t *flag, bool mute,
                         const rt_vhdl_edge_sig_t *edge_sigs,
                         unsigned n_edge_sigs,
                         const rt_vhdl_pre_in_t *pre_ins,
                         unsigned n_pre_ins)
{
   rt_island_vhdl_mute_ex(m, flag, mute, edge_sigs, n_edge_sigs,
                          pre_ins, n_pre_ins, NULL, 0);
}

void rt_island_vhdl_mute_ex(rt_model_t *m, uint8_t *flag, bool mute,
                            const rt_vhdl_edge_sig_t *edge_sigs,
                            unsigned n_edge_sigs,
                            const rt_vhdl_pre_in_t *pre_ins,
                            unsigned n_pre_ins,
                            rt_signal_t *const *dirty_sigs,
                            unsigned n_dirty_sigs)
{
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || flag == NULL)
      return;
   uint32_t n_muted = 0;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->vhdl_core_mute != flag) {
         if (island_vhdl_muted(isl))
            n_muted++;
         continue;
      }
      if (mute)
         n_muted++;
      isl->vhdl_muted = mute ? 1 : 0;
      if (mute) {
         isl->vhdl_pre_edge_synced = 0;
         if (isl->act_on) {
            island_act_info(isl)->all = false;
            memset(isl->state, 0, isl->nsigs);
         }
         island_clear_dirty(isl);
         isl->has_dirty_inputs = false;
         isl->dirty_in_mask = 0;
         if (isl->dirty_in_words != NULL)
            memset(isl->dirty_in_words, 0,
                   isl->dirty_in_nwords * sizeof(uint64_t));
         if (isl->in_cl_dirty_in && isl->cluster != NULL) {
            rt_super_island_t *cl = isl->cluster;
            for (uint32_t j = 0; j < cl->n_dirty_in; j++) {
               if (cl->dirty_in_list[j] == isl) {
                  cl->dirty_in_list[j] = cl->dirty_in_list[--cl->n_dirty_in];
                  break;
               }
            }
            if (cl->n_dirty_in == 0)
               cl->has_dirty_inputs = false;
            isl->in_cl_dirty_in = false;
         }
         isl->need_sync_out = false;
         isl->ff_pending_head = NULL;
         isl->ff_pending_tail = NULL;
         if (isl->cluster != NULL && isl->cluster->dirty_count == 0)
            isl->cluster->has_dirty = false;
         for (uint32_t d = 0; d < isl->ndomains; d++) {
            rt_island_domain_t *dom = &(isl->domains[d]);
            dom->ff_dirty_mask = 0;
            dom->vhdl_rst_skip = false;
            rt_super_domain_t *sd = dom->super_dom;
            if (sd != NULL && sd->ff_entries != NULL) {
               for (uint32_t k = 0; k < sd->n_doms; k++) {
                  if (sd->ff_entries[k].dom == dom) {
                     sd->ff_entries[k].dirty_mask = 0;
                     break;
                  }
               }
            }
         }
      }
      else {
         for (uint32_t k = 0; k < isl->nsigs; k++)
            isl->sigs[k].flags &= ~RT_ISIG_LAST_OUT_VALID;
         bool any_enq = false;
         for (uint32_t d = 0; d < isl->ndomains; d++) {
            rt_island_domain_t *dom = &(isl->domains[d]);
            bool enqueue = false;
            if (dom->clk_sig_idx < isl->nsigs) {
               rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
               const int32_t coff = dom_clk_off(dom, cs);
               const uint8_t cur = island_initial_prev_domain_bit(
                  m, cs->sig, coff, dom->edge_flags);
               const rt_vhdl_edge_sig_t *es =
                  find_edge_sig(cs->sig, coff, edge_sigs, n_edge_sigs);
               if (es != NULL) {
                  if (dom->edge_flags & (RT_IEDGE_VHDL
                                         | RT_IEDGE_VHDL_EVENT)) {
                     const bool is_std = island_sig_is_std(cs->sig, cs->flags);
                     if (island_vhdl_clk_match(es->prev_raw, cur,
                                               dom->edge_flags, is_std))
                        enqueue = true;
                  }
                  else {
                     const uint8_t prev_sv =
                        (cs->sig->shared.flags & SIG_F_PACKED)
                        ? es->prev_raw
                        : (cs->sig->shared.flags & SIG_F_STD_LOGIC)
                        ? std_logic_to_sv(es->prev_raw)
                        : es->prev_raw;
                     if (island_edge_match(prev_sv, cur, dom->clk_posedge))
                        enqueue = true;
                  }
               }
               dom->prev_clk = cur;
            }
            if (dom->rst_sig_idx >= 0
                && (uint32_t)dom->rst_sig_idx < isl->nsigs) {
               rt_island_sig_t *rs = &(isl->sigs[dom->rst_sig_idx]);
               const int32_t roff = dom_rst_off(dom, rs);
               const uint8_t cur = island_initial_prev_domain_bit(
                  m, rs->sig, roff, dom->edge_flags);
               dom->prev_rst = cur;
               if (n_edge_sigs > 0
                   && find_edge_sig(rs->sig, roff, edge_sigs,
                                    n_edge_sigs) != NULL) {
                  const bool is_std = island_sig_is_std(rs->sig, rs->flags);
                  const bool two_state =
                     (rs->flags & (RT_ISIG_TWO_STATE | RT_ISIG_SPEC_A))
                     == RT_ISIG_TWO_STATE;
                  if (island_vhdl_rst_match(cur, dom->rst_posedge, is_std,
                                            two_state))
                     enqueue = true;
               }
               if (dom->rst_watch != NULL && dom->rst_watch->wakeable.pending)
                  dom->vhdl_rst_skip = true;
            }
            rt_super_domain_t *sd = dom->super_dom;
            const bool sd_owned = (sd != NULL
                                   && island_sdom_same_mute_flag(sd, flag));
            if (sd_owned) {
               if (sd->clk_sig != NULL)
                  sd->prev_clk = island_initial_prev_domain_bit(
                     m, sd->clk_sig, sd->clk_sig_offset, sd->edge_flags);
               if (sd->rst_sig != NULL) {
                  sd->prev_rst = island_initial_prev_domain_bit(
                     m, sd->rst_sig, sd->rst_sig_offset, sd->edge_flags);
                  if (sd->rst_watch != NULL && sd->rst_watch->wakeable.pending)
                     sd->vhdl_rst_skip = true;
               }
            }
            dom->ff_dirty_mask = 0;
            dom->in_commit_q = false;
            if (enqueue)
               any_enq = true;
            if (enqueue
                && !(sd != NULL
                     && (sd->in_sample_q
                         || (!sd_owned && sd->clk_watch != NULL
                             && sd->clk_watch->wakeable.pending)))) {
               island_dom_enqueue_sample(mgr, dom);
            }
         }
         bool any_dirty_in = false;
         if (!isl->act_on) {
            for (uint32_t k = 0; k < isl->n_in_sigs; k++)
               island_mark_in_dirty(isl, k);
            any_dirty_in = (isl->n_in_sigs > 0);
         }
         else if (!(any_enq && n_pre_ins > 0)) {
            for (uint32_t k = 0; k < isl->n_in_sigs; k++) {
               const uint32_t sidx = isl->in_descs[k].sig_idx;
               rt_island_sig_t *s = &(isl->sigs[sidx]);
               if (s->sig == NULL)
                  continue;
               if (island_sig_in_ptr_list(s->sig, dirty_sigs, n_dirty_sigs)) {
                  island_mark_in_dirty(isl, k);
                  isl->state[s->sig_idx] = 1;
                  any_dirty_in = true;
               }
               else {
                  // Silently sync unchanged-in-this-delta inputs without
                  // setting isl->state[s->sig_idx] so earlier promoted-cycle
                  // transitions do not spuriously wake unrelated siblings.
                  island_sync_in_sig_raw(isl, s);
               }
            }
            if (n_dirty_sigs > 0) {
               // Also activate non-input signals (e.g. internal FF/MW states
               // and mixed FF/comb records) whose values changed on demote so
               // Mode-B recomputes their combinational fanout (outputs/mats).
               for (uint32_t k = 0; k < isl->nsigs; k++) {
                  rt_island_sig_t *s = &(isl->sigs[k]);
                  if (s->sig != NULL
                      && island_sig_in_ptr_list(s->sig, dirty_sigs,
                                                n_dirty_sigs))
                     isl->state[s->sig_idx] = 1;
               }
            }
         }
         if (any_dirty_in) {
            isl->has_dirty_inputs = true;
            if (unlikely(isl->shadow_state != NULL
                         && !isl->in_dirty_shadow_in_q)) {
               isl->in_dirty_shadow_in_q = true;
               APUSH(mgr->dirty_shadow_in_q, isl);
            }
            if (isl->cluster != NULL) {
               rt_super_island_t *cl = isl->cluster;
               cl->has_dirty_inputs = true;
               if (!isl->in_cl_dirty_in) {
                  isl->in_cl_dirty_in = true;
                  cl->dirty_in_list[cl->n_dirty_in++] = isl;
               }
            }
         }
         if (any_enq && n_pre_ins > 0) {
            island_sync_pre_edge_inputs_ex(isl, pre_ins, n_pre_ins, true);
            if (isl->eval_handle != JIT_HANDLE_INVALID)
               island_settle_pre_edge_comb_ex(rt_island_model_jit(m), m, isl,
                                              true);
            isl->vhdl_pre_edge_synced = 1;
         }
         if (!isl->act_on) {
            island_mark_dirty(isl);
         }
         else {
            bool any_act = island_act_info(isl)->all || isl->has_dirty_inputs;
            for (uint32_t k = 0; !any_act && k < isl->nsigs; k++) {
               if (isl->state[k] != 0)
                  any_act = true;
            }
            if (any_act)
               island_mark_dirty(isl);
         }
      }
   }
   mgr->n_vhdl_muted = n_muted;
}

void rt_island_mark_vhdl_sig_stale(rt_model_t *m, uint8_t *flag,
                                   rt_signal_t *sig)
{
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return;
   rt_island_sig_t *owners = hash_get(mgr->sig_map, sig);
   for (rt_island_sig_t *s = owners; s != NULL; s = s->next_owner) {
      rt_island_t *isl = s->isl;
      if (isl->vhdl_core_mute != flag)
         continue;
      s->flags &= ~RT_ISIG_LAST_OUT_VALID;
      if (isl->act_on)
         island_act_info(isl)->all = true;
      island_mark_dirty(isl);
   }
}

bool rt_island_vhdl_sig_is_comb(rt_model_t *m, uint8_t *flag,
                                rt_signal_t *sig)
{
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return false;
   rt_island_sig_t *owners = hash_get(mgr->sig_map, sig);
   for (rt_island_sig_t *s = owners; s != NULL; s = s->next_owner) {
      if (s->isl->vhdl_core_mute == flag
          && (s->flags & RT_ISIG_COMB_WRITTEN) != 0)
         return true;
   }
   return false;
}

static inline bool island_mute_allowed(const uint8_t *f,
                                       const uint8_t *src_mute,
                                       const uint8_t *const *dst_mutes,
                                       unsigned n_dsts)
{
   if (f == NULL)
      return false;
   if (src_mute != NULL && f == src_mute)
      return true;
   for (unsigned i = 0; i < n_dsts; i++) {
      if (dst_mutes[i] != NULL && f == dst_mutes[i])
         return true;
   }
   return false;
}

static void island_input_watch_cb(uint64_t now, rt_signal_t *signal,
                                  rt_watch_t *watch, void *user);
static void island_clk_watch_cb(uint64_t now, rt_signal_t *signal,
                                rt_watch_t *watch, void *user);
static void island_rst_watch_cb(uint64_t now, rt_signal_t *signal,
                                rt_watch_t *watch, void *user);
static void island_super_clk_watch_cb(uint64_t now, rt_signal_t *signal,
                                      rt_watch_t *watch, void *user);
static void island_super_rst_watch_cb(uint64_t now, rt_signal_t *signal,
                                      rt_watch_t *watch, void *user);

bool rt_vhdl_island_watch_owned_by_mutes(const rt_watch_t *w,
                                         const uint8_t *src_mute,
                                         const uint8_t *const *dst_mutes,
                                         unsigned n_dsts)
{
   if (w == NULL || w->user_data == NULL)
      return false;
   if (w->fn == island_input_watch_cb) {
      const rt_island_sig_t *s = w->user_data;
      return s->isl != NULL
         && island_mute_allowed(s->isl->vhdl_core_mute, src_mute,
                                dst_mutes, n_dsts);
   }
   if (w->fn == island_clk_watch_cb || w->fn == island_rst_watch_cb) {
      const rt_island_domain_t *dom = w->user_data;
      return dom->isl != NULL
         && island_mute_allowed(dom->isl->vhdl_core_mute, src_mute,
                                dst_mutes, n_dsts);
   }
   if (w->fn == island_super_clk_watch_cb
       || w->fn == island_super_rst_watch_cb) {
      const rt_super_domain_t *sd = w->user_data;
      if (sd->n_doms == 0)
         return false;
      for (uint32_t d = 0; d < sd->n_doms; d++) {
         const rt_island_t *isl = sd->doms[d]->isl;
         if (isl == NULL
             || !island_mute_allowed(isl->vhdl_core_mute, src_mute,
                                     dst_mutes, n_dsts))
            return false;
      }
      return true;
   }
   return false;
}

static inline bool island_vhdl_clk_match(uint8_t old_v, uint8_t new_v,
                                         uint8_t edge_flags, bool is_std)
{
   const bool posedge = !!(edge_flags & RT_IEDGE_CLK_POSEDGE);
   if (edge_flags & RT_IEDGE_VHDL) {
      if (is_std) {
         if (posedge)
            return (old_v == 2u || old_v == 6u) && (new_v == 3u || new_v == 7u);
         else
            return (old_v == 3u || old_v == 7u) && (new_v == 2u || new_v == 6u);
      }
      else {
         if (posedge)
            return (old_v & 1u) == 0u && (new_v & 1u) == 1u;
         else
            return (old_v & 1u) == 1u && (new_v & 1u) == 0u;
      }
   }
   else {
      const uint8_t target = is_std ? (posedge ? 3u : 2u) : (posedge ? 1u : 0u);
      return old_v != new_v && new_v == target;
   }
}

static inline bool island_vhdl_rst_match(uint8_t cur, bool rst_posedge,
                                         bool is_std, bool two_state)
{
   if (is_std) {
      if (two_state) {
         const uint8_t sv = std_logic_to_sv(cur);
         const uint8_t bit = (sv == 1u) ? 1u : 0u;
         return rst_posedge ? (bit == 1u) : (bit == 0u);
      }
      const uint8_t target = rst_posedge ? 3u : 2u;
      return cur == target;
   }
   return rst_posedge ? ((cur & 1u) == 1u) : ((cur & 1u) == 0u);
}

__attribute__((noinline))
static void island_input_watch_cb(uint64_t now, rt_signal_t *signal,
                                  rt_watch_t *watch, void *user);

bool rt_island_is_input_watch(const rt_watch_t *w)
{
   return w != NULL && w->fn == island_input_watch_cb;
}

static inline bool island_wakeable_is_input_watch(const rt_wakeable_t *w)
{
   if (w == NULL || w->kind != W_WATCH)
      return false;
   const rt_watch_t *watch = container_of(w, rt_watch_t, wakeable);
   return watch->fn == island_input_watch_cb;
}

static island_wire_reason_t island_wake_reason(const rt_wakeable_t *w)
{
   if (w->kind == W_PROC)
      island_wire_obj_proc = container_of(w, rt_proc_t, wakeable)->name;
   return w->kind == W_WATCH ? WR_READER_WATCH : WR_READER_PROC;
}

static inline bool island_pending_has_ext_observer(void *pending)
{
   if (pending == NULL)
      return false;
   if (pointer_tag(pending) == 1) {
      const rt_wakeable_t *w = untag_pointer(pending, rt_wakeable_t);
      if (island_wakeable_is_input_watch(w))
         return false;
      return island_wr_yes(island_wake_reason(w));
   }
   const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
   for (unsigned j = 0; j < p->count; j++) {
      if (p->wake[j] != NULL && !island_wakeable_is_input_watch(p->wake[j]))
         return island_wr_yes(island_wake_reason(p->wake[j]));
   }
   return false;
}

static inline bool island_nexus_overlaps_sig(const rt_nexus_t *nx,
                                             const rt_island_sig_t *s)
{
   if (s->sig->shared.flags & SIG_F_PACKED)
      return true;
   const uint32_t s_lo = (uint32_t)s->sig_offset;
   const uint32_t s_hi = s_lo + s->width * s->nelems;
   const uint32_t n_sz = nx->size > 0 ? nx->size : 1u;
   const uint32_t n_lo = (uint32_t)(nx->offset / n_sz);
   const uint32_t n_hi = n_lo + nx->width;
   return n_hi > s_lo && n_lo < s_hi;
}

static bool island_sig_map_overlaps(const rt_island_mgr_t *mgr,
                                    const rt_signal_t *sig,
                                    uint32_t off, uint32_t width)
{
   for (rt_island_sig_t *own = hash_get(mgr->sig_map, sig);
        own != NULL; own = own->next_owner) {
      const uint32_t o_lo = (uint32_t)own->sig_offset;
      const uint32_t o_hi = o_lo + own->width * own->nelems;
      if (o_hi > off && o_lo < off + width)
         return true;
   }
   return false;
}

static island_wire_reason_t island_reader_mismatch(
   const rt_island_sig_t *src_s, const rt_island_sig_t *dst_s,
   const rt_signal_t *cur_sig, int32_t cur_off, bool exact_sig)
{
   if (dst_s->isl == src_s->isl)
      return WR_READER_SAME_ISL;
   if (exact_sig && dst_s->sig != cur_sig)
      return WR_READER_SIG;
   if (dst_s->sig_offset != cur_off)
      return WR_READER_OFFSET;
   if (dst_s->width != src_s->width
       || dst_s->nelems != src_s->nelems
       || dst_s->elem_size != src_s->elem_size)
      return WR_READER_SHAPE;
   if (((src_s->flags ^ dst_s->flags)
        & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9)) != 0)
      return WR_READER_REPR;
   return WR_NONE;
}

static inline bool island_vhdl_slice_ok(const rt_island_sig_t *s);

static bool island_pending_watch_matches(void *pending,
                                         const rt_island_sig_t *src_s,
                                         const rt_signal_t *cur_sig,
                                         uint32_t cur_off,
                                         uint32_t cur_width,
                                         bool *found_out)
{
   if (pending == NULL)
      return true;

   const uint32_t src_tot = src_s->width * src_s->nelems;
   rt_wakeable_t *one;
   rt_wakeable_t *const *wake;
   unsigned count;
   if (pointer_tag(pending) == 1) {
      one = untag_pointer(pending, rt_wakeable_t);
      wake = &one;
      count = 1;
   }
   else {
      const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
      wake = p->wake;
      count = p->count;
   }

   for (unsigned j = 0; j < count; j++) {
      const rt_wakeable_t *w = wake[j];
      if (w == NULL)
         continue;
      if (!island_wakeable_is_input_watch(w))
         return island_wr_no(island_wake_reason(w));
      const rt_watch_t *watch = container_of(w, rt_watch_t, wakeable);
      const rt_island_sig_t *dst_s = watch->user_data;
      island_wire_obj_sig = dst_s->sig;
      const island_wire_reason_t why =
         island_reader_mismatch(src_s, dst_s, cur_sig, (int32_t)cur_off, true);
      if (why != WR_NONE || cur_width != src_tot) {
         if (island_vhdl_slice_ok(src_s) && island_vhdl_slice_ok(dst_s)
             && dst_s->isl != src_s->isl
             && dst_s->sig == cur_sig
             && ((src_s->flags ^ dst_s->flags)
                 & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9
                    | RT_ISIG_STD_LOGIC_ELEM)) == 0
             && dst_s->sig_offset >= 0) {
            const uint32_t d_lo = (uint32_t)dst_s->sig_offset;
            const uint32_t d_hi = d_lo + dst_s->width;
            const uint32_t ov_lo = MAX(cur_off, d_lo);
            const uint32_t ov_hi = MIN(cur_off + cur_width, d_hi);
            if (ov_lo < ov_hi) {
               *found_out = true;
               continue;
            }
         }
         return island_wr_no(why != WR_NONE ? why : WR_READER_OFFSET);
      }
      *found_out = true;
   }
   return true;
}

static bool island_nexus_port_observed(const rt_nexus_t *nx,
                                       const rt_island_sig_t *src_s,
                                       bool *found_watch,
                                       unsigned depth)
{
   if (nx->outputs == NULL)
      return false;
   if (depth >= 4)
      return island_wr_yes(WR_PORT_DEPTH);

   const rt_island_mgr_t *mgr = src_s->isl->mgr;
   const uint32_t total = src_s->width * src_s->nelems;
   const bool allow_slice = island_vhdl_slice_ok(src_s);
   if (nx->size != src_s->elem_size || (!allow_slice && nx->width != total))
      return island_wr_yes(WR_SRC_SLICE);

   for (const rt_source_t *o = nx->outputs; o != NULL; o = o->chain_output) {
      if (o->tag != SOURCE_PORT)
         return island_wr_yes(WR_PORT_KIND);
      const rt_nexus_t *dst_nx = o->u.port.output;
      if (dst_nx == NULL || dst_nx->signal == NULL)
         return island_wr_yes(WR_PORT_KIND);
      island_wire_obj_sig = dst_nx->signal;
      if (dst_nx->n_sources != 1)
         return island_wr_yes(WR_DST_SOURCES);
      if (dst_nx->flags & (NET_F_FORCED | NET_F_INOUT))
         return island_wr_yes(WR_DST_FORCED);
      if (dst_nx->width != nx->width || dst_nx->size != nx->size)
         return island_wr_yes(WR_DST_SLICE);
      const rt_signal_t *dst_sig = dst_nx->signal;
      if (dst_sig->resolution != NULL && !(dst_nx->flags & NET_F_R_IDENT))
         return island_wr_yes(WR_DST_RESOLVED);
      if (dst_sig->shared.flags & SIG_F_PACKED)
         return island_wr_yes(WR_DST_PACKED);
      if (dst_sig->shared.flags & (SIG_F_POLL_WATCHED | SIG_F_EXT_READ))
         return island_wr_yes(WR_DST_POLL_EXT);
      const uint32_t dst_off = (uint32_t)(dst_nx->offset / dst_nx->size);
      if (island_sig_map_overlaps(mgr, dst_sig, dst_off, dst_nx->width))
         return island_wr_yes(WR_DST_ISLAND_OWNED);

      bool local_found = false;
      if (!island_pending_watch_matches(dst_nx->pending, src_s,
                                        dst_sig, dst_off, dst_nx->width,
                                        &local_found))
         return true;   // reason set by the matcher

      bool sub_found = false;
      if (dst_nx->outputs != NULL) {
         if (island_nexus_port_observed(dst_nx, src_s, &sub_found, depth + 1))
            return true;
      }

      if (!local_found && !sub_found)
         return island_wr_yes(WR_DST_NO_READER);
      *found_watch = true;
   }
   return false;
}

static inline bool island_sig_observed(const rt_island_sig_t *s)
{
   const rt_signal_t *sig = s->sig;
   island_wire_obj_sig = NULL;
   island_wire_obj_proc = NULL;
   if (sig->shared.flags & SIG_F_POLL_WATCHED)
      return island_wr_yes(WR_POLL);
   if (sig->shared.flags & SIG_F_EXT_READ)
      return island_wr_yes(WR_EXT_READ);
   const uint32_t total = s->width * s->nelems;
   const uint32_t s_lo = (uint32_t)s->sig_offset;
   const uint32_t s_hi = s_lo + total;
   const bool allow_slice = island_vhdl_slice_ok(s) && s->sig_offset >= 0;
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
      if (!island_nexus_overlaps_sig(nx, s))
         continue;
      if (nx->outputs != NULL) {
         if (sig->shared.flags & SIG_F_PACKED)
            return island_wr_yes(WR_PACKED);
         if (nx->size != s->elem_size
             || nx->width != total
             || (uint32_t)(nx->offset / nx->size) != s_lo) {
            if (!allow_slice || nx->size != 1)
               return island_wr_yes(WR_SRC_SLICE);
            const uint32_t nx_lo = (uint32_t)(nx->offset / nx->size);
            const uint32_t nx_hi = nx_lo + nx->width;
            if (nx_lo < s_lo || nx_hi > s_hi)
               return island_wr_yes(WR_SRC_SLICE);
         }
         bool found_port_watch = false;
         if (island_nexus_port_observed(nx, s, &found_port_watch, 0))
            return true;   // reason set by the port walk
         if (!found_port_watch)
            return island_wr_yes(WR_DST_NO_READER);
      }
      if (island_pending_has_ext_observer(nx->pending))
         return true;
   }
   return false;
}

// Island objects made at elaboration (rt_island_t, its signal and domain
// tables, small states, descriptors, clusters) come from 2 MB chunks
// backed by transparent huge pages where the system has them instead of
// thousands of small heap blocks: an evaluation pass then touches a few
// large pages and far fewer TLB entries.  The chunks live until the
// manager is freed; objects made after the first reset (rebuilds when an
// observer attaches or a force is added) and large ones use the heap, so
// a long run cannot grow the arena.  Off under ASan so every object keeps
// its own red zones, and with NVC_ISLAND_ARENA=0.
#define ISLAND_ARENA_CHUNK    (2u << 20)
#define ISLAND_ARENA_MAX_OBJ  (64u << 10)

static void *island_arena_alloc(rt_island_mgr_t *mgr, size_t bytes)
{
   bytes = ALIGN_UP(MAX(bytes, 1u), 64u);
   if (!mgr->arena_on || mgr->reset_done || bytes > ISLAND_ARENA_MAX_OBJ)
      return NULL;

   if (mgr->arena_next == NULL || mgr->arena_next + bytes > mgr->arena_end) {
      uint8_t *chunk = map_huge_pages(ISLAND_ARENA_CHUNK, ISLAND_ARENA_CHUNK);
      APUSH(mgr->arena_chunks, chunk);
      mgr->arena_next = chunk;
      mgr->arena_end = chunk + ISLAND_ARENA_CHUNK;
   }

   void *p = mgr->arena_next;
   mgr->arena_next += bytes;
   return p;   // Fresh pages are zero
}

static bool island_in_arena(const rt_island_mgr_t *mgr, const void *p)
{
   for (unsigned i = 0; i < mgr->arena_chunks.count; i++) {
      const uint8_t *c = mgr->arena_chunks.items[i];
      if ((const uint8_t *)p >= c && (const uint8_t *)p < c + ISLAND_ARENA_CHUNK)
         return true;
   }
   return false;
}

// Zeroed array from the arena or the heap
static void *island_acalloc(rt_island_mgr_t *mgr, size_t n, size_t size)
{
   void *p = island_arena_alloc(mgr, n * size);
   return p != NULL ? p : xcalloc_array(n, size);
}

static void island_afree(rt_island_mgr_t *mgr, void *p)
{
   if (p != NULL && !island_in_arena(mgr, p))
      free(p);
}

// A big island state is mapped rather than allocated and cleared: the
// pages are only committed as they are written, so that the islands of
// large memories do not hold their (still unwritten) states and the kernel
// copies of the same memories at once (see island_mem_release_early)
typedef struct _island_big_state {
   void   *ptr;
   size_t  bytes;
} island_big_state_t;

#define ISLAND_BIG_STATE (1u << 20)

static int island_memrel_mode(void);

// Zeroed island state, 64-byte aligned
static void *island_state_alloc(rt_island_mgr_t *mgr, size_t bytes,
                                const char *what)
{
   void *buf = island_arena_alloc(mgr, bytes);
   if (buf != NULL)
      return buf;
#if defined __linux__ && !ASAN_ENABLED
   if (bytes >= ISLAND_BIG_STATE && island_memrel_mode() != 0) {
      buf = nvc_memalign(64, bytes);
      const island_big_state_t big = { buf, bytes };
      APUSH(mgr->big_states, big);
      return buf;
   }
#endif
#ifdef __MINGW32__
   buf = _aligned_malloc(bytes, 64);
   if (buf == NULL)
      fatal("failed to allocate %zu bytes for %s", bytes, what);
#else
   if (posix_memalign(&buf, 64, bytes) != 0)
      fatal("failed to allocate %zu bytes for %s", bytes, what);
#endif
   memset(buf, 0, bytes);
   return buf;
}

static void island_state_free(rt_island_mgr_t *mgr, void *p)
{
   if (p == NULL || island_in_arena(mgr, p))
      return;
   for (unsigned i = 0; i < mgr->big_states.count; i++) {
      if (mgr->big_states.items[i].ptr == p) {
         nvc_munmap(p, mgr->big_states.items[i].bytes);
         mgr->big_states.items[i] = mgr->big_states.items[--mgr->big_states.count];
         return;
      }
   }
#ifdef __MINGW32__
   _aligned_free(p);
#else
   free(p);
#endif
}

static void island_arena_free(rt_island_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->arena_chunks.count; i++)
      nvc_munmap(mgr->arena_chunks.items[i], ISLAND_ARENA_CHUNK);
   ACLEAR(mgr->arena_chunks);
   mgr->arena_next = mgr->arena_end = NULL;
}

static void island_add_obs_sig(rt_island_t *isl, uint32_t sig_idx)
{
   for (uint32_t i = 0; i < isl->n_obs_sigs; i++) {
      if (isl->obs_sigs[i] == sig_idx)
         return;
   }
   if (isl->n_obs_sigs == isl->cap_obs_sigs) {
      isl->cap_obs_sigs = MAX(isl->cap_obs_sigs * 2u, 8u);
      isl->obs_sigs = xrealloc_array(isl->obs_sigs, isl->cap_obs_sigs,
                                     sizeof(uint32_t));
   }
   isl->obs_sigs[isl->n_obs_sigs++] = sig_idx;
}

static void island_refresh_ext_out_descs(rt_island_t *isl)
{
   island_afree(isl->mgr, isl->ext_out_descs);
   free(isl->ext_out_word_idx);
   free(isl->ext_out_mask);
   free(isl->ext_out_always_mask);
   free(isl->ext_out_map);
   isl->ext_out_descs = NULL;
   isl->ext_out_word_idx = NULL;
   isl->ext_out_mask = NULL;
   isl->ext_out_always_mask = NULL;
   isl->ext_out_map = NULL;
   isl->n_ext_out_descs = 0;
   isl->n_ext_out_words = 0;
   isl->ext_out_always_full = false;
   isl->ext_out_force_full = true;
   isl->act_wbits_used = (isl->fb_mask != NULL);
   if (isl->n_ext_out_sigs == 0)
      return;

   isl->ext_out_descs = island_acalloc(isl->mgr, isl->n_ext_out_sigs,
                                       sizeof(rt_island_ext_out_desc_t));
   uint32_t max_word = 0, n_comb_ext = 0, comb_ext_bytes = 0;
   bool any_always = false;
   for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++) {
      const uint32_t sidx = isl->ext_out_sigs[j];
      const rt_island_sig_t *os = &(isl->sigs[sidx]);
      rt_island_ext_out_desc_t *ed = &(isl->ext_out_descs[j]);
      ed->sig_idx = sidx;
      if (isl->is_vhdl) {
         const uint32_t w = (sidx >> 6) + 1u;
         if (w > max_word)
            max_word = w;
         if (os->ext_write_watch != NULL || (os->flags & RT_ISIG_PRUNED))
            isl->ext_out_always_full = true;
         else if ((os->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
                  == (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT)
                  && !(os->flags & RT_ISIG_FF_WRITTEN)) {
            n_comb_ext++;
            comb_ext_bytes += os->width * os->nelems * os->elem_size;
         }
         else
            any_always = true;
      }
      if ((os->flags & (RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9 | RT_ISIG_PRUNED))
          == (RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9)
          && os->sig != NULL
          && !(os->sig->shared.flags & SIG_F_PACKED)) {
         const size_t elem_sz = os->elem_size;
         ed->src    = isl->state + os->a_off;
         ed->cur    = os->sig->shared.data + (size_t)os->sig_offset * elem_sz;
         ed->nbytes = os->width * os->nelems * os->elem_size;
      }
      else if ((os->flags & (RT_ISIG_VHDL | RT_ISIG_TWO_STATE
                             | RT_ISIG_STD_LOGIC9 | RT_ISIG_SOLE_OWNER
                             | RT_ISIG_PRUNED | RT_ISIG_SPEC_ROWF))
               == (RT_ISIG_VHDL | RT_ISIG_TWO_STATE | RT_ISIG_SOLE_OWNER)
               && os->nwords * os->nelems == 1
               && isl->mgr->fast && os->sig != NULL
               && !(os->sig->shared.flags & SIG_F_PACKED)) {
         // The static part of island_out_memo_ok holds
         ed->word = (const uint64_t *)(isl->state + os->a_off);
      }
   }
   isl->n_ext_out_descs = isl->n_ext_out_sigs;
   if (isl->is_vhdl && !isl->ext_out_always_full && max_word > 0
       && (n_comb_ext >= RT_ISLAND_EXT_OUT_ACT_MIN
           || (isl->fb_mask != NULL
               && (n_comb_ext >= 8u || comb_ext_bytes >= 64u)))) {
      uint64_t *tmp_mask LOCAL = xcalloc_array(max_word, sizeof(uint64_t));
      uint64_t *tmp_always LOCAL = any_always
         ? xcalloc_array(max_word, sizeof(uint64_t)) : NULL;
      isl->ext_out_map = xmalloc_array(isl->nsigs, sizeof(uint32_t));
      for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++) {
         const uint32_t sidx = isl->ext_out_sigs[j];
         const rt_island_sig_t *os = &(isl->sigs[sidx]);
         const uint64_t bit = UINT64_C(1) << (sidx & 63u);
         tmp_mask[sidx >> 6] |= bit;
         if (any_always
             && ((os->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
                 != (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT)
                 || (os->flags & RT_ISIG_FF_WRITTEN)))
            tmp_always[sidx >> 6] |= bit;
         isl->ext_out_map[sidx] = j;
      }
      uint32_t n_compact = 0;
      for (uint32_t w = 0; w < max_word; w++) {
         if (tmp_mask[w] != 0)
            n_compact++;
      }
      isl->n_ext_out_words = n_compact;
      isl->ext_out_word_idx = xmalloc_array(n_compact, sizeof(uint32_t));
      isl->ext_out_mask = xmalloc_array(n_compact, sizeof(uint64_t));
      if (any_always)
         isl->ext_out_always_mask = xmalloc_array(n_compact, sizeof(uint64_t));
      uint32_t c = 0;
      for (uint32_t w = 0; w < max_word; w++) {
         if (tmp_mask[w] == 0)
            continue;
         isl->ext_out_word_idx[c] = w;
         isl->ext_out_mask[c] = tmp_mask[w];
         if (any_always)
            isl->ext_out_always_mask[c] = tmp_always[w];
         c++;
      }
      isl->act_wbits_used = true;
   }
}

static void island_add_ext_out_sig(rt_island_t *isl, uint32_t sig_idx)
{
   for (uint32_t i = 0; i < isl->n_ext_out_sigs; i++) {
      if (isl->ext_out_sigs[i] == sig_idx) {
         island_refresh_ext_out_descs(isl);
         return;
      }
   }
   isl->ext_out_sigs = xrealloc_array(isl->ext_out_sigs,
                                      isl->n_ext_out_sigs + 1u,
                                      sizeof(uint32_t));
   isl->ext_out_sigs[isl->n_ext_out_sigs++] = sig_idx;
   island_refresh_ext_out_descs(isl);
}

static void island_add_comb_flush_sig(rt_island_t *isl,
                                      const rt_island_sig_t *s)
{
   if (!(s->flags & RT_ISIG_COMB_WRITTEN))
      return;
   if (s->flags & RT_ISIG_OUT) {
      if (isl->mgr->hier_built)
         island_add_ext_out_sig(isl, s->sig_idx);
   }
   else
      island_add_obs_sig(isl, s->sig_idx);
}

static void island_snapshot_shadows_slow(rt_island_t *isl, uint64_t now)
{
   isl->shadow_step = now;
   if (isl->shadow_state == NULL)
      return;
   const uint8_t *src = isl->state;
   uint8_t *dst = isl->shadow_state;
   const uint32_t n = isl->n_shadow_copies;
   const rt_island_shadow_copy_t *sc = isl->shadow_copies;
   for (uint32_t i = 0; i < n; i++, sc++) {
      memcpy(dst + sc->dst_a, src + sc->src_a, sc->bytes);
      if (sc->src_b != UINT32_MAX)
         memcpy(dst + sc->dst_b, src + sc->src_b, sc->bytes);
   }
}

static inline void island_snapshot_shadows(rt_island_t *isl)
{
   if (unlikely(isl->shadow_state != NULL)) {
      const uint64_t now = model_now(isl->model, NULL);
      if (unlikely(isl->shadow_step != now))
         island_snapshot_shadows_slow(isl, now);
   }
}

static inline uint8_t island_ccone_read_state_bit(const rt_island_t *isl,
                                                  uint32_t sig_idx)
{
   const rt_island_sig_t *s = &(isl->sigs[sig_idx]);
   const uint64_t a = *(const uint64_t *)(isl->state + s->a_off) & 1u;
   const uint64_t b = (s->flags & RT_ISIG_TWO_STATE)
      ? 0u : (*(const uint64_t *)(isl->state + s->b_off) & 1u);
   return (uint8_t)(a | (b << 1));
}

static __thread jit_scalar_t *island_batch_args = NULL;

static inline uint8_t island_ccone_eval_dis(jit_t *jit, rt_island_t *isl,
                                            rt_island_ccone_t *cc)
{
   tlab_t null_tlab = jit_null_tlab(jit);
   jit_scalar_t result = { .integer = 0 };
   if (likely(cc->dis_eval_fn != NULL && island_batch_args != NULL)) {
      jit_scalar_t *args = island_batch_args;
      args[0].pointer = isl->inst_ctx;
      args[1].pointer = isl->state;
      (*cc->dis_eval_fn)(cc->dis_eval_func, NULL, args, &null_tlab);
      result = args[0];
   }
   else {
      jit_scalar_t p1 = { .pointer = isl->inst_ctx };
      jit_scalar_t p2 = { .pointer = isl->state };
      if (!jit_fastcall(jit, cc->dis_eval_handle, &result, p1, p2, &null_tlab))
         return 0;
      cc->dis_eval_func = jit_try_resolve_native(jit, cc->dis_eval_handle,
                                                 &cc->dis_eval_fn);
   }
   return result.integer != 0 ? 1u : 0u;
}

static inline void island_mark_dis_check(rt_island_t *isl)
{
   if (!isl->in_dis_check_q) {
      isl->in_dis_check_q = true;
      APUSH(isl->mgr->dis_check_q, isl);
   }
}

__attribute__((noinline))
static void island_ccone_note_dis_val(rt_island_t *isl, uint32_t sig_idx,
                                      uint8_t sv_bit)
{
   for (uint32_t c = 0; c < isl->n_ccones; c++) {
      rt_island_ccone_t *cc = &(isl->ccones[c]);
      if (cc->dis_sig_idx != (int32_t)sig_idx || !cc->dis_probed)
         continue;
      const uint8_t cur_dis = (cc->dis_truth >> (sv_bit & 3u)) & 1u;
      if (cur_dis != cc->prev_dis) {
         cc->prev_dis = cur_dis;
         if (cur_dis)
            cc->sticky_disable = 1;
      }
   }
}

__attribute__((noinline))
static void island_ccone_check_dis_sigs(rt_island_t *isl)
{
   jit_t *jit = NULL;
   for (uint32_t c = 0; c < isl->n_ccones; c++) {
      rt_island_ccone_t *cc = &(isl->ccones[c]);
      if (cc->dis_sig_idx >= 0) {
         if (!cc->dis_probed)
            continue;
         const uint8_t sv_bit =
            island_ccone_read_state_bit(isl, (uint32_t)cc->dis_sig_idx);
         const uint8_t cur_dis = (cc->dis_truth >> sv_bit) & 1u;
         if (cur_dis != cc->prev_dis) {
            cc->prev_dis = cur_dis;
            if (cur_dis)
               cc->sticky_disable = 1;
         }
      }
      else if (cc->dis_eval_handle != JIT_HANDLE_INVALID) {
         if (jit == NULL)
            jit = rt_island_model_jit(isl->model);
         const uint8_t cur_dis = island_ccone_eval_dis(jit, isl, cc);
         if (cur_dis != cc->prev_dis) {
            cc->prev_dis = cur_dis;
            if (cur_dis)
               cc->sticky_disable = 1;
         }
      }
   }
}

static void island_hold_input(rt_island_t *isl, const rt_island_sig_t *s);

static void island_input_dirty(rt_island_t *isl, const rt_island_sig_t *s)
{
   if (island_vhdl_muted(isl))
      return;
   if (unlikely(isl->n_holds > 0))
      island_hold_input(isl, s);
   island_mark_in_dirty(isl, s->in_idx);
   isl->has_dirty_inputs = true;
   if (unlikely(isl->shadow_state != NULL && !isl->in_dirty_shadow_in_q)) {
      isl->in_dirty_shadow_in_q = true;
      APUSH(isl->mgr->dirty_shadow_in_q, isl);
   }
   if (isl->cluster != NULL) {
      rt_super_island_t *cl = isl->cluster;
      cl->has_dirty_inputs = true;
      if (!isl->in_cl_dirty_in) {
         isl->in_cl_dirty_in = true;
         cl->dirty_in_list[cl->n_dirty_in++] = isl;
      }
   }
}

__attribute__((noinline))
static void island_comb_report_note_input_evt(rt_island_t *isl,
                                              uint32_t sig_idx)
{
   if (isl->state == NULL)
      return;
   for (uint32_t r = 0; r < isl->n_comb_reports; r++) {
      const rt_island_report_t *rep = &(isl->comb_reports[r]);
      if (rep->guard_off == 0)
         continue;
      uint64_t *gw = (uint64_t *)(isl->state + rep->guard_off);
      if (*gw != 1u)
         continue;
      for (uint32_t j = 0; j < rep->n_read_sigs; j++) {
         if (rep->read_sigs[j] == sig_idx) {
            *gw = 0u;
            break;
         }
      }
   }
}

void rt_island_input_watch_inline(rt_model_t *m, void *user, bool defer_comb)
{
   rt_island_sig_t *s = user;
   rt_island_t *isl = s->isl;
   WSTAT_COUNT(s, 0);
   if (unlikely(isl->has_ccone_dis) && s->sig != NULL)
      island_ccone_note_dis_val(isl, s->sig_idx,
                                island_read_sv_bit(s->sig, s->sig_offset));
   if (unlikely(s->flags & RT_ISIG_ARM_EVT) && model_now(m, NULL) > 0) {
      // An always @(...) block waiting for this input runs even when the
      // value changes back before the island is evaluated (a variable
      // assigned twice by a process outside the island).  Not at time
      // zero: the drivers of the nets an island reads may be evaluated
      // only then (island_eligible_sv_reset), changing z to x where without
      // islands the value was already x (island_layout_arm)
      *(uint64_t *)(isl->state + s->a_off - 8) = 1;
   }
   const bool dis_expr_hit = unlikely(s->is_ccone_dis && isl->has_ccone_dis_expr);
   if (unlikely(defer_comb) && !isl->is_vhdl && isl->ndomains != 0) {
      unsigned deltas = 0;
      const uint64_t now = model_now(m, &deltas);
      if (likely(now > 0 || deltas > 0)) {
         // A blocking assignment of a process outside the island, in the
         // process phase of this delta cycle: the flip-flops sampled at the
         // end of it see the old value, as the processes they replace do
         // (the nets, continuous assignments and ports behind the input
         // update in the next delta cycle).  An island without flip-flops
         // only reads its inputs when its combinational code runs, which is
         // deferred below.
         if (!s->in_defer_in) {
            s->in_defer_in = true;
            APUSH(isl->mgr->defer_in_q, s);
         }
         if ((s->flags & RT_ISIG_COMB_READ) || dis_expr_hit)
            rt_island_request_delta(m);
         return;
      }
      // At time-zero delta 0 (e.g. --2state-time0 always @* blocks),
      // non-island processes see blocking deposits immediately in the
      // same delta as reset-triggered FF edges.
      defer_comb = false;
   }
   island_input_dirty(isl, s);
   if (dis_expr_hit) {
      if (unlikely(defer_comb)) {
         APUSH(isl->mgr->defer_dis_q, isl);
         rt_island_request_delta(m);
      }
      else
         island_mark_dis_check(isl);
   }
   if (s->flags & RT_ISIG_COMB_READ) {
      if (unlikely(s->is_comb_rep_read && isl->n_comb_reports > 0))
         island_comb_report_note_input_evt(isl, s->sig_idx);
      if (unlikely(defer_comb)) {
         if (!isl->in_defer_dirty) {
            isl->in_defer_dirty = true;
            APUSH(isl->mgr->defer_dirty_q, isl);
         }
         rt_island_request_delta(m);
      }
      else
         island_mark_dirty(isl);
   }
}

static void island_apply_direct_outs(rt_island_t *isl);
static inline void island_sync_in_desc(rt_island_t *isl,
                                       const rt_island_in_desc_t *d, bool act);
static void island_apply_deferred_puts(rt_island_mgr_t *mgr);
static void island_spec_tick(rt_island_mgr_t *mgr);
static void island_spec_reset(rt_island_mgr_t *mgr);
static void island_spec_pin_sig(rt_island_mgr_t *mgr, rt_signal_t *sig,
                                rt_island_deopt_t why);
static void island_init_act(rt_island_t *isl);
static void island_act_report(rt_island_mgr_t *mgr);

static void island_activate_direct_pub(rt_island_mgr_t *mgr);
static void island_activate_clk_elide(rt_island_mgr_t *mgr);

void rt_island_promote_deferred(rt_island_mgr_t *mgr)
{
   if (unlikely(mgr->pub_pending))
      island_activate_direct_pub(mgr);

   if (unlikely(mgr->clk_elide_pending))
      island_activate_clk_elide(mgr);

   if (unlikely(mgr->defer_put_q.count > 0))
      island_apply_deferred_puts(mgr);

   if (unlikely(mgr->spec_on))
      island_spec_tick(mgr);

   if (unlikely(mgr->defer_direct_q.count > 0)) {
      // Direct comb wires out of VHDL islands deliver their value one delta
      // after the source island ran, like the signal they replace
      const unsigned nd = mgr->defer_direct_q.count;
      for (unsigned i = 0; i < nd; i++) {
         rt_island_t *isl = mgr->defer_direct_q.items[i];
         isl->in_defer_direct = false;
         if (island_vhdl_muted(isl))
            continue;
         island_apply_direct_outs(isl);
      }
      mgr->defer_direct_q.count = 0;
   }

   if (unlikely(mgr->defer_in_q.count > 0)) {
      // Inputs of SV islands deposited by blocking assignments in the
      // previous delta cycle
      const unsigned ni = mgr->defer_in_q.count;
      for (unsigned i = 0; i < ni; i++) {
         rt_island_sig_t *s = mgr->defer_in_q.items[i];
         s->in_defer_in = false;
         rt_island_t *isl = s->isl;
         if (island_vhdl_muted(isl))
            continue;
         // The value now, before the processes of this delta cycle run
         if (likely(isl->in_descs != NULL))
            island_sync_in_desc(isl, &(isl->in_descs[s->in_idx]), isl->act_on);
         else
            island_input_dirty(isl, s);
         if (s->flags & RT_ISIG_COMB_READ) {
            if (unlikely(s->is_comb_rep_read && isl->n_comb_reports > 0))
               island_comb_report_note_input_evt(isl, s->sig_idx);
            island_mark_dirty(s->isl);
         }
         if (unlikely(s->is_ccone_dis && isl->has_ccone_dis_expr))
            island_mark_dis_check(isl);
      }
      mgr->defer_in_q.count = 0;
   }

   if (unlikely(mgr->defer_dis_q.count > 0)) {
      const unsigned nd = mgr->defer_dis_q.count;
      for (unsigned i = 0; i < nd; i++)
         island_mark_dis_check(mgr->defer_dis_q.items[i]);
      mgr->defer_dis_q.count = 0;
   }

   if (likely(mgr->defer_dirty_q.count == 0))
      return;
   const unsigned n = mgr->defer_dirty_q.count;
   for (unsigned i = 0; i < n; i++) {
      rt_island_t *isl = mgr->defer_dirty_q.items[i];
      isl->in_defer_dirty = false;
      if (island_vhdl_muted(isl))
         continue;
      island_mark_dirty(isl);
   }
   mgr->defer_dirty_q.count = 0;
}

static void island_input_watch_cb(uint64_t now, rt_signal_t *signal,
                                  rt_watch_t *watch, void *user)
{
   (void)now;
   (void)signal;
   (void)watch;
   rt_island_sig_t *s = user;
   rt_island_input_watch_inline(s->isl->model, user, false);
}

static inline bool island_sv_edge_armed(rt_island_mgr_t *mgr,
                                        const rt_signal_t *sig, uint64_t now,
                                        bool *reset_edge)
{
   // Verilog always @(posedge/negedge ...) processes enter their first
   // event control during delta 0 (now == 0, iteration == 0), so signal
   // updates delivered in the 0ms+0 signal-update phase (e.g. VPI
   // cbStartOfSimulation deposits) must not trigger SV edge domains,
   // whereas signals driven during model_reset() (init events or
   // rt_island_eval_sv_reset()) and delta-0 deposits (iteration >= 1) do.
   if (*reset_edge) {
      *reset_edge = false;
      return true;
   }
   if (likely(now > 0))
      return true;
   unsigned deltas = 0;
   (void)model_now(mgr->model, &deltas);
   if (deltas > 0)
      return true;
   return rt_model_has_init_event(mgr->model, sig);
}

static inline void island_sdom_enqueue_sample(rt_island_mgr_t *mgr,
                                              rt_super_domain_t *sdom)
{
   if (sdom->in_sample_q)
      return;
   sdom->in_sample_q = true;
   APUSH(mgr->super_sample_q, sdom);
   if (sdom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT)) {
      for (uint32_t c = 0; c < sdom->n_clusters; c++)
         sdom->clusters[c]->pending_vhdl_ff++;
      for (uint32_t s = 0; s < sdom->n_solo_islands; s++)
         sdom->solo_islands[s]->pending_vhdl_ff++;
   }
}

static inline void island_sdom_dequeue_sample(rt_super_domain_t *sdom)
{
   assert(sdom->in_sample_q);
   sdom->in_sample_q = false;
   if (sdom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT)) {
      for (uint32_t c = 0; c < sdom->n_clusters; c++) {
         assert(sdom->clusters[c]->pending_vhdl_ff > 0);
         sdom->clusters[c]->pending_vhdl_ff--;
      }
      for (uint32_t s = 0; s < sdom->n_solo_islands; s++) {
         assert(sdom->solo_islands[s]->pending_vhdl_ff > 0);
         sdom->solo_islands[s]->pending_vhdl_ff--;
      }
   }
}

static inline void island_dom_enqueue_sample(rt_island_mgr_t *mgr,
                                             rt_island_domain_t *dom)
{
   if (dom->in_sample_q)
      return;
   dom->in_sample_q = true;
   APUSH(mgr->ff_sample_q, dom);
   if (dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT)) {
      rt_island_t *isl = dom->isl;
      isl->pending_vhdl_ff++;
      if (isl->cluster != NULL)
         isl->cluster->pending_vhdl_ff++;
   }
}

static inline void island_dom_dequeue_sample(rt_island_domain_t *dom)
{
   assert(dom->in_sample_q);
   dom->in_sample_q = false;
   if (dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT)) {
      rt_island_t *isl = dom->isl;
      assert(isl->pending_vhdl_ff > 0);
      isl->pending_vhdl_ff--;
      if (isl->cluster != NULL) {
         assert(isl->cluster->pending_vhdl_ff > 0);
         isl->cluster->pending_vhdl_ff--;
      }
   }
}

// A super-domain of a dissolved clock copy group (island_clk_group_dissolve)
// with a callback pending samples its former domains once
static inline void island_sdom_hit(rt_island_mgr_t *mgr,
                                   rt_super_domain_t *sdom)
{
   if (likely(sdom->n_doms > 0))
      island_sdom_enqueue_sample(mgr, sdom);
   else {
      for (uint32_t i = 0; i < sdom->n_orphans; i++)
         island_dom_enqueue_sample(mgr, sdom->doms[i]);
      sdom->n_orphans = 0;
   }
}

static void island_super_clk_watch_cb(uint64_t now, rt_signal_t *signal,
                                      rt_watch_t *watch, void *user)
{
   if (unlikely(island_wstats_on))
      __atomic_fetch_add(&island_wstat_sclk_cb, 1, __ATOMIC_RELAXED);
   rt_super_domain_t *sdom = user;
   const bool is_vhdl = !!(sdom->edge_flags
                           & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
   bool hit;
   if (is_vhdl) {
      const uint8_t cur = island_read_raw_bit(sdom->clk_sig,
                                              sdom->clk_sig_offset);
      if (unlikely(island_sdom_all_muted(sdom))) {
         sdom->prev_clk = cur;
         return;
      }
      const rt_island_domain_t *d0 = sdom->doms[0];
      const rt_island_sig_t *cs0 = &(d0->isl->sigs[d0->clk_sig_idx]);
      const bool is_std = island_sig_is_std(sdom->clk_sig, cs0->flags);
      hit = island_vhdl_clk_match(sdom->prev_clk, cur, sdom->edge_flags,
                                  is_std);
      sdom->prev_clk = cur;
   }
   else {
      const uint8_t cur = island_read_sv_bit(sdom->clk_sig,
                                             sdom->clk_sig_offset);
      hit = island_sv_edge_armed(sdom->mgr, sdom->clk_sig, now,
                                 &sdom->reset_clk_edge)
         && island_edge_match(sdom->prev_clk, cur, sdom->clk_posedge);
      sdom->prev_clk = cur;
   }
   if (hit)
      island_sdom_hit(sdom->mgr, sdom);
}

static void island_super_rst_watch_cb(uint64_t now, rt_signal_t *signal,
                                      rt_watch_t *watch, void *user)
{
   if (unlikely(island_wstats_on))
      __atomic_fetch_add(&island_wstat_srst_cb, 1, __ATOMIC_RELAXED);
   rt_super_domain_t *sdom = user;
   bool hit;
   if (sdom->edge_flags & RT_IEDGE_RST_LEVEL) {
      const uint8_t cur = island_read_raw_bit(sdom->rst_sig,
                                              sdom->rst_sig_offset);
      if (unlikely(sdom->vhdl_rst_skip)) {
         sdom->vhdl_rst_skip = false;
         sdom->prev_rst = cur;
         return;
      }
      if (unlikely(island_sdom_all_muted(sdom))) {
         sdom->prev_rst = cur;
         return;
      }
      const rt_island_domain_t *d0 = sdom->doms[0];
      const rt_island_sig_t *rs0 = &(d0->isl->sigs[d0->rst_sig_idx]);
      const bool is_std = island_sig_is_std(sdom->rst_sig, rs0->flags);
      const bool two_state = (rs0->flags & (RT_ISIG_TWO_STATE | RT_ISIG_SPEC_A))
         == RT_ISIG_TWO_STATE;
      hit = island_vhdl_rst_match(cur, sdom->rst_posedge, is_std, two_state);
      sdom->prev_rst = cur;
   }
   else {
      const uint8_t cur = island_read_sv_bit(sdom->rst_sig,
                                             sdom->rst_sig_offset);
      hit = island_sv_edge_armed(sdom->mgr, sdom->rst_sig, now,
                                 &sdom->reset_rst_edge)
         && island_edge_match(sdom->prev_rst, cur, sdom->rst_posedge);
      sdom->prev_rst = cur;
   }
   if (hit)
      island_sdom_hit(sdom->mgr, sdom);
}

static inline int32_t dom_clk_off(const rt_island_domain_t *dom,
                                  const rt_island_sig_t *cs)
{
   return cs->sig_offset + (int32_t)dom->clk_bit;
}

static inline int32_t dom_rst_off(const rt_island_domain_t *dom,
                                  const rt_island_sig_t *rs)
{
   return rs->sig_offset + (int32_t)dom->rst_bit;
}

static void island_clk_watch_cb(uint64_t now, rt_signal_t *signal,
                                rt_watch_t *watch, void *user)
{
   if (unlikely(island_wstats_on))
      __atomic_fetch_add(&island_wstat_clk_cb, 1, __ATOMIC_RELAXED);
   rt_island_domain_t *dom = user;
   const rt_island_sig_t *cs = &(dom->isl->sigs[dom->clk_sig_idx]);
   const bool is_vhdl = !!(dom->edge_flags
                           & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
   bool hit;
   if (is_vhdl) {
      const uint8_t cur = island_read_raw_bit(cs->sig, dom_clk_off(dom, cs));
      if (unlikely(island_vhdl_muted(dom->isl))) {
         dom->prev_clk = cur;
         return;
      }
      const bool is_std = island_sig_is_std(cs->sig, cs->flags);
      hit = island_vhdl_clk_match(dom->prev_clk, cur, dom->edge_flags, is_std);
      dom->prev_clk = cur;
   }
   else {
      const uint8_t cur = island_read_sv_bit(cs->sig, dom_clk_off(dom, cs));
      hit = island_sv_edge_armed(dom->isl->mgr, cs->sig, now,
                                 &dom->reset_clk_edge)
         && island_edge_match(dom->prev_clk, cur, dom->clk_posedge);
      dom->prev_clk = cur;
   }
   if (hit)
      island_dom_enqueue_sample(dom->isl->mgr, dom);
}

static void island_rst_watch_cb(uint64_t now, rt_signal_t *signal,
                                rt_watch_t *watch, void *user)
{
   if (unlikely(island_wstats_on))
      __atomic_fetch_add(&island_wstat_rst_cb, 1, __ATOMIC_RELAXED);
   rt_island_domain_t *dom = user;
   const rt_island_sig_t *rs = &(dom->isl->sigs[dom->rst_sig_idx]);
   bool hit;
   if (dom->edge_flags & RT_IEDGE_RST_LEVEL) {
      const uint8_t cur = island_read_raw_bit(rs->sig, dom_rst_off(dom, rs));
      if (unlikely(dom->vhdl_rst_skip)) {
         dom->vhdl_rst_skip = false;
         dom->prev_rst = cur;
         return;
      }
      if (unlikely(island_vhdl_muted(dom->isl))) {
         dom->prev_rst = cur;
         return;
      }
      const bool is_std = island_sig_is_std(rs->sig, rs->flags);
      const bool two_state = (rs->flags & (RT_ISIG_TWO_STATE | RT_ISIG_SPEC_A))
         == RT_ISIG_TWO_STATE;
      hit = island_vhdl_rst_match(cur, dom->rst_posedge, is_std, two_state);
      dom->prev_rst = cur;
   }
   else {
      const uint8_t cur = island_read_sv_bit(rs->sig, dom_rst_off(dom, rs));
      hit = island_sv_edge_armed(dom->isl->mgr, rs->sig, now,
                                 &dom->reset_rst_edge)
         && island_edge_match(dom->prev_rst, cur, dom->rst_posedge);
      dom->prev_rst = cur;
   }
   if (hit)
      island_dom_enqueue_sample(dom->isl->mgr, dom);
}

static inline void island_ccone_grp_enqueue(rt_ccone_clk_group_t *grp)
{
   if (!grp->in_pending_q) {
      grp->in_pending_q = true;
      APUSH(grp->mgr->ccone_pending_q, grp);
   }
}

static void island_ccone_clk_watch_cb(uint64_t now, rt_signal_t *signal,
                                      rt_watch_t *watch, void *user)
{
   rt_ccone_clk_group_t *grp = user;
   const uint8_t cur = island_read_sv_bit(grp->clk_sig, grp->clk_sig_offset);
   const bool hit = island_sv_edge_armed(grp->mgr, grp->clk_sig, now,
                                         &grp->reset_clk_edge)
      && island_edge_match(grp->prev_clk, cur, grp->clk_posedge);
   grp->prev_clk = cur;
   if (hit)
      island_ccone_grp_enqueue(grp);
}

// The clock and reset watches of SV domains detect the edge when the
// signal changes, as the trigger of an always process does, instead of when
// their callback runs: a change and a change back in one region (two
// blocking assignments, or non-blocking ones that overwrite each other) is
// still an edge, and a change that is not an edge schedules no callback
// (and so no delta cycle).  The callback, run when it would otherwise,
// samples the domain if an edge was seen and the domain is armed.
bool rt_island_edge_watch_hit(rt_model_t *m, rt_watch_t *w)
{
   void *user = w->user_data;
   bool edge;
   if (w->fn == island_clk_watch_cb) {
      if (unlikely(island_wstats_on))
         __atomic_fetch_add(&island_wstat_clk_cb, 1, __ATOMIC_RELAXED);
      rt_island_domain_t *dom = user;
      const rt_island_sig_t *cs = &(dom->isl->sigs[dom->clk_sig_idx]);
      const uint8_t cur = island_read_sv_bit(cs->sig, dom_clk_off(dom, cs));
      edge = island_edge_match(dom->prev_clk, cur, dom->clk_posedge);
      dom->prev_clk = cur;
   }
   else if (w->fn == island_rst_watch_cb) {
      if (unlikely(island_wstats_on))
         __atomic_fetch_add(&island_wstat_rst_cb, 1, __ATOMIC_RELAXED);
      rt_island_domain_t *dom = user;
      const rt_island_sig_t *rs = &(dom->isl->sigs[dom->rst_sig_idx]);
      const uint8_t cur = island_read_sv_bit(rs->sig, dom_rst_off(dom, rs));
      edge = island_edge_match(dom->prev_rst, cur, dom->rst_posedge);
      dom->prev_rst = cur;
   }
   else if (w->fn == island_super_clk_watch_cb) {
      if (unlikely(island_wstats_on))
         __atomic_fetch_add(&island_wstat_sclk_cb, 1, __ATOMIC_RELAXED);
      rt_super_domain_t *sdom = user;
      const uint8_t cur = island_read_sv_bit(sdom->clk_sig,
                                             sdom->clk_sig_offset);
      edge = island_edge_match(sdom->prev_clk, cur, sdom->clk_posedge);
      sdom->prev_clk = cur;
   }
   else if (w->fn == island_ccone_clk_watch_cb) {
      rt_ccone_clk_group_t *grp = user;
      const uint8_t cur = island_read_sv_bit(grp->clk_sig,
                                             grp->clk_sig_offset);
      edge = island_edge_match(grp->prev_clk, cur, grp->clk_posedge);
      grp->prev_clk = cur;
   }
   else {
      assert(w->fn == island_super_rst_watch_cb);
      if (unlikely(island_wstats_on))
         __atomic_fetch_add(&island_wstat_srst_cb, 1, __ATOMIC_RELAXED);
      rt_super_domain_t *sdom = user;
      const uint8_t cur = island_read_sv_bit(sdom->rst_sig,
                                             sdom->rst_sig_offset);
      edge = island_edge_match(sdom->prev_rst, cur, sdom->rst_posedge);
      sdom->prev_rst = cur;
   }
   return edge;
}

void rt_island_edge_watch_fire(rt_model_t *m, rt_watch_t *w, bool edge)
{
   // Changes while the callback was pending need no test: the domain is
   // sampled anyway, and the next edge is tested against the value now
   const uint64_t now = model_now(m, NULL);
   if (w->fn == island_clk_watch_cb) {
      rt_island_domain_t *dom = w->user_data;
      const rt_island_sig_t *cs = &(dom->isl->sigs[dom->clk_sig_idx]);
      dom->prev_clk = island_read_sv_bit(cs->sig, dom_clk_off(dom, cs));
      if (island_sv_edge_armed(dom->isl->mgr, cs->sig, now,
                               &dom->reset_clk_edge) && edge)
         island_dom_enqueue_sample(dom->isl->mgr, dom);
   }
   else if (w->fn == island_rst_watch_cb) {
      rt_island_domain_t *dom = w->user_data;
      const rt_island_sig_t *rs = &(dom->isl->sigs[dom->rst_sig_idx]);
      dom->prev_rst = island_read_sv_bit(rs->sig, dom_rst_off(dom, rs));
      if (island_sv_edge_armed(dom->isl->mgr, rs->sig, now,
                               &dom->reset_rst_edge) && edge)
         island_dom_enqueue_sample(dom->isl->mgr, dom);
   }
   else if (w->fn == island_super_clk_watch_cb) {
      rt_super_domain_t *sdom = w->user_data;
      sdom->prev_clk = island_read_sv_bit(sdom->clk_sig, sdom->clk_sig_offset);
      if (island_sv_edge_armed(sdom->mgr, sdom->clk_sig, now,
                               &sdom->reset_clk_edge) && edge)
         island_sdom_hit(sdom->mgr, sdom);
   }
   else if (w->fn == island_ccone_clk_watch_cb) {
      rt_ccone_clk_group_t *grp = w->user_data;
      grp->prev_clk = island_read_sv_bit(grp->clk_sig, grp->clk_sig_offset);
      if (island_sv_edge_armed(grp->mgr, grp->clk_sig, now,
                               &grp->reset_clk_edge) && edge)
         island_ccone_grp_enqueue(grp);
   }
   else {
      rt_super_domain_t *sdom = w->user_data;
      sdom->prev_rst = island_read_sv_bit(sdom->rst_sig, sdom->rst_sig_offset);
      if (island_sv_edge_armed(sdom->mgr, sdom->rst_sig, now,
                               &sdom->reset_rst_edge) && edge)
         island_sdom_hit(sdom->mgr, sdom);
   }
}

static void island_mem_free(rt_island_mgr_t *mgr);

rt_island_mgr_t *rt_island_mgr_new(rt_model_t *m)
{
   rt_island_mgr_t *mgr = xcalloc(sizeof(rt_island_mgr_t));
   mgr->model = m;
   mgr->sig_map = hash_new(64);
   mgr->alias_map = hash_new(64);
   mgr->fast = !!opt_get_int(OPT_ISLAND_FAST);
   {
#if ASAN_ENABLED
      mgr->arena_on = false;
#else
      const char *arena = getenv("NVC_ISLAND_ARENA");
      mgr->arena_on = arena == NULL || atoi(arena) != 0;
#endif
      const char *ws = getenv("NVC_ISLAND_WIRE_STATS");
      island_wstats_level = ws != NULL ? atoi(ws) : 0;
      island_wstats_on = island_wstats_level > 0;
      if (island_wstats_on && island_wstats == NULL)
         island_wstats = hash_new(256);
      const char *act = getenv("NVC_ISLAND_ACT");
      island_act_enabled = act == NULL || atoi(act) != 0;
      const char *pack = getenv("NVC_ISLAND_PACK");
      island_pack_on = pack == NULL || atoi(pack) != 0;
      const char *pdom = getenv("NVC_ISLAND_PACK_DOM");
      island_pack_dom_on = (pdom == NULL || atoi(pdom) != 0);
      const char *dpub = getenv("NVC_ISLAND_DIRECT_PUB");
      island_direct_pub_on = (dpub == NULL || atoi(dpub) != 0);
      const char *dslice = getenv("NVC_ISLAND_DIRECT_SLICE");
      island_direct_slice_on = (dslice == NULL || atoi(dslice) != 0);
      island_act_stats = getenv("NVC_ISLAND_ACT_STATS") != NULL;
      const char *poison = getenv("NVC_ISLAND_LAZY_POISON");
      island_poison_on = poison != NULL && atoi(poison) != 0;
      const char *ist = getenv("NVC_ISLAND_STATS");
      island_stats_on = ist != NULL && atoi(ist) != 0;
      const char *chk = getenv("NVC_ISLAND_ACT_CHECK");
#ifdef DEBUG
      island_act_check = chk == NULL || atoi(chk) != 0;
#else
      island_act_check = chk != NULL && atoi(chk) != 0;
#endif
   }
   return mgr;
}

static void island_pool_free(rt_island_pool_t *pool)
{
   if (pool == NULL)
      return;

   island_mutex_lock(&pool->park_mtx);
   atomic_store(&pool->stop, true);
   island_cond_broadcast(&pool->park_cv);
   island_mutex_unlock(&pool->park_mtx);

   for (uint32_t i = 0; i < pool->nworkers; i++) {
      if (pool->workers[i].thread != NULL)
         thread_join(pool->workers[i].thread);
   }

   for (uint32_t i = 0; i < pool->nworkers; i++) {
      if (pool->workers[i].tlab != NULL)
         tlab_release(pool->jit, pool->workers[i].tlab);
   }

   island_cond_destroy(&pool->park_cv);
   island_mutex_destroy(&pool->park_mtx);
   xfree_aligned(pool->workers);
   free(pool);
}

static void island_spec_free(rt_island_t *isl);
static void island_spec_report(rt_island_mgr_t *mgr);
static void island_spec_rt_report(rt_island_mgr_t *mgr);
static uint8_t *island_spec_tmp = NULL;   // Conversion scratch
static size_t island_spec_tmp_size = 0;

static void island_clk_copy_free(rt_island_mgr_t *mgr);

void rt_island_mgr_free(rt_island_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   if (island_wstats_on) {
      island_wstat_report(mgr);
      island_wstat_free();
   }

   if (island_act_stats)
      island_act_report(mgr);

   if (island_stats_on)
      island_stats_report(mgr);

   if (mgr->pool != NULL) {
      island_pool_free(mgr->pool);
      mgr->pool = NULL;
   }

   island_spec_report(mgr);
   island_spec_rt_report(mgr);
   ACLEAR(mgr->spec_heap);
   island_clk_copy_free(mgr);   // Its report reads the kept copies' islands
   free(island_spec_tmp);
   island_spec_tmp = NULL;
   island_spec_tmp_size = 0;

   for (unsigned i = 0; i < mgr->clusters.count; i++) {
      rt_super_island_t *cl = mgr->clusters.items[i];
      free(cl->comb_deps);
      island_afree(mgr, cl->dirty_bits);
      island_afree(mgr, cl->dirty_in_list);
      island_afree(mgr, cl->islands);
      island_afree(mgr, cl);
   }
   for (unsigned i = 0; i < mgr->super_domains.count; i++) {
      rt_super_domain_t *sd = mgr->super_domains.items[i];
      free(sd->doms);
      island_afree(mgr, sd->ff_entries);
      island_sdom_prog_free(sd);
      free(sd->clusters);
      free(sd->solo_islands);
      free(sd);
   }
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         free(isl->domains[d].write_sigs);
         island_afree(mgr, isl->domains[d].ff_descs);
         island_afree(mgr, isl->domains[d].ff_runs);
         free(isl->domains[d].glitch_resets);
         free(isl->domains[d].arm_words);
         for (uint32_t r = 0; r < isl->domains[d].n_reports; r++)
            free(isl->domains[d].reports[r].read_sigs);
         free(isl->domains[d].reports);
      }
      for (uint32_t r = 0; r < isl->n_comb_reports; r++)
         free(isl->comb_reports[r].read_sigs);
      free(isl->comb_reports);
      island_afree(mgr, isl->domains);
      for (uint32_t f = 0; f < isl->n_forces; f++)
         free(isl->forces[f].mask);
      free(isl->forces);
      for (uint32_t h = 0; h < isl->n_holds; h++) {
         free(isl->holds[h].mask);
         free(isl->holds[h].inputs);
      }
      free(isl->holds);
      free(isl->put_changed);
      for (uint32_t s = 0; s < isl->nsigs; s++) {
         free(isl->sigs[s].direct_targets);
         free(isl->sigs[s].direct_slices);
         free(isl->sigs[s].direct_srcs);
         free(isl->sigs[s].direct_aliases);
         free(isl->sigs[s].last_out_words);
         free(isl->sigs[s].mix_shadow);
         free(isl->sigs[s].comb_reads);
      }
      free(isl->comb_deps);
      free(isl->copies);
      island_state_free(mgr, isl->state);
      island_afree(mgr, isl->sigs);
      free(isl->in_sigs);
      island_afree(mgr, isl->in_descs);
      free(isl->dirty_in_words);
      free(isl->out_sigs);
      free(isl->ext_out_sigs);
      free(isl->ext_out_word_idx);
      free(isl->ext_out_mask);
      free(isl->ext_out_always_mask);
      free(isl->ext_out_map);
      free(isl->port_mirrors);
      island_afree(mgr, isl->ext_out_descs);
      free(isl->direct_comb_outs);
      island_afree(mgr, isl->direct_comb_descs);
      free(isl->obs_sigs);
      free(isl->scratch);
      free(isl->fb_sigs);
      free(isl->fb_shadow);
      free(isl->fb_mask);
      free(isl->fb_always_mask);
      free(isl->sparse_ovf_entries);
      free(isl->sparse_ovf_data);
      free(isl->shadow_state);
      free(isl->shadow_copies);
      for (uint32_t c = 0; c < isl->n_ccones; c++) {
         free(isl->ccones[c].hist_state);
         free(isl->ccones[c].dis_sigs);
      }
      free(isl->ccones);
      for (uint32_t p = 0; p < isl->n_psls; p++)
         free(isl->psls[p].msg);
      free(isl->psls);
      if (isl->spec != NULL) {
         free(isl->spec->b_off);
         free(isl->spec->ff_handles_b);
      }
      island_spec_free(isl);
      island_afree(mgr, isl);
   }
   for (unsigned i = 0; i < mgr->ccone_clk_groups.count; i++) {
      free(mgr->ccone_clk_groups.items[i]->ccones);
      free(mgr->ccone_clk_groups.items[i]);
   }
   ACLEAR(mgr->ccone_clk_groups);
   ACLEAR(mgr->ccone_pending_q);
   ACLEAR(mgr->dirty_shadow_in_q);
   ACLEAR(mgr->dis_check_q);
   ACLEAR(mgr->defer_dis_q);
   if (mgr->verify_ccone_by_sva != NULL)
      hash_free(mgr->verify_ccone_by_sva);
   if (mgr->psl_verify_map != NULL)
      hash_free(mgr->psl_verify_map);
   ACLEAR(mgr->psl_verify_active);
   hash_free(mgr->sig_map);
   hash_free(mgr->alias_map);
   island_mem_free(mgr);
   ACLEAR(mgr->big_states);
   for (uint32_t i = 0; i < mgr->n_act_info; i++) {
      free(mgr->act_info[i].sigs);
      free(mgr->act_info[i].shadow);
   }
   free(mgr->act_info);
   ACLEAR(mgr->islands);
   ACLEAR(mgr->dirty_q);
   ACLEAR(mgr->defer_dirty_q);
   ACLEAR(mgr->defer_in_q);
   ACLEAR(mgr->defer_direct_q);
   for (unsigned i = 0; i < mgr->defer_put_q.count; i++)
      free(mgr->defer_put_q.items[i].buf);
   ACLEAR(mgr->defer_put_q);
   ACLEAR(mgr->ff_sample_q);
   ACLEAR(mgr->ff_commit_q);
   ACLEAR(mgr->report_hit_q);
   ACLEAR(mgr->comb_report_q);
   for (unsigned i = 0; i < mgr->rep_saves.count; i++)
      free(mgr->rep_saves.items[i].saved);
   ACLEAR(mgr->rep_saves);
   ACLEAR(mgr->rep_wakes);
   ACLEAR(mgr->clusters);
   ACLEAR(mgr->dirty_clusters);
   ACLEAR(mgr->super_domains);
   ACLEAR(mgr->super_sample_q);
   ACLEAR(mgr->super_commit_q);
   ACLEAR(mgr->mt_ff_islands);
   ACLEAR(mgr->mt_ff_safe_q);
   ACLEAR(mgr->mt_isl_work_q);
   ACLEAR(mgr->mt_isl_wave_q);
   ACLEAR(mgr->mt_isl_rem_q);
   ACLEAR(mgr->mt_isl_safe_q);
   ACLEAR(mgr->mt_cl_work_q);
   ACLEAR(mgr->mt_cl_wave_q);
   ACLEAR(mgr->mt_cl_rem_q);
   ACLEAR(mgr->mt_cl_safe_q);
   ACLEAR(mgr->mt_sva_ptrs);
   island_arena_free(mgr);
   free(mgr);
}

static void island_init_state_defaults(rt_island_t *isl)
{
   memset(isl->state, 0, isl->state_bytes);

   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (s->width == 0 || s->nelems == 0
          || (s->flags & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9)))
         continue;

      const uint64_t top_mask = island_top_mask(s->width);
      const bool is_net = !!(s->flags & RT_ISIG_IS_NET);
      uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
      uint64_t *bp = (uint64_t *)(isl->state + s->b_off);

      // SV X is (a=1, b=1); Z (unconnected wire default) is (a=0, b=1)
      for (uint32_t e = 0; e < s->nelems; e++) {
         const uint32_t base = e * s->nwords;
         for (uint32_t w = 0; w < s->nwords; w++) {
            const uint64_t mask = (w == s->nwords - 1) ? top_mask : ~UINT64_C(0);
            ap[base + w] = is_net ? 0 : mask;
            bp[base + w] = mask;
         }
      }
   }

   if (isl->next_state != NULL)
      memcpy(isl->next_state, isl->state, isl->state_bytes);
}

void *rt_island_begin(rt_model_t *m, rt_island_mgr_t **mgr_p,
                      jit_handle_t eval_handle, void *inst_ctx,
                      uint32_t state_bytes, uint32_t nsigs, uint32_t ndomains)
{
   if (*mgr_p == NULL)
      *mgr_p = rt_island_mgr_new(m);

   rt_island_t *isl = island_acalloc(*mgr_p, 1, sizeof(rt_island_t));
   isl->model = m;
   isl->mgr = *mgr_p;
   isl->root_scope = rt_island_model_active_scope(m);
   isl->isl_id = isl->mgr->islands.count;
   isl->eval_handle = eval_handle;
   isl->inst_ctx = inst_ctx;
   isl->reset_eval_handle = JIT_HANDLE_INVALID;
   isl->psl_init_handle = JIT_HANDLE_INVALID;
   isl->state_bytes = RT_ISLAND_STRIDE(state_bytes);
   isl->nsigs = nsigs;
   isl->ndomains = ndomains;

   const size_t total_bytes = ndomains > 0
      ? (size_t)isl->state_bytes * 2u : (size_t)isl->state_bytes;
   isl->state = island_state_alloc(isl->mgr, total_bytes, "island state");
   isl->next_state = ndomains > 0 ? isl->state + isl->state_bytes : NULL;
   isl->total_state_bytes = (uint32_t)total_bytes;

   if (nsigs > 0)
      isl->sigs = island_acalloc(isl->mgr, nsigs, sizeof(rt_island_sig_t));
   if (ndomains > 0) {
      isl->domains = island_acalloc(isl->mgr, ndomains,
                                    sizeof(rt_island_domain_t));
      for (uint32_t d = 0; d < ndomains; d++) {
         isl->domains[d].isl = isl;
         isl->domains[d].dom_idx = d;
         isl->domains[d].ff_handle = JIT_HANDLE_INVALID;
         isl->domains[d].rst_sig_idx = -1;
      }
   }

   APUSH(isl->mgr->islands, isl);
   return isl;
}

_Static_assert(offsetof(rt_island_sparse_log_t, count) == 0, "sparse log count");
_Static_assert(offsetof(rt_island_sparse_log_t, data_used) == 8, "sparse log data_used");
_Static_assert(offsetof(rt_island_sparse_log_t, isl_ptr) == 16, "sparse log isl_ptr");
_Static_assert(offsetof(rt_island_sparse_log_t, entries) == 32, "sparse log entries");
_Static_assert(offsetof(rt_island_sparse_log_t, data) == 288, "sparse log data");
_Static_assert(sizeof(rt_island_sparse_entry_t) == 16, "sparse entry size");

void rt_island_set_reset_comb(void *handle, jit_handle_t reset_handle,
                              void *reset_ctx, uint32_t flags)
{
   rt_island_t *isl = handle;
   isl->reset_eval_handle = reset_handle;
   isl->reset_eval_ctx = reset_ctx;
   isl->skip_sv_reset = !!(flags & RT_ISLAND_RESET_SKIP);
   // An always_comb block runs once at time zero (island_publish_late)
   if (flags & RT_ISLAND_RESET_COMB0)
      isl->has_reset_late = true;
}

void rt_island_set_sparse(void *handle, uint32_t sparse_log_off,
                          uint32_t total_state_bytes)
{
   rt_island_t *isl = handle;
   assert(isl != NULL);
   assert(sparse_log_off >= isl->total_state_bytes);
   assert(total_state_bytes >= sparse_log_off + sizeof(rt_island_sparse_log_t));

   const size_t aligned_total = ALIGN_UP((size_t)total_state_bytes, 64u);
   void *buf = island_state_alloc(isl->mgr, aligned_total,
                                  "sparse island state");
   island_state_free(isl->mgr, isl->state);
   isl->state = buf;
   island_dom_prog_stale(isl->mgr);
   isl->next_state = isl->ndomains > 0 ? isl->state + isl->state_bytes : NULL;
   isl->sparse_log_off = sparse_log_off;
   isl->total_state_bytes = (uint32_t)aligned_total;

   rt_island_sparse_log_t *log =
      (rt_island_sparse_log_t *)(isl->state + sparse_log_off);
   log->isl_ptr = (uint64_t)(uintptr_t)isl;
}

void rt_island_sparse_write(void *isl_ptr, uint32_t sig_idx,
                            uint32_t byte_off, uint32_t len,
                            const uint8_t *data)
{
   rt_island_t *isl = isl_ptr;
   assert(isl != NULL && sig_idx < isl->nsigs);

   if (isl->n_sparse_ovf == isl->cap_sparse_ovf) {
      isl->cap_sparse_ovf = MAX(isl->cap_sparse_ovf * 2u, 32u);
      isl->sparse_ovf_entries = xrealloc_array(isl->sparse_ovf_entries,
                                               isl->cap_sparse_ovf,
                                               sizeof(rt_island_sparse_entry_t));
   }

   const uint32_t need_data = isl->sparse_ovf_data_used + len;
   if (need_data > isl->cap_sparse_ovf_data) {
      uint32_t new_cap = MAX(isl->cap_sparse_ovf_data * 2u, 2048u);
      while (new_cap < need_data)
         new_cap *= 2u;
      isl->cap_sparse_ovf_data = new_cap;
      isl->sparse_ovf_data = xrealloc(isl->sparse_ovf_data, new_cap);
   }

   const uint32_t doff = isl->sparse_ovf_data_used;
   if (len > 0)
      memcpy(isl->sparse_ovf_data + doff, data, len);
   isl->sparse_ovf_data_used = need_data;

   rt_island_sparse_entry_t *e = &(isl->sparse_ovf_entries[isl->n_sparse_ovf++]);
   e->sig_and_off  = (uint64_t)sig_idx | ((uint64_t)byte_off << 32);
   e->len_and_data = (uint64_t)len     | ((uint64_t)doff << 32);
}

void rt_island_bind_sig(void *handle, uint32_t idx, sig_shared_t *ss,
                        int32_t sig_offset, uint32_t a_off, uint32_t b_off,
                        uint32_t width, uint32_t nelems, uint32_t flags)
{
   rt_island_t *isl = handle;
   assert(idx < isl->nsigs);

   rt_signal_t *sig = ss != NULL ? container_of(ss, rt_signal_t, shared) : NULL;
   rt_island_sig_t *s = &(isl->sigs[idx]);
   s->sig = sig;
   s->isl = isl;
   s->sig_idx = idx;
   s->sig_offset = sig_offset;
   s->a_off = a_off;
   s->b_off = b_off;
   s->width = width;
   s->nelems = nelems;
   s->nwords = (width + 63u) / 64u;
   s->flags = flags;
   if (flags & RT_ISIG_RESET_LATE)
      isl->has_reset_late = true;
   s->elem_size = (sig != NULL && !(sig->shared.flags & SIG_F_PACKED)
                   && sig->nexus.size > 0)
      ? (uint8_t)sig->nexus.size : 1u;
   if (flags & RT_ISIG_STD_LOGIC9)
      assert(a_off + ALIGN_UP(width * nelems * s->elem_size, 8u)
             <= isl->total_state_bytes);
}

static uint64_t island_gen_key_hash(const char *s)
{
   uint64_t h = UINT64_C(14695981039346656037);
   for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      h ^= (uint64_t)(*p);
      h *= UINT64_C(1099511628211);
   }
   return h ?: 1u;
}

void rt_island_set_gen_key(void *handle, uint32_t idx, uint64_t key_hash)
{
   rt_island_t *isl = handle;
   assert(idx < isl->nsigs);
   isl->sigs[idx].gen_key_hash = key_hash;
}

void rt_island_set_copy(void *handle, uint32_t dst_idx, uint32_t src_idx,
                        bool exclusive)
{
   rt_island_t *isl = handle;
   assert(dst_idx < isl->nsigs && src_idx < isl->nsigs);
   isl->copies = xrealloc_array(isl->copies, isl->n_copies + 1,
                                sizeof(rt_island_copy_t));
   isl->copies[isl->n_copies++] = (rt_island_copy_t){
      .dst       = dst_idx,
      .src       = src_idx,
      .exclusive = exclusive,
   };
}

void rt_island_attach_sig(void *handle, uint32_t idx, sig_shared_t *ss,
                          int32_t sig_offset)
{
   rt_island_t *isl = handle;
   if (ss == NULL)
      return;

   rt_signal_t *sig = container_of(ss, rt_signal_t, shared);

   if (idx == UINT32_MAX) {
      if (isl->root_scope == NULL || sig->parent == NULL || sig->where == NULL)
         return;
      const char *rname = istr(isl->root_scope->name);
      const size_t rlen = strlen(rname);
      const char *pname = istr(sig->parent->name);
      if (strncmp(pname, rname, rlen) != 0 || pname[rlen] != '.')
         return;
      ident_t sname = object_ident((object_t *)sig->where);
      if (sname == NULL)
         return;
      LOCAL_TEXT_BUF ktb = tb_new();
      tb_printf(ktb, "%s.%s", pname + rlen + 1, istr(sname));
      const uint64_t h = island_gen_key_hash(tb_get(ktb));
      uint32_t found = UINT32_MAX;
      for (uint32_t k = 0; k < isl->nsigs; k++) {
         if (isl->sigs[k].gen_key_hash == h && isl->sigs[k].sig == NULL) {
            found = k;
            break;
         }
      }
      if (found == UINT32_MAX)
         return;
      idx = found;
   }

   assert(idx < isl->nsigs);
   rt_island_sig_t *s = &(isl->sigs[idx]);
   s->sig = sig;
   s->sig_offset = sig_offset;
   s->elem_size = (!(sig->shared.flags & SIG_F_PACKED)
                   && sig->nexus.size > 0)
      ? (uint8_t)sig->nexus.size : 1u;

   if (s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN)) {
      sig->shared.flags |= SIG_F_ISLAND;
      sig->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);

      rt_island_sig_t *prev = hash_get(isl->mgr->sig_map, sig);
      s->next_owner = prev;
      hash_put(isl->mgr->sig_map, sig, s);
   }
}

void rt_island_add_domain(void *handle, uint32_t dom_idx,
                          jit_handle_t ff_handle, void *inst_ctx,
                          uint32_t clk_sig_idx, int32_t rst_sig_idx,
                          uint32_t edge_flags, uint32_t n_write_sigs)
{
   rt_island_t *isl = handle;
   assert(dom_idx < isl->ndomains);
   assert(clk_sig_idx < isl->nsigs);
   assert(rst_sig_idx < 0 || (uint32_t)rst_sig_idx < isl->nsigs);

   if (isl->inst_ctx == NULL)
      isl->inst_ctx = inst_ctx;

   rt_island_domain_t *dom = &(isl->domains[dom_idx]);
   dom->ff_handle = ff_handle;
   dom->clk_sig_idx = clk_sig_idx;
   dom->rst_sig_idx = rst_sig_idx;
   dom->clk_posedge = !!(edge_flags & RT_IEDGE_CLK_POSEDGE);
   dom->rst_posedge = !!(edge_flags & RT_IEDGE_RST_POSEDGE);
   dom->edge_flags = (uint8_t)edge_flags;
   dom->cap_write_sigs = n_write_sigs;
   dom->n_write_sigs = 0;
   if (n_write_sigs > 0)
      dom->write_sigs = xmalloc_array(n_write_sigs, sizeof(uint32_t));
}

void rt_island_set_domain_bits(void *handle, uint32_t dom_idx,
                               uint32_t clk_bit, uint32_t rst_bit)
{
   rt_island_t *isl = handle;
   assert(dom_idx < isl->ndomains);
   rt_island_domain_t *dom = &(isl->domains[dom_idx]);
   assert(clk_bit < isl->sigs[dom->clk_sig_idx].width);
   assert(dom->rst_sig_idx < 0 || rst_bit < isl->sigs[dom->rst_sig_idx].width);
   dom->clk_bit = clk_bit;
   dom->rst_bit = rst_bit;
}

void rt_island_add_domain_write(void *handle, uint32_t dom_idx,
                                uint32_t sig_idx)
{
   rt_island_t *isl = handle;
   assert(dom_idx < isl->ndomains);
   assert(sig_idx < isl->nsigs);

   rt_island_domain_t *dom = &(isl->domains[dom_idx]);
   assert(dom->n_write_sigs < dom->cap_write_sigs);
   dom->write_sigs[dom->n_write_sigs++] = sig_idx;
   isl->sigs[sig_idx].flags |= RT_ISIG_FF_WRITTEN;
}

void rt_island_set_domain_reports(void *handle, uint32_t dom_idx,
                                  uint32_t hit_off, uint32_t n_words,
                                  uint32_t n_reports)
{
   rt_island_t *isl = handle;
   assert(dom_idx < isl->ndomains);
   assert(hit_off + n_words * 8u <= isl->state_bytes);

   rt_island_domain_t *dom = &(isl->domains[dom_idx]);
   dom->report_hit_off = hit_off;
   dom->n_report_hit_words = n_words;
   dom->n_reports = n_reports;
   if (n_reports > 0)
      dom->reports = xcalloc_array(n_reports, sizeof(rt_island_report_t));
}

void rt_island_add_domain_report(void *handle, uint32_t dom_idx,
                                 uint32_t rep_idx, uint32_t proc_id,
                                 uint32_t n_reads)
{
   rt_island_t *isl = handle;
   assert(dom_idx < isl->ndomains);
   assert(isl->inst_ctx != NULL);

   rt_island_domain_t *dom = &(isl->domains[dom_idx]);
   assert(rep_idx < dom->n_reports);

   rt_island_report_t *rep = &(dom->reports[rep_idx]);
   rep->proc_id = proc_id;
   rep->cap_read_sigs = n_reads;
   rep->n_read_sigs = 0;
   if (n_reads > 0)
      rep->read_sigs = xmalloc_array(n_reads, sizeof(uint32_t));

   rt_engine_claim_proc(isl->model, isl->inst_ctx, proc_id);
}

void rt_island_add_domain_report_read(void *handle, uint32_t dom_idx,
                                      uint32_t rep_idx, uint32_t sig_idx)
{
   rt_island_t *isl = handle;
   assert(dom_idx < isl->ndomains);
   assert(sig_idx < isl->nsigs);

   rt_island_domain_t *dom = &(isl->domains[dom_idx]);
   assert(rep_idx < dom->n_reports);

   rt_island_report_t *rep = &(dom->reports[rep_idx]);
   assert(rep->n_read_sigs < rep->cap_read_sigs);
   rep->read_sigs[rep->n_read_sigs++] = sig_idx;
}

void rt_island_set_comb_reports(void *handle, uint32_t hit_off,
                                uint32_t ran_off, uint32_t n_words,
                                uint32_t n_reports)
{
   rt_island_t *isl = handle;
   assert(hit_off + n_words * 8u <= isl->state_bytes);
   assert(ran_off + n_words * 8u <= isl->state_bytes);

   isl->comb_report_hit_off = hit_off;
   isl->comb_report_ran_off = ran_off;
   isl->n_comb_report_hit_words = n_words;
   isl->n_comb_reports = n_reports;
   if (n_reports > 0)
      isl->comb_reports = xcalloc_array(n_reports, sizeof(rt_island_report_t));
}

void rt_island_add_comb_report(void *handle, uint32_t rep_idx,
                               uint32_t proc_id, uint32_t n_reads,
                               uint32_t guard_off)
{
   rt_island_t *isl = handle;
   assert(isl->inst_ctx != NULL);
   assert(rep_idx < isl->n_comb_reports);

   rt_island_report_t *rep = &(isl->comb_reports[rep_idx]);
   rep->proc_id = proc_id;
   rep->guard_off = guard_off;
   rep->cap_read_sigs = n_reads;
   rep->n_read_sigs = 0;
   if (n_reads > 0)
      rep->read_sigs = xmalloc_array(n_reads, sizeof(uint32_t));

   rt_engine_claim_proc(isl->model, isl->inst_ctx, proc_id);
   rt_engine_mark_comb_report(isl->model, isl->inst_ctx, proc_id);
}

void rt_island_add_comb_read(void *handle, uint32_t sig_idx,
                             uint32_t read_idx)
{
   // Signal read_idx is an input of the combinational process that writes
   // signal sig_idx (UINT32_MAX: the list of the signal is complete, if
   // empty), for a value put on it (island_hold_comb)
   rt_island_t *isl = handle;
   assert(sig_idx < isl->nsigs);
   rt_island_sig_t *s = &(isl->sigs[sig_idx]);
   if (read_idx == UINT32_MAX) {
      s->comb_known = true;
      return;
   }
   assert(read_idx < isl->nsigs);
   for (uint32_t i = 0; i < s->n_comb_reads; i++) {
      if (s->comb_reads[i] == read_idx)
         return;
   }
   s->comb_reads = xrealloc_array(s->comb_reads, s->n_comb_reads + 1,
                                  sizeof(uint32_t));
   s->comb_reads[s->n_comb_reads++] = read_idx;
}

void rt_island_add_comb_report_read(void *handle, uint32_t rep_idx,
                                    uint32_t sig_idx)
{
   rt_island_t *isl = handle;
   assert(sig_idx < isl->nsigs);
   assert(rep_idx < isl->n_comb_reports);

   rt_island_report_t *rep = &(isl->comb_reports[rep_idx]);
   assert(rep->n_read_sigs < rep->cap_read_sigs);
   rep->read_sigs[rep->n_read_sigs++] = sig_idx;
   if (rep->guard_off != 0)
      isl->sigs[sig_idx].is_comb_rep_read = true;
}

void rt_island_set_ccones(void *handle, uint32_t shadow_bytes,
                          uint32_t n_shadow_copies, uint32_t n_ccones)
{
   rt_island_t *isl = handle;
   isl->shadow_bytes = shadow_bytes;
   isl->shadow_step = 0;
   if (shadow_bytes > 0)
      isl->shadow_state = xcalloc(shadow_bytes);
   isl->n_shadow_copies = n_shadow_copies;
   if (n_shadow_copies > 0)
      isl->shadow_copies = xcalloc_array(n_shadow_copies,
                                         sizeof(rt_island_shadow_copy_t));
   isl->n_ccones = n_ccones;
   if (n_ccones > 0) {
      isl->ccones = xcalloc_array(n_ccones, sizeof(rt_island_ccone_t));
      isl->mgr->has_ccones = true;
   }
}

void rt_island_add_shadow_copy(void *handle, uint32_t copy_idx,
                               uint32_t sig_idx, uint32_t dst_a,
                               uint32_t dst_b, sig_shared_t *sampled_ss,
                               int32_t sampled_off)
{
   rt_island_t *isl = handle;
   assert(copy_idx < isl->n_shadow_copies);
   assert(sig_idx < isl->nsigs);

   const rt_island_sig_t *s = &(isl->sigs[sig_idx]);
   rt_island_shadow_copy_t *sc = &(isl->shadow_copies[copy_idx]);
   sc->sig_idx = sig_idx;
   sc->src_a = s->a_off;
   sc->src_b = (s->flags & RT_ISIG_TWO_STATE) ? UINT32_MAX : s->b_off;
   sc->dst_a = dst_a;
   sc->dst_b = (s->flags & RT_ISIG_TWO_STATE) ? UINT32_MAX : dst_b;
   sc->bytes = s->nwords * s->nelems * 8u;
   sc->sampled_sig = sampled_ss != NULL
      ? container_of(sampled_ss, rt_signal_t, shared) : NULL;
   sc->sampled_off = sampled_off;
   sc->is_ext_sampled = (sc->sampled_sig != NULL && sc->sampled_sig == s->sig
                         && sampled_off == s->sig_offset);
   if (sc->is_ext_sampled)
      isl->has_ext_sampled = true;
}

void rt_island_add_ccone(void *handle, uint32_t cc_idx, uint32_t proc_id,
                         uint32_t clk_sig_idx, uint32_t flags,
                         jit_handle_t eval_handle, void *inst_ctx,
                         jit_handle_t hist_init_handle, uint32_t hist_bytes,
                         int32_t dis_sig_idx)
{
   rt_island_t *isl = handle;
   assert(cc_idx < isl->n_ccones);
   assert(clk_sig_idx < isl->nsigs);
   if (isl->inst_ctx == NULL && inst_ctx != NULL)
      isl->inst_ctx = inst_ctx;
   assert(isl->inst_ctx != NULL);

   rt_island_ccone_t *cc = &(isl->ccones[cc_idx]);
   cc->isl = isl;
   cc->proc_id = proc_id;
   cc->clk_sig_idx = clk_sig_idx;
   cc->flags = flags;
   cc->eval_handle = eval_handle;
   cc->hist_init_handle = hist_init_handle;
   cc->dis_eval_handle = JIT_HANDLE_INVALID;
   cc->hist_bytes = hist_bytes;
   if (hist_bytes > 0)
      cc->hist_state = xcalloc(hist_bytes);
   cc->dis_sig_idx = dis_sig_idx;
   if ((flags & RT_ICCONE_DISABLE_IN_ENGINE) && dis_sig_idx >= 0) {
      assert((uint32_t)dis_sig_idx < isl->nsigs);
      isl->has_ccone_dis = true;
      const uint32_t df = isl->sigs[dis_sig_idx].flags;
      if (df & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN))
         isl->has_ccone_dis_internal = true;
   }

   rt_engine_claim_proc(isl->model, isl->inst_ctx, proc_id);
}

void rt_island_set_ccone_disable_flag(void *handle, uint32_t cc_idx,
                                      sig_shared_t *flag_ss, int32_t flag_off)
{
   rt_island_t *isl = handle;
   assert(cc_idx < isl->n_ccones);
   rt_island_ccone_t *cc = &(isl->ccones[cc_idx]);
   cc->disable_flag_sig = flag_ss != NULL
      ? container_of(flag_ss, rt_signal_t, shared) : NULL;
   cc->disable_flag_off = flag_off;
}

void rt_island_set_ccone_dis_eval(void *handle, uint32_t cc_idx,
                                  jit_handle_t dis_eval_handle)
{
   rt_island_t *isl = handle;
   assert(cc_idx < isl->n_ccones);
   rt_island_ccone_t *cc = &(isl->ccones[cc_idx]);
   cc->dis_eval_handle = dis_eval_handle;
   if (dis_eval_handle != JIT_HANDLE_INVALID) {
      isl->has_ccone_dis = true;
      isl->has_ccone_dis_expr = true;
   }
}

void rt_island_add_ccone_dis_sig(void *handle, uint32_t cc_idx,
                                 uint32_t sig_idx)
{
   rt_island_t *isl = handle;
   assert(cc_idx < isl->n_ccones);
   assert(sig_idx < isl->nsigs);
   rt_island_ccone_t *cc = &(isl->ccones[cc_idx]);
   cc->dis_sigs = xrealloc_array(cc->dis_sigs, cc->n_dis_sigs + 1u,
                                 sizeof(uint32_t));
   cc->dis_sigs[cc->n_dis_sigs++] = sig_idx;
   if (cc->flags & RT_ICCONE_DISABLE_IN_ENGINE) {
      isl->sigs[sig_idx].is_ccone_dis = true;
      const uint32_t df = isl->sigs[sig_idx].flags;
      if (df & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN))
         isl->has_ccone_dis_internal = true;
   }
}

////////////////////////////////////////////////////////////////////////////////
// Speculative Mode A variant of a VHDL island (NVC_ISLAND_SPEC)
//
// The island runs with its Mode B layout and functions.  The Mode A layout
// keeps the same leading bytes, stores std_logic, bit and boolean signals
// as packed two-state words ('0' = 0, '1' = 1) and other signals as the
// same bytes as Mode B.  rt_island_spec_pack converts one half of the state
// to Mode A and says whether every std_logic value was '0' or '1', the only
// case where the conversion is exact; rt_island_spec_unpack is the exact
// inverse for such a state.

static int island_spec_force = -1;

static bool island_spec_force_a(void)
{
   if (island_spec_force < 0) {
      const char *env = getenv("NVC_ISLAND_SPEC_FORCE");
      island_spec_force = env != NULL && (env[0] == 'A' || env[0] == 'a');
   }
   return island_spec_force;
}

void rt_island_set_variant_a(void *handle, jit_handle_t eval_handle,
                             jit_handle_t eval_handle_h,
                             uint32_t state_bytes, uint32_t hdr_bytes,
                             uint32_t sparse_log_off, uint32_t total_bytes)
{
   rt_island_t *isl = handle;
   assert(isl->spec == NULL);

   if (state_bytes == 0) {
      // SystemVerilog island: the variants use the four-state layout
      assert(isl->sparse_log_off == 0);
      rt_island_spec_t *sp = xcalloc(sizeof(rt_island_spec_t));
      sp->sv = true;
      sp->eval_handle = eval_handle;
      sp->eval_handle_h = eval_handle_h;
      sp->state_bytes = isl->state_bytes;
      sp->stride = RT_ISLAND_STRIDE(isl->state_bytes);
      if (isl->ndomains > 0) {
         sp->ff_handles = xmalloc_array(isl->ndomains, sizeof(jit_handle_t));
         sp->ff_handles_h = xmalloc_array(isl->ndomains,
                                          sizeof(jit_handle_t));
         for (uint32_t d = 0; d < isl->ndomains; d++)
            sp->ff_handles[d] = sp->ff_handles_h[d] = JIT_HANDLE_INVALID;
      }
      isl->spec = sp;
      return;
   }

   assert(hdr_bytes <= state_bytes);
   assert((sparse_log_off == 0) == (isl->sparse_log_off == 0));

   rt_island_spec_t *sp = xcalloc(sizeof(rt_island_spec_t));
   sp->eval_handle = eval_handle;
   sp->eval_handle_h = eval_handle_h;
   sp->state_bytes = state_bytes;
   sp->stride      = RT_ISLAND_STRIDE(state_bytes);
   sp->hdr_bytes   = hdr_bytes;
   sp->sparse_log_off = sparse_log_off;
   sp->sparse_log_off_b = isl->sparse_log_off;
   sp->total_bytes = sparse_log_off > 0 ? total_bytes : 0;
   assert(sparse_log_off == 0
          || (sparse_log_off >= isl->total_state_bytes
              && total_bytes >= sparse_log_off
              + sizeof(rt_island_sparse_log_t)));
   if (isl->nsigs > 0) {
      sp->a_off   = xcalloc_array(isl->nsigs, sizeof(uint32_t));
      sp->a_flags = xcalloc_array(isl->nsigs, sizeof(uint32_t));
      sp->b_bytes = xcalloc_array(isl->nsigs, sizeof(uint32_t));
      sp->x_off   = xcalloc_array(isl->nsigs, sizeof(uint32_t));
   }
   if (isl->ndomains > 0) {
      sp->ff_handles = xmalloc_array(isl->ndomains, sizeof(jit_handle_t));
      sp->ff_handles_h = xmalloc_array(isl->ndomains, sizeof(jit_handle_t));
      for (uint32_t d = 0; d < isl->ndomains; d++)
         sp->ff_handles[d] = sp->ff_handles_h[d] = JIT_HANDLE_INVALID;
   }
   isl->spec = sp;
}

void rt_island_bind_sig_a(void *handle, uint32_t idx, uint32_t a_off,
                          uint32_t a_flags, uint32_t b_bytes, uint32_t x_off)
{
   rt_island_t *isl = handle;
   rt_island_spec_t *sp = isl->spec;
   assert(sp != NULL && idx < isl->nsigs);
   sp->a_off[idx] = a_off;
   sp->a_flags[idx] = a_flags;
   sp->b_bytes[idx] = b_bytes;
   sp->x_off[idx] = x_off;
   assert(RT_ISLAND_SPEC_HELD_OFF(sp->hdr_bytes) + isl->nsigs <= sp->state_bytes);
   if (isl->sigs[idx].flags & RT_ISIG_SPARSE_RAM) {
      // After both halves, one copy
      assert(a_off >= sp->sparse_log_off + sizeof(rt_island_sparse_log_t));
      assert(a_off + b_bytes <= sp->total_bytes);
      assert(!(a_flags & RT_ISIG_TWO_STATE)
             || (x_off + b_bytes <= sp->total_bytes
                 && (a_flags & RT_ISIG_SPEC_ROWF)));
   }
   else if (a_flags & RT_ISIG_TWO_STATE) {
      const rt_island_sig_t *s = &(isl->sigs[idx]);
      uint32_t end = a_off + s->nwords * s->nelems * 8u;
      if (a_flags & RT_ISIG_SPEC_ROWF)
         end += RT_ISLAND_SPEC_ROWF_BYTES(s->nelems);
      assert(end <= sp->state_bytes);
      assert(x_off >= end && x_off + b_bytes <= sp->state_bytes);
      assert(b_bytes == s->width * s->nelems);
      (void)end;
   }
   else
      assert(a_off + b_bytes <= sp->state_bytes);
}

void rt_island_add_domain_a(void *handle, uint32_t dom_idx,
                            jit_handle_t ff_handle, jit_handle_t ff_handle_h)
{
   rt_island_t *isl = handle;
   assert(isl->spec != NULL && dom_idx < isl->ndomains);
   isl->spec->ff_handles[dom_idx] = ff_handle;
   isl->spec->ff_handles_h[dom_idx] = ff_handle_h;
}

// A signal that is neither an input nor written by the island, such as one
// used only as a flip-flop clock (sampled by the domain watch from the
// signal itself), has a copy in the state that is never updated nor loaded
static inline bool island_spec_sig_live(const rt_island_sig_t *s)
{
   return !!(s->flags & (RT_ISIG_IN | RT_ISIG_COMB_WRITTEN
                         | RT_ISIG_FF_WRITTEN));
}

// Convert the NELEMS elements of WIDTH bytes at SRC to packed words of NWORDS
// each, true if every byte was ZERO or ZERO + 1; a byte is a
// set bit iff it is ZERO + 1
static bool island_spec_pack_elems(uint64_t *words, const uint8_t *src,
                                   uint32_t nelems, uint32_t width,
                                   uint32_t nwords, uint8_t zero);

// Convert signal I of the island from the Mode B state B_STATE to the Mode A
// state A_STATE, true if every value was '0' or '1'
static bool island_spec_pack_sig(const rt_island_t *isl, uint32_t i,
                                 const uint8_t *b_state, uint8_t *a_state)
{
   const rt_island_spec_t *sp = isl->spec;
   const rt_island_sig_t *s = &(isl->sigs[i]);
   if (!island_spec_sig_live(s))
      return true;
   const uint8_t *src = b_state + s->a_off;
   uint8_t *dst = a_state + sp->a_off[i];
   if (!(sp->a_flags[i] & RT_ISIG_TWO_STATE)) {
      memcpy(dst, src, sp->b_bytes[i]);
      return true;
   }

   // Bit 0 of a packed element is its last byte ("lsb" of a downto vector),
   // as in the Mode A lowering
   const uint8_t zero = (sp->a_flags[i] & RT_ISIG_STD_LOGIC_ELEM) ? 2 : 0;
   return island_spec_pack_elems((uint64_t *)dst, src, s->nelems, s->width,
                                 s->nwords, zero);
}

// The exact inverse of island_spec_pack_sig for a '0'/'1' value
static void island_spec_unpack_sig(const rt_island_t *isl, uint32_t i,
                                   const uint8_t *a_state, uint8_t *b_state)
{
   const rt_island_spec_t *sp = isl->spec;
   const rt_island_sig_t *s = &(isl->sigs[i]);
   if (!island_spec_sig_live(s))
      return;
   uint8_t *dst = b_state + s->a_off;
   const uint8_t *src = a_state + sp->a_off[i];
   if (!(sp->a_flags[i] & RT_ISIG_TWO_STATE)) {
      memcpy(dst, src, sp->b_bytes[i]);
      return;
   }

   const uint8_t zero = (sp->a_flags[i] & RT_ISIG_STD_LOGIC_ELEM) ? 2 : 0;
   const uint64_t *words = (const uint64_t *)src;
   for (uint32_t e = 0; e < s->nelems; e++) {
      uint8_t *eb = dst + (size_t)e * s->width;
      const uint64_t *ew = words + (size_t)e * s->nwords;
      for (uint32_t k = 0; k < s->width; k++) {
         const uint32_t lsb = s->width - 1u - k;
         eb[k] = zero + (uint8_t)((ew[lsb / 64u] >> (lsb & 63u)) & 1u);
      }
   }
}

bool rt_island_spec_pack(const rt_island_t *isl, const uint8_t *b_state,
                         uint8_t *a_state)
{
   const rt_island_spec_t *sp = isl->spec;
   memset(a_state, 0, sp->state_bytes);
   memcpy(a_state, b_state, sp->hdr_bytes);

   bool clean = true;
   for (uint32_t i = 0; i < isl->nsigs; i++)
      clean &= island_spec_pack_sig(isl, i, b_state, a_state);
   return clean;
}

void rt_island_spec_unpack(const rt_island_t *isl, const uint8_t *a_state,
                           uint8_t *b_state)
{
   memcpy(b_state, a_state, isl->spec->hdr_bytes);
   for (uint32_t i = 0; i < isl->nsigs; i++)
      island_spec_unpack_sig(isl, i, a_state, b_state);
}

static void island_spec_setup(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   if (sp != NULL && sp->sv) {
      sp->force_sv = island_spec_force_a();
      return;
   }
   if (sp == NULL || !island_spec_force_a() || sp->sparse_log_off > 0)
      return;

   // NVC_ISLAND_SPEC_FORCE=A (test hook): every call converts the state to
   // Mode A, runs the Mode A function and converts back, or runs the Mode B
   // function when the state is not all '0'/'1' or the Mode A function
   // returned a deopt code
   sp->force_a = true;
   const size_t nbytes = (size_t)sp->stride * 2u;
   sp->buf = xmalloc_array(nbytes / 8u, sizeof(uint64_t));
   memset(sp->buf, 0, nbytes);
}

static void island_spec_free(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   if (sp == NULL)
      return;
   free(sp->ff_handles);
   free(sp->ff_handles_h);
   free(sp->a_off);
   free(sp->a_flags);
   free(sp->b_bytes);
   free(sp->x_off);
   free(sp->held_list);
   free(sp->buf);
   free(sp->fb_sigs);
   free(sp->fb_buf);
   free(sp);
   isl->spec = NULL;
}

static void island_spec_report(rt_island_mgr_t *mgr)
{
   // NVC_ISLAND_SPEC_STATS=1 prints to stdout, an absolute path appends
   // to that file
   const char *env = getenv("NVC_ISLAND_SPEC_STATS");
   if (env == NULL || *env == '\0')
      return;

   FILE *f = stdout;
   if (env[0] == '/' && (f = fopen(env, "a")) == NULL)
      return;

   uint32_t n_a = 0;
   for (unsigned i = 0; i < mgr->islands.count; i++)
      n_a += (mgr->islands.items[i]->spec != NULL);
   fprintf(f, "ISLAND_SPEC: islands=%u a_variant=%u\n", mgr->islands.count,
           n_a);

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      const rt_island_spec_t *sp = isl->spec;
      if (sp == NULL || !sp->force_a)
         continue;
      fprintf(f, "ISLAND_SPEC: island=%u calls_a=%"PRIu64" deopt literal=%"PRIu64
             " range=%"PRIu64" conv=%"PRIu64" report=%"PRIu64
             " state=%"PRIu64"\n", isl->isl_id, sp->calls_a,
             sp->deopts[RT_ISLAND_DEOPT_LITERAL],
             sp->deopts[RT_ISLAND_DEOPT_RANGE],
             sp->deopts[RT_ISLAND_DEOPT_CONV],
             sp->deopts[RT_ISLAND_DEOPT_REPORT],
             sp->deopts[RT_ISLAND_DEOPT_STATE]);
   }
   if (f != stdout)
      fclose(f);
   else
      fflush(stdout);
}

// Registers of an SV flip-flop domain that nothing outside the island state
// observes on a change (no direct link, output, activity byte, log or
// forces) are committed together: consecutive ones whose a and b planes are
// adjacent in the state form one run of words compared and copied at once,
// instead of one descriptor per register.  A run only combines registers
// with the same RT_IFF_COMB_READ so a change of the run wakes the
// combinational logic exactly when a change of one of its registers would.
// Offset in the next-state half of the overwritten NBA log of an SV island
// register (RT_ISIG_GLITCH_LOG), after its planes
static inline uint32_t island_glitch_log_off(const rt_island_sig_t *s)
{
   const uint32_t plane = s->nwords * s->nelems * 8u;
   return ((s->flags & RT_ISIG_TWO_STATE) ? s->a_off : s->b_off) + plane;
}

static bool island_ff_desc_mergeable(const rt_island_ff_desc_t *d)
{
   if (d->flags & (RT_IFF_STD_LOGIC9 | RT_IFF_SPARSE_RAM | RT_IFF_ACT
                   | RT_IFF_TOUCH_LOG | RT_IFF_HAS_NOTIFY))
      return false;
   return (d->flags & RT_IFF_TWO_STATE) || d->b_delta == d->count;
}

static int island_ff_desc_cmp(const void *a, const void *b)
{
   const uint32_t ao = ((const rt_island_ff_desc_t *)a)->a_off;
   const uint32_t bo = ((const rt_island_ff_desc_t *)b)->a_off;
   return (ao > bo) - (ao < bo);
}

static void island_merge_ff_runs(rt_island_domain_t *dom)
{
   if (dom->ff_runs == NULL)
      dom->ff_runs = island_acalloc(dom->isl->mgr, MAX(dom->n_write_sigs, 1),
                                    sizeof(rt_island_ff_desc_t));

   // The other descriptors keep their order; the runs follow them, merged
   // in state order as the registers are written in statement order
   uint32_t n = 0, nm = 0;
   rt_island_ff_desc_t *merge LOCAL =
      xmalloc_array(MAX(dom->n_write_sigs, 1), sizeof(rt_island_ff_desc_t));
   for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
      const rt_island_ff_desc_t *d = &(dom->ff_descs[j]);
      if (island_ff_desc_mergeable(d))
         merge[nm++] = *d;
      else
         dom->ff_runs[n++] = *d;
   }

   qsort(merge, nm, sizeof(rt_island_ff_desc_t), island_ff_desc_cmp);

   const uint32_t first_run = n;
   for (uint32_t j = 0; j < nm; j++) {
      const rt_island_ff_desc_t *d = &(merge[j]);
      const uint32_t nwords =
         (d->flags & RT_IFF_TWO_STATE) ? d->count : 2 * d->count;
      const uint16_t comb = d->flags & RT_IFF_COMB_READ;
      rt_island_ff_desc_t *prev = n > first_run ? &(dom->ff_runs[n - 1]) : NULL;
      if (prev != NULL && (prev->flags & RT_IFF_COMB_READ) == comb
          && prev->a_off + prev->count * 8u == d->a_off)
         prev->count += nwords;
      else {
         dom->ff_runs[n++] = (rt_island_ff_desc_t){
            .a_off   = d->a_off,
            .count   = nwords,
            .sig_idx = d->sig_idx,
            .flags   = RT_IFF_RUN | comb,
         };
      }
   }
   dom->n_ff_runs = n;
}

static void island_refresh_domain_descs(rt_island_t *isl)
{
   island_dom_prog_stale(isl->mgr);
   for (uint32_t d = 0; d < isl->ndomains; d++) {
      rt_island_domain_t *dom = &(isl->domains[d]);
      if (dom->n_write_sigs == 0)
         continue;
      if (dom->ff_descs == NULL)
         dom->ff_descs = island_acalloc(isl->mgr, dom->n_write_sigs,
                                        sizeof(rt_island_ff_desc_t));
      if (dom->glitch_resets == NULL)
         dom->glitch_resets = xmalloc_array(dom->n_write_sigs,
                                            sizeof(uint32_t));
      dom->n_glitch_resets = 0;
      dom->n_arm_words = 0;
      for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
         const uint32_t sidx = dom->write_sigs[j];
         const rt_island_sig_t *s = &(isl->sigs[sidx]);
         rt_island_ff_desc_t *fd = &(dom->ff_descs[j]);
         uint16_t fl = 0;
         if (s->flags & RT_ISIG_ARM_EVT) {
            if (dom->arm_words == NULL)
               dom->arm_words = xmalloc_array(dom->n_write_sigs,
                                              sizeof(uint32_t));
            dom->arm_words[dom->n_arm_words++] = s->a_off - 8;
         }
         if (s->flags & RT_ISIG_SPARSE_RAM)
            fl |= RT_IFF_SPARSE_RAM;
         else if (s->flags & RT_ISIG_STD_LOGIC9)
            fl |= RT_IFF_STD_LOGIC9;
         if (s->flags & RT_ISIG_TWO_STATE)
            fl |= RT_IFF_TWO_STATE;
         if (s->flags & (RT_ISIG_COMB_READ | RT_ISIG_COMB_WRITTEN))
            fl |= RT_IFF_COMB_READ;
         if (s->flags & RT_ISIG_ACT)
            fl |= RT_IFF_ACT;
         if (s->flags & RT_ISIG_DIRECT_LINK)
            fl |= RT_IFF_DIRECT_LINK;
         else if ((s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED))
                  && !(s->flags & RT_ISIG_PRUNED))
            fl |= RT_IFF_SYNC_OUT;
         if ((s->flags & RT_ISIG_TOUCH_LOG)
             && !(fl & (RT_IFF_SPARSE_RAM | RT_IFF_STD_LOGIC9)))
            fl |= RT_IFF_TOUCH_LOG;
         // The overwritten NBA values of a register only matter to those
         // woken by its changes; the log of another is only reset
         if ((s->flags & RT_ISIG_GLITCH_LOG)
             && !(fl & (RT_IFF_SPARSE_RAM | RT_IFF_STD_LOGIC9))) {
            if (fl & RT_IFF_HAS_NOTIFY)
               fl |= RT_IFF_GLITCH;
            else
               dom->glitch_resets[dom->n_glitch_resets++] =
                  island_glitch_log_off(s);
         }

         fd->a_off   = s->a_off;
         fd->count   = (fl & RT_IFF_STD_LOGIC9)
            ? (s->width * s->nelems * s->elem_size)
            : (s->nwords * s->nelems);
         if (s->flags & RT_ISIG_SPEC_ROWF) {   // Row clean bytes follow
            fd->count += RT_ISLAND_SPEC_ROWF_BYTES(s->nelems) / 8u;
            fl |= RT_IFF_SPEC_ROWF;
         }
         fd->sig_idx = sidx;
         fd->flags   = fl;
         if (!(fl & (RT_IFF_STD_LOGIC9 | RT_IFF_TWO_STATE))) {
            if (s->b_off >= s->a_off && ((s->b_off - s->a_off) & 7u) == 0
                && ((s->b_off - s->a_off) >> 3) < 0xFFFFu)
               fd->b_delta = (uint16_t)((s->b_off - s->a_off) >> 3);
            else
               fd->b_delta = 0xFFFFu;
         }
         else
            fd->b_delta = 0;
      }

      if (!isl->is_vhdl)
         island_merge_ff_runs(dom);
      else {
         const uint32_t lim = MIN(dom->n_write_sigs, 62u);
         bool all_2s_1w = (lim > 0);
         bool all_sl9 = (lim > 0);
         const uint16_t k2s = RT_IFF_STD_LOGIC9 | RT_IFF_SPARSE_RAM
            | RT_IFF_SPEC_ROWF | RT_IFF_TWO_STATE;
         const uint16_t ksl = RT_IFF_STD_LOGIC9 | RT_IFF_SPARSE_RAM
            | RT_IFF_SPEC_ROWF;
         for (uint32_t j = 0; j < lim && (all_2s_1w || all_sl9); j++) {
            const rt_island_ff_desc_t *fd = &(dom->ff_descs[j]);
            if ((fd->flags & k2s) != RT_IFF_TWO_STATE || fd->count != 1u)
               all_2s_1w = false;
            if ((fd->flags & ksl) != RT_IFF_STD_LOGIC9)
               all_sl9 = false;
         }
         dom->vhdl_ff_kind = all_2s_1w ? RT_VHDL_FF_TWO_STATE_1W
            : (all_sl9 ? RT_VHDL_FF_STD_LOGIC9 : RT_VHDL_FF_GENERIC);
      }
   }
}

static void island_spec_rt_setup(rt_island_t *isl);

static void island_dom_add_watches(rt_model_t *m, rt_island_domain_t *dom)
{
   const rt_island_t *isl = dom->isl;
   const rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
   assert(cs->sig != NULL);
   // An SV edge is detected when the clock changes (a VHDL process
   // tests the edge when it runs)
   const bool sv_edge = !(dom->edge_flags
                          & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
   dom->clk_watch = watch_new(m, island_clk_watch_cb, dom, WATCH_EVENT, 1);
   watch_set_inline_edge(dom->clk_watch, sv_edge);
   if (cs->sig->shared.flags & SIG_F_PACKED)
      model_set_event_cb(m, cs->sig, 0, 1, dom->clk_watch);
   else
      model_set_event_cb(m, cs->sig, dom_clk_off(dom, cs), 1, dom->clk_watch);

   if (dom->rst_sig_idx >= 0) {
      const rt_island_sig_t *rs = &(isl->sigs[dom->rst_sig_idx]);
      assert(rs->sig != NULL);
      dom->rst_watch = watch_new(m, island_rst_watch_cb, dom,
                                 WATCH_EVENT, 1);
      watch_set_inline_edge(dom->rst_watch, sv_edge
                            && !(dom->edge_flags & RT_IEDGE_RST_LEVEL));
      if (rs->sig->shared.flags & SIG_F_PACKED)
         model_set_event_cb(m, rs->sig, 0, 1, dom->rst_watch);
      else
         model_set_event_cb(m, rs->sig, dom_rst_off(dom, rs), 1,
                            dom->rst_watch);
   }
}

void rt_island_add_port_mirror(void *handle, uint32_t parent_sig_idx,
                               rt_signal_t *child_sig, uint32_t elem_off,
                               uint32_t width, bool is_out)
{
   rt_island_t *isl = handle;
   if (isl == NULL || child_sig == NULL || parent_sig_idx >= isl->nsigs)
      return;

   if (isl->n_port_mirrors == isl->cap_port_mirrors) {
      uint32_t ncap = isl->cap_port_mirrors ? isl->cap_port_mirrors * 2u : 8u;
      isl->port_mirrors = xrealloc_array(isl->port_mirrors, ncap,
                                         sizeof(rt_island_port_mirror_t));
      isl->cap_port_mirrors = ncap;
   }

   isl->port_mirrors[isl->n_port_mirrors++] = (rt_island_port_mirror_t){
      .isl            = isl,
      .parent_sig_idx = parent_sig_idx,
      .elem_off       = elem_off,
      .width          = width,
      .child_sig      = child_sig,
      .is_out         = is_out,
      .active         = false,
      .next_for_sig   = NULL,
   };
}

static void island_on_internal_obs(rt_model_t *m, rt_island_t *isl,
                                   rt_signal_t *sig);

static void island_register_port_mirrors(rt_island_t *isl)
{
   if (isl->n_port_mirrors == 0)
      return;
   rt_island_mgr_t *mgr = isl->mgr;
   if (mgr->port_mirror_map == NULL)
      mgr->port_mirror_map = hash_new(64);
   for (uint32_t i = 0; i < isl->n_port_mirrors; i++) {
      rt_island_port_mirror_t *pm = &(isl->port_mirrors[i]);
      pm->child_sig->shared.flags |= SIG_F_ISLAND;
      pm->next_for_sig = hash_get(mgr->port_mirror_map, pm->child_sig);
      hash_put(mgr->port_mirror_map, pm->child_sig, pm);
      if (pm->child_sig->shared.flags & SIG_F_OBSERVED) {
         if (pm->is_out) {
            pm->active = true;
            isl->has_active_port_mirrors = true;
         }
         rt_island_sig_t *ps = &(isl->sigs[pm->parent_sig_idx]);
         if (ps->sig != NULL)
            island_on_internal_obs(isl->model, isl, ps->sig);
      }
   }
}

bool rt_island_is_vhdl(const void *handle)
{
   return ((const rt_island_t *)handle)->is_vhdl;
}

void rt_island_finish(void *handle)
{
   rt_island_t *isl = handle;
   rt_model_t *m = isl->model;

   island_spec_setup(isl);
   island_spec_rt_setup(isl);
   island_register_port_mirrors(isl);

   uint32_t n_in = 0, n_out = 0, max_words = 1;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (s->sig == NULL)
         continue;
      if (s->nwords > max_words)
         max_words = s->nwords;
      if (s->flags & RT_ISIG_IN)
         n_in++;
      if ((s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
          == (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
         n_out++;
   }

   isl->n_in_sigs = n_in;
   if (n_in > 0) {
      isl->in_sigs = xmalloc_array(n_in, sizeof(uint32_t));
      isl->in_descs = island_acalloc(isl->mgr, n_in,
                                     sizeof(rt_island_in_desc_t));
      if (n_in > 64) {
         isl->dirty_in_nwords = (n_in + 63u) / 64u;
         isl->dirty_in_words = xcalloc_array(isl->dirty_in_nwords,
                                             sizeof(uint64_t));
      }
   }
   isl->n_out_sigs = n_out;
   if (n_out > 0)
      isl->out_sigs = xmalloc_array(n_out, sizeof(uint32_t));

   isl->scratch_words = max_words;
   isl->scratch = xcalloc_array(max_words * 2u, sizeof(uint64_t));

   if (isl->n_psls > 0)
      isl->mt_ff_unsafe = true;

   isl->is_vhdl = false;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      if (isl->sigs[i].flags & (RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9
                                | RT_ISIG_VHDL_SCHED)) {
         isl->is_vhdl = true;
         break;
      }
   }
   const bool allow_inline = !isl->is_vhdl
      || (isl->mgr->fast && !opt_get_int(OPT_SHUFFLE_PROCS));

   uint32_t in_pos = 0, out_pos = 0;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      rt_island_sig_t *s = &(isl->sigs[i]);
      if (s->sig == NULL)
         continue;

      if (s->flags & RT_ISIG_IN) {
         s->in_idx = in_pos;
         isl->in_sigs[in_pos] = i;
         rt_island_in_desc_t *id = &(isl->in_descs[in_pos]);
         id->sig_idx = i;
         if (s->flags & RT_ISIG_STD_LOGIC9) {
            const size_t elem_sz = s->elem_size;
            id->src    = s->sig->shared.data + (size_t)s->sig_offset * elem_sz;
            id->dst    = isl->state + s->a_off;
            id->nbytes = s->width * s->nelems * s->elem_size;
         }
         in_pos++;
         s->watch = watch_new(m, island_input_watch_cb, s, WATCH_EVENT, 1);
         watch_set_inline_island(s->watch, allow_inline);
         if (s->sig->shared.flags & SIG_F_PACKED)
            model_set_event_cb(m, s->sig, 0, 1, s->watch);
         else
            model_set_event_cb(m, s->sig, s->sig_offset,
                               (int)(s->width * s->nelems), s->watch);
      }
      if ((s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
          == (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
         isl->out_sigs[out_pos++] = i;

      if (s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN)) {
         s->sig->shared.flags |= SIG_F_ISLAND;
         s->sig->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);

         rt_island_sig_t *prev = hash_get(isl->mgr->sig_map, s->sig);
         s->next_owner = prev;
         hash_put(isl->mgr->sig_map, s->sig, s);
      }
   }

   for (uint32_t d = 0; d < isl->ndomains; d++) {
      rt_island_domain_t *dom = &(isl->domains[d]);
      if (dom->ff_handle == JIT_HANDLE_INVALID)
         continue;

      dom->needs_presync = false;
      island_dom_prog_stale(isl->mgr);
      for (uint32_t w = 0; w < dom->n_write_sigs; w++) {
         const uint32_t sidx = dom->write_sigs[w];
         const rt_island_sig_t *ws = &(isl->sigs[sidx]);
         if (ws->flags & (RT_ISIG_IN | RT_ISIG_COMB_WRITTEN)) {
            dom->needs_presync = true;
            break;
         }
         for (uint32_t d2 = 0; d2 < isl->ndomains && !dom->needs_presync; d2++) {
            if (d2 == d)
               continue;
            const rt_island_domain_t *od = &(isl->domains[d2]);
            for (uint32_t w2 = 0; w2 < od->n_write_sigs; w2++) {
               if (od->write_sigs[w2] == sidx) {
                  dom->needs_presync = true;
                  break;
               }
            }
         }
         if (dom->needs_presync)
            break;
      }

      island_dom_add_watches(m, dom);
   }

   // The reset writes the defaults again; for the state of a large memory
   // that is the first write of its pages
   if (isl->total_state_bytes < ISLAND_BIG_STATE || island_memrel_mode() == 0)
      island_init_state_defaults(isl);
   island_refresh_domain_descs(isl);
   island_init_act(isl);
   isl->initialized = true;
}

static inline void island_copy_bytes(uint8_t * restrict dst,
                                     const uint8_t * restrict src, size_t n)
{
   if (n == 1) {
      *dst = *src;
      return;
   }
   if (n == 32) {
      uint64_t s0, s1, s2, s3;
      memcpy(&s0, src, 8);      memcpy(&s1, src + 8, 8);
      memcpy(&s2, src + 16, 8); memcpy(&s3, src + 24, 8);
      memcpy(dst, &s0, 8);      memcpy(dst + 8, &s1, 8);
      memcpy(dst + 16, &s2, 8); memcpy(dst + 24, &s3, 8);
      return;
   }
   if (n <= 8) {
      if (n == 4) {
         uint32_t s4;
         memcpy(&s4, src, 4);
         memcpy(dst, &s4, 4);
      }
      else if (n == 8) {
         uint64_t s8;
         memcpy(&s8, src, 8);
         memcpy(dst, &s8, 8);
      }
      else if (n == 2) {
         uint16_t s2;
         memcpy(&s2, src, 2);
         memcpy(dst, &s2, 2);
      }
      else if (n >= 5) {
         uint32_t s0, s1;
         memcpy(&s0, src, 4);
         memcpy(&s1, src + n - 4, 4);
         memcpy(dst, &s0, 4);
         memcpy(dst + n - 4, &s1, 4);
      }
      else if (n == 3) {
         uint16_t s0;
         memcpy(&s0, src, 2);
         memcpy(dst, &s0, 2);
         dst[2] = src[2];
      }
      return;
   }
   if (n <= 16) {
      uint64_t s0, s1;
      memcpy(&s0, src, 8);
      memcpy(&s1, src + n - 8, 8);
      memcpy(dst, &s0, 8);
      memcpy(dst + n - 8, &s1, 8);
      return;
   }
   if (n < 32) {
      uint64_t s0, s1, s2, s3;
      memcpy(&s0, src, 8);
      memcpy(&s1, src + 8, 8);
      memcpy(&s2, src + n - 16, 8);
      memcpy(&s3, src + n - 8, 8);
      memcpy(dst, &s0, 8);
      memcpy(dst + 8, &s1, 8);
      memcpy(dst + n - 16, &s2, 8);
      memcpy(dst + n - 8, &s3, 8);
      return;
   }
   memcpy(dst, src, n);
}

__attribute__((noinline))
static bool island_bytes_diff_other(const uint8_t *a, const uint8_t *b,
                                    size_t n)
{
   if (n <= 8) {
      if (n == 2) {
         uint16_t x, y;
         memcpy(&x, a, 2);
         memcpy(&y, b, 2);
         return x != y;
      }
      if (n >= 5) {
         uint32_t x0, x1, y0, y1;
         memcpy(&x0, a, 4);         memcpy(&x1, a + n - 4, 4);
         memcpy(&y0, b, 4);         memcpy(&y1, b + n - 4, 4);
         return ((x0 ^ y0) | (x1 ^ y1)) != 0;
      }
      if (n == 3) {
         uint16_t x0, y0;
         memcpy(&x0, a, 2);
         memcpy(&y0, b, 2);
         return x0 != y0 || a[2] != b[2];
      }
      return false;
   }
   if (n <= 16) {
      uint64_t x0, x1, y0, y1;
      memcpy(&x0, a, 8);         memcpy(&x1, a + n - 8, 8);
      memcpy(&y0, b, 8);         memcpy(&y1, b + n - 8, 8);
      return ((x0 ^ y0) | (x1 ^ y1)) != 0;
   }
   if (n < 32) {
      uint64_t x0, x1, x2, x3, y0, y1, y2, y3;
      memcpy(&x0, a, 8);          memcpy(&x1, a + 8, 8);
      memcpy(&x2, a + n - 16, 8); memcpy(&x3, a + n - 8, 8);
      memcpy(&y0, b, 8);          memcpy(&y1, b + 8, 8);
      memcpy(&y2, b + n - 16, 8); memcpy(&y3, b + n - 8, 8);
      return ((x0 ^ y0) | (x1 ^ y1) | (x2 ^ y2) | (x3 ^ y3)) != 0;
   }
   if (n <= 64) {
      size_t off = 0;
      for (; off + 8u <= n; off += 8u) {
         uint64_t x, y;
         memcpy(&x, a + off, 8);
         memcpy(&y, b + off, 8);
         if (x != y)
            return true;
      }
      if (off < n) {
         uint64_t x, y;
         memcpy(&x, a + n - 8u, 8);
         memcpy(&y, b + n - 8u, 8);
         if (x != y)
            return true;
      }
      return false;
   }
   return memcmp(a, b, n) != 0;
}

static inline __attribute__((always_inline)) bool
island_bytes_diff(const uint8_t *a, const uint8_t *b, size_t n)
{
   if (n == 1)
      return *a != *b;
   if (n == 32) {
      uint64_t x0, x1, x2, x3, y0, y1, y2, y3;
      memcpy(&x0, a, 8);      memcpy(&x1, a + 8, 8);
      memcpy(&x2, a + 16, 8); memcpy(&x3, a + 24, 8);
      memcpy(&y0, b, 8);      memcpy(&y1, b + 8, 8);
      memcpy(&y2, b + 16, 8); memcpy(&y3, b + 24, 8);
      return ((x0 ^ y0) | (x1 ^ y1) | (x2 ^ y2) | (x3 ^ y3)) != 0;
   }
   if (n == 4) {
      uint32_t x, y;
      memcpy(&x, a, 4);
      memcpy(&y, b, 4);
      return x != y;
   }
   if (n == 8) {
      uint64_t x, y;
      memcpy(&x, a, 8);
      memcpy(&y, b, 8);
      return x != y;
   }
   return island_bytes_diff_other(a, b, n);
}

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
// Word-wise conversion between one-byte-per-bit VHDL signal storage and the
// packed two-state words of a Mode A island.  Bit 0 of the packed element is
// the last byte of the element; on a little-endian host byte j of the word
// array holds the bits of element bytes [width - 8(j+1), width - 8j).

#define ISL_ONES8  UINT64_C(0x0101010101010101)
#define ISL_HIGH8  UINT64_C(0x8080808080808080)
#define ISL_GATHER UINT64_C(0x8040201008040201)

// Eight bytes (byte 0 first) to eight bits (byte 0 in bit 7): bit set iff the
// byte is '1' or 'H' for std_logic, or an odd value without bit 1 otherwise
// (the same rule as a & ~b after std_logic_to_sv)
static inline uint8_t island_pack8_2s(uint64_t w, bool is_std)
{
   uint64_t bits;
   if (is_std) {
      const uint64_t y = (w & (ISL_ONES8 * 0xfb)) ^ (ISL_ONES8 * 0x03);
      const uint64_t nz = (((y & (ISL_ONES8 * 0x7f)) + (ISL_ONES8 * 0x7f)) | y)
         & ISL_HIGH8;
      bits = (~nz & ISL_HIGH8) >> 7;
   }
   else
      bits = w & ~(w >> 1) & ISL_ONES8;
   return (uint8_t)((bits * ISL_GATHER) >> 56);
}

// Bits of one packed element (width bits at ea) to one byte each
static inline void island_unpack_elem_2s(uint8_t *out, const uint64_t *ea,
                                         uint32_t width, uint64_t base)
{
   const uint8_t *eb = (const uint8_t *)ea;
   const uint32_t r = width & 7u;
   uint32_t k = width >> 3;

   if (r != 0) {
      const uint8_t x = eb[k] & (uint8_t)((1u << r) - 1u);
      uint64_t v = ((((uint64_t)x * ISL_ONES8) & UINT64_C(0x0102040810204080))
                    + (ISL_ONES8 * 0x7f)) >> 7;
      v = (v & ISL_ONES8) + base;
      memcpy(out, (const uint8_t *)&v + (8u - r), r);
      out += r;
   }
   while (k-- > 0) {
      uint64_t v = ((((uint64_t)eb[k] * ISL_ONES8)
                     & UINT64_C(0x0102040810204080))
                    + (ISL_ONES8 * 0x7f)) >> 7;
      v = (v & ISL_ONES8) + base;
      memcpy(out, &v, 8);
      out += 8;
   }
}

// One element of VHDL byte storage to packed two-state words
static inline void island_pack_elem_2s(uint64_t *ea, uint32_t nwords,
                                       const uint8_t *src, uint32_t width,
                                       bool is_std)
{
   uint8_t *eb = (uint8_t *)ea;
   const uint32_t r = width & 7u;
   uint32_t k = width >> 3;

   memset(ea, 0, nwords * sizeof(uint64_t));
   if (r != 0) {
      uint64_t w = 0;
      memcpy(&w, src, r);
      eb[k] = (uint8_t)(island_pack8_2s(w, is_std) >> (8u - r));
      src += r;
   }
   while (k-- > 0) {
      uint64_t w;
      memcpy(&w, src, 8);
      eb[k] = island_pack8_2s(w, is_std);
      src += 8;
   }
}

// One element of Verilog byte storage (bit 0 = a, bit 1 = b, the rule of
// the bit loop in island_sync_in_sig) to packed four-state words
static inline void island_pack_elem_4s(uint64_t *ea, uint64_t *eb,
                                       uint32_t nwords, const uint8_t *src,
                                       uint32_t width)
{
   uint8_t *pa = (uint8_t *)ea, *pb = (uint8_t *)eb;
   const uint32_t r = width & 7u;
   uint32_t k = width >> 3;

   memset(ea, 0, nwords * sizeof(uint64_t));
   memset(eb, 0, nwords * sizeof(uint64_t));
   if (r != 0) {
      uint64_t w = 0;
      memcpy(&w, src, r);
      pa[k] = (uint8_t)((((w & ISL_ONES8) * ISL_GATHER) >> 56) >> (8u - r));
      pb[k] = (uint8_t)(((((w >> 1) & ISL_ONES8) * ISL_GATHER) >> 56)
                        >> (8u - r));
      src += r;
   }
   while (k-- > 0) {
      uint64_t w;
      memcpy(&w, src, 8);
      pa[k] = (uint8_t)(((w & ISL_ONES8) * ISL_GATHER) >> 56);
      pb[k] = (uint8_t)((((w >> 1) & ISL_ONES8) * ISL_GATHER) >> 56);
      src += 8;
   }
}

// Eight bytes (byte 0 first) to eight bits (byte 0 in bit 7): bit set iff the
// byte is ONE8 / 0x01010101..., exact for every byte value
static inline uint8_t island_pack8_eq(uint64_t w, uint64_t one8)
{
   const uint64_t x = w ^ one8;
   const uint64_t nz = (((x & (ISL_ONES8 * 0x7f)) + (ISL_ONES8 * 0x7f)) | x)
      & ISL_HIGH8;
   const uint64_t bits = (~nz & ISL_HIGH8) >> 7;
   return (uint8_t)((bits * ISL_GATHER) >> 56);
}

static bool island_spec_pack_elems(uint64_t *words, const uint8_t *src,
                                   uint32_t nelems, uint32_t width,
                                   uint32_t nwords, uint8_t zero)
{
   const uint64_t zero8 = ISL_ONES8 * zero;
   const uint64_t one8 = ISL_ONES8 * (uint8_t)(zero + 1u);
   const uint32_t r = width & 7u;
   uint64_t bad = 0;

   memset(words, 0, (size_t)nwords * nelems * sizeof(uint64_t));
   for (uint32_t e = 0; e < nelems; e++, src += width) {
      const uint8_t *p = src;
      uint8_t *eb = (uint8_t *)(words + (size_t)e * nwords);
      uint32_t k = width >> 3;

      if (r != 0) {
         // The padding bytes of the last partial word read as a clean '0'
         uint64_t w = zero8;
         memcpy(&w, p, r);
         bad |= (w & (ISL_ONES8 * 0xfe)) ^ zero8;
         eb[k] = (uint8_t)(island_pack8_eq(w, one8) >> (8u - r));
         p += r;
      }
      while (k-- > 0) {
         uint64_t w;
         memcpy(&w, p, 8);
         bad |= (w & (ISL_ONES8 * 0xfe)) ^ zero8;
         eb[k] = island_pack8_eq(w, one8);
         p += 8;
      }
   }
   return bad == 0;
}
#else
static bool island_spec_pack_elems(uint64_t *words, const uint8_t *src,
                                   uint32_t nelems, uint32_t width,
                                   uint32_t nwords, uint8_t zero)
{
   memset(words, 0, (size_t)nwords * nelems * sizeof(uint64_t));
   bool clean = true;
   for (uint32_t e = 0; e < nelems; e++) {
      const uint8_t *eb = src + (size_t)e * width;
      uint64_t *ew = words + (size_t)e * nwords;
      for (uint32_t k = 0; k < width; k++) {
         const uint8_t v = eb[k] - zero;
         clean &= (v <= 1);
         if (v == 1) {
            const uint32_t lsb = width - 1u - k;
            ew[lsb / 64u] |= UINT64_C(1) << (lsb & 63u);
         }
      }
   }
   return clean;
}
#endif

// A new value was written into the island state of signal IDX: run the
// combinational processes that read it on the next call (see
// RT_ISLAND_ACT_BYTES)
static inline void island_act_mark(rt_island_t *isl, uint32_t idx)
{
   if (isl->act_on)
      isl->state[idx] = 1;
}

// Only the change bytes of RT_ISIG_ACT signals are read: the hot paths
// shared with Verilog islands test the signal flag
static inline void island_act_mark_sig(rt_island_t *isl,
                                       const rt_island_sig_t *s)
{
   if (s->flags & RT_ISIG_ACT)
      isl->state[s->sig_idx] = 1;
}

static bool island_spec_in_clean(const rt_island_sig_t *s);
static void island_spec_demote(rt_island_t *isl, rt_island_deopt_t why);
static bool island_spec_hold(rt_island_t *isl, uint32_t i, const uint8_t *cur);
static bool island_spec_unhold(rt_island_t *isl, uint32_t i,
                               const uint64_t *words);
static inline bool island_spec_bytes_clean(const uint8_t *p, size_t n,
                                           uint8_t zero);

static void island_sync_in_sig_raw(rt_island_t *isl, const rt_island_sig_t *s);
static inline void island_spec_sv_check_in(rt_island_t *isl,
                                           const rt_island_sig_t *s);

static void island_sync_in_sig(rt_island_t *isl, const rt_island_sig_t *s)
{
   island_snapshot_shadows(isl);
   island_sync_in_sig_raw(isl, s);
   island_spec_sv_check_in(isl, s);
}

static void island_sync_in_sig_raw(rt_island_t *isl, const rt_island_sig_t *s)
{
   if (unlikely(s->flags & RT_ISIG_SPEC_A)
       && (s->flags & (RT_ISIG_TWO_STATE | RT_ISIG_SPEC_HELD))) {
      // Mode A island: convert and check in one pass; a value other than
      // '0'/'1' is held as Mode B bytes (island_spec_hold), or converts
      // the island back to Mode B when it cannot be
      const rt_signal_t *sig = s->sig;
      const uint32_t idx = (uint32_t)(s - isl->sigs);
      if ((s->flags & RT_ISIG_SPEC_HELD)
          && (sig->shared.flags & SIG_F_PACKED))
         island_spec_demote(isl, RT_ISLAND_DEOPT_INPUT);
      else if (s->flags & RT_ISIG_SPEC_HELD) {
         const uint8_t *src = sig->shared.data + s->sig_offset;
         const size_t nbytes = (size_t)s->width * s->nelems;
         island_act_mark_sig(isl, s);
         island_copy_bytes(isl->state + s->a_off, src, nbytes);
         const uint8_t zero = island_sig_is_std(sig, s->flags) ? 2u : 0u;
         if (island_spec_bytes_clean(src, nbytes, zero))
            island_spec_unhold(isl, idx, NULL);
         return;
      }
      else if (!(sig->shared.flags & SIG_F_PACKED)) {
         const uint8_t zero = island_sig_is_std(sig, s->flags) ? 2u : 0u;
         const uint8_t *src = sig->shared.data + s->sig_offset;
         if (island_spec_pack_elems((uint64_t *)(isl->state + s->a_off),
                                    src, s->nelems, s->width, s->nwords,
                                    zero)) {
            island_act_mark_sig(isl, s);
            return;
         }
         if (!island_spec_hold(isl, idx, src))
            island_spec_demote(isl, RT_ISLAND_DEOPT_INPUT);
      }
      else if (!island_spec_in_clean(s))
         island_spec_demote(isl, RT_ISLAND_DEOPT_INPUT);
   }

   island_act_mark_sig(isl, s);
   rt_signal_t *sig = s->sig;
   const uint32_t width = s->width;
   const uint32_t nelems = s->nelems;

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const size_t elem_sz = s->elem_size;
      const size_t nbytes = (size_t)width * nelems * elem_sz;
      const uint8_t *src = sig->shared.data + (size_t)s->sig_offset * elem_sz;
      uint8_t *dst = isl->state + s->a_off;
      island_copy_bytes(dst, src, nbytes);
      return;
   }

   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   uint64_t *dst_a = (uint64_t *)(isl->state + s->a_off);
   uint64_t *dst_b = two_state ? NULL : (uint64_t *)(isl->state + s->b_off);

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = sig_is4 ? src_a + sig_nw : NULL;

      if (nelems == 1 && s->sig_offset == 0 && width == sig_w) {
         const uint64_t top_mask = island_top_mask(width);
         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t msk = (w == nwords - 1) ? top_mask : ~UINT64_C(0);
            uint64_t a = src_a[w] & msk;
            uint64_t b = (src_b != NULL) ? (src_b[w] & msk) : 0;
            if (two_state) {
               a &= ~b;
               dst_a[w] = a;
            }
            else {
               dst_a[w] = a;
               dst_b[w] = b;
            }
         }
         return;
      }

      // Sliced / collapsed packed signal (msb_off = sig_offset .. width*nelems)
      for (uint32_t e = 0; e < nelems; e++) {
         uint64_t *ea = dst_a + e * nwords;
         uint64_t *eb = dst_b != NULL ? dst_b + e * nwords : NULL;
         memset(ea, 0, nwords * sizeof(uint64_t));
         if (eb != NULL)
            memset(eb, 0, nwords * sizeof(uint64_t));

         for (uint32_t i = 0; i < width; i++) {
            const uint32_t msb_bit = (uint32_t)s->sig_offset + e * width + i;
            const uint32_t sig_bit = sig_w - 1u - msb_bit;
            const uint32_t dst_bit = width - 1u - i;
            const uint64_t a = (src_a[sig_bit / 64u] >> (sig_bit & 63u)) & 1u;
            const uint64_t b = src_b != NULL
               ? ((src_b[sig_bit / 64u] >> (sig_bit & 63u)) & 1u) : 0;
            const uint64_t aval = two_state ? (a & ~b) : a;
            if (aval)
               ea[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
            if (eb != NULL && b)
               eb[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
         }
      }
      return;
   }

   const uint8_t *bytes = sig->shared.data + s->sig_offset;
   const bool is_std = island_sig_is_std(sig, s->flags);

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
   if (two_state && (nelems != 1 || width != 1)) {
      for (uint32_t e = 0; e < nelems; e++)
         island_pack_elem_2s(dst_a + e * nwords, nwords, bytes + e * width,
                             width, is_std);
      return;
   }
   if (!two_state && !is_std && nelems > 1) {
      // Memories: word-wise, the bit loop below costs seconds at reset on
      // arrays of millions of bits
      for (uint32_t e = 0; e < nelems; e++)
         island_pack_elem_4s(dst_a + e * nwords, dst_b + e * nwords, nwords,
                             bytes + (size_t)e * width, width);
      return;
   }
#endif

   if (nelems == 1 && width == 1) {
      const uint8_t raw = is_std ? std_logic_to_sv(bytes[0]) : (bytes[0] & 3u);
      const uint64_t a = raw & 1u;
      const uint64_t b = (raw >> 1) & 1u;
      dst_a[0] = two_state ? (a & ~b) : a;
      if (dst_b != NULL)
         dst_b[0] = b;
      return;
   }

   if (nelems == 1 && width <= 64) {
      uint64_t a = 0, b = 0;
      if (is_std) {
         for (uint32_t i = 0; i < width; i++) {
            const uint8_t raw = std_logic_to_sv(bytes[i]);
            a = (a << 1) | (raw & 1u);
            b = (b << 1) | ((raw >> 1) & 1u);
         }
      }
      else {
         uint32_t i = 0;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
         if (isl->mgr->fast) {
            for (; i + 8u <= width; i += 8u) {
               uint64_t w;
               memcpy(&w, bytes + i, 8);
               const uint64_t a8 = w & 0x0101010101010101ULL;
               const uint64_t b8 = (w >> 1) & 0x0101010101010101ULL;
               a = (a << 8) | ((a8 * 0x8040201008040201ULL) >> 56);
               b = (b << 8) | ((b8 * 0x8040201008040201ULL) >> 56);
            }
         }
#endif
         for (; i < width; i++) {
            const uint8_t raw = bytes[i];
            a = (a << 1) | (raw & 1u);
            b = (b << 1) | ((raw >> 1) & 1u);
         }
      }
      dst_a[0] = two_state ? (a & ~b) : a;
      if (dst_b != NULL)
         dst_b[0] = b;
      return;
   }

   for (uint32_t e = 0; e < nelems; e++) {
      uint64_t *ea = dst_a + e * nwords;
      uint64_t *eb = dst_b != NULL ? dst_b + e * nwords : NULL;
      memset(ea, 0, nwords * sizeof(uint64_t));
      if (eb != NULL)
         memset(eb, 0, nwords * sizeof(uint64_t));

      const uint8_t *ebytes = bytes + e * width;
      for (uint32_t i = 0; i < width; i++) {
         const uint8_t raw = is_std ? std_logic_to_sv(ebytes[i]) : ebytes[i];
         const uint32_t bit = width - 1u - i;
         const uint64_t a = raw & 1u;
         const uint64_t b = (raw >> 1) & 1u;
         const uint64_t aval = two_state ? (a & ~b) : a;
         if (aval)
            ea[bit / 64u] |= UINT64_C(1) << (bit & 63u);
         if (eb != NULL && b)
            eb[bit / 64u] |= UINT64_C(1) << (bit & 63u);
      }
   }
}

static inline void island_sync_in_desc(rt_island_t *isl,
                                       const rt_island_in_desc_t *d, bool act)
{
   island_snapshot_shadows(isl);
   WSTAT_COUNT(&(isl->sigs[d->sig_idx]), 1);
   if (likely(d->src != NULL)) {
      if (act)
         isl->state[d->sig_idx] = 1;
      island_copy_bytes(d->dst, d->src, d->nbytes);
   }
   else
      island_sync_in_sig(isl, &(isl->sigs[d->sig_idx]));
}

static void island_sync_dirty_inputs(rt_island_t *isl)
{
   island_snapshot_shadows(isl);
   if (likely(isl->n_in_sigs <= 64)) {
      uint64_t msk = isl->dirty_in_mask;
      if (msk == 0)
         return;
      isl->dirty_in_mask = 0;
      const rt_island_in_desc_t *descs = isl->in_descs;
      if (isl->act_on) {
         while (msk != 0) {
            const unsigned idx = (unsigned)__builtin_ctzll(msk);
            msk &= msk - 1u;
            island_sync_in_desc(isl, &(descs[idx]), true);
         }
      }
      else {
         while (msk != 0) {
            const unsigned idx = (unsigned)__builtin_ctzll(msk);
            msk &= msk - 1u;
            island_sync_in_desc(isl, &(descs[idx]), false);
         }
      }
   }
   else if (isl->dirty_in_words != NULL) {
      const rt_island_in_desc_t *descs = isl->in_descs;
      for (uint32_t w = 0; w < isl->dirty_in_nwords; w++) {
         uint64_t msk = isl->dirty_in_words[w];
         if (msk == 0)
            continue;
         isl->dirty_in_words[w] = 0;
         const uint32_t base = w << 6;
         while (msk != 0) {
            const unsigned idx = (unsigned)__builtin_ctzll(msk);
            msk &= msk - 1u;
            island_sync_in_desc(isl, &(descs[base + idx]), isl->act_on);
         }
      }
   }
}

static inline const uint8_t *island_spec_rowf(const rt_island_t *isl,
                                              const rt_island_sig_t *s)
{
   return isl->state + s->a_off + (size_t)s->nwords * s->nelems * 8u;
}

static inline const uint8_t *island_spec_row_x(const rt_island_t *isl,
                                               const rt_island_sig_t *s)
{
   return isl->state + isl->spec->x_off[s->sig_idx];
}

static void island_clk_fanout(rt_model_t *m, rt_island_t *isl,
                              const rt_island_sig_t *s);

// Whether an SV island output publish happens during reset or the first delta
// cycle at time zero: a value with no 0 or 1 bit (or no 1 bit for a 2-state
// signal) updates kernel storage and non-event readers without waking
// event-waiting always @(...) blocks (matching fire_init_events / svsim).
static inline bool island_in_t0_init(rt_model_t *m, const rt_island_t *isl,
                                     const rt_island_sig_t *s)
{
   if (likely(model_now(m, NULL) > 0))
      return false;
   if ((s->flags & RT_ISIG_VHDL) || isl->mgr->in_ext_put)
      return false;
   unsigned deltas;
   return model_in_reset(m) || (model_now(m, &deltas) == 0 && deltas == 0);
}

static inline void island_deposit_sig(rt_model_t *m, const rt_island_t *isl,
                                      const rt_island_sig_t *s,
                                      rt_signal_t *sig, const void *values,
                                      int offset, size_t count)
{
   if (unlikely(island_in_t0_init(m, isl, s))) {
      const bool prev = rt_island_set_t0_filter(m, true);
      deposit_signal(m, sig, values, offset, count);
      rt_island_set_t0_filter(m, prev);
   }
   else
      deposit_signal(m, sig, values, offset, count);
}

static inline void island_deposit_packed_sig(rt_model_t *m,
                                             const rt_island_t *isl,
                                             const rt_island_sig_t *s,
                                             rt_signal_t *sig,
                                             uint32_t msb_off, uint32_t count,
                                             uint64_t a_val, uint64_t b_val,
                                             uint32_t src_flags)
{
   if (unlikely(island_in_t0_init(m, isl, s))) {
      const bool prev = rt_island_set_t0_filter(m, true);
      rt_island_deposit_packed(m, sig, msb_off, count, a_val, b_val,
                               src_flags);
      rt_island_set_t0_filter(m, prev);
   }
   else
      rt_island_deposit_packed(m, sig, msb_off, count, a_val, b_val,
                               src_flags);
}

__attribute__((noinline))
static void island_sync_out_sig_slow(rt_model_t *m, rt_island_t *isl,
                                     rt_island_sig_t *s)
{
   if (unlikely(s->flags & RT_ISIG_CLK_FANOUT))
      island_clk_fanout(m, isl, s);
   WSTAT_COUNT(s, 2);
   rt_signal_t *sig = s->sig;
   const uint32_t width = s->width;
   const uint32_t nelems = s->nelems;

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const uint32_t total = width * nelems;
      const size_t elem_sz = s->elem_size;
      const size_t nbytes = (size_t)total * elem_sz;
      const uint8_t *src = isl->state + s->a_off;
      const uint8_t *cur = sig->shared.data + (size_t)s->sig_offset * elem_sz;
      if (island_bytes_diff(cur, src, nbytes)) {
         WSTAT_COUNT(s, 3);
         deposit_signal(m, sig, src, s->sig_offset, total);
      }
      return;
   }

   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const uint64_t top_mask = island_top_mask(width);

   if (isl->mgr->fast && nelems == 1 && nwords == 1
       && (s->flags & RT_ISIG_SOLE_OWNER)
       && !(s->flags & RT_ISIG_SPEC_ROWF)
       && !isl->has_forces && s->ext_write_watch == NULL) {
      const uint64_t a0 = src_a[0] & top_mask;
      const uint64_t b0 = src_b != NULL ? (src_b[0] & top_mask) : 0u;
      if ((s->flags & RT_ISIG_LAST_OUT_VALID)
          && s->last_out_a == a0 && s->last_out_b == b0)
         return;
      s->last_out_a = a0;
      s->last_out_b = b0;
      s->flags |= RT_ISIG_LAST_OUT_VALID;
   }

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *cur_a = (const uint64_t *)sig->shared.data;
      const uint64_t *cur_b = sig_is4 ? cur_a + sig_nw : NULL;

      if (nelems == 1 && s->sig_offset == 0 && width == sig_w) {
         bool changed = false;
         for (uint32_t w = 0; w < nwords && !changed; w++) {
            const uint64_t msk = (w == nwords - 1) ? top_mask : ~UINT64_C(0);
            const uint64_t na = src_a[w] & msk;
            const uint64_t nb = (sig_is4 && src_b != NULL) ? (src_b[w] & msk) : 0;
            if ((cur_a[w] & msk) != na)
               changed = true;
            else if (sig_is4 && ((cur_b[w] & msk) != nb))
               changed = true;
         }
         if (!changed)
            return;

         if (nwords == 1) {
            const uint64_t a0 = src_a[0] & top_mask;
            const uint64_t b0 = src_b != NULL ? (src_b[0] & top_mask) : 0;
            island_deposit_packed_sig(m, isl, s, sig, 0, width, a0, b0,
                                      PACK_SRC_SCALAR
                                      | (two_state ? PACK_SRC_VEC2 : 0));
         }
         else {
            island_deposit_packed_sig(m, isl, s, sig, 0, width,
                                      (uint64_t)(uintptr_t)src_a,
                                      (uint64_t)(uintptr_t)src_b,
                                      two_state ? PACK_SRC_VEC2 : 0);
         }
         return;
      }

      for (uint32_t e = 0; e < nelems; e++) {
         const uint64_t *ea = src_a + e * nwords;
         const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
         const uint32_t msb_off = (uint32_t)s->sig_offset + e * width;
         if (nwords == 1) {
            const uint64_t na = ea[0] & top_mask;
            const uint64_t nb = eb != NULL ? (eb[0] & top_mask) : 0;
            if (isl->mgr->fast) {
               const uint32_t lsb_lo = sig_w - msb_off - width;
               const uint32_t widx = lsb_lo >> 6;
               const uint32_t bshift = lsb_lo & 63u;
               uint64_t ca = cur_a[widx] >> bshift;
               if (bshift + width > 64u)
                  ca |= cur_a[widx + 1u] << (64u - bshift);
               bool changed = ((ca & top_mask) != na);
               if (!changed && sig_is4) {
                  uint64_t cb = cur_b[widx] >> bshift;
                  if (bshift + width > 64u)
                     cb |= cur_b[widx + 1u] << (64u - bshift);
                  changed = ((cb & top_mask) != nb);
               }
               if (!changed)
                  continue;
            }
            island_deposit_packed_sig(m, isl, s, sig, msb_off, width, na, nb,
                                      PACK_SRC_SCALAR
                                      | (two_state ? PACK_SRC_VEC2 : 0));
         }
         else {
            if (isl->mgr->fast) {
               const uint32_t lsb_lo = sig_w - msb_off - width;
               const uint32_t bshift = lsb_lo & 63u;
               bool changed = false;
               for (uint32_t w = 0; w < nwords && !changed; w++) {
                  const uint64_t msk = (w == nwords - 1u)
                     ? top_mask : ~UINT64_C(0);
                  const uint32_t widx = (lsb_lo >> 6) + w;
                  uint64_t ca = cur_a[widx] >> bshift;
                  if (bshift != 0 && (widx + 1u) < sig_nw)
                     ca |= cur_a[widx + 1u] << (64u - bshift);
                  if ((ca & msk) != (ea[w] & msk))
                     changed = true;
                  else if (sig_is4) {
                     uint64_t cb = cur_b[widx] >> bshift;
                     if (bshift != 0 && (widx + 1u) < sig_nw)
                        cb |= cur_b[widx + 1u] << (64u - bshift);
                     const uint64_t nb = eb != NULL ? (eb[w] & msk) : 0;
                     if ((cb & msk) != nb)
                        changed = true;
                  }
               }
               if (!changed)
                  continue;
            }
            island_deposit_packed_sig(m, isl, s, sig, msb_off, width,
                                      (uint64_t)(uintptr_t)ea,
                                      (uint64_t)(uintptr_t)eb,
                                      two_state ? PACK_SRC_VEC2 : 0);
         }
      }
      return;
   }

   const bool is_std = island_sig_is_std(sig, s->flags);

   if (nelems == 1 && width == 1 && !(s->flags & RT_ISIG_SPEC_ROWF)) {
      const uint8_t a = (uint8_t)(src_a[0] & 1u);
      const uint8_t b = src_b != NULL ? (uint8_t)(src_b[0] & 1u) : 0u;
      const uint8_t sv = (uint8_t)(a | (b << 1));
      const uint8_t out_b = is_std ? sv_to_std_logic(sv) : sv;
      if (sig->shared.data[s->sig_offset] != out_b)
         island_deposit_sig(m, isl, s, sig, &out_b, s->sig_offset, 1);
      return;
   }

   if (nelems == 1 && width <= 64 && !(s->flags & RT_ISIG_SPEC_ROWF)) {
      uint8_t out_bytes[64];
      const uint64_t a0 = src_a[0] & top_mask;
      const uint64_t b0 = src_b != NULL ? (src_b[0] & top_mask) : 0u;
      if (b0 == 0) {
         const uint8_t base = is_std ? 2u : 0u;
         uint32_t i = 0;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
         if (isl->mgr->fast) {
            const uint64_t base_bcast = is_std ? 0x0202020202020202ULL : 0ULL;
            for (; i + 8u <= width; i += 8u) {
               const uint8_t byte = (uint8_t)(a0 >> (width - 8u - i));
               uint64_t v = ((((uint64_t)byte * 0x0101010101010101ULL)
                              & 0x0102040810204080ULL)
                             + 0x7f7f7f7f7f7f7f7fULL) >> 7;
               v = (v & 0x0101010101010101ULL) + base_bcast;
               memcpy(out_bytes + i, &v, 8);
            }
         }
#endif
         for (; i < width; i++)
            out_bytes[i] = (uint8_t)(base + ((a0 >> (width - 1u - i)) & 1u));
      }
      else if (is_std) {
         for (uint32_t i = 0; i < width; i++) {
            const uint32_t shift = width - 1u - i;
            const uint8_t sv = (uint8_t)(((a0 >> shift) & 1u)
                                         | (((b0 >> shift) & 1u) << 1));
            out_bytes[i] = sv_to_std_logic(sv);
         }
      }
      else {
         for (uint32_t i = 0; i < width; i++) {
            const uint32_t shift = width - 1u - i;
            out_bytes[i] = (uint8_t)(((a0 >> shift) & 1u)
                                     | (((b0 >> shift) & 1u) << 1));
         }
      }
      const uint8_t *cur = sig->shared.data + s->sig_offset;
      if (memcmp(cur, out_bytes, width) != 0)
         island_deposit_sig(m, isl, s, sig, out_bytes, s->sig_offset, width);
      return;
   }

   const uint32_t total = width * nelems;
   uint8_t stack_buf[64];
   uint8_t *heap_buf = NULL;
   uint8_t *out_bytes = stack_buf;
   if (total > sizeof(stack_buf)) {
      heap_buf = xmalloc(total);
      out_bytes = heap_buf;
   }

   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

   for (uint32_t e = 0; e < nelems; e++) {
      if (unlikely(rowf && rf[e])) {
         memcpy(out_bytes + (size_t)e * width, rx + (size_t)e * width, width);
         continue;
      }
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      for (uint32_t i = 0; i < width; i++) {
         const uint32_t bit = width - 1u - i;
         const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
         const uint8_t b = (eb != NULL)
            ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
         const uint8_t sv = (uint8_t)(a | (b << 1));
         out_bytes[e * width + i] = is_std ? sv_to_std_logic(sv) : sv;
      }
   }

   const uint8_t *cur = sig->shared.data + s->sig_offset;
   if (memcmp(cur, out_bytes, total) != 0)
      island_deposit_sig(m, isl, s, sig, out_bytes, s->sig_offset, total);

   free(heap_buf);
}

// Most calls find the value of a one word output unchanged: that case is
// decided here without the frame of the full function (the same memo test
// as the start of island_sync_out_sig_slow)
static inline void island_sync_out_sig(rt_model_t *m, rt_island_t *isl,
                                       rt_island_sig_t *s)
{
   const uint32_t memo_mask = RT_ISIG_CLK_FANOUT | RT_ISIG_SPEC_ROWF
      | RT_ISIG_STD_LOGIC9 | RT_ISIG_LAST_OUT_VALID | RT_ISIG_SOLE_OWNER;
   if (likely((s->flags & memo_mask)
              == (RT_ISIG_LAST_OUT_VALID | RT_ISIG_SOLE_OWNER))
       && s->nelems == 1 && s->nwords == 1 && isl->mgr->fast
       && !isl->has_forces && s->ext_write_watch == NULL) {
      const uint64_t top_mask = island_top_mask(s->width);
      const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
      const uint64_t a0 = src_a[0] & top_mask;
      const uint64_t b0 = (s->flags & RT_ISIG_TWO_STATE)
         ? 0u : (((const uint64_t *)(isl->state + s->b_off))[0] & top_mask);
      if (s->last_out_a == a0 && s->last_out_b == b0) {
         WSTAT_COUNT(s, 2);
         return;
      }
   }

   island_sync_out_sig_slow(m, isl, s);
}

static void island_sync_out_slice(rt_model_t *m, rt_island_t *isl,
                                  rt_island_sig_t *s,
                                  uint32_t local_off, uint32_t local_cnt)
{
   if (local_cnt == 0)
      return;
   // The kernel copy was given back: nothing reads it until an observer
   // attaches, which refills it from the island state
   if (unlikely(s->mem_released))
      return;
   if (local_off == 0 && local_cnt >= s->width * s->nelems) {
      island_sync_out_sig(m, isl, s);
      return;
   }
   s->flags &= ~RT_ISIG_LAST_OUT_VALID;

   rt_signal_t *sig = s->sig;
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const uint32_t sig_off = (uint32_t)s->sig_offset + local_off;
      const size_t elem_sz = s->elem_size;
      const uint8_t *src = isl->state + s->a_off + (size_t)local_off * elem_sz;
      if (memcmp(sig->shared.data + (size_t)sig_off * elem_sz, src,
                 (size_t)local_cnt * elem_sz) != 0)
         deposit_signal(m, sig, src, (int)sig_off, (int)local_cnt);
      return;
   }

   const uint32_t width = s->width;
   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);

   if (sig->shared.flags & SIG_F_PACKED) {
      if (local_cnt <= 64) {
         uint64_t a = 0, b = 0;
         for (uint32_t k = 0; k < local_cnt; k++) {
            const uint32_t pos = local_off + k;
            const uint32_t e = pos / width;
            const uint32_t bit = width - 1u - (pos % width);
            const uint64_t *ea = src_a + e * nwords;
            const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
            const uint64_t ba = (ea[bit / 64u] >> (bit & 63u)) & 1u;
            const uint64_t bb = eb != NULL
               ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
            a = (a << 1) | ba;
            b = (b << 1) | bb;
         }
         island_deposit_packed_sig(m, isl, s, sig,
                                   (uint32_t)s->sig_offset + local_off,
                                   local_cnt, a, b,
                                   PACK_SRC_SCALAR
                                   | (two_state ? PACK_SRC_VEC2 : 0));
      }
      else {
         const uint32_t out_nw = (local_cnt + 63u) / 64u;
         uint64_t *wa = xcalloc_array(out_nw * 2u, sizeof(uint64_t));
         uint64_t *wb = wa + out_nw;
         for (uint32_t k = 0; k < local_cnt; k++) {
            const uint32_t pos = local_off + k;
            const uint32_t e = pos / width;
            const uint32_t bit = width - 1u - (pos % width);
            const uint64_t *ea = src_a + e * nwords;
            const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
            const uint64_t ba = (ea[bit / 64u] >> (bit & 63u)) & 1u;
            const uint64_t bb = eb != NULL
               ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
            const uint32_t dst_bit = local_cnt - 1u - k;
            if (ba)
               wa[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
            if (bb)
               wb[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
         }
         island_deposit_packed_sig(m, isl, s, sig,
                                   (uint32_t)s->sig_offset + local_off,
                                   local_cnt, (uint64_t)(uintptr_t)wa,
                                   (uint64_t)(uintptr_t)wb,
                                   two_state ? PACK_SRC_VEC2 : 0);
         free(wa);
      }
      return;
   }

   const bool is_std = island_sig_is_std(sig, s->flags);
   uint8_t stack_buf[64];
   uint8_t *heap_buf = NULL;
   uint8_t *out_bytes = stack_buf;
   if (local_cnt > sizeof(stack_buf)) {
      heap_buf = xmalloc(local_cnt);
      out_bytes = heap_buf;
   }

   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

   for (uint32_t k = 0; k < local_cnt; k++) {
      const uint32_t pos = local_off + k;
      const uint32_t e = pos / width;
      if (unlikely(rowf && rf[e])) {
         out_bytes[k] = rx[pos];
         continue;
      }
      const uint32_t bit = width - 1u - (pos % width);
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
      const uint8_t b = eb != NULL
         ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
      const uint8_t sv = (uint8_t)(a | (b << 1));
      out_bytes[k] = is_std ? sv_to_std_logic(sv) : sv;
   }

   const uint32_t sig_off = (uint32_t)s->sig_offset + local_off;
   if (memcmp(sig->shared.data + sig_off, out_bytes, local_cnt) != 0)
      island_deposit_sig(m, isl, s, sig, out_bytes, (int)sig_off,
                         (int)local_cnt);

   free(heap_buf);
}

static void island_sync_sig_raw_to(rt_island_t *isl, const rt_island_sig_t *s,
                                   rt_signal_t *sig, int32_t sig_offset,
                                   bool update_last)
{
   // Before the first delta cycle the island state already holds the
   // values of signals written by always_comb blocks, which are published
   // at time zero (see rt_island_eval_sv_reset)
   if (unlikely(isl->mgr->late_pending) && (s->flags & RT_ISIG_RESET_LATE))
      return;

   const uint32_t width = s->width;
   const uint32_t nelems = s->nelems;

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const size_t elem_sz = s->elem_size;
      const size_t total_bytes = (size_t)width * nelems * elem_sz;
      const size_t byte_off = (size_t)sig_offset * elem_sz;
      uint8_t *dst = sig->shared.data + byte_off;
      memcpy(dst, isl->state + s->a_off, total_bytes);
      if (update_last)
         memcpy(sig->shared.data + sig->shared.size + byte_off,
                dst, total_bytes);
      return;
   }

   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const uint64_t top_mask = island_top_mask(width);

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      uint64_t *eff_a = (uint64_t *)sig->shared.data;
      uint64_t *eff_b = sig_is4 ? eff_a + sig_nw : NULL;
      uint64_t *last_a = (uint64_t *)(sig->shared.data + sig->shared.size);
      uint64_t *last_b = sig_is4 ? last_a + sig_nw : NULL;

      if (nelems == 1 && sig_offset == 0 && width == sig_w) {
         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t msk = (w == nwords - 1) ? top_mask : ~UINT64_C(0);
            const uint64_t na = src_a[w] & msk;
            const uint64_t nb = (sig_is4 && src_b != NULL)
               ? (src_b[w] & msk) : 0;
            eff_a[w] = na;
            if (eff_b != NULL)
               eff_b[w] = nb;
            if (update_last) {
               last_a[w] = na;
               if (last_b != NULL)
                  last_b[w] = nb;
            }
         }
         return;
      }

      for (uint32_t e = 0; e < nelems; e++) {
         const uint64_t *ea = src_a + e * nwords;
         const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
         for (uint32_t i = 0; i < width; i++) {
            const uint32_t msb_bit = (uint32_t)sig_offset + e * width + i;
            const uint32_t sig_bit = sig_w - 1u - msb_bit;
            const uint32_t src_bit = width - 1u - i;
            const uint64_t a = (ea[src_bit / 64u] >> (src_bit & 63u)) & 1u;
            const uint64_t b = eb != NULL
               ? ((eb[src_bit / 64u] >> (src_bit & 63u)) & 1u) : 0;
            const uint64_t bit = UINT64_C(1) << (sig_bit & 63u);
            const uint32_t widx = sig_bit / 64u;
            eff_a[widx] = (eff_a[widx] & ~bit) | (a ? bit : 0);
            if (eff_b != NULL)
               eff_b[widx] = (eff_b[widx] & ~bit) | (b ? bit : 0);
            if (update_last) {
               last_a[widx] = (last_a[widx] & ~bit) | (a ? bit : 0);
               if (last_b != NULL)
                  last_b[widx] = (last_b[widx] & ~bit) | (b ? bit : 0);
            }
         }
      }
      return;
   }

   const bool is_std = island_sig_is_std(sig, s->flags);
   uint8_t *dst = sig->shared.data + sig_offset;
   uint8_t *last_dst = sig->shared.data + sig->shared.size + sig_offset;
   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

   for (uint32_t e = 0; e < nelems; e++) {
      if (unlikely(rowf && rf[e])) {
         memcpy(dst + (size_t)e * width, rx + (size_t)e * width, width);
         continue;
      }
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      for (uint32_t i = 0; i < width; i++) {
         const uint32_t bit = width - 1u - i;
         const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
         const uint8_t b = (eb != NULL)
            ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
         const uint8_t sv = (uint8_t)(a | (b << 1));
         dst[e * width + i] = is_std ? sv_to_std_logic(sv) : sv;
      }
   }

   if (update_last)
      memcpy(last_dst, dst, width * nelems);
}

static void island_sync_sig_raw(rt_island_t *isl, rt_island_sig_t *s,
                                bool update_last)
{
   s->flags &= ~RT_ISIG_LAST_OUT_VALID;
   island_sync_sig_raw_to(isl, s, s->sig, s->sig_offset, update_last);
}

static void island_sync_sig_raw_slice_to(rt_island_t *isl,
                                         const rt_island_sig_t *s,
                                         rt_signal_t *sig, int32_t sig_offset,
                                         uint32_t local_off, uint32_t local_cnt,
                                         bool update_last)
{
   if (local_cnt == 0)
      return;
   if (unlikely(isl->mgr->late_pending) && (s->flags & RT_ISIG_RESET_LATE))
      return;
   if (local_off == 0 && local_cnt >= s->width * s->nelems) {
      island_sync_sig_raw_to(isl, s, sig, sig_offset, update_last);
      return;
   }

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const size_t elem_sz = s->elem_size;
      const size_t byte_off = ((size_t)sig_offset + local_off) * elem_sz;
      const size_t byte_cnt = (size_t)local_cnt * elem_sz;
      uint8_t *dst = sig->shared.data + byte_off;
      memcpy(dst, isl->state + s->a_off + (size_t)local_off * elem_sz,
             byte_cnt);
      if (update_last)
         memcpy(sig->shared.data + sig->shared.size + byte_off, dst, byte_cnt);
      return;
   }

   const uint32_t width = s->width;
   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      uint64_t *eff_a = (uint64_t *)sig->shared.data;
      uint64_t *eff_b = sig_is4 ? eff_a + sig_nw : NULL;
      uint64_t *last_a = (uint64_t *)(sig->shared.data + sig->shared.size);
      uint64_t *last_b = sig_is4 ? last_a + sig_nw : NULL;

      for (uint32_t k = 0; k < local_cnt; k++) {
         const uint32_t pos = local_off + k;
         const uint32_t e = pos / width;
         const uint32_t src_bit = width - 1u - (pos % width);
         const uint32_t msb_bit = (uint32_t)sig_offset + pos;
         const uint32_t sig_bit = sig_w - 1u - msb_bit;
         const uint64_t *ea = src_a + e * nwords;
         const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
         const uint64_t a = (ea[src_bit / 64u] >> (src_bit & 63u)) & 1u;
         const uint64_t b = eb != NULL
            ? ((eb[src_bit / 64u] >> (src_bit & 63u)) & 1u) : 0;
         const uint64_t bit = UINT64_C(1) << (sig_bit & 63u);
         const uint32_t widx = sig_bit / 64u;
         eff_a[widx] = (eff_a[widx] & ~bit) | (a ? bit : 0);
         if (eff_b != NULL)
            eff_b[widx] = (eff_b[widx] & ~bit) | (b ? bit : 0);
         if (update_last) {
            last_a[widx] = (last_a[widx] & ~bit) | (a ? bit : 0);
            if (last_b != NULL)
               last_b[widx] = (last_b[widx] & ~bit) | (b ? bit : 0);
         }
      }
      return;
   }

   const bool is_std = island_sig_is_std(sig, s->flags);
   uint8_t *dst = sig->shared.data + sig_offset;
   uint8_t *last_dst = sig->shared.data + sig->shared.size + sig_offset;
   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

   for (uint32_t k = 0; k < local_cnt; k++) {
      const uint32_t pos = local_off + k;
      const uint32_t e = pos / width;
      if (unlikely(rowf && rf[e])) {
         dst[pos] = rx[pos];
         continue;
      }
      const uint32_t bit = width - 1u - (pos % width);
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
      const uint8_t b = eb != NULL
         ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
      const uint8_t sv = (uint8_t)(a | (b << 1));
      dst[pos] = is_std ? sv_to_std_logic(sv) : sv;
   }

   if (update_last)
      memcpy(last_dst + local_off, dst + local_off, local_cnt);
}

static void island_sync_sig_raw_slice(rt_island_t *isl,
                                      rt_island_sig_t *s,
                                      uint32_t local_off, uint32_t local_cnt,
                                      bool update_last)
{
   s->flags &= ~RT_ISIG_LAST_OUT_VALID;
   island_sync_sig_raw_slice_to(isl, s, s->sig, s->sig_offset,
                                local_off, local_cnt, update_last);
}

static void island_sync_alias_raw_slice_to(const rt_island_alias_t *al,
                                           uint32_t al_off, uint32_t count,
                                           bool update_last)
{
   rt_island_sig_t *src_s = al->src_s;
   rt_island_t *isl = src_s->isl;
   if (al->width == 0) {
      island_sync_sig_raw_slice_to(isl, src_s, al->sig, al->sig_offset,
                                   al_off, count, update_last);
      return;
   }
   if (count == 0)
      return;
   if (unlikely(isl->mgr->late_pending) && (src_s->flags & RT_ISIG_RESET_LATE))
      return;
   const uint32_t src_off = al->src_off + al_off;
   const uint32_t dst_off = (uint32_t)al->sig_offset + al_off;
   assert(!(al->sig->shared.flags & SIG_F_PACKED));
   assert(src_s->nelems == 1 && src_s->elem_size == 1);
   uint8_t *dst = al->sig->shared.data + dst_off;
   if (src_s->flags & RT_ISIG_STD_LOGIC9) {
      memcpy(dst, isl->state + src_s->a_off + src_off, count);
   }
   else {
      const uint32_t width = src_s->width;
      const uint64_t *sa = (const uint64_t *)(isl->state + src_s->a_off);
      const bool is_std = island_sig_is_std(al->sig, src_s->flags);
      for (uint32_t k = 0; k < count; k++) {
         const uint32_t bit = width - 1u - (src_off + k);
         const uint8_t a = (uint8_t)((sa[bit >> 6] >> (bit & 63u)) & 1u);
         dst[k] = is_std ? sv_to_std_logic(a) : a;
      }
   }
   if (update_last)
      memcpy(al->sig->shared.data + al->sig->shared.size + dst_off, dst, count);
}

static inline const rt_island_force_t *island_find_force(const rt_island_t *isl,
                                                         uint32_t sig_idx)
{
   for (uint32_t i = 0; i < isl->n_forces; i++) {
      if (isl->forces[i].sig_idx == sig_idx)
         return &(isl->forces[i]);
   }
   return NULL;
}

// Element write log of an SV island memory in the next-state half (see
// RT_ISLAND_TOUCH_CAP): it directly follows the planes of the signal
static inline uint64_t *island_touch_log(rt_island_t *isl,
                                         const rt_island_sig_t *s)
{
   const uint32_t plane = s->nwords * s->nelems * 8u;
   const uint32_t off =
      ((s->flags & RT_ISIG_TWO_STATE) ? s->a_off : s->b_off) + plane;
   assert(isl->next_state != NULL);
   assert(off + RT_ISLAND_TOUCH_BYTES <= isl->state_bytes);
   return (uint64_t *)(isl->next_state + off);
}

// A force or release may leave the next state of any element different from
// the current one: the next commit of each memory compares all of it
static void island_touch_invalidate(rt_island_t *isl)
{
   if (isl->next_state == NULL)
      return;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (s->flags & RT_ISIG_TOUCH_LOG)
         island_touch_log(isl, s)[0] = RT_ISLAND_TOUCH_CAP + 1;
   }
}

static inline void island_sync_force_hdr(rt_island_t *isl)
{
   island_touch_invalidate(isl);

   if (isl->nsigs == 0 || (isl->sigs[0].flags & RT_ISIG_VHDL)
       || isl->sigs[0].a_off < sizeof(uint64_t))
      return;
   const uint64_t v = isl->has_forces ? (uint64_t)(uintptr_t)isl : 0;
   *(uint64_t *)(isl->state) = v;
   if (isl->next_state != NULL)
      *(uint64_t *)(isl->next_state) = v;
}

static rt_island_force_t *island_get_or_add_force(rt_island_t *isl,
                                                  const rt_island_sig_t *s)
{
   for (uint32_t i = 0; i < isl->n_forces; i++) {
      if (isl->forces[i].sig_idx == s->sig_idx)
         return &(isl->forces[i]);
   }

   if (isl->n_forces == isl->cap_forces) {
      isl->cap_forces = MAX(isl->cap_forces * 2u, 4u);
      isl->forces = xrealloc_array(isl->forces, isl->cap_forces,
                                   sizeof(rt_island_force_t));
   }

   rt_island_force_t *f = &(isl->forces[isl->n_forces++]);
   f->sig_idx = s->sig_idx;
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      const uint32_t total = s->width * s->nelems;
      const uint32_t mask_words = (total + 63u) / 64u;
      const uint32_t val_words = (total * s->elem_size + 7u) / 8u;
      uint64_t *mem = xcalloc_array(mask_words + val_words * 2u,
                                    sizeof(uint64_t));
      f->mask = mem;
      f->a = mem + mask_words;
      f->b = NULL;
      f->saved_a = mem + mask_words + val_words;
      f->saved_b = NULL;
   }
   else {
      const uint32_t total_words = s->nwords * s->nelems;
      uint64_t *mem = xcalloc_array(total_words * 5u, sizeof(uint64_t));
      f->mask = mem;
      f->a = mem + total_words;
      f->b = mem + total_words * 2u;
      f->saved_a = mem + total_words * 3u;
      f->saved_b = mem + total_words * 4u;
   }
   if (!isl->has_forces) {
      for (uint32_t i = 0; i < isl->nsigs; i++)
         isl->sigs[i].flags &= ~RT_ISIG_LAST_OUT_VALID;
      isl->has_forces = true;
      isl->mgr->n_forced_islands++;
      island_sync_force_hdr(isl);
   }
   return f;
}

static void island_apply_force_entry(uint8_t *base, const rt_island_sig_t *s,
                                     rt_island_force_t *f, bool save_unforced)
{
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      const uint32_t total = s->width * s->nelems;
      const size_t elem_sz = s->elem_size;
      uint8_t *dst = base + s->a_off;
      const uint8_t *fa = (const uint8_t *)f->a;
      uint8_t *sa = (uint8_t *)f->saved_a;
      for (uint32_t k = 0; k < total; k++) {
         if (f->mask[k >> 6] & (UINT64_C(1) << (k & 63u))) {
            if (save_unforced)
               memcpy(sa + k * elem_sz, dst + k * elem_sz, elem_sz);
            memcpy(dst + k * elem_sz, fa + k * elem_sz, elem_sz);
         }
      }
      return;
   }

   const uint32_t total_words = s->nwords * s->nelems;
   uint64_t *ap = (uint64_t *)(base + s->a_off);
   for (uint32_t w = 0; w < total_words; w++) {
      const uint64_t m = f->mask[w];
      if (m) {
         if (save_unforced)
            f->saved_a[w] = (f->saved_a[w] & ~m) | (ap[w] & m);
         ap[w] = (ap[w] & ~m) | (f->a[w] & m);
      }
   }
   if (!(s->flags & RT_ISIG_TWO_STATE)) {
      uint64_t *bp = (uint64_t *)(base + s->b_off);
      for (uint32_t w = 0; w < total_words; w++) {
         const uint64_t m = f->mask[w];
         if (m) {
            if (save_unforced)
               f->saved_b[w] = (f->saved_b[w] & ~m) | (bp[w] & m);
            bp[w] = (bp[w] & ~m) | (f->b[w] & m);
         }
      }
   }
}

static void island_restore_saved_force(uint8_t *base, const rt_island_sig_t *s,
                                       const rt_island_force_t *f)
{
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      const uint32_t total = s->width * s->nelems;
      const size_t elem_sz = s->elem_size;
      uint8_t *dst = base + s->a_off;
      const uint8_t *sa = (const uint8_t *)f->saved_a;
      for (uint32_t k = 0; k < total; k++) {
         if (f->mask[k >> 6] & (UINT64_C(1) << (k & 63u)))
            memcpy(dst + k * elem_sz, sa + k * elem_sz, elem_sz);
      }
      return;
   }

   const uint32_t total_words = s->nwords * s->nelems;
   uint64_t *ap = (uint64_t *)(base + s->a_off);
   for (uint32_t w = 0; w < total_words; w++) {
      const uint64_t m = f->mask[w];
      if (m)
         ap[w] = (ap[w] & ~m) | (f->saved_a[w] & m);
   }
   if (!(s->flags & RT_ISIG_TWO_STATE)) {
      uint64_t *bp = (uint64_t *)(base + s->b_off);
      for (uint32_t w = 0; w < total_words; w++) {
         const uint64_t m = f->mask[w];
         if (m)
            bp[w] = (bp[w] & ~m) | (f->saved_b[w] & m);
      }
   }
}

////////////////////////////////////////////////////////////////////////////////
// Values put from VPI on nets that islands compute

// A value put from VPI on bits of a net (vpi_put_now) stays until one of
// its drivers changes value (IEEE 1800-2017 38.34), as the kernel keeps it
// (put_driver_held).  An island with such bits evaluates its combinational
// logic once with them set back to the value it last gave them
// (island_hold_eval): a bit with that value after it takes the value put
// again, one with another loses the hold.  The held bits are then applied
// like the forced ones, so that the logic that reads them sees the value
// put (island_apply_holds).  A forced bit of a net that continuous
// assignments write notes the value the island gives it in the same
// evaluation, which it takes when released (island_hold_release), as in
// the kernel (release_signal_now).

static inline bool island_hold_net(const rt_island_sig_t *s)
{
   // A SystemVerilog net that continuous assignments of the island write
   return (s->flags & RT_ISIG_COMB_WRITTEN)
      && !(s->flags & (RT_ISIG_STD_LOGIC9 | RT_ISIG_VHDL | RT_ISIG_PROC_COMB))
      && s->nelems == 1 && s->sig != NULL;
}

static inline bool island_hold_eligible(const rt_island_sig_t *s)
{
   return island_hold_net(s) && (s->sig->shared.flags & SIG_F_VPI_HELD);
}

static inline bool island_comb_var(const rt_island_sig_t *s)
{
   // A SystemVerilog variable that a combinational process or a continuous
   // assignment of the island writes: its inputs are noted when it is a
   // variable (rt_island_add_comb_read), a net is held while the drivers
   // keep their values (island_hold_net)
   return (s->flags & RT_ISIG_PROC_COMB)
      || ((s->flags & RT_ISIG_COMB_WRITTEN) && s->comb_known);
}

static bool island_hold_comb(const rt_island_t *isl, const rt_island_sig_t *s)
{
   // A SystemVerilog variable that a combinational process of the island
   // writes, with inputs it can note
   if (!island_comb_var(s) || !s->comb_known || s->nelems != 1
       || (s->flags & (RT_ISIG_STD_LOGIC9 | RT_ISIG_VHDL)) || s->sig == NULL
       || !(s->sig->shared.flags & SIG_F_VPI_PUT))
      return false;
   for (uint32_t i = 0; i < s->n_comb_reads; i++) {
      const rt_island_sig_t *r = &(isl->sigs[s->comb_reads[i]]);
      if (r->nelems != 1 || (r->flags & RT_ISIG_STD_LOGIC9))
         return false;
   }
   return true;
}

static bool island_hold_inputs(rt_island_t *isl, const rt_island_sig_t *s,
                               rt_island_hold_t *h, bool take)
{
   // The values of the inputs of the process that writes island signal s:
   // noted (take), or whether they are those noted
   uint32_t n = 0;
   for (uint32_t i = 0; i < s->n_comb_reads; i++) {
      const rt_island_sig_t *r = &(isl->sigs[s->comb_reads[i]]);
      n += r->nwords * ((r->flags & RT_ISIG_TWO_STATE) ? 1 : 2);
   }
   if (take) {
      h->stale = false;
      if (n != h->n_inputs || h->inputs == NULL) {
         free(h->inputs);
         h->inputs = xcalloc_array(MAX(n, 1), sizeof(uint64_t));
         h->n_inputs = n;
      }
   }
   else if (n != h->n_inputs)
      return false;
   uint32_t j = 0;
   for (uint32_t i = 0; i < s->n_comb_reads; i++) {
      const rt_island_sig_t *r = &(isl->sigs[s->comb_reads[i]]);
      for (int part = 0; part < ((r->flags & RT_ISIG_TWO_STATE) ? 1 : 2);
           part++) {
         const uint64_t *p = (const uint64_t *)
            (isl->state + (part ? r->b_off : r->a_off));
         for (uint32_t w = 0; w < r->nwords; w++, j++) {
            if (take)
               h->inputs[j] = p[w];
            else if (h->inputs[j] != p[w])
               return false;
         }
      }
   }
   return true;
}

static inline void island_hold_bit(const rt_island_sig_t *s, uint32_t k,
                                   uint32_t *w, uint64_t *m)
{
   // Bit k of the signal from its left
   const uint32_t lsb = s->width - 1u - k;
   *w = lsb / 64u;
   *m = UINT64_C(1) << (lsb & 63u);
}

static rt_island_hold_t *island_hold_find(rt_island_t *isl, uint32_t sig_idx)
{
   for (uint32_t i = 0; i < isl->n_holds; i++) {
      if (isl->holds[i].sig_idx == sig_idx)
         return &(isl->holds[i]);
   }
   return NULL;
}

static void island_sync_has_forces(rt_island_t *isl)
{
   const bool any = isl->n_forces > 0 || isl->n_holds > 0;
   if (any == isl->has_forces)
      return;
   else if (any) {
      for (uint32_t i = 0; i < isl->nsigs; i++)
         isl->sigs[i].flags &= ~RT_ISIG_LAST_OUT_VALID;
      isl->mgr->n_forced_islands++;
   }
   else {
      assert(isl->mgr->n_forced_islands > 0);
      isl->mgr->n_forced_islands--;
   }
   isl->has_forces = any;
   island_sync_force_hdr(isl);
}

static void island_hold_prune(rt_island_t *isl)
{
   for (uint32_t i = 0; i < isl->n_holds; ) {
      rt_island_hold_t *h = &(isl->holds[i]);
      const uint32_t nw = isl->sigs[h->sig_idx].nwords;
      bool any = false;
      for (uint32_t w = 0; w < nw && !any; w++)
         any = (h->mask[w] | h->fmask[w] | h->cmask[w]) != 0;
      if (any) {
         i++;
         continue;
      }
      free(h->mask);
      free(h->inputs);
      isl->holds[i] = isl->holds[--isl->n_holds];
   }
   if (isl->n_holds == 0) {
      free(isl->holds);
      isl->holds = NULL;
   }
   island_sync_has_forces(isl);
}

static void island_apply_holds(rt_island_t *isl)
{
   for (uint32_t i = 0; i < isl->n_holds; i++) {
      const rt_island_hold_t *h = &(isl->holds[i]);
      const rt_island_sig_t *s = &(isl->sigs[h->sig_idx]);
      uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
      uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
         ? NULL : (uint64_t *)(isl->state + s->b_off);
      for (uint32_t w = 0; w < s->nwords; w++) {
         const uint64_t m = h->mask[w] | h->cmask[w];
         ap[w] = (ap[w] & ~m) | (h->val_a[w] & m);
         if (bp != NULL)
            bp[w] = (bp[w] & ~m) | (h->val_b[w] & m);
      }
   }
}

static void island_apply_forces_probe(rt_island_t *isl, rt_island_force_t *f)
{
   // A force but on the bits whose unforced value island_hold_eval finds
   const rt_island_sig_t *s = &(isl->sigs[f->sig_idx]);
   const rt_island_hold_t *h = island_hold_find(isl, f->sig_idx);
   if (h == NULL || (s->flags & RT_ISIG_STD_LOGIC9)) {
      island_apply_force_entry(isl->state, s, f, false);
      return;
   }
   uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
   uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
      ? NULL : (uint64_t *)(isl->state + s->b_off);
   for (uint32_t w = 0; w < s->nwords * s->nelems; w++) {
      const uint64_t m = f->mask[w] & ~(w < s->nwords ? h->fmask[w] : 0);
      ap[w] = (ap[w] & ~m) | (f->a[w] & m);
      if (bp != NULL)
         bp[w] = (bp[w] & ~m) | (f->b[w] & m);
   }
}

static void island_apply_forces_comb(rt_island_t *isl)
{
   island_snapshot_shadows(isl);
   for (uint32_t i = 0; i < isl->n_forces; i++) {
      rt_island_force_t *f = &(isl->forces[i]);
      const rt_island_sig_t *s = &(isl->sigs[f->sig_idx]);
      if (unlikely(isl->hold_probe))
         island_apply_forces_probe(isl, f);
      else
         island_apply_force_entry(isl->state, s, f, false);
   }
   if (unlikely(isl->n_holds > 0) && !isl->hold_probe)
      island_apply_holds(isl);
   if (unlikely(isl->has_ccone_dis))
      island_ccone_check_dis_sigs(isl);
}

// The value of the signal of island signal s before a put (island_hold_take)
typedef struct {
   uint64_t a[4];
   uint64_t b[4];
   uint64_t *heap;
} island_hold_save_t;

static void island_note_put(rt_island_t *isl, const rt_island_sig_t *s,
                            const uint64_t *before)
{
   // A put changed island signal s (from before, if not NULL): noted until
   // the next evaluation, for a value put on a variable a combinational
   // process writes (island_hold_take)
   if (isl->put_epoch != isl->mgr->eval_epoch) {
      isl->n_put_changed = 0;   // Evaluated since
      isl->put_epoch = isl->mgr->eval_epoch;
   }
   if (before != NULL) {
      bool changed = false;
      const uint64_t *ap = (const uint64_t *)(isl->state + s->a_off);
      const uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
         ? NULL : (const uint64_t *)(isl->state + s->b_off);
      for (uint32_t w = 0; w < s->nwords && !changed; w++)
         changed = ap[w] != before[w]
            || (bp != NULL && bp[w] != before[s->nwords + w]);
      if (!changed)
         return;
   }
   if (isl->n_put_changed == isl->cap_put_changed) {
      isl->cap_put_changed = MAX(8, isl->cap_put_changed * 2);
      isl->put_changed = xrealloc_array(isl->put_changed,
                                        isl->cap_put_changed,
                                        sizeof(uint32_t));
   }
   isl->put_changed[isl->n_put_changed++] = s->sig_idx;

   // A value put on a variable whose process reads it is not kept: the
   // process runs again, even if the value changes back
   for (uint32_t i = 0; i < isl->n_holds; i++) {
      rt_island_hold_t *h = &(isl->holds[i]);
      const rt_island_sig_t *hs = &(isl->sigs[h->sig_idx]);
      if (h->inputs == NULL)
         continue;
      for (uint32_t j = 0; j < hs->n_comb_reads; j++) {
         if (hs->comb_reads[j] == s->sig_idx) {
            h->stale = true;
            break;
         }
      }
   }
}

static bool island_hold_save(rt_island_t *isl, const rt_island_sig_t *s,
                             island_hold_save_t *sv, bool is_force)
{
   if (!(is_force ? island_hold_net(s)
         : (island_hold_eligible(s) || island_hold_comb(isl, s))))
      return false;
   uint64_t *a = sv->a, *b = sv->b;
   sv->heap = NULL;
   if (s->nwords > ARRAY_LEN(sv->a)) {
      sv->heap = xcalloc_array(2 * s->nwords, sizeof(uint64_t));
      a = sv->heap;
      b = sv->heap + s->nwords;
   }
   memcpy(a, isl->state + s->a_off, s->nwords * sizeof(uint64_t));
   if (s->flags & RT_ISIG_TWO_STATE)
      memset(b, 0, s->nwords * sizeof(uint64_t));
   else
      memcpy(b, isl->state + s->b_off, s->nwords * sizeof(uint64_t));
   return true;
}

static rt_island_hold_t *island_hold_new(rt_island_t *isl,
                                         const rt_island_sig_t *s)
{
   const uint32_t nw = s->nwords;
   isl->holds = xrealloc_array(isl->holds, isl->n_holds + 1,
                               sizeof(rt_island_hold_t));
   rt_island_hold_t *h = &(isl->holds[isl->n_holds++]);
   h->sig_idx = s->sig_idx;
   h->mask = xcalloc_array(7 * nw, sizeof(uint64_t));
   h->fmask = h->mask + nw;
   h->cmask = h->fmask + nw;
   h->inputs = NULL;
   h->n_inputs = 0;
   h->stale = false;
   h->val_a = h->cmask + nw;
   h->val_b = h->val_a + nw;
   h->drv_a = h->val_b + nw;
   h->drv_b = h->drv_a + nw;
   island_sync_has_forces(isl);
   return h;
}

__attribute__((noinline))
static void island_hold_input(rt_island_t *isl, const rt_island_sig_t *s)
{
   // Input s of the island changed: a value put on a variable whose
   // process reads it is not kept, the process runs again even if the
   // value changes back
   for (uint32_t i = 0; i < isl->n_holds; i++) {
      rt_island_hold_t *h = &(isl->holds[i]);
      const rt_island_sig_t *hs = &(isl->sigs[h->sig_idx]);
      for (uint32_t j = 0; h->inputs != NULL && j < hs->n_comb_reads; j++) {
         if (hs->comb_reads[j] == s->sig_idx) {
            h->stale = true;
            break;
         }
      }
   }
}

static bool island_hold_stale(rt_island_t *isl, const rt_island_sig_t *s)
{
   // Whether an input of the process that writes island signal s changed
   // since the last evaluation: the process runs again then, after a put
   if (!isl->dirty)
      return false;
   const uint32_t nput =
      isl->put_epoch == isl->mgr->eval_epoch ? isl->n_put_changed : 0;
   for (uint32_t i = 0; i < s->n_comb_reads; i++) {
      const rt_island_sig_t *r = &(isl->sigs[s->comb_reads[i]]);
      for (uint32_t j = 0; j < nput; j++) {
         if (isl->put_changed[j] == r->sig_idx)
            return true;
      }
      if (r->flags & RT_ISIG_IN) {
         const uint64_t bit = isl->n_in_sigs <= 64
            ? isl->dirty_in_mask >> r->in_idx
            : isl->dirty_in_words[r->in_idx >> 6] >> (r->in_idx & 63u);
         if (bit & 1)
            return true;
      }
   }
   return false;
}

static void island_hold_keep(rt_island_t *isl, const rt_island_sig_t *s,
                             uint32_t local_off, uint32_t local_cnt)
{
   // Bits of a variable a combinational process writes are released: they
   // keep their value until the process runs again (IEEE 1800-2017
   // 10.6.2), when an input changes
   if (!s->comb_known || s->nelems != 1 || island_hold_stale(isl, s))
      return;
   for (uint32_t i = 0; i < s->n_comb_reads; i++) {
      const rt_island_sig_t *r = &(isl->sigs[s->comb_reads[i]]);
      if (r->nelems != 1 || (r->flags & RT_ISIG_STD_LOGIC9))
         return;
   }
   rt_island_hold_t *h = island_hold_find(isl, s->sig_idx);
   if (h == NULL)
      h = island_hold_new(isl, s);
   const uint64_t *ap = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   for (uint32_t k = local_off; k < local_off + local_cnt; k++) {
      uint32_t w;
      uint64_t m;
      island_hold_bit(s, k, &w, &m);
      h->cmask[w] |= m;
      h->val_a[w] = (h->val_a[w] & ~m) | (ap[w] & m);
      h->val_b[w] = (h->val_b[w] & ~m) | ((bp != NULL ? bp[w] : 0) & m);
   }
   island_hold_inputs(isl, s, h, true);
}

static void island_hold_take(rt_island_t *isl, const rt_island_sig_t *s,
                             uint32_t local_off, uint32_t local_cnt,
                             island_hold_save_t *sv)
{
   // Bits [local_off, local_off + local_cnt) of island signal s took a
   // value put from VPI: they keep it until the island gives them another
   // value, except those that are forced
   const uint32_t nw = s->nwords;
   const uint64_t *sa = sv->heap != NULL ? sv->heap : sv->a;
   const uint64_t *sb = sv->heap != NULL ? sv->heap + nw : sv->b;
   const uint64_t *ap = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const rt_island_force_t *f =
      isl->has_forces ? island_find_force(isl, s->sig_idx) : NULL;

   const bool comb = island_comb_var(s);
   const bool stale = comb && island_hold_stale(isl, s);
   rt_island_hold_t *h = island_hold_find(isl, s->sig_idx);
   for (uint32_t k = local_off; k < local_off + local_cnt; k++) {
      uint32_t w;
      uint64_t m;
      island_hold_bit(s, k, &w, &m);
      const uint64_t a = ap[w], b = bp != NULL ? bp[w] : 0;
      const bool held = h != NULL && ((h->mask[w] | h->cmask[w]) & m);
      if ((f != NULL && (f->mask[w] & m)) || (h != NULL && (h->fmask[w] & m)))
         continue;
      else if (!held && !((a ^ sa[w]) & m) && !((b ^ sb[w]) & m))
         continue;   // The value it has: nothing to keep
      if (h == NULL)
         h = island_hold_new(isl, s);
      if (comb) {
         if (!(h->cmask[w] & m)) {   // The value it gave (island_hold_cdrop)
            h->drv_a[w] = (h->drv_a[w] & ~m) | (sa[w] & m);
            h->drv_b[w] = (h->drv_b[w] & ~m) | (sb[w] & m);
         }
         h->cmask[w] |= m;
      }
      else if (!held) {
         h->mask[w] |= m;
         h->drv_a[w] = (h->drv_a[w] & ~m) | (sa[w] & m);
         h->drv_b[w] = (h->drv_b[w] & ~m) | (sb[w] & m);
      }
      h->val_a[w] = (h->val_a[w] & ~m) | (a & m);
      h->val_b[w] = (h->val_b[w] & ~m) | (b & m);
   }
   if (comb && h != NULL) {
      island_hold_inputs(isl, s, h, true);   // From this put on
      h->stale = stale;   // The next evaluation runs it
   }
   free(sv->heap);
}

static void island_hold_force(rt_island_t *isl, const rt_island_sig_t *s,
                              uint32_t local_off, uint32_t local_cnt,
                              island_hold_save_t *sv)
{
   // Bits of island signal s, a net continuous assignments write, are
   // forced: they keep the value the island gives them, which they take
   // when released, as in the kernel (release_signal_now).  A value put
   // before is not kept.
   const uint32_t nw = s->nwords;
   const uint64_t *sa = sv->heap != NULL ? sv->heap : sv->a;
   const uint64_t *sb = sv->heap != NULL ? sv->heap + nw : sv->b;
   rt_island_hold_t *h = island_hold_find(isl, s->sig_idx);
   if (h == NULL)
      h = island_hold_new(isl, s);
   for (uint32_t k = local_off; k < local_off + local_cnt; k++) {
      uint32_t w;
      uint64_t m;
      island_hold_bit(s, k, &w, &m);
      if (!((h->mask[w] | h->fmask[w]) & m)) {
         h->drv_a[w] = (h->drv_a[w] & ~m) | (sa[w] & m);
         h->drv_b[w] = (h->drv_b[w] & ~m) | (sb[w] & m);
      }
      h->mask[w] &= ~m;
      h->fmask[w] |= m;
   }
   free(sv->heap);
}

static inline void island_copy_sig_buf(uint8_t *dst_base,
                                       const uint8_t *src_base,
                                       const rt_island_sig_t *s);

static void island_hold_cdrop(rt_island_t *isl, const rt_island_sig_t *s,
                              uint32_t local_off, uint32_t local_cnt)
{
   // Bits of a variable a combinational process writes are forced: a
   // value put on them before is not kept.  Those of a
   // variable a continuous assignment writes take the value it gave them
   // (island_hold_take), as the kernel's driver has, which the force
   // notes for a release
   rt_island_hold_t *h =
      isl->n_holds > 0 ? island_hold_find(isl, s->sig_idx) : NULL;
   if (h == NULL)
      return;
   const bool drv = !(s->flags & RT_ISIG_PROC_COMB);
   uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
   uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
      ? NULL : (uint64_t *)(isl->state + s->b_off);
   bool any = false;
   for (uint32_t k = local_off; k < local_off + local_cnt; k++) {
      uint32_t w;
      uint64_t m;
      island_hold_bit(s, k, &w, &m);
      if (!(h->cmask[w] & m))
         continue;
      any = true;
      h->cmask[w] &= ~m;
      if (drv) {
         ap[w] = (ap[w] & ~m) | (h->drv_a[w] & m);
         if (bp != NULL)
            bp[w] = (bp[w] & ~m) | (h->drv_b[w] & m);
      }
   }
   if (any && drv && isl->next_state != NULL
       && !(s->flags & RT_ISIG_SPARSE_RAM))
      island_copy_sig_buf(isl->next_state, isl->state, s);
   island_hold_prune(isl);
}

static bool island_hold_release(rt_island_t *isl, const rt_island_sig_t *s,
                                uint32_t local_off, uint32_t local_cnt)
{
   // Bits of island signal s are released: those it tracks while forced
   // take the value the island gives them now (island_hold_force)
   rt_island_hold_t *h =
      isl->n_holds > 0 ? island_hold_find(isl, s->sig_idx) : NULL;
   if (h == NULL)
      return false;
   uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
   uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
      ? NULL : (uint64_t *)(isl->state + s->b_off);
   bool any = false;
   for (uint32_t k = local_off; k < local_off + local_cnt; k++) {
      uint32_t w;
      uint64_t m;
      island_hold_bit(s, k, &w, &m);
      if (!(h->fmask[w] & m))
         continue;
      h->fmask[w] &= ~m;
      ap[w] = (ap[w] & ~m) | (h->drv_a[w] & m);
      if (bp != NULL)
         bp[w] = (bp[w] & ~m) | (h->drv_b[w] & m);
      any = true;
   }
   if (any && isl->next_state != NULL && !(s->flags & RT_ISIG_SPARSE_RAM))
      island_copy_sig_buf(isl->next_state, isl->state, s);
   island_hold_prune(isl);
   return any;
}

void rt_island_apply_forces(void *handle)
{
   rt_island_t *isl = handle;
   if (isl != NULL && isl->has_forces)
      island_apply_forces_comb(isl);
}

static inline void island_copy_sig_buf(uint8_t *dst_base,
                                       const uint8_t *src_base,
                                       const rt_island_sig_t *s)
{
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      memcpy(dst_base + s->a_off, src_base + s->a_off,
             (size_t)s->width * s->nelems * s->elem_size);
      return;
   }
   const size_t bytes = (size_t)s->nwords * s->nelems * sizeof(uint64_t);
   if (unlikely(s->flags & RT_ISIG_SPEC_ROWF)) {
      // Mode A 2D signal: the row clean bytes follow the rows
      memcpy(dst_base + s->a_off, src_base + s->a_off,
             bytes + RT_ISLAND_SPEC_ROWF_BYTES(s->nelems));
      return;
   }
   memcpy(dst_base + s->a_off, src_base + s->a_off, bytes);
   if (!(s->flags & RT_ISIG_TWO_STATE))
      memcpy(dst_base + s->b_off, src_base + s->b_off, bytes);
}

__attribute__((noinline))
static bool island_commit_bytes_other(uint8_t * restrict dst,
                                      const uint8_t * restrict src, size_t n)
{
   if (n <= 8) {
      if (n == 2) {
         uint16_t d2, s2;
         memcpy(&d2, dst, 2);
         memcpy(&s2, src, 2);
         if (d2 != s2) {
            memcpy(dst, &s2, 2);
            return true;
         }
         return false;
      }
      if (n >= 5) {
         uint32_t d0, d1, s0, s1;
         memcpy(&d0, dst, 4);         memcpy(&d1, dst + n - 4, 4);
         memcpy(&s0, src, 4);         memcpy(&s1, src + n - 4, 4);
         if (((d0 ^ s0) | (d1 ^ s1)) != 0) {
            memcpy(dst, &s0, 4);
            memcpy(dst + n - 4, &s1, 4);
            return true;
         }
         return false;
      }
      if (n == 3) {
         uint16_t d0, s0;
         memcpy(&d0, dst, 2);
         memcpy(&s0, src, 2);
         if (d0 != s0 || dst[2] != src[2]) {
            memcpy(dst, &s0, 2);
            dst[2] = src[2];
            return true;
         }
         return false;
      }
      return false;
   }
   if (n <= 16) {
      uint64_t d0, d1, s0, s1;
      memcpy(&d0, dst, 8);         memcpy(&d1, dst + n - 8, 8);
      memcpy(&s0, src, 8);         memcpy(&s1, src + n - 8, 8);
      if (((d0 ^ s0) | (d1 ^ s1)) != 0) {
         memcpy(dst, &s0, 8);
         memcpy(dst + n - 8, &s1, 8);
         return true;
      }
      return false;
   }
   if (n < 32) {
      uint64_t d0, d1, d2, d3, s0, s1, s2, s3;
      memcpy(&d0, dst, 8);          memcpy(&d1, dst + 8, 8);
      memcpy(&d2, dst + n - 16, 8); memcpy(&d3, dst + n - 8, 8);
      memcpy(&s0, src, 8);          memcpy(&s1, src + 8, 8);
      memcpy(&s2, src + n - 16, 8); memcpy(&s3, src + n - 8, 8);
      if (((d0 ^ s0) | (d1 ^ s1) | (d2 ^ s2) | (d3 ^ s3)) != 0) {
         memcpy(dst, &s0, 8);          memcpy(dst + 8, &s1, 8);
         memcpy(dst + n - 16, &s2, 8); memcpy(dst + n - 8, &s3, 8);
         return true;
      }
      return false;
   }
   if (n <= 64) {
      size_t off = 0;
      for (; off + 8u <= n; off += 8u) {
         uint64_t d, s;
         memcpy(&d, dst + off, 8);
         memcpy(&s, src + off, 8);
         if (d != s) {
            memcpy(dst + off, &s, 8);
            for (off += 8u; off + 8u <= n; off += 8u)
               memcpy(dst + off, src + off, 8);
            if (off < n)
               memcpy(dst + n - 8u, src + n - 8u, 8);
            return true;
         }
      }
      if (off < n) {
         uint64_t d, s;
         memcpy(&d, dst + n - 8u, 8);
         memcpy(&s, src + n - 8u, 8);
         if (d != s) {
            memcpy(dst + n - 8u, &s, 8);
            return true;
         }
      }
      return false;
   }
   if (memcmp(dst, src, n) != 0) {
      memcpy(dst, src, n);
      return true;
   }
   return false;
}

static inline __attribute__((always_inline)) bool
island_commit_bytes(uint8_t * restrict dst,
                    const uint8_t * restrict src, size_t n)
{
   if (n == 1) {
      if (*dst != *src) {
         *dst = *src;
         return true;
      }
      return false;
   }
   if (n == 32) {
      uint64_t d0, d1, d2, d3, s0, s1, s2, s3;
      memcpy(&d0, dst, 8);      memcpy(&d1, dst + 8, 8);
      memcpy(&d2, dst + 16, 8); memcpy(&d3, dst + 24, 8);
      memcpy(&s0, src, 8);      memcpy(&s1, src + 8, 8);
      memcpy(&s2, src + 16, 8); memcpy(&s3, src + 24, 8);
      if (((d0 ^ s0) | (d1 ^ s1) | (d2 ^ s2) | (d3 ^ s3)) != 0) {
         memcpy(dst, &s0, 8);      memcpy(dst + 8, &s1, 8);
         memcpy(dst + 16, &s2, 8); memcpy(dst + 24, &s3, 8);
         return true;
      }
      return false;
   }
   if (n == 4) {
      uint32_t d4, s4;
      memcpy(&d4, dst, 4);
      memcpy(&s4, src, 4);
      if (d4 != s4) {
         memcpy(dst, &s4, 4);
         return true;
      }
      return false;
   }
   if (n == 8) {
      uint64_t d8, s8;
      memcpy(&d8, dst, 8);
      memcpy(&s8, src, 8);
      if (d8 != s8) {
         memcpy(dst, &s8, 8);
         return true;
      }
      return false;
   }
   return island_commit_bytes_other(dst, src, n);
}

__attribute__((noinline))
static bool island_commit_words_slow(rt_island_t *isl,
                                     const rt_island_ff_desc_t *d)
{
   const uint32_t total_words = d->count;
   uint64_t *dst_a = (uint64_t *)(isl->state + d->a_off);
   const uint64_t *src_a = (const uint64_t *)(isl->next_state + d->a_off);

   if (d->flags & RT_IFF_TWO_STATE) {
      if (likely(total_words == 1)) {
         if (dst_a[0] != src_a[0]) {
            dst_a[0] = src_a[0];
            return true;
         }
         return false;
      }
      bool changed = false;
      for (uint32_t i = 0; i < total_words; i++) {
         if (dst_a[i] != src_a[i]) {
            dst_a[i] = src_a[i];
            changed = true;
         }
      }
      return changed;
   }

   const uint32_t b_off = likely(d->b_delta != 0xFFFFu)
      ? (d->a_off + ((uint32_t)d->b_delta << 3))
      : isl->sigs[d->sig_idx].b_off;
   uint64_t *dst_b = (uint64_t *)(isl->state + b_off);
   const uint64_t *src_b = (const uint64_t *)(isl->next_state + b_off);
   if (likely(total_words == 1)) {
      if (dst_a[0] != src_a[0] || dst_b[0] != src_b[0]) {
         dst_a[0] = src_a[0];
         dst_b[0] = src_b[0];
         return true;
      }
      return false;
   }
   bool changed = false;
   for (uint32_t i = 0; i < total_words; i++) {
      if (dst_a[i] != src_a[i] || dst_b[i] != src_b[i]) {
         dst_a[i] = src_a[i];
         dst_b[i] = src_b[i];
         changed = true;
      }
   }
   return changed;
}

// Commit of a Mode A (packed two-state) register: the common one and two word
// cases are compared and copied inline, wider ones with a single OR-reduced
// compare before the copy.
static inline bool island_commit_words(rt_island_t *isl,
                                       const rt_island_ff_desc_t *d)
{
   if (likely(d->flags & RT_IFF_TWO_STATE)) {
      uint64_t *dst = (uint64_t *)(isl->state + d->a_off);
      const uint64_t *src = (const uint64_t *)(isl->next_state + d->a_off);
      const uint32_t n = d->count;
      if (likely(n == 1)) {
         if (dst[0] == src[0])
            return false;
         dst[0] = src[0];
         return true;
      }
      if (n == 2) {
         if (((dst[0] ^ src[0]) | (dst[1] ^ src[1])) == 0)
            return false;
         dst[0] = src[0];
         dst[1] = src[1];
         return true;
      }
      uint64_t diff = 0;
      for (uint32_t i = 0; i < n; i++)
         diff |= dst[i] ^ src[i];
      if (diff == 0)
         return false;
      memcpy(dst, src, n * sizeof(uint64_t));
      return true;
   }
   return island_commit_words_slow(isl, d);
}

static inline bool island_commit_desc_buf(rt_island_t *isl,
                                          const rt_island_ff_desc_t *d)
{
   if (likely(d->flags & RT_IFF_STD_LOGIC9))
      return island_commit_bytes(isl->state + d->a_off,
                                 isl->next_state + d->a_off,
                                 d->count);
   return island_commit_words(isl, d);
}

static void island_spec_sv_unclean_in(rt_island_t *isl);

static inline bool island_copy_direct_sig_same(const rt_island_sig_t *src_s,
                                               rt_island_sig_t *dst_s)
{
   const rt_island_t *src_isl = src_s->isl;
   rt_island_t *dst_isl = dst_s->isl;
   island_snapshot_shadows(dst_isl);
   if (src_s->flags & RT_ISIG_STD_LOGIC9) {
      const size_t total = (size_t)src_s->width * src_s->nelems * src_s->elem_size;
      if (!island_commit_bytes(dst_isl->state + dst_s->a_off,
                               src_isl->state + src_s->a_off, total))
         return false;
      island_act_mark_sig(dst_isl, dst_s);
      return true;
   }

   const uint32_t total_words = src_s->nwords * src_s->nelems;
   const uint64_t *sa = (const uint64_t *)(src_isl->state + src_s->a_off);
   uint64_t *da = (uint64_t *)(dst_isl->state + dst_s->a_off);
   bool changed = false;

   if (src_s->flags & RT_ISIG_TWO_STATE) {
      for (uint32_t i = 0; i < total_words; i++) {
         if (da[i] != sa[i]) {
            da[i] = sa[i];
            changed = true;
         }
      }
      if (changed) {
         island_act_mark_sig(dst_isl, dst_s);
         if (unlikely(dst_isl->has_ccone_dis))
            island_ccone_check_dis_sigs(dst_isl);
      }
      return changed;
   }

   const uint64_t *sb = (const uint64_t *)(src_isl->state + src_s->b_off);
   uint64_t *db = (uint64_t *)(dst_isl->state + dst_s->b_off);
   for (uint32_t i = 0; i < total_words; i++) {
      if (da[i] != sa[i] || db[i] != sb[i]) {
         da[i] = sa[i];
         db[i] = sb[i];
         changed = true;
      }
   }
   if (changed) {
      island_spec_sv_check_in(dst_isl, dst_s);
      if (unlikely(dst_isl->has_ccone_dis))
         island_ccone_check_dis_sigs(dst_isl);
   }
   return changed;   // Four-state: never a VHDL island signal
}

static inline bool island_copy_direct_slice_two_state_1w(
   const rt_island_sig_t *src_s, rt_island_sig_t *dst_s,
   const rt_island_direct_slice_t *sl)
{
   const uint32_t len = sl->len;
   const uint64_t mask = (len == 64u)
      ? ~UINT64_C(0) : ((UINT64_C(1) << len) - 1u);
   const uint32_t s_sh = src_s->width - sl->src_off - len;
   const uint32_t d_sh = dst_s->width - sl->dst_off - len;
   const uint64_t *sa = (const uint64_t *)(src_s->isl->state + src_s->a_off);
   uint64_t *da = (uint64_t *)(dst_s->isl->state + dst_s->a_off);
   const uint64_t val = (*sa >> s_sh) & mask;
   const uint64_t old = *da;
   const uint64_t nw  = (old & ~(mask << d_sh)) | (val << d_sh);
   if (nw == old)
      return false;
   *da = nw;
   island_act_mark_sig(dst_s->isl, dst_s);
   return true;
}

__attribute__((noinline))
static bool island_copy_direct_slice_two_state_nw(
   const rt_island_sig_t *src_s, rt_island_sig_t *dst_s,
   const rt_island_direct_slice_t *sl)
{
   const uint32_t src_w = src_s->width;
   const uint32_t dst_w = dst_s->width;
   const uint64_t *sa = (const uint64_t *)(src_s->isl->state + src_s->a_off);
   uint64_t *da = (uint64_t *)(dst_s->isl->state + dst_s->a_off);
   bool changed = false;
   for (uint32_t k = 0; k < sl->len; k++) {
      const uint32_t sbit = src_w - 1u - (sl->src_off + k);
      const uint32_t dbit = dst_w - 1u - (sl->dst_off + k);
      const uint64_t sv = (sa[sbit >> 6] >> (sbit & 63u)) & 1u;
      const uint64_t dm = UINT64_C(1) << (dbit & 63u);
      uint64_t *dw = &(da[dbit >> 6]);
      const uint64_t nw = (*dw & ~dm) | (sv ? dm : 0);
      if (nw != *dw) {
         *dw = nw;
         changed = true;
      }
   }
   if (changed)
      island_act_mark_sig(dst_s->isl, dst_s);
   return changed;
}

static bool island_spec_copy_mixed(const rt_island_sig_t *src_s,
                                   rt_island_sig_t *dst_s);
static bool island_spec_copy_mixed_slice(const rt_island_sig_t *src_s,
                                         rt_island_sig_t *dst_s,
                                         const rt_island_direct_slice_t *sl);

static inline bool island_copy_direct_sig_slice(
   const rt_island_sig_t *src_s, rt_island_sig_t *dst_s,
   const rt_island_direct_slice_t *sl)
{
   if (sl == NULL) {
      if (unlikely(src_s->flags & RT_ISIG_SPEC_MIX))
         return island_spec_copy_mixed(src_s, dst_s);
      return island_copy_direct_sig_same(src_s, dst_s);
   }
   const uint32_t s_tot = src_s->width * src_s->nelems;
   const uint32_t d_tot = dst_s->width * dst_s->nelems;
   if (sl->src_off == 0 && sl->dst_off == 0
       && sl->len == s_tot && sl->len == d_tot) {
      if (unlikely(src_s->flags & RT_ISIG_SPEC_MIX))
         return island_spec_copy_mixed(src_s, dst_s);
      return island_copy_direct_sig_same(src_s, dst_s);
   }
   const uint32_t repr = RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9;
   if (unlikely(((src_s->flags ^ dst_s->flags) & repr) != 0
                || (dst_s->flags & RT_ISIG_SPEC_HELD)))
      return island_spec_copy_mixed_slice(src_s, dst_s, sl);
   if (src_s->flags & RT_ISIG_STD_LOGIC9) {
      if (!island_commit_bytes(dst_s->isl->state + dst_s->a_off + sl->dst_off,
                               src_s->isl->state + src_s->a_off + sl->src_off,
                               sl->len))
         return false;
      island_act_mark_sig(dst_s->isl, dst_s);
      return true;
   }
   if (likely(src_s->nwords == 1 && dst_s->nwords == 1))
      return island_copy_direct_slice_two_state_1w(src_s, dst_s, sl);
   return island_copy_direct_slice_two_state_nw(src_s, dst_s, sl);
}

static inline bool island_copy_direct_target(const rt_island_sig_t *src_s,
                                             uint32_t t)
{
   rt_island_sig_t *dst_s = src_s->direct_targets[t];
   const rt_island_direct_slice_t *sl = src_s->direct_slices != NULL
      ? &(src_s->direct_slices[t]) : NULL;
   return island_copy_direct_sig_slice(src_s, dst_s, sl);
}

static inline bool island_pull_direct_sig(rt_island_sig_t *dst_s,
                                          bool skip_reset_late)
{
   if (likely(dst_s->direct_srcs == NULL)) {
      rt_island_sig_t *src_s = dst_s->direct_src;
      if (unlikely(src_s == NULL))
         return false;
      if (skip_reset_late && (src_s->flags & RT_ISIG_RESET_LATE))
         return false;
      if (unlikely(src_s->direct_slices != NULL)) {
         bool changed = false;
         for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
            if (src_s->direct_targets[t] == dst_s)
               changed |= island_copy_direct_sig_slice(
                  src_s, dst_s, &(src_s->direct_slices[t]));
         }
         return changed;
      }
      if (unlikely(src_s->flags & RT_ISIG_SPEC_MIX))
         return island_spec_copy_mixed(src_s, dst_s);
      return island_copy_direct_sig_same(src_s, dst_s);
   }
   bool changed = false;
   for (uint32_t k = 0; k < dst_s->n_direct_srcs; k++) {
      const rt_island_direct_in_t *di = &(dst_s->direct_srcs[k]);
      if (skip_reset_late && (di->src_s->flags & RT_ISIG_RESET_LATE))
         continue;
      changed |= island_copy_direct_sig_slice(di->src_s, dst_s, &(di->slice));
   }
   return changed;
}

static inline bool island_copy_direct_sig(const rt_island_sig_t *src_s,
                                          rt_island_sig_t *dst_s)
{
   if (unlikely(src_s->flags & RT_ISIG_SPEC_MIX))
      return island_spec_copy_mixed(src_s, dst_s);
   return island_copy_direct_sig_same(src_s, dst_s);
}

// A four-state direct wire into an SV island with variants (flagged as a
// Mode A <-> Mode B wire to stay off the common path): a value with an
// unknown bit makes a "$a" island run "$ah".  DD->dst_isl is the target
// island; RT_IDIR_NOWAKE when its comb function does not read the signal.
static inline bool island_copy_direct_desc_sv(const rt_island_direct_desc_t *dd)
{
   island_snapshot_shadows(dd->dst_isl);
   const uint64_t *sa = (const uint64_t *)dd->src_a;
   const uint64_t *sb = (const uint64_t *)dd->src_b;
   uint64_t *da = (uint64_t *)dd->dst_a;
   uint64_t *db = (uint64_t *)dd->dst_b;
   const uint32_t count = dd->count;
   bool changed = false;
   uint64_t unk = 0;
   if (likely(count == 1)) {
      const uint64_t a = sa[0], b = sb[0];
      if (da[0] != a || db[0] != b) {
         da[0] = a;
         db[0] = b;
         changed = true;
      }
      unk = b;
   }
   else {
      for (uint32_t i = 0; i < count; i++) {
         const uint64_t a = sa[i], b = sb[i];
         if (da[i] != a || db[i] != b) {
            da[i] = a;
            db[i] = b;
            changed = true;
         }
         unk |= b;
      }
   }
   if (unlikely(unk != 0) && (dd->dst_isl->spec_sv & RT_ISLAND_SPEC_SV_A))
      island_spec_sv_unclean_in(dd->dst_isl);
   if (changed && unlikely(dd->dst_isl->has_ccone_dis))
      island_ccone_check_dis_sigs(dd->dst_isl);
   return changed && !(dd->flags & RT_IDIR_NOWAKE);
}

// RT_IDIR_MEMO: the source value (packed word or Mode B bytes) equals the
// one the last island_spec_copy_mixed of this wire left in its target
static inline bool island_spec_mix_memo_hit(const rt_island_direct_desc_t *dd)
{
   const rt_island_sig_t *dst_s = dd->mix_dst;
   if (dd->count > 8)
      return (dst_s->flags & (RT_ISIG_MIX_MEMO | RT_ISIG_SPEC_HELD))
         == RT_ISIG_MIX_MEMO
         && memcmp(dst_s->mix_shadow, dd->src_a, dd->count) == 0;

   uint64_t raw = 0;
   if (dd->count == 8)
      memcpy(&raw, dd->src_a, 8);
   else if (dd->count == 1)
      raw = dd->src_a[0];
   else
      memcpy(&raw, dd->src_a, dd->count);
   return (dst_s->flags & (RT_ISIG_MIX_MEMO | RT_ISIG_SPEC_HELD))
      == RT_ISIG_MIX_MEMO && dst_s->mix_memo == raw;
}

__attribute__((always_inline))
static inline bool island_copy_direct_desc(const rt_island_direct_desc_t *dd)
{
   if (likely(dd->flags & RT_IDIR_STD_LOGIC9)) {
      // A wire between a Mode A and a Mode B island is a VHDL one too
      if (unlikely(dd->flags & RT_IDIR_MIX)) {
         if (dd->flags & RT_IDIR_SPEC_SV)
            return island_copy_direct_desc_sv(dd);
         if (unlikely(dd->slice != NULL))
            return island_spec_copy_mixed_slice(dd->mix_src, dd->mix_dst,
                                                dd->slice);
         if ((dd->flags & RT_IDIR_MEMO) && island_spec_mix_memo_hit(dd))
            return false;
         return island_spec_copy_mixed(dd->mix_src, dd->mix_dst);
      }
      return island_commit_bytes(dd->dst_a, dd->src_a, dd->count);
   }

   if (unlikely(dd->dst_isl != NULL && dd->dst_isl->shadow_state != NULL))
      island_snapshot_shadows(dd->dst_isl);

   const uint32_t total_words = dd->count;
   const uint64_t *sa = (const uint64_t *)dd->src_a;
   uint64_t *da = (uint64_t *)dd->dst_a;

   if (dd->flags & RT_IDIR_TWO_STATE) {
         if (unlikely(dd->flags & RT_IDIR_MIX)) {
            if (likely(total_words == 1))
               return island_copy_direct_slice_two_state_1w(dd->mix_src,
                                                            dd->mix_dst,
                                                            dd->slice);
            return island_copy_direct_slice_two_state_nw(dd->mix_src,
                                                         dd->mix_dst,
                                                         dd->slice);
         }
      bool changed = false;
      if (likely(total_words == 1)) {
         if (da[0] != sa[0]) {
            da[0] = sa[0];
            changed = true;
         }
      }
      else {
         for (uint32_t i = 0; i < total_words; i++) {
            if (da[i] != sa[i]) {
               da[i] = sa[i];
               changed = true;
            }
         }
      }
      if (changed && unlikely(dd->dst_isl != NULL && dd->dst_isl->has_ccone_dis))
         island_ccone_check_dis_sigs(dd->dst_isl);
      return changed && !(dd->flags & RT_IDIR_NOWAKE);
   }

   const uint64_t *sb = (const uint64_t *)dd->src_b;
   uint64_t *db = (uint64_t *)dd->dst_b;
   bool changed = false;
   if (likely(total_words == 1)) {
      if (da[0] != sa[0] || db[0] != sb[0]) {
         da[0] = sa[0];
         db[0] = sb[0];
         changed = true;
      }
   }
   else {
      for (uint32_t i = 0; i < total_words; i++) {
         if (da[i] != sa[i] || db[i] != sb[i]) {
            da[i] = sa[i];
            db[i] = sb[i];
            changed = true;
         }
      }
   }
   if (changed && unlikely(dd->dst_isl != NULL && dd->dst_isl->has_ccone_dis))
      island_ccone_check_dis_sigs(dd->dst_isl);
   return changed && !(dd->flags & RT_IDIR_NOWAKE);
}

static inline void island_defer_dirty(rt_island_t *isl);

// A reader of a RT_ISIG_DIRECT_PUB source runs when it would have through
// its input watch on the kernel signal (rt_island_input_watch_inline): in
// the next delta cycle when the source changed in the blocking update phase
static inline void island_direct_wake(rt_island_t *dst_isl, bool pub)
{
   if (pub && model_blocking_update(dst_isl->model))
      island_defer_dirty(dst_isl);
   else
      island_mark_dirty(dst_isl);
}

__attribute__((noinline))
static void island_direct_wake_desc(const rt_island_direct_desc_t *dd)
{
   if (dd->flags & RT_IDIR_ACT)
      dd->dst_isl->state[dd->flags >> RT_IDIR_IDX_SHIFT] = 1;
   island_direct_wake(dd->dst_isl, !!(dd->flags & RT_IDIR_PUB));
}

// island_propagate_direct_comb counting the changed wires (NVC_ISLAND_STATS)
__attribute__((noinline))
static void island_propagate_direct_comb_stats(rt_island_t *isl)
{
   const uint32_t n = isl->n_direct_comb_descs;
   const rt_island_direct_desc_t *dd = isl->direct_comb_descs;
   for (uint32_t j = 0; j < n; j++, dd++) {
      if (unlikely((dd->flags & (RT_IDIR_TWO_STATE | RT_IDIR_MEMO))
                   == (RT_IDIR_TWO_STATE | RT_IDIR_MEMO))) {
         const uint64_t v = *(const uint64_t *)dd->src_a;
         rt_island_sig_t *gs = dd->mix_dst;
         if ((gs->flags & RT_ISIG_LAST_OUT_VALID) && gs->last_out_a == v) {
            j += dd->count;
            dd += dd->count;
            continue;
         }
         gs->last_out_a = v;
         gs->flags |= RT_ISIG_LAST_OUT_VALID;
         continue;
      }
      island_stats.wire_copies++;
      if (island_copy_direct_desc(dd) && dd->dst_isl != NULL) {
         island_stats.wire_changed++;
         if (likely(!(dd->flags & (RT_IDIR_ACT | RT_IDIR_PUB))))
            island_mark_dirty(dd->dst_isl);
         else
            island_direct_wake_desc(dd);
      }
   }
}

__attribute__((noinline))
static void island_propagate_direct_comb_guarded(rt_island_t *isl)
{
   const uint32_t n = isl->n_direct_comb_descs;
   const rt_island_direct_desc_t *dd = isl->direct_comb_descs;
   uint64_t guard_diff = ~UINT64_C(0);
   uint32_t guard_rem = 0;
   for (uint32_t j = 0; j < n; j++, dd++) {
      if ((dd->flags & (RT_IDIR_TWO_STATE | RT_IDIR_MEMO))
          == (RT_IDIR_TWO_STATE | RT_IDIR_MEMO)) {
         const uint64_t v = *(const uint64_t *)dd->src_a;
         rt_island_sig_t *gs = dd->mix_dst;
         if ((gs->flags & RT_ISIG_LAST_OUT_VALID) && gs->last_out_a == v) {
            j += dd->count;
            dd += dd->count;
            guard_rem = 0;
            continue;
         }
         guard_diff = (gs->flags & RT_ISIG_LAST_OUT_VALID)
            ? (gs->last_out_a ^ v) : ~UINT64_C(0);
         guard_rem = dd->count;
         gs->last_out_a = v;
         gs->flags |= RT_ISIG_LAST_OUT_VALID;
         continue;
      }
      if (guard_rem > 0) {
         guard_rem--;
         if ((dd->flags & (RT_IDIR_TWO_STATE | RT_IDIR_MIX))
             == (RT_IDIR_TWO_STATE | RT_IDIR_MIX) && dd->count == 1) {
            const rt_island_direct_slice_t *sl = dd->slice;
            const uint64_t mask = (sl->len == 64u)
               ? ~UINT64_C(0) : ((UINT64_C(1) << sl->len) - 1u);
            const uint32_t s_sh = dd->mix_src->width - sl->src_off - sl->len;
            if (((guard_diff >> s_sh) & mask) == 0)
               continue;
         }
      }
      if (island_copy_direct_desc(dd) && dd->dst_isl != NULL) {
         if (likely(!(dd->flags & (RT_IDIR_ACT | RT_IDIR_PUB))))
            island_mark_dirty(dd->dst_isl);
         else
            island_direct_wake_desc(dd);
      }
   }
}

static inline void island_propagate_direct_comb(rt_island_t *isl)
{
   if (unlikely(island_stats_on)) {
      island_propagate_direct_comb_stats(isl);
      return;
   }
   if (unlikely(isl->direct_guarded)) {
      island_propagate_direct_comb_guarded(isl);
      return;
   }
   const uint32_t n = isl->n_direct_comb_descs;
   const rt_island_direct_desc_t *dd = isl->direct_comb_descs;
   for (uint32_t j = 0; j < n; j++, dd++) {
      if (island_copy_direct_desc(dd) && dd->dst_isl != NULL) {
         if (likely(!(dd->flags & (RT_IDIR_ACT | RT_IDIR_PUB))))
            island_mark_dirty(dd->dst_isl);
         else
            island_direct_wake_desc(dd);
      }
   }
}

static void island_apply_direct_outs(rt_island_t *isl)
{
   if (isl->n_direct_comb_descs > 0) {
      island_propagate_direct_comb(isl);
      return;
   }

   for (uint32_t j = 0; j < isl->n_direct_comb_outs; j++) {
      const rt_island_sig_t *src_s = &(isl->sigs[isl->direct_comb_outs[j]]);
      if (!(src_s->flags & RT_ISIG_DIRECT_LINK))
         continue;
      for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
         rt_island_sig_t *dst_s = src_s->direct_targets[t];
         if (island_copy_direct_target(src_s, t)
             && (dst_s->flags & RT_ISIG_COMB_READ)
             && dst_s->isl->eval_handle != JIT_HANDLE_INVALID)
            island_direct_wake(dst_s->isl,
                               !!(src_s->flags & RT_ISIG_DIRECT_PUB));
      }
   }
}

static inline void island_defer_dirty(rt_island_t *isl)
{
   if (!isl->in_defer_dirty) {
      isl->in_defer_dirty = true;
      APUSH(isl->mgr->defer_dirty_q, isl);
   }
   rt_island_request_delta(isl->model);
}

// A VHDL signal assignment takes effect one delta cycle after the process
// that executes it.  VHDL islands therefore evaluate their combinational
// processes readers-first (reverse topological order, see
// vi_build_comb_unit) so every process sees the values of the current
// delta, and run again in the next delta when a signal that is both
// written and read by combinational processes of the island changed.  This
// keeps the delta cycle of every value change identical to
// --rtl-islands=off.
static bool island_sig_buf_differs(const uint8_t *a_base, const uint8_t *b_base,
                                   const rt_island_sig_t *s)
{
   if (s->flags & RT_ISIG_STD_LOGIC9)
      return memcmp(a_base + s->a_off, b_base + s->a_off,
                    (size_t)s->width * s->nelems * s->elem_size) != 0;
   const size_t bytes = (size_t)s->nwords * s->nelems * sizeof(uint64_t);
   if (memcmp(a_base + s->a_off, b_base + s->a_off, bytes) != 0)
      return true;
   return !(s->flags & RT_ISIG_TWO_STATE)
      && memcmp(a_base + s->b_off, b_base + s->b_off, bytes) != 0;
}

static bool island_check_feedback(rt_island_t *isl)
{
   bool changed = false;
   if (likely(isl->act_on && isl->fb_mask != NULL
              && !isl->state[RT_ISLAND_ACT_ALL(isl->nsigs)])) {
      const uint64_t *wbits =
         (const uint64_t *)(isl->state + RT_ISLAND_ACT_WBITS(isl->nsigs));
      const uint64_t *fb_mask = isl->fb_mask;
      const uint64_t *always = isl->fb_always_mask;
      const uint32_t nw = isl->n_fb_words;
      for (uint32_t w = 0; w < nw; w++) {
         uint64_t m = wbits[w];
         if (unlikely(always != NULL))
            m |= always[w];
         m &= fb_mask[w];
         while (m != 0) {
            const uint32_t sidx = (w << 6) + (uint32_t)__builtin_ctzll(m);
            m &= m - 1u;
            const rt_island_sig_t *s = &(isl->sigs[sidx]);
            if (island_sig_buf_differs(isl->state, isl->fb_shadow, s)) {
               island_copy_sig_buf(isl->fb_shadow, isl->state, s);
               island_act_mark(isl, sidx);
               changed = true;
            }
         }
      }
   }
   else {
      for (uint32_t j = 0; j < isl->n_fb_sigs; j++) {
         const rt_island_sig_t *s = &(isl->sigs[isl->fb_sigs[j]]);
         if (island_sig_buf_differs(isl->state, isl->fb_shadow, s)) {
            island_copy_sig_buf(isl->fb_shadow, isl->state, s);
            island_act_mark(isl, isl->fb_sigs[j]);
            changed = true;
         }
      }
   }
   if (changed && unlikely(island_act_stats) && isl->act_on)
      island_act_info(isl)->fb_reruns++;
   return changed;
}

static inline void island_after_comb(rt_island_t *isl)
{
   if (unlikely(isl->n_fb_sigs > 0) && island_check_feedback(isl))
      island_defer_dirty(isl);
}

static inline void island_comb_direct_outs(rt_island_t *isl)
{
   if (isl->is_vhdl) {
      if (!isl->in_defer_direct) {
         isl->in_defer_direct = true;
         APUSH(isl->mgr->defer_direct_q, isl);
      }
      rt_island_request_delta(isl->model);
   }
   else
      island_propagate_direct_comb(isl);
}

static void island_init_feedback(rt_island_t *isl)
{
   free(isl->fb_sigs);
   free(isl->fb_shadow);
   free(isl->fb_mask);
   free(isl->fb_always_mask);
   isl->fb_sigs = NULL;
   isl->fb_shadow = NULL;
   isl->fb_mask = NULL;
   isl->fb_always_mask = NULL;
   isl->n_fb_sigs = 0;
   isl->n_fb_words = 0;

   if (isl->eval_handle == JIT_HANDLE_INVALID)
      return;

   const uint32_t mask = RT_ISIG_VHDL | RT_ISIG_COMB_WRITTEN | RT_ISIG_COMB_READ;
   uint32_t max_word = 0;
   bool any_always = false;
   for (uint32_t j = 0; j < isl->nsigs; j++) {
      const rt_island_sig_t *s = &(isl->sigs[j]);
      if ((s->flags & mask) != mask || (s->flags & RT_ISIG_SPARSE_RAM))
         continue;
      if (isl->fb_sigs == NULL)
         isl->fb_sigs = xmalloc_array(isl->nsigs, sizeof(uint32_t));
      isl->fb_sigs[isl->n_fb_sigs++] = j;
      max_word = (j >> 6) + 1u;
      if (s->flags & (RT_ISIG_FF_WRITTEN | RT_ISIG_IN))
         any_always = true;
   }

   if (isl->n_fb_sigs > 0) {
      isl->fb_shadow = xmalloc(MAX(1u, isl->state_bytes));
      memcpy(isl->fb_shadow, isl->state, isl->state_bytes);
      isl->n_fb_words = max_word;
      isl->fb_mask = xcalloc_array(max_word, sizeof(uint64_t));
      if (any_always)
         isl->fb_always_mask = xcalloc_array(max_word, sizeof(uint64_t));
      for (uint32_t k = 0; k < isl->n_fb_sigs; k++) {
         const uint32_t sidx = isl->fb_sigs[k];
         isl->fb_mask[sidx >> 6] |= UINT64_C(1) << (sidx & 63u);
         if (any_always && (isl->sigs[sidx].flags & (RT_ISIG_FF_WRITTEN | RT_ISIG_IN)))
            isl->fb_always_mask[sidx >> 6] |= UINT64_C(1) << (sidx & 63u);
      }
      isl->act_wbits_used = true;
   }
   else
      isl->act_wbits_used = (isl->ext_out_mask != NULL);
}

// Process activity (see RT_ISLAND_ACT_BYTES): every runtime path that
// writes a new value into the state of a VHDL island signal (input sync,
// flip-flop commit, direct wire, the feedback check after a comb call)
// sets its change byte with island_act_mark, and the bytes are cleared
// after each comb call.  The comb function skips a process when no signal
// it reads has its change byte set, which is exact because a combinational
// process computes its outputs from the signals it reads only.  Writes
// that may need the writers to run again (forces, deposits, releases, the
// first call) set the run-all byte instead.  NVC_ISLAND_ACT_CHECK (on by
// default in debug builds) keeps a copy of the state and checks that no
// change was missed.
// True when no IEEE package warning can be reported for the rest of the
// run: --ieee-warnings=off (not off-at-0, which turns them on after time
// 0), for the native implementations, and the constant the VHDL package
// bodies test, which an option given after the packages were initialised
// does not change
static bool island_ieee_warnings_off(rt_island_t *isl)
{
   if (opt_get_int(OPT_IEEE_WARNINGS) != IEEE_WARNINGS_OFF)
      return false;

   jit_t *jit = rt_island_model_jit(isl->mgr->model);
   if (jit == NULL)
      return false;

   jit_handle_t handle = jit_lazy_compile(jit, ident_new("NVC.SIM_PKG"));
   if (handle == JIT_HANDLE_INVALID)
      return false;

   void *pkg = jit_link(jit, handle);
   if (pkg == NULL)
      return false;

   const uint8_t *no_warning =
      jit_get_frame_var(jit, handle, pkg, ident_new("IEEE_NO_WARNING"));
   return no_warning != NULL && *no_warning != 0;
}

static void island_init_act(rt_island_t *isl)
{
   rt_island_mgr_t *mgr = isl->mgr;
   if (isl->isl_id < mgr->n_act_info) {
      island_act_info_t *ai = &(mgr->act_info[isl->isl_id]);
      free(ai->sigs);
      free(ai->shadow);
      memset(ai, 0, sizeof(island_act_info_t));
   }
   isl->act_on = false;

   // Every VHDL island comb function is built with the change bytes
   if (isl->eval_handle == JIT_HANDLE_INVALID || !isl->is_vhdl
       || isl->nsigs == 0 || !(isl->sigs[0].flags & RT_ISIG_VHDL))
      return;

   if (isl->isl_id >= mgr->n_act_info) {
      const uint32_t n = MAX(isl->isl_id + 1, mgr->islands.count);
      mgr->act_info = xrealloc_array(mgr->act_info, n,
                                     sizeof(island_act_info_t));
      memset(mgr->act_info + mgr->n_act_info, 0,
             (n - mgr->n_act_info) * sizeof(island_act_info_t));
      mgr->n_act_info = n;
   }

   island_act_info_t *ai = &(mgr->act_info[isl->isl_id]);
   ai->all = true;
   isl->act_on = true;
   for (uint32_t j = 0; j < isl->nsigs; j++) {
      const rt_island_sig_t *s = &(isl->sigs[j]);
      if (!(s->flags & RT_ISIG_ACT))
         continue;
      // The value of a VHDL island signal fills whole 64-bit words, the
      // padding of a std_logic vector is never written
      uint32_t nbytes;
      if (s->flags & RT_ISIG_STD_LOGIC9)
         nbytes = ALIGN_UP(s->width * s->nelems * s->elem_size, 8u);
      else if (s->flags & RT_ISIG_TWO_STATE)
         nbytes = s->nwords * s->nelems * 8u;
      else {
         // Not a VHDL island layout: run every process on every call
         ai->every = true;
         continue;
      }
      assert(s->a_off % 8u == 0 && s->a_off + nbytes <= isl->state_bytes);
      if (ai->sigs == NULL)
         ai->sigs = xmalloc_array(isl->nsigs, sizeof(rt_island_act_t));
      ai->sigs[ai->n_sigs++] = (rt_island_act_t){
         .off    = s->a_off,
         .nwords = nbytes / 8u,
         .idx    = j,
      };
   }

   assert(RT_ISLAND_ACT_BYTES(isl->nsigs) <= isl->state_bytes);
   isl->state[RT_ISLAND_ACT_NOWARN(isl->nsigs)] =
      island_ieee_warnings_off(isl);
   if (island_act_check) {
      ai->shadow = xmalloc(MAX(1u, isl->state_bytes));
      memcpy(ai->shadow, isl->state, isl->state_bytes);
   }
}

static void island_act_verify(rt_island_t *isl, bool all)
{
   // NVC_ISLAND_ACT_CHECK: every signal whose value differs from the one
   // the previous call saw must have its change byte set
   const island_act_info_t *ai = island_act_info(isl);
   uint8_t *chg = isl->state;
   uint8_t *shadow = ai->shadow;
   for (uint32_t j = 0; j < ai->n_sigs; j++) {
      const rt_island_act_t *a = &(ai->sigs[j]);
      const uint64_t *cur = (const uint64_t *)(chg + a->off);
      uint64_t *old = (uint64_t *)(shadow + a->off);
      uint64_t diff = 0;
      for (uint32_t w = 0; w < a->nwords; w++)
         diff |= cur[w] ^ old[w];
      if (diff == 0)
         continue;
      if (!all && !chg[a->idx])
         fatal_trace("island %u signal %u (flags %x) changed without its "
                     "change byte", isl->isl_id, a->idx,
                     isl->sigs[a->idx].flags);
      for (uint32_t w = 0; w < a->nwords; w++)
         old[w] = cur[w];
   }
}

static inline void island_act_prepare(rt_island_t *isl)
{
   island_act_info_t *ai = island_act_info(isl);
   const bool all = ai->all || ai->every || isl->has_forces
      || !island_act_enabled;
   ai->all = false;
   isl->state[RT_ISLAND_ACT_ALL(isl->nsigs)] = all;
   if (likely(!all) && isl->act_wbits_used) {
      const uint32_t wbytes = RT_ISLAND_ACT_WBYTES(isl->nsigs);
      if (likely(wbytes == 8u))
         *(uint64_t *)(isl->state + RT_ISLAND_ACT_WBITS(isl->nsigs)) = 0;
      else if (wbytes > 0)
         memset(isl->state + RT_ISLAND_ACT_WBITS(isl->nsigs), 0, wbytes);
   }

   if (unlikely(island_act_check))
      island_act_verify(isl, all);

   if (unlikely(island_act_stats)) {
      ai->calls++;
      ai->all_calls += all;
   }
}

static inline void island_act_done(rt_island_t *isl)
{
   memset(isl->state, 0, isl->nsigs);
}

static inline void island_act_invalidate(rt_island_t *isl)
{
   if (isl->act_on)
      island_act_info(isl)->all = true;
}

static void island_act_report(rt_island_mgr_t *mgr)
{
   // NVC_ISLAND_ACT_STATS: the process counters are only updated by comb
   // functions lowered with the same variable set
   uint64_t calls = 0, all = 0, fb = 0, run = 0, visit = 0;
   uint32_t nisl = 0;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      if (!isl->act_on)
         continue;
      nisl++;
      const island_act_info_t *ai = &(mgr->act_info[isl->isl_id]);
      calls += ai->calls;
      all += ai->all_calls;
      fb += ai->fb_reruns;
      const uint64_t *cnt =
         (const uint64_t *)(isl->state + RT_ISLAND_ACT_CNT(isl->nsigs));
      run += cnt[0];
      visit += cnt[1];
   }
   fprintf(stderr, "island act: %u islands, %"PRIu64" comb calls (%"PRIu64
           " run-all), %"PRIu64" feedback re-runs, %"PRIu64" processes "
           "visited, %"PRIu64" run (%.1f%%)\n", nisl, calls, all, fb, visit,
           run, visit ? 100.0 * run / visit : 0.0);
}

static inline bool island_direct_need_guard(const rt_island_sig_t *src_s)
{
   return src_s->direct_slices != NULL
      && src_s->n_direct_targets >= 2
      && (src_s->flags & RT_ISIG_TWO_STATE)
      && !(src_s->flags & (RT_ISIG_FF_WRITTEN | RT_ISIG_DIRECT_PUB))
      && src_s->nwords == 1 && src_s->nelems == 1;
}

static void island_refresh_direct_comb_descs(rt_island_t *isl)
{
   isl->direct_act = false;
   isl->direct_guarded = false;
   uint32_t total = 0;
   for (uint32_t j = 0; j < isl->n_direct_comb_outs; j++) {
      const rt_island_sig_t *src_s = &(isl->sigs[isl->direct_comb_outs[j]]);
      if (!(src_s->flags & RT_ISIG_DIRECT_LINK))
         continue;
      if (island_direct_need_guard(src_s))
         total++;
      total += src_s->n_direct_targets;
   }
   // Rebuilt in place when the number is unchanged: a speculative Mode A
   // switch (island_spec_rebuild) may happen while they are walked
   if (total != isl->n_direct_comb_descs || total == 0) {
      island_afree(isl->mgr, isl->direct_comb_descs);
      isl->direct_comb_descs = NULL;
      isl->n_direct_comb_descs = 0;
      if (total == 0)
         return;
      isl->direct_comb_descs = island_acalloc(isl->mgr, total,
                                              sizeof(rt_island_direct_desc_t));
   }
   uint32_t pos = 0;
   for (uint32_t j = 0; j < isl->n_direct_comb_outs; j++) {
      const rt_island_sig_t *src_s = &(isl->sigs[isl->direct_comb_outs[j]]);
      if (!(src_s->flags & RT_ISIG_DIRECT_LINK))
         continue;
      uint32_t fl = 0;
      if (src_s->flags & RT_ISIG_STD_LOGIC9)
         fl |= RT_IDIR_STD_LOGIC9;
      else if (src_s->flags & RT_ISIG_TWO_STATE)
         fl |= RT_IDIR_TWO_STATE;
      const uint32_t cnt = (fl & RT_IDIR_STD_LOGIC9)
         ? (src_s->width * src_s->nelems * src_s->elem_size)
         : (src_s->nwords * src_s->nelems);
      const uint8_t *sa = isl->state + src_s->a_off;
      const uint8_t *sb = (fl & (RT_IDIR_STD_LOGIC9 | RT_IDIR_TWO_STATE))
         ? NULL : (isl->state + src_s->b_off);

      if (island_direct_need_guard(src_s)) {
         rt_island_sig_t *ms = (rt_island_sig_t *)src_s;
         ms->flags &= ~RT_ISIG_LAST_OUT_VALID;
         isl->direct_guarded = true;
         rt_island_direct_desc_t *gd = &(isl->direct_comb_descs[pos++]);
         gd->src_a = sa;
         gd->dst_a = NULL;
         gd->mix_src = NULL;
         gd->mix_dst = ms;
         gd->dst_isl = NULL;
         gd->slice = NULL;
         gd->count = src_s->n_direct_targets;
         gd->flags = RT_IDIR_TWO_STATE | RT_IDIR_MEMO;
      }
      for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
         rt_island_sig_t *dst_s = src_s->direct_targets[t];
         rt_island_t *disl = dst_s->isl;
         rt_island_direct_desc_t *dd = &(isl->direct_comb_descs[pos++]);
         const rt_island_direct_slice_t *sl = src_s->direct_slices != NULL
            ? &(src_s->direct_slices[t]) : NULL;
         const uint32_t s_tot = src_s->width * src_s->nelems;
         const uint32_t d_tot = dst_s->width * dst_s->nelems;
         const bool is_slice = sl != NULL
            && (sl->src_off != 0 || sl->dst_off != 0
                || sl->len != s_tot || sl->len != d_tot);
         dd->slice = NULL;
         dd->dst_isl = ((dst_s->flags & RT_ISIG_COMB_READ)
                        && disl->eval_handle != JIT_HANDLE_INVALID)
            ? disl : NULL;
         if (is_slice) {
            const uint32_t repr = RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9;
            dd->flags = (src_s->flags & RT_ISIG_DIRECT_PUB)
               ? RT_IDIR_PUB : 0u;
            if (((src_s->flags ^ dst_s->flags) & repr) != 0
                || (dst_s->flags & RT_ISIG_SPEC_HELD)) {
               dd->flags |= RT_IDIR_STD_LOGIC9 | RT_IDIR_MIX;
               dd->src_a = NULL;
               dd->dst_a = NULL;
               dd->mix_src = src_s;
               dd->mix_dst = dst_s;
               dd->slice = sl;
               dd->count = sl->len;
            }
            else if (src_s->flags & RT_ISIG_STD_LOGIC9) {
               dd->flags |= RT_IDIR_STD_LOGIC9;
               dd->src_a = isl->state + src_s->a_off + sl->src_off;
               dd->dst_a = disl->state + dst_s->a_off + sl->dst_off;
               dd->src_b = NULL;
               dd->dst_b = NULL;
               dd->count = sl->len;
            }
            else {
               dd->flags |= RT_IDIR_TWO_STATE | RT_IDIR_MIX;
               dd->src_a = isl->state + src_s->a_off;
               dd->dst_a = disl->state + dst_s->a_off;
               dd->mix_src = src_s;
               dd->mix_dst = dst_s;
               dd->slice = sl;
               dd->count = (src_s->nwords == 1 && dst_s->nwords == 1) ? 1u : 0u;
            }
         }
         else {
            dd->src_a = sa;
            dd->dst_a = disl->state + dst_s->a_off;
            dd->src_b = sb;
            dd->dst_b = (sb != NULL) ? (disl->state + dst_s->b_off) : NULL;
            dd->count = cnt;
            dd->flags = fl;
            if (src_s->flags & RT_ISIG_DIRECT_PUB)
               dd->flags |= RT_IDIR_PUB;
            if (((src_s->flags ^ dst_s->flags)
                 & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9))
                || (dst_s->flags & RT_ISIG_SPEC_HELD)) {
               dd->flags = RT_IDIR_STD_LOGIC9 | RT_IDIR_MIX
                  | (dd->flags & RT_IDIR_PUB);
               dd->slice = NULL;
               dd->mix_src = src_s;
               dd->mix_dst = dst_s;
               // Values island_spec_copy_mixed memoises in the target
               const uint32_t total = src_s->width * src_s->nelems;
               if (!(dst_s->flags & RT_ISIG_SPEC_HELD)
                   && src_s->elem_size == 1 && dst_s->elem_size == 1) {
                  if ((src_s->flags & RT_ISIG_TWO_STATE)
                      && (dst_s->flags & RT_ISIG_STD_LOGIC9)
                      && src_s->nwords * src_s->nelems == 1) {
                     dd->flags |= RT_IDIR_MEMO;
                     dd->count = 8;
                  }
                  else if ((src_s->flags & RT_ISIG_STD_LOGIC9)
                           && (dst_s->flags & RT_ISIG_TWO_STATE)
                           && total >= 1) {
                     dd->flags |= RT_IDIR_MEMO;
                     dd->count = total;
                  }
               }
            }
            if (!(dd->flags & (RT_IDIR_STD_LOGIC9 | RT_IDIR_TWO_STATE))
                && disl->spec != NULL && disl->spec->sv && !disl->spec->pinned) {
               assert(!(dd->flags & RT_IDIR_ACT));
               dd->flags |= RT_IDIR_STD_LOGIC9 | RT_IDIR_MIX | RT_IDIR_SPEC_SV;
               if (dd->dst_isl == NULL)
                  dd->flags |= RT_IDIR_NOWAKE;
               dd->dst_isl = disl;
            }
            if ((disl->shadow_state != NULL || disl->has_ccone_dis)
                && dd->dst_isl == NULL) {
               dd->dst_isl = disl;
               dd->flags |= RT_IDIR_NOWAKE;
            }
         }
         if (dst_s->flags & RT_ISIG_ACT) {
            assert(dst_s->sig_idx < (UINT32_C(1) << (32 - RT_IDIR_IDX_SHIFT)));
            dd->flags |= RT_IDIR_ACT | (dst_s->sig_idx << RT_IDIR_IDX_SHIFT);
            isl->direct_act = true;
         }
      }
   }
   isl->n_direct_comb_descs = pos;
}

////////////////////////////////////////////////////////////////////////////////
// Speculative Mode A at run time (islands elaborated with NVC_ISLAND_SPEC=1)
//
// An island with a Mode A variant runs Mode B from time zero.  At a
// promotion check (rt_island_promote_deferred, the start of a delta cycle,
// when no flip-flop commit of the island is pending) every live signal of
// its state must be '0'/'1': the state is then packed in place to the Mode A
// layout, the island signals take the Mode A offsets and flags
// (RT_ISIG_SPEC_A), the island calls its Mode A functions and every
// descriptor that points into its state is rebuilt.  A Mode A island never
// holds a value other than '0'/'1': a signal that is not clean keeps the
// whole island in Mode B, and every way a value enters the island checks it
// first and converts the island back to Mode B (exact unpack) before the
// value is stored:
//  - kernel inputs (island_sync_in_sig) and direct wires from a Mode B
//    island (island_spec_copy_mixed) check the bytes word-wise;
//  - the Mode A functions return a deopt code instead of computing what
//    two-state storage cannot hold (non-01 literal, failing check, report);
//    the comb call is undone (the signals comb processes read back are
//    restored from the feedback shadow, the others are recomputed) and the
//    flip-flop call's next-state writes are discarded, then the Mode B
//    function runs in the same delta;
//  - forces, deposits and releases pin the island to Mode B before they
//    touch it.
// Values leave the island the same way in both modes (unpacked exactly to
// the kernel signal, which observers such as waves and VPI read).
// A switch never schedules anything and changes no value, so every value,
// event and delta cycle is the one of Mode B.  Repeated deopts back off
// exponentially and pin the island to Mode B.

#define ISLAND_SPEC_PIN_DEOPTS   32u
#define ISLAND_SPEC_PIN_REPORTS  4u

// Promotion has a cost: the state is converted twice, every descriptor of
// the island and its neighbours is rebuilt, and holding a value needs the
// checked functions ("$ah"), lowered on their first call.  Values that are
// not '0'/'1' just after time zero mostly clear when reset ends, so an
// island that would hold values waits ISLAND_SPEC_HOLD_WAIT ticks from its
// first such check before it is promoted holding them.  An island that
// deopts within ISLAND_SPEC_QUICK ticks of ISLAND_SPEC_COST_PIN successive
// promotions loses more than it gains: it is retried only every
// ISLAND_SPEC_COST_RETRY ticks until it stays in Mode A longer.
#define ISLAND_SPEC_HOLD_WAIT    1024u
#define ISLAND_SPEC_QUICK        64u
#define ISLAND_SPEC_COST_PIN     4u
#define ISLAND_SPEC_COST_RETRY   (UINT64_C(1) << 20)
#define ISLAND_SPEC_MAX_IVAL     (UINT32_C(1) << 14)

// Promoting an island lowers its variants and runs them interpreted until
// the JIT compiles them: the cost of thousands of evaluations, which a
// short run never gets back (VeeR hello: 16k ticks, 1,752 islands, 18%
// slower when they are all promoted).  No island is promoted before
// ISLAND_SPEC_START ticks; reset and initialisation settle meanwhile, and a
// long run loses only the start of its time in Mode A.
#define ISLAND_SPEC_START        (UINT64_C(1) << 17)
#define ISLAND_SPEC_TIMELINE     40u

static int island_spec_stress = -1;

// NVC_ISLAND_SPEC_STRESS=N: a promotion check on every delta and a deopt
// of every Mode A island each N deltas (test knob)
static uint32_t island_spec_stress_n(void)
{
   if (island_spec_stress < 0) {
      const char *env = getenv("NVC_ISLAND_SPEC_STRESS");
      island_spec_stress = env != NULL ? MAX(0, atoi(env)) : 0;
   }
   return (uint32_t)island_spec_stress;
}

static int64_t island_spec_hold_wait_env = -1;

// Ticks an island waits before it is promoted holding values;
// NVC_ISLAND_SPEC_HOLD_WAIT=N overrides it (test knob)
static uint64_t island_spec_hold_wait(void)
{
   if (island_spec_hold_wait_env < 0) {
      const char *env = getenv("NVC_ISLAND_SPEC_HOLD_WAIT");
      island_spec_hold_wait_env =
         env != NULL ? MAX(0, atoi(env)) : ISLAND_SPEC_HOLD_WAIT;
   }
   return (uint64_t)island_spec_hold_wait_env;
}

static int64_t island_spec_start_env = -1;

// Tick of the first promotion check; NVC_ISLAND_SPEC_START=N overrides it
// (test knob)
static uint64_t island_spec_start(void)
{
   if (island_spec_start_env < 0) {
      const char *env = getenv("NVC_ISLAND_SPEC_START");
      island_spec_start_env =
         env != NULL ? MAX(8, atoll(env)) : (int64_t)ISLAND_SPEC_START;
   }
   return (uint64_t)island_spec_start_env;
}

static uint8_t *island_spec_scratch(size_t n)
{
   if (n > island_spec_tmp_size) {
      island_spec_tmp_size = MAX(n, 256u);
      island_spec_tmp = xrealloc(island_spec_tmp, island_spec_tmp_size);
   }
   return island_spec_tmp;
}

// Held bytes of a Mode A island (RT_ISLAND_SPEC_HELD_OFF)
static inline uint8_t *island_spec_held(const rt_island_t *isl)
{
   return isl->state + RT_ISLAND_SPEC_HELD_OFF(isl->spec->hdr_bytes);
}

static inline uint8_t *island_spec_req(const rt_island_t *isl)
{
   return isl->state + RT_ISLAND_SPEC_REQ_OFF(isl->spec->hdr_bytes,
                                              isl->nsigs);
}

static inline uint32_t island_spec_rows_bytes(const rt_island_sig_t *s)
{
   return s->nwords * s->nelems * 8u;
}

// Row clean tracking keeps the rows of a 2D signal packed while some are
// held.  Outputs and observers read clean rows from a_off and held rows
// from x_off; inputs, direct wires and comb-written 2D signals are held
// whole instead.
static bool island_spec_rows_ok(const rt_island_t *isl, uint32_t i)
{
   const rt_island_sig_t *s = &(isl->sigs[i]);
   if (!(isl->spec->a_flags[i] & RT_ISIG_SPEC_ROWF))
      return false;
   const uint32_t ext = RT_ISIG_IN | RT_ISIG_DIRECT_LINK | RT_ISIG_COMB_WRITTEN;
   return (s->flags & RT_ISIG_FF_WRITTEN) && !(s->flags & ext)
      && s->n_direct_targets == 0 && s->direct_src == NULL
      && s->n_direct_aliases == 0;
}

// Layout of signal I of the island after a switch (TO_A) or a change of its
// held byte, which must already be in the state
static void island_spec_set_sig_layout(rt_island_t *isl, uint32_t i,
                                       bool to_a)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_sig_t *s = &(isl->sigs[i]);
   const bool packed = !!(sp->a_flags[i] & RT_ISIG_TWO_STATE);
   s->flags &= ~(RT_ISIG_SPEC_A | RT_ISIG_SPEC_HELD | RT_ISIG_SPEC_ROWF
                 | RT_ISIG_SPEC_ROWS | RT_ISIG_LAST_OUT_VALID);
   if (!to_a) {
      s->a_off = sp->b_off[i];
      if (packed)
         s->flags = (s->flags & ~RT_ISIG_TWO_STATE) | RT_ISIG_STD_LOGIC9;
      return;
   }

   s->flags |= RT_ISIG_SPEC_A;
   if (!packed) {
      s->a_off = sp->a_off[i];
      return;
   }
   if (island_spec_held(isl)[i]) {
      s->a_off = sp->x_off[i];
      s->flags = (s->flags & ~RT_ISIG_TWO_STATE) | RT_ISIG_STD_LOGIC9
         | RT_ISIG_SPEC_HELD;
      return;
   }
   s->a_off = sp->a_off[i];
   s->flags = (s->flags & ~RT_ISIG_STD_LOGIC9) | RT_ISIG_TWO_STATE;
   if (sp->a_flags[i] & RT_ISIG_SPEC_ROWF) {
      s->flags |= RT_ISIG_SPEC_ROWF;
      // Some row may be held: the runtime must not read the whole value
      const uint32_t nb = RT_ISLAND_SPEC_ROWF_BYTES(s->nelems);
      const uint8_t *rf = isl->state + s->a_off + island_spec_rows_bytes(s);
      bool any = false;
      const bool two = isl->next_state != NULL
         && !(s->flags & RT_ISIG_SPARSE_RAM);
      for (uint32_t k = 0; k < nb && !any; k++)
         any = rf[k] != 0 || (two && rf[k + sp->stride] != 0);
      if (any)
         s->flags |= RT_ISIG_SPEC_ROWS;
   }
}

// NVC_ISLAND_SPEC_STATS=3: one line per switch on stderr
static void island_spec_trace(rt_island_t *isl, const char *what, int arg)
{
   static const char *names[RT_ISLAND_DEOPT_COUNT] = {
      "none", "literal", "range", "conv", "report", "state", "input",
      "put", "stress", "unclean", "row", "novar", "xstore"
   };
   unsigned deltas = 0;
   const uint64_t now = model_now(isl->model, &deltas);
   if (strcmp(what, "promote") == 0)
      fprintf(stderr, "ISLAND_SPEC_TRACE: %"PRIu64"+%u tick=%"PRIu64
              " island=%u promote held=%d held_rows=%d\n", now, deltas,
              isl->mgr->spec_tick, isl->isl_id, arg & 0xffff, arg >> 16);
   else
      fprintf(stderr, "ISLAND_SPEC_TRACE: %"PRIu64"+%u tick=%"PRIu64
              " island=%u %s %s\n", now, deltas, isl->mgr->spec_tick,
              isl->isl_id, what, names[arg]);
}

static void island_spec_set_handles(rt_island_t *isl);

static void island_spec_set_layout(rt_island_t *isl, bool to_a)
{
   rt_island_spec_t *sp = isl->spec;
   isl->state_bytes = to_a ? sp->stride : sp->stride_b;
   if (isl->next_state != NULL)
      isl->next_state = isl->state + isl->state_bytes;
   isl->spec_a = to_a;
   if (sp->sparse_log_off > 0)
      isl->sparse_log_off = to_a ? sp->sparse_log_off : sp->sparse_log_off_b;

   for (uint32_t i = 0; i < isl->nsigs; i++)
      island_spec_set_sig_layout(isl, i, to_a);

   sp->checks = false;
   island_spec_set_handles(isl);
}

// The functions of the island for its mode: Mode A ones that test the held
// bytes while a signal or row is held (sp->checks), the others otherwise
static void island_spec_set_handles(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   const bool to_a = isl->spec_a;
   isl->eval_handle = !to_a ? sp->eval_handle_b
      : sp->checks ? sp->eval_handle_h : sp->eval_handle;
   isl->eval_func = NULL;
   isl->eval_fn = NULL;
   for (uint32_t d = 0; d < isl->ndomains; d++) {
      rt_island_domain_t *dom = &(isl->domains[d]);
      dom->ff_handle = !to_a ? sp->ff_handles_b[d]
         : sp->checks ? sp->ff_handles_h[d] : sp->ff_handles[d];
      dom->ff_func = NULL;
      dom->ff_fn = NULL;
      rt_super_domain_t *sd = dom->super_dom;
      if (sd != NULL && sd->ff_entries != NULL) {
         for (uint32_t k = 0; k < sd->n_doms; k++) {
            if (sd->ff_entries[k].dom == dom) {
               sd->ff_entries[k].ff_fn = NULL;
               sd->ff_entries[k].ff_func = NULL;
            }
         }
      }
   }
}

static void island_spec_refresh_in_descs(rt_island_t *isl)
{
   for (uint32_t j = 0; j < isl->n_in_sigs; j++) {
      const rt_island_sig_t *s = &(isl->sigs[isl->in_sigs[j]]);
      rt_island_in_desc_t *id = &(isl->in_descs[j]);
      id->sig_idx = s->sig_idx;
      // A held signal of a Mode A island goes through island_sync_in_sig,
      // which packs it again once its value is clean
      if ((s->flags & RT_ISIG_STD_LOGIC9) && s->sig != NULL
          && !(s->flags & RT_ISIG_SPEC_HELD)) {
         const size_t elem_sz = s->elem_size;
         id->src    = s->sig->shared.data + (size_t)s->sig_offset * elem_sz;
         id->dst    = isl->state + s->a_off;
         id->nbytes = s->width * s->nelems * s->elem_size;
      }
      else {
         id->src    = NULL;
         id->dst    = NULL;
         id->nbytes = 0;
      }
   }
}

// RT_ISIG_SPEC_MIX: a direct target of the signal has the other layout
static void island_spec_update_mix(rt_island_t *isl)
{
   const uint32_t repr = RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      rt_island_sig_t *s = &(isl->sigs[i]);
      bool mix = (s->direct_slices != NULL);
      for (uint32_t t = 0; t < s->n_direct_targets; t++) {
         s->direct_targets[t]->flags &= ~RT_ISIG_MIX_MEMO;
         mix = mix || ((s->direct_targets[t]->flags ^ s->flags) & repr) != 0
            || (s->direct_targets[t]->flags & RT_ISIG_SPEC_HELD);
      }
      if (mix)
         s->flags |= RT_ISIG_SPEC_MIX;
      else
         s->flags &= ~RT_ISIG_SPEC_MIX;
   }
}

static void island_spec_rebuild(rt_island_t *isl)
{
   // The held signals, for island_spec_ff_unhold at every commit
   rt_island_spec_t *sp = isl->spec;
   sp->n_held_list = 0;
   bool checks = false;
   if (isl->spec_a) {
      const uint8_t *held = island_spec_held(isl);
      for (uint32_t i = 0; i < isl->nsigs; i++) {
         checks |= !!(isl->sigs[i].flags & RT_ISIG_SPEC_ROWS);
         if (!held[i])
            continue;
         if (sp->held_list == NULL)
            sp->held_list = xmalloc_array(isl->nsigs, sizeof(uint32_t));
         sp->held_list[sp->n_held_list++] = i;
      }
      checks |= sp->n_held_list > 0;
   }
   isl->spec_held = sp->n_held_list > 0;
   for (uint32_t d = 0; d < isl->ndomains; d++) {
      rt_island_domain_t *dom = &(isl->domains[d]);
      dom->spec_held_w = false;
      if (!isl->spec_held)
         continue;
      const uint8_t *held = island_spec_held(isl);
      for (uint32_t j = 0; j < dom->n_write_sigs; j++)
         dom->spec_held_w |= !!held[dom->write_sigs[j]];
   }
   island_dom_prog_stale(isl->mgr);
   if (checks != sp->checks) {
      sp->checks = checks;
      island_spec_set_handles(isl);
   }

   // A switch changes no value and the change bytes (in the leading bytes
   // both layouts share) survive it: the next comb call need not run every
   // process, which would load the held signals of a Mode A island
   const bool was_on = isl->act_on;
   const bool was_all = was_on && island_act_info(isl)->all;

   island_spec_refresh_in_descs(isl);
   island_refresh_domain_descs(isl);
   island_refresh_ext_out_descs(isl);
   island_init_feedback(isl);
   island_init_act(isl);
   if (was_on && isl->act_on)
      island_act_info(isl)->all = was_all;

   // Direct wires out of the island and into it (rebuilt in place: a
   // deopt may happen while the source island walks its descriptors)
   island_spec_update_mix(isl);
   island_refresh_direct_comb_descs(isl);
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (s->direct_srcs != NULL) {
         for (uint32_t k = 0; k < s->n_direct_srcs; k++) {
            rt_island_t *src_isl = s->direct_srcs[k].src_s->isl;
            if (src_isl == isl)
               continue;
            island_spec_update_mix(src_isl);
            island_refresh_direct_comb_descs(src_isl);
         }
         continue;
      }
      if (s->direct_src == NULL || s->direct_src->isl == isl)
         continue;
      rt_island_t *src_isl = s->direct_src->isl;
      island_spec_update_mix(src_isl);
      island_refresh_direct_comb_descs(src_isl);
   }
}

static void island_spec_pin(rt_island_t *isl, rt_island_deopt_t why);

static void island_spec_unpack_words(uint8_t *out, const uint64_t *words,
                                     uint32_t width, uint32_t nwords,
                                     uint32_t nelems, uint8_t base);

static inline uint8_t island_spec_zero(const rt_island_t *isl, uint32_t i)
{
   return (isl->spec->a_flags[i] & RT_ISIG_STD_LOGIC_ELEM) ? 2u : 0u;
}

// Promotion: signal I from the Mode B half B to the Mode A half A (zeroed),
// whose held bytes are HELD.  A value that is not all '0'/'1' keeps its
// Mode B bytes at x_off and is held, or with ROWS only its rows that are
// not clean (row clean bytes after the rows).  Returns the held rows.
static uint32_t island_spec_promote_sig(const rt_island_t *isl, uint32_t i,
                                        const uint8_t *b, uint8_t *a,
                                        uint8_t *held, bool rows, bool hold)
{
   const rt_island_spec_t *sp = isl->spec;
   const rt_island_sig_t *s = &(isl->sigs[i]);
   if (!island_spec_sig_live(s))
      return 0;
   const uint8_t *src = b + sp->b_off[i];
   uint8_t *dst = a + sp->a_off[i];
   if (!(sp->a_flags[i] & RT_ISIG_TWO_STATE)) {
      memcpy(dst, src, sp->b_bytes[i]);
      return 0;
   }

   const uint8_t zero = island_spec_zero(isl, i);
   if (!hold && island_spec_pack_elems((uint64_t *)dst, src, s->nelems,
                                       s->width, s->nwords, zero))
      return 0;

   uint8_t *x = a + sp->x_off[i];
   if (!rows || hold) {
      memset(dst, 0, island_spec_rows_bytes(s));
      memcpy(x, src, sp->b_bytes[i]);
      held[i] = 1;
      return 0;
   }

   uint8_t *rf = dst + island_spec_rows_bytes(s);
   uint32_t n = 0;
   for (uint32_t e = 0; e < s->nelems; e++) {
      const uint8_t *er = src + (size_t)e * s->width;
      uint64_t *ew = (uint64_t *)dst + (size_t)e * s->nwords;
      if (island_spec_pack_elems(ew, er, 1, s->width, s->nwords, zero))
         continue;
      memset(ew, 0, s->nwords * sizeof(uint64_t));
      memcpy(x + (size_t)e * s->width, er, s->width);
      rf[e] = 1;
      n++;
   }
   return n;
}

static void island_spec_unpack_sig_to(const rt_island_t *isl, uint32_t i,
                                      const uint8_t *a, uint8_t *dst,
                                      const uint8_t *held);

// The exact inverse of island_spec_promote_sig for the Mode A half A whose
// signals are held as in HELD (sparse RAMs: island_spec_demote)
static void island_spec_unpack_half(const rt_island_t *isl, const uint8_t *a,
                                    uint8_t *b, const uint8_t *held,
                                    const uint8_t *req)
{
   const rt_island_spec_t *sp = isl->spec;
   memcpy(b, a, sp->hdr_bytes);
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (!island_spec_sig_live(s) || (s->flags & RT_ISIG_SPARSE_RAM))
         continue;
      if (req != NULL && held[i] && req[i]) {
         // A flip-flop store waiting for its commit (island_spec_ff_unhold)
         island_spec_unpack_words(b + sp->b_off[i],
                                  (const uint64_t *)(a + sp->a_off[i]),
                                  s->width, s->nwords, s->nelems,
                                  island_spec_zero(isl, i));
         continue;
      }
      island_spec_unpack_sig_to(isl, i, a, b + sp->b_off[i], held);
   }
}

// Signal I of the Mode A state A (held as in HELD) to its Mode B bytes DST
static void island_spec_unpack_sig_to(const rt_island_t *isl, uint32_t i,
                                      const uint8_t *a, uint8_t *dst,
                                      const uint8_t *held)
{
   const rt_island_spec_t *sp = isl->spec;
   const rt_island_sig_t *s = &(isl->sigs[i]);
   if (!(sp->a_flags[i] & RT_ISIG_TWO_STATE)) {
      memcpy(dst, a + sp->a_off[i], sp->b_bytes[i]);
      return;
   }
   const uint8_t *x = a + sp->x_off[i];
   if (held[i]) {
      memcpy(dst, x, sp->b_bytes[i]);
      return;
   }
   const uint8_t zero = island_spec_zero(isl, i);
   const uint64_t *words = (const uint64_t *)(a + sp->a_off[i]);
   if (!(sp->a_flags[i] & RT_ISIG_SPEC_ROWF)) {
      island_spec_unpack_words(dst, words, s->width, s->nwords, s->nelems,
                               zero);
      return;
   }
   const uint8_t *rf = a + sp->a_off[i] + island_spec_rows_bytes(s);
   for (uint32_t e = 0; e < s->nelems; e++) {
      uint8_t *eb = dst + (size_t)e * s->width;
      if (rf[e])
         memcpy(eb, x + (size_t)e * s->width, s->width);
      else
         island_spec_unpack_words(eb, words + (size_t)e * s->nwords,
                                  s->width, s->nwords, 1, zero);
   }
}

// Pending entries of the Mode A sparse log of ISL (packed whole rows of
// packed sparse RAMs, the Mode B bytes of the others) appended to the
// Mode B log in the Mode B image B, which the next commit applies
static void island_spec_log_to_b(rt_island_t *isl, uint8_t *b)
{
   const rt_island_spec_t *sp = isl->spec;
   const rt_island_sparse_log_t *la =
      (const rt_island_sparse_log_t *)(isl->state + sp->sparse_log_off);
   rt_island_sparse_log_t *lb =
      (rt_island_sparse_log_t *)(b + sp->sparse_log_off_b);
   lb->count = 0;
   lb->data_used = 0;
   lb->pad = 0;
   lb->isl_ptr = (uint64_t)(uintptr_t)isl;
   assert(isl->n_sparse_ovf == 0);   // The Mode A variant never spills

   bool spill = false;
   for (uint32_t k = 0; k < (uint32_t)la->count; k++) {
      const uint32_t sig_idx = (uint32_t)la->entries[k].sig_and_off;
      uint32_t boff = (uint32_t)(la->entries[k].sig_and_off >> 32);
      uint32_t len = (uint32_t)la->entries[k].len_and_data;
      const uint32_t doff = (uint32_t)(la->entries[k].len_and_data >> 32);
      const rt_island_sig_t *s = &(isl->sigs[sig_idx]);
      const uint8_t *data = la->data + doff;
      uint8_t row[256];
      uint8_t *heap = NULL;
      if (sp->a_flags[sig_idx] & RT_ISIG_TWO_STATE) {
         const uint32_t rb = s->nwords * 8u;
         assert(len == rb && boff % rb == 0);
         uint8_t *out = s->width <= sizeof(row) ? row
            : (heap = xmalloc(s->width));
         island_spec_unpack_words(out, (const uint64_t *)data, s->width,
                                  s->nwords, 1, island_spec_zero(isl, sig_idx));
         boff = (boff / rb) * s->width;
         len = s->width;
         data = out;
      }
      spill |= lb->count >= RT_ISLAND_SPARSE_INLINE_CAP
         || lb->data_used + len > RT_ISLAND_SPARSE_INLINE_DATA;
      if (spill)
         rt_island_sparse_write(isl, sig_idx, boff, len, data);
      else {
         rt_island_sparse_entry_t *e = &(lb->entries[lb->count++]);
         e->sig_and_off  = (uint64_t)sig_idx | ((uint64_t)boff << 32);
         e->len_and_data = (uint64_t)len | (lb->data_used << 32);
         memcpy(lb->data + lb->data_used, data, len);
         lb->data_used += len;
      }
      free(heap);
   }
}

static void island_spec_demoted(rt_island_t *isl, rt_island_deopt_t why);
static void island_spec_sv_demote(rt_island_t *isl, rt_island_deopt_t why);

static inline bool island_spec_ev_before(const island_spec_ev_t *a,
                                         const island_spec_ev_t *b)
{
   return a->tick < b->tick
      || (a->tick == b->tick && a->isl->isl_id < b->isl->isl_id);
}

// The next check of island ISL is at TICK: the sweep at that tick looks at
// it (and only the islands due then, not every island)
static void island_spec_schedule(rt_island_t *isl, uint64_t tick)
{
   rt_island_mgr_t *mgr = isl->mgr;
   isl->spec->next_check = tick;
   const island_spec_ev_t ev = { tick, isl };
   APUSH(mgr->spec_heap, ev);
   island_spec_ev_t *h = mgr->spec_heap.items;
   uint32_t i = mgr->spec_heap.count - 1;
   while (i > 0) {
      const uint32_t parent = (i - 1) / 2;
      if (!island_spec_ev_before(&ev, &(h[parent])))
         break;
      h[i] = h[parent];
      i = parent;
   }
   h[i] = ev;
   mgr->spec_next = MIN(mgr->spec_next, h[0].tick);
}

static island_spec_ev_t island_spec_heap_pop(rt_island_mgr_t *mgr)
{
   island_spec_ev_t *h = mgr->spec_heap.items;
   const island_spec_ev_t top = h[0];
   const island_spec_ev_t last = h[--mgr->spec_heap.count];
   const uint32_t n = mgr->spec_heap.count;
   uint32_t i = 0;
   for (;;) {
      uint32_t c = 2 * i + 1;
      if (c >= n)
         break;
      if (c + 1 < n && island_spec_ev_before(&(h[c + 1]), &(h[c])))
         c++;
      if (!island_spec_ev_before(&(h[c]), &last))
         break;
      h[i] = h[c];
      i = c;
   }
   if (n > 0)
      h[i] = last;
   return top;
}

// Convert a Mode A island back to Mode B: always allowed outside a call of
// its functions, changes no value and schedules nothing
static void island_spec_demote(rt_island_t *isl, rt_island_deopt_t why)
{
   rt_island_spec_t *sp = isl->spec;
   assert(isl->spec_a);
   if (sp->sv) {
      island_spec_sv_demote(isl, why);
      return;
   }

   const uint32_t stride_a = sp->stride;
   const size_t total = isl->total_state_bytes;
   uint8_t *tmp = island_spec_scratch(total);
   memset(tmp, 0, total);
   const uint8_t *held = island_spec_held(isl);
   island_spec_unpack_half(isl, isl->state, tmp, held, NULL);
   if (isl->next_state != NULL)
      island_spec_unpack_half(isl, isl->state + stride_a, tmp + sp->stride_b,
                              held, island_spec_req(isl));
   size_t nbytes = isl->next_state != NULL
      ? 2u * (size_t)sp->stride_b : sp->stride_b;
   if (sp->sparse_log_off > 0) {
      // The Mode A halves may cover the Mode B sparse RAMs and log
      for (uint32_t i = 0; i < isl->nsigs; i++) {
         if (isl->sigs[i].flags & RT_ISIG_SPARSE_RAM)
            island_spec_unpack_sig_to(isl, i, isl->state, tmp + sp->b_off[i],
                                      held);
      }
      island_spec_log_to_b(isl, tmp);
      nbytes = sp->total_bytes_b;
   }
   island_spec_set_layout(isl, false);
   memcpy(isl->state, tmp, nbytes);

   sp->n_held = 0;
   island_spec_rebuild(isl);
   island_spec_demoted(isl, why);
}

// Statistics and back-off after island ISL went back to Mode B for WHY
static void island_spec_demoted(rt_island_t *isl, rt_island_deopt_t why)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_mgr_t *mgr = isl->mgr;

   sp->deopts[why]++;
   if (unlikely(mgr->spec_trace))
      island_spec_trace(isl, "deopt", why);
   const uint64_t ran_a = mgr->spec_tick - sp->tick_promoted;
   sp->ticks_a += ran_a;
   mgr->spec_n_a--;

   if (why == RT_ISLAND_DEOPT_STRESS || sp->force_sv) {
      island_spec_schedule(isl, mgr->spec_tick + 1);
      return;
   }
   if (why == RT_ISLAND_DEOPT_NOVAR) {
      // The function was lowered on its first call and that failed
      // (vi_lazy_build): this island stays in Mode B
      sp->pinned = true;
      sp->pin_reason = why;
      return;
   }
   if (ran_a < ISLAND_SPEC_QUICK)
      sp->n_quick++;
   else {
      sp->n_quick = 0;
      sp->cost_pinned = false;
   }
   if (why == RT_ISLAND_DEOPT_UNCLEAN || why == RT_ISLAND_DEOPT_ROW) {
      // A held value was read: try again once Mode B may have made it
      // clean, backing off but never pinning (it may become clean later)
      if (sp->pinned)
         return;
      sp->n_unclean++;
      if (sp->n_quick >= ISLAND_SPEC_COST_PIN) {
         if (!sp->cost_pinned)
            sp->cost_pins++;
         sp->cost_pinned = true;
         island_spec_schedule(isl, mgr->spec_tick + ISLAND_SPEC_COST_RETRY);
      }
      else
         island_spec_schedule(isl, mgr->spec_tick
                              + (UINT64_C(16) << MIN(sp->n_unclean, 12u)));
      sp->check_ival = 16;
      return;
   }
   sp->n_deopt++;
   if (why == RT_ISLAND_DEOPT_REPORT)
      sp->n_report++;
   if (sp->n_deopt >= ISLAND_SPEC_PIN_DEOPTS
       || sp->n_report >= ISLAND_SPEC_PIN_REPORTS)
      island_spec_pin(isl, why);
   else {
      island_spec_schedule(isl, mgr->spec_tick
                           + (UINT64_C(16) << MIN(sp->n_deopt, 12u)));
      sp->check_ival = 16;
   }
}

// Signal I of Mode A island ISL takes a value that is not all '0'/'1':
// keep it as Mode B bytes from now on (both halves), CUR (when not NULL)
// being its new value in the first half.  False when it cannot be held.
static bool island_spec_hold(rt_island_t *isl, uint32_t i, const uint8_t *cur)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_sig_t *s = &(isl->sigs[i]);
   assert(isl->spec_a);
   if (!(s->flags & RT_ISIG_TWO_STATE)
       || (s->flags & (RT_ISIG_SPEC_ROWS | RT_ISIG_SPARSE_RAM))
       || s->elem_size != 1)
      return false;

   const uint8_t zero = island_spec_zero(isl, i);
   uint8_t *x = isl->state + sp->x_off[i];
   if (cur != NULL)
      memcpy(x, cur, sp->b_bytes[i]);
   else
      island_spec_unpack_words(x, (const uint64_t *)(isl->state + s->a_off),
                               s->width, s->nwords, s->nelems, zero);
   if (isl->next_state != NULL)
      island_spec_unpack_words(isl->next_state + sp->x_off[i],
                               (const uint64_t *)(isl->next_state + s->a_off),
                               s->width, s->nwords, s->nelems, zero);
   if (s->flags & RT_ISIG_SPEC_ROWF) {
      // Row clean bytes are all clear (no RT_ISIG_SPEC_ROWS)
      memset(isl->state + s->a_off + island_spec_rows_bytes(s), 0,
             RT_ISLAND_SPEC_ROWF_BYTES(s->nelems));
   }

   island_spec_held(isl)[i] = 1;
   sp->n_held++;
   sp->holds++;
   island_spec_set_sig_layout(isl, i, true);
   island_spec_rebuild(isl);
   return true;
}

// Held signal I of Mode A island ISL is all '0'/'1' again (its first half;
// WORDS when not NULL is the packed new value): pack it.  False when the
// second half of a flip-flop written signal is not clean.
static bool island_spec_unhold(rt_island_t *isl, uint32_t i,
                               const uint64_t *words)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_sig_t *s = &(isl->sigs[i]);
   assert(isl->spec_a && (s->flags & RT_ISIG_SPEC_HELD));

   const uint8_t zero = island_spec_zero(isl, i);
   const size_t nw = (size_t)s->nwords * s->nelems;
   uint64_t *dst = (uint64_t *)(isl->state + sp->a_off[i]);
   uint64_t *dst2 = isl->next_state != NULL
      ? (uint64_t *)(isl->next_state + sp->a_off[i]) : NULL;
   if (dst2 != NULL && (s->flags & RT_ISIG_FF_WRITTEN)) {
      uint64_t small[4];
      uint64_t *tmp = nw <= 4 ? small : xmalloc_array(nw, sizeof(uint64_t));
      const bool ok = island_spec_pack_elems(tmp, isl->next_state + s->a_off,
                                             s->nelems, s->width, s->nwords,
                                             zero);
      if (ok)
         memcpy(dst2, tmp, nw * sizeof(uint64_t));
      if (tmp != small)
         free(tmp);
      if (!ok)
         return false;
      dst2 = NULL;
   }

   if (words != NULL)
      memcpy(dst, words, nw * sizeof(uint64_t));
   else if (!island_spec_pack_elems(dst, isl->state + s->a_off, s->nelems,
                                    s->width, s->nwords, zero))
      fatal_trace("held signal is not clean");
   if (dst2 != NULL)
      memcpy(dst2, dst, nw * sizeof(uint64_t));

   island_spec_held(isl)[i] = 0;
   assert(sp->n_held > 0);
   sp->n_held--;
   sp->unholds++;
   island_spec_set_sig_layout(isl, i, true);
   island_spec_rebuild(isl);
   return true;
}

static void island_spec_pin(rt_island_t *isl, rt_island_deopt_t why)
{
   rt_island_spec_t *sp = isl->spec;
   if (sp == NULL || sp->pinned)
      return;
   if (isl->spec_a) {
      sp->pinned = true;   // No back-off scheduling in island_spec_demote
      island_spec_demote(isl, why);
   }
   else if (why >= RT_ISLAND_DEOPT_PUT)
      sp->deopts[why]++;
   sp->pinned = true;
   sp->pin_reason = why;
}

static void island_spec_pin_sig(rt_island_mgr_t *mgr, rt_signal_t *sig,
                                rt_island_deopt_t why)
{
   if (mgr->sig_map == NULL)
      return;
   for (rt_island_sig_t *s = hash_get(mgr->sig_map, sig); s != NULL;
        s = s->next_owner)
      island_spec_pin(s->isl, why);
}

// A deposit, VPI value write or force (IS_FORCE) of SIG is about to change
// the state of its islands.  A VHDL island and a forced one stay in Mode B.
// A deposit only changes the value of an SV island signal: one the island
// writes goes back to Mode B (with back-off), and the write itself makes a
// "$a" island run "$ah" if the value is not all 0/1 (island_write_bits_slice
// and island_sync_in_sig), as for an input.
static void island_spec_put_sig(rt_island_mgr_t *mgr, rt_signal_t *sig,
                                bool is_force)
{
   if (mgr->sig_map == NULL)
      return;
   for (rt_island_sig_t *s = hash_get(mgr->sig_map, sig); s != NULL;
        s = s->next_owner) {
      rt_island_t *isl = s->isl;
      if (isl->spec == NULL)
         continue;
      else if (!isl->spec->sv || is_force)
         island_spec_pin(isl, RT_ISLAND_DEOPT_PUT);
      else if (isl->spec_a
               && (s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN)))
         island_spec_demote(isl, RT_ISLAND_DEOPT_PUT);
   }
}

// Commit of domain DOM of a Mode A island with held signals: a held signal
// the flip-flop function stored a whole value into (its request byte is
// set, RT_ISLAND_SPEC_REQ_OFF) is packed again, its current words set to
// differ from the next ones in every bit so the commit takes the new value
// and notifies its readers as for any change
__attribute__((noinline))
static uint64_t island_spec_ff_unhold(rt_island_domain_t *dom)
{
   rt_island_t *isl = dom->isl;
   rt_island_spec_t *sp = isl->spec;
   uint8_t *req = island_spec_req(isl);
   uint8_t *held = island_spec_held(isl);
   uint64_t unheld_mask = 0;
   bool any = false;
   // Only this domain's stores (another domain commits its own)
   for (uint32_t k = 0; k < dom->n_write_sigs; k++) {
      const uint32_t i = dom->write_sigs[k];
      if (!req[i] || !held[i])
         continue;
      req[i] = 0;
      const rt_island_sig_t *s = &(isl->sigs[i]);
      uint64_t *cur = (uint64_t *)(isl->state + sp->a_off[i]);
      const uint64_t *nxt = (const uint64_t *)(isl->next_state + sp->a_off[i]);
      for (uint32_t w = 0; w < s->nwords * s->nelems; w++)
         cur[w] = ~nxt[w];
      held[i] = 0;
      assert(sp->n_held > 0);
      sp->n_held--;
      sp->unholds++;
      island_spec_set_sig_layout(isl, i, true);
      unheld_mask |= UINT64_C(1) << (k < 62u ? k : 62u);
      any = true;
   }
   if (any)
      island_spec_rebuild(isl);
   return unheld_mask;
}

// No flip-flop commit of island ISL is pending and nothing forces it: its
// functions can be switched
static bool island_spec_safe(const rt_island_t *isl)
{
   bool safe = !isl->has_forces && isl->pending_vhdl_ff == 0;
   for (uint32_t d = 0; d < isl->ndomains && safe; d++) {
      const rt_island_domain_t *dom = &(isl->domains[d]);
      safe = dom->ff_dirty_mask == 0 && !dom->in_commit_q
         && (dom->super_dom == NULL || !dom->super_dom->in_commit_q);
   }
   if (safe && isl->spec->sparse_log_off > 0) {
      const rt_island_sparse_log_t *lb =
         (const rt_island_sparse_log_t *)(isl->state + isl->sparse_log_off);
      safe = lb->count == 0 && isl->n_sparse_ovf == 0;
   }
   return safe;
}

static bool island_spec_sv_try_promote(rt_island_t *isl);
static void island_spec_sv_recheck(rt_island_t *isl);

static bool island_spec_try_promote(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_mgr_t *mgr = isl->mgr;

   mgr->spec_tries++;
   if (!island_spec_safe(isl)) {
      mgr->spec_unsafe++;
      island_spec_schedule(isl, mgr->spec_tick + 1);
      return false;
   }
   if (sp->sv)
      return island_spec_sv_try_promote(isl);

   // Every signal whose value is not all '0'/'1' is held (or, for an
   // internal 2D signal, its rows that are not): the Mode A functions
   // deopt when they load or store one, so Mode B computes with it
   const size_t total = isl->total_state_bytes;
   uint8_t *tmp = island_spec_scratch(total);
   memset(tmp, 0, total);
   memcpy(tmp, isl->state, sp->hdr_bytes);
   uint8_t *held = tmp + RT_ISLAND_SPEC_HELD_OFF(sp->hdr_bytes);
   uint32_t n_rows = 0, n_held = 0;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      n_rows += island_spec_promote_sig(isl, i, isl->state, tmp, held,
                                        island_spec_rows_ok(isl, i), false);
      n_held += held[i];
   }

   if (n_held == 0 && n_rows == 0)
      sp->unclean_since = 0;
   else if (island_spec_stress_n() == 0) {
      const uint64_t tick = mgr->spec_tick, wait = island_spec_hold_wait();
      if (sp->unclean_since == 0)
         sp->unclean_since = tick + 1;
      const uint64_t waited = tick + 1 - sp->unclean_since;
      if (waited < wait) {
         // Check again soon: the values may become clean
         sp->hold_waits++;
         sp->check_ival = MIN(MAX(sp->check_ival, 16u) * 2u, wait);
         island_spec_schedule(isl, tick + MIN(sp->check_ival, wait - waited));
         return false;
      }
   }

   size_t nbytes = sp->stride;
   if (isl->next_state != NULL) {
      memcpy(tmp + sp->stride, tmp, sp->stride);
      nbytes += sp->stride;
   }
   if (sp->sparse_log_off > 0) {
      rt_island_sparse_log_t *la =
         (rt_island_sparse_log_t *)(tmp + sp->sparse_log_off);
      la->isl_ptr = (uint64_t)(uintptr_t)isl;
      nbytes = sp->total_bytes;
   }
   memcpy(isl->state, tmp, nbytes);
   island_spec_set_layout(isl, true);
   sp->promotions++;
   if (unlikely(mgr->spec_trace))
      island_spec_trace(isl, "promote", n_held | (n_rows << 16));
   sp->tick_promoted = mgr->spec_tick;
   sp->n_held = n_held;
   sp->n_held_rows = n_rows;
   mgr->spec_n_a++;
   island_spec_rebuild(isl);
   return true;
}

// NVC_ISLAND_SPEC_STRESS: every island at every tick
static void island_spec_stress_sweep(rt_island_mgr_t *mgr, uint32_t stress)
{
   const uint64_t tick = mgr->spec_tick;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      rt_island_spec_t *sp = isl->spec;
      if (sp == NULL || sp->pinned || sp->force_a)
         continue;
      mgr->spec_visits++;
      if (isl->spec_a) {
         if (tick % stress == 0)
            island_spec_demote(isl, RT_ISLAND_DEOPT_STRESS);
         else {
            if (sp->sv && sp->checks && tick >= sp->next_check)
               island_spec_sv_recheck(isl);
            continue;
         }
      }
      if (tick >= sp->next_check)
         island_spec_try_promote(isl);
   }
   mgr->spec_heap.count = 0;
   mgr->spec_next = tick + 1;
}

// The islands whose check is due: promotion of a Mode B island, "$ah" to
// "$a" of an SV island holding values
static void island_spec_sweep(rt_island_mgr_t *mgr)
{
   const uint64_t tick = mgr->spec_tick;
   mgr->spec_sweeps++;
   const uint32_t stress = island_spec_stress_n();
   if (stress > 0) {
      island_spec_stress_sweep(mgr, stress);
      return;
   }
   mgr->spec_next = UINT64_MAX;
   while (mgr->spec_heap.count > 0 && mgr->spec_heap.items[0].tick <= tick) {
      const island_spec_ev_t ev = island_spec_heap_pop(mgr);
      rt_island_t *isl = ev.isl;
      rt_island_spec_t *sp = isl->spec;
      if (sp->pinned || sp->force_a || ev.tick != sp->next_check)
         continue;   // Stale entry
      mgr->spec_visits++;
      if (!isl->spec_a)
         island_spec_try_promote(isl);
      else if (sp->sv && sp->checks)
         island_spec_sv_recheck(isl);
   }
   if (mgr->spec_heap.count > 0)
      mgr->spec_next = MIN(mgr->spec_next, mgr->spec_heap.items[0].tick);
}

static void island_spec_tick(rt_island_mgr_t *mgr)
{
   const uint64_t tick = ++mgr->spec_tick;
   if ((tick & (tick - 1)) == 0 && mgr->n_spec_timeline < ISLAND_SPEC_TIMELINE) {
      uint32_t n_held = 0;
      for (unsigned i = 0; i < mgr->islands.count; i++) {
         const rt_island_t *isl = mgr->islands.items[i];
         n_held += isl->spec_a && (isl->spec->n_held > 0
                                   || isl->spec->n_held_rows > 0);
      }
      mgr->spec_held_timeline[mgr->n_spec_timeline] = n_held;
      mgr->spec_timeline[mgr->n_spec_timeline++] = mgr->spec_n_a;
   }
   if (tick >= mgr->spec_next)
      island_spec_sweep(mgr);
}

static inline bool island_spec_bytes_clean(const uint8_t *p, size_t n,
                                           uint8_t zero)
{
   const uint64_t want = UINT64_C(0x0101010101010101) * zero;
   const uint64_t mask = UINT64_C(0xfefefefefefefefe);
   size_t i = 0;
   for (; i + 8u <= n; i += 8u) {
      uint64_t w;
      memcpy(&w, p + i, 8);
      if ((w & mask) != want)
         return false;
   }
   for (; i < n; i++) {
      if ((p[i] & 0xfeu) != zero)
         return false;
   }
   return true;
}

// The kernel value of input S of a Mode A island is all '0'/'1'
static bool island_spec_in_clean(const rt_island_sig_t *s)
{
   const rt_signal_t *sig = s->sig;
   if (sig->shared.flags & SIG_F_PACKED) {
      if (!(sig->shared.flags & SIG_F_PACKED4))
         return true;
      const uint32_t nw = (sig->bit_width + 63u) / 64u;
      const uint64_t *b = (const uint64_t *)sig->shared.data + nw;
      for (uint32_t w = 0; w < nw; w++) {
         if (b[w] != 0)
            return false;   // Any X/Z of the signal: exact, if coarse
      }
      return true;
   }
   const uint8_t zero = island_sig_is_std(sig, s->flags) ? 2u : 0u;
   return island_spec_bytes_clean(sig->shared.data + s->sig_offset,
                                  (size_t)s->width * s->nelems, zero);
}

static void island_spec_unpack_words(uint8_t *out, const uint64_t *words,
                                     uint32_t width, uint32_t nwords,
                                     uint32_t nelems, uint8_t base)
{
   for (uint32_t e = 0; e < nelems; e++) {
      const uint64_t *ew = words + (size_t)e * nwords;
      uint8_t *eb = out + (size_t)e * width;
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      island_unpack_elem_2s(eb, ew, width, UINT64_C(0x0101010101010101) * base);
#else
      for (uint32_t k = 0; k < width; k++) {
         const uint32_t lsb = width - 1u - k;
         eb[k] = base + (uint8_t)((ew[lsb / 64u] >> (lsb & 63u)) & 1u);
      }
#endif
   }
}

// A direct wire between a Mode A and a Mode B island, or into a held signal
// of a Mode A island (VHDL signals only: one byte per element or packed
// two-state words)
__attribute__((noinline))
static bool island_spec_copy_mixed(const rt_island_sig_t *src_s,
                                   rt_island_sig_t *dst_s)
{
   const uint32_t repr = RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9;
   const rt_island_t *src_isl = src_s->isl;
   rt_island_t *dst_isl = dst_s->isl;
   island_snapshot_shadows(dst_isl);
   const uint32_t width = src_s->width, nelems = src_s->nelems;
   const uint32_t nwords = src_s->nwords;
   const size_t total = (size_t)width * nelems;
   const uint8_t base =
      ((src_s->flags | dst_s->flags) & RT_ISIG_STD_LOGIC_ELEM) ? 2u : 0u;
   const uint32_t dst_idx = (uint32_t)(dst_s - dst_isl->sigs);

   if (((src_s->flags ^ dst_s->flags) & repr) == 0) {
      if (!(dst_s->flags & RT_ISIG_SPEC_HELD))
         return island_copy_direct_sig_same(src_s, dst_s);
      // Bytes into a held signal: pack it once the value is clean
      if (!island_copy_direct_sig_same(src_s, dst_s))
         return false;
      if (island_spec_bytes_clean(dst_isl->state + dst_s->a_off, total, base))
         island_spec_unhold(dst_isl, dst_idx, NULL);
      return true;
   }

   assert(src_s->elem_size == 1 && dst_s->elem_size == 1);

   if (src_s->flags & RT_ISIG_TWO_STATE) {
      const uint64_t *sw = (const uint64_t *)(src_isl->state + src_s->a_off);
      if ((dst_s->flags & RT_ISIG_SPEC_HELD)
          && island_spec_unhold(dst_isl, dst_idx, sw)) {
         island_act_mark_sig(dst_isl, dst_s);
         return true;   // Was not all '0'/'1'
      }
      // A one-word value unchanged since the last copy: the target bytes,
      // written only by this wire, still hold it (island_spec_update_mix
      // drops the memo on every layout change at either end)
      const bool one = nwords * nelems == 1;
      if (one && (dst_s->flags & RT_ISIG_MIX_MEMO) && dst_s->mix_memo == sw[0])
         return false;
      uint8_t small[72];
      uint8_t *tmp = total + 8u <= sizeof(small) ? small
         : island_spec_scratch(total + 8u);
      island_spec_unpack_words(tmp, sw, width, nwords, nelems, base);
      const bool changed =
         island_commit_bytes(dst_isl->state + dst_s->a_off, tmp, total);
      if (one) {
         dst_s->mix_memo = sw[0];
         dst_s->flags |= RT_ISIG_MIX_MEMO;
      }
      if (!changed)
         return false;
      island_act_mark_sig(dst_isl, dst_s);
      return true;
   }

   // Mode B bytes into a Mode A target: most source values are unchanged
   // since the last call, and the bytes then need not be packed again (the
   // target words, written only by this wire, still hold them; the memo
   // is dropped on every layout change at either end, see
   // island_spec_update_mix)
   const uint8_t *src = src_isl->state + src_s->a_off;
   const bool memo = !(dst_s->flags & RT_ISIG_SPEC_HELD);
   uint64_t raw = 0;
   if (memo && total <= 8) {
      if (total == 8)
         memcpy(&raw, src, 8);
      else if (total == 1)
         raw = src[0];
      else
         memcpy(&raw, src, total);
      if ((dst_s->flags & RT_ISIG_MIX_MEMO) && dst_s->mix_memo == raw)
         return false;
   }
   else if (memo && (dst_s->flags & RT_ISIG_MIX_MEMO)
            && memcmp(dst_s->mix_shadow, src, total) == 0)
      return false;

   const size_t nw = (size_t)nwords * nelems;
   uint64_t small[4];
   uint64_t *tmp = nw <= 4 ? small
      : (uint64_t *)island_spec_scratch(nw * sizeof(uint64_t));
   if (!island_spec_pack_elems(tmp, src, nelems, width, nwords, base)) {
      if (!island_spec_hold(dst_isl, dst_idx, src)) {
         island_spec_demote(dst_isl, RT_ISLAND_DEOPT_INPUT);
         return island_copy_direct_sig_same(src_s, dst_s);
      }
      island_act_mark_sig(dst_isl, dst_s);
      return true;   // Was all '0'/'1'
   }
   if (memo) {
      if (total <= 8)
         dst_s->mix_memo = raw;
      else {
         if (dst_s->mix_shadow == NULL)
            dst_s->mix_shadow = xmalloc(total);
         memcpy(dst_s->mix_shadow, src, total);
      }
      dst_s->flags |= RT_ISIG_MIX_MEMO;
   }
   uint64_t *dst = (uint64_t *)(dst_isl->state + dst_s->a_off);
   if (nw == 1) {
      if (dst[0] == tmp[0])
         return false;
      dst[0] = tmp[0];
   }
   else if (memcmp(dst, tmp, nw * sizeof(uint64_t)) == 0)
      return false;
   else
      memcpy(dst, tmp, nw * sizeof(uint64_t));
   island_act_mark_sig(dst_isl, dst_s);
   return true;
}

__attribute__((noinline))
static bool island_spec_copy_mixed_slice(const rt_island_sig_t *src_s,
                                         rt_island_sig_t *dst_s,
                                         const rt_island_direct_slice_t *sl)
{
   const uint32_t repr = RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9;
   const rt_island_t *src_isl = src_s->isl;
   rt_island_t *dst_isl = dst_s->isl;
   island_snapshot_shadows(dst_isl);
   assert(src_s->nelems == 1 && dst_s->nelems == 1);
   assert(src_s->elem_size == 1 && dst_s->elem_size == 1);

   const uint32_t src_w = src_s->width;
   const uint32_t dst_w = dst_s->width;
   const uint32_t len = sl->len;
   const uint8_t base =
      ((src_s->flags | dst_s->flags) & RT_ISIG_STD_LOGIC_ELEM) ? 2u : 0u;
   const uint32_t dst_idx = (uint32_t)(dst_s - dst_isl->sigs);

   if (((src_s->flags ^ dst_s->flags) & repr) == 0) {
      if (src_s->flags & RT_ISIG_STD_LOGIC9) {
         if (!island_commit_bytes(dst_isl->state + dst_s->a_off + sl->dst_off,
                                  src_isl->state + src_s->a_off + sl->src_off,
                                  len))
            return false;
         if ((dst_s->flags & RT_ISIG_SPEC_HELD)
             && island_spec_bytes_clean(dst_isl->state + dst_s->a_off,
                                        dst_w, base))
            island_spec_unhold(dst_isl, dst_idx, NULL);
         island_act_mark_sig(dst_isl, dst_s);
         return true;
      }
      if (likely(src_s->nwords == 1 && dst_s->nwords == 1))
         return island_copy_direct_slice_two_state_1w(src_s, dst_s, sl);
      return island_copy_direct_slice_two_state_nw(src_s, dst_s, sl);
   }

   // Mode A -> Mode B slice
   if (src_s->flags & RT_ISIG_TWO_STATE) {
      const uint64_t *sa = (const uint64_t *)(src_isl->state + src_s->a_off);
      uint8_t *dst = dst_isl->state + dst_s->a_off + sl->dst_off;
      bool changed = false;
      for (uint32_t k = 0; k < len; k++) {
         const uint32_t sbit = src_w - 1u - (sl->src_off + k);
         const uint8_t v = (uint8_t)(base + ((sa[sbit >> 6] >> (sbit & 63u)) & 1u));
         if (dst[k] != v) {
            dst[k] = v;
            changed = true;
         }
      }
      if (!changed)
         return false;
      if ((dst_s->flags & RT_ISIG_SPEC_HELD)
          && island_spec_bytes_clean(dst_isl->state + dst_s->a_off,
                                     dst_w, base))
         island_spec_unhold(dst_isl, dst_idx, NULL);
      island_act_mark_sig(dst_isl, dst_s);
      return true;
   }

   // Mode B -> Mode A slice
   const uint8_t *src = src_isl->state + src_s->a_off + sl->src_off;
   if (dst_s->flags & RT_ISIG_SPEC_HELD) {
      uint8_t *dst = dst_isl->state + dst_s->a_off + sl->dst_off;
      if (!island_commit_bytes(dst, src, len))
         return false;
      if (island_spec_bytes_clean(dst_isl->state + dst_s->a_off, dst_w, base))
         island_spec_unhold(dst_isl, dst_idx, NULL);
      island_act_mark_sig(dst_isl, dst_s);
      return true;
   }

   for (uint32_t k = 0; k < len; k++) {
      const uint8_t v = src[k];
      if (v != base && v != base + 1u) {
         island_spec_demote(dst_isl, RT_ISLAND_DEOPT_INPUT);
         if (!island_commit_bytes(dst_isl->state + dst_s->a_off + sl->dst_off,
                                  src, len))
            return false;
         island_act_mark_sig(dst_isl, dst_s);
         return true;
      }
   }

   uint64_t *da = (uint64_t *)(dst_isl->state + dst_s->a_off);
   bool changed = false;
   if (likely(dst_s->nwords == 1)) {
      uint64_t bits = 0;
      for (uint32_t k = 0; k < len; k++)
         bits = (bits << 1) | (uint64_t)(src[k] - base);
      const uint64_t mask = (len == 64u)
         ? ~UINT64_C(0) : ((UINT64_C(1) << len) - 1u);
      const uint32_t d_sh = dst_w - sl->dst_off - len;
      const uint64_t old = *da;
      const uint64_t nw  = (old & ~(mask << d_sh)) | (bits << d_sh);
      if (nw != old) {
         *da = nw;
         changed = true;
      }
   }
   else {
      for (uint32_t k = 0; k < len; k++) {
         const uint32_t dbit = dst_w - 1u - (sl->dst_off + k);
         const uint64_t dm = UINT64_C(1) << (dbit & 63u);
         uint64_t *dw = &(da[dbit >> 6]);
         const uint64_t nw = (*dw & ~dm) | ((src[k] - base) ? dm : 0);
         if (nw != *dw) {
            *dw = nw;
            changed = true;
         }
      }
   }
   if (changed)
      island_act_mark_sig(dst_isl, dst_s);
   return changed;
}

////////////////////////////////////////////////////////////////////////////////
// Speculative variants of SystemVerilog islands
//
// An SV island elaborated with NVC_ISLAND_SPEC=1 can carry two two-state
// variants of its functions (vlog_island_read in vlog-lower.c) that use the
// four-state layout of its state: "$a" loads the value bits of a four-state
// signal and takes its unknown bits as zero, "$ah" also checks that they are
// zero and returns RT_ISLAND_DEOPT_UNCLEAN when one is not.  Both compute
// every other value with the four-state operations and store both planes,
// and "$a" returns RT_ISLAND_DEOPT_XSTORE instead of storing a value that is
// not all 0/1.  A switch therefore converts nothing and changes no value:
// the island runs "$a" while the unknown bits of every live four-state
// signal in its state are zero (RT_ISLAND_SPEC_SV_A), "$ah" while some may
// not be, and its four-state functions otherwise.  A value with an unknown
// bit that enters a "$a" island (input sync, direct wire) makes it run
// "$ah", and a sweep switches it back once its state is all 0/1 again.
// Forces, deposits and releases pin the island as for VHDL.  A call that
// returns a deopt code is undone and made again with the four-state
// function in the same delta: a comb call gets back the values of the
// signals it may read after writing them (RT_ISIG_SPEC_FB, kept before
// each call), a flip-flop call loses its next-state writes and logs.

// The unknown bits of signal S in the state half BASE are all zero
static inline bool island_spec_sv_sig_clean(const rt_island_sig_t *s,
                                            const uint8_t *base)
{
   if (s->flags & RT_ISIG_TWO_STATE)
      return true;
   const uint64_t *b = (const uint64_t *)(base + s->b_off);
   const size_t n = (size_t)s->nwords * s->nelems;
   uint64_t any = 0;
   for (size_t i = 0; i < n; i++)
      any |= b[i];
   return any == 0;
}

// Words [FROM, TO) of the unknown plane of signal S hold an unknown bit:
// the index of the first such word, or TO
static size_t island_spec_sv_find_x(const rt_island_t *isl,
                                    const rt_island_sig_t *s,
                                    size_t from, size_t to)
{
   const uint64_t *b = (const uint64_t *)(isl->state + s->b_off);
   for (size_t w = from; w < to; w++) {
      if (b[w] != 0)
         return w;
   }
   return to;
}

// Some live four-state signal of SV island ISL has an unknown bit.  The
// search starts at the word where the last one was found: a value that is
// not '0'/'1' (an uninitialised memory row, a floating bus) mostly stays,
// and a big memory is then not scanned again at every check.
static bool island_spec_sv_unclean(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   const uint32_t n = isl->nsigs;
   if (n == 0)
      return false;
   for (uint32_t k = 0; k <= n; k++) {
      // The hinted signal from the hinted word, every other signal, then
      // the words of the hinted signal before the hinted word
      const uint32_t i = (sp->x_hint_sig + k) % n;
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (!island_spec_sig_live(s) || (s->flags & RT_ISIG_TWO_STATE))
         continue;
      const size_t nw = (size_t)s->nwords * s->nelems;
      const size_t hint = MIN(sp->x_hint_word, nw);
      const size_t from = k == 0 ? hint : 0;
      const size_t to = k == n ? hint : nw;
      const size_t w = island_spec_sv_find_x(isl, s, from, to);
      if (w < to) {
         sp->x_hint_sig = i;
         sp->x_hint_word = w;
         return true;
      }
   }
   return false;
}

static void island_spec_sv_set_mode(rt_island_t *isl, bool checks)
{
   rt_island_spec_t *sp = isl->spec;
   sp->checks = checks;
   isl->spec_sv = RT_ISLAND_SPEC_SV_ON | (checks ? 0 : RT_ISLAND_SPEC_SV_A)
      | (sp->n_fb_sigs > 0 ? RT_ISLAND_SPEC_SV_FB : 0);
   island_spec_set_handles(isl);
}

static bool island_spec_sv_try_promote(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_mgr_t *mgr = isl->mgr;

   const uint32_t n_unclean = island_spec_sv_unclean(isl);   // 0 or 1
   if (n_unclean == 0)
      sp->unclean_since = 0;
   else if (!sp->force_sv && island_spec_stress_n() == 0) {
      // As island_spec_try_promote: values not 0/1 just after time zero
      // mostly clear when reset ends
      const uint64_t tick = mgr->spec_tick, wait = island_spec_hold_wait();
      if (sp->unclean_since == 0)
         sp->unclean_since = tick + 1;
      const uint64_t waited = tick + 1 - sp->unclean_since;
      if (waited < wait) {
         sp->hold_waits++;
         sp->check_ival = MIN(MAX(sp->check_ival, 16u) * 2u, wait);
         island_spec_schedule(isl, tick + MIN(sp->check_ival, wait - waited));
         return false;
      }
   }

   isl->spec_a = true;
   island_spec_sv_set_mode(isl, n_unclean > 0);
   sp->promotions++;
   if (unlikely(mgr->spec_trace))
      island_spec_trace(isl, "promote", n_unclean);
   sp->tick_promoted = mgr->spec_tick;
   sp->n_held = n_unclean;
   sp->holds += n_unclean;
   sp->check_ival = 16;
   if (n_unclean > 0)
      island_spec_schedule(isl, mgr->spec_tick + sp->check_ival);
   mgr->spec_n_a++;
   return true;
}

// A "$ah" island at a sweep: "$a" when its state is all 0/1
static void island_spec_sv_recheck(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_mgr_t *mgr = isl->mgr;
   assert(isl->spec_a && sp->checks);

   if (island_spec_safe(isl) && !island_spec_sv_unclean(isl)) {
      island_spec_sv_set_mode(isl, false);
      sp->sv_unchecked++;
      sp->n_held = 0;
      sp->check_ival = 16;
      sp->tick_unchecked = mgr->spec_tick;
      return;
   }
   sp->check_ival = MIN(MAX(sp->check_ival, 16u) * 2u, ISLAND_SPEC_MAX_IVAL);
   island_spec_schedule(isl, mgr->spec_tick + sp->check_ival);
}

static void island_spec_sv_demote(rt_island_t *isl, rt_island_deopt_t why)
{
   rt_island_spec_t *sp = isl->spec;
   isl->spec_a = false;
   isl->spec_sv = 0;
   sp->checks = false;
   sp->n_held = 0;
   island_spec_set_handles(isl);
   island_spec_demoted(isl, why);
}

// A value with an unknown bit entered "$a" island ISL: run "$ah"
__attribute__((noinline))
static void island_spec_sv_unclean_in(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   rt_island_mgr_t *mgr = isl->mgr;
   assert(isl->spec_a && sp->sv && !sp->checks);
   island_spec_sv_set_mode(isl, true);
   sp->sv_checked++;
   // Values with unknown bits that keep arriving (a bus that is x while
   // idle) would switch the island back and forth at every recheck: when
   // it ran "$a" only briefly, it stays in "$ah" twice as long as the last
   // time before the next recheck
   const uint64_t ran = mgr->spec_tick - sp->tick_unchecked;
   if (ran < 2u * (uint64_t)sp->sv_ah_ival)
      sp->sv_ah_ival = MIN(MAX(sp->sv_ah_ival, 16u) * 2u, ISLAND_SPEC_MAX_IVAL);
   else
      sp->sv_ah_ival = 16;
   sp->check_ival = sp->sv_ah_ival;
   island_spec_schedule(isl, mgr->spec_tick + sp->check_ival);
}

static inline void island_spec_sv_check_in(rt_island_t *isl,
                                           const rt_island_sig_t *s)
{
   if (unlikely(isl->spec_sv & RT_ISLAND_SPEC_SV_A)
       && !island_spec_sv_sig_clean(s, isl->state))
      island_spec_sv_unclean_in(isl);
}

// Before a call of a comb variant of ISL (RT_ISLAND_SPEC_SV_FB): the words
// of the RT_ISIG_SPEC_FB signals
static void island_spec_sv_save(rt_island_t *isl)
{
   const rt_island_spec_t *sp = isl->spec;
   uint64_t *buf = (uint64_t *)sp->fb_buf;
   for (uint32_t k = 0; k < sp->n_fb_sigs; k++)
      buf[k] = unaligned_load(isl->state + sp->fb_sigs[k], uint64_t);
}

static void island_spec_sv_restore(rt_island_t *isl)
{
   const rt_island_spec_t *sp = isl->spec;
   const uint64_t *buf = (const uint64_t *)sp->fb_buf;
   for (uint32_t k = 0; k < sp->n_fb_sigs; k++)
      memcpy(isl->state + sp->fb_sigs[k], &(buf[k]), sizeof(uint64_t));
}

static inline uint64_t *island_glitch_log(rt_island_t *isl,
                                          const rt_island_sig_t *s);

// The elements of memory S in its write log get back their value in the
// current state
static void island_spec_sv_undo_touched(rt_island_t *isl,
                                        const rt_island_sig_t *s,
                                        const uint64_t *log)
{
   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   for (uint64_t k = 0; k < log[0]; k++) {
      const uint64_t e = log[1 + k];
      if (e >= s->nelems)
         continue;
      const size_t off = (size_t)e * nwords * 8u;
      memcpy(isl->next_state + s->a_off + off, isl->state + s->a_off + off,
             nwords * 8u);
      if (!two_state)
         memcpy(isl->next_state + s->b_off + off,
                isl->state + s->b_off + off, nwords * 8u);
   }
}

// A flip-flop variant of DOM returned a deopt code: drop what it wrote
// into the next state (outside a call the next state of the signals a
// domain writes equals the state and their logs are empty)
static void island_spec_sv_ff_undo(rt_island_domain_t *dom)
{
   rt_island_t *isl = dom->isl;
   for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
      const rt_island_sig_t *s = &(isl->sigs[dom->write_sigs[j]]);
      if (s->flags & RT_ISIG_TOUCH_LOG) {
         // Only the logged elements of a memory can differ (a store that
         // is not logged overflows the log)
         uint64_t *log = island_touch_log(isl, s);
         if (log[0] <= RT_ISLAND_TOUCH_CAP)
            island_spec_sv_undo_touched(isl, s, log);
         else
            island_copy_sig_buf(isl->next_state, isl->state, s);
         log[0] = 0;
      }
      else
         island_copy_sig_buf(isl->next_state, isl->state, s);
      if (s->flags & RT_ISIG_GLITCH_LOG)
         *island_glitch_log(isl, s) = 0;
   }
   if (dom->n_report_hit_words > 0 && isl->next_state != NULL)
      memset(isl->next_state + dom->report_hit_off, 0,
             dom->n_report_hit_words * 8u);
}

static void island_spec_sv_rt_setup(rt_island_t *isl)
{
   // fb_sigs holds the byte offset of each word to keep
   rt_island_spec_t *sp = isl->spec;
   A(uint32_t) offs = AINIT;
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      const rt_island_sig_t *s = &(isl->sigs[i]);
      if (!(s->flags & RT_ISIG_SPEC_FB))
         continue;
      const uint32_t nw = s->nwords * s->nelems;
      for (uint32_t w = 0; w < nw; w++) {
         APUSH(offs, s->a_off + w * 8u);
         if (!(s->flags & RT_ISIG_TWO_STATE))
            APUSH(offs, s->b_off + w * 8u);
      }
   }
   sp->fb_sigs = offs.items;
   sp->n_fb_sigs = offs.count;
   if (sp->n_fb_sigs > 0)
      sp->fb_buf = xmalloc_array(sp->n_fb_sigs, sizeof(uint64_t));
}

static bool island_call_comb_raw(jit_t *jit, rt_model_t *m,
                                 rt_island_t *isl, tlab_t *tlab);

// The Mode A comb function returned deopt code CODE: undo the call and run
// the Mode B function in its place
__attribute__((noinline))
static bool island_spec_comb_deopt(jit_t *jit, rt_model_t *m,
                                   rt_island_t *isl, tlab_t *tlab,
                                   int64_t code)
{
   assert(code > 0 && code < RT_ISLAND_DEOPT_COUNT);
   if (isl->spec->sv) {
      island_spec_sv_restore(isl);
      island_spec_demote(isl, (rt_island_deopt_t)code);
      return island_call_comb_raw(jit, m, isl, tlab);
   }
   // A comb process computes its outputs from the signals it reads only:
   // the signals written and read by comb processes get back the values
   // they had before the call (the feedback shadow holds them), the
   // others are recomputed by the Mode B call
   for (uint32_t j = 0; j < isl->n_fb_sigs; j++)
      island_copy_sig_buf(isl->state, isl->fb_shadow,
                          &(isl->sigs[isl->fb_sigs[j]]));
   island_spec_demote(isl, (rt_island_deopt_t)code);
   if (isl->act_on)
      isl->state[RT_ISLAND_ACT_ALL(isl->nsigs)] = 1;
   return island_call_comb_raw(jit, m, isl, tlab);
}

static bool island_sample_domain(jit_t *jit, rt_island_domain_t *dom,
                                 tlab_t *tlab);

// The Mode A flip-flop function of DOM returned deopt code CODE: discard
// its next-state writes and sample the domain in Mode B
__attribute__((noinline))
static bool island_spec_ff_deopt(jit_t *jit, rt_island_domain_t *dom,
                                 tlab_t *tlab, int64_t code)
{
   rt_island_t *isl = dom->isl;
   assert(code > 0 && code < RT_ISLAND_DEOPT_COUNT);
   if (isl->spec->sv) {
      island_spec_sv_ff_undo(dom);
      island_spec_demote(isl, (rt_island_deopt_t)code);
      return island_sample_domain(jit, dom, tlab);
   }
   // Drop the requests of the call (only this domain writes the signals)
   uint8_t *req = island_spec_req(isl);
   for (uint32_t j = 0; j < dom->n_write_sigs; j++)
      req[dom->write_sigs[j]] = 0;
   if (isl->spec->sparse_log_off > 0) {
      // Drop the log entries of the call (see vi_spec_sparse_mark)
      rt_island_sparse_log_t *la =
         (rt_island_sparse_log_t *)(isl->state + isl->spec->sparse_log_off);
      la->count = la->pad & UINT32_MAX;
      la->data_used = la->pad >> 32;
   }
   island_spec_demote(isl, (rt_island_deopt_t)code);
   // Outside a flip-flop call the next state of the signals a domain
   // writes equals the state (and a domain whose signals another writer
   // shares copies it before each call anyway)
   for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
      const rt_island_sig_t *s = &(isl->sigs[dom->write_sigs[j]]);
      if (!(s->flags & RT_ISIG_SPARSE_RAM))
         island_copy_sig_buf(isl->next_state, isl->state, s);
   }
   return island_sample_domain(jit, dom, tlab);
}

// Super-domain fast sample: the cached function of entry E returned a
// value without the completion bit 63
__attribute__((noinline))
static bool island_spec_sdom_deopt(jit_t *jit, rt_sdom_ff_entry_t *e,
                                   tlab_t *tlab, uint64_t *result)
{
   rt_island_domain_t *dom = e->dom;
   if (!dom->isl->spec_a)
      return true;
   const uint64_t saved = dom->ff_dirty_mask;
   dom->ff_dirty_mask = 0;
   if (!island_spec_ff_deopt(jit, dom, tlab, (int64_t)*result))
      return false;
   *result = dom->ff_dirty_mask;
   dom->ff_dirty_mask = saved;
   return true;
}

// Run-time switching for island ISL with a Mode A variant (rt_island_finish)
static void island_spec_rt_setup(rt_island_t *isl)
{
   rt_island_spec_t *sp = isl->spec;
   if (sp == NULL)
      return;
   rt_island_mgr_t *mgr = isl->mgr;

   if (sp->sv)
      island_spec_sv_rt_setup(isl);

   sp->eval_handle_b = isl->eval_handle;
   sp->stride_b = isl->state_bytes;
   if (isl->nsigs > 0) {
      sp->b_off = xmalloc_array(isl->nsigs, sizeof(uint32_t));
      for (uint32_t i = 0; i < isl->nsigs; i++)
         sp->b_off[i] = isl->sigs[i].a_off;
   }
   bool usable = (isl->eval_handle == JIT_HANDLE_INVALID)
      == (sp->eval_handle == JIT_HANDLE_INVALID);
   if (isl->ndomains > 0) {
      sp->ff_handles_b = xmalloc_array(isl->ndomains, sizeof(jit_handle_t));
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         sp->ff_handles_b[d] = isl->domains[d].ff_handle;
         if ((sp->ff_handles_b[d] == JIT_HANDLE_INVALID)
             != (sp->ff_handles[d] == JIT_HANDLE_INVALID))
            usable = false;
      }
   }

   const char *env = getenv("NVC_ISLAND_SPEC_RT");
   if (!usable || sp->force_a || (env != NULL && env[0] == '0')) {
      sp->pinned = true;
      return;
   }

   if (sp->sv)
      goto enable;

   // Both layouts use the same buffer (super-domain entries keep its
   // address): room for two halves of the larger one
   // (and the Mode A sparse RAMs after the whole Mode B state)
   sp->total_bytes_b = isl->sparse_log_off > 0 ? isl->total_state_bytes : 0;
   const size_t need = MAX((isl->ndomains > 0 ? 2u : 1u)
                           * (size_t)MAX(sp->stride_b, sp->stride),
                           (size_t)sp->total_bytes);
   if (need > isl->total_state_bytes) {
      void *buf = island_state_alloc(isl->mgr, need, "island state");
      island_state_free(isl->mgr, isl->state);
      isl->state = buf;
      island_dom_prog_stale(isl->mgr);
      isl->next_state = isl->ndomains > 0 ? isl->state + isl->state_bytes
         : NULL;
      isl->total_state_bytes = (uint32_t)need;
      if (isl->sparse_log_off > 0) {
         rt_island_sparse_log_t *log =
            (rt_island_sparse_log_t *)(isl->state + isl->sparse_log_off);
         log->isl_ptr = (uint64_t)(uintptr_t)isl;
      }
   }

enable:
   sp->check_ival = 8;
   if (!mgr->spec_on) {
      mgr->spec_on = true;
      mgr->spec_next = UINT64_MAX;
      const char *env = getenv("NVC_ISLAND_SPEC_STATS");
      mgr->spec_trace = env != NULL && atoi(env) >= 3;
   }
   // NVC_ISLAND_SPEC_FORCE and NVC_ISLAND_SPEC_STRESS switch from the start
   const bool now = island_spec_force_a() || island_spec_stress_n() > 0;
   island_spec_schedule(isl, now ? 8 : island_spec_start());
}

static void island_spec_rt_report(rt_island_mgr_t *mgr)
{
   const char *env = getenv("NVC_ISLAND_SPEC_STATS");
   if (env == NULL || *env == '\0' || !mgr->spec_on)
      return;

   FILE *f = stdout;
   if (env[0] == '/' && (f = fopen(env, "a")) == NULL)
      return;

   static const char *names[RT_ISLAND_DEOPT_COUNT] = {
      "none", "literal", "range", "conv", "report", "state", "input",
      "put", "stress", "unclean", "row", "novar", "xstore"
   };
   uint64_t deopts[RT_ISLAND_DEOPT_COUNT] = {}, pins[RT_ISLAND_DEOPT_COUNT] = {};
   uint64_t promotions = 0, failed = 0, ticks_a = 0, holds = 0, unholds = 0;
   uint32_t n_var = 0, n_ever = 0, n_a = 0, n_pinned = 0;
   uint32_t n_a_held = 0, n_held = 0, n_rows = 0, n_cost = 0;
   uint64_t cost_pins = 0, hold_waits = 0;
   uint32_t n_sv = 0, n_sv_ever = 0, n_sv_a = 0, n_sv_ah = 0, sv_fb = 0;
   uint64_t sv_checked = 0, sv_unchecked = 0;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      const rt_island_spec_t *sp = isl->spec;
      if (sp == NULL || sp->force_a)
         continue;
      n_var++;
      n_cost += sp->cost_pinned && !isl->spec_a && !sp->pinned;
      cost_pins += sp->cost_pins;
      hold_waits += sp->hold_waits;
      n_ever += sp->promotions > 0;
      n_a += isl->spec_a;
      uint64_t ta = sp->ticks_a;
      if (isl->spec_a)
         ta += mgr->spec_tick - sp->tick_promoted;
      ticks_a += ta;
      promotions += sp->promotions;
      failed += sp->failed_checks;
      if (sp->pinned) {
         n_pinned++;
         pins[sp->pin_reason]++;
      }
      for (int k = 0; k < RT_ISLAND_DEOPT_COUNT; k++)
         deopts[k] += sp->deopts[k];
      holds += sp->holds;
      unholds += sp->unholds;
      if (isl->spec_a) {
         n_a_held += (sp->n_held > 0 || sp->n_held_rows > 0);
         n_held += sp->n_held;
         n_rows += sp->n_held_rows;
      }
      if (sp->sv) {
         n_sv++;
         n_sv_ever += sp->promotions > 0;
         n_sv_a += isl->spec_a && !sp->checks;
         n_sv_ah += isl->spec_a && sp->checks;
         sv_checked += sp->sv_checked;
         sv_unchecked += sp->sv_unchecked;
         sv_fb += sp->n_fb_sigs;
      }
      if (atoi(env) >= 2 || env[0] == '/')
         fprintf(f, "ISLAND_SPEC_RT: island=%u mode=%c promotions=%"PRIu64
                 " deopts=%u unclean=%"PRIu64" row=%"PRIu64" held=%u"
                 " held_rows=%u holds=%"PRIu64" unholds=%"PRIu64
                 " ticks_a=%"PRIu64"%s%s scope=%s\n", isl->isl_id,
                 !isl->spec_a ? 'B' : (sp->sv && sp->checks) ? 'H' : 'A',
                 sp->promotions, sp->n_deopt,
                 sp->deopts[RT_ISLAND_DEOPT_UNCLEAN],
                 sp->deopts[RT_ISLAND_DEOPT_ROW], isl->spec_a ? sp->n_held : 0,
                 isl->spec_a ? sp->n_held_rows : 0, sp->holds, sp->unholds,
                 ta, sp->pinned ? " pinned=" : "",
                 sp->pinned ? names[sp->pin_reason] : "",
                 isl->root_scope != NULL ? istr(isl->root_scope->name) : "?");
      if (sp->sv && (atoi(env) >= 2 || env[0] == '/'))
         fprintf(f, "ISLAND_SPEC_RT:   sv island=%u xstore=%"PRIu64
                 " put=%"PRIu64" stress=%"PRIu64" to_checked=%"PRIu64
                 " to_unchecked=%"PRIu64" fb_words=%u\n", isl->isl_id,
                 sp->deopts[RT_ISLAND_DEOPT_XSTORE],
                 sp->deopts[RT_ISLAND_DEOPT_PUT],
                 sp->deopts[RT_ISLAND_DEOPT_STRESS], sp->sv_checked,
                 sp->sv_unchecked, sp->n_fb_sigs);
      if (isl->spec_a && sp->n_held > 0
          && (atoi(env) >= 2 || env[0] == '/')) {
         // Signals held as Mode B bytes
         const uint8_t *held = island_spec_held(isl);
         int shown = 0;
         for (uint32_t j = 0; j < isl->nsigs && shown < 4; j++) {
            const rt_island_sig_t *s = &(isl->sigs[j]);
            if (!held[j])
               continue;
            ident_t name = (s->sig != NULL && s->sig->where != NULL)
               ? object_ident((object_t *)s->sig->where) : NULL;
            fprintf(f, "ISLAND_SPEC_RT:   held sig=%u %s width=%u "
                    "nelems=%u\n", j, name != NULL ? istr(name) : "?",
                    s->width, s->nelems);
            shown++;
         }
      }
   }

   const double frac = (n_var > 0 && mgr->spec_tick > 0)
      ? 100.0 * ticks_a / ((double)n_var * mgr->spec_tick) : 0.0;
   fprintf(f, "ISLAND_SPEC_RT: ticks=%"PRIu64" variants=%u promoted=%u "
           "in_a=%u pinned=%u promotions=%"PRIu64" failed_checks=%"PRIu64
           " time_in_a=%.1f%%\n", mgr->spec_tick, n_var, n_ever, n_a,
           n_pinned, promotions, failed, frac);
   fprintf(f, "ISLAND_SPEC_RT: held in_a_with_held=%u signals=%u rows=%u"
           " holds=%"PRIu64" unholds=%"PRIu64"\n", n_a_held, n_held, n_rows,
           holds, unholds);
   fprintf(f, "ISLAND_SPEC_RT: deopts");
   for (int k = 1; k < RT_ISLAND_DEOPT_COUNT; k++)
      fprintf(f, " %s=%"PRIu64, names[k], deopts[k]);
   fprintf(f, "\nISLAND_SPEC_RT: pinned");
   for (int k = 0; k < RT_ISLAND_DEOPT_COUNT; k++)
      fprintf(f, " %s=%"PRIu64, names[k], pins[k]);
   fprintf(f, "\nISLAND_SPEC_RT: cost pinned_by_cost=%u cost_pins=%"PRIu64
           " hold_waits=%"PRIu64, n_cost, cost_pins, hold_waits);
   if (n_sv > 0)
      fprintf(f, "\nISLAND_SPEC_RT: sv variants=%u promoted=%u in_a=%u"
              " in_ah=%u to_checked=%"PRIu64" to_unchecked=%"PRIu64
              " fb_words=%u", n_sv, n_sv_ever, n_sv_a, n_sv_ah, sv_checked,
              sv_unchecked, sv_fb);
   fprintf(f, "\nISLAND_SPEC_RT: sweeps=%"PRIu64" visits=%"PRIu64
           " tries=%"PRIu64" unsafe=%"PRIu64, mgr->spec_sweeps,
           mgr->spec_visits, mgr->spec_tries, mgr->spec_unsafe);
   fprintf(f, "\nISLAND_SPEC_RT: in_a_at_tick");
   for (uint32_t k = 0; k < mgr->n_spec_timeline; k++)
      fprintf(f, " %"PRIu64":%u", UINT64_C(1) << k, mgr->spec_timeline[k]);
   fprintf(f, "\nISLAND_SPEC_RT: in_a_holding_at_tick");
   for (uint32_t k = 0; k < mgr->n_spec_timeline; k++)
      fprintf(f, " %"PRIu64":%u", UINT64_C(1) << k,
              mgr->spec_held_timeline[k]);
   fprintf(f, "\n");
   if (f != stdout)
      fclose(f);
   else
      fflush(stdout);
}

// Every island back in Mode B (model reset)
static void island_spec_reset(rt_island_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->spec == NULL)
         continue;
      if (isl->spec_a && !isl->spec->pinned && !isl->spec->force_a)
         island_spec_schedule(isl, MAX(isl->spec->next_check,
                                       mgr->spec_tick + 1));
      if (isl->spec_a && isl->spec->sv) {
         isl->spec_a = false;
         isl->spec_sv = 0;
         isl->spec->checks = false;
         island_spec_set_handles(isl);
      }
      else if (isl->spec_a) {
         island_spec_set_layout(isl, false);
         island_spec_refresh_in_descs(isl);
      }
      for (uint32_t j = 0; j < isl->nsigs; j++)
         isl->sigs[j].flags &= ~RT_ISIG_SPEC_MIX;
   }
   mgr->spec_n_a = 0;
}

typedef A(rt_island_sig_t *) island_sig_ptr_list_t;

typedef struct {
   rt_island_sig_t *dst_s;
   uint32_t         src_off;
   uint32_t         dst_off;
   uint32_t         len;
   bool             is_slice;
} island_target_spec_t;

typedef A(island_target_spec_t) island_target_list_t;

typedef struct {
   rt_signal_t *sig;
   int32_t      sig_offset;
   uint32_t     src_off;
   uint32_t     width;
} island_alias_spec_t;

typedef A(island_alias_spec_t) island_alias_list_t;

static inline bool island_vhdl_slice_ok(const rt_island_sig_t *s)
{
   return island_direct_slice_on && s->isl->is_vhdl
      && (s->flags & RT_ISIG_STD_LOGIC9)
      && s->nelems == 1 && s->elem_size == 1;
}

static void island_add_target_spec(island_target_list_t *consumers,
                                   rt_island_sig_t *dst_s,
                                   uint32_t src_off, uint32_t dst_off,
                                   uint32_t len, bool is_slice)
{
   for (unsigned k = 0; k < consumers->count; k++) {
      island_target_spec_t *e = &(consumers->items[k]);
      if (e->dst_s != dst_s)
         continue;
      if (e->src_off == src_off && e->dst_off == dst_off && e->len == len)
         return;
      if (is_slice == e->is_slice
          && (int64_t)e->src_off - (int64_t)e->dst_off
             == (int64_t)src_off - (int64_t)dst_off) {
         const uint32_t e_end = e->dst_off + e->len;
         const uint32_t n_end = dst_off + len;
         if (dst_off <= e_end && n_end >= e->dst_off) {
            const uint32_t lo = MIN(e->dst_off, dst_off);
            const uint32_t hi = MAX(e_end, n_end);
            e->src_off = MIN(e->src_off, src_off);
            e->dst_off = lo;
            e->len = hi - lo;
            return;
         }
      }
   }
   APUSH(*consumers, ((island_target_spec_t){
      .dst_s    = dst_s,
      .src_off  = src_off,
      .dst_off  = dst_off,
      .len      = len,
      .is_slice = is_slice,
   }));
}

static void island_coalesce_targets(const rt_island_sig_t *src_s,
                                    island_target_list_t *consumers)
{
   if (consumers->count == 0)
      return;
   const uint32_t s_tot = src_s->width * src_s->nelems;
   bool merged = true;
   while (merged) {
      merged = false;
      for (unsigned i = 0; i < consumers->count; i++) {
         island_target_spec_t *a = &(consumers->items[i]);
         for (unsigned j = i + 1; j < consumers->count; ) {
            island_target_spec_t *b = &(consumers->items[j]);
            if (a->dst_s == b->dst_s
                && (int64_t)a->src_off - (int64_t)a->dst_off
                   == (int64_t)b->src_off - (int64_t)b->dst_off
                && a->dst_off <= b->dst_off + b->len
                && b->dst_off <= a->dst_off + a->len) {
               const uint32_t lo = MIN(a->dst_off, b->dst_off);
               const uint32_t hi = MAX(a->dst_off + a->len, b->dst_off + b->len);
               a->src_off = MIN(a->src_off, b->src_off);
               a->dst_off = lo;
               a->len = hi - lo;
               consumers->items[j] = consumers->items[--consumers->count];
               merged = true;
               continue;
            }
            j++;
         }
      }
   }
   for (unsigned i = 0; i < consumers->count; i++) {
      island_target_spec_t *e = &(consumers->items[i]);
      const uint32_t d_tot = e->dst_s->width * e->dst_s->nelems;
      e->is_slice = !(e->src_off == 0 && e->dst_off == 0
                      && e->len == s_tot && e->len == d_tot);
   }
}

static void island_add_alias_spec(island_alias_list_t *aliases,
                                  rt_signal_t *sig, int32_t sig_offset,
                                  uint32_t src_off, uint32_t width)
{
   for (unsigned k = 0; k < aliases->count; k++) {
      island_alias_spec_t *a = &(aliases->items[k]);
      if (a->sig != sig)
         continue;
      if (a->sig_offset == sig_offset && a->src_off == src_off
          && a->width == width)
         return;
      if (width > 0 && a->width > 0
          && (int64_t)a->sig_offset - (int64_t)a->src_off
             == (int64_t)sig_offset - (int64_t)src_off) {
         const uint32_t a_lo = (uint32_t)a->sig_offset;
         const uint32_t a_hi = a_lo + a->width;
         const uint32_t b_lo = (uint32_t)sig_offset;
         const uint32_t b_hi = b_lo + width;
         if (b_lo <= a_hi && a_lo <= b_hi) {
            a->sig_offset = (int32_t)MIN(a_lo, b_lo);
            a->src_off = MIN(a->src_off, src_off);
            a->width = MAX(a_hi, b_hi) - MIN(a_lo, b_lo);
            return;
         }
      }
   }
   APUSH(*aliases, ((island_alias_spec_t){
      .sig        = sig,
      .sig_offset = sig_offset,
      .src_off    = src_off,
      .width      = width,
   }));
}

static bool island_match_consumer_sig(const rt_island_sig_t *src_s,
                                      rt_island_sig_t *dst_s,
                                      const rt_signal_t *cur_sig,
                                      int32_t cur_off,
                                      uint32_t src_sub_off,
                                      uint32_t sub_len,
                                      bool require_exact_sig,
                                      island_target_list_t *consumers,
                                      bool *found_out)
{
   island_wire_obj_sig = dst_s->sig;
   const uint32_t src_tot = src_s->width * src_s->nelems;
   const island_wire_reason_t why =
      island_reader_mismatch(src_s, dst_s, cur_sig, cur_off,
                             require_exact_sig);
   if (why == WR_NONE && src_sub_off == 0 && sub_len == src_tot) {
      island_add_target_spec(consumers, dst_s, 0, 0, src_tot, false);
      *found_out = true;
      return true;
   }

   if (island_vhdl_slice_ok(src_s) && island_vhdl_slice_ok(dst_s)
       && dst_s->isl != src_s->isl
       && dst_s->sig == cur_sig
       && ((src_s->flags ^ dst_s->flags)
           & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9
              | RT_ISIG_STD_LOGIC_ELEM)) == 0
       && cur_off >= 0 && dst_s->sig_offset >= 0) {
      const uint32_t c_lo = (uint32_t)cur_off;
      const uint32_t c_hi = c_lo + sub_len;
      const uint32_t d_lo = (uint32_t)dst_s->sig_offset;
      const uint32_t d_hi = d_lo + dst_s->width;
      const uint32_t ov_lo = MAX(c_lo, d_lo);
      const uint32_t ov_hi = MIN(c_hi, d_hi);
      if (ov_lo < ov_hi) {
         const uint32_t t_src_off = src_sub_off + (ov_lo - c_lo);
         const uint32_t t_dst_off = ov_lo - d_lo;
         const uint32_t t_len = ov_hi - ov_lo;
         const bool is_slice = !(t_src_off == 0 && t_dst_off == 0
                                 && t_len == src_tot && t_len == dst_s->width);
         island_add_target_spec(consumers, dst_s, t_src_off, t_dst_off,
                                t_len, is_slice);
         *found_out = true;
         return true;
      }
   }

   return island_wr_no(why != WR_NONE ? why : WR_READER_OFFSET);
}

static bool island_collect_pending_consumers(void *pending,
                                             const rt_island_sig_t *src_s,
                                             const rt_signal_t *cur_sig,
                                             int32_t cur_off,
                                             uint32_t src_sub_off,
                                             uint32_t sub_len,
                                             bool require_exact_sig,
                                             island_target_list_t *consumers,
                                             bool *found_out)
{
   if (pending == NULL)
      return true;

   if (pointer_tag(pending) == 1) {
      rt_wakeable_t *w = untag_pointer(pending, rt_wakeable_t);
      if (w->kind != W_WATCH)
         return island_wr_no(island_wake_reason(w));
      rt_watch_t *watch = container_of(w, rt_watch_t, wakeable);
      if (watch->fn != island_input_watch_cb)
         return island_wr_no(WR_READER_WATCH);
      return island_match_consumer_sig(src_s, watch->user_data, cur_sig,
                                       cur_off, src_sub_off, sub_len,
                                       require_exact_sig, consumers,
                                       found_out);
   }

   const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
   for (unsigned j = 0; j < p->count; j++) {
      rt_wakeable_t *w = p->wake[j];
      if (w == NULL)
         continue;
      if (w->kind != W_WATCH)
         return island_wr_no(island_wake_reason(w));
      rt_watch_t *watch = container_of(w, rt_watch_t, wakeable);
      if (watch->fn != island_input_watch_cb)
         return island_wr_no(WR_READER_WATCH);
      if (!island_match_consumer_sig(src_s, watch->user_data, cur_sig,
                                     cur_off, src_sub_off, sub_len,
                                     require_exact_sig, consumers, found_out))
         return false;
   }
   return true;
}

static bool island_collect_port_consumers(const rt_nexus_t *nx,
                                          const rt_island_sig_t *src_s,
                                          uint32_t src_sub_off,
                                          uint32_t sub_len,
                                          island_target_list_t *consumers,
                                          island_alias_list_t *aliases,
                                          bool *found_out,
                                          unsigned depth)
{
   if (nx->outputs == NULL)
      return true;
   if (depth >= 4)
      return island_wr_no(WR_PORT_DEPTH);

   const rt_island_mgr_t *mgr = src_s->isl->mgr;
   const uint32_t total = src_s->width * src_s->nelems;
   const bool allow_slice = island_vhdl_slice_ok(src_s);
   if (nx->size != src_s->elem_size
       || (!allow_slice && nx->width != total)
       || nx->width != sub_len)
      return island_wr_no(WR_SRC_SLICE);

   for (const rt_source_t *o = nx->outputs; o != NULL; o = o->chain_output) {
      if (o->tag != SOURCE_PORT)
         return island_wr_no(WR_PORT_KIND);
      const rt_nexus_t *dst_nx = o->u.port.output;
      if (dst_nx == NULL || dst_nx->signal == NULL)
         return island_wr_no(WR_PORT_KIND);
      island_wire_obj_sig = dst_nx->signal;
      if (dst_nx->n_sources != 1)
         return island_wr_no(WR_DST_SOURCES);
      if (dst_nx->flags & (NET_F_FORCED | NET_F_INOUT))
         return island_wr_no(WR_DST_FORCED);
      if (dst_nx->width != nx->width || dst_nx->size != nx->size)
         return island_wr_no(WR_DST_SLICE);
      rt_signal_t *dst_sig = dst_nx->signal;
      if (dst_sig->resolution != NULL && !(dst_nx->flags & NET_F_R_IDENT))
         return island_wr_no(WR_DST_RESOLVED);
      if (dst_sig->shared.flags & SIG_F_PACKED)
         return island_wr_no(WR_DST_PACKED);
      if (dst_sig->shared.flags & (SIG_F_POLL_WATCHED | SIG_F_EXT_READ))
         return island_wr_no(WR_DST_POLL_EXT);
      const uint32_t dst_off = (uint32_t)(dst_nx->offset / dst_nx->size);
      if (island_sig_map_overlaps(mgr, dst_sig, dst_off, dst_nx->width))
         return island_wr_no(WR_DST_ISLAND_OWNED);

      bool local_found = false;
      if (!island_collect_pending_consumers(dst_nx->pending, src_s,
                                            dst_sig, (int32_t)dst_off,
                                            src_sub_off, sub_len, true,
                                            consumers, &local_found))
         return false;

      bool sub_found = false;
      if (dst_nx->outputs != NULL) {
         if (!island_collect_port_consumers(dst_nx, src_s, src_sub_off,
                                            sub_len, consumers, aliases,
                                            &sub_found, depth + 1))
            return false;
      }

      if (!local_found && !sub_found)
         return island_wr_no(WR_DST_NO_READER);

      const uint32_t al_w = (src_sub_off == 0 && sub_len == total)
         ? 0u : sub_len;
      island_add_alias_spec(aliases, dst_sig, (int32_t)dst_off,
                            src_sub_off, al_w);

      *found_out = true;
   }
   return true;
}

static bool island_check_direct_sig(const rt_island_sig_t *src_s,
                                    island_target_list_t *consumers,
                                    island_alias_list_t *aliases)
{
   consumers->count = 0;
   aliases->count = 0;
   island_wire_obj_sig = NULL;
   island_wire_obj_proc = NULL;
   if (src_s->sig == NULL)
      return island_wr_no(WR_NONE);
   if (src_s->next_owner != NULL)
      return island_wr_no(WR_MULTI_OWNER);
   if (src_s->flags & RT_ISIG_SPARSE_RAM)
      return island_wr_no(WR_SPARSE_RAM);
   if (src_s->flags & RT_ISIG_OBSERVED)
      return island_wr_no(WR_OBSERVED_PRE);

   const rt_signal_t *sig = src_s->sig;
   if (sig->shared.flags & SIG_F_POLL_WATCHED)
      return island_wr_no(WR_POLL);
   if (sig->shared.flags & SIG_F_EXT_READ)
      return island_wr_no(WR_EXT_READ);

   const uint32_t total = src_s->width * src_s->nelems;
   const uint32_t src_lo = (uint32_t)src_s->sig_offset;
   const uint32_t src_hi = src_lo + total;
   const bool allow_slice = island_vhdl_slice_ok(src_s) && src_s->sig_offset >= 0;
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
      if (!island_nexus_overlaps_sig(nx, src_s))
         continue;
      if (nx->n_sources != 0)
         return island_wr_no(WR_SRC_NEXUS);

      uint32_t sub_off = 0, sub_len = total, nx_lo = src_lo;
      if (nx->size != src_s->elem_size
          || nx->width != total
          || (uint32_t)(nx->offset / nx->size) != src_lo) {
         if (!allow_slice || nx->size != 1
             || (sig->shared.flags & SIG_F_PACKED)) {
            if (nx->outputs != NULL)
               return island_wr_no(WR_SRC_SLICE);
         }
         else {
            nx_lo = (uint32_t)(nx->offset / nx->size);
            const uint32_t nx_hi = nx_lo + nx->width;
            if (nx_lo < src_lo || nx_hi > src_hi)
               return island_wr_no(WR_SRC_SLICE);
            sub_off = nx_lo - src_lo;
            sub_len = nx->width;
         }
      }

      if (nx->outputs != NULL) {
         if (sig->shared.flags & SIG_F_PACKED)
            return island_wr_no(WR_PACKED);
         bool port_found = false;
         if (!island_collect_port_consumers(nx, src_s, sub_off, sub_len,
                                            consumers, aliases,
                                            &port_found, 0))
            return false;   // reason set by the port walk
         if (!port_found)
            return island_wr_no(WR_DST_NO_READER);
      }

      bool dummy = false;
      if (!island_collect_pending_consumers(nx->pending, src_s,
                                            sig, (int32_t)nx_lo,
                                            sub_off, sub_len, false,
                                            consumers, &dummy))
         return false;   // reason set by the consumer walk
   }

   if (consumers->count == 0)
      return island_wr_no(WR_NO_CONSUMER);
   island_coalesce_targets(src_s, consumers);
   return true;
}

// A Verilog combinational output that cannot be a direct wire because the
// kernel signal has other readers (processes, clock watches, observers,
// ports) can still feed the island inputs that watch the signal itself
// directly, if the island keeps publishing it: those readers then see the
// value when the source island runs, as they do through the input watch,
// and every other reader still sees the kernel signal.
static bool island_check_direct_pub(const rt_island_sig_t *src_s,
                                    island_sig_ptr_list_t *consumers)
{
   consumers->count = 0;
   const rt_signal_t *sig = src_s->sig;
   if (sig == NULL || src_s->isl->is_vhdl
       || src_s->next_owner != NULL
       || (src_s->flags & (RT_ISIG_SPARSE_RAM | RT_ISIG_FF_WRITTEN
                           | RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9))
       || (src_s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
          != (RT_ISIG_COMB_WRITTEN | RT_ISIG_OUT))
      return false;

   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
      if (!island_nexus_overlaps_sig(nx, src_s))
         continue;
      if (nx->n_sources != 0)
         return false;
      if (nx->pending == NULL)
         continue;

      rt_wakeable_t *const *wake;
      unsigned count;
      rt_wakeable_t *one;
      if (pointer_tag(nx->pending) == 1) {
         one = untag_pointer(nx->pending, rt_wakeable_t);
         wake = &one;
         count = 1;
      }
      else {
         const rt_pending_t *p = untag_pointer(nx->pending, rt_pending_t);
         wake = p->wake;
         count = p->count;
      }

      for (unsigned j = 0; j < count; j++) {
         rt_wakeable_t *w = wake[j];
         if (w == NULL || w->kind != W_WATCH)
            continue;
         rt_watch_t *watch = container_of(w, rt_watch_t, wakeable);
         if (watch->fn != island_input_watch_cb)
            continue;
         rt_island_sig_t *dst_s = watch->user_data;
         if (dst_s->isl->is_vhdl
             || island_reader_mismatch(src_s, dst_s, sig, src_s->sig_offset,
                                       true) != WR_NONE)
            continue;
         bool seen = false;
         for (unsigned k = 0; k < consumers->count && !seen; k++)
            seen = consumers->items[k] == dst_s;
         if (!seen)
            APUSH(*consumers, dst_s);
      }
   }
   return consumers->count > 0;
}

static const rt_nexus_t *island_wstat_nexus_at(const rt_signal_t *sig,
                                               uint32_t off)
{
   const rt_nexus_t *nx = &(sig->nexus);
   if (sig->shared.flags & SIG_F_PACKED)
      return nx;
   for (uint32_t i = 0; i < sig->n_nexus && nx != NULL; i++, nx = nx->chain) {
      const uint32_t n_sz = nx->size > 0 ? nx->size : 1u;
      const uint32_t lo = (uint32_t)(nx->offset / n_sz);
      if (off >= lo && off < lo + nx->width)
         return nx;
   }
   return NULL;
}

static rt_island_sig_t *island_wstat_owner_at(const rt_island_mgr_t *mgr,
                                              const rt_signal_t *sig,
                                              uint32_t off, uint32_t width)
{
   for (rt_island_sig_t *own = hash_get(mgr->sig_map, sig);
        own != NULL; own = own->next_owner) {
      const uint32_t o_lo = (uint32_t)own->sig_offset;
      const uint32_t o_hi = o_lo + own->width * own->nelems;
      if (o_hi > off && o_lo < off + width)
         return own;
   }
   return NULL;
}

static void island_wstat_find_writer(const rt_island_mgr_t *mgr,
                                     const rt_island_sig_t *dst_s,
                                     island_wstat_t *e)
{
   e->rd_kind = RK_OTHER;
   const rt_nexus_t *nx = island_wstat_nexus_at(dst_s->sig,
                                                (uint32_t)dst_s->sig_offset);
   for (unsigned depth = 0; depth < 8 && nx != NULL; depth++) {
      const uint32_t n_sz = nx->size > 0 ? nx->size : 1u;
      rt_island_sig_t *w = nx->signal == NULL ? NULL
         : island_wstat_owner_at(mgr, nx->signal,
                                 (uint32_t)(nx->offset / n_sz), nx->width);
      if (w != NULL && w != dst_s) {
         e->rd_kind = RK_ISLAND;
         e->writer = w;
         return;
      }
      if (nx->n_sources == 0) {
         e->rd_kind = RK_UNDRIVEN;
         return;
      }
      const rt_source_t *src = &(nx->sources);
      if (nx->n_sources > 1) {
         bool all_drv = true;
         for (const rt_source_t *q = src; q != NULL; q = q->chain_input)
            all_drv &= (q->tag == SOURCE_DRIVER);
         e->rd_kind = all_drv ? RK_PROC : RK_OTHER;
         return;
      }
      if (src->tag == SOURCE_PORT) {
         nx = src->u.port.input;
         continue;
      }
      e->rd_kind = src->tag == SOURCE_DRIVER ? RK_PROC : RK_OTHER;
      return;
   }
}

static void island_wstat_note_fail(const rt_island_sig_t *s,
                                   island_wire_reason_t r)
{
   if (r == WR_NONE)
      return;
   island_wstat_t *e = island_wstat_get(s, true);
   if (e == NULL)
      return;
   if (r == WR_OBSERVED_PRE && e->reason != WR_NONE)
      return;   // the observed scan already recorded the precise reason
   e->reason = r;
   e->other_sig = island_wire_obj_sig;
   e->other_proc = island_wire_obj_proc;
}

static void island_wstat_finalize(rt_island_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const rt_island_sig_t *s = &(isl->sigs[j]);
         if (s->sig == NULL)
            continue;
         if (!(s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN
                           | RT_ISIG_IN)))
            continue;
         island_wstat_t *e = island_wstat_get(s, true);
         if ((s->flags & RT_ISIG_IN) && e->rd_kind == RK_NONE)
            island_wstat_find_writer(mgr, s, e);
      }
   }
}

typedef struct {
   const island_wstat_t *e;
   uint64_t wake, sync_in, sync_out, deposit;
   uint32_t n;
} island_wstat_hot_t;

static int island_wstat_cmp_hot(const void *a, const void *b)
{
   const island_wstat_hot_t *x = a, *y = b;
   const uint64_t cx = x->wake + x->sync_in + x->sync_out;
   const uint64_t cy = y->wake + y->sync_in + y->sync_out;
   return cx < cy ? 1 : cx > cy ? -1 : 0;
}

static int island_wstat_cmp_obj(const void *a, const void *b)
{
   const rt_island_sig_t *x = (*(const island_wstat_t *const *)a)->s;
   const rt_island_sig_t *y = (*(const island_wstat_t *const *)b)->s;
   if (x->sig != y->sig)
      return x->sig < y->sig ? -1 : 1;
   if (x->sig_offset != y->sig_offset)
      return x->sig_offset < y->sig_offset ? -1 : 1;
   return x->width < y->width ? -1 : x->width > y->width ? 1 : 0;
}

static const char *island_wstat_label(const island_wstat_t *w, char *buf,
                                      size_t len)
{
   if (w->cause != WB_NONE)
      snprintf(buf, len, "%s -> broken:%s", island_wr_names[w->reason],
               island_wb_names[w->cause]);
   else
      snprintf(buf, len, "%s", island_wr_names[w->reason]);
   return buf;
}

static void island_wstat_name(const rt_island_sig_t *s, char *buf, size_t len)
{
   const rt_signal_t *sig = s->sig;
   const char *scope = (sig->parent != NULL && sig->parent->name != NULL)
      ? istr(sig->parent->name) : "?";
   const char *nm = sig->where != NULL ? istr(tree_ident(sig->where)) : "?";
   snprintf(buf, len, "%s.%s[%d+%u]", scope, nm, s->sig_offset,
            s->width * s->nelems);
}

typedef struct {
   char     label[96];
   uint32_t n_sigs, n_out;
   uint64_t bits, sync_out, deposit;
   uint32_t n_readers;
   uint64_t wake, sync_in;
} island_wstat_row_t;

static void island_wstat_report(const rt_island_mgr_t *mgr)
{
   if (island_wstat_list.count == 0)
      return;

   const unsigned nrows = WR_MAX * WB_MAX + RK_MAX;
   island_wstat_row_t *rows = xcalloc_array(nrows, sizeof(island_wstat_row_t));
   island_wstat_row_t tot = { .label = "TOTAL" };

   static const char *const rk_names[RK_MAX] = {
      "reader:unmapped", "reader:island", "READER<-non-island-process",
      "READER<-undriven", "READER<-other-source",
   };

   for (unsigned k = 0; k < island_wstat_list.count; k++) {
      const island_wstat_t *e = island_wstat_list.items[k];
      const rt_island_sig_t *s = e->s;
      const bool written = !!(s->flags & (RT_ISIG_COMB_WRITTEN
                                          | RT_ISIG_FF_WRITTEN));
      if (written) {
         island_wstat_row_t *r = &rows[e->reason * WB_MAX + e->cause];
         island_wstat_label(e, r->label, sizeof(r->label));
         r->n_sigs++;
         if (s->flags & RT_ISIG_OUT)
            r->n_out++;
         r->bits += (uint64_t)s->width * s->nelems;
         r->sync_out += e->sync_out;
         r->deposit += e->deposit;
         tot.n_sigs++;
         tot.sync_out += e->sync_out;
         tot.deposit += e->deposit;
      }
      if (s->flags & RT_ISIG_IN) {
         island_wstat_row_t *r;
         if (e->rd_kind == RK_ISLAND && e->writer != NULL) {
            const island_wstat_t *we = island_wstat_get(e->writer, false);
            const unsigned ri = we != NULL
               ? we->reason * WB_MAX + we->cause : 0;
            r = &rows[ri];
            if (we != NULL)
               island_wstat_label(we, r->label, sizeof(r->label));
         }
         else {
            r = &rows[WR_MAX * WB_MAX + e->rd_kind];
            snprintf(r->label, sizeof(r->label), "%s", rk_names[e->rd_kind]);
         }
         r->n_readers++;
         r->wake += e->wake;
         r->sync_in += e->sync_in;
         tot.n_readers++;
         tot.wake += e->wake;
         tot.sync_in += e->sync_in;
      }
   }

   FILE *f = stderr;
   fprintf(f, "ISLAND_WIRE: islands=%u super_islands=%u super_domains=%u\n",
           mgr->islands.count, mgr->clusters.count, mgr->super_domains.count);
   fprintf(f, "ISLAND_WIRE: clk_cb=%"PRIu64" rst_cb=%"PRIu64
           " super_clk_cb=%"PRIu64" super_rst_cb=%"PRIu64"\n",
           island_wstat_clk_cb, island_wstat_rst_cb,
           island_wstat_sclk_cb, island_wstat_srst_cb);
   fprintf(f, "ISLAND_WIRE: %-44s %6s %6s %8s %9s %9s | %5s %10s %10s\n",
           "class (writer side)", "wsigs", "out", "bits", "out_call",
           "deposit", "rdrs", "wake", "sync_in");
   for (unsigned i = 0; i < nrows; i++) {
      const island_wstat_row_t *r = &rows[i];
      if (r->n_sigs == 0 && r->n_readers == 0)
         continue;
      fprintf(f, "ISLAND_WIRE: %-44s %6u %6u %8"PRIu64" %9"PRIu64" %9"PRIu64
              " | %5u %10"PRIu64" %10"PRIu64"\n", r->label, r->n_sigs,
              r->n_out, r->bits, r->sync_out, r->deposit, r->n_readers,
              r->wake, r->sync_in);
   }
   fprintf(f, "ISLAND_WIRE: %-44s %6u %6s %8s %9"PRIu64" %9"PRIu64
           " | %5u %10"PRIu64" %10"PRIu64"\n", tot.label, tot.n_sigs, "", "",
           tot.sync_out, tot.deposit, tot.n_readers, tot.wake, tot.sync_in);
   free(rows);
   // Callers that attached observers to island-written signals (level 2:
   // addresses differ per run so they are not part of the default output)
   if (island_wstats_level >= 2) {
      void *ras[64];
      unsigned cnt[64] = { 0 };
      unsigned nra = 0;
      for (unsigned k = 0; k < island_wstat_list.count; k++) {
         const island_wstat_t *e = island_wstat_list.items[k];
         if (e->observer_ra == NULL)
            continue;
         unsigned q;
         for (q = 0; q < nra; q++) {
            if (ras[q] == e->observer_ra)
               break;
         }
         if (q == nra) {
            if (nra == 64)
               continue;
            ras[nra++] = e->observer_ra;
         }
         cnt[q]++;
      }
      // Resolve offline: addr2line -f -e <nvc> <ra - ref + nm(rt_island_mgr_new)>
      for (unsigned q = 0; q < nra; q++)
         fprintf(f, "ISLAND_WIRE_OBS: sigs=%u ra=%p ref=%p\n", cnt[q],
                 ras[q], (void *)rt_island_mgr_new);
   }

   // A few examples per writer-side class
   {
      unsigned shown[WR_MAX * WB_MAX] = { 0 };
      for (unsigned k = 0; k < island_wstat_list.count; k++) {
         const island_wstat_t *e = island_wstat_list.items[k];
         if (!(e->s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN))
             || e->reason == WR_DIRECT || e->reason == WR_NO_CONSUMER)
            continue;
         const unsigned ri = e->reason * WB_MAX + e->cause;
         if (shown[ri]++ >= 4)
            continue;
         char nm[256], lb[128], on[256] = "";
         island_wstat_name(e->s, nm, sizeof(nm));
         if (e->other_sig != NULL) {
            const rt_signal_t *o = e->other_sig;
            snprintf(on, sizeof(on), " -> %s.%s",
                     o->parent != NULL && o->parent->name != NULL
                     ? istr(o->parent->name) : "?",
                     o->where != NULL ? istr(tree_ident(o->where)) : "?");
         }
         else if (e->other_proc != NULL)
            snprintf(on, sizeof(on), " -> proc %s", istr(e->other_proc));
         fprintf(f, "ISLAND_WIRE_EX: [%s] %s%s\n",
                 island_wstat_label(e, lb, sizeof(lb)), nm, on);
      }
   }

   // Hottest signals, merged over the islands that share the signal object
   island_wstat_t **tmp = xmalloc_array(island_wstat_list.count,
                                        sizeof(island_wstat_t *));
   memcpy(tmp, island_wstat_list.items,
          island_wstat_list.count * sizeof(island_wstat_t *));
   qsort(tmp, island_wstat_list.count, sizeof(island_wstat_t *),
         island_wstat_cmp_obj);

   island_wstat_hot_t *hot = xcalloc_array(island_wstat_list.count,
                                           sizeof(island_wstat_hot_t));
   unsigned nhot = 0;
   for (unsigned k = 0; k < island_wstat_list.count; k++) {
      const island_wstat_t *e = tmp[k];
      if (nhot > 0
          && hot[nhot - 1].e->s->sig == e->s->sig
          && hot[nhot - 1].e->s->sig_offset == e->s->sig_offset
          && hot[nhot - 1].e->s->width == e->s->width) {
         island_wstat_hot_t *h = &hot[nhot - 1];
         h->wake += e->wake;
         h->sync_in += e->sync_in;
         h->sync_out += e->sync_out;
         h->deposit += e->deposit;
         h->n++;
         if (e->writer != NULL && h->e->writer == NULL)
            h->e = e;
      }
      else {
         hot[nhot++] = (island_wstat_hot_t){ e, e->wake, e->sync_in, e->sync_out,
                                e->deposit, 1 };
      }
   }
   qsort(hot, nhot, sizeof(island_wstat_hot_t), island_wstat_cmp_hot);
   const unsigned top = MIN(nhot, 40u);
   for (unsigned k = 0; k < top; k++) {
      const island_wstat_hot_t *h = &hot[k];
      const island_wstat_t *e = h->e;
      if (h->wake + h->sync_in + h->sync_out == 0)
         break;
      char nm[256], lb[128];
      island_wstat_name(e->s, nm, sizeof(nm));
      const island_wstat_t *we = e->rd_kind == RK_ISLAND && e->writer != NULL
         ? island_wstat_get(e->writer, false) : e;
      const char *rk = e->rd_kind == RK_PROC ? " <-proc"
         : e->rd_kind == RK_UNDRIVEN ? " <-undriven" : "";
      fprintf(f, "ISLAND_WIRE_TOP: wake=%"PRIu64" sync_in=%"PRIu64
              " out_call=%"PRIu64" deposit=%"PRIu64" n=%u w=%u %s%s%s%s%s [%s]\n",
              h->wake, h->sync_in, h->sync_out, h->deposit, h->n,
              e->s->width * e->s->nelems,
              (e->s->flags & RT_ISIG_IN) ? "in " : "",
              (e->s->flags & RT_ISIG_OUT) ? "out " : "",
              (e->s->flags & RT_ISIG_COMB_WRITTEN) ? "comb " : "",
              nm, rk,
              island_wstat_label(we != NULL ? we : e, lb, sizeof(lb)));
   }
   free(hot);
   free(tmp);
}

static void island_wstat_free(void)
{
   for (unsigned k = 0; k < island_wstat_list.count; k++)
      free(island_wstat_list.items[k]);
   ACLEAR(island_wstat_list);
   if (island_wstats != NULL) {
      hash_free(island_wstats);
      island_wstats = NULL;
   }
}


typedef struct {
   rt_island_sig_t      *src_s;
   island_target_spec_t *targets;
   uint32_t              n_targets;
   island_alias_spec_t  *aliases;
   uint32_t              n_aliases;
   bool                  rejected;
   bool                  pub;   // RT_ISIG_DIRECT_PUB
} hier_cand_t;

typedef struct {
   uint32_t cand_idx;
   uint32_t dst_off;
   uint32_t len;
} hier_dst_slice_t;

static int hier_cmp_dst_slice(const void *a, const void *b)
{
   const hier_dst_slice_t *x = a;
   const hier_dst_slice_t *y = b;
   if (x->dst_off != y->dst_off)
      return x->dst_off < y->dst_off ? -1 : 1;
   if (x->len != y->len)
      return x->len < y->len ? -1 : 1;
   return 0;
}

// Verify that every sliced target dst_s is 100% covered by disjoint
// surviving direct-link slices (no gaps, no overlaps). Rejects offending
// candidates to a fixed point.
static void hier_validate_slice_coverage(hier_cand_t *cands, unsigned n_cands)
{
   bool changed = true;
   while (changed) {
      changed = false;
      typedef A(hier_dst_slice_t) slice_vec_t;
      hash_t *dst_map = hash_new(64);
      A(rt_island_sig_t *) dst_keys = AINIT;
      A(slice_vec_t *) dst_vecs = AINIT;

      for (unsigned c = 0; c < n_cands; c++) {
         const hier_cand_t *hc = &(cands[c]);
         if (hc->rejected || hc->pub)
            continue;
         for (uint32_t t = 0; t < hc->n_targets; t++) {
            rt_island_sig_t *dst_s = hc->targets[t].dst_s;
            slice_vec_t *v = hash_get(dst_map, dst_s);
            if (v == NULL) {
               v = xcalloc(sizeof(slice_vec_t));
               hash_put(dst_map, dst_s, v);
               APUSH(dst_keys, dst_s);
               APUSH(dst_vecs, v);
            }
            APUSH(*v, ((hier_dst_slice_t){
               .cand_idx = c,
               .dst_off  = hc->targets[t].dst_off,
               .len      = hc->targets[t].len,
            }));
         }
      }

      for (unsigned k = 0; k < dst_keys.count; k++) {
         const rt_island_sig_t *dst_s = dst_keys.items[k];
         slice_vec_t *v = dst_vecs.items[k];
         const uint32_t dst_tot = dst_s->width * dst_s->nelems;
         if (v->count == 1 && v->items[0].dst_off == 0
             && v->items[0].len == dst_tot)
            continue;
         qsort(v->items, v->count, sizeof(hier_dst_slice_t),
               hier_cmp_dst_slice);
         uint32_t pos = 0;
         bool ok = true;
         for (unsigned j = 0; j < v->count; j++) {
            if (v->items[j].dst_off != pos) {
               ok = false;
               break;
            }
            pos += v->items[j].len;
         }
         if (!ok || pos != dst_tot) {
            for (unsigned j = 0; j < v->count; j++) {
               hier_cand_t *hc = &(cands[v->items[j].cand_idx]);
               if (!hc->rejected) {
                  hc->rejected = true;
                  changed = true;
                  if (unlikely(island_wstats_on))
                     island_wstat_note(hc->src_s, WR_READER_OFFSET);
               }
            }
         }
      }

      for (unsigned k = 0; k < dst_vecs.count; k++) {
         ACLEAR(*dst_vecs.items[k]);
         free(dst_vecs.items[k]);
      }
      ACLEAR(dst_vecs);
      ACLEAR(dst_keys);
      hash_free(dst_map);
   }
}

typedef struct {
   uint32_t dst_isl;
   uint32_t cand_idx;
} hier_comb_edge_t;

typedef struct {
   uint32_t node;
   uint32_t edge_idx;
} hier_dfs_frame_t;

static uint32_t hier_uf_find(uint32_t *parent, uint32_t x)
{
   while (parent[x] != x) {
      parent[x] = parent[parent[x]];
      x = parent[x];
   }
   return x;
}

static void hier_uf_union(uint32_t *parent, uint32_t *sz,
                          uint32_t a, uint32_t b)
{
   uint32_t ra = hier_uf_find(parent, a);
   uint32_t rb = hier_uf_find(parent, b);
   if (ra == rb)
      return;
   if (sz[ra] < sz[rb]) {
      uint32_t tmp = ra;
      ra = rb;
      rb = tmp;
   }
   parent[rb] = ra;
   sz[ra] += sz[rb];
}

static uint32_t *hier_topo_rank = NULL;

static int hier_cmp_island_topo(const void *a, const void *b)
{
   const rt_island_t *ia = *(const rt_island_t *const *)a;
   const rt_island_t *ib = *(const rt_island_t *const *)b;
   const uint32_t ra = hier_topo_rank[ia->isl_id];
   const uint32_t rb = hier_topo_rank[ib->isl_id];
   if (ra < rb) return -1;
   if (ra > rb) return 1;
   return 0;
}

typedef struct {
   rt_signal_t *clk_sig;
   int32_t      clk_sig_offset;
   rt_signal_t *rst_sig;
   int32_t      rst_sig_offset;
   bool         clk_posedge;
   bool         rst_posedge;
   uint8_t      edge_flags;
} sdom_key_t;

static uint32_t sdom_key_hash(const void *key)
{
   const sdom_key_t *k = key;
   uint32_t h = mix_bits_64((uintptr_t)k->clk_sig);
   h ^= mix_bits_64((uint64_t)(uint32_t)k->clk_sig_offset);
   h ^= mix_bits_64((uintptr_t)k->rst_sig);
   h ^= mix_bits_64((uint64_t)(uint32_t)k->rst_sig_offset);
   h ^= (k->clk_posedge ? 1u : 0u) | (k->rst_posedge ? 2u : 0u)
      | ((uint32_t)k->edge_flags << 2);
   return h;
}

static bool sdom_key_cmp(const void *a, const void *b)
{
   const sdom_key_t *ka = a, *kb = b;
   return ka->clk_sig == kb->clk_sig
      && ka->clk_sig_offset == kb->clk_sig_offset
      && ka->rst_sig == kb->rst_sig
      && ka->rst_sig_offset == kb->rst_sig_offset
      && ka->clk_posedge == kb->clk_posedge
      && ka->rst_posedge == kb->rst_posedge
      && ka->edge_flags == kb->edge_flags;
}

// Clock copies.  A clock gating cell model is often assign clk_out =
// clk_in, instantiated thousands of times: every edge of the clock then
// wakes the clock watch of every domain clocked by a copy.  The copies of
// one clock (and the copies of those) are SV islands that compute the
// same value from it in the same delta cycle, and plain port connections
// below an island output change with it, so the domains clocked by any of
// them are grouped into super-domains watching the output of one of the
// copies, the group's leader: an edge of the leader's output is an edge of
// every copy, seen when the leader's output changes, which is in the same
// delta cycle as the other copies' outputs change, and the domains are
// sampled after the islands have settled, as with a watch on each copy.
// The copies are still evaluated and published as before, so every other
// reader sees the same values at the same time.  The top-level copies of a
// group read the same signal through the same number of port connections.
// A force, deposit or VPI write of any signal between that signal and a
// domain can make a copy differ from the leader: the group's super-domains
// are then dissolved into domains watching their own clocks again
// (island_clk_copy_break) before the write takes effect.

typedef struct {
   rt_island_t     *isl;
   uint32_t         src;
   uint32_t         dst;
   uint32_t         tries;
   // Kept: where island_clk_fanout writes
   rt_island_sig_t *so;
   uint64_t        *si_a, *si_b;   // b NULL for two-state
   uint64_t        *so_a, *so_b;
   rt_tap_fn_t      tap_fn;         // Waveform tap of a pruned output
   void            *tap_user;
} island_clk_member_t;

typedef struct _island_clk_group {
   A(rt_super_domain_t *) sds;
   bool                   broken;
   rt_island_t           *leader;     // Island of the leader copy
   uint32_t               leader_dst;
   A(island_clk_member_t) members;    // Exclusive copies the leader can keep
   A(island_clk_member_t) kept;       // Those it keeps: inputs unwatched
   bool                   elided;     // RT_ISIG_CLK_FANOUT is set
   struct _island_clk_group *next_fanout;   // Of the same leader island
} island_clk_group_t;

typedef struct _island_clk_copy {
   const rt_signal_t       *sig;      // A signal of the group
   int32_t                  off;
   rt_signal_t             *canon;    // Domain clock: the leader's output
   int32_t                  canon_off;
   island_clk_group_t      *group;
   struct _island_clk_copy *next;     // Other bits of the same signal
} island_clk_copy_t;

typedef struct {
   const rt_signal_t *sig;
   int32_t            off;
   uint32_t           hops;
} island_bit_key_t;

typedef A(island_bit_key_t) island_bit_list_t;

typedef struct {
   island_bit_key_t   dkey;     // Output bit (hops 0)
   rt_island_sig_t   *dst;
   rt_island_sig_t   *src;
   bool               exclusive;
   island_bit_key_t   root;     // Driver of the chain and port hops to it
   island_bit_list_t  path;     // Port signals up to the parent or root
   int32_t            parent;   // Copy whose output feeds our input
   int32_t            group;
   int8_t             valid;    // -1 unknown
} island_clk_cand_t;

typedef struct {
   int32_t            leader;
   uint32_t           ndoms;
   island_clk_group_t *group;
} island_clk_grp_tmp_t;

typedef struct {
   rt_island_domain_t *dom;
   int32_t             group;
   island_bit_list_t   path;
} island_clk_dom_tmp_t;

static uint32_t island_bit_key_hash(const void *key)
{
   const island_bit_key_t *k = key;
   return mix_bits_64((uintptr_t)k->sig)
      ^ mix_bits_64(((uint64_t)k->hops << 32) | (uint32_t)k->off);
}

static bool island_bit_key_cmp(const void *a, const void *b)
{
   const island_bit_key_t *ka = a, *kb = b;
   return ka->sig == kb->sig && ka->off == kb->off && ka->hops == kb->hops;
}

static bool island_clk_copy_dst_ok(const rt_island_mgr_t *mgr,
                                   const rt_island_sig_t *d)
{
   if (d->sig == NULL || d->width != 1 || d->nelems != 1
       || (d->flags & (RT_ISIG_FF_WRITTEN | RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9
                       | RT_ISIG_SPARSE_RAM))
       || !(d->flags & RT_ISIG_COMB_WRITTEN)
       || d->next_owner != NULL || hash_get(mgr->sig_map, d->sig) != d)
      return false;

   const rt_signal_t *sig = d->sig;
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
      if (!island_nexus_overlaps_sig(nx, d))
         continue;
      if (nx->n_sources != 0 || (nx->flags & (NET_F_FORCED | NET_F_INOUT)))
         return false;
   }
   return true;
}

// Follows the plain port connection that drives bit KEY up to its source
static bool island_port_up(island_bit_key_t *key)
{
   const rt_signal_t *sig = key->sig;
   if (sig->shared.flags & SIG_F_PACKED)
      return false;
   const rt_nexus_t *n = island_wstat_nexus_at(sig, (uint32_t)key->off);
   if (n == NULL || n->n_sources != 1 || n->sources.tag != SOURCE_PORT
       || (n->flags & (NET_F_FORCED | NET_F_INOUT)))
      return false;
   if (sig->resolution != NULL && !(n->flags & NET_F_R_IDENT))
      return false;
   const rt_nexus_t *in = n->sources.u.port.input;
   if (in == NULL || in->signal == NULL || in->size != n->size
       || in->width != n->width || n->size == 0
       || (in->signal->shared.flags & SIG_F_PACKED))
      return false;
   const int32_t n_lo = (int32_t)(n->offset / n->size);
   const int32_t in_lo = (int32_t)(in->offset / in->size);
   key->sig = in->signal;
   key->off = in_lo + (key->off - n_lo);
   key->hops++;
   return true;
}

static bool island_clk_same_value(const rt_model_t *m,
                                  const island_bit_key_t *a,
                                  const island_bit_key_t *b)
{
   // The edge detection starts from the last value of a signal with an
   // init event (island_initial_prev_sv_bit)
   const uint8_t cur = island_read_sv_bit(a->sig, a->off);
   const uint8_t last = island_read_last_sv_bit(a->sig, a->off);
   return cur == island_read_sv_bit(b->sig, b->off)
      && last == island_read_last_sv_bit(b->sig, b->off)
      && (cur == last || rt_model_has_init_event(m, a->sig)
          == rt_model_has_init_event(m, b->sig));
}

static island_clk_copy_t *island_clk_copy_get(rt_island_mgr_t *mgr,
                                              const island_bit_key_t *k,
                                              island_clk_group_t *g)
{
   for (island_clk_copy_t *e = hash_get(mgr->clk_copy_map, k->sig);
        e != NULL; e = e->next) {
      if (e->off == k->off)
         return e->group == g ? e : NULL;
   }

   island_clk_copy_t *e = xcalloc(sizeof(island_clk_copy_t));
   e->sig   = k->sig;
   e->off   = k->off;
   e->group = g;
   e->next  = hash_get(mgr->clk_copy_map, k->sig);
   hash_put(mgr->clk_copy_map, k->sig, e);

   // Forces, deposits and VPI writes of the signal go through
   // island_clk_copy_break
   rt_signal_t *sig = (rt_signal_t *)k->sig;
   sig->shared.flags |= SIG_F_ISLAND;
   sig->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);
   return e;
}

static int8_t island_clk_cand_valid(const rt_model_t *m,
                                    island_clk_cand_t *cands,
                                    const island_clk_grp_tmp_t *grps,
                                    uint32_t i)
{
   island_clk_cand_t *c = &(cands[i]);
   if (c->valid >= 0)
      return c->valid;
   c->valid = 0;   // Also ends a loop of copies
   if (c->group < 0 || grps[c->group].leader < 0)
      return 0;
   if (c->parent >= 0 && !island_clk_cand_valid(m, cands, grps, c->parent))
      return 0;
   const island_clk_cand_t *lc = &(cands[grps[c->group].leader]);
   c->valid = island_clk_same_value(m, &(c->dkey), &(lc->dkey));
   return c->valid;
}

// An SV island with speculative variants can lead or be kept: they use
// the four-state layout, so the words the leader reads and writes are the
// same in every mode (island_clk_fanout keeps a "$a" member's mode right)
static inline bool island_clk_spec_ok(const rt_island_t *isl)
{
   return isl->spec == NULL || isl->spec->sv;
}

// A copy whose island need not run when its input changes: the leader of
// its group keeps its input and output equal to the leader's
static bool island_clk_elidable(const rt_island_sig_t *src,
                                const rt_island_sig_t *dst)
{
   const rt_island_t *isl = dst->isl;
   return !isl->is_vhdl && src->watch != NULL
      && !(src->flags & (RT_ISIG_DIRECT_LINK | RT_ISIG_STD_LOGIC9))
      && !(dst->flags & (RT_ISIG_DIRECT_LINK | RT_ISIG_CLK_FANOUT))
      && dst->ext_write_watch == NULL
      && (dst->flags & RT_ISIG_OUT) && island_clk_spec_ok(isl);
}

// Removes S from the targets of the RT_ISIG_DIRECT_PUB source that feeds
// it, before island_activate_direct_pub
static void island_unpub_target(rt_island_mgr_t *mgr, rt_island_sig_t *s)
{
   for (rt_island_sig_t *o = hash_get(mgr->sig_map, s->sig); o != NULL;
        o = o->next_owner) {
      if (!(o->flags & RT_ISIG_DIRECT_PUB))
         continue;
      for (uint32_t t = 0; t < o->n_direct_targets; t++) {
         if (o->direct_targets[t] == s) {
            o->direct_targets[t] = o->direct_targets[--o->n_direct_targets];
            if (o->n_direct_targets == 0)
               o->flags &= ~RT_ISIG_DIRECT_PUB;   // A plain output again
            break;
         }
      }
   }
}

static void island_build_clk_copies(rt_island_mgr_t *mgr)
{
   const char *env = getenv("NVC_ISLAND_CLK_COPY");
   if (env != NULL && atoi(env) == 0)
      return;

   A(island_clk_cand_t) cands = AINIT;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->is_vhdl || isl->n_copies == 0)
         continue;
      for (uint32_t c = 0; c < isl->n_copies; c++) {
         rt_island_sig_t *d = &(isl->sigs[isl->copies[c].dst]);
         const rt_island_sig_t *s = &(isl->sigs[isl->copies[c].src]);
         if (!island_clk_copy_dst_ok(mgr, d) || s->sig == NULL
             || s->width != 1 || s->nelems != 1
             || ((s->flags ^ d->flags) & RT_ISIG_TWO_STATE))
            continue;
         APUSH(cands, ((island_clk_cand_t){
                  .dkey   = { d->sig, d->sig_offset, 0 },
                  .root   = { s->sig, s->sig_offset, 0 },
                  .dst    = d,
                  .src    = (rt_island_sig_t *)s,
                  .exclusive = isl->copies[c].exclusive,
                  .parent = -1,
                  .group  = -1,
                  .valid  = -1,
               }));
      }
   }

   const uint32_t n = cands.count;
   if (n == 0) {
      ACLEAR(cands);
      return;
   }

   ghash_t *by_dst = ghash_new(n * 2, island_bit_key_hash, island_bit_key_cmp);
   for (uint32_t i = 0; i < n; i++)
      ghash_put(by_dst, &(cands.items[i].dkey), &(cands.items[i]));

   // Each input up to the output of another copy or to its driver
   for (uint32_t i = 0; i < n; i++) {
      island_clk_cand_t *c = &(cands.items[i]);
      island_bit_key_t key = c->root;
      for (unsigned depth = 0; depth < 64; depth++) {
         const island_bit_key_t probe = { key.sig, key.off, 0 };
         island_clk_cand_t *p = ghash_get(by_dst, &probe);
         if (p != NULL && p != c) {
            c->parent = p - cands.items;
            break;
         }
         island_bit_key_t up = key;
         if (!island_port_up(&up)) {
            c->root = key;
            break;
         }
         APUSH(c->path, ((island_bit_key_t){ key.sig, key.off, 0 }));
         key = up;
      }
   }

   // The top-level copies that read the same driver through the same
   // number of port connections and everything below them
   ghash_t *by_root = ghash_new(n * 2, island_bit_key_hash, island_bit_key_cmp);
   A(island_clk_grp_tmp_t) grps = AINIT;
   for (uint32_t i = 0; i < n; i++) {
      int32_t t = i;
      for (uint32_t depth = 0; cands.items[t].parent >= 0 && depth <= n; depth++)
         t = cands.items[t].parent;
      if (cands.items[t].parent >= 0)
         continue;   // A loop of copies
      island_clk_cand_t *tc = &(cands.items[t]);
      void *gp = ghash_get(by_root, &(tc->root));
      int32_t gi;
      if (gp == NULL) {
         gi = grps.count;
         APUSH(grps, ((island_clk_grp_tmp_t){ .leader = -1 }));
         ghash_put(by_root, &(tc->root), (void *)(uintptr_t)(gi + 1));
      }
      else
         gi = (uintptr_t)gp - 1;
      cands.items[i].group = gi;
      if (grps.items[gi].leader < 0 && t == (int32_t)i
          && !(tc->dst->flags & RT_ISIG_DIRECT_LINK))
         grps.items[gi].leader = i;   // Its output is published
   }

   for (uint32_t i = 0; i < n; i++)
      island_clk_cand_valid(mgr->model, cands.items, grps.items, i);

   // The SV domains clocked by a copy, through plain port connections
   A(island_clk_dom_tmp_t) doms = AINIT;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         rt_island_domain_t *dom = &(isl->domains[d]);
         if (dom->ff_handle == JIT_HANDLE_INVALID
             || (dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT
                                    | RT_IEDGE_RST_LEVEL)))
            continue;
         const rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
         if (cs->sig == NULL)
            continue;
         island_clk_dom_tmp_t dt = { .dom = dom, .group = -1 };
         island_bit_key_t key = { cs->sig, dom_clk_off(dom, cs), 0 };
         const island_bit_key_t clk = key;
         for (unsigned depth = 0; depth < 64; depth++) {
            island_clk_cand_t *p = ghash_get(by_dst, &key);
            if (p != NULL) {
               if (p->valid > 0) {
                  const island_clk_cand_t *lc =
                     &(cands.items[grps.items[p->group].leader]);
                  if (island_clk_same_value(mgr->model, &clk, &(lc->dkey)))
                     dt.group = p->group;
               }
               break;
            }
            APUSH(dt.path, key);
            if (!island_port_up(&key))
               break;
            key.hops = 0;
         }
         if (dt.group >= 0) {
            grps.items[dt.group].ndoms++;
            APUSH(doms, dt);
         }
         else
            ACLEAR(dt.path);
      }
   }

   // Groups clocking two domains or more: super-domains are made of two
   uint32_t n_grouped = 0, n_doms = 0, n_groups = 0;
   for (unsigned i = 0; i < grps.count; i++) {
      if (grps.items[i].ndoms < 2)
         continue;
      grps.items[i].group = xcalloc(sizeof(island_clk_group_t));
      APUSH(mgr->clk_groups, grps.items[i].group);
      n_groups++;
      if (mgr->clk_copy_map == NULL)
         mgr->clk_copy_map = hash_new(256);
   }

   const bool elide = island_direct_pub_on;   // Also off with threads
   for (uint32_t i = 0; i < n; i++) {
      island_clk_cand_t *c = &(cands.items[i]);
      if (c->valid > 0 && grps.items[c->group].group != NULL) {
         island_clk_group_t *g = grps.items[c->group].group;
         island_clk_copy_get(mgr, &(c->dkey), g);
         for (unsigned k = 0; k < c->path.count; k++)
            island_clk_copy_get(mgr, &(c->path.items[k]), g);
         n_grouped++;

         const island_clk_cand_t *lc =
            &(cands.items[grps.items[c->group].leader]);
         if (elide && c == lc && !(c->src->flags & RT_ISIG_DIRECT_LINK)
             && island_clk_spec_ok(c->dst->isl)) {
            g->leader = c->dst->isl;
            g->leader_dst = c->dst->sig_idx;
         }
         else if (elide && c != lc && island_clk_elidable(c->src, c->dst)
                  && c->exclusive && !(lc->src->flags & RT_ISIG_DIRECT_LINK))
            APUSH(g->members, ((island_clk_member_t){
                     .isl = c->dst->isl,
                     .src = c->src->sig_idx,
                     .dst = c->dst->sig_idx,
                  }));
      }
      ACLEAR(c->path);
   }

   for (unsigned i = 0; i < mgr->clk_groups.count; i++) {
      island_clk_group_t *g = mgr->clk_groups.items[i];
      if (g->leader == NULL || g->members.count == 0) {
         ACLEAR(g->members);
         continue;
      }
      // The members keep their input watches through time zero
      // (island_activate_clk_elide); not fed by a published source
      for (unsigned k = 0; k < g->members.count; k++) {
         const island_clk_member_t *mb = &(g->members.items[k]);
         island_unpub_target(mgr, &(mb->isl->sigs[mb->src]));
      }
      // A member whose output is a published source must run for its
      // other readers; one that only fed other members is plain again
      unsigned keep = 0;
      for (unsigned k = 0; k < g->members.count; k++) {
         const island_clk_member_t *mb = &(g->members.items[k]);
         rt_island_sig_t *so = &(mb->isl->sigs[mb->dst]);
         if (so->flags & RT_ISIG_DIRECT_PUB)
            continue;
         g->members.items[keep++] = *mb;
      }
      g->members.count = keep;
      if (keep > 0)
         mgr->clk_elide_pending = true;
   }

   for (unsigned i = 0; i < doms.count; i++) {
      island_clk_dom_tmp_t *dt = &(doms.items[i]);
      island_clk_group_t *g = grps.items[dt->group].group;
      if (g != NULL) {
         const island_clk_cand_t *lc =
            &(cands.items[grps.items[dt->group].leader]);
         const rt_island_sig_t *cs = &(dt->dom->isl->sigs[dt->dom->clk_sig_idx]);
         const island_bit_key_t clk = { cs->sig, dom_clk_off(dt->dom, cs), 0 };
         for (unsigned k = 0; k < dt->path.count; k++)
            island_clk_copy_get(mgr, &(dt->path.items[k]), g);
         island_clk_copy_t *e = island_clk_copy_get(mgr, &clk, g);
         if (e != NULL) {
            e->canon = lc->dst->sig;
            e->canon_off = lc->dst->sig_offset;
            n_doms++;
         }
      }
      ACLEAR(dt->path);
   }

   if (opt_get_int(OPT_DUMP_ISLANDS)) {
      uint32_t n_members = 0;
      for (unsigned i = 0; i < mgr->clk_groups.count; i++)
         n_members += mgr->clk_groups.items[i]->members.count;
      fprintf(stderr, "ISLAND_CLK_COPY: copies=%u grouped=%u groups=%u "
              "domains=%u kept=%u\n", n, n_grouped, n_groups, n_doms,
              n_members);
   }

   ACLEAR(doms);
   ACLEAR(grps);
   ghash_free(by_root);
   ghash_free(by_dst);
   ACLEAR(cands);
}

static const island_clk_copy_t *island_clk_copy_find(
   const rt_island_mgr_t *mgr, const rt_signal_t *sig, int32_t off)
{
   if (likely(mgr->clk_copy_map == NULL))
      return NULL;
   for (const island_clk_copy_t *e = hash_get(mgr->clk_copy_map, sig);
        e != NULL; e = e->next) {
      if (e->off == off)
         return e->group->broken || e->canon == NULL ? NULL : e;
   }
   return NULL;
}

static void island_clk_unelide(rt_island_mgr_t *mgr, island_clk_group_t *g);

static void island_clk_group_dissolve(rt_island_mgr_t *mgr,
                                      island_clk_group_t *g)
{
   g->broken = true;
   island_clk_unelide(mgr, g);
   ACLEAR(g->members);
   for (unsigned i = 0; i < g->sds.count; i++) {
      rt_super_domain_t *sd = g->sds.items[i];
      for (uint32_t d = 0; d < sd->n_doms; d++) {
         rt_island_domain_t *dom = sd->doms[d];
         dom->super_dom = NULL;
         dom->prev_clk = sd->prev_clk;
         dom->prev_rst = sd->prev_rst;
         dom->reset_clk_edge = sd->reset_clk_edge;
         dom->reset_rst_edge = sd->reset_rst_edge;
         island_dom_add_watches(mgr->model, dom);
         if (sd->in_sample_q)
            island_dom_enqueue_sample(mgr, dom);
         if (sd->in_commit_q && !dom->in_commit_q) {
            dom->in_commit_q = true;
            APUSH(mgr->ff_commit_q, dom);
         }
      }
      // An edge seen before the break whose callback is still to run
      // samples the domains as it would have (island_sdom_hit)
      const bool pending =
         (sd->clk_watch != NULL && sd->clk_watch->wakeable.pending)
         || (sd->rst_watch != NULL && sd->rst_watch->wakeable.pending);
      sd->n_orphans = pending ? sd->n_doms : 0;
      sd->n_doms = 0;
      if (!pending) {
         if (sd->clk_watch != NULL)
            watch_free(mgr->model, sd->clk_watch);
         if (sd->rst_watch != NULL)
            watch_free(mgr->model, sd->rst_watch);
         sd->clk_watch = sd->rst_watch = NULL;
      }
   }
}

// The copies of a group whose island only copies their input (the
// exclusive members) stop watching it after time zero: the leader, which
// runs when they would, writes the new value into their inputs and outputs
// and publishes the outputs (island_clk_fanout), so they publish in the
// same delta cycle as before (in the leader's pass) and their islands stay
// consistent if something else makes them run.  An output nothing reads
// any more is pruned: it is synced from the island state on demand.
static inline uint64_t *island_sig_word(rt_island_t *isl,
                                        const rt_island_sig_t *s, bool b)
{
   return (uint64_t *)(isl->state + (b ? s->b_off : s->a_off));
}

static bool island_clk_member_ready(const island_clk_group_t *g,
                                    const island_clk_member_t *mb)
{
   const rt_island_t *isl = mb->isl;
   if (isl->dirty || isl->in_defer_dirty || isl->has_dirty_inputs
       || isl->in_dirty_list)
      return false;
   return true;
}

static bool island_clk_member_same(island_clk_group_t *g,
                                   island_clk_member_t *mb)
{
   rt_island_t *l = g->leader;
   const rt_island_sig_t *ls = &(l->sigs[g->leader_dst]);
   const rt_island_sig_t *si = &(mb->isl->sigs[mb->src]);
   const rt_island_sig_t *so = &(mb->isl->sigs[mb->dst]);
   const bool two = !!(ls->flags & RT_ISIG_TWO_STATE);
   const uint64_t a = *island_sig_word(l, ls, false) & 1u;
   if ((*island_sig_word(mb->isl, si, false) & 1u) != a
       || (*island_sig_word(mb->isl, so, false) & 1u) != a)
      return false;
   if (two)
      return true;
   const uint64_t b = *island_sig_word(l, ls, true) & 1u;
   return (*island_sig_word(mb->isl, si, true) & 1u) == b
      && (*island_sig_word(mb->isl, so, true) & 1u) == b;
}

// A tap watch (watch_set_tap) of a single bit signal is the only observer
// of the signal's nexuses: the output can stay pruned, with the island
// delivering each change to the tap
static void island_unprune_sig(rt_island_mgr_t *mgr, rt_island_sig_t *s);

// Something else needs the kernel signal of a tapped output
static void island_untap_sig(rt_island_mgr_t *mgr, const rt_island_sig_t *s)
{
   for (unsigned i = 0; i < mgr->clk_groups.count; i++) {
      island_clk_group_t *g = mgr->clk_groups.items[i];
      for (unsigned k = 0; k < g->kept.count; k++) {
         island_clk_member_t *mb = &(g->kept.items[k]);
         if (mb->tap_fn != NULL && mb->so == s) {
            mb->tap_fn = NULL;
            mgr->n_taps--;
         }
      }
   }
}

static bool island_sole_tap(const rt_island_sig_t *so, rt_tap_fn_t *fn,
                            void **user)
{
   rt_signal_t *sig = so->sig;
   if (so->width != 1 || so->nelems != 1 || so->sig_offset != 0
       || signal_width(sig) != 1 || opt_get_int(OPT_SIM_THREADS) > 1)
      return false;

   rt_watch_t *tap = NULL;
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t ni = 0; ni < sig->n_nexus; ni++, nx = nx->chain) {
      if (nx->outputs != NULL || (nx->flags & NET_F_FORCED))
         return false;
      else if (nx->pending == NULL)
         continue;
      else if (pointer_tag(nx->pending) == 1) {
         rt_wakeable_t *w = untag_pointer(nx->pending, rt_wakeable_t);
         if (w->kind != W_WATCH || tap != NULL)
            return false;
         tap = container_of(w, rt_watch_t, wakeable);
      }
      else {
         const rt_pending_t *p = untag_pointer(nx->pending, rt_pending_t);
         for (unsigned i = 0; i < p->count; i++) {
            rt_wakeable_t *w = p->wake[i];
            if (w == NULL)
               continue;
            else if (w->kind != W_WATCH || tap != NULL)
               return false;
            tap = container_of(w, rt_watch_t, wakeable);
         }
      }
   }

   const rt_watch_t *tw;
   if (tap == NULL || tap->next_slot != 1 || tap->signals[0] != sig
       || tap->wakeable.zombie
       || !model_get_tap(so->isl->model, sig, &tw, fn, user) || tw != tap)
      return false;

   return true;
}

static void island_activate_clk_elide(rt_island_mgr_t *mgr)
{
   // Tried once per time step: a member waits for a quiet delta cycle
   const uint64_t now = model_now(mgr->model, NULL);
   if (now == 0 || now == mgr->clk_elide_tried)
      return;
   mgr->clk_elide_tried = now;

   mgr->clk_elide_pending = false;
   for (unsigned i = 0; i < mgr->clk_groups.count; i++) {
      island_clk_group_t *g = mgr->clk_groups.items[i];
      if (g->broken || g->members.count == 0)
         continue;

      rt_island_sig_t *ls = &(g->leader->sigs[g->leader_dst]);
      if (!island_sig_published(ls->flags) || (ls->flags & RT_ISIG_PRUNED)
          || g->leader->has_forces) {
         ACLEAR(g->members);
         continue;
      }

      unsigned wait = 0;
      for (unsigned k = 0; k < g->members.count; k++) {
         island_clk_member_t *mb = &(g->members.items[k]);
         rt_island_sig_t *si = &(mb->isl->sigs[mb->src]);
         rt_island_sig_t *so = &(mb->isl->sigs[mb->dst]);
         if (si->watch == NULL || mb->isl->has_forces
             || (so->flags & RT_ISIG_DIRECT_LINK)
             || ((so->flags ^ ls->flags) & RT_ISIG_TWO_STATE))
            continue;   // Stays as it is
         else if (!island_clk_member_ready(g, mb)
                  || !island_clk_member_same(g, mb)) {
            if (++mb->tries < 16)
               g->members.items[wait++] = *mb;
            continue;
         }

         watch_free(mgr->model, si->watch);
         si->watch = NULL;

         if (mgr->fast && (so->flags & RT_ISIG_SOLE_OWNER)
             && !(so->flags & RT_ISIG_PRUNED)
             && !(so->sig->shared.flags & (SIG_F_POLL_WATCHED
                                           | SIG_F_EXT_READ))) {
            bool obs = false;
            const rt_nexus_t *nx = &(so->sig->nexus);
            for (uint32_t ni = 0; ni < so->sig->n_nexus; ni++, nx = nx->chain) {
               if (island_nexus_overlaps_sig(nx, so)
                   && (nx->outputs != NULL || nx->pending != NULL
                       || (nx->flags & NET_F_FORCED)))
                  obs = true;
            }
            if (!obs) {
               so->flags &= ~(RT_ISIG_OBSERVED | RT_ISIG_LAST_OUT_VALID);
               so->flags |= RT_ISIG_PRUNED;
               so->sig->shared.flags &= ~SIG_F_OBSERVED;
            }
            else if (island_sole_tap(so, &mb->tap_fn, &mb->tap_user)) {
               so->flags &= ~(RT_ISIG_OBSERVED | RT_ISIG_LAST_OUT_VALID);
               so->flags |= RT_ISIG_PRUNED;
               so->sig->shared.flags &= ~SIG_F_OBSERVED;
               mgr->n_taps++;
               mgr->n_taps_made++;
            }
         }
         const bool two = !!(so->flags & RT_ISIG_TWO_STATE);
         mb->so   = so;
         mb->si_a = island_sig_word(mb->isl, si, false);
         mb->so_a = island_sig_word(mb->isl, so, false);
         mb->si_b = two ? NULL : island_sig_word(mb->isl, si, true);
         mb->so_b = two ? NULL : island_sig_word(mb->isl, so, true);
         APUSH(g->kept, *mb);
      }
      g->members.count = wait;
      if (wait > 0)
         mgr->clk_elide_pending = true;

      if (g->kept.count > 0 && !g->elided) {
         g->elided = true;
         ls->flags |= RT_ISIG_CLK_FANOUT;
         // An island can lead several groups (the copies of two clocks)
         g->next_fanout = g->leader->clk_fanout;
         g->leader->clk_fanout = g;
      }
   }
}

static void island_clk_fanout(rt_model_t *m, rt_island_t *isl,
                              const rt_island_sig_t *s)
{
   island_clk_group_t *g = isl->clk_fanout;
   while (g != NULL && g->leader_dst != s->sig_idx)
      g = g->next_fanout;
   assert(g != NULL && g->elided);
   const bool two = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t a = *island_sig_word(isl, s, false) & 1u;
   const uint64_t b = two ? 0 : *island_sig_word(isl, s, true) & 1u;
   const island_clk_member_t *mb = g->kept.items;
   for (unsigned k = 0; k < g->kept.count; k++, mb++) {
      if (*mb->so_a == a && (two || *mb->so_b == b))
         continue;
      *mb->si_a = a;
      *mb->so_a = a;
      if (!two) {
         *mb->si_b = b;
         *mb->so_b = b;
         // As an input sync would: a "$a" member runs "$ah" when it next
         // runs, and a sweep switches it back once the value is 0/1
         if (b != 0 && (mb->isl->spec_sv & RT_ISLAND_SPEC_SV_A))
            island_spec_sv_unclean_in(mb->isl);
      }
      if (mb->tap_fn != NULL)
         (*mb->tap_fn)(mb->tap_user, (unsigned)(a | (b << 1)));
      else if (!(mb->so->flags & RT_ISIG_PRUNED))
         island_sync_out_sig(m, mb->isl, mb->so);
   }
}

static void island_clk_unelide(rt_island_mgr_t *mgr, island_clk_group_t *g)
{
   if (!g->elided)
      return;
   g->elided = false;
   g->members.count = 0;   // Not tried again
   g->leader->sigs[g->leader_dst].flags &= ~RT_ISIG_CLK_FANOUT;
   for (island_clk_group_t **p = &(g->leader->clk_fanout); *p != NULL;
        p = &((*p)->next_fanout)) {
      if (*p == g) {
         *p = g->next_fanout;
         break;
      }
   }
   g->next_fanout = NULL;
   rt_model_t *m = mgr->model;
   for (unsigned k = 0; k < g->kept.count; k++) {
      island_clk_member_t *mb = &(g->kept.items[k]);
      if (mb->tap_fn != NULL) {
         // The tap watch is woken by the kernel signal again
         mb->tap_fn = NULL;
         mgr->n_taps--;
         island_unprune_sig(mgr, mb->so);
      }
      rt_island_sig_t *si = &(mb->isl->sigs[mb->src]);
      assert(si->watch == NULL);
      si->watch = watch_new(m, island_input_watch_cb, si, WATCH_EVENT, 1);
      watch_set_inline_island(si->watch, true);
      if (si->sig->shared.flags & SIG_F_PACKED)
         model_set_event_cb(m, si->sig, 0, 1, si->watch);
      else
         model_set_event_cb(m, si->sig, si->sig_offset,
                            (int)(si->width * si->nelems), si->watch);

      // A change of the input the leader has yet to see: the member runs
      // when the leader would have
      const uint64_t a = *island_sig_word(mb->isl, si, false) & 1u;
      const uint64_t b = (si->flags & RT_ISIG_TWO_STATE)
         ? 0 : *island_sig_word(mb->isl, si, true) & 1u;
      if (island_read_sv_bit(si->sig, si->sig_offset) != (a | (b << 1))) {
         const rt_island_t *l = g->leader;
         const bool defer = l->in_defer_dirty ? true
            : l->dirty ? false : model_blocking_update(m);
         rt_island_input_watch_inline(m, si, defer);
      }
   }
   ACLEAR(g->kept);
}

static void island_clk_copy_break(rt_island_mgr_t *mgr, const rt_signal_t *sig)
{
   if (likely(mgr->clk_copy_map == NULL))
      return;
   for (const island_clk_copy_t *e = hash_get(mgr->clk_copy_map, sig);
        e != NULL; e = e->next) {
      if (!e->group->broken)
         island_clk_group_dissolve(mgr, e->group);
   }
}

static void island_clk_copy_free(rt_island_mgr_t *mgr)
{
   if (mgr->clk_copy_map != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(mgr->clk_copy_map, &it, &key, &value); ) {
         for (island_clk_copy_t *e = value, *next; e != NULL; e = next) {
            next = e->next;
            free(e);
         }
      }
      hash_free(mgr->clk_copy_map);
   }
   if (opt_get_int(OPT_DUMP_ISLANDS) && mgr->clk_groups.count > 0) {
      uint32_t n_kept = 0, n_broken = 0, n_pruned = 0;
      for (unsigned i = 0; i < mgr->clk_groups.count; i++) {
         const island_clk_group_t *g = mgr->clk_groups.items[i];
         n_kept += g->kept.count;
         n_broken += g->broken;
         for (unsigned k = 0; k < g->kept.count; k++) {
            const island_clk_member_t *mb = &(g->kept.items[k]);
            n_pruned += !!(mb->isl->sigs[mb->dst].flags & RT_ISIG_PRUNED);
         }
      }
      fprintf(stderr, "ISLAND_CLK_COPY: kept=%u pruned=%u broken=%u "
              "taps=%u\n", n_kept, n_pruned, n_broken, mgr->n_taps_made);
   }
   mgr->n_taps = 0;
   for (unsigned i = 0; i < mgr->clk_groups.count; i++) {
      ACLEAR(mgr->clk_groups.items[i]->sds);
      ACLEAR(mgr->clk_groups.items[i]->members);
      ACLEAR(mgr->clk_groups.items[i]->kept);
      free(mgr->clk_groups.items[i]);
   }
   ACLEAR(mgr->clk_groups);
}

static void island_build_hier(rt_island_mgr_t *mgr)
{
   const uint32_t N = mgr->islands.count;
   if (N == 0)
      return;

   for (uint32_t i = 0; i < N; i++)
      mgr->islands.items[i]->isl_id = i;

   // 1. Discover candidate clean inter-island direct wires
   A(hier_cand_t) cands = AINIT;
   island_target_list_t tmp_cons = AINIT;
   island_sig_ptr_list_t tmp_pub_cons = AINIT;
   island_alias_list_t tmp_aliases = AINIT;

   for (uint32_t i = 0; i < N; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *src_s = &(isl->sigs[j]);
         if (!(src_s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN)))
            continue;
         bool pub = false;
         if (!island_check_direct_sig(src_s, &tmp_cons, &tmp_aliases)) {
            if (unlikely(island_wstats_on))
               island_wstat_note_fail(src_s, island_wire_why);
            if (!island_direct_pub_on
                || !island_check_direct_pub(src_s, &tmp_pub_cons))
               continue;
            tmp_aliases.count = 0;
            tmp_cons.count = 0;
            const uint32_t tot = src_s->width * src_s->nelems;
            for (unsigned p = 0; p < tmp_pub_cons.count; p++) {
               APUSH(tmp_cons, ((island_target_spec_t){
                  .dst_s    = tmp_pub_cons.items[p],
                  .src_off  = 0,
                  .dst_off  = 0,
                  .len      = tot,
                  .is_slice = false,
               }));
            }
            pub = true;
         }

         hier_cand_t c = {
            .src_s     = src_s,
            .targets   = xmalloc_array(tmp_cons.count,
                                       sizeof(island_target_spec_t)),
            .n_targets = tmp_cons.count,
            .aliases   = tmp_aliases.count > 0
               ? xmalloc_array(tmp_aliases.count, sizeof(island_alias_spec_t))
               : NULL,
            .n_aliases = tmp_aliases.count,
            .rejected  = false,
            .pub       = pub,
         };
         memcpy(c.targets, tmp_cons.items,
                tmp_cons.count * sizeof(island_target_spec_t));
         if (tmp_aliases.count > 0)
            memcpy(c.aliases, tmp_aliases.items,
                   tmp_aliases.count * sizeof(island_alias_spec_t));
         APUSH(cands, c);
      }
   }
   ACLEAR(tmp_cons);
   ACLEAR(tmp_pub_cons);
   ACLEAR(tmp_aliases);

   // 1b. Ensure every sliced target dst_s has full, non-overlapping coverage
   if (island_direct_slice_on)
      hier_validate_slice_coverage(cands.items, cands.count);

   // 2. Build combinational dependency graph & break any cycles.
   // Keep existing full (non-sliced) wires first, then single-source sliced
   // wires, then multi-source sliced wires, so adding sliced forwarding never
   // displaces a full direct wire (e.g. a control signal) into WR_CYCLE.
   uint32_t *comb_deg LOCAL = xcalloc_array(N, sizeof(uint32_t));
   uint32_t *cand_tier LOCAL = xcalloc_array(cands.count + 1u, sizeof(uint32_t));
   {
      hash_t *dst_cnt = hash_new(64);
      for (unsigned c = 0; c < cands.count; c++) {
         const hier_cand_t *hc = &(cands.items[c]);
         if (hc->rejected || hc->pub)
            continue;
         for (uint32_t t = 0; t < hc->n_targets; t++) {
            rt_island_sig_t *d = hc->targets[t].dst_s;
            uintptr_t n = (uintptr_t)hash_get(dst_cnt, d);
            hash_put(dst_cnt, d, (void *)(n + 1u));
         }
      }
      for (unsigned c = 0; c < cands.count; c++) {
         const hier_cand_t *hc = &(cands.items[c]);
         if (hc->rejected || hc->pub)
            continue;
         bool any_slice = false, any_multi = false;
         for (uint32_t t = 0; t < hc->n_targets; t++) {
            if (hc->targets[t].is_slice)
               any_slice = true;
            if ((uintptr_t)hash_get(dst_cnt, hc->targets[t].dst_s) > 1u)
               any_multi = true;
         }
         cand_tier[c] = any_multi ? 2u : (any_slice ? 1u : 0u);
      }
      hash_free(dst_cnt);
   }

   // The readers of a published source (RT_ISIG_DIRECT_PUB) run in the
   // next delta cycle like those of a kernel signal: no ordering edge and
   // no cluster, as without the wire
   for (unsigned c = 0; c < cands.count; c++) {
      const hier_cand_t *hc = &(cands.items[c]);
      if (hc->rejected || cand_tier[c] != 0
          || !(hc->src_s->flags & RT_ISIG_COMB_WRITTEN) || hc->pub)
         continue;
      const uint32_t u = hc->src_s->isl->isl_id;
      for (uint32_t t = 0; t < hc->n_targets; t++) {
         if (hc->targets[t].dst_s->flags & RT_ISIG_COMB_READ)
            comb_deg[u]++;
      }
   }

   hier_comb_edge_t **comb_adj LOCAL = xcalloc_array(N,
                                                     sizeof(hier_comb_edge_t *));
   uint32_t *comb_pos LOCAL = xcalloc_array(N, sizeof(uint32_t));
   for (uint32_t u = 0; u < N; u++) {
      if (comb_deg[u] > 0)
         comb_adj[u] = xmalloc_array(comb_deg[u], sizeof(hier_comb_edge_t));
   }

   for (unsigned c = 0; c < cands.count; c++) {
      const hier_cand_t *hc = &(cands.items[c]);
      if (hc->rejected || cand_tier[c] != 0
          || !(hc->src_s->flags & RT_ISIG_COMB_WRITTEN) || hc->pub)
         continue;
      const uint32_t u = hc->src_s->isl->isl_id;
      for (uint32_t t = 0; t < hc->n_targets; t++) {
         if (hc->targets[t].dst_s->flags & RT_ISIG_COMB_READ) {
            comb_adj[u][comb_pos[u]++] = (hier_comb_edge_t){
               .dst_isl  = hc->targets[t].dst_s->isl->isl_id,
               .cand_idx = c,
            };
         }
      }
   }

   uint8_t *color LOCAL = xcalloc_array(N, sizeof(uint8_t));
   uint32_t *post_order LOCAL = xmalloc_array(N, sizeof(uint32_t));
   uint32_t post_n = 0;
   A(hier_dfs_frame_t) dfs_stk = AINIT;

   for (uint32_t start = 0; start < N; start++) {
      if (color[start] != 0)
         continue;
      color[start] = 1;
      APUSH(dfs_stk, ((hier_dfs_frame_t){ .node = start, .edge_idx = 0 }));

      while (dfs_stk.count > 0) {
         hier_dfs_frame_t *top = &(dfs_stk.items[dfs_stk.count - 1]);
         const uint32_t u = top->node;
         if (top->edge_idx < comb_deg[u]) {
            const hier_comb_edge_t e = comb_adj[u][top->edge_idx++];
            const uint32_t v = e.dst_isl;
            if (color[v] == 1) {
               // A back edge closes a cycle in the island graph.  This is
               // usually not a combinational loop between signals: two
               // islands often feed each other through independent
               // paths.  SV islands keep the wire: the reader sits
               // earlier in the cluster order, so a change marks it dirty
               // again and island_eval_cluster() requeues the cluster for
               // the next pass, which is when the reader would have seen
               // the signal update otherwise.  A real loop then still
               // counts delta cycles.  VHDL islands keep the signal.
               hier_cand_t *hc = &(cands.items[e.cand_idx]);
               if (hc->src_s->isl->is_vhdl
                   || mgr->islands.items[v]->is_vhdl) {
                  hc->rejected = true;
                  if (unlikely(island_wstats_on))
                     island_wstat_note(hc->src_s, WR_CYCLE);
               }
            }
            else if (color[v] == 0) {
               color[v] = 1;
               APUSH(dfs_stk,
                     ((hier_dfs_frame_t){ .node = v, .edge_idx = 0 }));
            }
         }
         else {
            color[u] = 2;
            post_order[post_n++] = u;
            APOP(dfs_stk);
         }
      }
   }
   ACLEAR(dfs_stk);

   // Add accepted tier-0 edges plus tier-1/2 sliced edges incrementally,
   // rejecting any sliced candidate whose comb edge would close a cycle.
   typedef A(uint32_t) u32_vec_t;
   u32_vec_t *dag_adj LOCAL = xcalloc_array(N, sizeof(u32_vec_t));
   for (uint32_t u = 0; u < N; u++) {
      for (uint32_t k = 0; k < comb_deg[u]; k++) {
         const hier_comb_edge_t e = comb_adj[u][k];
         if (!cands.items[e.cand_idx].rejected)
            APUSH(dag_adj[u], e.dst_isl);
      }
      free(comb_adj[u]);
      comb_adj[u] = NULL;
   }

   bool any_sliced_added = false;
   uint8_t *reach_vis LOCAL = xcalloc_array(N, sizeof(uint8_t));
   u32_vec_t reach_stk = AINIT;
   for (uint32_t tier = 1; tier <= 2; tier++) {
      for (unsigned c = 0; c < cands.count; c++) {
         hier_cand_t *hc = &(cands.items[c]);
         if (hc->rejected || hc->pub || cand_tier[c] != tier
             || !(hc->src_s->flags & RT_ISIG_COMB_WRITTEN))
            continue;
         const uint32_t u = hc->src_s->isl->isl_id;
         bool closes = false;
         for (uint32_t t = 0; t < hc->n_targets && !closes; t++) {
            if (!(hc->targets[t].dst_s->flags & RT_ISIG_COMB_READ))
               continue;
            const uint32_t v = hc->targets[t].dst_s->isl->isl_id;
            if (v == u) {
               closes = true;
               break;
            }
            memset(reach_vis, 0, N);
            reach_stk.count = 0;
            reach_vis[v] = 1;
            APUSH(reach_stk, v);
            while (reach_stk.count > 0 && !closes) {
               const uint32_t x = APOP(reach_stk);
               for (unsigned k = 0; k < dag_adj[x].count; k++) {
                  const uint32_t y = dag_adj[x].items[k];
                  if (y == u) {
                     closes = true;
                     break;
                  }
                  if (!reach_vis[y]) {
                     reach_vis[y] = 1;
                     APUSH(reach_stk, y);
                  }
               }
            }
         }
         if (closes) {
            hc->rejected = true;
            if (unlikely(island_wstats_on))
               island_wstat_note(hc->src_s, WR_CYCLE);
         }
         else {
            for (uint32_t t = 0; t < hc->n_targets; t++) {
               if (hc->targets[t].dst_s->flags & RT_ISIG_COMB_READ) {
                  APUSH(dag_adj[u], hc->targets[t].dst_s->isl->isl_id);
                  any_sliced_added = true;
               }
            }
         }
      }
   }
   ACLEAR(reach_stk);

   if (any_sliced_added) {
      memset(color, 0, N);
      post_n = 0;
      for (uint32_t start = 0; start < N; start++) {
         if (color[start] != 0)
            continue;
         color[start] = 1;
         APUSH(dfs_stk, ((hier_dfs_frame_t){ .node = start, .edge_idx = 0 }));
         while (dfs_stk.count > 0) {
            hier_dfs_frame_t *top = &(dfs_stk.items[dfs_stk.count - 1]);
            const uint32_t u = top->node;
            if (top->edge_idx < dag_adj[u].count) {
               const uint32_t v = dag_adj[u].items[top->edge_idx++];
               if (color[v] == 0) {
                  color[v] = 1;
                  APUSH(dfs_stk,
                        ((hier_dfs_frame_t){ .node = v, .edge_idx = 0 }));
               }
            }
            else {
               color[u] = 2;
               post_order[post_n++] = u;
               APOP(dfs_stk);
            }
         }
      }
      ACLEAR(dfs_stk);
   }
   for (uint32_t u = 0; u < N; u++)
      ACLEAR(dag_adj[u]);

   uint32_t *topo_rank LOCAL = xmalloc_array(N, sizeof(uint32_t));
   for (uint32_t k = 0; k < post_n; k++)
      topo_rank[post_order[post_n - 1u - k]] = k;

   // 2b. Cycle breaking may have rejected part of a multi-source sliced target
   if (island_direct_slice_on)
      hier_validate_slice_coverage(cands.items, cands.count);

   // 3. Commit RT_ISIG_DIRECT_LINK on accepted candidates & Union-Find clusters
   uint32_t *uf_parent LOCAL = xmalloc_array(N, sizeof(uint32_t));
   uint32_t *uf_sz LOCAL = xmalloc_array(N, sizeof(uint32_t));
   for (uint32_t i = 0; i < N; i++) {
      uf_parent[i] = i;
      uf_sz[i] = 1;
   }

   // Count incoming direct links per dst_s (for multi-source sliced targets)
   for (unsigned c = 0; c < cands.count; c++) {
      hier_cand_t *hc = &(cands.items[c]);
      if (hc->rejected || hc->pub)
         continue;
      for (uint32_t t = 0; t < hc->n_targets; t++)
         hc->targets[t].dst_s->n_direct_srcs++;
   }
   for (unsigned c = 0; c < cands.count; c++) {
      hier_cand_t *hc = &(cands.items[c]);
      if (hc->rejected || hc->pub)
         continue;
      for (uint32_t t = 0; t < hc->n_targets; t++) {
         rt_island_sig_t *dst_s = hc->targets[t].dst_s;
         if (dst_s->n_direct_srcs > 1 && dst_s->direct_srcs == NULL) {
            dst_s->direct_srcs = xcalloc_array(dst_s->n_direct_srcs,
                                               sizeof(rt_island_direct_in_t));
            dst_s->n_direct_srcs = 0;   // reused as fill cursor below
         }
      }
   }

   for (unsigned c = 0; c < cands.count; c++) {
      hier_cand_t *hc = &(cands.items[c]);
      if (hc->rejected) {
         if (!(hc->src_s->flags & (RT_ISIG_OBSERVED | RT_ISIG_OUT))) {
            hc->src_s->flags |= RT_ISIG_OBSERVED;
            if (hc->src_s->flags & RT_ISIG_COMB_WRITTEN)
               island_add_obs_sig(hc->src_s->isl, hc->src_s->sig_idx);
         }
         free(hc->targets);
         free(hc->aliases);
         continue;
      }

      rt_island_sig_t *src_s = hc->src_s;
      if (unlikely(island_wstats_on))
         island_wstat_note(src_s, hc->pub ? WR_DIRECT_PUB : WR_DIRECT);
      src_s->direct_targets = xmalloc_array(hc->n_targets,
                                            sizeof(rt_island_sig_t *));
      src_s->n_direct_targets = hc->n_targets;
      bool any_slice = false;
      for (uint32_t t = 0; t < hc->n_targets; t++) {
         src_s->direct_targets[t] = hc->targets[t].dst_s;
         any_slice |= hc->targets[t].is_slice;
      }
      if (any_slice) {
         src_s->direct_slices = xmalloc_array(hc->n_targets,
                                              sizeof(rt_island_direct_slice_t));
         for (uint32_t t = 0; t < hc->n_targets; t++) {
            src_s->direct_slices[t] = (rt_island_direct_slice_t){
               .src_off = hc->targets[t].src_off,
               .dst_off = hc->targets[t].dst_off,
               .len     = hc->targets[t].len,
            };
         }
      }
      if (hc->pub) {
         // Dormant until island_activate_direct_pub(): the readers keep
         // their input watches through time zero
         free(hc->targets);
         src_s->flags |= RT_ISIG_DIRECT_PUB;
         src_s->isl->has_direct_pub = true;
         mgr->pub_pending = true;
         continue;
      }
      src_s->flags |= RT_ISIG_DIRECT_LINK;

      if (hc->n_aliases > 0) {
         src_s->direct_aliases = xcalloc_array(hc->n_aliases,
                                               sizeof(rt_island_alias_t));
         src_s->n_direct_aliases = hc->n_aliases;
         for (uint32_t a = 0; a < hc->n_aliases; a++) {
            rt_island_alias_t *al = &(src_s->direct_aliases[a]);
            al->sig = hc->aliases[a].sig;
            al->src_s = src_s;
            al->sig_offset = hc->aliases[a].sig_offset;
            al->src_off = hc->aliases[a].src_off;
            al->width = hc->aliases[a].width;
            al->sig->shared.flags |= SIG_F_ISLAND;
            al->sig->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);
            al->next = hash_get(mgr->alias_map, al->sig);
            hash_put(mgr->alias_map, al->sig, al);
         }
         free(hc->aliases);
      }

      const uint32_t u = src_s->isl->isl_id;
      for (uint32_t t = 0; t < hc->n_targets; t++) {
         rt_island_sig_t *dst_s = hc->targets[t].dst_s;
         dst_s->flags |= RT_ISIG_DIRECT_LINK;
         dst_s->direct_src = src_s;
         if (dst_s->direct_srcs != NULL) {
            dst_s->direct_srcs[dst_s->n_direct_srcs++] = (rt_island_direct_in_t){
               .src_s = src_s,
               .slice = {
                  .src_off = hc->targets[t].src_off,
                  .dst_off = hc->targets[t].dst_off,
                  .len     = hc->targets[t].len,
               },
            };
         }
         if (dst_s->watch != NULL) {
            watch_free(mgr->model, dst_s->watch);
            dst_s->watch = NULL;
         }
         hier_uf_union(uf_parent, uf_sz, u, dst_s->isl->isl_id);
      }
      free(hc->targets);
   }
   ACLEAR(cands);

   // Build per-island ext_out_sigs and direct_comb_outs
   for (uint32_t i = 0; i < N; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      uint32_t n_ext = 0, n_dir = 0;
      for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
         if (island_sig_published(isl->sigs[isl->out_sigs[j]].flags))
            n_ext++;
      }
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const uint32_t f = isl->sigs[j].flags;
         if ((f & (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
             == (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
            n_dir++;
      }

      isl->n_ext_out_sigs = n_ext;
      if (n_ext > 0) {
         isl->ext_out_sigs = xmalloc_array(n_ext, sizeof(uint32_t));
         uint32_t p = 0;
         for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
            const uint32_t sidx = isl->out_sigs[j];
            if (island_sig_published(isl->sigs[sidx].flags))
               isl->ext_out_sigs[p++] = sidx;
         }
      }

      isl->n_direct_comb_outs = n_dir;
      if (n_dir > 0) {
         isl->direct_comb_outs = xmalloc_array(n_dir, sizeof(uint32_t));
         uint32_t p = 0;
         for (uint32_t j = 0; j < isl->nsigs; j++) {
            const uint32_t f = isl->sigs[j].flags;
            if ((f & (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
                == (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
               isl->direct_comb_outs[p++] = j;
         }
      }
   }

   // 4. Create multi-island super-island clusters and topologically sort
   rt_super_island_t **root_to_cl LOCAL =
      xcalloc_array(N, sizeof(rt_super_island_t *));
   for (uint32_t i = 0; i < N; i++) {
      const uint32_t r = hier_uf_find(uf_parent, i);
      if (uf_sz[r] < 2)
         continue;
      if (root_to_cl[r] == NULL) {
         rt_super_island_t *cl =
            island_acalloc(mgr, 1, sizeof(rt_super_island_t));
         cl->id = mgr->clusters.count;
         cl->islands = island_acalloc(mgr, uf_sz[r], sizeof(rt_island_t *));
         cl->dirty_in_list =
            island_acalloc(mgr, uf_sz[r], sizeof(rt_island_t *));
         cl->min_dirty_pos = UINT32_MAX;
         root_to_cl[r] = cl;
         APUSH(mgr->clusters, cl);
      }
      rt_super_island_t *cl = root_to_cl[r];
      rt_island_t *isl = mgr->islands.items[i];
      cl->islands[cl->n_islands++] = isl;
      isl->cluster = cl;
   }

   hier_topo_rank = topo_rank;
   for (unsigned c = 0; c < mgr->clusters.count; c++) {
      rt_super_island_t *cl = mgr->clusters.items[c];
      qsort(cl->islands, cl->n_islands, sizeof(rt_island_t *),
            hier_cmp_island_topo);
      for (uint32_t k = 0; k < cl->n_islands; k++)
         cl->islands[k]->topo_pos = k;
   }
   hier_topo_rank = NULL;

   // 5. Group clock/reset domains across islands into rt_super_domain_t
   typedef struct {
      sdom_key_t              key;
      A(rt_island_domain_t *) doms;
      island_clk_group_t     *clk_group;
   } sdom_group_t;

   island_build_clk_copies(mgr);

   ghash_t *sdom_map = ghash_new(64, sdom_key_hash, sdom_key_cmp);
   A(sdom_group_t *) groups = AINIT;

   for (uint32_t i = 0; i < N; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         rt_island_domain_t *dom = &(isl->domains[d]);
         if (dom->ff_handle == JIT_HANDLE_INVALID)
            continue;

         const rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
         const rt_island_sig_t *rs = dom->rst_sig_idx >= 0
            ? &(isl->sigs[dom->rst_sig_idx]) : NULL;
         sdom_key_t k = {
            .clk_sig        = cs->sig,
            .clk_sig_offset = dom_clk_off(dom, cs),
            .rst_sig        = rs != NULL ? rs->sig : NULL,
            .rst_sig_offset = rs != NULL ? dom_rst_off(dom, rs) : 0,
            .clk_posedge    = dom->clk_posedge,
            .rst_posedge    = dom->rst_posedge,
            .edge_flags     = dom->edge_flags,
         };

         const island_clk_copy_t *cc = NULL;
         if (!(dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT
                                  | RT_IEDGE_RST_LEVEL))
             && (cc = island_clk_copy_find(mgr, cs->sig,
                                           dom_clk_off(dom, cs)))) {
            k.clk_sig = cc->canon;
            k.clk_sig_offset = cc->canon_off;
         }

         sdom_group_t *g = ghash_get(sdom_map, &k);
         if (g == NULL) {
            g = xcalloc(sizeof(sdom_group_t));
            g->key = k;
            g->clk_group = cc != NULL ? cc->group : NULL;
            ghash_put(sdom_map, &(g->key), g);
            APUSH(groups, g);
         }
         APUSH(g->doms, dom);
      }
   }

   for (unsigned gi = 0; gi < groups.count; gi++) {
      sdom_group_t *g = groups.items[gi];
      if (g->doms.count >= 2) {
         rt_super_domain_t *sd = xcalloc(sizeof(rt_super_domain_t));
         sd->mgr            = mgr;
         sd->clk_sig        = g->key.clk_sig;
         sd->clk_sig_offset = g->key.clk_sig_offset;
         sd->rst_sig        = g->key.rst_sig;
         sd->rst_sig_offset = g->key.rst_sig_offset;
         sd->clk_posedge    = g->key.clk_posedge;
         sd->rst_posedge    = g->key.rst_posedge;
         sd->edge_flags     = g->key.edge_flags;
         sd->prev_clk       = g->doms.items[0]->prev_clk;
         sd->prev_rst       = g->doms.items[0]->prev_rst;
         sd->n_doms         = g->doms.count;
         sd->clk_group      = g->clk_group;
         if (g->clk_group != NULL)
            APUSH(g->clk_group->sds, sd);
         sd->doms           = xmalloc_array(sd->n_doms,
                                            sizeof(rt_island_domain_t *));
         sd->ff_entries     = island_acalloc(mgr, sd->n_doms,
                                             sizeof(rt_sdom_ff_entry_t));

         A(rt_super_island_t *) cls = AINIT;
         A(rt_island_t *) solos = AINIT;

         for (uint32_t j = 0; j < sd->n_doms; j++) {
            rt_island_domain_t *dom = g->doms.items[j];
            sd->doms[j] = dom;
            dom->super_dom = sd;
            if (dom->n_write_sigs > 0 || dom->isl->sparse_log_off != 0)
               sd->has_writes = true;
            sd->ff_entries[j].inst_ctx = dom->isl->inst_ctx;
            sd->ff_entries[j].state    = dom->isl->state;
            sd->ff_entries[j].dom      = dom;

            if (dom->clk_watch != NULL) {
               watch_free(mgr->model, dom->clk_watch);
               dom->clk_watch = NULL;
            }
            if (dom->rst_watch != NULL) {
               watch_free(mgr->model, dom->rst_watch);
               dom->rst_watch = NULL;
            }

            if (dom->isl->cluster != NULL) {
               bool seen = false;
               for (unsigned k = 0; k < cls.count; k++) {
                  if (cls.items[k] == dom->isl->cluster) {
                     seen = true;
                     break;
                  }
               }
               if (!seen)
                  APUSH(cls, dom->isl->cluster);
            }
            else {
               bool seen = false;
               for (unsigned k = 0; k < solos.count; k++) {
                  if (solos.items[k] == dom->isl) {
                     seen = true;
                     break;
                  }
               }
               if (!seen)
                  APUSH(solos, dom->isl);
            }
         }

         sd->clusters = cls.items;
         sd->n_clusters = cls.count;
         sd->solo_islands = solos.items;
         sd->n_solo_islands = solos.count;

         sd->clk_watch = watch_new(mgr->model, island_super_clk_watch_cb,
                                   sd, WATCH_EVENT, 1);
         const bool sv_edge = !(sd->edge_flags
                                & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
         watch_set_inline_edge(sd->clk_watch, sv_edge);
         if (sd->clk_sig->shared.flags & SIG_F_PACKED)
            model_set_event_cb(mgr->model, sd->clk_sig, 0, 1, sd->clk_watch);
         else
            model_set_event_cb(mgr->model, sd->clk_sig, sd->clk_sig_offset, 1,
                               sd->clk_watch);

         if (sd->rst_sig != NULL) {
            sd->rst_watch = watch_new(mgr->model, island_super_rst_watch_cb,
                                      sd, WATCH_EVENT, 1);
            watch_set_inline_edge(sd->rst_watch, sv_edge
                                  && !(sd->edge_flags & RT_IEDGE_RST_LEVEL));
            if (sd->rst_sig->shared.flags & SIG_F_PACKED)
               model_set_event_cb(mgr->model, sd->rst_sig, 0, 1,
                                  sd->rst_watch);
            else
               model_set_event_cb(mgr->model, sd->rst_sig, sd->rst_sig_offset,
                                  1, sd->rst_watch);
         }

         APUSH(mgr->super_domains, sd);
      }

      ACLEAR(g->doms);
      free(g);
   }
   ACLEAR(groups);
   ghash_free(sdom_map);

   if (opt_get_int(OPT_DUMP_ISLANDS)) {
      uint32_t n_direct = 0;
      for (uint32_t i = 0; i < N; i++) {
         const rt_island_t *isl = mgr->islands.items[i];
         for (uint32_t j = 0; j < isl->nsigs; j++) {
            if ((isl->sigs[j].flags & RT_ISIG_DIRECT_LINK)
                && isl->sigs[j].n_direct_targets > 0)
               n_direct++;
         }
      }
      printf("ISLAND_HIER: islands=%u super_islands=%u direct_wires=%u "
             "super_domains=%u\n",
             N, mgr->clusters.count, n_direct, mgr->super_domains.count);
   }

   if (unlikely(island_wstats_on))
      island_wstat_finalize(mgr);
}

// A signal whose kernel object only this island sig writes (no other
// driver, no force) and whether anything in the kernel observes it
static void island_sig_sole_obs(const rt_island_sig_t *s, bool *sole_out,
                                bool *obs_out)
{
   const rt_signal_t *sig = s->sig;
   bool sole = true;
   bool has_any_obs = !!(sig->shared.flags
                         & (SIG_F_POLL_WATCHED | SIG_F_EXT_READ));
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t ni = 0; ni < sig->n_nexus; ni++, nx = nx->chain) {
      if (!island_nexus_overlaps_sig(nx, s))
         continue;
      if (nx->n_sources != 0 || (nx->flags & NET_F_FORCED)) {
         sole = false;
         break;
      }
      if (nx->outputs != NULL || nx->pending != NULL)
         has_any_obs = true;
   }
   *sole_out = sole;
   *obs_out = has_any_obs;
}

static void island_classify_outputs(rt_island_mgr_t *mgr)
{
   const bool allow_prune = mgr->fast && mgr->hier_built;
   uint32_t n_sole = 0, n_pruned = 0;

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[j]);
         s->flags &= ~(RT_ISIG_SOLE_OWNER | RT_ISIG_PRUNED
                       | RT_ISIG_LAST_OUT_VALID);
         if (s->sig == NULL
             || !(s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN)))
            continue;
         if (s->next_owner != NULL || s->ext_write_watch != NULL
             || hash_get(mgr->sig_map, s->sig) != s)
            continue;

         bool sole, has_any_obs;
         island_sig_sole_obs(s, &sole, &has_any_obs);
         if (!sole)
            continue;

         s->flags |= RT_ISIG_SOLE_OWNER;
         n_sole++;

         if (allow_prune
             && (s->flags & RT_ISIG_OUT)
             && !(s->flags & (RT_ISIG_DIRECT_LINK | RT_ISIG_OBSERVED))
             && !has_any_obs) {
            s->flags |= RT_ISIG_PRUNED;
            s->sig->shared.flags &= ~SIG_F_OBSERVED;
            n_pruned++;
         }
      }

      if (mgr->hier_built) {
         uint32_t n_ext = 0;
         for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
            const uint32_t sidx = isl->out_sigs[j];
            const uint32_t f = isl->sigs[sidx].flags;
            if (island_sig_published(f) && !(f & RT_ISIG_PRUNED))
               n_ext++;
         }
         free(isl->ext_out_sigs);
         isl->ext_out_sigs = NULL;
         isl->n_ext_out_sigs = n_ext;
         if (n_ext > 0) {
            isl->ext_out_sigs = xmalloc_array(n_ext, sizeof(uint32_t));
            uint32_t p = 0;
            for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
               const uint32_t sidx = isl->out_sigs[j];
               const uint32_t f = isl->sigs[sidx].flags;
               if (island_sig_published(f) && !(f & RT_ISIG_PRUNED))
                  isl->ext_out_sigs[p++] = sidx;
            }
         }
      }
   }

   if (mgr->fast && opt_get_int(OPT_DUMP_ISLANDS))
      fprintf(stderr, "ISLAND_FAST: fast=%d sole_owner=%u pruned=%u\n",
              (int)mgr->fast, n_sole, n_pruned);
}

// NVC_ISLAND_LAZY_POISON=1: the kernel copy of an island signal that is not
// published (pruned, or a direct wire without RT_ISIG_DIRECT_PUB) is
// overwritten with an invalid pattern before every island entry from the
// kernel.  A reader that gets the value without going through the sync hooks
// (rt_island_sync_to_signal and friends, observer attach) then returns
// garbage instead of a stale but plausible value.  Testing aid only.
static void island_poison_range(rt_signal_t *sig, int32_t offset,
                                uint32_t width, uint32_t nelems,
                                uint8_t elem_size, uint32_t flags)
{
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      uint64_t *pa = (uint64_t *)sig->shared.data;
      uint64_t *pb = is4 ? pa + sig_nw : NULL;
      for (uint32_t e = 0; e < nelems; e++) {
         for (uint32_t i = 0; i < width; i++) {
            const uint32_t msb_bit = (uint32_t)offset + e * width + i;
            if (msb_bit >= sig_w)
               return;
            const uint32_t sig_bit = sig_w - 1u - msb_bit;
            const uint64_t bit = UINT64_C(1) << (sig_bit & 63u);
            const uint32_t widx = sig_bit / 64u;
            // 1 in both planes where the two-state pattern is 1 and a
            // z in the others: never what a settled design holds
            if (sig_bit & 1u) {
               pa[widx] |= bit;
               if (pb != NULL)
                  pb[widx] |= bit;
            }
            else {
               pa[widx] &= ~bit;
               if (pb != NULL)
                  pb[widx] |= bit;
            }
         }
      }
   }
   else if (flags & RT_ISIG_STD_LOGIC9)
      memset(sig->shared.data + (size_t)offset * elem_size, 0xdb,
             (size_t)width * nelems * elem_size);
   else
      memset(sig->shared.data + offset, 0xdb, (size_t)width * nelems);
}

static void island_poison_sig(const rt_island_sig_t *s)
{
   rt_signal_t *sig = s->sig;
   if (sig == NULL || (uint64_t)s->width * s->nelems > UINT64_C(1) << 20)
      return;

   island_poison_range(sig, s->sig_offset, s->width, s->nelems,
                       s->elem_size, s->flags);

   for (uint32_t a = 0; a < s->n_direct_aliases; a++) {
      const rt_island_alias_t *al = &(s->direct_aliases[a]);
      if (al->width > 0)
         island_poison_range(al->sig, al->sig_offset, al->width, 1u,
                             s->elem_size, s->flags);
      else
         island_poison_range(al->sig, al->sig_offset, s->width, s->nelems,
                             s->elem_size, s->flags);
   }
}

static bool island_poison_wanted(const rt_island_sig_t *s)
{
   if (s->sig == NULL || (s->flags & RT_ISIG_OBSERVED)
       || s->ext_write_watch != NULL)
      return false;
   else if (s->flags & RT_ISIG_PRUNED)
      return true;
   else if ((s->flags & RT_ISIG_DIRECT_LINK)
            && !(s->flags & RT_ISIG_DIRECT_PUB))
      return s->n_direct_targets > 0
         || (s->direct_src != NULL
             && !(s->direct_src->flags & RT_ISIG_DIRECT_PUB));
   else
      return false;
}

static void island_poison_all(rt_island_mgr_t *mgr)
{
   static unsigned max_sigs;
   unsigned n = 0;

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      const rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const rt_island_sig_t *s = &(isl->sigs[j]);
         if (island_poison_wanted(s)) {
            island_poison_sig(s);
            n++;
         }
      }
   }

   // NVC_ISLAND_LAZY_POISON=2 reports the largest number poisoned
   if (n > max_sigs) {
      max_sigs = n;
      if (island_poison_on && getenv("NVC_ISLAND_LAZY_POISON") != NULL
          && atoi(getenv("NVC_ISLAND_LAZY_POISON")) > 1)
         fprintf(stderr, "ISLAND_POISON: %u signals\n", n);
   }
}

static void island_break_direct_link(rt_model_t *m, rt_island_sig_t *src_s);

////////////////////////////////////////////////////////////////////////////////
// Kernel copies of island memories
//
// A large array that an island owns exists twice: in the island state and
// as the kernel signal (value, last value and default value of x_init_signal,
// three bytes per bit).  When nothing observes it, the kernel copy is read
// once, by rt_island_reset_all, and never again until an observer attaches.
// The pages are then given back to the system (MADV_DONTNEED) and the signal
// keeps its publication state: every reader already goes through the sync
// hooks, which call island_mem_unrelease first.  That restores the three
// thirds to the initial value x_init_signal recorded, so a partial sync
// leaves the rest as it was before the release.
//
// NVC_ISLAND_MEM_RELEASE=0 switches this off, =2 also makes the released
// pages inaccessible so that a read that bypasses the hooks faults.
// NVC_ISLAND_MEM_RELEASE_MIN sets the smallest kernel copy in bytes (tests).

typedef struct _island_memrel {
   rt_island_sig_t *s;
   rt_signal_t     *sig;
   uint8_t         *base;      // Released range, page aligned
   size_t           len;
   uint32_t         esz;       // Initial value: one element, repeated
   uint64_t         fill;
   bool             released;
} island_memrel_t;

#define MEMREL_MIN_DEFAULT (1u << 20)

static int island_memrel_mode(void)
{
#ifdef __linux__
   static int mode = -1;
   if (mode < 0) {
      const char *env = getenv("NVC_ISLAND_MEM_RELEASE");
      mode = env == NULL ? 1 : atoi(env);
      if (mode < 0 || mode > 2 || opt_get_int(OPT_SIM_THREADS) > 1)
         mode = 0;
   }
   return mode;
#else
   return 0;
#endif
}

size_t rt_island_mem_release_min(void)
{
   static size_t min = SIZE_MAX;
   static bool init = false;
   if (!init) {
      if (island_memrel_mode() != 0) {
         const char *env = getenv("NVC_ISLAND_MEM_RELEASE_MIN");
         min = env != NULL ? (size_t)atoll(env) : MEMREL_MIN_DEFAULT;
         min = MAX(min, 3);
      }
      init = true;
   }
   return min;
}

static void island_memrel_fill(uint8_t *p, size_t n, uint32_t esz,
                               uint64_t fill)
{
   if (esz == 1) {
      memset(p, (int)(fill & 0xff), n);
      return;
   }

   const size_t first = MIN((size_t)esz, n);
   memcpy(p, &fill, first);
   for (size_t done = first; done < n; ) {
      const size_t chunk = MIN(done, n - done);
      memcpy(p + done, p, chunk);
      done += chunk;
   }
}

static bool island_memrel_matches(const rt_signal_t *sig,
                                  uint32_t esz, uint64_t fill)
{
   // Every element of the three thirds must hold the initial value as
   // island_mem_restore refills all of them with it.  When SIG_F_LAZY_DRIVING
   // is still set (or the signal is a pristine large Verilog memory whose
   // unused 'LAST_VALUE copy was skipped), only the effective third was
   // populated and the untouched thirds remain zero-backed.
   const uint8_t *data = sig->shared.data;
   const size_t size = sig->shared.size;
   const bool effective_only =
      (sig->shared.flags & SIG_F_LAZY_DRIVING) != 0
      || (size >= 65536
          && sig->n_nexus == 1
          && sig->nexus.n_sources == 0
          && sig->nexus.last_event == TIME_HIGH
          && !(sig->nexus.flags & (NET_F_FORCED | NET_F_EFFECTIVE)));
   const size_t total = effective_only ? size : 3 * size;
   if (total < esz || total % esz != 0)
      return false;
   else if (memcmp(data, &fill, esz) != 0)
      return false;
   else
      return memcmp(data, data + esz, total - esz) == 0;
}

// Whether the kernel copy of S may be given back.  EARLY is the test in
// rt_island_reset_all before the outputs are classified: the signal must be
// internal then, and the classification checks it again.
static bool island_mem_eligible(rt_island_mgr_t *mgr, const rt_island_sig_t *s,
                                bool early)
{
   const rt_signal_t *sig = s->sig;
   if (sig == NULL || sig->shared.size == 0
       || 3 * (size_t)sig->shared.size < rt_island_mem_release_min())
      return false;
   if ((sig->shared.flags & SIG_F_PACKED) || s->sig_offset != 0)
      return false;
   if (s->flags & (RT_ISIG_IN | RT_ISIG_OBSERVED | RT_ISIG_DIRECT_LINK
                   | RT_ISIG_DIRECT_PUB | RT_ISIG_SPARSE_RAM | RT_ISIG_VHDL
                   | RT_ISIG_STD_LOGIC9 | RT_ISIG_VHDL_SCHED
                   | RT_ISIG_CLK_FANOUT))
      return false;
   if (!(s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN)))
      return false;
   if (early ? (s->flags & RT_ISIG_OUT)
       : ((s->flags & RT_ISIG_OUT) && !(s->flags & RT_ISIG_PRUNED)))
      return false;
   if (s->n_direct_targets != 0 || s->direct_src != NULL
       || s->n_direct_aliases != 0 || s->next_owner != NULL
       || s->ext_write_watch != NULL
       || hash_get(mgr->sig_map, sig) != s)
      return false;
   if ((size_t)s->width * s->nelems * s->elem_size != sig->shared.size)
      return false;
   if (hash_get(mgr->alias_map, sig) != NULL
       || (mgr->clk_copy_map != NULL && hash_get(mgr->clk_copy_map, sig)))
      return false;

   bool sole, observed;
   island_sig_sole_obs(s, &sole, &observed);
   return sole && !observed;
}

static void island_mem_release_one(rt_island_mgr_t *mgr, rt_island_sig_t *s,
                                   size_t *bytes)
{
   rt_signal_t *sig = s->sig;

   uint32_t esz;
   uint64_t fill;
   if (!model_signal_init_fill(mgr->model, sig, &esz, &fill)
       || esz != s->elem_size
       || !island_memrel_matches(sig, esz, fill))
      return;

#ifdef __linux__
   const size_t pagesz = 4096;
   const uintptr_t lo = (uintptr_t)sig->shared.data;
   const uintptr_t hi = lo + 3 * (size_t)sig->shared.size;
   uint8_t *start = (uint8_t *)((lo + pagesz - 1) & ~(uintptr_t)(pagesz - 1));
   uint8_t *end = (uint8_t *)(hi & ~(uintptr_t)(pagesz - 1));
   if (end <= start + pagesz)
      return;

   if (madvise(start, end - start, MADV_DONTNEED) != 0)
      return;
   if (island_memrel_mode() == 2
       && mprotect(start, end - start, PROT_NONE) != 0)
      return;

   island_memrel_t *r = mgr->memrel_map != NULL
      ? hash_get(mgr->memrel_map, sig) : NULL;
   if (r == NULL) {
      r = xcalloc(sizeof(island_memrel_t));
      APUSH(mgr->memrel, r);
   }
   r->s = s;
   r->sig = sig;
   r->base = start;
   r->len = end - start;
   r->esz = esz;
   r->fill = fill;
   r->released = true;
   s->mem_released = 1;
   if (mgr->memrel_map == NULL)
      mgr->memrel_map = hash_new(64);
   hash_put(mgr->memrel_map, sig, r);
   mgr->memrel_live++;
   *bytes += r->len;
#endif
}

static void island_mem_restore(island_memrel_t *r);
static inline void island_mem_unrelease(rt_island_mgr_t *mgr, rt_signal_t *sig);

// Called by rt_island_reset_all right after the island read the signal:
// an internal memory nothing else reads gives its kernel copy back at once,
// so that the copies and the island states are never all live together
static void island_mem_release_early(rt_island_mgr_t *mgr, rt_island_sig_t *s)
{
   if (!mgr->fast || island_memrel_mode() == 0
       || !island_mem_eligible(mgr, s, true))
      return;

   size_t bytes = 0;
   island_mem_release_one(mgr, s, &bytes);
}

// Run after island_classify_outputs: the early decision is checked against
// the classified flags, and pruned outputs are released too
static void island_mem_release_pass(rt_island_mgr_t *mgr)
{
   if (!mgr->fast || island_memrel_mode() == 0)
      return;

   size_t bytes = 0;
   uint32_t n_back = 0;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[j]);
         if (s->sig == NULL
             || 3 * (size_t)s->sig->shared.size < rt_island_mem_release_min())
            continue;
         else if (s->mem_released) {
            if (!island_mem_eligible(mgr, s, false)) {
               island_mem_unrelease(mgr, s->sig);
               n_back++;
            }
         }
         else if (mgr->hier_built && island_mem_eligible(mgr, s, false))
            island_mem_release_one(mgr, s, &bytes);
      }
   }

   if (opt_get_int(OPT_DUMP_ISLANDS))
      fprintf(stderr, "ISLAND_MEM: released=%u (late %zu bytes, restored %u)\n",
              mgr->memrel_live, bytes, n_back);
}

static void island_mem_restore(island_memrel_t *r)
{
   if (!r->released)
      return;
   r->released = false;
   r->s->mem_released = 0;

#ifdef __linux__
   if (island_memrel_mode() == 2)
      mprotect(r->base, r->len, PROT_READ | PROT_WRITE);
#endif

   island_memrel_fill(r->sig->shared.data, 3 * (size_t)r->sig->shared.size,
                      r->esz, r->fill);
   r->sig->shared.flags &= ~SIG_F_LAZY_DRIVING;
}

static void island_mem_unrelease_slow(rt_island_mgr_t *mgr, rt_signal_t *sig)
{
   island_memrel_t *r = mgr->memrel_map != NULL
      ? hash_get(mgr->memrel_map, sig) : NULL;
   if (r != NULL && r->released) {
      island_mem_restore(r);
      mgr->memrel_live--;
   }
}

static inline void island_mem_unrelease(rt_island_mgr_t *mgr, rt_signal_t *sig)
{
   if (unlikely(mgr->memrel_live != 0))
      island_mem_unrelease_slow(mgr, sig);
}

static void island_mem_unrelease_all(rt_island_mgr_t *mgr)
{
   for (unsigned i = 0; mgr->memrel_live != 0 && i < mgr->memrel.count; i++) {
      island_memrel_t *r = mgr->memrel.items[i];
      if (r->released) {
         island_mem_restore(r);
         mgr->memrel_live--;
      }
   }
}

static void island_mem_free(rt_island_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->memrel.count; i++)
      free(mgr->memrel.items[i]);
   ACLEAR(mgr->memrel);
   if (mgr->memrel_map != NULL)
      hash_free(mgr->memrel_map);
   mgr->memrel_map = NULL;
   if (mgr->port_mirror_map != NULL)
      hash_free(mgr->port_mirror_map);
   mgr->port_mirror_map = NULL;
}

// A core net fed straight to the waveform keeps no current value in its
// kernel signal: any other user of the signal makes it leave that path
static inline bool island_wdirect_leave(rt_model_t *m, rt_signal_t *sig)
{
   if (likely(sig == NULL || !(sig->shared.flags & SIG_F_WDIRECT)))
      return false;
   rt_svcore_wdirect_leave(m, sig);
   return true;
}

void rt_island_mem_unrelease(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_mem_unrelease(m, sig);
      return;
   }
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr != NULL)
      island_mem_unrelease(mgr, sig);
}

static void island_sync_sig_to_buf(uint8_t *dst_a_buf, uint8_t *dst_b_buf,
                                   const rt_signal_t *sig, int32_t sig_offset,
                                   uint32_t width, uint32_t nelems,
                                   uint32_t nwords, bool two_state)
{
   uint64_t *dst_a = (uint64_t *)dst_a_buf;
   uint64_t *dst_b = two_state ? NULL : (uint64_t *)dst_b_buf;

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool sig_is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = sig_is4 ? src_a + sig_nw : NULL;

      if (nelems == 1 && sig_offset == 0 && width == sig_w) {
         const uint64_t top_mask = island_top_mask(width);
         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t msk = (w == nwords - 1) ? top_mask : ~UINT64_C(0);
            uint64_t a = src_a[w] & msk;
            uint64_t b = (src_b != NULL) ? (src_b[w] & msk) : 0;
            if (two_state)
               dst_a[w] = a & ~b;
            else {
               dst_a[w] = a;
               dst_b[w] = b;
            }
         }
         return;
      }

      for (uint32_t e = 0; e < nelems; e++) {
         uint64_t *ea = dst_a + e * nwords;
         uint64_t *eb = dst_b != NULL ? dst_b + e * nwords : NULL;
         memset(ea, 0, nwords * sizeof(uint64_t));
         if (eb != NULL)
            memset(eb, 0, nwords * sizeof(uint64_t));
         for (uint32_t i = 0; i < width; i++) {
            const uint32_t msb_bit = (uint32_t)sig_offset + e * width + i;
            const uint32_t sig_bit = sig_w - 1u - msb_bit;
            const uint32_t dst_bit = width - 1u - i;
            const uint64_t a = (src_a[sig_bit / 64u] >> (sig_bit & 63u)) & 1u;
            const uint64_t b = src_b != NULL
               ? ((src_b[sig_bit / 64u] >> (sig_bit & 63u)) & 1u) : 0;
            const uint64_t aval = two_state ? (a & ~b) : a;
            if (aval)
               ea[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
            if (eb != NULL && b)
               eb[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
         }
      }
      return;
   }

   const uint8_t *bytes = sig->shared.data + sig_offset;
   for (uint32_t e = 0; e < nelems; e++) {
      uint64_t *ea = dst_a + e * nwords;
      uint64_t *eb = dst_b != NULL ? dst_b + e * nwords : NULL;
      memset(ea, 0, nwords * sizeof(uint64_t));
      if (eb != NULL)
         memset(eb, 0, nwords * sizeof(uint64_t));
      const uint8_t *ebytes = bytes + (size_t)e * width;
      for (uint32_t i = 0; i < width; i++) {
         const uint8_t raw = ebytes[i];
         const uint32_t bit = width - 1u - i;
         const uint64_t a = raw & 1u;
         const uint64_t b = (raw >> 1) & 1u;
         const uint64_t aval = two_state ? (a & ~b) : a;
         if (aval)
            ea[bit / 64u] |= UINT64_C(1) << (bit & 63u);
         if (eb != NULL && b)
            eb[bit / 64u] |= UINT64_C(1) << (bit & 63u);
      }
   }
}

static bool island_read_disable_flag(rt_signal_t *sig, int32_t offset)
{
   if (sig == NULL)
      return false;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = (sig->shared.flags & SIG_F_PACKED4)
         ? src_a + sig_nw : NULL;
      if (offset == 0 && sig_w <= 64u) {
         const uint64_t msk = island_top_mask(sig_w);
         const uint64_t a = src_a[0] & msk;
         const uint64_t b = src_b != NULL ? (src_b[0] & msk) : 0;
         return (a & ~b) != 0;
      }
      for (uint32_t i = 0; i < 32u && (uint32_t)offset + i < sig_w; i++) {
         const uint32_t sig_bit = sig_w - 1u - ((uint32_t)offset + i);
         const uint64_t a = (src_a[sig_bit / 64u] >> (sig_bit & 63u)) & 1u;
         const uint64_t b = src_b != NULL
            ? ((src_b[sig_bit / 64u] >> (sig_bit & 63u)) & 1u) : 0;
         if (a & ~b)
            return true;
      }
      return false;
   }

   const uint8_t *bytes = sig->shared.data + offset;
   const uint32_t n = MIN(32u, signal_width(sig) - (uint32_t)offset);
   for (uint32_t i = 0; i < n; i++) {
      if ((bytes[i] & 3u) == 1u)
         return true;
   }
   return false;
}

static void island_clear_disable_flag(rt_model_t *m, rt_signal_t *sig,
                                      int32_t offset)
{
   if (sig == NULL)
      return;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t w = MIN(32u, sig->bit_width - (uint32_t)offset);
      rt_island_deposit_unowned_packed(m, sig, (uint32_t)offset, w, 0, 0,
                                       PACK_SRC_SCALAR | PACK_SRC_VEC2);
   }
   else {
      const uint32_t n = MIN(32u, signal_width(sig) - (uint32_t)offset);
      uint8_t zeros[32] = { 0 };
      deposit_signal(m, sig, zeros, offset, n);
   }
}

static void island_probe_ccone_disable(jit_t *jit, rt_island_t *isl,
                                       rt_island_ccone_t *cc)
{
   if (cc->dis_probed || cc->dis_sig_idx < 0)
      return;

   const rt_island_sig_t *s = &(isl->sigs[cc->dis_sig_idx]);
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
   uint64_t *bp = two_state ? NULL : (uint64_t *)(isl->state + s->b_off);
   const uint64_t saved_a = *ap;
   const uint64_t saved_b = bp != NULL ? *bp : 0;

   uint8_t stack_hist[256];
   uint8_t *heap_hist = NULL;
   uint8_t *tmp_hist = NULL;
   if (cc->hist_bytes > 0) {
      if (cc->hist_bytes <= sizeof(stack_hist))
         tmp_hist = stack_hist;
      else
         tmp_hist = heap_hist = xmalloc(cc->hist_bytes);
      memset(tmp_hist, 0, cc->hist_bytes);
   }

   tlab_t null_tlab = jit_null_tlab(jit);
   uint8_t truth = 0;
   const uint32_t nvals = two_state ? 2u : 4u;
   for (uint32_t v = 0; v < nvals; v++) {
      *ap = (v & 1u);
      if (bp != NULL)
         *bp = ((v >> 1) & 1u);
      uint64_t out_buf[3] = { 0, 0, 0 };
      jit_scalar_t args[5] = {
         { .pointer = isl->inst_ctx },
         { .pointer = isl->state },
         { .pointer = isl->shadow_state != NULL ? isl->shadow_state : isl->state },
         { .pointer = tmp_hist },
         { .pointer = out_buf },
      };
      jit_scalar_t res = { .integer = 0 };
      if (jit_vfastcall(jit, cc->eval_handle, args, 5, &res, 1, &null_tlab)
          && out_buf[2] != 0)
         truth |= (uint8_t)(1u << v);
   }
   if (two_state) {
      // Map X/Z to 0 (2-state coercion)
      if (truth & 1u)
         truth |= (1u << 2) | (1u << 3);
   }

   *ap = saved_a;
   if (bp != NULL)
      *bp = saved_b;
   free(heap_hist);

   cc->dis_truth = truth;
   cc->dis_probed = true;
}

static void island_build_ccone_clk_groups(rt_island_mgr_t *mgr)
{
   if (!mgr->has_ccones)
      return;

   rt_model_t *m = mgr->model;
   if (mgr->ccone_groups_built) {
      for (unsigned i = 0; i < mgr->ccone_clk_groups.count; i++) {
         rt_ccone_clk_group_t *grp = mgr->ccone_clk_groups.items[i];
         grp->prev_clk = island_initial_prev_domain_bit(m, grp->clk_sig,
                                                        grp->clk_sig_offset, 0);
         grp->reset_clk_edge = false;
         grp->in_pending_q = false;
      }
      return;
   }

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t c = 0; c < isl->n_ccones; c++) {
         rt_island_ccone_t *cc = &(isl->ccones[c]);
         const rt_island_sig_t *cs = &(isl->sigs[cc->clk_sig_idx]);
         if (cs->sig == NULL)
            continue;
         const bool posedge = !!(cc->flags & RT_ICCONE_CLK_POSEDGE);
         rt_ccone_clk_group_t *grp = NULL;
         for (unsigned g = 0; g < mgr->ccone_clk_groups.count; g++) {
            rt_ccone_clk_group_t *cand = mgr->ccone_clk_groups.items[g];
            if (cand->clk_sig == cs->sig
                && cand->clk_sig_offset == cs->sig_offset
                && cand->clk_posedge == posedge) {
               grp = cand;
               break;
            }
         }
         if (grp == NULL) {
            grp = xcalloc(sizeof(rt_ccone_clk_group_t));
            grp->mgr = mgr;
            grp->clk_sig = cs->sig;
            grp->clk_sig_offset = cs->sig_offset;
            grp->clk_posedge = posedge;
            grp->prev_clk = island_initial_prev_domain_bit(m, cs->sig,
                                                           cs->sig_offset, 0);
            grp->clk_watch = watch_new(m, island_ccone_clk_watch_cb, grp,
                                       WATCH_EVENT, 1);
            watch_set_inline_edge(grp->clk_watch, true);
            if (cs->sig->shared.flags & SIG_F_PACKED)
               model_set_event_cb(m, cs->sig, 0, 1, grp->clk_watch);
            else
               model_set_event_cb(m, cs->sig, cs->sig_offset, 1,
                                  grp->clk_watch);
            APUSH(mgr->ccone_clk_groups, grp);
         }
         grp->ccones = xrealloc_array(grp->ccones, grp->n_ccones + 1u,
                                      sizeof(rt_island_ccone_t *));
         grp->ccones[grp->n_ccones++] = cc;
      }
   }
   mgr->ccone_groups_built = true;
}

// The two-state value a flip-flop output holds when the simulation starts
// is the initial value of the variable, which has no event at time zero:
// the edge-triggered blocks that read it take it as their previous value
static void island_start_prev_values(rt_island_mgr_t *mgr, hset_t *sigs)
{
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         rt_island_domain_t *dom = &(isl->domains[d]);
         if (dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT))
            continue;
         const rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
         if (cs->sig != NULL && hset_contains(sigs, cs->sig))
            dom->prev_clk = island_read_sv_bit(cs->sig, dom_clk_off(dom, cs));
         if (dom->rst_sig_idx >= 0
             && !(dom->edge_flags & RT_IEDGE_RST_LEVEL)) {
            const rt_island_sig_t *rs = &(isl->sigs[dom->rst_sig_idx]);
            if (rs->sig != NULL && hset_contains(sigs, rs->sig))
               dom->prev_rst = island_read_sv_bit(rs->sig,
                                                  dom_rst_off(dom, rs));
         }
      }
   }

   for (unsigned i = 0; i < mgr->super_domains.count; i++) {
      rt_super_domain_t *sd = mgr->super_domains.items[i];
      if (sd->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT))
         continue;
      if (sd->clk_sig != NULL && hset_contains(sigs, sd->clk_sig))
         sd->prev_clk = island_read_sv_bit(sd->clk_sig, sd->clk_sig_offset);
      if (sd->rst_sig != NULL && !(sd->edge_flags & RT_IEDGE_RST_LEVEL)
          && hset_contains(sigs, sd->rst_sig))
         sd->prev_rst = island_read_sv_bit(sd->rst_sig, sd->rst_sig_offset);
   }

   for (unsigned i = 0; i < mgr->ccone_clk_groups.count; i++) {
      rt_ccone_clk_group_t *grp = mgr->ccone_clk_groups.items[i];
      if (hset_contains(sigs, grp->clk_sig))
         grp->prev_clk = island_read_sv_bit(grp->clk_sig,
                                            grp->clk_sig_offset);
   }
}

static void island_reset_ccones(rt_island_mgr_t *mgr)
{
   if (!mgr->has_ccones)
      return;

   mgr->ccone_pending_q.count = 0;
   mgr->dirty_shadow_in_q.count = 0;
   mgr->dis_check_q.count = 0;
   mgr->defer_dis_q.count = 0;
   if (mgr->verify_ccone_by_sva != NULL) {
      hash_free(mgr->verify_ccone_by_sva);
      mgr->verify_ccone_by_sva = NULL;
   }

   rt_model_t *m = mgr->model;
   jit_t *jit = rt_island_model_jit(m);
   tlab_t null_tlab = jit_null_tlab(jit);

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      isl->in_dirty_shadow_in_q = false;
      isl->in_dis_check_q = false;
      if (isl->n_ccones == 0)
         continue;

      // Populate time-0 Preponed shadow_state from initial $sampled.* values
      // (exact match with kernel reset_scope) before hist_init runs.
      isl->shadow_step = 0;
      if (isl->shadow_state != NULL) {
         for (uint32_t k = 0; k < isl->n_shadow_copies; k++) {
            const rt_island_shadow_copy_t *sc = &(isl->shadow_copies[k]);
            const rt_island_sig_t *s = &(isl->sigs[sc->sig_idx]);
            if (sc->sampled_sig != NULL) {
               const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
               island_sync_sig_to_buf(
                  isl->shadow_state + sc->dst_a,
                  two_state ? NULL : (isl->shadow_state + sc->dst_b),
                  sc->sampled_sig, sc->sampled_off, s->width, s->nelems,
                  s->nwords, two_state);
            }
            else {
               memcpy(isl->shadow_state + sc->dst_a, isl->state + sc->src_a,
                      sc->bytes);
               if (sc->src_b != UINT32_MAX)
                  memcpy(isl->shadow_state + sc->dst_b, isl->state + sc->src_b,
                         sc->bytes);
            }
         }
      }

      for (uint32_t c = 0; c < isl->n_ccones; c++) {
         rt_island_ccone_t *cc = &(isl->ccones[c]);
         cc->eval_func = NULL;
         cc->eval_fn = NULL;
         cc->dis_eval_func = NULL;
         cc->dis_eval_fn = NULL;
         cc->sticky_disable = 0;
         cc->verify_flag_seen = false;
         cc->verify_armed_valid = false;
         cc->proc = rt_engine_get_proc(m, isl->inst_ctx, cc->proc_id);
         cc->sva = sva_for_proc(cc->proc);
         cc->use_dfa = sva_has_dfa(cc->sva);
         if (cc->sva != NULL) {
            if (!cc->quiet_probed) {
               cc->has_quiet = sva_probe_quiet(cc->sva, cc->quiet_bits,
                                               SVA_QUIET_MAX_LEAVES);
               cc->quiet_probed = true;
            }
            sva_set_notify(cc->sva, &cc->armed);
            if (mgr->checker_verify) {
               if (mgr->verify_ccone_by_sva == NULL)
                  mgr->verify_ccone_by_sva = hash_new(64);
               hash_put(mgr->verify_ccone_by_sva, cc->sva, cc);
            }
         }

         if (cc->hist_init_handle != JIT_HANDLE_INVALID && cc->hist_state != NULL) {
            memset(cc->hist_state, 0, cc->hist_bytes);
            jit_scalar_t hargs[3] = {
               { .pointer = isl->inst_ctx },
               { .pointer = isl->shadow_state != NULL ? isl->shadow_state : isl->state },
               { .pointer = cc->hist_state },
            };
            jit_scalar_t hres = { .integer = 0 };
            (void)jit_vfastcall(jit, cc->hist_init_handle, hargs, 3,
                                &hres, 1, &null_tlab);
         }

         if ((cc->flags & RT_ICCONE_DISABLE_IN_ENGINE) && cc->dis_sig_idx >= 0) {
            island_probe_ccone_disable(jit, isl, cc);
            const uint8_t sv_bit =
               island_ccone_read_state_bit(isl, (uint32_t)cc->dis_sig_idx);
            cc->prev_dis = (cc->dis_truth >> sv_bit) & 1u;
         }
         else if ((cc->flags & RT_ICCONE_DISABLE_IN_ENGINE)
                  && cc->dis_eval_handle != JIT_HANDLE_INVALID) {
            cc->prev_dis = island_ccone_eval_dis(jit, isl, cc);
         }
      }

      // Now that hist_init has captured the reset-time $sampled.* initial
      // history, mirror post-init isl->state into shadow_state for step 0
      // (matching $postponed_a's initial 0ms+0 always_comb copy).
      if (isl->shadow_state != NULL) {
         for (uint32_t k = 0; k < isl->n_shadow_copies; k++) {
            const rt_island_shadow_copy_t *sc = &(isl->shadow_copies[k]);
            memcpy(isl->shadow_state + sc->dst_a, isl->state + sc->src_a,
                   sc->bytes);
            if (sc->src_b != UINT32_MAX)
               memcpy(isl->shadow_state + sc->dst_b, isl->state + sc->src_b,
                      sc->bytes);
         }
      }
   }

   island_build_ccone_clk_groups(mgr);
}

void rt_island_reset_all(rt_island_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   island_mem_unrelease_all(mgr);

   // A reset after time zero (restart) goes back to the input watches of
   // the RT_ISIG_DIRECT_PUB readers and the copies kept by a leader
   // (island_activate_clk_elide) for good: they are only made once
   for (unsigned i = 0; i < mgr->clk_groups.count; i++) {
      island_clk_unelide(mgr, mgr->clk_groups.items[i]);
      ACLEAR(mgr->clk_groups.items[i]->members);
   }
   mgr->clk_elide_pending = false;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (!isl->has_direct_pub)
         continue;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         if (isl->sigs[j].flags & RT_ISIG_DIRECT_PUB)
            island_break_direct_link(mgr->model, &(isl->sigs[j]));
      }
   }

   mgr->fast = !!opt_get_int(OPT_ISLAND_FAST);
   mgr->checker_verify = rt_checker_verify_enabled(mgr->model);
   mgr->psl_verify_active.count = 0;
   mgr->n_forced_islands = 0;
   mgr->n_vhdl_muted = 0;
   island_dom_prog_stale(mgr);
   island_spec_reset(mgr);
   mgr->late_pending = false;
   mgr->dirty_q.count = 0;
   mgr->defer_dirty_q.count = 0;
   for (unsigned i = 0; i < mgr->defer_in_q.count; i++)
      mgr->defer_in_q.items[i]->in_defer_in = false;
   mgr->defer_in_q.count = 0;
   mgr->defer_direct_q.count = 0;
   for (unsigned i = 0; i < mgr->defer_put_q.count; i++)
      free(mgr->defer_put_q.items[i].buf);
   mgr->defer_put_q.count = 0;
   mgr->ff_sample_q.count = 0;
   mgr->ff_commit_q.count = 0;
   mgr->report_hit_q.count = 0;
   mgr->comb_report_q.count = 0;
   mgr->dirty_clusters.count = 0;
   mgr->super_sample_q.count = 0;
   mgr->super_commit_q.count = 0;
   memset(&mgr->mt_gate_cl, 0, sizeof(mgr->mt_gate_cl));
   memset(&mgr->mt_gate_isl, 0, sizeof(mgr->mt_gate_isl));
   memset(&mgr->mt_gate_ff, 0, sizeof(mgr->mt_gate_ff));
   memset(&mgr->mt_gate_sva, 0, sizeof(mgr->mt_gate_sva));

   for (unsigned i = 0; i < mgr->clusters.count; i++) {
      rt_super_island_t *cl = mgr->clusters.items[i];
      cl->has_dirty = false;
      cl->has_dirty_inputs = false;
      cl->n_dirty_in = 0;
      cl->dirty_count = 0;
      cl->min_dirty_pos = UINT32_MAX;
      cl->mt_sync_start = 0;
      cl->mt_sync_end = 0;
      cl->pending_vhdl_ff = 0;
      if (cl->dirty_bits != NULL)
         memset(cl->dirty_bits, 0, cl->n_dirty_words * sizeof(uint64_t));
   }

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      isl->eval_func = NULL;
      isl->eval_fn = NULL;
      isl->need_sync_out = false;
      isl->ff_pending_head = NULL;
      isl->ff_pending_tail = NULL;
      isl->pending_vhdl_ff = 0;
      isl->vhdl_muted = 0;
      isl->vhdl_pre_edge_synced = 0;
      for (uint32_t f = 0; f < isl->n_forces; f++)
         free(isl->forces[f].mask);
      isl->n_forces = 0;
      for (uint32_t h = 0; h < isl->n_holds; h++) {
         free(isl->holds[h].mask);
         free(isl->holds[h].inputs);
      }
      free(isl->holds);
      isl->holds = NULL;
      isl->n_holds = 0;
      isl->has_forces = false;

      island_init_state_defaults(isl);
      if (isl->sparse_log_off > 0) {
         rt_island_sparse_log_t *log =
            (rt_island_sparse_log_t *)(isl->state + isl->sparse_log_off);
         log->count = 0;
         log->data_used = 0;
         log->isl_ptr = (uint64_t)(uintptr_t)isl;
         isl->n_sparse_ovf = 0;
         isl->sparse_ovf_data_used = 0;
      }
      if (isl->n_psls > 0)
      isl->mt_ff_unsafe = true;

   isl->is_vhdl = false;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         if (isl->sigs[j].flags & (RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9
                                   | RT_ISIG_VHDL_SCHED)) {
            isl->is_vhdl = true;
            break;
         }
      }
      const bool allow_inline = !isl->is_vhdl
         || (mgr->fast && !opt_get_int(OPT_SHUFFLE_PROCS));
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[j]);
         s->flags &= ~(RT_ISIG_LAST_OUT_VALID | RT_ISIG_MIX_MEMO);
         if (s->watch != NULL)
            watch_set_inline_island(s->watch, allow_inline);
         if (s->sig != NULL) {
            island_sync_in_sig(isl, s);
            island_mem_release_early(mgr, s);
         }
      }
      if (isl->n_psls > 0) {
         uint64_t self_ptr = (uint64_t)(uintptr_t)isl;
         memcpy(isl->state + isl->psl_ptr_off, &self_ptr, sizeof(uint64_t));
         if (isl->psl_strong_nwords > 0)
            memset(isl->state + isl->psl_strong_off, 0,
                   isl->psl_strong_nwords * sizeof(uint64_t));
         for (uint32_t k = 0; k < isl->n_psls; k++) {
            rt_island_psl_t *psl = &(isl->psls[k]);
            memcpy(isl->state + psl->mask_off, &psl->init_mask,
                   sizeof(uint64_t));
            psl->covered = false;
            psl->failed = false;
            psl->verify_time = UINT64_MAX;
            psl->verify_iter = -2;
            psl->verify_e_seen = false;
            psl->verify_k_seen = false;
            psl->verify_in_active = false;
            psl->verify_k_aborted = false;
            psl->verify_e_fails = 0;
            psl->verify_k_fails = 0;
            psl->verify_e_covers = 0;
            psl->verify_k_covers = 0;
         }
         if (isl->psl_init_handle != JIT_HANDLE_INVALID) {
            jit_t *jit = rt_island_model_jit(mgr->model);
            jit_scalar_t p1 = { .pointer = isl->inst_ctx };
            jit_scalar_t p2 = { .pointer = isl->state };
            jit_scalar_t res = { .integer = 0 };
            tlab_t null_tlab = jit_null_tlab(jit);
            jit_fastcall(jit, isl->psl_init_handle, &res, p1, p2,
                         &null_tlab);
         }
      }
      if (isl->next_state != NULL)
         memcpy(isl->next_state, isl->state, isl->state_bytes);

      island_init_feedback(isl);
      island_init_act(isl);
      island_clear_in_dirty(isl);

      for (uint32_t d = 0; d < isl->ndomains; d++) {
         rt_island_domain_t *dom = &(isl->domains[d]);
         dom->ff_func = NULL;
         dom->ff_fn = NULL;
         const rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
         dom->prev_clk = island_initial_prev_domain_bit(mgr->model, cs->sig,
                                                        dom_clk_off(dom, cs),
                                                        dom->edge_flags);
         if (dom->rst_sig_idx >= 0) {
            const rt_island_sig_t *rs = &(isl->sigs[dom->rst_sig_idx]);
            dom->prev_rst = island_initial_prev_domain_bit(mgr->model, rs->sig,
                                                           dom_rst_off(dom, rs),
                                                           dom->edge_flags);
         }
         else
            dom->prev_rst = (dom->edge_flags & RT_IEDGE_VHDL) ? 0u : 3u;
         dom->in_sample_q = false;
         dom->in_commit_q = false;
         dom->in_report_hit_q = false;
         dom->has_report_hit = false;
         dom->ff_dirty_mask = 0;
         if (dom->n_report_hit_words > 0 && isl->next_state != NULL)
            memset(isl->next_state + dom->report_hit_off, 0,
                   dom->n_report_hit_words * 8u);
      }

      isl->in_comb_report_q = false;
      if (isl->n_comb_report_hit_words > 0 && isl->state != NULL) {
         memset(isl->state + isl->comb_report_hit_off, 0,
                isl->n_comb_report_hit_words * 8u);
         memset(isl->state + isl->comb_report_ran_off, 0,
                isl->n_comb_report_hit_words * 8u);
      }

      isl->dirty = false;
      isl->in_dirty_list = false;
      isl->in_defer_dirty = false;
      isl->in_defer_direct = false;
      isl->mt_fb_changed = false;
      isl->mt_defer_direct = false;
      isl->has_dirty_inputs = false;
      isl->in_cl_dirty_in = false;
   }

   island_reset_ccones(mgr);

   // Re-scan observed status now that all child scopes have run map_signal
   // and sched_event (rt_island_finish ran per-scope before child init).
   mgr->has_vhdl = false;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->n_psls > 0)
         isl->mt_ff_unsafe = true;

      isl->is_vhdl = false;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[j]);
         if (s->flags & (RT_ISIG_VHDL | RT_ISIG_STD_LOGIC9 | RT_ISIG_VHDL_SCHED)) {
            isl->is_vhdl = true;
            mgr->has_vhdl = true;
         }
      }
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[j]);
         if (s->sig == NULL
             || !(s->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN))
             || (s->flags & (RT_ISIG_OBSERVED | RT_ISIG_DIRECT_LINK)))
            continue;
         if (island_sig_observed(s)) {
            if (unlikely(island_wstats_on))
               island_wstat_note(s, island_wire_why);
            s->flags |= RT_ISIG_OBSERVED;
            if ((s->flags & RT_ISIG_COMB_WRITTEN)
                && !(s->flags & RT_ISIG_OUT))
               island_add_obs_sig(isl, j);
         }
      }
   }

   if (!rt_engine_can_claim(mgr->model)) {
      // Kernel report processes kept their sensitivity (e.g. verify mode,
      // debugger, --cover): keep all signals they read published.
      for (unsigned i = 0; i < mgr->islands.count; i++) {
         rt_island_t *isl = mgr->islands.items[i];
         for (uint32_t d = 0; d < isl->ndomains; d++) {
            const rt_island_domain_t *dom = &(isl->domains[d]);
            for (uint32_t r = 0; r < dom->n_reports; r++) {
               const rt_island_report_t *rep = &(dom->reports[r]);
               for (uint32_t k = 0; k < rep->n_read_sigs; k++) {
                  rt_signal_t *sig = isl->sigs[rep->read_sigs[k]].sig;
                  if (sig != NULL)
                     island_on_internal_obs(mgr->model, isl, sig);
               }
            }
         }
         for (uint32_t r = 0; r < isl->n_comb_reports; r++) {
            const rt_island_report_t *rep = &(isl->comb_reports[r]);
            for (uint32_t k = 0; k < rep->n_read_sigs; k++) {
               rt_signal_t *sig = isl->sigs[rep->read_sigs[k]].sig;
               if (sig != NULL)
                  island_on_internal_obs(mgr->model, isl, sig);
            }
         }
         for (uint32_t k = 0; k < isl->n_shadow_copies; k++) {
            rt_signal_t *sig = isl->sigs[isl->shadow_copies[k].sig_idx].sig;
            if (sig != NULL)
               island_on_internal_obs(mgr->model, isl, sig);
         }
         for (uint32_t c = 0; c < isl->n_ccones; c++) {
            const rt_island_ccone_t *cc = &(isl->ccones[c]);
            rt_signal_t *csig = isl->sigs[cc->clk_sig_idx].sig;
            if (csig != NULL)
               island_on_internal_obs(mgr->model, isl, csig);
            for (uint32_t k = 0; k < cc->n_dis_sigs; k++) {
               rt_signal_t *dsig = isl->sigs[cc->dis_sigs[k]].sig;
               if (dsig != NULL)
                  island_on_internal_obs(mgr->model, isl, dsig);
            }
         }
      }
   }

   if (island_is_hier_mode()) {
      if (!mgr->hier_built) {
         island_build_hier(mgr);
         mgr->hier_built = true;
      }
      else {
         for (unsigned i = 0; i < mgr->super_domains.count; i++) {
            rt_super_domain_t *sd = mgr->super_domains.items[i];
            sd->prev_clk = island_initial_prev_domain_bit(mgr->model, sd->clk_sig,
                                                          sd->clk_sig_offset,
                                                          sd->edge_flags);
            sd->prev_rst = island_initial_prev_domain_bit(mgr->model, sd->rst_sig,
                                                          sd->rst_sig_offset,
                                                          sd->edge_flags);
            sd->in_sample_q = false;
            sd->in_commit_q = false;
            sd->used_fast_sample = false;
            for (uint32_t d = 0; d < sd->n_doms; d++) {
               sd->ff_entries[d].ff_func = NULL;
               sd->ff_entries[d].ff_fn = NULL;
               sd->ff_entries[d].dirty_mask = 0;
            }
         }
      }

      const bool use_bits = island_pack_on && mgr->fast;
      for (unsigned i = 0; i < mgr->clusters.count; i++) {
         rt_super_island_t *cl = mgr->clusters.items[i];
         cl->is_vhdl = false;
         for (uint32_t k = 0; k < cl->n_islands; k++) {
            if (cl->islands[k]->is_vhdl) {
               cl->is_vhdl = true;
               break;
            }
         }
         // VHDL clusters and simulation threads keep the island scan
         if (cl->is_vhdl || !use_bits) {
            island_afree(mgr, cl->dirty_bits);
            cl->dirty_bits = NULL;
            cl->n_dirty_words = 0;
         }
         else if (cl->dirty_bits == NULL) {
            cl->n_dirty_words = (cl->n_islands + 63u) / 64u;
            cl->dirty_bits = island_acalloc(mgr, cl->n_dirty_words,
                                            sizeof(uint64_t));
            for (uint32_t k = 0; k < cl->n_islands; k++) {
               if (cl->islands[k]->dirty)
                  cl->dirty_bits[k >> 6] |= UINT64_C(1) << (k & 63);
            }
         }
      }
   }

   island_classify_outputs(mgr);
   island_mem_release_pass(mgr);

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      island_refresh_domain_descs(isl);
      island_refresh_direct_comb_descs(isl);
      island_refresh_ext_out_descs(isl);
   }

   hset_t *start_sigs = NULL;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      const bool no_comb = isl->eval_handle == JIT_HANDLE_INVALID;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[j]);
         if (!(s->flags & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9))
             || !(s->flags & (RT_ISIG_FF_WRITTEN | RT_ISIG_COMB_WRITTEN)))
            continue;
         if (s->flags & RT_ISIG_DIRECT_LINK) {
            for (uint32_t t = 0; t < s->n_direct_targets; t++)
               island_copy_direct_target(s, t);
         }
         else if ((s->flags & RT_ISIG_TWO_STATE)
                  && s->sig != NULL
                  && (s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED))
                  && !(s->flags & RT_ISIG_PRUNED)
                  && (!(s->flags & RT_ISIG_COMB_WRITTEN) || no_comb)) {
            island_sync_out_sig(mgr->model, isl, s);
            if (start_sigs == NULL)
               start_sigs = hset_new(64);
            hset_insert(start_sigs, s->sig);
         }
      }
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         rt_island_domain_t *dom = &(isl->domains[d]);
         if (dom->rst_sig_idx >= 0 && (dom->edge_flags & RT_IEDGE_RST_LEVEL)) {
            const rt_island_sig_t *rs = &(isl->sigs[dom->rst_sig_idx]);
            if (rs->sig != NULL) {
               const uint8_t cur = island_read_raw_bit(rs->sig, rs->sig_offset);
               const bool is_std = island_sig_is_std(rs->sig, rs->flags);
               const bool two_state =
                  (rs->flags & (RT_ISIG_TWO_STATE | RT_ISIG_SPEC_A))
                  == RT_ISIG_TWO_STATE;
               if (island_vhdl_rst_match(cur, dom->rst_posedge,
                                         is_std, two_state)) {
                  if (dom->super_dom != NULL)
                     island_sdom_enqueue_sample(mgr, dom->super_dom);
                  else
                     island_dom_enqueue_sample(mgr, dom);
               }
            }
         }
      }
      if (!no_comb)
         island_mark_dirty(isl);
   }

   if (start_sigs != NULL) {
      island_start_prev_values(mgr, start_sigs);
      hset_free(start_sigs);
   }

   mgr->reset_done = true;
}

static bool island_eligible_sv_reset(const rt_island_t *isl)
{
   if (isl->eval_handle == JIT_HANDLE_INVALID)
      return false;

   for (uint32_t j = 0; j < isl->nsigs; j++) {
      if (isl->sigs[j].flags & (RT_ISIG_STD_LOGIC9 | RT_ISIG_VHDL_SCHED
                                | RT_ISIG_VHDL))
         return false;
   }

   for (uint32_t d = 0; d < isl->ndomains; d++) {
      const rt_island_domain_t *dom = &(isl->domains[d]);
      if (dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT
                             | RT_IEDGE_RST_LEVEL))
         return false;
      if (isl->sigs[dom->clk_sig_idx].flags & RT_ISIG_COMB_WRITTEN)
         return false;
      if (dom->rst_sig_idx >= 0
          && (isl->sigs[dom->rst_sig_idx].flags & RT_ISIG_COMB_WRITTEN))
         return false;
   }

   return true;
}

static inline bool island_call_comb(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                                    tlab_t *tlab);

// An island not settled before time zero (island_eligible_sv_reset) still
// records the values its always @(...) and always @* blocks wait to change
// from: the reset function runs and its signal values are put back
// An output computed before time zero by the continuous assignments of the
// island: as the driver of a continuous assignment, it gives the signal an
// event when the simulation starts if the value has a 0 or 1 bit
// (fire_init_events)
static void island_reset_out_sig(rt_model_t *m, rt_island_t *isl,
                                 rt_island_sig_t *s)
{
   island_sync_out_sig(m, isl, s);
   if (s->sig != NULL && (s->flags & RT_ISIG_COMB_WRITTEN)
       && !(s->flags & (RT_ISIG_PROC_COMB | RT_ISIG_FF_WRITTEN)))
      rt_model_add_init_event(m, s->sig, s->sig_offset,
                              s->width * s->nelems);
}

// The continuous assignments of an island not settled before time zero
// (island_eligible_sv_reset) first drive their outputs when the island is
// evaluated in the first delta cycle.  Without islands they are evaluated
// before time zero and give the nets an event when the simulation starts
// (fire_init_events), so a flip-flop with an asynchronous reset that is
// active from the start is reset at time zero: the outputs have the same
// event, and their changes in the first delta cycle arm the edges of the
// processes that wait for them (island_sv_edge_armed)
static void island_unsettled_init_events(rt_island_mgr_t *mgr,
                                         rt_island_t *isl)
{
   if (isl->eval_handle == JIT_HANDLE_INVALID)
      return;

   // The outputs of an always_comb block, and those computed from them,
   // change from x when the block runs once at time zero after the other
   // processes have started (IEEE 1800-2017 9.2.2.2): the processes that
   // wait for them see that change as an event
   const uint32_t skip = RT_ISIG_PRUNED | RT_ISIG_FF_WRITTEN;
   const uint32_t nouts = mgr->hier_built ? isl->n_ext_out_sigs
      : isl->n_out_sigs;
   for (uint32_t j = 0; j < nouts; j++) {
      const uint32_t idx = mgr->hier_built ? isl->ext_out_sigs[j]
         : isl->out_sigs[j];
      rt_island_sig_t *s = &(isl->sigs[idx]);
      if (s->sig != NULL && (s->flags & RT_ISIG_COMB_WRITTEN)
          && !(s->flags & skip))
         rt_model_add_init_event(mgr->model, s->sig, s->sig_offset,
                                 s->width * s->nelems);
   }

   island_mark_dirty(isl);
}

static bool island_sv_reset_snapshot(jit_t *jit, rt_island_t *isl,
                                     tlab_t *tlab)
{
   uint8_t *saved = xmalloc(MAX(1u, isl->state_bytes));
   memcpy(saved, isl->state, isl->state_bytes);
   jit_scalar_t args[] = {
      { .pointer = isl->reset_eval_ctx },
      { .pointer = isl->state },
   };
   const bool ok = jit_vfastcall(jit, isl->reset_eval_handle, args,
                                 ARRAY_LEN(args), NULL, 0, tlab);
   for (uint32_t j = 0; j < isl->nsigs; j++) {
      const rt_island_sig_t *s = &(isl->sigs[j]);
      island_copy_sig_buf(isl->state, saved, s);
   }
   free(saved);
   return ok;
}

bool rt_island_eval_sv_reset(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                             tlab_t *tlab, bool first_pass, bool *progress_out)
{
   if (mgr == NULL)
      return true;

   // Evaluate combinational SV islands at the end of model_reset() so
   // continuous-assign chains driven from parameters or decl-initialised
   // registers settle before cbStartOfSimulation / 0ms+0, matching
   // non-island continuous assignments.
   bool progress = false;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (!island_eligible_sv_reset(isl)) {
         if (first_pass && !isl->is_vhdl
             && isl->reset_eval_handle != JIT_HANDLE_INVALID
             && !island_sv_reset_snapshot(jit, isl, tlab))
            return false;
         if (first_pass && !isl->is_vhdl)
            island_unsettled_init_events(mgr, isl);
         continue;
      }

      // The reset function records the values the always @(...) and
      // always @* blocks of the island wait to change from: always on the
      // first pass
      bool need_eval = isl->dirty
         || (first_pass && isl->reset_eval_handle != JIT_HANDLE_INVALID);
      for (uint32_t j = 0; j < isl->n_in_sigs; j++) {
         rt_island_sig_t *s = &(isl->sigs[isl->in_sigs[j]]);
         if (s->flags & RT_ISIG_DIRECT_LINK) {
            if (island_pull_direct_sig(s, true))
               need_eval = true;
         }
         else if (s->sig != NULL) {
            if (first_pass || need_eval) {
               island_sync_in_sig(isl, s);
            }
            else {
               const uint32_t nbytes = s->nwords * sizeof(uint64_t);
               const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
               uint64_t old_a[8], old_b[8];
               uint64_t *ha = NULL, *hb = NULL;
               uint64_t *pa = old_a, *pb = old_b;
               if (s->nwords > ARRAY_LEN(old_a)) {
                  ha = xmalloc(nbytes);
                  pa = ha;
                  if (!two_state) {
                     hb = xmalloc(nbytes);
                     pb = hb;
                  }
               }
               memcpy(pa, isl->state + s->a_off, nbytes);
               if (!two_state)
                  memcpy(pb, isl->state + s->b_off, nbytes);
               island_sync_in_sig(isl, s);
               if (memcmp(pa, isl->state + s->a_off, nbytes) != 0
                   || (!two_state
                       && memcmp(pb, isl->state + s->b_off, nbytes) != 0))
                  need_eval = true;
               free(ha);
               free(hb);
            }
         }
      }
      island_clear_in_dirty(isl);
      isl->has_dirty_inputs = false;

      if (!need_eval)
         continue;

      island_clear_dirty(isl);

      if (isl->skip_sv_reset) {
         // Only records the event control values of always @(...)
         // blocks (see island_layout_arm): nothing to publish
         if (isl->reset_eval_handle != JIT_HANDLE_INVALID) {
            jit_scalar_t args[] = {
               { .pointer = isl->reset_eval_ctx },
               { .pointer = isl->state },
            };
            if (!jit_vfastcall(jit, isl->reset_eval_handle, args,
                               ARRAY_LEN(args), NULL, 0, tlab))
               return false;
         }
         continue;
      }

      if (isl->reset_eval_handle != JIT_HANDLE_INVALID) {
         jit_scalar_t args[] = {
            { .pointer = isl->reset_eval_ctx },
            { .pointer = isl->state },
         };
         if (!jit_vfastcall(jit, isl->reset_eval_handle, args, ARRAY_LEN(args),
                            NULL, 0, tlab))
            return false;
         if (unlikely(isl->has_forces))
            island_apply_forces_comb(isl);
      }
      else if (!island_call_comb(jit, m, isl, tlab))
         return false;

      // Signals written by always_comb blocks, and those computed from
      // them, change at time zero as without islands: they are published
      // by island_publish_late()
      const uint32_t skip = RT_ISIG_PRUNED | RT_ISIG_RESET_LATE;
      if (isl->n_direct_comb_descs > 0 && !isl->has_reset_late)
         island_propagate_direct_comb(isl);
      else if (isl->n_direct_comb_outs > 0) {
         for (uint32_t j = 0; j < isl->n_direct_comb_outs; j++) {
            const rt_island_sig_t *src_s =
               &(isl->sigs[isl->direct_comb_outs[j]]);
            if (!(src_s->flags & RT_ISIG_DIRECT_LINK)
                || (src_s->flags & RT_ISIG_RESET_LATE))
               continue;
            for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
               rt_island_sig_t *dst_s = src_s->direct_targets[t];
               if (island_copy_direct_target(src_s, t)
                   && (dst_s->flags & RT_ISIG_COMB_READ)
                   && dst_s->isl->eval_handle != JIT_HANDLE_INVALID)
                  island_mark_dirty(dst_s->isl);
            }
         }
      }
      if (mgr->hier_built) {
         for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++) {
            rt_island_sig_t *os = &(isl->sigs[isl->ext_out_sigs[j]]);
            if (likely(!(os->flags & skip)))
               island_reset_out_sig(m, isl, os);
         }
      }
      else {
         for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
            rt_island_sig_t *os = &(isl->sigs[isl->out_sigs[j]]);
            if (likely(!(os->flags & skip)))
               island_reset_out_sig(m, isl, os);
         }
      }
      if (unlikely(isl->n_obs_sigs > 0)) {
         for (uint32_t j = 0; j < isl->n_obs_sigs; j++) {
            rt_island_sig_t *os = &(isl->sigs[isl->obs_sigs[j]]);
            if (likely(!(os->flags & skip)))
               island_reset_out_sig(m, isl, os);
         }
      }

      progress = true;
   }

   if (progress_out != NULL)
      *progress_out = progress;
   return true;
}

void rt_island_mark_sv_reset_edges(rt_island_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   // Any SV clock/reset signal driven to a new value during model_reset()
   // (e.g. a continuous assign to a variable/net) already queued its watch
   // callback for 0ms+0 and must not be suppressed as a VPI t=0 deposit.
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->has_reset_late && island_eligible_sv_reset(isl))
         mgr->late_pending = true;   // See island_publish_late
      for (uint32_t d = 0; d < isl->ndomains; d++) {
         rt_island_domain_t *dom = &(isl->domains[d]);
         dom->reset_clk_edge = false;
         dom->reset_rst_edge = false;
         if (dom->super_dom != NULL)
            continue;
         if (!(dom->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT))) {
            const rt_island_sig_t *cs = &(isl->sigs[dom->clk_sig_idx]);
            if (cs->sig != NULL
                && island_read_sv_bit(cs->sig, dom_clk_off(dom, cs))
                   != dom->prev_clk)
               dom->reset_clk_edge = true;
         }
         if (dom->rst_sig_idx >= 0 && !(dom->edge_flags & RT_IEDGE_RST_LEVEL)) {
            const rt_island_sig_t *rs = &(isl->sigs[dom->rst_sig_idx]);
            if (rs->sig != NULL
                && island_read_sv_bit(rs->sig, dom_rst_off(dom, rs))
                   != dom->prev_rst)
               dom->reset_rst_edge = true;
         }
      }
   }
   for (unsigned i = 0; i < mgr->super_domains.count; i++) {
      rt_super_domain_t *sd = mgr->super_domains.items[i];
      sd->reset_clk_edge = false;
      sd->reset_rst_edge = false;
      if (!(sd->edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT))) {
         if (sd->clk_sig != NULL
             && island_read_sv_bit(sd->clk_sig, sd->clk_sig_offset) != sd->prev_clk)
            sd->reset_clk_edge = true;
      }
      if (sd->rst_sig != NULL && !(sd->edge_flags & RT_IEDGE_RST_LEVEL)) {
         if (island_read_sv_bit(sd->rst_sig, sd->rst_sig_offset) != sd->prev_rst)
            sd->reset_rst_edge = true;
      }
   }
   for (unsigned i = 0; i < mgr->ccone_clk_groups.count; i++) {
      rt_ccone_clk_group_t *grp = mgr->ccone_clk_groups.items[i];
      grp->reset_clk_edge = false;
      if (grp->clk_sig != NULL
          && island_read_sv_bit(grp->clk_sig, grp->clk_sig_offset) != grp->prev_clk)
         grp->reset_clk_edge = true;
   }
   if (mgr->has_ccones) {
      jit_t *jit = NULL;
      for (unsigned i = 0; i < mgr->islands.count; i++) {
         rt_island_t *isl = mgr->islands.items[i];
         if (!isl->has_ccone_dis)
            continue;
         for (uint32_t c = 0; c < isl->n_ccones; c++) {
            rt_island_ccone_t *cc = &(isl->ccones[c]);
            if (cc->dis_sig_idx >= 0) {
               if (!cc->dis_probed)
                  continue;
               const uint8_t sv_bit =
                  island_ccone_read_state_bit(isl, (uint32_t)cc->dis_sig_idx);
               cc->prev_dis = (cc->dis_truth >> sv_bit) & 1u;
               cc->sticky_disable = 0;
            }
            else if (cc->dis_eval_handle != JIT_HANDLE_INVALID) {
               if (jit == NULL)
                  jit = rt_island_model_jit(isl->model);
               cc->prev_dis = island_ccone_eval_dis(jit, isl, cc);
               cc->sticky_disable = 0;
            }
         }
      }
   }
}

bool rt_island_has_dirty(const rt_island_mgr_t *mgr)
{
   return mgr != NULL
      && (mgr->dirty_q.count > 0 || mgr->dirty_clusters.count > 0
          || mgr->defer_dirty_q.count > 0 || mgr->defer_direct_q.count > 0
          || mgr->defer_put_q.count > 0 || mgr->dis_check_q.count > 0
          || mgr->defer_dis_q.count > 0);
}

bool rt_island_has_sv_dirty(const rt_island_mgr_t *mgr)
{
   if (mgr == NULL)
      return false;
   if (unlikely(mgr->dis_check_q.count > 0))
      return true;
   if (mgr->dirty_q.count == 0 && mgr->dirty_clusters.count == 0)
      return false;
   if (likely(!mgr->has_vhdl))
      return true;
   for (unsigned i = 0; i < mgr->dirty_q.count; i++) {
      const rt_island_t *isl = mgr->dirty_q.items[i];
      if (isl->dirty && !isl->is_vhdl)
         return true;
   }
   for (unsigned i = 0; i < mgr->dirty_clusters.count; i++) {
      const rt_super_island_t *cl = mgr->dirty_clusters.items[i];
      if (cl->has_dirty && !cl->is_vhdl)
         return true;
   }
   return false;
}

bool rt_island_has_vhdl_pending(const rt_island_mgr_t *mgr)
{
   // Work of VHDL islands for the next delta cycle

   if (mgr == NULL || !mgr->has_vhdl)
      return false;
   else if (mgr->defer_direct_q.count > 0 || mgr->defer_put_q.count > 0)
      return true;

   for (unsigned i = 0; i < mgr->dirty_q.count; i++) {
      const rt_island_t *isl = mgr->dirty_q.items[i];
      if (isl->dirty && isl->is_vhdl)
         return true;
   }
   for (unsigned i = 0; i < mgr->dirty_clusters.count; i++) {
      const rt_super_island_t *cl = mgr->dirty_clusters.items[i];
      if (cl->has_dirty && cl->is_vhdl)
         return true;
   }
   return false;
}

static bool island_has_comb_proc(const rt_island_t *isl)
{
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      if (isl->sigs[i].flags & RT_ISIG_PROC_COMB)
         return true;
   }
   return false;
}

bool rt_island_sv_dirty_has_procs(const rt_island_mgr_t *mgr)
{
   // A dirty SV island whose evaluation runs an always_comb or always @*
   // block: without islands that block is a process woken in this delta
   // cycle which runs in the next one

   if (mgr == NULL)
      return false;

   for (unsigned i = 0; i < mgr->dirty_q.count; i++) {
      const rt_island_t *isl = mgr->dirty_q.items[i];
      if (isl->dirty && !isl->is_vhdl && island_has_comb_proc(isl))
         return true;
   }
   for (unsigned i = 0; i < mgr->dirty_clusters.count; i++) {
      const rt_super_island_t *cl = mgr->dirty_clusters.items[i];
      if (!cl->has_dirty || cl->is_vhdl)
         continue;
      for (uint32_t k = 0; k < cl->n_islands; k++) {
         const rt_island_t *isl = cl->islands[k];
         if (isl->dirty && island_has_comb_proc(isl))
            return true;
      }
   }
   return false;
}

static void island_add_isl_dep(rt_island_t *isl, rt_island_t *dep)
{
   for (uint32_t i = 0; i < isl->n_comb_deps; i++) {
      if (isl->comb_deps[i] == dep)
         return;
   }
   isl->comb_deps = xrealloc_array(isl->comb_deps, isl->n_comb_deps + 1u,
                                   sizeof(rt_island_t *));
   isl->comb_deps[isl->n_comb_deps++] = dep;
}

static void island_add_cl_dep(rt_super_island_t *cl, rt_super_island_t *dep)
{
   for (uint32_t i = 0; i < cl->n_comb_deps; i++) {
      if (cl->comb_deps[i] == dep)
         return;
   }
   cl->comb_deps = xrealloc_array(cl->comb_deps, cl->n_comb_deps + 1u,
                                  sizeof(rt_super_island_t *));
   cl->comb_deps[cl->n_comb_deps++] = dep;
}

static void island_build_mt_deps(rt_island_mgr_t *mgr)
{
   if (mgr->mt_deps_built)
      return;
   mgr->mt_deps_built = true;

   const uint32_t N = mgr->islands.count;
   for (uint32_t i = 0; i < N; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t j = 0; j < isl->n_in_sigs; j++) {
         const rt_island_sig_t *in_s = &(isl->sigs[isl->in_sigs[j]]);
         if (!(in_s->flags & RT_ISIG_COMB_READ)
             || (in_s->flags & RT_ISIG_DIRECT_LINK)
             || in_s->sig == NULL)
            continue;

         const uint32_t in_start = (uint32_t)in_s->sig_offset;
         const uint32_t in_end = in_start + in_s->width * in_s->nelems;
         for (rt_island_sig_t *own = hash_get(mgr->sig_map, in_s->sig);
              own != NULL; own = own->next_owner) {
            if (own->isl == isl || !(own->flags & RT_ISIG_COMB_WRITTEN))
               continue;
            const uint32_t o_start = (uint32_t)own->sig_offset;
            const uint32_t o_end = o_start + own->width * own->nelems;
            if (MAX(in_start, o_start) >= MIN(in_end, o_end))
               continue;

            if (isl->cluster == NULL && own->isl->cluster == NULL) {
               island_add_isl_dep(isl, own->isl);
               mgr->mt_has_comb_deps = true;
            }
            else if (isl->cluster != NULL && own->isl->cluster != NULL
                     && isl->cluster != own->isl->cluster) {
               island_add_cl_dep(isl->cluster, own->isl->cluster);
               mgr->mt_has_comb_deps = true;
            }
         }
      }
   }
}

static __thread bool island_jit_guarded = false;

// Call the Mode A function HANDLE of the island on the Mode A state BUF
static bool island_spec_jit_call(jit_t *jit, rt_island_t *isl,
                                 jit_handle_t handle, uint8_t *buf,
                                 tlab_t *tlab, jit_scalar_t *result)
{
   jit_scalar_t p1 = { .pointer = isl->inst_ctx };
   jit_scalar_t p2 = { .pointer = buf };
   result->integer = 0;
   tlab_t null_tlab;
   tlab_t *use_tlab = tlab;
   if (unlikely(use_tlab == NULL)) {
      null_tlab = jit_null_tlab(jit);
      use_tlab = &null_tlab;
   }
   bool ok = true;
   if (island_batch_args != NULL || island_jit_guarded)
      jit_fastcall_guarded(jit, handle, result, p1, p2, use_tlab);
   else
      ok = jit_fastcall(jit, handle, result, p1, p2, use_tlab);
   if (tlab != NULL)
      tlab_reset(tlab);
   return ok;
}

// NVC_ISLAND_SPEC_FORCE=A: run the Mode A comb function on a converted
// copy of the state.  Returns false with *DONE false when the island must
// run its Mode B function instead.
static bool island_spec_call_comb(jit_t *jit, rt_island_t *isl, tlab_t *tlab,
                                  bool *done)
{
   rt_island_spec_t *sp = isl->spec;
   *done = false;
   if (!rt_island_spec_pack(isl, isl->state, sp->buf)) {
      sp->deopts[RT_ISLAND_DEOPT_STATE]++;
      return true;
   }

   jit_scalar_t result;
   if (!island_spec_jit_call(jit, isl, sp->eval_handle, sp->buf, tlab,
                             &result))
      return false;
   sp->calls_a++;
   if (result.integer != RT_ISLAND_DEOPT_NONE) {
      assert(result.integer > 0 && result.integer < RT_ISLAND_DEOPT_COUNT);
      sp->deopts[result.integer]++;
      return true;
   }

   rt_island_spec_unpack(isl, sp->buf, isl->state);
   *done = true;
   return true;
}

// NVC_ISLAND_SPEC_FORCE=A: the same for a flip-flop function, which reads
// both halves of the state and writes the second
static bool island_spec_call_ff(jit_t *jit, rt_island_domain_t *dom,
                                tlab_t *tlab, jit_scalar_t *result,
                                bool *done)
{
   rt_island_t *isl = dom->isl;
   rt_island_spec_t *sp = isl->spec;
   *done = false;

   // Only the signals the domain writes have a value in the second half:
   // the function may read them back after a partial write
   uint8_t *next_a = sp->buf + sp->stride;
   bool clean = rt_island_spec_pack(isl, isl->state, sp->buf);
   memcpy(next_a, sp->buf, sp->state_bytes);
   for (uint32_t j = 0; clean && j < dom->n_write_sigs; j++)
      clean = island_spec_pack_sig(isl, dom->write_sigs[j], isl->next_state,
                                   next_a);
   if (!clean) {
      sp->deopts[RT_ISLAND_DEOPT_STATE]++;
      return true;
   }

   if (!island_spec_jit_call(jit, isl, sp->ff_handles[dom->dom_idx], sp->buf,
                             tlab, result))
      return false;
   sp->calls_a++;
   if (!(result->integer & (INT64_C(1) << 63))) {
      assert(result->integer > 0 && result->integer < RT_ISLAND_DEOPT_COUNT);
      sp->deopts[result->integer]++;
      return true;
   }

   for (uint32_t j = 0; j < dom->n_write_sigs; j++)
      island_spec_unpack_sig(isl, dom->write_sigs[j], next_a, isl->next_state);
   if (isl->psl_hdr_bytes > 0)
      memcpy(isl->state + isl->psl_hdr_off, sp->buf + isl->psl_hdr_off,
             isl->psl_hdr_bytes);
   *done = true;
   return true;
}

static void island_dom_verify_psl_engine(rt_island_t *isl,
                                         rt_island_domain_t *dom);

// NVC_ISLAND_SPEC_FORCE=A: the flip-flop call of island_sample_domain, in
// Mode A when it completes there, else in Mode B
static bool island_spec_sample_domain(jit_t *jit, rt_island_domain_t *dom,
                                      tlab_t *tlab)
{
   rt_island_t *isl = dom->isl;
   jit_scalar_t result;
   bool done;
   if (!island_spec_call_ff(jit, dom, tlab, &result, &done))
      return false;
   if (!done && !island_spec_jit_call(jit, isl, dom->ff_handle, isl->state,
                                      tlab, &result))
      return false;
   dom->ff_dirty_mask |= (uint64_t)result.integer;
   if (unlikely(isl->mgr->checker_verify) && isl->n_psls > 0
       && !isl->mgr->in_mt_ff)
      island_dom_verify_psl_engine(isl, dom);
   return true;
}

static bool island_call_comb_slow(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                                  tlab_t *tlab);

__attribute__((noinline))
static bool island_hold_eval(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                             tlab_t *tlab)
{
   // The held bits have the value the island last gave them while it
   // evaluates (island_hold_*): the net then has the value of its
   // drivers, noted to see whether one of them changes value
   uint32_t ntotal = 0;
   for (uint32_t i = 0; i < isl->n_holds; i++)
      ntotal += isl->sigs[isl->holds[i].sig_idx].nwords;
   uint64_t *pre LOCAL = xmalloc_array(2 * MAX(ntotal, 1), sizeof(uint64_t));
   for (uint32_t i = 0, j = 0; i < isl->n_holds; i++) {
      const rt_island_hold_t *h = &(isl->holds[i]);
      const rt_island_sig_t *s = &(isl->sigs[h->sig_idx]);
      uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
      uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
         ? NULL : (uint64_t *)(isl->state + s->b_off);
      for (uint32_t w = 0; w < s->nwords; w++, j += 2) {
         const uint64_t m = h->mask[w] | h->fmask[w];
         ap[w] = (ap[w] & ~m) | (h->drv_a[w] & m);
         if (bp != NULL)
            bp[w] = (bp[w] & ~m) | (h->drv_b[w] & m);
         pre[j] = ap[w];
         pre[j + 1] = bp != NULL ? bp[w] : 0;
      }
   }

   isl->hold_busy = isl->hold_probe = true;
   const bool ok = island_call_comb_slow(jit, m, isl, tlab);
   isl->hold_probe = false;
   if (!ok) {
      isl->hold_busy = false;
      return false;
   }

   // A net keeps the value put while its drivers keep their values; when
   // one of them changes value the net takes the value of its drivers
   // (IEEE 1800-2017 38.34), every bit of it.  A forced bit notes the
   // value for a release.
   bool again = false;
   for (uint32_t i = 0, j = 0; i < isl->n_holds; i++) {
      rt_island_hold_t *h = &(isl->holds[i]);
      const rt_island_sig_t *s = &(isl->sigs[h->sig_idx]);
      uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
      uint64_t *bp = (s->flags & RT_ISIG_TWO_STATE)
         ? NULL : (uint64_t *)(isl->state + s->b_off);
      // A combinational process runs again when an input changes (IEEE
      // 1800-2017 9.2.2.2): what it assigns then takes the place of the
      // value put, which stays otherwise
      const bool ran = h->inputs != NULL
         && (h->stale || !island_hold_inputs(isl, s, h, false));
      bool drv_changed = false;
      for (uint32_t w = 0; w < s->nwords; w++, j += 2) {
         const uint64_t b = bp != NULL ? bp[w] : 0;
         drv_changed |= (((ap[w] ^ pre[j]) | (b ^ pre[j + 1]))
                         & ~h->cmask[w]) != 0;
      }
      bool kept = false;
      for (uint32_t w = 0; w < s->nwords; w++) {
         if (ran)
            h->cmask[w] = 0;
         kept |= h->cmask[w] != 0;
         const uint64_t b = bp != NULL ? bp[w] : 0;
         const uint64_t same = drv_changed ? 0 : h->mask[w];
         h->mask[w] = same;
         kept |= (same & ((h->val_a[w] ^ h->drv_a[w])
                          | (h->val_b[w] ^ h->drv_b[w]))) != 0;
         const uint64_t fm = h->fmask[w];
         h->drv_a[w] = (h->drv_a[w] & ~fm) | (ap[w] & fm);
         h->drv_b[w] = (h->drv_b[w] & ~fm) | (b & fm);
         kept |= fm != 0;
      }
      if (kept && (s->flags & RT_ISIG_COMB_READ))
         again = true;   // The logic that reads it must see the value put
   }
   island_apply_forces_comb(isl);
   for (uint32_t i = 0; i < isl->n_holds; i++) {
      const rt_island_sig_t *s = &(isl->sigs[isl->holds[i].sig_idx]);
      if (isl->next_state != NULL && !(s->flags & RT_ISIG_SPARSE_RAM))
         island_copy_sig_buf(isl->next_state, isl->state, s);
   }
   island_hold_prune(isl);

   const bool ok2 = !again || island_call_comb_slow(jit, m, isl, tlab);
   isl->hold_busy = false;
   return ok2;
}

static bool island_call_comb_slow(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                                  tlab_t *tlab)
{
   if (unlikely(isl->n_holds > 0) && !isl->hold_busy)
      return island_hold_eval(jit, m, isl, tlab);
   if (unlikely(isl->spec != NULL && isl->spec->force_a)) {
      bool done;
      if (!island_spec_call_comb(jit, isl, tlab, &done))
         return false;
      if (done) {
         if (isl->act_on)
            isl->state[RT_ISLAND_ACT_ALL(isl->nsigs)] = 1;
         if (unlikely(isl->has_forces))
            island_apply_forces_comb(isl);
         return true;
      }
   }
   jit_scalar_t p1 = { .pointer = isl->inst_ctx };
   jit_scalar_t p2 = { .pointer = isl->state };
   jit_scalar_t result = { .integer = 0 };
   tlab_t null_tlab;
   tlab_t *use_tlab = tlab;
   if (unlikely(use_tlab == NULL)) {
      null_tlab = jit_null_tlab(jit);
      use_tlab = &null_tlab;
   }
   bool ok = true;
   if (likely(island_batch_args != NULL)) {
      if (likely(isl->eval_fn != NULL)) {
         island_batch_args[0] = p1;
         island_batch_args[1] = p2;
         (*isl->eval_fn)(isl->eval_func, NULL, island_batch_args, use_tlab);
         result = island_batch_args[0];
      }
      else {
         jit_fastcall_guarded(jit, isl->eval_handle, &result, p1, p2, use_tlab);
         if (likely(isl->spec == NULL || !isl->spec->force_a))
            isl->eval_func = jit_try_resolve_native(jit, isl->eval_handle,
                                                    &isl->eval_fn);
      }
   }
   else if (likely(island_jit_guarded))
      jit_fastcall_guarded(jit, isl->eval_handle, &result, p1, p2, use_tlab);
   else
      ok = jit_fastcall(jit, isl->eval_handle, &result, p1, p2, use_tlab);
   if (tlab != NULL
       && (!isl->mgr->fast
           || unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0)))
      tlab_reset(tlab);
   if (!ok)
      return false;

   if (unlikely(isl->spec_a) && unlikely(result.integer != 0))
      return island_spec_comb_deopt(jit, m, isl, tlab, result.integer);

   if (unlikely(isl->has_forces))
      island_apply_forces_comb(isl);
   return true;
}

static inline bool island_call_comb_raw(jit_t *jit, rt_model_t *m,
                                        rt_island_t *isl, tlab_t *tlab)
{
   if (unlikely(isl->spec_sv & RT_ISLAND_SPEC_SV_FB))
      island_spec_sv_save(isl);
   if (likely(island_batch_args != NULL && isl->eval_fn != NULL
              && tlab != NULL && !isl->has_forces)) {
      jit_scalar_t *args = island_batch_args;
      args[0].pointer = isl->inst_ctx;
      args[1].pointer = isl->state;
      (*isl->eval_fn)(isl->eval_func, NULL, args, tlab);
      if (unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0))
         tlab_reset(tlab);
      if (unlikely(isl->spec_a) && unlikely(args[0].integer != 0))
         return island_spec_comb_deopt(jit, m, isl, tlab, args[0].integer);
      return true;
   }
   return island_call_comb_slow(jit, m, isl, tlab);
}

// A Mode A signal that only this island drives is converted back to one byte
// per bit only when its packed words differ from the ones that were last
// compared against the kernel value: most flushes of a combinational output
// see an unchanged value.
static inline bool island_out_memo_ok(const rt_island_t *isl,
                                      const rt_island_sig_t *s)
{
   return isl->mgr->fast
      && (s->flags & (RT_ISIG_TWO_STATE | RT_ISIG_STD_LOGIC9
                      | RT_ISIG_SOLE_OWNER | RT_ISIG_SPEC_ROWF))
         == (RT_ISIG_TWO_STATE | RT_ISIG_SOLE_OWNER)
      && !(s->sig->shared.flags & SIG_F_PACKED)
      && !isl->has_forces && s->ext_write_watch == NULL;
}

static inline bool island_out_memo_hit(const rt_island_t *isl,
                                       const rt_island_sig_t *s)
{
   if (!(s->flags & RT_ISIG_LAST_OUT_VALID))
      return false;
   const uint64_t *src = (const uint64_t *)(isl->state + s->a_off);
   const uint32_t nw = s->nwords * s->nelems;
   if (nw == 1)
      return s->last_out_a == src[0] && s->last_out_b == 0;
   return s->last_out_words != NULL
      && memcmp(s->last_out_words, src, nw * sizeof(uint64_t)) == 0;
}

// Kept out of line so the Verilog island paths that inline
// island_call_comb only pay for the act_on test
__attribute__((noinline))
static bool island_call_comb_act(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                                 tlab_t *tlab)
{
   island_act_prepare(isl);
   const bool ok = island_call_comb_raw(jit, m, isl, tlab);
   island_act_done(isl);
   return ok;
}

static void island_settle_pre_edge_comb_ex(jit_t *jit, rt_model_t *m,
                                           rt_island_t *isl, bool exact_act)
{
   if (!exact_act)
      island_act_invalidate(isl);
   for (int iter = 0; iter < 64; iter++) {
      const bool ok = isl->act_on
         ? island_call_comb_act(jit, m, isl, NULL)
         : island_call_comb_raw(jit, m, isl, NULL);
      if (!ok)
         break;
      if (isl->n_fb_sigs == 0 || !island_check_feedback(isl))
         break;
   }
}

static void island_check_comb_reports(rt_island_t *isl)
{
   if (isl->n_comb_reports == 0 || isl->n_comb_report_hit_words == 0)
      return;

   rt_island_mgr_t *mgr = isl->mgr;
   uint64_t *hwords = (uint64_t *)(isl->state + isl->comb_report_hit_off);
   uint64_t *rwords = (uint64_t *)(isl->state + isl->comb_report_ran_off);

   if (unlikely(mgr->checker_verify)) {
      for (uint32_t w = 0; w < isl->n_comb_report_hit_words; w++) {
         uint64_t rmask = rwords[w];
         if (rmask == 0)
            continue;
         const uint64_t hmask = hwords[w];
         rwords[w] = 0;
         while (rmask != 0) {
            const unsigned bit = __builtin_ctzll(rmask);
            rmask &= rmask - 1u;
            const uint32_t r = w * 64u + bit;
            if (r < isl->n_comb_reports)
               rt_checker_verify_engine_hit(mgr->model, isl->inst_ctx,
                                            isl->comb_reports[r].proc_id,
                                            !!(hmask & (UINT64_C(1) << bit)));
         }
      }
      memset(hwords, 0, isl->n_comb_report_hit_words * 8u);
      return;
   }

   bool any_hit = false;
   for (uint32_t w = 0; w < isl->n_comb_report_hit_words; w++) {
      rwords[w] = 0;
      if (hwords[w] != 0)
         any_hit = true;
   }
   if (any_hit && !isl->in_comb_report_q) {
      isl->in_comb_report_q = true;
      APUSH(mgr->comb_report_q, isl);
   }
}

static inline bool island_call_comb_noact(jit_t *jit, rt_model_t *m,
                                          rt_island_t *isl, tlab_t *tlab)
{
   ISTAT(island_stats_eval(isl));
   island_snapshot_shadows(isl);
   const bool ok = island_call_comb_raw(jit, m, isl, tlab);
   if (ok && unlikely(isl->has_ccone_dis_internal))
      island_ccone_check_dis_sigs(isl);
   if (ok && unlikely(isl->n_comb_reports > 0))
      island_check_comb_reports(isl);
   return ok;
}

static inline bool island_call_comb(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                                    tlab_t *tlab)
{
   ISTAT(island_stats_eval(isl));
   island_snapshot_shadows(isl);
   bool ok;
   if (isl->act_on)
      ok = island_call_comb_act(jit, m, isl, tlab);
   else
      ok = island_call_comb_raw(jit, m, isl, tlab);
   if (ok && unlikely(isl->has_ccone_dis_internal))
      island_ccone_check_dis_sigs(isl);
   if (ok && unlikely(isl->n_comb_reports > 0))
      island_check_comb_reports(isl);
   return ok;
}

static void island_sched_out_sig(rt_model_t *m, rt_island_t *isl,
                                 rt_island_sig_t *s);

static inline void island_flush_comb_out_sig(rt_model_t *m, rt_island_t *isl,
                                             rt_island_sig_t *s)
{
   if (unlikely(s->flags & RT_ISIG_PRUNED))
      return;

   // VHDL combinational signal assignments (<=) take effect in the next delta
   // cycle; using deposit_signal() synchronously during rt_island_eval_dirty()
   // stamps event_delta with the current delta while woken VHDL processes run
   // in the next delta, causing 'event / rising_edge() / falling_edge() to
   // read false.
   if ((s->flags & RT_ISIG_VHDL) && model_can_create_delta(m)) {
      s->flags |= RT_ISIG_VHDL_SCHED;
      if (island_out_memo_ok(isl, s) && island_out_memo_hit(isl, s))
         return;
      island_sched_out_sig(m, isl, s);
   }
   else
      island_sync_out_sig(m, isl, s);
}

static __attribute__((noinline)) bool
island_flush_ext_outs_act(rt_model_t *m, rt_island_t *isl, bool can_delta)
{
   if (unlikely(!isl->act_on || !can_delta || isl->has_forces
                || isl->has_ext_write_watch || isl->ext_out_force_full
                || isl->state[RT_ISLAND_ACT_ALL(isl->nsigs)])) {
      isl->ext_out_force_full = false;
      return false;
   }
   const rt_island_ext_out_desc_t *ed_base = isl->ext_out_descs;
   const uint64_t *wbits =
      (const uint64_t *)(isl->state + RT_ISLAND_ACT_WBITS(isl->nsigs));
   const uint32_t *widx = isl->ext_out_word_idx;
   const uint64_t *emask = isl->ext_out_mask;
   const uint64_t *always = isl->ext_out_always_mask;
   const uint32_t *emap = isl->ext_out_map;
   const uint32_t nw = isl->n_ext_out_words;
   if (likely(always == NULL)) {
      for (uint32_t c = 0; c < nw; c++) {
         const uint32_t w = widx[c];
         uint64_t bm = wbits[w] & emask[c];
         if (likely(bm == 0))
            continue;
         do {
            const uint32_t sidx = (w << 6) + (uint32_t)__builtin_ctzll(bm);
            bm &= bm - 1u;
            const rt_island_ext_out_desc_t *ed = &(ed_base[emap[sidx]]);
            if (likely(ed->src != NULL)) {
               WSTAT_COUNT(&(isl->sigs[ed->sig_idx]), 2);
               if (island_bytes_diff(ed->cur, ed->src, ed->nbytes)) {
                  rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
                  WSTAT_COUNT(os, 3);
                  os->flags |= RT_ISIG_VHDL_SCHED;
                  sched_island_publish(m, os->sig, ed->src, os->sig_offset,
                                       os->width * os->nelems);
               }
            }
            else if (ed->word != NULL) {
               rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
               os->flags |= RT_ISIG_VHDL_SCHED;
               if ((os->flags & RT_ISIG_LAST_OUT_VALID)
                   && os->last_out_a == *ed->word && os->last_out_b == 0
                   && !isl->has_forces && os->ext_write_watch == NULL)
                  continue;
               island_sched_out_sig(m, isl, os);
            }
            else
               island_flush_comb_out_sig(m, isl, &(isl->sigs[ed->sig_idx]));
         } while (bm != 0);
      }
      return true;
   }
   for (uint32_t c = 0; c < nw; c++) {
      const uint32_t w = widx[c];
      uint64_t bm = (wbits[w] | always[c]) & emask[c];
      while (bm != 0) {
         const uint32_t sidx = (w << 6) + (uint32_t)__builtin_ctzll(bm);
         bm &= bm - 1u;
         const rt_island_ext_out_desc_t *ed = &(ed_base[emap[sidx]]);
         if (likely(ed->src != NULL)) {
            WSTAT_COUNT(&(isl->sigs[ed->sig_idx]), 2);
            if (island_bytes_diff(ed->cur, ed->src, ed->nbytes)) {
               rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
               WSTAT_COUNT(os, 3);
               os->flags |= RT_ISIG_VHDL_SCHED;
               sched_island_publish(m, os->sig, ed->src, os->sig_offset,
                                    os->width * os->nelems);
            }
         }
         else if (ed->word != NULL) {
            rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
            os->flags |= RT_ISIG_VHDL_SCHED;
            if ((os->flags & RT_ISIG_LAST_OUT_VALID)
                && os->last_out_a == *ed->word && os->last_out_b == 0
                && !isl->has_forces && os->ext_write_watch == NULL)
               continue;
            island_sched_out_sig(m, isl, os);
         }
         else
            island_flush_comb_out_sig(m, isl, &(isl->sigs[ed->sig_idx]));
      }
   }
   return true;
}

static inline void island_flush_ext_outs(rt_model_t *m, rt_island_t *isl)
{
   const uint32_t n_ext = isl->n_ext_out_descs;
   if (n_ext == 0)
      return;
   const rt_island_ext_out_desc_t *ed = isl->ext_out_descs;
   const bool can_delta = model_can_create_delta(m);
   for (uint32_t j = 0; j < n_ext; j++, ed++) {
      if (likely(ed->src != NULL && can_delta)) {
         WSTAT_COUNT(&(isl->sigs[ed->sig_idx]), 2);
         if (island_bytes_diff(ed->cur, ed->src, ed->nbytes)) {
            rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
            WSTAT_COUNT(os, 3);
            os->flags |= RT_ISIG_VHDL_SCHED;
            sched_deposit(m, os->sig, ed->src, os->sig_offset,
                          os->width * os->nelems, 0, false);
         }
      }
      else if (ed->word != NULL && can_delta) {
         // island_flush_comb_out_sig for a one-word packed output whose
         // value is the one last scheduled
         rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
         os->flags |= RT_ISIG_VHDL_SCHED;
         if ((os->flags & RT_ISIG_LAST_OUT_VALID)
             && os->last_out_a == *ed->word && os->last_out_b == 0
             && !isl->has_forces && os->ext_write_watch == NULL)
            continue;
         island_sched_out_sig(m, isl, os);
      }
      else
         island_flush_comb_out_sig(m, isl, &(isl->sigs[ed->sig_idx]));
   }
}

static void island_flush_port_mirrors_vhdl(rt_model_t *m, rt_island_t *isl)
{
   for (uint32_t i = 0; i < isl->n_port_mirrors; i++) {
      const rt_island_port_mirror_t *pm = &(isl->port_mirrors[i]);
      if (!pm->active || !pm->is_out)
         continue;
      const rt_island_sig_t *s = &(isl->sigs[pm->parent_sig_idx]);
      rt_signal_t *csig = pm->child_sig;
      const uint32_t local_off = pm->elem_off;
      const uint32_t local_cnt = pm->width;

      if (s->flags & RT_ISIG_STD_LOGIC9) {
         const size_t elem_sz = s->elem_size;
         const size_t nbytes = (size_t)local_cnt * elem_sz;
         const uint8_t *src = isl->state + s->a_off + (size_t)local_off * elem_sz;
         if (memcmp(csig->shared.data, src, nbytes) != 0)
            deposit_signal(m, csig, src, 0, (int)local_cnt);
      }
      else {
         uint8_t stack_buf[256];
         uint8_t *heap_buf = NULL;
         uint8_t *out_bytes = stack_buf;
         if (local_cnt > sizeof(stack_buf)) {
            heap_buf = xmalloc(local_cnt);
            out_bytes = heap_buf;
         }
         const uint32_t width = s->width;
         const uint32_t nwords = s->nwords;
         const bool is_std = island_sig_is_std(csig, s->flags);
         const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
         const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
         const uint64_t *src_b = two_state
            ? NULL : (const uint64_t *)(isl->state + s->b_off);
         const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
         const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
         const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

         for (uint32_t k = 0; k < local_cnt; k++) {
            const uint32_t pos = local_off + k;
            const uint32_t e = pos / width;
            if (unlikely(rowf && rf[e])) {
               out_bytes[k] = rx[pos];
               continue;
            }
            const uint32_t bit = width - 1u - (pos % width);
            const uint64_t *ea = src_a + e * nwords;
            const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
            const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
            const uint8_t b = eb != NULL
               ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
            const uint8_t sv = (uint8_t)(a | (b << 1));
            out_bytes[k] = is_std ? sv_to_std_logic(sv) : sv;
         }

         if (memcmp(csig->shared.data, out_bytes, local_cnt) != 0)
            deposit_signal(m, csig, out_bytes, 0, (int)local_cnt);

         free(heap_buf);
      }
   }
}

static inline void island_flush_ext_outs_vhdl_full(rt_model_t *m,
                                                   rt_island_t *isl)
{
   const uint32_t n_ext = isl->n_ext_out_descs;
   if (n_ext == 0)
      return;
   const rt_island_ext_out_desc_t *ed = isl->ext_out_descs;
   const bool can_delta = model_can_create_delta(m);
   for (uint32_t j = 0; j < n_ext; j++, ed++) {
      if (likely(ed->src != NULL && can_delta)) {
         WSTAT_COUNT(&(isl->sigs[ed->sig_idx]), 2);
         if (island_bytes_diff(ed->cur, ed->src, ed->nbytes)) {
            rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
            WSTAT_COUNT(os, 3);
            os->flags |= RT_ISIG_VHDL_SCHED;
            sched_island_publish(m, os->sig, ed->src, os->sig_offset,
                                 os->width * os->nelems);
         }
      }
      else if (ed->word != NULL && can_delta) {
         rt_island_sig_t *os = &(isl->sigs[ed->sig_idx]);
         os->flags |= RT_ISIG_VHDL_SCHED;
         if ((os->flags & RT_ISIG_LAST_OUT_VALID)
             && os->last_out_a == *ed->word && os->last_out_b == 0
             && !isl->has_forces && os->ext_write_watch == NULL)
            continue;
         island_sched_out_sig(m, isl, os);
      }
      else
         island_flush_comb_out_sig(m, isl, &(isl->sigs[ed->sig_idx]));
   }
}

static inline void island_flush_ext_outs_vhdl(rt_model_t *m, rt_island_t *isl)
{
   if (unlikely(isl->ext_out_mask != NULL)
       && likely(island_flush_ext_outs_act(m, isl, model_can_create_delta(m)))) {
      if (unlikely(isl->has_active_port_mirrors))
         island_flush_port_mirrors_vhdl(m, isl);
      return;
   }
   island_flush_ext_outs_vhdl_full(m, isl);
   if (unlikely(isl->has_active_port_mirrors))
      island_flush_port_mirrors_vhdl(m, isl);
}

static __attribute__((noinline)) bool
island_eval_act_member(jit_t *jit, rt_model_t *m, rt_island_t *isl,
                       tlab_t *tlab)
{
   ISTAT(island_stats_eval(isl));
   island_snapshot_shadows(isl);
   if (!island_call_comb_act(jit, m, isl, tlab))
      return false;
   if (unlikely(isl->has_ccone_dis_internal))
      island_ccone_check_dis_sigs(isl);
   if (unlikely(isl->n_comb_reports > 0))
      island_check_comb_reports(isl);

   island_after_comb(isl);
   if (isl->n_direct_comb_descs > 0)
      island_comb_direct_outs(isl);

   island_flush_ext_outs_vhdl(m, isl);
   if (unlikely(isl->n_obs_sigs > 0)) {
      for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->obs_sigs[j]]));
   }
   return true;
}

// One evaluation of a dirty cluster member (island_eval_cluster)
static inline bool island_eval_cluster_member(jit_t *jit, rt_model_t *m,
                                              rt_island_t *isl, tlab_t *tlab)
{
   if (island_vhdl_muted(isl)) {
      isl->dirty = false;
      isl->has_dirty_inputs = false;
      return true;
   }
   if (isl->has_dirty_inputs) {
      isl->has_dirty_inputs = false;
      island_sync_dirty_inputs(isl);
   }

   if (isl->eval_handle == JIT_HANDLE_INVALID)
      return true;

   if (isl->act_on)
      return island_eval_act_member(jit, m, isl, tlab);

   if (!island_call_comb_noact(jit, m, isl, tlab))
      return false;

   island_after_comb(isl);
   if (isl->n_direct_comb_descs > 0)
      island_comb_direct_outs(isl);

   island_flush_ext_outs(m, isl);
   if (unlikely(isl->has_active_port_mirrors))
      island_flush_port_mirrors_vhdl(m, isl);
   if (unlikely(isl->n_obs_sigs > 0)) {
      for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->obs_sigs[j]]));
   }
   return true;
}

// island_eval_cluster on the cluster's dirty bitmap: the same members in
// the same order, found without reading the header of every clean member
// between the dirty ones (the bitmap mirrors islands[k]->dirty through
// island_mark_dirty and island_clear_dirty).  A member marked dirty at a
// later position while the pass runs is evaluated in this pass, one at an
// earlier position (or itself) in the next, as in the island scan.
static bool island_eval_cluster_bits(jit_t *jit, rt_model_t *m,
                                     rt_super_island_t *cl, tlab_t *tlab)
{
   uint64_t *const bits = cl->dirty_bits;
   const uint32_t nw = cl->n_dirty_words;
   bool ok = true;
   uint32_t k = cl->min_dirty_pos;
   for (;;) {
      uint32_t w = k >> 6;
      if (w >= nw)
         break;
      uint64_t word = bits[w] & (~UINT64_C(0) << (k & 63));
      while (word == 0 && ++w < nw)
         word = bits[w];
      if (word == 0)
         break;
      k = (w << 6) + __builtin_ctzll(word);
      bits[w] &= ~(UINT64_C(1) << (k & 63));

      rt_island_t *isl = cl->islands[k];
      assert(isl->topo_pos == k);
      if (unlikely(!isl->dirty)) {   // Cleared without island_clear_dirty
         k++;
         continue;
      }
      cl->dirty_count--;
      isl->dirty = false;
      if (!island_eval_cluster_member(jit, m, isl, tlab)) {
         ok = false;
         break;
      }
      k++;
   }

   if (ok) {
      uint32_t min_pos = UINT32_MAX;
      if (unlikely(cl->dirty_count > 0)) {
         for (uint32_t i = 0; i < nw; i++) {
            if (bits[i] != 0) {
               min_pos = (i << 6) + __builtin_ctzll(bits[i]);
               break;
            }
         }
      }
      if (min_pos < cl->n_islands) {
         cl->min_dirty_pos = min_pos;
         cl->has_dirty = true;
         APUSH(cl->islands[0]->mgr->dirty_clusters, cl);
      }
      else {
         cl->has_dirty = false;
         cl->min_dirty_pos = UINT32_MAX;
         cl->dirty_count = 0;
      }
   }
   return ok;
}

static bool island_eval_cluster(jit_t *jit, rt_model_t *m,
                                rt_super_island_t *cl, tlab_t *tlab)
{
   ISTAT(island_stats.cl_evals++);
   if (likely(cl->dirty_bits != NULL))
      return island_eval_cluster_bits(jit, m, cl, tlab);

   bool ok = true;
   for (uint32_t k = cl->min_dirty_pos;
        k < cl->n_islands && cl->dirty_count > 0; k++) {
      rt_island_t *isl = cl->islands[k];
      if (!isl->dirty)
         continue;
      cl->dirty_count--;
      isl->dirty = false;
      if (isl->has_dirty_inputs) {
         isl->has_dirty_inputs = false;
         island_sync_dirty_inputs(isl);
      }

      if (isl->eval_handle == JIT_HANDLE_INVALID)
         continue;

      if (isl->act_on) {
         if (!island_eval_act_member(jit, m, isl, tlab)) {
            ok = false;
            break;
         }
         continue;
      }

      if (!island_call_comb_noact(jit, m, isl, tlab)) {
         ok = false;
         break;
      }

      island_after_comb(isl);
      if (isl->n_direct_comb_descs > 0)
         island_comb_direct_outs(isl);

      island_flush_ext_outs(m, isl);
      if (unlikely(isl->n_obs_sigs > 0)) {
         for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
            island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->obs_sigs[j]]));
      }
   }

   if (ok) {
      if (unlikely(cl->dirty_count > 0)) {
         uint32_t min_pos = UINT32_MAX;
         for (uint32_t m_idx = 0; m_idx < cl->n_islands; m_idx++) {
            if (cl->islands[m_idx]->dirty) {
               min_pos = m_idx;
               break;
            }
         }
         if (min_pos < cl->n_islands) {
            cl->min_dirty_pos = min_pos;
            cl->has_dirty = true;
            APUSH(cl->islands[0]->mgr->dirty_clusters, cl);
         }
         else {
            cl->has_dirty = false;
            cl->min_dirty_pos = UINT32_MAX;
            cl->dirty_count = 0;
         }
      }
      else {
         cl->has_dirty = false;
         cl->min_dirty_pos = UINT32_MAX;
         cl->dirty_count = 0;
      }
   }
   return ok;
}

static bool island_eval_cluster_mt(jit_t *jit, rt_super_island_t *cl,
                                   tlab_t *tlab)
{
   bool ok = true;
   const uint32_t sync_start = cl->min_dirty_pos;
   uint32_t sync_end = 0;
   uint32_t redo_pos = UINT32_MAX;

   for (uint32_t k = cl->min_dirty_pos;
        k < cl->n_islands && cl->dirty_count > 0; k++) {
      rt_island_t *isl = cl->islands[k];
      if (!isl->dirty)
         continue;
      cl->dirty_count--;
      isl->dirty = false;
      if (isl->has_dirty_inputs) {
         isl->has_dirty_inputs = false;
         island_sync_dirty_inputs(isl);
      }

      if (isl->eval_handle == JIT_HANDLE_INVALID)
         continue;

      if (!island_call_comb(jit, isl->model, isl, tlab)) {
         ok = false;
         break;
      }

      if (unlikely(isl->n_fb_sigs > 0) && island_check_feedback(isl))
         isl->mt_fb_changed = true;

      if (isl->is_vhdl) {
         // Applied on the main thread in the next delta
         if (isl->n_direct_comb_outs > 0)
            isl->mt_defer_direct = true;
         if (isl->n_ext_out_sigs > 0 || unlikely(isl->n_obs_sigs > 0)
             || unlikely(isl->n_port_mirrors > 0)) {
            isl->need_sync_out = true;
            sync_end = k + 1;
         }
         continue;
      }

      for (uint32_t j = 0; j < isl->n_direct_comb_outs; j++) {
         const rt_island_sig_t *src_s = &(isl->sigs[isl->direct_comb_outs[j]]);
         const bool is_direct = !!(src_s->flags & RT_ISIG_DIRECT_LINK);
         if (!is_direct && (src_s->n_direct_targets == 0 || isl->has_forces))
            continue;
         for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
            rt_island_sig_t *dst_s = src_s->direct_targets[t];
            if (!is_direct && dst_s->isl->has_forces)
               continue;
            assert(dst_s->isl->cluster == cl);
            if (island_copy_direct_target(src_s, t)
                && (dst_s->flags & RT_ISIG_COMB_READ)
                && dst_s->isl->eval_handle != JIT_HANDLE_INVALID) {
               if (!dst_s->isl->dirty) {
                  dst_s->isl->dirty = true;
                  cl->dirty_count++;
                  if (dst_s->isl->topo_pos <= k)
                     redo_pos = MIN(redo_pos, dst_s->isl->topo_pos);
               }
            }
         }
      }

      if (isl->n_ext_out_sigs > 0 || unlikely(isl->n_obs_sigs > 0)
          || unlikely(isl->n_port_mirrors > 0)) {
         isl->need_sync_out = true;
         sync_end = k + 1;
      }
   }

   if (ok) {
      if (cl->dirty_bits != NULL)
         memset(cl->dirty_bits, 0, cl->n_dirty_words * sizeof(uint64_t));
      if (unlikely(redo_pos != UINT32_MAX)) {
         // A direct wire back to an island earlier in the order (a cycle
         // in the island graph) changed: the main thread requeues the
         // cluster for the next pass as island_eval_cluster() does
         uint32_t n_dirty = 0;
         for (uint32_t k = redo_pos; k < cl->n_islands; k++) {
            if (cl->islands[k]->dirty) {
               n_dirty++;
               if (cl->dirty_bits != NULL)
                  cl->dirty_bits[k >> 6] |= UINT64_C(1) << (k & 63);
            }
         }
         cl->has_dirty = n_dirty > 0;
         cl->min_dirty_pos = n_dirty > 0 ? redo_pos : UINT32_MAX;
         cl->dirty_count = n_dirty;
         cl->mt_requeue = n_dirty > 0;
      }
      else {
         cl->has_dirty = false;
         cl->min_dirty_pos = UINT32_MAX;
         cl->dirty_count = 0;
      }
      cl->mt_sync_start = sync_start;
      cl->mt_sync_end = sync_end;
   }
   return ok;
}

static bool island_eval_solo_mt(jit_t *jit, rt_island_t *isl, tlab_t *tlab)
{
   if (island_vhdl_muted(isl)) {
      isl->dirty = false;
      isl->has_dirty_inputs = false;
      return true;
   }
   if (!isl->dirty)
      return true;
   isl->dirty = false;
   if (isl->has_dirty_inputs) {
      isl->has_dirty_inputs = false;
      island_sync_dirty_inputs(isl);
   }

   if (isl->eval_handle == JIT_HANDLE_INVALID)
      return true;

   if (!island_call_comb(jit, isl->model, isl, tlab))
      return false;

   if (unlikely(isl->n_fb_sigs > 0) && island_check_feedback(isl))
      isl->mt_fb_changed = true;

   const uint32_t n_outs = isl->mgr->hier_built
      ? isl->n_ext_out_sigs : isl->n_out_sigs;
   if (n_outs > 0 || unlikely(isl->n_obs_sigs > 0))
      isl->need_sync_out = true;
   return true;
}

static bool island_sample_domain(jit_t *jit, rt_island_domain_t *dom,
                                 tlab_t *tlab);

static bool island_eval_ff_island_mt(jit_t *jit, rt_island_t *isl,
                                     tlab_t *tlab)
{
   rt_island_domain_t *dom = isl->ff_pending_head;
   isl->ff_pending_head = NULL;
   isl->ff_pending_tail = NULL;

   bool ok = true;
   while (dom != NULL) {
      rt_island_domain_t *next = dom->ff_batch_next;
      dom->ff_batch_next = NULL;
      if (ok && !island_sample_domain(jit, dom, tlab))
         ok = false;
      dom = next;
   }
   return ok;
}

static void island_pool_work(rt_island_pool_t *pool, tlab_t *tlab)
{
   const rt_island_task_kind_t kind = pool->task_kind;
   void *const *items = pool->items;
   const uint32_t n = pool->n_items;
   const uint32_t chunk = pool->chunk;
   jit_t *jit = pool->jit;

   for (;;) {
      if (unlikely(relaxed_load(&pool->failed) != 0))
         break;

      const uint32_t start = relaxed_fetch_add(&pool->next_idx, chunk);
      if (start >= n)
         break;

      const uint32_t end = MIN(start + chunk, n);
      for (uint32_t i = start; i < end; i++) {
         bool ok = true;
         switch (kind) {
         case ISLAND_TASK_EVAL_FF:
            ok = island_eval_ff_island_mt(jit, items[i], tlab);
            break;
         case ISLAND_TASK_EVAL_DIRTY_CLUSTERS:
            ok = island_eval_cluster_mt(jit, items[i], tlab);
            break;
         case ISLAND_TASK_EVAL_DIRTY_ISLANDS:
            ok = island_eval_solo_mt(jit, items[i], tlab);
            break;
         case ISLAND_TASK_EVAL_SVA: {
            rt_sva_batch_item_t *it = items[i];
            if (!it->already_ticked)
               (void)sva_tick(it->sva, it->leaves, it->disable);
            break;
         }
         case ISLAND_TASK_NONE:
            break;
         }
         if (unlikely(!ok)) {
            atomic_store(&pool->failed, 1);
            return;
         }
      }
   }
}

static void *island_worker_entry(void *arg)
{
   mspace_stack_limit(MSPACE_CURRENT_FRAME);
   jit_init_thread();

   rt_island_worker_t *w = arg;
   rt_island_pool_t *pool = w->pool;
   uint64_t my_epoch = 0;

   for (;;) {
      bool got_work = false;
      for (int spin = 0; spin < RT_ISLAND_SPIN_ITERS; spin++) {
         if (unlikely(load_acquire(&pool->stop))) {
            jit_exit_thread();
            return NULL;
         }
         const uint64_t ep = load_acquire(&pool->epoch);
         if (ep != my_epoch) {
            my_epoch = ep;
            got_work = true;
            break;
         }
         spin_wait();
      }

      if (!got_work) {
         island_mutex_lock(&pool->park_mtx);
         atomic_fetch_add(&pool->n_parked, 1);
         while (!load_acquire(&pool->stop)
                && load_acquire(&pool->epoch) == my_epoch)
            island_cond_wait(&pool->park_cv, &pool->park_mtx);
         atomic_fetch_add(&pool->n_parked, -1);
         island_mutex_unlock(&pool->park_mtx);

         if (load_acquire(&pool->stop)) {
            jit_exit_thread();
            return NULL;
         }
         const uint64_t ep = load_acquire(&pool->epoch);
         if (ep == my_epoch)
            continue;
         my_epoch = ep;
      }

      tlab_reset(w->tlab);
      island_pool_work(pool, w->tlab);
      tlab_reset(w->tlab);

      atomic_fetch_add(&pool->done_count, 1);
   }
}

static rt_island_pool_t *island_pool_ensure(rt_island_mgr_t *mgr, jit_t *jit)
{
   const int req = opt_get_int(OPT_SIM_THREADS);
   if (req <= 1)
      return NULL;

   if (mgr->pool != NULL)
      return mgr->pool;

   const uint32_t nthreads = (uint32_t)MIN(req, MAX_THREADS);
   rt_island_pool_t *pool = xcalloc(sizeof(rt_island_pool_t));
   pool->jit = jit;
   pool->model = mgr->model;
   pool->mgr = mgr;
   pool->nthreads = nthreads;
   pool->nworkers = nthreads - 1u;
   pool->workers = xcalloc_aligned(_Alignof(rt_island_worker_t),
                                   pool->nworkers * sizeof(rt_island_worker_t));
   assert_type_aligned(pool->workers);
   island_mutex_init(&pool->park_mtx);
   island_cond_init(&pool->park_cv);

   for (uint32_t i = 0; i < pool->nworkers; i++) {
      rt_island_worker_t *w = &(pool->workers[i]);
      w->pool = pool;
      w->idx = i + 1u;
      w->tlab = tlab_acquire(jit);
      w->thread = thread_create(island_worker_entry, w, "island %u", i + 1u);
   }

   mgr->pool = pool;
   return pool;
}

static bool island_pool_run(rt_island_pool_t *pool,
                            rt_island_task_kind_t kind,
                            void *const *items, uint32_t n_items,
                            tlab_t *main_tlab)
{
   if (kind != ISLAND_TASK_EVAL_SVA) {
      rt_island_mgr_t *mgr = pool->mgr;
      for (unsigned i = 0; i < mgr->islands.count; i++) {
         rt_island_t *isl = mgr->islands.items[i];
         if (isl->spec != NULL && !isl->spec->pinned) {
            isl->spec->pinned = true;
            if (isl->spec_a)
               island_spec_demote(isl, RT_ISLAND_DEOPT_STATE);
         }
      }
   }

   pool->task_kind = kind;
   pool->items = items;
   pool->n_items = n_items;
   pool->chunk = MAX(1u, (n_items + pool->nthreads * 3u - 1u)
                         / (pool->nthreads * 3u));
   relaxed_store(&pool->next_idx, 0);
   relaxed_store(&pool->failed, 0);
   relaxed_store(&pool->done_count, 0);

   const uint64_t next_epoch = pool->epoch + 1u;
   atomic_store(&pool->epoch, next_epoch);

   if (atomic_load(&pool->n_parked) > 0) {
      island_mutex_lock(&pool->park_mtx);
      island_cond_broadcast(&pool->park_cv);
      island_mutex_unlock(&pool->park_mtx);
   }

   island_pool_work(pool, main_tlab);

   while (load_acquire(&pool->done_count) < pool->nworkers)
      spin_wait();

   pool->task_kind = ISLAND_TASK_NONE;
   pool->items = NULL;
   return atomic_load(&pool->failed) == 0;
}

uint32_t rt_island_eval_sva_batch(jit_t *jit, rt_model_t *m,
                                  rt_island_mgr_t **mgr_p,
                                  rt_sva_batch_item_t *items, uint32_t count,
                                  tlab_t *tlab)
{
   if (count == 0)
      return 0;

   const int nthreads = opt_get_int(OPT_SIM_THREADS);
   if (nthreads <= 1) {
      for (uint32_t i = 0; i < count; i++) {
         if (!items[i].already_ticked)
            (void)sva_tick(items[i].sva, items[i].leaves, items[i].disable);
      }
      return 0;
   }

   rt_island_mgr_t *mgr = *mgr_p;
   if (mgr == NULL) {
      mgr = rt_island_mgr_new(m);
      *mgr_p = mgr;
   }

   if (count < RT_SVA_MT_THRESHOLD) {
      for (uint32_t i = 0; i < count; i++) {
         if (!items[i].already_ticked)
            (void)sva_tick(items[i].sva, items[i].leaves, items[i].disable);
      }
      if (!mgr->mt_gate_sva.use_mt) {
         mgr->mt_gate_sva.probes_done++;
         if (mgr->mt_gate_sva.probes_done >= 8)
            return 256u;
      }
      return 0;
   }

   bool do_probe = false;
   const bool try_mt = island_mt_gate_should_run(&mgr->mt_gate_sva, &do_probe);
   if (!try_mt) {
      const uint64_t t0 = do_probe ? get_timestamp_ns() : 0;
      for (uint32_t i = 0; i < count; i++) {
         if (!items[i].already_ticked)
            (void)sva_tick(items[i].sva, items[i].leaves, items[i].disable);
      }
      if (do_probe) {
         const uint64_t dt = get_timestamp_ns() - t0;
         mgr->mt_gate_sva.use_mt = (dt >= RT_SVA_MT_MIN_BATCH_NS);
         mgr->mt_gate_sva.probes_done++;
         if (mgr->mt_gate_sva.probes_done == 1)
            mgr->mt_gate_sva.next_probe = 64u;
         else if (mgr->mt_gate_sva.probes_done == 2)
            mgr->mt_gate_sva.next_probe = 128u;
         else if (mgr->mt_gate_sva.probes_done == 3)
            mgr->mt_gate_sva.next_probe = 256u;
         else
            mgr->mt_gate_sva.next_probe = 2048u;
      }
      if (!mgr->mt_gate_sva.use_mt && mgr->mt_gate_sva.next_probe > 0) {
         const uint32_t skip = mgr->mt_gate_sva.next_probe;
         mgr->mt_gate_sva.next_probe = 0;
         return skip;
      }
      return 0;
   }

   mgr->mt_sva_ptrs.count = 0;
   for (uint32_t i = 0; i < count; i++)
      APUSH(mgr->mt_sva_ptrs, &(items[i]));

   rt_island_pool_t *pool = island_pool_ensure(mgr, jit);
   (void)island_pool_run(pool, ISLAND_TASK_EVAL_SVA,
                         (void *const *)mgr->mt_sva_ptrs.items,
                         count, tlab);
   return 0;
}

static void island_sync_out_island(rt_model_t *m, rt_island_t *isl)
{
   if (isl->mgr->hier_built) {
      if (isl->act_on)
         island_flush_ext_outs_vhdl(m, isl);
      else
         island_flush_ext_outs(m, isl);
   }
   else {
      for (uint32_t j = 0; j < isl->n_out_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->out_sigs[j]]));
   }
   if (unlikely(isl->n_obs_sigs > 0)) {
      for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->obs_sigs[j]]));
   }
}

static inline bool island_has_pending_vhdl_ff(const rt_island_t *isl)
{
   return isl->pending_vhdl_ff != 0;
}

static inline bool cluster_has_pending_vhdl_ff(const rt_super_island_t *cl)
{
   return cl->pending_vhdl_ff != 0;
}

static bool island_eval_dirty_clusters(jit_t *jit, rt_model_t *m,
                                       rt_island_mgr_t *mgr, tlab_t *tlab,
                                       bool sv_only)
{
   if (mgr->dirty_clusters.count == 0)
      return true;

   const bool skip_vhdl = sv_only && mgr->has_vhdl;
   const int nthreads = opt_get_int(OPT_SIM_THREADS);
   unsigned n = mgr->dirty_clusters.count;
   bool do_probe = false;
   const bool try_mt = (nthreads > 1 && n >= RT_ISLAND_MT_DIRTY_THRESHOLD)
      && island_mt_gate_should_run(&mgr->mt_gate_cl, &do_probe);
   if (!try_mt) {
      const uint64_t t0 = do_probe ? get_timestamp_ns() : 0;
      bool ok = true;
      for (unsigned i = 0; i < n; i++) {
         rt_super_island_t *cl = mgr->dirty_clusters.items[i];
         if (!cl->has_dirty)
            continue;
         if (unlikely(cluster_has_pending_vhdl_ff(cl)
                      || (skip_vhdl && cl->is_vhdl))) {
            APUSH(mgr->dirty_clusters, cl);
            continue;
         }
         if (!island_eval_cluster(jit, m, cl, tlab)) {
            ok = false;
            break;
         }
      }

      if (mgr->dirty_clusters.count > n) {
         memmove(mgr->dirty_clusters.items, mgr->dirty_clusters.items + n,
                 (mgr->dirty_clusters.count - n) * sizeof(rt_super_island_t *));
         mgr->dirty_clusters.count -= n;
      }
      else
         mgr->dirty_clusters.count = 0;

      if (do_probe && ok)
         island_mt_gate_record(&mgr->mt_gate_cl, get_timestamp_ns() - t0);

      return ok;
   }

   island_build_mt_deps(mgr);

   mgr->mt_cl_work_q.count = 0;
   for (unsigned i = 0; i < n; i++) {
      rt_super_island_t *cl = mgr->dirty_clusters.items[i];
      if (!cl->has_dirty)
         continue;
      if (unlikely(cluster_has_pending_vhdl_ff(cl)
                   || (skip_vhdl && cl->is_vhdl)))
         APUSH(mgr->dirty_clusters, cl);
      else
         APUSH(mgr->mt_cl_work_q, cl);
   }
   if (mgr->dirty_clusters.count > n) {
      memmove(mgr->dirty_clusters.items, mgr->dirty_clusters.items + n,
              (mgr->dirty_clusters.count - n) * sizeof(rt_super_island_t *));
      mgr->dirty_clusters.count -= n;
   }
   else
      mgr->dirty_clusters.count = 0;

   bool ok = true;
   while (ok && mgr->mt_cl_work_q.count > 0) {
      mgr->mt_cl_wave_q.count = 0;
      mgr->mt_cl_rem_q.count = 0;

      if (!mgr->mt_has_comb_deps) {
         for (unsigned i = 0; i < mgr->mt_cl_work_q.count; i++) {
            rt_super_island_t *cl = mgr->mt_cl_work_q.items[i];
            if (cl->has_dirty)
               APUSH(mgr->mt_cl_wave_q, cl);
         }
      }
      else {
         const uint32_t tag = ++mgr->mt_wave_tag;
         for (unsigned i = 0; i < mgr->mt_cl_work_q.count; i++) {
            rt_super_island_t *cl = mgr->mt_cl_work_q.items[i];
            if (!cl->has_dirty)
               continue;
            bool dep_in_wave = false;
            for (uint32_t d = 0; d < cl->n_comb_deps; d++) {
               if (cl->comb_deps[d]->mt_wave_tag == tag) {
                  dep_in_wave = true;
                  break;
               }
            }
            if (dep_in_wave)
               APUSH(mgr->mt_cl_rem_q, cl);
            else {
               cl->mt_wave_tag = tag;
               APUSH(mgr->mt_cl_wave_q, cl);
            }
         }
      }

      if (mgr->mt_cl_wave_q.count == 0)
         break;

      if (mgr->mt_cl_wave_q.count < RT_ISLAND_MT_DIRTY_THRESHOLD) {
         for (unsigned i = 0; i < mgr->mt_cl_wave_q.count; i++) {
            rt_super_island_t *cl = mgr->mt_cl_wave_q.items[i];
            if (cl->has_dirty && !island_eval_cluster(jit, m, cl, tlab)) {
               ok = false;
               break;
            }
         }
      }
      else {
         mgr->mt_cl_safe_q.count = 0;
         for (unsigned i = 0; i < mgr->mt_cl_wave_q.count; i++) {
            rt_super_island_t *cl = mgr->mt_cl_wave_q.items[i];
            bool cl_safe = true;
            for (uint32_t k = cl->min_dirty_pos; k < cl->n_islands; k++) {
               rt_island_t *isl = cl->islands[k];
               if (isl->has_ccone_dis_expr || isl->n_comb_reports > 0
                   || (isl->eval_handle != JIT_HANDLE_INVALID
                       && !jit_prepare_call(jit, isl->eval_handle, 1u)))
                  cl_safe = false;
            }
            cl->mt_eval_on_main = !cl_safe;
            if (cl_safe)
               APUSH(mgr->mt_cl_safe_q, cl);
         }

         if (mgr->mt_cl_safe_q.count < RT_ISLAND_MT_DIRTY_THRESHOLD) {
            for (unsigned i = 0; i < mgr->mt_cl_wave_q.count; i++) {
               rt_super_island_t *cl = mgr->mt_cl_wave_q.items[i];
               if (cl->has_dirty && !island_eval_cluster(jit, m, cl, tlab)) {
                  ok = false;
                  break;
               }
            }
         }
         else {
            rt_island_pool_t *pool = island_pool_ensure(mgr, jit);
            if (!island_pool_run(pool, ISLAND_TASK_EVAL_DIRTY_CLUSTERS,
                                 (void *const *)mgr->mt_cl_safe_q.items,
                                 mgr->mt_cl_safe_q.count, tlab)) {
               ok = false;
            }
            else {
               for (unsigned i = 0; i < mgr->mt_cl_wave_q.count; i++) {
                  rt_super_island_t *cl = mgr->mt_cl_wave_q.items[i];
                  if (cl->mt_eval_on_main) {
                     if (cl->has_dirty
                         && !island_eval_cluster(jit, m, cl, tlab)) {
                        ok = false;
                        break;
                     }
                     continue;
                  }
                  if (cl->is_vhdl) {
                     for (uint32_t k = 0; k < cl->n_islands; k++) {
                        rt_island_t *isl = cl->islands[k];
                        if (isl->mt_fb_changed) {
                           isl->mt_fb_changed = false;
                           island_defer_dirty(isl);
                        }
                        if (isl->mt_defer_direct) {
                           isl->mt_defer_direct = false;
                           island_comb_direct_outs(isl);
                        }
                     }
                  }
                  for (uint32_t k = cl->mt_sync_start; k < cl->mt_sync_end; k++) {
                     rt_island_t *isl = cl->islands[k];
                     if (!isl->need_sync_out)
                        continue;
                     isl->need_sync_out = false;
                     for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++)
                        island_flush_comb_out_sig(m, isl,
                                                  &(isl->sigs[isl->ext_out_sigs[j]]));
                     if (unlikely(isl->n_obs_sigs > 0)) {
                        for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
                           island_flush_comb_out_sig(m, isl,
                                                     &(isl->sigs[isl->obs_sigs[j]]));
                     }
                  }
                  cl->mt_sync_start = 0;
                  cl->mt_sync_end = 0;
                  if (unlikely(cl->mt_requeue)) {
                     cl->mt_requeue = false;
                     APUSH(mgr->dirty_clusters, cl);
                  }
               }
            }
         }
      }

      mgr->mt_cl_work_q.count = 0;
      for (unsigned i = 0; i < mgr->mt_cl_rem_q.count; i++)
         APUSH(mgr->mt_cl_work_q, mgr->mt_cl_rem_q.items[i]);
   }

   if (!ok) {
      for (unsigned i = 0; i < mgr->mt_cl_work_q.count; i++) {
         rt_super_island_t *cl = mgr->mt_cl_work_q.items[i];
         if (cl->has_dirty)
            APUSH(mgr->dirty_clusters, cl);
      }
   }

   return ok;
}

typedef struct {
   jit_t           *jit;
   rt_model_t      *m;
   rt_island_mgr_t *mgr;
   tlab_t          *tlab;
   bool             sv_only;
   bool             ok;
} island_eval_guard_ctx_t;

static bool rt_island_eval_dirty_inner(jit_t *jit, rt_model_t *m,
                                       rt_island_mgr_t *mgr, tlab_t *tlab,
                                       bool sv_only);

static void island_eval_dirty_tramp(void *arg)
{
   island_eval_guard_ctx_t *g = arg;
   island_jit_guarded = true;
   if (g->mgr->fast) {
      jit_batch_ctx_t batch;
      jit_batch_begin(g->jit, &batch);
      island_batch_args = batch.args;
      g->ok = rt_island_eval_dirty_inner(g->jit, g->m, g->mgr, g->tlab,
                                         g->sv_only);
      island_batch_args = NULL;
      jit_batch_end(&batch);
   }
   else
      g->ok = rt_island_eval_dirty_inner(g->jit, g->m, g->mgr, g->tlab,
                                         g->sv_only);
}

static void island_flush_dis_checks(rt_island_mgr_t *mgr)
{
   const unsigned n = mgr->dis_check_q.count;
   if (n == 0)
      return;
   for (unsigned i = 0; i < n; i++) {
      rt_island_t *isl = mgr->dis_check_q.items[i];
      isl->in_dis_check_q = false;
      if (isl->has_dirty_inputs) {
         isl->has_dirty_inputs = false;
         island_sync_dirty_inputs(isl);
      }
      island_ccone_check_dis_sigs(isl);
   }
   mgr->dis_check_q.count = 0;
}

static bool rt_island_eval_dirty_mode(jit_t *jit, rt_model_t *m,
                                      rt_island_mgr_t *mgr, tlab_t *tlab,
                                      bool sv_only)
{
   if (mgr == NULL
       || (mgr->dirty_q.count == 0 && mgr->dirty_clusters.count == 0
           && mgr->dis_check_q.count == 0))
      return true;
   if (island_jit_guarded)
      return rt_island_eval_dirty_inner(jit, m, mgr, tlab, sv_only);
   island_eval_guard_ctx_t g = {
      .jit = jit, .m = m, .mgr = mgr, .tlab = tlab, .sv_only = sv_only,
      .ok = false,
   };
   const bool ran = jit_run_guarded(jit, island_eval_dirty_tramp, &g);
   island_jit_guarded = false;
   island_batch_args = NULL;
   return ran && g.ok;
}

static void island_publish_late(rt_island_mgr_t *mgr)
{
   // Signals written by always_comb blocks change after the processes of
   // the first delta cycle have run, as without islands
   mgr->late_pending = false;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->has_reset_late && island_eligible_sv_reset(isl))
         island_mark_dirty(isl);
   }
}

bool rt_island_eval_dirty(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                          tlab_t *tlab)
{
   if (unlikely(island_poison_on) && mgr != NULL)
      island_poison_all(mgr);
   mgr->eval_epoch++;   // island_note_put
   if (unlikely(mgr->late_pending))
      island_publish_late(mgr);
   return rt_island_eval_dirty_mode(jit, m, mgr, tlab, false);
}

bool rt_island_eval_sv_dirty(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                             tlab_t *tlab)
{
   if (unlikely(island_poison_on) && mgr != NULL)
      island_poison_all(mgr);
   return rt_island_eval_dirty_mode(jit, m, mgr, tlab, true);
}

static bool rt_island_eval_dirty_inner(jit_t *jit, rt_model_t *m,
                                       rt_island_mgr_t *mgr, tlab_t *tlab,
                                       bool sv_only)
{
   if (mgr == NULL
       || (mgr->dirty_q.count == 0 && mgr->dirty_clusters.count == 0
           && mgr->dis_check_q.count == 0))
      return true;

   const bool skip_vhdl = sv_only && mgr->has_vhdl;
   bool ok = true;
   if (mgr->dirty_q.count > 0) {
      const int nthreads = opt_get_int(OPT_SIM_THREADS);
      unsigned n = mgr->dirty_q.count;
      bool do_probe = false;
      const bool try_mt = (nthreads > 1 && n >= RT_ISLAND_MT_DIRTY_THRESHOLD)
         && island_mt_gate_should_run(&mgr->mt_gate_isl, &do_probe);

      if (!try_mt) {
         const uint64_t t0 = do_probe ? get_timestamp_ns() : 0;
         for (unsigned i = 0; i < n; i++) {
            rt_island_t *isl = mgr->dirty_q.items[i];
            if (!isl->dirty || island_vhdl_muted(isl)) {
               isl->in_dirty_list = false;
               isl->dirty = false;
               continue;
            }
            if (unlikely(island_has_pending_vhdl_ff(isl)
                         || (skip_vhdl && isl->is_vhdl))) {
               APUSH(mgr->dirty_q, isl);
               continue;
            }
            isl->in_dirty_list = false;
            isl->dirty = false;
            if (isl->has_dirty_inputs) {
               isl->has_dirty_inputs = false;
               island_sync_dirty_inputs(isl);
            }


            if (isl->eval_handle == JIT_HANDLE_INVALID)
               continue;

            if (!island_call_comb(jit, m, isl, tlab)) {
               ok = false;
               break;
            }

            island_after_comb(isl);
            if (isl->n_direct_comb_descs > 0)
               island_comb_direct_outs(isl);
            if (mgr->hier_built) {
               if (isl->act_on)
                  island_flush_ext_outs_vhdl(m, isl);
               else
                  island_flush_ext_outs(m, isl);
            }
            else {
               for (uint32_t j = 0; j < isl->n_out_sigs; j++)
                  island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->out_sigs[j]]));
            }
            if (unlikely(isl->n_obs_sigs > 0)) {
               for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
                  island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->obs_sigs[j]]));
            }
         }

         if (mgr->dirty_q.count > n) {
            memmove(mgr->dirty_q.items, mgr->dirty_q.items + n,
                    (mgr->dirty_q.count - n) * sizeof(rt_island_t *));
            mgr->dirty_q.count -= n;
         }
         else
            mgr->dirty_q.count = 0;

         if (do_probe && ok)
            island_mt_gate_record(&mgr->mt_gate_isl, get_timestamp_ns() - t0);
      }
      else {
         island_build_mt_deps(mgr);

         mgr->mt_isl_work_q.count = 0;
         for (unsigned i = 0; i < n; i++) {
            rt_island_t *isl = mgr->dirty_q.items[i];
            if (!isl->dirty || island_vhdl_muted(isl)) {
               isl->in_dirty_list = false;
               isl->dirty = false;
               continue;
            }
            if (unlikely(island_has_pending_vhdl_ff(isl)
                         || (skip_vhdl && isl->is_vhdl))) {
               APUSH(mgr->dirty_q, isl);
               continue;
            }
            isl->in_dirty_list = false;
            APUSH(mgr->mt_isl_work_q, isl);
         }
         if (mgr->dirty_q.count > n) {
            memmove(mgr->dirty_q.items, mgr->dirty_q.items + n,
                    (mgr->dirty_q.count - n) * sizeof(rt_island_t *));
            mgr->dirty_q.count -= n;
         }
         else
            mgr->dirty_q.count = 0;

         while (ok && mgr->mt_isl_work_q.count > 0) {
            mgr->mt_isl_wave_q.count = 0;
            mgr->mt_isl_rem_q.count = 0;

            if (!mgr->mt_has_comb_deps) {
               for (unsigned i = 0; i < mgr->mt_isl_work_q.count; i++) {
                  rt_island_t *isl = mgr->mt_isl_work_q.items[i];
                  if (isl->dirty)
                     APUSH(mgr->mt_isl_wave_q, isl);
               }
            }
            else {
               const uint32_t tag = ++mgr->mt_wave_tag;
               for (unsigned i = 0; i < mgr->mt_isl_work_q.count; i++) {
                  rt_island_t *isl = mgr->mt_isl_work_q.items[i];
                  if (!isl->dirty)
                     continue;
                  bool dep_in_wave = false;
                  for (uint32_t d = 0; d < isl->n_comb_deps; d++) {
                     if (isl->comb_deps[d]->mt_wave_tag == tag) {
                        dep_in_wave = true;
                        break;
                     }
                  }
                  if (dep_in_wave)
                     APUSH(mgr->mt_isl_rem_q, isl);
                  else {
                     isl->mt_wave_tag = tag;
                     APUSH(mgr->mt_isl_wave_q, isl);
                  }
               }
            }

            if (mgr->mt_isl_wave_q.count == 0)
               break;

            if (mgr->mt_isl_wave_q.count < RT_ISLAND_MT_DIRTY_THRESHOLD) {
               for (unsigned i = 0; i < mgr->mt_isl_wave_q.count; i++) {
                  rt_island_t *isl = mgr->mt_isl_wave_q.items[i];
                  if (!isl->dirty)
                     continue;
                  isl->dirty = false;
                  isl->has_dirty_inputs = false;
                  island_sync_dirty_inputs(isl);
                  if (isl->eval_handle == JIT_HANDLE_INVALID)
                     continue;
                  if (!island_call_comb(jit, m, isl, tlab)) {
                     ok = false;
                     break;
                  }
                  island_after_comb(isl);
                  island_sync_out_island(m, isl);
               }
            }
            else {
               mgr->mt_isl_safe_q.count = 0;
               for (unsigned i = 0; i < mgr->mt_isl_wave_q.count; i++) {
                  rt_island_t *isl = mgr->mt_isl_wave_q.items[i];
                  assert(isl->cluster == NULL && isl->n_direct_comb_outs == 0);
                  const bool safe = !isl->has_ccone_dis_expr
                     && isl->n_comb_reports == 0
                     && ((isl->eval_handle == JIT_HANDLE_INVALID)
                         || jit_prepare_call(jit, isl->eval_handle, 1u));
                  isl->mt_eval_on_main = !safe;
                  if (safe)
                     APUSH(mgr->mt_isl_safe_q, isl);
               }

               if (mgr->mt_isl_safe_q.count < RT_ISLAND_MT_DIRTY_THRESHOLD) {
                  for (unsigned i = 0; i < mgr->mt_isl_wave_q.count; i++) {
                     rt_island_t *isl = mgr->mt_isl_wave_q.items[i];
                     if (!isl->dirty)
                        continue;
                     isl->dirty = false;
                     isl->has_dirty_inputs = false;
                     island_sync_dirty_inputs(isl);
                     if (isl->eval_handle == JIT_HANDLE_INVALID)
                        continue;
                     if (!island_call_comb(jit, m, isl, tlab)) {
                        ok = false;
                        break;
                     }
                     island_after_comb(isl);
                     island_sync_out_island(m, isl);
                  }
               }
               else {
                  rt_island_pool_t *pool = island_pool_ensure(mgr, jit);
                  if (!island_pool_run(pool, ISLAND_TASK_EVAL_DIRTY_ISLANDS,
                                       (void *const *)mgr->mt_isl_safe_q.items,
                                       mgr->mt_isl_safe_q.count, tlab)) {
                     ok = false;
                  }
                  else {
                     for (unsigned i = 0; i < mgr->mt_isl_wave_q.count; i++) {
                        rt_island_t *isl = mgr->mt_isl_wave_q.items[i];
                        if (isl->mt_eval_on_main) {
                           if (!isl->dirty)
                              continue;
                           isl->dirty = false;
                           isl->has_dirty_inputs = false;
                           island_sync_dirty_inputs(isl);
                           if (isl->eval_handle == JIT_HANDLE_INVALID)
                              continue;
                           if (!island_call_comb(jit, m, isl, tlab)) {
                              ok = false;
                              break;
                           }
                           island_after_comb(isl);
                           island_sync_out_island(m, isl);
                           continue;
                        }
                        if (unlikely(isl->mt_fb_changed)) {
                           isl->mt_fb_changed = false;
                           island_defer_dirty(isl);
                        }
                        if (!isl->need_sync_out)
                           continue;
                        isl->need_sync_out = false;
                        island_sync_out_island(m, isl);
                     }
                  }
               }
            }

            mgr->mt_isl_work_q.count = 0;
            for (unsigned i = 0; i < mgr->mt_isl_rem_q.count; i++)
               APUSH(mgr->mt_isl_work_q, mgr->mt_isl_rem_q.items[i]);
         }
      }
   }

   if (ok && mgr->dirty_clusters.count > 0)
      ok = island_eval_dirty_clusters(jit, m, mgr, tlab, sv_only);

   if (ok && unlikely(mgr->dis_check_q.count > 0))
      island_flush_dis_checks(mgr);

   return ok;
}

bool rt_island_has_ff_sample(const rt_island_mgr_t *mgr)
{
   return mgr != NULL
      && (mgr->ff_sample_q.count > 0 || mgr->super_sample_q.count > 0);
}

static void island_dom_note_report_hit(rt_island_domain_t *dom)
{
   rt_island_mgr_t *mgr = dom->isl->mgr;
   if (unlikely(mgr->in_mt_ff)) {
      dom->has_report_hit = true;
      relaxed_store(&mgr->mt_report_hit, 1);
      return;
   }
   if (!dom->in_report_hit_q) {
      dom->in_report_hit_q = true;
      APUSH(mgr->report_hit_q, dom);
   }
}

static void island_dom_verify_reports(rt_model_t *m, rt_island_domain_t *dom)
{
   if (dom->n_reports == 0 || dom->n_report_hit_words == 0)
      return;

   rt_island_t *isl = dom->isl;
   uint64_t *words = (uint64_t *)(isl->next_state + dom->report_hit_off);
   for (uint32_t r = 0; r < dom->n_reports; r++) {
      const bool hit = !!((words[r / 64u] >> (r & 63u)) & 1u);
      rt_checker_verify_engine_hit(m, isl->inst_ctx, dom->reports[r].proc_id,
                                   hit);
   }
   memset(words, 0, dom->n_report_hit_words * 8u);
   dom->has_report_hit = false;
}

static bool island_sample_domain(jit_t *jit, rt_island_domain_t *dom,
                                 tlab_t *tlab)
{
   rt_island_t *isl = dom->isl;
   if (island_vhdl_muted(isl))
      return true;
   const bool is_vhdl = !!(dom->edge_flags
                           & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT
                              | RT_IEDGE_RST_LEVEL));
   if (!is_vhdl && !(isl->mgr->fast && isl->mgr->reset_done && !isl->has_forces)) {
      // Non-island SV processes (e.g. ejected always @*) use blocking deposits
      // whose watch callbacks are deferred to the next delta; sync live inputs
      // from rt_signal_t before sampling SV flip-flops.
      for (uint32_t j = 0; j < isl->n_in_sigs; j++) {
         const rt_island_sig_t *s = &(isl->sigs[isl->in_sigs[j]]);
         if (!(s->flags & RT_ISIG_DIRECT_LINK) && s->sig != NULL
             && !s->in_defer_in)
            island_sync_in_sig(isl, s);
      }
      island_clear_in_dirty(isl);
      isl->has_dirty_inputs = false;
   }
   else if (isl->has_dirty_inputs) {
      if (unlikely(isl->vhdl_pre_edge_synced)) {
         if (isl->pending_vhdl_ff == 0)
            isl->vhdl_pre_edge_synced = 0;
      }
      else {
         island_sync_dirty_inputs(isl);
         isl->has_dirty_inputs = false;
      }
   }

   if (unlikely(dom->needs_presync)) {
      for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
         const rt_island_sig_t *s = &(isl->sigs[dom->write_sigs[j]]);
         if (!(s->flags & RT_ISIG_SPARSE_RAM))
            island_copy_sig_buf(isl->next_state, isl->state, s);
      }
   }
   if (unlikely(isl->has_forces)) {
      for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
         const rt_island_sig_t *s = &(isl->sigs[dom->write_sigs[j]]);
         if (!(s->flags & RT_ISIG_VHDL) || (s->flags & RT_ISIG_SPARSE_RAM))
            continue;
         const rt_island_force_t *f = island_find_force(isl, s->sig_idx);
         if (f != NULL)
            island_restore_saved_force(isl->next_state, s, f);
      }
   }

   jit_scalar_t p1 = { .pointer = isl->inst_ctx };
   jit_scalar_t p2 = { .pointer = isl->state };
   jit_scalar_t result = { .integer = 0 };
   tlab_t null_tlab;
   tlab_t *use_tlab = tlab;
   if (unlikely(use_tlab == NULL)) {
      null_tlab = jit_null_tlab(jit);
      use_tlab = &null_tlab;
   }
   bool ok = true;
   if (likely(island_batch_args != NULL && dom->ff_fn != NULL)) {
      island_batch_args[0] = p1;
      island_batch_args[1] = p2;
      (*dom->ff_fn)(dom->ff_func, NULL, island_batch_args, use_tlab);
      result = island_batch_args[0];
   }
   else if (unlikely(isl->spec != NULL && isl->spec->force_a))
      return island_spec_sample_domain(jit, dom, tlab);
   else if (likely(island_batch_args != NULL)) {
      jit_fastcall_guarded(jit, dom->ff_handle, &result, p1, p2, use_tlab);
      dom->ff_func = jit_try_resolve_native(jit, dom->ff_handle, &dom->ff_fn);
   }
   else if (likely(island_jit_guarded))
      jit_fastcall_guarded(jit, dom->ff_handle, &result, p1, p2, use_tlab);
   else
      ok = jit_fastcall(jit, dom->ff_handle, &result, p1, p2, use_tlab);
   if (tlab != NULL
       && (!isl->mgr->fast
           || unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0)))
      tlab_reset(tlab);
   if (!is_vhdl && ok && unlikely(result.integer & RT_ISLAND_FF_REPORT_HIT)) {
      result.integer &= ~RT_ISLAND_FF_REPORT_HIT;
      if (!isl->mgr->checker_verify)
         island_dom_note_report_hit(dom);
   }
   // SV variants return a deopt code, VHDL ones clear bit 63 (the island's
   // own byte rather than isl->spec, which would miss the cache here)
   if (unlikely(isl->spec_a) && ok
       && unlikely((isl->spec_sv & RT_ISLAND_SPEC_SV_ON)
                   ? result.integer != 0
                   : !(result.integer & (INT64_C(1) << 63))))
      return island_spec_ff_deopt(jit, dom, tlab, result.integer);
   if (ok) {
      dom->ff_dirty_mask |= (uint64_t)result.integer;
      if (unlikely(isl->mgr->checker_verify) && dom->n_reports > 0
          && !isl->mgr->in_mt_ff)
         island_dom_verify_reports(isl->model, dom);
      if (unlikely(isl->mgr->checker_verify) && isl->n_psls > 0
          && !isl->mgr->in_mt_ff)
         island_dom_verify_psl_engine(isl, dom);
   }
   return ok;
}

// The result of a flip-flop function of an SV domain sampled from its
// super-domain entry other than 0, as island_sample_domain takes it
__attribute__((noinline))
static bool island_sample_sdom_result(jit_t *jit, rt_island_domain_t *dom,
                                      tlab_t *tlab, int64_t r)
{
   if (r & RT_ISLAND_FF_REPORT_HIT) {
      if (!dom->isl->mgr->checker_verify)
         island_dom_note_report_hit(dom);
      r &= ~RT_ISLAND_FF_REPORT_HIT;
      if (r == 0)
         return true;
   }
   rt_island_t *isl = dom->isl;
   if (unlikely(isl->spec_a) && (isl->spec_sv & RT_ISLAND_SPEC_SV_ON))
      return island_spec_ff_deopt(jit, dom, tlab, r);
   assert(!isl->spec_a);
   dom->ff_dirty_mask |= (uint64_t)r;
   return true;
}

static inline bool island_sdom_inputs_clean(const rt_super_domain_t *sd)
{
   for (uint32_t c = 0; c < sd->n_clusters; c++) {
      if (sd->clusters[c]->has_dirty_inputs)
         return false;
   }
   for (uint32_t s = 0; s < sd->n_solo_islands; s++) {
      if (sd->solo_islands[s]->has_dirty_inputs)
         return false;
   }
   return true;
}

// Samples the domains of an SV super-domain as island_sample_domain does
// with fast islands after the reset, no forces and no dirty inputs left,
// calling the flip-flop functions from the packed entries (filled the
// first time a domain is sampled the usual way, emptied when its function
// changes)
static bool island_sample_sdom_packed(jit_t *jit, rt_super_domain_t *sd,
                                      tlab_t *tlab)
{
   rt_island_mgr_t *mgr = sd->mgr;
   rt_sdom_ff_entry_t *entries = sd->ff_entries;
   const uint32_t n_doms = sd->n_doms;
   if (unlikely(sd->entries_gen != mgr->dom_prog_gen)) {
      for (uint32_t d = 0; d < n_doms; d++)
         entries[d].ff_fn = NULL;
      sd->entries_gen = mgr->dom_prog_gen;
   }

   jit_scalar_t *args = island_batch_args;
   tlab_t null_tlab;
   tlab_t *use_tlab = tlab;
   if (unlikely(use_tlab == NULL)) {
      null_tlab = jit_null_tlab(jit);
      use_tlab = &null_tlab;
   }
   for (uint32_t d = 0; d < n_doms; d++) {
      rt_sdom_ff_entry_t *e = &(entries[d]);
      if (likely(e->ff_fn != NULL)) {
         args[0].pointer = e->inst_ctx;
         args[1].pointer = e->state;
         (*e->ff_fn)(e->ff_func, NULL, args, use_tlab);
         if (tlab != NULL
             && unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0))
            tlab_reset(tlab);
         const int64_t r = args[0].integer;
         if (unlikely(r != 0)
             && !island_sample_sdom_result(jit, e->dom, tlab, r))
            return false;
         ISTAT(island_stats.dom_fast++);
      }
      else {
         rt_island_domain_t *dom = e->dom;
         if (!island_sample_domain(jit, dom, tlab))
            return false;
         const rt_island_t *isl = dom->isl;
         if (dom->ff_fn != NULL && !dom->needs_presync
             && (isl->spec == NULL || isl->spec->sv)) {
            e->inst_ctx = isl->inst_ctx;
            e->state    = isl->state;
            e->ff_func  = dom->ff_func;
            e->ff_fn    = dom->ff_fn;
         }
      }
   }
   return true;
}

static bool island_eval_ff_pre_sync(jit_t *jit, rt_model_t *m,
                                    rt_island_mgr_t *mgr, tlab_t *tlab,
                                    unsigned n_ff, unsigned n_sd)
{
   for (unsigned i = 0; i < n_ff; i++) {
      rt_island_domain_t *dom = mgr->ff_sample_q.items[i];
      rt_island_t *isl = dom->isl;
      const bool is_vhdl = !!(dom->edge_flags
                              & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
      if (!is_vhdl && isl->cluster != NULL && isl->cluster->has_dirty) {
         if (!island_eval_cluster(jit, m, isl->cluster, tlab))
            return false;
      }
      if (isl->has_dirty_inputs
          && !isl->vhdl_pre_edge_synced
          && !(is_vhdl && island_has_pending_vhdl_ff(isl))) {
         island_sync_dirty_inputs(isl);
         isl->has_dirty_inputs = false;
      }
   }

   for (unsigned i = 0; i < n_sd; i++) {
      rt_super_domain_t *sd = mgr->super_sample_q.items[i];
      const bool is_vhdl = !!(sd->edge_flags
                              & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
      for (uint32_t c = 0; c < sd->n_clusters; c++) {
         rt_super_island_t *cl = sd->clusters[c];
         if (!is_vhdl && cl->has_dirty && !island_eval_cluster(jit, m, cl, tlab))
            return false;
         if (cl->has_dirty_inputs) {
            uint32_t keep = 0;
            for (uint32_t k = 0; k < cl->n_dirty_in; k++) {
               rt_island_t *isl = cl->dirty_in_list[k];
               if (isl->has_dirty_inputs
                   && (isl->vhdl_pre_edge_synced
                       || (is_vhdl && island_has_pending_vhdl_ff(isl)))) {
                  cl->dirty_in_list[keep++] = isl;
                  continue;
               }
               isl->in_cl_dirty_in = false;
               if (isl->has_dirty_inputs) {
                  island_sync_dirty_inputs(isl);
                  isl->has_dirty_inputs = false;
               }
            }
            cl->n_dirty_in = keep;
            cl->has_dirty_inputs = (keep > 0);
         }
      }

      for (uint32_t s = 0; s < sd->n_solo_islands; s++) {
         rt_island_t *isl = sd->solo_islands[s];
         if (isl->has_dirty_inputs
             && !isl->vhdl_pre_edge_synced
             && !(is_vhdl && island_has_pending_vhdl_ff(isl))) {
            island_sync_dirty_inputs(isl);
            isl->has_dirty_inputs = false;
         }
         if (!is_vhdl && isl->dirty && isl->eval_handle != JIT_HANDLE_INVALID) {
            isl->dirty = false;
            if (!island_call_comb(jit, m, isl, tlab))
               return false;
            if (isl->n_direct_comb_descs > 0)   // RT_ISIG_DIRECT_PUB only
               island_propagate_direct_comb(isl);
            if (mgr->hier_built) {
               for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++) {
                  rt_island_sig_t *os = &(isl->sigs[isl->ext_out_sigs[j]]);
                  if (likely(!(os->flags & RT_ISIG_PRUNED)))
                     island_sync_out_sig(m, isl, os);
               }
            }
            else {
               for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
                  rt_island_sig_t *os = &(isl->sigs[isl->out_sigs[j]]);
                  if (likely(!(os->flags & RT_ISIG_PRUNED)))
                     island_sync_out_sig(m, isl, os);
               }
            }
            if (unlikely(isl->n_obs_sigs > 0)) {
               for (uint32_t j = 0; j < isl->n_obs_sigs; j++) {
                  rt_island_sig_t *os = &(isl->sigs[isl->obs_sigs[j]]);
                  if (likely(!(os->flags & RT_ISIG_PRUNED)))
                     island_sync_out_sig(m, isl, os);
               }
            }
         }
      }
   }

   return true;
}

static inline void island_ff_enqueue_dom(rt_island_mgr_t *mgr,
                                         rt_island_domain_t *dom,
                                         bool safe)
{
   rt_island_t *isl = dom->isl;
   if (unlikely(dom->ff_batch_next != NULL || isl->ff_pending_tail == dom)) {
      if (!safe)
         isl->mt_ff_unsafe = true;
      return;
   }
   dom->ff_batch_next = NULL;
   if (isl->ff_pending_head == NULL) {
      isl->ff_pending_head = dom;
      isl->ff_pending_tail = dom;
      isl->mt_ff_unsafe = !safe || isl->n_psls > 0;
      APUSH(mgr->mt_ff_islands, isl);
   }
   else {
      isl->ff_pending_tail->ff_batch_next = dom;
      isl->ff_pending_tail = dom;
      if (!safe)
         isl->mt_ff_unsafe = true;
   }
}

static inline bool island_edge_is_vhdl(uint8_t edge_flags)
{
   return !!(edge_flags & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT
                           | RT_IEDGE_RST_LEVEL));
}

static void island_sched_out_sig(rt_model_t *m, rt_island_t *isl,
                                 rt_island_sig_t *s)
{
   WSTAT_COUNT(s, 2);

   const bool memo = island_out_memo_ok(isl, s);
   const uint64_t *memo_src = memo
      ? (const uint64_t *)(isl->state + s->a_off) : NULL;
   const uint32_t memo_words = s->nwords * s->nelems;
   if (memo) {
      if (island_out_memo_hit(isl, s))
         return;
   }
   else
      s->flags &= ~RT_ISIG_LAST_OUT_VALID;

   rt_signal_t *sig = s->sig;
   const uint32_t width = s->width;
   const uint32_t nelems = s->nelems;

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const uint32_t total = width * nelems;
      const size_t elem_sz = s->elem_size;
      const size_t nbytes = (size_t)total * elem_sz;
      const uint8_t *src = isl->state + s->a_off;
      const uint8_t *cur = sig->shared.data + (size_t)s->sig_offset * elem_sz;
      if (island_bytes_diff(cur, src, nbytes)) {
         WSTAT_COUNT(s, 3);
         sched_island_publish(m, sig, src, s->sig_offset, total);
      }
      return;
   }

   if (sig->shared.flags & SIG_F_PACKED) {
      island_sync_out_sig(m, isl, s);
      return;
   }

   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const bool is_std = island_sig_is_std(sig, s->flags);
   const uint32_t total = width * nelems;

   uint8_t stack_buf[256];
   uint8_t *heap_buf = NULL;
   uint8_t *out_bytes = stack_buf;
   if (total > sizeof(stack_buf)) {
      heap_buf = xmalloc(total);
      out_bytes = heap_buf;
   }

   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
   if (two_state) {
      const uint64_t base = is_std ? ISL_ONES8 * 2u : 0u;
      for (uint32_t e = 0; e < nelems; e++) {
         if (unlikely(rowf && rf[e]))
            memcpy(out_bytes + (size_t)e * width, rx + (size_t)e * width,
                   width);
         else
            island_unpack_elem_2s(out_bytes + (size_t)e * width,
                                  src_a + (size_t)e * nwords, width, base);
      }
   }
   else
#endif
   for (uint32_t e = 0; e < nelems; e++) {
      if (unlikely(rowf && rf[e])) {
         memcpy(out_bytes + (size_t)e * width, rx + (size_t)e * width, width);
         continue;
      }
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      for (uint32_t i = 0; i < width; i++) {
         const uint32_t bit = width - 1u - i;
         const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
         const uint8_t b = (eb != NULL)
            ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
         const uint8_t sv = (uint8_t)(a | (b << 1));
         out_bytes[e * width + i] = is_std ? sv_to_std_logic(sv) : sv;
      }
   }

   const uint8_t *cur = sig->shared.data + s->sig_offset;
   if (memcmp(cur, out_bytes, total) != 0) {
      WSTAT_COUNT(s, 3);
      sched_island_publish(m, sig, out_bytes, s->sig_offset, total);
   }

   free(heap_buf);

   if (memo) {
      if (memo_words == 1) {
         s->last_out_a = memo_src[0];
         s->last_out_b = 0;
      }
      else {
         if (s->last_out_words == NULL)
            s->last_out_words = xmalloc(memo_words * sizeof(uint64_t));
         memcpy(s->last_out_words, memo_src, memo_words * sizeof(uint64_t));
      }
      s->flags |= RT_ISIG_LAST_OUT_VALID;
   }
}

static void island_sched_out_slice(rt_model_t *m, rt_island_t *isl,
                                   rt_island_sig_t *s,
                                   uint32_t local_off, uint32_t local_cnt)
{
   if (local_cnt == 0)
      return;
   if (local_off == 0 && local_cnt >= s->width * s->nelems) {
      island_sched_out_sig(m, isl, s);
      return;
   }
   s->flags &= ~RT_ISIG_LAST_OUT_VALID;

   rt_signal_t *sig = s->sig;
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      assert(!(sig->shared.flags & SIG_F_PACKED));
      const uint32_t sig_off = (uint32_t)s->sig_offset + local_off;
      const size_t elem_sz = s->elem_size;
      const uint8_t *src = isl->state + s->a_off + (size_t)local_off * elem_sz;
      if (memcmp(sig->shared.data + (size_t)sig_off * elem_sz, src,
                 (size_t)local_cnt * elem_sz) != 0)
         sched_island_publish(m, sig, src, (int)sig_off, (int)local_cnt);
      return;
   }

   if (sig->shared.flags & SIG_F_PACKED) {
      island_sync_out_slice(m, isl, s, local_off, local_cnt);
      return;
   }

   const uint32_t width = s->width;
   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const bool is_std = island_sig_is_std(sig, s->flags);

   uint8_t stack_buf[64];
   uint8_t *heap_buf = NULL;
   uint8_t *out_bytes = stack_buf;
   if (local_cnt > sizeof(stack_buf)) {
      heap_buf = xmalloc(local_cnt);
      out_bytes = heap_buf;
   }

   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
   if (two_state && (local_off % width) == 0 && (local_cnt % width) == 0) {
      const uint64_t base = is_std ? ISL_ONES8 * 2u : 0u;
      const uint32_t e0 = local_off / width;
      const uint32_t n_rows = local_cnt / width;
      for (uint32_t r = 0; r < n_rows; r++) {
         const uint32_t e = e0 + r;
         if (unlikely(rowf && rf[e]))
            memcpy(out_bytes + (size_t)r * width, rx + (size_t)e * width,
                   width);
         else
            island_unpack_elem_2s(out_bytes + (size_t)r * width,
                                  src_a + (size_t)e * nwords, width, base);
      }
   }
   else
#endif
   for (uint32_t k = 0; k < local_cnt; k++) {
      const uint32_t pos = local_off + k;
      const uint32_t e = pos / width;
      if (unlikely(rowf && rf[e])) {
         out_bytes[k] = rx[pos];
         continue;
      }
      const uint32_t bit = width - 1u - (pos % width);
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
      const uint8_t b = eb != NULL
         ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
      const uint8_t sv = (uint8_t)(a | (b << 1));
      out_bytes[k] = is_std ? sv_to_std_logic(sv) : sv;
   }

   const uint32_t sig_off = (uint32_t)s->sig_offset + local_off;
   if (memcmp(sig->shared.data + sig_off, out_bytes, local_cnt) != 0)
      sched_island_publish(m, sig, out_bytes, (int)sig_off, (int)local_cnt);

   free(heap_buf);
}

static inline void island_flush_out_slice(rt_model_t *m, rt_island_t *isl,
                                          rt_island_sig_t *s,
                                          uint32_t local_off,
                                          uint32_t local_cnt)
{
   if ((s->flags & RT_ISIG_VHDL) && !island_vhdl_muted(isl)
       && model_can_create_delta(m)) {
      s->flags |= RT_ISIG_VHDL_SCHED;
      island_sched_out_slice(m, isl, s, local_off, local_cnt);
   }
   else
      island_sync_out_slice(m, isl, s, local_off, local_cnt);
}

__attribute__((noinline))
static void island_notify_vhdl_ff_desc(rt_model_t *m, rt_island_t *isl,
                                       const rt_island_ff_desc_t *d)
{
   rt_island_sig_t *s = &(isl->sigs[d->sig_idx]);
   if (d->flags & RT_IFF_DIRECT_LINK) {
      for (uint32_t t = 0; t < s->n_direct_targets; t++) {
         rt_island_sig_t *dst_s = s->direct_targets[t];
         if (island_copy_direct_target(s, t)
             && (dst_s->flags & RT_ISIG_COMB_READ)
             && dst_s->isl->eval_handle != JIT_HANDLE_INVALID)
            island_mark_dirty(dst_s->isl);
      }
   }
   else {
      s->flags |= RT_ISIG_VHDL_SCHED;
      island_sched_out_sig(m, isl, s);
   }
}

static void island_commit_sparse_entries(rt_model_t *m, rt_island_t *isl,
                                         const rt_island_sparse_entry_t *entries,
                                         uint32_t count, const uint8_t *data,
                                         bool has_forces, bool *comb_need_eval)
{
   uint8_t *state = isl->state;
   for (uint32_t i = 0; i < count; i++) {
      const uint32_t sig_idx = (uint32_t)entries[i].sig_and_off;
      const uint32_t boff    = (uint32_t)(entries[i].sig_and_off >> 32);
      const uint32_t len     = (uint32_t)entries[i].len_and_data;
      const uint32_t doff    = (uint32_t)(entries[i].len_and_data >> 32);
      rt_island_sig_t *s = &(isl->sigs[sig_idx]);
      const uint8_t *src = data + doff;
      uint8_t *dst = state + s->a_off + boff;
      bool changed = false;

      if (unlikely(s->flags & RT_ISIG_SPEC_ROWF)) {
         // Mode A: a whole packed row, which is clean now
         const uint32_t rb = s->nwords * 8u;
         uint8_t *rf = state + s->a_off + rb * s->nelems + boff / rb;
         assert(len == rb && boff % rb == 0 && !has_forces);
         changed = *rf != 0;
         *rf = 0;
      }

      if (unlikely(has_forces)) {
         rt_island_force_t *f =
            (rt_island_force_t *)island_find_force(isl, sig_idx);
         if (f != NULL) {
            uint8_t *sa = (uint8_t *)f->saved_a;
            for (uint32_t k = 0; k < len; k++) {
               const uint32_t pos = boff + k;
               const uint64_t mbit = UINT64_C(1) << (pos & 63u);
               if (f->mask[pos >> 6] & mbit)
                  sa[pos] = src[k];
               else if (dst[k] != src[k]) {
                  dst[k] = src[k];
                  changed = true;
               }
            }
         }
         else
            changed = island_commit_bytes(dst, src, len);
      }
      else
         changed |= island_commit_bytes(dst, src, len);

      if (changed) {
         if (s->flags & RT_ISIG_COMB_READ)
            *comb_need_eval = true;
         if (unlikely((s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED))
                      && !(s->flags & RT_ISIG_PRUNED))) {
            s->flags |= RT_ISIG_VHDL_SCHED;
            if (unlikely(s->flags & RT_ISIG_SPEC_ROWF)) {
               const uint32_t row = boff / (s->nwords * 8u);
               island_sched_out_slice(m, isl, s, row * s->width, s->width);
            }
            else
               island_sched_out_slice(m, isl, s, boff, len);
         }
      }
   }
}

__attribute__((noinline))
static void island_commit_sparse_log(rt_model_t *m, rt_island_t *isl,
                                     bool has_forces, bool *comb_need_eval)
{
   if (isl->sparse_log_off == 0)
      return;
   rt_island_sparse_log_t *log =
      (rt_island_sparse_log_t *)(isl->state + isl->sparse_log_off);
   const uint32_t n_inline = (uint32_t)log->count;
   if (n_inline > 0) {
      log->count = 0;
      log->data_used = 0;
      island_commit_sparse_entries(m, isl, log->entries, n_inline, log->data,
                                   has_forces, comb_need_eval);
   }
   if (unlikely(isl->n_sparse_ovf > 0)) {
      const uint32_t n_ovf = isl->n_sparse_ovf;
      isl->n_sparse_ovf = 0;
      isl->sparse_ovf_data_used = 0;
      island_commit_sparse_entries(m, isl, isl->sparse_ovf_entries, n_ovf,
                                   isl->sparse_ovf_data, has_forces,
                                   comb_need_eval);
   }
}

__attribute__((noinline))
static void island_commit_vhdl_rowf(rt_model_t *m, rt_island_t *isl,
                                    const rt_island_ff_desc_t *d,
                                    bool *comb_need_eval)
{
   rt_island_sig_t *s = &(isl->sigs[d->sig_idx]);
   const uint32_t nelems = s->nelems;
   const uint32_t nwords = s->nwords;
   const uint32_t width = s->width;
   uint64_t * restrict dst_a = (uint64_t *)(isl->state + d->a_off);
   const uint64_t * restrict src_a = (const uint64_t *)(isl->next_state + d->a_off);
   const size_t rf_off = (size_t)nwords * nelems * sizeof(uint64_t);
   uint8_t * restrict dst_rf = isl->state + d->a_off + rf_off;
   const uint8_t * restrict src_rf = isl->next_state + d->a_off + rf_off;

   bool any_changed = false;
   uint32_t run_start = 0, run_end = 0;

   for (uint32_t e = 0; e < nelems; e++) {
      bool row_ch = (dst_rf[e] != src_rf[e]);
      if (row_ch)
         dst_rf[e] = src_rf[e];
      uint64_t *da = dst_a + (size_t)e * nwords;
      const uint64_t *sa = src_a + (size_t)e * nwords;
      if (nwords == 1) {
         if (da[0] != sa[0]) {
            da[0] = sa[0];
            row_ch = true;
         }
      }
      else {
         for (uint32_t w = 0; w < nwords; w++) {
            if (da[w] != sa[w]) {
               da[w] = sa[w];
               row_ch = true;
            }
         }
      }
      if (row_ch) {
         if (!any_changed) {
            any_changed = true;
            s->flags |= RT_ISIG_VHDL_SCHED;
         }
         if (run_end == 0) {
            run_start = e;
            run_end = e + 1;
         }
         else if (run_end == e)
            run_end = e + 1;
         else {
            island_sched_out_slice(m, isl, s, run_start * width,
                                   (run_end - run_start) * width);
            run_start = e;
            run_end = e + 1;
         }
      }
   }

   if (run_end > run_start)
      island_sched_out_slice(m, isl, s, run_start * width,
                             (run_end - run_start) * width);

   if (any_changed) {
      if (d->flags & RT_IFF_ACT)
         isl->state[d->sig_idx] = 1;
      if (d->flags & RT_IFF_COMB_READ)
         *comb_need_eval = true;
   }
}

static inline void island_commit_vhdl_desc(rt_model_t *m, rt_island_t *isl,
                                           const rt_island_ff_desc_t *d,
                                           bool has_forces,
                                           bool *comb_need_eval)
{
   if (unlikely(d->flags & RT_IFF_SPARSE_RAM)) {
      island_commit_sparse_log(m, isl, has_forces, comb_need_eval);
      return;
   }

   if (unlikely(!has_forces
                && (d->flags & (RT_IFF_SPEC_ROWF | RT_IFF_SYNC_OUT))
                   == (RT_IFF_SPEC_ROWF | RT_IFF_SYNC_OUT))) {
      island_commit_vhdl_rowf(m, isl, d, comb_need_eval);
      return;
   }

   if (unlikely(has_forces)) {
      rt_island_force_t *f = (rt_island_force_t *)island_find_force(isl, d->sig_idx);
      if (f != NULL)
         island_apply_force_entry(isl->next_state, &(isl->sigs[d->sig_idx]), f,
                                  true);
   }

   if (!island_commit_desc_buf(isl, d))
      return;

   if (d->flags & RT_IFF_ACT)
      isl->state[d->sig_idx] = 1;

   if (d->flags & RT_IFF_COMB_READ)
      *comb_need_eval = true;

   if (unlikely(d->flags & RT_IFF_HAS_NOTIFY))
      island_notify_vhdl_ff_desc(m, isl, d);
}

static uint64_t island_spec_ff_unhold(rt_island_domain_t *dom);

static inline __attribute__((always_inline)) bool
island_commit_bytes_vhdl(uint8_t * restrict dst,
                         const uint8_t * restrict src, size_t n)
{
   if (n == 1) {
      if (*dst != *src) {
         *dst = *src;
         return true;
      }
      return false;
   }
   if (n == 32) {
      uint64_t d0, d1, d2, d3, s0, s1, s2, s3;
      memcpy(&d0, dst, 8);      memcpy(&d1, dst + 8, 8);
      memcpy(&d2, dst + 16, 8); memcpy(&d3, dst + 24, 8);
      memcpy(&s0, src, 8);      memcpy(&s1, src + 8, 8);
      memcpy(&s2, src + 16, 8); memcpy(&s3, src + 24, 8);
      if (((d0 ^ s0) | (d1 ^ s1) | (d2 ^ s2) | (d3 ^ s3)) != 0) {
         memcpy(dst, &s0, 8);      memcpy(dst + 8, &s1, 8);
         memcpy(dst + 16, &s2, 8); memcpy(dst + 24, &s3, 8);
         return true;
      }
      return false;
   }
   if (n == 4) {
      uint32_t d4, s4;
      memcpy(&d4, dst, 4);
      memcpy(&s4, src, 4);
      if (d4 != s4) {
         memcpy(dst, &s4, 4);
         return true;
      }
      return false;
   }
   if (n == 8) {
      uint64_t d8, s8;
      memcpy(&d8, dst, 8);
      memcpy(&s8, src, 8);
      if (d8 != s8) {
         memcpy(dst, &s8, 8);
         return true;
      }
      return false;
   }
   if (n == 64) {
      const uint64_t *dp = (const uint64_t *)dst;
      const uint64_t *sp = (const uint64_t *)src;
      uint64_t diff = (dp[0] ^ sp[0]) | (dp[1] ^ sp[1])
         | (dp[2] ^ sp[2]) | (dp[3] ^ sp[3])
         | (dp[4] ^ sp[4]) | (dp[5] ^ sp[5])
         | (dp[6] ^ sp[6]) | (dp[7] ^ sp[7]);
      if (diff != 0) {
         memcpy(dst, src, 64);
         return true;
      }
      return false;
   }
   if (n == 16) {
      uint64_t d0, d1, s0, s1;
      memcpy(&d0, dst, 8);     memcpy(&d1, dst + 8, 8);
      memcpy(&s0, src, 8);     memcpy(&s1, src + 8, 8);
      if (((d0 ^ s0) | (d1 ^ s1)) != 0) {
         memcpy(dst, &s0, 8);  memcpy(dst + 8, &s1, 8);
         return true;
      }
      return false;
   }
   if (n == 2) {
      uint16_t d2, s2;
      memcpy(&d2, dst, 2);
      memcpy(&s2, src, 2);
      if (d2 != s2) {
         memcpy(dst, &s2, 2);
         return true;
      }
      return false;
   }
   return island_commit_bytes_other(dst, src, n);
}

static void island_commit_vhdl_domain_mask(rt_model_t *m,
                                           rt_island_domain_t *dom,
                                           uint64_t dmask,
                                           bool any_forces)
{
   rt_island_t *isl = dom->isl;
   if (unlikely(dom->spec_held_w))
      dmask |= island_spec_ff_unhold(dom);
   const rt_island_ff_desc_t *descs = dom->ff_descs;
   const uint32_t n_write = dom->n_write_sigs;
   bool comb_need_eval = false;

   if (likely(!any_forces && (dmask & (UINT64_C(1) << 63)))) {
      uint64_t bits = dmask & ((UINT64_C(1) << 62) - 1u);
      const bool overflow = !!(dmask & (UINT64_C(1) << 62));
      if (bits == 0 && !overflow)
         return;
      uint8_t * restrict state = isl->state;
      const uint8_t * restrict next_state = isl->next_state;
      if (dom->vhdl_ff_kind == RT_VHDL_FF_TWO_STATE_1W) {
         while (bits != 0) {
            const uint32_t j = (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            if (likely(j < n_write)) {
               const rt_island_ff_desc_t *d = &(descs[j]);
               uint64_t *dst = (uint64_t *)(state + d->a_off);
               const uint64_t nv = *(const uint64_t *)(next_state + d->a_off);
               if (*dst != nv) {
                  *dst = nv;
                  if (d->flags & RT_IFF_ACT)
                     state[d->sig_idx] = 1;
                  if (d->flags & RT_IFF_COMB_READ)
                     comb_need_eval = true;
                  if (unlikely(d->flags & RT_IFF_HAS_NOTIFY))
                     island_notify_vhdl_ff_desc(m, isl, d);
               }
            }
         }
      }
      else if (dom->vhdl_ff_kind == RT_VHDL_FF_STD_LOGIC9) {
         while (bits != 0) {
            const uint32_t j = (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            if (likely(j < n_write)) {
               const rt_island_ff_desc_t *d = &(descs[j]);
               if (island_commit_bytes_vhdl(state + d->a_off,
                                            next_state + d->a_off,
                                            d->count)) {
                  if (d->flags & RT_IFF_ACT)
                     state[d->sig_idx] = 1;
                  if (d->flags & RT_IFF_COMB_READ)
                     comb_need_eval = true;
                  if (unlikely(d->flags & RT_IFF_HAS_NOTIFY))
                     island_notify_vhdl_ff_desc(m, isl, d);
               }
            }
         }
      }
      else {
         while (bits != 0) {
            const uint32_t j = (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            if (likely(j < n_write)) {
               const rt_island_ff_desc_t *d = &(descs[j]);
               bool changed;
               if (likely(d->flags & RT_IFF_STD_LOGIC9))
                  changed = island_commit_bytes(state + d->a_off,
                                                next_state + d->a_off,
                                                d->count);
               else if (d->flags & RT_IFF_SPARSE_RAM) {
                  island_commit_sparse_log(m, isl, false, &comb_need_eval);
                  continue;
               }
               else if (unlikely((d->flags & (RT_IFF_SPEC_ROWF | RT_IFF_SYNC_OUT))
                                 == (RT_IFF_SPEC_ROWF | RT_IFF_SYNC_OUT))) {
                  island_commit_vhdl_rowf(m, isl, d, &comb_need_eval);
                  continue;
               }
               else
                  changed = island_commit_words(isl, d);
               if (changed) {
                  if (d->flags & RT_IFF_ACT)
                     state[d->sig_idx] = 1;
                  if (d->flags & RT_IFF_COMB_READ)
                     comb_need_eval = true;
                  if (unlikely(d->flags & RT_IFF_HAS_NOTIFY))
                     island_notify_vhdl_ff_desc(m, isl, d);
               }
            }
         }
      }
      if (unlikely(overflow)) {
         for (uint32_t j = 62; j < n_write; j++)
            island_commit_vhdl_desc(m, isl, &(descs[j]), false,
                                    &comb_need_eval);
      }
   }
   else {
      const bool has_forces = any_forces && isl->has_forces;
      if (likely(!has_forces && (dmask & (UINT64_C(1) << 63)))) {
         uint64_t bits = dmask & ((UINT64_C(1) << 62) - 1u);
         const bool overflow = !!(dmask & (UINT64_C(1) << 62));
         if (bits == 0 && !overflow)
            return;
         while (bits != 0) {
            const uint32_t j = (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            if (likely(j < n_write))
               island_commit_vhdl_desc(m, isl, &(descs[j]), has_forces,
                                       &comb_need_eval);
         }
         if (unlikely(overflow)) {
            for (uint32_t j = 62; j < n_write; j++)
               island_commit_vhdl_desc(m, isl, &(descs[j]), has_forces,
                                       &comb_need_eval);
         }
      }
      else {
         for (uint32_t j = 0; j < n_write; j++)
            island_commit_vhdl_desc(m, isl, &(descs[j]), has_forces,
                                    &comb_need_eval);
      }
   }

   if (unlikely(isl->has_active_port_mirrors))
      island_flush_port_mirrors_vhdl(m, isl);

   if (comb_need_eval && isl->eval_handle != JIT_HANDLE_INVALID)
      island_mark_dirty(isl);
}

static void island_commit_vhdl_domain(rt_model_t *m, rt_island_domain_t *dom,
                                      bool any_forces)
{
   const uint64_t dmask = dom->ff_dirty_mask;
   dom->ff_dirty_mask = 0;
   island_commit_vhdl_domain_mask(m, dom, dmask, any_forces);
}

static void island_commit_vhdl_ff_domains(rt_model_t *m, rt_island_mgr_t *mgr)
{
   const bool any_forces = (mgr->n_forced_islands != 0);
   const bool check_mute = unlikely(mgr->n_vhdl_muted != 0);
   unsigned keep_ff = 0;
   for (unsigned i = 0; i < mgr->ff_commit_q.count; i++) {
      rt_island_domain_t *dom = mgr->ff_commit_q.items[i];
      if (island_edge_is_vhdl(dom->edge_flags)) {
         dom->in_commit_q = false;
         if (unlikely(check_mute && island_vhdl_muted(dom->isl))) {
            dom->ff_dirty_mask = 0;
            continue;
         }
         island_commit_vhdl_domain(m, dom, any_forces);
      }
      else
         mgr->ff_commit_q.items[keep_ff++] = dom;
   }
   mgr->ff_commit_q.count = keep_ff;

   unsigned keep_sd = 0;
   for (unsigned i = 0; i < mgr->super_commit_q.count; i++) {
      rt_super_domain_t *sd = mgr->super_commit_q.items[i];
      if (island_edge_is_vhdl(sd->edge_flags)) {
         sd->in_commit_q = false;
         if (likely(sd->used_fast_sample)) {
            sd->used_fast_sample = false;
            rt_sdom_ff_entry_t *entries = sd->ff_entries;
            const uint32_t n_doms = sd->n_doms;
            for (uint32_t d = 0; d < n_doms; d++) {
               const uint64_t dmask = entries[d].dirty_mask;
               entries[d].dirty_mask = 0;
               if (unlikely(check_mute && island_vhdl_muted(entries[d].dom->isl)))
                  continue;
               if (dmask == (UINT64_C(1) << 63) && !entries[d].dom->spec_held_w
                   && !any_forces)
                  continue;
               island_commit_vhdl_domain_mask(m, entries[d].dom, dmask,
                                              any_forces);
            }
         }
         else {
            for (uint32_t d = 0; d < sd->n_doms; d++) {
               rt_island_domain_t *dom = sd->doms[d];
               if (unlikely(check_mute && island_vhdl_muted(dom->isl))) {
                  dom->ff_dirty_mask = 0;
                  continue;
               }
               if (dom->ff_dirty_mask == (UINT64_C(1) << 63)
                   && !dom->spec_held_w && !any_forces) {
                  dom->ff_dirty_mask = 0;
                  continue;
               }
               island_commit_vhdl_domain(m, dom, any_forces);
            }
         }
      }
      else
         mgr->super_commit_q.items[keep_sd++] = sd;
   }
   mgr->super_commit_q.count = keep_sd;
}

static bool rt_island_eval_ff_inner(jit_t *jit, rt_model_t *m,
                                    rt_island_mgr_t *mgr, tlab_t *tlab);

static void island_eval_ff_tramp(void *arg)
{
   island_eval_guard_ctx_t *g = arg;
   island_jit_guarded = true;
   if (g->mgr->fast) {
      jit_batch_ctx_t batch;
      jit_batch_begin(g->jit, &batch);
      island_batch_args = batch.args;
      g->ok = rt_island_eval_ff_inner(g->jit, g->m, g->mgr, g->tlab);
      island_batch_args = NULL;
      jit_batch_end(&batch);
   }
   else
      g->ok = rt_island_eval_ff_inner(g->jit, g->m, g->mgr, g->tlab);
}

bool rt_island_eval_ff(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                       tlab_t *tlab)
{
   if (unlikely(island_poison_on) && mgr != NULL)
      island_poison_all(mgr);
   if (mgr == NULL
       || (mgr->ff_sample_q.count == 0 && mgr->super_sample_q.count == 0))
      return true;
   if (island_jit_guarded)
      return rt_island_eval_ff_inner(jit, m, mgr, tlab);
   island_eval_guard_ctx_t g = {
      .jit = jit, .m = m, .mgr = mgr, .tlab = tlab, .ok = false,
   };
   const bool ran = jit_run_guarded(jit, island_eval_ff_tramp, &g);
   island_jit_guarded = false;
   island_batch_args = NULL;
   return ran && g.ok;
}

static bool rt_island_eval_ff_inner(jit_t *jit, rt_model_t *m,
                                    rt_island_mgr_t *mgr, tlab_t *tlab)
{
   if (mgr == NULL
       || (mgr->ff_sample_q.count == 0 && mgr->super_sample_q.count == 0))
      return true;

   const int nthreads = opt_get_int(OPT_SIM_THREADS);
   const unsigned n_ff = mgr->ff_sample_q.count;
   const unsigned n_sd = mgr->super_sample_q.count;

   uint32_t total_doms = n_ff;
   if (nthreads > 1) {
      for (unsigned i = 0; i < n_sd; i++)
         total_doms += mgr->super_sample_q.items[i]->n_doms;
   }

   bool do_probe = false;
   const bool try_mt = (nthreads > 1 && total_doms >= RT_ISLAND_MT_FF_THRESHOLD)
      && !mgr->checker_verify
      && island_mt_gate_should_run(&mgr->mt_gate_ff, &do_probe);

   if (!try_mt) {
      const uint64_t t0 = do_probe ? get_timestamp_ns() : 0;
      bool ok = true;
      if (n_ff > 0) {
         for (unsigned i = 0; i < n_ff; i++) {
            rt_island_domain_t *dom = mgr->ff_sample_q.items[i];
            island_dom_dequeue_sample(dom);

            rt_island_t *isl = dom->isl;
            if (island_vhdl_muted(isl))
               continue;
            const bool is_vhdl = !!(dom->edge_flags
                                    & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));
            if (!is_vhdl && isl->cluster != NULL && isl->cluster->has_dirty) {
               if (!island_eval_cluster(jit, m, isl->cluster, tlab)) {
                  ok = false;
                  break;
               }
            }

            if (!island_sample_domain(jit, dom, tlab)) {
               ok = false;
               break;
            }
            ISTAT(island_stats.dom_samples++);

            if (!dom->in_commit_q
                && (dom->n_write_sigs > 0 || isl->sparse_log_off > 0)) {
               dom->in_commit_q = true;
               APUSH(mgr->ff_commit_q, dom);
            }
         }

         if (mgr->ff_sample_q.count > n_ff) {
            memmove(mgr->ff_sample_q.items, mgr->ff_sample_q.items + n_ff,
                    (mgr->ff_sample_q.count - n_ff)
                    * sizeof(rt_island_domain_t *));
            mgr->ff_sample_q.count -= n_ff;
         }
         else
            mgr->ff_sample_q.count = 0;
      }

      if (ok && n_sd > 0) {
         for (unsigned i = 0; i < n_sd; i++) {
            rt_super_domain_t *sd = mgr->super_sample_q.items[i];
            island_sdom_dequeue_sample(sd);
            const bool is_vhdl = !!(sd->edge_flags
                                    & (RT_IEDGE_VHDL | RT_IEDGE_VHDL_EVENT));

            for (uint32_t c = 0; c < sd->n_clusters; c++) {
               rt_super_island_t *cl = sd->clusters[c];
               if (!is_vhdl && cl->has_dirty
                   && !island_eval_cluster(jit, m, cl, tlab)) {
                  ok = false;
                  break;
               }
               if (cl->has_dirty_inputs) {
                  uint32_t keep = 0;
                  for (uint32_t k = 0; k < cl->n_dirty_in; k++) {
                     rt_island_t *isl = cl->dirty_in_list[k];
                     if (isl->has_dirty_inputs && isl->vhdl_pre_edge_synced) {
                        cl->dirty_in_list[keep++] = isl;
                        continue;
                     }
                     isl->in_cl_dirty_in = false;
                     if (isl->has_dirty_inputs) {
                        island_sync_dirty_inputs(isl);
                        isl->has_dirty_inputs = false;
                     }
                  }
                  cl->n_dirty_in = keep;
                  cl->has_dirty_inputs = (keep > 0);
               }
            }
            if (!ok)
               break;

            for (uint32_t s = 0; s < sd->n_solo_islands; s++) {
               rt_island_t *isl = sd->solo_islands[s];
               if (isl->has_dirty_inputs && !isl->vhdl_pre_edge_synced) {
                  island_sync_dirty_inputs(isl);
                  isl->has_dirty_inputs = false;
               }
               if (!is_vhdl && isl->dirty
                   && isl->eval_handle != JIT_HANDLE_INVALID) {
                  isl->dirty = false;
                  if (!island_call_comb(jit, m, isl, tlab)) {
                     ok = false;
                     break;
                  }
                  if (isl->n_direct_comb_descs > 0)   // RT_ISIG_DIRECT_PUB
                     island_propagate_direct_comb(isl);
                  if (mgr->hier_built) {
                     for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++) {
                        rt_island_sig_t *os = &(isl->sigs[isl->ext_out_sigs[j]]);
                        if (likely(!(os->flags & RT_ISIG_PRUNED)))
                           island_sync_out_sig(m, isl, os);
                     }
                  }
                  else {
                     for (uint32_t j = 0; j < isl->n_out_sigs; j++) {
                        rt_island_sig_t *os = &(isl->sigs[isl->out_sigs[j]]);
                        if (likely(!(os->flags & RT_ISIG_PRUNED)))
                           island_sync_out_sig(m, isl, os);
                     }
                  }
                  if (unlikely(isl->n_obs_sigs > 0)) {
                     for (uint32_t j = 0; j < isl->n_obs_sigs; j++) {
                        rt_island_sig_t *os = &(isl->sigs[isl->obs_sigs[j]]);
                        if (likely(!(os->flags & RT_ISIG_PRUNED)))
                           island_sync_out_sig(m, isl, os);
                     }
                  }
               }
            }
            if (!ok)
               break;

            if (is_vhdl && mgr->fast && likely(!mgr->checker_verify)
                && likely(island_batch_args != NULL)
                && likely(mgr->n_forced_islands == 0)) {
               sd->used_fast_sample = true;
               jit_scalar_t *args = island_batch_args;
               tlab_t null_tlab;
               tlab_t *use_tlab = tlab;
               if (unlikely(use_tlab == NULL)) {
                  null_tlab = jit_null_tlab(jit);
                  use_tlab = &null_tlab;
               }
               rt_sdom_ff_entry_t *entries = sd->ff_entries;
               const uint32_t n_doms = sd->n_doms;
               const bool check_mute = unlikely(mgr->n_vhdl_muted != 0);
               for (uint32_t d = 0; d < n_doms; d++) {
                  rt_sdom_ff_entry_t *e = &(entries[d]);
                  if (unlikely(check_mute && island_vhdl_muted(e->dom->isl)))
                     continue;
                  if (likely(e->ff_fn != NULL)) {
                     args[0].pointer = e->inst_ctx;
                     args[1].pointer = e->state;
                     (*e->ff_fn)(e->ff_func, NULL, args, use_tlab);
                     if (tlab != NULL
                         && unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0))
                        tlab_reset(tlab);
                     uint64_t r = (uint64_t)args[0].integer;
                     // A Mode A function that returned a deopt code
                     if (unlikely(!(r & (UINT64_C(1) << 63)))
                         && !island_spec_sdom_deopt(jit, e, tlab, &r)) {
                        ok = false;
                        break;
                     }
                     e->dirty_mask |= r;
                  }
                  else {
                     if (!island_sample_domain(jit, e->dom, tlab)) {
                        ok = false;
                        break;
                     }
                     if (e->dom->ff_fn != NULL && !e->dom->needs_presync) {
                        e->ff_func = e->dom->ff_func;
                        e->ff_fn   = e->dom->ff_fn;
                     }
                     e->dirty_mask |= e->dom->ff_dirty_mask;
                     e->dom->ff_dirty_mask = 0;
                  }
               }
               for (uint32_t d = 0; d < n_doms; d++) {
                  rt_island_t *isl = entries[d].dom->isl;
                  if (unlikely(check_mute && island_vhdl_muted(isl)))
                     continue;
                  if (unlikely(isl->vhdl_pre_edge_synced)
                      && isl->pending_vhdl_ff == 0)
                     isl->vhdl_pre_edge_synced = 0;
               }
            }
            else if (!island_edge_is_vhdl(sd->edge_flags)
                     && island_pack_dom_on && mgr->fast
                     && likely(!mgr->checker_verify)
                     && likely(island_batch_args != NULL) && mgr->reset_done
                     && likely(mgr->n_forced_islands == 0)
                     && island_sdom_inputs_clean(sd)) {
               sd->used_fast_sample = false;
               ok = island_sample_sdom_packed(jit, sd, tlab);
            }
            else {
               sd->used_fast_sample = false;
               const bool check_mute = unlikely(mgr->n_vhdl_muted != 0);
               for (uint32_t d = 0; d < sd->n_doms; d++) {
                  if (unlikely(check_mute && island_vhdl_muted(sd->doms[d]->isl)))
                     continue;
                  if (!island_sample_domain(jit, sd->doms[d], tlab)) {
                     ok = false;
                     break;
                  }
               }
            }
            if (!ok)
               break;

            ISTAT(island_stats.sd_samples++;
                  island_stats.dom_samples += sd->n_doms);
            if (sd->has_writes && !sd->in_commit_q) {
               sd->in_commit_q = true;
               APUSH(mgr->super_commit_q, sd);
            }
         }

         if (mgr->super_sample_q.count > n_sd) {
            memmove(mgr->super_sample_q.items, mgr->super_sample_q.items + n_sd,
                    (mgr->super_sample_q.count - n_sd)
                    * sizeof(rt_super_domain_t *));
            mgr->super_sample_q.count -= n_sd;
         }
         else
            mgr->super_sample_q.count = 0;
      }

      if (do_probe && ok)
         island_mt_gate_record(&mgr->mt_gate_ff, get_timestamp_ns() - t0);

      if (ok && rt_island_has_dirty(mgr))
         ok = rt_island_eval_dirty(jit, m, mgr, tlab);
      if (ok)
         island_commit_vhdl_ff_domains(m, mgr);

      return ok;
   }

   if (!island_eval_ff_pre_sync(jit, m, mgr, tlab, n_ff, n_sd))
      return false;

   mgr->mt_ff_islands.count = 0;
   for (unsigned i = 0; i < n_ff; i++) {
      rt_island_domain_t *dom = mgr->ff_sample_q.items[i];
      island_dom_dequeue_sample(dom);
      if (unlikely(island_vhdl_muted(dom->isl)))
         continue;
      const bool safe = jit_prepare_call(jit, dom->ff_handle, 1u);
      island_ff_enqueue_dom(mgr, dom, safe);
      if (!dom->in_commit_q) {
         dom->in_commit_q = true;
         APUSH(mgr->ff_commit_q, dom);
      }
   }
   if (n_ff > 0) {
      if (mgr->ff_sample_q.count > n_ff) {
         memmove(mgr->ff_sample_q.items, mgr->ff_sample_q.items + n_ff,
                 (mgr->ff_sample_q.count - n_ff)
                 * sizeof(rt_island_domain_t *));
         mgr->ff_sample_q.count -= n_ff;
      }
      else
         mgr->ff_sample_q.count = 0;
   }

   for (unsigned i = 0; i < n_sd; i++) {
      rt_super_domain_t *sd = mgr->super_sample_q.items[i];
      island_sdom_dequeue_sample(sd);
      sd->used_fast_sample = false;
      for (uint32_t d = 0; d < sd->n_doms; d++) {
         rt_island_domain_t *dom = sd->doms[d];
         if (unlikely(island_vhdl_muted(dom->isl)))
            continue;
         const bool safe = jit_prepare_call(jit, dom->ff_handle, 1u);
         island_ff_enqueue_dom(mgr, dom, safe);
      }
      if (sd->has_writes && !sd->in_commit_q) {
         sd->in_commit_q = true;
         APUSH(mgr->super_commit_q, sd);
      }
   }
   if (n_sd > 0) {
      if (mgr->super_sample_q.count > n_sd) {
         memmove(mgr->super_sample_q.items, mgr->super_sample_q.items + n_sd,
                 (mgr->super_sample_q.count - n_sd)
                 * sizeof(rt_super_domain_t *));
         mgr->super_sample_q.count -= n_sd;
      }
      else
         mgr->super_sample_q.count = 0;
   }

   if (mgr->mt_ff_islands.count == 0)
      return true;

   mgr->mt_ff_safe_q.count = 0;
   for (unsigned i = 0; i < mgr->mt_ff_islands.count; i++) {
      rt_island_t *isl = mgr->mt_ff_islands.items[i];
      if (!isl->mt_ff_unsafe)
         APUSH(mgr->mt_ff_safe_q, isl);
   }

   bool ok = true;
   if (mgr->mt_ff_safe_q.count >= RT_ISLAND_MT_FF_THRESHOLD) {
      rt_island_pool_t *pool = island_pool_ensure(mgr, jit);
      mgr->in_mt_ff = true;
      mgr->mt_report_hit = 0;
      ok = island_pool_run(pool, ISLAND_TASK_EVAL_FF,
                           (void *const *)mgr->mt_ff_safe_q.items,
                           mgr->mt_ff_safe_q.count, tlab);
      mgr->in_mt_ff = false;
      if (unlikely(mgr->mt_report_hit != 0)) {
         for (unsigned i = 0; i < mgr->mt_ff_safe_q.count; i++) {
            rt_island_t *isl = mgr->mt_ff_safe_q.items[i];
            for (uint32_t d = 0; d < isl->ndomains; d++) {
               rt_island_domain_t *dom = &(isl->domains[d]);
               if (dom->has_report_hit) {
                  dom->has_report_hit = false;
                  island_dom_note_report_hit(dom);
               }
            }
         }
      }
      if (ok && mgr->mt_ff_safe_q.count < mgr->mt_ff_islands.count) {
         for (unsigned i = 0; i < mgr->mt_ff_islands.count; i++) {
            rt_island_t *isl = mgr->mt_ff_islands.items[i];
            if (isl->mt_ff_unsafe
                && !island_eval_ff_island_mt(jit, isl, tlab)) {
               ok = false;
               break;
            }
         }
      }
   }
   else {
      for (unsigned i = 0; i < mgr->mt_ff_islands.count; i++) {
         if (!island_eval_ff_island_mt(jit, mgr->mt_ff_islands.items[i],
                                       tlab)) {
            ok = false;
            break;
         }
      }
   }

   if (!ok) {
      for (unsigned i = 0; i < mgr->mt_ff_islands.count; i++) {
         rt_island_t *isl = mgr->mt_ff_islands.items[i];
         rt_island_domain_t *dom = isl->ff_pending_head;
         isl->ff_pending_head = NULL;
         isl->ff_pending_tail = NULL;
         while (dom != NULL) {
            rt_island_domain_t *next = dom->ff_batch_next;
            dom->ff_batch_next = NULL;
            dom = next;
         }
      }
   }
   if (ok && rt_island_has_dirty(mgr))
      ok = rt_island_eval_dirty(jit, m, mgr, tlab);
   if (ok)
      island_commit_vhdl_ff_domains(m, mgr);
   return ok;
}

bool rt_island_has_report_hits(const rt_island_mgr_t *mgr)
{
   return mgr != NULL
      && (mgr->report_hit_q.count > 0 || mgr->comb_report_q.count > 0);
}

static int island_wake_cmp(const void *a, const void *b)
{
   const rt_proc_t *pa = *(const rt_proc_t *const *)a;
   const rt_proc_t *pb = *(const rt_proc_t *const *)b;
   if (pa->create_seq < pb->create_seq)
      return -1;
   if (pa->create_seq > pb->create_seq)
      return 1;
   return 0;
}

void rt_island_flush_reports(rt_model_t *m, rt_island_mgr_t *mgr)
{
   if (mgr == NULL
       || (mgr->report_hit_q.count == 0 && mgr->comb_report_q.count == 0))
      return;

   const bool can_claim = rt_engine_can_claim(m);
   // Scratch arrays live on mgr so $finish/$fatal unwinding out of
   // rt_engine_run_report_proc never leaks them under LSan.
   for (unsigned k = 0; k < mgr->rep_saves.count; k++)
      free(mgr->rep_saves.items[k].saved);
   mgr->rep_saves.count = 0;
   mgr->rep_wakes.count = 0;

   for (unsigned i = 0; i < mgr->report_hit_q.count; i++) {
      rt_island_domain_t *dom = mgr->report_hit_q.items[i];
      dom->in_report_hit_q = false;
      dom->has_report_hit = false;

      if (dom->n_report_hit_words == 0 || dom->isl->next_state == NULL)
         continue;

      rt_island_t *isl = dom->isl;
      uint64_t *words = (uint64_t *)(isl->next_state + dom->report_hit_off);

      if (!can_claim) {
         memset(words, 0, dom->n_report_hit_words * 8u);
         continue;
      }

      for (uint32_t w = 0; w < dom->n_report_hit_words; w++) {
         uint64_t mask = words[w];
         words[w] = 0;
         while (mask != 0) {
            const unsigned bit = __builtin_ctzll(mask);
            mask &= mask - 1u;
            const uint32_t r = w * 64u + bit;
            if (r >= dom->n_reports)
               continue;

            const rt_island_report_t *rep = &(dom->reports[r]);
            for (uint32_t j = 0; j < rep->n_read_sigs; j++) {
               const uint32_t sidx = rep->read_sigs[j];
               if (sidx >= isl->nsigs)
                  continue;
               rt_island_sig_t *s = &(isl->sigs[sidx]);
               if (s->sig == NULL)
                  continue;
               if (unlikely(s->in_defer_in)) {
                  // An external blocking assignment in this delta already
                  // overwrote s->sig, while isl->state still holds the
                  // pre-edge value that FFs and the hit predicate sampled.
                  // Temporarily present the pre-edge value to the report
                  // process, then restore s->sig immediately afterwards.
                  bool already = false;
                  for (unsigned k = 0; k < mgr->rep_saves.count && !already; k++)
                     already = (mgr->rep_saves.items[k].sig == s->sig);
                  if (!already) {
                     const uint32_t sz = s->sig->shared.size;
                     uint8_t *buf = xmalloc(sz);
                     memcpy(buf, s->sig->shared.data, sz);
                     island_rep_save_t sv = {
                        .sig   = s->sig,
                        .saved = buf,
                        .size  = sz,
                     };
                     APUSH(mgr->rep_saves, sv);
                  }
                  island_sync_sig_raw(isl, s, false);
               }
               else
                  rt_island_sync_to_signal(m, s->sig);
            }

            rt_proc_t *buf[8];
            const uint32_t n = rt_engine_get_procs(m, isl->inst_ctx,
                                                   rep->proc_id, buf,
                                                   ARRAY_LEN(buf));
            if (likely(n <= ARRAY_LEN(buf))) {
               for (uint32_t k = 0; k < n; k++)
                  APUSH(mgr->rep_wakes, buf[k]);
            }
            else {
               rt_proc_t **dyn LOCAL = xmalloc_array(n, sizeof(rt_proc_t *));
               const uint32_t n2 = rt_engine_get_procs(m, isl->inst_ctx,
                                                       rep->proc_id, dyn, n);
               for (uint32_t k = 0; k < n2; k++)
                  APUSH(mgr->rep_wakes, dyn[k]);
            }
         }
      }
   }
   mgr->report_hit_q.count = 0;

   for (unsigned i = 0; i < mgr->comb_report_q.count; i++) {
      rt_island_t *isl = mgr->comb_report_q.items[i];
      isl->in_comb_report_q = false;

      if (isl->n_comb_report_hit_words == 0 || isl->state == NULL)
         continue;

      uint64_t *words = (uint64_t *)(isl->state + isl->comb_report_hit_off);
      if (!can_claim) {
         memset(words, 0, isl->n_comb_report_hit_words * 8u);
         continue;
      }

      for (uint32_t w = 0; w < isl->n_comb_report_hit_words; w++) {
         uint64_t mask = words[w];
         words[w] = 0;
         while (mask != 0) {
            const unsigned bit = __builtin_ctzll(mask);
            mask &= mask - 1u;
            const uint32_t r = w * 64u + bit;
            if (r >= isl->n_comb_reports)
               continue;

            const rt_island_report_t *rep = &(isl->comb_reports[r]);
            for (uint32_t j = 0; j < rep->n_read_sigs; j++) {
               const uint32_t sidx = rep->read_sigs[j];
               if (sidx >= isl->nsigs)
                  continue;
               rt_island_sig_t *s = &(isl->sigs[sidx]);
               if (s->sig != NULL)
                  rt_island_sync_to_signal(m, s->sig);
            }

            rt_proc_t *buf[8];
            const uint32_t n = rt_engine_get_procs(m, isl->inst_ctx,
                                                   rep->proc_id, buf,
                                                   ARRAY_LEN(buf));
            if (likely(n <= ARRAY_LEN(buf))) {
               for (uint32_t k = 0; k < n; k++)
                  APUSH(mgr->rep_wakes, buf[k]);
            }
            else {
               rt_proc_t **dyn LOCAL = xmalloc_array(n, sizeof(rt_proc_t *));
               const uint32_t n2 = rt_engine_get_procs(m, isl->inst_ctx,
                                                       rep->proc_id, dyn, n);
               for (uint32_t k = 0; k < n2; k++)
                  APUSH(mgr->rep_wakes, dyn[k]);
            }
         }
      }
   }
   mgr->comb_report_q.count = 0;

   if (mgr->rep_wakes.count > 0) {
      if (mgr->rep_wakes.count > 1)
         qsort(mgr->rep_wakes.items, mgr->rep_wakes.count, sizeof(rt_proc_t *),
               island_wake_cmp);

      rt_proc_t *prev = NULL;
      for (unsigned i = 0; i < mgr->rep_wakes.count; i++) {
         rt_proc_t *p = mgr->rep_wakes.items[i];
         if (p == NULL || p == prev)
            continue;
         prev = p;
         rt_engine_run_report_proc(m, p);
      }
   }

   for (unsigned k = mgr->rep_saves.count; k > 0; k--) {
      island_rep_save_t *sv = &(mgr->rep_saves.items[k - 1]);
      memcpy(sv->sig->shared.data, sv->saved, sv->size);
      free(sv->saved);
   }
   mgr->rep_saves.count = 0;
   mgr->rep_wakes.count = 0;
}

bool rt_island_has_ff_commits(const rt_island_mgr_t *mgr)
{
   return mgr != NULL
      && (mgr->ff_commit_q.count > 0 || mgr->super_commit_q.count > 0);
}

// Commit of an SV island memory with an element write log: compares and
// copies only the logged elements and publishes each changed one.  Returns
// false when the whole memory must be committed instead (log overflowed,
// forces).
__attribute__((noinline))
static bool island_commit_touch(rt_model_t *m, rt_island_t *isl,
                                const rt_island_ff_desc_t *d,
                                bool has_forces, bool *changed_out)
{
   rt_island_sig_t *s = &(isl->sigs[d->sig_idx]);
   uint64_t *log = island_touch_log(isl, s);
   const uint64_t count = log[0];
   log[0] = 0;
   if (has_forces || count > RT_ISLAND_TOUCH_CAP)
      return false;

   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   uint64_t *dst_a = (uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_a = (const uint64_t *)(isl->next_state + s->a_off);
   uint64_t *dst_b = two_state ? NULL : (uint64_t *)(isl->state + s->b_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->next_state + s->b_off);
   const bool sync_out = !!(d->flags & RT_IFF_SYNC_OUT);

   bool changed = false;
   for (uint64_t k = 0; k < count; k++) {
      const uint64_t e = log[1 + k];
      if (e >= s->nelems)
         continue;
      const size_t base = (size_t)e * nwords;
      bool elem_changed = false;
      for (uint32_t w = 0; w < nwords; w++) {
         if (dst_a[base + w] != src_a[base + w]) {
            dst_a[base + w] = src_a[base + w];
            elem_changed = true;
         }
         if (dst_b != NULL && dst_b[base + w] != src_b[base + w]) {
            dst_b[base + w] = src_b[base + w];
            elem_changed = true;
         }
      }
      if (elem_changed) {
         changed = true;
         if (sync_out)
            island_sync_out_slice(m, isl, s, (uint32_t)e * s->width,
                                  s->width);
      }
   }

   *changed_out = changed;
   return true;
}

static inline uint64_t *island_glitch_log(rt_island_t *isl,
                                          const rt_island_sig_t *s)
{
   const uint32_t off = island_glitch_log_off(s);
   assert(isl->next_state != NULL);
   assert(off + RT_ISLAND_GLITCH_BYTES(s->nwords,
                                       s->flags & RT_ISIG_TWO_STATE)
          <= isl->state_bytes);
   return (uint64_t *)(isl->next_state + off);
}

static void island_publish_direct(rt_island_sig_t *s)
{
   for (uint32_t t = 0; t < s->n_direct_targets; t++) {
      rt_island_sig_t *dst_s = s->direct_targets[t];
      if (island_copy_direct_target(s, t)
          && (dst_s->flags & RT_ISIG_COMB_READ)
          && dst_s->isl->eval_handle != JIT_HANDLE_INVALID)
         island_mark_dirty(dst_s->isl);
   }
}

// Publishes the values of an SV island register that non-blocking
// assignments of this time step overwrote (RT_ISIG_GLITCH_LOG), in order,
// before its commit publishes the final value.  Returns true when the
// state now holds the last of them.
__attribute__((noinline))
static bool island_commit_glitch(rt_model_t *m, rt_island_t *isl,
                                 const rt_island_ff_desc_t *d, uint64_t *log)
{
   rt_island_sig_t *s = &(isl->sigs[d->sig_idx]);
   const uint64_t count = log[0];
   log[0] = 0;

   // A forced register does not change
   if (isl->has_forces)
      return false;

   if (unlikely(count > RT_ISLAND_GLITCH_CAP)) {
      static bool warned = false;
      if (!warned) {
         warnf("%s was assigned more than %u different values by "
               "non-blocking assignments in one time step: the events of "
               "the later ones are not reproduced, run with "
               "--rtl-islands=off for exact results",
               s->sig != NULL && s->sig->where != NULL
               ? istr(tree_ident(s->sig->where)) : "a register",
               RT_ISLAND_GLITCH_CAP);
         warned = true;
      }
   }

   const uint32_t nwords = s->nwords;
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint32_t n = MIN(count, RT_ISLAND_GLITCH_CAP);
   const uint64_t *ent_a = log + 1;
   const uint64_t *ent_b = ent_a + RT_ISLAND_GLITCH_CAP * nwords;
   uint64_t *dst_a = (uint64_t *)(isl->state + s->a_off);
   uint64_t *dst_b = two_state ? NULL : (uint64_t *)(isl->state + s->b_off);
   const size_t nbytes = nwords * sizeof(uint64_t);

   for (uint32_t e = 0; e < n; e++) {
      memcpy(dst_a, ent_a + e * nwords, nbytes);
      if (dst_b != NULL)
         memcpy(dst_b, ent_b + e * nwords, nbytes);
      if (d->flags & RT_IFF_DIRECT_LINK)
         island_publish_direct(s);
      else
         island_sync_out_sig(m, isl, s);
   }

   return true;
}

// Commit of a run of registers (RT_IFF_RUN)
static inline bool island_commit_run(rt_island_t *isl,
                                     const rt_island_ff_desc_t *d)
{
   uint8_t *dst = isl->state + d->a_off;
   const uint8_t *src = isl->next_state + d->a_off;
   const size_t nbytes = (size_t)d->count * sizeof(uint64_t);
   if (memcmp(dst, src, nbytes) == 0)
      return false;
   memcpy(dst, src, nbytes);
   return true;
}

// Commit of one descriptor of a domain other than a run
static inline void island_commit_desc(rt_model_t *m, rt_island_t *isl,
                                      const rt_island_ff_desc_t *d,
                                      bool has_forces, bool act,
                                      bool *comb_need_eval)
{
   if (unlikely(d->flags & RT_IFF_SPARSE_RAM)) {
      island_commit_sparse_log(m, isl, has_forces, comb_need_eval);
      return;
   }
   bool whole = true;
   if (unlikely(d->flags & RT_IFF_TOUCH_LOG)) {
      bool changed = false;
      if (island_commit_touch(m, isl, d, has_forces, &changed)) {
         if (!changed)
            return;
         whole = false;   // Changed elements are already published
      }
   }

   uint64_t *glog;
   if (unlikely(d->flags & RT_IFF_GLITCH)
       && unlikely(*(glog = island_glitch_log(isl, &(isl->sigs[d->sig_idx])))
                   != 0)
       && island_commit_glitch(m, isl, d, glog)) {
      if (unlikely(act) && (d->flags & RT_IFF_ACT))
         isl->state[d->sig_idx] = 1;
      if (d->flags & RT_IFF_COMB_READ)
         *comb_need_eval = true;
   }

   if (whole) {
      if (unlikely(has_forces)) {
         rt_island_force_t *f =
            (rt_island_force_t *)island_find_force(isl, d->sig_idx);
         if (f != NULL)
            island_apply_force_entry(isl->next_state,
                                     &(isl->sigs[d->sig_idx]), f, true);
      }

      if (!island_commit_desc_buf(isl, d))
         return;
   }

   if (unlikely(act) && (d->flags & RT_IFF_ACT))
      isl->state[d->sig_idx] = 1;

   if (d->flags & RT_IFF_COMB_READ)
      *comb_need_eval = true;

   if (unlikely(d->flags & RT_IFF_HAS_NOTIFY)) {
      rt_island_sig_t *s = &(isl->sigs[d->sig_idx]);
      if (d->flags & RT_IFF_DIRECT_LINK)
         island_publish_direct(s);
      else if (whole)
         island_sync_out_sig(m, isl, s);
   }
}

static void island_commit_domain(rt_model_t *m, rt_island_domain_t *dom)
{
   rt_island_t *isl = dom->isl;
   if (island_vhdl_muted(isl))
      return;
   island_snapshot_shadows(isl);
   if (unlikely(dom->spec_held_w))
      (void)island_spec_ff_unhold(dom);
   const bool has_forces = isl->has_forces;
   const bool use_runs = !has_forces && dom->ff_runs != NULL;
   const rt_island_ff_desc_t *descs = use_runs ? dom->ff_runs : dom->ff_descs;
   const uint32_t n_write = use_runs ? dom->n_ff_runs : dom->n_write_sigs;
   const bool act = isl->act_on;
   bool comb_need_eval = false;
   for (uint32_t j = 0; j < dom->n_glitch_resets; j++) {
      uint64_t *count = (uint64_t *)(isl->next_state + dom->glitch_resets[j]);
      if (unlikely(*count != 0))
         *count = 0;
   }
   for (uint32_t j = 0; j < n_write; j++) {
      const rt_island_ff_desc_t *d = &(descs[j]);
      if (likely(d->flags & RT_IFF_RUN)) {
         if (island_commit_run(isl, d) && (d->flags & RT_IFF_COMB_READ))
            comb_need_eval = true;
         continue;
      }
      island_commit_desc(m, isl, d, has_forces, act, &comb_need_eval);
   }

   // A flip-flop process assigned a value an always @(...) block still
   // waiting for its first event wakes up for (vlog_island_arm_after_store)
   for (uint32_t j = 0; j < dom->n_arm_words; j++) {
      uint64_t *word = (uint64_t *)(isl->state + dom->arm_words[j]);
      if (unlikely(*word == 2)) {
         *word = 1;
         comb_need_eval = true;
      }
   }

   if (comb_need_eval && isl->eval_handle != JIT_HANDLE_INVALID)
      island_mark_dirty(isl);
   if (unlikely(isl->has_ccone_dis_internal))
      island_ccone_check_dis_sigs(isl);
}

static void island_sdom_prog_clear(rt_sdom_prog_t *p)
{
   free(p->run1);
   free(p->run2);
   free(p->runn);
   free(p->resets);
   free(p->arms);
   free(p->items);
   free(p->isls);
   free(p->shadow_isls);
   free(p->dis_isls);
   free(p->bits);
   memset(p, 0, sizeof(rt_sdom_prog_t));
}

static void island_sdom_prog_free(rt_super_domain_t *sd)
{
   if (sd->prog != NULL) {
      island_sdom_prog_clear(sd->prog);
      free(sd->prog);
      sd->prog = NULL;
   }
}

// The commit of a "plain" domain is split: its register runs (RT_IFF_RUN),
// glitch log count resets and arm word tests only change its own registers,
// which nothing the other domains' commits do reads, so they are done first
// for all plain domains; its other descriptors (published registers, logs,
// memories) and the island's dirty mark follow in domain order between the
// commits of the domains that are not plain (forces, held signals, a
// register an input sync or another domain also writes).
static bool island_sdom_dom_plain(const rt_island_domain_t *dom)
{
   const rt_island_t *isl = dom->isl;
   if (isl->is_vhdl || isl->has_forces || isl->spec_held || dom->spec_held_w
       || dom->needs_presync || isl->next_state == NULL)
      return false;
   if (dom->n_write_sigs > 0 && dom->ff_runs == NULL)
      return false;
   for (uint32_t j = 0; j < dom->n_write_sigs; j++) {
      if (isl->sigs[dom->write_sigs[j]].flags & RT_ISIG_IN)
         return false;
   }
   return true;
}

static void island_sdom_prog_build(rt_super_domain_t *sd)
{
   rt_island_mgr_t *mgr = sd->mgr;
   if (sd->prog == NULL)
      sd->prog = xcalloc(sizeof(rt_sdom_prog_t));
   rt_sdom_prog_t *p = sd->prog;
   island_sdom_prog_clear(p);
   p->gen = mgr->dom_prog_gen;
   const uint32_t n = sd->n_doms;
   p->n_doms = n;
   if (n == 0)
      return;
   p->n_words = (n + 1u + 63u) / 64u;
   p->bits = xcalloc_array(p->n_words, sizeof(uint64_t));
   p->isls = xcalloc_array(n, sizeof(rt_island_t *));

   A(rt_sdom_run_t) run1 = AINIT;
   A(rt_sdom_run_t) run2 = AINIT;
   A(rt_sdom_runn_t) runn = AINIT;
   A(uint64_t *) resets = AINIT;
   A(rt_sdom_arm_t) arms = AINIT;
   A(rt_sdom_item_t) items = AINIT;
   A(rt_island_t *) shadow_isls = AINIT;
   A(rt_island_t *) dis_isls = AINIT;

   for (uint32_t k = 0; k < n; k++) {
      const rt_island_domain_t *dom = sd->doms[k];
      rt_island_t *isl = dom->isl;
      if (dom->n_write_sigs == 0 && isl->sparse_log_off == 0)
         continue;
      if (!island_sdom_dom_plain(dom)) {
         APUSH(items, ((rt_sdom_item_t){ NULL, k }));
         continue;
      }

      p->isls[k] = isl;
      p->n_plain++;
      if (isl->shadow_state != NULL) {
         bool seen = false;
         for (unsigned si = 0; si < shadow_isls.count && !seen; si++)
            seen = (shadow_isls.items[si] == isl);
         if (!seen)
            APUSH(shadow_isls, isl);
      }
      if (isl->has_ccone_dis_internal) {
         bool seen = false;
         for (unsigned di = 0; di < dis_isls.count && !seen; di++)
            seen = (dis_isls.items[di] == isl);
         if (!seen)
            APUSH(dis_isls, isl);
      }
      const uint32_t delta = (uint32_t)(isl->next_state - isl->state);
      for (uint32_t j = 0; j < dom->n_glitch_resets; j++)
         APUSH(resets, (uint64_t *)(isl->next_state + dom->glitch_resets[j]));
      for (uint32_t j = 0; j < dom->n_ff_runs; j++) {
         const rt_island_ff_desc_t *d = &(dom->ff_runs[j]);
         if (!(d->flags & RT_IFF_RUN)) {
            APUSH(items, ((rt_sdom_item_t){ d, k }));
            continue;
         }
         const uint32_t bit = (d->flags & RT_IFF_COMB_READ) ? k : n;
         uint64_t *dst = (uint64_t *)(isl->state + d->a_off);
         if (d->count == 1)
            APUSH(run1, ((rt_sdom_run_t){ dst, delta, bit }));
         else if (d->count == 2)
            APUSH(run2, ((rt_sdom_run_t){ dst, delta, bit }));
         else if (d->count > 0)
            APUSH(runn, ((rt_sdom_runn_t){ dst, delta, bit, d->count }));
      }
      for (uint32_t j = 0; j < dom->n_arm_words; j++)
         APUSH(arms, ((rt_sdom_arm_t){
                  (uint64_t *)(isl->state + dom->arm_words[j]), k }));
   }

   p->run1 = run1.items;     p->n_run1 = run1.count;
   p->run2 = run2.items;     p->n_run2 = run2.count;
   p->runn = runn.items;     p->n_runn = runn.count;
   p->resets = resets.items; p->n_resets = resets.count;
   p->arms = arms.items;     p->n_arms = arms.count;
   p->items = items.items;   p->n_items = items.count;
   p->shadow_isls = shadow_isls.items; p->n_shadow_isls = shadow_isls.count;
   p->dis_isls = dis_isls.items;       p->n_dis_isls = dis_isls.count;
}

static inline void island_sdom_prog_mark(rt_island_t *isl)
{
   if (isl->eval_handle != JIT_HANDLE_INVALID)
      island_mark_dirty(isl);
}

// Next set bit at or after position *W * 64 of P->bits (cleared as they
// are read), UINT32_MAX when there is none
static inline uint32_t island_sdom_next_bit(rt_sdom_prog_t *p, uint32_t *w,
                                            uint64_t *msk)
{
   while (*msk == 0) {
      if (++(*w) >= p->n_words)
         return UINT32_MAX;
      *msk = p->bits[*w];
      p->bits[*w] = 0;
   }
   const uint32_t k = (*w << 6) + (uint32_t)__builtin_ctzll(*msk);
   *msk &= *msk - 1u;
   return k;
}

// The same as island_commit_domain for each domain of the super-domain in
// turn (see island_sdom_dom_plain)
static void island_commit_sdom_prog(rt_model_t *m, rt_super_domain_t *sd)
{
   rt_sdom_prog_t *p = sd->prog;
   if (unlikely(p->n_shadow_isls > 0)) {
      for (uint32_t i = 0; i < p->n_shadow_isls; i++)
         island_snapshot_shadows(p->shadow_isls[i]);
   }
   uint64_t *restrict bits = p->bits;

   for (uint32_t i = 0; i < p->n_resets; i++) {
      if (unlikely(*p->resets[i] != 0))
         *p->resets[i] = 0;
   }

   for (uint32_t i = 0; i < p->n_run1; i++) {
      const rt_sdom_run_t *r = &(p->run1[i]);
      uint64_t *dst = r->dst;
      const uint64_t *src = (const uint64_t *)((uint8_t *)dst + r->delta);
      const uint64_t x = dst[0] ^ src[0];
      dst[0] = src[0];
      bits[r->bit >> 6] |= (uint64_t)(x != 0) << (r->bit & 63);
   }

   for (uint32_t i = 0; i < p->n_run2; i++) {
      const rt_sdom_run_t *r = &(p->run2[i]);
      uint64_t *dst = r->dst;
      const uint64_t *src = (const uint64_t *)((uint8_t *)dst + r->delta);
      const uint64_t x = (dst[0] ^ src[0]) | (dst[1] ^ src[1]);
      dst[0] = src[0];
      dst[1] = src[1];
      bits[r->bit >> 6] |= (uint64_t)(x != 0) << (r->bit & 63);
   }

   for (uint32_t i = 0; i < p->n_runn; i++) {
      const rt_sdom_runn_t *r = &(p->runn[i]);
      uint64_t *dst = r->dst;
      const uint64_t *src = (const uint64_t *)((uint8_t *)dst + r->delta);
      const size_t nbytes = (size_t)r->nwords * sizeof(uint64_t);
      if (memcmp(dst, src, nbytes) != 0) {
         memcpy(dst, src, nbytes);
         bits[r->bit >> 6] |= UINT64_C(1) << (r->bit & 63);
      }
   }

   for (uint32_t i = 0; i < p->n_arms; i++) {
      uint64_t *word = p->arms[i].word;
      if (unlikely(*word == 2)) {
         *word = 1;
         bits[p->arms[i].bit >> 6] |= UINT64_C(1) << (p->arms[i].bit & 63);
      }
   }

   // The other descriptors, domain commits and dirty marks in domain order
   const uint32_t n = p->n_doms;
   bits[n >> 6] &= ~(UINT64_C(1) << (n & 63));
   if (p->n_items == 0) {
      for (uint32_t w = 0; w < p->n_words; w++) {
         uint64_t msk = bits[w];
         if (msk == 0)
            continue;
         bits[w] = 0;
         do {
            const uint32_t k = (w << 6) + (uint32_t)__builtin_ctzll(msk);
            msk &= msk - 1u;
            island_sdom_prog_mark(p->isls[k]);
         } while (msk != 0);
      }
      if (unlikely(p->n_dis_isls > 0)) {
         for (uint32_t i = 0; i < p->n_dis_isls; i++)
            island_ccone_check_dis_sigs(p->dis_isls[i]);
      }
      return;
   }

   uint32_t w = 0;
   uint64_t msk = bits[0];
   bits[0] = 0;
   uint32_t kb = island_sdom_next_bit(p, &w, &msk);
   const rt_sdom_item_t *it = p->items, *end = p->items + p->n_items;
   while (it < end || kb != UINT32_MAX) {
      if (it == end || kb < it->k) {
         island_sdom_prog_mark(p->isls[kb]);
         kb = island_sdom_next_bit(p, &w, &msk);
         continue;
      }
      const uint32_t k = it->k;
      if (it->desc == NULL) {
         assert(kb != k);
         island_commit_domain(m, sd->doms[k]);
         it++;
         continue;
      }
      rt_island_t *isl = p->isls[k];
      const bool act = isl->act_on;
      bool comb_need_eval = false;
      for (; it < end && it->k == k; it++)
         island_commit_desc(m, isl, it->desc, false, act, &comb_need_eval);
      if (kb == k) {
         comb_need_eval = true;
         kb = island_sdom_next_bit(p, &w, &msk);
      }
      if (comb_need_eval)
         island_sdom_prog_mark(isl);
   }
   if (unlikely(p->n_dis_isls > 0)) {
      for (uint32_t i = 0; i < p->n_dis_isls; i++)
         island_ccone_check_dis_sigs(p->dis_isls[i]);
   }
}

static void island_eval_clusters_tramp(void *arg)
{
   island_eval_guard_ctx_t *g = arg;
   island_jit_guarded = true;
   jit_batch_ctx_t batch;
   jit_batch_begin(g->jit, &batch);
   island_batch_args = batch.args;
   g->ok = island_eval_dirty_clusters(g->jit, g->m, g->mgr, g->tlab, false);
   island_batch_args = NULL;
   jit_batch_end(&batch);
}

void rt_island_commit_ff(rt_model_t *m, rt_island_mgr_t *mgr, tlab_t *tlab)
{
   if (unlikely(island_poison_on) && mgr != NULL)
      island_poison_all(mgr);
   if (mgr == NULL
       || (mgr->ff_commit_q.count == 0 && mgr->super_commit_q.count == 0))
      return;

   ISTAT(island_stats.dom_commits += mgr->ff_commit_q.count);
   for (unsigned i = 0; i < mgr->ff_commit_q.count; i++) {
      rt_island_domain_t *dom = mgr->ff_commit_q.items[i];
      dom->in_commit_q = false;
      if (!island_vhdl_muted(dom->isl))
         island_commit_domain(m, dom);
   }
   mgr->ff_commit_q.count = 0;

   const bool packed = island_pack_dom_on && mgr->fast
      && mgr->n_forced_islands == 0;
   for (unsigned i = 0; i < mgr->super_commit_q.count; i++) {
      rt_super_domain_t *sd = mgr->super_commit_q.items[i];
      sd->in_commit_q = false;
      ISTAT(island_stats.dom_commits += sd->n_doms);
      if (packed && !island_edge_is_vhdl(sd->edge_flags)) {
         rt_sdom_prog_t *p = sd->prog;
         if (p == NULL || p->gen != mgr->dom_prog_gen
             || p->n_doms != sd->n_doms) {
            island_sdom_prog_build(sd);
            p = sd->prog;
         }
         ISTAT(island_stats.dom_packed += p->n_plain);
         island_commit_sdom_prog(m, sd);
         continue;
      }
      for (uint32_t d = 0; d < sd->n_doms; d++)
         island_commit_domain(m, sd->doms[d]);
   }
   mgr->super_commit_q.count = 0;

   if (mgr->dirty_clusters.count > 0) {
      jit_t *jit = rt_island_model_jit(m);
      if (mgr->fast && !island_jit_guarded) {
         island_eval_guard_ctx_t g = {
            .jit = jit, .m = m, .mgr = mgr, .tlab = tlab, .ok = false,
         };
         (void)jit_run_guarded(jit, island_eval_clusters_tramp, &g);
         island_jit_guarded = false;
         island_batch_args = NULL;
      }
      else
         island_eval_dirty_clusters(jit, m, mgr, tlab, false);
   }
}

bool rt_island_has_pending_ccones(const rt_island_mgr_t *mgr)
{
   return mgr != NULL && mgr->ccone_pending_q.count > 0;
}

static uint64_t island_ccone_dis_sig_hash(rt_island_t *isl,
                                          const rt_island_ccone_t *cc)
{
   if (cc->n_dis_sigs == 0)
      return 0;
   if (unlikely(isl->has_dirty_inputs)) {
      island_sync_dirty_inputs(isl);
      isl->has_dirty_inputs = false;
   }
   uint64_t h = UINT64_C(14695981039346656037);
   for (uint32_t k = 0; k < cc->n_dis_sigs; k++) {
      rt_island_sig_t *ds = &(isl->sigs[cc->dis_sigs[k]]);
      if (unlikely(ds->in_defer_in) && ds->sig != NULL)
         island_sync_in_sig(isl, ds);
      const uint32_t nw = ds->nwords * ds->nelems;
      const uint64_t *ap = (const uint64_t *)(isl->state + ds->a_off);
      for (uint32_t w = 0; w < nw; w++) {
         h ^= ap[w];
         h *= UINT64_C(1099511628211);
      }
      if (!(ds->flags & RT_ISIG_TWO_STATE)) {
         const uint64_t *bp = (const uint64_t *)(isl->state + ds->b_off);
         for (uint32_t w = 0; w < nw; w++) {
            h ^= bp[w];
            h *= UINT64_C(1099511628211);
         }
      }
   }
   return h;
}

bool rt_island_verify_ccone_pre_clear(rt_island_mgr_t *mgr, const sva_t *sva)
{
   if (mgr == NULL || mgr->verify_ccone_by_sva == NULL || sva == NULL)
      return false;
   rt_island_ccone_t *cc = hash_get(mgr->verify_ccone_by_sva, sva);
   if (cc == NULL)
      return false;
   if (cc->disable_flag_sig != NULL
       && island_read_disable_flag(cc->disable_flag_sig, cc->disable_flag_off))
      cc->verify_flag_seen = true;
   cc->verify_armed_pre = cc->armed;
   cc->verify_dis_hash = island_ccone_dis_sig_hash(cc->isl, cc);
   cc->verify_armed_valid = true;
   return true;
}

static bool island_eval_ccones_inner(jit_t *jit, rt_model_t *m,
                                     rt_island_mgr_t *mgr, tlab_t *tlab)
{
   const unsigned n_grp = mgr->ccone_pending_q.count;
   if (n_grp == 0)
      return true;

   if (unlikely(mgr->dis_check_q.count > 0))
      island_flush_dis_checks(mgr);

   const bool can_claim = rt_engine_can_claim(m);
   const bool verify = mgr->checker_verify;

   tlab_t null_tlab;
   tlab_t *use_tlab = tlab;
   if (unlikely(use_tlab == NULL)) {
      null_tlab = jit_null_tlab(jit);
      use_tlab = &null_tlab;
   }

   for (unsigned g = 0; g < n_grp; g++) {
      rt_ccone_clk_group_t *grp = mgr->ccone_pending_q.items[g];
      grp->in_pending_q = false;

      if (!can_claim && !verify)
         continue;

      for (uint32_t c = 0; c < grp->n_ccones; c++) {
         rt_island_ccone_t *cc = grp->ccones[c];
         rt_island_t *isl = cc->isl;

         // Ensure shadow_state holds the Preponed value of this step
         island_snapshot_shadows(isl);

         // Parent-scope $sampled.* signals are already Preponed shadows
         // maintained by the parent's $postponed_a helper (including its
         // 0ms+0 initial update); mirror their current value into shadow_state.
         if (unlikely(isl->has_ext_sampled) && isl->shadow_state != NULL) {
            if (unlikely(isl->has_dirty_inputs)) {
               island_sync_dirty_inputs(isl);
               isl->has_dirty_inputs = false;
            }
            for (uint32_t k = 0; k < isl->n_shadow_copies; k++) {
               const rt_island_shadow_copy_t *sc = &(isl->shadow_copies[k]);
               if (!sc->is_ext_sampled)
                  continue;
               rt_island_sig_t *s = &(isl->sigs[sc->sig_idx]);
               if (unlikely(s->in_defer_in) && s->sig != NULL)
                  island_sync_in_sig(isl, s);
               memcpy(isl->shadow_state + sc->dst_a, isl->state + sc->src_a,
                      sc->bytes);
               if (sc->src_b != UINT32_MAX)
                  memcpy(isl->shadow_state + sc->dst_b, isl->state + sc->src_b,
                         sc->bytes);
            }
         }

         // Ensure live state is current for disable iff evaluation
         if (cc->flags & RT_ICCONE_HAS_DISABLE) {
            if (unlikely(isl->has_dirty_inputs)) {
               island_sync_dirty_inputs(isl);
               isl->has_dirty_inputs = false;
            }
            for (uint32_t k = 0; k < cc->n_dis_sigs; k++) {
               rt_island_sig_t *ds = &(isl->sigs[cc->dis_sigs[k]]);
               if (unlikely(ds->in_defer_in) && ds->sig != NULL)
                  island_sync_in_sig(isl, ds);
            }
         }

         if (unlikely(cc->sva == NULL)) {
            cc->proc = rt_engine_get_proc(m, isl->inst_ctx, cc->proc_id);
            cc->sva = sva_for_proc(cc->proc);
            cc->use_dfa = sva_has_dfa(cc->sva);
            if (cc->sva != NULL) {
               if (!cc->quiet_probed) {
                  cc->has_quiet = sva_probe_quiet(cc->sva, cc->quiet_bits,
                                                  SVA_QUIET_MAX_LEAVES);
                  cc->quiet_probed = true;
               }
               sva_set_notify(cc->sva, &cc->armed);
            }
         }

         uint64_t out_buf[3] = { 0, 0, 0 };
         uint8_t *sh = isl->shadow_state != NULL ? isl->shadow_state : isl->state;
         if (likely(island_batch_args != NULL)) {
            jit_scalar_t *args = island_batch_args;
            args[0].pointer = isl->inst_ctx;
            args[1].pointer = isl->state;
            args[2].pointer = sh;
            args[3].pointer = cc->hist_state;
            args[4].pointer = out_buf;
            if (likely(cc->eval_fn != NULL))
               (*cc->eval_fn)(cc->eval_func, NULL, args, use_tlab);
            else {
               jit_call_args_guarded(jit, cc->eval_handle, args, use_tlab);
               cc->eval_func = jit_try_resolve_native(jit, cc->eval_handle,
                                                      &cc->eval_fn);
            }
            if (tlab != NULL
                && unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0))
               tlab_reset(tlab);
         }
         else {
            jit_scalar_t args[5] = {
               { .pointer = isl->inst_ctx },
               { .pointer = isl->state },
               { .pointer = sh },
               { .pointer = cc->hist_state },
               { .pointer = out_buf },
            };
            jit_scalar_t res = { .integer = 0 };
            if (!jit_vfastcall(jit, cc->eval_handle, args, 5, &res, 1,
                               use_tlab))
               return false;
            if (tlab != NULL
                && unlikely(tlab->alloc != 0 || tlab->mem_dirty != 0))
               tlab_reset(tlab);
         }

         const uint64_t leaf_mask = out_buf[0];
         const uint64_t unk_mask = out_buf[1];
         const bool live_dis = (out_buf[2] != 0);

         int disable_val = 0;
         bool post_kernel_dis = false;
         if (cc->flags & RT_ICCONE_HAS_DISABLE) {
            if (unlikely(verify) && cc->verify_armed_valid
                && island_ccone_dis_sig_hash(isl, cc) != cc->verify_dis_hash)
               post_kernel_dis = true;
            if (cc->flags & RT_ICCONE_DISABLE_IN_ENGINE) {
               const bool sticky = (cc->sticky_disable != 0);
               cc->sticky_disable = 0;
               disable_val = live_dis ? 1 : (sticky ? 2 : 0);
            }
            else {
               bool flag_set = false;
               if (cc->disable_flag_sig != NULL) {
                  if (unlikely(verify)) {
                     flag_set = cc->verify_flag_seen
                        || island_read_disable_flag(cc->disable_flag_sig,
                                                    cc->disable_flag_off);
                     cc->verify_flag_seen = false;
                  }
                  else {
                     flag_set = island_read_disable_flag(cc->disable_flag_sig,
                                                         cc->disable_flag_off);
                     if (flag_set && can_claim)
                        island_clear_disable_flag(m, cc->disable_flag_sig,
                                                  cc->disable_flag_off);
                  }
               }
               disable_val = live_dis ? 1 : (flag_set ? 2 : 0);
            }
         }

         uint8_t armed = cc->armed;
         if (unlikely(verify) && cc->verify_armed_valid) {
            armed = cc->verify_armed_pre;
            cc->verify_armed_valid = false;
         }
         const bool quiet_hit = (unk_mask == 0 && cc->has_quiet
            && leaf_mask < (UINT64_C(1) << SVA_QUIET_MAX_LEAVES)
            && ((cc->quiet_bits[leaf_mask >> 6] >> (leaf_mask & 63u)) & 1u));
         const bool fast_quiet = (armed == 0)
            && (disable_val == 1 || quiet_hit);

         if (unlikely(verify)) {
            rt_checker_verify_ccone_engine(m, cc->sva, cc->proc, leaf_mask,
                                           unk_mask, disable_val, armed,
                                           fast_quiet, post_kernel_dis);
            continue;
         }

         if (fast_quiet) {
            if (cc->sva != NULL)
               sva_account_outcome(cc->sva,
                                   sva_quiet_outcome(cc->sva, leaf_mask,
                                                     disable_val),
                                   1);
            continue;
         }

         if (likely(cc->sva != NULL && cc->proc != NULL)) {
            if (likely(cc->use_dfa)) {
               if (unlikely(sva_dfa_tick_engine(cc->sva, leaf_mask,
                                                disable_val)))
                  rt_model_push_sva_wake(m, cc->sva, cc->proc);
            }
            else {
               rt_model_push_sva_batch(m, cc->sva, leaf_mask, disable_val,
                                       cc->proc, true);
            }
         }
      }
   }

   if (mgr->ccone_pending_q.count > n_grp) {
      memmove(mgr->ccone_pending_q.items, mgr->ccone_pending_q.items + n_grp,
              (mgr->ccone_pending_q.count - n_grp)
              * sizeof(rt_ccone_clk_group_t *));
      mgr->ccone_pending_q.count -= n_grp;
   }
   else
      mgr->ccone_pending_q.count = 0;

   return true;
}

static void island_eval_ccones_tramp(void *arg)
{
   island_eval_guard_ctx_t *g = arg;
   island_jit_guarded = true;
   jit_batch_ctx_t batch;
   jit_batch_begin(g->jit, &batch);
   island_batch_args = batch.args;
   g->ok = island_eval_ccones_inner(g->jit, g->m, g->mgr, g->tlab);
   island_batch_args = NULL;
   jit_batch_end(&batch);
}

bool rt_island_eval_ccones(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                           tlab_t *tlab)
{
   if (mgr == NULL || mgr->ccone_pending_q.count == 0)
      return true;
   if (mgr->fast && !island_jit_guarded) {
      island_eval_guard_ctx_t g = {
         .jit = jit, .m = m, .mgr = mgr, .tlab = tlab, .ok = false,
      };
      const bool ran = jit_run_guarded(jit, island_eval_ccones_tramp, &g);
      island_jit_guarded = false;
      island_batch_args = NULL;
      return ran && g.ok;
   }
   return island_eval_ccones_inner(jit, m, mgr, tlab);
}

void rt_island_end_of_step(rt_model_t *m, rt_island_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->has_ccones)
      return;

   // Flush any deferred or lazy input changes on C-cone islands so isl->state
   // holds the exact end-of-step values before the next time step starts.
   if (unlikely(mgr->defer_in_q.count > 0)) {
      unsigned keep = 0;
      for (unsigned i = 0; i < mgr->defer_in_q.count; i++) {
         rt_island_sig_t *s = mgr->defer_in_q.items[i];
         rt_island_t *isl = s->isl;
         if (isl->shadow_state != NULL) {
            s->in_defer_in = false;
            if (likely(isl->in_descs != NULL))
               island_sync_in_desc(isl, &(isl->in_descs[s->in_idx]),
                                   isl->act_on);
            else if (s->sig != NULL)
               island_sync_in_sig(isl, s);
         }
         else
            mgr->defer_in_q.items[keep++] = s;
      }
      mgr->defer_in_q.count = keep;
   }

   if (unlikely(mgr->dirty_shadow_in_q.count > 0)) {
      for (unsigned i = 0; i < mgr->dirty_shadow_in_q.count; i++) {
         rt_island_t *isl = mgr->dirty_shadow_in_q.items[i];
         isl->in_dirty_shadow_in_q = false;
         if (isl->has_dirty_inputs) {
            island_sync_dirty_inputs(isl);
            isl->has_dirty_inputs = false;
         }
      }
      mgr->dirty_shadow_in_q.count = 0;
   }

   if (unlikely(mgr->dis_check_q.count > 0))
      island_flush_dis_checks(mgr);
}

bool rt_island_read_sig(rt_island_mgr_t *mgr, rt_signal_t *sig,
                        uint64_t *a_out, uint64_t *b_out,
                        uint32_t *width_out, bool *two_state_out)
{
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return false;

   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   if (s == NULL)
      return false;

   rt_island_t *isl = s->isl;
   const uint32_t nwords = s->nwords;
   const uint32_t nelems = s->nelems;
   if (s->flags & RT_ISIG_STD_LOGIC9) {
      if (s->elem_size != 1)
         return false;
      const uint8_t *src = isl->state + s->a_off;
      for (uint32_t e = 0; e < nelems; e++) {
         uint64_t *ea = a_out != NULL ? a_out + e * nwords : NULL;
         uint64_t *eb = b_out != NULL ? b_out + e * nwords : NULL;
         if (ea != NULL) memset(ea, 0, nwords * sizeof(uint64_t));
         if (eb != NULL) memset(eb, 0, nwords * sizeof(uint64_t));
         for (uint32_t i = 0; i < s->width; i++) {
            const uint8_t sv = std_logic_to_sv(src[e * s->width + i]);
            const uint32_t bit = s->width - 1u - i;
            if (ea != NULL && (sv & 1u))
               ea[bit / 64u] |= UINT64_C(1) << (bit & 63u);
            if (eb != NULL && (sv & 2u))
               eb[bit / 64u] |= UINT64_C(1) << (bit & 63u);
         }
      }
      if (width_out != NULL)
         *width_out = s->width;
      if (two_state_out != NULL)
         *two_state_out = false;
      return true;
   }

   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const uint64_t top_mask = island_top_mask(s->width);
   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;
   bool any_held = false;

   for (uint32_t e = 0; e < nelems; e++) {
      if (unlikely(rowf && rf[e])) {
         any_held = true;
         uint64_t *ea = a_out != NULL ? a_out + (size_t)e * nwords : NULL;
         uint64_t *eb = b_out != NULL ? b_out + (size_t)e * nwords : NULL;
         if (ea != NULL) memset(ea, 0, nwords * sizeof(uint64_t));
         if (eb != NULL) memset(eb, 0, nwords * sizeof(uint64_t));
         const uint8_t *row = rx + (size_t)e * s->width;
         for (uint32_t i = 0; i < s->width; i++) {
            const uint8_t sv = std_logic_to_sv(row[i]);
            const uint32_t bit = s->width - 1u - i;
            if (ea != NULL && (sv & 1u))
               ea[bit / 64u] |= UINT64_C(1) << (bit & 63u);
            if (eb != NULL && (sv & 2u))
               eb[bit / 64u] |= UINT64_C(1) << (bit & 63u);
         }
         continue;
      }
      for (uint32_t w = 0; w < nwords; w++) {
         const uint64_t msk = (w == nwords - 1) ? top_mask : ~UINT64_C(0);
         const uint32_t idx = e * nwords + w;
         if (a_out != NULL)
            a_out[idx] = src_a[idx] & msk;
         if (b_out != NULL)
            b_out[idx] = src_b != NULL ? (src_b[idx] & msk) : 0;
      }
   }

   if (width_out != NULL)
      *width_out = s->width;
   if (two_state_out != NULL)
      *two_state_out = two_state && !any_held;
   return true;
}

static bool island_port_mirror_needs_sync(const rt_island_port_mirror_t *pm)
{
   if (pm->active)
      return false;
   if (pm->is_out)
      return true;
   const rt_island_sig_t *ps = &(pm->isl->sigs[pm->parent_sig_idx]);
   return (ps->flags & (RT_ISIG_COMB_WRITTEN | RT_ISIG_FF_WRITTEN))
      && !(ps->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED));
}

static void island_sync_port_mirror_raw(const rt_island_port_mirror_t *pm,
                                        bool update_last)
{
   rt_island_t *isl = pm->isl;
   const rt_island_sig_t *s = &(isl->sigs[pm->parent_sig_idx]);
   rt_signal_t *csig = pm->child_sig;
   const uint32_t local_off = pm->elem_off;
   const uint32_t local_cnt = pm->width;

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      const size_t elem_sz = s->elem_size;
      const size_t nbytes = (size_t)local_cnt * elem_sz;
      const uint8_t *src = isl->state + s->a_off + (size_t)local_off * elem_sz;
      memcpy(csig->shared.data, src, nbytes);
      if (update_last)
         memcpy(csig->shared.data + csig->shared.size, src, nbytes);
      return;
   }

   const uint32_t width = s->width;
   const uint32_t nwords = s->nwords;
   const bool is_std = island_sig_is_std(csig, s->flags);
   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   const uint64_t *src_a = (const uint64_t *)(isl->state + s->a_off);
   const uint64_t *src_b = two_state
      ? NULL : (const uint64_t *)(isl->state + s->b_off);
   const bool rowf = !!(s->flags & RT_ISIG_SPEC_ROWF);
   const uint8_t *rf = rowf ? island_spec_rowf(isl, s) : NULL;
   const uint8_t *rx = rowf ? island_spec_row_x(isl, s) : NULL;

   uint8_t *dst = csig->shared.data;
   for (uint32_t k = 0; k < local_cnt; k++) {
      const uint32_t pos = local_off + k;
      const uint32_t e = pos / width;
      if (unlikely(rowf && rf[e])) {
         dst[k] = rx[pos];
         continue;
      }
      const uint32_t bit = width - 1u - (pos % width);
      const uint64_t *ea = src_a + e * nwords;
      const uint64_t *eb = src_b != NULL ? src_b + e * nwords : NULL;
      const uint8_t a = (ea[bit / 64u] >> (bit & 63u)) & 1u;
      const uint8_t b = eb != NULL
         ? ((eb[bit / 64u] >> (bit & 63u)) & 1u) : 0;
      const uint8_t sv = (uint8_t)(a | (b << 1));
      dst[k] = is_std ? sv_to_std_logic(sv) : sv;
   }
   if (update_last)
      memcpy(dst + csig->shared.size, dst, local_cnt);
}

void rt_island_sync_to_signal(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_sync_to_signal(m, sig);
      return;
   }
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return;
   island_mem_unrelease(mgr, sig);

   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   for (; s != NULL; s = s->next_owner) {
      if (island_vhdl_muted(s->isl))
         continue;
      if ((s->flags & RT_ISIG_VHDL_SCHED)
          && (s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED))
          && !(s->flags & (RT_ISIG_DIRECT_LINK | RT_ISIG_PRUNED)))
         continue;
      island_sync_sig_raw(s->isl, s, false);
   }

   for (rt_island_alias_t *a = hash_get(mgr->alias_map, sig);
        a != NULL; a = a->next) {
      if (island_vhdl_muted(a->src_s->isl))
         continue;
      if (a->src_s->flags & RT_ISIG_DIRECT_LINK) {
         if (a->width > 0)
            island_sync_alias_raw_slice_to(a, 0, a->width, false);
         else
            island_sync_sig_raw_to(a->src_s->isl, a->src_s,
                                   a->sig, a->sig_offset, false);
      }
   }

   if (unlikely(mgr->port_mirror_map != NULL)) {
      rt_island_port_mirror_t *pm = hash_get(mgr->port_mirror_map, sig);
      for (; pm != NULL; pm = pm->next_for_sig) {
         if (island_port_mirror_needs_sync(pm))
            island_sync_port_mirror_raw(pm, false);
      }
   }
}

void rt_island_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_sync_if_unobserved(m, sig);
      return;
   }
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return;
   island_mem_unrelease(mgr, sig);

   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   for (; s != NULL; s = s->next_owner) {
      if (island_vhdl_muted(s->isl))
         continue;
      if ((s->flags & (RT_ISIG_PRUNED | RT_ISIG_DIRECT_LINK))
          || !(s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED)))
         island_sync_sig_raw(s->isl, s, false);
   }

   for (rt_island_alias_t *a = hash_get(mgr->alias_map, sig);
        a != NULL; a = a->next) {
      if (island_vhdl_muted(a->src_s->isl))
         continue;
      if (a->src_s->flags & RT_ISIG_DIRECT_LINK) {
         if (a->width > 0)
            island_sync_alias_raw_slice_to(a, 0, a->width, false);
         else
            island_sync_sig_raw_to(a->src_s->isl, a->src_s,
                                   a->sig, a->sig_offset, false);
      }
   }

   if (unlikely(mgr->port_mirror_map != NULL)) {
      rt_island_port_mirror_t *pm = hash_get(mgr->port_mirror_map, sig);
      for (; pm != NULL; pm = pm->next_for_sig) {
         if (island_port_mirror_needs_sync(pm))
            island_sync_port_mirror_raw(pm, false);
      }
   }
}

void rt_island_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                    uint32_t offset, uint32_t count)
{
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_sync_slice_to_signal(m, sig, offset, count);
      return;
   }
   if (count == 0)
      return;

   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return;
   island_mem_unrelease(mgr, sig);

   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   for (; s != NULL; s = s->next_owner) {
      if (island_vhdl_muted(s->isl))
         continue;
      if ((s->flags & RT_ISIG_VHDL_SCHED)
          && (s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED))
          && !(s->flags & (RT_ISIG_DIRECT_LINK | RT_ISIG_PRUNED)))
         continue;
      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_end = s_start + s->width * s->nelems;
      const uint32_t r_start = MAX(offset, s_start);
      const uint32_t r_end = MIN(offset + count, s_end);
      if (r_start < r_end)
         island_sync_sig_raw_slice(s->isl, s, r_start - s_start,
                                   r_end - r_start, false);
   }

   for (rt_island_alias_t *a = hash_get(mgr->alias_map, sig);
        a != NULL; a = a->next) {
      if (island_vhdl_muted(a->src_s->isl))
         continue;
      if (!(a->src_s->flags & RT_ISIG_DIRECT_LINK))
         continue;
      const uint32_t a_start = (uint32_t)a->sig_offset;
      const uint32_t a_end = a_start + (a->width > 0
         ? a->width : a->src_s->width * a->src_s->nelems);
      const uint32_t r_start = MAX(offset, a_start);
      const uint32_t r_end = MIN(offset + count, a_end);
      if (r_start < r_end)
         island_sync_alias_raw_slice_to(a, r_start - a_start,
                                        r_end - r_start, false);
   }

   if (unlikely(mgr->port_mirror_map != NULL)) {
      rt_island_port_mirror_t *pm = hash_get(mgr->port_mirror_map, sig);
      for (; pm != NULL; pm = pm->next_for_sig) {
         if (island_port_mirror_needs_sync(pm))
            island_sync_port_mirror_raw(pm, false);
      }
   }
}

static void island_break_direct_link(rt_model_t *m, rt_island_sig_t *first_src)
{
   A(rt_island_sig_t *) wl = AINIT;
   APUSH(wl, first_src);

   while (wl.count > 0) {
      rt_island_sig_t *src_s = APOP(wl);
      if (!(src_s->flags & RT_ISIG_DIRECT_LINK)) {
         src_s->flags &= ~RT_ISIG_DIRECT_PUB;   // Dormant: never made
         continue;
      }

      if (unlikely(island_wstats_on))
         island_wstat_cause(src_s, island_wb_cur);
      src_s->flags &= ~(RT_ISIG_DIRECT_LINK | RT_ISIG_DIRECT_PUB);
      src_s->flags |= RT_ISIG_OBSERVED;
      island_sync_sig_raw(src_s->isl, src_s, true);
      for (uint32_t a = 0; a < src_s->n_direct_aliases; a++) {
         const rt_island_alias_t *al = &(src_s->direct_aliases[a]);
         if (al->width > 0)
            island_sync_alias_raw_slice_to(al, 0, al->width, true);
         else
            island_sync_sig_raw_to(src_s->isl, src_s, al->sig,
                                   al->sig_offset, true);
      }
      if (src_s->flags & RT_ISIG_COMB_WRITTEN)
         island_add_comb_flush_sig(src_s->isl, src_s);

      const bool defer_late = src_s->isl->mgr->late_pending
         && (src_s->flags & RT_ISIG_RESET_LATE);
      const bool allow_vhdl_inline = src_s->isl->mgr->fast
         && !opt_get_int(OPT_SHUFFLE_PROCS);
      for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
         rt_island_sig_t *dst_s = src_s->direct_targets[t];
         // When late_pending holds back RT_ISIG_RESET_LATE from the kernel
         // signal above, keep dst_s in sync with the kernel signal rather than
         // copying src_s's unpublished value into dst_s (otherwise dst_s and
         // the kernel diverge and later updates matching the kernel value will
         // not fire dst_s->watch).
         if (unlikely(defer_late)) {
            if (dst_s->sig != NULL)
               island_sync_in_sig_raw(dst_s->isl, dst_s);
         }
         else
            island_copy_direct_target(src_s, t);
         // If a multi-source sliced dst_s shares other direct writers, break
         // them too so syncing dst_s from the kernel never overwrites a live
         // direct slice with a stale kernel value.
         if (dst_s->direct_srcs != NULL) {
            for (uint32_t k = 0; k < dst_s->n_direct_srcs; k++) {
               rt_island_sig_t *other = dst_s->direct_srcs[k].src_s;
               if (other != src_s && (other->flags & RT_ISIG_DIRECT_LINK))
                  APUSH(wl, other);
            }
         }
         dst_s->flags &= ~RT_ISIG_DIRECT_LINK;
         if (dst_s->watch == NULL && dst_s->sig != NULL) {
            dst_s->watch = watch_new(m, island_input_watch_cb, dst_s,
                                     WATCH_EVENT, 1);
            watch_set_inline_island(dst_s->watch,
                                    !dst_s->isl->is_vhdl || allow_vhdl_inline);
            if (dst_s->sig->shared.flags & SIG_F_PACKED)
               model_set_event_cb(m, dst_s->sig, 0, 1, dst_s->watch);
            else
               model_set_event_cb(m, dst_s->sig, dst_s->sig_offset,
                                  (int)(dst_s->width * dst_s->nelems),
                                  dst_s->watch);
         }
         if ((dst_s->flags & RT_ISIG_COMB_READ)
             && dst_s->isl->eval_handle != JIT_HANDLE_INVALID)
            island_mark_dirty(dst_s->isl);
         if (dst_s->flags & RT_ISIG_FF_WRITTEN)
            island_refresh_domain_descs(dst_s->isl);
      }
      island_refresh_domain_descs(src_s->isl);
      island_refresh_direct_comb_descs(src_s->isl);
   }
   ACLEAR(wl);
}

// RT_ISIG_DIRECT_PUB wires are made at the start of the first delta cycle
// after time zero: until then the readers take the value from the kernel
// signal through their input watches, which follows the late publication
// of always_comb values and the reset-time evaluation exactly.  At this
// point the source island state, its kernel signal and every reader agree
// (a reader with a pending input sync takes the same kernel value later).
static void island_activate_direct_pub(rt_island_mgr_t *mgr)
{
   const int64_t now = model_now(mgr->model, NULL);
   if (now == 0)
      return;

   mgr->pub_pending = false;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (!isl->has_direct_pub)
         continue;

      bool any = false;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         rt_island_sig_t *src_s = &(isl->sigs[j]);
         if ((src_s->flags & (RT_ISIG_DIRECT_PUB | RT_ISIG_DIRECT_LINK))
             != RT_ISIG_DIRECT_PUB)
            continue;
         src_s->flags |= RT_ISIG_DIRECT_LINK;
         for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
            rt_island_sig_t *dst_s = src_s->direct_targets[t];
            dst_s->flags |= RT_ISIG_DIRECT_LINK;
            dst_s->direct_src = src_s;
            if (dst_s->watch != NULL) {
               watch_free(mgr->model, dst_s->watch);
               dst_s->watch = NULL;
            }
            island_copy_direct_sig(src_s, dst_s);
         }
         any = true;
      }
      if (!any)
         continue;

      uint32_t n_dir = 0;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const uint32_t f = isl->sigs[j].flags;
         if ((f & (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
             == (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
            n_dir++;
      }
      free(isl->direct_comb_outs);
      isl->direct_comb_outs = xmalloc_array(n_dir, sizeof(uint32_t));
      isl->n_direct_comb_outs = 0;
      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const uint32_t f = isl->sigs[j].flags;
         if ((f & (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
             == (RT_ISIG_COMB_WRITTEN | RT_ISIG_DIRECT_LINK))
            isl->direct_comb_outs[isl->n_direct_comb_outs++] = j;
      }
      island_refresh_direct_comb_descs(isl);
   }
}

static void island_break_aliases(rt_model_t *m, rt_island_mgr_t *mgr,
                                 rt_signal_t *sig)
{
   const island_wire_cause_t saved = island_wb_cur;
   island_wb_cur = WB_ALIAS;
   for (rt_island_alias_t *a = hash_get(mgr->alias_map, sig);
        a != NULL; a = a->next) {
      if (a->src_s->flags & RT_ISIG_DIRECT_LINK)
         island_break_direct_link(m, a->src_s);
   }
   island_wb_cur = saved;
}

static void island_ext_deposit_watch_cb(uint64_t now, rt_signal_t *signal,
                                        rt_watch_t *watch, void *user)
{
   rt_island_sig_t *s = user;
   rt_island_t *isl = s->isl;
   island_sync_in_sig(isl, s);
   island_act_invalidate(isl);
   if (unlikely(isl->has_forces)) {
      rt_island_force_t *f = (rt_island_force_t *)island_find_force(isl, s->sig_idx);
      if (f != NULL) {
         island_apply_force_entry(isl->state, s, f, true);
         island_sync_sig_raw(isl, s, false);
      }
   }
   if (isl->next_state != NULL && !(s->flags & RT_ISIG_SPARSE_RAM))
      island_copy_sig_buf(isl->next_state, isl->state, s);
   if ((s->flags & RT_ISIG_COMB_READ)
       && isl->eval_handle != JIT_HANDLE_INVALID)
      island_mark_dirty(isl);
}

static void island_unprune_sig(rt_island_mgr_t *mgr, rt_island_sig_t *s)
{
   if (!(s->flags & RT_ISIG_PRUNED))
      return;
   if (unlikely(mgr->n_taps > 0))
      island_untap_sig(mgr, s);
   island_mem_unrelease(mgr, s->sig);
   s->flags &= ~(RT_ISIG_PRUNED | RT_ISIG_LAST_OUT_VALID);
   s->flags |= RT_ISIG_OBSERVED;
   if (mgr->reset_done)
      island_sync_sig_raw(s->isl, s, true);
   island_add_comb_flush_sig(s->isl, s);
   island_refresh_domain_descs(s->isl);
}

void rt_island_on_ext_deposit(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_on_ext_deposit(m, sig);
      return;
   }
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return;
   island_mem_unrelease(mgr, sig);

   island_spec_put_sig(mgr, sig, false);
   island_wb_cur = WB_EXT_DEPOSIT;
   island_break_aliases(m, mgr, sig);
   island_clk_copy_break(mgr, sig);

   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   for (; s != NULL; s = s->next_owner) {
      if (unlikely(island_wstats_on))
         island_wstat_cause(s, WB_EXT_DEPOSIT);
      s->flags &= ~(RT_ISIG_SOLE_OWNER | RT_ISIG_LAST_OUT_VALID);
      if (s->flags & RT_ISIG_DIRECT_LINK)
         island_break_direct_link(m, s);
      if (s->flags & RT_ISIG_PRUNED)
         island_unprune_sig(mgr, s);
      else if (!(s->flags & RT_ISIG_OBSERVED)) {
         if (!(s->flags & RT_ISIG_OUT))
            island_sync_sig_raw(s->isl, s, true);
         s->flags |= RT_ISIG_OBSERVED;
         if ((s->flags & RT_ISIG_COMB_WRITTEN) && !(s->flags & RT_ISIG_OUT))
            island_add_obs_sig(s->isl, s->sig_idx);
         island_refresh_domain_descs(s->isl);
      }
      s->flags |= RT_ISIG_VHDL_SCHED;
      if (s->ext_write_watch == NULL && s->sig != NULL) {
         s->isl->has_ext_write_watch = true;
         s->ext_write_watch = watch_new(m, island_ext_deposit_watch_cb, s,
                                        WATCH_EVENT, 1);
         if (s->sig->shared.flags & SIG_F_PACKED)
            model_set_event_cb(m, s->sig, 0, 1, s->ext_write_watch);
         else
            model_set_event_cb(m, s->sig, s->sig_offset,
                               (int)(s->width * s->nelems),
                               s->ext_write_watch);
      }
   }
}

void rt_island_on_hier_bound(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_on_hier_bound(m, sig);
      return;
   }
   rt_island_on_observer_attached(m, sig);
}

const uint8_t *rt_island_watch_owner_mute(const rt_watch_t *w)
{
   if (w == NULL)
      return NULL;
   if (w->fn == island_input_watch_cb) {
      const rt_island_sig_t *s = w->user_data;
      return s != NULL && s->isl != NULL ? s->isl->vhdl_core_mute : NULL;
   }
   if (w->fn == island_clk_watch_cb || w->fn == island_rst_watch_cb) {
      const rt_island_domain_t *dom = w->user_data;
      return dom != NULL && dom->isl != NULL ? dom->isl->vhdl_core_mute : NULL;
   }
   if (w->fn == island_super_clk_watch_cb || w->fn == island_super_rst_watch_cb) {
      const rt_super_domain_t *sdom = w->user_data;
      if (sdom == NULL || sdom->n_doms == 0)
         return NULL;
      const uint8_t *m0 = sdom->doms[0]->isl->vhdl_core_mute;
      if (m0 == NULL)
         return NULL;
      for (uint32_t d = 1; d < sdom->n_doms; d++)
         if (sdom->doms[d]->isl->vhdl_core_mute != m0)
            return NULL;
      return m0;
   }
   if (w->fn == island_ext_deposit_watch_cb) {
      const rt_island_sig_t *s = w->user_data;
      return s != NULL && s->isl != NULL ? s->isl->vhdl_core_mute : NULL;
   }
   return NULL;
}

static void island_on_observer_attached_ex(rt_model_t *m, rt_signal_t *sig,
                                           const uint8_t *owner_mute)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);
   if (unlikely(island_wdirect_leave(m, sig)))
      return;
   if (unlikely(rt_svsim_owns(sig))) {
      rt_svsim_on_observer_attached(m, sig);
      return;
   }
   if (unlikely(island_wstats_on))
      island_wb_ra = __builtin_return_address(0);
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (sig == NULL)
      return;
   if (unlikely(sig->shared.flags & SIG_F_VHDL_CORE))
      rt_svcore_vhdl_on_observer_attached_from(m, sig, owner_mute);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   island_mem_unrelease(mgr, sig);

   sig->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);
   island_wb_cur = WB_OBSERVER;
   island_break_aliases(m, mgr, sig);

   if (unlikely(mgr->port_mirror_map != NULL)) {
      rt_island_port_mirror_t *pm = hash_get(mgr->port_mirror_map, sig);
      for (; pm != NULL; pm = pm->next_for_sig) {
         if (mgr->reset_done && island_port_mirror_needs_sync(pm))
            island_sync_port_mirror_raw(pm, true);
         if (pm->is_out) {
            pm->active = true;
            pm->isl->has_active_port_mirrors = true;
         }
         rt_island_sig_t *ps = &(pm->isl->sigs[pm->parent_sig_idx]);
         if (ps->sig != NULL && ps->sig != sig)
            island_on_observer_attached_ex(m, ps->sig, owner_mute);
      }
   }

   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   for (; s != NULL; s = s->next_owner) {
      if (unlikely(island_wstats_on))
         island_wstat_cause(s, WB_OBSERVER);
      s->flags &= ~RT_ISIG_LAST_OUT_VALID;
      if (s->flags & RT_ISIG_DIRECT_PUB)
         continue;   // The kernel signal is up to date
      else if (s->flags & RT_ISIG_DIRECT_LINK)
         island_break_direct_link(m, s);
      else if (s->flags & RT_ISIG_PRUNED)
         island_unprune_sig(mgr, s);
      else if (!(s->flags & RT_ISIG_OBSERVED)) {
         if (mgr->reset_done && !(s->flags & RT_ISIG_OUT))
            island_sync_sig_raw(s->isl, s, true);
         s->flags |= RT_ISIG_OBSERVED;
         if ((s->flags & RT_ISIG_COMB_WRITTEN) && !(s->flags & RT_ISIG_OUT))
            island_add_obs_sig(s->isl, s->sig_idx);
         island_refresh_domain_descs(s->isl);
      }
   }
   sig->shared.flags |= SIG_F_OBSERVED;
}

static void island_on_internal_obs(rt_model_t *m, rt_island_t *isl,
                                   rt_signal_t *sig)
{
   island_on_observer_attached_ex(m, sig, isl != NULL ? isl->vhdl_core_mute : NULL);
}

void rt_island_on_watch_observer_attached(rt_model_t *m, rt_signal_t *sig,
                                          const rt_watch_t *w)
{
   island_on_observer_attached_ex(m, sig, rt_island_watch_owner_mute(w));
}

void rt_island_on_observer_attached(rt_model_t *m, rt_signal_t *sig)
{
   island_on_observer_attached_ex(m, sig, NULL);
}

static void island_eval_comb_now(rt_model_t *m, rt_island_t *isl)
{
   for (uint32_t j = 0; j < isl->n_in_sigs; j++) {
      rt_island_sig_t *s = &(isl->sigs[isl->in_sigs[j]]);
      if (s->flags & RT_ISIG_DIRECT_LINK)
         island_pull_direct_sig(s, false);
      else
         island_sync_in_sig(isl, s);
   }
   island_clear_in_dirty(isl);
   isl->has_dirty_inputs = false;

   if (isl->eval_handle != JIT_HANDLE_INVALID) {
      island_call_comb(rt_island_model_jit(m), m, isl, NULL);
      island_after_comb(isl);
   }

   if (isl->n_direct_comb_outs > 0 && isl->is_vhdl)
      island_comb_direct_outs(isl);
   else if (isl->n_direct_comb_outs > 0) {
      for (uint32_t j = 0; j < isl->n_direct_comb_outs; j++) {
         const rt_island_sig_t *src_s = &(isl->sigs[isl->direct_comb_outs[j]]);
         if (unlikely(!(src_s->flags & RT_ISIG_DIRECT_LINK)))
            continue;
         for (uint32_t t = 0; t < src_s->n_direct_targets; t++) {
            rt_island_sig_t *dst_s = src_s->direct_targets[t];
            if (island_copy_direct_target(src_s, t)
                && (dst_s->flags & RT_ISIG_COMB_READ)
                && dst_s->isl->eval_handle != JIT_HANDLE_INVALID) {
               island_direct_wake(dst_s->isl,
                                  !!(src_s->flags & RT_ISIG_DIRECT_PUB));
               rt_island_request_delta(m);
            }
         }
      }
   }
   if (isl->mgr->hier_built) {
      for (uint32_t j = 0; j < isl->n_ext_out_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->ext_out_sigs[j]]));
   }
   else {
      for (uint32_t j = 0; j < isl->n_out_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->out_sigs[j]]));
   }
   if (unlikely(isl->n_obs_sigs > 0)) {
      for (uint32_t j = 0; j < isl->n_obs_sigs; j++)
         island_flush_comb_out_sig(m, isl, &(isl->sigs[isl->obs_sigs[j]]));
   }

   island_clear_dirty(isl);
}

static void island_write_bits_slice_mode(rt_island_t *isl, rt_island_sig_t *s,
                                        uint32_t local_off, uint32_t local_cnt,
                                        const uint8_t *bytes,
                                        const uint64_t *a_words,
                                        const uint64_t *b_words,
                                        bool is_packed_src, uint32_t total_src_w,
                                        bool is_force, int act_mode)
{
   island_snapshot_shadows(isl);
   if (act_mode == 0)
      island_act_invalidate(isl);
   const bool exact_act = (act_mode == 1);
   bool act_chg = false;
   rt_island_force_t *f = NULL;
   if (is_force)
      f = island_get_or_add_force(isl, s);
   else if (unlikely(isl->has_forces))
      f = (rt_island_force_t *)island_find_force(isl, s->sig_idx);

   if (s->flags & RT_ISIG_STD_LOGIC9) {
      const size_t elem_sz = s->elem_size;
      uint8_t *dst = isl->state + s->a_off;
      uint8_t *ndst = (isl->next_state != NULL
                       && !(s->flags & RT_ISIG_SPARSE_RAM))
         ? isl->next_state + s->a_off : NULL;
      uint8_t *fa = f != NULL ? (uint8_t *)f->a : NULL;
      uint8_t *sa = f != NULL ? (uint8_t *)f->saved_a : NULL;
      for (uint32_t k = 0; k < local_cnt; k++) {
         const uint32_t pos = local_off + k;
         uint8_t val_buf[8] = {0};
         if (is_packed_src) {
            const uint32_t src_bit = total_src_w - 1u - k;
            const uint8_t a = (a_words[src_bit / 64u] >> (src_bit & 63u)) & 1u;
            const uint8_t b = b_words != NULL
               ? ((b_words[src_bit / 64u] >> (src_bit & 63u)) & 1u) : 0u;
            val_buf[0] = sv_to_std_logic((uint8_t)(a | (b << 1)));
         }
         else if (bytes != NULL)
            memcpy(val_buf, bytes + (size_t)k * elem_sz, elem_sz);

         const uint64_t mbit = UINT64_C(1) << (pos & 63u);
         if (is_force) {
            if (!(f->mask[pos >> 6] & mbit))
               memcpy(sa + (size_t)pos * elem_sz, dst + (size_t)pos * elem_sz,
                      elem_sz);
            f->mask[pos >> 6] |= mbit;
            memcpy(fa + (size_t)pos * elem_sz, val_buf, elem_sz);
            if (exact_act && memcmp(dst + (size_t)pos * elem_sz, val_buf, elem_sz) != 0)
               act_chg = true;
            memcpy(dst + (size_t)pos * elem_sz, val_buf, elem_sz);
         }
         else {
            if (f != NULL && (f->mask[pos >> 6] & mbit)) {
               memcpy(sa + (size_t)pos * elem_sz, val_buf, elem_sz);
               continue;
            }
            if (exact_act && memcmp(dst + (size_t)pos * elem_sz, val_buf, elem_sz) != 0)
               act_chg = true;
            memcpy(dst + (size_t)pos * elem_sz, val_buf, elem_sz);
            if (ndst != NULL)
               memcpy(ndst + (size_t)pos * elem_sz, val_buf, elem_sz);
         }
      }
      if (exact_act && act_chg)
         island_act_mark_sig(isl, s);
      return;
   }

   const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
   uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
   uint64_t *bp = two_state ? NULL : (uint64_t *)(isl->state + s->b_off);
   uint64_t *nap = isl->next_state != NULL
      ? (uint64_t *)(isl->next_state + s->a_off) : NULL;
   uint64_t *nbp = (nap != NULL && !two_state)
      ? (uint64_t *)(isl->next_state + s->b_off) : NULL;

   // Bytes come in the encoding of the signal: std_logic for VHDL
   const bool is_std = bytes != NULL && island_sig_is_std(s->sig, s->flags);

   for (uint32_t k = 0; k < local_cnt; k++) {
      const uint32_t pos = local_off + k;
      const uint32_t e = pos / s->width;
      const uint32_t bit_msb = pos % s->width;
      const uint32_t lsb = s->width - 1u - bit_msb;
      const uint32_t widx = e * s->nwords + (lsb / 64u);
      const uint64_t bit = UINT64_C(1) << (lsb & 63u);

      uint64_t a = 0, b = 0;
      if (is_packed_src) {
         const uint32_t src_bit = total_src_w - 1u - k;
         a = (a_words[src_bit / 64u] >> (src_bit & 63u)) & 1u;
         b = b_words != NULL
            ? ((b_words[src_bit / 64u] >> (src_bit & 63u)) & 1u) : 0;
      }
      else if (bytes != NULL) {
         const uint8_t v = is_std ? std_logic_to_sv(bytes[k]) : bytes[k];
         a = v & 1u;
         b = (v >> 1) & 1u;
      }

      if (two_state) {
         a &= ~b;
         b = 0;
      }

      const uint64_t na = a ? bit : 0;
      const uint64_t nb = b ? bit : 0;
      if (is_force) {
         if (!(f->mask[widx] & bit)) {
            f->saved_a[widx] = (f->saved_a[widx] & ~bit) | (ap[widx] & bit);
            if (bp != NULL)
               f->saved_b[widx] = (f->saved_b[widx] & ~bit) | (bp[widx] & bit);
         }
         f->mask[widx] |= bit;
         f->a[widx] = (f->a[widx] & ~bit) | na;
         f->b[widx] = (f->b[widx] & ~bit) | nb;
         if (exact_act && ((ap[widx] & bit) != na
                           || (bp != NULL && (bp[widx] & bit) != nb)))
            act_chg = true;
         ap[widx] = (ap[widx] & ~bit) | na;
         if (bp != NULL)
            bp[widx] = (bp[widx] & ~bit) | nb;
      }
      else {
         if (f != NULL && (f->mask[widx] & bit)) {
            f->saved_a[widx] = (f->saved_a[widx] & ~bit) | na;
            if (bp != NULL)
               f->saved_b[widx] = (f->saved_b[widx] & ~bit) | nb;
            continue;
         }
         if (exact_act && ((ap[widx] & bit) != na
                           || (bp != NULL && (bp[widx] & bit) != nb)))
            act_chg = true;
         ap[widx] = (ap[widx] & ~bit) | na;
         if (bp != NULL)
            bp[widx] = (bp[widx] & ~bit) | nb;
         if (nap != NULL)
            nap[widx] = (nap[widx] & ~bit) | na;
         if (nbp != NULL)
            nbp[widx] = (nbp[widx] & ~bit) | nb;
      }
   }

   if (exact_act && act_chg)
      island_act_mark_sig(isl, s);
   island_spec_sv_check_in(isl, s);
   if (unlikely(isl->has_ccone_dis))
      island_ccone_check_dis_sigs(isl);
}

bool rt_island_vpi_put(rt_model_t *m, rt_signal_t *sig,
                       const uint64_t *a_val, const uint64_t *b_val,
                       uint32_t width, bool is_force)
{
   if (unlikely(sig->shared.flags & SIG_F_VHDL_CORE)) {
      if (is_force)
         rt_svcore_vhdl_on_sig_force(m, sig);
      else
         rt_svcore_vhdl_on_sig_write(m, sig);
   }
   if (unlikely(island_wdirect_leave(m, sig)))
      return false;
   if (unlikely(rt_svsim_owns(sig)))
      return rt_svsim_put_packed(m, sig, 0, width,
                                 (uint64_t)(uintptr_t)a_val,
                                 (uint64_t)(uintptr_t)b_val,
                                 b_val == NULL ? PACK_SRC_VEC2 : 0u,
                                 is_force);
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL)
      return false;
   if (is_force)
      island_mem_unrelease(mgr, sig);

   island_spec_put_sig(mgr, sig, is_force);
   island_wb_cur = WB_VPI_PUT;
   island_break_aliases(m, mgr, sig);
   island_clk_copy_break(mgr, sig);
   rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
   if (s == NULL)
      return false;

   for (; s != NULL; s = s->next_owner) {
      s->flags &= ~RT_ISIG_LAST_OUT_VALID;
      if (s->flags & RT_ISIG_DIRECT_LINK)
         island_break_direct_link(m, s);
      if (s->flags & RT_ISIG_PRUNED)
         island_unprune_sig(mgr, s);
      const uint32_t total = s->width * s->nelems;
      const uint32_t cnt = MIN(width, total);
      island_write_bits_slice(s->isl, s, 0, cnt, NULL, a_val, b_val,
                              true, width, is_force);
      const bool prev_put = mgr->in_ext_put;
      mgr->in_ext_put = true;
      island_sync_out_slice(m, s->isl, s, 0, cnt);
      mgr->in_ext_put = prev_put;

      if (is_force || !(s->flags & RT_ISIG_COMB_WRITTEN)) {
         if ((s->flags & RT_ISIG_COMB_READ)
             && s->isl->eval_handle != JIT_HANDLE_INVALID) {
            island_mark_dirty(s->isl);
            rt_island_request_delta(m);
         }
      }
   }
   return true;
}

static bool island_build_cov_mask(rt_island_sig_t *owners, uint32_t offset,
                                  uint32_t count, uint64_t *stack_buf,
                                  size_t stack_words, uint64_t **mask_out,
                                  uint64_t **heap_out)
{
   const uint32_t nwords = (count + 63u) / 64u;
   uint64_t *mask = stack_buf;
   *heap_out = NULL;
   if (nwords > stack_words) {
      *heap_out = xcalloc_array(nwords, sizeof(uint64_t));
      mask = *heap_out;
   }
   else
      memset(mask, 0, (size_t)nwords * sizeof(uint64_t));
   *mask_out = mask;

   for (rt_island_sig_t *s = owners; s != NULL; s = s->next_owner) {
      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_end = s_start + s->width * s->nelems;
      const uint32_t r_start = MAX(offset, s_start);
      const uint32_t r_end = MIN(offset + count, s_end);
      for (uint32_t pos = r_start; pos < r_end; pos++) {
         const uint32_t k = pos - offset;
         mask[k >> 6] |= UINT64_C(1) << (k & 63u);
      }
   }

   for (uint32_t w = 0; w < nwords; w++) {
      const uint64_t expect = (w + 1u == nwords && (count & 63u) != 0)
         ? ((UINT64_C(1) << (count & 63u)) - 1u) : ~UINT64_C(0);
      if ((mask[w] & expect) != expect)
         return false;
   }
   return true;
}

// A force or release issued by a VHDL process changes the effective value
// of the signal in the next simulation cycle (IEEE 1076-2008 10.5.2.2), so
// the island processes that read it must see the new value only from the
// next delta cycle on, as with --rtl-islands=off.  The force entry and the
// scheduled update of the signal are created at once, but the island state
// keeps its current value until rt_island_promote_deferred (forced bits are
// also applied after an evaluation of the island in the current delta).
static inline bool island_defer_vhdl_put(rt_model_t *m,
                                         const rt_island_sig_t *s)
{
   return (s->flags & RT_ISIG_VHDL) && model_can_create_delta(m);
}

static size_t island_sig_buf_bytes(const rt_island_sig_t *s)
{
   if (s->flags & RT_ISIG_STD_LOGIC9)
      return (size_t)s->width * s->nelems * s->elem_size;
   return (size_t)s->nwords * s->nelems * sizeof(uint64_t);
}

static inline bool island_sig_has_b(const rt_island_sig_t *s)
{
   return !(s->flags & (RT_ISIG_STD_LOGIC9 | RT_ISIG_TWO_STATE));
}

static uint8_t *island_save_sig_state(const rt_island_t *isl,
                                      const rt_island_sig_t *s)
{
   const size_t bytes = island_sig_buf_bytes(s);
   const bool has_b = island_sig_has_b(s);
   uint8_t *buf = xmalloc(MAX(1u, has_b ? bytes * 2 : bytes));
   memcpy(buf, isl->state + s->a_off, bytes);
   if (has_b)
      memcpy(buf + bytes, isl->state + s->b_off, bytes);
   return buf;
}

static void island_defer_part(uint8_t *state, uint8_t *diff, uint8_t *val,
                              const uint8_t *old, size_t bytes)
{
   for (size_t i = 0; i < bytes; i++) {
      diff[i] = state[i] ^ old[i];
      val[i] = state[i];
      state[i] = old[i];
   }
}

// Puts back the state saved by island_save_sig_state and queues the change
// made since then for the next delta cycle
static void island_defer_sig_state(rt_island_t *isl, const rt_island_sig_t *s,
                                   uint8_t *old)
{
   const size_t bytes = island_sig_buf_bytes(s);
   const bool has_b = island_sig_has_b(s);
   uint8_t *buf = xmalloc(MAX(1u, bytes * (has_b ? 4 : 2)));
   island_defer_part(isl->state + s->a_off, buf, buf + bytes, old, bytes);
   if (has_b)
      island_defer_part(isl->state + s->b_off, buf + 2 * bytes,
                        buf + 3 * bytes, old + bytes, bytes);
   free(old);

   island_defer_put_t d = {
      .isl   = isl,
      .a_off = s->a_off,
      .b_off = s->b_off,
      .bytes = bytes,
      .has_b = has_b,
      .buf   = buf,
   };
   APUSH(isl->mgr->defer_put_q, d);
   rt_island_request_delta(isl->model);
}

static void island_apply_deferred_puts(rt_island_mgr_t *mgr)
{
   const unsigned n = mgr->defer_put_q.count;
   for (unsigned i = 0; i < n; i++) {
      island_defer_put_t *d = &(mgr->defer_put_q.items[i]);
      rt_island_t *isl = d->isl;
      island_snapshot_shadows(isl);
      for (int part = 0; part < (d->has_b ? 2 : 1); part++) {
         uint8_t *state = isl->state + (part ? d->b_off : d->a_off);
         const uint8_t *diff = d->buf + 2 * part * d->bytes;
         const uint8_t *val = diff + d->bytes;
         for (uint32_t k = 0; k < d->bytes; k++)
            state[k] = (state[k] & ~diff[k]) | (val[k] & diff[k]);
      }
      free(d->buf);
      island_act_invalidate(isl);
      if (isl->eval_handle != JIT_HANDLE_INVALID)
         island_mark_dirty(isl);
   }
   mgr->defer_put_q.count = 0;
}

static bool rt_island_put_bytes_impl(rt_model_t *m, rt_signal_t *sig,
                                     const uint8_t *bytes, uint32_t offset,
                                     uint32_t count, bool is_force,
                                     int act_mode)
{
   if (act_mode == 0 && unlikely(sig != NULL && (sig->shared.flags & SIG_F_VHDL_CORE))) {
      if (is_force)
         rt_svcore_vhdl_on_sig_force(m, sig);
      else
         rt_svcore_vhdl_on_sig_write(m, sig);
   }
   if (unlikely(island_wdirect_leave(m, sig)))
      return false;
   if (unlikely(rt_svsim_owns(sig)))
      return rt_svsim_put_bytes(m, sig, bytes, offset, count, is_force);
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL || count == 0)
      return false;
   if (is_force)
      island_mem_unrelease(mgr, sig);

   island_spec_put_sig(mgr, sig, is_force);
   island_wb_cur = WB_VPI_PUT;
   island_break_aliases(m, mgr, sig);
   island_clk_copy_break(mgr, sig);
   rt_island_sig_t *owners = hash_get(mgr->sig_map, sig);
   if (owners == NULL)
      return false;

   bool any_hit = false;
   bool full_cover = false;
   for (rt_island_sig_t *s = owners; s != NULL; s = s->next_owner) {
      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_end = s_start + s->width * s->nelems;
      const uint32_t r_start = MAX(offset, s_start);
      const uint32_t r_end = MIN(offset + count, s_end);
      if (r_start >= r_end)
         continue;

      any_hit = true;
      if (r_start == offset && r_end == offset + count)
         full_cover = true;

      s->flags &= ~RT_ISIG_LAST_OUT_VALID;
      if (s->flags & RT_ISIG_DIRECT_LINK)
         island_break_direct_link(m, s);
      if (s->flags & RT_ISIG_PRUNED)
         island_unprune_sig(mgr, s);

      uint8_t *saved = NULL;
      if (is_force && island_defer_vhdl_put(m, s))
         saved = island_save_sig_state(s->isl, s);

      uint64_t before[8], *before_p = NULL;
      if (s->nelems == 1 && !(s->flags & RT_ISIG_STD_LOGIC9)
          && s->nwords <= 4) {
         memcpy(before, s->isl->state + s->a_off, s->nwords * 8);
         if (!(s->flags & RT_ISIG_TWO_STATE))
            memcpy(before + s->nwords, s->isl->state + s->b_off,
                   s->nwords * 8);
         before_p = before;
      }
      if (is_force && island_comb_var(s))
         island_hold_cdrop(s->isl, s, r_start - s_start, r_end - r_start);
      island_hold_save_t hsv;
      const bool hold = island_hold_save(s->isl, s, &hsv, is_force);

      const size_t step = (s->flags & RT_ISIG_STD_LOGIC9) ? s->elem_size : 1u;
      const int slice_mode = (act_mode == 3) ? 1 : act_mode;
      island_write_bits_slice_mode(s->isl, s, r_start - s_start, r_end - r_start,
                                   bytes != NULL ? bytes + (size_t)(r_start - offset) * step : NULL,
                                   NULL, NULL, false, 0, is_force, slice_mode);
      if (hold && is_force)
         island_hold_force(s->isl, s, r_start - s_start, r_end - r_start,
                           &hsv);
      else if (hold)
         island_hold_take(s->isl, s, r_start - s_start, r_end - r_start,
                          &hsv);
      if (act_mode < 2) {
         island_note_put(s->isl, s, before_p);
         island_flush_out_slice(m, s->isl, s, r_start - s_start, r_end - r_start);
      }

      if (saved != NULL)
         island_defer_sig_state(s->isl, s, saved);
      else if (act_mode == 0 && (is_force || !(s->flags & RT_ISIG_COMB_WRITTEN))) {
         if ((s->flags & RT_ISIG_COMB_READ)
             && s->isl->eval_handle != JIT_HANDLE_INVALID) {
            island_mark_dirty(s->isl);
            rt_island_request_delta(m);
         }
      }
   }

   if (act_mode >= 2 && bytes != NULL && !(sig->shared.flags & SIG_F_PACKED)) {
      const size_t step = (sig->nexus.size > 0) ? sig->nexus.size : 1u;
      const size_t boff = (size_t)offset * step;
      const size_t nbytes = (size_t)count * step;
      if (boff + nbytes <= sig->shared.size) {
         memcpy(sig->shared.data + boff, bytes, nbytes);
         memcpy(sig->shared.data + sig->shared.size + boff, bytes, nbytes);
      }
      return true;
   }

   if (!any_hit)
      return false;
   if (full_cover)
      return true;

   uint64_t cov_stack[16];
   uint64_t *cov = NULL, *cov_heap = NULL;
   if (!island_build_cov_mask(owners, offset, count, cov_stack,
                              ARRAY_LEN(cov_stack), &cov, &cov_heap)) {
      const size_t step = (sig->shared.flags & SIG_F_PACKED)
         ? 1u : (sig->nexus.size > 0 ? sig->nexus.size : 1u);
      uint32_t k = 0;
      while (k < count) {
         if (cov[k >> 6] & (UINT64_C(1) << (k & 63u))) {
            k++;
            continue;
         }
         const uint32_t u_start = k;
         while (k < count && !(cov[k >> 6] & (UINT64_C(1) << (k & 63u))))
            k++;
         const uint32_t u_cnt = k - u_start;
         const uint8_t *src = bytes != NULL ? bytes + (size_t)u_start * step : NULL;
         if (is_force)
            rt_island_force_unowned_bytes(m, sig, src, (int)(offset + u_start),
                                          u_cnt);
         else
            deposit_signal(m, sig, src, (int)(offset + u_start), u_cnt);
      }
   }
   free(cov_heap);
   return true;
}

bool rt_island_put_bytes(rt_model_t *m, rt_signal_t *sig,
                         const uint8_t *bytes, uint32_t offset, uint32_t count,
                         bool is_force)
{
   return rt_island_put_bytes_impl(m, sig, bytes, offset, count, is_force, 0);
}

bool rt_island_put_bytes_exact(rt_model_t *m, rt_signal_t *sig,
                               const uint8_t *bytes, uint32_t offset,
                               uint32_t count)
{
   return rt_island_put_bytes_impl(m, sig, bytes, offset, count, false, 1);
}

bool rt_island_put_bytes_silent(rt_model_t *m, rt_signal_t *sig,
                                const uint8_t *bytes, uint32_t offset,
                                uint32_t count)
{
   return rt_island_put_bytes_impl(m, sig, bytes, offset, count, false, 2);
}

bool rt_island_put_bytes_exact_silent_kernel(rt_model_t *m, rt_signal_t *sig,
                                             const uint8_t *bytes,
                                             uint32_t offset, uint32_t count)
{
   return rt_island_put_bytes_impl(m, sig, bytes, offset, count, false, 3);
}

bool rt_island_put_packed(rt_model_t *m, rt_signal_t *sig,
                          uint32_t msb_off, uint32_t count,
                          uint64_t a_val, uint64_t b_val, uint32_t src_flags,
                          bool is_force)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_VHDL_CORE))) {
      if (is_force)
         rt_svcore_vhdl_on_sig_force(m, sig);
      else
         rt_svcore_vhdl_on_sig_write(m, sig);
   }
   if (unlikely(island_wdirect_leave(m, sig)))
      return false;
   if (unlikely(rt_svsim_owns(sig)))
      return rt_svsim_put_packed(m, sig, msb_off, count, a_val, b_val,
                                 src_flags, is_force);
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL || count == 0)
      return false;
   if (is_force)
      island_mem_unrelease(mgr, sig);

   island_spec_put_sig(mgr, sig, is_force);
   island_wb_cur = WB_VPI_PUT;
   island_break_aliases(m, mgr, sig);
   island_clk_copy_break(mgr, sig);
   rt_island_sig_t *owners = hash_get(mgr->sig_map, sig);
   if (owners == NULL)
      return false;

   const uint64_t *src_a = (src_flags & PACK_SRC_SCALAR)
      ? &a_val : (const uint64_t *)(uintptr_t)a_val;
   const uint64_t *src_b = (src_flags & PACK_SRC_VEC2) ? NULL
      : ((src_flags & PACK_SRC_SCALAR)
         ? &b_val : (const uint64_t *)(uintptr_t)b_val);

   bool any_hit = false;
   bool full_cover = false;
   for (rt_island_sig_t *s = owners; s != NULL; s = s->next_owner) {
      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_end = s_start + s->width * s->nelems;
      const uint32_t r_start = MAX(msb_off, s_start);
      const uint32_t r_end = MIN(msb_off + count, s_end);
      if (r_start >= r_end)
         continue;

      any_hit = true;
      if (r_start == msb_off && r_end == msb_off + count)
         full_cover = true;

      s->flags &= ~RT_ISIG_LAST_OUT_VALID;
      if (s->flags & RT_ISIG_DIRECT_LINK)
         island_break_direct_link(m, s);
      if (s->flags & RT_ISIG_PRUNED)
         island_unprune_sig(mgr, s);

      uint64_t before[8], *before_p = NULL;
      if (s->nelems == 1 && !(s->flags & RT_ISIG_STD_LOGIC9)
          && s->nwords <= 4) {
         memcpy(before, s->isl->state + s->a_off, s->nwords * 8);
         if (!(s->flags & RT_ISIG_TWO_STATE))
            memcpy(before + s->nwords, s->isl->state + s->b_off,
                   s->nwords * 8);
         before_p = before;
      }
      if (is_force && island_comb_var(s))
         island_hold_cdrop(s->isl, s, r_start - s_start, r_end - r_start);
      island_hold_save_t hsv;
      const bool hold = island_hold_save(s->isl, s, &hsv, is_force);

      // For exact alignment with r_start == msb_off:
      const uint32_t skip = r_start - msb_off;
      if (skip == 0) {
         island_write_bits_slice(s->isl, s, r_start - s_start, r_end - r_start,
                                 NULL, src_a, src_b, true, count, is_force);
      }
      else {
         uint8_t stack_b[64];
         uint8_t *heap_b = NULL;
         const uint32_t sub_cnt = r_end - r_start;
         uint8_t *buf = sub_cnt <= sizeof(stack_b)
            ? stack_b : (heap_b = xmalloc(sub_cnt));
         for (uint32_t k = 0; k < sub_cnt; k++) {
            const uint32_t src_bit = count - 1u - (skip + k);
            const uint64_t a = (src_a[src_bit / 64u] >> (src_bit & 63u)) & 1u;
            const uint64_t b = src_b != NULL
               ? ((src_b[src_bit / 64u] >> (src_bit & 63u)) & 1u) : 0;
            buf[k] = (uint8_t)(a | (b << 1));
         }
         island_write_bits_slice(s->isl, s, r_start - s_start, sub_cnt,
                                 buf, NULL, NULL, false, 0, is_force);
         free(heap_b);
      }
      if (hold && is_force)
         island_hold_force(s->isl, s, r_start - s_start, r_end - r_start,
                           &hsv);
      else if (hold)
         island_hold_take(s->isl, s, r_start - s_start, r_end - r_start,
                          &hsv);
      island_note_put(s->isl, s, before_p);
      const bool prev_put = mgr->in_ext_put;
      mgr->in_ext_put = true;
      island_sync_out_slice(m, s->isl, s, r_start - s_start, r_end - r_start);
      mgr->in_ext_put = prev_put;

      if (is_force || !(s->flags & RT_ISIG_COMB_WRITTEN)) {
         if ((s->flags & RT_ISIG_COMB_READ)
             && s->isl->eval_handle != JIT_HANDLE_INVALID) {
            island_mark_dirty(s->isl);
            rt_island_request_delta(m);
         }
      }
   }

   if (!any_hit)
      return false;
   if (full_cover)
      return true;

   uint64_t cov_stack[16];
   uint64_t *cov = NULL, *cov_heap = NULL;
   if (!island_build_cov_mask(owners, msb_off, count, cov_stack,
                              ARRAY_LEN(cov_stack), &cov, &cov_heap)) {
      const uint32_t vec_flags = src_flags & ~PACK_SRC_SCALAR;
      uint32_t k = 0;
      while (k < count) {
         if (cov[k >> 6] & (UINT64_C(1) << (k & 63u))) {
            k++;
            continue;
         }
         const uint32_t u_start = k;
         while (k < count && !(cov[k >> 6] & (UINT64_C(1) << (k & 63u))))
            k++;
         const uint32_t sub_cnt = k - u_start;
         const uint32_t nw = (sub_cnt + 63u) / 64u;
         uint64_t sa[4], sb[4];
         uint64_t *heap = NULL;
         uint64_t *wa = sa, *wb = sb;
         if (nw > ARRAY_LEN(sa)) {
            heap = xcalloc_array(nw * 2u, sizeof(uint64_t));
            wa = heap;
            wb = heap + nw;
         }
         else {
            memset(sa, 0, (size_t)nw * sizeof(uint64_t));
            memset(sb, 0, (size_t)nw * sizeof(uint64_t));
         }
         for (uint32_t j = 0; j < sub_cnt; j++) {
            const uint32_t src_bit = count - 1u - (u_start + j);
            const uint32_t dst_bit = sub_cnt - 1u - j;
            if ((src_a[src_bit / 64u] >> (src_bit & 63u)) & 1u)
               wa[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
            if (src_b != NULL
                && ((src_b[src_bit / 64u] >> (src_bit & 63u)) & 1u))
               wb[dst_bit / 64u] |= UINT64_C(1) << (dst_bit & 63u);
         }
         if (is_force)
            rt_island_force_unowned_packed(m, sig, msb_off + u_start, sub_cnt,
                                           (uint64_t)(uintptr_t)wa,
                                           (uint64_t)(uintptr_t)wb, vec_flags);
         else
            rt_island_deposit_unowned_packed(m, sig, msb_off + u_start, sub_cnt,
                                             (uint64_t)(uintptr_t)wa,
                                             (uint64_t)(uintptr_t)wb,
                                             vec_flags);
         free(heap);
      }
   }
   free(cov_heap);
   return true;
}

// Release a forced slice of an island signal.  IMMEDIATE is true for
// SystemVerilog procedural and VPI releases (IEEE 1800-2017 10.6.2), where
// a released net immediately takes the value of its drivers.  It is false
// for VHDL procedural releases (IEEE 1076), which take effect in the next
// delta cycle.
bool rt_island_release_slice(rt_model_t *m, rt_signal_t *sig,
                             uint32_t offset, uint32_t count, bool immediate)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_VHDL_CORE)))
      rt_svcore_vhdl_on_sig_force(m, sig);
   if (unlikely(island_wdirect_leave(m, sig)))
      return false;
   if (unlikely(rt_svsim_owns(sig))) {
      if (!rt_svsim_vpi_release_slice(m, sig, offset, count))
         return false;
      else if (immediate)
         rt_svsim_release_now(m, sig);   // Its writer runs at once
      return true;
   }
   rt_island_mgr_t *mgr = rt_island_model_mgr(m);
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL || count == 0)
      return false;
   island_mem_unrelease(mgr, sig);

   island_spec_pin_sig(mgr, sig, RT_ISLAND_DEOPT_PUT);
   island_wb_cur = WB_VPI_PUT;
   island_break_aliases(m, mgr, sig);
   island_clk_copy_break(mgr, sig);
   rt_island_sig_t *owners = hash_get(mgr->sig_map, sig);
   if (owners == NULL)
      return false;

   bool any_hit = false;
   bool full_cover = false;
   for (rt_island_sig_t *s = owners; s != NULL; s = s->next_owner) {
      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_end = s_start + s->width * s->nelems;
      const uint32_t r_start = MAX(offset, s_start);
      const uint32_t r_end = MIN(offset + count, s_end);
      if (r_start >= r_end)
         continue;

      any_hit = true;
      if (r_start == offset && r_end == offset + count)
         full_cover = true;

      s->flags &= ~RT_ISIG_LAST_OUT_VALID;
      rt_island_t *isl = s->isl;
      if (!isl->has_forces)
         continue;

      int fidx = -1;
      for (uint32_t i = 0; i < isl->n_forces; i++) {
         if (isl->forces[i].sig_idx == s->sig_idx) {
            fidx = (int)i;
            break;
         }
      }
      if (fidx < 0)
         continue;

      rt_island_force_t *f = &(isl->forces[fidx]);
      island_snapshot_shadows(isl);
      island_act_invalidate(isl);
      // VHDL signals restore their underlying driving value upon release
      // (IEEE 1076), whereas SV variables retain the forced value until the
      // next procedural assignment (IEEE 1800-2017 10.6.2).
      const bool restore_saved = !(s->flags & RT_ISIG_COMB_WRITTEN)
         && !!(s->flags & RT_ISIG_VHDL);
      uint8_t *saved = NULL;
      if (restore_saved && island_defer_vhdl_put(m, s)
          && !(s->flags & RT_ISIG_DIRECT_LINK))
         saved = island_save_sig_state(isl, s);
      bool released_any = false;
      if (s->flags & RT_ISIG_STD_LOGIC9) {
         const size_t elem_sz = s->elem_size;
         uint8_t *dst = isl->state + s->a_off;
         uint8_t *ndst = (isl->next_state != NULL
                          && !(s->flags & RT_ISIG_SPARSE_RAM))
            ? isl->next_state + s->a_off : NULL;
         const uint8_t *sa = (const uint8_t *)f->saved_a;
         for (uint32_t k = r_start - s_start; k < r_end - s_start; k++) {
            const uint64_t mbit = UINT64_C(1) << (k & 63u);
            if (f->mask[k >> 6] & mbit) {
               released_any = true;
               if (restore_saved) {
                  memcpy(dst + (size_t)k * elem_sz, sa + (size_t)k * elem_sz,
                         elem_sz);
                  if (ndst != NULL)
                     memcpy(ndst + (size_t)k * elem_sz,
                            sa + (size_t)k * elem_sz, elem_sz);
               }
               f->mask[k >> 6] &= ~mbit;
            }
         }
         const uint32_t mask_words = (s->width * s->nelems + 63u) / 64u;
         bool any = false;
         for (uint32_t w = 0; w < mask_words && !any; w++)
            any = (f->mask[w] != 0);
         if (!any) {
            free(f->mask);
            if ((uint32_t)fidx + 1u < isl->n_forces)
               isl->forces[fidx] = isl->forces[isl->n_forces - 1u];
            isl->n_forces--;
            island_sync_has_forces(isl);
         }
      }
      else {
         const bool two_state = !!(s->flags & RT_ISIG_TWO_STATE);
         uint64_t *ap = (uint64_t *)(isl->state + s->a_off);
         uint64_t *bp = two_state ? NULL : (uint64_t *)(isl->state + s->b_off);
         uint64_t *nap = isl->next_state != NULL
            ? (uint64_t *)(isl->next_state + s->a_off) : NULL;
         uint64_t *nbp = (nap != NULL && !two_state)
            ? (uint64_t *)(isl->next_state + s->b_off) : NULL;
         for (uint32_t k = r_start - s_start; k < r_end - s_start; k++) {
            const uint32_t e = k / s->width;
            const uint32_t lsb = s->width - 1u - (k % s->width);
            const uint32_t widx = e * s->nwords + (lsb / 64u);
            const uint64_t bit = UINT64_C(1) << (lsb & 63u);
            if (f->mask[widx] & bit) {
               released_any = true;
               if (restore_saved) {
                  ap[widx] = (ap[widx] & ~bit) | (f->saved_a[widx] & bit);
                  if (bp != NULL)
                     bp[widx] = (bp[widx] & ~bit) | (f->saved_b[widx] & bit);
                  if (nap != NULL)
                     nap[widx] = (nap[widx] & ~bit) | (f->saved_a[widx] & bit);
                  if (nbp != NULL)
                     nbp[widx] = (nbp[widx] & ~bit) | (f->saved_b[widx] & bit);
               }
               f->mask[widx] &= ~bit;
            }
         }

         const uint32_t total_words = s->nwords * s->nelems;
         bool any = false;
         for (uint32_t w = 0; w < total_words && !any; w++)
            any = (f->mask[w] != 0);

         if (!any) {
            free(f->mask);
            if ((uint32_t)fidx + 1u < isl->n_forces)
               isl->forces[fidx] = isl->forces[isl->n_forces - 1u];
            isl->n_forces--;
            island_sync_has_forces(isl);
         }
      }

      if (!released_any) {
         free(saved);
         continue;
      }

      if (immediate && island_hold_release(isl, s, r_start - s_start,
                                           r_end - r_start)) {
         // A net continuous assignments write takes the value they give
         // it now, as in the kernel (release_signal_now), with no
         // evaluation: what reads it sees the value from the next one
         free(saved);
         island_flush_out_slice(m, isl, s, r_start - s_start,
                                r_end - r_start);
         if ((s->flags & RT_ISIG_COMB_READ)
             && isl->eval_handle != JIT_HANDLE_INVALID) {
            island_mark_dirty(isl);
            rt_island_request_delta(m);
         }
         continue;
      }

      if ((s->flags & (RT_ISIG_PROC_COMB | RT_ISIG_VHDL)) == RT_ISIG_PROC_COMB) {
         // A variable written by an always_comb block keeps the forced value
         // until the block assigns it again (IEEE 1800-2017 10.6.2), which
         // it does when an input changes (island_hold_keep)
         free(saved);
         if (immediate)
            island_hold_keep(isl, s, r_start - s_start, r_end - r_start);
         continue;
      }
      else if ((s->flags & RT_ISIG_COMB_WRITTEN)
               && isl->eval_handle != JIT_HANDLE_INVALID && !immediate) {
         free(saved);
         island_mark_dirty(isl);
         rt_island_request_delta(m);
      }
      else if ((s->flags & RT_ISIG_COMB_WRITTEN)
          && isl->eval_handle != JIT_HANDLE_INVALID) {
         free(saved);
         island_eval_comb_now(m, isl);
         if (s->flags & RT_ISIG_DIRECT_LINK) {
            for (uint32_t t = 0; t < s->n_direct_targets; t++) {
               rt_island_sig_t *dst_s = s->direct_targets[t];
               if (island_copy_direct_target(s, t)
                   && (dst_s->flags & RT_ISIG_COMB_READ)
                   && dst_s->isl->eval_handle != JIT_HANDLE_INVALID) {
                  island_direct_wake(dst_s->isl,
                                     !!(s->flags & RT_ISIG_DIRECT_PUB));
                  rt_island_request_delta(m);
               }
            }
         }
         else if (!(s->flags & (RT_ISIG_OUT | RT_ISIG_OBSERVED)))
            island_sync_sig_raw(isl, s, true);
      }
      else {
         if (saved != NULL) {
            island_flush_out_slice(m, isl, s, r_start - s_start,
                                   r_end - r_start);
            island_defer_sig_state(isl, s, saved);
            continue;
         }
         island_flush_out_slice(m, isl, s, r_start - s_start,
                                r_end - r_start);
         if (s->flags & RT_ISIG_DIRECT_LINK) {
            for (uint32_t t = 0; t < s->n_direct_targets; t++) {
               rt_island_sig_t *dst_s = s->direct_targets[t];
               if (island_copy_direct_target(s, t)
                   && (dst_s->flags & RT_ISIG_COMB_READ)
                   && dst_s->isl->eval_handle != JIT_HANDLE_INVALID) {
                  island_direct_wake(dst_s->isl,
                                     !!(s->flags & RT_ISIG_DIRECT_PUB));
                  rt_island_request_delta(m);
               }
            }
         }
         if ((s->flags & RT_ISIG_COMB_READ)
             && isl->eval_handle != JIT_HANDLE_INVALID) {
            island_mark_dirty(isl);
            rt_island_request_delta(m);
         }
      }
   }

   if (!any_hit)
      return false;
   if (full_cover)
      return true;

   uint64_t cov_stack[16];
   uint64_t *cov = NULL, *cov_heap = NULL;
   const bool all_covered = island_build_cov_mask(owners, offset, count,
                                                  cov_stack,
                                                  ARRAY_LEN(cov_stack),
                                                  &cov, &cov_heap);
   free(cov_heap);
   return all_covered;
}

bool rt_island_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                 uint32_t offset, uint32_t count)
{
   if (unlikely(rt_svsim_owns(sig)))
      return rt_svsim_vpi_release_slice(m, sig, offset, count);
   return rt_island_release_slice(m, sig, offset, count, true);
}

void rt_island_vpi_release(rt_model_t *m, rt_signal_t *sig)
{
   if (sig == NULL)
      return;
   rt_island_vpi_release_slice(m, sig, 0, signal_width(sig));
}

void rt_island_report_forces(rt_island_mgr_t *mgr, rt_signal_t *sig,
                             uint32_t offset, uint32_t count,
                             void (*fn)(uint32_t, uint32_t, void *),
                             void *arg)
{
   if (mgr == NULL || mgr->sig_map == NULL || sig == NULL || count == 0)
      return;

   for (rt_island_sig_t *s = hash_get(mgr->sig_map, sig);
        s != NULL; s = s->next_owner) {
      rt_island_t *isl = s->isl;
      if (!isl->has_forces)
         continue;

      const rt_island_force_t *f = island_find_force(isl, s->sig_idx);
      if (f == NULL)
         continue;

      const uint32_t s_start = (uint32_t)s->sig_offset;
      const uint32_t s_end = s_start + s->width * s->nelems;
      const uint32_t r_start = MAX(offset, s_start);
      const uint32_t r_end = MIN(offset + count, s_end);
      if (r_start >= r_end)
         continue;

      uint32_t run_start = 0, run_len = 0;
      for (uint32_t pos = r_start; pos < r_end; pos++) {
         const uint32_t k = pos - s_start;
         bool masked;
         if (s->flags & RT_ISIG_STD_LOGIC9)
            masked = !!(f->mask[k >> 6] & (UINT64_C(1) << (k & 63u)));
         else {
            const uint32_t e = k / s->width;
            const uint32_t lsb = s->width - 1u - (k % s->width);
            const uint32_t widx = e * s->nwords + (lsb / 64u);
            const uint64_t bit = UINT64_C(1) << (lsb & 63u);
            masked = !!(f->mask[widx] & bit);
         }

         if (masked) {
            if (run_len == 0)
               run_start = pos - offset;
            run_len++;
         }
         else if (run_len > 0) {
            (*fn)(run_start, run_len, arg);
            run_len = 0;
         }
      }
      if (run_len > 0)
         (*fn)(run_start, run_len, arg);
   }
}

static void island_is_forced_cb(uint32_t start, uint32_t len, void *arg)
{
   (void)start;
   if (len > 0)
      *(bool *)arg = true;
}

bool rt_island_is_forced(rt_island_mgr_t *mgr, rt_signal_t *sig,
                         uint32_t offset, uint32_t count)
{
   bool forced = false;
   rt_island_report_forces(mgr, sig, offset, count, island_is_forced_cb,
                           &forced);
   return forced;
}

static void psl_verify_touch(rt_island_mgr_t *mgr, rt_island_psl_t *psl)
{
   unsigned deltas = 0;
   const uint64_t now = (uint64_t)model_now(mgr->model, &deltas);
   const int iter = (int)deltas;
   if (psl->verify_time != now || psl->verify_iter != iter) {
      psl->verify_time = now;
      psl->verify_iter = iter;
      psl->verify_e_seen = false;
      psl->verify_k_seen = false;
      psl->verify_k_aborted = false;
      psl->verify_e_fails = 0;
      psl->verify_k_fails = 0;
      psl->verify_e_covers = 0;
      psl->verify_k_covers = 0;
      if (!psl->verify_in_active) {
         psl->verify_in_active = true;
         APUSH(mgr->psl_verify_active, psl);
      }
   }
}

static bool psl_is_never_node(psl_node_t p)
{
   while (p != NULL) {
      switch (psl_kind(p)) {
      case P_NEVER:
         return true;
      case P_ASSERT:
      case P_ASSUME:
      case P_COVER:
      case P_CLOCKED:
         p = psl_value(p);
         break;
      default:
         return false;
      }
   }
   return false;
}

void rt_island_set_psl(void *handle, uint32_t n_psls, uint32_t hdr_off,
                       uint32_t hdr_bytes, uint32_t ptr_off,
                       uint32_t strong_off, uint32_t strong_nwords,
                       jit_handle_t init_handle)
{
   rt_island_t *isl = handle;
   isl->n_psls = n_psls;
   isl->psl_hdr_off = hdr_off;
   isl->psl_hdr_bytes = hdr_bytes;
   isl->psl_ptr_off = ptr_off;
   isl->psl_strong_off = strong_off;
   isl->psl_strong_nwords = strong_nwords;
   isl->psl_init_handle = init_handle;
   isl->n_psl_strong = 0;
   if (n_psls > 0)
      isl->psls = xcalloc_array(n_psls, sizeof(rt_island_psl_t));
}

void rt_island_add_psl(void *handle, uint32_t psl_idx, uint32_t dom_idx,
                       uint32_t mask_off, uint64_t init_mask,
                       uint64_t strong_mask, uint32_t nstates,
                       tree_t stmt, ident_t sym_name)
{
   rt_island_t *isl = handle;
   assert(psl_idx < isl->n_psls);

   psl_node_t src = tree_psl(stmt);
   const psl_kind_t pk = psl_kind(src);

   rt_island_psl_t *psl = &(isl->psls[psl_idx]);
   psl->dom_idx     = dom_idx;
   psl->mask_off    = mask_off;
   psl->init_mask   = init_mask;
   psl->strong_mask = strong_mask;
   psl->nstates     = nstates;
   psl->src         = src;
   psl->label       = tree_ident(stmt);
   psl->sym_name    = sym_name;
   psl->is_assume   = (pk == P_ASSUME);
   psl->is_cover    = (pk == P_COVER);
   psl->is_never    = psl_is_never_node(src);
   psl->verify_time = UINT64_MAX;
   psl->verify_iter = -2;

   if (strong_mask != 0)
      isl->n_psl_strong++;

   if (psl_has_message(src)) {
      tree_t m = psl_message(src);
      if (tree_kind(m) == T_STRING) {
         const int len = tree_chars(m);
         char *buf = xmalloc(len + 1);
         for (int i = 0; i < len; i++)
            buf[i] = (char)tree_pos(tree_ref(tree_char(m, i)));
         buf[len] = '\0';
         psl->msg = buf;
         psl->msg_len = (uint32_t)len;
      }
   }
   else if (pk == P_ASSUME) {
      static const char text[] = "PSL assumption failed";
      psl->msg = xstrdup(text);
      psl->msg_len = sizeof(text) - 1;
   }

   if (sym_name != NULL) {
      if (isl->mgr->psl_verify_map == NULL)
         isl->mgr->psl_verify_map = hash_new(64);
      hash_put(isl->mgr->psl_verify_map, sym_name, psl);
   }
}

void rt_island_set_psl_cov(void *handle, uint32_t psl_idx,
                           ident_t qual_name, uint32_t tag)
{
   rt_island_t *isl = handle;
   assert(psl_idx < isl->n_psls);
   rt_island_psl_t *psl = &(isl->psls[psl_idx]);
   psl->cov_qual_name = qual_name;
   psl->cov_tag = tag;
   if (qual_name != NULL && isl->model != NULL) {
      cover_data_t *cover = get_coverage(isl->model);
      if (cover != NULL)
         psl->cov_counters = cover_get_counters(cover, qual_name);
   }
}

void rt_island_psl_fail(void *isl_ptr, uint32_t psl_idx, object_t *where,
                        const uint8_t *msg, int32_t msg_len)
{
   rt_island_t *isl = isl_ptr;
   assert(isl != NULL && psl_idx < isl->n_psls);
   rt_island_psl_t *psl = &(isl->psls[psl_idx]);

   if (unlikely(isl->mgr->checker_verify)) {
      psl_verify_touch(isl->mgr, psl);
      psl->verify_e_fails++;
      return;
   }

   if (!psl->is_cover && psl->cov_qual_name != NULL) {
      if (psl->cov_counters == NULL && isl->model != NULL) {
         cover_data_t *cover = get_coverage(isl->model);
         if (cover != NULL)
            psl->cov_counters = cover_get_counters(cover, psl->cov_qual_name);
      }
      if (psl->cov_counters != NULL
          && psl->cov_counters[psl->cov_tag + 3] < INT32_MAX)
         psl->cov_counters[psl->cov_tag + 3]++;
   }

   const uint8_t *use_msg = msg != NULL ? msg : (const uint8_t *)psl->msg;
   const int32_t use_len = msg != NULL ? msg_len : (int32_t)psl->msg_len;
   rt_model_psl_diag_fail(isl->model, isl->root_scope, use_msg, use_len,
                          where ?: psl_to_object(psl->src), psl->label);

   if (standard() >= STD_19) {
      psl->failed = true;
      rt_model_psl_set_signal(isl->model, isl->root_scope, psl->label,
                              &psl->sig_searched, &psl->sig, true);
   }
}

void rt_island_psl_cover(void *isl_ptr, uint32_t psl_idx,
                         const uint8_t *msg, int32_t msg_len)
{
   rt_island_t *isl = isl_ptr;
   assert(isl != NULL && psl_idx < isl->n_psls);
   rt_island_psl_t *psl = &(isl->psls[psl_idx]);

   if (unlikely(isl->mgr->checker_verify)) {
      psl_verify_touch(isl->mgr, psl);
      psl->verify_e_covers++;
      return;
   }

   if (standard() >= STD_19) {
      psl->covered = true;
      rt_model_psl_set_signal(isl->model, isl->root_scope, psl->label,
                              &psl->sig_searched, &psl->sig, true);
   }

   const uint8_t *use_msg = msg != NULL ? msg : (const uint8_t *)psl->msg;
   const int32_t use_len = msg != NULL ? msg_len : (int32_t)psl->msg_len;
   if (use_msg != NULL)
      rt_model_psl_diag_report(isl->model, isl->root_scope, use_msg, use_len,
                               psl_to_object(psl->src));

   cover_data_t *cover = get_coverage(isl->model);
   if (cover != NULL && psl->cov_qual_name != NULL) {
      if (psl->cov_counters == NULL)
         psl->cov_counters = cover_get_counters(cover, psl->cov_qual_name);
      if (psl->cov_counters != NULL && psl->cov_counters[psl->cov_tag] < INT32_MAX)
         psl->cov_counters[psl->cov_tag]++;
   }
}

void rt_island_psl_pass(void *isl_ptr, uint32_t psl_idx)
{
   rt_island_t *isl = isl_ptr;
   assert(isl != NULL && psl_idx < isl->n_psls);
   if (unlikely(isl->mgr->checker_verify))
      return;
   isl->psls[psl_idx].covered = true;
}

bool rt_island_has_psl_strong(const rt_island_mgr_t *mgr)
{
   if (mgr == NULL)
      return false;
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      if (mgr->islands.items[i]->n_psl_strong > 0)
         return true;
   }
   return false;
}

typedef struct {
   rt_model_t *m;
   rt_island_t *isl;
   rt_island_psl_t *psl;
} psl_liveness_ctx_t;

static void psl_liveness_tramp(void *arg)
{
   psl_liveness_ctx_t *c = arg;
   rt_island_psl_t *psl = c->psl;
   if (!psl->is_cover && psl->cov_qual_name != NULL) {
      if (psl->cov_counters == NULL && c->m != NULL) {
         cover_data_t *cover = get_coverage(c->m);
         if (cover != NULL)
            psl->cov_counters = cover_get_counters(cover, psl->cov_qual_name);
      }
      if (psl->cov_counters != NULL
          && psl->cov_counters[psl->cov_tag + 3] < INT32_MAX)
         psl->cov_counters[psl->cov_tag + 3]++;
   }
   rt_model_psl_diag_fail(c->m, c->isl->root_scope,
                          (const uint8_t *)psl->msg,
                          (int32_t)psl->msg_len,
                          psl_to_object(psl->src), NULL);
   if (standard() >= STD_19) {
      psl->failed = true;
      rt_model_psl_set_signal(c->m, c->isl->root_scope, psl->label,
                              &psl->sig_searched, &psl->sig, true);
   }
}

void rt_island_check_psl_liveness(rt_model_t *m, rt_island_mgr_t *mgr)
{
   if (mgr == NULL || mgr->checker_verify)
      return;

   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      if (isl->n_psl_strong == 0 || isl->psl_strong_nwords == 0)
         continue;
      for (uint32_t k = 0; k < isl->n_psls; k++) {
         rt_island_psl_t *psl = &(isl->psls[k]);
         if (psl->strong_mask == 0)
            continue;
         uint64_t w = 0;
         memcpy(&w, isl->state + isl->psl_strong_off + (k >> 6) * 8u,
                sizeof(uint64_t));
         if (w & (UINT64_C(1) << (k & 63u))) {
            psl_liveness_ctx_t ctx = { .m = m, .isl = isl, .psl = psl };
            jit_run_guarded(rt_island_model_jit(m), psl_liveness_tramp, &ctx);
         }
      }
   }
}

void rt_island_psl_scan_status(rt_model_t *m, rt_island_mgr_t *mgr,
                               bool *has_cover, bool *has_assert,
                               bool *all_covered, bool *all_asserts_covered,
                               bool *any_failed, bool clear)
{
   if (mgr == NULL || mgr->checker_verify)
      return;

   const bool cover_assert = model_psl_get_cover_assert(m);
   for (unsigned i = 0; i < mgr->islands.count; i++) {
      rt_island_t *isl = mgr->islands.items[i];
      for (uint32_t k = 0; k < isl->n_psls; k++) {
         rt_island_psl_t *psl = &(isl->psls[k]);
         if (clear) {
            psl->covered = psl->failed = false;
            rt_model_psl_set_signal(m, isl->root_scope, psl->label,
                                    &psl->sig_searched, &psl->sig, false);
            continue;
         }
         switch (psl_kind(psl->src)) {
         case P_COVER:
            *has_cover = true;
            *all_covered &= psl->covered;
            break;
         case P_ASSERT:
            *has_assert = true;
            *all_asserts_covered &= psl->covered;
            *any_failed |= psl->failed;
            if (cover_assert) {
               *has_cover = true;
               *all_covered &= psl->covered;
            }
            break;
         default:
            *any_failed |= psl->failed;
            break;
         }
      }
   }
}

static void island_dom_verify_psl_engine(rt_island_t *isl,
                                         rt_island_domain_t *dom)
{
   rt_island_mgr_t *mgr = isl->mgr;
   const uint32_t did = dom->dom_idx;
   for (uint32_t k = 0; k < isl->n_psls; k++) {
      rt_island_psl_t *psl = &(isl->psls[k]);
      if (psl->dom_idx != did)
         continue;
      psl_verify_touch(mgr, psl);
      uint64_t e_mask = 0;
      memcpy(&e_mask, isl->state + psl->mask_off, sizeof(uint64_t));
      bool e_strong = false;
      if (psl->strong_mask != 0) {
         uint64_t w = 0;
         memcpy(&w, isl->state + isl->psl_strong_off + (k >> 6) * 8u,
                sizeof(uint64_t));
         e_strong = !!(w & (UINT64_C(1) << (k & 63u)));
      }
      psl->verify_e_seen = true;
      psl->verify_e_mask = e_mask;
      psl->verify_e_strong = e_strong;
   }
}

uint32_t rt_island_verify_psl_cov_count(rt_island_mgr_t *mgr, ident_t sym_name)
{
   if (mgr == NULL || mgr->psl_verify_map == NULL || sym_name == NULL)
      return 0;
   rt_island_psl_t *psl = hash_get(mgr->psl_verify_map, sym_name);
   if (psl == NULL || !psl->is_cover || psl->cov_qual_name == NULL)
      return 0;
   cover_data_t *cover = get_coverage(mgr->model);
   if (cover == NULL)
      return 0;
   if (psl->cov_counters == NULL)
      psl->cov_counters = cover_get_counters(cover, psl->cov_qual_name);
   return psl->cov_counters != NULL ? (uint32_t)psl->cov_counters[psl->cov_tag] : 0;
}

void rt_island_verify_psl_kernel(rt_model_t *m, rt_island_mgr_t *mgr,
                                 ident_t sym_name, uint64_t k_mask,
                                 bool k_strong, uint32_t k_fails,
                                 uint32_t k_covers, bool k_aborted)
{
   (void)m;
   if (mgr == NULL || mgr->psl_verify_map == NULL || sym_name == NULL)
      return;
   rt_island_psl_t *psl = hash_get(mgr->psl_verify_map, sym_name);
   if (psl == NULL)
      return;
   psl_verify_touch(mgr, psl);
   const uint64_t state_bits = (psl->nstates >= 64)
      ? ~UINT64_C(0) : ((UINT64_C(1) << psl->nstates) - 1u);
   psl->verify_k_seen = true;
   psl->verify_k_mask = k_mask & state_bits;
   psl->verify_k_strong = k_strong;
   psl->verify_k_fails = k_fails;
   psl->verify_k_covers = k_covers;
   psl->verify_k_aborted = k_aborted;
}

void rt_island_verify_psl_step_end(rt_island_mgr_t *mgr, bool force_stop)
{
   if (mgr == NULL || mgr->psl_verify_active.count == 0)
      return;

   const bool assert_en = get_vhdl_assert_enable(SEVERITY_ERROR);
   const bool check_cov = (get_coverage(mgr->model) != NULL);

   for (unsigned i = 0; i < mgr->psl_verify_active.count; i++) {
      rt_island_psl_t *psl = mgr->psl_verify_active.items[i];
      const char *name = psl->sym_name ? istr(psl->sym_name) : "<psl>";
      if (psl->verify_e_seen && psl->verify_k_seen) {
         if (assert_en) {
            const bool fail_ok = psl->verify_k_aborted
               ? (psl->verify_e_fails >= 1)
               : (psl->verify_e_fails == psl->verify_k_fails);
            if (!fail_ok)
               fatal("NVC_CHECKER_VERIFY: VHDL PSL fail count mismatch on %s "
                     "at %" PRIu64 " fs+%d: engine=%u kernel=%u (aborted=%d)",
                     name, psl->verify_time, psl->verify_iter,
                     psl->verify_e_fails, psl->verify_k_fails,
                     (int)psl->verify_k_aborted);
         }
         if (psl->is_cover && check_cov && psl->cov_qual_name != NULL
             && psl->verify_e_covers != psl->verify_k_covers) {
            fatal("NVC_CHECKER_VERIFY: VHDL PSL cover hit mismatch on %s "
                  "at %" PRIu64 " fs+%d: engine=%u kernel=%u",
                  name, psl->verify_time, psl->verify_iter,
                  psl->verify_e_covers, psl->verify_k_covers);
         }
         if (!(psl->verify_k_aborted && psl->is_never)) {
            if (psl->verify_e_mask != psl->verify_k_mask
                || psl->verify_e_strong != psl->verify_k_strong) {
               fatal("NVC_CHECKER_VERIFY: VHDL PSL state mismatch on %s "
                     "at %" PRIu64 " fs+%d: engine=(mask=0x%" PRIx64
                     ", strong=%d) kernel=(mask=0x%" PRIx64 ", strong=%d)",
                     name, psl->verify_time, psl->verify_iter,
                     psl->verify_e_mask, (int)psl->verify_e_strong,
                     psl->verify_k_mask, (int)psl->verify_k_strong);
            }
         }
      }
      else if (psl->verify_k_seen && !psl->verify_e_seen && !force_stop) {
         fatal("NVC_CHECKER_VERIFY: VHDL PSL island missed tick on %s "
               "at %" PRIu64 " fs+%d: kernel=(mask=0x%" PRIx64 ", strong=%d)",
               name, psl->verify_time, psl->verify_iter,
               psl->verify_k_mask, (int)psl->verify_k_strong);
      }
      else if (psl->verify_e_seen && !psl->verify_k_seen && !force_stop) {
         fatal("NVC_CHECKER_VERIFY: VHDL PSL island spurious tick on %s "
               "at %" PRIu64 " fs+%d: engine=(mask=0x%" PRIx64 ", strong=%d)",
               name, psl->verify_time, psl->verify_iter,
               psl->verify_e_mask, (int)psl->verify_e_strong);
      }

      psl->verify_e_seen = false;
      psl->verify_k_seen = false;
      psl->verify_in_active = false;
      psl->verify_k_aborted = false;
      psl->verify_e_fails = 0;
      psl->verify_k_fails = 0;
      psl->verify_e_covers = 0;
      psl->verify_k_covers = 0;
   }
   ATRIM(mgr->psl_verify_active, 0);
}
