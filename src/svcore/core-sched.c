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
#include "sdf/sdf-util.h"
#include "svcore/core-ir.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool core_stats_enabled(void)
{
   const char *env = getenv("NVC_SV_CORE_STATS");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      return true;
   env = getenv("NVC_SV_CORE_DUMP");
   if (env != NULL && *env != '\0' && atoi(env) > 0)
      return true;
   return opt_get_int(OPT_ELAB_STATS) || opt_get_int(OPT_RT_STATS)
      || opt_get_int(OPT_VERBOSE);
}

static bool core_dump_enabled(void)
{
   const char *env = getenv("NVC_SV_CORE_DUMP");
   return env != NULL && *env != '\0' && atoi(env) > 0;
}

void svcore_sched_free(core_sched_t *s)
{
   if (s == NULL)
      return;

   free(s->net_slot);
   free(s->vert_slot);
   free(s->vert_part);
   free(s->net_in_scc);
   free(s->net_x_bit);
   free(s->vert_x_bit);
   free(s->mem_idx_of_net);
   free(s->mem_x_bit);
   free(s->memwr_next_off);
   free(s->step_succ);
   free(s->in_dirty_steps);
   ACLEAR(s->smask_pool);
   ACLEAR(s->xmask_pool);
   if (s->in_cons_ff != NULL) {
      for (uint32_t i = 0; i < s->n_in_cons; i++) {
         ACLEAR(s->in_cons_ff[i]);
         ACLEAR(s->in_cons_mw[i]);
      }
      free(s->in_cons_ff);
      free(s->in_cons_mw);
   }
   if (s->step_cons_ff != NULL) {
      for (uint32_t i = 0; i < s->n_step_cons; i++) {
         ACLEAR(s->step_cons_ff[i]);
         ACLEAR(s->step_cons_mw[i]);
      }
      free(s->step_cons_ff);
      free(s->step_cons_mw);
   }
   if (s->ff_cons_ff != NULL) {
      for (uint32_t i = 0; i < s->n_ff_cons; i++) {
         ACLEAR(s->ff_cons_ff[i]);
         ACLEAR(s->ff_cons_mw[i]);
      }
      free(s->ff_cons_ff);
      free(s->ff_cons_mw);
   }
   free(s->out_prod_kind);
   free(s->out_prod_idx);
   free(s->mat_prod_kind);
   free(s->mat_prod_idx);
   free(s->slot_chg_grp);
   for (unsigned i = 0; i < s->chg_groups.count; i++) {
      ACLEAR(s->chg_groups.items[i].cons_ff);
      ACLEAR(s->chg_groups.items[i].cons_mw);
   }
   ACLEAR(s->chg_groups);
   free(s->step_chg_off);
   free(s->step_chg_count);
   for (unsigned i = 0; i < s->ff_subs.count; i++) {
      ACLEAR(s->ff_subs.items[i].cons_ff);
      ACLEAR(s->ff_subs.items[i].cons_mw);
   }
   ACLEAR(s->ff_subs);

   ACLEAR(s->steps);

   for (unsigned i = 0; i < s->comb_parts.count; i++) {
      ACLEAR(s->comb_parts.items[i].verts);
      ACLEAR(s->comb_parts.items[i].out_nets);
      ACLEAR(s->comb_parts.items[i].scc_slots);
      ACLEAR(s->comb_parts.items[i].rd_slots);
      ACLEAR(s->comb_parts.items[i].guarded_slots);
      ACLEAR(s->comb_parts.items[i].smap_2s);
      ACLEAR(s->comb_parts.items[i].smap_4s);
   }
   ACLEAR(s->comb_parts);

   for (unsigned i = 0; i < s->latch_steps.count; i++) {
      ACLEAR(s->latch_steps.items[i].latch_ids);
      ACLEAR(s->latch_steps.items[i].rd_slots);
      ACLEAR(s->latch_steps.items[i].smap_2s);
      ACLEAR(s->latch_steps.items[i].smap_4s);
   }
   ACLEAR(s->latch_steps);

   for (unsigned i = 0; i < s->clk_domains.count; i++) {
      ACLEAR(s->clk_domains.items[i].ff_ids);
      ACLEAR(s->clk_domains.items[i].memwr_ids);
      ACLEAR(s->clk_domains.items[i].ff_bank_ids);
      ACLEAR(s->clk_domains.items[i].mw_bank_ids);
   }
   ACLEAR(s->clk_domains);

   for (unsigned i = 0; i < s->ff_banks.count; i++) {
      ACLEAR(s->ff_banks.items[i].ff_ids);
      ACLEAR(s->ff_banks.items[i].rd_slots);
      ACLEAR(s->ff_banks.items[i].smap_2s);
      ACLEAR(s->ff_banks.items[i].smap_4s);
   }
   ACLEAR(s->ff_banks);

   for (unsigned i = 0; i < s->mw_banks.count; i++) {
      ACLEAR(s->mw_banks.items[i].memwr_ids);
      ACLEAR(s->mw_banks.items[i].rd_slots);
      ACLEAR(s->mw_banks.items[i].smap_2s);
      ACLEAR(s->mw_banks.items[i].smap_4s);
   }
   ACLEAR(s->mw_banks);

   for (unsigned i = 0; i < s->arst_domains.count; i++) {
      ACLEAR(s->arst_domains.items[i].ff_ids);
      ACLEAR(s->arst_domains.items[i].bank_ids);
      ACLEAR(s->arst_domains.items[i].mw_bank_ids);
      ACLEAR(s->arst_domains.items[i].xedge_ff_bank_ids);
      ACLEAR(s->arst_domains.items[i].xedge_mw_bank_ids);
      ACLEAR(s->arst_domains.items[i].xedge_partial_ff_ids);
      ACLEAR(s->arst_domains.items[i].xedge_partial_bank_ids);
   }
   ACLEAR(s->arst_domains);

   for (unsigned i = 0; i < s->arst_banks.count; i++) {
      ACLEAR(s->arst_banks.items[i].ff_ids);
      ACLEAR(s->arst_banks.items[i].smap_4s);
   }
   ACLEAR(s->arst_banks);

   for (unsigned i = 0; i < s->astars.count; i++) {
      ACLEAR(s->astars.items[i].sens_nets);
      ACLEAR(s->astars.items[i].mem_sens);
      ACLEAR(s->astars.items[i].cons_ff);
      ACLEAR(s->astars.items[i].cons_mw);
   }
   ACLEAR(s->astars);
   for (unsigned i = 0; i < s->viols.count; i++)
      ACLEAR(s->viols.items[i].sens_slots);
   ACLEAR(s->viols);
   ACLEAR(s->svas);
   ACLEAR(s->sva_hists);
   free(s->net_is_astar_sens);

   free(s);
}

static inline bool net_is_state_boundary(const core_net_t *net)
{
   return net->is_mem
      || (net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH
                        | CORE_NET_ASTAR_UNFIRED | CORE_NET_SVA_HIST)) != 0;
}

static inline bool net_is_pure_comb(const core_net_t *net)
{
   return !net_is_state_boundary(net) && net->driver_v >= 0;
}

static uint32_t est_vert_irs(const core_region_t *r, const core_vert_t *v)
{
   const uint32_t nw = core_nwords(v->width);
   uint32_t est = 16u * nw;
   switch (v->op) {
   case CORE_OP_CONST:
      return 0;
   case CORE_OP_NET_RD:
      {
         const core_net_t *net = &(r->nets.items[v->a]);
         if (net_is_pure_comb(net))
            return 0;
         est = 6u * nw;
         break;
      }
   case CORE_OP_MEM_RD:
      return 30u + 12u * nw;
   case CORE_OP_NOT:
   case CORE_OP_COERCE_2S:
   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
   case CORE_OP_ZEXT:
   case CORE_OP_SEXT:
      est = 6u * nw;
      break;
   case CORE_OP_LNOT:
   case CORE_OP_NEG:
   case CORE_OP_ABS:
   case CORE_OP_RED_AND:
   case CORE_OP_RED_OR:
   case CORE_OP_RED_XOR:
   case CORE_OP_RED_NAND:
   case CORE_OP_RED_NOR:
   case CORE_OP_RED_XNOR:
      est = 16u * nw;
      break;
   case CORE_OP_AND:
   case CORE_OP_OR:
   case CORE_OP_XOR:
   case CORE_OP_XNOR:
      est = 14u * nw;
      break;
   case CORE_OP_ADD:
   case CORE_OP_SUB:
      est = 20u * nw;
      break;
   case CORE_OP_MUL:
      est = 24u * nw * nw;
      break;
   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
      est = 64u * nw;
      break;
   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
   case CORE_OP_ROL:
   case CORE_OP_ROR:
      est = nw == 1 ? 24u : 40u * nw * nw;
      break;
   case CORE_OP_GUARD:
      est = 8u;
      break;
   case CORE_OP_EQ:
   case CORE_OP_NEQ:
   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
   case CORE_OP_LAND:
   case CORE_OP_LOR:
      est = 18u * nw;
      break;
   case CORE_OP_MUX_IF:
      est = 10u * nw;
      break;
   case CORE_OP_TERNARY:
      est = 24u * nw;
      break;
   case CORE_OP_CASE_MATCH:
      {
         const uint32_t anw = v->a >= 0
            ? core_nwords(r->verts.items[v->a].width) : 1u;
         est = 16u * anw;
         break;
      }
   case CORE_OP_CASE_SEL:
      est = 12u * nw * ((v->nargs > 0 ? (v->nargs - 1u) / 2u : 0u) + 1u);
      break;
   case CORE_OP_CASE_ARM:
      if (v->subkind == CORE_ARM_PREDS)
         return 8u * (v->nargs + 1u);
      return v->subkind == CORE_ARM_PAT_ROM ? 48u : 40u;
   case CORE_OP_CONST_LUT:
      return (v->is_two_state ? 6u : 12u) * nw;
   case CORE_OP_EXTRACT:
      est = 8u * nw;
      break;
   case CORE_OP_DYN_EXTRACT:
      est = 32u * nw;
      break;
   case CORE_OP_CONCAT:
      est = 8u * nw + 6u * v->nargs;
      break;
   case CORE_OP_PART_INSERT:
      est = 14u * nw;
      break;
   case CORE_OP_DYN_INSERT:
      est = 36u * nw;
      break;
   case CORE_OP_LATCH:
   case CORE_OP_FF:
   case CORE_OP_MEM_WR:
   case CORE_OP_OPAQUE:
      return 0;
   case CORE_OP_COUNT:
      should_not_reach_here();
   }
   return v->is_two_state ? (est * 2u + 2u) / 3u : est;
}

typedef A(int32_t) i32_list_t;

// Collect direct vertex dependencies of vertex `vid` into `out` (appends).
static void collect_vert_deps(const core_region_t *r,
                              const int32_t *latch_of_net,
                              const uint8_t *latch_self_read,
                              int32_t vid, i32_list_t *out)
{
   const core_vert_t *v = &(r->verts.items[vid]);
   switch (v->op) {
   case CORE_OP_CONST:
   case CORE_OP_OPAQUE:
   case CORE_OP_FF:
   case CORE_OP_MEM_WR:
      break;
   case CORE_OP_COUNT:
      should_not_reach_here();

   case CORE_OP_NET_RD:
      {
         const int32_t nid = v->a;
         if (nid >= 0) {
            const core_net_t *net = &(r->nets.items[nid]);
            if (net->flags & CORE_NET_LATCH) {
               const int32_t lv = latch_of_net[nid];
               if (lv >= 0 && !latch_self_read[nid])
                  APUSH(*out, lv);
            }
            else if (net_is_pure_comb(net)) {
               APUSH(*out, net->driver_v);
            }
         }
      }
      break;

   case CORE_OP_MEM_RD:
      if (v->b >= 0)
         APUSH(*out, v->b);
      if (v->c >= 0)
         APUSH(*out, v->c);
      break;

   case CORE_OP_NOT:
   case CORE_OP_LNOT:
   case CORE_OP_NEG:
   case CORE_OP_ABS:
   case CORE_OP_COERCE_2S:
   case CORE_OP_TRI0:
   case CORE_OP_TRI1:
   case CORE_OP_RED_AND:
   case CORE_OP_RED_OR:
   case CORE_OP_RED_XOR:
   case CORE_OP_RED_NAND:
   case CORE_OP_RED_NOR:
   case CORE_OP_RED_XNOR:
   case CORE_OP_ZEXT:
   case CORE_OP_SEXT:
   case CORE_OP_EXTRACT:
   case CORE_OP_CONST_LUT:
      if (v->a >= 0)
         APUSH(*out, v->a);
      break;

   case CORE_OP_CASE_ARM:
      if (v->subkind == CORE_ARM_PREDS) {
         for (uint32_t k = 0; k < v->nargs; k++) {
            const int32_t arg = r->arg_pool.items[v->arg_off + k];
            if (arg >= 0)
               APUSH(*out, arg);
         }
      }
      else if (v->a >= 0) {
         APUSH(*out, v->a);
      }
      break;

   case CORE_OP_AND:
   case CORE_OP_OR:
   case CORE_OP_XOR:
   case CORE_OP_XNOR:
   case CORE_OP_ADD:
   case CORE_OP_SUB:
   case CORE_OP_MUL:
   case CORE_OP_DIV:
   case CORE_OP_MOD:
   case CORE_OP_VMOD:
   case CORE_OP_SHL:
   case CORE_OP_SHR:
   case CORE_OP_ASHR:
   case CORE_OP_ROL:
   case CORE_OP_ROR:
   case CORE_OP_EQ:
   case CORE_OP_NEQ:
   case CORE_OP_CEQ:
   case CORE_OP_CNEQ:
   case CORE_OP_LT:
   case CORE_OP_LE:
   case CORE_OP_GT:
   case CORE_OP_GE:
   case CORE_OP_LAND:
   case CORE_OP_LOR:
   case CORE_OP_CASE_MATCH:
   case CORE_OP_DYN_EXTRACT:
   case CORE_OP_PART_INSERT:
   case CORE_OP_LATCH:
   case CORE_OP_GUARD:
      if (v->a >= 0) APUSH(*out, v->a);
      if (v->b >= 0) APUSH(*out, v->b);
      break;

   case CORE_OP_MUX_IF:
   case CORE_OP_TERNARY:
      if (v->a >= 0) APUSH(*out, v->a);
      if (v->b >= 0) APUSH(*out, v->b);
      if (v->c >= 0) APUSH(*out, v->c);
      break;

   case CORE_OP_CONCAT:
   case CORE_OP_CASE_SEL:
   case CORE_OP_DYN_INSERT:
      for (uint32_t k = 0; k < v->nargs; k++) {
         const int32_t arg = r->arg_pool.items[v->arg_off + k];
         if (arg >= 0)
            APUSH(*out, arg);
      }
      break;
   }
}

// Follow pure combinational buffer/extract chains (assign a = b; / a = b[lo+:])
// to collapse identical clock and async-reset nets to their canonical source.
static void resolve_signal_bit(core_region_t *r, int32_t *net_id, uint32_t *bit)
{
   int32_t nid = core_net_find(r, *net_id);
   uint32_t b = *bit;
   for (unsigned depth = 0; depth < 64; depth++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if (!net_is_pure_comb(net))
         break;
      int32_t dv = net->driver_v;
      uint32_t cur_b = b;
      bool advanced = false;
      for (unsigned inner = 0; inner < 16 && dv >= 0; inner++) {
         const core_vert_t *v = &(r->verts.items[dv]);
         if (v->op == CORE_OP_NET_RD && v->a >= 0) {
            const int32_t src_nid = core_net_find(r, v->a);
            if (src_nid == nid || cur_b >= r->nets.items[src_nid].width)
               break;
            nid = src_nid;
            b = cur_b;
            advanced = true;
            break;
         }
         else if (v->op == CORE_OP_EXTRACT && v->a >= 0 && cur_b < v->width) {
            cur_b += v->bit_lo;
            dv = v->a;
         }
         else if (v->op == CORE_OP_ZEXT && v->a >= 0
                  && cur_b < r->verts.items[v->a].width) {
            dv = v->a;
         }
         else if (v->op == CORE_OP_CONCAT) {
            uint32_t pos = 0;
            int32_t hit = -1;
            uint32_t hit_b = 0;
            for (int k = (int)v->nargs - 1; k >= 0; k--) {
               const int32_t elem = r->arg_pool.items[v->arg_off + (uint32_t)k];
               const uint32_t ew = r->verts.items[elem].width;
               if (cur_b >= pos && cur_b < pos + ew) {
                  hit = elem;
                  hit_b = cur_b - pos;
                  break;
               }
               pos += ew;
            }
            if (hit < 0)
               break;
            dv = hit;
            cur_b = hit_b;
         }
         else if (v->op == CORE_OP_PART_INSERT) {
            if (cur_b >= v->bit_lo && cur_b < v->bit_lo + v->ins_width
                && v->b >= 0) {
               cur_b -= v->bit_lo;
               dv = v->b;
            }
            else if (v->a >= 0) {
               dv = v->a;
            }
            else
               break;
         }
         else
            break;
      }
      if (!advanced)
         break;
   }
   *net_id = nid;
   *bit = b;
}

static void canonicalize_region_nets(core_region_t *r)
{
   for (unsigned i = 0; i < r->nets.count; i++)
      r->nets.items[i].flags &= ~(CORE_NET_CLOCK | CORE_NET_ASYNC_RST);

   for (unsigned i = 0; i < r->inputs.count; i++)
      r->inputs.items[i] = core_net_find(r, r->inputs.items[i]);
   for (unsigned i = 0; i < r->outputs.count; i++)
      r->outputs.items[i] = core_net_find(r, r->outputs.items[i]);
   for (unsigned i = 0; i < r->memories.count; i++)
      r->memories.items[i] = core_net_find(r, r->memories.items[i]);

   for (unsigned i = 0; i < r->ffs.count; i++) {
      core_ff_t *ff = &(r->ffs.items[i]);
      ff->net_id = core_net_find(r, ff->net_id);
      resolve_signal_bit(r, &ff->clk_net, &ff->clk_bit);
      r->nets.items[ff->clk_net].flags |= CORE_NET_CLOCK;
      if (ff->rst_net >= 0) {
         resolve_signal_bit(r, &ff->rst_net, &ff->rst_bit);
         r->nets.items[ff->rst_net].flags |= CORE_NET_ASYNC_RST;
      }
      if (ff->xedge_rst_net >= 0) {
         resolve_signal_bit(r, &ff->xedge_rst_net, &ff->xedge_rst_bit);
         r->nets.items[ff->xedge_rst_net].flags |= CORE_NET_ASYNC_RST;
      }
   }
   for (unsigned i = 0; i < r->latches.count; i++) {
      core_latch_t *lt = &(r->latches.items[i]);
      lt->net_id = core_net_find(r, lt->net_id);
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      core_memwr_t *mw = &(r->memwrs.items[i]);
      mw->mem_id = core_net_find(r, mw->mem_id);
      resolve_signal_bit(r, &mw->clk_net, &mw->clk_bit);
      r->nets.items[mw->clk_net].flags |= CORE_NET_CLOCK;
      if (mw->rst_net >= 0) {
         resolve_signal_bit(r, &mw->rst_net, &mw->rst_bit);
         r->nets.items[mw->rst_net].flags |= CORE_NET_ASYNC_RST;
      }
      if (mw->xedge_rst_net >= 0) {
         resolve_signal_bit(r, &mw->xedge_rst_net, &mw->xedge_rst_bit);
         r->nets.items[mw->xedge_rst_net].flags |= CORE_NET_ASYNC_RST;
      }
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      core_viol_t *vl = &(r->viols.items[i]);
      if (vl->clk_net >= 0) {
         resolve_signal_bit(r, &vl->clk_net, &vl->clk_bit);
         r->nets.items[vl->clk_net].flags |= CORE_NET_CLOCK;
      }
      if (vl->rst_net >= 0) {
         resolve_signal_bit(r, &vl->rst_net, &vl->rst_bit);
         r->nets.items[vl->rst_net].flags |= CORE_NET_ASYNC_RST;
      }
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      core_sva_t *sv = &(r->svas.items[i]);
      if (sv->clk_net >= 0) {
         resolve_signal_bit(r, &sv->clk_net, &sv->clk_bit);
         r->nets.items[sv->clk_net].flags |= CORE_NET_CLOCK;
      }
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->out_nid >= 0)
         sh->out_nid = core_net_find(r, sh->out_nid);
   }
   for (unsigned i = 0; i < r->verts.count; i++) {
      core_vert_t *v = &(r->verts.items[i]);
      if ((v->op == CORE_OP_NET_RD || v->op == CORE_OP_MEM_RD) && v->a >= 0)
         v->a = core_net_find(r, v->a);
   }
}

// Break static bit-slice false cycles on vector combinational nets:
// If EXTRACT(src, lo, w) reads a pure combinational NET_RD whose driver is a
// CONCAT, PART_INSERT, EXTRACT, or NET_RD and [lo, lo+w) lies completely within
// one static slice, redirect EXTRACT directly to that slice.
static uint32_t bypass_slice_extracts(core_region_t *r)
{
   uint32_t count = 0;
   for (unsigned i = 0; i < r->verts.count; i++) {
      core_vert_t *v = &(r->verts.items[i]);
      if (v->op != CORE_OP_EXTRACT || v->a < 0)
         continue;

      int32_t src = v->a;
      uint32_t lo = v->bit_lo;
      const uint32_t w = v->width;
      bool changed = false;

      for (unsigned depth = 0; depth < 256; depth++) {
         const core_vert_t *sv = &(r->verts.items[src]);
         int32_t drv = src;
         if (sv->op == CORE_OP_NET_RD && sv->a >= 0) {
            const core_net_t *net = &(r->nets.items[sv->a]);
            if (!net_is_pure_comb(net))
               break;
            drv = net->driver_v;
            if (drv < 0 || drv == (int32_t)i)
               break;
         }

         const core_vert_t *dv = &(r->verts.items[drv]);
         if (dv->op == CORE_OP_CONCAT) {
            // CONCAT args are MSB-first; scan from LSB (nargs-1) to MSB (0)
            uint32_t pos = 0;
            int32_t hit = -1;
            uint32_t hit_lo = 0;
            for (int k = (int)dv->nargs - 1; k >= 0; k--) {
               const int32_t elem = r->arg_pool.items[dv->arg_off + (uint32_t)k];
               const uint32_t ew = r->verts.items[elem].width;
               if (lo >= pos && lo + w <= pos + ew) {
                  hit = elem;
                  hit_lo = lo - pos;
                  break;
               }
               pos += ew;
            }
            if (hit >= 0 && hit != (int32_t)i) {
               src = hit;
               lo = hit_lo;
               changed = true;
               continue;
            }
            break;
         }
         else if (dv->op == CORE_OP_PART_INSERT) {
            const uint32_t ins_lo = dv->bit_lo;
            const uint32_t ins_hi = ins_lo + dv->ins_width;
            if (lo >= ins_lo && lo + w <= ins_hi && dv->b >= 0 && dv->b != (int32_t)i) {
               src = dv->b;
               lo = lo - ins_lo;
               changed = true;
               continue;
            }
            else if ((lo + w <= ins_lo || lo >= ins_hi) && dv->a >= 0 && dv->a != (int32_t)i) {
               src = dv->a;
               changed = true;
               continue;
            }
            break;
         }
         else if (dv->op == CORE_OP_EXTRACT && lo + w <= dv->width
                  && dv->a >= 0 && dv->a != (int32_t)i) {
            src = dv->a;
            lo = dv->bit_lo + lo;
            changed = true;
            continue;
         }
         else if (dv->op == CORE_OP_NET_RD && drv != src && drv != (int32_t)i) {
            src = drv;
            changed = true;
            continue;
         }
         break;
      }

      if (changed) {
         v->a = src;
         v->bit_lo = lo;
         count++;
      }
   }
   return count;
}

// Resolve pure combinational non-SCC NET_RD aliases to the producing vertex.
static int32_t resolve_comb_vert(const core_region_t *r, const core_sched_t *s,
                                 int32_t vid)
{
   for (unsigned depth = 0; depth < 64 && vid >= 0; depth++) {
      const core_vert_t *v = &(r->verts.items[vid]);
      if (v->op != CORE_OP_NET_RD || v->a < 0)
         break;
      const int32_t nid = v->a;
      if (s->net_in_scc[nid])
         break;
      const core_net_t *net = &(r->nets.items[nid]);
      if (!net_is_pure_comb(net))
         break;
      vid = net->driver_v;
   }
   return vid;
}

// Check if a latch's own en_v/d_v comb cone reads its own latch net (e.g.
// partial-slice latch). If so, mark latch_self_read[nid] = 1 so Tarjan does
// not treat it as a combinational cycle.
static void detect_latch_self_reads(const core_region_t *r,
                                    const int32_t *latch_of_net,
                                    uint8_t *latch_self_read)
{
   if (r->latches.count == 0)
      return;

   const uint32_t nverts = r->verts.count;
   uint32_t *seen = xcalloc_array(MAX(1u, nverts), sizeof(uint32_t));
   uint32_t stamp = 0;
   i32_list_t stack = AINIT;
   i32_list_t deps = AINIT;

   for (unsigned li = 0; li < r->latches.count; li++) {
      const core_latch_t *lt = &(r->latches.items[li]);
      const int32_t target_nid = lt->net_id;
      stamp++;
      ACLEAR(stack);
      if (lt->en_v >= 0) APUSH(stack, lt->en_v);
      if (lt->d_v >= 0)  APUSH(stack, lt->d_v);

      while (stack.count > 0) {
         const int32_t u = APOP(stack);
         if (u < 0 || seen[u] == stamp)
            continue;
         seen[u] = stamp;

         const core_vert_t *uv = &(r->verts.items[u]);
         if (uv->op == CORE_OP_NET_RD && uv->a == target_nid) {
            latch_self_read[target_nid] = 1;
            break;
         }
         if (uv->op == CORE_OP_LATCH)
            continue;

         deps.count = 0;
         collect_vert_deps(r, latch_of_net, latch_self_read, u, &deps);
         for (unsigned k = 0; k < deps.count; k++) {
            const int32_t d = deps.items[k];
            if (d >= 0 && seen[d] != stamp)
               APUSH(stack, d);
         }
      }
   }

   ACLEAR(stack);
   ACLEAR(deps);
   free(seen);
}

static uint32_t alloc_x_bit(core_sched_t *s)
{
   const uint32_t id = s->n_x_bits++;
   return id < CORE_XMASK_MAX_BITS ? id : (CORE_XMASK_MAX_BITS - 1u);
}

static uint32_t sched_alloc_xmask(core_sched_t *s)
{
   if (s->xmask_words == 0)
      return UINT32_MAX;
   const uint32_t off = s->xmask_pool.count;
   for (uint32_t w = 0; w < s->xmask_words; w++)
      APUSH(s->xmask_pool, 0);
   return off;
}

static void add_vert_dep_xmask(const core_region_t *r, const core_sched_t *s,
                               int32_t vid, uint64_t *mask)
{
   const int32_t rv = resolve_comb_vert(r, s, vid);
   if (rv < 0)
      return;
   const core_vert_t *v = &(r->verts.items[rv]);
   if (v->op == CORE_OP_CONST || v->is_two_state)
      return;
   if (v->op == CORE_OP_NET_RD && v->a >= 0) {
      if (r->nets.items[v->a].is_two_state)
         return;
      const uint32_t xb = s->net_x_bit[v->a];
      if (xb != CORE_NO_SLOT)
         core_xmask_set(mask, xb, s->xmask_words);
      else
         core_xmask_set(mask, s->undriven_x_bit, s->xmask_words);
      return;
   }
   const uint32_t xb = s->vert_x_bit[rv];
   if (xb != CORE_NO_SLOT)
      core_xmask_set(mask, xb, s->xmask_words);
}

static inline uint16_t clamp_xbit16(uint32_t xb)
{
   return (uint16_t)(xb < CORE_XMASK_MAX_BITS ? xb : (CORE_XMASK_MAX_BITS - 1u));
}

static void add_net_rd_slot(const core_region_t *r, const core_sched_t *s,
                            int32_t nid, core_rd_slot_list_t *out)
{
   if (nid < 0)
      return;
   const core_net_t *net = &(r->nets.items[nid]);
   if (net->is_two_state || net->is_mem)
      return;
   const uint32_t sl = s->net_slot[nid];
   if (sl != CORE_NO_SLOT) {
      const uint32_t nw = core_nwords(net->width);
      const uint32_t xb = s->net_x_bit[nid] != CORE_NO_SLOT
         ? s->net_x_bit[nid] : s->undriven_x_bit;
      core_rd_slot_t sr = {
         .slot   = sl,
         .nwords = (uint16_t)nw,
         .x_bit  = clamp_xbit16(xb),
      };
      assert(nw <= UINT16_MAX);
      APUSH(*out, sr);
   }
}

static void add_vert_rd_slot(const core_region_t *r, const core_sched_t *s,
                             int32_t vid, int32_t cur_cp, bool is_scc,
                             core_rd_slot_list_t *out)
{
   const int32_t rv = resolve_comb_vert(r, s, vid);
   if (rv < 0)
      return;
   const core_vert_t *v = &(r->verts.items[rv]);
   if (v->op == CORE_OP_CONST || v->is_two_state)
      return;
   if (v->op == CORE_OP_NET_RD && v->a >= 0) {
      add_net_rd_slot(r, s, v->a, out);
      return;
   }
   if (v->op == CORE_OP_LATCH && v->aux_id >= 0) {
      add_net_rd_slot(r, s, r->latches.items[v->aux_id].net_id, out);
      return;
   }
   if (s->vert_part[rv] != cur_cp || is_scc) {
      const uint32_t sl = s->vert_slot[rv];
      if (sl != CORE_NO_SLOT) {
         const uint32_t nw = core_nwords(v->width);
         const uint32_t xb = s->vert_x_bit[rv] != CORE_NO_SLOT
            ? s->vert_x_bit[rv] : s->undriven_x_bit;
         core_rd_slot_t sr = {
            .slot   = sl,
            .nwords = (uint16_t)nw,
            .x_bit  = clamp_xbit16(xb),
         };
         assert(nw <= UINT16_MAX);
         APUSH(*out, sr);
      }
   }
}

typedef struct {
   int32_t     fi;
   uint8_t     has_rst;
   int32_t     rst_net;
   int32_t     xedge_rst_net;
   uint32_t    xedge_rst_bit;
   uint8_t     xedge_rst_edge;
   uint8_t     rst_in_d;
   const char *hier;
   size_t      mod_len;
} ff_sort_item_t;

// Unescape SDF-escaped hierarchy separators ('\.' / '\\') introduced on
// T_HIER unit names so sorting and module-affinity prefix grouping see the
// plain dotted path (matching pre-escaping scheduler behavior on flattened
// netlists).
static const char *sched_hier_str(ident_t id)
{
   if (id == NULL)
      return "";
   const char *s = istr(id);
   if (strchr(s, '\\') == NULL)
      return s;
   return istr(sdf_path_unescape(s, strlen(s)));
}

static size_t ff_mod_prefix_len(const char *hier)
{
   if (hier == NULL)
      return 0;
   const char *dot = strrchr(hier, '.');
   return dot != NULL ? (size_t)(dot - hier) : 0;
}

static int cmp_ff_sort_item(const void *a, const void *b)
{
   const ff_sort_item_t *fa = a, *fb = b;
   if (fa->has_rst != fb->has_rst)
      return fa->has_rst < fb->has_rst ? -1 : 1;
   if (fa->rst_net != fb->rst_net)
      return fa->rst_net < fb->rst_net ? -1 : 1;
   if (fa->xedge_rst_net != fb->xedge_rst_net)
      return fa->xedge_rst_net < fb->xedge_rst_net ? -1 : 1;
   if (fa->xedge_rst_bit != fb->xedge_rst_bit)
      return fa->xedge_rst_bit < fb->xedge_rst_bit ? -1 : 1;
   if (fa->xedge_rst_edge != fb->xedge_rst_edge)
      return fa->xedge_rst_edge < fb->xedge_rst_edge ? -1 : 1;
   if (fa->rst_in_d != fb->rst_in_d)
      return fa->rst_in_d < fb->rst_in_d ? -1 : 1;
   if (fa->hier != fb->hier) {
      const int c = strcmp(fa->hier ? fa->hier : "", fb->hier ? fb->hier : "");
      if (c != 0)
         return c;
   }
   return fa->fi < fb->fi ? -1 : (fa->fi > fb->fi ? 1 : 0);
}

typedef struct {
   int32_t  v;
   uint32_t edge_i;
} tarjan_frame_t;

typedef struct {
   uint32_t old_id;
   char    *name;
} aff_name_item_t;

static int cmp_aff_name(const void *a, const void *b)
{
   const aff_name_item_t *ia = a, *ib = b;
   return strcmp(ia->name, ib->name);
}

typedef A(char *) str_list_t;

// Extract up to 6 hierarchy components below `root_name` (dropping leaf signal)
// and map to a compact 1-based module affinity id.
static uint32_t subsys_prefix_id(shash_t *map, str_list_t *names,
                                 const char *root_name, size_t root_len,
                                 const char *hier)
{
   if (hier == NULL || *hier == '\0')
      return 0;

   const char *rel = hier;
   if (root_len > 0 && strncmp(hier, root_name, root_len) == 0
       && hier[root_len] == '.')
      rel = hier + root_len + 1;

   const char *last_dot = strrchr(rel, '.');
   if (last_dot == NULL)
      return 1;   // Top-level signal inside region

   const char *p = rel;
   int dots = 0;
   while (p < last_dot) {
      if (*p == '.') {
         if (++dots == 6)
            break;
      }
      p++;
   }

   const size_t len = (size_t)(p - rel);
   char buf[256];
   const size_t cp = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
   memcpy(buf, rel, cp);
   buf[cp] = '\0';

   void *ex = shash_get(map, buf);
   if (ex != NULL)
      return (uint32_t)(uintptr_t)ex;

   const uint32_t id = names->count;
   APUSH(*names, xstrdup(buf));
   shash_put(map, buf, (void *)(uintptr_t)id);
   return id;
}

static bool same_major_subsys(const char *a, const char *b)
{
   if (a == NULL || b == NULL)
      return a == b;
   // Compare up to 5th '.' component (e.g. wrap.cpu.aq_top.aq_core.aq_ifu_top)
   int dots = 0;
   while (*a != '\0' && *b != '\0') {
      if (*a != *b)
         return false;
      if (*a == '.') {
         if (++dots == 5)
            return true;
      }
      a++;
      b++;
   }
   return (*a == '\0' && *b == '\0');
}

typedef enum {
   SCC_KIND_SKIP       = 0,
   SCC_KIND_CLK        = 1,
   SCC_KIND_LATCH_CLK  = 2,
   SCC_KIND_LATCH_DATA = 3,
   SCC_KIND_NONTRIV    = 4,
   SCC_KIND_DATA       = 5,
} scc_kind_t;

typedef struct {
   uint32_t        step_idx;
   uint32_t        slot;
   uint32_t        nwords;
   uint32_t        succ_off;
   core_u32_list_t cons_ff;
   core_u32_list_t cons_mw;
   uint32_t        flags;
} slot_cons_item_t;

typedef struct {
   uint32_t rep_item;
   uint64_t hash;
   uint64_t sort_key;
} chg_sig_t;

static int cmp_u32_asc(const void *a, const void *b)
{
   const uint32_t ua = *(const uint32_t *)a;
   const uint32_t ub = *(const uint32_t *)b;
   return (ua > ub) - (ua < ub);
}

static void sort_dedup_u32_list(core_u32_list_t *lst)
{
   if (lst->count <= 1)
      return;
   qsort(lst->items, lst->count, sizeof(uint32_t), cmp_u32_asc);
   uint32_t wr = 1;
   for (uint32_t i = 1; i < lst->count; i++) {
      if (lst->items[i] != lst->items[wr - 1])
         lst->items[wr++] = lst->items[i];
   }
   lst->count = wr;
}

static uint32_t sched_alloc_smask(core_sched_t *s)
{
   if (s->step_mask_words == 0)
      return UINT32_MAX;
   const uint32_t off = s->smask_pool.count;
   for (uint32_t w = 0; w < s->step_mask_words; w++)
      APUSH(s->smask_pool, 0);
   return off;
}

static uint64_t hash_slot_cons(const slot_cons_item_t *it,
                               const uint64_t *succ_pool, uint32_t smw)
{
   uint64_t h = UINT64_C(14695981039346656037);
   h ^= it->flags;
   h *= UINT64_C(1099511628211);
   if (smw > 0 && it->succ_off != UINT32_MAX) {
      const uint64_t *sm = succ_pool + it->succ_off;
      for (uint32_t w = 0; w < smw; w++) {
         h ^= sm[w];
         h *= UINT64_C(1099511628211);
      }
   }
   for (unsigned i = 0; i < it->cons_ff.count; i++) {
      h ^= (uint64_t)it->cons_ff.items[i] + UINT64_C(0x9e3779b97f4a7c15);
      h *= UINT64_C(1099511628211);
   }
   h ^= UINT64_C(0x5555555555555555);
   for (unsigned i = 0; i < it->cons_mw.count; i++) {
      h ^= (uint64_t)it->cons_mw.items[i] + UINT64_C(0xbf58476d1ce4e5b9);
      h *= UINT64_C(1099511628211);
   }
   return h;
}

static bool slot_cons_equal(const slot_cons_item_t *a,
                            const slot_cons_item_t *b,
                            const uint64_t *succ_pool, uint32_t smw)
{
   if (a->flags != b->flags
       || a->cons_ff.count != b->cons_ff.count
       || a->cons_mw.count != b->cons_mw.count)
      return false;
   if (smw > 0 && a->succ_off != UINT32_MAX && b->succ_off != UINT32_MAX
       && memcmp(succ_pool + a->succ_off, succ_pool + b->succ_off,
                 (size_t)smw * sizeof(uint64_t)) != 0)
      return false;
   if (a->cons_ff.count > 0
       && memcmp(a->cons_ff.items, b->cons_ff.items,
                 a->cons_ff.count * sizeof(uint32_t)) != 0)
      return false;
   if (a->cons_mw.count > 0
       && memcmp(a->cons_mw.items, b->cons_mw.items,
                 a->cons_mw.count * sizeof(uint32_t)) != 0)
      return false;
   return true;
}

static uint64_t slot_cons_sort_key(const slot_cons_item_t *it,
                                   const uint64_t *succ_pool, uint32_t smw)
{
   uint32_t primary = 0x300000u;
   uint32_t fanout = it->cons_ff.count + it->cons_mw.count;
   if (smw > 0 && it->succ_off != UINT32_MAX) {
      const uint64_t *sm = succ_pool + it->succ_off;
      for (uint32_t w = 0; w < smw; w++) {
         if (sm[w] != 0) {
            if (primary == 0x300000u)
               primary = w * 64u + (uint32_t)__builtin_ctzll(sm[w]);
            fanout += (uint32_t)__builtin_popcountll(sm[w]);
         }
      }
   }
   if (it->flags & (CORE_CHG_FEEDS_DCLK | CORE_CHG_FEEDS_DARST)) {
      primary = 0x100000u | it->flags;
   }
   else if (primary == 0x300000u) {
      if (it->cons_ff.count > 0)
         primary = 0x1000u + it->cons_ff.items[0];
      else if (it->cons_mw.count > 0)
         primary = 0x10000u + it->cons_mw.items[0];
      else if (it->flags & CORE_CHG_FEEDS_OUT)
         primary = 0x200000u;
   }
   return ((uint64_t)primary << 32) | (uint64_t)fanout;
}

static int cmp_chg_sig(const void *a, const void *b)
{
   const chg_sig_t *sa = a, *sb = b;
   if (sa->sort_key != sb->sort_key)
      return sa->sort_key < sb->sort_key ? -1 : 1;
   if (sa->hash != sb->hash)
      return sa->hash < sb->hash ? -1 : 1;
   return (sa->rep_item > sb->rep_item) - (sa->rep_item < sb->rep_item);
}

bool svcore_schedule_region(core_region_t *r)
{
   assert(r != NULL);
   if (r->sched != NULL) {
      svcore_sched_free(r->sched);
      r->sched = NULL;
   }

   const uint64_t t0 = get_timestamp_us();

   core_sched_t *s = xcalloc(sizeof(core_sched_t));
   r->sched = s;

   canonicalize_region_nets(r);

   const uint32_t nnets = r->nets.count;
   const uint32_t nverts = r->verts.count;
   const uint32_t nmems = r->memories.count;
   const uint32_t nmemwrs = r->memwrs.count;

   s->net_slot = xmalloc_array(MAX(1u, nnets), sizeof(uint32_t));
   s->vert_slot = xmalloc_array(MAX(1u, nverts), sizeof(uint32_t));
   s->vert_part = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   s->net_in_scc = xcalloc_array(MAX(1u, nnets), sizeof(uint8_t));
   s->net_is_astar_sens = xcalloc_array(MAX(1u, nnets), sizeof(uint8_t));
   s->net_x_bit = xmalloc_array(MAX(1u, nnets), sizeof(uint32_t));
   s->vert_x_bit = xmalloc_array(MAX(1u, nverts), sizeof(uint32_t));
   s->mem_idx_of_net = xmalloc_array(MAX(1u, nnets), sizeof(uint32_t));
   s->mem_x_bit = xmalloc_array(MAX(1u, nmems), sizeof(uint32_t));
   s->memwr_next_off = xcalloc_array(MAX(1u, nmemwrs), sizeof(uint32_t));

   for (uint32_t i = 0; i < nnets; i++) {
      s->net_slot[i] = CORE_NO_SLOT;
      s->net_x_bit[i] = CORE_NO_SLOT;
      s->mem_idx_of_net[i] = CORE_NO_SLOT;
   }
   for (uint32_t i = 0; i < nverts; i++) {
      s->vert_slot[i] = CORE_NO_SLOT;
      s->vert_part[i] = -1;
      s->vert_x_bit[i] = CORE_NO_SLOT;
   }
   for (uint32_t i = 0; i < nmems; i++) {
      s->mem_idx_of_net[r->memories.items[i]] = i;
      s->mem_x_bit[i] = CORE_NO_SLOT;
   }

   // Verify no canonical net has unmerged slice_wrs
   for (uint32_t i = 0; i < nnets; i++) {
      const core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to < 0 && net->slice_wrs.count > 0 && net->driver_v < 0) {
         s->failed = true;
         s->fail_reason = "unmerged slice_wrs on comb net";
         s->sched_us = get_timestamp_us() - t0;
         return false;
      }
   }

   // Map latch net_id -> latch vert_id
   int32_t *latch_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   for (uint32_t i = 0; i < nnets; i++)
      latch_of_net[i] = -1;
   for (unsigned i = 0; i < r->latches.count; i++)
      latch_of_net[r->latches.items[i].net_id] = r->latches.items[i].vert_id;

   // Step 1: Break bit-slice false cycles on vector comb nets
   s->n_bypassed_extracts = bypass_slice_extracts(r);

   // Detect self-reading latches (rare partial-slice latch)
   uint8_t *latch_self_read LOCAL = xcalloc_array(MAX(1u, nnets), sizeof(uint8_t));
   detect_latch_self_reads(r, latch_of_net, latch_self_read);

   // Step 2: Reachability / liveness DFS from all region roots
   uint8_t *live LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
   A(int32_t) work = AINIT;

   for (uint32_t i = 0; i < nnets; i++) {
      const core_net_t *net = &(r->nets.items[i]);
      if (net->alias_to >= 0)
         continue;
      if ((net->flags & (CORE_NET_OUTPUT | CORE_NET_MATERIALISED
                         | CORE_NET_CLOCK | CORE_NET_ASYNC_RST
                         | CORE_NET_GUARD_ROOT)) != 0
          && net_is_pure_comb(net)) {
         APUSH(work, net->driver_v);
      }
   }
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      if (ff->d_v >= 0)       APUSH(work, ff->d_v);
      if (ff->en_v >= 0)      APUSH(work, ff->en_v);
      if (ff->rst_val_v >= 0) APUSH(work, ff->rst_val_v);
      if (ff->xedge_d_v >= 0) APUSH(work, ff->xedge_d_v);
   }
   for (unsigned i = 0; i < r->latches.count; i++)
      APUSH(work, r->latches.items[i].vert_id);
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      if (mw->en_v >= 0)   APUSH(work, mw->en_v);
      if (mw->addr_v >= 0) APUSH(work, mw->addr_v);
      if (mw->data_v >= 0) APUSH(work, mw->data_v);
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      const core_viol_t *vl = &(r->viols.items[i]);
      if (vl->cond_v >= 0)     APUSH(work, vl->cond_v);
      if (vl->rst_cond_v >= 0) APUSH(work, vl->rst_cond_v);
      if (vl->sel_v >= 0)      APUSH(work, vl->sel_v);
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      const core_sva_t *sv = &(r->svas.items[i]);
      if (sv->leaf_mask_v >= 0) APUSH(work, sv->leaf_mask_v);
      if (sv->dis_v >= 0)       APUSH(work, sv->dis_v);
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      const core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      if (sh->arg_v >= 0)  APUSH(work, sh->arg_v);
      if (sh->gate_v >= 0) APUSH(work, sh->gate_v);
   }

   i32_list_t deps = AINIT;
   uint8_t *as_live LOCAL = r->astars.count > 0
      ? xcalloc_array(r->astars.count, sizeof(uint8_t)) : NULL;
   do {
      while (work.count > 0) {
         const int32_t u = APOP(work);
         if (u < 0 || live[u])
            continue;
         live[u] = 1;
         s->n_live_verts++;

         if (r->verts.items[u].op == CORE_OP_OPAQUE) {
            s->failed = true;
            s->fail_reason = "live opaque vertex";
            ACLEAR(work);
            ACLEAR(deps);
            s->sched_us = get_timestamp_us() - t0;
            return false;
         }

         deps.count = 0;
         collect_vert_deps(r, latch_of_net, latch_self_read, u, &deps);
         for (unsigned k = 0; k < deps.count; k++) {
            const int32_t d = deps.items[k];
            if (d >= 0 && !live[d])
               APUSH(work, d);
         }
      }
      for (unsigned ai = 0; ai < r->astars.count; ai++) {
         if (as_live[ai])
            continue;
         const core_astar_t *as = &(r->astars.items[ai]);
         if (as->unfired_nid < 0)
            continue;
         const int32_t rdv = r->nets.items[as->unfired_nid].rd_vert;
         if (rdv >= 0 && live[rdv]) {
            as_live[ai] = 1;
            for (unsigned j = 0; j < as->sens_nets.count; j++) {
               const int32_t snid = core_net_find(r, as->sens_nets.items[j]);
               const core_net_t *sn = &(r->nets.items[snid]);
               if (!sn->is_mem)
                  s->net_is_astar_sens[snid] = 1;
               if (net_is_pure_comb(sn) && sn->driver_v >= 0 && !live[sn->driver_v])
                  APUSH(work, sn->driver_v);
            }
         }
      }
   } while (work.count > 0);
   ACLEAR(work);

   for (unsigned ai = 0; ai < r->astars.count; ai++) {
      if (!as_live[ai])
         continue;
      const core_astar_t *as = &(r->astars.items[ai]);
      core_sched_astar_t sa = {
         .unfired_nid  = as->unfired_nid,
         .unfired_slot = CORE_NO_SLOT,
      };
      for (unsigned j = 0; j < as->sens_nets.count; j++) {
         const int32_t snid = core_net_find(r, as->sens_nets.items[j]);
         if (r->nets.items[snid].is_mem) {
            const uint32_t mi = s->mem_idx_of_net[snid];
            bool mdup = false;
            for (unsigned k = 0; k < sa.mem_sens.count; k++) {
               if (sa.mem_sens.items[k] == mi) { mdup = true; break; }
            }
            if (!mdup && mi != CORE_NO_SLOT)
               APUSH(sa.mem_sens, mi);
            continue;
         }
         bool dup = false;
         for (unsigned k = 0; k < sa.sens_nets.count; k++) {
            if (sa.sens_nets.items[k] == snid) { dup = true; break; }
         }
         if (!dup)
            APUSH(sa.sens_nets, snid);
      }
      APUSH(s->astars, sa);
   }

   // Build flat CSR adjacency list over live vertices for iterative Tarjan
   uint32_t *adj_off LOCAL = xcalloc_array(nverts + 1u, sizeof(uint32_t));
   A(int32_t) adj_dst = AINIT;
   ARESERVE(adj_dst, s->n_live_verts * 2u + 16u);
   for (uint32_t u = 0; u < nverts; u++) {
      adj_off[u] = adj_dst.count;
      if (!live[u])
         continue;
      deps.count = 0;
      collect_vert_deps(r, latch_of_net, latch_self_read, (int32_t)u, &deps);
      for (unsigned k = 0; k < deps.count; k++) {
         const int32_t d = deps.items[k];
         if (d >= 0 && live[d])
            APUSH(adj_dst, d);
      }
   }
   adj_off[nverts] = adj_dst.count;
   ACLEAR(deps);

   // Step 3: Iterative Tarjan's SCC algorithm
   // Emits SCCs in valid execution order (dependencies BEFORE dependents).
   int32_t *disc LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   int32_t *low LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   uint8_t *on_stack LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
   for (uint32_t i = 0; i < nverts; i++)
      disc[i] = -1;

   A(int32_t) tstack = AINIT;
   A(tarjan_frame_t) callstack = AINIT;
   A(int32_t) scc_verts = AINIT;
   A(uint32_t) scc_off = AINIT;
   A(uint8_t) scc_nontrivial = AINIT;

   int32_t timer = 0;
   for (uint32_t root = 0; root < nverts; root++) {
      if (!live[root] || disc[root] >= 0)
         continue;

      disc[root] = low[root] = timer++;
      APUSH(tstack, (int32_t)root);
      on_stack[root] = 1;
      tarjan_frame_t f0 = { .v = (int32_t)root, .edge_i = adj_off[root] };
      APUSH(callstack, f0);

      while (callstack.count > 0) {
         tarjan_frame_t *fr = &(callstack.items[callstack.count - 1]);
         const int32_t v = fr->v;
         const uint32_t end = adj_off[v + 1];

         if (fr->edge_i < end) {
            const int32_t w = adj_dst.items[fr->edge_i++];
            if (disc[w] < 0) {
               disc[w] = low[w] = timer++;
               APUSH(tstack, w);
               on_stack[w] = 1;
               tarjan_frame_t fn = { .v = w, .edge_i = adj_off[w] };
               APUSH(callstack, fn);
            }
            else if (on_stack[w] && disc[w] < low[v]) {
               low[v] = disc[w];
            }
         }
         else {
            callstack.count--;
            if (callstack.count > 0) {
               const int32_t pv = callstack.items[callstack.count - 1].v;
               if (low[v] < low[pv])
                  low[pv] = low[v];
            }

            if (low[v] == disc[v]) {
               const uint32_t start = scc_verts.count;
               APUSH(scc_off, start);
               while (true) {
                  const int32_t w = APOP(tstack);
                  on_stack[w] = 0;
                  APUSH(scc_verts, w);
                  if (w == v)
                     break;
               }
               const uint32_t sz = scc_verts.count - start;
               bool nontriv = (sz > 1);
               if (!nontriv && sz == 1) {
                  // Check self-loop
                  for (uint32_t ei = adj_off[v]; ei < adj_off[v + 1]; ei++) {
                     if (adj_dst.items[ei] == v) {
                        nontriv = true;
                        break;
                     }
                  }
               }
               APUSH(scc_nontrivial, nontriv ? 1 : 0);

               if (nontriv) {
                  s->n_sccs++;
                  if (sz > s->max_scc_size)
                     s->max_scc_size = sz;
                  if (sz > CORE_SCC_MAX_SIZE) {
                     s->failed = true;
                     s->fail_reason = "large combinational SCC (>64 vertices)";
                     const char *denv = getenv("NVC_SV_CORE_DUMP");
                     if (denv != NULL && atoi(denv) >= 2) {
                        fprintf(stderr, "SVCORE-SCC size=%u:\n", sz);
                        unsigned shown = 0;
                        for (uint32_t k = start; k < scc_verts.count && shown < 24; k++) {
                           const core_vert_t *sv = &(r->verts.items[scc_verts.items[k]]);
                           const char *nn = (sv->op == CORE_OP_NET_RD && sv->a >= 0
                                             && r->nets.items[sv->a].hier_name != NULL)
                              ? istr(r->nets.items[sv->a].hier_name) : "";
                           fprintf(stderr, "  v=%d op=%s w=%u lo=%u a=%d %s\n",
                                   scc_verts.items[k], core_op_name(sv->op),
                                   sv->width, sv->bit_lo, sv->a, nn);
                           shown++;
                        }
                     }
                  }
                  else {
                     for (uint32_t k = start; k < scc_verts.count; k++) {
                        const core_vert_t *sv = &(r->verts.items[scc_verts.items[k]]);
                        if (sv->op == CORE_OP_NET_RD && sv->a >= 0)
                           s->net_in_scc[sv->a] = 1;
                     }
                  }
               }
            }
         }
      }
   }
   APUSH(scc_off, scc_verts.count);

   ACLEAR(tstack);
   ACLEAR(callstack);

   if (s->failed) {
      ACLEAR(adj_dst);
      ACLEAR(scc_verts);
      ACLEAR(scc_off);
      ACLEAR(scc_nontrivial);
      s->sched_us = get_timestamp_us() - t0;
      return false;
   }

   // Step 4: Clock-cone isolation + subsystem-affine Kahn topological partitioning
   const uint32_t nsccs = scc_nontrivial.count;
   if (nsccs > 0) {
      int32_t *scc_of_vert LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
      for (uint32_t i = 0; i < nverts; i++)
         scc_of_vert[i] = -1;
      for (uint32_t si = 0; si < nsccs; si++) {
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++)
            scc_of_vert[scc_verts.items[k]] = (int32_t)si;
      }

      // 4a. Identify clock-driven cone (forward from CORE_NET_CLOCK NET_RD
      //     and clock-gate latch enable sources feeding derived clocks)
      uint8_t *vert_clk LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
      uint8_t *scc_clk LOCAL = xcalloc_array(nsccs, sizeof(uint8_t));
      {
         // Mark any NET_RD in the enable cone of a latch feeding a derived clock
         uint8_t *clk_vis LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
         A(int32_t) cwork = AINIT;
         A(int32_t) en_work = AINIT;
         for (uint32_t nid = 0; nid < nnets; nid++) {
            const core_net_t *net = &(r->nets.items[nid]);
            if (net->alias_to < 0 && (net->flags & CORE_NET_CLOCK) != 0
                && net_is_pure_comb(net) && net->driver_v >= 0 && live[net->driver_v])
               APUSH(cwork, net->driver_v);
         }
         while (cwork.count > 0) {
            const int32_t u = APOP(cwork);
            if (u < 0 || clk_vis[u])
               continue;
            clk_vis[u] = 1;
            const core_vert_t *uv = &(r->verts.items[u]);
            if (uv->op == CORE_OP_LATCH) {
               if (uv->a >= 0 && live[uv->a])
                  APUSH(en_work, uv->a);
               continue;
            }
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               const int32_t d = adj_dst.items[ei];
               if (d >= 0 && !clk_vis[d])
                  APUSH(cwork, d);
            }
         }
         memset(clk_vis, 0, MAX(1u, nverts));
         while (en_work.count > 0) {
            const int32_t u = APOP(en_work);
            if (u < 0 || clk_vis[u])
               continue;
            clk_vis[u] = 1;
            const core_vert_t *uv = &(r->verts.items[u]);
            if (uv->op == CORE_OP_NET_RD && uv->a >= 0) {
               const core_net_t *net = &(r->nets.items[uv->a]);
               if (!net_is_pure_comb(net)) {
                  vert_clk[u] = 1;
                  continue;
               }
            }
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               const int32_t d = adj_dst.items[ei];
               if (d >= 0 && !clk_vis[d])
                  APUSH(en_work, d);
            }
         }
         ACLEAR(cwork);
         ACLEAR(en_work);
      }
      for (uint32_t si = 0; si < nsccs; si++) {
         bool is_clk = false;
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++) {
            const int32_t u = scc_verts.items[k];
            const core_vert_t *uv = &(r->verts.items[u]);
            if (vert_clk[u]
                || (uv->op == CORE_OP_NET_RD && uv->a >= 0
                    && (r->nets.items[uv->a].flags & CORE_NET_CLOCK) != 0)) {
               is_clk = true;
               break;
            }
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               if (vert_clk[adj_dst.items[ei]]) {
                  is_clk = true;
                  break;
               }
            }
            if (is_clk)
               break;
         }
         if (is_clk) {
            scc_clk[si] = 1;
            for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++)
               vert_clk[scc_verts.items[k]] = 1;
         }
      }

      // 4a2. Identify X-potential combinational cones (const_b!=0, MEM_RD, unreset FFs, undriven nets)
      uint8_t *net_xpot LOCAL = xcalloc_array(MAX(1u, nnets), sizeof(uint8_t));
      for (unsigned i = 0; i < r->ffs.count; i++) {
         const core_ff_t *ff = &(r->ffs.items[i]);
         const core_net_t *net = &(r->nets.items[ff->net_id]);
         if (!net->is_two_state && (ff->rst_net < 0 || ff->rst_in_d)
             && net->init_v < 0)
            net_xpot[ff->net_id] = 1;
      }
      for (uint32_t nid = 0; nid < nnets; nid++) {
         const core_net_t *net = &(r->nets.items[nid]);
         if (net->alias_to < 0 && !net->is_mem && !net_is_pure_comb(net)
             && !(net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH))
             && !net->is_two_state)
            net_xpot[nid] = 1;
      }
      uint8_t *vert_xpot LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
      uint8_t *scc_xpot LOCAL = xcalloc_array(nsccs, sizeof(uint8_t));
      for (uint32_t si = 0; si < nsccs; si++) {
         bool is_xp = false;
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++) {
            const int32_t u = scc_verts.items[k];
            const core_vert_t *uv = &(r->verts.items[u]);
            if (uv->is_two_state
                || uv->op == CORE_OP_CEQ || uv->op == CORE_OP_CNEQ
                || uv->op == CORE_OP_CASE_MATCH || uv->op == CORE_OP_CASE_ARM)
               continue;
            if (uv->op == CORE_OP_CONST) {
               for (uint32_t w = 0; w < uv->const_nwords; w++) {
                  if (r->const_b.items[uv->const_off + w] != 0) {
                     is_xp = true;
                     break;
                  }
               }
            }
            else if (uv->op == CORE_OP_CONST_LUT) {
               if (!uv->is_two_state)
                  is_xp = true;
            }
            else if (uv->op == CORE_OP_MEM_RD) {
               if (uv->a >= 0 && !r->nets.items[uv->a].is_two_state
                   && !(uv->flags & CORE_VERT_GUARDED_MEM_RD))
                  is_xp = true;
            }
            else if (uv->op == CORE_OP_NET_RD && uv->a >= 0) {
               if (!net_is_pure_comb(&(r->nets.items[uv->a]))) {
                  if (net_xpot[uv->a])
                     is_xp = true;
               }
               else {
                  for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
                     if (vert_xpot[adj_dst.items[ei]]) {
                        is_xp = true;
                        break;
                     }
                  }
               }
            }
            else if (uv->op == CORE_OP_MUX_IF && uv->a >= 0
                     && r->verts.items[uv->a].op == CORE_OP_NET_RD
                     && r->verts.items[uv->a].a >= 0
                     && (r->nets.items[r->verts.items[uv->a].a].flags
                         & CORE_NET_ASTAR_UNFIRED) != 0) {
               // Synthetic always-@* unfired guard: steady-state value is v->c;
               // ignore time-0 unfired X constant in v->b for xpot partitioning.
               if (uv->c >= 0 && vert_xpot[uv->c])
                  is_xp = true;
            }
            else {
               for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
                  if (vert_xpot[adj_dst.items[ei]]) {
                     is_xp = true;
                     break;
                  }
               }
            }
            if (is_xp)
               break;
         }
         if (is_xp) {
            scc_xpot[si] = 1;
            for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++)
               vert_xpot[scc_verts.items[k]] = 1;
         }
      }

      // 4b. Assign module affinity ids (depth-6 hierarchy prefix) to vertices
      const char *root_str = sched_hier_str(r->root_name);
      const size_t root_len = strlen(root_str);
      shash_t *subsys_map = shash_new(64);
      str_list_t aff_names = AINIT;
      APUSH(aff_names, xstrdup(""));    // 0 = unknown
      APUSH(aff_names, xstrdup("."));   // 1 = region root
      uint32_t *vert_aff LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint32_t));

      for (uint32_t nid = 0; nid < nnets; nid++) {
         const core_net_t *net = &(r->nets.items[nid]);
         if (net->alias_to >= 0)
            continue;
         const uint32_t aid = subsys_prefix_id(subsys_map, &aff_names,
                                               root_str, root_len,
                                               sched_hier_str(net->hier_name));
         if (aid == 0)
            continue;
         if (net->driver_v >= 0 && live[net->driver_v] && vert_aff[net->driver_v] == 0)
            vert_aff[net->driver_v] = aid;
         if (net->rd_vert >= 0 && live[net->rd_vert] && vert_aff[net->rd_vert] == 0)
            vert_aff[net->rd_vert] = aid;
      }
      for (uint32_t u = 0; u < nverts; u++) {
         if (!live[u] || vert_aff[u] != 0)
            continue;
         const core_vert_t *uv = &(r->verts.items[u]);
         if (uv->op == CORE_OP_NET_RD && uv->a >= 0)
            vert_aff[u] = subsys_prefix_id(subsys_map, &aff_names,
                                           root_str, root_len,
                                           sched_hier_str(r->nets.items[uv->a].hier_name));
      }
      for (unsigned i = 0; i < r->ffs.count; i++) {
         const core_ff_t *ff = &(r->ffs.items[i]);
         const uint32_t aid = subsys_prefix_id(
            subsys_map, &aff_names, root_str, root_len,
            sched_hier_str(r->nets.items[ff->net_id].hier_name));
         if (ff->d_v >= 0 && live[ff->d_v] && vert_aff[ff->d_v] == 0)
            vert_aff[ff->d_v] = aid;
         if (ff->en_v >= 0 && live[ff->en_v] && vert_aff[ff->en_v] == 0)
            vert_aff[ff->en_v] = aid;
         if (ff->rst_val_v >= 0 && live[ff->rst_val_v] && vert_aff[ff->rst_val_v] == 0)
            vert_aff[ff->rst_val_v] = aid;
         if (ff->xedge_d_v >= 0 && live[ff->xedge_d_v] && vert_aff[ff->xedge_d_v] == 0)
            vert_aff[ff->xedge_d_v] = aid;
      }
      for (unsigned i = 0; i < r->latches.count; i++) {
         const core_latch_t *lt = &(r->latches.items[i]);
         const uint32_t aid = subsys_prefix_id(
            subsys_map, &aff_names, root_str, root_len,
            sched_hier_str(r->nets.items[lt->net_id].hier_name));
         if (lt->vert_id >= 0 && live[lt->vert_id] && vert_aff[lt->vert_id] == 0)
            vert_aff[lt->vert_id] = aid;
         if (lt->en_v >= 0 && live[lt->en_v] && vert_aff[lt->en_v] == 0)
            vert_aff[lt->en_v] = aid;
         if (lt->d_v >= 0 && live[lt->d_v] && vert_aff[lt->d_v] == 0)
            vert_aff[lt->d_v] = aid;
      }
      for (unsigned i = 0; i < r->memwrs.count; i++) {
         const core_memwr_t *mw = &(r->memwrs.items[i]);
         const uint32_t aid = subsys_prefix_id(
            subsys_map, &aff_names, root_str, root_len,
            sched_hier_str(r->nets.items[mw->mem_id].hier_name));
         if (mw->en_v >= 0 && live[mw->en_v] && vert_aff[mw->en_v] == 0)
            vert_aff[mw->en_v] = aid;
         if (mw->addr_v >= 0 && live[mw->addr_v] && vert_aff[mw->addr_v] == 0)
            vert_aff[mw->addr_v] = aid;
         if (mw->data_v >= 0 && live[mw->data_v] && vert_aff[mw->data_v] == 0)
            vert_aff[mw->data_v] = aid;
      }
      shash_free(subsys_map);

      // Sort affinity IDs lexicographically so sibling submodules are adjacent
      const uint32_t n_aff = aff_names.count;
      uint32_t *aff_remap LOCAL = xmalloc_array(n_aff, sizeof(uint32_t));
      char **sorted_names LOCAL = xmalloc_array(n_aff, sizeof(char *));
      {
         aff_name_item_t *items LOCAL = xmalloc_array(n_aff, sizeof(aff_name_item_t));
         for (uint32_t i = 0; i < n_aff; i++) {
            items[i].old_id = i;
            items[i].name = aff_names.items[i];
         }
         if (n_aff > 2)
            qsort(items + 2, n_aff - 2, sizeof(aff_name_item_t), cmp_aff_name);
         for (uint32_t i = 0; i < n_aff; i++) {
            aff_remap[items[i].old_id] = i;
            sorted_names[i] = items[i].name;
         }
      }
      for (uint32_t u = 0; u < nverts; u++) {
         if (vert_aff[u] != 0)
            vert_aff[u] = aff_remap[vert_aff[u]];
      }

      // Assign major subsystem group id (depth-5 prefix)
      uint32_t *aff_major LOCAL = xcalloc_array(n_aff, sizeof(uint32_t));
      for (uint32_t i = 1; i < n_aff; i++) {
         if (i > 1 && same_major_subsys(sorted_names[i - 1], sorted_names[i]))
            aff_major[i] = aff_major[i - 1];
         else
            aff_major[i] = i;
      }

      // Propagate subsystem affinity backward (consumers -> operands) then forward
      for (int si = (int)nsccs - 1; si >= 0; si--) {
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++) {
            const int32_t u = scc_verts.items[k];
            const uint32_t aid = vert_aff[u];
            if (aid == 0)
               continue;
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               const int32_t d = adj_dst.items[ei];
               if (vert_aff[d] == 0)
                  vert_aff[d] = aid;
            }
         }
      }
      for (uint32_t si = 0; si < nsccs; si++) {
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++) {
            const int32_t u = scc_verts.items[k];
            if (vert_aff[u] != 0)
               continue;
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               const uint32_t da = vert_aff[adj_dst.items[ei]];
               if (da != 0) {
                  vert_aff[u] = da;
                  break;
               }
            }
         }
      }

      uint32_t *scc_aff LOCAL = xcalloc_array(nsccs, sizeof(uint32_t));
      uint8_t *scc_kind LOCAL = xcalloc_array(nsccs, sizeof(uint8_t));
      for (uint32_t si = 0; si < nsccs; si++) {
         const uint32_t lo_i = scc_off.items[si];
         const uint32_t hi_i = scc_off.items[si + 1];
         const uint32_t sz = hi_i - lo_i;
         const bool is_scc = scc_nontrivial.items[si] != 0;
         for (uint32_t k = lo_i; k < hi_i; k++) {
            if (vert_aff[scc_verts.items[k]] != 0) {
               scc_aff[si] = vert_aff[scc_verts.items[k]];
               break;
            }
         }
         if (!is_scc && sz == 1
             && r->verts.items[scc_verts.items[lo_i]].op == CORE_OP_LATCH) {
            scc_kind[si] = scc_clk[si] ? SCC_KIND_LATCH_CLK : SCC_KIND_LATCH_DATA;
         }
         else if (is_scc) {
            scc_kind[si] = SCC_KIND_NONTRIV;
         }
         else {
            const core_vert_t *v = &(r->verts.items[scc_verts.items[lo_i]]);
            if (v->op == CORE_OP_CONST
                || (v->op == CORE_OP_NET_RD && v->a >= 0
                    && net_is_pure_comb(&(r->nets.items[v->a]))
                    && !s->net_in_scc[v->a]))
               scc_kind[si] = SCC_KIND_SKIP;
            else if (scc_clk[si])
               scc_kind[si] = SCC_KIND_CLK;
            else
               scc_kind[si] = SCC_KIND_DATA;
         }
      }

      // 4c. Build condensed SCC DAG forward CSR (src_scc -> dst_scc) & indeg
      uint32_t *scc_indeg LOCAL = xcalloc_array(nsccs, sizeof(uint32_t));
      uint32_t *scc_outdeg LOCAL = xcalloc_array(nsccs, sizeof(uint32_t));
      uint32_t *seen_src LOCAL = xcalloc_array(nsccs, sizeof(uint32_t));

      for (uint32_t si = 0; si < nsccs; si++) {
         const uint32_t stamp = si + 1u;
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++) {
            const int32_t u = scc_verts.items[k];
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               const int32_t src = scc_of_vert[adj_dst.items[ei]];
               if (src >= 0 && (uint32_t)src != si && seen_src[src] != stamp) {
                  seen_src[src] = stamp;
                  scc_outdeg[src]++;
                  scc_indeg[si]++;
               }
            }
         }
      }

      uint32_t *fwd_off LOCAL = xmalloc_array(nsccs + 1u, sizeof(uint32_t));
      uint32_t *fwd_cur LOCAL = xmalloc_array(nsccs, sizeof(uint32_t));
      uint32_t tot_edges = 0;
      for (uint32_t si = 0; si < nsccs; si++) {
         fwd_off[si] = tot_edges;
         fwd_cur[si] = tot_edges;
         tot_edges += scc_outdeg[si];
      }
      fwd_off[nsccs] = tot_edges;
      uint32_t *fwd_dst LOCAL = xmalloc_array(MAX(1u, tot_edges), sizeof(uint32_t));

      memset(seen_src, 0, nsccs * sizeof(uint32_t));
      for (uint32_t si = 0; si < nsccs; si++) {
         const uint32_t stamp = si + 1u;
         for (uint32_t k = scc_off.items[si]; k < scc_off.items[si + 1]; k++) {
            const int32_t u = scc_verts.items[k];
            for (uint32_t ei = adj_off[u]; ei < adj_off[u + 1]; ei++) {
               const int32_t src = scc_of_vert[adj_dst.items[ei]];
               if (src >= 0 && (uint32_t)src != si && seen_src[src] != stamp) {
                  seen_src[src] = stamp;
                  fwd_dst[fwd_cur[src]++] = si;
               }
            }
         }
      }

      // 4d. Affinity-guided Kahn topological partitioner (clean vs xpot isolated)
      const uint32_t n_bkt = n_aff * 2u;
      A(uint32_t) ready_skip = AINIT;
      A(uint32_t) ready_clk = AINIT;
      A(uint32_t) ready_lclk = AINIT;
      A(uint32_t) ready_ldata = AINIT;
      A(uint32_t) ready_nontriv = AINIT;
      A(uint32_t) ready_affs = AINIT;
      typedef A(uint32_t) u32_stack_t;
      u32_stack_t *ready_by_aff LOCAL = xcalloc_array(n_bkt, sizeof(u32_stack_t));
      uint8_t *aff_queued LOCAL = xcalloc_array(n_bkt, sizeof(uint8_t));

#define ENQUEUE_SCC(id_expr) do { \
   const uint32_t _id = (id_expr); \
   switch ((scc_kind_t)scc_kind[_id]) { \
   case SCC_KIND_SKIP:       APUSH(ready_skip, _id); break; \
   case SCC_KIND_CLK:        APUSH(ready_clk, _id); break; \
   case SCC_KIND_LATCH_CLK:  APUSH(ready_lclk, _id); break; \
   case SCC_KIND_LATCH_DATA: APUSH(ready_ldata, _id); break; \
   case SCC_KIND_NONTRIV:    APUSH(ready_nontriv, _id); break; \
   case SCC_KIND_DATA: { \
      const uint32_t _af = scc_aff[_id] + (scc_xpot[_id] ? n_aff : 0u); \
      APUSH(ready_by_aff[_af], _id); \
      if (!aff_queued[_af]) { \
         aff_queued[_af] = 1; \
         APUSH(ready_affs, _af); \
      } \
      break; \
   } \
   } \
} while (0)

#define RELEASE_SUCCS(id_expr) do { \
   const uint32_t _src = (id_expr); \
   for (uint32_t _ei = fwd_off[_src]; _ei < fwd_off[_src + 1]; _ei++) { \
      const uint32_t _dst = fwd_dst[_ei]; \
      if (--scc_indeg[_dst] == 0) \
         ENQUEUE_SCC(_dst); \
   } \
} while (0)

      for (uint32_t si = 0; si < nsccs; si++) {
         if (scc_indeg[si] == 0)
            ENQUEUE_SCC(si);
      }

      uint32_t processed = 0;
      int32_t open_part_id = -1;
      bool open_is_clk = false;
      bool open_is_xpot = false;
      uint32_t cur_aff = 0;
      uint32_t aff_q_head = 0;
      A(uint32_t) lbatch = AINIT;

      while (processed < nsccs) {
         // 1. Drain zero-IR skip vertices (CONST / pure-comb alias NET_RD)
         if (ready_skip.count > 0) {
            while (ready_skip.count > 0) {
               const uint32_t si = APOP(ready_skip);
               processed++;
               RELEASE_SUCCS(si);
            }
            continue;
         }

         // 2. Isolate clock-cone combinational vertices into dedicated tiny parts
         if (ready_clk.count > 0) {
            if (open_part_id >= 0 && !open_is_clk)
               open_part_id = -1;
            const uint32_t si = APOP(ready_clk);
            const int32_t vid = scc_verts.items[scc_off.items[si]];
            const uint32_t w = est_vert_irs(r, &(r->verts.items[vid]));
            if (open_part_id >= 0) {
               const core_comb_part_t *cur = &(s->comb_parts.items[open_part_id]);
               if (cur->verts.count > 0 && cur->est_irs + w > CORE_PART_TARGET_IRS)
                  open_part_id = -1;
            }
            if (open_part_id < 0) {
               open_part_id = (int32_t)s->comb_parts.count;
               open_is_clk = true;
               core_comb_part_t cp = { .id = (uint32_t)open_part_id, .is_scc = false };
               APUSH(s->comb_parts, cp);
               core_step_t st = { .kind = CORE_STEP_COMB, .idx = (uint32_t)open_part_id };
               APUSH(s->steps, st);
            }
            core_comb_part_t *cur = &(s->comb_parts.items[open_part_id]);
            APUSH(cur->verts, vid);
            s->vert_part[vid] = open_part_id;
            cur->est_irs += w;
            processed++;
            RELEASE_SUCCS(si);
            continue;
         }

         // 3. Isolated clock-cone latches (e.g. BUFGCE)
         if (ready_lclk.count > 0) {
            open_part_id = -1;
            lbatch.count = 0;
            const uint32_t lid = s->latch_steps.count;
            core_latch_step_t ls = { .id = lid };
            while (ready_lclk.count > 0) {
               const uint32_t si = APOP(ready_lclk);
               const int32_t l_idx = r->verts.items[scc_verts.items[scc_off.items[si]]].aux_id;
               assert(l_idx >= 0);
               APUSH(ls.latch_ids, l_idx);
               APUSH(lbatch, si);
            }
            APUSH(s->latch_steps, ls);
            core_step_t st = { .kind = CORE_STEP_LATCH, .idx = lid };
            APUSH(s->steps, st);
            for (unsigned i = 0; i < lbatch.count; i++) {
               processed++;
               RELEASE_SUCCS(lbatch.items[i]);
            }
            continue;
         }

         // 4. Non-trivial small comb SCCs -> dedicated fixpoint partitions
         if (ready_nontriv.count > 0) {
            open_part_id = -1;
            const uint32_t si = APOP(ready_nontriv);
            const uint32_t lo_i = scc_off.items[si];
            const uint32_t hi_i = scc_off.items[si + 1];
            const uint32_t pid = s->comb_parts.count;
            core_comb_part_t cp = { .id = pid, .is_scc = true };
            for (uint32_t k = lo_i; k < hi_i; k++) {
               const int32_t vid = scc_verts.items[k];
               if (r->verts.items[vid].op == CORE_OP_NET_RD) {
                  APUSH(cp.verts, vid);
                  s->vert_part[vid] = (int32_t)pid;
                  cp.est_irs += est_vert_irs(r, &(r->verts.items[vid]));
               }
            }
            for (uint32_t k = lo_i; k < hi_i; k++) {
               const int32_t vid = scc_verts.items[k];
               const core_op_t op = r->verts.items[vid].op;
               if (op == CORE_OP_NET_RD || op == CORE_OP_CONST)
                  continue;
               if (op == CORE_OP_LATCH) {
                  s->failed = true;
                  s->fail_reason = "latch inside multi-vertex comb SCC";
                  ACLEAR(cp.verts);
                  break;
               }
               APUSH(cp.verts, vid);
               s->vert_part[vid] = (int32_t)pid;
               cp.est_irs += est_vert_irs(r, &(r->verts.items[vid]));
            }
            if (s->failed)
               break;
            cp.est_irs += 64u + 16u * cp.verts.count;
            APUSH(s->comb_parts, cp);
            core_step_t st = { .kind = CORE_STEP_SCC, .idx = pid };
            APUSH(s->steps, st);
            processed++;
            RELEASE_SUCCS(si);
            continue;
         }

         // 5. Continue active data partition with same subsystem affinity & xpot polarity
         uint32_t pick_si = UINT32_MAX;
         if (open_part_id >= 0 && !open_is_clk
             && ready_by_aff[cur_aff].count > 0) {
            pick_si = APOP(ready_by_aff[cur_aff]);
         }
         else {
            // Compact empty buckets and pick closest ready affinity (prefer same xpot & major)
            const uint32_t cur_base = cur_aff >= n_aff ? cur_aff - n_aff : cur_aff;
            const bool cur_xp = (cur_aff >= n_aff);
            uint32_t wr = 0;
            int best_idx = -1;
            uint32_t best_dist = UINT32_MAX;
            for (uint32_t ri = aff_q_head; ri < ready_affs.count; ri++) {
               const uint32_t af = ready_affs.items[ri];
               if (ready_by_aff[af].count == 0) {
                  aff_queued[af] = 0;
                  continue;
               }
               ready_affs.items[wr] = af;
               const uint32_t base = af >= n_aff ? af - n_aff : af;
               const bool xp = (af >= n_aff);
               const uint32_t dist = base > cur_base ? base - cur_base : cur_base - base;
               uint32_t score = dist;
               if (aff_major[base] != aff_major[cur_base])
                  score += n_aff;
               if (xp != cur_xp)
                  score += 4u * n_aff;
               if (best_idx < 0 || score < best_dist) {
                  best_idx = (int)wr;
                  best_dist = score;
               }
               wr++;
            }
            ready_affs.count = wr;
            aff_q_head = 0;

            if (best_idx >= 0) {
               const uint32_t af = ready_affs.items[best_idx];
               const uint32_t base = af >= n_aff ? af - n_aff : af;
               const bool xp = (af >= n_aff);
               if (open_part_id >= 0) {
                  const core_comb_part_t *cur = &(s->comb_parts.items[open_part_id]);
                  const bool diff_major = (aff_major[base] != aff_major[cur_base]);
                  const bool diff_xp = (xp != open_is_xpot);
                  if (open_is_clk
                      || (diff_xp && s->steps.count < 1024u)
                      || (diff_major
                          && s->steps.count < 512u
                          && cur->est_irs >= 2000u)
                      || (!diff_major && cur->est_irs >= 7000u))
                     open_part_id = -1;
               }
               cur_aff = af;
               pick_si = APOP(ready_by_aff[af]);
            }
         }

         if (pick_si != UINT32_MAX) {
            const int32_t vid = scc_verts.items[scc_off.items[pick_si]];
            const uint32_t w = est_vert_irs(r, &(r->verts.items[vid]));
            const bool pick_xp = (scc_xpot[pick_si] != 0);
            if (open_part_id >= 0) {
               const core_comb_part_t *cur = &(s->comb_parts.items[open_part_id]);
               if (open_is_clk
                   || (pick_xp != open_is_xpot
                       && s->steps.count < 1024u)
                   || (cur->verts.count > 0 && cur->est_irs + w > CORE_PART_TARGET_IRS))
                  open_part_id = -1;
            }
            if (open_part_id < 0) {
               open_part_id = (int32_t)s->comb_parts.count;
               open_is_clk = false;
               open_is_xpot = pick_xp;
               core_comb_part_t cp = { .id = (uint32_t)open_part_id, .is_scc = false };
               APUSH(s->comb_parts, cp);
               core_step_t st = { .kind = CORE_STEP_COMB, .idx = (uint32_t)open_part_id };
               APUSH(s->steps, st);
            }
            core_comb_part_t *cur = &(s->comb_parts.items[open_part_id]);
            APUSH(cur->verts, vid);
            s->vert_part[vid] = open_part_id;
            cur->est_irs += w;
            processed++;
            RELEASE_SUCCS(pick_si);
            continue;
         }

         // 6. Data latches (when no comb vertices remain ready)
         if (ready_ldata.count > 0) {
            open_part_id = -1;
            lbatch.count = 0;
            const uint32_t lid = s->latch_steps.count;
            core_latch_step_t ls = { .id = lid };
            while (ready_ldata.count > 0) {
               const uint32_t si = APOP(ready_ldata);
               const int32_t l_idx = r->verts.items[scc_verts.items[scc_off.items[si]]].aux_id;
               assert(l_idx >= 0);
               APUSH(ls.latch_ids, l_idx);
               APUSH(lbatch, si);
            }
            APUSH(s->latch_steps, ls);
            core_step_t st = { .kind = CORE_STEP_LATCH, .idx = lid };
            APUSH(s->steps, st);
            for (unsigned i = 0; i < lbatch.count; i++) {
               processed++;
               RELEASE_SUCCS(lbatch.items[i]);
            }
            continue;
         }

         assert(false && "Kahn partitioner stalled on condensed SCC DAG");
         break;
      }

#undef ENQUEUE_SCC
#undef RELEASE_SUCCS

      ACLEAR(lbatch);
      ACLEAR(ready_skip);
      ACLEAR(ready_clk);
      ACLEAR(ready_lclk);
      ACLEAR(ready_ldata);
      ACLEAR(ready_nontriv);
      ACLEAR(ready_affs);
      for (uint32_t af = 0; af < n_bkt; af++)
         ACLEAR(ready_by_aff[af]);
      for (uint32_t af = 0; af < n_aff; af++)
         free(aff_names.items[af]);
      ACLEAR(aff_names);
   }

   ACLEAR(adj_dst);
   ACLEAR(scc_verts);
   ACLEAR(scc_off);
   ACLEAR(scc_nontrivial);

   if (s->failed) {
      s->sched_us = get_timestamp_us() - t0;
      return false;
   }

   // Step 5: Clock & Async-Reset Domain Grouping + Bank Chunking
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      int32_t dom_id = -1;
      for (unsigned d = 0; d < s->clk_domains.count; d++) {
         const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
         if (cd->clk_net == ff->clk_net && cd->clk_bit == ff->clk_bit
             && cd->clk_edge == ff->clk_edge && cd->clk_t0 == ff->clk_t0) {
            dom_id = (int32_t)d;
            break;
         }
      }
      if (dom_id < 0) {
         dom_id = (int32_t)s->clk_domains.count;
         core_clk_domain_t cd = {
            .id         = (uint32_t)dom_id,
            .clk_net    = ff->clk_net,
            .clk_bit    = ff->clk_bit,
            .clk_edge   = ff->clk_edge,
            .clk_t0     = ff->clk_t0,
            .is_derived = !(r->nets.items[ff->clk_net].flags & CORE_NET_INPUT),
         };
         APUSH(s->clk_domains, cd);
      }
      APUSH(s->clk_domains.items[dom_id].ff_ids, (int32_t)i);

      const bool ff_is_vhdl =
         (ff->clk_t0 & (CORE_CLK_VHDL_RISING | CORE_CLK_VHDL_EVENT1)) != 0;
      if (ff->rst_net >= 0) {
         int32_t rdom_id = -1;
         for (unsigned d = 0; d < s->arst_domains.count; d++) {
            const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
            if (ad->rst_net == ff->rst_net && ad->rst_bit == ff->rst_bit
                && ad->rst_edge == ff->rst_edge && ad->is_vhdl == ff_is_vhdl) {
               rdom_id = (int32_t)d;
               break;
            }
         }
         if (rdom_id < 0) {
            rdom_id = (int32_t)s->arst_domains.count;
            core_arst_domain_t ad = {
               .id         = (uint32_t)rdom_id,
               .rst_net    = ff->rst_net,
               .rst_bit    = ff->rst_bit,
               .rst_edge   = ff->rst_edge,
               .is_derived = !(r->nets.items[ff->rst_net].flags & CORE_NET_INPUT),
               .is_vhdl    = ff_is_vhdl,
            };
            APUSH(s->arst_domains, ad);
         }
         APUSH(s->arst_domains.items[rdom_id].ff_ids, (int32_t)i);
      }
      if (ff->xedge_rst_net >= 0) {
         int32_t rdom_id = -1;
         for (unsigned d = 0; d < s->arst_domains.count; d++) {
            const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
            if (ad->rst_net == ff->xedge_rst_net && ad->rst_bit == ff->xedge_rst_bit
                && ad->rst_edge == ff->xedge_rst_edge
                && ad->is_vhdl == ff_is_vhdl) {
               rdom_id = (int32_t)d;
               break;
            }
         }
         if (rdom_id < 0) {
            rdom_id = (int32_t)s->arst_domains.count;
            core_arst_domain_t ad = {
               .id         = (uint32_t)rdom_id,
               .rst_net    = ff->xedge_rst_net,
               .rst_bit    = ff->xedge_rst_bit,
               .rst_edge   = ff->xedge_rst_edge,
               .is_derived = !(r->nets.items[ff->xedge_rst_net].flags & CORE_NET_INPUT),
               .is_vhdl    = ff_is_vhdl,
            };
            APUSH(s->arst_domains, ad);
         }
         if (ff->rst_in_d && ff->xedge_d_v >= 0)
            APUSH(s->arst_domains.items[rdom_id].xedge_partial_ff_ids, (int32_t)i);
      }
   }

   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      int32_t dom_id = -1;
      for (unsigned d = 0; d < s->clk_domains.count; d++) {
         const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
         if (cd->clk_net == mw->clk_net && cd->clk_bit == mw->clk_bit
             && cd->clk_edge == mw->clk_edge && cd->clk_t0 == mw->clk_t0) {
            dom_id = (int32_t)d;
            break;
         }
      }
      if (dom_id < 0) {
         dom_id = (int32_t)s->clk_domains.count;
         core_clk_domain_t cd = {
            .id         = (uint32_t)dom_id,
            .clk_net    = mw->clk_net,
            .clk_bit    = mw->clk_bit,
            .clk_edge   = mw->clk_edge,
            .clk_t0     = mw->clk_t0,
            .is_derived = !(r->nets.items[mw->clk_net].flags & CORE_NET_INPUT),
         };
         APUSH(s->clk_domains, cd);
      }
      APUSH(s->clk_domains.items[dom_id].memwr_ids, (int32_t)i);

      const bool mw_is_vhdl =
         (mw->clk_t0 & (CORE_CLK_VHDL_RISING | CORE_CLK_VHDL_EVENT1)) != 0;
      if (mw->rst_net >= 0) {
         int32_t rdom_id = -1;
         for (unsigned d = 0; d < s->arst_domains.count; d++) {
            const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
            if (ad->rst_net == mw->rst_net && ad->rst_bit == mw->rst_bit
                && ad->rst_edge == mw->rst_edge && ad->is_vhdl == mw_is_vhdl) {
               rdom_id = (int32_t)d;
               break;
            }
         }
         if (rdom_id < 0) {
            rdom_id = (int32_t)s->arst_domains.count;
            core_arst_domain_t ad = {
               .id         = (uint32_t)rdom_id,
               .rst_net    = mw->rst_net,
               .rst_bit    = mw->rst_bit,
               .rst_edge   = mw->rst_edge,
               .is_derived = !(r->nets.items[mw->rst_net].flags & CORE_NET_INPUT),
               .is_vhdl    = mw_is_vhdl,
            };
            APUSH(s->arst_domains, ad);
         }
      }
      if (mw->xedge_rst_net >= 0) {
         int32_t rdom_id = -1;
         for (unsigned d = 0; d < s->arst_domains.count; d++) {
            const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
            if (ad->rst_net == mw->xedge_rst_net && ad->rst_bit == mw->xedge_rst_bit
                && ad->rst_edge == mw->xedge_rst_edge
                && ad->is_vhdl == mw_is_vhdl) {
               rdom_id = (int32_t)d;
               break;
            }
         }
         if (rdom_id < 0) {
            rdom_id = (int32_t)s->arst_domains.count;
            core_arst_domain_t ad = {
               .id         = (uint32_t)rdom_id,
               .rst_net    = mw->xedge_rst_net,
               .rst_bit    = mw->xedge_rst_bit,
               .rst_edge   = mw->xedge_rst_edge,
               .is_derived = !(r->nets.items[mw->xedge_rst_net].flags & CORE_NET_INPUT),
               .is_vhdl    = mw_is_vhdl,
            };
            APUSH(s->arst_domains, ad);
         }
      }
   }

   for (unsigned i = 0; i < r->viols.count; i++) {
      const core_viol_t *vl = &(r->viols.items[i]);
      if (!vl->is_seq)
         continue;
      if (vl->clk_net >= 0) {
         int32_t dom_id = -1;
         for (unsigned d = 0; d < s->clk_domains.count; d++) {
            const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
            if (cd->clk_net == vl->clk_net && cd->clk_bit == vl->clk_bit
                && cd->clk_edge == vl->clk_edge && cd->clk_t0 == 0) {
               dom_id = (int32_t)d;
               break;
            }
         }
         if (dom_id < 0) {
            dom_id = (int32_t)s->clk_domains.count;
            core_clk_domain_t cd = {
               .id         = (uint32_t)dom_id,
               .clk_net    = vl->clk_net,
               .clk_bit    = vl->clk_bit,
               .clk_edge   = vl->clk_edge,
               .is_derived = !(r->nets.items[vl->clk_net].flags & CORE_NET_INPUT),
            };
            APUSH(s->clk_domains, cd);
         }
      }
      if (vl->rst_net >= 0) {
         int32_t rdom_id = -1;
         for (unsigned d = 0; d < s->arst_domains.count; d++) {
            const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
            if (ad->rst_net == vl->rst_net && ad->rst_bit == vl->rst_bit
                && ad->rst_edge == vl->rst_edge && !ad->is_vhdl) {
               rdom_id = (int32_t)d;
               break;
            }
         }
         if (rdom_id < 0) {
            rdom_id = (int32_t)s->arst_domains.count;
            core_arst_domain_t ad = {
               .id         = (uint32_t)rdom_id,
               .rst_net    = vl->rst_net,
               .rst_bit    = vl->rst_bit,
               .rst_edge   = vl->rst_edge,
               .is_derived = !(r->nets.items[vl->rst_net].flags & CORE_NET_INPUT),
            };
            APUSH(s->arst_domains, ad);
         }
      }
   }

   for (unsigned i = 0; i < r->svas.count; i++) {
      const core_sva_t *sv = &(r->svas.items[i]);
      if (sv->clk_net < 0)
         continue;
      int32_t dom_id = -1;
      for (unsigned d = 0; d < s->clk_domains.count; d++) {
         const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
         if (cd->clk_net == sv->clk_net && cd->clk_bit == sv->clk_bit
             && cd->clk_edge == sv->clk_edge && cd->clk_t0 == sv->clk_t0) {
            dom_id = (int32_t)d;
            break;
         }
      }
      if (dom_id < 0) {
         dom_id = (int32_t)s->clk_domains.count;
         core_clk_domain_t cd = {
            .id         = (uint32_t)dom_id,
            .clk_net    = sv->clk_net,
            .clk_bit    = sv->clk_bit,
            .clk_edge   = sv->clk_edge,
            .clk_t0     = sv->clk_t0,
            .is_derived = !(r->nets.items[sv->clk_net].flags & CORE_NET_INPUT),
         };
         APUSH(s->clk_domains, cd);
      }
   }

   // Chunk FFs and memwrs per clock domain into JIT-IR-budgeted banks
   for (unsigned d = 0; d < s->clk_domains.count; d++) {
      core_clk_domain_t *cd = &(s->clk_domains.items[d]);

      // Sort FFs to isolate resettable vs unreset FFs, separate async-reset
      // domains, and group FFs by module hierarchy prefix.
      if (cd->ff_ids.count > 1) {
         ff_sort_item_t *items LOCAL =
            xmalloc_array(cd->ff_ids.count, sizeof(ff_sort_item_t));
         for (unsigned i = 0; i < cd->ff_ids.count; i++) {
            const int32_t fi = cd->ff_ids.items[i];
            const core_ff_t *ff = &(r->ffs.items[fi]);
            const char *hn = sched_hier_str(r->nets.items[ff->net_id].hier_name);
            items[i].fi             = fi;
            items[i].has_rst        = ff->rst_net >= 0 ? 0 : 1;
            items[i].rst_net        = ff->rst_net;
            items[i].xedge_rst_net  = ff->xedge_rst_net;
            items[i].xedge_rst_bit  = ff->xedge_rst_bit;
            items[i].xedge_rst_edge = (uint8_t)ff->xedge_rst_edge;
            items[i].rst_in_d       = ff->rst_in_d ? 1 : 0;
            items[i].hier           = hn;
            items[i].mod_len        = ff_mod_prefix_len(hn);
         }
         qsort(items, cd->ff_ids.count, sizeof(ff_sort_item_t), cmp_ff_sort_item);
         for (unsigned i = 0; i < cd->ff_ids.count; i++)
            cd->ff_ids.items[i] = items[i].fi;
      }

      // FF banks (strict reset/unreset isolation + module-prefix splitting)
      int32_t cur_bank = -1;
      bool cur_has_rst = false;
      int32_t cur_rst_net = -1;
      int32_t cur_xrst_net = -1;
      uint32_t cur_xrst_bit = 0;
      core_edge_t cur_xrst_edge = CORE_EDGE_NONE;
      bool cur_rst_in_d = false;
      const char *cur_hier = NULL;
      size_t cur_mod_len = 0;
      for (unsigned i = 0; i < cd->ff_ids.count; i++) {
         const int32_t fi = cd->ff_ids.items[i];
         const core_ff_t *ff = &(r->ffs.items[fi]);
         const uint32_t nw = core_nwords(r->nets.items[ff->net_id].width);
         const uint32_t w = 24u * nw + (ff->en_v >= 0 ? 10u : 0u)
            + (ff->rst_net >= 0 ? 12u : 0u);
         const bool has_rst = (ff->rst_net >= 0);
         const char *hn = sched_hier_str(r->nets.items[ff->net_id].hier_name);
         const size_t mlen = ff_mod_prefix_len(hn);

         if (cur_bank >= 0) {
            const core_ff_bank_t *bk = &(s->ff_banks.items[cur_bank]);
            const uint32_t max_ffs = has_rst
               ? CORE_RST_FF_BANK_MAX_FFS : CORE_UNRST_FF_BANK_MAX_FFS;
            const uint32_t mod_split_min = has_rst ? 48u : 24u;
            const bool mod_changed = (mlen != cur_mod_len)
               || (mlen > 0 && cur_hier != NULL
                   && memcmp(hn, cur_hier, mlen) != 0);
            const bool xrst_diff = (ff->xedge_rst_net != cur_xrst_net)
               || (ff->xedge_rst_net >= 0
                   && (ff->xedge_rst_bit != cur_xrst_bit
                       || ff->xedge_rst_edge != cur_xrst_edge))
               || (ff->rst_in_d != cur_rst_in_d);
            if (has_rst != cur_has_rst
                || ff->rst_net != cur_rst_net
                || xrst_diff
                || bk->ff_ids.count >= max_ffs
                || (mod_changed && bk->ff_ids.count >= mod_split_min)
                || (bk->ff_ids.count > 0 && bk->est_irs + w > CORE_FF_BANK_MAX_IRS))
               cur_bank = -1;
         }
         if (cur_bank < 0) {
            cur_bank = (int32_t)s->ff_banks.count;
            cur_has_rst   = has_rst;
            cur_rst_net   = ff->rst_net;
            cur_xrst_net  = ff->xedge_rst_net;
            cur_xrst_bit  = ff->xedge_rst_bit;
            cur_xrst_edge = ff->xedge_rst_edge;
            cur_rst_in_d  = ff->rst_in_d;
            cur_hier      = hn;
            cur_mod_len   = mlen;
            core_ff_bank_t bk = { .id = (uint32_t)cur_bank, .clk_dom_id = d };
            APUSH(s->ff_banks, bk);
            APUSH(cd->ff_bank_ids, (uint32_t)cur_bank);
            if (ff->xedge_rst_net >= 0 && !ff->rst_in_d) {
               for (unsigned ad_i = 0; ad_i < s->arst_domains.count; ad_i++) {
                  core_arst_domain_t *ad = &(s->arst_domains.items[ad_i]);
                  if (ad->rst_net == ff->xedge_rst_net
                      && ad->rst_bit == ff->xedge_rst_bit
                      && ad->rst_edge == ff->xedge_rst_edge) {
                     APUSH(ad->xedge_ff_bank_ids, (uint32_t)cur_bank);
                     break;
                  }
               }
            }
         }
         core_ff_bank_t *bk = &(s->ff_banks.items[cur_bank]);
         APUSH(bk->ff_ids, fi);
         bk->est_irs += w;
      }

      // Memwr banks (keep async-reset-branch and x-edge-sensitive writes in
      // separate banks so arst domains can invoke them directly)
      int32_t cur_mwb = -1;
      int32_t cur_mw_rst_net = -1;
      uint32_t cur_mw_rst_bit = 0;
      core_edge_t cur_mw_rst_edge = CORE_EDGE_NONE;
      int32_t cur_mw_xrst_net = -1;
      uint32_t cur_mw_xrst_bit = 0;
      core_edge_t cur_mw_xrst_edge = CORE_EDGE_NONE;
      for (unsigned i = 0; i < cd->memwr_ids.count; i++) {
         const int32_t mi = cd->memwr_ids.items[i];
         const core_memwr_t *mw = &(r->memwrs.items[mi]);
         const uint32_t nw = core_nwords(mw->bit_width);
         const uint32_t w = 36u + 12u * nw;

         if (cur_mwb >= 0) {
            const core_memwr_bank_t *mb = &(s->mw_banks.items[cur_mwb]);
            const bool rst_diff = (mw->rst_net != cur_mw_rst_net)
               || (mw->rst_net >= 0 && (mw->rst_bit != cur_mw_rst_bit
                                        || mw->rst_edge != cur_mw_rst_edge))
               || (mw->xedge_rst_net != cur_mw_xrst_net)
               || (mw->xedge_rst_net >= 0 && (mw->xedge_rst_bit != cur_mw_xrst_bit
                                              || mw->xedge_rst_edge != cur_mw_xrst_edge));
            if (rst_diff
                || mb->memwr_ids.count >= CORE_FF_BANK_MAX_FFS
                || (mb->memwr_ids.count > 0 && mb->est_irs + w > CORE_FF_BANK_MAX_IRS))
               cur_mwb = -1;
         }
         if (cur_mwb < 0) {
            cur_mwb = (int32_t)s->mw_banks.count;
            cur_mw_rst_net   = mw->rst_net;
            cur_mw_rst_bit   = mw->rst_bit;
            cur_mw_rst_edge  = mw->rst_edge;
            cur_mw_xrst_net  = mw->xedge_rst_net;
            cur_mw_xrst_bit  = mw->xedge_rst_bit;
            cur_mw_xrst_edge = mw->xedge_rst_edge;
            core_memwr_bank_t mb = { .id = (uint32_t)cur_mwb, .clk_dom_id = d };
            APUSH(s->mw_banks, mb);
            APUSH(cd->mw_bank_ids, (uint32_t)cur_mwb);
            if (mw->rst_net >= 0) {
               for (unsigned ad_i = 0; ad_i < s->arst_domains.count; ad_i++) {
                  core_arst_domain_t *ad = &(s->arst_domains.items[ad_i]);
                  if (ad->rst_net == mw->rst_net && ad->rst_bit == mw->rst_bit
                      && ad->rst_edge == mw->rst_edge) {
                     APUSH(ad->mw_bank_ids, (uint32_t)cur_mwb);
                     break;
                  }
               }
            }
            if (mw->xedge_rst_net >= 0) {
               for (unsigned ad_i = 0; ad_i < s->arst_domains.count; ad_i++) {
                  core_arst_domain_t *ad = &(s->arst_domains.items[ad_i]);
                  if (ad->rst_net == mw->xedge_rst_net
                      && ad->rst_bit == mw->xedge_rst_bit
                      && ad->rst_edge == mw->xedge_rst_edge) {
                     APUSH(ad->xedge_mw_bank_ids, (uint32_t)cur_mwb);
                     break;
                  }
               }
            }
         }
         core_memwr_bank_t *mb = &(s->mw_banks.items[cur_mwb]);
         APUSH(mb->memwr_ids, mi);
         mb->est_irs += w;
      }
   }

   // Chunk async-reset domains into JIT-IR-budgeted banks
   for (unsigned d = 0; d < s->arst_domains.count; d++) {
      core_arst_domain_t *ad = &(s->arst_domains.items[d]);
      int32_t cur_ab = -1;
      for (unsigned i = 0; i < ad->ff_ids.count; i++) {
         const int32_t fi = ad->ff_ids.items[i];
         const core_ff_t *ff = &(r->ffs.items[fi]);
         const uint32_t nw = core_nwords(r->nets.items[ff->net_id].width);
         const uint32_t w = 16u * nw;

         if (cur_ab >= 0) {
            const core_arst_bank_t *ab = &(s->arst_banks.items[cur_ab]);
            if (ab->ff_ids.count >= CORE_FF_BANK_MAX_FFS
                || (ab->ff_ids.count > 0 && ab->est_irs + w > CORE_FF_BANK_MAX_IRS))
               cur_ab = -1;
         }
         if (cur_ab < 0) {
            cur_ab = (int32_t)s->arst_banks.count;
            core_arst_bank_t ab = { .id = (uint32_t)cur_ab, .arst_dom_id = d };
            APUSH(s->arst_banks, ab);
            APUSH(ad->bank_ids, (uint32_t)cur_ab);
         }
         core_arst_bank_t *ab = &(s->arst_banks.items[cur_ab]);
         APUSH(ab->ff_ids, fi);
         ab->est_irs += w;
      }

      // Partial-reset FFs also need an X/Z-edge bank (only emitted when rst_in_d)
      int32_t cur_xb = -1;
      for (unsigned i = 0; i < ad->xedge_partial_ff_ids.count; i++) {
         const int32_t fi = ad->xedge_partial_ff_ids.items[i];
         const core_ff_t *ff = &(r->ffs.items[fi]);
         const uint32_t nw = core_nwords(r->nets.items[ff->net_id].width);
         const uint32_t w = 24u * nw;

         if (cur_xb >= 0) {
            const core_arst_bank_t *ab = &(s->arst_banks.items[cur_xb]);
            if (ab->ff_ids.count >= CORE_FF_BANK_MAX_FFS
                || (ab->ff_ids.count > 0 && ab->est_irs + w > CORE_FF_BANK_MAX_IRS))
               cur_xb = -1;
         }
         if (cur_xb < 0) {
            cur_xb = (int32_t)s->arst_banks.count;
            core_arst_bank_t ab = {
               .id          = (uint32_t)cur_xb,
               .arst_dom_id = d,
               .is_xedge    = true,
            };
            APUSH(s->arst_banks, ab);
            APUSH(ad->xedge_partial_bank_ids, (uint32_t)cur_xb);
         }
         core_arst_bank_t *ab = &(s->arst_banks.items[cur_xb]);
         APUSH(ab->ff_ids, fi);
         ab->est_irs += w;
      }
   }

   // Step 6: Schedule-order flat state & next layout
   // 6a. Primary inputs
   for (unsigned i = 0; i < r->inputs.count; i++) {
      const int32_t nid = r->inputs.items[i];
      if (s->net_slot[nid] == CORE_NO_SLOT) {
         s->net_slot[nid] = s->n_state_words;
         s->n_state_words += core_nwords(r->nets.items[nid].width);
      }
   }

   // 6b. FF banks (strictly contiguous per bank in state_a/b and next_a/b;
   //     64-byte / 8-word aligned per bank when --threads > 1 to avoid
   //     cross-tile false sharing, dense 1-word packed at --threads=1)
   const bool mt_pad = opt_get_int(OPT_SIM_THREADS) > 1;
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      if (mt_pad) {
         s->n_state_words = ALIGN_UP(s->n_state_words, 8u);
         s->n_next_words  = ALIGN_UP(s->n_next_words, 8u);
      }
      bk->state_off = s->n_state_words;
      bk->next_off = s->n_next_words;
      for (unsigned i = 0; i < bk->ff_ids.count; i++) {
         const int32_t nid = r->ffs.items[bk->ff_ids.items[i]].net_id;
         const uint32_t nw = core_nwords(r->nets.items[nid].width);
         if (s->net_slot[nid] != CORE_NO_SLOT) {
            s->failed = true;
            s->fail_reason = "duplicate FF target net";
            s->sched_us = get_timestamp_us() - t0;
            return false;
         }
         s->net_slot[nid] = s->n_state_words;
         s->n_state_words += nw;
         s->n_next_words += nw;
      }
      bk->nwords = s->n_next_words - bk->next_off;
   }

   // 6c. Latches (64-byte aligned when --threads > 1)
   for (unsigned i = 0; i < r->latches.count; i++) {
      const int32_t nid = r->latches.items[i].net_id;
      if (s->net_slot[nid] == CORE_NO_SLOT) {
         if (mt_pad)
            s->n_state_words = ALIGN_UP(s->n_state_words, 8u);
         s->net_slot[nid] = s->n_state_words;
         s->n_state_words += core_nwords(r->nets.items[nid].width);
      }
   }
   if (mt_pad)
      s->n_state_words = ALIGN_UP(s->n_state_words, 8u);

   // 6d. Outputs, Materialised, Clocks, Async Resets, SCC-breaking nets,
   //     and undriven non-mem nets read by live NET_RD vertices.
   //     Defer slot allocation for pure-comb nets to Step 6g so every
   //     partition's written slots are packed contiguously in schedule order.
   uint8_t *need_comb_nslot LOCAL = xcalloc_array(MAX(1u, nnets), 1);
   for (uint32_t nid = 0; nid < nnets; nid++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if (net->alias_to >= 0 || net->is_mem)
         continue;
      if (s->net_slot[nid] != CORE_NO_SLOT)
         continue;
      const bool need =
         ((net->flags & (CORE_NET_OUTPUT | CORE_NET_MATERIALISED
                         | CORE_NET_CLOCK | CORE_NET_ASYNC_RST
                         | CORE_NET_ASTAR_UNFIRED | CORE_NET_SVA_HIST
                         | CORE_NET_GUARD_ROOT)) != 0)
         || s->net_in_scc[nid] != 0
         || s->net_is_astar_sens[nid] != 0
         || (net->driver_v < 0 && net->rd_vert >= 0 && live[net->rd_vert]);
      if (need) {
         if (net_is_pure_comb(net)) {
            need_comb_nslot[nid] = 1;
         }
         else {
            s->net_slot[nid] = s->n_state_words;
            s->n_state_words += core_nwords(net->width);
         }
      }
   }

   // Also check live NET_RD vertices referencing undriven nets whose rd_vert
   // was not cached (defensive)
   for (uint32_t vid = 0; vid < nverts; vid++) {
      if (!live[vid])
         continue;
      const core_vert_t *v = &(r->verts.items[vid]);
      if (v->op == CORE_OP_NET_RD && v->a >= 0) {
         const int32_t nid = v->a;
         const core_net_t *net = &(r->nets.items[nid]);
         if (!net->is_mem && !net_is_pure_comb(net)
             && s->net_slot[nid] == CORE_NO_SLOT) {
            s->net_slot[nid] = s->n_state_words;
            s->n_state_words += core_nwords(net->width);
         }
      }
   }

   // 6e. Memwr latch buffer slots in next_a[] / next_b[] (64B aligned when MT)
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      if (mt_pad)
         s->n_next_words = ALIGN_UP(s->n_next_words, 8u);
      s->memwr_next_off[i] = s->n_next_words;
      s->n_next_words += 2u + core_nwords(r->memwrs.items[i].bit_width);
   }
   if (mt_pad)
      s->n_next_words = ALIGN_UP(s->n_next_words, 8u);

   // 6f. Attach slotted combinational nets to the partition that writes them
   for (uint32_t nid = 0; nid < nnets; nid++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if (net->alias_to >= 0 || !need_comb_nslot[nid])
         continue;
      if (!net_is_pure_comb(net))
         continue;

      const int32_t drv = resolve_comb_vert(r, s, net->driver_v);
      int32_t target_part = -1;
      if (drv >= 0 && s->vert_part[drv] >= 0) {
         target_part = s->vert_part[drv];
      }
      else {
         // Driver is a CONST or state-boundary NET_RD not placed in a comb part.
         // Ensure partition 0 exists (or a partition after the latch if latch).
         if (s->comb_parts.count == 0) {
            core_comb_part_t cp = { .id = 0, .is_scc = false };
            APUSH(s->comb_parts, cp);
            core_step_t st = { .kind = CORE_STEP_COMB, .idx = 0 };
            APUSH(s->steps, st);
         }
         target_part = 0;
         if (drv >= 0 && r->verts.items[drv].op == CORE_OP_NET_RD
             && r->verts.items[drv].a >= 0
             && (r->nets.items[r->verts.items[drv].a].flags & CORE_NET_LATCH)) {
            // Must write after the latch step; use last comb part or create one
            if (s->steps.count > 0
                && s->steps.items[s->steps.count - 1].kind == CORE_STEP_COMB) {
               target_part = (int32_t)s->steps.items[s->steps.count - 1].idx;
            }
            else {
               const uint32_t pid = s->comb_parts.count;
               core_comb_part_t cp = { .id = pid, .is_scc = false };
               APUSH(s->comb_parts, cp);
               core_step_t st = { .kind = CORE_STEP_COMB, .idx = pid };
               APUSH(s->steps, st);
               target_part = (int32_t)pid;
            }
         }
      }

      core_comb_part_t *cp = &(s->comb_parts.items[target_part]);
      APUSH(cp->out_nets, (int32_t)nid);
      cp->est_irs += 6u * core_nwords(net->width);
   }

   // 6g. Identify cross-partition and sink-consumed vertices needing state slots
   uint8_t *need_vslot LOCAL = xcalloc_array(MAX(1u, nverts), sizeof(uint8_t));
   i32_list_t op_deps = AINIT;

   // Map vertex -> index within its partition (for SCC back-edge detection)
   int32_t *pos_in_part LOCAL = xmalloc_array(MAX(1u, nverts), sizeof(int32_t));
   for (uint32_t i = 0; i < nverts; i++)
      pos_in_part[i] = -1;
   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      const core_comb_part_t *cp = &(s->comb_parts.items[p]);
      for (unsigned i = 0; i < cp->verts.count; i++)
         pos_in_part[cp->verts.items[i]] = (int32_t)i;
   }

   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      const core_comb_part_t *cp = &(s->comb_parts.items[p]);
      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         op_deps.count = 0;
         collect_vert_deps(r, latch_of_net, latch_self_read, vid, &op_deps);
         for (unsigned k = 0; k < op_deps.count; k++) {
            const int32_t rv = resolve_comb_vert(r, s, op_deps.items[k]);
            if (rv < 0)
               continue;
            const core_op_t rop = r->verts.items[rv].op;
            if (rop == CORE_OP_CONST || rop == CORE_OP_NET_RD
                || rop == CORE_OP_LATCH)
               continue;
            if (s->vert_part[rv] != (int32_t)p) {
               need_vslot[rv] = 1;
            }
            else if (cp->is_scc && pos_in_part[rv] >= (int32_t)i) {
               // Back-edge inside SCC not going through a NET_RD
               need_vslot[rv] = 1;
            }
         }
      }
   }
   ACLEAR(op_deps);

   // Sinks: FFs, latches, memwrs
   for (unsigned i = 0; i < r->ffs.count; i++) {
      const core_ff_t *ff = &(r->ffs.items[i]);
      const int32_t sinks[4] = { ff->d_v, ff->en_v, ff->rst_val_v, ff->xedge_d_v };
      for (int k = 0; k < 4; k++) {
         const int32_t rv = resolve_comb_vert(r, s, sinks[k]);
         if (rv >= 0 && r->verts.items[rv].op != CORE_OP_CONST
             && r->verts.items[rv].op != CORE_OP_NET_RD
             && r->verts.items[rv].op != CORE_OP_LATCH)
            need_vslot[rv] = 1;
      }
   }
   for (unsigned i = 0; i < r->latches.count; i++) {
      const core_latch_t *lt = &(r->latches.items[i]);
      const int32_t sinks[2] = { lt->en_v, lt->d_v };
      for (int k = 0; k < 2; k++) {
         const int32_t rv = resolve_comb_vert(r, s, sinks[k]);
         if (rv >= 0 && r->verts.items[rv].op != CORE_OP_CONST
             && r->verts.items[rv].op != CORE_OP_NET_RD
             && r->verts.items[rv].op != CORE_OP_LATCH)
            need_vslot[rv] = 1;
      }
   }
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      const int32_t sinks[3] = { mw->en_v, mw->addr_v, mw->data_v };
      for (int k = 0; k < 3; k++) {
         const int32_t rv = resolve_comb_vert(r, s, sinks[k]);
         if (rv >= 0 && r->verts.items[rv].op != CORE_OP_CONST
             && r->verts.items[rv].op != CORE_OP_NET_RD
             && r->verts.items[rv].op != CORE_OP_LATCH)
            need_vslot[rv] = 1;
      }
   }
   for (unsigned i = 0; i < r->viols.count; i++) {
      const core_viol_t *vl = &(r->viols.items[i]);
      const int32_t sinks[3] = { vl->cond_v, vl->rst_cond_v, vl->sel_v };
      for (int k = 0; k < 3; k++) {
         const int32_t rv = resolve_comb_vert(r, s, sinks[k]);
         if (rv >= 0 && r->verts.items[rv].op != CORE_OP_CONST
             && r->verts.items[rv].op != CORE_OP_NET_RD
             && r->verts.items[rv].op != CORE_OP_LATCH)
            need_vslot[rv] = 1;
      }
   }
   for (unsigned i = 0; i < r->svas.count; i++) {
      const core_sva_t *sv = &(r->svas.items[i]);
      const int32_t sinks[2] = { sv->leaf_mask_v, sv->dis_v };
      for (int k = 0; k < 2; k++) {
         const int32_t rv = resolve_comb_vert(r, s, sinks[k]);
         if (rv >= 0 && r->verts.items[rv].op != CORE_OP_CONST
             && r->verts.items[rv].op != CORE_OP_NET_RD
             && r->verts.items[rv].op != CORE_OP_LATCH)
            need_vslot[rv] = 1;
      }
   }
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      const core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      const int32_t sinks[2] = { sh->arg_v, sh->gate_v };
      for (int k = 0; k < 2; k++) {
         const int32_t rv = resolve_comb_vert(r, s, sinks[k]);
         if (rv >= 0 && r->verts.items[rv].op != CORE_OP_CONST
             && r->verts.items[rv].op != CORE_OP_NET_RD
             && r->verts.items[rv].op != CORE_OP_LATCH)
            need_vslot[rv] = 1;
      }
   }

   // Allocate state slots for each partition's out_nets and cross-partition/sink
   // vertices contiguously in schedule order (64B / 8-word aligned per partition
   // when --threads > 1 to eliminate cross-tile cache-line false sharing).
   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      if (mt_pad)
         s->n_state_words = ALIGN_UP(s->n_state_words, 8u);
      core_comb_part_t *cp = &(s->comb_parts.items[p]);
      for (unsigned i = 0; i < cp->out_nets.count; i++) {
         const int32_t nid = cp->out_nets.items[i];
         const core_net_t *net = &(r->nets.items[nid]);
         const uint32_t nw = core_nwords(net->width);
         if (s->net_slot[nid] == CORE_NO_SLOT) {
            s->net_slot[nid] = s->n_state_words;
            s->n_state_words += nw;
         }
         const int32_t drv = resolve_comb_vert(r, s, net->driver_v);
         if (drv >= 0 && s->vert_part[drv] == (int32_t)p
             && r->verts.items[drv].op != CORE_OP_CONST
             && r->verts.items[drv].op != CORE_OP_NET_RD
             && s->vert_slot[drv] == CORE_NO_SLOT
             && r->verts.items[drv].width == net->width) {
            s->vert_slot[drv] = s->net_slot[nid];
         }
         if (s->net_in_scc[nid] && cp->is_scc) {
            for (uint32_t w = 0; w < nw; w++)
               APUSH(cp->scc_slots, (int32_t)(s->net_slot[nid] + w));
         }
      }
      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         const core_vert_t *v = &(r->verts.items[vid]);
         if (v->op == CORE_OP_NET_RD)
            continue;
         if (need_vslot[vid]) {
            if (s->vert_slot[vid] == CORE_NO_SLOT) {
               const uint32_t nw = core_nwords(v->width);
               s->vert_slot[vid] = s->n_state_words;
               s->n_state_words += nw;
               cp->est_irs += 6u * nw;
               if (cp->is_scc) {
                  for (uint32_t w = 0; w < nw; w++)
                     APUSH(cp->scc_slots, (int32_t)(s->vert_slot[vid] + w));
               }
            }
            s->n_slot_verts++;
         }
         else if (s->vert_slot[vid] != CORE_NO_SLOT) {
            s->n_slot_verts++;
         }
         else {
            s->n_ssa_verts++;
         }
      }
      if (cp->est_irs > s->max_part_est_irs)
         s->max_part_est_irs = cp->est_irs;
   }

   // Step 7: Direct dirty-step, per-slot comb change groups & contiguous FF-bank sub-ranges
   const uint32_t nsteps = s->steps.count;
   const uint32_t smw = (nsteps + 63u) / 64u;
   s->step_mask_words = smw;
   s->step_gating_ok  = true;
   s->step_succ       = smw > 0
      ? xcalloc_array((size_t)nsteps * smw, sizeof(uint64_t)) : NULL;
   s->in_dirty_steps  = (smw > 0 && r->inputs.count > 0)
      ? xcalloc_array((size_t)r->inputs.count * smw, sizeof(uint64_t)) : NULL;
   for (unsigned ai = 0; ai < s->astars.count; ai++)
      s->astars.items[ai].dirty_steps_off = sched_alloc_smask(s);
   for (unsigned b = 0; b < s->ff_banks.count; b++)
      s->ff_banks.items[b].dirty_steps_off = sched_alloc_smask(s);
   for (unsigned m = 0; m < s->mw_banks.count; m++)
      s->mw_banks.items[m].dirty_steps_off = sched_alloc_smask(s);
   for (unsigned a = 0; a < s->arst_banks.count; a++)
      s->arst_banks.items[a].dirty_steps_off = sched_alloc_smask(s);
   s->n_in_cons      = r->inputs.count;
   s->n_step_cons    = nsteps;
   s->n_ff_cons      = s->ff_banks.count;
   s->in_cons_ff     = xcalloc_array(MAX(1u, r->inputs.count), sizeof(core_u32_list_t));
   s->in_cons_mw     = xcalloc_array(MAX(1u, r->inputs.count), sizeof(core_u32_list_t));
   s->step_cons_ff   = xcalloc_array(MAX(1u, nsteps), sizeof(core_u32_list_t));
   s->step_cons_mw   = xcalloc_array(MAX(1u, nsteps), sizeof(core_u32_list_t));
   s->ff_cons_ff     = xcalloc_array(MAX(1u, s->ff_banks.count), sizeof(core_u32_list_t));
   s->ff_cons_mw     = xcalloc_array(MAX(1u, s->ff_banks.count), sizeof(core_u32_list_t));
   s->out_prod_kind  = xcalloc_array(MAX(1u, r->outputs.count), sizeof(uint8_t));
   s->out_prod_idx   = xcalloc_array(MAX(1u, r->outputs.count), sizeof(uint32_t));
   s->mat_prod_kind  = xcalloc_array(MAX(1u, r->mat_nets.count), sizeof(uint8_t));
   s->mat_prod_idx   = xcalloc_array(MAX(1u, r->mat_nets.count), sizeof(uint32_t));

   int32_t *step_of_comb LOCAL = xmalloc_array(MAX(1u, s->comb_parts.count),
                                               sizeof(int32_t));
   int32_t *step_of_latch LOCAL = xmalloc_array(MAX(1u, s->latch_steps.count),
                                                sizeof(int32_t));
   for (uint32_t i = 0; i < s->comb_parts.count; i++)
      step_of_comb[i] = -1;
   for (uint32_t i = 0; i < s->latch_steps.count; i++)
      step_of_latch[i] = -1;
   for (uint32_t si = 0; si < nsteps; si++) {
      const core_step_t st = s->steps.items[si];
      if (st.kind == CORE_STEP_LATCH)
         step_of_latch[st.idx] = (int32_t)si;
      else
         step_of_comb[st.idx] = (int32_t)si;
   }

   int32_t *ff_bank_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *ff_id_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *latch_step_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *comb_part_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *in_head_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *astar_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *sva_hist_of_net LOCAL = xmalloc_array(MAX(1u, nnets), sizeof(int32_t));
   int32_t *in_next_same LOCAL = xmalloc_array(MAX(1u, r->inputs.count),
                                               sizeof(int32_t));
   for (uint32_t i = 0; i < nnets; i++) {
      ff_bank_of_net[i] = -1;
      ff_id_of_net[i] = -1;
      latch_step_of_net[i] = -1;
      comb_part_of_net[i] = -1;
      in_head_of_net[i] = -1;
      astar_of_net[i] = -1;
      sva_hist_of_net[i] = -1;
   }
   for (unsigned ai = 0; ai < s->astars.count; ai++) {
      core_sched_astar_t *sa = &(s->astars.items[ai]);
      sa->unfired_slot = s->net_slot[sa->unfired_nid];
      astar_of_net[sa->unfired_nid] = (int32_t)ai;
   }
   for (unsigned hi = 0; hi < r->sva_hists.count; hi++) {
      const core_sva_hist_t *sh = &(r->sva_hists.items[hi]);
      core_sched_sva_hist_t ssh = {
         .sva_idx         = sh->sva_idx,
         .depth           = sh->depth,
         .width           = sh->width,
         .out_slot        = sh->out_nid >= 0 ? s->net_slot[sh->out_nid] : CORE_NO_SLOT,
         .out_x_bit       = CORE_NO_SLOT,
         .arg_slot        = CORE_NO_SLOT,
         .gate_slot       = CORE_NO_SLOT,
         .has_gate        = (sh->gate_v >= 0),
         .dirty_steps_off = sched_alloc_smask(s),
      };
      APUSH(s->sva_hists, ssh);
      if (sh->out_nid >= 0)
         sva_hist_of_net[sh->out_nid] = (int32_t)hi;
   }
   for (unsigned i = 0; i < r->inputs.count; i++) {
      const int32_t nid = r->inputs.items[i];
      in_next_same[i] = in_head_of_net[nid];
      in_head_of_net[nid] = (int32_t)i;
   }
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      const core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      for (unsigned i = 0; i < bk->ff_ids.count; i++) {
         const int32_t fi = bk->ff_ids.items[i];
         const int32_t nid = r->ffs.items[fi].net_id;
         ff_bank_of_net[nid] = (int32_t)b;
         ff_id_of_net[nid] = fi;
      }
   }
   for (unsigned l = 0; l < s->latch_steps.count; l++) {
      const core_latch_step_t *ls = &(s->latch_steps.items[l]);
      for (unsigned i = 0; i < ls->latch_ids.count; i++)
         latch_step_of_net[r->latches.items[ls->latch_ids.items[i]].net_id] = (int32_t)l;
   }
   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      const core_comb_part_t *cp = &(s->comb_parts.items[p]);
      for (unsigned i = 0; i < cp->out_nets.count; i++)
         comb_part_of_net[cp->out_nets.items[i]] = (int32_t)p;
   }

   slot_cons_item_t *ff_items LOCAL = xcalloc_array(MAX(1u, r->ffs.count),
                                                    sizeof(slot_cons_item_t));
   uint64_t *ff_succ_pool LOCAL = (smw > 0 && r->ffs.count > 0)
      ? xcalloc_array((size_t)r->ffs.count * smw, sizeof(uint64_t)) : NULL;
   for (unsigned fi = 0; fi < r->ffs.count; fi++)
      ff_items[fi].succ_off = smw > 0 ? fi * smw : UINT32_MAX;

   // Build per-written-slot consumer table for acyclic comb partitions
   int32_t *slot_to_item LOCAL = xmalloc_array(MAX(1u, s->n_state_words),
                                               sizeof(int32_t));
   for (uint32_t i = 0; i < MAX(1u, s->n_state_words); i++)
      slot_to_item[i] = -1;
   A(slot_cons_item_t) slot_items = AINIT;
   uint32_t *step_item_off LOCAL = xcalloc_array(MAX(1u, nsteps), sizeof(uint32_t));
   uint32_t *step_item_cnt LOCAL = xcalloc_array(MAX(1u, nsteps), sizeof(uint32_t));

   if (s->step_gating_ok) {
      for (uint32_t si = 0; si < nsteps; si++) {
         step_item_off[si] = slot_items.count;
         const core_step_t st = s->steps.items[si];
         if (st.kind != CORE_STEP_COMB)
            continue;
         const core_comb_part_t *cp = &(s->comb_parts.items[st.idx]);
         if (cp->is_scc)
            continue;
         for (unsigned i = 0; i < cp->verts.count; i++) {
            const int32_t vid = cp->verts.items[i];
            const uint32_t vslot = s->vert_slot[vid];
            if (vslot == CORE_NO_SLOT || r->verts.items[vid].op == CORE_OP_NET_RD)
               continue;
            if (slot_to_item[vslot] >= 0) {
               assert(slot_items.items[slot_to_item[vslot]].step_idx == si);
               continue;
            }
            const uint32_t nw = core_nwords(r->verts.items[vid].width);
            const int32_t iid = (int32_t)slot_items.count;
            slot_cons_item_t it = {
               .step_idx = si,
               .slot     = vslot,
               .nwords   = nw,
               .succ_off = smw > 0 ? (uint32_t)iid * smw : UINT32_MAX,
            };
            APUSH(slot_items, it);
            for (uint32_t w = 0; w < nw; w++)
               slot_to_item[vslot + w] = iid;
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t nid = cp->out_nets.items[i];
            const uint32_t nslot = s->net_slot[nid];
            if (nslot == CORE_NO_SLOT)
               continue;
            if (slot_to_item[nslot] >= 0) {
               assert(slot_items.items[slot_to_item[nslot]].step_idx == si);
               continue;
            }
            const uint32_t nw = core_nwords(r->nets.items[nid].width);
            const int32_t iid = (int32_t)slot_items.count;
            slot_cons_item_t it = {
               .step_idx = si,
               .slot     = nslot,
               .nwords   = nw,
               .succ_off = smw > 0 ? (uint32_t)iid * smw : UINT32_MAX,
            };
            APUSH(slot_items, it);
            for (uint32_t w = 0; w < nw; w++)
               slot_to_item[nslot + w] = iid;
         }
         step_item_cnt[si] = slot_items.count - step_item_off[si];
      }
   }

   uint64_t *slot_succ_pool LOCAL = (smw > 0 && slot_items.count > 0)
      ? xcalloc_array((size_t)slot_items.count * smw, sizeof(uint64_t)) : NULL;

   if (s->step_gating_ok && nsteps > 0) {
      uint64_t *mem_direct LOCAL =
         xcalloc_array((size_t)MAX(1u, nmems) * smw, sizeof(uint64_t));

#define RECORD_NET_CONS(nid_expr, cstep) do { \
   const int32_t _nid = (nid_expr); \
   if (_nid >= 0) { \
      for (int32_t _ii = in_head_of_net[_nid]; _ii >= 0; _ii = in_next_same[_ii]) \
         core_smask_set(s->in_dirty_steps + (size_t)_ii * smw, (cstep), smw); \
      if (astar_of_net[_nid] >= 0) \
         core_smask_set(s->smask_pool.items + s->astars.items[astar_of_net[_nid]].dirty_steps_off, (cstep), smw); \
      if (sva_hist_of_net[_nid] >= 0 && s->sva_hists.items[sva_hist_of_net[_nid]].dirty_steps_off != UINT32_MAX) \
         core_smask_set(s->smask_pool.items + s->sva_hists.items[sva_hist_of_net[_nid]].dirty_steps_off, (cstep), smw); \
      if (ff_bank_of_net[_nid] >= 0) { \
         core_smask_set(s->smask_pool.items + s->ff_banks.items[ff_bank_of_net[_nid]].dirty_steps_off, (cstep), smw); \
         if (ff_id_of_net[_nid] >= 0) \
            core_smask_set(ff_succ_pool + ff_items[ff_id_of_net[_nid]].succ_off, (cstep), smw); \
      } \
      if (latch_step_of_net[_nid] >= 0) { \
         const int32_t _u = step_of_latch[latch_step_of_net[_nid]]; \
         if (_u >= 0 && (uint32_t)_u != (cstep)) \
            core_smask_set(s->step_succ + (size_t)_u * smw, (cstep), smw); \
      } \
      if (comb_part_of_net[_nid] >= 0) { \
         const int32_t _u = step_of_comb[comb_part_of_net[_nid]]; \
         if (_u >= 0 && (uint32_t)_u != (cstep)) { \
            core_smask_set(s->step_succ + (size_t)_u * smw, (cstep), smw); \
            const uint32_t _sl = s->net_slot[_nid]; \
            if (_sl != CORE_NO_SLOT && slot_to_item[_sl] >= 0) \
               core_smask_set(slot_succ_pool + slot_items.items[slot_to_item[_sl]].succ_off, (cstep), smw); \
         } \
      } \
   } \
} while (0)

#define RECORD_VERT_CONS(vid_expr, cstep, cur_cp) do { \
   const int32_t _rv = resolve_comb_vert(r, s, (vid_expr)); \
   if (_rv >= 0) { \
      const core_vert_t *_v = &(r->verts.items[_rv]); \
      if (_v->op == CORE_OP_NET_RD && _v->a >= 0) { \
         RECORD_NET_CONS(_v->a, (cstep)); \
      } \
      else if (_v->op == CORE_OP_LATCH && _v->aux_id >= 0) { \
         RECORD_NET_CONS(r->latches.items[_v->aux_id].net_id, (cstep)); \
      } \
      else if (_v->op != CORE_OP_CONST && s->vert_part[_rv] >= 0 \
               && s->vert_part[_rv] != (cur_cp)) { \
         const int32_t _u = step_of_comb[s->vert_part[_rv]]; \
         if (_u >= 0 && (uint32_t)_u != (cstep)) { \
            core_smask_set(s->step_succ + (size_t)_u * smw, (cstep), smw); \
            const uint32_t _sl = s->vert_slot[_rv]; \
            if (_sl != CORE_NO_SLOT && slot_to_item[_sl] >= 0) \
               core_smask_set(slot_succ_pool + slot_items.items[slot_to_item[_sl]].succ_off, (cstep), smw); \
         } \
      } \
   } \
} while (0)

      i32_list_t sdeps = AINIT;
      for (uint32_t si = 0; si < nsteps; si++) {
         const core_step_t st = s->steps.items[si];
         if (st.kind == CORE_STEP_LATCH) {
            const core_latch_step_t *ls = &(s->latch_steps.items[st.idx]);
            for (unsigned i = 0; i < ls->latch_ids.count; i++) {
               const core_latch_t *lt = &(r->latches.items[ls->latch_ids.items[i]]);
               RECORD_VERT_CONS(lt->en_v, si, -1);
               RECORD_VERT_CONS(lt->d_v, si, -1);
            }
         }
         else {
            const core_comb_part_t *cp = &(s->comb_parts.items[st.idx]);
            const int32_t cur_cp = (int32_t)cp->id;
            for (unsigned i = 0; i < cp->verts.count; i++) {
               const int32_t vid = cp->verts.items[i];
               const core_vert_t *v = &(r->verts.items[vid]);
               if (v->op == CORE_OP_NET_RD && v->a >= 0) {
                  RECORD_NET_CONS(v->a, si);
                  continue;
               }
               if (v->op == CORE_OP_MEM_RD && v->a >= 0) {
                  const uint32_t mi = s->mem_idx_of_net[v->a];
                  if (mi != CORE_NO_SLOT)
                     core_smask_set(mem_direct + (size_t)mi * smw, si, smw);
               }
               sdeps.count = 0;
               collect_vert_deps(r, latch_of_net, latch_self_read, vid, &sdeps);
               for (unsigned k = 0; k < sdeps.count; k++)
                  RECORD_VERT_CONS(sdeps.items[k], si, cur_cp);
            }
            for (unsigned i = 0; i < cp->out_nets.count; i++) {
               const int32_t drv = r->nets.items[cp->out_nets.items[i]].driver_v;
               RECORD_VERT_CONS(drv, si, cur_cp);
            }
         }
      }
      ACLEAR(sdeps);
#undef RECORD_NET_CONS
#undef RECORD_VERT_CONS

      for (unsigned m = 0; m < s->mw_banks.count; m++) {
         core_memwr_bank_t *mb = &(s->mw_banks.items[m]);
         for (unsigned i = 0; i < mb->memwr_ids.count; i++) {
            const core_memwr_t *mw = &(r->memwrs.items[mb->memwr_ids.items[i]]);
            const uint32_t mi = s->mem_idx_of_net[mw->mem_id];
            if (mi != CORE_NO_SLOT)
               core_smask_or(s->smask_pool.items + mb->dirty_steps_off,
                             mem_direct + (size_t)mi * smw, smw);
         }
      }

      for (unsigned a = 0; a < s->arst_banks.count; a++) {
         core_arst_bank_t *ab = &(s->arst_banks.items[a]);
         for (unsigned i = 0; i < ab->ff_ids.count; i++) {
            const int32_t nid = r->ffs.items[ab->ff_ids.items[i]].net_id;
            const int32_t bkid = ff_bank_of_net[nid];
            if (bkid >= 0)
               core_smask_or(s->smask_pool.items + ab->dirty_steps_off,
                             s->smask_pool.items + s->ff_banks.items[bkid].dirty_steps_off,
                             smw);
         }
      }
   }

   // Record direct FF-bank and memwr-bank consumers of every input, step, and FF bank
#define PUSH_UNIQ_BANK(list_expr, bank_id) do { \
   core_u32_list_t *_lst = &(list_expr); \
   const uint32_t _bid = (bank_id); \
   if (_lst->count == 0 || _lst->items[_lst->count - 1] != _bid) \
      APUSH(*_lst, _bid); \
} while (0)

#define RECORD_BANK_NET(nid_expr, in_arr, step_arr, ff_arr, item_field, bank_id) do { \
   const int32_t _nid = (nid_expr); \
   if (_nid >= 0) { \
      for (int32_t _ii = in_head_of_net[_nid]; _ii >= 0; _ii = in_next_same[_ii]) \
         PUSH_UNIQ_BANK((in_arr)[_ii], (bank_id)); \
      if (astar_of_net[_nid] >= 0) \
         PUSH_UNIQ_BANK(s->astars.items[astar_of_net[_nid]].item_field, (bank_id)); \
      if (ff_bank_of_net[_nid] >= 0) { \
         PUSH_UNIQ_BANK((ff_arr)[ff_bank_of_net[_nid]], (bank_id)); \
         if (ff_id_of_net[_nid] >= 0) \
            PUSH_UNIQ_BANK(ff_items[ff_id_of_net[_nid]].item_field, (bank_id)); \
      } \
      if (latch_step_of_net[_nid] >= 0) { \
         const int32_t _u = step_of_latch[latch_step_of_net[_nid]]; \
         if (_u >= 0) \
            PUSH_UNIQ_BANK((step_arr)[_u], (bank_id)); \
      } \
      if (comb_part_of_net[_nid] >= 0) { \
         const int32_t _u = step_of_comb[comb_part_of_net[_nid]]; \
         if (_u >= 0) \
            PUSH_UNIQ_BANK((step_arr)[_u], (bank_id)); \
         const uint32_t _sl = s->net_slot[_nid]; \
         if (_sl != CORE_NO_SLOT && slot_to_item[_sl] >= 0) \
            PUSH_UNIQ_BANK(slot_items.items[slot_to_item[_sl]].item_field, (bank_id)); \
      } \
   } \
} while (0)

#define RECORD_BANK_VERT(vid_expr, in_arr, step_arr, ff_arr, item_field, bank_id) do { \
   const int32_t _rv = resolve_comb_vert(r, s, (vid_expr)); \
   if (_rv >= 0) { \
      const core_vert_t *_v = &(r->verts.items[_rv]); \
      if (_v->op == CORE_OP_NET_RD && _v->a >= 0) { \
         RECORD_BANK_NET(_v->a, in_arr, step_arr, ff_arr, item_field, bank_id); \
      } \
      else if (_v->op == CORE_OP_LATCH && _v->aux_id >= 0) { \
         RECORD_BANK_NET(r->latches.items[_v->aux_id].net_id, \
                         in_arr, step_arr, ff_arr, item_field, bank_id); \
      } \
      else if (_v->op != CORE_OP_CONST && s->vert_part[_rv] >= 0) { \
         const int32_t _u = step_of_comb[s->vert_part[_rv]]; \
         if (_u >= 0) \
            PUSH_UNIQ_BANK((step_arr)[_u], (bank_id)); \
         const uint32_t _sl = s->vert_slot[_rv]; \
         if (_sl != CORE_NO_SLOT && slot_to_item[_sl] >= 0) \
            PUSH_UNIQ_BANK(slot_items.items[slot_to_item[_sl]].item_field, (bank_id)); \
      } \
   } \
} while (0)

   for (uint32_t b = 0; b < s->ff_banks.count; b++) {
      const core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      for (unsigned i = 0; i < bk->ff_ids.count; i++) {
         const core_ff_t *ff = &(r->ffs.items[bk->ff_ids.items[i]]);
         RECORD_BANK_VERT(ff->d_v, s->in_cons_ff, s->step_cons_ff, s->ff_cons_ff, cons_ff, b);
         if (ff->en_v >= 0)
            RECORD_BANK_VERT(ff->en_v, s->in_cons_ff, s->step_cons_ff, s->ff_cons_ff, cons_ff, b);
         if (ff->rst_net >= 0)
            RECORD_BANK_NET(ff->rst_net, s->in_cons_ff, s->step_cons_ff, s->ff_cons_ff, cons_ff, b);
         if (ff->rst_val_v >= 0)
            RECORD_BANK_VERT(ff->rst_val_v, s->in_cons_ff, s->step_cons_ff, s->ff_cons_ff, cons_ff, b);
      }
   }

   for (uint32_t m = 0; m < s->mw_banks.count; m++) {
      const core_memwr_bank_t *mb = &(s->mw_banks.items[m]);
      for (unsigned i = 0; i < mb->memwr_ids.count; i++) {
         const core_memwr_t *mw = &(r->memwrs.items[mb->memwr_ids.items[i]]);
         if (mw->en_v >= 0)
            RECORD_BANK_VERT(mw->en_v, s->in_cons_mw, s->step_cons_mw, s->ff_cons_mw, cons_mw, m);
         RECORD_BANK_VERT(mw->addr_v, s->in_cons_mw, s->step_cons_mw, s->ff_cons_mw, cons_mw, m);
         RECORD_BANK_VERT(mw->data_v, s->in_cons_mw, s->step_cons_mw, s->ff_cons_mw, cons_mw, m);
      }
   }
#undef PUSH_UNIQ_BANK
#undef RECORD_BANK_NET
#undef RECORD_BANK_VERT

   // Classify producer of every output and materialised net for selective publish
#define CLASSIFY_NET_PROD(nid_expr, out_kind, out_idx) do { \
   const int32_t _nid = (nid_expr); \
   const core_net_t *_net = &(r->nets.items[_nid]); \
   if (in_head_of_net[_nid] >= 0) { \
      if (in_next_same[in_head_of_net[_nid]] < 0) { \
         (out_kind) = CORE_PROD_INPUT; \
         (out_idx)  = (uint32_t)in_head_of_net[_nid]; \
      } \
      else { \
         (out_kind) = CORE_PROD_ALWAYS; \
         (out_idx)  = 0; \
      } \
   } \
   else if (ff_bank_of_net[_nid] >= 0) { \
      (out_kind) = CORE_PROD_FF; \
      (out_idx)  = (uint32_t)ff_bank_of_net[_nid]; \
   } \
   else if (latch_step_of_net[_nid] >= 0 && s->step_gating_ok) { \
      (out_kind) = CORE_PROD_STEP; \
      (out_idx)  = (uint32_t)step_of_latch[latch_step_of_net[_nid]]; \
   } \
   else if (comb_part_of_net[_nid] >= 0 && s->step_gating_ok) { \
      (out_kind) = CORE_PROD_STEP; \
      (out_idx)  = (uint32_t)step_of_comb[comb_part_of_net[_nid]]; \
   } \
   else if (!net_is_pure_comb(_net) && !(_net->flags & (CORE_NET_INPUT | CORE_NET_FF | CORE_NET_LATCH))) { \
      (out_kind) = CORE_PROD_CONST; \
      (out_idx)  = 0; \
   } \
   else { \
      (out_kind) = CORE_PROD_ALWAYS; \
      (out_idx)  = 0; \
   } \
} while (0)

   for (unsigned i = 0; i < r->outputs.count; i++)
      CLASSIFY_NET_PROD(r->outputs.items[i], s->out_prod_kind[i], s->out_prod_idx[i]);

   for (unsigned i = 0; i < r->mat_nets.count; i++) {
      const core_mat_t *m = &(r->mat_nets.items[i]);
      const int32_t cur_nid = core_net_find(r, m->raw_nid);
      if (m->is_mem) {
         s->mat_prod_kind[i] = CORE_PROD_MEM;
         s->mat_prod_idx[i]  = s->mem_idx_of_net[cur_nid];
      }
      else if (m->is_scalarised) {
         s->mat_prod_kind[i] = CORE_PROD_ALWAYS;
         s->mat_prod_idx[i]  = 0;
      }
      else {
         CLASSIFY_NET_PROD(cur_nid, s->mat_prod_kind[i], s->mat_prod_idx[i]);
      }
   }
#undef CLASSIFY_NET_PROD

   // Build per-step output-change groups (up to CORE_MAX_CHG_GROUPS per comb part)
   s->slot_chg_grp   = xmalloc_array(MAX(1u, s->n_state_words), sizeof(uint8_t));
   memset(s->slot_chg_grp, UINT8_MAX, MAX(1u, s->n_state_words));
   s->step_chg_off   = xcalloc_array(MAX(1u, nsteps), sizeof(uint32_t));
   s->step_chg_count = xcalloc_array(MAX(1u, nsteps), sizeof(uint32_t));

   uint32_t *step_flags LOCAL = xcalloc_array(MAX(1u, nsteps), sizeof(uint32_t));
   if (s->step_gating_ok) {
      for (unsigned i = 0; i < r->outputs.count; i++) {
         const int32_t nid = r->outputs.items[i];
         const uint32_t sl = s->net_slot[nid];
         if (sl != CORE_NO_SLOT && slot_to_item[sl] >= 0)
            slot_items.items[slot_to_item[sl]].flags |= CORE_CHG_FEEDS_OUT;
         if (ff_id_of_net[nid] >= 0)
            ff_items[ff_id_of_net[nid]].flags |= CORE_CHG_FEEDS_OUT;
         if (s->out_prod_kind[i] == CORE_PROD_STEP)
            step_flags[s->out_prod_idx[i]] |= CORE_CHG_FEEDS_OUT;
      }
      for (unsigned i = 0; i < r->mat_nets.count; i++) {
         const core_mat_t *m = &(r->mat_nets.items[i]);
         if (m->is_mem)
            continue;
         if (m->is_scalarised) {
            for (uint32_t k = 0; k < m->nelems; k++) {
               const int32_t enid = core_net_find(r, m->raw_nid + (int32_t)k);
               const uint32_t sl = s->net_slot[enid];
               if (sl != CORE_NO_SLOT && slot_to_item[sl] >= 0)
                  slot_items.items[slot_to_item[sl]].flags |= CORE_CHG_FEEDS_OUT;
               if (ff_id_of_net[enid] >= 0)
                  ff_items[ff_id_of_net[enid]].flags |= CORE_CHG_FEEDS_OUT;
               if (latch_step_of_net[enid] >= 0)
                  step_flags[step_of_latch[latch_step_of_net[enid]]] |= CORE_CHG_FEEDS_OUT;
               if (comb_part_of_net[enid] >= 0)
                  step_flags[step_of_comb[comb_part_of_net[enid]]] |= CORE_CHG_FEEDS_OUT;
            }
         }
         else {
            const int32_t cur_nid = core_net_find(r, m->raw_nid);
            const uint32_t sl = s->net_slot[cur_nid];
            if (sl != CORE_NO_SLOT && slot_to_item[sl] >= 0)
               slot_items.items[slot_to_item[sl]].flags |= CORE_CHG_FEEDS_OUT;
            if (ff_id_of_net[cur_nid] >= 0)
               ff_items[ff_id_of_net[cur_nid]].flags |= CORE_CHG_FEEDS_OUT;
            if (s->mat_prod_kind[i] == CORE_PROD_STEP)
               step_flags[s->mat_prod_idx[i]] |= CORE_CHG_FEEDS_OUT;
         }
      }
      for (unsigned d = 0; d < s->clk_domains.count; d++) {
         const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
         if (!cd->is_derived)
            continue;
         const uint32_t nsl = s->net_slot[cd->clk_net];
         if (nsl != CORE_NO_SLOT) {
            const uint32_t wsl = nsl + (cd->clk_bit >> 6);
            if (wsl < s->n_state_words && slot_to_item[wsl] >= 0)
               slot_items.items[slot_to_item[wsl]].flags |= CORE_CHG_FEEDS_DCLK;
         }
         if (ff_id_of_net[cd->clk_net] >= 0)
            ff_items[ff_id_of_net[cd->clk_net]].flags |= CORE_CHG_FEEDS_DCLK;
         if (latch_step_of_net[cd->clk_net] >= 0)
            step_flags[step_of_latch[latch_step_of_net[cd->clk_net]]] |= CORE_CHG_FEEDS_DCLK;
         if (comb_part_of_net[cd->clk_net] >= 0)
            step_flags[step_of_comb[comb_part_of_net[cd->clk_net]]] |= CORE_CHG_FEEDS_DCLK;
      }
      for (unsigned d = 0; d < s->arst_domains.count; d++) {
         const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
         if (!ad->is_derived)
            continue;
         const uint32_t nsl = s->net_slot[ad->rst_net];
         if (nsl != CORE_NO_SLOT) {
            const uint32_t wsl = nsl + (ad->rst_bit >> 6);
            if (wsl < s->n_state_words && slot_to_item[wsl] >= 0)
               slot_items.items[slot_to_item[wsl]].flags |= CORE_CHG_FEEDS_DARST;
         }
         if (ff_id_of_net[ad->rst_net] >= 0)
            ff_items[ff_id_of_net[ad->rst_net]].flags |= CORE_CHG_FEEDS_DARST;
         if (latch_step_of_net[ad->rst_net] >= 0)
            step_flags[step_of_latch[latch_step_of_net[ad->rst_net]]] |= CORE_CHG_FEEDS_DARST;
         if (comb_part_of_net[ad->rst_net] >= 0)
            step_flags[step_of_comb[comb_part_of_net[ad->rst_net]]] |= CORE_CHG_FEEDS_DARST;
      }
   }

   A(chg_sig_t) sigs = AINIT;
   A(uint32_t) item_sig = AINIT;
   for (uint32_t si = 0; si < nsteps; si++) {
      const core_step_t st = s->steps.items[si];
      s->step_chg_off[si] = s->chg_groups.count;

      if (s->step_gating_ok && st.kind == CORE_STEP_COMB
          && !s->comb_parts.items[st.idx].is_scc) {
         core_comb_part_t *cp = &(s->comb_parts.items[st.idx]);
         const uint32_t off = step_item_off[si];
         const uint32_t cnt = step_item_cnt[si];

         sigs.count = 0;
         item_sig.count = 0;
         ARESERVE(item_sig, cnt);

         for (uint32_t k = 0; k < cnt; k++) {
            slot_cons_item_t *it = &(slot_items.items[off + k]);
            const bool any_succ = (smw > 0 && it->succ_off != UINT32_MAX
                                   && core_smask_any(slot_succ_pool + it->succ_off, smw));
            if (!any_succ && it->cons_ff.count == 0
                && it->cons_mw.count == 0 && it->flags == 0) {
               APUSH(item_sig, UINT32_MAX);
               continue;
            }
            const uint64_t h = hash_slot_cons(it, slot_succ_pool, smw);
            uint32_t found = UINT32_MAX;
            for (uint32_t u = 0; u < sigs.count; u++) {
               if (sigs.items[u].hash == h
                   && slot_cons_equal(it, &(slot_items.items[sigs.items[u].rep_item]),
                                      slot_succ_pool, smw)) {
                  found = u;
                  break;
               }
            }
            if (found == UINT32_MAX) {
               found = sigs.count;
               chg_sig_t sg = {
                  .rep_item = off + k,
                  .hash     = h,
                  .sort_key = slot_cons_sort_key(it, slot_succ_pool, smw),
               };
               APUSH(sigs, sg);
            }
            APUSH(item_sig, found);
         }

         const uint32_t n_uniq = sigs.count;
         if (n_uniq == 0) {
            cp->n_chg_groups = 0;
            s->step_chg_count[si] = 0;
            continue;
         }

         uint32_t *sig_to_grp LOCAL = xmalloc_array(n_uniq, sizeof(uint32_t));
         uint32_t ng = n_uniq;
         if (n_uniq <= CORE_MAX_CHG_GROUPS) {
            for (uint32_t u = 0; u < n_uniq; u++)
               sig_to_grp[u] = u;
         }
         else {
            ng = CORE_MAX_CHG_GROUPS;
            chg_sig_t *sorted LOCAL = xmalloc_array(n_uniq, sizeof(chg_sig_t));
            for (uint32_t u = 0; u < n_uniq; u++) {
               sorted[u] = sigs.items[u];
               sorted[u].rep_item = u;   // temporarily store original sig idx
            }
            qsort(sorted, n_uniq, sizeof(chg_sig_t), cmp_chg_sig);
            for (uint32_t pos = 0; pos < n_uniq; pos++) {
               const uint32_t orig_u = sorted[pos].rep_item;
               sig_to_grp[orig_u] = (pos * CORE_MAX_CHG_GROUPS) / n_uniq;
            }
         }

         const uint32_t grp_base = s->chg_groups.count;
         for (uint32_t g = 0; g < ng; g++) {
            core_chg_group_t cg = {
               .succ_off = sched_alloc_smask(s),
            };
            APUSH(s->chg_groups, cg);
         }

         for (uint32_t k = 0; k < cnt; k++) {
            const uint32_t u = item_sig.items[k];
            if (u == UINT32_MAX)
               continue;
            const uint32_t g = sig_to_grp[u];
            const slot_cons_item_t *it = &(slot_items.items[off + k]);
            for (uint32_t w = 0; w < it->nwords; w++)
               s->slot_chg_grp[it->slot + w] = (uint8_t)g;
            core_chg_group_t *cg = &(s->chg_groups.items[grp_base + g]);
            if (smw > 0 && cg->succ_off != UINT32_MAX && it->succ_off != UINT32_MAX)
               core_smask_or(s->smask_pool.items + cg->succ_off,
                             slot_succ_pool + it->succ_off, smw);
            cg->flags |= it->flags;
            for (unsigned j = 0; j < it->cons_ff.count; j++)
               APUSH(cg->cons_ff, it->cons_ff.items[j]);
            for (unsigned j = 0; j < it->cons_mw.count; j++)
               APUSH(cg->cons_mw, it->cons_mw.items[j]);
         }
         for (uint32_t g = 0; g < ng; g++) {
            core_chg_group_t *cg = &(s->chg_groups.items[grp_base + g]);
            sort_dedup_u32_list(&(cg->cons_ff));
            sort_dedup_u32_list(&(cg->cons_mw));
         }
         cp->n_chg_groups = ng;
         s->step_chg_count[si] = ng;
      }
      else {
         core_chg_group_t cg = {
            .succ_off = sched_alloc_smask(s),
         };
         if (s->step_gating_ok) {
            if (smw > 0 && cg.succ_off != UINT32_MAX)
               memcpy(s->smask_pool.items + cg.succ_off,
                      s->step_succ + (size_t)si * smw,
                      (size_t)smw * sizeof(uint64_t));
            cg.flags = step_flags[si];
         }
         else {
            cg.flags = CORE_CHG_FEEDS_OUT | CORE_CHG_FEEDS_DCLK | CORE_CHG_FEEDS_DARST;
         }
         for (unsigned j = 0; j < s->step_cons_ff[si].count; j++)
            APUSH(cg.cons_ff, s->step_cons_ff[si].items[j]);
         for (unsigned j = 0; j < s->step_cons_mw[si].count; j++)
            APUSH(cg.cons_mw, s->step_cons_mw[si].items[j]);
         APUSH(s->chg_groups, cg);
         s->step_chg_count[si] = 1;
         if (st.kind != CORE_STEP_LATCH)
            s->comb_parts.items[st.idx].n_chg_groups = 0;
      }
   }
   ACLEAR(sigs);
   ACLEAR(item_sig);
   for (unsigned i = 0; i < slot_items.count; i++) {
      ACLEAR(slot_items.items[i].cons_ff);
      ACLEAR(slot_items.items[i].cons_mw);
   }
   ACLEAR(slot_items);

   // Sort each FF bank's FFs by consumer signature, reassign contiguous slots,
   // and partition into <= CORE_MAX_FF_SUBS contiguous sub-ranges for commit.
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      bk->sub_off = s->ff_subs.count;
      const uint32_t nffs = bk->ff_ids.count;
      if (nffs == 0) {
         bk->sub_count = 0;
         continue;
      }
      if (!s->step_gating_ok) {
         core_ff_sub_t sub = {
            .rel_off         = 0,
            .nwords          = bk->nwords,
            .dirty_steps_off = UINT32_MAX,
            .flags           = CORE_CHG_FEEDS_OUT | CORE_CHG_FEEDS_DCLK | CORE_CHG_FEEDS_DARST,
         };
         for (unsigned j = 0; j < s->ff_cons_ff[b].count; j++)
            APUSH(sub.cons_ff, s->ff_cons_ff[b].items[j]);
         for (unsigned j = 0; j < s->ff_cons_mw[b].count; j++)
            APUSH(sub.cons_mw, s->ff_cons_mw[b].items[j]);
         APUSH(s->ff_subs, sub);
         bk->sub_count = 1;
         continue;
      }

      chg_sig_t *fs LOCAL = xmalloc_array(nffs, sizeof(chg_sig_t));
      for (uint32_t i = 0; i < nffs; i++) {
         const uint32_t fi = (uint32_t)bk->ff_ids.items[i];
         fs[i].rep_item = fi;
         fs[i].hash     = hash_slot_cons(&ff_items[fi], ff_succ_pool, smw);
         fs[i].sort_key = slot_cons_sort_key(&ff_items[fi], ff_succ_pool, smw);
      }
      qsort(fs, nffs, sizeof(chg_sig_t), cmp_chg_sig);

      uint32_t cur_sl = bk->state_off;
      for (uint32_t i = 0; i < nffs; i++) {
         const int32_t fi = (int32_t)fs[i].rep_item;
         bk->ff_ids.items[i] = fi;
         const int32_t nid = r->ffs.items[fi].net_id;
         s->net_slot[nid] = cur_sl;
         cur_sl += core_nwords(r->nets.items[nid].width);
      }
      assert(cur_sl == bk->state_off + bk->nwords);

      // Identify contiguous runs of identical consumer signatures
      uint32_t *run_start LOCAL = xmalloc_array(nffs, sizeof(uint32_t));
      uint32_t *run_end LOCAL = xmalloc_array(nffs, sizeof(uint32_t));
      uint32_t *run_rel LOCAL = xmalloc_array(nffs, sizeof(uint32_t));
      uint32_t *run_nw LOCAL = xmalloc_array(nffs, sizeof(uint32_t));
      uint32_t n_runs = 0;
      uint32_t rel = 0;
      uint32_t i = 0;
      while (i < nffs) {
         const uint32_t fi0 = (uint32_t)bk->ff_ids.items[i];
         const uint64_t h0 = fs[i].hash;
         run_start[n_runs] = i;
         run_rel[n_runs] = rel;
         uint32_t nw_acc = core_nwords(r->nets.items[r->ffs.items[fi0].net_id].width);
         i++;
         while (i < nffs && fs[i].hash == h0
                && slot_cons_equal(&ff_items[fi0], &ff_items[bk->ff_ids.items[i]],
                                   ff_succ_pool, smw)) {
            nw_acc += core_nwords(r->nets.items[r->ffs.items[bk->ff_ids.items[i]].net_id].width);
            i++;
         }
         run_end[n_runs] = i;
         run_nw[n_runs] = nw_acc;
         rel += nw_acc;
         n_runs++;
      }
      assert(rel == bk->nwords);

      const uint32_t n_subs = MIN(n_runs, (uint32_t)CORE_MAX_FF_SUBS);
      for (uint32_t si = 0; si < n_subs; si++) {
         const uint32_t r0 = (si * n_runs) / n_subs;
         const uint32_t r1 = ((si + 1u) * n_runs) / n_subs;
         core_ff_sub_t sub = {
            .rel_off         = run_rel[r0],
            .nwords          = 0,
            .dirty_steps_off = sched_alloc_smask(s),
         };
         for (uint32_t ri = r0; ri < r1; ri++) {
            sub.nwords += run_nw[ri];
            const slot_cons_item_t *it = &ff_items[bk->ff_ids.items[run_start[ri]]];
            if (smw > 0 && sub.dirty_steps_off != UINT32_MAX
                && it->succ_off != UINT32_MAX)
               core_smask_or(s->smask_pool.items + sub.dirty_steps_off,
                             ff_succ_pool + it->succ_off, smw);
            sub.flags |= it->flags;
            for (unsigned j = 0; j < it->cons_ff.count; j++)
               APUSH(sub.cons_ff, it->cons_ff.items[j]);
            for (unsigned j = 0; j < it->cons_mw.count; j++)
               APUSH(sub.cons_mw, it->cons_mw.items[j]);
         }
         sort_dedup_u32_list(&(sub.cons_ff));
         sort_dedup_u32_list(&(sub.cons_mw));
         APUSH(s->ff_subs, sub);
      }
      bk->sub_count = n_subs;
   }

   for (unsigned i = 0; i < r->ffs.count; i++) {
      ACLEAR(ff_items[i].cons_ff);
      ACLEAR(ff_items[i].cons_mw);
   }

   // Step 8: Assign compact has_x bit indices & compute dep_mask / exact rd_slots
   // (runs AFTER FF bank reordering so rd_slots capture final net_slot layout!)
   s->undriven_x_bit = alloc_x_bit(s);

   // Inputs (1 bit each if <= 32 or VHDL region to avoid aliasing weak 9-state
   // unused ports onto live CPU/bus inputs; else bucket into 32 bits)
   if (r->inputs.count <= 32 || (r->flags & CORE_REG_VHDL) != 0) {
      for (unsigned i = 0; i < r->inputs.count; i++)
         s->net_x_bit[r->inputs.items[i]] = alloc_x_bit(s);
   }
   else {
      uint32_t ibits[32];
      for (unsigned k = 0; k < 32; k++)
         ibits[k] = alloc_x_bit(s);
      for (unsigned i = 0; i < r->inputs.count; i++)
         s->net_x_bit[r->inputs.items[i]] = ibits[i & 31u];
   }

   // FF banks
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      bk->x_bit = alloc_x_bit(s);
      for (unsigned i = 0; i < bk->ff_ids.count; i++)
         s->net_x_bit[r->ffs.items[bk->ff_ids.items[i]].net_id] = bk->x_bit;
   }

   // Latch steps
   for (unsigned l = 0; l < s->latch_steps.count; l++) {
      core_latch_step_t *ls = &(s->latch_steps.items[l]);
      ls->x_bit = alloc_x_bit(s);
      for (unsigned i = 0; i < ls->latch_ids.count; i++)
         s->net_x_bit[r->latches.items[ls->latch_ids.items[i]].net_id] = ls->x_bit;
   }

   // Comb / SCC partitions
   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      core_comb_part_t *cp = &(s->comb_parts.items[p]);
      cp->x_bit = alloc_x_bit(s);
      for (unsigned i = 0; i < cp->verts.count; i++)
         s->vert_x_bit[cp->verts.items[i]] = cp->x_bit;
      for (unsigned i = 0; i < cp->out_nets.count; i++)
         s->net_x_bit[cp->out_nets.items[i]] = cp->x_bit;
   }

   // SVA history output nets (1 x_bit each if <= 32, else bucket into 32 bits)
   if (r->sva_hists.count <= 32) {
      for (unsigned i = 0; i < r->sva_hists.count; i++) {
         const int32_t nid = r->sva_hists.items[i].out_nid;
         if (nid >= 0 && s->net_slot[nid] != CORE_NO_SLOT)
            s->net_x_bit[nid] = alloc_x_bit(s);
      }
   }
   else {
      uint32_t hbits[32];
      for (unsigned k = 0; k < 32; k++)
         hbits[k] = alloc_x_bit(s);
      for (unsigned i = 0; i < r->sva_hists.count; i++) {
         const int32_t nid = r->sva_hists.items[i].out_nid;
         if (nid >= 0 && s->net_slot[nid] != CORE_NO_SLOT)
            s->net_x_bit[nid] = hbits[i & 31u];
      }
   }

   // Remaining undriven slotted nets -> undriven_x_bit
   for (uint32_t nid = 0; nid < nnets; nid++) {
      if (s->net_slot[nid] != CORE_NO_SLOT && s->net_x_bit[nid] == CORE_NO_SLOT)
         s->net_x_bit[nid] = s->undriven_x_bit;
   }

   // Allocate dynamic per-region xmask words for all unit dep_masks
   const uint32_t n_xb_clamped = MIN(s->n_x_bits, (uint32_t)CORE_XMASK_MAX_BITS);
   const uint32_t xmw = (n_xb_clamped + 63u) / 64u;
   s->xmask_words = xmw;
   for (unsigned p = 0; p < s->comb_parts.count; p++)
      s->comb_parts.items[p].dep_mask_off = sched_alloc_xmask(s);
   for (unsigned l = 0; l < s->latch_steps.count; l++)
      s->latch_steps.items[l].dep_mask_off = sched_alloc_xmask(s);
   for (unsigned b = 0; b < s->ff_banks.count; b++)
      s->ff_banks.items[b].dep_mask_off = sched_alloc_xmask(s);
   for (unsigned m = 0; m < s->mw_banks.count; m++)
      s->mw_banks.items[m].dep_mask_off = sched_alloc_xmask(s);
   for (unsigned a = 0; a < s->arst_banks.count; a++)
      s->arst_banks.items[a].dep_mask_off = sched_alloc_xmask(s);

   // Compute dep_mask & exact rd_slots for comb / SCC partitions
   i32_list_t pdeps = AINIT;
   uint8_t *v_strict LOCAL = !r->two_state_mode
      ? xcalloc_array(MAX(1u, nverts), sizeof(uint8_t)) : NULL;
   uint8_t *slot_use LOCAL = !r->two_state_mode
      ? xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint8_t)) : NULL;
   uint8_t *slot_unrst_ff LOCAL = !r->two_state_mode
      ? xcalloc_array(MAX(1u, s->n_state_words), sizeof(uint8_t)) : NULL;
   if (slot_unrst_ff != NULL) {
      for (unsigned i = 0; i < r->ffs.count; i++) {
         const core_ff_t *ff = &(r->ffs.items[i]);
         if (ff->rst_net < 0 && !r->nets.items[ff->net_id].is_two_state) {
            const uint32_t sl = s->net_slot[ff->net_id];
            if (sl != CORE_NO_SLOT)
               slot_unrst_ff[sl] = 1;
         }
      }
   }
   core_u32_list_t touched_slots = AINIT;

   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      core_comb_part_t *cp = &(s->comb_parts.items[p]);
      uint64_t *cp_dm = xmw > 0 ? (s->xmask_pool.items + cp->dep_mask_off) : NULL;
      if (cp->is_scc) {
         core_xmask_set(cp_dm, cp->x_bit, xmw);
         for (unsigned k = 0; k < cp->scc_slots.count; k++) {
            core_rd_slot_t sr = {
               .slot   = (uint32_t)cp->scc_slots.items[k],
               .nwords = 1,
               .x_bit  = clamp_xbit16(cp->x_bit),
            };
            APUSH(cp->rd_slots, sr);
         }
      }

      // For non-SCC 4-state comb partitions, classify external read slots as
      // strict (bit 1) vs guarded (bit 0 only: every path to outputs passes
      // through MUX_IF/TERNARY/CASE_SEL arm or AND/OR).
      // Disabled by default: excluding unreset FFs from dep_mask causes
      // bail_on_bail exponential backoff thrashing (up to skip=2048) on
      // gate-level netlists when an unreset FF carries X.
      const bool do_guard = false;
      if (do_guard) {
         touched_slots.count = 0;
         for (unsigned i = 0; i < cp->verts.count; i++) {
            const int32_t vid = cp->verts.items[i];
            v_strict[vid] = (s->vert_slot[vid] != CORE_NO_SLOT) ? 2u : 0u;
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t drv = resolve_comb_vert(
               r, s, r->nets.items[cp->out_nets.items[i]].driver_v);
            if (drv >= 0 && s->vert_part[drv] == (int32_t)p)
               v_strict[drv] |= 2u;
         }
         for (int i = (int)cp->verts.count - 1; i >= 0; i--) {
            const int32_t vid = cp->verts.items[i];
            const uint8_t st = v_strict[vid];
            if (st == 0)
               continue;
            const core_vert_t *v = &(r->verts.items[vid]);
            if (v->op == CORE_OP_NET_RD && v->a >= 0) {
               const uint32_t sl = s->net_slot[v->a];
               if (sl != CORE_NO_SLOT && !r->nets.items[v->a].is_two_state) {
                  if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                  slot_use[sl] |= st;
               }
               continue;
            }
            if (v->op == CORE_OP_MUX_IF || v->op == CORE_OP_TERNARY) {
               const int32_t ops[3] = { v->a, v->b, v->c };
               const uint8_t fls[3] = { 2u, 1u, 1u };
               for (int k = 0; k < 3; k++) {
                  const int32_t rv = resolve_comb_vert(r, s, ops[k]);
                  if (rv < 0 || r->verts.items[rv].op == CORE_OP_CONST
                      || r->verts.items[rv].is_two_state)
                     continue;
                  if (r->verts.items[rv].op == CORE_OP_NET_RD) {
                     const int32_t rnid = r->verts.items[rv].a;
                     const uint32_t sl = s->net_slot[rnid];
                     if (sl != CORE_NO_SLOT && !r->nets.items[rnid].is_two_state) {
                        if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                        slot_use[sl] |= fls[k];
                     }
                  }
                  else if (s->vert_part[rv] == (int32_t)p) {
                     v_strict[rv] |= fls[k];
                  }
                  else {
                     const uint32_t sl = s->vert_slot[rv];
                     if (sl != CORE_NO_SLOT) {
                        if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                        slot_use[sl] |= fls[k];
                     }
                  }
               }
               continue;
            }
            if (v->op == CORE_OP_AND || v->op == CORE_OP_OR) {
               const int32_t ops[2] = { v->a, v->b };
               for (int k = 0; k < 2; k++) {
                  const int32_t rv = resolve_comb_vert(r, s, ops[k]);
                  if (rv < 0 || r->verts.items[rv].op == CORE_OP_CONST
                      || r->verts.items[rv].is_two_state)
                     continue;
                  if (r->verts.items[rv].op == CORE_OP_NET_RD) {
                     const int32_t rnid = r->verts.items[rv].a;
                     const uint32_t sl = s->net_slot[rnid];
                     if (sl != CORE_NO_SLOT && !r->nets.items[rnid].is_two_state) {
                        if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                        slot_use[sl] |= 1u;
                     }
                  }
                  else if (s->vert_part[rv] == (int32_t)p) {
                     v_strict[rv] |= 1u;
                  }
                  else {
                     const uint32_t sl = s->vert_slot[rv];
                     if (sl != CORE_NO_SLOT) {
                        if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                        slot_use[sl] |= 1u;
                     }
                  }
               }
               continue;
            }
            if (v->op == CORE_OP_CASE_SEL) {
               const uint32_t narms = (v->nargs > 0) ? (v->nargs - 1u) / 2u : 0u;
               for (uint32_t k = 0; k < v->nargs; k++) {
                  const uint8_t fl = (k == 0 || (k <= 2u * narms && (k & 1u) == 0))
                     ? 1u : 2u;
                  const int32_t rv = resolve_comb_vert(
                     r, s, r->arg_pool.items[v->arg_off + k]);
                  if (rv < 0 || r->verts.items[rv].op == CORE_OP_CONST
                      || r->verts.items[rv].is_two_state)
                     continue;
                  if (r->verts.items[rv].op == CORE_OP_NET_RD) {
                     const int32_t rnid = r->verts.items[rv].a;
                     const uint32_t sl = s->net_slot[rnid];
                     if (sl != CORE_NO_SLOT && !r->nets.items[rnid].is_two_state) {
                        if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                        slot_use[sl] |= fl;
                     }
                  }
                  else if (s->vert_part[rv] == (int32_t)p) {
                     v_strict[rv] |= fl;
                  }
                  else {
                     const uint32_t sl = s->vert_slot[rv];
                     if (sl != CORE_NO_SLOT) {
                        if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                        slot_use[sl] |= fl;
                     }
                  }
               }
               continue;
            }
            pdeps.count = 0;
            collect_vert_deps(r, latch_of_net, latch_self_read, vid, &pdeps);
            for (unsigned k = 0; k < pdeps.count; k++) {
               const int32_t rv = resolve_comb_vert(r, s, pdeps.items[k]);
               if (rv < 0 || r->verts.items[rv].op == CORE_OP_CONST
                   || r->verts.items[rv].is_two_state)
                  continue;
               if (r->verts.items[rv].op == CORE_OP_NET_RD) {
                  const int32_t rnid = r->verts.items[rv].a;
                  const uint32_t sl = s->net_slot[rnid];
                  if (sl != CORE_NO_SLOT && !r->nets.items[rnid].is_two_state) {
                     if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                     slot_use[sl] |= st;
                  }
               }
               else if (s->vert_part[rv] == (int32_t)p) {
                  v_strict[rv] |= st;
               }
               else {
                  const uint32_t sl = s->vert_slot[rv];
                  if (sl != CORE_NO_SLOT) {
                     if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                     slot_use[sl] |= st;
                  }
               }
            }
         }
         for (unsigned i = 0; i < cp->out_nets.count; i++) {
            const int32_t drv = r->nets.items[cp->out_nets.items[i]].driver_v;
            const int32_t rv = resolve_comb_vert(r, s, drv);
            if (rv >= 0 && s->vert_part[rv] != (int32_t)p) {
               uint32_t sl = CORE_NO_SLOT;
               if (r->verts.items[rv].op == CORE_OP_NET_RD && r->verts.items[rv].a >= 0)
                  sl = s->net_slot[r->verts.items[rv].a];
               else
                  sl = s->vert_slot[rv];
               if (sl != CORE_NO_SLOT) {
                  if (slot_use[sl] == 0) APUSH(touched_slots, sl);
                  slot_use[sl] |= 2u;
               }
            }
         }
         for (unsigned k = 0; k < touched_slots.count; k++) {
            const uint32_t sl = touched_slots.items[k];
            if (slot_use[sl] == 1u && slot_unrst_ff[sl])
               APUSH(cp->guarded_slots, sl);
            else if (slot_use[sl] == 1u)
               slot_use[sl] = 2u;
         }
         if (cp->guarded_slots.count > 1) {
            // Sort ascending for binary search in core-emit
            for (unsigned a = 1; a < cp->guarded_slots.count; a++) {
               const uint32_t key = cp->guarded_slots.items[a];
               unsigned b = a;
               while (b > 0 && cp->guarded_slots.items[b - 1] > key) {
                  cp->guarded_slots.items[b] = cp->guarded_slots.items[b - 1];
                  b--;
               }
               cp->guarded_slots.items[b] = key;
            }
         }
      }

      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         const core_vert_t *v = &(r->verts.items[vid]);

         if (v->op == CORE_OP_NET_RD && v->a >= 0) {
            if (!r->nets.items[v->a].is_two_state) {
               const uint32_t sl = s->net_slot[v->a];
               if (do_guard && sl != CORE_NO_SLOT && slot_use[sl] == 1u)
                  continue;
               const uint32_t xb = s->net_x_bit[v->a];
               const bool same_part = (comb_part_of_net[v->a] == (int32_t)p);
               if (xb != CORE_NO_SLOT && (cp->is_scc || !same_part))
                  core_xmask_set(cp_dm, xb, xmw);
               add_net_rd_slot(r, s, v->a, &(cp->rd_slots));
            }
            continue;
         }

         pdeps.count = 0;
         collect_vert_deps(r, latch_of_net, latch_self_read, vid, &pdeps);
         for (unsigned k = 0; k < pdeps.count; k++) {
            const int32_t rv = resolve_comb_vert(r, s, pdeps.items[k]);
            if (rv < 0)
               continue;
            const core_op_t rop = r->verts.items[rv].op;
            if (rop == CORE_OP_CONST || r->verts.items[rv].is_two_state)
               continue;
            if (rop == CORE_OP_NET_RD) {
               const int32_t rnid = r->verts.items[rv].a;
               if (r->nets.items[rnid].is_two_state)
                  continue;
               const uint32_t sl = s->net_slot[rnid];
               if (do_guard && sl != CORE_NO_SLOT && slot_use[sl] == 1u)
                  continue;
               const uint32_t xb = s->net_x_bit[rnid];
               const bool same_part = (comb_part_of_net[rnid] == (int32_t)p);
               if (xb != CORE_NO_SLOT && (cp->is_scc || !same_part))
                  core_xmask_set(cp_dm, xb, xmw);
               add_net_rd_slot(r, s, rnid, &(cp->rd_slots));
            }
            else if (s->vert_part[rv] != (int32_t)p) {
               const uint32_t sl = s->vert_slot[rv];
               if (do_guard && sl != CORE_NO_SLOT && slot_use[sl] == 1u)
                  continue;
               add_vert_dep_xmask(r, s, rv, cp_dm);
               add_vert_rd_slot(r, s, rv, (int32_t)p, cp->is_scc, &(cp->rd_slots));
            }
            else if (cp->is_scc) {
               add_vert_rd_slot(r, s, rv, (int32_t)p, true, &(cp->rd_slots));
            }
         }
      }

      for (unsigned i = 0; i < cp->out_nets.count; i++) {
         const int32_t drv = r->nets.items[cp->out_nets.items[i]].driver_v;
         const int32_t rv = resolve_comb_vert(r, s, drv);
         if (rv >= 0 && s->vert_part[rv] != (int32_t)p) {
            add_vert_dep_xmask(r, s, rv, cp_dm);
            add_vert_rd_slot(r, s, rv, (int32_t)p, cp->is_scc, &(cp->rd_slots));
         }
      }

      if (do_guard) {
         for (unsigned k = 0; k < touched_slots.count; k++)
            slot_use[touched_slots.items[k]] = 0;
      }
   }
   ACLEAR(touched_slots);
   ACLEAR(pdeps);

   // Compute dep_mask & exact rd_slots for latch steps
   for (unsigned l = 0; l < s->latch_steps.count; l++) {
      core_latch_step_t *ls = &(s->latch_steps.items[l]);
      uint64_t *ls_dm = xmw > 0 ? (s->xmask_pool.items + ls->dep_mask_off) : NULL;
      core_xmask_set(ls_dm, ls->x_bit, xmw);
      for (unsigned i = 0; i < ls->latch_ids.count; i++) {
         const core_latch_t *lt = &(r->latches.items[ls->latch_ids.items[i]]);
         add_net_rd_slot(r, s, lt->net_id, &(ls->rd_slots));
         add_vert_dep_xmask(r, s, lt->en_v, ls_dm);
         add_vert_rd_slot(r, s, lt->en_v, -1, false, &(ls->rd_slots));
         add_vert_dep_xmask(r, s, lt->d_v, ls_dm);
         add_vert_rd_slot(r, s, lt->d_v, -1, false, &(ls->rd_slots));
      }
   }

   // Compute dep_mask & exact rd_slots for FF banks
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      uint64_t *bk_dm = xmw > 0 ? (s->xmask_pool.items + bk->dep_mask_off) : NULL;
      bool has_en = false;
      for (unsigned i = 0; i < bk->ff_ids.count; i++) {
         const core_ff_t *ff = &(r->ffs.items[bk->ff_ids.items[i]]);
         add_vert_dep_xmask(r, s, ff->d_v, bk_dm);
         add_vert_rd_slot(r, s, ff->d_v, -1, false, &(bk->rd_slots));
         if (ff->en_v >= 0) {
            has_en = true;
            add_vert_dep_xmask(r, s, ff->en_v, bk_dm);
            add_vert_rd_slot(r, s, ff->en_v, -1, false, &(bk->rd_slots));
            add_net_rd_slot(r, s, ff->net_id, &(bk->rd_slots));
         }
         if (ff->rst_net >= 0) {
            if (s->net_x_bit[ff->rst_net] != CORE_NO_SLOT)
               core_xmask_set(bk_dm, s->net_x_bit[ff->rst_net], xmw);
            add_net_rd_slot(r, s, ff->rst_net, &(bk->rd_slots));
            add_vert_dep_xmask(r, s, ff->rst_val_v, bk_dm);
            add_vert_rd_slot(r, s, ff->rst_val_v, -1, false, &(bk->rd_slots));
         }
      }
      if (has_en)
         core_xmask_set(bk_dm, bk->x_bit, xmw);
   }

   // Compute dep_mask & exact rd_slots for memwr banks
   for (unsigned m = 0; m < s->mw_banks.count; m++) {
      core_memwr_bank_t *mb = &(s->mw_banks.items[m]);
      uint64_t *mb_dm = xmw > 0 ? (s->xmask_pool.items + mb->dep_mask_off) : NULL;
      for (unsigned i = 0; i < mb->memwr_ids.count; i++) {
         const core_memwr_t *mw = &(r->memwrs.items[mb->memwr_ids.items[i]]);
         if (mw->en_v >= 0) {
            add_vert_dep_xmask(r, s, mw->en_v, mb_dm);
            add_vert_rd_slot(r, s, mw->en_v, -1, false, &(mb->rd_slots));
         }
         add_vert_dep_xmask(r, s, mw->addr_v, mb_dm);
         add_vert_rd_slot(r, s, mw->addr_v, -1, false, &(mb->rd_slots));
         add_vert_dep_xmask(r, s, mw->data_v, mb_dm);
         add_vert_rd_slot(r, s, mw->data_v, -1, false, &(mb->rd_slots));
      }
   }

   // Compute dep_mask for async-reset banks
   for (unsigned a = 0; a < s->arst_banks.count; a++) {
      core_arst_bank_t *ab = &(s->arst_banks.items[a]);
      uint64_t *ab_dm = xmw > 0 ? (s->xmask_pool.items + ab->dep_mask_off) : NULL;
      for (unsigned i = 0; i < ab->ff_ids.count; i++) {
         const core_ff_t *ff = &(r->ffs.items[ab->ff_ids.items[i]]);
         add_vert_dep_xmask(r, s, ab->is_xedge ? ff->xedge_d_v : ff->rst_val_v,
                            ab_dm);
      }
   }

   // Build scheduled violation records (slots, clock/arst domain IDs, comb selector slot)
   if (r->viols.count > 0) {
      for (unsigned i = 0; i < r->viols.count; i++) {
         const core_viol_t *vl = &(r->viols.items[i]);
         core_sched_viol_t sv = {
            .kind        = vl->kind,
            .is_case     = vl->is_case,
            .is_seq      = vl->is_seq,
            .cond_slot   = CORE_NO_SLOT,
            .rst_slot    = CORE_NO_SLOT,
            .clk_dom_id  = UINT32_MAX,
            .arst_dom_id = UINT32_MAX,
            .sens_slots  = AINIT,
         };

         const int32_t crv = resolve_comb_vert(r, s, vl->cond_v);
         if (crv >= 0) {
            const core_vert_t *cv = &(r->verts.items[crv]);
            if (cv->op == CORE_OP_CONST) {
               const uint64_t ca = cv->const_nwords > 0 ? r->const_a.items[cv->const_off] : 0;
               const uint64_t cb = cv->const_nwords > 0 ? r->const_b.items[cv->const_off] : 0;
               sv.cond_const1 = ((ca & ~cb) & 1u) != 0;
            }
            else if (cv->op == CORE_OP_NET_RD && cv->a >= 0)
               sv.cond_slot = s->net_slot[cv->a];
            else
               sv.cond_slot = s->vert_slot[crv];
         }

         const int32_t rrv = resolve_comb_vert(r, s, vl->rst_cond_v);
         if (rrv >= 0) {
            const core_vert_t *rv = &(r->verts.items[rrv]);
            if (rv->op == CORE_OP_CONST) {
               const uint64_t ca = rv->const_nwords > 0 ? r->const_a.items[rv->const_off] : 0;
               const uint64_t cb = rv->const_nwords > 0 ? r->const_b.items[rv->const_off] : 0;
               sv.rst_const1 = ((ca & ~cb) & 1u) != 0;
            }
            else if (rv->op == CORE_OP_NET_RD && rv->a >= 0)
               sv.rst_slot = s->net_slot[rv->a];
            else
               sv.rst_slot = s->vert_slot[rrv];
         }

         if (vl->is_seq) {
            if (vl->clk_net >= 0) {
               for (unsigned d = 0; d < s->clk_domains.count; d++) {
                  const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
                  if (cd->clk_net == vl->clk_net && cd->clk_bit == vl->clk_bit
                      && cd->clk_edge == vl->clk_edge && cd->clk_t0 == 0) {
                     sv.clk_dom_id = d;
                     break;
                  }
               }
            }
            if (vl->rst_net >= 0) {
               for (unsigned d = 0; d < s->arst_domains.count; d++) {
                  const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
                  if (ad->rst_net == vl->rst_net && ad->rst_bit == vl->rst_bit
                      && ad->rst_edge == vl->rst_edge) {
                     sv.arst_dom_id = d;
                     break;
                  }
               }
            }
         }
         else if (vl->sel_v >= 0) {
            // Hash the exact case selector value (not transitive upstream FFs)
            // so repeat violations fire when the selector changes while avoiding
            // spurious re-reports when upstream changes are masked by X/don't-care.
            const int32_t srv = resolve_comb_vert(r, s, vl->sel_v);
            if (srv >= 0) {
               const core_vert_t *svv = &(r->verts.items[srv]);
               if (svv->op == CORE_OP_NET_RD && svv->a >= 0) {
                  const core_net_t *net = &(r->nets.items[svv->a]);
                  if (s->net_slot[svv->a] != CORE_NO_SLOT) {
                     core_slot_range_t sr = {
                        .slot   = s->net_slot[svv->a],
                        .nwords = core_nwords(net->width),
                     };
                     APUSH(sv.sens_slots, sr);
                  }
               }
               else if (svv->op != CORE_OP_CONST
                        && s->vert_slot[srv] != CORE_NO_SLOT) {
                  core_slot_range_t sr = {
                     .slot   = s->vert_slot[srv],
                     .nwords = core_nwords(svv->width),
                  };
                  APUSH(sv.sens_slots, sr);
               }
            }
         }
         APUSH(s->viols, sv);
      }
   }

   // Finalize scheduled SVA history records (slots & x_bits)
   for (unsigned i = 0; i < r->sva_hists.count; i++) {
      const core_sva_hist_t *sh = &(r->sva_hists.items[i]);
      core_sched_sva_hist_t *ssh = &(s->sva_hists.items[i]);
      ssh->out_slot = sh->out_nid >= 0 ? s->net_slot[sh->out_nid] : CORE_NO_SLOT;
      ssh->out_x_bit = (sh->out_nid >= 0 && s->net_x_bit[sh->out_nid] != CORE_NO_SLOT)
         ? s->net_x_bit[sh->out_nid] : s->undriven_x_bit;

      const int32_t arv = resolve_comb_vert(r, s, sh->arg_v);
      if (arv >= 0) {
         const core_vert_t *av = &(r->verts.items[arv]);
         if (av->op == CORE_OP_CONST) {
            ssh->arg_is_const = true;
            ssh->arg_const_a = av->const_nwords > 0 ? r->const_a.items[av->const_off] : 0;
            ssh->arg_const_b = av->const_nwords > 0 ? r->const_b.items[av->const_off] : 0;
         }
         else if (av->op == CORE_OP_NET_RD && av->a >= 0)
            ssh->arg_slot = s->net_slot[av->a];
         else
            ssh->arg_slot = s->vert_slot[arv];
      }

      if (sh->gate_v >= 0) {
         const int32_t grv = resolve_comb_vert(r, s, sh->gate_v);
         if (grv >= 0) {
            const core_vert_t *gv = &(r->verts.items[grv]);
            if (gv->op == CORE_OP_CONST) {
               const uint64_t ca = gv->const_nwords > 0 ? r->const_a.items[gv->const_off] : 0;
               const uint64_t cb = gv->const_nwords > 0 ? r->const_b.items[gv->const_off] : 0;
               ssh->gate_is_const = true;
               ssh->gate_const1 = ((ca & ~cb) & 1u) != 0;
            }
            else if (gv->op == CORE_OP_NET_RD && gv->a >= 0)
               ssh->gate_slot = s->net_slot[gv->a];
            else
               ssh->gate_slot = s->vert_slot[grv];
         }
      }
   }

   // Build scheduled SVA records (leaf_slot, dis_slot, clk_dom_id)
   for (unsigned i = 0; i < r->svas.count; i++) {
      const core_sva_t *sv = &(r->svas.items[i]);
      core_sched_sva_t ssv = {
         .clk_dom_id  = UINT32_MAX,
         .nleaves     = sv->nleaves,
         .leaf_slot   = CORE_NO_SLOT,
         .dis_slot    = CORE_NO_SLOT,
         .has_disable = sv->has_disable,
         .is_cover    = sv->is_cover,
         .is_assume   = sv->is_assume,
         .has_pass    = sv->has_pass,
      };

      const int32_t lrv = resolve_comb_vert(r, s, sv->leaf_mask_v);
      if (lrv >= 0) {
         const core_vert_t *lv = &(r->verts.items[lrv]);
         if (lv->op == CORE_OP_CONST) {
            const uint64_t ca = lv->const_nwords > 0 ? r->const_a.items[lv->const_off] : 0;
            const uint64_t cb = lv->const_nwords > 0 ? r->const_b.items[lv->const_off] : 0;
            ssv.leaf_is_const = true;
            ssv.leaf_const_mask = ca & ~cb;
         }
         else if (lv->op == CORE_OP_NET_RD && lv->a >= 0)
            ssv.leaf_slot = s->net_slot[lv->a];
         else
            ssv.leaf_slot = s->vert_slot[lrv];
      }

      if (sv->has_disable && sv->dis_v >= 0) {
         const int32_t drv = resolve_comb_vert(r, s, sv->dis_v);
         if (drv >= 0) {
            const core_vert_t *dv = &(r->verts.items[drv]);
            if (dv->op == CORE_OP_CONST) {
               const uint64_t ca = dv->const_nwords > 0 ? r->const_a.items[dv->const_off] : 0;
               const uint64_t cb = dv->const_nwords > 0 ? r->const_b.items[dv->const_off] : 0;
               ssv.dis_is_const = true;
               ssv.dis_const1 = ((ca & ~cb) & 1u) != 0;
            }
            else if (dv->op == CORE_OP_NET_RD && dv->a >= 0)
               ssv.dis_slot = s->net_slot[dv->a];
            else
               ssv.dis_slot = s->vert_slot[drv];
         }
      }

      if (sv->clk_net >= 0) {
         for (unsigned d = 0; d < s->clk_domains.count; d++) {
            const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
            if (cd->clk_net == sv->clk_net && cd->clk_bit == sv->clk_bit
                && cd->clk_edge == sv->clk_edge && cd->clk_t0 == sv->clk_t0) {
               ssv.clk_dom_id = d;
               break;
            }
         }
      }
      APUSH(s->svas, ssv);
   }

   s->sched_us = get_timestamp_us() - t0;
   return true;
}

void svcore_schedule_design(core_design_t *d)
{
   if (d == NULL)
      return;

   const uint64_t t0 = get_timestamp_us();
   uint32_t n_ok = 0, n_fail = 0;
   uint32_t tot_parts = 0, tot_lsteps = 0, tot_clkdom = 0, tot_ffbanks = 0;
   uint32_t tot_mwbanks = 0, tot_arstdom = 0, tot_sccs = 0, max_scc = 0;
   uint32_t max_est_irs = 0, tot_bypass = 0;
   uint32_t max_x_bits = 0, n_x_ovf = 0;
   uint64_t tot_state_w = 0, tot_next_w = 0, tot_ssa = 0, tot_slotv = 0;

   for (unsigned i = 0; i < d->regions.count; i++) {
      core_region_t *r = d->regions.items[i];
      if (r->opaques.count > 0)
         continue;
      if (svcore_schedule_region(r))
         n_ok++;
      else
         n_fail++;

      const core_sched_t *s = r->sched;
      tot_parts += s->comb_parts.count;
      tot_lsteps += s->latch_steps.count;
      tot_clkdom += s->clk_domains.count;
      tot_ffbanks += s->ff_banks.count;
      tot_mwbanks += s->mw_banks.count;
      tot_arstdom += s->arst_domains.count;
      tot_sccs += s->n_sccs;
      if (s->max_scc_size > max_scc) max_scc = s->max_scc_size;
      if (s->max_part_est_irs > max_est_irs) max_est_irs = s->max_part_est_irs;
      if (s->n_x_bits > max_x_bits) max_x_bits = s->n_x_bits;
      if (s->n_x_bits > CORE_XMASK_MAX_BITS) n_x_ovf++;
      tot_bypass += s->n_bypassed_extracts;
      tot_state_w += s->n_state_words;
      tot_next_w += s->n_next_words;
      tot_ssa += s->n_ssa_verts;
      tot_slotv += s->n_slot_verts;
   }

   d->sched_us = get_timestamp_us() - t0;

   if (core_stats_enabled()) {
      const double ssa_pct = (tot_ssa + tot_slotv) > 0
         ? 100.0 * (double)tot_ssa / (double)(tot_ssa + tot_slotv) : 100.0;
      printf("SVCORE-SCHED: %u/%u regions ok (%u failed) in %.1fms: "
             "parts=%u (max_est_irs=%u) lsteps=%u clk_dom=%u ff_banks=%u "
             "mw_banks=%u arst_dom=%u sccs=%u (max_scc=%u bypass=%u) "
             "max_x_bits=%u (ovf=%u) state_w=%"PRIu64" next_w=%"PRIu64" "
             "ssa_verts=%"PRIu64"/%"PRIu64" (%.1f%%)\n",
             n_ok, d->regions.count, n_fail, (double)d->sched_us / 1000.0,
             tot_parts, max_est_irs, tot_lsteps, tot_clkdom, tot_ffbanks,
             tot_mwbanks, tot_arstdom, tot_sccs, max_scc, tot_bypass,
             max_x_bits, n_x_ovf, tot_state_w, tot_next_w,
             tot_ssa, tot_ssa + tot_slotv, ssa_pct);

      if (core_dump_enabled()) {
         for (unsigned i = 0; i < d->regions.count; i++) {
            const core_region_t *r = d->regions.items[i];
            const core_sched_t *s = r->sched;
            if (s == NULL) {
               printf("  sched[%u] %s: SKIP (opaque=%u)\n",
                      i, istr(r->root_name), r->opaques.count);
               continue;
            }
            printf("  sched[%u] %s: %s parts=%u lsteps=%u clk_dom=%u ff_banks=%u "
                   "mw_banks=%u arst_dom=%u sccs=%u(max=%u) state_w=%u next_w=%u "
                   "x_bits=%u ssa=%u slotv=%u max_irs=%u\n",
                   i, istr(r->root_name),
                   s->failed ? s->fail_reason : "OK",
                   s->comb_parts.count, s->latch_steps.count,
                   s->clk_domains.count, s->ff_banks.count,
                   s->mw_banks.count, s->arst_domains.count,
                   s->n_sccs, s->max_scc_size, s->n_state_words, s->n_next_words,
                   s->n_x_bits, s->n_ssa_verts, s->n_slot_verts,
                   s->max_part_est_irs);
            if (i == 0) {
               const unsigned show_clk = MIN(s->clk_domains.count, 15u);
               for (unsigned d_i = 0; d_i < show_clk; d_i++) {
                  const core_clk_domain_t *cd = &(s->clk_domains.items[d_i]);
                  const core_net_t *cn = &(r->nets.items[cd->clk_net]);
                  const char *dop = cn->driver_v >= 0
                     ? core_op_name(r->verts.items[cn->driver_v].op) : "none";
                  printf("    clk_dom[%u]: %s[%u] %s (%s drv=%s) ffs=%u memwrs=%u "
                         "ff_banks=%u mw_banks=%u\n",
                         d_i, istr(cn->hier_name),
                         cd->clk_bit,
                         cd->clk_edge == CORE_EDGE_POS ? "posedge" : "negedge",
                         cd->is_derived ? "derived" : "input", dop,
                         cd->ff_ids.count, cd->memwr_ids.count,
                         cd->ff_bank_ids.count, cd->mw_bank_ids.count);
               }
               if (s->clk_domains.count > show_clk)
                  printf("    ... (%u more clk_domains)\n",
                         s->clk_domains.count - show_clk);
               for (unsigned d_i = 0; d_i < s->arst_domains.count; d_i++) {
                  const core_arst_domain_t *ad = &(s->arst_domains.items[d_i]);
                  printf("    arst_dom[%u]: %s[%u] %s (%s) ffs=%u banks=%u\n",
                         d_i, istr(r->nets.items[ad->rst_net].hier_name),
                         ad->rst_bit,
                         ad->rst_edge == CORE_EDGE_POS ? "posedge" : "negedge",
                         ad->is_derived ? "derived" : "input",
                         ad->ff_ids.count, ad->bank_ids.count);
               }
            }
         }
      }
      fflush(stdout);
   }
}
