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

#include "test_util.h"
#include "ident.h"
#include "jit/jit-priv.h"
#include "option.h"
#include "svsim/svsim.h"
#include "svsim/svsim-lower.h"
#include "svsim/svsim-rt.h"
#include "thread.h"

#include <string.h>
#include <inttypes.h>
#include "rt/structs.h"
#include <stdlib.h>

// A small module: clk, rst, d inputs, a 4-element memory, a register, a
// continuous assignment and a combinational process
static void *build_desc(size_t *size)
{
   svsim_desc_builder_t *b = svsim_desc_builder_new("dut");

   const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                SVSIM_NET_INPUT, 0);
   const uint32_t rst = svsim_desc_add_port_net(b, "rst_n", 1, 1,
                                                SVSIM_NET_INPUT, 1);
   const uint32_t d = svsim_desc_add_port_net(b, "d", 72, 1,
                                              SVSIM_NET_INPUT, 2);
   const uint32_t q = svsim_desc_add_net(b, "q", 72, 1,
                                         SVSIM_NET_PUB | SVSIM_NET_OUTPUT, 3);
   const uint32_t mem = svsim_desc_add_net(b, "mem", 8, 4, 0, 4);
   const uint32_t y = svsim_desc_add_net(b, "y", 8, 1, 0, 5);
   const uint32_t t = svsim_desc_add_net(b, NULL, 8, 1, 0, SVSIM_NONE);

   const uint32_t e_clk = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
   const uint32_t e_rst = svsim_desc_add_edge(b, rst, SVSIM_EDGE_NEG, true);

   const uint32_t ff_reads[] = { d, rst, mem };
   const uint32_t ff_writes[] = { q, mem };
   const uint32_t ff = svsim_desc_add_cone(b, SVSIM_CONE_FF, SVSIM_CF_FAST,
                                           0, 0, ff_reads, 3, ff_writes, 2,
                                           e_clk, 0);
   svsim_desc_set_async_edge(b, ff, e_rst);

   const uint32_t a_reads[] = { q };
   const uint32_t a_writes[] = { t };
   svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, a_reads, 1,
                       a_writes, 1, SVSIM_NONE, 1);

   const uint32_t c_reads[] = { t, mem };
   const uint32_t c_writes[] = { y };
   svsim_desc_add_cone(b, SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, 1, 0,
                       c_reads, 2, c_writes, 1, SVSIM_NONE, 2);

   svsim_desc_set_shadow_words(b, 6);

   void *blob = svsim_desc_finish(b, size);
   svsim_desc_builder_free(b);
   return blob;
}

START_TEST(test_desc_round_trip)
{
   size_t size;
   void *blob = build_desc(&size);
   ck_assert_int_eq(size % 8, 0);

   svsim_desc_t d;
   const char *why = "unset";
   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   ck_assert_ptr_null(why);

   ck_assert_str_eq(svsim_desc_str(&d, d.hdr->name), "dut");
   ck_assert_int_eq(d.hdr->nnets, 7);
   ck_assert_int_eq(d.hdr->ncones, 3);
   ck_assert_int_eq(d.hdr->nedges, 2);
   ck_assert_int_eq(d.hdr->nchunks, 2);
   ck_assert_int_eq(d.hdr->nports, 3);
   ck_assert_int_eq(d.hdr->nmems, 1);
   ck_assert_int_eq(d.hdr->shadow_words, 6);
   ck_assert_int_eq(d.hdr->nlist, 3 + 2 + 1 + 1 + 2 + 1);

   // Unpacked memories live outside block_words in memory slots: q (2 words),
   // y (1), t (1) in block_words; mem in memory slot 0
   ck_assert_int_eq(d.hdr->block_words, 2 + 1 + 1);
   ck_assert_str_eq(svsim_desc_str(&d, d.nets[3].name), "q");
   ck_assert_int_eq(d.nets[3].nwords, 2);
   ck_assert_int_eq(d.nets[3].offset, 0);
   ck_assert_int_eq(d.nets[4].offset, 0);   // Memory slot
   ck_assert(d.nets[4].flags & SVSIM_NET_MEM);
   ck_assert_int_eq(d.nets[4].nelems, 4);
   ck_assert_int_eq(d.nets[5].offset, 2);
   ck_assert_str_eq(svsim_desc_str(&d, d.nets[6].name), "");
   ck_assert_int_eq(d.nets[6].decl, SVSIM_NONE);

   ck_assert(d.nets[2].flags & SVSIM_NET_PORT);
   ck_assert_int_eq(d.nets[2].offset, 2);   // Port slot
   ck_assert_int_eq(d.nets[2].nwords, 2);
   ck_assert(d.nets[0].flags & SVSIM_NET_CLOCK);
   ck_assert(d.nets[1].flags & SVSIM_NET_CLOCK);
   ck_assert(!(d.nets[2].flags & SVSIM_NET_CLOCK));

   ck_assert_int_eq(d.edges[1].net, 1);
   ck_assert_int_eq(d.edges[1].edge, SVSIM_EDGE_NEG);
   ck_assert_int_eq(d.edges[1].async, 1);

   const svsim_cone_desc_t *ff = &(d.cones[0]);
   ck_assert_int_eq(ff->kind, SVSIM_CONE_FF);
   ck_assert_int_eq(ff->edge, 0);
   ck_assert_int_eq(ff->async_edge, 1);
   ck_assert_int_eq(d.cones[1].async_edge, SVSIM_NONE);
   ck_assert_int_eq(ff->nreads, 3);
   ck_assert_int_eq(d.list[ff->reads + 2], 4);
   ck_assert_int_eq(ff->nwrites, 2);
   ck_assert_int_eq(d.list[ff->writes], 3);

   const svsim_cone_desc_t *comb = &(d.cones[2]);
   ck_assert_int_eq(comb->kind, SVSIM_CONE_COMB);
   ck_assert_int_eq(comb->flags, SVSIM_CF_ARM_WAIT);
   ck_assert_int_eq(comb->chunk, 1);
   ck_assert_int_eq(comb->edge, SVSIM_NONE);
   ck_assert_int_eq(d.list[comb->writes], 5);

   ck_assert_int_eq(svsim_cone_latency(d.cones[1].kind), 0);
   ck_assert_int_eq(svsim_cone_latency(comb->kind), 1);
   ck_assert_str_eq(svsim_cone_kind_str(SVSIM_CONE_CONNECT), "connect");

   free(blob);
}
END_TEST

START_TEST(test_desc_reject)
{
   size_t size;
   void *blob = build_desc(&size);
   svsim_desc_t d;
   const char *why = NULL;

   ck_assert(!svsim_desc_parse(blob, size - 8, &d, &why));
   ck_assert_str_eq(why, "descriptor size mismatch");

   svsim_desc_header_t *h = blob;
   h->abi++;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "descriptor ABI version mismatch");
   h->abi--;

   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   svsim_cone_desc_t *c = (svsim_cone_desc_t *)d.cones;
   c[1].edge = 0;   // Edge group on a continuous assignment
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "edge group on a non-FF cone or FF cone without one");
   c[1].edge = SVSIM_NONE;

   c[0].async_edge = 0;   // The clock group is not an async group
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "bad cone async group");
   c[0].async_edge = 1;

   uint32_t *list = (uint32_t *)d.list;
   list[c[2].reads] = 99;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "bad cone read");
   list[c[2].reads] = 6;

   svsim_net_desc_t *n = (svsim_net_desc_t *)d.nets;
   n[5].offset = h->block_words;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "net outside the instance block");
   n[5].offset = 2;

   n[4].offset = h->nmems;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "bad memory slot");
   n[4].nelems = 1;
   n[4].offset = 0;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "bad memory slot");
   n[4].nelems = 4;

   n[3].nelems = 2;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "memory net without SVSIM_NET_MEM");
   n[3].nelems = 1;

   h->ff_words = h->block_words + 1;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "ff_words exceeds block_words");
   h->ff_words = 0;

   n[5].flags |= SVSIM_NET_FFW;
   ck_assert(!svsim_desc_parse(blob, size, &d, &why));
   ck_assert_str_eq(why, "FF-written net outside ff_words");
   n[5].flags &= ~SVSIM_NET_FFW;

   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   free(blob);
}
END_TEST

START_TEST(test_design_fallback)
{
   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   ck_assert_int_eq(vlog_svsim_design_fallback(false), SVSIM_FB_ENGINE_OFF);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_FAST);
   opt_set_int(OPT_SIM_THREADS, 1);
   ck_assert_int_eq(vlog_svsim_design_fallback(false), SVSIM_FB_NONE);
   ck_assert_int_eq(vlog_svsim_design_fallback(true), SVSIM_FB_COVER);

   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_MODULE);
   ck_assert_int_eq(vlog_svsim_design_fallback(false),
                    SVSIM_FB_ISLANDS_MODE);
   opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);

   vlog_svsim_set_run_fallback(true);
   ck_assert_int_eq(vlog_svsim_design_fallback(false), SVSIM_FB_RUN_OPTION);
   ck_assert_str_eq(vlog_svsim_fallback_str(SVSIM_FB_RUN_OPTION),
                    "run option");
   vlog_svsim_set_run_fallback(false);

   opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
}
END_TEST

START_TEST(test_owns)
{
   rt_signal_t *s = xcalloc(sizeof(rt_signal_t));
   ck_assert(!rt_svsim_owns(NULL));
   ck_assert(!rt_svsim_owns(s));
   s->shared.flags = SIG_F_ISLAND;
   ck_assert(!rt_svsim_owns(s));
   s->shared.flags |= SIG_F_SVSIM;
   ck_assert(rt_svsim_owns(s));
   free(s);
}
END_TEST

START_TEST(test_intrinsics)
{
   // Registration calls emitted by the lowering bind to the runtime
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_module")));
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_instance")));
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_finish")));
   ck_assert_ptr_nonnull(jit_bind_intrinsic(ident_new("__svsim_mark")));
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Runtime tests: hand-built descriptors with C cone functions, driven by a
// mock kernel that follows the slot order of model_cycle_body.  Expected
// deltas are the --rtl-islands=off results of the K0 delta note.

#define MAX_TNETS  16
#define MAX_TCONES 16
#define MAX_LOG    256
#define MAX_STIM   64

typedef struct _tmod tmod_t;
typedef int32_t (*tcone_fn_t)(tmod_t *tm, svsim_inst_ctx_t *ctx,
                              uint32_t mode);

typedef struct {
   const char *name;
   uint32_t    width;
   uint32_t    flags;
   bool        port;
   int         sig;      // Index of the fake kernel signal, or -1
} tnet_t;

struct _tmod {
   rt_svsim_module_t  *mod;
   const svsim_desc_t *d;
   void               *blob;
   tcone_fn_t          fns[MAX_TCONES];
   uint32_t            nnets;
   uint32_t            sigmap[MAX_TNETS];
};

typedef enum { ST_UPDATE, ST_BLOCKING, ST_NBA } stim_kind_t;

typedef struct {
   int64_t     t;
   int         delta;
   stim_kind_t kind;
   uint32_t    net;      // Global net
   uint64_t    a, b;
   bool        done;
} tstim_t;

typedef struct {
   uint32_t net;
   uint64_t a, b;
   int64_t  t;
   int      delta;       // Delta in which observers see it; -1 = reset
} tlog_t;

typedef struct {
   rt_svsim_mgr_t *mgr;
   int64_t         now;
   int             delta;
   bool            next_is_delta;
   bool            in_reset;
   int             slot;          // -1 = outside the svsim slots
   int             stop_delta;
   bool            limit_hit;
   int64_t         limit_t;
   int             requests;
   tlog_t          log[MAX_LOG];
   unsigned        nlog;
   tstim_t         stim[MAX_STIM];
   unsigned        nstim;
   uint64_t        kcopy_a[64], kcopy_b[64];   // Kernel copy per net
   bool            kcopy_valid[64];
} tkernel_t;

static tkernel_t *tk;   // The kernel of the running test

static void tk_publish(void *arg, rt_svsim_mgr_t *mgr, uint32_t net)
{
   tkernel_t *k = arg;
   uint64_t a[4], b[4];
   rt_svsim_net_value(mgr, net, a, b);

   ck_assert_int_lt(net, 64);
   if (k->kcopy_valid[net] && k->kcopy_a[net] == a[0]
       && k->kcopy_b[net] == b[0])
      return;   // A deposit of the same value is no event
   k->kcopy_valid[net] = true;
   k->kcopy_a[net] = a[0];
   k->kcopy_b[net] = b[0];

   ck_assert_int_lt(k->nlog, MAX_LOG);
   tlog_t *l = &(k->log[k->nlog++]);
   l->net = net;
   l->a = a[0];
   l->b = b[0];
   l->t = k->now;
   if (k->in_reset)
      l->delta = -1;
   else if (k->slot == SVSIM_SLOT_UPDATE)
      l->delta = k->delta;   // Processes of this delta wake
   else {
      l->delta = k->delta + 1;
      k->next_is_delta = true;   // A waiting process woke
   }
}

static void tk_request_delta(void *arg)
{
   tkernel_t *k = arg;
   k->requests++;
   k->next_is_delta = true;
}

static bool tk_limit(void *arg, rt_svsim_mgr_t *mgr, unsigned passes)
{
   (void)mgr;
   tkernel_t *k = arg;
   if (k->delta + (int)passes < k->stop_delta)
      return false;
   k->limit_hit = true;
   k->limit_t = k->now;
   k->delta = k->stop_delta;
   return true;
}

static const svsim_kernel_ops_t tk_ops = {
   .publish         = tk_publish,
   .request_delta   = tk_request_delta,
   .iteration_limit = tk_limit,
};

static rt_signal_t *fake_sigs[32];
static unsigned n_fake_sigs;

static int fake_sig(uint32_t width, uint64_t a, uint64_t b)
{
   const uint32_t nwords = (width + 63) / 64;
   rt_signal_t *s = xcalloc(sizeof(rt_signal_t) + 4 * nwords * 8);
   s->bit_width = width;
   s->nexus.signal = s;
   s->nexus.width = width;
   s->shared.flags = SIG_F_PACKED4;
   s->shared.size = 2 * nwords * 8;
   uint64_t *data = (uint64_t *)s->shared.data;
   data[0] = a;
   data[nwords] = b;
   ck_assert_int_lt(n_fake_sigs, ARRAY_LEN(fake_sigs));
   fake_sigs[n_fake_sigs] = s;
   return n_fake_sigs++;
}

#define SIG_X(w) fake_sig((w), (w) >= 64 ? ~UINT64_C(0) : ((UINT64_C(1) << (w)) - 1), \
                          (w) >= 64 ? ~UINT64_C(0) : ((UINT64_C(1) << (w)) - 1))

static int32_t tchunk(void *aux, svsim_inst_ctx_t *ctx, uint32_t local,
                      uint32_t mode)
{
   tmod_t *tm = aux;
   ck_assert_int_lt(local, MAX_TCONES);
   ck_assert_ptr_nonnull(tm->fns[local]);
   return (*tm->fns[local])(tm, ctx, mode);
}

typedef struct {
   svsim_cone_kind_t kind;
   uint32_t          flags;
   uint32_t          reads[4];
   uint32_t          nreads;
   uint32_t          writes[2];
   uint32_t          nwrites;
   int               edge;     // FF: index into edges[]
   tcone_fn_t        fn;
} tcone_t;

typedef struct {
   uint32_t          net;
   svsim_edge_kind_t edge;
   bool              async;
} tedge_t;

static tmod_t *tmod_new(rt_svsim_mgr_t *mgr, const char *name,
                        const tnet_t *nets, uint32_t nnets,
                        const tedge_t *edges, uint32_t nedges,
                        const tcone_t *cones, uint32_t ncones)
{
   tmod_t *tm = xcalloc(sizeof(tmod_t));
   svsim_desc_builder_t *b = svsim_desc_builder_new(name);
   for (uint32_t i = 0; i < nnets; i++) {
      if (nets[i].port)
         svsim_desc_add_port_net(b, nets[i].name, nets[i].width, 1,
                                 nets[i].flags, i);
      else
         svsim_desc_add_net(b, nets[i].name, nets[i].width, 1,
                            nets[i].flags, i);
   }
   uint32_t eids[8];
   for (uint32_t i = 0; i < nedges; i++)
      eids[i] = svsim_desc_add_edge(b, edges[i].net, edges[i].edge,
                                    edges[i].async);
   for (uint32_t i = 0; i < ncones; i++) {
      const tcone_t *c = &(cones[i]);
      const uint32_t id = svsim_desc_add_cone(
         b, c->kind, c->flags, 0, i, c->reads, c->nreads, c->writes,
         c->nwrites, c->kind == SVSIM_CONE_FF ? eids[c->edge] : SVSIM_NONE,
         i);
      // An FF cone reading the net of an async group belongs to it, as
      // the lowering records for always_ff @(posedge clk or negedge rst)
      for (uint32_t e = 0; c->kind == SVSIM_CONE_FF && e < nedges; e++) {
         for (uint32_t r = 0; edges[e].async && r < c->nreads; r++) {
            if (c->reads[r] == edges[e].net)
               svsim_desc_set_async_edge(b, id, eids[e]);
         }
      }
      tm->fns[i] = c->fn;
   }
   svsim_desc_set_shadow_words(b, 3 * ncones);
   size_t size;
   tm->blob = svsim_desc_finish(b, &size);
   svsim_desc_builder_free(b);

   tm->mod = rt_svsim_add_module(mgr, tm->blob, size);
   tm->d = rt_svsim_module_desc(tm->mod);
   tm->nnets = nnets;
   rt_svsim_module_set_chunk(tm->mod, 0, tchunk, tm);
   return tm;
}

typedef struct {
   svsim_inst_ctx_t ctx;
   uint64_t        *slots[MAX_TNETS];
} tinst_t;

static tinst_t *tinst_new(rt_svsim_mgr_t *mgr, tmod_t *tm, const tnet_t *nets,
                          const int *sigs)
{
   tinst_t *ti = xcalloc(sizeof(tinst_t));
   sig_shared_t *ss[MAX_TNETS];
   for (uint32_t i = 0; i < tm->nnets; i++) {
      const int si = sigs != NULL ? sigs[i] : nets[i].sig;
      ss[i] = si >= 0 ? &(fake_sigs[si]->shared) : NULL;
   }
   rt_svsim_add_instance(mgr, tm->mod, &(ti->ctx), ss, NULL, ti->slots);
   return ti;
}

// Value access for the cone functions
static uint64_t *tn_a(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t k)
{
   const svsim_net_desc_t *nd = &(tm->d->nets[k]);
   return (nd->flags & SVSIM_NET_PORT)
      ? ctx->slots[nd->offset] : ctx->a_base + nd->offset;
}

static uint64_t *tn_b(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t k)
{
   return (uint64_t *)((char *)tn_a(tm, ctx, k) + ctx->plane_delta);
}

static uint64_t tmask(tmod_t *tm, uint32_t k)
{
   const uint32_t w = tm->d->nets[k].width;
   return w >= 64 ? ~UINT64_C(0) : (UINT64_C(1) << w) - 1;
}

static bool tget(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t k, uint64_t *v)
{
   // False if the value has unknown bits
   *v = tn_a(tm, ctx, k)[0];
   return tn_b(tm, ctx, k)[0] == 0;
}

static void tset(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t k, uint64_t a,
                 uint64_t b)
{
   const uint64_t m = tmask(tm, k);
   uint64_t *pa = tn_a(tm, ctx, k), *pb = tn_b(tm, ctx, k);
   if (pa[0] != (a & m) || pb[0] != (b & m)) {
      pa[0] = a & m;
      pb[0] = b & m;
      rt_svsim_mark(ctx, k);
   }
}

static void tset_val(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t k,
                     uint64_t v, bool known)
{
   if (known)
      tset(tm, ctx, k, v, 0);
   else
      tset(tm, ctx, k, ~UINT64_C(0), ~UINT64_C(0));
}

// FF shadow: slot s holds (a, written) in plane A and b in plane B
static void tff_sample(svsim_inst_ctx_t *ctx, uint32_t s, uint64_t a,
                       uint64_t b, uint32_t shadow_words)
{
   ctx->shadow[3 * s] = a;
   ctx->shadow[3 * s + 1] = 1;
   ctx->shadow[shadow_words + 3 * s] = b;
}

static void tff_commit(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t s,
                       uint32_t k)
{
   const uint32_t sw = tm->d->hdr->shadow_words;
   if (ctx->shadow[3 * s + 1]) {
      ctx->shadow[3 * s + 1] = 0;
      tset(tm, ctx, k, ctx->shadow[3 * s], ctx->shadow[sw + 3 * s]);
   }
}

static void tk_init(tkernel_t *k)
{
   memset(k, 0, sizeof(tkernel_t));
   k->mgr = rt_svsim_mgr_new(NULL, &tk_ops, k);
   k->stop_delta = 1000;
   k->slot = -1;
   tk = k;
   n_fake_sigs = 0;
}

static void tk_stim(tkernel_t *k, int64_t t, int delta, stim_kind_t kind,
                    uint32_t net, uint64_t a, uint64_t b)
{
   ck_assert_int_lt(k->nstim, MAX_STIM);
   k->stim[k->nstim++] = (tstim_t){ t, delta, kind, net, a, b, false };
}

static void tk_apply(tkernel_t *k, stim_kind_t kind)
{
   for (unsigned i = 0; i < k->nstim; i++) {
      tstim_t *s = &(k->stim[i]);
      if (s->done || s->kind != kind || s->t != k->now)
         continue;
      if (kind != ST_NBA && s->delta != k->delta)
         continue;
      s->done = true;
      uint64_t a[2] = { s->a, 0 }, b[2] = { s->b, 0 };
      rt_svsim_ingress(k->mgr, s->net, a, b, kind != ST_UPDATE);
   }
}

static void tk_reset(tkernel_t *k)
{
   // Initial kernel copies: the fake signal values
   rt_svsim_reset(NULL, k->mgr);
   for (uint32_t g = 0; g < 64; g++)
      k->kcopy_valid[g] = false;
   k->in_reset = true;
   for (unsigned pass = 0; pass < 16; pass++) {
      bool progress = false;
      ck_assert(rt_svsim_eval_reset(NULL, k->mgr, pass == 0, &progress));
      if (!progress)
         break;
   }
   k->in_reset = false;
   rt_svsim_mark_reset_edges(k->mgr);
}

static bool tk_cycle(tkernel_t *k)
{
   rt_svsim_mgr_t *mgr = k->mgr;
   const bool is_delta = k->next_is_delta;
   k->next_is_delta = false;
   if (is_delta)
      k->delta++;
   else
      k->delta = 0;

   tk_apply(k, ST_UPDATE);

   k->slot = SVSIM_SLOT_UPDATE;
   if (!rt_svsim_eval(NULL, mgr, SVSIM_SLOT_UPDATE))
      return false;
   k->slot = -1;

   tk_apply(k, ST_BLOCKING);

   k->slot = SVSIM_SLOT_PROCESS;
   if (!rt_svsim_eval(NULL, mgr, SVSIM_SLOT_PROCESS))
      return false;
   if (rt_svsim_has_dirty(mgr))
      k->next_is_delta = true;

   if (!k->next_is_delta) {
      k->slot = SVSIM_SLOT_NBA;
      tk_apply(k, ST_NBA);
      if (rt_svsim_has_commits(mgr)) {
         rt_svsim_commit(NULL, mgr);
         if (rt_svsim_has_dirty(mgr))
            k->next_is_delta = true;
      }
   }
   k->slot = -1;

   if (k->next_is_delta && k->delta + 1 >= k->stop_delta) {
      k->limit_hit = true;   // As reached_iteration_limit
      k->limit_t = k->now;
      return false;
   }
   return true;
}

static bool tk_later_delta(tkernel_t *k)
{
   for (unsigned i = 0; i < k->nstim; i++) {
      const tstim_t *st = &(k->stim[i]);
      if (!st->done && st->t == k->now && st->kind != ST_NBA
          && st->delta > k->delta)
         return true;
   }
   return false;
}

static void tk_run(tkernel_t *k, int64_t tmax)
{
   k->now = 0;
   k->next_is_delta = false;
   tk_reset(k);
   for (;;) {
      if (!tk_cycle(k))
         return;
      if (!k->next_is_delta && tk_later_delta(k))
         k->next_is_delta = true;   // A process waits for a later delta
      if (k->next_is_delta)
         continue;
      int64_t next = INT64_MAX;
      for (unsigned i = 0; i < k->nstim; i++) {
         if (!k->stim[i].done && k->stim[i].t > k->now)
            next = MIN(next, k->stim[i].t);
      }
      if (next == INT64_MAX || next > tmax)
         return;
      k->now = next;
   }
}

// "t+d=v" strings of the events of net g, for comparison
static const char *tk_events(tkernel_t *k, uint32_t g)
{
   static char buf[1024];
   char *p = buf;
   *p = '\0';
   for (unsigned i = 0; i < k->nlog; i++) {
      const tlog_t *l = &(k->log[i]);
      if (l->net != g)
         continue;
      if (p != buf)
         *p++ = ' ';
      if (l->delta < 0)
         p += sprintf(p, "init=");
      else
         p += sprintf(p, "%"PRIi64"+%d=", l->t, l->delta);
      if (l->b != 0)
         p += sprintf(p, "x");
      else
         p += sprintf(p, "%"PRIu64, l->a);
   }
   return buf;
}

static uint64_t tk_value(tkernel_t *k, uint32_t g, bool *known)
{
   uint64_t a[4], b[4];
   rt_svsim_net_value(k->mgr, g, a, b);
   if (known != NULL)
      *known = (b[0] == 0);
   return a[0];
}

static void tk_free(tkernel_t *k)
{
   rt_svsim_mgr_free(k->mgr);
   for (unsigned i = 0; i < n_fake_sigs; i++)
      free(fake_sigs[i]);
   n_fake_sigs = 0;
}

#define CONE_FN(name) \
   static int32_t name(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t mode)

////////////////////////////////////////////////////////////////////////////////
// Continuous assignments across a port: latency 0, one global net

enum { S1P_Q, S1P_A, S1P_NNETS };
enum { S1C_PA, S1C_B, S1C_W, S1C_NNETS };

CONE_FN(s1_assign_a)   // assign a = q + 1
{
   (void)mode;
   uint64_t q;
   const bool k = tget(tm, ctx, S1P_Q, &q);
   tset_val(tm, ctx, S1P_A, q + 1, k);
   return SVSIM_OK;
}

CONE_FN(s1_assign_b)   // assign b = pa + 1; assign w = {pa, pa, ...}
{
   (void)mode;
   uint64_t pa;
   const bool k = tget(tm, ctx, S1C_PA, &pa);
   tset_val(tm, ctx, S1C_B, pa + 1, k);
   return SVSIM_OK;
}

START_TEST(test_rt_assign_chain)
{
   tkernel_t k;
   tk_init(&k);

   const int sq = fake_sig(8, 0, 0), sa = SIG_X(8), sb = SIG_X(8);
   const tnet_t pn[] = {
      { "q", 8, SVSIM_NET_INPUT, false, sq },
      { "a", 8, SVSIM_NET_PUB | SVSIM_NET_OUTPUT, false, sa },
   };
   const tcone_t pc[] = {
      { SVSIM_CONE_ASSIGN, 0, { S1P_Q }, 1, { S1P_A }, 1, -1, s1_assign_a },
   };
   const tnet_t cn[] = {
      { "pa", 8, 0, true, sa },
      { "b", 8, SVSIM_NET_PUB | SVSIM_NET_OUTPUT, false, sb },
      { "w", 8, 0, false, -1 },
   };
   const tcone_t cc[] = {
      { SVSIM_CONE_ASSIGN, 0, { S1C_PA }, 1, { S1C_B }, 1, -1, s1_assign_b },
   };

   tmod_t *child = tmod_new(k.mgr, "child", cn, S1C_NNETS, NULL, 0, cc, 1);
   tinst_t *ci = tinst_new(k.mgr, child, cn, NULL);   // Before the parent
   tmod_t *parent = tmod_new(k.mgr, "parent", pn, S1P_NNETS, NULL, 0, pc, 1);
   tinst_t *pi = tinst_new(k.mgr, parent, pn, NULL);

   ck_assert(rt_svsim_finish_now(k.mgr));

   // The port net is the global net of its actual and reaches its words
   // through the port slot
   const uint32_t gq = rt_svsim_net_id(&(pi->ctx), S1P_Q);
   const uint32_t ga = rt_svsim_net_id(&(pi->ctx), S1P_A);
   const uint32_t gb = rt_svsim_net_id(&(ci->ctx), S1C_B);
   ck_assert_int_eq(rt_svsim_net_id(&(ci->ctx), S1C_PA), ga);
   ck_assert_ptr_eq(ci->slots[0], pi->ctx.a_base + 1);
   ck_assert_int_eq(pi->ctx.plane_delta, ci->ctx.plane_delta);

   // Level order: the parent's assignment before the child's although
   // the child registered first
   ck_assert_int_lt(rt_svsim_cone_rank(k.mgr, &(pi->ctx), 0),
                    rt_svsim_cone_rank(k.mgr, &(ci->ctx), 0));

   tk_stim(&k, 10, 1, ST_UPDATE, gq, 5, 0);
   tk_stim(&k, 20, 1, ST_UPDATE, gq, 0, 1);   // z
   tk_run(&k, 100);

   // Time zero: the first values are set in the reset passes (the kernel
   // gives them an event when the simulation starts); then the same delta
   // as the input change, through the port, in one settle
   ck_assert_str_eq(tk_events(&k, ga), "init=1 10+1=6 20+1=x");
   ck_assert_str_eq(tk_events(&k, gb), "init=2 10+1=7 20+1=x");
   ck_assert(!k.limit_hit);

   tk_free(&k);
   free(ci);
   free(pi);
   free(child->blob);
   free(child);
   free(parent->blob);
   free(parent);
}
END_TEST
#define TFREE_MOD(tm) do { free((tm)->blob); free(tm); } while (0)

////////////////////////////////////////////////////////////////////////////////
// Combinational processes: one delta per changing stage (K0 m1, c1)

enum { S2_Q, S2_S1, S2_S2, S2_E, S2_NNETS };

CONE_FN(s2_s1)   // always @* s1 = q + 1
{
   (void)mode;
   uint64_t v;
   const bool k = tget(tm, ctx, S2_Q, &v);
   tset_val(tm, ctx, S2_S1, v + 1, k);
   return SVSIM_OK;
}

CONE_FN(s2_s2)   // always_comb s2 = s1 + 1
{
   uint64_t v;
   const bool k = tget(tm, ctx, S2_S1, &v);
   ck_assert(mode == SVSIM_MODE_EXACT || mode == SVSIM_MODE_RESET);
   tset_val(tm, ctx, S2_S2, v + 1, k);
   return SVSIM_OK;
}

CONE_FN(s2_e)   // assign e = s2 + 1
{
   (void)mode;
   uint64_t v;
   const bool k = tget(tm, ctx, S2_S2, &v);
   tset_val(tm, ctx, S2_E, v + 1, k);
   return SVSIM_OK;
}

START_TEST(test_rt_comb_latency)
{
   tkernel_t k;
   tk_init(&k);

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "q", 8, SVSIM_NET_INPUT, false, fake_sig(8, 0, 0) },
      { "s1", 8, pub, false, SIG_X(8) },
      { "s2", 8, pub, false, SIG_X(8) },
      { "e", 8, pub, false, SIG_X(8) },
   };
   // Registered in reverse order: the level order must not depend on it
   const tcone_t c[] = {
      { SVSIM_CONE_ASSIGN, 0, { S2_S2 }, 1, { S2_E }, 1, -1, s2_e },
      { SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, { S2_S1 }, 1, { S2_S2 }, 1, -1,
        s2_s2 },
      { SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, { S2_Q }, 1, { S2_S1 }, 1, -1,
        s2_s1 },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S2_NNETS, NULL, 0, c, 3);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gq = rt_svsim_net_id(&(ti->ctx), S2_Q);
   tk_stim(&k, 10, 1, ST_UPDATE, gq, 4, 0);
   tk_stim(&k, 20, 1, ST_UPDATE, gq, 4, 0);   // No change: no delta
   tk_stim(&k, 30, 3, ST_UPDATE, gq, 9, 0);
   tk_run(&k, 100);

   // always @* does not run at time zero; always_comb runs in the reset
   // passes (s1 still x: no change); processes and assignments settle in
   // level order in the slot of the change (per-time-step equivalence)
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S2_S1)),
                    "10+1=5 30+3=10");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S2_S2)),
                    "10+1=6 30+3=11");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S2_E)),
                    "10+1=7 30+3=12");

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Flip-flops: NBA region after an empty active region (K0 g1, g2)

enum { S3_CLK, S3_EN, S3_D, S3_GC, S3_GA, S3_Q1, S3_Q2, S3_Q3, S3_NNETS };

CONE_FN(s3_gc)   // always_comb gclk_c = clk & en
{
   (void)mode;
   uint64_t c, e;
   const bool k = tget(tm, ctx, S3_CLK, &c) & tget(tm, ctx, S3_EN, &e);
   tset_val(tm, ctx, S3_GC, c & e, k);
   return SVSIM_OK;
}

CONE_FN(s3_ga)   // assign gclk_a = clk & en
{
   (void)mode;
   uint64_t c, e;
   const bool k = tget(tm, ctx, S3_CLK, &c) & tget(tm, ctx, S3_EN, &e);
   tset_val(tm, ctx, S3_GA, c & e, k);
   return SVSIM_OK;
}

static int32_t s3_ff(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t mode,
                     uint32_t slot, uint32_t src, uint32_t add, uint32_t dst)
{
   if (mode == SVSIM_MODE_COMMIT) {
      tff_commit(tm, ctx, slot, dst);
      return SVSIM_OK;
   }
   ck_assert_int_eq(mode, SVSIM_MODE_SAMPLE);
   uint64_t v;
   if (tget(tm, ctx, src, &v))
      tff_sample(ctx, slot, (v + add) & 0xff, 0, tm->d->hdr->shadow_words);
   else
      tff_sample(ctx, slot, 0xff, 0xff, tm->d->hdr->shadow_words);
   return SVSIM_OK;
}

CONE_FN(s3_ff1) { return s3_ff(tm, ctx, mode, 0, S3_D, 0, S3_Q1); }
CONE_FN(s3_ff2) { return s3_ff(tm, ctx, mode, 1, S3_D, 1, S3_Q2); }
CONE_FN(s3_ff3) { return s3_ff(tm, ctx, mode, 2, S3_Q1, 0, S3_Q3); }

static void s3_run(bool with_comb_gate, const char *q1, const char *q2,
                   const char *q3)
{
   tkernel_t k;
   tk_init(&k);

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "en", 1, SVSIM_NET_INPUT, false, fake_sig(1, 1, 0) },
      { "d", 8, SVSIM_NET_INPUT, false, fake_sig(8, 3, 0) },
      { "gclk_c", 1, 0, false, -1 },
      { "gclk_a", 1, 0, false, -1 },
      { "q1", 8, pub, false, fake_sig(8, 0, 0) },
      { "q2", 8, pub, false, SIG_X(8) },
      { "q3", 8, pub, false, SIG_X(8) },
   };
   const tedge_t e[] = {
      { S3_CLK, SVSIM_EDGE_POS, false },
      { S3_GC, SVSIM_EDGE_POS, false },
      { S3_GA, SVSIM_EDGE_POS, false },
   };
   const uint32_t gate_edge = with_comb_gate ? 1 : 2;
   const tcone_t c[] = {
      { SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, { S3_CLK, S3_EN }, 2,
        { S3_GC }, 1, -1, s3_gc },
      { SVSIM_CONE_ASSIGN, 0, { S3_CLK, S3_EN }, 2, { S3_GA }, 1, -1, s3_ga },
      { SVSIM_CONE_FF, 0, { S3_D }, 1, { S3_Q1 }, 1, 0, s3_ff1 },
      { SVSIM_CONE_FF, 0, { S3_D }, 1, { S3_Q2 }, 1, gate_edge, s3_ff2 },
      { SVSIM_CONE_FF, 0, { S3_Q1 }, 1, { S3_Q3 }, 1, gate_edge, s3_ff3 },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S3_NNETS, e, 3, c, 5);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gclk = rt_svsim_net_id(&(ti->ctx), S3_CLK);
   const uint32_t gd = rt_svsim_net_id(&(ti->ctx), S3_D);
   tk_stim(&k, 10, 1, ST_UPDATE, gclk, 1, 0);
   tk_stim(&k, 15, 1, ST_UPDATE, gclk, 0, 0);
   tk_stim(&k, 18, 0, ST_NBA, gd, 7, 0);
   tk_stim(&k, 20, 1, ST_UPDATE, gclk, 1, 0);
   tk_run(&k, 100);

   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S3_Q1)), q1);
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S3_Q2)), q2);
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S3_Q3)), q3);

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}

START_TEST(test_rt_ff_delta)
{
   // Gate by a continuous assignment: every FF samples in the delta of
   // the clock edge (d0 = T+1), register outputs at d0+1; q3 samples the
   // old q1 (same-step sampling)
   s3_run(false, "10+2=3 20+2=7", "10+2=4 20+2=8", "10+2=0 20+2=3");

   // Gate by a combinational process: it settles in level order with the
   // assignment in the same slot (per-time-step equivalence), so the
   // gated FFs sample in the same delta cycle
   s3_run(true, "10+2=3 20+2=7", "10+2=4 20+2=8", "10+2=0 20+2=3");
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Armed flip-flop skipping: an FF cone runs on its edge only when a net
// it reads changed since its last sample

static void s3_arm_run(bool arm, uint64_t runs, uint64_t skips)
{
   if (!arm)
      setenv("NVC_SVSIM_ARM", "0", 1);
   tkernel_t k;
   tk_init(&k);
   unsetenv("NVC_SVSIM_ARM");

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "en", 1, SVSIM_NET_INPUT, false, fake_sig(1, 1, 0) },
      { "d", 8, SVSIM_NET_INPUT, false, fake_sig(8, 3, 0) },
      { "gclk_c", 1, 0, false, -1 },
      { "gclk_a", 1, 0, false, -1 },
      { "q1", 8, pub, false, fake_sig(8, 0, 0) },
      { "q2", 8, pub, false, SIG_X(8) },
      { "q3", 8, pub, false, SIG_X(8) },
   };
   const tedge_t e[] = { { S3_CLK, SVSIM_EDGE_POS, false } };
   // The comb cones only size the FF shadow (slot 2 of s3_ff3)
   const tcone_t c[] = {
      { SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, { S3_CLK, S3_EN }, 2,
        { S3_GC }, 1, -1, s3_gc },
      { SVSIM_CONE_ASSIGN, 0, { S3_CLK, S3_EN }, 2, { S3_GA }, 1, -1, s3_ga },
      { SVSIM_CONE_FF, 0, { S3_D }, 1, { S3_Q1 }, 1, 0, s3_ff1 },
      { SVSIM_CONE_FF, 0, { S3_Q1 }, 1, { S3_Q3 }, 1, 0, s3_ff3 },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S3_NNETS, e, 1, c, 4);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gclk = rt_svsim_net_id(&(ti->ctx), S3_CLK);
   const uint32_t gd = rt_svsim_net_id(&(ti->ctx), S3_D);
   for (int t = 10; t <= 40; t += 10) {
      tk_stim(&k, t, 1, ST_UPDATE, gclk, 1, 0);
      tk_stim(&k, t + 5, 1, ST_UPDATE, gclk, 0, 0);
   }
   tk_stim(&k, 25, 0, ST_NBA, gd, 7, 0);
   tk_run(&k, 100);

   // Same values with and without skipping
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S3_Q1)),
                    "10+2=3 30+2=7");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S3_Q3)),
                    "10+2=0 20+2=3 40+2=7");

   rt_svsim_stats_t st;
   rt_svsim_get_stats(k.mgr, &st);
   ck_assert_int_eq(st.ff_runs, runs);
   ck_assert_int_eq(st.ff_skips, skips);

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}

START_TEST(test_rt_ff_arm)
{
   // Both cones run on the first edge; then q1 only after d changed
   // (30), q3 only after q1 changed (20, 40)
   s3_arm_run(true, 5, 3);

   // NVC_SVSIM_ARM=0: every cone on every edge
   s3_arm_run(false, 8, 0);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Clock divider and a copy of the derived clock (K0 p1)

enum { S4_CLK, S4_D, S4_DIV, S4_DIVC, S4_Q2, S4_Q3, S4_NNETS };

CONE_FN(s4_div)
{
   if (mode == SVSIM_MODE_COMMIT) {
      tff_commit(tm, ctx, 0, S4_DIV);
      return SVSIM_OK;
   }
   uint64_t v;
   const bool k = tget(tm, ctx, S4_DIV, &v);
   tff_sample(ctx, 0, k ? !v : 1, k ? 0 : 1, tm->d->hdr->shadow_words);
   return SVSIM_OK;
}

CONE_FN(s4_copy)
{
   (void)mode;
   tset(tm, ctx, S4_DIVC, tn_a(tm, ctx, S4_DIV)[0], tn_b(tm, ctx, S4_DIV)[0]);
   return SVSIM_OK;
}

CONE_FN(s4_q2) { return s3_ff(tm, ctx, mode, 1, S4_D, 0, S4_Q2); }
CONE_FN(s4_q3) { return s3_ff(tm, ctx, mode, 2, S4_D, 0, S4_Q3); }

START_TEST(test_rt_divider)
{
   tkernel_t k;
   tk_init(&k);

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "d", 8, SVSIM_NET_INPUT, false, fake_sig(8, 3, 0) },
      { "div", 1, pub, false, fake_sig(1, 0, 0) },
      { "divc", 1, 0, false, -1 },
      { "q2", 8, pub, false, SIG_X(8) },
      { "q3", 8, pub, false, SIG_X(8) },
   };
   const tedge_t e[] = {
      { S4_CLK, SVSIM_EDGE_POS, false },
      { S4_DIV, SVSIM_EDGE_POS, false },
      { S4_DIVC, SVSIM_EDGE_POS, false },
   };
   const tcone_t c[] = {
      { SVSIM_CONE_FF, 0, { S4_DIV }, 1, { S4_DIV }, 1, 0, s4_div },
      { SVSIM_CONE_ASSIGN, 0, { S4_DIV }, 1, { S4_DIVC }, 1, -1, s4_copy },
      { SVSIM_CONE_FF, 0, { S4_D }, 1, { S4_Q2 }, 1, 1, s4_q2 },
      { SVSIM_CONE_FF, 0, { S4_D }, 1, { S4_Q3 }, 1, 2, s4_q3 },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S4_NNETS, e, 3, c, 4);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gclk = rt_svsim_net_id(&(ti->ctx), S4_CLK);
   tk_stim(&k, 10, 1, ST_UPDATE, gclk, 1, 0);
   tk_stim(&k, 15, 1, ST_UPDATE, gclk, 0, 0);
   tk_stim(&k, 20, 1, ST_UPDATE, gclk, 1, 0);
   tk_run(&k, 100);

   // The copy of the divided clock (latency 0) clocks q3 in the same
   // delta as q2
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S4_DIV)),
                    "10+2=1 20+2=0");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S4_Q2)),
                    "10+3=3");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S4_Q3)),
                    "10+3=3");

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Edges with unknown values (IEEE 1800-2017 table 9-2), async reset group

enum { S5_CLK, S5_RST, S5_P, S5_N, S5_A, S5_R, S5_NNETS };

static int32_t s5_count(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t mode,
                        uint32_t slot, uint32_t dst)
{
   if (mode == SVSIM_MODE_COMMIT) {
      tff_commit(tm, ctx, slot, dst);
      return SVSIM_OK;
   }
   uint64_t v;
   ck_assert(tget(tm, ctx, dst, &v));
   tff_sample(ctx, slot, v + 1, 0, tm->d->hdr->shadow_words);
   return SVSIM_OK;
}

CONE_FN(s5_p) { return s5_count(tm, ctx, mode, 0, S5_P); }
CONE_FN(s5_n) { return s5_count(tm, ctx, mode, 1, S5_N); }
CONE_FN(s5_a) { return s5_count(tm, ctx, mode, 2, S5_A); }
CONE_FN(s5_r) { return s5_count(tm, ctx, mode, 3, S5_R); }

START_TEST(test_rt_x_edges)
{
   tkernel_t k;
   tk_init(&k);

   const tnet_t n[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "rst_n", 1, SVSIM_NET_INPUT, false, fake_sig(1, 1, 0) },
      { "p", 8, 0, false, fake_sig(8, 0, 0) },
      { "n", 8, 0, false, fake_sig(8, 0, 0) },
      { "a", 8, 0, false, fake_sig(8, 0, 0) },
      { "r", 8, 0, false, fake_sig(8, 0, 0) },
   };
   const tedge_t e[] = {
      { S5_CLK, SVSIM_EDGE_POS, false },
      { S5_CLK, SVSIM_EDGE_NEG, false },
      { S5_CLK, SVSIM_EDGE_ANY, false },
      { S5_RST, SVSIM_EDGE_NEG, true },
   };
   const tcone_t c[] = {
      { SVSIM_CONE_FF, 0, { S5_P }, 1, { S5_P }, 1, 0, s5_p },
      { SVSIM_CONE_FF, 0, { S5_N }, 1, { S5_N }, 1, 1, s5_n },
      { SVSIM_CONE_FF, 0, { S5_A }, 1, { S5_A }, 1, 2, s5_a },
      // always_ff @(posedge clk or negedge rst_n): one sample per delta
      // even when both edges arrive together
      { SVSIM_CONE_FF, 0, { S5_R, S5_RST }, 2, { S5_R }, 1, 0, s5_r },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S5_NNETS, e, 4, c, 4);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gclk = rt_svsim_net_id(&(ti->ctx), S5_CLK);
   const uint32_t grst = rt_svsim_net_id(&(ti->ctx), S5_RST);
   // 0 -> 1 -> x -> 1 -> z -> 0 -> x -> z -> 1
   tk_stim(&k, 10, 1, ST_UPDATE, gclk, 1, 0);   // pos
   tk_stim(&k, 20, 1, ST_UPDATE, gclk, 1, 1);   // neg
   tk_stim(&k, 30, 1, ST_UPDATE, gclk, 1, 0);   // pos
   tk_stim(&k, 40, 1, ST_UPDATE, gclk, 0, 1);   // neg
   tk_stim(&k, 50, 1, ST_UPDATE, gclk, 0, 0);   // neg
   tk_stim(&k, 60, 1, ST_UPDATE, gclk, 1, 1);   // pos
   tk_stim(&k, 70, 1, ST_UPDATE, gclk, 0, 1);   // neither
   tk_stim(&k, 80, 1, ST_UPDATE, gclk, 1, 0);   // pos
   tk_stim(&k, 85, 1, ST_UPDATE, grst, 0, 0);   // async group
   tk_stim(&k, 90, 1, ST_UPDATE, gclk, 0, 0);   // neg
   tk_stim(&k, 95, 1, ST_UPDATE, grst, 1, 0);
   tk_stim(&k, 100, 1, ST_UPDATE, gclk, 1, 0);  // pos, together with
   tk_stim(&k, 100, 1, ST_UPDATE, grst, 0, 0);  // the reset edge
   tk_run(&k, 200);

   bool known;
   ck_assert_int_eq(tk_value(&k, rt_svsim_net_id(&(ti->ctx), S5_P), &known),
                    5);
   ck_assert(known);
   ck_assert_int_eq(tk_value(&k, rt_svsim_net_id(&(ti->ctx), S5_N), NULL), 4);
   ck_assert_int_eq(tk_value(&k, rt_svsim_net_id(&(ti->ctx), S5_A), NULL),
                    10);
   // posedge clk: 10 30 60 80 100; negedge rst_n: 85 (100 is one sample)
   ck_assert_int_eq(tk_value(&k, rt_svsim_net_id(&(ti->ctx), S5_R), NULL), 6);

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Oscillation: delta cycle limit for a cycle of continuous assignments
// across instances (passes) and of processes (delta cycles); a false
// cycle at net granularity settles

enum { S6_EN, S6_IN, S6_OUT, S6_NNETS };

CONE_FN(s6_inv)   // out = en ? ~in : 0
{
   (void)mode;
   uint64_t en, in;
   const bool k = tget(tm, ctx, S6_EN, &en) & tget(tm, ctx, S6_IN, &in);
   tset_val(tm, ctx, S6_OUT, en ? !in : 0, k);
   return SVSIM_OK;
}

CONE_FN(s6_buf)   // out = in
{
   (void)mode;
   tset(tm, ctx, S6_OUT, tn_a(tm, ctx, S6_IN)[0], tn_b(tm, ctx, S6_IN)[0]);
   return SVSIM_OK;
}

static void s6_run(svsim_cone_kind_t kind, int stop, bool *hit,
                   int64_t *when, int *delta)
{
   tkernel_t k;
   tk_init(&k);
   k.stop_delta = stop;

   const int sen = fake_sig(1, 0, 0), sx = fake_sig(1, 0, 0),
      sy = fake_sig(1, 0, 0);
   // Instance 1: x = en ? ~y : 0; instance 2: y = x
   const tnet_t n1[] = {
      { "en", 1, SVSIM_NET_INPUT, false, sen },
      { "in", 1, 0, true, sy },
      { "out", 1, 0, false, sx },
   };
   const tnet_t n2[] = {
      { "en", 1, SVSIM_NET_INPUT, true, sen },
      { "in", 1, 0, true, sx },
      { "out", 1, 0, false, sy },
   };
   const uint32_t flags = kind == SVSIM_CONE_COMB ? SVSIM_CF_RESET_RUN : 0;
   const tcone_t c1[] = {
      { kind, flags, { S6_EN, S6_IN }, 2, { S6_OUT }, 1, -1, s6_inv },
   };
   const tcone_t c2[] = {
      { kind, flags, { S6_IN }, 1, { S6_OUT }, 1, -1, s6_buf },
   };
   tmod_t *m1 = tmod_new(k.mgr, "inv", n1, S6_NNETS, NULL, 0, c1, 1);
   tmod_t *m2 = tmod_new(k.mgr, "buf", n2, S6_NNETS, NULL, 0, c2, 1);
   tinst_t *i1 = tinst_new(k.mgr, m1, n1, NULL);
   tinst_t *i2 = tinst_new(k.mgr, m2, n2, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   tk_stim(&k, 10, 1, ST_UPDATE, rt_svsim_net_id(&(i1->ctx), S6_EN), 1, 0);
   tk_run(&k, 100);

   *hit = k.limit_hit;
   *when = k.limit_t;
   *delta = k.delta;

   tk_free(&k);
   free(i1);
   free(i2);
   TFREE_MOD(m1);
   TFREE_MOD(m2);
}

enum { S7_I, S7_V, S7_NNETS };

CONE_FN(s7_lo)   // assign v[0] = i
{
   (void)mode;
   uint64_t *a = tn_a(tm, ctx, S7_V), *b = tn_b(tm, ctx, S7_V);
   tset(tm, ctx, S7_V, (a[0] & ~1) | (tn_a(tm, ctx, S7_I)[0] & 1),
        (b[0] & ~1) | (tn_b(tm, ctx, S7_I)[0] & 1));
   return SVSIM_OK;
}

CONE_FN(s7_hi)   // assign v[1] = v[0]
{
   (void)mode;
   uint64_t *a = tn_a(tm, ctx, S7_V), *b = tn_b(tm, ctx, S7_V);
   tset(tm, ctx, S7_V, (a[0] & 1) | ((a[0] & 1) << 1),
        (b[0] & 1) | ((b[0] & 1) << 1));
   return SVSIM_OK;
}

START_TEST(test_rt_oscillation)
{
   bool hit;
   int64_t when;
   int delta;

   s6_run(SVSIM_CONE_ASSIGN, 100, &hit, &when, &delta);
   ck_assert(hit);
   ck_assert_int_eq(when, 10);
   ck_assert_int_eq(delta, 100);

   // A loop through a process settles like one of assignments
   s6_run(SVSIM_CONE_COMB, 50, &hit, &when, &delta);
   ck_assert(hit);
   ck_assert_int_eq(when, 10);
   ck_assert_int_eq(delta, 50);

   // v[1] = v[0] reads the net it writes: a cycle at net granularity
   // that settles after one more pass
   tkernel_t k;
   tk_init(&k);
   k.stop_delta = 10;
   const tnet_t n[] = {
      { "i", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "v", 2, SVSIM_NET_PUB, false, fake_sig(2, 0, 0) },
   };
   const tcone_t c[] = {
      { SVSIM_CONE_ASSIGN, 0, { S7_V }, 1, { S7_V }, 1, -1, s7_hi },
      { SVSIM_CONE_ASSIGN, 0, { S7_I, S7_V }, 2, { S7_V }, 1, -1, s7_lo },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S7_NNETS, NULL, 0, c, 2);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));
   tk_stim(&k, 10, 1, ST_UPDATE, rt_svsim_net_id(&(ti->ctx), S7_I), 1, 0);
   tk_run(&k, 100);
   ck_assert(!k.limit_hit);
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S7_V)),
                    "10+1=3");
   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Inputs written by a process (blocking) and in the NBA region (K0 n1)

enum { S8_B, S8_F, S8_XB, S8_CB, S8_NNETS };

CONE_FN(s8_xb)   // assign xb = b ^ f
{
   (void)mode;
   uint64_t b, f;
   const bool k = tget(tm, ctx, S8_B, &b) & tget(tm, ctx, S8_F, &f);
   tset_val(tm, ctx, S8_XB, b ^ f, k);
   return SVSIM_OK;
}

CONE_FN(s8_cb)   // always_comb cb = b + 1
{
   (void)mode;
   uint64_t b;
   const bool k = tget(tm, ctx, S8_B, &b);
   tset_val(tm, ctx, S8_CB, b + 1, k);
   return SVSIM_OK;
}

START_TEST(test_rt_ingress)
{
   tkernel_t k;
   tk_init(&k);

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "b", 8, SVSIM_NET_INPUT, false, fake_sig(8, 0, 0) },
      { "f", 8, 0, false, fake_sig(8, 0, 0) },
      { "xb", 8, pub, false, fake_sig(8, 0, 0) },
      { "cb", 8, pub, false, fake_sig(8, 1, 0) },
   };
   const tcone_t c[] = {
      { SVSIM_CONE_ASSIGN, 0, { S8_B, S8_F }, 2, { S8_XB }, 1, -1, s8_xb },
      { SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, { S8_B }, 1, { S8_CB }, 1, -1,
        s8_cb },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S8_NNETS, NULL, 0, c, 2);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gb = rt_svsim_net_id(&(ti->ctx), S8_B);
   tk_stim(&k, 10, 0, ST_BLOCKING, gb, 1, 0);   // b = 1 at 10+0
   tk_stim(&k, 20, 0, ST_NBA, gb, 2, 0);        // b <= 2 at 20+0
   tk_run(&k, 100);

   // Blocking write at T+0: assignment output at T+1 (with the input),
   // the process output at T+2; NBA at T+0: T+1 and T+2 again, and the
   // change in the NBA region asked the kernel for a delta cycle
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S8_XB)),
                    "10+1=1 20+1=2");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S8_CB)),
                    "10+1=2 20+1=3");
   ck_assert_int_eq(k.requests, 1);

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Blocking ingress at a clock edge: flip-flops sampling in that delta see the
// old value while combinational cones settle in the same slot, and the next
// clock edge sees the new value (armed after sample)

enum { S8B_CLK, S8B_D, S8B_W, S8B_Q, S8B_NNETS };

CONE_FN(s8b_w)
{
   (void)mode;
   uint64_t v;
   bool k = tget(tm, ctx, S8B_D, &v);
   tset_val(tm, ctx, S8B_W, (v ^ 0xf) & 0xff, k);
   return SVSIM_OK;
}

CONE_FN(s8b_q)
{
   if (mode == SVSIM_MODE_SAMPLE) {
      uint64_t v;
      bool k = tget(tm, ctx, S8B_W, &v);
      ctx->shadow[0] = v;
      ctx->shadow[1] = k ? 0 : 1;
   }
   else
      tset_val(tm, ctx, S8B_Q, ctx->shadow[0], ctx->shadow[1] == 0);
   return SVSIM_OK;
}

START_TEST(test_rt_blocking_edge)
{
   tkernel_t k;
   tk_init(&k);

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "d", 8, SVSIM_NET_INPUT, false, fake_sig(8, 1, 0) },
      { "w", 8, pub, false, SIG_X(8) },
      { "q", 8, pub, false, fake_sig(8, 0, 0) },
   };
   const tedge_t e[] = { { S8B_CLK, SVSIM_EDGE_POS, false } };
   const tcone_t c[] = {
      { SVSIM_CONE_ASSIGN, 0, { S8B_D }, 1, { S8B_W }, 1, -1, s8b_w },
      { SVSIM_CONE_FF, 0, { S8B_W }, 1, { S8B_Q }, 1, 0, s8b_q },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S8B_NNETS, e, 1, c, 2);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t gclk = rt_svsim_net_id(&(ti->ctx), S8B_CLK);
   const uint32_t gd = rt_svsim_net_id(&(ti->ctx), S8B_D);
   // At t=10 delta 0: clk rises in update phase, blocking write updates d=2
   // in the same delta.  The FF must sample old w (1^0xf = 0xe = 14) while
   // comb w updates to 2^0xf = 0xd = 13 in the same time step.  At t=20 the
   // FF samples 13 (proving the deferred write armed it after the t=10 sample).
   tk_stim(&k, 10, 0, ST_UPDATE, gclk, 1, 0);
   tk_stim(&k, 10, 0, ST_BLOCKING, gd, 2, 0);
   tk_stim(&k, 15, 0, ST_UPDATE, gclk, 0, 0);
   tk_stim(&k, 20, 0, ST_UPDATE, gclk, 1, 0);
   tk_run(&k, 100);

   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S8B_W)),
                    "init=14 10+1=13");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S8B_Q)),
                    "10+2=14 20+1=13");

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Time zero (K0 rule 5): assignment outputs of initialised inputs are
// events at 0+1, always_comb outputs computed at time zero are not, always
// @* waits for a first event, a process behind an assignment output at 0+2

enum { S9_A, S9_XA, S9_CA, S9_WA, S9_CR, S9_NNETS };

CONE_FN(s9_xa) { (void)mode; uint64_t v; bool k = tget(tm, ctx, S9_A, &v);
   tset_val(tm, ctx, S9_XA, v + 1, k); return SVSIM_OK; }
CONE_FN(s9_ca) { (void)mode; uint64_t v; bool k = tget(tm, ctx, S9_A, &v);
   tset_val(tm, ctx, S9_CA, v + 1, k); return SVSIM_OK; }
CONE_FN(s9_wa) { (void)mode; uint64_t v; bool k = tget(tm, ctx, S9_A, &v);
   tset_val(tm, ctx, S9_WA, v + 2, k); return SVSIM_OK; }
CONE_FN(s9_cr) { (void)mode; uint64_t v; bool k = tget(tm, ctx, S9_XA, &v);
   tset_val(tm, ctx, S9_CR, v + 1, k); return SVSIM_OK; }

START_TEST(test_rt_time_zero)
{
   tkernel_t k;
   tk_init(&k);

   const uint32_t pub = SVSIM_NET_PUB | SVSIM_NET_OUTPUT;
   const tnet_t n[] = {
      { "a", 8, SVSIM_NET_INPUT, false, fake_sig(8, 0, 0) },
      { "xa", 8, pub, false, SIG_X(8) },
      { "ca", 8, pub, false, SIG_X(8) },
      { "wa", 8, pub, false, SIG_X(8) },
      { "cr", 8, pub, false, SIG_X(8) },
   };
   const tcone_t c[] = {
      { SVSIM_CONE_ASSIGN, 0, { S9_A }, 1, { S9_XA }, 1, -1, s9_xa },
      { SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, { S9_A }, 1, { S9_CA }, 1, -1,
        s9_ca },
      { SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, { S9_A }, 1, { S9_WA }, 1, -1,
        s9_wa },
      { SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, { S9_XA }, 1, { S9_CR }, 1, -1,
        s9_cr },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S9_NNETS, NULL, 0, c, 4);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   tk_stim(&k, 10, 1, ST_UPDATE, rt_svsim_net_id(&(ti->ctx), S9_A), 5, 0);
   tk_run(&k, 100);

   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S9_XA)),
                    "init=1 10+1=6");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S9_CA)),
                    "init=1 10+1=6");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S9_WA)),
                    "10+1=7");
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S9_CR)),
                    "init=2 10+1=7");

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// A clock written twice by one process in one evaluation (a zero-width
// pulse): each store is an edge, as for a kernel process waiting on it

enum { S10_GO, S10_C, S10_CNT, S10_NNETS };

CONE_FN(s10_pulse)   // always @(go) begin c = 1; c = 0; end
{
   (void)mode;
   tset(tm, ctx, S10_C, 1, 0);
   tset(tm, ctx, S10_C, 0, 0);
   return SVSIM_OK;
}

CONE_FN(s10_cnt) { return s5_count(tm, ctx, mode, 0, S10_CNT); }

START_TEST(test_rt_pulse)
{
   tkernel_t k;
   tk_init(&k);

   const tnet_t n[] = {
      { "go", 1, SVSIM_NET_INPUT, false, fake_sig(1, 0, 0) },
      { "c", 1, 0, false, fake_sig(1, 0, 0) },
      { "cnt", 8, SVSIM_NET_PUB, false, fake_sig(8, 0, 0) },
   };
   const tedge_t e[] = { { S10_C, SVSIM_EDGE_POS, false } };
   const tcone_t c[] = {
      { SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, { S10_GO }, 1, { S10_C }, 1, -1,
        s10_pulse },
      { SVSIM_CONE_FF, 0, { S10_CNT }, 1, { S10_CNT }, 1, 0, s10_cnt },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S10_NNETS, e, 1, c, 2);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   const uint32_t ggo = rt_svsim_net_id(&(ti->ctx), S10_GO);
   tk_stim(&k, 10, 1, ST_UPDATE, ggo, 1, 0);
   tk_stim(&k, 20, 1, ST_UPDATE, ggo, 0, 0);
   tk_run(&k, 100);

   // The process settles at T+1, the FF samples there, commits after it
   ck_assert_str_eq(tk_events(&k, rt_svsim_net_id(&(ti->ctx), S10_CNT)),
                    "10+2=1 20+2=2");

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// Wide nets: a 72-bit port whose actual is a kernel net (storage outside
// any instance block), copied by a continuous assignment

enum { S11_X, S11_Y, S11_NNETS };

CONE_FN(s11_copy)
{
   (void)mode;
   const uint64_t *xa = tn_a(tm, ctx, S11_X), *xb = tn_b(tm, ctx, S11_X);
   uint64_t *ya = tn_a(tm, ctx, S11_Y), *yb = tn_b(tm, ctx, S11_Y);
   if (ya[0] != xa[0] || ya[1] != xa[1] || yb[0] != xb[0] || yb[1] != xb[1]) {
      ya[0] = xa[0];
      ya[1] = xa[1];
      yb[0] = xb[0];
      yb[1] = xb[1];
      rt_svsim_mark(ctx, S11_Y);
   }
   return SVSIM_OK;
}

START_TEST(test_rt_wide)
{
   tkernel_t k;
   tk_init(&k);

   const tnet_t n[] = {
      { "x", 72, SVSIM_NET_INPUT, true, fake_sig(72, 0, 0) },
      { "y", 72, 0, false, -1 },
   };
   const tcone_t c[] = {
      { SVSIM_CONE_ASSIGN, 0, { S11_X }, 1, { S11_Y }, 1, -1, s11_copy },
   };
   tmod_t *tm = tmod_new(k.mgr, "m", n, S11_NNETS, NULL, 0, c, 1);
   tinst_t *ti = tinst_new(k.mgr, tm, n, NULL);
   ck_assert(rt_svsim_finish_now(k.mgr));

   rt_svsim_stats_t st;
   rt_svsim_get_stats(k.mgr, &st);
   ck_assert_int_eq(st.nnets, 2);
   ck_assert_int_eq(st.arena_words, 2 + 2);   // y in the block, then x
   ck_assert_ptr_eq(ti->slots[0], ti->ctx.a_base + 2);

   tk_reset(&k);
   const uint32_t gx = rt_svsim_net_id(&(ti->ctx), S11_X);
   const uint32_t gy = rt_svsim_net_id(&(ti->ctx), S11_Y);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

   // Bits above the width are dropped on ingress
   const uint64_t a[2] = { 0x0123456789abcdefull, 0xffffffffffffff5aull };
   const uint64_t b[2] = { 0x10, 0 };
   rt_svsim_ingress(k.mgr, gx, a, b, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   uint64_t ya[2], yb[2];
   rt_svsim_net_value(k.mgr, gy, ya, yb);
   ck_assert_uint_eq(ya[0], a[0]);
   ck_assert_uint_eq(ya[1], 0x5a);
   ck_assert_uint_eq(yb[0], 0x10);
   ck_assert_uint_eq(yb[1], 0);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert(!rt_svsim_has_dirty(k.mgr));

   tk_free(&k);
   free(ti);
   TFREE_MOD(tm);
}
END_TEST

////////////////////////////////////////////////////////////////////////////////
// A large synthetic graph: chains of continuous assignments through the
// ports of many instances.  Checks levelization and settling at scale;
// with NVC_SVSIM_BENCH=<instances>,<cones>,<rounds> it prints the
// registration time and the dispatch cost per cone visit.

static int32_t bench_cone(void *aux, svsim_inst_ctx_t *ctx, uint32_t local,
                          uint32_t mode)
{
   (void)mode;
   if (aux == (void *)2)
      return SVSIM_OK;   // Dispatch cost only
   // Net 0 is the input port, net c + 1 (block word c) the output of cone
   // c; its input is the output of cone c - 1 (chain) or the port (star)
   const uint64_t *in = (local == 0 || aux != NULL)
      ? ctx->slots[0] : ctx->a_base + local - 1;
   uint64_t *out = ctx->a_base + local;
   const uint64_t v = (in[0] + 1) & 0xff;
   if (*out != v) {
      *out = v;
      *(uint64_t *)((char *)out + ctx->plane_delta) = 0;
      x_svsim_mark(ctx, local + 1);
   }
   return SVSIM_OK;
}

START_TEST(test_rt_scale)
{
   unsigned ninst = 200, ncones = 50, rounds = 4, star = 0;
   const char *env = getenv("NVC_SVSIM_BENCH");
   if (env != NULL)
      sscanf(env, "%u,%u,%u,%u", &ninst, &ncones, &rounds, &star);

   tkernel_t k;
   tk_init(&k);

   const uint64_t t0 = get_timestamp_ns();

   svsim_desc_builder_t *b = svsim_desc_builder_new("stage");
   svsim_desc_add_port_net(b, "in", 8, 1, SVSIM_NET_INPUT, 0);
   for (unsigned c = 0; c < ncones; c++)
      svsim_desc_add_net(b, NULL, 8, 1, 0, SVSIM_NONE);
   for (unsigned c = 0; c < ncones; c++) {
      const uint32_t r = star ? 0 : c, w = c + 1;
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, c, &r, 1, &w, 1,
                          SVSIM_NONE, c);
   }
   size_t size;
   void *blob = svsim_desc_finish(b, &size);
   svsim_desc_builder_free(b);

   rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
   rt_svsim_module_set_chunk(mod, 0, bench_cone,
                             star == 2 ? (void *)2 : star ? mod : NULL);

   // Kernel signals only for the connections; registered last to first
   // so that the level order differs from the registration order
   rt_signal_t **conn = xcalloc_array(ninst + 1, sizeof(rt_signal_t *));
   for (unsigned i = 0; i <= ninst; i++) {
      conn[i] = xcalloc(sizeof(rt_signal_t) + 32);
      conn[i]->bit_width = 8;
      conn[i]->shared.flags = SIG_F_PACKED4;
      conn[i]->shared.size = 16;
   }

   svsim_inst_ctx_t *ctx = xcalloc_array(ninst, sizeof(svsim_inst_ctx_t));
   uint64_t **slots = xcalloc_array(ninst, sizeof(uint64_t *));
   sig_shared_t **sigs = xcalloc_array(ncones + 1, sizeof(sig_shared_t *));
   for (unsigned j = 0; j < ninst; j++) {
      const unsigned i = ninst - 1 - j;
      sigs[0] = &(conn[i]->shared);
      sigs[ncones] = &(conn[i + 1]->shared);
      rt_svsim_add_instance(k.mgr, mod, &(ctx[i]), sigs, NULL, &(slots[i]));
   }

   ck_assert(rt_svsim_finish_now(k.mgr));
   const uint64_t t1 = get_timestamp_ns();

   rt_svsim_stats_t st;
   rt_svsim_get_stats(k.mgr, &st);
   ck_assert_int_eq(st.ncones, ninst * ncones);
   ck_assert_int_eq(st.nnets, ninst * ncones + 1);

   // Level order follows the chain
   if (!star && ninst > 1)
      ck_assert_int_lt(rt_svsim_cone_rank(k.mgr, &(ctx[0]), ncones - 1),
                       rt_svsim_cone_rank(k.mgr, &(ctx[1]), 0));

   tk_reset(&k);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

   const uint32_t gin = rt_svsim_net_id(&(ctx[0]), 0);
   const uint32_t gout = rt_svsim_net_id(&(ctx[ninst - 1]), ncones);
   rt_svsim_get_stats(k.mgr, &st);
   const uint64_t v0 = st.visits;
   const uint64_t t2 = get_timestamp_ns();
   for (unsigned r = 0; r < rounds; r++) {
      const uint64_t a = r + 1, zero = 0;
      rt_svsim_ingress(k.mgr, gin, &a, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   }
   const uint64_t t3 = get_timestamp_ns();
   rt_svsim_get_stats(k.mgr, &st);

   bool known = true;
   if (star == 2)
      ck_assert_int_eq(st.visits - v0, (uint64_t)rounds * ncones);
   else {
      ck_assert_int_eq(st.visits - v0, (uint64_t)rounds * ninst * ncones);
      ck_assert_int_eq(tk_value(&k, gout, &known),
                       (rounds + ninst * (star ? 1 : ncones)) & 0xff);
   }
   ck_assert(known);

   if (env != NULL)
      printf("svsim bench: %u instances x %u cones: registration + build "
             "%.3f s, %"PRIu64" visits, %.2f ns per visit\n", ninst, ncones,
             (t1 - t0) / 1e9, st.visits - v0,
             (double)(t3 - t2) / (double)(st.visits - v0));

   tk_free(&k);
   for (unsigned i = 0; i <= ninst; i++)
      free(conn[i]);
   free(conn);
   free(ctx);
   free(slots);
   free(sigs);
   free(blob);
}
END_TEST

static int32_t tpm_chunk(void *aux, svsim_inst_ctx_t *ctx, uint32_t local,
                         uint32_t mode)
{
   (void)aux;
   if (local == 0 && (mode == SVSIM_MODE_SAMPLE || mode == SVSIM_MODE_SAMPLE_FAST)) {
      // pmem (local 1 -> mem slot 0): esz=1, 2-state, elem 3 = 0xa5
      svsim_mem_slot_t *s0 = &(ctx->mems[0]);
      s0->base[s0->next_off + 3] = 0xa5;
      x_svsim_touch(ctx, 1, 3);

      // m4 (local 3 -> mem slot 2): esz=4, 2-state, elem 2 = 0x00123456
      svsim_mem_slot_t *s2 = &(ctx->mems[2]);
      const uint32_t v4 = 0x00123456u;
      memcpy(s2->base + s2->next_off + 2 * 4, &v4, 4);
      x_svsim_touch(ctx, 3, 2);

      // m16 (local 5 -> mem slot 4): esz=16, 4-state, elem 1
      svsim_mem_slot_t *s4 = &(ctx->mems[4]);
      const uint64_t a0 = UINT64_C(0xdeadbeefcafebabe), a1 = 0x5au;
      const uint64_t b0 = 0x10u, b1 = 0u;
      memcpy(s4->base + s4->next_off + 1 * 16, &a0, 8);
      memcpy(s4->base + s4->next_off + 1 * 16 + 8, &a1, 8);
      memcpy(s4->base + s4->b_off + s4->next_off + 1 * 16, &b0, 8);
      memcpy(s4->base + s4->b_off + s4->next_off + 1 * 16 + 8, &b1, 8);
      x_svsim_touch(ctx, 5, 1);
   }
   return SVSIM_OK;
}

START_TEST(test_rt_packed_mem)
{
   svsim_desc_builder_t *b = svsim_desc_builder_new("pm");

   const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                SVSIM_NET_INPUT, 0);
   const uint32_t pmem = svsim_desc_add_port_net(b, "pmem", 8, 5,
                                                 SVSIM_NET_TWO_STATE, 1);
   const uint32_t m2 = svsim_desc_add_net(b, "m2", 13, 3, 0, 2);
   const uint32_t m4 = svsim_desc_add_net(b, "m4", 24, 3,
                                          SVSIM_NET_TWO_STATE, 3);
   const uint32_t m8 = svsim_desc_add_net(b, "m8", 64, 3,
                                          SVSIM_NET_TWO_STATE, 4);
   const uint32_t m16 = svsim_desc_add_net(b, "m16", 72, 2, 0, 5);
   const uint32_t y = svsim_desc_add_net(b, "y", 8, 1, SVSIM_NET_TWO_STATE, 6);

   const uint32_t e_clk = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
   const uint32_t ff_reads[] = { m2, m8 };
   const uint32_t ff_writes[] = { pmem, m4, m16 };
   svsim_desc_add_cone(b, SVSIM_CONE_FF, 0, 0, 0, ff_reads, 2,
                       ff_writes, 3, e_clk, 0);
   const uint32_t a_reads[] = { clk };
   const uint32_t a_writes[] = { y };
   svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, a_reads, 1,
                       a_writes, 1, SVSIM_NONE, 1);

   size_t size;
   void *blob = svsim_desc_finish(b, &size);
   svsim_desc_builder_free(b);

   svsim_desc_t d;
   const char *why = NULL;
   ck_assert(svsim_desc_parse(blob, size, &d, &why));
   ck_assert_int_eq(d.hdr->nports, 1);
   ck_assert_int_eq(d.hdr->nmems, 5);
   ck_assert_int_eq(d.hdr->block_words, 1);
   ck_assert((d.nets[pmem].flags & (SVSIM_NET_PORT | SVSIM_NET_MEM))
             == (SVSIM_NET_PORT | SVSIM_NET_MEM));
   ck_assert_int_eq(d.nets[pmem].offset, 0);
   ck_assert_int_eq(d.nets[m2].offset, 1);
   ck_assert_int_eq(d.nets[m4].offset, 2);
   ck_assert_int_eq(d.nets[m8].offset, 3);
   ck_assert_int_eq(d.nets[m16].offset, 4);
   ck_assert_int_eq(d.nets[y].offset, 0);

   tkernel_t k;
   tk_init(&k);
   rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
   rt_svsim_module_set_chunk(mod, 0, tpm_chunk, NULL);

   svsim_inst_ctx_t ctx = {};
   uint64_t *slots[2] = {};
   sig_shared_t *sigs[7] = {};
   const int clk_sig = fake_sig(1, 0, 0);
   sigs[clk] = &(fake_sigs[clk_sig]->shared);
   rt_svsim_add_instance(k.mgr, mod, &ctx, sigs, NULL, slots);
   ck_assert(rt_svsim_finish_now(k.mgr));

   rt_svsim_stats_t st;
   rt_svsim_get_stats(k.mgr, &st);
   ck_assert_int_eq(st.arena_words, 2);   // Scalar y + external port clk

   // PackedMem layout in contiguous mem_arena:
   //   [0] pmem: 1B * 5 -> 8B plane, 2s FFW -> 2 * 8 = 16B
   //   [1] m2:   2B * 3 -> 8B plane, 4s ROM -> 2 * 8 = 16B
   //   [2] m4:   4B * 3 -> 16B plane, 2s FFW -> 2 * 16 = 32B
   //   [3] m8:   8B * 3 -> 24B plane, 2s ROM -> 1 * 24 = 24B
   //   [4] m16: 16B * 2 -> 32B plane, 4s FFW -> 4 * 32 = 128B
   ck_assert_ptr_nonnull(ctx.mems);
   ck_assert_int_eq(ctx.mems[0].b_off, -1);
   ck_assert_int_eq(ctx.mems[0].next_off, 8);
   ck_assert_int_eq(ctx.mems[1].base - ctx.mems[0].base, 16);
   ck_assert_int_eq(ctx.mems[1].b_off, 8);
   ck_assert_int_eq(ctx.mems[1].next_off, 0);
   ck_assert_int_eq(ctx.mems[2].base - ctx.mems[1].base, 16);
   ck_assert_int_eq(ctx.mems[2].b_off, -1);
   ck_assert_int_eq(ctx.mems[2].next_off, 16);
   ck_assert_int_eq(ctx.mems[3].base - ctx.mems[2].base, 32);
   ck_assert_int_eq(ctx.mems[3].b_off, -1);
   ck_assert_int_eq(ctx.mems[3].next_off, 0);
   ck_assert_int_eq(ctx.mems[4].base - ctx.mems[3].base, 24);
   ck_assert_int_eq(ctx.mems[4].b_off, 32);
   ck_assert_int_eq(ctx.mems[4].next_off, 64);

   tk_reset(&k);
   uint64_t va[8], vb[8];
   rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m2), va, vb);
   for (int e = 0; e < 3; e++) {
      ck_assert_uint_eq(va[e], 0x1fff);
      ck_assert_uint_eq(vb[e], 0x1fff);
   }
   rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m16), va, vb);
   for (int e = 0; e < 2; e++) {
      ck_assert_uint_eq(va[2 * e], ~UINT64_C(0));
      ck_assert_uint_eq(va[2 * e + 1], 0xff);
      ck_assert_uint_eq(vb[2 * e], ~UINT64_C(0));
      ck_assert_uint_eq(vb[2 * e + 1], 0xff);
   }

   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

   // Trigger posedge clk -> sample -> NBA commit
   const uint64_t one = 1, zero = 0;
   rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, clk), &one, &zero, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert(rt_svsim_has_commits(k.mgr));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_NBA));

   rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, pmem), va, vb);
   ck_assert_uint_eq(va[3], 0xa5);
   ck_assert_uint_eq(va[0], 0);
   ck_assert_uint_eq(vb[3], 0);

   rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m4), va, vb);
   ck_assert_uint_eq(va[2], 0x00123456u);
   ck_assert_uint_eq(va[0], 0);

   rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m16), va, vb);
   ck_assert_uint_eq(va[0], ~UINT64_C(0));
   ck_assert_uint_eq(va[1], 0xff);
   ck_assert_uint_eq(va[2], UINT64_C(0xdeadbeefcafebabe));
   ck_assert_uint_eq(va[3], 0x5au);
   ck_assert_uint_eq(vb[2], 0x10u);
   ck_assert_uint_eq(vb[3], 0);

   tk_free(&k);
   free(blob);
}
END_TEST

static int32_t tcnn_parent_chunk(void *aux, svsim_inst_ctx_t *ctx,
                                 uint32_t local, uint32_t mode)
{
   (void)aux;
   if (local == 0) {
      // FF cone on local net q_loc (offset 0 in a_base) using next_delta
      // and ff_plane_delta directly
      if (mode == SVSIM_MODE_COMMIT) {
         uint64_t *a = ctx->a_base;
         uint64_t *b = (uint64_t *)((char *)a + ctx->plane_delta);
         uint64_t *na = (uint64_t *)((char *)a + ctx->next_delta);
         uint64_t *nb = (uint64_t *)((char *)na + ctx->ff_plane_delta);
         if (*a != *na || *b != *nb) {
            *a = *na;
            *b = *nb;
            rt_svsim_mark(ctx, 2);   // local net 2 = q_loc
         }
      }
      else {
         const uint64_t *da = ctx->slots[1], *db = (uint64_t *)((char *)da + ctx->plane_delta);
         uint64_t *na = (uint64_t *)((char *)ctx->a_base + ctx->next_delta);
         uint64_t *nb = (uint64_t *)((char *)na + ctx->ff_plane_delta);
         *na = (*da + 1) & 0xff;
         *nb = *db & 0xff;
      }
   }
   else if (local == 1) {
      // Comb cone: w_comb2 (offset 2, width 72) = q_loc ^ 0x55
      uint64_t *q_a = ctx->a_base, *q_b = (uint64_t *)((char *)q_a + ctx->plane_delta);
      uint64_t *c_a = ctx->a_base + 2, *c_b = (uint64_t *)((char *)c_a + ctx->plane_delta);
      const uint64_t va = (*q_a ^ 0x55) & 0xff, vb = *q_b & 0xff;
      if (c_a[0] != va || c_a[1] != 0 || c_b[0] != vb || c_b[1] != 0) {
         c_a[0] = va;
         c_a[1] = 0;
         c_b[0] = vb;
         c_b[1] = 0;
         rt_svsim_mark(ctx, 4);   // local net 4 = w_comb2
      }
   }
   return SVSIM_OK;
}

static int32_t tcnn_2s_chunk(void *aux, svsim_inst_ctx_t *ctx,
                             uint32_t local, uint32_t mode)
{
   (void)aux;
   if (local == 0) {
      if (mode == SVSIM_MODE_COMMIT) {
         uint64_t *a = ctx->a_base;
         uint64_t *na = (uint64_t *)((char *)a + ctx->next_delta);
         if (*a != *na) {
            *a = *na;
            rt_svsim_mark(ctx, 2);   // q
         }
      }
      else {
         const uint64_t *da = ctx->slots[1];
         uint64_t *na = (uint64_t *)((char *)ctx->a_base + ctx->next_delta);
         *na = (*da ^ 0x3c) & 0xff;
      }
   }
   else if (local == 1) {
      uint64_t *qa = ctx->a_base, *ca = ctx->a_base + 1;
      const uint64_t v = (*qa + 3) & 0xff;
      if (*ca != v) {
         *ca = v;
         rt_svsim_mark(ctx, 3);   // c
      }
   }
   return SVSIM_OK;
}

static int32_t tcnn_noop(void *aux, svsim_inst_ctx_t *ctx,
                         uint32_t local, uint32_t mode)
{
   (void)aux; (void)ctx; (void)local; (void)mode;
   return SVSIM_OK;
}

START_TEST(test_rt_comb_no_next)
{
   // 1. Descriptor builder places FFW scalar nets first regardless of add order
   {
      svsim_desc_builder_t *b = svsim_desc_builder_new("layout");
      const uint32_t p0 = svsim_desc_add_port_net(b, "p0", 8, 1,
                                                  SVSIM_NET_FFW, 0);
      const uint32_t c0 = svsim_desc_add_net(b, "c0", 8, 1, 0, 1);
      const uint32_t f0 = svsim_desc_add_net(b, "f0", 72, 1,
                                             SVSIM_NET_FFW, 2);
      const uint32_t c1 = svsim_desc_add_net(b, "c1", 72, 1, 0, 3);
      const uint32_t f1 = svsim_desc_add_net(b, "f1", 16, 1,
                                             SVSIM_NET_FFW, 4);
      size_t size;
      void *blob = svsim_desc_finish(b, &size);
      svsim_desc_builder_free(b);

      svsim_desc_t d;
      const char *why = NULL;
      ck_assert(svsim_desc_parse(blob, size, &d, &why));
      ck_assert_int_eq(d.hdr->ff_words, 3);
      ck_assert_int_eq(d.hdr->block_words, 6);
      ck_assert_int_lt(d.hdr->ff_words, d.hdr->block_words);
      ck_assert_int_eq(d.nets[p0].offset, 0);
      ck_assert_int_eq(d.nets[f0].offset, 0);
      ck_assert_int_eq(d.nets[f1].offset, 2);
      ck_assert_int_eq(d.nets[c0].offset, 3);
      ck_assert_int_eq(d.nets[c1].offset, 4);
      free(blob);
   }

   // 2. Runtime layout: ff_words < arena_words, comb-only scalar nets get no
   // A'/B', and a parent-owned comb wire driven by a child FF cone port
   // still gets runtime A'/B' storage.
   {
      tkernel_t k;
      tk_init(&k);

      const int sclk = fake_sig(1, 0, 0);
      const int sd   = fake_sig(8, 0x10, 0);
      const int sw   = SIG_X(8);

      // Parent: comb-only w_comb (no FFW in parent!) + comb-only w_comb2 (72b)
      // + local FFW q_loc (8b)
      svsim_desc_builder_t *pb = svsim_desc_builder_new("parent");
      const uint32_t p_clk = svsim_desc_add_port_net(pb, "clk", 1, 1,
                                                     SVSIM_NET_INPUT, 0);
      const uint32_t p_d   = svsim_desc_add_port_net(pb, "d", 8, 1,
                                                     SVSIM_NET_INPUT, 1);
      const uint32_t p_ql  = svsim_desc_add_net(pb, "q_loc", 8, 1,
                                                SVSIM_NET_FFW | SVSIM_NET_PUB,
                                                2);
      const uint32_t p_wc  = svsim_desc_add_net(pb, "w_comb", 8, 1,
                                                SVSIM_NET_PUB, 3);
      const uint32_t p_wc2 = svsim_desc_add_net(pb, "w_comb2", 72, 1,
                                                SVSIM_NET_PUB, 4);
      const uint32_t p_e   = svsim_desc_add_edge(pb, p_clk, SVSIM_EDGE_POS,
                                                 false);
      svsim_desc_add_cone(pb, SVSIM_CONE_FF, 0, 0, 0, &p_d, 1, &p_ql, 1, p_e,
                          0);
      svsim_desc_add_cone(pb, SVSIM_CONE_ASSIGN, 0, 0, 1, &p_ql, 1, &p_wc2, 1,
                          SVSIM_NONE, 1);
      size_t psize;
      void *pblob = svsim_desc_finish(pb, &psize);
      svsim_desc_builder_free(pb);

      // Child: only ports (ff_words == 0), FF cone drives q_port -> parent w_comb
      svsim_desc_builder_t *cb = svsim_desc_builder_new("child");
      const uint32_t c_clk = svsim_desc_add_port_net(cb, "clk", 1, 1,
                                                     SVSIM_NET_INPUT, 0);
      const uint32_t c_d   = svsim_desc_add_port_net(cb, "d", 8, 1,
                                                     SVSIM_NET_INPUT, 1);
      const uint32_t c_qp  = svsim_desc_add_port_net(cb, "q_port", 8, 1,
                                                     SVSIM_NET_FFW
                                                     | SVSIM_NET_OUTPUT, 2);
      const uint32_t c_e   = svsim_desc_add_edge(cb, c_clk, SVSIM_EDGE_POS,
                                                 false);
      svsim_desc_add_cone(cb, SVSIM_CONE_FF, 0, 0, 0, &c_d, 1, &c_qp, 1, c_e,
                          0);
      size_t csize;
      void *cblob = svsim_desc_finish(cb, &csize);
      svsim_desc_builder_free(cb);

      rt_svsim_module_t *pmod = rt_svsim_add_module(k.mgr, pblob, psize);
      rt_svsim_module_t *cmod = rt_svsim_add_module(k.mgr, cblob, csize);
      rt_svsim_module_set_chunk(pmod, 0, tcnn_parent_chunk, NULL);
      rt_svsim_module_set_chunk(cmod, 0, tcnn_noop, NULL);

      svsim_inst_ctx_t pctx = {}, cctx = {};
      uint64_t *pslots[2] = {}, *cslots[3] = {};
      sig_shared_t *psigs[5] = {
         &(fake_sigs[sclk]->shared), &(fake_sigs[sd]->shared), NULL,
         &(fake_sigs[sw]->shared), NULL,
      };
      sig_shared_t *csigs[3] = {
         &(fake_sigs[sclk]->shared), &(fake_sigs[sd]->shared),
         &(fake_sigs[sw]->shared),
      };
      rt_svsim_add_instance(k.mgr, pmod, &pctx, psigs, NULL, pslots);
      rt_svsim_add_instance(k.mgr, cmod, &cctx, csigs, NULL, cslots);

      ck_assert(rt_svsim_finish_now(k.mgr));

      rt_svsim_stats_t st;
      rt_svsim_get_stats(k.mgr, &st);
      // parent block: q_loc(1) + w_comb(1) + w_comb2(2) = 4, plus clk(1) + d(1) = 6
      ck_assert_int_eq(st.arena_words, 6);
      // FFW words: q_loc(1) + w_comb(1 via child FF port) = 2 (< arena_words!)
      ck_assert_int_eq(st.ff_words, 2);
      ck_assert_int_lt(st.ff_words, st.arena_words);

      const intptr_t no_plane = (intptr_t)1 << 62;
      ck_assert(pctx.next_delta != no_plane);
      ck_assert(cctx.next_delta == no_plane);
      ck_assert_int_eq(pctx.ff_plane_delta, (intptr_t)st.ff_words * 8);
      ck_assert_int_eq(cctx.ff_plane_delta, (intptr_t)st.ff_words * 8);

      tk_reset(&k);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

      // Trigger posedge clk: q_loc samples d + 1 = 0x11, commits, then w_comb2 = 0x11 ^ 0x55 = 0x44
      const uint64_t one = 1, zero = 0;
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&pctx, p_clk), &one, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
      ck_assert(rt_svsim_has_commits(k.mgr));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_NBA));

      bool known = false;
      ck_assert_uint_eq(tk_value(&k, rt_svsim_net_id(&pctx, p_ql), &known), 0x11);
      ck_assert(known);
      ck_assert_uint_eq(tk_value(&k, rt_svsim_net_id(&pctx, p_wc2), &known), 0x44);
      ck_assert(known);

      // Sync via ingress on parent-owned FFW wire (w_comb) & comb-only wire (w_comb2)
      const uint64_t ext_v[2] = { 0xab, 0 };
      const uint64_t ext_z[2] = { 0, 0 };
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&pctx, p_wc), ext_v, ext_z, false);
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&pctx, p_wc2), ext_v, ext_z, false);

      tk_free(&k);
      free(pblob);
      free(cblob);
   }

   // 3. 2-state nets: b_planes == false and ff_plane_delta == SVSIM_NO_PLANE
   {
      tkernel_t k;
      tk_init(&k);

      svsim_desc_builder_t *b = svsim_desc_builder_new("two_s");
      const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                   SVSIM_NET_INPUT
                                                   | SVSIM_NET_TWO_STATE, 0);
      const uint32_t d   = svsim_desc_add_port_net(b, "d", 8, 1,
                                                   SVSIM_NET_INPUT
                                                   | SVSIM_NET_TWO_STATE, 1);
      const uint32_t q   = svsim_desc_add_net(b, "q", 8, 1,
                                              SVSIM_NET_FFW
                                              | SVSIM_NET_TWO_STATE, 2);
      const uint32_t c   = svsim_desc_add_net(b, "c", 8, 1,
                                              SVSIM_NET_TWO_STATE, 3);
      const uint32_t e   = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
      svsim_desc_add_cone(b, SVSIM_CONE_FF, 0, 0, 0, &d, 1, &q, 1, e, 0);
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, &q, 1, &c, 1,
                          SVSIM_NONE, 1);
      size_t size;
      void *blob = svsim_desc_finish(b, &size);
      svsim_desc_builder_free(b);

      rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
      rt_svsim_module_set_chunk(mod, 0, tcnn_2s_chunk, NULL);

      svsim_inst_ctx_t ctx = {};
      uint64_t *slots[2] = {};
      const int sclk = fake_sig(1, 0, 0), sd = fake_sig(8, 0x21, 0);
      sig_shared_t *sigs[4] = {
         &(fake_sigs[sclk]->shared), &(fake_sigs[sd]->shared), NULL, NULL,
      };
      rt_svsim_add_instance(k.mgr, mod, &ctx, sigs, NULL, slots);
      ck_assert(rt_svsim_finish_now(k.mgr));

      rt_svsim_stats_t st;
      rt_svsim_get_stats(k.mgr, &st);
      ck_assert_int_eq(st.arena_words, 4);
      ck_assert_int_eq(st.ff_words, 1);
      const intptr_t no_plane = (intptr_t)1 << 62;
      ck_assert(ctx.plane_delta == no_plane);
      ck_assert(ctx.ff_plane_delta == no_plane);
      ck_assert(ctx.next_delta != no_plane);

      tk_reset(&k);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

      const uint64_t one = 1, zero = 0;
      ((uint64_t *)fake_sigs[sclk]->shared.data)[0] = 1;
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, clk), &one, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
      ck_assert(rt_svsim_has_commits(k.mgr));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_NBA));

      bool known = false;
      ck_assert_uint_eq(tk_value(&k, rt_svsim_net_id(&ctx, q), &known),
                        0x21 ^ 0x3c);
      ck_assert(known);
      ck_assert_uint_eq(tk_value(&k, rt_svsim_net_id(&ctx, c), &known),
                        (0x21 ^ 0x3c) + 3);
      ck_assert(known);

      tk_free(&k);
      free(blob);
   }
}
END_TEST

#define THUGE_SCALAR_WORDS 20000u
#define THUGE_MEM_ELEMS    200000u

static int32_t thuge_chunk(void *aux, svsim_inst_ctx_t *ctx,
                           uint32_t local, uint32_t mode)
{
   (void)aux;
   if (local == 0) {
      // FF cone: q (offset 0) = d ^ 0x5a5a..., mem[0] = 0x12345678,
      // mem[THUGE_MEM_ELEMS - 1] = 0x87654321
      if (mode == SVSIM_MODE_COMMIT) {
         uint64_t *a = ctx->a_base;
         uint64_t *b = (uint64_t *)((char *)a + ctx->plane_delta);
         uint64_t *na = (uint64_t *)((char *)a + ctx->next_delta);
         uint64_t *nb = (uint64_t *)((char *)na + ctx->ff_plane_delta);
         if (*a != *na || *b != *nb) {
            *a = *na;
            *b = *nb;
            rt_svsim_mark(ctx, 2);   // q
         }
      }
      else {
         const uint64_t *da = ctx->slots[1];
         const uint64_t *db = (uint64_t *)((char *)da + ctx->plane_delta);
         uint64_t *na = (uint64_t *)((char *)ctx->a_base + ctx->next_delta);
         uint64_t *nb = (uint64_t *)((char *)na + ctx->ff_plane_delta);
         *na = *da ^ UINT64_C(0x5a5a5a5a5a5a5a5a);
         *nb = *db;

         svsim_mem_slot_t *ms = &(ctx->mems[0]);
         const uint32_t v0 = 0x12345678u;
         const uint32_t v1 = 0x87654321u;
         memcpy(ms->base + ms->next_off, &v0, 4);
         x_svsim_touch(ctx, 4, 0);
         memcpy(ms->base + ms->next_off + (size_t)(THUGE_MEM_ELEMS - 1) * 4,
                &v1, 4);
         x_svsim_touch(ctx, 4, THUGE_MEM_ELEMS - 1);
      }
   }
   else if (local == 1) {
      // Comb cone: big (offset 1, THUGE_SCALAR_WORDS words) gets q+1 / q+2
      // at its first and last words
      const uint64_t *qa = ctx->a_base;
      const uint64_t *qb = (uint64_t *)((char *)qa + ctx->plane_delta);
      uint64_t *ba = ctx->a_base + 1;
      uint64_t *bb = (uint64_t *)((char *)ba + ctx->plane_delta);
      const uint64_t v0 = *qa + 1;
      const uint64_t v1 = *qa + 2;
      if (ba[0] != v0 || bb[0] != *qb
          || ba[THUGE_SCALAR_WORDS - 1] != v1
          || bb[THUGE_SCALAR_WORDS - 1] != *qb) {
         ba[0] = v0;
         bb[0] = *qb;
         ba[THUGE_SCALAR_WORDS - 1] = v1;
         bb[THUGE_SCALAR_WORDS - 1] = *qb;
         rt_svsim_mark(ctx, 3);   // big
      }
   }
   return SVSIM_OK;
}

START_TEST(test_rt_huge_arena)
{
   // Scalar arena: 20003 words * 2 planes (A, B) + 1 word * 2 (FFW A', B')
   // = 320,064 bytes (>= 256 KB threshold -> 2 MB huge page on Linux).
   // PackedMem arena: 200,000 * 4 B * 2 planes (2-state FFW) = 1.6 MB
   // (>= 1 MB threshold -> 2 MB huge page on Linux).
   const char *saved_hp = getenv("NVC_SVSIM_HUGEPAGE");
   char *saved_copy = saved_hp != NULL ? xstrdup(saved_hp) : NULL;

   uint64_t *va = xmalloc_array(THUGE_MEM_ELEMS, sizeof(uint64_t));
   uint64_t *vb = xmalloc_array(THUGE_MEM_ELEMS, sizeof(uint64_t));

   for (int pass = 0; pass < 2; pass++) {
      setenv("NVC_SVSIM_HUGEPAGE", pass == 0 ? "1" : "0", 1);

      svsim_desc_builder_t *b = svsim_desc_builder_new("huge");
      const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                   SVSIM_NET_INPUT, 0);
      const uint32_t d   = svsim_desc_add_port_net(b, "d", 64, 1,
                                                   SVSIM_NET_INPUT, 1);
      const uint32_t q   = svsim_desc_add_net(b, "q", 64, 1,
                                              SVSIM_NET_FFW, 2);
      const uint32_t big = svsim_desc_add_net(b, "big",
                                              THUGE_SCALAR_WORDS * 64, 1, 0, 3);
      const uint32_t mem = svsim_desc_add_net(b, "mem", 32, THUGE_MEM_ELEMS,
                                              SVSIM_NET_TWO_STATE
                                              | SVSIM_NET_FFW, 4);

      const uint32_t e = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
      const uint32_t ff_w[] = { q, mem };
      svsim_desc_add_cone(b, SVSIM_CONE_FF, 0, 0, 0, &d, 1, ff_w, 2, e, 0);
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, &q, 1, &big, 1,
                          SVSIM_NONE, 1);

      size_t size;
      void *blob = svsim_desc_finish(b, &size);
      svsim_desc_builder_free(b);

      tkernel_t k;
      tk_init(&k);
      rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
      rt_svsim_module_set_chunk(mod, 0, thuge_chunk, NULL);

      svsim_inst_ctx_t ctx = {};
      uint64_t *slots[2] = {};
      const int sclk = fake_sig(1, 0, 0);
      const int sd   = fake_sig(64, UINT64_C(0x1122334455667788), 0);
      sig_shared_t *sigs[5] = {
         &(fake_sigs[sclk]->shared), &(fake_sigs[sd]->shared), NULL, NULL, NULL,
      };
      rt_svsim_add_instance(k.mgr, mod, &ctx, sigs, NULL, slots);
      ck_assert(rt_svsim_finish_now(k.mgr));

      rt_svsim_stats_t st;
      rt_svsim_get_stats(k.mgr, &st);
      ck_assert_int_eq(st.arena_words, THUGE_SCALAR_WORDS + 3);
      ck_assert_int_eq(st.ff_words, 1);

#if defined __linux__ && !ASAN_ENABLED
      if (pass == 0) {
         const uintptr_t hp_mask = ((uintptr_t)2 << 20) - 1;
         ck_assert_uint_eq((uintptr_t)ctx.a_base & hp_mask, 0);
         ck_assert_uint_eq((uintptr_t)ctx.mems[0].base & hp_mask, 0);
      }
#endif

      tk_reset(&k);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

      // Trigger posedge clk -> sample -> NBA commit
      const uint64_t one = 1, zero = 0;
      ((uint64_t *)fake_sigs[sclk]->shared.data)[0] = 1;
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, clk), &one, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
      ck_assert(rt_svsim_has_commits(k.mgr));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_NBA));

      const uint64_t exp_q = UINT64_C(0x1122334455667788)
         ^ UINT64_C(0x5a5a5a5a5a5a5a5a);
      bool known = false;
      ck_assert_uint_eq(tk_value(&k, rt_svsim_net_id(&ctx, q), &known), exp_q);
      ck_assert(known);

      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, big), va, vb);
      ck_assert_uint_eq(va[0], exp_q + 1);
      ck_assert_uint_eq(vb[0], 0);
      ck_assert_uint_eq(va[THUGE_SCALAR_WORDS - 1], exp_q + 2);
      ck_assert_uint_eq(vb[THUGE_SCALAR_WORDS - 1], 0);

      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, mem), va, vb);
      ck_assert_uint_eq(va[0], 0x12345678u);
      ck_assert_uint_eq(vb[0], 0);
      ck_assert_uint_eq(va[THUGE_MEM_ELEMS / 2], 0);
      ck_assert_uint_eq(vb[THUGE_MEM_ELEMS / 2], 0);
      ck_assert_uint_eq(va[THUGE_MEM_ELEMS - 1], 0x87654321u);
      ck_assert_uint_eq(vb[THUGE_MEM_ELEMS - 1], 0);

      tk_free(&k);
      free(blob);
   }

   // Metadata slab >= 256 KB (3000 nets + PackedMem of esz 1/2/4/8/16):
   // exercises huge-page meta_slab packing, early free before finish, and
   // fast PackedMem fill/store/commit paths across all strides.
   for (int pass = 0; pass < 2; pass++) {
      setenv("NVC_SVSIM_HUGEPAGE", pass == 0 ? "1" : "0", 1);

      svsim_desc_builder_t *b = svsim_desc_builder_new("meta");
      const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                   SVSIM_NET_INPUT, 0);
      const uint32_t m1  = svsim_desc_add_net(b, "m1", 8, 5,
                                              SVSIM_NET_FFW, 1);
      const uint32_t m1z = svsim_desc_add_net(b, "m1z", 5, 7,
                                              SVSIM_NET_HIDDEN
                                              | SVSIM_NET_ZINIT, 2);
      const uint32_t m2  = svsim_desc_add_net(b, "m2", 12, 3,
                                              SVSIM_NET_FFW, 3);
      const uint32_t m4  = svsim_desc_add_net(b, "m4", 24, 3,
                                              SVSIM_NET_FFW, 4);
      const uint32_t m8  = svsim_desc_add_net(b, "m8", 48, 3,
                                              SVSIM_NET_FFW, 5);
      const uint32_t m16 = svsim_desc_add_net(b, "m16", 72, 2,
                                              SVSIM_NET_FFW, 6);
      for (uint32_t i = 0; i < 3000; i++) {
         char name[32];
         snprintf(name, sizeof(name), "w%u", i);
         svsim_desc_add_net(b, name, 8, 1, 0, 7 + i);
      }
      const uint32_t e = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
      const uint32_t ff_w[] = { m1, m2, m4, m8, m16 };
      svsim_desc_add_cone(b, SVSIM_CONE_FF, 0, 0, 0, &clk, 1, ff_w, 5, e, 0);

      size_t size;
      void *blob = svsim_desc_finish(b, &size);
      svsim_desc_builder_free(b);

      // Early free before finish (meta_slab == NULL path)
      {
         tkernel_t k0;
         tk_init(&k0);
         rt_svsim_module_t *mod0 = rt_svsim_add_module(k0.mgr, blob, size);
         rt_svsim_module_set_chunk(mod0, 0, tcnn_noop, NULL);
         svsim_inst_ctx_t ctx0 = {};
         uint64_t *slots0[1] = {};
         rt_svsim_add_instance(k0.mgr, mod0, &ctx0, NULL, NULL, slots0);
         tk_free(&k0);
      }

      tkernel_t k;
      tk_init(&k);
      rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
      rt_svsim_module_set_chunk(mod, 0, tcnn_noop, NULL);
      svsim_inst_ctx_t ctx = {};
      uint64_t *slots[1] = {};
      rt_svsim_add_instance(k.mgr, mod, &ctx, NULL, NULL, slots);
      ck_assert(rt_svsim_finish_now(k.mgr));

#if defined __linux__ && !ASAN_ENABLED
      if (pass == 0) {
         const uintptr_t hp_mask = ((uintptr_t)2 << 20) - 1;
         ck_assert_uint_eq((uintptr_t)ctx.marks & ~hp_mask,
                           (uintptr_t)ctx.mems & ~hp_mask);
         ck_assert_uint_eq((uintptr_t)ctx.marks & ~hp_mask,
                           (uintptr_t)ctx.net_ids & ~hp_mask);
      }
#endif

      tk_reset(&k);

      // Verify X / Z fill across esz = 1, 2, 4, 8, 16
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m1), va, vb);
      for (int i = 0; i < 5; i++) {
         ck_assert_uint_eq(va[i], 0xff);
         ck_assert_uint_eq(vb[i], 0xff);
      }
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m1z), va, vb);
      for (int i = 0; i < 7; i++) {
         ck_assert_uint_eq(va[i], 0);
         ck_assert_uint_eq(vb[i], 0x1f);
      }
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m2), va, vb);
      for (int i = 0; i < 3; i++) {
         ck_assert_uint_eq(va[i], 0xfff);
         ck_assert_uint_eq(vb[i], 0xfff);
      }
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m4), va, vb);
      for (int i = 0; i < 3; i++) {
         ck_assert_uint_eq(va[i], 0xffffffu);
         ck_assert_uint_eq(vb[i], 0xffffffu);
      }
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m8), va, vb);
      for (int i = 0; i < 3; i++) {
         ck_assert_uint_eq(va[i], UINT64_C(0xffffffffffff));
         ck_assert_uint_eq(vb[i], UINT64_C(0xffffffffffff));
      }
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m16), va, vb);
      for (int i = 0; i < 2; i++) {
         ck_assert_uint_eq(va[2 * i], ~UINT64_C(0));
         ck_assert_uint_eq(va[2 * i + 1], 0xff);
         ck_assert_uint_eq(vb[2 * i], ~UINT64_C(0));
         ck_assert_uint_eq(vb[2 * i + 1], 0xff);
      }

      // Exercise fast svsim_mem_store_unpacked on all strides
      const uint64_t in1a[5] = { 0x11, 0x22, 0x33, 0x44, 0x55 };
      const uint64_t in1b[5] = { 0, 0x0f, 0, 0xf0, 0 };
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, m1), in1a, in1b, false);
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m1), va, vb);
      for (int i = 0; i < 5; i++) {
         ck_assert_uint_eq(va[i], in1a[i]);
         ck_assert_uint_eq(vb[i], in1b[i]);
      }

      const uint64_t in2a[3] = { 0xabc, 0xdef, 0x123 };
      const uint64_t in2b[3] = { 0x001, 0, 0x800 };
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, m2), in2a, in2b, false);
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m2), va, vb);
      for (int i = 0; i < 3; i++) {
         ck_assert_uint_eq(va[i], in2a[i]);
         ck_assert_uint_eq(vb[i], in2b[i]);
      }

      const uint64_t in4a[3] = { 0x112233, 0x445566, 0x778899 };
      const uint64_t in4b[3] = { 0, 0x00ff00, 0 };
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, m4), in4a, in4b, false);
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m4), va, vb);
      for (int i = 0; i < 3; i++) {
         ck_assert_uint_eq(va[i], in4a[i]);
         ck_assert_uint_eq(vb[i], in4b[i]);
      }

      const uint64_t in8a[3] = {
         UINT64_C(0x112233445566), UINT64_C(0x778899aabbcc), UINT64_C(0x102030405060),
      };
      const uint64_t in8b[3] = { 0, UINT64_C(0xff0000000000), 0 };
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, m8), in8a, in8b, false);
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m8), va, vb);
      for (int i = 0; i < 3; i++) {
         ck_assert_uint_eq(va[i], in8a[i]);
         ck_assert_uint_eq(vb[i], in8b[i]);
      }

      const uint64_t in16a[4] = {
         UINT64_C(0x0123456789abcdef), 0xa5, UINT64_C(0xfedcba9876543210), 0x5a,
      };
      const uint64_t in16b[4] = { 0, 0x0f, UINT64_C(0x8000000000000000), 0 };
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(&ctx, m16), in16a, in16b, false);
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(&ctx, m16), va, vb);
      for (int i = 0; i < 4; i++) {
         ck_assert_uint_eq(va[i], in16a[i]);
         ck_assert_uint_eq(vb[i], in16b[i]);
      }

      tk_free(&k);
      free(blob);
   }

   free(va);
   free(vb);
   if (saved_copy != NULL) {
      setenv("NVC_SVSIM_HUGEPAGE", saved_copy, 1);
      free(saved_copy);
   }
   else
      setenv("NVC_SVSIM_HUGEPAGE", "", 1);
}
END_TEST

typedef struct {
   uintptr_t         old_addr[2];
   svsim_inst_ctx_t *packed_ctx[2];
   bool              hp_pass;
   bool              saw_dirty[2];
   unsigned          calls[2];
} town_ctx_state_t;

static int32_t town_ctx_chunk(void *aux, svsim_inst_ctx_t *ctx,
                              uint32_t local, uint32_t mode)
{
   town_ctx_state_t *st = aux;
   const uint32_t ii = ctx->net_base;
   ck_assert_uint_lt(ii, 2);
   st->packed_ctx[ii] = ctx;
   st->calls[ii]++;

   // Context was moved into meta_slab, 64-byte aligned, heap slots freed
   ck_assert((uintptr_t)ctx != st->old_addr[ii]);
   ck_assert_uint_eq((uintptr_t)ctx & 63, 0);
   ck_assert_ptr_null(ctx->slots);

   const intptr_t *slot_off = (const intptr_t *)((const char *)ctx
                                                 + SVSIM_CTX_SLOT_OFF);
   // Port 3 (y) is combinational (not FFW): its next-value offset is NO_PLANE
   ck_assert_int_eq(slot_off[4 + 3], (intptr_t)1 << 62);

#if defined __linux__ && !ASAN_ENABLED
   if (st->hp_pass) {
      const uintptr_t hp_mask = ((uintptr_t)2 << 20) - 1;
      const uintptr_t l0w = (uintptr_t)((const char *)ctx + ctx->dirty_rel);
      ck_assert_uint_eq((uintptr_t)ctx & ~hp_mask,
                        (uintptr_t)ctx->marks & ~hp_mask);
      ck_assert_uint_eq((uintptr_t)ctx & ~hp_mask,
                        (uintptr_t)ctx->mems & ~hp_mask);
      ck_assert_uint_eq((uintptr_t)ctx & ~hp_mask,
                        (uintptr_t)ctx->net_ids & ~hp_mask);
      ck_assert_uint_eq((uintptr_t)ctx & ~hp_mask, l0w & ~hp_mask);
   }
#endif

   // Ports: 0=clk, 1=d, 2=q (FFW), 3=y (comb).  Local net 5 = w0 (block word 0)
   uint64_t *da  = (uint64_t *)((char *)ctx->a_base + slot_off[1]);
   uint64_t *qa  = (uint64_t *)((char *)ctx->a_base + slot_off[2]);
   uint64_t *qb  = (uint64_t *)((char *)qa + ctx->plane_delta);
   uint64_t *qna = (uint64_t *)((char *)ctx->a_base + slot_off[4 + 2]);
   uint64_t *qnb = (uint64_t *)((char *)qna + ctx->ff_plane_delta);
   uint64_t *ya  = (uint64_t *)((char *)ctx->a_base + slot_off[3]);
   uint64_t *yb  = (uint64_t *)((char *)ya + ctx->plane_delta);
   uint64_t *w0a = ctx->a_base;
   uint64_t *w0b = (uint64_t *)((char *)w0a + ctx->plane_delta);

   if (local == 0) {
      // Comb cone 0: y = q ^ 0x55aa55aa
      const uint64_t na = *qa ^ 0x55aa55aau;
      const uint64_t nb = *qb;
      if (*ya != na || *yb != nb) {
         *ya = na;
         *yb = nb;
         rt_svsim_mark(ctx, 3);
         // Marking y (port 3) sets cone 1's bit in l0.w reached via dirty_rel
         const uint64_t *l0w = (const uint64_t *)((const char *)ctx
                                                  + ctx->dirty_rel);
         if (l0w[0] != 0)
            st->saw_dirty[ii] = true;
      }
   }
   else if (local == 1) {
      // Comb cone 1: w0 = y + 1
      const uint64_t na = (*ya + 1) & 0xffffffffu;
      const uint64_t nb = *yb;
      if (*w0a != na || *w0b != nb) {
         *w0a = na;
         *w0b = nb;
         rt_svsim_mark(ctx, 5);
      }
   }
   else if (local == 2) {
      // FF cone 2: q <= d
      if (mode == SVSIM_MODE_SAMPLE) {
         *qna = *da;
         *qnb = *((uint64_t *)((char *)da + ctx->plane_delta));
      }
      else if (mode == SVSIM_MODE_COMMIT) {
         if (*qa != *qna || *qb != *qnb) {
            *qa = *qna;
            *qb = *qnb;
            rt_svsim_mark(ctx, 2);
         }
      }
   }
   return SVSIM_OK;
}

START_TEST(test_rt_own_ctx_pack)
{
   // Verify own_ctx instances (as created by x_svsim_inst_new) are packed
   // into meta_slab (64-byte aligned, trailing port slot offsets preserved,
   // dirty_rel recomputed, disp[id].ctx updated, clean teardown with both
   // NVC_SVSIM_HUGEPAGE=1 and 0, and early free before finish).
   const char *saved_hp = getenv("NVC_SVSIM_HUGEPAGE");
   char *saved_copy = saved_hp != NULL ? xstrdup(saved_hp) : NULL;

   for (int pass = 0; pass < 2; pass++) {
      setenv("NVC_SVSIM_HUGEPAGE", pass == 0 ? "1" : "0", 1);

      svsim_desc_builder_t *b = svsim_desc_builder_new("ownctx");
      const uint32_t clk = svsim_desc_add_port_net(b, "clk", 1, 1,
                                                   SVSIM_NET_INPUT, 0);
      const uint32_t d   = svsim_desc_add_port_net(b, "d", 32, 1,
                                                   SVSIM_NET_INPUT, 1);
      const uint32_t q   = svsim_desc_add_port_net(b, "q", 32, 1,
                                                   SVSIM_NET_OUTPUT
                                                   | SVSIM_NET_FFW, 2);
      const uint32_t y   = svsim_desc_add_port_net(b, "y", 32, 1,
                                                   SVSIM_NET_OUTPUT, 3);
      (void)svsim_desc_add_net(b, "m", 16, 4, SVSIM_NET_FFW, 4);
      const uint32_t w0  = svsim_desc_add_net(b, "w0", 32, 1, 0, 5);

      const uint32_t e = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 0, &q, 1, &y, 1,
                          SVSIM_NONE, 0);
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, &y, 1, &w0, 1,
                          SVSIM_NONE, 1);
      svsim_desc_add_cone(b, SVSIM_CONE_FF, 0, 0, 2, &d, 1, &q, 1, e, 2);

      size_t size;
      void *blob = svsim_desc_finish(b, &size);
      svsim_desc_builder_free(b);

      // Second module with 3000 nets (nports == 0) to push meta_slab >= 256 KB
      svsim_desc_builder_t *pb = svsim_desc_builder_new("ownpad");
      for (uint32_t i = 0; i < 3000; i++) {
         char name[32];
         snprintf(name, sizeof(name), "p%u", i);
         svsim_desc_add_net(pb, name, 8, 1, 0, i);
      }
      size_t psize;
      void *pblob = svsim_desc_finish(pb, &psize);
      svsim_desc_builder_free(pb);

      // Early free before finish (own_ctx == true, meta_slab == NULL)
      {
         tkernel_t k0;
         tk_init(&k0);
         rt_svsim_module_t *mod0 = rt_svsim_add_module(k0.mgr, blob, size);
         rt_svsim_module_set_chunk(mod0, 0, tcnn_noop, NULL);
         (void)rt_svsim_add_own_instance(k0.mgr, mod0, NULL, NULL);
         tk_free(&k0);
      }

      tkernel_t k;
      tk_init(&k);
      town_ctx_state_t st = { .hp_pass = (pass == 0) };
      rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
      rt_svsim_module_set_chunk(mod, 0, town_ctx_chunk, &st);
      rt_svsim_module_t *pmod = rt_svsim_add_module(k.mgr, pblob, psize);
      rt_svsim_module_set_chunk(pmod, 0, tcnn_noop, NULL);

      const uint32_t nnets = rt_svsim_module_desc(mod)->hdr->nnets;
      sig_shared_t **sigs0 = xcalloc_array(nnets, sizeof(sig_shared_t *));
      sig_shared_t **sigs1 = xcalloc_array(nnets, sizeof(sig_shared_t *));
      const int sclk = fake_sig(1, 0, 0);
      const int sd0  = fake_sig(32, 0x12345678u, 0);
      const int sd1  = fake_sig(32, 0xabcdef01u, 0);
      sigs0[clk] = &(fake_sigs[sclk]->shared);
      sigs0[d]   = &(fake_sigs[sd0]->shared);
      sigs1[clk] = &(fake_sigs[sclk]->shared);
      sigs1[d]   = &(fake_sigs[sd1]->shared);

      st.old_addr[0] = (uintptr_t)rt_svsim_add_own_instance(k.mgr, mod, sigs0,
                                                            NULL);
      st.old_addr[1] = (uintptr_t)rt_svsim_add_own_instance(k.mgr, mod, sigs1,
                                                            NULL);
      (void)rt_svsim_add_own_instance(k.mgr, pmod, NULL, NULL);
      free(sigs0);
      free(sigs1);

      ck_assert(rt_svsim_finish_now(k.mgr));
      tk_reset(&k);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

      // Both instances ran during reset so their packed contexts are recorded
      ck_assert_ptr_nonnull(st.packed_ctx[0]);
      ck_assert_ptr_nonnull(st.packed_ctx[1]);
      ck_assert_ptr_ne(st.packed_ctx[0], st.packed_ctx[1]);

      // Trigger posedge clk -> sample -> commit -> comb chain y -> w0
      const uint64_t one = 1, zero = 0;
      ((uint64_t *)fake_sigs[sclk]->shared.data)[0] = 1;
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(st.packed_ctx[0], clk),
                       &one, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
      ck_assert(rt_svsim_has_commits(k.mgr));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_NBA));

      const uint64_t exp_d[2] = { 0x12345678u, 0xabcdef01u };
      for (int i = 0; i < 2; i++) {
         uint64_t va = 0, vb = 0;
         const uint64_t exp_y = exp_d[i] ^ 0x55aa55aau;
         const uint64_t exp_w = (exp_y + 1) & 0xffffffffu;
         rt_svsim_net_value(k.mgr, rt_svsim_net_id(st.packed_ctx[i], q),
                            &va, &vb);
         ck_assert_uint_eq(va, exp_d[i]);
         ck_assert_uint_eq(vb, 0);
         rt_svsim_net_value(k.mgr, rt_svsim_net_id(st.packed_ctx[i], y),
                            &va, &vb);
         ck_assert_uint_eq(va, exp_y);
         ck_assert_uint_eq(vb, 0);
         rt_svsim_net_value(k.mgr, rt_svsim_net_id(st.packed_ctx[i], w0),
                            &va, &vb);
         ck_assert_uint_eq(va, exp_w);
         ck_assert_uint_eq(vb, 0);
         ck_assert(st.saw_dirty[i]);
      }

      tk_free(&k);
      free(blob);
      free(pblob);
   }

   if (saved_copy != NULL) {
      setenv("NVC_SVSIM_HUGEPAGE", saved_copy, 1);
      free(saved_copy);
   }
   else
      setenv("NVC_SVSIM_HUGEPAGE", "", 1);
}
END_TEST

typedef struct {
   svsim_inst_ctx_t *ctx;
   uint32_t          off[11];
   bool              use_fast_mark;
   bool              saw_reset_slow;
   bool              saw_normal_fast;
   bool              saw_hold_slow;
   uint32_t          c1_runs;
} tl0_hdr_state_t;

// Nets of l0hdr test module:
//   0: clk (input)
//   1: d (input, 8b)
//   2: mid (internal, 8b; 1 comb reader c1, no FF -> SVSIM_MARK_WORD_NOFF)
//   3: mid_ff (internal, 8b; 1 comb reader c2 + FF ff0 -> SVSIM_MARK_WORD)
//   4: only_ff (internal, 8b; no comb reader, FF ff0 -> SVSIM_MARK_NONE)
//   5: out1 (PUB, 8b -> SVSIM_MARK_SLOW)
//   6: out2 (PUB, 8b -> SVSIM_MARK_SLOW)
//   7: q (PUB | FFW, 8b)
//   8: cyc_a (internal, 8b; SCC with cyc_b -> held cone)
//   9: cyc_b (internal, 8b; SCC with cyc_a -> held cone)
//  10: out_cyc (PUB, 8b)
static int32_t tl0_hdr_chunk(void *aux, svsim_inst_ctx_t *ctx, uint32_t local,
                             uint32_t mode)
{
   tl0_hdr_state_t *st = aux;
   st->ctx = ctx;

   uint64_t *dirty_w = (uint64_t *)((char *)ctx + ctx->dirty_rel);
   svsim_l0_hdr_t *hdr =
      (svsim_l0_hdr_t *)((char *)dirty_w - SVSIM_L0_HDR_OFF);

   ck_assert_uint_eq((uintptr_t)dirty_w & 63u, 0);
   ck_assert_uint_eq((uintptr_t)hdr & 63u, 0);
   ck_assert_ptr_nonnull(hdr->s);

   if (mode == SVSIM_MODE_RESET && hdr->mark_slow != 0)
      st->saw_reset_slow = true;

   uint64_t *a = ctx->a_base;
   uint64_t *b = (uint64_t *)((char *)ctx->a_base + ctx->plane_delta);
   const uint32_t *o = st->off;

   if (local == 0) {
      // c0: d -> mid, mid_ff, only_ff
      if (mode != SVSIM_MODE_RESET && hdr->mark_slow == 0)
         st->saw_normal_fast = true;
      const uint64_t dv = a[o[1]];
      const uint64_t m_val = (dv + 1) & 0xffu;
      if (a[o[2]] != m_val || b[o[2]] != 0) {
         a[o[2]] = m_val;
         b[o[2]] = 0;
         if (st->use_fast_mark && mode != SVSIM_MODE_RESET) {
            const svsim_mtab_t *e = (const svsim_mtab_t *)ctx->marks + 2;
            ck_assert_uint_eq(e->kind, SVSIM_MARK_WORD_NOFF);
            ck_assert_uint_eq(hdr->mark_slow, 0);
            dirty_w[e->w] |= e->mask;
            hdr->s[e->w >> 6] |= UINT64_C(1) << (e->w & 63);
            if (e->w < hdr->lo)
               hdr->lo = e->w;
         }
         else
            x_svsim_mark(ctx, 2);
      }
      const uint64_t mf_val = (dv + 2) & 0xffu;
      if (a[o[3]] != mf_val || b[o[3]] != 0) {
         a[o[3]] = mf_val;
         b[o[3]] = 0;
         x_svsim_mark(ctx, 3);
      }
      const uint64_t of_val = (dv + 3) & 0xffu;
      if (a[o[4]] != of_val || b[o[4]] != 0) {
         a[o[4]] = of_val;
         b[o[4]] = 0;
         x_svsim_mark(ctx, 4);
      }
   }
   else if (local == 1) {
      // c1: mid -> out1
      if (mode != SVSIM_MODE_RESET)
         st->c1_runs++;
      const uint64_t v = (a[o[2]] ^ 0x5au) & 0xffu;
      if (a[o[5]] != v || b[o[5]] != 0) {
         a[o[5]] = v;
         b[o[5]] = 0;
         x_svsim_mark(ctx, 5);
      }
   }
   else if (local == 2) {
      // c2: mid_ff -> out2
      const uint64_t v = (a[o[3]] ^ 0xa5u) & 0xffu;
      if (a[o[6]] != v || b[o[6]] != 0) {
         a[o[6]] = v;
         b[o[6]] = 0;
         x_svsim_mark(ctx, 6);
      }
   }
   else if (local == 3) {
      // h0 (held SCC cone): d, cyc_a -> cyc_b
      if (mode != SVSIM_MODE_RESET && hdr->mark_slow != 0)
         st->saw_hold_slow = true;
      const uint64_t v = (a[o[1]] ^ 0x33u) & 0xffu;
      if (a[o[9]] != v || b[o[9]] != 0) {
         a[o[9]] = v;
         b[o[9]] = 0;
         x_svsim_mark(ctx, 9);
      }
   }
   else if (local == 4) {
      // h1 (held SCC cone): cyc_b -> cyc_a, out_cyc
      const uint64_t v = a[o[9]] & 0xffu;
      if (a[o[8]] != v || b[o[8]] != 0) {
         a[o[8]] = v;
         b[o[8]] = 0;
         x_svsim_mark(ctx, 8);
      }
      if (a[o[10]] != v || b[o[10]] != 0) {
         a[o[10]] = v;
         b[o[10]] = 0;
         x_svsim_mark(ctx, 10);
      }
   }
   else if (local == 5) {
      // ff0: sample/commit q <= mid_ff + only_ff
      uint64_t *na = (uint64_t *)((char *)ctx->a_base + ctx->next_delta);
      uint64_t *nb = (uint64_t *)((char *)na + ctx->ff_plane_delta);
      if (mode == SVSIM_MODE_SAMPLE || mode == SVSIM_MODE_SAMPLE_FAST) {
         na[o[7]] = (a[o[3]] + a[o[4]]) & 0xffu;
         nb[o[7]] = 0;
      }
      else if (mode == SVSIM_MODE_COMMIT) {
         if (a[o[7]] != na[o[7]] || b[o[7]] != nb[o[7]]) {
            a[o[7]] = na[o[7]];
            b[o[7]] = nb[o[7]];
            x_svsim_mark(ctx, 7);
         }
      }
   }
   return SVSIM_OK;
}

START_TEST(test_rt_l0_hdr_and_mtab)
{
   // Verify svsim_l0_hdr_t placement (64B aligned, immediately before l0.w),
   // SVSIM_MARK_WORD_NOFF vs WORD vs NONE vs SLOW, mark_slow toggling during
   // in_reset and mark_hold, fast-path marking via ctx->marks and hdr, and
   // svsim_mtab_update switching SVSIM_MARK_WORD_NOFF -> SVSIM_MARK_SLOW
   // when a net becomes watched.  Tested in both huge-page meta_slab (pass 0)
   // and heap meta_slab + stack-owned ctx (pass 1).
   const char *saved_hp = getenv("NVC_SVSIM_HUGEPAGE");
   char *saved_copy = saved_hp != NULL ? xstrdup(saved_hp) : NULL;

   for (int pass = 0; pass < 2; pass++) {
      setenv("NVC_SVSIM_HUGEPAGE", pass == 0 ? "1" : "0", 1);

      svsim_desc_builder_t *b = svsim_desc_builder_new("l0hdr");
      const uint32_t clk     = svsim_desc_add_net(b, "clk", 1, 1,
                                                  SVSIM_NET_INPUT, 0);
      const uint32_t d       = svsim_desc_add_net(b, "d", 8, 1,
                                                  SVSIM_NET_INPUT, 1);
      const uint32_t mid     = svsim_desc_add_net(b, "mid", 8, 1, 0, 2);
      const uint32_t mid_ff  = svsim_desc_add_net(b, "mid_ff", 8, 1, 0, 3);
      const uint32_t only_ff = svsim_desc_add_net(b, "only_ff", 8, 1, 0, 4);
      const uint32_t out1    = svsim_desc_add_net(b, "out1", 8, 1,
                                                  SVSIM_NET_PUB
                                                  | SVSIM_NET_OUTPUT, 5);
      const uint32_t out2    = svsim_desc_add_net(b, "out2", 8, 1,
                                                  SVSIM_NET_PUB
                                                  | SVSIM_NET_OUTPUT, 6);
      const uint32_t q       = svsim_desc_add_net(b, "q", 8, 1,
                                                  SVSIM_NET_PUB
                                                  | SVSIM_NET_OUTPUT
                                                  | SVSIM_NET_FFW, 7);
      const uint32_t cyc_a   = svsim_desc_add_net(b, "cyc_a", 8, 1, 0, 8);
      const uint32_t cyc_b   = svsim_desc_add_net(b, "cyc_b", 8, 1, 0, 9);
      const uint32_t out_cyc = svsim_desc_add_net(b, "out_cyc", 8, 1,
                                                  SVSIM_NET_PUB
                                                  | SVSIM_NET_OUTPUT, 10);

      const uint32_t e_clk = svsim_desc_add_edge(b, clk, SVSIM_EDGE_POS, false);

      const uint32_t c0_wr[] = { mid, mid_ff, only_ff };
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 0, &d, 1, c0_wr, 3,
                          SVSIM_NONE, 0);
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 1, &mid, 1, &out1, 1,
                          SVSIM_NONE, 1);
      svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, 0, 0, 2, &mid_ff, 1, &out2, 1,
                          SVSIM_NONE, 2);
      const uint32_t h0_rd[] = { d, cyc_a };
      svsim_desc_add_cone(b, SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, 0, 3,
                          h0_rd, 2, &cyc_b, 1, SVSIM_NONE, 3);
      const uint32_t h1_wr[] = { cyc_a, out_cyc };
      svsim_desc_add_cone(b, SVSIM_CONE_COMB, SVSIM_CF_RESET_RUN, 0, 4,
                          &cyc_b, 1, h1_wr, 2, SVSIM_NONE, 4);
      const uint32_t ff_rd[] = { mid_ff, only_ff };
      svsim_desc_add_cone(b, SVSIM_CONE_FF, 0, 0, 5, ff_rd, 2, &q, 1, e_clk, 5);

      size_t size;
      void *blob = svsim_desc_finish(b, &size);
      svsim_desc_builder_free(b);

      // Padding module in pass 0 to trigger huge-page meta_slab
      void *pblob = NULL;
      size_t psize = 0;
      if (pass == 0) {
         svsim_desc_builder_t *pb = svsim_desc_builder_new("l0pad");
         for (uint32_t i = 0; i < 3000; i++) {
            char name[32];
            snprintf(name, sizeof(name), "p%u", i);
            svsim_desc_add_net(pb, name, 8, 1, 0, i);
         }
         pblob = svsim_desc_finish(pb, &psize);
         svsim_desc_builder_free(pb);
      }

      tkernel_t k;
      tk_init(&k);
      tl0_hdr_state_t st = { .use_fast_mark = true };
      rt_svsim_module_t *mod = rt_svsim_add_module(k.mgr, blob, size);
      rt_svsim_module_set_chunk(mod, 0, tl0_hdr_chunk, &st);

      const svsim_desc_t *desc = rt_svsim_module_desc(mod);
      const uint32_t nnets = desc->hdr->nnets;
      for (uint32_t i = 0; i < nnets; i++)
         st.off[i] = desc->nets[i].offset;
      sig_shared_t **sigs = xcalloc_array(nnets, sizeof(sig_shared_t *));
      const int sclk = fake_sig(1, 0, 0);
      const int sd   = fake_sig(8, 0x10, 0);
      const int smid = fake_sig(8, 0, 0);
      sigs[clk] = &(fake_sigs[sclk]->shared);
      sigs[d]   = &(fake_sigs[sd]->shared);
      sigs[mid] = &(fake_sigs[smid]->shared);

      svsim_inst_ctx_t stack_ctx = {};
      if (pass == 0) {
         (void)rt_svsim_add_own_instance(k.mgr, mod, sigs, NULL);
         rt_svsim_module_t *pmod = rt_svsim_add_module(k.mgr, pblob, psize);
         rt_svsim_module_set_chunk(pmod, 0, tcnn_noop, NULL);
         (void)rt_svsim_add_own_instance(k.mgr, pmod, NULL, NULL);
      }
      else
         rt_svsim_add_instance(k.mgr, mod, &stack_ctx, sigs, NULL, NULL);
      free(sigs);

      ck_assert(rt_svsim_finish_now(k.mgr));
      tk_reset(&k);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

      ck_assert_ptr_nonnull(st.ctx);
      ck_assert(st.saw_reset_slow);

      // Verify mark table kinds before any observer is attached
      const svsim_mtab_t *mtab = (const svsim_mtab_t *)st.ctx->marks;
      ck_assert_uint_eq(mtab[mid].kind, SVSIM_MARK_WORD_NOFF);
      ck_assert_uint_eq(mtab[mid].ff_lo, mtab[mid].ff_hi);
      ck_assert_uint_eq(mtab[mid_ff].kind, SVSIM_MARK_WORD);
      ck_assert_uint_lt(mtab[mid_ff].ff_lo, mtab[mid_ff].ff_hi);
      ck_assert_uint_eq(mtab[only_ff].kind, SVSIM_MARK_NONE);
      ck_assert_uint_eq(mtab[out1].kind, SVSIM_MARK_SLOW);

      // Verify hdr->mark_slow is 0 after reset
      uint64_t *dirty_w = (uint64_t *)((char *)st.ctx + st.ctx->dirty_rel);
      svsim_l0_hdr_t *hdr =
         (svsim_l0_hdr_t *)((char *)dirty_w - SVSIM_L0_HDR_OFF);
      ck_assert_uint_eq(hdr->mark_slow, 0);

      // Drive a change on d: exercises fast-path mark on mid, normal eval
      // (mark_slow == 0), and held SCC cone (mark_slow == 1 -> 0)
      const uint64_t d1 = 0x20, zero = 0;
      ((uint64_t *)fake_sigs[sd]->shared.data)[0] = d1;
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(st.ctx, d), &d1, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

      ck_assert(st.saw_normal_fast);
      ck_assert(st.saw_hold_slow);
      ck_assert_uint_eq(hdr->mark_slow, 0);
      ck_assert_uint_ge(st.c1_runs, 1);

      uint64_t va = 0, vb = 0;
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(st.ctx, out1), &va, &vb);
      ck_assert_uint_eq(va, ((d1 + 1) ^ 0x5au) & 0xffu);
      ck_assert_uint_eq(vb, 0);
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(st.ctx, out_cyc), &va, &vb);
      ck_assert_uint_eq(va, (d1 ^ 0x33u) & 0xffu);
      ck_assert_uint_eq(vb, 0);

      // Direct x_svsim_mark on SVSIM_MARK_WORD_NOFF sets dirty_w, hdr->s, hdr->lo
      const uint32_t prev_runs = st.c1_runs;
      x_svsim_mark(st.ctx, mid);
      ck_assert_uint_ne(dirty_w[mtab[mid].w] & mtab[mid].mask, 0);
      ck_assert_uint_ne(hdr->s[mtab[mid].w >> 6]
                        & (UINT64_C(1) << (mtab[mid].w & 63)), 0);
      ck_assert_uint_le(hdr->lo, mtab[mid].w);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      ck_assert_uint_eq(st.c1_runs, prev_runs + 1);

      // Attach a kernel observer to mid: svsim_mtab_update must switch
      // SVSIM_MARK_WORD_NOFF -> SVSIM_MARK_SLOW
      rt_model_t *m = model_new(get_jit(), NULL);
      *rt_svsim_model_ref(m) = k.mgr;
      rt_svsim_on_observer_attached(m, fake_sigs[smid]);
      *rt_svsim_model_ref(m) = NULL;
      model_free(m);

      ck_assert_uint_eq(mtab[mid].kind, SVSIM_MARK_SLOW);

      // Further changes still work cleanly via slow path
      st.use_fast_mark = false;
      const uint64_t d2 = 0x42;
      ((uint64_t *)fake_sigs[sd]->shared.data)[0] = d2;
      rt_svsim_ingress(k.mgr, rt_svsim_net_id(st.ctx, d), &d2, &zero, false);
      ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
      rt_svsim_net_value(k.mgr, rt_svsim_net_id(st.ctx, out1), &va, &vb);
      ck_assert_uint_eq(va, ((d2 + 1) ^ 0x5au) & 0xffu);

      tk_free(&k);
      free(blob);
      free(pblob);
   }

   if (saved_copy != NULL) {
      setenv("NVC_SVSIM_HUGEPAGE", saved_copy, 1);
      free(saved_copy);
   }
   else
      setenv("NVC_SVSIM_HUGEPAGE", "", 1);
}
END_TEST

typedef struct {
   uint32_t rm_runs;
   uint32_t rb_runs;
   uint32_t p_runs;
   uint32_t ff0_runs;
   uint32_t ff1_runs;
} tslink_state_t;

static tslink_state_t *tslink_st;

static void tset_wide(tmod_t *tm, svsim_inst_ctx_t *ctx, uint32_t k,
                      const uint64_t *a, const uint64_t *b)
{
   const uint32_t nw = (tm->d->nets[k].width + 63) / 64;
   const uint64_t top = tmask(tm, k);
   const bool two = !!(tm->d->nets[k].flags & SVSIM_NET_TWO_STATE);
   uint64_t *pa = tn_a(tm, ctx, k);
   uint64_t *pb = two ? NULL : tn_b(tm, ctx, k);
   bool changed = false;
   for (uint32_t w = 0; w < nw; w++) {
      const uint64_t msk = (w + 1 == nw) ? top : ~UINT64_C(0);
      const uint64_t va = a[w] & msk;
      const uint64_t vb = (b != NULL && !two) ? (b[w] & msk) : 0;
      const uint64_t ca = two ? (va & ~vb) : va;
      if (pa[w] != ca || (!two && pb[w] != vb)) {
         pa[w] = ca;
         if (!two)
            pb[w] = vb;
         changed = true;
      }
   }
   if (changed)
      rt_svsim_mark(ctx, k);
}

static tinst_t *tinst_new_off(rt_svsim_mgr_t *mgr, tmod_t *tm,
                              const tnet_t *nets, const int *sigs,
                              const int32_t *offs)
{
   tinst_t *ti = xcalloc(sizeof(tinst_t));
   sig_shared_t *ss[MAX_TNETS];
   for (uint32_t i = 0; i < tm->nnets; i++) {
      const int si = sigs != NULL ? sigs[i] : nets[i].sig;
      ss[i] = si >= 0 ? &(fake_sigs[si]->shared) : NULL;
   }
   rt_svsim_add_instance(mgr, tm->mod, &(ti->ctx), ss, offs, ti->slots);
   return ti;
}

static uint64_t slk_in_a[3], slk_in_b[3];

CONE_FN(slk_drv_c0)
{
   (void)mode;
   tset_wide(tm, ctx, 0, slk_in_a + 0, slk_in_b + 0);
   return SVSIM_OK;
}

CONE_FN(slk_drv_c1)
{
   (void)mode;
   tset_wide(tm, ctx, 0, slk_in_a + 1, slk_in_b + 1);
   return SVSIM_OK;
}

CONE_FN(slk_drv_c2a)
{
   (void)mode;
   tset_wide(tm, ctx, 0, slk_in_a + 2, slk_in_b + 2);
   return SVSIM_OK;
}

CONE_FN(slk_drv_c2b)
{
   (void)mode;
   const uint64_t va = slk_in_a[2] >> 16, vb = slk_in_b[2] >> 16;
   tset_wide(tm, ctx, 0, &va, &vb);
   return SVSIM_OK;
}

CONE_FN(slk_obs_p)
{
   (void)tm; (void)ctx;
   if (mode != SVSIM_MODE_RESET)
      tslink_st->p_runs++;
   return SVSIM_OK;
}

CONE_FN(slk_obs_rm)
{
   (void)tm; (void)ctx;
   if (mode != SVSIM_MODE_RESET)
      tslink_st->rm_runs++;
   return SVSIM_OK;
}

CONE_FN(slk_obs_rb)
{
   (void)tm; (void)ctx;
   if (mode != SVSIM_MODE_RESET)
      tslink_st->rb_runs++;
   return SVSIM_OK;
}

START_TEST(test_rt_slink_map_and_wide)
{
   // Wide 160-bit bus bridged via multi-level slink_up (C1(straddle),C2a -> M;
   // C0,M,C2b -> P) and multi-level slink_dn (P -> R_mid(112b) -> R_bit(bit 64)).
   tkernel_t k;
   tk_init(&k);
   tslink_state_t st = {};
   tslink_st = &st;

   const int sbus = fake_sig(160, 0, 0);
   const tnet_t n_48[]  = {{ "c", 48, 0, false, sbus }};
   const tnet_t n_64[]  = {{ "c", 64, 0, false, sbus }};
   const tnet_t n_16[]  = {{ "c", 16, 0, false, sbus }};
   const tnet_t n_32[]  = {{ "c", 32, 0, false, sbus }};
   const tnet_t n_80[]  = {{ "m", 80, 0, false, sbus },
                           { "d",  1, 0, false, -1 }};
   const tnet_t n_160[] = {{ "p", 160, 0, false, sbus },
                           { "d",   1, 0, false, -1 }};
   const tnet_t n_112[] = {{ "r", 112, 0, false, sbus },
                           { "d",   1, 0, false, -1 }};
   const tnet_t n_1[]   = {{ "b",   1, 0, false, sbus },
                           { "d",   1, 0, false, -1 }};

   const tcone_t c_drv0[]  = {{ SVSIM_CONE_ASSIGN, 0, {}, 0, {0}, 1, -1, slk_drv_c0 }};
   const tcone_t c_drv1[]  = {{ SVSIM_CONE_ASSIGN, 0, {}, 0, {0}, 1, -1, slk_drv_c1 }};
   const tcone_t c_drv2a[] = {{ SVSIM_CONE_ASSIGN, 0, {}, 0, {0}, 1, -1, slk_drv_c2a }};
   const tcone_t c_drv2b[] = {{ SVSIM_CONE_ASSIGN, 0, {}, 0, {0}, 1, -1, slk_drv_c2b }};
   const tcone_t c_m[]     = {{ SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, {0}, 1, {1}, 1, -1, slk_obs_p }};
   const tcone_t c_p[]     = {{ SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, {0}, 1, {1}, 1, -1, slk_obs_p }};
   const tcone_t c_rm[]    = {{ SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, {0}, 1, {1}, 1, -1, slk_obs_rm }};
   const tcone_t c_rb[]    = {{ SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, {0}, 1, {1}, 1, -1, slk_obs_rb }};

   tmod_t *m_c0  = tmod_new(k.mgr, "c0",  n_48,  1, NULL, 0, c_drv0,  1);
   tmod_t *m_c1  = tmod_new(k.mgr, "c1",  n_64,  1, NULL, 0, c_drv1,  1);
   tmod_t *m_c2a = tmod_new(k.mgr, "c2a", n_16,  1, NULL, 0, c_drv2a, 1);
   tmod_t *m_c2b = tmod_new(k.mgr, "c2b", n_32,  1, NULL, 0, c_drv2b, 1);
   tmod_t *m_m   = tmod_new(k.mgr, "mm",  n_80,  2, NULL, 0, c_m,     1);
   tmod_t *m_p   = tmod_new(k.mgr, "pp",  n_160, 2, NULL, 0, c_p,     1);
   tmod_t *m_rm  = tmod_new(k.mgr, "rm",  n_112, 2, NULL, 0, c_rm,    1);
   tmod_t *m_rb  = tmod_new(k.mgr, "rb",  n_1,   2, NULL, 0, c_rb,    1);

   // MSB-first offsets in 160-bit sig:
   // C0=[159:112] off=0 w=48; C1=[111:48] off=48 w=64 (straddles bit 64!);
   // C2a=[47:32] off=112 w=16; C2b=[31:0] off=128 w=32;
   // M=[111:32] off=48 w=80; P=[159:0] off=0 w=160;
   // R_mid=[143:32] off=16 w=112; R_bit=[64] off=95 w=1
   const int32_t o0[] = { 0 }, o1[] = { 48 }, o2a[] = { 112 }, o2b[] = { 128 };
   const int32_t om[] = { 48, 0 }, op[] = { 0, 0 }, orm[] = { 16, 0 }, orb[] = { 95, 0 };

   tinst_t *i_c0  = tinst_new_off(k.mgr, m_c0,  n_48,  NULL, o0);
   tinst_t *i_c1  = tinst_new_off(k.mgr, m_c1,  n_64,  NULL, o1);
   tinst_t *i_c2a = tinst_new_off(k.mgr, m_c2a, n_16,  NULL, o2a);
   tinst_t *i_c2b = tinst_new_off(k.mgr, m_c2b, n_32,  NULL, o2b);
   tinst_t *i_m   = tinst_new_off(k.mgr, m_m,   n_80,  NULL, om);
   tinst_t *i_p   = tinst_new_off(k.mgr, m_p,   n_160, NULL, op);
   tinst_t *i_rm  = tinst_new_off(k.mgr, m_rm,  n_112, NULL, orm);
   tinst_t *i_rb  = tinst_new_off(k.mgr, m_rb,  n_1,   NULL, orb);

   ck_assert(rt_svsim_finish_now(k.mgr));
   rt_svsim_stats_t rts;
   rt_svsim_get_stats(k.mgr, &rts);
   ck_assert_int_eq(rts.slink_up, 5);   // C1,C2a -> M; C0,M,C2b -> P
   ck_assert_int_eq(rts.slink_dn, 2);   // P -> R_mid -> R_bit
   ck_assert_int_eq(rts.npub, 0);
   ck_assert_int_eq(rts.nwatched, 0);

   memset(slk_in_a, 0, sizeof(slk_in_a));
   memset(slk_in_b, 0, sizeof(slk_in_b));
   tk_reset(&k);

   // Value 1: C0=0x112233445566 (bits[159:112]), C1=0xaaaabbbbccccdddd (bits[111:48]),
   // C2a=0xfeed (bits[47:32]), C2b=0x12345678 (bits[31:0]); plus X bit on bit 64
   slk_in_a[0] = UINT64_C(0x112233445566);
   slk_in_a[1] = UINT64_C(0xaaaabbbbccccdddd);
   slk_in_b[1] = UINT64_C(1) << 16;   // bit 16 of C1 = bit 64 of P
   slk_in_a[2] = UINT64_C(0x12345678) << 16 | UINT64_C(0xfeed);
   slk_in_b[2] = UINT64_C(0x00ff) << 16;

   const uint32_t g_c0 = rt_svsim_net_id(&(i_c0->ctx), 0);
   const uint32_t g_c1 = rt_svsim_net_id(&(i_c1->ctx), 0);
   const uint32_t g_c2a = rt_svsim_net_id(&(i_c2a->ctx), 0);
   const uint32_t g_c2b = rt_svsim_net_id(&(i_c2b->ctx), 0);
   const uint32_t g_p = rt_svsim_net_id(&(i_p->ctx), 0);
   const uint32_t g_rm = rt_svsim_net_id(&(i_rm->ctx), 0);
   const uint32_t g_rb = rt_svsim_net_id(&(i_rb->ctx), 0);

   // Trigger continuous assignments directly via rt_svsim_ingress? No, push via
   // driving cones using direct net writes + rt_svsim_mark via eval on change:
   // re-evaluate assign cones by changing fake ingress or calling chunk through mark.
   tset_wide(m_c0,  &(i_c0->ctx),  0, slk_in_a + 0, slk_in_b + 0);
   tset_wide(m_c1,  &(i_c1->ctx),  0, slk_in_a + 1, slk_in_b + 1);
   tset_wide(m_c2a, &(i_c2a->ctx), 0, slk_in_a + 2, slk_in_b + 2);
   {
      const uint64_t va = slk_in_a[2] >> 16, vb = slk_in_b[2] >> 16;
      tset_wide(m_c2b, &(i_c2b->ctx), 0, &va, &vb);
   }
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

   // Expected 160-bit P value:
   // P bits [47:0]    = {C2b[31:0], C2a[15:0]}? Wait: sig_off MSB-first!
   // C0 off=0..48     -> P bits [159:112] = lsb 112 (word1[63:48] + word2[31:0])
   // C1 off=48..112   -> P bits [111:48]  = lsb 48  (word0[63:48] + word1[47:0])
   // C2a off=112..128 -> P bits [47:32]   = lsb 32  (word0[47:32])
   // C2b off=128..160 -> P bits [31:0]    = lsb 0   (word0[31:0])
   uint64_t pa[3] = {}, pb[3] = {};
   rt_svsim_net_value(k.mgr, g_p, pa, pb);
   ck_assert_uint_eq(pa[0], (UINT64_C(0xdddd) << 48) | (UINT64_C(0xfeed) << 32)
                             | UINT64_C(0x12345678));
   ck_assert_uint_eq(pa[1], (UINT64_C(0x5566) << 48) | UINT64_C(0xaaaabbbbcccc));
   ck_assert_uint_eq(pa[2], UINT64_C(0x11223344));
   ck_assert_uint_eq(pb[0], UINT64_C(0x00ff));
   ck_assert_uint_eq(pb[1], UINT64_C(1));
   ck_assert_uint_eq(pb[2], 0);

   // R_mid = P[143:32] (112 bits: R_mid[111:80]=C0[31:0]=0x33445566,
   //                    R_mid[79:16]=C1=0xaaaabbbbccccdddd, R_mid[15:0]=C2a=0xfeed)
   uint64_t rma[2] = {}, rmb[2] = {};
   rt_svsim_net_value(k.mgr, g_rm, rma, rmb);
   ck_assert_uint_eq(rma[0], (UINT64_C(0xbbbbccccdddd) << 16)
                              | UINT64_C(0xfeed));
   ck_assert_uint_eq(rma[1], (UINT64_C(0x33445566) << 16) | UINT64_C(0xaaaa));
   ck_assert_uint_eq(rmb[0], UINT64_C(1) << 32);
   ck_assert_uint_eq(rmb[1], 0);

   uint64_t rba = 0, rbb = 0;
   rt_svsim_net_value(k.mgr, g_rb, &rba, &rbb);
   ck_assert_uint_eq(rba, 0);
   ck_assert_uint_eq(rbb, 1);

   const uint32_t rm_prev = st.rm_runs, rb_prev = st.rb_runs;
   // Change ONLY C2b (outside both R_mid and R_bit) -> filter must prevent runs!
   {
      const uint64_t va = UINT64_C(0x87654321), vb = 0;
      tset_wide(m_c2b, &(i_c2b->ctx), 0, &va, &vb);
   }
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(st.rm_runs, rm_prev);
   ck_assert_uint_eq(st.rb_runs, rb_prev);

   // Change ONLY bit 0 of C0 (inside R_mid[111:80], outside R_bit) -> R_mid runs, R_bit does not
   slk_in_a[0] ^= UINT64_C(1);
   tset_wide(m_c0, &(i_c0->ctx), 0, slk_in_a + 0, slk_in_b + 0);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(st.rm_runs, rm_prev + 1);
   ck_assert_uint_eq(st.rb_runs, rb_prev);

   (void)g_c0; (void)g_c1; (void)g_c2a; (void)g_c2b;
   tk_free(&k);
   free(i_c0); free(i_c1); free(i_c2a); free(i_c2b);
   free(i_m); free(i_p); free(i_rm); free(i_rb);
   TFREE_MOD(m_c0); TFREE_MOD(m_c1); TFREE_MOD(m_c2a); TFREE_MOD(m_c2b);
   TFREE_MOD(m_m); TFREE_MOD(m_p); TFREE_MOD(m_rm); TFREE_MOD(m_rb);
}
END_TEST

CONE_FN(slk_ff_inc)
{
   uint64_t *na = (uint64_t *)((char *)ctx->a_base + ctx->next_delta);
   uint64_t *nb = (uint64_t *)((char *)na + ctx->ff_plane_delta);
   const uint32_t o2 = tm->d->nets[2].offset;
   if (mode == SVSIM_MODE_SAMPLE || mode == SVSIM_MODE_SAMPLE_FAST) {
      na[o2] = ctx->a_base[o2] + 1;
      nb[o2] = 0;
   }
   else if (mode == SVSIM_MODE_COMMIT) {
      if (ctx->a_base[o2] != na[o2]) {
         ctx->a_base[o2] = na[o2];
         *(uint64_t *)((char *)(ctx->a_base + o2) + ctx->plane_delta) = 0;
         rt_svsim_mark(ctx, 2);
      }
   }
   return SVSIM_OK;
}

START_TEST(test_rt_slink_safety_and_edges)
{
   // 1. 2-state zero_b (MEM_RO) safety (4s P -> 2s C and 4s+2s -> 2s P)
   // 2. Clock edges through wide parent slink_dn (bit 0 and bit 65 of 128b bus)
   // 3. Multi-driver overlap rejection (two overlapping writers must NOT link)
   // 4. SVSIM_NET_FORCED skips slink writes
   tkernel_t k;
   tk_init(&k);

   // Subcase 1 & 2: 128-bit input parent P -> 1-bit posedge clk0 (bit 0, off=127),
   // 1-bit negedge clk65 (bit 65, off=62), and 4-bit 2-state child data (off=4)
   const int sp128 = fake_sig(128, 0, 0);
   const tnet_t n_bus[] = {{ "p", 128, SVSIM_NET_INPUT, false, sp128 }};
   tmod_t *m_p128 = tmod_new(k.mgr, "p128", n_bus, 1, NULL, 0, NULL, 0);

   const tnet_t n_ff_pos[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, sp128 },
      { "rst", 1, SVSIM_NET_INPUT | SVSIM_NET_TWO_STATE, false, -1 },
      { "q",   8, SVSIM_NET_FFW, false, -1 },
   };
   const tedge_t e_pos[] = {{ 0, SVSIM_EDGE_POS, false }};
   const tcone_t c_pos[] = {{ SVSIM_CONE_FF, 0, {2}, 1, {2}, 1, 0, slk_ff_inc }};
   tmod_t *m_pos = tmod_new(k.mgr, "fpos", n_ff_pos, 3, e_pos, 1, c_pos, 1);

   const tnet_t n_ff_neg[] = {
      { "clk", 1, SVSIM_NET_INPUT | SVSIM_NET_TWO_STATE, false, sp128 },
      { "rst", 1, SVSIM_NET_INPUT | SVSIM_NET_TWO_STATE, false, -1 },
      { "q",   8, SVSIM_NET_FFW, false, -1 },
   };
   const tedge_t e_neg[] = {{ 0, SVSIM_EDGE_NEG, false }};
   const tcone_t c_neg[] = {{ SVSIM_CONE_FF, 0, {2}, 1, {2}, 1, 0, slk_ff_inc }};
   tmod_t *m_neg = tmod_new(k.mgr, "fneg", n_ff_neg, 3, e_neg, 1, c_neg, 1);

   const tnet_t n_2s[] = {
      { "d2", 4, SVSIM_NET_TWO_STATE, false, sp128 },
      { "o2", 4, SVSIM_NET_TWO_STATE, false, -1 },
   };
   const tcone_t c_2s[] = {{ SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, {0}, 1, {1}, 1, -1, slk_obs_p }};
   tmod_t *m_2s = tmod_new(k.mgr, "c2s", n_2s, 2, NULL, 0, c_2s, 1);

   // Subcase 1b: 2-state 8-bit parent fed by 2s+4s children (tests zero_b RO on slink_up)
   const int su2s = fake_sig(8, 0, 0);
   const tnet_t n_up2s[] = {{ "p", 8, SVSIM_NET_TWO_STATE, false, su2s }};
   const tnet_t n_u4[]   = {{ "c", 4, 0, false, su2s }};
   const tnet_t n_u2[]   = {{ "c", 4, SVSIM_NET_TWO_STATE, false, su2s }};
   const tcone_t c_u0[]  = {{ SVSIM_CONE_ASSIGN, 0, {}, 0, {0}, 1, -1, slk_obs_p }};
   tmod_t *m_up2 = tmod_new(k.mgr, "up2", n_up2s, 1, NULL, 0, NULL, 0);
   tmod_t *m_u4  = tmod_new(k.mgr, "u4",  n_u4,   1, NULL, 0, c_u0, 1);
   tmod_t *m_u2  = tmod_new(k.mgr, "u2",  n_u2,   1, NULL, 0, c_u0, 1);

   // Subcase 3: Overlapping multi-driver conflict must NOT get slink_up/slink_dn
   const int scfl = fake_sig(8, 0, 0);
   const tnet_t n_cp[] = {{ "cp", 8, 0, false, scfl }};
   const tnet_t n_cw[] = {{ "cw", 4, 0, false, scfl }};
   const tcone_t c_cw[] = {{ SVSIM_CONE_ASSIGN, 0, {}, 0, {0}, 1, -1, slk_obs_p }};
   tmod_t *m_cp  = tmod_new(k.mgr, "cp",  n_cp, 1, NULL, 0, NULL, 0);
   tmod_t *m_cw1 = tmod_new(k.mgr, "cw1", n_cw, 1, NULL, 0, c_cw, 1);
   tmod_t *m_cw2 = tmod_new(k.mgr, "cw2", n_cw, 1, NULL, 0, c_cw, 1);

   const int32_t op128[] = { 0 };
   const int32_t opos[] = { 127, 0, 0 }, oneg[] = { 62, 0, 0 }, o2s[] = { 4, 0 };
   const int32_t oup[] = { 0 }, ou4[] = { 0 }, ou2[] = { 4 };
   const int32_t ocp[] = { 0 }, ocw1[] = { 0 }, ocw2[] = { 2 };

   tinst_t *ip128 = tinst_new_off(k.mgr, m_p128, n_bus,    NULL, op128);
   tinst_t *ipos  = tinst_new_off(k.mgr, m_pos,  n_ff_pos, NULL, opos);
   tinst_t *ineg  = tinst_new_off(k.mgr, m_neg,  n_ff_neg, NULL, oneg);
   tinst_t *i2s   = tinst_new_off(k.mgr, m_2s,   n_2s,     NULL, o2s);

   tinst_t *iup2  = tinst_new_off(k.mgr, m_up2,  n_up2s,   NULL, oup);
   tinst_t *iu4   = tinst_new_off(k.mgr, m_u4,   n_u4,     NULL, ou4);
   tinst_t *iu2   = tinst_new_off(k.mgr, m_u2,   n_u2,     NULL, ou2);

   tinst_t *icp   = tinst_new_off(k.mgr, m_cp,   n_cp,     NULL, ocp);
   tinst_t *icw1  = tinst_new_off(k.mgr, m_cw1,  n_cw,     NULL, ocw1);
   tinst_t *icw2  = tinst_new_off(k.mgr, m_cw2,  n_cw,     NULL, ocw2);

   tslink_state_t dummy_st = {};
   tslink_st = &dummy_st;
   ck_assert(rt_svsim_finish_now(k.mgr));
   rt_svsim_stats_t rts;
   rt_svsim_get_stats(k.mgr, &rts);
   ck_assert_int_eq(rts.slink_dn, 3);   // pos, neg, 2s only (NOT scfl!)
   ck_assert_int_eq(rts.slink_up, 2);   // u4, u2 -> up2 only (NOT cw1/cw2 -> cp!)

   tk_reset(&k);
   // Initialize FF q nets cleanly to 0
   const uint32_t g_p128 = rt_svsim_net_id(&(ip128->ctx), 0);
   const uint32_t g_qpos = rt_svsim_net_id(&(ipos->ctx), 2);
   const uint32_t g_qneg = rt_svsim_net_id(&(ineg->ctx), 2);
   const uint32_t g_d2s  = rt_svsim_net_id(&(i2s->ctx), 0);
   const uint32_t g_up2  = rt_svsim_net_id(&(iup2->ctx), 0);
   const uint32_t g_u4   = rt_svsim_net_id(&(iu4->ctx), 0);
   const uint32_t g_cneg = rt_svsim_net_id(&(ineg->ctx), 0);

   // Seed FF outputs to 0 cleanly
   uint64_t v0 = 0;
   rt_svsim_ingress(k.mgr, g_qpos, &v0, &v0, false);
   rt_svsim_ingress(k.mgr, g_qneg, &v0, &v0, false);

   // Test X -> zero_b safety on 4s P -> 2s C_2s + edge transitions
   uint64_t bus_a[2] = { 0, UINT64_C(0x5) << 56 };
   uint64_t bus_b[2] = { 0, UINT64_C(0xf) << 56 };
   rt_svsim_ingress(k.mgr, g_p128, bus_a, bus_b, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));

   // 2s child got a & ~b = 0 (since b = 0xf on those 4 bits!) and zero_b was untouched!
   uint64_t da = 99, db = 99;
   rt_svsim_net_value(k.mgr, g_d2s, &da, &db);
   ck_assert_uint_eq(da, 0);
   ck_assert_uint_eq(db, 0);

   // Drive bit 65 (word 1, bit 1) to 1 -> NOT negedge yet; change unrelated bit 10 too
   bus_a[0] = UINT64_C(1) << 10;
   bus_a[1] = UINT64_C(1) << 1;
   bus_b[1] = 0;
   rt_svsim_ingress(k.mgr, g_p128, bus_a, bus_b, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(tk_value(&k, g_qpos, NULL), 0);
   ck_assert_uint_eq(tk_value(&k, g_qneg, NULL), 0);

   // Drop bit 65 (1 -> 0): fires ONLY g_qneg (via delta -> SLOT_NBA commit)
   bus_a[1] = 0;
   rt_svsim_ingress(k.mgr, g_p128, bus_a, bus_b, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_commit(NULL, k.mgr);
   ck_assert_uint_eq(tk_value(&k, g_qpos, NULL), 0);
   ck_assert_uint_eq(tk_value(&k, g_qneg, NULL), 1);

   // Rise bit 0 (0 -> 1): fires ONLY g_qpos
   bus_a[0] |= 1;
   rt_svsim_ingress(k.mgr, g_p128, bus_a, bus_b, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_commit(NULL, k.mgr);
   ck_assert_uint_eq(tk_value(&k, g_qpos, NULL), 1);
   ck_assert_uint_eq(tk_value(&k, g_qneg, NULL), 1);

   // Subcase 1b: Push 4-state X/known pattern into u4 -> 2-state P_up2
   tset(m_u4, &(iu4->ctx), 0, 0xau, 0x3u);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   rt_svsim_net_value(k.mgr, g_up2, &da, &db);
   ck_assert_uint_eq(da, (UINT64_C(0xa) & ~UINT64_C(0x3)) << 4);
   ck_assert_uint_eq(db, 0);

   // Subcase 4: SVSIM_NET_FORCED skips slink_dn on g_cneg
   rt_model_t *m = model_new(get_jit(), NULL);
   *rt_svsim_model_ref(m) = k.mgr;
   const uint64_t f_a = 1, f_b = 0;
   rt_svsim_put_packed(m, fake_sigs[sp128], 62, 1, f_a, f_b, PACK_SRC_SCALAR, true);
   *rt_svsim_model_ref(m) = NULL;
   model_free(m);
   ck_assert_uint_eq(tk_value(&k, g_cneg, NULL), 1);
   bus_a[1] = 0;
   rt_svsim_ingress(k.mgr, g_p128, bus_a, bus_b, false);
   ck_assert_uint_eq(tk_value(&k, g_cneg, NULL), 1);   // Forced bit preserved

   (void)icp; (void)icw1; (void)icw2; (void)g_u4;
   tk_free(&k);
   free(ip128); free(ipos); free(ineg); free(i2s);
   free(iup2); free(iu4); free(iu2); free(icp); free(icw1); free(icw2);
   TFREE_MOD(m_p128); TFREE_MOD(m_pos); TFREE_MOD(m_neg); TFREE_MOD(m_2s);
   TFREE_MOD(m_up2); TFREE_MOD(m_u4); TFREE_MOD(m_u2);
   TFREE_MOD(m_cp); TFREE_MOD(m_cw1); TFREE_MOD(m_cw2);
}
END_TEST

static uint32_t sdiff_runs[32];

CONE_FN(sdiff_obs)
{
   (void)tm;
   if (mode != SVSIM_MODE_RESET) {
      ck_assert_uint_lt(ctx->net_base, ARRAY_LEN(sdiff_runs));
      sdiff_runs[ctx->net_base]++;
   }
   return SVSIM_OK;
}

CONE_FN(sdiff_copy256)
{
   (void)mode;
   tset_wide(tm, ctx, 1, tn_a(tm, ctx, 0), tn_b(tm, ctx, 0));
   return SVSIM_OK;
}

static rt_signal_t *fake_packed_sig(uint32_t width)
{
   const uint32_t nwords = (width + 63) / 64;
   const size_t sz = 2 * (size_t)nwords * 8;
   rt_signal_t *s = xcalloc(sizeof(rt_signal_t) + 3 * sz);
   s->bit_width = width;
   s->nexus.signal = s;
   s->nexus.width = width;
   s->shared.flags = SIG_F_PACKED | SIG_F_PACKED4;
   s->shared.size = (uint32_t)sz;
   return s;
}

START_TEST(test_rt_slink_diff_dispatch)
{
   // Wide 256-bit parent with:
   // - Word 0: 6 unique 1-bit children (U1_DIRECT), 1 with posedge FF, 1 2-state,
   //           2 colliding 1-bit children at bit 20, 1 multi-bit 8b child [47:40]
   // - Word 1: 2 unique 1-bit children (U1_COMPACT), 1 multi-bit 2-state 16b [95:80]
   // - Cross-word: 16b child [71:56] (spans w0..w1) and 96b child [223:128] (w2..w3)
   tkernel_t k;
   tk_init(&k);
   memset(sdiff_runs, 0, sizeof(sdiff_runs));

   const int sp256 = fake_sig(256, 0, 0);
   const tnet_t n_par[] = {{ "p", 256, SVSIM_NET_INPUT, false, sp256 }};
   const tnet_t n_b1_4s[] = {
      { "b", 1, 0, true, sp256 },
      { "d", 1, 0, false, -1 },
   };
   const tnet_t n_b1_2s[] = {
      { "b", 1, SVSIM_NET_TWO_STATE, true, sp256 },
      { "d", 1, SVSIM_NET_TWO_STATE, false, -1 },
   };
   const tnet_t n_ff_pos[] = {
      { "clk", 1, SVSIM_NET_INPUT, false, sp256 },
      { "rst", 1, SVSIM_NET_INPUT | SVSIM_NET_TWO_STATE, false, -1 },
      { "q",   8, SVSIM_NET_FFW, false, -1 },
   };
   const tnet_t n_sw8[] = {
      { "s", 8, 0, false, sp256 },
      { "d", 1, 0, false, -1 },
   };
   const tnet_t n_sw16_2s[] = {
      { "s", 16, SVSIM_NET_TWO_STATE, false, sp256 },
      { "d",  1, SVSIM_NET_TWO_STATE, false, -1 },
   };
   const tnet_t n_cw16[] = {
      { "c", 16, 0, false, sp256 },
      { "d",  1, 0, false, -1 },
   };
   const tnet_t n_mw96[] = {
      { "m", 96, 0, false, sp256 },
      { "d",  1, 0, false, -1 },
   };

   const tcone_t c_obs[] = {{ SVSIM_CONE_COMB, SVSIM_CF_ARM_WAIT, {0}, 1, {1}, 1, -1, sdiff_obs }};
   const tedge_t e_pos[] = {{ 0, SVSIM_EDGE_POS, false }};
   const tcone_t c_ff[]  = {{ SVSIM_CONE_FF, 0, {2}, 1, {2}, 1, 0, slk_ff_inc }};

   tmod_t *m_par  = tmod_new(k.mgr, "par256", n_par, 1, NULL, 0, NULL, 0);
   tmod_t *m_b1   = tmod_new(k.mgr, "b1_4s",  n_b1_4s, 2, NULL, 0, c_obs, 1);
   tmod_t *m_b1_2 = tmod_new(k.mgr, "b1_2s",  n_b1_2s, 2, NULL, 0, c_obs, 1);
   tmod_t *m_ff   = tmod_new(k.mgr, "ff_b7",  n_ff_pos, 3, e_pos, 1, c_ff, 1);
   tmod_t *m_sw8  = tmod_new(k.mgr, "sw8",    n_sw8, 2, NULL, 0, c_obs, 1);
   tmod_t *m_sw16 = tmod_new(k.mgr, "sw16_2", n_sw16_2s, 2, NULL, 0, c_obs, 1);
   tmod_t *m_cw16 = tmod_new(k.mgr, "cw16",   n_cw16, 2, NULL, 0, c_obs, 1);
   tmod_t *m_mw96 = tmod_new(k.mgr, "mw96",   n_mw96, 2, NULL, 0, c_obs, 1);

   // Register instances (net_base = registration order 0..13)
   const int32_t opar[] = { 0 };
   const int32_t ob0[]  = { 255, 0 };   // bit 0
   const int32_t ob1[]  = { 254, 0 };   // bit 1 (2-state)
   const int32_t ob7[]  = { 248, 0, 0 };// bit 7 (posedge FF)
   const int32_t ob15[] = { 240, 0 };   // bit 15
   const int32_t ob31[] = { 224, 0 };   // bit 31
   const int32_t ob63[] = { 192, 0 };   // bit 63
   const int32_t ob20[] = { 235, 0 };   // bit 20 (colliding pair!)
   const int32_t osw8[] = { 208, 0 };   // bits [47:40]
   const int32_t ob66[] = { 189, 0 };   // bit 66 (w1, U1_COMPACT)
   const int32_t ob100[]= { 155, 0 };   // bit 100 (w1, 2-state, U1_COMPACT)
   const int32_t osw16[]= { 160, 0 };   // bits [95:80] (w1, 2-state)
   const int32_t ocw16[]= { 184, 0 };   // bits [71:56] (cross w0..w1)
   const int32_t omw96[]= { 32, 0 };    // bits [223:128] (w2..w3)

   enum {
      I_PAR, I_B0, I_B1, I_FF7, I_B15, I_B31, I_B63,
      I_COL_A, I_COL_B, I_SW8, I_B66, I_B100, I_SW16, I_CW16, I_MW96,
      N_INST
   };
   tinst_t *insts[N_INST];
   insts[I_PAR]   = tinst_new_off(k.mgr, m_par,  n_par,     NULL, opar);
   insts[I_B0]    = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob0);
   insts[I_B1]    = tinst_new_off(k.mgr, m_b1_2, n_b1_2s,   NULL, ob1);
   insts[I_FF7]   = tinst_new_off(k.mgr, m_ff,   n_ff_pos,  NULL, ob7);
   insts[I_B15]   = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob15);
   insts[I_B31]   = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob31);
   insts[I_B63]   = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob63);
   insts[I_COL_A] = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob20);
   insts[I_COL_B] = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob20);
   insts[I_SW8]   = tinst_new_off(k.mgr, m_sw8,  n_sw8,     NULL, osw8);
   insts[I_B66]   = tinst_new_off(k.mgr, m_b1,   n_b1_4s,   NULL, ob66);
   insts[I_B100]  = tinst_new_off(k.mgr, m_b1_2, n_b1_2s,   NULL, ob100);
   insts[I_SW16]  = tinst_new_off(k.mgr, m_sw16, n_sw16_2s, NULL, osw16);
   insts[I_CW16]  = tinst_new_off(k.mgr, m_cw16, n_cw16,    NULL, ocw16);
   insts[I_MW96]  = tinst_new_off(k.mgr, m_mw96, n_mw96,    NULL, omw96);

   ck_assert(rt_svsim_finish_now(k.mgr));
   rt_svsim_stats_t rts;
   rt_svsim_get_stats(k.mgr, &rts);
   // Colliding pair at bit 20 unifies into 1 global net -> 13 slink_dn links
   ck_assert_int_eq(rts.slink_dn, 13);

   tk_reset(&k);
   const uint32_t g_par  = rt_svsim_net_id(&(insts[I_PAR]->ctx), 0);
   const uint32_t g_b0   = rt_svsim_net_id(&(insts[I_B0]->ctx), 0);
   const uint32_t g_b1   = rt_svsim_net_id(&(insts[I_B1]->ctx), 0);
   const uint32_t g_q7   = rt_svsim_net_id(&(insts[I_FF7]->ctx), 2);
   const uint32_t g_b20  = rt_svsim_net_id(&(insts[I_COL_A]->ctx), 0);
   const uint32_t g_sw8  = rt_svsim_net_id(&(insts[I_SW8]->ctx), 0);
   const uint32_t g_b66  = rt_svsim_net_id(&(insts[I_B66]->ctx), 0);
   const uint32_t g_b100 = rt_svsim_net_id(&(insts[I_B100]->ctx), 0);
   const uint32_t g_sw16 = rt_svsim_net_id(&(insts[I_SW16]->ctx), 0);
   const uint32_t g_cw16 = rt_svsim_net_id(&(insts[I_CW16]->ctx), 0);
   const uint32_t g_mw96 = rt_svsim_net_id(&(insts[I_MW96]->ctx), 0);

   uint64_t v0 = 0;
   rt_svsim_ingress(k.mgr, g_q7, &v0, &v0, false);
   uint64_t pa[4] = {}, pb[4] = {};

   // 1. Toggle ONLY bit 0 -> ONLY I_B0 runs; all other siblings untouched
   pa[0] = UINT64_C(1);
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(tk_value(&k, g_b0, NULL), 1);
   ck_assert_uint_eq(sdiff_runs[I_B0], 1);
   for (unsigned idx = I_B1; idx < N_INST; idx++)
      ck_assert_uint_eq(sdiff_runs[idx], 0);
   ck_assert_uint_eq(tk_value(&k, g_q7, NULL), 0);

   // 2. 2-state zero_b safety on U1_DIRECT child bit 1: X -> stays 0, then 1 -> runs
   pa[0] |= UINT64_C(1) << 1;
   pb[0] |= UINT64_C(1) << 1;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   uint64_t da = 99, db = 99;
   rt_svsim_net_value(k.mgr, g_b1, &da, &db);
   ck_assert_uint_eq(da, 0);
   ck_assert_uint_eq(db, 0);
   ck_assert_uint_eq(sdiff_runs[I_B1], 0);

   pb[0] &= ~(UINT64_C(1) << 1);
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_net_value(k.mgr, g_b1, &da, &db);
   ck_assert_uint_eq(da, 1);
   ck_assert_uint_eq(db, 0);
   ck_assert_uint_eq(sdiff_runs[I_B1], 1);
   ck_assert_uint_eq(sdiff_runs[I_B0], 1);   // Sibling untouched

   // 3. Posedge on bit 7 -> FF increments; sibling bit 15 does not trigger FF
   pa[0] |= UINT64_C(1) << 7;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_commit(NULL, k.mgr);
   ck_assert_uint_eq(tk_value(&k, g_q7, NULL), 1);

   pa[0] |= UINT64_C(1) << 15;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_commit(NULL, k.mgr);
   ck_assert_uint_eq(tk_value(&k, g_q7, NULL), 1);
   ck_assert_uint_eq(sdiff_runs[I_B15], 1);

   // 4. Bit 20 observers (both I_COL_A and I_COL_B) run on bit 20 change
   pa[0] |= UINT64_C(1) << 20;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(tk_value(&k, g_b20, NULL), 1);
   ck_assert_uint_eq(sdiff_runs[I_COL_A], 1);
   ck_assert_uint_eq(sdiff_runs[I_COL_B], 1);

   // 5. Multi-bit single-word sw8 [47:40] and 2-state sw16 [95:80] with X mask
   pa[0] |= UINT64_C(0xa5) << 40;
   pb[0] |= UINT64_C(0x0f) << 40;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_net_value(k.mgr, g_sw8, &da, &db);
   ck_assert_uint_eq(da, 0xa5u);
   ck_assert_uint_eq(db, 0x0fu);
   ck_assert_uint_eq(sdiff_runs[I_SW8], 1);
   ck_assert_uint_eq(sdiff_runs[I_SW16], 0);
   ck_assert_uint_eq(sdiff_runs[I_CW16], 0);
   ck_assert_uint_eq(sdiff_runs[I_MW96], 0);

   pa[1] |= UINT64_C(0x1234) << 16;   // bits [95:80] = word 1 [31:16]
   pb[1] |= UINT64_C(0x00ff) << 16;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   rt_svsim_net_value(k.mgr, g_sw16, &da, &db);
   ck_assert_uint_eq(da, 0x1200u);   // a & ~b, zero_b untouched
   ck_assert_uint_eq(db, 0);
   ck_assert_uint_eq(sdiff_runs[I_SW16], 1);
   ck_assert_uint_eq(sdiff_runs[I_B66], 0);
   ck_assert_uint_eq(sdiff_runs[I_B100], 0);

   // 6. U1_COMPACT in word 1: bit 100 (word 1 bit 36) and bit 66 (word 1 bit 2, also in cw16)
   pa[1] |= UINT64_C(1) << 36;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(tk_value(&k, g_b100, NULL), 1);
   ck_assert_uint_eq(sdiff_runs[I_B100], 1);
   ck_assert_uint_eq(sdiff_runs[I_B66], 0);
   ck_assert_uint_eq(sdiff_runs[I_CW16], 0);

   pa[1] |= UINT64_C(1) << 2;   // bit 66 -> updates both b66 and cw16 [71:56]
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(tk_value(&k, g_b66, NULL), 1);
   ck_assert_uint_eq(sdiff_runs[I_B66], 1);
   ck_assert_uint_eq(sdiff_runs[I_CW16], 1);
   ck_assert_uint_eq(tk_value(&k, g_cw16, NULL), UINT64_C(1) << (66 - 56));

   // 7. Cross-word cw16 low half (bit 58 in word 0) and multi-word mw96 [223:128]
   pa[0] |= UINT64_C(0xab) << 56;
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   ck_assert_uint_eq(sdiff_runs[I_CW16], 2);
   ck_assert_uint_eq(tk_value(&k, g_cw16, NULL),
                     (UINT64_C(1) << 10) | UINT64_C(0xab));
   ck_assert_uint_eq(sdiff_runs[I_B63], 1);   // bit 63 is MSB of 0xab!
   ck_assert_uint_eq(sdiff_runs[I_MW96], 0);

   pa[2] = UINT64_C(0xdeadbeefcafebabe);
   pa[3] = UINT64_C(0x13579bdf);
   pb[3] = UINT64_C(0x0000000f);
   rt_svsim_ingress(k.mgr, g_par, pa, pb, false);
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(NULL, k.mgr, SVSIM_SLOT_PROCESS));
   uint64_t ma[2] = {}, mb[2] = {};
   rt_svsim_net_value(k.mgr, g_mw96, ma, mb);
   ck_assert_uint_eq(ma[0], UINT64_C(0xdeadbeefcafebabe));
   ck_assert_uint_eq(ma[1], UINT64_C(0x13579bdf));
   ck_assert_uint_eq(mb[0], 0);
   ck_assert_uint_eq(mb[1], UINT64_C(0x0000000f));
   ck_assert_uint_eq(sdiff_runs[I_MW96], 1);
   ck_assert_uint_eq(sdiff_runs[I_CW16], 2);   // Untouched

   tk_free(&k);
   for (unsigned idx = 0; idx < N_INST; idx++)
      free(insts[idx]);
   TFREE_MOD(m_par); TFREE_MOD(m_b1); TFREE_MOD(m_b1_2); TFREE_MOD(m_ff);
   TFREE_MOD(m_sw8); TFREE_MOD(m_sw16); TFREE_MOD(m_cw16); TFREE_MOD(m_mw96);

   // 8. Force + parent change + release with real kernel ops:
   //    released child must immediately pick up the updated parent value
   rt_model_t *m = model_new(get_jit(), NULL);
   rt_svsim_mgr_t *fmgr = rt_svsim_mgr_new(m, NULL, NULL);
   *rt_svsim_model_ref(m) = fmgr;
   rt_signal_t *fsig = fake_packed_sig(256);

   const tnet_t fn_drv[] = {
      { "src", 256, SVSIM_NET_INPUT, false, -1 },
      { "p",   256, SVSIM_NET_PUB, false, -1 },
   };
   const tcone_t fc_drv[] = {
      { SVSIM_CONE_ASSIGN, 0, {0}, 1, {1}, 1, -1, sdiff_copy256 },
   };
   const tnet_t fn_ch[] = {{ "c", 1, 0, false, -1 }};
   tmod_t *fm_drv = tmod_new(fmgr, "fdrv", fn_drv, 2, NULL, 0, fc_drv, 1);
   tmod_t *fm_ch  = tmod_new(fmgr, "fch",  fn_ch,  1, NULL, 0, NULL, 0);

   tinst_t *fi_drv = xcalloc(sizeof(tinst_t));
   tinst_t *fi_c5  = xcalloc(sizeof(tinst_t));
   tinst_t *fi_c10 = xcalloc(sizeof(tinst_t));
   sig_shared_t *s_drv[2] = { NULL, &(fsig->shared) };
   sig_shared_t *s_ch[1]  = { &(fsig->shared) };
   const int32_t o_drv[2] = { 0, 0 };
   const int32_t o_c5[1]  = { 250 };   // bit 5
   const int32_t o_c10[1] = { 245 };   // bit 10
   rt_svsim_add_instance(fmgr, fm_drv->mod, &(fi_drv->ctx), s_drv, o_drv,
                         fi_drv->slots);
   rt_svsim_add_instance(fmgr, fm_ch->mod, &(fi_c5->ctx), s_ch, o_c5,
                         fi_c5->slots);
   rt_svsim_add_instance(fmgr, fm_ch->mod, &(fi_c10->ctx), s_ch, o_c10,
                         fi_c10->slots);

   rt_svsim_reset(m, fmgr);
   bool prog = false;
   ck_assert(rt_svsim_eval_reset(m, fmgr, true, &prog));
   rt_svsim_mark_reset_edges(fmgr);
   const uint32_t fg_src = rt_svsim_net_id(&(fi_drv->ctx), 0);
   const uint32_t fg_c5  = rt_svsim_net_id(&(fi_c5->ctx), 0);
   const uint32_t fg_c10 = rt_svsim_net_id(&(fi_c10->ctx), 0);

   // Seed src = 0 -> primes P = 0, c5 = 0, c10 = 0
   uint64_t fsa[4] = {}, fsb[4] = {};
   rt_svsim_ingress(fmgr, fg_src, fsa, fsb, false);
   ck_assert(rt_svsim_eval(m, fmgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(m, fmgr, SVSIM_SLOT_PROCESS));
   rt_svsim_net_value(fmgr, fg_c5, &da, &db);
   ck_assert_uint_eq(da, 0);
   ck_assert_uint_eq(db, 0);

   // Force c5 (bit 5, MSB off 250) to 1
   rt_svsim_put_packed(m, fsig, 250, 1, 1, 0, PACK_SRC_SCALAR, true);
   rt_svsim_net_value(fmgr, fg_c5, &da, &db);
   ck_assert_uint_eq(da, 1);

   // Parent changes: bit 10 -> 1, bit 5 remains 0 in src -> c10 updates, c5 stays forced 1
   fsa[0] = UINT64_C(1) << 10;
   rt_svsim_ingress(fmgr, fg_src, fsa, fsb, false);
   ck_assert(rt_svsim_eval(m, fmgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(m, fmgr, SVSIM_SLOT_PROCESS));
   rt_svsim_net_value(fmgr, fg_c10, &da, &db);
   ck_assert_uint_eq(da, 1);
   rt_svsim_net_value(fmgr, fg_c5, &da, &db);
   ck_assert_uint_eq(da, 1);

   // Release c5 -> immediately picks up parent's bit 5 value (0)!
   ck_assert(rt_svsim_vpi_release_slice(m, fsig, 250, 1));
   rt_svsim_release_now(m, fsig);
   rt_svsim_net_value(fmgr, fg_c5, &da, &db);
   ck_assert_uint_eq(da, 0);
   ck_assert_uint_eq(db, 0);

   // Subsequent parent change to bit 5 -> 1 propagates to c5
   fsa[0] |= UINT64_C(1) << 5;
   rt_svsim_ingress(fmgr, fg_src, fsa, fsb, false);
   ck_assert(rt_svsim_eval(m, fmgr, SVSIM_SLOT_UPDATE));
   ck_assert(rt_svsim_eval(m, fmgr, SVSIM_SLOT_PROCESS));
   rt_svsim_net_value(fmgr, fg_c5, &da, &db);
   ck_assert_uint_eq(da, 1);

   *rt_svsim_model_ref(m) = NULL;
   rt_svsim_mgr_free(fmgr);
   model_free(m);
   free(fsig);
   free(fi_drv); free(fi_c5); free(fi_c10);
   TFREE_MOD(fm_drv); TFREE_MOD(fm_ch);

   // 9. Wide parent with src_nw > 16 (1152 bits = 18 words -> diff_heap path)
   tkernel_t hk;
   tk_init(&hk);
   const int sh1152 = fake_sig(1152, 0, 0);
   const tnet_t hn_par[] = {{ "p", 1152, SVSIM_NET_INPUT, false, sh1152 }};
   const tnet_t hn_b1[]  = {{ "b", 1, 0, true, sh1152 }};
   const tnet_t hn_cw[]  = {{ "c", 16, 0, true, sh1152 }};
   tmod_t *hm_par = tmod_new(hk.mgr, "hpar", hn_par, 1, NULL, 0, NULL, 0);
   tmod_t *hm_b1  = tmod_new(hk.mgr, "hb1",  hn_b1,  1, NULL, 0, NULL, 0);
   tmod_t *hm_cw  = tmod_new(hk.mgr, "hcw",  hn_cw,  1, NULL, 0, NULL, 0);
   const int32_t hop[] = { 0 };
   const int32_t hob[] = { 0 };     // bit 1151 (word 17, bit 63)
   const int32_t hoc[] = { 56 };    // bits [1095:1080] (spans word 16..17)
   tinst_t *hi_p = tinst_new_off(hk.mgr, hm_par, hn_par, NULL, hop);
   tinst_t *hi_b = tinst_new_off(hk.mgr, hm_b1,  hn_b1,  NULL, hob);
   tinst_t *hi_c = tinst_new_off(hk.mgr, hm_cw,  hn_cw,  NULL, hoc);
   tk_reset(&hk);
   const uint32_t hg_p = rt_svsim_net_id(&(hi_p->ctx), 0);
   const uint32_t hg_b = rt_svsim_net_id(&(hi_b->ctx), 0);
   const uint32_t hg_c = rt_svsim_net_id(&(hi_c->ctx), 0);
   uint64_t ha[18] = {}, hb[18] = {};
   ha[17] = UINT64_C(1) << 63;
   rt_svsim_ingress(hk.mgr, hg_p, ha, hb, false);
   ck_assert_uint_eq(tk_value(&hk, hg_b, NULL), 1);
   ck_assert_uint_eq(tk_value(&hk, hg_c, NULL), 0);
   ha[16] = UINT64_C(0xef) << 56;
   ha[17] |= UINT64_C(0xbe);
   rt_svsim_ingress(hk.mgr, hg_p, ha, hb, false);
   ck_assert_uint_eq(tk_value(&hk, hg_c, NULL), UINT64_C(0xbeef));
   tk_free(&hk);
   free(hi_p); free(hi_b); free(hi_c);
   TFREE_MOD(hm_par); TFREE_MOD(hm_b1); TFREE_MOD(hm_cw);
}
END_TEST

typedef struct _ref_tx {
   uint64_t        when;
   uint8_t         val;
   struct _ref_tx *next;
} ref_tx_t;

typedef struct {
   uint8_t   cur;
   bool      driven;
   ref_tx_t *head;
} ref_drv_t;

static void ref_drv_clear(ref_drv_t *d)
{
   for (ref_tx_t *it = d->head, *nx; it != NULL; it = nx) {
      nx = it->next;
      free(it);
   }
   d->head = NULL;
}

static void ref_drv_sched(ref_drv_t *d, uint8_t val, uint64_t now,
                          int64_t after, int64_t reject,
                          bool *ev_out)
{
   val &= 3u;
   *ev_out = false;
   if (after <= 0) {
      ref_drv_clear(d);
      const bool first = !d->driven;
      d->driven = true;
      if (d->cur != val || first) {
         d->cur = val;
         *ev_out = true;
      }
      return;
   }

   const uint64_t when = now + (uint64_t)after;
   const uint64_t rej = (reject < 0 || reject > after)
      ? (uint64_t)after : (uint64_t)reject;
   const uint64_t cut = when - rej;

   // Exact mirror of model.c insert_transaction
   ref_tx_t **pp = &(d->head);
   while (*pp != NULL && (*pp)->when < when) {
      ref_tx_t *it = *pp;
      if (it->when >= cut && it->val != val) {
         *pp = it->next;
         free(it);
      }
      else
         pp = &(it->next);
   }
   for (ref_tx_t *it = *pp, *nx; it != NULL; it = nx) {
      nx = it->next;
      free(it);
   }
   ref_tx_t *nw = xmalloc(sizeof(ref_tx_t));
   nw->when = when;
   nw->val  = val;
   nw->next = NULL;
   *pp = nw;
}

static bool ref_drv_mature(ref_drv_t *d, uint64_t now)
{
   bool ev = false;
   while (d->head != NULL && d->head->when <= now) {
      ref_tx_t *it = d->head;
      d->head = it->next;
      const bool first = !d->driven;
      d->driven = true;
      if (d->cur != it->val || first) {
         d->cur = it->val;
         ev = true;
      }
      free(it);
   }
   return ev;
}

START_TEST(test_rt_delay_queue_diff)
{
   svsim_desc_builder_t *b = svsim_desc_builder_new("dly_diff");
   uint32_t loc[4];
   for (int i = 0; i < 4; i++) {
      char nm[8];
      snprintf(nm, sizeof(nm), "y%d", i);
      loc[i] = svsim_desc_add_net(b, nm, 1, 1, SVSIM_NET_PUB, i);
   }
   size_t sz;
   void *blob = svsim_desc_finish(b, &sz);
   svsim_desc_builder_free(b);

   rt_svsim_mgr_t *mgr = rt_svsim_mgr_new(NULL, NULL, NULL);
   rt_svsim_module_t *mod = rt_svsim_add_module(mgr, blob, sz);
   svsim_inst_ctx_t *ctx = rt_svsim_add_own_instance(mgr, mod, NULL, NULL);
   ck_assert(rt_svsim_finish_now(mgr));

   uint32_t g[4];
   ref_drv_t ref[4];
   for (int i = 0; i < 4; i++) {
      g[i] = rt_svsim_net_id(ctx, loc[i]);
      uint64_t a = 0, bv = 0;
      rt_svsim_net_value(mgr, g[i], &a, &bv);
      ref[i] = (ref_drv_t){
         .cur    = (uint8_t)((a & 1u) | ((bv & 1u) << 1)),
         .driven = false,
         .head   = NULL,
      };
   }

   // Deterministic PRNG driving both production D1+D2 and reference model
   uint64_t rng = UINT64_C(0x517cc1b727220a95);
   uint64_t now = 0;

   // First: explicit edge case — unchanged value on first update, then
   // PATHPULSE r < after creating depth > 1, then > 20 distinct due times.
   for (int i = 0; i < 4; i++) {
      bool rev = false;
      ref_drv_sched(&ref[i], ref[i].cur, now, 10 + i, 5, &rev);
      rt_svsim_delay_sched_test(mgr, g[i], ref[i].cur, now, 10 + i, 5);
   }

   for (int step = 0; step < 4000; step++) {
      rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
      const uint32_t r = (uint32_t)(rng >> 32);

      // Occasionally burst many distinct due times (> 20) to test slot_map
      const int burst = (step % 250 == 10) ? 24 : (1 + (int)(r & 3u));
      for (int k = 0; k < burst; k++) {
         rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1);
         const uint32_t x = (uint32_t)(rng >> 32);
         const int idx = (int)(x & 3u);
         const uint8_t val = (uint8_t)((x >> 2) & 3u);
         int64_t after;
         switch ((x >> 4) & 7u) {
         case 0:  after = 0; break;                       // Immediate
         case 1:  after = 1 + ((x >> 7) & 3u); break;     // Short
         case 2:  after = 5 + ((x >> 7) & 15u); break;    // Medium
         default: after = 1 + ((x >> 7) & 63u); break;    // Wide
         }
         int64_t reject;
         switch ((x >> 13) & 3u) {
         case 0:  reject = after; break;                  // Inertial (default)
         case 1:  reject = 0; break;                      // Transport (deep)
         case 2:  reject = after / 2; break;              // PATHPULSE r < after
         default: reject = (after > 2) ? (after - 2) : 0; break;
         }

         bool rev = false;
         ref_drv_sched(&ref[idx], val, now, after, reject, &rev);
         rt_svsim_delay_sched_test(mgr, g[idx], val, now, after, reject);

         if (after == 0) {
            uint64_t a = 0, bv = 0;
            rt_svsim_net_value(mgr, g[idx], &a, &bv);
            const uint8_t got = (uint8_t)((a & 1u) | ((bv & 1u) << 1));
            ck_assert_uint_eq(got, ref[idx].cur);
         }
      }

      // Advance time by a random increment, maturing all due events in order
      const uint64_t dt = 1 + ((r >> 16) & 15u);
      const uint64_t target = now + dt;
      for (;;) {
         uint64_t next_ref = UINT64_MAX;
         for (int i = 0; i < 4; i++) {
            if (ref[i].head != NULL && ref[i].head->when < next_ref)
               next_ref = ref[i].head->when;
         }
         uint64_t next_dut = UINT64_MAX;
         const bool has_dut = rt_svsim_delay_next_due(mgr, &next_dut);
         const uint64_t next_t = MIN(next_ref, has_dut ? next_dut : UINT64_MAX);
         if (next_t > target)
            break;

         now = next_t;
         for (int i = 0; i < 4; i++)
            ref_drv_mature(&ref[i], now);
         rt_svsim_delay_pop_due(mgr, now);

         for (int i = 0; i < 4; i++) {
            uint64_t a = 0, bv = 0;
            rt_svsim_net_value(mgr, g[i], &a, &bv);
            const uint8_t got = (uint8_t)((a & 1u) | ((bv & 1u) << 1));
            ck_assert_uint_eq(got, ref[i].cur);
         }
      }
      now = target;
   }

   // Drain all remaining pending updates
   for (;;) {
      uint64_t next_ref = UINT64_MAX;
      for (int i = 0; i < 4; i++) {
         if (ref[i].head != NULL && ref[i].head->when < next_ref)
            next_ref = ref[i].head->when;
      }
      uint64_t next_dut = UINT64_MAX;
      const bool has_dut = rt_svsim_delay_next_due(mgr, &next_dut);
      const uint64_t next_t = MIN(next_ref, has_dut ? next_dut : UINT64_MAX);
      if (next_t == UINT64_MAX)
         break;
      now = next_t;
      for (int i = 0; i < 4; i++)
         ref_drv_mature(&ref[i], now);
      rt_svsim_delay_pop_due(mgr, now);
      for (int i = 0; i < 4; i++) {
         uint64_t a = 0, bv = 0;
         rt_svsim_net_value(mgr, g[i], &a, &bv);
         const uint8_t got = (uint8_t)((a & 1u) | ((bv & 1u) << 1));
         ck_assert_uint_eq(got, ref[i].cur);
      }
   }

   for (int i = 0; i < 4; i++)
      ref_drv_clear(&ref[i]);
   rt_svsim_mgr_free(mgr);
   free(blob);
}
END_TEST

START_TEST(test_lower_threads_option)
{
   unsetenv("NVC_LOWER_THREADS");
   unsetenv("NVC_MAX_THREADS");
   set_default_options();

   const int def = opt_get_int(OPT_LOWER_THREADS);
   ck_assert_int_eq(def, MIN(8, MAX(1, (int)thread_max_workers())));

   setenv("NVC_LOWER_THREADS", "1", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_LOWER_THREADS), 1);

   setenv("NVC_LOWER_THREADS", "4", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_LOWER_THREADS), 4);

   setenv("NVC_LOWER_THREADS", "8", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_LOWER_THREADS), 8);

   setenv("NVC_LOWER_THREADS", "9999", 1);
   set_default_options();
   ck_assert_int_eq(opt_get_int(OPT_LOWER_THREADS),
                    MAX(1, MAX_THREADS - 1 - 4));

   unsetenv("NVC_LOWER_THREADS");
   set_default_options();
}
END_TEST

Suite *get_svsim_tests(void)
{
   Suite *s = suite_create("svsim");

   TCase *tc = nvc_unit_test();
   tcase_add_test(tc, test_desc_round_trip);
   tcase_add_test(tc, test_desc_reject);
   tcase_add_test(tc, test_design_fallback);
   tcase_add_test(tc, test_owns);
   tcase_add_test(tc, test_intrinsics);
   tcase_add_test(tc, test_rt_assign_chain);
   tcase_add_test(tc, test_rt_comb_latency);
   tcase_add_test(tc, test_rt_ff_delta);
   tcase_add_test(tc, test_rt_ff_arm);
   tcase_add_test(tc, test_rt_divider);
   tcase_add_test(tc, test_rt_x_edges);
   tcase_add_test(tc, test_rt_oscillation);
   tcase_add_test(tc, test_rt_ingress);
   tcase_add_test(tc, test_rt_blocking_edge);
   tcase_add_test(tc, test_rt_time_zero);
   tcase_add_test(tc, test_rt_pulse);
   tcase_add_test(tc, test_rt_wide);
   tcase_add_test(tc, test_rt_scale);
   tcase_add_test(tc, test_rt_packed_mem);
   tcase_add_test(tc, test_rt_comb_no_next);
   tcase_add_test(tc, test_rt_huge_arena);
   tcase_add_test(tc, test_rt_own_ctx_pack);
   tcase_add_test(tc, test_rt_l0_hdr_and_mtab);
   tcase_add_test(tc, test_rt_slink_map_and_wide);
   tcase_add_test(tc, test_rt_slink_safety_and_edges);
   tcase_add_test(tc, test_rt_slink_diff_dispatch);
   tcase_add_test(tc, test_rt_delay_queue_diff);
   tcase_add_test(tc, test_lower_threads_option);
   suite_add_tcase(s, tc);

   return s;
}
