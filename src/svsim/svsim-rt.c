//
//  Copyright (C) 2026  Nick Gasson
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
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "tree.h"
#include "rt/island.h"
#include "svsim/svsim-rt.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

// Run-time manager of --sv-engine=fast.
//
// Registration (x_svsim_module, x_svsim_instance) only records the
// descriptors.  At model reset (svsim_finish) the local nets of all
// instances are unified into global nets (a port net collapsed onto its
// actual is the same kernel signal at the same offset), the state arena is
// laid out, the combinational cones are levelized over the global graph
// and numbered in level order, and the edge groups are merged per clock
// net and edge.
//
// Scheduling follows the kernel's delta cycles through three slots (see
// svsim.h, "Delta model"):
//
//   update phase    kernel signal updates; ingress stores and marks
//   SLOT_UPDATE     latency-0 cones (assign, connect) settle
//   processes       kernel processes; blocking ingress
//   SLOT_PROCESS    FF samples of the edges visible in this delta, then
//                   the combinational processes dirty at entry, then the
//                   latency-0 cones they woke
//   NBA region      kernel NBAs (ingress), then SLOT_NBA: FF commits and
//                   the latency-0 cones they woke
//
// Marks made from the start of the kernel processes to the end of
// SLOT_PROCESS wake combinational processes and FF edge groups in the
// next delta cycle; marks made at any other time wake them in the current
// one (the next SLOT_PROCESS).  Latency-0 cones always settle in the slot
// call that woke them, so their outputs are visible to the same readers
// as the kernel's continuous assignments.

#define SVSIM_DEFAULT_PASS_LIMIT 10000

// Run-time-only net flags kept in svsim_net_t.flags beside the static
// ones, and the subset that sends a mark to the slow path
#define SVSIM_NET_QUEUED   (1u << 24)   // In the publish queue
#define SVSIM_NET_EDGES    (1u << 25)   // Has edge groups
#define SVSIM_NET_SLOW     (SVSIM_NET_PUB | SVSIM_NET_GLITCH | SVSIM_NET_EDGES \
                            | SVSIM_NET_FORCED)

typedef enum {
   PHASE_AFTER,   // NBA region and the update phase of the next cycle
   PHASE_PROC,    // From the end of SLOT_UPDATE to the end of SLOT_PROCESS
} svsim_phase_t;

// Two-level bit set over cone ids.  `lo` is a lower bound of the first
// word that may be non-zero: a drain restarts there when a mark lands
// behind the scan position (a cycle in the cone graph).
typedef struct {
   uint64_t *w;
   uint64_t *s;
   uint32_t  nw;
   uint32_t  lo;
} svsim_bits_t;

// Hot part of a global net: the fan-out of combinational cones in
// fan[lo..hi), cone ids with SVSIM_FAN_PROC set for processes
typedef struct {
   uint32_t flags;
   uint32_t fan_lo;
   uint32_t fan_hi;
   uint32_t pad;
} svsim_hot_t;

#define SVSIM_FAN_PROC  (UINT32_C(1) << 31)

typedef struct {
   uint32_t      a_off;     // Word offset in plane A
   uint32_t      width;
   uint32_t      nelems;
   uint32_t      nwords;
   uint32_t      eg_lo;     // Edge groups clocked by this net
   uint32_t      eg_hi;
   uint8_t       last_clk;  // Bit 0 at the last edge test (b << 1 | a)
   uint8_t       written;   // Some cone writes it
   uint16_t      pad;
   uint32_t      inst;      // An instance that declares the net
   uint32_t      local;     // Its local index there
   rt_signal_t  *sig;       // Kernel signal, or NULL
   int32_t       sig_off;   // Offset of the net in the signal
   rt_watch_t   *watch;     // Ingress watch
} svsim_net_t;

typedef struct {
   svsim_chunk_fn_t  fn;
   void             *aux;
   svsim_inst_ctx_t *ctx;
   uint32_t          local;
   uint8_t           kind;
   uint8_t           flags;
   uint16_t          pad;
} svsim_disp_t;

typedef struct {
   uint32_t net;
   uint32_t edge;
   uint32_t mem_lo;     // FF cone ids in ffmem[mem_lo..mem_hi)
   uint32_t mem_hi;
   uint32_t serial;     // Delta serial it is queued for, or 0
} svsim_egroup_t;

typedef struct {
   uint32_t serial;     // Delta serial of the last sample
   uint8_t  in_commit;
} svsim_ffstate_t;

struct _rt_svsim_module {
   svsim_desc_t      desc;
   const void       *blob;
   svsim_chunk_fn_t *chunk_fn;
   void            **chunk_aux;
};

typedef struct {
   rt_svsim_module_t *mod;
   svsim_inst_ctx_t  *ctx;
   sig_shared_t     **sigs;
   int32_t           *sig_offsets;
   uint32_t          *net_ids;
   uint32_t           block_off;   // First word of the instance block
} svsim_inst_t;

typedef A(rt_svsim_module_t *) module_list_t;
typedef A(svsim_inst_t) inst_list_t;
typedef A(uint32_t) u32_list_t;

struct _rt_svsim_mgr {
   rt_model_t               *model;
   const svsim_kernel_ops_t *ops;
   void                     *ops_arg;

   module_list_t   modules;
   inst_list_t     insts;
   hash_t         *mod_map;      // Descriptor blob -> module
   bool            finished;
   bool            error;
   bool            in_reset;
   bool            t0_pending;   // Latency-0 start-up at 0+0 not done
   svsim_phase_t   phase;

   // State
   uint64_t       *arena;        // Plane A then plane B
   uint32_t        arena_words;  // Words per plane
   uint64_t       *shadow;
   uint32_t        shadow_words;

   // Nets
   uint32_t        nnets;
   svsim_hot_t    *hot;
   svsim_net_t    *nets;
   uint32_t       *fan;
   hash_t         *sig_map;      // rt_signal_t * -> first net + 1
   uint32_t       *sig_next;     // Next net on the same signal + 1

   // Cones in level order: combinational cones first, then FF cones
   uint32_t        ncones;
   uint32_t        ncomb;
   svsim_disp_t   *disp;
   uint32_t       *cone_stmt;
   uint32_t       *cone_inst;
   svsim_ffstate_t *ff;          // Indexed by cone id - ncomb

   // Edge groups
   uint32_t        ngroups;
   svsim_egroup_t *groups;
   uint32_t       *ffmem;
   uint32_t       *net_groups;   // Group ids by clock net (eg_lo..eg_hi)

   // Scheduling
   svsim_bits_t    l0;
   svsim_bits_t    comb_a;
   svsim_bits_t    comb_b;
   svsim_bits_t   *comb_cur;     // Processes of the current delta
   svsim_bits_t   *comb_next;    // Processes of the next delta
   svsim_bits_t   *comb_tgt;     // Where marks go in this phase
   svsim_bits_t   *fan_tgt[2];   // l0, comb_tgt: indexed by SVSIM_FAN_PROC
   u32_list_t      trig_a;
   u32_list_t      trig_b;
   u32_list_t     *trig_cur;
   u32_list_t     *trig_next;
   uint32_t        serial;       // Delta serial of trig_cur
   u32_list_t      commits;
   u32_list_t      pubq;
   uint32_t        pass_limit;

   // Statistics
   uint64_t        n_visits;
   uint64_t        n_marks;
};

static void svsim_kernel_publish(void *arg, rt_svsim_mgr_t *mgr,
                                 uint32_t net);
static void svsim_kernel_request_delta(void *arg);
static bool svsim_kernel_limit(void *arg, rt_svsim_mgr_t *mgr,
                               unsigned passes);

static const svsim_kernel_ops_t svsim_kernel_ops = {
   .publish         = svsim_kernel_publish,
   .request_delta   = svsim_kernel_request_delta,
   .iteration_limit = svsim_kernel_limit,
};

////////////////////////////////////////////////////////////////////////////////
// Bit sets

static void bits_init(svsim_bits_t *b, uint32_t nbits)
{
   b->nw = (nbits + 63) / 64;
   const uint32_t ns = (b->nw + 63) / 64;
   b->w  = xcalloc_array(MAX(b->nw, 1), sizeof(uint64_t));
   b->s  = xcalloc_array(MAX(ns, 1), sizeof(uint64_t));
   b->lo = b->nw;
}

static void bits_free(svsim_bits_t *b)
{
   free(b->w);
   free(b->s);
   b->w = b->s = NULL;
}

static inline void bits_set(svsim_bits_t *b, uint32_t i)
{
   const uint32_t w = i >> 6;
   b->w[w] |= UINT64_C(1) << (i & 63);
   b->s[w >> 6] |= UINT64_C(1) << (w & 63);
   if (w < b->lo)
      b->lo = w;
}

static inline bool bits_test(const svsim_bits_t *b, uint32_t i)
{
   return !!(b->w[i >> 6] & (UINT64_C(1) << (i & 63)));
}

static inline void bits_clear(svsim_bits_t *b, uint32_t i)
{
   const uint32_t w = i >> 6;
   b->w[w] &= ~(UINT64_C(1) << (i & 63));
   if (b->w[w] == 0)
      b->s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
}

// First non-zero word at or after b->lo, or b->nw; moves lo up to it
static inline uint32_t bits_first_word(svsim_bits_t *b)
{
   uint32_t sw = b->lo >> 6;
   const uint32_t ns = (b->nw + 63) / 64;
   if (sw >= ns)
      return (b->lo = b->nw);
   uint64_t s = b->s[sw] & (~UINT64_C(0) << (b->lo & 63));
   while (s == 0) {
      if (++sw >= ns)
         return (b->lo = b->nw);
      s = b->s[sw];
   }
   return (b->lo = sw * 64 + __builtin_ctzll(s));
}

static inline bool bits_empty(svsim_bits_t *b)
{
   return bits_first_word(b) >= b->nw;
}

static inline uint64_t bits_take_word(svsim_bits_t *b, uint32_t w)
{
   const uint64_t bits = b->w[w];
   b->w[w] = 0;
   b->s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
   return bits;
}

static inline void bits_put_word(svsim_bits_t *b, uint32_t w, uint64_t bits)
{
   if (bits == 0)
      return;
   b->w[w] |= bits;
   b->s[w >> 6] |= UINT64_C(1) << (w & 63);
   if (w < b->lo)
      b->lo = w;
}

////////////////////////////////////////////////////////////////////////////////
// Values

static inline uint64_t *net_a(rt_svsim_mgr_t *mgr, uint32_t g)
{
   return mgr->arena + mgr->nets[g].a_off;
}

static inline uint64_t *net_b(rt_svsim_mgr_t *mgr, uint32_t g)
{
   return mgr->arena + mgr->arena_words + mgr->nets[g].a_off;
}

static inline uint64_t top_mask(uint32_t width)
{
   const uint32_t r = width & 63;
   return r == 0 ? ~UINT64_C(0) : (UINT64_C(1) << r) - 1;
}


static inline uint8_t net_bit0(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const uint64_t a = net_a(mgr, g)[0] & 1;
   const uint64_t b = net_b(mgr, g)[0] & 1;
   return (uint8_t)((b << 1) | a);
}

// IEEE 1800-2017 table 9-2: 0->1, 0->x/z and x/z->1 are positive edges,
// mirrored for negative edges (values as b << 1 | a: 0, 1, z = 2, x = 3)
static inline bool svsim_is_posedge(uint8_t old_v, uint8_t new_v)
{
   return (old_v == 0 && new_v != 0) || (old_v >= 2 && new_v == 1);
}

static inline bool svsim_is_negedge(uint8_t old_v, uint8_t new_v)
{
   return (old_v == 1 && new_v != 1) || (old_v >= 2 && new_v == 0);
}

////////////////////////////////////////////////////////////////////////////////
// Marks

static void svsim_trigger(rt_svsim_mgr_t *mgr, uint32_t group)
{
   svsim_egroup_t *eg = &(mgr->groups[group]);
   const uint32_t target = mgr->serial + (mgr->phase == PHASE_PROC);
   if (eg->serial == target)
      return;
   eg->serial = target;
   if (mgr->phase == PHASE_PROC)
      APUSH(*mgr->trig_next, group);
   else
      APUSH(*mgr->trig_cur, group);
}

static void svsim_edge_test(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_net_t *n = &(mgr->nets[g]);
   const uint8_t old_v = n->last_clk;
   const uint8_t new_v = net_bit0(mgr, g);
   n->last_clk = new_v;

   if (mgr->in_reset)
      return;   // Edges are armed after the reset passes

   // A whole-net change of a wider net is an event for SVSIM_EDGE_ANY
   // even when bit 0 is unchanged
   const bool pos = svsim_is_posedge(old_v, new_v);
   const bool neg = svsim_is_negedge(old_v, new_v);

   for (uint32_t i = n->eg_lo; i < n->eg_hi; i++) {
      const uint32_t group = mgr->net_groups[i];
      switch (mgr->groups[group].edge) {
      case SVSIM_EDGE_POS:
         if (pos)
            svsim_trigger(mgr, group);
         break;
      case SVSIM_EDGE_NEG:
         if (neg)
            svsim_trigger(mgr, group);
         break;
      default:
         svsim_trigger(mgr, group);
         break;
      }
   }
}

static void svsim_publish_now(rt_svsim_mgr_t *mgr, uint32_t g)
{
   (*mgr->ops->publish)(mgr->ops_arg, mgr, g);
}

__attribute__((noinline))
static void svsim_mark_slow(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_hot_t *h = &(mgr->hot[g]);

   if (h->flags & SVSIM_NET_EDGES)
      svsim_edge_test(mgr, g);

   if (h->flags & SVSIM_NET_GLITCH)
      svsim_publish_now(mgr, g);   // Every store is an event
   else if ((h->flags & (SVSIM_NET_PUB | SVSIM_NET_QUEUED)) == SVSIM_NET_PUB) {
      h->flags |= SVSIM_NET_QUEUED;
      APUSH(mgr->pubq, g);
   }
}

static inline void svsim_mark(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hot_t *h = &(mgr->hot[g]);
   const uint32_t *fan = mgr->fan;
   for (uint32_t i = h->fan_lo; i < h->fan_hi; i++) {
      const uint32_t e = fan[i];
      bits_set(mgr->fan_tgt[e >> 31], e & ~SVSIM_FAN_PROC);
   }
   if (unlikely(h->flags & SVSIM_NET_SLOW))
      svsim_mark_slow(mgr, g);
}

static inline void svsim_set_comb_tgt(rt_svsim_mgr_t *mgr, svsim_bits_t *t)
{
   mgr->comb_tgt = t;
   mgr->fan_tgt[1] = t;
}

void x_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local)
{
   svsim_mark(ctx->mgr, ctx->net_ids[local]);
}

void rt_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local)
{
   svsim_mark(ctx->mgr, ctx->net_ids[local]);
}

static void svsim_flush_publish(rt_svsim_mgr_t *mgr)
{
   // Published nets are deposited once per slot with their final value
   for (unsigned i = 0; i < mgr->pubq.count; i++) {
      const uint32_t g = mgr->pubq.items[i];
      mgr->hot[g].flags &= ~SVSIM_NET_QUEUED;
      svsim_publish_now(mgr, g);
   }
   mgr->pubq.count = 0;
}

////////////////////////////////////////////////////////////////////////////////
// Cone dispatch

static inline bool svsim_call(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t mode)
{
   const svsim_disp_t *e = &(mgr->disp[id]);
   mgr->n_visits++;
   int32_t rc = (*e->fn)(e->aux, e->ctx, e->local, mode);
   if (likely(rc == SVSIM_OK))
      return true;
   else if (rc > 0) {
      // Deopt: nothing was stored, run the exact variant
      const uint32_t exact = (mode == SVSIM_MODE_SAMPLE_FAST)
         ? SVSIM_MODE_SAMPLE : SVSIM_MODE_EXACT;
      if (mode != exact) {
         rc = (*e->fn)(e->aux, e->ctx, e->local, exact);
         if (rc == SVSIM_OK)
            return true;
      }
      if (rc > 0)
         fatal_trace("svsim cone %u returned deopt code %d from its exact "
                     "variant", id, rc);
   }
   mgr->error = true;
   return false;
}

static bool svsim_count_pass(rt_svsim_mgr_t *mgr, unsigned *passes)
{
   if (!(*mgr->ops->iteration_limit)(mgr->ops_arg, mgr, ++(*passes)))
      return false;
   mgr->error = true;
   return true;
}

// Drains the latency-0 cones in level order until none is dirty.  Every
// mark at or behind the scan position (a cycle in the global graph) is one
// more pass, which the kernel counts like an update-phase iteration
static bool svsim_settle_l0(rt_svsim_mgr_t *mgr)
{
   svsim_bits_t *b = &(mgr->l0);
   unsigned passes = 0;

   for (;;) {
      const uint32_t w = bits_first_word(b);
      if (w >= b->nw)
         return true;

      // The word is scanned in place: a mark ahead in it is picked up
      // by the next find-first-set, in level order
      uint64_t *wp = &(b->w[w]);
      uint64_t bits = *wp;
      unsigned bit = __builtin_ctzll(bits);
      b->lo = w + 1;   // Lowered only by a mark at or behind word w
      for (;;) {
         *wp = bits & ~(UINT64_C(1) << bit);

         if (!svsim_call(mgr, w * 64 + bit, SVSIM_MODE_EXACT))
            return false;

         bits = *wp;
         if (unlikely(b->lo <= w)) {
            if (b->lo < w) {
               // Woke a cone in an earlier word: start again there
               if (svsim_count_pass(mgr, &passes))
                  return false;
               break;
            }
            b->lo = w + 1;
            if ((bits & ((UINT64_C(2) << bit) - 1))
                && svsim_count_pass(mgr, &passes))
               return false;   // Woke a cone at or before this one
         }
         if (bits == 0) {
            b->s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
            break;
         }
         bit = __builtin_ctzll(bits);
      }
   }
}

// Runs the processes dirty at entry in level order.  Their marks go to
// mgr->comb_next (the next delta cycle); a process does not wake itself,
// as a kernel process is not waiting while it runs.
static bool svsim_run_comb(rt_svsim_mgr_t *mgr, uint32_t mode,
                           bool reset_only)
{
   svsim_bits_t *b = mgr->comb_cur, *next = mgr->comb_next;
   assert(mgr->comb_tgt == next);

   for (;;) {
      const uint32_t w = bits_first_word(b);
      if (w >= b->nw)
         return true;

      uint64_t bits = bits_take_word(b, w);
      while (bits != 0) {
         const unsigned bit = __builtin_ctzll(bits);
         bits &= bits - 1;
         const uint32_t id = w * 64 + bit;
         if (reset_only && !(mgr->disp[id].flags & SVSIM_CF_RESET_RUN))
            continue;
         const bool was_next = bits_test(next, id);
         if (!svsim_call(mgr, id, mode))
            return false;
         if (!was_next && unlikely(bits_test(next, id)))
            bits_clear(next, id);
      }
   }
}

static bool svsim_sample_ffs(rt_svsim_mgr_t *mgr)
{
   u32_list_t *trig = mgr->trig_cur;
   for (unsigned i = 0; i < trig->count; i++) {
      const svsim_egroup_t *eg = &(mgr->groups[trig->items[i]]);
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         const uint32_t id = mgr->ffmem[j];
         svsim_ffstate_t *fs = &(mgr->ff[id - mgr->ncomb]);
         if (fs->serial == mgr->serial)
            continue;   // Already sampled in this delta (other edge)
         fs->serial = mgr->serial;
         if (!svsim_call(mgr, id, SVSIM_MODE_SAMPLE))
            return false;
         if (!fs->in_commit) {
            fs->in_commit = 1;
            APUSH(mgr->commits, id);
         }
      }
   }
   trig->count = 0;
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Kernel slots

bool rt_svsim_eval(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot)
{
   (void)m;

   if (mgr == NULL || !mgr->finished)
      return true;
   else if (mgr->error)
      return false;

   switch (slot) {
   case SVSIM_SLOT_UPDATE:
      // Continuous assignments of inputs changed in the update phase are
      // visible to the processes of this delta cycle.  At 0+0 they run
      // after the processes have started waiting (SLOT_PROCESS), so their
      // first value is an event at 0+1 as for kernel assignments.
      if (!mgr->t0_pending && !svsim_settle_l0(mgr))
         return false;
      svsim_flush_publish(mgr);
      mgr->phase = PHASE_PROC;
      svsim_set_comb_tgt(mgr, mgr->comb_next);
      return true;

   case SVSIM_SLOT_PROCESS:
      {
         assert(mgr->phase == PHASE_PROC);
         mgr->t0_pending = false;

         if (mgr->trig_cur->count > 0 && !svsim_sample_ffs(mgr))
            return false;

         if (!svsim_run_comb(mgr, SVSIM_MODE_EXACT, false))
            return false;

         if (!svsim_settle_l0(mgr))
            return false;

         svsim_flush_publish(mgr);

         // The next delta cycle begins: what was "next" is now current
         svsim_bits_t *tb = mgr->comb_cur;
         mgr->comb_cur = mgr->comb_next;
         mgr->comb_next = tb;
         u32_list_t *tl = mgr->trig_cur;
         mgr->trig_cur = mgr->trig_next;
         mgr->trig_next = tl;
         mgr->serial++;

         mgr->phase = PHASE_AFTER;
         svsim_set_comb_tgt(mgr, mgr->comb_cur);
         return true;
      }

   case SVSIM_SLOT_NBA:
      rt_svsim_commit(m, mgr);
      return !mgr->error;
   }

   return true;
}

bool rt_svsim_has_dirty(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->finished)
      return false;
   return mgr->trig_cur->count > 0 || !bits_empty(mgr->comb_cur)
      || !bits_empty(&(mgr->l0));
}

bool rt_svsim_has_commits(rt_svsim_mgr_t *mgr)
{
   return mgr != NULL && mgr->commits.count > 0;
}

void rt_svsim_commit(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   (void)m;

   if (mgr == NULL || mgr->error)
      return;

   assert(mgr->phase == PHASE_AFTER);

   // Commits run in the NBA region, after which the marked processes and
   // edge groups run in the next delta cycle
   for (unsigned i = 0; i < mgr->commits.count; i++) {
      const uint32_t id = mgr->commits.items[i];
      mgr->ff[id - mgr->ncomb].in_commit = 0;
      if (!svsim_call(mgr, id, SVSIM_MODE_COMMIT))
         return;
   }
   mgr->commits.count = 0;

   if (!svsim_settle_l0(mgr))
      return;

   svsim_flush_publish(mgr);
}

////////////////////////////////////////////////////////////////////////////////
// Ingress

static bool svsim_store_words(uint64_t *dst_a, uint64_t *dst_b,
                              const uint64_t *src_a, const uint64_t *src_b,
                              uint32_t nwords, uint32_t width, bool two_state)
{
   const uint64_t tm = top_mask(width);
   bool changed = false;
   for (uint32_t i = 0; i < nwords; i++) {
      const uint64_t msk = (i == nwords - 1) ? tm : ~UINT64_C(0);
      uint64_t a = src_a[i] & msk;
      uint64_t b = src_b != NULL ? (src_b[i] & msk) : 0;
      if (two_state) {
         a &= ~b;   // Unknown bits read as 0
         b = 0;
      }
      if (dst_a[i] != a || dst_b[i] != b) {
         dst_a[i] = a;
         dst_b[i] = b;
         changed = true;
      }
   }
   return changed;
}

static void svsim_after_ingress(rt_svsim_mgr_t *mgr, bool blocking)
{
   // A change in the update phase is handled by the slots of this delta
   // cycle and one by a process by SLOT_PROCESS; a change in the NBA
   // region (or later) needs a delta cycle of its own
   if (blocking && mgr->phase == PHASE_AFTER && rt_svsim_has_dirty(mgr))
      (*mgr->ops->request_delta)(mgr->ops_arg);
}

void rt_svsim_ingress(rt_svsim_mgr_t *mgr, uint32_t g, const uint64_t *a,
                      const uint64_t *b, bool blocking)
{
   assert(g < mgr->nnets);
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t words = n->nwords * n->nelems;
   const bool two_state = !!(mgr->hot[g].flags & SVSIM_NET_TWO_STATE);
   if (n->nelems == 1) {
      if (!svsim_store_words(net_a(mgr, g), net_b(mgr, g), a, b, words,
                             n->width, two_state))
         return;
   }
   else {
      bool changed = false;
      for (uint32_t e = 0; e < n->nelems; e++) {
         const uint32_t o = e * n->nwords;
         changed |= svsim_store_words(net_a(mgr, g) + o, net_b(mgr, g) + o,
                                      a + o, b != NULL ? b + o : NULL,
                                      n->nwords, n->width, two_state);
      }
      if (!changed)
         return;
   }

   svsim_mark(mgr, g);
   svsim_after_ingress(mgr, blocking);
}

// Reads the kernel signal of a net into a/b (nwords * nelems each)
static void svsim_read_signal(rt_svsim_mgr_t *mgr, uint32_t g,
                              uint64_t *a, uint64_t *b)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const rt_signal_t *sig = n->sig;
   const uint32_t words = n->nwords * n->nelems;
   memset(a, 0, words * sizeof(uint64_t));
   memset(b, 0, words * sizeof(uint64_t));

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63) / 64;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = is4 ? src_a + sig_nw : NULL;

      if (n->sig_off == 0 && n->nelems == 1 && n->width == sig_w) {
         memcpy(a, src_a, n->nwords * sizeof(uint64_t));
         if (src_b != NULL)
            memcpy(b, src_b, n->nwords * sizeof(uint64_t));
         return;
      }

      // Bits [sig_off, sig_off + width * nelems) counted from the MSB
      for (uint32_t e = 0; e < n->nelems; e++) {
         for (uint32_t i = 0; i < n->width; i++) {
            const uint32_t msb_bit = n->sig_off + e * n->width + i;
            const uint32_t sbit = sig_w - 1 - msb_bit;
            const uint32_t dbit = n->width - 1 - i;
            const uint32_t dw = e * n->nwords + dbit / 64;
            a[dw] |= ((src_a[sbit / 64] >> (sbit & 63)) & 1) << (dbit & 63);
            if (src_b != NULL)
               b[dw] |= ((src_b[sbit / 64] >> (sbit & 63)) & 1)
                  << (dbit & 63);
         }
      }
      return;
   }

   // One byte per bit, MSB first: SystemVerilog logic (b << 1 | a) or
   // std_logic
   static const uint8_t std_map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   const bool is_std = !!(sig->shared.flags & SIG_F_STD_LOGIC);
   const uint8_t *src = sig->shared.data + n->sig_off;
   for (uint32_t e = 0; e < n->nelems; e++) {
      for (uint32_t i = 0; i < n->width; i++) {
         uint8_t v = *src++;
         v = is_std ? (v < 9 ? std_map[v] : 3) : (v & 3);
         const uint32_t dbit = n->width - 1 - i;
         const uint32_t dw = e * n->nwords + dbit / 64;
         a[dw] |= (uint64_t)(v & 1) << (dbit & 63);
         b[dw] |= (uint64_t)(v >> 1) << (dbit & 63);
      }
   }
}

static void svsim_ingest_signal(rt_svsim_mgr_t *mgr, uint32_t g,
                                bool blocking)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t words = n->nwords * n->nelems;
   uint64_t buf[8], *a = buf, *b = buf + 4, *heap = NULL;
   if (words > 4) {
      heap = xmalloc_array(words * 2, sizeof(uint64_t));
      a = heap;
      b = heap + words;
   }
   svsim_read_signal(mgr, g, a, b);
   rt_svsim_ingress(mgr, g, a, b, blocking);
   free(heap);
}

void rt_svsim_input_watch(rt_model_t *m, rt_watch_t *w)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   const uint32_t g = (uint32_t)(uintptr_t)w->user_data;
   svsim_ingest_signal(mgr, g, model_blocking_update(m));
}

static void svsim_input_watch_cb(uint64_t now, rt_signal_t *signal,
                                 rt_watch_t *watch, void *user)
{
   // Only reached if the watch is not run inline
   (void)now;
   (void)signal;
   (void)user;
   rt_svsim_input_watch(get_model(), watch);
}

////////////////////////////////////////////////////////////////////////////////
// Egress to the kernel

static void svsim_kernel_publish(void *arg, rt_svsim_mgr_t *mgr, uint32_t g)
{
   rt_model_t *m = arg;
   const svsim_net_t *n = &(mgr->nets[g]);
   rt_signal_t *sig = n->sig;
   if (sig == NULL)
      return;

   const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   const bool two_state = !!(mgr->hot[g].flags & SVSIM_NET_TWO_STATE);

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t flags = two_state ? PACK_SRC_VEC2 : 0;
      for (uint32_t e = 0; e < n->nelems; e++) {
         const uint64_t *ea = a + e * n->nwords, *eb = b + e * n->nwords;
         const uint32_t msb_off = n->sig_off + e * n->width;
         if (n->nwords == 1)
            rt_island_deposit_packed(m, sig, msb_off, n->width, ea[0],
                                     eb[0], flags | PACK_SRC_SCALAR);
         else
            rt_island_deposit_packed(m, sig, msb_off, n->width,
                                     (uint64_t)(uintptr_t)ea,
                                     (uint64_t)(uintptr_t)eb, flags);
      }
      return;
   }

   static const uint8_t to_std[4] = { 2, 3, 4, 1 };
   const bool is_std = !!(sig->shared.flags & SIG_F_STD_LOGIC);
   const uint32_t total = n->width * n->nelems;
   uint8_t buf[256], *bytes = total <= sizeof(buf) ? buf : xmalloc(total);
   uint8_t *p = bytes;
   for (uint32_t e = 0; e < n->nelems; e++) {
      for (uint32_t i = 0; i < n->width; i++) {
         const uint32_t bit = n->width - 1 - i;
         const uint32_t w = e * n->nwords + bit / 64;
         const uint8_t v = ((a[w] >> (bit & 63)) & 1)
            | (((b[w] >> (bit & 63)) & 1) << 1);
         *p++ = is_std ? to_std[v] : v;
      }
   }
   if (memcmp(sig->shared.data + n->sig_off, bytes, total) != 0)
      deposit_signal(m, sig, bytes, n->sig_off, total);
   if (bytes != buf)
      free(bytes);
}

static void svsim_kernel_request_delta(void *arg)
{
   rt_island_request_delta(arg);
}

static bool svsim_kernel_limit(void *arg, rt_svsim_mgr_t *mgr,
                               unsigned passes)
{
   (void)mgr;
   return model_svsim_iteration_limit(arg, passes);
}

void rt_svsim_limit_hints(rt_svsim_mgr_t *mgr, diag_t *d)
{
   // Called by the kernel when the delta cycle limit is reached: the
   // cones still waiting to run are the ones in the loop
   if (mgr == NULL || !mgr->finished)
      return;

   unsigned nhints = 0;
   svsim_bits_t *sets[] = { &(mgr->l0), mgr->comb_cur, mgr->comb_next };
   for (unsigned s = 0; s < ARRAY_LEN(sets); s++) {
      for (uint32_t w = 0; w < sets[s]->nw && nhints < 8; w++) {
         for (uint64_t bits = sets[s]->w[w]; bits && nhints < 8;
              bits &= bits - 1) {
            const uint32_t id = w * 64 + __builtin_ctzll(bits);
            const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
            const svsim_desc_t *desc = &(inst->mod->desc);
            diag_hint(d, NULL, "%s %u of %s is active",
                      svsim_cone_kind_str(mgr->disp[id].kind),
                      mgr->cone_stmt[id],
                      svsim_desc_str(desc, desc->hdr->name));
            nhints++;
         }
      }
   }
}

////////////////////////////////////////////////////////////////////////////////
// Registration

rt_svsim_mgr_t *rt_svsim_mgr_new(rt_model_t *m, const svsim_kernel_ops_t *ops,
                                 void *ops_arg)
{
   rt_svsim_mgr_t *mgr = xcalloc(sizeof(rt_svsim_mgr_t));
   mgr->model   = m;
   mgr->ops     = ops != NULL ? ops : &svsim_kernel_ops;
   mgr->ops_arg = ops != NULL ? ops_arg : m;
   mgr->mod_map = hash_new(16);
   mgr->phase   = PHASE_AFTER;
   mgr->serial  = 1;
   mgr->pass_limit = SVSIM_DEFAULT_PASS_LIMIT;
   return mgr;
}

void rt_svsim_mgr_free(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   for (unsigned i = 0; i < mgr->modules.count; i++) {
      rt_svsim_module_t *mod = mgr->modules.items[i];
      free(mod->chunk_fn);
      free(mod->chunk_aux);
      free(mod);
   }
   ACLEAR(mgr->modules);

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      free(inst->sigs);
      free(inst->sig_offsets);
      free(inst->net_ids);
   }
   ACLEAR(mgr->insts);

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      if (mgr->nets[g].watch != NULL && mgr->model != NULL)
         watch_free(mgr->model, mgr->nets[g].watch);
   }

   hash_free(mgr->mod_map);
   if (mgr->sig_map != NULL)
      hash_free(mgr->sig_map);
   free(mgr->arena);
   free(mgr->shadow);
   free(mgr->hot);
   free(mgr->nets);
   free(mgr->fan);
   free(mgr->sig_next);
   free(mgr->disp);
   free(mgr->cone_stmt);
   free(mgr->cone_inst);
   free(mgr->ff);
   free(mgr->groups);
   free(mgr->ffmem);
   free(mgr->net_groups);
   bits_free(&(mgr->l0));
   bits_free(&(mgr->comb_a));
   bits_free(&(mgr->comb_b));
   ACLEAR(mgr->trig_a);
   ACLEAR(mgr->trig_b);
   ACLEAR(mgr->commits);
   ACLEAR(mgr->pubq);
   free(mgr);
}

rt_svsim_module_t *rt_svsim_add_module(rt_svsim_mgr_t *mgr, const void *blob,
                                       size_t size)
{
   rt_svsim_module_t *mod = hash_get(mgr->mod_map, blob);
   if (mod != NULL)
      return mod;

   if (mgr->finished)
      fatal_trace("svsim module registered after model reset");

   mod = xcalloc(sizeof(rt_svsim_module_t));
   const char *why;
   if (!svsim_desc_parse(blob, size, &(mod->desc), &why))
      fatal_trace("invalid svsim module descriptor: %s", why);

   mod->blob = blob;
   const uint32_t nchunks = MAX(mod->desc.hdr->nchunks, 1);
   mod->chunk_fn  = xcalloc_array(nchunks, sizeof(svsim_chunk_fn_t));
   mod->chunk_aux = xcalloc_array(nchunks, sizeof(void *));

   hash_put(mgr->mod_map, blob, mod);
   APUSH(mgr->modules, mod);
   return mod;
}

void rt_svsim_module_set_chunk(rt_svsim_module_t *mod, uint32_t chunk,
                               svsim_chunk_fn_t fn, void *aux)
{
   assert(chunk < MAX(mod->desc.hdr->nchunks, 1));
   mod->chunk_fn[chunk]  = fn;
   mod->chunk_aux[chunk] = aux;
}

const svsim_desc_t *rt_svsim_module_desc(rt_svsim_module_t *mod)
{
   return &(mod->desc);
}

void rt_svsim_add_instance(rt_svsim_mgr_t *mgr, rt_svsim_module_t *mod,
                           svsim_inst_ctx_t *ctx, sig_shared_t **sigs,
                           const int32_t *sig_offsets, uint64_t **port_slots)
{
   if (mgr->finished)
      fatal_trace("svsim instance registered after model reset");

   const uint32_t nnets = mod->desc.hdr->nnets;

   svsim_inst_t inst = {
      .mod     = mod,
      .ctx     = ctx,
      .net_ids = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t)),
   };

   if (sigs != NULL) {
      inst.sigs = xmalloc_array(MAX(nnets, 1), sizeof(sig_shared_t *));
      memcpy(inst.sigs, sigs, nnets * sizeof(sig_shared_t *));
   }
   if (sig_offsets != NULL) {
      inst.sig_offsets = xmalloc_array(MAX(nnets, 1), sizeof(int32_t));
      memcpy(inst.sig_offsets, sig_offsets, nnets * sizeof(int32_t));
   }

   memset(ctx, 0, sizeof(svsim_inst_ctx_t));
   ctx->slots   = port_slots;
   ctx->mgr     = mgr;
   ctx->net_ids = inst.net_ids;

   APUSH(mgr->insts, inst);
}

static rt_svsim_mgr_t *svsim_model_mgr(void)
{
   rt_model_t *m = get_model();
   rt_svsim_mgr_t **ref = rt_svsim_model_ref(m);
   if (*ref == NULL)
      *ref = rt_svsim_mgr_new(m, NULL, NULL);
   return *ref;
}

void *x_svsim_module(const void *desc, size_t size)
{
   return rt_svsim_add_module(svsim_model_mgr(), desc, size);
}

void x_svsim_instance(void *module, svsim_inst_ctx_t *ctx,
                      sig_shared_t **sigs, const int32_t *sig_offsets,
                      uint64_t **port_slots)
{
   rt_svsim_add_instance(svsim_model_mgr(), module, ctx, sigs, sig_offsets,
                         port_slots);
}

void x_svsim_finish(void)
{
   // Nothing to do: the manager is built at model reset, once every
   // instance init unit has run
}

////////////////////////////////////////////////////////////////////////////////
// Building the global graph

typedef struct {
   rt_signal_t *sig;
   int32_t      off;
   uint32_t     net;
   uint32_t     next;   // Chain of nets on the same signal, + 1
} svsim_sigkey_t;

static uint32_t svsim_unify_nets(rt_svsim_mgr_t *mgr)
{
   // Local nets with the same kernel signal and offset are one global net.
   // At most one of them may own storage in its instance block; the others
   // are port nets that reach it through a port slot.
   A(svsim_sigkey_t) keys = AINIT;
   mgr->sig_map = hash_new(256);

   uint32_t nglobal = 0;
   A(uint32_t) owner = AINIT;     // Owning instance + 1 per global net
   A(uint32_t) owner_local = AINIT;
   A(int32_t) gsig_off = AINIT;
   A(rt_signal_t *) gsig = AINIT;

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         rt_signal_t *sig = NULL;
         if (inst->sigs != NULL && inst->sigs[k] != NULL)
            sig = container_of(inst->sigs[k], rt_signal_t, shared);
         const int32_t off = inst->sig_offsets ? inst->sig_offsets[k] : 0;

         uint32_t g = UINT32_MAX;
         if (sig != NULL) {
            for (uintptr_t e = (uintptr_t)hash_get(mgr->sig_map, sig);
                 e != 0; e = keys.items[e - 1].next) {
               const svsim_sigkey_t *key = &(keys.items[e - 1]);
               if (key->off == off) {
                  g = key->net;
                  break;
               }
            }
         }

         const bool is_port = !!(nd->flags & SVSIM_NET_PORT);

         if (g == UINT32_MAX) {
            g = nglobal++;
            APUSH(owner, is_port ? 0 : i + 1);
            APUSH(owner_local, k);
            APUSH(gsig, sig);
            APUSH(gsig_off, off);
            if (sig != NULL) {
               svsim_sigkey_t key = {
                  .sig  = sig,
                  .off  = off,
                  .net  = g,
                  .next = (uintptr_t)hash_get(mgr->sig_map, sig),
               };
               APUSH(keys, key);
               hash_put(mgr->sig_map, sig, (void *)(uintptr_t)keys.count);
            }
         }
         else if (!is_port) {
            // Only one of the nets on a signal may own storage
            if (owner.items[g] != 0) {
               const svsim_inst_t *oi = &(mgr->insts.items[owner.items[g] - 1]);
               const svsim_desc_t *od = &(oi->mod->desc);
               fatal_trace("svsim nets %s of %s and %s of %s share storage "
                           "but neither is a port net",
                           svsim_desc_str(od,
                                          od->nets[owner_local.items[g]].name),
                           svsim_desc_str(od, od->hdr->name),
                           svsim_desc_str(d, nd->name),
                           svsim_desc_str(d, d->hdr->name));
            }
            owner.items[g] = i + 1;
            owner_local.items[g] = k;
         }
         inst->net_ids[k] = g;
      }
   }

   mgr->nnets = nglobal;
   mgr->nets  = xcalloc_array(MAX(nglobal, 1), sizeof(svsim_net_t));
   mgr->hot   = xcalloc_array(MAX(nglobal, 1), sizeof(svsim_hot_t));

   // Instance blocks first, then storage for global nets that only port
   // nets refer to (an svsim port whose actual is a kernel net)
   uint32_t words = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      inst->block_off = words;
      words += inst->mod->desc.hdr->block_words;
   }

   for (uint32_t g = 0; g < nglobal; g++) {
      svsim_net_t *n = &(mgr->nets[g]);
      n->sig     = gsig.items[g];
      n->sig_off = gsig_off.items[g];
      n->inst    = UINT32_MAX;
   }

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         const uint32_t g = inst->net_ids[k];
         svsim_net_t *n = &(mgr->nets[g]);
         if (n->inst == UINT32_MAX) {
            n->inst   = i;
            n->local  = k;
            n->width  = nd->width;
            n->nelems = nd->nelems;
            n->nwords = nd->nwords;
            mgr->hot[g].flags = nd->flags & ~SVSIM_NET_PORT;
         }
         else if (n->width != nd->width || n->nelems != nd->nelems)
            fatal_trace("svsim net %s is connected to a net of another shape",
                        svsim_desc_str(d, nd->name));
         else {
            // The union of the observer flags of all its names
            mgr->hot[g].flags |= nd->flags
               & (SVSIM_NET_PUB | SVSIM_NET_CLOCK | SVSIM_NET_INPUT
                  | SVSIM_NET_OUTPUT | SVSIM_NET_GLITCH);
         }
         if (owner.items[g] == i + 1 && owner_local.items[g] == k)
            n->a_off = inst->block_off + nd->offset;
      }
   }

   for (uint32_t g = 0; g < nglobal; g++) {
      if (owner.items[g] == 0) {
         mgr->nets[g].a_off = words;
         words += mgr->nets[g].nwords * mgr->nets[g].nelems;
      }
   }

   // From here on sig_map holds the first global net of each signal and
   // sig_next chains the others
   hash_free(mgr->sig_map);
   mgr->sig_map = hash_new(256);
   mgr->sig_next = xcalloc_array(MAX(nglobal, 1), sizeof(uint32_t));
   for (uint32_t g = nglobal; g-- > 0; ) {
      rt_signal_t *sig = mgr->nets[g].sig;
      if (sig != NULL) {
         mgr->sig_next[g] = (uintptr_t)hash_get(mgr->sig_map, sig);
         hash_put(mgr->sig_map, sig, (void *)(uintptr_t)(g + 1));
      }
   }

   ACLEAR(keys);
   ACLEAR(owner);
   ACLEAR(owner_local);
   ACLEAR(gsig);
   ACLEAR(gsig_off);
   return words;
}

typedef struct {
   uint32_t inst;
   uint32_t local;
} svsim_cref_t;

// Levelizes the combinational cones (latency 0 and processes) over the
// global net graph with Tarjan's algorithm (iterative); cones of a cycle
// keep their registration order.  Returns the order as cone indices.
static uint32_t *svsim_levelize(rt_svsim_mgr_t *mgr, const svsim_cref_t *cref,
                                uint32_t ncomb, const uint32_t *wr_lo,
                                const uint32_t *wr_list, const uint32_t *rd_lo,
                                const uint32_t *rd_cones)
{
   // Successors of cone c: readers of every net c writes
   uint32_t *index = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t *low   = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint8_t  *on    = xcalloc_array(MAX(ncomb, 1), 1);
   uint32_t *stack = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t *order = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t norder = ncomb, sp = 0, next_index = 0;

   typedef struct { uint32_t c, wi, ri; } frame_t;
   frame_t *call = xmalloc_array(MAX(ncomb, 1), sizeof(frame_t));

   for (uint32_t c = 0; c < ncomb; c++)
      index[c] = UINT32_MAX;

   (void)cref;

   // SCCs come out in reverse topological order: fill order from the end
   for (uint32_t root = 0; root < ncomb; root++) {
      if (index[root] != UINT32_MAX)
         continue;

      uint32_t depth = 0;
      call[depth++] = (frame_t){ root, wr_lo[root], 0 };
      index[root] = low[root] = next_index++;
      stack[sp++] = root;
      on[root] = 1;

      while (depth > 0) {
         frame_t *f = &(call[depth - 1]);
         bool pushed = false;
         while (f->wi < wr_lo[f->c + 1]) {
            const uint32_t net = wr_list[f->wi];
            const uint32_t r0 = rd_lo[net], r1 = rd_lo[net + 1];
            if (f->ri < r1 - r0) {
               const uint32_t s = rd_cones[r0 + f->ri++];
               if (index[s] == UINT32_MAX) {
                  index[s] = low[s] = next_index++;
                  stack[sp++] = s;
                  on[s] = 1;
                  call[depth++] = (frame_t){ s, wr_lo[s], 0 };
                  pushed = true;
                  break;
               }
               else if (on[s] && index[s] < low[f->c])
                  low[f->c] = index[s];
            }
            else {
               f->wi++;
               f->ri = 0;
            }
         }
         if (pushed)
            continue;

         const uint32_t c = f->c;
         if (low[c] == index[c]) {
            // Pop the SCC; keep registration order inside it
            uint32_t n = 0;
            while (sp > 0) {
               const uint32_t s = stack[--sp];
               on[s] = 0;
               n++;
               if (s == c)
                  break;
            }
            norder -= n;
            for (uint32_t i = 0; i < n; i++)
               order[norder + i] = stack[sp + i];
            // Sort the SCC members by cone index (small: insertion sort)
            for (uint32_t i = 1; i < n; i++) {
               const uint32_t v = order[norder + i];
               uint32_t j = i;
               for (; j > 0 && order[norder + j - 1] > v; j--)
                  order[norder + j] = order[norder + j - 1];
               order[norder + j] = v;
            }
         }
         depth--;
         if (depth > 0) {
            frame_t *p = &(call[depth - 1]);
            if (low[c] < low[p->c])
               low[p->c] = low[c];
         }
      }
   }

   assert(norder == 0);
   free(index);
   free(low);
   free(on);
   free(stack);
   free(call);
   return order;
}

static void svsim_finish(rt_svsim_mgr_t *mgr)
{
   assert(!mgr->finished);
   mgr->finished = true;

   const uint32_t block_words = svsim_unify_nets(mgr);
   const uint32_t nnets = mgr->nnets;

   // State arena: plane A then plane B; 4-state nets start as x, 2-state
   // nets as 0 (rt_svsim_reset copies kernel values over them)
   mgr->arena_words = block_words;
   mgr->arena = xcalloc_array(MAX(2 * (size_t)block_words, 1),
                              sizeof(uint64_t));

   // Cones: count and collect
   uint32_t ncones = 0, nshadow = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      ncones += mgr->insts.items[i].mod->desc.hdr->ncones;
      nshadow += 2 * mgr->insts.items[i].mod->desc.hdr->shadow_words;
   }
   mgr->shadow_words = nshadow;
   mgr->shadow = xcalloc_array(MAX(nshadow, 1), sizeof(uint64_t));

   svsim_cref_t *cref = xmalloc_array(MAX(ncones, 1), sizeof(svsim_cref_t));
   uint32_t ncomb = 0, nff = 0;
   for (int pass = 0; pass < 2; pass++) {
      for (unsigned i = 0; i < mgr->insts.count; i++) {
         const svsim_desc_t *d = &(mgr->insts.items[i].mod->desc);
         for (uint32_t c = 0; c < d->hdr->ncones; c++) {
            const bool is_ff = d->cones[c].kind == SVSIM_CONE_FF;
            if (is_ff != (pass == 1))
               continue;
            cref[pass == 0 ? ncomb++ : ncomb + nff++] =
               (svsim_cref_t){ i, c };
         }
      }
   }
   assert(ncomb + nff == ncones);

   // Writes of combinational cones (CSR) and readers of each net
   uint32_t *wr_lo = xcalloc_array(ncomb + 1, sizeof(uint32_t));
   uint32_t *rd_cnt = xcalloc_array(nnets + 1, sizeof(uint32_t));
   for (uint32_t c = 0; c < ncomb; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[cref[c].local]);
      wr_lo[c + 1] = wr_lo[c] + cd->nwrites;
      for (uint32_t r = 0; r < cd->nreads; r++)
         rd_cnt[inst->net_ids[inst->mod->desc.list[cd->reads + r]] + 1]++;
   }
   uint32_t *wr_list = xmalloc_array(MAX(wr_lo[ncomb], 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++)
      rd_cnt[g + 1] += rd_cnt[g];
   uint32_t *rd_lo = rd_cnt;
   uint32_t *rd_cones = xmalloc_array(MAX(rd_lo[nnets], 1), sizeof(uint32_t));
   uint32_t *rd_fill = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   memcpy(rd_fill, rd_lo, nnets * sizeof(uint32_t));

   for (uint32_t c = 0; c < ncomb; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         wr_list[wr_lo[c] + w] = g;
         mgr->nets[g].written = 1;
      }
      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
         // A net read twice by a cone is one fan-out entry
         bool dup = false;
         for (uint32_t k = rd_lo[g]; k < rd_fill[g]; k++)
            dup |= (rd_cones[k] == c);
         if (!dup)
            rd_cones[rd_fill[g]++] = c;
      }
   }

   // Compact the reader lists (duplicates removed above)
   {
      uint32_t out = 0;
      for (uint32_t g = 0; g < nnets; g++) {
         const uint32_t lo = rd_lo[g], hi = rd_fill[g];
         rd_lo[g] = out;
         for (uint32_t k = lo; k < hi; k++)
            rd_cones[out++] = rd_cones[k];
      }
      rd_lo[nnets] = out;
   }

   uint32_t *order = svsim_levelize(mgr, cref, ncomb, wr_lo, wr_list,
                                    rd_lo, rd_cones);
   uint32_t *rank = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   for (uint32_t i = 0; i < ncomb; i++)
      rank[order[i]] = i;

   // Dispatch table in level order, FF cones after the combinational ones
   mgr->ncones    = ncones;
   mgr->ncomb     = ncomb;
   mgr->disp      = xcalloc_array(MAX(ncones, 1), sizeof(svsim_disp_t));
   mgr->cone_stmt = xcalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   mgr->cone_inst = xcalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   mgr->ff        = xcalloc_array(MAX(nff, 1), sizeof(svsim_ffstate_t));

   uint32_t shadow_off = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      svsim_inst_ctx_t *ctx = inst->ctx;
      ctx->a_base      = mgr->arena + inst->block_off;
      ctx->plane_delta = (intptr_t)block_words * sizeof(uint64_t);
      ctx->shadow      = mgr->shadow + shadow_off;
      ctx->net_base    = i;
      ctx->cone_base   = 0;
      ctx->mgr         = mgr;
      ctx->net_ids     = inst->net_ids;
      shadow_off += 2 * inst->mod->desc.hdr->shadow_words;

      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         if (d->nets[k].flags & SVSIM_NET_PORT) {
            assert(ctx->slots != NULL);
            ctx->slots[d->nets[k].offset] =
               mgr->arena + mgr->nets[inst->net_ids[k]].a_off;
         }
      }
   }

   for (uint32_t c = 0; c < ncones; c++) {
      const uint32_t id = c < ncomb ? rank[c] : c;
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[cref[c].local]);
      svsim_disp_t *e = &(mgr->disp[id]);
      e->fn    = inst->mod->chunk_fn[cd->chunk];
      e->aux   = inst->mod->chunk_aux[cd->chunk];
      e->ctx   = inst->ctx;
      e->local = cd->local;
      e->kind  = cd->kind;
      e->flags = cd->flags;
      if (e->fn == NULL)
         fatal_trace("svsim chunk %u of %s has no function", cd->chunk,
                     svsim_desc_str(&(inst->mod->desc),
                                    inst->mod->desc.hdr->name));
      mgr->cone_stmt[id] = cd->stmt;
      mgr->cone_inst[id] = cref[c].inst;
   }

   // Fan-out per net: latency-0 readers, then process readers, by rank
   uint32_t *fan = xmalloc_array(MAX(rd_lo[nnets], 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++) {
      svsim_hot_t *h = &(mgr->hot[g]);
      const uint32_t start = rd_lo[g];
      uint32_t out = start;
      h->fan_lo = start;
      for (uint32_t k = rd_lo[g]; k < rd_lo[g + 1]; k++) {
         const uint32_t id = rank[rd_cones[k]];
         const bool l0 = svsim_cone_latency(mgr->disp[id].kind) == 0;
         fan[out++] = id | (l0 ? 0 : SVSIM_FAN_PROC);
      }
      // Ascending order keeps the marks of one net cache friendly
      for (uint32_t i = start + 1; i < out; i++) {
         const uint32_t v = fan[i];
         uint32_t j = i;
         for (; j > start && fan[j - 1] > v; j--)
            fan[j] = fan[j - 1];
         fan[j] = v;
      }
      h->fan_hi = out;
   }
   mgr->fan = fan;
   if (ncones >= SVSIM_FAN_PROC)
      fatal("sorry, more than %u svsim cones are not supported",
            SVSIM_FAN_PROC - 1);

   // Edge groups merged per (clock net, edge) over all instances
   typedef struct { uint32_t net, edge, ff; } eg_ent_t;
   A(eg_ent_t) ents = AINIT;
   for (uint32_t c = ncomb; c < ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      const svsim_edge_desc_t *ed = &(d->edges[cd->edge]);
      eg_ent_t ent = { inst->net_ids[ed->net], ed->edge, c };
      APUSH(ents, ent);
      // An FF cone triggered by more edges (async set/reset) is a member
      // of each of their groups: the other edge descriptors of the
      // instance on nets the cone reads with the async flag
      for (uint32_t k = 0; k < d->hdr->nedges; k++) {
         if (k == cd->edge || !d->edges[k].async)
            continue;
         for (uint32_t r = 0; r < cd->nreads; r++) {
            if (d->list[cd->reads + r] == d->edges[k].net) {
               eg_ent_t a = { inst->net_ids[d->edges[k].net],
                              d->edges[k].edge, c };
               APUSH(ents, a);
               break;
            }
         }
      }
   }

   // Sort by (net, edge, ff)
   for (uint32_t i = 1; i < ents.count; i++) {
      const eg_ent_t v = ents.items[i];
      uint32_t j = i;
      for (; j > 0; j--) {
         const eg_ent_t *p = &(ents.items[j - 1]);
         if (p->net < v.net || (p->net == v.net && p->edge < v.edge)
             || (p->net == v.net && p->edge == v.edge && p->ff <= v.ff))
            break;
         ents.items[j] = *p;
      }
      ents.items[j] = v;
   }

   mgr->groups = xcalloc_array(MAX(ents.count, 1), sizeof(svsim_egroup_t));
   mgr->ffmem  = xmalloc_array(MAX(ents.count, 1), sizeof(uint32_t));
   mgr->net_groups = xmalloc_array(MAX(ents.count, 1), sizeof(uint32_t));
   uint32_t ng = 0;
   for (uint32_t i = 0; i < ents.count; i++) {
      if (i == 0 || ents.items[i].net != ents.items[i - 1].net
          || ents.items[i].edge != ents.items[i - 1].edge) {
         svsim_egroup_t *eg = &(mgr->groups[ng++]);
         eg->net    = ents.items[i].net;
         eg->edge   = ents.items[i].edge;
         eg->mem_lo = i;
      }
      mgr->groups[ng - 1].mem_hi = i + 1;
      mgr->ffmem[i] = ents.items[i].ff;
   }
   mgr->ngroups = ng;

   for (uint32_t i = 0; i < ng; i++) {
      mgr->net_groups[i] = i;
      svsim_net_t *n = &(mgr->nets[mgr->groups[i].net]);
      if (n->eg_hi == 0)
         n->eg_lo = i;
      n->eg_hi = i + 1;
      mgr->hot[mgr->groups[i].net].flags |= SVSIM_NET_EDGES;
   }
   ACLEAR(ents);

   // FF writes count as written nets too
   for (uint32_t c = ncomb; c < ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      for (uint32_t w = 0; w < cd->nwrites; w++)
         mgr->nets[inst->net_ids[d->list[cd->writes + w]]].written = 1;
   }

   bits_init(&(mgr->l0), ncones);
   bits_init(&(mgr->comb_a), ncones);
   bits_init(&(mgr->comb_b), ncones);
   mgr->comb_cur  = &(mgr->comb_a);
   mgr->comb_next = &(mgr->comb_b);
   mgr->fan_tgt[0] = &(mgr->l0);
   svsim_set_comb_tgt(mgr, mgr->comb_cur);
   mgr->trig_cur  = &(mgr->trig_a);
   mgr->trig_next = &(mgr->trig_b);

   free(rank);
   free(order);
   free(wr_lo);
   free(wr_list);
   free(rd_lo);
   free(rd_cones);
   free(rd_fill);
   free(cref);
}

////////////////////////////////////////////////////////////////////////////////
// Time zero

static void svsim_attach_kernel(rt_svsim_mgr_t *mgr)
{
   rt_model_t *m = mgr->model;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_net_t *n = &(mgr->nets[g]);
      if (n->sig == NULL)
         continue;
      if (n->written) {
         // Storage owned by svsim: external accesses go through island.c
         n->sig->shared.flags |= SIG_F_ISLAND | SIG_F_SVSIM;
      }
      if ((mgr->hot[g].flags & SVSIM_NET_INPUT) && m != NULL) {
         n->watch = watch_new(m, svsim_input_watch_cb,
                              (void *)(uintptr_t)g, WATCH_EVENT, 1);
         watch_set_inline_svsim(n->watch, true);
         const bool packed = !!(n->sig->shared.flags & SIG_F_PACKED);
         model_set_event_cb(m, n->sig, packed ? 0 : n->sig_off,
                            packed ? n->sig->bit_width
                            : (int)(n->width * n->nelems), n->watch);
      }
   }
}

void rt_svsim_reset(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   (void)m;
   if (mgr == NULL)
      return;

   if (!mgr->finished) {
      svsim_finish(mgr);
      svsim_attach_kernel(mgr);
   }

   // Initial state: the kernel value where the net has a signal (declared
   // initial values, inputs), else x (4-state) or 0 (2-state)
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const uint32_t words = n->nwords * n->nelems;
      uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      if (n->sig != NULL)
         svsim_read_signal(mgr, g, a, b);
      else if (mgr->hot[g].flags & SVSIM_NET_TWO_STATE) {
         memset(a, 0, words * sizeof(uint64_t));
         memset(b, 0, words * sizeof(uint64_t));
      }
      else {
         const uint64_t tm = top_mask(n->width);
         for (uint32_t e = 0; e < n->nelems; e++) {
            for (uint32_t w = 0; w < n->nwords; w++) {
               const uint64_t msk = (w == n->nwords - 1) ? tm : ~UINT64_C(0);
               a[e * n->nwords + w] = msk;
               b[e * n->nwords + w] = msk;
            }
         }
      }
      if (mgr->hot[g].flags & SVSIM_NET_TWO_STATE) {
         for (uint32_t w = 0; w < words; w++) {
            a[w] &= ~b[w];
            b[w] = 0;
         }
      }
      mgr->nets[g].last_clk = net_bit0(mgr, g);
   }

   // Continuous assignments evaluate at 0+0 (start-up); combinational
   // processes that run at time zero (always_comb) in the reset passes
   for (uint32_t id = 0; id < mgr->ncomb; id++) {
      if (svsim_cone_latency(mgr->disp[id].kind) == 0)
         bits_set(&(mgr->l0), id);
      else if (mgr->disp[id].flags & SVSIM_CF_RESET_RUN)
         bits_set(mgr->comb_cur, id);
   }

   mgr->t0_pending = true;
   mgr->phase = PHASE_AFTER;
   svsim_set_comb_tgt(mgr, mgr->comb_cur);
}

bool rt_svsim_eval_reset(rt_model_t *m, rt_svsim_mgr_t *mgr, bool first,
                         bool *progress)
{
   (void)m;
   (void)first;

   if (mgr == NULL || !mgr->finished)
      return true;

   // The always_comb processes see the values at time zero without
   // producing an event (the kernel runs them before any process waits).
   // Each pass runs every dirty one once in level order; one woken by
   // another runs in the next pass (or at 0+1 after the last pass).
   const svsim_phase_t saved = mgr->phase;
   mgr->in_reset = true;
   mgr->phase = PHASE_PROC;
   svsim_set_comb_tgt(mgr, mgr->comb_next);

   svsim_bits_t *b = mgr->comb_cur, *next = mgr->comb_next;
   for (uint32_t w = 0; w < next->nw; w++)
      bits_put_word(b, w, bits_take_word(next, w));
   next->lo = next->nw;

   const uint64_t before = mgr->n_visits;
   const bool ok = svsim_run_comb(mgr, SVSIM_MODE_RESET, true);
   mgr->in_reset = false;
   mgr->phase = saved;
   svsim_set_comb_tgt(mgr, mgr->comb_cur);
   if (!ok)
      return false;

   svsim_flush_publish(mgr);

   if (progress != NULL && mgr->n_visits != before)
      *progress = true;
   return true;
}

void rt_svsim_mark_reset_edges(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->finished)
      return;

   // Edges are counted from the values at the end of the reset passes,
   // as the kernel's edge-triggered processes start waiting at 0+0
   for (uint32_t g = 0; g < mgr->nnets; g++)
      mgr->nets[g].last_clk = net_bit0(mgr, g);

   // Processes other than always_comb were not waiting yet during reset;
   // the always_comb processes woken in the last reset pass run in the
   // first delta cycle, as kernel processes woken at 0+0 would
   svsim_bits_t *sets[] = { mgr->comb_cur, mgr->comb_next };
   for (unsigned s = 0; s < ARRAY_LEN(sets); s++) {
      svsim_bits_t *b = sets[s];
      for (uint32_t w = 0; w < b->nw; w++) {
         for (uint64_t bits = b->w[w]; bits; bits &= bits - 1) {
            const uint32_t id = w * 64 + __builtin_ctzll(bits);
            if (!(mgr->disp[id].flags & SVSIM_CF_RESET_RUN))
               bits_clear(b, id);
         }
      }
   }
   mgr->trig_cur->count = 0;
}

////////////////////////////////////////////////////////////////////////////////
// External access to svsim-owned signals

// Iterates over the global nets on a kernel signal
#define FOR_SIG_NETS(mgr, sig, g)                                        \
   for (uint32_t g = (uint32_t)(uintptr_t)hash_get((mgr)->sig_map, (sig)); \
        g-- != 0; g = (mgr)->sig_next[g])

static void svsim_sync_all_on(rt_model_t *m, rt_signal_t *sig)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   FOR_SIG_NETS(mgr, sig, g) {
      if (mgr->nets[g].written)
         svsim_publish_now(mgr, g);
   }
}

void rt_svsim_sync_to_signal(rt_model_t *m, rt_signal_t *sig)
{
   svsim_sync_all_on(m, sig);
}

void rt_svsim_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig)
{
   svsim_sync_all_on(m, sig);
}

void rt_svsim_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count)
{
   (void)offset;
   (void)count;
   svsim_sync_all_on(m, sig);
}

void rt_svsim_on_ext_deposit(rt_model_t *m, rt_signal_t *sig)
{
   // A value written into the kernel signal from outside (hierarchical
   // write, $readmemh into a published net) enters like an input
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   FOR_SIG_NETS(mgr, sig, g)
      svsim_ingest_signal(mgr, g, model_blocking_update(m));
}

void rt_svsim_on_observer_attached(rt_model_t *m, rt_signal_t *sig)
{
   // A new kernel reader: keep the signal current from now on
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   FOR_SIG_NETS(mgr, sig, g) {
      if (mgr->nets[g].written) {
         mgr->hot[g].flags |= SVSIM_NET_PUB | SVSIM_NET_WATCHED;
         svsim_publish_now(mgr, g);
      }
   }
}

static void svsim_unsupported(rt_signal_t *sig, const char *what)
{
   fatal("sorry, %s of %s is not supported with --sv-engine=fast", what,
         sig != NULL && sig->where != NULL
         ? istr(tree_ident(sig->where)) : "a signal");
}

bool rt_svsim_put_bytes(rt_model_t *m, rt_signal_t *sig,
                        const uint8_t *bytes, uint32_t offset, uint32_t count,
                        bool is_force)
{
   (void)m;
   (void)bytes;
   (void)offset;
   (void)count;
   svsim_unsupported(sig, is_force ? "forcing" : "writing");
   return false;
}

bool rt_svsim_put_packed(rt_model_t *m, rt_signal_t *sig, uint32_t msb_off,
                         uint32_t count, uint64_t a_val, uint64_t b_val,
                         uint32_t src_flags, bool is_force)
{
   (void)m;
   (void)msb_off;
   (void)count;
   (void)a_val;
   (void)b_val;
   (void)src_flags;
   svsim_unsupported(sig, is_force ? "forcing" : "writing");
   return false;
}

bool rt_svsim_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                uint32_t offset, uint32_t count)
{
   (void)m;
   (void)offset;
   (void)count;
   svsim_unsupported(sig, "releasing");
   return false;
}

////////////////////////////////////////////////////////////////////////////////
// Introspection (tests, statistics)

uint32_t rt_svsim_net_id(svsim_inst_ctx_t *ctx, uint32_t local)
{
   return ctx->net_ids[local];
}

void rt_svsim_net_value(rt_svsim_mgr_t *mgr, uint32_t g, uint64_t *a,
                        uint64_t *b)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t words = n->nwords * n->nelems;
   memcpy(a, net_a(mgr, g), words * sizeof(uint64_t));
   if (b != NULL)
      memcpy(b, net_b(mgr, g), words * sizeof(uint64_t));
}

uint32_t rt_svsim_cone_rank(rt_svsim_mgr_t *mgr, svsim_inst_ctx_t *ctx,
                            uint32_t local_cone)
{
   // Rank (level order) of a cone, by instance and local index
   for (uint32_t id = 0; id < mgr->ncones; id++) {
      const svsim_disp_t *e = &(mgr->disp[id]);
      if (e->ctx != ctx)
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[local_cone]);
      if (e->local == cd->local
          && e->fn == inst->mod->chunk_fn[cd->chunk])
         return id;
   }
   return UINT32_MAX;
}

void rt_svsim_get_stats(rt_svsim_mgr_t *mgr, rt_svsim_stats_t *st)
{
   st->nnets   = mgr->nnets;
   st->ncones  = mgr->ncones;
   st->ncomb   = mgr->ncomb;
   st->ngroups = mgr->ngroups;
   st->visits  = mgr->n_visits;
   st->arena_words = mgr->arena_words;
}

bool rt_svsim_finish_now(rt_svsim_mgr_t *mgr)
{
   if (!mgr->finished) {
      svsim_finish(mgr);
      svsim_attach_kernel(mgr);
   }
   return true;
}
