//
//  Copyright (C) 2011-2026  Nick Gasson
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
#include "access.h"
#include "array.h"
#include "common.h"
#include "cov/cov-api.h"
#include "debug.h"
#include "hash.h"
#include "jit/jit-dpi.h"
#include "jit/jit-exits.h"
#include "jit/jit.h"
#include "lib.h"
#include "mir/mir-leaf.h"
#include "mir/mir-unit.h"
#include "mir/mir-persist.h"
#include "option.h"
#include "protect.h"
#include "object.h"
#include "printf.h"
#include "psl/psl-node.h"
#include "rt/assert.h"
#include "rt/copy.h"
#include "rt/defs.h"
#include "rt/heap.h"
#include "rt/island.h"
#include "rt/model.h"
#include "rt/crv.h"
#include "rt/mtprof.h"
#include "rt/pathstage.h"
#include "sdf/sdf-annot.h"
#include "rt/tcheckstage.h"
#include "rt/wave.h"
#include "rt/random.h"
#include "rt/rorder.h"
#include "rt/sparse.h"
#include "rt/structs.h"
#include "rt/sva.h"
#include "svcore/core-rt.h"
#include "svsim/svsim.h"
#include "vhdl/vhdl-core-lower.h"
#include "svsim/svsim-rt.h"
#include "thread.h"
#include "tree.h"
#include "type.h"
#include "vcode.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef struct _rt_callback rt_callback_t;
typedef struct _rt_path_stage rt_path_stage_t;
typedef struct _rt_tcheck_stage rt_tcheck_stage_t;
typedef struct _rt_tcheck_hub rt_tcheck_hub_t;
typedef struct _rt_s0_stats rt_s0_stats_t;

static void path_stage_reset_all(rt_model_t *m, bool late);
static void path_stage_sync_post_svsim_reset(rt_model_t *m);
static void path_stage_free_all(rt_model_t *m);
static void tcheck_stage_free_all(rt_model_t *m);
static bool tcheck_watch_edge_match(rt_model_t *m, rt_watch_t *w);
static bool tcheck_watch_edge_hit(rt_model_t *m, rt_watch_t *w);
static rt_s0_stats_t *s0_stats_new(void) __attribute__((noinline, cold));
static void s0_stats_count_proc(rt_s0_stats_t *s0, const rt_proc_t *proc)
   __attribute__((noinline, cold));
static void s0_stats_record_cb(rt_s0_stats_t *s0, bool is_net, bool nochg)
   __attribute__((noinline, cold));
static void s0_stats_record_drive(rt_model_t *m, rt_path_stage_t *st,
                                  rt_nexus_t *n, uint8_t byte,
                                  int64_t after, int64_t reject)
   __attribute__((noinline, cold));
static void s0_stats_report_and_free(rt_model_t *m)
   __attribute__((noinline, cold));

static bool     proc_run_hook = false;
static unsigned s0_stats_active = 0;

struct _rt_sampler {
   rt_sampler_t *next;
   rt_event_fn_t fn;
   void         *user;
   bool          removed;
};
typedef struct _memblock memblock_t;

typedef struct _rt_callback {
   rt_event_fn_t  fn;
   void          *user;
   rt_callback_t *next;
} rt_callback_t;

typedef enum {
   EVENT_TIMEOUT,
   EVENT_DRIVER,
   EVENT_PROCESS,
   EVENT_PSEUDO,
   EVENT_NONBLOCK,
   EVENT_PACKED_DEPOSIT,
   EVENT_PACKED_NONBLOCK,
} event_kind_t;

#define MEMBLOCK_ALIGN   64
#define MEMBLOCK_PAGE_SZ 0x800000
#define TRIGGER_TAB_MIN 64

#if ASAN_ENABLED
#define MEMBLOCK_REDZONE 16
#else
#define MEMBLOCK_REDZONE 0
#endif

typedef struct _memblock {
   memblock_t *chain;
   size_t      alloc;
   size_t      limit;
   uint8_t     data[];
} memblock_t;

STATIC_ASSERT(sizeof(memblock_t) <= MEMBLOCK_ALIGN);

#define DQ_STACK_MAX 8

typedef enum {
   CYCLE_IDLE = 0,
   CYCLE_PROCS,
   CYCLE_POST_PROCS,
   CYCLE_INACTIVE,
   CYCLE_NBA,
   CYCLE_POST_NBA,
   CYCLE_TCHECK,
   CYCLE_POSTPONED,
   CYCLE_LATEPOST,
   CYCLE_END_STEP,
} cycle_stage_t;

typedef struct _deferq deferq_t;

typedef struct {
   rt_model_t *m;
   deferq_t   *dq;
   int         idx;
   int         spawn_idx;
   unsigned    resched_iters;
} deferq_guard_ctx_t;

typedef struct {
   waveform_t        *free_waveforms;
   tlab_t            *tlab;
   rt_wakeable_t     *active_obj;
   rt_scope_t        *active_scope;
   ident_t            psl_diag_label;
   loc_t              psl_diag_loc;
   deferq_guard_ctx_t dq_stack[DQ_STACK_MAX];
   int                dq_depth;
   bool               jit_guarded;
} __attribute__((aligned(64))) model_thread_t;

typedef void (*defer_fn_t)(rt_model_t *, void *);

typedef struct {
   defer_fn_t  fn;
   void       *arg;
} defer_task_t;

struct _deferq {
   defer_task_t *tasks;
   unsigned      count;
   unsigned      max;
};

typedef struct {
   rt_signal_t *signal;
   uint32_t     offset;
   int32_t      count;
} init_event_t;

typedef A(init_event_t) init_event_list_t;
typedef A(rt_sva_batch_item_t) sva_batch_list_t;

#define DEFER_MAX 4096

typedef struct _rt_mixed_bridge {
   rt_signal_t             *sv_sig;
   rt_signal_t             *vhdl_sig;
   uint8_t                 *sv_sync_val[2];
   uint64_t                 sv_sync_time[2];
   int                      sv_sync_iter[2];
   bool                     sv_sync_valid[2];
   mixed_bridge_kind_t      kind;
   bool                     sv_is_net;
   bool                     sv_is_signed;
   uint8_t                  vhdl_size;
   struct _rt_mixed_bridge *next;
} rt_mixed_bridge_t;

typedef struct _rt_packed_force {
   uint64_t                *mask;
   uint64_t                *abits;
   uint64_t                *bbits;
   struct _rt_packed_force *next;
} rt_packed_force_t;

typedef struct _rt_packed_sched {
   rt_signal_t             *signal;
   uint32_t                 offset;
   uint32_t                 count;
   int64_t                  when;
   uint64_t                *abits;
   uint64_t                *bbits;
   uint64_t                 small_a;
   uint64_t                 small_b;
   bool                     has_b;
   bool                     nonblock;
   struct _rt_packed_sched *next;
} rt_packed_sched_t;

typedef struct {
   rt_signal_t *sig;
   uint64_t     a;
   uint64_t     b;
   uint32_t     flags;
} nb_packed_t;

typedef struct {
   rt_nexus_t    *nexus;
   unsigned char *init;
   unsigned char  buf[32];
} rt_deferred_t;

typedef struct {
   uint32_t esz;    // Size of one element in bytes
   uint64_t fill;   // The initial value of every element
} sig_fill_t;

typedef struct {
   void          *scope_ctx;
   uint32_t       proc_id;
   rt_proc_t     *proc;
   A(rt_proc_t *) extra_procs;
   bool           owned;
   bool           is_dead;
   bool           per_step;
   uint64_t       last_time;
   int            last_iter;
   bool           engine_seen;
   bool           engine_hit;
   bool           kernel_hit;
   bool           in_active;
} rt_engine_proc_t;

typedef struct {
   void    *scope_ctx;
   uint32_t proc_id;
} rt_checker_key_t;

typedef struct {
   A(rt_engine_proc_t) procs;
} rt_engine_scope_t;

typedef struct {
   const sva_t *sva;
   rt_proc_t   *proc;
   uint64_t     last_time;
   bool         kernel_seen;
   uint64_t     k_leaves;
   int          k_disable;
   bool         engine_seen;
   uint64_t     e_leaves;
   uint64_t     e_unk;
   int          e_disable;
   uint8_t      e_armed;
   bool         e_fast_quiet;
   bool         e_post_kernel_dis;
   bool         in_active;
} rt_ccone_verify_t;

typedef struct {
   uint64_t leaves;
   int      disable;
   bool     quiet_skipped;
   bool     quiet_state;
   bool     pre_armed;
   bool     post_armed;
   bool     has_pass;
} rt_sva_tick_rec_t;

typedef struct {
   sva_t               *sva;
   A(rt_sva_tick_rec_t) kernel;
   A(rt_sva_tick_rec_t) engine;
   rt_sva_tick_rec_t    last_kernel;
   bool                 has_last_kernel;
   bool                 disable_in_engine;
   bool                 in_active;
} rt_sva_verify_t;

typedef struct {
   ffi_closure_t *closure;
   int32_t        nlits;
   int32_t        flags;
   bool           valid;
} leaf_res_cache_t;

typedef struct {
   uint32_t  base;
   uint32_t  count;
   int64_t  *data;
} leaf_tcheck_chunk_t;

typedef struct {
   rt_nexus_t *nexus;
   uint32_t    nbytes;
   uint32_t    val_off;
   uint8_t     inline_val[8];
} rt_isl_pub_t;

typedef struct {
   rt_signal_t *sig_a;
   uint32_t     off_a;
   rt_signal_t *sig_b;
   uint32_t     off_b;
   uint32_t     count;
   uint32_t     flags;
   object_t    *where;
} rt_net_alias_t;

typedef struct {
   rt_proc_t   *in_proc;
   rt_proc_t   *out_proc;
   rt_signal_t *vhdl_sig;
   uint32_t     vhdl_off;
   rt_signal_t *vlog_sig;
   uint32_t     vlog_off;
   uint32_t     count;
} rt_conv_pair_t;

typedef struct {
   rt_proc_t **procs;
   uint32_t    count;
} rt_conv_excl_t;

typedef struct _rt_model {
   tree_t             top;
   hash_t            *scopes;
   hash_t            *ctx_scopes;
   rt_scope_t        *root;
   mspace_t          *mspace;
   jit_t             *jit;
   rt_nexus_t        *nexuses;
   rt_nexus_t       **nexus_tail;
   delta_cycle_t      stop_delta;
   int                iteration;
   uint64_t           now;
   uint64_t           trigger_epoch;
   bool               can_create_delta;
   cycle_stage_t      cycle_stage;
   bool               in_reset;
   bool               procs_started;
   rt_quiet_t         quiet;
   bool               force_stop;
   bool               sva_flush;
   bool               finished;
   bool               blocking_update;
   bool               held_put;     // In put_driver_held
   bool               procq_is_current;
   bool               psl_cover_assert;
   bool               has_verilog;
   bool               has_level_trigger;
   uint8_t            wakeup_filter;
   bool               t0_filter_unknown;
   bool               shuffle;
   bool               liveness;
   bool               sv_poll_mem_dirty;
   bool               sv_poll_susp_dirty;
   bool               was_reset;
   bool               preserve_mir;
   bool               leaf_stats_printed;
   bool               mt_sva_enabled;
   bool               svsim_mt_enabled;
   uint32_t           sva_mt_skip;
   unsigned           ndeferred;
   unsigned           nsva_procs;
   unsigned           nfinal_procs;
   unsigned           n_signals;
   rt_proc_t        **sva_procs;
   sva_batch_list_t   sva_batch;
   sva_batch_list_t   sva_batch_tmp;
   hash_t            *ccone_verify_map;
   A(const void *)    ccone_verify_active;
   rt_deferred_t     *deferred;
   rt_island_mgr_t   *islands;
   rt_svsim_mgr_t    *svsim;
   rt_svcore_mgr_t   *svcore;
   rt_sparse_mgr_t   *sparse;
   rt_nexus_t        *wake_nexus;  // Nexus whose event is being notified
   hash_t            *sig_fills;   // Large signals: see model_signal_init_fill
   bool               has_fused;
   heap_t            *eventq_heap;
   ihash_t           *res_memo;
   leaf_res_cache_t  *leaf_res_cache;
   unsigned           leaf_res_cap;
   uint32_t           leaf_scope_hits;
   rt_watch_t        *watches;
   uint32_t           proc_seq;
   deferq_t           procq;
   deferq_t           spawnq;
   deferq_t           next_procq;
   deferq_t           driverq;
   deferq_t           next_driverq;
   deferq_t           tcheckq;
   deferq_t           postponedq;
   deferq_t           observedq;
   deferq_t           reactiveq;
   uint64_t           wait_seq;
   uint32_t           event_seq;
   deferq_t           latepostq;
   deferq_t           triggerq;
   deferq_t           inactiveq;
   deferq_t           next_inactiveq;
   deferq_t           nonblockq;
   deferq_t           reschedq;
   heap_t            *driving_heap;
   heap_t            *effective_heap;
   rt_callback_t     *phase_cbs[END_OF_SIMULATION + 1];
   rt_callback_t     *free_phase_cbs;
   rt_sampler_t      *samplers;
   unsigned           nsamplers;
   rt_mixed_bridge_t *mixed_bridges;
   A(rt_path_stage_t *) path_stages;
   hash_t            *path_stage_uids;
   A(void *)          path_blobs;
   hash_t            *path_blob_map;
   rt_pd_cval_pool_t  pd_cvals;
   const void       **leaf_shape_ptrs;
   uint32_t           leaf_shape_ptrs_cnt;
   uint32_t           leaf_shape_ptrs_cap;
   A(leaf_tcheck_chunk_t) leaf_tcheck_chunks;
   uint32_t           leaf_tcheck_copied;
   unsigned           sampler_depth;
   cover_data_t      *cover;
   nvc_rusage_t       ready_rusage;
   nvc_lock_t         memlock;
   memblock_t        *memblocks;
   model_thread_t    *threads[MAX_THREADS];
   signal_list_t      eventsigs;
   init_event_list_t  init_events;
   A(rt_proc_t *)     comb_late;
   A(rt_proc_t *)     vhdl_skipped_procs;
   bool               process_queue_ran;
   deferq_t          *running_procq;
   rt_trigger_t     **triggertab;
   unsigned           triggertab_size;
   unsigned           ntriggers;
   hash_t            *packed_forces;
   rt_packed_force_t *packed_force_list;
   rt_packed_sched_t *free_packed_sched;
   hash_t            *packed_delayed;
   struct {
      nb_packed_t *items;
      unsigned     count;
      unsigned     max;
   } nb_packed_q;
   hash_t            *taps;         // Signal to rt_tap_t
   hash_t            *engine_procs; // scope_ctx -> rt_engine_scope_t *
   A(rt_checker_key_t) checker_active;
   hash_t            *sva_verify;   // sva_t * -> rt_sva_verify_t *
   A(sva_t *)         sva_verify_active;
   A(rt_net_alias_t)  net_aliases;
   hset_t            *alias_hubs;
   hash_t            *conv_pairs;
   hset_t            *eff_conv_sigs;   // Signals of effective converters
   hash_t            *conv_excl;
   A(rt_conv_pair_t)  conv_pair_list;
   bool               net_aliases_finalized;
   bool               checker_verify;
   rt_s0_stats_t     *s0_stats;
   A(rt_tcheck_stage_t *) tcheck_stages;
   A(rt_tcheck_hub_t *)   tcheck_hubs;
   hash_t            *tcheck_hub_map;
   bool               postponed_delta;
   rt_isl_pub_t      *isl_pub;
   uint32_t           isl_pub_n;
   uint32_t           isl_pub_cap;
   uint8_t           *isl_pub_data;
   uint32_t           isl_pub_data_len;
   uint32_t           isl_pub_data_cap;
} rt_model_t;

#define FMT_VALUES_SZ   128
#define NEXUS_INDEX_MIN 8
#define TRACE_SIGNALS   1
#define WAVEFORM_CHUNK  256
#define PENDING_MIN     4
#define PENDING_INDEX_MIN 16

#define WF_SKIP_COMB    (1 << 0)
#define WF_T0_SUPPRESS  (1 << 1)

static void pending_build_index(rt_pending_t *p);
static void pending_clear(rt_pending_t *p, unsigned slot);
#define MAX_RANK        UINT8_MAX

#define TRACE(...) do {                                 \
      if (unlikely(__trace_on))                         \
         __model_trace(get_model(), __VA_ARGS__);       \
   } while (0)

#define MODEL_ENTRY(m)                                                  \
   rt_model_t *__save __attribute__((unused, cleanup(__model_exit)));   \
   __model_entry(m, &__save);                                           \

static __thread rt_model_t *__model = NULL;
static hash_t *fused_keys = NULL;   // Start order of fused processes

static bool __trace_on = false;

static inline void sync_quiet(rt_model_t *m)
{
   // Copy the state read by the inline test for zero-delay transactions
   // that change nothing in generated code: must be called after every
   // change to the current time, delta cycle, can_create_delta or tracing
   m->quiet.now = m->now;
   m->quiet.iteration = m->iteration;
   m->quiet.enabled = m->can_create_delta && !__trace_on;
}

static tlab_t *model_tlab_acquire(rt_model_t *m)
{
   tlab_t *tlab = tlab_acquire(m->jit);
#if !RT_MULTITHREADED
   // Generated code running in processes with this TLAB may complete
   // zero-delay transactions that change nothing without calling into
   // the kernel (see sched_waveform_quiet)
   tlab->quiet = &(m->quiet);
#endif
   return tlab;
}

static void *source_value(rt_nexus_t *nexus, rt_source_t *src);
static bool has_active_source(const rt_nexus_t *n);
static void free_value(rt_nexus_t *n, rt_value_t v);
static rt_nexus_t *clone_nexus(rt_model_t *m, rt_nexus_t *old, int offset);
static void put_driving(rt_model_t *m, rt_nexus_t *n, const void *value);
static void put_effective(rt_model_t *m, rt_nexus_t *n, const void *value);
static void update_driving(rt_model_t *m, rt_nexus_t *n, bool safe);
static void update_effective(rt_model_t *m, rt_nexus_t *n);
static bool run_trigger(rt_model_t *m, rt_trigger_t *t);
static void wakeup_all(rt_model_t *m, void **pending);
static void reset_scope(rt_model_t *m, rt_scope_t *s);
static void async_run_process(rt_model_t *m, void *arg);
static void reset_process(rt_model_t *m, rt_proc_t *proc);
static void reached_iteration_limit(rt_model_t *m);
typedef struct _sv_task sv_task_t;
static void sv_task_destroy(rt_model_t *m, rt_proc_t *p);
static bool sv_task_hold(rt_proc_t *p);
static bool sv_task_is_suspended(const rt_proc_t *p);
static void sv_task_note_reg(rt_proc_t *p, void **pending);
static void sv_task_drop_reg(rt_proc_t *p, void **pending);
static void sv_task_note_run(rt_proc_t *p);
static void sv_task_note_skipped_poll(rt_proc_t *p);

#define PROC_REGS_MAX 0xffff

static inline void proc_pin(rt_wakeable_t *obj)
{
   // Counts the places other than the scope that hold a pointer to a
   // process so that it is not freed while they do

   if (obj->kind == W_PROC) {
      rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
      if (p->regs != PROC_REGS_MAX)
         p->regs++;
   }
}

static inline void proc_unpin(rt_wakeable_t *obj)
{
   if (obj->kind == W_PROC) {
      rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
      if (p->regs != PROC_REGS_MAX) {
         assert(p->regs > 0);
         p->regs--;
      }
   }
}

static inline void proc_pin_forever(rt_proc_t *p)
{
   p->regs = PROC_REGS_MAX;
}
static void async_update_property(rt_model_t *m, void *arg);
static void async_update_driver(rt_model_t *m, void *arg);
static void async_fast_driver(rt_model_t *m, void *arg);
static void async_fast_all_drivers(rt_model_t *m, void *arg);
static void async_pseudo_source(rt_model_t *m, void *arg);
static rt_packed_sched_t *pop_packed_delayed(rt_model_t *m, rt_signal_t *s,
                                             bool nonblock);
static void async_packed_deposit(rt_model_t *m, void *arg);
static void async_transfer_signal(rt_model_t *m, void *arg);
static void async_run_trigger(rt_model_t *m, void *arg);

static int fmt_time_r(char *buf, size_t len, int64_t t, const char *sep)
{
   static const struct {
      int64_t time;
      const char *unit;
   } units[] = {
      { INT64_C(1), "fs" },
      { INT64_C(1000), "ps" },
      { INT64_C(1000000), "ns" },
      { INT64_C(1000000000), "us" },
      { INT64_C(1000000000000), "ms" },
      { 0, NULL }
   };

   int u = 0;
   while (units[u + 1].unit && (t % units[u + 1].time == 0))
      ++u;

   return checked_sprintf(buf, len, "%"PRIi64"%s%s",
                          t / units[u].time, sep, units[u].unit);
}

__attribute__((format(printf, 2, 3)))
static void __model_trace(rt_model_t *m, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);

   static nvc_lock_t lock = 0;
   {
      SCOPED_LOCK(lock);

      ostream_t *os = nvc_stderr();
      if (m->iteration < 0)
         ostream_puts(os, "TRACE (init): ");
      else {
         char buf[64];
         fmt_time_r(buf, sizeof(buf), m->now, "");
         nvc_fprintf(os, "TRACE %s+%d: ", buf, m->iteration);
      }
      nvc_vfprintf(os, fmt, ap);
      ostream_puts(os, "\n");
      fflush(stderr);
   }

   va_end(ap);
}

static const char *trace_time(uint64_t value)
{
   static __thread char buf[2][32];
   static __thread int which = 0;

   which ^= 1;
   fmt_time_r(buf[which], 32, value, "");
   return buf[which];
}

static const char *trace_states(bit_mask_t *mask)
{
   static __thread text_buf_t *tb = NULL;

   if (tb == NULL)
      tb = tb_new();

   tb_rewind(tb);
   tb_append(tb, '{');

   size_t bit = -1;
   while (mask_iter(mask, &bit))
      tb_printf(tb, "%s%zd", tb_len(tb) > 1 ? "," : "", bit);

   tb_append(tb, '}');

   return tb_get(tb);
}

static const char *trace_nexus(rt_nexus_t *n)
{
   static __thread text_buf_t *tb = NULL;

   if (tb == NULL)
      tb = tb_new();

   tb_rewind(tb);

   if (is_signal_scope(n->signal->parent))
      tb_printf(tb, "%s.", istr(n->signal->parent->name));

   tb_istr(tb, tree_ident(n->signal->where));

   if (n->width * n->size < n->signal->shared.size) {
      tb_printf(tb, "[%d", n->offset);
      if (n->width > 1)
         tb_printf(tb, ":%d", n->offset + n->width - 1);
      tb_append(tb, ']');
   }

   return tb_get(tb);
}

static void model_diag_cb(diag_t *d, void *arg)
{
   rt_model_t *m = arg;

   if (m->iteration < 0)
      diag_printf(d, "(init): ");
   else  {
      char tmbuf[64];
      fmt_time_r(tmbuf, sizeof(tmbuf), m->now, "");

      diag_printf(d, "%s+%d: ", tmbuf, m->iteration);
   }

   model_thread_t *thread = m->threads[thread_id()];
   if (thread != NULL && unlikely(thread->psl_diag_label != NULL)) {
      diag_trace(d, &(thread->psl_diag_loc), "Label %s",
                 istr(thread->psl_diag_label));
      thread->psl_diag_label = NULL;
   }
}

static void __model_entry(rt_model_t *m, rt_model_t **save)
{
   if (__model == NULL)
      diag_add_hint_fn(model_diag_cb, m);

   *save = __model;
   __model = m;
}

static void __model_exit(rt_model_t **save)
{
   rt_model_t *m = __model;
   assert(m != NULL);

   __model = *save;
   *save = NULL;

   if (__model == NULL)
      diag_remove_hint_fn(model_diag_cb, m);
}

static char *fmt_values_r(const void *values, size_t len, char *buf, size_t max)
{
   char *p = buf;
   const uint8_t *vptr = values;

   for (unsigned i = 0; i < len; i++) {
      if (buf + max - p <= 5) {
         checked_sprintf(p, buf + max - p, "...");
         break;
      }
      else
         p += checked_sprintf(p, buf + max - p, "%02x", *vptr++);
   }

   return buf;
}

static const char *fmt_nexus(rt_nexus_t *n, const void *values)
{
   static char buf[FMT_VALUES_SZ*2 + 2];
   return fmt_values_r(values, n->size * n->width, buf, sizeof(buf));
}

static const char *fmt_values(const void *values, uint32_t len)
{
   static char buf[FMT_VALUES_SZ*2 + 2];
   return fmt_values_r(values, len, buf, sizeof(buf));
}

static const char *fmt_jit_value(jit_scalar_t value, bool scalar, uint32_t len)
{
   static char buf[FMT_VALUES_SZ*2 + 2];
   if (scalar) {
      checked_sprintf(buf, sizeof(buf), "%"PRIx64, value.integer);
      return buf;
   }
   else
      return fmt_values_r(value.pointer, len, buf, sizeof(buf));
}

static model_thread_t *model_thread(rt_model_t *m)
{
#if RT_MULTITHREADED
   const int my_id = thread_id();

   if (unlikely(m->threads[my_id] == NULL))
      {
      model_thread_t *t =
         xcalloc_aligned(_Alignof(model_thread_t), sizeof(model_thread_t));
      assert_type_aligned(t);
      return (m->threads[my_id] = t);
   }

   return m->threads[my_id];
#else
   assert(thread_id() == 0);
   return m->threads[0];
#endif
}

__attribute__((cold, noinline))
static void deferq_grow(deferq_t *dq)
{
   dq->max = MAX(dq->max * 2, 64);
   dq->tasks = xrealloc_array(dq->tasks, dq->max, sizeof(defer_task_t));
}

static inline void deferq_do(deferq_t *dq, defer_fn_t fn, void *arg)
{
   if (unlikely(dq->count == dq->max))
      deferq_grow(dq);

   dq->tasks[dq->count++] = (defer_task_t){ fn, arg };
}

static void deferq_scan(deferq_t *dq, scan_fn_t fn, void *arg)
{
   for (int i = 0; i < dq->count; i++)
      (*fn)(dq->tasks[i].fn, dq->tasks[i].arg, arg);
}

static void deferq_shuffle(deferq_t *dq)
{
   int cur = dq->count;
   while (cur > 0) {
      const int swap = get_random() % cur--;
      const defer_task_t tmp = dq->tasks[cur];
      dq->tasks[cur] = dq->tasks[swap];
      dq->tasks[swap] = tmp;
   }
}

static void deferq_swap(deferq_t *a, deferq_t *b)
{
   deferq_t tmp = *a;
   *a = *b;
   *b = tmp;
}

static void run_spawned(rt_model_t *m)
{
   // Processes created by a fork statement start as soon as the parent
   // blocks (IEEE 1800-2017 9.3.2), before any other process runs.  The
   // spawn queue is first in, first out, so they start in the order they
   // were created, and those they fork in turn start after them

   for (int i = 0; i < m->spawnq.count && !m->force_stop; i++)
      (*m->spawnq.tasks[i].fn)(m, m->spawnq.tasks[i].arg);
   m->spawnq.count = 0;
}

static void flush_deferred(rt_model_t *m);

__attribute__((noinline))
static void run_spawned_ctx(rt_model_t *m, deferq_guard_ctx_t *ctx)
{
   while (ctx->spawn_idx < m->spawnq.count && !m->force_stop) {
      const int si = ctx->spawn_idx++;
      (*m->spawnq.tasks[si].fn)(m, m->spawnq.tasks[si].arg);
   }
   m->spawnq.count = 0;
   ctx->spawn_idx = 0;
}

static void deferq_run_body(void *arg)
{
   deferq_guard_ctx_t *ctx = arg;
   rt_model_t *m = ctx->m;
   deferq_t *dq = ctx->dq;

   for (;;) {
      if (unlikely(m->spawnq.count > 0))
         run_spawned_ctx(m, ctx);

      if (dq->count == 0)
         break;

      while (ctx->idx < dq->count) {
         const int i = ctx->idx++;
         if (i + 1 < dq->count)
            prefetch_read(dq->tasks[i + 1].arg);
         (*dq->tasks[i].fn)(m, dq->tasks[i].arg);
         if (unlikely(m->spawnq.count > 0))
            run_spawned_ctx(m, ctx);
      }

      dq->count = 0;
      ctx->idx = 0;

      if (m->reschedq.count == 0)
         break;

      if (unlikely(m->stop_delta > 0
                   && (uint64_t)MAX(m->iteration, 0) + ++ctx->resched_iters
                      >= (uint64_t)m->stop_delta)) {
         if (m->iteration < (int)m->stop_delta)
            m->iteration = m->stop_delta;
         sync_quiet(m);
         reached_iteration_limit(m);
         m->reschedq.count = 0;
         break;
      }

      deferq_swap(&m->reschedq, dq);
   }
}

static void deferq_run_procs(rt_model_t *m, deferq_t *dq)
{
   if (dq->count == 0)
      return;

   model_thread_t *thread = model_thread(m);
   deferq_guard_ctx_t local_ctx = {
      .m = m, .dq = dq, .idx = 0, .spawn_idx = 0, .resched_iters = 0
   };

   if (likely(thread->jit_guarded && thread->dq_depth < DQ_STACK_MAX)) {
      deferq_guard_ctx_t *ctx = &thread->dq_stack[thread->dq_depth++];
      deferq_t *prev_running = m->running_procq;
      m->running_procq = dq;
      *ctx = local_ctx;
      deferq_run_body(ctx);
      thread->dq_depth--;
      m->running_procq = prev_running;
      return;
   }

   const bool prev_guarded = thread->jit_guarded;
   deferq_t *prev_running = m->running_procq;
   m->running_procq = dq;
   thread->jit_guarded = true;

   while (!jit_run_guarded(m->jit, deferq_run_body, &local_ctx)) {
      m->force_stop = true;
      thread->active_obj = NULL;
      thread->active_scope = NULL;
      if (thread->tlab != NULL)
         tlab_reset(thread->tlab);
      if (unlikely(m->ndeferred > 0))
         flush_deferred(m);
   }

   m->running_procq = prev_running;
   thread->jit_guarded = prev_guarded;
}

static void deferq_run(rt_model_t *m, deferq_t *dq)
{
   // A Verilog process whose delay expired may already be on the reschedule
   // queue: it is run after the tasks in this queue as if it was added by one

   deferq_t local = {0};
   unsigned resched_iters = 0;
   while (dq->count > 0) {
      deferq_swap(&local, dq);

      int i = 0;
      for (; i < local.count - 1; i++) {
         // Prefetch ahead the next task argument to avoid cache misses
         // when we execute it
         prefetch_read(local.tasks[i + 1].arg);
         (*local.tasks[i].fn)(m, local.tasks[i].arg);
         if (m->spawnq.count > 0)
            run_spawned(m);
      }
      for (; i < local.count; i++) {
         (*local.tasks[i].fn)(m, local.tasks[i].arg);
         if (m->spawnq.count > 0)
            run_spawned(m);
      }

      local.count = 0;

      if (dq->count == 0) {
         if (m->reschedq.count == 0)
            break;

         if (unlikely(m->stop_delta > 0
                      && (uint64_t)MAX(m->iteration, 0) + ++resched_iters
                         >= (uint64_t)m->stop_delta)) {
            if (m->iteration < (int)m->stop_delta)
               m->iteration = m->stop_delta;
            sync_quiet(m);
            reached_iteration_limit(m);
            m->reschedq.count = 0;
            break;
         }

         deferq_swap(&m->reschedq, dq);
      }
   }

   if (dq->tasks == NULL)
      deferq_swap(&local, dq);
   else
      free(local.tasks);
}

static void *static_alloc(rt_model_t *m, size_t size)
{
   const size_t total_bytes = ALIGN_UP(size + MEMBLOCK_REDZONE, MEMBLOCK_ALIGN);

   RT_LOCK(m->memlock);

   memblock_t *mb = m->memblocks;

   if (mb == NULL || mb->alloc + total_bytes > mb->limit) {
      const bool oversize = (total_bytes + 2 * MEMBLOCK_ALIGN > MEMBLOCK_PAGE_SZ);
      const size_t pagesz = oversize
         ? ALIGN_UP(total_bytes + 2 * MEMBLOCK_ALIGN, 4096) : MEMBLOCK_PAGE_SZ;

      memblock_t *new_mb = oversize
         ? nvc_memalign(MEMBLOCK_ALIGN, pagesz)
         : map_huge_pages(MEMBLOCK_ALIGN, pagesz);
      new_mb->alloc = MEMBLOCK_ALIGN;
      new_mb->limit = pagesz - MEMBLOCK_ALIGN;   // Allow overreading in intrinsics

      ASAN_POISON(new_mb->data, pagesz - sizeof(memblock_t));

      if (oversize && mb != NULL) {
         // Preserve the current regular slab at the head so small allocations
         // continue packing into it without abandoning remaining space.
         new_mb->chain = mb->chain;
         mb->chain = new_mb;
      }
      else {
         new_mb->chain = m->memblocks;
         m->memblocks = new_mb;
      }
      mb = new_mb;
   }

   assert((mb->alloc & (MEMBLOCK_ALIGN - 1)) == 0);

   void *ptr = (void *)mb + mb->alloc;
   mb->alloc += total_bytes;

   ASAN_UNPOISON(ptr, size);
   return ptr;
}

static __attribute__((noinline)) void run_callbacks(rt_model_t *m, model_phase_t phase)
{
   rt_callback_t *list = m->phase_cbs[phase];
   m->phase_cbs[phase] = NULL;

   if (list != NULL && phase != END_OF_SIMULATION)
      m->sv_poll_mem_dirty = true;

   for (rt_callback_t *it = list, *tmp; it; it = tmp) {
      tmp = it->next;
      if (unlikely(mtp.on)) {
         const mtp_phase_t ph = mtp_classify_fn((void *)it->fn, MTP_PHASECB);
         const mtp_phase_t prev = mtp_enter(ph);
         mtp.runs[ph]++;
         (*it->fn)(m, it->user);
         MTP_LEAVE(prev);
      }
      else
         (*it->fn)(m, it->user);

      // Phase callbacks are often armed again each cycle: keep the
      // record for the next one
      it->next = m->free_phase_cbs;
      m->free_phase_cbs = it;
   }
}

static inline void run_callbacks_fast(rt_model_t *m, model_phase_t phase)
{
   if (unlikely(m->phase_cbs[phase] != NULL))
      run_callbacks(m, phase);
}

static void run_samplers(rt_model_t *m)
{
   // Samplers are called once the delta cycles of a time step have
   // settled, so they see the final values of the variables which are
   // not held in signals

   m->sampler_depth++;

   for (rt_sampler_t *it = m->samplers; it; it = it->next) {
      if (!it->removed)
         (*it->fn)(m, it->user);
   }

   if (--(m->sampler_depth) > 0)
      return;

   for (rt_sampler_t **p = &(m->samplers); *p != NULL; ) {
      rt_sampler_t *it = *p;
      if (it->removed) {
         *p = it->next;
         m->nsamplers--;
         free(it);
      }
      else
         p = &(it->next);
   }
}

static void model_flush_cover_cb(void *ctx)
{
   rt_model_t *m = ctx;
   if (m != NULL && m->svsim != NULL)
      rt_svsim_flush_cover(m->svsim);
   sva_flush_cover();
}

rt_model_t *model_new(jit_t *jit, cover_data_t *cover)
{
   rt_model_t *m = xcalloc(sizeof(rt_model_t));
   m->scopes      = hash_new(256);
   m->ctx_scopes  = hash_new(256);
   m->mspace      = jit_get_mspace(jit);
   m->jit         = jit;
   m->nexus_tail  = &(m->nexuses);
   m->iteration   = -1;
   m->event_seq   = 1;
   m->eventq_heap = heap_new(512);
   m->res_memo    = ihash_new(128);
   m->cover       = cover;

   m->driving_heap   = heap_new(64);
   m->effective_heap = heap_new(64);

   m->can_create_delta  = true;
   m->quiet.next_is_delta = true;
   m->sv_poll_mem_dirty = true;
   m->sv_poll_susp_dirty = false;

   const char *cv = getenv("NVC_CHECKER_VERIFY");
   m->checker_verify = cv != NULL && *cv != '\0' && atoi(cv) != 0;

   const char *rts = getenv("NVC_SVSIM_RTSTATS");
   if (rts != NULL && *rts != '\0' && *rts != '0') {
      m->s0_stats = s0_stats_new();
      s0_stats_active++;
   }

   m->threads[thread_id()] = static_alloc(m, sizeof(model_thread_t));
   assert_type_aligned(m->threads[thread_id()]);

   __trace_on = opt_get_int(OPT_RT_TRACE);
   sync_quiet(m);

   mtp_init();
   proc_run_hook = mtp.enabled || (s0_stats_active > 0);

   cover_add_flush_cb(m->cover, model_flush_cover_cb, m);

   return m;
}

void model_set_preserve_mir(rt_model_t *m, bool preserve)
{
   m->preserve_mir = preserve;
}

void model_finish_reheat(rt_model_t *m)
{
   if (m->preserve_mir)
      return;

   mir_context_t *mc = jit_get_mir(m->jit);
   if (getenv("NVC_LEAF_DESC_STATS") != NULL && !m->leaf_stats_printed) {
      const mir_leaf_table_t *lt = mir_get_leaf_table(mc);
      const size_t cval_bytes = lt != NULL
         ? (size_t)lt->cvals.u32_cnt * sizeof(uint32_t)
           + (size_t)lt->cvals.i64_cnt * sizeof(int64_t) : 0u;
      note_at(NULL, "leaf_desc: descs=%u ports=%u links=%u parts=%u res=%u "
              "hits=%u stages=%u shapes=%u cval_bytes=%zu tcheck=%u",
              lt ? lt->ndescs : 0u, lt ? lt->nports : 0u,
              lt ? lt->nlinks : 0u, lt ? lt->nparts : 0u,
              lt ? lt->nres_fns : 0u, m->leaf_scope_hits,
              lt ? lt->nstages : 0u, lt ? lt->nstage_shapes : 0u,
              cval_bytes, lt ? lt->ntcheck_slots : 0u);
      m->leaf_stats_printed = true;
   }

   free(m->leaf_res_cache);
   m->leaf_res_cache = NULL;
   m->leaf_res_cap = 0;

   mir_release_leaf_table(mc);
   jit_release_instance_inits(m->jit, true);
}

rt_model_t *get_model(void)
{
   assert(__model != NULL);
   return __model;
}

rt_model_t *get_model_or_null(void)
{
   return __model;
}

void model_mark_sv_poll_mem_dirty(rt_model_t *m)
{
   m->sv_poll_mem_dirty = true;
}

static rt_wakeable_t *get_active_wakeable(void)
{
   return __model ? model_thread(__model)->active_obj : NULL;
}

rt_proc_t *get_active_proc(void)
{
   rt_wakeable_t *obj = get_active_wakeable();
   if (obj == NULL)
      return NULL;

   assert(obj->kind == W_PROC);
   return container_of(obj, rt_proc_t, wakeable);
}

int64_t model_output_key(bool *verilog)
{
   // The output of a process is written in the order processes start,
   // see rorder.c
   rt_wakeable_t *obj = get_active_wakeable();
   if (obj == NULL || obj->kind != W_PROC)
      return -1;

   rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
   *verilog = p->verilog;
   return p->create_seq;
}

int64_t model_fused_proc_key(ident_t name)
{
   // Also called on island worker threads which have no current model
   hash_t *keys = load_acquire(&fused_keys);
   if (keys == NULL)
      return -1;

   void *key = hash_get(keys, name);
   return key == NULL ? -1 : (uintptr_t)key;
}

rt_scope_t *get_active_scope(rt_model_t *m)
{
   return model_thread(m)->active_scope;
}

static void free_waveform(rt_model_t *m, waveform_t *w)
{
   model_thread_t *thread = model_thread(m);
   w->next = thread->free_waveforms;
   thread->free_waveforms = w;
}

static void cleanup_nexus(rt_model_t *m, rt_nexus_t *n)
{
   if (n->pending != NULL && pointer_tag(n->pending) == 0) {
      rt_pending_t *p = n->pending;
      free(p->index);
      free(p);
   }
}

static void cleanup_signal(rt_model_t *m, rt_signal_t *s)
{
   rt_nexus_t *n = &(s->nexus), *tmp;
   for (int i = 0; i < s->n_nexus; i++, n = tmp) {
      tmp = n->chain;
      cleanup_nexus(m, n);
   }

   free(s->index);
}

static void sv_watch_free(struct _sv_watch *w);

static void cleanup_scope(rt_model_t *m, rt_scope_t *scope)
{
   for (int i = 0; i < scope->procs.count; i++) {
      rt_proc_t *p = scope->procs.items[i];
      mptr_free(m->mspace, &(p->privdata));
      tlab_release(m->jit, p->tlab);
      if (p->task != NULL)
         sv_task_destroy(m, p);
      sv_watch_free(p->watch);
      free(p);
   }
   ACLEAR(scope->procs);
   if (scope->vhdl_obs_procs != NULL) {
      hset_free(scope->vhdl_obs_procs);
      scope->vhdl_obs_procs = NULL;
   }

   for (int i = 0; i < scope->signals.count; i++)
      cleanup_signal(m, scope->signals.items[i]);
   ACLEAR(scope->signals);

   for (int i = 0; i < scope->aliases.count; i++)
      free(scope->aliases.items[i]);
   ACLEAR(scope->aliases);

   for (int i = 0; i < scope->properties.count; i++) {
      rt_prop_t *p = scope->properties.items[i];
      mask_free(&p->state);
      mask_free(&p->newstate);
      mptr_free(m->mspace, &(p->privdata));
      free(p);
   }
   ACLEAR(scope->properties);

   for (int i = 0; i < scope->children.count; i++)
      cleanup_scope(m, scope->children.items[i]);
   ACLEAR(scope->children);

   mptr_free(m->mspace, &(scope->privdata));
   free(scope);
}

static void sv_poll_free(rt_model_t *m);
static void sv_mforce_free(rt_model_t *m);

static void sv_groups_free(void);

void model_free(rt_model_t *m)
{
   cover_remove_flush_cb(m->cover, model_flush_cover_cb, m);
   rorder_disable();
   if (fused_keys != NULL) {
      hash_free(fused_keys);
      fused_keys = NULL;
   }

   sv_poll_free(m);
   crv_free_randc();
   sv_mforce_free(m);
   for (rt_mixed_bridge_t *b = m->mixed_bridges, *tmp; b; b = tmp) {
      tmp = b->next;
      cleanup_signal(m, b->vhdl_sig);   // The proxy is in no scope
      free(b->sv_sync_val[0]);
      free(b->sv_sync_val[1]);
      free(b);
   }
   m->mixed_bridges = NULL;
   free(m->sva_procs);
   free(m->deferred);
   for (unsigned i = 0; m->triggertab != NULL && i < m->triggertab_size; i++) {
      // The triggers are static but the list of what waits on one is not
      for (rt_trigger_t *t = m->triggertab[i]; t; t = t->chain) {
         if (t->pending != NULL && pointer_tag(t->pending) == 0) {
            rt_pending_t *p = t->pending;
            free(p->index);
            free(p);
         }
      }
   }
   free(m->triggertab);

   for (rt_packed_force_t *pf = m->packed_force_list, *tmp; pf; pf = tmp) {
      tmp = pf->next;
      free(pf);
   }
   m->packed_force_list = NULL;
   if (m->packed_forces != NULL) {
      hash_free(m->packed_forces);
      m->packed_forces = NULL;
   }
   for (rt_packed_sched_t *ps = m->free_packed_sched, *tmp; ps; ps = tmp) {
      tmp = ps->next;
      free(ps);
   }
   m->free_packed_sched = NULL;

   if (opt_get_int(OPT_RT_STATS)) {
      nvc_rusage_t ru;
      nvc_rusage(&ru);

      size_t mem = 0;
      for (memblock_t *mb = m->memblocks; mb; mb = mb->chain)
         mem += mb->alloc;

      unsigned nfuncs, nirfuncs;
      size_t irbytes;
      jit_get_stats(m->jit, &nfuncs, &nirfuncs, &irbytes);

      mir_persist_stats_t pstats;
      mir_persist_get_stats(jit_get_mir(m->jit), &pstats);

      uint64_t sp_arrays = 0, sp_pages = 0, sp_bytes = 0;
      rt_sparse_stats(m, &sp_arrays, &sp_pages, &sp_bytes);

      if (sp_arrays > 0)
         notef("setup:%ums run:%ums user:%ums sys:%ums maxrss:%ukB static:%zukB "
               "funcs:%u compiled:%u ir:%zukB elab_mir:%s recovered:%u "
               "sparse:%"PRIu64"/%"PRIu64"p/%"PRIu64"MB",
               m->ready_rusage.ms, ru.ms, ru.user, ru.sys, ru.rss, mem / 1024,
               nfuncs, nirfuncs, irbytes / 1024,
               pstats.variant ? "variant" : pstats.loaded ? "yes" : "no",
               pstats.recovered_units,
               sp_arrays, sp_pages, sp_bytes / (1024 * 1024));
      else
         notef("setup:%ums run:%ums user:%ums sys:%ums maxrss:%ukB static:%zukB "
               "funcs:%u compiled:%u ir:%zukB elab_mir:%s recovered:%u",
               m->ready_rusage.ms, ru.ms, ru.user, ru.sys, ru.rss, mem / 1024,
               nfuncs, nirfuncs, irbytes / 1024,
               pstats.variant ? "variant" : pstats.loaded ? "yes" : "no",
               pstats.recovered_units);
   }

   mtp_report(m->root);

   while (heap_size(m->eventq_heap) > 0) {
      void *e = heap_extract_min(m->eventq_heap);
      if (pointer_tag(e) == EVENT_TIMEOUT)
         free(untag_pointer(e, rt_callback_t));
      else if (pointer_tag(e) == EVENT_PACKED_DEPOSIT
               || pointer_tag(e) == EVENT_PACKED_NONBLOCK) {
         rt_signal_t *s = untag_pointer(e, rt_signal_t);
         const bool nb = pointer_tag(e) == EVENT_PACKED_NONBLOCK;
         rt_packed_sched_t *ps = pop_packed_delayed(m, s, nb);
         free(ps->abits);
         free(ps);
      }
   }
   if (m->packed_delayed != NULL) {
      hash_free(m->packed_delayed);
      m->packed_delayed = NULL;
   }

   ACLEAR(m->sva_batch);
   ACLEAR(m->sva_batch_tmp);
   ACLEAR(m->vhdl_skipped_procs);

   if (m->s0_stats != NULL) {
      s0_stats_report_and_free(m);
      if (s0_stats_active > 0)
         s0_stats_active--;
      proc_run_hook = mtp.enabled || (s0_stats_active > 0);
   }

   rt_island_mgr_free(m->islands);
   m->islands = NULL;
   rt_svsim_mgr_free(m->svsim);
   m->svsim = NULL;
   rt_svcore_mgr_free(m->svcore);
   m->svcore = NULL;
   sva_free_all();
   rt_sparse_free(m);

   if (m->checker_verify) {
      rt_checker_verify_step_end(m);
      rt_checker_verify_sva_step_end(m);
   }
   ACLEAR(m->checker_active);
   ACLEAR(m->ccone_verify_active);
   if (m->ccone_verify_map != NULL) {
      hash_iter_t it = HASH_BEGIN;
      const void *key;
      void *val;
      while (hash_iter(m->ccone_verify_map, &it, &key, &val))
         free(val);
      hash_free(m->ccone_verify_map);
      m->ccone_verify_map = NULL;
   }
   ACLEAR(m->sva_verify_active);
   if (m->sva_verify != NULL) {
      hash_iter_t it = HASH_BEGIN;
      const void *key;
      void *val;
      while (hash_iter(m->sva_verify, &it, &key, &val)) {
         rt_sva_verify_t *v = val;
         ACLEAR(v->kernel);
         ACLEAR(v->engine);
         free(v);
      }
      hash_free(m->sva_verify);
      m->sva_verify = NULL;
   }
   if (m->engine_procs != NULL) {
      hash_iter_t it = HASH_BEGIN;
      const void *key;
      void *val;
      while (hash_iter(m->engine_procs, &it, &key, &val)) {
         rt_engine_scope_t *es = val;
         for (unsigned i = 0; i < es->procs.count; i++)
            ACLEAR(es->procs.items[i].extra_procs);
         ACLEAR(es->procs);
         free(es);
      }
      hash_free(m->engine_procs);
      m->engine_procs = NULL;
   }

   if (m->sig_fills != NULL) {
      hash_free(m->sig_fills);
      m->sig_fills = NULL;
   }

   if (m->root != NULL)
      cleanup_scope(m, m->root);

   sv_groups_free();

   if (m->alias_hubs != NULL) {
      const void *key;
      for (hash_iter_t it = HASH_BEGIN; hset_iter(m->alias_hubs, &it, &key); )
         cleanup_signal(m, (rt_signal_t *)key);
   }

   for (int i = 0; i < MAX_THREADS; i++) {
      model_thread_t *thread = m->threads[i];
      if (thread != NULL)
         tlab_release(m->jit, thread->tlab);
   }

   while (m->samplers != NULL) {
      rt_sampler_t *next = m->samplers->next;
      free(m->samplers);
      m->samplers = next;
   }

   // Deposits still waiting in a queue when the simulation stopped
   deferq_t *packed_qs[] = { &m->nonblockq, &m->driverq, &m->next_driverq };
   for (int i = 0; i < ARRAY_LEN(packed_qs); i++) {
      for (unsigned j = 0; j < packed_qs[i]->count; j++) {
         const defer_task_t *t = &(packed_qs[i]->tasks[j]);
         if (t->fn == async_packed_deposit) {
            rt_packed_sched_t *ps = t->arg;
            free(ps->abits);
            free(ps);
         }
      }
   }

   free(m->procq.tasks);
   free(m->spawnq.tasks);
   free(m->next_procq.tasks);
   free(m->tcheckq.tasks);
   free(m->postponedq.tasks);
   free(m->observedq.tasks);
   free(m->reactiveq.tasks);
   free(m->latepostq.tasks);
   free(m->triggerq.tasks);
   free(m->inactiveq.tasks);
   free(m->next_inactiveq.tasks);
   free(m->nonblockq.tasks);
   free(m->reschedq.tasks);
   free(m->nb_packed_q.items);
   free(m->driverq.tasks);
   free(m->next_driverq.tasks);
   free(m->isl_pub);
   free(m->isl_pub_data);

   for (rt_watch_t *it = m->watches, *tmp; it; it = tmp) {
      tmp = it->chain_all;
      if (it->owns_user)
         free(it->user_data);
      free(it);
   }

   tcheck_stage_free_all(m);
   path_stage_free_all(m);

   for (int i = 0; i < ARRAY_LEN(m->phase_cbs); i++) {
      for (rt_callback_t *it = m->phase_cbs[i], *tmp; it; it = tmp) {
         tmp = it->next;
         free(it);
      }
   }

   for (rt_callback_t *it = m->free_phase_cbs, *tmp; it; it = tmp) {
      tmp = it->next;
      free(it);
   }

   for (memblock_t *mb = m->memblocks, *tmp; mb; mb = tmp) {
      tmp = mb->chain;
      nvc_munmap(mb, mb->limit + MEMBLOCK_ALIGN);
   }

   heap_free(m->effective_heap);
   heap_free(m->driving_heap);
   heap_free(m->eventq_heap);
   ACLEAR(m->net_aliases);
   if (m->alias_hubs != NULL)
      hset_free(m->alias_hubs);
   if (m->conv_pairs != NULL)
      hash_free(m->conv_pairs);
   if (m->eff_conv_sigs != NULL)
      hset_free(m->eff_conv_sigs);
   if (m->conv_excl != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(m->conv_excl, &it, &key, &value); ) {
         rt_conv_excl_t *ex = value;
         free(ex->procs);
         free(ex);
      }
      hash_free(m->conv_excl);
   }
   ACLEAR(m->conv_pair_list);
   ename_free_cache(m);
   hash_free(m->ctx_scopes);
   hash_free(m->scopes);
   if (m->taps != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN; hash_iter(m->taps, &it, &key, &value); )
         free(value);
      hash_free(m->taps);
   }
   if (getenv("NVC_LEAF_DESC_STATS") != NULL && !m->leaf_stats_printed) {
      const mir_leaf_table_t *lt = mir_get_leaf_table(jit_get_mir(m->jit));
      const size_t cval_bytes = lt != NULL
         ? (size_t)lt->cvals.u32_cnt * sizeof(uint32_t)
           + (size_t)lt->cvals.i64_cnt * sizeof(int64_t) : 0u;
      note_at(NULL, "leaf_desc: descs=%u ports=%u links=%u parts=%u res=%u "
              "hits=%u stages=%u shapes=%u cval_bytes=%zu tcheck=%u",
              lt ? lt->ndescs : 0u, lt ? lt->nports : 0u,
              lt ? lt->nlinks : 0u, lt ? lt->nparts : 0u,
              lt ? lt->nres_fns : 0u, m->leaf_scope_hits,
              lt ? lt->nstages : 0u, lt ? lt->nstage_shapes : 0u,
              cval_bytes, lt ? lt->ntcheck_slots : 0u);
   }

   free(m->leaf_res_cache);
   free(m->pd_cvals.u32);
   free(m->pd_cvals.i64);
   free(m->leaf_shape_ptrs);
   for (unsigned i = 0; i < m->leaf_tcheck_chunks.count; i++)
      free(m->leaf_tcheck_chunks.items[i].data);
   ACLEAR(m->leaf_tcheck_chunks);
   ihash_free(m->res_memo);
   ACLEAR(m->eventsigs);
   ACLEAR(m->init_events);
   free(m);
}

bool is_signal_scope(rt_scope_t *s)
{
   return s->kind == SCOPE_RECORD || s->kind == SCOPE_ARRAY;
}

rt_signal_t *find_signal(rt_scope_t *scope, tree_t decl, uint32_t *offset)
{
   for (int i = 0; i < scope->signals.count; i++) {
      if (scope->signals.items[i]->where == decl) {
         if (offset != NULL)
            *offset = 0;
         return scope->signals.items[i];
      }
   }

   for (int i = 0; i < scope->aliases.count; i++) {
      if (scope->aliases.items[i]->where == decl) {
         if (offset != NULL)
            *offset = scope->aliases.items[i]->offset;
         return scope->aliases.items[i]->signal;
      }
   }

   return NULL;
}

rt_proc_t *find_proc(rt_scope_t *scope, tree_t proc)
{
   for (int i = 0; i < scope->procs.count; i++) {
      if (scope->procs.items[i]->where == proc)
         return scope->procs.items[i];
   }

   return NULL;
}

rt_watch_t *find_watch(rt_nexus_t *n, sig_event_fn_t fn)
{
   if (n->pending == NULL)
      return NULL;
   else if (pointer_tag(n->pending) == 1) {
      rt_wakeable_t *obj = untag_pointer(n->pending, rt_wakeable_t);
      if (obj->kind == W_WATCH) {
         rt_watch_t *w = container_of(obj, rt_watch_t, wakeable);
         if (w->fn == fn)
            return w;
      }

      return NULL;
   }
   else {
      rt_pending_t *p = untag_pointer(n->pending, rt_pending_t);

      for (int i = 0; i < p->count; i++) {
         if (p->wake[i] == NULL)
            continue;
         rt_wakeable_t *obj = untag_pointer(p->wake[i], rt_wakeable_t);
         if (obj->kind == W_WATCH) {
            rt_watch_t *w = container_of(obj, rt_watch_t, wakeable);
            if (w->fn == fn)
               return w;
         }
      }

      return NULL;
   }
}

static void resolve_ancestor_signal(rt_model_t *m, rt_scope_t *s, uint8_t hops,
                                    uint16_t slot, int32_t bit_offset,
                                    sig_shared_t **ss_out, int32_t *off_out)
{
   if (unlikely(hops < 1))
      fatal_trace("corrupt .elab.mir leaf descriptor");
   rt_scope_t *anc = s->parent;
   for (uint8_t h = 1; h < hops; h++) {
      if (unlikely(anc == NULL))
         fatal_trace("corrupt .elab.mir leaf descriptor");
      anc = anc->parent;
   }
   if (unlikely(anc == NULL || anc->kind == SCOPE_ROOT))
      fatal_trace("corrupt .elab.mir leaf descriptor");

   void *ctx = *mptr_get(anc->privdata);
   if (unlikely(ctx == NULL))
      fatal_trace("corrupt .elab.mir leaf descriptor");

   if (unlikely(anc->body_handle == JIT_HANDLE_INVALID)) {
      if (unlikely(tree_decls(anc->where) == 0))
         fatal_trace("corrupt .elab.mir leaf descriptor");
      tree_t hier = tree_decl(anc->where, 0);
      if (unlikely(tree_kind(hier) != T_HIER))
         fatal_trace("corrupt .elab.mir leaf descriptor");
      anc->body_handle = jit_lazy_compile(m->jit, tree_ident2(hier));
      if (anc->body_handle == JIT_HANDLE_INVALID)
         fatal_trace("failed to compile ancestor %s", istr(tree_ident2(hier)));
   }

   void *ptr = jit_get_frame_slot(m->jit, anc->body_handle, ctx, slot);
   *ss_out  = *(sig_shared_t **)ptr;
   *off_out = *(int32_t *)((char *)ptr + 8) + bit_offset;
}

static void rt_leaf_resolve_signal(rt_model_t *m, const mir_leaf_table_t *lt,
                                   sig_shared_t *ss, uint8_t res_idx)
{
   if (res_idx == LEAF_RES_NONE)
      return;

   if (unlikely(res_idx >= lt->nres_fns))
      fatal_trace("corrupt .elab.mir leaf descriptor");

   if (unlikely(res_idx >= m->leaf_res_cap)) {
      const unsigned new_cap = MAX(8u, (unsigned)res_idx + 1u);
      m->leaf_res_cache = xrealloc_array(m->leaf_res_cache, new_cap,
                                         sizeof(leaf_res_cache_t));
      memset(&m->leaf_res_cache[m->leaf_res_cap], '\0',
             (new_cap - m->leaf_res_cap) * sizeof(leaf_res_cache_t));
      m->leaf_res_cap = new_cap;
   }

   leaf_res_cache_t *c = &m->leaf_res_cache[res_idx];
   if (unlikely(!c->valid)) {
      const leaf_res_fn_t *rf = &lt->res_fns[res_idx];
      jit_handle_t ph = jit_lazy_compile(m->jit, rf->pkg_name);
      if (ph == JIT_HANDLE_INVALID)
         fatal_trace("failed to compile package %s", istr(rf->pkg_name));

      void *pctx = jit_link(m->jit, ph);
      void *rvar = jit_get_frame_var(m->jit, ph, pctx, rf->var_name);

      c->closure = *(ffi_closure_t **)((char *)rvar + 0);
      c->nlits   = (int32_t)*(int64_t *)((char *)rvar + 8);
      c->flags   = *(int32_t *)((char *)rvar + 16);
      c->valid   = true;
   }

   x_resolve_signal(ss, c->closure, c->nlits, c->flags);
}

static const void *path_blob_intern(rt_model_t *m, const void *src,
                                    size_t size);
static void *rt_path_stage_new_cval(rt_model_t *m, const void *shape,
                                    uint32_t cval_off, bool err_ne_rej,
                                    sig_shared_t *port_sig,
                                    uint32_t port_offset);

static void rt_leaf_ensure_pools(rt_model_t *m, const mir_leaf_table_t *lt)
{
   if (lt->nstage_shapes > m->leaf_shape_ptrs_cnt) {
      if (lt->nstage_shapes > m->leaf_shape_ptrs_cap) {
         uint32_t cap = m->leaf_shape_ptrs_cap == 0
            ? MAX(16u, lt->nstage_shapes) : m->leaf_shape_ptrs_cap * 2u;
         while (cap < lt->nstage_shapes)
            cap *= 2u;
         m->leaf_shape_ptrs = xrealloc_array(m->leaf_shape_ptrs, cap,
                                             sizeof(const void *));
         m->leaf_shape_ptrs_cap = cap;
      }
      for (uint32_t i = m->leaf_shape_ptrs_cnt; i < lt->nstage_shapes; i++) {
         const leaf_stage_shape_t *sh = &lt->stage_shapes[i];
         m->leaf_shape_ptrs[i] = path_blob_intern(
            m, lt->shape_blobs + sh->blob_off, sh->blob_size);
      }
      m->leaf_shape_ptrs_cnt = lt->nstage_shapes;
   }

   if (lt->cvals.u32_cnt > m->pd_cvals.u32_cnt) {
      if (lt->cvals.u32_cnt > m->pd_cvals.u32_cap) {
         uint32_t cap = m->pd_cvals.u32_cap == 0
            ? lt->cvals.u32_cnt : m->pd_cvals.u32_cap * 2u;
         while (cap < lt->cvals.u32_cnt)
            cap *= 2u;
         m->pd_cvals.u32 = xrealloc_array(m->pd_cvals.u32, cap,
                                          sizeof(uint32_t));
         m->pd_cvals.u32_cap = cap;
      }
      const uint32_t add = lt->cvals.u32_cnt - m->pd_cvals.u32_cnt;
      memcpy(m->pd_cvals.u32 + m->pd_cvals.u32_cnt,
             lt->cvals.u32 + m->pd_cvals.u32_cnt, add * sizeof(uint32_t));
      m->pd_cvals.u32_cnt = lt->cvals.u32_cnt;
   }

   if (lt->cvals.i64_cnt > m->pd_cvals.i64_cnt) {
      if (lt->cvals.i64_cnt > m->pd_cvals.i64_cap) {
         uint32_t cap = m->pd_cvals.i64_cap == 0
            ? lt->cvals.i64_cnt : m->pd_cvals.i64_cap * 2u;
         while (cap < lt->cvals.i64_cnt)
            cap *= 2u;
         m->pd_cvals.i64 = xrealloc_array(m->pd_cvals.i64, cap,
                                          sizeof(int64_t));
         m->pd_cvals.i64_cap = cap;
      }
      const uint32_t add = lt->cvals.i64_cnt - m->pd_cvals.i64_cnt;
      memcpy(m->pd_cvals.i64 + m->pd_cvals.i64_cnt,
             lt->cvals.i64 + m->pd_cvals.i64_cnt, add * sizeof(int64_t));
      m->pd_cvals.i64_cnt = lt->cvals.i64_cnt;
   }

   if (lt->ntcheck_slots > m->leaf_tcheck_copied) {
      const uint32_t add = lt->ntcheck_slots - m->leaf_tcheck_copied;
      int64_t *data = xmalloc_array(add, sizeof(int64_t));
      memcpy(data, &lt->tcheck_slots[m->leaf_tcheck_copied],
             add * sizeof(int64_t));
      leaf_tcheck_chunk_t chunk = {
         .base  = m->leaf_tcheck_copied,
         .count = add,
         .data  = data,
      };
      APUSH(m->leaf_tcheck_chunks, chunk);
      m->leaf_tcheck_copied = lt->ntcheck_slots;
   }
}

static int64_t *rt_leaf_tcheck_ptr(const rt_model_t *m, uint32_t off)
{
   if (unlikely(m->leaf_tcheck_chunks.count == 0))
      fatal_trace("corrupt .elab.mir leaf descriptor");
   if (likely(m->leaf_tcheck_chunks.count == 1)) {
      const leaf_tcheck_chunk_t *c = &m->leaf_tcheck_chunks.items[0];
      if (unlikely(off >= c->count))
         fatal_trace("corrupt .elab.mir leaf descriptor");
      return c->data + off;
   }

   uint32_t lo = 0, hi = m->leaf_tcheck_chunks.count;
   while (lo < hi) {
      const uint32_t mid = lo + (hi - lo) / 2u;
      const leaf_tcheck_chunk_t *c = &m->leaf_tcheck_chunks.items[mid];
      if (off < c->base)
         hi = mid;
      else if (off >= c->base + c->count)
         lo = mid + 1u;
      else
         return c->data + (off - c->base);
   }
   should_not_reach_here();
}

static void rt_init_leaf_scope(rt_model_t *m, rt_scope_t *s,
                               const mir_leaf_table_t *lt,
                               const leaf_desc_t *desc, void *parent_ctx)
{
   jit_scalar_t args[LEAF_MAX_ARGS + 2];
   unsigned nargs = 0;

   args[nargs++].pointer = parent_ctx;

   if (unlikely(1u + 2u * (uint32_t)desc->nports > LEAF_MAX_ARGS))
      fatal_trace("corrupt .elab.mir leaf descriptor");

   for (uint16_t i = 0; i < desc->nports; i++) {
      const leaf_port_t *p = &lt->ports[desc->port_base + i];
      switch (p->kind) {
      case LEAF_PORT_ALIAS:
         {
            sig_shared_t *ss = NULL;
            int32_t off = 0;
            resolve_ancestor_signal(m, s, p->hops, p->slot, p->bit_offset,
                                    &ss, &off);
            args[nargs++].pointer = ss;
            args[nargs++].integer = off;
         }
         break;

      case LEAF_PORT_LOCAL:
         {
            if (unlikely(p->wrap_decl_idx >= tree_decls(s->where)))
               fatal_trace("corrupt .elab.mir leaf descriptor");
            jit_scalar_t val = { .integer = p->init_val };
            sig_shared_t *ss = x_init_signal(p->bit_offset, p->elem_size, val,
                                             true, p->sig_flags,
                                             tree_decl(s->where, p->wrap_decl_idx),
                                             0);
            rt_leaf_resolve_signal(m, lt, ss, p->res_idx);
            args[nargs++].pointer = ss;
            args[nargs++].integer = 0;
         }
         break;

      case LEAF_PORT_LINK:
         {
            if (unlikely(p->wrap_decl_idx >= tree_decls(s->where)))
               fatal_trace("corrupt .elab.mir leaf descriptor");
            jit_scalar_t val = { .integer = p->init_val };
            sig_shared_t *ss = x_init_signal(p->bit_offset, p->elem_size, val,
                                             true, p->sig_flags,
                                             tree_decl(s->where, p->wrap_decl_idx),
                                             0);
            rt_leaf_resolve_signal(m, lt, ss, p->res_idx);

            const leaf_link_t *lk = &lt->links[p->link_idx];
            void *link = lk->const_mask == 0
               ? x_svsim_link(p->link_dir, lk->width, lk->starts)
               : x_svsim_link_const(p->link_dir, lk->width, lk->starts,
                                    lk->const_mask, lk->const_a, lk->const_b);

            x_svsim_bind(link, 0, ss, 0);

            for (uint16_t k = 0; k < lk->nparts; k++) {
               const leaf_part_t *pt = &lt->parts[lk->part_base + k];
               sig_shared_t *pss = NULL;
               int32_t poff = 0;
               resolve_ancestor_signal(m, s, pt->hops, pt->slot, pt->bit_offset,
                                       &pss, &poff);
               x_svsim_bind(link, (uint32_t)(k + 1u), pss, poff);
            }

            args[nargs++].pointer = ss;
            args[nargs++].integer = 0;
         }
         break;

      default:
         should_not_reach_here();
      }
   }

   if (desc->nstages > 0 || (desc->flags & LEAF_F_SDF_TCHECK))
      rt_leaf_ensure_pools(m, lt);

   for (uint16_t k = 0; k < desc->nstages; k++) {
      const leaf_stage_t *ls = &lt->stages[desc->stage_base + k];
      const leaf_stage_shape_t *sh = &lt->stage_shapes[ls->shape_idx];
      const void *shape_ptr = m->leaf_shape_ptrs[ls->shape_idx];
      const rt_path_shape_hdr_t *shdr = shape_ptr;
      const uint8_t skind = ls->kind & LEAF_STAGE_KIND_MASK;
      const bool err_ne_rej = !!(ls->kind & LEAF_STAGE_F_ERR_NE_REJ);

      if (skind == LEAF_STAGE_NET) {
         sig_shared_t *wss = NULL;
         int32_t woff = 0;
         resolve_ancestor_signal(m, s, ls->dst_hops, ls->dst_slot,
                                 ls->dst_bit_offset, &wss, &woff);
         void *stage = rt_path_stage_new_cval(m, shape_ptr, ls->val_off,
                                              err_ne_rej, wss, (uint32_t)woff);
         sig_shared_t *dss = args[1u + 2u * ls->port_idx].pointer;
         x_path_stage_add_dst(stage, 0, dss, 0, shdr->width);
         x_path_stage_finish(stage);
      }
      else {
         sig_shared_t *pss = args[1u + 2u * ls->port_idx].pointer;
         void *stage = rt_path_stage_new_cval(m, shape_ptr, ls->val_off,
                                              err_ne_rej, pss, 0);
         for (uint16_t si = 0; si < sh->nsrcs; si++) {
            const leaf_stage_src_t *src = &lt->stage_srcs[sh->src_base + si];
            sig_shared_t *sss = args[1u + 2u * src->port_idx].pointer;
            const int32_t base_off =
               (int32_t)args[1u + 2u * src->port_idx + 1u].integer;
            x_path_stage_add_src(stage, si, sss,
                                 (uint32_t)(base_off + (int32_t)src->off),
                                 src->cnt);
         }
         sig_shared_t *dss = NULL;
         int32_t doff = 0;
         resolve_ancestor_signal(m, s, ls->dst_hops, ls->dst_slot,
                                 ls->dst_bit_offset, &dss, &doff);
         x_path_stage_add_dst(stage, 0, dss, (uint32_t)doff, shdr->width);
         x_path_stage_finish(stage);
      }
   }

   if (desc->flags & LEAF_F_GEN_SHARED) {
      const unsigned need = (desc->param_vec2_mask & 1u) ? 1u : 2u;
      if (unlikely(tree_genmaps(s->where) != 1 || nargs + need > LEAF_MAX_ARGS))
         fatal_trace("corrupt .elab.mir leaf descriptor");
      const uint64_t index =
         (uint32_t)tree_ival(tree_value(tree_genmap(s->where, 0)));
      args[nargs++].integer = index;
      if (!(desc->param_vec2_mask & 1u))
         args[nargs++].integer = 0;
   }
   else if (desc->flags & LEAF_F_PARAM_SHARED) {
      const int ngm = tree_genmaps(s->where);
      if (unlikely((ngm & 1) != 0 || ngm > 64))
         fatal_trace("corrupt .elab.mir LEAF_F_PARAM_SHARED");
      for (int gp = 0, pidx = 0; gp < ngm; gp += 2, pidx++) {
         const unsigned need =
            (desc->param_vec2_mask & (1u << pidx)) ? 1u : 2u;
         if (unlikely(nargs + need > LEAF_MAX_ARGS))
            fatal_trace("corrupt .elab.mir leaf descriptor");
         uint64_t abits =
            (uint64_t)tree_ival(tree_value(tree_genmap(s->where, gp)));
         uint64_t bbits =
            (uint64_t)tree_ival(tree_value(tree_genmap(s->where, gp + 1)));
         if (desc->param_vec2_mask & (1u << pidx))
            args[nargs++].integer = abits & ~bbits;
         else {
            args[nargs++].integer = abits;
            args[nargs++].integer = bbits;
         }
      }
   }

   if (desc->flags & LEAF_F_SDF_TCHECK) {
      if (unlikely(nargs >= LEAF_MAX_ARGS))
         fatal_trace("corrupt .elab.mir leaf descriptor");
      args[nargs++].pointer = rt_leaf_tcheck_ptr(m, desc->tcheck_off);
   }

   if (unlikely(nargs > LEAF_MAX_ARGS))
      fatal_trace("corrupt .elab.mir leaf descriptor");

   jit_handle_t bh = jit_lazy_compile(m->jit, desc->body_name);
   if (bh == JIT_HANDLE_INVALID)
      fatal_trace("failed to compile %s", istr(desc->body_name));

   s->body_handle = bh;

#ifdef DEBUG
   assert(nargs == jit_get_arg_slots(m->jit, bh));
#endif

   tlab_t tlab = jit_null_tlab(m->jit);
   jit_scalar_t result;
   if (jit_vfastcall(m->jit, bh, args, nargs, &result, 1, &tlab)) {
      *mptr_get(s->privdata) = result.pointer;
      if (result.pointer != NULL)
         hash_put(m->ctx_scopes, result.pointer, s);
   }
   else
      m->force_stop = true;

   m->leaf_scope_hits++;
}

static void scope_apply_rights(rt_scope_t *s, uint32_t rights_id)
{
   s->flags |= SCOPE_F_PROTECTED;
   s->protect_rights_id = rights_id;
   const protect_rights_t *r = protect_get_rights(rights_id);
   if (r != NULL) {
      if (r->flags & PROT_R_VIS_WAVES)       s->flags |= SCOPE_F_VIS_WAVES;
      if (r->flags & PROT_R_VIS_VPI)         s->flags |= SCOPE_F_VIS_VPI;
      if (r->flags & PROT_R_VIS_DEBUG)       s->flags |= SCOPE_F_VIS_DEBUG;
      if (r->flags & PROT_R_VIS_COVER)       s->flags |= SCOPE_F_VIS_COVER;
      if (r->flags & PROT_R_CHILD_VISIBLE)   s->flags |= SCOPE_F_CHILD_VISIBLE;
   }
}

static bool tree_protect_rights(tree_t t, uint32_t *rid_out)
{
   if (t == NULL)
      return false;
   if (tree_kind(t) == T_VERILOG) {
      const loc_t *vl = vlog_unit_protect_loc(tree_vlog(t));
      if (vl != NULL) {
         *rid_out = loc_rights_id(vl);
         return true;
      }
   }
   const loc_t *loc = tree_loc(t);
   if (loc_is_protected(loc)) {
      *rid_out = loc_rights_id(loc);
      return true;
   }
   return false;
}

static void scope_init_protect(rt_scope_t *s, tree_t block, rt_scope_t *parent)
{
   uint32_t rid = 0;
   if (tree_protect_rights(block, &rid)) {
      scope_apply_rights(s, rid);
      return;
   }

   if (block != NULL && tree_kind(block) == T_BLOCK) {
      const int ng = tree_generics(block);
      for (int i = 0; i < ng; i++) {
         const loc_t *gl = tree_loc(tree_generic(block, i));
         if (loc_is_protected(gl)) {
            scope_apply_rights(s, loc_rights_id(gl));
            return;
         }
      }
      const int np = tree_ports(block);
      for (int i = 0; i < np; i++) {
         const loc_t *pl = tree_loc(tree_port(block, i));
         if (loc_is_protected(pl)) {
            scope_apply_rights(s, loc_rights_id(pl));
            return;
         }
      }
      const int ndecls = tree_decls(block);
      if (ndecls > 0) {
         tree_t d0 = tree_decl(block, 0);
         if (tree_kind(d0) == T_HIER && tree_has_ref(d0)
             && tree_protect_rights(tree_ref(d0), &rid)) {
            scope_apply_rights(s, rid);
            return;
         }
         // Also check partial-file encrypted declarations inside the block
         for (int i = 0; i < ndecls; i++) {
            tree_t d = tree_decl(block, i);
            if (tree_kind(d) == T_VERILOG || tree_kind(d) == T_SIGNAL_DECL
                || tree_kind(d) == T_VAR_DECL || tree_kind(d) == T_CONST_DECL) {
               if (tree_protect_rights(d, &rid)) {
                  scope_apply_rights(s, rid);
                  return;
               }
            }
         }
      }
      const int ns = tree_stmts(block);
      for (int i = 0; i < ns; i++) {
         tree_t st = tree_stmt(block, i);
         if (tree_kind(st) == T_BLOCK)
            continue;
         if (tree_protect_rights(st, &rid)) {
            scope_apply_rights(s, rid);
            return;
         }
      }
   }

   if (parent != NULL && (parent->flags & SCOPE_F_PROTECTED)
       && !(parent->flags & SCOPE_F_CHILD_VISIBLE)) {
      scope_apply_rights(s, parent->protect_rights_id);
   }
}

bool scope_allows(const rt_scope_t *s, int vis, const char *member)
{
   if (s == NULL)
      return true;

   for (const rt_scope_t *anc = s->parent; anc != NULL; anc = anc->parent) {
      if ((anc->flags & SCOPE_F_PROTECTED)
          && !(anc->flags & SCOPE_F_CHILD_VISIBLE)
          && !protect_rights_allows(protect_get_rights(anc->protect_rights_id),
                                    (protect_vis_t)vis, NULL))
         return false;
   }

   if (s->flags & SCOPE_F_PROTECTED)
      return protect_rights_allows(protect_get_rights(s->protect_rights_id),
                                   (protect_vis_t)vis, member);

   return true;
}

rt_scope_t *create_scope(rt_model_t *m, tree_t block, rt_scope_t *parent)
{
   if (parent == NULL) {
      assert(m->top == NULL);
      assert(tree_kind(block) == T_ELAB);

      m->top = block;

      m->root = xcalloc(sizeof(rt_scope_t));
      m->root->kind        = SCOPE_ROOT;
      m->root->where       = block;
      m->root->privdata    = MPTR_INVALID;
      m->root->body_handle = JIT_HANDLE_INVALID;
      m->root->name        = lib_name(lib_work());

      return m->root;
   }
   else {
      rt_scope_t *s = xcalloc(sizeof(rt_scope_t));
      s->where       = block;
      s->kind        = SCOPE_INSTANCE;
      s->privdata    = mptr_new(m->mspace, "block privdata");
      s->body_handle = JIT_HANDLE_INVALID;
      s->parent      = parent;
      s->name        = ident_prefix(parent->name, tree_ident(block), '.');
      scope_init_protect(s, block, parent);

      APUSH(parent->children, s);

      hash_put(m->scopes, block, s);

      MODEL_ENTRY(m);

      TRACE("initialise scope %s", istr(s->name));

      model_thread_t *thread = model_thread(m);
      thread->active_scope = s;

      const bool vlog_wrapper = tree_decls(block) > 0
         && tree_kind(tree_decl(block, 0)) == T_HIER
         && tree_subkind(tree_decl(block, 0)) == T_VERILOG;

      ident_t unit_name = vlog_wrapper
         ? tree_ident(tree_decl(block, 0)) : s->name;

      mir_context_t *mc = jit_get_mir(m->jit);
      const leaf_desc_t *leaf = mir_get_leaf_desc(mc, unit_name);
      if (leaf != NULL) {
         void *parent_ctx = NULL;
         if (s->parent->kind != SCOPE_ROOT) {
            parent_ctx = *mptr_get(s->parent->privdata);
            if (parent_ctx == NULL) {
               m->force_stop = true;
               thread->active_scope = NULL;
               return s;
            }
         }

         rt_init_leaf_scope(m, s, mir_get_leaf_table(mc), leaf, parent_ctx);

         assert(thread->active_scope == s);
         thread->active_scope = NULL;
         return s;
      }

      jit_handle_t handle = jit_lazy_compile(m->jit, unit_name);
      if (handle == JIT_HANDLE_INVALID)
         fatal_trace("failed to compile %s", istr(unit_name));

      if (vlog_wrapper)
         jit_mark_run_once(m->jit, handle);

      jit_scalar_t result, context = { .pointer = NULL };
      jit_scalar_t p2 = { .integer = 0 };

      if (s->parent->kind != SCOPE_ROOT) {
         context.pointer = *mptr_get(s->parent->privdata);

         if (context.pointer == NULL) {
            // The parent could not be created so this cannot be either
            m->force_stop = true;
            thread->active_scope = NULL;
            return s;
         }
      }

      tlab_t tlab = jit_null_tlab(m->jit);

      if (jit_fastcall(m->jit, handle, &result, context, p2, &tlab)) {
         *mptr_get(s->privdata) = result.pointer;
         if (result.pointer != NULL)
            hash_put(m->ctx_scopes, result.pointer, s);
      }
      else {
         // A fatal diagnostic inside a composite signal or package
         // initialiser unwinds past x_pop_scope, leaving nested scopes
         // active on the thread stack.
         while (thread->active_scope != NULL && thread->active_scope != s) {
            rt_scope_t *pop = thread->active_scope;
            rt_scope_t *old = pop->parent;
            thread->active_scope = old;
            if (pop->kind == SCOPE_PACKAGE)
               pop->parent = m->root;
            if (pop->parent != NULL)
               APUSH(pop->parent->children, pop);
            else
               cleanup_scope(m, pop);
         }
         m->force_stop = true;
      }

      if (vlog_wrapper)
         jit_release_run_once(m->jit, handle, !m->preserve_mir);

      assert(thread->active_scope == s);
      thread->active_scope = NULL;
      return s;
   }
}

static void *island_init_noop(jit_scalar_t *args, void *arg)
{
   return NULL;
}

void model_run_island_init(rt_model_t *m, rt_scope_t *s, vcode_unit_t thunk)
{
   if (thunk == NULL)
      return;

   void *ctx = (s != NULL) ? *mptr_get(s->privdata) : NULL;
   if (ctx != NULL) {
      MODEL_ENTRY(m);
      model_thread_t *thread = model_thread(m);
      rt_scope_t *saved = thread->active_scope;
      thread->active_scope = s;
      jit_call_thunk(m->jit, thunk, ctx, island_init_noop, NULL);
      thread->active_scope = saved;
   }
   vcode_unit_unref(thunk);
}

static bool scope_is_cutout(rt_scope_t *s, rt_scope_t **cuts, unsigned n)
{
   for (unsigned i = 0; i < n; i++)
      if (cuts[i] != NULL && cuts[i] == s)
         return true;
   return false;
}

static void proc_clk_visit_cb(tree_t t, void *ctx)
{
   bool *is_clk = ctx;
   if (*is_clk)
      return;
   switch (tree_kind(t)) {
   case T_ATTR_REF:
      if (tree_subkind(t) == ATTR_EVENT)
         *is_clk = true;
      break;
   case T_FCALL: {
      if (!tree_has_ref(t))
         break;
      tree_t ref = tree_ref(t);
      if (ref != NULL) {
         ident_t id = tree_ident(ref);
         const char *s = istr(id);
         if (strcasecmp(s, "RISING_EDGE") == 0
             || strcasecmp(s, "FALLING_EDGE") == 0)
            *is_clk = true;
      }
      break;
   }
   default:
      break;
   }
}

static inline bool proc_is_vhdl_clocked(rt_proc_t *p)
{
   if (p->where == NULL || tree_kind(p->where) != T_PROCESS)
      return false;
   if (unlikely(!p->vhdl_clk_known)) {
      bool is_clk = false;
      tree_visit(p->where, proc_clk_visit_cb, &is_clk);
      p->vhdl_is_clk = is_clk ? 1 : 0;
      p->vhdl_clk_known = 1;
   }
   return p->vhdl_is_clk != 0;
}

static inline bool proc_is_vhdl_port_conv(tree_t where)
{
   if (where == NULL)
      return false;
   if (tree_kind(where) == T_PARAM)
      return true;
   if (tree_kind(where) == T_VERILOG
       && vlog_kind(tree_vlog(where)) == V_PORT_MAP)
      return true;
   return false;
}

static void attach_vhdl_mute_scope(rt_scope_t *s, rt_scope_t *root_scope,
                                   uint8_t *flag, rt_scope_t **cuts,
                                   unsigned n_cuts, tree_t *obs, unsigned n_obs)
{
   if (s == NULL || scope_is_cutout(s, cuts, n_cuts)
       || vhdl_core_block_is_cutout(s->where)) {
      if (s != NULL)
         s->vhdl_core_mute = NULL;
      return;
   }
   s->vhdl_core_mute = flag;
   bool is_cutout_shell = false;
   if (s != root_scope) {
      for (int i = 0; i < s->children.count; i++) {
         rt_scope_t *ch = s->children.items[i];
         if (ch != NULL && (scope_is_cutout(ch, cuts, n_cuts)
                            || vhdl_core_block_is_cutout(ch->where))) {
            is_cutout_shell = true;
            break;
         }
      }
   }
   if (n_obs > 0 && s->vhdl_obs_procs == NULL) {
      s->vhdl_obs_procs = hset_new(4);
      for (unsigned k = 0; k < n_obs; k++)
         hset_insert(s->vhdl_obs_procs, obs[k]);
   }
   for (int i = 0; i < s->procs.count; i++) {
      rt_proc_t *p = s->procs.items[i];
      bool is_obs = vhdl_core_proc_is_observer(p->where)
         || ((s == root_scope || is_cutout_shell)
             && proc_is_vhdl_port_conv(p->where));
      for (unsigned k = 0; k < n_obs && !is_obs; k++)
         if (p->where == obs[k]) {
            is_obs = true;
            break;
         }
      if (!is_obs) {
         p->vhdl_core_mute = flag;
      }
   }
   for (int i = 0; i < s->children.count; i++)
      attach_vhdl_mute_scope(s->children.items[i], root_scope, flag, cuts,
                             n_cuts, obs, n_obs);
}

void rt_model_attach_vhdl_mute(rt_model_t *m, rt_scope_t *root_scope,
                               uint8_t *flag, rt_scope_t **cutout_scopes,
                               unsigned n_cutouts, tree_t *obs_procs,
                               unsigned n_obs)
{
   if (m == NULL || root_scope == NULL || flag == NULL)
      return;
   attach_vhdl_mute_scope(root_scope, root_scope, flag, cutout_scopes,
                          n_cutouts, obs_procs, n_obs);
}

rt_scope_t *find_scope(rt_model_t *m, tree_t container)
{
   return hash_get(m->scopes, container);
}

rt_scope_t *find_scope_by_context(rt_model_t *m, void *ctx)
{
   return ctx != NULL ? hash_get(m->ctx_scopes, ctx) : NULL;
}

rt_scope_t *root_scope(rt_model_t *m)
{
   return m->root;
}

rt_scope_t *child_scope(rt_scope_t *scope, tree_t decl)
{
   for (int i = 0; i < scope->children.count; i++) {
      rt_scope_t *s = scope->children.items[i];
      if (s->where == decl)
         return s;
   }

   return NULL;
}

rt_scope_t *child_scope_at(rt_scope_t *scope, int index)
{
   return AGET(scope->children, index);
}

const void *signal_value(rt_signal_t *s)
{
   if (unlikely(s->shared.flags & SIG_F_ISLAND)) {
      rt_model_t *m = get_model_or_null();
      if (m != NULL)
         rt_island_sync_if_unobserved(m, s);
   }
   return s->shared.data;
}

const void *signal_last_value(rt_signal_t *s)
{
   if (unlikely(s->shared.flags & SIG_F_ISLAND)) {
      rt_model_t *m = get_model_or_null();
      if (m != NULL)
         rt_island_mem_unrelease(m, s);
   }
   return s->shared.data + s->shared.size;
}

uint8_t signal_size(rt_signal_t *s)
{
   return s->nexus.size;
}

uint32_t signal_width(rt_signal_t *s)
{
   if (s->shared.flags & SIG_F_PACKED)
      return s->bit_width;

   return s->shared.size / s->nexus.size;
}

size_t signal_expand(rt_signal_t *s, uint64_t *buf, size_t max)
{
   if (unlikely(s->shared.flags & SIG_F_ISLAND)) {
      rt_model_t *m = get_model_or_null();
      if (m != NULL)
         rt_island_sync_if_unobserved(m, s);
   }
   return signal_expand_observed(s, buf, max);
}

size_t signal_expand_observed(rt_signal_t *s, uint64_t *buf, size_t max)
{
   if (s->shared.flags & SIG_F_PACKED) {
      const uint32_t total = s->bit_width;
      const int nwords = (total + 63) / 64;
      const uint64_t *abits = (const uint64_t *)s->shared.data;
      const uint64_t *bbits = (s->shared.flags & SIG_F_PACKED4)
         ? abits + nwords : NULL;
      for (uint32_t i = 0; i < max && i < total; i++) {
         const uint32_t bit = total - 1 - i;
         const uint64_t a = (abits[bit / 64] >> (bit % 64)) & 1;
         const uint64_t b = bbits ? ((bbits[bit / 64] >> (bit % 64)) & 1) : 0;
         buf[i] = (b << 1) | a;
      }
      return total;
   }

   const size_t total = s->shared.size / s->nexus.size;

#define SIGNAL_READ_EXPAND_U64(type) do {                               \
      const type *sp = (type *)s->shared.data;                          \
      for (int i = 0; i < max && i < total; i++)                        \
         buf[i] = sp[i];                                                \
   } while (0)

   FOR_ALL_SIZES(s->nexus.size, SIGNAL_READ_EXPAND_U64);

   return total;
}

static inline void set_pending(rt_wakeable_t *wake)
{
   assert(!wake->pending);
   assert(!wake->delayed);
   wake->pending = true;
}

typedef struct {
   rt_proc_t *proc;
   uint64_t   when;
} stale_event_t;

// Timed wake ups of processes which were interrupted and must be ignored
static A(stale_event_t) stale_events = AINIT;

static bool stale_event_pop(rt_proc_t *proc, uint64_t when)
{
   for (int i = 0; i < stale_events.count; i++) {
      if (stale_events.items[i].proc == proc
          && stale_events.items[i].when == when) {
         stale_events.items[i] = stale_events.items[--stale_events.count];
         return true;
      }
   }

   return false;
}

static void deltaq_insert_proc(rt_model_t *m, uint64_t delta, rt_proc_t *proc)
{
   if (delta == 0) {
      set_pending(&proc->wakeable);
      deferq_do(&m->procq, async_run_process, proc);
      m->quiet.next_is_delta = true;
   }
   else {
      assert(!proc->wakeable.delayed);
      proc->wakeable.delayed = true;
      proc->wake_at = m->now + delta;

      void *e = tag_pointer(proc, EVENT_PROCESS);
      if (tree_kind(proc->where) == T_VERILOG)
         heap_insert_ordered(m->eventq_heap, m->now + delta, e);
      else
         heap_insert(m->eventq_heap, m->now + delta, e);
   }
}

static void deltaq_insert_driver(rt_model_t *m, uint64_t delta,
                                 rt_source_t *source)
{
   if (delta == 0) {
      deferq_do(&m->driverq, async_update_driver, source);
      m->quiet.next_is_delta = true;
   }
   else {
      void *e = tag_pointer(source, EVENT_DRIVER);
      heap_insert(m->eventq_heap, m->now + delta, e);
   }
}

static void deltaq_insert_pseudo_source(rt_model_t *m, uint64_t delta,
                                        rt_source_t *src, bool nonblock)
{
   if (delta == 0) {
      deferq_do(&m->driverq, async_pseudo_source, src);
      m->quiet.next_is_delta = true;
   }
   else {
      void *e = tag_pointer(src, nonblock ? EVENT_NONBLOCK : EVENT_PSEUDO);
      heap_insert(m->eventq_heap, m->now + delta, e);
   }
}

static void reset_process_state(rt_model_t *m, rt_proc_t *proc)
{
   TRACE("reset process %s", istr(proc->name));

   assert(proc->tlab == NULL);
   assert(model_thread(m)->tlab == NULL);   // Not used during reset

   model_thread_t *thread = model_thread(m);
   thread->active_obj = &(proc->wakeable);
   thread->active_scope = proc->scope;

   if (proc->closure.args[0].pointer == NULL)
      proc->closure.args[0].pointer = *mptr_get(proc->scope->privdata);

   jit_scalar_t state = { .pointer = NULL }, result;

   tlab_t tlab = jit_null_tlab(m->jit);

   if (jit_call_closure(m->jit, &proc->closure, &result, state, &tlab)) {
      *mptr_get(proc->privdata) = result.pointer;
      if (unlikely(proc->verilog) && unlikely(!proc->signal_only_known)) {
         proc->signal_only = !proc->wakeable.forked && proc->task == NULL
            && jit_func_signal_only(m->jit, proc->closure.handle);
         proc->signal_only_known = 1;
      }
   }
   else
      m->force_stop = true;

   thread->active_obj = NULL;
   thread->active_scope = NULL;
}

static void reset_process(rt_model_t *m, rt_proc_t *proc)
{
   proc->create_seq = ++(m->proc_seq);   // The order processes start

   reset_process_state(m, proc);

   // Schedule the process to run immediately
   deferq_t *dq = proc->wakeable.reschedule ? &m->reschedq : &m->procq;
   if (proc->wakeable.reactive && !proc->wakeable.forked) {
      // The initial procedures of a program start in the Reactive region
      dq = &m->reactiveq;
      proc->wake_iter = m->iteration;
   }
   deferq_do(dq, async_run_process, proc);
   set_pending(&proc->wakeable);
}

static void reset_property(rt_model_t *m, rt_prop_t *prop)
{
   TRACE("reset property %s", istr(prop->name));

   assert(model_thread(m)->tlab == NULL);   // Not used during reset

   model_thread_t *thread = model_thread(m);
   thread->active_obj = &(prop->wakeable);
   thread->active_scope = prop->scope;

   tlab_t tlab = jit_null_tlab(m->jit);

   jit_scalar_t args[] = {
      { .pointer = NULL },
      { .pointer = *mptr_get(prop->scope->privdata) },
      { .integer = -1 },
   }, results[2];

   if (jit_vfastcall(m->jit, prop->handle, args, ARRAY_LEN(args),
                     results, ARRAY_LEN(results), &tlab))
      *mptr_get(prop->privdata) = results[0].pointer;
   else
      m->force_stop = true;

   TRACE("needs %"PRIi64" state bits", results[1].integer);

   mask_init(&prop->state, results[1].integer);
   mask_init(&prop->newstate, results[1].integer);

   mask_set(&prop->state, 0);
   mask_set(&prop->state, results[1].integer - 1);   // Update prev() variables

   thread->active_obj = NULL;
   thread->active_scope = NULL;
}

#define SV_POLL_HAS_SIG   (1 << 0)
#define SV_POLL_HAS_DEFER (1 << 1)

// Processes waiting for a condition on state which is not a signal
typedef struct {
   rt_proc_t  *proc;
   const void *ptr0;
   uint64_t    snap0;
   uint64_t    snap1;
   uint8_t     sz0;
   uint8_t     flags;
   uint16_t    count;
} sv_watch_poller_t;

typedef struct {
   rt_proc_t **procs;
   uint32_t    count;
   uint32_t    cap;
   uint64_t    dirty_gen;
} sv_sig_subs_t;

static A(rt_proc_t *)        sv_pollers = AINIT;
static A(sv_watch_poller_t)  sv_watched_mem = AINIT;
static A(rt_proc_t *)        sv_watched_sig_only = AINIT;
static A(rt_proc_t *)        sv_watched_defer = AINIT;
static A(rt_proc_t *)        sv_sig_dirty_q = AINIT;
static A(rt_proc_t *)        sv_wake_buf = AINIT;
static hash_t               *sv_sig_subs = NULL;
static unsigned              sv_watched_sig_total = 0;
static uint64_t              sv_sig_dirty_gen = 1;
static unsigned              sv_pollers_woken = 0;
static unsigned              sv_pollers_kept = 0;
static unsigned              sv_pollers_fired = 0;
static unsigned              sv_procs_run = 0;
static unsigned              sv_suspended_tasks = 0;
static unsigned              sv_pending_defers = 0;

static bool sv_proc_finished(const rt_proc_t *proc);
static bool sv_task_has_pending_defers(const rt_proc_t *p);

// Forked processes which have finished and may be freed
static A(rt_proc_t *) sv_reap = AINIT;
static unsigned       sv_reap_next = 256;

static void sv_reap_procs(rt_model_t *m);

// A process handle is an index into this table so that the process can be
// freed once it has finished while old handles stay valid
typedef struct {
   sv_task_t *task;
   bool       killed;
} sv_handle_t;

static A(sv_handle_t) sv_handles = AINIT;

static void note_wait(rt_model_t *m, rt_proc_t *proc);

#define SV_WATCH_INLINE 8
#define SV_WATCH_BYTES  32

typedef struct {
   const void  *ptr;
   rt_signal_t *sig;
   unsigned     size;
   bool         is_sig;
   union {
      uint8_t  snap[SV_WATCH_BYTES];
      uint8_t *ext;
   };
} sv_watch_item_t;

typedef struct _sv_watch {
   unsigned         count;
   unsigned         max;
   uint8_t          has_sig : 1;
   uint8_t          has_mem : 1;
   uint8_t          in_watched : 1;
   uint8_t          in_dirty_q : 1;
   uint8_t          has_defer : 1;
   uint8_t          sz0;
   uint32_t         list_idx;
   uint32_t         defer_idx;
   uint32_t         dirty_idx;
   const void      *ptr0;
   uint64_t         snap0;
   uint64_t         snap1;
   sv_watch_item_t *items;
   sv_watch_item_t  inline_items[SV_WATCH_INLINE];
} sv_watch_t;

// Memory read by a condition the process polls, collected until it waits
static sv_watch_t sv_watch_pending;
static bool       sv_watch_never = false;

static void sv_watch_clear(sv_watch_t *w)
{
   if (w == NULL)
      return;

   for (unsigned i = 0; i < w->count; i++) {
      if (w->items[i].size > SV_WATCH_BYTES)
         free(w->items[i].ext);
   }
   w->count = 0;
   w->has_sig = 0;
   w->has_mem = 0;
   w->in_watched = 0;
   w->in_dirty_q = 0;
   w->has_defer = 0;
   w->sz0 = 0;
}

static void sv_watch_free(sv_watch_t *w)
{
   if (w == NULL)
      return;

   sv_watch_clear(w);
   if (w->items != NULL && w->items != w->inline_items)
      free(w->items);
   free(w);
}

static inline bool sv_watch_item_eq(const void *a, const void *b, unsigned sz)
{
   switch (sz) {
   case 1:
      return *(const uint8_t *)a == *(const uint8_t *)b;
   case 2:
      {
         uint16_t x, y;
         memcpy(&x, a, 2);
         memcpy(&y, b, 2);
         return x == y;
      }
   case 4:
      {
         uint32_t x, y;
         memcpy(&x, a, 4);
         memcpy(&y, b, 4);
         return x == y;
      }
   case 8:
      {
         uint64_t x, y;
         memcpy(&x, a, 8);
         memcpy(&y, b, 8);
         return x == y;
      }
   case 16:
      {
         uint64_t x0, x1, y0, y1;
         memcpy(&x0, a, 8);
         memcpy(&x1, (const uint8_t *)a + 8, 8);
         memcpy(&y0, b, 8);
         memcpy(&y1, (const uint8_t *)b + 8, 8);
         return ((x0 ^ y0) | (x1 ^ y1)) == 0;
      }
   case 24:
      {
         uint64_t x0, x1, x2, y0, y1, y2;
         memcpy(&x0, a, 8);
         memcpy(&x1, (const uint8_t *)a + 8, 8);
         memcpy(&x2, (const uint8_t *)a + 16, 8);
         memcpy(&y0, b, 8);
         memcpy(&y1, (const uint8_t *)b + 8, 8);
         memcpy(&y2, (const uint8_t *)b + 16, 8);
         return ((x0 ^ y0) | (x1 ^ y1) | (x2 ^ y2)) == 0;
      }
   default:
      return memcmp(a, b, sz) == 0;
   }
}

static inline bool sv_watch_item_unchanged(const sv_watch_item_t *item)
{
   const void *snap = item->size <= SV_WATCH_BYTES ? item->snap : item->ext;
   return sv_watch_item_eq(item->ptr, snap, item->size);
}

static inline bool sv_watch_unchanged(const sv_watch_t *w)
{
   for (unsigned i = 0; i < w->count; i++) {
      if (!sv_watch_item_unchanged(&w->items[i]))
         return false;
   }

   return true;
}

static inline bool sv_inline_eq_val(const void *ptr, uint64_t snap0,
                                    uint64_t snap1, uint8_t sz)
{
   switch (sz) {
   case 1:
      return *(const uint8_t *)ptr == (uint8_t)snap0;
   case 2:
      {
         uint16_t x;
         memcpy(&x, ptr, 2);
         return x == (uint16_t)snap0;
      }
   case 4:
      {
         uint32_t x;
         memcpy(&x, ptr, 4);
         return x == (uint32_t)snap0;
      }
   case 8:
      {
         uint64_t x;
         memcpy(&x, ptr, 8);
         return x == snap0;
      }
   case 16:
      {
         uint64_t x0, x1;
         memcpy(&x0, ptr, 8);
         memcpy(&x1, (const uint8_t *)ptr + 8, 8);
         return ((x0 ^ snap0) | (x1 ^ snap1)) == 0;
      }
   default:
      return false;
   }
}

static inline bool sv_poller_inline_eq(const sv_watch_poller_t *e)
{
   return sv_inline_eq_val(e->ptr0, e->snap0, e->snap1, e->sz0);
}

static inline bool sv_watch_fast_unchanged(const sv_watch_t *w)
{
   if (likely(w->sz0 != 0)) {
      if (!sv_inline_eq_val(w->ptr0, w->snap0, w->snap1, w->sz0))
         return false;
      for (unsigned j = 1; j < w->count; j++) {
         if (!sv_watch_item_unchanged(&w->items[j]))
            return false;
      }
      return true;
   }

   return sv_watch_unchanged(w);
}

static void sv_sig_subscribe(rt_signal_t *sig, rt_proc_t *proc)
{
   if (unlikely(sv_sig_subs == NULL))
      sv_sig_subs = hash_new(64);

   sv_sig_subs_t *subs = hash_get(sv_sig_subs, sig);
   if (subs == NULL) {
      subs = xcalloc(sizeof(sv_sig_subs_t));
      subs->cap = 4;
      subs->procs = xmalloc_array(subs->cap, sizeof(rt_proc_t *));
      hash_put(sv_sig_subs, sig, subs);
   }
   else if (subs->count == subs->cap) {
      subs->cap *= 2;
      subs->procs = xrealloc_array(subs->procs, subs->cap,
                                   sizeof(rt_proc_t *));
   }

   subs->procs[subs->count++] = proc;
   subs->dirty_gen = 0;
}

static void sv_sig_unsubscribe(rt_signal_t *sig, rt_proc_t *proc)
{
   if (unlikely(sv_sig_subs == NULL))
      return;

   sv_sig_subs_t *subs = hash_get(sv_sig_subs, sig);
   if (subs == NULL)
      return;

   for (uint32_t i = subs->count; i > 0; i--) {
      if (subs->procs[i - 1] == proc) {
         subs->procs[i - 1] = subs->procs[--subs->count];
         return;
      }
   }
}

static void sv_poll_notify_sig_slow(rt_signal_t *s)
{
   if (unlikely(sv_sig_subs == NULL))
      return;

   sv_sig_subs_t *subs = hash_get(sv_sig_subs, s);
   if (subs == NULL || subs->count == 0
       || subs->dirty_gen == sv_sig_dirty_gen)
      return;

   subs->dirty_gen = sv_sig_dirty_gen;

   for (uint32_t i = 0; i < subs->count; i++) {
      rt_proc_t *p = subs->procs[i];
      sv_watch_t *w = p->watch;
      if (!w->in_dirty_q) {
         w->in_dirty_q = 1;
         w->dirty_idx = sv_sig_dirty_q.count;
         APUSH(sv_sig_dirty_q, p);
      }
   }
}

static inline void sv_poll_notify_sig(rt_signal_t *s)
{
   if (unlikely(sv_watched_sig_total > 0)
       && (s->shared.flags & SIG_F_POLL_WATCHED))
      sv_poll_notify_sig_slow(s);
}

static inline void sv_watch_poller_push(rt_proc_t *proc)
{
   sv_watch_t *w = proc->watch;
   const rt_wakeable_t *obj = &(proc->wakeable);
   if (unlikely(w == NULL || w->count == 0
                || (obj->forked && obj->zombie)
                || obj->interrupted || obj->pending
                || obj->trigger != NULL)) {
      APUSH(sv_pollers, proc);
      return;
   }

   assert(!w->in_watched);
   assert(!w->in_dirty_q);

   const unsigned sz0 = w->items[0].size;
   if (sz0 == 1 || sz0 == 2 || sz0 == 4 || sz0 == 8) {
      w->ptr0 = w->items[0].ptr;
      w->sz0  = sz0;
      memcpy(&w->snap0, w->items[0].snap, sz0);
   }
   else if (sz0 == 16) {
      w->ptr0 = w->items[0].ptr;
      w->sz0  = 16;
      memcpy(&w->snap0, w->items[0].snap, 8);
      memcpy(&w->snap1, w->items[0].snap + 8, 8);
   }
   else
      w->sz0 = 0;

   w->in_watched = 1;
   w->in_dirty_q = 0;

   const bool has_defer = sv_task_has_pending_defers(proc);
   w->has_defer = has_defer ? 1 : 0;
   if (unlikely(has_defer)) {
      w->defer_idx = sv_watched_defer.count;
      APUSH(sv_watched_defer, proc);
   }

   if (w->has_sig) {
      for (unsigned i = 0; i < w->count; i++) {
         rt_signal_t *sig = w->items[i].sig;
         if (sig == NULL)
            continue;
         bool dup = false;
         for (unsigned j = 0; j < i; j++) {
            if (w->items[j].sig == sig) {
               dup = true;
               break;
            }
         }
         if (!dup)
            sv_sig_subscribe(sig, proc);
      }
      sv_watched_sig_total++;
   }

   if (unlikely(sv_task_is_suspended(proc)))
      get_model()->sv_poll_susp_dirty = true;

   if (w->has_mem) {
      sv_watch_poller_t e = {
         .proc  = proc,
         .ptr0  = w->ptr0,
         .snap0 = w->snap0,
         .snap1 = w->snap1,
         .sz0   = w->sz0,
         .flags = (w->has_sig ? SV_POLL_HAS_SIG : 0)
            | (has_defer ? SV_POLL_HAS_DEFER : 0),
         .count = MIN(w->count, UINT16_MAX),
      };
      w->list_idx = sv_watched_mem.count;
      APUSH(sv_watched_mem, e);
   }
   else {
      assert(w->has_sig);
      w->list_idx = sv_watched_sig_only.count;
      APUSH(sv_watched_sig_only, proc);
   }
}

static void sv_watch_poller_unlink(rt_proc_t *proc)
{
   sv_watch_t *w = proc->watch;
   assert(w != NULL && w->in_watched);

   w->in_watched = 0;

   if (w->in_dirty_q) {
      const uint32_t idx = w->dirty_idx;
      assert(idx < sv_sig_dirty_q.count && sv_sig_dirty_q.items[idx] == proc);
      rt_proc_t *last = sv_sig_dirty_q.items[--sv_sig_dirty_q.count];
      if (idx < sv_sig_dirty_q.count) {
         sv_sig_dirty_q.items[idx] = last;
         last->watch->dirty_idx = idx;
      }
      w->in_dirty_q = 0;
   }

   if (w->has_defer) {
      const uint32_t idx = w->defer_idx;
      assert(idx < sv_watched_defer.count && sv_watched_defer.items[idx] == proc);
      rt_proc_t *last = sv_watched_defer.items[--sv_watched_defer.count];
      if (idx < sv_watched_defer.count) {
         sv_watched_defer.items[idx] = last;
         last->watch->defer_idx = idx;
      }
      w->has_defer = 0;
   }

   if (w->has_mem) {
      const uint32_t idx = w->list_idx;
      assert(idx < sv_watched_mem.count && sv_watched_mem.items[idx].proc == proc);
      const sv_watch_poller_t last = sv_watched_mem.items[--sv_watched_mem.count];
      if (idx < sv_watched_mem.count) {
         sv_watched_mem.items[idx] = last;
         last.proc->watch->list_idx = idx;
      }
   }
   else {
      const uint32_t idx = w->list_idx;
      assert(idx < sv_watched_sig_only.count
             && sv_watched_sig_only.items[idx] == proc);
      rt_proc_t *last = sv_watched_sig_only.items[--sv_watched_sig_only.count];
      if (idx < sv_watched_sig_only.count) {
         sv_watched_sig_only.items[idx] = last;
         last->watch->list_idx = idx;
      }
   }

   if (w->has_sig) {
      for (unsigned i = 0; i < w->count; i++) {
         rt_signal_t *sig = w->items[i].sig;
         if (sig == NULL)
            continue;
         bool dup = false;
         for (unsigned j = 0; j < i; j++) {
            if (w->items[j].sig == sig) {
               dup = true;
               break;
            }
         }
         if (!dup)
            sv_sig_unsubscribe(sig, proc);
      }
      assert(sv_watched_sig_total > 0);
      sv_watched_sig_total--;
   }
}

static void sv_poller_remove(rt_proc_t *proc)
{
   if (proc->watch != NULL && proc->watch->in_watched) {
      sv_watch_poller_unlink(proc);
      return;
   }

   for (int i = 0; i < sv_pollers.count; i++) {
      if (sv_pollers.items[i] == proc) {
         sv_pollers.items[i] = sv_pollers.items[--sv_pollers.count];
         return;
      }
   }
}

static void flush_deferred(rt_model_t *m);

static void run_process_inner(rt_model_t *m, rt_proc_t *proc)
{
   TRACE("run %sprocess %s", *mptr_get(proc->privdata) ? "" :  "stateless ",
         istr(proc->name));

   rt_wakeable_t *obj = &(proc->wakeable);

   if (unlikely(proc->vhdl_core_mute != NULL && *proc->vhdl_core_mute)) {
      if (!proc->vhdl_skip_queued) {
         proc->vhdl_skip_queued = 1;
         APUSH(m->vhdl_skipped_procs, proc);
      }
      return;   // Mode-B process muted while a VHDL core region owns it
   }

   if (unlikely(obj->forked && obj->zombie))
      return;   // Disabled by disable fork

   const bool was_interrupted = obj->interrupted;
   if (unlikely(was_interrupted))
      obj->interrupted = false;
   else if (obj->trigger != NULL && !run_trigger(m, obj->trigger))
      return;   // Filtered

   if (unlikely(proc->task != NULL) && sv_task_hold(proc))
      return;   // Runs once it is resumed

   if (unlikely(proc->poll_wake)) {
      proc->poll_wake = 0;

      // A poll of a condition that reads only memory which has not changed
      // since the process began waiting would find the same value and wait
      // again, so do that without running the process
      const sv_watch_t *w = proc->watch;
      if (w != NULL && w->count > 0 && !was_interrupted
          && sv_watch_unchanged(w)) {
         sv_procs_run++;
         if (unlikely(sv_pending_defers > 0) && proc->task != NULL)
            sv_task_note_skipped_poll(proc);

         note_wait(m, proc);
         sv_watch_poller_push(proc);
         return;
      }
   }

   if (unlikely(m->has_verilog))
      sv_procs_run++;

   if (unlikely(proc->task != NULL))
      sv_task_note_run(proc);

   if (unlikely(sv_unique_pending > 0))
      sv_unique_flush_proc(proc);

   // The output of a Verilog process may depend on what another one
   // wrote before it in the same step: written now, it keeps its order
   if (unlikely(rorder_sv_pending > 0) && proc->verilog)
      rorder_flush_window();

   model_thread_t *thread = model_thread(m);
   assert(thread->tlab != NULL);
   assert(thread->tlab->alloc == 0);

   thread->active_obj = obj;
   thread->active_scope = proc->scope;

   // Stateless processes have NULL privdata so pass a dummy pointer
   // value in so it can be distinguished from a reset
   jit_scalar_t state = {
      .pointer = *mptr_get(proc->privdata) ?: (void *)-1
   };
   jit_scalar_t result;

   const bool is_verilog = unlikely(proc->verilog);
   const uint64_t wait_seq = is_verilog ? proc->wait_seq : 0;

   tlab_t *tlab = proc->tlab ?: thread->tlab;
   assert(tlab->mem_dirty == 0);

   if (is_verilog && unlikely(!proc->signal_only_known)) {
      tlab->mem_dirty = 0;
      m->sv_poll_mem_dirty = true;
   }

   if (likely(thread->jit_guarded))
      jit_call_closure_guarded(m->jit, &proc->closure, &result, state, tlab);
   else if (!jit_call_closure(m->jit, &proc->closure, &result, state, tlab))
      m->force_stop = true;

   if (is_verilog) {
      if (unlikely(!proc->signal_only_known)) {
         proc->signal_only = !proc->wakeable.forked
            && jit_func_signal_only(m->jit, proc->closure.handle);
         proc->signal_only_known = 1;
         if (!proc->signal_only)
            m->sv_poll_mem_dirty = true;
         tlab->mem_dirty = 0;
      }
      else if (!proc->signal_only && tlab->mem_dirty) {
         m->sv_poll_mem_dirty = true;
         tlab->mem_dirty = 0;
      }

      proc->ended = !obj->forked && !obj->delayed
         && proc->wait_seq == wait_seq
         && (proc->task == NULL || sv_proc_finished(proc));
   }
   else
      tlab->mem_dirty = 0;

   if (proc->tlab != NULL && result.pointer == NULL) {
      tlab_release(m->jit, proc->tlab);
      proc->tlab = NULL;
   }
   else if (proc->tlab == NULL && result.pointer != NULL) {
      TRACE("claiming TLAB for private use (used %u/%u)",
            thread->tlab->alloc, thread->tlab->limit);
      proc->tlab = thread->tlab;
      thread->tlab = model_tlab_acquire(m);
   }
   else if (proc->tlab == NULL)
      tlab_reset(thread->tlab);   // All data inside the TLAB is dead

   if (proc->tlab != NULL && proc->wakeable.forked && sv_proc_finished(proc)) {
      // A forked process that has finished never runs again
      tlab_release(m->jit, proc->tlab);
      proc->tlab = NULL;
   }

   thread->active_obj = NULL;
   thread->active_scope = NULL;

   if (unlikely(m->ndeferred > 0))
      flush_deferred(m);
}

__attribute__((noinline, cold))
static void run_process_hooked(rt_model_t *m, rt_proc_t *proc)
{
   if (m->s0_stats != NULL)
      s0_stats_count_proc(m->s0_stats, proc);

   if (!mtp.on) {
      run_process_inner(m, proc);
      return;
   }

   const mtp_phase_t ph = mtp_classify_proc(proc);
   const mtp_phase_t prev = mtp_enter(ph);
   mtp.runs[ph]++;
   mtp.cycle_procs++;
   run_process_inner(m, proc);
   MTP_LEAVE(prev);
}

static inline void run_process(rt_model_t *m, rt_proc_t *proc)
{
   if (likely(!proc_run_hook))
      run_process_inner(m, proc);
   else
      run_process_hooked(m, proc);
}

static bool tree_precedes(tree_t a, tree_t b)
{
   const loc_t *al = tree_loc(a), *bl = tree_loc(b);
   if (loc_invalid_p(al) || loc_invalid_p(bl) || al->file_ref != bl->file_ref)
      return true;
   else if (al->first_line != bl->first_line)
      return al->first_line < bl->first_line;
   else
      return al->first_column <= bl->first_column;   // Same place: a macro
}

static void reset_fused_process(rt_model_t *m, rt_scope_t *s, tree_t t)
{
   // A process fused into an RTL island takes its place in the start
   // order, which orders the output of processes (see rorder.c), under
   // the name the stack trace of a report in the island gives it

   LOCAL_TEXT_BUF tb = tb_new();
   get_path_name(s, tb);
   tb_append(tb, ':');
   tb_istr(tb, ident_downcase(tree_ident(t)));

   if (fused_keys == NULL)
      store_release(&fused_keys, hash_new(64));

   const uintptr_t key = ++(m->proc_seq);
   hash_put(fused_keys, ident_new(tb_get(tb)), (void *)key);
}

static void reset_scope(rt_model_t *m, rt_scope_t *s)
{
   // Processes start in the order of their declarations in the source
   // text, those of an instance or a generate block at the place where it
   // is declared.  IEEE 1800-2017 4.7 leaves this order unspecified

   tree_t *fused LOCAL = NULL;
   int nfused = 0, fi = 0;
   if (m->has_fused && s->kind == SCOPE_INSTANCE) {
      const int nstmts = tree_stmts(s->where);
      for (int i = 0; i < nstmts; i++) {
         tree_t t = tree_stmt(s->where, i);
         if (tree_kind(t) != T_PROCESS)
            continue;
         else if (!jit_is_fused_proc(m->jit, ident_prefix(s->name,
                                                          tree_ident(t), '.')))
            continue;
         if (fused == NULL)
            fused = xmalloc_array(nstmts, sizeof(tree_t));
         fused[nfused++] = t;
      }
   }

   int pi = 0, ci = 0;
   for (;;) {
      // The next process in declaration order, fused or not
      tree_t next = NULL;
      bool is_fused = false;
      if (fi < nfused && (pi == s->procs.count
                          || tree_precedes(fused[fi],
                                           s->procs.items[pi]->where))) {
         next = fused[fi];
         is_fused = true;
      }
      else if (pi < s->procs.count)
         next = s->procs.items[pi]->where;
      else
         break;

      if (ci < s->children.count
          && tree_precedes(s->children.items[ci]->where, next))
         reset_scope(m, s->children.items[ci++]);
      else if (is_fused)
         reset_fused_process(m, s, fused[fi++]);
      else {
         rt_proc_t *p = s->procs.items[pi++];
         if (p->comb && p->verilog)
            APUSH(m->comb_late, p);   // IEEE 1800-2017 9.2.2.2
         else
            reset_process(m, p);
      }
   }

   for (; ci < s->children.count; ci++)
      reset_scope(m, s->children.items[ci]);

   for (int i = 0; i < s->properties.count; i++)
      reset_property(m, s->properties.items[i]);
}

static res_memo_t *memo_resolution_fn(rt_model_t *m, rt_signal_t *signal,
                                      ffi_closure_t *closure, int32_t nlits,
                                      res_flags_t flags)
{
   // Optimise some common resolution functions by memoising them

   res_memo_t *memo = ihash_get(m->res_memo, closure->handle);
   if (memo != NULL)
      return memo;

   memo = static_alloc(m, sizeof(res_memo_t));
   memo->flags = flags;

   assert(closure->nargs == 1);
   ffi_copy_closure(&memo->closure, closure);

   ihash_put(m->res_memo, memo->closure.handle, memo);

   if (flags & R_BLOB) {
      // The function resolves whole values of this many elements
      memo->blobsz = MAX(nlits, 1);
      return memo;
   }

   if (nlits == 0 || nlits > 16 || signal->nexus.size != 1)
      return memo;

   if (signal->where == NULL)
      return memo;
   type_t stype = tree_type(signal->where);
   while (type_is_array(stype))
      stype = type_elem(stype);
   type_t base = type_base_recur(stype);
   if (!type_is_enum(base) || type_enum_literals(base) > 16)
      return memo;

   const vhdl_severity_t old_severity = set_exit_severity(SEVERITY_NOTE);

   const bool prev_silent = jit_set_silent(m->jit, true);

   // Memoise the function for all two value cases

   for (int i = 0; i < nlits; i++) {
      for (int j = 0; j < nlits; j++) {
         int8_t args[2] = { i, j };
         jit_scalar_t result;
         if (jit_try_call(m->jit, memo->closure.handle, &result,
                          memo->closure.args[0], args, 2)) {
            assert(result.integer < nlits && result.integer >= 0);
            memo->tab2[i][j] = result.integer;
         }
      }
   }

   // Memoise the function for all single value cases and determine if the
   // function behaves like the identity function

   bool identity = true;
   for (int i = 0; i < nlits; i++) {
      int8_t args[1] = { i };
      jit_scalar_t result;
      if (jit_try_call(m->jit, memo->closure.handle, &result,
                       memo->closure.args[0], args, 1)) {
         memo->tab1[i] = result.integer;
         identity = identity && (memo->tab1[i] == i);
      }
   }

   if (model_exit_status(m) == 0) {
      memo->flags |= R_MEMO;
      if (identity)
         memo->flags |= R_IDENT;

      static ident_t id_ieee_1164 = NULL, id_nvc_vlog = NULL;
      static ident_t id_num_u = NULL, id_num_s = NULL;
      INIT_ONCE({
         id_ieee_1164 = ident_new("IEEE.STD_LOGIC_1164.");
         id_nvc_vlog  = ident_new("NVC.VERILOG.");
         id_num_u     = ident_new("IEEE.NUMERIC_STD.UNSIGNED$resolution");
         id_num_s     = ident_new("IEEE.NUMERIC_STD.SIGNED$resolution");
      });
      const ident_t wname = jit_get_name(m->jit, closure->handle);
      const bool known_assoc =
         wname != NULL
         && (ident_starts_with(wname, id_ieee_1164)
             || ident_starts_with(wname, id_nvc_vlog)
             || wname == id_num_u || wname == id_num_s);

      if (known_assoc) {
         bool assoc = true;
         for (int i = 0; i < nlits && assoc; i++) {
            for (int j = 0; j < nlits && assoc; j++) {
               const int ij = memo->tab2[i][j];
               for (int k = 0; k < nlits; k++) {
                  if (memo->tab2[ij][k] != memo->tab2[i][(int)memo->tab2[j][k]]) {
                     assoc = false;
                     break;
                  }
               }
            }
         }
         if (assoc)
            memo->flags |= R_ASSOC;
      }
   }

   TRACE("memoised resolution function %pi for type %pT",
         jit_get_name(m->jit, closure->handle), tree_type(signal->where));

   jit_set_silent(m->jit, prev_silent);
   jit_reset_exit_status(m->jit);

   set_exit_severity(old_severity);

   return memo;
}

static inline void *nexus_effective(rt_nexus_t *n)
{
   return n->signal->shared.data + n->offset;
}

static inline void *nexus_last_value(rt_nexus_t *n)
{
   return n->signal->shared.data + n->offset + n->signal->shared.size;
}

__attribute__((cold, noinline))
static void materialize_signal_driving(rt_signal_t *s)
{
   rt_model_t *m = get_model();
   uint32_t esz = 0;
   uint64_t fill = 0;
   if (m != NULL && model_signal_init_fill(m, s, &esz, &fill) && esz == 1)
      memset(s->shared.data + 2 * s->shared.size, (uint8_t)fill, s->shared.size);
   s->shared.flags &= ~SIG_F_LAZY_DRIVING;
}

static inline void ensure_signal_driving(rt_signal_t *s)
{
   if (unlikely(s->shared.flags & SIG_F_LAZY_DRIVING))
      materialize_signal_driving(s);
}

static inline void *nexus_driving(rt_nexus_t *n)
{
   assert(n->flags & NET_F_EFFECTIVE);
   ensure_signal_driving(n->signal);
   return n->signal->shared.data + n->offset + 2*n->signal->shared.size;
}

static inline void *nexus_initial(rt_nexus_t *n)
{
   assert(n->flags & NET_F_HAS_INITIAL);
   ensure_signal_driving(n->signal);
   return n->signal->shared.data + n->offset + 2*n->signal->shared.size;
}

static rt_value_t alloc_value(rt_model_t *m, rt_nexus_t *n)
{
   rt_value_t result = {};

   const size_t valuesz = n->size * n->width;
   if (valuesz > sizeof(rt_value_t)) {
      if (n->free_value != NULL) {
         result.ext = n->free_value;
         n->free_value = *(void **)result.ext;
      }
      else
         result.ext = static_alloc(m, valuesz);
   }

   return result;
}

static void free_value(rt_nexus_t *n, rt_value_t v)
{
   const size_t valuesz = n->width * n->size;
   // The value of a null transaction is zero and has no storage
   if (valuesz > sizeof(rt_value_t) && v.ext != NULL) {
      *(void **)v.ext = n->free_value;
      n->free_value = v.ext;
   }
}

static inline uint8_t *value_ptr(rt_nexus_t *n, rt_value_t *v)
{
   const size_t valuesz = n->width * n->size;
   if (valuesz <= sizeof(rt_value_t))
      return v->bytes;
   else
      return v->ext;
}

static inline void copy_value_small(rt_value_t *v, const void *p, size_t size)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
   if (likely(size == 1)) {
      v->qword = *(const uint8_t *)p;
      return;
   }
   switch (size) {
   case 2:  v->qword = unaligned_load(p, uint16_t); return;
   case 4:  v->qword = unaligned_load(p, uint32_t); return;
   case 8:  v->qword = unaligned_load(p, uint64_t); return;
   default: v->qword = 0; memcpy(v->bytes, p, size); return;
   }
#else
   v->qword = 0;
   memcpy(v->bytes, p, size);
#endif
}

static void copy_value_ptr(rt_nexus_t *n, rt_value_t *v, const void *p)
{
   const size_t valuesz = n->width * n->size;
   if (valuesz <= sizeof(rt_value_t))
      copy_value_small(v, p, valuesz);
   else
      memcpy(v->ext, p, valuesz);
}

static inline bool cmp_values(rt_nexus_t *n, rt_value_t a, rt_value_t b)
{
   const size_t valuesz = n->width * n->size;
   if (valuesz <= sizeof(rt_value_t))
      return a.qword == b.qword;
   else
      return cmp_bytes(a.ext, b.ext, valuesz);
}

static inline bool is_pseudo_source(source_kind_t kind)
{
   return kind == SOURCE_FORCING || kind == SOURCE_DEPOSIT;
}

static void check_multiple_sources(rt_nexus_t *n, source_kind_t kind)
{
   if (n->signal->resolution != NULL || is_pseudo_source(kind))
      return;

   diag_t *d;
   if (is_signal_scope(n->signal->parent)) {
      rt_scope_t *root = n->signal->parent;
      for (; is_signal_scope(root->parent); root = root->parent);

      d = diag_new(DIAG_FATAL, tree_loc(root->where));
      diag_printf(d, "element %pI of signal %pI has multiple sources",
                  tree_ident(n->signal->where), tree_ident(root->where));
      diag_hint(d, tree_loc(n->signal->where), "element %pI declared here",
                tree_ident(n->signal->where));
      if (tree_kind(root->where) == T_VERILOG)
         diag_hint(d, tree_loc(root->where), "composite variable %pI declared "
                   "here", tree_ident(root->where));
      else
         diag_hint(d, tree_loc(root->where), "composite signal %pI declared "
                   "with unresolved type %pT", tree_ident(root->where),
                   tree_type(root->where));
   }
   else {
      d = diag_new(DIAG_FATAL, tree_loc(n->signal->where));
      diag_printf(d, "unresolved signal %pI has multiple sources",
                  tree_ident(n->signal->where));
      if (tree_kind(n->signal->where) == T_VERILOG)
         diag_hint(d, tree_loc(n->signal->where), "variable %pI declared here",
                   tree_ident(n->signal->where));
      else
         diag_hint(d, tree_loc(n->signal->where), "signal %pI declared with "
                   "unresolved type %pT", tree_ident(n->signal->where),
                   tree_type(n->signal->where));
   }

   if (n->sources.tag == SOURCE_DRIVER) {
      const rt_proc_t *p = n->sources.u.driver.proc;
      diag_hint(d, tree_loc(p->where), "driven by process %s", istr(p->name));
   }
   else if (n->sources.tag == SOURCE_PORT) {
      const rt_signal_t *s = n->sources.u.port.input->signal;
      tree_t where = s->where;
      if (is_signal_scope(s->parent)) {
         for (rt_scope_t *it = s->parent; is_signal_scope(it); it = it->parent)
            where = it->where;
      }

      if (tree_kind(where) == T_PORT_DECL)
         diag_hint(d, tree_loc(where), "connected to %s port %s",
                   port_mode_str(tree_subkind(where)), istr(tree_ident(where)));
      else
         diag_hint(d, tree_loc(where), "connected to signal %s",
                   istr(tree_ident(where)));
   }

   if (kind == SOURCE_DRIVER) {
      const rt_proc_t *p = get_active_proc();
      diag_hint(d, tree_loc(p->where), "driven by process %s", istr(p->name));
   }

   diag_emit(d);
   jit_abort_with_status(EXIT_FAILURE);
}

static rt_source_t *add_source(rt_model_t *m, rt_nexus_t *n, source_kind_t kind)
{
   rt_source_t *src = NULL;
   if (n->n_sources == 0)
      src = &(n->sources);
   else {
      check_multiple_sources(n, kind);

      rt_source_t **p;
      for (p = &(n->sources.chain_input); *p; p = &((*p)->chain_input))
         ;
      *p = src = static_alloc(m, sizeof(rt_source_t));
   }

   // The only interesting values of n_sources are 0, 1, and 2
   if (n->n_sources < UINT8_MAX)
      n->n_sources++;

   if (n->n_sources > 1)
      n->flags &= ~NET_F_FAST_DRIVER;

   src->chain_input  = NULL;
   src->chain_output = NULL;
   src->tag          = kind;
   src->disconnected = 0;
   src->fastqueued   = 0;
   src->sigqueued    = 0;

   switch (kind) {
   case SOURCE_DRIVER:
      {
         src->u.driver.proc  = NULL;
         src->u.driver.nexus = n;

         waveform_t *w0 = &(src->u.driver.waveforms);
         w0->when  = TIME_HIGH;
         w0->next  = NULL;
      }
      break;

   case SOURCE_PORT:
      src->u.port.input  = NULL;
      src->u.port.output = n;
      break;

   case SOURCE_DEPOSIT:
      src->disconnected = 1;
      // Fall-through
   case SOURCE_FORCING:
      src->u.pseudo.nexus = n;
      src->u.pseudo.waveforms.when  = TIME_HIGH;
      src->u.pseudo.waveforms.next  = NULL;
      src->u.pseudo.waveforms.value = alloc_value(m, n);
      break;

   case SOURCE_ACTIVE:
      should_not_reach_here();
   }

   return src;
}

static inline int map_index(rt_index_t *index, unsigned offset)
{
   if (likely(index->how >= 0))
      return offset >> index->how;
   else
      return offset / -(index->how);
}

static inline int unmap_index(rt_index_t *index, unsigned key)
{
   if (likely(index->how >= 0))
      return key << index->how;
   else
      return key * -(index->how);
}

static inline bool index_valid(rt_index_t *index, unsigned offset)
{
   if (likely(index->how >= 0))
      return (offset >> index->how) << index->how == offset;
   else
      return offset % -(index->how) == 0;
}

static inline void index_set(rt_index_t *index, unsigned key, rt_nexus_t *n)
{
   assert(key < index->count);
   assert(index->nexus[key] == NULL);

   index->nexus[key] = n;
   index->bits[key / 64] |= UINT64_C(1) << (key % 64);
   index->summary[key / 4096] |= UINT64_C(1) << ((key / 64) % 64);
}

static unsigned index_pred(rt_index_t *index, unsigned key)
{
   // Find the greatest key less than or equal to KEY with a nexus
   const uint64_t below = UINT64_C(2) << (key % 64);
   uint64_t word = key / 64, bits = index->bits[word];
   if (key % 64 != 63)
      bits &= below - 1;

   if (bits == 0) {
      unsigned sword = word / 64;
      uint64_t sbits = index->summary[sword];
      sbits &= (UINT64_C(1) << (word % 64)) - 1;
      while (sbits == 0) {
         assert(sword > 0);   // Key zero is always present
         sbits = index->summary[--sword];
      }

      word = sword * 64 + 63 - __builtin_clzll(sbits);
      bits = index->bits[word];
      assert(bits != 0);
   }

   return word * 64 + 63 - __builtin_clzll(bits);
}

static void build_index(rt_signal_t *signal)
{
   const unsigned signal_w = signal->shared.size / signal->nexus.size;

   int shift = INT_MAX, gcd = 0;
   rt_nexus_t *n = &(signal->nexus);
   for (int i = 0, offset = 0; i < signal->n_nexus;
        i++, offset += n->width, n = n->chain) {
      if (offset > 0) {
         const int tzc = __builtin_ctz(offset);
         shift = MIN(shift, tzc);
      }

      // Compute greatest common divisor
      for (int b = offset; b > 0;) {
         int temp = b;
         b = gcd % b;
         gcd = temp;
      }
   }

   const int how = gcd > 1 && gcd > (1 << shift) && gcd > 1 ? -gcd : shift;
   const int count =
      how < 0 ? (signal_w - how - 1) / -how : (signal_w >> shift) + 1;

   TRACE("create index for signal %pi how=%d count=%d",
         tree_ident(signal->where), how, count);

   // The two bitmaps after the nexus pointers find the closest
   // preceding nexus of a key without walking all the empty slots
   // between them: bits has one bit per key and summary one bit per
   // non-zero word of bits
   const size_t nbits = ALIGN_UP(count, 64) / 64;
   const size_t nsummary = ALIGN_UP(nbits, 64) / 64;
   const size_t total = (nbits + nsummary) * sizeof(uint64_t)
      + count * sizeof(rt_nexus_t *);

   rt_index_t *index = xcalloc_flex(sizeof(rt_index_t), total, 1);
   index->how = how;
   index->count = count;
   index->bits = (uint64_t *)(index->nexus + count);
   index->summary = index->bits + nbits;

   n = &(signal->nexus);
   for (int i = 0, offset = 0; i < signal->n_nexus;
        i++, offset += n->width, n = n->chain)
      index_set(index, map_index(index, offset), n);

   free(signal->index);
   signal->index = index;
}

static void update_index(rt_signal_t *s, rt_nexus_t *n)
{
   const unsigned offset = n->offset / n->size;

   if (!index_valid(s->index, offset)) {
      TRACE("rebuild index for %pi offset=%d how=%d",
            tree_ident(s->where), offset, s->index->how);
      build_index(s);
      assert(s->index->nexus[map_index(s->index, offset)] == n);
   }
   else {
      index_set(s->index, map_index(s->index, offset), n);
   }
}

static rt_nexus_t *lookup_index(rt_signal_t *s, int *offset)
{
   if (likely(*offset == 0 || s->index == NULL))
      return &(s->nexus);
   else {
      // Every nexus starts at an offset the index can represent so the
      // nexus containing OFFSET is the closest one at or before the
      // rounded down key
      const unsigned key = map_index(s->index, *offset);
      const unsigned pred = index_pred(s->index, key);
      rt_nexus_t *n = s->index->nexus[pred];
      assert(n != NULL);
      *offset -= unmap_index(s->index, pred);
      return n;
   }
}

static waveform_t *alloc_waveform(rt_model_t *m)
{
   model_thread_t *thread = model_thread(m);

   if (thread->free_waveforms == NULL) {
      // Ensure waveforms are always within one cache line
      STATIC_ASSERT(sizeof(waveform_t) <= 32);
      char *mem = static_alloc(m, WAVEFORM_CHUNK * 32);
      for (int i = 1; i < WAVEFORM_CHUNK; i++)
         free_waveform(m, (waveform_t *)(mem + i*32));

      return (waveform_t *)mem;
   }
   else {
      waveform_t *w = thread->free_waveforms;
      thread->free_waveforms = w->next;
      prefetch_write(w->next);
      w->next = NULL;
      return w;
   }
}

static void split_value(rt_nexus_t *nexus, rt_value_t *v_new,
                        rt_value_t *v_old, int offset)
{
   const int split = offset * nexus->size;
   const int oldsz = (offset + nexus->width) * nexus->size;
   const int newsz = nexus->width * nexus->size;

   if (split > sizeof(rt_value_t) && newsz > sizeof(rt_value_t)) {
      // Split the external memory with no copying
      v_new->ext = (char *)v_old->ext + split;
   }
   else if (newsz > sizeof(rt_value_t)) {
      // Wasting up to eight bytes at the start of the old waveform
      char *ext = v_old->ext;
      copy_value_small(v_old, ext, split);
      v_new->ext = ext + split;
   }
   else if (split > sizeof(rt_value_t)) {
      // Wasting up to eight bytes at the end of the old waveform
      copy_value_small(v_new, (const char *)v_old->ext + split, newsz);
   }
   else if (oldsz > sizeof(rt_value_t)) {
      // The memory backing this waveform is lost now but this can only
      // happen a bounded number of times as nexuses only ever shrink
      char *ext = v_old->ext;
      copy_value_small(v_new, ext + split, newsz);
      copy_value_small(v_old, ext, split);
   }
   else {
      rt_value_t tmp = *v_old;
      copy_value_small(v_new, tmp.bytes + split, newsz);
      copy_value_small(v_old, tmp.bytes, split);
   }
}

#define WAVEFORM_NULL_BIT (UINT64_C(1) << 63)

static inline uint64_t waveform_when(const waveform_t *w)
{
   return w->when & ~WAVEFORM_NULL_BIT;
}

static inline bool waveform_is_null(const waveform_t *w)
{
   return (w->when & WAVEFORM_NULL_BIT) != 0;
}

static void clone_source(rt_model_t *m, rt_nexus_t *nexus,
                         rt_source_t *old, int offset)
{
   rt_source_t *new = add_source(m, nexus, old->tag);

   switch (old->tag) {
   case SOURCE_PORT:
      {
         new->u.port.input = old->u.port.input;

         if (old->u.port.input->width == offset)
            new->u.port.input = old->u.port.input->chain;  // Cycle breaking
         else {
            RT_LOCK(old->u.port.input->signal->lock);
            rt_nexus_t *n = clone_nexus(m, old->u.port.input, offset);
            new->u.port.input = n;
         }
         assert(new->u.port.input->width == nexus->width);
      }
      break;

   case SOURCE_DRIVER:
      {
         new->u.driver.proc = old->u.driver.proc;
         new->disconnected = old->disconnected;

         // Current transaction
         waveform_t *w_new = &(new->u.driver.waveforms);
         waveform_t *w_old = &(old->u.driver.waveforms);
         w_new->when = w_old->when;
         w_new->next = NULL;

         if (waveform_is_null(w_old))
            w_new->value.qword = 0;
         else
            split_value(nexus, &w_new->value, &w_old->value, offset);

         // Pending fast driver update
         if ((nexus->flags & NET_F_FAST_DRIVER) && old->fastqueued) {
            rt_nexus_t *n0 = &(nexus->signal->nexus);
            if (!n0->sources.sigqueued)
               deferq_do(&m->driverq, async_fast_driver, new);
            new->fastqueued = 1;
         }

         new->was_active = old->was_active;

         // Future transactions
         for (w_old = w_old->next; w_old; w_old = w_old->next) {
            w_new = (w_new->next = alloc_waveform(m));
            w_new->when = w_old->when;
            w_new->next = NULL;

            if (waveform_is_null(w_old))
               w_new->value.qword = 0;
            else
               split_value(nexus, &w_new->value, &w_old->value, offset);

            const uint64_t when = waveform_when(w_old);
            assert(when >= m->now);
            deltaq_insert_driver(m, when - m->now, new);
         }
      }
      break;

   case SOURCE_FORCING:
   case SOURCE_DEPOSIT:
      {
         new->disconnected = old->disconnected;
         waveform_t *w_new = &(new->u.pseudo.waveforms);
         waveform_t *w_old = &(old->u.pseudo.waveforms);
         w_new->when = w_old->when;
         w_new->next = NULL;

         split_value(nexus, &w_new->value, &w_old->value, offset);

         // Future transactions
         for (w_old = w_old->next; w_old; w_old = w_old->next) {
            w_new = (w_new->next = alloc_waveform(m));
            w_new->when = w_old->when;
            w_new->next = NULL;

            split_value(nexus, &w_new->value, &w_old->value, offset);

            assert(w_old->when >= m->now);
            deltaq_insert_pseudo_source(m, w_old->when - m->now, new, false);
         }
      }
      break;

   case SOURCE_ACTIVE:
      break;
   }
}

static void find_queued_nexus_cb(uint64_t key, void *user, void *context)
{
   void **search = context;
   if (user == search[0])
      search[1] = search;   // Non-NULL means found
}

static bool nexus_in_heap(heap_t *h, rt_nexus_t *n)
{
   void *search[2] = { n, NULL };
   heap_walk(h, find_queued_nexus_cb, search);
   return search[1] != NULL;
}

static rt_nexus_t *clone_nexus(rt_model_t *m, rt_nexus_t *old, int offset)
{
   assert(offset < old->width);

   rt_signal_t *signal = old->signal;
   MULTITHREADED_ONLY(assert_lock_held(&signal->lock));
   signal->n_nexus++;

   if (signal->n_nexus == 2 && (old->flags & NET_F_FAST_DRIVER))
      signal->shared.flags |= NET_F_FAST_DRIVER;

   rt_nexus_t *new = static_alloc(m, sizeof(rt_nexus_t));
   new->width        = old->width - offset;
   new->size         = old->size;
   new->signal       = signal;
   new->offset       = old->offset + offset * old->size;
   new->chain        = old->chain;
   new->flags        = old->flags;
   new->active_delta = old->active_delta;
   new->event_delta  = old->event_delta;
   new->last_event   = old->last_event;
   new->rank         = old->rank;

   old->chain = new;
   old->width = offset;

   if (old->flags & NET_F_PENDING) {
      // A driving or effective value update is queued for the old nexus
      // and must also be performed for the new one: the pending flag
      // was copied but the queues hold only the old pointer
      if (nexus_in_heap(m->driving_heap, old))
         heap_insert(m->driving_heap, new->rank, new);
      if (nexus_in_heap(m->effective_heap, old))
         heap_insert(m->effective_heap, MAX_RANK - new->rank, new);
   }

   if (old->pending == NULL)
      new->pending = NULL;
   else if (pointer_tag(old->pending) == 1) {
      new->pending = old->pending;
      proc_pin(untag_pointer(old->pending, rt_wakeable_t));
   }
   else {
      rt_pending_t *old_p = untag_pointer(old->pending, rt_pending_t);
      rt_pending_t *new_p = xmalloc_flex(sizeof(rt_pending_t), old_p->count,
                                         sizeof(rt_wakeable_t *));

      new_p->count = new_p->max = old_p->count;
      new_p->first_free = 0;
      new_p->index_size = new_p->index_used = 0;
      new_p->n_vlog_proc = old_p->n_vlog_proc;
      new_p->index = NULL;

      for (int i = 0; i < old_p->count; i++) {
         new_p->wake[i] = old_p->wake[i];
         if (old_p->wake[i] != NULL)
            proc_pin(old_p->wake[i]);
      }

      if (new_p->count >= PENDING_INDEX_MIN)
         pending_build_index(new_p);

      new->pending = tag_pointer(new_p, 0);
   }

   if (new->chain == NULL)
      m->nexus_tail = &(new->chain);

   if (old->n_sources > 0) {
      for (rt_source_t *it = &(old->sources); it; it = it->chain_input)
         clone_source(m, new, it, offset);
   }

   for (rt_source_t *old_o = old->outputs; old_o; old_o = old_o->chain_output) {
      switch (old_o->tag) {
      case SOURCE_PORT:
         {
            rt_nexus_t *out_n;
            if (old_o->u.port.output->width == offset)
               out_n = old_o->u.port.output->chain;   // Cycle breaking
            else {
               RT_LOCK(old_o->u.port.output->signal->lock);
               out_n = clone_nexus(m, old_o->u.port.output, offset);
            }

            for (rt_source_t *s = &(out_n->sources); s; s = s->chain_input) {
               if (s->tag != old_o->tag)
                  continue;
               else if (s->u.port.input == new || s->u.port.input == old) {
                  s->u.port.input = new;
                  s->chain_output = new->outputs;
                  new->outputs = s;
                  break;
               }
            }
         }
         break;

      case SOURCE_ACTIVE:
         {
            rt_source_t *src = static_alloc(m, sizeof(rt_source_t));
            src->tag          = SOURCE_ACTIVE;
            src->chain_output = new->outputs;
            src->u.wakeable   = old_o->u.wakeable;

            new->outputs = src;
         }
         break;

      default:
         should_not_reach_here();
      }
   }

   if (signal->index == NULL && signal->n_nexus >= NEXUS_INDEX_MIN)
      build_index(signal);
   else if (signal->index != NULL)
      update_index(signal, new);

   return new;
}

static rt_nexus_t *split_nexus_slow(rt_model_t *m, rt_signal_t *s,
                                    int offset, int count)
{
   assert(offset + count <= s->shared.size / s->nexus.size || count == 0);

   rt_nexus_t *result = NULL;
   for (rt_nexus_t *it = lookup_index(s, &offset); count > 0; it = it->chain) {
      if (offset >= it->width) {
         offset -= it->width;
         continue;
      }
      else if (offset > 0) {
         clone_nexus(m, it, offset);
         offset = 0;
         continue;
      }
      else {
         if (it->width > count)
            clone_nexus(m, it, count);

         count -= it->width;

         if (result == NULL)
            result = it;
      }
   }

   return result;
}

static inline rt_nexus_t *split_nexus(rt_model_t *m, rt_signal_t *s,
                                      int offset, int count)
{
   MULTITHREADED_ONLY(assert_lock_held(&s->lock));

   rt_nexus_t *n0 = &(s->nexus);
   if (unlikely(s->shared.flags & SIG_F_PACKED))
      return n0;
   if (likely(offset == 0 && n0->width == count))
      return n0;
   else if (offset == 0 && count == s->shared.size / n0->size)
      return n0;

   return split_nexus_slow(m, s, offset, count);
}

static void setup_signal_in_scope(rt_model_t *m, rt_scope_t *parent,
                                  rt_signal_t *s, tree_t where,
                                  unsigned count, unsigned size,
                                  sig_flags_t flags, unsigned offset)
{
   s->where   = where;
   s->n_nexus = 1;
   s->offset  = offset;
   s->parent  = parent;

   s->shared.flags = flags;
   s->shared.size  = count * size;

   APUSH(parent->signals, s);

   s->nexus.width        = count;
   s->nexus.size         = size;
   s->nexus.n_sources    = 0;
   s->nexus.offset       = 0;
   s->nexus.flags        = flags | NET_F_FAST_DRIVER | NET_F_HAS_INITIAL;
   s->nexus.signal       = s;
   s->nexus.pending      = NULL;
   s->nexus.active_delta = DELTA_CYCLE_MAX;
   s->nexus.event_delta  = DELTA_CYCLE_MAX;
   s->nexus.last_event   = TIME_HIGH;

   *m->nexus_tail = &(s->nexus);
   m->nexus_tail = &(s->nexus.chain);

   m->n_signals++;
}

static void setup_signal(rt_model_t *m, rt_signal_t *s, tree_t where,
                         unsigned count, unsigned size, sig_flags_t flags,
                         unsigned offset)
{
   setup_signal_in_scope(m, model_thread(m)->active_scope, s, where,
                         count, size, flags, offset);
}

static bool vlog_is_assertion_process(vlog_node_t v)
{
   if (vlog_stmts(v) != 1 || vlog_kind(vlog_stmt(v, 0)) != V_TIMING)
      return false;

   vlog_node_t timing = vlog_stmt(v, 0);
   if (vlog_stmts(timing) != 1)
      return false;

   vlog_node_t s = vlog_stmt(timing, 0);
   switch (vlog_kind(s)) {
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      return vlog_kind(vlog_value(s)) == V_PROP_SPEC;
   default:
      return false;
   }
}

static void setup_process(rt_model_t *m, rt_proc_t *p, const char *path)
{
   p->create_seq = ++(m->proc_seq);

   switch (tree_kind(p->where)) {
   case T_VERILOG:
      {
         p->verilog = true;
         m->has_verilog = true;

         vlog_node_t v = tree_vlog(p->where);
         switch (vlog_kind(v)) {
         case V_ASSIGN:
         case V_PORT_MAP:
         case V_GATE_INST:
         case V_NET_DECL:
            p->wakeable.reschedule = true;
            p->name = ident_sprintf("%s:%s", path, istr(tree_ident(p->where)));
            break;
         case V_UDP_TABLE:
            // TODO: reschedule = (vlog_subkind(v) == V_UDP_COMB);
            p->wakeable.reschedule = true;
            p->name = ident_sprintf("%s:_udp", path);
            break;
         case V_ALWAYS:
            p->name = ident_sprintf("%s:%s", path, istr(tree_ident(p->where)));
            p->comb = vlog_subkind(v) == V_ALWAYS_COMB_DONE
               || vlog_subkind(v) == V_ALWAYS_LATCH_DONE;

            if (vlog_is_assertion_process(v)) {
               m->sva_procs = xrealloc_array(m->sva_procs, m->nsva_procs + 1,
                                             sizeof(rt_proc_t *));
               m->sva_procs[m->nsva_procs++] = p;
            }

            // Processes of the Postponed region: the copies made for
            // assertions run first and then, in the order they were
            // woken, the lines of $monitor and $strobe and the reports
            // of final deferred assertions
            p->wakeable.postponed =
               ident_starts_with(tree_ident(p->where), ident_new("$postponed"));
            p->wakeable.latepost =
               ident_starts_with(tree_ident(p->where), ident_new("$postponed_s"));

            // Copies of variables for assertions that nothing waits for,
            // and the values of the reports of a final deferred assertion
            // which only its own process reads
            p->wakeable.sampler =
               ident_starts_with(tree_ident(p->where), ident_new("$postponed_a"))
               || p->wakeable.latepost;
            break;
         case V_INITIAL:
            p->name = ident_sprintf("%s:%s", path, istr(tree_ident(p->where)));
            break;
         case V_FINAL:
            m->nfinal_procs++;
            p->name = ident_sprintf("%s:%s", path, istr(tree_ident(p->where)));
            break;
         case V_VAR_DECL:
            // Initialiser that refers to an instance by hierarchical name
            p->name = ident_sprintf("%s:%s", path, istr(tree_ident(p->where)));
            break;
         case V_TCHECK:
            // TODO: Should names here be unique ?
            p->name = ident_sprintf("%s", path);
            p->wakeable.postponed = true;
            // The notifier is toggled in the time step of the violation
            p->wakeable.sampler = true;
            break;
         default:
            should_not_reach_here();
         }
      }
      break;
   case T_IMPLICIT_SIGNAL:
      p->wakeable.reschedule = (tree_subkind(p->where) != IMPLICIT_DELAYED);
      // Fall-through
   case T_INERTIAL:
      {
         const char *suffix = istr(ident_downcase(tree_ident(p->where)));
         p->name = ident_sprintf("%s:%s", path, suffix);
      }
      break;
   case T_PARAM:  // Conversion function
      p->name = jit_get_name(get_model()->jit, p->closure.handle);
      p->wakeable.reschedule = true;

      const size_t len = ident_len(p->name);
      if (len > 18 && strcmp(istr(p->name) + len - 18,
                             ".convert_effective") == 0) {
         // The port of a VHDL entity instantiated from Verilog takes the
         // effective value of the Verilog net it is connected to
         rt_model_t *m = get_model();
         if (m->eff_conv_sigs == NULL)
            m->eff_conv_sigs = hset_new(16);
         // The arguments also include the bounds of unconstrained arrays
         // which may be zero and are never a signal
         for (unsigned i = 1; i < p->closure.nargs; i++) {
            void *arg = p->closure.args[i].pointer;
            if (arg != NULL)
               hset_insert(m->eff_conv_sigs, arg);
         }
      }
      break;
   default:
      should_not_reach_here();
   }
}

static void copy_sub_signal_sources(rt_scope_t *scope, void *buf, int stride,
                                    unsigned limit, int base)
{
   assert(is_signal_scope(scope));

   for (int i = 0; i < scope->signals.count; i++) {
      rt_signal_t *s = scope->signals.items[i];
      rt_nexus_t *n = &(s->nexus);
      for (unsigned j = 0; j < s->n_nexus; j++, n = n->chain) {
         unsigned o = 0;
         for (rt_source_t *src = &(n->sources); src; src = src->chain_input) {
            const void *data = source_value(n, src);
            if (data == NULL)
               continue;
            else if (o >= limit)
               break;

            memcpy(buf + s->offset - base + n->offset + (o++ * stride), data,
                   n->size * n->width);
         }
      }
   }

   for (int i = 0; i < scope->children.count; i++)
      copy_sub_signal_sources(scope->children.items[i], buf, stride, limit,
                              base);
}

static bool has_active_source(const rt_nexus_t *n)
{
   // An inout port that is not driven by the architecture contributes
   // nothing to the actual that it is connected to
   for (const rt_source_t *s = &(n->sources); n->n_sources > 0 && s;
        s = s->chain_input) {
      switch (s->tag) {
      case SOURCE_DRIVER:
         if (!s->disconnected)
            return true;
         break;
      case SOURCE_PORT:
         if (!(s->u.port.input->flags & NET_F_INOUT)
             || has_active_source(s->u.port.input))
            return true;
         break;
      default:
         break;
      }
   }

   return false;
}

static __thread bool skip_undriven_ports = false;

static void *source_value(rt_nexus_t *nexus, rt_source_t *src)
{
   switch (src->tag) {
   case SOURCE_DRIVER:
      if (unlikely(src->disconnected))
         return NULL;
      else
         return value_ptr(nexus, &(src->u.driver.waveforms.value));

   case SOURCE_PORT:
      if (skip_undriven_ports && (src->u.port.input->flags & NET_F_INOUT)
          && !has_active_source(src->u.port.input))
         return NULL;
      else if (src->u.port.input->flags & NET_F_EFFECTIVE)
         return nexus_driving(src->u.port.input);
      else
         return nexus_effective(src->u.port.input);

   case SOURCE_FORCING:
   case SOURCE_DEPOSIT:
      assert(src->disconnected);
      return NULL;

   case SOURCE_ACTIVE:
      should_not_reach_here();
   }

   return NULL;
}

static void call_resolution(rt_model_t *m, rt_nexus_t *n, res_memo_t *r,
                            int nonnull, rt_source_t *s0)
{
   if ((n->flags & NET_F_R_IDENT) && nonnull == 1) {
      // Resolution function behaves like identity for a single driver
      put_driving(m, n, source_value(n, s0));
   }
   else if ((r->flags & R_MEMO) && nonnull == 1) {
      // Resolution function has been memoised so do a table lookup
      char *p0 = source_value(n, s0);
      if (likely(n->width <= 64)) {
         int8_t resolved[64];
         for (int j = 0; j < n->width; j++)
            resolved[j] = r->tab1[((uint8_t *)p0)[j]];
         put_driving(m, n, resolved);
      }
      else {
         model_thread_t *thread = model_thread(m);
         assert(thread->tlab != NULL);
         const uint32_t mark = tlab_mark(thread->tlab);
         int8_t *resolved = tlab_alloc(thread->tlab, n->width);
         for (int j = 0; j < n->width; j++)
            resolved[j] = r->tab1[((uint8_t *)p0)[j]];
         put_driving(m, n, resolved);
         tlab_trim(thread->tlab, mark);
      }
   }
   else if ((r->flags & R_MEMO) && nonnull == 2) {
      // Resolution function has been memoised so do a table lookup
      char *p0 = source_value(n, s0), *p1 = NULL;
      for (rt_source_t *s1 = s0->chain_input;
           s1 && (p1 = source_value(n, s1)) == NULL;
           s1 = s1->chain_input)
         ;

      if (likely(n->width <= 64)) {
         int8_t resolved[64];
         for (int j = 0; j < n->width; j++)
            resolved[j] = r->tab2[(uint8_t)p0[j]][(uint8_t)p1[j]];
         put_driving(m, n, resolved);
      }
      else {
         model_thread_t *thread = model_thread(m);
         assert(thread->tlab != NULL);
         const uint32_t mark = tlab_mark(thread->tlab);
         int8_t *resolved = tlab_alloc(thread->tlab, n->width);
         for (int j = 0; j < n->width; j++)
            resolved[j] = r->tab2[(uint8_t)p0[j]][(uint8_t)p1[j]];
         put_driving(m, n, resolved);
         tlab_trim(thread->tlab, mark);
      }
   }
   else if ((r->flags & (R_MEMO | R_ASSOC)) == (R_MEMO | R_ASSOC) && nonnull > 2) {
      // Associative memoised resolution function (e.g. IEEE.STD_LOGIC_1164.RESOLVED)
      uint8_t stack_buf[64];
      model_thread_t *thread = NULL;
      uint32_t mark = 0;
      uint8_t *resolved;
      if (likely(n->width <= 64))
         resolved = stack_buf;
      else {
         thread = model_thread(m);
         assert(thread->tlab != NULL);
         mark = tlab_mark(thread->tlab);
         resolved = tlab_alloc(thread->tlab, n->width);
      }

      const uint8_t *p0 = source_value(n, s0);
      memcpy(resolved, p0, n->width);
      for (rt_source_t *s = s0->chain_input; s; s = s->chain_input) {
         const uint8_t *ps = source_value(n, s);
         if (ps != NULL) {
            for (int j = 0; j < n->width; j++)
               resolved[j] = (uint8_t)r->tab2[resolved[j]][ps[j]];
         }
      }

      put_driving(m, n, resolved);
      if (unlikely(thread != NULL))
         tlab_trim(thread->tlab, mark);
   }
   else if (r->flags & R_BLOB) {
      // The function is called with the values of all the sources for
      // each group of elements making up one value and returns a pointer
      // to the resolved value (user-defined net types, IEEE 1800 6.6.7)
      const int k = r->blobsz;
      if (n->width % k != 0 || (n->offset / n->size) % k != 0)
         jit_msg(NULL, DIAG_FATAL, "sorry, part of a net of a user-defined "
                 "net type cannot be driven on its own");

      model_thread_t *thread = model_thread(m);
      assert(thread->tlab != NULL);

      const uint32_t mark = tlab_mark(thread->tlab);

      const size_t valsz = k * n->size;
      char *resolved = tlab_alloc(thread->tlab, n->width * n->size);
      char *inputs = tlab_alloc(thread->tlab, MAX(nonnull, 1) * valsz);

      tlab_t res_tlab = jit_null_tlab(m->jit);
      for (int e = 0; e < n->width; e += k) {
         unsigned o = 0;
         for (rt_source_t *s = s0; s; s = s->chain_input) {
            const char *data = source_value(n, s);
            if (data != NULL)
               memcpy(inputs + (o++) * valsz, data + e * n->size, valsz);
         }
         assert(o == nonnull);

         jit_scalar_t result;
         if (!jit_try_call_tlab(m->jit, r->closure.handle, &res_tlab, &result,
                                r->closure.args[0], inputs, (int64_t)nonnull)) {
            m->force_stop = true;
            memcpy(resolved + e * n->size, nexus_effective(n) + e * n->size,
                   valsz);
         }
         else
            memcpy(resolved + e * n->size, result.pointer, valsz);
      }
      if (unlikely(res_tlab.mem_dirty))
         m->sv_poll_mem_dirty = true;

      put_driving(m, n, resolved);
      tlab_trim(thread->tlab, mark);
   }
   else if (r->flags & R_COMPOSITE) {
      // Call resolution function of composite type
      rt_scope_t *scope = n->signal->parent, *rscope = scope;
      while (is_signal_scope(scope->parent)) {
         scope = scope->parent;
         if (scope->flags & SCOPE_F_RESOLVED)
            rscope = scope;
      }

      TRACE("resolved composite signal needs %d bytes", rscope->size);

      model_thread_t *thread = model_thread(m);
      assert(thread->tlab != NULL);

      const uint32_t mark = tlab_mark(thread->tlab);

      uint8_t *inputs = tlab_alloc(thread->tlab, nonnull * rscope->size);
      copy_sub_signal_sources(rscope, inputs, rscope->size, nonnull,
                              rscope->offset);

      tlab_t res_tlab = jit_null_tlab(m->jit);
      jit_scalar_t result;
      if (jit_try_call_tlab(m->jit, r->closure.handle, &res_tlab, &result,
                            r->closure.args[0], inputs, nonnull))
         put_driving(m, n, result.pointer + n->signal->offset
                     + n->offset - rscope->offset);
      else
         m->force_stop = true;
      if (unlikely(res_tlab.mem_dirty))
         m->sv_poll_mem_dirty = true;

      tlab_trim(thread->tlab, mark);
   }
   else {
      model_thread_t *thread = model_thread(m);
      assert(thread->tlab != NULL);

      const uint32_t mark = tlab_mark(thread->tlab);

      void *resolved = tlab_alloc(thread->tlab, n->width * n->size);

      tlab_t res_tlab = jit_null_tlab(m->jit);
      for (int j = 0; j < n->width; j++) {
#define CALL_RESOLUTION_FN(type) do {                                   \
            type vals[nonnull];                                         \
            unsigned o = 0;                                             \
            for (rt_source_t *s = s0; s; s = s->chain_input) {          \
               const void *data = source_value(n, s);                   \
               if (data != NULL)                                        \
                  vals[o++] = ((const type *)data)[j];                  \
            }                                                           \
            assert(o == nonnull);                                       \
            type *p = (type *)resolved;                                 \
            jit_scalar_t result = { .integer = 0 };                     \
            if (!jit_try_call_tlab(m->jit, r->closure.handle, &res_tlab,\
                                   &result, r->closure.args[0], vals,   \
                                   nonnull))                            \
               m->force_stop = true;                                    \
            p[j] = result.integer;                                      \
         } while (0)

         FOR_ALL_SIZES(n->size, CALL_RESOLUTION_FN);
      }
      if (unlikely(res_tlab.mem_dirty))
         m->sv_poll_mem_dirty = true;

      put_driving(m, n, resolved);
      tlab_trim(thread->tlab, mark);
   }
}

static rt_source_t *get_pseudo_source(rt_model_t *m, rt_nexus_t *n,
                                      source_kind_t kind)
{
   assert(is_pseudo_source(kind));

   if (n->n_sources > 0) {
      for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
         if (s->tag == kind)
            return s;
      }
   }

   return add_source(m, n, kind);
}

static void calculate_driving_value(rt_model_t *m, rt_nexus_t *n)
{
   // Algorithm for driving values is in LRM 08 section 14.7.3.2

   // Fast path for a single unforced driver or non-inout port on an
   // unresolved or identity-resolved nexus
   if (likely(n->n_sources == 1 && !(n->flags & NET_F_FORCED))) {
      if (likely((n->flags & NET_F_R_IDENT) || n->signal->resolution == NULL)) {
         rt_source_t *s0 = &(n->sources);
         if (likely(s0->tag == SOURCE_DRIVER && !s0->disconnected)) {
            put_driving(m, n, value_ptr(n, &(s0->u.driver.waveforms.value)));
            return;
         }
         else if (s0->tag == SOURCE_PORT
                  && !(s0->u.port.input->flags & NET_F_INOUT)) {
            rt_nexus_t *inp = s0->u.port.input;
            put_driving(m, n, (inp->flags & NET_F_EFFECTIVE)
                        ? nexus_driving(inp) : nexus_effective(inp));
            return;
         }
      }
   }
   else if (n->n_sources == 2 && !(n->flags & NET_F_FORCED)
            && n->signal->resolution != NULL
            && (n->signal->resolution->flags & R_MEMO)
            && n->width <= 64) {
      rt_source_t *s0 = &(n->sources);
      rt_source_t *s1 = s0->chain_input;
      if (s1 != NULL && !s0->disconnected && !s1->disconnected
          && ((s0->tag == SOURCE_DRIVER)
              || (s0->tag == SOURCE_PORT
                  && !(s0->u.port.input->flags & NET_F_INOUT)))
          && ((s1->tag == SOURCE_DRIVER)
              || (s1->tag == SOURCE_PORT
                  && !(s1->u.port.input->flags & NET_F_INOUT)))) {
         const uint8_t *p0 = (s0->tag == SOURCE_DRIVER)
            ? value_ptr(n, &(s0->u.driver.waveforms.value))
            : ((s0->u.port.input->flags & NET_F_EFFECTIVE)
               ? nexus_driving(s0->u.port.input)
               : nexus_effective(s0->u.port.input));
         const uint8_t *p1 = (s1->tag == SOURCE_DRIVER)
            ? value_ptr(n, &(s1->u.driver.waveforms.value))
            : ((s1->u.port.input->flags & NET_F_EFFECTIVE)
               ? nexus_driving(s1->u.port.input)
               : nexus_effective(s1->u.port.input));
         const res_memo_t *rm = n->signal->resolution;
         int8_t resolved[64];
         for (int j = 0; j < n->width; j++)
            resolved[j] = rm->tab2[p0[j]][p1[j]];
         put_driving(m, n, resolved);
         return;
      }
   }

   // If S has no source, then the driving value of S is given by the
   // default value associated with S
   if (n->n_sources == 0) {
      put_driving(m, n, nexus_initial(n));
      return;
   }

   res_memo_t *r = n->signal->resolution;

   if (n->flags & NET_F_FORCED) {
      // A forced value has priority over an assignment scheduled earlier;
      // any deposit that matured while forced is overridden and must not
      // take effect when the signal is later released.
      rt_source_t *forcing = NULL;
      for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
         if (s->tag == SOURCE_FORCING)
            forcing = s;
         else if (s->tag == SOURCE_DEPOSIT)
            s->disconnected = 1;
      }
      if (forcing != NULL) {
         put_driving(m, n, value_ptr(n, &(forcing->u.pseudo.waveforms.value)));
         return;
      }
   }

   bool skip_undriven = true, skipped = false;

 again:;
   int nonnull = 0;
   rt_source_t *s0 = NULL;
   for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
      if (s->disconnected)
         continue;
      else if (skip_undriven && s->tag == SOURCE_PORT
               && (s->u.port.input->flags & NET_F_INOUT)
               && !has_active_source(s->u.port.input)) {
         skipped = true;
         continue;
      }
      else if (s->tag == SOURCE_FORCING) {
         // If S is driving-value forced, the driving value of S is
         // unchanged from its previous value; no further steps are
         // required.
         put_driving(m, n, value_ptr(n, &(s->u.pseudo.waveforms.value)));
         return;
      }
      else if (s->tag == SOURCE_DEPOSIT) {
         // If a driving-value deposit is scheduled for S or for a
         // signal of which S is a subelement, the driving value of S is
         // the driving deposit value for S or the element of the
         // driving deposit value for the signal of which S is a
         // subelement, as appropriate.
         s->disconnected = 1;
         put_driving(m, n, value_ptr(n, &(s->u.pseudo.waveforms.value)));
         return;
      }
      else if (s0 == NULL)
         s0 = s;
      nonnull++;
   }

   if (s0 == NULL && skipped && skip_undriven) {
      // Nothing else drives this so use the value of the undriven port
      skip_undriven = false;
      goto again;
   }

   skip_undriven_ports = skip_undriven;

   if (unlikely(s0 == NULL)) {
      // If S is of signal kind register and all the sources of S have
      // values determined by the null transaction, then the driving
      // value of S is unchanged from its previous value.
      if (n->signal->shared.flags & SIG_F_REGISTER)
         put_driving(m, n, nexus_effective(n));
      else if (r == NULL || is_pseudo_source(n->sources.tag))
         put_driving(m, n, nexus_initial(n));
      else
         call_resolution(m, n, r, nonnull, s0);
   }
   else if (r == NULL) {
      switch (s0->tag) {
      case SOURCE_DRIVER:
         // If S has one source that is a driver and S is not a resolved
         // signal, then the driving value of S is the current value of
         // that driver.
         assert(!s0->disconnected);
         put_driving(m, n, value_ptr(n, &(s0->u.driver.waveforms.value)));
         break;

      case SOURCE_PORT:
         // If S has one source that is a port and S is not a resolved
         // signal, then the driving value of S is the driving value of
         // the formal part of the association element that associates S
         // with that port
         if (s0->u.port.input->flags & NET_F_EFFECTIVE)
            put_driving(m, n, nexus_driving(s0->u.port.input));
         else
            put_driving(m, n, nexus_effective(s0->u.port.input));
         break;

      default:
         break;
      }
   }
   else {
      // Otherwise, the driving value of S is obtained by executing the
      // resolution function associated with S
      call_resolution(m, n, r, nonnull, s0);
   }

   skip_undriven_ports = false;
}

static void calculate_effective_value(rt_model_t *m, rt_nexus_t *n)
{
   // Algorithm for effective values is in LRM 08 section 14.7.7.3

   // If S is a connected port of mode in or inout, then the effective
   // value of S is the same as the effective value of the actual part
   // of the association element that associates an actual with S
   if (n->flags & NET_F_INOUT) {
      for (rt_source_t *s = n->outputs; s; s = s->chain_output) {
         if (s->tag == SOURCE_PORT) {
            put_effective(m, n, nexus_effective(s->u.port.output));
            return;
         }
      }
   }

   // If S is a signal declared by a signal declaration, a port of mode
   // out or buffer, or an unconnected port of mode inout, then the
   // effective value of S is the same as the driving value of S.
   if (n->flags & NET_F_EFFECTIVE)
      put_effective(m, n, nexus_driving(n));

   // If S is an unconnected port of mode in, the effective value of S
   // is given by the default value associated with S.
}

static inline bool scope_is_verilog_block(const rt_scope_t *scope)
{
   if (scope == NULL || scope->where == NULL
       || tree_kind(scope->where) != T_BLOCK
       || tree_decls(scope->where) == 0)
      return false;

   tree_t h = tree_decl(scope->where, 0);
   return tree_kind(h) == T_HIER && tree_kind(tree_ref(h)) == T_VERILOG;
}

static void calculate_initial_value(rt_model_t *m, rt_nexus_t *n)
{
   if (unlikely(n->signal->shared.flags & SIG_F_PACKED)) {
      rt_signal_t *s = n->signal;
      memcpy(s->shared.data + s->shared.size, s->shared.data, s->shared.size);
      return;
   }

   if (n->n_sources == 0 && n->outputs == NULL && n->pending == NULL
       && !(n->flags & (NET_F_EFFECTIVE | NET_F_FORCED))
       && (n->flags & NET_F_HAS_INITIAL)
       && n->last_event == TIME_HIGH) {
      // Effective and initial values were initialised identically in
      // init_signal_in_scope; skip the redundant comparison and avoid
      // faulting the unused VHDL 'LAST_VALUE copy for large Verilog memories.
      n->active_delta = m->iteration;
      const size_t valuesz = (size_t)n->size * n->width;
      if (valuesz < 65536 || !scope_is_verilog_block(n->signal->parent))
         memcpy(nexus_last_value(n), nexus_effective(n), valuesz);
      return;
   }

   calculate_driving_value(m, n);

   if (n->flags & NET_F_EFFECTIVE) {
      // Driving and effective values must be calculated separately
      assert(n->flags & NET_F_PENDING);
   }
   else {
      // Effective value is always the same as the driving value
      memcpy(nexus_last_value(n), nexus_effective(n), n->size * n->width);
   }
}

static void update_rank(rt_nexus_t *n, int min)
{
   if (n->rank >= min)
      return;
   else if (min > MAX_RANK)
      fatal_at(tree_loc(n->signal->where), "signal rank is greater "
               "than the maximum supported %d", MAX_RANK);

   // Avoid infinite recursion if the net contains cycles
   n->rank = MAX_RANK;

   for (rt_source_t *o = n->outputs; o; o = o->chain_output) {
      switch (o->tag) {
      case SOURCE_PORT:
         update_rank(o->u.port.output, min + 1);
         break;
      default:
         should_not_reach_here();
      }
   }

   n->rank = min;
}

cover_data_t *get_coverage(rt_model_t *m)
{
   return m->cover;
}

#if TRACE_SIGNALS
static void dump_one_signal(rt_model_t *m, rt_scope_t *scope, rt_signal_t *s,
                            tree_t alias)
{
   rt_nexus_t *n = &(s->nexus);

   LOCAL_TEXT_BUF tb = tb_new();
   if (is_signal_scope(scope))
      tb_printf(tb, "%s.", istr(scope->name));
   tb_cat(tb, istr(tree_ident(alias ?: s->where)));
   if (alias != NULL)
      tb_append(tb, '*');

   for (int nth = 0; nth < s->n_nexus; nth++, n = n->chain) {
      int n_outputs = 0;
      for (rt_source_t *s = n->outputs; s != NULL; s = s->chain_output)
         n_outputs++;

      const void *driving = NULL;
      if (n->flags & NET_F_EFFECTIVE)
         driving = nexus_driving(n);

      fprintf(stderr, "%-20s %-5d %-4d %-7d %-7d %-4d ",
              nth == 0 ? tb_get(tb) : "+",
              n->width, n->size, n->n_sources, n_outputs, n->rank);

      if (s->shared.flags & SIG_F_PACKED) {
         fprintf(stderr, "[packed %u bits]\n", s->bit_width);
         continue;
      }

      if (n->event_delta == m->iteration && n->last_event == m->now)
         fprintf(stderr, "%s -> ", fmt_nexus(n, nexus_last_value(n)));

      fputs(fmt_nexus(n, nexus_effective(n)), stderr);

      if (driving != NULL)
         fprintf(stderr, " (%s)", fmt_nexus(n, driving));

      fputs("\n", stderr);
   }
}

static void dump_signals(rt_model_t *m, rt_scope_t *scope)
{
   if (scope->signals.count == 0 && scope->children.count == 0)
      return;

   if (!is_signal_scope(scope)) {
      const char *sname = istr(scope->name);
      fprintf(stderr, "== %s ", sname);
      for (int pad = 74 - strlen(sname); pad > 0; pad--)
         fputc('=', stderr);
      fputc('\n', stderr);

      fprintf(stderr, "%-20s %5s %4s %7s %7s %4s %s\n",
              "Signal", "Width", "Size", "Sources", "Outputs", "Rank", "Value");
   }

   for (int i = 0; i < scope->signals.count; i++)
      dump_one_signal(m, scope, scope->signals.items[i], NULL);

   for (int i = 0; i < scope->aliases.count; i++) {
      rt_alias_t *a = scope->aliases.items[i];
      dump_one_signal(m, scope, a->signal, a->where);
   }

   for (int i = 0; i < scope->children.count; i++) {
      rt_scope_t *c = scope->children.items[i];
      if (is_signal_scope(c))
         dump_signals(m, c);
   }

   for (int i = 0; i < scope->children.count; i++) {
      rt_scope_t *c = scope->children.items[i];
      if (!is_signal_scope(c))
         dump_signals(m, c);
   }
}
#endif   // TRACE_SIGNALS

static text_buf_t *signal_full_name(rt_signal_t *s)
{
   text_buf_t *tb = tb_new();
   if (is_signal_scope(s->parent))
      tb_printf(tb, "%s.", istr(s->parent->name));
   tb_cat(tb, istr(tree_ident(s->where)));
   return tb;
}

static void check_undriven_std_logic(rt_nexus_t *n)
{
   // Print a warning if any STD_LOGIC signal has multiple sources one
   // of which is an undriven port with initial value 'U'. The resolved
   // value will then always be 'U' which often confuses users.

   if (n->n_sources < 2 || !(n->signal->shared.flags & SIG_F_STD_LOGIC))
      return;

   rt_signal_t *undriven = NULL;
   for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
      if (s->tag == SOURCE_PORT) {
         rt_nexus_t *input = s->u.port.input;
         if (input->n_sources == 0) {
            const unsigned char *init = nexus_effective(input), *p = init;
            for (; *p == 0 && p < init + input->width; p++);

            if (p == init + input->width)
               undriven = s->u.port.input->signal;
         }
      }
   }

   if (undriven == NULL)
      return;

   LOCAL_TEXT_BUF sig_name = signal_full_name(n->signal);
   LOCAL_TEXT_BUF port_name = signal_full_name(undriven);

   const loc_t *sig_loc = tree_loc(n->signal->where);
   rt_scope_t *sig_scope = n->signal->parent;
   for (; is_signal_scope(sig_scope); sig_scope = sig_scope->parent)
      sig_loc = tree_loc(sig_scope->where);

   const loc_t *port_loc = tree_loc(undriven->where);
   rt_scope_t *port_scope = undriven->parent;
   for (; is_signal_scope(port_scope); port_scope = port_scope->parent)
      port_loc = tree_loc(port_scope->where);

   diag_t *d = diag_new(DIAG_WARN, sig_loc);
   diag_printf(d, "%ssignal %s has %d sources including port %s which has "
               "initial value 'U' and no driver in instance %s",
               n->signal->n_nexus > 1 ? "sub-element of " : "",
               tb_get(sig_name), n->n_sources,
               tb_get(port_name), istr(tree_ident(port_scope->where)));
   diag_hint(d, sig_loc, "signal %s declared here", tb_get(sig_name));
   diag_hint(d, port_loc, "sourced by port %s which always contributes 'U'",
             tb_get(port_name));
   diag_hint(d, NULL, "the resolved value will always be 'U' which was almost "
             "certainly not intended");
   diag_emit(d);

   // Prevent multiple warnings for the same signal
   n->signal->shared.flags &= ~SIG_F_STD_LOGIC;
}

static void create_processes(rt_model_t *m, rt_scope_t *s)
{
   for (int i = 0; i < s->children.count; i++) {
      if (s->children.items[i]->kind == SCOPE_INSTANCE)
         create_processes(m, s->children.items[i]);
   }

   if (s->kind != SCOPE_INSTANCE)
      return;

   tree_t hier = tree_decl(s->where, 0);
   assert(tree_kind(hier) == T_HIER);

   LOCAL_TEXT_BUF tb = tb_new();
   get_path_name(s, tb);

   ident_t path = ident_new(tb_get(tb));
   ident_t sym_prefix = tree_ident2(hier);

   const int nstmts = tree_stmts(s->where);
   for (int i = 0; i < nstmts; i++) {
      tree_t t = tree_stmt(s->where, i);
      switch (tree_kind(t)) {
      case T_PROCESS:
         {
            ident_t name = tree_ident(t);
            ident_t sym = ident_prefix(sym_prefix, name, '.');
            if (jit_is_fused_proc(m->jit, ident_prefix(s->name, name, '.'))) {
               m->has_fused = true;
               break;
            }
            if (s->vhdl_core_mute == NULL
                && (rt_svcore_is_root_scope(m, s) || rt_svcore_is_shell_scope(m, s))
                && !mir_contains_unit(jit_get_mir(m->jit), sym)) {
               m->has_fused = true;
               break;
            }

            rt_proc_t *p = xcalloc(sizeof(rt_proc_t));
            p->where     = t;
            p->name      = ident_prefix(path, ident_downcase(name), ':');
            p->scope     = s;
            p->privdata  = mptr_new(m->mspace, "process privdata");

            if (s->vhdl_core_mute != NULL
                && !vhdl_core_proc_is_observer(t)
                && !(s->vhdl_obs_procs != NULL
                     && hset_contains(s->vhdl_obs_procs, t)))
               p->vhdl_core_mute = s->vhdl_core_mute;

            p->closure.handle = jit_lazy_compile(m->jit, sym);
            p->closure.nargs = 1;
            p->closure.args[0].pointer = NULL;

            p->wakeable.kind      = W_PROC;
            p->wakeable.pending   = false;
            p->wakeable.delayed   = false;
            p->wakeable.postponed = !!(tree_flags(t) & TREE_F_POSTPONED);

            APUSH(s->procs, p);
         }
         break;

      case T_PSL_DIRECT:
         {
            psl_node_t psl = tree_psl(t);

            const psl_kind_t kind = psl_kind(psl);
            if (kind != P_ASSERT && kind != P_ASSUME && kind != P_COVER)
               continue;

            ident_t name = tree_ident(t);
            if (!m->checker_verify
                && jit_is_fused_proc(m->jit, ident_prefix(s->name, name, '.'))) {
               m->has_fused = true;
               break;
            }
            ident_t sym = ident_prefix(sym_prefix, name, '.');

            rt_prop_t *p = xcalloc(sizeof(rt_prop_t));
            p->where    = tree_psl(t);
            p->handle   = jit_lazy_compile(m->jit, sym);
            p->scope    = s;
            p->name     = sym;
            p->label    = name;
            p->privdata = mptr_new(m->mspace, "property privdata");

            p->wakeable.kind    = W_PROPERTY;
            p->wakeable.pending = false;
            p->wakeable.delayed = false;

            APUSH(s->properties, p);
         }
         break;

      default:
         break;
      }
   }
}

bool model_was_reset(rt_model_t *m)
{
   return m->was_reset;
}

void model_reset(rt_model_t *m)
{
   MODEL_ENTRY(m);

   // A model holds the state of one simulation run: its processes and
   // thread TLAB are created here and not released until model_free
   assert(!m->was_reset);
   m->was_reset = true;

   // Re-read options as these may have changed
   m->stop_delta = opt_get_int(OPT_STOP_DELTA);
   m->shuffle    = opt_get_int(OPT_SHUFFLE_PROCS);

   rorder_enable(opt_get_int(OPT_REPORT_ORDER));

   __trace_on = opt_get_int(OPT_RT_TRACE);
   sync_quiet(m);

   m->sv_poll_mem_dirty = true;
   m->sv_poll_susp_dirty = false;

   create_processes(m, m->root);

   nvc_rusage(&m->ready_rusage);

   // Initialisation is described in LRM 93 section 12.6.4

   m->proc_seq = 0;
   m->mt_sva_enabled = false;
   m->svsim_mt_enabled = false;
   m->sva_mt_skip = 0;
   m->sva_batch.count = 0;
   m->sva_batch_tmp.count = 0;
   m->ccone_verify_active.count = 0;
   if (unlikely(m->svsim == NULL && m->tcheck_stages.count > 0)) {
      for (uint32_t i = 0; i < m->tcheck_stages.count; i++)
         model_tcheck_stage_attach_kernel(m, i);
   }

   reset_scope(m, m->root);

   // An always_comb or always_latch procedure runs once at time zero after
   // all the initial and always procedures have started, so its first
   // writes are events for the ones waiting for them
   for (int i = 0; i < m->comb_late.count; i++)
      reset_process(m, m->comb_late.items[i]);
   ACLEAR(m->comb_late);

   if (m->force_stop) {
      rorder_window_end();
      return;   // Error in intialisation
   }

   model_finalize_net_aliases(m, true);

   m->mt_sva_enabled = (opt_get_int(OPT_SIM_THREADS) > 1);
   m->svsim_mt_enabled = m->mt_sva_enabled;

#if TRACE_SIGNALS > 0
   if (__trace_on)
      dump_signals(m, m->root);
#endif

   TRACE("calculate initial signal values");

   model_thread_t *thread = model_thread(m);
   thread->tlab = model_tlab_acquire(m);

   // The signals in the model are updated as follows in an order such
   // that if a given signal R depends upon the current value of another
   // signal S, then the current value of S is updated prior to the
   // updating of the current value of R.

   for (rt_nexus_t *n = m->nexuses; n != NULL; n = n->chain) {
      // The initial value of each driver is the default value of the signal
      if (n->n_sources > 0) {
         for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
            if (s->tag == SOURCE_DRIVER)
               copy_value_ptr(n, &(s->u.driver.waveforms.value),
                              nexus_effective(n));
         }
      }

      if (n->rank > 0 || n->n_sources > 1)
         heap_insert(m->driving_heap, n->rank, n);
      else {
         calculate_initial_value(m, n);
         check_undriven_std_logic(n);
      }
   }

   while (heap_size(m->driving_heap) > 0) {
      rt_nexus_t *n = heap_extract_min(m->driving_heap);
      calculate_initial_value(m, n);
      check_undriven_std_logic(n);
   }

   // Update effective values after all initial driving values calculated
   while (heap_size(m->effective_heap) > 0) {
      rt_nexus_t *n = heap_extract_min(m->effective_heap);
      n->flags &= ~NET_F_PENDING;

      calculate_effective_value(m, n);
   }

   if (unlikely(m->svsim != NULL
                && (m->path_stages.count > 0 || m->tcheck_stages.count > 0))) {
      rt_svsim_adopt_stages(m, m->svsim);
      if (m->tcheck_stages.count > 0)
         rt_svsim_adopt_tchecks(m, m->svsim);
      rt_svsim_prune_unused_pub(m->svsim);
   }

   path_stage_reset_all(m, false);

   if (unlikely(m->svsim != NULL))
      rt_svsim_stamp_t0(m->svsim);

   for (int i = 0; i < m->reschedq.count; i++)
      (*m->reschedq.tasks[i].fn)(m, m->reschedq.tasks[i].arg);
   m->reschedq.count = 0;

   path_stage_reset_all(m, true);

   tlab_reset(thread->tlab);   // No allocations can be live past here

   if (m->islands != NULL || m->svsim != NULL || m->svcore != NULL) {
      // Keep in_reset set while islands/svcore/svsim publish initial values so
      // update_driving_outputs propagates across multi-hop component ports even
      // though m->iteration is -1 (which truncates delta_cycle_t event_delta).
      m->in_reset = true;
      rt_island_reset_all(m->islands);
      if (unlikely(m->svcore != NULL))
         rt_svcore_reset(m, m->svcore);
      if (unlikely(m->svsim != NULL))
         rt_svsim_reset(m, m->svsim);

      for (unsigned pass = 0; pass < 16; pass++) {
         bool progress = false;
         if (m->islands != NULL
             && !rt_island_eval_sv_reset(m->jit, m, m->islands, thread->tlab,
                                         pass == 0, &progress)) {
            m->force_stop = true;
            break;
         }
         if (unlikely(m->svsim != NULL)
             && !rt_svsim_eval_reset(m, m->svsim, pass == 0, &progress)) {
            m->force_stop = true;
            break;
         }
         if (unlikely(m->svcore != NULL)
             && !rt_svcore_eval_reset(m, m->svcore, pass == 0, &progress)) {
            m->force_stop = true;
            break;
         }
         bool drained = false;
         do {
            for (int i = 0; i < m->reschedq.count; i++) {
               (*m->reschedq.tasks[i].fn)(m, m->reschedq.tasks[i].arg);
               drained = true;
            }
            m->reschedq.count = 0;
            while (heap_size(m->driving_heap) > 0) {
               rt_nexus_t *n = heap_extract_min(m->driving_heap);
               update_driving(m, n, true);
               drained = true;
            }
            while (heap_size(m->effective_heap) > 0) {
               rt_nexus_t *n = heap_extract_min(m->effective_heap);
               update_effective(m, n);
               drained = true;
            }
         } while (m->reschedq.count > 0);
         tlab_reset(thread->tlab);
         if (!progress && !drained)
            break;
      }
      m->in_reset = false;
      if (m->islands != NULL)
         rt_island_mark_sv_reset_edges(m->islands);
      if (unlikely(m->svsim != NULL)) {
         rt_svsim_mark_reset_edges(m->svsim);
         if (m->path_stages.count > 0)
            path_stage_sync_post_svsim_reset(m);
      }
      if (unlikely(m->svcore != NULL))
         rt_svcore_mark_reset_edges(m->svcore);
   }

   rorder_window_end();

   run_callbacks(m, END_OF_INITIALISATION);
}

static void update_property(rt_model_t *m, rt_prop_t *prop)
{
   TRACE("update property %pi state %s", prop->name,
         trace_states(&prop->state));

   rt_wakeable_t *obj = &(prop->wakeable);

   if (obj->trigger != NULL && !run_trigger(m, obj->trigger))
      return;   // Filtered

   model_thread_t *thread = model_thread(m);
   assert(thread->tlab != NULL);

   thread->active_obj = obj;
   thread->active_scope = prop->scope;

   jit_scalar_t args[] = {
      { .pointer = *mptr_get(prop->privdata) ?: (void *)-1 },
      { .pointer = *mptr_get(prop->scope->privdata) },
      { .integer = -1 },
   };

   mask_clearall(&prop->newstate);
   prop->strong = false;

   const bool verify_psl = unlikely(m->checker_verify && m->islands != NULL);
   ident_t verify_key = verify_psl
      ? ident_prefix(prop->scope->name, prop->label, '.') : NULL;
   const int64_t a_before = verify_psl
      ? get_vhdl_assert_count(SEVERITY_ERROR) : 0;
   const uint32_t c_before = verify_psl
      ? rt_island_verify_psl_cov_count(m->islands, verify_key) : 0;
   bool k_aborted = false;

   size_t bit = -1;
   while (mask_iter(&prop->state, &bit)) {
      args[2].integer = bit;

      if (!jit_vfastcall(m->jit, prop->handle, args, ARRAY_LEN(args),
                         NULL, 0, thread->tlab)) {
         m->force_stop = true;
         k_aborted = true;
      }
   }

   tlab_reset(thread->tlab);   // No allocations can be live past here

   thread->active_obj = NULL;
   thread->active_scope = NULL;

   TRACE("new state %s%s", trace_states(&prop->newstate),
         prop->strong ? " strong" : "");

   mask_copy(&prop->state, &prop->newstate);

   if (verify_psl) {
      uint64_t k_mask = 0;
      for (size_t b = 0; b < 64 && b < prop->state.size; b++) {
         if (mask_test(&prop->state, b))
            k_mask |= UINT64_C(1) << b;
      }
      const int64_t a_after = get_vhdl_assert_count(SEVERITY_ERROR);
      const uint32_t k_fails = (uint32_t)(a_after - a_before)
         + (k_aborted ? 1u : 0u);
      const uint32_t c_after =
         rt_island_verify_psl_cov_count(m->islands, verify_key);
      rt_island_verify_psl_kernel(m, m->islands, verify_key, k_mask,
                                  prop->strong, k_fails,
                                  c_after - c_before, k_aborted);
   }

   m->liveness |= prop->strong;
}

static inline void reg_pin(rt_wakeable_t *obj, void **pending)
{
   proc_pin(obj);

   if (obj->kind == W_PROC) {
      rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
      if (unlikely(p->task != NULL))
         sv_task_note_reg(p, pending);
   }
}

static inline void reg_unpin(rt_wakeable_t *obj, void **pending)
{
   proc_unpin(obj);

   if (obj->kind == W_PROC) {
      rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
      if (unlikely(p->task != NULL))
         sv_task_drop_reg(p, pending);
   }
}

static void note_wait(rt_model_t *m, rt_proc_t *proc)
{
   // Gives the order in which wake_order_cmp sorts the processes
   proc->wait_seq = ++(m->wait_seq);
}

static void pending_build_index(rt_pending_t *p)
{
   // A long list of wakeables has a hash table so that a process can be
   // added and removed without searching for it

   free(p->index);

   unsigned size = 32;
   while (size < p->max * 2)
      size *= 2;

   p->index = xcalloc_array(size, sizeof(uint32_t));
   p->index_size = size;
   p->index_used = 0;

   const unsigned mask = size - 1;
   for (unsigned i = 0; i < p->count; i++) {
      if (p->wake[i] == NULL)
         continue;

      unsigned h = mix_bits_64((uintptr_t)p->wake[i]) & mask;
      while (p->index[h] != 0)
         h = (h + 1) & mask;

      p->index[h] = i + 1;
      p->index_used++;
   }
}

static inline void pending_index_erase(rt_pending_t *p, unsigned h)
{
   // Backward-shift deletion avoids tombstones so lookups stay short
   const unsigned mask = p->index_size - 1;
   unsigned cur = h;
   for (unsigned next = (cur + 1) & mask; ; next = (next + 1) & mask) {
      const uint32_t e = p->index[next];
      if (e == 0) {
         p->index[cur] = 0;
         break;
      }

      const unsigned ideal = mix_bits_64((uintptr_t)p->wake[e - 1]) & mask;
      if (((cur - ideal) & mask) < ((next - ideal) & mask)) {
         p->index[cur] = e;
         cur = next;
      }
   }

   assert(p->index_used > 0);
   p->index_used--;
}

static inline void pending_shrink_tail(rt_pending_t *p)
{
   while (p->count > 0 && p->wake[p->count - 1] == NULL)
      p->count--;

   if (p->first_free > p->count)
      p->first_free = p->count;
}

static inline bool is_vlog_proc(const rt_wakeable_t *w)
{
   return w->kind == W_PROC
      && container_of(w, const rt_proc_t, wakeable)->verilog;
}

static void pending_clear(rt_pending_t *p, unsigned slot)
{
   rt_wakeable_t *obj = p->wake[slot];
   assert(obj != NULL);

   if (is_vlog_proc(obj)) {
      assert(p->n_vlog_proc > 0);
      p->n_vlog_proc--;
   }

   if (p->index != NULL) {
      const unsigned mask = p->index_size - 1;
      for (unsigned h = mix_bits_64((uintptr_t)obj) & mask; ;
           h = (h + 1) & mask) {
         if (p->index[h] == slot + 1) {
            pending_index_erase(p, h);
            break;
         }
         assert(p->index[h] != 0);
      }
   }

   p->wake[slot] = NULL;

   if (slot < p->first_free)
      p->first_free = slot;
   if (slot + 1 == p->count)
      pending_shrink_tail(p);
}

static void sched_event(rt_model_t *m, void **pending, rt_wakeable_t *obj)
{
   if (obj->kind == W_PROC) {
      rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
      if (unlikely(p->verilog))
         note_wait(m, p);
   }

   if (*pending == NULL) {
      *pending = tag_pointer(obj, 1);
      reg_pin(obj, pending);
   }
   else if (pointer_tag(*pending) == 1) {
      rt_wakeable_t *cur = untag_pointer(*pending, rt_wakeable_t);
      if (cur == obj)
         return;

      reg_pin(obj, pending);

      rt_pending_t *p = xmalloc_flex(sizeof(rt_pending_t), PENDING_MIN,
                                     sizeof(rt_wakeable_t *));
      p->max = PENDING_MIN;
      p->count = 2;
      p->first_free = 2;
      p->index_size = p->index_used = 0;
      p->n_vlog_proc = (unsigned)is_vlog_proc(cur)
         + (unsigned)is_vlog_proc(obj);
      p->index = NULL;
      p->wake[0] = cur;
      p->wake[1] = obj;

      *pending = tag_pointer(p, 0);
   }
   else {
      rt_pending_t *p = untag_pointer(*pending, rt_pending_t);
      unsigned insert_h = 0;
      DEBUG_ONLY(bool have_h = false);

      if (p->index == NULL) {
         for (unsigned i = 0; i < p->count; i++) {
            if (p->wake[i] == obj)
               return;
         }
      }
      else {
         const unsigned mask = p->index_size - 1;
         unsigned h = mix_bits_64((uintptr_t)obj) & mask;
         for (; ; h = (h + 1) & mask) {
            const uint32_t e = p->index[h];
            if (e == 0) {
               insert_h = h;
               DEBUG_ONLY(have_h = true);
               break;
            }
            if (p->wake[e - 1] == obj)
               return;
         }
      }

      reg_pin(obj, pending);

      // Slots are reused lowest first so processes wake in the order they
      // began waiting
      unsigned slot = p->first_free;
      while (slot < p->count && p->wake[slot] != NULL)
         slot++;

      p->first_free = slot + 1;

      if (slot == p->count && p->count == p->max) {
         p->max = MAX(PENDING_MIN, p->max * 2);
         p = xrealloc_flex(p, sizeof(rt_pending_t), p->max,
                           sizeof(rt_wakeable_t *));
         *pending = tag_pointer(p, 0);
      }

      if (slot == p->count) {
         assert(p->count < p->max);
         p->count++;
      }

      p->wake[slot] = obj;
      if (is_vlog_proc(obj))
         p->n_vlog_proc++;

      if (p->index != NULL) {
         if (p->index_used * 4 >= p->index_size * 3
             || p->index_size < p->max * 2)
            pending_build_index(p);
         else {
            assert(have_h && p->index[insert_h] == 0);
            p->index[insert_h] = slot + 1;
            p->index_used++;
         }
      }
      else if (p->count >= PENDING_INDEX_MIN)
         pending_build_index(p);
   }
}

static void clear_event(rt_model_t *m, void **pending, rt_wakeable_t *obj)
{
   if (pointer_tag(*pending) == 1) {
      rt_wakeable_t *wake = untag_pointer(*pending, rt_wakeable_t);
      if (wake == obj) {
         *pending = NULL;
         reg_unpin(obj, pending);
      }
   }
   else if (*pending != NULL) {
      rt_pending_t *p = untag_pointer(*pending, rt_pending_t);
      if (p->index == NULL) {
         for (unsigned i = 0; i < p->count; i++) {
            if (p->wake[i] == obj) {
               if (is_vlog_proc(obj)) {
                  assert(p->n_vlog_proc > 0);
                  p->n_vlog_proc--;
               }
               if (i + 1 < p->count)
                  memmove(&p->wake[i], &p->wake[i + 1],
                          (p->count - i - 1) * sizeof(rt_wakeable_t *));
               p->count--;
               p->wake[p->count] = NULL;
               if (p->first_free > i)
                  p->first_free--;
               pending_shrink_tail(p);
               reg_unpin(obj, pending);
               return;
            }
         }
      }
      else {
         const unsigned mask = p->index_size - 1;
         for (unsigned h = mix_bits_64((uintptr_t)obj) & mask; ;
              h = (h + 1) & mask) {
            const uint32_t e = p->index[h];
            if (e == 0)
               return;
            const unsigned slot = e - 1;
            if (p->wake[slot] == obj) {
               if (is_vlog_proc(obj)) {
                  assert(p->n_vlog_proc > 0);
                  p->n_vlog_proc--;
               }
               pending_index_erase(p, h);
               p->wake[slot] = NULL;
               if (slot < p->first_free)
                  p->first_free = slot;
               if (slot + 1 == p->count)
                  pending_shrink_tail(p);
               reg_unpin(obj, pending);
               return;
            }
         }
      }
   }
}

static rt_source_t *find_driver(rt_nexus_t *nexus, rt_proc_t *proc)
{
   // Try to find this process in the list of existing drivers
   for (rt_source_t *d = &(nexus->sources); d; d = d->chain_input) {
      if (d->tag == SOURCE_DRIVER && d->u.driver.proc == proc)
         return d;
   }

   return NULL;
}

static bool insert_transaction(rt_model_t *m, rt_nexus_t *nexus,
                               rt_source_t *source, waveform_t *w,
                               uint64_t when, uint64_t reject)
{
   waveform_t *last = &(source->u.driver.waveforms);
   waveform_t *it   = last->next;
   while (it != NULL && waveform_when(it) < when) {
      // If the current transaction is within the pulse rejection interval
      // and the value is different to that of the new transaction then
      // delete the current transaction
      const uint64_t it_when = waveform_when(it);
      assert(it_when >= m->now);
      const bool differ = (waveform_is_null(it) != waveform_is_null(w))
         || (!waveform_is_null(it) && !cmp_values(nexus, it->value, w->value));
      if (it_when >= when - reject && differ) {
         waveform_t *next = it->next;
         last->next = next;
         if (!waveform_is_null(it))
            free_value(nexus, it->value);
         free_waveform(m, it);
         it = next;
      }
      else {
         last = it;
         it = it->next;
      }
   }
   last->next = w;

   // Delete all transactions later than this
   // We could remove this transaction from the deltaq as well but the
   // overhead of doing so is probably higher than the cost of waking
   // up for the empty event
   bool already_scheduled = false;
   for (waveform_t *next; it != NULL; it = next) {
      next = it->next;
      already_scheduled |= (waveform_when(it) == when);
      if (!waveform_is_null(it))
         free_value(nexus, it->value);
      free_waveform(m, it);
   }

   return already_scheduled;
}

static void queue_waveform(rt_model_t *m, waveform_t *last, waveform_t *w)
{
   waveform_t *it = last->next;
   while (it != NULL && it->when <= w->when) {
      assert(it->when >= m->now);
      last = it;
      it = it->next;
   }
   w->next = last->next;
   last->next = w;
}

static bool will_observe_active(rt_nexus_t *n, const void *value, waveform_t *w)
{
   if (!cmp_bytes(value, value_ptr(n, &w->value), n->width * n->size))
      return true;

   if (n->flags & NET_F_EFFECTIVE)
      return true;

   return false;
}

static void unfast_driver(rt_model_t *m, rt_nexus_t *n, rt_source_t *d)
{
   if ((n->flags & NET_F_FAST_DRIVER) && d->fastqueued) {
      // A fast update to this driver is already scheduled so convert the
      // pending value to an ordinary transaction before queueing others
      waveform_t *w0 = alloc_waveform(m);
      w0->when  = m->now;
      w0->next  = NULL;
      w0->value = alloc_value(m, n);

      const uint8_t *prev = value_ptr(n, &(d->u.driver.waveforms.value));
      copy_value_ptr(n, &w0->value, prev);

      assert(d->u.driver.waveforms.next == NULL);
      d->u.driver.waveforms.next = w0;
   }

   n->flags &= ~NET_F_FAST_DRIVER;
}

static void sched_driver(rt_model_t *m, rt_nexus_t *n, uint64_t after,
                         uint64_t reject, const void *value, rt_proc_t *proc)
{
   if (after == 0 && (n->flags & NET_F_FAST_DRIVER)) {
      rt_source_t *d = &(n->sources);
      assert(n->n_sources == 1);

      waveform_t *w = &d->u.driver.waveforms;
      d->was_active = (w->when == m->now) && (n->active_delta == m->iteration);
      w->when = m->now;
      assert(w->next == NULL);

      rt_signal_t *signal = n->signal;
      rt_source_t *d0 = &(signal->nexus.sources);

      if (d->fastqueued)
         assert(m->quiet.next_is_delta);
      else if ((signal->shared.flags & NET_F_FAST_DRIVER) && d0->sigqueued) {
         assert(m->quiet.next_is_delta);
         d->fastqueued = 1;
      }
      else if (!will_observe_active(n, value, w)) {
         m->quiet.next_is_delta = true;
         n->active_delta = m->iteration + 1;
         return;
      }
      else if (signal->shared.flags & NET_F_FAST_DRIVER) {
         deferq_do(&m->driverq, async_fast_all_drivers, signal);
         m->quiet.next_is_delta = true;
         d0->sigqueued = 1;
         d->fastqueued = 1;
      }
      else {
         deferq_do(&m->driverq, async_fast_driver, d);
         m->quiet.next_is_delta = true;
         d->fastqueued = 1;
      }

      copy_value_ptr(n, &w->value, value);
   }
   else {
      rt_source_t *d = find_driver(n, proc);
      assert(d != NULL);

      unfast_driver(m, n, d);

      waveform_t *w = alloc_waveform(m);
      w->when  = m->now + after;
      w->next  = NULL;
      w->value = alloc_value(m, n);

      copy_value_ptr(n, &w->value, value);

      if (!insert_transaction(m, n, d, w, w->when, reject))
         deltaq_insert_driver(m, after, d);
   }
}

static void sched_disconnect(rt_model_t *m, rt_nexus_t *nexus, uint64_t after,
                             uint64_t reject, rt_proc_t *proc)
{
   rt_source_t *d = find_driver(nexus, proc);
   assert(d != NULL);

   const uint64_t when = m->now + after;

   // Need update_driver to clear disconnected flag
   unfast_driver(m, nexus, d);

   waveform_t *w = alloc_waveform(m);
   w->when = when | WAVEFORM_NULL_BIT;   // Use high bit to represent null
   w->next = NULL;
   w->value.qword = 0;

   if (!insert_transaction(m, nexus, d, w, when, reject))
      deltaq_insert_driver(m, after, d);
}

static void async_watch_callback(rt_model_t *m, void *arg)
{
   rt_watch_t *w = arg;

   assert(w->wakeable.pending);
   w->wakeable.pending = false;

   if (w->wakeable.zombie) {
      if (w->owns_user)
         free(w->user_data);
      free(w);
   }
   else if (unlikely(mtp.on)) {
      const mtp_phase_t ph = mtp_classify_fn((void *)w->fn, MTP_WATCH);
      const mtp_phase_t prev = mtp_enter(ph);
      mtp.runs[ph]++;
      (*w->fn)(m->now, w->signals[0], w, w->user_data);
      MTP_LEAVE(prev);
   }
   else
      (*w->fn)(m->now, w->signals[0], w, w->user_data);
}

static void async_timeout_callback(rt_model_t *m, void *arg)
{
   rt_callback_t *cb = arg;
   (*cb->fn)(m, cb->user);
   free(cb);
}

static void async_run_process(rt_model_t *m, void *arg)
{
   rt_proc_t *proc = arg;

   assert(proc->wakeable.pending);
   proc->wakeable.pending = false;

   run_process(m, proc);
}

static void async_update_property(rt_model_t *m, void *arg)
{
   rt_prop_t *prop = arg;

   assert(prop->wakeable.pending);
   prop->wakeable.pending = false;

   update_property(m, prop);
}

static bool heap_delete_proc_cb(uint64_t key, void *value, void *search)
{
   if (pointer_tag(value) != EVENT_PROCESS)
      return false;

   return untag_pointer(value, rt_proc_t) == search;
}

static bool run_trigger(rt_model_t *m, rt_trigger_t *t)
{
   if (t->epoch == m->trigger_epoch)
      return t->result.integer != 0;   // Cached

   switch (t->kind) {
   case FUNC_TRIGGER:
      {
         tlab_t tlab = jit_null_tlab(m->jit);
         if (!jit_vfastcall(m->jit, t->handle, t->args, t->nargs,
                            &t->result, 1, &tlab))
            m->force_stop = true;
         if (unlikely(tlab.mem_dirty))
            m->sv_poll_mem_dirty = true;

         TRACE("run trigger %p %pi ==> %"PRIi64, t,
               jit_get_name(m->jit, t->handle), t->result.integer);
      }
      break;

   case OR_TRIGGER:
      {
         rt_trigger_t *left = t->args[0].pointer;
         rt_trigger_t *right = t->args[1].pointer;
         t->result.integer = run_trigger(m, left) || run_trigger(m, right);

         TRACE("or trigger %p ==> %"PRIi64, t, t->result.integer);
      }
      break;

   case CMP_TRIGGER:
      {
         rt_signal_t *s = t->args[0].pointer;
         uint32_t offset = t->args[1].integer;
         int64_t right = t->args[2].integer;

#define COMPARE_SCALAR(type) do {                                       \
            const type *data = (type *)s->shared.data;                  \
            t->result.integer = (data[offset] == right);                \
      } while (0)

         FOR_ALL_SIZES(s->nexus.size, COMPARE_SCALAR);

         TRACE("cmp trigger %p ==> %"PRIi64, t, t->result.integer);
      }
      break;

   case STD_RISING_TRIGGER:
   case STD_FALLING_TRIGGER:
      {
         static const uint8_t x01[9] = { 1, 1, 2, 3, 1, 1, 2, 3, 1 };
         rt_signal_t *s = t->args[0].pointer;
         const uint32_t offset = t->args[1].integer;

         bool ev;
         if (likely(s->nexus.chain == NULL))
            ev = (s->nexus.last_event == m->now
                  && s->nexus.event_delta == m->iteration);
         else {
            rt_nexus_t *n = split_nexus(m, s, offset, 1);
            ev = (n->last_event == m->now && n->event_delta == m->iteration);
         }

         if (ev) {
            const uint8_t cur = ((const uint8_t *)s->shared.data)[offset];
            const uint8_t last =
               ((const uint8_t *)(s->shared.data + s->shared.size))[offset];
            if (likely(cur < 9 && last < 9)) {
               if (t->kind == STD_RISING_TRIGGER)
                  t->result.integer = (x01[cur] == 3 && x01[last] == 2);
               else
                  t->result.integer = (x01[cur] == 2 && x01[last] == 3);
            }
            else
               t->result.integer = 0;
         }
         else
            t->result.integer = 0;
      }
      break;

   case LEVEL_TRIGGER:
      {
         rt_signal_t *s = t->args[0].pointer;
         uint32_t offset = t->args[1].integer;
         int32_t count = t->args[2].integer;

         t->result.integer = 0;

         if (unlikely(s->shared.flags & SIG_F_PACKED)) {
            rt_nexus_t *n = &(s->nexus);
            if (n->last_event == m->now && n->event_delta == m->iteration) {
               if (offset == 0 && (uint32_t)count >= s->bit_width)
                  t->result.integer = 1;
               else if (offset < s->bit_width && count > 0) {
                  uint32_t cnt = (uint32_t)count;
                  if (cnt > s->bit_width - offset)
                     cnt = s->bit_width - offset;
                  const uint32_t lsb_off = s->bit_width - offset - cnt;
                  const int w0 = lsb_off / 64;
                  const int w1 = (lsb_off + cnt - 1) / 64;
                  const bool is4 = !!(s->shared.flags & SIG_F_PACKED4);
                  const int nwords = (s->bit_width + 63) / 64;
                  const uint64_t *eff_a = (const uint64_t *)s->shared.data;
                  const uint64_t *eff_b = is4 ? eff_a + nwords : NULL;
                  const uint64_t *last_a =
                     (const uint64_t *)(s->shared.data + s->shared.size);
                  const uint64_t *last_b = is4 ? last_a + nwords : NULL;
                  for (int w = w0; w <= w1; w++) {
                     const uint32_t d_start = (w == w0) ? (lsb_off % 64) : 0;
                     const uint32_t d_end =
                        (w == w1) ? ((lsb_off + cnt - 1) % 64) : 63;
                     const uint32_t span = d_end - d_start + 1;
                     const uint64_t wmask = (span == 64)
                        ? ~UINT64_C(0)
                        : (((UINT64_C(1) << span) - 1) << d_start);
                     if (((eff_a[w] ^ last_a[w]) & wmask)
                         || (is4 && ((eff_b[w] ^ last_b[w]) & wmask))) {
                        t->result.integer = 1;
                        break;
                     }
                  }
               }
            }
         }
         else if (s->last_event_seq == m->event_seq) {
            rt_nexus_t *n = split_nexus(m, s, offset, count);
            for (; count > 0; n = n->chain) {
               if (n->last_event == m->now && n->event_delta == m->iteration) {
                  t->result.integer = 1;
                  break;
               }

               count -= n->width;
               assert(count >= 0);
            }
         }

         TRACE("level trigger %pi+%d ==> %"PRIi64, tree_ident(s->where),
               offset, t->result.integer);
      }
      break;
   }

   t->epoch = m->trigger_epoch;

   return t->result.integer != 0;
}

static void procq_do(rt_model_t *m, rt_wakeable_t *obj, defer_fn_t fn,
                     void *arg)
{
   if (unlikely(obj->postponed || obj->reschedule || obj->observed
                || obj->reactive)) {
      if (obj->postponed && obj->latepost)
         deferq_do(&m->latepostq, fn, arg);
      else if (obj->postponed)
         deferq_do(obj->kind == W_WATCH ? &m->tcheckq : &m->postponedq,
                   fn, arg);
      else if (obj->reschedule)
         deferq_do(&m->reschedq, fn, arg);
      else if (obj->observed) {
         deferq_do(&m->observedq, fn, arg);
         container_of(obj, rt_proc_t, wakeable)->wake_iter = m->iteration;
      }
      else {
         deferq_do(&m->reactiveq, fn, arg);
         container_of(obj, rt_proc_t, wakeable)->wake_iter = m->iteration;
      }
   }
   else {
      deferq_do(&m->procq, fn, arg);
      // A process woken by a blocking update runs in the next delta cycle,
      // except while the islands evaluate before the processes of this one
      m->quiet.next_is_delta |= m->blocking_update & !m->procq_is_current;
   }

   set_pending(obj);
}

void rt_model_wake_vhdl_muted(rt_model_t *m, uint8_t *flag)
{
   if (m == NULL || flag == NULL)
      return;
   unsigned dst = 0;
   for (unsigned i = 0; i < m->vhdl_skipped_procs.count; i++) {
      rt_proc_t *p = m->vhdl_skipped_procs.items[i];
      if (p->vhdl_core_mute != flag) {
         m->vhdl_skipped_procs.items[dst++] = p;
         continue;
      }
      p->vhdl_skip_queued = 0;
      if (p->wakeable.pending)
         continue;
      if (p->wakeable.postponed || p->wakeable.reschedule
          || p->wakeable.observed || p->wakeable.reactive)
         procq_do(m, &p->wakeable, async_run_process, p);
      else if (m->running_procq != NULL) {
         deferq_do(m->running_procq, async_run_process, p);
         set_pending(&p->wakeable);
      }
      else if (m->cycle_stage == CYCLE_POST_PROCS) {
         deferq_do(&m->reschedq, async_run_process, p);
         set_pending(&p->wakeable);
      }
      else {
         procq_do(m, &p->wakeable, async_run_process, p);
         if (m->process_queue_ran)
            m->quiet.next_is_delta = true;
      }
   }
   m->vhdl_skipped_procs.count = dst;
}

static void wake_vhdl_muted_proc(rt_model_t *m, rt_proc_t *p)
{
   p->vhdl_skip_queued = 0;
   if (p->wakeable.pending)
      return;
   if (p->wakeable.postponed || p->wakeable.reschedule
       || p->wakeable.observed || p->wakeable.reactive)
      procq_do(m, &p->wakeable, async_run_process, p);
   else if (m->running_procq != NULL) {
      deferq_do(m->running_procq, async_run_process, p);
      set_pending(&p->wakeable);
   }
   else if (m->cycle_stage == CYCLE_POST_PROCS) {
      deferq_do(&m->reschedq, async_run_process, p);
      set_pending(&p->wakeable);
   }
   else {
      procq_do(m, &p->wakeable, async_run_process, p);
      if (m->process_queue_ran)
         m->quiet.next_is_delta = true;
   }
}

void rt_model_wake_vhdl_muted_on_sig(rt_model_t *m, uint8_t *flag,
                                     rt_signal_t *sig)
{
   if (m == NULL || flag == NULL || sig == NULL)
      return;
   rt_nexus_t *n = &(sig->nexus);
   for (unsigned ni = 0; ni < sig->n_nexus && n != NULL; ni++, n = n->chain) {
      if (n->pending == NULL)
         continue;
      if (pointer_tag(n->pending) == 1) {
         rt_wakeable_t *obj = untag_pointer(n->pending, rt_wakeable_t);
         if (obj->kind == W_PROC && !obj->zombie) {
            rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
            if (p->vhdl_core_mute == flag)
               wake_vhdl_muted_proc(m, p);
         }
         continue;
      }
      const rt_pending_t *pend = untag_pointer(n->pending, rt_pending_t);
      for (int i = 0; i < pend->count; i++) {
         if (pend->wake[i] == NULL)
            continue;
         rt_wakeable_t *obj = untag_pointer(pend->wake[i], rt_wakeable_t);
         if (obj->kind == W_PROC && !obj->zombie) {
            rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
            if (p->vhdl_core_mute == flag)
               wake_vhdl_muted_proc(m, p);
         }
      }
   }
}

void rt_model_sync_vhdl_demote_port(rt_model_t *m, uint8_t *flag,
                                    rt_signal_t *sig)
{
   if (m == NULL || flag == NULL || sig == NULL
       || (sig->shared.flags & SIG_F_PACKED) != 0)
      return;
   // When svcore deposited onto a parent/wrapper output signal while the VHDL
   // region was promoted, the child's internal SOURCE_PORT signal still holds
   // its pre-promotion value.  If Mode-B later recomputes that same old value,
   // sched_island_publish()'s memcmp sees no change and skips propagating back
   // to the parent, leaving the parent stuck at the svcore value forever.
   // Sync any mismatched child port signal to match the parent's currently
   // visible value and mark its Mode-B owner dirty so a true change publishes
   // cleanly (with 'event) while an equal value produces zero spurious events.
   rt_nexus_t *nx = &(sig->nexus);
   for (unsigned ni = 0; ni < sig->n_nexus && nx != NULL; ni++, nx = nx->chain) {
      if (nx->n_sources == 0)
         continue;
      const size_t nbytes = (size_t)nx->width * nx->size;
      if (nbytes == 0)
         continue;
      const uint8_t *pbytes = nexus_effective(nx);
      for (rt_source_t *src = &(nx->sources); src != NULL;
           src = src->chain_input) {
         if (src->tag != SOURCE_PORT || src->disconnected
             || src->u.port.input == NULL)
            continue;
         rt_nexus_t *in = src->u.port.input;
         for (int depth = 0; depth < 8 && in != NULL; depth++) {
            rt_signal_t *isig = in->signal;
            if (isig == NULL || (isig->shared.flags & SIG_F_PACKED) != 0
                || (size_t)in->width * in->size != nbytes)
               break;
            uint8_t *ibytes = nexus_effective(in);
            uint8_t *ilast = nexus_last_value(in);
            if (memcmp(ibytes, pbytes, nbytes) != 0) {
               const bool is_isl_comb = (isig->shared.flags & SIG_F_ISLAND) != 0
                  && rt_island_vhdl_sig_is_comb(m, flag, isig);
               rt_proc_t *comb_drv = NULL;
               if (in->n_sources == 1 && in->sources.tag == SOURCE_DRIVER
                   && in->sources.u.driver.proc != NULL
                   && in->sources.u.driver.proc->vhdl_core_mute == flag
                   && !proc_is_vhdl_clocked(in->sources.u.driver.proc)) {
                  comb_drv = in->sources.u.driver.proc;
               }
               if (is_isl_comb || comb_drv != NULL) {
                  if (in->n_sources <= 1) {
                     memcpy(ibytes, pbytes, nbytes);
                     memcpy(ilast, pbytes, nbytes);
                  }
                  if (is_isl_comb)
                     rt_island_mark_vhdl_sig_stale(m, flag, isig);
                  if (comb_drv != NULL)
                     wake_vhdl_muted_proc(m, comb_drv);
               }
            }
            if (in->n_sources == 1 && in->sources.tag == SOURCE_PORT
                && !in->sources.disconnected)
               in = in->sources.u.port.input;
            else
               break;
         }
      }
   }
}

void rt_model_sync_vhdl_demote_driver(rt_model_t *m, uint8_t *flag,
                                      rt_signal_t *sig, int offset,
                                      const void *values, size_t count)
{
   if (m == NULL || flag == NULL || sig == NULL || count == 0
       || (sig->shared.flags & SIG_F_PACKED) != 0)
      return;
   // When svcore updated a non-island VHDL state signal while the region was
   // muted, deposit_signal() updates the effective copy but leaves the muted
   // kernel driver's current waveform value stale.  Sync single-source muted
   // SOURCE_DRIVERs so subsequent Mode-B assignments do not compare equal to
   // the stale pre-promotion waveform and silently drop the update.
   RT_LOCK(sig->lock);
   rt_nexus_t *n = split_nexus(m, sig, offset, count);
   const uint8_t *vptr = values;
   for (; count > 0; n = n->chain) {
      assert(count >= n->width);
      count -= n->width;
      const size_t valuesz = (size_t)n->size * n->width;
      if (n->n_sources == 1 && n->sources.tag == SOURCE_DRIVER
          && !n->sources.disconnected
          && n->sources.u.driver.proc != NULL
          && n->sources.u.driver.proc->vhdl_core_mute == flag) {
         uint8_t *dv = value_ptr(n, &(n->sources.u.driver.waveforms.value));
         memcpy(dv, vptr, valuesz);
         if ((n->flags & NET_F_EFFECTIVE) && !(n->flags & NET_F_FORCED))
            memcpy(nexus_driving(n), vptr, valuesz);
      }
      vptr += valuesz;
   }
}

bool rt_signal_has_force(rt_model_t *m, rt_signal_t *s)
{
   if (s == NULL)
      return false;
   if ((s->shared.flags & SIG_F_ISLAND) && m != NULL && m->islands != NULL
       && rt_island_is_forced(m->islands, s, 0, s->shared.size))
      return true;
   rt_nexus_t *n = &(s->nexus);
   for (unsigned i = 0; i < s->n_nexus && n != NULL; i++, n = n->chain) {
      if (n->flags & NET_F_FORCED)
         return true;
   }
   return false;
}

static void async_edge_callback(rt_model_t *m, void *arg)
{
   rt_watch_t *w = arg;

   assert(w->wakeable.pending);
   w->wakeable.pending = false;

   const bool edge = w->edge_seen;
   w->edge_seen = false;

   if (w->wakeable.zombie) {
      if (w->owns_user)
         free(w->user_data);
      free(w);
   }
   else if (m->now == 0)
      (*w->fn)(m->now, w->signals[0], w, w->user_data);
   else
      rt_island_edge_watch_fire(m, w, edge);
}

static void watch_note_range(rt_model_t *m, rt_watch_t *w)
{
   // The elements of the signal whose nexus had the event which woke the
   // watch, or all of them when the wakeup did not come from a nexus

   if (likely(!w->track_range))
      return;

   const rt_nexus_t *n = m->wake_nexus;
   if (n == NULL || n->signal != w->signals[0]
       || (n->signal->shared.flags & SIG_F_PACKED)) {
      w->range_lo = 0;
      w->range_hi = UINT32_MAX;
   }
   else {
      const uint32_t first = n->offset / n->size;   // Offset is in bytes
      w->range_lo = MIN(w->range_lo, first);
      w->range_hi = MAX(w->range_hi, first + n->width);
   }
}

static void wakeup_one(rt_model_t *m, rt_wakeable_t *obj)
{
   if (obj->pending) {
      // Already scheduled
      if (unlikely(obj->kind == W_WATCH))
         watch_note_range(m, container_of(obj, rt_watch_t, wakeable));
      return;
   }

   if (likely(obj->kind == W_PROC)) {
      rt_proc_t *proc = container_of(obj, rt_proc_t, wakeable);
      if (unlikely(m->wakeup_filter != 0)) {
         if ((m->wakeup_filter & WF_SKIP_COMB) && proc->comb)
            return;
         if ((m->wakeup_filter & WF_T0_SUPPRESS) && !proc->comb
             && !obj->reschedule)
            return;
      }

      TRACE("%s %sprocess %s", obj->reschedule ? "reschedule" : "wakeup",
            obj->postponed ? "postponed " : "", istr(proc->name));

      if (unlikely(proc->wakeable.delayed)) {
         // This process was already scheduled to run at a later
         // time so we need to delete it from the simulation queue
         heap_delete(m->eventq_heap, heap_delete_proc_cb, proc);
         proc->wakeable.delayed = false;
      }

      if (unlikely(m->blocking_update && !m->procq_is_current)
          && tree_kind(proc->where) == T_PARAM) {
         // A Verilog process changed the source of this conversion so
         // run it with the signal updates in the next delta cycle
         deferq_do(&m->driverq, async_run_process, proc);
         set_pending(obj);
         m->quiet.next_is_delta = true;
      }
      else
         procq_do(m, obj, async_run_process, proc);
      return;
   }

   switch (obj->kind) {
   case W_PROC:
      should_not_reach_here();

   case W_PROPERTY:
      {
         rt_prop_t *prop = container_of(obj, rt_prop_t, wakeable);
         TRACE("wakeup property %s", istr(prop->name));
         procq_do(m, obj, async_update_property, prop);
      }
      break;

   case W_WATCH:
      {
         rt_watch_t *w = container_of(obj, rt_watch_t, wakeable);
         if (likely(w->inline_island_input)) {
            rt_island_input_watch_inline(m, w->user_data, m->blocking_update);
            break;
         }
         else if (unlikely(w->inline_svsim_input)) {
            // Input of the svsim engine: copied and marked at once, so
            // the continuous assignments it feeds settle in this delta
            rt_svsim_input_watch(m, w);
            break;
         }
         else if (unlikely(w->inline_svcore_input)) {
            rt_svcore_input_watch(m, w);
            break;
         }
         else if (unlikely(w->inline_edge)) {
            // A Verilog edge is detected when the value changes, like a
            // trigger, so a change and a change back in one region is
            // still an edge, and a change that is not an edge schedules
            // nothing; the callback runs when it would otherwise.  At
            // time zero the callback tests the edge itself, as the arming
            // of the domains during reset expects.
            if (m->now > 0)
               w->edge_seen = rt_island_edge_watch_hit(m, w);
            if (m->now == 0 || w->edge_seen)
               procq_do(m, obj, async_edge_callback, w);
            break;
         }
         if (unlikely(w->edge_filter != 0)) {
            // A hit can still be refused by tcheck_watch_edge_match: the
            // first value of the signal at time zero is not an edge
            __builtin_prefetch(w->user_data);
            const rt_signal_t *es = w->signals[0];
            const uint8_t cur = es->shared.data[0] & 3u;
            const uint8_t old = es->shared.data[es->shared.size] & 3u;
            const bool pos = (w->edge_filter == 1);
            const bool hit = pos
               ? ((old == 0 && cur != 0) || (cur == 1 && old != 1))
               : ((old == 1 && cur != 1) || (cur == 0 && old != 0));
            if (!hit) {
               if (unlikely(w->inline_stamp_now == m->now))
                  (void)tcheck_watch_edge_match(m, w);
               break;
            }
            if (likely(m->now > 0)) {
               if (!tcheck_watch_edge_hit(m, w))
                  break;
            }
            else if (!tcheck_watch_edge_match(m, w))
               break;
         }

         TRACE("wakeup %svalue change callback %p %s",
               obj->postponed ? "postponed " : "", w, debug_symbol_name(w->fn));

         watch_note_range(m, w);

         assert(!w->wakeable.zombie);
         procq_do(m, obj, async_watch_callback, w);
      }
      break;

   case W_TRANSFER:
      {
         rt_transfer_t *t = container_of(obj, rt_transfer_t, wakeable);
         TRACE("wakeup signal transfer for %s",
               istr(tree_ident(t->target->signal->where)));

         procq_do(m, obj, async_transfer_signal, t);
      }
      break;

   case W_TRIGGER:
      {
         rt_trigger_t *t = container_of(obj, rt_trigger_t, wakeable);
         TRACE("wakeup trigger %p", t);

         if (!m->blocking_update) {
            if (unlikely(m->wakeup_filter & WF_T0_SUPPRESS))
               break;
            deferq_do(&m->triggerq, async_run_trigger, t);
            set_pending(obj);
         }
         else if (t->level_only) {
            if (unlikely(m->wakeup_filter & WF_T0_SUPPRESS)) {
               wakeup_all(m, &(t->pending));
               break;
            }
            t->result.integer = 1;
            t->epoch = m->trigger_epoch;
            wakeup_all(m, &(t->pending));
         }
         else if (!(m->wakeup_filter & WF_T0_SUPPRESS) && run_trigger(m, t))
            wakeup_all(m, &(t->pending));
      }
      break;
   }
}

typedef struct {
   rt_wakeable_t *wake;
   uint64_t       key;
} wake_entry_t;

static inline uint64_t wake_order_key(const rt_wakeable_t *w)
{
   // Non-Verilog wakeables sort first (key 0) in pending-list order;
   // Verilog processes follow in wait_seq order (IEEE 1800-2017 4.7).
   if (w->kind == W_PROC) {
      const rt_proc_t *p = container_of(w, const rt_proc_t, wakeable);
      if (p->verilog)
         return p->wait_seq + 1;
   }
   return 0;
}

static void wake_merge_sort(wake_entry_t *arr, int n)
{
   wake_entry_t *tmp LOCAL = xmalloc_array(n, sizeof(wake_entry_t));
   wake_entry_t *src = arr, *dst = tmp;

   for (int width = 1; width < n; width *= 2) {
      for (int i = 0; i < n; i += 2 * width) {
         const int mid = MIN(i + width, n);
         const int end = MIN(i + 2 * width, n);
         int a = i, b = mid, out = i;
         while (a < mid && b < end) {
            if (src[a].key <= src[b].key)
               dst[out++] = src[a++];
            else
               dst[out++] = src[b++];
         }
         while (a < mid)
            dst[out++] = src[a++];
         while (b < end)
            dst[out++] = src[b++];
      }
      wake_entry_t *swap = src;
      src = dst;
      dst = swap;
   }

   if (src != arr)
      memcpy(arr, src, n * sizeof(wake_entry_t));
}

__attribute__((noinline))
static void wakeup_all_ordered(rt_model_t *m, rt_pending_t *p)
{
   const unsigned count = p->count;
   wake_entry_t stack_buf[64];
   wake_entry_t *heap_buf = NULL;
   wake_entry_t *order = count <= ARRAY_LEN(stack_buf)
      ? stack_buf
      : (heap_buf = xmalloc_array(count, sizeof(wake_entry_t)));

   int n = 0;
   bool sorted = true;
   uint64_t prev_key = 0;

   for (unsigned i = 0; i < count; i++) {
      rt_wakeable_t *w = p->wake[i];
      if (w == NULL)
         continue;
      if (unlikely(w->forked && w->zombie)) {
         proc_unpin(w);
         pending_clear(p, i);
         continue;
      }

      const uint64_t k = wake_order_key(w);
      if (k < prev_key)
         sorted = false;
      prev_key = k;

      order[n].wake = w;
      order[n].key = k;
      n++;
   }

   if (!sorted) {
      if (n <= 32) {
         // Stable insertion sort for small unsorted lists
         for (int i = 1; i < n; i++) {
            const wake_entry_t key = order[i];
            int j = i - 1;
            for (; j >= 0 && order[j].key > key.key; j--)
               order[j + 1] = order[j];
            order[j + 1] = key;
         }
      }
      else
         wake_merge_sort(order, n);
   }

   for (int i = 0; i < n; i++)
      wakeup_one(m, order[i].wake);

   free(heap_buf);
}

static void wakeup_all(rt_model_t *m, void **pending)
{
   if (pointer_tag(*pending) == 1) {
      rt_wakeable_t *wake = untag_pointer(*pending, rt_wakeable_t);
      if (unlikely(wake->forked && wake->zombie)) {
         // A forked process which was stopped while it waited
         *pending = NULL;
         proc_unpin(wake);
      }
      else
         wakeup_one(m, wake);
   }
   else if (*pending != NULL) {
      rt_pending_t *p = untag_pointer(*pending, rt_pending_t);
      const unsigned count = p->count;
      if (count == 0)
         return;

      if (likely(!m->has_verilog)) {
         for (unsigned i = 0; i < count; i++) {
            rt_wakeable_t *w = p->wake[i];
            if (w != NULL)
               wakeup_one(m, w);
         }
      }
      else if (likely(p->n_vlog_proc == 0)) {
         for (unsigned i = 0; i < count; i++) {
            rt_wakeable_t *w = p->wake[i];
            if (w == NULL)
               continue;
            if (unlikely(w->forked && w->zombie)) {
               proc_unpin(w);
               pending_clear(p, i);
               continue;
            }
            wakeup_one(m, w);
         }
      }
      else
         wakeup_all_ordered(m, p);
   }
}

static inline void set_event_flag(rt_model_t *m, rt_signal_t *s);

static void notify_event(rt_model_t *m, rt_nexus_t *n)
{
   if (likely(!(m->wakeup_filter & WF_T0_SUPPRESS))) {
      n->last_event = m->now;
      n->event_delta = m->iteration;
      if (unlikely(m->has_level_trigger)
          && !(n->signal->shared.flags & SIG_F_PACKED))
         n->signal->last_event_seq = m->event_seq;
      if (unlikely(mtp.on))
         mtp.events++;

      // Triggers run synchronously in blocking update phase
      if (unlikely(m->blocking_update))
         m->trigger_epoch++;

      if (n->flags & NET_F_CACHE_EVENT)
         set_event_flag(m, n->signal);

      sv_poll_notify_sig(n->signal);
   }

   m->wake_nexus = n;
   wakeup_all(m, &(n->pending));
   m->wake_nexus = NULL;
}

static void put_effective(rt_model_t *m, rt_nexus_t *n, const void *value)
{
   TRACE("update %s effective value %s", trace_nexus(n), fmt_nexus(n, value));

   unsigned char *eff = nexus_effective(n);
   unsigned char *last = nexus_last_value(n);

   const size_t valuesz = n->size * n->width;

   n->active_delta = m->iteration;

   if (!cmp_bytes(eff, value, valuesz)) {
      copy2(last, eff, value, valuesz);
      notify_event(m, n);
   }
}

static void enqueue_effective(rt_model_t *m, rt_nexus_t *n)
{
   if (n->flags & NET_F_PENDING)
      return;

   n->flags |= NET_F_PENDING;
   heap_insert(m->effective_heap, MAX_RANK - n->rank, n);
}

static void update_effective(rt_model_t *m, rt_nexus_t *n)
{
   n->active_delta = m->iteration;
   n->flags &= ~NET_F_PENDING;
   if (unlikely(mtp.on))
      mtp.nupd_eff++;

   calculate_effective_value(m, n);

   if (n->n_sources > 0) {
      for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
         if (s->tag != SOURCE_PORT)
            continue;
         else if (s->u.port.input->flags & NET_F_INOUT)
            enqueue_effective(m, s->u.port.input);
      }
   }
}

static void put_driving(rt_model_t *m, rt_nexus_t *n, const void *value)
{
   if (n->flags & NET_F_EFFECTIVE) {
      TRACE("update %s driving value %s", trace_nexus(n), fmt_nexus(n, value));

      memcpy(nexus_driving(n), value, n->size * n->width);

      n->flags &= ~NET_F_HAS_INITIAL;

      // May already be pending if a Verilog process drove this net twice
      enqueue_effective(m, n);
   }
   else
      put_effective(m, n, value);
}

static void defer_driving_update(rt_model_t *m, rt_nexus_t *n)
{
   // The pending flag is also set when only the effective value is
   // waiting to be updated, which does not recalculate the driving value
   if ((n->flags & NET_F_PENDING) && !(n->flags & NET_F_EFFECTIVE))
      return;

   TRACE("defer %s driving value update", trace_nexus(n));
   heap_insert(m->driving_heap, n->rank, n);
   n->flags |= NET_F_PENDING;
}

static inline void update_driving_outputs(rt_model_t *m, rt_nexus_t *n)
{
   // Update output ports if the effective value must be calculated
   // separately or there was an event on this signal
   const bool update_output_ports = !!(n->flags & NET_F_EFFECTIVE)
      || (n->event_delta == m->iteration && n->last_event == m->now)
      || m->in_reset;

   for (rt_source_t *o = n->outputs; o; o = o->chain_output) {
      switch (o->tag) {
      case SOURCE_PORT:
         if (update_output_ports)
            update_driving(m, o->u.port.output, false);
         break;
      case SOURCE_ACTIVE:
         wakeup_one(m, o->u.wakeable);
         break;
      default:
         should_not_reach_here();
      }
   }
}

static void update_driving(rt_model_t *m, rt_nexus_t *n, bool safe)
{
   if (n->n_sources == 1 || safe) {
      n->active_delta = m->iteration;
      n->flags &= ~NET_F_PENDING;
      if (unlikely(mtp.on))
         mtp.nupd_drv++;

      calculate_driving_value(m, n);
      update_driving_outputs(m, n);
   }
   else
      defer_driving_update(m, n);
}

static void update_driver(rt_model_t *m, rt_nexus_t *n, rt_source_t *source)
{
   waveform_t *w_now  = &(source->u.driver.waveforms);
   waveform_t *w_next = w_now->next;

   if (likely(w_next != NULL && w_next->when == m->now)) {
      if (!waveform_is_null(w_now))
         free_value(n, w_now->value);
      *w_now = *w_next;
      free_waveform(m, w_next);
      source->disconnected = 0;
      update_driving(m, n, false);
   }
   else if (unlikely(w_next != NULL
                     && w_next->when == (m->now | WAVEFORM_NULL_BIT))) {
      // Disconnect source due to null transaction
      if (!waveform_is_null(w_now))
         free_value(n, w_now->value);
      *w_now = *w_next;
      free_waveform(m, w_next);
      source->disconnected = 1;
      update_driving(m, n, false);
   }
}

static void fast_update_driver(rt_model_t *m, rt_nexus_t *nexus)
{
   rt_source_t *src = &(nexus->sources);

   if (likely(nexus->flags & NET_F_FAST_DRIVER)) {
      // Preconditions for fast driver updates
      assert(nexus->n_sources == 1);
      assert(src->tag == SOURCE_DRIVER);
      assert(src->u.driver.waveforms.next == NULL);
      assert(!(nexus->flags & NET_F_FORCED));
      assert(!src->disconnected);

      if (likely((nexus->flags & NET_F_R_IDENT)
                 || nexus->signal->resolution == NULL)) {
         nexus->active_delta = m->iteration;
         nexus->flags &= ~NET_F_PENDING;
         if (unlikely(mtp.on))
            mtp.nupd_drv++;

         put_driving(m, nexus,
                     value_ptr(nexus, &(src->u.driver.waveforms.value)));
         update_driving_outputs(m, nexus);
      }
      else
         update_driving(m, nexus, false);
   }
   else
      update_driver(m, nexus, src);

   assert(src->fastqueued);
   src->fastqueued = 0;
}

static void fast_update_all_drivers(rt_model_t *m, rt_signal_t *signal)
{
   assert(signal->shared.flags & NET_F_FAST_DRIVER);

   rt_nexus_t *n = &(signal->nexus);
   assert(n->sources.sigqueued);
   n->sources.sigqueued = 0;

   int count = 0;
   for (int i = 0; i < signal->n_nexus; i++, n = n->chain) {
      if (n->sources.fastqueued) {
         fast_update_driver(m, n);
         count++;
      }
   }

   if (count < signal->n_nexus >> 1) {
      // Unlikely to be worth the iteration cost
      signal->shared.flags &= ~NET_F_FAST_DRIVER;
   }
}

static void update_pseudo_source(rt_model_t *m, rt_source_t *src)
{
   assert(src->tag == SOURCE_FORCING || src->tag == SOURCE_DEPOSIT);

   rt_nexus_t *n = src->u.pseudo.nexus;
   waveform_t *w_now = &(src->u.pseudo.waveforms);

   if (w_now->next != NULL && w_now->next->when == m->now) {
      waveform_t *w_next = w_now->next;
      free_value(n, w_now->value);
      *w_now = *w_next;
      free_waveform(m, w_next);
      src->disconnected = 0;
   }
   else {
      assert(w_now->next == NULL || w_now->next->when > m->now);
      src->disconnected = !(n->flags & NET_F_FORCED);
      w_now->when = m->now;
   }

   update_driving(m, n, false);
}

static void async_update_driver(rt_model_t *m, void *arg)
{
   rt_source_t *src = arg;
   update_driver(m, src->u.driver.nexus, src);
}

static void async_fast_driver(rt_model_t *m, void *arg)
{
   rt_source_t *src = arg;
   fast_update_driver(m, src->u.driver.nexus);
}

static void async_fast_all_drivers(rt_model_t *m, void *arg)
{
   rt_signal_t *signal = arg;
   fast_update_all_drivers(m, signal);
}

static void async_pseudo_source(rt_model_t *m, void *arg)
{
   rt_source_t *src = arg;
   if (src->u.pseudo.nexus != NULL && src->u.pseudo.nexus->signal != NULL) {
      rt_signal_t *sig = src->u.pseudo.nexus->signal;
      if (unlikely(sig->shared.flags & SIG_F_VHDL_CORE)) {
         if (src->tag == SOURCE_FORCING)
            rt_svcore_vhdl_on_sig_force(m, sig);
         else if (src->tag == SOURCE_DEPOSIT && !src->internal_pub)
            rt_svcore_vhdl_on_sig_write(m, sig);
      }
   }
   update_pseudo_source(m, src);
}

static void async_transfer_signal(rt_model_t *m, void *arg)
{
   rt_transfer_t *t = arg;

   assert(t->wakeable.pending);
   t->wakeable.pending = false;

   rt_nexus_t *n = t->target;
   char *vptr = nexus_effective(t->source);
   for (int count = t->count; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      sched_driver(m, n, t->after, t->reject, vptr, t->proc);
      vptr += n->width * n->size;
   }
}

static void async_run_trigger(rt_model_t *m, void *arg)
{
   rt_trigger_t *t = arg;

   assert(t->wakeable.pending);
   t->wakeable.pending = false;

   if (t->level_only) {
      t->result.integer = 1;
      t->epoch = m->trigger_epoch;
      wakeup_all(m, &(t->pending));
   }
   else if (run_trigger(m, t))
      wakeup_all(m, &(t->pending));
}

static void iteration_limit_proc_cb(void *fn, void *arg, void *extra)
{
   diag_t *d = extra;
   rt_proc_t *proc = NULL;

   if (fn == async_run_process)
      proc = arg;
   else if (fn == async_transfer_signal) {
      rt_transfer_t *t = arg;
      proc = t->proc;
   }

   if (proc == NULL)
      return;

   const loc_t *loc = tree_loc(proc->where);
   diag_hint(d, loc, "process %s is active", istr(proc->name));
}

static void iteration_limit_driver_cb(void *fn, void *arg, void *extra)
{
   diag_t *d = extra;
   tree_t decl = NULL;

   if (fn == async_update_driver || fn == async_fast_driver) {
      rt_source_t *src = arg;
      if (src->tag == SOURCE_DRIVER)
         decl = src->u.driver.nexus->signal->where;
   }
   else if (fn == async_fast_all_drivers) {
      rt_signal_t *s = arg;
      decl = s->where;
   }

   if (decl == NULL)
      return;

   diag_hint(d, tree_loc(decl), "driver for %s %s is active",
             tree_kind(decl) == T_PORT_DECL ? "port" : "signal",
             istr(tree_ident(decl)));
}

static void reached_iteration_limit(rt_model_t *m)
{
   diag_t *d = diag_new(DIAG_FATAL, NULL);

   diag_printf(d, "limit of %d delta cycles reached", m->stop_delta);

   deferq_scan(&m->procq, iteration_limit_proc_cb, d);
   deferq_scan(&m->reschedq, iteration_limit_proc_cb, d);
   deferq_scan(&m->driverq, iteration_limit_driver_cb, d);
   if (unlikely(m->svsim != NULL))
      rt_svsim_limit_hints(m->svsim, d);

   diag_hint(d, NULL, "you can increase this limit with $bold$--stop-delta$$");
   diag_emit(d);

   m->force_stop = true;
}

static inline void set_event_flag(rt_model_t *m, rt_signal_t *s)
{
   // The signals with the flag set are kept in a list so that the flag can
   // be cleared again without visiting every signal that caches events
   if (!(s->shared.flags & SIG_F_EVENT_FLAG)) {
      s->shared.flags |= SIG_F_EVENT_FLAG;
      APUSH(m->eventsigs, s);
   }
}

static void sync_event_cache(rt_model_t *m)
{
   // Only the signals whose event flag is set need to be visited

   unsigned keep = 0;
   for (int i = 0; i < m->eventsigs.count; i++) {
      rt_signal_t *s = m->eventsigs.items[i];
      assert(s->shared.flags & SIG_F_CACHE_EVENT);
      assert(s->shared.flags & SIG_F_EVENT_FLAG);

      const bool event = s->nexus.last_event == m->now
         && s->nexus.event_delta == m->iteration;

      TRACE("sync event flag %d for %s", event, istr(tree_ident(s->where)));

      if (event)
         m->eventsigs.items[keep++] = s;
      else
         s->shared.flags &= ~SIG_F_EVENT_FLAG;
   }

   ARESIZE(m->eventsigs, keep);
}

static void sv_poll_end_cycle(rt_model_t *m)
{
   // Conditions are checked again in the delta cycle following any activity.
   // A cycle where every process that ran was a poller which went straight
   // back to waiting has changed nothing, which lets an otherwise idle
   // simulation finish.

   const unsigned total_watched =
      sv_watched_sig_only.count + sv_watched_mem.count;
   const unsigned total_pollers = sv_pollers.count + total_watched;
   const bool idle = sv_pollers_woken > 0
      && sv_procs_run == sv_pollers_woken
      && total_pollers == sv_pollers_kept + sv_pollers_woken
      && sv_pollers_fired == 0
      && m->nonblockq.count == 0 && m->nb_packed_q.count == 0
      && m->inactiveq.count == 0;

   sv_procs_run = 0;
   sv_pollers_woken = 0;
   sv_pollers_fired = 0;

   if (total_pollers == 0 || idle) {
      sv_pollers_kept = total_pollers;
      if (idle) {
         m->sv_poll_mem_dirty = false;
         m->sv_poll_susp_dirty = false;
         if (sv_sig_dirty_q.count > 0) {
            for (unsigned i = 0; i < sv_sig_dirty_q.count; i++)
               sv_sig_dirty_q.items[i]->watch->in_dirty_q = 0;
            sv_sig_dirty_q.count = 0;
            sv_sig_dirty_gen++;
         }
      }
      return;
   }

   // Conditions are checked again in the order they began waiting.
   // Signal-only pollers wake only via per-signal dirty notification;
   // memory-watching pollers are scanned only on MACRO_MEM_DIRTY.
   const bool susp_dirty = m->sv_poll_susp_dirty;
   const bool mem_dirty = m->sv_poll_mem_dirty;

   if (sv_pollers.count == 0
       && sv_sig_dirty_q.count == 0
       && (!mem_dirty || sv_watched_mem.count == 0)
       && !susp_dirty
       && sv_watched_defer.count == 0) {
      sv_pollers_kept = total_pollers;
      m->sv_poll_mem_dirty = false;
      return;
   }

   // 1. Drain signal-dirty pollers (both signal-only and mixed sig+mem).
   if (sv_sig_dirty_q.count > 0) {
      while (sv_sig_dirty_q.count > 0) {
         rt_proc_t *p = sv_sig_dirty_q.items[--sv_sig_dirty_q.count];
         sv_watch_t *w = p->watch;
         assert(w != NULL && w->in_watched && w->in_dirty_q);
         w->in_dirty_q = 0;

         const rt_wakeable_t *obj = &(p->wakeable);
         if (unlikely(obj->forked && obj->zombie)) {
            sv_watch_poller_unlink(p);
            continue;
         }

         bool unchanged = false;
         if (likely(!obj->interrupted && !obj->pending
                    && obj->trigger == NULL
                    && (!susp_dirty || !sv_task_is_suspended(p))))
            unchanged = sv_watch_fast_unchanged(w);

         if (!unchanged) {
            sv_watch_poller_unlink(p);
            APUSH(sv_wake_buf, p);
         }
      }
      sv_sig_dirty_gen++;
   }

   // 2. Scan memory-watching pollers only when non-signal memory changed.
   if (mem_dirty && sv_watched_mem.count > 0) {
      for (unsigned i = 0; i < sv_watched_mem.count; ) {
         sv_watch_poller_t e = sv_watched_mem.items[i];
         rt_proc_t *p = e.proc;
         const rt_wakeable_t *obj = &(p->wakeable);

         if (unlikely(obj->forked && obj->zombie)) {
            sv_watch_poller_unlink(p);
            continue;
         }

         if (likely(!obj->interrupted && !obj->pending
                    && obj->trigger == NULL
                    && (!susp_dirty || !sv_task_is_suspended(p)))) {
            bool unchanged;
            if (likely(e.sz0 != 0)) {
               unchanged = sv_poller_inline_eq(&e);
               if (unchanged && e.count > 1) {
                  const sv_watch_t *w = p->watch;
                  for (unsigned j = 1; j < w->count; j++) {
                     if (!sv_watch_item_unchanged(&w->items[j])) {
                        unchanged = false;
                        break;
                     }
                  }
               }
            }
            else
               unchanged = sv_watch_unchanged(p->watch);

            if (likely(unchanged)) {
               i++;
               continue;
            }
         }

         sv_watch_poller_unlink(p);
         APUSH(sv_wake_buf, p);
      }
   }

   // 3. Rare slow path: a parked process was suspended via process::suspend().
   if (unlikely(susp_dirty)) {
      for (unsigned i = 0; i < sv_watched_sig_only.count; ) {
         rt_proc_t *p = sv_watched_sig_only.items[i];
         const rt_wakeable_t *obj = &(p->wakeable);
         if (unlikely(obj->forked && obj->zombie)) {
            sv_watch_poller_unlink(p);
            continue;
         }
         if (obj->interrupted || obj->pending || obj->trigger != NULL
             || sv_task_is_suspended(p)) {
            sv_watch_poller_unlink(p);
            APUSH(sv_wake_buf, p);
            continue;
         }
         i++;
      }

      if (!mem_dirty) {
         for (unsigned i = 0; i < sv_watched_mem.count; ) {
            rt_proc_t *p = sv_watched_mem.items[i].proc;
            const rt_wakeable_t *obj = &(p->wakeable);
            if (unlikely(obj->forked && obj->zombie)) {
               sv_watch_poller_unlink(p);
               continue;
            }
            if (obj->interrupted || obj->pending || obj->trigger != NULL
                || sv_task_is_suspended(p)) {
               sv_watch_poller_unlink(p);
               APUSH(sv_wake_buf, p);
               continue;
            }
            i++;
         }
      }
   }

   // 4. Advance skipped-poll counters for parked pollers with pending defers.
   if (unlikely(sv_watched_defer.count > 0)) {
      for (unsigned i = 0; i < sv_watched_defer.count; ) {
         rt_proc_t *p = sv_watched_defer.items[i];
         if (sv_task_has_pending_defers(p)) {
            sv_task_note_skipped_poll(p);
            i++;
         }
         else {
            sv_watch_t *w = p->watch;
            rt_proc_t *last = sv_watched_defer.items[--sv_watched_defer.count];
            if (i < sv_watched_defer.count) {
               sv_watched_defer.items[i] = last;
               last->watch->defer_idx = i;
            }
            w->has_defer = 0;
         }
      }
   }

   // 5. Enqueue woken watched pollers in deterministic wait_seq order.
   unsigned woken = 0;
   if (sv_wake_buf.count > 0) {
      if (sv_wake_buf.count > 1) {
         for (unsigned i = 1; i < sv_wake_buf.count; i++) {
            rt_proc_t *key = sv_wake_buf.items[i];
            const uint64_t key_seq = key->wait_seq;
            unsigned j = i;
            while (j > 0 && sv_wake_buf.items[j - 1]->wait_seq > key_seq) {
               sv_wake_buf.items[j] = sv_wake_buf.items[j - 1];
               j--;
            }
            sv_wake_buf.items[j] = key;
         }
      }

      for (unsigned i = 0; i < sv_wake_buf.count; i++) {
         rt_proc_t *p = sv_wake_buf.items[i];
         p->poll_wake = 1;
         deltaq_insert_proc(m, 0, p);
         woken++;
      }
      sv_wake_buf.count = 0;
   }

   for (int i = 0; i < sv_pollers.count; i++) {
      rt_proc_t *p = sv_pollers.items[i];
      if (unlikely(p->wakeable.forked && p->wakeable.zombie))
         continue;

      p->poll_wake = 1;
      deltaq_insert_proc(m, 0, p);
      woken++;
   }

   ARESIZE(sv_pollers, 0);

   sv_pollers_woken = woken;
   sv_pollers_kept = sv_watched_sig_only.count + sv_watched_mem.count;
   m->sv_poll_mem_dirty = false;
   m->sv_poll_susp_dirty = false;
}

static rt_nexus_t *alias_hub_for_nexus(rt_model_t *m, rt_nexus_t *n);

static void notify_alias_init_events(rt_model_t *m, rt_nexus_t *n)
{
   if (n->n_sources == 0)
      return;

   for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
      if (s->tag == SOURCE_PORT
          && (s->u.port.input->flags & NET_F_INOUT)
          && tree_kind(s->u.port.input->signal->where) == T_VERILOG) {
         rt_nexus_t *inp = s->u.port.input;
         notify_event(m, inp);
         notify_alias_init_events(m, inp);
      }
   }
}

static bool packed_t0_known(const rt_signal_t *s)
{
   const uint32_t w = s->bit_width;
   const int nwords = (w + 63) / 64;
   if (s->shared.flags & SIG_F_PACKED2) {
      const uint64_t *abits = (const uint64_t *)s->shared.data;
      for (int j = 0; j < nwords; j++) {
         const uint64_t mask = (j == nwords - 1 && (w & 63))
            ? ((UINT64_C(1) << (w & 63)) - 1) : ~UINT64_C(0);
         if (abits[j] & mask)
            return true;
      }
   }
   else {
      const uint64_t *bbits = (const uint64_t *)s->shared.data + nwords;
      for (int j = 0; j < nwords; j++) {
         const uint64_t mask = (j == nwords - 1 && (w & 63))
            ? ((UINT64_C(1) << (w & 63)) - 1) : ~UINT64_C(0);
         if ((~bbits[j]) & mask)
            return true;
      }
   }
   return false;
}

static bool bytes_t0_known(const rt_signal_t *s, const unsigned char *eff,
                           size_t nbytes)
{
   if (s->shared.flags & SIG_F_STD_LOGIC)
      return true;
   if (s->shared.flags & SIG_F_TWO_STATE) {
      for (size_t j = 0; j < nbytes; j++) {
         if ((eff[j] & 3) == 1)
            return true;
      }
   }
   else {
      for (size_t j = 0; j < nbytes; j++) {
         if ((eff[j] & 2) == 0)
            return true;
      }
   }
   return false;
}

static void fire_init_events(rt_model_t *m)
{
   // A net driven to 0 or 1 when the simulation starts has an event so
   // processes waiting for it run in the next delta cycle whatever order
   // they were started in.  A net which is still z has not changed from
   // its initial value, nor has a two-state variable which is still zero.

   hset_t *seen_hubs = NULL;

   for (int i = 0; i < m->init_events.count; i++) {
      const init_event_t *ev = &(m->init_events.items[i]);

      if (unlikely(ev->signal->shared.flags & SIG_F_PACKED)) {
         rt_signal_t *s = ev->signal;
         rt_nexus_t *n = &(s->nexus);
         if (n->flags & NET_F_EFFECTIVE)
            continue;

         if (packed_t0_known(s)) {
            notify_event(m, n);
            m->quiet.next_is_delta = true;
         }
         continue;
      }

      int remaining = ev->count;
      rt_nexus_t *n = split_nexus(m, ev->signal, ev->offset, ev->count);
      for (; remaining > 0; n = n->chain) {
         remaining -= n->width;

         rt_nexus_t *hub = alias_hub_for_nexus(m, n);
         if (hub != NULL) {
            if (seen_hubs == NULL)
               seen_hubs = hset_new(16);
            if (hset_contains(seen_hubs, hub))
               continue;
            hset_insert(seen_hubs, hub);

            const unsigned char *eff = nexus_effective(hub);
            bool known = false;
            for (int j = 0; j < hub->size * hub->width; j++)
               known |= (eff[j] & 2) == 0;   // Neither x nor z

            if (known) {
               notify_alias_init_events(m, hub);
               m->quiet.next_is_delta = true;
            }
            continue;
         }

         if (n->flags & NET_F_EFFECTIVE)
            continue;

         const unsigned char *eff = nexus_effective(n);
         bool known = false;
         if (ev->signal->shared.flags & SIG_F_TWO_STATE) {
            for (int j = 0; j < n->size * n->width; j++)
               known |= (eff[j] & 3) == 1;   // Not the initial zero
         }
         else {
            for (int j = 0; j < n->size * n->width; j++)
               known |= (eff[j] & 2) == 0;   // Neither x nor z
         }

         if (known) {
            notify_event(m, n);
            m->quiet.next_is_delta = true;
         }
      }
   }

   if (seen_hubs != NULL)
      hset_free(seen_hubs);

   m->init_events.count = 0;
}

static void drain_nb_packed(rt_model_t *m);

static void reactive_sort(deferq_t *dq)
{
   for (int i = 1; i < dq->count; i++) {
      const defer_task_t key = dq->tasks[i];
      const rt_proc_t *kp = key.arg;
      int j = i - 1;
      for (; j >= 0; j--) {
         const rt_proc_t *jp = dq->tasks[j].arg;
         if (jp->wake_iter < kp->wake_iter
             || (jp->wake_iter == kp->wake_iter
                 && jp->wait_seq <= kp->wait_seq))
            break;
         dq->tasks[j + 1] = dq->tasks[j];
      }
      dq->tasks[j + 1] = key;
   }
}

static int sva_batch_cmp(const void *pa, const void *pb)
{
   const rt_sva_batch_item_t *a = pa;
   const rt_sva_batch_item_t *b = pb;
   if (a->proc->create_seq < b->proc->create_seq)
      return -1;
   if (a->proc->create_seq > b->proc->create_seq)
      return 1;
   return 0;
}

static void model_flush_sva_batch(rt_model_t *m)
{
   while (m->sva_batch.count > 0) {
      sva_batch_list_t work = m->sva_batch;
      m->sva_batch = m->sva_batch_tmp;
      m->sva_batch.count = 0;
      m->sva_batch_tmp = work;

      const uint32_t skip = rt_island_eval_sva_batch(
         m->jit, m, &m->islands, work.items, work.count,
         model_thread(m)->tlab);
      if (skip > 0)
         m->sva_mt_skip = skip;

      bool sorted = true;
      for (unsigned i = 1; i < work.count; i++) {
         if (work.items[i - 1].proc->create_seq
             > work.items[i].proc->create_seq) {
            sorted = false;
            break;
         }
      }

      if (!sorted) {
         if (work.count <= 32) {
            for (unsigned i = 1; i < work.count; i++) {
               const rt_sva_batch_item_t key = work.items[i];
               const uint32_t kseq = key.proc->create_seq;
               int j = (int)i - 1;
               while (j >= 0 && work.items[j].proc->create_seq > kseq) {
                  work.items[j + 1] = work.items[j];
                  j--;
               }
               work.items[j + 1] = key;
            }
         }
         else
            qsort(work.items, work.count, sizeof(rt_sva_batch_item_t),
                  sva_batch_cmp);
      }

      for (unsigned i = 0; i < work.count; i++) {
         const rt_sva_batch_item_t *it = &(work.items[i]);
         if (it->engine_owned && !sva_has_action(it->sva))
            continue;
         rt_proc_t *proc = it->proc;
         proc->wakeable.pending = true;
         deferq_do(&m->next_procq, async_run_process, proc);
      }
      m->sva_batch_tmp.count = 0;

      deferq_run_procs(m, &m->next_procq);
   }
}

void rt_model_push_sva_batch(rt_model_t *m, sva_t *sva, uint64_t leaves,
                             int disable, rt_proc_t *proc, bool engine_owned)
{
   rt_sva_batch_item_t item = {
      .sva            = sva,
      .leaves         = leaves,
      .disable        = disable,
      .proc           = proc,
      .engine_owned   = engine_owned,
      .already_ticked = false,
   };
   APUSH(m->sva_batch, item);
}

void rt_model_push_sva_wake(rt_model_t *m, sva_t *sva, rt_proc_t *proc)
{
   rt_sva_batch_item_t item = {
      .sva            = sva,
      .leaves         = 0,
      .disable        = 0,
      .proc           = proc,
      .engine_owned   = true,
      .already_ticked = true,
   };
   APUSH(m->sva_batch, item);
}

static void rt_checker_verify_ccone_step_end(rt_model_t *m);

static void run_resched_procs(rt_model_t *m)
{
   deferq_swap(&m->next_procq, &m->reschedq);
   deferq_run_procs(m, &m->next_procq);
   if (unlikely(m->sva_batch.count > 0))
      model_flush_sva_batch(m);
}

static bool model_eval_comb(rt_model_t *m, bool finishing)
{
   // Evaluate the continuous assignments that RTL islands and svsim
   // replace, with the kernel processes they wake on the reschedule queue,
   // until they settle.  At the start of a delta cycle the processes they
   // wake run in that cycle.  While finishing (the cycle that ran $finish)
   // they complete the cycle as the kernel continuous assignments they
   // replace do, and a process they wake needs a new delta cycle, which is
   // not run: so does an always_comb or always @* block that an island runs
   // as part of its evaluation.  Returns false when the simulation stops or,
   // while finishing, when the time step needs another delta cycle.

   if (unlikely(m->islands != NULL)) {
      m->procq_is_current = !finishing;
      rt_island_promote_deferred(m->islands);
      if (unlikely(m->has_verilog) && rt_island_has_sv_dirty(m->islands)) {
         for (unsigned pass = 0; pass < 16; pass++) {
            if (finishing && rt_island_sv_dirty_has_procs(m->islands)) {
               m->procq_is_current = false;
               return false;
            }
            if (!rt_island_eval_sv_dirty(m->jit, m, m->islands,
                                         model_thread(m)->tlab)) {
               m->force_stop = true;
               m->procq_is_current = false;
               return false;
            }
            const bool go2 = !m->force_stop || finishing;
            if (go2 && unlikely(rt_island_has_report_hits(m->islands)))
               rt_island_flush_reports(m, m->islands);
            if (go2 && m->reschedq.count > 0)
               run_resched_procs(m);
            rt_island_promote_deferred(m->islands);
            if (!rt_island_has_sv_dirty(m->islands))
               break;
         }
      }
      m->procq_is_current = false;
      if (unlikely(m->force_stop) && !finishing)
         return false;
   }

   if (unlikely(m->svsim != NULL)) {
      // Continuous assignments of the kernel woken by svsim outputs run
      // before the processes too, and may change svsim inputs
      // (and RTL islands woken by them)
      rt_svsim_set_update_loop(m->svsim, true);
      for (unsigned pass = 0; pass < 16; pass++) {
         const bool ok = finishing
            ? rt_svsim_eval_finish(m, m->svsim, SVSIM_SLOT_UPDATE)
            : rt_svsim_eval(m, m->svsim, SVSIM_SLOT_UPDATE);
         if (!ok) {
            rt_svsim_set_update_loop(m->svsim, false);
            m->force_stop = true;
            return false;
         }
         if (m->reschedq.count > 0)
            run_resched_procs(m);
         if (m->islands != NULL) {
            rt_island_promote_deferred(m->islands);
            if (rt_island_has_sv_dirty(m->islands)) {
               if (finishing && rt_island_sv_dirty_has_procs(m->islands)) {
                  rt_svsim_set_update_loop(m->svsim, false);
                  return false;
               }
               if (!rt_island_eval_sv_dirty(m->jit, m, m->islands,
                                            model_thread(m)->tlab)) {
                  rt_svsim_set_update_loop(m->svsim, false);
                  m->force_stop = true;
                  return false;
               }
               const bool go2 = !m->force_stop || finishing;
               if (go2 && unlikely(rt_island_has_report_hits(m->islands)))
                  rt_island_flush_reports(m, m->islands);
               if (go2 && m->reschedq.count > 0)
                  run_resched_procs(m);
               rt_island_promote_deferred(m->islands);
            }
         }
         if (!rt_svsim_has_dirty(m->svsim))
            break;
      }
      rt_svsim_set_update_loop(m->svsim, false);
   }

   if (unlikely(m->svcore != NULL && rt_svcore_has_update_dirty(m->svcore))) {
      // Evaluating combinational svcore regions replaces kernel continuous
      // assignments: keep procq_is_current set (while leaving blocking_update
      // untouched so W_TRIGGER behaves normally) so converted VHDL outputs
      // woken via deposit_signal run on reschedq in this delta cycle.
      m->procq_is_current = !finishing;
      for (unsigned pass = 0; pass < 16; pass++) {
         if (!rt_svcore_eval(m, m->svcore, SVCORE_SLOT_UPDATE)) {
            m->procq_is_current = false;
            m->force_stop = true;
            return false;
         }
         while (m->reschedq.count > 0) {
            run_resched_procs(m);
            while (heap_size(m->driving_heap) > 0) {
               rt_nexus_t *n = heap_extract_min(m->driving_heap);
               update_driving(m, n, true);
            }
            while (heap_size(m->effective_heap) > 0) {
               rt_nexus_t *n = heap_extract_min(m->effective_heap);
               update_effective(m, n);
            }
         }
         if (m->svsim != NULL && rt_svsim_has_dirty(m->svsim)) {
            rt_svsim_set_update_loop(m->svsim, true);
            const bool ok = finishing
               ? rt_svsim_eval_finish(m, m->svsim, SVSIM_SLOT_UPDATE)
               : rt_svsim_eval(m, m->svsim, SVSIM_SLOT_UPDATE);
            rt_svsim_set_update_loop(m->svsim, false);
            if (!ok) {
               m->procq_is_current = false;
               m->force_stop = true;
               return false;
            }
            if (m->reschedq.count > 0)
               run_resched_procs(m);
         }
         if (m->islands != NULL) {
            rt_island_promote_deferred(m->islands);
            if (rt_island_has_sv_dirty(m->islands)) {
               if (finishing && rt_island_sv_dirty_has_procs(m->islands)) {
                  m->procq_is_current = false;
                  return false;
               }
               if (!rt_island_eval_sv_dirty(m->jit, m, m->islands,
                                            model_thread(m)->tlab)) {
                  m->procq_is_current = false;
                  m->force_stop = true;
                  return false;
               }
               const bool go2 = !m->force_stop || finishing;
               if (go2 && unlikely(rt_island_has_report_hits(m->islands)))
                  rt_island_flush_reports(m, m->islands);
               if (go2 && m->reschedq.count > 0)
                  run_resched_procs(m);
               rt_island_promote_deferred(m->islands);
            }
         }
         if (!rt_svcore_has_update_dirty(m->svcore))
            break;
      }
      m->procq_is_current = false;
   }

   return true;
}

static bool model_finishing(rt_model_t *m)
{
   return unlikely(m->force_stop) && m->finished
      && (m->islands != NULL || m->svsim != NULL || m->svcore != NULL);
}

static void model_finish_settle(rt_model_t *m)
{
   // The time step that ran $finish ends with this delta cycle, as without
   // islands or svsim, where the continuous assignments run in the cycle
   // that changed their inputs: settle the islands and svsim before the
   // later regions of the step (non-blocking assignments, postponed) run.
   // Anything else that needs another delta cycle still ends the step

   if (!m->quiet.next_is_delta)
      return;
   else if (m->procq.count > 0 || m->driverq.count > 0
            || m->next_driverq.count > 0 || heap_size(m->driving_heap) > 0
            || heap_size(m->effective_heap) > 0)
      return;
   else if (m->islands != NULL && rt_island_has_vhdl_pending(m->islands))
      return;

   m->quiet.next_is_delta = false;

   if (m->reschedq.count > 0)
      run_resched_procs(m);

   if (!model_eval_comb(m, true)) {
      m->quiet.next_is_delta = true;
      return;
   }

   if (m->procq.count > 0 || m->reschedq.count > 0 || m->driverq.count > 0
       || m->next_driverq.count > 0 || heap_size(m->driving_heap) > 0
       || heap_size(m->effective_heap) > 0)
      m->quiet.next_is_delta = true;
   else if (m->islands != NULL && (rt_island_has_dirty(m->islands)
                                   || rt_island_has_ff_sample(m->islands)))
      m->quiet.next_is_delta = true;
   else if (m->svsim != NULL && rt_svsim_has_dirty(m->svsim))
      m->quiet.next_is_delta = true;
   else if (m->svcore != NULL && rt_svcore_has_pending(m->svcore))
      m->quiet.next_is_delta = true;
}

static inline __attribute__((always_inline))
void model_svsim_process_slot(rt_model_t *m, bool finishing)
{
   // Also when a process of this delta cycle stopped the simulation:
   // the flip-flops its edge triggered sample in this delta cycle and
   // the NBA region still commits (final blocks read the values)
   const bool ok = finishing
      ? rt_svsim_eval_finish(m, m->svsim, SVSIM_SLOT_PROCESS)
      : rt_svsim_eval(m, m->svsim, SVSIM_SLOT_PROCESS);
   if (!ok)
      m->force_stop = true;
   // What svsim outputs woke (kernel processes, assignments, islands)
   // runs in the next delta cycle
   if (rt_svsim_has_dirty(m->svsim) || heap_size(m->driving_heap) > 0
       || heap_size(m->effective_heap) > 0 || m->procq.count > 0
       || m->reschedq.count > 0
       || (m->islands != NULL && rt_island_has_dirty(m->islands)))
      m->quiet.next_is_delta = true;
}

static void model_cycle_body(rt_model_t *m, cycle_stage_t resume_stage)
{
   // Simulation cycle is described in LRM 93 section 12.6.4
   if (unlikely(resume_stage != CYCLE_IDLE)) {
      switch (resume_stage) {
      case CYCLE_PROCS:      goto resume_after_procs;
      case CYCLE_POST_PROCS: goto resume_after_post_procs;
      case CYCLE_INACTIVE:   goto resume_after_inactive;
      case CYCLE_NBA:        goto resume_after_nba;
      case CYCLE_POST_NBA:   goto next_delta;
      case CYCLE_TCHECK:     goto resume_after_tcheck;
      case CYCLE_POSTPONED:  goto resume_after_postponed;
      case CYCLE_LATEPOST:   goto resume_after_latepost;
      case CYCLE_END_STEP:   goto resume_after_end_step;
      default:               return;
      }
   }

   const bool is_delta_cycle = m->quiet.next_is_delta;
   m->quiet.next_is_delta = false;

   if (is_delta_cycle)
      m->quiet.iteration = m->iteration = m->iteration + 1;
   else {
      uint64_t next_t = heap_size(m->eventq_heap) > 0
         ? heap_min_key(m->eventq_heap) : TIME_HIGH;
      if (unlikely(m->svsim != NULL)) {
         const uint64_t t_sv = rt_svsim_next_due(m->svsim);
         if (t_sv < next_t)
            next_t = t_sv;
      }
      m->quiet.now = m->now = next_t;
      m->quiet.iteration = m->iteration = 0;
      if (unlikely(m->sva_mt_skip > 0))
         m->sva_mt_skip--;
   }
   if (unlikely(m->has_level_trigger) && unlikely(++m->event_seq == 0)) {
      m->event_seq = 1;
      for (rt_nexus_t *nx = m->nexuses; nx != NULL; nx = nx->chain) {
         if (!(nx->signal->shared.flags & SIG_F_PACKED))
            nx->signal->last_event_seq = 0;
      }
   }

   m->blocking_update = false;
   m->process_queue_ran = false;

   TRACE("begin cycle");

#if TRACE_DELTAQ > 0
   if (__trace_on)
      deltaq_dump(m);
#endif

   if (unlikely(sv_reap.count >= sv_reap_next))
      sv_reap_procs(m);

   if (m->iteration == 0)
      run_callbacks_fast(m, NEXT_TIME_STEP);

   run_callbacks_fast(m, NEXT_CYCLE);

   (void)mtp_enter(MTP_SCHED);

   if (!is_delta_cycle) {
      if (unlikely(m->svsim != NULL)
          && (heap_size(m->eventq_heap) == 0
              || heap_min_key(m->eventq_heap) > m->now)) {
         rt_svsim_delay_pop_due(m->svsim, m->now);
         rt_svsim_rearm_timeout(m->svsim);
         goto done_eventq;
      }
      for (;;) {
         void *e = heap_extract_min(m->eventq_heap);
         switch (pointer_tag(e)) {
         case EVENT_PROCESS:
            {
               rt_proc_t *proc = untag_pointer(e, rt_proc_t);
               if (stale_events.count > 0 && stale_event_pop(proc, m->now))
                  break;
               assert(proc->wakeable.delayed);
               proc->wakeable.delayed = false;
               procq_do(m, &proc->wakeable, async_run_process, proc);
            }
            break;
         case EVENT_DRIVER:
            {
               rt_source_t *source = untag_pointer(e, rt_source_t);
               deferq_do(&m->driverq, async_update_driver, source);
            }
            break;
         case EVENT_TIMEOUT:
            {
               rt_callback_t *cb = untag_pointer(e, rt_callback_t);
               deferq_do(&m->driverq, async_timeout_callback, cb);
            }
            break;
         case EVENT_PSEUDO:
            {
               rt_source_t *source = untag_pointer(e, rt_source_t);
               deferq_do(&m->driverq, async_pseudo_source, source);
            }
            break;
         case EVENT_NONBLOCK:
            {
               // A delayed non-blocking assignment updates in the
               // non-blocking region of the time step it matures in
               rt_source_t *source = untag_pointer(e, rt_source_t);
               deferq_do(&m->nonblockq, async_pseudo_source, source);
            }
            break;
         case EVENT_PACKED_DEPOSIT:
            {
               rt_signal_t *s = untag_pointer(e, rt_signal_t);
               rt_packed_sched_t *ps = pop_packed_delayed(m, s, false);
               assert(ps->when == m->now);
               deferq_do(&m->driverq, async_packed_deposit, ps);
            }
            break;
         case EVENT_PACKED_NONBLOCK:
            {
               rt_signal_t *s = untag_pointer(e, rt_signal_t);
               rt_packed_sched_t *ps = pop_packed_delayed(m, s, true);
               assert(ps->when == m->now);
               s->shared.flags |= SIG_F_NB_DEFERQ;
               deferq_do(&m->nonblockq, async_packed_deposit, ps);
            }
            break;
         }

         if (heap_size(m->eventq_heap) == 0)
            break;
         else if (heap_min_key(m->eventq_heap) > m->now)
            break;
      }
   done_eventq: ;
   }

   (void)mtp_enter(MTP_DRIVERQ);
   if (m->driverq.count > 0) {
      deferq_swap(&m->next_driverq, &m->driverq);
      deferq_run(m, &m->next_driverq);
   }

   unsigned resched_iters = 0;
   do {
      for (int i = 0; i < m->reschedq.count; i++)
         (*m->reschedq.tasks[i].fn)(m, m->reschedq.tasks[i].arg);
      m->reschedq.count = 0;

      (void)mtp_enter(MTP_UPD_DRV);
      while (heap_size(m->driving_heap) > 0) {
         rt_nexus_t *n = heap_extract_min(m->driving_heap);
         update_driving(m, n, true);
      }

      (void)mtp_enter(MTP_UPD_EFF);
      while (heap_size(m->effective_heap) > 0) {
         rt_nexus_t *n = heap_extract_min(m->effective_heap);
         update_effective(m, n);
      }
      (void)mtp_enter(MTP_DRIVERQ);
      if (m->reschedq.count > 0 && unlikely(m->stop_delta > 0
                                            && (uint64_t)MAX(m->iteration, 0)
                                               + ++resched_iters
                                               >= (uint64_t)m->stop_delta)) {
         if (m->iteration < (int)m->stop_delta)
            m->iteration = m->stop_delta;
         sync_quiet(m);
         reached_iteration_limit(m);
         m->reschedq.count = 0;
         break;
      }
   } while (m->reschedq.count > 0);

   (void)mtp_enter(MTP_OTHER);
   if (unlikely(m->eventsigs.count > 0))
      sync_event_cache(m);

   m->blocking_update = true;

   assert(model_thread(m)->tlab->alloc == 0);

#if TRACE_SIGNALS > 0
   if (__trace_on)
      dump_signals(m, m->root);
#endif

   m->trigger_epoch++;
   if (m->triggerq.count > 0)
      deferq_run(m, &m->triggerq);  // Sensitivity list filter

   run_callbacks_fast(m, START_OF_PROCESSES);

   if (unlikely((m->islands != NULL && m->has_verilog) || m->svsim != NULL
                || (m->svcore != NULL && rt_svcore_has_update_dirty(m->svcore)))) {
      if (!model_eval_comb(m, false))
         return;
   }
   else if (unlikely(m->islands != NULL))
      rt_island_promote_deferred(m->islands);

   if (m->shuffle)
      deferq_shuffle(&m->procq);

   if (unlikely(m->svcore != NULL && rt_svcore_has_vhdl_active(m->svcore)))
      rt_svcore_vhdl_pre_island(m, m->svcore);

 fast_proc_delta:
   // Run all non-postponed processes and event callbacks
   m->cycle_stage = CYCLE_PROCS;
   deferq_swap(&m->next_procq, &m->procq);
   m->process_queue_ran = true;
   (void)mtp_enter(MTP_TASKQ);
   deferq_run_procs(m, &m->next_procq);
 resume_after_procs:
   if (unlikely(m->sva_batch.count > 0))
      model_flush_sva_batch(m);
   (void)mtp_enter(MTP_OTHER);

   m->cycle_stage = CYCLE_POST_PROCS;
   if (unlikely(m->islands != NULL)) {
      if (!rt_island_eval_dirty(m->jit, m, m->islands, model_thread(m)->tlab))
         m->force_stop = true;
      else {
         if (unlikely(rt_island_has_report_hits(m->islands)))
            rt_island_flush_reports(m, m->islands);
         if (!m->force_stop && m->reschedq.count > 0) {
            deferq_swap(&m->next_procq, &m->reschedq);
            deferq_run_procs(m, &m->next_procq);
            if (unlikely(m->sva_batch.count > 0))
               model_flush_sva_batch(m);
         }
      }
      if ((!m->force_stop || m->finished || unlikely(m->checker_verify))
          && rt_island_has_ff_sample(m->islands)) {
         if (!rt_island_eval_ff(m->jit, m, m->islands, model_thread(m)->tlab))
            m->force_stop = true;
         else if ((!m->force_stop || m->finished)
                  && unlikely(rt_island_has_report_hits(m->islands)))
            rt_island_flush_reports(m, m->islands);
      }
      if (rt_island_has_dirty(m->islands) || heap_size(m->driving_heap) > 0
          || heap_size(m->effective_heap) > 0)
         m->quiet.next_is_delta = true;
   }

   if (unlikely(model_finishing(m))) {
      // The delta cycle that ran $finish: svsim leaves the combinational
      // processes it would run here, which need another delta cycle
      // (svsim_settle_l0_finish), before the settling of the step
      if (m->svsim != NULL)
         model_svsim_process_slot(m, true);
      model_finish_settle(m);
   }
   else if (unlikely(m->svsim != NULL)) {
      model_svsim_process_slot(m, false);
      if (unlikely(model_finishing(m)))
         model_finish_settle(m);   // $finish of a report cone svsim ran
   }

   if (unlikely(m->svcore != NULL && rt_svcore_has_pending(m->svcore))) {
      const uint64_t demote_before = rt_svcore_vhdl_demote_seq(m->svcore);
      if (!rt_svcore_eval(m, m->svcore, SVCORE_SLOT_PROCESS))
         m->force_stop = true;
      else if (!m->force_stop && m->reschedq.count > 0) {
         deferq_swap(&m->next_procq, &m->reschedq);
         deferq_run_procs(m, &m->next_procq);
         if (unlikely(m->sva_batch.count > 0))
            model_flush_sva_batch(m);
      }
      // If a VHDL core region demoted during this delta's post-procs slot,
      // re-run Mode-B islands immediately in the SAME delta so demoted comb
      // processes and clocked FFs keep exact IEEE 1076 t + d timing.
      if (unlikely(rt_svcore_vhdl_demote_seq(m->svcore) != demote_before
                   && m->islands != NULL && !m->force_stop)) {
         if (!rt_island_eval_dirty(m->jit, m, m->islands,
                                   model_thread(m)->tlab))
            m->force_stop = true;
         else {
            if (unlikely(rt_island_has_report_hits(m->islands)))
               rt_island_flush_reports(m, m->islands);
            if (!m->force_stop && m->reschedq.count > 0) {
               deferq_swap(&m->next_procq, &m->reschedq);
               deferq_run_procs(m, &m->next_procq);
               if (unlikely(m->sva_batch.count > 0))
                  model_flush_sva_batch(m);
            }
         }
         if ((!m->force_stop || m->finished || unlikely(m->checker_verify))
             && rt_island_has_ff_sample(m->islands)) {
            if (!rt_island_eval_ff(m->jit, m, m->islands,
                                   model_thread(m)->tlab))
               m->force_stop = true;
            else if ((!m->force_stop || m->finished)
                     && unlikely(rt_island_has_report_hits(m->islands)))
               rt_island_flush_reports(m, m->islands);
         }
      }
      if (rt_svcore_has_pending(m->svcore)
          || (m->svsim != NULL && rt_svsim_has_dirty(m->svsim))
          || heap_size(m->driving_heap) > 0
          || heap_size(m->effective_heap) > 0 || m->procq.count > 0
          || m->reschedq.count > 0
          || (m->islands != NULL && (rt_island_has_dirty(m->islands)
                                     || rt_island_has_ff_sample(m->islands))))
         m->quiet.next_is_delta = true;
   }

 resume_after_post_procs:
   rorder_window_end();

   m->procs_started = true;

   run_callbacks_fast(m, END_OF_PROCESSES);

   if (m->init_events.count > 0)
      fire_init_events(m);

   // Verilog scheduling regions

   if (m->quiet.next_is_delta) {
      if (likely(!m->force_stop && !m->has_verilog && !m->checker_verify
                 && !m->shuffle && !m->has_level_trigger
                 && !__trace_on && !mtp.on
                 && m->driverq.count == 0 && m->reschedq.count == 0
                 && m->triggerq.count == 0 && m->eventsigs.count == 0
                 && heap_size(m->driving_heap) == 0
                 && heap_size(m->effective_heap) == 0
                 && m->phase_cbs[NEXT_CYCLE] == NULL
                 && m->phase_cbs[START_OF_PROCESSES] == NULL
                 && m->phase_cbs[END_OF_PROCESSES] == NULL
                 && m->svsim == NULL && m->svcore == NULL
                 && (m->islands == NULL
                     || (!rt_island_has_dirty(m->islands)
                         && !rt_island_has_ff_sample(m->islands)))
                 && m->procq.count > 0)) {
         if (unlikely(m->stop_delta > 0 && m->iteration >= m->stop_delta)) {
            sync_quiet(m);
            reached_iteration_limit(m);
            m->cycle_stage = CYCLE_IDLE;
            return;
         }
         m->quiet.next_is_delta = false;
         m->quiet.iteration = m->iteration = m->iteration + 1;
         m->trigger_epoch++;
         goto fast_proc_delta;
      }
      goto next_delta;
   }

   if (unlikely(m->inactiveq.count > 0)) {
      TRACE("begin inactive region");
      m->cycle_stage = CYCLE_INACTIVE;
      deferq_swap(&m->next_inactiveq, &m->inactiveq);
      (void)mtp_enter(MTP_TASKQ);
      deferq_run_procs(m, &m->next_inactiveq);
    resume_after_inactive:
      if (unlikely(m->sva_batch.count > 0))
         model_flush_sva_batch(m);
      if (unlikely(m->svcore != NULL
                   && (rt_svcore_has_pending(m->svcore)
                       || rt_svcore_has_commits(m->svcore))))
         m->quiet.next_is_delta = true;
      (void)mtp_enter(MTP_OTHER);
      rorder_window_end();
   }

   if (m->quiet.next_is_delta)
      goto next_delta;

   if (unlikely(m->nonblockq.count > 0 || m->nb_packed_q.count > 0
                || (m->islands != NULL && rt_island_has_ff_commits(m->islands))
                || (m->svsim != NULL && rt_svsim_has_commits(m->svsim))
                || (m->svcore != NULL && rt_svcore_has_commits(m->svcore)))) {
      TRACE("begin non-blocking assignment region");
      m->cycle_stage = CYCLE_NBA;
      (void)mtp_enter(MTP_NBA);
      if (m->nb_packed_q.count > 0) {
         drain_nb_packed(m);
         if (m->nonblockq.count == 0 && m->reschedq.count > 0)
            deferq_swap(&m->reschedq, &m->nonblockq);
      }
      if (m->nonblockq.count > 0)
         deferq_run(m, &m->nonblockq);
      if (m->islands != NULL && rt_island_has_ff_commits(m->islands)) {
         rt_island_commit_ff(m, m->islands, model_thread(m)->tlab);
         if (!m->force_stop && unlikely(rt_island_has_report_hits(m->islands)))
            rt_island_flush_reports(m, m->islands);
         if (!m->force_stop && m->reschedq.count > 0) {
            deferq_swap(&m->reschedq, &m->nonblockq);
            deferq_run(m, &m->nonblockq);
         }
         if (rt_island_has_dirty(m->islands))
            m->quiet.next_is_delta = true;
      }
      if (m->svsim != NULL && rt_svsim_has_commits(m->svsim)) {
         if (unlikely(model_finishing(m)))
            rt_svsim_commit_finish(m, m->svsim);
         else
            rt_svsim_commit(m, m->svsim);
         if (m->reschedq.count > 0) {
            deferq_swap(&m->reschedq, &m->nonblockq);
            deferq_run(m, &m->nonblockq);
         }
         if (rt_svsim_has_dirty(m->svsim) || rt_svsim_has_commits(m->svsim)
             || (m->svcore != NULL && rt_svcore_has_pending(m->svcore)))
            m->quiet.next_is_delta = true;
      }
      if (m->svcore != NULL && rt_svcore_has_commits(m->svcore)) {
         if (!rt_svcore_commit(m, m->svcore))
            m->force_stop = true;
         if (m->reschedq.count > 0) {
            deferq_swap(&m->reschedq, &m->nonblockq);
            deferq_run(m, &m->nonblockq);
         }
         if (rt_svcore_has_pending(m->svcore)
             || rt_svcore_has_commits(m->svcore)
             || (m->svsim != NULL && rt_svsim_has_dirty(m->svsim))
             || (m->islands != NULL && (rt_island_has_dirty(m->islands)
                                        || rt_island_has_ff_sample(m->islands))))
            m->quiet.next_is_delta = true;
      }
    resume_after_nba:
      (void)mtp_enter(MTP_OTHER);
      sv_procs_run++;   // May have changed state a poller depends on

      // A net with several sources updates its driving value in the
      // next delta cycle
      if (heap_size(m->driving_heap) > 0)
         m->quiet.next_is_delta = true;

      if (unlikely(model_finishing(m)))
         model_finish_settle(m);

      rorder_window_end();
   }

   m->cycle_stage = CYCLE_POST_NBA;
   if (!m->force_stop && !m->quiet.next_is_delta
       && unlikely(m->observedq.count > 0)) {
      TRACE("begin observed region");
      reactive_sort(&m->observedq);
      deferq_swap(&m->procq, &m->observedq);
      m->quiet.next_is_delta = true;
   }

   if (!m->force_stop && !m->quiet.next_is_delta
       && unlikely(m->islands != NULL
                   && rt_island_has_pending_ccones(m->islands))) {
      TRACE("begin post-nba checker phase");
      if (!rt_island_eval_ccones(m->jit, m, m->islands, model_thread(m)->tlab))
         m->force_stop = true;
      if (unlikely(m->sva_batch.count > 0))
         model_flush_sva_batch(m);
   }

   if (!m->force_stop && !m->quiet.next_is_delta && m->svsim != NULL
       && rt_svsim_has_ccone_pend(m->svsim))
      rt_svsim_eval_ccones(m, m->svsim);

   if (!m->force_stop && !m->quiet.next_is_delta && m->svcore != NULL
       && rt_svcore_has_sva_pend(m->svcore))
      rt_svcore_eval_svas(m, m->svcore);

   if (!m->quiet.next_is_delta && unlikely(m->reactiveq.count > 0)) {
      // Program processes run once nothing else is scheduled in the time
      // step, in the order they began waiting, and may then schedule more
      // events
      TRACE("begin reactive region");
      reactive_sort(&m->reactiveq);
      deferq_swap(&m->procq, &m->reactiveq);
      m->quiet.next_is_delta = true;
   }

 next_delta:
   if (unlikely(m->svcore != NULL && rt_svcore_has_vhdl_tick(m->svcore)))
      rt_svcore_vhdl_tick(m, m->svcore, !m->quiet.next_is_delta);
   if (unlikely(m->checker_verify))
      rt_checker_verify_step_end(m);
   if (unlikely(m->has_verilog))
      sv_poll_end_cycle(m);

   if (!m->quiet.next_is_delta) {
      if (unlikely(m->vhdl_skipped_procs.count > 0)) {
         // Purge stale skipped-process entries for still-muted regions only
         // once the whole timestamp has settled. Keep port-conversion shims
         // (non-T_PROCESS) and combinational T_PROCESSes so promoted-cycle
         // port transitions and interior non-materialised signals remain
         // consistent on a later demote.
         unsigned keep = 0;
         for (unsigned si = 0; si < m->vhdl_skipped_procs.count; si++) {
            rt_proc_t *sp = m->vhdl_skipped_procs.items[si];
            if (sp->vhdl_core_mute != NULL && *sp->vhdl_core_mute != 0
                && sp->where != NULL && tree_kind(sp->where) == T_PROCESS
                && proc_is_vhdl_clocked(sp))
               sp->vhdl_skip_queued = 0;
            else
               m->vhdl_skipped_procs.items[keep++] = sp;
         }
         m->vhdl_skipped_procs.count = keep;
      }
      if (unlikely(m->checker_verify)) {
         rt_checker_verify_ccone_step_end(m);
         rt_checker_verify_sva_step_end(m);
      }
      if (m->samplers != NULL) {
         (void)mtp_enter(MTP_PHASECB);
         run_samplers(m);
         (void)mtp_enter(MTP_OTHER);
      }

      run_callbacks_fast(m, LAST_KNOWN_DELTA_CYCLE);
      if (unlikely(m->svcore != NULL && rt_svcore_has_viols(m->svcore)))
         rt_svcore_check_violations(m, m->svcore);
   }

   if (!m->quiet.next_is_delta) {
      m->can_create_delta = false;
      m->postponed_delta = false;
      sync_quiet(m);

      // Run all postponed processes and event callbacks
      (void)mtp_enter(MTP_TASKQ);
      m->cycle_stage = CYCLE_TCHECK;
      if (unlikely(m->svsim != NULL))
         rt_svsim_eval_tchecks(m, m->svsim, m->now, m->iteration);
      if (unlikely(m->tcheckq.count > 0))
         deferq_run_procs(m, &m->tcheckq);
    resume_after_tcheck:
      if (unlikely(m->svsim != NULL && m->reschedq.count > 0
                   && m->postponedq.count == 0))
         deferq_swap(&m->reschedq, &m->postponedq);
      m->cycle_stage = CYCLE_POSTPONED;
      deferq_run_procs(m, &m->postponedq);
    resume_after_postponed:
      m->cycle_stage = CYCLE_LATEPOST;
      deferq_run_procs(m, &m->latepostq);
    resume_after_latepost:
      (void)mtp_enter(MTP_OTHER);

      if (unlikely(m->islands != NULL))
         rt_island_end_of_step(m, m->islands);

      rorder_window_end();

      m->cycle_stage = CYCLE_END_STEP;
      run_callbacks_fast(m, END_TIME_STEP);

    resume_after_end_step:
      m->can_create_delta = true;
      sync_quiet(m);

      // A postponed process of a Verilog timing check toggles its notifier
      // in the time step of the violation: the combinational logic of an
      // island or svsim (or a kernel process / port update) that reads it
      // was marked dirty while no delta cycle could be requested, so run
      // it now
      if (unlikely(m->has_verilog || m->svsim != NULL || m->svcore != NULL)
          && !m->force_stop
          && (m->postponed_delta
              || m->procq.count > 0
              || m->reschedq.count > 0
              || heap_size(m->driving_heap) > 0
              || heap_size(m->effective_heap) > 0
              || (m->islands != NULL && rt_island_has_dirty(m->islands))
              || (m->svsim != NULL && rt_svsim_has_dirty(m->svsim))
              || (m->svcore != NULL
                  && (rt_svcore_has_pending(m->svcore)
                      || rt_svcore_has_commits(m->svcore))))) {
         m->postponed_delta = false;
         m->quiet.next_is_delta = true;
      }
   }
   else if (!m->force_stop && m->stop_delta > 0 && m->iteration == m->stop_delta)
      reached_iteration_limit(m);

   m->cycle_stage = CYCLE_IDLE;
}

static void model_cycle(rt_model_t *m)
{
   if (likely(!mtp.on)) {
      model_cycle_body(m, CYCLE_IDLE);
      rorder_window_end();
      return;
   }

   const bool is_delta = m->quiet.next_is_delta;
   mtp_cycle_begin();
   model_cycle_body(m, CYCLE_IDLE);
   rorder_window_end();
   mtp_cycle_end(is_delta);
}

static bool should_stop_now(rt_model_t *m, uint64_t stop_time)
{
   if (m->force_stop) {
      // Make sure we print the interrupted message if this was the
      // result of an interrupt
      jit_check_interrupt(m->jit);
      return true;
   }
   else if (m->quiet.next_is_delta)
      return false;

   else if (likely(m->svsim == NULL)) {
      if (heap_size(m->eventq_heap) == 0)
         return true;
      else
         return heap_min_key(m->eventq_heap) > stop_time;
   }

   uint64_t next_t = heap_size(m->eventq_heap) > 0
      ? heap_min_key(m->eventq_heap) : TIME_HIGH;
   const uint64_t t_sv = rt_svsim_next_due(m->svsim);
   if (t_sv < next_t)
      next_t = t_sv;
   if (next_t == TIME_HIGH && heap_size(m->eventq_heap) == 0)
      return true;
   return next_t > stop_time;
}

static bool svsim_fast_kernel_work(rt_model_t *m)
{
   if (m->force_stop || m->finished)
      return true;
   if (m->procq.count > 0 || m->next_procq.count > 0
       || m->reschedq.count > 0 || m->driverq.count > 0
       || m->next_driverq.count > 0 || m->triggerq.count > 0
       || m->inactiveq.count > 0 || m->next_inactiveq.count > 0
       || m->nonblockq.count > 0 || m->nb_packed_q.count > 0
       || m->observedq.count > 0 || m->reactiveq.count > 0
       || m->postponedq.count > 0 || m->latepostq.count > 0
       || m->tcheckq.count > 0 || m->init_events.count > 0
       || heap_size(m->driving_heap) > 0
       || heap_size(m->effective_heap) > 0)
      return true;
   if (m->islands != NULL
       && (rt_island_has_dirty(m->islands)
           || rt_island_has_ff_sample(m->islands)
           || rt_island_has_ff_commits(m->islands)
           || rt_island_has_vhdl_pending(m->islands)
           || rt_island_has_pending_ccones(m->islands)))
      return true;
   if (m->svcore != NULL
       && (rt_svcore_has_pending(m->svcore)
           || rt_svcore_has_commits(m->svcore)))
      return true;
   return false;
}

static bool sv_has_pollers(void)
{
   return sv_pollers.count > 0 || sv_watched_mem.count > 0
      || sv_watched_sig_only.count > 0 || sv_watched_defer.count > 0
      || sv_watched_sig_total > 0;
}

static bool svsim_fast_ready(rt_model_t *m)
{
   if (m->svsim == NULL || !rt_svsim_can_fast_forward(m->svsim))
      return false;
   if (m->force_stop || m->finished || m->quiet.next_is_delta)
      return false;
   if (m->samplers != NULL || m->checker_verify
       || ((m->sv_poll_mem_dirty || m->sv_poll_susp_dirty)
           && sv_has_pollers()))
      return false;
   if (m->sva_batch.count > 0 || m->sva_batch_tmp.count > 0
       || m->ndeferred != 0)
      return false;
   if (m->phase_cbs[NEXT_TIME_STEP] != NULL
       || m->phase_cbs[NEXT_CYCLE] != NULL
       || m->phase_cbs[START_OF_PROCESSES] != NULL
       || m->phase_cbs[END_OF_PROCESSES] != NULL
       || m->phase_cbs[LAST_KNOWN_DELTA_CYCLE] != NULL
       || m->phase_cbs[END_TIME_STEP] != NULL)
      return false;
   return !svsim_fast_kernel_work(m);
}

typedef struct {
   rt_event_fn_t skip;
   uint64_t      best;
} svsim_peek_t;

static void svsim_peek_cb(uint64_t key, void *user, void *context)
{
   svsim_peek_t *pk = context;
   if (pointer_tag(user) == EVENT_TIMEOUT) {
      rt_callback_t *cb = untag_pointer(user, rt_callback_t);
      if (cb->fn == pk->skip)
         return;
   }
   if (key < pk->best)
      pk->best = key;
}

static uint64_t svsim_peek_non_svsim_time(rt_model_t *m, uint64_t stop_time)
{
   svsim_peek_t pk = { .skip = rt_svsim_timeout_fn(), .best = stop_time };
   heap_walk(m->eventq_heap, svsim_peek_cb, &pk);
   return pk.best;
}

static void svsim_fast_level_event(rt_model_t *m)
{
   if (unlikely(m->has_level_trigger) && unlikely(++m->event_seq == 0)) {
      m->event_seq = 1;
      for (rt_nexus_t *nx = m->nexuses; nx != NULL; nx = nx->chain) {
         if (!(nx->signal->shared.flags & SIG_F_PACKED))
            nx->signal->last_event_seq = 0;
      }
   }
}

void rt_svsim_run_until(rt_model_t *m, rt_svsim_mgr_t *mgr, uint64_t t_limit)
{
   for (;;) {
      const uint64_t t_sv = rt_svsim_next_due(mgr);
      if (t_sv >= t_limit || t_sv >= (uint64_t)TIME_HIGH)
         break;
      if (rt_svsim_next_due_touches_kernel(mgr))
         break;

      m->quiet.now = m->now = t_sv;
      m->quiet.iteration = m->iteration = 0;
      m->quiet.next_is_delta = false;
      m->blocking_update = false;
      svsim_fast_level_event(m);

      rt_svsim_disarm_timeout(mgr);
      rt_svsim_delay_pop_due(mgr, t_sv);
      if (svsim_fast_kernel_work(m)) {
         m->quiet.iteration = m->iteration = -1;
         m->quiet.next_is_delta = true;
         break;
      }

      m->blocking_update = true;
      m->trigger_epoch++;
      bool stopped = false;
      const int max_iter = m->stop_delta > 0 ? MIN(64, m->stop_delta) : 64;
      for (int iter = 0; ; iter++) {
         if (iter > 0) {
            m->quiet.iteration = m->iteration = iter;
            svsim_fast_level_event(m);
         }
         if (iter >= max_iter) {
            m->quiet.next_is_delta = true;
            stopped = true;
            break;
         }

         rt_svsim_set_update_loop(mgr, true);
         bool ok = true;
         for (int pass = 0; pass < 16; pass++) {
            if (!rt_svsim_eval(m, mgr, SVSIM_SLOT_UPDATE)) {
               ok = false;
               break;
            }
            if (svsim_fast_kernel_work(m) || m->quiet.next_is_delta) {
               stopped = true;
               break;
            }
            if (!rt_svsim_has_dirty(mgr))
               break;
         }
         rt_svsim_set_update_loop(mgr, false);
         if (!ok) {
            m->force_stop = true;
            goto out;
         }
         if (stopped) {
            m->quiet.iteration = m->iteration = iter > 0 ? iter - 1 : -1;
            m->quiet.next_is_delta = true;
            break;
         }

         if (!rt_svsim_eval(m, mgr, SVSIM_SLOT_PROCESS)) {
            m->force_stop = true;
            goto out;
         }
         m->procs_started = true;
         if (svsim_fast_kernel_work(m) || m->quiet.next_is_delta) {
            m->quiet.iteration = m->iteration = iter;
            m->quiet.next_is_delta = true;
            stopped = true;
            break;
         }
         if (rt_svsim_has_dirty(mgr))
            continue;

         if (rt_svsim_has_commits(mgr)) {
            rt_svsim_commit(m, mgr);
            if (!rt_svsim_ok(mgr)) {
               m->force_stop = true;
               goto out;
            }
            if (svsim_fast_kernel_work(m) || m->quiet.next_is_delta) {
               m->quiet.iteration = m->iteration = iter;
               m->quiet.next_is_delta = true;
               stopped = true;
               break;
            }
            if (rt_svsim_has_dirty(mgr) || rt_svsim_has_commits(mgr))
               continue;
         }

         m->can_create_delta = false;
         m->postponed_delta = false;
         rt_svsim_eval_tchecks(m, mgr, m->now, m->iteration);
         const bool viol = rt_svsim_take_tc_violated(mgr);
         if (viol || svsim_fast_kernel_work(m) || m->postponed_delta
             || rt_svsim_has_dirty(mgr) || rt_svsim_has_commits(mgr)) {
            m->quiet.next_is_delta = true;
            stopped = true;
         }
         m->can_create_delta = true;
         m->postponed_delta = false;
         break;
      }

      if (m->force_stop)
         goto out;
      if (stopped || m->quiet.next_is_delta)
         break;
      if (unlikely(m->has_verilog))
         sv_poll_end_cycle(m);
      if (m->quiet.next_is_delta || svsim_fast_kernel_work(m)) {
         m->quiet.next_is_delta = true;
         break;
      }
   }

out:
   rt_svsim_rearm_timeout(mgr);
}

static void check_liveness_properties(rt_model_t *m, rt_scope_t *s)
{
   model_thread_t *thread = model_thread(m);

   for (int i = 0; i < s->properties.count; i++) {
      rt_prop_t *p = s->properties.items[i];
      if (p->strong) {
         TRACE("property %s in strong state", istr(p->name));

         // Passing an invalid state triggers the assertion failure
         jit_scalar_t args[] = {
            { .pointer = *mptr_get(p->privdata) ?: (void *)-1 },
            { .pointer = *mptr_get(p->scope->privdata) },
            { .integer = INT_MAX },
         };
         jit_vfastcall(m->jit, p->handle, args, ARRAY_LEN(args),
                       NULL, 0, thread->tlab);
      }
   }

   for (int i = 0; i < s->children.count; i++)
      check_liveness_properties(m, s->children.items[i]);
}

static void run_final_procs(rt_model_t *m, rt_scope_t *s)
{
   // Instances are visited before their parents

   for (int i = 0; i < s->children.count; i++)
      run_final_procs(m, s->children.items[i]);

   for (int i = 0; i < s->procs.count; i++) {
      rt_proc_t *p = s->procs.items[i];
      if (tree_kind(p->where) == T_VERILOG
          && vlog_kind(tree_vlog(p->where)) == V_FINAL)
         run_process(m, p);
   }
}

typedef struct {
   rt_model_t *m;
   uint64_t    stop_time;
} model_run_guard_ctx_t;

static void model_run_loop_body(void *arg)
{
   model_run_guard_ctx_t *ctx = arg;
   rt_model_t *m = ctx->m;
   const uint64_t stop_time = ctx->stop_time;

   while (!should_stop_now(m, stop_time)) {
      if (unlikely(m->svsim != NULL)) {
         if (unlikely(m->svsim_mt_enabled
                      && rt_svsim_mt_active(m, m->svsim))
             && !m->quiet.next_is_delta
             && !m->force_stop
             && m->now > 0
             && m->samplers == NULL
             && m->phase_cbs[NEXT_TIME_STEP] == NULL
             && m->phase_cbs[NEXT_CYCLE] == NULL
             && m->phase_cbs[START_OF_PROCESSES] == NULL
             && m->phase_cbs[END_OF_PROCESSES] == NULL
             && m->phase_cbs[LAST_KNOWN_DELTA_CYCLE] == NULL
             && m->phase_cbs[END_TIME_STEP] == NULL) {
            if (rt_svsim_mt_advance(m, m->svsim, stop_time))
               continue;
         }
         static int no_fast = -1;
         if (unlikely(no_fast < 0)) {
            const char *e = getenv("NVC_SVSIM_NO_FAST");
            no_fast = e != NULL && *e != '\0' && strcmp(e, "0") != 0;
         }
         if (!no_fast && svsim_fast_ready(m)) {
            const uint64_t t_sv = rt_svsim_next_due(m->svsim);
            if (t_sv < (uint64_t)TIME_HIGH && t_sv <= stop_time
                && !rt_svsim_next_due_touches_kernel(m->svsim)) {
               const uint64_t t_next = svsim_peek_non_svsim_time(m, stop_time);
               if (t_sv < t_next) {
                  (void)model_next_non_svsim_time(m, rt_svsim_timeout_fn(),
                                                  stop_time);
                  rt_svsim_disarm_timeout(m->svsim);
                  rt_svsim_run_until(m, m->svsim, t_next);
                  continue;
               }
            }
         }
      }
      model_cycle(m);
   }
}

void model_run(rt_model_t *m, uint64_t stop_time)
{
   MODEL_ENTRY(m);

   if (m->force_stop)
      return;   // Was error during intialisation

   mtp_start();

   run_callbacks(m, START_OF_SIMULATION);

   model_thread_t *thread = model_thread(m);
   const bool prev_guarded = thread->jit_guarded;
   const int prev_dq_depth = thread->dq_depth;
   deferq_t *prev_running = m->running_procq;
   thread->jit_guarded = true;

   model_run_guard_ctx_t rctx = { .m = m, .stop_time = stop_time };
   if (!jit_run_guarded(m->jit, model_run_loop_body, &rctx)) {
      const cycle_stage_t stage = m->cycle_stage;
      m->force_stop = true;
      thread->active_obj = NULL;
      thread->active_scope = NULL;
      if (thread->tlab != NULL)
         tlab_reset(thread->tlab);
      if (unlikely(m->ndeferred > 0))
         flush_deferred(m);
      while (thread->dq_depth > prev_dq_depth) {
         deferq_guard_ctx_t *ctx = &thread->dq_stack[thread->dq_depth - 1];
         m->running_procq = ctx->dq;
         if (jit_run_guarded(m->jit, deferq_run_body, ctx))
            thread->dq_depth--;
         else {
            thread->active_obj = NULL;
            thread->active_scope = NULL;
            if (thread->tlab != NULL)
               tlab_reset(thread->tlab);
            if (unlikely(m->ndeferred > 0))
               flush_deferred(m);
         }
      }
      m->running_procq = prev_running;
      thread->jit_guarded = false;
      if (stage != CYCLE_IDLE)
         model_cycle_body(m, stage);
      else {
         m->can_create_delta = true;
         sync_quiet(m);
      }
      m->cycle_stage = CYCLE_IDLE;
      m->next_procq.count = 0;
      m->next_inactiveq.count = 0;
      m->reschedq.count = 0;
   }

   m->running_procq = prev_running;
   thread->dq_depth = prev_dq_depth;
   thread->jit_guarded = prev_guarded;

   if (m->nsva_procs > 0 && (!m->force_stop || m->finished)) {
      // Attempts of strong properties that have not completed fail
      m->sva_flush = true;
      for (unsigned i = 0; i < m->nsva_procs; i++)
         run_process(m, m->sva_procs[i]);
      m->sva_flush = false;
   }

   if (m->nfinal_procs > 0 && (!m->force_stop || m->finished)) {
      // Final procedures run once at the end of simulation
      if (!m->force_stop && stop_time != TIME_HIGH && m->now < stop_time)
         m->now = stop_time;
      sync_quiet(m);

      m->nfinal_procs = 0;
      run_final_procs(m, m->root);
   }

   rorder_window_end();

   run_callbacks(m, END_OF_SIMULATION);

   if (m->liveness)
      check_liveness_properties(m, m->root);
   if (rt_island_has_psl_strong(m->islands))
      rt_island_check_psl_liveness(m, m->islands);

   if (m->svcore != NULL)
      rt_svcore_print_stats(m->svcore);

   mtp_stop();
}

bool model_step(rt_model_t *m)
{
   MODEL_ENTRY(m);

   if (!m->force_stop) {
      mtp_start();
      model_cycle(m);
      mtp_stop();
   }

   return should_stop_now(m, TIME_HIGH);
}

static inline void check_postponed(int64_t after, rt_proc_t *proc)
{
   if (unlikely(proc->wakeable.postponed && after == 0))
      fatal("postponed process %s cannot cause a delta cycle",
            istr(proc->name));
}

static inline void check_reject_limit(rt_signal_t *s, uint64_t after,
                                      uint64_t reject)
{
   if (unlikely(reject > after))
      jit_msg(NULL, DIAG_FATAL, "signal %s pulse reject limit %s is greater "
              "than delay %s", istr(tree_ident(s->where)),
              trace_time(reject), trace_time(after));
}

static inline void check_delay(int64_t delay)
{
   if (unlikely(delay < 0)) {
      char buf[32];
      fmt_time_r(buf, sizeof(buf), delay, " ");
      jit_msg(NULL, DIAG_FATAL, "illegal negative delay %s", buf);
   }
}

static uint8_t sv_to_vhdl_byte(uint8_t b, bool sv_is_net, bool vhdl_is_bit)
{
   const uint8_t lv = b & 3;
   if (vhdl_is_bit)
      return lv == 1 ? 1 : 0;

   if (sv_is_net) {
      const uint8_t s0 = (b >> 2) & 7;
      const uint8_t s1 = (b >> 5) & 7;
      switch (lv) {
      case 0:
         if (s0 == 0 && s1 != 0)
            return 4;   // 'Z'
         else if (s0 != 0 && s0 < 6)
            return 6;   // 'L'
         else
            return 2;   // '0'
      case 1:
         if (s1 == 0 && s0 != 0)
            return 4;   // 'Z'
         else if (s1 != 0 && s1 < 6)
            return 7;   // 'H'
         else
            return 3;   // '1'
      case 2:
         return 4;   // 'Z'
      default:
         if (s0 != 0 && s0 < 6 && s1 != 0 && s1 < 6)
            return 5;   // 'W'
         return 1;      // 'X'
      }
   }

   static const uint8_t map[4] = { 2, 3, 4, 1 };   // '0','1','Z','X'
   return map[lv];
}

static uint8_t vhdl_to_sv_byte(uint8_t b, bool sv_is_net, bool vhdl_is_bit)
{
   uint8_t lv;
   uint8_t st = 6;   // St
   if (vhdl_is_bit)
      lv = b == 1 ? 1 : 0;
   else {
      switch (b) {
      case 2: lv = 0; break;            // '0'
      case 3: lv = 1; break;            // '1'
      case 4: lv = 2; st = 0; break;    // 'Z'
      case 5: lv = 3; st = 3; break;    // 'W' (We)
      case 6: lv = 0; st = 3; break;    // 'L' (We)
      case 7: lv = 1; st = 3; break;    // 'H' (We)
      default: lv = 3; break;           // 'U','X','-'
      }
   }

   if (sv_is_net)
      return lv + (st << 2) + (st << 5);
   else
      return lv;
}

static inline uint8_t packed_read_sv_bit(const rt_signal_t *s, uint32_t msb_idx)
{
   const uint32_t width = s->bit_width;
   const uint32_t bit = width - 1 - msb_idx;
   const int nwords = (width + 63) / 64;
   const uint64_t *abits = (const uint64_t *)s->shared.data;
   const uint64_t *bbits = (s->shared.flags & SIG_F_PACKED4)
      ? abits + nwords : NULL;
   const uint64_t a = (abits[bit / 64] >> (bit % 64)) & 1;
   const uint64_t b = bbits != NULL ? ((bbits[bit / 64] >> (bit % 64)) & 1) : 0;
   return (uint8_t)((b << 1) | a);
}

static void sv_to_vhdl_int(const rt_mixed_bridge_t *b, void *dst)
{
   const uint32_t width = signal_width(b->sv_sig);
   const bool packed = !!(b->sv_sig->shared.flags & SIG_F_PACKED);
   const uint8_t *src = b->sv_sig->shared.data;

   uint64_t val = 0;
   for (uint32_t i = 0; i < width; i++) {
      const uint8_t svb = packed ? packed_read_sv_bit(b->sv_sig, i) : src[i];
      const uint8_t bit = ((svb & 3) == 1) ? 1 : 0;
      val = (val << 1) | bit;
   }

   const uint8_t msb = width > 0
      ? (packed ? packed_read_sv_bit(b->sv_sig, 0) : src[0]) : 0;
   if (b->sv_is_signed && width > 0 && width < 64 && ((msb & 3) == 1))
      val |= (~UINT64_C(0) << width);

   switch (b->vhdl_size) {
   case 1: *(int8_t *)dst = (int8_t)val; break;
   case 2: *(int16_t *)dst = (int16_t)val; break;
   case 4: *(int32_t *)dst = (int32_t)val; break;
   case 8: *(int64_t *)dst = (int64_t)val; break;
   default: should_not_reach_here();
   }
}

static void vhdl_int_to_sv(const rt_mixed_bridge_t *b, const void *src,
                           uint8_t *dst)
{
   int64_t val = 0;
   switch (b->vhdl_size) {
   case 1: val = *(const int8_t *)src; break;
   case 2: val = *(const int16_t *)src; break;
   case 4: val = *(const int32_t *)src; break;
   case 8: val = *(const int64_t *)src; break;
   default: should_not_reach_here();
   }

   const uint32_t width = signal_width(b->sv_sig);
   for (uint32_t i = 0; i < width; i++) {
      const uint32_t bit_idx = width - 1 - i;
      const uint8_t bit = (bit_idx < 64)
         ? (uint8_t)(((uint64_t)val >> bit_idx) & 1)
         : (val < 0 ? 1 : 0);
      dst[i] = vhdl_to_sv_byte(bit, b->sv_is_net, true);
   }
}

static void mixed_bridge_prune_sync(rt_model_t *m, rt_mixed_bridge_t *b)
{
   for (int i = 0; i < 2; i++) {
      if (b->sv_sync_valid[i]
          && (b->sv_sync_time[i] < m->now
              || (b->sv_sync_time[i] == m->now
                  && b->sv_sync_iter[i] < m->iteration)))
         b->sv_sync_valid[i] = false;
   }
}

static bool mixed_bridge_has_pending_sync(rt_model_t *m, rt_mixed_bridge_t *b)
{
   mixed_bridge_prune_sync(m, b);
   return b->sv_sync_valid[0] || b->sv_sync_valid[1];
}

static void mixed_bridge_record_sync(rt_model_t *m, rt_mixed_bridge_t *b,
                                     const void *val, size_t nbytes)
{
   mixed_bridge_prune_sync(m, b);
   const uint64_t t = m->now;
   const int iter = m->iteration + 1;
   int slot = -1;
   for (int i = 0; i < 2; i++) {
      if (b->sv_sync_valid[i]
          && b->sv_sync_time[i] == t && b->sv_sync_iter[i] == iter) {
         slot = i;
         break;
      }
   }
   if (slot < 0) {
      for (int i = 0; i < 2; i++) {
         if (!b->sv_sync_valid[i]) {
            slot = i;
            break;
         }
      }
   }
   if (slot < 0) {
      slot = (b->sv_sync_time[0] < b->sv_sync_time[1]
              || (b->sv_sync_time[0] == b->sv_sync_time[1]
                  && b->sv_sync_iter[0] <= b->sv_sync_iter[1])) ? 0 : 1;
   }
   memcpy(b->sv_sync_val[slot], val, nbytes);
   b->sv_sync_time[slot] = t;
   b->sv_sync_iter[slot] = iter;
   b->sv_sync_valid[slot] = true;
}

static void mixed_bridge_sv_event(uint64_t now, rt_signal_t *signal,
                                  rt_watch_t *watch, void *user)
{
   rt_mixed_bridge_t *b = user;
   rt_model_t *m = get_model();

   if (rt_signal_has_force(m, b->vhdl_sig))
      return;

   if (b->kind == MIXED_BRIDGE_INT) {
      uint8_t buf[8] = { 0 };
      sv_to_vhdl_int(b, buf);
      if (mixed_bridge_has_pending_sync(m, b)
          || memcmp(buf, b->vhdl_sig->shared.data, b->vhdl_size) != 0) {
         mixed_bridge_record_sync(m, b, buf, b->vhdl_size);
         sched_deposit(m, b->vhdl_sig, buf, 0, 1, 0, false);
      }
      return;
   }
   else if (b->kind == MIXED_BRIDGE_REAL) {
      if (mixed_bridge_has_pending_sync(m, b)
          || memcmp(b->sv_sig->shared.data, b->vhdl_sig->shared.data,
                    b->vhdl_size) != 0) {
         mixed_bridge_record_sync(m, b, b->sv_sig->shared.data, b->vhdl_size);
         sched_deposit(m, b->vhdl_sig, b->sv_sig->shared.data, 0, 1, 0, false);
      }
      return;
   }

   const uint32_t width = signal_width(b->sv_sig);
   const bool vhdl_is_bit = (b->kind == MIXED_BRIDGE_BIT);
   const bool packed = !!(b->sv_sig->shared.flags & SIG_F_PACKED);

   uint8_t *buf LOCAL = xmalloc(width);
   for (uint32_t i = 0; i < width; i++) {
      const uint8_t svb = packed ? packed_read_sv_bit(b->sv_sig, i)
         : b->sv_sig->shared.data[i];
      buf[i] = sv_to_vhdl_byte(svb, b->sv_is_net, vhdl_is_bit);
   }

   if (mixed_bridge_has_pending_sync(m, b)
       || memcmp(buf, b->vhdl_sig->shared.data, width) != 0) {
      mixed_bridge_record_sync(m, b, buf, width);
      sched_deposit(m, b->vhdl_sig, buf, 0, width, 0, false);
   }
}

static void mixed_bridge_vhdl_event(uint64_t now, rt_signal_t *signal,
                                    rt_watch_t *watch, void *user)
{
   rt_mixed_bridge_t *b = user;
   rt_model_t *m = get_model();
   const size_t total_bytes = b->vhdl_sig->shared.size;

   mixed_bridge_prune_sync(m, b);
   for (int i = 0; i < 2; i++) {
      if (b->sv_sync_valid[i]
          && b->sv_sync_time[i] == m->now
          && b->sv_sync_iter[i] == m->iteration) {
         const bool is_echo =
            memcmp(b->vhdl_sig->shared.data, b->sv_sync_val[i], total_bytes) == 0;
         b->sv_sync_valid[i] = false;
         if (is_echo)
            return;
      }
   }

   if (rt_signal_has_force(m, b->vhdl_sig)
       || rt_signal_has_force(m, b->sv_sig))
      return;

   if (b->sv_is_net) {
      rt_nexus_t *n = &b->sv_sig->nexus;
      for (uint32_t i = 0; i < b->sv_sig->n_nexus && n != NULL;
           i++, n = n->chain) {
         if (n->n_sources > 1)
            jit_msg(tree_loc(b->vhdl_sig->where), DIAG_FATAL,
                    "sorry, VHDL signal assignment through external name "
                    "to multi-driver Verilog net %s is not supported",
                    istr(tree_ident(b->sv_sig->where)));
      }
   }

   if (b->kind == MIXED_BRIDGE_INT) {
      const uint32_t width = signal_width(b->sv_sig);
      uint8_t *buf LOCAL = xmalloc(width);
      vhdl_int_to_sv(b, b->vhdl_sig->shared.data, buf);
      sched_deposit(m, b->sv_sig, buf, 0, width, 0, false);
      return;
   }
   else if (b->kind == MIXED_BRIDGE_REAL) {
      sched_deposit(m, b->sv_sig, b->vhdl_sig->shared.data, 0, 1, 0, false);
      return;
   }

   const uint32_t width = signal_width(b->sv_sig);
   const bool vhdl_is_bit = (b->kind == MIXED_BRIDGE_BIT);
   const uint8_t *src = b->vhdl_sig->shared.data;
   uint8_t *buf LOCAL = xmalloc(width);
   for (uint32_t i = 0; i < width; i++)
      buf[i] = vhdl_to_sv_byte(src[i], b->sv_is_net, vhdl_is_bit);

   sched_deposit(m, b->sv_sig, buf, 0, width, 0, false);
}

static void mixed_bridge_force(rt_model_t *m, rt_signal_t *s,
                               const void *values, int offset, size_t count)
{
   for (rt_mixed_bridge_t *b = m->mixed_bridges; b != NULL; b = b->next) {
      if (b->vhdl_sig != s)
         continue;

      if (b->kind == MIXED_BRIDGE_INT) {
         const uint32_t width = signal_width(b->sv_sig);
         uint8_t *buf LOCAL = xmalloc(width);
         vhdl_int_to_sv(b, values, buf);
         force_signal(m, b->sv_sig, buf, 0, width);
         return;
      }
      else if (b->kind == MIXED_BRIDGE_REAL) {
         force_signal(m, b->sv_sig, values, 0, 1);
         return;
      }

      const bool vhdl_is_bit = (b->kind == MIXED_BRIDGE_BIT);
      const uint8_t *src = values;
      uint8_t *buf LOCAL = xmalloc(count);
      for (size_t i = 0; i < count; i++)
         buf[i] = vhdl_to_sv_byte(src[i], b->sv_is_net, vhdl_is_bit);

      force_signal(m, b->sv_sig, buf, offset, count);
      return;
   }
}

static void mixed_bridge_release(rt_model_t *m, rt_signal_t *s,
                                 int offset, size_t count)
{
   for (rt_mixed_bridge_t *b = m->mixed_bridges; b != NULL; b = b->next) {
      if (b->vhdl_sig != s)
         continue;

      b->sv_sync_valid[0] = false;
      b->sv_sync_valid[1] = false;

      ensure_signal_driving(b->vhdl_sig);
      uint8_t *driving = b->vhdl_sig->shared.data + 2 * b->vhdl_sig->shared.size;
      if (b->kind == MIXED_BRIDGE_INT) {
         const uint32_t sv_width = signal_width(b->sv_sig);
         sv_to_vhdl_int(b, driving);
         if (!b->sv_is_net)
            sched_deposit(m, b->sv_sig,
                          (b->sv_sig->shared.flags & SIG_F_PACKED)
                             ? NULL : b->sv_sig->shared.data,
                          0, sv_width, -1, false);
         release_signal(m, b->sv_sig, 0, sv_width);
         return;
      }
      else if (b->kind == MIXED_BRIDGE_REAL) {
         memcpy(driving, b->sv_sig->shared.data, sizeof(double));
         if (!b->sv_is_net)
            sched_deposit(m, b->sv_sig, b->sv_sig->shared.data, 0, 1,
                          -1, false);
         release_signal(m, b->sv_sig, 0, 1);
         return;
      }

      // Sync the proxy's default/driving area with the current SV value so
      // releasing the proxy does not revert to stale initial data
      const bool vhdl_is_bit = (b->kind == MIXED_BRIDGE_BIT);
      const bool packed = !!(b->sv_sig->shared.flags & SIG_F_PACKED);
      for (size_t i = 0; i < count; i++) {
         const uint8_t svb = packed ? packed_read_sv_bit(b->sv_sig, offset + i)
            : b->sv_sig->shared.data[offset + i];
         driving[offset + i] = sv_to_vhdl_byte(svb, b->sv_is_net, vhdl_is_bit);
      }

      if (!b->sv_is_net)
         sched_deposit(m, b->sv_sig,
                       packed ? NULL : b->sv_sig->shared.data + offset,
                       offset, count, -1, false);
      release_signal(m, b->sv_sig, offset, count);
      return;
   }
}

sig_shared_t *model_mixed_signal_proxy(rt_model_t *m, rt_signal_t *sv_sig,
                                       bool sv_is_net,
                                       mixed_bridge_kind_t kind,
                                       bool sv_is_signed,
                                       uint8_t vhdl_size, tree_t where)
{
   for (rt_mixed_bridge_t *b = m->mixed_bridges; b != NULL; b = b->next) {
      if (b->sv_sig == sv_sig && b->kind == kind
          && b->vhdl_size == vhdl_size && b->sv_is_signed == sv_is_signed)
         return &(b->vhdl_sig->shared);
   }

   const uint32_t sv_width = signal_width(sv_sig);
   const bool scalar_word = (kind == MIXED_BRIDGE_INT
                             || kind == MIXED_BRIDGE_REAL);
   const uint32_t vhdl_width = scalar_word ? 1 : sv_width;
   const uint8_t elem_size = scalar_word ? vhdl_size : 1;
   const size_t total_bytes = (size_t)vhdl_width * elem_size;
   const size_t datasz = MAX(3 * total_bytes, 8);
   rt_signal_t *s = static_alloc(m, sizeof(rt_signal_t) + datasz);

   s->where   = where;
   s->n_nexus = 1;
   s->offset  = 0;
   s->parent  = sv_sig->parent;

   s->shared.flags = 0;
   s->shared.size  = total_bytes;

   s->nexus.width        = vhdl_width;
   s->nexus.size         = elem_size;
   s->nexus.n_sources    = 0;
   s->nexus.offset       = 0;
   s->nexus.flags        = NET_F_FAST_DRIVER | NET_F_HAS_INITIAL;
   s->nexus.signal       = s;
   s->nexus.pending      = NULL;
   s->nexus.active_delta = DELTA_CYCLE_MAX;
   s->nexus.event_delta  = DELTA_CYCLE_MAX;
   s->nexus.last_event   = TIME_HIGH;

   *m->nexus_tail = &(s->nexus);
   m->nexus_tail = &(s->nexus.chain);
   m->n_signals++;

   rt_mixed_bridge_t *b = xcalloc(sizeof(rt_mixed_bridge_t));
   b->sv_sig         = sv_sig;
   b->vhdl_sig       = s;
   b->sv_sync_val[0] = xmalloc(total_bytes);
   b->sv_sync_val[1] = xmalloc(total_bytes);
   b->kind           = kind;
   b->sv_is_net      = sv_is_net;
   b->sv_is_signed   = sv_is_signed;
   b->vhdl_size      = elem_size;
   b->next           = m->mixed_bridges;
   m->mixed_bridges  = b;

   if (unlikely(sv_sig->shared.flags & SIG_F_ISLAND))
      rt_island_on_observer_attached(m, sv_sig);

   uint8_t *eff = s->shared.data;
   uint8_t *last = eff + total_bytes;
   uint8_t *driving = eff + 2 * total_bytes;
   if (kind == MIXED_BRIDGE_INT) {
      sv_to_vhdl_int(b, eff);
      memcpy(last, eff, elem_size);
      memcpy(driving, eff, elem_size);
   }
   else if (kind == MIXED_BRIDGE_REAL) {
      memcpy(eff, sv_sig->shared.data, elem_size);
      memcpy(last, eff, elem_size);
      memcpy(driving, eff, elem_size);
   }
   else {
      const bool vhdl_is_bit = (kind == MIXED_BRIDGE_BIT);
      const bool packed = !!(sv_sig->shared.flags & SIG_F_PACKED);
      for (uint32_t i = 0; i < sv_width; i++) {
         const uint8_t svb = packed ? packed_read_sv_bit(sv_sig, i)
            : sv_sig->shared.data[i];
         uint8_t v = sv_to_vhdl_byte(svb, sv_is_net, vhdl_is_bit);
         eff[i] = last[i] = driving[i] = v;
      }
   }

   rt_watch_t *w = watch_new(m, mixed_bridge_sv_event, b, WATCH_EVENT, 1);
   model_set_event_cb(m, sv_sig, 0, sv_width, w);

   rt_watch_t *vw = watch_new(m, mixed_bridge_vhdl_event, b, WATCH_EVENT, 1);
   model_set_event_cb(m, s, 0, vhdl_width, vw);

   return &(s->shared);
}

static void packed_bytes_to_words(const uint8_t *bytes, uint32_t count,
                                  uint64_t *abits, uint64_t *bbits)
{
   const int nwords = (count + 63) / 64;
   for (int i = 0; i < nwords; i++) {
      abits[i] = 0;
      if (bbits != NULL)
         bbits[i] = 0;
   }
   for (uint32_t i = 0; i < count; i++) {
      const uint32_t bit = count - 1 - i;
      const uint8_t v = bytes[i];
      if (v & 1)
         abits[bit / 64] |= UINT64_C(1) << (bit % 64);
      if (bbits != NULL && (v & 2))
         bbits[bit / 64] |= UINT64_C(1) << (bit % 64);
   }
}

static inline uint64_t packed_top_mask(uint32_t width)
{
   return (width & 63) ? ((UINT64_C(1) << (width & 63)) - 1) : ~UINT64_C(0);
}

static inline bool packed_can_fast_direct(const rt_signal_t *s)
{
   return (s->shared.flags & SIG_F_PACKED)
      && s->bit_width <= 64
      && !(s->nexus.flags & (NET_F_FORCED | NET_F_EFFECTIVE | NET_F_CACHE_EVENT))
      && !(s->shared.flags & (SIG_F_POLL_WATCHED | SIG_F_CACHE_EVENT
                              | SIG_F_ISLAND | SIG_F_SVSIM | SIG_F_OBSERVED
                              | SIG_F_EXT_READ | SIG_F_VPI_HELD | SIG_F_VPI_PUT
                              | SIG_F_WDIRECT))
      && s->nexus.n_sources == 0
      && s->nexus.pending == NULL;
}

static bool save_deferred_ex(rt_model_t *m, rt_nexus_t *n, size_t valuesz,
                             const void *init_src, bool *already_saved)
{
   rt_proc_t *ap = get_active_proc();
   if (ap == NULL || !ap->comb)
      return false;

   if (unlikely(m->deferred == NULL))
      m->deferred = xmalloc_array(DEFER_MAX, sizeof(rt_deferred_t));

   unsigned i = 0;
   while (i < m->ndeferred && m->deferred[i].nexus != n)
      i++;
   if (i < m->ndeferred) {
      if (already_saved != NULL)
         *already_saved = true;
      return true;
   }

   if (m->ndeferred < DEFER_MAX) {
      unsigned char *init = valuesz <= sizeof(m->deferred[i].buf)
         ? m->deferred[i].buf : xmalloc(valuesz);
      m->deferred[i].nexus = n;
      m->deferred[i].init = init;
      memcpy(init, init_src, valuesz);
      m->ndeferred++;
      if (already_saved != NULL)
         *already_saved = false;
      return true;
   }
   return false;
}

static bool save_deferred(rt_model_t *m, rt_nexus_t *n, size_t valuesz,
                          const void *init_src)
{
   return save_deferred_ex(m, n, valuesz, init_src, NULL);
}

static bool packed_save_deferred(rt_model_t *m, rt_nexus_t *n, size_t valuesz,
                                 bool *already_saved)
{
   return save_deferred_ex(m, n, valuesz, n->signal->shared.data,
                           already_saved);
}

static inline void packed_merge_last_word(uint64_t *last_a, uint64_t *last_b,
                                          int w, uint64_t old_a, uint64_t old_b,
                                          uint64_t new_a, uint64_t new_b,
                                          bool is4)
{
   if (is4) {
      const uint64_t same = ~((new_a ^ last_a[w]) | (new_b ^ last_b[w]));
      last_a[w] = (last_a[w] & ~same) | (old_a & same);
      last_b[w] = (last_b[w] & ~same) | (old_b & same);
   }
   else {
      const uint64_t same = ~(new_a ^ last_a[w]);
      last_a[w] = (last_a[w] & ~same) | (old_a & same);
   }
}

static void packed_rmw_range(uint64_t *dst_a, uint64_t *dst_b,
                             uint32_t width, uint32_t msb_off, uint32_t count,
                             const uint64_t *src_a, const uint64_t *src_b,
                             const uint64_t *force_mask)
{
   const uint32_t lsb_off = width - msb_off - count;
   const int src_nwords = (count + 63) / 64;
   const int w0 = lsb_off / 64;
   const int w1 = (lsb_off + count - 1) / 64;

   for (int w = w0; w <= w1; w++) {
      const uint32_t d_start = (w == w0) ? (lsb_off % 64) : 0;
      const uint32_t d_end = (w == w1) ? ((lsb_off + count - 1) % 64) : 63;
      const uint32_t span = d_end - d_start + 1;
      uint64_t wmask = (span == 64)
         ? ~UINT64_C(0) : (((UINT64_C(1) << span) - 1) << d_start);
      if (force_mask != NULL)
         wmask &= ~force_mask[w];
      if (wmask == 0)
         continue;

      const uint32_t s_bit = (uint32_t)(w * 64 + d_start) - lsb_off;
      const int sw = s_bit / 64;
      const int ssh = s_bit % 64;
      uint64_t sa = src_a[sw] >> ssh;
      if (ssh != 0 && sw + 1 < src_nwords)
         sa |= src_a[sw + 1] << (64 - ssh);
      const uint64_t val_a = sa << d_start;
      dst_a[w] = (dst_a[w] & ~wmask) | (val_a & wmask);

      if (dst_b != NULL) {
         uint64_t sb = 0;
         if (src_b != NULL) {
            sb = src_b[sw] >> ssh;
            if (ssh != 0 && sw + 1 < src_nwords)
               sb |= src_b[sw + 1] << (64 - ssh);
         }
         const uint64_t val_b = sb << d_start;
         dst_b[w] = (dst_b[w] & ~wmask) | (val_b & wmask);
      }
   }
}

static void deposit_notify(rt_model_t *m, rt_nexus_t *n);

static inline void deposit_packed_notify(rt_model_t *m, rt_signal_t *s)
{
   if (unlikely(m->t0_filter_unknown) && !packed_t0_known(s)) {
      const uint8_t prev = m->wakeup_filter;
      m->wakeup_filter |= WF_T0_SUPPRESS;
      deposit_notify(m, &(s->nexus));
      m->wakeup_filter = prev;
   }
   else
      deposit_notify(m, &(s->nexus));
}

static bool packed_range_differs(const uint64_t *eff_a, const uint64_t *eff_b,
                                 uint32_t width, uint32_t msb_off,
                                 uint32_t count, const uint64_t *src_a,
                                 const uint64_t *src_b,
                                 const uint64_t *force_mask)
{
   const uint32_t lsb_off = width - msb_off - count;
   const int src_nwords = (count + 63) / 64;
   const int w0 = lsb_off / 64;
   const int w1 = (lsb_off + count - 1) / 64;

   for (int w = w0; w <= w1; w++) {
      const uint32_t d_start = (w == w0) ? (lsb_off % 64) : 0;
      const uint32_t d_end = (w == w1) ? ((lsb_off + count - 1) % 64) : 63;
      const uint32_t span = d_end - d_start + 1;
      uint64_t wmask = (span == 64)
         ? ~UINT64_C(0) : (((UINT64_C(1) << span) - 1) << d_start);
      if (force_mask != NULL)
         wmask &= ~force_mask[w];
      if (wmask == 0)
         continue;

      const uint32_t s_bit = (uint32_t)(w * 64 + d_start) - lsb_off;
      const int sw = s_bit / 64;
      const int ssh = s_bit % 64;
      uint64_t sa = src_a[sw] >> ssh;
      if (ssh != 0 && sw + 1 < src_nwords)
         sa |= src_a[sw + 1] << (64 - ssh);
      if (((sa << d_start) ^ eff_a[w]) & wmask)
         return true;

      if (eff_b != NULL) {
         uint64_t sb = 0;
         if (src_b != NULL) {
            sb = src_b[sw] >> ssh;
            if (ssh != 0 && sw + 1 < src_nwords)
               sb |= src_b[sw + 1] << (64 - ssh);
         }
         if (((sb << d_start) ^ eff_b[w]) & wmask)
            return true;
      }
   }
   return false;
}

static void deposit_packed_apply(rt_model_t *m, rt_signal_t *s,
                                 uint32_t msb_off, uint32_t count,
                                 uint64_t a_val, uint64_t b_val,
                                 uint32_t src_flags, bool respect_force,
                                 bool check_comb)
{
   if (count == 0)
      return;

   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);

   const uint32_t width = s->bit_width;
   assert(msb_off + count <= width);

   const int nwords = (width + 63) / 64;
   const bool is4 = !!(s->shared.flags & SIG_F_PACKED4);
   uint64_t *eff_a = (uint64_t *)s->shared.data;
   uint64_t *eff_b = is4 ? eff_a + nwords : NULL;
   uint64_t *last_a = (uint64_t *)(s->shared.data + s->shared.size);
   uint64_t *last_b = is4 ? last_a + nwords : NULL;

   const uint64_t *force_mask = NULL;
   if (unlikely(respect_force && (s->nexus.flags & NET_F_FORCED))) {
      rt_packed_force_t *pf = m->packed_forces
         ? hash_get(m->packed_forces, s) : NULL;
      if (pf != NULL)
         force_mask = pf->mask;
   }

   if (likely(msb_off == 0 && count == width && force_mask == NULL
              && (src_flags & PACK_SRC_SCALAR) && nwords == 1)) {
      const uint64_t top_mask = packed_top_mask(width);
      const uint64_t na = a_val & top_mask;
      const uint64_t nb = (is4 && !(src_flags & PACK_SRC_VEC2))
         ? (b_val & top_mask) : 0;
      if (eff_a[0] == na && (!is4 || eff_b[0] == nb))
         return;

      bool already_saved = false;
      const bool defer = check_comb
         && packed_save_deferred(m, &(s->nexus), s->shared.size,
                                 &already_saved);
      const bool already_delta =
         (s->nexus.last_event == m->now && s->nexus.event_delta == m->iteration)
         || (defer && already_saved);
      const uint64_t oa = eff_a[0];
      const uint64_t ob = is4 ? eff_b[0] : 0;
      eff_a[0] = na;
      if (is4)
         eff_b[0] = nb;
      if (likely(!already_delta)) {
         last_a[0] = oa;
         if (is4)
            last_b[0] = ob;
      }
      else
         packed_merge_last_word(last_a, last_b, 0, oa, ob, na, nb, is4);
      m->trigger_epoch++;
      if (!defer)
         deposit_packed_notify(m, s);
      return;
   }

   const uint64_t *src_a = (src_flags & PACK_SRC_SCALAR)
      ? &a_val : (const uint64_t *)(uintptr_t)a_val;
   const uint64_t *src_b = (src_flags & PACK_SRC_VEC2) ? NULL
      : ((src_flags & PACK_SRC_SCALAR)
         ? &b_val : (const uint64_t *)(uintptr_t)b_val);

   if (msb_off == 0 && count == width && force_mask == NULL) {
      const uint64_t top_mask = packed_top_mask(width);
      bool changed = false;
      for (int i = 0; i < nwords && !changed; i++) {
         const uint64_t msk = (i == nwords - 1) ? top_mask : ~UINT64_C(0);
         if ((eff_a[i] ^ src_a[i]) & msk)
            changed = true;
         if (is4 && ((eff_b[i] ^ (src_b ? src_b[i] : 0)) & msk))
            changed = true;
      }
      if (!changed)
         return;

      bool already_saved = false;
      const bool defer = check_comb
         && packed_save_deferred(m, &(s->nexus), s->shared.size,
                                 &already_saved);
      const bool already_delta =
         (s->nexus.last_event == m->now && s->nexus.event_delta == m->iteration)
         || (defer && already_saved);
      if (likely(!already_delta)) {
         memcpy(last_a, eff_a, s->shared.size);
         memcpy(eff_a, src_a, (size_t)nwords * sizeof(uint64_t));
         eff_a[nwords - 1] &= top_mask;
         if (is4) {
            if (src_b != NULL) {
               memcpy(eff_b, src_b, (size_t)nwords * sizeof(uint64_t));
               eff_b[nwords - 1] &= top_mask;
            }
            else
               memset(eff_b, 0, (size_t)nwords * sizeof(uint64_t));
         }
      }
      else {
         for (int i = 0; i < nwords; i++) {
            const uint64_t msk = (i == nwords - 1) ? top_mask : ~UINT64_C(0);
            const uint64_t oa = eff_a[i];
            const uint64_t ob = is4 ? eff_b[i] : 0;
            const uint64_t na = src_a[i] & msk;
            const uint64_t nb = (is4 && src_b != NULL) ? (src_b[i] & msk) : 0;
            eff_a[i] = na;
            if (is4)
               eff_b[i] = nb;
            packed_merge_last_word(last_a, last_b, i, oa, ob, na, nb, is4);
         }
      }
      m->trigger_epoch++;
      if (!defer)
         deposit_packed_notify(m, s);
      return;
   }

   if (!packed_range_differs(eff_a, eff_b, width, msb_off, count,
                             src_a, src_b, force_mask))
      return;

   bool already_saved = false;
   const bool defer = check_comb
      && packed_save_deferred(m, &(s->nexus), s->shared.size, &already_saved);
   const bool already_delta =
      (s->nexus.last_event == m->now && s->nexus.event_delta == m->iteration)
      || (defer && already_saved);
   if (likely(!already_delta)) {
      memcpy(last_a, eff_a, s->shared.size);
      packed_rmw_range(eff_a, eff_b, width, msb_off, count,
                       src_a, src_b, force_mask);
   }
   else {
      const uint32_t lsb_off = width - msb_off - count;
      const int w0 = lsb_off / 64;
      const int w1 = (lsb_off + count - 1) / 64;
      const int nw_span = w1 - w0 + 1;
      uint64_t sa[8], sb[8];
      uint64_t *heap LOCAL = NULL;
      uint64_t *old_a = sa, *old_b = sb;
      if (nw_span > (int)ARRAY_LEN(sa)) {
         heap = xmalloc_array((size_t)nw_span * (is4 ? 2 : 1), sizeof(uint64_t));
         old_a = heap;
         old_b = is4 ? heap + nw_span : NULL;
      }
      memcpy(old_a, eff_a + w0, (size_t)nw_span * sizeof(uint64_t));
      if (is4)
         memcpy(old_b, eff_b + w0, (size_t)nw_span * sizeof(uint64_t));
      packed_rmw_range(eff_a, eff_b, width, msb_off, count,
                       src_a, src_b, force_mask);
      for (int w = w0; w <= w1; w++)
         packed_merge_last_word(last_a, last_b, w, old_a[w - w0],
                                is4 ? old_b[w - w0] : 0, eff_a[w],
                                is4 ? eff_b[w] : 0, is4);
   }
   m->trigger_epoch++;
   if (!defer)
      deposit_packed_notify(m, s);
}

static void async_packed_deposit(rt_model_t *m, void *arg)
{
   rt_packed_sched_t *ps = arg;
   if (ps->nonblock)
      ps->signal->shared.flags &= ~SIG_F_NB_DEFERQ;
   if (ps->abits != NULL) {
      if (unlikely(ps->signal->shared.flags & SIG_F_ISLAND))
         rt_island_put_packed(m, ps->signal, ps->offset, ps->count,
                              (uint64_t)(uintptr_t)ps->abits,
                              (uint64_t)(uintptr_t)ps->bbits,
                              ps->has_b ? 0 : PACK_SRC_VEC2, false);
      else
         deposit_packed_apply(m, ps->signal, ps->offset, ps->count,
                              (uint64_t)(uintptr_t)ps->abits,
                              (uint64_t)(uintptr_t)ps->bbits,
                              ps->has_b ? 0 : PACK_SRC_VEC2, true, false);
      free(ps->abits);
   }
   else {
      if (unlikely(ps->signal->shared.flags & SIG_F_ISLAND))
         rt_island_put_packed(m, ps->signal, ps->offset, ps->count,
                              ps->small_a, ps->small_b,
                              PACK_SRC_SCALAR | (ps->has_b ? 0 : PACK_SRC_VEC2),
                              false);
      else
         deposit_packed_apply(m, ps->signal, ps->offset, ps->count,
                              ps->small_a, ps->small_b,
                              PACK_SRC_SCALAR | (ps->has_b ? 0 : PACK_SRC_VEC2),
                              true, false);
   }
   ps->abits = ps->bbits = NULL;
   ps->next = m->free_packed_sched;
   m->free_packed_sched = ps;
}

static void drain_nb_packed(rt_model_t *m)
{
   const unsigned n = m->nb_packed_q.count;
   m->nb_packed_q.count = 0;

   nb_packed_t *items = m->nb_packed_q.items;
   for (unsigned i = 0; i < n; i++) {
      rt_signal_t *s = items[i].sig;
      const uint32_t sflags = s->shared.flags;
      if (likely(sflags & SIG_F_FAST_NOOP)) {
         const uint32_t width = s->bit_width;
         const uint64_t top_mask = packed_top_mask(width);
         const bool is4 = !!(sflags & SIG_F_PACKED4);
         const uint64_t na = items[i].a & top_mask;
         const uint64_t nb = (is4 && !(items[i].flags & PACK_SRC_VEC2))
            ? (items[i].b & top_mask) : 0;
         uint64_t *eff_a = (uint64_t *)s->shared.data;
         uint64_t *eff_b = is4 ? eff_a + 1 : NULL;
         if (eff_a[0] == na && (!is4 || eff_b[0] == nb))
            continue;

         uint64_t *last_a = (uint64_t *)(s->shared.data + s->shared.size);
         uint64_t *last_b = is4 ? last_a + 1 : NULL;
         const bool already_delta =
            s->nexus.last_event == m->now
            && s->nexus.event_delta == m->iteration;
         const uint64_t oa = eff_a[0];
         const uint64_t ob = is4 ? eff_b[0] : 0;
         eff_a[0] = na;
         if (is4)
            eff_b[0] = nb;
         if (likely(!already_delta)) {
            last_a[0] = oa;
            if (is4)
               last_b[0] = ob;
         }
         else
            packed_merge_last_word(last_a, last_b, 0, oa, ob, na, nb, is4);
         if (!(sflags & SIG_F_FAST_DIRECT)) {
            m->trigger_epoch++;
            deposit_notify(m, &(s->nexus));
         }
         continue;
      }
      if (unlikely(sflags & SIG_F_ISLAND)
          && rt_island_put_packed(m, s, 0, s->bit_width, items[i].a, items[i].b,
                                  items[i].flags, false))
         continue;
      deposit_packed_apply(m, s, 0, s->bit_width, items[i].a, items[i].b,
                           items[i].flags, true, false);
   }
}

static inline void *packed_delayed_key(rt_signal_t *s, bool nonblock)
{
   return (void *)((uintptr_t)s | (nonblock ? 1u : 0u));
}

static void push_packed_delayed(rt_model_t *m, rt_packed_sched_t *ps,
                                bool nonblock)
{
   if (m->packed_delayed == NULL)
      m->packed_delayed = hash_new(16);

   void *key = packed_delayed_key(ps->signal, nonblock);
   rt_packed_sched_t *head = hash_get(m->packed_delayed, key);
   if (head == NULL || ps->when < head->when) {
      ps->next = head;
      hash_put(m->packed_delayed, key, ps);
   }
   else {
      rt_packed_sched_t *it = head;
      while (it->next != NULL && it->next->when <= ps->when)
         it = it->next;
      ps->next = it->next;
      it->next = ps;
   }
}

static rt_packed_sched_t *pop_packed_delayed(rt_model_t *m, rt_signal_t *s,
                                             bool nonblock)
{
   assert(m->packed_delayed != NULL);
   void *key = packed_delayed_key(s, nonblock);
   rt_packed_sched_t *head = hash_get(m->packed_delayed, key);
   assert(head != NULL);
   if (head->next != NULL)
      hash_put(m->packed_delayed, key, head->next);
   else
      hash_delete(m->packed_delayed, key);
   head->next = NULL;
   return head;
}

static void sched_deposit_packed(rt_model_t *m, rt_signal_t *s,
                                 uint32_t msb_off, uint32_t count,
                                 uint64_t a_val, uint64_t b_val,
                                 uint32_t src_flags, int64_t after,
                                 bool nonblock)
{
   if (after < 0) {
      if (!(s->shared.flags & SIG_F_PACKED_DRIVEN)
          && (s->nexus.flags & NET_F_FORCED))
         s->shared.flags |= SIG_F_REGISTER;
      return;
   }

   if (count == 0)
      return;

   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);

   if (after == 0 && nonblock && msb_off == 0 && count == s->bit_width
       && s->bit_width <= 64 && (src_flags & PACK_SRC_SCALAR)
       && !(s->shared.flags & SIG_F_NB_DEFERQ)) {
      if (m->nb_packed_q.count == m->nb_packed_q.max) {
         m->nb_packed_q.max = MAX(m->nb_packed_q.max * 2, 64);
         m->nb_packed_q.items = xrealloc_array(m->nb_packed_q.items,
                                               m->nb_packed_q.max,
                                               sizeof(nb_packed_t));
      }
      m->nb_packed_q.items[m->nb_packed_q.count++] = (nb_packed_t){
         .sig   = s,
         .a     = a_val,
         .b     = (src_flags & PACK_SRC_VEC2) ? 0 : b_val,
         .flags = src_flags,
      };
      return;
   }

   rt_packed_sched_t *ps = m->free_packed_sched;
   if (ps != NULL)
      m->free_packed_sched = ps->next;
   else
      ps = xmalloc(sizeof(rt_packed_sched_t));

   ps->signal = s;
   ps->offset = msb_off;
   ps->count  = count;
   ps->has_b    = !(src_flags & PACK_SRC_VEC2) && (s->shared.flags & SIG_F_PACKED4);
   ps->nonblock = nonblock;
   ps->next     = NULL;

   if (src_flags & PACK_SRC_SCALAR) {
      ps->abits   = NULL;
      ps->bbits   = NULL;
      ps->small_a = a_val;
      ps->small_b = ps->has_b ? b_val : 0;
   }
   else {
      const int nwords = (count + 63) / 64;
      const size_t wbytes = (size_t)nwords * sizeof(uint64_t);
      uint64_t *buf = xmalloc(ps->has_b ? 2 * wbytes : wbytes);
      memcpy(buf, (const void *)(uintptr_t)a_val, wbytes);
      ps->abits = buf;
      if (ps->has_b) {
         ps->bbits = buf + nwords;
         memcpy(ps->bbits, (const void *)(uintptr_t)b_val, wbytes);
      }
      else
         ps->bbits = NULL;
   }

   if (after == 0) {
      if (nonblock)
         s->shared.flags |= SIG_F_NB_DEFERQ;
      else
         m->quiet.next_is_delta = true;
      deferq_do(nonblock ? &m->nonblockq : &m->driverq,
                async_packed_deposit, ps);
   }
   else {
      ps->when = m->now + after;
      push_packed_delayed(m, ps, nonblock);
      void *e = tag_pointer(s, nonblock
                            ? EVENT_PACKED_NONBLOCK : EVENT_PACKED_DEPOSIT);
      heap_insert(m->eventq_heap, m->now + after, e);
   }
}

static inline void maybe_request_vpi_delta(rt_model_t *m)
{
   if (get_active_proc() == NULL && m->can_create_delta
       && (m->reschedq.count > 0 || m->triggerq.count > 0 || m->procq.count > 0))
      m->quiet.next_is_delta = true;
}

static void force_packed_raw(rt_model_t *m, rt_signal_t *s, uint32_t msb_off,
                             uint32_t count, uint64_t a_val, uint64_t b_val,
                             uint32_t src_flags)
{
   if (count == 0)
      return;

   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);

   const uint32_t width = s->bit_width;
   assert(msb_off + count <= width);
   const int nwords = (width + 63) / 64;
   const bool is4 = !!(s->shared.flags & SIG_F_PACKED4);

   if (m->packed_forces == NULL)
      m->packed_forces = hash_new(16);

   rt_packed_force_t *pf = hash_get(m->packed_forces, s);
   if (pf == NULL) {
      const size_t wbytes = (size_t)nwords * sizeof(uint64_t);
      const size_t alloc = sizeof(rt_packed_force_t) + (is4 ? 3 : 2) * wbytes;
      pf = xcalloc(alloc);
      uint64_t *words = (uint64_t *)(pf + 1);
      pf->mask  = words;
      pf->abits = words + nwords;
      pf->bbits = is4 ? words + 2 * nwords : NULL;
      pf->next  = m->packed_force_list;
      m->packed_force_list = pf;
      hash_put(m->packed_forces, s, pf);
   }

   const uint64_t *src_a = (src_flags & PACK_SRC_SCALAR)
      ? &a_val : (const uint64_t *)(uintptr_t)a_val;
   const uint64_t *src_b = (src_flags & PACK_SRC_VEC2) ? NULL
      : ((src_flags & PACK_SRC_SCALAR)
         ? &b_val : (const uint64_t *)(uintptr_t)b_val);

   const uint32_t lsb_off = width - msb_off - count;
   const int w0 = lsb_off / 64;
   const int w1 = (lsb_off + count - 1) / 64;
   for (int w = w0; w <= w1; w++) {
      const uint32_t d_start = (w == w0) ? (lsb_off % 64) : 0;
      const uint32_t d_end = (w == w1) ? ((lsb_off + count - 1) % 64) : 63;
      const uint32_t span = d_end - d_start + 1;
      const uint64_t wmask = (span == 64)
         ? ~UINT64_C(0) : (((UINT64_C(1) << span) - 1) << d_start);
      pf->mask[w] |= wmask;
   }
   packed_rmw_range(pf->abits, pf->bbits, width, msb_off, count,
                    src_a, src_b, NULL);
   s->nexus.flags |= NET_F_FORCED;
   s->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);

   deposit_packed_apply(m, s, msb_off, count, a_val, b_val, src_flags,
                        false, false);
   maybe_request_vpi_delta(m);
}

static void force_packed(rt_model_t *m, rt_signal_t *s, uint32_t msb_off,
                         uint32_t count, uint64_t a_val, uint64_t b_val,
                         uint32_t src_flags)
{
   if (count == 0)
      return;

   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);

   if (unlikely(s->shared.flags & SIG_F_ISLAND)
       && rt_island_put_packed(m, s, msb_off, count, a_val, b_val,
                               src_flags, true))
      return;

   force_packed_raw(m, s, msb_off, count, a_val, b_val, src_flags);
}

static void release_packed(rt_model_t *m, rt_signal_t *s, uint32_t msb_off,
                           uint32_t count, bool immediate)
{
   if (count == 0)
      return;

   if (unlikely(s->shared.flags & SIG_F_ISLAND)
       && rt_island_release_slice(m, s, msb_off, count, immediate))
      return;

   if (!(s->nexus.flags & NET_F_FORCED))
      return;

   rt_packed_force_t *pf = m->packed_forces
      ? hash_get(m->packed_forces, s) : NULL;
   if (pf == NULL) {
      s->nexus.flags &= ~NET_F_FORCED;
      return;
   }

   const uint32_t width = s->bit_width;
   assert(msb_off + count <= width);
   const int nwords = (width + 63) / 64;
   const bool is4 = !!(s->shared.flags & SIG_F_PACKED4);

   // Only the bits that are forced take the value of the drivers: a
   // release of the others changes nothing (as release_signal_now)
   uint64_t was_buf[4];
   uint64_t *was = nwords <= ARRAY_LEN(was_buf)
      ? was_buf : xmalloc_array(nwords, sizeof(uint64_t));
   const uint32_t lsb_off = width - msb_off - count;
   const int w0 = lsb_off / 64;
   const int w1 = (lsb_off + count - 1) / 64;
   for (int w = w0; w <= w1; w++) {
      const uint32_t d_start = (w == w0) ? (lsb_off % 64) : 0;
      const uint32_t d_end = (w == w1) ? ((lsb_off + count - 1) % 64) : 63;
      const uint32_t span = d_end - d_start + 1;
      const uint64_t wmask = (span == 64)
         ? ~UINT64_C(0) : (((UINT64_C(1) << span) - 1) << d_start);
      was[w] = pf->mask[w] & wmask;
      pf->mask[w] &= ~wmask;
   }

   bool any_forced = false;
   for (int w = 0; w < nwords && !any_forced; w++)
      any_forced = pf->mask[w] != 0;
   if (!any_forced) {
      s->nexus.flags &= ~NET_F_FORCED;
      if (s->bit_width <= 64) {
         s->shared.flags |= SIG_F_FAST_NOOP;
         if (packed_can_fast_direct(s))
            s->shared.flags |= SIG_F_FAST_DIRECT;
      }
   }

   if (!(s->shared.flags & SIG_F_PACKED_DRIVEN)
       && (s->shared.flags & SIG_F_REGISTER)) {
      if (!any_forced)
         s->shared.flags &= ~SIG_F_REGISTER;
      if (was != was_buf)
         free(was);
      return;
   }

   const uint64_t *drv_a = (const uint64_t *)(s->shared.data + 2 * s->shared.size);
   const uint64_t *drv_b = is4 ? drv_a + nwords : NULL;
   uint64_t *eff_a = (uint64_t *)s->shared.data;
   uint64_t *eff_b = is4 ? eff_a + nwords : NULL;
   uint64_t *last_a = (uint64_t *)(s->shared.data + s->shared.size);

   bool changed = false;
   for (int w = w0; w <= w1; w++) {
      const uint64_t wmask = was[w];
      if ((eff_a[w] ^ drv_a[w]) & wmask)
         changed = true;
      if (is4 && ((eff_b[w] ^ drv_b[w]) & wmask))
         changed = true;
   }
   if (changed) {
      uint64_t *last_b = is4 ? last_a + nwords : NULL;
      const bool already_delta =
         s->nexus.last_event == m->now && s->nexus.event_delta == m->iteration;
      if (likely(!already_delta))
         memcpy(last_a, eff_a, s->shared.size);
      for (int w = w0; w <= w1; w++) {
         const uint64_t wmask = was[w];
         const uint64_t oa = eff_a[w];
         const uint64_t ob = is4 ? eff_b[w] : 0;
         eff_a[w] = (eff_a[w] & ~wmask) | (drv_a[w] & wmask);
         if (is4)
            eff_b[w] = (eff_b[w] & ~wmask) | (drv_b[w] & wmask);
         if (unlikely(already_delta))
            packed_merge_last_word(last_a, last_b, w, oa, ob, eff_a[w],
                                   is4 ? eff_b[w] : 0, is4);
      }
      m->trigger_epoch++;
      deposit_notify(m, &(s->nexus));
      maybe_request_vpi_delta(m);
   }

   if (!any_forced)
      s->shared.flags &= ~SIG_F_REGISTER;
   if (was != was_buf)
      free(was);
}

static bool heap_delete_ptr_cb(uint64_t key, void *value, void *ctx)
{
   return value == ctx;
}

static inline bool is_sv_immediate(const rt_signal_t *s)
{
   // SystemVerilog force and release take effect immediately (IEEE 1800-2017
   // 10.6.2); VHDL signals and VHDL processes keep IEEE 1076 delta semantics.
   if (tree_kind(s->where) != T_VERILOG)
      return false;
   rt_proc_t *proc = get_active_proc();
   return proc == NULL || proc->verilog;
}

static void clear_pseudo_waveforms(rt_model_t *m, rt_nexus_t *n,
                                   rt_source_t *src)
{
   for (waveform_t *it = src->u.pseudo.waveforms.next, *tmp;
        it != NULL; it = tmp) {
      tmp = it->next;
      free_value(n, it->value);
      free_waveform(m, it);
   }
   src->u.pseudo.waveforms.next = NULL;
}

static rt_nexus_t *alias_hub_for_nexus(rt_model_t *m, rt_nexus_t *n)
{
   if (likely(m->alias_hubs == NULL) || !(n->flags & NET_F_INOUT))
      return NULL;

   rt_nexus_t *cur = n;
   while (cur->flags & NET_F_INOUT) {
      rt_nexus_t *up = NULL;
      for (rt_source_t *o = cur->outputs; o; o = o->chain_output) {
         if (o->tag == SOURCE_PORT) {
            up = o->u.port.output;
            if (hset_contains(m->alias_hubs, up->signal))
               return up;
            break;
         }
      }
      if (up == NULL)
         break;
      cur = up;
   }

   return NULL;
}

static void propagate_inout_effective_now(rt_model_t *m, rt_nexus_t *n)
{
   if (n->n_sources == 0)
      return;

   for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
      if (s->tag == SOURCE_PORT
          && (s->u.port.input->flags & NET_F_INOUT)
          && tree_kind(s->u.port.input->signal->where) == T_VERILOG) {
         rt_nexus_t *inp = s->u.port.input;
         if (inp->flags & NET_F_PENDING)
            heap_delete(m->effective_heap, heap_delete_ptr_cb, inp);
         update_effective(m, inp);
         propagate_inout_effective_now(m, inp);
      }
   }
}

static void update_nexus_now(rt_model_t *m, rt_nexus_t *n)
{
   if (n->flags & NET_F_PENDING) {
      heap_delete(m->driving_heap, heap_delete_ptr_cb, n);
      heap_delete(m->effective_heap, heap_delete_ptr_cb, n);
      n->flags &= ~NET_F_PENDING;
   }

   update_driving(m, n, true);

   // Propagate immediately to connected Verilog output ports that
   // update_driving deferred because they have multiple sources
   for (rt_source_t *o = n->outputs; o; o = o->chain_output) {
      if (o->tag == SOURCE_PORT
          && (o->u.port.output->flags & NET_F_PENDING)
          && tree_kind(o->u.port.output->signal->where) == T_VERILOG)
         update_nexus_now(m, o->u.port.output);
   }

   if (n->flags & NET_F_PENDING) {
      // The effective value must be calculated separately
      heap_delete(m->effective_heap, heap_delete_ptr_cb, n);
      update_effective(m, n);
   }

   propagate_inout_effective_now(m, n);

   maybe_request_vpi_delta(m);
}

static void force_signal_raw(rt_model_t *m, rt_signal_t *s, const void *values,
                             int offset, size_t count)
{
   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);

   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      if (count == 0)
         return;
      const int nwords = (count + 63) / 64;
      uint64_t sa[4], sb[4];
      uint64_t *heap LOCAL = NULL;
      uint64_t *pa = sa, *pb = sb;
      if (nwords > ARRAY_LEN(sa)) {
         heap = xmalloc_array(nwords * 2, sizeof(uint64_t));
         pa = heap;
         pb = heap + nwords;
      }
      packed_bytes_to_words(values, count, pa, pb);
      force_packed_raw(m, s, offset, count, (uint64_t)(uintptr_t)pa,
                       (uint64_t)(uintptr_t)pb, 0);
      return;
   }

   TRACE("force signal %s+%d to %s", istr(tree_ident(s->where)), offset,
         fmt_values(values, count));

   assert(m->can_create_delta);

   const bool immediate = is_sv_immediate(s);

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   const char *vptr = values;
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      rt_nexus_t *target = alias_hub_for_nexus(m, n) ?: n;
      target->flags |= NET_F_FORCED;

      rt_source_t *src = get_pseudo_source(m, target, SOURCE_FORCING);
      copy_value_ptr(target, &(src->u.pseudo.waveforms.value), vptr);
      src->disconnected = 0;

      if (immediate) {
         clear_pseudo_waveforms(m, target, src);
         src->u.pseudo.waveforms.when = m->now;
         update_nexus_now(m, target);
      }
      else {
         waveform_t *w = alloc_waveform(m);
         w->when  = m->now;
         w->next  = NULL;
         w->value = alloc_value(m, target);

         copy_value_ptr(target, &w->value, vptr);

         queue_waveform(m, &src->u.pseudo.waveforms, w);

         deltaq_insert_pseudo_source(m, 0, src, false);
      }

      vptr += n->width * n->size;
   }
}

void force_signal(rt_model_t *m, rt_signal_t *s, const void *values,
                  int offset, size_t count)
{
   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely(s->shared.flags & SIG_F_VHDL_CORE))
      rt_svcore_vhdl_on_sig_force(m, s);

   if (unlikely(m->mixed_bridges != NULL))
      mixed_bridge_force(m, s, values, offset, count);

   RT_LOCK(s->lock);

   if (unlikely(s->shared.flags & SIG_F_ISLAND)) {
      if (s->shared.flags & SIG_F_PACKED) {
         if (count == 0)
            return;
         const int nwords = (count + 63) / 64;
         uint64_t sa[4], sb[4];
         uint64_t *heap LOCAL = NULL;
         uint64_t *pa = sa, *pb = sb;
         if (nwords > ARRAY_LEN(sa)) {
            heap = xmalloc_array(nwords * 2, sizeof(uint64_t));
            pa = heap;
            pb = heap + nwords;
         }
         packed_bytes_to_words(values, count, pa, pb);
         if (rt_island_put_packed(m, s, offset, count, (uint64_t)(uintptr_t)pa,
                                  (uint64_t)(uintptr_t)pb, 0, true))
            return;
      }
      else if (rt_island_put_bytes(m, s, values, offset, count, true))
         return;
   }

   force_signal_raw(m, s, values, offset, count);
}

void release_signal(rt_model_t *m, rt_signal_t *s, int offset, size_t count)
{
   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely(s->shared.flags & SIG_F_VHDL_CORE))
      rt_svcore_vhdl_on_sig_force(m, s);

   if (unlikely(m->mixed_bridges != NULL))
      mixed_bridge_release(m, s, offset, count);

   RT_LOCK(s->lock);

   const bool immediate = is_sv_immediate(s);

   if (unlikely(s->shared.flags & SIG_F_ISLAND)) {
      assert(m->can_create_delta);
      if (rt_island_release_slice(m, s, offset, count, immediate))
         return;
   }

   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      assert(m->can_create_delta);
      release_packed(m, s, offset, count, immediate);
      return;
   }

   TRACE("release signal %s+%d", istr(tree_ident(s->where)), offset);

   assert(m->can_create_delta);

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      rt_nexus_t *target = alias_hub_for_nexus(m, n) ?: n;

      // Releasing a net which is not forced has no effect (IEEE 1800-2017
      // 10.6.2): it must not take the value of a source it never had
      if (!(target->flags & NET_F_FORCED))
         continue;

      target->flags &= ~NET_F_FORCED;

      rt_source_t *src = get_pseudo_source(m, target, SOURCE_FORCING);
      if (immediate) {
         clear_pseudo_waveforms(m, target, src);
         src->disconnected = 1;
         update_nexus_now(m, target);
      }
      else
         deltaq_insert_pseudo_source(m, 0, src, false);
   }
}

void release_signal_now(rt_model_t *m, rt_signal_t *s, int offset,
                        size_t count)
{
   // A net which is released takes the value of its drivers immediately
   // (IEEE 1800-2017 section 10.6.2)
   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely(s->shared.flags & SIG_F_VHDL_CORE))
      rt_svcore_vhdl_on_sig_force(m, s);

   RT_LOCK(s->lock);

   if (unlikely(s->shared.flags & SIG_F_ISLAND)) {
      assert(m->can_create_delta);
      if (rt_island_vpi_release_slice(m, s, offset, count))
         return;
   }

   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      assert(m->can_create_delta);
      release_packed(m, s, offset, count, true);
      return;
   }

   TRACE("release signal %s+%d now", istr(tree_ident(s->where)), offset);

   assert(m->can_create_delta);

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      rt_nexus_t *target = alias_hub_for_nexus(m, n) ?: n;

      if (!(target->flags & NET_F_FORCED))
         continue;

      target->flags &= ~NET_F_FORCED;

      rt_source_t *src = get_pseudo_source(m, target, SOURCE_FORCING);
      clear_pseudo_waveforms(m, target, src);
      src->disconnected = 1;

      update_nexus_now(m, target);
   }
}

static void deposit_notify(rt_model_t *m, rt_nexus_t *n)
{
   // A cached result of a trigger may predate the event
   m->trigger_epoch++;

   if (likely(!(m->wakeup_filter & WF_T0_SUPPRESS))) {
      n->last_event = m->now;
      n->event_delta = m->iteration;
      if (unlikely(m->has_level_trigger)
          && !(n->signal->shared.flags & SIG_F_PACKED))
         n->signal->last_event_seq = m->event_seq;

      if (n->flags & NET_F_CACHE_EVENT)
         set_event_flag(m, n->signal);

      sv_poll_notify_sig(n->signal);
   }

   m->wake_nexus = n;
   wakeup_all(m, &(n->pending));
   m->wake_nexus = NULL;

   // The effective value of a connected port of mode inout is that
   // of the actual
   if (n->n_sources > 0) {
      for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
         if (s->tag == SOURCE_PORT
             && (s->u.port.input->flags & NET_F_INOUT))
            enqueue_effective(m, s->u.port.input);
      }
   }

   const bool island_out = unlikely(n->signal->shared.flags & SIG_F_ISLAND);
   const bool unres_port_out = unlikely(n->outputs != NULL)
      && !(n->flags & NET_F_INOUT) && n->signal->resolution == NULL;
   if (n->n_sources == 0 && (island_out || unres_port_out)) {
      for (rt_source_t *o = n->outputs; o; o = o->chain_output) {
         switch (o->tag) {
         case SOURCE_PORT:
            if (island_out
                || (!(o->u.port.output->flags & NET_F_INOUT)
                    && o->u.port.output->signal->resolution == NULL))
               update_driving(m, o->u.port.output, false);
            break;
         case SOURCE_ACTIVE:
            if (island_out)
               wakeup_one(m, o->u.wakeable);
            break;
         default:
            should_not_reach_here();
         }
      }
   }
}

static void flush_deferred(rt_model_t *m)
{
   const unsigned n = m->ndeferred;
   m->ndeferred = 0;

   for (unsigned i = 0; i < n; i++) {
      rt_nexus_t *nx = m->deferred[i].nexus;
      const size_t valuesz = (nx->signal->shared.flags & SIG_F_PACKED)
         ? nx->signal->shared.size : (size_t)nx->size * nx->width;
      if (!cmp_bytes(nexus_effective(nx), m->deferred[i].init, valuesz))
         deposit_notify(m, nx);
      else {
         // The update events of a variable which an always_comb process
         // assigned and restored still resume an explicit event control or
         // wait (IEEE 1800-2017 9.4.2) but not the always_comb and
         // always_latch processes which see only the final value
         m->wakeup_filter |= WF_SKIP_COMB;
         deposit_notify(m, nx);
         m->wakeup_filter &= ~WF_SKIP_COMB;
      }
      if (m->deferred[i].init != m->deferred[i].buf)
         free(m->deferred[i].init);
   }
}

void deposit_signal(rt_model_t *m, rt_signal_t *s, const void *values,
                    int offset, size_t count)
{
   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely(s->shared.flags & SIG_F_VHDL_CORE))
      rt_svcore_vhdl_on_sig_write(m, s);

   RT_LOCK(s->lock);

   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      if (count == 0)
         return;
      assert(get_active_proc() == NULL || !get_active_proc()->wakeable.postponed
             || get_active_proc()->wakeable.sampler);
      const int nwords = (count + 63) / 64;
      uint64_t sa[4], sb[4];
      uint64_t *heap LOCAL = NULL;
      uint64_t *pa = sa, *pb = sb;
      if (nwords > ARRAY_LEN(sa)) {
         heap = xmalloc_array(nwords * 2, sizeof(uint64_t));
         pa = heap;
         pb = heap + nwords;
      }
      packed_bytes_to_words(values, count, pa, pb);
      deposit_packed_apply(m, s, offset, count, (uint64_t)(uintptr_t)pa,
                           (uint64_t)(uintptr_t)pb, 0, true, true);
      return;
   }

   TRACE("deposit signal %s+%d value=%s count=%zd", istr(tree_ident(s->where)),
         offset, fmt_values(values, count * s->nexus.size), count);

   // A VPI application may deposit a value outside of any process
   assert(get_active_proc() == NULL || !get_active_proc()->wakeable.postponed
          || get_active_proc()->wakeable.sampler);

   if (likely(count == 1 && s->nexus.size == 1)) {
      rt_nexus_t *n = (offset == 0 && s->nexus.width == 1)
         ? &(s->nexus) : split_nexus(m, s, offset, 1);
      rt_nexus_t *hub = unlikely(m->alias_hubs != NULL
                                 && (n->flags & NET_F_INOUT))
         ? alias_hub_for_nexus(m, n) : NULL;
      rt_nexus_t *target = hub ?: n;

      if (likely(!(target->flags & NET_F_FORCED))) {
         const uint8_t nv = *(const uint8_t *)values;
         uint8_t *eff = (uint8_t *)nexus_effective(target);
         const uint8_t ov = *eff;
         if (ov != nv) {
            uint8_t *last = (uint8_t *)nexus_last_value(target);
            const bool defer = unlikely(m->ndeferred > 0
                                        || get_active_proc() != NULL)
               ? save_deferred(m, target, 1, &ov) : false;

            if ((target->flags & NET_F_EFFECTIVE)
                && target->n_sources == 0
                && (unlikely(target->signal->shared.flags & SIG_F_ISLAND)
                    || (unlikely(target->outputs != NULL)
                        && !(target->flags & NET_F_INOUT)
                        && target->signal->resolution == NULL)))
               *(uint8_t *)nexus_driving(target) = nv;

            *last = ov;
            *eff = nv;
            m->trigger_epoch++;

            const bool suppress = unlikely(m->t0_filter_unknown)
               && !bytes_t0_known(target->signal, eff, 1);
            const uint8_t prev_wf = m->wakeup_filter;
            if (suppress)
               m->wakeup_filter |= WF_T0_SUPPRESS;

            if (!defer)
               deposit_notify(m, target);

            if (hub != NULL)
               propagate_inout_effective_now(m, hub);

            m->wakeup_filter = prev_wf;
         }
      }

      if (unlikely(target->flags & NET_F_PENDING)) {
         heap_delete(m->effective_heap, heap_delete_ptr_cb, target);
         target->flags &= ~NET_F_PENDING;
      }
      return;
   }

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   const char *vptr = values;
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      rt_nexus_t *hub = alias_hub_for_nexus(m, n);
      rt_nexus_t *target = hub ?: n;

      unsigned char *eff = nexus_effective(target);
      unsigned char *last = nexus_last_value(target);

      const size_t valuesz = target->size * target->width;

      if (target->flags & NET_F_FORCED) {
         // A procedural assignment does not change a forced variable or net
         vptr += valuesz;
         continue;
      }

      if (!cmp_bytes(eff, vptr, valuesz)) {
         const bool defer = save_deferred(m, target, valuesz, eff);

         if ((target->flags & NET_F_EFFECTIVE)
             && target->n_sources == 0
             && (unlikely(target->signal->shared.flags & SIG_F_ISLAND)
                 || (unlikely(target->outputs != NULL)
                     && !(target->flags & NET_F_INOUT)
                     && target->signal->resolution == NULL)))
            memcpy(nexus_driving(target), vptr, valuesz);

         copy2(last, eff, vptr, valuesz);
         m->trigger_epoch++;

         const bool suppress = unlikely(m->t0_filter_unknown)
            && !bytes_t0_known(target->signal, eff, valuesz);
         const uint8_t prev_wf = m->wakeup_filter;
         if (suppress)
            m->wakeup_filter |= WF_T0_SUPPRESS;

         if (!defer)
            deposit_notify(m, target);

         if (hub != NULL)
            propagate_inout_effective_now(m, hub);

         m->wakeup_filter = prev_wf;
      }

      if (target->flags & NET_F_PENDING) {
         // Cancel any deferred effective value update
         heap_delete(m->effective_heap, heap_delete_ptr_cb, target);
         target->flags &= ~NET_F_PENDING;
      }

      vptr += valuesz;
   }
}

bool rt_model_sig_needs_driving_pub(const rt_signal_t *s)
{
   if (s == NULL || (s->shared.flags & SIG_F_PACKED))
      return false;
   const rt_nexus_t *n = &(s->nexus);
   for (int i = 0; i < s->n_nexus; i++, n = n->chain) {
      if ((n->flags & NET_F_EFFECTIVE) && !(n->flags & NET_F_INOUT)
          && n->outputs != NULL)
         return true;
   }
   return false;
}

void deposit_signal_driving(rt_model_t *m, rt_signal_t *s, const void *values,
                            int offset, size_t count)
{
   if (s == NULL || count == 0)
      return;
   deposit_signal(m, s, values, offset, count);
   if (s->shared.flags & SIG_F_PACKED)
      return;

   RT_LOCK(s->lock);
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   const char *vptr = values;
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      rt_nexus_t *target = alias_hub_for_nexus(m, n) ?: n;
      const size_t valuesz = target->size * target->width;
      if ((target->flags & NET_F_EFFECTIVE) && !(target->flags & NET_F_FORCED)
          && !(target->flags & NET_F_INOUT) && target->n_sources == 0
          && target->outputs != NULL) {
         void *drv = nexus_driving(target);
         if (!cmp_bytes(drv, vptr, valuesz)) {
            memcpy(drv, vptr, valuesz);
            target->active_delta = m->iteration;
            for (rt_source_t *o = target->outputs; o; o = o->chain_output) {
               if (o->tag == SOURCE_ACTIVE)
                  wakeup_one(m, o->u.wakeable);
               else if (o->tag == SOURCE_PORT)
                  update_driving(m, o->u.port.output, false);
            }
         }
      }
      vptr += valuesz;
   }
}

static void sched_deposit_ex(rt_model_t *m, rt_signal_t *s, const void *values,
                             int offset, size_t count, int64_t after,
                             bool nonblock, bool internal_pub)
{
   if (after == 0 && !internal_pub && unlikely(s->shared.flags & SIG_F_VHDL_CORE))
      rt_svcore_vhdl_on_sig_write(m, s);

   RT_LOCK(s->lock);

   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      assert(m->can_create_delta);
      if (after < 0) {
         sched_deposit_packed(m, s, offset, count, 0, 0, PACK_SRC_SCALAR,
                              after, nonblock);
         return;
      }
      if (count == 0)
         return;
      const int nwords = (count + 63) / 64;
      uint64_t sa[4], sb[4];
      uint64_t *heap LOCAL = NULL;
      uint64_t *pa = sa, *pb = sb;
      if (nwords > ARRAY_LEN(sa)) {
         heap = xmalloc_array(nwords * 2, sizeof(uint64_t));
         pa = heap;
         pb = heap + nwords;
      }
      packed_bytes_to_words(values, count, pa, pb);
      sched_deposit_packed(m, s, offset, count, (uint64_t)(uintptr_t)pa,
                           (uint64_t)(uintptr_t)pb, 0, after, nonblock);
      return;
   }

   TRACE("schedule deposit %s+%d value=%s count=%zd after=%s",
         istr(tree_ident(s->where)), offset,
         fmt_values(values, count * s->nexus.size), count, trace_time(after));

   assert(m->can_create_delta);

   // A negative delay gives a variable which is being released its forced
   // value unless it is assigned in this time step
   const bool keep = after < 0;
   if (keep)
      after = 0;

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   const char *vptr = values;
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      if (keep) {
         // A variable with a continuous assignment returns to its value
         bool driven = (s->shared.flags & SIG_F_PACKED_DRIVEN) != 0;
         for (rt_source_t *src = &(n->sources); src != NULL && !driven;
              src = src->chain_input)
            driven = src->tag == SOURCE_DRIVER || src->tag == SOURCE_PORT;

         if (driven) {
            vptr += n->width * n->size;
            continue;
         }

         // Nothing drives the variable once released so it keeps whatever
         // value it has, including one assigned later in this time step
         if (n->flags & NET_F_FORCED)
            s->shared.flags |= SIG_F_REGISTER;

         vptr += n->width * n->size;
         continue;
      }

      rt_nexus_t *target = alias_hub_for_nexus(m, n) ?: n;

      rt_source_t *src = get_pseudo_source(m, target, SOURCE_DEPOSIT);
      src->internal_pub = internal_pub ? 1u : 0u;

      waveform_t *w = alloc_waveform(m);
      w->when  = m->now + after;
      w->next  = NULL;
      w->value = alloc_value(m, target);

      copy_value_ptr(target, &w->value, vptr);

      queue_waveform(m, &src->u.pseudo.waveforms, w);

      if (nonblock && after == 0)
         deferq_do(&m->nonblockq, async_pseudo_source, src);
      else
         deltaq_insert_pseudo_source(m, after, src, nonblock);

      vptr += n->width * n->size;
   }
}

void sched_deposit(rt_model_t *m, rt_signal_t *s, const void *values,
                   int offset, size_t count, int64_t after, bool nonblock)
{
   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   sched_deposit_ex(m, s, values, offset, count, after, nonblock, false);
}

static inline bool nexus_direct_publish_ok(const rt_nexus_t *n)
{
   if (unlikely(n->n_sources != 0
                || (n->flags & (NET_F_FORCED | NET_F_EFFECTIVE | NET_F_INOUT))))
      return false;

   for (const rt_source_t *o = n->outputs; o != NULL; o = o->chain_output) {
      if (unlikely(o->tag == SOURCE_PORT
                   && (o->u.port.output->flags & NET_F_INOUT)))
         return false;
   }

   return true;
}

static void async_island_publish_all(rt_model_t *m, void *arg)
{
   (void)arg;
   const uint32_t count = m->isl_pub_n;
   const rt_isl_pub_t *pubs = m->isl_pub;
   const uint8_t *data = m->isl_pub_data;

   for (uint32_t i = 0; i < count; i++) {
      rt_nexus_t *n = pubs[i].nexus;
      const uint32_t nbytes = pubs[i].nbytes;
      const uint8_t *val = (nbytes <= sizeof(pubs[i].inline_val))
         ? pubs[i].inline_val : (data + pubs[i].val_off);

      if (likely((uint32_t)n->width * n->size == nbytes
                 && n->n_sources == 0
                 && !(n->flags & (NET_F_FORCED | NET_F_EFFECTIVE)))) {
         n->active_delta = m->iteration;
         n->flags &= ~NET_F_PENDING;
         if (unlikely(mtp.on))
            mtp.nupd_drv++;

         put_effective(m, n, val);

         if (unlikely(n->outputs != NULL))
            update_driving_outputs(m, n);
      }
      else {
         // Nexus was split, forced, or gained a source after queueing
         size_t left = nbytes;
         const uint8_t *vp = val;
         for (rt_nexus_t *it = n; left > 0 && it != NULL; it = it->chain) {
            const size_t sz = (size_t)it->width * it->size;
            if (!(it->flags & NET_F_FORCED)) {
               it->active_delta = m->iteration;
               it->flags &= ~NET_F_PENDING;
               if (unlikely(mtp.on))
                  mtp.nupd_drv++;

               put_driving(m, it, vp);

               if (it->outputs != NULL)
                  update_driving_outputs(m, it);
            }
            vp += sz;
            left -= sz;
         }
      }
   }

   assert(m->isl_pub_n == count);
   m->isl_pub_n = 0;
   m->isl_pub_data_len = 0;
}

static inline void isl_pub_enqueue(rt_model_t *m, rt_nexus_t *n,
                                   const void *vptr, uint32_t nbytes)
{
   if (m->isl_pub_n == 0) {
      deferq_do(&m->driverq, async_island_publish_all, m);
      m->quiet.next_is_delta = true;
   }

   if (unlikely(m->isl_pub_n == m->isl_pub_cap)) {
      m->isl_pub_cap = m->isl_pub_cap ? m->isl_pub_cap * 2 : 64;
      m->isl_pub = xrealloc_array(m->isl_pub, m->isl_pub_cap,
                                  sizeof(rt_isl_pub_t));
   }

   rt_isl_pub_t *e = &(m->isl_pub[m->isl_pub_n++]);
   e->nexus = n;
   e->nbytes = nbytes;

   if (nbytes <= sizeof(e->inline_val)) {
      e->val_off = 0;
      memcpy(e->inline_val, vptr, nbytes);
   }
   else {
      const uint32_t need = m->isl_pub_data_len + nbytes;
      if (unlikely(need > m->isl_pub_data_cap)) {
         uint32_t cap = m->isl_pub_data_cap ? m->isl_pub_data_cap * 2 : 1024;
         while (cap < need)
            cap *= 2;
         m->isl_pub_data_cap = cap;
         m->isl_pub_data = xrealloc(m->isl_pub_data, cap);
      }
      e->val_off = m->isl_pub_data_len;
      memcpy(m->isl_pub_data + e->val_off, vptr, nbytes);
      m->isl_pub_data_len = need;
   }
}

void sched_island_publish(rt_model_t *m, rt_signal_t *s, const void *values,
                          int offset, size_t count)
{
   RT_LOCK(s->lock);

   if (unlikely(s->shared.flags & SIG_F_PACKED) || unlikely(count == 0)) {
      sched_deposit_ex(m, s, values, offset, count, 0, false, true);
      return;
   }

   assert(m->can_create_delta);

   // Fast path for a single unsplit nexus
   if (likely(offset == 0 && s->nexus.width == count)) {
      rt_nexus_t *n = &(s->nexus);
      if (likely(nexus_direct_publish_ok(n))) {
         isl_pub_enqueue(m, n, values, (uint32_t)n->width * n->size);
         return;
      }
      sched_deposit_ex(m, s, values, offset, count, 0, false, true);
      return;
   }

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   const uint8_t *vptr = values;
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      const uint32_t nbytes = (uint32_t)n->width * n->size;
      if (likely(nexus_direct_publish_ok(n)))
         isl_pub_enqueue(m, n, vptr, nbytes);
      else
         sched_deposit_ex(m, s, vptr, (int)(n->offset / n->size), n->width,
                          0, false, true);

      vptr += nbytes;
   }
}

bool model_can_create_delta(rt_model_t *m)
{
   return m->can_create_delta;
}

bool model_blocking_update(rt_model_t *m)
{
   return m->blocking_update;
}

void model_vpi_put_done(rt_model_t *m)
{
   // A put from VPI changes a SystemVerilog object at once, as a blocking
   // assignment does: an edge is detected when the value changes (IEEE
   // 1800-2017 4.5, 9.4.2), so the triggers the put woke run now, and a
   // change and a change back in one callback are two edges, as the
   // islands see them (inline_edge), rather than what the triggers would
   // see at the end of the region
   if (m->triggerq.count == 0)
      return;

   m->trigger_epoch++;

   // Only the triggers, not the processes on the reschedule queue as
   // deferq_run would
   deferq_t dq = {};
   while (m->triggerq.count > 0) {
      deferq_swap(&m->triggerq, &dq);
      for (unsigned i = 0; i < dq.count; i++)
         (*dq.tasks[i].fn)(m, dq.tasks[i].arg);
      dq.count = 0;
   }
   deferq_swap(&m->triggerq, &dq);   // Keep the larger buffer
   free(dq.tasks);
}

rt_nexus_t *model_wake_nexus(rt_model_t *m)
{
   // The nexus whose event wakes the watch that is running inline, if any
   return m->wake_nexus;
}

bool model_in_reset(rt_model_t *m)
{
   return m != NULL && m->in_reset;
}

bool model_procs_started(rt_model_t *m)
{
   // Whether the processes of time zero have started (model_cycle_body):
   // false during cbStartOfSimulation and before the initial delta-0
   // procedures reach their event controls (e.g. cbNextSimTime at t=0)
   return m->procs_started || m->now > 0;
}

int64_t model_now(rt_model_t *m, unsigned *deltas)
{
   if (deltas != NULL)
      *deltas = MAX(m->iteration, 0);

   return m->now;
}

void model_status_snapshot(const rt_model_t *m, uint64_t *now_fs,
                           unsigned *delta)
{
   *now_fs = relaxed_load(&m->now);
   const int iter = relaxed_load(&m->iteration);
   *delta = iter > 0 ? (unsigned)iter : 0;
}

const char *model_status_reason(const rt_model_t *m, uint64_t stop_time,
                                int exit_status, bool interrupted)
{
   if (interrupted)
      return "interrupted";
   else if (exit_status != 0)
      return "fatal";
   else if (m->finished)
      return "finish";
   else if (stop_time != TIME_HIGH && !m->force_stop
            && heap_size(m->eventq_heap) > 0
            && heap_min_key(m->eventq_heap) > stop_time)
      return "stop_time";
   else
      return "normal";
}

int64_t model_next_time(rt_model_t *m)
{
   if (heap_size(m->eventq_heap) == 0)
      return TIME_HIGH;
   else
      return heap_min_key(m->eventq_heap);
}

void model_finish(rt_model_t *m)
{
   // Called by $finish and $stop
   m->finished = true;
}

void model_stop(rt_model_t *m)
{
   relaxed_store(&m->force_stop, true);
}

void model_set_phase_cb(rt_model_t *m, model_phase_t phase, rt_event_fn_t fn,
                        void *user)
{
   // Add to end of list so callbacks are called in registration order
   rt_callback_t **p = &(m->phase_cbs[phase]);
   for (; *p; p = &(*p)->next);

   rt_callback_t *cb = m->free_phase_cbs;
   if (cb != NULL)
      m->free_phase_cbs = cb->next;
   else
      cb = xcalloc(sizeof(rt_callback_t));

   cb->next = NULL;
   cb->fn   = fn;
   cb->user = user;

   *p = cb;
}

void model_set_timeout_cb(rt_model_t *m, uint64_t when, rt_event_fn_t fn,
                          void *user)
{
   rt_callback_t *cb = xcalloc(sizeof(rt_callback_t));
   cb->next = NULL;
   cb->fn   = fn;
   cb->user = user;

   assert(when > m->now);   // TODO: delta timeouts?

   void *e = tag_pointer(cb, EVENT_TIMEOUT);
   heap_insert(m->eventq_heap, when, e);
}

rt_sampler_t *model_add_sampler(rt_model_t *m, rt_event_fn_t fn, void *user)
{
   rt_sampler_t *s = xcalloc(sizeof(rt_sampler_t));
   s->fn   = fn;
   s->user = user;

   // Append so samplers are called in the order they were added
   rt_sampler_t **p = &(m->samplers);
   while (*p != NULL)
      p = &((*p)->next);
   *p = s;

   m->nsamplers++;
   return s;
}

void model_remove_sampler(rt_model_t *m, rt_sampler_t *s)
{
   // May be called from a sampler
   s->removed = true;

   if (m->sampler_depth > 0)
      return;

   for (rt_sampler_t **p = &(m->samplers); *p != NULL; p = &((*p)->next)) {
      if (*p == s) {
         *p = s->next;
         m->nsamplers--;
         free(s);
         return;
      }
   }

   should_not_reach_here();
}

rt_watch_t *watch_new(rt_model_t *m, sig_event_fn_t fn, void *user,
                      watch_kind_t kind, unsigned slots)
{
   rt_watch_t *w = xcalloc_flex(sizeof(rt_watch_t), slots,
                                sizeof(rt_signal_t *));
   w->fn        = fn;
   w->chain_all = m->watches;
   w->prev_all  = &(m->watches);
   w->user_data = user;
   w->num_slots = slots;

   w->wakeable.kind      = W_WATCH;
   w->wakeable.postponed = (kind == WATCH_POSTPONED);
   w->wakeable.pending   = false;
   w->wakeable.delayed   = false;

   if (m->watches != NULL)
      m->watches->prev_all = &(w->chain_all);
   m->watches = w;

   return w;
}

void watch_track_range(rt_watch_t *w)
{
   w->track_range = true;
   w->range_lo    = UINT32_MAX;
   w->range_hi    = 0;
}

void watch_take_range(rt_watch_t *w, uint32_t *lo, uint32_t *hi)
{
   assert(w->track_range);

   if (w->range_lo >= w->range_hi) {
      // No event recorded: the callback was run directly
      *lo = 0;
      *hi = UINT32_MAX;
   }
   else {
      *lo = w->range_lo;
      *hi = w->range_hi;
   }

   w->range_lo = UINT32_MAX;
   w->range_hi = 0;
}

void watch_free(rt_model_t *m, rt_watch_t *w)
{
   assert(!w->wakeable.zombie);

   for (int i = 0; i < w->next_slot; i++) {
      rt_nexus_t *n = &(w->signals[i]->nexus);
      for (int j = 0; j < w->signals[i]->n_nexus; j++, n = n->chain)
         clear_event(m, &(n->pending), &(w->wakeable));
   }

   // Unlink in constant time: designs with many islands free a watch
   // for each signal that becomes a direct wire
   assert(*(w->prev_all) == w);
   *(w->prev_all) = w->chain_all;
   if (w->chain_all != NULL)
      w->chain_all->prev_all = w->prev_all;

   if (w->wakeable.pending)
      w->wakeable.zombie = true;   // Will be freed in callback
   else {
      if (w->owns_user)
         free(w->user_data);
      free(w);
   }
}

bool rt_model_sig_only_sv_inline_watchers(const rt_signal_t *s)
{
   if (s == NULL || s->n_nexus != 1)
      return false;
   const rt_nexus_t *n = &(s->nexus);
   if (n->n_sources != 0 || n->outputs != NULL
       || (n->flags & (NET_F_FORCED | NET_F_EFFECTIVE | NET_F_INOUT
                       | NET_F_CACHE_EVENT)))
      return false;
   if (n->pending == NULL)
      return true;
   if (pointer_tag(n->pending) == 1) {
      const rt_wakeable_t *obj = untag_pointer(n->pending, rt_wakeable_t);
      if (obj->kind != W_WATCH)
         return false;
      const rt_watch_t *w = container_of(obj, rt_watch_t, wakeable);
      return w->inline_svcore_input || w->inline_svsim_input;
   }
   const rt_pending_t *p = untag_pointer(n->pending, rt_pending_t);
   for (int i = 0; i < p->count; i++) {
      if (p->wake[i] == NULL)
         continue;
      const rt_wakeable_t *obj = untag_pointer(p->wake[i], rt_wakeable_t);
      if (obj->kind != W_WATCH)
         return false;
      const rt_watch_t *w = container_of(obj, rt_watch_t, wakeable);
      if (!w->inline_svcore_input && !w->inline_svsim_input)
         return false;
   }
   return true;
}

static bool vhdl_bridge_mute_allowed(const uint8_t *f,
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

static bool vhdl_bridge_check_wakeable(const rt_wakeable_t *obj,
                                       const uint8_t *src_mute,
                                       const uint8_t *const *dst_mutes,
                                       unsigned n_dsts,
                                       uint32_t *n_inline)
{
   if (obj->zombie)
      return true;
   if (obj->kind == W_WATCH) {
      const rt_watch_t *w = container_of(obj, rt_watch_t, wakeable);
      if (w->inline_svcore_input) {
         (*n_inline)++;
         return true;
      }
      return rt_vhdl_island_watch_owned_by_mutes(w, src_mute, dst_mutes,
                                                 n_dsts);
   }
   if (obj->kind == W_PROC) {
      const rt_proc_t *p = container_of(obj, rt_proc_t, wakeable);
      return vhdl_bridge_mute_allowed(p->vhdl_core_mute, src_mute, dst_mutes,
                                      n_dsts);
   }
   return false;
}

bool rt_model_sig_vhdl_bridge_safe(const rt_signal_t *s,
                                   const uint8_t *src_mute,
                                   const uint8_t *const *dst_mutes,
                                   unsigned n_dsts,
                                   uint32_t expected_inline_inputs)
{
   if (s == NULL || s->n_nexus != 1)
      return false;
   // Note: SIG_F_OBSERVED is set on SIG_F_ISLAND signals whenever an
   // inline_svcore_input watch attaches; we verify every real source, output,
   // and pending watcher below instead of rejecting SIG_F_OBSERVED blindly.
   const uint32_t bad = SIG_F_WDIRECT | SIG_F_VPI_HELD | SIG_F_VPI_PUT
      | SIG_F_POLL_WATCHED | SIG_F_NB_DEFERQ
      | SIG_F_CORE_BRIDGE | SIG_F_PACKED_DRIVEN | SIG_F_CACHE_EVENT
      | SIG_F_EXT_NONCORE | SIG_F_SVSIM;
   if (s->shared.flags & bad)
      return false;
   const rt_nexus_t *n = &(s->nexus);
   if (s->resolution != NULL && (n->flags & NET_F_R_IDENT) == 0)
      return false;
   if (n->outputs != NULL
       || (n->flags & (NET_F_FORCED | NET_F_EFFECTIVE | NET_F_INOUT
                       | NET_F_CACHE_EVENT)))
      return false;
   if (src_mute == NULL) {
      if (n->n_sources != 0)
         return false;
   }
   else {
      const rt_source_t *src = &(n->sources);
      for (unsigned i = 0; i < n->n_sources; i++, src = src->chain_input) {
         if (src == NULL || src->tag != SOURCE_DRIVER
             || src->u.driver.proc == NULL
             || src->u.driver.proc->vhdl_core_mute != src_mute)
            return false;
      }
   }
   uint32_t n_inline = 0;
   if (n->pending != NULL) {
      if (pointer_tag(n->pending) == 1) {
         const rt_wakeable_t *obj = untag_pointer(n->pending, rt_wakeable_t);
         if (!vhdl_bridge_check_wakeable(obj, src_mute, dst_mutes, n_dsts,
                                         &n_inline))
            return false;
      }
      else {
         const rt_pending_t *p = untag_pointer(n->pending, rt_pending_t);
         for (int i = 0; i < p->count; i++) {
            if (p->wake[i] == NULL)
               continue;
            const rt_wakeable_t *obj = untag_pointer(p->wake[i], rt_wakeable_t);
            if (!vhdl_bridge_check_wakeable(obj, src_mute, dst_mutes, n_dsts,
                                            &n_inline))
               return false;
         }
      }
   }
   return n_inline == expected_inline_inputs;
}

static bool vhdl_bridge_check_pending_all(const rt_nexus_t *n,
                                          const uint8_t *src_mute,
                                          const uint8_t *const *dst_mutes,
                                          unsigned n_dsts,
                                          uint32_t *n_inline)
{
   if (n->pending == NULL)
      return true;
   if (pointer_tag(n->pending) == 1) {
      const rt_wakeable_t *obj = untag_pointer(n->pending, rt_wakeable_t);
      return vhdl_bridge_check_wakeable(obj, src_mute, dst_mutes, n_dsts,
                                        n_inline);
   }
   const rt_pending_t *p = untag_pointer(n->pending, rt_pending_t);
   for (int i = 0; i < p->count; i++) {
      if (p->wake[i] == NULL)
         continue;
      const rt_wakeable_t *obj = untag_pointer(p->wake[i], rt_wakeable_t);
      if (!vhdl_bridge_check_wakeable(obj, src_mute, dst_mutes, n_dsts,
                                      n_inline))
         return false;
   }
   return true;
}

static bool vhdl_bridge_sig_flags_ok(const rt_signal_t *s)
{
   if (s == NULL || s->n_nexus != 1)
      return false;
   const uint32_t bad = SIG_F_WDIRECT | SIG_F_VPI_HELD | SIG_F_VPI_PUT
      | SIG_F_POLL_WATCHED | SIG_F_NB_DEFERQ
      | SIG_F_CORE_BRIDGE | SIG_F_PACKED_DRIVEN | SIG_F_CACHE_EVENT
      | SIG_F_EXT_NONCORE | SIG_F_SVSIM;
   if (s->shared.flags & bad)
      return false;
   const rt_nexus_t *n = &(s->nexus);
   if (s->resolution != NULL && (n->flags & NET_F_R_IDENT) == 0)
      return false;
   if (n->flags & (NET_F_FORCED | NET_F_EFFECTIVE | NET_F_INOUT
                   | NET_F_CACHE_EVENT))
      return false;
   return true;
}

rt_signal_t *rt_model_sig_port_next_out(const rt_signal_t *s)
{
   if (!vhdl_bridge_sig_flags_ok(s))
      return NULL;
   const rt_nexus_t *n = &(s->nexus);
   const rt_source_t *o = n->outputs;
   if (o == NULL || o->chain_output != NULL || o->tag != SOURCE_PORT
       || o->disconnected || o->u.port.output == NULL)
      return NULL;
   rt_nexus_t *dn = o->u.port.output;
   rt_signal_t *ds = dn->signal;
   if (ds == NULL || ds == s || !vhdl_bridge_sig_flags_ok(ds))
      return NULL;
   if (dn->width != n->width || dn->size != n->size
       || ds->shared.size != s->shared.size)
      return NULL;
   if (dn->n_sources != 1 || dn->sources.tag != SOURCE_PORT
       || dn->sources.disconnected || dn->sources.u.port.input != n)
      return NULL;
   return ds;
}

bool rt_model_sig_vhdl_port_bridge_safe(rt_signal_t *const *chain,
                                        unsigned n_chain,
                                        const uint8_t *src_mute,
                                        const uint8_t *const *dst_mutes,
                                        unsigned n_dsts,
                                        uint32_t expected_inline_inputs)
{
   if (n_chain == 0)
      return false;
   if (n_chain == 1)
      return rt_model_sig_vhdl_bridge_safe(chain[0], src_mute, dst_mutes,
                                           n_dsts, expected_inline_inputs);
   for (unsigned i = 0; i < n_chain; i++) {
      if (!vhdl_bridge_sig_flags_ok(chain[i]))
         return false;
      const rt_nexus_t *n = &(chain[i]->nexus);
      if (i == 0) {
         if (src_mute == NULL) {
            if (n->n_sources != 0)
               return false;
         }
         else {
            const rt_source_t *src = &(n->sources);
            for (unsigned s = 0; s < n->n_sources; s++, src = src->chain_input) {
               if (src == NULL || src->tag != SOURCE_DRIVER
                   || src->u.driver.proc == NULL
                   || src->u.driver.proc->vhdl_core_mute != src_mute)
                  return false;
            }
         }
      }
      else {
         const rt_nexus_t *pn = &(chain[i - 1]->nexus);
         if (n->n_sources != 1 || n->sources.tag != SOURCE_PORT
             || n->sources.disconnected || n->sources.u.port.input != pn)
            return false;
      }
      if (i + 1u < n_chain) {
         const rt_source_t *o = n->outputs;
         const rt_nexus_t *dn = &(chain[i + 1]->nexus);
         if (o == NULL || o->chain_output != NULL || o->tag != SOURCE_PORT
             || o->disconnected || o->u.port.output != dn)
            return false;
         uint32_t ni = 0;
         if (!vhdl_bridge_check_pending_all(n, src_mute, dst_mutes, n_dsts, &ni)
             || ni != 0)
            return false;
      }
      else {
         if (n->outputs != NULL)
            return false;
         uint32_t n_inline = 0;
         if (!vhdl_bridge_check_pending_all(n, src_mute, dst_mutes, n_dsts,
                                            &n_inline)
             || n_inline != expected_inline_inputs)
            return false;
      }
   }
   return true;
}

bool rt_model_sig_has_svsim_watch(const rt_signal_t *s)
{
   if (s == NULL || s->n_nexus != 1)
      return false;
   const rt_nexus_t *n = &(s->nexus);
   if (n->pending == NULL)
      return false;
   if (pointer_tag(n->pending) == 1) {
      const rt_wakeable_t *obj = untag_pointer(n->pending, rt_wakeable_t);
      if (obj->kind != W_WATCH)
         return false;
      return container_of(obj, rt_watch_t, wakeable)->inline_svsim_input;
   }
   const rt_pending_t *p = untag_pointer(n->pending, rt_pending_t);
   for (int i = 0; i < p->count; i++) {
      if (p->wake[i] == NULL)
         continue;
      const rt_wakeable_t *obj = untag_pointer(p->wake[i], rt_wakeable_t);
      if (obj->kind == W_WATCH
          && container_of(obj, rt_watch_t, wakeable)->inline_svsim_input)
         return true;
   }
   return false;
}

void model_set_event_cb(rt_model_t *m, rt_signal_t *s, int offset,
                        int count, rt_watch_t *w)
{
   assert(!w->wakeable.zombie);
   assert(w->next_slot < w->num_slots);
   assert(offset >= 0);
   assert(count >= 0);
   assert(offset + count <= signal_width(s));

   w->signals[w->next_slot++] = s;

   s->shared.flags &= ~SIG_F_FAST_DIRECT;

   if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);

   if (unlikely(s->shared.flags & SIG_F_ISLAND) && !rt_island_is_input_watch(w))
      rt_island_on_watch_observer_attached(m, s, w);
   if (unlikely(s->shared.flags & SIG_F_VHDL_CORE)
       && !rt_island_is_input_watch(w)
       && !w->inline_svcore_input
       && !wave_watch_is_dumper(w))
      rt_svcore_vhdl_on_observer_attached_from(m, s,
                                               rt_island_watch_owner_mute(w));

   if (unlikely(s->shared.flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      sched_event(m, &(n->pending), &(w->wakeable));
   }
}

static void handle_interrupt_cb(jit_t *j, void *ctx)
{
   rt_proc_t *proc = get_active_proc();

   if (proc != NULL)
      jit_msg(NULL, DIAG_FATAL, "interrupted in process %s", istr(proc->name));
   else {
      diag_t *d = diag_new(DIAG_FATAL, NULL);
      diag_printf(d, "interrupted");
      diag_emit(d);
   }
}

void model_interrupt(rt_model_t *m)
{
   model_stop(m);
   jit_interrupt(m->jit, handle_interrupt_cb, m);
}

int model_exit_status(rt_model_t *m)
{
   int status;
   if (jit_exit_status(m->jit, &status))
      return status;
   else if (m->stop_delta > 0 && m->iteration == m->stop_delta)
      return EXIT_FAILURE;
   else
      return get_vhdl_assert_exit_status();
}

static bool nexus_active(rt_model_t *m, rt_nexus_t *nexus)
{
   if (nexus->n_sources > 0) {
      for (rt_source_t *s = &(nexus->sources); s; s = s->chain_input) {
         if (s->tag == SOURCE_PORT) {
            RT_LOCK(s->u.port.input->signal->lock);
            if (nexus_active(m, s->u.port.input))
               return true;
         }
         else if ((s->tag == SOURCE_DRIVER
                   && s->u.driver.waveforms.when == m->now)
                  || (is_pseudo_source(s->tag)
                      && s->u.pseudo.waveforms.when == m->now)) {
            if (nexus->active_delta == m->iteration)
               return true;
            else if (nexus->active_delta == m->iteration + 1 && s->was_active)
               return true;
         }
      }
   }

   return false;
}

static uint64_t nexus_last_active(rt_model_t *m, rt_nexus_t *nexus)
{
   int64_t last = TIME_HIGH;

   if (nexus->n_sources > 0) {
      for (rt_source_t *s = &(nexus->sources); s; s = s->chain_input) {
          if (s->tag == SOURCE_PORT) {
             RT_LOCK(s->u.port.input->signal->lock);
             last = MIN(last, nexus_last_active(m, s->u.port.input));
         }
         else if (s->tag == SOURCE_DRIVER
                  && s->u.driver.waveforms.when <= m->now)
            last = MIN(last, m->now - s->u.driver.waveforms.when);
         else if (is_pseudo_source(s->tag)
                  && s->u.pseudo.waveforms.when <= m->now)
            last = MIN(last, m->now - s->u.pseudo.waveforms.when);
      }
   }

   return last;
}

bool signal_is_forced(rt_signal_t *s, int offset, size_t count)
{
   // True if any element in the range is held by a force

   RT_LOCK(s->lock);

   if (count == 0)
      return false;
   else if (s->shared.flags & SIG_F_PACKED)
      return !!(s->nexus.flags & NET_F_FORCED);   // Any bit

   for (rt_nexus_t *it = lookup_index(s, &offset); it != NULL && count > 0;
        it = it->chain) {
      if (offset >= it->width) {
         offset -= it->width;
         continue;
      }

      if (it->flags & NET_F_FORCED)
         return true;

      const size_t left = it->width - offset;
      count = count > left ? count - left : 0;
      offset = 0;
   }

   return false;
}

////////////////////////////////////////////////////////////////////////////////
// Connectivity queries for debuggers

static bool scope_is_verilog(const rt_scope_t *s)
{
   for (; s != NULL; s = s->parent) {
      if (s->kind == SCOPE_INSTANCE) {
         tree_t hier = tree_decl(s->where, 0);
         return tree_kind(hier) == T_HIER && tree_subkind(hier) == T_VERILOG;
      }
   }

   return false;
}

static bool scope_is_component(const rt_scope_t *s)
{
   if (s->kind != SCOPE_INSTANCE)
      return false;

   tree_t hier = tree_decl(s->where, 0);
   return tree_kind(hier) == T_HIER && tree_subkind(hier) == T_COMPONENT;
}

static bool scope_has_wrapper_child(const rt_scope_t *s)
{
   // The scope which a user sees as the one containing the contents of
   // its only child
   return scope_is_component(s)
      || (s->kind == SCOPE_INSTANCE && find_vhdl_shim_entity(s->where) != NULL);
}

static const char *scope_local_name(const rt_scope_t *s, char *buf, size_t max)
{
   // The last component of the name a user sees for this scope
   const char *full = istr(s->kind == SCOPE_INSTANCE
                           ? tree_ident(s->where) : s->name);
   const char *dot = strrchr(full, '.');
   if (s->kind != SCOPE_INSTANCE && dot != NULL && strchr(dot, '(') == NULL)
      full = dot + 1;

   checked_sprintf(buf, max, "%s", full);
   return buf;
}

static void append_component(text_buf_t *tb, const char *name, bool verilog)
{
   if (tb_len(tb) > 0)
      tb_append(tb, ' ');

   if (verilog)
      tb_cat(tb, name);
   else {
      for (const char *p = name; *p; p++)
         tb_append(tb, (*p >= 'A' && *p <= 'Z') ? *p + ('a' - 'A') : *p);
   }
}

void model_scope_path(rt_scope_t *s, text_buf_t *tb)
{
   // The path of a scope with the names separated by spaces, as in the
   // scope names of the CXXRTL protocol; Verilog names keep their case and
   // VHDL names are lower case.  The implicit block of a component
   // instantiation and the entity inside the shim for a Verilog parent have
   // no name.

   if (s->kind == SCOPE_ROOT)
      return;

   model_scope_path(s->parent, tb);

   if (scope_is_wrapper(s))
      return;

   char buf[256];
   append_component(tb, scope_local_name(s, buf, sizeof(buf)),
                    scope_is_verilog(s));
}

void model_item_path(rt_scope_t *scope, ident_t name, text_buf_t *tb)
{
   model_scope_path(scope, tb);
   append_component(tb, istr(name), scope_is_verilog(scope));
}

static bool path_match(const char *want, const char *have, bool verilog)
{
   return verilog ? strcmp(want, have) == 0 : strcasecmp(want, have) == 0;
}

static vlog_node_t port_map_for(const rt_scope_t *scope, ident_t name)
{
   // The connection of a port of a Verilog instance to the signal in the
   // scope above

   if (scope->kind != SCOPE_INSTANCE || !scope_is_verilog(scope))
      return NULL;

   const int ndecls = tree_decls(scope->where);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(scope->where, i);
      if (tree_kind(d) != T_VERILOG)
         continue;

      vlog_node_t v = tree_vlog(d);
      if (vlog_kind(v) == V_PORT_MAP && vlog_ident(v) == name)
         return v;
   }

   return NULL;
}

static bool find_in_scope(rt_scope_t *scope, ident_t name, rt_found_t *out)
{
   for (int i = 0; i < scope->signals.count; i++) {
      rt_signal_t *s = scope->signals.items[i];
      if (tree_ident(s->where) == name) {
         *out = (rt_found_t){ .signal = s, .scope = scope, .name = name };
         return true;
      }
   }

   for (int i = 0; i < scope->aliases.count; i++) {
      rt_alias_t *a = scope->aliases.items[i];
      if (tree_ident(a->where) == name) {
         // A port that was merged with the signal it is connected to
         *out = (rt_found_t){
            .signal = a->signal,
            .offset = a->offset,
            .scope  = scope,
            .name   = name,
            .hop    = true,
         };
         return true;
      }
   }

   vlog_node_t map = port_map_for(scope, name);
   if (map != NULL && vlog_kind(vlog_value(map)) == V_REF) {
      // A port that shares the storage of the net or variable it is
      // connected to
      rt_found_t up;
      if (!find_in_scope(scope->parent, vlog_ident(vlog_value(map)), &up))
         return false;

      *out = (rt_found_t){
         .signal = up.signal,
         .offset = up.offset,
         .scope  = scope,
         .name   = name,
         .hop    = vlog_subkind(vlog_ref(map)) == V_PORT_INPUT,
         .up_scope = up.scope,
         .up_name  = up.name,
      };
      return true;
   }

   return false;
}

static bool lookup_in(rt_scope_t *scope, char *const *names, int n,
                      rt_found_t *out)
{
   char buf[256];

   if (n == 1) {
      // Names are interned in the case they were declared in
      const bool verilog = scope_is_verilog(scope);
      for (int i = 0; i < scope->signals.count; i++) {
         rt_signal_t *s = scope->signals.items[i];
         if (path_match(names[0], istr(tree_ident(s->where)), verilog))
            return find_in_scope(scope, tree_ident(s->where), out);
      }

      for (int i = 0; i < scope->aliases.count; i++) {
         rt_alias_t *a = scope->aliases.items[i];
         if (path_match(names[0], istr(tree_ident(a->where)), verilog))
            return find_in_scope(scope, tree_ident(a->where), out);
      }

      if (verilog) {
         const int ndecls = tree_decls(scope->where);
         for (int i = 0; i < ndecls; i++) {
            tree_t d = tree_decl(scope->where, i);
            if (tree_kind(d) != T_VERILOG)
               continue;

            vlog_node_t v = tree_vlog(d);
            if (vlog_kind(v) == V_PORT_MAP
                && path_match(names[0], istr(vlog_ident(v)), true)
                && find_in_scope(scope, vlog_ident(v), out))
               return true;
         }
      }
   }
   else {
      for (int i = 0; i < scope->children.count; i++) {
         rt_scope_t *c = scope->children.items[i];
         if (c->kind == SCOPE_PACKAGE)
            continue;

         const char *local = scope_local_name(c, buf, sizeof(buf));
         if (path_match(names[0], local, scope_is_verilog(c))
             && lookup_in(c, names + 1, n - 1, out))
            return true;
      }
   }

   if (scope_has_wrapper_child(scope)) {
      // The block inside a component instance or the entity inside the
      // shim of a Verilog parent has no name of its own
      for (int i = 0; i < scope->children.count; i++) {
         if (lookup_in(scope->children.items[i], names, n, out))
            return true;
      }
   }

   return false;
}

bool model_lookup_signal(rt_model_t *m, const char *path, rt_found_t *out)
{
   // Find a signal from the names of its scopes separated by spaces (see
   // model_scope_path).  A port that was merged with the signal it is
   // connected to is found too, with the signal it was merged with.

   char *copy LOCAL = xstrdup(path);
   char *names[64], *saveptr = NULL;
   int n = 0;
   for (char *t = strtok_r(copy, " ", &saveptr); t != NULL && n < 64;
        t = strtok_r(NULL, " ", &saveptr))
      names[n++] = t;

   if (n == 0)
      return false;

   return lookup_in(root_scope(m), names, n, out);
}

const char *model_proc_kind(const rt_proc_t *p)
{
   switch (tree_kind(p->where)) {
   case T_PROCESS:
      return "process";
   case T_IMPLICIT_SIGNAL:
      return "implicit";
   case T_INERTIAL:
      return "inertial";
   case T_PARAM:
      return "conversion";
   case T_VERILOG:
      switch (vlog_kind(tree_vlog(p->where))) {
      case V_ASSIGN:    return "assign";
      case V_PORT_MAP:  return "port_map";
      case V_GATE_INST: return "gate";
      case V_NET_DECL:  return "net_init";
      case V_UDP_TABLE: return "udp";
      case V_INITIAL:   return "initial";
      case V_FINAL:     return "final";
      case V_VAR_DECL:  return "var_init";
      case V_ALWAYS:
         switch (vlog_subkind(tree_vlog(p->where))) {
         case V_ALWAYS_COMB_DONE:  return "always_comb";
         case V_ALWAYS_LATCH_DONE: return "always_latch";
         case V_ALWAYS_FF:         return "always_ff";
         default:                  return "always";
         }
      default:
         return "process";
      }
   default:
      return "process";
   }
}

typedef A(rt_conn_t) conn_list_t;

typedef struct {
   ident_t name;
   bool    found;
} vlog_write_t;

static void vlog_target_writes(vlog_node_t t, vlog_write_t *w)
{
   switch (vlog_kind(t)) {
   case V_REF:
      w->found |= (vlog_ident(t) == w->name);
      break;
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      vlog_target_writes(vlog_value(t), w);
      break;
   case V_CONCAT:
      for (int i = 0; i < vlog_params(t); i++)
         vlog_target_writes(vlog_param(t, i), w);
      break;
   default:
      break;
   }
}

static void vlog_assign_writes(vlog_node_t v, void *ctx)
{
   vlog_target_writes(vlog_target(v), ctx);
}

static bool proc_assigns_to(const rt_proc_t *p, ident_t name)
{
   // Variables are written directly by procedural assignments, they have
   // no driver in the model, so look at the code of the process

   if (tree_kind(p->where) != T_VERILOG)
      return false;

   vlog_node_t v = tree_vlog(p->where);
   switch (vlog_kind(v)) {
   case V_ALWAYS:
   case V_INITIAL:
   case V_FINAL:
      break;
   default:
      return false;
   }

   vlog_write_t w = { .name = name };
   vlog_visit_only(v, vlog_assign_writes, &w, V_BASSIGN);
   vlog_visit_only(v, vlog_assign_writes, &w, V_NBASSIGN);
   return w.found;
}

static bool scope_below(const rt_scope_t *s, const rt_scope_t *above)
{
   for (; s != NULL; s = s->parent) {
      if (s == above)
         return true;
   }

   return false;
}

static void conn_add(conn_list_t *list, const rt_conn_t *c)
{
   // Join the pieces of a driver that spans several nexuses
   for (int i = 0; i < list->count; i++) {
      rt_conn_t *o = &(list->items[i]);
      if (o->kind == c->kind && o->proc == c->proc
          && o->other_scope == c->other_scope && o->other_name == c->other_name
          && o->first + o->count == c->first
          && (c->other_scope == NULL
              || o->other_first + o->count == c->other_first)) {
         o->count += c->count;
         return;
      }
   }

   APUSH(*list, *c);
}

void model_nexus_drivers(rt_signal_t *s, uint32_t offset, uint32_t count,
                         rt_conn_fn_t fn, void *ctx)
{
   // Pure read of the sources of the nexuses that overlap a range of
   // elements of the signal, without splitting any nexus

   RT_LOCK(s->lock);

   const uint32_t total = signal_width(s);
   if (offset >= total)
      return;
   else if (count == 0 || count > total - offset)
      count = total - offset;

   conn_list_t list = AINIT;

   uint32_t start = 0;
   rt_nexus_t *n = &(s->nexus);
   for (unsigned j = 0; j < s->n_nexus; j++, n = n->chain) {
      const uint32_t end = start + n->width;
      if (end > offset && start < offset + count && n->n_sources > 0) {
         const uint32_t lo = MAX(start, offset);
         const uint32_t hi = MIN(end, offset + count);

         for (rt_source_t *src = &(n->sources); src; src = src->chain_input) {
            rt_conn_t c = { .first = lo, .count = hi - lo };
            switch (src->tag) {
            case SOURCE_DRIVER:
               c.kind = RT_CONN_DRIVER;
               c.proc = src->u.driver.proc;
               c.scope = c.proc != NULL ? c.proc->scope : NULL;
               break;
            case SOURCE_PORT:
               {
                  rt_nexus_t *in = src->u.port.input;
                  if (in == NULL)
                     continue;
                  c.kind = RT_CONN_PORT;
                  c.other_scope = in->signal->parent;
                  c.other_name = tree_ident(in->signal->where);
                  c.other_first = in->offset / in->size + (lo - start);
                  c.other_width = signal_width(in->signal);

                  // The connection belongs to the instance that is lower in
                  // the hierarchy
                  if (scope_below(c.other_scope, s->parent)) {
                     c.scope = c.other_scope;
                     c.from_child = true;
                  }
                  else
                     c.scope = s->parent;
               }
               break;
            case SOURCE_FORCING:
               c.kind = RT_CONN_FORCE;
               c.scope = s->parent;
               break;
            case SOURCE_DEPOSIT:
               c.kind = RT_CONN_DEPOSIT;
               c.scope = s->parent;
               break;
            default:
               continue;
            }

            conn_add(&list, &c);
         }
      }

      start = end;
   }

   for (int i = 0; i < list.count; i++)
      (*fn)(&(list.items[i]), ctx);

   ACLEAR(list);
}

typedef struct {
   rt_conn_fn_t fn;
   void        *ctx;
   uint32_t     base;
   bool         have_driver;
} conn_relay_t;

static rt_scope_t *lookup_scope_in(rt_scope_t *scope, char *const *names,
                                   int n)
{
   char buf[256];

   if (n == 0)
      return scope;

   for (int i = 0; i < scope->children.count; i++) {
      rt_scope_t *c = scope->children.items[i];
      if (c->kind == SCOPE_PACKAGE)
         continue;

      const char *local = scope_local_name(c, buf, sizeof(buf));
      if (path_match(names[0], local, scope_is_verilog(c))) {
         rt_scope_t *r = lookup_scope_in(c, names + 1, n - 1);
         if (r != NULL)
            return r;
      }
   }

   if (scope_has_wrapper_child(scope)) {
      for (int i = 0; i < scope->children.count; i++) {
         rt_scope_t *r = lookup_scope_in(scope->children.items[i], names, n);
         if (r != NULL)
            return r;
      }
   }

   return NULL;
}

static rt_proc_t *scope_find_proc(rt_scope_t *scope, const char *name)
{
   for (int i = 0; i < scope->procs.count; i++) {
      rt_proc_t *p = scope->procs.items[i];
      const char *full = istr(p->name);
      const char *colon = strrchr(full, ':');
      if (path_match(name, colon != NULL ? colon + 1 : full,
                     scope_is_verilog(scope)))
         return p;
   }

   if (scope_has_wrapper_child(scope)) {
      for (int i = 0; i < scope->children.count; i++) {
         rt_proc_t *p = scope_find_proc(scope->children.items[i], name);
         if (p != NULL)
            return p;
      }
   }

   return NULL;
}

rt_proc_t *model_lookup_proc(rt_model_t *m, const char *scope_path,
                             const char *name)
{
   char *copy LOCAL = xstrdup(scope_path);
   char *names[64], *saveptr = NULL;
   int n = 0;
   for (char *t = strtok_r(copy, " ", &saveptr); t != NULL && n < 64;
        t = strtok_r(NULL, " ", &saveptr))
      names[n++] = t;

   rt_scope_t *scope = lookup_scope_in(root_scope(m), names, n);
   return scope != NULL ? scope_find_proc(scope, name) : NULL;
}

static rt_proc_t *scope_find_proc_at(rt_scope_t *scope, const char *file,
                                     unsigned line)
{
   for (int i = 0; i < scope->procs.count; i++) {
      rt_proc_t *p = scope->procs.items[i];
      const loc_t *loc = tree_loc(p->where);
      if (loc == NULL || loc_invalid_p(loc) || loc->first_line != line)
         continue;

      // The conn layer has the file as it was analysed, so does the loc
      if (file == NULL || strcmp(loc_file_str(loc), file) == 0)
         return p;
   }

   if (scope_has_wrapper_child(scope)) {
      for (int i = 0; i < scope->children.count; i++) {
         rt_proc_t *p = scope_find_proc_at(scope->children.items[i], file, line);
         if (p != NULL)
            return p;
      }
   }

   return NULL;
}

rt_proc_t *model_lookup_proc_at(rt_model_t *m, const char *scope_path,
                                const char *file, unsigned line)
{
   // The process of a scope that starts at a line, for matching what the
   // static description of the design says with the model

   char *copy LOCAL = xstrdup(scope_path);
   char *names[64], *saveptr = NULL;
   int n = 0;
   for (char *t = strtok_r(copy, " ", &saveptr); t != NULL && n < 64;
        t = strtok_r(NULL, " ", &saveptr))
      names[n++] = t;

   rt_scope_t *scope = lookup_scope_in(root_scope(m), names, n);
   return scope != NULL ? scope_find_proc_at(scope, file, line) : NULL;
}

static bool wakeable_is_proc(const rt_wakeable_t *w, const rt_proc_t *p)
{
   // A signal assignment that nvc turns into a transfer waits on behalf of
   // the process that made it
   switch (w->kind) {
   case W_PROC:
      return w == &(p->wakeable);
   case W_TRANSFER:
      return container_of(w, const rt_transfer_t, wakeable)->proc == p;
   default:
      return false;
   }
}

static bool nexus_waited_on_by(const rt_nexus_t *n, const rt_proc_t *p)
{
   if (n->pending == NULL)
      return false;
   else if (pointer_tag(n->pending) == 1)
      return wakeable_is_proc(untag_pointer(n->pending, rt_wakeable_t), p);

   const rt_pending_t *l = untag_pointer(n->pending, rt_pending_t);
   for (int i = 0; i < l->count; i++) {
      if (l->wake[i] != NULL
          && wakeable_is_proc(untag_pointer(l->wake[i], rt_wakeable_t), p))
         return true;
   }

   return false;
}

static bool nexus_driven_by(const rt_nexus_t *n, const rt_proc_t *p)
{
   if (n->n_sources == 0)
      return false;

   for (const rt_source_t *src = &(n->sources); src; src = src->chain_input) {
      if (src->tag == SOURCE_DRIVER && src->u.driver.proc == p)
         return true;
   }

   return false;
}

static void procsig_scan(rt_scope_t *scope, rt_proc_t *p, rt_procsig_fn_t fn,
                         void *ctx)
{
   for (int i = 0; i < scope->signals.count; i++) {
      rt_signal_t *s = scope->signals.items[i];

      // Runs of elements, as reads and as writes
      uint32_t run[2] = { 0, 0 }, len[2] = { 0, 0 }, start = 0;
      const rt_nexus_t *n = &(s->nexus);
      for (unsigned j = 0; j < s->n_nexus; j++, n = n->chain) {
         const bool hit[2] = { nexus_waited_on_by(n, p), nexus_driven_by(n, p) };
         for (int k = 0; k < 2; k++) {
            if (hit[k]) {
               if (len[k] == 0)
                  run[k] = start;
               len[k] += n->width;
            }
            else if (len[k] > 0) {
               (*fn)(s, run[k], len[k], k == 1, ctx);
               len[k] = 0;
            }
         }

         start += n->width;
      }

      for (int k = 0; k < 2; k++) {
         if (len[k] > 0)
            (*fn)(s, run[k], len[k], k == 1, ctx);
      }
   }

   for (int i = 0; i < scope->children.count; i++)
      procsig_scan(scope->children.items[i], p, fn, ctx);
}

void model_process_signals(rt_model_t *m, rt_proc_t *p, rt_procsig_fn_t fn,
                           void *ctx)
{
   // The signals a process drives are known from its drivers.  What it
   // waits for is what it is registered with at the moment, which is its
   // sensitivity while it is suspended in a wait.

   procsig_scan(root_scope(m), p, fn, ctx);
}

static void conn_relay(const rt_conn_t *c, void *arg)
{
   conn_relay_t *r = arg;
   rt_conn_t shifted = *c;
   shifted.first -= r->base;
   r->have_driver |= (c->kind == RT_CONN_DRIVER);
   (*r->fn)(&shifted, r->ctx);
}

void model_item_drivers(const rt_found_t *f, uint32_t first, uint32_t count,
                        rt_conn_fn_t fn, void *ctx)
{
   // The drivers of a signal, a port or a range of it.  Beside the sources
   // of the model this restores what the model has lost or never had:
   // ports that were merged with the signal they are connected to, and the
   // processes which assign to a Verilog variable (it has no driver).

   const uint32_t width = signal_width(f->signal);
   if (f->offset + first >= width)
      return;

   const uint32_t base = f->offset + first;
   const uint32_t n =
      count > 0 ? MIN(count, width - base) : width - base;

   if (f->hop) {
      rt_conn_t hop = {
         .kind        = RT_CONN_PORT,
         .other_scope = f->up_scope ?: f->signal->parent,
         .other_name  = f->up_name ?: tree_ident(f->signal->where),
         .other_first = base,
         .other_width = width,
         .scope       = f->scope,
         .first       = 0,
         .count       = n,
         .collapsed   = true,
      };
      (*fn)(&hop, ctx);
      return;
   }

   // Drivers that are in the model

   conn_relay_t r = { .fn = fn, .ctx = ctx, .base = base };
   model_nexus_drivers(f->signal, base, n, conn_relay, &r);

   rt_scope_t *scope = f->scope;
   if (!scope_is_verilog(scope) || scope->kind != SCOPE_INSTANCE)
      return;

   if (!r.have_driver) {
      for (int i = 0; i < scope->procs.count; i++) {
         rt_proc_t *p = scope->procs.items[i];
         if (proc_assigns_to(p, f->name)) {
            rt_conn_t c = {
               .kind   = RT_CONN_DRIVER,
               .proc   = p,
               .scope  = scope,
               .first  = 0,
               .count  = n,
               .approx = true,
            };
            (*fn)(&c, ctx);
         }
      }
   }

   // An output of an instance below that is connected to this signal
   for (int i = 0; i < scope->children.count; i++) {
      rt_scope_t *c = scope->children.items[i];
      const int ndecls = c->kind == SCOPE_INSTANCE && scope_is_verilog(c)
         ? tree_decls(c->where) : 0;
      for (int j = 0; j < ndecls; j++) {
         tree_t d = tree_decl(c->where, j);
         if (tree_kind(d) != T_VERILOG)
            continue;

         vlog_node_t map = tree_vlog(d);
         if (vlog_kind(map) != V_PORT_MAP
             || vlog_kind(vlog_value(map)) != V_REF
             || vlog_ident(vlog_value(map)) != f->name
             || vlog_subkind(vlog_ref(map)) == V_PORT_INPUT)
            continue;

         rt_conn_t hop = {
            .kind        = RT_CONN_PORT,
            .other_scope = c,
            .other_name  = vlog_ident(map),
            .other_first = 0,
            .other_width = width,
            .scope       = c,
            .first       = 0,
            .count       = n,
            .collapsed   = true,
            .from_child  = true,
         };
         (*fn)(&hop, ctx);
      }
   }
}

void get_forcing_value(rt_signal_t *s, uint8_t *value)
{
   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      rt_model_t *m = get_model();
      rt_packed_force_t *pf = m->packed_forces
         ? hash_get(m->packed_forces, s) : NULL;
      const uint32_t width = s->bit_width;
      const int nwords = (width + 63) / 64;
      const bool is4 = !!(s->shared.flags & SIG_F_PACKED4);
      const uint64_t *sa = (const uint64_t *)s->shared.data;
      const uint64_t *sb = is4 ? sa + nwords : NULL;
      for (uint32_t i = 0; i < width; i++) {
         const uint32_t bit = width - 1 - i;
         const int w = bit / 64, sh = bit % 64;
         const bool forced = pf != NULL && ((pf->mask[w] >> sh) & 1);
         const uint64_t a = forced
            ? ((pf->abits[w] >> sh) & 1) : ((sa[w] >> sh) & 1);
         const uint64_t b = forced
            ? (pf->bbits ? ((pf->bbits[w] >> sh) & 1) : 0)
            : (sb ? ((sb[w] >> sh) & 1) : 0);
         value[i] = (uint8_t)((b << 1) | a);
      }
      return;
   }

   uint8_t *p = value;
   rt_nexus_t *n = &(s->nexus);
   for (int i = 0; i < s->n_nexus; i++, n = n->chain) {
      assert(n->n_sources > 0);
      rt_source_t *s = NULL;
      for (s = &(n->sources); s; s = s->chain_input) {
         if (s->tag == SOURCE_FORCING)
            break;
      }
      assert(s != NULL);

      memcpy(p, value_ptr(n, &(s->u.pseudo.waveforms.value)),
             n->width * n->size);
      p += n->width * n->size;
   }
   assert(p == value + s->shared.size);
}

static void arm_trigger(rt_model_t *m, rt_trigger_t *t, rt_wakeable_t *obj)
{
   switch (t->kind) {
   case CMP_TRIGGER:
   case STD_RISING_TRIGGER:
   case STD_FALLING_TRIGGER:
      {
         assert(t->nargs >= 2);
         rt_signal_t *s = t->args[0].pointer;
         int32_t offset = t->args[1].integer;

         s->shared.flags &= ~SIG_F_FAST_DIRECT;
         if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
            rt_svcore_bridge_teardown(m, s);
         if (unlikely(s->shared.flags & SIG_F_ISLAND))
            rt_island_on_observer_attached(m, s);
         rt_nexus_t *n = split_nexus(m, s, offset, 1);
         sched_event(m, &(n->pending), obj);
      }
      break;
   case FUNC_TRIGGER:
      {
         if (t->nargs >= 3) {
            sig_shared_t *ss = t->args[1].pointer;
            int32_t offset = t->args[2].integer;

            ss->flags &= ~SIG_F_FAST_DIRECT;
            rt_signal_t *s = container_of(ss, rt_signal_t, shared);
            if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
               rt_svcore_bridge_teardown(m, s);
            if (unlikely(s->shared.flags & SIG_F_ISLAND))
               rt_island_on_observer_attached(m, s);

            rt_nexus_t *n = split_nexus(m, s, offset, 1);
            sched_event(m, &(n->pending), obj);
         }
      }
      break;
   case LEVEL_TRIGGER:
      {
         assert(t->nargs == 3);
         rt_signal_t *s = t->args[0].pointer;
         int32_t offset = t->args[1].integer;
         int32_t count = t->args[2].integer;

         s->shared.flags &= ~SIG_F_FAST_DIRECT;
         if (unlikely(s->shared.flags & SIG_F_CORE_BRIDGE))
            rt_svcore_bridge_teardown(m, s);
         if (unlikely(s->shared.flags & SIG_F_ISLAND))
            rt_island_on_observer_attached(m, s);
         if (unlikely(s->shared.flags & SIG_F_PACKED))
            count = count > 0 ? 1 : 0;

         rt_nexus_t *n = split_nexus(m, s, offset, count);
         for (; count > 0; n = n->chain) {
            sched_event(m, &(n->pending), obj);

            count -= n->width;
            assert(count >= 0);
         }
      }
      break;
   case OR_TRIGGER:
      {
         assert(t->nargs == 2);
         arm_trigger(m, t->args[0].pointer, obj);
         arm_trigger(m, t->args[1].pointer, obj);
      }
      break;
   }
}

static rt_trigger_t *new_trigger(rt_model_t *m, trigger_kind_t kind,
                                 uint64_t hash, jit_handle_t handle,
                                 unsigned nargs, const jit_scalar_t *args)
{
   if (m->triggertab == NULL) {
      m->triggertab_size = TRIGGER_TAB_MIN;
      m->triggertab = xcalloc_array(m->triggertab_size,
                                    sizeof(rt_trigger_t *));
   }
   else if (m->ntriggers > m->triggertab_size * 2) {
      // Triggers are never freed so keep the chains short
      const unsigned nsize = m->triggertab_size * 4;
      rt_trigger_t **ntab = xcalloc_array(nsize, sizeof(rt_trigger_t *));

      for (unsigned i = 0; i < m->triggertab_size; i++) {
         for (rt_trigger_t *t = m->triggertab[i], *next; t; t = next) {
            next = t->chain;
            rt_trigger_t **nb = &(ntab[t->hash & (nsize - 1)]);
            t->chain = *nb;
            *nb = t;
         }
      }

      free(m->triggertab);
      m->triggertab = ntab;
      m->triggertab_size = nsize;
   }

   rt_trigger_t **bucket = &(m->triggertab[hash & (m->triggertab_size - 1)]);

   for (rt_trigger_t *exist = *bucket; exist; exist = exist->chain) {
      bool hit = exist->handle == handle
         && exist->nargs == nargs
         && exist->kind == kind;

      for (int i = 0; hit && i < nargs; i++)
         hit &= (exist->args[i].integer == args[i].integer);

      if (hit)
         return exist;
   }

   const size_t argsz = nargs * sizeof(jit_scalar_t);

   rt_trigger_t *t = static_alloc(m, sizeof(rt_trigger_t) + argsz);
   memset(t, '\0', sizeof(rt_trigger_t));
   t->wakeable.kind = W_TRIGGER;
   t->handle = handle;
   t->nargs  = nargs;
   t->epoch  = UINT64_MAX;
   t->kind   = kind;
   bool level_only = (kind == LEVEL_TRIGGER);
   if (level_only) {
      m->has_level_trigger = true;
      const rt_signal_t *s = args[0].pointer;
      const uint32_t offset = args[1].integer;
      const int32_t count = args[2].integer;
      if ((s->shared.flags & SIG_F_PACKED)
          && (offset > 0 || count < (int32_t)s->bit_width))
         level_only = false;
   }
   else if (kind == OR_TRIGGER)
      level_only = ((rt_trigger_t *)args[0].pointer)->level_only
         && ((rt_trigger_t *)args[1].pointer)->level_only;
   t->level_only = level_only;
   t->chain  = *bucket;
   t->hash   = hash;
   memcpy(t->args, args, argsz);

   m->ntriggers++;

   arm_trigger(m, t, &(t->wakeable));

   return (*bucket = t);
}

void call_with_model(rt_model_t *m, void (*cb)(void *), void *arg)
{
   MODEL_ENTRY(m);
   (*cb)(arg);
}

bool scope_is_wrapper(const rt_scope_t *s)
{
   // Elaboration adds a scope at the boundary between Verilog and VHDL
   // that has no counterpart in the source: the block of the module bound
   // to a component and the block of an entity instantiated from Verilog.
   // The parent takes the name of the instance and the wrapper is not
   // shown in hierarchical names.

   const rt_scope_t *p = s->parent;
   if (p == NULL || p->kind != SCOPE_INSTANCE)
      return false;

   tree_t hier = tree_decl(p->where, 0);
   if (tree_kind(hier) != T_HIER)
      return false;
   else if (tree_subkind(hier) == T_COMPONENT)
      return true;

   return s->kind == SCOPE_INSTANCE && is_vhdl_shim_entity(p->where, s->where);
}

void get_instance_name(rt_scope_t *s, text_buf_t *tb)
{
   if (s->kind == SCOPE_ROOT)
      return;

   tree_t hier = tree_decl(s->where, 0);
   assert(tree_kind(hier) == T_HIER);

   switch (tree_subkind(hier)) {
   case T_ARCH:
      {
         tree_t unit = tree_ref(hier);

         get_instance_name(s->parent, tb);

         if (s->parent->kind != SCOPE_ROOT) {
            if (!scope_is_wrapper(s)) {
               tb_append(tb, ':');
               tb_istr(tb, tree_ident(s->where));
            }

            tb_append(tb, '@');
         }
         else
            tb_append(tb, ':');

         const char *arch = strchr(istr(tree_ident(unit)), '-') + 1;
         tb_printf(tb, "%s(%s)", istr(tree_ident2(unit)), arch);
      }
      break;

   case T_BLOCK:
   case T_FOR_GENERATE:
   case T_IF_GENERATE:
   case T_CASE_GENERATE:
      get_instance_name(s->parent, tb);
      tb_append(tb, ':');
      tb_printf(tb, "%s", istr(tree_ident(s->where)));
      break;

   case T_COMPONENT:
      get_instance_name(s->parent, tb);
      tb_printf(tb, ":%s", istr(tree_ident(s->where)));
      break;

   // TODO: Should Verilog hierarchy have the same format as VHDL ?
   case T_VERILOG:
      get_instance_name(s->parent, tb);
      if (!scope_is_wrapper(s))
         tb_printf(tb, ":%s", istr(tree_ident(s->where)));
      break;

   default:
      should_not_reach_here();
   }

   tb_downcase(tb);
}

void get_path_name(rt_scope_t *s, text_buf_t *tb)
{
   if (s->kind == SCOPE_ROOT)
      return;

   get_path_name(s->parent, tb);

   if (scope_is_wrapper(s))
      return;

   tb_append(tb, ':');
   tb_istr(tb, tree_ident(s->where));
   tb_downcase(tb);
}

void get_verilog_path_name(rt_scope_t *s, text_buf_t *tb)
{
   if (s->kind == SCOPE_ROOT)
      return;

   get_verilog_path_name(s->parent, tb);

   if (scope_is_wrapper(s))
      return;

   if (s->parent->kind != SCOPE_ROOT)
      tb_append(tb, '.');

   tb_istr(tb, tree_ident(s->where));
}

void get_verilog_lib_name(rt_scope_t *s, text_buf_t *tb)
{
   for (rt_scope_t *cur = s; cur != NULL && cur->kind != SCOPE_ROOT;
        cur = cur->parent) {
      if (cur->where == NULL || tree_kind(cur->where) != T_BLOCK
          || tree_decls(cur->where) == 0)
         continue;

      tree_t hier = tree_decl(cur->where, 0);
      if (tree_kind(hier) != T_HIER || tree_kind(tree_ref(hier)) != T_VERILOG)
         continue;

      vlog_node_t v = tree_vlog(tree_ref(hier));
      ident_t full = vlog_ident(v);
      ident_t lib = ident_until(full, '.');
      if (lib != NULL) {
         tb_istr(tb, lib);
         tb_downcase(tb);
         tb_append(tb, '.');
      }
      tb_istr(tb, vlog_has_ident2(v) ? vlog_ident2(v) : ident_rfrom(full, '.'));
      return;
   }
}

////////////////////////////////////////////////////////////////////////////////
// Entry points from compiled code

static sig_shared_t *init_signal_in_scope(rt_model_t *m, rt_scope_t *scope,
                                          int64_t count, uint32_t size,
                                          jit_scalar_t value, bool scalar,
                                          sig_flags_t flags, tree_t where,
                                          int32_t offset)
{
   if (count > INT32_MAX) {
      diag_t *d = diag_new(DIAG_FATAL, tree_loc(where));
      diag_printf(d, "signal %s has %"PRIi64" sub-elements which is greater "
                  "than the maximum supported %d", istr(tree_ident(where)),
                  count, INT32_MAX);
      diag_hint(d, NULL, "a memory modelled with a variable in a process "
                "or a protected type needs much less storage than a signal");
      diag_hint(d, NULL, "a memory model that allocates storage only for "
                "the locations written, such as the OSVVM MemoryPkg, can "
                "model a large sparse memory");
      diag_emit(d);
      jit_abort_with_status(EXIT_FAILURE);
   }

   if (count > 0 && (uint64_t)size > UINT32_MAX / (uint64_t)count) {
      diag_t *d = diag_new(DIAG_FATAL, tree_loc(where));
      diag_printf(d, "signal %s storage size %"PRIi64" * %u overflows "
                  "32-bit signal size", istr(tree_ident(where)), count, size);
      diag_emit(d);
      jit_abort_with_status(EXIT_FAILURE);
   }

   const size_t datasz = MAX((size_t)3 * (size_t)count * (size_t)size, 8);
   rt_signal_t *s = static_alloc(m, sizeof(rt_signal_t) + datasz);
   setup_signal_in_scope(m, scope, s, where, count, size, flags, offset);

   // The driving value area is also used to save the default value
   void *driving = s->shared.data + 2*s->shared.size;

   const bool large_scalar_b =
      scalar && size == 1 && datasz >= rt_island_mem_release_min();

   if (scalar) {
      if (size == 1) {
         memset(s->shared.data, value.integer, count);
         if (large_scalar_b)
            s->shared.flags |= SIG_F_LAZY_DRIVING;
         else
            memset(driving, value.integer, count);
      }
      else {
#define COPY_SCALAR(type) do {                  \
         type *pi = (type *)s->shared.data;     \
         type *pd = (type *)driving;            \
         for (int i = 0; i < count; i++)        \
            pi[i] = pd[i] = value.integer;      \
      } while (0)

         FOR_ALL_SIZES(size, COPY_SCALAR);
#undef COPY_SCALAR
      }
   }
   else {
      memcpy(s->shared.data, value.pointer, s->shared.size);
      memcpy(driving, value.pointer, s->shared.size);
   }

   if (scalar && datasz >= rt_island_mem_release_min() && size <= 8) {
      // The initial value of a large signal that an island may own: the
      // island gives the kernel copy back and refills it from this
      sig_fill_t *f = static_alloc(m, sizeof(sig_fill_t));
      f->esz = size;
      f->fill = 0;
      memcpy(&f->fill, s->shared.data, size);
      if (m->sig_fills == NULL)
         m->sig_fills = hash_new(16);
      hash_put(m->sig_fills, s, f);
   }

   return &(s->shared);
}

sig_shared_t *model_init_signal_in_scope(rt_model_t *m, rt_scope_t *scope,
                                         int64_t count, uint32_t size,
                                         jit_scalar_t value, bool scalar,
                                         sig_flags_t flags, tree_t where)
{
   return init_signal_in_scope(m, scope, count, size, value, scalar,
                               flags, where, 0);
}

sig_shared_t *x_init_signal(int64_t count, uint32_t size, jit_scalar_t value,
                            bool scalar, sig_flags_t flags, tree_t where,
                            int32_t offset)
{
   TRACE("init signal %s count=%"PRIi64" size=%d value=%s flags=%x offset=%d",
         istr(tree_ident(where)), count, size,
         fmt_jit_value(value, scalar, size * count), flags, offset);

   rt_model_t *m = get_model();
   return init_signal_in_scope(m, model_thread(m)->active_scope, count, size,
                               value, scalar, flags, where, offset);
}

bool model_signal_init_fill(rt_model_t *m, const rt_signal_t *s,
                            uint32_t *esz, uint64_t *fill)
{
   const sig_fill_t *f = m->sig_fills != NULL
      ? hash_get(m->sig_fills, s) : NULL;
   if (f == NULL)
      return false;
   *esz = f->esz;
   *fill = f->fill;
   return true;
}

void x_drive_signal(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   if (unlikely(ss->flags & SIG_F_PACKED)) {
      ss->flags |= SIG_F_PACKED_DRIVEN;
      return;
   }

   TRACE("drive signal %s+%d count=%d", istr(tree_ident(s->where)),
         offset, count);

   rt_model_t *m = get_model();
   rt_proc_t *proc = get_active_proc();
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      rt_source_t *s;
      for (s = &(n->sources); s; s = s->chain_input) {
         if (s->tag == SOURCE_DRIVER && s->u.driver.proc == proc)
            break;
      }

      if (s == NULL) {
         s = add_source(m, n, SOURCE_DRIVER);
         s->u.driver.waveforms.value = alloc_value(m, n);
         s->u.driver.proc = proc;
         proc_pin_forever(proc);
      }

      count -= n->width;
      assert(count >= 0);
   }
}

typedef struct {
   char *file;
   int   line;
} stmt_break_t;

typedef struct {
   const char *file;   // Owned by the identifier table
   int         line;
} stmt_site_t;

static A(stmt_break_t)  stmt_breaks;
static A(stmt_site_t)   stmt_sites;
static bool             stmt_stepping;
static rt_proc_t       *stmt_step_proc;   // Step only in this process
static int              stmt_step_mode;   // STMT_STEP_* when depth-aware
static int              stmt_step_depth;  // Call depth the step started at
static const loc_t     *stmt_probe_loc;   // Statement that the hook is for
static const jit_scalar_t *stmt_probe_args;   // Arguments of the probe exit
static stmt_hook_fn_t   stmt_hook;
static void            *stmt_hook_context;

uint8_t jit_stmt_armed[JIT_STMT_SITES] = { [0] = 1 };

void set_stmt_hook(stmt_hook_fn_t fn, void *context)
{
   stmt_hook = fn;
   stmt_hook_context = context;
}

static inline bool is_dir_sep(char c)
{
#ifdef __MINGW32__
   return c == '/' || c == '\\';
#else
   return c == '/';
#endif
}

static bool same_file(const char *a, const char *b)
{
   // One name may be a path that ends with the other
   const size_t alen = strlen(a), blen = strlen(b);
   const char *longer = alen >= blen ? a : b;
   const char *shorter = alen >= blen ? b : a;
   const size_t llen = alen >= blen ? alen : blen;
   const size_t slen = alen >= blen ? blen : alen;

   const char *tail = longer + (llen - slen);
   for (size_t i = 0; i < slen; i++) {
      if (is_dir_sep(tail[i]) && is_dir_sep(shorter[i]))
         continue;
      else if (tail[i] != shorter[i])
         return false;
   }

   return llen == slen || is_dir_sep(longer[llen - slen - 1]);
}

static bool stmt_site_armed(const stmt_site_t *site)
{
   if (stmt_stepping)
      return true;

   for (int i = 0; i < stmt_breaks.count; i++) {
      const stmt_break_t *b = &(stmt_breaks.items[i]);
      if (b->line == site->line && site->file != NULL
          && same_file(b->file, site->file))
         return true;
   }

   return false;
}

static void stmt_rearm(void)
{
   // The sites start at one: zero is the site of statements without one
   for (int i = 0; i < stmt_sites.count; i++)
      jit_stmt_armed[i + 1] = stmt_site_armed(&(stmt_sites.items[i]));
}

uint32_t stmt_site_new(const char *file, int line)
{
   if (stmt_sites.count + 1 >= JIT_STMT_SITES)
      return 0;   // Too many: the statement always takes the exit

   stmt_site_t site = { .file = file, .line = line };
   APUSH(stmt_sites, site);

   const uint32_t id = stmt_sites.count;
   jit_stmt_armed[id] = stmt_site_armed(&site);
   return id;
}

void stmt_step_set(bool enable)
{
   stmt_stepping = enable;
   stmt_step_proc = NULL;
   stmt_step_mode = STMT_STEP_IN;
   stmt_rearm();
}

bool stmt_step_process(void)
{
   // Called from the hook: limit the stepping that follows to the process
   // that the statement belongs to
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL || !stmt_stepping)
      return false;

   stmt_step_proc = proc;
   return true;
}

bool stmt_step_depth_set(int mode)
{
   // Called from the hook after stmt_step_set(true): step in the current
   // process but only to statements at the call depth that mode asks for,
   // relative to the depth of the statement that the hook is for
   if (mode < STMT_STEP_IN || mode > STMT_STEP_OUT || !stmt_step_process())
      return false;

   stmt_step_depth = (mode == STMT_STEP_IN) ? 0 : jit_stack_depth();

   // Nothing to return to from the outermost frame: stop at the next
   // statement of the process, as over does
   if (mode == STMT_STEP_OUT && stmt_step_depth <= 1)
      mode = STMT_STEP_OVER;

   stmt_step_mode = mode;
   return true;
}

bool stmt_probe_where(loc_t *loc)
{
   if (stmt_probe_loc == NULL)
      return false;

   *loc = *stmt_probe_loc;
   return true;
}

const jit_scalar_t *stmt_probe_frame_args(void)
{
   return stmt_probe_args;
}

static bool stmt_file_match(const char *file, void *ctx)
{
   return same_file(file, ctx);
}

int stmt_site_query(const char *file, int line, int *nearest)
{
   // The sites are created when a unit is lowered and subprograms are not
   // lowered before they are called, so do that for the file first
   if (__model != NULL)
      jit_lower_file(__model->jit, stmt_file_match, (void *)file);

   int result = 0, best = 0;
   for (int i = 0; i < stmt_sites.count; i++) {
      const stmt_site_t *site = &(stmt_sites.items[i]);
      if (site->file == NULL || !same_file(file, site->file))
         continue;

      result |= STMT_SITE_FILE;
      if (site->line == line)
         result |= STMT_SITE_EXACT;
      else if (site->line > line && (best == 0 || site->line < best))
         best = site->line;
   }

   *nearest = (result & STMT_SITE_EXACT) ? line : best;
   return result;
}

void stmt_break_add(const char *file, int line)
{
   stmt_break_t b = { .file = xstrdup(file), .line = line };
   APUSH(stmt_breaks, b);
   stmt_rearm();
}

bool stmt_break_remove(const char *file, int line)
{
   for (int i = 0; i < stmt_breaks.count; i++) {
      stmt_break_t *b = &(stmt_breaks.items[i]);
      if (b->line == line && same_file(b->file, file)) {
         free(b->file);
         stmt_breaks.items[i] = stmt_breaks.items[--stmt_breaks.count];
         stmt_rearm();
         return true;
      }
   }

   return false;
}

void x_stmt_probe(object_t *where, const jit_scalar_t *args)
{
   // Called before a statement of code generated with --debug-stmts if
   // its site is armed
   if (stmt_hook == NULL)
      return;

   const loc_t *loc = &(where->loc);
   if (loc_invalid_p(loc))
      return;

   if (loc_is_protected(loc)
       && !protect_rights_allows(protect_get_rights(loc_rights_id(loc)),
                                 PROT_VIS_DEBUG, NULL))
      return;

   rt_proc_t *proc = get_active_proc();
   if (proc != NULL && !scope_allows(proc->scope, PROT_VIS_DEBUG, NULL))
      return;

   const char *file = loc_file_str(loc);

   // A step stops only in a process, and in the one that it started in if
   // that was asked for: statements outside a process are those of the
   // functions that evaluate the conditions of waits in the scheduler and
   // other code that no process is running
   bool match = stmt_stepping && proc != NULL
      && (stmt_step_proc == NULL || stmt_step_proc == proc);

   // The depth is only needed, and only computed, by a depth-aware step of
   // the process that it is for
   if (match && stmt_step_mode != STMT_STEP_IN && stmt_step_proc == proc) {
      const int depth = jit_stack_depth();
      match = (stmt_step_mode == STMT_STEP_OVER && depth <= stmt_step_depth)
         || (stmt_step_mode == STMT_STEP_OUT && depth < stmt_step_depth);
   }
   for (int i = 0; i < stmt_breaks.count && !match; i++) {
      const stmt_break_t *b = &(stmt_breaks.items[i]);
      match = b->line == loc->first_line && same_file(b->file, file);
   }

   if (match) {
      const loc_t *saved = stmt_probe_loc;
      const jit_scalar_t *saved_args = stmt_probe_args;
      stmt_probe_loc = loc;
      stmt_probe_args = args;
      (*stmt_hook)(file, loc->first_line, proc, stmt_hook_context);
      stmt_probe_loc = saved;
      stmt_probe_args = saved_args;
   }
}

void x_sched_process(int64_t delay)
{
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return;    // May be called during constant folding

   TRACE("schedule process %s delay=%s", istr(proc->name), trace_time(delay));

   check_delay(delay);
   deltaq_insert_proc(get_model(), delay, proc);
}

void x_sched_inactive(void)
{
   rt_proc_t *proc = get_active_proc();
   rt_model_t *m = get_model();

   TRACE("schedule process %s in inactive region", istr(proc->name));

   set_pending(&proc->wakeable);
   deferq_do(&m->inactiveq, async_run_process, proc);
   m->quiet.next_is_delta = true;
}

int64_t x_sv_sva_flushing(void)
{
   return get_model()->sva_flush;
}

void x_sv_sched_postponed(bool late)
{
   rt_proc_t *proc = get_active_proc();
   rt_model_t *m = get_model();

   TRACE("schedule process %s in postponed region", istr(proc->name));

   set_pending(&proc->wakeable);
   deferq_do(late ? &m->latepostq : &m->postponedq, async_run_process, proc);
}

static inline bool quiet_driver(rt_nexus_t *n, const void *value)
{
   // True if a zero-delay transaction with this value on the only driver
   // of the nexus would take the "will not observe" fast driver path of
   // sched_driver without any other effect
   if ((n->flags & (NET_F_FAST_DRIVER | NET_F_EFFECTIVE)) != NET_F_FAST_DRIVER)
      return false;

   rt_source_t *d = &(n->sources);
   if (d->fastqueued)
      return false;

   return cmp_bytes(value, value_ptr(n, &(d->u.driver.waveforms.value)),
                    n->width * n->size);
}

static inline void quiet_transaction(rt_model_t *m, rt_nexus_t *n)
{
   // Same as the fast driver path of sched_driver for a transaction that
   // does not change the value of the driver: the driver is active in the
   // next delta cycle but there is nothing to update
   rt_source_t *d = &(n->sources);
   d->was_active = (d->u.driver.waveforms.when == m->now)
      && (n->active_delta == m->iteration);
   d->u.driver.waveforms.when = m->now;
   n->active_delta = m->iteration + 1;
}

__attribute__((noinline))
static bool quiet_slices(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                         const void *values, int32_t count)
{
   rt_nexus_t *n = &(s->nexus);
   if (offset != 0) {
      int off = offset;
      for (n = lookup_index(s, &off); n != NULL && off >= n->width;
           n = n->chain)
         off -= n->width;

      if (n == NULL || off != 0)
         return false;   // Would split a nexus
   }

   const uint8_t *vptr = values;
   rt_nexus_t *it = n;
   for (int left = count; left > 0; it = it->chain) {
      if (it == NULL || it->width > left)
         return false;   // Would split a nexus
      else if (!quiet_driver(it, vptr))
         return false;

      vptr += it->width * it->size;
      left -= it->width;
   }

   RT_LOCK(s->lock);

   for (int left = count; left > 0; n = n->chain) {
      quiet_transaction(m, n);
      left -= n->width;
   }

   m->quiet.next_is_delta = true;
   return true;
}

static inline bool sched_waveform_quiet(sig_shared_t *ss, uint32_t offset,
                                        const void *values, int32_t count)
{
   // Short path for the most common transaction in RTL designs: a
   // zero-delay assignment which does not change the value of any of the
   // drivers it updates, where each nexus has a single fast driver.
   // Returns false without any effect for anything else, and then the
   // caller takes the full path through x_sched_waveform.

   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   rt_model_t *m = __model;

   // The inline test in generated code reads copies of these
   assert(m->quiet.now == m->now);
   assert(m->quiet.iteration == m->iteration);
   assert(m->quiet.enabled == (m->can_create_delta && !__trace_on));

   if (unlikely(__trace_on) || unlikely(!m->can_create_delta))
      return false;   // Postponed processes go through check_postponed
   else if (unlikely(++m->quiet.budget == 0))
      return false;   // The full path checks for interrupts now and then
   else if (ss->flags & SIG_F_PACKED)
      return false;
   else if ((ss->flags & NET_F_FAST_DRIVER) && s->nexus.sources.sigqueued)
      return false;   // Update of all drivers already scheduled

   rt_nexus_t *n = &(s->nexus);
   if (likely(offset == 0 && n->width == count)) {
      if (!quiet_driver(n, values))
         return false;

      RT_LOCK(s->lock);
      quiet_transaction(m, n);
      m->quiet.next_is_delta = true;
      return true;
   }
   else
      return quiet_slices(m, s, offset, values, count);
}

void x_sched_waveform_zero(struct _jit_anchor *anchor, sig_shared_t *ss,
                           uint32_t offset, int32_t count, void *values)
{
   // Entry from the fast exit for a zero-delay waveform: the full path
   // runs only when the short path does not apply, as a tail call so the
   // short path needs no stack frame
   if (!sched_waveform_quiet(ss, offset, values, count))
      slow_sched_waveform_0(anchor, ss, offset, count, values);
}

void x_sched_waveform_zero_s(struct _jit_anchor *anchor, sig_shared_t *ss,
                             uint32_t offset, uint64_t scalar)
{
   if (!sched_waveform_quiet(ss, offset, &scalar, 1))
      slow_sched_waveform_s0(anchor, ss, offset, scalar);
}

void x_sched_waveform_s(sig_shared_t *ss, uint32_t offset, uint64_t scalar,
                        int64_t after, int64_t reject)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("sched waveform %pI+%d value=%"PRIi64" after=%s reject=%s",
         tree_ident(s->where), offset, scalar, trace_time(after),
         trace_time(reject));

   rt_proc_t *proc = get_active_proc();

   check_delay(after);
   check_postponed(after, proc);
   check_reject_limit(s, after, reject);

   rt_model_t *m = get_model();
   rt_nexus_t *n = split_nexus(m, s, offset, 1);

   sched_driver(m, n, after, reject, &scalar, proc);
}

void x_sched_waveform_s0(sig_shared_t *ss, uint32_t offset, uint64_t scalar)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("sched waveform %pI+%d value=%"PRIi64" after=0fs reject=0fs",
         tree_ident(s->where), offset, scalar);

   rt_proc_t *proc = get_active_proc();
   check_postponed(0, proc);

   rt_model_t *m = get_model();
   rt_nexus_t *n = split_nexus(m, s, offset, 1);

   sched_driver(m, n, 0, 0, &scalar, proc);
}

void x_sched_waveform(sig_shared_t *ss, uint32_t offset, void *values,
                      int32_t count, int64_t after, int64_t reject)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("sched waveform %pI+%d value=%s count=%d after=%s reject=%s",
         tree_ident(s->where), offset,
         fmt_values(values, count * s->nexus.size),
         count, trace_time(after), trace_time(reject));

   rt_proc_t *proc = get_active_proc();

   check_delay(after);
   check_postponed(after, proc);
   check_reject_limit(s, after, reject);

   rt_model_t *m = get_model();
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   char *vptr = values;
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      sched_driver(m, n, after, reject, vptr, proc);
      vptr += n->width * n->size;
   }
}

void x_transfer_signal(sig_shared_t *target_ss, uint32_t toffset,
                       sig_shared_t *source_ss, uint32_t soffset,
                       int32_t count, int64_t after, int64_t reject)
{
   rt_signal_t *target = container_of(target_ss, rt_signal_t, shared);
   rt_signal_t *source = container_of(source_ss, rt_signal_t, shared);

   TRACE("transfer signal %s+%d to %s+%d count=%d",
         istr(tree_ident(source->where)), soffset,
         istr(tree_ident(target->where)), toffset, count);

   rt_proc_t *proc = get_active_proc();

   check_delay(after);
   check_postponed(after, proc);
   check_reject_limit(target, after, reject);

   source_ss->flags &= ~SIG_F_FAST_DIRECT;
   target_ss->flags &= ~SIG_F_FAST_DIRECT;

   rt_model_t *m = get_model();
   if (unlikely(source_ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, source);
   if (unlikely(target_ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, target);
   if (unlikely(source_ss->flags & SIG_F_ISLAND))
      rt_island_on_observer_attached(m, source);

   rt_transfer_t *t = static_alloc(m, sizeof(rt_transfer_t));
   t->proc   = proc;
   t->target = split_nexus(m, target, toffset, count);
   t->source = split_nexus(m, source, soffset, count);
   t->count  = count;
   t->after  = after;
   t->reject = reject;

   t->wakeable.kind      = W_TRANSFER;
   t->wakeable.postponed = false;
   t->wakeable.pending   = false;
   t->wakeable.delayed   = false;

   for (rt_nexus_t *n = t->source; count > 0; n = n->chain) {
      sched_event(m, &(n->pending), &(t->wakeable));

      if (!t->wakeable.pending) {
         // Schedule initial update immediately
         deferq_do(&m->procq, async_transfer_signal, t);
         t->wakeable.pending = true;
      }

      count -= n->width;
      assert(count >= 0);
   }
}

int32_t x_test_net_event(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("_test_net_event %s offset=%d count=%d",
         istr(tree_ident(s->where)), offset, count);

   ss->flags &= ~SIG_F_FAST_DIRECT;

   int32_t result = 0;
   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely((ss->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND)) {
      ss->flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
      rt_island_on_observer_attached(m, s);
   }
   else
      ss->flags |= SIG_F_EXT_NONCORE;
   if (unlikely(ss->flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      if (n->last_event == m->now && n->event_delta == m->iteration) {
         result = 1;
         break;
      }

      count -= n->width;
      assert(count >= 0);
   }

   if ((ss->flags & SIG_F_PACKED) || ss->size == s->nexus.size) {
      assert(!(ss->flags & SIG_F_CACHE_EVENT));   // Should have taken fast-path
      ss->flags |= SIG_F_CACHE_EVENT;
      s->nexus.flags |= NET_F_CACHE_EVENT;
      if (result)
         set_event_flag(m, s);
   }

   return result;
}

int32_t x_test_net_active(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("_test_net_active %s offset=%d count=%d",
         istr(tree_ident(s->where)), offset, count);

   ss->flags &= ~SIG_F_FAST_DIRECT;

   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely((ss->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND)) {
      ss->flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
      rt_island_on_observer_attached(m, s);
   }
   else
      ss->flags |= SIG_F_EXT_NONCORE;
   if (unlikely(ss->flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      if (nexus_active(m, n))
         return 1;

      count -= n->width;
      assert(count >= 0);
   }

   return 0;
}

void x_sched_event(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("schedule event %s+%d count=%d", istr(tree_ident(s->where)),
         offset, count);

   ss->flags &= ~SIG_F_FAST_DIRECT;

   rt_wakeable_t *obj = get_active_wakeable();

   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely((ss->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND))
      rt_island_on_observer_attached(m, s);
   if (unlikely(ss->flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      sched_event(m, &(n->pending), obj);

      count -= n->width;
      assert(count >= 0);
   }
}

void x_clear_event(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("clear event %s+%d count=%d",
         istr(tree_ident(s->where)), offset, count);

   rt_model_t *m = get_model();
   rt_proc_t *proc = get_active_proc();
   if (unlikely(ss->flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      clear_event(m, &(n->pending), &(proc->wakeable));

      count -= n->width;
      assert(count >= 0);
   }
}

void x_sched_active(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("schedule active %s+%d count=%d", istr(tree_ident(s->where)),
         offset, count);

   ss->flags &= ~SIG_F_FAST_DIRECT;

   rt_wakeable_t *obj = get_active_wakeable();
   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely((ss->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND))
      rt_island_on_observer_attached(m, s);

   if (obj->kind == W_PROC)
      proc_pin_forever(container_of(obj, rt_proc_t, wakeable));

   const bool is_paired_conv = obj->kind == W_PROC && m->conv_pairs != NULL
      && hash_get(m->conv_pairs, container_of(obj, rt_proc_t, wakeable)) != NULL;

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      rt_nexus_t *target = n;
      if (is_paired_conv) {
         while (target->flags & NET_F_INOUT) {
            rt_nexus_t *up = NULL;
            for (rt_source_t *o = target->outputs; o; o = o->chain_output) {
               if (o->tag == SOURCE_PORT) {
                  up = o->u.port.output;
                  break;
               }
            }
            if (up == NULL)
               break;
            target = up;
         }
      }

      // TODO: it would be better to use a separate pending list for this
      rt_source_t *src = static_alloc(m, sizeof(rt_source_t));
      src->tag          = SOURCE_ACTIVE;
      src->chain_output = target->outputs;
      src->u.wakeable   = obj;

      target->flags |= NET_F_EFFECTIVE;
      target->outputs = src;

      count -= n->width;
      assert(count >= 0);
   }
}

void x_enable_trigger(rt_trigger_t *trigger)
{
   TRACE("enable trigger %p", trigger);

   rt_wakeable_t *obj = get_active_wakeable();
   rt_model_t *m = get_model();

   sched_event(m, &(trigger->pending), obj);
}

void x_disable_trigger(rt_trigger_t *trigger)
{
   TRACE("disable trigger %p", trigger);

   rt_wakeable_t *obj = get_active_wakeable();
   rt_model_t *m = get_model();

   clear_event(m, &(trigger->pending), obj);
}

void x_enter_state(int32_t state, bool strong)
{
   rt_wakeable_t *obj = get_active_wakeable();
   assert(obj->kind == W_PROPERTY);

   rt_prop_t *prop = container_of(obj, rt_prop_t, wakeable);
   mask_set(&prop->newstate, state);
   prop->strong |= strong;
}

static void psl_set_signal(rt_model_t *m, rt_prop_t *prop, bool value)
{
   if (!prop->sig_searched) {
      ident_t id = ident_prefix(prop->label, ident_new("SIGNAL"), '$');
      for (int i = 0; i < prop->scope->signals.count; i++) {
         rt_signal_t *s = prop->scope->signals.items[i];
         if (tree_ident(s->where) == id) {
            prop->sig = s;
            break;
         }
      }

      prop->sig_searched = true;
   }

   if (prop->sig != NULL) {
      const uint8_t byte = value;
      sched_deposit(m, prop->sig, &byte, 0, 1, 0, false);
   }
}

void model_psl_event(rt_model_t *m, psl_event_t event)
{
   rt_wakeable_t *obj = get_active_wakeable();
   if (obj == NULL || obj->kind != W_PROPERTY)
      return;

   rt_prop_t *prop = container_of(obj, rt_prop_t, wakeable);

   switch (event) {
   case PSL_EVENT_COVER:
      TRACE("PSL cover event in property %pi", prop->name);
      prop->covered = true;
      psl_set_signal(m, prop, true);
      break;
   case PSL_EVENT_FAIL:
      TRACE("PSL assert fail event in property %pi", prop->name);
      prop->failed = true;
      psl_set_signal(m, prop, true);
      break;
   case PSL_EVENT_PASS:
      TRACE("PSL assert pass event in property %pi", prop->name);
      prop->covered = true;
      break;
   }
}

typedef struct {
   bool has_cover;
   bool has_assert;
   bool all_covered;
   bool all_asserts_covered;
   bool any_failed;
} psl_status_t;

static void psl_scan_scope(rt_model_t *m, rt_scope_t *scope,
                           psl_status_t *status, bool clear)
{
   for (int i = 0; i < scope->properties.count; i++) {
      rt_prop_t *prop = scope->properties.items[i];

      if (clear) {
         prop->covered = prop->failed = false;
         psl_set_signal(m, prop, false);
         continue;
      }

      switch (psl_kind(prop->where)) {
      case P_COVER:
         status->has_cover = true;
         status->all_covered &= prop->covered;
         break;
      case P_ASSERT:
         status->has_assert = true;
         status->all_asserts_covered &= prop->covered;
         status->any_failed |= prop->failed;
         if (m->psl_cover_assert) {
            status->has_cover = true;
            status->all_covered &= prop->covered;
         }
         break;
      default:
         status->any_failed |= prop->failed;
         break;
      }
   }

   for (int i = 0; i < scope->children.count; i++)
      psl_scan_scope(m, scope->children.items[i], status, clear);
}

bool model_psl_status(rt_model_t *m, psl_query_t query)
{
   psl_status_t status = {
      .has_cover = false,
      .has_assert = false,
      .all_covered = true,
      .all_asserts_covered = true,
      .any_failed = false,
   };
   psl_scan_scope(m, m->root, &status, false);
   rt_island_psl_scan_status(m, m->islands, &status.has_cover,
                             &status.has_assert, &status.all_covered,
                             &status.all_asserts_covered,
                             &status.any_failed, false);

   switch (query) {
   case PSL_QUERY_COVERED: return status.has_cover && status.all_covered;
   case PSL_QUERY_ASSERT_COVERED:
      return m->psl_cover_assert && status.has_assert
         && status.all_asserts_covered;
   case PSL_QUERY_FAILED: return status.any_failed;
   }

   return false;
}

void model_psl_clear(rt_model_t *m)
{
   psl_scan_scope(m, m->root, NULL, true);
   rt_island_psl_scan_status(m, m->islands, NULL, NULL, NULL, NULL, NULL, true);
}

void model_psl_set_cover_assert(rt_model_t *m, bool enable)
{
   m->psl_cover_assert = enable;
}

bool model_psl_get_cover_assert(rt_model_t *m)
{
   return m->psl_cover_assert;
}

void x_alias_signal(sig_shared_t *ss, uint32_t offset, tree_t where)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("alias signal %s+%u to %s", istr(tree_ident(s->where)), offset,
         istr(tree_ident(where)));

   rt_alias_t *a = xcalloc(sizeof(rt_alias_t));
   a->where  = where;
   a->signal = s;
   a->offset = offset;

   model_thread_t *thread = model_thread(get_model());
   APUSH(thread->active_scope->aliases, a);
}

int64_t x_last_event(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("_last_event %s offset=%d count=%d",
         istr(tree_ident(s->where)), offset, count);

   ss->flags &= ~SIG_F_FAST_DIRECT;

   int64_t last = TIME_HIGH;

   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely((ss->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND)) {
      ss->flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
      rt_island_on_observer_attached(m, s);
   }
   else
      ss->flags |= SIG_F_EXT_NONCORE;
   if (unlikely(ss->flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      if (n->last_event <= m->now)
         last = MIN(last, m->now - n->last_event);

      count -= n->width;
      assert(count >= 0);
   }

   return last;
}

int64_t x_last_active(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("_last_active %s offset=%d count=%d",
         istr(tree_ident(s->where)), offset, count);

   ss->flags &= ~SIG_F_FAST_DIRECT;

   int64_t last = TIME_HIGH;

   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if (unlikely((ss->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND)) {
      ss->flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
      rt_island_on_observer_attached(m, s);
   }
   else
      ss->flags |= SIG_F_EXT_NONCORE;
   if (unlikely(ss->flags & SIG_F_PACKED))
      count = count > 0 ? 1 : 0;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      last = MIN(last, nexus_last_active(m, n));

      count -= n->width;
      assert(count >= 0);
   }

   return last;
}

void x_map_signal(sig_shared_t *src_ss, uint32_t src_offset,
                  sig_shared_t *dst_ss, uint32_t dst_offset, uint32_t count)
{
   rt_signal_t *src_s = container_of(src_ss, rt_signal_t, shared);
   RT_LOCK(src_s->lock);

   rt_signal_t *dst_s = container_of(dst_ss, rt_signal_t, shared);
   RT_LOCK(dst_s->lock);

   TRACE("map signal %s+%d to %s+%d count %d",
         istr(tree_ident(src_s->where)), src_offset,
         istr(tree_ident(dst_s->where)), dst_offset, count);

   assert(src_s != dst_s);

   src_ss->flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);
   dst_ss->flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);

   rt_model_t *m = get_model();

   rt_nexus_t *src_n = split_nexus(m, src_s, src_offset, count);
   rt_nexus_t *dst_n = split_nexus(m, dst_s, dst_offset, count);

   while (count > 0) {
      if (src_n->width > dst_n->width)
         clone_nexus(m, src_n, dst_n->width);
      else if (src_n->width < dst_n->width)
         clone_nexus(m, dst_n, src_n->width);

      assert(src_n->width == dst_n->width);
      assert(src_n->size == dst_n->size);

      // Effective value updates must propagate through ports
      src_n->flags |= (dst_n->flags & NET_F_EFFECTIVE);
      dst_n->flags |= (src_n->flags & NET_F_EFFECTIVE);

      rt_source_t *port = add_source(m, dst_n, SOURCE_PORT);
      port->u.port.input = src_n;

      port->chain_output = src_n->outputs;
      src_n->outputs = port;

      update_rank(dst_n, src_n->rank + 1);

      count -= src_n->width;
      assert(count >= 0);

      src_n = src_n->chain;
      dst_n = dst_n->chain;
   }
}

void x_alias_net(sig_shared_t *ss_a, uint32_t off_a,
                 sig_shared_t *ss_b, uint32_t off_b,
                 uint32_t count, uint32_t flags, object_t *where)
{
   rt_model_t *m = get_model();
   if (m == NULL || count == 0)
      return;

   rt_signal_t *sig_a = container_of(ss_a, rt_signal_t, shared);
   rt_signal_t *sig_b = container_of(ss_b, rt_signal_t, shared);

   const rt_net_alias_t entry = {
      .sig_a = sig_a,
      .off_a = off_a,
      .sig_b = sig_b,
      .off_b = off_b,
      .count = count,
      .flags = flags,
      .where = where,
   };
   APUSH(m->net_aliases, entry);
}

static int rt_alias_canonical_net_kind(const rt_signal_t *s)
{
   if (s->where == NULL || tree_kind(s->where) != T_VERILOG)
      return -1;

   vlog_node_t v = tree_vlog(s->where);
   if (v == NULL)
      return -1;
   if (vlog_kind(v) == V_PORT_DECL && vlog_has_ref(v))
      v = vlog_ref(v);
   if (vlog_kind(v) != V_NET_DECL)
      return -1;

   switch (vlog_subkind(v)) {
   case V_NET_NONE:
   case V_NET_WIRE:
   case V_NET_TRI:
      return V_NET_WIRE;
   case V_NET_WAND:
   case V_NET_TRIAND:
      return V_NET_WAND;
   case V_NET_WOR:
   case V_NET_TRIOR:
      return V_NET_WOR;
   default:
      return vlog_subkind(v);
   }
}

typedef struct {
   rt_signal_t *sig;
   uint32_t     bit;
   uint32_t     id;
} alias_ht_slot_t;

typedef struct {
   rt_signal_t *sig;
   uint32_t     bit;
   uint32_t     id;
} alias_node_t;

typedef struct {
   res_memo_t  *res;
   uint8_t      init_val;
   tree_t       where;
   uint32_t     count;
   rt_signal_t *hub;
} alias_hub_group_t;

static uint32_t alias_uf_find(uint32_t *parent, uint32_t x)
{
   uint32_t r = x;
   while (parent[r] != r)
      r = parent[r];
   while (parent[x] != r) {
      uint32_t next = parent[x];
      parent[x] = r;
      x = next;
   }
   return r;
}

static inline uint32_t alias_ht_get_or_add(alias_ht_slot_t *ht, uint32_t mask,
                                           alias_node_t *nodes,
                                           uint32_t *uf_parent,
                                           uint8_t *uf_rank,
                                           uint32_t *nnodes,
                                           rt_signal_t *sig, uint32_t bit)
{
   uint64_t h = ((uint64_t)(uintptr_t)sig * 0x9e3779b97f4a7c15ULL)
                ^ ((uint64_t)bit * 0xbf58476d1ce4e5b9ULL);
   h ^= h >> 30;
   h *= 0xbf58476d1ce4e5b9ULL;
   h ^= h >> 27;

   uint32_t idx = (uint32_t)h & mask;
   for (;;) {
      if (ht[idx].sig == NULL) {
         const uint32_t id = (*nnodes)++;
         ht[idx].sig = sig;
         ht[idx].bit = bit;
         ht[idx].id  = id;
         nodes[id].sig = sig;
         nodes[id].bit = bit;
         nodes[id].id  = id;
         uf_parent[id] = id;
         uf_rank[id]   = 0;
         return id;
      }
      if (ht[idx].sig == sig && ht[idx].bit == bit)
         return ht[idx].id;
      idx = (idx + 1) & mask;
   }
}

static inline uint32_t alias_ht_find(const alias_ht_slot_t *ht, uint32_t mask,
                                     rt_signal_t *sig, uint32_t bit)
{
   uint64_t h = ((uint64_t)(uintptr_t)sig * 0x9e3779b97f4a7c15ULL)
                ^ ((uint64_t)bit * 0xbf58476d1ce4e5b9ULL);
   h ^= h >> 30;
   h *= 0xbf58476d1ce4e5b9ULL;
   h ^= h >> 27;

   uint32_t idx = (uint32_t)h & mask;
   for (;;) {
      if (ht[idx].sig == NULL)
         return UINT32_MAX;
      if (ht[idx].sig == sig && ht[idx].bit == bit)
         return ht[idx].id;
      idx = (idx + 1) & mask;
   }
}

static int alias_node_cmp(const void *pa, const void *pb)
{
   const alias_node_t *a = pa, *b = pb;
   if (a->sig != b->sig)
      return (uintptr_t)a->sig < (uintptr_t)b->sig ? -1 : 1;
   if (a->bit != b->bit)
      return a->bit < b->bit ? -1 : 1;
   return 0;
}

static rt_signal_t *create_alias_hub_signal(rt_model_t *m, uint32_t count,
                                            uint8_t init_val, res_memo_t *res,
                                            tree_t where)
{
   const size_t datasz = MAX(3 * (size_t)count, 8);
   rt_signal_t *s = static_alloc(m, sizeof(rt_signal_t) + datasz);

   const sig_flags_t flags = NET_F_R_IDENT | SIG_F_INIT_EVENT;
   s->where      = where;
   s->n_nexus    = 1;
   s->offset     = 0;
   s->parent     = m->root;
   s->resolution = res;

   s->shared.flags = flags;
   s->shared.size  = count;

   s->nexus.width        = count;
   s->nexus.size         = 1;
   s->nexus.n_sources    = 0;
   s->nexus.offset       = 0;
   s->nexus.flags        = NET_F_R_IDENT | NET_F_FAST_DRIVER | NET_F_HAS_INITIAL;
   s->nexus.signal       = s;
   s->nexus.pending      = NULL;
   s->nexus.active_delta = DELTA_CYCLE_MAX;
   s->nexus.event_delta  = DELTA_CYCLE_MAX;
   s->nexus.last_event   = TIME_HIGH;

   *m->nexus_tail = &(s->nexus);
   m->nexus_tail = &(s->nexus.chain);

   memset(s->shared.data, init_val, count);
   memset(s->shared.data + 2 * count, init_val, count);

   return s;
}

static void alias_canonicalize_bit(rt_signal_t **sig, uint32_t *bit)
{
   for (;;) {
      rt_signal_t *s = *sig;
      const uint32_t b = *bit;
      rt_nexus_t *nx = &(s->nexus);
      while (nx != NULL && b >= nx->offset + nx->width)
         nx = nx->chain;

      if (nx == NULL || !(nx->flags & NET_F_INOUT))
         break;

      rt_nexus_t *up = NULL;
      for (rt_source_t *o = nx->outputs; o; o = o->chain_output) {
         if (o->tag == SOURCE_PORT) {
            up = o->u.port.output;
            break;
         }
      }
      if (up == NULL || up->size != nx->size)
         break;

      *sig = up->signal;
      *bit = up->offset + (b - nx->offset);
   }
}

void model_finalize_net_aliases(rt_model_t *m, bool wire_up)
{
   if (m->net_aliases.count == 0 || m->net_aliases_finalized)
      return;

   uint64_t total_bits = 0;
   for (unsigned i = 0; i < m->net_aliases.count; i++)
      total_bits += m->net_aliases.items[i].count;

   if (total_bits == 0)
      return;

   const uint32_t max_nodes = (uint32_t)(2 * total_bits);
   uint32_t ht_cap = 32;
   while (ht_cap < 2 * max_nodes)
      ht_cap <<= 1;

   alias_ht_slot_t *ht = xcalloc_array(ht_cap, sizeof(alias_ht_slot_t));
   alias_node_t *nodes = xmalloc_array(max_nodes, sizeof(alias_node_t));
   uint32_t *uf_parent = xmalloc_array(max_nodes, sizeof(uint32_t));
   uint8_t *uf_rank = xmalloc_array(max_nodes, sizeof(uint8_t));
   uint32_t nnodes = 0;

   for (unsigned i = 0; i < m->net_aliases.count; i++) {
      const rt_net_alias_t *e = &(m->net_aliases.items[i]);
      const bool is_port = !!(e->flags & NET_ALIAS_F_PORT_EXPR);

      // Explicit `alias` operand net-type equality (IEEE 1800-2017 10.11) is
      // checked statically at elaboration on the declared operands. When two
      // aliased wire ports collapse to parent actuals of different net types,
      // port connection rules (23.3.3.7 / Table 23-1) govern resolution below.

      assert(e->sig_a->nexus.size == 1 && e->sig_b->nexus.size == 1);
      assert(e->off_a + e->count <= e->sig_a->shared.size);
      assert(e->off_b + e->count <= e->sig_b->shared.size);

      for (uint32_t k = 0; k < e->count; k++) {
         rt_signal_t *sa = e->sig_a;
         uint32_t ba = e->off_a + k;
         alias_canonicalize_bit(&sa, &ba);

         rt_signal_t *sb = e->sig_b;
         uint32_t bb = e->off_b + k;
         alias_canonicalize_bit(&sb, &bb);

         const uint32_t na = alias_ht_get_or_add(
            ht, ht_cap - 1, nodes, uf_parent, uf_rank, &nnodes, sa, ba);
         const uint32_t nb = alias_ht_get_or_add(
            ht, ht_cap - 1, nodes, uf_parent, uf_rank, &nnodes, sb, bb);

         const uint32_t ra = alias_uf_find(uf_parent, na);
         const uint32_t rb = alias_uf_find(uf_parent, nb);
         if (ra == rb) {
            if (!is_port) {
               const loc_t *loc = e->where != NULL
                  ? tree_loc(tree_from_object(e->where)) : NULL;
               free(ht);
               free(nodes);
               free(uf_parent);
               free(uf_rank);
               fatal_at(loc, "net bit cannot be aliased to itself");
            }
            continue;
         }

         if (uf_rank[ra] < uf_rank[rb])
            uf_parent[ra] = rb;
         else {
            uf_parent[rb] = ra;
            if (uf_rank[ra] == uf_rank[rb])
               uf_rank[ra]++;
         }
      }
   }

   if (wire_up && m->conv_pair_list.count > 1) {
      // Unify Verilog alias classes bridged through the same VHDL signal bit
      // (e.g. a ring or chain of jumpers connected via VHDL signals) so each
      // connected component collapses to a single hub with no delta cycles.
      uint64_t conv_bits = 0;
      for (unsigned i = 0; i < m->conv_pair_list.count; i++)
         conv_bits += m->conv_pair_list.items[i].count;

      if (conv_bits > 0) {
         uint32_t vcap = 32;
         while (vcap < 2 * conv_bits)
            vcap <<= 1;
         alias_ht_slot_t *vht = xcalloc_array(vcap, sizeof(alias_ht_slot_t));
         const uint32_t vmask = vcap - 1;

         for (unsigned i = 0; i < m->conv_pair_list.count; i++) {
            const rt_conv_pair_t *cp = &(m->conv_pair_list.items[i]);
            for (uint32_t k = 0; k < cp->count; k++) {
               rt_signal_t *vs = cp->vlog_sig;
               uint32_t vb = cp->vlog_off + k;
               alias_canonicalize_bit(&vs, &vb);

               const uint32_t na = alias_ht_find(ht, ht_cap - 1, vs, vb);
               if (na == UINT32_MAX)
                  continue;

               rt_signal_t *hs = cp->vhdl_sig;
               uint32_t hb = cp->vhdl_off + k;
               alias_canonicalize_bit(&hs, &hb);

               uint64_t h = ((uint64_t)(uintptr_t)hs * 0x9e3779b97f4a7c15ULL)
                            ^ ((uint64_t)hb * 0xbf58476d1ce4e5b9ULL);
               h ^= h >> 30;
               h *= 0xbf58476d1ce4e5b9ULL;
               h ^= h >> 27;

               uint32_t idx = (uint32_t)h & vmask;
               for (;;) {
                  if (vht[idx].sig == NULL) {
                     vht[idx].sig = hs;
                     vht[idx].bit = hb;
                     vht[idx].id  = na;
                     break;
                  }
                  if (vht[idx].sig == hs && vht[idx].bit == hb) {
                     const uint32_t ra = alias_uf_find(uf_parent, vht[idx].id);
                     const uint32_t rb = alias_uf_find(uf_parent, na);
                     if (ra != rb) {
                        if (uf_rank[ra] < uf_rank[rb])
                           uf_parent[ra] = rb;
                        else {
                           uf_parent[rb] = ra;
                           if (uf_rank[ra] == uf_rank[rb])
                              uf_rank[ra]++;
                        }
                     }
                     break;
                  }
                  idx = (idx + 1) & vmask;
               }
            }
         }
         free(vht);
      }
   }

   if (wire_up && m->eff_conv_sigs != NULL && nnodes > 0) {
      // The value of such a port is not its drivers so excluding the
      // converter of the Verilog side cannot find what the net drives.
      // This only matters when the Verilog bit is aliased to another
      // converter pair, i.e. two Verilog bits jumpered through VHDL ports
      uint32_t *pairs = xcalloc_array(nnodes, sizeof(uint32_t));
      for (unsigned i = 0; i < m->conv_pair_list.count; i++) {
         const rt_conv_pair_t *cp = &(m->conv_pair_list.items[i]);
         for (uint32_t k = 0; k < cp->count; k++) {
            rt_signal_t *vs = cp->vlog_sig;
            uint32_t vb = cp->vlog_off + k;
            alias_canonicalize_bit(&vs, &vb);
            const uint32_t na = alias_ht_find(ht, ht_cap - 1, vs, vb);
            if (na != UINT32_MAX)
               pairs[alias_uf_find(uf_parent, na)]++;
         }
      }

      for (unsigned i = 0; i < m->conv_pair_list.count; i++) {
         const rt_conv_pair_t *cp = &(m->conv_pair_list.items[i]);
         rt_signal_t *hs = cp->vhdl_sig;
         uint32_t hb = cp->vhdl_off;
         alias_canonicalize_bit(&hs, &hb);
         if (!hset_contains(m->eff_conv_sigs, &(hs->shared)))
            continue;

         for (uint32_t k = 0; k < cp->count; k++) {
            rt_signal_t *vs = cp->vlog_sig;
            uint32_t vb = cp->vlog_off + k;
            alias_canonicalize_bit(&vs, &vb);
            const uint32_t na = alias_ht_find(ht, ht_cap - 1, vs, vb);
            if (na == UINT32_MAX || pairs[alias_uf_find(uf_parent, na)] < 2)
               continue;

            const loc_t *loc = cp->out_proc->where != NULL
               ? tree_loc(cp->out_proc->where) : NULL;
            free(pairs);
            free(ht);
            free(nodes);
            free(uf_parent);
            free(uf_rank);
            fatal_at(loc, "sorry, aliasing two ports together is not "
                     "supported when the ports are connected to an inout "
                     "port of a VHDL entity instantiated from Verilog");
         }
      }
      free(pairs);
   }

   free(ht);
   free(uf_rank);

   if (!wire_up) {
      free(nodes);
      free(uf_parent);
      return;
   }

   // Compress paths and compute equivalence class metadata
   uint32_t *class_size = xcalloc_array(nnodes, sizeof(uint32_t));
   res_memo_t **class_res = xcalloc_array(nnodes, sizeof(res_memo_t *));
   int *class_kind = xmalloc_array(nnodes, sizeof(int));
   uint8_t *class_init = xmalloc_array(nnodes, sizeof(uint8_t));
   tree_t *class_where = xcalloc_array(nnodes, sizeof(tree_t));
   uint32_t *class_group = xmalloc_array(nnodes, sizeof(uint32_t));
   uint32_t *class_slot = xmalloc_array(nnodes, sizeof(uint32_t));

   for (uint32_t i = 0; i < nnodes; i++) {
      const uint32_t r = alias_uf_find(uf_parent, i);
      rt_signal_t *sig = nodes[i].sig;
      ensure_signal_driving(sig);
      const uint8_t init_v = sig->shared.data[2 * sig->shared.size + nodes[i].bit];
      const int k = rt_alias_canonical_net_kind(sig);

      if (class_size[r] == 0) {
         class_res[r]   = sig->resolution;
         class_kind[r]  = k;
         class_init[r]  = init_v;
         class_where[r] = sig->where;
      }
      else {
         // IEEE 1800-2017 23.3.3.7 Table 23-1 port net-type dominance
         const int ck = class_kind[r];
         if ((ck == V_NET_WAND && k == V_NET_WOR)
             || (ck == V_NET_WOR && k == V_NET_WAND)) {
            const loc_t *loc = sig->where != NULL ? tree_loc(sig->where) : NULL;
            free(class_size);
            free(class_res);
            free(class_kind);
            free(class_init);
            free(class_where);
            free(class_group);
            free(class_slot);
            free(nodes);
            free(uf_parent);
            fatal_at(loc, "cannot merge incompatible wand and wor nets");
         }
         else if (k == V_NET_SUPPLY0 || k == V_NET_SUPPLY1) {
            class_kind[r] = k;
         }
         else if ((k == V_NET_WAND || k == V_NET_WOR)
                  && ck != V_NET_SUPPLY0 && ck != V_NET_SUPPLY1
                  && sig->resolution != NULL) {
            class_kind[r] = k;
            class_res[r]  = sig->resolution;
         }
         if (init_v != 0x02 /* ST_Z */ && class_init[r] == 0x02)
            class_init[r] = init_v;
      }
      class_size[r]++;
   }

   A(alias_hub_group_t) groups = AINIT;
   for (uint32_t i = 0; i < nnodes; i++) {
      if (uf_parent[i] != i || class_size[i] < 2)
         continue;

      uint32_t gidx = UINT32_MAX;
      for (uint32_t g = 0; g < groups.count; g++) {
         if (groups.items[g].res == class_res[i]
             && groups.items[g].init_val == class_init[i]) {
            gidx = g;
            break;
         }
      }
      if (gidx == UINT32_MAX) {
         gidx = groups.count;
         const alias_hub_group_t ng = {
            .res      = class_res[i],
            .init_val = class_init[i],
            .where    = class_where[i],
            .count    = 0,
            .hub      = NULL,
         };
         APUSH(groups, ng);
      }

      class_group[i] = gidx;
      class_slot[i]  = groups.items[gidx].count++;
   }

   if (groups.count > 0) {
      if (m->alias_hubs == NULL)
         m->alias_hubs = hset_new(16);

      for (uint32_t g = 0; g < groups.count; g++) {
         alias_hub_group_t *grp = &(groups.items[g]);
         grp->hub = create_alias_hub_signal(m, grp->count, grp->init_val,
                                            grp->res, grp->where);
         hset_insert(m->alias_hubs, grp->hub);
      }

      qsort(nodes, nnodes, sizeof(alias_node_t), alias_node_cmp);

      uint32_t i = 0;
      while (i < nnodes) {
         const uint32_t r0 = uf_parent[nodes[i].id];
         if (class_size[r0] < 2) {
            i++;
            continue;
         }

         rt_signal_t *sig = nodes[i].sig;
         const uint32_t start_bit = nodes[i].bit;
         const uint32_t gidx = class_group[r0];
         const uint32_t start_slot = class_slot[r0];
         uint32_t run_len = 1;

         while (i + run_len < nnodes) {
            const alias_node_t *nxt = &(nodes[i + run_len]);
            const uint32_t rn = uf_parent[nxt->id];
            if (nxt->sig != sig
                || nxt->bit != start_bit + run_len
                || class_size[rn] < 2
                || class_group[rn] != gidx
                || class_slot[rn] != start_slot + run_len)
               break;
            run_len++;
         }

         {
            RT_LOCK(sig->lock);
            rt_nexus_t *nx = split_nexus(m, sig, start_bit, run_len);
            for (uint32_t rem = run_len; rem > 0; nx = nx->chain) {
               nx->flags |= NET_F_EFFECTIVE | NET_F_INOUT;
               rem -= nx->width;
            }
            sig->shared.flags &= ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT);
         }

         rt_signal_t *hub = groups.items[gidx].hub;
         x_map_signal(&sig->shared, start_bit, &hub->shared, start_slot,
                      run_len);

         // Forward any SOURCE_ACTIVE listeners (e.g. mixed-language inout
         // converters) from member nexuses onto the hub nexus
         rt_nexus_t *sn = split_nexus(m, sig, start_bit, run_len);
         rt_nexus_t *hn = split_nexus(m, hub, start_slot, run_len);
         for (uint32_t rem = run_len; rem > 0; sn = sn->chain, hn = hn->chain) {
            rt_source_t **pp = &(sn->outputs);
            while (*pp != NULL) {
               rt_source_t *o = *pp;
               if (o->tag == SOURCE_ACTIVE) {
                  *pp = o->chain_output;
                  o->chain_output = hn->outputs;
                  hn->outputs = o;
               }
               else
                  pp = &(o->chain_output);
            }
            rem -= sn->width;
         }

         i += run_len;
      }
   }

   ACLEAR(groups);
   free(class_size);
   free(class_res);
   free(class_kind);
   free(class_init);
   free(class_where);
   free(class_group);
   free(class_slot);
   free(nodes);
   free(uf_parent);

   m->net_aliases_finalized = true;

   // Group mixed-language inout converter pairs that connect the same
   // canonical (VHDL signal bit, Verilog hub bit) so each converter excludes
   // all opposite-direction converters in its parallel group (handles e.g.
   // jmp(A=>s, B=>s) and rings of jumpers unified onto one hub).
   if (m->conv_pair_list.count > 1) {
      const unsigned nc = m->conv_pair_list.count;
      rt_signal_t **hsigs = xmalloc_array(nc, sizeof(rt_signal_t *));
      uint32_t *hbits     = xmalloc_array(nc, sizeof(uint32_t));
      rt_signal_t **vsigs = xmalloc_array(nc, sizeof(rt_signal_t *));
      uint32_t *vbits     = xmalloc_array(nc, sizeof(uint32_t));

      for (unsigned i = 0; i < nc; i++) {
         const rt_conv_pair_t *cp = &(m->conv_pair_list.items[i]);
         hsigs[i] = cp->vhdl_sig;
         hbits[i] = cp->vhdl_off;
         alias_canonicalize_bit(&hsigs[i], &hbits[i]);
         vsigs[i] = cp->vlog_sig;
         vbits[i] = cp->vlog_off;
         alias_canonicalize_bit(&vsigs[i], &vbits[i]);
      }

      for (unsigned i = 0; i < nc; i++) {
         unsigned cnt = 0;
         for (unsigned j = 0; j < nc; j++) {
            if (hsigs[j] == hsigs[i] && hbits[j] == hbits[i]
                && vsigs[j] == vsigs[i] && vbits[j] == vbits[i])
               cnt++;
         }
         if (cnt <= 1)
            continue;

         const rt_conv_pair_t *cpi = &(m->conv_pair_list.items[i]);
         if (m->conv_excl == NULL)
            m->conv_excl = hash_new(16);

         rt_conv_excl_t *ex_in = xmalloc(sizeof(rt_conv_excl_t));
         ex_in->procs = xmalloc_array(cnt, sizeof(rt_proc_t *));
         ex_in->count = 0;

         rt_conv_excl_t *ex_out = xmalloc(sizeof(rt_conv_excl_t));
         ex_out->procs = xmalloc_array(cnt, sizeof(rt_proc_t *));
         ex_out->count = 0;

         for (unsigned j = 0; j < nc; j++) {
            if (hsigs[j] == hsigs[i] && hbits[j] == hbits[i]
                && vsigs[j] == vsigs[i] && vbits[j] == vbits[i]) {
               const rt_conv_pair_t *cpj = &(m->conv_pair_list.items[j]);
               ex_in->procs[ex_in->count++]   = cpj->out_proc;
               ex_out->procs[ex_out->count++] = cpj->in_proc;
            }
         }

         hash_put(m->conv_excl, cpi->in_proc, ex_in);
         hash_put(m->conv_excl, cpi->out_proc, ex_out);
      }

      free(hsigs);
      free(hbits);
      free(vsigs);
      free(vbits);
   }
}

void x_map_const(sig_shared_t *ss, uint32_t offset,
                 const uint8_t *values, uint32_t count, bool event)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("map const %s to %s+%d count %d", fmt_values(values, count),
         istr(tree_ident(s->where)), offset, count);

   rt_model_t *m = get_model();

   if (event && (s->shared.flags & SIG_F_INIT_EVENT) && m->now == 0
       && m->iteration <= 0) {
      const init_event_t ev = { s, offset, count };
      APUSH(m->init_events, ev);
   }

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      const size_t valuesz = n->size * n->width;
      memcpy(nexus_effective(n), values, valuesz);
      memcpy(nexus_initial(n), values, valuesz);

      n->flags |= NET_F_HAS_INITIAL;
      values += valuesz;

      count -= n->width;
      assert(count >= 0);
   }
}

void x_push_scope(tree_t where, int32_t size, rt_scope_kind_t kind)
{
   TRACE("push scope %s size=%d kind=%d", istr(tree_ident(where)), size, kind);

   rt_model_t *m = get_model();
   model_thread_t *thread = model_thread(m);

   ident_t name;
   if (thread->active_scope && thread->active_scope->kind == SCOPE_ARRAY)
      name = ident_sprintf("%s(%d)", istr(thread->active_scope->name),
                           thread->active_scope->children.count);
   else if (thread->active_scope && thread->active_scope->kind == SCOPE_RECORD)
      name = ident_prefix(thread->active_scope->name, tree_ident(where), '.');
   else
      name = tree_ident(where);

   rt_scope_t *s = xcalloc(sizeof(rt_scope_t));
   s->where    = where;
   s->name     = name;
   s->kind     = kind;
   s->parent   = thread->active_scope;
   s->size     = size;
   s->privdata = MPTR_INVALID;

   if (kind != SCOPE_PACKAGE) {
      type_t type = tree_type(where);
      assert(type_is_composite(type));
      if (type_kind(type) == T_SUBTYPE && type_has_resolution(type)
          && tree_kind(type_resolution(type)) != T_ELEM_RESOLUTION)
         s->flags |= SCOPE_F_RESOLVED;
   }
   else {
      scope_init_protect(s, where, NULL);
   }

   thread->active_scope = s;
}

void x_pop_scope(void)
{
   rt_model_t *m = get_model();
   model_thread_t *thread = model_thread(m);

   rt_scope_t *pop = thread->active_scope, *old = pop->parent;

   TRACE("pop scope %s", istr(tree_ident(pop->where)));

   int offset = INT_MAX;
   for (int i = 0; i < pop->children.count; i++)
      offset = MIN(offset, pop->children.items[i]->offset);
   for (int i = 0; i < pop->signals.count; i++)
      offset = MIN(offset, pop->signals.items[i]->offset);
   pop->offset = offset;

   if (pop->kind == SCOPE_ARRAY && !type_const_bounds(tree_type(pop->where))) {
      // The size passed to x_push_scope is that of the array type
      // which is not known before elaboration if its bounds are not
      // constant: use the extent of its elements instead
      unsigned end = offset;
      for (int i = 0; i < pop->children.count; i++) {
         const rt_scope_t *c = pop->children.items[i];
         end = MAX(end, c->offset + c->size);
      }
      for (int i = 0; i < pop->signals.count; i++) {
         const rt_signal_t *s = pop->signals.items[i];
         const rt_nexus_t *n = &(s->nexus);
         for (int j = 0; j < s->n_nexus; j++, n = n->chain)
            end = MAX(end, s->offset + n->offset + n->width * n->size);
      }

      if (end > offset)
         pop->size = end - offset;
   }

   thread->active_scope = old;

   if (pop->kind == SCOPE_PACKAGE)
      pop->parent = m->root;   // Always attach packages to root scope

   APUSH(pop->parent->children, pop);
}

bool x_driving(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("_driving %s offset=%d count=%d",
         istr(tree_ident(s->where)), offset, count);

   int ntotal = 0, ndriving = 0;
   bool found = false;
   rt_model_t *m = get_model();
   rt_proc_t *proc = get_active_proc();
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      if (n->n_sources > 0) {
         rt_source_t *src = find_driver(n, proc);
         if (src != NULL) {
            if (!src->disconnected) ndriving++;
            found = true;
         }
      }

      ntotal++;
      count -= n->width;
      assert(count >= 0);
   }

   if (!found)
      jit_msg(NULL, DIAG_FATAL, "process %s does not contain a driver for %s",
              istr(proc->name), istr(tree_ident(s->where)));

   return ntotal == ndriving;
}

typedef A(const uint8_t *) driver_vals_t;

static void collect_drivers_excl(rt_nexus_t *n, rt_proc_t *const *excl,
                                 uint32_t nexcl, driver_vals_t *vals)
{
   if (n->n_sources == 0)
      return;

   for (rt_source_t *s = &(n->sources); s; s = s->chain_input) {
      switch (s->tag) {
      case SOURCE_DRIVER:
         if (s->disconnected)
            continue;
         else {
            bool skip = false;
            for (uint32_t k = 0; k < nexcl; k++) {
               if (s->u.driver.proc == excl[k]) {
                  skip = true;
                  break;
               }
            }
            if (skip)
               continue;
         }
         APUSH(*vals, value_ptr(n, &(s->u.driver.waveforms.value)));
         break;
      case SOURCE_PORT:
         collect_drivers_excl(s->u.port.input, excl, nexcl, vals);
         break;
      default:
         break;
      }
   }
}

static void *resolve_excluding_proc(rt_model_t *m, rt_signal_t *s,
                                    uint32_t offset, int32_t count,
                                    rt_proc_t *const *excl, uint32_t nexcl)
{
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   uint8_t *result = tlab_alloc(model_thread(m)->tlab,
                                (size_t)count * n->size);
   uint8_t *p = result;

   driver_vals_t vals = AINIT;

   for (; count > 0; n = n->chain) {
      const size_t valuesz = (size_t)n->width * n->size;

      rt_nexus_t *root = n;
      while (root->flags & NET_F_INOUT) {
         rt_nexus_t *up = NULL;
         for (rt_source_t *o = root->outputs; o; o = o->chain_output) {
            if (o->tag == SOURCE_PORT) {
               up = o->u.port.output;
               break;
            }
         }
         if (up == NULL)
            break;
         root = up;
      }

      if (root->flags & NET_F_FORCED) {
         memcpy(p, nexus_effective(root), valuesz);
      }
      else {
         vals.count = 0;
         collect_drivers_excl(root, excl, nexcl, &vals);

         res_memo_t *r = root->signal->resolution;
         if (vals.count == 0) {
            if (m->alias_hubs != NULL
                && hset_contains(m->alias_hubs, root->signal)) {
               memset(p, 0x02 /* ST_Z */, valuesz);
            }
            else if (root->size == 1 && r != NULL && (r->flags & R_MEMO)) {
               // Undriven VHDL std_logic/std_ulogic signal (e.g. open port):
               // contribute 'Z' rather than reading back the excluded
               // out-converter's own driving value.
               memset(p, 4 /* 'Z' */, valuesz);
            }
            else if (root->flags & NET_F_HAS_INITIAL) {
               const uint8_t *init = nexus_initial(root);
               if (!(root->flags & NET_F_R_IDENT) && root->size == 1) {
                  for (size_t j = 0; j < valuesz; j++)
                     p[j] = (init[j] == 0 /* 'U' */) ? 4 /* 'Z' */ : init[j];
               }
               else
                  memcpy(p, init, valuesz);
            }
            else if (root->size == 1 && r != NULL)
               memset(p, 0x02 /* ST_Z */, valuesz);
            else if (root->flags & NET_F_EFFECTIVE)
               memcpy(p, nexus_driving(root), valuesz);
            else
               memcpy(p, nexus_effective(root), valuesz);
         }
         else if (vals.count == 1) {
            if ((root->flags & NET_F_R_IDENT) || r == NULL)
               memcpy(p, vals.items[0], valuesz);
            else if (r->flags & R_MEMO) {
               for (int j = 0; j < root->width; j++)
                  p[j] = r->tab1[vals.items[0][j]];
            }
            else
               memcpy(p, vals.items[0], valuesz);
         }
         else if (r != NULL && (r->flags & R_MEMO)) {
            for (int j = 0; j < root->width; j++) {
               uint8_t acc = r->tab2[vals.items[0][j]][vals.items[1][j]];
               for (unsigned k = 2; k < vals.count; k++)
                  acc = r->tab2[acc][vals.items[k][j]];
               p[j] = acc;
            }
         }
         else if (r != NULL && !(r->flags & (R_BLOB | R_COMPOSITE))) {
            tlab_t res_tlab = jit_null_tlab(m->jit);
            for (int j = 0; j < root->width; j++) {
#define CALL_EXCL_RES_FN(type) do {                                     \
                  type rvals[vals.count];                               \
                  for (unsigned k = 0; k < vals.count; k++)             \
                     rvals[k] = ((const type *)vals.items[k])[j];       \
                  jit_scalar_t rres = { .integer = 0 };                 \
                  if (!jit_try_call_tlab(m->jit, r->closure.handle,     \
                                         &res_tlab, &rres,              \
                                         r->closure.args[0], rvals,     \
                                         vals.count))                   \
                     m->force_stop = true;                              \
                  ((type *)p)[j] = rres.integer;                        \
               } while (0)

               FOR_ALL_SIZES(root->size, CALL_EXCL_RES_FN);
#undef CALL_EXCL_RES_FN
            }
            if (unlikely(res_tlab.mem_dirty))
               m->sv_poll_mem_dirty = true;
         }
         else
            memcpy(p, nexus_effective(root), valuesz);
      }

      p += valuesz;
      count -= n->width;
      assert(count >= 0);
   }

   ACLEAR(vals);
   return result;
}

void *x_driving_value(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   TRACE("driving value %s offset=%d count=%d", istr(tree_ident(s->where)),
         offset, count);

   rt_model_t *m = get_model();
   rt_nexus_t *n = split_nexus(m, s, offset, count);

   rt_proc_t *proc = get_active_proc();
   if (proc->wakeable.reschedule) {   // Called in output conversion
      if (m->conv_excl != NULL) {
         rt_conv_excl_t *ex = hash_get(m->conv_excl, proc);
         if (ex != NULL)
            return resolve_excluding_proc(m, s, offset, count,
                                          ex->procs, ex->count);
      }
      if (m->conv_pairs != NULL) {
         rt_proc_t *paired = hash_get(m->conv_pairs, proc);
         if (paired != NULL)
            return resolve_excluding_proc(m, s, offset, count, &paired, 1);
      }
      if (n->flags & NET_F_EFFECTIVE)
         return nexus_driving(n);
      else
         return nexus_effective(n);
   }

   void *result = tlab_alloc(model_thread(m)->tlab, s->shared.size);

   uint8_t *p = result;
   for (; count > 0; n = n->chain) {
      rt_source_t *src = find_driver(n, proc);
      if (src == NULL)
         jit_msg(NULL, DIAG_FATAL, "process %s does not contain a driver "
                 "for %s", istr(proc->name), istr(tree_ident(s->where)));

      const uint8_t *driving;
      if (n->flags & NET_F_FAST_DRIVER)
         driving = nexus_effective(n);
      else
         driving = value_ptr(n, &(src->u.driver.waveforms.value));

      memcpy(p, driving, n->width * n->size);
      p += n->width * n->size;

      count -= n->width;
      assert(count >= 0);
   }

   return result;
}

void x_disconnect(sig_shared_t *ss, uint32_t offset, int32_t count,
                  int64_t after, int64_t reject)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   TRACE("_disconnect %s+%d len=%d after=%s reject=%s",
         istr(tree_ident(s->where)), offset, count, trace_time(after),
         trace_time(reject));

   rt_proc_t *proc = get_active_proc();

   check_postponed(after, proc);
   check_reject_limit(s, after, reject);

   rt_model_t *m = get_model();
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (; count > 0; n = n->chain) {
      count -= n->width;
      assert(count >= 0);

      sched_disconnect(m, n, after, reject, proc);
   }
}

void x_force(sig_shared_t *ss, uint32_t offset, int32_t count, void *values)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   TRACE("force signal %s+%d value=%s count=%d", istr(tree_ident(s->where)),
         offset, fmt_values(values, count), count);

   rt_proc_t *proc = get_active_proc();
   rt_model_t *m = get_model();

   check_postponed(0, proc);

   force_signal(m, s, values, offset, count);
}

void x_release(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   TRACE("release signal %s+%d count=%d", istr(tree_ident(s->where)),
         offset, count);

   rt_proc_t *proc = get_active_proc();
   rt_model_t *m = get_model();

   check_postponed(0, proc);

   release_signal(m, s, offset, count);
}

void x_deposit_signal(sig_shared_t *ss, uint32_t offset, int32_t count,
                      void *values)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   rt_model_t *m = get_model();

   if (unlikely(ss->flags & SIG_F_ISLAND)
       && rt_island_put_bytes(m, s, values, offset, count, false))
      return;

   deposit_signal(m, s, values, offset, count);
}

void x_sched_deposit(sig_shared_t *ss, uint32_t offset, int32_t count,
                     void *values, int64_t after)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   rt_model_t *m = get_model();

   if (unlikely(ss->flags & SIG_F_ISLAND))
      rt_island_on_ext_deposit(m, s);

   sched_deposit(m, s, values, offset, count, after, true);
}

static void put_driver_proc(rt_model_t *m, rt_proc_t *proc, rt_signal_t *s,
                            uint32_t offset, int32_t count, const void *values);

__attribute__((noinline))
static void put_driver_held(rt_model_t *m, rt_signal_t *s, rt_proc_t *proc,
                            uint32_t offset, int32_t count,
                            const uint8_t *values)
{
   // A value put on a net from VPI overrides its resolved value until one
   // of the drivers of the net changes value, when the net is evaluated
   // again from its drivers (IEEE 1800-2017 38.34): a driver that runs
   // again with the value it had keeps the value put, one that changes
   // value gives every element of the net the value of its drivers, also
   // the elements other drivers give a value
   const size_t elemsz = s->nexus.size;

   bool changed = false;
   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (int32_t pos = 0; pos < count && !changed; n = n->chain) {
      rt_source_t *d = find_driver(n, proc);
      assert(d != NULL);

      // A pending transaction is replaced, as by put_driver
      const uint8_t *old = value_ptr(n, &(d->u.driver.waveforms.value));
      changed = d->u.driver.waveforms.next != NULL
         || !cmp_bytes(old, values + pos * elemsz, n->width * elemsz);
      pos += n->width;
   }

   if (!changed)
      return;

   assert(!m->held_put);
   m->held_put = true;
   put_driver_proc(m, proc, s, offset, count, values);
   m->held_put = false;

   // The other elements of the net take the value of their drivers once
   // the processes of this delta cycle ran, so that a driver which changes
   // value in the same cycle is seen with its new value, as in the RTL
   // islands (island_hold_eval) and svsim (svsim_vhold_flush)
   const bool hosted = !!(s->shared.flags & (SIG_F_ISLAND | SIG_F_SVSIM));
   n = &(s->nexus);
   for (int i = 0; i < s->n_nexus; i++, n = n->chain) {
      if (n->n_sources > 0 || !hosted) {
         defer_driving_update(m, n);
         m->quiet.next_is_delta = true;
      }
   }
}

static void put_driver_proc(rt_model_t *m, rt_proc_t *proc, rt_signal_t *s,
                            uint32_t offset, int32_t count, const void *values)
{
   if (unlikely(s->shared.flags & SIG_F_VPI_HELD) && !m->held_put) {
      put_driver_held(m, s, proc, offset, count, values);
      return;
   }

   if ((s->shared.flags & SIG_F_INIT_EVENT) && m->now == 0
       && m->iteration <= 0) {
      const init_event_t ev = { s, offset, count };
      APUSH(m->init_events, ev);
   }

   const bool is_paired_conv = proc != NULL && proc->wakeable.reschedule
      && m->conv_pairs != NULL && hash_get(m->conv_pairs, proc) != NULL;

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   const char *vptr = values;
   uint32_t cur_off = offset;
   for (; count > 0; ) {
      rt_source_t *d = find_driver(n, proc);
      assert(d != NULL);

      const uint32_t elemsz = n->size;
      if ((is_paired_conv || (n->flags & NET_F_EFFECTIVE))
          && !d->disconnected && d->u.driver.waveforms.next == NULL) {
         const uint8_t *old = value_ptr(n, &d->u.driver.waveforms.value);
         const size_t nbytes = (size_t)elemsz * n->width;
         if (cmp_bytes(old, vptr, nbytes)) {
            const uint32_t w = n->width;
            count -= w;
            assert(count >= 0);
            cur_off += w;
            vptr += nbytes;
            n = n->chain;
            continue;
         }

         if (n->width > 1 && (n->flags & NET_F_EFFECTIVE)
             && !cmp_bytes(nexus_effective(n), old, nbytes)) {
            const bool eq0 = cmp_bytes(old, vptr, elemsz);
            uint32_t run = 1;
            while (run < n->width
                   && cmp_bytes(old + run * elemsz, vptr + run * elemsz,
                                elemsz) == eq0)
               run++;

            if (run < n->width) {
               n = split_nexus(m, s, cur_off, run);
               d = find_driver(n, proc);
               assert(d != NULL);
            }

            if (eq0) {
               const uint32_t w = n->width;
               count -= w;
               assert(count >= 0);
               cur_off += w;
               vptr += (size_t)elemsz * w;
               n = n->chain;
               continue;
            }
         }
      }

      const uint32_t w = n->width;
      count -= w;
      assert(count >= 0);
      cur_off += w;

      // Delete any pending transactions
      for (waveform_t *it = d->u.driver.waveforms.next, *tmp = it;
           it != NULL; it = tmp) {
         tmp = it->next;
         if (!waveform_is_null(it))
            free_value(n, it->value);
         free_waveform(m, it);
      }
      d->u.driver.waveforms.next = NULL;

      copy_value_ptr(n, &d->u.driver.waveforms.value, vptr);

      d->u.driver.waveforms.when = m->now;
      n->active_delta = m->iteration;

      calculate_driving_value(m, n);

      // The effective value is updated in the next delta cycle
      if (n->flags & NET_F_EFFECTIVE)
         m->quiet.next_is_delta = true;

      for (rt_source_t *o = n->outputs; o; o = o->chain_output) {
         switch (o->tag) {
         case SOURCE_PORT:
            defer_driving_update(m, o->u.port.output);
            m->quiet.next_is_delta = true;
            break;
         case SOURCE_ACTIVE:
            wakeup_one(m, o->u.wakeable);
            break;
         default:
            should_not_reach_here();
         }
      }

      vptr += elemsz * w;
      n = n->chain;
   }
}

void x_put_driver(sig_shared_t *ss, uint32_t offset, int32_t count,
                  void *values)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   TRACE("put driver %s+%d value=%s count=%d", istr(tree_ident(s->where)),
         offset, fmt_values(values, count * s->nexus.size), count);

   rt_proc_t *proc = get_active_proc();
   rt_model_t *m = get_model();

   put_driver_proc(m, proc, s, offset, count, values);
}

sig_shared_t *x_init_packed(int64_t width, uint64_t abits, uint64_t bbits,
                            uint32_t flags, tree_t where, int32_t offset)
{
   rt_model_t *m = get_model();

   assert(width >= 1 && width <= INT32_MAX);
   const uint32_t w = (uint32_t)width;
   const int nwords = (w + 63) / 64;
   const bool is4 = !!(flags & SIG_F_PACKED4);
   const size_t snapsz = (is4 ? 2 : 1) * (size_t)nwords * sizeof(uint64_t);
   const size_t datasz = MAX(3 * snapsz, 8);

   rt_signal_t *s = static_alloc(m, sizeof(rt_signal_t) + datasz);
   setup_signal(m, s, where, 1, MIN(snapsz, 255U), flags, offset);
   s->bit_width = w;
   s->shared.size = (uint32_t)snapsz;
   if (w <= 64 && !(s->nexus.flags & (NET_F_FORCED | NET_F_EFFECTIVE)))
      s->shared.flags |= SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT;

   uint64_t *eff_a = (uint64_t *)s->shared.data;
   uint64_t *drv_a = (uint64_t *)(s->shared.data + 2 * snapsz);
   const uint64_t top_mask = packed_top_mask(w);

   if (w <= 64) {
      const uint64_t na = abits & top_mask;
      eff_a[0] = drv_a[0] = na;
      if (is4) {
         uint64_t *eff_b = eff_a + 1;
         uint64_t *drv_b = drv_a + 1;
         const uint64_t nb = bbits & top_mask;
         eff_b[0] = drv_b[0] = nb;
      }
   }
   else {
      const uint64_t *sa = (const uint64_t *)(uintptr_t)abits;
      memcpy(eff_a, sa, (size_t)nwords * sizeof(uint64_t));
      eff_a[nwords - 1] &= top_mask;
      memcpy(drv_a, eff_a, (size_t)nwords * sizeof(uint64_t));
      if (is4) {
         uint64_t *eff_b = eff_a + nwords;
         uint64_t *drv_b = drv_a + nwords;
         const uint64_t *sb = (const uint64_t *)(uintptr_t)bbits;
         if (sb != NULL) {
            memcpy(eff_b, sb, (size_t)nwords * sizeof(uint64_t));
            eff_b[nwords - 1] &= top_mask;
            memcpy(drv_b, eff_b, (size_t)nwords * sizeof(uint64_t));
         }
      }
   }

   return &(s->shared);
}

void x_deposit_packed(sig_shared_t *ss, uint32_t offset, int32_t count,
                      uint64_t abits, uint64_t bbits, uint32_t src_flags)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);
   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_ISLAND)
       && rt_island_put_packed(m, s, offset, count, abits, bbits, src_flags,
                               false))
      return;
   deposit_packed_apply(m, s, offset, count, abits, bbits,
                        src_flags, true, true);
}

void x_sched_deposit_packed(sig_shared_t *ss, uint32_t offset, int32_t count,
                            uint64_t abits, uint64_t bbits, uint32_t src_flags,
                            int64_t after)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);
   sched_deposit_packed(get_model(), s, offset, count, abits, bbits,
                        src_flags, after, true);
}

void x_put_driver_packed(sig_shared_t *ss, uint32_t offset, int32_t count,
                         uint64_t abits, uint64_t bbits, uint32_t src_flags)
{
   if (count == 0)
      return;

   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   rt_model_t *m = get_model();
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(m, s);
   if ((ss->flags & SIG_F_INIT_EVENT) && m->now == 0 && m->iteration <= 0) {
      const init_event_t ev = { s, offset, count };
      APUSH(m->init_events, ev);
   }

   ss->flags |= SIG_F_PACKED_DRIVEN;

   const uint32_t width = s->bit_width;
   const int nwords = (width + 63) / 64;
   const bool is4 = !!(ss->flags & SIG_F_PACKED4);
   uint64_t *drv_a = (uint64_t *)(s->shared.data + 2 * s->shared.size);
   uint64_t *drv_b = is4 ? drv_a + nwords : NULL;

   const uint64_t *src_a = (src_flags & PACK_SRC_SCALAR)
      ? &abits : (const uint64_t *)(uintptr_t)abits;
   const uint64_t *src_b = (src_flags & PACK_SRC_VEC2) ? NULL
      : ((src_flags & PACK_SRC_SCALAR)
         ? &bbits : (const uint64_t *)(uintptr_t)bbits);
   packed_rmw_range(drv_a, drv_b, width, offset, count, src_a, src_b, NULL);
   drv_a[nwords - 1] &= packed_top_mask(width);
   if (drv_b != NULL)
      drv_b[nwords - 1] &= packed_top_mask(width);

   deposit_packed_apply(m, s, offset, count, abits, bbits, src_flags,
                        true, false);
}

void x_force_packed(sig_shared_t *ss, uint32_t offset, int32_t count,
                    uint64_t abits, uint64_t bbits, uint32_t src_flags)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   RT_LOCK(s->lock);

   rt_proc_t *proc = get_active_proc();
   check_postponed(0, proc);

   force_packed(get_model(), s, offset, count, abits, bbits, src_flags);
}

void x_resolve_signal(sig_shared_t *ss, ffi_closure_t *closure, int32_t nlits,
                      int32_t flags)
{
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   TRACE("resolve signal %pi", tree_ident(s->where));

   rt_model_t *m = get_model();
   const bool replaced = s->resolution != NULL;
   s->resolution = memo_resolution_fn(m, s, closure, nlits, flags);

   // Copy R_IDENT into the nexus flags to avoid rt_resolve_nexus_fast
   // having to dereference the resolution pointer in the common case
   if (s->resolution->flags & R_IDENT) {
      s->shared.flags |= NET_F_R_IDENT;

      rt_nexus_t *n = &(s->nexus);
      for (int i = 0; i < s->n_nexus; i++, n = n->chain)
         n->flags |= NET_F_R_IDENT;
   }
   else if (replaced && (s->shared.flags & NET_F_R_IDENT)) {
      s->shared.flags &= ~NET_F_R_IDENT;

      rt_nexus_t *n = &(s->nexus);
      for (int i = 0; i < s->n_nexus; i++, n = n->chain)
         n->flags &= ~NET_F_R_IDENT;
   }
}

void x_process_init(const ffi_closure_t *closure, tree_t where)
{
   rt_model_t *m = get_model();

   TRACE("init process %pi", jit_get_name(m->jit, closure->handle));

   rt_scope_t *s = model_thread(m)->active_scope;
   assert(s != NULL);
   assert(s->kind == SCOPE_INSTANCE);

   LOCAL_TEXT_BUF tb = tb_new();
   get_path_name(s, tb);

   rt_proc_t *p = xcalloc_flex(sizeof(rt_proc_t), closure->nargs - 1,
                               sizeof(jit_scalar_t));

   p->where    = where;
   p->scope    = s;
   p->privdata = mptr_new(m->mspace, "process privdata");

   ffi_copy_closure(&p->closure, closure);

   p->wakeable.kind      = W_PROC;
   p->wakeable.pending   = false;
   p->wakeable.postponed = false;
   p->wakeable.delayed   = false;

   setup_process(m, p, tb_get(tb));

   APUSH(s->procs, p);
}

void x_pair_inout_conv(sig_shared_t *vhdl_ss, uint32_t vhdl_off,
                       sig_shared_t *vlog_ss, uint32_t vlog_off,
                       uint32_t count)
{
   rt_model_t *m = get_model();
   rt_scope_t *s = model_thread(m)->active_scope;
   assert(s != NULL && s->procs.count >= 2);

   rt_proc_t *in_proc  = s->procs.items[s->procs.count - 2];
   rt_proc_t *out_proc = s->procs.items[s->procs.count - 1];
   assert(in_proc->wakeable.reschedule && out_proc->wakeable.reschedule);

   if (m->conv_pairs == NULL)
      m->conv_pairs = hash_new(16);
   hash_put(m->conv_pairs, in_proc, out_proc);
   hash_put(m->conv_pairs, out_proc, in_proc);

   const rt_conv_pair_t cp = {
      .in_proc  = in_proc,
      .out_proc = out_proc,
      .vhdl_sig = container_of(vhdl_ss, rt_signal_t, shared),
      .vhdl_off = vhdl_off,
      .vlog_sig = container_of(vlog_ss, rt_signal_t, shared),
      .vlog_off = vlog_off,
      .count    = count,
   };
   APUSH(m->conv_pair_list, cp);
}

typedef struct _sv_group sv_group_t;

struct _sv_group {
   int         refs;         // Reference count (parent + forked child tasks)
   int         live;         // Children still running
   int         subtree_live; // Live non-detached tasks in this group's subtree
   int         finished;     // Children that ran to completion
   bool        ended;       // Parent has finished with this group
   bool        detached;    // Ignored by disable fork / wait fork (clocking drives)
   int64_t     name_label;  // Hash of named fork label, or 0
   int         nblocks;     // Enclosing named begin/fork block labels
   int64_t    *block_labels;
   rt_proc_t  *waiter;
   sv_task_t  *parent;      // Task that forked the children
   sv_group_t *parent_prev; // Intrusive list on parent->first_group
   sv_group_t *parent_next;
   int         all_idx;     // Index in sv_all_groups, or -1
   int         named_idx;   // Index in sv_named_groups, or -1
};

typedef struct {
   rt_scope_t *scope;
   int64_t     label;
   sv_group_t *group;
} sv_named_t;

static A(sv_named_t) sv_named_groups = AINIT;
static A(sv_group_t *) sv_all_groups = AINIT;

static void sv_task_group_unlink(sv_group_t *g);

static void sv_all_groups_add(sv_group_t *g)
{
   assert(g->all_idx == -1);
   g->all_idx = sv_all_groups.count;
   APUSH(sv_all_groups, g);
}

static void sv_all_groups_remove(sv_group_t *g)
{
   if (g->all_idx < 0)
      return;

   assert(g->all_idx < sv_all_groups.count);
   assert(sv_all_groups.items[g->all_idx] == g);

   const int idx = g->all_idx;
   sv_group_t *last = sv_all_groups.items[--sv_all_groups.count];
   if (idx < sv_all_groups.count) {
      sv_all_groups.items[idx] = last;
      last->all_idx = idx;
   }
   g->all_idx = -1;
}

static void sv_named_groups_add(sv_group_t *g, rt_scope_t *scope, int64_t label)
{
   assert(g->named_idx == -1);
   g->named_idx = sv_named_groups.count;
   const sv_named_t n = { scope, label, g };
   APUSH(sv_named_groups, n);
}

static void sv_named_groups_remove(sv_group_t *g)
{
   if (g->named_idx < 0)
      return;

   assert(g->named_idx < sv_named_groups.count);
   assert(sv_named_groups.items[g->named_idx].group == g);

   const int idx = g->named_idx;
   const sv_named_t last = sv_named_groups.items[--sv_named_groups.count];
   if (idx < sv_named_groups.count) {
      sv_named_groups.items[idx] = last;
      last.group->named_idx = idx;
   }
   g->named_idx = -1;
}

static void sv_group_deactivate(sv_group_t *g)
{
   g->waiter = NULL;
   sv_named_groups_remove(g);
   sv_task_group_unlink(g);
}

static void sv_groups_free(void)
{
   // Forked children can still be running when the simulation ends
   for (int i = 0; i < sv_all_groups.count; i++) {
      free(sv_all_groups.items[i]->block_labels);
      free(sv_all_groups.items[i]);
   }

   ACLEAR(sv_all_groups);
   ACLEAR(sv_named_groups);
}

static void sv_group_free(sv_group_t *g)
{
   sv_group_deactivate(g);
   sv_all_groups_remove(g);

   free(g->block_labels);
   free(g);
}

static void sv_group_unref(sv_group_t *g)
{
   assert(g->refs > 0);
   if (--g->refs == 0)
      sv_group_free(g);
}

typedef struct _sv_wait_order {
   struct _sv_wait_order *next;
   rt_proc_t             *proc;
   void                 **events;
   unsigned               nevents;
   unsigned               cap;
   unsigned               pos;
   int8_t                 state;   // 0 = waiting, 1 = passed, -1 = failed
   bool                   started;
   bool                   active;
} sv_wait_order_t;

static sv_wait_order_t *sv_wait_orders = NULL;

static void sv_wait_order_free(sv_task_t *t);

struct _sv_task {
   rt_proc_t       *proc;
   struct _sv_task *parent;
   struct _sv_task *first_child;
   struct _sv_task *next_sibling;
   struct _sv_task *prev_sibling;
   sv_group_t      *group;
   sv_group_t      *first_group;
   int64_t          block_label;   // Named block this process executes
   int              live_children;
   rt_proc_t       *waiter;        // Blocked in wait fork
   mptr_t           frame;
   bool             done;
   bool             detached;      // Clocking drive process ignored by disable/wait fork
   unsigned         handle;        // Identifier given out by process::self
   void            *wait_event;    // Event or queue it is blocked on
   sv_wait_order_t *wait_order;    // Active wait_order state
   int64_t         *wait_count;    // Blocked getters of a mailbox it is in
   int64_t         *sem_serving;   // Semaphore queue it holds a ticket in
   int64_t         *sem_wanted;    // Keys wanted by the oldest request
   void            *sem_event;     // Event of that semaphore
   int64_t          sem_ticket;    // Its place in the queue
   bool             killed;
   int64_t          disabled;      // Label of block disabled by a child
   uint32_t         runs;          // Times resumed since it was created
   uint32_t         dseq;          // Deferred assertion evaluations so far
   uint32_t         pending_defers; // Pending deferred assertions for this task
   struct {
      int64_t  label;
      uint32_t seq;
   }               *dis;           // Scopes disabled and when
   unsigned         ndis, maxdis;
   int64_t          marks[8];      // Blocks around the wait it is suspended in
   unsigned         nmarks;
   bool             marked;
   bool             listed;        // On the list of processes with marks
   bool             suspended;     // Stopped by process::suspend
   bool             missed;        // A wake up arrived while suspended
   rt_proc_t      **awaiters;      // Blocked in process::await
   unsigned         nawaiters;
   void          ***regs;           // Events the process is waiting on
   unsigned         nregs;
   uint64_t         rng;            // Random stream, zero if not seeded
};

static A(sv_task_t *) sv_marked_tasks = AINIT;

static bool sv_task_is_suspended(const rt_proc_t *p)
{
   return p->task != NULL && p->task->suspended;
}

static bool sv_task_has_pending_defers(const rt_proc_t *p)
{
   return p->task != NULL && p->task->pending_defers > 0;
}

static bool sv_task_hold(rt_proc_t *p)
{
   // A wake up of a process suspended by process::suspend is remembered

   sv_task_t *t = p->task;
   if (t == NULL || !t->suspended)
      return false;

   t->missed = true;
   return true;
}

static void sv_task_group_link(sv_task_t *parent, sv_group_t *g)
{
   assert(g->parent == NULL);
   assert(g->parent_prev == NULL && g->parent_next == NULL);

   g->parent = parent;
   g->parent_prev = NULL;
   g->parent_next = parent->first_group;
   if (parent->first_group != NULL)
      parent->first_group->parent_prev = g;
   parent->first_group = g;
}

static void sv_task_group_unlink(sv_group_t *g)
{
   sv_task_t *parent = g->parent;
   if (parent == NULL)
      return;

   if (g->parent_prev != NULL)
      g->parent_prev->parent_next = g->parent_next;
   else {
      assert(parent->first_group == g);
      parent->first_group = g->parent_next;
   }

   if (g->parent_next != NULL)
      g->parent_next->parent_prev = g->parent_prev;

   g->parent = NULL;
   g->parent_prev = NULL;
   g->parent_next = NULL;
}

static void sv_task_detach_groups(sv_task_t *t)
{
   while (t->first_group != NULL) {
      sv_group_t *g = t->first_group;
      sv_group_deactivate(g);

      if (!g->ended) {
         g->ended = true;
         sv_group_unref(g);
      }
   }
}

static void sv_task_destroy(rt_model_t *m, rt_proc_t *p)
{
   sv_task_t *t = p->task;

   sv_task_detach_groups(t);
   if (t->group != NULL) {
      sv_group_unref(t->group);
      t->group = NULL;
   }
   sv_wait_order_free(t);

   if (t->suspended) {
      t->suspended = false;
      sv_suspended_tasks--;
   }

   if (t->pending_defers > 0) {
      sv_pending_defers -= t->pending_defers;
      t->pending_defers = 0;
   }

   if (t->listed) {
      for (unsigned i = 0; i < sv_marked_tasks.count; i++) {
         if (sv_marked_tasks.items[i] == t) {
            sv_marked_tasks.items[i] =
               sv_marked_tasks.items[--sv_marked_tasks.count];
            break;
         }
      }
   }

   if (t->frame != NULL)
      mptr_free(m->mspace, &t->frame);

   free(t->awaiters);
   free(t->regs);
   free(t->dis);
   free(t);
   p->task = NULL;
}

#define SV_MAX_REGS 64

static void sv_task_note_run(rt_proc_t *p)
{
   p->task->runs++;
   p->task->marked = false;
}

static void sv_task_note_skipped_poll(rt_proc_t *p)
{
   // The process is still suspended in the same wait so the named blocks
   // around it that it recorded remain valid
   p->task->runs++;
}

static void sv_task_note_reg(rt_proc_t *p, void **pending)
{
   // A forked process which is killed must not stay on the list of a
   // signal that may never change

   sv_task_t *t = p->task;
   if (t == NULL || !p->wakeable.forked || t->nregs >= SV_MAX_REGS)
      return;

   if (t->regs == NULL)
      t->regs = xmalloc_array(SV_MAX_REGS, sizeof(void **));

   t->regs[t->nregs++] = pending;
}

static void sv_task_drop_reg(rt_proc_t *p, void **pending)
{
   sv_task_t *t = p->task;
   if (t == NULL)
      return;

   for (unsigned i = t->nregs; i > 0; i--) {
      if (t->regs[i - 1] == pending) {
         t->regs[i - 1] = t->regs[--t->nregs];
         return;
      }
   }
}

static bool sv_proc_finished(const rt_proc_t *proc)
{
   return proc->task != NULL && proc->task->done;
}

static sv_task_t *sv_task_for(rt_proc_t *proc)
{
   if (proc->task == NULL) {
      proc->task = xcalloc(sizeof(sv_task_t));
      proc->task->proc = proc;
   }

   return proc->task;
}

static sv_handle_t *sv_process_handle(void *arg);

static uint64_t sv_rng_mix(uint64_t *x)
{
   uint64_t z = (*x += UINT64_C(0x9e3779b97f4a7c15));
   z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
   z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
   return z ^ (z >> 31);
}

static uint64_t sv_rng_child(sv_task_t *parent)
{
   // A process created by a seeded process takes its seed from the stream
   // of the parent (IEEE 1800-2017 18.14.2); otherwise both use the
   // default streams

   if (parent->rng == 0)
      return 0;

   uint64_t next = sv_rng_mix(&(parent->rng));
   return next | 1;
}

static sv_task_t *sv_rng_active(void)
{
   rt_proc_t *proc = get_active_proc();
   return proc != NULL ? proc->task : NULL;
}

bool model_rng_draw(uint64_t *r)
{
   // Takes the next value of the random stream of the running process
   // if it has been seeded

   sv_task_t *t = sv_rng_active();
   if (t == NULL || t->rng == 0)
      return false;

   *r = sv_rng_mix(&(t->rng));
   return true;
}

int64_t x_sv_rng_get(void)
{
   sv_task_t *t = sv_rng_active();
   return t != NULL ? (int64_t)t->rng : 0;
}

void x_sv_rng_set(int64_t state)
{
   // Only a process which has a stream keeps the state a call leaves

   sv_task_t *t = sv_rng_active();
   if (t != NULL && t->rng != 0 && state != 0)
      t->rng = state;
}

int64_t x_sv_rng_new(void)
{
   // The seed of an object comes from the stream of the process that
   // creates it (18.14.1)

   uint64_t r;
   return model_rng_draw(&r) ? (int64_t)(r | 1) : 0;
}

void x_sv_rng_seed(void *arg, int64_t seed)
{
   sv_task_t *t = sv_process_handle(arg)->task;
   if (t != NULL) {
      uint64_t x = seed;
      t->rng = sv_rng_mix(&x) | 1;
   }
}

static uint64_t sv_rng_fresh(void)
{
   // A stream for a process that is asked for its state before it has
   // one: the same on every run

   static uint64_t counter = 0;
   if (counter == 0)
      counter = opt_verilog_seed() * UINT64_C(0x2545f4914f6cdd1d) + 1;

   return sv_rng_mix(&counter) | 1;
}

int64_t x_sv_rng_fresh(void)
{
   return (int64_t)sv_rng_fresh();
}

int64_t x_sv_rng_state(void *arg)
{
   // The state of a process which has not been seeded cannot be restored
   // so it takes a stream now

   sv_task_t *t = sv_process_handle(arg)->task;
   if (t == NULL)
      return 0;
   else if (t->rng == 0)
      t->rng = sv_rng_fresh();

   return (int64_t)t->rng;
}

void x_sv_rng_restore(void *arg, int64_t state)
{
   sv_task_t *t = sv_process_handle(arg)->task;
   if (t != NULL && state != 0)
      t->rng = state;
}

typedef struct _sv_waiter {
   struct _sv_waiter *next;
   rt_proc_t         *proc;
} sv_waiter_t;

static hash_t *sv_events = NULL;

static void sv_wait_order_free(sv_task_t *t)
{
   sv_wait_order_t *wo = t->wait_order;
   if (wo == NULL)
      return;

   if (wo->active) {
      for (sv_wait_order_t **link = &sv_wait_orders; *link != NULL;
           link = &((*link)->next)) {
         if (*link == wo) {
            *link = wo->next;
            break;
         }
      }
      wo->active = false;
      proc_unpin(&(t->proc->wakeable));
   }

   free(wo->events);
   free(wo);
   t->wait_order = NULL;
}

static void sv_event_forget(rt_proc_t *proc, void *event)
{
   // Removes a process that was stopped while blocked on an event

   if (event == NULL || sv_events == NULL)
      return;

   sv_waiter_t *head = hash_get(sv_events, event);
   for (sv_waiter_t **link = &head; *link != NULL; link = &((*link)->next)) {
      sv_waiter_t *w = *link;
      if (w->proc == proc) {
         *link = w->next;
         proc_unpin(&(proc->wakeable));
         free(w);
         break;
      }
   }

   hash_put(sv_events, event, head);
}

void x_sv_queue_wait(void *event)
{
   // The caller suspends with no other wake up scheduled.  Processes
   // waiting for an event, and blocked requests of a semaphore or a
   // mailbox, are served in the order they began to wait

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   if (event == NULL) {
      note_wait(get_model(), proc);
      return;
   }

   if (sv_events == NULL)
      sv_events = hash_new(64);

   TRACE("process %s queues for %p", istr(proc->name), event);

   note_wait(get_model(), proc);

   sv_waiter_t *w = xmalloc(sizeof(sv_waiter_t));
   w->proc = proc;
   w->next = NULL;
   proc_pin(&(proc->wakeable));
   sv_task_for(proc)->wait_event = event;

   sv_waiter_t *head = hash_get(sv_events, event);
   if (head == NULL)
      hash_put(sv_events, event, w);
   else {
      while (head->next != NULL)
         head = head->next;
      head->next = w;
   }
}

void x_sv_event_wait(void *event)
{
   x_sv_queue_wait(event);
}

void x_sv_mailbox_wait(void *event, int64_t *count)
{
   // A get of a mailbox counts itself among the waiting getters, which a
   // message put meanwhile is kept for, until it takes a message: if the
   // process is killed before that the count must be given back

   x_sv_queue_wait(event);

   rt_proc_t *proc = get_active_proc();
   sv_task_for(proc)->wait_count = count;
}

static bool sv_task_has_mark(const sv_task_t *t, int64_t label);

void x_sv_mailbox_resumed(void)
{
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL || proc->task == NULL)
      return;

   sv_task_t *t = proc->task;
   if (t->wait_count == NULL)
      return;
   else if (t->disabled != 0 && sv_task_has_mark(t, t->disabled))
      (*t->wait_count)--;
   t->wait_count = NULL;
}

typedef struct {
   int64_t  *tickets;
   unsigned  count;
   unsigned  max;
} sv_sem_skip_t;

static hash_t *sv_sem_skips = NULL;   // Tickets given up, by semaphore

static void sv_sem_skip_free(void)
{
   if (sv_sem_skips == NULL)
      return;

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(sv_sem_skips, &it, &key, &value); ) {
      sv_sem_skip_t *s = value;
      if (s != NULL) {
         free(s->tickets);
         free(s);
      }
   }

   hash_free(sv_sem_skips);
   sv_sem_skips = NULL;
}

void x_sv_sem_served(int64_t *serving)
{
   // The oldest blocked request of a semaphore has its keys or was
   // stopped: the next one which still waits is served, passing over the
   // tickets of requests that were stopped while they waited

   (*serving)++;

   sv_sem_skip_t *s =
      sv_sem_skips != NULL ? hash_get(sv_sem_skips, serving) : NULL;
   if (s == NULL)
      return;

   for (unsigned i = 0; i < s->count; ) {
      if (s->tickets[i] == *serving) {
         s->tickets[i] = s->tickets[--s->count];
         (*serving)++;
         i = 0;
      }
      else
         i++;
   }

   if (s->count == 0) {
      free(s->tickets);
      free(s);
      hash_delete(sv_sem_skips, serving);
   }
}

static void sv_sem_forget(sv_task_t *t)
{
   // A process stopped while it waited in get of a semaphore gives up its
   // place in the queue so the requests behind it are served

   int64_t *serving = t->sem_serving;
   t->sem_serving = NULL;

   if (*serving == t->sem_ticket) {
      *(t->sem_wanted) = 0;
      x_sv_sem_served(serving);
      x_sv_event_trigger(t->sem_event);   // The next one may proceed
   }
   else {
      if (sv_sem_skips == NULL)
         sv_sem_skips = hash_new(16);

      sv_sem_skip_t *s = hash_get(sv_sem_skips, serving);
      if (s == NULL) {
         s = xcalloc(sizeof(sv_sem_skip_t));
         hash_put(sv_sem_skips, serving, s);
      }

      if (s->count == s->max) {
         s->max = MAX(4, s->max * 2);
         s->tickets = xrealloc_array(s->tickets, s->max, sizeof(int64_t));
      }

      s->tickets[s->count++] = t->sem_ticket;
   }
}

void x_sv_sem_wait(void *event, int64_t *serving, int64_t *wanted,
                   int64_t ticket)
{
   // A get of a semaphore waits for its turn with a ticket: if the
   // process is stopped before it gets its keys the ticket is given up

   x_sv_queue_wait(event);

   sv_task_t *t = sv_task_for(get_active_proc());
   t->sem_serving = serving;
   t->sem_wanted = wanted;
   t->sem_event = event;
   t->sem_ticket = ticket;
}

static int sv_programs = 0;   // Program initial blocks that have started

static void async_sv_program_check(rt_model_t *m, void *arg)
{
   // The simulation ends when every program has completed unless a program
   // started later in the time step

   if (sv_programs == 0 && !m->finished) {
      notef("implicit $finish from program");
      model_finish(m);
      model_stop(m);
   }
}

int64_t x_sv_program_begin(void)
{
   // Returns non-zero if the caller must suspend until the Reactive region

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   sv_programs++;

   if (proc->wakeable.reactive)
      return 0;

   proc->wakeable.reactive = true;
   procq_do(get_model(), &proc->wakeable, async_run_process, proc);
   return 1;
}

int64_t x_sv_reactive_yield(void)
{
   // The first call returns non-zero and the process runs again in the
   // Reactive region.  The next call restores its normal behaviour.

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   if (proc->wakeable.reactive) {
      proc->wakeable.reactive = false;
      return 0;
   }

   proc->wakeable.reactive = true;
   procq_do(get_model(), &proc->wakeable, async_run_process, proc);
   return 1;
}

int64_t x_sv_sva_yield(void)
{
   // As x_sv_reactive_yield but the action blocks of assertions in the
   // Reactive region run in the order the assertions appear

   rt_proc_t *proc = get_active_proc();
   if (proc != NULL && !proc->wakeable.reactive)
      proc->wait_seq = proc->create_seq;

   return x_sv_reactive_yield();
}

int64_t x_sv_sva_observed_yield(void)
{
   // Defer concurrent assertion evaluation to the Observed region (after all
   // active/NBA deltas settle and before Reactive/Postponed), in assertion
   // creation order.

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL || proc->wakeable.reactive)
      return 0;

   if (proc->wakeable.observed) {
      proc->wakeable.observed = false;
      return 0;
   }

   proc->wait_seq = proc->create_seq;
   proc->wakeable.observed = true;
   procq_do(get_model(), &proc->wakeable, async_run_process, proc);
   return 1;
}

static void rt_checker_verify_ccone_kernel(rt_model_t *m, const sva_t *sva,
                                           rt_proc_t *proc, uint64_t leaves,
                                           int disable);

static void rt_checker_verify_kernel_sva(rt_model_t *m, sva_t *sva,
                                         uint64_t leaves, int disable)
{
   if (m == NULL || !m->checker_verify || m->sva_verify == NULL || sva == NULL)
      return;

   rt_sva_verify_t *v = hash_get(m->sva_verify, sva);
   if (v == NULL)
      return;

   rt_sva_tick_rec_t rec = { .leaves = leaves, .disable = disable };
   APUSH(v->kernel, rec);
   if (!v->in_active) {
      v->in_active = true;
      APUSH(m->sva_verify_active, sva);
   }
}

void rt_checker_verify_register_sva(rt_model_t *m, void *sva_ptr,
                                    bool disable_in_engine)
{
   if (m == NULL || !m->checker_verify || sva_ptr == NULL)
      return;

   sva_t *sva = sva_ptr;
   if (m->sva_verify == NULL)
      m->sva_verify = hash_new(64);

   rt_sva_verify_t *v = hash_get(m->sva_verify, sva);
   if (v == NULL) {
      v = xcalloc(sizeof(rt_sva_verify_t));
      v->sva = sva;
      v->disable_in_engine = disable_in_engine;
      hash_put(m->sva_verify, sva, v);
   }
}

void rt_checker_verify_engine_sva(rt_model_t *m, void *sva_ptr, uint64_t leaves,
                                  int disable, bool quiet_skipped,
                                  bool quiet_state, bool pre_armed,
                                  bool post_armed, bool has_pass)
{
   if (m == NULL || !m->checker_verify || m->sva_verify == NULL
       || sva_ptr == NULL)
      return;

   sva_t *sva = sva_ptr;
   rt_sva_verify_t *v = hash_get(m->sva_verify, sva);
   if (v == NULL)
      return;

   rt_sva_tick_rec_t rec = {
      .leaves        = leaves,
      .disable       = disable,
      .quiet_skipped = quiet_skipped,
      .quiet_state   = quiet_state,
      .pre_armed     = pre_armed,
      .post_armed    = post_armed,
      .has_pass      = has_pass,
   };
   APUSH(v->engine, rec);
   if (!v->in_active) {
      v->in_active = true;
      APUSH(m->sva_verify_active, sva);
   }
}

void rt_checker_verify_sva_step_end(rt_model_t *m)
{
   if (m == NULL || m->sva_verify_active.count == 0)
      return;

   for (unsigned i = 0; i < m->sva_verify_active.count; i++) {
      sva_t *sva = m->sva_verify_active.items[i];
      rt_sva_verify_t *v = hash_get(m->sva_verify, sva);
      if (v == NULL)
         continue;

      if (v->kernel.count > 0) {
         if (v->engine.count != v->kernel.count)
            fatal("NVC_CHECKER_VERIFY: SVA C-cone tick count mismatch for %p "
                  "at %" PRIu64 " fs: kernel=%u engine=%u",
                  (void *)sva, m->now, v->kernel.count, v->engine.count);

         for (unsigned k = 0; k < v->kernel.count; k++) {
            const rt_sva_tick_rec_t *kr = &(v->kernel.items[k]);
            const rt_sva_tick_rec_t *er = &(v->engine.items[k]);
            const bool dis_match = v->disable_in_engine
               ? (kr->disable == er->disable
                  || (!er->pre_armed && kr->disable != 1 && er->disable != 1))
               : ((kr->disable == 1) == (er->disable == 1));
            if (kr->leaves != er->leaves || !dis_match)
               fatal("NVC_CHECKER_VERIFY: SVA C-cone value mismatch for %p "
                     "at %" PRIu64 " fs (tick %u): kernel=(0x%" PRIx64
                     ", dis=%d) engine=(0x%" PRIx64 ", dis=%d)",
                     (void *)sva, m->now, k, kr->leaves, kr->disable,
                     er->leaves, er->disable);
         }

         const rt_sva_tick_rec_t *last_e = &(v->engine.items[v->engine.count - 1]);
         if (last_e->quiet_skipped
             && (last_e->post_armed
                 || sva_result(sva, SVA_RESULT_FAIL_ACTIONS) > 0
                 || (last_e->has_pass
                     && sva_result(sva, SVA_RESULT_PASS_ACTIONS) > 0)
                 || sva_nevents(sva) > 0))
            fatal("NVC_CHECKER_VERIFY: SVA C-cone false quiet skip for %p "
                  "at %" PRIu64 " fs: leaves=0x%" PRIx64 " dis=%d",
                  (void *)sva, m->now, last_e->leaves, last_e->disable);

         v->last_kernel = v->kernel.items[v->kernel.count - 1];
         v->has_last_kernel = true;
      }
      else if (v->engine.count > 0) {
         // Kernel assertion may be sleeping via vlog_sva_sleep while idle
         // and unchanged since last_kernel.
         if (!v->has_last_kernel)
            fatal("NVC_CHECKER_VERIFY: SVA C-cone spurious tick for %p "
                  "at %" PRIu64 " fs: kernel=0 engine=%u",
                  (void *)sva, m->now, v->engine.count);
         for (unsigned k = 0; k < v->engine.count; k++) {
            const rt_sva_tick_rec_t *er = &(v->engine.items[k]);
            if ((er->quiet_skipped || er->quiet_state) && sva_idle(sva))
               continue;
            const bool dis_match = v->disable_in_engine
               ? (v->last_kernel.disable == er->disable)
               : ((v->last_kernel.disable == 1) == (er->disable == 1));
            if (er->leaves != v->last_kernel.leaves || !dis_match
                || !sva_idle(sva))
               fatal("NVC_CHECKER_VERIFY: SVA C-cone mismatch while kernel "
                     "sleeping for %p at %" PRIu64 " fs: last_kernel=(0x%" PRIx64
                     ", dis=%d) engine=(0x%" PRIx64 ", dis=%d) idle=%d",
                     (void *)sva, m->now, v->last_kernel.leaves,
                     v->last_kernel.disable, er->leaves, er->disable,
                     (int)sva_idle(sva));
         }
      }

      ATRIM(v->kernel, 0);
      ATRIM(v->engine, 0);
      v->in_active = false;
   }
   ATRIM(m->sva_verify_active, 0);
}

static int proc_seq_cmp(const void *pa, const void *pb)
{
   const rt_proc_t *a = *(const rt_proc_t *const *)pa;
   const rt_proc_t *b = *(const rt_proc_t *const *)pb;
   if (a->create_seq < b->create_seq)
      return -1;
   if (a->create_seq > b->create_seq)
      return 1;
   return 0;
}

void model_svsim_wake_sva_procs(rt_model_t *m, rt_proc_t **procs,
                                uint32_t count)
{
   if (m == NULL || procs == NULL || count == 0)
      return;

   if (count > 1) {
      bool sorted = true;
      for (uint32_t i = 1; i < count; i++) {
         if (procs[i - 1]->create_seq > procs[i]->create_seq) {
            sorted = false;
            break;
         }
      }
      if (!sorted) {
         if (count <= 32) {
            for (uint32_t i = 1; i < count; i++) {
               rt_proc_t *key = procs[i];
               const uint32_t kseq = key->create_seq;
               int j = (int)i - 1;
               while (j >= 0 && procs[j]->create_seq > kseq) {
                  procs[j + 1] = procs[j];
                  j--;
               }
               procs[j + 1] = key;
            }
         }
         else
            qsort(procs, count, sizeof(rt_proc_t *), proc_seq_cmp);
      }
   }

   for (uint32_t i = 0; i < count; i++) {
      rt_proc_t *proc = procs[i];
      if (proc == NULL || proc->wakeable.pending || proc->wakeable.reactive)
         continue;
      proc->wakeable.pending = true;
      deferq_do(&m->next_procq, async_run_process, proc);
   }
   deferq_run_procs(m, &m->next_procq);
}

bool model_svsim_read_int_sig(rt_signal_t *sig)
{
   if (sig == NULL)
      return false;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint64_t v = *(const uint64_t *)sig->shared.data;
      const uint64_t mask = sig->bit_width >= 64
         ? ~UINT64_C(0) : ((UINT64_C(1) << sig->bit_width) - 1);
      return (v & mask) != 0;
   }
   const uint8_t *p = sig->shared.data;
   for (uint32_t i = 0; i < sig->shared.size; i++) {
      if (p[i] != 0)
         return true;
   }
   return false;
}

void model_svsim_clear_int_sig(rt_signal_t *sig)
{
   if (sig == NULL)
      return;
   memset(sig->shared.data, 0, sig->shared.size);
}

int64_t x_sv_sva_defer_tick(void *sva, uint64_t leaves, int disable)
{
   rt_model_t *m = get_model();
   if (unlikely(m->checker_verify) && !m->sva_flush) {
      if (rt_island_verify_ccone_pre_clear(m->islands, sva))
         rt_checker_verify_ccone_kernel(m, sva, get_active_proc(), leaves,
                                        disable);
      rt_checker_verify_kernel_sva(m, sva, leaves, disable);
   }

   if (likely(!m->mt_sva_enabled || m->sva_mt_skip > 0))
      return 0;

   sva_t *s = sva;
   if (unlikely(!sva_is_mt_safe(s) || m->sva_flush))
      return 0;

   rt_proc_t *proc = get_active_proc();
   if (unlikely(proc == NULL || proc->wakeable.pending
                || proc->wakeable.reactive))
      return 0;

   rt_sva_batch_item_t item = {
      .sva          = s,
      .leaves       = leaves,
      .disable      = disable,
      .proc         = proc,
      .engine_owned = false,
   };
   APUSH(m->sva_batch, item);
   return 1;
}

static rt_engine_proc_t *engine_proc_find(rt_model_t *m, void *scope_ctx,
                                          uint32_t proc_id, bool create)
{
   if (m == NULL || scope_ctx == NULL || proc_id == 0)
      return NULL;

   if (m->engine_procs == NULL) {
      if (!create)
         return NULL;
      m->engine_procs = hash_new(64);
   }

   rt_engine_scope_t *es = hash_get(m->engine_procs, scope_ctx);
   if (es == NULL) {
      if (!create)
         return NULL;
      es = xcalloc(sizeof(rt_engine_scope_t));
      hash_put(m->engine_procs, scope_ctx, es);
   }

   for (unsigned i = 0; i < es->procs.count; i++) {
      if (es->procs.items[i].proc_id == proc_id)
         return &(es->procs.items[i]);
   }

   if (!create)
      return NULL;

   rt_engine_proc_t ep = {
      .scope_ctx = scope_ctx,
      .proc_id   = proc_id,
      .last_iter = -2,
   };
   APUSH(es->procs, ep);
   return &(es->procs.items[es->procs.count - 1]);
}

bool rt_checker_verify_enabled(rt_model_t *m)
{
   if (m != NULL)
      return m->checker_verify;
   const char *cv = getenv("NVC_CHECKER_VERIFY");
   return cv != NULL && *cv != '\0' && atoi(cv) != 0;
}

bool rt_engine_can_claim(rt_model_t *m)
{
   if (m == NULL)
      return false;

   if (opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_OFF
       || !opt_get_int(OPT_ISLAND_FAST)
       || m->checker_verify
       || cover_enabled(m->cover, COVER_MASK_STMT | COVER_MASK_BRANCH
                        | COVER_MASK_EXPRESSION | COVER_MASK_TOGGLE
                        | COVER_MASK_STATE)
       || opt_get_int(OPT_DEBUG_STMTS))
      return false;

   const char *why = NULL;
   if (access_is_full(&why) && why != NULL
       && (strcmp(why, "--load") == 0 || strcmp(why, "--debug-stmts") == 0
           || strcmp(why, "--do") == 0 || strcmp(why, "-i") == 0))
      return false;

   return true;
}

void rt_engine_claim_proc(rt_model_t *m, void *scope_ctx, uint32_t proc_id)
{
   TRACE("engine claim proc scope=%p id=%u", scope_ctx, proc_id);
   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, proc_id, true);
   if (ep != NULL) {
      ep->owned = true;
      ep->is_dead = false;
   }
}

void rt_engine_mark_comb_report(rt_model_t *m, void *scope_ctx,
                                uint32_t proc_id)
{
   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, proc_id, true);
   if (ep != NULL)
      ep->per_step = true;
}

void rt_engine_claim_dead_proc(rt_model_t *m, void *scope_ctx, uint32_t proc_id)
{
   TRACE("engine claim dead proc scope=%p id=%u", scope_ctx, proc_id);
   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, proc_id, true);
   if (ep != NULL) {
      if (!ep->owned)
         ep->is_dead = true;
      ep->owned = true;
   }
}

rt_proc_t *rt_engine_get_proc(rt_model_t *m, void *scope_ctx, uint32_t proc_id)
{
   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, proc_id, false);
   return ep != NULL ? ep->proc : NULL;
}

uint32_t rt_engine_get_procs(rt_model_t *m, void *scope_ctx, uint32_t proc_id,
                             rt_proc_t **out, uint32_t cap)
{
   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, proc_id, false);
   if (ep == NULL || ep->proc == NULL)
      return 0;

   const uint32_t total = 1u + ep->extra_procs.count;
   if (cap > 0)
      out[0] = ep->proc;
   for (uint32_t i = 0; i < ep->extra_procs.count && i + 1u < cap; i++)
      out[i + 1u] = ep->extra_procs.items[i];
   return total;
}

void rt_engine_run_report_proc(rt_model_t *m, rt_proc_t *proc)
{
   if (m == NULL || proc == NULL || m->force_stop)
      return;

   run_process(m, proc);
}

static void checker_verify_check_entry(const rt_engine_proc_t *ep)
{
   if (ep->is_dead && ep->kernel_hit)
      fatal("NVC_CHECKER_VERIFY: false negative on dead report proc %u "
            "(scope %p) at %" PRIu64 " fs+%d: report_dead=1, kernel hit=1",
            ep->proc_id, ep->scope_ctx, ep->last_time, ep->last_iter);
   if (ep->engine_seen && !ep->engine_hit && ep->kernel_hit)
      fatal("NVC_CHECKER_VERIFY: false negative on report proc %u "
            "(scope %p) at %" PRIu64 " fs+%d: engine hit=0, kernel hit=1",
            ep->proc_id, ep->scope_ctx, ep->last_time, ep->last_iter);
}

static rt_engine_proc_t *checker_verify_touch(rt_model_t *m, void *scope_ctx,
                                              uint32_t proc_id)
{
   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, proc_id, true);
   if (ep == NULL)
      return NULL;

   const bool boundary = ep->per_step
      ? (ep->last_time != m->now)
      : (ep->last_time != m->now || ep->last_iter != m->iteration);
   if (boundary) {
      checker_verify_check_entry(ep);
      ep->last_time = m->now;
      ep->last_iter = m->iteration;
      ep->engine_seen = false;
      ep->engine_hit = false;
      ep->kernel_hit = false;
      if (!ep->in_active) {
         ep->in_active = true;
         rt_checker_key_t key = { .scope_ctx = scope_ctx, .proc_id = proc_id };
         APUSH(m->checker_active, key);
      }
   }
   return ep;
}

void rt_checker_verify_engine_hit(rt_model_t *m, void *scope_ctx,
                                  uint32_t proc_id, bool hit)
{
   if (m == NULL || !m->checker_verify)
      return;

   rt_engine_proc_t *ep = checker_verify_touch(m, scope_ctx, proc_id);
   if (ep == NULL)
      return;

   ep->engine_seen = true;
   ep->engine_hit = ep->engine_hit || hit;
   if (!ep->per_step)
      checker_verify_check_entry(ep);
}

void rt_checker_verify_kernel_hit(rt_model_t *m, void *scope_ctx,
                                  uint32_t proc_id)
{
   if (m == NULL || !m->checker_verify)
      return;

   rt_engine_proc_t *ep = checker_verify_touch(m, scope_ctx, proc_id);
   if (ep == NULL)
      return;

   ep->kernel_hit = true;
   if (!ep->per_step)
      checker_verify_check_entry(ep);
}

static void rt_checker_verify_kernel_begin(rt_model_t *m, void *scope_ctx,
                                           uint32_t proc_id)
{
   if (m == NULL || !m->checker_verify)
      return;

   rt_engine_proc_t *ep = checker_verify_touch(m, scope_ctx, proc_id);
   if (ep != NULL && ep->per_step)
      ep->kernel_hit = false;
}

void rt_checker_verify_step_end(rt_model_t *m)
{
   if (m == NULL)
      return;

   if (m->islands != NULL)
      rt_island_verify_psl_step_end(m->islands, m->force_stop);

   if (m->checker_active.count == 0)
      return;

   for (unsigned i = 0; i < m->checker_active.count; i++) {
      const rt_checker_key_t k = m->checker_active.items[i];
      rt_engine_proc_t *ep = engine_proc_find(m, k.scope_ctx, k.proc_id, false);
      if (ep == NULL)
         continue;
      checker_verify_check_entry(ep);
      ep->engine_seen = false;
      ep->engine_hit = false;
      ep->kernel_hit = false;
      ep->in_active = false;
   }
   ATRIM(m->checker_active, 0);
}

static rt_ccone_verify_t *ccone_verify_touch(rt_model_t *m, const sva_t *sva,
                                             rt_proc_t *proc)
{
   if (m == NULL || sva == NULL)
      return NULL;
   if (m->ccone_verify_map == NULL)
      m->ccone_verify_map = hash_new(64);
   rt_ccone_verify_t *cv = hash_get(m->ccone_verify_map, sva);
   if (cv == NULL) {
      cv = xcalloc(sizeof(rt_ccone_verify_t));
      cv->sva = sva;
      cv->proc = proc;
      cv->last_time = UINT64_MAX;
      hash_put(m->ccone_verify_map, sva, cv);
   }
   if (proc != NULL && cv->proc == NULL)
      cv->proc = proc;
   if (cv->last_time != m->now) {
      cv->last_time = m->now;
      cv->kernel_seen = false;
      cv->engine_seen = false;
      if (!cv->in_active) {
         cv->in_active = true;
         APUSH(m->ccone_verify_active, sva);
      }
   }
   return cv;
}

static void ccone_verify_check(const rt_ccone_verify_t *cv, bool force_stop)
{
   const char *pname = (cv->proc != NULL && cv->proc->name != NULL)
      ? istr(cv->proc->name) : "<unknown>";

   if (cv->kernel_seen && cv->engine_seen) {
      const bool dis_ok = (cv->k_disable == cv->e_disable)
         || cv->e_post_kernel_dis
         || (cv->e_armed == 0 && cv->k_disable != 1 && cv->e_disable != 1);
      // At time 0, kernel $postponed_a (V_ALWAYS_COMB) runs mid-Active at
      // 0ms+0 and can leak 0ms+0 comb updates into $sampled.*; when both sides
      // agree disable==1 at time 0, sva_tick ignores leaves completely.
      const bool leaves_ok = (cv->k_leaves == cv->e_leaves)
         || (cv->last_time == 0 && cv->k_disable == 1 && cv->e_disable == 1);
      if (!leaves_ok || !dis_ok)
         fatal("NVC_CHECKER_VERIFY: C-cone mismatch on %s (sva %p) at "
               "%" PRIu64 " fs: engine=(leaves=0x%" PRIx64 ", unk=0x%" PRIx64
               ", disable=%d) kernel=(leaves=0x%" PRIx64 ", disable=%d)",
               pname, (const void *)cv->sva, cv->last_time,
               cv->e_leaves, cv->e_unk, cv->e_disable,
               cv->k_leaves, cv->k_disable);
      if (cv->e_fast_quiet && !cv->e_post_kernel_dis
          && !sva_was_quiet(cv->sva))
         fatal("NVC_CHECKER_VERIFY: C-cone quiet fast-exit false negative on "
               "%s (sva %p) at %" PRIu64 " fs: leaves=0x%" PRIx64
               " disable=%d armed=%u",
               pname, (const void *)cv->sva, cv->last_time,
               cv->e_leaves, cv->e_disable, cv->e_armed);
   }
   else if (cv->kernel_seen && !cv->engine_seen && !force_stop) {
      fatal("NVC_CHECKER_VERIFY: engine missed C-cone tick on %s (sva %p) at "
            "%" PRIu64 " fs: kernel=(leaves=0x%" PRIx64 ", disable=%d)",
            pname, (const void *)cv->sva, cv->last_time,
            cv->k_leaves, cv->k_disable);
   }
}

static void rt_checker_verify_ccone_kernel(rt_model_t *m, const sva_t *sva,
                                           rt_proc_t *proc, uint64_t leaves,
                                           int disable)
{
   rt_ccone_verify_t *cv = ccone_verify_touch(m, sva, proc);
   if (cv == NULL)
      return;
   cv->kernel_seen = true;
   cv->k_leaves = leaves;
   cv->k_disable = disable;
}

void rt_checker_verify_ccone_engine(rt_model_t *m, const sva_t *sva,
                                    rt_proc_t *proc, uint64_t leaves,
                                    uint64_t unk, int disable, uint8_t armed,
                                    bool fast_quiet, bool post_kernel_dis)
{
   if (m == NULL || !m->checker_verify)
      return;
   rt_ccone_verify_t *cv = ccone_verify_touch(m, sva, proc);
   if (cv == NULL)
      return;
   cv->engine_seen = true;
   cv->e_leaves = leaves;
   cv->e_unk = unk;
   cv->e_disable = disable;
   cv->e_armed = armed;
   cv->e_fast_quiet = fast_quiet;
   cv->e_post_kernel_dis = post_kernel_dis;
   if (cv->kernel_seen)
      ccone_verify_check(cv, m->force_stop);
}

static void rt_checker_verify_ccone_step_end(rt_model_t *m)
{
   if (m == NULL || m->ccone_verify_active.count == 0)
      return;
   for (unsigned i = 0; i < m->ccone_verify_active.count; i++) {
      rt_ccone_verify_t *cv =
         hash_get(m->ccone_verify_map, m->ccone_verify_active.items[i]);
      if (cv == NULL)
         continue;
      ccone_verify_check(cv, m->force_stop);
      cv->kernel_seen = false;
      cv->engine_seen = false;
      cv->in_active = false;
   }
   ATRIM(m->ccone_verify_active, 0);
}

int64_t x_sv_engine_owned(void *scope_ctx, int64_t proc_id)
{
   rt_model_t *m = get_model_or_null();
   if (m == NULL || scope_ctx == NULL || proc_id <= 0)
      return 0;

   rt_engine_proc_t *ep = engine_proc_find(m, scope_ctx, (uint32_t)proc_id,
                                           false);
   if (ep != NULL) {
      rt_proc_t *cur = get_active_proc();
      if (cur != NULL) {
         if (ep->proc == NULL || ep->proc == cur)
            ep->proc = cur;
         else {
            bool found = false;
            for (unsigned i = 0; i < ep->extra_procs.count && !found; i++)
               found = (ep->extra_procs.items[i] == cur);
            if (!found)
               APUSH(ep->extra_procs, cur);
         }
      }
   }

   const int64_t ret = (rt_engine_can_claim(m) && ep != NULL && ep->owned)
      ? 1 : 0;
   TRACE("engine owned scope=%p id=%"PRIi64" ep=%p owned=%d can=%d -> %"PRIi64,
         scope_ctx, proc_id, (void *)ep, ep ? (int)ep->owned : -1,
         (int)rt_engine_can_claim(m), ret);
   return ret;
}

void x_sv_engine_claim_proc(void *scope_ctx, int64_t proc_id)
{
   rt_model_t *m = get_model_or_null();
   if (m == NULL || scope_ctx == NULL || proc_id <= 0)
      return;

   rt_engine_claim_proc(m, scope_ctx, (uint32_t)proc_id);
}

void x_sv_engine_claim_dead(void *scope_ctx, int64_t proc_id)
{
   rt_model_t *m = get_model_or_null();
   if (m == NULL || scope_ctx == NULL || proc_id <= 0)
      return;

   rt_engine_claim_dead_proc(m, scope_ctx, (uint32_t)proc_id);
}

void x_sv_checker_kernel_hit(void *scope_ctx, int64_t proc_id)
{
   rt_model_t *m = get_model_or_null();
   if (unlikely(m != NULL && m->checker_verify) && scope_ctx != NULL
       && proc_id > 0) {
      const uint32_t u = (uint32_t)proc_id;
      if (u & 0x80000000u)
         rt_checker_verify_kernel_begin(m, scope_ctx, u & ~0x80000000u);
      else
         rt_checker_verify_kernel_hit(m, scope_ctx, u);
   }
}

void x_sv_program_end(void)
{
   assert(sv_programs > 0);

   if (--sv_programs == 0) {
      rt_model_t *m = get_model();
      deferq_do(&m->postponedq, async_sv_program_check, NULL);
   }
}

static void sv_watch_add(const void *ptr, unsigned size, rt_signal_t *sig)
{
   if (ptr == NULL || size == 0) {
      sv_watch_never = true;
      return;
   }

   const bool is_sig = (sig != NULL);

   for (unsigned i = 0; i < sv_watch_pending.count; i++) {
      if (sv_watch_pending.items[i].ptr == ptr
          && sv_watch_pending.items[i].size == size) {
         if (is_sig) {
            sv_watch_pending.items[i].is_sig = true;
            sv_watch_pending.items[i].sig = sig;
            sv_watch_pending.has_sig = 1;
         }
         else
            sv_watch_pending.has_mem = 1;
         return;
      }
   }

   if (sv_watch_pending.items == NULL) {
      sv_watch_pending.items = sv_watch_pending.inline_items;
      sv_watch_pending.max = SV_WATCH_INLINE;
   }
   else if (sv_watch_pending.count == sv_watch_pending.max) {
      const unsigned new_max = sv_watch_pending.max * 2;
      if (sv_watch_pending.items == sv_watch_pending.inline_items) {
         sv_watch_item_t *arr = xmalloc_array(new_max, sizeof(sv_watch_item_t));
         memcpy(arr, sv_watch_pending.inline_items,
                sv_watch_pending.count * sizeof(sv_watch_item_t));
         sv_watch_pending.items = arr;
      }
      else {
         sv_watch_pending.items = xrealloc_array(sv_watch_pending.items,
                                                 new_max,
                                                 sizeof(sv_watch_item_t));
      }
      sv_watch_pending.max = new_max;
   }

   sv_watch_item_t *it = &sv_watch_pending.items[sv_watch_pending.count++];
   it->ptr = ptr;
   it->sig = sig;
   it->size = size;
   it->is_sig = is_sig;
   if (size <= SV_WATCH_BYTES)
      memcpy(it->snap, ptr, size);
   else {
      it->ext = xmalloc(size);
      memcpy(it->ext, ptr, size);
   }
   if (is_sig)
      sv_watch_pending.has_sig = 1;
   else
      sv_watch_pending.has_mem = 1;
}

void x_sv_poll_watch(const void *ptr, unsigned size)
{
   // The condition about to be polled reads this memory.  A null address
   // or anything which is not simple memory makes it always polled.

   sv_watch_add(ptr, size, NULL);
}

void x_sv_poll_watch_sig(sig_shared_t *ss, uint32_t offset, unsigned count)
{
   if (ss == NULL || count == 0) {
      sv_watch_never = true;
      return;
   }

   rt_signal_t *s = container_of(ss, rt_signal_t, shared);
   ss->flags = (ss->flags | SIG_F_POLL_WATCHED) & ~SIG_F_FAST_DIRECT;

   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(get_model(), s);
   if (unlikely(ss->flags & SIG_F_ISLAND))
      rt_island_on_observer_attached(get_model(), s);

   if (ss->flags & SIG_F_PACKED) {
      sv_watch_add(ss->data, ss->size, s);
      return;
   }

   const unsigned elemsz = s->nexus.size;
   sv_watch_add(ss->data + (size_t)offset * elemsz, count * elemsz, s);
}

void x_sv_poll_wait(void)
{
   // The caller suspends with no other wake up scheduled

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   TRACE("process %s polls", istr(proc->name));

   if (sv_watch_pending.count > 0 && !sv_watch_never) {
      if (proc->watch == NULL) {
         proc->watch = xcalloc(sizeof(sv_watch_t));
         proc->watch->items = proc->watch->inline_items;
         proc->watch->max = SV_WATCH_INLINE;
      }
      else
         sv_watch_clear(proc->watch);

      const unsigned n = sv_watch_pending.count;
      if (n > proc->watch->max) {
         if (proc->watch->items != proc->watch->inline_items)
            free(proc->watch->items);
         proc->watch->items = xmalloc_array(n, sizeof(sv_watch_item_t));
         proc->watch->max = n;
      }

      memcpy(proc->watch->items, sv_watch_pending.items,
             n * sizeof(sv_watch_item_t));
      proc->watch->count = n;
      proc->watch->has_sig = sv_watch_pending.has_sig;
      proc->watch->has_mem = sv_watch_pending.has_mem;

      // Ownership of any ext buffers transferred to proc->watch
      sv_watch_pending.count = 0;
      sv_watch_pending.has_sig = 0;
      sv_watch_pending.has_mem = 0;
      sv_watch_never = false;

      note_wait(get_model(), proc);
      sv_watch_poller_push(proc);
   }
   else {
      sv_watch_clear(&sv_watch_pending);
      sv_watch_never = false;

      if (proc->watch != NULL)
         sv_watch_clear(proc->watch);

      note_wait(get_model(), proc);
      APUSH(sv_pollers, proc);
   }
}

void x_sv_poll_fired(void)
{
   // A poller found its condition changed and went on to do something
   // which may change the state another poller depends on

   sv_pollers_fired++;
}

void rt_island_deposit_packed(rt_model_t *m, rt_signal_t *s, uint32_t msb_off,
                              uint32_t count, uint64_t a_val, uint64_t b_val,
                              uint32_t src_flags)
{
   deposit_packed_apply(m, s, msb_off, count, a_val, b_val, src_flags,
                        true, false);
}

void rt_island_deposit_unowned_packed(rt_model_t *m, rt_signal_t *s,
                                      uint32_t msb_off, uint32_t count,
                                      uint64_t a_val, uint64_t b_val,
                                      uint32_t src_flags)
{
   deposit_packed_apply(m, s, msb_off, count, a_val, b_val, src_flags,
                        true, true);
}

void rt_island_force_unowned_packed(rt_model_t *m, rt_signal_t *s,
                                    uint32_t msb_off, uint32_t count,
                                    uint64_t a_val, uint64_t b_val,
                                    uint32_t src_flags)
{
   force_packed_raw(m, s, msb_off, count, a_val, b_val, src_flags);
}

void rt_island_force_unowned_bytes(rt_model_t *m, rt_signal_t *s,
                                   const void *values, int offset,
                                   size_t count)
{
   force_signal_raw(m, s, values, offset, count);
}

bool rt_island_set_t0_filter(rt_model_t *m, bool enable)
{
   const bool prev = m->t0_filter_unknown;
   m->t0_filter_unknown = enable;
   return prev;
}

void rt_island_request_delta(rt_model_t *m)
{
   if (m != NULL) {
      if (m->can_create_delta)
         m->quiet.next_is_delta = true;
      else if (m->has_verilog || m->svsim != NULL || m->svcore != NULL)
         m->postponed_delta = true;
   }
}

jit_t *rt_island_model_jit(rt_model_t *m)
{
   return m->jit;
}

rt_svsim_mgr_t **rt_svsim_model_ref(rt_model_t *m)
{
   return &(m->svsim);
}

uint64_t model_next_non_svsim_time(rt_model_t *m, rt_event_fn_t skip_fn,
                                   uint64_t stop_time)
{
   while (heap_size(m->eventq_heap) > 0) {
      void *top = heap_min(m->eventq_heap);
      if (pointer_tag(top) == EVENT_TIMEOUT) {
         rt_callback_t *cb = untag_pointer(top, rt_callback_t);
         if (cb->fn == skip_fn) {
            heap_extract_min(m->eventq_heap);
            free(cb);
            continue;
         }
      }
      const uint64_t k = heap_min_key(m->eventq_heap);
      return MIN(k, stop_time);
   }
   return stop_time;
}

void model_svsim_mt_set_now(rt_model_t *m, uint64_t now)
{
   m->now = now;
   m->iteration = 0;
   sync_quiet(m);
}

bool model_svsim_mt_force_stopped(const rt_model_t *m)
{
   return m->force_stop;
}

rt_svcore_mgr_t **rt_svcore_model_ref(rt_model_t *m)
{
   return &(m->svcore);
}

rt_sparse_mgr_t **rt_sparse_model_ref(rt_model_t *m)
{
   return &(m->sparse);
}

rt_island_mgr_t *rt_island_model_mgr(rt_model_t *m)
{
   return m != NULL ? m->islands : NULL;
}

rt_scope_t *rt_island_model_active_scope(rt_model_t *m)
{
   return m != NULL ? model_thread(m)->active_scope : NULL;
}

void watch_set_inline_island(rt_watch_t *w, bool enable)
{
   if (w != NULL)
      w->inline_island_input = enable;
}

void watch_set_inline_svsim(rt_watch_t *w, bool enable)
{
   if (w != NULL)
      w->inline_svsim_input = enable;
}

void watch_set_inline_svcore(rt_watch_t *w, bool enable)
{
   if (w != NULL)
      w->inline_svcore_input = enable;
}

static rt_scope_t *find_scope_by_hier_ident(rt_scope_t *s, ident_t target)
{
   if (s == NULL)
      return NULL;
   if (s->where != NULL && tree_kind(s->where) == T_BLOCK
       && tree_decls(s->where) > 0) {
      tree_t h = tree_decl(s->where, 0);
      if (tree_kind(h) == T_HIER && tree_ident(h) == target)
         return s;
   }
   for (unsigned i = 0; i < s->children.count; i++) {
      rt_scope_t *found = find_scope_by_hier_ident(s->children.items[i], target);
      if (found != NULL)
         return found;
   }
   return NULL;
}

bool rt_svcore_lookup_hier_sig(rt_model_t *m, const char *block_hier,
                               const char *decl_name,
                               rt_signal_t **sig_out, int32_t *off_out)
{
   if (m == NULL || m->root == NULL || block_hier == NULL || decl_name == NULL)
      return false;

   rt_scope_t *s = find_scope_by_hier_ident(m->root, ident_new(block_hier));
   if (s == NULL || s->where == NULL)
      return false;

   void *ctx = *mptr_get(s->privdata);
   if (ctx == NULL)
      return false;

   tree_t h = tree_decl(s->where, 0);
   jit_handle_t handle = jit_compile(m->jit, tree_ident2(h));
   if (handle == JIT_HANDLE_INVALID)
      return false;

   void *ptr = jit_get_frame_var(m->jit, handle, ctx, ident_new(decl_name));
   if (ptr == NULL)
      return false;

   typedef struct {
      sig_shared_t *shared;
      int32_t       offset;
   } sig_slot_t;

   const sig_slot_t *slot = ptr;
   if (slot->shared == NULL)
      return false;

   rt_signal_t *sig = container_of(slot->shared, rt_signal_t, shared);
   if (unlikely(sig->shared.flags & SIG_F_ISLAND))
      rt_island_on_observer_attached(m, sig);

   *sig_out = sig;
   *off_out = slot->offset;
   return true;
}

void rt_svcore_set_signal_register(rt_signal_t *sig, bool is_reg)
{
   if (sig == NULL)
      return;
   if (is_reg)
      sig->shared.flags |= SIG_F_REGISTER;
   else
      sig->shared.flags &= ~SIG_F_REGISTER;
}

bool rt_svcore_publish_writable_signal(rt_model_t *m, rt_signal_t *sig,
                                       int32_t sig_off, const uint64_t *a,
                                       const uint64_t *b, const uint8_t *bytes,
                                       uint32_t width, uint32_t nwords,
                                       bool two_state, bool is_proc_var,
                                       bool *blocked_by_force_out)
{
   if (blocked_by_force_out != NULL)
      *blocked_by_force_out = false;
   if (sig == NULL || width == 0)
      return false;

   if (sig->shared.flags & SIG_F_PACKED) {
      const bool is4 = (sig->shared.flags & SIG_F_PACKED4) != 0;
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool forced = (sig->nexus.flags & NET_F_FORCED) != 0;
      if (forced && blocked_by_force_out != NULL)
         *blocked_by_force_out = true;

      if (!is_proc_var) {
         uint64_t *drv_a = (uint64_t *)(sig->shared.data + 2 * sig->shared.size);
         uint64_t *drv_b = is4 ? drv_a + sig_nw : NULL;
         packed_rmw_range(drv_a, drv_b, sig_w, (uint32_t)sig_off, width,
                          a, two_state ? NULL : b, NULL);
         sig->shared.flags |= SIG_F_PACKED_DRIVEN;
         sig->shared.flags &= ~SIG_F_REGISTER;
      }

      const uint32_t flags = two_state ? PACK_SRC_VEC2 : 0;
      if (nwords == 1)
         deposit_packed_apply(m, sig, (uint32_t)sig_off, width,
                              a[0], two_state ? 0 : b[0],
                              flags | PACK_SRC_SCALAR, true, false);
      else
         deposit_packed_apply(m, sig, (uint32_t)sig_off, width,
                              (uint64_t)(uintptr_t)a,
                              two_state ? 0 : (uint64_t)(uintptr_t)b,
                              flags, true, false);
      return true;
   }

   if (!is_proc_var) {
      assert(sig->nexus.size == 1);
      ensure_signal_driving(sig);
      memcpy(sig->shared.data + 2 * sig->shared.size + sig_off, bytes, width);
      sig->shared.flags |= SIG_F_PACKED_DRIVEN;
      sig->shared.flags &= ~SIG_F_REGISTER;
   }

   bool any_forced = false;
   uint32_t pos = 0;
   for (rt_nexus_t *n = &(sig->nexus); n != NULL; n = n->chain) {
      const uint32_t n_lo = pos;
      const uint32_t n_hi = pos + n->width;
      pos = n_hi;
      if ((int32_t)n_hi <= sig_off || (int32_t)n_lo >= sig_off + (int32_t)width)
         continue;
      rt_nexus_t *target = alias_hub_for_nexus(m, n) ?: n;
      if (target->flags & NET_F_FORCED)
         any_forced = true;
      if (!is_proc_var && target != n) {
         const uint32_t ov_lo = MAX((uint32_t)sig_off, n_lo);
         const uint32_t ov_hi = MIN((uint32_t)sig_off + width, n_hi);
         memcpy((uint8_t *)nexus_initial(target) + (ov_lo - n_lo),
                bytes + (ov_lo - (uint32_t)sig_off), ov_hi - ov_lo);
      }
   }

   if (any_forced && blocked_by_force_out != NULL)
      *blocked_by_force_out = true;

   if (memcmp(sig->shared.data + sig_off, bytes, width) != 0) {
      deposit_signal(m, sig, bytes, sig_off, width);
      return !any_forced;
   }
   return false;
}

void model_svsim_init_event(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                            int32_t count)
{
   // An svsim net that takes its first value in the reset passes has an
   // event when the simulation starts, as one driven by a continuous
   // assignment (x_put_driver)
   if ((s->shared.flags & SIG_F_INIT_EVENT) && m->now == 0
       && m->iteration <= 0) {
      const init_event_t ev = { s, offset, count };
      APUSH(m->init_events, ev);
   }
}

void model_svsim_stamp_t0(rt_model_t *m, rt_signal_t *s, uint32_t offset)
{
   // The kernel process of a primitive without an initial value drives its
   // output to x when the simulation starts: an event at time zero, unless
   // the net is x already.  The module path stages of the reset run after
   // these processes and take the age of the event to select a delay, but
   // svsim publishes the net only when it has evaluated its reset.
   const uint8_t v = (s->shared.flags & SIG_F_PACKED)
      ? packed_read_sv_bit(s, offset) : (s->shared.data[offset] & 3u);
   if (v == 3)
      return;

   rt_nexus_t *n = (s->shared.flags & SIG_F_PACKED)
      ? &(s->nexus) : split_nexus(m, s, offset, 1);
   n->last_event = m->now;
   n->event_delta = m->iteration;
}

void model_svsim_t0_event(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                          uint32_t count)
{
   // An event of an svsim net at 0+0 without a change of the kernel
   // signal, which holds the value already (rt_svsim_on_observer_attached)
   if (s->shared.flags & SIG_F_PACKED) {
      notify_event(m, &(s->nexus));
      return;
   }

   rt_nexus_t *n = split_nexus(m, s, offset, count);
   for (int left = count; left > 0; n = n->chain) {
      left -= n->width;
      notify_event(m, n);
   }
}

void model_svsim_release(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                         uint32_t count)
{
   // Releases a signal svsim owns without the island hooks.  The kernel
   // drivers of the signal are not those of svsim (it deposits its
   // values), so the released bits keep the forced value here rather
   // than take that of the kernel drivers (z for a net svsim drives):
   // svsim deposits the value of the net's writer when it next runs, a
   // change then being one event, as the driver of a released net gives
   // the net its value in a later delta cycle without svsim; a variable
   // keeps its value until it is next assigned (IEEE 1800-2017 10.6.2)
   const uint32_t island = s->shared.flags & SIG_F_ISLAND;
   s->shared.flags &= ~SIG_F_ISLAND;

   if (s->shared.flags & SIG_F_PACKED) {
      // The driving value takes the forced bits, so that release_packed
      // leaves the value as it is
      const uint32_t width = s->bit_width;
      const int nwords = (width + 63) / 64;
      const bool is4 = !!(s->shared.flags & SIG_F_PACKED4);
      const uint64_t *eff_a = (const uint64_t *)s->shared.data;
      uint64_t *drv_a = (uint64_t *)(s->shared.data + 2 * s->shared.size);
      const uint32_t lsb_off = width - offset - count;
      for (uint32_t i = lsb_off; count > 0 && i < lsb_off + count; i++) {
         const uint64_t bit = UINT64_C(1) << (i % 64);
         drv_a[i / 64] = (drv_a[i / 64] & ~bit) | (eff_a[i / 64] & bit);
         if (is4)
            drv_a[nwords + i / 64] = (drv_a[nwords + i / 64] & ~bit)
               | (eff_a[nwords + i / 64] & bit);
      }
      release_packed(m, s, offset, count, true);
   }
   else if (count > 0) {
      RT_LOCK(s->lock);
      rt_nexus_t *n = split_nexus(m, s, offset, count);
      for (int left = count; left > 0; n = n->chain) {
         left -= n->width;
         assert(left >= 0);
         if (n->flags & NET_F_FORCED) {
            n->flags &= ~NET_F_FORCED;
            get_pseudo_source(m, n, SOURCE_FORCING)->disconnected = 1;
         }
      }
   }

   s->shared.flags |= island;
}

tlab_t *rt_svsim_model_tlab(rt_model_t *m)
{
   return model_thread(m)->tlab;
}

bool model_svsim_iteration_limit(rt_model_t *m, unsigned passes)
{
   // A settle of continuous assignments in svsim went `passes` times
   // round a cycle: the kernel counts each pass of its update loop
   // towards the delta cycle limit in the same way
   if (m->stop_delta == 0
       || (uint64_t)MAX(m->iteration, 0) + passes < (uint64_t)m->stop_delta)
      return false;

   if (m->iteration < (int)m->stop_delta)
      m->iteration = m->stop_delta;
   sync_quiet(m);
   reached_iteration_limit(m);
   return true;
}

typedef struct {
   const rt_watch_t *watch;
   rt_tap_fn_t       fn;
   void             *user;
} rt_tap_t;

void model_set_tap(rt_model_t *m, rt_signal_t *s, rt_watch_t *w,
                   rt_tap_fn_t fn, void *user)
{
   if (m->taps == NULL)
      m->taps = hash_new(256);

   rt_tap_t *t = hash_get(m->taps, s);
   if (t == NULL) {
      t = xmalloc(sizeof(rt_tap_t));
      hash_put(m->taps, s, t);
   }

   t->watch = w;
   t->fn    = fn;
   t->user  = user;
}

bool model_get_tap(rt_model_t *m, const rt_signal_t *s, const rt_watch_t **w,
                   rt_tap_fn_t *fn, void **user)
{
   const rt_tap_t *t = m->taps != NULL ? hash_get(m->taps, s) : NULL;
   if (t == NULL)
      return false;

   *w    = t->watch;
   *fn   = t->fn;
   *user = t->user;
   return true;
}

void model_defer_postponed(rt_model_t *m, rt_event_fn_t fn, void *arg)
{
   deferq_do(&m->postponedq, fn, arg);
}

void watch_set_inline_edge(rt_watch_t *w, bool enable)
{
   if (w != NULL)
      w->inline_edge = enable;
}

void rt_model_add_init_event(rt_model_t *m, rt_signal_t *s, uint32_t offset,
                             uint32_t count)
{
   // As x_put_driver for a continuous assignment an island evaluates
   // before time zero
   if (!(s->shared.flags & SIG_F_INIT_EVENT) || m->now != 0
       || m->iteration > 0)
      return;
   for (int i = 0; i < m->init_events.count; i++) {
      const init_event_t *ev = &(m->init_events.items[i]);
      if (ev->signal == s && ev->offset == offset && ev->count == count)
         return;
   }
   const init_event_t ev = { s, offset, count };
   APUSH(m->init_events, ev);
}

bool rt_model_has_init_event(const rt_model_t *m, const rt_signal_t *s)
{
   if (m == NULL || s == NULL)
      return false;

   for (int i = 0; i < m->init_events.count; i++) {
      if (m->init_events.items[i].signal == s)
         return true;
   }
   return false;
}

void *x_sv_island_begin(struct _ffi_closure *closure, uint32_t state_bytes,
                        uint32_t nsigs, uint32_t ndomains)
{
   rt_model_t *m = get_model();
   ffi_closure_t *c = (ffi_closure_t *)closure;
   jit_handle_t eval_handle = c != NULL ? c->handle : JIT_HANDLE_INVALID;
   void *inst_ctx = (c != NULL && c->nargs > 0) ? c->args[0].pointer : NULL;
   return rt_island_begin(m, &m->islands, eval_handle, inst_ctx,
                          state_bytes, nsigs, ndomains);
}

void x_sv_island_set_reset_comb(void *handle, struct _ffi_closure *closure,
                                uint32_t flags)
{
   ffi_closure_t *c = (ffi_closure_t *)closure;
   jit_handle_t rh = c != NULL ? c->handle : JIT_HANDLE_INVALID;
   void *rctx = (c != NULL && c->nargs > 0) ? c->args[0].pointer : NULL;
   rt_island_set_reset_comb(handle, rh, rctx, flags);
}

void x_sv_island_set_sparse(void *handle, uint32_t sparse_log_off,
                            uint32_t total_state_bytes)
{
   rt_island_set_sparse(handle, sparse_log_off, total_state_bytes);
}

void x_sv_island_sparse_write(void *isl_ptr, uint32_t sig_idx,
                              uint32_t byte_off, uint32_t len,
                              const void *data)
{
   rt_island_sparse_write(isl_ptr, sig_idx, byte_off, len, data);
}

void x_sv_island_bind_sig(void *handle, uint32_t idx, sig_shared_t *ss,
                          int32_t sig_offset, uint32_t a_off, uint32_t b_off,
                          uint32_t width, uint32_t nelems, uint32_t flags)
{
   rt_island_bind_sig(handle, idx, ss, sig_offset, a_off, b_off,
                      width, nelems, flags);
}

void x_sv_island_bind_gen_sig(void *handle, uint32_t idx, void *owner_block,
                              void *decl, uint32_t a_off, uint32_t b_off,
                              uint32_t width, uint32_t nelems, uint32_t flags)
{
   rt_model_t *m = get_model();
   rt_scope_t *scope = find_scope(m, (tree_t)owner_block);
   assert(scope != NULL);
   uint32_t sig_off = 0;
   rt_signal_t *sig = find_signal(scope, (tree_t)decl, &sig_off);
   assert(sig != NULL);
   rt_island_bind_sig(handle, idx, &(sig->shared), (int32_t)sig_off,
                      a_off, b_off, width, nelems, flags);
}

void x_sv_island_bind_gen_rec_sig(void *handle, uint32_t idx, void *owner_block,
                                  void *decl, uint64_t packed_path,
                                  uint32_t a_off, uint32_t b_off,
                                  uint32_t width, uint32_t nelems,
                                  uint32_t flags)
{
   rt_model_t *m = get_model();
   rt_scope_t *scope = find_scope(m, (tree_t)owner_block);
   assert(scope != NULL);

   const unsigned path_len = (unsigned)(packed_path & 0xfu);
   assert(path_len > 0 && path_len <= 5);

   rt_scope_t *cur = NULL;
   for (int i = 0; i < scope->children.count; i++) {
      if (scope->children.items[i]->where == (tree_t)decl) {
         cur = scope->children.items[i];
         break;
      }
   }
   assert(cur != NULL);

   type_t cur_type = tree_type((tree_t)decl);
   rt_signal_t *sig = NULL;
   uint32_t sig_off = 0;

   for (unsigned k = 0; k < path_len; k++) {
      int32_t step = (int32_t)((packed_path >> (4 + k * 12)) & 0xfffu);
      if (step & 0x800)
         step |= ~0xfff;
      if (step < 0) {
         const int aidx = -(step + 1);
         cur_type = type_elem(cur_type);
         if (k + 1 < path_len) {
            assert(aidx >= 0 && aidx < cur->children.count);
            cur = cur->children.items[aidx];
         }
         else {
            assert(aidx >= 0 && aidx < cur->signals.count);
            sig = cur->signals.items[aidx];
         }
      }
      else {
         tree_t fdecl = type_field(type_base_recur(cur_type), step);
         cur_type = tree_type(fdecl);
         if (k + 1 < path_len) {
            rt_scope_t *next = NULL;
            for (int i = 0; i < cur->children.count; i++) {
               if (cur->children.items[i]->where == fdecl) {
                  next = cur->children.items[i];
                  break;
               }
            }
            assert(next != NULL);
            cur = next;
         }
         else
            sig = find_signal(cur, fdecl, &sig_off);
      }
   }

   assert(sig != NULL);
   rt_island_bind_sig(handle, idx, &(sig->shared), (int32_t)sig_off,
                      a_off, b_off, width, nelems, flags);
}

void x_sv_island_add_port_mirror(void *handle, uint32_t parent_sig_idx,
                                 void *child_block, void *port_decl,
                                 uint32_t elem_off, uint32_t width,
                                 bool is_out)
{
   rt_model_t *m = get_model();
   rt_scope_t *scope = find_scope(m, (tree_t)child_block);
   if (scope == NULL)
      return;
   uint32_t sig_off = 0;
   rt_signal_t *sig = find_signal(scope, (tree_t)port_decl, &sig_off);
   if (sig == NULL)
      return;
   rt_island_add_port_mirror(handle, parent_sig_idx, sig, elem_off, width,
                             is_out);
}

void x_sv_island_set_gen_key(void *handle, uint32_t idx, uint64_t key_hash)
{
   rt_island_set_gen_key(handle, idx, key_hash);
}

void x_sv_island_set_copy(void *handle, uint32_t dst_idx, uint32_t src_idx,
                          bool exclusive)
{
   rt_island_set_copy(handle, dst_idx, src_idx, exclusive);
}

void x_sv_island_attach_sig(void *handle, uint32_t idx, sig_shared_t *ss,
                            int32_t sig_offset)
{
   rt_island_attach_sig(handle, idx, ss, sig_offset);
}

void x_sv_island_apply_forces(void *handle)
{
   rt_island_apply_forces(handle);
}

void x_sv_island_add_domain(void *handle, uint32_t dom_idx,
                            struct _ffi_closure *ff_closure,
                            uint32_t clk_sig_idx, int32_t rst_sig_idx,
                            uint32_t edge_flags, uint32_t n_write_sigs)
{
   ffi_closure_t *c = (ffi_closure_t *)ff_closure;
   assert(c != NULL);
   void *inst_ctx = c->nargs > 0 ? c->args[0].pointer : NULL;
   rt_island_add_domain(handle, dom_idx, c->handle, inst_ctx, clk_sig_idx,
                        rst_sig_idx, edge_flags, n_write_sigs);
}

void x_sv_island_set_domain_bits(void *handle, uint32_t dom_idx,
                                 uint32_t clk_bit, uint32_t rst_bit)
{
   rt_island_set_domain_bits(handle, dom_idx, clk_bit, rst_bit);
}

void x_sv_island_add_domain_write(void *handle, uint32_t dom_idx,
                                  uint32_t sig_idx)
{
   rt_island_add_domain_write(handle, dom_idx, sig_idx);
}

void x_sv_island_set_domain_reports(void *handle, uint32_t dom_idx,
                                    uint32_t hit_off, uint32_t n_words,
                                    uint32_t n_reports)
{
   rt_island_set_domain_reports(handle, dom_idx, hit_off, n_words, n_reports);
}

void x_sv_island_add_domain_report(void *handle, uint32_t dom_idx,
                                   uint32_t rep_idx, uint32_t proc_id,
                                   uint32_t n_reads)
{
   rt_island_add_domain_report(handle, dom_idx, rep_idx, proc_id, n_reads);
}

void x_sv_island_add_domain_report_read(void *handle, uint32_t dom_idx,
                                        uint32_t rep_idx, uint32_t sig_idx)
{
   rt_island_add_domain_report_read(handle, dom_idx, rep_idx, sig_idx);
}

void x_sv_island_set_comb_reports(void *handle, uint32_t hit_off,
                                  uint32_t ran_off, uint32_t n_words,
                                  uint32_t n_reports)
{
   rt_island_set_comb_reports(handle, hit_off, ran_off, n_words, n_reports);
}

void x_sv_island_add_comb_report(void *handle, uint32_t rep_idx,
                                 uint32_t proc_id, uint32_t n_reads,
                                 uint32_t guard_off)
{
   rt_island_add_comb_report(handle, rep_idx, proc_id, n_reads, guard_off);
}

void x_sv_island_add_comb_read(void *handle, uint32_t sig_idx,
                               uint32_t read_idx)
{
   rt_island_add_comb_read(handle, sig_idx, read_idx);
}

void x_sv_island_add_comb_report_read(void *handle, uint32_t rep_idx,
                                      uint32_t sig_idx)
{
   rt_island_add_comb_report_read(handle, rep_idx, sig_idx);
}

void x_sv_island_set_ccones(void *handle, uint32_t shadow_bytes,
                            uint32_t n_shadow_copies, uint32_t n_ccones)
{
   rt_island_set_ccones(handle, shadow_bytes, n_shadow_copies, n_ccones);
}

void x_sv_island_add_shadow_copy(void *handle, uint32_t copy_idx,
                                 uint32_t sig_idx, uint32_t dst_a,
                                 uint32_t dst_b, sig_shared_t *sampled_ss,
                                 int32_t sampled_off)
{
   rt_island_add_shadow_copy(handle, copy_idx, sig_idx, dst_a, dst_b,
                             sampled_ss, sampled_off);
}

void x_sv_island_add_ccone(void *handle, uint32_t cc_idx, uint32_t proc_id,
                           uint32_t clk_sig_idx, uint32_t flags,
                           struct _ffi_closure *eval_cl,
                           struct _ffi_closure *hist_init_cl,
                           uint32_t hist_bytes, int32_t dis_sig_idx)
{
   ffi_closure_t *ec = (ffi_closure_t *)eval_cl;
   ffi_closure_t *hc = (ffi_closure_t *)hist_init_cl;
   assert(ec != NULL);
   void *inst_ctx = ec->nargs > 0 ? ec->args[0].pointer : NULL;
   rt_island_add_ccone(handle, cc_idx, proc_id, clk_sig_idx, flags,
                       ec->handle, inst_ctx,
                       hc != NULL ? hc->handle : JIT_HANDLE_INVALID,
                       hist_bytes, dis_sig_idx);
}

void x_sv_island_set_ccone_disable_flag(void *handle, uint32_t cc_idx,
                                        sig_shared_t *flag_ss,
                                        int32_t flag_off)
{
   rt_island_set_ccone_disable_flag(handle, cc_idx, flag_ss, flag_off);
}

void x_sv_island_set_ccone_dis_eval(void *handle, uint32_t cc_idx,
                                    struct _ffi_closure *dis_eval_cl)
{
   ffi_closure_t *dc = (ffi_closure_t *)dis_eval_cl;
   rt_island_set_ccone_dis_eval(handle, cc_idx,
                                dc != NULL ? dc->handle : JIT_HANDLE_INVALID);
}

void x_sv_island_add_ccone_dis_sig(void *handle, uint32_t cc_idx,
                                   uint32_t sig_idx)
{
   rt_island_add_ccone_dis_sig(handle, cc_idx, sig_idx);
}

void x_sv_island_finish(void *handle)
{
   rt_island_finish(handle);
   if (!rt_island_is_vhdl(handle))
      get_model()->has_verilog = true;
}

void x_sv_island_set_variant_a(void *handle, struct _ffi_closure *closure,
                               struct _ffi_closure *closure_h,
                               uint32_t state_bytes, uint32_t hdr_bytes,
                               uint32_t sparse_log_off, uint32_t total_bytes)
{
   ffi_closure_t *c = (ffi_closure_t *)closure;
   ffi_closure_t *ch = (ffi_closure_t *)closure_h;
   rt_island_set_variant_a(handle, c != NULL ? c->handle : JIT_HANDLE_INVALID,
                           ch != NULL ? ch->handle : JIT_HANDLE_INVALID,
                           state_bytes, hdr_bytes, sparse_log_off,
                           total_bytes);
}

void x_sv_island_bind_sig_a(void *handle, uint32_t idx, uint32_t a_off,
                            uint32_t a_flags, uint32_t b_bytes, uint32_t x_off)
{
   rt_island_bind_sig_a(handle, idx, a_off, a_flags, b_bytes, x_off);
}

void x_sv_island_add_domain_a(void *handle, uint32_t dom_idx,
                              struct _ffi_closure *ff_closure,
                              struct _ffi_closure *ff_closure_h)
{
   ffi_closure_t *c = (ffi_closure_t *)ff_closure;
   ffi_closure_t *ch = (ffi_closure_t *)ff_closure_h;
   assert(c != NULL && ch != NULL);
   rt_island_add_domain_a(handle, dom_idx, c->handle, ch->handle);
}

void x_sv_island_set_psl(void *handle, uint32_t n_psls, uint32_t hdr_off,
                         uint32_t hdr_bytes, uint32_t ptr_off,
                         uint32_t strong_off, uint32_t strong_nwords,
                         struct _ffi_closure *init_cl)
{
   ffi_closure_t *c = (ffi_closure_t *)init_cl;
   rt_island_set_psl(handle, n_psls, hdr_off, hdr_bytes, ptr_off,
                     strong_off, strong_nwords,
                     c != NULL ? c->handle : JIT_HANDLE_INVALID);
}

void x_sv_island_add_psl(void *handle, uint32_t psl_idx, uint32_t dom_idx,
                         uint32_t mask_off, uint64_t init_mask,
                         uint64_t strong_mask, uint32_t nstates,
                         void *stmt_ptr, void *sym_ident)
{
   rt_island_add_psl(handle, psl_idx, dom_idx, mask_off, init_mask,
                     strong_mask, nstates, (tree_t)stmt_ptr,
                     (ident_t)sym_ident);
}

void x_sv_island_set_psl_cov(void *handle, uint32_t psl_idx, void *qual_ident,
                             uint32_t tag)
{
   rt_island_set_psl_cov(handle, psl_idx, (ident_t)qual_ident, tag);
}

void x_psl_island_fail(void *isl_ptr, uint32_t psl_idx, void *where_obj,
                       const uint8_t *msg, int32_t msg_len)
{
   rt_island_psl_fail(isl_ptr, psl_idx, (object_t *)where_obj, msg, msg_len);
}

void x_psl_island_cover(void *isl_ptr, uint32_t psl_idx,
                        const uint8_t *msg, int32_t msg_len)
{
   rt_island_psl_cover(isl_ptr, psl_idx, msg, msg_len);
}

void x_psl_island_pass(void *isl_ptr, uint32_t psl_idx)
{
   rt_island_psl_pass(isl_ptr, psl_idx);
}

void rt_model_psl_set_signal(rt_model_t *m, rt_scope_t *scope, ident_t label,
                             bool *searched, rt_signal_t **sig_out, bool value)
{
   if (!*searched) {
      if (scope != NULL) {
         ident_t id = ident_prefix(label, ident_new("SIGNAL"), '$');
         for (int i = 0; i < scope->signals.count; i++) {
            rt_signal_t *s = scope->signals.items[i];
            if (tree_ident(s->where) == id) {
               *sig_out = s;
               break;
            }
         }
      }
      *searched = true;
   }

   if (*sig_out != NULL) {
      const uint8_t byte = value;
      sched_deposit(m, *sig_out, &byte, 0, 1, 0, false);
   }
}

void rt_model_psl_diag_fail(rt_model_t *m, rt_scope_t *scope,
                            const uint8_t *msg, int32_t msg_len,
                            object_t *where, ident_t label)
{
   model_thread_t *thread = model_thread(m);
   rt_scope_t *saved_scope = thread->active_scope;
   if (scope != NULL)
      thread->active_scope = scope;
   thread->psl_diag_label = label;
   thread->psl_diag_loc = where != NULL ? where->loc : LOC_INVALID;
   x_assert_fail(msg, msg_len, SEVERITY_ERROR, 0, 0, 0, where);
   thread->psl_diag_label = NULL;
   thread->active_scope = saved_scope;
}

void rt_model_psl_diag_report(rt_model_t *m, rt_scope_t *scope,
                              const uint8_t *msg, int32_t msg_len,
                              object_t *where)
{
   model_thread_t *thread = model_thread(m);
   rt_scope_t *saved_scope = thread->active_scope;
   if (scope != NULL)
      thread->active_scope = scope;
   x_report(msg, msg_len, SEVERITY_NOTE, where);
   thread->active_scope = saved_scope;
}

void x_sv_island_mark_ext_read(sig_shared_t *ss)
{
   if (ss == NULL)
      return;
   ss->flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
   if (unlikely(ss->flags & SIG_F_CORE_BRIDGE))
      rt_svcore_bridge_teardown(get_model(),
                                container_of(ss, rt_signal_t, shared));
   if (unlikely(ss->flags & SIG_F_ISLAND))
      rt_island_on_observer_attached(get_model(),
                                     container_of(ss, rt_signal_t, shared));
}

void x_sv_island_mark_gen_ext_read(void *owner_block, void *decl)
{
   rt_model_t *m = get_model();
   rt_scope_t *scope = find_scope(m, (tree_t)owner_block);
   if (scope == NULL)
      return;
   uint32_t sig_off = 0;
   rt_signal_t *sig = find_signal(scope, (tree_t)decl, &sig_off);
   if (sig != NULL)
      x_sv_island_mark_ext_read(&(sig->shared));
}

typedef struct _sv_nba {
   struct _sv_nba  *next;
   struct _sv_nba **pprev;
   mptr_t           root;     // Keeps the target and new value alive
   size_t           bytes;
   int64_t          offset;
   int64_t          count;
   int64_t          wide;     // Size of a vector held in separate planes
   bool             trigger;  // Trigger an event rather than store
   bool             sparse_wide; // Copy raw words into page-owned buffers
} sv_nba_t;

static sv_nba_t *sv_nba_pending = NULL;

static void async_sv_nba_store(rt_model_t *m, void *arg)
{
   sv_nba_t *n = arg;
   m->sv_poll_mem_dirty = true;

   void **block = *mptr_get(n->root);
   char *dest = block[0];
   const char *value = (const char *)(block + 1);

   if (n->trigger)
      x_sv_event_trigger(dest);
   else if (n->sparse_wide) {
      const bool four = n->wide > 0;
      const uint32_t nwords = (uint32_t)(four ? n->wide : -n->wide);
      const size_t plane_bytes = (size_t)nwords * sizeof(uint64_t);
      const uint64_t *src_base = (const uint64_t *)value;

      for (int p = 0; p < (four ? 2 : 1); p++) {
         uint64_t *old;
         memcpy(&old, dest + p * sizeof(uint64_t), sizeof(uint64_t *));
         if (old == NULL)
            continue;

         const uint64_t *src = src_base + (size_t)p * nwords;
         if (n->count < 0)
            memcpy(old, src, plane_bytes);
         else if (n->count > 0) {
            const int lsb = (int)n->offset;
            for (int64_t i = 0; i < n->count; i++) {
               const uint64_t bit = (src[i / 64] >> (i % 64)) & 1;
               const int at = lsb + (int)i;
               old[at / 64] &= ~(UINT64_C(1) << (at % 64));
               old[at / 64] |= bit << (at % 64);
            }
         }
      }
   }
   else if (n->count < 0)
      memcpy(dest, value, n->bytes);
   else if (n->wide != 0) {
      // The planes of a vector wider than 64 bits are shared so the new
      // bits go into a copy
      const bool four = n->wide > 0;
      const int size = four ? n->wide : -n->wide;
      const size_t nwords = (size + 63) / 64;
      const int lsb = n->offset;

      uint64_t *planes[2] = { NULL, NULL };
      for (int p = 0; p < (four ? 2 : 1); p++) {
         uint64_t *old, *src;
         memcpy(&old, dest + p * sizeof(uint64_t), sizeof(uint64_t *));
         memcpy(&src, value + p * sizeof(uint64_t), sizeof(uint64_t *));

         uint64_t *copy = mspace_alloc(m->mspace, nwords * sizeof(uint64_t));
         if (old != NULL)
            memcpy(copy, old, nwords * sizeof(uint64_t));
         else
            memset(copy, 0, nwords * sizeof(uint64_t));

         for (int64_t i = 0; i < n->count; i++) {
            const uint64_t bit = src == NULL ? 0 : (src[i / 64] >> (i % 64)) & 1;
            const int at = lsb + i;
            copy[at / 64] &= ~(UINT64_C(1) << (at % 64));
            copy[at / 64] |= bit << (at % 64);
         }

         planes[p] = copy;
      }

      for (int p = 0; p < (four ? 2 : 1); p++)
         memcpy(dest + p * sizeof(uint64_t), &planes[p], sizeof(uint64_t *));
   }
   else {
      // The new bits of a part select merge with whatever other assignments
      // in this region have written.  Each word of a vector holds one plane.
      const uint64_t mask = n->count >= 64
         ? ~UINT64_C(0) : (UINT64_C(1) << n->count) - 1;

      for (size_t i = 0; i < n->bytes; i += sizeof(uint64_t)) {
         uint64_t word, bits;
         memcpy(&word, dest + i, sizeof(uint64_t));
         memcpy(&bits, value + i, sizeof(uint64_t));
         word &= ~(mask << n->offset);
         word |= (bits & mask) << n->offset;
         memcpy(dest + i, &word, sizeof(uint64_t));
      }
   }

   mptr_free(m->mspace, &n->root);

   // Forced bits hide the new value (10.6.2)
   if (!n->trigger)
      x_sv_mforce_written(NULL, NULL);

   *n->pprev = n->next;
   if (n->next != NULL)
      n->next->pprev = n->pprev;

   free(n);
}

static void sv_nba_timeout_cb(rt_model_t *m, void *arg)
{
   deferq_do(&m->nonblockq, async_sv_nba_store, arg);
}

void x_sv_nba_store(void *dest, const void *value, int64_t bytes,
                    int64_t offset, int64_t count, int64_t after,
                    int64_t wide)
{
   rt_model_t *m = get_model();

   TRACE("non-blocking store to %p bytes=%"PRIi64" offset=%"PRIi64
         " count=%"PRIi64" after=%"PRIi64, dest, bytes, offset, count, after);

   sv_nba_t *n = xmalloc(sizeof(sv_nba_t));
   n->bytes  = bytes;
   n->offset = offset;
   n->count  = count;
   n->wide   = wide;
   n->trigger = false;
   n->sparse_wide = false;
   n->root   = mptr_new(m->mspace, "non-blocking store");

   void **block = mspace_alloc(m->mspace, sizeof(void *) + bytes);
   block[0] = dest;
   memcpy(block + 1, value, bytes);

   *mptr_get(n->root) = block;

   n->next  = sv_nba_pending;
   n->pprev = &sv_nba_pending;
   if (n->next != NULL)
      n->next->pprev = &n->next;
   sv_nba_pending = n;

   if (after == 0)
      deferq_do(&m->nonblockq, async_sv_nba_store, n);
   else
      model_set_timeout_cb(m, m->now + after, sv_nba_timeout_cb, n);
}

void x_sv_sparse_nba_wide(void *dest, const void *value, int64_t nwords,
                          int64_t is_4state, int64_t offset, int64_t count,
                          int64_t after)
{
   rt_model_t *m = get_model();

   const int nplanes = is_4state ? 2 : 1;
   const size_t plane_bytes = (size_t)nwords * sizeof(uint64_t);
   const size_t total_bytes = (size_t)nplanes * plane_bytes;

   sv_nba_t *n = xmalloc(sizeof(sv_nba_t));
   n->bytes       = total_bytes;
   n->offset      = offset;
   n->count       = count;
   n->wide        = is_4state ? nwords : -nwords;
   n->trigger     = false;
   n->sparse_wide = true;
   n->root        = mptr_new(m->mspace, "non-blocking sparse wide store");

   void **block = mspace_alloc(m->mspace, sizeof(void *) + total_bytes);
   block[0] = dest;
   uint64_t *dst_words = (uint64_t *)(block + 1);
   const uint64_t *const *src_ptrs = value;
   for (int p = 0; p < nplanes; p++) {
      if (src_ptrs[p] != NULL)
         memcpy(dst_words + (size_t)p * nwords, src_ptrs[p], plane_bytes);
      else
         memset(dst_words + (size_t)p * nwords, 0, plane_bytes);
   }

   *mptr_get(n->root) = block;

   n->next  = sv_nba_pending;
   n->pprev = &sv_nba_pending;
   if (n->next != NULL)
      n->next->pprev = &n->next;
   sv_nba_pending = n;

   if (after == 0)
      deferq_do(&m->nonblockq, async_sv_nba_store, n);
   else
      model_set_timeout_cb(m, m->now + after, sv_nba_timeout_cb, n);
}

void x_sv_event_trigger_nba(void *event, int64_t after)
{
   // The event is triggered in the NBA region of this or a later time step

   if (event == NULL)
      return;

   rt_model_t *m = get_model();

   sv_nba_t *n = xmalloc(sizeof(sv_nba_t));
   n->bytes   = 0;
   n->offset  = 0;
   n->count   = 0;
   n->wide    = 0;
   n->trigger     = true;
   n->sparse_wide = false;
   n->root        = mptr_new(m->mspace, "non-blocking trigger");

   void **block = mspace_alloc(m->mspace, sizeof(void *));
   block[0] = event;
   *mptr_get(n->root) = block;

   n->next  = sv_nba_pending;
   n->pprev = &sv_nba_pending;
   if (n->next != NULL)
      n->next->pprev = &n->next;
   sv_nba_pending = n;

   if (after <= 0)
      deferq_do(&m->nonblockq, async_sv_nba_store, n);
   else
      model_set_timeout_cb(m, m->now + after, sv_nba_timeout_cb, n);
}

////////////////////////////////////////////////////////////////////////////////
// Force and release of variables and nets held in memory such as the
// members of an unpacked structure (IEEE 1800-2017 10.6.2)
//
// Each force records the path from the variable to the forced bytes: the
// memory of a structure or array is reached through pointers which change
// when the whole value is assigned.  After every assignment to such a
// variable the forced bits are written again so they hide the new value.
// The value the drivers of a net give the forced bits is kept so release
// can restore it.

#define SV_MFORCE_MAX_STEPS 16

typedef struct {
   void      *root;          // Variable which holds the first pointer
   int        nsteps;        // Number of pointers followed
   intptr_t   off[SV_MFORCE_MAX_STEPS + 1];
   intptr_t   delta[SV_MFORCE_MAX_STEPS];
   size_t     len;           // Bytes from the last offset
   bool       is_net;
   mptr_t     mem;           // Mask, forced value and driven value
} sv_mforce_t;

typedef struct {
   void      *root;
   int        nsteps;
   bool       failed;
   void      *slot[SV_MFORCE_MAX_STEPS];
   intptr_t   off[SV_MFORCE_MAX_STEPS + 1];
   intptr_t   delta[SV_MFORCE_MAX_STEPS];
   void      *last;          // Base of the block reached last
} sv_mforce_path_t;

static A(sv_mforce_t *) sv_mforces = AINIT;
static sv_mforce_path_t sv_mforce_path;

static inline uint8_t *sv_mforce_bytes(sv_mforce_t *f, int which)
{
   // Which is 0 for the mask, 1 for the forced value, 2 for the driven
   // value
   uint8_t *block = *mptr_get(f->mem);
   return block + which * f->len;
}

static uint8_t *sv_mforce_navigate(const sv_mforce_t *f, void **slots)
{
   // The address of the forced bytes now, or NULL if a pointer on the way
   // is null

   char *p = f->root;
   for (int i = 0; i < f->nsteps; i++) {
      if (slots != NULL)
         slots[i] = p;

      char *block = *(char **)p;
      if (block == NULL)
         return NULL;

      p = block + f->delta[i] + f->off[i + 1];
   }

   return (uint8_t *)p;
}

void x_sv_mforce_path(void *ptr, void *base, int64_t op)
{
   sv_mforce_path_t *mp = &sv_mforce_path;

   if (op == 0) {
      // The variable itself
      mp->root   = ptr;
      mp->nsteps = 0;
      mp->failed = false;
      mp->last   = NULL;
      mp->off[0] = 0;
      return;
   }

   // A pointer at PTR to the block whose data starts at BASE
   if (mp->nsteps == SV_MFORCE_MAX_STEPS) {
      mp->failed = true;
      return;
   }

   const int n = mp->nsteps++;
   mp->slot[n] = ptr;
   if (n > 0)
      mp->off[n] = (char *)ptr - (char *)mp->last;
   else if (ptr != mp->root)
      mp->failed = true;   // The variable must hold the first pointer

   char *block = *(char **)ptr;
   mp->delta[n] = block == NULL ? 0 : (char *)base - block;
   mp->last = base;
}

static void sv_mforce_overlap(uint8_t *a, size_t alen, uint8_t *b,
                              size_t blen, size_t *aoff, size_t *boff,
                              size_t *count)
{
   uint8_t *lo = MAX(a, b), *hi = MIN(a + alen, b + blen);
   if (hi <= lo) {
      *count = 0;
      return;
   }

   *aoff = lo - a;
   *boff = lo - b;
   *count = hi - lo;
}

static bool sv_mforce_same(const sv_mforce_t *f, const sv_mforce_path_t *mp,
                           intptr_t roff, size_t len)
{
   if (f->root != mp->root || f->nsteps != mp->nsteps || f->len != len
       || f->off[f->nsteps] != roff)
      return false;

   for (int i = 0; i < f->nsteps; i++) {
      if (f->delta[i] != mp->delta[i] || (i > 0 && f->off[i] != mp->off[i]))
         return false;
   }

   return true;
}

static void sv_mforce_remove_empty(rt_model_t *m)
{
   int wptr = 0;
   for (int i = 0; i < sv_mforces.count; i++) {
      sv_mforce_t *f = sv_mforces.items[i];
      const uint8_t *mask = sv_mforce_bytes(f, 0);
      bool any = false;
      for (size_t j = 0; j < f->len && !any; j++)
         any = mask[j] != 0;

      if (any)
         sv_mforces.items[wptr++] = f;
      else {
         mptr_free(m->mspace, &f->mem);
         free(f);
      }
   }
   ATRIM(sv_mforces, wptr);
}

void x_sv_mforce_region(void *ptr, void *end, const void *maskp, int64_t op,
                        int64_t is_net)
{
   // OP is 0 before the forced value is stored, 1 after, and 2 to release

   rt_model_t *m = get_model();
   sv_mforce_path_t *mp = &sv_mforce_path;

   if (mp->failed || ptr == NULL || end <= ptr)
      return;

   uint8_t *region = ptr;
   const size_t len = (uint8_t *)end - region;
   const intptr_t roff = mp->nsteps == 0 ? (intptr_t)region
      : region - (uint8_t *)mp->last;

   uint8_t *relmask LOCAL = xmalloc(len);
   if (maskp != NULL)
      memcpy(relmask, maskp, len);
   else
      memset(relmask, 0xff, len);

   m->sv_poll_mem_dirty = true;

   if (op == 0) {
      // A net keeps the value of its drivers for the bits not yet forced
      if (!is_net)
         return;

      for (int i = 0; i < sv_mforces.count; i++) {
         if (sv_mforce_same(sv_mforces.items[i], mp, roff, len))
            return;
      }

      // Kept until the force is committed
      sv_mforce_t *f = xcalloc(sizeof(sv_mforce_t));
      f->root   = mp->root;
      f->nsteps = mp->nsteps;
      memcpy(f->off, mp->off, sizeof(f->off));
      memcpy(f->delta, mp->delta, sizeof(f->delta));
      f->off[f->nsteps] = roff;
      f->len    = len;
      f->is_net = true;
      f->mem    = mptr_new(m->mspace, "forced memory");
      *mptr_get(f->mem) = mspace_alloc(m->mspace, 3 * len);
      memset(sv_mforce_bytes(f, 0), 0, len);
      memcpy(sv_mforce_bytes(f, 2), region, len);

      // Bits already forced by another force keep their driven value
      for (int i = 0; i < sv_mforces.count; i++) {
         sv_mforce_t *o = sv_mforces.items[i];
         uint8_t *at = sv_mforce_navigate(o, NULL);
         size_t ooff, noff, count;
         if (at == NULL || !o->is_net)
            continue;
         sv_mforce_overlap(at, o->len, region, len, &ooff, &noff, &count);
         const uint8_t *omask = sv_mforce_bytes(o, 0);
         const uint8_t *odrv = sv_mforce_bytes(o, 2);
         uint8_t *ndrv = sv_mforce_bytes(f, 2);
         for (size_t j = 0; j < count; j++) {
            const uint8_t bits = omask[ooff + j];
            ndrv[noff + j] = (ndrv[noff + j] & ~bits) | (odrv[ooff + j] & bits);
         }
      }

      APUSH(sv_mforces, f);
      return;
   }

   // Bits of other forces which this one covers are no longer theirs
   sv_mforce_t *mine = NULL;
   for (int i = 0; i < sv_mforces.count; i++) {
      sv_mforce_t *o = sv_mforces.items[i];
      if (op == 1 && sv_mforce_same(o, mp, roff, len)) {
         mine = o;
         continue;
      }

      uint8_t *at = sv_mforce_navigate(o, NULL);
      if (at == NULL)
         continue;

      size_t ooff, noff, count;
      sv_mforce_overlap(at, o->len, region, len, &ooff, &noff, &count);

      uint8_t *omask = sv_mforce_bytes(o, 0);
      const uint8_t *odrv = sv_mforce_bytes(o, 2);
      for (size_t j = 0; j < count; j++) {
         const uint8_t bits = omask[ooff + j] & relmask[noff + j];
         if (op == 2 && o->is_net) {
            // A released net has the value of its drivers again
            region[noff + j] = (region[noff + j] & ~bits)
               | (odrv[ooff + j] & bits);
         }
         omask[ooff + j] &= ~bits;
      }
   }

   if (op == 1) {
      if (mine == NULL) {
         mine = xcalloc(sizeof(sv_mforce_t));
         mine->root   = mp->root;
         mine->nsteps = mp->nsteps;
         memcpy(mine->off, mp->off, sizeof(mine->off));
         memcpy(mine->delta, mp->delta, sizeof(mine->delta));
         mine->off[mine->nsteps] = roff;
         mine->len    = len;
         mine->is_net = is_net;
         mine->mem    = mptr_new(m->mspace, "forced memory");
         *mptr_get(mine->mem) = mspace_alloc(m->mspace, 3 * len);
         memset(sv_mforce_bytes(mine, 0), 0, 3 * len);
         APUSH(sv_mforces, mine);
      }

      uint8_t *mask = sv_mforce_bytes(mine, 0);
      uint8_t *fval = sv_mforce_bytes(mine, 1);
      for (size_t j = 0; j < len; j++) {
         mask[j] |= relmask[j];
         fval[j] = (fval[j] & ~relmask[j]) | (region[j] & relmask[j]);
      }
   }

   sv_mforce_remove_empty(m);
}

void x_sv_mforce_vec(void *obj, int64_t width, int64_t nplanes,
                     int64_t msb_off, int64_t count, int64_t op,
                     int64_t is_net)
{
   // Wide VEC2/VEC4 (> 64 bits) stores 1 or 2 pointers to heap bit-plane
   // buffers at OBJ.  Each plane holds uint64_t words in LSB-first order,
   // while MSB_OFF is measured from the leftmost bit.

   sv_mforce_path_t saved = sv_mforce_path;
   if (saved.failed || obj == NULL || width <= 0 || nplanes <= 0
       || count <= 0 || msb_off < 0 || count > width - msb_off)
      return;

   const size_t nwords = (width + 63) / 64;
   const size_t wbytes = nwords * sizeof(uint64_t);
   uint64_t *wmask LOCAL = xcalloc_array(nwords, sizeof(uint64_t));

   const int64_t lsb = width - msb_off - count;
   for (int64_t b = lsb; b < lsb + count; ) {
      const size_t w = b / 64;
      const int off = b % 64;
      const int64_t rem = lsb + count - b;
      const int chunk = MIN(64 - off, rem);
      const uint64_t bits = chunk == 64 ? ~UINT64_C(0)
         : ((UINT64_C(1) << chunk) - 1) << off;
      wmask[w] |= bits;
      b += chunk;
   }

   for (int64_t p = 0; p < nplanes; p++) {
      sv_mforce_path = saved;
      void *slot = (char *)obj + p * sizeof(void *);
      void *plane = *(void **)slot;
      if (plane == NULL)
         continue;

      if (saved.nsteps == 0)
         sv_mforce_path.root = slot;

      x_sv_mforce_path(slot, plane, 1);
      x_sv_mforce_region(plane, (char *)plane + wbytes, wmask, op, is_net);
   }

   sv_mforce_path = saved;
}

void x_sv_mforce_written(void *wptr, void *wend)
{
   // A variable which may have forced bits was assigned: the bytes from
   // WPTR to WEND if known

   if (sv_mforces.count == 0)
      return;

   for (int i = 0; i < sv_mforces.count; i++) {
      sv_mforce_t *f = sv_mforces.items[i];
      void *slots[SV_MFORCE_MAX_STEPS];
      uint8_t *at = sv_mforce_navigate(f, slots);
      if (at == NULL)
         continue;

      const uint8_t *mask = sv_mforce_bytes(f, 0);
      const uint8_t *fval = sv_mforce_bytes(f, 1);
      uint8_t *drv = sv_mforce_bytes(f, 2);

      if (f->is_net && wptr != NULL) {
         // Keep what the driver wrote for when the net is released
         bool whole = false;
         for (int j = 0; j < f->nsteps && !whole; j++)
            whole = (uint8_t *)slots[j] >= (uint8_t *)wptr
               && (uint8_t *)slots[j] < (uint8_t *)wend;

         size_t foff = 0, woff, count = f->len;
         if (!whole)
            sv_mforce_overlap(at, f->len, wptr,
                              (uint8_t *)wend - (uint8_t *)wptr,
                              &foff, &woff, &count);

         for (size_t j = foff; j < foff + count; j++)
            drv[j] = (drv[j] & ~mask[j]) | (at[j] & mask[j]);
      }

      for (size_t j = 0; j < f->len; j++)
         at[j] = (at[j] & ~mask[j]) | (fval[j] & mask[j]);
   }
}

static void sv_mforce_free(rt_model_t *m)
{
   for (int i = 0; i < sv_mforces.count; i++) {
      mptr_free(m->mspace, &sv_mforces.items[i]->mem);
      free(sv_mforces.items[i]);
   }
   ACLEAR(sv_mforces);
}

static void sv_poll_free(rt_model_t *m)
{
   sv_sem_skip_free();

   for (sv_wait_order_t *wo = sv_wait_orders, *next; wo != NULL; wo = next) {
      next = wo->next;
      wo->active = false;
      wo->next = NULL;
   }
   sv_wait_orders = NULL;

   for (sv_nba_t *it = sv_nba_pending, *tmp; it != NULL; it = tmp) {
      tmp = it->next;
      mptr_free(m->mspace, &it->root);
      free(it);
   }
   sv_nba_pending = NULL;

   sv_watch_clear(&sv_watch_pending);
   if (sv_watch_pending.items != NULL
       && sv_watch_pending.items != sv_watch_pending.inline_items)
      free(sv_watch_pending.items);
   sv_watch_pending.items = NULL;
   sv_watch_pending.max = 0;
   sv_watch_never = false;

   for (unsigned i = 0; i < sv_watched_sig_only.count; i++) {
      sv_watch_t *w = sv_watched_sig_only.items[i]->watch;
      if (w != NULL) {
         w->in_watched = 0;
         w->in_dirty_q = 0;
         w->has_defer = 0;
      }
   }
   for (unsigned i = 0; i < sv_watched_mem.count; i++) {
      sv_watch_t *w = sv_watched_mem.items[i].proc->watch;
      if (w != NULL) {
         w->in_watched = 0;
         w->in_dirty_q = 0;
         w->has_defer = 0;
      }
   }

   if (sv_sig_subs != NULL) {
      const void *key;
      void *val;
      for (hash_iter_t it = HASH_BEGIN; hash_iter(sv_sig_subs, &it, &key, &val); ) {
         sv_sig_subs_t *subs = val;
         free(subs->procs);
         free(subs);
      }
      hash_free(sv_sig_subs);
      sv_sig_subs = NULL;
   }

   ACLEAR(sv_pollers);
   ACLEAR(sv_watched_mem);
   ACLEAR(sv_watched_sig_only);
   ACLEAR(sv_watched_defer);
   ACLEAR(sv_sig_dirty_q);
   ACLEAR(sv_wake_buf);
   sv_watched_sig_total = 0;
   sv_sig_dirty_gen = 1;
   ACLEAR(sv_reap);
   ACLEAR(sv_handles);
   ACLEAR(stale_events);
   sv_pollers_woken = 0;
   sv_pollers_kept = 0;
   sv_pollers_fired = 0;
   sv_procs_run = 0;
   sv_suspended_tasks = 0;
   sv_pending_defers = 0;
}

int64_t x_sv_event_triggered(void *event)
{
   if (event == NULL)
      return 0;

   rt_model_t *m = get_model();
   return *(int64_t *)event == m->now + 1;
}

void x_sv_wait_order_begin(int64_t nevents)
{
   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   sv_task_t *t = sv_task_for(proc);
   sv_wait_order_free(t);

   sv_wait_order_t *wo = xcalloc(sizeof(sv_wait_order_t));
   wo->proc = proc;
   wo->cap = nevents > 0 ? (unsigned)nevents : 0;
   if (wo->cap > 0)
      wo->events = xmalloc_array(wo->cap, sizeof(void *));
   t->wait_order = wo;
}

void x_sv_wait_order_add(void *event)
{
   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   sv_task_t *t = sv_task_for(proc);
   sv_wait_order_t *wo = t->wait_order;
   assert(wo != NULL);

   if (wo->nevents == wo->cap) {
      wo->cap = MAX(wo->cap * 2, 4);
      wo->events = xrealloc_array(wo->events, wo->cap, sizeof(void *));
   }
   wo->events[wo->nevents++] = event;
}

int64_t x_sv_wait_order_poll(void)
{
   // Returns 0 while still waiting, 1 on failure, 2 on success

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   rt_model_t *m = get_model();
   sv_task_t *t = sv_task_for(proc);
   sv_wait_order_t *wo = t->wait_order;
   if (wo == NULL)
      return 1;

   if (!wo->started) {
      wo->started = true;
      // IEEE 1800-2017 15.5.4: only the first event may match its persistent
      // triggered state from the current time step
      if (wo->nevents > 0 && x_sv_event_triggered(wo->events[0]))
         wo->pos = 1;

      if (wo->pos >= wo->nevents)
         wo->state = 1;
      else {
         wo->next = sv_wait_orders;
         sv_wait_orders = wo;
         wo->active = true;
         proc_pin(&(proc->wakeable));
      }
   }

   if (wo->state != 0) {
      const int64_t res = wo->state > 0 ? 2 : 1;
      sv_wait_order_free(t);
      return res;
   }

   note_wait(m, proc);
   return 0;
}

void x_sv_event_trigger(void *event)
{
   if (event == NULL)
      return;

   rt_model_t *m = get_model();

   // The state of the event until the end of this time step
   *(int64_t *)event = m->now + 1;

   // Advance any active wait_order statements observing this event
   for (sv_wait_order_t **link = &sv_wait_orders; *link != NULL; ) {
      sv_wait_order_t *wo = *link;
      if (wo->proc->task->suspended) {
         link = &wo->next;
         continue;
      }

      if (wo->events[wo->pos] == event) {
         wo->pos++;
         if (wo->pos == wo->nevents)
            wo->state = 1;
         else {
            link = &wo->next;
            continue;
         }
      }
      else {
         bool later = false;
         for (unsigned j = wo->pos + 1; j < wo->nevents; j++) {
            if (wo->events[j] == event) {
               later = true;
               break;
            }
         }
         if (later)
            wo->state = -1;
         else {
            link = &wo->next;
            continue;
         }
      }

      *link = wo->next;
      wo->next = NULL;
      wo->active = false;
      deltaq_insert_proc(m, 0, wo->proc);
      proc_unpin(&(wo->proc->wakeable));
   }

   if (sv_events == NULL)
      return;

   sv_waiter_t *keep = NULL, **tail = &keep;
   for (sv_waiter_t *w = hash_get(sv_events, event), *next; w; w = next) {
      next = w->next;
      if (w->proc->task->suspended) {
         // Still waiting for the next trigger once it is resumed
         w->next = NULL;
         *tail = w;
         tail = &(w->next);
         continue;
      }

      TRACE("event %p wakes process %s", event, istr(w->proc->name));
      deltaq_insert_proc(m, 0, w->proc);
      w->proc->task->wait_event = NULL;
      proc_unpin(&(w->proc->wakeable));
      free(w);
   }

   hash_put(sv_events, event, keep);
}

static void sv_group_child_gone(rt_model_t *m, sv_group_t *g)
{
   // A child which was killed or disabled has ended like one that ran to
   // completion, so it releases a join_any (IEEE 1800 9.3.2)
   g->live--;
   g->finished++;

   if (g->waiter != NULL) {
      rt_proc_t *waiter = g->waiter;
      g->waiter = NULL;
      if (!waiter->wakeable.zombie)
         deltaq_insert_proc(m, 0, waiter);
   }
}

static void sv_task_finish(rt_model_t *m, sv_task_t *t, bool completed)
{
   if (t->done)
      return;

   t->done = true;

   if (t->proc->wakeable.forked) {
      t->proc->wakeable.zombie = true;
      APUSH(sv_reap, t->proc);
   }

   if (t->frame != NULL)
      mptr_free(m->mspace, &t->frame);

   for (unsigned i = 0; i < t->nawaiters; i++) {
      if (!t->awaiters[i]->wakeable.zombie)
         deltaq_insert_proc(m, 0, t->awaiters[i]);
      proc_unpin(&(t->awaiters[i]->wakeable));
   }

   free(t->awaiters);
   t->awaiters = NULL;
   t->nawaiters = 0;

   if (t->group != NULL)
      sv_group_child_gone(m, t->group);

   sv_task_t *p = t->parent;
   if (p != NULL && !t->detached) {
      p->live_children--;
      if (p->live_children == 0 && p->waiter != NULL) {
         rt_proc_t *waiter = p->waiter;
         p->waiter = NULL;
         if (!waiter->wakeable.zombie)
            deltaq_insert_proc(m, 0, waiter);
      }
   }

   for (sv_task_t *anc = t; anc != NULL; anc = anc->parent) {
      sv_group_t *ag = anc->group;
      if (ag != NULL) {
         assert(ag->subtree_live > 0);
         if (--ag->subtree_live == 0 && ag->ended)
            sv_group_deactivate(ag);
      }
      if (anc->detached)
         break;
   }
}

static void sv_task_kill_tree(rt_model_t *m, sv_task_t *t);

static void sv_task_kill(rt_model_t *m, sv_task_t *t)
{
   // The process may still be scheduled or waiting on a trigger so it is
   // marked to do nothing when it next runs

   t->proc->wakeable.zombie = true;
   t->killed = true;
   if (t->suspended) {
      t->suspended = false;
      sv_suspended_tasks--;
   }

   dpi_proc_killed(t->proc);

   if (t->handle != 0)
      sv_handles.items[t->handle - 1].killed = true;

   sv_poller_remove(t->proc);

   if (t->wait_event != NULL) {
      sv_event_forget(t->proc, t->wait_event);
      t->wait_event = NULL;
   }

   sv_wait_order_free(t);

   if (t->wait_count != NULL) {
      (*t->wait_count)--;   // No longer waiting for a message
      t->wait_count = NULL;
   }

   if (t->sem_serving != NULL)
      sv_sem_forget(t);

   while (t->nregs > 0) {
      const unsigned before = t->nregs;
      clear_event(m, t->regs[before - 1], &(t->proc->wakeable));
      if (t->nregs == before)
         t->nregs--;
   }

   if (t->proc->tlab != NULL && t->proc != get_active_proc()) {
      tlab_release(m->jit, t->proc->tlab);
      t->proc->tlab = NULL;
   }

   for (sv_task_t *c = t->first_child; c != NULL; ) {
      sv_task_t *next = c->next_sibling;
      if (!c->detached)
         sv_task_kill_tree(m, c);
      c = next;
   }

   sv_task_finish(m, t, false);
   sv_task_detach_groups(t);
}

static void sv_task_kill_tree(rt_model_t *m, sv_task_t *t)
{
   // A task which has finished may still have running descendants

   if (!t->done)
      sv_task_kill(m, t);
   else {
      for (sv_task_t *c = t->first_child; c != NULL; c = c->next_sibling)
         sv_task_kill_tree(m, c);
   }
}

static void sv_proc_free(rt_model_t *m, rt_proc_t *p)
{
   sv_task_t *t = p->task;

   if (t->handle != 0)
      sv_handles.items[t->handle - 1].task = NULL;

   if (t->prev_sibling != NULL)
      t->prev_sibling->next_sibling = t->next_sibling;
   else
      t->parent->first_child = t->next_sibling;

   if (t->next_sibling != NULL)
      t->next_sibling->prev_sibling = t->prev_sibling;

   rt_scope_t *s = p->scope;
   assert(s->procs.items[p->scope_idx] == p);
   rt_proc_t *last = s->procs.items[--s->procs.count];
   s->procs.items[p->scope_idx] = last;
   last->scope_idx = p->scope_idx;

   mptr_free(m->mspace, &(p->privdata));
   tlab_release(m->jit, p->tlab);
   sv_task_destroy(m, p);
   sv_watch_free(p->watch);
   free(p);
}

static void sv_reap_procs(rt_model_t *m)
{
   // Frees the forked processes that nothing refers to any longer

   assert(get_active_proc() == NULL);

   unsigned keep = 0;
   for (unsigned i = 0; i < sv_reap.count; i++) {
      rt_proc_t *p = sv_reap.items[i];
      const sv_task_t *t = p->task;

      if (p->regs == PROC_REGS_MAX || t->parent == NULL)
         continue;   // Never freed
      else if (p->wakeable.pending || p->wakeable.delayed
               || t->first_child != NULL || p->regs > 0)
         sv_reap.items[keep++] = p;
      else
         sv_proc_free(m, p);
   }

   sv_reap.count = keep;
   sv_reap_next = MAX(256, keep * 2);
}

static void async_spawn_process(rt_model_t *m, void *arg)
{
   sv_task_t *task = arg;
   rt_proc_t *proc = task->proc;

   assert(proc->wakeable.pending);
   proc->wakeable.pending = false;

   if (proc->wakeable.zombie)
      return;   // Disabled before it could start

   model_thread_t *thread = model_thread(m);
   tlab_t *saved = thread->tlab;
   thread->tlab = NULL;

   reset_process_state(m, proc);

   thread->tlab = saved;

   // Runs until it first blocks before any other process
   run_process(m, proc);
   m->quiet.next_is_delta = true;

   // The state of the process now keeps the frame alive
   mptr_free(m->mspace, &task->frame);
}

void *x_sv_fork_begin(void)
{
   sv_group_t *g = xcalloc(sizeof(sv_group_t));
   g->refs = 1;
   g->all_idx = -1;
   g->named_idx = -1;
   sv_all_groups_add(g);
   rt_proc_t *proc = get_active_proc();
   if (proc != NULL)
      sv_task_group_link(sv_task_for(proc), g);
   return g;
}

void x_sv_fork_detach(void *arg)
{
   sv_group_t *g = arg;
   g->detached = true;
}

void x_sv_fork_name(void *arg, int64_t label)
{
   // Allows a fork to be disabled by name from any process in the scope

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   sv_group_t *g = arg;
   g->name_label = label;
   sv_named_groups_add(g, proc->scope, label);
}

static void sv_task_interrupt(rt_model_t *m, sv_task_t *t);
static bool sv_task_in_block(const sv_task_t *t, int64_t label);
static void sv_task_defer_disable(sv_task_t *t, int64_t label);
static void sv_task_kill_block_children(rt_model_t *m, sv_task_t *owner,
                                        int64_t label);

static rt_scope_t *sv_find_scope_by_hash(rt_scope_t *s, int64_t scope_hash)
{
   if (s == NULL)
      return NULL;
   if (s->name != NULL && vlog_label_hash(s->name) == scope_hash)
      return s;
   for (unsigned i = 0; i < s->children.count; i++) {
      rt_scope_t *found = sv_find_scope_by_hash(s->children.items[i], scope_hash);
      if (found != NULL)
         return found;
   }
   return NULL;
}

static bool sv_disable_named_groups(rt_model_t *m, rt_scope_t *scope,
                                    int64_t label, sv_group_t *skip)
{
   if (sv_named_groups.count == 0)
      return false;

   sv_group_t *stack_matches[8];
   sv_group_t **matches = stack_matches;
   int cap = ARRAY_LEN(stack_matches);
   int nmatch = 0;

   for (int i = 0; i < sv_named_groups.count; i++) {
      const sv_named_t *n = &(sv_named_groups.items[i]);
      if (n->scope == scope && n->label == label && n->group != skip) {
         if (nmatch == cap) {
            cap *= 2;
            if (matches == stack_matches) {
               matches = xmalloc_array(cap, sizeof(sv_group_t *));
               memcpy(matches, stack_matches, nmatch * sizeof(sv_group_t *));
            }
            else
               matches = xrealloc_array(matches, cap, sizeof(sv_group_t *));
         }
         n->group->refs++;
         matches[nmatch++] = n->group;
      }
   }

   for (int i = 0; i < nmatch; i++) {
      sv_group_t *og = matches[i];
      sv_task_t *op = og->parent;
      if (op != NULL) {
         for (sv_task_t *c = op->first_child; c != NULL; ) {
            sv_task_t *next = c->next_sibling;
            if (c->group == og && !c->killed)
               sv_task_kill_tree(m, c);
            c = next;
         }
      }
      sv_group_unref(og);
   }

   if (matches != stack_matches)
      free(matches);

   return nmatch > 0;
}

static int64_t sv_fork_disable_in_scope(rt_proc_t *proc, rt_scope_t *scope,
                                        int64_t label)
{
   if (proc == NULL || scope == NULL)
      return 0;

   rt_model_t *m = get_model();

   if (sv_disable_named_groups(m, scope, label, NULL))
      return sv_task_for(proc)->killed;

   // A named block executed by a forked process
   for (int i = scope->procs.count - 1; i >= 0; i--) {
      rt_proc_t *p = scope->procs.items[i];
      if (p == proc || !p->wakeable.forked || p->task == NULL)
         continue;

      sv_task_t *t = p->task;
      if (t->block_label == label && !t->done && !t->killed)
         sv_task_kill_tree(m, t);
   }

   // A named block of another process of the target scope which is
   // suspended inside it (9.6.2)
   sv_task_t *self = sv_task_for(proc);
   for (unsigned i = 0; i < sv_marked_tasks.count; i++) {
      sv_task_t *t = sv_marked_tasks.items[i];
      if (t == self || t->proc->scope != scope || t->done
          || t->killed || !sv_task_in_block(t, label))
         continue;

      t->disabled = label;
      sv_task_defer_disable(t, label);
      sv_task_kill_block_children(m, t, label);
      sv_task_interrupt(m, t);
   }

   return self->killed;
}

int64_t x_sv_fork_disable_name(int64_t label)
{
   // Returns non-zero if the caller has been stopped

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   return sv_fork_disable_in_scope(proc, proc->scope, label);
}

int64_t x_sv_fork_disable_scope(int64_t label, int64_t scope_hash)
{
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   rt_scope_t *target = sv_find_scope_by_hash(get_model()->root, scope_hash);
   return sv_fork_disable_in_scope(proc, target, label);
}

void x_sv_fork_block(void *arg, int64_t label)
{
   sv_group_t *g = arg;
   g->block_labels = xrealloc_array(g->block_labels, g->nblocks + 1,
                                    sizeof(int64_t));
   g->block_labels[g->nblocks++] = label;
}

static bool sv_group_in_block(const sv_group_t *g, int64_t label)
{
   if (g == NULL)
      return false;
   for (int i = 0; i < g->nblocks; i++) {
      if (g->block_labels[i] == label)
         return true;
   }
   return false;
}

static void sv_task_kill_block_children(rt_model_t *m, sv_task_t *owner,
                                        int64_t label)
{
   if (owner == NULL || label == 0)
      return;

   for (sv_task_t *c = owner->first_child; c != NULL; ) {
      sv_task_t *next = c->next_sibling;
      if (!c->detached && !c->killed && sv_group_in_block(c->group, label))
         sv_task_kill_tree(m, c);
      c = next;
   }
}

int64_t x_sv_fork_disable_block(int64_t label)
{
   // Stop forked children launched by the caller inside the named block
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   sv_task_kill_block_children(get_model(), sv_task_for(proc), label);
   return 0;
}

void x_sv_fork_end(void *arg)
{
   sv_group_t *g = arg;
   if (!g->ended) {
      g->ended = true;
      if (g->subtree_live == 0)
         sv_group_deactivate(g);
      sv_group_unref(g);
   }
}

int64_t x_sv_fork_wait(void *arg, int64_t mode)
{
   // Returns non-zero if the caller must suspend

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   sv_task_t *t = sv_task_for(proc);
   if (t->disabled != 0) {
      if (mode == 2)
         t->waiter = NULL;
      else if (arg != NULL) {
         sv_group_t *g = arg;
         if (g->waiter == proc)
            g->waiter = NULL;
      }
      return 0;
   }

   if (mode == 2) {
      if (t->live_children == 0)
         return 0;

      t->waiter = proc;
      return 1;
   }

   sv_group_t *g = arg;
   if (g->live == 0 || (mode == 1 && g->finished > 0))
      return 0;

   g->waiter = proc;
   return 1;
}

void x_sv_fork_finish(void)
{
   // Called at the end of a forked statement or an initial process

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   if (!proc->wakeable.forked && proc->task == NULL)
      return;

   sv_task_finish(get_model(), sv_task_for(proc), true);
}

void x_sv_fork_disable(void)
{
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return;

   rt_model_t *m = get_model();
   sv_task_t *t = sv_task_for(proc);
   for (sv_task_t *c = t->first_child; c != NULL; c = c->next_sibling) {
      if (!c->detached)
         sv_task_kill_tree(m, c);
   }
}

static void sv_task_interrupt(rt_model_t *m, sv_task_t *t)
{
   // Wakes a process suspended in a wait statement so it can unwind

   rt_proc_t *proc = t->proc;
   sv_poller_remove(proc);
   sv_wait_order_free(t);

   if (proc->wakeable.pending) {
      // Already scheduled to run, perhaps to poll its wait which would
      // otherwise be skipped as nothing it reads has changed
      proc->wakeable.interrupted = true;
      return;
   }

   if (proc->wakeable.delayed) {
      proc->wakeable.delayed = false;
      const stale_event_t stale = { proc, proc->wake_at };
      APUSH(stale_events, stale);
   }

   if (sv_events != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN; hash_iter(sv_events, &it, &key, &value); ) {
         sv_waiter_t **link = (sv_waiter_t **)&value;
         while (*link != NULL) {
            sv_waiter_t *w = *link;
            if (w->proc == proc) {
               *link = w->next;
               t->wait_event = NULL;
               proc_unpin(&(proc->wakeable));
               free(w);
            }
            else
               link = &(w->next);
         }

         if (value != hash_get(sv_events, key))
            hash_put(sv_events, key, value);
      }
   }

   proc->wakeable.interrupted = true;
   deltaq_insert_proc(m, 0, proc);
}

void x_sv_wait_mark(int64_t label, int64_t first)
{
   // Records the named blocks around the wait the caller suspends in

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   sv_task_t *t = sv_task_for(proc);
   if (first)
      t->nmarks = 0;

   if (t->nmarks < ARRAY_LEN(t->marks))
      t->marks[t->nmarks++] = label;

   t->marked = true;

   if (!t->listed) {
      t->listed = true;
      APUSH(sv_marked_tasks, t);
   }
}

static bool sv_task_has_mark(const sv_task_t *t, int64_t label)
{
   for (unsigned i = 0; i < t->nmarks; i++) {
      if (t->marks[i] == label)
         return true;
   }

   return false;
}

static bool sv_task_in_block(const sv_task_t *t, int64_t label)
{
   return t->marked && sv_task_has_mark(t, label);
}

int64_t x_sv_fork_disable_group(int64_t depth, int64_t label)
{
   // Stops every process forked by the same fork as the caller or, for
   // a larger depth, as one of its ancestors

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   rt_model_t *m = get_model();
   sv_task_t *t = sv_task_for(proc);
   for (int64_t i = 1; i < depth && t->parent != NULL; i++)
      t = t->parent;

   sv_group_t *g = t->group;
   sv_task_t *parent = t->parent;
   if (g == NULL || parent == NULL)
      return 0;

   // Capture before sv_task_kill_tree may deactivate g via sv_task_finish
   const int64_t fname = g->name_label;

   // The parent only unwinds if it is still waiting inside the block
   const bool joining = parent->proc == g->waiter;
   const bool interrupt = label != 0 && !joining && sv_task_in_block(parent, label);

   if (label != 0 && (joining || interrupt))
      parent->disabled = label;

   for (sv_task_t *c = parent->first_child; c != NULL; ) {
      sv_task_t *next = c->next_sibling;
      if (c->group == g)
         sv_task_kill_tree(m, c);
      c = next;
   }

   if (label != 0)
      sv_task_kill_block_children(m, parent, label);

   // IEEE 1800-2023 9.6.2: disabling a named fork inside an automatic task
   // disables all concurrent invocations of that fork in the same scope
   if (label == 0 && fname != 0 && proc->scope != NULL)
      sv_disable_named_groups(m, proc->scope, fname, g);

   if (interrupt)
      sv_task_interrupt(m, parent);

   return 1;
}

void x_sv_sem_resumed(void)
{
   // A get of a semaphore runs again after it waited: it gives up its
   // ticket if a block around it was disabled and it now unwinds

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL || proc->task == NULL)
      return;

   sv_task_t *t = proc->task;
   if (t->sem_serving == NULL)
      return;
   else if (t->disabled != 0 && sv_task_has_mark(t, t->disabled))
      sv_sem_forget(t);
   else
      t->sem_serving = NULL;
}

int64_t x_sv_fork_disabled(void)
{
   // Label of the block which a forked process disabled, or zero

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return 0;

   sv_task_t *t = sv_task_for(proc);
   const int64_t label = t->disabled;
   t->disabled = 0;
   t->marked = false;
   return label;
}

rt_proc_t *model_defer_note(uint32_t *runs, uint32_t *seq)
{
   // The process which evaluates a deferred assertion, kept until its
   // report matures

   rt_proc_t *proc = get_active_proc();
   if (proc == NULL) {
      *runs = *seq = 0;
      return NULL;
   }

   sv_task_t *t = sv_task_for(proc);
   *runs = t->runs;
   *seq = ++t->dseq;
   t->pending_defers++;
   sv_pending_defers++;
   proc_pin(&(proc->wakeable));
   return proc;
}

bool model_defer_live(rt_proc_t *proc, uint32_t runs, uint32_t seq,
                      const int64_t *scopes, unsigned nscopes)
{
   // A pending deferred assertion report is discarded when its process
   // has resumed or been killed since the evaluation, or when a block
   // that contains it or its label has been disabled (16.4.4)

   if (proc == NULL)
      return true;

   sv_task_t *t = proc->task;
   if (t != NULL && t->pending_defers > 0) {
      t->pending_defers--;
      sv_pending_defers--;
   }
   bool live = t != NULL && t->runs == runs && !t->killed;
   for (unsigned i = 0; live && i < t->ndis; i++) {
      if (t->dis[i].seq < seq)
         continue;

      for (unsigned j = 0; j < nscopes; j++) {
         if (scopes[j] == t->dis[i].label)
            live = false;
      }
   }

   proc_unpin(&(proc->wakeable));
   return live;
}

static void sv_task_defer_disable(sv_task_t *t, int64_t label)
{
   // Reports pending in the block with this name are cancelled

   const int64_t folded = label & 0x7fffffff;
   for (unsigned i = 0; i < t->ndis; i++) {
      if (t->dis[i].label == folded) {
         t->dis[i].seq = t->dseq;
         return;
      }
   }

   if (t->ndis == t->maxdis) {
      t->maxdis = MAX(t->maxdis * 2, 4);
      t->dis = xrealloc_array(t->dis, t->maxdis, sizeof(t->dis[0]));
   }

   t->dis[t->ndis].label = folded;
   t->dis[t->ndis].seq = t->dseq;
   t->ndis++;
}

int64_t x_sv_defer_disable(int64_t label)
{
   rt_proc_t *proc = get_active_proc();
   if (proc != NULL)
      sv_task_defer_disable(sv_task_for(proc), label);

   return 0;
}

void *x_sv_process_self(void)
{
   // There is no process while static variables are being initialised
   rt_proc_t *proc = get_active_proc();
   if (proc == NULL)
      return NULL;

   sv_task_t *t = sv_task_for(proc);
   if (t->handle == 0) {
      sv_handle_t h = { .task = t };
      APUSH(sv_handles, h);
      t->handle = sv_handles.count;
   }

   return (void *)(uintptr_t)t->handle;
}

static sv_handle_t *sv_process_handle(void *arg)
{
   const uintptr_t id = (uintptr_t)arg;
   if (id == 0)
      jit_msg(NULL, DIAG_FATAL, "null process handle");

   assert(id <= sv_handles.count);
   return &(sv_handles.items[id - 1]);
}

int64_t x_sv_process_status(void *arg)
{
   // Matches the values of process::state

   sv_handle_t *h = sv_process_handle(arg);
   sv_task_t *t = h->task;

   if (h->killed)
      return 4;
   else if (t == NULL || t->done)
      return 0;
   else if (t->suspended)
      return 3;
   else if (t->proc == get_active_proc())
      return 1;
   else
      return 2;
}

int64_t x_sv_process_suspend(void *arg)
{
   // Returns non-zero if the caller suspended itself and must stop

   sv_task_t *t = sv_process_handle(arg)->task;
   if (t == NULL || t->done || t->suspended)
      return 0;

   t->suspended = true;
   sv_suspended_tasks++;
   get_model()->sv_poll_susp_dirty = true;

   if (t->proc == get_active_proc()) {
      t->missed = true;
      return 1;
   }

   return 0;
}

int64_t x_sv_process_resume(void *arg)
{
   sv_task_t *t = sv_process_handle(arg)->task;
   if (t == NULL || t->done || !t->suspended)
      return 0;

   t->suspended = false;
   sv_suspended_tasks--;

   if (t->missed) {
      t->missed = false;
      deltaq_insert_proc(get_model(), 0, t->proc);
   }

   return 0;
}

int64_t x_sv_process_kill(void *arg)
{
   // Returns non-zero if the caller has killed itself and must stop

   sv_task_t *t = sv_process_handle(arg)->task;
   if (t == NULL)
      return 0;

   rt_model_t *m = get_model();
   if (t->done) {
      // IEEE 1800-2023 9.7: killing a finished process still kills live
      // descendants without changing its own FINISHED status
      sv_task_kill_tree(m, t);
      return 0;
   }

   // The process may be one that was not forked
   t->proc->wakeable.forked = true;

   sv_task_kill(m, t);

   return t->proc == get_active_proc();
}

int64_t x_sv_process_await(void *arg)
{
   // Returns non-zero if the caller must suspend

   sv_task_t *t = sv_process_handle(arg)->task;
   if (t == NULL || t->done)
      return 0;

   rt_proc_t *proc = get_active_proc();
   assert(proc != NULL);

   if (t->proc == proc) {
      jit_msg(NULL, DIAG_FATAL, "a process cannot await itself");
      return 0;
   }

   for (unsigned i = 0; i < t->nawaiters; i++) {
      if (t->awaiters[i] == proc)
         return 1;   // Woken for some other reason
   }

   t->awaiters = xrealloc_array(t->awaiters, t->nawaiters + 1,
                                sizeof(rt_proc_t *));
   t->awaiters[t->nawaiters++] = proc;
   proc_pin(&(proc->wakeable));
   return 1;
}

void x_sv_spawn(const ffi_closure_t *closure, void *group, int64_t label)
{
   rt_model_t *m = get_model();

   if (get_active_proc() == NULL) {
      // 13.4.4: the error may be given at compile time or run time
      jit_msg(NULL, DIAG_ERROR, "fork-join_none in a function is only "
              "allowed in a process created by an initial or always "
              "procedure, not during initialisation of a variable");
      return;
   }

   rt_proc_t *parent = get_active_proc();

   TRACE("spawn process %pi", jit_get_name(m->jit, closure->handle));

   rt_scope_t *s = parent->scope;

   LOCAL_TEXT_BUF tb = tb_new();
   get_path_name(s, tb);

   rt_proc_t *p = xcalloc_flex(sizeof(rt_proc_t), closure->nargs - 1,
                               sizeof(jit_scalar_t));

   p->where    = parent->where;
   p->scope    = s;
   p->privdata = mptr_new(m->mspace, "process privdata");

   ffi_copy_closure(&p->closure, closure);

   p->wakeable.kind      = W_PROC;
   p->wakeable.pending   = false;
   p->wakeable.postponed = false;
   p->wakeable.delayed   = false;
   p->wakeable.forked    = true;
   p->wakeable.reactive  = parent->wakeable.reactive;

   setup_process(m, p, tb_get(tb));

   p->scope_idx = s->procs.count;
   APUSH(s->procs, p);

   sv_task_t *pt = sv_task_for(parent);
   sv_task_t *task = sv_task_for(p);
   task->parent = pt;
   task->group = group;
   task->block_label = label;
   task->rng = sv_rng_child(pt);
   task->next_sibling = pt->first_child;
   task->prev_sibling = NULL;
   if (pt->first_child != NULL)
      pt->first_child->prev_sibling = task;
   pt->first_child = task;
   sv_group_t *g = group;
   assert(g != NULL);
   g->refs++;
   g->live++;

   task->detached = g->detached;
   for (sv_task_t *anc = task; anc != NULL; anc = anc->parent) {
      if (anc->group != NULL)
         anc->group->subtree_live++;
      if (anc->detached)
         break;
   }
   if (!g->detached)
      pt->live_children++;

   // Only the process state is a root for the garbage collector and it
   // has not been created yet so keep the captured frame alive until then
   task->frame = mptr_new(m->mspace, "fork frame");
   *mptr_get(task->frame) = closure->args[0].pointer;

   set_pending(&p->wakeable);
   deferq_do(&m->spawnq, async_spawn_process, task);
   m->quiet.next_is_delta = true;
}

void *x_function_trigger(jit_handle_t handle, unsigned nargs,
                         const jit_scalar_t *args)
{
   rt_model_t *m = get_model();

   if (nargs == 3) {
      const ident_t id_rising = well_known(W_IEEE_1164_RISING_EDGE);
      const ident_t id_falling = well_known(W_IEEE_1164_FALLING_EDGE);
      ident_t name = jit_get_name(m->jit, handle);
      if (name == id_rising || name == id_falling) {
         sig_shared_t *ss = args[1].pointer;
         rt_signal_t *s = container_of(ss, rt_signal_t, shared);
         if (!(s->shared.flags & SIG_F_PACKED) && s->nexus.size == 1) {
            const trigger_kind_t kind = (name == id_rising)
               ? STD_RISING_TRIGGER : STD_FALLING_TRIGGER;
            const uint32_t offset = args[2].integer;
            const uint64_t hash = mix_bits_64(s) ^ mix_bits_32(offset)
               ^ mix_bits_32(kind);
            const jit_scalar_t eargs[] = {
               { .pointer = s },
               { .integer = offset }
            };
            return new_trigger(m, kind, hash, JIT_HANDLE_INVALID, 2, eargs);
         }
      }
   }

   uint64_t hash = mix_bits_32(handle);
   for (int i = 0; i < nargs; i++)
      hash ^= mix_bits_64(args[i].integer);

   TRACE("function trigger %s nargs=%u hash=%"PRIx64,
         istr(jit_get_name(m->jit, handle)), nargs, hash);

   return new_trigger(m, FUNC_TRIGGER, hash, handle, nargs, args);
}

rt_trigger_t *x_or_trigger(rt_trigger_t *left, rt_trigger_t *right)
{
   rt_model_t *m = get_model();

   uint64_t hash = mix_bits_64(left) ^ mix_bits_64(right);

   TRACE("or trigger %p %p hash=%"PRIx64, left, right, hash);

   const jit_scalar_t args[] = {
      { .pointer = left < right ? left : right },
      { .pointer = left < right ? right : left }
   };

   return new_trigger(m, OR_TRIGGER, hash, JIT_HANDLE_INVALID, 2, args);
}

void *x_cmp_trigger(sig_shared_t *ss, uint32_t offset, int64_t right)
{
   ss->flags &= ~SIG_F_FAST_DIRECT;
   rt_model_t *m = get_model();
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   uint64_t hash = mix_bits_64(s) ^ mix_bits_32(offset) ^ mix_bits_64(right);

   TRACE("cmp trigger %s+%d right=%"PRIi64" hash=%"PRIx64,
         istr(tree_ident(s->where)), offset, right, hash);

   const jit_scalar_t args[] = {
      { .pointer = s },
      { .integer = offset },
      { .integer = right }
   };

   return new_trigger(m, CMP_TRIGGER, hash, JIT_HANDLE_INVALID, 3, args);
}

void *x_level_trigger(sig_shared_t *ss, uint32_t offset, int32_t count)
{
   ss->flags &= ~SIG_F_FAST_DIRECT;
   rt_model_t *m = get_model();
   rt_signal_t *s = container_of(ss, rt_signal_t, shared);

   uint64_t hash = mix_bits_64(s) ^ mix_bits_32(offset) ^ mix_bits_32(count);

   TRACE("level trigger %s+%d count=%d hash=%"PRIx64,
         istr(tree_ident(s->where)), offset, count, hash);

   const jit_scalar_t args[] = {
      { .pointer = s },
      { .integer = offset },
      { .integer = count }
   };

   return new_trigger(m, LEVEL_TRIGGER, hash, JIT_HANDLE_INVALID, 3, args);
}

void x_add_trigger(void *ptr)
{
   TRACE("add trigger %p", ptr);

   rt_wakeable_t *obj = get_active_wakeable();
   assert(obj->trigger == NULL);

   obj->trigger = ptr;
}

void x_instance_name(attr_kind_t kind, text_buf_t *tb)
{
   rt_model_t *m = get_model();
   rt_scope_t *s = get_active_scope(m);

   switch (kind) {
   case ATTR_INSTANCE_NAME:
      get_instance_name(s, tb);
      break;
   case ATTR_PATH_NAME:
      get_path_name(s, tb);
      break;
   default:
      should_not_reach_here();
   }
}

int32_t *x_get_counters(jit_handle_t handle)
{
   rt_model_t *m = get_model();
   ident_t name = jit_get_name(m->jit, handle);

   return cover_get_counters(m->cover, name);
}

void x_timing_check(int64_t stamp, int64_t limit, object_t *where)
{
   diag_t *d = diag_new(DIAG_ERROR, &(where->loc));

   vlog_node_t v = vlog_from_object(where);
   assert(v != NULL);
   assert(vlog_kind(v) == V_TCHECK);

   static const char *names[] = {
      [V_TCHECK_SETUP]    = "$setup",
      [V_TCHECK_HOLD]     = "$hold",
      [V_TCHECK_RECOVERY] = "$recovery",
      [V_TCHECK_REMOVAL]  = "$removal",
      [V_TCHECK_SETUPHOLD] = "$setuphold",
      [V_TCHECK_RECREM]   = "$recrem",
      [V_TCHECK_SKEW]     = "$skew",
      [V_TCHECK_WIDTH]    = "$width",
      [V_TCHECK_PERIOD]   = "$period",
   };

   rt_model_t *m = get_model();

   LOCAL_TEXT_BUF tb = tb_new();
   get_instance_name(get_active_scope(m), tb);

   char stamp_buf[32], now_buf[32], limit_buf[32];
   fmt_time_r(stamp_buf, sizeof(stamp_buf), stamp, "");
   fmt_time_r(now_buf, sizeof(now_buf), model_now(m, NULL), "");
   fmt_time_r(limit_buf, sizeof(limit_buf), limit, "");

   diag_printf(d, "timing check violation: %s(%s, %s, %s)",
               names[vlog_subkind(v)], stamp_buf, now_buf, limit_buf);
   diag_hint(d, NULL, "instance '%s'", tb_get(tb));

   emit_vhdl_diag(d, SEVERITY_ERROR);
}

////////////////////////////////////////////////////////////////////////////////
// Table-driven C runtime module path delay stage (IEEE 1800-2017 30.4-30.7)

typedef struct {
   rt_signal_t *sig;
   rt_nexus_t  *nexus;
   uint32_t     offset;
   uint32_t     count;
} rt_path_src_t;

typedef struct {
   rt_signal_t *sig;
   rt_nexus_t  *nexus;     // Cached when count == 1
   uint32_t     offset;
   uint32_t     count;
   uint32_t     base_bit;
} rt_path_dst_t;

struct _rt_path_stage {
   const rt_path_shape_hdr_t  *shdr;
   const rt_path_shape_path_t *paths;
   const rt_path_stamp_desc_t *stamps_desc;
   const rt_path_bit_desc_t   *bits;
   const rt_path_inst_t       *insts;
   const uint16_t             *peers;
   const rt_path_vals_hdr_t   *vhdr;
   const rt_path_val_entry_t  *ventries;
   const int64_t              *vpool;
   uint32_t                    cval_off;
   rt_signal_t                *port_sig;
   uint32_t                    port_offset;
   bool                        inited;
   bool                        hosted;
   bool                        watches_attached;
   bool                        use_cval;
   bool                        has_error_ne_reject;
   bool                        vals_owned;
   uint32_t                    patch_uid;
   rt_path_src_t              *srcs;
   rt_path_dst_t              *dsts;
   int64_t                    *stamps;
   uint8_t                    *prev;
   ffi_closure_t              *cond_cl;
   rt_proc_t                   driver_id;
};

static inline uint8_t pd_vhdl_to_4state(uint8_t v)
{
   static const uint8_t map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   return v < 9 ? map[v] : 3;
}

static inline uint8_t pd_read_bit(const rt_signal_t *s, uint32_t offset,
                                  bool is_vhdl)
{
   if (unlikely(s->shared.flags & SIG_F_PACKED))
      return packed_read_sv_bit(s, offset);
   const uint8_t raw = s->shared.data[offset];
   return unlikely(is_vhdl) ? pd_vhdl_to_4state(raw) : (raw & 3u);
}

static inline uint8_t pd_read_last_bit(const rt_signal_t *s, uint32_t offset,
                                       bool is_vhdl)
{
   if (unlikely(s->shared.flags & SIG_F_PACKED)) {
      const uint32_t width = s->bit_width;
      const uint32_t bit = width - 1 - offset;
      const int nwords = (width + 63) / 64;
      const uint64_t *abits = (const uint64_t *)(s->shared.data + s->shared.size);
      const uint64_t *bbits = (s->shared.flags & SIG_F_PACKED4)
         ? abits + nwords : NULL;
      const uint64_t a = (abits[bit / 64] >> (bit % 64)) & 1;
      const uint64_t b = bbits != NULL ? ((bbits[bit / 64] >> (bit % 64)) & 1) : 0;
      return (uint8_t)((b << 1) | a);
   }
   const uint8_t raw = s->shared.data[s->shared.size + offset];
   return unlikely(is_vhdl) ? pd_vhdl_to_4state(raw) : (raw & 3u);
}

static inline int64_t pd_src_last_event(const rt_path_src_t *src, uint64_t now)
{
   rt_nexus_t *n = src->nexus;
   if (likely(n->width >= src->count))
      return (n->last_event <= now) ? (int64_t)(now - n->last_event) : INT64_MAX;

   int64_t last = INT64_MAX;
   int32_t rem = (int32_t)src->count;
   for (; rem > 0; n = n->chain) {
      if (n->last_event <= now) {
         const int64_t d = (int64_t)(now - n->last_event);
         if (d < last)
            last = d;
      }
      rem -= n->width;
   }
   return last;
}

static void pd_update_stamps(rt_path_stage_t *st, uint64_t now)
{
   const uint32_t nst = st->shdr->nstamps;
   for (uint32_t i = 0; i < nst; i++) {
      if (st->stamps[i] == (int64_t)now)
         continue;
      const rt_path_stamp_desc_t *sd = &(st->stamps_desc[i]);
      const rt_path_src_t *src = &(st->srcs[sd->src_idx]);
      if (pd_src_last_event(src, now) != 0)
         continue;

      const uint8_t cur = pd_read_bit(src->sig, src->offset, sd->is_vhdl);
      const uint8_t old = pd_read_last_bit(src->sig, src->offset, sd->is_vhdl);
      if (pd_match_edge(sd->posedge, old, cur))
         st->stamps[i] = (int64_t)now;
   }
}

static void path_stage_stamp_cb(uint64_t now, rt_signal_t *signal,
                                rt_watch_t *watch, void *user)
{
   rt_path_stage_t *st = user;
   const uint32_t nst = st->shdr->nstamps;
   for (uint32_t i = 0; i < nst; i++) {
      if (st->stamps[i] == (int64_t)now)
         continue;
      const rt_path_stamp_desc_t *sd = &(st->stamps_desc[i]);
      const rt_path_src_t *src = &(st->srcs[sd->src_idx]);
      if (src->sig != signal)
         continue;
      if (pd_src_last_event(src, now) != 0)
         continue;

      const uint8_t cur = pd_read_bit(src->sig, src->offset, sd->is_vhdl);
      const uint8_t old = pd_read_last_bit(src->sig, src->offset, sd->is_vhdl);
      if (pd_match_edge(sd->posedge, old, cur))
         st->stamps[i] = (int64_t)now;
   }
}

static void pd_eval_conditions(rt_model_t *m, rt_path_stage_t *st,
                               uint8_t *enabled)
{
   const rt_path_shape_hdr_t *shdr = st->shdr;
   uint64_t thunk_mask = 0;
   if (shdr->n_thunk_conds > 0 && st->cond_cl != NULL) {
      jit_scalar_t result = { .integer = 0 };
      tlab_t tlab = jit_null_tlab(m->jit);
      if (jit_call_closure(m->jit, st->cond_cl, &result,
                           (jit_scalar_t){ .integer = 0 }, &tlab))
         thunk_mask = (uint64_t)result.integer;
      else
         m->force_stop = true;
   }

   for (uint32_t i = 0; i < shdr->npaths; i++) {
      const rt_path_shape_path_t *p = &(st->paths[i]);
      switch (p->cond_kind) {
      case RT_PD_COND_NONE:
      case RT_PD_COND_IFNONE:
         enabled[i] = 1;
         break;
      case RT_PD_COND_THUNK:
         enabled[i] = (uint8_t)((thunk_mask >> p->cond_arg) & 1u);
         break;
      case RT_PD_COND_BIT1: {
         const rt_path_src_t *src = &(st->srcs[p->cond_arg]);
         enabled[i] = (pd_read_bit(src->sig, src->offset, false) != 0);
         break;
      }
      case RT_PD_COND_BIT0: {
         const rt_path_src_t *src = &(st->srcs[p->cond_arg]);
         enabled[i] = (pd_read_bit(src->sig, src->offset, false) != 1);
         break;
      }
      case RT_PD_COND_AND: {
         uint8_t ok = 1;
         for (uint32_t l = 0; l < p->cond_arg; l++) {
            const rt_path_src_t *sl = &(st->srcs[p->cond_srcs[l]]);
            if (pd_read_bit(sl->sig, sl->offset, false) == p->cond_invs[l]) {
               ok = 0;
               break;
            }
         }
         enabled[i] = ok;
         break;
      }
      default:
         should_not_reach_here();
      }
   }

   pd_eval_ifnone(shdr, st->paths, st->peers, enabled);
}

static inline void pd_select_delay(const rt_model_t *m,
                                   const rt_path_stage_t *st,
                                   const rt_path_bit_desc_t *bd,
                                   const uint8_t *enabled,
                                   const int64_t *src_ages,
                                   const int64_t *stamp_ages,
                                   int tr, uint64_t now,
                                   int64_t *after_out, int64_t *reject_out)
{
   if (st->use_cval)
      pd_select_delay_impl(st->shdr, st->insts, bd, true,
                           NULL, NULL, NULL,
                           &(m->pd_cvals), st->cval_off,
                           enabled, src_ages, stamp_ages,
                           tr, now, after_out, reject_out);
   else
      pd_select_delay_impl(st->shdr, st->insts, bd, false,
                           st->vhdr, st->ventries, st->vpool,
                           NULL, 0, enabled, src_ages, stamp_ages,
                           tr, now, after_out, reject_out);
}

static inline __attribute__((always_inline)) void
pd_drive_bit(rt_model_t *m, rt_path_stage_t *st,
             uint32_t bit, uint8_t nv,
             int64_t after, int64_t reject, bool stats)
{
   const rt_path_dst_t *dst = &(st->dsts[0]);
   if (unlikely(st->shdr->ndsts > 1)) {
      uint32_t el = 0;
      while (el + 1 < st->shdr->ndsts && bit >= st->dsts[el + 1].base_bit)
         el++;
      dst = &(st->dsts[el]);
   }

   const uint8_t byte = (uint8_t)(nv | RT_PD_ST_STRONG);
   const uint32_t off = dst->offset + (bit - dst->base_bit);

   if (after == 0) {
      if (stats && m->s0_stats != NULL)
         s0_stats_record_drive(m, st, dst->nexus, byte, 0, 0);
      put_driver_proc(m, &st->driver_id, dst->sig, off, 1, &byte);
   }
   else {
      rt_nexus_t *n = (dst->nexus != NULL)
         ? dst->nexus : split_nexus(m, dst->sig, off, 1);
      if (stats && m->s0_stats != NULL)
         s0_stats_record_drive(m, st, n, byte, after, reject);
      sched_driver(m, n, (uint64_t)after, (uint64_t)reject,
                   &byte, &st->driver_id);
   }
}

static __attribute__((noinline, cold)) bool
pd_t0_z2x_skip_delay(const rt_path_stage_t *st)
{
   // Net/interconnect stages always settle z->x immediately at time 0.
   // Module path stages bypass their delay at time 0 when no path source
   // has a known 0/1 value: uninitialized SDF chains, upstream stages,
   // and sequential UDP outputs (still z before time-0 settling) settle
   // immediately to x, whereas cells with a known 0/1 source keep their
   // IEEE 1800-2017 30.5.3 path delay (vlog_path_t0).
   const rt_path_shape_hdr_t *shdr = st->shdr;
   if (shdr->kind == RT_PD_KIND_NET)
      return true;
   for (uint32_t i = 0; i < shdr->nsrcs; i++) {
      const rt_path_src_t *src = &(st->srcs[i]);
      for (uint32_t b = 0; b < src->count; b++) {
         if (pd_read_bit(src->sig, src->offset + b, false) < 2u)
            return false;
      }
   }
   return true;
}

static inline __attribute__((always_inline)) void
path_stage_port_cb_impl(uint64_t now, rt_signal_t *signal,
                        rt_watch_t *watch, void *user, bool stats)
{
   rt_path_stage_t *st = user;
   if (unlikely(!st->inited))
      return;

   rt_model_t *m = get_model();
   const rt_path_shape_hdr_t *shdr = st->shdr;
   const uint32_t vflags = st->use_cval
      ? (m->pd_cvals.u32[st->cval_off] & RT_PD_CV_FLAGS_MASK) : st->vhdr->flags;
   const uint32_t width = shdr->width;

   if (shdr->flags & RT_PD_SHAPE_HAS_STAMPS)
      pd_update_stamps(st, now);

   // Fast scalar path (width == 1, unpacked)
   if (likely(width == 1 && !(st->port_sig->shared.flags & SIG_F_PACKED))) {
      const uint8_t nv = st->port_sig->shared.data[st->port_offset] & 3u;
      const uint8_t ov = st->prev[0];
      if (nv == ov) {
         if (stats && m->s0_stats != NULL)
            s0_stats_record_cb(m->s0_stats, shdr->kind == RT_PD_KIND_NET, true);
         return;
      }
      if (stats && m->s0_stats != NULL)
         s0_stats_record_cb(m->s0_stats, shdr->kind == RT_PD_KIND_NET, false);
      st->prev[0] = nv;

      uint8_t en_stack[64];
      uint8_t *enabled = NULL;
      if (shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE)) {
         enabled = (shdr->npaths <= 64) ? en_stack : xmalloc(shdr->npaths);
         pd_eval_conditions(m, st, enabled);
      }

      int64_t age_stack[64], st_stack[16];
      int64_t *src_ages = NULL, *stamp_ages = NULL;
      if (shdr->kind != RT_PD_KIND_NET) {
         src_ages = (shdr->nsrcs <= 64)
            ? age_stack : xmalloc_array(shdr->nsrcs, sizeof(int64_t));
         for (uint32_t i = 0; i < shdr->nsrcs; i++)
            src_ages[i] = pd_src_last_event(&(st->srcs[i]), now);

         stamp_ages = (shdr->nstamps <= 16)
            ? st_stack : xmalloc_array(shdr->nstamps, sizeof(int64_t));
         for (uint32_t i = 0; i < shdr->nstamps; i++)
            stamp_ages[i] = (st->stamps[i] < 0)
               ? INT64_MAX : (int64_t)now - st->stamps[i];
      }

      const int tr = pd_trans_lut[ov][nv];
      int64_t after, reject;
      if (unlikely(m->iteration < 0) && ov == 2u && nv == 3u
          && pd_t0_z2x_skip_delay(st)) {
         after = 0;
         reject = 0;
      }
      else
         pd_select_delay(m, st, &(st->bits[0]), enabled, src_ages, stamp_ages,
                         tr, now, &after, &reject);
      pd_drive_bit(m, st, 0, nv, after, reject, stats);

      if (enabled != NULL && enabled != en_stack) free(enabled);
      if (src_ages != NULL && src_ages != age_stack) free(src_ages);
      if (stamp_ages != NULL && stamp_ages != st_stack) free(stamp_ages);
      return;
   }

   // General multi-bit (or packed) path with word-level change detection
   const bool packed = !!(st->port_sig->shared.flags & SIG_F_PACKED);
   const uint8_t *pdata = packed ? NULL : st->port_sig->shared.data + st->port_offset;

   uint8_t chg_stack[64];
   uint32_t chg_idx_stack[64];
   uint32_t *chg_bits = (width <= 64)
      ? chg_idx_stack : xmalloc_array(width, sizeof(uint32_t));
   uint8_t *old_vals = (width <= 64)
      ? chg_stack : xmalloc(width);
   uint32_t nchg = 0;

   if (!packed) {
      uint32_t bit = 0;
      for (; bit + 8 <= width; bit += 8) {
         uint64_t cw, pw;
         memcpy(&cw, pdata + bit, 8);
         memcpy(&pw, st->prev + bit, 8);
         cw &= UINT64_C(0x0303030303030303);
         uint64_t diff = cw ^ pw;
         if (diff == 0)
            continue;
         memcpy(st->prev + bit, &cw, 8);
         while (diff != 0) {
            const uint32_t lane = (uint32_t)(__builtin_ctzll(diff) >> 3);
            const uint32_t b = bit + lane;
            old_vals[nchg] = (uint8_t)((pw >> (lane * 8)) & 3u);
            chg_bits[nchg++] = b;
            diff &= ~(UINT64_C(0xff) << (lane * 8));
         }
      }
      for (; bit < width; bit++) {
         const uint8_t nv = pdata[bit] & 3u;
         const uint8_t ov = st->prev[bit];
         if (nv != ov) {
            st->prev[bit] = nv;
            old_vals[nchg] = ov;
            chg_bits[nchg++] = bit;
         }
      }
   }
   else {
      for (uint32_t bit = 0; bit < width; bit++) {
         const uint8_t nv = packed_read_sv_bit(st->port_sig, st->port_offset + bit);
         const uint8_t ov = st->prev[bit];
         if (nv != ov) {
            st->prev[bit] = nv;
            old_vals[nchg] = ov;
            chg_bits[nchg++] = bit;
         }
      }
   }

   if (nchg == 0) {
      if (stats && m->s0_stats != NULL)
         s0_stats_record_cb(m->s0_stats, shdr->kind == RT_PD_KIND_NET, true);
      if (chg_bits != chg_idx_stack) free(chg_bits);
      if (old_vals != chg_stack) free(old_vals);
      return;
   }
   if (stats && m->s0_stats != NULL)
      s0_stats_record_cb(m->s0_stats, shdr->kind == RT_PD_KIND_NET, false);

   uint8_t en_stack[64];
   uint8_t *enabled = NULL;
   if (shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE)) {
      enabled = (shdr->npaths <= 64) ? en_stack : xmalloc(shdr->npaths);
      pd_eval_conditions(m, st, enabled);
   }

   // Hoist source last_event and stamp ages outside the per-bit loop
   int64_t age_stack[64], st_stack[16];
   int64_t *src_ages = NULL, *stamp_ages = NULL;
   if (shdr->kind != RT_PD_KIND_NET) {
      src_ages = (shdr->nsrcs <= 64)
         ? age_stack : xmalloc_array(shdr->nsrcs, sizeof(int64_t));
      for (uint32_t i = 0; i < shdr->nsrcs; i++)
         src_ages[i] = pd_src_last_event(&(st->srcs[i]), now);

      stamp_ages = (shdr->nstamps <= 16)
         ? st_stack : xmalloc_array(shdr->nstamps, sizeof(int64_t));
      for (uint32_t i = 0; i < shdr->nstamps; i++)
         stamp_ages[i] = (st->stamps[i] < 0)
            ? INT64_MAX : (int64_t)now - st->stamps[i];
   }

   const bool all_full = !!(shdr->flags & RT_PD_SHAPE_ALL_FULL);
   const bool hoist_delay = all_full
      && !!(vflags & RT_PD_VALS_UNIFORM_TRANS)
      && !(vflags & RT_PD_VALS_PER_INST);

   if (hoist_delay) {
      int64_t after, reject;
      pd_select_delay(m, st, &(st->bits[0]), enabled, src_ages, stamp_ages,
                      0, now, &after, &reject);
      if (unlikely(m->iteration < 0) && pd_t0_z2x_skip_delay(st)) {
         for (uint32_t k = 0; k < nchg; k++) {
            const uint32_t b = chg_bits[k];
            const uint8_t nv = st->prev[b];
            if (old_vals[k] == 2u && nv == 3u)
               pd_drive_bit(m, st, b, nv, 0, 0, stats);
            else
               pd_drive_bit(m, st, b, nv, after, reject, stats);
         }
      }
      else {
         for (uint32_t k = 0; k < nchg; k++) {
            const uint32_t b = chg_bits[k];
            pd_drive_bit(m, st, b, st->prev[b], after, reject, stats);
         }
      }
   }
   else {
      for (uint32_t k = 0; k < nchg; k++) {
         const uint32_t b = chg_bits[k];
         const uint8_t nv = st->prev[b];
         const uint8_t ov = old_vals[k];
         const int tr = pd_trans_lut[ov][nv];
         const rt_path_bit_desc_t *bd = all_full ? &(st->bits[0]) : &(st->bits[b]);
         int64_t after, reject;
         if (unlikely(m->iteration < 0) && ov == 2u && nv == 3u
             && pd_t0_z2x_skip_delay(st)) {
            after = 0;
            reject = 0;
         }
         else
            pd_select_delay(m, st, bd, enabled, src_ages, stamp_ages,
                            tr, now, &after, &reject);
         pd_drive_bit(m, st, b, nv, after, reject, stats);
      }
   }

   if (chg_bits != chg_idx_stack) free(chg_bits);
   if (old_vals != chg_stack) free(old_vals);
   if (enabled != NULL && enabled != en_stack) free(enabled);
   if (src_ages != NULL && src_ages != age_stack) free(src_ages);
   if (stamp_ages != NULL && stamp_ages != st_stack) free(stamp_ages);
}

static void path_stage_port_cb(uint64_t now, rt_signal_t *signal,
                               rt_watch_t *watch, void *user)
{
   path_stage_port_cb_impl(now, signal, watch, user, false);
}

__attribute__((cold))
static void path_stage_port_cb_stats(uint64_t now, rt_signal_t *signal,
                                     rt_watch_t *watch, void *user)
{
   path_stage_port_cb_impl(now, signal, watch, user, true);
}

static void path_stage_attach_kernel_watches(rt_model_t *m, rt_path_stage_t *st);

static void path_stage_reset_all(rt_model_t *m, bool late)
{
   uint8_t buf_stack[64];
   for (unsigned i = 0; i < m->path_stages.count; i++) {
      rt_path_stage_t *st = m->path_stages.items[i];
      if (st->hosted)
         continue;
      if (!st->watches_attached)
         path_stage_attach_kernel_watches(m, st);
      const bool is_late = !!(st->shdr->flags & RT_PD_SHAPE_LATE_INIT);
      if (is_late != late)
         continue;
      const uint32_t width = st->shdr->width;
      uint8_t *buf = (width <= 64) ? buf_stack : xmalloc(width);

      const bool packed = !!(st->port_sig->shared.flags & SIG_F_PACKED);
      const bool is_net = (st->shdr->kind == RT_PD_KIND_NET);

      if (is_net) {
         // A NET stage starts from x when its source is already unknown (x)
         // at time 0, and from z otherwise (scheduling settled 0/1 values
         // through the stage's z->v delay).
         for (uint32_t b = 0; b < width; b++) {
            const uint8_t v = packed
               ? packed_read_sv_bit(st->port_sig, st->port_offset + b)
               : (st->port_sig->shared.data[st->port_offset + b] & 3u);
            st->prev[b] = v;
            buf[b] = (uint8_t)((v == 3u ? 3u : 2u) | RT_PD_ST_STRONG);
         }
         for (uint32_t d = 0; d < st->shdr->ndsts; d++) {
            const rt_path_dst_t *dst = &(st->dsts[d]);
            put_driver_proc(m, &st->driver_id, dst->sig, dst->offset,
                            dst->count, buf + dst->base_bit);
         }

         const bool all_full = !!(st->shdr->flags & RT_PD_SHAPE_ALL_FULL);
         for (uint32_t b = 0; b < width; b++) {
            const uint8_t v = st->prev[b];
            if (v != 2u && v != 3u) {
               const int tr = pd_trans_lut[2u][v];
               const rt_path_bit_desc_t *bd =
                  all_full ? &(st->bits[0]) : &(st->bits[b]);
               int64_t after = 0, reject = 0;
               pd_select_delay(m, st, bd, NULL, NULL, NULL, tr, 0,
                               &after, &reject);
               pd_drive_bit(m, st, b, v, after, reject, m->s0_stats != NULL);
            }
         }
      }
      else {
         for (uint32_t b = 0; b < width; b++) {
            const uint8_t v = packed
               ? packed_read_sv_bit(st->port_sig, st->port_offset + b)
               : (st->port_sig->shared.data[st->port_offset + b] & 3u);
            st->prev[b] = v;
            buf[b] = (uint8_t)(v | RT_PD_ST_STRONG);
         }

         for (uint32_t d = 0; d < st->shdr->ndsts; d++) {
            const rt_path_dst_t *dst = &(st->dsts[d]);
            put_driver_proc(m, &st->driver_id, dst->sig, dst->offset,
                            dst->count, buf + dst->base_bit);
         }
      }

      if (buf != buf_stack)
         free(buf);
      st->inited = true;
   }
}

static void path_stage_sync_post_svsim_reset(rt_model_t *m)
{
   for (unsigned i = 0; i < m->path_stages.count; i++) {
      rt_path_stage_t *st = m->path_stages.items[i];
      if (st->hosted || st->shdr->kind != RT_PD_KIND_PORT)
         continue;
      const uint32_t width = st->shdr->width;
      const bool packed = !!(st->port_sig->shared.flags & SIG_F_PACKED);
      bool changed = false;
      for (uint32_t b = 0; b < width; b++) {
         const uint8_t v = packed
            ? packed_read_sv_bit(st->port_sig, st->port_offset + b)
            : (st->port_sig->shared.data[st->port_offset + b] & 3u);
         if (v != st->prev[b]) {
            changed = true;
            break;
         }
      }
      if (changed)
         path_stage_port_cb(0, st->port_sig, NULL, st);
   }
}

static void path_stage_free_all(rt_model_t *m)
{
   for (unsigned i = 0; i < m->path_stages.count; i++) {
      rt_path_stage_t *st = m->path_stages.items[i];
      free(st->srcs);
      free(st->dsts);
      free(st->stamps);
      free(st->prev);
      free(st->cond_cl);
      if (st->vals_owned) {
         free((void *)st->vhdr);
         free((void *)st->ventries);
         free((void *)st->vpool);
      }
      free(st);
   }
   ACLEAR(m->path_stages);
   if (m->path_stage_uids != NULL) {
      hash_free(m->path_stage_uids);
      m->path_stage_uids = NULL;
   }
   for (unsigned i = 0; i < m->path_blobs.count; i++)
      free(m->path_blobs.items[i]);
   ACLEAR(m->path_blobs);
   if (m->path_blob_map != NULL) {
      hash_free(m->path_blob_map);
      m->path_blob_map = NULL;
   }
}

typedef struct {
   size_t  size;
   uint8_t data[];
} rt_path_blob_t;

static const void *path_blob_intern(rt_model_t *m, const void *src, size_t size)
{
   // Content-addressed interning so unannotated instances of the same body
   // share one immutable shape and one default value slice (R1), independent
   // of one-shot block-init JIT/MIR release.
   uint64_t h = UINT64_C(14695981039346656037);
   const uint8_t *p = src;
   for (size_t i = 0; i < size; i++) {
      h ^= p[i];
      h *= UINT64_C(1099511628211);
   }
   h ^= (uint64_t)size;
   if (h == 0) h = 1;

   if (m->path_blob_map == NULL)
      m->path_blob_map = hash_new(64);

   rt_path_blob_t *existing = hash_get(m->path_blob_map, (const void *)(uintptr_t)h);
   if (existing != NULL && existing->size == size
       && memcmp(existing->data, src, size) == 0)
      return existing->data;

   rt_path_blob_t *blob = xmalloc(sizeof(rt_path_blob_t) + size);
   blob->size = size;
   memcpy(blob->data, src, size);
   APUSH(m->path_blobs, blob);
   if (existing == NULL)
      hash_put(m->path_blob_map, (const void *)(uintptr_t)h, blob);
   return blob->data;
}

static void *rt_path_stage_new_cval(rt_model_t *m, const void *shape,
                                    uint32_t cval_off, bool err_ne_rej,
                                    sig_shared_t *port_sig,
                                    uint32_t port_offset)
{
   const rt_path_shape_hdr_t *shdr = shape;
   const uint32_t nbits_desc =
      (shdr->flags & RT_PD_SHAPE_ALL_FULL) ? 1 : shdr->width;

   const rt_path_shape_path_t *paths = (const rt_path_shape_path_t *)(shdr + 1);
   const rt_path_stamp_desc_t *sdesc =
      (const rt_path_stamp_desc_t *)(paths + shdr->npaths);
   const rt_path_bit_desc_t *bits =
      (const rt_path_bit_desc_t *)(sdesc + shdr->nstamps);
   const rt_path_inst_t *insts =
      (const rt_path_inst_t *)(bits + nbits_desc);
   const uint16_t *peers = (const uint16_t *)(insts + shdr->ninsts);

   rt_path_stage_t *st = xcalloc(sizeof(rt_path_stage_t));
   st->shdr                = shdr;
   st->paths               = paths;
   st->stamps_desc         = sdesc;
   st->bits                = bits;
   st->insts               = insts;
   st->peers               = peers;
   st->cval_off            = cval_off;
   st->use_cval            = true;
   st->has_error_ne_reject = err_ne_rej;
   st->port_sig            = container_of(port_sig, rt_signal_t, shared);
   st->port_offset         = port_offset;
   st->srcs                = shdr->nsrcs > 0
      ? xcalloc_array(shdr->nsrcs, sizeof(rt_path_src_t)) : NULL;
   st->dsts                = shdr->ndsts > 0
      ? xcalloc_array(shdr->ndsts, sizeof(rt_path_dst_t)) : NULL;
   st->prev                = xcalloc(shdr->width);

   if (shdr->nstamps > 0) {
      st->stamps = xmalloc_array(shdr->nstamps, sizeof(int64_t));
      for (uint32_t i = 0; i < shdr->nstamps; i++)
         st->stamps[i] = -1;
   }

   model_thread_t *thread = model_thread(m);
   st->driver_id.scope = thread->active_scope;
   st->driver_id.where = st->port_sig->where;
   st->driver_id.name  = tree_ident(st->port_sig->where);

   return st;
}

void *x_path_stage_new(const void *shape, size_t shape_size,
                       const void *vals, size_t vals_size,
                       sig_shared_t *port_sig, uint32_t port_offset)
{
   rt_model_t *m = get_model();
   shape = path_blob_intern(m, shape, shape_size);
   vals  = path_blob_intern(m, vals, vals_size);

   const rt_path_shape_hdr_t *shdr = shape;
   const uint32_t nbits_desc =
      (shdr->flags & RT_PD_SHAPE_ALL_FULL) ? 1 : shdr->width;

   const rt_path_shape_path_t *paths = (const rt_path_shape_path_t *)(shdr + 1);
   const rt_path_stamp_desc_t *sdesc =
      (const rt_path_stamp_desc_t *)(paths + shdr->npaths);
   const rt_path_bit_desc_t *bits =
      (const rt_path_bit_desc_t *)(sdesc + shdr->nstamps);
   const rt_path_inst_t *insts =
      (const rt_path_inst_t *)(bits + nbits_desc);
   const uint16_t *peers = (const uint16_t *)(insts + shdr->ninsts);

   const rt_path_vals_hdr_t *vhdr = vals;
   const rt_path_val_entry_t *ventries = (const rt_path_val_entry_t *)(vhdr + 1);
   const int64_t *vpool = (const int64_t *)(ventries + vhdr->nentries);

   rt_path_stage_t *st = xcalloc(sizeof(rt_path_stage_t));
   st->shdr        = shdr;
   st->paths       = paths;
   st->stamps_desc = sdesc;
   st->bits        = bits;
   st->insts       = insts;
   st->peers       = peers;
   st->vhdr        = vhdr;
   st->ventries    = ventries;
   st->vpool       = vpool;
   st->port_sig    = container_of(port_sig, rt_signal_t, shared);
   st->port_offset = port_offset;
   st->srcs        = shdr->nsrcs > 0
      ? xcalloc_array(shdr->nsrcs, sizeof(rt_path_src_t)) : NULL;
   st->dsts        = shdr->ndsts > 0
      ? xcalloc_array(shdr->ndsts, sizeof(rt_path_dst_t)) : NULL;
   st->prev        = xcalloc(shdr->width);

   if (shdr->nstamps > 0) {
      st->stamps = xmalloc_array(shdr->nstamps, sizeof(int64_t));
      for (uint32_t i = 0; i < shdr->nstamps; i++)
         st->stamps[i] = -1;
   }

   model_thread_t *thread = model_thread(m);
   st->driver_id.scope = thread->active_scope;
   st->driver_id.where = st->port_sig->where;
   st->driver_id.name  = tree_ident(st->port_sig->where);

   return st;
}

void x_path_stage_add_src(void *stage, uint32_t idx, sig_shared_t *sig,
                          uint32_t offset, uint32_t count)
{
   rt_path_stage_t *st = stage;
   assert(idx < st->shdr->nsrcs);

   rt_model_t *m = get_model();
   rt_signal_t *s = container_of(sig, rt_signal_t, shared);
   if (unlikely((sig->flags & (SIG_F_ISLAND | SIG_F_OBSERVED)) == SIG_F_ISLAND))
      rt_island_on_observer_attached(m, s);
   sig->flags &= ~SIG_F_FAST_DIRECT;

   const bool packed = !!(sig->flags & SIG_F_PACKED);
   const uint32_t eff_cnt = packed ? (count > 0 ? 1u : 0u) : count;
   rt_nexus_t *n = packed ? &(s->nexus) : split_nexus(m, s, offset, eff_cnt);

   st->srcs[idx] = (rt_path_src_t){
      .sig    = s,
      .nexus  = n,
      .offset = offset,
      .count  = eff_cnt,
   };
}

void x_path_stage_add_dst(void *stage, uint32_t idx, sig_shared_t *sig,
                          uint32_t offset, uint32_t count)
{
   rt_path_stage_t *st = stage;
   assert(idx < st->shdr->ndsts);

   rt_model_t *m = get_model();
   rt_signal_t *s = container_of(sig, rt_signal_t, shared);
   assert(!(sig->flags & SIG_F_PACKED));

   uint32_t base_bit = 0;
   if (idx > 0)
      base_bit = st->dsts[idx - 1].base_bit + st->dsts[idx - 1].count;

   rt_nexus_t *first_n = split_nexus(m, s, offset, count);
   int32_t rem = (int32_t)count;
   for (rt_nexus_t *n = first_n; rem > 0; n = n->chain) {
      rt_source_t *src = find_driver(n, &st->driver_id);
      if (src == NULL) {
         src = add_source(m, n, SOURCE_DRIVER);
         src->u.driver.waveforms.value = alloc_value(m, n);
         src->u.driver.proc = &st->driver_id;
      }
      rem -= n->width;
      assert(rem >= 0);
   }

   st->dsts[idx] = (rt_path_dst_t){
      .sig      = s,
      .nexus    = (count == 1) ? first_n : NULL,
      .offset   = offset,
      .count    = count,
      .base_bit = base_bit,
   };
}

void x_path_stage_set_cond(void *stage, void *closure)
{
   rt_path_stage_t *st = stage;
   const ffi_closure_t *cl = closure;
   const size_t sz = sizeof(ffi_closure_t)
      + (cl->nargs > 0 ? (cl->nargs - 1) * sizeof(jit_scalar_t) : 0);
   st->cond_cl = xmalloc(sz);
   memcpy(st->cond_cl, cl, sz);
}

void x_path_stage_set_uid(void *stage, uint32_t uid)
{
   rt_path_stage_t *st = stage;
   rt_model_t *m = get_model();
   st->patch_uid = uid;
   if (m->path_stage_uids == NULL)
      m->path_stage_uids = hash_new(16);
   hash_put(m->path_stage_uids, (void *)(uintptr_t)uid, st);
}

static void path_stage_make_mutable(rt_model_t *m, rt_path_stage_t *st)
{
   if (st->vals_owned)
      return;

   const uint32_t nent = st->shdr->flags & RT_PD_SHAPE_ALL_FULL
      ? (st->use_cval
         ? ((m->pd_cvals.u32[st->cval_off] & RT_PD_CV_SINGLE)
            ? 1u : (m->pd_cvals.u32[st->cval_off] >> RT_PD_CV_NENT_SHIFT))
         : st->vhdr->nentries)
      : (st->use_cval
         ? ((m->pd_cvals.u32[st->cval_off] & RT_PD_CV_SINGLE)
            ? 1u : (m->pd_cvals.u32[st->cval_off] >> RT_PD_CV_NENT_SHIFT))
         : st->vhdr->nentries);

   const uint32_t old_vflags = st->use_cval
      ? (m->pd_cvals.u32[st->cval_off] & RT_PD_CV_FLAGS_MASK)
      : st->vhdr->flags;
   const bool per_inst = !!(old_vflags & RT_PD_VALS_PER_INST);
   const uint32_t nentries = nent > 0 ? nent : 1u;

   rt_path_vals_hdr_t *vhdr = xcalloc(sizeof(rt_path_vals_hdr_t));
   rt_path_val_entry_t *vent = xcalloc_array(nentries,
                                             sizeof(rt_path_val_entry_t));
   int64_t *vpool = xcalloc_array((size_t)nentries * RT_PD_COUNT,
                                  sizeof(int64_t));

   for (uint32_t i = 0; i < nentries; i++) {
      int64_t rej = -1, err = -1;
      for (int tr = 0; tr < RT_PD_COUNT; tr++) {
         int64_t d = 0, r = -1;
         if (st->use_cval) {
            pd_cval_entry_get(&(m->pd_cvals), st->cval_off, i, tr, &d, &r);
            err = r;
         }
         else {
            const uint32_t src_i = (old_vflags & RT_PD_VALS_ALL_SAME_DLY) ? 0 : i;
            if (old_vflags & RT_PD_VALS_ALL_SAME_DLY) {
               d = st->vhdr->uniform_d;
               r = st->vhdr->uniform_r;
               err = st->vhdr->uniform_e;
            }
            else {
               const rt_path_val_entry_t *e = &(st->ventries[src_i]);
               d = pd_val_delay(e, st->vpool, tr);
               r = e->has_reject ? e->reject : -1;
               err = e->has_error ? e->error : -1;
            }
         }
         vpool[(size_t)i * RT_PD_COUNT + tr] = d;
         rej = r;
      }
      vent[i] = (rt_path_val_entry_t){
         .val_off    = i * RT_PD_COUNT,
         .vclass     = RT_PD_CLASS_12,
         .has_zero   = 1,
         .has_reject = rej >= 0,
         .has_error  = err >= 0,
         .reject     = rej,
         .error      = err,
      };
   }

   *vhdr = (rt_path_vals_hdr_t){
      .nentries  = nentries,
      .nvals     = nentries * RT_PD_COUNT,
      .flags     = per_inst ? RT_PD_VALS_PER_INST : 0u,
      .uniform_r = -1,
      .uniform_e = -1,
   };

   st->vhdr       = vhdr;
   st->ventries   = vent;
   st->vpool      = vpool;
   st->use_cval   = false;
   st->vals_owned = true;
}

void x_sdf_apply_patches(const void *blob, size_t size)
{
   rt_model_t *m = get_model();
   if (m->path_stage_uids == NULL || size < sizeof(sdf_patch_t))
      return;

   const unsigned count = (unsigned)(size / sizeof(sdf_patch_t));
   const uint8_t *bp = blob;
   for (unsigned i = 0; i < count; i++) {
      sdf_patch_t p;
      memcpy(&p, bp + (size_t)i * sizeof(sdf_patch_t), sizeof(p));

      rt_path_stage_t *st = hash_get(m->path_stage_uids,
                                     (void *)(uintptr_t)p.uid);
      if (st == NULL)
         continue;

      path_stage_make_mutable(m, st);

      const uint32_t nent = st->vhdr->nentries;
      const bool per_inst = !!(st->vhdr->flags & RT_PD_VALS_PER_INST);
      int64_t *pool = (int64_t *)st->vpool;
      const bool incr = !!(p.flags & SDF_RF_INCREMENT);

      if (per_inst) {
         for (uint32_t k = 0; k < st->shdr->ninsts && k < nent; k++) {
            if (st->insts[k].path_idx != p.vpath_idx)
               continue;
            int64_t *dv = pool + (size_t)k * RT_PD_COUNT;
            for (int t = 0; t < RT_PD_COUNT; t++) {
               if (!(p.present & (1u << t)))
                  continue;
               dv[t] = incr ? dv[t] + p.vals[t] : p.vals[t];
               if (dv[t] < 0)
                  dv[t] = 0;
            }
         }
      }
      else if (p.vpath_idx < nent) {
         int64_t *dv = pool + (size_t)p.vpath_idx * RT_PD_COUNT;
         for (int t = 0; t < RT_PD_COUNT; t++) {
            if (!(p.present & (1u << t)))
               continue;
            dv[t] = incr ? dv[t] + p.vals[t] : p.vals[t];
            if (dv[t] < 0)
               dv[t] = 0;
         }
      }
   }
}

static void path_stage_attach_kernel_watches(rt_model_t *m, rt_path_stage_t *st)
{
   if (st->watches_attached)
      return;
   st->watches_attached = true;

   rt_watch_t *pw = watch_new(m,
                              m->s0_stats != NULL ? path_stage_port_cb_stats
                                                  : path_stage_port_cb,
                              st, WATCH_EVENT, 1);
   pw->wakeable.reschedule = 1;
   st->port_sig->shared.flags &= ~SIG_F_FAST_DIRECT;
   const bool port_packed = !!(st->port_sig->shared.flags & SIG_F_PACKED);
   model_set_event_cb(m, st->port_sig, port_packed ? 0 : st->port_offset,
                      port_packed ? 1u : st->shdr->width, pw);

   for (uint32_t i = 0; i < st->shdr->nstamps; i++) {
      const uint32_t sidx = st->stamps_desc[i].src_idx;
      bool seen = false;
      for (uint32_t j = 0; j < i; j++) {
         if (st->stamps_desc[j].src_idx == sidx) {
            seen = true;
            break;
         }
      }
      if (seen)
         continue;
      const rt_path_src_t *src = &(st->srcs[sidx]);
      rt_watch_t *sw = watch_new(m, path_stage_stamp_cb, st, WATCH_EVENT, 1);
      sw->wakeable.reschedule = 1;
      const bool src_packed = !!(src->sig->shared.flags & SIG_F_PACKED);
      model_set_event_cb(m, src->sig, src_packed ? 0 : src->offset,
                         src->count, sw);
   }
}

void x_path_stage_finish(void *stage)
{
   rt_path_stage_t *st = stage;
   rt_model_t *m = get_model();
   APUSH(m->path_stages, st);
}

uint32_t model_path_stage_count(const rt_model_t *m)
{
   return m != NULL ? m->path_stages.count : 0;
}

static bool nexus_has_kproc_reader(const rt_nexus_t *nx)
{
   void *pending = nx->pending;
   if (pending == NULL)
      return false;
   if (pointer_tag(pending) == 1) {
      const rt_wakeable_t *w = untag_pointer(pending, rt_wakeable_t);
      return !w->zombie && w->kind != W_WATCH;
   }
   const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
   for (unsigned j = 0; j < p->count; j++) {
      const rt_wakeable_t *w = p->wake[j];
      if (w != NULL && !w->zombie && w->kind != W_WATCH)
         return true;
   }
   return false;
}

void model_path_stage_info(const rt_model_t *m, uint32_t idx,
                           rt_path_stage_info_t *out)
{
   const rt_path_stage_t *st = m->path_stages.items[idx];
   bool err_ne_rej = st->has_error_ne_reject;
   if (!st->use_cval) {
      for (uint32_t i = 0; i < st->vhdr->nentries; i++) {
         const rt_path_val_entry_t *ve = &(st->ventries[i]);
         if (ve->has_error && (!ve->has_reject || ve->error != ve->reject)) {
            err_ne_rej = true;
            break;
         }
      }
   }

   bool sole = false, has_kproc = true;
   rt_signal_t *dsig = NULL;
   uint32_t doff = 0, dcnt = 0;
   if (st->shdr->ndsts == 1) {
      const rt_path_dst_t *dst = &(st->dsts[0]);
      dsig = dst->sig;
      doff = dst->offset;
      dcnt = dst->count;
      sole = true;
      has_kproc = false;
      uint32_t pos = 0;
      const rt_nexus_t *nx = &(dsig->nexus);
      for (uint32_t i = 0; i < dsig->n_nexus && nx != NULL; i++, nx = nx->chain) {
         const uint32_t n_lo = pos, n_hi = pos + nx->width;
         pos = n_hi;
         if (n_hi <= doff || n_lo >= doff + dcnt)
            continue;
         if (nx->n_sources > 1 || nx->outputs != NULL)
            sole = false;
         if (nexus_has_kproc_reader(nx))
            has_kproc = true;
      }
   }

   *out = (rt_path_stage_info_t){
      .shdr                = st->shdr,
      .paths               = st->paths,
      .stamps_desc         = st->stamps_desc,
      .bits                = st->bits,
      .insts               = st->insts,
      .peers               = st->peers,
      .vhdr                = st->vhdr,
      .ventries            = st->ventries,
      .vpool               = st->vpool,
      .cval_pool           = st->use_cval ? &(m->pd_cvals) : NULL,
      .cval_off            = st->cval_off,
      .port_sig            = st->port_sig,
      .port_offset         = st->port_offset,
      .dst_sig             = dsig,
      .dst_offset          = doff,
      .dst_count           = dcnt,
      .dst_sole_driver     = sole,
      .dst_has_kproc       = has_kproc,
      .has_error_ne_reject = err_ne_rej,
      .has_uid             = st->patch_uid != 0,
   };
}

void model_path_stage_src_info(const rt_model_t *m, uint32_t stage_idx,
                               uint32_t src_idx, rt_signal_t **sig,
                               uint32_t *offset, uint32_t *count,
                               uint64_t *last_event)
{
   const rt_path_stage_t *st = m->path_stages.items[stage_idx];
   const rt_path_src_t *src = &(st->srcs[src_idx]);
   *sig    = src->sig;
   *offset = src->offset;
   *count  = src->count;
   if (last_event != NULL) {
      uint64_t le = TIME_HIGH;
      const rt_nexus_t *n = src->nexus;
      int32_t rem = (int32_t)src->count;
      for (; rem > 0 && n != NULL; n = n->chain) {
         if (n->last_event < le)
            le = n->last_event;
         rem -= n->width;
      }
      *last_event = le;
   }
}

void model_path_stage_set_hosted(rt_model_t *m, uint32_t idx, bool hosted)
{
   m->path_stages.items[idx]->hosted = hosted;
}

void model_path_stage_attach_kernel(rt_model_t *m, uint32_t idx)
{
   path_stage_attach_kernel_watches(m, m->path_stages.items[idx]);
}

void model_path_stage_replay_val(rt_model_t *m, uint32_t idx, uint64_t now,
                                 uint8_t nv)
{
   rt_path_stage_t *st = m->path_stages.items[idx];
   const rt_path_shape_hdr_t *shdr = st->shdr;
   if (unlikely(shdr->width != 1 || st->hosted))
      return;

   const uint8_t ov = st->prev[0];
   if (nv == ov)
      return;
   st->prev[0] = nv;

   uint8_t en_stack[64];
   uint8_t *enabled = NULL;
   if (shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE)) {
      enabled = (shdr->npaths <= 64) ? en_stack : xmalloc(shdr->npaths);
      pd_eval_conditions(m, st, enabled);
   }

   int64_t age_stack[64], st_stack[16];
   int64_t *src_ages = NULL, *stamp_ages = NULL;
   if (shdr->kind != RT_PD_KIND_NET) {
      src_ages = (shdr->nsrcs <= 64)
         ? age_stack : xmalloc_array(shdr->nsrcs, sizeof(int64_t));
      for (uint32_t i = 0; i < shdr->nsrcs; i++)
         src_ages[i] = pd_src_last_event(&(st->srcs[i]), now);

      stamp_ages = (shdr->nstamps <= 16)
         ? st_stack : xmalloc_array(shdr->nstamps, sizeof(int64_t));
      for (uint32_t i = 0; i < shdr->nstamps; i++)
         stamp_ages[i] = (st->stamps[i] < 0)
            ? INT64_MAX : (int64_t)now - st->stamps[i];
   }

   const int tr = pd_trans_lut[ov][nv];
   int64_t after = 0, reject = 0;
   pd_select_delay(m, st, &(st->bits[0]), enabled, src_ages, stamp_ages,
                   tr, now, &after, &reject);
   pd_drive_bit(m, st, 0, nv, after, reject, m->s0_stats != NULL);

   if (enabled != NULL && enabled != en_stack) free(enabled);
   if (src_ages != NULL && src_ages != age_stack) free(src_ages);
   if (stamp_ages != NULL && stamp_ages != st_stack) free(stamp_ages);
}

////////////////////////////////////////////////////////////////////////////////
// Table-driven C runtime timing-check stage (IEEE 1800-2017 Clause 31)

typedef struct {
   rt_signal_t *sig;
   rt_nexus_t  *nexus;
   uint32_t     offset;
   uint32_t     count;
} rt_tcheck_sig_t;

typedef struct {
   int64_t          lim0;           // SETUPHOLD/RECREM: setup; others: limit
   int64_t          lim1;           // SETUPHOLD/RECREM: hold; WIDTH: threshold
   int64_t          stamp0;         // ref or stamp timestamp
   int64_t          stamp1;         // data timestamp (SETUPHOLD/RECREM)
   int64_t          last_eval_now;  // Deduplication within same (now, iteration)
   uint32_t         last_eval_iter;
   uint8_t          have0;
   uint8_t          have1;
   uint8_t          active;
   uint8_t          armed;          // 1 if currently in ref_hub->armed_targets
   object_t        *where;          // V_TCHECK locus for diagnostics
   rt_tcheck_hub_t *ref_hub;        // Non-NULL if ev0 uses hub->ref_stamp
   int64_t          dly0;           // Delay of the reference signal in use
   int64_t          dly1;           // Delay of the data signal in use
   uint16_t         ev0;            // Signal index watched for event 0
   uint16_t         ev1;            // Signal index watched for event 1
} rt_tcheck_state_t;

struct _rt_tcheck_stage {
   const rt_tcheck_shape_hdr_t  *shdr;
   const rt_tcheck_entry_desc_t *entries;
   const rt_tcheck_sig_desc_t   *sdescs;
   rt_scope_t                   *scope;
   rt_tcheck_sig_t              *sigs;
   rt_tcheck_state_t            *states;
   uint8_t                      *need;     // Signals some active check uses
   bool                          any_active;
   bool                          attached;
};

typedef struct {
   rt_tcheck_stage_t *stage;
   rt_tcheck_state_t *state;
   rt_nexus_t        *other_nexus;  // Valid when simple_sh != 0
   uint32_t           check_idx;
   uint8_t            simple_sh;    // 1=uncond sh/rr ref fired, 2=data fired
   uint8_t            pad[3];
} rt_tcheck_target_t;

struct _rt_tcheck_hub {
   rt_signal_t          *sig;
   rt_nexus_t           *nexus;
   uint32_t              offset;
   uint32_t              count;
   uint8_t               is_vhdl;
   uint8_t               inline_ref_ok;  // All targets are simple_sh==1 on 1b unpacked
   uint8_t               ref_have;
   uint8_t               prev_ref_have;
   int64_t               ref_stamp;
   int64_t               prev_ref_stamp;
   int64_t               ref_stamp_now;  // Timestamp of last inline ref update
   rt_tcheck_hub_t      *next;
   rt_watch_t           *watch;
   A(rt_tcheck_target_t) pos_targets;
   A(rt_tcheck_target_t) neg_targets;
   A(rt_tcheck_target_t) lvl_targets;
   A(rt_tcheck_target_t) armed_targets;  // Subset with active data stamp1
};

static inline bool tc_sig_event_now(rt_nexus_t *n, uint32_t count, uint64_t now)
{
   if (likely(n->width >= count))
      return n->last_event == now;

   int32_t rem = (int32_t)count;
   for (; rem > 0; n = n->chain) {
      if (n->last_event == now)
         return true;
      rem -= n->width;
   }
   return false;
}

static inline bool tc_initial_bit(const rt_signal_t *s, uint8_t last)
{
   // At time zero a bit whose last value is x or z, or zero in a
   // two-state signal, still has the value it started with, unless
   // --strict-timing-checks asks for every change to be an event
   if (unlikely(opt_get_int(OPT_STRICT_TIMING_CHECKS)))
      return false;

   if (last >= 2)
      return true;

   return last == 0 && (s->shared.flags & (SIG_F_TWO_STATE | SIG_F_PACKED2));
}

static inline bool tc_match_edge(bool posedge, const rt_signal_t *s,
                                 uint8_t old, uint8_t cur, uint64_t now)
{
   // A signal takes its first value at time zero: that change is not an
   // edge for a timing check
   if (unlikely(now == 0 && tc_initial_bit(s, old)))
      return false;

   return pd_match_edge(posedge, old, cur);
}

static bool tc_initial_change(const rt_signal_t *s, uint32_t offset,
                              uint32_t count, bool is_vhdl)
{
   // The same for a change of value at time zero which is not an edge: it
   // is the first value of every bit when none of them had changed yet.
   // A packed signal is a single nexus, so its every bit is examined.
   if (s->shared.flags & SIG_F_PACKED) {
      offset = 0;
      count = s->bit_width;
   }

   for (uint32_t i = 0; i < count; i++) {
      if (!tc_initial_bit(s, pd_read_last_bit(s, offset + i, is_vhdl)))
         return false;
   }

   return true;
}

static inline bool tc_event_occurred(const rt_tcheck_stage_t *st, uint16_t sidx,
                                     uint8_t edge, uint64_t now)
{
   const rt_tcheck_sig_t *s = &(st->sigs[sidx]);
   if (!tc_sig_event_now(s->nexus, s->count, now))
      return false;

   const bool is_vhdl = st->sdescs[sidx].is_vhdl;

   if (edge == RT_TC_EDGE_LEVEL)
      return now > 0 || !tc_initial_change(s->sig, s->offset, s->count,
                                           is_vhdl);

   const uint8_t cur = pd_read_bit(s->sig, s->offset, is_vhdl);
   const uint8_t old = pd_read_last_bit(s->sig, s->offset, is_vhdl);
   switch (edge) {
   case RT_TC_EDGE_POSEDGE:
      return tc_match_edge(true, s->sig, old, cur, now);
   case RT_TC_EDGE_NEGEDGE:
      return tc_match_edge(false, s->sig, old, cur, now);
   default:
      return tc_match_edge(true, s->sig, old, cur, now)
         || tc_match_edge(false, s->sig, old, cur, now);
   }
}

static inline bool tc_eval_cond(const rt_tcheck_stage_t *st,
                                const rt_tcheck_cond_t *c)
{
   switch (c->kind) {
   case RT_TC_COND_NONE:
      return true;
   case RT_TC_COND_FALSE:
      return false;
   case RT_TC_COND_BIT_MASK: {
      const uint16_t si = c->sigs[0];
      const rt_tcheck_sig_t *s = &(st->sigs[si]);
      const uint8_t v = pd_read_bit(s->sig, s->offset, st->sdescs[si].is_vhdl);
      return ((c->masks[0] >> v) & 1u) != 0;
   }
   case RT_TC_COND_AND:
      for (uint8_t i = 0; i < c->nargs; i++) {
         const uint16_t si = c->sigs[i];
         const rt_tcheck_sig_t *s = &(st->sigs[si]);
         const uint8_t v = pd_read_bit(s->sig, s->offset, st->sdescs[si].is_vhdl);
         if (((c->masks[i] >> v) & 1u) == 0)
            return false;
      }
      return true;
   case RT_TC_COND_OR:
      for (uint8_t i = 0; i < c->nargs; i++) {
         const uint16_t si = c->sigs[i];
         const rt_tcheck_sig_t *s = &(st->sigs[si]);
         const uint8_t v = pd_read_bit(s->sig, s->offset, st->sdescs[si].is_vhdl);
         if (((c->masks[i] >> v) & 1u) != 0)
            return true;
      }
      return false;
   case RT_TC_COND_EQ_SIG: {
      const uint16_t s0 = c->sigs[0], s1 = c->sigs[1];
      const uint8_t va = pd_read_bit(st->sigs[s0].sig, st->sigs[s0].offset,
                                     st->sdescs[s0].is_vhdl);
      const uint8_t vb = pd_read_bit(st->sigs[s1].sig, st->sigs[s1].offset,
                                     st->sdescs[s1].is_vhdl);
      switch (c->nargs) {
      case RT_TC_EQ_LOG:  return va <= 1 && vb <= 1 && va == vb;
      case RT_TC_EQ_CASE: return va == vb;
      case RT_TC_NE_LOG:  return va <= 1 && vb <= 1 && va != vb;
      case RT_TC_NE_CASE: return va != vb;
      default:            return false;
      }
   }
   default:
      should_not_reach_here();
   }
}

__attribute__((noinline, cold))
static void tcheck_report_violation(rt_model_t *m, const rt_tcheck_stage_t *st,
                                    const rt_tcheck_entry_desc_t *ed,
                                    const rt_tcheck_state_t *cs,
                                    int64_t stamp, int64_t limit)
{
   diag_t *d = diag_new(DIAG_ERROR, &(cs->where->loc));

   static const char *names[] = {
      [V_TCHECK_SETUP]     = "$setup",
      [V_TCHECK_HOLD]      = "$hold",
      [V_TCHECK_RECOVERY]  = "$recovery",
      [V_TCHECK_REMOVAL]   = "$removal",
      [V_TCHECK_SETUPHOLD] = "$setuphold",
      [V_TCHECK_RECREM]    = "$recrem",
      [V_TCHECK_SKEW]      = "$skew",
      [V_TCHECK_WIDTH]     = "$width",
      [V_TCHECK_PERIOD]    = "$period",
   };

   LOCAL_TEXT_BUF tb = tb_new();
   get_instance_name(st->scope, tb);

   char stamp_buf[32], now_buf[32], limit_buf[32];
   fmt_time_r(stamp_buf, sizeof(stamp_buf), stamp, "");
   fmt_time_r(now_buf, sizeof(now_buf), model_now(m, NULL), "");
   fmt_time_r(limit_buf, sizeof(limit_buf), limit, "");

   diag_printf(d, "timing check violation: %s(%s, %s, %s)",
               names[ed->kind], stamp_buf, now_buf, limit_buf);
   diag_hint(d, NULL, "instance '%s'", tb_get(tb));

   emit_vhdl_diag(d, SEVERITY_ERROR);

   if (ed->has_notifier) {
      const rt_tcheck_sig_t *ns = &(st->sigs[ed->ntf_sig]);
      const uint8_t cur = pd_read_bit(ns->sig, ns->offset, false);
      if (cur != 2u) {   // 1'bz stays 1'bz (IEEE 1800-2017 31.6)
         const uint8_t nv = (cur == 0u) ? 1u : 0u;
         if (ns->sig->shared.flags & SIG_F_PACKED) {
            const uint32_t sflags = PACK_SRC_SCALAR
               | ((ns->sig->shared.flags & SIG_F_PACKED4) ? 0u : PACK_SRC_VEC2);
            x_deposit_packed(&(ns->sig->shared), ns->offset, 1, nv, 0, sflags);
         }
         else {
            uint8_t byte = nv;
            x_deposit_signal(&(ns->sig->shared), ns->offset, 1, &byte);
         }
      }
   }
}

static inline void tcheck_arm_data(rt_tcheck_stage_t *st, rt_tcheck_state_t *cs,
                                   uint32_t idx)
{
   rt_tcheck_hub_t *rh = cs->ref_hub;
   if (rh != NULL && rh->inline_ref_ok && !cs->armed) {
      cs->armed = 1;
      const rt_tcheck_target_t tgt = {
         .stage       = st,
         .state       = cs,
         .other_nexus = st->sigs[cs->ev1].nexus,
         .check_idx   = idx,
         .simple_sh   = 1u,
      };
      APUSH(rh->armed_targets, tgt);
   }
}

static inline void tcheck_sync_ref_hub(rt_tcheck_state_t *cs)
{
   const rt_tcheck_hub_t *rh = cs->ref_hub;
   if (rh != NULL && rh->ref_have) {
      if (!cs->have0 || rh->ref_stamp > cs->stamp0) {
         cs->stamp0 = rh->ref_stamp;
         cs->have0  = 1;
      }
   }
}

static inline void tcheck_eval_one(rt_model_t *m, rt_tcheck_stage_t *st,
                                   uint32_t idx, uint64_t now, uint32_t iter)
{
   rt_tcheck_state_t *cs = &(st->states[idx]);
   if (cs->last_eval_now == (int64_t)now && cs->last_eval_iter == iter)
      return;
   cs->last_eval_now  = (int64_t)now;
   cs->last_eval_iter = iter;

   const rt_tcheck_entry_desc_t *ed = &(st->entries[idx]);
   const int64_t inow = (int64_t)now;

   if (likely(ed->kind == V_TCHECK_SETUPHOLD || ed->kind == V_TCHECK_RECREM)) {
      tcheck_sync_ref_hub(cs);
      // With delayed signals the events are those of the delayed copies, so
      // the conditions and the notifier are at the delayed time (IEEE
      // 1800-2017 31.9.2, 31.9.3).  The times are kept as seen on the
      // delayed signals and the window is tested in terms of the original
      // signals, where it was written (31.9.1).
      const bool ref_now = tc_event_occurred(st, cs->ev0, ed->ev0_edge, now)
         && tc_eval_cond(st, &(ed->ev0_cond));
      const bool data_now = tc_event_occurred(st, cs->ev1, ed->ev1_edge, now)
         && tc_eval_cond(st, &(ed->ev1_cond));
      if (!ref_now && !data_now)
         return;

      const bool ts = tc_eval_cond(st, &(ed->ts_cond));
      const bool tc = tc_eval_cond(st, &(ed->tc_cond));
      const bool check_ok = (ref_now && data_now) ? (ts && tc) : tc;

      const int64_t old_ref  = cs->stamp0;
      const int64_t old_data = cs->stamp1;
      const int64_t ref_time  = ref_now ? inow : old_ref;
      const int64_t data_time = data_now ? inow : old_data;
      const bool have_ref  = ref_now || cs->have0;
      const bool have_data = data_now || cs->have1;

      if (check_ok && have_ref && have_data) {
         const int64_t setup = cs->lim0;
         const int64_t hold  = cs->lim1;
         const int64_t shift = cs->dly1 - cs->dly0;
         const int64_t diff  = data_time - ref_time - shift;
         const int64_t lo    = -setup;
         // The window is open at a nonzero setup limit: exclusive of its end
         // points (31.9.1) when negative; the reference event itself belongs
         // to the hold check
         const bool lo_ok = (setup != 0) ? (diff > lo) : (diff >= lo);
         if (unlikely(lo_ok && diff < hold)) {
            const int64_t stamp_disp = ref_now ? data_time : ref_time;
            // The limit adjusted for the delayed signals
            const int64_t limit_disp = (diff < 0) ? setup - shift
               : hold + shift;
            tcheck_report_violation(m, st, ed, cs, stamp_disp, limit_disp);
         }
      }

      if (ref_now && ts) {
         cs->stamp0 = inow;
         cs->have0  = 1;
      }
      if (data_now && ts) {
         cs->stamp1 = inow;
         cs->have1  = 1;
         tcheck_arm_data(st, cs, idx);
      }
      return;
   }

   const bool stamp_cond = tc_event_occurred(st, cs->ev0, ed->ev0_edge, now)
      && tc_eval_cond(st, &(ed->ev0_cond));
   const bool check_cond = tc_event_occurred(st, cs->ev1, ed->ev1_edge, now)
      && tc_eval_cond(st, &(ed->ev1_cond));

   if (check_cond) {
      const int64_t limit = cs->lim0;
      switch (ed->kind) {
      case V_TCHECK_SKEW: {
         const int64_t stamp  = stamp_cond ? inow : cs->stamp0;
         const bool    stamped = cs->have0 || stamp_cond;
         if (unlikely(stamped && (inow - stamp) > limit))
            tcheck_report_violation(m, st, ed, cs, stamp, limit);
         break;
      }
      case V_TCHECK_WIDTH:
      case V_TCHECK_PERIOD: {
         if (cs->have0) {
            const int64_t diff = inow - cs->stamp0;
            bool viol = diff < limit;
            if (ed->kind == V_TCHECK_WIDTH)
               viol = viol && (diff > cs->lim1);
            if (unlikely(viol))
               tcheck_report_violation(m, st, ed, cs, cs->stamp0, limit);
         }
         break;
      }
      default: {
         // $setup, $hold, $recovery, $removal
         const bool fail_simul = (ed->kind == V_TCHECK_HOLD
                                  || ed->kind == V_TCHECK_RECOVERY);
         const int64_t stamp = cs->stamp0;
         bool ok = !cs->have0 || (inow - stamp) >= limit;
         int64_t stamp_disp = stamp;
         if (fail_simul) {
            if (stamp_cond && limit > 0)
               ok = false;
            if (stamp_cond)
               stamp_disp = inow;
         }
         if (unlikely(!ok))
            tcheck_report_violation(m, st, ed, cs, stamp_disp, limit);
         break;
      }
      }
   }

   if (stamp_cond) {
      cs->stamp0 = inow;
      cs->have0  = 1;
   }
}

static inline void tcheck_eval_target(rt_model_t *m,
                                      const rt_tcheck_target_t *t,
                                      uint64_t now, uint32_t iter)
{
   const uint8_t mode = t->simple_sh;
   if (likely(mode != 0)) {
      rt_tcheck_state_t *cs = t->state;
      const int64_t inow = (int64_t)now;
      if (mode <= 2) {
         if (likely(t->other_nexus->last_event != now)) {
            if (mode == 1) {
               if (cs->have1) {
                  const int64_t diff  = cs->stamp1 - inow;
                  const int64_t setup = cs->lim0;
                  const bool lo_ok = (setup != 0)
                     ? (diff > -setup) : (diff >= -setup);
                  if (unlikely(lo_ok && diff < cs->lim1))
                     tcheck_report_violation(
                        m, t->stage, &(t->stage->entries[t->check_idx]),
                        cs, cs->stamp1, (diff < 0) ? setup : cs->lim1);
               }
               cs->stamp0 = inow;
               cs->have0  = 1;
            }
            else {
               tcheck_sync_ref_hub(cs);
               if (cs->have0) {
                  const int64_t diff  = inow - cs->stamp0;
                  const int64_t setup = cs->lim0;
                  const bool lo_ok = (setup != 0)
                     ? (diff > -setup) : (diff >= -setup);
                  if (unlikely(lo_ok && diff < cs->lim1))
                     tcheck_report_violation(
                        m, t->stage, &(t->stage->entries[t->check_idx]),
                        cs, cs->stamp0, (diff < 0) ? setup : cs->lim1);
               }
               cs->stamp1 = inow;
               cs->have1  = 1;
               tcheck_arm_data(t->stage, cs, t->check_idx);
            }
            return;
         }
      }
      else if (mode == 4) {
         // Unconditional $hold/$recovery stamp side (CLK fired)
         if (likely(t->other_nexus->last_event != now)) {
            cs->stamp0 = inow;
            cs->have0  = 1;
            return;
         }
      }
      else if (mode == 5) {
         // Unconditional $setup/$removal check side (CLK fired)
         if (likely(t->other_nexus->last_event != now)) {
            if (cs->have0 && unlikely((inow - cs->stamp0) < cs->lim0))
               tcheck_report_violation(
                  m, t->stage, &(t->stage->entries[t->check_idx]),
                  cs, cs->stamp0, cs->lim0);
            return;
         }
      }
      else if (mode == 6) {
         // Unconditional $width stamp edge
         cs->stamp0 = inow;
         cs->have0  = 1;
         return;
      }
      else if (mode == 7) {
         // Unconditional $width check edge
         if (cs->have0) {
            const int64_t diff = inow - cs->stamp0;
            if (unlikely(diff < cs->lim0 && diff > cs->lim1))
               tcheck_report_violation(
                  m, t->stage, &(t->stage->entries[t->check_idx]),
                  cs, cs->stamp0, cs->lim0);
         }
         return;
      }
   }
   tcheck_eval_one(m, t->stage, t->check_idx, now, iter);
}

static bool tcheck_watch_edge_hit(rt_model_t *m, rt_watch_t *w)
{
   rt_tcheck_hub_t *h = w->user_data;
   if (likely(h->inline_ref_ok && h->armed_targets.count == 0)) {
      const int64_t inow = (int64_t)m->now;
      if (h->ref_stamp_now != inow) {
         h->prev_ref_stamp = h->ref_stamp;
         h->prev_ref_have  = h->ref_have;
      }
      h->ref_stamp        = inow;
      h->ref_have         = 1;
      h->ref_stamp_now    = inow;
      w->inline_stamp_now = m->now;
      return false;
   }
   return true;
}

static bool tcheck_watch_edge_match(rt_model_t *m, rt_watch_t *w)
{
   rt_tcheck_hub_t *h = w->user_data;
   const rt_signal_t *s = h->sig;
   const uint8_t cur = s->shared.data[0] & 3u;
   const uint8_t old = s->shared.data[s->shared.size] & 3u;
   if (tc_match_edge(w->edge_filter == 1, s, old, cur, m->now))
      return tcheck_watch_edge_hit(m, w);
   if (unlikely(h->inline_ref_ok && h->ref_stamp_now == (int64_t)m->now)) {
      h->ref_stamp        = h->prev_ref_stamp;
      h->ref_have         = h->prev_ref_have;
      h->ref_stamp_now    = -1;
      w->inline_stamp_now = UINT64_MAX;
   }
   return false;
}

static void tcheck_hub_cb(uint64_t now, rt_signal_t *signal,
                          rt_watch_t *watch, void *user)
{
   rt_tcheck_hub_t *hub = user;
   if (unlikely(!tc_sig_event_now(hub->nexus, hub->count, now)))
      return;

   rt_model_t *m = get_model();
   const uint32_t iter = m->iteration;

   if (hub->inline_ref_ok) {
      const uint8_t cur = pd_read_bit(hub->sig, hub->offset, false);
      const uint8_t old = pd_read_last_bit(hub->sig, hub->offset, false);
      if (!tc_match_edge(hub->watch->edge_filter == 1, hub->sig, old, cur,
                         now))
         return;

      const int64_t inow = (int64_t)now;
      unsigned i = 0;
      while (i < hub->armed_targets.count) {
         const rt_tcheck_target_t *t = &(hub->armed_targets.items[i]);
         tcheck_eval_target(m, t, now, iter);
         rt_tcheck_state_t *cs = t->state;
         if ((__int128)cs->stamp1 + (__int128)cs->lim0 < (__int128)inow) {
            cs->armed = 0;
            hub->armed_targets.items[i] =
               hub->armed_targets.items[--hub->armed_targets.count];
         }
         else
            i++;
      }

      if (hub->ref_stamp_now != inow) {
         hub->prev_ref_stamp = hub->ref_stamp;
         hub->prev_ref_have  = hub->ref_have;
      }
      hub->ref_stamp     = inow;
      hub->ref_have      = 1;
      hub->ref_stamp_now = inow;
      return;
   }

   if (hub->lvl_targets.count > 0
       && (now > 0 || !tc_initial_change(hub->sig, hub->offset, hub->count,
                                         hub->is_vhdl))) {
      const rt_tcheck_target_t *items = hub->lvl_targets.items;
      const unsigned n = hub->lvl_targets.count;
      for (unsigned i = 0; i < n; i++)
         tcheck_eval_target(m, &(items[i]), now, iter);
   }

   if (hub->pos_targets.count > 0 || hub->neg_targets.count > 0) {
      const uint8_t cur = pd_read_bit(hub->sig, hub->offset, hub->is_vhdl);
      const uint8_t old = pd_read_last_bit(hub->sig, hub->offset, hub->is_vhdl);
      if (hub->pos_targets.count > 0
          && tc_match_edge(true, hub->sig, old, cur, now)) {
         const rt_tcheck_target_t *items = hub->pos_targets.items;
         const unsigned n = hub->pos_targets.count;
         for (unsigned i = 0; i < n; i++)
            tcheck_eval_target(m, &(items[i]), now, iter);
      }
      if (hub->neg_targets.count > 0
          && tc_match_edge(false, hub->sig, old, cur, now)) {
         const rt_tcheck_target_t *items = hub->neg_targets.items;
         const unsigned n = hub->neg_targets.count;
         for (unsigned i = 0; i < n; i++)
            tcheck_eval_target(m, &(items[i]), now, iter);
      }
   }
}

static rt_tcheck_hub_t *tcheck_get_hub(rt_model_t *m, const rt_tcheck_sig_t *s,
                                       uint8_t is_vhdl)
{
   if (m->tcheck_hub_map == NULL)
      m->tcheck_hub_map = hash_new(64);

   rt_tcheck_hub_t *head = hash_get(m->tcheck_hub_map, s->sig);
   for (rt_tcheck_hub_t *h = head; h != NULL; h = h->next) {
      if (h->offset == s->offset && h->count == s->count
          && h->is_vhdl == is_vhdl)
         return h;
   }

   rt_tcheck_hub_t *h = xcalloc(sizeof(rt_tcheck_hub_t));
   h->sig           = s->sig;
   h->nexus         = s->nexus;
   h->offset        = s->offset;
   h->count         = s->count;
   h->is_vhdl       = is_vhdl;
   h->inline_ref_ok = 1;
   h->ref_stamp_now = -1;
   h->next          = head;

   rt_watch_t *w = watch_new(m, tcheck_hub_cb, h, WATCH_POSTPONED, 1);
   w->inline_stamp_now = UINT64_MAX;
   const bool packed = !!(s->sig->shared.flags & SIG_F_PACKED);
   model_set_event_cb(m, s->sig, packed ? 0 : s->offset, s->count, w);
   h->watch = w;

   hash_put(m->tcheck_hub_map, s->sig, h);
   APUSH(m->tcheck_hubs, h);
   return h;
}

static void tcheck_hub_update_filter(rt_tcheck_hub_t *h, uint8_t simple_sh)
{
   if (simple_sh != 1)
      h->inline_ref_ok = 0;

   if (h->is_vhdl || h->offset != 0 || h->count != 1
       || (h->sig->shared.flags & SIG_F_PACKED)) {
      h->watch->edge_filter = 0;
      h->inline_ref_ok = 0;
      return;
   }
   if (h->lvl_targets.count == 0 && h->neg_targets.count == 0
       && h->pos_targets.count > 0)
      h->watch->edge_filter = 1;
   else if (h->lvl_targets.count == 0 && h->pos_targets.count == 0
            && h->neg_targets.count > 0)
      h->watch->edge_filter = 2;
   else {
      h->watch->edge_filter = 0;
      h->inline_ref_ok = 0;
   }
}

static void tcheck_hub_add_target(rt_tcheck_hub_t *h, uint8_t edge,
                                  rt_tcheck_stage_t *st, uint32_t idx,
                                  uint8_t simple_sh, rt_nexus_t *other_nexus)
{
   const rt_tcheck_target_t tgt = {
      .stage       = st,
      .state       = &(st->states[idx]),
      .other_nexus = other_nexus,
      .check_idx   = idx,
      .simple_sh   = simple_sh,
   };
   switch (edge) {
   case RT_TC_EDGE_LEVEL:
      APUSH(h->lvl_targets, tgt);
      break;
   case RT_TC_EDGE_POSEDGE:
      APUSH(h->pos_targets, tgt);
      break;
   case RT_TC_EDGE_NEGEDGE:
      APUSH(h->neg_targets, tgt);
      break;
   case RT_TC_EDGE_EDGE:
      APUSH(h->pos_targets, tgt);
      APUSH(h->neg_targets, tgt);
      break;
   }
   tcheck_hub_update_filter(h, simple_sh);
}

static bool tcheck_is_inert(const rt_tcheck_entry_desc_t *ed,
                            int64_t lim0, int64_t lim1)
{
   if (ed->ev0_cond.kind == RT_TC_COND_FALSE
       || ed->ev1_cond.kind == RT_TC_COND_FALSE
       || ed->ts_cond.kind == RT_TC_COND_FALSE
       || ed->tc_cond.kind == RT_TC_COND_FALSE)
      return true;

   switch (ed->kind) {
   case V_TCHECK_SETUPHOLD:
   case V_TCHECK_RECREM: {
      const __int128 sum = (__int128)lim0 + (__int128)lim1;
      if (lim0 < 0 || lim1 < 0) {
         // The window is exclusive of its end points and cannot hold an
         // event if it is smaller than two units of precision (31.9.1)
         return sum < 2 * (__int128)MAX(ed->prec, 1);
      }
      return (lim0 > 0) ? (sum <= 1) : (sum <= 0);
   }
   case V_TCHECK_SETUP:
   case V_TCHECK_HOLD:
   case V_TCHECK_RECOVERY:
   case V_TCHECK_REMOVAL:
   case V_TCHECK_PERIOD:
      return lim0 <= 0;
   case V_TCHECK_WIDTH:
      return lim0 <= 0 || (__int128)lim0 <= (__int128)lim1 + 1;
   case V_TCHECK_SKEW:
      return false;
   default:
      return true;
   }
}

static void tcheck_stage_free_all(rt_model_t *m)
{
   for (unsigned i = 0; i < m->tcheck_hubs.count; i++) {
      rt_tcheck_hub_t *h = m->tcheck_hubs.items[i];
      ACLEAR(h->pos_targets);
      ACLEAR(h->neg_targets);
      ACLEAR(h->lvl_targets);
      ACLEAR(h->armed_targets);
      free(h);
   }
   ACLEAR(m->tcheck_hubs);

   if (m->tcheck_hub_map != NULL) {
      hash_free(m->tcheck_hub_map);
      m->tcheck_hub_map = NULL;
   }

   for (unsigned i = 0; i < m->tcheck_stages.count; i++) {
      rt_tcheck_stage_t *st = m->tcheck_stages.items[i];
      free(st->sigs);
      free(st->states);
      free(st->need);
      free(st);
   }
   ACLEAR(m->tcheck_stages);
}

void *x_tcheck_stage_new(const void *shape, size_t shape_size,
                         const int64_t *slots)
{
   rt_model_t *m = get_model();
   shape = path_blob_intern(m, shape, shape_size);

   const rt_tcheck_shape_hdr_t *shdr = shape;
   const rt_tcheck_entry_desc_t *entries =
      (const rt_tcheck_entry_desc_t *)(shdr + 1);
   const rt_tcheck_sig_desc_t *sdescs =
      (const rt_tcheck_sig_desc_t *)(entries + shdr->nchecks);

   rt_tcheck_stage_t *st = xcalloc(sizeof(rt_tcheck_stage_t));
   st->shdr    = shdr;
   st->entries = entries;
   st->sdescs  = sdescs;
   st->scope   = model_thread(m)->active_scope;
   st->sigs    = shdr->nsigs > 0
      ? xcalloc_array(shdr->nsigs, sizeof(rt_tcheck_sig_t)) : NULL;
   st->states  = shdr->nchecks > 0
      ? xcalloc_array(shdr->nchecks, sizeof(rt_tcheck_state_t)) : NULL;

   st->need = shdr->nsigs > 0 ? xcalloc(shdr->nsigs) : NULL;

   bool any_active = false;
   for (uint32_t i = 0; i < shdr->nchecks; i++) {
      const rt_tcheck_entry_desc_t *ed = &(entries[i]);
      const int64_t lim0 = (ed->lim0_slot != RT_TC_NO_SLOT && slots != NULL)
         ? slots[ed->lim0_slot] : ed->lim0_const;
      const int64_t lim1 = (ed->lim1_slot != RT_TC_NO_SLOT && slots != NULL)
         ? slots[ed->lim1_slot] : ed->lim1_const;
      const bool active = !tcheck_is_inert(ed, lim0, lim1);
      if (active)
         any_active = true;

      // A side is watched through its delayed copy only if it is delayed
      // by a nonzero time: a zero delay is a copy that never differs
      const int64_t dly0 = (ed->ev0_dsig == RT_TC_NO_SLOT) ? 0
         : (ed->dly0_slot != RT_TC_NO_SLOT && slots != NULL)
         ? slots[ed->dly0_slot] : ed->dly0_const;
      const int64_t dly1 = (ed->ev1_dsig == RT_TC_NO_SLOT) ? 0
         : (ed->dly1_slot != RT_TC_NO_SLOT && slots != NULL)
         ? slots[ed->dly1_slot] : ed->dly1_const;

      st->states[i] = (rt_tcheck_state_t){
         .lim0          = lim0,
         .lim1          = lim1,
         .last_eval_now = -1,
         .active        = active ? 1u : 0u,
         .dly0          = dly0,
         .dly1          = dly1,
         .ev0           = dly0 != 0 ? ed->ev0_dsig : ed->ev0_sig,
         .ev1           = dly1 != 0 ? ed->ev1_dsig : ed->ev1_sig,
      };

      if (!active)
         continue;

      st->need[st->states[i].ev0] = 1;
      st->need[st->states[i].ev1] = 1;
      if (ed->has_notifier)
         st->need[ed->ntf_sig] = 1;

      const rt_tcheck_cond_t *conds[] = {
         &(ed->ev0_cond), &(ed->ev1_cond), &(ed->ts_cond), &(ed->tc_cond),
      };
      for (int k = 0; k < 4; k++) {
         const rt_tcheck_cond_t *c = conds[k];
         const int nsig = (c->kind == RT_TC_COND_BIT_MASK) ? 1
            : (c->kind == RT_TC_COND_EQ_SIG) ? 2
            : (c->kind == RT_TC_COND_AND || c->kind == RT_TC_COND_OR)
            ? c->nargs : 0;
         for (int j = 0; j < nsig; j++)
            st->need[c->sigs[j]] = 1;
      }
   }

   st->any_active = any_active;
   return st;
}

void x_tcheck_stage_add_sig(void *stage, uint32_t idx, sig_shared_t *sig,
                            uint32_t offset, uint32_t count)
{
   rt_tcheck_stage_t *st = stage;
   if (!st->any_active)
      return;
   assert(idx < st->shdr->nsigs);
   if (!st->need[idx])
      return;

   rt_model_t *m = get_model();
   rt_signal_t *s = container_of(sig, rt_signal_t, shared);

   const bool packed = !!(sig->flags & SIG_F_PACKED);
   const uint32_t eff_cnt = packed ? (count > 0 ? 1u : 0u) : count;
   rt_nexus_t *n = packed ? &(s->nexus) : split_nexus(m, s, offset, eff_cnt);

   st->sigs[idx] = (rt_tcheck_sig_t){
      .sig    = s,
      .nexus  = n,
      .offset = offset,
      .count  = eff_cnt,
   };
}

void x_tcheck_stage_set_locus(void *stage, uint32_t idx, object_t *where)
{
   rt_tcheck_stage_t *st = stage;
   if (!st->any_active)
      return;
   assert(idx < st->shdr->nchecks);
   st->states[idx].where = where;
}

uint32_t model_tcheck_stage_count(const rt_model_t *m)
{
   return m != NULL ? m->tcheck_stages.count : 0;
}

void model_tcheck_stage_info(const rt_model_t *m, uint32_t idx,
                             const rt_tcheck_shape_hdr_t **shdr,
                             const rt_tcheck_entry_desc_t **entries,
                             const rt_tcheck_sig_desc_t **sdescs)
{
   assert(idx < m->tcheck_stages.count);
   const rt_tcheck_stage_t *st = m->tcheck_stages.items[idx];
   if (shdr != NULL) *shdr = st->shdr;
   if (entries != NULL) *entries = st->entries;
   if (sdescs != NULL) *sdescs = st->sdescs;
}

void model_tcheck_stage_sig_info(const rt_model_t *m, uint32_t idx,
                                 uint32_t sidx, rt_signal_t **sig,
                                 uint32_t *offset, uint32_t *count)
{
   assert(idx < m->tcheck_stages.count);
   const rt_tcheck_stage_t *st = m->tcheck_stages.items[idx];
   assert(sidx < st->shdr->nsigs);
   const rt_tcheck_sig_t *s = &(st->sigs[sidx]);
   if (sig != NULL) *sig = s->sig;
   if (offset != NULL) *offset = s->offset;
   if (count != NULL) *count = s->count;
}

bool model_tcheck_stage_check_info(const rt_model_t *m, uint32_t idx,
                                   uint32_t cidx, int64_t *lim0, int64_t *lim1,
                                   int64_t *dly0, int64_t *dly1,
                                   uint16_t *ev0, uint16_t *ev1)
{
   assert(idx < m->tcheck_stages.count);
   const rt_tcheck_stage_t *st = m->tcheck_stages.items[idx];
   assert(cidx < st->shdr->nchecks);
   const rt_tcheck_state_t *cs = &(st->states[cidx]);
   if (lim0 != NULL) *lim0 = cs->lim0;
   if (lim1 != NULL) *lim1 = cs->lim1;
   if (dly0 != NULL) *dly0 = cs->dly0;
   if (dly1 != NULL) *dly1 = cs->dly1;
   if (ev0 != NULL) *ev0 = cs->ev0;
   if (ev1 != NULL) *ev1 = cs->ev1;
   return cs->active != 0;
}

void model_tcheck_report_violation(rt_model_t *m, uint32_t stage_idx,
                                   uint32_t check_idx, int64_t stamp,
                                   int64_t limit)
{
   assert(stage_idx < m->tcheck_stages.count);
   const rt_tcheck_stage_t *st = m->tcheck_stages.items[stage_idx];
   assert(check_idx < st->shdr->nchecks);
   tcheck_report_violation(m, st, &(st->entries[check_idx]),
                           &(st->states[check_idx]), stamp, limit);
}

void model_tcheck_stage_attach_kernel(rt_model_t *m, uint32_t idx)
{
   assert(idx < m->tcheck_stages.count);
   rt_tcheck_stage_t *st = m->tcheck_stages.items[idx];
   if (st->attached || !st->any_active)
      return;
   st->attached = true;

   for (uint32_t s = 0; s < st->shdr->nsigs; s++) {
      if (!st->need[s] || st->sigs[s].sig == NULL)
         continue;
      rt_signal_t *sig = st->sigs[s].sig;
      if (unlikely(sig->shared.flags & SIG_F_CORE_BRIDGE))
         rt_svcore_bridge_teardown(m, sig);
      if (unlikely((sig->shared.flags & (SIG_F_ISLAND | SIG_F_OBSERVED))
                   == SIG_F_ISLAND))
         rt_island_on_observer_attached(m, sig);
      sig->shared.flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
      sig->shared.flags &= ~SIG_F_FAST_DIRECT;
   }

   for (uint32_t i = 0; i < st->shdr->nchecks; i++) {
      if (!st->states[i].active)
         continue;

      const rt_tcheck_entry_desc_t *ed = &(st->entries[i]);
      const bool no_cond =
         ed->ev0_cond.kind == RT_TC_COND_NONE
         && ed->ev1_cond.kind == RT_TC_COND_NONE
         && ed->ts_cond.kind == RT_TC_COND_NONE
         && ed->tc_cond.kind == RT_TC_COND_NONE;

      const uint16_t ev0 = st->states[i].ev0, ev1 = st->states[i].ev1;
      const bool delayed = st->states[i].dly0 != 0 || st->states[i].dly1 != 0;
      const rt_tcheck_sig_t *s0 = &(st->sigs[ev0]);
      const rt_tcheck_sig_t *s1 = &(st->sigs[ev1]);

      uint8_t mode0 = 0, mode1 = 0;
      rt_nexus_t *other0 = NULL, *other1 = NULL;
      if (no_cond && !delayed) {
         if ((ed->kind == V_TCHECK_SETUPHOLD || ed->kind == V_TCHECK_RECREM)
             && ev0 != ev1) {
            if (s1->nexus->width >= s1->count) {
               mode0 = 1u;
               other0 = s1->nexus;
            }
            if (s0->nexus->width >= s0->count) {
               mode1 = 2u;
               other1 = s0->nexus;
            }
         }
         else if ((ed->kind == V_TCHECK_HOLD || ed->kind == V_TCHECK_RECOVERY)
                  && ev0 != ev1
                  && s1->nexus->width >= s1->count) {
            mode0 = 4u;
            other0 = s1->nexus;
         }
         else if ((ed->kind == V_TCHECK_SETUP || ed->kind == V_TCHECK_REMOVAL)
                  && ev0 != ev1
                  && s0->nexus->width >= s0->count) {
            mode1 = 5u;
            other1 = s0->nexus;
         }
         else if (ed->kind == V_TCHECK_WIDTH
                  && (ed->ev0_edge == RT_TC_EDGE_POSEDGE
                      || ed->ev0_edge == RT_TC_EDGE_NEGEDGE)) {
            mode0 = 6u;
            mode1 = 7u;
         }
      }

      rt_tcheck_hub_t *h0 = tcheck_get_hub(
         m, s0, st->sdescs[ev0].is_vhdl);
      tcheck_hub_add_target(h0, ed->ev0_edge, st, i, mode0, other0);
      if (mode0 == 1u)
         st->states[i].ref_hub = h0;

      if (ev1 != ev0 || ed->ev1_edge != ed->ev0_edge) {
         rt_tcheck_hub_t *h1 = tcheck_get_hub(
            m, s1, st->sdescs[ev1].is_vhdl);
         tcheck_hub_add_target(h1, ed->ev1_edge, st, i, mode1, other1);
      }
   }
}

void x_tcheck_stage_finish(void *stage)
{
   rt_tcheck_stage_t *st = stage;
   if (!st->any_active) {
      free(st->sigs);
      free(st->states);
      free(st->need);
      free(st);
      return;
   }

   rt_model_t *m = get_model();
   APUSH(m->tcheck_stages, st);
}

bool x_tcheck_initial_bit(const sig_shared_t *ss, uint32_t offset,
                          bool is_vhdl)
{
   // For the process lowered for a timing check the stage does not take
   const rt_signal_t *s = container_of(ss, const rt_signal_t, shared);
   return tc_initial_bit(s, pd_read_last_bit(s, offset, is_vhdl));
}

////////////////////////////////////////////////////////////////////////////////
// S0 runtime/stage statistics (gated on NVC_SVSIM_RTSTATS)

typedef struct {
   uint64_t key;
   uint32_t gen;
} s0_due_slot_t;

typedef struct {
   jit_handle_t handle;
   uint64_t     count;
} s0_proc_entry_t;

struct _rt_s0_stats {
   uint64_t path_cbs;
   uint64_t path_cbs_nochg;
   uint64_t net_cbs;
   uint64_t net_cbs_nochg;
   uint64_t tx_path_sched;
   uint64_t tx_net_sched;
   uint64_t tx_path_after0;
   uint64_t tx_net_after0;
   uint64_t tx_cancelled;
   uint64_t tx_matured;
   uint64_t tx_depth_gt1;
   uint32_t tx_max_depth;

   uint64_t cur_step_time;
   uint32_t step_gen;
   uint32_t step_due_cnt;
   uint32_t due_cap;
   s0_due_slot_t *due_tab;
   uint64_t due_steps;
   uint64_t due_total;
   uint32_t due_max;
   uint64_t due_hist[6];   // 1, 2..4, 5..16, 17..64, 65..256, >256

   uint64_t proc_total;
   uint32_t proc_cap;
   uint32_t proc_used;
   s0_proc_entry_t *proc_tab;

   uint32_t drv_cap;
   uint32_t drv_used;
   rt_source_t **drv_tab;
};

static rt_s0_stats_t *s0_stats_new(void)
{
   rt_s0_stats_t *s0 = xcalloc(sizeof(rt_s0_stats_t));
   s0->cur_step_time = UINT64_MAX;
   s0->step_gen      = 1;
   s0->due_cap       = 256;
   s0->due_tab       = xcalloc_array(s0->due_cap, sizeof(s0_due_slot_t));
   s0->proc_cap      = 256;
   s0->proc_tab      = xcalloc_array(s0->proc_cap, sizeof(s0_proc_entry_t));
   for (uint32_t i = 0; i < s0->proc_cap; i++)
      s0->proc_tab[i].handle = JIT_HANDLE_INVALID;
   s0->drv_cap       = 256;
   s0->drv_tab       = xcalloc_array(s0->drv_cap, sizeof(rt_source_t *));
   return s0;
}

static void s0_stats_flush_step(rt_s0_stats_t *s0)
{
   const uint32_t n = s0->step_due_cnt;
   if (n == 0)
      return;
   s0->due_steps++;
   s0->due_total += n;
   if (n > s0->due_max)
      s0->due_max = n;
   if (n == 1)
      s0->due_hist[0]++;
   else if (n <= 4)
      s0->due_hist[1]++;
   else if (n <= 16)
      s0->due_hist[2]++;
   else if (n <= 64)
      s0->due_hist[3]++;
   else if (n <= 256)
      s0->due_hist[4]++;
   else
      s0->due_hist[5]++;
   s0->step_due_cnt = 0;
}

static void s0_stats_add_due(rt_s0_stats_t *s0, uint64_t now, uint64_t when)
{
   if (now != s0->cur_step_time) {
      s0_stats_flush_step(s0);
      s0->cur_step_time = now;
      s0->step_gen++;
      if (s0->step_gen == 0) {
         memset(s0->due_tab, 0, s0->due_cap * sizeof(s0_due_slot_t));
         s0->step_gen = 1;
      }
   }

   if (s0->step_due_cnt * 2 >= s0->due_cap) {
      const uint32_t new_cap = s0->due_cap * 2;
      s0_due_slot_t *ntab = xcalloc_array(new_cap, sizeof(s0_due_slot_t));
      const uint32_t mask = new_cap - 1;
      for (uint32_t i = 0; i < s0->due_cap; i++) {
         if (s0->due_tab[i].gen != s0->step_gen)
            continue;
         uint32_t idx = (uint32_t)((s0->due_tab[i].key * UINT64_C(11400714819323198485)) >> 32) & mask;
         while (ntab[idx].gen == s0->step_gen)
            idx = (idx + 1) & mask;
         ntab[idx] = s0->due_tab[i];
      }
      free(s0->due_tab);
      s0->due_tab = ntab;
      s0->due_cap = new_cap;
   }

   const uint32_t mask = s0->due_cap - 1;
   uint32_t idx = (uint32_t)((when * UINT64_C(11400714819323198485)) >> 32) & mask;
   for (;;) {
      if (s0->due_tab[idx].gen != s0->step_gen) {
         s0->due_tab[idx].key = when;
         s0->due_tab[idx].gen = s0->step_gen;
         s0->step_due_cnt++;
         return;
      }
      if (s0->due_tab[idx].key == when)
         return;
      idx = (idx + 1) & mask;
   }
}

static void s0_stats_track_drv(rt_s0_stats_t *s0, rt_source_t *d)
{
   if (s0->drv_used * 2 >= s0->drv_cap) {
      const uint32_t new_cap = s0->drv_cap * 2;
      rt_source_t **ntab = xcalloc_array(new_cap, sizeof(rt_source_t *));
      const uint32_t mask = new_cap - 1;
      for (uint32_t i = 0; i < s0->drv_cap; i++) {
         rt_source_t *p = s0->drv_tab[i];
         if (p == NULL)
            continue;
         uint32_t idx = (uint32_t)((((uintptr_t)p) >> 4) * UINT64_C(11400714819323198485) >> 32) & mask;
         while (ntab[idx] != NULL)
            idx = (idx + 1) & mask;
         ntab[idx] = p;
      }
      free(s0->drv_tab);
      s0->drv_tab = ntab;
      s0->drv_cap = new_cap;
   }

   const uint32_t mask = s0->drv_cap - 1;
   uint32_t idx = (uint32_t)((((uintptr_t)d) >> 4) * UINT64_C(11400714819323198485) >> 32) & mask;
   for (;;) {
      if (s0->drv_tab[idx] == d)
         return;
      if (s0->drv_tab[idx] == NULL) {
         s0->drv_tab[idx] = d;
         s0->drv_used++;
         return;
      }
      idx = (idx + 1) & mask;
   }
}

static void s0_stats_record_cb(rt_s0_stats_t *s0, bool is_net, bool nochg)
{
   if (is_net) {
      s0->net_cbs++;
      if (nochg)
         s0->net_cbs_nochg++;
   }
   else {
      s0->path_cbs++;
      if (nochg)
         s0->path_cbs_nochg++;
   }
}

static void s0_stats_record_drive(rt_model_t *m, rt_path_stage_t *st,
                                  rt_nexus_t *n, uint8_t byte,
                                  int64_t after, int64_t reject)
{
   rt_s0_stats_t *s0 = m->s0_stats;
   const bool is_net = (st->shdr->kind == RT_PD_KIND_NET);
   if (after == 0) {
      if (is_net)
         s0->tx_net_after0++;
      else
         s0->tx_path_after0++;
      if (n != NULL) {
         rt_source_t *d = find_driver(n, &st->driver_id);
         if (d != NULL) {
            for (waveform_t *it = d->u.driver.waveforms.next; it != NULL; it = it->next)
               s0->tx_cancelled++;
         }
      }
      return;
   }

   if (is_net)
      s0->tx_net_sched++;
   else
      s0->tx_path_sched++;

   const uint64_t when = m->now + (uint64_t)after;
   s0_stats_add_due(s0, m->now, when);

   rt_source_t *d = find_driver(n, &st->driver_id);
   if (d != NULL) {
      s0_stats_track_drv(s0, d);
      uint32_t kept = 0, cancelled = 0;
      waveform_t *it = d->u.driver.waveforms.next;
      while (it != NULL && it->when < when) {
         if (it->when >= when - (uint64_t)reject
             && !cmp_bytes(&byte, value_ptr(n, &it->value), 1))
            cancelled++;
         else
            kept++;
         it = it->next;
      }
      while (it != NULL) {
         cancelled++;
         it = it->next;
      }
      const uint32_t new_depth = kept + 1;
      s0->tx_cancelled += cancelled;
      if (new_depth > 1)
         s0->tx_depth_gt1++;
      if (new_depth > s0->tx_max_depth)
         s0->tx_max_depth = new_depth;
   }
}

static void s0_stats_count_proc(rt_s0_stats_t *s0, const rt_proc_t *proc)
{
   s0->proc_total++;
   const jit_handle_t h = proc->closure.handle;
   if (s0->proc_used * 2 >= s0->proc_cap) {
      const uint32_t new_cap = s0->proc_cap * 2;
      s0_proc_entry_t *ntab = xcalloc_array(new_cap, sizeof(s0_proc_entry_t));
      for (uint32_t i = 0; i < new_cap; i++)
         ntab[i].handle = JIT_HANDLE_INVALID;
      const uint32_t mask = new_cap - 1;
      for (uint32_t i = 0; i < s0->proc_cap; i++) {
         if (s0->proc_tab[i].handle == JIT_HANDLE_INVALID)
            continue;
         uint32_t idx = (s0->proc_tab[i].handle * 2654435761u) & mask;
         while (ntab[idx].handle != JIT_HANDLE_INVALID)
            idx = (idx + 1) & mask;
         ntab[idx] = s0->proc_tab[i];
      }
      free(s0->proc_tab);
      s0->proc_tab = ntab;
      s0->proc_cap = new_cap;
   }

   const uint32_t mask = s0->proc_cap - 1;
   uint32_t idx = (h * 2654435761u) & mask;
   for (;;) {
      if (s0->proc_tab[idx].handle == h) {
         s0->proc_tab[idx].count++;
         return;
      }
      if (s0->proc_tab[idx].handle == JIT_HANDLE_INVALID) {
         s0->proc_tab[idx].handle = h;
         s0->proc_tab[idx].count = 1;
         s0->proc_used++;
         return;
      }
      idx = (idx + 1) & mask;
   }
}

static int s0_proc_cmp(const void *a, const void *b)
{
   const s0_proc_entry_t *pa = a;
   const s0_proc_entry_t *pb = b;
   if (pb->count > pa->count) return 1;
   if (pb->count < pa->count) return -1;
   return 0;
}

typedef struct {
   rt_signal_t *sig;
   uint32_t     nwatches;
   uint32_t     nsvsim;
} s0_watch_sig_t;

static int s0_watch_cmp(const void *a, const void *b)
{
   const s0_watch_sig_t *wa = a;
   const s0_watch_sig_t *wb = b;
   if (wb->nwatches > wa->nwatches) return 1;
   if (wb->nwatches < wa->nwatches) return -1;
   return 0;
}

static void s0_stats_report_and_free(rt_model_t *m)
{
   rt_s0_stats_t *s0 = m->s0_stats;
   m->s0_stats = NULL;
   if (s0 == NULL)
      return;

   s0_stats_flush_step(s0);

   if (m->was_reset) {
      const char *stenv = getenv("NVC_SVSIM_STAGE");
      const bool stage_on = stenv == NULL || *stenv == '\0' || *stenv != '0';
      unsigned n_path = 0, n_net = 0, n_thunk = 0, n_cond = 0, n_stamps = 0;
      unsigned n_multidst = 0, n_wide = 0, n_uniform = 0, n_allzero = 0;
      unsigned n_port_island = 0;
      for (unsigned i = 0; i < m->path_stages.count; i++) {
         const rt_path_stage_t *st = m->path_stages.items[i];
         if (st->shdr->kind == RT_PD_KIND_NET)
            n_net++;
         else
            n_path++;
         if (st->shdr->n_thunk_conds > 0) n_thunk++;
         if (st->shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE)) n_cond++;
         if (st->shdr->nstamps > 0) n_stamps++;
         if (st->shdr->ndsts > 1) n_multidst++;
         if (st->shdr->width > 1) n_wide++;
         const uint32_t vf = st->use_cval
            ? (m->pd_cvals.u32[st->cval_off] & RT_PD_CV_FLAGS_MASK)
            : st->vhdr->flags;
         if (vf & RT_PD_VALS_ALL_SAME_DLY) n_uniform++;
         if (vf & RT_PD_VALS_ALL_ZERO) n_allzero++;
         if (st->port_sig->shared.flags & SIG_F_ISLAND) n_port_island++;
      }

      uint32_t sv_hpath = 0, sv_hnet = 0, sv_max_depth = 0;
      uint64_t sv_cb_path = 0, sv_cb_net = 0;
      uint64_t sv_tx_sched = 0, sv_tx_cancel = 0, sv_tx_mature = 0;
      uint64_t sv_tx_after0 = 0, sv_tx_deep = 0;
      if (m->svsim != NULL)
         rt_svsim_stage_stats(m->svsim, &sv_hpath, &sv_hnet,
                              &sv_cb_path, &sv_cb_net,
                              &sv_tx_sched, &sv_tx_cancel, &sv_tx_mature,
                              &sv_tx_after0, &sv_tx_deep, &sv_max_depth);
      const unsigned n_hosted = sv_hpath + sv_hnet;
      const unsigned n_kern = m->path_stages.count - n_hosted;

      fprintf(stderr, "SVSIM-RT: stages total=%u (svsim=%u kernel=%u reason=%s)"
              " path=%u(sv=%u) net=%u(sv=%u) cond=%u(thunk=%u) stamps=%u multidst=%u"
              " wide=%u uniform=%u allzero=%u port_island=%u\n",
              m->path_stages.count, n_hosted, n_kern,
              stage_on ? (n_hosted > 0 ? "hosted" : "kernel") : "hostoff",
              n_path, sv_hpath, n_net, sv_hnet, n_cond, n_thunk, n_stamps, n_multidst,
              n_wide, n_uniform, n_allzero, n_port_island);

      const uint64_t tx_sched = s0->tx_path_sched + s0->tx_net_sched + sv_tx_sched;
      const uint64_t tx_after0 = s0->tx_path_after0 + s0->tx_net_after0 + sv_tx_after0;
      uint64_t tx_pending = 0;
      for (uint32_t i = 0; i < s0->drv_cap; i++) {
         rt_source_t *d = s0->drv_tab[i];
         if (d == NULL)
            continue;
         for (waveform_t *it = d->u.driver.waveforms.next; it != NULL; it = it->next)
            tx_pending++;
      }
      const uint64_t k_sched = s0->tx_path_sched + s0->tx_net_sched;
      const uint64_t k_matured = (k_sched >= s0->tx_cancelled + tx_pending)
         ? (k_sched - s0->tx_cancelled - tx_pending) : 0;
      const uint64_t tx_matured = k_matured + sv_tx_mature;
      const uint64_t tx_cancelled = s0->tx_cancelled + sv_tx_cancel;
      const uint64_t tx_depth_gt1 = s0->tx_depth_gt1 + sv_tx_deep;
      const uint32_t tx_max_depth = MAX(s0->tx_max_depth, sv_max_depth);
      fprintf(stderr, "SVSIM-RT: cbs path=%"PRIu64"(nochg=%"PRIu64" sv=%"PRIu64")"
              " net=%"PRIu64"(nochg=%"PRIu64" sv=%"PRIu64")\n",
              s0->path_cbs + sv_cb_path, s0->path_cbs_nochg, sv_cb_path,
              s0->net_cbs + sv_cb_net, s0->net_cbs_nochg, sv_cb_net);
      fprintf(stderr, "SVSIM-RT: tx sched=%"PRIu64"(path=%"PRIu64" net=%"PRIu64" sv=%"PRIu64")"
              " cancelled=%"PRIu64" matured=%"PRIu64
              " after0=%"PRIu64"(path=%"PRIu64" net=%"PRIu64" sv=%"PRIu64")"
              " depth_gt1=%"PRIu64" max_depth=%u\n",
              tx_sched, s0->tx_path_sched, s0->tx_net_sched, sv_tx_sched,
              tx_cancelled, tx_matured,
              tx_after0, s0->tx_path_after0, s0->tx_net_after0, sv_tx_after0,
              tx_depth_gt1, tx_max_depth);
      fprintf(stderr, "SVSIM-RT: due steps=%"PRIu64" avg=%.2f max=%u"
              " hist=[1:%"PRIu64" 2-4:%"PRIu64" 5-16:%"PRIu64
              " 17-64:%"PRIu64" 65-256:%"PRIu64" >256:%"PRIu64"]\n",
              s0->due_steps,
              s0->due_steps ? (double)s0->due_total / (double)s0->due_steps : 0.0,
              s0->due_max,
              s0->due_hist[0], s0->due_hist[1], s0->due_hist[2],
              s0->due_hist[3], s0->due_hist[4], s0->due_hist[5]);

      // Top 20 kernel process bodies
      if (s0->proc_used > 0) {
         s0_proc_entry_t *arr = xmalloc_array(s0->proc_used, sizeof(s0_proc_entry_t));
         uint32_t k = 0;
         for (uint32_t i = 0; i < s0->proc_cap; i++) {
            if (s0->proc_tab[i].handle != JIT_HANDLE_INVALID)
               arr[k++] = s0->proc_tab[i];
         }
         qsort(arr, k, sizeof(s0_proc_entry_t), s0_proc_cmp);
         const uint32_t top = k < 20 ? k : 20;
         fprintf(stderr, "SVSIM-RT: procs total=%"PRIu64" distinct=%u top=%u\n",
                 s0->proc_total, k, top);
         for (uint32_t i = 0; i < top; i++) {
            const double pct = s0->proc_total
               ? 100.0 * (double)arr[i].count / (double)s0->proc_total : 0.0;
            fprintf(stderr, "SVSIM-RT: proc[%2u] %12"PRIu64" (%5.1f%%) %s\n",
                    i + 1, arr[i].count, pct,
                    istr(jit_get_name(m->jit, arr[i].handle)));
         }
         free(arr);
      }
      else
         fprintf(stderr, "SVSIM-RT: procs total=0 distinct=0\n");

      // Watches per kernel signal
      hash_t *wmap = hash_new(256);
      A(s0_watch_sig_t) wlist = AINIT;
      uint64_t total_watches = 0, svsim_watches = 0;
      for (rt_watch_t *w = m->watches; w != NULL; w = w->chain_all) {
         if (w->wakeable.zombie)
            continue;
         total_watches++;
         if (w->inline_svsim_input)
            svsim_watches++;
         for (unsigned s = 0; s < w->next_slot; s++) {
            rt_signal_t *sig = w->signals[s];
            if (sig == NULL)
               continue;
            uintptr_t idx1 = (uintptr_t)hash_get(wmap, sig);
            if (idx1 == 0) {
               s0_watch_sig_t ws = { .sig = sig, .nwatches = 1,
                                     .nsvsim = w->inline_svsim_input ? 1u : 0u };
               APUSH(wlist, ws);
               hash_put(wmap, sig, (void *)(uintptr_t)wlist.count);
            }
            else {
               wlist.items[idx1 - 1].nwatches++;
               if (w->inline_svsim_input)
                  wlist.items[idx1 - 1].nsvsim++;
            }
         }
      }
      uint64_t whist[5] = { 0 }; // 1, 2..4, 5..16, 17..64, >64
      uint32_t wmax = 0;
      for (unsigned i = 0; i < wlist.count; i++) {
         const uint32_t nw = wlist.items[i].nwatches;
         if (nw > wmax) wmax = nw;
         if (nw == 1) whist[0]++;
         else if (nw <= 4) whist[1]++;
         else if (nw <= 16) whist[2]++;
         else if (nw <= 64) whist[3]++;
         else whist[4]++;
      }
      fprintf(stderr, "SVSIM-RT: watches total=%"PRIu64"(svsim_in=%"PRIu64") sigs=%u max=%u"
              " hist=[1:%"PRIu64" 2-4:%"PRIu64" 5-16:%"PRIu64
              " 17-64:%"PRIu64" >64:%"PRIu64"]\n",
              total_watches, svsim_watches, wlist.count, wmax,
              whist[0], whist[1], whist[2], whist[3], whist[4]);
      if (wlist.count > 0) {
         qsort(wlist.items, wlist.count, sizeof(s0_watch_sig_t), s0_watch_cmp);
         const unsigned topw = wlist.count < 5 ? wlist.count : 5;
         for (unsigned i = 0; i < topw; i++) {
            rt_signal_t *sig = wlist.items[i].sig;
            fprintf(stderr, "SVSIM-RT: wsig[%u] watches=%u(svsim_in=%u) %s.%s\n",
                    i + 1, wlist.items[i].nwatches, wlist.items[i].nsvsim,
                    sig->parent ? istr(sig->parent->name) : "?",
                    sig->where ? istr(tree_ident(sig->where)) : "?");
         }
      }
      ACLEAR(wlist);
      hash_free(wmap);
   }

   free(s0->due_tab);
   free(s0->proc_tab);
   free(s0->drv_tab);
   free(s0);
}
