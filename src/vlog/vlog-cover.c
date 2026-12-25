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
#include "cov/cov-api.h"
#include "fsm.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "lib.h"
#include "protect.h"
#include "thread.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

// Code coverage for the statements and branches of a Verilog instance.  The
// walk below runs in two modes over the same code: create makes the scopes
// and items of an instance in the coverage database when it is elaborated,
// and bind finds them again when the body is lowered, remembering the
// counter tag of each syntax node so that the lowering can ask for it.  The
// tags are relative to the instance so one body serves all its instances.

typedef struct _lazy_cscope lazy_cscope_t;

typedef struct _lazy_cscope {
   lazy_cscope_t *parent;
   cover_obj_t    cscope;
   vlog_node_t    node;
   ident_t        name;
   bool           resolved;
   unsigned       nstmt;
   unsigned       nexpr;
   unsigned       nitem[NUM_COVER_KINDS];
} lazy_cscope_t;

// The tags of the items of each body.  Bodies of instances with different
// parameters or coverage specifications share syntax nodes but not tags.
typedef struct {
   hash_t *stmt;
   hash_t *branch;
   hash_t *expr;
   hash_t *toggle;
   hash_t *assert;
   hash_t *func;
   hash_t *state;
   hset_t *subrs;   // Subroutines with at least one bound stmt/branch/expr tag
} body_tags_t;

typedef struct {
   file_ref_t file_ref;
   int        start;
   int        end;
} ignore_range_t;

typedef struct {
   cover_data_t *db;
   cover_obj_t   inst;
   bool          bind;
   body_tags_t  *tags;
   vlog_node_t   cur_subr;     // Enclosing subroutine being walked
   unsigned      item_count;   // Number of stmt/branch items seen
   A(ignore_range_t) ignore;   // Lines with coverage turned off
} vlog_cover_t;

typedef struct {
   uint32_t tag;
   uint32_t count;
} toggle_info_t;

static hash_t       *body_maps = NULL;   // Name of body/unit to body_tags_t
static cover_data_t *active_db = NULL;   // Database for lazy unit binding
static nvc_lock_t    cover_lock = 0;

static body_tags_t *vlog_cover_body_tags(ident_t body, bool create)
{
   assert_lock_held(&cover_lock);

   if (body_maps == NULL) {
      if (!create)
         return NULL;
      body_maps = hash_new(64);
   }

   body_tags_t *bt = hash_get(body_maps, body);
   if (bt == NULL && create) {
      bt = xcalloc(sizeof(body_tags_t));
      hash_put(body_maps, body, bt);
   }

   return bt;
}

static void vlog_cover_stmt_list(vlog_cover_t *g, vlog_node_t v,
                                 lazy_cscope_t *parent);

static bool vlog_cover_is_off(vlog_cover_t *g, const loc_t *loc)
{
   // Coverage is off after a comment saying so up to the one which turns
   // it on again

   for (int i = 0; i < g->ignore.count; i++) {
      const ignore_range_t *ir = &(g->ignore.items[i]);
      if (ir->file_ref == loc->file_ref && loc->first_line > ir->start
          && loc->first_line <= ir->end)
         return true;
   }

   return false;
}

static void vlog_cover_note_subr(vlog_cover_t *g)
{
   g->item_count++;

   if (g->bind && g->tags != NULL && g->cur_subr != NULL) {
      if (g->tags->subrs == NULL)
         g->tags->subrs = hset_new(32);
      hset_insert(g->tags->subrs, g->cur_subr);
   }
}

static void vlog_cover_find_ignored(vlog_cover_t *g, vlog_node_t body)
{
   if (vlog_kind(body) != V_INST_BODY)
      return;

   const int npragmas = vlog_pragmas(body);
   bool on = true;
   for (int i = 0; i < npragmas; i++) {
      vlog_node_t p = vlog_pragma(body, i);
      if (vlog_kind(p) != V_ATTR_INST
          || vlog_ident(p) != ident_new("$coverage"))
         continue;

      const loc_t *loc = vlog_loc(p);
      const bool turn_on = vlog_ident2(p) == ident_new("on");
      if (!turn_on && on) {
         ignore_range_t ir = { loc->file_ref, loc->first_line, INT_MAX };
         APUSH(g->ignore, ir);
         on = false;
      }
      else if (turn_on && !on) {
         g->ignore.items[g->ignore.count - 1].end = loc->first_line;
         on = true;
      }
   }
}

static lazy_cscope_t lazy_cover_scope(vlog_node_t v, lazy_cscope_t *parent,
                                      ident_t name)
{
   lazy_cscope_t lcs = {
      .parent = parent,
      .cscope = COVER_NULL_OBJ,
      .node   = v,
      .name   = name,
   };
   return lcs;
}

static cover_obj_t get_cover_scope(vlog_cover_t *g, lazy_cscope_t *lcs)
{
   if (lcs->resolved)
      return lcs->cscope;

   cover_obj_t parent = get_cover_scope(g, lcs->parent);
   lcs->resolved = true;

   if (cover_is_null(parent))
      return lcs->cscope = COVER_NULL_OBJ;
   else if (g->bind)
      return lcs->cscope = cover_get_child(g->db, parent, lcs->name);
   else if (!cover_scope_emitted(g->db, parent)
            && loc_is_protected(vlog_loc(lcs->node)))
      return lcs->cscope = COVER_NULL_OBJ;

   // A condition or item without a location is where the scope above it is
   loc_t loc = *vlog_loc(lcs->node);
   if (loc.file_ref == FILE_INVALID)
      loc = cover_get_loc(g->db, parent, COV_ATTR_LOC);

   return lcs->cscope = cover_scope_new(g->db, g->inst, parent, CSCOPE_NONE,
                                        lcs->name, loc);
}

static void vlog_cover_remember(hash_t **map, vlog_node_t v, uint32_t tag)
{
   if (*map == NULL)
      *map = hash_new(256);

#ifdef DEBUG
   void *old = hash_get(*map, v);
   if (old != NULL && (uintptr_t)old != (uintptr_t)tag + 1)
      fatal_trace("inconsistent coverage tags for %s at %s:%d",
                  vlog_kind_str(vlog_kind(v)), loc_file_str(vlog_loc(v)),
                  vlog_loc(v)->first_line);
#endif

   hash_put(*map, v, (void *)((uintptr_t)tag + 1));
}

static cover_obj_t vlog_cover_item(vlog_cover_t *g, lazy_cscope_t *lcs,
                                   cover_item_kind_t kind, const loc_t *loc,
                                   int nbins)
{
   cover_obj_t cs = get_cover_scope(g, lcs);
   if (cover_is_null(cs))
      return COVER_NULL_OBJ;

   cover_obj_t item;
   if (g->bind)
      item = cover_get_item(g->db, cs, kind, lcs->nitem[kind]);
   else
      item = cover_item_new(g->db, cs, kind, *loc, nbins);

   if (!cover_is_null(item))
      lcs->nitem[kind]++;

   return item;
}

static void vlog_cover_flag_bins(vlog_cover_t *g, cover_obj_t item,
                                 const cover_flags_t *flags, int nbins,
                                 int expr)
{
   cover_obj_t bins[2];
   assert(nbins <= ARRAY_LEN(bins));
   cover_rel(g->db, item, COV_REL_BINS, 0, bins, nbins);

   for (int i = 0; i < nbins; i++) {
      cover_put_flags(g->db, bins[i], flags[i]);

      ident_t suffix = ident_new(cover_bmask_to_bin_str(flags[i]));
      ident_t prefix = cover_get_ident(g->db, bins[i], COV_ATTR_HIER);

      // A conditional operator is named after its place in the statement
      // without a scope of its own as for expressions in VHDL
      if (expr >= 0)
         prefix = ident_sprintf("%s._E%d", istr(prefix), expr);

      cover_put_ident(g->db, bins[i], COV_ATTR_HIER,
                      ident_prefix(prefix, suffix, '.'));
   }
}

static vlog_node_t vlog_cover_property_stmt(vlog_node_t p)
{
   // An always process made for a concurrent assertion (possibly preceded
   // by a $__sample capture timing block for hierarchical references)

   if (vlog_kind(p) != V_ALWAYS)
      return NULL;

   const int n = vlog_stmts(p);
   vlog_node_t timing = NULL;
   if (n == 1)
      timing = vlog_stmt(p, 0);
   else if (n == 2) {
      vlog_node_t s0 = vlog_stmt(p, 0);
      if (vlog_kind(s0) == V_TIMING && vlog_stmts(s0) == 1) {
         vlog_node_t call = vlog_stmt(s0, 0);
         if (vlog_kind(call) == V_SYS_TCALL
             && vlog_ident(call) == ident_new("$__sample"))
            timing = vlog_stmt(p, 1);
      }
   }

   if (timing == NULL || vlog_kind(timing) != V_TIMING || vlog_stmts(timing) < 1)
      return NULL;

   vlog_node_t s1 = vlog_stmt(timing, 0);
   switch (vlog_kind(s1)) {
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      return vlog_has_value(s1) && vlog_kind(vlog_value(s1)) == V_PROP_SPEC
         ? s1 : NULL;
   default:
      return NULL;
   }
}

static void vlog_cover_assert_item(vlog_cover_t *g, vlog_node_t v,
                                   lazy_cscope_t *lcs)
{
   if (vlog_subkind(v) == V_ASSERT_PROCEDURAL
       || vlog_subkind(v) == V_ASSERT_PROCEDURAL_HOISTED
       || vlog_subkind(v) == V_ASSERT_RESTRICT)
      return;

   const loc_t *loc = vlog_loc(v);
   if (loc_invalid_p(loc) || vlog_cover_is_off(g, loc))
      return;

   const vlog_kind_t vk = vlog_kind(v);
   const bool is_prop =
      vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_PROP_SPEC;

   ident_t label = vlog_has_ident(v) ? vlog_ident(v) : NULL;
   if (label == NULL && lcs->parent != NULL && lcs->parent->node != NULL
       && vlog_kind(lcs->parent->node) == V_SEQ_BLOCK
       && vlog_has_ident(lcs->parent->node)
       && vlog_stmts(lcs->parent->node) == 1)
      label = vlog_ident(lcs->parent->node);

   if (vk == V_COVER) {
      if (!cover_enabled(g->db, COVER_MASK_FUNCTIONAL))
         return;

      cover_obj_t item =
         vlog_cover_item(g, lcs, COV_ITEM_FUNCTIONAL, loc, 1);
      if (cover_is_null(item))
         return;

      if (g->bind) {
         cover_obj_t bin = cover_at(g->db, item, COV_REL_BINS, 0);
         vlog_cover_remember(&g->tags->func, v, cover_get_tag(g->db, bin));
         return;
      }

      cover_put_u32(g->db, item, COV_ATTR_SOURCE,
                    is_prop ? COV_SRC_SVA_COVER : COV_SRC_IMMEDIATE_COVER);
      if (label != NULL)
         cover_put_ident(g->db, item, COV_ATTR_FUNC_NAME, label);
   }
   else {
      if (!cover_enabled(g->db, COVER_MASK_ASSERTION))
         return;

      cover_obj_t item =
         vlog_cover_item(g, lcs, COV_ITEM_ASSERTION, loc, 5);
      if (cover_is_null(item))
         return;

      if (g->bind) {
         cover_obj_t bin = cover_at(g->db, item, COV_REL_BINS, 0);
         vlog_cover_remember(&g->tags->assert, v, cover_get_tag(g->db, bin));
         return;
      }

      cover_init_assert_bins(g->db, item, NULL);

      cover_src_t src;
      if (vlog_subkind(v) == V_ASSERT_EXPECT)
         src = COV_SRC_SVA_EXPECT;
      else if (is_prop)
         src = vk == V_ASSUME ? COV_SRC_SVA_ASSUME : COV_SRC_SVA_ASSERT;
      else
         src = vk == V_ASSUME ? COV_SRC_IMMEDIATE_ASSUME
                              : COV_SRC_IMMEDIATE_ASSERT;

      cover_put_u32(g->db, item, COV_ATTR_SOURCE, src);
      if (label != NULL)
         cover_put_ident(g->db, item, COV_ATTR_FUNC_NAME, label);
   }
}

static void vlog_cover_deferred_walk(vlog_cover_t *g, vlog_node_t v,
                                     lazy_cscope_t *parent)
{
   const vlog_kind_t k = vlog_kind(v);
   if (k == V_ASSERT || k == V_ASSUME || k == V_COVER) {
      lazy_cscope_t lcs = lazy_cover_scope(
         v, parent,
         vlog_has_ident(v) && vlog_ident(v) != NULL
            ? vlog_ident(v) : vlog_cover_scope_name(v, parent->nstmt++));
      vlog_cover_assert_item(g, v, &lcs);
      return;
   }

   switch (k) {
   case V_ALWAYS:
   case V_TIMING:
   case V_SEQ_BLOCK:
   case V_WHILE:
   case V_FORK:
   case V_COND:
      {
         const int nstmts = vlog_stmts(v);
         for (int i = 0; i < nstmts; i++)
            vlog_cover_deferred_walk(g, vlog_stmt(v, i), parent);
      }
      break;
   case V_IF:
      {
         const int nconds = vlog_conds(v);
         for (int i = 0; i < nconds; i++)
            vlog_cover_deferred_walk(g, vlog_cond(v, i), parent);
      }
      break;
   default:
      break;
   }
}

static bool vlog_cover_is_made_up(vlog_node_t v)
{
   // A reference to a variable made by the parser for the procedural
   // continuous assignments and forces, which has a name that cannot be
   // written in the source

   if (vlog_kind(v) != V_REF || !vlog_has_ident(v))
      return false;

   return istr(vlog_ident(v))[0] == '$';
}

static bool vlog_cover_is_pca_if(vlog_node_t s)
{
   // The check made for a release that the other kind of assignment is not
   // active: an if with one condition that tests such a variable

   if (vlog_kind(s) != V_IF || vlog_conds(s) != 1)
      return false;

   vlog_node_t c = vlog_cond(s, 0);
   if (!vlog_has_value(c))
      return false;

   vlog_node_t test = vlog_value(c);
   return vlog_kind(test) == V_BINARY && vlog_cover_is_made_up(vlog_left(test));
}

bool vlog_cover_wants_stmt(vlog_node_t s)
{
   switch (vlog_kind(s)) {
   case V_SEQ_BLOCK:
      return false;
   case V_BASSIGN:
   case V_NBASSIGN:
      // Records which procedural continuous assignment is active
      if (vlog_cover_is_made_up(vlog_target(s)))
         return false;
      break;
   case V_IF:
      if (vlog_cover_is_pca_if(s))
         return false;
      break;
   case V_SYS_TCALL:
   case V_USER_TCALL:
      // Initialisation of a package made by the parser
      if (vlog_has_ident(s)
          && ident_starts_with(vlog_ident(s), ident_new("$__init:")))
         return false;
      break;
   default:
      break;
   }

   return !loc_invalid_p(vlog_loc(s));
}

bool vlog_cover_is_body(ident_t name)
{
   if (load_acquire(&body_maps) == NULL)
      return false;

   SCOPED_LOCK(cover_lock);
   return vlog_cover_body_tags(name, false) != NULL;
}

ident_t vlog_cover_scope_name(vlog_node_t v, int nth)
{
   switch (vlog_kind(v)) {
   case V_FUNC_DECL:
   case V_TASK_DECL:
   case V_CLASS_DECL:
      return vlog_ident(v);
   case V_CONSTRUCTOR:
      return vlog_has_ident(v) ? vlog_ident(v) : ident_new("new");
   case V_SEQ_BLOCK:
   case V_FORK:
      if (vlog_has_ident(v))
         return vlog_ident(v);
      return ident_sprintf("_S%u", nth);
   case V_ALWAYS:
   case V_INITIAL:
   case V_FINAL:
   case V_ASSIGN:
      return ident_sprintf("_P%u", nth);
   case V_NET_DECL:
      return ident_sprintf("_D%s", istr(vlog_ident(v)));
   case V_COND:
      return ident_sprintf("_B%u", nth);
   case V_CASE_ITEM:
      if (vlog_params(v) == 0)
         return ident_new("_B_OTHERS");
      return ident_sprintf("_B%u", nth);
   default:
      return ident_sprintf("_S%u", nth);
   }
}

static void vlog_cover_stmt(vlog_cover_t *g, vlog_node_t s,
                            lazy_cscope_t *lcs)
{
   if (!cover_enabled(g->db, COVER_MASK_STMT) || !vlog_cover_wants_stmt(s))
      return;

   const loc_t *loc = vlog_loc(s);
   if (vlog_cover_is_off(g, loc))
      return;

   cover_obj_t item = vlog_cover_item(g, lcs, COV_ITEM_STMT, loc, 1);
   if (cover_is_null(item))
      return;

   if (g->bind) {
      cover_obj_t bin = cover_at(g->db, item, COV_REL_BINS, 0);
      vlog_cover_remember(&g->tags->stmt, s, cover_get_tag(g->db, bin));
      vlog_cover_note_subr(g);
      return;
   }

   g->item_count++;
   cover_put_loc(g->db, item, COV_ATTR_LOC, *loc);

   cover_src_t src;
   switch (vlog_kind(s)) {
   case V_IF:
      src = COV_SRC_IF_STMT;
      break;
   case V_FOREVER:
   case V_REPEAT:
   case V_WHILE:
   case V_DO_WHILE:
   case V_FOR_LOOP:
   case V_FOREACH:
      src = COV_SRC_LOOP_STMT;
      break;
   case V_TIMING:
      src = COV_SRC_WAIT;
      break;
   case V_BASSIGN:
   case V_OP_ASSIGN:
      src = COV_SRC_VAR_ASSIGN;
      break;
   case V_NBASSIGN:
   case V_ASSIGN:
      src = COV_SRC_SIGNAL_ASSIGN;
      break;
   case V_ASSERT:
   case V_ASSUME:
      src = COV_SRC_ASSERT;
      break;
   default:
      src = COV_SRC_STATEMENT;
      break;
   }

   cover_put_u32(g->db, item, COV_ATTR_SOURCE, src);
}

typedef A(ident_t) bit_names_t;

static bool vlog_cover_has_nettype(vlog_node_t type)
{
   // A net of a user-defined type does not have the representation of
   // an integral type

   for (; type != NULL && vlog_kind(type) == V_TYPE_DECL;
        type = vlog_has_type(type) ? vlog_type(type) : NULL) {
      if (vlog_flags(type) & VLOG_F_NETTYPE)
         return true;
   }

   return false;
}

static bool vlog_cover_bit_names(vlog_node_t type, const char *prefix,
                                 bit_names_t *names);

static bool vlog_cover_bit_range(vlog_node_t type, int nth, const char *prefix,
                                 bit_names_t *names)
{
   // The bits of the packed dimensions of a type from the left

   if (nth == vlog_ranges(type)) {
      if (vlog_has_type(type))
         return vlog_cover_bit_names(vlog_type(type), prefix, names);

      // A scalar has no name for its bit
      APUSH(*names, prefix[0] != '\0' ? ident_new(prefix) : NULL);
      return true;
   }

   int64_t left, right;
   if (!vlog_bounds(vlog_range(type, nth), &left, &right))
      return false;

   const int step = left >= right ? -1 : 1;

   LOCAL_TEXT_BUF tb = tb_new();
   for (int64_t i = left;; i += step) {
      tb_rewind(tb);
      tb_cat(tb, prefix);
      tb_printf(tb, "[%"PRIi64"]", i);

      if (!vlog_cover_bit_range(type, nth + 1, tb_get(tb), names))
         return false;

      if (i == right)
         break;
   }

   return true;
}

static bool vlog_cover_bit_names(vlog_node_t type, const char *prefix,
                                 bit_names_t *names)
{
   // The names of the bits of a static integral type from the left

   switch (vlog_kind(type)) {
   case V_TYPE_DECL:
   case V_ENUM_DECL:
      return vlog_cover_bit_names(vlog_type(type), prefix, names);
   case V_STRUCT_DECL:
      {
         if (!(vlog_flags(type) & VLOG_F_PACKED))
            return false;

         LOCAL_TEXT_BUF tb = tb_new();
         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t d = vlog_decl(type, i);

            tb_rewind(tb);
            tb_cat(tb, prefix);
            tb_append(tb, '.');
            tb_istr(tb, vlog_ident(d));

            if (!vlog_cover_bit_names(vlog_type(d), tb_get(tb), names))
               return false;
         }

         return ndecls > 0;
      }
   case V_UNION_DECL:
      {
         // Every member shares the same bits
         if (!(vlog_flags(type) & VLOG_F_PACKED)
             || (vlog_flags(type) & VLOG_F_TAGGED))
            return false;

         LOCAL_TEXT_BUF tb = tb_new();
         const int width = vlog_size(type);
         for (int i = width - 1; i >= 0; i--) {
            tb_rewind(tb);
            tb_cat(tb, prefix);
            tb_printf(tb, "[%d]", i);
            APUSH(*names, ident_new(tb_get(tb)));
         }

         return width > 0;
      }
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_LOGIC:
      case DT_IMPLICIT:
      case DT_INTEGER:
      case DT_TIME:
      case DT_BIT:
      case DT_INT:
      case DT_SHORTINT:
      case DT_LONGINT:
      case DT_BYTE:
         return vlog_cover_bit_range(type, 0, prefix, names);
      default:
         return false;   // Real, string, event, class handle and so on
      }
   default:
      return false;
   }
}

bool vlog_cover_toggle(ident_t body, vlog_node_t decl, uint32_t *tag,
                       unsigned *count)
{
   if (load_acquire(&body_maps) == NULL)
      return false;

   SCOPED_LOCK(cover_lock);
   body_tags_t *bt = vlog_cover_body_tags(body, false);
   if (bt == NULL || bt->toggle == NULL)
      return false;

   const toggle_info_t *ti = hash_get(bt->toggle, decl);
   if (ti == NULL)
      return false;

   *tag = ti->tag;
   *count = ti->count;
   return true;
}

static void vlog_cover_toggle_decl(vlog_cover_t *g, vlog_node_t d,
                                   lazy_cscope_t *root, bool port)
{
   if (!cover_enabled(g->db, COVER_MASK_TOGGLE))
      return;

   const loc_t *loc = vlog_loc(d);
   if (loc_invalid_p(loc) || !vlog_has_type(d) || vlog_cover_is_off(g, loc))
      return;

   vlog_node_t type = vlog_type(d);
   if (vlog_cover_has_nettype(type))
      return;

   if (vlog_sparse_is(d))
      return;

   // An array of elements is a memory
   uint64_t nelems = 1;
   int64_t mem_left = 0, mem_step = 1;
   if (vlog_ranges(d) > 0) {
      int64_t mem_right;
      if (port || vlog_ranges(d) > 1
          || !cover_enabled(g->db, COVER_MASK_TOGGLE_INCLUDE_MEMS)
          || !vlog_bounds(vlog_range(d, 0), &mem_left, &mem_right))
         return;
      mem_step = mem_left > mem_right ? -1 : 1;
      nelems = vlog_size64(d);
   }

   bit_names_t bits = AINIT;
   if (!vlog_cover_bit_names(type, "", &bits) || bits.count == 0
       || nelems == 0) {
      ACLEAR(bits);
      return;
   }

   if (nelems > UINT64_MAX / bits.count) {
      ACLEAR(bits);
      return;
   }

   const uint64_t width64 = (uint64_t)bits.count * nelems;
   if (width64 > INT32_MAX / 2
       || !cover_should_emit_array_toggle(g->db, (int)width64)) {
      ACLEAR(bits);
      return;
   }

   const unsigned width = (unsigned)width64;

   lazy_cscope_t lcs = lazy_cover_scope(d, root, vlog_ident(d));

   cover_obj_t item = vlog_cover_item(g, &lcs, COV_ITEM_TOGGLE, loc, width * 2);
   if (cover_is_null(item)) {
      ACLEAR(bits);
      return;
   }

   cover_obj_t first = cover_at(g->db, item, COV_REL_BINS, 0);

   if (g->bind) {
      if (g->tags->toggle == NULL)
         g->tags->toggle = hash_new(64);

      // Another instance of the body replaces the tags of an earlier one
      toggle_info_t *ti = hash_get(g->tags->toggle, d);
      if (ti == NULL) {
         ti = xmalloc(sizeof(toggle_info_t));
         hash_put(g->tags->toggle, d, ti);
      }

      ti->tag = cover_get_tag(g->db, first);
      ti->count = width;
      ACLEAR(bits);
      return;
   }

   // The first element of the signal is the left most bit
   const int nbits = bits.count;

   cover_obj_t parent = get_cover_scope(g, root);
   ident_t parent_hier = cover_get_ident(g->db, parent, COV_ATTR_HIER);
   cover_put_i64(g->db, item, COV_ATTR_METADATA, ident_len(parent_hier) + 1);

   cover_obj_t *bins LOCAL = xmalloc_array(width * 2, sizeof(cover_obj_t));
   cover_rel(g->db, item, COV_REL_BINS, 0, bins, width * 2);

   const cover_flags_t flags =
      port ? COV_FLAG_TOGGLE_PORT : COV_FLAG_TOGGLE_SIGNAL;
   const char *binstr[2] = {
      cover_bmask_to_bin_str(COV_FLAG_TOGGLE_TO_1),
      cover_bmask_to_bin_str(COV_FLAG_TOGGLE_TO_0),
   };

   LOCAL_TEXT_BUF tb = tb_new();
   for (unsigned i = 0; i < width; i++) {
      tb_rewind(tb);
      if (nelems > 1)
         tb_printf(tb, "[%"PRIi64"]", mem_left + mem_step * (i / nbits));
      if (bits.items[i % nbits] != NULL)
         tb_istr(tb, bits.items[i % nbits]);

      cover_obj_t *pair = bins + i * 2;

      cover_put_flags(g->db, pair[0], COV_FLAG_TOGGLE_TO_1 | flags);
      cover_put_flags(g->db, pair[1], COV_FLAG_TOGGLE_TO_0 | flags);

      for (int j = 0; j < 2; j++) {
         ident_t hier = cover_get_ident(g->db, pair[j], COV_ATTR_HIER);
         cover_put_ident(g->db, pair[j], COV_ATTR_HIER,
                         ident_sprintf("%s%s.%s", istr(hier), tb_get(tb),
                                       binstr[j]));
      }
   }

   ACLEAR(bits);
}

static void vlog_cover_branch(vlog_cover_t *g, hash_t **map, vlog_node_t key,
                              lazy_cscope_t *lcs, const loc_t *loc,
                              bool choice, cover_src_t src, bool expr)
{
   if (!cover_enabled(g->db, COVER_MASK_BRANCH) || loc_invalid_p(loc)
       || vlog_cover_is_off(g, loc))
      return;

   cover_obj_t item = vlog_cover_item(g, lcs, COV_ITEM_BRANCH, loc,
                                      choice ? 1 : 2);
   if (cover_is_null(item))
      return;

   const int nexpr = expr ? lcs->nexpr++ : 0;

   if (g->bind) {
      cover_obj_t bin = cover_at(g->db, item, COV_REL_BINS, 0);
      vlog_cover_remember(map, key, cover_get_tag(g->db, bin));
      vlog_cover_note_subr(g);
      return;
   }

   g->item_count++;
   cover_put_u32(g->db, item, COV_ATTR_SOURCE, src);

   static const cover_flags_t choice_flags[] = { COV_FLAG_CHOICE };
   static const cover_flags_t bool_flags[] = { COV_FLAG_TRUE, COV_FLAG_FALSE };

   if (choice)
      vlog_cover_flag_bins(g, item, choice_flags, 1, -1);
   else
      vlog_cover_flag_bins(g, item, bool_flags, 2, expr ? nexpr : -1);
}

typedef A(vlog_node_t) node_array_t;

static void vlog_cover_collect_cb(vlog_node_t v, void *ctx)
{
   node_array_t *list = ctx;
   APUSH(*list, v);
}

static void vlog_cover_nested_cb(vlog_node_t v, void *ctx)
{
   hset_insert(ctx, v);
}

static void vlog_cover_nested(vlog_node_t s, hset_t *set)
{
   // The ternaries in statements nested inside this one

   switch (vlog_kind(s)) {
   case V_IF:
      {
         const int nconds = vlog_conds(s);
         for (int i = 0; i < nconds; i++) {
            vlog_node_t c = vlog_cond(s, i);
            const int nstmts = vlog_stmts(c);
            for (int j = 0; j < nstmts; j++)
               vlog_visit_only(vlog_stmt(c, j), vlog_cover_nested_cb, set,
                               V_COND_EXPR);
         }
      }
      break;
   case V_CASE:
   case V_RANDCASE:
      {
         const int nitems = vlog_stmts(s);
         for (int i = 0; i < nitems; i++) {
            vlog_node_t item = vlog_stmt(s, i);
            const int nstmts = vlog_stmts(item);
            for (int j = 0; j < nstmts; j++)
               vlog_visit_only(vlog_stmt(item, j), vlog_cover_nested_cb, set,
                               V_COND_EXPR);
         }
      }
      break;
   case V_SEQ_BLOCK:
   case V_FORK:
   case V_TIMING:
   case V_FOREVER:
   case V_REPEAT:
   case V_WHILE:
   case V_DO_WHILE:
   case V_FOR_LOOP:
   case V_FOREACH:
      {
         const int nstmts = vlog_stmts(s);
         for (int i = 0; i < nstmts; i++)
            vlog_visit_only(vlog_stmt(s, i), vlog_cover_nested_cb, set,
                            V_COND_EXPR);
      }
      break;
   default:
      break;
   }
}

static void vlog_cover_ternaries(vlog_cover_t *g, vlog_node_t s,
                                 lazy_cscope_t *lcs)
{
   // Each ?: operator evaluated by this statement and not by one inside it

   if (!cover_enabled(g->db, COVER_MASK_BRANCH))
      return;

   switch (vlog_kind(s)) {
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      // A property is not evaluated as a value
      if (vlog_has_value(s) && vlog_kind(vlog_value(s)) == V_PROP_SPEC)
         return;
      break;
   default:
      break;
   }

   node_array_t all = AINIT;
   vlog_visit_only(s, vlog_cover_collect_cb, &all, V_COND_EXPR);

   if (all.count > 0) {
      hset_t *skip = hset_new(16);
      vlog_cover_nested(s, skip);

      // The expression of an event control is not evaluated as a value
      if (vlog_kind(s) == V_TIMING)
         vlog_visit_only(vlog_value(s), vlog_cover_nested_cb, skip,
                         V_COND_EXPR);

      for (int i = 0; i < all.count; i++) {
         vlog_node_t c = all.items[i];
         if (!hset_contains(skip, c))
            vlog_cover_branch(g, &g->tags->branch, c, lcs,
                              vlog_loc(vlog_value(c)), false,
                              COV_SRC_CONDITION, true);
      }

      hset_free(skip);
   }

   ACLEAR(all);
}

static bool vlog_expr_is_string(vlog_node_t v)
{
   if (vlog_kind(v) == V_STRING)
      return true;
   vlog_node_t t = vlog_get_type(v);
   return t != NULL && vlog_kind(t) == V_DATA_TYPE
      && vlog_subkind(t) == DT_STRING;
}

static bool vlog_expr_is_1bit_logic(vlog_node_t v)
{
   vlog_node_t l = vlog_left(v), r = vlog_right(v);
   return !vlog_is_real(l) && !vlog_is_real(r)
      && !vlog_expr_is_string(l) && !vlog_expr_is_string(r)
      && vlog_width(l) == 1 && vlog_width(r) == 1;
}

bool vlog_cover_expr_bins(vlog_node_t v, cover_flags_t bin_flags[4],
                          int *nbins, const char **name)
{
   switch (vlog_kind(v)) {
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_LOG_EQ:   *name = "==";  goto bool2;
      case V_BINARY_LOG_NEQ:  *name = "!=";  goto bool2;
      case V_BINARY_CASE_EQ:  *name = "==="; goto bool2;
      case V_BINARY_CASE_NEQ: *name = "!=="; goto bool2;
      case V_BINARY_WILD_EQ:  *name = "==?"; goto bool2;
      case V_BINARY_WILD_NEQ: *name = "!=?"; goto bool2;
      case V_BINARY_LT:       *name = "<";   goto bool2;
      case V_BINARY_LEQ:      *name = "<=";  goto bool2;
      case V_BINARY_GT:       *name = ">";   goto bool2;
      case V_BINARY_GEQ:      *name = ">=";  goto bool2;

      case V_BINARY_LOG_AND:
         *name = "&&";
         goto and3;

      case V_BINARY_LOG_OR:
         *name = "||";
         goto or3;

      case V_BINARY_AND:
      case V_BINARY_NAND:
         if (!vlog_expr_is_1bit_logic(v))
            return false;
         *name = vlog_subkind(v) == V_BINARY_AND ? "&" : "~&";
         goto and3;

      case V_BINARY_OR:
      case V_BINARY_NOR:
         if (!vlog_expr_is_1bit_logic(v))
            return false;
         *name = vlog_subkind(v) == V_BINARY_OR ? "|" : "~|";
         goto or3;

      case V_BINARY_XOR:
      case V_BINARY_XNOR:
         if (!vlog_expr_is_1bit_logic(v))
            return false;
         *name = vlog_subkind(v) == V_BINARY_XOR ? "^" : "~^";
         *nbins = 4;
         bin_flags[0] = COV_FLAG_00;
         bin_flags[1] = COV_FLAG_01;
         bin_flags[2] = COV_FLAG_10;
         bin_flags[3] = COV_FLAG_11;
         return true;

      default:
         return false;
      }

   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_NOT:  *name = "!";  goto bool2;
      case V_UNARY_AND:  *name = "&";  goto bool2;
      case V_UNARY_OR:   *name = "|";  goto bool2;
      case V_UNARY_XOR:  *name = "^";  goto bool2;
      case V_UNARY_NAND: *name = "~&"; goto bool2;
      case V_UNARY_NOR:  *name = "~|"; goto bool2;
      case V_UNARY_XNOR: *name = "~^"; goto bool2;
      default:           return false;
      }

   default:
      return false;
   }

bool2:
   *nbins = 2;
   bin_flags[0] = COV_FLAG_FALSE;
   bin_flags[1] = COV_FLAG_TRUE;
   return true;

and3:
   *nbins = 3;
   bin_flags[0] = COV_FLAG_01;
   bin_flags[1] = COV_FLAG_10;
   bin_flags[2] = COV_FLAG_11;
   return true;

or3:
   *nbins = 3;
   bin_flags[0] = COV_FLAG_00;
   bin_flags[1] = COV_FLAG_01;
   bin_flags[2] = COV_FLAG_10;
   return true;
}

static void vlog_cover_expr(vlog_cover_t *g, vlog_node_t e,
                            lazy_cscope_t *lcs)
{
   if (e == NULL || !cover_enabled(g->db, COVER_MASK_EXPRESSION))
      return;

   const vlog_kind_t k = vlog_kind(e);
   switch (k) {
   case V_BINARY:
   case V_UNARY:
      {
         cover_flags_t bin_flags[4] = {};
         int nbins = 0;
         const char *op_name = NULL;
         if (vlog_cover_expr_bins(e, bin_flags, &nbins, &op_name)) {
            const loc_t *loc = vlog_loc(e);
            if (!loc_invalid_p(loc) && !vlog_cover_is_off(g, loc)) {
               cover_obj_t item =
                  vlog_cover_item(g, lcs, COV_ITEM_EXPRESSION, loc, nbins);
               if (!cover_is_null(item)) {
                  const int expr_num = lcs->nexpr++;
                  cover_obj_t bins[4];
                  cover_rel(g->db, item, COV_REL_BINS, 0, bins, nbins);

                  if (g->bind) {
                     vlog_cover_remember(&g->tags->expr, e,
                                         cover_get_tag(g->db, bins[0]));
                     vlog_cover_note_subr(g);
                  }
                  else {
                     g->item_count++;
                     if (bin_flags[0] & COVER_FLAGS_LHS_RHS_BINS) {
                        const loc_t *lloc = vlog_loc(vlog_left(e));
                        const loc_t *rloc = vlog_loc(vlog_right(e));
                        if (!loc_invalid_p(lloc))
                           cover_put_loc(g->db, item, COV_ATTR_LHS_LOC, *lloc);
                        if (!loc_invalid_p(rloc))
                           cover_put_loc(g->db, item, COV_ATTR_RHS_LOC, *rloc);
                     }

                     cover_put_ident(g->db, item, COV_ATTR_FUNC_NAME,
                                     ident_new(op_name));

                     for (int i = 0; i < nbins; i++) {
                        cover_put_flags(g->db, bins[i], bin_flags[i]);
                        ident_t prefix =
                           cover_get_ident(g->db, bins[i], COV_ATTR_HIER);
                        ident_t hier =
                           ident_sprintf("%s._E%d.%s", istr(prefix), expr_num,
                                         cover_bmask_to_bin_str(bin_flags[i]));
                        cover_put_ident(g->db, bins[i], COV_ATTR_HIER, hier);
                     }
                  }
               }
            }
         }

         if (k == V_BINARY) {
            vlog_cover_expr(g, vlog_left(e), lcs);
            vlog_cover_expr(g, vlog_right(e), lcs);
         }
         else
            vlog_cover_expr(g, vlog_value(e), lcs);
      }
      break;
   case V_COND_EXPR:
      vlog_cover_expr(g, vlog_value(e), lcs);
      vlog_cover_expr(g, vlog_left(e), lcs);
      vlog_cover_expr(g, vlog_right(e), lcs);
      break;
   case V_CONCAT:
      {
         const int nparams = vlog_params(e);
         for (int i = 0; i < nparams; i++)
            vlog_cover_expr(g, vlog_param(e, i), lcs);
      }
      break;
   case V_CAST:
      if (vlog_subkind(e) != V_CAST_TYPEREF && vlog_has_value(e))
         vlog_cover_expr(g, vlog_value(e), lcs);
      break;
   default:
      break;
   }
}

static void vlog_cover_if(vlog_cover_t *g, vlog_node_t s, lazy_cscope_t *lcs)
{
   const int nconds = vlog_conds(s);
   for (int i = 0; i < nconds; i++) {
      vlog_node_t c = vlog_cond(s, i);
      lazy_cscope_t cl =
         lazy_cover_scope(c, lcs, vlog_cover_scope_name(c, i));

      if (vlog_has_value(c)) {
         vlog_node_t val = vlog_value(c);
         vlog_cover_branch(g, &g->tags->branch, c, &cl, vlog_loc(val), false,
                           COV_SRC_IF_CONDITION, false);
         vlog_cover_expr(g, val, &cl);
      }

      vlog_cover_stmt_list(g, c, &cl);
   }
}

static void vlog_cover_case(vlog_cover_t *g, vlog_node_t s,
                            lazy_cscope_t *lcs)
{
   if (vlog_has_value(s))
      vlog_cover_expr(g, vlog_value(s), lcs);

   bool has_default = false;
   const bool is_inside = vlog_subkind(s) == V_CASE_INSIDE;

   const int nitems = vlog_stmts(s);
   for (int i = 0; i < nitems; i++) {
      vlog_node_t item = vlog_stmt(s, i);
      assert(vlog_kind(item) == V_CASE_ITEM);

      lazy_cscope_t il =
         lazy_cover_scope(item, lcs, vlog_cover_scope_name(item, i));

      const int nparams = vlog_params(item);
      has_default |= nparams == 0;

      vlog_cover_branch(g, &g->tags->branch, item, &il, vlog_loc(item), true,
                        COV_SRC_CASE_CHOICE, false);

      if (!is_inside) {
         for (int j = 0; j < nparams; j++)
            vlog_cover_expr(g, vlog_param(item, j), &il);
      }

      vlog_cover_stmt_list(g, item, &il);
   }

   const vlog_flags_t flags = vlog_flags(s);
   if (!has_default
       && !(flags & (VLOG_F_UNIQUE | VLOG_F_UNIQUE0 | VLOG_F_PRIORITY))) {
      // Nothing matched: there is no item for this so make one
      lazy_cscope_t nl =
         lazy_cover_scope(s, lcs, ident_new("_B_OTHERS"));
      vlog_cover_branch(g, &g->tags->branch, s, &nl, vlog_loc(s), true,
                        COV_SRC_CASE_CHOICE, false);
   }
}

static void vlog_cover_stmt_one(vlog_cover_t *g, vlog_node_t s,
                                lazy_cscope_t *parent)
{
   const vlog_kind_t kind = vlog_kind(s);

   if (kind == V_SEQ_BLOCK && !vlog_has_ident(s)) {
      // Transparent: the statements belong to the enclosing scope
      vlog_cover_stmt_list(g, s, parent);
      return;
   }
   else if (kind == V_IF && vlog_cover_is_pca_if(s)) {
      // Made up around a release, the statement in it is the user's
      vlog_cover_stmt_list(g, vlog_cond(s, 0), parent);
      return;
   }

   lazy_cscope_t lcs =
      lazy_cover_scope(s, parent, vlog_cover_scope_name(s, parent->nstmt++));

   vlog_cover_stmt(g, s, &lcs);
   vlog_cover_ternaries(g, s, &lcs);

   switch (kind) {
   case V_BASSIGN:
   case V_NBASSIGN:
   case V_OP_ASSIGN:
      if (!vlog_cover_is_made_up(vlog_target(s)) && vlog_has_value(s))
         vlog_cover_expr(g, vlog_value(s), &lcs);
      break;
   case V_RETURN:
      if (vlog_has_value(s))
         vlog_cover_expr(g, vlog_value(s), &lcs);
      break;
   case V_WHILE:
   case V_DO_WHILE:
   case V_FOR_LOOP:
   case V_WAIT:
      if (vlog_has_value(s))
         vlog_cover_expr(g, vlog_value(s), &lcs);
      break;
   case V_SYS_TCALL:
   case V_USER_TCALL:
      if (!(vlog_has_ident(s)
            && ident_starts_with(vlog_ident(s), ident_new("$__")))) {
         const int nparams = vlog_params(s);
         for (int i = 0; i < nparams; i++)
            vlog_cover_expr(g, vlog_param(s, i), &lcs);
      }
      break;
   case V_VOID_CALL:
      if (vlog_has_value(s))
         vlog_cover_expr(g, vlog_value(s), &lcs);
      break;
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      if (vlog_has_value(s) && vlog_kind(vlog_value(s)) != V_PROP_SPEC)
         vlog_cover_expr(g, vlog_value(s), &lcs);
      break;
   default:
      break;
   }

   switch (kind) {
   case V_SEQ_BLOCK:
   case V_FORK:
   case V_TIMING:
   case V_FOREVER:
   case V_REPEAT:
   case V_WHILE:
   case V_DO_WHILE:
   case V_FOR_LOOP:
   case V_FOREACH:
      vlog_cover_stmt_list(g, s, &lcs);
      break;
   case V_IF:
      vlog_cover_if(g, s, &lcs);
      break;
   case V_CASE:
      vlog_cover_case(g, s, &lcs);
      break;
   case V_RANDCASE:
      {
         const int nitems = vlog_stmts(s);
         for (int i = 0; i < nitems; i++)
            vlog_cover_stmt_list(g, vlog_stmt(s, i), &lcs);
      }
      break;
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      vlog_cover_assert_item(g, s, &lcs);
      break;
   default:
      break;
   }
}

static void vlog_cover_stmt_list(vlog_cover_t *g, vlog_node_t v,
                                 lazy_cscope_t *parent)
{
   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++)
      vlog_cover_stmt_one(g, vlog_stmt(v, i), parent);
}

static void vlog_cover_process(vlog_cover_t *g, vlog_node_t p, int nth,
                               lazy_cscope_t *root)
{
   vlog_node_t prop = vlog_cover_property_stmt(p);
   if (prop != NULL) {
      ident_t sname = vlog_has_ident(prop) && vlog_ident(prop) != NULL
         ? vlog_ident(prop) : vlog_cover_scope_name(p, nth);
      lazy_cscope_t pl = lazy_cover_scope(p, root, sname);
      vlog_cover_assert_item(g, prop, &pl);
      return;
   }

   // Processes made to sample values for assertions have a name that
   // cannot be written in the source, except deferred assertion processes
   // ($deferred_d* / $postponed_s*d) whose inner directive carries coverage.
   if (vlog_has_ident(p) && istr(vlog_ident(p))[0] == '$') {
      const char *pname = istr(vlog_ident(p));
      const size_t plen = strlen(pname);
      if (strncmp(pname, "$deferred_d", 11) == 0
          || (strncmp(pname, "$postponed_s", 12) == 0 && plen > 12
              && pname[plen - 1] == 'd')) {
         if (cover_enabled(g->db, COVER_MASK_ASSERTION | COVER_MASK_FUNCTIONAL)) {
            lazy_cscope_t pl =
               lazy_cover_scope(p, root, vlog_cover_scope_name(p, nth));
            vlog_cover_deferred_walk(g, p, &pl);
         }
      }
      return;
   }

   lazy_cscope_t pl = lazy_cover_scope(p, root, vlog_cover_scope_name(p, nth));

   if (vlog_kind(p) == V_ASSIGN) {
      vlog_cover_stmt(g, p, &pl);
      vlog_cover_ternaries(g, p, &pl);
      vlog_cover_expr(g, vlog_value(p), &pl);
      return;
   }

   if (vlog_kind(p) == V_ALWAYS
       && (vlog_subkind(p) == V_ALWAYS_COMB_DONE
           || vlog_subkind(p) == V_ALWAYS_LATCH_DONE)) {
      // The event control at the end of the block was made up
      vlog_node_t b = vlog_stmt(p, 0);
      assert(vlog_kind(b) == V_SEQ_BLOCK);

      const int nstmts = vlog_stmts(b);
      for (int i = 0; i < nstmts - 1; i++)
         vlog_cover_stmt_one(g, vlog_stmt(b, i), &pl);
      return;
   }

   vlog_cover_stmt_list(g, p, &pl);
}

typedef struct {
   vlog_cover_t  *g;
   lazy_cscope_t *root;
   hset_t        *seen;
} fsm_cover_ctx_t;

static void vlog_cover_fsm_cb(vlog_node_t state_decl, ident_t type_name,
                              const vlog_fsm_state_t *states, unsigned nstates,
                              void *ctx)
{
   fsm_cover_ctx_t *fc = ctx;
   vlog_cover_t *g = fc->g;

   if (state_decl == NULL || nstates < 2 || hset_contains(fc->seen, state_decl))
      return;

   const loc_t *loc = vlog_loc(state_decl);
   if (loc_invalid_p(loc) || vlog_cover_is_off(g, loc))
      return;

   if (!cover_should_emit_fsm_type(g->db, type_name))
      return;

   hset_insert(fc->seen, state_decl);

   cover_obj_t set = vlog_cover_item(g, fc->root, COV_ITEM_STATE, loc,
                                     (int)nstates);
   if (cover_is_null(set))
      return;

   cover_obj_t first = cover_at(g->db, set, COV_REL_BINS, 0);

   if (g->bind) {
      if (g->tags != NULL) {
         SCOPED_LOCK(cover_lock);
         if (g->tags->state == NULL)
            g->tags->state = hash_new(8);
         const uint32_t tag = cover_get_tag(g->db, first);
         hash_put(g->tags->state, state_decl, (void *)(uintptr_t)(tag + 1));
      }
      return;
   }

   cover_obj_t *bins LOCAL = xmalloc_array(nstates, sizeof(cover_obj_t));
   cover_rel(g->db, set, COV_REL_BINS, 0, bins, nstates);

   for (unsigned i = 0; i < nstates; i++) {
      ident_t suffix = ident_prefix(ident_new("BIN_STATE"), states[i].name, '.');
      ident_t prefix = cover_get_ident(g->db, bins[i], COV_ATTR_HIER);
      cover_put_ident(g->db, bins[i], COV_ATTR_HIER,
                      ident_prefix(prefix, suffix, '.'));
      cover_put_flags(g->db, bins[i], COV_FLAG_STATE);
      cover_add_ranges(g->db, bins[i], 1);
      cover_obj_t rng = cover_at(g->db, bins[i], COV_REL_RANGES, 0);
      cover_put_i64(g->db, rng, COV_ATTR_MIN, states[i].value);
      cover_put_i64(g->db, rng, COV_ATTR_MAX, states[i].value);
   }

   cover_put_ident(g->db, set, COV_ATTR_FUNC_NAME, type_name);
   cover_put_i64(g->db, set, COV_ATTR_METADATA, 0);
}

static bool vlog_cover_is_synth_method(vlog_node_t d)
{
   if (!vlog_has_ident(d))
      return false;

   const char *name = istr(vlog_ident(d));
   if (name[0] != '_' || name[1] != '_')
      return false;

   return strcmp(name, "__cname") == 0
      || strcmp(name, "__oidn") == 0
      || strcmp(name, "__cl") == 0
      || strcmp(name, "__pn") == 0
      || strcmp(name, "__p0") == 0
      || strcmp(name, "__p1") == 0
      || strcmp(name, "__ps0") == 0
      || strcmp(name, "__ps1") == 0;
}

static void vlog_cover_subr(vlog_cover_t *g, vlog_node_t d, int nth,
                            lazy_cscope_t *parent)
{
   if (vlog_flags(d) & (VLOG_F_PURE | VLOG_F_DPI))
      return;

   // Skip compiler-synthesised helper methods (e.g. %p formatting)
   if (loc_invalid_p(vlog_loc(d)) || vlog_cover_is_synth_method(d))
      return;

   lazy_cscope_t fl =
      lazy_cover_scope(d, parent, vlog_cover_scope_name(d, nth));
   vlog_node_t prev = g->cur_subr;
   g->cur_subr = d;
   vlog_cover_stmt_list(g, d, &fl);
   g->cur_subr = prev;
}

static void vlog_cover_class_members(vlog_cover_t *g, vlog_node_t cls,
                                     lazy_cscope_t *parent);

static void vlog_cover_class(vlog_cover_t *g, vlog_node_t cls,
                             lazy_cscope_t *parent)
{
   if (vlog_flags(cls) & (VLOG_F_GENERIC | VLOG_F_SPEC))
      return;

   lazy_cscope_t cl = lazy_cover_scope(cls, parent, vlog_ident(cls));
   vlog_cover_class_members(g, cls, &cl);
}

static void vlog_cover_class_members(vlog_cover_t *g, vlog_node_t cls,
                                     lazy_cscope_t *parent)
{
   const int ndecls = vlog_decls(cls);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(cls, i);
      switch (vlog_kind(d)) {
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CONSTRUCTOR:
         vlog_cover_subr(g, d, i, parent);
         break;
      case V_CLASS_DECL:
         vlog_cover_class(g, d, parent);
         break;
      default:
         break;
      }
   }
}

static void vlog_cover_walk(vlog_node_t body, cover_data_t *db,
                            cover_obj_t cs, bool bind)
{
   assert(vlog_kind(body) == V_INST_BODY);

   if (db == NULL || cover_is_null(cs))
      return;

   if (!cover_enabled(db, COVER_MASK_STMT | COVER_MASK_BRANCH
                      | COVER_MASK_EXPRESSION | COVER_MASK_TOGGLE
                      | COVER_MASK_ASSERTION | COVER_MASK_FUNCTIONAL
                      | COVER_MASK_STATE))
      return;

   body_tags_t *tags = NULL;
   if (bind) {
      SCOPED_LOCK(cover_lock);
      tags = vlog_cover_body_tags(vlog_ident(body), true);
   }

   vlog_cover_t g = {
      .db   = db,
      .inst = cover_get_obj(db, cs, COV_ATTR_INST),
      .bind = bind,
      .tags = tags,
   };

   vlog_cover_find_ignored(&g, body);

   lazy_cscope_t root = lazy_cover_scope(body, NULL, NULL);
   root.cscope = cs;
   root.resolved = true;

   const int ndecls = vlog_decls(body);

   // The declaration of the net or variable of a port is the port
   hset_t *port_decls = hset_new(16);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
         hset_insert(port_decls, vlog_ref(d));
   }

   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      switch (vlog_kind(d)) {
      case V_PORT_DECL:
         vlog_cover_toggle_decl(&g, d, &root, true);
         break;
      case V_VAR_DECL:
         if (!hset_contains(port_decls, d))
            vlog_cover_toggle_decl(&g, d, &root, false);
         break;
      case V_FUNC_DECL:
      case V_TASK_DECL:
         vlog_cover_subr(&g, d, i, &root);
         break;
      case V_CLASS_DECL:
         vlog_cover_class(&g, d, &root);
         break;
      case V_NET_DECL:
         if (!hset_contains(port_decls, d))
            vlog_cover_toggle_decl(&g, d, &root, false);
         if (vlog_has_value(d)) {
            lazy_cscope_t dl =
               lazy_cover_scope(d, &root, vlog_cover_scope_name(d, i));
            vlog_cover_stmt(&g, d, &dl);
            vlog_cover_ternaries(&g, d, &dl);
            vlog_cover_expr(&g, vlog_value(d), &dl);
         }
         break;
      default:
         break;
      }
   }

   hset_free(port_decls);

   const int nstmts = cover_enabled(db, COVER_MASK_STMT | COVER_MASK_BRANCH
                                    | COVER_MASK_EXPRESSION
                                    | COVER_MASK_ASSERTION
                                    | COVER_MASK_FUNCTIONAL)
      ? vlog_stmts(body) : 0;
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      switch (vlog_kind(s)) {
      case V_ALWAYS:
      case V_INITIAL:
      case V_FINAL:
      case V_ASSIGN:
         vlog_cover_process(&g, s, i, &root);
         break;
      default:
         break;
      }
   }

   if (cover_enabled(db, COVER_MASK_STATE)) {
      fsm_cover_ctx_t fc = { .g = &g, .root = &root, .seen = hset_new(8) };
      vlog_fsm_collect(body, vlog_cover_fsm_cb, &fc);
      hset_free(fc.seen);
   }

   ACLEAR(g.ignore);
}

void vlog_cover_block(vlog_node_t body, cover_data_t *db, cover_obj_t cs)
{
   vlog_cover_walk(body, db, cs, false);
}

void vlog_cover_bind(vlog_node_t body, cover_data_t *db, cover_obj_t cs)
{
   vlog_cover_walk(body, db, cs, true);
}

static bool vlog_cover_walk_unit(vlog_node_t unit, cover_data_t *db,
                                 ident_t name, bool bind)
{
   if (db == NULL || unit == NULL || name == NULL)
      return false;

   if (!cover_enabled(db, COVER_MASK_STMT | COVER_MASK_BRANCH
                      | COVER_MASK_EXPRESSION))
      return false;

   cover_obj_t inst = cover_find(db, name);
   cover_obj_t cs = COVER_NULL_OBJ;

   if (bind) {
      if (cover_is_null(inst))
         return false;

      cs = cover_get_obj(db, inst, COV_ATTR_ROOT);
      if (cover_is_null(cs))
         return false;
   }
   else {
      if (!cover_is_null(inst))
         return true;

      if (loc_is_protected(vlog_loc(unit))) {
         const protect_rights_t *r =
            protect_get_rights(loc_rights_id(vlog_loc(unit)));
         if (!protect_rights_allows(r, PROT_VIS_COVER, NULL))
            return false;
      }

      ident_t lib_name = ident_until(name, '.');
      ident_t short_name = ident_from(name, '.');
      if (short_name == NULL)
         short_name = name;

      inst = cover_inst_new(db, short_name, COVER_NULL_OBJ, short_name,
                            lib_name, name);
      cs = cover_scope_new(db, inst, COVER_NULL_OBJ, CSCOPE_PACKAGE,
                           short_name, *vlog_loc(unit));
      if (!cover_scope_emitted(db, cs))
         return false;
   }

   body_tags_t *tags = NULL;
   if (bind) {
      SCOPED_LOCK(cover_lock);
      tags = vlog_cover_body_tags(name, false);
      if (tags != NULL)
         return tags->stmt != NULL || tags->branch != NULL || tags->expr != NULL;
      tags = vlog_cover_body_tags(name, true);
   }

   vlog_cover_t g = {
      .db   = db,
      .inst = inst,
      .bind = bind,
      .tags = tags,
   };

   lazy_cscope_t root = lazy_cover_scope(unit, NULL, NULL);
   root.cscope = cs;
   root.resolved = true;

   if (vlog_kind(unit) == V_CLASS_DECL) {
      if (!(vlog_flags(unit) & VLOG_F_GENERIC))
         vlog_cover_class_members(&g, unit, &root);
   }
   else {
      const int ndecls = vlog_decls(unit);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(unit, i);
         switch (vlog_kind(d)) {
         case V_FUNC_DECL:
         case V_TASK_DECL:
            vlog_cover_subr(&g, d, i, &root);
            break;
         case V_CLASS_DECL:
            vlog_cover_class(&g, d, &root);
            break;
         default:
            break;
         }
      }
   }

   return g.item_count > 0;
}

void vlog_cover_set_db(cover_data_t *db)
{
   SCOPED_LOCK(cover_lock);
   if (active_db != db) {
      active_db = db;
      if (body_maps != NULL) {
         // Free previous database's cached unit/body tag maps so a fresh
         // run in the same process never reuses stale tags.
         const void *key;
         void *val;
         for (hash_iter_t it = HASH_BEGIN;
              hash_iter(body_maps, &it, &key, &val); ) {
            body_tags_t *bt = val;
            if (bt->stmt != NULL) hash_free(bt->stmt);
            if (bt->branch != NULL) hash_free(bt->branch);
            if (bt->expr != NULL) hash_free(bt->expr);
            if (bt->toggle != NULL) {
               const void *tk;
               void *tv;
               for (hash_iter_t tit = HASH_BEGIN;
                    hash_iter(bt->toggle, &tit, &tk, &tv); )
                  free(tv);
               hash_free(bt->toggle);
            }
            if (bt->assert != NULL) hash_free(bt->assert);
            if (bt->func != NULL) hash_free(bt->func);
            if (bt->state != NULL) hash_free(bt->state);
            if (bt->subrs != NULL) hset_free(bt->subrs);
            free(bt);
         }
         hash_free(body_maps);
         body_maps = NULL;
      }
   }
}

bool vlog_cover_bind_unit(vlog_node_t unit, ident_t name)
{
   cover_data_t *db;
   {
      SCOPED_LOCK(cover_lock);
      db = active_db;
   }
   return vlog_cover_walk_unit(unit, db, name, true);
}

bool vlog_cover_unit_has_subr(ident_t name, vlog_node_t subr)
{
   if (name == NULL || subr == NULL || load_acquire(&body_maps) == NULL)
      return false;

   SCOPED_LOCK(cover_lock);
   body_tags_t *bt = vlog_cover_body_tags(name, false);
   return bt != NULL && bt->subrs != NULL && hset_contains(bt->subrs, subr);
}

typedef struct {
   ident_t     name;
   vlog_node_t node;
} cover_unit_entry_t;

typedef struct {
   cover_data_t *db;
   hash_t       *ns_scopes;
   hset_t       *seen_units;
   hset_t       *seen_trees;
   hset_t       *checked_names;
   A(cover_unit_entry_t) queue;
} cover_discover_t;

static void vlog_cover_enqueue_unit(cover_discover_t *dc, ident_t name,
                                    vlog_node_t node)
{
   if (name == NULL || node == NULL || hset_contains(dc->seen_units, name))
      return;

   hset_insert(dc->seen_units, name);
   cover_unit_entry_t ent = { .name = name, .node = node };
   APUSH(dc->queue, ent);
}

static void vlog_cover_check_scope_name(cover_discover_t *dc, ident_t full)
{
   if (full == NULL)
      return;

   const char *str = istr(full);
   size_t len = strlen(str);
   while (len > 0) {
      ident_t name = ident_new_n(str, len);
      if (hset_contains(dc->checked_names, name))
         break;
      hset_insert(dc->checked_names, name);

      if (hset_contains(dc->seen_units, name))
         break;

      if (dc->ns_scopes != NULL) {
         vlog_node_t ns = hash_get(dc->ns_scopes, name);
         if (ns != NULL) {
            vlog_cover_enqueue_unit(dc, name, ns);
            break;
         }
      }

      ident_t libn = ident_until(name, '.');
      if (libn != NULL && libn != name) {
         lib_t lib = lib_find(libn);
         if (lib != NULL) {
            object_t *obj = lib_get_generic(lib, name, NULL);
            vlog_node_t v = obj != NULL ? vlog_from_object(obj) : NULL;
            if (v != NULL && (vlog_kind(v) == V_PACKAGE
                              || vlog_kind(v) == V_NAMESPACE)) {
               vlog_cover_enqueue_unit(dc, name, v);
               break;
            }
         }
      }

      while (len > 0 && str[len - 1] != '.')
         len--;
      if (len == 0)
         break;
      len--;
   }
}

static void vlog_cover_discover_cb(vlog_node_t v, void *ctx)
{
   cover_discover_t *dc = ctx;
   const vlog_kind_t kind = vlog_kind(v);

   if (kind == V_CLASS_DECL && (vlog_flags(v) & VLOG_F_SPEC)
       && vlog_has_ident2(v))
      vlog_cover_enqueue_unit(dc, vlog_ident2(v), v);

   if (vlog_kind_has_ident2(kind) && vlog_has_ident2(v))
      vlog_cover_check_scope_name(dc, vlog_ident2(v));

   if (vlog_kind_has_ref(kind) && vlog_has_ref(v)) {
      vlog_node_t r = vlog_ref(v);
      const vlog_kind_t rkind = vlog_kind(r);
      switch (rkind) {
      case V_PACKAGE:
         vlog_cover_enqueue_unit(dc, vlog_ident(r), r);
         break;
      case V_CLASS_DECL:
         if ((vlog_flags(r) & VLOG_F_SPEC) && vlog_has_ident2(r))
            vlog_cover_enqueue_unit(dc, vlog_ident2(r), r);
         else if (vlog_has_ident2(r))
            vlog_cover_check_scope_name(dc, vlog_ident2(r));
         break;
      case V_FUNC_DECL:
      case V_TASK_DECL:
      case V_CONSTRUCTOR:
      case V_VAR_DECL:
         if (vlog_kind_has_ident2(rkind) && vlog_has_ident2(r))
            vlog_cover_check_scope_name(dc, vlog_ident2(r));
         break;
      default:
         break;
      }
   }
}

static void vlog_cover_collect_blocks(tree_t t, cover_discover_t *dc)
{
   const int ndecls = tree_decls(t);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(t, i);
      if (tree_kind(d) == T_VERILOG && vlog_kind(tree_vlog(d)) == V_NAMESPACE) {
         ident_t name = tree_ident(d);
         vlog_node_t ns = tree_vlog(d);
         if (dc->ns_scopes == NULL)
            dc->ns_scopes = hash_new(16);
         hash_put(dc->ns_scopes, name, ns);
         vlog_cover_enqueue_unit(dc, name, ns);
      }
      else if (tree_kind(d) == T_HIER && tree_subkind(d) == T_VERILOG) {
         tree_t wrap = tree_ref(d);
         if (wrap != NULL && tree_kind(wrap) == T_VERILOG) {
            vlog_node_t body = tree_vlog(wrap);
            if (body != NULL && !hset_contains(dc->seen_trees, body)) {
               hset_insert(dc->seen_trees, body);
               vlog_visit(body, vlog_cover_discover_cb, dc);
            }
         }
      }
   }

   const int nstmts = tree_stmts(t);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(t, i);
      if (tree_kind(s) == T_BLOCK)
         vlog_cover_collect_blocks(s, dc);
   }
}

void vlog_cover_design_units(tree_t top, cover_data_t *db)
{
   if (db == NULL || top == NULL
       || !cover_enabled(db, COVER_MASK_STMT | COVER_MASK_BRANCH
                         | COVER_MASK_EXPRESSION))
      return;

   cover_discover_t dc = {
      .db            = db,
      .seen_units    = hset_new(32),
      .seen_trees    = hset_new(64),
      .checked_names = hset_new(64),
   };

   vlog_cover_collect_blocks(top, &dc);

   for (unsigned i = 0; i < dc.queue.count; i++) {
      cover_unit_entry_t ent = dc.queue.items[i];
      if (!hset_contains(dc.seen_trees, ent.node)) {
         hset_insert(dc.seen_trees, ent.node);
         vlog_visit(ent.node, vlog_cover_discover_cb, &dc);
      }
      vlog_cover_walk_unit(ent.node, db, ent.name, false);
   }

   ACLEAR(dc.queue);
   if (dc.ns_scopes != NULL)
      hash_free(dc.ns_scopes);
   hset_free(dc.seen_units);
   hset_free(dc.seen_trees);
   hset_free(dc.checked_names);
}

static bool vlog_cover_lookup(hash_t *map, vlog_node_t v, uint32_t *tag)
{
   if (map == NULL)
      return false;

   void *ptr = hash_get(map, v);
   if (ptr == NULL)
      return false;

   *tag = (uintptr_t)ptr - 1;
   return true;
}

bool vlog_cover_tag(ident_t body, vlog_node_t v, cover_item_kind_t kind,
                    uint32_t *tag)
{
   if (load_acquire(&body_maps) == NULL)
      return false;

   SCOPED_LOCK(cover_lock);
   body_tags_t *bt = vlog_cover_body_tags(body, false);
   if (bt == NULL)
      return false;

   switch (kind) {
   case COV_ITEM_STMT:
      return vlog_cover_lookup(bt->stmt, v, tag);
   case COV_ITEM_BRANCH:
      return vlog_cover_lookup(bt->branch, v, tag);
   case COV_ITEM_EXPRESSION:
      return vlog_cover_lookup(bt->expr, v, tag);
   case COV_ITEM_ASSERTION:
      return vlog_cover_lookup(bt->assert, v, tag);
   case COV_ITEM_FUNCTIONAL:
      return vlog_cover_lookup(bt->func, v, tag);
   case COV_ITEM_STATE:
      return vlog_cover_lookup(bt->state, v, tag);
   default:
      return false;
   }
}
