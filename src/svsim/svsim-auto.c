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
#include "thread.h"
#include "tree.h"
#include "svsim/svsim-auto.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

////////////////////////////////////////////////////////////////////////////
// --sv-engine=auto
//
// svsim pays for its larger lowering and start-up cost where much of the
// design is clocked logic it can skip as a whole: many processes, many
// flip-flops for a medium number of processes, or many flip-flops spread
// over many clock groups (gated clocks are the sign of low activity).  It does not pay where many processes of the design stay
// in the kernel and write its nets (each crossing between the engines goes
// through a kernel signal; concurrent assertions, initial blocks and
// processes that only report do not count) or where the subtree is mostly
// ports.  The decision is made for each top-level Verilog subtree (an
// instance of the top-level module, or the first Verilog instance below
// VHDL), never for single modules, so that the engines meet only at a
// few ports.  The top-level module itself
// runs in svsim when any subtree below it does or when it qualifies by
// itself, and a small subtree runs in the engine of the top-level module
// (a small unit on its own, such as another top-level module or Verilog
// below VHDL, in svsim when any other unit is).  A module body shared by
// subtrees with different engines (the compiled code is shared) runs in
// the engine most of its instances got.
//
// The engines are chosen at the end of the elaboration, from the analyses
// the elaboration made of each module body, and kept in the elaborated
// design (svsim_auto_restore): a later run does not choose again.  The
// elaboration lowers the design before that, for the engine guessed from
// the size of the design as written (svsim_auto_speculate); with -e and -r
// in one command the run lowers the design again when the guess was
// wrong.
//
// The analysis is the island analysis svsim runs when it lowers a body
// (vlog_island_analyze_flat), used only for subtrees with enough
// statements to reach the thresholds.  Clock groups are counted as the
// svsim runtime merges them: one per clock net and edge (and per
// asynchronous reset net and edge) after following port connections to
// the net they are connected to.
//
// TODO: the start-up cost of svsim (lowering and compiling more, smaller
// functions) is not weighed against the expected run time, which is not
// known before the run; short runs of medium designs may be faster in the
// RTL islands.

typedef struct {
   vlog_node_t decl;
   vlog_node_t port;
   uint32_t    bit;
   bool        posedge;
} auto_edge_t;

typedef struct {
   bool           analysed;
   uint32_t       procs;      // All processes of the body
   uint32_t       rtl_eligible; // RTL processes the island analysis accepts
   uint32_t       eligible;   // RTL + absorbed SVA processes
   uint32_t       ff;         // Flip-flop processes among them
   uint32_t       kernel;     // Kernel processes that write nets
   uint32_t       quiet;      // Other kernel processes (no initial)
   uint32_t       sva;        // Concurrent assertions among them
   uint32_t       initial;    // Initial and final blocks
   uint64_t       port_bits;
   uint64_t       net_bits;
   uint64_t       nodes;      // Size of the eligible processes
   uint64_t       wide_bits;  // Bits of vectors of 256 bits or more
   A(auto_edge_t) edges;
   hash_t        *port_of;    // Net declaration to its port declaration
   uint32_t       stmts;      // Statements (the cheap estimate)
   uint32_t       svsim_insts;
   uint32_t       islands_insts;
   int8_t         cell;       // Leaf cell of a netlist (body_is_cell), -1
                              // not known yet
   int8_t         flat_cell;  // Strictly-flat medium cell (body_is_flat_cell),
                              // -1 not known yet
} auto_body_t;

typedef struct {
   tree_t       block;
   vlog_node_t  body;         // NULL for a VHDL block
   bool         gen;          // Generate scope
   auto_body_t *info;
   hash_t      *maps;         // Port declaration to the connected decl
   hset_t      *decls;        // Declarations of a generate scope body
} auto_level_t;

typedef struct {
   tree_t           root;
   bool             top_group;
   bool             analyse;
   uint32_t         insts;
   uint32_t         stmts;
   uint64_t         procs, rtl_eligible, eligible, ff, kernel, quiet, sva, initial, whole;
   uint64_t         net_bits, port_bits, nodes, wide_bits;
   ihash_t         *groups;
   uint32_t         ngroups;
   uint32_t         cells;      // Instances of leaf cells (body_is_cell)
   uint32_t         nl_insts;   // Instances other than of primitives
   uint64_t         cell_procs; // Processes in leaf cells (nested ones too)
   uint32_t         flat_cells; // Instances of flat cells (body_is_flat_cell)
   uint32_t         flat_insts; // All non-primitive instances (no collapsing)
   unsigned         in_cell;    // Depth inside a leaf cell being walked
   bool             child_svsim;
   A(vlog_node_t)   bodies;
   A(vlog_node_t)   small;      // Bodies of small subtrees below
} auto_unit_t;

typedef A(auto_level_t) level_list_t;

static tree_t        auto_top = NULL;
static hset_t       *auto_bodies = NULL;
static bool          auto_selected = false;
static text_buf_t   *auto_log = NULL;
static bool          auto_reported = false;
static hash_t       *auto_infos = NULL;
static bool          auto_any_unit = false;   // A unit runs in svsim
static A(vlog_node_t) auto_small = AINIT;     // Small units on their own

static double auto_env_num(const char *name, double def)
{
   const char *env = getenv(name);
   if (env == NULL || *env == '\0')
      return def;

   char *end = NULL;
   const double val = strtod(env, &end);
   if (end == env || *end != '\0' || val < 0)
      fatal("invalid value '%s' for %s", env, name);

   return val;
}

typedef struct {
   double min_procs;    // Eligible processes for svsim on size alone
   double mid_procs;    // Eligible processes for svsim with MANY_FF
   double many_ff;      // Flip-flops for svsim with MID_PROCS
   double min_ff;       // Flip-flops for svsim on clock groups
   double min_groups;   // Clock groups per flip-flop with MIN_FF
   double max_kernel;   // Percent of processes left in the kernel
   double max_cut;      // Percent of the net bits that are root ports
   double min_wide;     // Bits in vectors of >= 256 bits for svsim
   double wide_per_proc;   // ... and per eligible process
   double mid_wide;     // Bits in vectors of >= 256 bits with MID_WIDE_PROCS
   double mid_wide_procs;  // Eligible processes with MID_WIDE
   double nl_cells;     // Leaf cell instances of a netlist for svsim
   double nl_pct;       // ... and percent of all instances
   double nl_proc_pct;  // ... and percent of the processes in the cells
   double cell_stmts;   // Statements of a leaf cell
   double cell_bits;    // Bits declared in a leaf cell
   double med_cells;    // Flat cell instances of a medium netlist for svsim
   double med_pct;      // ... and percent of all non-primitive instances
   double med_cell_stmts; // Statements of a strictly-flat medium cell
   double med_cell_bits;  // Bits declared in a strictly-flat medium cell
} auto_limits_t;

static auto_limits_t auto_limits(void)
{
   auto_limits_t l = {
      .min_procs  = auto_env_num("NVC_SV_AUTO_MIN_PROCS", 8000),
      .mid_procs  = auto_env_num("NVC_SV_AUTO_MID_PROCS", 5000),
      .many_ff    = auto_env_num("NVC_SV_AUTO_MANY_FF", 2000),
      .min_ff     = auto_env_num("NVC_SV_AUTO_MIN_FF", 1000),
      .min_groups = auto_env_num("NVC_SV_AUTO_MIN_GROUPS", 0.04),
      .max_kernel = auto_env_num("NVC_SV_AUTO_MAX_KERNEL", 2.5),
      .max_cut    = auto_env_num("NVC_SV_AUTO_MAX_CUT", 10.0),
      .min_wide   = auto_env_num("NVC_SV_AUTO_MIN_WIDE", 32768),
      .wide_per_proc = auto_env_num("NVC_SV_AUTO_WIDE_PER_PROC", 16),
      .mid_wide   = auto_env_num("NVC_SV_AUTO_MID_WIDE", 16384),
      .mid_wide_procs = auto_env_num("NVC_SV_AUTO_MID_WIDE_PROCS", 2000),
      .nl_cells   = auto_env_num("NVC_SV_AUTO_NL_CELLS", 200),
      .nl_pct     = auto_env_num("NVC_SV_AUTO_NL_PCT", 80),
      .nl_proc_pct = auto_env_num("NVC_SV_AUTO_NL_PROC_PCT", 50),
      .cell_stmts = auto_env_num("NVC_SV_AUTO_CELL_STMTS", 24),
      .cell_bits  = auto_env_num("NVC_SV_AUTO_CELL_BITS", 256),
      .med_cells  = auto_env_num("NVC_SV_AUTO_MED_CELLS", 16),
      .med_pct    = auto_env_num("NVC_SV_AUTO_MED_PCT", 80),
      .med_cell_stmts = auto_env_num("NVC_SV_AUTO_MED_CELL_STMTS", 512),
      .med_cell_bits  = auto_env_num("NVC_SV_AUTO_MED_CELL_BITS", 8192),
   };
   return l;
}

static vlog_node_t block_body(tree_t b)
{
   if (tree_decls(b) == 0)
      return NULL;

   tree_t hier = tree_decl(b, 0);
   if (tree_kind(hier) != T_HIER || tree_subkind(hier) != T_VERILOG)
      return NULL;

   return tree_vlog(tree_ref(hier));
}

static ident_t block_path(tree_t b)
{
   tree_t hier = tree_decl(b, 0);
   return tree_ident(hier);
}

static bool block_is_shim(tree_t b)
{
   // Ports on the block: the Verilog side of a mixed-language boundary
   return tree_ports(b) > 0;
}

static auto_body_t *body_info(vlog_node_t body)
{
   auto_body_t *info = hash_get(auto_infos, body);
   if (info == NULL) {
      info = xcalloc(sizeof(auto_body_t));
      info->stmts = vlog_stmts(body);
      info->cell = -1;
      info->flat_cell = -1;
      hash_put(auto_infos, body, info);
   }
   return info;
}

static bool body_is_primitive(vlog_node_t body)
{
   return vlog_stmts(body) > 0
      && vlog_kind(vlog_stmt(body, 0)) == V_UDP_TABLE;
}

static bool cell_scan(tree_t b, const auto_limits_t *lim, uint32_t *stmts,
                      uint64_t *bits)
{
   // Statements and declared bits of a leaf cell and its generate scopes;
   // its only instances are of primitives
   vlog_node_t body = block_body(b);
   const int nvstmts = vlog_stmts(body);
   for (int i = 0; i < nvstmts; i++) {
      const vlog_kind_t k = vlog_kind(vlog_stmt(body, i));
      if (k != V_INST_LIST && k != V_IF_GENERATE && k != V_FOR_GENERATE
          && k != V_GEN_BLOCK)
         (*stmts)++;
   }

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      const vlog_kind_t k = vlog_kind(d);
      if ((k == V_NET_DECL || k == V_VAR_DECL) && vlog_has_type(d)) {
         if (vlog_sparse_is(d))
            return false;
         *bits += (uint64_t)vlog_size(vlog_type(d)) * MAX(vlog_size(d), 1);
      }
   }

   if (*stmts > lim->cell_stmts || *bits > lim->cell_bits)
      return false;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) != T_BLOCK)
         continue;
      vlog_node_t cb = block_body(s);
      if (cb == NULL || block_is_shim(s))
         return false;
      else if ((vlog_flags(cb) & VLOG_F_GEN_BODY) || !body_is_primitive(cb)) {
         // A cell made of another cell (a flip-flop around its core): the
         // two together are small
         if (!cell_scan(s, lim, stmts, bits))
            return false;
      }
   }

   return true;
}

// A leaf cell of a netlist: a small body with no instances but of
// primitives and of other such cells (D3 of the netlist plan: at most
// NVC_SV_AUTO_CELL_STMTS statements and NVC_SV_AUTO_CELL_BITS declared bits
// in all)
static bool body_is_cell(tree_t b, vlog_node_t body, auto_body_t *info,
                         const auto_limits_t *lim)
{
   if (info->cell < 0) {
      uint32_t stmts = 0;
      uint64_t bits = 0;
      info->cell = !(vlog_flags(body) & VLOG_F_INTERFACE)
         && cell_scan(b, lim, &stmts, &bits);
   }
   return info->cell > 0;
}

static bool flat_cell_scan(tree_t b, const auto_limits_t *lim, uint32_t *stmts,
                           uint64_t *bits)
{
   // Statements and declared bits of a strictly-flat medium cell and its
   // generate scopes; no non-primitive child module instances are allowed
   vlog_node_t body = block_body(b);
   const int nvstmts = vlog_stmts(body);
   for (int i = 0; i < nvstmts; i++) {
      const vlog_kind_t k = vlog_kind(vlog_stmt(body, i));
      if (k != V_INST_LIST && k != V_IF_GENERATE && k != V_FOR_GENERATE
          && k != V_GEN_BLOCK)
         (*stmts)++;
   }

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      const vlog_kind_t k = vlog_kind(d);
      if ((k == V_NET_DECL || k == V_VAR_DECL) && vlog_has_type(d)) {
         if (vlog_sparse_is(d))
            return false;
         *bits += (uint64_t)vlog_size(vlog_type(d)) * MAX(vlog_size(d), 1);
      }
   }

   if (*stmts > lim->med_cell_stmts || *bits > lim->med_cell_bits)
      return false;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) != T_BLOCK)
         continue;
      vlog_node_t cb = block_body(s);
      if (cb == NULL || block_is_shim(s))
         return false;
      else if (vlog_flags(cb) & VLOG_F_GEN_BODY) {
         if (!flat_cell_scan(s, lim, stmts, bits))
            return false;
      }
      else if (!body_is_primitive(cb))
         return false;
   }

   return true;
}

// A strictly-flat medium cell: a non-interface body with no non-primitive
// sub-instances (only UDP primitives and generate scopes) and at most
// NVC_SV_AUTO_MED_CELL_STMTS statements and NVC_SV_AUTO_MED_CELL_BITS
// declared bits
static bool body_is_flat_cell(tree_t b, vlog_node_t body, auto_body_t *info,
                              const auto_limits_t *lim)
{
   if (info->flat_cell < 0) {
      uint32_t stmts = 0;
      uint64_t bits = 0;
      info->flat_cell = !(vlog_flags(body) & VLOG_F_INTERFACE)
         && flat_cell_scan(b, lim, &stmts, &bits);
   }
   return info->flat_cell > 0;
}

typedef struct {
   hset_t *decls;
   bool    writes;
} write_scan_t;

static void write_scan_cb(vlog_node_t v, void *arg)
{
   write_scan_t *ws = arg;
   switch (vlog_kind(v)) {
   case V_NBASSIGN:
   case V_BASSIGN:
   case V_ASSIGN:
   case V_OP_ASSIGN:
   case V_FORCE:
   case V_PREFIX:
   case V_POSTFIX:
      break;
   default:
      return;
   }

   vlog_node_t t = vlog_target(v);
   while (vlog_kind(t) == V_BIT_SELECT || vlog_kind(t) == V_PART_SELECT
          || vlog_kind(t) == V_MEMBER_REF)
      t = vlog_value(t);

   if (vlog_kind(t) == V_CONCAT) {
      ws->writes = true;   // Rare: assume it writes a net
      return;
   }
   else if (vlog_kind(t) == V_HIER_REF) {
      ws->writes = true;
      return;
   }
   else if (vlog_kind(t) != V_REF || !vlog_has_ref(t))
      return;

   vlog_node_t d = vlog_ref(t);
   if (vlog_kind(d) == V_PORT_DECL || hset_contains(ws->decls, d))
      ws->writes = true;
}

static bool proc_writes_nets(vlog_node_t stmt, hset_t *decls)
{
   // Whether the process assigns a net or variable of the module, as
   // opposed to only reading them (reports, assertions)
   write_scan_t ws = { .decls = decls };
   vlog_visit(stmt, write_scan_cb, &ws);
   return ws.writes;
}

static void body_ports(vlog_node_t body, auto_body_t *info)
{
   info->analysed = true;
   info->port_of = hash_new(16);

   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t ref = vlog_port(body, i);
      if (!vlog_has_ref(ref))
         continue;

      vlog_node_t p = vlog_ref(ref);
      if (vlog_kind(p) == V_PORT_DECL && vlog_has_ref(p))
         hash_put(info->port_of, vlog_ref(p), p);
   }
}

static bool auto_cc_sig_ok(const vlog_island_t *isl, int32_t sig_idx,
                           vlog_node_t decl)
{
   if (isl != NULL && sig_idx >= 0 && sig_idx < (int32_t)isl->nsigs)
      return isl->sigs[sig_idx].nelems == 1;
   if (decl == NULL)
      return false;
   if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
      decl = vlog_ref(decl);
   const vlog_kind_t dk = vlog_kind(decl);
   if (dk != V_VAR_DECL && dk != V_NET_DECL)
      return false;
   if (!vlog_has_type(decl) || vlog_is_real(decl) || vlog_ranges(decl) != 0)
      return false;
   vlog_node_t t = vlog_type(decl);
   return t != NULL && !vlog_is_dynamic_type(t)
      && vlog_size(t) > 0 && vlog_size(decl) == 1;
}

static void body_count_svsim_ccones(const vlog_island_plan_t *plan,
                                    uint32_t *n_cc_out, uint32_t *n_hlp_out)
{
   *n_cc_out = 0;
   *n_hlp_out = 0;
   if (plan->nislands > 1)
      return;

   const vlog_island_t *isl = plan->nislands == 1 ? plan->islands[0] : NULL;
   const island_ccone_t *ccones = isl != NULL ? isl->ccones : plan->ccones;
   const uint32_t nccones = isl != NULL ? isl->nccones : plan->nccones;
   const island_ccone_helper_t *helpers =
      isl != NULL ? isl->ccone_helpers : plan->ccone_helpers;
   const uint32_t nhelpers =
      isl != NULL ? isl->nccone_helpers : plan->nccone_helpers;
   if (nccones == 0)
      return;

   bool *cc_ok LOCAL = xcalloc_array(nccones, sizeof(bool));
   uint32_t n_cc = 0;
   for (uint32_t i = 0; i < nccones; i++) {
      const island_ccone_t *cc = &(ccones[i]);
      vlog_node_t reg = cc->orig_stmt != NULL ? cc->orig_stmt : cc->stmt;
      bool ok = cc->proc_id != 0 && reg != NULL && vlog_has_ident(reg)
         && auto_cc_sig_ok(isl, cc->clk_sig, cc->clock_decl);
      for (uint32_t r = 0; ok && r < cc->nread_decls; r++)
         ok = auto_cc_sig_ok(isl, cc->read_sigs[r], cc->read_decls[r]);
      for (uint32_t r = 0; ok && r < cc->ndisable_decls; r++)
         ok = auto_cc_sig_ok(isl, cc->disable_sigs[r], cc->disable_decls[r]);
      for (uint32_t h = 0; ok && h < cc->nhists; h++)
         ok = cc->hists[h].width > 0;
      cc_ok[i] = ok;
      n_cc += ok;
   }

   uint32_t n_hlp = 0;
   if (n_cc > 0) {
      for (uint32_t i = 0; i < nhelpers; i++) {
         const island_ccone_helper_t *h = &(helpers[i]);
         if (!h->replaceable || h->proc_id == 0)
            continue;
         bool blocked = false;
         if (n_cc < nccones) {
            for (uint32_t j = 0; j < nccones && !blocked; j++) {
               if (cc_ok[j])
                  continue;
               const island_ccone_t *rc = &(ccones[j]);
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
            n_hlp++;
      }
   }

   *n_cc_out = n_cc;
   *n_hlp_out = n_hlp;
}

static void body_take_plan(vlog_node_t body, auto_body_t *info,
                           const vlog_island_plan_t *plan)
{
   info->procs = plan->n_total_procs;
   info->rtl_eligible = plan->n_fused_procs;
   info->eligible = plan->n_fused_procs;
   info->initial = plan->proc_eject_counts[IPROC_EJ_INITIAL]
      + plan->proc_eject_counts[IPROC_EJ_FINAL];
   info->sva = plan->proc_eject_counts[IPROC_EJ_SVA_HELPER]
      + plan->proc_eject_counts[IPROC_EJ_SVA_KERNEL];

   // Kernel processes cost boundary traffic when they write nets the
   // engine reads; concurrent assertions and processes that only report
   // read values the engine publishes anyway
   hset_t *decls = hset_new(64);
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++)
      hset_insert(decls, vlog_decl(body, i));
   for (uint32_t i = 0; i < plan->nejected_procs; i++) {
      const island_ejected_proc_t *ep = &(plan->ejected_procs[i]);
      switch (ep->reason) {
      case IPROC_EJ_INITIAL:
      case IPROC_EJ_FINAL:
         break;
      case IPROC_EJ_SVA_HELPER:
      case IPROC_EJ_SVA_KERNEL:
      case IPROC_EJ_REPORT:
         info->quiet++;
         break;
      default:
         if (proc_writes_nets(ep->stmt, decls))
            info->kernel++;
         else
            info->quiet++;
         break;
      }
   }
   hset_free(decls);

   // Count svsim-absorbed concurrent SVA C-cones and replaceable helpers as
   // eligible (moving them out of quiet/sva without shrinking procs, so
   // absorbing SVA raises takeover and never demotes wide datapaths).
   uint32_t n_cc = 0, n_hlp = 0;
   body_count_svsim_ccones(plan, &n_cc, &n_hlp);
   const uint32_t n_abs = n_cc + n_hlp;
   if (n_abs > 0) {
      info->eligible += n_abs;
      info->quiet = info->quiet > n_abs ? info->quiet - n_abs : 0;
      info->sva = info->sva > n_abs ? info->sva - n_abs : 0;
   }

   for (uint32_t i = 0; i < plan->nislands; i++) {
      const vlog_island_t *isl = plan->islands[i];
      info->ff += isl->n_ff;
      info->nodes += isl->total_nodes;

      for (uint32_t j = 0; j < isl->nsigs; j++) {
         const island_sig_t *s = &(isl->sigs[j]);
         const uint64_t bits = (uint64_t)s->width * MAX(s->nelems, 1);
         info->net_bits += bits;
         if (s->width >= 256 && s->nelems <= 1)
            info->wide_bits += s->width;
         if (s->port != NULL)
            info->port_bits += bits;
      }

      for (uint32_t j = 0; j < isl->ndomains; j++) {
         const island_domain_t *d = &(isl->domains[j]);
         if (d->clk_sig >= 0) {
            const island_sig_t *s = &(isl->sigs[d->clk_sig]);
            auto_edge_t e = { s->decl, s->port, d->clk_bit, d->clk_posedge };
            APUSH(info->edges, e);
         }
         if (d->rst_sig >= 0) {
            const island_sig_t *s = &(isl->sigs[d->rst_sig]);
            auto_edge_t e = { s->decl, s->port, d->rst_bit, d->rst_posedge };
            APUSH(info->edges, e);
         }
      }
   }
}

static void body_analyse(vlog_node_t body, auto_body_t *info)
{
   if (info->analysed)
      return;

   body_ports(body, info);

   if (vlog_flags(body) & VLOG_F_INTERFACE)
      return;   // Runs in islands whatever the engine

   // The module finder of a configuration depends on the body
   vlog_node_t saved = vlog_island_find_body();
   vlog_island_set_find_body(body);
   vlog_island_plan_t *plan = vlog_island_analyze_flat(body, false);
   vlog_island_set_find_body(saved);
   body_take_plan(body, info, plan);
   vlog_island_plan_free(plan);
}

static vlog_node_t level_conn(auto_level_t *l, vlog_node_t port)
{
   // The declaration of the parent the port of this instance is connected
   // to with a plain reference, or NULL
   if (l->maps == NULL) {
      l->maps = hash_new(16);
      const int ndecls = tree_decls(l->block);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(l->block, i);
         if (tree_kind(d) != T_VERILOG)
            continue;

         vlog_node_t map = tree_vlog(d);
         if (vlog_kind(map) != V_PORT_MAP || !vlog_has_ref(map)
             || !vlog_has_value(map))
            continue;

         vlog_node_t value = vlog_value(map);
         if (vlog_kind(value) == V_REF && vlog_has_ref(value))
            hash_put(l->maps, vlog_ref(map), vlog_ref(value));
      }
   }

   return hash_get(l->maps, port);
}

static bool level_declares(auto_level_t *l, vlog_node_t decl)
{
   if (l->decls == NULL) {
      l->decls = hset_new(16);
      const int ndecls = vlog_decls(l->body);
      for (int i = 0; i < ndecls; i++)
         hset_insert(l->decls, vlog_decl(l->body, i));
   }

   return hset_contains(l->decls, decl);
}

static uint64_t edge_key(level_list_t *stack, int level, auto_edge_t e)
{
   vlog_node_t net = e.decl, port = e.port;
   while (port != NULL) {
      vlog_node_t conn = level_conn(&(stack->items[level]), port);
      if (conn == NULL)
         break;

      // The scope that declares CONN: a generate scope that declares it
      // or else the enclosing module instance
      int owner = -1;
      for (int j = level - 1; j >= 0; j--) {
         auto_level_t *l = &(stack->items[j]);
         if (l->body == NULL)
            break;
         else if (!l->gen || level_declares(l, conn)) {
            owner = j;
            break;
         }
      }

      if (owner < 0)
         break;

      level = owner;
      if (vlog_kind(conn) == V_PORT_DECL) {
         port = conn;
         net = vlog_has_ref(conn) ? vlog_ref(conn) : conn;
      }
      else {
         net = conn;
         auto_body_t *info = stack->items[level].info;
         port = (info != NULL && info->port_of != NULL)
            ? hash_get(info->port_of, conn) : NULL;
      }
   }

   uint64_t key = (uintptr_t)stack->items[level].block;
   key *= UINT64_C(0x9e3779b97f4a7c15);
   key ^= (uintptr_t)net;
   key ^= ((uint64_t)e.bit * UINT64_C(0x517cc1b727220a95));
   key = (key << 1) | e.posedge;
   return key;
}

static void unit_add_body(auto_unit_t *u, level_list_t *stack,
                          vlog_node_t body, auto_body_t *info)
{
   APUSH(u->bodies, body);
   u->insts++;

   if (!u->analyse)
      return;

   body_analyse(body, info);

   if (vlog_flags(body) & VLOG_F_INTERFACE) {
      u->whole += info->stmts;
      return;
   }

   u->procs        += info->procs;
   u->rtl_eligible += info->rtl_eligible;
   u->eligible     += info->eligible;
   u->ff       += info->ff;
   u->kernel   += info->kernel;
   u->quiet    += info->quiet;
   u->sva      += info->sva;
   u->initial  += info->initial;
   u->net_bits += info->net_bits;
   u->nodes    += info->nodes;
   u->wide_bits += info->wide_bits;

   const int level = stack->count - 1;
   for (unsigned i = 0; i < info->edges.count; i++) {
      const uint64_t key = edge_key(stack, level, info->edges.items[i]);
      if (ihash_get(u->groups, key) == NULL) {
         ihash_put(u->groups, key, (void *)1);
         u->ngroups++;
      }
   }
}

static bool decide_unit(level_list_t *stack, tree_t root, bool top_group,
                        auto_unit_t *parent);

static uint32_t count_stmts(tree_t b, bool top_group, bool is_root)
{
   // Statements of the Verilog bodies the unit will analyse: an upper
   // bound of their processes when generate scopes are counted too
   vlog_node_t body = block_body(b);
   if (body == NULL)
      return 0;

   const vlog_flags_t flags = vlog_flags(body);
   if (top_group && !is_root
       && !(flags & (VLOG_F_GEN_BODY | VLOG_F_INTERFACE)))
      return 0;   // Another unit

   uint32_t n = vlog_stmts(body);

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         n += count_stmts(s, top_group, false);
   }

   return n;
}

static void find_roots(level_list_t *stack, tree_t b)
{
   // Verilog subtrees below a VHDL block
   if (block_body(b) != NULL) {
      decide_unit(stack, b, false, NULL);
      return;
   }

   auto_level_t l = { .block = b };
   APUSH(*stack, l);

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         find_roots(stack, s);
   }

   ATRIM(*stack, stack->count - 1);
}

static void walk_unit(auto_unit_t *u, level_list_t *stack, tree_t b,
                      bool is_root, const auto_limits_t *lim)
{
   vlog_node_t body = block_body(b);
   if (body == NULL) {
      find_roots(stack, b);
      return;
   }

   // Interface instances of the top-level module belong to it: they run
   // in islands whatever the engine
   const bool gen = !!(vlog_flags(body) & VLOG_F_GEN_BODY);
   if (u->top_group && !is_root && !gen
       && !(vlog_flags(body) & VLOG_F_INTERFACE)) {
      u->child_svsim |= decide_unit(stack, b, false, u);
      return;
   }

   auto_body_t *info = body_info(body);

   auto_level_t l = {
      .block = b,
      .body  = body,
      .gen   = gen,
      .info  = info,
   };
   APUSH(*stack, l);

   bool in_cell = false;
   if (!gen) {
      if (block_is_shim(b)) {
         // Mixed-language shims run in islands whatever the engine
         u->insts++;
         u->whole += info->stmts;
      }
      else
         unit_add_body(u, stack, body, info);

      // A netlist is mostly instances of small leaf cells; an instance of
      // a primitive is part of the cell that contains it
      // (a cell made of another cell is one cell)
      if (!body_is_primitive(body)) {
         if (u->in_cell == 0) {
            u->nl_insts++;
            if (!is_root && body_is_cell(b, body, info, lim)) {
               u->cells++;
               in_cell = true;
            }
         }
         u->flat_insts++;
         if (!is_root && body_is_flat_cell(b, body, info, lim))
            u->flat_cells++;
      }
   }

   if (u->analyse && (in_cell || u->in_cell > 0))
      u->cell_procs += info->procs;

   if (in_cell)
      u->in_cell++;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         walk_unit(u, stack, s, false, lim);
   }

   if (in_cell)
      u->in_cell--;

   auto_level_t *top = &(stack->items[stack->count - 1]);
   if (top->maps != NULL)
      hash_free(top->maps);
   if (top->decls != NULL)
      hset_free(top->decls);
   ATRIM(*stack, stack->count - 1);

   if (is_root && u->analyse) {
      // Bits of the root's ports, as the island analysis of its body
      // sees them
      u->port_bits = info->port_bits;
   }
}

static bool decide_unit(level_list_t *stack, tree_t root, bool top_group,
                        auto_unit_t *parent)
{
   const auto_limits_t lim = auto_limits();

   auto_unit_t u = {
      .root      = root,
      .top_group = top_group,
      .groups    = ihash_new(64),
   };

   u.stmts = count_stmts(root, top_group, true);
   u.analyse = u.stmts >= MIN(MIN(lim.min_procs, lim.min_ff),
                              MIN(lim.mid_procs, lim.many_ff)) / 2;

   walk_unit(&u, stack, root, true, &lim);

   const uint64_t counted = u.procs - u.initial;
   const double kernel_pct =
      counted > 0 ? 100.0 * u.kernel / counted : 0.0;
   const double group_ratio = u.ff > 0 ? (double)u.ngroups / u.ff : 0.0;
   const double cut_pct =
      u.net_bits > 0 ? 100.0 * u.port_bits / u.net_bits : 100.0;

   LOCAL_TEXT_BUF reason = tb_new();
   // Wide datapaths (many bits in vectors of 256 bits or more for each
   // process, such as the state of a hash function): svsim evaluates the
   // cones a change reaches rather than whole islands, which pays even
   // with fewer processes and more kernel processes
   // ... or fewer wide bits in a larger design (a cipher core), where a
   // change still reaches few cones
   const bool wide = (u.wide_bits >= lim.min_wide
                      && u.wide_bits >= lim.wide_per_proc
                         * MAX(u.rtl_eligible, 1))
      || (u.wide_bits >= lim.mid_wide && u.eligible >= lim.mid_wide_procs);
   const double max_kernel = wide ? 2 * lim.max_kernel : lim.max_kernel;

   // Many flip-flops: svsim skips the state that does not change
   const bool many_ff = u.eligible >= lim.mid_procs && u.ff >= lim.many_ff;
   const bool groups = u.ff >= lim.min_ff && group_ratio >= lim.min_groups;

   // A netlist of many small leaf cells: svsim evaluates the cells a
   // change reaches as small cones instead of one kernel process each
   const bool netlist = u.cells >= lim.nl_cells
      && 100.0 * u.cells >= lim.nl_pct * u.nl_insts
      && 100.0 * u.cell_procs >= lim.nl_proc_pct * u.procs;

   // A netlist of strictly-flat medium cells (such as arithmetic or
   // memory blocks): fewer, larger cells than a gate-level netlist, still
   // subject to the kernel and cut gates below
   const bool medium_netlist = u.flat_cells >= lim.med_cells
      && u.flat_insts > 0
      && 100.0 * u.flat_cells >= lim.med_pct * u.flat_insts
      && u.whole == 0;

   bool svsim = false;
   if (netlist) {
      svsim = true;
      tb_printf(reason, "netlist: %u of %u instances are leaf cells, %"PRIu64
                " of %"PRIu64" processes", u.cells, u.nl_insts, u.cell_procs,
                u.procs);
   }
   else if (!u.analyse)
      tb_printf(reason, "small: %u statements", u.stmts);
   else if (u.eligible < lim.min_procs && !wide && !many_ff && !groups
            && !medium_netlist)
      tb_printf(reason, "below %.0f processes, %.0f flip-flops with %.0f "
                "processes and %.0f flip-flops with %.2f clock groups each",
                lim.min_procs, lim.many_ff, lim.mid_procs, lim.min_ff,
                lim.min_groups);
   else if (kernel_pct > max_kernel)
      tb_printf(reason, "%.2f%% of the processes stay in the kernel "
                "(limit %.2f%%)", kernel_pct, max_kernel);
   else if (cut_pct > lim.max_cut)
      tb_printf(reason, "the ports are %.2f%% of the net bits (limit "
                "%.2f%%)", cut_pct, lim.max_cut);
   else {
      svsim = true;
      if (u.eligible >= lim.min_procs)
         tb_cat(reason, "size");
      else if (wide)
         tb_cat(reason, "wide datapath");
      else if (many_ff)
         tb_cat(reason, "flip-flops");
      else if (groups)
         tb_cat(reason, "clock groups");
      else
         tb_printf(reason, "medium netlist: %u of %u flat cells",
                   u.flat_cells, u.flat_insts);
   }

   if (!svsim && u.child_svsim) {
      svsim = true;
      tb_rewind(reason);
      tb_cat(reason, "a subtree below runs in svsim");
   }

   // A small subtree of the top-level module runs in the engine of the
   // top-level module, and other small units (other top-level modules
   // such as bind targets, Verilog below VHDL) in svsim if any other unit
   // does: the engines then meet only where the large subtrees do, and a
   // design that runs in svsim does so as a whole as with
   // --sv-engine=fast
   const bool follows = !u.analyse && !svsim;
   if (follows) {
      tb_rewind(reason);
      tb_printf(reason, "small: %u statements, as the %s", u.stmts,
                parent != NULL ? "top-level module" : "rest of the design");
   }
   else if (svsim)
      auto_any_unit = true;

   tb_printf(auto_log, "SVSIM-AUTO: %s (%s) -> %s: %s; instances=%u "
             "procs=%"PRIu64" eligible=%"PRIu64" ff=%"PRIu64
             " groups=%u (%.3f per ff) kernel=%"PRIu64" (%.2f%%) quiet=%"PRIu64
             " (sva=%"PRIu64") whole_islands=%"PRIu64" cut=%"PRIu64"/%"PRIu64
             " bits nodes=%"PRIu64" wide=%"PRIu64"\n",
             istr(block_path(root)), istr(vlog_ident(block_body(root))),
             follows ? "follow" : svsim ? "svsim" : "islands", tb_get(reason),
             u.insts,
             u.procs, u.eligible, u.ff, u.ngroups, group_ratio, u.kernel,
             kernel_pct, u.quiet, u.sva, u.whole, u.port_bits, u.net_bits,
             u.nodes, u.wide_bits);

   if (follows) {
      for (unsigned i = 0; i < u.bodies.count; i++) {
         if (parent != NULL)
            APUSH(parent->small, u.bodies.items[i]);
         else
            APUSH(auto_small, u.bodies.items[i]);
      }
   }
   else {
      for (unsigned i = 0; i < u.bodies.count; i++) {
         auto_body_t *info = body_info(u.bodies.items[i]);
         if (svsim)
            info->svsim_insts++;
         else
            info->islands_insts++;
      }
   }

   for (unsigned i = 0; i < u.small.count; i++) {
      auto_body_t *info = body_info(u.small.items[i]);
      if (svsim)
         info->svsim_insts++;
      else
         info->islands_insts++;
   }

   ACLEAR(u.bodies);
   ACLEAR(u.small);
   ihash_free(u.groups);

   return svsim;
}

static void forget_choice(void)
{
   if (auto_bodies != NULL)
      hset_free(auto_bodies);
   if (auto_log != NULL)
      tb_free(auto_log);

   auto_top = NULL;
   auto_bodies = NULL;
   auto_log = NULL;
   auto_selected = false;
   auto_reported = false;
}

static void free_infos(void)
{
   if (auto_infos == NULL)
      return;

   hash_iter_t it = HASH_BEGIN;
   const void *key;
   void *value;
   while (hash_iter(auto_infos, &it, &key, &value)) {
      auto_body_t *info = value;
      if (info->port_of != NULL)
         hash_free(info->port_of);
      ACLEAR(info->edges);
      free(info);
   }
   hash_free(auto_infos);
   auto_infos = NULL;
}

void svsim_auto_note(vlog_node_t body, const vlog_island_plan_t *plan)
{
   if (auto_infos == NULL)
      auto_infos = hash_new(256);

   auto_body_t *info = body_info(body);
   if (info->analysed)
      return;

   body_ports(body, info);

   if (!(vlog_flags(body) & VLOG_F_INTERFACE))
      body_take_plan(body, info, plan);
}

bool svsim_auto_decide(tree_t top, vlog_find_mod_fn_t find_mod, void *ctx,
                       bool keep)
{
   assert(tree_kind(top) == T_ELAB);

   if (top == auto_top)
      return svsim_auto_any();

   forget_choice();

   auto_top = top;
   auto_bodies = hset_new(64);
   auto_log = tb_new();
   auto_any_unit = false;
   ACLEAR(auto_small);
   if (auto_infos == NULL)
      auto_infos = hash_new(256);

   vlog_island_set_find_mod(find_mod, ctx);

   level_list_t stack = AINIT;
   const int ntops = tree_stmts(top);
   for (int i = 0; i < ntops; i++) {
      tree_t b = tree_stmt(top, i);
      if (tree_kind(b) != T_BLOCK)
         continue;
      else if (block_body(b) == NULL || block_is_shim(b))
         find_roots(&stack, b);
      else
         decide_unit(&stack, b, true, NULL);
      assert(stack.count == 0);
   }
   ACLEAR(stack);

   vlog_island_set_find_mod(NULL, NULL);

   for (unsigned i = 0; i < auto_small.count; i++) {
      auto_body_t *info = body_info(auto_small.items[i]);
      if (auto_any_unit)
         info->svsim_insts++;
      else
         info->islands_insts++;
   }
   ACLEAR(auto_small);
   auto_any_unit = false;

   unsigned nsvsim = 0, nsplit = 0;
   hash_iter_t it = HASH_BEGIN;
   const void *key;
   void *value;
   while (hash_iter(auto_infos, &it, &key, &value)) {
      auto_body_t *info = value;
      if (info->svsim_insts > 0 && info->svsim_insts >= info->islands_insts) {
         hset_insert(auto_bodies, key);
         nsvsim++;

         // Kept in the elaborated design for a later run
         if (keep)
            vlog_set_flags((vlog_node_t)key, VLOG_F_SVSIM_AUTO);
      }
      if (info->svsim_insts > 0 && info->islands_insts > 0)
         nsplit++;
   }
   free_infos();

   if (nsplit > 0)
      tb_printf(auto_log, "SVSIM-AUTO: %u module bodies have instances in "
                "subtrees of both engines (each runs where most of its "
                "instances are)\n", nsplit);

   auto_selected = nsvsim > 0;
   return auto_selected;
}

static void restore_walk(tree_t b, unsigned *count)
{
   vlog_node_t body = block_body(b);
   if (body != NULL && (vlog_flags(body) & VLOG_F_SVSIM_AUTO)
       && !hset_contains(auto_bodies, body)) {
      hset_insert(auto_bodies, body);
      (*count)++;
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         restore_walk(s, count);
   }
}

void svsim_auto_restore(tree_t top)
{
   assert(tree_kind(top) == T_ELAB);

   if (top == auto_top)
      return;

   forget_choice();

   auto_top = top;
   auto_bodies = hset_new(64);
   auto_log = tb_new();

   unsigned count = 0;
   const int ntops = tree_stmts(top);
   for (int i = 0; i < ntops; i++) {
      tree_t b = tree_stmt(top, i);
      if (tree_kind(b) == T_BLOCK)
         restore_walk(b, &count);
   }

   tb_printf(auto_log, "SVSIM-AUTO: %u module bodies run in svsim, the "
             "others in the RTL islands (chosen when the design was "
             "elaborated)\n", count);

   auto_selected = count > 0;
}

void svsim_auto_reset(void)
{
   forget_choice();
   free_infos();
}

bool svsim_auto_selects(vlog_node_t body)
{
   return auto_bodies != NULL && hset_contains(auto_bodies, body);
}

bool svsim_auto_any(void)
{
   return auto_top != NULL && auto_selected;
}

void svsim_auto_report(void)
{
   if (auto_log == NULL || auto_reported)
      return;

   const char *env = getenv("NVC_SVSIM_STATS");
   if ((env != NULL && *env != '\0' && atoi(env) > 0)
       || opt_get_int(OPT_RT_STATS)) {
      fputs(tb_get(auto_log), stdout);
      fflush(stdout);
      auto_reported = true;
   }
}
