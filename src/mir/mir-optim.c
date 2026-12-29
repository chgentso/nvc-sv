//
//  Copyright (C) 2024-2026  Nick Gasson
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
#include "ident.h"
#include "mask.h"
#include "mir/mir-node.h"
#include "mir/mir-priv.h"
#include "mir/mir-structs.h"
#include "object.h"
#include "option.h"
#include "printf.h"
#include "thread.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define CFG_EMBED_EDGES 4

typedef struct {
   unsigned count;
   unsigned max;
   union {
      mir_block_t  edges[CFG_EMBED_EDGES];
      mir_block_t *external;
   } u;
} cfg_edge_list_t;

typedef struct {
   mir_block_t     block;
   unsigned        entry : 1;
   unsigned        aborts : 1;
   unsigned        returns : 1;
   cfg_edge_list_t in;
   cfg_edge_list_t out;
   bit_mask_t      dom;
   bit_mask_t      livein;
   bit_mask_t      varkill;
   bit_mask_t      liveout;
} cfg_block_t;

typedef uint32_t valnum_t;
#define VN_INVALID UINT_MAX
#define VN_CONST   0x80000000

typedef struct {
   mir_value_t value;
   uint32_t    hash;
   mir_block_t block;
   valnum_t    vn;
} gvn_tab_t;

typedef struct {
   valnum_t    *nodevn;
   valnum_t    *paramvn;
   valnum_t    *varvn;
   uint32_t    *varpos;
   valnum_t     nextvn;
   valnum_t     maxvn;
   mir_value_t *canon;
   bit_mask_t   visited;
   size_t       tabsz;
   gvn_tab_t    hashtab[];
} gvn_state_t;

typedef struct {
   mir_value_t value;
   unsigned    first;
   unsigned    last;
} live_range_t;

typedef struct {
   unsigned     *block_start;
   live_range_t  lrg[];
} ra_state_t;

typedef struct {
   cfg_block_t *cfg;
   gvn_state_t *gvn;
   ra_state_t  *ra;
   unsigned     nglobal;   // Nodes used outside the block that defines them
   unsigned    *global;    // Bit positions in the liveness sets to nodes
} mir_optim_t;

static void mir_dump_optim(mir_unit_t *mu, mir_optim_t *an);

////////////////////////////////////////////////////////////////////////////////
// Control flow graph construction

static void cfg_add_one_edge(cfg_edge_list_t *list, mir_block_t edge)
{
   if (list->count < 4)
      list->u.edges[list->count++] = edge;
   else if (list->count == 4) {
      mir_block_t *ptr = xmalloc_array(16, sizeof(mir_block_t));
      memcpy(ptr, list->u.edges, 4 * sizeof(mir_block_t));

      list->max = 16;
      list->u.external = ptr;
      list->u.external[list->count++] = edge;
   }
   else if (list->count == list->max) {
      list->max *= 2;
      list->u.external =
         xrealloc_array(list->u.external, list->max, sizeof(mir_block_t));
      list->u.external[list->count++] = edge;
   }
   else
      list->u.external[list->count++] = edge;
}

static void cfg_add_edge(cfg_block_t *cfg, mir_block_t from, mir_block_t to)
{
   cfg_add_one_edge(&(cfg[from.id].out), to);
   cfg_add_one_edge(&(cfg[to.id].in), from);
}

static mir_block_t cfg_get_edge(const cfg_edge_list_t *list, int nth)
{
   assert(nth < list->count);
   if (list->max <= 4)
      return list->u.edges[nth];
   else
      return list->u.external[nth];
}

static void cfg_walk_block(mir_unit_t *mu, mir_block_t block, cfg_block_t *cfg,
                           bit_mask_t *visited)
{
   if (mask_test_and_set(visited, block.id))
      return;

   DEBUG_ONLY(mir_set_cursor(mu, block, MIR_APPEND));

   cfg[block.id].block = block;

   const block_data_t *bd = &(mu->blocks.items[block.id]);
   MIR_ASSERT(bd->num_nodes > 0, "empty basic block");

   const node_data_t *last = &(mu->nodes[bd->nodes[bd->num_nodes - 1]]);
   MIR_ASSERT(mir_is_terminator(last->op),
              "last operation in block is not terminator");

   const mir_value_t *args = mir_get_args(mu, last);

   switch (last->op) {
   case MIR_OP_WAIT:
   case MIR_OP_PCALL:
      MIR_ASSERT(args[0].tag == MIR_TAG_BLOCK, "missing resume block");
      cfg[args[0].id].entry = true;
      cfg_walk_block(mu, mir_cast_block(args[0]), cfg, visited);
      // Fall-through
   case MIR_OP_RETURN:
      cfg[block.id].returns = true;
      break;
   default:
      for (int j = 0; j < last->nargs; j++) {
         if (args[j].tag == MIR_TAG_BLOCK) {
            mir_block_t target = mir_cast_block(args[j]);
            cfg_add_edge(cfg, block, target);
            cfg_walk_block(mu, target, cfg, visited);
         }
      }
      break;
   }
}

static cfg_block_t *mir_get_cfg(mir_unit_t *mu)
{
   LOCAL_BIT_MASK visited;
   mask_init(&visited, mu->blocks.count);

   cfg_block_t *cfg = xcalloc_array(mu->blocks.count, sizeof(cfg_block_t));
   for (int i = 0; i < mu->blocks.count; i++) {
      mir_block_t this = { .tag = MIR_TAG_BLOCK, .id = i };
      cfg[i].block = this;
   }


   cfg[0].entry = true;
   cfg_walk_block(mu, cfg[0].block, cfg, &visited);

   const bool multi_entry =
      mu->kind == MIR_UNIT_PROCESS || mu->kind == MIR_UNIT_PROPERTY;

   if (multi_entry && mu->blocks.count > 1) {
      cfg[1].entry = true;
      cfg_walk_block(mu, cfg[1].block, cfg, &visited);
   }

   return cfg;
}

static void mir_free_cfg(mir_unit_t *mu, cfg_block_t *cfg)
{
   for (int i = 0; i < mu->blocks.count; i++) {
      cfg_block_t *cb = &(cfg[i]);
      if (cb->in.max > CFG_EMBED_EDGES) free(cb->in.u.external);
      if (cb->out.max > CFG_EMBED_EDGES) free(cb->out.u.external);

      mask_free(&cb->dom);
      mask_free(&cb->livein);
      mask_free(&cb->varkill);
      mask_free(&cb->liveout);
   }

   free(cfg);
}

////////////////////////////////////////////////////////////////////////////////
// Dominator tree construction

static int mir_dom_intersect(const int *po, const int *idom, int a, int b)
{
   while (a != b) {
      while (po[a] < po[b])
         a = idom[a];
      while (po[b] < po[a])
         b = idom[b];
   }
   return a;
}

static void mir_dominator_tree(mir_unit_t *mu, cfg_block_t *cfg)
{
   // Cooper, Harvey and Kennedy, "A Simple, Fast Dominance Algorithm":
   // immediate dominators over the blocks reachable from an entry block in
   // reverse postorder, with a virtual root above every entry block, then
   // the dominator set of each block from its immediate dominator's

   const int nblocks = mu->blocks.count;
   const int root = nblocks;

   int *po LOCAL = xmalloc_array(nblocks + 1, sizeof(int));
   int *order LOCAL = xmalloc_array(nblocks, sizeof(int));
   int *idom LOCAL = xmalloc_array(nblocks + 1, sizeof(int));
   int *stack LOCAL = xmalloc_array(nblocks, sizeof(int));
   unsigned *next LOCAL = xmalloc_array(nblocks, sizeof(unsigned));

   for (int i = 0; i < nblocks; i++) {
      po[i] = -1;
      idom[i] = -1;
   }

   // Postorder numbers by an iterative depth-first walk from each entry
   int npo = 0;
   for (int e = 0; e < nblocks; e++) {
      if (!cfg[e].entry || idom[e] != -1)
         continue;

      int sp = 0;
      stack[sp++] = e;
      next[e] = 0;
      idom[e] = root;   // Marks the block visited

      while (sp > 0) {
         const int b = stack[sp - 1];
         if (next[b] < cfg[b].out.count) {
            const int s = cfg_get_edge(&cfg[b].out, next[b]++).id;
            if (idom[s] == -1) {
               idom[s] = root;
               next[s] = 0;
               stack[sp++] = s;
            }
         }
         else {
            po[b] = npo;
            order[npo++] = b;
            sp--;
         }
      }
   }

   po[root] = npo;
   idom[root] = root;

   for (int k = 0; k < npo; k++) {
      const int b = order[k];
      if (!cfg[b].entry)
         idom[b] = -1;
   }

   bool changes;
   do {
      changes = false;

      for (int k = npo - 1; k >= 0; k--) {
         const int b = order[k];
         if (cfg[b].entry)
            continue;

         int new_idom = -1;
         for (int j = 0; j < cfg[b].in.count; j++) {
            const int p = cfg_get_edge(&cfg[b].in, j).id;
            if (idom[p] == -1)
               continue;
            else if (new_idom == -1)
               new_idom = p;
            else
               new_idom = mir_dom_intersect(po, idom, p, new_idom);
         }

         if (new_idom != idom[b]) {
            idom[b] = new_idom;
            changes = true;
         }
      }
   } while (changes);

   for (int i = 0; i < nblocks; i++) {
      mask_init(&cfg[i].dom, nblocks);
      if (po[i] == -1)
         mask_setall(&cfg[i].dom);   // Unreachable
   }

   // A block's immediate dominator comes before it in reverse postorder
   for (int k = npo - 1; k >= 0; k--) {
      const int b = order[k];
      if (idom[b] != root)
         mask_copy(&cfg[b].dom, &cfg[idom[b]].dom);
      mask_set(&cfg[b].dom, b);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Liveness analysis

static void mir_do_liveness(mir_unit_t *mu, mir_optim_t *opt)
{
   // Algorithm from "Engineering a Compiler" chapter 8.6

   if (mu->blocks.count <= 1) {
      opt->nglobal = 0;
      return;
   }

   // Most nodes are only used in the block which defines them so the sets
   // only have a bit for each of those which are not
   int *bitpos LOCAL = xmalloc_array(mu->num_nodes, sizeof(int));
   int *defblock LOCAL = xmalloc_array(mu->num_nodes, sizeof(int));
   for (int i = 0; i < mu->num_nodes; i++) {
      bitpos[i] = -1;
      defblock[i] = -1;
   }

   for (int i = 0; i < mu->blocks.count; i++) {
      const block_data_t *bd = mir_block_data(mu, opt->cfg[i].block);
      for (int j = 0; j < bd->num_nodes; j++)
         defblock[bd->nodes[j]] = i;
   }

   opt->nglobal = 0;
   for (int i = 0; i < mu->blocks.count; i++) {
      const block_data_t *bd = mir_block_data(mu, opt->cfg[i].block);
      for (int j = 0; j < bd->num_nodes; j++) {
         mir_value_t node = { .tag = MIR_TAG_NODE, .id = bd->nodes[j] };
         const node_data_t *n = mir_node_data(mu, node);

         if (n->op == MIR_OP_CONST || n->op == MIR_OP_CONST_REAL)
            continue;   // Arguments have special encoding

         const mir_value_t *args = mir_get_args(mu, n);
         for (int k = 0; k < n->nargs; k++) {
            mir_value_t arg = args[k];
            if (arg.tag == MIR_TAG_NODE && bitpos[arg.id] < 0
                && defblock[arg.id] != i)
               bitpos[arg.id] = opt->nglobal++;
         }
      }
   }

   opt->global = xmalloc_array(opt->nglobal ?: 1, sizeof(unsigned));
   for (int i = 0; i < mu->num_nodes; i++) {
      if (bitpos[i] >= 0)
         opt->global[bitpos[i]] = i;
   }

   for (int i = 0; i < mu->blocks.count; i++) {
      cfg_block_t *cb = &(opt->cfg[i]);
      mask_init(&cb->livein, opt->nglobal);
      mask_init(&cb->varkill, opt->nglobal);
      mask_init(&cb->liveout, opt->nglobal);

      const block_data_t *bd = mir_block_data(mu, cb->block);
      for (int j = 0; j < bd->num_nodes; j++) {
         mir_value_t node = { .tag = MIR_TAG_NODE, .id = bd->nodes[j] };
         const node_data_t *n = mir_node_data(mu, node);

         if (bitpos[node.id] >= 0)
            mask_set(&cb->varkill, bitpos[node.id]);

         if (n->op == MIR_OP_CONST || n->op == MIR_OP_CONST_REAL)
            continue;   // Arguments have special encoding

         const mir_value_t *args = mir_get_args(mu, n);
         for (int k = 0; k < n->nargs; k++) {
            mir_value_t arg = args[k];
            if (arg.tag == MIR_TAG_NODE && bitpos[arg.id] >= 0
                && !mask_test(&cb->varkill, bitpos[arg.id]))
               mask_set(&cb->livein, bitpos[arg.id]);
         }
      }
   }

   bit_mask_t new, tmp;
   mask_init(&new, opt->nglobal);
   mask_init(&tmp, opt->nglobal);

   bool changed;
   do {
      changed = false;

      for (int i = mu->blocks.count - 1; i >= 0; i--) {
         cfg_block_t *cb = &(opt->cfg[i]);
         mask_clearall(&new);

         for (int j = 0; j < cb->out.count; j++) {
            cfg_block_t *succ = &(opt->cfg[cfg_get_edge(&cb->out, j).id]);
            mask_copy(&tmp, &succ->liveout);
            mask_subtract(&tmp, &succ->varkill);
            mask_union(&tmp, &succ->livein);
            mask_union(&new, &tmp);
         }

         if (!mask_eq(&new, &cb->liveout)) {
            mask_copy(&cb->liveout, &new);
            changed = true;
         }
      }
   } while (changed);

   // Replaced "upward exposed variables" set with live-in
   for (int i = 0; i < mu->blocks.count; i++) {
      cfg_block_t *cb = &(opt->cfg[i]);
      mask_copy(&tmp, &cb->liveout);
      mask_subtract(&tmp, &cb->varkill);
      mask_union(&cb->livein, &tmp);
   }

   mask_free(&new);
   mask_free(&tmp);
}

////////////////////////////////////////////////////////////////////////////////
// Global value numbering

static inline valnum_t gvn_new_value(mir_value_t canon, gvn_state_t *gvn)
{
   assert(gvn->nextvn < gvn->maxvn);
   gvn->canon[gvn->nextvn] = canon;
   return gvn->nextvn++;
}

static inline bool gvn_tracked(mir_value_t value)
{
   return value.tag == MIR_TAG_NODE || value.tag == MIR_TAG_PARAM;
}

static valnum_t gvn_get_value(mir_value_t value, gvn_state_t *gvn)
{
   switch (value.tag) {
   case MIR_TAG_NODE:
      return gvn->nodevn[value.id];
   case MIR_TAG_PARAM:
      return gvn->paramvn[value.id];
   case MIR_TAG_VAR:
      return gvn->varvn[value.id];
   case MIR_TAG_CONST:
      return VN_CONST + value.id;
   default:
      should_not_reach_here();
   }
}

static mir_value_t gvn_get_canon(mir_value_t value, gvn_state_t *gvn)
{
   assert(value.tag == MIR_TAG_NODE);

   const valnum_t vn = gvn->nodevn[value.id];
   assert(vn != VN_INVALID);

   if (vn & VN_CONST)
      return (mir_value_t){ .tag = MIR_TAG_CONST, .id = vn & ~VN_CONST };
   else
      return gvn->canon[vn];
}

static int64_t gvn_get_const(mir_unit_t *mu, mir_value_t n, int arg)
{
   mir_value_t value = mir_get_arg(mu, n, arg);

   int64_t result;
   if (mir_get_const(mu, value, &result))
      return result;

#ifdef DEBUG
   mir_dump(mu);
   fatal_trace("argument %d is not constant", arg);
#else
   should_not_reach_here();
#endif
}

static uint32_t gvn_hash_node(mir_unit_t *mu, const node_data_t *n,
                              gvn_state_t *gvn)
{
   uint32_t hash = knuth_hash(n->op) + knuth_hash(n->nargs);
   hash ^= mir_type_data(mu, n->type)->hash;

   if (n->op == MIR_OP_CONST)
      return hash ^ mix_bits_64(n->iconst);
   else if (n->op == MIR_OP_CONST_REAL)
      return hash ^ mix_bits_64(FLOAT_BITS(n->dconst));
   else if (n->op == MIR_OP_CONST_VEC)
      return hash ^ mix_bits_64(n->bits[0]) ^ mix_bits_64(n->bits[1]);
   else if (n->op == MIR_OP_DEBUG_LOCUS) {
      if (n->locus == NULL)
         return hash;
      const loc_t *loc = &(n->locus->loc);
      const uint64_t lbits = ((uint64_t)loc->first_line << 44)
         | ((uint64_t)loc->first_column << 32)
         | ((uint64_t)loc->line_delta << 24)
         | ((uint64_t)loc->column_delta << 16)
         | (uint64_t)loc->file_ref;
      return hash ^ mix_bits_64(lbits) ^ knuth_hash(n->locus->kind)
         ^ knuth_hash((uint32_t)n->locus->tag + 1u);
   }
   else {
      const mir_value_t *args = mir_get_args(mu, n);
      for (int i = 0; i < n->nargs; i++) {
         hash <<= 1;   // Argument order should affect hash
         if (gvn_tracked(args[i]))
            hash += knuth_hash(gvn_get_value(args[i], gvn));
         else
            hash += knuth_hash(args[i].bits);
      }

      return mix_bits_32(hash);
   }
}

static bool gvn_compare(mir_unit_t *mu, const node_data_t *a,
                        const node_data_t *b, gvn_state_t *gvn)
{
   if (a->op != b->op || a->nargs != b->nargs || !mir_equals(a->type, b->type))
      return false;
   else if (a->op == MIR_OP_CONST)
      return a->iconst == b->iconst;
   else if (a->op == MIR_OP_CONST_REAL)
      return a->dconst == b->dconst;
   else if (a->op == MIR_OP_CONST_VEC)
      return a->bits[0] == b->bits[0] && a->bits[1] == b->bits[1];
   else if (a->op == MIR_OP_DEBUG_LOCUS)
      return a->locus == b->locus;

   const mir_value_t *a_args = mir_get_args(mu, a);
   const mir_value_t *b_args = mir_get_args(mu, b);

   for (int i = 0; i < a->nargs; i++) {
      if (a_args[i].tag != b_args[i].tag)
         return false;
      else if (gvn_tracked(a_args[i])) {
         const valnum_t avn = gvn_get_value(a_args[i], gvn);
         const valnum_t bvn = gvn_get_value(b_args[i], gvn);
         if (avn != bvn)
            return false;
      }
      else if (a_args[i].bits != b_args[i].bits)
         return false;
   }

   return true;
}

static void gvn_generic(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                        mir_optim_t *opt)
{
   const node_data_t *n = mir_node_data(mu, node);
   const cfg_block_t *cb = &(opt->cfg[block.id]);
   const uint32_t hash = gvn_hash_node(mu, n, opt->gvn);

   for (int idx = hash & (opt->gvn->tabsz - 1), limit = 0; limit < 10;
        idx = (idx + 1) & (opt->gvn->tabsz - 1), limit++) {
      gvn_tab_t *tab = &(opt->gvn->hashtab[idx]);
      if (mir_is_null(tab->value)) {
         tab->value = node;
         tab->hash  = hash;
         tab->block = block;
         tab->vn = opt->gvn->nodevn[node.id] = gvn_new_value(node, opt->gvn);
         return;
      }
      else if (tab->hash == hash && mask_test(&cb->dom, tab->block.id)) {
         const node_data_t *o = mir_node_data(mu, tab->value);
         if (gvn_compare(mu, n, o, opt->gvn)) {
            opt->gvn->nodevn[node.id] = tab->vn;
            return;
         }
      }
   }

   opt->gvn->nodevn[node.id] = gvn_new_value(node, opt->gvn);
}

static void gvn_sub(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                    mir_optim_t *opt)
{
   node_data_t *n = mir_node_data(mu, node);
   assert(n->nargs == 2);

   // (X + Y) - Y ==> X

   mir_value_t left = n->args[0], right = n->args[1];
   if (left.tag == MIR_TAG_NODE) {
      node_data_t *nl = mir_node_data(mu, left);
      if (nl->op == MIR_OP_ADD) {
         valnum_t left0_vn = gvn_get_value(nl->args[0], opt->gvn);
         valnum_t left1_vn = gvn_get_value(nl->args[1], opt->gvn);
         valnum_t right_vn = gvn_get_value(right, opt->gvn);
         if (left1_vn == right_vn) {
            opt->gvn->nodevn[node.id] = left0_vn;
            return;
         }
      }
   }

   gvn_generic(mu, node, block, opt);
}

static void gvn_commutative(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                            mir_optim_t *opt, int first)
{
   node_data_t *n = mir_node_data(mu, node);
   assert(n->nargs == first + 2);
   assert(n->nargs <= MIR_INLINE_ARGS);

   mir_value_t left = n->args[first], right = n->args[first + 1];
   if (left.tag == MIR_TAG_CONST) {
      // Move constants to right hand side
      n->args[first] = right;
      n->args[first + 1] = left;
   }
   else if (gvn_tracked(left) && gvn_tracked(right)) {
      // Sort arguments by value number
      const valnum_t vn0 = gvn_get_value(left, opt->gvn);
      const valnum_t vn1 = gvn_get_value(right, opt->gvn);

      if (vn0 > vn1) {
         n->args[first] = right;
         n->args[first + 1] = left;
      }
   }

   gvn_generic(mu, node, block, opt);
}

static void gvn_cmp(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                    mir_optim_t *opt)
{
   node_data_t *n = mir_node_data(mu, node);
   assert(n->nargs == 3);
   assert(n->nargs <= MIR_INLINE_ARGS);
   assert(n->args[0].tag == MIR_TAG_ENUM);

   switch (n->args[0].id) {
   case MIR_CMP_EQ:
   case MIR_CMP_NEQ:
      gvn_commutative(mu, node, block, opt, 1);
      break;
   default:
      gvn_generic(mu, node, block, opt);
      break;
   }
}

static void gvn_logical(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                        mir_optim_t *opt)
{
   const node_data_t *n = mir_node_data(mu, node);
   assert(n->nargs == 2);
   assert(n->nargs <= MIR_INLINE_ARGS);

   if (gvn_tracked(n->args[0]) && gvn_tracked(n->args[1])) {
      const valnum_t vn0 = gvn_get_value(n->args[0], opt->gvn);
      const valnum_t vn1 = gvn_get_value(n->args[1], opt->gvn);
      if (vn0 == vn1) {
         switch (n->op) {
         case MIR_OP_AND:   // X & X ==> X
         case MIR_OP_OR:    // X | X ==> X
            opt->gvn->nodevn[node.id] = vn0;
            return;
         default:
            should_not_reach_here();
         }
      }
   }

   gvn_commutative(mu, node, block, opt, 0);
}

static void gvn_phi(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                    mir_optim_t *opt)
{
   const node_data_t *n = mir_node_data(mu, node);
   assert(n->nargs >= 2);

   const mir_value_t *args = mir_get_args(mu, n);

   if (!gvn_tracked(args[1]))
      return;

   valnum_t vn = gvn_get_value(args[1], opt->gvn);

   for (int i = 3; i < n->nargs; i += 2) {
      if (gvn_get_value(args[i], opt->gvn) != vn)
         return;
   }

   opt->gvn->nodevn[node.id] = vn;
}

static void gvn_unpack(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                       mir_optim_t *opt)
{
   const node_data_t *n = mir_node_data(mu, node);
   if (mir_is_null(n->type))
      return;   // Unpack into memory

   gvn_generic(mu, node, block, opt);
}

#define GVN_INST_VAR_MAX_DIST 64u

static void gvn_store(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                      unsigned pos, mir_optim_t *opt)
{
   mir_value_t dest = mir_get_arg(mu, node, 0);

   if (dest.tag == MIR_TAG_VAR) {
      mir_value_t src = mir_get_arg(mu, node, 1);
      opt->gvn->varvn[dest.id] = gvn_get_value(src, opt->gvn);
      opt->gvn->varpos[dest.id] = pos;
   }
   else {
      // May alias any variable
      for (int i = 0; i < mu->vars.count; i++)
         opt->gvn->varvn[i] = VN_INVALID;
   }
}

static void gvn_load(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                     unsigned pos, mir_optim_t *opt)
{
   mir_value_t ptr = mir_get_arg(mu, node, 0);
   if (mir_get_mem(mu, ptr) == MIR_MEM_CONST)
      gvn_generic(mu, node, block, opt);
   else if (ptr.tag == MIR_TAG_VAR) {
      const valnum_t vn = gvn_get_value(ptr, opt->gvn);
      // Avoid forwarding distant loads of persistent instance variables (e.g.,
      // thousands of signals initialized at the top and bound at the bottom),
      // which extends every live range across the entire init function.
      const bool skip_distant_inst =
         mu->kind == MIR_UNIT_INSTANCE
         && !(mir_get_var_flags(mu, ptr) & MIR_VAR_TEMP)
         && (pos - opt->gvn->varpos[ptr.id] > GVN_INST_VAR_MAX_DIST);
      if (vn != VN_INVALID && !skip_distant_inst)
         opt->gvn->nodevn[node.id] = vn;
      else
         opt->gvn->nodevn[node.id] = gvn_new_value(node, opt->gvn);
   }
   else
      opt->gvn->nodevn[node.id] = gvn_new_value(node, opt->gvn);
}

static void gvn_fcall(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                      mir_optim_t *opt)
{
   const node_data_t *n = mir_node_data(mu, node);

   // The function can write to a variable whose address is passed
   const mir_value_t *args = mir_get_args(mu, n);
   for (int i = 0; i < n->nargs; i++) {
      if (args[i].tag == MIR_TAG_VAR)
         opt->gvn->varvn[args[i].id] = VN_INVALID;
   }

   opt->gvn->nodevn[node.id] = gvn_new_value(node, opt->gvn);
}

static void gvn_uarray_left(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                            mir_optim_t *opt)
{
   mir_value_t array = mir_get_arg(mu, node, 0);
   mir_value_t def = gvn_get_canon(array, opt->gvn);
   if (def.tag == MIR_TAG_NODE && mir_get_op(mu, def) == MIR_OP_WRAP) {
      const int dim = gvn_get_const(mu, node, 1);
      mir_value_t left = mir_get_arg(mu, def, 1 + dim*3);
      opt->gvn->nodevn[node.id] = gvn_get_value(left, opt->gvn);
      return;
   }

   gvn_generic(mu, node, block, opt);
}

static void gvn_uarray_right(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                            mir_optim_t *opt)
{
   mir_value_t array = mir_get_arg(mu, node, 0);
   mir_value_t def = gvn_get_canon(array, opt->gvn);
   if (def.tag == MIR_TAG_NODE && mir_get_op(mu, def) == MIR_OP_WRAP) {
      const int dim = gvn_get_const(mu, node, 1);
      mir_value_t left = mir_get_arg(mu, def, 1 + dim*3 + 1);
      opt->gvn->nodevn[node.id] = gvn_get_value(left, opt->gvn);
      return;
   }

   gvn_generic(mu, node, block, opt);
}

static void gvn_uarray_dir(mir_unit_t *mu, mir_value_t node, mir_block_t block,
                           mir_optim_t *opt)
{
   mir_value_t array = mir_get_arg(mu, node, 0);
   mir_value_t def = gvn_get_canon(array, opt->gvn);
   if (def.tag == MIR_TAG_NODE && mir_get_op(mu, def) == MIR_OP_WRAP) {
      const int dim = gvn_get_const(mu, node, 1);
      mir_value_t left = mir_get_arg(mu, def, 1 + dim*3 + 2);
      opt->gvn->nodevn[node.id] = gvn_get_value(left, opt->gvn);
      return;
   }

   gvn_generic(mu, node, block, opt);
}

static void gvn_visit_block(mir_unit_t *mu, mir_block_t block,
                            mir_optim_t *opt)
{
   if (mask_test_and_set(&opt->gvn->visited, block.id))
      return;

   for (size_t id = -1; mask_iter(&opt->cfg[block.id].dom, &id);) {
      mir_block_t dom = { .tag = MIR_TAG_BLOCK, .id = id };
      gvn_visit_block(mu, dom, opt);
   }

   for (int i = 0; i < mu->vars.count; i++)
      opt->gvn->varvn[i] = VN_INVALID;

   const block_data_t *bd = mir_block_data(mu, block);
   for (int i = 0; i < bd->num_nodes; i++) {
      mir_value_t node = { .tag = MIR_TAG_NODE, .id = bd->nodes[i] };
      switch (mir_get_op(mu, node)) {
      case MIR_OP_CMP:
         gvn_cmp(mu, node, block, opt);
         break;
      case MIR_OP_ADD:
      case MIR_OP_MUL:
         gvn_commutative(mu, node, block, opt, 0);
         break;
      case MIR_OP_SUB:
         gvn_sub(mu, node, block, opt);
         break;
      case MIR_OP_NOT:
      case MIR_OP_RESOLVED:
      case MIR_OP_SELECT:
      case MIR_OP_TERNARY:
      case MIR_OP_REM:
      case MIR_OP_MOD:
      case MIR_OP_XOR:
      case MIR_OP_ABS:
      case MIR_OP_LINK_PACKAGE:
      case MIR_OP_LINK_VAR:
      case MIR_OP_PACKAGE_INIT:
      case MIR_OP_DEBUG_LOCUS:
      case MIR_OP_UARRAY_LEN:
      case MIR_OP_RANGE_LENGTH:
      case MIR_OP_CAST:
      case MIR_OP_PACK:
      case MIR_OP_VAR_UPREF:
      case MIR_OP_CONST:
      case MIR_OP_CONST_REAL:
      case MIR_OP_CONST_VEC:
      case MIR_OP_CONST_ARRAY:
      case MIR_OP_CONST_BYTES:
      case MIR_OP_ADDRESS_OF:
      case MIR_OP_BINARY:
      case MIR_OP_UNARY:
      case MIR_OP_CLOSURE:
      case MIR_OP_RESOLUTION_WRAPPER:
      case MIR_OP_CONTEXT_UPREF:
      case MIR_OP_UNWRAP:
      case MIR_OP_INSERT:
      case MIR_OP_NULL:
      case MIR_OP_FUNCTION_TRIGGER:
      case MIR_OP_LEVEL_TRIGGER:
      case MIR_OP_OR_TRIGGER:
      case MIR_OP_ALL:
      case MIR_OP_RECORD_REF:
      case MIR_OP_ARRAY_REF:
      case MIR_OP_TABLE_REF:
      case MIR_OP_TEST:
      case MIR_OP_DEFINED:
      case MIR_OP_EXTRACT:
      case MIR_OP_NEG:
      case MIR_OP_WRAP:
      case MIR_OP_DIV:
      case MIR_OP_EXP:
      case MIR_OP_TRAP_ADD:
      case MIR_OP_TRAP_SUB:
      case MIR_OP_TRAP_MUL:
      case MIR_OP_TRAP_EXP:
      case MIR_OP_TRAP_NEG:
      case MIR_OP_BIND_EXTERNAL:
         gvn_generic(mu, node, block, opt);
         break;
      case MIR_OP_UARRAY_LEFT:
         gvn_uarray_left(mu, node, block, opt);
         break;
      case MIR_OP_UARRAY_RIGHT:
         gvn_uarray_right(mu, node, block, opt);
         break;
      case MIR_OP_UARRAY_DIR:
         gvn_uarray_dir(mu, node, block, opt);
         break;
      case MIR_OP_AND:
      case MIR_OP_OR:
         gvn_logical(mu, node, block, opt);
         break;
      case MIR_OP_PHI:
         gvn_phi(mu, node, block, opt);
         break;
      case MIR_OP_UNPACK:
         gvn_unpack(mu, node, block, opt);
         break;
      case MIR_OP_STORE:
         gvn_store(mu, node, block, i, opt);
         break;
      case MIR_OP_LOAD:
         gvn_load(mu, node, block, i, opt);
         break;
      case MIR_OP_FCALL:
         gvn_fcall(mu, node, block, opt);
         break;
      case MIR_OP_INIT_SIGNAL:
      case MIR_OP_PROTECTED_INIT:
      case MIR_OP_INSTANCE_INIT:
      case MIR_OP_GET_COUNTERS:
      case MIR_OP_SYSCALL:
      case MIR_OP_ALLOC:
      case MIR_OP_NEW:
      case MIR_OP_LAST_VALUE:
      case MIR_OP_LOAD_PACKED:
      case MIR_OP_ISLAND_LOAD:
      case MIR_OP_ISLAND_LOAD_PACKED:
      case MIR_OP_LAST_EVENT:
      case MIR_OP_LAST_ACTIVE:
      case MIR_OP_EVENT:
      case MIR_OP_ACTIVE:
         opt->gvn->nodevn[node.id] = gvn_new_value(node, opt->gvn);
         break;
      default:
         break;
      }
   }
}

static void mir_do_gvn(mir_unit_t *mu, mir_optim_t *opt)
{
   const size_t tabsz = next_power_of_2(mu->num_nodes * 2);
   const size_t total_vns = mu->num_nodes + mu->params.count + mu->vars.count;
   valnum_t *vnmap = xmalloc_array(total_vns, sizeof(gvn_tab_t));

   opt->gvn = xcalloc_flex(sizeof(gvn_state_t), tabsz, sizeof(gvn_tab_t));
   opt->gvn->tabsz   = tabsz;
   opt->gvn->nodevn  = vnmap;
   opt->gvn->paramvn = vnmap + mu->num_nodes;
   opt->gvn->varvn   = vnmap + mu->num_nodes + mu->params.count;
   opt->gvn->varpos  = xcalloc_array(mu->vars.count, sizeof(uint32_t));
   opt->gvn->maxvn   = total_vns;
   opt->gvn->canon   = xcalloc_array(opt->gvn->maxvn, sizeof(mir_value_t));

   for (int i = 0; i < mu->num_nodes; i++)
      opt->gvn->nodevn[i] = VN_INVALID;

   for (int i = 0; i < mu->params.count; i++) {
      mir_value_t param = { .tag = MIR_TAG_PARAM, .id = i };
      opt->gvn->paramvn[i] = gvn_new_value(param, opt->gvn);
   }

   for (int i = 0; i < mu->vars.count; i++)
      opt->gvn->varvn[i] = VN_INVALID;

   mask_init(&opt->gvn->visited, mu->blocks.count);

   for (int i = 0; i < mu->blocks.count; i++) {
      mir_block_t this = { .tag = MIR_TAG_BLOCK, .id = i };
      gvn_visit_block(mu, this, opt);
   }

   // Walk the blocks as nodes in removed unreachable code are not numbered
   for (int i = 0; i < mu->blocks.count; i++) {
      const block_data_t *bd = &(mu->blocks.items[i]);
      for (int k = 0; k < bd->num_nodes; k++) {
         node_data_t *n = &(mu->nodes[bd->nodes[k]]);
         const mir_value_t *args = mir_get_args(mu, n);
         for (int j = 0; j < n->nargs; j++) {
            if (args[j].tag == MIR_TAG_NODE) {
               const valnum_t vn = opt->gvn->nodevn[args[j].id];
               if (unlikely(vn == VN_INVALID)) {
                  mir_dump_optim(mu, opt);
                  fatal_trace("node %%%d has no value number", args[j].id);
               }

               mir_value_t canon = gvn_get_canon(args[j], opt->gvn);
               if (!mir_equals(canon, args[j]))
                  mir_set_arg(mu, n, j, canon);
            }
         }
      }
   }

   if (opt_get_verbose(OPT_GVN_VERBOSE, istr(mu->name)))
      mir_dump_optim(mu, opt);

   mask_free(&opt->gvn->visited);
   free(opt->gvn->varpos);
   free(vnmap);
   free(opt->gvn->canon);
   free(opt->gvn);
   opt->gvn = NULL;
}

////////////////////////////////////////////////////////////////////////////////
// Dead code elimination using liveness information

static void mir_do_dce(mir_unit_t *mu, mir_optim_t *opt)
{
   bit_mask_t live;
   mask_init(&live, mu->num_nodes);

   for (int i = mu->blocks.count - 1; i >= 0; i--) {
      mir_block_t this = { .tag = MIR_TAG_BLOCK, .id = i };
      const block_data_t *bd = mir_block_data(mu, this);

      mask_clearall(&live);
      for (size_t bit = -1; mask_iter(&(opt->cfg[i].liveout), &bit); )
         mask_set(&live, opt->global[bit]);

      for (int j = bd->num_nodes - 1; j >= 0; j--) {
         mir_value_t node = { .tag = MIR_TAG_NODE, .id = bd->nodes[j] };
         node_data_t *n = mir_node_data(mu, node);

         bool dead = false;
         if (!mir_is_null(n->type) && !mask_test(&live, node.id)) {
            switch (n->op) {
            case MIR_OP_PACKAGE_INIT:
            case MIR_OP_INSTANCE_INIT:
            case MIR_OP_COPY:
            case MIR_OP_SET: break;
            default: dead = true; break;
            }
         }

         if (dead) {
            DEBUG_ONLY(const mir_op_t op = n->op);

            mir_set_cursor(mu, this, j);
            mir_delete(mu);

            DEBUG_ONLY(mir_comment(mu, "Dead %s definition of %%%u",
                                   mir_op_string(op), node.id));
         }

         mask_clear(&live, node.id);

         const mir_value_t *args = mir_get_args(mu, n);

         for (int k = 0; k < n->nargs; k++) {
            mir_value_t arg = args[k];
            if (arg.tag == MIR_TAG_NODE)
               mask_set(&live, arg.id);
         }
      }
   }

   if (opt_get_verbose(OPT_DCE_VERBOSE, istr(mu->name)))
      mir_dump_optim(mu, opt);

   mir_compact(mu);

   mask_free(&live);
}

////////////////////////////////////////////////////////////////////////////////
// Control flow graph cleanup

static void mir_do_cfg_cleanup(mir_unit_t *mu, mir_optim_t *opt)
{
   for (int i = 0; i < mu->blocks.count; i++) {
      if (!opt->cfg[i].entry && opt->cfg[i].in.count == 0) {
         block_data_t *bd = &(mu->blocks.items[i]);

         bd->num_nodes = 0;
         bd->gap_pos = -1;

         mir_set_cursor(mu, opt->cfg[i].block, MIR_APPEND);
         mir_build_unreachable(mu, MIR_NULL_VALUE);
      }
   }

   if (opt_get_verbose(OPT_CFG_VERBOSE, istr(mu->name)))
      mir_dump_optim(mu, opt);
}

////////////////////////////////////////////////////////////////////////////////
// Virtual register allocation

static void ra_grow_range(mir_value_t value, unsigned pos, ra_state_t *ra)
{
   assert(value.tag == MIR_TAG_NODE);

   live_range_t *lrg = &(ra->lrg[value.id]);
   assert(mir_is_null(lrg->value) || mir_equals(lrg->value, value));

   lrg->value = value;
   lrg->first = MIN(lrg->first, pos);
   lrg->last = MAX(lrg->last, pos);
}

static void ra_build_lrg(mir_unit_t *mu, mir_optim_t *opt, mir_block_t block,
                         bit_mask_t *visited)
{
   if (mask_test_and_set(visited, block.id))
      return;

   const cfg_block_t *cb = &(opt->cfg[block.id]);

   const unsigned first = opt->ra->block_start[block.id];
   assert(first != UINT_MAX);

   for (size_t bit = -1; mask_iter(&cb->livein, &bit);) {
      mir_value_t node = { .tag = MIR_TAG_NODE, .id = opt->global[bit] };
      ra_grow_range(node, first, opt->ra);
   }

   const block_data_t *bd = mir_block_data(mu, block);

   for (int i = 0; i < bd->num_nodes; i++) {
      mir_value_t node = { .tag = MIR_TAG_NODE, .id = bd->nodes[i] };
      node_data_t *n = mir_node_data(mu, node);

      if (!mir_is_null(n->type))
         ra_grow_range(node, first + i, opt->ra);

      const mir_value_t *args = mir_get_args(mu, n);

      for (int j = 0; j < n->nargs; j++) {
         mir_value_t arg = args[j];
         if (arg.tag == MIR_TAG_NODE)
            ra_grow_range(arg, first + i, opt->ra);
      }
   }

   for (size_t bit = -1; mask_iter(&cb->liveout, &bit); ) {
      mir_value_t node = { .tag = MIR_TAG_NODE, .id = opt->global[bit] };
      ra_grow_range(node, first + bd->num_nodes - 1, opt->ra);
   }

   for (int i = 0; i < cb->out.count; i++) {
      mir_block_t next = cfg_get_edge(&(cb->out), i);
      ra_build_lrg(mu, opt, next, visited);
   }
}

static void ra_compute_postorder(mir_optim_t *opt, mir_block_t block,
                                 bit_mask_t *visited, mir_block_t **tailp)
{
   if (mask_test_and_set(visited, block.id))
      return;

   const cfg_block_t *cb = &(opt->cfg[block.id]);

   for (int i = 0; i < cb->out.count; i++) {
      mir_block_t next = cfg_get_edge(&(cb->out), i);
      ra_compute_postorder(opt, next, visited, tailp);
   }

   *(*tailp)++ = block;
}

typedef struct {
   live_range_t  *lrg;
   size_t         lrg_cap;
   unsigned      *cnt;
   size_t         cnt_cap;
   live_range_t  *sorted;
   size_t         sorted_cap;
   live_range_t **active;
   size_t         active_cap;
} ra_scratch_t;

static ra_scratch_t ra_scratch[MAX_THREADS];

static inline ra_scratch_t *ra_scratch_get(void)
{
   const int tid = thread_id();
   return &ra_scratch[tid >= 0 && tid < MAX_THREADS ? tid : 0];
}

static live_range_t *ra_scratch_lrg(size_t n)
{
   ra_scratch_t *rs = ra_scratch_get();
   if (n > rs->lrg_cap) {
      rs->lrg_cap = MAX(n, rs->lrg_cap * 2u);
      rs->lrg = xrealloc_array(rs->lrg, rs->lrg_cap, sizeof(live_range_t));
   }
   return rs->lrg;
}

static unsigned *ra_scratch_cnt(size_t n)
{
   ra_scratch_t *rs = ra_scratch_get();
   if (n > rs->cnt_cap) {
      rs->cnt_cap = MAX(n, rs->cnt_cap * 2u);
      rs->cnt = xrealloc_array(rs->cnt, rs->cnt_cap, sizeof(unsigned));
   }
   return rs->cnt;
}

static live_range_t *ra_scratch_sorted(size_t n)
{
   ra_scratch_t *rs = ra_scratch_get();
   if (n > rs->sorted_cap) {
      rs->sorted_cap = MAX(n, rs->sorted_cap * 2u);
      rs->sorted = xrealloc_array(rs->sorted, rs->sorted_cap,
                                  sizeof(live_range_t));
   }
   return rs->sorted;
}

static live_range_t **ra_scratch_active(size_t n)
{
   ra_scratch_t *rs = ra_scratch_get();
   if (n > rs->active_cap) {
      rs->active_cap = MAX(n, rs->active_cap * 2u);
      rs->active = xrealloc_array(rs->active, rs->active_cap,
                                  sizeof(live_range_t *));
   }
   return rs->active;
}

static inline unsigned ra_node_slots(mir_unit_t *mu, mir_type_t type)
{
   if (mir_is_null(type))
      return 1;

   const type_data_t *td = mir_type_data(mu, type);
   switch (td->class) {
   case MIR_TYPE_UARRAY:
      if (mir_get_class(mu, td->u.uarray.elem) == MIR_TYPE_SIGNAL)
         return 2 + td->u.uarray.dims * 2;
      else
         return 1 + td->u.uarray.dims * 2;
   case MIR_TYPE_SIGNAL:
      return 2;
   case MIR_TYPE_RESOLUTION:
      return 3;
   case MIR_TYPE_VEC4:
      return 2;
   default:
      return 1;
   }
}

static void mir_ra_linear_scan(mir_unit_t *mu, live_range_t *lrg,
                               unsigned total_rpo, unsigned *nlive_out)
{
   // O(N) counting sort by lrg->first in [0, total_rpo), skipping void/dead nodes
   unsigned *cnt = ra_scratch_cnt(total_rpo + 1u);
   memset(cnt, 0, (total_rpo + 1u) * sizeof(unsigned));
   for (int i = 0; i < mu->num_nodes; i++) {
      const live_range_t lr = lrg[i];
      if (!mir_is_null(lr.value)) {
         assert(lr.first < total_rpo);
         cnt[lr.first + 1u]++;
      }
   }
   for (unsigned p = 1; p <= total_rpo; p++)
      cnt[p] += cnt[p - 1u];
   const unsigned nlive = cnt[total_rpo];

   live_range_t *sorted = ra_scratch_sorted(MAX(1u, nlive));
   for (int i = 0; i < mu->num_nodes; i++) {
      const live_range_t lr = lrg[i];
      if (!mir_is_null(lr.value))
         sorted[cnt[lr.first]++] = lr;
   }
   if (nlive_out != NULL && nlive > 0
       && opt_get_verbose(OPT_RA_VERBOSE, istr(mu->name)))
      memcpy(lrg, sorted, nlive * sizeof(live_range_t));

   assert(mu->vregs == NULL);
   mu->vregs = xmalloc_array(mu->num_nodes, sizeof(mir_vreg_t));

   const mir_vreg_t null_vreg = { MIR_VREG_MAX, 0 };
   for (int i = 0; i < mu->num_nodes; i++)
      mu->vregs[i] = null_vreg;

   live_range_t **active = ra_scratch_active(MAX(1u, nlive));

   A(mir_vreg_t) free_small[9] = {};
   SCOPED_A(mir_vreg_t) free_large = AINIT;

   mir_type_t last_type = MIR_NULL_TYPE;
   unsigned last_width = 1;

   // Linear scan algorithm modified to remove spilling (min-heap on active->last)
   for (unsigned i = 0, nactive = 0; i < nlive; i++) {
      const unsigned cur_first = sorted[i].first;
      // Expire all active intervals ending strictly before cur_first
      while (nactive > 0 && active[0]->last < cur_first) {
         const live_range_t *next = active[0];
         assert(next->value.tag == MIR_TAG_NODE);
         const mir_vreg_t vr = mu->vregs[next->value.id];
         if (vr.width <= 8u)
            APUSH(free_small[vr.width], vr);
         else
            APUSH(free_large, vr);

         nactive--;
         if (nactive > 0) {
            live_range_t *last_item = active[nactive];
            int idx = 0;
            for (;;) {
               int l = idx * 2 + 1;
               if (l >= nactive)
                  break;
               int r = l + 1;
               int sm = (r < nactive && active[r]->last < active[l]->last)
                  ? r : l;
               if (last_item->last <= active[sm]->last)
                  break;
               active[idx] = active[sm];
               idx = sm;
            }
            active[idx] = last_item;
         }
      }

      const live_range_t *this = &sorted[i];
      assert(this->value.tag == MIR_TAG_NODE);

      const mir_type_t ntype = mu->nodes[this->value.id].type;
      int width;
      if (ntype.bits == last_type.bits)
         width = last_width;
      else {
         width = ra_node_slots(mu, ntype);
         last_type = ntype;
         last_width = width;
      }

      bool reused = false;
      if (width >= 0 && width <= 8) {
         if (free_small[width].count > 0) {
            mu->vregs[this->value.id] = APOP(free_small[width]);
            reused = true;
         }
      }
      else {
         for (int j = free_large.count - 1; j >= 0; j--) {
            if (free_large.items[j].width == width) {
               mu->vregs[this->value.id] = free_large.items[j];
               if (free_large.count > j + 1)
                  free_large.items[j] = free_large.items[free_large.count - 1];
               free_large.count--;
               reused = true;
               break;
            }
         }
      }

      if (!reused) {
         if (unlikely(mu->num_vregs >= MIR_VREG_MAX))
            fatal("unit %s exceeds maximum virtual registers (%u)",
                  istr(mu->name), MIR_VREG_MAX);
         if (unlikely(width > MIR_VREG_WIDTH_MAX))
            fatal("unit %s exceeds maximum virtual register width (%u)",
                  istr(mu->name), MIR_VREG_WIDTH_MAX);
         mir_vreg_t vreg = { mu->num_vregs++, width };
         mu->vregs[this->value.id] = vreg;
      }

      // Push onto active min-heap ordered by last
      assert(nactive < nlive);
      unsigned pos = nactive++;
      live_range_t *item = &sorted[i];
      while (pos > 0) {
         unsigned parent = (pos - 1) >> 1;
         if (active[parent]->last <= item->last)
            break;
         active[pos] = active[parent];
         pos = parent;
      }
      active[pos] = item;
   }

   for (int w = 0; w <= 8; w++)
      ACLEAR(free_small[w]);

   if (nlive_out != NULL)
      *nlive_out = nlive;
}

static bool mir_try_fast_single_block_ra(mir_unit_t *mu)
{
   if (mu->blocks.count == 0 || mu->num_nodes == 0)
      return false;

   const unsigned nb = mu->blocks.count;
   if (nb == 1) {
      const block_data_t *bd = &(mu->blocks.items[0]);
      if (bd->num_nodes == 0)
         return false;
      for (unsigned i = 0; i < bd->num_nodes; i++) {
         const node_data_t *n = &(mu->nodes[bd->nodes[i]]);
         switch (n->op) {
         case MIR_OP_JUMP:
         case MIR_OP_COND:
         case MIR_OP_CASE:
         case MIR_OP_WAIT:
         case MIR_OP_RESUME:
         case _MIR_DELETED_OP:
            return false;
         default:
            break;
         }
      }
      const live_range_t null_lrg = { MIR_NULL_VALUE, UINT_MAX, 0 };
      live_range_t *lrg = ra_scratch_lrg(mu->num_nodes);
      for (int i = 0; i < mu->num_nodes; i++)
         lrg[i] = null_lrg;
      for (unsigned i = 0; i < bd->num_nodes; i++) {
         const node_id_t nid = bd->nodes[i];
         const node_data_t *n = &(mu->nodes[nid]);
         if (!mir_is_null(n->type)) {
            live_range_t *r = &lrg[nid];
            r->value = (mir_value_t){ .tag = MIR_TAG_NODE, .id = nid };
            r->first = MIN(r->first, i);
            r->last  = MAX(r->last, i);
         }
         const mir_value_t *args = mir_get_args(mu, n);
         for (unsigned j = 0; j < n->nargs; j++) {
            const mir_value_t arg = args[j];
            if (arg.tag == MIR_TAG_NODE) {
               live_range_t *r = &lrg[arg.id];
               r->value = arg;
               r->first = MIN(r->first, i);
               r->last  = MAX(r->last, i);
            }
         }
      }
      mir_ra_linear_scan(mu, lrg, bd->num_nodes, NULL);
      return true;
   }

   if (nb > 256 || mu->kind == MIR_UNIT_PROCESS
       || mu->kind == MIR_UNIT_PROPERTY)
      return false;

   // Acyclic straight-line control flow with branches to return blocks
   // (the svcore _2s bail-block shape): topological linear scan is exact
   // for register assignment without building liveness bitsets.
   unsigned *indeg LOCAL = xcalloc_array(nb, sizeof(unsigned));
   unsigned *nsucc LOCAL = xcalloc_array(nb, sizeof(unsigned));
   unsigned *succ  LOCAL = xmalloc_array(nb * 2u, sizeof(unsigned));
   bool *seen LOCAL = xcalloc_array(nb, sizeof(bool));
   unsigned *queue LOCAL = xmalloc_array(nb, sizeof(unsigned));
   unsigned *order LOCAL = xmalloc_array(nb, sizeof(unsigned));

   bool ok = true;
   for (unsigned b = 0; ok && b < nb; b++) {
      const block_data_t *bd = &(mu->blocks.items[b]);
      if (bd->num_nodes == 0) {
         ok = false;
         break;
      }
      for (unsigned i = 0; i < bd->num_nodes; i++) {
         const node_data_t *n = &(mu->nodes[bd->nodes[i]]);
         switch (n->op) {
         case MIR_OP_PHI:
         case MIR_OP_CASE:
         case MIR_OP_WAIT:
         case MIR_OP_RESUME:
         case MIR_OP_PCALL:
         case _MIR_DELETED_OP:
            ok = false;
            break;
         case MIR_OP_JUMP:
         case MIR_OP_COND:
            if (i + 1u != bd->num_nodes)
               ok = false;
            break;
         default:
            break;
         }
         if (!ok)
            break;
      }
      if (!ok)
         break;
      const node_data_t *last = &(mu->nodes[bd->nodes[bd->num_nodes - 1u]]);
      if (last->op == MIR_OP_JUMP) {
         const mir_value_t *a = mir_get_args(mu, last);
         if (last->nargs < 1 || a[0].tag != MIR_TAG_BLOCK)
            ok = false;
         else {
            const unsigned t = a[0].id;
            if (t >= nb || t == b)
               ok = false;
            else {
               succ[b * 2u + nsucc[b]++] = t;
               indeg[t]++;
            }
         }
      }
      else if (last->op == MIR_OP_COND) {
         const mir_value_t *a = mir_get_args(mu, last);
         if (last->nargs < 3 || a[1].tag != MIR_TAG_BLOCK
             || a[2].tag != MIR_TAG_BLOCK)
            ok = false;
         else {
            const unsigned t1 = a[1].id, t2 = a[2].id;
            if (t1 >= nb || t2 >= nb || t1 == b || t2 == b)
               ok = false;
            else {
               succ[b * 2u + nsucc[b]++] = t1;
               succ[b * 2u + nsucc[b]++] = t2;
               indeg[t1]++;
               indeg[t2]++;
            }
         }
      }
      else if (last->op != MIR_OP_RETURN)
         ok = false;
   }
   if (ok && indeg[0] != 0)
      ok = false;
   if (ok) {
      // Reachability and acyclicity (Kahn)
      unsigned qh = 0, qt = 0;
      queue[qt++] = 0;
      seen[0] = true;
      while (qh < qt && ok) {
         const unsigned b = queue[qh++];
         for (unsigned k = 0; k < nsucc[b]; k++) {
            const unsigned t = succ[b * 2u + k];
            if (!seen[t]) {
               seen[t] = true;
               queue[qt++] = t;
            }
         }
      }
      if (qt != nb)
         ok = false;
   }
   if (ok) {
      unsigned qh = 0, qt = 0;
      for (unsigned b = 0; b < nb; b++)
         if (indeg[b] == 0) {
            if (b != 0) {
               ok = false;
               break;
            }
            queue[qt++] = b;
         }
      unsigned nout = 0;
      while (ok && qh < qt) {
         const unsigned b = queue[qh++];
         order[nout++] = b;
         for (unsigned k = 0; k < nsucc[b]; k++) {
            const unsigned t = succ[b * 2u + k];
            if (--indeg[t] == 0)
               queue[qt++] = t;
         }
      }
      if (!ok || nout != nb)
         ok = false;
   }
   if (!ok)
      return false;

   unsigned total = 0;
   for (unsigned bi = 0; bi < nb; bi++)
      total += mu->blocks.items[order[bi]].num_nodes;

   const live_range_t null_lrg = { MIR_NULL_VALUE, UINT_MAX, 0 };
   live_range_t *lrg = ra_scratch_lrg(mu->num_nodes);
   for (int i = 0; i < mu->num_nodes; i++)
      lrg[i] = null_lrg;

   unsigned pos = 0;
   for (unsigned bi = 0; bi < nb; bi++) {
      const block_data_t *bd = &(mu->blocks.items[order[bi]]);
      for (unsigned i = 0; i < bd->num_nodes; i++, pos++) {
         const node_id_t nid = bd->nodes[i];
         const node_data_t *n = &(mu->nodes[nid]);
         if (!mir_is_null(n->type)) {
            live_range_t *r = &lrg[nid];
            r->value = (mir_value_t){ .tag = MIR_TAG_NODE, .id = nid };
            r->first = MIN(r->first, pos);
            r->last  = MAX(r->last, pos);
         }
         const mir_value_t *args = mir_get_args(mu, n);
         for (unsigned j = 0; j < n->nargs; j++) {
            const mir_value_t arg = args[j];
            if (arg.tag == MIR_TAG_NODE) {
               live_range_t *r = &lrg[arg.id];
               r->value = arg;
               r->first = MIN(r->first, pos);
               r->last  = MAX(r->last, pos);
            }
         }
      }
   }

   mir_ra_linear_scan(mu, lrg, total, NULL);
   return true;
}

static void mir_do_ra(mir_unit_t *mu, mir_optim_t *opt)
{
   opt->ra = xmalloc_flex(sizeof(ra_state_t), mu->num_nodes,
                          sizeof(live_range_t));

   const live_range_t null_lrg = { MIR_NULL_VALUE, UINT_MAX, 0 };
   for (int i = 0; i < mu->num_nodes; i++)
      opt->ra->lrg[i] = null_lrg;

   bit_mask_t visited;
   mask_init(&visited, mu->blocks.count);

   mir_block_t *postorder LOCAL =
      xmalloc_array(mu->blocks.count, sizeof(mir_block_t));
   mir_block_t *tailp = postorder;

   for (int i = 0; i < mu->blocks.count; i++) {
      if (opt->cfg[i].entry) {
         mir_block_t this = { .tag = MIR_TAG_BLOCK, .id = i };
         assert(!mask_test(&visited, i));
         ra_compute_postorder(opt, this, &visited, &tailp);
      }
   }
   assert(tailp <= postorder + mu->blocks.count);

   opt->ra->block_start = xmalloc_array(mu->blocks.count, sizeof(unsigned));
   for (int i = 0; i < mu->blocks.count; i++)
      opt->ra->block_start[i] = UINT_MAX;

   // Number nodes in reverse post-order
   unsigned total_rpo = 0;
   for (int i = tailp - postorder - 1; i >= 0; i--) {
      mir_block_t this = postorder[i];
      opt->ra->block_start[this.id] = total_rpo;
      total_rpo += mir_block_data(mu, this)->num_nodes;
   }

   mask_clearall(&visited);

   for (int i = 0; i < mu->blocks.count; i++) {
      if (opt->cfg[i].entry) {
         mir_block_t this = { .tag = MIR_TAG_BLOCK, .id = i };
         assert(!mask_test(&visited, i));
         ra_build_lrg(mu, opt, this, &visited);
      }
   }

   mask_free(&visited);

   unsigned nlive = 0;
   mir_ra_linear_scan(mu, opt->ra->lrg, total_rpo, &nlive);

   if (opt_get_verbose(OPT_RA_VERBOSE, istr(mu->name))) {
      for (int i = (int)nlive; i < mu->num_nodes; i++)
         opt->ra->lrg[i] = null_lrg;
      mir_dump_optim(mu, opt);
   }

   free(opt->ra->block_start);
   free(opt->ra);
   opt->ra = NULL;
}

////////////////////////////////////////////////////////////////////////////////
// Debugging

// LCOV_EXCL_START /////////////////////////////////////////////////////////////

static void dump_node_set(const mir_optim_t *opt, const bit_mask_t *mask,
                          const char *tag)
{
   if (mask_popcount(mask) == 0)
      return;

   printf(" %s:{", tag);
   for (size_t bit = -1, nth = 0; mask_iter(mask, &bit); nth++)
      printf("%s%%%u", nth++ > 0 ? "," : "", opt->global[bit]);
   printf("}");
}

static int begin_block_cb(mir_unit_t *mu, mir_block_t block, int col, void *ctx)
{
   const mir_optim_t *opt = ctx;

   if (opt->cfg == NULL)
      return 0;

   const cfg_block_t *cb = &(opt->cfg[block.id]);
   nvc_printf("$cyan$//");

   if (cb->entry) printf(" entry");

   if (cb->in.count > 0) {
      printf(" in:");
      for (int i = 0; i < cb->in.count; i++)
         printf("%s%d", i > 0 ? "," : "", cfg_get_edge(&cb->in, i).id);

   }
   else if (!cb->entry)
      printf(" unreachable");

   if (cb->out.count > 0) {
      printf(" out:");
      for (int i = 0; i < cb->out.count; i++)
         printf("%s%d", i > 0 ? "," : "", cfg_get_edge(&cb->out, i).id);
   }

   if (cb->dom.size > 0) {
      printf(" dom:");

      for (size_t bit = -1, nth = 0; mask_iter(&(cb->dom), &bit); nth++)
         printf("%s%zd", nth > 0 ? "," : "", bit);
   }

   if (cb->livein.size > 0) {
      dump_node_set(opt, &cb->livein, "livein");
      dump_node_set(opt, &cb->liveout, "liveout");
   }

   if (cb->returns) printf(" returns");
   if (cb->aborts) printf(" aborts");

   nvc_printf("$$\n%*.s", col, "");

   return 0;
}

static int value_cb(mir_unit_t *mu, mir_value_t value, void *ctx)
{
   const mir_optim_t *opt = ctx;
   int col = 0;

   if (opt->gvn != NULL && gvn_tracked(value)) {
      col += nvc_printf("$!black$(");

      if (value.tag == MIR_TAG_NODE) {
         const node_data_t *n = mir_node_data(mu, value);
         col += printf("%08x:", gvn_hash_node(mu, n, opt->gvn));
      }

      valnum_t vn = gvn_get_value(value, opt->gvn);
      if (vn == VN_INVALID)
         col += printf("-");
      else
         col += printf("%u", vn);

      col += nvc_printf(")$$");
   }

   if (opt->ra != NULL && value.tag == MIR_TAG_NODE) {
      const live_range_t *lrg = NULL;
      for (int i = 0; i < mu->num_nodes; i++) {
         if (mir_equals(opt->ra->lrg[i].value, value)) {
            lrg = &(opt->ra->lrg[i]);
            break;
         }
      }

      col += nvc_printf("$!black$[");

      if (lrg == NULL)
         col += nvc_printf("?");
      else
         col += nvc_printf("%u..%u", lrg->first, lrg->last);

      if (mu->vregs != NULL && mu->vregs[value.id].first != MIR_VREG_MAX) {
         col += printf(" => V%u", mu->vregs[value.id].first);
         if (mu->vregs[value.id].width != 1)
            col += printf("(%u)", mu->vregs[value.id].width);
      }

      col += nvc_printf("]$$");
   }

   return col;
}

static void mir_dump_optim(mir_unit_t *mu, mir_optim_t *an)
{
   const mir_annotate_t cb = {
      .begin_block = begin_block_cb,
      .value = value_cb,
   };

   mir_annotate(mu, &cb, an);
}

// LCOV_EXCL_STOP //////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////
// Public interface

void mir_optimise(mir_unit_t *mu, mir_pass_t passes)
{
   if ((passes & ~(MIR_PASS_CFG | MIR_PASS_RA)) == 0
       && (passes & MIR_PASS_RA)
       && !opt_get_verbose(OPT_CFG_VERBOSE, istr(mu->name))
       && !opt_get_verbose(OPT_RA_VERBOSE, istr(mu->name))
       && mir_try_fast_single_block_ra(mu))
      return;

   mir_optim_t opt = {};

   const mir_pass_t need_dom = MIR_PASS_GVN;
   const mir_pass_t need_liveness = MIR_PASS_DCE | MIR_PASS_RA;
   const mir_pass_t need_cfg = need_dom | need_liveness | MIR_PASS_CFG;

   if (passes & need_cfg)
      opt.cfg = mir_get_cfg(mu);

   if (passes & MIR_PASS_CFG)
      mir_do_cfg_cleanup(mu, &opt);

   if (passes & need_dom)
      mir_dominator_tree(mu, opt.cfg);

   if (passes & MIR_PASS_GVN)
      mir_do_gvn(mu, &opt);

   if (passes & need_liveness)
      mir_do_liveness(mu, &opt);

   if (passes & MIR_PASS_DCE)
      mir_do_dce(mu, &opt);

   if (passes & MIR_PASS_RA)
      mir_do_ra(mu, &opt);

   if (passes & need_cfg)
      mir_free_cfg(mu, opt.cfg);

   free(opt.global);
}
