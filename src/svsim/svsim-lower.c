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
#include "hash.h"
#include "ident.h"
#include "option.h"
#include "svcore/core-ir.h"
#include "svsim/svsim-auto.h"
#include "svsim/svsim-census.h"
#include "svsim/svsim-lower.h"
#include "svsim/svsim-plan.h"
#include "svsim/svsim.h"
#include "thread.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "vlog/vlog-island-lower.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-util.h"

#include <stddef.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Cone extraction for --sv-engine=fast
//
// The flat island analysis (vlog_island_analyze_flat) classifies the
// processes of a body and gives their read and write sets.  Each eligible
// continuous assignment, combinational process and flip-flop process
// becomes a cone; everything else stays a kernel process and the nets it
// touches are published.  Then, as the speed spike showed:
//   - dependencies between cones are taken at bit granularity, so
//     assignments to different bits of one vector are not a cycle;
//   - chains whose intermediate nets nobody else sees are merged into one
//     cone (cone dispatch costs as much as a small cone);
//   - connected groups of continuous assignments form regions the
//     runtime may evaluate straight through.
// The result is the module descriptor of svsim.h.

// Size limit of a chunk function and of a merged cone, in island analysis
// nodes.  The JIT compiles a function of more than 32768 JIT instructions
// without optimisation (jit_llvm_base_olevel), and a node of a cone
// lowers to 4-16 JIT instructions (more with vectors wider than 64 bits),
// so a chunk of NVC_ISLAND_MAX_NODES nodes often ran unoptimised code
#define SVSIM_CHUNK_NODES 2000

// Variable of the instance init unit that holds the svsim instance
// context, read by the init code of its generate scopes
#define SVSIM_INST_VAR "$svsim_inst"

typedef A(uint32_t) u32_list_t;

typedef struct {
   const island_sig_t *sig;
   uint32_t            flags;      // svsim_net_flags_t
   uint32_t            desc;       // Index in the descriptor
   uint32_t            decl;       // Index in the body declarations
   uint32_t            nchild;     // Whole actual of this many child ports
   bool                used;       // Read or written by a cone
   bool                kernel_ref; // Read or referenced outside the cones (PUB)
   bool                kernel_force; // Whole-var force/release target only (keeps sig, not PUB)
   bool                report_ref; // Referenced by an owned R-cone (needs sig)
   bool                live_report_ref; // Read by a live R-cone (visible to $display)
   bool                hidden;     // No kernel signal (decide_hidden)
   bool                link_ref;   // Part of a concatenation connected to
                                   // a child port (a port link)
   u32_list_t          readers;    // Cones (all kinds)
   u32_list_t          writers;
} snet_t;

typedef struct {
   svsim_cone_kind_t kind;
   uint32_t          flags;        // svsim_cone_flags_t
   u32_list_t        members;      // Island processes, evaluation order
   u32_list_t        reads;        // Nets
   u32_list_t        writes;
   uint32_t          edge;         // Index into model edges or SVSIM_NONE
   uint32_t          async_edge;
   uint32_t          nodes;
   uint32_t          level;        // Longest combinational path to it
   uint32_t          rlevel;       // Same, inside its region
   uint32_t          region;       // Union-find parent over regions
   uint32_t          rep;          // Union-find parent over merges
   uint32_t          order;        // Index in the descriptor
   uint32_t          chunk;
   uint32_t          local;
   uint32_t          report_proc_id; // 1-based engine proc id for R-cone, else 0
   bool              dead;         // Merged into another cone
   bool              has_comb;     // Contains a combinational process
   bool              has_nba;      // Combinational process with NBAs
   bool              unique;       // Has unique/unique0/priority checks
   bool              delayed;      // Continuous assignment with a delay:
                                   // the runtime updates its net later
                                   // (x_svsim_delay)
   bool              init;         // Initial block that sets variables
                                   // to constants (island_proc_t init):
                                   // runs once, at time zero
   uint32_t          ndly;         // SVSIM_CONE_FF: the last ndly writes
                                   // are updated later by the runtime
                                   // (x_svsim_nba_delay)
   bool              cycle;        // On a cycle that is free of cycles at
                                   // bit level (island_proc_t bit_acyclic)
   bool              sequdp;       // Native sequential UDP (no JIT chunk)
   u32_list_t        seq_edges;    // Edge indices for a sequential UDP
   u32_list_t        succ;         // Combinational successors (bit level)
   u32_list_t        restore;      // SVSIM_CF_FAST: nets its 2-state
                                   // variant puts back before a deopt
} scone_t;

typedef struct {
   uint32_t net;
   uint32_t bit;
   uint8_t  edge;
   bool     async;
} sedge_t;

typedef struct {
   vlog_node_t decl;       // Net outside the island signals
   uint32_t    nchild;     // Whole actual of this many child ports
   uint32_t    desc;
   bool        kernel_ref;
   bool        is_port;    // A port of the body
} sobs_t;

typedef struct {
   uint32_t  cc_idx;       // Index in isl->ccones[]
   uint32_t  edge;         // Index in model edges[]
   uint32_t  flags;        // svsim_ccone_flags_t
   uint32_t  clk_sig;      // Resolved signal index [0 .. nnets)
   uint32_t *read_sigs;    // [cc->nread_decls] resolved signal indices
   uint32_t *dis_sigs;     // [cc->ndisable_decls] resolved signal indices
   uint32_t *dis_a_off;    // [cc->ndisable_decls] byte off in live_buf
   uint32_t *dis_b_off;    // [cc->ndisable_decls] byte off in live_buf
   uint32_t  dis_bytes;    // Byte size of live_buf for disable_expr
   uint32_t *hist_a_off;   // [cc->nhists] byte off in hist_state
   uint32_t *hist_b_off;   // [cc->nhists] byte off in hist_state
   uint32_t  hist_bytes;   // Byte size of hist_state
   uint32_t  hist_depth;   // Max history depth (0 if none)
   bool      has_dis_sig;  // Needs __svsim_bind for $disableN
} scc_t;

struct _svsim_model {
   vlog_node_t         body;
   ident_t             qual;
   vlog_island_plan_t *plan;
   vlog_island_t      *empty_isl;  // Synthetic empty island for C-cone-only bodies
   const vlog_island_t *isl;
   A(island_sig_t)     cc_extra_sigs; // C-cone-only signals outside isl->sigs[]
   snet_t             *nets;       // [isl->nsigs + cc_extra_sigs.count]
   uint32_t            nnets;
   A(scone_t)          cones;
   A(sedge_t)          edges;
   A(scc_t)            ccones;            // Accepted concurrent SVA C-cones
   u32_list_t          ccone_helpers;     // Indices into isl->ccone_helpers[]
   u32_list_t          cc_sampled;        // Unique isl->sigs[] indices needing shadow
   A(vlog_node_t)      cc_sampled_var;    // Parallel $sampled.* decl or NULL
   uint32_t           *cc_shadow_a;       // [isl->nsigs] shadow a_off
   uint32_t           *cc_shadow_b;       // [isl->nsigs] shadow b_off
   uint32_t            cc_shadow_bytes;   // Per-instance shadow buffer size
   bool                is_gen_body;       // C-cone-only model for VLOG_F_GEN_BODY
   bool                assert_cover;      // Keep immediate assert/assume in kernel
   u32_list_t          dead_reports;      // 1-based proc_ids of dead R-cones
   u32_list_t          dead_report_procs; // isl->procs indices of dead R-cones
   uint32_t           *proc_cone;  // [isl->nprocs] or SVSIM_NONE
   svsim_eject_t      *proc_ej;    // [isl->nprocs]
   uint32_t            ej_counts[SVSIM_EJ_LAST + 1];
   uint32_t            n_live;
   uint32_t            nports;
   uint32_t            n_merged;
   uint32_t            n_levels;
   uint32_t            n_regions;
   uint32_t            max_region;
   uint32_t            n_chunks;
   uint32_t            n_conn_alias;
   uint32_t            n_conn_expr;
   uint32_t            n_conn_link;
   uint32_t            n_false_edges;
   uint32_t            n_cycle_cones;
   uint32_t            shadow_words;
   uint32_t           *order;      // Live cones in descriptor order
   uint32_t           *sig_net;    // [isl->nsigs] descriptor net or NONE
   int32_t            *sig_slot;   // [isl->nsigs] port slot or -1
   int32_t            *sig_mem;    // [isl->nsigs] memory slot or -1
   uint32_t           *sig_word;   // [isl->nsigs] word in the block
   A(sobs_t)           obs;        // Observer nets (SVSIM_NET_OBSERVER)
   hash_t             *obs_map;    // Declaration -> obs index + 1
   bool               *sig_multi;  // [isl->nsigs] NBA-assigned more than
                                   // once in a sample (see nba_multi)
};

static bool svsim_run_fallback = false;
static int  svsim_last_cover = 0;

static int svsim_stats_level(void)
{
   static int level = -1;
   int v = relaxed_load(&level);
   if (unlikely(v < 0)) {
      const char *env = getenv("NVC_SVSIM_STATS");
      v = (env == NULL || *env == '\0') ? 0 : atoi(env);
      if (v < 0)
         v = 0;
      atomic_store(&level, v);
   }
   return v;
}

// NVC_SVSIM_STRICT=1: a design-wide fallback of --sv-engine=fast to the RTL
// islands is an error instead of a silent change of engine (used by the
// differential fuzzer, whose svsim runs must really run svsim); fallbacks
// of single bodies are not affected
static bool svsim_strict(void)
{
   const char *env = getenv("NVC_SVSIM_STRICT");
   return env != NULL && *env != '\0' && *env != '0';
}

static bool svsim_merge_enabled(void)
{
   static int on = -1;
   int v = relaxed_load(&on);
   if (unlikely(v < 0)) {
      const char *env = getenv("NVC_SVSIM_MERGE");
      v = env == NULL || *env == '\0' || *env != '0';
      atomic_store(&on, v);
   }
   return v;
}

const char *vlog_svsim_fallback_str(svsim_fallback_t why)
{
   static const char *map[] = {
      "none", "engine off", "islands mode", "debug statements", "coverage",
      "threads", "run option", "mixed language", "generate body",
      "not implemented", "interface", "no cones", "comb cycle",
      "excluded", "auto",
   };
   assert(why <= SVSIM_FB_LAST);
   return map[why];
}

static const char *svsim_eject_str(svsim_eject_t why)
{
   static const char *map[] = {
      "none", "island", "generate", "lowering", "shared_write", "forced",
      "glitch", "wake_cycle", "event_select", "report",
   };
   assert(why <= SVSIM_EJ_LAST);
   return map[why];
}

void vlog_svsim_set_run_fallback(bool fallback)
{
   svsim_run_fallback = fallback;
}

svsim_fallback_t vlog_svsim_design_fallback(bool cover_counts)
{
   atomic_store(&svsim_last_cover, cover_counts ? 1 : 0);

   const int engine = opt_get_int(OPT_SV_ENGINE);
   if (engine == SV_ENGINE_ISLANDS)
      return SVSIM_FB_ENGINE_OFF;
   else if (engine == SV_ENGINE_AUTO && !svsim_auto_any())
      return SVSIM_FB_ENGINE_OFF;   // Auto chose the islands everywhere
   else if (opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_HIER)
      return SVSIM_FB_ISLANDS_MODE;
   else if (opt_get_int(OPT_DEBUG_STMTS))
      return SVSIM_FB_DEBUG_STMTS;
   else if (cover_counts)
      return SVSIM_FB_COVER;
   else if (svsim_run_fallback)
      return SVSIM_FB_RUN_OPTION;
   else
      return SVSIM_FB_NONE;
}

// Whether the init code of an instance may connect a port to a
// concatenation with a port link of svsim (x_svsim_link) instead of a
// kernel process: svsim runs for the design (as the bodies lowered so far
// found, with the coverage they were lowered with)
bool vlog_svsim_link_enabled(void)
{
   const int engine = opt_get_int(OPT_SV_ENGINE);
   if (engine == SV_ENGINE_ISLANDS)
      return false;
   else if (engine == SV_ENGINE_AUTO && !svsim_auto_any())
      return false;
   else if (opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_HIER)
      return false;
   else if (opt_get_int(OPT_DEBUG_STMTS))
      return false;
   else if (relaxed_load(&svsim_last_cover))
      return false;
   else
      return !svsim_run_fallback;
}

// Whether svsim may run BODY: always with --sv-engine=fast or core
// (for non-core fallback blocks), and with --sv-engine=auto when it
// chose svsim for the subtrees of its instances
bool vlog_svsim_body_selected(vlog_node_t body)
{
   if (svcore_body_in_mixed_fused(body))
      return false;
   const int engine = opt_get_int(OPT_SV_ENGINE);
   return (engine == SV_ENGINE_FAST || engine == SV_ENGINE_CORE)
      || (engine == SV_ENGINE_AUTO && svsim_auto_selects(body));
}

// NVC_SVSIM_EXCLUDE=GLOB[,GLOB...]: module bodies whose qualified name
// (e.g. WORK.CT_IU_TOP#0) matches stay in islands (experiments on the
// split between the engines)
static bool svsim_excluded(ident_t qual)
{
   const char *env = getenv("NVC_SVSIM_EXCLUDE");
   if (env == NULL || *env == '\0')
      return false;

   char *copy LOCAL = xstrdup(env);
   for (char *p = copy; *p; p++)
      *p = toupper_iso88591(*p);
   char *save = NULL;
   for (char *tok = strtok_r(copy, ",", &save); tok;
        tok = strtok_r(NULL, ",", &save)) {
      if (ident_glob(qual, tok, strlen(tok)))
         return true;
   }
   return false;
}

static void list_add_unique(u32_list_t *l, uint32_t x)
{
   for (uint32_t i = 0; i < l->count; i++) {
      if (l->items[i] == x)
         return;
   }
   APUSH(*l, x);
}

static bool list_contains(const u32_list_t *l, uint32_t x)
{
   for (uint32_t i = 0; i < l->count; i++) {
      if (l->items[i] == x)
         return true;
   }
   return false;
}

static uint32_t uf_find(scone_t *cones, uint32_t x, bool region)
{
   for (;;) {
      uint32_t *p = region ? &(cones[x].region) : &(cones[x].rep);
      if (*p == x)
         return x;
      uint32_t *pp = region ? &(cones[*p].region) : &(cones[*p].rep);
      *p = *pp;   // Path halving
      x = *p;
   }
}

static void svsim_model_free(svsim_model_t *m)
{
   if (m == NULL)
      return;

   for (uint32_t i = 0; i < m->nnets; i++) {
      ACLEAR(m->nets[i].readers);
      ACLEAR(m->nets[i].writers);
   }
   for (uint32_t i = 0; i < m->cones.count; i++) {
      scone_t *c = &(m->cones.items[i]);
      ACLEAR(c->members);
      ACLEAR(c->reads);
      ACLEAR(c->writes);
      ACLEAR(c->seq_edges);
      ACLEAR(c->succ);
      ACLEAR(c->restore);
   }
   ACLEAR(m->cones);
   ACLEAR(m->edges);
   for (uint32_t i = 0; i < m->ccones.count; i++) {
      free(m->ccones.items[i].read_sigs);
      free(m->ccones.items[i].dis_sigs);
      free(m->ccones.items[i].dis_a_off);
      free(m->ccones.items[i].dis_b_off);
      free(m->ccones.items[i].hist_a_off);
      free(m->ccones.items[i].hist_b_off);
   }
   ACLEAR(m->ccones);
   ACLEAR(m->ccone_helpers);
   ACLEAR(m->cc_sampled);
   ACLEAR(m->cc_sampled_var);
   ACLEAR(m->cc_extra_sigs);
   free(m->cc_shadow_a);
   free(m->cc_shadow_b);
   free(m->empty_isl);
   ACLEAR(m->dead_reports);
   ACLEAR(m->dead_report_procs);
   ACLEAR(m->obs);
   if (m->obs_map != NULL)
      hash_free(m->obs_map);
   free(m->nets);
   free(m->sig_net);
   free(m->sig_slot);
   free(m->sig_mem);
   free(m->sig_word);
   free(m->proc_cone);
   free(m->proc_ej);
   free(m->sig_multi);
   free(m->order);
   vlog_island_plan_free(m->plan);
   free(m);
}

////////////////////////////////////////////////////////////////////////////
// Process eligibility

typedef struct {
   hash_t *count;   // Target declaration -> non-blocking assignments
   bool    loop;    // The body has a loop
} nba_count_t;

static vlog_node_t nba_base_decl(vlog_node_t t)
{
   while (vlog_kind(t) == V_BIT_SELECT || vlog_kind(t) == V_PART_SELECT
          || vlog_kind(t) == V_MEMBER_REF)
      t = vlog_value(t);
   return vlog_kind(t) == V_REF && vlog_has_ref(t) ? vlog_ref(t) : NULL;
}

static void nba_count_cb(vlog_node_t v, void *arg)
{
   nba_count_t *nc = arg;
   switch (vlog_kind(v)) {
   case V_FOREVER:
   case V_REPEAT:
   case V_WHILE:
   case V_DO_WHILE:
   case V_FOR_LOOP:
   case V_FOREACH:
      nc->loop = true;
      return;
   case V_NBASSIGN:
      if (vlog_has_delay(v))
         return;   // Updates in a later time step (x_svsim_nba_delay)
      break;
   default:
      return;
   }

   vlog_node_t t = vlog_target(v);
   const int n = vlog_kind(t) == V_CONCAT ? vlog_params(t) : 1;
   for (int i = 0; i < n; i++) {
      vlog_node_t d =
         nba_base_decl(vlog_kind(t) == V_CONCAT ? vlog_param(t, i) : t);
      if (d == NULL)
         continue;
      if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
         d = vlog_ref(d);
      uintptr_t c = (uintptr_t)hash_get(nc->count, d);
      hash_put(nc->count, d, (void *)(c + 1));
   }
}

static int nba_lval_count(vlog_node_t t, vlog_node_t decl)
{
   switch (vlog_kind(t)) {
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return nba_lval_count(vlog_value(t), decl);
   case V_CONCAT:
      {
         int sum = 0;
         for (unsigned i = 0; i < vlog_params(t); i++)
            sum += nba_lval_count(vlog_param(t, i), decl);
         return sum;
      }
   case V_REF:
      if (vlog_has_ref(t)) {
         vlog_node_t d = vlog_ref(t);
         if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
            d = vlog_ref(d);
         return d == decl ? 1 : 0;
      }
      return 0;
   default:
      return 0;
   }
}

// Maximum number of non-blocking assignments to decl along any single
// execution path through v (branches of if/case are mutually exclusive)
static int nba_path_count(vlog_node_t v, vlog_node_t decl)
{
   switch (vlog_kind(v)) {
   case V_NBASSIGN:
      if (vlog_has_delay(v))
         return 0;   // Updates in a later time step (x_svsim_nba_delay)
      return nba_lval_count(vlog_target(v), decl);
   case V_ALWAYS:
   case V_INITIAL:
   case V_SEQ_BLOCK:
   case V_TIMING:
   case V_FORK:
      {
         int sum = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++)
            sum += nba_path_count(vlog_stmt(v, i), decl);
         return sum;
      }
   case V_IF:
      {
         int most = 0;
         for (unsigned i = 0; i < vlog_conds(v); i++) {
            vlog_node_t c = vlog_cond(v, i);
            int sum = 0;
            for (unsigned j = 0; j < vlog_stmts(c); j++)
               sum += nba_path_count(vlog_stmt(c, j), decl);
            most = MAX(most, sum);
         }
         return most;
      }
   case V_CASE:
      {
         int most = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++) {
            vlog_node_t item = vlog_stmt(v, i);
            int sum = 0;
            for (unsigned j = 0; j < vlog_stmts(item); j++)
               sum += nba_path_count(vlog_stmt(item, j), decl);
            most = MAX(most, sum);
         }
         return most;
      }
   case V_FOR_LOOP:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREACH:
   case V_FOREVER:
      {
         int sum = 0;
         for (unsigned i = 0; i < vlog_stmts(v); i++)
            sum += nba_path_count(vlog_stmt(v, i), decl);
         return sum > 0 ? 2 : 0;
      }
   default:
      return 0;
   }
}

// The registers a flip-flop process may assign more than once in one
// sample (two non-blocking assignments along one path, or one in a loop):
// each update that changes the value is an event even when a later one
// restores it, so the sample tells the runtime (vlog_svsim_glitch); with a
// kernel always @(...) reader of such a register (SVSIM_NET_GLITCH) the
// process stays in the kernel, which publishes each update
static bool nba_multi(svsim_model_t *m, const island_proc_t *ip)
{
   const vlog_island_t *isl = m->isl;
   nba_count_t nc = { .count = hash_new(16) };
   vlog_visit(ip->stmt, nba_count_cb, &nc);

   bool kernel_reader = false;
   for (uint32_t j = 0; j < ip->nwrites; j++) {
      const island_sig_t *s = &(isl->sigs[ip->writes[j]]);
      vlog_node_t d = s->decl;
      const uintptr_t c = (uintptr_t)hash_get(nc.count, d);
      if (c > 0) {
         const int path = nba_path_count(ip->stmt, d);
         if (path == 0 || path > 1 || nc.loop) {
            m->sig_multi[ip->writes[j]] = true;
            kernel_reader |= s->glitch_off != 0;
         }
      }
   }

   hash_free(nc.count);
   return kernel_reader;
}

static void eject_proc(svsim_model_t *m, uint32_t p, svsim_eject_t why)
{
   assert(m->proc_ej[p] == SVSIM_EJ_NONE);
   m->proc_ej[p] = why;
}

// Combinational processes that wake each other through nets at net
// granularity: each writes a net another one reads, around a cycle.  A
// combinational cone may store a net more than once in one run (a
// default value, then the value of a branch), and each store that changes
// the net wakes its readers even when the run ends with the value it
// started with; the runtime suppresses that only for a cone woken by its
// own stores (svsim_self_same).  Around a cycle of two or more cones such
// transient stores wake the cones forever, where the kernel, which waits
// on the elements and bits a process reads, settles: those processes
// stay in the kernel.
static void eject_wake_cycles(svsim_model_t *m)
{
   const vlog_island_t *isl = m->isl;
   const uint32_t np = isl->nprocs;

   bool *comb LOCAL = xcalloc_array(MAX(1u, np), sizeof(bool));
   uint32_t ncomb = 0;
   for (uint32_t p = 0; p < np; p++) {
      comb[p] = isl->procs[p].kind == IPROC_COMB
         && m->proc_ej[p] == SVSIM_EJ_NONE;
      ncomb += comb[p];
   }
   if (ncomb < 2)
      return;

   // Combinational readers of each signal (CSR)
   uint32_t *rlo LOCAL = xcalloc_array(isl->nsigs + 1, sizeof(uint32_t));
   for (uint32_t p = 0; p < np; p++) {
      for (uint32_t j = 0; comb[p] && j < isl->procs[p].nreads; j++)
         rlo[isl->procs[p].reads[j] + 1]++;
   }
   for (uint32_t i = 0; i < isl->nsigs; i++)
      rlo[i + 1] += rlo[i];
   uint32_t *rd LOCAL = xmalloc_array(MAX(1u, rlo[isl->nsigs]),
                                      sizeof(uint32_t));
   uint32_t *fill LOCAL = xmalloc_array(MAX(1u, isl->nsigs), sizeof(uint32_t));
   memcpy(fill, rlo, isl->nsigs * sizeof(uint32_t));
   for (uint32_t p = 0; p < np; p++) {
      for (uint32_t j = 0; comb[p] && j < isl->procs[p].nreads; j++)
         rd[fill[isl->procs[p].reads[j]]++] = p;
   }

   // Tarjan's algorithm, iterative; an edge p -> q when p writes a signal
   // q reads.  Frames walk p's writes and each write's readers.
   typedef struct { uint32_t p, w, r; } frame_t;
   uint32_t *index LOCAL = xmalloc_array(MAX(1u, np), sizeof(uint32_t));
   uint32_t *low LOCAL = xmalloc_array(MAX(1u, np), sizeof(uint32_t));
   bool *onstack LOCAL = xcalloc_array(MAX(1u, np), sizeof(bool));
   uint32_t *stack LOCAL = xmalloc_array(MAX(1u, np), sizeof(uint32_t));
   frame_t *frames LOCAL = xmalloc_array(MAX(1u, np), sizeof(frame_t));
   for (uint32_t p = 0; p < np; p++)
      index[p] = UINT32_MAX;

   uint32_t next = 0, sp = 0;
   for (uint32_t root = 0; root < np; root++) {
      if (!comb[root] || index[root] != UINT32_MAX)
         continue;

      uint32_t fp = 0;
      frames[fp++] = (frame_t){ root, 0, UINT32_MAX };
      index[root] = low[root] = next++;
      stack[sp++] = root;
      onstack[root] = true;

      while (fp > 0) {
         frame_t *f = &(frames[fp - 1]);
         const island_proc_t *ip = &(isl->procs[f->p]);
         bool pushed = false;
         while (f->w < ip->nwrites && !pushed) {
            const uint32_t sig = ip->writes[f->w];
            if (f->r == UINT32_MAX)
               f->r = rlo[sig];
            if (f->r >= rlo[sig + 1]) {
               f->w++;
               f->r = UINT32_MAX;
               continue;
            }
            const uint32_t q = rd[f->r++];
            if (q == f->p)
               continue;
            else if (index[q] == UINT32_MAX) {
               index[q] = low[q] = next++;
               stack[sp++] = q;
               onstack[q] = true;
               frames[fp++] = (frame_t){ q, 0, UINT32_MAX };
               pushed = true;
            }
            else if (onstack[q])
               low[f->p] = MIN(low[f->p], index[q]);
         }
         if (pushed)
            continue;

         const uint32_t p = f->p;
         if (low[p] == index[p]) {
            uint32_t n = 0, base = sp;
            do {
               onstack[stack[--base]] = false;
               n++;
            } while (stack[base] != p);
            for (uint32_t k = base; k < sp && n > 1; k++)
               eject_proc(m, stack[k], SVSIM_EJ_WAKE_CYCLE);
            sp = base;
         }
         fp--;
         if (fp > 0)
            low[frames[fp - 1].p] = MIN(low[frames[fp - 1].p], low[p]);
      }
   }
}

static bool arm_ranges_ok(const vlog_island_t *isl, const island_proc_t *ip)
{
   // The runtime tests the event expressions of an always @(...) block as
   // constant bit ranges of vectors (the cone event table): not a select
   // with a non-constant index nor an element of a memory
   if (ip->arm_dyn)
      return false;
   for (uint32_t k = 0; k < ip->n_arm; k++) {
      const island_sig_t *s = &(isl->sigs[ip->arm_sig[k]]);
      const uint64_t bits = (uint64_t)s->width * s->nelems;
      if (ip->arm_lo[k] == 0 && ip->arm_hi[k] + 1 == bits)
         continue;
      else if (s->nelems != 1 || ip->arm_hi[k] >= UINT32_MAX)
         return false;
   }
   return true;
}

static bool arm_partial(const svsim_model_t *m, const island_proc_t *ip)
{
   // Whether an event expression selects part of its net, or a read of the
   // block is not in its event control (e.g. an init-only constant variable):
   // a change of a read net is then not always a sensitivity event
   for (uint32_t k = 0; k < ip->n_arm; k++) {
      const island_sig_t *s = &(m->isl->sigs[ip->arm_sig[k]]);
      if (ip->arm_lo[k] != 0
          || ip->arm_hi[k] + 1 != (uint64_t)s->width * s->nelems)
         return true;
   }
   for (uint32_t r = 0; r < ip->nreads; r++) {
      bool covered = false;
      for (uint32_t k = 0; k < ip->n_arm; k++) {
         if (ip->arm_sig[k] == ip->reads[r]) {
            covered = true;
            break;
         }
      }
      if (!covered)
         return true;
   }
   return false;
}

static void classify_procs(svsim_model_t *m, mir_unit_t *inst_mu)
{
   const vlog_island_t *isl = m->isl;

   hash_t *sig_map = hash_new(MAX(16u, isl->nsigs * 2));
   for (uint32_t i = 0; i < isl->nsigs; i++)
      hash_put(sig_map, isl->sigs[i].decl, (void *)&(isl->sigs[i]));

   // Track generate-scope expansions of IPROC_REPORT processes: a shared
   // generate body has one MIR process unit per orig_stmt, so multiple
   // live expansions cannot share a single (scope_ctx, proc_id) slot.
   // Single expansions (generate-if) and all-dead loops are safe.
   hash_t *gen_rep_cnt = NULL;
   hset_t *gen_rep_live = NULL;
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      const island_proc_t *ip = &(isl->procs[p]);
      if (ip->kind != IPROC_REPORT || !ip->from_gen || ip->orig_stmt == NULL
          || !vlog_has_ident(ip->orig_stmt))
         continue;
      if (gen_rep_cnt == NULL) {
         gen_rep_cnt = hash_new(16);
         gen_rep_live = hset_new(16);
      }
      ident_t id = vlog_ident(ip->orig_stmt);
      uintptr_t cnt = (uintptr_t)hash_get(gen_rep_cnt, id);
      hash_put(gen_rep_cnt, id, (void *)(cnt + 1));
      if (!ip->report_dead)
         hset_insert(gen_rep_live, id);
   }

   for (uint32_t p = 0; p < isl->nprocs; p++) {
      const island_proc_t *ip = &(isl->procs[p]);
      bool forced = false;
      for (uint32_t j = 0; j < ip->nwrites; j++)
         forced |= isl->sigs[ip->writes[j]].eject_reason
            == ISIG_EJ_FORCE_TARGET;

      if (ip->kind == IPROC_REPORT) {
         vlog_node_t reg = ip->from_gen ? ip->orig_stmt : ip->stmt;
         bool ok = !(m->assert_cover && vlog_island_stmt_has_imm_assert(ip->stmt))
            && reg != NULL && vlog_has_ident(reg)
            && ip->domain_id < isl->ndomains
            && isl->domains[ip->domain_id].clk_sig >= 0
            && vlog_island_report_lowerable(isl, ip, sig_map, inst_mu);
         if (ok && ip->from_gen && gen_rep_cnt != NULL) {
            ident_t id = vlog_ident(reg);
            const uintptr_t cnt = (uintptr_t)hash_get(gen_rep_cnt, id);
            if (cnt > 1 && hset_contains(gen_rep_live, id))
               ok = false;
         }
         if (!ok)
            eject_proc(m, p, SVSIM_EJ_REPORT);
      }
      else if (forced)
         eject_proc(m, p, SVSIM_EJ_FORCED);
      else if (!vlog_island_proc_lowerable(isl, ip, sig_map, inst_mu))
         eject_proc(m, p, SVSIM_EJ_LOWERING);
      else if (ip->kind == IPROC_FF && nba_multi(m, ip))
         eject_proc(m, p, SVSIM_EJ_GLITCH);
      else if (ip->kind == IPROC_COMB && ip->arm_off != 0
               && !arm_ranges_ok(isl, ip))
         eject_proc(m, p, SVSIM_EJ_EVENT_SELECT);
      else if (ip->kind == IPROC_COMB && ip->rep_comb && !ip->rep_ok)
         eject_proc(m, p, SVSIM_EJ_EVENT_SELECT);   // No exact event table
   }

   if (gen_rep_cnt != NULL) {
      hash_free(gen_rep_cnt);
      hset_free(gen_rep_live);
   }
   hash_free(sig_map);

   eject_wake_cycles(m);

   // A statement of a generate scope is one process of each expansion
   // (iteration) of its scope, but the scope bodies are lowered once per
   // statement, which is either a cone in every expansion or in none
   // (vlog_island_add_gen_fused): a statement that the island analysis
   // or svsim ejects in one expansion runs in the kernel in all of them
   hset_t *gen_ej = hset_new(16);
   if (m->plan->nexpanded_gens > 0) {
      hset_t *body_stmts = hset_new(64);
      const int nstmts = vlog_stmts(m->body);
      for (int i = 0; i < nstmts; i++)
         hset_insert(body_stmts, vlog_stmt(m->body, i));
      for (uint32_t i = 0; i < m->plan->nejected_procs; i++) {
         vlog_node_t st = m->plan->ejected_procs[i].stmt;
         if (!hset_contains(body_stmts, st) && vlog_has_ident(st))
            hset_insert(gen_ej, vlog_ident(st));
      }
      hset_free(body_stmts);
   }

   // A net written by a cone must have no other writer outside the cones:
   // eject the remaining writers of a net that an ejected process writes
   bool *kernel_w LOCAL = xcalloc_array(MAX(1u, isl->nsigs), sizeof(bool));
   bool changed;
   do {
      changed = false;
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *ip = &(isl->procs[p]);
         if (!ip->from_gen || !vlog_has_ident(ip->orig_stmt))
            continue;
         else if (m->proc_ej[p] != SVSIM_EJ_NONE)
            hset_insert(gen_ej, vlog_ident(ip->orig_stmt));
      }
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *ip = &(isl->procs[p]);
         if (!ip->from_gen || m->proc_ej[p] != SVSIM_EJ_NONE)
            continue;
         else if (!vlog_has_ident(ip->orig_stmt)
                  || hset_contains(gen_ej, vlog_ident(ip->orig_stmt))) {
            eject_proc(m, p, SVSIM_EJ_GENERATE);
            changed = true;
         }
      }
      // Each non-blocking assignment is an update event (IEEE 1800-2017
      // 10.4.2): r <= 0; r <= 'x changes r and changes it back, which
      // wakes a combinational process reading r.  A flip-flop cone commits
      // only the final value of a register without an overwritten value
      // log (glitch_off), so a combinational process in the kernel that
      // reads such a register (one an execution of its flip-flop process
      // may assign twice, island_sig_t multi_nba) would never see the
      // change: its flip-flop writers stay in the kernel too (cone readers
      // see the glitch through x_svsim_glitch)
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *rp = &(isl->procs[p]);
         if (m->proc_ej[p] == SVSIM_EJ_NONE || rp->kind == IPROC_FF
             || rp->kind == IPROC_REPORT)
            continue;
         for (uint32_t j = 0; j < rp->nreads; j++) {
            const uint32_t sig = rp->reads[j];
            const island_sig_t *s = &(isl->sigs[sig]);
            if (!s->multi_nba || s->glitch_off != 0 || s->nelems != 1)
               continue;
            for (uint32_t q = 0; q < isl->nprocs; q++) {
               const island_proc_t *wp = &(isl->procs[q]);
               if (m->proc_ej[q] != SVSIM_EJ_NONE || wp->kind != IPROC_FF)
                  continue;
               for (uint32_t k = 0; k < wp->nwrites; k++) {
                  if (wp->writes[k] == sig) {
                     eject_proc(m, q, SVSIM_EJ_GLITCH);
                     changed = true;
                     break;
                  }
               }
            }
         }
      }
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *ip = &(isl->procs[p]);
         if (m->proc_ej[p] == SVSIM_EJ_NONE)
            continue;
         for (uint32_t j = 0; j < ip->nwrites; j++)
            kernel_w[ip->writes[j]] = true;
      }
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         const island_proc_t *ip = &(isl->procs[p]);
         if (m->proc_ej[p] != SVSIM_EJ_NONE)
            continue;
         for (uint32_t j = 0; j < ip->nwrites; j++) {
            const island_sig_t *s = &(isl->sigs[ip->writes[j]]);
            const bool sole_inout = s->port != NULL
               && vlog_kind(s->port) == V_PORT_DECL
               && vlog_subkind(s->port) == V_PORT_INOUT
               && svsim_plan_current() != NULL
               && svsim_plan_inout_mode(svsim_plan_current(), m->body,
                                        s->port) == SVSIM_INOUT_SOLE_DRIVER;
            const bool in_port = s->port != NULL
               && vlog_kind(s->port) == V_PORT_DECL
               && vlog_subkind(s->port) != V_PORT_OUTPUT
               && !sole_inout;
            if (kernel_w[ip->writes[j]] || in_port) {
               eject_proc(m, p, SVSIM_EJ_SHARED_WRITE);
               changed = true;
               break;
            }
         }
      }
   } while (changed);

   hset_free(gen_ej);
}

static inline const island_sig_t *svsim_model_sig(const svsim_model_t *m,
                                                  uint32_t s)
{
   if (s < m->isl->nsigs)
      return &(m->isl->sigs[s]);
   assert(s - m->isl->nsigs < m->cc_extra_sigs.count);
   return &(m->cc_extra_sigs.items[s - m->isl->nsigs]);
}

static bool svsim_type_two_state(vlog_node_t type)
{
   if (type == NULL)
      return false;
   if (vlog_kind(type) == V_ENUM_DECL) {
      if (!vlog_has_type(type))
         return true;
      return svsim_type_two_state(vlog_get_type(vlog_type(type)));
   }
   if (vlog_kind(type) == V_TYPE_DECL)
      return svsim_type_two_state(vlog_type(type));
   return vlog_is_two_state(type);
}

static bool svsim_var_is_signal(mir_unit_t *inst_mu, mir_value_t var, int hops)
{
   if (mir_is_null(var))
      return false;
   if (hops > 0)
      var = mir_build_var_upref(inst_mu, hops, var.id);
   return mir_points_to(inst_mu, var, MIR_TYPE_SIGNAL);
}

static int32_t svsim_resolve_cc_sig(svsim_model_t *m, mir_unit_t *inst_mu,
                                    hset_t *hide, hash_t *port_map,
                                    hash_t *extra_map, int32_t isl_sig,
                                    vlog_node_t decl)
{
   const vlog_island_t *isl = m->isl;
   if (isl_sig >= 0 && isl_sig < (int32_t)isl->nsigs) {
      if (isl->sigs[isl_sig].nelems != 1)
         return -1;
      if (m->is_gen_body) {
         int hops = 0;
         mir_value_t var = mir_search_object(inst_mu, isl->sigs[isl_sig].decl,
                                             &hops);
         if (!svsim_var_is_signal(inst_mu, var, hops))
            return -1;
      }
      return isl_sig;
   }

   if (decl == NULL)
      return -1;
   if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
      decl = vlog_ref(decl);

   void *prev = hash_get(extra_map, decl);
   if (prev != NULL)
      return (int32_t)(isl->nsigs + ((uintptr_t)prev - 1));

   const vlog_kind_t dk = vlog_kind(decl);
   if (dk != V_VAR_DECL && dk != V_NET_DECL)
      return -1;
   if ((dk == V_VAR_DECL && (vlog_flags(decl) & VLOG_F_USERNET))
       || !vlog_has_type(decl) || vlog_is_real(decl))
      return -1;

   vlog_node_t t = vlog_type(decl);
   if (t == NULL || vlog_is_dynamic_type(t) || vlog_ranges(decl) != 0)
      return -1;
   if (vlog_kind(t) == V_TYPE_DECL && (vlog_flags(t) & VLOG_F_NETTYPE))
      return -1;

   vlog_node_t base = t;
   while (base != NULL && vlog_kind(base) == V_TYPE_DECL
          && vlog_has_type(base))
      base = vlog_type(base);
   if (base == NULL)
      return -1;
   if (vlog_kind(base) == V_UNION_DECL && (vlog_flags(base) & VLOG_F_TAGGED))
      return -1;
   if (vlog_kind(base) == V_DATA_TYPE) {
      switch (vlog_subkind(base)) {
      case DT_IMPLICIT:
      case DT_LOGIC:
      case DT_INTEGER:
      case DT_BYTE:
      case DT_SHORTINT:
      case DT_INT:
      case DT_LONGINT:
      case DT_TIME:
      case DT_BIT:
         break;
      default:
         return -1;
      }
   }

   const uint32_t w = vlog_size(t);
   const uint32_t n = vlog_size(decl);
   if (w == 0 || n != 1)
      return -1;

   const bool in_hide = !m->is_gen_body && hide != NULL
      && hset_contains(hide, decl);
   if (!in_hide) {
      int hops = 0;
      mir_value_t var = mir_search_object(inst_mu, decl, &hops);
      if ((!m->is_gen_body && hops != 0)
          || !svsim_var_is_signal(inst_mu, var, hops))
         return -1;
   }

   const uint32_t eidx = m->cc_extra_sigs.count;
   island_sig_t sig = {
      .decl      = decl,
      .port      = hash_get(port_map, decl),
      .name      = vlog_ident(decl),
      .width     = w,
      .nelems    = 1,
      .two_state = svsim_type_two_state(t)
         || (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS),
      .nwords    = (w + 63u) / 64u,
      .sampled   = true,
   };
   APUSH(m->cc_extra_sigs, sig);
   hash_put(extra_map, decl, (void *)(uintptr_t)(eidx + 1));
   return (int32_t)(isl->nsigs + eidx);
}

static void classify_ccones(svsim_model_t *m, mir_unit_t *inst_mu, hset_t *hide)
{
   const vlog_island_t *isl = m->isl;
   if (isl->nccones == 0)
      return;

   hash_t *port_map = hash_new(32);
   const int ndecls = vlog_decls(m->body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(m->body, i);
      if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
         hash_put(port_map, vlog_ref(d), d);
   }
   hash_t *extra_map = hash_new(32);

   bool *cc_ok LOCAL = xcalloc_array(isl->nccones, sizeof(bool));

   for (uint32_t i = 0; i < isl->nccones; i++) {
      const island_ccone_t *cc = &(isl->ccones[i]);
      vlog_node_t reg = cc->orig_stmt != NULL ? cc->orig_stmt : cc->stmt;
      bool ok = cc->proc_id != 0 && reg != NULL && vlog_has_ident(reg);

      int32_t clk_s = -1;
      if (ok) {
         clk_s = svsim_resolve_cc_sig(m, inst_mu, hide, port_map, extra_map,
                                      cc->clk_sig, cc->clock_decl);
         ok = clk_s >= 0;
      }

      uint32_t *rsigs = NULL;
      if (ok && cc->nread_decls > 0) {
         rsigs = xmalloc_array(cc->nread_decls, sizeof(uint32_t));
         for (uint32_t r = 0; ok && r < cc->nread_decls; r++) {
            const int32_t s = svsim_resolve_cc_sig(m, inst_mu, hide, port_map,
                                                   extra_map, cc->read_sigs[r],
                                                   cc->read_decls[r]);
            if (s < 0)
               ok = false;
            else
               rsigs[r] = (uint32_t)s;
         }
      }

      uint32_t *dsigs = NULL;
      if (ok && cc->ndisable_decls > 0) {
         dsigs = xmalloc_array(cc->ndisable_decls, sizeof(uint32_t));
         for (uint32_t r = 0; ok && r < cc->ndisable_decls; r++) {
            const int32_t s = svsim_resolve_cc_sig(
               m, inst_mu, hide, port_map, extra_map, cc->disable_sigs[r],
               cc->disable_decls[r]);
            if (s < 0)
               ok = false;
            else
               dsigs[r] = (uint32_t)s;
         }
      }

      for (uint32_t h = 0; ok && h < cc->nhists; h++)
         ok = cc->hists[h].width > 0;

      bool has_dis_sig = false;
      if (ok && cc->has_disable && !cc->disable_in_engine
          && cc->disable_flag_decl != NULL) {
         int hops = 0;
         mir_value_t v = mir_search_object(inst_mu, cc->disable_flag_decl,
                                           &hops);
         const bool in_mu = (m->is_gen_body || hops == 0)
            && svsim_var_is_signal(inst_mu, v, hops);
         const bool in_hide = !m->is_gen_body && hide != NULL
            && hset_contains(hide, cc->disable_flag_decl);
         if (!in_mu && !in_hide)
            ok = false;
         else
            has_dis_sig = true;
      }

      if (!ok) {
         free(rsigs);
         free(dsigs);
         continue;
      }

      cc_ok[i] = true;

      uint32_t flags = 0;
      if (cc->has_disable)
         flags |= SVSIM_CCF_HAS_DISABLE;
      if (cc->disable_in_engine)
         flags |= SVSIM_CCF_DISABLE_ENGINE;
      if (cc->has_pass_action)
         flags |= SVSIM_CCF_HAS_PASS;
      if (cc->is_cover)
         flags |= SVSIM_CCF_IS_COVER;
      if (cc->nhists > 0)
         flags |= SVSIM_CCF_HAS_HIST;
      if (cc->has_disable && cc->disable_in_engine && cc->ndisable_decls > 0)
         flags |= SVSIM_CCF_HAS_DIS_FN;

      scc_t sc = {
         .cc_idx      = i,
         .edge        = SVSIM_NONE,
         .flags       = flags,
         .clk_sig     = (uint32_t)clk_s,
         .read_sigs   = rsigs,
         .dis_sigs    = dsigs,
         .has_dis_sig = has_dis_sig,
      };

      if (cc->ndisable_decls > 0) {
         sc.dis_a_off = xcalloc_array(cc->ndisable_decls, sizeof(uint32_t));
         sc.dis_b_off = xcalloc_array(cc->ndisable_decls, sizeof(uint32_t));
         uint32_t doff = 0;
         for (uint32_t r = 0; r < cc->ndisable_decls; r++) {
            const uint32_t nw = svsim_model_sig(m, dsigs[r])->nwords;
            sc.dis_a_off[r] = doff;
            doff += nw * 8u;
            sc.dis_b_off[r] = doff;
            doff += nw * 8u;
         }
         sc.dis_bytes = doff;
      }

      if (cc->nhists > 0) {
         sc.hist_a_off = xcalloc_array(cc->nhists, sizeof(uint32_t));
         sc.hist_b_off = xcalloc_array(cc->nhists, sizeof(uint32_t));
         uint32_t hoff = 0, max_depth = 0;
         for (uint32_t h = 0; h < cc->nhists; h++) {
            const uint32_t nw = (cc->hists[h].width + 63u) / 64u;
            const uint32_t pb = cc->hists[h].depth * nw * 8u;
            sc.hist_a_off[h] = hoff;
            hoff += pb;
            sc.hist_b_off[h] = hoff;
            hoff += pb;
            if (cc->hists[h].depth > max_depth)
               max_depth = cc->hists[h].depth;
         }
         sc.hist_bytes = hoff;
         sc.hist_depth = max_depth;
      }

      APUSH(m->ccones, sc);
   }

   hash_free(port_map);
   hash_free(extra_map);

   if (m->ccones.count == 0)
      return;

   const uint32_t tot_sigs = isl->nsigs + m->cc_extra_sigs.count;
   uint32_t *samp_pos LOCAL = xcalloc_array(MAX(1u, tot_sigs), sizeof(uint32_t));
   for (uint32_t i = 0; i < m->ccones.count; i++) {
      const scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
      for (uint32_t r = 0; r < cc->nread_decls; r++) {
         const uint32_t s = sc->read_sigs[r];
         vlog_node_t sv = cc->sampled_var_decls != NULL
            ? cc->sampled_var_decls[r] : NULL;
         if (samp_pos[s] == 0) {
            samp_pos[s] = m->cc_sampled.count + 1;
            APUSH(m->cc_sampled, s);
            APUSH(m->cc_sampled_var, sv);
         }
         else if (sv != NULL
                  && m->cc_sampled_var.items[samp_pos[s] - 1] == NULL) {
            m->cc_sampled_var.items[samp_pos[s] - 1] = sv;
         }
      }
   }

   if (m->cc_sampled.count > 0) {
      m->cc_shadow_a = xcalloc_array(MAX(1u, tot_sigs), sizeof(uint32_t));
      m->cc_shadow_b = xcalloc_array(MAX(1u, tot_sigs), sizeof(uint32_t));
      uint32_t soff = 0;
      for (uint32_t i = 0; i < m->cc_sampled.count; i++) {
         const uint32_t s = m->cc_sampled.items[i];
         const uint32_t nw = svsim_model_sig(m, s)->nwords;
         m->cc_shadow_a[s] = soff;
         soff += nw * 8u;
         m->cc_shadow_b[s] = soff;
         soff += nw * 8u;
      }
      m->cc_shadow_bytes = soff;
   }

   for (uint32_t i = 0; i < isl->nccone_helpers; i++) {
      const island_ccone_helper_t *h = &(isl->ccone_helpers[i]);
      if (!h->replaceable || h->proc_id == 0)
         continue;
      bool blocked = false;
      if (m->ccones.count < isl->nccones) {
         for (uint32_t j = 0; j < isl->nccones && !blocked; j++) {
            if (cc_ok[j])
               continue;
            const island_ccone_t *rc = &(isl->ccones[j]);
            if (h->kind == CCONE_HELPER_TICK_SYNC)
               blocked = (rc->tick_sync_stmt == h->stmt);
            else if (h->kind == CCONE_HELPER_DISABLE_WATCH)
               blocked = (rc->disable_watch_stmt == h->stmt);
            else if (h->kind == CCONE_HELPER_POSTPONED_SAMPLE) {
               for (uint32_t r = 0; r < rc->nread_decls && !blocked; r++)
                  blocked = (rc->sampled_var_decls[r] == h->target_decl);
            }
         }
      }
      if (!blocked)
         APUSH(m->ccone_helpers, i);
   }
}

////////////////////////////////////////////////////////////////////////////
// Nets

typedef struct {
   svsim_model_t *model;
   hash_t        *decl_net;   // Declaration -> net index + 1
   hset_t        *body_decls; // Body net/var decls eligible as observers
} ref_scan_t;

static int net_of_decl(hash_t *decl_net, vlog_node_t decl)
{
   if (decl != NULL && vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl)) {
      void *v = hash_get(decl_net, vlog_ref(decl));
      if (v != NULL)
         return (int)((uintptr_t)v - 1);
   }
   void *v = hash_get(decl_net, decl);
   return v == NULL ? -1 : (int)((uintptr_t)v - 1);
}

static sobs_t *obs_of_decl(svsim_model_t *m, vlog_node_t decl)
{
   if (decl != NULL && vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
      decl = vlog_ref(decl);
   void *v = m->obs_map != NULL ? hash_get(m->obs_map, decl) : NULL;
   return v == NULL ? NULL : &(m->obs.items[(uintptr_t)v - 1]);
}

static uint32_t mod_inst_count(vlog_node_t inst)
{
   const int nr = vlog_ranges(inst);
   if (nr == 0)
      return 1;

   uint64_t total = 1;
   for (int r = 0; r < nr; r++) {
      int64_t left = 0, right = 0;
      if (!vlog_bounds(vlog_range(inst, r), &left, &right))
         return 0;
      const int64_t span = (left >= right)
         ? (left - right + 1) : (right - left + 1);
      if (span <= 0)
         return 0;
      total *= (uint64_t)span;
   }
   return total > UINT32_MAX ? 0 : (uint32_t)total;
}

static vlog_node_t port_conn_scalar_root(vlog_node_t v, bool *is_slice)
{
   bool sliced = false;
   while (v != NULL) {
      const vlog_kind_t k = vlog_kind(v);
      if (k == V_BIT_SELECT) {
         const int np = vlog_params(v);
         for (int i = 0; i < np; i++) {
            if (!vlog_is_const_arith(vlog_param(v, i)))
               return NULL;
         }
         sliced = true;
         v = vlog_value(v);
      }
      else if (k == V_PART_SELECT) {
         if (!vlog_has_left(v) || !vlog_is_const_arith(vlog_left(v)))
            return NULL;
         if (vlog_has_right(v) && !vlog_is_const_arith(vlog_right(v)))
            return NULL;
         sliced = true;
         v = vlog_value(v);
      }
      else
         break;
   }
   if (v != NULL && vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      *is_slice = sliced;
      return v;
   }
   return NULL;
}

static bool is_scalar_decl(vlog_node_t decl)
{
   const vlog_kind_t dk = vlog_kind(decl);
   if (dk != V_NET_DECL && dk != V_VAR_DECL)
      return false;
   if (dk == V_VAR_DECL && (vlog_flags(decl) & VLOG_F_USERNET))
      return false;
   if (!vlog_has_type(decl) || vlog_is_real(decl))
      return false;
   if (vlog_ranges(decl) > 0 || vlog_size(decl) != 1)
      return false;
   vlog_node_t t = vlog_type(decl);
   if (vlog_is_dynamic_type(t))
      return false;
   vlog_node_t base = t;
   while (base != NULL && vlog_kind(base) == V_TYPE_DECL) {
      if (vlog_flags(base) & VLOG_F_NETTYPE)
         return false;
      base = vlog_has_type(base) ? vlog_type(base) : NULL;
   }
   return base != NULL && vlog_size(t) > 0;
}

static void live_report_ref_cb(vlog_node_t v, void *arg)
{
   ref_scan_t *rs = arg;
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   const int n = net_of_decl(rs->decl_net, vlog_ref(v));
   if (n >= 0) {
      rs->model->nets[n].report_ref = true;
      rs->model->nets[n].live_report_ref = true;
   }
}

static bool specify_lit_simple(vlog_node_t e, int *nlits)
{
   if (vlog_kind(e) == V_BINARY) {
      const vlog_binary_t op = vlog_subkind(e);
      if (op == V_BINARY_LOG_AND || op == V_BINARY_AND)
         return specify_lit_simple(vlog_left(e), nlits)
            && specify_lit_simple(vlog_right(e), nlits);
      return false;
   }
   if (*nlits >= 4)
      return false;
   while (vlog_kind(e) == V_UNARY) {
      const vlog_unary_t op = vlog_subkind(e);
      if (op == V_UNARY_NOT || op == V_UNARY_BITNEG)
         e = vlog_value(e);
      else
         return false;
   }
   if (vlog_kind(e) != V_REF || !vlog_has_ref(e))
      return false;
   vlog_node_t decl = vlog_ref(e);
   if (vlog_kind(decl) == V_PORT_DECL)
      decl = vlog_ref(decl);
   const vlog_kind_t dk = vlog_kind(decl);
   if (dk != V_NET_DECL && dk != V_VAR_DECL)
      return false;
   (*nlits)++;
   return true;
}

static void report_ref_cb(vlog_node_t v, void *arg)
{
   ref_scan_t *rs = arg;
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   const int n = net_of_decl(rs->decl_net, vlog_ref(v));
   if (n >= 0)
      rs->model->nets[n].report_ref = true;
}

static void kernel_ref_cb(vlog_node_t v, void *arg)
{
   ref_scan_t *rs = arg;
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   const int n = net_of_decl(rs->decl_net, vlog_ref(v));
   if (n >= 0)
      rs->model->nets[n].kernel_ref = true;
   else {
      sobs_t *o = obs_of_decl(rs->model, vlog_ref(v));
      if (o != NULL)
         o->kernel_ref = true;
   }
}

static void specify_thunk_cb(vlog_node_t v, void *arg)
{
   if (vlog_kind(v) != V_PATH || !vlog_has_value(v))
      return;
   if (vlog_subkind(v) & (V_PATH_IFNONE | V_PATH_PULSE))
      return;
   int nlits = 0;
   if (!specify_lit_simple(vlog_value(v), &nlits))
      vlog_visit(vlog_value(v), kernel_ref_cb, arg);
}

typedef struct {
   ref_scan_t *rs;
   vlog_node_t skip_target;
} kref_stmt_t;

static void kernel_ref_stmt_pre(vlog_node_t v, void *arg)
{
   kref_stmt_t *ks = arg;
   const vlog_kind_t k = vlog_kind(v);
   if (v == ks->skip_target)
      return;

   if ((k == V_FORCE || k == V_RELEASE) && vlog_has_target(v)) {
      vlog_node_t t = vlog_target(v);
      if (vlog_kind(t) == V_REF && vlog_has_ref(t)) {
         const int n = net_of_decl(ks->rs->decl_net, vlog_ref(t));
         if (n >= 0) {
            ks->rs->model->nets[n].kernel_force = true;
            ks->skip_target = t;
            return;
         }
      }
   }

   kernel_ref_cb(v, ks->rs);
}

static void kernel_ref_stmt_post(vlog_node_t v, void *arg)
{
   kref_stmt_t *ks = arg;
   if (v == ks->skip_target)
      ks->skip_target = NULL;
}

static void scan_kernel_stmt(vlog_node_t s, ref_scan_t *rs)
{
   kref_stmt_t ks = { .rs = rs, .skip_target = NULL };
   vlog_visit_prepost(s, kernel_ref_stmt_pre, kernel_ref_stmt_post, &ks);
}

static void obs_add(ref_scan_t *rs, vlog_node_t root, bool is_slice,
                    uint32_t cnt)
{
   svsim_model_t *m = rs->model;
   vlog_node_t decl = vlog_ref(root);
   const int n = net_of_decl(rs->decl_net, decl);
   if (n >= 0) {
      if (cnt == 0)
         m->nets[n].link_ref = true;
      return;
   }
   const bool is_port = vlog_kind(decl) == V_PORT_DECL;
   if (is_port && vlog_has_ref(decl))
      decl = vlog_ref(decl);
   if ((vlog_kind(decl) != V_NET_DECL && vlog_kind(decl) != V_VAR_DECL)
       || !hset_contains(rs->body_decls, decl))
      return;
   if (is_slice && !is_scalar_decl(decl))
      return;
   sobs_t *o = obs_of_decl(m, decl);
   if (o == NULL) {
      if (m->obs_map == NULL)
         m->obs_map = hash_new(16);
      sobs_t new = { .decl = decl, .desc = SVSIM_NONE };
      APUSH(m->obs, new);
      hash_put(m->obs_map, decl, (void *)(uintptr_t)m->obs.count);
      o = &(m->obs.items[m->obs.count - 1]);
   }
   o->nchild += cnt;
   o->is_port |= is_port;
}

static void obs_scan_cb(vlog_node_t v, void *arg)
{
   // Nets outside the island signals that are whole actuals or static
   // scalar slices of child ports become observer nets
   ref_scan_t *rs = arg;
   if (vlog_kind(v) != V_MOD_INST)
      return;

   const uint32_t cnt = mod_inst_count(v);
   if (cnt == 0)
      return;

   const int nconns = vlog_params(v);
   for (int j = 0; j < nconns; j++) {
      vlog_node_t conn = vlog_param(v, j);
      if (vlog_kind(conn) != V_PORT_CONN || !vlog_has_value(conn))
         continue;
      vlog_node_t value = vlog_value(conn);
      if (vlog_kind(value) == V_CONCAT && !vlog_has_value(value)) {
         // The parts of a concatenation the child may connect with a port
         // link (vlog_lower_port_link): observed, not child ports
         const int nparts = vlog_params(value);
         for (int k = 0; k < nparts; k++) {
            vlog_node_t part = vlog_param(value, k);
            unsigned xf = 0;
            vlog_node_t unwrapped = vlog_unwrap_port_link_xform(part, &xf);
            bool part_slice = false;
            vlog_node_t root = port_conn_scalar_root(
               unwrapped != NULL ? unwrapped : part, &part_slice);
            if (root != NULL)
               obs_add(rs, root, part_slice, 0);
         }
         continue;
      }
      unsigned xf = 0;
      vlog_node_t unwrapped = vlog_unwrap_port_link_xform_ex(value, &xf, true);
      bool is_slice = false;
      vlog_node_t root = port_conn_scalar_root(
         unwrapped != NULL ? unwrapped : value, &is_slice);
      if (root == NULL)
         continue;
      obs_add(rs, root, is_slice, unwrapped != NULL ? 0 : cnt);
   }
}

static bool concat_part_const(vlog_node_t v)
{
   if (vlog_kind(v) == V_NUMBER)
      return true;
   if (vlog_kind(v) == V_CONCAT) {
      if (vlog_has_value(v) && vlog_kind(vlog_value(v)) != V_NUMBER)
         return false;
      for (int i = 0; i < vlog_params(v); i++) {
         if (!concat_part_const(vlog_param(v, i)))
            return false;
      }
      return true;
   }
   return false;
}

static bool link_part_ok(svsim_model_t *m, ref_scan_t *rs, vlog_node_t part,
                         bool allow_xform, bool allow_wide_xor)
{
   if (concat_part_const(part))
      return true;
   unsigned xf = 0;
   vlog_node_t unwrapped = allow_xform
      ? vlog_unwrap_port_link_xform_ex(part, &xf, allow_wide_xor) : NULL;
   bool is_slice = false;
   vlog_node_t root = port_conn_scalar_root(
      unwrapped != NULL ? unwrapped : part, &is_slice);
   if (root == NULL)
      return false;
   vlog_node_t decl = vlog_ref(root);
   if (net_of_decl(rs->decl_net, decl) >= 0)
      return true;
   else if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
      decl = vlog_ref(decl);
   return obs_of_decl(m, decl) != NULL;
}

// Whether every part of concatenation V is a constant literal, a net, or a
// constant select of a net the descriptor lists (a net of the cones or an
// observer)
static bool concat_link_parts(svsim_model_t *m, ref_scan_t *rs, vlog_node_t v)
{
   const int nparts = vlog_params(v);
   for (int k = 0; k < nparts; k++) {
      if (!link_part_ok(m, rs, vlog_param(v, k), true, false))
         return false;
   }
   return true;
}

static void scan_inst_list(svsim_model_t *m, ref_scan_t *rs, vlog_node_t s)
{
   const int ninst = vlog_stmts(s);
   for (int i = 0; i < ninst; i++) {
      vlog_node_t inst = vlog_stmt(s, i);
      if (vlog_kind(inst) != V_MOD_INST) {
         vlog_visit(inst, kernel_ref_cb, rs);
         continue;
      }

      const uint32_t cnt = mod_inst_count(inst);
      const int nconns = vlog_params(inst);
      for (int j = 0; j < nconns; j++) {
         vlog_node_t conn = vlog_param(inst, j);
         if (vlog_kind(conn) == V_PORT_CONN
             && (vlog_flags(conn) & VLOG_F_WILDCARD)) {
            // Implicit .* connections: any net of the body may be the
            // whole actual of a child port, which makes the runtime
            // publish a written net unless it finds that port
            const uint32_t add = cnt > 0 ? cnt : 1;
            for (uint32_t n = 0; n < m->nnets; n++) {
               if (m->nets[n].sig != NULL && m->nets[n].sig->nelems == 1)
                  m->nets[n].nchild += add;
            }
            continue;
         }
         else if (vlog_kind(conn) != V_PORT_CONN) {
            vlog_visit(conn, kernel_ref_cb, rs);
            continue;
         }
         else if (!vlog_has_value(conn))
            continue;

         vlog_node_t value = vlog_value(conn);
         if (cnt > 0 && ((vlog_kind(value) == V_CONCAT && !vlog_has_value(value)
                          && concat_link_parts(m, rs, value))
                         || concat_part_const(value))) {
            // The child connects the parts with a port link, or else with
            // a kernel process the runtime sees waiting on them
            // (svsim_kernel_observed)
            m->n_conn_link++;
            continue;
         }
         if (cnt > 0 && vlog_kind(value) != V_CONCAT) {
            unsigned xf = 0;
            vlog_node_t unwrapped =
               vlog_unwrap_port_link_xform_ex(value, &xf, true);
            if (unwrapped != NULL && link_part_ok(m, rs, value, true, true)) {
               m->n_conn_link++;
               continue;
            }
         }
         bool is_slice = false;
         vlog_node_t root = cnt > 0 ? port_conn_scalar_root(value, &is_slice)
            : NULL;
         const int n = root != NULL
            ? net_of_decl(rs->decl_net, vlog_ref(root)) : -1;
         if (n >= 0 && (!is_slice || (m->nets[n].sig != NULL
                                      && m->nets[n].sig->nelems == 1))) {
            // Whole net or static/genvar slice of a scalar net: the child
            // port either shares its storage slot or bridges via slink
            m->nets[n].nchild += cnt;
            m->n_conn_alias++;
         }
         else if (root != NULL && n < 0 && !is_slice)
            m->n_conn_alias++;   // Whole net outside the cones
         else if (root != NULL && n < 0) {
            vlog_node_t decl = vlog_ref(root);
            if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
               decl = vlog_ref(decl);
            if (hset_contains(rs->body_decls, decl) && is_scalar_decl(decl)
                && obs_of_decl(m, vlog_ref(root)) != NULL)
               m->n_conn_alias++;
            else {
               vlog_visit(value, kernel_ref_cb, rs);
               m->n_conn_expr++;
            }
         }
         else {
            // Dynamic index, unpacked memory slice, or compound expression:
            // stays a kernel port map (published when read)
            vlog_visit(value, kernel_ref_cb, rs);
            m->n_conn_expr++;
         }
      }
   }
}

static void build_nets(svsim_model_t *m, mir_context_t *mc)
{
   const vlog_island_t *isl = m->isl;

   m->nnets = isl->nsigs + m->cc_extra_sigs.count;
   m->nets = xcalloc_array(MAX(1u, m->nnets), sizeof(snet_t));

   hash_t *decl_idx = hash_new(64);
   const int ndecls = vlog_decls(m->body);
   for (int i = 0; i < ndecls; i++)
      hash_put(decl_idx, vlog_decl(m->body, i), (void *)(uintptr_t)(i + 1));

   bool *used LOCAL = xcalloc_array(MAX(1u, m->nnets), sizeof(bool));
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      if (m->proc_ej[p] != SVSIM_EJ_NONE)
         continue;
      const island_proc_t *ip = &(isl->procs[p]);
      if (ip->kind == IPROC_REPORT && ip->report_dead)
         continue;
      for (uint32_t j = 0; j < ip->nreads; j++)
         used[ip->reads[j]] = true;
      for (uint32_t j = 0; j < ip->nwrites; j++)
         used[ip->writes[j]] = true;
      for (uint32_t k = 0; k < ip->n_arm; k++)
         used[ip->arm_sig[k]] = true;
      if (ip->kind == IPROC_FF || ip->kind == IPROC_REPORT) {
         const island_domain_t *dom = &(isl->domains[ip->domain_id]);
         used[dom->clk_sig] = true;
         if (dom->rst_sig >= 0)
            used[dom->rst_sig] = true;
      }
   }
   for (uint32_t i = 0; i < m->ccones.count; i++) {
      const scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
      used[sc->clk_sig] = true;
      for (uint32_t r = 0; r < cc->nread_decls; r++)
         used[sc->read_sigs[r]] = true;
      for (uint32_t r = 0; r < cc->ndisable_decls; r++)
         used[sc->dis_sigs[r]] = true;
   }

   hash_t *decl_net = hash_new(MAX(16u, m->nnets * 2));
   for (uint32_t i = 0; i < m->nnets; i++) {
      const island_sig_t *s = svsim_model_sig(m, i);
      snet_t *n = &(m->nets[i]);
      n->sig = s;
      n->used = used[i];
      n->desc = SVSIM_NONE;

      void *di = hash_get(decl_idx, s->decl);
      if (di == NULL && s->port != NULL)
         di = hash_get(decl_idx, s->port);
      n->decl = (di == NULL || s->gen_path != NULL)
         ? SVSIM_NONE : (uint32_t)((uintptr_t)di - 1);

      if (s->port != NULL)
         n->flags |= SVSIM_NET_PORT;
      if (s->two_state)
         n->flags |= SVSIM_NET_TWO_STATE;
      if (vlog_has_type(s->decl) && vlog_is_signed(s->decl))
         n->flags |= SVSIM_NET_SIGNED;
      if (s->glitch_off != 0)
         n->flags |= SVSIM_NET_GLITCH;
      // Hierarchical references, forces and the like; a net the island
      // analysis only shares with a child instance (SHARED_EJECTED) is
      // classified by the port connection scan below, and one only held by
      // a body-local force/release (FORCE_HELD) keeps its signal without
      // publishing on every store unless a kernel process reads it.
      if (s->eject_reason == ISIG_EJ_FORCE_HELD)
         n->kernel_force = true;
      else if (s->eject_reason != ISIG_EJ_NONE
               && s->eject_reason != ISIG_EJ_SHARED_EJECTED)
         n->kernel_ref = true;

      hash_put(decl_net, s->decl, (void *)(uintptr_t)(i + 1));
   }
   hash_free(decl_idx);

   // Everything in the body that is not a cone runs in the kernel and
   // reads or writes the kernel signals of the nets it names
   hset_t *cone_stmts = hset_new(64);
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      if (m->proc_ej[p] == SVSIM_EJ_NONE) {
         hset_insert(cone_stmts, isl->procs[p].stmt);
         if (isl->procs[p].elided_pull != NULL)
            hset_insert(cone_stmts, isl->procs[p].elided_pull);
      }
   }
   for (uint32_t i = 0; i < m->ccones.count; i++)
      hset_insert(cone_stmts, isl->ccones[m->ccones.items[i].cc_idx].stmt);
   for (uint32_t i = 0; i < m->ccone_helpers.count; i++)
      hset_insert(cone_stmts,
                  isl->ccone_helpers[m->ccone_helpers.items[i]].stmt);

   hset_t *body_decls = hset_new(MAX(16, ndecls * 2));
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(m->body, i);
      if (vlog_kind(d) == V_NET_DECL || vlog_kind(d) == V_VAR_DECL)
         hset_insert(body_decls, d);
   }

   ref_scan_t rs = {
      .model      = m,
      .decl_net   = decl_net,
      .body_decls = body_decls,
   };

   const int nstmts0 = m->is_gen_body ? 0 : vlog_stmts(m->body);
   for (int i = 0; i < nstmts0; i++) {
      vlog_node_t s = vlog_stmt(m->body, i);
      if (vlog_kind(s) == V_INST_LIST) {
         const int ninst = vlog_stmts(s);
         for (int j = 0; j < ninst; j++)
            obs_scan_cb(vlog_stmt(s, j), &rs);
      }
   }
   if (m->plan->nexpanded_gens > 0) {
      for (uint32_t i = 0; i < m->plan->ngen_ext_stmts; i++) {
         vlog_node_t gs = m->plan->gen_ext_stmts[i];
         if (vlog_kind(gs) == V_INST_LIST) {
            const int ninst = vlog_stmts(gs);
            for (int j = 0; j < ninst; j++)
               obs_scan_cb(vlog_stmt(gs, j), &rs);
         }
      }
   }

   // Tasks and functions the kernel processes call, initial values and
   // unfused net declaration assignments read nets from the kernel too
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(m->body, i);
      if (hset_contains(cone_stmts, d))
         continue;
      vlog_visit(d, kernel_ref_cb, &rs);
   }

   hset_t *expanded = hset_new(16);
   for (uint32_t i = 0; i < m->plan->nexpanded_gens; i++)
      hset_insert(expanded, m->plan->expanded_gens[i]);

   const int nstmts = vlog_stmts(m->body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(m->body, i);
      if (hset_contains(cone_stmts, s) || hset_contains(expanded, s))
         continue;
      if (m->is_gen_body) {
         const vlog_kind_t sk = vlog_kind(s);
         if ((sk == V_ASSIGN || sk == V_ALWAYS)
             && vlog_island_gen_stmt_fused(mc, m->qual, s))
            continue;
         if (sk == V_ALWAYS
             && vlog_island_engine_proc_id(mc, m->qual, s, NULL) != 0)
            continue;
         if (sk == V_INST_LIST)
            continue;
      }
      if (vlog_kind(s) == V_INST_LIST)
         scan_inst_list(m, &rs, s);
      else if (vlog_kind(s) == V_SPECIFY) {
         // Retain kernel signals for internal specify/tcheck references
         // without publishing them; general path-condition expressions that
         // lower to RT_PD_COND_THUNK still need kernel publication.
         vlog_visit(s, report_ref_cb, &rs);
         vlog_visit(s, specify_thunk_cb, &rs);
      }
      else
         scan_kernel_stmt(s, &rs);
   }

   // The generate constructs the analysis expanded: the expansions of the
   // statements that run in the kernel (which name the generate-local
   // nets of their own expansion), and the other statements of the scopes
   if (m->plan->nexpanded_gens > 0) {
      for (uint32_t i = 0; i < m->plan->nejected_procs; i++) {
         vlog_node_t es = m->plan->ejected_procs[i].stmt;
         if (!hset_contains(cone_stmts, es))
            scan_kernel_stmt(es, &rs);
      }
      for (uint32_t p = 0; p < isl->nprocs; p++) {
         if (isl->procs[p].from_gen && m->proc_ej[p] != SVSIM_EJ_NONE)
            vlog_visit(isl->procs[p].stmt, kernel_ref_cb, &rs);
      }
      for (uint32_t i = 0; i < m->plan->ngen_ext_stmts; i++) {
         vlog_node_t gs = m->plan->gen_ext_stmts[i];
         if (vlog_kind(gs) == V_INST_LIST)
            scan_inst_list(m, &rs, gs);
         else
            vlog_visit(gs, kernel_ref_cb, &rs);
      }
   }
   // Owned IPROC_REPORT processes keep their kernel process body so it can be
   // woken on hit: their read nets stay unpublished (not kernel_ref), but must
   // retain kernel signals (report_ref prevents decide_hidden from omitting
   // the signal).
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      if (m->proc_ej[p] == SVSIM_EJ_NONE && isl->procs[p].kind == IPROC_REPORT) {
         vlog_visit(isl->procs[p].stmt,
                    isl->procs[p].report_dead ? report_ref_cb : live_report_ref_cb,
                    &rs);
      }
   }
   // Owned C-cones keep their kernel action tail and fallback/verify body:
   // nets referenced by action blocks stay published (kernel_ref), while
   // sampled/disable/clock reads stay unpublished but retain kernel signals
   // (report_ref prevents decide_hidden from omitting them).
   for (uint32_t i = 0; i < m->ccones.count; i++) {
      const scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
      m->nets[sc->clk_sig].report_ref = true;
      for (uint32_t r = 0; r < cc->nread_decls; r++)
         m->nets[sc->read_sigs[r]].report_ref = true;
      for (uint32_t r = 0; r < cc->ndisable_decls; r++)
         m->nets[sc->dis_sigs[r]].report_ref = true;
      const int nconds = vlog_conds(cc->assert_stmt);
      for (int c = 0; c < nconds; c++)
         vlog_visit(vlog_cond(cc->assert_stmt, c), kernel_ref_cb, &rs);
   }

   hset_free(expanded);
   hset_free(cone_stmts);
   hash_free(decl_net);
   hset_free(body_decls);

   // Besides the nets of the cones, the descriptor lists the ports and the
   // actuals of child ports, so the runtime sees on which side of a port
   // svsim runs and whether a kernel process of this body reads the net
   // (svsim_boundary_pub)
   for (uint32_t i = 0; i < isl->nsigs; i++) {
      snet_t *n = &(m->nets[i]);
      if (n->used)
         continue;

      const island_sig_t *s = n->sig;
      const bool plain = s->nelems == 1 && s->gen_path == NULL
         && (s->eject_reason == ISIG_EJ_NONE
             || s->eject_reason == ISIG_EJ_SHARED_EJECTED
             || s->eject_reason == ISIG_EJ_HIER_REF
             || s->eject_reason == ISIG_EJ_FORCE_TARGET
             || s->eject_reason == ISIG_EJ_FORCE_HELD);
      if (!plain || (s->port == NULL && n->nchild == 0))
         n->sig = NULL;
   }
}

////////////////////////////////////////////////////////////////////////////
// Cones

static uint32_t find_edge(svsim_model_t *m, uint32_t net, uint32_t bit,
                          uint8_t edge, bool async)
{
   for (uint32_t i = 0; i < m->edges.count; i++) {
      const sedge_t *e = &(m->edges.items[i]);
      if (e->net == net && e->bit == bit && e->edge == edge
          && e->async == async)
         return i;
   }
   sedge_t e = { .net = net, .bit = bit, .edge = edge, .async = async };
   APUSH(m->edges, e);
   return m->edges.count - 1;
}

// Variables a combinational process may read before it writes them
// ("early" reads).  A variable the process assigns as a whole with a
// blocking assignment on every path before it reads it does not make its
// value an input: the process need not wake when it changes (its own
// stores included), and the 2-state variant need not put it back
// (decide_fast).  Anything not understood counts as an early read.
typedef struct {
   hset_t *early;     // Declarations read before they are assigned
   bool    unknown;   // A call: every read is early
} early_ctx_t;

typedef A(vlog_node_t) defd_t;   // Assigned on every path so far

static bool defd_has(const defd_t *d, vlog_node_t n)
{
   for (unsigned i = 0; i < d->count; i++) {
      if (d->items[i] == n)
         return true;
   }
   return false;
}

static void defd_add(defd_t *d, vlog_node_t n)
{
   if (!defd_has(d, n))
      APUSH(*d, n);
}

static void defd_copy(defd_t *dst, const defd_t *src)
{
   ATRIM(*dst, 0);
   for (unsigned i = 0; i < src->count; i++)
      APUSH(*dst, src->items[i]);
}

static void defd_intersect(defd_t *acc, const defd_t *other)
{
   unsigned k = 0;
   for (unsigned i = 0; i < acc->count; i++) {
      if (defd_has(other, acc->items[i]))
         acc->items[k++] = acc->items[i];
   }
   ATRIM(*acc, k);
}

static void early_ref_cb(vlog_node_t v, void *arg)
{
   void **a = arg;
   early_ctx_t *ec = a[0];
   const defd_t *defd = a[1];
   switch (vlog_kind(v)) {
   case V_USER_FCALL:
   case V_USER_TCALL:
      ec->unknown = true;
      return;
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         if (defd == NULL || !defd_has(defd, d)) {
            hset_insert(ec->early, d);
         }
      }
      return;
   default:
      return;
   }
}

static void early_scan(early_ctx_t *ec, vlog_node_t expr, const defd_t *defd)
{
   void *arg[2] = { ec, (void *)defd };
   vlog_visit(expr, early_ref_cb, arg);
}

static void early_stmt(early_ctx_t *ec, vlog_node_t s, defd_t *defd);

// The branches of an if or case: what each assigns on every path, and
// with an else or default branch what all of them do
static void early_branches(early_ctx_t *ec, vlog_node_t *const *stmts,
                           const unsigned *nstmts, unsigned nbranch,
                           bool complete, defd_t *defd)
{
   defd_t acc = AINIT, d = AINIT;
   for (unsigned b = 0; b < nbranch; b++) {
      defd_copy(&d, defd);
      for (unsigned j = 0; j < nstmts[b]; j++)
         early_stmt(ec, stmts[b][j], &d);
      if (b == 0)
         defd_copy(&acc, &d);
      else
         defd_intersect(&acc, &d);
   }
   if (complete && nbranch > 0)
      defd_copy(defd, &acc);
   ACLEAR(acc);
   ACLEAR(d);
}

// Walks statement S with DEFD the variables assigned on every path so far
static void early_stmt(early_ctx_t *ec, vlog_node_t s, defd_t *defd)
{
   switch (vlog_kind(s)) {
   case V_ALWAYS:
   case V_SEQ_BLOCK:
      for (unsigned i = 0; i < vlog_stmts(s); i++)
         early_stmt(ec, vlog_stmt(s, i), defd);
      break;
   case V_TIMING:
      // The event control (for always_comb and @* the implicit list of
      // what the body reads) only says when the body runs: a run caused
      // by a variable the body assigns before it reads it changes nothing
      for (unsigned i = 0; i < vlog_stmts(s); i++)
         early_stmt(ec, vlog_stmt(s, i), defd);
      break;
   case V_BASSIGN:
      {
         if (vlog_has_delay(s)) {
            ec->unknown = true;
            break;
         }
         early_scan(ec, vlog_value(s), defd);
         vlog_node_t t = vlog_target(s);
         const int n = vlog_kind(t) == V_CONCAT ? vlog_params(t) : 1;
         for (int i = 0; i < n; i++) {
            vlog_node_t ti = vlog_kind(t) == V_CONCAT ? vlog_param(t, i) : t;
            if (vlog_kind(ti) == V_REF && vlog_has_ref(ti))
               defd_add(defd, vlog_ref(ti));
            else
               early_scan(ec, ti, defd);   // Selects keep the other bits
         }
      }
      break;
   case V_IF:
   case V_CASE:
      {
         const bool is_if = vlog_kind(s) == V_IF;
         const unsigned nb = is_if ? vlog_conds(s) : vlog_stmts(s);
         if (!is_if)
            early_scan(ec, vlog_value(s), defd);
         bool complete = false;
         vlog_node_t **stmts = xmalloc_array(MAX(nb, 1u), sizeof(void *));
         unsigned *ns = xmalloc_array(MAX(nb, 1u), sizeof(unsigned));
         for (unsigned i = 0; i < nb; i++) {
            vlog_node_t c = is_if ? vlog_cond(s, i) : vlog_stmt(s, i);
            if (is_if) {
               if (vlog_has_value(c))
                  early_scan(ec, vlog_value(c), defd);
               else
                  complete = true;
            }
            else {
               for (unsigned p = 0; p < vlog_params(c); p++)
                  early_scan(ec, vlog_param(c, p), defd);
               complete |= vlog_params(c) == 0;
            }
            ns[i] = vlog_stmts(c);
            stmts[i] = xmalloc_array(MAX(ns[i], 1u), sizeof(vlog_node_t));
            for (unsigned j = 0; j < ns[i]; j++)
               stmts[i][j] = vlog_stmt(c, j);
         }
         early_branches(ec, stmts, ns, nb, complete, defd);
         for (unsigned i = 0; i < nb; i++)
            free(stmts[i]);
         free(stmts);
         free(ns);
      }
      break;
   default:
      // Loops and anything else: every variable it mentions is read
      // early, and it assigns nothing on every path
      early_scan(ec, s, defd);
      break;
   }
}

// Island signal SIG of process IP may be read by it before it writes it
static bool early_read(const early_ctx_t *ec, const island_sig_t *sig)
{
   if (ec->unknown)
      return true;
   vlog_node_t d = sig->decl;
   if (hset_contains(ec->early, d))
      return true;
   if (sig->port != NULL && hset_contains(ec->early, sig->port))
      return true;
   if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d)
       && hset_contains(ec->early, vlog_ref(d)))
      return true;
   return false;
}

static void early_analyse(const island_proc_t *ip, early_ctx_t *ec)
{
   ec->early = hset_new(16);
   ec->unknown = ip->kind != IPROC_COMB;
   if (!ec->unknown) {
      defd_t defd = AINIT;
      early_stmt(ec, ip->stmt, &defd);
      ACLEAR(defd);
   }
}

static void build_cones(svsim_model_t *m)
{
   const vlog_island_t *isl = m->isl;

   free(m->proc_cone);   // A placeholder from the generate path
   m->proc_cone = xmalloc_array(MAX(1u, isl->nprocs), sizeof(uint32_t));
   hset_t *dead_gen = NULL;

   for (uint32_t p = 0; p < isl->nprocs; p++) {
      m->proc_cone[p] = SVSIM_NONE;
      if (m->proc_ej[p] != SVSIM_EJ_NONE)
         continue;

      const island_proc_t *ip = &(isl->procs[p]);
      if (ip->kind == IPROC_REPORT && ip->report_dead) {
         // Constant-false guard: claim at runtime so kernel sensitivity is
         // skipped, emitting no cone work.  Deduplicate shared generate loops.
         bool dup = false;
         if (ip->from_gen && ip->orig_stmt != NULL
             && vlog_has_ident(ip->orig_stmt)) {
            if (dead_gen == NULL)
               dead_gen = hset_new(16);
            ident_t id = vlog_ident(ip->orig_stmt);
            dup = hset_contains(dead_gen, id);
            if (!dup)
               hset_insert(dead_gen, id);
         }
         if (!dup) {
            APUSH(m->dead_reports, p + 1);
            APUSH(m->dead_report_procs, p);
         }
         continue;
      }

      const uint32_t id = m->cones.count;

      scone_t c = {
         .edge       = SVSIM_NONE,
         .async_edge = SVSIM_NONE,
         .nodes      = ip->node_count,
         .region     = id,
         .rep        = id,
      };
      APUSH(c.members, p);

      // A run of a process with unique, unique0 or priority checks drops
      // the violation reports it queued earlier in the time step and may
      // queue new ones (vlog_lower_svsim_proc): it must run exactly when
      // the kernel would run the process, at every clock edge for a
      // flip-flop and never as part of another cone
      c.unique = vlog_svsim_stmt_unique(ip->stmt);
      if (c.unique && ip->kind == IPROC_FF)
         c.flags |= SVSIM_CF_NO_SKIP;

      switch (ip->kind) {
      case IPROC_ASSIGN:
         c.kind = SVSIM_CONE_ASSIGN;
         c.flags |= SVSIM_CF_RESET_RUN;
         c.delayed = ip->delayed;
         c.init = ip->init;
         break;
      case IPROC_COMB:
         c.kind = SVSIM_CONE_COMB;
         c.has_comb = true;
         c.has_nba = ip->has_nba;
         if (ip->arm_off != 0)
            c.flags |= SVSIM_CF_ARM_WAIT;
         if (vlog_kind(ip->stmt) == V_ALWAYS) {
            switch (vlog_subkind(ip->stmt)) {
            case V_ALWAYS_COMB:
            case V_ALWAYS_COMB_DONE:
            case V_ALWAYS_LATCH:
            case V_ALWAYS_LATCH_DONE:
               c.flags |= SVSIM_CF_RESET_RUN;
               break;
            default:
               break;
            }
         }
         break;
      case IPROC_FF:
         if (vlog_kind(ip->stmt) == V_UDP_TABLE) {
            c.kind = SVSIM_CONE_FF;
            c.sequdp = true;
            c.flags |= SVSIM_CF_NO_SKIP;
            const int nins = vlog_ports(m->body) - 1;
            const uint32_t used = vlog_udp_svsim_seq_inputs_used(m->body);
            for (int j = 0; j < nins; j++) {
               if (!(used & (UINT32_C(1) << j)))
                  continue;
               ident_t pname = vlog_ident(vlog_ref(vlog_port(m->body, j + 1)));
               uint32_t sig = UINT32_MAX;
               for (uint32_t r = 0; r < ip->nreads && sig == UINT32_MAX; r++) {
                  if (isl->sigs[ip->reads[r]].name == pname)
                     sig = ip->reads[r];
               }
               assert(sig != UINT32_MAX);
               const uint32_t e = find_edge(m, sig, 0, SVSIM_EDGE_ANY,
                                            c.seq_edges.count > 0);
               APUSH(c.seq_edges, e);
            }
            assert(c.seq_edges.count > 0);
            c.edge = c.seq_edges.items[0];
            break;
         }
         {
            c.kind = SVSIM_CONE_FF;
            const island_domain_t *dom = &(isl->domains[ip->domain_id]);
            const uint32_t clk_bit =
               isl->sigs[dom->clk_sig].width - 1u - dom->clk_bit;
            c.edge = find_edge(m, dom->clk_sig, clk_bit,
                               dom->clk_posedge
                               ? SVSIM_EDGE_POS : SVSIM_EDGE_NEG, false);
            if (dom->rst_sig >= 0) {
               const uint32_t rst_bit =
                  isl->sigs[dom->rst_sig].width - 1u - dom->rst_bit;
               c.async_edge = find_edge(m, dom->rst_sig, rst_bit,
                                        dom->rst_posedge
                                        ? SVSIM_EDGE_POS : SVSIM_EDGE_NEG,
                                        true);
            }
         }
         break;
      case IPROC_REPORT:
         {
            c.kind = SVSIM_CONE_FF;
            c.flags |= SVSIM_CF_REPORT;
            c.report_proc_id = p + 1;
            const island_domain_t *dom = &(isl->domains[ip->domain_id]);
            const uint32_t clk_bit =
               isl->sigs[dom->clk_sig].width - 1u - dom->clk_bit;
            c.edge = find_edge(m, dom->clk_sig, clk_bit,
                               dom->clk_posedge
                               ? SVSIM_EDGE_POS : SVSIM_EDGE_NEG, false);
            if (dom->rst_sig >= 0) {
               const uint32_t rst_bit =
                  isl->sigs[dom->rst_sig].width - 1u - dom->rst_bit;
               c.async_edge = find_edge(m, dom->rst_sig, rst_bit,
                                        dom->rst_posedge
                                        ? SVSIM_EDGE_POS : SVSIM_EDGE_NEG,
                                        true);
            }
         }
         break;
      }

      // A variable the process assigns before it reads it is not an
      // input (early_stmt)
      early_ctx_t ec;
      early_analyse(ip, &ec);
      for (uint32_t j = 0; j < ip->nreads; j++) {
         bool written = false;
         for (uint32_t k = 0; k < ip->nwrites && !written; k++)
            written = ip->writes[k] == ip->reads[j];
         if (written && !early_read(&ec, &(isl->sigs[ip->reads[j]])))
            continue;
         APUSH(c.reads, ip->reads[j]);
         list_add_unique(&(m->nets[ip->reads[j]].readers), id);
      }
      hset_free(ec.early);
      // The signals of non-blocking assignments with a delay come last
      // (svsim_cone_desc_t ndly)
      for (int pass = 0; pass < 2; pass++) {
         for (uint32_t j = 0; j < ip->nwrites; j++) {
            bool dly = false;
            for (uint32_t k = 0; k < ip->ndly_writes && !dly; k++)
               dly = ip->dly_writes[k] == ip->writes[j];
            if (dly != (pass == 1))
               continue;
            APUSH(c.writes, ip->writes[j]);
            list_add_unique(&(m->nets[ip->writes[j]].writers), id);
            if (c.kind == SVSIM_CONE_FF
                && (m->nets[ip->writes[j]].flags & SVSIM_NET_GLITCH))
               c.flags |= SVSIM_CF_NO_SKIP;
            c.ndly += dly;
         }
      }

      // The updates a sample schedules are made later and leave the next
      // values alone, so a sample with the same inputs as the last one
      // cannot be known to change nothing: the cone runs on every edge
      if (c.ndly > 0)
         c.flags |= SVSIM_CF_NO_SKIP;

      if (c.kind == SVSIM_CONE_COMB) {
         for (uint32_t j = 0; j < c.reads.count; j++) {
            if (list_contains(&(c.writes), c.reads.items[j]))
               c.flags |= SVSIM_CF_SELF_READ;
         }
      }

      // An always @(...) block is woken by an event on its event control
      // (IEEE 1800-2017 9.4.2), which may name a net it does not read: the
      // runtime wakes it on a change of any net of an event expression
      // and tests the bits the expression selects (the cone event table)
      for (uint32_t k = 0; k < ip->n_arm; k++) {
         if (!list_contains(&(c.reads), ip->arm_sig[k])) {
            APUSH(c.reads, ip->arm_sig[k]);
            list_add_unique(&(m->nets[ip->arm_sig[k]].readers), id);
         }
      }

      APUSH(m->cones, c);
      m->proc_cone[p] = id;
   }

   if (dead_gen != NULL)
      hset_free(dead_gen);

   for (uint32_t i = 0; i < m->ccones.count; i++) {
      scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
      sc->edge = find_edge(m, sc->clk_sig, 0,
                           cc->clk_posedge ? SVSIM_EDGE_POS : SVSIM_EDGE_NEG,
                           false);
   }
}

////////////////////////////////////////////////////////////////////////////
// Bit-level combinational graph

static bool proc_range(const island_proc_t *ip, uint32_t sig, bool write,
                       uint32_t k, uint64_t *lo, uint64_t *hi)
{
   const island_bit_range_t *r = write ? ip->wranges : ip->rranges;
   const uint32_t n = write ? ip->nwranges : ip->nrranges;
   uint32_t seen = 0;
   for (uint32_t i = 0; i < n; i++) {
      if (r[i].sig == sig && seen++ == k) {
         *lo = r[i].lo;
         *hi = r[i].hi;
         return true;
      }
   }
   return false;
}

// Whether a write of sig by process pu can change a bit process pv reads
static bool procs_overlap(const vlog_island_t *isl, uint32_t pu, uint32_t pv,
                          uint32_t sig)
{
   const island_proc_t *u = &(isl->procs[pu]);
   const island_proc_t *v = &(isl->procs[pv]);

   uint64_t wlo, whi, rlo, rhi;
   if (u->ranges_whole || v->ranges_whole
       || !proc_range(u, sig, true, 0, &wlo, &whi)
       || !proc_range(v, sig, false, 0, &rlo, &rhi))
      return true;   // Whole signal on one side

   for (uint32_t i = 0; proc_range(u, sig, true, i, &wlo, &whi); i++) {
      for (uint32_t j = 0; proc_range(v, sig, false, j, &rlo, &rhi); j++) {
         if (wlo <= rhi && rlo <= whi)
            return true;
      }
   }
   return false;
}

static void build_graph(svsim_model_t *m)
{
   const vlog_island_t *isl = m->isl;

   for (uint32_t n = 0; n < m->nnets; n++) {
      snet_t *net = &(m->nets[n]);
      if (net->sig == NULL)
         continue;

      bool false_edge = false;
      for (uint32_t i = 0; i < net->writers.count; i++) {
         const uint32_t u = net->writers.items[i];
         scone_t *cu = &(m->cones.items[u]);
         if (cu->kind == SVSIM_CONE_FF || cu->delayed)
            continue;   // Its readers see its stores later
         for (uint32_t j = 0; j < net->readers.count; j++) {
            const uint32_t v = net->readers.items[j];
            const scone_t *cv = &(m->cones.items[v]);
            if (u == v || cv->kind == SVSIM_CONE_FF)
               continue;
            if (procs_overlap(isl, cu->members.items[0],
                              cv->members.items[0], n))
               list_add_unique(&(cu->succ), v);
            else {
               false_edge = true;
               m->n_false_edges++;
            }
         }
      }

      if (false_edge)
         net->flags |= SVSIM_NET_BITORDER;
   }
}

// Kahn's algorithm over the live combinational cones; returns false if
// a cycle remains and fills topo (live combinational cones) otherwise
static bool topo_sort(svsim_model_t *m, u32_list_t *topo)
{
   const uint32_t ncones = m->cones.count;
   uint32_t *indeg LOCAL = xcalloc_array(MAX(1u, ncones), sizeof(uint32_t));

   for (uint32_t u = 0; u < ncones; u++) {
      const scone_t *c = &(m->cones.items[u]);
      if (c->dead || c->kind == SVSIM_CONE_FF)
         continue;
      for (uint32_t i = 0; i < c->succ.count; i++)
         indeg[c->succ.items[i]]++;
   }

   uint32_t ncomb = 0;
   for (uint32_t u = 0; u < ncones; u++) {
      const scone_t *c = &(m->cones.items[u]);
      if (c->dead || c->kind == SVSIM_CONE_FF)
         continue;
      ncomb++;
      if (indeg[u] == 0)
         APUSH(*topo, u);
   }

   for (uint32_t i = 0; i < topo->count; i++) {
      const scone_t *c = &(m->cones.items[topo->items[i]]);
      for (uint32_t j = 0; j < c->succ.count; j++) {
         if (--indeg[c->succ.items[j]] == 0)
            APUSH(*topo, c->succ.items[j]);
      }
   }

   if (topo->count != ncomb) {
      m->n_cycle_cones = ncomb - topo->count;
      return false;
   }
   return true;
}

// When topo_sort finds cycles and the island analysis found each of them
// free of cycles at bit level, the edges inside them are dropped and the
// order is made again: the runtime evaluates a cone again when a cone
// after it changes a net it reads (svsim_settle_l0), until the values
// reach their one fixed point
static bool accept_bit_cycles(svsim_model_t *m, u32_list_t *topo)
{
   const vlog_island_t *isl = m->isl;
   const uint32_t ncones = m->cones.count;

   // The island cycle of a cone, + 1, or 0
   int *scc LOCAL = xcalloc_array(MAX(1u, ncones), sizeof(int));
   for (uint32_t u = 0; u < ncones; u++) {
      const scone_t *c = &(m->cones.items[u]);
      if (c->dead || c->kind == SVSIM_CONE_FF || c->members.count != 1)
         continue;
      const island_proc_t *ip = &(isl->procs[c->members.items[0]]);
      if (ip->bit_acyclic)
         scc[u] = ip->scc_id + 1;
   }

   for (uint32_t u = 0; u < ncones; u++) {
      scone_t *c = &(m->cones.items[u]);
      if (scc[u] == 0)
         continue;
      uint32_t keep = 0;
      for (uint32_t j = 0; j < c->succ.count; j++) {
         const uint32_t v = c->succ.items[j];
         if (scc[v] == scc[u])
            c->cycle = m->cones.items[v].cycle = true;
         else
            c->succ.items[keep++] = v;
      }
      ATRIM(c->succ, keep);
   }

   ATRIM(*topo, 0);
   const uint32_t ncycle = m->n_cycle_cones;
   if (!topo_sort(m, topo))
      return false;

   m->n_cycle_cones = ncycle;
   return true;
}

////////////////////////////////////////////////////////////////////////////
// Merging single-reader chains

#define NET_OBSERVED (SVSIM_NET_PUB | SVSIM_NET_PORT | SVSIM_NET_CLOCK \
                      | SVSIM_NET_MEM | SVSIM_NET_GLITCH)

static bool net_hidden(const svsim_model_t *m, uint32_t n)
{
   const snet_t *net = &(m->nets[n]);
   if (net->kernel_ref || net->nchild > 0 || (net->flags & NET_OBSERVED)
       || net->sig->nelems != 1)
      return false;

   // A net that is written from outside (force, release, put) must wake
   // its readers: a reader merged into the cone that writes it is not in
   // the net's fan-out, so such a net is not merged through
   return !svsim_plan_body_writable(svsim_plan_current(), m->body,
                                    net->sig->decl);
}

static bool mergeable(const scone_t *c)
{
   // Only cones that run at time zero and have no state of their own
   return c->kind != SVSIM_CONE_FF && (c->flags & SVSIM_CF_RESET_RUN)
      && !(c->flags & (SVSIM_CF_ARM_WAIT | SVSIM_CF_SELF_READ))
      && !c->unique && !c->delayed && !c->init && !c->cycle && !c->has_nba;
}

// The single cone reading every net u writes, if all are hidden
static uint32_t sole_reader(svsim_model_t *m, uint32_t u)
{
   const scone_t *c = &(m->cones.items[u]);
   uint32_t reader = SVSIM_NONE;

   for (uint32_t i = 0; i < c->writes.count; i++) {
      const uint32_t n = c->writes.items[i];
      const snet_t *net = &(m->nets[n]);
      if (!net_hidden(m, n))
         return SVSIM_NONE;
      for (uint32_t j = 0; j < net->writers.count; j++) {
         if (uf_find(m->cones.items, net->writers.items[j], false) != u)
            return SVSIM_NONE;
      }
      for (uint32_t j = 0; j < net->readers.count; j++) {
         const uint32_t r = uf_find(m->cones.items, net->readers.items[j],
                                    false);
         if (r == u)
            continue;
         else if (reader == SVSIM_NONE)
            reader = r;
         else if (reader != r)
            return SVSIM_NONE;
      }
   }

   return reader;
}

static void merge_into(svsim_model_t *m, uint32_t u, uint32_t v)
{
   scone_t *cu = &(m->cones.items[u]);
   scone_t *cv = &(m->cones.items[v]);

   // u runs first: it precedes v in topological order
   u32_list_t members = AINIT;
   for (uint32_t i = 0; i < cu->members.count; i++)
      APUSH(members, cu->members.items[i]);
   for (uint32_t i = 0; i < cv->members.count; i++)
      APUSH(members, cv->members.items[i]);
   ACLEAR(cv->members);
   cv->members = members;

   // Reads of v that u produces become internal
   u32_list_t reads = AINIT;
   for (uint32_t i = 0; i < cu->reads.count; i++)
      list_add_unique(&reads, cu->reads.items[i]);
   for (uint32_t i = 0; i < cv->reads.count; i++) {
      if (!list_contains(&(cu->writes), cv->reads.items[i]))
         list_add_unique(&reads, cv->reads.items[i]);
   }
   ACLEAR(cv->reads);
   cv->reads = reads;

   for (uint32_t i = 0; i < cu->writes.count; i++)
      list_add_unique(&(cv->writes), cu->writes.items[i]);

   if (cu->has_comb) {
      cv->kind = SVSIM_CONE_COMB;
      cv->has_comb = true;
   }
   else if (cv->kind == SVSIM_CONE_CONNECT && cu->kind == SVSIM_CONE_ASSIGN)
      cv->kind = SVSIM_CONE_ASSIGN;

   cv->nodes += cu->nodes;

   // u's only successor was v; edges into u are redirected to v by the
   // caller through rep
   cu->dead = true;
   cu->rep = v;
   m->n_merged++;
}

static void merge_chains(svsim_model_t *m, const u32_list_t *topo)
{
   const uint32_t ncones = m->cones.count;

   for (uint32_t i = 0; i < topo->count; i++) {
      const uint32_t u = topo->items[i];
      scone_t *cu = &(m->cones.items[u]);
      if (cu->dead || !mergeable(cu) || cu->writes.count == 0)
         continue;

      const uint32_t v = sole_reader(m, u);
      if (v == SVSIM_NONE)
         continue;

      scone_t *cv = &(m->cones.items[v]);
      if (cv->dead || !mergeable(cv) || (cu->has_comb && cv->has_comb)
          || cu->nodes + cv->nodes > SVSIM_CHUNK_NODES)
         continue;

      // u's successors are exactly {v} at bit level too (the nets it
      // writes are read by v alone), so merging cannot form a cycle
      merge_into(m, u, v);
   }

   // Successor lists may still name merged cones: redirect to the cone
   // that absorbed them
   for (uint32_t u = 0; u < ncones; u++) {
      scone_t *c = &(m->cones.items[u]);
      if (c->dead)
         continue;
      u32_list_t succ = AINIT;
      for (uint32_t j = 0; j < c->succ.count; j++) {
         const uint32_t r = uf_find(m->cones.items, c->succ.items[j], false);
         if (r != u)
            list_add_unique(&succ, r);
      }
      ACLEAR(c->succ);
      c->succ = succ;
   }
}

////////////////////////////////////////////////////////////////////////////
// Levels, regions and order

static bool is_latency0(const scone_t *c)
{
   return svsim_cone_latency(c->kind) == 0;
}

static void compute_levels(svsim_model_t *m, const u32_list_t *topo)
{
   scone_t *cones = m->cones.items;

   for (uint32_t i = 0; i < topo->count; i++) {
      scone_t *c = &(cones[topo->items[i]]);
      if (c->dead)
         continue;
      m->n_levels = MAX(m->n_levels, c->level + 1);
      for (uint32_t j = 0; j < c->succ.count; j++) {
         scone_t *s = &(cones[c->succ.items[j]]);
         s->level = MAX(s->level, c->level + 1);
         // A region is evaluated straight through when one of its inputs
         // changes: an initial block runs only once
         if (is_latency0(c) && is_latency0(s) && !c->init && !c->has_nba) {
            s->rlevel = MAX(s->rlevel, c->rlevel + 1);
            const uint32_t a = uf_find(cones, topo->items[i], true);
            const uint32_t b = uf_find(cones, c->succ.items[j], true);
            if (a != b)
               cones[MAX(a, b)].region = MIN(a, b);
         }
      }
   }
}

static __thread const svsim_model_t *sort_model;

static int cone_cmp(const void *pa, const void *pb)
{
   const uint32_t a = *(const uint32_t *)pa, b = *(const uint32_t *)pb;
   const scone_t *ca = &(sort_model->cones.items[a]);
   const scone_t *cb = &(sort_model->cones.items[b]);

   // Latency-0 cones by region then level, then combinational processes
   // by level, then flip-flops by edge group
   const int ga = is_latency0(ca) ? 0 : ca->kind == SVSIM_CONE_COMB ? 1 : 2;
   const int gb = is_latency0(cb) ? 0 : cb->kind == SVSIM_CONE_COMB ? 1 : 2;
   if (ga != gb)
      return ga - gb;

   uint64_t ka, kb;
   if (ga == 0) {
      ka = ((uint64_t)ca->region << 32) | ca->rlevel;
      kb = ((uint64_t)cb->region << 32) | cb->rlevel;
   }
   else if (ga == 1) {
      ka = ca->level;
      kb = cb->level;
   }
   else {
      ka = ca->edge;
      kb = cb->edge;
   }

   if (ka != kb)
      return ka < kb ? -1 : 1;
   return a < b ? -1 : (a > b);
}

static void order_cones(svsim_model_t *m)
{
   scone_t *cones = m->cones.items;
   const uint32_t ncones = m->cones.count;

   m->order = xmalloc_array(MAX(1u, ncones), sizeof(uint32_t));
   m->n_live = 0;
   for (uint32_t u = 0; u < ncones; u++) {
      if (!cones[u].dead) {
         if (is_latency0(&(cones[u])))
            cones[u].region = uf_find(cones, u, true);
         m->order[m->n_live++] = u;
      }
   }

   sort_model = m;
   qsort(m->order, m->n_live, sizeof(uint32_t), cone_cmp);
   sort_model = NULL;

   // Region heads (regions of more than one cone)
   for (uint32_t i = 0; i < m->n_live; ) {
      scone_t *c = &(cones[m->order[i]]);
      if (!is_latency0(c)) {
         i++;
         continue;
      }
      uint32_t end = i + 1;
      while (end < m->n_live && is_latency0(&(cones[m->order[end]]))
             && cones[m->order[end]].region == c->region)
         end++;
      if (end - i > 1) {
         c->flags |= SVSIM_CF_REGION;
         m->n_regions++;
         m->max_region = MAX(m->max_region, end - i);
      }
      i = end;
   }

   for (uint32_t i = 0; i < m->n_live; i++)
      cones[m->order[i]].order = i;
}

// Chunk functions of at most SVSIM_CHUNK_NODES nodes, a cone with a
// 2-state variant counting twice: a chunk function that grows past the
// size the JIT compiles with optimisation (jit_llvm_base_olevel) runs
// unoptimised code
static void assign_chunks(svsim_model_t *m)
{
   uint32_t chunk = 0, local = 0, nodes = 0;
   bool any = false;
   for (uint32_t i = 0; i < m->n_live; i++) {
      scone_t *c = &(m->cones.items[m->order[i]]);
      if (c->sequdp) {
         c->chunk = SVSIM_CHUNK_NONE;
         c->local = 0;
         continue;
      }
      const uint32_t cn = (c->flags & SVSIM_CF_FAST) ? 2 * c->nodes : c->nodes;
      if (local > 0 && nodes + cn > SVSIM_CHUNK_NODES) {
         chunk++;
         local = nodes = 0;
      }
      c->chunk = chunk;
      c->local = local++;
      nodes += cn;
      any = true;
   }
   m->n_chunks = any ? chunk + 1 : 0;
}

////////////////////////////////////////////////////////////////////////////
// Descriptor

typedef struct {
   svsim_model_t *model;
   hset_t        *nba;     // Declarations assigned with <=
} nba_scan_t;

static void nba_scan_cb(vlog_node_t v, void *arg)
{
   nba_scan_t *ns = arg;
   if (vlog_kind(v) != V_NBASSIGN || vlog_has_delay(v))
      return;

   vlog_node_t t = vlog_target(v);
   while (vlog_kind(t) == V_BIT_SELECT || vlog_kind(t) == V_PART_SELECT
          || vlog_kind(t) == V_MEMBER_REF)
      t = vlog_value(t);

   if (vlog_kind(t) == V_REF && vlog_has_ref(t))
      hset_insert(ns->nba, vlog_ref(t));
   else if (vlog_kind(t) == V_CONCAT) {
      for (int i = 0; i < vlog_params(t); i++) {
         vlog_node_t p = vlog_param(t, i);
         while (vlog_kind(p) == V_BIT_SELECT || vlog_kind(p) == V_PART_SELECT
                || vlog_kind(p) == V_MEMBER_REF)
            p = vlog_value(p);
         if (vlog_kind(p) == V_REF && vlog_has_ref(p))
            hset_insert(ns->nba, vlog_ref(p));
      }
   }
}

static uint32_t ff_shadow_words(svsim_model_t *m, const scone_t *c)
{
   nba_scan_t ns = { .model = m, .nba = hset_new(16) };
   for (uint32_t i = 0; i < c->members.count; i++)
      vlog_visit(m->isl->procs[c->members.items[i]].stmt, nba_scan_cb, &ns);

   uint32_t words = 0, targets = 0;
   for (uint32_t i = 0; i < c->writes.count; i++) {
      const island_sig_t *s = m->nets[c->writes.items[i]].sig;
      if (s->nelems > 1)
         continue;   // NBA queue
      if (hset_contains(ns.nba, s->decl)
          || (s->port != NULL && hset_contains(ns.nba, s->port))) {
         words += s->nwords;
         targets++;
      }
   }
   hset_free(ns.nba);

   return words + (targets + 63) / 64;
}

// The 2-state variant of a cone (SVSIM_CF_FAST, vlog_svsim_fast_entry)
// may return a deopt code after some of its stores; the exact variant then
// runs from the values the cone started with.  Its stores before the
// deopt point are the ones the exact variant makes on the same path, so
// only a net that the cone may read before it writes it must be put back:
// a net a process reads and writes with a blocking assignment.  Merged
// cones are in evaluation order, so a net one member writes and a later
// one reads needs nothing.  A memory cannot be put back: a cone that
// reads and writes one with blocking assignments has no 2-state variant.
#define SVSIM_FAST_RESTORE_WORDS 32

// Off unless NVC_SVSIM_2S=1: with the unknown planes tested at every
// evaluation the variants cost more than they save (C906 CoreMark: 911 G
// instructions without them, 997 G with them compiled in but not run,
// 1020 G running them); they become useful once a cone can know that its
// inputs are clean without loading their unknown planes
static bool svsim_fast_enabled(void)
{
   static int on = -1;
   int v = relaxed_load(&on);
   if (unlikely(v < 0)) {
      const char *env = getenv("NVC_SVSIM_2S");
      v = env != NULL && *env != '\0' && *env != '0';
      atomic_store(&on, v);
   }
   return v;
}

// A continuous assignment that only moves bits (a reference, a constant
// select, a concatenation): its 2-state variant would load and store as
// much as the exact one, after testing the unknown bits
static bool expr_moves_bits(vlog_node_t v)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_NUMBER:
      return true;
   case V_BIT_SELECT:
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (vlog_kind(vlog_param(v, i)) != V_NUMBER)
            return false;
      }
      return expr_moves_bits(vlog_value(v));
   case V_PART_SELECT:
      return vlog_kind(vlog_left(v)) == V_NUMBER
         && vlog_kind(vlog_right(v)) == V_NUMBER
         && expr_moves_bits(vlog_value(v));
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(v); i++) {
         if (!expr_moves_bits(vlog_param(v, i)))
            return false;
      }
      return true;
   default:
      return false;
   }
}

static void decide_fast(svsim_model_t *m)
{
   if (!svsim_fast_enabled())
      return;

   const vlog_island_t *isl = m->isl;
   for (uint32_t i = 0; i < m->n_live; i++) {
      scone_t *c = &(m->cones.items[m->order[i]]);
      if (c->report_proc_id != 0 || c->delayed || c->init || c->ndly > 0
          || c->has_nba || c->sequdp)
         continue;

      bool four_state = false;
      for (uint32_t j = 0; j < c->reads.count && !four_state; j++) {
         const island_sig_t *s = m->nets[c->reads.items[j]].sig;
         four_state = !s->two_state || s->nelems > 1;
      }
      if (!four_state)
         continue;   // The exact variant is already two-state
      else if (2 * c->nodes > SVSIM_CHUNK_NODES)
         continue;   // Both variants would not fit one chunk function

      bool moves = true;
      for (uint32_t k = 0; k < c->members.count && moves; k++) {
         const island_proc_t *ip = &(isl->procs[c->members.items[k]]);
         const vlog_kind_t sk = vlog_kind(ip->stmt);
         moves = ip->kind == IPROC_ASSIGN
            && (sk == V_ASSIGN || sk == V_NET_DECL)
            && expr_moves_bits(vlog_value(ip->stmt));
      }
      if (moves)
         continue;

      // A net needs putting back when the first member that reads it
      // comes no later than the first that writes it with a blocking
      // assignment
      bool ok = true;
      uint32_t words = 0;
      for (uint32_t k = 0; k < c->members.count && ok; k++) {
         const island_proc_t *ip = &(isl->procs[c->members.items[k]]);
         nba_scan_t ns = { .model = m, .nba = NULL };
         if (ip->kind == IPROC_FF) {
            ns.nba = hset_new(16);
            vlog_visit(ip->stmt, nba_scan_cb, &ns);
         }
         early_ctx_t ec;
         early_analyse(ip, &ec);
         for (uint32_t j = 0; j < ip->nwrites && ok; j++) {
            const uint32_t w = ip->writes[j];
            const island_sig_t *s = &(isl->sigs[w]);
            if (list_contains(&(c->restore), w))
               continue;
            if (!early_read(&ec, s)) {
               // Assigned before it is read: by this member on every
               // path, and no earlier member reads it (merged cones are
               // in evaluation order and the earlier members' reads are
               // checked when they are visited)
               bool earlier = false;
               for (uint32_t q = 0; q < k && !earlier; q++) {
                  const island_proc_t *iq =
                     &(isl->procs[c->members.items[q]]);
                  for (uint32_t r = 0; r < iq->nreads && !earlier; r++)
                     earlier = iq->reads[r] == w;
               }
               if (!earlier)
                  continue;
            }
            if (ns.nba != NULL
                && (hset_contains(ns.nba, s->decl)
                    || (s->port != NULL && hset_contains(ns.nba, s->port))))
               continue;   // Non-blocking: written to the next values

            bool read_first = false, written_before = false;
            for (uint32_t q = 0; q <= k && !read_first; q++) {
               const island_proc_t *iq = &(isl->procs[c->members.items[q]]);
               for (uint32_t r = 0; r < iq->nreads && !read_first; r++)
                  read_first = iq->reads[r] == w;
               if (q < k) {
                  for (uint32_t x = 0; x < iq->nwrites; x++)
                     written_before |= iq->writes[x] == w;
                  if (written_before)
                     break;
               }
            }
            if (!read_first || written_before)
               continue;

            if (s->nelems > 1)
               ok = false;
            else {
               words += 2 * s->nwords;
               APUSH(c->restore, w);
            }
         }
         if (ns.nba != NULL)
            hset_free(ns.nba);
         hset_free(ec.early);
      }

      if (ok && words <= SVSIM_FAST_RESTORE_WORDS)
         c->flags |= SVSIM_CF_FAST;
      else
         ATRIM(c->restore, 0);
   }
}

// A net that only its combinational writer cone sees (no cone reads it,
// nothing in the kernel or another instance observes it, no edge group)
// needs no mark after a store: the mark would wake nobody and publish
// nothing.  Only a forced value would have to be put back, so the
// generated store still marks once the instance may have a forced net
// (SVSIM_NET_UNMARKED, svsim_inst_ctx_t.mark_all).  So does the store of
// a net that a kernel process turns out to observe at run time (a
// hierarchical name in another module).
// A continuous assignment of a whole net to a whole net of the same
// shape and value set (assign clk_out = clk_in): the runtime may make the
// copy itself when the source changes (SVSIM_CF_COPY)
static bool vref_names(vlog_node_t v, const island_sig_t *s)
{
   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return false;
   vlog_node_t d = vlog_ref(v);
   return d == s->decl || (s->port != NULL && d == s->port);
}

static void decide_copies(svsim_model_t *m)
{
   const vlog_island_t *isl = m->isl;
   for (uint32_t i = 0; i < m->n_live; i++) {
      scone_t *c = &(m->cones.items[m->order[i]]);
      if (c->report_proc_id != 0 || c->delayed)
         continue;
      if (c->kind != SVSIM_CONE_ASSIGN || c->members.count != 1
          || c->reads.count != 1 || c->writes.count != 1
          || c->reads.items[0] == c->writes.items[0])
         continue;

      const island_proc_t *ip = &(isl->procs[c->members.items[0]]);
      const vlog_kind_t sk = vlog_kind(ip->stmt);
      if (ip->kind != IPROC_ASSIGN || (sk != V_ASSIGN && sk != V_NET_DECL))
         continue;

      const island_sig_t *src = &(isl->sigs[c->reads.items[0]]);
      const island_sig_t *dst = &(isl->sigs[c->writes.items[0]]);
      if (src->width != dst->width || src->nelems != 1 || dst->nelems != 1
          || src->two_state != dst->two_state
          || src->gen_path != NULL || dst->gen_path != NULL)
         continue;

      if (vlog_kind(dst->decl) == V_NET_DECL
          && (vlog_subkind(dst->decl) == V_NET_TRI0
              || vlog_subkind(dst->decl) == V_NET_TRI1))
         continue;

      const bool tgt_ok = (sk == V_NET_DECL)
         ? (ip->stmt == dst->decl)
         : vref_names(vlog_target(ip->stmt), dst);
      if (tgt_ok && vref_names(vlog_value(ip->stmt), src))
         c->flags |= SVSIM_CF_COPY;
   }
}

static void decide_unmarked(svsim_model_t *m)
{
   uint32_t *nread = xcalloc_array(MAX(1u, m->nnets), sizeof(uint32_t));
   uint32_t *nwrite = xcalloc_array(MAX(1u, m->nnets), sizeof(uint32_t));
   bool *ffw = xcalloc_array(MAX(1u, m->nnets), sizeof(bool));
   for (uint32_t i = 0; i < m->n_live; i++) {
      const scone_t *c = &(m->cones.items[m->order[i]]);
      for (uint32_t j = 0; j < c->reads.count; j++)
         nread[c->reads.items[j]]++;
      for (uint32_t j = 0; j < c->writes.count; j++) {
         nwrite[c->writes.items[j]]++;
         ffw[c->writes.items[j]] |= c->kind == SVSIM_CONE_FF;
      }
   }
   for (uint32_t i = 0; i < m->edges.count; i++)
      nread[m->edges.items[i].net]++;
   for (uint32_t i = 0; i < m->ccones.count; i++) {
      const scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(m->isl->ccones[sc->cc_idx]);
      for (uint32_t r = 0; r < cc->nread_decls; r++)
         nread[sc->read_sigs[r]]++;
      for (uint32_t r = 0; r < cc->ndisable_decls; r++)
         nread[sc->dis_sigs[r]]++;
   }

   const uint32_t seen = SVSIM_NET_PUB | SVSIM_NET_PORT | SVSIM_NET_CLOCK
      | SVSIM_NET_MEM | SVSIM_NET_INPUT | SVSIM_NET_OUTPUT | SVSIM_NET_GLITCH
      | SVSIM_NET_OBSERVER | SVSIM_NET_OBS_PORT;

   for (uint32_t n = 0; n < m->nnets; n++) {
      snet_t *net = &(m->nets[n]);
      if (net->sig != NULL && net->sig->nelems == 1 && !net->kernel_ref
          && !net->kernel_force
          && net->nchild == 0 && !net->link_ref && !(net->flags & seen)
          && nread[n] == 0
          && nwrite[n] == 1 && !ffw[n])
         net->flags |= SVSIM_NET_UNMARKED;
   }

   free(nread);
   free(nwrite);
   free(ffw);
}

static void report_cb(vlog_node_t v, void *arg)
{
   switch (vlog_kind(v)) {
   case V_SYS_TCALL:
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
   case V_EXPECT:
      *(bool *)arg = true;
      break;
   case V_CASE:
   case V_IF:
      if (vlog_flags(v) & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))
         *(bool *)arg = true;
      break;
   default:
      break;
   }
}

// Cones that may issue a report or warning (unique and priority checks,
// assertions, system tasks): never removed as dead by the runtime
static void decide_report(svsim_model_t *m)
{
   for (uint32_t i = 0; i < m->n_live; i++) {
      scone_t *c = &(m->cones.items[m->order[i]]);
      bool report = false;
      for (uint32_t j = 0; j < c->members.count && !report; j++)
         vlog_visit(m->isl->procs[c->members.items[j]].stmt, report_cb,
                    &report);
      if (report)
         c->flags |= SVSIM_CF_REPORT;
   }
}

// Nets of the access plan's hidden set (svsim_plan_body_hidden) that
// only cones read and write and that no kernel process, port or child
// instance needs get no kernel signal: the lowering leaves the signal
// out, the runtime keeps the value in the arena only
static void decide_hidden(svsim_model_t *m, hset_t *hide)
{
   if (hide == NULL)
      return;

   hset_t *obs = hset_new(16);
   for (uint32_t i = 0; i < m->obs.count; i++)
      hset_insert(obs, m->obs.items[i].decl);

   const uint32_t seen = SVSIM_NET_PUB | SVSIM_NET_PORT | SVSIM_NET_INPUT
      | SVSIM_NET_OUTPUT | SVSIM_NET_GLITCH | SVSIM_NET_OBSERVER
      | SVSIM_NET_OBS_PORT;

   for (uint32_t n = 0; n < m->nnets; n++) {
      snet_t *net = &(m->nets[n]);
      const island_sig_t *s = net->sig;
      if (s == NULL || s->port != NULL || s->gen_path != NULL
          || !hset_contains(hide, s->decl) || hset_contains(obs, s->decl))
         continue;
      else if (!net->used || net->writers.count == 0 || net->kernel_ref
               || net->kernel_force || net->report_ref || net->nchild > 0
               || net->link_ref || (net->flags & seen)
               || s->eject_reason != ISIG_EJ_NONE)
         continue;

      net->hidden = true;
      net->flags |= SVSIM_NET_HIDDEN;
      if (vlog_kind(s->decl) == V_NET_DECL)
         net->flags |= SVSIM_NET_ZINIT;
   }

   hset_free(obs);
}

static void finish_net_flags(svsim_model_t *m)
{
   for (uint32_t n = 0; n < m->nnets; n++) {
      snet_t *net = &(m->nets[n]);
      if (net->sig == NULL)
         continue;

      // Every writer is a cone, live or merged into a live one
      const bool written = net->writers.count > 0;

      const vlog_node_t port = net->sig->port;
      const svsim_inout_mode_t iom = (port != NULL
                                      && vlog_kind(port) == V_PORT_DECL
                                      && vlog_subkind(port) == V_PORT_INOUT
                                      && svsim_plan_current() != NULL)
         ? svsim_plan_inout_mode(svsim_plan_current(), m->body, port)
         : SVSIM_INOUT_BIDIR;
      const bool in_port = port != NULL && vlog_kind(port) == V_PORT_DECL
         && (vlog_subkind(port) == V_PORT_INPUT
             || iom == SVSIM_INOUT_READ_ONLY);
      const bool out_port = port != NULL && vlog_kind(port) == V_PORT_DECL
         && (vlog_subkind(port) == V_PORT_OUTPUT
             || iom == SVSIM_INOUT_SOLE_DRIVER);

      (void)in_port;

      // PUB: a kernel process of this body reads the net.  OUTPUT: a
      // cone writes it and another instance may read it; the runtime
      // keeps the kernel signal current if that instance is not run by
      // svsim or does not share the net (svsim_boundary_pub).  INPUT: a
      // cone reads a net no cone writes (ingress watch).
      if (net->kernel_ref)
         net->flags |= SVSIM_NET_PUB;
      if (written && (out_port || net->nchild > 0))
         net->flags |= SVSIM_NET_OUTPUT;
      if (!written && net->used)
         net->flags |= SVSIM_NET_INPUT;
   }
}

static void *build_desc(svsim_model_t *m, size_t *size)
{
   const vlog_island_t *isl = m->isl;

   for (uint32_t i = 0; i < m->n_live; i++) {
      const scone_t *c = &(m->cones.items[m->order[i]]);
      if (c->kind == SVSIM_CONE_FF) {
         for (uint32_t j = 0; j + c->ndly < c->writes.count; j++)
            m->nets[c->writes.items[j]].flags |= SVSIM_NET_FFW;
      }
   }

   svsim_desc_builder_t *b = svsim_desc_builder_new(istr(isl->mod_name));

   for (uint32_t n = 0; n < m->nnets; n++) {
      snet_t *net = &(m->nets[n]);
      if (net->sig == NULL)
         continue;

      const island_sig_t *s = net->sig;
      const uint32_t flags = net->flags & ~(SVSIM_NET_PORT | SVSIM_NET_MEM
                                            | SVSIM_NET_CLOCK);
      if (net->flags & SVSIM_NET_PORT)
         net->desc = svsim_desc_add_port_net(b, istr(s->name), s->width,
                                             s->nelems, flags, net->decl);
      else
         net->desc = svsim_desc_add_net(b, istr(s->name), s->width,
                                        s->nelems, flags, net->decl);
      svsim_desc_set_nchild(b, net->desc, net->nchild);
   }

   for (uint32_t i = 0; i < m->obs.count; i++) {
      sobs_t *o = &(m->obs.items[i]);
      o->desc = svsim_desc_add_net(b, istr(vlog_ident(o->decl)), 1, 1,
                                   SVSIM_NET_OBSERVER
                                   | (o->kernel_ref ? SVSIM_NET_PUB : 0)
                                   | (o->is_port ? SVSIM_NET_OBS_PORT : 0),
                                   SVSIM_NONE);
      svsim_desc_set_nchild(b, o->desc, o->nchild);
   }

   uint32_t *edge_desc LOCAL =
      xmalloc_array(MAX(1u, m->edges.count), sizeof(uint32_t));
   for (uint32_t i = 0; i < m->edges.count; i++) {
      const sedge_t *e = &(m->edges.items[i]);
      edge_desc[i] = svsim_desc_add_edge_bit(b, m->nets[e->net].desc, e->bit,
                                             e->edge, e->async);
   }

   hash_t *stmt_idx = hash_new(64);
   const int nstmts = vlog_stmts(m->body);
   for (int i = 0; i < nstmts; i++)
      hash_put(stmt_idx, vlog_stmt(m->body, i), (void *)(uintptr_t)(i + 1));

   u32_list_t reads = AINIT, writes = AINIT;
   m->shadow_words = 0;
   for (uint32_t i = 0; i < m->n_live; i++) {
      const scone_t *c = &(m->cones.items[m->order[i]]);

      ATRIM(reads, 0);
      ATRIM(writes, 0);
      for (uint32_t j = 0; j < c->reads.count; j++)
         APUSH(reads, m->nets[c->reads.items[j]].desc);
      for (uint32_t j = 0; j < c->writes.count; j++)
         APUSH(writes, m->nets[c->writes.items[j]].desc);

      void *si = hash_get(stmt_idx, isl->procs[c->members.items[0]].stmt);
      const uint32_t stmt = si == NULL ? SVSIM_NONE
         : (uint32_t)((uintptr_t)si - 1);

      const uint32_t id = svsim_desc_add_cone(
         b, c->kind, c->flags, c->chunk, c->local, reads.items, reads.count,
         writes.items, writes.count,
         c->edge == SVSIM_NONE ? SVSIM_NONE : edge_desc[c->edge], stmt);
      assert(id == i);

      if (c->async_edge != SVSIM_NONE)
         svsim_desc_set_async_edge(b, id, edge_desc[c->async_edge]);

      if (c->ndly > 0)
         svsim_desc_set_cone_ndly(b, id, c->ndly);

      if (c->sequdp) {
         const uint32_t nrows =
            vlog_udp_svsim_seq_encode(m->body, NULL, NULL, NULL, NULL);
         svsim_seq_row_t *rows LOCAL =
            xmalloc_array(MAX(1u, nrows), sizeof(svsim_seq_row_t));
         bool has_init = false, has_level_row = false;
         uint8_t init_val = SVSIM_SEQ_VAL_X;
         vlog_udp_svsim_seq_encode(m->body, rows, &has_init, &init_val,
                                   &has_level_row);

         uint32_t *se LOCAL =
            xmalloc_array(c->seq_edges.count, sizeof(uint32_t));
         for (uint32_t j = 0; j < c->seq_edges.count; j++)
            se[j] = edge_desc[c->seq_edges.items[j]];

         const int nins = vlog_ports(m->body) - 1;
         uint32_t in_nets[SVSIM_SEQUDP_MAX_INPUTS];
         const island_proc_t *ip0 = &(isl->procs[c->members.items[0]]);
         for (int j = 0; j < nins; j++) {
            ident_t pname = vlog_ident(vlog_ref(vlog_port(m->body, j + 1)));
            uint32_t sig = UINT32_MAX;
            for (uint32_t r = 0; r < ip0->nreads && sig == UINT32_MAX; r++) {
               if (isl->sigs[ip0->reads[r]].name == pname)
                  sig = ip0->reads[r];
            }
            assert(sig != UINT32_MAX);
            in_nets[j] = m->nets[sig].desc;
         }

         svsim_desc_set_cone_sequdp(b, id, rows, nrows, se, c->seq_edges.count,
                                    in_nets, (uint32_t)nins, has_init, init_val,
                                    has_level_row);
      }

      if (c->report_proc_id != 0)
         svsim_desc_set_cone_report_proc(b, id, c->report_proc_id);

      vlog_node_t first = isl->procs[c->members.items[0]].stmt;
      if (vlog_has_ident(first))
         svsim_desc_set_cone_name(b, id, istr(vlog_ident(first)));

      const island_proc_t *ip0 = &(isl->procs[c->members.items[0]]);
      if (c->kind == SVSIM_CONE_COMB && ip0->arm_off != 0
          && arm_partial(m, ip0)) {
         assert(c->members.count == 1);
         uint32_t *t LOCAL = xmalloc_array(3 * ip0->n_arm, sizeof(uint32_t));
         for (uint32_t k = 0; k < ip0->n_arm; k++) {
            t[3 * k] = m->nets[ip0->arm_sig[k]].desc;
            t[3 * k + 1] = ip0->arm_lo[k];
            t[3 * k + 2] = ip0->arm_hi[k];
         }
         svsim_desc_set_cone_sens(b, id, t, ip0->n_arm,
                                  ip0->arm_recheck || c->unique);
      }
      else if (c->kind == SVSIM_CONE_COMB && ip0->rep_comb && ip0->rep_ok
               && ip0->arm_off == 0) {
         // An always_comb block that reports unique or priority violations
         // runs again only on an event of a term of its implicit
         // sensitivity list (IEEE 1800-2017 9.2.2.2), where it would
         // report again.  The table has one entry per term; a block that
         // waits on nothing runs once, at time zero
         assert(c->members.count == 1);
         uint32_t *t LOCAL = xmalloc_array(MAX(3 * ip0->n_rep, 1u),
                                           sizeof(uint32_t));
         for (uint32_t k = 0; k < ip0->n_rep; k++) {
            t[3 * k] = m->nets[ip0->rep_sig[k]].desc;
            t[3 * k + 1] = ip0->rep_lo[k];
            t[3 * k + 2] = ip0->rep_hi[k];
         }
         svsim_desc_set_cone_sens(b, id, t, ip0->n_rep, true);
      }

      if (c->kind == SVSIM_CONE_FF)
         m->shadow_words += ff_shadow_words(m, c);
   }
   ACLEAR(reads);
   ACLEAR(writes);
   hash_free(stmt_idx);

   if (svsim_census_level() > 0) {
      // Cone sizes and kernel processes for the run-time census
      uint32_t *nodes LOCAL = xmalloc_array(MAX(1u, m->n_live),
                                            sizeof(uint32_t));
      for (uint32_t i = 0; i < m->n_live; i++)
         nodes[i] = m->cones.items[m->order[i]].nodes;
      uint32_t nej = 0;
      for (uint32_t p = 0; p < isl->nprocs; p++)
         nej += (m->proc_ej[p] != SVSIM_EJ_NONE);
      svsim_census_add_body(istr(isl->mod_name), m->n_live, nodes,
                            m->plan->n_total_procs, nej);
   }

   if (m->dead_reports.count > 0)
      svsim_desc_set_dead_reports(b, m->dead_reports.items,
                                  m->dead_reports.count);

   if (m->ccones.count > 0) {
      svsim_desc_set_shadow_bytes(b, m->cc_shadow_bytes);
      for (uint32_t i = 0; i < m->cc_sampled.count; i++) {
         const uint32_t s = m->cc_sampled.items[i];
         svsim_desc_add_sampled(b, m->nets[s].desc, m->cc_shadow_a[s],
                                m->cc_shadow_b[s], svsim_model_sig(m, s)->nwords);
      }

      u32_list_t cc_reads = AINIT, cc_dis = AINIT;
      for (uint32_t i = 0; i < m->ccones.count; i++) {
         const scc_t *sc = &(m->ccones.items[i]);
         const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
         ATRIM(cc_reads, 0);
         ATRIM(cc_dis, 0);
         for (uint32_t r = 0; r < cc->nread_decls; r++)
            APUSH(cc_reads, m->nets[sc->read_sigs[r]].desc);
         for (uint32_t r = 0; r < cc->ndisable_decls; r++)
            APUSH(cc_dis, m->nets[sc->dis_sigs[r]].desc);
         const char *cname = vlog_has_ident(cc->stmt)
            ? istr(vlog_ident(cc->stmt)) : "";
         svsim_desc_add_ccone(b, cc->proc_id, edge_desc[sc->edge], sc->flags,
                              cc->nleaves, sc->hist_bytes, sc->hist_depth,
                              cc_reads.items, cc_reads.count, cc_dis.items,
                              cc_dis.count, sc->dis_bytes, cname);
      }
      ACLEAR(cc_reads);
      ACLEAR(cc_dis);

      if (m->ccone_helpers.count > 0) {
         u32_list_t hids = AINIT;
         for (uint32_t i = 0; i < m->ccone_helpers.count; i++)
            APUSH(hids, isl->ccone_helpers[m->ccone_helpers.items[i]].proc_id);
         svsim_desc_set_ccone_helpers(b, hids.items, hids.count);
         ACLEAR(hids);
      }
   }

   if (isl->nreplays > 0 || isl->nff_staged > 0) {
      u32_list_t rw = AINIT;

      // Stage replays: [count, (out_net, nin|(ndepths<<8), in_net[nin], rank[nin])*]
      const uint32_t nrep_pos = rw.count;
      APUSH(rw, 0);
      uint32_t nrep_emit = 0;
      for (uint32_t i = 0; i < isl->nreplays; i++) {
         const island_replay_t *r = &(isl->replays[i]);
         const uint32_t out_d = m->nets[r->out_sig].desc;
         if (out_d == SVSIM_NONE)
            continue;
         bool ok = true;
         uint32_t in_d[6];
         for (uint8_t k = 0; k < r->nin; k++) {
            in_d[k] = m->nets[r->in_sig[k]].desc;
            if (in_d[k] == SVSIM_NONE) {
               ok = false;
               break;
            }
         }
         if (!ok)
            continue;
         APUSH(rw, out_d);
         APUSH(rw, (uint32_t)r->nin | ((uint32_t)r->ndepths << 8));
         for (uint8_t k = 0; k < r->nin; k++)
            APUSH(rw, in_d[k]);
         for (uint8_t k = 0; k < r->nin; k++)
            APUSH(rw, r->in_rank[k]);
         nrep_emit++;
      }
      rw.items[nrep_pos] = nrep_emit;

      // Staged FF reads: [count, (ff_cone, read_net, mode|(nin<<8)|(le_mask<<16), in_net[mode?nin:0])*]
      const uint32_t nff_pos = rw.count;
      APUSH(rw, 0);
      uint32_t nff_emit = 0;
      for (uint32_t i = 0; i < isl->nff_staged; i++) {
         const island_ff_staged_t *f = &(isl->ff_staged[i]);
         const uint32_t read_d = m->nets[f->read_sig].desc;
         if (read_d == SVSIM_NONE)
            continue;
         uint32_t ff_cone = SVSIM_NONE;
         for (uint32_t ci = 0; ci < m->n_live; ci++) {
            const scone_t *c = &(m->cones.items[m->order[ci]]);
            if (c->kind == SVSIM_CONE_FF && c->members.count == 1
                && c->members.items[0] == f->ff_proc) {
               ff_cone = ci;
               break;
            }
         }
         if (ff_cone == SVSIM_NONE)
            continue;
         uint32_t in_d[6] = { 0 };
         bool ok = true;
         if (f->mode == 1) {
            for (uint8_t k = 0; k < f->nin; k++) {
               in_d[k] = m->nets[f->in_sig[k]].desc;
               if (in_d[k] == SVSIM_NONE) {
                  ok = false;
                  break;
               }
            }
         }
         if (!ok)
            continue;
         APUSH(rw, ff_cone);
         APUSH(rw, read_d);
         APUSH(rw, (uint32_t)f->mode | ((uint32_t)f->nin << 8)
               | ((uint32_t)f->le_mask << 16));
         if (f->mode == 1) {
            for (uint8_t k = 0; k < f->nin; k++)
               APUSH(rw, in_d[k]);
         }
         nff_emit++;
      }
      rw.items[nff_pos] = nff_emit;

      if (nrep_emit > 0 || nff_emit > 0)
         svsim_desc_set_replays(b, rw.items, rw.count);
      ACLEAR(rw);
   }

   svsim_desc_set_shadow_words(b, m->shadow_words);

   void *blob = svsim_desc_finish(b, size);
   svsim_desc_builder_free(b);
   return blob;
}

////////////////////////////////////////////////////////////////////////////
// Statistics and dump

static void print_summary(const svsim_model_t *m, const svsim_desc_t *d)
{
   uint32_t kinds[SVSIM_CONE_LAST + 1] = {};
   uint32_t nrcones = 0;
   for (uint32_t i = 0; i < d->hdr->ncones; i++) {
      kinds[d->cones[i].kind]++;
      nrcones += (d->cones[i].report_proc_id != 0);
   }

   uint32_t npub = 0, nport = 0, nclock = 0, nmem = 0, nbit = 0;
   for (uint32_t i = 0; i < d->hdr->nnets; i++) {
      const uint32_t f = d->nets[i].flags;
      npub += !!(f & SVSIM_NET_PUB);
      nport += !!(f & SVSIM_NET_PORT);
      nclock += !!(f & SVSIM_NET_CLOCK);
      nmem += !!(f & SVSIM_NET_MEM);
      nbit += !!(f & SVSIM_NET_BITORDER);
   }

   uint32_t ncone_procs = 0;
   for (uint32_t p = 0; p < m->isl->nprocs; p++)
      ncone_procs += (m->proc_ej[p] == SVSIM_EJ_NONE);
   ncone_procs += d->hdr->nccones + d->hdr->nccone_helpers;

   printf("SVSIM-DESC: %s procs=%u/%u cones=%u (assign=%u comb=%u ff=%u",
          istr(m->qual), ncone_procs, m->plan->n_total_procs, d->hdr->ncones,
          kinds[SVSIM_CONE_ASSIGN] + kinds[SVSIM_CONE_CONNECT],
          kinds[SVSIM_CONE_COMB], kinds[SVSIM_CONE_FF] - nrcones);
   if (nrcones > 0 || d->hdr->ndead_reports > 0)
      printf(" report=%u dead_report=%u", nrcones, d->hdr->ndead_reports);
   if (d->hdr->nccones > 0 || d->hdr->nccone_helpers > 0)
      printf(" ccone=%u ccone_helper=%u", d->hdr->nccones,
             d->hdr->nccone_helpers);
   printf(" merged=%u) nets=%u (pub=%u port=%u clock=%u mem=%u bitorder=%u) "
          "edges=%u levels=%u regions=%u max_region=%u chunks=%u "
          "shadow=%u block=%u conn(alias=%u expr=%u",
          m->n_merged,
          d->hdr->nnets, npub, nport, nclock, nmem, nbit, d->hdr->nedges,
          m->n_levels, m->n_regions, m->max_region, d->hdr->nchunks,
          d->hdr->shadow_words, d->hdr->block_words, m->n_conn_alias,
          m->n_conn_expr);
   if (m->n_conn_link > 0)
      printf(" link=%u", m->n_conn_link);
   const uint64_t d0m = vlog_island_get_d0_mask(m->body);
   if (d0m != 0 || m->isl->nreplays > 0)
      printf(" d0=0x%llx rep=%u", (unsigned long long)d0m, m->isl->nreplays);
   printf(")");

   bool first = true;
   for (int r = 1; r < IPROC_EJ_MAX; r++) {
      uint32_t cnt = m->plan->proc_eject_counts[r];
      if (r == IPROC_EJ_SVA_KERNEL)
         cnt = cnt > d->hdr->nccones ? cnt - d->hdr->nccones : 0;
      else if (r == IPROC_EJ_SVA_HELPER)
         cnt = cnt > d->hdr->nccone_helpers ? cnt - d->hdr->nccone_helpers : 0;
      if (cnt > 0) {
         printf("%s%s=%u", first ? " ejected:" : " ",
                vlog_island_proc_eject_str(r), cnt);
         first = false;
      }
   }
   for (int r = SVSIM_EJ_ISLAND + 1; r <= SVSIM_EJ_LAST; r++) {
      if (m->ej_counts[r] > 0) {
         printf("%s%s=%u", first ? " ejected:" : " ", svsim_eject_str(r),
                m->ej_counts[r]);
         first = false;
      }
   }
   printf("\n");
}

static void print_flags(uint32_t flags, const char *const *names, int n)
{
   bool any = false;
   for (int i = 0; i < n; i++) {
      if (flags & (1u << i)) {
         printf("%s%s", any ? "," : " ", names[i]);
         any = true;
      }
   }
}

static void print_line_of(vlog_node_t s, bool comma)
{
   const loc_t *loc = vlog_loc(s);
   printf("%s%u", comma ? "," : "", loc->first_line);
}

static void dump_desc(const svsim_model_t *m, const svsim_desc_t *d)
{
   static const char *const net_flags[] = {
      "pub", "clock", "mem", "port", "in", "out", "2s", "signed", "glitch",
      "bitorder", "observer", "obs_port", "unmarked", "hidden", "zinit", "ffw",
   };
   static const char *const cone_flags[] = {
      "fast", "arm_wait", "self_read", "no_skip", "reset_run", "region",
      "copy", "report",
   };

   for (uint32_t i = 0; i < d->hdr->nnets; i++) {
      const svsim_net_desc_t *n = &(d->nets[i]);
      printf("  net %u %s w=%u", i, svsim_desc_str(d, n->name), n->width);
      if (n->nelems > 1)
         printf(" x%u", n->nelems);
      if (n->flags & SVSIM_NET_MEM)
         printf(" mem=%u", n->offset);
      else if (n->flags & SVSIM_NET_PORT)
         printf(" slot=%u", n->offset);
      else
         printf(" off=%u", n->offset);
      if (n->nchild > 0)
         printf(" child=%u", n->nchild);
      print_flags(n->flags, net_flags, ARRAY_LEN(net_flags));
      printf("\n");
   }

   for (uint32_t i = 0; i < d->hdr->nedges; i++) {
      const svsim_edge_desc_t *e = &(d->edges[i]);
      printf("  edge %u %s %s", i,
             e->edge == SVSIM_EDGE_POS ? "posedge"
             : e->edge == SVSIM_EDGE_NEG ? "negedge" : "anyedge",
             svsim_desc_str(d, d->nets[e->net].name));
      if (e->bit != 0 || d->nets[e->net].width > 1)
         printf("[%u]", e->bit);
      printf("%s\n", e->async ? " async" : "");
   }

   for (uint32_t i = 0; i < d->hdr->ncones; i++) {
      const svsim_cone_desc_t *c = &(d->cones[i]);
      const scone_t *sc = &(m->cones.items[m->order[i]]);
      printf("  cone %u %s chunk=%u.%u level=%u", i,
             svsim_cone_kind_str(c->kind), c->chunk, c->local, sc->level);
      print_flags(c->flags, cone_flags, ARRAY_LEN(cone_flags));
      if (c->edge != SVSIM_NONE)
         printf(" edge=%u", c->edge);
      if (c->async_edge != SVSIM_NONE)
         printf(" async=%u", c->async_edge);
      if (c->report_proc_id != 0)
         printf(" report_proc=%u", c->report_proc_id);
      printf(" r=");
      for (uint32_t j = 0; j < c->nreads; j++)
         printf("%s%u", j > 0 ? "," : "", d->list[c->reads + j]);
      printf(" w=");
      for (uint32_t j = 0; j < c->nwrites; j++)
         printf("%s%u", j > 0 ? "," : "", d->list[c->writes + j]);
      if (sc->restore.count > 0) {
         printf(" restore=");
         for (uint32_t j = 0; j < sc->restore.count; j++)
            printf("%s%u", j > 0 ? "," : "",
                   m->nets[sc->restore.items[j]].desc);
      }
      printf(" lines=");
      for (uint32_t j = 0; j < sc->members.count; j++)
         print_line_of(m->isl->procs[sc->members.items[j]].stmt, j > 0);
      printf("\n");
   }

   for (uint32_t p = 0; p < m->isl->nprocs; p++) {
      if (m->proc_ej[p] == SVSIM_EJ_NONE)
         continue;
      printf("  kernel %s line=", svsim_eject_str(m->proc_ej[p]));
      print_line_of(m->isl->procs[p].stmt, false);
      printf("\n");
   }

   for (uint32_t i = 0; i < m->plan->nejected_procs; i++) {
      const island_ejected_proc_t *ep = &(m->plan->ejected_procs[i]);
      printf("  kernel %s line=", vlog_island_proc_eject_str(ep->reason));
      print_line_of(ep->stmt, false);
      printf("\n");
   }
}

////////////////////////////////////////////////////////////////////////////
// Takeover: the cones replace the island lowering of the body

static ident_t svsim_chunk_sym(ident_t qual, uint32_t chunk)
{
   return ident_sprintf("%s.$svsim_chunk%u", istr(qual), chunk);
}

static ident_t svsim_ccone_eval_sym(ident_t qual, uint32_t idx)
{
   return ident_sprintf("%s.$svsim_ccone_eval%u", istr(qual), idx);
}

static ident_t svsim_ccone_hist_sym(ident_t qual, uint32_t idx)
{
   return ident_sprintf("%s.$svsim_ccone_hist%u", istr(qual), idx);
}

static ident_t svsim_ccone_dis_sym(ident_t qual, uint32_t idx)
{
   return ident_sprintf("%s.$svsim_ccone_dis%u", istr(qual), idx);
}

static void svsim_takeover(vlog_svsim_ctx_t *ctx, const svsim_desc_t *d)
{
   svsim_model_t *m = ctx->model;
   const vlog_island_t *isl = m->isl;

   m->nports = d->hdr->nports;
   m->sig_net = xmalloc_array(MAX(1u, m->nnets), sizeof(uint32_t));
   m->sig_slot = xmalloc_array(MAX(1u, m->nnets), sizeof(int32_t));
   m->sig_mem = xmalloc_array(MAX(1u, m->nnets), sizeof(int32_t));
   m->sig_word = xmalloc_array(MAX(1u, m->nnets), sizeof(uint32_t));
   for (uint32_t i = 0; i < m->nnets; i++) {
      const snet_t *net = &(m->nets[i]);
      m->sig_net[i] = net->sig != NULL ? net->desc : SVSIM_NONE;
      m->sig_slot[i] = -1;
      m->sig_mem[i] = -1;
      m->sig_word[i] = 0;
      if (m->sig_net[i] == SVSIM_NONE)
         continue;
      const svsim_net_desc_t *nd = &(d->nets[net->desc]);
      if (nd->flags & SVSIM_NET_MEM)
         m->sig_mem[i] = nd->offset;
      else if (nd->flags & SVSIM_NET_PORT)
         m->sig_slot[i] = nd->offset;
      else
         m->sig_word[i] = nd->offset;
   }

   ctx->owned_stmts = hset_new(64);
   ctx->report_stmts = hset_new(16);
   for (uint32_t i = 0; i < m->n_live; i++) {
      const scone_t *sc = &(m->cones.items[m->order[i]]);
      if (sc->report_proc_id != 0)
         continue;   // Keep kernel process for R-cones (woken on hit)
      for (uint32_t j = 0; j < sc->members.count; j++) {
         const island_proc_t *ip = &(isl->procs[sc->members.items[j]]);
         hset_insert(ctx->owned_stmts, ip->stmt);
         if (ip->elided_pull != NULL)
            hset_insert(ctx->owned_stmts, ip->elided_pull);
      }
   }
   for (uint32_t p = 0; p < isl->nprocs; p++) {
      if (m->proc_ej[p] == SVSIM_EJ_NONE && isl->procs[p].kind == IPROC_REPORT)
         hset_insert(ctx->report_stmts, isl->procs[p].stmt);
   }
   if (m->ccones.count > 0) {
      ctx->ccone_stmts = hset_new(MAX(16u, m->ccones.count * 2u));
      for (uint32_t i = 0; i < m->ccones.count; i++)
         hset_insert(ctx->ccone_stmts,
                     isl->ccones[m->ccones.items[i].cc_idx].stmt);
   }
   if (m->ccone_helpers.count > 0) {
      ctx->ccone_helper_stmts =
         hset_new(MAX(16u, m->ccone_helpers.count * 2u));
      for (uint32_t i = 0; i < m->ccone_helpers.count; i++)
         hset_insert(ctx->ccone_helper_stmts,
                     isl->ccone_helpers[m->ccone_helpers.items[i]].stmt);
   }

   ctx->takeover = true;
}

////////////////////////////////////////////////////////////////////////////
// Entry points

// A body that instantiates modules: with no cones of its own it still
// lists the nets that connect the ports of its children (observers), so
// the runtime connects the instances svsim runs below it without kernel
// signals in between (svsim_boundary_pub)
static bool body_has_insts(vlog_node_t body)
{
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      if (vlog_kind(vlog_stmt(body, i)) == V_INST_LIST)
         return true;
   }
   return false;
}

static svsim_model_t *svsim_model_build(vlog_node_t body, ident_t qual,
                                        bool is_mixed, mir_unit_t *inst_mu,
                                        bool assert_cover, hset_t *hide,
                                        svsim_fallback_t *why)
{
   vlog_island_plan_t *plan =
      vlog_island_analyze_ex(body, is_mixed, true, assert_cover);
   if (plan->nislands == 0 && plan->nccones == 0 && !body_has_insts(body)) {
      vlog_island_plan_free(plan);
      *why = SVSIM_FB_NO_CONES;
      return NULL;
   }

   assert(plan->nislands <= 1);

   svsim_model_t *m = xcalloc(sizeof(svsim_model_t));
   m->body = body;
   m->qual = qual;
   m->assert_cover = assert_cover;
   m->plan = plan;
   if (plan->nislands == 1)
      m->isl = plan->islands[0];
   else {
      m->empty_isl = xcalloc(sizeof(vlog_island_t));
      m->empty_isl->mod_name = vlog_ident(body);
      m->empty_isl->ccones = plan->ccones;
      m->empty_isl->nccones = plan->nccones;
      m->empty_isl->ccone_helpers = plan->ccone_helpers;
      m->empty_isl->nccone_helpers = plan->nccone_helpers;
      m->isl = m->empty_isl;
   }
   m->proc_ej = xcalloc_array(MAX(1u, m->isl->nprocs), sizeof(svsim_eject_t));
   m->sig_multi = xcalloc_array(MAX(1u, m->isl->nsigs), sizeof(bool));

   classify_procs(m, inst_mu);
   classify_ccones(m, inst_mu, hide);
   build_nets(m, mir_get_context(inst_mu));
   build_cones(m);

   m->ej_counts[SVSIM_EJ_ISLAND] = plan->nejected_procs;
   for (uint32_t p = 0; p < m->isl->nprocs; p++)
      m->ej_counts[m->proc_ej[p]]++;

   if (m->cones.count == 0 && m->ccones.count == 0 && m->obs.count == 0) {
      *why = SVSIM_FB_NO_CONES;
      return m;
   }

   build_graph(m);

   u32_list_t topo = AINIT;
   if (!topo_sort(m, &topo) && !accept_bit_cycles(m, &topo)) {
      ACLEAR(topo);
      *why = SVSIM_FB_COMB_CYCLE;
      return m;
   }

   if (svsim_merge_enabled())
      merge_chains(m, &topo);

   compute_levels(m, &topo);
   ACLEAR(topo);

   order_cones(m);
   finish_net_flags(m);
   decide_fast(m);
   decide_copies(m);
   decide_unmarked(m);
   decide_hidden(m, hide);
   decide_report(m);
   assign_chunks(m);

   *why = SVSIM_FB_NONE;
   return m;
}

static nvc_lock_t svsim_stats_lock = 0;

vlog_svsim_ctx_t *vlog_svsim_prepare(vlog_node_t body, ident_t qual,
                                     bool is_mixed, mir_unit_t *inst_mu,
                                     bool cover_counts, bool assert_cover,
                                     hset_t *hide)
{
   svsim_fallback_t why = vlog_svsim_design_fallback(cover_counts);
   if (why == SVSIM_FB_ENGINE_OFF)
      return NULL;   // Silent: the normal case

   if (why != SVSIM_FB_NONE && svsim_strict()
       && opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_FAST)
      fatal("NVC_SVSIM_STRICT: --sv-engine=fast falls back to RTL islands "
            "for the whole design (%s)", vlog_svsim_fallback_str(why));

   svsim_model_t *m = NULL;
   vlog_svsim_ctx_t *ctx = NULL;
   svsim_desc_t d = {};
   if (why == SVSIM_FB_NONE) {
      if (is_mixed)
         why = SVSIM_FB_MIXED;
      else if (vlog_flags(body) & VLOG_F_GEN_BODY)
         why = SVSIM_FB_GEN_BODY;
      else if (vlog_flags(body) & VLOG_F_INTERFACE)
         why = SVSIM_FB_INTERFACE;
      else if (svsim_excluded(qual))
         why = SVSIM_FB_EXCLUDED;
      else if (!vlog_svsim_body_selected(body))
         why = SVSIM_FB_AUTO;
      else
         m = svsim_model_build(body, qual, is_mixed, inst_mu,
                               assert_cover, hide, &why);
   }

   if (why == SVSIM_FB_NONE) {
      ctx = xcalloc(sizeof(vlog_svsim_ctx_t));
      ctx->model = m;
      ctx->desc = build_desc(m, &(ctx->desc_size));

      const char *err;
      if (!svsim_desc_parse(ctx->desc, ctx->desc_size, &d, &err))
         fatal_trace("svsim descriptor of %s: %s", istr(qual), err);

      svsim_takeover(ctx, &d);
   }

   if (svsim_stats_level() > 0) {
      SCOPED_LOCK(svsim_stats_lock);
      if (why == SVSIM_FB_NONE) {
         print_summary(m, &d);
         if (svsim_stats_level() > 1)
            dump_desc(m, &d);
         printf("SVSIM: %s svsim (%u cones)\n", istr(qual), m->n_live);
      }
      else {
         if (m != NULL && why == SVSIM_FB_COMB_CYCLE)
            printf("SVSIM-DESC: %s cycle_cones=%u false_edges=%u\n", istr(qual),
                   m->n_cycle_cones, m->n_false_edges);
         printf("SVSIM: %s islands (%s)\n", istr(qual),
                vlog_svsim_fallback_str(why));
      }
      fflush(stdout);
   }

   if (ctx != NULL && !ctx->takeover) {
      // The island lowering runs the whole body
      assert(ctx->owned_stmts == NULL);
      vlog_svsim_free(ctx);
      return NULL;
   }
   else if (ctx == NULL)
      svsim_model_free(m);

   return ctx;
}

void vlog_svsim_emit_init(vlog_svsim_ctx_t *ctx, mir_unit_t *inst_mu,
                          mir_value_t self)
{
   if (ctx == NULL || !ctx->takeover)
      return;

   svsim_model_t *m = ctx->model;
   const vlog_island_t *isl = m->isl;

   mir_type_t t_offset = mir_offset_type(inst_mu);
   mir_type_t t_ptr = mir_pointer_type(inst_mu, mir_int_type(inst_mu, 0, 255));
   mir_type_t t_word = mir_int_type(inst_mu, INT64_MIN, INT64_MAX);

   // The descriptor is constant data of this unit, shared by every
   // instance that runs it
   const size_t nwords = (ctx->desc_size + 7) / 8;
   uint64_t *words LOCAL = xcalloc_array(MAX(nwords, 1), sizeof(uint64_t));
   memcpy(words, ctx->desc, ctx->desc_size);
   mir_value_t *values LOCAL =
      xmalloc_array(MAX(nwords, 1), sizeof(mir_value_t));
   for (size_t i = 0; i < nwords; i++)
      values[i] = mir_const(inst_mu, t_word, (int64_t)words[i]);
   mir_type_t t_desc = mir_carray_type(inst_mu, nwords, t_word);
   mir_value_t desc = mir_build_address_of(
      inst_mu, mir_const_array(inst_mu, t_desc, values, nwords));

   mir_value_t m_args[] = {
      desc, mir_const(inst_mu, t_offset, ctx->desc_size),
   };
   mir_value_t mod = mir_build_fcall(inst_mu, ident_new("__svsim_module"),
                                     t_ptr, MIR_NULL_STAMP, m_args,
                                     ARRAY_LEN(m_args));

   mir_value_t i_args[] = { mod };
   mir_value_t inst = mir_build_fcall(inst_mu, ident_new("__svsim_inst_new"),
                                      t_ptr, MIR_NULL_STAMP, i_args,
                                      ARRAY_LEN(i_args));

   bool gen_nets = false;
   for (uint32_t i = 0; i < m->nnets; i++) {
      if (m->sig_net[i] == SVSIM_NONE)
         continue;
      const island_sig_t *s = m->nets[i].sig;
      if (s->gen_path != NULL) {
         // Its kernel signal is created by the init code of the generate
         // scope, which binds it by name (vlog_svsim_emit_gen_binds)
         gen_nets = true;
         continue;
      }
      else if (m->nets[i].hidden)
         continue;   // No kernel signal

      int hops = 0;
      mir_value_t var = mir_search_object(inst_mu, s->decl, &hops);
      assert(!mir_is_null(var) && (hops == 0 || m->is_gen_body));
      mir_value_t ptr = hops > 0
         ? mir_build_var_upref(inst_mu, hops, var.id) : var;

      mir_value_t b_args[] = {
         inst,
         mir_const(inst_mu, t_offset, m->sig_net[i]),
         mir_build_load(inst_mu, ptr),
         mir_const(inst_mu, t_offset, 0),
      };
      mir_value_t res = mir_build_fcall(inst_mu, ident_new("__svsim_bind"),
                                        t_offset, MIR_NULL_STAMP, b_args,
                                        ARRAY_LEN(b_args));
      mir_build_consume(inst_mu, res);
   }

   for (uint32_t i = 0; i < m->obs.count; i++) {
      const sobs_t *o = &(m->obs.items[i]);
      int hops = 0;
      mir_value_t var = mir_search_object(inst_mu, o->decl, &hops);
      if (mir_is_null(var) || hops != 0
          || !mir_points_to(inst_mu, var, MIR_TYPE_SIGNAL))
         continue;   // Treated as not shared: the runtime publishes
      mir_value_t b_args[] = {
         inst,
         mir_const(inst_mu, t_offset, o->desc),
         mir_build_load(inst_mu, var),
         mir_const(inst_mu, t_offset, 0),
      };
      mir_value_t res = mir_build_fcall(inst_mu, ident_new("__svsim_bind"),
                                        t_offset, MIR_NULL_STAMP, b_args,
                                        ARRAY_LEN(b_args));
      mir_build_consume(inst_mu, res);
   }

   if (gen_nets) {
      mir_value_t var = mir_add_var(inst_mu, t_ptr, MIR_NULL_STAMP,
                                    ident_new(SVSIM_INST_VAR), 0);
      mir_build_store(inst_mu, var, inst);
   }

   // The generate scope bodies skip the statements run as cones, and owned
   // report processes emit the __sv_engine_owned guard around their static
   // sensitivity registration (keeping their kernel process body intact).
   mir_context_t *mc = mir_get_context(inst_mu);
   for (uint32_t i = 0; i < m->n_live; i++) {
      const scone_t *sc = &(m->cones.items[m->order[i]]);
      if (sc->report_proc_id != 0) {
         assert(sc->members.count == 1);
         const island_proc_t *ip = &(isl->procs[sc->members.items[0]]);
         vlog_node_t reg = ip->from_gen ? ip->orig_stmt : ip->stmt;
         vlog_island_register_engine_proc(mc, m->qual, reg, sc->report_proc_id);
         continue;
      }
      for (uint32_t j = 0; j < sc->members.count; j++) {
         const island_proc_t *ip = &(isl->procs[sc->members.items[j]]);
         if (ip->from_gen)
            vlog_island_add_gen_fused(mc, m->qual, ip->orig_stmt);
      }
   }
   for (uint32_t i = 0; i < m->dead_report_procs.count; i++) {
      const island_proc_t *ip = &(isl->procs[m->dead_report_procs.items[i]]);
      vlog_node_t reg = ip->from_gen ? ip->orig_stmt : ip->stmt;
      vlog_island_register_engine_proc(mc, m->qual, reg,
                                       m->dead_reports.items[i]);
   }
   for (uint32_t i = 0; i < m->ccones.count; i++) {
      const scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
      vlog_node_t reg = cc->orig_stmt != NULL ? cc->orig_stmt : cc->stmt;
      vlog_island_register_engine_proc(mc, m->qual, reg, cc->proc_id);
   }
   for (uint32_t i = 0; i < m->ccone_helpers.count; i++) {
      const island_ccone_helper_t *h =
         &(isl->ccone_helpers[m->ccone_helpers.items[i]]);
      vlog_node_t reg = h->orig_stmt != NULL ? h->orig_stmt : h->stmt;
      vlog_island_register_engine_proc(mc, m->qual, reg, h->proc_id);
   }

   for (uint32_t c = 0; c < m->n_chunks; c++) {
      mir_value_t cl_args[] = { self };
      mir_value_t closure = mir_build_closure(inst_mu,
                                              svsim_chunk_sym(m->qual, c),
                                              t_offset, cl_args, 1);
      mir_value_t c_args[] = {
         inst, mir_const(inst_mu, t_offset, c), closure,
      };
      mir_value_t res = mir_build_fcall(inst_mu, ident_new("__svsim_chunk"),
                                        t_offset, MIR_NULL_STAMP, c_args,
                                        ARRAY_LEN(c_args));
      mir_build_consume(inst_mu, res);
   }

   for (uint32_t i = 0; i < m->ccones.count; i++) {
      const scc_t *sc = &(m->ccones.items[i]);
      const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);
      mir_value_t cl_args[] = { self };

      mir_value_t eval_cl = mir_build_closure(inst_mu,
                                              svsim_ccone_eval_sym(m->qual, i),
                                              t_offset, cl_args, 1);
      mir_value_t e_args[] = {
         inst, mir_const(inst_mu, t_offset, SVSIM_CHUNK_CCONE_EVAL_BASE + i),
         eval_cl,
      };
      mir_value_t eres = mir_build_fcall(inst_mu, ident_new("__svsim_chunk"),
                                         t_offset, MIR_NULL_STAMP, e_args,
                                         ARRAY_LEN(e_args));
      mir_build_consume(inst_mu, eres);

      if (sc->flags & SVSIM_CCF_HAS_HIST) {
         mir_value_t hist_cl = mir_build_closure(
            inst_mu, svsim_ccone_hist_sym(m->qual, i), t_offset, cl_args, 1);
         mir_value_t h_args[] = {
            inst, mir_const(inst_mu, t_offset, SVSIM_CHUNK_CCONE_HIST_BASE + i),
            hist_cl,
         };
         mir_value_t hres = mir_build_fcall(inst_mu, ident_new("__svsim_chunk"),
                                            t_offset, MIR_NULL_STAMP, h_args,
                                            ARRAY_LEN(h_args));
         mir_build_consume(inst_mu, hres);
      }

      if (sc->flags & SVSIM_CCF_HAS_DIS_FN) {
         mir_value_t dis_cl = mir_build_closure(
            inst_mu, svsim_ccone_dis_sym(m->qual, i), t_offset, cl_args, 1);
         mir_value_t d_args[] = {
            inst, mir_const(inst_mu, t_offset, SVSIM_CHUNK_CCONE_DIS_BASE + i),
            dis_cl,
         };
         mir_value_t dres = mir_build_fcall(inst_mu, ident_new("__svsim_chunk"),
                                            t_offset, MIR_NULL_STAMP, d_args,
                                            ARRAY_LEN(d_args));
         mir_build_consume(inst_mu, dres);
      }

      if (sc->has_dis_sig) {
         int hops = 0;
         mir_value_t var = mir_search_object(inst_mu, cc->disable_flag_decl,
                                             &hops);
         assert(!mir_is_null(var) && (hops == 0 || m->is_gen_body));
         mir_value_t ptr = hops > 0
            ? mir_build_var_upref(inst_mu, hops, var.id) : var;
         mir_value_t b_args[] = {
            inst,
            mir_const(inst_mu, t_offset, SVSIM_BIND_CCONE_DIS_BASE + i),
            mir_build_load(inst_mu, ptr),
            mir_const(inst_mu, t_offset, 0),
         };
         mir_value_t bres = mir_build_fcall(inst_mu, ident_new("__svsim_bind"),
                                            t_offset, MIR_NULL_STAMP, b_args,
                                            ARRAY_LEN(b_args));
         mir_build_consume(inst_mu, bres);
      }
   }

   for (uint32_t j = 0; j < m->cc_sampled_var.count; j++) {
      vlog_node_t sv = m->cc_sampled_var.items[j];
      if (sv == NULL)
         continue;
      int shops = 0;
      mir_value_t svar = mir_search_object(inst_mu, sv, &shops);
      if ((!m->is_gen_body && shops != 0)
          || !svsim_var_is_signal(inst_mu, svar, shops))
         continue;
      mir_value_t sptr = shops > 0
         ? mir_build_var_upref(inst_mu, shops, svar.id) : svar;
      mir_value_t b_args[] = {
         inst,
         mir_const(inst_mu, t_offset, SVSIM_BIND_CCONE_SAMP_BASE + j),
         mir_build_load(inst_mu, sptr),
         mir_const(inst_mu, t_offset, 0),
      };
      mir_value_t bres = mir_build_fcall(inst_mu, ident_new("__svsim_bind"),
                                         t_offset, MIR_NULL_STAMP, b_args,
                                         ARRAY_LEN(b_args));
      mir_build_consume(inst_mu, bres);
   }
}

static __thread vlog_svsim_ctx_t *tls_gen_ctx = NULL;
static __thread ident_t           tls_gen_qual = NULL;

static void svsim_emit_gen_ccones(mir_context_t *mc, mir_unit_t *mu,
                                  vlog_node_t body, ident_t qual)
{
   if (vlog_svsim_design_fallback(relaxed_load(&svsim_last_cover) != 0)
       != SVSIM_FB_NONE)
      return;
   if (svsim_excluded(qual))
      return;

   bool has_sva = false, parent_owns = false;
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) != V_ALWAYS)
         continue;
      if (vlog_island_engine_proc_id(mc, qual, s, NULL) != 0) {
         parent_owns = true;
         break;
      }
      if (!has_sva && vlog_subkind(s) == V_ALWAYS_PLAIN && vlog_stmts(s) == 1) {
         vlog_node_t t = vlog_stmt(s, 0);
         if (vlog_kind(t) == V_TIMING && vlog_stmts(t) >= 1) {
            const vlog_kind_t ak = vlog_kind(vlog_stmt(t, 0));
            if (ak == V_ASSERT || ak == V_ASSUME || ak == V_COVER)
               has_sva = true;
         }
      }
   }
   if (!has_sva || parent_owns)
      return;

   vlog_island_plan_t *plan = vlog_island_analyze_gen_ccones(body);
   if (plan == NULL || plan->nislands == 0 || plan->nccones == 0) {
      vlog_island_plan_free(plan);
      return;
   }

   svsim_model_t *m = xcalloc(sizeof(svsim_model_t));
   m->body = body;
   m->qual = qual;
   m->plan = plan;
   m->isl = plan->islands[0];
   m->is_gen_body = true;

   m->proc_cone = xmalloc_array(1u, sizeof(uint32_t));
   m->proc_ej = xcalloc_array(1u, sizeof(svsim_eject_t));
   m->sig_multi = xcalloc_array(MAX(1u, m->isl->nsigs), sizeof(bool));

   classify_ccones(m, mu, NULL);
   if (m->ccones.count == 0) {
      svsim_model_free(m);
      return;
   }

   build_nets(m, mc);
   build_cones(m);
   finish_net_flags(m);
   decide_unmarked(m);

   uint32_t n_pfused = 0;
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      const vlog_kind_t sk = vlog_kind(s);
      if ((sk == V_ASSIGN || sk == V_ALWAYS)
          && vlog_island_gen_stmt_fused(mc, qual, s))
         n_pfused++;
   }
   if (plan->n_total_procs >= n_pfused)
      plan->n_total_procs -= n_pfused;

   vlog_svsim_ctx_t *ctx = xcalloc(sizeof(vlog_svsim_ctx_t));
   ctx->model = m;
   ctx->desc = build_desc(m, &(ctx->desc_size));

   svsim_desc_t d = {};
   const char *err;
   if (!svsim_desc_parse(ctx->desc, ctx->desc_size, &d, &err))
      fatal_trace("svsim gen descriptor of %s: %s", istr(qual), err);

   svsim_takeover(ctx, &d);

   if (svsim_stats_level() > 0) {
      SCOPED_LOCK(svsim_stats_lock);
      print_summary(m, &d);
      if (svsim_stats_level() > 1)
         dump_desc(m, &d);
      printf("SVSIM: %s svsim-gen (%u ccones, %u helpers)\n", istr(qual),
             d.hdr->nccones, d.hdr->nccone_helpers);
      fflush(stdout);
   }

   vlog_svsim_emit_init(ctx, mu, mir_build_context_upref(mu, 0));

   assert(tls_gen_ctx == NULL);
   tls_gen_ctx = ctx;
   tls_gen_qual = qual;
}

// Init code of a generate scope (qual) inside a body run by svsim: binds
// the kernel signals of the scope's nets to the generate-local nets of the
// body's cones.  The runtime finds the net by the path of the signal below
// the instance (x_svsim_bind with SVSIM_NONE), as a shared generate body
// serves all iterations; signals of nets that are not cone nets are
// ignored.
void vlog_svsim_emit_gen_binds(mir_context_t *mc, mir_unit_t *mu,
                               vlog_node_t body, ident_t qual)
{
   if (opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_ISLANDS)
      return;

   int hops = 0;
   ident_t root = vlog_island_gen_root(mc, qual, &hops);
   if (root != NULL && hops > 0) {
      mir_shape_t *root_shape = mir_get_shape(mc, root);
      const int slot = root_shape != NULL
         ? mir_find_slot(root_shape, ident_new(SVSIM_INST_VAR)) : -1;
      if (slot >= 0) {
         mir_type_t t_offset = mir_offset_type(mu);
         mir_value_t inst = MIR_NULL_VALUE;

         const int ndecls = vlog_decls(body);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(body, i);
            const vlog_kind_t dk = vlog_kind(d);
            if (dk != V_VAR_DECL && dk != V_NET_DECL)
               continue;

            int dhops = 0;
            mir_value_t dvar = mir_search_object(mu, d, &dhops);
            if (mir_is_null(dvar) || dhops != 0
                || !mir_points_to(mu, dvar, MIR_TYPE_SIGNAL))
               continue;

            if (mir_is_null(inst))
               inst = mir_build_load(mu, mir_build_var_upref(mu, hops, slot));

            mir_value_t args[] = {
               inst,
               mir_const(mu, t_offset, SVSIM_NONE),
               mir_build_load(mu, dvar),
               mir_const(mu, t_offset, 0),
            };
            mir_value_t res = mir_build_fcall(mu, ident_new("__svsim_bind"),
                                              t_offset, MIR_NULL_STAMP, args,
                                              ARRAY_LEN(args));
            mir_build_consume(mu, res);
         }
      }
   }

   svsim_emit_gen_ccones(mc, mu, body, qual);
}

void vlog_svsim_emit_funcs(vlog_svsim_ctx_t *ctx, mir_context_t *mc,
                           vlog_node_t body, ident_t qual)
{
   bool free_gen = false;
   if (ctx == NULL && tls_gen_ctx != NULL && tls_gen_qual == qual) {
      ctx = tls_gen_ctx;
      tls_gen_ctx = NULL;
      tls_gen_qual = NULL;
      free_gen = true;
   }

   if (ctx == NULL || !ctx->takeover) {
      if (free_gen)
         vlog_svsim_free(ctx);
      return;
   }

   svsim_model_t *m = ctx->model;

   u32_list_t local = AINIT, first = AINIT, procs = AINIT;
   u32_list_t rfirst = AINIT, restore = AINIT;
   A(bool) fast = AINIT;
   bool *unmarked LOCAL = xcalloc_array(MAX(1u, m->nnets), sizeof(bool));
   for (uint32_t n = 0; n < m->nnets; n++)
      unmarked[n] = !!(m->nets[n].flags & SVSIM_NET_UNMARKED);
   for (uint32_t c = 0; c < m->n_chunks; c++) {
      ATRIM(local, 0);
      ATRIM(first, 0);
      ATRIM(procs, 0);
      ATRIM(rfirst, 0);
      ATRIM(restore, 0);
      ATRIM(fast, 0);
      for (uint32_t i = 0; i < m->n_live; i++) {
         const scone_t *sc = &(m->cones.items[m->order[i]]);
         if (sc->chunk != c)
            continue;
         APUSH(local, sc->local);
         APUSH(first, procs.count);
         for (uint32_t j = 0; j < sc->members.count; j++)
            APUSH(procs, sc->members.items[j]);
         APUSH(fast, !!(sc->flags & SVSIM_CF_FAST));
         APUSH(rfirst, restore.count);
         for (uint32_t j = 0; j < sc->restore.count; j++)
            APUSH(restore, sc->restore.items[j]);
      }
      APUSH(first, procs.count);
      APUSH(rfirst, restore.count);

      _Static_assert(sizeof(svsim_mem_slot_t) == 24, "svsim_mem_slot_t size");
      _Static_assert(sizeof(intptr_t) == 8, "intptr_t size");
      _Static_assert((offsetof(svsim_inst_ctx_t, mems) & 7) == 0,
                     "svsim_inst_ctx_t.mems alignment");

      const vlog_svsim_chunk_t chunk = {
         .isl        = m->isl,
         .sig_net    = m->sig_net,
         .sig_slot   = m->sig_slot,
         .sig_mem    = m->sig_mem,
         .sig_word   = m->sig_word,
         .sig_multi  = m->sig_multi,
         .sig_unmarked = unmarked,
         .plane_off  = offsetof(svsim_inst_ctx_t, plane_delta),
         .next_off   = offsetof(svsim_inst_ctx_t, next_delta),
         .ff_plane_off = offsetof(svsim_inst_ctx_t, ff_plane_delta),
         .mark_all_off = offsetof(svsim_inst_ctx_t, mark_all),
         .slot_off   = SVSIM_CTX_SLOT_OFF,
         .next_slot_off =
            SVSIM_CTX_SLOT_OFF + (uint32_t)MAX(m->nports, 1u) * 8u,
         .mems_off   = offsetof(svsim_inst_ctx_t, mems),
         .dirty_off  = offsetof(svsim_inst_ctx_t, dirty_rel),
         .run_base_off = offsetof(svsim_inst_ctx_t, run_base),
         .run_end_off  = offsetof(svsim_inst_ctx_t, run_end),
         .ncones     = local.count,
         .cone_local = local.items,
         .cone_first = first.items,
         .procs      = procs.items,
         .cone_fast  = fast.items,
         .restore_first = rfirst.items,
         .restore    = restore.items,
      };
      vlog_lower_svsim_chunk(mc, body, qual, svsim_chunk_sym(qual, c),
                             &chunk);
   }

   ACLEAR(local);
   ACLEAR(first);
   ACLEAR(procs);
   ACLEAR(rfirst);
   ACLEAR(restore);
   ACLEAR(fast);

   if (m->ccones.count > 0) {
      const vlog_island_t *isl = m->isl;
      uint32_t *live_a LOCAL = xcalloc_array(MAX(1u, m->nnets),
                                             sizeof(uint32_t));
      uint32_t *live_b LOCAL = xcalloc_array(MAX(1u, m->nnets),
                                             sizeof(uint32_t));
      for (uint32_t i = 0; i < m->ccones.count; i++) {
         const scc_t *sc = &(m->ccones.items[i]);
         const island_ccone_t *cc = &(isl->ccones[sc->cc_idx]);

         for (uint32_t r = 0; r < cc->ndisable_decls; r++) {
            const uint32_t s = sc->dis_sigs[r];
            live_a[s] = sc->dis_a_off[r];
            live_b[s] = sc->dis_b_off[r];
         }

         const vlog_ccone_eval_cfg_t cfg = {
            .isl          = isl,
            .ccone        = cc,
            .extra_sigs   = m->cc_extra_sigs.items,
            .nextra_sigs  = m->cc_extra_sigs.count,
            .live_a_off   = live_a,
            .live_b_off   = live_b,
            .shadow_a_off = m->cc_shadow_a,
            .shadow_b_off = m->cc_shadow_b,
            .hist_a_off   = sc->hist_a_off,
            .hist_b_off   = sc->hist_b_off,
         };

         mir_unit_t *emu = vlog_lower_island_ccone_eval_unit(
            mc, body, qual, svsim_ccone_eval_sym(qual, i), &cfg, false);
         mir_put_unit(mc, emu);

         if (sc->flags & SVSIM_CCF_HAS_HIST) {
            mir_unit_t *hmu = vlog_lower_island_ccone_hist_init_unit(
               mc, body, qual, svsim_ccone_hist_sym(qual, i), &cfg, false);
            mir_put_unit(mc, hmu);
         }

         if (sc->flags & SVSIM_CCF_HAS_DIS_FN) {
            mir_unit_t *dmu = vlog_lower_island_ccone_disable_unit(
               mc, body, qual, svsim_ccone_dis_sym(qual, i), &cfg, false);
            mir_put_unit(mc, dmu);
         }
      }
   }

   if (free_gen)
      vlog_svsim_free(ctx);
}

bool vlog_svsim_hidden(const vlog_svsim_ctx_t *ctx, vlog_node_t decl)
{
   if (ctx == NULL || !ctx->takeover)
      return false;

   const svsim_model_t *m = ctx->model;
   for (uint32_t n = 0; n < m->nnets; n++) {
      if (m->nets[n].hidden && m->nets[n].sig->decl == decl)
         return true;
   }

   return false;
}

void vlog_svsim_kernel_refs(const vlog_svsim_ctx_t *ctx,
                            void (*fn)(vlog_node_t, bool, void *), void *arg)
{
   // The declarations of the nets of the body svsim knows, and whether a
   // kernel process reads or writes them

   if (ctx == NULL || !ctx->takeover)
      return;

   const svsim_model_t *m = ctx->model;
   for (uint32_t n = 0; n < m->nnets; n++) {
      const island_sig_t *s = m->nets[n].sig;
      if (s != NULL && s->gen_path == NULL)
         (*fn)(s->decl, m->nets[n].kernel_ref || m->nets[n].kernel_force
               || m->nets[n].live_report_ref, arg);
   }

   for (uint32_t i = 0; i < m->obs.count; i++)
      (*fn)(m->obs.items[i].decl, m->obs.items[i].kernel_ref, arg);
}

void vlog_svsim_free(vlog_svsim_ctx_t *ctx)
{
   if (ctx == NULL)
      return;

   if (ctx->owned_stmts != NULL)
      hset_free(ctx->owned_stmts);
   if (ctx->report_stmts != NULL)
      hset_free(ctx->report_stmts);
   if (ctx->ccone_stmts != NULL)
      hset_free(ctx->ccone_stmts);
   if (ctx->ccone_helper_stmts != NULL)
      hset_free(ctx->ccone_helper_stmts);
   svsim_model_free(ctx->model);
   free(ctx->desc);
   free(ctx);
}
