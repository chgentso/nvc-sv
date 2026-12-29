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
#include "array.h"
#include "access.h"
#include "common.h"
#include "cov/cov-api.h"
#include "diag.h"
#include "eval.h"
#include "hash.h"
#include "jit/jit-dpi.h"
#include "lib.h"
#include "lint.h"
#include "lower.h"
#include "mask.h"
#include "mir/mir-unit.h"
#include "object.h"
#include "option.h"
#include "phase.h"
#include "protect.h"
#include "sdf/sdf-annot.h"
#include "sdf/sdf-util.h"
#include "printf.h"
#include "psl/psl-phase.h"
#include "rt/model.h"
#include "rt/structs.h"
#include "scan.h"
#include "svcore/core-ir.h"
#include "svsim/svsim-auto.h"
#include "thread.h"
#include "type.h"
#include "vhdl/vhdl-core-lower.h"
#include "vhdl/vhdl-island.h"
#include "vhdl/vhdl-island-lower.h"
#include "vhdl/vhdl-phase.h"
#include "vlog/vlog-defs.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sdfval.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#define MAX_DEPTH 127    // Limited by vcode type indexes

typedef A(tree_t) tree_list_t;

typedef struct _elab_ctx elab_ctx_t;

typedef struct {
   tree_t      wrap;     // Holds the instance connected to the port
   tree_t      owner;    // Block owning the interface port
   tree_t      parent;   // Block where the connection was written
   vlog_node_t port;
   vlog_node_t value;    // NULL for implicit connection by name
   ident_t     effective_mp;
   loc_t       loc;
} elab_iface_conn_t;

typedef A(elab_iface_conn_t) iface_conn_list_t;

typedef struct {
   vlog_node_t block;
   vlog_node_t body;
   tree_t      where;
} elab_gen_body_t;

typedef A(elab_gen_body_t) gen_body_list_t;

typedef struct {
   tree_t        block;
   lower_unit_t *lowered;
   rt_scope_t   *scope;
   bool          eligible;
} elab_gen_island_t;

typedef A(elab_gen_island_t) gen_island_list_t;

typedef struct {
   tree_t                  where;
   hash_t                 *parents;
   hash_t                 *iface_first;
   hset_t                 *iface_values;
   const iface_conn_list_t *iface_conns;
   vlog_node_t             root;
   unsigned                gen_depth;
   unsigned                proc_depth;
} elab_href_ctx_t;
typedef struct _generic_list generic_list_t;

typedef struct {
   tree_t    unit;
   ident_t   entity;
   ident_t   arch;
   unsigned  nlabels;
   ident_t  *labels;
} elab_vunit_t;

typedef struct {
   const elab_vunit_t *vunit;
   unsigned            pos;
} elab_vunit_pending_t;

typedef struct {
   unsigned      count;
   elab_vunit_t *items;
} elab_vunit_list_t;

// Hierarchical references which are the subject of a call
static hset_t *call_values = NULL;
static hset_t *defparam_targets = NULL;

typedef struct {
   const ident_t *path;     // Instance names below this scope
   unsigned       npath;
   ident_t        param;
   vlog_node_t    value;
   vlog_node_t    where;
   bool          *passed;   // An instance on the path was found
   bool          *applied;  // The parameter was found
   const void    *home;     // Module containing the defparam
   unsigned       line;
} elab_defparam_t;

typedef struct {
   unsigned vlog_scopes;   // Verilog module and interface instances
   unsigned vhdl_procs;    // Elaborated VHDL processes
   unsigned gen_scopes;    // Verilog generate blocks
   unsigned gen_bodies;    // Distinct generate block bodies lowered
   unsigned for_copy;      // For-generate loops lowered once per iteration
   unsigned for_shared;    // For-generate loops lowered once
   unsigned missing_port_warns;
   unsigned missing_port_suppressed;
} elab_stats_t;

typedef struct {
   ident_t     parent;     // Body containing the generate construct
   vlog_node_t block;      // Generate block before it is instantiated
   int64_t     index;      // Value of the genvar if has_index
   bool        has_index;
} elab_gen_key_t;

typedef struct {
   elab_gen_key_t key;
   vlog_node_t    body;
   vlog_node_t    src;     // Instantiated block for nested constructs
   tree_t         block;
   tree_t         wrap;
} elab_gen_entry_t;

typedef struct _elab_ctx {
   const elab_ctx_t *parent;
   tree_t            out;
   object_t        **roots;
   unsigned          nroots;
   tree_t            inst;
   ident_t           dotted;
   ident_t           sdf_dotted;
   ident_t           cloned;
   lib_t             library;
   tree_t            arch;     // Enclosing architecture
   jit_t            *jit;
   unit_registry_t  *registry;
   mir_context_t    *mir;
   lower_unit_t     *lowered;
   cover_data_t     *cover;
   sdf_annot_t      *sdf;
   hash_t           *modcache;
   ghash_t          *gencache;
   hash_t           *gencheck;
   hash_t           *genids;
   hash_t           *mracache;
   hash_t           *vucache;
   const elab_vunit_pending_t *pending;
   unsigned          npending;
   bool              via_component;
   bool              shim;     // Verilog shim of a VHDL entity
   iface_conn_list_t *iface_conns;
   gen_body_list_t  *gen_bodies;
   gen_island_list_t *gen_islands;
   hash_t           *block_parents;
   hash_t           *iface_first;
   hash_t           *iface_units;
   hset_t           *iface_values;
   unsigned         *nshims;
   elab_stats_t     *stats;
   rt_model_t       *model;
   rt_scope_t       *scope;
   mem_pool_t       *pool;
   cover_obj_t       cscope;
   const elab_defparam_t *defparams;
   unsigned          ndefparams;
   const void       *dp_home;
   vlog_node_t       config;
   ident_t           cfg_path;
   vlog_node_t       cfg_liblist;
   hset_t           *d0_nets;
   unsigned          depth;
   unsigned          errors;
} elab_ctx_t;

typedef struct {
   tree_t  comp;
   tree_t *result;
   bool    verilog;
} synth_binding_params_t;

typedef struct _generic_list {
   generic_list_t *next;
   ident_t         name;
   char           *value;
} generic_list_t;

typedef struct {
   object_t   *object;
   ghash_t    *instances;
   ghash_t    *shared_instances;
   vlog_node_t empty_list;
   uint64_t    rparam_mask;
   bool        rparams_checked;
   bool        upward_checked;
   bool        upward_real;
   unsigned    count;
   unsigned    unique;
} mod_cache_t;

typedef struct _elab_instance elab_instance_t;

typedef struct _elab_instance {
   vlog_node_t      body;
   tree_t           block;
   tree_t           wrap;
   tree_t           first;
   cover_obj_t      cscope;
   bool             has_vunits;
   uint64_t         d0_mask;
   elab_instance_t *chain;   // Others with the same key, not cloned
} elab_instance_t;

static void elab_cover_inst(elab_ctx_t *ctx, ident_t block_name,
                            cover_scope_kind_t kind, const loc_t *loc);
static void elab_vhdl_block(tree_t t, const elab_ctx_t *ctx);
static void elab_vhdl_processes(tree_t t, const elab_ctx_t *ctx);
static void elab_vhdl_sub_blocks(tree_t t, const elab_ctx_t *ctx);
static void elab_verilog_sub_blocks(vlog_node_t v, const elab_ctx_t *ctx);
static void elab_verilog_processes(vlog_node_t v, const elab_ctx_t *ctx);
static void elab_decls(tree_t t, const elab_ctx_t *ctx);
static void elab_push_scope(tree_t t, elab_ctx_t *ctx);
static tree_t elab_eval_expr(tree_t t, const elab_ctx_t *ctx);
static void elab_pop_scope(elab_ctx_t *ctx);

static generic_list_t *generic_override = NULL;
static bool elab_sv_only_mode = false;
static bool elab_vhdl_vlog = false;
static bool elab_vhdl_core = false;

bool elab_vhdl_top_has_vlog(void)
{
   return elab_vhdl_vlog;
}

bool elab_vhdl_top_uses_core(void)
{
   return elab_vhdl_core;
}

static lib_t elab_find_lib(ident_t name, const elab_ctx_t *ctx)
{
   ident_t lib_name = ident_until(name, '.');
   if (lib_name == well_known(W_WORK))
      return ctx->library;
   else
      return lib_require(lib_name);
}

static tree_t elab_pick_arch(tree_t entity, const loc_t *loc,
                             const elab_ctx_t *ctx)
{
   // When an explicit architecture name is not given select the most
   // recently analysed architecture of this entity

   tree_t cached = hash_get(ctx->mracache, entity);
   if (cached != NULL)
      return cached;

   ident_t name = tree_ident(entity);
   lib_t lib = elab_find_lib(name, ctx);
   ident_t search_name =
      ident_prefix(lib_name(lib), ident_rfrom(name, '.'), '.');

   tree_t arch = find_default_arch(lib, search_name);
   if (arch == NULL)
      fatal_at(loc, "no suitable architecture for %pI", search_name);

   hash_put(ctx->mracache, entity, arch);
   return arch;
}

static tree_t elab_generic_actual(tree_t g, tree_t value)
{
   // An omitted constant generic takes its default value, which is what
   // elab_fold_generics folds the instance with, so it is the same
   // instance as one that maps the generic to that literal and different
   // from one that maps it to an expression that cannot be folded
   if (tree_kind(value) != T_OPEN || tree_class(g) != C_CONSTANT)
      return value;

   tree_t def = NULL;
   if (tree_flags(g) & TREE_F_VITAL)
      def = vital_override_generic(g);

   if (def == NULL && tree_has_value(g))
      def = tree_value(g);

   return def != NULL && is_literal(def) ? def : value;
}

static uint32_t elab_hash_vhdl_generic(tree_t g, tree_t value)
{
   value = elab_generic_actual(g, value);

   uint32_t h = ident_hash(tree_ident(g));

   switch (tree_class(g)) {
   case C_TYPE:
      h ^= (uintptr_t)tree_type(value);
      break;
   case C_FUNCTION:
   case C_PROCEDURE:
   case C_PACKAGE:
      if (tree_kind(value) == T_REF && tree_has_ref(value))
         h ^= (uintptr_t)tree_ref(value);
      break;
   case C_CONSTANT:
      // Only literal values are folded so instances with different
      // non-literal generic maps can be reused
      switch (tree_kind(value)) {
      case T_REF:
         {
            tree_t decl = tree_ref(value);
            if (tree_kind(decl) == T_ENUM_LIT)
               h ^= knuth_hash(tree_pos(decl));
         }
         break;
      case T_LITERAL:
         switch (tree_subkind(value)) {
         case L_PHYSICAL:
            h ^= ident_hash(tree_ident(value));
            // Fall-through
         case L_INT:
            h ^= mix_bits_64(tree_ival(value));
            break;
         case L_REAL:
            h ^= mix_bits_64(FLOAT_BITS(tree_dval(value)));
            break;
         default:
            should_not_reach_here();
         }
         break;
      default:
         break;
      }
      break;
   default:
      should_not_reach_here();
   }

   return h;
}

static uint32_t elab_hash_vhdl_inst(tree_t t)
{
   uint32_t h = 0;

   switch (tree_kind(t)) {
   case T_SPEC:
      {
         if (tree_has_value(t)) {
            tree_t bind = tree_value(t);
            h ^= elab_hash_vhdl_inst(bind);

            // Mapping of component to entity ports is significant
            const int nparams = tree_params(bind);
            for (int i = 0; i < nparams; i++) {
               tree_t m = tree_param(bind, i);
               if (tree_subkind(m) == P_POS) {
                  tree_t value = tree_value(m);
                  if (tree_kind(value) == T_REF)
                     h ^= (uintptr_t)tree_ref(value);
                  else
                     h ^= (uintptr_t)value;
               }
               else
                  h ^= (uintptr_t)m;   // Ignore for now
            }
         }

         if (tree_decls(t) > 0)
            h ^= (uintptr_t)t;   // Ignore for now
      }
      break;
   case T_INSTANCE:
      if (tree_has_spec(t))
         h ^= elab_hash_vhdl_inst(tree_spec(t));
      // Fall-through
   case T_BINDING:
      {
         if (!tree_has_ref(t)) {
            if (tree_has_ident(t))
               h ^= ident_hash(tree_ident(t));
            break;
         }

         tree_t unit = tree_ref(t), ent = primary_unit_of(unit);
         h ^= mix_bits_64((uintptr_t)unit);

         const int ngenmaps = tree_genmaps(t);
         for (int i = 0; i < ngenmaps; i++) {
            tree_t m = tree_genmap(t, i);
            assert(tree_subkind(m) == P_POS);

            h ^= elab_hash_vhdl_generic(tree_generic(ent, i), tree_value(m));
         }
      }
      break;
   default:
      should_not_reach_here();
   }

   return h;
}

static uint32_t elab_hash_inst(const void *key)
{
   tree_t t = tree_from_object((object_t *)key);
   if (t != NULL)
      return elab_hash_vhdl_inst(t);

   vlog_node_t v = vlog_from_object((object_t *)key);
   if (v != NULL) {
      assert(vlog_kind(v) == V_INST_LIST);

      uint32_t h = ident_hash(vlog_ident(v));

      const int nparams = vlog_params(v);
      for (int i = 0; i < nparams; i++)
         h ^= vlog_hash_node(vlog_param(v, i));

      return h;
   }

   should_not_reach_here();
}

static bool elab_cmp_vhdl_generic(tree_t g, tree_t a, tree_t b)
{
   a = elab_generic_actual(g, a);
   b = elab_generic_actual(g, b);

   switch (tree_class(g)) {
   case C_CONSTANT:
      return (!is_literal(a) && !is_literal(b)) || same_tree(a, b);
   case C_TYPE:
      return type_strict_eq(tree_type(a), tree_type(b));
   case C_FUNCTION:
   case C_PROCEDURE:
   case C_PACKAGE:
      return tree_ref(a) == tree_ref(b);
   default:
      should_not_reach_here();
   }
}

static bool elab_cmp_vhdl_inst(tree_t a, tree_t b)
{
   const tree_kind_t kind = tree_kind(a);
   if (kind != tree_kind(b))
      return false;

   switch (kind) {
   case T_SPEC:
      {
         tree_t a_bind = tree_has_value(a) ? tree_value(a) : NULL;
         tree_t b_bind = tree_has_value(b) ? tree_value(b) : NULL;

         if (a_bind != NULL && b_bind != NULL) {
            if (!elab_cmp_vhdl_inst(a_bind, b_bind))
               return false;

            const int nparams = tree_params(a_bind);
            if (tree_params(b_bind) != nparams)
               return false;

            for (int i = 0; i < nparams; i++) {
               tree_t ma = tree_param(a_bind, i);
               tree_t mb = tree_param(b_bind, i);

               if (tree_subkind(ma) != P_POS || tree_subkind(mb) != P_POS)
                  return false;

               tree_t a_value = tree_value(ma);
               tree_t b_value = tree_value(mb);

               if (tree_kind(a_value) != T_REF || tree_kind(b_value) != T_REF)
                  return false;
               else if (tree_ref(a_value) != tree_ref(b_value))
                  return false;
            }
         }
         else if (a_bind != NULL || b_bind != NULL)
            return false;

         if (tree_decls(a) > 0 || tree_decls(b) > 0)
            return false;

         return true;
      }
   case T_INSTANCE:
      {
         tree_t a_spec = tree_has_spec(a) ? tree_spec(a) : NULL;
         tree_t b_spec = tree_has_spec(b) ? tree_spec(b) : NULL;

         if (a_spec != NULL && b_spec != NULL) {
            if (!elab_cmp_vhdl_inst(tree_spec(a), tree_spec(b)))
               return false;
         }
         else if (a_spec != NULL || b_spec != NULL)
            return false;
      }
      // Fall-through
   case T_BINDING:
      {
         if (!tree_has_ref(a) || !tree_has_ref(b))
            return !tree_has_ref(a) && !tree_has_ref(b)
               && tree_has_ident(a) && tree_has_ident(b)
               && tree_ident(a) == tree_ident(b);

         tree_t unit = tree_ref(a), ent = primary_unit_of(unit);
         if (tree_ref(b) != unit)
            return false;

         const int ngenmaps = tree_genmaps(a);
         if (tree_genmaps(b) != ngenmaps)
            return false;

         for (int i = 0; i < ngenmaps; i++) {
            tree_t ma = tree_genmap(a, i);
            tree_t mb = tree_genmap(b, i);

            assert(tree_subkind(ma) == P_POS);
            assert(tree_subkind(mb) == P_POS);

            tree_t a = tree_value(ma);
            tree_t b = tree_value(mb);

            if (!elab_cmp_vhdl_generic(tree_generic(ent, i), a, b))
               return false;
         }

         return true;
      }
   default:
      should_not_reach_here();
   }
}

static bool elab_cmp_inst(const void *a, const void *b)
{
   tree_t ta = tree_from_object((object_t *)a);
   tree_t tb = tree_from_object((object_t *)b);
   if (ta != NULL && tb != NULL)
      return elab_cmp_vhdl_inst(ta, tb);

   vlog_node_t va = vlog_from_object((object_t *)a);
   vlog_node_t vb = vlog_from_object((object_t *)b);
   if (va != NULL && vb != NULL) {
      assert(vlog_kind(va) == V_INST_LIST);
      assert(vlog_kind(vb) == V_INST_LIST);

      if (vlog_ident(va) != vlog_ident(vb))
         return false;

      const int nparams = vlog_params(va);
      if (vlog_params(vb) != nparams)
         return false;

      for (int i = 0; i < nparams; i++) {
         if (!vlog_equal_node(vlog_param(va, i), vlog_param(vb, i)))
            return false;
      }

      return true;
   }

   return false;
}

static uint32_t elab_hash_gen_key(const void *key)
{
   const elab_gen_key_t *k = key;
   return ident_hash(k->parent) ^ mix_bits_64((uintptr_t)k->block)
      ^ mix_bits_64(k->index) ^ k->has_index;
}

static bool elab_cmp_gen_key(const void *a, const void *b)
{
   const elab_gen_key_t *ka = a, *kb = b;
   return ka->parent == kb->parent && ka->block == kb->block
      && ka->index == kb->index && ka->has_index == kb->has_index;
}

static mod_cache_t *elab_cached_module(object_t *obj, const elab_ctx_t *ctx)
{
   mod_cache_t *mc = hash_get(ctx->modcache, obj);
   if (mc != NULL)
      return mc;

   mc = pool_calloc(ctx->pool, sizeof(mod_cache_t));
   mc->object    = obj;
   mc->instances = ghash_new(4, elab_hash_inst, elab_cmp_inst);

   hash_put(ctx->modcache, obj, mc);
   return mc;
}

typedef struct {
   lib_t   *libs;
   unsigned count;
   unsigned max;
} elab_libset_t;

static void elab_libset_add(elab_libset_t *set, lib_t lib)
{
   if (lib == NULL)
      return;

   for (unsigned i = 0; i < set->count; i++) {
      if (set->libs[i] == lib)
         return;
   }

   if (set->count == set->max) {
      set->max = MAX(8, set->max * 2);
      set->libs = xrealloc_array(set->libs, set->max, sizeof(lib_t));
   }

   set->libs[set->count++] = lib;
}

static void elab_libset_context(elab_libset_t *set, tree_t unit,
                                const elab_ctx_t *ctx)
{
   const int nctx = tree_contexts(unit);
   for (int i = 0; i < nctx; i++) {
      tree_t c = tree_context(unit, i);
      switch (tree_kind(c)) {
      case T_LIBRARY:
      case T_USE:
         {
            ident_t name = ident_until(tree_ident(c), '.');
            if (name == well_known(W_WORK))
               elab_libset_add(set, ctx->library);
            else
               elab_libset_add(set, lib_find(name));
         }
         break;
      default:
         break;
      }
   }
}

static bool elab_all_libs_cb(lib_t lib, void *__ctx)
{
   elab_libset_add(__ctx, lib);
   return true;
}

static int elab_libset_cmp(const void *a, const void *b)
{
   return strcmp(istr(lib_name(*(const lib_t *)a)),
                 istr(lib_name(*(const lib_t *)b)));
}

static void elab_visible_libs(elab_libset_t *set, unsigned *nscope,
                              const elab_ctx_t *ctx)
{
   // The libraries searched for a unit with the same name as a component
   // without a binding indication: the work library and the libraries
   // named in library and use clauses of the enclosing design units
   // (IEEE 1076-2008 section 7.3.3) followed by all other loaded
   // libraries in name order, which does not depend on the order in
   // which libraries were loaded

   elab_libset_add(set, ctx->library);

   if (ctx->arch != NULL) {
      elab_libset_context(set, ctx->arch, ctx);
      elab_libset_context(set, tree_primary(ctx->arch), ctx);
   }

   *nscope = set->count;

   elab_libset_t all = {};
   lib_for_all(elab_all_libs_cb, &all);
   qsort(all.libs, all.count, sizeof(lib_t), elab_libset_cmp);

   for (unsigned i = 0; i < all.count; i++)
      elab_libset_add(set, all.libs[i]);

   free(all.libs);
}

static void elab_lib_has_vhdl_unit_cb(lib_t lib, ident_t ident, int kind,
                                      void *ctx)
{
   bool *found = ctx;
   if (kind == T_ENTITY || kind == T_ARCH)
      *found = true;
}

static bool elab_any_lib_vhdl_cb(lib_t lib, void *ctx)
{
   bool *found = ctx;
   if (*found)
      return false;
   ident_t name = lib_name(lib);
   if (name == well_known(W_STD) || name == well_known(W_IEEE)
       || name == well_known(W_NVC))
      return true;
   lib_walk_index(lib, elab_lib_has_vhdl_unit_cb, found);
   return !(*found);
}

static bool elab_any_lib_has_vhdl_entity(void)
{
   bool found = false;
   lib_for_all(elab_any_lib_vhdl_cb, &found);
   return found;
}

static bool elab_is_vhdl_entity(object_t *obj)
{
   tree_t t = tree_from_object(obj);
   return t != NULL && tree_kind(t) == T_ENTITY;
}

static tree_t elab_find_synth_entity(tree_t comp, const elab_ctx_t *ctx,
                                     bool *verilog)
{
   // Find an entity with the same name as the component in a library
   // visible at the instance or else in any other loaded library: a
   // Verilog module is used only if there is no such entity

   elab_libset_t set = {};
   unsigned nscope;
   elab_visible_libs(&set, &nscope, ctx);

   tree_t entity = NULL;
   *verilog = false;

   for (unsigned i = 0; entity == NULL && i < set.count; i++) {
      ident_t name = ident_prefix(lib_name(set.libs[i]), tree_ident(comp), '.');
      object_t *obj = lib_get_generic(set.libs[i], name, NULL);
      if (elab_is_vhdl_entity(obj))
         entity = tree_from_object(obj);
   }

   for (unsigned i = 0; entity == NULL && !*verilog && i < nscope; i++) {
      ident_t name = ident_prefix(lib_name(set.libs[i]), tree_ident(comp), '.');
      object_t *obj = lib_get_generic(set.libs[i], name, NULL);
      *verilog = vlog_from_object(obj) != NULL;
   }

   free(set.libs);
   return entity;
}

static type_t elab_std_ulogic_equiv(type_t type)
{
   // Types such as UNSIGNED and SIGNED have the same representation as
   // STD_ULOGIC_VECTOR so can use the same conversion functions

   if (type_is_array(type) && dimension_of(type) == 1
       && type_eq(type_elem(type), ieee_type(IEEE_STD_ULOGIC)))
      return ieee_type(IEEE_STD_ULOGIC_VECTOR);
   else
      return type;
}

static tree_t elab_std_conv(const char *func, std_type_t std, type_t actual)
{
   if (type_eq(std_type(NULL, std), actual))
      return verilog_func(ident_new(func));
   else
      return NULL;
}

static tree_t elab_to_vhdl(type_t from, type_t to, bool shim)
{
   (void)shim;
   to = elab_std_ulogic_equiv(to);

   if (type_eq(from, verilog_type(VERILOG_NET_VALUE))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VHDL_BIT(" T_NET_VALUE ")J",
                               STD_BIT, to);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VHDL_BOOLEAN(" T_NET_VALUE ")B",
                           STD_BOOLEAN, to);
      if (f != NULL)
         return f;
   }
   else if (type_eq(from, verilog_type(VERILOG_LOGIC))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VHDL_BIT(" T_LOGIC ")J",
                               STD_BIT, to);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VHDL_BOOLEAN(" T_LOGIC ")B",
                           STD_BOOLEAN, to);
      if (f != NULL)
         return f;
   }
   else if (type_eq(from, verilog_type(VERILOG_WIRE_ARRAY))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VHDL_BIT_VECTOR("
                               T_WIRE_ARRAY ")Q", STD_BIT_VECTOR, to);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VHDL_INTEGER(" T_WIRE_ARRAY ")I",
                           STD_INTEGER, to);
      if (f != NULL)
         return f;
   }
   else if (type_eq(from, verilog_type(VERILOG_LOGIC_ARRAY))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VHDL_BIT_VECTOR("
                               T_LOGIC_ARRAY ")Q", STD_BIT_VECTOR, to);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VHDL_INTEGER(" T_LOGIC_ARRAY ")I",
                           STD_INTEGER, to);
      if (f != NULL)
         return f;
   }

   static struct {
      const verilog_type_t from_id;
      const ieee_type_t    to_id;
      const char *const    func;
      type_t               from;
      type_t               to;
      tree_t               decl;
   } table[] = {
      { VERILOG_LOGIC, IEEE_STD_LOGIC, "NVC.VERILOG.TO_VHDL(" T_LOGIC ")U" },
      { VERILOG_NET_VALUE, IEEE_STD_LOGIC,
        "NVC.VERILOG.TO_VHDL(" T_NET_VALUE ")U" },
      { VERILOG_WIRE_ARRAY, IEEE_STD_ULOGIC_VECTOR,
        "NVC.VERILOG.TO_VHDL(" T_WIRE_ARRAY ")Y" },
      { VERILOG_WIRE_ARRAY, IEEE_STD_LOGIC_VECTOR,
        "NVC.VERILOG.TO_VHDL(" T_WIRE_ARRAY ")Y" },
      { VERILOG_LOGIC_ARRAY, IEEE_STD_ULOGIC_VECTOR,
        "NVC.VERILOG.TO_VHDL(" T_LOGIC_ARRAY ")Y" },
      { VERILOG_LOGIC_ARRAY, IEEE_STD_LOGIC_VECTOR,
        "NVC.VERILOG.TO_VHDL(" T_LOGIC_ARRAY ")Y" },
   };

   INIT_ONCE({
         for (int i = 0; i < ARRAY_LEN(table); i++) {
            table[i].from = verilog_type(table[i].from_id);
            table[i].to   = ieee_type(table[i].to_id);
            table[i].decl = verilog_func(ident_new(table[i].func));
         }
      });

   for (int i = 0; i < ARRAY_LEN(table); i++) {
      if (type_eq(table[i].from, from) && type_eq(table[i].to, to))
         return table[i].decl;
   }

   return NULL;
}

static tree_t elab_to_verilog(type_t from, type_t to, bool shim)
{
   (void)shim;
   from = elab_std_ulogic_equiv(from);

   if (type_eq(to, verilog_type(VERILOG_NET_VALUE))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VERILOG_BIT(J)" T_NET_VALUE,
                               STD_BIT, from);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VERILOG_BOOLEAN(B)" T_NET_VALUE,
                           STD_BOOLEAN, from);
      if (f != NULL)
         return f;
   }
   else if (type_eq(to, verilog_type(VERILOG_LOGIC))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VERILOG_BIT(J)" T_LOGIC,
                               STD_BIT, from);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VERILOG_BOOLEAN(B)" T_LOGIC,
                           STD_BOOLEAN, from);
      if (f != NULL)
         return f;
   }
   else if (type_eq(to, verilog_type(VERILOG_WIRE_ARRAY))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VERILOG_BIT_VECTOR(Q)"
                               T_NET_ARRAY, STD_BIT_VECTOR, from);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VERILOG_INTEGER(I)" T_NET_ARRAY,
                           STD_INTEGER, from);
      if (f != NULL)
         return f;
   }
   else if (type_eq(to, verilog_type(VERILOG_LOGIC_ARRAY))) {
      tree_t f = elab_std_conv("NVC.VERILOG.TO_VERILOG_BIT_VECTOR(Q)"
                               T_LOGIC_ARRAY, STD_BIT_VECTOR, from);
      if (f == NULL)
         f = elab_std_conv("NVC.VERILOG.TO_VERILOG_INTEGER(I)" T_LOGIC_ARRAY,
                           STD_INTEGER, from);
      if (f != NULL)
         return f;
   }

   static struct {
      const ieee_type_t    from_id;
      const verilog_type_t to_id;
      const char *const    func;
      type_t               from;
      type_t               to;
      tree_t               decl;
   } table[] = {
      { IEEE_STD_ULOGIC, VERILOG_LOGIC, "NVC.VERILOG.TO_VERILOG(U)" T_LOGIC },
      { IEEE_STD_ULOGIC, VERILOG_NET_VALUE,
        "NVC.VERILOG.TO_VERILOG(U)" T_NET_VALUE },
      { IEEE_STD_ULOGIC_VECTOR, VERILOG_LOGIC_ARRAY,
        "NVC.VERILOG.TO_VERILOG(Y)" T_LOGIC_ARRAY },
      { IEEE_STD_LOGIC_VECTOR, VERILOG_LOGIC_ARRAY,
        "NVC.VERILOG.TO_VERILOG(Y)" T_LOGIC_ARRAY },
      { IEEE_STD_ULOGIC_VECTOR, VERILOG_WIRE_ARRAY,
        "NVC.VERILOG.TO_VERILOG(Y)" T_NET_ARRAY },
      { IEEE_STD_LOGIC_VECTOR, VERILOG_WIRE_ARRAY,
        "NVC.VERILOG.TO_VERILOG(Y)" T_NET_ARRAY },
   };

   INIT_ONCE({
         for (int i = 0; i < ARRAY_LEN(table); i++) {
           table[i].from = ieee_type(table[i].from_id);
           table[i].to   = verilog_type(table[i].to_id);
           table[i].decl = verilog_func(ident_new(table[i].func));
         }
      });

   for (int i = 0; i < ARRAY_LEN(table); i++) {
      if (type_eq(table[i].from, from) && type_eq(table[i].to, to))
         return table[i].decl;
   }

   return NULL;
}

static bool elab_vhdl_ident_matches_vlog(ident_t vhdl_id, ident_t vlog_id,
                                         bool exact_case)
{
   const char *vs = istr(vhdl_id);
   const size_t vlen = ident_len(vhdl_id);
   const char *ms = istr(vlog_id);

   if (vlen >= 2 && vs[0] == '\\' && vs[vlen - 1] == '\\') {
      LOCAL_TEXT_BUF tb = tb_new();
      for (size_t i = 1; i + 1 < vlen; i++) {
         if (vs[i] == '\\' && i + 2 < vlen && vs[i + 1] == '\\')
            i++;
         tb_append(tb, vs[i]);
      }
      return exact_case ? (strcmp(tb_get(tb), ms) == 0)
                        : (strcasecmp(tb_get(tb), ms) == 0);
   }

   return exact_case ? (strcmp(vs, ms) == 0) : ident_casecmp(vhdl_id, vlog_id);
}

static tree_t elab_mixed_binding(tree_t comp, const elab_instance_t *ei)
{
   assert(tree_kind(comp) == T_COMPONENT);

   tree_t bind = tree_new(T_BINDING);
   tree_set_ident(bind, tree_ident(ei->wrap));
   tree_set_loc(bind, tree_loc(comp));
   tree_set_ref(bind, ei->wrap);
   tree_set_class(bind, C_ENTITY);

   const int vhdl_nports = tree_ports(comp);
   const int vlog_nports = vlog_ports(ei->body);

   LOCAL_BIT_MASK have;
   mask_init(&have, vhdl_nports);

   bool have_named = false;
   for (int i = 0; i < vlog_nports; i++) {
      vlog_node_t ref = vlog_port(ei->body, i);
      assert(vlog_kind(ref) == V_REF);

      vlog_node_t mport = vlog_ref(ref);
      assert(vlog_kind(mport) == V_PORT_DECL);

      ident_t name = vlog_ident2(mport);

      tree_t vport = tree_port(ei->block, i);
      assert(tree_ident(vport) == vlog_ident(mport));

      tree_t cport = NULL;
      for (int pass = 0; pass < 2 && cport == NULL; pass++) {
         for (int j = 0; j < vhdl_nports; j++) {
            if (mask_test(&have, j))
               continue;
            tree_t pj = tree_port(comp, j);
            if (elab_vhdl_ident_matches_vlog(tree_ident(pj), name, pass == 0)) {
               cport = pj;
               mask_set(&have, j);
               break;
            }
         }
      }

      if (cport == NULL) {
         // As for the default binding of a component to an entity
         // (LRM 08 section 7.3.3) the port is left unassociated if
         // that is legal: outputs and inouts are open and an input
         // must have a default value
         const v_port_kind_t odir = vlog_subkind(mport);
         if (odir == V_PORT_INPUT && !tree_has_value(vport)) {
            error_at(tree_loc(comp), "missing matching VHDL port declaration "
                     "for Verilog input port %pQ in component %pI which has "
                     "no default value", vlog_ident(mport), tree_ident(comp));
            return NULL;
         }
         else if (odir != V_PORT_INPUT && odir != V_PORT_OUTPUT
                  && odir != V_PORT_INOUT) {
            error_at(tree_loc(comp), "only input, output, and inout ports "
                     "are supported for mixed language instantiation");
            return NULL;
         }

         // Later associations cannot be positional
         have_named = true;
         continue;
      }

      const v_port_kind_t mdir = vlog_subkind(mport);
      const port_mode_t cdir = tree_subkind(cport);

      if (mdir != V_PORT_INPUT && mdir != V_PORT_OUTPUT
          && mdir != V_PORT_INOUT) {
         error_at(tree_loc(cport), "only input, output, and inout ports are "
                  "supported for mixed language instantiation");
         return NULL;
      }
      else if (!(mdir == V_PORT_INPUT && cdir == PORT_IN)
               && !(mdir == V_PORT_OUTPUT && cdir == PORT_OUT)
               && !(mdir == V_PORT_INOUT && cdir == PORT_INOUT)) {
         error_at(tree_loc(cport), "VHDL port direction %s does not match "
                  "corresponding Verilog port %pQ which is declared as %s",
                  port_mode_str(cdir), vlog_ident(mport),
                  mdir == V_PORT_INPUT ? "input"
                  : mdir == V_PORT_OUTPUT ? "output" : "inout");
         return NULL;
      }

      type_t btype = tree_type(cport);
      type_t vtype = tree_type(vport);

      if (mdir != V_PORT_INOUT && type_is_real(btype) && type_is_real(vtype)) {
         if (have_named)
            add_param(bind, make_ref(cport), P_NAMED, make_ref(vport));
         else
            add_param(bind, make_ref(cport), P_POS, NULL);
         continue;
      }

      tree_t conv = tree_new(T_CONV_FUNC);
      tree_set_loc(conv, tree_loc(cport));

      if (mdir == V_PORT_INPUT) {
         tree_t func = elab_to_verilog(btype, vtype, false);
         if (func == NULL) {
            error_at(tree_loc(cport), "cannot connect VHDL signal with type "
                     "%pT to Verilog input port %pQ", btype,
                     vlog_ident(mport));
            return NULL;
         }

         tree_set_ref(conv, func);
         tree_set_ident(conv, tree_ident(func));
         tree_set_type(conv, type_result(tree_type(func)));
         tree_set_value(conv, make_ref(cport));

         if (have_named)
            add_param(bind, conv, P_NAMED, make_ref(vport));
         else
            add_param(bind, conv, P_POS, NULL);
      }
      else if (mdir == V_PORT_INOUT) {
         tree_t in_func = elab_to_verilog(btype, vtype, false);
         tree_t out_func = elab_to_vhdl(vtype, btype, false);
         if (in_func == NULL || out_func == NULL) {
            error_at(tree_loc(cport), "cannot connect VHDL signal with type "
                     "%pT to Verilog inout port %pQ", btype,
                     vlog_ident(mport));
            return NULL;
         }

         tree_set_ref(conv, in_func);
         tree_set_ident(conv, tree_ident(in_func));
         tree_set_type(conv, type_result(tree_type(in_func)));
         tree_set_value(conv, make_ref(cport));

         tree_t oconv = tree_new(T_CONV_FUNC);
         tree_set_loc(oconv, tree_loc(cport));
         tree_set_ref(oconv, out_func);
         tree_set_ident(oconv, tree_ident(out_func));
         tree_set_type(oconv, type_result(tree_type(out_func)));
         tree_set_value(oconv, make_ref(vport));

         add_param(bind, conv, P_NAMED, oconv);
         have_named = true;
      }
      else {
         tree_t func = elab_to_vhdl(vtype, btype, false);
         if (func == NULL) {
            error_at(tree_loc(cport), "cannot connect VHDL signal with type "
                     "%pT to Verilog output port %pQ", btype,
                     vlog_ident(mport));
            return NULL;
         }

         tree_set_ref(conv, func);
         tree_set_ident(conv, tree_ident(func));
         tree_set_type(conv, type_result(tree_type(func)));
         tree_set_value(conv, make_ref(vport));

         add_param(bind, make_ref(cport), P_NAMED, conv);
         have_named = true;
      }
   }

   for (int i = 0; i < vhdl_nports; i++) {
      if (!mask_test(&have, i)) {
         tree_t p = tree_port(comp, i);
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(p));
         diag_printf(d, "port %pI not found in Verilog module %pQ",
                     tree_ident(p), vlog_ident2(ei->body));
         diag_emit(d);
      }
   }

   return bind;
}

static void elab_free_type_map(hash_t **map)
{
   if (*map != NULL)
      hash_free(*map);
}

static void elab_map_anonymous_type(type_t ctype, type_t etype, hash_t *map)
{
   // Anonymous types in the component and entity correspond if they
   // are the implicit generic types of ports with the same name

   if (type_kind(ctype) != T_GENERIC || type_has_ident(ctype))
      return;
   else if (type_kind(etype) != T_GENERIC || type_has_ident(etype))
      return;
   else if (type_subkind(ctype) != type_subkind(etype))
      return;

   hash_put(map, ctype, etype);

   if (type_subkind(ctype) == GTYPE_ARRAY
       || type_subkind(ctype) == GTYPE_CONSTRAINED_ARRAY) {
      elab_map_anonymous_type(type_elem(ctype), type_elem(etype), map);

      const int nindex = type_indexes(ctype);
      if (type_indexes(etype) == nindex) {
         for (int i = 0; i < nindex; i++)
            elab_map_anonymous_type(type_index(ctype, i),
                                    type_index(etype, i), map);
      }
   }
   else if (type_subkind(ctype) == GTYPE_ACCESS
            || type_subkind(ctype) == GTYPE_FILE)
      elab_map_anonymous_type(type_designated(ctype),
                              type_designated(etype), map);
}

static unsigned  elab_nblack;
static hset_t   *elab_black_seen;

unsigned elab_black_boxes(void)
{
   return elab_nblack;
}

static bool elab_black_box_allowed(ident_t lib)
{
   return opt_black_box_allowed(istr(lib));
}

static void elab_black_box(const loc_t *loc, ident_t unit, ident_t lib)
{
   // Instances of a missing unit are black boxes with --black-box-missing:
   // this is reported once for each unit but every instance counts
   elab_nblack++;

   if (elab_black_seen == NULL)
      elab_black_seen = hset_new(16);

   if (hset_contains(elab_black_seen, unit))
      return;

   hset_insert(elab_black_seen, unit);

   note_at(loc, "black box for missing unit %pI (library %pI)", unit, lib);
}

static tree_t elab_default_binding(tree_t inst, const elab_ctx_t *ctx)
{
   // Default binding indication is described in LRM 93 section 5.2.2

   tree_t comp = tree_ref(inst);

   ident_t full_i = tree_ident(comp);
   ident_t lib_i = ident_until(full_i, '.');

   lib_t lib = NULL;
   bool synth_binding = true;
   if (lib_i == full_i) {
      lib    = ctx->library;
      full_i = ident_prefix(lib_name(lib), full_i, '.');
   }
   else {
      synth_binding = false;
      lib = elab_find_lib(lib_i, ctx);

      // Strip out the component package name, if any
      full_i = ident_prefix(lib_i, ident_rfrom(full_i, '.'), '.');
   }

   object_t *obj = lib_get_generic(lib, full_i, NULL);

   if (vlog_from_object(obj) != NULL)
      return NULL;  // Verilog binding handled separately

   tree_t entity = tree_from_object(obj);

   if (entity == NULL && synth_binding) {
      // This is not correct according to the LRM but matches the
      // behaviour of many synthesis tools
      bool verilog;
      entity = elab_find_synth_entity(comp, ctx, &verilog);

      if (entity == NULL && verilog)
         return NULL;   // Verilog binding handled separately
   }

   if (entity == NULL) {
      // With --black-box-missing this is reported where the instance is
      // elaborated, as the unit may be a Verilog module
      if (!elab_black_box_allowed(lib_name(lib)))
         warn_at(tree_loc(inst), "cannot find entity for component %pI "
                 "without binding indication", tree_ident(comp));
      return NULL;
   }

   tree_t arch = elab_pick_arch(entity, tree_loc(comp), ctx);

   // Check entity is compatible with component declaration

   tree_t bind = tree_new(T_BINDING);
   tree_set_ident(bind, tree_ident(arch));
   tree_set_loc(bind, tree_loc(arch));
   tree_set_ref(bind, arch);
   tree_set_class(bind, C_ENTITY);

   const int c_ngenerics = tree_generics(comp);
   const int e_ngenerics = tree_generics(entity);

   const int ngenmaps = tree_genmaps(inst);

   LOCAL_BIT_MASK ghave;
   mask_init(&ghave, c_ngenerics);
   mask_setall(&ghave);

   // Map from anonymous types in the component to those in the entity
   __attribute__((cleanup(elab_free_type_map))) hash_t *tmap = NULL;

   for (int i = 0; i < e_ngenerics; i++) {
      tree_t eg = tree_generic(entity, i);
      tree_flags_t flags = tree_flags(eg);

      tree_t match = NULL;
      int j = 0;
      for (; j < c_ngenerics; j++) {
         tree_t cg = tree_generic(comp, j);
         if (!ident_vhdl_eq(tree_ident(eg), tree_ident(cg)))
            continue;
         else if ((tree_flags(eg) & TREE_F_PREDEFINED)
                  && (!mask_test(&ghave, j)
                      || !type_eq_map(tree_type(cg), tree_type(eg), tmap)))
            continue;   // Implicit operator for a different generic type

         match = cg;
         mask_clear(&ghave, j);
         break;
      }

      tree_t value = NULL;
      if (match != NULL) {
         const class_t class = tree_class(eg);

         if (class != tree_class(match)) {
            diag_t *d = diag_new(DIAG_ERROR, tree_loc(inst));
            diag_printf(d, "generic %pI in component %pI has class %s which is "
                        "incompatible with class %s in entity %pI",
                        tree_ident(match), tree_ident(comp),
                        class_str(tree_class(match)), class_str(class),
                        tree_ident(entity));
            diag_hint(d, tree_loc(match), "declaration of generic %pI in "
                      "component", tree_ident(match));
            diag_hint(d, tree_loc(eg), "declaration of generic %pI in entity",
                      tree_ident(eg));
            diag_emit(d);
            return NULL;
         }
         else if (class == C_PACKAGE) {
            value = tree_new(T_REF);
            tree_set_ident(value, tree_ident(match));
            tree_set_ref(value, match);
         }
         else {
            type_t ctype = tree_type(match);
            type_t etype = tree_type(eg);

            if (class == C_TYPE) {
               if (tmap == NULL)
                  tmap = hash_new(16);
               elab_map_anonymous_type(ctype, etype, tmap);
            }

            if (!type_eq_map(ctype, etype, tmap)) {
               diag_t *d = diag_new(DIAG_ERROR, tree_loc(inst));
               diag_printf(d, "generic %pI in component %pI has type %pT "
                           "which is incompatible with type %pT in entity %pI",
                           tree_ident(match), tree_ident(comp), ctype, etype,
                           tree_ident(entity));
               diag_hint(d, tree_loc(match), "declaration of generic %pI in "
                         "component", tree_ident(match));
               diag_hint(d, tree_loc(eg), "declaration of generic %pI in "
                         "entity", tree_ident(eg));
               diag_emit(d);
               return NULL;
            }

            if (j < ngenmaps) {
               tree_t map = tree_genmap(inst, j);
               assert(tree_subkind(map) == P_POS);
               assert(tree_pos(map) == j);

               tree_t expr = tree_value(map);
               if (tree_kind(expr) == T_OPEN) {
                  if (flags & TREE_F_VITAL)
                     value = vital_override_generic(eg);

                  if (value == NULL && tree_has_value(match)) {
                     expr = tree_value(match);
                     if (is_literal(expr))
                        value = expr;
                  }
               }
            }

            if (value == NULL)
               value = make_ref(match);
         }
      }
      else if (tree_has_value(eg) && tree_class(eg) != C_PACKAGE
               && tree_class(eg) != C_TYPE) {
         tree_t def = tree_value(eg);
         if (is_literal(def))
            value = def;
         else {
            tree_t open = tree_new(T_OPEN);
            tree_set_loc(open, tree_loc(eg));
            tree_set_type(open, tree_type(eg));

            value = open;
         }
      }
      else {
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(inst));
         diag_printf(d, "generic %pI in entity %pI without a default value "
                     "has no corresponding generic in component %pI",
                     tree_ident(eg), tree_ident(entity), tree_ident(comp));
         diag_hint(d, tree_loc(eg), "declaration of generic %pI in entity",
                   tree_ident(eg));
         diag_emit(d);
         return NULL;
      }

      tree_t map = tree_new(T_PARAM);
      tree_set_loc(map, tree_loc(inst));
      tree_set_value(map, value);
      tree_set_subkind(map, P_POS);
      tree_set_pos(map, i);

      tree_add_genmap(bind, map);
   }

   const ssize_t gmissing = mask_ffs(&ghave);
   if (gmissing != -1) {
      tree_t g = tree_generic(comp, gmissing);
      diag_t *d = diag_new(DIAG_ERROR, tree_loc(g));
      diag_printf(d, "generic %pI not found in entity %pI",
                  tree_ident(g), tree_ident(entity));
      diag_hint(d, tree_loc(inst), "while elaborating default binding for %pI",
                tree_ident(inst));
      diag_emit(d);
      return NULL;
   }

   const int c_nports = tree_ports(comp);
   const int e_nports = tree_ports(entity);

   LOCAL_BIT_MASK phave;
   mask_init(&phave, c_nports);
   mask_setall(&phave);

   for (int i = 0; i < e_nports; i++) {
      tree_t ep = tree_port(entity, i);

      tree_t match = NULL;
      for (int j = 0; j < c_nports; j++) {
         tree_t cp = tree_port(comp, j);
         if (ident_vhdl_eq(tree_ident(ep), tree_ident(cp))) {
            match = cp;
            mask_clear(&phave, j);
            break;
         }
      }

      tree_t value;
      if (match != NULL) {
         type_t ctype = tree_type(match);
         type_t etype = tree_type(ep);
         if (!type_eq_map(ctype, etype, tmap)) {
            diag_t *d = diag_new(DIAG_ERROR, tree_loc(inst));
            diag_printf(d, "port %pI in component %pI has type %pT which "
                        "is incompatible with type %pT in entity %pI",
                        tree_ident(match), tree_ident(comp), ctype, etype,
                        tree_ident(entity));
            diag_hint(d, tree_loc(match), "declaration of port %pI in "
                      "component", tree_ident(match));
            diag_hint(d, tree_loc(ep), "declaration of port %pI in entity",
                      tree_ident(ep));
            diag_emit(d);
            return NULL;
         }

         value = make_ref(match);
      }
      else {
         const bool open_ok =
            tree_has_value(ep)
            || (tree_subkind(ep) == PORT_OUT
                && !type_is_unconstrained(tree_type(ep)));

          if (open_ok) {
             tree_t open = tree_new(T_OPEN);
             tree_set_loc(open, tree_loc(ep));
             tree_set_type(open, tree_type(ep));

             value = open;
          }
          else {
            diag_t *d = diag_new(DIAG_ERROR, tree_loc(inst));
            diag_printf(d, "port %pI in entity %pI without a default value "
                        "has no corresponding port in component %pI",
                        tree_ident(ep), tree_ident(entity), tree_ident(comp));
            diag_hint(d, tree_loc(ep), "port %pI declared here",
                      tree_ident(ep));
            diag_emit(d);
            return NULL;
         }
      }

      add_param(bind, value, P_POS, NULL);
   }

   const ssize_t pmissing = mask_ffs(&phave);
   if (pmissing != -1) {
      tree_t p = tree_port(comp, pmissing);
      diag_t *d = diag_new(DIAG_ERROR, tree_loc(p));
      diag_printf(d, "port %pI not found in entity %pI",
                  tree_ident(p), tree_ident(entity));
      diag_hint(d, tree_loc(inst), "while elaborating default binding for %pI",
                tree_ident(inst));
      diag_emit(d);
      return NULL;
   }

   return bind;
}

static void elab_write_generic(text_buf_t *tb, tree_t value)
{
   switch (tree_kind(value)) {
   case T_LITERAL:
      switch (tree_subkind(value)) {
      case L_INT:  tb_printf(tb, "%"PRIi64, tree_ival(value)); break;
      case L_REAL: tb_printf(tb, "%lf", tree_dval(value)); break;
      case L_PHYSICAL:
         tb_printf(tb, "%"PRIi64" %pI", tree_ival(value),
                   tree_ident(value));
         break;
      }
      break;
   case T_STRING:
      {
         tb_printf(tb, "\"");
         const int nchars = tree_chars(value);
         for (int i = 0; i < nchars; i++)
            tb_append(tb, ident_char(tree_ident(tree_char(value, i)), 1));
         tb_printf(tb, "\"");
      }
      break;
   case T_AGGREGATE:
      {
         tb_append(tb, '(');
         const int nassocs = tree_assocs(value);
         for (int i = 0; i < nassocs; i++) {
            if (i > 0) tb_cat(tb, ", ");
            elab_write_generic(tb, tree_value(tree_assoc(value, i)));
         }
         tb_append(tb, ')');
      }
      break;
   case T_REF:
      if (is_subprogram(tree_ref(value)))
         tb_printf(tb, "%pT", tree_type(value));
      else
         tb_printf(tb, "%pI", tree_ident(value));
      break;
   case T_TYPE_CONV:
   case T_QUALIFIED:
      elab_write_generic(tb, tree_value(value));
      break;
   case T_TYPE_REF:
      tb_printf(tb, "%pT", tree_type(value));
      break;
   case T_OPEN:
      tb_cat(tb, "OPEN");
      break;
   default:
      tb_printf(tb, "...");
      DEBUG_ONLY(tb_cat(tb, tree_kind_str(tree_kind(value))));
   }
}

static void elab_hint_fn(diag_t *d, void *arg)
{
   tree_t t = arg;

   diag_hint(d, tree_loc(t), "while elaborating instance %pI",
             tree_ident(t));

   tree_t unit = tree_ref(t);
   const tree_kind_t kind = tree_kind(unit);
   if (kind == T_CONFIGURATION || kind == T_ARCH)
      unit = tree_primary(unit);

   const int ngenerics = tree_genmaps(t);
   for (int i = 0; i < ngenerics; i++) {
      tree_t p = tree_genmap(t, i);
      ident_t name = NULL;
      switch (tree_subkind(p)) {
      case P_POS:
         name = tree_ident(tree_generic(unit, tree_pos(p)));
         break;
      case P_NAMED:
         name = tree_ident(tree_name(p));
         break;
      default:
         continue;
      }

      LOCAL_TEXT_BUF tb = tb_new();
      elab_write_generic(tb, tree_value(p));
      diag_hint(d, NULL, "generic %pI => %s", name, tb_get(tb));
   }
}

static bool elab_port_value_is_variable(vlog_node_t value)
{
   switch (vlog_kind(value)) {
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return elab_port_value_is_variable(vlog_value(value));
   case V_CONCAT:
      {
         const int nparams = vlog_params(value);
         for (int i = 0; i < nparams; i++) {
            if (!elab_port_value_is_variable(vlog_param(value, i)))
               return false;
         }

         return nparams > 0 && !vlog_has_value(value);
      }
   case V_STREAM:
      {
         const int nparams = vlog_params(value);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(value, i);
            if (!elab_port_value_is_variable(p) && !vlog_is_net(p))
               return false;
         }

         return nparams > 0;
      }
   case V_REF:
   case V_HIER_REF:
      {
         if (!vlog_has_ref(value))
            return false;

         const vlog_kind_t kind = vlog_kind(vlog_ref(value));
         return kind == V_VAR_DECL || kind == V_PORT_DECL;
      }
   default:
      return false;
   }
}

static bool elab_port_drives_variable(vlog_node_t value)
{
   // System Verilog allows an output port to drive a variable.  This is
   // only allowed here for types imported from a VHDL package and
   // hierarchical references which are bound later.

   switch (vlog_kind(value)) {
   case V_HIER_REF:
      return !vlog_has_ref(value);
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_MEMBER_REF:
      return elab_port_drives_variable(vlog_value(value));
   case V_CONCAT:
      {
         const int nparams = vlog_params(value);
         for (int i = 0; i < nparams; i++) {
            vlog_node_t p = vlog_param(value, i);
            if (!elab_port_drives_variable(p) && !elab_port_value_is_variable(p)
                && !vlog_is_net(p))
               return false;
         }

         return nparams > 0 && !vlog_has_value(value);
      }
   case V_REF:
      {
         vlog_node_t type = vlog_get_type(value);
         if (type == NULL)
            return false;
         else if (vlog_kind(type) == V_DATA_TYPE)
            return vlog_has_type(type);   // Packed array of structures
         else
            return vlog_kind(type) == V_STRUCT_DECL
               && (vlog_flags(type) & VLOG_F_PACKED);
      }
   default:
      return false;
   }
}

static void elab_collect_port_refs(tree_t t, void *ctx)
{
   if (tree_has_ref(t) && tree_kind(tree_ref(t)) == T_PORT_DECL)
      hset_insert(ctx, tree_ref(t));
}

static bool elab_check_partial_formal(tree_t port, tree_t name)
{
   // The constraints of a port whose subtype is not fully constrained
   // come from the associations of the elements or fields selected
   // directly from it: a subelement of one of those can only be
   // associated on its own if its subtype is fully constrained

   if (!type_is_unconstrained(tree_type(port)))
      return true;

   tree_t outer = name;
   for (;;) {
      const tree_kind_t kind = tree_kind(outer);
      if (kind != T_ARRAY_REF && kind != T_ARRAY_SLICE
          && kind != T_RECORD_REF)
         return true;

      tree_t prefix = tree_value(outer);
      if (tree_kind(prefix) == T_REF)
         break;

      outer = prefix;
   }

   if (outer == name)
      return true;

   const bool is_field = tree_kind(outer) == T_RECORD_REF;
   type_t sub = is_field
      ? tree_type(tree_ref(outer)) : type_elem(tree_type(port));
   if (!type_is_unconstrained(sub))
      return true;

   diag_t *d = diag_new(DIAG_ERROR, tree_loc(name));
   diag_printf(d, "sorry, individual association of a subelement of %s "
               "of port %pI whose subtype is not fully constrained is not "
               "supported", is_field ? "a record field" : "an array element",
               tree_ident(port));
   diag_hint(d, NULL, "associate %s as a whole",
             is_field ? "the field" : "the element");
   diag_emit(d);
   return false;
}

static void elab_ports(tree_t entity, tree_t bind, const elab_ctx_t *ctx)
{
   hset_t *used_comp_ports = NULL;
   if (tree_kind(entity) == T_BLOCK
       && tree_kind(bind) == T_INSTANCE && tree_class(bind) == C_COMPONENT
       && tree_stmts(entity) == 1) {
      used_comp_ports = hset_new(16);
      tree_visit_only(tree_stmt(entity, 0), elab_collect_port_refs,
                      used_comp_ports, T_REF);
   }

   const bool check_open_in =
      ctx->inst != NULL
      && tree_kind(bind) == T_INSTANCE
      && (tree_class(bind) == C_ENTITY || tree_class(bind) == C_CONFIGURATION);

   const int nports = tree_ports(entity);
   const int nparams = tree_params(bind);
   bool have_named = false;

   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(entity, i), map = NULL;
      ident_t pname = tree_ident(p);
      bool partial_ok = true;

      // A local OUT/INOUT/BUFFER port of a bound component that is not
      // associated in the binding indication's port map has no sources
      // inside the component (LRM 14.7.3.1), so do not connect it as a
      // spurious source on the actual signal.
      const port_mode_t mode = tree_subkind(p);
      const bool skip_unbound =
         used_comp_ports != NULL
         && (mode == PORT_OUT || mode == PORT_INOUT || mode == PORT_BUFFER)
         && !type_is_unconstrained(tree_type(p))
         && !hset_contains(used_comp_ports, p);

      if (!skip_unbound && i < nparams && !have_named) {
         tree_t m = tree_param(bind, i);
         if (tree_subkind(m) == P_POS) {
            assert(tree_pos(m) == i);
            tree_add_param(ctx->out, m);
            map = m;
         }
      }

      if (!skip_unbound && map == NULL) {
         for (int j = 0; j < nparams; j++) {
            tree_t m = tree_param(bind, j);
            if (tree_subkind(m) == P_NAMED) {
               tree_t name = tree_name(m), ref;
               bool is_conv = false;

               switch (tree_kind(name)) {
               case T_TYPE_CONV:
               case T_CONV_FUNC:
                  is_conv = true;
                  ref = name_to_ref(tree_value(name));
                  break;
               case T_PROT_FCALL:
                  is_conv = true;
                  ref = name_to_ref(tree_value(tree_param(name, 0)));
                  break;
               default:
                  ref = name_to_ref(name);
                  break;
               }
               assert(ref != NULL);

               if (!(tree_has_ref(ref) && tree_ref(ref) == p)) {
                  if (tree_has_ref(ref)
                      && tree_kind(tree_ref(ref)) == T_PORT_DECL) {
                     bool ref_in_entity = false;
                     for (int k = 0; k < nports; k++) {
                        if (tree_port(entity, k) == tree_ref(ref)) {
                           ref_in_entity = true;
                           break;
                        }
                     }
                     if (ref_in_entity)
                        continue;
                  }
                  if (!ident_vhdl_eq(tree_ident(ref), pname))
                     continue;
               }

               if (!is_conv && partial_ok)
                  partial_ok = elab_check_partial_formal(p, name);

               map = tree_new(T_PARAM);
               tree_set_loc(map, tree_loc(m));
               tree_set_value(map, tree_value(m));

               tree_add_param(ctx->out, map);

               if (!have_named && !is_conv && ref == name) {
                  tree_set_subkind(map, P_POS);
                  tree_set_pos(map, i);
                  break;
               }
               else {
                  tree_set_subkind(map, P_NAMED);
                  tree_set_name(map, change_ref(tree_name(m), p));
                  have_named = true;
               }
            }
         }
      }

      if (map == NULL) {
         if (check_open_in && mode == PORT_IN && !tree_has_value(p))
            error_at(tree_loc(bind), "unconnected port %pI with mode IN must "
                     "have a default value", tree_ident(p));

         map = tree_new(T_PARAM);
         tree_set_loc(map, tree_loc(p));

         if (have_named) {
            tree_set_subkind(map, P_NAMED);
            tree_set_name(map, make_ref(p));
         }
         else {
            tree_set_subkind(map, P_POS);
            tree_set_pos(map, i);
         }

         tree_t open = tree_new(T_OPEN);
         tree_set_type(open, tree_type(p));
         tree_set_loc(open, tree_loc(p));

         tree_set_value(map, open);

         tree_add_param(ctx->out, map);
      }
      else if (check_open_in && tree_kind(tree_value(map)) == T_OPEN
               && mode == PORT_IN && !tree_has_value(p)) {
         error_at(tree_loc(tree_value(map)), "unconnected port %pI with mode "
                  "IN must have a default value", tree_ident(p));
      }

      tree_add_port(ctx->out, p);
   }

   if (used_comp_ports != NULL)
      hset_free(used_comp_ports);
}

static tree_t elab_parse_generic_string(tree_t generic, const char *str)
{
   type_t type = tree_type(generic);

   parsed_value_t value;
   if (!parse_value(type, str, &value))
      fatal("failed to parse \"%s\" as type %pT for generic %pI",
            str, type, tree_ident(generic));

   if (type_is_enum(type)) {
      type_t base = type_base_recur(type);
      tree_t lit = type_enum_literal(base, value.integer);

      tree_t result = tree_new(T_REF);
      tree_set_type(result, type);
      tree_set_ident(result, ident_new(str));
      tree_set_ref(result, lit);
      tree_set_loc(result, tree_loc(generic));

      return result;
   }
   else if (type_is_integer(type)) {
      tree_t result = tree_new(T_LITERAL);
      tree_set_subkind(result, L_INT);
      tree_set_type(result, type);
      tree_set_ival(result, value.integer);
      tree_set_loc(result, tree_loc(generic));

      return result;
   }
   else if (type_is_real(type)) {
      tree_t result = tree_new(T_LITERAL);
      tree_set_subkind(result, L_REAL);
      tree_set_type(result, type);
      tree_set_dval(result, value.real);
      tree_set_loc(result, tree_loc(generic));

      return result;
   }
   else if (type_is_physical(type)) {
      tree_t result = tree_new(T_LITERAL);
      tree_set_subkind(result, L_PHYSICAL);
      tree_set_type(result, type);
      tree_set_ival(result, value.integer);
      tree_set_loc(result, tree_loc(generic));
      tree_set_ident(result, tree_ident(type_unit(type, 0)));

      return result;
   }
   else if (type_is_character_array(type)) {
      tree_t t = tree_new(T_STRING);
      tree_set_loc(t, tree_loc(generic));

      type_t elem = type_base_recur(type_elem(type));
      for (int i = 0; i < value.enums->count; i++) {
         tree_t lit = type_enum_literal(elem, value.enums->values[i]);

         tree_t ref = tree_new(T_REF);
         tree_set_ident(ref, tree_ident(lit));
         tree_set_ref(ref, lit);
         tree_add_char(t, ref);
      }
      free(value.enums);

      tree_set_type(t, subtype_for_string(t, type));
      return t;
   }
   else
      fatal("cannot override generic %pI of type %pT", tree_ident(generic),
            type);
}

static tree_t elab_find_generic_override(tree_t g, const elab_ctx_t *ctx)
{
   if (generic_override == NULL)
      return NULL;

   ident_t name = tree_ident(g);

   generic_list_t **it, *tmp;
   for (it = &generic_override;
        *it && !ident_casecmp((*it)->name, name);
        it = &((*it)->next))
      ;

   if (*it == NULL)
      return NULL;

   tree_t value = elab_parse_generic_string(g, (*it)->value);

   *it = (tmp = (*it))->next;
   free(tmp->value);
   free(tmp);

   return value;
}

static tree_t elab_override_instance_generics(tree_t t, const elab_ctx_t *ctx)
{
   if (generic_override == NULL)
      return t;

   ident_t prefix = tree_ident(t);
   for (const elab_ctx_t *e = ctx; e->inst; e = e->parent)
      prefix = ident_prefix(tree_ident(e->inst), prefix, '.');

   tree_t unit = tree_ref(t), entity = primary_unit_of(unit);

   const int ngenerics = tree_generics(entity);
   assert(tree_genmaps(t) == ngenerics);

   tree_t new = tree_new(T_INSTANCE);
   tree_set_loc(new, tree_loc(t));
   tree_set_ref(new, unit);
   tree_set_class(new, tree_class(t));
   tree_set_ident(new, tree_ident(t));
   tree_set_ident2(new, tree_ident2(t));

   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(entity, i);
      tree_t m = tree_genmap(t, i);
      assert(tree_subkind(m) == P_POS);
      assert(tree_pos(m) == i);

      ident_t qual = ident_prefix(prefix, tree_ident(g), '.');

      generic_list_t **it, *tmp;
      for (it = &generic_override;
           *it && !ident_casecmp((*it)->name, qual);
           it = &((*it)->next))
         ;

      if (*it == NULL)
         tree_add_genmap(new, m);
      else {
         tree_t m2 = tree_new(T_PARAM);
         tree_set_subkind(m2, P_POS);
         tree_set_pos(m2, i);
         tree_set_value(m2, elab_parse_generic_string(g, (*it)->value));

         tree_add_genmap(new, m2);

         *it = (tmp = (*it))->next;
         free(tmp->value);
         free(tmp);
      }
   }

   const int nparams = tree_params(t);
   for (int i = 0; i < nparams; i++)
      tree_add_param(new, tree_param(t, i));

   return new;
}

static void elab_generics(tree_t entity, tree_t bind, elab_ctx_t *ctx)
{
   const int ngenerics = tree_generics(entity);
   const int ngenmaps = tree_genmaps(bind);

   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(entity, i);
      tree_add_generic(ctx->out, g);

      if (i < ngenmaps) {
         tree_t map = tree_genmap(bind, i);
         assert(tree_subkind(map) == P_POS);
         assert(tree_pos(map) == i);

         if (tree_kind(tree_value(map)) != T_OPEN) {
            tree_add_genmap(ctx->out, map);
            continue;
         }
      }

      tree_t value = NULL;
      if (tree_flags(g) & TREE_F_VITAL)
         value = vital_override_generic(g);

      if (value == NULL && tree_has_value(g))
         value = tree_value(g);

      if (value == NULL) {
         error_at(tree_loc(bind), "missing value for generic %pI with no "
                  "default", tree_ident(g));
         continue;
      }

      tree_t map = tree_new(T_PARAM);
      tree_set_loc(map, tree_loc(g));
      tree_set_subkind(map, P_POS);
      tree_set_pos(map, i);
      tree_set_value(map, value);

      tree_add_genmap(ctx->out, map);
   }
}

static void elab_map_generic_type(type_t generic, type_t actual, hash_t *map)
{
   assert(type_kind(generic) == T_GENERIC);

   switch (type_subkind(generic)) {
   case GTYPE_ARRAY:
   case GTYPE_CONSTRAINED_ARRAY:
      {
         type_t gelem = type_elem(generic);
         if (type_kind(gelem) == T_GENERIC && !type_has_ident(gelem))
            elab_map_generic_type(gelem, type_elem(actual), map);

         const int ndims = type_indexes(generic);
         for (int i = 0; i < ndims; i++) {
            type_t index = type_index(generic, i);
            if (type_kind(index) == T_GENERIC && !type_has_ident(index))
               elab_map_generic_type(index, index_type_of(actual, i), map);
         }
      }
      break;

   case GTYPE_ACCESS:
   case GTYPE_FILE:
      {
         type_t gdesig = type_designated(generic);
         if (type_kind(gdesig) == T_GENERIC && !type_has_ident(gdesig))
            elab_map_generic_type(gdesig, type_designated(actual), map);
      }
      break;
   }

   hash_put(map, generic, actual);
}

static void elab_map_generic_package(tree_t generic, tree_t actual, hash_t *map)
{
   tree_t formal = tree_ref(tree_value(generic));

   const int ndecls = tree_decls(formal);
   for (int i = 0; i < ndecls; i++) {
      tree_t gd = tree_decl(formal, i);
      tree_t ad = tree_decl(actual, i);
      assert(tree_kind(gd) == tree_kind(ad));

      hash_put(map, gd, ad);

      if (is_type_decl(gd))
         hash_put(map, tree_type(gd), tree_type(ad));
   }

   const int ngenerics = tree_generics(formal);
   for (int i = 0; i < ngenerics; i++) {
      tree_t fg = tree_generic(formal, i);
      tree_t ag = tree_generic(actual, i);

      tree_t m = tree_genmap(actual, i);
      assert(tree_subkind(m) == P_POS);

      tree_t value = tree_value(m);

      switch (tree_class(fg)) {
      case C_FUNCTION:
      case C_PROCEDURE:
         // Get the actual subprogram from the generic map
         assert(tree_kind(value) == T_REF);
         hash_put(map, fg, tree_ref(value));
         break;
      case C_TYPE:
         elab_map_generic_type(tree_type(fg), tree_type(ag), map);
         break;
      case C_CONSTANT:
         if (is_literal(value)) {
            hash_put(map, fg, value);
            hash_put(map, ag, value);
         }
         else if (tree_kind(value) == T_REF) {
            tree_t ref = tree_ref(value);
            hash_put(map, fg, ref);
            hash_put(map, ag, ref);
         }
         else {
            hash_put(map, fg, ag);
         }
         break;
      case C_PACKAGE:
         elab_map_generic_package(fg, tree_ref(value), map);
         break;
      default:
         hash_put(map, fg, ag);
         break;
      }
   }

   hash_put(map, generic, actual);
}

static void elab_fold_generics(tree_t b, const elab_ctx_t *ctx)
{
   assert(tree_kind(b) == T_BLOCK);

   const int ngenerics = tree_generics(b);
   assert(tree_genmaps(b) == ngenerics);

   hash_t *map = NULL, *fixup = NULL;

   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(b, i);

      tree_t m = tree_genmap(b, i);
      assert(tree_subkind(m) == P_POS);

      tree_t value = tree_value(m);

      if (tree_kind(value) == T_OPEN && tree_class(g) == C_CONSTANT) {
         // An omitted generic takes its default value which is substituted
         // here like an explicit literal so the body folds with it: the
         // value is the one elab_generics will put in the generic map
         tree_t def = NULL;
         if (tree_flags(g) & TREE_F_VITAL)
            def = vital_override_generic(g);

         if (def == NULL && tree_has_value(g))
            def = tree_value(g);

         if (def != NULL)
            value = def;
      }

      const class_t class = tree_class(g);
      if (fixup == NULL && class != C_CONSTANT)
         fixup = hash_new(ngenerics * 2);
      else if (map == NULL && class == C_CONSTANT)
         map = hash_new(ngenerics * 2);

      switch (class) {
      case C_CONSTANT:
         if (is_literal(value)) {
            // These values can be safely substituted for all references
            // to the generic name
            hash_put(map, g, value);
         }
         break;

      case C_TYPE:
         elab_map_generic_type(tree_type(g), tree_type(value), fixup);
         break;

      case C_PACKAGE:
         elab_map_generic_package(g, tree_ref(value), fixup);
         break;

      case C_FUNCTION:
      case C_PROCEDURE:
         // An open actual takes the default subprogram
         if (tree_kind(value) == T_OPEN && tree_has_value(g))
            value = tree_value(g);

         if ((tree_kind(value) == T_REF || tree_kind(value) == T_BOX)
             && tree_has_ref(value))
            hash_put(fixup, g, tree_ref(value));
         else
            error_at(tree_loc(m), "sorry, this actual for generic "
                     "subprogram %pI is not supported", tree_ident(g));
         break;

      default:
         should_not_reach_here();
      }
   }

   if (fixup != NULL)
      vhdl_instance_fixup(b, fixup);

   simplify_global(b, map, ctx->jit, ctx->registry, ctx->mir);

   hash_free(map);
   hash_free(fixup);
}

static void elab_context(tree_t t)
{
   const int nctx = tree_contexts(t);
   for (int i = 0; i < nctx; i++) {
      // Make sure any referenced libraries are loaded to allow synth
      // binding to search for entities in them
      tree_t c = tree_context(t, i);
      if (tree_kind(c) != T_LIBRARY)
         continue;
      else if (lib_find(tree_ident(c)) == NULL
               && opt_black_box_allowed(istr(tree_ident(c))))
         continue;   // Its units are black boxes
      else
         lib_require(tree_ident(c));
   }
}

static void elab_inherit_context(elab_ctx_t *ctx, const elab_ctx_t *parent)
{
   ctx->parent   = parent;
   ctx->jit      = parent->jit;
   ctx->registry = parent->registry;
   ctx->mir      = parent->mir;
   ctx->roots    = parent->roots;
   ctx->nroots   = parent->nroots;
   ctx->dotted   = ctx->dotted ?: parent->dotted;
   ctx->library  = ctx->library ?: parent->library;
   ctx->arch     = ctx->arch ?: parent->arch;
   ctx->out      = ctx->out ?: parent->out;
   ctx->cover    = parent->cover;
   ctx->sdf      = parent->sdf;
   ctx->inst     = ctx->inst ?: parent->inst;
   ctx->modcache = parent->modcache;
   ctx->gencache = parent->gencache;
   ctx->gencheck = parent->gencheck;
   ctx->genids   = parent->genids;
   ctx->mracache = parent->mracache;
   ctx->vucache  = parent->vucache;
   ctx->iface_conns = parent->iface_conns;
   ctx->gen_bodies = parent->gen_bodies;
   ctx->gen_islands = ctx->gen_islands ?: parent->gen_islands;
   ctx->block_parents = parent->block_parents;
   ctx->iface_first = parent->iface_first;
   ctx->iface_units = parent->iface_units;
   ctx->d0_nets     = parent->d0_nets;
   ctx->iface_values = parent->iface_values;
   ctx->nshims   = parent->nshims;
   ctx->stats    = parent->stats;
   ctx->depth    = parent->depth + 1;
   ctx->dp_home  = parent->dp_home;
   ctx->config      = parent->config;
   ctx->cfg_liblist = ctx->cfg_liblist ?: parent->cfg_liblist;
   ctx->model       = parent->model;
   ctx->errors   = error_count();
   ctx->pool     = parent->pool;
   ctx->cscope   = parent->cscope;
}

static bool elab_new_errors(const elab_ctx_t *ctx)
{
   return error_count() - ctx->errors;
}

static void elab_lower(tree_t b, elab_ctx_t *ctx)
{
   tree_t hier = tree_decl(b, 0);
   assert(tree_kind(hier) == T_HIER);

   if (tree_subkind(hier) == T_VERILOG) {
      ident_t parent = ctx->parent->cloned ?: ctx->parent->dotted;
      if (!vlog_try_leaf_desc(ctx->mir, parent, b))
         vlog_lower_block(ctx->mir, parent, b);
   }
   else {
      ctx->lowered = lower_instance(ctx->registry, ctx->parent->lowered,
                                    ctx->cover, ctx->cscope, b);

#ifdef DEBUG
      if (ctx->cloned != NULL) {
         // Cloned blocks must have identical layout
         mir_unit_t *new = mir_get_unit(ctx->mir, ctx->dotted);
         mir_unit_t *orig = mir_get_unit(ctx->mir, ctx->cloned);
         mir_compare_layout(new, orig);
      }
#endif
   }

   if (ctx->inst != NULL)
      diag_add_hint_fn(elab_hint_fn, ctx->inst);

   ctx->scope = create_scope(ctx->model, b, ctx->parent->scope);

   if (ctx->inst != NULL)
      diag_remove_hint_fn(elab_hint_fn, ctx->inst);
}

static void elab_vhdl_islands(tree_t b, elab_ctx_t *ctx)
{
   if (ctx->lowered == NULL || ctx->scope == NULL || ctx->model == NULL)
      return;

   vcode_unit_t thunk = lower_vhdl_islands(ctx->registry, ctx->lowered,
                                           ctx->cover, b);
   model_run_island_init(ctx->model, ctx->scope, thunk);
}

static void elab_vhdl_ext_reads(tree_t b, elab_ctx_t *ctx)
{
   if (ctx->lowered == NULL || ctx->scope == NULL || ctx->model == NULL)
      return;

   vcode_unit_t thunk = lower_vhdl_ext_reads(ctx->registry, ctx->lowered, b);
   model_run_island_init(ctx->model, ctx->scope, thunk);
}

static void elab_flush_gen_islands(gen_island_list_t *list,
                                   const elab_ctx_t *ctx, bool run_islands)
{
   if (run_islands && ctx->model != NULL) {
      for (unsigned i = 0; i < list->count; i++) {
         const elab_gen_island_t *gi = &(list->items[i]);
         if (gi->lowered == NULL || gi->scope == NULL)
            continue;
         vcode_unit_t thunk = gi->eligible
            ? lower_vhdl_islands(ctx->registry, gi->lowered, ctx->cover,
                                 gi->block)
            : (vhdl_island_can_inline_gen_block(gi->block)
               ? NULL
               : lower_vhdl_ext_reads(ctx->registry, gi->lowered, gi->block));
         model_run_island_init(ctx->model, gi->scope, thunk);
      }
   }
   for (unsigned i = 0; i < list->count; i++) {
      if (list->items[i].lowered != NULL)
         unit_registry_finalise(ctx->registry, list->items[i].lowered);
   }
   ACLEAR(*list);
}

static void elab_finish_gen_block(tree_t b, elab_ctx_t *ctx)
{
   if (ctx->gen_islands != NULL && ctx->lowered != NULL) {
      elab_gen_island_t gi = {
         .block    = b,
         .lowered  = ctx->lowered,
         .scope    = ctx->scope,
         .eligible = (elab_new_errors(ctx) == 0
                      && vhdl_island_gen_block_eligible(b)),
      };
      APUSH(*ctx->gen_islands, gi);
      return;
   }
   if (elab_new_errors(ctx) == 0)
      elab_vhdl_ext_reads(b, ctx);
   elab_pop_scope(ctx);
}

static bool elab_can_clone_instance(elab_instance_t *ei, const elab_ctx_t *ctx)
{
   if (ei == NULL)
      return false;
   else if (cover_is_null(ei->cscope) && cover_is_null(ctx->cscope))
      return true;
   else if (cover_is_null(ei->cscope) || cover_is_null(ctx->cscope))
      return false;

   return cover_compatible_spec(ctx->cover, ei->cscope, ctx->cscope);
}

static bool elab_port_name_eq(ident_t a, ident_t b, bool nocase)
{
   return nocase ? ident_casecmp(a, b) : a == b;
}

static vlog_node_t elab_iface_element(vlog_node_t value, int pos, int count);
static int elab_instance_array_count(vlog_node_t inst);
static int elab_array_indices(vlog_node_t decl, int pos, int count,
                              int64_t *index);

#define MAX_INST_DIMS 8
#define MAX_INST_ARRAY_ELEMS 65536

static void elab_verilog_iface_port(vlog_node_t inst, vlog_node_t body,
                                    vlog_node_t port, vlog_node_t wildcard,
                                    bit_mask_t *used, bool nocase,
                                    const elab_ctx_t *ctx)
{
   ident_t name = vlog_ident(port);

   vlog_node_t conn = NULL;
   const int pos = vlog_subkind(port), nparams = vlog_params(inst);
   if (pos < nparams) {
      vlog_node_t c = vlog_param(inst, pos);
      if (!(vlog_flags(c) & VLOG_F_WILDCARD) && !vlog_has_ident(c)) {
         conn = c;
         mask_set(used, pos);
      }
   }

   for (int i = 0; conn == NULL && i < nparams; i++) {
      vlog_node_t c = vlog_param(inst, i);
      if (vlog_has_ident(c)
          && elab_port_name_eq(vlog_ident(c), name, nocase)) {
         conn = c;
         mask_set(used, i);
      }
   }

   if (conn == NULL && wildcard == NULL && ctx->parent != NULL
       && ctx->parent->parent == NULL) {
      // A top-level module is instantiated implicitly with no port
      // connections (23.3.1) but an interface port cannot be left
      // unconnected (23.3.3.4)
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(port));
      diag_printf(d, "top-level module %pQ has interface port %pQ which "
                  "cannot be left unconnected", vlog_ident2(body),
                  name);
      diag_hint(d, NULL, "an interface port must be connected to an "
                "instance of an interface (IEEE 1800-2017 section "
                "23.3.3.4): elaborate the module which instantiates %pQ "
                "and its interfaces instead", vlog_ident2(body));
      diag_emit(d);
      return;
   }
   else if (conn == NULL && wildcard != NULL
            && vlog_ident2(port) == ident_new("interface")) {
      error_at(vlog_loc(wildcard), "cannot use wildcard connection '.*' for "
               "generic interface port %pQ", name);
      return;
   }
   else if ((conn == NULL && wildcard == NULL)
            || (conn != NULL && !vlog_has_value(conn))) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(inst));
      diag_printf(d, "interface port %pQ must be connected", name);
      diag_hint(d, vlog_loc(port), "%pQ declared here", name);
      diag_emit(d);
      return;
   }

   vlog_node_t value = conn != NULL ? vlog_value(conn) : NULL;

   const int inst_count = vlog_ival(inst) != 0
      ? (int)(vlog_ival(inst) >> 32) : 1;
   const int inst_pos = vlog_ival(inst) != 0
      ? (int)(vlog_ival(inst) & 0xffffffff) : 0;

   const int count = vlog_ranges(port) > 0
      ? elab_instance_array_count(port) : 0;
   const int eff_count = MAX(count, 1);
   const int total_count = inst_count * eff_count;

   for (int i = 0; i < eff_count; i++) {
      ident_t id = name;
      vlog_node_t elem = value;
      if (count > 0) {
         int64_t index[MAX_INST_DIMS];
         const int ndims = elab_array_indices(port, i, count, index);

         LOCAL_TEXT_BUF tb = tb_new();
         tb_cat(tb, istr(name));
         for (int d = 0; d < ndims; d++)
            tb_printf(tb, "[%"PRIi64"]", index[d]);
         id = ident_new(tb_get(tb));
      }

      if (value != NULL && (vlog_ival(inst) != 0 || count > 0)) {
         const int flat_pos = inst_pos * eff_count + i;
         elem = elab_iface_element(value, flat_pos, total_count);
         if (count > 0 && elem == value) {
            error_at(vlog_loc(value), "interface port array %pQ must be "
                     "connected to an array of interfaces", name);
            return;
         }
      }

      tree_t wrap = tree_new(T_VERILOG);
      tree_set_ident(wrap, id);
      tree_set_vlog(wrap, port);
      tree_set_loc(wrap, vlog_loc(port));

      tree_add_decl(ctx->out, wrap);

      assert(ctx->parent != NULL);

      elab_iface_conn_t c = {
         .wrap   = wrap,
         .owner  = ctx->out,
         .parent = ctx->parent->out,
         .port   = port,
         .value  = elem,
         .loc    = *vlog_loc(conn ?: inst),
      };
      APUSH(*ctx->iface_conns, c);
   }
}

static bool elab_instance_array_dim(vlog_node_t inst, int n, int64_t *left,
                                    int64_t *right)
{
   vlog_node_t r = vlog_range(inst, n);
   if (vlog_get_const(vlog_left(r), left) && vlog_get_const(vlog_right(r), right))
      return true;

   error_at(vlog_loc(inst), "bounds of instance array %pQ must be constant "
            "expressions", vlog_ident(inst));
   return false;
}

static int elab_instance_array_count(vlog_node_t inst)
{
   // The number of elements in all the dimensions or zero if the bounds
   // are not constant

   uint64_t count = 1;
   const int ndims = vlog_ranges(inst);
   for (int i = 0; i < ndims; i++) {
      int64_t left, right;
      if (!elab_instance_array_dim(inst, i, &left, &right))
         return 0;

      const uint64_t span =
         left >= right ? (uint64_t)left - right : (uint64_t)right - left;
      if (span >= MAX_INST_ARRAY_ELEMS
          || (count *= span + 1) > MAX_INST_ARRAY_ELEMS) {
         error_at(vlog_loc(inst), "sorry, array of instances %pQ has more "
                  "elements than the maximum supported %d", vlog_ident(inst),
                  MAX_INST_ARRAY_ELEMS);
         return 0;
      }
   }

   return count;
}

static int elab_array_indices(vlog_node_t decl, int pos, int count,
                              int64_t *index)
{
   // The indices of an element of an array of instances counted over all
   // the dimensions with the last varying fastest

   int rem = pos, total = count;
   const int ndims = MIN(vlog_ranges(decl), MAX_INST_DIMS);
   for (int i = 0; i < ndims; i++) {
      int64_t left, right;
      (void)elab_instance_array_dim(decl, i, &left, &right);

      const int size = llabs(left - right) + 1;
      total /= size;

      const int j = rem / total;
      rem %= total;

      index[i] = left >= right ? left - j : left + j;
   }

   return ndims;
}

static vlog_node_t elab_array_element(vlog_node_t inst, int pos, int count)
{
   // A copy of an element of an instance array which remembers its position

   int64_t index[MAX_INST_DIMS];
   const int ndims = elab_array_indices(inst, pos, count, index);

   LOCAL_TEXT_BUF tb = tb_new();
   tb_cat(tb, istr(vlog_ident(inst)));
   for (int i = 0; i < ndims; i++)
      tb_printf(tb, "[%"PRIi64"]", index[i]);

   vlog_node_t e = vlog_new(V_MOD_INST);
   vlog_set_ident(e, ident_new(tb_get(tb)));
   vlog_set_loc(e, vlog_loc(inst));
   vlog_set_ival(e, ((int64_t)count << 32) | pos);

   const int nparams = vlog_params(inst);
   for (int i = 0; i < nparams; i++)
      vlog_add_param(e, vlog_param(inst, i));

   return e;
}

static vlog_node_t elab_number(int64_t value, const loc_t *loc)
{
   vlog_node_t n = vlog_new(V_NUMBER);
   vlog_set_number(n, number_from_int(value));
   vlog_set_loc(n, loc);
   return n;
}

static vlog_node_t elab_number_slice(vlog_node_t value, unsigned from,
                                     unsigned n)
{
   // N bits of a number starting FROM bits below its most significant bit

   const unsigned vw = vlog_width(value);
   jit_scalar_t abits = { .integer = 0 }, bbits = { .integer = 0 };
   number_t num = vlog_number(value);
   for (unsigned i = 0; i < n; i++) {
      const vlog_logic_t bit = number_bit(num, vw - from - n + i);
      abits.integer |= (uint64_t)(bit & 1) << i;
      bbits.integer |= (uint64_t)(bit >> 1) << i;
   }

   vlog_node_t part = vlog_new(V_NUMBER);
   vlog_set_number(part, number_from_jit(n, false, abits, bbits));
   vlog_set_loc(part, vlog_loc(value));
   return part;
}

static vlog_node_t elab_bit_slice(vlog_node_t value, unsigned from,
                                  unsigned n)
{
   // N bits of VALUE starting FROM bits below its most significant bit or
   // null if that cannot be selected

   const unsigned vw = vlog_width(value);
   if (from == 0 && n == vw)
      return value;
   else if (vlog_kind(value) == V_NUMBER && n <= 64)
      return elab_number_slice(value, from, n);

   vlog_node_t base = value;
   int64_t msb = vw - 1, lsb = 0;
   switch (vlog_kind(value)) {
   case V_REF:
      {
         vlog_node_t dim = vlog_get_dim(value, 0);
         if (dim != NULL) {
            if (!vlog_get_const(vlog_left(dim), &msb)
                || !vlog_get_const(vlog_right(dim), &lsb))
               return NULL;
         }
      }
      break;
   case V_PART_SELECT:
      {
         // Select from the same bits of the prefix
         base = vlog_value(value);

         int64_t l, r;
         if (!vlog_get_const(vlog_left(value), &l)
             || !vlog_get_const(vlog_right(value), &r))
            return NULL;

         switch (vlog_subkind(value)) {
         case V_RANGE_CONST:
            msb = l;
            lsb = r;
            break;
         case V_RANGE_POS:   // Base and width
            msb = l + r - 1;
            lsb = l;
            break;
         case V_RANGE_NEG:
            msb = l;
            lsb = l - r + 1;
            break;
         }
      }
      break;
   default:
      break;
   }

   int64_t left, right;
   if (msb >= lsb) {
      left = msb - (int64_t)from;
      right = left - n + 1;
   }
   else {
      left = msb + (int64_t)from;
      right = left + n - 1;
   }

   vlog_node_t ps = vlog_new(V_PART_SELECT);
   vlog_set_subkind(ps, V_RANGE_CONST);
   vlog_set_value(ps, base);
   vlog_set_left(ps, elab_number(left, vlog_loc(value)));
   vlog_set_right(ps, elab_number(right, vlog_loc(value)));
   vlog_set_loc(ps, vlog_loc(value));
   return ps;
}

static vlog_node_t elab_unpacked_element(vlog_node_t port, vlog_node_t value,
                                         int pos, int count)
{
   // An unpacked array whose outermost unpacked dimensions match the
   // instance array is connected element by element from the left
   // (IEEE 1800-2017 23.3.3.5), or null if the connection is not sliced.

   vlog_node_t ref = value;
   int64_t sleft = 0, sright = 0;
   bool selected = false;

   if (vlog_kind(value) == V_PART_SELECT
       && vlog_subkind(value) == V_RANGE_CONST
       && vlog_kind(vlog_value(value)) == V_REF) {
      ref = vlog_value(value);
      if (!vlog_get_const(vlog_left(value), &sleft)
          || !vlog_get_const(vlog_right(value), &sright))
         return NULL;
      selected = true;
   }

   if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
      return NULL;

   vlog_node_t decl = vlog_ref(ref);
   switch (vlog_kind(decl)) {
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
      break;
   default:
      return NULL;
   }

   vlog_node_t pdecl = vlog_kind(port) == V_PORT_DECL && vlog_has_ref(port)
      ? vlog_ref(port) : port;
   int port_udims = 0;
   const int pranges = vlog_ranges(pdecl);
   for (int i = 0; i < pranges; i++) {
      if (vlog_subkind(vlog_range(pdecl, i)) == V_DIM_UNPACKED)
         port_udims++;
   }
   for (vlog_node_t t = vlog_get_type(pdecl);
        t != NULL && vlog_kind(t) == V_DATA_TYPE
           && vlog_subkind(t) == DT_DYNARRAY && vlog_ranges(t) == 1
           && vlog_subkind(vlog_range(t, 0)) == V_DIM_UNPACKED;
        t = vlog_get_type(vlog_type(t)))
      port_udims++;

   int64_t lefts[MAX_INST_DIMS], rights[MAX_INST_DIMS];
   int decl_udims = 0;
   const int dranges = vlog_ranges(decl);
   for (int i = 0; i < dranges; i++) {
      vlog_node_t dim = vlog_range(decl, i);
      if (vlog_subkind(dim) != V_DIM_UNPACKED)
         continue;
      if (decl_udims >= MAX_INST_DIMS || !vlog_has_left(dim))
         return NULL;
      if (!vlog_get_const(vlog_left(dim), &lefts[decl_udims])
          || !vlog_get_const(vlog_right(dim), &rights[decl_udims]))
         return NULL;
      decl_udims++;
   }
   for (vlog_node_t t = vlog_get_type(decl);
        t != NULL && vlog_kind(t) == V_DATA_TYPE
           && vlog_subkind(t) == DT_DYNARRAY && vlog_ranges(t) == 1
           && vlog_subkind(vlog_range(t, 0)) == V_DIM_UNPACKED;
        t = vlog_get_type(vlog_type(t))) {
      vlog_node_t dim = vlog_range(t, 0);
      if (decl_udims >= MAX_INST_DIMS || !vlog_has_left(dim))
         return NULL;
      if (!vlog_get_const(vlog_left(dim), &lefts[decl_udims])
          || !vlog_get_const(vlog_right(dim), &rights[decl_udims]))
         return NULL;
      decl_udims++;
   }

   const int nslice = decl_udims - port_udims;
   if (nslice <= 0)
      return NULL;

   if (selected) {
      if (nslice != 1 || llabs(sleft - sright) + 1 != count)
         return NULL;

      // An unpacked array slice is taken in the declared element order
      const bool decl_desc = lefts[0] > rights[0];
      const int64_t start = decl_desc ? MAX(sleft, sright)
                                      : MIN(sleft, sright);
      const int64_t idx = decl_desc ? start - pos : start + pos;

      vlog_node_t bs = vlog_new(V_BIT_SELECT);
      vlog_set_loc(bs, vlog_loc(value));
      vlog_set_value(bs, ref);
      vlog_add_param(bs, elab_number(idx, vlog_loc(value)));
      return bs;
   }

   int64_t total = 1;
   for (int d = 0; d < nslice; d++) {
      const int64_t sz = llabs(lefts[d] - rights[d]) + 1;
      if (sz <= 0 || total > INT32_MAX / sz)
         return NULL;
      total *= sz;
   }

   if (total != count)
      return NULL;

   vlog_node_t bs = vlog_new(V_BIT_SELECT);
   vlog_set_loc(bs, vlog_loc(value));
   vlog_set_value(bs, ref);

   int rem = pos, rem_total = count;
   for (int d = 0; d < nslice; d++) {
      const int sz = (int)(llabs(lefts[d] - rights[d]) + 1);
      rem_total /= sz;
      const int j = rem / rem_total;
      rem %= rem_total;
      const int64_t idx = lefts[d] >= rights[d]
         ? lefts[d] - j : lefts[d] + j;
      vlog_add_param(bs, elab_number(idx, vlog_loc(value)));
   }
   return bs;
}

static vlog_node_t elab_array_port_value(vlog_node_t inst, vlog_node_t port,
                                         vlog_node_t value)
{
   // A connection as wide as the whole array is divided between the
   // elements, otherwise every element is connected to the same value

   const int count = vlog_ival(inst) >> 32, pos = vlog_ival(inst) & 0xffffffff;

   if (vlog_kind(value) == V_HIER_REF && !vlog_has_ref(value))
      return value;   // Bound later and takes the width of the port

   if (count >= 1) {
      vlog_node_t elem = elab_unpacked_element(port, value, pos, count);
      if (elem != NULL)
         return elem;
   }

   const unsigned pw = vlog_width(port), vw = vlog_width(value);

   if (count >= 2 && vw != pw && vw != pw * count
       && vlog_kind(value) != V_NUMBER) {
      // The connection must be as wide as one port or all of the ports
      error_at(vlog_loc(value), "connection to port %pQ of an instance array "
               "must be %u or %u bits wide but is %u bits", vlog_ident(port),
               pw, pw * count, vw);
      return value;
   }

   if (count < 2 || vw != pw * count)
      return value;

   if (vlog_kind(value) == V_CONCAT) {
      // The element takes the bits at its position from whichever parts of
      // the concatenation cover them, which need not line up with the ports
      int64_t repeat = 1;
      if (vlog_has_value(value) && !vlog_get_const(vlog_value(value), &repeat))
         repeat = 0;

      vlog_node_t result = NULL;
      const unsigned first = pw * pos, last = first + pw;
      unsigned offset = 0;
      const int nparts = vlog_params(value);
      for (int64_t r = 0; r < repeat && offset < last; r++) {
         for (int i = 0; i < nparts && offset < last; i++) {
            vlog_node_t part = vlog_param(value, i);
            const unsigned w = vlog_width(part), start = offset;
            offset += w;

            const unsigned lo = MAX(start, first), hi = MIN(offset, last);
            if (lo >= hi)
               continue;

            vlog_node_t sel = elab_bit_slice(part, lo - start, hi - lo);
            if (sel == NULL) {
               error_at(vlog_loc(part), "sorry, this part of a concatenation "
                        "cannot be divided between the elements of an "
                        "instance array");
               return value;
            }

            if (result == NULL && hi - lo == pw)
               return sel;
            else if (result == NULL) {
               result = vlog_new(V_CONCAT);
               vlog_set_loc(result, vlog_loc(value));
            }

            vlog_add_param(result, sel);
         }
      }

      if (result == NULL) {
         error_at(vlog_loc(value), "sorry, the parts of this concatenation do "
                  "not match the ports of the instance array");
         return value;
      }

      return result;
   }

   vlog_node_t sel = elab_bit_slice(value, pw * pos, pw);
   if (sel == NULL) {
      if (vlog_kind(value) == V_REF)
         return value;

      error_at(vlog_loc(value), "sorry, this connection cannot be divided "
               "between the elements of an instance array");
      return value;
   }

   return sel;
}

static vlog_node_t elab_iface_element(vlog_node_t value, int pos, int count)
{
   // Element of an array of interface instances or interface ports where
   // the position is counted from the left.  Supports partial indexing
   // (e.g. a row of a 2D array) and trailing constant slices (e.g. a[1][1:3]).

   if (vlog_kind(value) != V_HIER_REF)
      return value;

   vlog_node_t mr = vlog_value(value);
   if (vlog_kind(mr) != V_MOD_REF || !vlog_has_ref(mr))
      return value;

   vlog_node_t decl = vlog_ref(mr);
   if ((vlog_kind(decl) != V_MOD_INST && vlog_kind(decl) != V_IFACE_PORT)
       || vlog_ranges(decl) == 0)
      return value;

   const int ndims = vlog_ranges(decl);
   const int nparams = vlog_params(mr);
   const bool slice = nparams > 0
      && vlog_kind(vlog_param(mr, nparams - 1)) == V_DIMENSION;
   const int nfixed = slice ? nparams - 1 : nparams;

   for (int i = 0; i < nfixed; i++) {
      if (vlog_kind(vlog_param(mr, i)) == V_DIMENSION) {
         error_at(vlog_loc(value), "sorry, this slice of an array of "
                  "interface instances is not supported");
         return value;
      }
   }

   if (!slice && nfixed >= ndims)
      return value;

   int64_t sleft = 0, sright = 0;
   int64_t lefts[MAX_INST_DIMS], rights[MAX_INST_DIMS];
   int total = 1;

   if (slice) {
      vlog_node_t dim = vlog_param(mr, nparams - 1);
      if (nfixed + 1 != ndims || !vlog_get_const(vlog_left(dim), &sleft)
          || !vlog_get_const(vlog_right(dim), &sright)) {
         error_at(vlog_loc(value), "sorry, this slice of an array of "
                  "interface instances is not supported");
         return value;
      }
      total = (int)(llabs(sleft - sright) + 1);
   }
   else {
      const int rem_dims = ndims - nfixed;
      if (rem_dims > MAX_INST_DIMS)
         return value;
      for (int d = 0; d < rem_dims; d++) {
         if (!elab_instance_array_dim(decl, nfixed + d, &lefts[d], &rights[d]))
            return value;
         const int64_t sz = llabs(lefts[d] - rights[d]) + 1;
         if (sz <= 0 || total > INT32_MAX / sz)
            return value;
         total *= (int)sz;
      }
   }

   if (total == 0)
      return value;

   if (total != count) {
      error_at(vlog_loc(value), "array of interface instances %pQ has %d "
               "elements but the port is connected to an array of %d "
               "instances", vlog_ident(mr), total, count);
      return value;
   }

   vlog_node_t emr = vlog_new(V_MOD_REF);
   vlog_set_ident(emr, vlog_ident(mr));
   vlog_set_ref(emr, decl);
   vlog_set_loc(emr, vlog_loc(mr));
   if (vlog_has_value(mr))
      vlog_set_value(emr, vlog_value(mr));
   for (int i = 0; i < nfixed; i++)
      vlog_add_param(emr, vlog_param(mr, i));

   if (slice) {
      const int64_t idx = sleft >= sright ? sleft - pos : sleft + pos;
      vlog_add_param(emr, elab_number(idx, vlog_loc(mr)));
   }
   else {
      const int rem_dims = ndims - nfixed;
      int rem = pos, rem_total = count;
      for (int d = 0; d < rem_dims; d++) {
         const int sz = (int)(llabs(lefts[d] - rights[d]) + 1);
         rem_total /= sz;
         const int j = rem / rem_total;
         rem %= rem_total;
         const int64_t idx = lefts[d] >= rights[d]
            ? lefts[d] - j : lefts[d] + j;
         vlog_add_param(emr, elab_number(idx, vlog_loc(mr)));
      }
   }

   vlog_node_t href = vlog_new(V_HIER_REF);
   vlog_set_ident(href, vlog_ident(value));
   vlog_set_value(href, emr);
   vlog_set_loc(href, vlog_loc(value));
   vlog_set_flags(href, vlog_flags(value) & VLOG_F_FROM_BIND);
   vlog_set_global_flags(href, VLOG_GF_HIER_REF);
   return href;
}

static hash_t *elab_ic_types = NULL;   // Interconnect to its port net type

static vlog_node_t elab_nettype_of(vlog_node_t decl)
{
   // The user-defined net type of the declaration or null

   if (!vlog_has_type(decl))
      return NULL;

   vlog_node_t t = vlog_type(decl);
   if (vlog_kind(t) != V_TYPE_DECL || !(vlog_flags(t) & VLOG_F_NETTYPE))
      return NULL;

   while (vlog_has_type(t) && vlog_kind(vlog_type(t)) == V_TYPE_DECL
          && (vlog_flags(vlog_type(t)) & VLOG_F_NETTYPE))
      t = vlog_type(t);

   return t;
}

static bool elab_same_data_type(vlog_node_t a, vlog_node_t b)
{
   // Matching data types of a nettype or declaration on each side of a
   // port (6.22.1)

   if (!vlog_has_type(a) || !vlog_has_type(b))
      return false;
   else if (vlog_ranges(a) != vlog_ranges(b))
      return false;   // Unpacked dimensions

   vlog_node_t ta = vlog_get_type(a), tb = vlog_get_type(b);
   if (ta == NULL || tb == NULL)
      return false;
   else if (ta == tb)
      return true;
   else if (vlog_kind(ta) != V_DATA_TYPE || vlog_kind(tb) != V_DATA_TYPE)
      return false;
   else if (vlog_is_real(ta) || vlog_is_real(tb))
      return vlog_subkind(ta) == vlog_subkind(tb);
   else
      return vlog_size(ta) == vlog_size(tb)
         && vlog_is_signed(ta) == vlog_is_signed(tb)
         && vlog_is_four_state(ta) == vlog_is_four_state(tb);
}

static bool elab_is_interconnect(vlog_node_t decl)
{
   if (!vlog_has_type(decl))
      return false;

   vlog_node_t t = vlog_type(decl);
   return vlog_kind(t) == V_DATA_TYPE && (vlog_flags(t) & VLOG_F_USERNET)
      && vlog_ranges(t) == 0 && vlog_ranges(decl) == 0;
}

static object_t *elab_find_instance_unit(vlog_node_t v, const elab_ctx_t *ctx,
                                         ident_t *qual);

static vlog_node_t elab_ic_nettype(vlog_node_t scope, vlog_node_t decl,
                                   vlog_node_t alt, int depth,
                                   const elab_ctx_t *ctx)
{
   // The user-defined net type of the ports which an interconnect net
   // connects in the instances of a module, looking through the ports of
   // generic modules which are interconnects themselves (6.6.8)

   if (depth > 16)
      return NULL;

   const int nstmts = vlog_stmts(scope);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t list = vlog_stmt(scope, i);
      if (vlog_kind(list) != V_INST_LIST)
         continue;

      ident_t qual;
      object_t *obj = elab_find_instance_unit(list, ctx, &qual);
      vlog_node_t mod = obj != NULL ? vlog_from_object(obj) : NULL;
      if (mod == NULL || vlog_kind(mod) != V_MODULE)
         continue;

      const int nports = vlog_ports(mod);
      const int ninsts = vlog_stmts(list);
      for (int j = 0; j < ninsts; j++) {
         vlog_node_t inst = vlog_stmt(list, j);
         const int nparams = vlog_params(inst);
         for (int k = 0; k < nparams; k++) {
            vlog_node_t conn = vlog_param(inst, k);
            if (vlog_kind(conn) != V_PORT_CONN || !vlog_has_value(conn))
               continue;

            vlog_node_t value = vlog_value(conn);
            if (vlog_kind(value) != V_REF || !vlog_has_ref(value)
                || (vlog_ref(value) != decl && vlog_ref(value) != alt))
               continue;

            vlog_node_t port = NULL;
            for (int n = 0; n < nports && port == NULL; n++) {
               vlog_node_t p = vlog_ref(vlog_port(mod, n));
               if (vlog_has_ident(conn) ? vlog_ident(p) == vlog_ident(conn)
                   : n == k)
                  port = p;
            }

            if (port == NULL)
               continue;

            vlog_node_t nt = elab_nettype_of(port);
            if (nt == NULL && elab_is_interconnect(port))
               nt = elab_ic_nettype(mod, port, vlog_has_ref(port)
                                    ? vlog_ref(port) : NULL, depth + 1, ctx);

            if (nt != NULL)
               return nt;
         }
      }
   }

   return NULL;
}

static void elab_infer_interconnects(vlog_node_t body, const elab_ctx_t *ctx)
{
   // A scalar interconnect net becomes a net of the user-defined net type
   // of the ports it connects (6.6.8, 23.3.3.4)

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) != V_NET_DECL || !elab_is_interconnect(d))
         continue;

      vlog_node_t port = NULL;
      for (int j = 0; j < ndecls && port == NULL; j++) {
         vlog_node_t p = vlog_decl(body, j);
         if (vlog_kind(p) == V_PORT_DECL && vlog_has_ref(p)
             && vlog_ref(p) == d)
            port = p;
      }

      vlog_node_t nt = elab_ic_nettype(body, d, port, 0, ctx);
      if (nt != NULL)
         vlog_set_interconnect_nettype(d, nt);
   }
}

static void elab_check_nettype_conn(vlog_node_t port, vlog_node_t value,
                                    const loc_t *where)
{
   // IEEE 1800-2017 23.3.3.5, 6.6.8: a port merges the nets it connects so
   // their user-defined net types shall match

   vlog_node_t root = value;
   bool whole = true;
   while (vlog_kind(root) == V_BIT_SELECT || vlog_kind(root) == V_PART_SELECT) {
      root = vlog_value(root);
      whole = false;
   }

   if (vlog_kind(root) != V_REF || !vlog_has_ref(root))
      return;

   vlog_node_t decl = vlog_ref(root);
   switch (vlog_kind(decl)) {
   case V_NET_DECL:
   case V_VAR_DECL:
   case V_PORT_DECL:
      break;
   default:
      return;
   }

   vlog_node_t pt = elab_nettype_of(port), nt = elab_nettype_of(decl);

   bool interconnect = false;
   if (vlog_has_type(decl)) {
      vlog_node_t t = vlog_type(decl);
      interconnect = vlog_kind(t) == V_DATA_TYPE
         && (vlog_flags(t) & VLOG_F_USERNET) && vlog_kind(decl) != V_VAR_DECL;
   }

   bool port_interconnect = false;
   if (vlog_has_type(port)) {
      vlog_node_t t = vlog_type(port);
      port_interconnect = vlog_kind(t) == V_DATA_TYPE
         && (vlog_flags(t) & VLOG_F_USERNET);
   }

   if (port_interconnect)
      return;

   if (interconnect) {
      // The bits of an interconnect can resolve with different net types
      if (pt == NULL || !whole)
         return;

      if (elab_ic_types == NULL)
         elab_ic_types = hash_new(64);

      vlog_node_t first = hash_get(elab_ic_types, decl);
      if (first == NULL)
         hash_put(elab_ic_types, decl, pt);
      else if (first != pt)
         error_at(where, "interconnect '%s' connects ports of incompatible "
                  "nettypes %s and %s", istr(vlog_ident(decl)),
                  istr(vlog_ident(first)), istr(vlog_ident(pt)));
      return;
   }

   // If only one side is of a user-defined nettype the connection is a
   // continuous assignment from source to sink which needs matching data
   // types and an input or output port
   const bool one_sided = (pt != NULL && nt == NULL
                           && vlog_kind(decl) == V_NET_DECL)
      || (pt == NULL && nt != NULL && vlog_kind(port) == V_PORT_DECL);
   const bool assignable = vlog_kind(port) == V_PORT_DECL
      && (vlog_subkind(port) == V_PORT_INPUT
          || vlog_subkind(port) == V_PORT_OUTPUT)
      && whole && elab_same_data_type(port, decl);

   if (one_sided && assignable) {
      // A net of a structure type mixing real and integral members is
      // resolved from the drivers in its own module only
      vlog_node_t udn = pt ?: nt;
      if (vlog_has_ident2(udn) && vlog_has_type(udn)
          && vlog_is_dynamic_type(vlog_type(udn))
          && !vlog_nettype_is_flat(vlog_type(udn)))
         error_at(where, "sorry, connecting a port of a built-in net type "
                  "or variable to a net of nettype %s is not supported for "
                  "this data type", istr(vlog_ident(udn)));
      return;
   }
   else if (pt != NULL && nt == NULL && vlog_kind(decl) == V_NET_DECL)
      error_at(where, "cannot connect net '%s' of a built-in net type to "
               "port '%s' of nettype %s", istr(vlog_ident(decl)),
               istr(vlog_ident(port)), istr(vlog_ident(pt)));
   else if (pt != NULL && nt != NULL && pt != nt)
      error_at(where, "cannot connect net '%s' of nettype %s to port '%s' of "
               "nettype %s", istr(vlog_ident(decl)), istr(vlog_ident(nt)),
               istr(vlog_ident(port)), istr(vlog_ident(pt)));
   else if (pt == NULL && nt != NULL && vlog_kind(port) == V_PORT_DECL)
      error_at(where, "cannot connect net '%s' of nettype %s to port '%s' of "
               "a built-in net type", istr(vlog_ident(decl)),
               istr(vlog_ident(nt)), istr(vlog_ident(port)));
}
static bool elab_is_event_formal(vlog_node_t port);
static vlog_node_t elab_conn_event(vlog_node_t conn);

static vlog_node_t elab_path_root(vlog_node_t v)
{
   while (vlog_kind(v) == V_BIT_SELECT || vlog_kind(v) == V_PART_SELECT)
      v = vlog_value(v);
   return v;
}

typedef struct {
   vlog_node_t  body;
   vlog_node_t  map;
   vlog_node_t  path;
   bool         ok;
} elab_path_ctx_t;

static vlog_node_t elab_find_input_port(vlog_node_t body, ident_t name)
{
   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t pd = vlog_ref(vlog_port(body, i));
      if (vlog_ident(pd) == name && vlog_subkind(pd) != V_PORT_OUTPUT)
         return pd;
   }

   return NULL;
}

static vlog_node_t elab_find_local_net(vlog_node_t body, ident_t name)
{
   // A net or variable of the module a path condition may read: whole
   // packed values only

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      switch (vlog_kind(d)) {
      case V_NET_DECL:
      case V_VAR_DECL:
         if (vlog_ident(d) == name && vlog_ranges(d) == 0
             && vlog_has_type(d) && !vlog_is_dynamic_type(vlog_type(d))
             && !vlog_is_real(d))
            return d;
         break;
      default:
         break;
      }
   }

   return NULL;
}

static void elab_path_ref_cb(vlog_node_t v, void *arg)
{
   elab_path_ctx_t *ctx = arg;

   if (vlog_kind(v) != V_REF || !ctx->ok)
      return;

   if (vlog_has_ref(v)) {
      switch (vlog_kind(vlog_ref(v))) {
      case V_LOCALPARAM:
      case V_PARAM_DECL:
      case V_ENUM_NAME:
      case V_GENVAR_DECL:
         return;
      default:
         break;
      }
   }

   if (elab_find_input_port(ctx->body, vlog_ident(v)) == NULL
       && elab_find_local_net(ctx->body, vlog_ident(v)) == NULL)
      ctx->ok = false;
}

static bool elab_path_valid(vlog_node_t body, vlog_node_t p)
{
   // The sources of a module path are input ports of the module and the
   // names in its condition input ports, nets or variables of the module

   const int nin = vlog_params(p);
   for (int i = 0; i < nin; i++) {
      vlog_node_t root = elab_path_root(vlog_param(p, i));
      if (elab_find_input_port(body, vlog_ident(root)) == NULL) {
         warn_at(vlog_loc(root), "module path source %pQ is not an input "
                 "port: the path is ignored", vlog_ident(root));
         return false;
      }
   }

   if (vlog_has_value(p)) {
      elab_path_ctx_t ctx = { .body = body, .ok = true };
      vlog_visit_only(vlog_value(p), elab_path_ref_cb, &ctx, V_REF);
      if (!ctx.ok) {
         warn_at(vlog_loc(vlog_value(p)), "the condition of a module path "
                 "may only use input ports, nets and variables of the "
                 "module and constants: the path is ignored");
         return false;
      }
   }

   return true;
}

static void elab_add_path_input(vlog_node_t map, vlog_node_t body,
                                ident_t name)
{
   vlog_node_t pd = elab_find_input_port(body, name);
   assert(pd != NULL);

   const int nparams = vlog_params(map);
   for (int i = 0; i < nparams; i++) {
      if (vlog_param(map, i) == pd)
         return;
   }

   vlog_add_param(map, pd);
}

static void elab_path_input_cb(vlog_node_t v, void *arg)
{
   elab_path_ctx_t *ctx = arg;

   if (vlog_kind(v) != V_REF)
      return;

   if (vlog_has_ref(v)) {
      switch (vlog_kind(vlog_ref(v))) {
      case V_LOCALPARAM:
      case V_PARAM_DECL:
      case V_ENUM_NAME:
      case V_GENVAR_DECL:
         return;
      default:
         break;
      }
   }

   if (elab_find_input_port(ctx->body, vlog_ident(v)) != NULL) {
      elab_add_path_input(ctx->map, ctx->body, vlog_ident(v));
      return;
   }

   // A net or variable of the module is read by the process of the path
   vlog_node_t d = elab_find_local_net(ctx->body, vlog_ident(v));
   assert(d != NULL);

   const int nparams = vlog_params(ctx->map);
   for (int i = 0; i < nparams; i++) {
      if (vlog_param(ctx->map, i) == d)
         return;
   }

   vlog_add_param(ctx->map, d);
}

static hset_t *elab_sdf_queried = NULL;
static hash_t *elab_sdf_cache = NULL;

static const sdf_inst_t *elab_sdf_query(sdf_annot_t *sdf, ident_t dotted,
                                        vlog_node_t mod, vlog_node_t body)
{
   if (sdf == NULL)
      return NULL;

   if (elab_sdf_queried != NULL && hset_contains(elab_sdf_queried, dotted))
      return (const sdf_inst_t *)hash_get(elab_sdf_cache, dotted);

   const sdf_inst_t *res = sdf_annot_instance(sdf, dotted, mod, body);
   if (elab_sdf_queried == NULL) {
      elab_sdf_queried = hset_new(64);
      elab_sdf_cache = hash_new(64);
   }
   hset_insert(elab_sdf_queried, dotted);
   if (res != NULL)
      hash_put(elab_sdf_cache, dotted, (void *)res);
   return res;
}

static bool elab_sdf_rec_has_nonzero(const sdf_inst_t *sdf,
                                     const sdf_rec_t *r)
{
   for (unsigned t = 0; t < r->nvals; t++) {
      if ((r->present & (1u << t)) && sdf->vals[r->vals + t] > 0)
         return true;
   }
   return false;
}

static bool elab_sdf_has_nonzero_path(const sdf_inst_t *sdf)
{
   if (sdf == NULL)
      return false;

   for (unsigned i = 0; i < sdf->nrecs; i++) {
      const sdf_rec_t *r = &(sdf->recs[i]);
      if ((r->kind == SDF_R_IOPATH || r->kind == SDF_R_DEVICE)
          && elab_sdf_rec_has_nonzero(sdf, r))
         return true;
   }
   return false;
}

static bool elab_sdf_has_nonzero_net(const sdf_inst_t *sdf)
{
   if (sdf == NULL)
      return false;

   for (unsigned i = 0; i < sdf->nrecs; i++) {
      const sdf_rec_t *r = &(sdf->recs[i]);
      if (r->kind == SDF_R_NET && elab_sdf_rec_has_nonzero(sdf, r))
         return true;
   }
   return false;
}

static bool elab_sdf_has_tcheck(const sdf_inst_t *sdf)
{
   if (sdf == NULL)
      return false;

   for (unsigned i = 0; i < sdf->nrecs; i++) {
      const sdf_rec_t *r = &(sdf->recs[i]);
      if (r->kind == SDF_R_TCHECK && r->present != 0)
         return true;
   }
   return false;
}

typedef struct {
   vlog_node_t inst;
   vlog_node_t list;
} elab_inst_entry_t;

static hash_t *elab_parent_inst_maps = NULL;
static A(hash_t *) elab_parent_inst_map_list = AINIT;

typedef struct {
   hash_t     *map;
   mem_pool_t *pool;
} elab_inst_map_ctx_t;

static void elab_inst_map_cb(vlog_node_t v, void *arg)
{
   if (vlog_kind(v) != V_INST_LIST)
      return;

   elab_inst_map_ctx_t *mc = arg;
   const int ninst = vlog_stmts(v);
   for (int i = 0; i < ninst; i++) {
      vlog_node_t inst = vlog_stmt(v, i);
      if (vlog_kind(inst) == V_MOD_INST && vlog_has_ident(inst)) {
         elab_inst_entry_t *e = pool_malloc(mc->pool, sizeof(elab_inst_entry_t));
         e->inst = inst;
         e->list = v;
         hash_put(mc->map, vlog_ident(inst), e);
      }
   }
}

static hash_t *elab_get_parent_inst_map(vlog_node_t p_body,
                                        const elab_ctx_t *p_ctx)
{
   if (elab_parent_inst_maps == NULL)
      elab_parent_inst_maps = hash_new(32);

   hash_t *map = hash_get(elab_parent_inst_maps, p_body);
   if (map != NULL)
      return map;

   map = hash_new(64);
   elab_inst_map_ctx_t mc = { .map = map, .pool = p_ctx->pool };
   vlog_visit_only(p_body, elab_inst_map_cb, &mc, V_INST_LIST);
   hash_put(elab_parent_inst_maps, p_body, map);
   APUSH(elab_parent_inst_map_list, map);
   return map;
}

static vlog_node_t elab_unwrap_port_decl(vlog_node_t d)
{
   return (d != NULL && vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      ? vlog_ref(d) : d;
}

static unsigned elab_expr_bit_width(vlog_node_t expr)
{
   switch (vlog_kind(expr)) {
   case V_BIT_SELECT:
      return 1;
   case V_PART_SELECT:
      {
         vlog_node_t l = vlog_left(expr), r = vlog_right(expr);
         if (vlog_kind(l) == V_NUMBER && vlog_kind(r) == V_NUMBER) {
            int64_t lv = number_integer(vlog_number(l));
            int64_t rv = number_integer(vlog_number(r));
            if (vlog_subkind(expr) == V_RANGE_CONST)
               return (unsigned)(lv >= rv ? (lv - rv + 1) : (rv - lv + 1));
            else
               return (unsigned)(rv > 0 ? rv : 1);
         }
         return 1;
      }
   case V_CONCAT:
      {
         unsigned sum = 0;
         const int np = vlog_params(expr);
         for (int i = 0; i < np; i++)
            sum += elab_expr_bit_width(vlog_param(expr, i));
         return sum > 0 ? sum : 1;
      }
   case V_REF:
      if (vlog_has_ref(expr)) {
         vlog_node_t d = elab_unwrap_port_decl(vlog_ref(expr));
         vlog_node_t dt = vlog_has_type(d) ? vlog_type(d) : NULL;
         if (dt != NULL && vlog_kind(dt) == V_DATA_TYPE && vlog_ranges(dt) == 1) {
            int64_t left, right;
            if (vlog_bounds(vlog_range(dt, 0), &left, &right))
               return (unsigned)(left >= right
                                 ? (left - right + 1) : (right - left + 1));
         }
      }
      return 1;
   default:
      return 1;
   }
}

static bool elab_extract_decl_bit(vlog_node_t expr, vlog_node_t *out_decl,
                                  int32_t *out_bit)
{
   if (expr == NULL)
      return false;

   switch (vlog_kind(expr)) {
   case V_REF:
      if (!vlog_has_ref(expr))
         return false;
      *out_decl = elab_unwrap_port_decl(vlog_ref(expr));
      *out_bit = -1;
      return true;
   case V_BIT_SELECT:
      {
         vlog_node_t base = vlog_value(expr);
         if (vlog_kind(base) != V_REF || !vlog_has_ref(base))
            return false;
         *out_decl = elab_unwrap_port_decl(vlog_ref(base));
         *out_bit = -1;
         if (vlog_params(expr) == 1
             && vlog_kind(vlog_param(expr, 0)) == V_NUMBER) {
            number_t n = vlog_number(vlog_param(expr, 0));
            if (number_is_defined(n))
               *out_bit = (int32_t)number_integer(n);
         }
         return true;
      }
   case V_PART_SELECT:
      {
         vlog_node_t base = vlog_value(expr);
         if (vlog_kind(base) != V_REF || !vlog_has_ref(base))
            return false;
         *out_decl = elab_unwrap_port_decl(vlog_ref(base));
         *out_bit = -1;
         return true;
      }
   default:
      return false;
   }
}

static bool elab_decl_range(vlog_node_t decl, int64_t *left, int64_t *right)
{
   vlog_node_t d = elab_unwrap_port_decl(decl);
   vlog_node_t dt = vlog_has_type(d) ? vlog_type(d) : NULL;
   return dt != NULL && vlog_kind(dt) == V_DATA_TYPE && vlog_ranges(dt) == 1
      && vlog_bounds(vlog_range(dt, 0), left, right);
}

static int32_t elab_decl_index(vlog_node_t decl, int32_t pos)
{
   // The declared index of the bit POS places from the right end of DECL
   int64_t left = 0, right = 0;
   elab_decl_range(decl, &left, &right);
   return (int32_t)(left >= right ? right + pos : right - pos);
}

static int32_t elab_decl_pos(vlog_node_t decl, int64_t index)
{
   int64_t left = 0, right = 0;
   elab_decl_range(decl, &left, &right);
   return (int32_t)llabs(index - right);
}

static bool elab_part_select_const(vlog_node_t sel, int64_t *left,
                                   int64_t *right)
{
   if (vlog_subkind(sel) != V_RANGE_CONST)
      return false;

   vlog_node_t l = vlog_left(sel), r = vlog_right(sel);
   if (vlog_kind(l) != V_NUMBER || vlog_kind(r) != V_NUMBER)
      return false;

   *left = number_integer(vlog_number(l));
   *right = number_integer(vlog_number(r));
   return true;
}

static bool elab_load_expr(vlog_node_t expr, int32_t pos, vlog_node_t *decl,
                           int32_t *index, int32_t *decl_pos)
{
   // The net and the bit of it (INDEX is the declared index, DECL_POS
   // counts from the right) of the bit POS places from the right end of
   // the connection EXPR, -1 for all the bits.  The bit is -1 if not known.

   while (vlog_kind(expr) == V_CONCAT) {
      if (pos < 0)
         return false;

      int32_t off = 0;
      vlog_node_t found = NULL;
      for (int i = vlog_params(expr) - 1; i >= 0 && found == NULL; i--) {
         vlog_node_t elem = vlog_param(expr, i);
         const int32_t w = elab_expr_bit_width(elem);
         if (pos < off + w)
            found = elem;
         else
            off += w;
      }

      if (found == NULL)
         return false;

      expr = found;
      pos -= off;
   }

   int32_t bit = -1;
   if (!elab_extract_decl_bit(expr, decl, &bit))
      return false;

   *decl_pos = -1;
   *index = -1;

   switch (vlog_kind(expr)) {
   case V_REF:
      *decl_pos = pos;
      break;
   case V_BIT_SELECT:
      *index = bit;
      if (bit >= 0)
         *decl_pos = elab_decl_pos(*decl, bit);
      return true;
   case V_PART_SELECT:
      {
         int64_t left, right;
         if (pos >= 0 && elab_part_select_const(expr, &left, &right)) {
            if (pos > llabs(left - right))
               return false;
            *index = (int32_t)(left >= right ? right + pos : right - pos);
            *decl_pos = elab_decl_pos(*decl, *index);
         }
         return true;
      }
   default:
      return false;
   }

   if (pos >= 0)
      *index = elab_decl_index(*decl, pos);

   return true;
}

static bool elab_drv_matches_load_decl(vlog_node_t drv_expr, int32_t drv_pos,
                                       vlog_node_t load_decl, int32_t load_bit)
{
   // DRV_POS counts from the right end of the connection DRV_EXPR of the
   // driving port, -1 for all its bits
   if (drv_expr == NULL)
      return false;

   if (vlog_kind(drv_expr) == V_CONCAT && drv_pos < 0) {
      const int np = vlog_params(drv_expr);
      for (int i = 0; i < np; i++) {
         if (elab_drv_matches_load_decl(vlog_param(drv_expr, i), -1,
                                        load_decl, load_bit))
            return true;
      }
      return false;
   }

   vlog_node_t d_decl = NULL;
   int32_t d_bit = -1, d_pos;
   if (!elab_load_expr(drv_expr, drv_pos, &d_decl, &d_bit, &d_pos))
      return false;

   if (d_decl != load_decl)
      return false;

   if (d_bit >= 0 && load_bit >= 0)
      return d_bit == load_bit;
   return true;
}

static bool elab_drv_matches_load(vlog_node_t drv_expr, int32_t drv_bit,
                                  vlog_node_t drv_port_decl,
                                  vlog_node_t load_actual, int32_t load_pos)
{
   if (load_actual == NULL)
      return false;

   if (vlog_kind(load_actual) == V_CONCAT && load_pos < 0) {
      const int np = vlog_params(load_actual);
      for (int i = 0; i < np; i++) {
         if (elab_drv_matches_load(drv_expr, drv_bit, drv_port_decl,
                                   vlog_param(load_actual, i), load_pos))
            return true;
      }
      return false;
   }

   vlog_node_t load_decl = NULL;
   int32_t load_bit = -1, load_dpos;
   if (!elab_load_expr(load_actual, load_pos, &load_decl, &load_bit,
                       &load_dpos))
      return false;

   const int32_t drv_pos = (drv_bit >= 0 && drv_port_decl != NULL)
      ? elab_decl_pos(drv_port_decl, drv_bit) : drv_bit;
   return elab_drv_matches_load_decl(drv_expr, drv_pos, load_decl, load_bit);
}

static inline ident_t elab_ctx_sdf_dotted(const elab_ctx_t *ctx)
{
   return ctx->sdf_dotted != NULL ? ctx->sdf_dotted : ctx->dotted;
}

static bool elab_interconnect_here(const sdf_rec_t *rec, int32_t load_pos,
                                   vlog_node_t load_actual,
                                   const elab_ctx_t *p)
{
   assert(rec->src_inst != NULL);
   if (p == NULL || p->out == NULL || tree_decls(p->out) == 0)
      return false;

   tree_t h = tree_decl(p->out, 0);
   tree_t wrap = (tree_kind(h) == T_HIER) ? tree_ref(h) : h;
   if (wrap == NULL || tree_kind(wrap) != T_VERILOG)
      return false;

   vlog_node_t p_body = tree_vlog(wrap);
   ident_t p_sdf = elab_ctx_sdf_dotted(p);

   // Case 1: driver is a port of the enclosing module itself
   if (rec->src_inst == p_sdf) {
      vlog_node_t p_port = NULL;
      const int nports = vlog_ports(p_body);
      if (rec->src_port_name != NULL) {
         for (int i = 0; i < nports; i++) {
            vlog_node_t pr = vlog_ref(vlog_port(p_body, i));
            if (vlog_ident(pr) == rec->src_port_name) {
               p_port = pr;
               break;
            }
         }
      }
      else if (rec->src_port >= 0 && rec->src_port < nports)
         p_port = vlog_ref(vlog_port(p_body, rec->src_port));

      if (p_port == NULL)
         return false;

      vlog_node_t p_decl = elab_unwrap_port_decl(p_port);
      vlog_node_t load_decl = NULL;
      int32_t load_bit = -1, load_dpos;
      if (!elab_load_expr(load_actual, load_pos, &load_decl, &load_bit,
                          &load_dpos))
         return false;
      if (load_decl != p_decl)
         return false;
      if (rec->src_port_bit >= 0 && load_bit >= 0)
         return rec->src_port_bit == load_bit;
      return true;
   }

   // Check whether src_inst is below p->sdf_dotted
   const char *p_str = istr(p_sdf);
   const char *s_str = istr(rec->src_inst);
   const size_t p_len = strlen(p_str);
   if (strncmp(s_str, p_str, p_len) != 0 || s_str[p_len] != '.')
      return false;

   const char *rest = s_str + p_len + 1;
   ident_t head = NULL;
   const char *tail = NULL;
   sdf_path_split_first(rest, &head, &tail);
   hash_t *imap = elab_get_parent_inst_map(p_body, p);

   if (tail == NULL) {
      // Case 2: direct sibling instance in p_body
      elab_inst_entry_t *e = hash_get(imap, head);
      if (e == NULL)
         return false;

      vlog_node_t drv_inst = e->inst;
      ident_t qual;
      object_t *obj = elab_find_instance_unit(e->list, p, &qual);
      vlog_node_t drv_mod = obj != NULL ? vlog_from_object(obj) : NULL;

      ident_t target_port = rec->src_port_name;
      int target_idx = rec->src_port;
      vlog_node_t drv_port_decl = NULL;

      if (drv_mod != NULL
          && (vlog_kind(drv_mod) == V_MODULE
              || vlog_kind(drv_mod) == V_PRIMITIVE)) {
         const int nmp = vlog_ports(drv_mod);
         if (target_port != NULL) {
            for (int k = 0; k < nmp; k++) {
               vlog_node_t pr = vlog_port(drv_mod, k);
               if (vlog_has_ref(pr)
                   && vlog_ident(vlog_ref(pr)) == target_port) {
                  target_idx = k;
                  drv_port_decl = vlog_ref(pr);
                  break;
               }
            }
         }
         else if (target_idx >= 0 && target_idx < nmp) {
            vlog_node_t pr = vlog_port(drv_mod, target_idx);
            if (vlog_has_ref(pr)) {
               drv_port_decl = vlog_ref(pr);
               target_port = vlog_ident(drv_port_decl);
            }
         }
      }

      vlog_node_t drv_conn = NULL;
      const int nconns = vlog_params(drv_inst);
      for (int k = 0; k < nconns; k++) {
         vlog_node_t c = vlog_param(drv_inst, k);
         if (vlog_kind(c) != V_PORT_CONN || !vlog_has_value(c))
            continue;
         if (vlog_has_ident(c)) {
            if (target_port != NULL && vlog_ident(c) == target_port) {
               drv_conn = c;
               break;
            }
         }
         else if (target_idx >= 0 && k == target_idx) {
            drv_conn = c;
            break;
         }
      }

      if (drv_conn == NULL)
         return false;

      return elab_drv_matches_load(vlog_value(drv_conn), rec->src_port_bit,
                                   drv_port_decl, load_actual, load_pos);
   }
   else {
      // Case 3: descendant of a sibling instance in p_body
      elab_inst_entry_t *e = hash_get(imap, head);
      if (e == NULL)
         return false;

      const int nconns = vlog_params(e->inst);
      for (int k = 0; k < nconns; k++) {
         vlog_node_t c = vlog_param(e->inst, k);
         if (vlog_kind(c) == V_PORT_CONN && vlog_has_value(c)
             && elab_drv_matches_load(vlog_value(c), -1, NULL,
                                      load_actual, load_pos))
            return true;
      }
      return false;
   }
}

static vlog_node_t elab_ctx_vlog_body(const elab_ctx_t *c)
{
   if (c == NULL || c->out == NULL || tree_decls(c->out) == 0)
      return NULL;

   tree_t h = tree_decl(c->out, 0);
   tree_t wrap = (tree_kind(h) == T_HIER) ? tree_ref(h) : h;
   if (wrap == NULL || tree_kind(wrap) != T_VERILOG)
      return NULL;

   return tree_vlog(wrap);
}

static bool elab_interconnect_lift(const elab_ctx_t *p, vlog_node_t *actual,
                                   int32_t *pos)
{
   // The load is inside the module P: replace it with what the instance of
   // P connects to the port that the load is wired to, one level up.  A
   // wire that is assigned from the port is the same net as the port.
   const elab_ctx_t *gp = p->parent;
   vlog_node_t p_body = elab_ctx_vlog_body(p), gp_body = elab_ctx_vlog_body(gp);
   if (p_body == NULL || gp_body == NULL)
      return false;

   const int nports = vlog_ports(p_body);
   int pidx = -1;
   vlog_node_t decl = NULL;

   for (int depth = 0; depth < 8 && pidx < 0; depth++) {
      // The bit of the declaration that the expression is connected to
      int32_t index, dpos;
      if (!elab_load_expr(*actual, *pos, &decl, &index, &dpos))
         return false;

      for (int i = 0; i < nports; i++) {
         vlog_node_t pr = vlog_port(p_body, i);
         if (vlog_has_ref(pr) && elab_unwrap_port_decl(vlog_ref(pr)) == decl) {
            pidx = i;
            break;
         }
      }

      if (pidx >= 0) {
         *pos = dpos;
         break;
      }

      // Not a port: find the continuous assignment to the whole net
      vlog_node_t src = NULL;
      const int nstmts = vlog_stmts(p_body);
      for (int i = 0; i < nstmts && src == NULL; i++) {
         vlog_node_t st = vlog_stmt(p_body, i);
         if (vlog_kind(st) != V_ASSIGN)
            continue;

         vlog_node_t t = vlog_target(st);
         if (vlog_kind(t) == V_REF && vlog_has_ref(t)
             && elab_unwrap_port_decl(vlog_ref(t)) == decl)
            src = vlog_value(st);
      }

      if (src == NULL)
         return false;

      *actual = src;
      *pos = dpos;
   }

   if (pidx < 0)
      return false;

   const char *dot = strrchr(istr(p->dotted), '.');
   hash_t *imap = elab_get_parent_inst_map(gp_body, gp);
   elab_inst_entry_t *e =
      hash_get(imap, ident_new(dot != NULL ? dot + 1 : istr(p->dotted)));
   if (e == NULL)
      return false;

   const int nconns = vlog_params(e->inst);
   for (int k = 0; k < nconns; k++) {
      vlog_node_t c = vlog_param(e->inst, k);
      if (vlog_kind(c) != V_PORT_CONN || !vlog_has_value(c))
         continue;

      const bool match = vlog_has_ident(c)
         ? vlog_ident(c) == vlog_ident(decl) : k == pidx;
      if (match) {
         *actual = vlog_value(c);
         return true;
      }
   }

   return false;
}

static bool elab_interconnect_matches(const sdf_rec_t *rec,
                                      vlog_node_t load_actual,
                                      vlog_node_t load_port,
                                      const elab_ctx_t *ctx)
{
   // The driver is named by the full path of its instance but the load is
   // the pin of a leaf that may be any number of wrapper modules below the
   // cell, so climb from the load until the driver is inside the module
   // or is one of its own ports
   assert(rec->src_inst != NULL);

   // Position of the bit in the connection, counting from the right
   int32_t pos = rec->dst_bit;
   if (pos >= 0)
      pos = elab_decl_pos(load_port, pos);

   for (const elab_ctx_t *p = ctx->parent; p != NULL; p = p->parent) {
      if (sdf_path_is_prefix(elab_ctx_sdf_dotted(p), rec->src_inst))
         return elab_interconnect_here(rec, pos, load_actual, p);
      else if (!elab_interconnect_lift(p, &load_actual, &pos))
         return false;
   }

   return false;
}

static void elab_port_paths(vlog_node_t map, vlog_node_t port, int port_idx,
                            vlog_node_t body, const sdf_inst_t *sdf_inst,
                            const elab_ctx_t *ctx)
{
   // The module paths to an output port are kept in the connection of the
   // port, which is made for each instance, so they can be replaced one
   // instance at a time while the body is shared.  The parameters of the
   // connection are the paths, then the pulse limits, then the input ports
   // that the paths read, and an optional V_STRING holding per-instance SDF
   // override records.

   if (opt_get_int(OPT_NO_SPECIFY))
      return;
   else if (vlog_subkind(port) == V_PORT_INOUT) {
      // Bidirectional ports are not supported
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (vlog_kind(s) != V_SPECIFY)
            continue;

         const int nspec = vlog_stmts(s);
         for (int j = 0; j < nspec; j++) {
            vlog_node_t p = vlog_stmt(s, j);
            if (vlog_kind(p) != V_PATH || (vlog_subkind(p) & V_PATH_PULSE))
               continue;

            const int nout = vlog_decls(p);
            for (int k = 0; k < nout; k++) {
               vlog_node_t root = elab_path_root(vlog_decl(p, k));
               if (vlog_ident(root) == vlog_ident(port)) {
                  warn_at(vlog_loc(p), "module path delay to inout port %pQ "
                          "is not supported: the path is ignored",
                          vlog_ident(port));
                  return;
               }
            }
         }
      }

      if (sdf_inst != NULL) {
         for (unsigned r = 0; r < sdf_inst->nrecs; r++) {
            const sdf_rec_t *rec = &(sdf_inst->recs[r]);
            if (rec->kind == SDF_R_NET && rec->target == port_idx
                && elab_sdf_rec_has_nonzero(sdf_inst, rec)) {
               warn_at(vlog_loc(map), "SDF net delay to inout port %pQ "
                       "is not supported: ignored", vlog_ident(port));
               break;
            }
         }
      }

      return;
   }
   else if (vlog_subkind(port) == V_PORT_INPUT) {
      if (sdf_inst == NULL)
         return;

      int64_t eff[SDF_NVALS] = { 0 };
      bool may_nz = false;
      A(vlog_sdfval_rec_t) out_recs = AINIT;

      for (unsigned r = 0; r < sdf_inst->nrecs; r++) {
         const sdf_rec_t *rec = &(sdf_inst->recs[r]);
         if (rec->kind != SDF_R_NET || rec->target != port_idx)
            continue;

         if (rec->src_inst != NULL
             && !elab_interconnect_matches(rec, vlog_value(map), port, ctx))
            continue;

         sdf_annot_applied(ctx->sdf, sdf_inst, r);

         if (rec->present == 0)
            continue;

         vlog_sdfval_rec_t vr = {
            .kind    = VLOG_SDFVAL_NET,
            .flags   = (uint8_t)(rec->flags & SDF_RF_INCREMENT
                                 ? VLOG_SDFVAL_F_INCREMENT : 0),
            .present = rec->present,
            .target  = -1,
            .dst_bit = rec->dst_bit,
            .src_bit = -1,
         };
         for (unsigned t = 0; t < rec->nvals && t < VLOG_SDFVAL_MAX_VALS; t++) {
            if (!(rec->present & (1u << t)))
               continue;
            const int64_t v = sdf_inst->vals[rec->vals + t];
            vr.vals[t] = v;
            if (rec->dst_bit < 0) {
               if (rec->flags & SDF_RF_INCREMENT) {
                  eff[t] += v;
                  if (eff[t] < 0) eff[t] = 0;
               }
               else
                  eff[t] = v < 0 ? 0 : v;
            }
            else if (v > 0)
               may_nz = true;
         }
         APUSH(out_recs, vr);
      }

      if (!may_nz) {
         for (unsigned t = 0; t < SDF_NVALS; t++) {
            if (eff[t] > 0) {
               may_nz = true;
               break;
            }
         }
      }

      if (out_recs.count > 0 && may_nz) {
         vlog_node_t blob =
            vlog_sdfval_encode_node(out_recs.items, out_recs.count);
         vlog_set_loc(blob, vlog_loc(map));
         vlog_add_param(map, blob);
      }
      ACLEAR(out_recs);
      return;
   }
   else if (vlog_subkind(port) != V_PORT_OUTPUT)
      return;

   // Check for SDF INTERCONNECT records targeting this output port from
   // inside the instance (attached as a net delay stage when no specify
   // paths drive the port).
   A(vlog_sdfval_rec_t) out_net_recs = AINIT;
   bool out_net_nz = false;
   if (sdf_inst != NULL) {
      int64_t eff[SDF_NVALS] = { 0 };
      ident_t here = elab_ctx_sdf_dotted(ctx);
      for (unsigned r = 0; r < sdf_inst->nrecs; r++) {
         const sdf_rec_t *rec = &(sdf_inst->recs[r]);
         if (rec->kind != SDF_R_NET || rec->target != port_idx
             || rec->src_inst == NULL)
            continue;

         if (!sdf_path_is_prefix(here, rec->src_inst))
            continue;

         sdf_annot_applied(ctx->sdf, sdf_inst, r);
         if (rec->present == 0)
            continue;

         vlog_sdfval_rec_t vr = {
            .kind    = VLOG_SDFVAL_NET,
            .flags   = (uint8_t)(rec->flags & SDF_RF_INCREMENT
                                 ? VLOG_SDFVAL_F_INCREMENT : 0),
            .present = rec->present,
            .target  = -1,
            .dst_bit = rec->dst_bit,
            .src_bit = -1,
         };
         for (unsigned t = 0; t < rec->nvals && t < VLOG_SDFVAL_MAX_VALS; t++) {
            if (!(rec->present & (1u << t)))
               continue;
            const int64_t v = sdf_inst->vals[rec->vals + t];
            vr.vals[t] = v;
            if (rec->dst_bit < 0) {
               if (rec->flags & SDF_RF_INCREMENT) {
                  eff[t] += v;
                  if (eff[t] < 0) eff[t] = 0;
               }
               else
                  eff[t] = v < 0 ? 0 : v;
            }
            else if (v > 0)
               out_net_nz = true;
         }
         APUSH(out_net_recs, vr);
      }

      if (!out_net_nz) {
         for (unsigned t = 0; t < SDF_NVALS; t++) {
            if (eff[t] > 0) {
               out_net_nz = true;
               break;
            }
         }
      }
   }

   // Check whether any path to this port has a non-zero effective delay
   // (accounting for per-instance SDF IOPATH/DEVICE overrides).
   bool nonzero = false;
   int total_vpaths = 0;
   {
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (vlog_kind(s) != V_SPECIFY)
            continue;

         const int nspec = vlog_stmts(s);
         for (int j = 0; j < nspec; j++) {
            vlog_node_t p = vlog_stmt(s, j);
            if (vlog_kind(p) != V_PATH || (vlog_subkind(p) & V_PATH_PULSE))
               continue;

            const int vp_idx = total_vpaths++;
            if (nonzero && sdf_inst == NULL)
               continue;

            bool targets_port = false;
            const int nout = vlog_decls(p);
            for (int k = 0; k < nout; k++) {
               if (vlog_ident(elab_path_root(vlog_decl(p, k)))
                   == vlog_ident(port)) {
                  targets_port = true;
                  break;
               }
            }
            if (!targets_port)
               continue;

            bool may_nz = !vlog_path_inert(p);
            if (sdf_inst != NULL) {
               for (unsigned r = 0; r < sdf_inst->nrecs; r++) {
                  const sdf_rec_t *rec = &(sdf_inst->recs[r]);
                  const bool match_io =
                     rec->kind == SDF_R_IOPATH && rec->target == vp_idx;
                  const bool match_dev =
                     rec->kind == SDF_R_DEVICE
                     && (rec->target == -1 || rec->target == port_idx);
                  if (!match_io && !match_dev)
                     continue;

                  if (elab_sdf_rec_has_nonzero(sdf_inst, rec))
                     may_nz = true;
                  else if (!(rec->flags & SDF_RF_INCREMENT)
                           && rec->present == 0xfffu
                           && (match_dev
                               || (rec->dst_bit < 0 && rec->src_bit < 0)))
                     may_nz = false;
               }
            }

            if (may_nz)
               nonzero = true;
         }
      }
   }

   const bool has_late =
      sdf_annot_has_late_for(ctx->sdf, elab_ctx_sdf_dotted(ctx), body);
   if (!nonzero && !has_late) {
      if (out_net_recs.count > 0 && out_net_nz) {
         vlog_node_t blob =
            vlog_sdfval_encode_node(out_net_recs.items, out_net_recs.count);
         vlog_set_loc(blob, vlog_loc(map));
         vlog_add_param(map, blob);
      }
      ACLEAR(out_net_recs);
      return;
   }
   ACLEAR(out_net_recs);

   int *vpath_to_local LOCAL = ((sdf_inst != NULL || has_late) && total_vpaths > 0)
      ? xmalloc_array(total_vpaths, sizeof(int)) : NULL;
   if (vpath_to_local != NULL) {
      for (int i = 0; i < total_vpaths; i++)
         vpath_to_local[i] = -1;
   }

   int npaths = 0;
   for (int pass = 0; pass < 2; pass++) {
      int vp_idx = 0;
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (vlog_kind(s) != V_SPECIFY)
            continue;

         const int nspec = vlog_stmts(s);
         for (int j = 0; j < nspec; j++) {
            vlog_node_t p = vlog_stmt(s, j);
            if (vlog_kind(p) != V_PATH)
               continue;

            const bool pulse = !!(vlog_subkind(p) & V_PATH_PULSE);
            const int cur_vp = !pulse ? vp_idx++ : -1;
            if (pass == 0 && pulse)
               continue;
            else if (pass == 1 && (!pulse || npaths == 0))
               continue;

            const int nout = vlog_decls(p);
            if (pulse && nout == 0) {
               vlog_add_param(map, p);   // Applies to all paths
               continue;
            }

            for (int k = 0; k < nout; k++) {
               vlog_node_t root = elab_path_root(vlog_decl(p, k));
               if (vlog_ident(root) != vlog_ident(port))
                  continue;
               else if (!pulse && !elab_path_valid(body, p))
                  break;

               vlog_add_param(map, p);
               if (!pulse) {
                  if (vpath_to_local != NULL && cur_vp >= 0)
                     vpath_to_local[cur_vp] = npaths;
                  npaths++;
               }
               break;
            }
         }
      }
   }

   if (npaths > 0) {
      vlog_set_subkind(map, opt_get_int(OPT_DELAY_SELECT));

      elab_path_ctx_t pctx = { .body = body, .map = map, .ok = true };
      const int nparams = vlog_params(map);
      for (int i = 0; i < nparams; i++) {
         vlog_node_t p = vlog_param(map, i);
         if (vlog_kind(p) != V_PATH || (vlog_subkind(p) & V_PATH_PULSE))
            continue;

         const int nin = vlog_params(p);
         for (int k = 0; k < nin; k++)
            elab_add_path_input(map, body,
                                vlog_ident(elab_path_root(vlog_param(p, k))));

         if (vlog_has_value(p))
            vlog_visit_only(vlog_value(p), elab_path_input_cb, &pctx, V_REF);
      }

      // Attach matching per-instance SDF overrides via the unified codec
      const uint32_t late_uid = has_late
         ? sdf_annot_collect_late(ctx->sdf, elab_ctx_sdf_dotted(ctx), body,
                                  port_idx, vpath_to_local, total_vpaths)
         : 0;
      if ((sdf_inst != NULL || late_uid != 0) && vpath_to_local != NULL) {
         A(vlog_sdfval_rec_t) out_recs = AINIT;
         for (unsigned r = 0; sdf_inst != NULL && r < sdf_inst->nrecs; r++) {
            const sdf_rec_t *rec = &(sdf_inst->recs[r]);
            vlog_sdfval_kind_t vkind;
            int32_t local_tgt = -1;
            if (rec->kind == SDF_R_IOPATH) {
               if (rec->target < 0 || rec->target >= total_vpaths
                   || vpath_to_local[rec->target] < 0)
                  continue;
               vkind = VLOG_SDFVAL_IOPATH;
               local_tgt = vpath_to_local[rec->target];
            }
            else if (rec->kind == SDF_R_PULSE) {
               if (rec->target < 0 || rec->target >= total_vpaths
                   || vpath_to_local[rec->target] < 0)
                  continue;
               vkind = VLOG_SDFVAL_PULSE;
               local_tgt = vpath_to_local[rec->target];
            }
            else if (rec->kind == SDF_R_DEVICE) {
               if (rec->target != -1 && rec->target != port_idx)
                  continue;
               vkind = VLOG_SDFVAL_DEVICE;
            }
            else
               continue;

            if (rec->present == 0)
               continue;

            vlog_sdfval_rec_t vr = {
               .kind    = (uint8_t)vkind,
               .flags   = (uint8_t)((rec->flags & SDF_RF_INCREMENT
                                     ? VLOG_SDFVAL_F_INCREMENT : 0)
                                    | (rec->flags & SDF_RF_PERCENT
                                       ? VLOG_SDFVAL_F_PERCENT : 0)),
               .present = rec->present,
               .target  = local_tgt,
               .dst_bit = rec->dst_bit,
               .src_bit = rec->src_bit,
            };
            for (unsigned t = 0; t < rec->nvals && t < VLOG_SDFVAL_MAX_VALS; t++) {
               if (rec->present & (1u << t))
                  vr.vals[t] = sdf_inst->vals[rec->vals + t];
            }
            APUSH(out_recs, vr);
         }

         if (late_uid != 0) {
            vlog_sdfval_rec_t ur = {
               .kind    = VLOG_SDFVAL_PATCH_UID,
               .target  = (int32_t)late_uid,
               .dst_bit = -1,
               .src_bit = -1,
            };
            APUSH(out_recs, ur);
         }

         if (out_recs.count > 0) {
            vlog_node_t blob =
               vlog_sdfval_encode_node(out_recs.items, out_recs.count);
            vlog_set_loc(blob, vlog_loc(map));
            vlog_add_param(map, blob);
         }
         ACLEAR(out_recs);
      }
   }
}

static hset_t *elab_vhdl_path_mods = NULL;

static void elab_warn_vhdl_paths(vlog_node_t mod, vlog_node_t body)
{
   // The module paths of a module instantiated from VHDL are not applied:
   // this is reported once for each module

   if (opt_get_int(OPT_NO_SPECIFY))
      return;

   if (elab_vhdl_path_mods == NULL)
      elab_vhdl_path_mods = hset_new(16);
   else if (hset_contains(elab_vhdl_path_mods, mod))
      return;

   hset_insert(elab_vhdl_path_mods, mod);

   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;

      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) == V_PATH && !(vlog_subkind(p) & V_PATH_PULSE)) {
            warn_at(vlog_loc(p), "module path delays are not applied to a "
                    "module instantiated from VHDL: the paths of %pQ are "
                    "ignored", vlog_ident2(mod));
            return;
         }
      }
   }
}

static bool elab_loc_after(const loc_t *a, const loc_t *b)
{
   return a->file_ref == b->file_ref
      && (a->first_line > b->first_line
          || (a->first_line == b->first_line
              && a->first_column > b->first_column));
}

static void elab_find_ref_decl_cb(vlog_node_t v, void *ctx)
{
   vlog_node_t *target = ctx;
   if (*target != NULL && vlog_has_ref(v) && vlog_ref(v) == *target)
      *target = NULL;
}

static vlog_node_t elab_wildcard_imported(vlog_node_t parent, ident_t port_name,
                                          bool allow_param, bool check_order,
                                          const loc_t *wloc)
{
   const int ndecls = vlog_decls(parent);
   for (int j = 0; j < ndecls; j++) {
      vlog_node_t imp = vlog_decl(parent, j);
      if (vlog_kind(imp) != V_IMPORT_DECL || (vlog_flags(imp) & VLOG_F_EXPORT)
          || !vlog_has_ref(imp))
         continue;
      if (check_order && elab_loc_after(vlog_loc(imp), wloc))
         continue;
      if (vlog_has_ident(imp) && vlog_ident(imp) != port_name)
         continue;

      vlog_node_t pkg = vlog_ref(imp);
      if (vlog_kind(pkg) != V_PACKAGE)
         continue;

      vlog_node_t d = vlog_scope_member(pkg, port_name);
      if (d == NULL)
         continue;
      const vlog_kind_t dk = vlog_kind(d);
      if (dk != V_NET_DECL && dk != V_VAR_DECL
          && !(allow_param && (dk == V_PARAM_DECL || dk == V_LOCALPARAM)))
         continue;

      if (vlog_has_ident(imp))
         return d;

      // Wildcard-imported item is only visible to .* if already imported by
      // another reference in the scope (IEEE 1800-2017 23.3.2.4, 26.3)
      vlog_node_t probe = d;
      vlog_visit_only(parent, elab_find_ref_decl_cb, &probe, V_REF);
      if (probe == NULL)
         return d;
   }
   return NULL;
}

static vlog_node_t elab_wildcard_decl_in(vlog_node_t scope, ident_t port_name,
                                         bool allow_param, bool check_order,
                                         const loc_t *wloc)
{
   const int ndecls = vlog_decls(scope);
   for (int j = 0; j < ndecls; j++) {
      vlog_node_t d = vlog_decl(scope, j);
      switch (vlog_kind(d)) {
      case V_GENVAR_DECL:
         if (!(vlog_flags(scope) & VLOG_F_GEN_BODY))
            break;
         // Fall-through
      case V_PARAM_DECL:
      case V_LOCALPARAM:
         if (!allow_param)
            break;
         // Fall-through
      case V_NET_DECL:
      case V_VAR_DECL:
      case V_PORT_DECL:
         if (vlog_ident(d) == port_name) {
            if (check_order && elab_loc_after(vlog_loc(d), wloc))
               break;
            return d;
         }
         break;
      default:
         break;
      }
   }
   return NULL;
}

static vlog_node_t elab_wildcard_lookup_scopes(vlog_node_t parent,
                                               const elab_ctx_t *ctx,
                                               ident_t port_name,
                                               bool allow_param,
                                               bool check_order,
                                               bool check_imports,
                                               bool is_bind,
                                               const loc_t *wloc)
{
   if (!is_bind) {
      for (const elab_ctx_t *sc = ctx->parent;
           sc != NULL && sc->out != NULL; sc = sc->parent) {
         if (tree_decls(sc->out) == 0)
            continue;
         tree_t h = tree_decl(sc->out, 0);
         if (tree_kind(h) != T_HIER || !tree_has_ref(h)
             || tree_kind(tree_ref(h)) != T_VERILOG)
            break;
         vlog_node_t gbody = tree_vlog(tree_ref(h));
         if (!(vlog_flags(gbody) & VLOG_F_GEN_BODY))
            break;

         vlog_node_t d = elab_wildcard_decl_in(gbody, port_name, allow_param,
                                               check_order, wloc);
         if (d == NULL && check_imports)
            d = elab_wildcard_imported(gbody, port_name, allow_param,
                                       check_order, wloc);
         if (d != NULL)
            return d;
      }
   }

   vlog_node_t d = elab_wildcard_decl_in(parent, port_name, allow_param,
                                         check_order, wloc);
   if (d == NULL && check_imports)
      d = elab_wildcard_imported(parent, port_name, allow_param,
                                 check_order, wloc);
   return d;
}

static void elab_verilog_ports(vlog_node_t inst, elab_instance_t *ei,
                               bool nocase, const elab_ctx_t *ctx)
{
   // Port names are case-insensitive if the module is the shim for a
   // VHDL entity
   assert(vlog_kind(inst) == V_MOD_INST);

   // Annotation records from SDF files for this instance
   const sdf_inst_t *sdf_inst =
      elab_sdf_query(ctx->sdf, elab_ctx_sdf_dotted(ctx), ei->body, ei->body);

   const int nports = vlog_ports(ei->body);

   // Ports with an interface type are numbered among the others
   int niface = 0;
   const int nbody = vlog_decls(ei->body);
   for (int i = 0; i < nbody; i++)
      niface += vlog_kind(vlog_decl(ei->body, i)) == V_IFACE_PORT;

   // A wildcard connects each port not otherwise connected to the
   // declaration with the same name in the parent
   vlog_node_t wildcard = NULL;
   int nparams = vlog_params(inst);
   bool positional = false;
   for (int i = 0; i < vlog_params(inst); i++) {
      vlog_node_t conn = vlog_param(inst, i);
      if (vlog_flags(conn) & VLOG_F_WILDCARD) {
         wildcard = conn;
         nparams--;
      }
      else if (!vlog_has_ident(conn))
         positional = true;
   }

   // Named connections to ports that do not exist are reported by name
   // below
   if (positional && nparams > nports + niface) {
      error_at(vlog_loc(inst), "expected at most %d port connections for "
               "module %pQ but found %d", nports + niface,
               vlog_ident2(ei->body), nparams);
      return;
   }

   LOCAL_BIT_MASK used;
   mask_init(&used, vlog_params(inst));

   for (int i = 0; niface > 0 && i < nbody; i++) {
      vlog_node_t port = vlog_decl(ei->body, i);
      if (vlog_kind(port) != V_IFACE_PORT)
         continue;

      elab_verilog_iface_port(inst, ei->body, port, wildcard, &used, nocase,
                              ctx);
   }

   // Index in the list of ports including those of interface type
   int position = -1;

   for (int i = 0; i < nports; i++) {
      vlog_node_t port = vlog_ref(vlog_port(ei->body, i)), conn = NULL;
      ident_t port_name = vlog_ident(port);

      for (position++; niface > 0; position++) {
         bool is_iface = false;
         for (int j = 0; j < nbody && !is_iface; j++) {
            vlog_node_t d = vlog_decl(ei->body, j);
            is_iface = vlog_kind(d) == V_IFACE_PORT
               && vlog_subkind(d) == position;
         }

         if (!is_iface)
            break;
      }

      if (position < vlog_params(inst)) {
         conn = vlog_param(inst, position);
         assert(vlog_kind(conn) == V_PORT_CONN);

         if (vlog_flags(conn) & VLOG_F_WILDCARD)
            conn = NULL;
         else if (vlog_has_ident(conn)
                  && !elab_port_name_eq(vlog_ident(conn), port_name, nocase))
            conn = NULL;
         else
            mask_set(&used, position);
      }

      if (conn == NULL) {
         for (int j = 0; j < vlog_params(inst); j++) {
            vlog_node_t cj = vlog_param(inst, j);
            if (vlog_has_ident(cj)
                && elab_port_name_eq(vlog_ident(cj), port_name, nocase)) {
               conn = cj;
               mask_set(&used, j);
               break;
            }
         }
      }

      vlog_node_t value = NULL;
      const loc_t *where = vlog_loc(inst);
      if (conn != NULL) {
         if (!vlog_has_value(conn)) {
            if (vlog_has_value(port)
                && ((vlog_flags(ei->body) & VLOG_F_CHECKER)
                    || (!vlog_has_ident(conn)
                        && vlog_subkind(port) == V_PORT_INPUT)))
               conn = NULL;
            else {
               if (vlog_subkind(port) == V_PORT_INPUT)
                  lint_warn(vlog_loc(conn), LINT_UNCONN, "input port '%s' of "
                            "'%s' is left unconnected", istr(port_name),
                            istr(vlog_ident2(ei->body)));
               continue;
            }
         }
      }

      if (conn != NULL) {
         value = vlog_value(conn);
         where = vlog_loc(conn);

         // The edge of an event connection was bound in the instance
         vlog_node_t event = elab_conn_event(conn);
         if (event != value && !elab_is_event_formal(port))
            value = vlog_value(event);

         if (vlog_ival(inst) != 0)
            value = elab_array_port_value(inst, port, value);

         // An assignment pattern has the type of the formal as it is in
         // this instance, after the parameters have been overridden
         if (vlog_kind(value) == V_PATTERN_EXPR && vlog_has_type(port)
             && vlog_get_type(vlog_type(port)) != NULL) {
            vlog_node_t pat = vlog_new(V_PATTERN_EXPR);
            vlog_set_type(pat, vlog_get_type(vlog_type(port)));
            vlog_set_loc(pat, vlog_loc(value));
            const int nitems = vlog_params(value);
            for (int j = 0; j < nitems; j++)
               vlog_add_param(pat, vlog_param(value, j));
            value = pat;
         }
      }
      else if (wildcard != NULL && vlog_has_ref(wildcard)) {
         vlog_node_t parent = vlog_ref(wildcard);
         const loc_t *wloc = vlog_loc(wildcard);
         const bool allow_param = vlog_subkind(port) == V_PORT_INPUT;
         const bool is_bind = !!(vlog_flags(wildcard) & VLOG_F_BIND_WILDCARD);
         const bool check_order = !is_bind;

         vlog_node_t d = elab_wildcard_lookup_scopes(parent, ctx, port_name,
                                                     allow_param, check_order,
                                                     true, is_bind, wloc);
         if (d != NULL && is_bind) {
            const loc_t *ploc = vlog_unit_protect_loc(parent);
            if (ploc != NULL
                && (!loc_is_protected(wloc)
                    || wloc->file_ref != ploc->file_ref)) {
               bool is_port = (vlog_kind(d) == V_PORT_DECL);
               if (!is_port) {
                  const int np = vlog_ports(parent);
                  for (int j = 0; j < np && !is_port; j++) {
                     vlog_node_t p = vlog_port(parent, j);
                     if (vlog_kind(p) == V_REF && vlog_has_ref(p))
                        p = vlog_ref(p);
                     if (vlog_has_ident(p) && vlog_ident(p) == port_name)
                        is_port = true;
                  }
               }
               if (!is_port) {
                  const protect_rights_t *r =
                     protect_get_rights(loc_rights_id(ploc));
                  if (!protect_rights_allows(r, PROT_VIS_VPI, istr(port_name))) {
                     error_at(wloc,
                              "cannot bind to protected object %pQ inside %pQ",
                              port_name, vlog_ident(parent));
                     d = NULL;
                  }
               }
            }
         }
         if (d != NULL) {
            value = vlog_new(V_REF);
            vlog_set_ident(value, port_name);
            vlog_set_ref(value, d);
            vlog_set_loc(value, wloc);
         }

         if (value == NULL) {
            // Also search visible compilation-unit ($unit) namespaces
            const int nstmts = vlog_stmts(parent);
            for (int j = 0; j < nstmts && value == NULL; j++) {
               vlog_node_t s = vlog_stmt(parent, j);
               if (vlog_kind(s) != V_INITIAL || vlog_stmts(s) != 1)
                  continue;
               vlog_node_t call = vlog_stmt(s, 0);
               if (vlog_kind(call) != V_SYS_TCALL
                   || !ident_starts_with(vlog_ident(call), ident_new("$__init:")))
                  continue;

               ident_t ns_name = ident_new(istr(vlog_ident(call)) + 8);
               ident_t lib_id = ident_until(ns_name, '.');
               lib_t lib = lib_id != NULL ? lib_find(lib_id) : NULL;
               if (lib == NULL)
                  continue;

               object_t *obj = lib_get_generic(lib, ns_name, NULL);
               vlog_node_t ns = obj != NULL ? vlog_from_object(obj) : NULL;
               if (ns == NULL || vlog_kind(ns) != V_NAMESPACE)
                  continue;

               const int nns = vlog_decls(ns);
               for (int k = 0; k < nns; k++) {
                  vlog_node_t d = vlog_decl(ns, k);
                  if ((vlog_kind(d) == V_NET_DECL || vlog_kind(d) == V_VAR_DECL
                       || (allow_param && (vlog_kind(d) == V_PARAM_DECL
                                           || vlog_kind(d) == V_LOCALPARAM)))
                      && vlog_ident(d) == port_name) {
                     const loc_t *dloc = vlog_loc(d);
                     if (dloc->file_ref == wloc->file_ref
                         && (dloc->first_line > wloc->first_line
                             || (dloc->first_line == wloc->first_line
                                 && dloc->first_column > wloc->first_column)))
                        continue;

                     value = vlog_new(V_REF);
                     vlog_set_ident(value, port_name);
                     vlog_set_ref(value, d);
                     vlog_set_loc(value, wloc);
                     break;
                  }
               }
            }
         }

         where = wloc;
      }


      // A checker argument can have a default value
      if (value == NULL && vlog_has_value(port)
          && vlog_subkind(port) == V_PORT_INPUT) {
         value = vlog_value(port);

         if (ctx->parent != NULL && ctx->parent->parent == NULL) {
            // A top-level instance has no parent scope to evaluate the
            // default value in: drive the port from inside (23.2.2.4)
            vlog_node_t target = vlog_new(V_REF);
            vlog_set_ident(target, port_name);
            vlog_set_ref(target, port);
            vlog_set_loc(target, vlog_loc(port));

            vlog_node_t a = vlog_new(V_ASSIGN);
            vlog_set_ident(a, ident_sprintf("$default:%s", istr(port_name)));
            vlog_set_target(a, target);
            vlog_set_value(a, value);
            vlog_set_loc(a, vlog_loc(value));

            vlog_add_stmt(ei->body, a);
            continue;
         }
      }

      if (value == NULL && wildcard != NULL && conn == NULL
          && vlog_has_ref(wildcard)
          && !(vlog_flags(wildcard) & VLOG_F_BIND_WILDCARD)) {
         // When a port has no default value, also accept a local declaration
         // appearing later in the instantiating scope (preserving default-value
         // and package-import ordering checked above)
         const bool allow_param = vlog_subkind(port) == V_PORT_INPUT;
         const loc_t *wloc = vlog_loc(wildcard);
         vlog_node_t d = elab_wildcard_lookup_scopes(vlog_ref(wildcard), ctx,
                                                     port_name, allow_param,
                                                     false, false, false, wloc);
         if (d != NULL) {
            value = vlog_new(V_REF);
            vlog_set_ident(value, port_name);
            vlog_set_ref(value, d);
            vlog_set_loc(value, wloc);
            where = wloc;
         }
      }

      if (value == NULL) {
         if (wildcard != NULL && conn == NULL
             && !(vlog_flags(wildcard) & VLOG_F_BIND_WILDCARD)) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(wildcard));
            diag_printf(d, "could not find connection for wildcard port %pQ",
                        port_name);
            diag_hint(d, vlog_loc(port), "%pQ declared here", port_name);
            diag_emit(d);
            continue;
         }

         if (vlog_subkind(port) == V_PORT_REF
             && ctx->parent != NULL && ctx->parent->parent != NULL) {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(inst));
            diag_printf(d, "ref port %pQ cannot be left unconnected",
                        port_name);
            diag_hint(d, vlog_loc(port), "%pQ declared here", port_name);
            diag_emit(d);
            continue;
         }

         if ((vlog_subkind(port) == V_PORT_INPUT
              || vlog_subkind(port) == V_PORT_INOUT)
             && (vlog_flags(port) & (VLOG_F_PULL0 | VLOG_F_PULL1))) {
            vlog_node_t pull = vlog_new(V_GATE_INST);
            vlog_set_loc(pull, vlog_loc(port));
            vlog_set_ident(pull, ident_prefix(port_name,
                                              ident_new("unconn_pull"), '#'));
            vlog_set_subkind(pull, (vlog_flags(port) & VLOG_F_PULL0)
                             ? V_GATE_PULLDOWN : V_GATE_PULLUP);

            vlog_node_t s = vlog_new(V_STRENGTH);
            vlog_set_subkind(s, ST_PULLUP);
            vlog_add_param(pull, s);

            vlog_node_t target = vlog_new(V_REF);
            vlog_set_loc(target, vlog_loc(port));
            vlog_set_ident(target, port_name);
            vlog_set_ref(target, port);
            vlog_set_target(pull, target);

            vlog_add_stmt(ei->body, pull);
            continue;
         }

         if (opt_get_int(OPT_VERBOSE) || ctx->stats == NULL
             || ctx->stats->missing_port_warns < 16) {
            if (ctx->stats != NULL)
               ctx->stats->missing_port_warns++;
            diag_t *d = diag_new(DIAG_WARN, vlog_loc(inst));
            diag_printf(d, "missing port connection for %pQ", port_name);
            diag_hint(d, vlog_loc(port), "%pQ declared here", port_name);
            diag_hint(d, vlog_loc(inst), "instance %pQ", vlog_ident(inst));
            diag_emit(d);
         }
         else {
            ctx->stats->missing_port_suppressed++;
         }
         continue;
      }

      if (elab_is_event_formal(port) && vlog_kind(value) != V_EVENT
          && !(vlog_flags(ei->body) & VLOG_F_CHECKER)) {
         // An event port of a module names the event of its actual (15.5)
         // which must have type event: only a checker takes an expression
         vlog_node_t vt = vlog_get_type(value);
         if (vt != NULL && (vlog_kind(vt) != V_DATA_TYPE
                            || vlog_subkind(vt) != DT_EVENT)) {
            diag_t *d = diag_new(DIAG_ERROR, where);
            diag_printf(d, "event port %pQ must be connected to an event",
                        port_name);
            diag_hint(d, vlog_loc(port), "%pQ declared here", port_name);
            diag_emit(d);
            continue;
         }
      }

      // IEEE 1800-2017 23.3.3.6: interconnect ports can only connect to nets
      if (vlog_has_type(port)) {
         vlog_node_t pt = vlog_type(port);
         if (vlog_kind(pt) == V_DATA_TYPE && vlog_subkind(pt) == DT_IMPLICIT
             && (vlog_flags(pt) & VLOG_F_USERNET)
             && !vlog_is_net(value)) {
            vlog_node_t root = value;
            while (vlog_kind(root) == V_BIT_SELECT
                   || vlog_kind(root) == V_PART_SELECT)
               root = vlog_value(root);
            const bool is_unet = vlog_kind(root) == V_REF && vlog_has_ref(root)
               && vlog_kind(vlog_ref(root)) == V_VAR_DECL
               && (vlog_flags(vlog_ref(root))
                   & (VLOG_F_USERNET | VLOG_F_STRUCT_NET));
            if (!is_unet) {
               error_at(where, "cannot connect non-net expression to "
                        "interconnect port %pQ", port_name);
               continue;
            }
         }
      }

      // System Verilog allows an output port to drive any variable
      const bool sv_conn = (conn ?: wildcard) != NULL
         && (vlog_flags(conn ?: wildcard) & VLOG_F_SYSTEMVERILOG)
         && elab_port_value_is_variable(value);

      if (vlog_subkind(port) != V_PORT_INPUT && !vlog_is_net(value)
          && !sv_conn && !elab_port_drives_variable(value)) {
         diag_t *d = diag_new(DIAG_ERROR, where);
         if (vlog_kind(value) == V_REF)
            diag_printf(d, "%pQ", vlog_ident(value));
         else
            diag_printf(d, "expression");
         diag_printf(d, " cannot be driven by continuous assignment from "
                     "port %pQ", vlog_ident(port));
         diag_emit(d);
         continue;
      }

      if (vlog_subkind(port) != V_PORT_INPUT) {
         vlog_node_t base = value;
         while (vlog_kind(base) == V_BIT_SELECT
                || vlog_kind(base) == V_PART_SELECT
                || vlog_kind(base) == V_MEMBER_REF) {
            if (vlog_kind(base) == V_MEMBER_REF) {
               vlog_node_t pt = vlog_get_type(vlog_value(base));
               if (pt != NULL
                   && (vlog_kind(pt) == V_CLASS_DECL
                       || (vlog_kind(pt) == V_DATA_TYPE
                           && vlog_subkind(pt) == DT_VIRTUAL)))
                  break;
            }
            base = vlog_value(base);
         }

         if (vlog_kind(base) == V_REF && vlog_has_ref(base)) {
            vlog_node_t decl = vlog_ref(base);
            if ((vlog_kind(decl) == V_VAR_DECL
                 || vlog_kind(decl) == V_LOCAL_DECL)
                && (vlog_flags(decl) & VLOG_F_CONST)) {
               error_at(where, "cannot connect const variable '%s' to %s "
                        "port %pQ", istr(vlog_ident(decl)),
                        vlog_subkind(port) == V_PORT_OUTPUT ? "output" : "inout",
                        vlog_ident(port));
               continue;
            }
         }
      }

      elab_check_nettype_conn(port, value, where);

      if (opt_get_int(OPT_LINT))
         vlog_lint_port(port, value, where);

      if (vlog_subkind(port) == V_PORT_INPUT && vlog_kind(value) == V_REF
          && vlog_has_ref(value)) {
         // An unpacked array parameter has no signal: connect the pattern
         // that is its value
         vlog_node_t decl = vlog_ref(value);
         if ((vlog_kind(decl) == V_PARAM_DECL
              || vlog_kind(decl) == V_LOCALPARAM)
             && vlog_ranges(decl) > 0 && vlog_has_value(decl)
             && vlog_kind(vlog_value(decl)) == V_PATTERN_EXPR)
            value = vlog_value(decl);
      }

      vlog_node_t map = vlog_new(V_PORT_MAP);
      vlog_set_ident(map, port_name);
      vlog_set_ref(map, port);
      vlog_set_value(map, value);
      vlog_set_loc(map, where);

      if (nocase)
         vlog_set_subkind(map, VLOG_PM_FROM_VHDL);
      else
         elab_port_paths(map, port, i, ei->body, sdf_inst, ctx);

      tree_t wrap = tree_new(T_VERILOG);
      tree_set_ident(wrap, vlog_ident(port));
      tree_set_vlog(wrap, map);
      tree_set_loc(wrap, vlog_loc(port));

      tree_add_decl(ctx->out, wrap);
   }

   for (int i = 0; i < vlog_params(inst); i++) {
      if (!mask_test(&used, i)) {
         vlog_node_t conn = vlog_param(inst, i);
         if (vlog_flags(conn) & VLOG_F_WILDCARD)
            continue;

         assert(vlog_has_ident(conn));

         error_at(vlog_loc(conn), "port %pQ not found in %pQ",
                  vlog_ident(conn), vlog_ident2(ei->body));
      }
   }

   if (sdf_inst != NULL && !nocase) {
      if (!opt_get_int(OPT_NO_SPECIFY) && !opt_get_int(OPT_NO_TIMING_CHECKS)) {
         A(vlog_sdfval_rec_t) tchk_recs = AINIT;
         for (unsigned r = 0; r < sdf_inst->nrecs; r++) {
            const sdf_rec_t *rec = &(sdf_inst->recs[r]);
            if (rec->kind != SDF_R_TCHECK)
               continue;

            sdf_annot_applied(ctx->sdf, sdf_inst, r);
            if (rec->present == 0)
               continue;

            vlog_sdfval_rec_t vr = {
               .kind    = VLOG_SDFVAL_TCHECK,
               .flags   = (uint8_t)(rec->flags & SDF_RF_INCREMENT
                                    ? VLOG_SDFVAL_F_INCREMENT : 0),
               .present = rec->present,
               .target  = rec->target,
               .dst_bit = -1,
               .src_bit = -1,
            };
            for (unsigned t = 0; t < rec->nvals && t < VLOG_SDFVAL_MAX_VALS; t++) {
               if (rec->present & (1u << t))
                  vr.vals[t] = sdf_inst->vals[rec->vals + t];
            }
            APUSH(tchk_recs, vr);
         }

         if (tchk_recs.count > 0) {
            vlog_node_t blob =
               vlog_sdfval_encode_node(tchk_recs.items, tchk_recs.count);
            vlog_set_loc(blob, vlog_loc(inst));

            tree_t wrap = tree_new(T_VERILOG);
            tree_set_loc(wrap, vlog_loc(inst));
            tree_set_vlog(wrap, blob);

            tree_t p = tree_new(T_PARAM);
            tree_set_subkind(p, P_POS);
            tree_set_loc(p, vlog_loc(inst));
            tree_set_value(p, wrap);
            tree_add_param(ctx->out, p);
         }
         ACLEAR(tchk_recs);
      }

      sdf_annot_consumed(ctx->sdf, sdf_inst);
   }
}

static void elab_vhdl_in_verilog(tree_t entity, vlog_node_t inst,
                                 vlog_node_t list, const elab_instance_t *ei,
                                 elab_ctx_t *ctx);

static void elab_early_iface_conns(const elab_ctx_t *ctx, int first);

static void elab_rewrite_hier_ref_pre_cb(vlog_node_t v, void *arg);
static vlog_node_t elab_rewrite_hier_ref_cb(vlog_node_t v, void *arg);

static void elab_find_href_cb(vlog_node_t v, void *arg)
{
   *(bool *)arg = true;
}

static bool elab_copy_param_pred(vlog_node_t v, void *ctx)
{
   switch (vlog_kind(v)) {
   case V_INST_LIST:
   case V_PARAM_ASSIGN:
   case V_HIER_REF:
   case V_MOD_REF:
   case V_BINARY:
   case V_UNARY:
   case V_COND_EXPR:
   case V_CONCAT:
   case V_BIT_SELECT:
   case V_PART_SELECT:
   case V_SYS_FCALL:
   case V_MIN_TYP_MAX:
   case V_CAST:
      return true;
   default:
      return false;
   }
}

static vlog_node_t elab_resolve_param_hrefs(vlog_node_t list,
                                            const elab_ctx_t *ctx)
{
   // A parameter override may be the value of a parameter of an instance
   // which has already been elaborated

   bool found = false;
   const int nparams = vlog_params(list);
   for (int i = 0; i < nparams && !found; i++) {
      vlog_node_t p = vlog_param(list, i);
      if (vlog_has_value(p))
         vlog_visit_only(vlog_value(p), elab_find_href_cb, &found, V_HIER_REF);
   }

   if (!found)
      return list;

   // The connections of the instances are bound later with the rest of
   // the module so only the parameters are copied and rewritten
   vlog_node_t copy = vlog_new(V_INST_LIST);
   vlog_set_ident(copy, vlog_ident(list));
   vlog_set_loc(copy, vlog_loc(list));

   elab_href_ctx_t hctx = {
      .where        = ctx->out,
      .parents      = ctx->block_parents,
      .iface_first  = ctx->iface_first,
      .iface_values = ctx->iface_values,
   };

   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(list, i);
      if (vlog_has_value(p)) {
         p = vlog_copy(p, elab_copy_param_pred, NULL);
         hctx.root = p;
         vlog_rewrite(p, elab_rewrite_hier_ref_pre_cb,
                      elab_rewrite_hier_ref_cb, &hctx);
      }

      vlog_add_param(copy, p);
   }

   const int nstmts = vlog_stmts(list);
   for (int i = 0; i < nstmts; i++)
      vlog_add_stmt(copy, vlog_stmt(list, i));

   return copy;
}

static vlog_node_t elab_apply_defparams(vlog_node_t list, vlog_node_t mod,
                                        ident_t label, const elab_ctx_t *ctx,
                                        elab_defparam_t *down,
                                        unsigned *ndown)
{
   // A defparam in an enclosing scope overrides the value given in the
   // instantiation of the module it names

   const loc_t *tloc = vlog_unit_protect_loc(mod);
   vlog_node_t copy = NULL;
   const elab_defparam_t **set LOCAL =
      xcalloc_array(ctx->ndefparams, sizeof(elab_defparam_t *));
   unsigned nset = 0;
   for (unsigned i = 0; i < ctx->ndefparams; i++) {
      const elab_defparam_t *dp = &(ctx->defparams[i]);
      if (dp->npath == 0 || dp->path[0] != label)
         continue;

      const loc_t *dploc = dp->where != NULL ? vlog_loc(dp->where) : NULL;
      const bool cross_prot = tloc != NULL
         && (dploc == NULL || !loc_is_protected(dploc)
             || dploc->file_ref != tloc->file_ref);
      const protect_rights_t *pr = cross_prot
         ? protect_get_rights(loc_rights_id(tloc)) : NULL;

      if (dp->npath > 1) {
         if (cross_prot && !(pr->flags & PROT_R_CHILD_VISIBLE)) {
            if (dp->where != NULL)
               error_at(dploc, "cannot descend into protected scope %pI",
                        label);
            *dp->passed = true;
            *dp->applied = true;
            continue;
         }
         *dp->passed = true;
         down[(*ndown)++] = (elab_defparam_t){
            .path    = dp->path + 1,
            .npath   = dp->npath - 1,
            .param   = dp->param,
            .value   = dp->value,
            .where   = dp->where,
            .passed  = dp->passed,
            .applied = dp->applied,
            .home    = dp->home,
            .line    = dp->line,
         };
         continue;
      }

      *dp->passed = true;

      if (cross_prot && !protect_rights_allows(pr, PROT_VIS_VPI,
                                               istr(dp->param))) {
         if (dp->where != NULL)
            error_at(dploc, "cannot access protected object %pQ", dp->param);
         *dp->applied = true;
         continue;
      }

      bool found = false;
      const int nd = vlog_decls(mod);
      for (int j = 0; j < nd && !found; j++) {
         vlog_node_t d = vlog_decl(mod, j);
         found = vlog_kind(d) == V_PARAM_DECL && vlog_ident(d) == dp->param;
      }

      if (!found)
         continue;   // Reported by the scope containing the defparam

      *dp->applied = true;

      // The last defparam for a parameter in the source text is used
      // (23.10.1) but more than one is likely a mistake
      unsigned prev = 0;
      while (prev < nset && set[prev]->param != dp->param)
         prev++;

      if (prev == nset)
         set[nset++] = dp;
      else {
         if (set[prev]->where != NULL && dp->where != NULL) {
            diag_t *d = diag_new(DIAG_WARN, vlog_loc(dp->where));
            diag_printf(d, "parameter %s of instance %s is set by more "
                        "than one defparam", istr(dp->param), istr(label));
            diag_hint(d, vlog_loc(set[prev]->where), "also set here");
            diag_hint(d, vlog_loc(dp->where), "this value is used");
            diag_emit(d);
         }
         set[prev] = dp;
      }

      if (copy == NULL) {
         // Positional overrides are given the names of the parameters
         copy = vlog_new(V_INST_LIST);
         vlog_set_ident(copy, vlog_ident(list));
         vlog_set_loc(copy, vlog_loc(list));

         int pidx = 0;
         const int ndecls = vlog_decls(mod);
         const int nparams = vlog_params(list);
         for (int j = 0; j < ndecls; j++) {
            vlog_node_t d = vlog_decl(mod, j);
            if (vlog_kind(d) != V_PARAM_DECL)
               continue;

            vlog_node_t p = NULL;
            if (pidx < nparams && !vlog_has_ident(vlog_param(list, pidx)))
               p = vlog_param(list, pidx);
            else {
               for (int k = 0; k < nparams && p == NULL; k++) {
                  vlog_node_t q = vlog_param(list, k);
                  if (vlog_has_ident(q) && vlog_ident(q) == vlog_ident(d))
                     p = q;
               }
            }

            pidx++;

            if (p == NULL || !vlog_has_value(p))
               continue;

            vlog_node_t named = vlog_new(V_PARAM_ASSIGN);
            vlog_set_ident(named, vlog_ident(d));
            vlog_set_value(named, vlog_value(p));
            vlog_set_loc(named, vlog_loc(p));
            vlog_add_param(copy, named);
         }

         const int nstmts = vlog_stmts(list);
         for (int j = 0; j < nstmts; j++)
            vlog_add_stmt(copy, vlog_stmt(list, j));
      }

      bool replaced = false;
      const int nparams = vlog_params(copy);
      for (int j = 0; j < nparams && !replaced; j++) {
         vlog_node_t p = vlog_param(copy, j);
         if (vlog_ident(p) == dp->param) {
            vlog_set_value(p, dp->value);
            replaced = true;
         }
      }

      if (!replaced) {
         vlog_node_t named = vlog_new(V_PARAM_ASSIGN);
         vlog_set_ident(named, dp->param);
         vlog_set_value(named, dp->value);
         vlog_set_loc(named, vlog_loc(dp->value));
         vlog_add_param(copy, named);
      }
   }

   return copy ?: list;
}

static vlog_node_t elab_apply_local_defparams(vlog_node_t list, vlog_node_t mod)
{
   // A defparam with a simple name overrides a parameter of the enclosing
   // module itself (IEEE 1800-2017 23.10)

   vlog_node_t copy = NULL;
   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(mod, i);
      if (vlog_kind(s) != V_DEFPARAM)
         continue;

      vlog_node_t target = vlog_target(s);
      if (vlog_kind(target) != V_REF)
         continue;

      ident_t pname = vlog_ident(target);
      bool found = false;
      const int ndecls = vlog_decls(mod);
      for (int j = 0; j < ndecls && !found; j++) {
         vlog_node_t d = vlog_decl(mod, j);
         found = vlog_kind(d) == V_PARAM_DECL && vlog_ident(d) == pname;
      }

      if (!found)
         continue;   // Reported by elab_check_defparams

      vlog_node_t value = vlog_value(s);
      for (;;) {
         if (vlog_kind(value) == V_MIN_TYP_MAX)
            value = vlog_mtm_select(value);
         else if (vlog_kind(value) == V_REF && vlog_has_ref(value)
                  && vlog_kind(vlog_ref(value)) == V_LOCALPARAM)
            value = vlog_value(vlog_ref(value));
         else
            break;
      }

      if (vlog_kind(value) != V_NUMBER && vlog_kind(value) != V_REAL
          && vlog_kind(value) != V_STRING)
         continue;   // Reported by elab_collect_defparams

      if (copy == NULL) {
         copy = vlog_new(V_INST_LIST);
         vlog_set_ident(copy, vlog_ident(list));
         vlog_set_loc(copy, vlog_loc(list));

         int pidx = 0;
         const int nparams = vlog_params(list);
         for (int j = 0; j < ndecls; j++) {
            vlog_node_t d = vlog_decl(mod, j);
            if (vlog_kind(d) != V_PARAM_DECL)
               continue;

            vlog_node_t p = NULL;
            if (pidx < nparams && !vlog_has_ident(vlog_param(list, pidx)))
               p = vlog_param(list, pidx);
            else {
               for (int k = 0; k < nparams && p == NULL; k++) {
                  vlog_node_t q = vlog_param(list, k);
                  if (vlog_has_ident(q) && vlog_ident(q) == vlog_ident(d))
                     p = q;
               }
            }

            pidx++;

            if (p == NULL || !vlog_has_value(p))
               continue;

            vlog_node_t named = vlog_new(V_PARAM_ASSIGN);
            vlog_set_ident(named, vlog_ident(d));
            vlog_set_value(named, vlog_value(p));
            vlog_set_loc(named, vlog_loc(p));
            vlog_add_param(copy, named);
         }

         const int nlst = vlog_stmts(list);
         for (int j = 0; j < nlst; j++)
            vlog_add_stmt(copy, vlog_stmt(list, j));
      }

      bool replaced = false;
      const int nparams = vlog_params(copy);
      for (int j = 0; j < nparams && !replaced; j++) {
         vlog_node_t p = vlog_param(copy, j);
         if (vlog_ident(p) == pname) {
            vlog_set_value(p, value);
            replaced = true;
         }
      }

      if (!replaced) {
         vlog_node_t named = vlog_new(V_PARAM_ASSIGN);
         vlog_set_ident(named, pname);
         vlog_set_value(named, value);
         vlog_set_loc(named, vlog_loc(value));
         vlog_add_param(copy, named);
      }
   }

   return copy ?: list;
}

static void elab_collect_defparams(vlog_node_t body, elab_defparam_t *out,
                                   unsigned *count, const elab_ctx_t *ctx,
                                   const void *home)
{
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) != V_DEFPARAM)
         continue;

      vlog_node_t target = vlog_target(s);
      unsigned depth = 0;
      ident_t *path = NULL;
      bool local_applied = false;
      if (vlog_kind(target) == V_REF) {
         ident_t pname = vlog_ident(target);
         const int nd = vlog_decls(body);
         for (int j = 0; j < nd && !local_applied; j++) {
            vlog_node_t d = vlog_decl(body, j);
            local_applied = (vlog_kind(d) == V_PARAM_DECL
                             || vlog_kind(d) == V_LOCALPARAM)
               && vlog_ident(d) == pname;
         }
      }
      else if (vlog_kind(target) == V_HIER_REF) {
         for (vlog_node_t it = vlog_value(target); ; it = vlog_value(it)) {
            depth++;
            if (!vlog_has_value(it))
               break;
         }

         path = pool_malloc(ctx->pool, depth * sizeof(ident_t));
         unsigned pos = depth;
         for (vlog_node_t it = vlog_value(target); ; it = vlog_value(it)) {
            path[--pos] = vlog_kind(it) == V_MOD_REF ? vlog_mod_ref_name(it)
               : vlog_ident(it);
            if (!vlog_has_value(it))
               break;
         }
      }
      else {
         error_at(vlog_loc(s), "sorry, this defparam target is not supported");
         continue;
      }

      vlog_node_t value = vlog_value(s);
      for (;;) {
         if (vlog_kind(value) == V_MIN_TYP_MAX)
            value = vlog_mtm_select(value);   // Chosen by --delay
         else if (vlog_kind(value) == V_REF && vlog_has_ref(value)
                  && vlog_kind(vlog_ref(value)) == V_LOCALPARAM)
            value = vlog_value(vlog_ref(value));
         else
            break;
      }

      if (vlog_kind(value) != V_NUMBER && vlog_kind(value) != V_REAL
          && vlog_kind(value) != V_STRING
          && vlog_kind(value) != V_PATTERN_EXPR) {
         error_at(vlog_loc(value), "sorry, the value of a defparam must be "
                  "a constant");
         continue;
      }

      bool *flags = pool_calloc(ctx->pool, 2 * sizeof(bool));
      flags[1] = local_applied;

      out[(*count)++] = (elab_defparam_t){
         .path    = path,
         .npath   = depth,
         .param   = vlog_ident(target),
         .value   = value,
         .where   = s,
         .passed  = &(flags[0]),
         .applied = &(flags[1]),
         .home    = home,
         .line    = vlog_loc(s)->first_line,
      };
   }
}

static void elab_check_defparams(vlog_node_t body, const elab_ctx_t *ctx)
{
   // A defparam in this scope which did not find its target

   for (unsigned i = 0; i < ctx->ndefparams; i++) {
      const elab_defparam_t *dp = &(ctx->defparams[i]);
      if (dp->where == NULL || *dp->applied)
         continue;

      bool mine = false;
      const int nstmts = vlog_stmts(body);
      for (int j = 0; j < nstmts && !mine; j++)
         mine = vlog_stmt(body, j) == dp->where;

      if (!mine)
         continue;

      LOCAL_TEXT_BUF tb = tb_new();
      for (unsigned j = 0; j < dp->npath; j++)
         tb_printf(tb, "%s.", istr(dp->path[j]));
      tb_cat(tb, istr(dp->param));

      error_at(vlog_loc(dp->where), "cannot find %pQ in hierarchical "
               "identifier '%s'",
               (dp->npath == 0 || *dp->passed) ? dp->param : dp->path[0],
               tb_get(tb));
   }
}

typedef struct {
   vlog_node_t *decls;
   vlog_node_t *actuals;
   int          count;
   hset_t      *ports;
   hash_t      *sampled;
} elab_event_formals_t;

static vlog_node_t elab_conn_event(vlog_node_t conn)
{
   // The edge in the connection to an event formal

   if (vlog_has_ref(conn) && vlog_kind(vlog_ref(conn)) == V_EVENT)
      return vlog_ref(conn);

   return vlog_value(conn);
}

static vlog_node_t elab_find_conn(vlog_node_t inst, int index,
                                  vlog_node_t port)
{
   const int nparams = vlog_params(inst);
   if (index < nparams) {
      vlog_node_t c = vlog_param(inst, index);
      if (!(vlog_flags(c) & VLOG_F_WILDCARD) && !vlog_has_ident(c))
         return c;
   }

   for (int i = 0; i < nparams; i++) {
      vlog_node_t c = vlog_param(inst, i);
      if (vlog_has_ident(c) && vlog_ident(c) == vlog_ident(port))
         return c;
   }

   return NULL;
}

static vlog_node_t elab_event_actual(vlog_node_t inst, vlog_node_t body,
                                     int index, vlog_node_t port)
{
   // The event expression connected to a port of event type

   vlog_node_t c = elab_find_conn(inst, index, port);
   return c != NULL && vlog_has_value(c) ? elab_conn_event(c) : NULL;
}

static vlog_node_t elab_constant_actual(vlog_node_t inst, int index,
                                        vlog_node_t port)
{
   // A formal of a checker given a constant is replaced by it so that it
   // can be used where a constant expression is needed (17.2)

   vlog_node_t c = elab_find_conn(inst, index, port), v = NULL;
   if (c != NULL && vlog_has_value(c))
      v = vlog_value(c);
   else if (vlog_has_value(port))
      v = vlog_value(port);

   return v != NULL && vlog_kind(v) == V_NUMBER ? v : NULL;
}

static bool elab_is_event_formal(vlog_node_t port)
{
   if (vlog_kind(port) != V_PORT_DECL || vlog_subkind(port) != V_PORT_INPUT)
      return false;

   vlog_node_t type = vlog_get_type(vlog_type(port));
   return type != NULL && vlog_kind(type) == V_DATA_TYPE
      && vlog_subkind(type) == DT_EVENT;
}

static bool elab_has_event_actuals(vlog_node_t mod, vlog_node_t inst)
{
   if (inst == NULL || vlog_kind(mod) != V_MODULE)
      return false;

   const bool checker = !!(vlog_flags(mod) & VLOG_F_CHECKER);

   const int nports = vlog_ports(mod);
   for (int i = 0; i < nports; i++) {
      vlog_node_t port = vlog_ref(vlog_port(mod, i));
      if (elab_is_event_formal(port)) {
         vlog_node_t actual = elab_event_actual(inst, mod, i, port);
         if (actual != NULL && vlog_kind(actual) == V_EVENT)
            return true;
      }
      else if (checker && vlog_subkind(port) == V_PORT_INPUT
               && elab_constant_actual(inst, i, port) != NULL)
         return true;
   }

   return false;
}

static vlog_node_t elab_event_formal_cb(vlog_node_t v, void *arg)
{
   if (vlog_kind(v) == V_REF && vlog_has_ref(v)) {
      const elab_event_formals_t *ef = arg;
      if (hset_contains(ef->ports, v))
         return v;

      vlog_node_t s;
      if (ef->sampled != NULL
          && (s = hash_get(ef->sampled, vlog_ref(v))) != NULL) {
         vlog_node_t ref = vlog_new(V_REF);
         vlog_set_ident(ref, vlog_ident(s));
         vlog_set_ref(ref, s);
         vlog_set_loc(ref, vlog_loc(v));
         return ref;
      }

      for (int i = 0; i < ef->count; i++) {
         if (vlog_ref(v) == ef->decls[i]
             && vlog_kind(ef->actuals[i]) == V_NUMBER)
            return ef->actuals[i];
      }

      return v;
   }

   if (vlog_kind(v) == V_SVA_OP) {
      // The bounds of a delay or repetition are constants and are not
      // sampled
      const elab_event_formals_t *ef = arg;
      for (int side = 0; side < 2; side++) {
         if (!(side == 0 ? vlog_has_left(v) : vlog_has_right(v)))
            continue;

         vlog_node_t b = side == 0 ? vlog_left(v) : vlog_right(v);
         if (vlog_kind(b) != V_REF)
            continue;

         const char *name = istr(vlog_ident(b));
         if (strncmp(name, "$sampled.", 9) != 0)
            continue;

         for (int i = 0; i < ef->count; i++) {
            if (vlog_kind(ef->actuals[i]) == V_NUMBER
                && strcmp(name + 9, istr(vlog_ident(ef->decls[i]))) == 0) {
               if (side == 0)
                  vlog_set_left(v, ef->actuals[i]);
               else
                  vlog_set_right(v, ef->actuals[i]);
            }
         }
      }

      return v;
   }

   if (vlog_kind(v) != V_EVENT || !vlog_has_value(v)
       || vlog_subkind(v) != V_EVENT_LEVEL)
      return v;

   vlog_node_t ref = vlog_value(v);
   if (vlog_kind(ref) != V_REF || !vlog_has_ref(ref))
      return v;

   // The clocking event of a sampled value function is not sampled
   const char *name = istr(vlog_ident(ref));
   const bool sampled = strncmp(name, "$sampled.", 9) == 0;

   const elab_event_formals_t *ef = arg;
   for (int i = 0; i < ef->count; i++) {
      if (sampled && strcmp(name + 9, istr(vlog_ident(ef->decls[i]))) == 0) {
         ref = vlog_new(V_REF);
         vlog_set_ident(ref, vlog_ident(ef->decls[i]));
         vlog_set_ref(ref, ef->decls[i]);
         vlog_set_loc(ref, vlog_loc(v));
      }
      else if (vlog_ref(ref) != ef->decls[i])
         continue;

      vlog_node_t e = vlog_new(V_EVENT);
      vlog_set_loc(e, vlog_loc(v));
      vlog_set_subkind(e, vlog_subkind(ef->actuals[i]));
      vlog_set_value(e, ref);
      return e;
   }

   return v;
}

static void elab_bind_event_formals(vlog_node_t body, vlog_node_t inst)
{
   // A formal of event type connected to an event expression such as
   // posedge clk becomes a scalar input connected to the signal and the
   // edge of the expression is applied where the formal is used

   const int nports = vlog_ports(body);
   elab_event_formals_t ef = {
      .decls   = xcalloc_array(nports, sizeof(vlog_node_t)),
      .actuals = xcalloc_array(nports, sizeof(vlog_node_t)),
   };

   for (int i = 0; i < nports; i++) {
      vlog_node_t port = vlog_ref(vlog_port(body, i));
      if (!elab_is_event_formal(port)) {
         vlog_node_t k;
         if ((vlog_flags(body) & VLOG_F_CHECKER)
             && vlog_subkind(port) == V_PORT_INPUT
             && (k = elab_constant_actual(inst, i, port)) != NULL) {
            ef.decls[ef.count] = port;
            ef.actuals[ef.count++] = k;
         }
         continue;
      }

      vlog_node_t actual = elab_event_actual(inst, body, i, port);
      if (actual == NULL || vlog_kind(actual) != V_EVENT)
         continue;

      vlog_node_t type = vlog_new(V_DATA_TYPE);
      vlog_set_subkind(type, DT_LOGIC);
      vlog_set_loc(type, vlog_loc(port));

      vlog_node_t var = vlog_new(V_VAR_DECL);
      vlog_set_ident(var, vlog_ident(port));
      vlog_set_type(var, type);
      vlog_set_loc(var, vlog_loc(port));
      vlog_set_flags(var, VLOG_F_PORT_VAR);

      vlog_set_type(port, type);
      vlog_set_ref(port, var);
      vlog_add_decl(body, var);

      // The sampled copy of the formal now holds the signal
      ident_t sid = ident_prefix(ident_new("$sampled"), vlog_ident(port), '.');
      const int ndecls = vlog_decls(body);
      for (int j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(body, j);
         if (vlog_kind(d) != V_VAR_DECL || vlog_ident(d) != sid)
            continue;

         vlog_node_t s = vlog_new(V_VAR_DECL);
         vlog_set_ident(s, sid);
         vlog_set_type(s, type);
         vlog_set_loc(s, vlog_loc(d));
         vlog_add_decl(body, s);

         if (ef.sampled == NULL)
            ef.sampled = hash_new(16);
         hash_put(ef.sampled, d, s);
         break;
      }

      ef.decls[ef.count] = port;
      ef.actuals[ef.count++] = actual;
   }

   if (ef.count > 0) {
      ef.ports = hset_new(nports);
      for (int i = 0; i < nports; i++)
         hset_insert(ef.ports, vlog_port(body, i));

      vlog_rewrite(body, NULL, elab_event_formal_cb, &ef);
      hset_free(ef.ports);
   }

   if (ef.sampled != NULL)
      hash_free(ef.sampled);

   free(ef.decls);
   free(ef.actuals);
}

static tree_t elab_iface_conn_target(const elab_iface_conn_t *c,
                                     const elab_ctx_t *ctx);
static void elab_ignore_diag(diag_t *d, void *context);

typedef struct {
   vlog_node_t       inst;
   const elab_ctx_t *ctx;
} elab_port_body_t;

static vlog_node_t elab_early_port_body(vlog_node_t port, void *arg)
{
   // The body of the interface instance connected to a port, if that
   // instance is already known

   const elab_port_body_t *pb = arg;
   vlog_node_t inst = pb->inst;
   if (inst == NULL || vlog_kind(inst) != V_MOD_INST)
      return NULL;

   ident_t name = vlog_ident(port);
   vlog_node_t conn = NULL, wildcard = NULL;
   const int pos = vlog_subkind(port), nparams = vlog_params(inst);
   if (pos < nparams) {
      vlog_node_t c = vlog_param(inst, pos);
      if (!(vlog_flags(c) & VLOG_F_WILDCARD) && !vlog_has_ident(c))
         conn = c;
   }

   for (int i = 0; i < nparams; i++) {
      vlog_node_t c = vlog_param(inst, i);
      if (vlog_flags(c) & VLOG_F_WILDCARD)
         wildcard = c;
      else if (conn == NULL && vlog_has_ident(c) && vlog_ident(c) == name)
         conn = c;
   }

   if (conn != NULL && !vlog_has_value(conn))
      return NULL;
   else if (conn == NULL && wildcard == NULL)
      return NULL;

   void *saved_ctx;
   diag_consumer_t saved = diag_get_consumer(&saved_ctx);
   diag_set_consumer(elab_ignore_diag, NULL);

   vlog_node_t value = conn != NULL ? vlog_value(conn) : NULL;

   const int inst_count = vlog_ival(inst) != 0
      ? (int)(vlog_ival(inst) >> 32) : 1;
   const int inst_pos = vlog_ival(inst) != 0
      ? (int)(vlog_ival(inst) & 0xffffffff) : 0;

   const int count = (vlog_ranges(port) > 0 && value != NULL)
      ? elab_instance_array_count(port) : 0;
   if (vlog_ranges(port) > 0 && count == 0) {
      diag_set_consumer(saved, saved_ctx);
      return NULL;
   }

   if (value != NULL && (vlog_ival(inst) != 0 || count > 0)) {
      // The elements of an array of ports all have the same layout
      const int eff_count = MAX(count, 1);
      value = elab_iface_element(value, inst_pos * eff_count,
                                 inst_count * eff_count);
   }

   elab_iface_conn_t c = {
      .parent = pb->ctx->out,
      .port   = port,
      .value  = value,
      .loc    = *vlog_loc(conn ?: inst),
   };

   tree_t target = elab_iface_conn_target(&c, pb->ctx);

   diag_set_consumer(saved, saved_ctx);

   if (target == NULL || tree_decls(target) == 0)
      return NULL;

   tree_t h = tree_decl(target, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return NULL;

   vlog_node_t body = tree_vlog(tree_ref(h));
   return (vlog_flags(body) & VLOG_F_INTERFACE) ? body : NULL;
}

static vlog_node_t elab_gen_find_mod(vlog_node_t list, vlog_node_t inst,
                                     void *arg);
static vlog_node_t elab_island_find_mod(vlog_node_t list, vlog_node_t inst,
                                        void *arg);

typedef struct {
   const elab_ctx_t *ctx;    // Context of the instances of the body
   vlog_node_t       body;   // Body the island analysis looks at
} elab_island_find_t;

// Time unit and precision of the Verilog module whose instances are
// being elaborated: the unit of the delays of UDP instances
static int64_t elab_vlog_time = 0;

static bool elab_eval_rparam_value(vlog_node_t val, unsigned width,
                                   bool two_state, uint64_t *a_out,
                                   uint64_t *b_out)
{
   assert(width >= 1 && width <= 64);

   const uint64_t mask =
      width == 64 ? ~UINT64_C(0) : (UINT64_C(1) << width) - 1;

   if (vlog_kind(val) == V_REF && vlog_has_ref(val)) {
      vlog_node_t d = vlog_ref(val);
      if (vlog_kind(d) == V_LOCALPARAM && vlog_has_value(d)
          && vlog_ranges(d) == 0 && vlog_has_type(d)
          && is_implicit_data_type(vlog_type(d))
          && vlog_ranges(vlog_type(d)) == 0
          && !(vlog_flags(vlog_type(d)) & (VLOG_F_SIGNED | VLOG_F_UNSIGNED)))
         val = vlog_value(d);
   }

   if (vlog_kind(val) == V_UNARY && vlog_subkind(val) == V_UNARY_NEG
       && vlog_has_value(val) && vlog_kind(vlog_value(val)) == V_NUMBER) {
      number_t num = vlog_number(vlog_value(val));
      if (!number_is_defined(num) || number_width(num) > 64)
         return false;
      *a_out = (uint64_t)(-number_integer(num)) & mask;
      *b_out = 0;
      return true;
   }

   if (vlog_kind(val) != V_NUMBER)
      return false;

   number_t num = vlog_number(val);
   const unsigned nw = number_width(num);
   uint64_t a = 0, b = 0;
   number_word(num, 0, &a, &b);

   if (vlog_flags(val) & VLOG_F_FILL) {
      a = (a & 1) ? ~UINT64_C(0) : 0;
      b = (b & 1) ? ~UINT64_C(0) : 0;
   }
   else if (nw < width) {
      if ((vlog_flags(val) & VLOG_F_UNSIZED) && b != 0)
         return false;   // Unsized X/Z extends to target width
      if (number_signed(num)) {
         const uint64_t ext = ~((UINT64_C(1) << nw) - 1);
         if ((a >> (nw - 1)) & 1)
            a |= ext;
         if ((b >> (nw - 1)) & 1)
            b |= ext;
      }
   }

   a &= mask;
   b &= mask;
   if (two_state) {
      a &= ~b;
      b = 0;
   }

   *a_out = a;
   *b_out = b;
   return true;
}

static bool elab_extract_runtime_params(vlog_node_t mod, vlog_node_t list,
                                        mod_cache_t *mc, uint64_t *rparam_a,
                                        uint64_t *rparam_b, bool *rparam_ov,
                                        int *n_rparams_out,
                                        vlog_node_t *key_list_out)
{
   const uint64_t rmask = mc->rparam_mask;
   const int ndecls = vlog_decls(mod);

   // Collect module parameters in declaration order
   vlog_node_t mparams[64];
   int nmod_params = 0;
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(mod, i);
      if (vlog_kind(d) == V_PARAM_DECL
          || (vlog_kind(d) == V_TYPE_DECL
              && (vlog_flags(d) & VLOG_F_TYPEPARAM))) {
         if (nmod_params >= 64)
            return false;
         mparams[nmod_params++] = d;
      }
   }

   const int nlist = list != NULL ? vlog_params(list) : 0;
   if (nlist > nmod_params)
      return false;   // Let normal path diagnose extra parameters

   // Validate named overrides exist on mod
   for (int i = 0; i < nlist; i++) {
      vlog_node_t p = vlog_param(list, i);
      if (!vlog_has_ident(p))
         continue;
      ident_t pid = vlog_ident(p);
      bool found = false;
      for (int j = 0; j < nmod_params && !found; j++)
         found = vlog_ident(mparams[j]) == pid;
      if (!found)
         return false;   // Let normal path diagnose unknown parameter
   }

   int nr = 0;
   vlog_node_t struct_d[64], struct_v[64];
   int nstruct = 0;

   for (int pidx = 0; pidx < nmod_params; pidx++) {
      vlog_node_t d = mparams[pidx];
      vlog_node_t ov = NULL;

      if (list != NULL) {
         if (pidx < nlist && !vlog_has_ident(vlog_param(list, pidx)))
            ov = vlog_param(list, pidx);
         else {
            ident_t id = vlog_ident(d);
            for (int j = 0; j < nlist; j++) {
               vlog_node_t p = vlog_param(list, j);
               if (vlog_has_ident(p) && vlog_ident(p) == id) {
                  ov = p;
                  break;
               }
            }
         }
      }

      if (rmask & (UINT64_C(1) << pidx)) {
         vlog_node_t val = NULL;
         bool given = false;
         if (ov != NULL && vlog_has_value(ov)) {
            val = vlog_value(ov);
            given = true;
         }
         else if (vlog_has_value(d))
            val = vlog_value(d);
         else
            return false;   // Missing required parameter

         const unsigned width = vlog_width(d);
         const bool two_state = vlog_is_two_state(vlog_type(d));
         if (width == 0 || width > 64)
            return false;
         if (!elab_eval_rparam_value(val, width, two_state,
                                     &rparam_a[nr], &rparam_b[nr]))
            return false;
         rparam_ov[nr] = given;
         nr++;
      }
      else if (ov != NULL && vlog_has_value(ov)) {
         struct_d[nstruct] = d;
         struct_v[nstruct] = vlog_value(ov);
         nstruct++;
      }
   }

   if (nr == 0)
      return false;

   if (nstruct == 0) {
      if (mc->empty_list == NULL) {
         mc->empty_list = vlog_new(V_INST_LIST);
         vlog_set_ident(mc->empty_list, vlog_ident2(mod));
         vlog_set_loc(mc->empty_list, vlog_loc(mod));
      }
      *key_list_out = mc->empty_list;
   }
   else {
      vlog_node_t kl = vlog_new(V_INST_LIST);
      vlog_set_ident(kl, vlog_ident2(mod));
      vlog_set_loc(kl, vlog_loc(list ?: mod));
      for (int i = 0; i < nstruct; i++) {
         vlog_node_t pa = vlog_new(V_PARAM_ASSIGN);
         vlog_set_ident(pa, vlog_ident(struct_d[i]));
         vlog_set_value(pa, struct_v[i]);
         vlog_set_loc(pa, vlog_loc(struct_v[i]));
         vlog_add_param(kl, pa);
      }
      *key_list_out = kl;
   }

   *n_rparams_out = nr;
   return true;
}

// Module paths: which modules keep combinational cones in the kernel, see
// the VLOG_F_PATH_ flags.  Bit 0 (VLOG_F_PATH_COMB) marks a module whose
// combinational outputs/child-inputs may feed a module path; bit 1
// (VLOG_F_PATH_ALL) marks a module that owns active module paths.

typedef struct {
   vlog_node_t list;
   vlog_node_t mod;
} elab_path_inst_t;

typedef struct {
   const elab_ctx_t   *ctx;
   A(elab_path_inst_t) insts;
} elab_path_scan_t;

typedef A(ident_t) elab_ident_list_t;

typedef struct {
   vlog_node_t       mod;
   bool              reach;
   bool              marked;
   elab_ident_list_t in_nets;
   elab_ident_list_t out_nets;
} elab_path_node_t;

typedef A(elab_path_node_t) elab_path_node_list_t;

typedef struct {
   elab_ident_list_t *dst;
} elab_path_net_cb_t;

static hset_t *elab_path_seen = NULL;
static hash_t *elab_path_reach = NULL;
static hash_t *elab_path_levels = NULL;
static hset_t *elab_sdf_path_mods = NULL;
static hset_t *elab_sdf_net_mods = NULL;

static void elab_path_level(vlog_node_t mod, int bits)
{
   if (elab_path_levels == NULL)
      elab_path_levels = hash_new(64);

   const intptr_t old = (intptr_t)hash_get(elab_path_levels, vlog_ident2(mod));
   if ((old | bits) != old)
      hash_put(elab_path_levels, vlog_ident2(mod), (void *)(old | bits));
}

static void elab_path_apply(vlog_node_t body)
{
   // The body is saved with the design so a later run plans the engines
   // in the same way

   if (elab_path_levels == NULL || opt_get_int(OPT_NO_SPECIFY)
       || !vlog_has_ident2(body))
      return;

   const intptr_t mask = (intptr_t)hash_get(elab_path_levels,
                                            vlog_ident2(body));
   if (mask != 0) {
      vlog_flags_t flags = vlog_flags(body);
      if (mask & 1)
         flags |= VLOG_F_PATH_COMB;
      if (mask & 2)
         flags |= VLOG_F_PATH_ALL;
      if (mask & 4)
         flags |= VLOG_F_SDF_PATH;
      vlog_set_flags(body, flags);
   }
}

static void elab_path_list_cb(vlog_node_t v, void *arg)
{
   elab_path_scan_t *sc = arg;

   if (vlog_kind(v) != V_INST_LIST)
      return;

   ident_t qual;
   object_t *obj = elab_find_instance_unit(v, sc->ctx, &qual);
   vlog_node_t m = obj != NULL ? vlog_from_object(obj) : NULL;
   if (m != NULL
       && (vlog_kind(m) == V_MODULE || vlog_kind(m) == V_PRIMITIVE)) {
      elab_path_inst_t item = { .list = v, .mod = m };
      APUSH(sc->insts, item);
   }
}

static void elab_path_collect_ref_cb(vlog_node_t v, void *arg)
{
   elab_path_net_cb_t *cb = arg;
   if (vlog_kind(v) == V_REF && vlog_has_ident(v))
      APUSH(*cb->dst, vlog_ident(v));
}

static void elab_path_collect_nets(vlog_node_t v, elab_ident_list_t *dst)
{
   if (v == NULL)
      return;
   elab_path_net_cb_t cb = { .dst = dst };
   vlog_visit_only(v, elab_path_collect_ref_cb, &cb, V_REF);
}

typedef struct {
   elab_path_node_list_t *nodes;
} elab_path_local_cb_t;

static void elab_path_local_stmt_cb(vlog_node_t v, void *arg)
{
   elab_path_local_cb_t *cb = arg;
   const vlog_kind_t k = vlog_kind(v);
   if (k == V_ASSIGN) {
      elab_path_node_t n = { 0 };
      elab_path_collect_nets(vlog_target(v), &n.out_nets);
      elab_path_collect_nets(vlog_value(v), &n.in_nets);
      APUSH(*cb->nodes, n);
   }
   else if (k == V_GATE_INST) {
      elab_path_node_t n = { 0 };
      if (vlog_has_target(v))
         elab_path_collect_nets(vlog_target(v), &n.out_nets);
      const int np = vlog_params(v);
      for (int i = 0; i < np; i++)
         elab_path_collect_nets(vlog_param(v, i), &n.in_nets);
      APUSH(*cb->nodes, n);
   }
   else if (k == V_ALWAYS) {
      elab_path_node_t n = { 0 };
      elab_path_collect_nets(v, &n.in_nets);
      for (unsigned i = 0; i < n.in_nets.count; i++)
         APUSH(n.out_nets, n.in_nets.items[i]);
      APUSH(*cb->nodes, n);
   }
}

static bool elab_module_has_any_path(vlog_node_t mod)
{
   if (vlog_kind(mod) != V_MODULE)
      return false;

   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(mod, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;

      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) == V_PATH && !(vlog_subkind(p) & V_PATH_PULSE))
            return true;
      }
   }

   return false;
}

static bool elab_module_has_any_tcheck(vlog_node_t mod)
{
   if (vlog_kind(mod) != V_MODULE)
      return false;

   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(mod, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;

      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         if (vlog_kind(vlog_stmt(s, j)) == V_TCHECK)
            return true;
      }
   }

   return false;
}

static bool elab_module_own_paths(vlog_node_t mod)
{
   if (vlog_kind(mod) != V_MODULE)
      return false;

   if (elab_sdf_path_mods != NULL && hset_contains(elab_sdf_path_mods, mod)) {
      elab_path_level(mod, 4);
      return true;
   }

   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(mod, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;

      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) == V_PATH && !(vlog_subkind(p) & V_PATH_PULSE)
             && !vlog_path_inert(p))
            return true;
      }
   }

   return false;
}

typedef struct {
   bool    found;
   ident_t sdf_annotate_id;
} elab_sdf_tcall_cb_t;

static void elab_sdf_tcall_cb(vlog_node_t v, void *arg)
{
   elab_sdf_tcall_cb_t *cb = arg;
   if (!cb->found && vlog_kind(v) == V_SYS_TCALL
       && vlog_ident(v) == cb->sdf_annotate_id)
      cb->found = true;
}

typedef struct {
   const elab_ctx_t *ctx;
   hset_t           *seen_names;
   A(vlog_node_t)    mods;
} elab_sdf_inst_mods_t;

static void elab_sdf_inst_mod_cb(vlog_node_t v, void *arg)
{
   elab_sdf_inst_mods_t *sc = arg;
   if (vlog_kind(v) != V_INST_LIST)
      return;

   ident_t mname = vlog_ident(v);
   if (hset_contains(sc->seen_names, mname))
      return;
   hset_insert(sc->seen_names, mname);

   ident_t qual;
   object_t *obj = elab_find_instance_unit(v, sc->ctx, &qual);
   vlog_node_t m = obj != NULL ? vlog_from_object(obj) : NULL;
   if (m != NULL && vlog_kind(m) == V_MODULE)
      APUSH(sc->mods, m);
}

static bool elab_mod_has_sdf_annotate_r(vlog_node_t mod, const elab_ctx_t *ctx,
                                        hset_t *visited, ident_t sdf_id)
{
   if (mod == NULL || vlog_kind(mod) != V_MODULE || hset_contains(visited, mod))
      return false;
   hset_insert(visited, mod);

   elab_sdf_tcall_cb_t tcb = { .found = false, .sdf_annotate_id = sdf_id };
   elab_sdf_inst_mods_t sc = {
      .ctx        = ctx,
      .seen_names = hset_new(16),
   };

   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts && !tcb.found; i++) {
      vlog_node_t s = vlog_stmt(mod, i);
      if (vlog_kind(s) == V_INST_LIST)
         elab_sdf_inst_mod_cb(s, &sc);
      else {
         vlog_visit_only(s, elab_sdf_tcall_cb, &tcb, V_SYS_TCALL);
         if (!tcb.found)
            vlog_visit_only(s, elab_sdf_inst_mod_cb, &sc, V_INST_LIST);
      }
   }

   bool found = tcb.found;
   for (unsigned i = 0; i < sc.mods.count && !found; i++)
      found = elab_mod_has_sdf_annotate_r(sc.mods.items[i], ctx, visited,
                                           sdf_id);

   hset_free(sc.seen_names);
   ACLEAR(sc.mods);
   return found;
}

static bool elab_mod_has_sdf_annotate(vlog_node_t mod, const elab_ctx_t *ctx)
{
   hset_t *visited = hset_new(32);
   const bool found = elab_mod_has_sdf_annotate_r(mod, ctx, visited,
                                                  ident_new("$sdf_annotate"));
   hset_free(visited);
   return found;
}

typedef struct _sdf_scan_path sdf_scan_path_t;

struct _sdf_scan_path {
   vlog_node_t      mod;
   sdf_scan_path_t *up;
};

static void elab_sdf_path_scan(vlog_node_t mod, ident_t dotted,
                               const elab_ctx_t *ctx, int depth,
                               sdf_scan_path_t *up)
{
   if (ctx->sdf == NULL || vlog_kind(mod) != V_MODULE || depth > 32)
      return;

   // A recursive module instantiates itself under a parameter-bounded
   // condition the scan cannot evaluate: visiting it again would explore
   // a tree of the maximum depth for each level of branching
   for (sdf_scan_path_t *p = up; p != NULL; p = p->up) {
      if (p->mod == mod)
         return;
   }

   sdf_scan_path_t here = { .mod = mod, .up = up };

   // At depth 0, collect any $sdf_annotate calls in the top module.
   // For child modules without non-zero source specify paths, query SDF so
   // all-zero specify cells activated by IOPATH/DEVICE and modules receiving
   // PORT/INTERCONNECT/NETDELAY net delays are visible to elab_path_scan.
   const bool own_paths = elab_module_own_paths(mod);
   const bool known_net = elab_sdf_net_mods != NULL
      && hset_contains(elab_sdf_net_mods, mod);
   if (depth == 0 || (!own_paths && !known_net)) {
      const sdf_inst_t *sdf = elab_sdf_query(ctx->sdf, dotted, mod, mod);
      if (sdf != NULL) {
         if (elab_module_has_any_path(mod) && elab_sdf_has_nonzero_path(sdf)) {
            if (elab_sdf_path_mods == NULL)
               elab_sdf_path_mods = hset_new(32);
            hset_insert(elab_sdf_path_mods, mod);
         }
         if (elab_sdf_has_nonzero_net(sdf)) {
            if (elab_sdf_net_mods == NULL)
               elab_sdf_net_mods = hset_new(32);
            hset_insert(elab_sdf_net_mods, mod);
         }
      }
   }

   elab_path_scan_t sc = { .ctx = ctx };
   vlog_visit_only(mod, elab_path_list_cb, &sc, V_INST_LIST);
   for (unsigned i = 0; i < sc.insts.count; i++) {
      vlog_node_t list = sc.insts.items[i].list;
      vlog_node_t cmod = sc.insts.items[i].mod;
      if (vlog_kind(cmod) != V_MODULE)
         continue;

      const int ninst = vlog_stmts(list);
      for (int j = 0; j < ninst; j++) {
         vlog_node_t inst = vlog_stmt(list, j);
         if (vlog_kind(inst) != V_MOD_INST || !vlog_has_ident(inst)
             || vlog_ranges(inst) > 0)
            continue;
         ident_t cdotted = sdf_path_append(dotted, vlog_ident(inst));
         elab_sdf_path_scan(cmod, cdotted, ctx, depth + 1, &here);
      }
   }
   ACLEAR(sc.insts);
}

static void elab_path_mark_comb(vlog_node_t mod, const elab_ctx_t *ctx,
                                int depth)
{
   const intptr_t old = elab_path_levels != NULL
      ? (intptr_t)hash_get(elab_path_levels, vlog_ident2(mod)) : 0;
   if (old & 1)
      return;

   elab_path_level(mod, 1);

   if (depth > 32 || vlog_kind(mod) != V_MODULE)
      return;

   elab_path_scan_t sc = { .ctx = ctx };
   vlog_visit_only(mod, elab_path_list_cb, &sc, V_INST_LIST);
   for (unsigned i = 0; i < sc.insts.count; i++)
      elab_path_mark_comb(sc.insts.items[i].mod, ctx, depth + 1);
   ACLEAR(sc.insts);
}

static void elab_path_add_inst_nodes(vlog_node_t list, vlog_node_t child_mod,
                                     bool reach, elab_path_node_list_t *nodes)
{
   const bool is_udp = vlog_kind(child_mod) == V_PRIMITIVE;
   const int nmod_ports = vlog_ports(child_mod);
   const int ninst = vlog_stmts(list);
   for (int j = 0; j < ninst; j++) {
      vlog_node_t inst = vlog_stmt(list, j);
      if (vlog_kind(inst) != V_MOD_INST)
         continue;

      elab_path_node_t n = { .mod = child_mod, .reach = reach };
      bool seen_named = false;
      const int nconns = vlog_params(inst);
      for (int p = 0; p < nconns; p++) {
         vlog_node_t conn = vlog_param(inst, p);
         if (vlog_kind(conn) != V_PORT_CONN)
            continue;
         if (vlog_has_ident(conn))
            seen_named = true;
         if (!vlog_has_value(conn))
            continue;

         bool is_in = false, is_out = false;
         if (is_udp && !seen_named) {
            is_out = (p == 0);
            is_in = !is_out;
         }
         else {
            vlog_node_t port = NULL;
            if (vlog_has_ident(conn)) {
               ident_t cname = vlog_ident(conn);
               for (int k = 0; k < nmod_ports; k++) {
                  vlog_node_t pr = vlog_port(child_mod, k);
                  if (vlog_has_ref(pr) && vlog_ident(vlog_ref(pr)) == cname) {
                     port = vlog_ref(pr);
                     break;
                  }
               }
            }
            else if (!seen_named && p < nmod_ports) {
               vlog_node_t pr = vlog_port(child_mod, p);
               if (vlog_has_ref(pr))
                  port = vlog_ref(pr);
            }

            if (port != NULL && vlog_kind(port) == V_PORT_DECL) {
               switch (vlog_subkind(port)) {
               case V_PORT_INPUT:  is_in = true; break;
               case V_PORT_OUTPUT: is_out = true; break;
               default:            is_in = is_out = true; break;
               }
            }
            else
               is_in = is_out = true;
         }

         if (is_in)
            elab_path_collect_nets(vlog_value(conn), &n.in_nets);
         if (is_out)
            elab_path_collect_nets(vlog_value(conn), &n.out_nets);
      }

      APUSH(*nodes, n);
   }
}

static bool elab_path_scan(vlog_node_t mod, const elab_ctx_t *ctx, int depth)
{
   if (elab_path_seen == NULL) {
      elab_path_seen = hset_new(64);
      elab_path_reach = hash_new(64);
   }

   if (hset_contains(elab_path_seen, mod))
      return hash_get(elab_path_reach, mod) != NULL;

   hset_insert(elab_path_seen, mod);

   if (vlog_kind(mod) != V_MODULE)
      return false;

   elab_path_scan_t sc = { .ctx = ctx };
   if (depth < 32)
      vlog_visit_only(mod, elab_path_list_cb, &sc, V_INST_LIST);

   const bool own = elab_module_own_paths(mod);
   const bool own_net = elab_sdf_net_mods != NULL
      && hset_contains(elab_sdf_net_mods, mod);
   bool reach = own || own_net;
   bool *child_reach = sc.insts.count > 0
      ? xcalloc_array(sc.insts.count, sizeof(bool)) : NULL;
   for (unsigned i = 0; i < sc.insts.count; i++) {
      child_reach[i] = elab_path_scan(sc.insts.items[i].mod, ctx, depth + 1);
      reach |= child_reach[i];
   }

   if (reach) {
      hash_put(elab_path_reach, mod, (void *)1);

      if (own) {
         elab_path_level(mod, 2);
         for (unsigned i = 0; i < sc.insts.count; i++)
            elab_path_mark_comb(sc.insts.items[i].mod, ctx, depth + 1);
      }
      else if (!own_net || sc.insts.count > 0) {
         elab_path_level(mod, 1);

         // Propagate VLOG_F_PATH_COMB backwards only to siblings whose
         // outputs can transitively feed a path-bearing child's inputs
         elab_path_node_list_t nodes = AINIT;
         for (unsigned i = 0; i < sc.insts.count; i++)
            elab_path_add_inst_nodes(sc.insts.items[i].list,
                                     sc.insts.items[i].mod,
                                     child_reach[i], &nodes);

         elab_path_local_cb_t lcb = { .nodes = &nodes };
         vlog_visit(mod, elab_path_local_stmt_cb, &lcb);

         hset_t *needed = hset_new(64);
         for (unsigned i = 0; i < nodes.count; i++) {
            const elab_path_node_t *n = &(nodes.items[i]);
            if (n->reach) {
               for (unsigned k = 0; k < n->in_nets.count; k++)
                  hset_insert(needed, n->in_nets.items[k]);
            }
         }

         bool changed = true;
         while (changed) {
            changed = false;
            for (unsigned i = 0; i < nodes.count; i++) {
               elab_path_node_t *n = &(nodes.items[i]);
               if (n->marked)
                  continue;
               bool drives = false;
               for (unsigned k = 0; k < n->out_nets.count; k++) {
                  if (hset_contains(needed, n->out_nets.items[k])) {
                     drives = true;
                     break;
                  }
               }
               if (!drives)
                  continue;

               n->marked = true;
               if (n->mod != NULL)
                  elab_path_mark_comb(n->mod, ctx, depth + 1);
               for (unsigned k = 0; k < n->in_nets.count; k++) {
                  if (!hset_contains(needed, n->in_nets.items[k])) {
                     hset_insert(needed, n->in_nets.items[k]);
                     changed = true;
                  }
               }
            }
         }

         hset_free(needed);
         for (unsigned i = 0; i < nodes.count; i++) {
            ACLEAR(nodes.items[i].in_nets);
            ACLEAR(nodes.items[i].out_nets);
         }
         ACLEAR(nodes);
      }
   }

   free(child_reach);
   ACLEAR(sc.insts);
   return reach;
}

// D0 net analysis (path-delay M3 / D5): a net is D0 when every post-t0 event
// on it occurs at delta 0 of a time step (at most once per step).  Computed
// per parent module and propagated to child input port masks (capped at 4
// body classes per cell type).

#define ELAB_MAX_D0_CLASSES 4

typedef struct {
   bool has_dist_delay;
   bool has_paths;
   bool unsafe;
   int  npaths;
} elab_mod_d0_info_t;

static hash_t *elab_mod_d0_cache = NULL;

static void elab_mod_d0_scan_cb(vlog_node_t v, void *arg)
{
   elab_mod_d0_info_t *info = arg;
   const vlog_kind_t k = vlog_kind(v);
   if (k == V_DELAY_CONTROL)
      info->has_dist_delay = true;
   else if ((k == V_ASSIGN || k == V_NET_DECL || k == V_GATE_INST)
            && vlog_has_delay(v))
      info->has_dist_delay = true;
   else if (k == V_FORCE || k == V_DEASSIGN || k == V_RELEASE)
      info->unsafe = true;
}

static const elab_mod_d0_info_t *elab_get_mod_d0_info(vlog_node_t mod)
{
   if (elab_mod_d0_cache == NULL)
      elab_mod_d0_cache = hash_new(64);

   elab_mod_d0_info_t *info = hash_get(elab_mod_d0_cache, mod);
   if (info != NULL)
      return info;

   info = xcalloc(sizeof(elab_mod_d0_info_t));
   if (vlog_kind(mod) != V_MODULE) {
      info->unsafe = true;
      hash_put(elab_mod_d0_cache, mod, info);
      return info;
   }

   vlog_visit(mod, elab_mod_d0_scan_cb, info);

   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(mod, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;
      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) == V_PATH && !(vlog_subkind(p) & V_PATH_PULSE)) {
            info->has_paths = true;
            info->npaths++;
         }
      }
   }

   hash_put(elab_mod_d0_cache, mod, info);
   return info;
}

static bool elab_expr_const_int(vlog_node_t v, int64_t *out)
{
   if (v == NULL)
      return false;
   if (vlog_kind(v) == V_NUMBER && number_is_defined(vlog_number(v))) {
      *out = number_integer(vlog_number(v));
      return true;
   }
   return false;
}

static bool elab_inst_param_int(vlog_node_t cmod, vlog_node_t list,
                                ident_t pname, int64_t *out)
{
   // Find parameter ordinal in cmod and default value
   int pord = -1;
   vlog_node_t pdecl = NULL;
   const int ndecls = vlog_decls(cmod);
   int cur = 0;
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(cmod, i);
      if (vlog_kind(d) == V_PARAM_DECL) {
         if (vlog_ident(d) == pname) {
            pord = cur;
            pdecl = d;
            break;
         }
         cur++;
      }
   }
   if (pdecl == NULL)
      return false;

   if (list != NULL) {
      const int np = vlog_params(list);
      for (int i = 0; i < np; i++) {
         vlog_node_t pa = vlog_param(list, i);
         if (vlog_kind(pa) != V_PARAM_ASSIGN)
            continue;
         const bool match = vlog_has_ident(pa)
            ? (vlog_ident(pa) == pname) : (i == pord);
         if (match)
            return vlog_has_value(pa) && elab_expr_const_int(vlog_value(pa), out);
      }
   }

   return vlog_has_value(pdecl) && elab_expr_const_int(vlog_value(pdecl), out);
}

static void elab_d0_collect_expr_refs(vlog_node_t v, vlog_node_t cmod,
                                      vlog_node_t list, hset_t *dst)
{
   if (v == NULL)
      return;

   switch (vlog_kind(v)) {
   case V_REF:
      if (vlog_has_ident(v)) {
         if (vlog_has_ref(v)) {
            const vlog_kind_t rk = vlog_kind(vlog_ref(v));
            if (rk == V_PARAM_DECL || rk == V_LOCALPARAM)
               return;
         }
         hset_insert(dst, vlog_ident(v));
      }
      return;
   case V_COND_EXPR:
      {
         vlog_node_t cond = vlog_value(v);
         int64_t cval = 0;
         if (vlog_kind(cond) == V_REF && vlog_has_ident(cond)
             && elab_inst_param_int(cmod, list, vlog_ident(cond), &cval)) {
            elab_d0_collect_expr_refs(cval ? vlog_left(v) : vlog_right(v),
                                      cmod, list, dst);
            return;
         }
         elab_d0_collect_expr_refs(cond, cmod, list, dst);
         elab_d0_collect_expr_refs(vlog_left(v), cmod, list, dst);
         elab_d0_collect_expr_refs(vlog_right(v), cmod, list, dst);
         return;
      }
   case V_BINARY:
      elab_d0_collect_expr_refs(vlog_left(v), cmod, list, dst);
      elab_d0_collect_expr_refs(vlog_right(v), cmod, list, dst);
      return;
   case V_UNARY:
      elab_d0_collect_expr_refs(vlog_value(v), cmod, list, dst);
      return;
   case V_BIT_SELECT:
      elab_d0_collect_expr_refs(vlog_value(v), cmod, list, dst);
      for (unsigned i = 0; i < vlog_params(v); i++)
         elab_d0_collect_expr_refs(vlog_param(v, i), cmod, list, dst);
      return;
   case V_PART_SELECT:
      elab_d0_collect_expr_refs(vlog_value(v), cmod, list, dst);
      elab_d0_collect_expr_refs(vlog_left(v), cmod, list, dst);
      elab_d0_collect_expr_refs(vlog_right(v), cmod, list, dst);
      return;
   case V_CONCAT:
      for (unsigned i = 0; i < vlog_params(v); i++)
         elab_d0_collect_expr_refs(vlog_param(v, i), cmod, list, dst);
      return;
   default:
      {
         elab_ident_list_t tmp = AINIT;
         elab_path_collect_nets(v, &tmp);
         for (unsigned i = 0; i < tmp.count; i++)
            hset_insert(dst, tmp.items[i]);
         ACLEAR(tmp);
      }
      return;
   }
}

static bool elab_d0_always_is_edge_ff(vlog_node_t s, hset_t *triggers)
{
   if (vlog_stmts(s) != 1)
      return false;
   vlog_node_t t = vlog_stmt(s, 0);
   if (vlog_kind(t) != V_TIMING)
      return false;
   vlog_node_t ec = vlog_value(t);
   if (vlog_kind(ec) != V_EVENT_CONTROL || vlog_params(ec) == 0)
      return false;

   for (unsigned i = 0; i < vlog_params(ec); i++) {
      vlog_node_t ev = vlog_param(ec, i);
      if (vlog_kind(ev) != V_EVENT)
         return false;
      const v_event_kind_t ek = vlog_subkind(ev);
      if (ek != V_EVENT_POSEDGE && ek != V_EVENT_NEGEDGE)
         return false;
   }

   for (unsigned i = 0; i < vlog_params(ec); i++) {
      vlog_node_t ev = vlog_param(ec, i);
      elab_ident_list_t tmp = AINIT;
      elab_path_collect_nets(vlog_value(ev), &tmp);
      for (unsigned k = 0; k < tmp.count; k++)
         hset_insert(triggers, tmp.items[k]);
      ACLEAR(tmp);
   }
   return true;
}

static bool elab_d0_out_support(vlog_node_t cmod, vlog_node_t list,
                                ident_t out_name, uint64_t *sup_mask_out)
{
   const int nports = vlog_ports(cmod);
   if (nports > 64)
      return false;

   hset_t *needed = hset_new(32);
   hset_insert(needed, out_name);

   bool changed = true;
   int guard = 0;
   while (changed && guard++ < 32) {
      changed = false;

      // V_NET_DECL initializers
      const int ndecls = vlog_decls(cmod);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t d = vlog_decl(cmod, i);
         if (vlog_kind(d) != V_NET_DECL || !vlog_has_value(d))
            continue;
         if (!hset_contains(needed, vlog_ident(d)))
            continue;
         hset_t *refs = hset_new(8);
         elab_d0_collect_expr_refs(vlog_value(d), cmod, list, refs);
         const void *key;
         for (hash_iter_t it = HASH_BEGIN; hset_iter(refs, &it, &key); ) {
            if (!hset_contains(needed, key)) {
               hset_insert(needed, key);
               changed = true;
            }
         }
         hset_free(refs);
      }

      const int nstmts = vlog_stmts(cmod);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(cmod, i);
         const vlog_kind_t k = vlog_kind(s);
         if (k == V_ASSIGN) {
            elab_ident_list_t lhs = AINIT;
            elab_path_collect_nets(vlog_target(s), &lhs);
            bool hit = false;
            for (unsigned j = 0; j < lhs.count; j++) {
               if (hset_contains(needed, lhs.items[j])) {
                  hit = true;
                  break;
               }
            }
            ACLEAR(lhs);
            if (!hit)
               continue;
            hset_t *refs = hset_new(8);
            elab_d0_collect_expr_refs(vlog_value(s), cmod, list, refs);
            const void *key;
            for (hash_iter_t it = HASH_BEGIN; hset_iter(refs, &it, &key); ) {
               if (!hset_contains(needed, key)) {
                  hset_insert(needed, key);
                  changed = true;
               }
            }
            hset_free(refs);
         }
         else if (k == V_GATE_INST) {
            if (!vlog_has_target(s))
               continue;
            elab_ident_list_t lhs = AINIT;
            elab_path_collect_nets(vlog_target(s), &lhs);
            bool hit = false;
            for (unsigned j = 0; j < lhs.count; j++) {
               if (hset_contains(needed, lhs.items[j])) {
                  hit = true;
                  break;
               }
            }
            ACLEAR(lhs);
            if (!hit)
               continue;
            for (unsigned p = 0; p < vlog_params(s); p++) {
               elab_ident_list_t rhs = AINIT;
               elab_path_collect_nets(vlog_param(s, p), &rhs);
               for (unsigned j = 0; j < rhs.count; j++) {
                  if (!hset_contains(needed, rhs.items[j])) {
                     hset_insert(needed, rhs.items[j]);
                     changed = true;
                  }
               }
               ACLEAR(rhs);
            }
         }
         else if (k == V_ALWAYS) {
            elab_ident_list_t all = AINIT;
            elab_path_collect_nets(s, &all);
            bool hit = false;
            for (unsigned j = 0; j < all.count; j++) {
               if (hset_contains(needed, all.items[j])) {
                  hit = true;
                  break;
               }
            }
            if (!hit) {
               ACLEAR(all);
               continue;
            }
            hset_t *trigs = hset_new(8);
            if (elab_d0_always_is_edge_ff(s, trigs)) {
               const void *key;
               for (hash_iter_t it = HASH_BEGIN; hset_iter(trigs, &it, &key); ) {
                  if (!hset_contains(needed, key)) {
                     hset_insert(needed, key);
                     changed = true;
                  }
               }
            }
            else {
               for (unsigned j = 0; j < all.count; j++) {
                  if (!hset_contains(needed, all.items[j])) {
                     hset_insert(needed, all.items[j]);
                     changed = true;
                  }
               }
            }
            hset_free(trigs);
            ACLEAR(all);
         }
         else if (k == V_INST_LIST) {
            const int ni = vlog_stmts(s);
            for (int j = 0; j < ni; j++) {
               vlog_node_t ci = vlog_stmt(s, j);
               if (vlog_kind(ci) != V_MOD_INST)
                  continue;
               elab_ident_list_t all = AINIT;
               for (unsigned p = 0; p < vlog_params(ci); p++) {
                  vlog_node_t pc = vlog_param(ci, p);
                  if (vlog_kind(pc) == V_PORT_CONN && vlog_has_value(pc))
                     elab_path_collect_nets(vlog_value(pc), &all);
               }
               bool hit = false;
               for (unsigned m = 0; m < all.count; m++) {
                  if (hset_contains(needed, all.items[m])) {
                     hit = true;
                     break;
                  }
               }
               if (hit) {
                  for (unsigned m = 0; m < all.count; m++) {
                     if (!hset_contains(needed, all.items[m])) {
                        hset_insert(needed, all.items[m]);
                        changed = true;
                     }
                  }
               }
               ACLEAR(all);
            }
         }
      }
   }

   uint64_t mask = 0;
   for (int p = 0; p < nports; p++) {
      vlog_node_t pr = vlog_port(cmod, p);
      if (!vlog_has_ref(pr))
         continue;
      vlog_node_t pd = vlog_ref(pr);
      if (vlog_kind(pd) == V_PORT_DECL && vlog_subkind(pd) == V_PORT_INPUT
          && hset_contains(needed, vlog_ident(pd)))
         mask |= UINT64_C(1) << p;
   }

   hset_free(needed);
   *sup_mask_out = mask;
   return true;
}

static bool elab_sdf_net_port_all_pos(const sdf_inst_t *sdf, int port_idx)
{
   if (sdf == NULL)
      return false;

   int64_t vals[SDF_NVALS] = { 0 };
   bool any = false;
   for (unsigned i = 0; i < sdf->nrecs; i++) {
      const sdf_rec_t *r = &(sdf->recs[i]);
      if (r->kind != SDF_R_NET || r->target != port_idx)
         continue;
      if (r->dst_bit >= 0)
         return false;
      any = true;
      for (int t = 0; t < SDF_NVALS; t++) {
         if (!(r->present & (1u << t)))
            continue;
         int64_t v = sdf->vals[r->vals + t];
         if (r->flags & SDF_RF_INCREMENT)
            vals[t] = MAX(INT64_C(0), vals[t] + v);
         else
            vals[t] = MAX(INT64_C(0), v);
      }
   }
   if (!any)
      return false;
   for (int t = 0; t < SDF_NVALS; t++) {
      if (vals[t] <= 0)
         return false;
   }
   return true;
}

static bool elab_d0_path_all_pos(vlog_node_t p, int path_ord, int out_port_idx,
                                 const sdf_inst_t *sdf)
{
   const bool ast_pos = vlog_path_all_positive(p);
   if (sdf == NULL)
      return ast_pos;

   bool touched = false;
   int64_t vals[SDF_NVALS];
   for (int t = 0; t < SDF_NVALS; t++)
      vals[t] = ast_pos ? 1 : 0;

   for (unsigned i = 0; i < sdf->nrecs; i++) {
      const sdf_rec_t *r = &(sdf->recs[i]);
      if (r->kind == SDF_R_IOPATH && r->target == path_ord) {
         touched = true;
         for (int t = 0; t < SDF_NVALS; t++) {
            if (!(r->present & (1u << t)))
               continue;
            int64_t v = sdf->vals[r->vals + t];
            if (r->flags & SDF_RF_INCREMENT)
               vals[t] = MAX(INT64_C(0), vals[t] + v);
            else
               vals[t] = MAX(INT64_C(0), v);
         }
      }
      else if (r->kind == SDF_R_DEVICE
               && (r->target == -1 || r->target == out_port_idx)) {
         touched = true;
         for (int t = 0; t < SDF_NVALS; t++) {
            if (!(r->present & (1u << t)))
               continue;
            int64_t v = sdf->vals[r->vals + t];
            if (r->flags & SDF_RF_INCREMENT)
               vals[t] = MAX(INT64_C(0), vals[t] + v);
            else
               vals[t] = MAX(INT64_C(0), v);
         }
      }
   }

   if (!touched)
      return ast_pos;

   for (int t = 0; t < SDF_NVALS; t++) {
      if (vals[t] <= 0)
         return false;
   }
   return true;
}

static bool elab_d0_inst_out_ok(vlog_node_t cmod, vlog_node_t list,
                                int out_port_idx, ident_t out_name,
                                uint64_t conn_dyn_mask,
                                const sdf_inst_t *sdf)
{
   const elab_mod_d0_info_t *info = elab_get_mod_d0_info(cmod);
   if (info->has_dist_delay || !info->has_paths || info->unsafe)
      return false;

   uint64_t sup_mask = 0;
   if (!elab_d0_out_support(cmod, list, out_name, &sup_mask))
      return false;

   const uint64_t need_mask = sup_mask & conn_dyn_mask;
   if (need_mask == 0)
      return true;

   const int nports = vlog_ports(cmod);
   uint64_t covered_uncond = 0;
   uint64_t bad_mask = 0;
   int path_ord = 0;

   const int nstmts = vlog_stmts(cmod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(cmod, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;
      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) != V_PATH || (vlog_subkind(p) & V_PATH_PULSE))
            continue;

         const int cur_ord = path_ord++;

         bool hits_out = false;
         const int nout = vlog_decls(p);
         for (int k = 0; k < nout; k++) {
            vlog_node_t root = elab_path_root(vlog_decl(p, k));
            if (vlog_has_ident(root) && vlog_ident(root) == out_name) {
               hits_out = true;
               break;
            }
         }
         if (!hits_out)
            continue;

         const bool pos = elab_d0_path_all_pos(p, cur_ord, out_port_idx, sdf);
         const bool uncond = !vlog_has_value(p)
            || !!(vlog_subkind(p) & V_PATH_IFNONE);

         const int nin = vlog_params(p);
         for (int k = 0; k < nin; k++) {
            vlog_node_t root = elab_path_root(vlog_param(p, k));
            if (!vlog_has_ident(root))
               continue;
            ident_t sname = vlog_ident(root);
            for (int pp = 0; pp < nports && pp < 64; pp++) {
               vlog_node_t pr = vlog_port(cmod, pp);
               if (vlog_has_ref(pr) && vlog_ident(vlog_ref(pr)) == sname) {
                  const uint64_t bit = UINT64_C(1) << pp;
                  if (!pos)
                     bad_mask |= bit;
                  else if (uncond)
                     covered_uncond |= bit;
                  break;
               }
            }
         }
      }
   }

   // Every connected dynamic input in structural support of out_name must be
   // covered by an all-positive unconditional/ifnone path and have no 0-delay
   // active path.
   if ((need_mask & bad_mask) != 0)
      return false;
   return (need_mask & covered_uncond) == need_mask;
}

static bool elab_expr_is_const_or_d0(vlog_node_t v, hset_t *d0_nets)
{
   if (v == NULL)
      return true;
   switch (vlog_kind(v)) {
   case V_NUMBER:
   case V_REAL:
   case V_STRING:
      return true;
   case V_REF:
      if (!vlog_has_ident(v))
         return false;
      if (vlog_has_ref(v)) {
         const vlog_kind_t rk = vlog_kind(vlog_ref(v));
         if (rk == V_PARAM_DECL || rk == V_LOCALPARAM)
            return true;
      }
      return d0_nets != NULL && hset_contains(d0_nets, vlog_ident(v));
   case V_BIT_SELECT:
   case V_PART_SELECT:
      return elab_expr_is_const_or_d0(vlog_value(v), d0_nets);
   default:
      return false;
   }
}

static hset_t *elab_compute_d0_nets(vlog_node_t body, const elab_ctx_t *ctx)
{
   if (vlog_kind(body) != V_INST_BODY || opt_get_int(OPT_NO_SPECIFY))
      return NULL;

   // Count drivers per net name in body and identify constant-driven nets
   hash_t *drv_cnt = hash_new(64);
   hset_t *const_nets = hset_new(32);

   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t pr = vlog_port(body, i);
      if (!vlog_has_ref(pr))
         continue;
      vlog_node_t pd = vlog_ref(pr);
      if (vlog_kind(pd) != V_PORT_DECL)
         continue;
      const int add = vlog_subkind(pd) == V_PORT_INPUT ? 1
         : (vlog_subkind(pd) == V_PORT_INOUT ? 2 : 0);
      if (add > 0) {
         ident_t nm = vlog_ident(pd);
         uintptr_t c = (uintptr_t)hash_get(drv_cnt, nm);
         hash_put(drv_cnt, nm, (void *)(c + add));
      }
   }

   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) == V_NET_DECL && vlog_has_value(d)) {
         ident_t nm = vlog_ident(d);
         uintptr_t c = (uintptr_t)hash_get(drv_cnt, nm);
         hash_put(drv_cnt, nm, (void *)(c + 1));
         if (!vlog_has_delay(d)) {
            elab_ident_list_t rhs = AINIT;
            elab_path_collect_nets(vlog_value(d), &rhs);
            if (rhs.count == 0)
               hset_insert(const_nets, nm);
            ACLEAR(rhs);
         }
      }
   }

   typedef struct {
      vlog_node_t list;
      vlog_node_t cmod;
   } d0_list_t;
   A(d0_list_t) inst_lists = AINIT;

   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      const vlog_kind_t k = vlog_kind(s);
      if (k == V_ASSIGN) {
         elab_ident_list_t lhs = AINIT;
         elab_path_collect_nets(vlog_target(s), &lhs);
         for (unsigned j = 0; j < lhs.count; j++) {
            uintptr_t c = (uintptr_t)hash_get(drv_cnt, lhs.items[j]);
            hash_put(drv_cnt, lhs.items[j], (void *)(c + 1));
         }
         if (!vlog_has_delay(s) && lhs.count == 1
             && vlog_kind(vlog_target(s)) == V_REF) {
            elab_ident_list_t rhs = AINIT;
            elab_path_collect_nets(vlog_value(s), &rhs);
            if (rhs.count == 0)
               hset_insert(const_nets, lhs.items[0]);
            ACLEAR(rhs);
         }
         ACLEAR(lhs);
      }
      else if (k == V_ALWAYS || k == V_INITIAL || k == V_GATE_INST
               || k == V_FORCE) {
         elab_ident_list_t refs = AINIT;
         elab_path_collect_nets(s, &refs);
         for (unsigned j = 0; j < refs.count; j++) {
            uintptr_t c = (uintptr_t)hash_get(drv_cnt, refs.items[j]);
            hash_put(drv_cnt, refs.items[j], (void *)(c + 2));
         }
         ACLEAR(refs);
      }
      else if (k == V_INST_LIST) {
         ident_t qual;
         object_t *obj = elab_find_instance_unit(s, ctx, &qual);
         vlog_node_t cm = obj != NULL ? vlog_from_object(obj) : NULL;
         if (cm != NULL
             && (vlog_kind(cm) == V_MODULE || vlog_kind(cm) == V_PRIMITIVE)) {
            d0_list_t item = { .list = s, .cmod = cm };
            APUSH(inst_lists, item);
            const bool is_udp = vlog_kind(cm) == V_PRIMITIVE;
            const int cm_nports = vlog_ports(cm);
            const int ni = vlog_stmts(s);
            for (int j = 0; j < ni; j++) {
               vlog_node_t u = vlog_stmt(s, j);
               if (vlog_kind(u) != V_MOD_INST)
                  continue;
               bool seen_named = false;
               for (unsigned p = 0; p < vlog_params(u); p++) {
                  vlog_node_t pc = vlog_param(u, p);
                  if (vlog_kind(pc) != V_PORT_CONN)
                     continue;
                  if (vlog_has_ident(pc))
                     seen_named = true;
                  if (!vlog_has_value(pc))
                     continue;
                  bool is_out = false, is_inout = false;
                  if (is_udp && !seen_named)
                     is_out = (p == 0);
                  else {
                     vlog_node_t pd = NULL;
                     if (vlog_has_ident(pc)) {
                        ident_t cn = vlog_ident(pc);
                        for (int m = 0; m < cm_nports; m++) {
                           vlog_node_t pr = vlog_port(cm, m);
                           if (vlog_has_ref(pr) && vlog_ident(vlog_ref(pr)) == cn) {
                              pd = vlog_ref(pr);
                              break;
                           }
                        }
                     }
                     else if (!seen_named && (int)p < cm_nports) {
                        vlog_node_t pr = vlog_port(cm, p);
                        if (vlog_has_ref(pr))
                           pd = vlog_ref(pr);
                     }
                     if (pd != NULL && vlog_kind(pd) == V_PORT_DECL) {
                        is_out = (vlog_subkind(pd) == V_PORT_OUTPUT);
                        is_inout = (vlog_subkind(pd) == V_PORT_INOUT);
                     }
                     else
                        is_inout = true;
                  }
                  if (is_out || is_inout) {
                     elab_ident_list_t refs = AINIT;
                     elab_path_collect_nets(vlog_value(pc), &refs);
                     const uintptr_t add = (is_inout || vlog_kind(vlog_value(pc)) != V_REF) ? 2 : 1;
                     for (unsigned r = 0; r < refs.count; r++) {
                        uintptr_t c = (uintptr_t)hash_get(drv_cnt, refs.items[r]);
                        hash_put(drv_cnt, refs.items[r], (void *)(c + add));
                     }
                     ACLEAR(refs);
                  }
               }
            }
         }
      }
   }

   hset_t *d0 = hset_new(64);

   // 1. Constant single-driver nets
   {
      const void *key;
      for (hash_iter_t it = HASH_BEGIN; hset_iter(const_nets, &it, &key); ) {
         if ((uintptr_t)hash_get(drv_cnt, key) == 1)
            hset_insert(d0, key);
      }
   }

   // 2. Parent's own D0 input ports
   const uint64_t parent_d0 = vlog_island_get_d0_mask(body);
   for (int i = 0; i < nports && i < 64; i++) {
      if (!(parent_d0 & (UINT64_C(1) << i)))
         continue;
      vlog_node_t pr = vlog_port(body, i);
      if (!vlog_has_ref(pr))
         continue;
      vlog_node_t pd = vlog_ref(pr);
      if (vlog_kind(pd) == V_PORT_DECL && vlog_subkind(pd) == V_PORT_INPUT
          && (uintptr_t)hash_get(drv_cnt, vlog_ident(pd)) == 1)
         hset_insert(d0, vlog_ident(pd));
   }

   // 3. Single-driver child outputs with positive-delay PATH stages
   for (unsigned li = 0; li < inst_lists.count; li++) {
      vlog_node_t list = inst_lists.items[li].list;
      vlog_node_t cm = inst_lists.items[li].cmod;
      if (vlog_kind(cm) != V_MODULE)
         continue;
      const elab_mod_d0_info_t *info = elab_get_mod_d0_info(cm);
      if (info->has_dist_delay || !info->has_paths || info->unsafe)
         continue;

      const int cm_nports = vlog_ports(cm);
      if (cm_nports > 64)
         continue;

      const int ni = vlog_stmts(list);
      for (int j = 0; j < ni; j++) {
         vlog_node_t u = vlog_stmt(list, j);
         if (vlog_kind(u) != V_MOD_INST || !vlog_has_ident(u)
             || vlog_ranges(u) > 0)
            continue;

         const sdf_inst_t *sdf = NULL;
         if (ctx->sdf != NULL) {
            ident_t udotted = sdf_path_append(elab_ctx_sdf_dotted(ctx),
                                              vlog_ident(u));
            sdf = elab_sdf_query(ctx->sdf, udotted, cm, cm);
         }

         // Build connected dynamic input mask for u
         uint64_t conn_dyn = 0;
         bool seen_named = false;
         for (unsigned p = 0; p < vlog_params(u); p++) {
            vlog_node_t pc = vlog_param(u, p);
            if (vlog_kind(pc) != V_PORT_CONN)
               continue;
            if (vlog_has_ident(pc))
               seen_named = true;
            if (!vlog_has_value(pc))
               continue;
            int pidx = -1;
            vlog_node_t pd = NULL;
            if (vlog_has_ident(pc)) {
               ident_t cn = vlog_ident(pc);
               for (int m = 0; m < cm_nports; m++) {
                  vlog_node_t pr = vlog_port(cm, m);
                  if (vlog_has_ref(pr) && vlog_ident(vlog_ref(pr)) == cn) {
                     pidx = m;
                     pd = vlog_ref(pr);
                     break;
                  }
               }
            }
            else if (!seen_named && (int)p < cm_nports) {
               pidx = (int)p;
               vlog_node_t pr = vlog_port(cm, pidx);
               if (vlog_has_ref(pr))
                  pd = vlog_ref(pr);
            }
            if (pd != NULL && vlog_kind(pd) == V_PORT_DECL
                && vlog_subkind(pd) == V_PORT_INPUT
                && !elab_expr_is_const_or_d0(vlog_value(pc), const_nets))
               conn_dyn |= UINT64_C(1) << pidx;
         }

         // Check each connected output port of u
         seen_named = false;
         for (unsigned p = 0; p < vlog_params(u); p++) {
            vlog_node_t pc = vlog_param(u, p);
            if (vlog_kind(pc) != V_PORT_CONN)
               continue;
            if (vlog_has_ident(pc))
               seen_named = true;
            if (!vlog_has_value(pc) || vlog_kind(vlog_value(pc)) != V_REF
                || !vlog_has_ident(vlog_value(pc)))
               continue;
            int pidx = -1;
            vlog_node_t pd = NULL;
            if (vlog_has_ident(pc)) {
               ident_t cn = vlog_ident(pc);
               for (int m = 0; m < cm_nports; m++) {
                  vlog_node_t pr = vlog_port(cm, m);
                  if (vlog_has_ref(pr) && vlog_ident(vlog_ref(pr)) == cn) {
                     pidx = m;
                     pd = vlog_ref(pr);
                     break;
                  }
               }
            }
            else if (!seen_named && (int)p < cm_nports) {
               pidx = (int)p;
               vlog_node_t pr = vlog_port(cm, pidx);
               if (vlog_has_ref(pr))
                  pd = vlog_ref(pr);
            }
            if (pd == NULL || vlog_kind(pd) != V_PORT_DECL
                || vlog_subkind(pd) != V_PORT_OUTPUT)
               continue;

            ident_t dst_net = vlog_ident(vlog_value(pc));
            if ((uintptr_t)hash_get(drv_cnt, dst_net) != 1)
               continue;

            if (elab_d0_inst_out_ok(cm, list, pidx, vlog_ident(pd),
                                    conn_dyn, sdf))
               hset_insert(d0, dst_net);
         }
      }
   }

   ACLEAR(inst_lists);
   hset_free(const_nets);
   hash_free(drv_cnt);
   return d0;
}

static uint64_t elab_compute_inst_d0_mask(vlog_node_t mod, vlog_node_t inst,
                                          ident_t dotted, const elab_ctx_t *ctx)
{
   if (inst == NULL || opt_get_int(OPT_NO_SPECIFY))
      return 0;
   const bool is_udp = vlog_kind(mod) == V_PRIMITIVE;
   if (!is_udp && vlog_kind(mod) != V_MODULE)
      return 0;

   // Only compute D0 masks for path-bearing / path-comb modules
   const intptr_t pmask = elab_path_levels != NULL && vlog_has_ident2(mod)
      ? (intptr_t)hash_get(elab_path_levels, vlog_ident2(mod)) : 0;
   const bool has_any_path = !is_udp && elab_module_has_any_path(mod);
   if (pmask == 0 && !(ctx->sdf != NULL && has_any_path))
      return 0;

   const int nports = vlog_ports(mod);
   if (nports <= 0 || nports > 64)
      return 0;

   const sdf_inst_t *sdf = (ctx->sdf != NULL && !is_udp)
      ? elab_sdf_query(ctx->sdf, dotted, mod, mod) : NULL;

   uint64_t connected = 0;
   uint64_t d0_mask = 0;

   bool seen_named = false;
   for (unsigned p = 0; p < vlog_params(inst); p++) {
      vlog_node_t pc = vlog_param(inst, p);
      if (vlog_kind(pc) != V_PORT_CONN)
         continue;
      if (vlog_has_ident(pc))
         seen_named = true;

      int pidx = -1;
      bool is_in = false;
      bool is_strict_in = false;
      if (is_udp && !seen_named) {
         if ((int)p < nports) {
            pidx = (int)p;
            is_in = (pidx > 0);
            is_strict_in = (pidx > 0);
         }
      }
      else if (vlog_has_ident(pc)) {
         ident_t cn = vlog_ident(pc);
         for (int m = 0; m < nports; m++) {
            vlog_node_t pr = vlog_port(mod, m);
            if (vlog_has_ref(pr) && vlog_ident(vlog_ref(pr)) == cn) {
               pidx = m;
               vlog_node_t pd = vlog_ref(pr);
               is_in = (vlog_kind(pd) == V_PORT_DECL
                        && (vlog_subkind(pd) == V_PORT_INPUT
                            || vlog_subkind(pd) == V_PORT_INOUT));
               is_strict_in = (vlog_kind(pd) == V_PORT_DECL
                               && vlog_subkind(pd) == V_PORT_INPUT);
               break;
            }
         }
      }
      else if (!seen_named && (int)p < nports) {
         pidx = (int)p;
         vlog_node_t pr = vlog_port(mod, pidx);
         if (vlog_has_ref(pr)) {
            vlog_node_t pd = vlog_ref(pr);
            is_in = (vlog_kind(pd) == V_PORT_DECL
                     && (vlog_subkind(pd) == V_PORT_INPUT
                         || vlog_subkind(pd) == V_PORT_INOUT));
            is_strict_in = (vlog_kind(pd) == V_PORT_DECL
                            && vlog_subkind(pd) == V_PORT_INPUT);
         }
      }

      if (pidx < 0 || !is_in)
         continue;

      connected |= UINT64_C(1) << pidx;

      if (!vlog_has_value(pc)
          || elab_expr_is_const_or_d0(vlog_value(pc), ctx->d0_nets)
          || (is_strict_in && elab_sdf_net_port_all_pos(sdf, pidx)))
         d0_mask |= UINT64_C(1) << pidx;
   }

   // Unconnected input ports float at constant z after time 0 -> D0
   for (int p = 0; p < nports; p++) {
      if (connected & (UINT64_C(1) << p))
         continue;
      if (is_udp) {
         if (p > 0)
            d0_mask |= UINT64_C(1) << p;
      }
      else {
         vlog_node_t pr = vlog_port(mod, p);
         if (vlog_has_ref(pr) && vlog_kind(vlog_ref(pr)) == V_PORT_DECL
             && vlog_subkind(vlog_ref(pr)) == V_PORT_INPUT)
            d0_mask |= UINT64_C(1) << p;
      }
   }

   return d0_mask;
}

static vlog_node_t elab_find_unit_subr(ident_t unit_prefix, ident_t name);

static void elab_real_upward_cb(vlog_node_t v, void *ctx)
{
   bool *real = ctx;
   if (*real || vlog_kind(v) != V_HIER_REF || !vlog_has_value(v))
      return;

   vlog_node_t mr = vlog_value(v);
   if (vlog_kind(mr) != V_MOD_REF || vlog_has_ref(mr)
       || !ident_starts_with(vlog_ident(mr), ident_new("$upward:")))
      return;

   // A name found in the compilation unit binds to the same declaration
   // for every instance
   ident_t unit_prefix = ident_new(istr(vlog_ident(mr)) + 8);
   if (elab_find_unit_subr(unit_prefix, vlog_ident(v)) == NULL)
      *real = true;
}

static bool elab_has_real_upward_call(vlog_node_t mod, mod_cache_t *mc)
{
   // The parser cannot tell a call of a subroutine of the compilation
   // unit from one of an enclosing instance, so only the second kind
   // prevents the instances sharing a body
   if (!mc->upward_checked) {
      bool real = false;
      vlog_visit(mod, elab_real_upward_cb, &real);
      mc->upward_real = real;
      mc->upward_checked = true;
   }

   return mc->upward_real;
}

static bool elab_inside_interface(const elab_ctx_t *ctx)
{
   for (const elab_ctx_t *c = ctx; c != NULL; c = c->parent) {
      if (c->out == NULL || tree_decls(c->out) == 0)
         continue;
      tree_t h = tree_decl(c->out, 0);
      if (tree_kind(h) != T_HIER || !tree_has_ref(h)
          || tree_kind(tree_ref(h)) != T_VERILOG)
         return false;
      vlog_node_t body = tree_vlog(tree_ref(h));
      if (vlog_flags(body) & VLOG_F_GEN_BODY)
         continue;
      return !!(vlog_flags(body) & VLOG_F_INTERFACE);
   }
   return false;
}

static hash_t *elab_skip_lower_cache = NULL;

static void elab_skip_lower_sdf_cb(vlog_node_t v, void *arg)
{
   bool *bad = arg;
   if (vlog_kind(v) == V_SYS_TCALL && vlog_has_ident(v)
       && vlog_ident(v) == ident_new("$sdf_annotate"))
      *bad = true;
}

static bool elab_vlog_can_skip_lower(vlog_node_t mod, vlog_node_t body,
                                     tree_t entity, tree_t comp,
                                     const elab_ctx_t *ctx)
{
   if (entity != NULL || comp != NULL)
      return false;
   if (!elab_sv_only_mode
       || (ctx->stats != NULL && ctx->stats->vhdl_procs > 0))
      return false;
   if (mod == NULL || vlog_kind(mod) != V_MODULE)
      return false;
   if (body == NULL || vlog_kind(body) != V_INST_BODY)
      return false;
   if (vlog_flags(mod) & (VLOG_F_INTERFACE | VLOG_F_CHECKER | VLOG_F_BLACKBOX))
      return false;
   if (vlog_flags(body) & (VLOG_F_INTERFACE | VLOG_F_CHECKER | VLOG_F_BLACKBOX
                           | VLOG_F_SDF_TCHECK | VLOG_F_PARAM_SHARED
                           | VLOG_F_GEN_SHARED))
      return false;
   if (elab_skip_lower_cache == NULL)
      elab_skip_lower_cache = hash_new(64);
   void *cached = hash_get(elab_skip_lower_cache, body);
   if (cached != NULL)
      return cached == (void *)1;

   bool bad = false;
   if (vlog_module_runtime_params(mod) != 0)
      bad = true;
   const int ndecls = vlog_decls(body);
   for (int d = 0; !bad && d < ndecls; d++) {
      vlog_node_t dcl = vlog_decl(body, d);
      const vlog_kind_t dk = vlog_kind(dcl);
      if (dk == V_IFACE_PORT
          || ((dk == V_NET_DECL || dk == V_VAR_DECL || dk == V_PORT_DECL)
              && vlog_nettype_of(dcl) != NULL))
         bad = true;
   }
   const int nports = vlog_ports(body);
   for (int i = 0; !bad && i < nports; i++) {
      vlog_node_t pr = vlog_port(body, i);
      vlog_node_t p = (vlog_kind(pr) == V_REF && vlog_has_ref(pr))
         ? vlog_ref(pr) : pr;
      if (p != NULL && vlog_kind(p) == V_PORT_DECL
          && (vlog_subkind(p) == V_PORT_INOUT
              || vlog_nettype_of(p) != NULL))
         bad = true;
   }
   const int nstmts = vlog_stmts(body);
   for (int i = 0; !bad && i < nstmts; i++) {
      vlog_node_t st = vlog_stmt(body, i);
      switch (vlog_kind(st)) {
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_GEN_BLOCK:
      case V_INST_LIST:
         bad = true;
         break;
      case V_GATE_INST:
         switch (vlog_subkind(st)) {
         case V_GATE_TRAN:
         case V_GATE_TRANIF0:
         case V_GATE_TRANIF1:
         case V_GATE_RTRAN:
         case V_GATE_RTRANIF0:
         case V_GATE_RTRANIF1:
         case V_GATE_ALIAS:
            bad = true;
            break;
         default:
            break;
         }
         break;
      default:
         break;
      }
      if (!bad)
         vlog_visit_only(st, elab_skip_lower_sdf_cb, &bad, V_SYS_TCALL);
   }
   hash_put(elab_skip_lower_cache, body, (void *)(uintptr_t)(bad ? 2 : 1));
   return !bad;
}

static lib_t elab_vlog_mod_lib(vlog_node_t mod, lib_t fallback)
{
   if (mod != NULL && vlog_has_ident(mod)) {
      ident_t libname = ident_until(vlog_ident(mod), '.');
      if (libname != NULL) {
         lib_t lib = lib_find(libname);
         if (lib != NULL)
            return lib;
      }
   }
   return fallback;
}

static void elab_verilog_module(tree_t comp, ident_t label, vlog_node_t mod,
                                vlog_node_t list, vlog_node_t inst,
                                tree_t entity, const elab_ctx_t *ctx)
{
   if (elab_inside_interface(ctx)
       && (vlog_kind(mod) == V_PRIMITIVE
           || (vlog_kind(mod) == V_MODULE
               && !(vlog_flags(mod) & (VLOG_F_INTERFACE | VLOG_F_CHECKER))))) {
      error_at(vlog_loc(inst ?: list), "cannot instantiate %s %pQ inside an "
               "interface",
               vlog_kind(mod) == V_PRIMITIVE ? "primitive" : "module",
               vlog_ident(mod));
      return;
   }

   list = elab_resolve_param_hrefs(list, ctx);

   if (opt_get_int(OPT_LINT))
      vlog_lint_design(mod);

   elab_defparam_t *down = NULL;
   unsigned ndown = 0;
   if (ctx->ndefparams > 0) {
      down = pool_malloc(ctx->pool, ctx->ndefparams * sizeof(elab_defparam_t));
      list = elab_apply_defparams(list, mod, label, ctx, down, &ndown);
   }
   list = elab_apply_local_defparams(list, mod);

   ident_t ndotted = ident_prefix(ctx->dotted, label, '.');
   ident_t nsdf = sdf_path_append(elab_ctx_sdf_dotted(ctx), label);

   elab_ctx_t new_ctx = {
      .dotted     = ndotted,
      .sdf_dotted = nsdf,
      .cfg_path   = ctx->cfg_path != NULL
         ? ident_prefix(ctx->cfg_path, label, '.') : label,
   };
   elab_inherit_context(&new_ctx, ctx);
   if (entity == NULL
       && !(vlog_kind(mod) == V_MODULE && (vlog_flags(mod) & VLOG_F_BLACKBOX)))
      new_ctx.library = elab_vlog_mod_lib(mod, new_ctx.library);
   new_ctx.d0_nets = NULL;

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, label);
   tree_set_loc(b, inst != NULL ? vlog_loc(inst) : tree_loc(ctx->out));

   tree_add_stmt(ctx->out, b);
   new_ctx.out = b;

   hash_put(ctx->block_parents, b, ctx->out);

   if (entity != NULL) {
      // The shim has no coverage of its own, the VHDL architecture inside
      // it is counted at the place of the instance
      new_ctx.shim = true;
      new_ctx.cscope = COVER_NULL_OBJ;
   }
   else
      elab_cover_inst(&new_ctx, vlog_ident2(mod), CSCOPE_MODULE,
                      vlog_loc(mod));

   mod_cache_t *mc = elab_cached_module(vlog_to_object(mod), &new_ctx);
   mc->count++;
   ctx->stats->vlog_scopes++;

   // The members of the interface connected to a port may differ for
   // each instance so references to them cannot be shared
   bool has_iface_port = false;
   if (vlog_kind(mod) == V_MODULE) {
      const int ndecls = vlog_decls(mod);
      for (int i = 0; !has_iface_port && i < ndecls; i++)
         has_iface_port = vlog_kind(vlog_decl(mod, i)) == V_IFACE_PORT;
   }

   if (ctx->sdf != NULL && ctx->config == NULL
       && vlog_kind(mod) == V_MODULE
       && !opt_get_int(OPT_SDF_CLI)
       && (elab_path_seen == NULL || !hset_contains(elab_path_seen, mod))) {
      if (!elab_mod_has_sdf_annotate(mod, ctx))
         new_ctx.sdf = NULL;
   }

   if (ctx->config == NULL && !opt_get_int(OPT_NO_SPECIFY)
       && vlog_kind(mod) == V_MODULE) {
      if (new_ctx.sdf != NULL
          && (elab_path_seen == NULL || !hset_contains(elab_path_seen, mod)))
         elab_sdf_path_scan(mod, nsdf, &new_ctx, 0, NULL);
      elab_path_scan(mod, ctx, 0);
   }

   bool cover_made = false;
   // An instance clause of a configuration or an active non-default liblist
   // may bind the instances of this body to other modules than those of
   // another instance, which the island analysis of the body depends on
   bool own_body = ctx->config != NULL
      && (vlog_config_has_inst_rules(ctx->config, new_ctx.cfg_path)
          || (new_ctx.cfg_liblist != NULL
              && vlog_subkind(new_ctx.cfg_liblist) != V_CONFIG_DEFAULT));
   const bool has_ev_actuals = elab_has_event_actuals(mod, inst);
   const bool sel_bind = vlog_kind(mod) == V_MODULE
      && vlog_bind_is_selective(mod);
   // An upward subroutine call binds per instance to the nearest
   // enclosing scope declaring it (IEEE 1800-2017 23.8), so instances
   // cannot share a body
   const bool has_upward = (vlog_global_flags(mod) & VLOG_GF_UPWARD_CALL)
      && elab_has_real_upward_call(mod, mc);

   uint64_t rparam_a[64], rparam_b[64];
   bool rparam_ov[64];
   int n_rparams = 0;
   vlog_node_t lookup_list = list;
   bool use_rparams = false;

   if (vlog_kind(mod) == V_MODULE && comp == NULL && entity == NULL
       && !own_body && !has_iface_port && !has_ev_actuals && !sel_bind
       && !has_upward) {
      if (!mc->rparams_checked) {
         mc->rparam_mask = vlog_module_runtime_params(mod);
         mc->rparams_checked = true;
      }
      if (mc->rparam_mask != 0
          && elab_extract_runtime_params(mod, list, mc, rparam_a, rparam_b,
                                         rparam_ov, &n_rparams, &lookup_list)) {
         use_rparams = true;
         if (mc->shared_instances == NULL)
            mc->shared_instances = ghash_new(4, elab_hash_inst, elab_cmp_inst);
      }
   }

   uint64_t want_d0_mask = 0;
   if (!sel_bind && !own_body && !has_ev_actuals && !has_iface_port
       && !has_upward && comp == NULL && entity == NULL)
      want_d0_mask = elab_compute_inst_d0_mask(mod, inst,
                                               elab_ctx_sdf_dotted(&new_ctx),
                                               ctx);

   ghash_t *inst_cache = use_rparams ? mc->shared_instances : mc->instances;
   elab_instance_t *ei = ghash_get(inst_cache, lookup_list);
   elab_instance_t *const cache_head = ei;
   elab_instance_t *chain = NULL;

   if (sel_bind) {
      chain = cache_head;
      ei = NULL;   // The instance may have its own bound instances
   }
   else if (own_body)
      ei = NULL;
   else if (has_ev_actuals) {
      // Each event expression gives a different body
      chain = cache_head;
      ei = NULL;
   }
   else if (has_iface_port || has_upward) {
      chain = cache_head;
      ei = NULL;
   }
   else {
      // Match D0 input-port class (capped at ELAB_MAX_D0_CLASSES per specialization)
      if (ei != NULL && ei->d0_mask != want_d0_mask) {
         elab_instance_t *found = NULL;
         int n_d0 = 0;
         for (elab_instance_t *c = cache_head; c != NULL; c = c->chain) {
            if (c->d0_mask == want_d0_mask) {
               found = c;
               break;
            }
            if (c->d0_mask != 0)
               n_d0++;
         }
         if (found != NULL)
            ei = found;
         else if (want_d0_mask != 0 && n_d0 >= ELAB_MAX_D0_CLASSES) {
            want_d0_mask = 0;
            for (elab_instance_t *c = cache_head; c != NULL; c = c->chain) {
               if (c->d0_mask == 0) {
                  found = c;
                  break;
               }
            }
            if (found != NULL)
               ei = found;
            else {
               chain = cache_head;
               ei = NULL;
            }
         }
         else {
            chain = cache_head;
            ei = NULL;
         }
      }

      if (ei != NULL && ctx->sdf != NULL && !opt_get_int(OPT_NO_SPECIFY)
          && !opt_get_int(OPT_NO_TIMING_CHECKS)
          && vlog_kind(mod) == V_MODULE
          && !(vlog_flags(ei->body) & VLOG_F_SDF_TCHECK)
          && elab_module_has_any_tcheck(mod)) {
         const sdf_inst_t *sdf = elab_sdf_query(ctx->sdf,
                                                elab_ctx_sdf_dotted(&new_ctx),
                                                mod, ei->body);
         if (elab_sdf_has_tcheck(sdf)) {
            elab_instance_t *found_tc = NULL;
            for (elab_instance_t *c = cache_head; c != NULL; c = c->chain) {
               if (c->d0_mask == want_d0_mask
                   && (vlog_flags(c->body) & VLOG_F_SDF_TCHECK)) {
                  found_tc = c;
                  break;
               }
            }
            if (found_tc != NULL)
               ei = found_tc;
            else {
               chain = cache_head;
               ei = NULL;   // Replace cached body with an SDF-tcheck-enabled body
            }
         }
      }
   }

   if (!elab_can_clone_instance(ei, &new_ctx)) {
      if (!own_body && chain == NULL)
         chain = cache_head;
      ident_t id = ident_sprintf("%s#%d", istr(vlog_ident(mod)), mc->unique);

      const int base_errors = error_count();
      vlog_set_instance_scope(ndotted);
      vlog_set_instance_time(elab_vlog_time);
      vlog_node_t body = use_rparams
         ? vlog_new_instance_shared(mod, lookup_list, id, mc->rparam_mask)
         : vlog_new_instance(mod, list, id);
      bool folded = false;

      if (has_ev_actuals)
         elab_bind_event_formals(body, inst);

      // The layout of an interface depends on its parameters and a virtual
      // interface refers to it by the values of the parameters
      const bool is_iface = vlog_kind(mod) == V_MODULE
         && (vlog_flags(mod) & VLOG_F_INTERFACE);
      ident_t key = NULL;
      elab_instance_t *shared = NULL;
      if (is_iface && !has_upward) {
         vlog_fold(body, ctx->mir, ctx->jit);
         folded = true;

         if (error_count() == base_errors
             && (key = vlog_instance_key(mod, body)) != NULL) {
            id = ident_sprintf("%s#%s", istr(vlog_ident(mod)), istr(key));
            if ((shared = hash_get(ctx->iface_units, id)) == NULL) {
               body = vlog_new_instance(mod, list, id);
               folded = false;
            }
         }
         else
            key = NULL;
      }

      if (shared != NULL) {
         ghash_put(mc->instances, list, shared);
         ei = shared;
         goto have_instance;
      }

      ei = pool_calloc(ctx->pool, sizeof(elab_instance_t));
      ei->chain = chain;
      ei->body = body;
      ei->d0_mask = want_d0_mask;
      if (want_d0_mask != 0)
         vlog_island_set_d0_mask(body, want_d0_mask);
      elab_path_apply(body);
      if (ctx->sdf != NULL && !opt_get_int(OPT_NO_SPECIFY)
          && vlog_kind(mod) == V_MODULE) {
         const bool want_path = !(vlog_flags(body) & VLOG_F_PATH_ALL)
            && elab_module_has_any_path(mod);
         const bool want_tcheck = !opt_get_int(OPT_NO_TIMING_CHECKS)
            && !(vlog_flags(body) & VLOG_F_SDF_TCHECK)
            && elab_module_has_any_tcheck(mod);
         if (want_path || want_tcheck) {
            const sdf_inst_t *sdf =
               elab_sdf_query(ctx->sdf, elab_ctx_sdf_dotted(&new_ctx),
                              mod, body);
            if (want_path && elab_sdf_has_nonzero_path(sdf))
               vlog_set_flags(body, vlog_flags(body) | VLOG_F_PATH_ALL
                              | VLOG_F_SDF_PATH);
            if (want_tcheck && elab_sdf_has_tcheck(sdf))
               vlog_set_flags(body, vlog_flags(body) | VLOG_F_SDF_TCHECK);
         }
      }

      if (key != NULL)
         hash_put(ctx->iface_units, id, ei);

      if (is_iface && hash_get(ctx->iface_first, vlog_ident2(mod)) == NULL)
         hash_put(ctx->iface_first, vlog_ident2(mod), ei->body);

      ei->first = b;

      if (!folded)
         vlog_fold(ei->body, ctx->mir, ctx->jit);

      if (vlog_kind(mod) == V_MODULE
          && (vlog_global_flags(mod) & VLOG_GF_HIER_REF)) {
         // A parameter of an interface may give the size of a variable
         elab_port_body_t pb = { .inst = inst, .ctx = ctx };
         if (vlog_resolve_iface_params(ei->body, elab_early_port_body, &pb))
            vlog_fold(ei->body, ctx->mir, ctx->jit);
      }

      ei->wrap = tree_new(T_VERILOG);
      tree_set_loc(ei->wrap, vlog_loc(mod));
      tree_set_ident(ei->wrap, vlog_ident(mod));
      tree_set_vlog(ei->wrap, ei->body);

      ei->block = tree_new(T_BLOCK);
      tree_set_loc(ei->block, vlog_loc(list));
      tree_set_ident(ei->block, ndotted);

      vlog_trans(ei->body, ei->block);
      elab_infer_interconnects(ei->body, ctx);

      const elab_island_find_t find = { &new_ctx, ei->body };
      vlog_island_set_find_mod(elab_island_find_mod, (void *)&find);

      // --sv-engine=auto decides from the analysis svsim makes, done here
      // once for each body rather than again when the design is elaborated
      const bool auto_note = entity == NULL
         && opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_AUTO
         && opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER;
      const bool assert_cover =
         cover_enabled(ctx->cover, COVER_MASK_ASSERTION
                       | COVER_MASK_FUNCTIONAL);

      if (auto_note) {
         vlog_island_plan_t *plan =
            vlog_island_analyze_ex(ei->body, comp != NULL, true, assert_cover);
         svsim_auto_note(ei->body, plan);
         if (opt_get_int(OPT_DUMP_ISLANDS)
             && (!is_iface || plan->n_total_procs > 0))
            vlog_island_dump(plan);
         vlog_island_plan_free(plan);
      }
      else if (entity == NULL
          && ((!elab_sv_only_mode && opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_OFF)
              || opt_get_int(OPT_DUMP_ISLANDS))) {
         vlog_island_plan_t *plan =
            vlog_island_analyze_ex(ei->body, comp != NULL, false, assert_cover);
         if (opt_get_int(OPT_DUMP_ISLANDS)
             && (!is_iface || plan->n_total_procs > 0))
            vlog_island_dump(plan);
         vlog_island_plan_free(plan);
      }

      ei->cscope = new_ctx.cscope;
      vlog_cover_block(ei->body, ctx->cover, new_ctx.cscope);
      cover_made = true;

      vlog_lower_instance(ctx->mir, ei->body, NULL, ei->block, ctx->cover,
                          new_ctx.cscope);
      vlog_island_set_find_mod(NULL, NULL);

      if (!own_body)
         ghash_put(inst_cache, lookup_list, ei);
      mc->unique++;
   }

 have_instance:
   if (use_rparams) {
      // Pass each runtime data parameter as a pair of (abits, bbits) genmaps
      for (int i = 0; i < n_rparams; i++) {
         for (int half = 0; half < 2; half++) {
            tree_t map = tree_new(T_PARAM);
            tree_set_subkind(map, P_POS);
            tree_set_pos(map, half == 0 ? (unsigned)(2 * i)
                         : (unsigned)(rparam_ov[i] ? 1 : 0));
            tree_set_loc(map, tree_loc(b));

            tree_t lit = tree_new(T_LITERAL);
            tree_set_subkind(lit, L_INT);
            tree_set_ival(lit, (int64_t)(half == 0 ? rparam_a[i] : rparam_b[i]));
            tree_set_loc(lit, tree_loc(b));
            tree_set_type(lit, std_type(NULL, STD_INTEGER));

            tree_set_value(map, lit);
            tree_add_genmap(b, map);
         }
      }
   }

   if (!cover_made)
      vlog_cover_block(ei->body, ctx->cover, new_ctx.cscope);

   new_ctx.cloned = vlog_ident(ei->body);
   new_ctx.dp_home = ei->body;

   {
      unsigned nbody = 0;
      const int nstmts = vlog_stmts(ei->body);
      for (int i = 0; i < nstmts; i++) {
         if (vlog_kind(vlog_stmt(ei->body, i)) == V_DEFPARAM)
            nbody++;
      }

      if (nbody + ndown > 0) {
         elab_defparam_t *all =
            pool_malloc(ctx->pool, (nbody + ndown) * sizeof(elab_defparam_t));
         unsigned nall = 0;
         for (unsigned i = 0; i < ndown; i++)
            all[nall++] = down[i];
         elab_collect_defparams(ei->body, all, &nall, ctx, ei->body);

         // The name of the scope containing the defparam may start the path
         for (unsigned i = ndown; i < nall; i++) {
            elab_defparam_t *dp = &(all[i]);
            if (dp->npath > 1 && dp->path[0] == label) {
               dp->path++;
               dp->npath--;
            }
         }

         new_ctx.defparams = all;
         new_ctx.ndefparams = nall;
      }
   }

   elab_push_scope(ei->wrap, &new_ctx);

   if (comp != NULL) {
      tree_t bind = elab_mixed_binding(comp, ei);
      if (bind != NULL)
         elab_ports(ei->block, bind, &new_ctx);

      elab_warn_vhdl_paths(mod, ei->body);
   }
   else {
      if (entity != NULL) {
         // Ports of the shim module are driven by the Verilog port
         // connections below and read by the VHDL entity
         tree_t none = tree_new(T_BINDING);
         tree_set_loc(none, vlog_loc(inst));
         elab_ports(ei->block, none, &new_ctx);
      }

      const int first_conn = new_ctx.iface_conns->count;
      elab_verilog_ports(inst, ei, entity != NULL, &new_ctx);
      elab_early_iface_conns(&new_ctx, first_conn);
   }

   if (elab_new_errors(&new_ctx) == 0) {
      elab_decls(ei->block, &new_ctx);
      elab_verilog_processes(ei->body, &new_ctx);
   }

   if (elab_new_errors(&new_ctx) == 0
       && !elab_vlog_can_skip_lower(mod, ei->body, entity, comp, &new_ctx))
      elab_lower(b, &new_ctx);

   if (elab_new_errors(&new_ctx) == 0) {
      const int64_t saved_time = elab_vlog_time;
      if (vlog_kind(mod) != V_PRIMITIVE)
         elab_vlog_time = vlog_ival(ei->body);
      if (vlog_kind(mod) == V_MODULE && !opt_get_int(OPT_NO_SPECIFY)
          && (elab_path_levels != NULL || ctx->sdf != NULL))
         new_ctx.d0_nets = elab_compute_d0_nets(ei->body, &new_ctx);
      elab_verilog_sub_blocks(ei->body, &new_ctx);
      if (new_ctx.d0_nets != NULL) {
         hset_free(new_ctx.d0_nets);
         new_ctx.d0_nets = NULL;
      }
      elab_vlog_time = saved_time;
   }

   elab_check_defparams(ei->body, &new_ctx);

   if (entity != NULL && elab_new_errors(&new_ctx) == 0)
      elab_vhdl_in_verilog(entity, inst, list, ei, &new_ctx);

   elab_pop_scope(&new_ctx);
}

static void elab_verilog_vhdl_instance_list(vlog_node_t v, tree_t entity,
                                            const elab_ctx_t *ctx);

static bool elab_is_instantiable(object_t *obj)
{
   // A Verilog module or VHDL entity can be instantiated from Verilog
   if (vlog_from_object(obj) != NULL)
      return true;

   tree_t t = tree_from_object(obj);
   return t != NULL && tree_kind(t) == T_ENTITY;
}

static object_t *elab_find_unit_by_name(ident_t modname, const elab_ctx_t *ctx,
                                        ident_t *qual)
{
   ident_t libname = lib_name(ctx->library);

   LOCAL_TEXT_BUF tb = tb_new();
   tb_istr(tb, modname);
   tb_upcase(tb);

   ident_t unit = ident_new(tb_get(tb));
   *qual = ident_prefix(libname, unit, '.');

   object_t *obj = lib_get_generic(ctx->library, *qual, NULL);
   if (obj == NULL) {
      // Fall back to searching all other libraries
      lib_t lib;
      if ((obj = lib_search_generic(unit, elab_is_instantiable, &lib)))
         *qual = ident_prefix(lib_name(lib), unit, '.');
   }

   return obj;
}

static object_t *elab_find_instance_unit(vlog_node_t v, const elab_ctx_t *ctx,
                                         ident_t *qual)
{
   return elab_find_unit_by_name(vlog_ident(v), ctx, qual);
}

static ident_t elab_config_cell(ident_t name)
{
   // A cell name without the library

   const char *str = istr(name), *dot = strchr(str, '.');
   return dot != NULL ? ident_new(dot + 1) : name;
}

static lib_t elab_config_find_lib(ident_t libname)
{
   if (ident_casecmp(libname, well_known(W_WORK)))
      return lib_work();
   return lib_find(libname);
}

static object_t *elab_find_unit_in_lib(lib_t lib, ident_t modname,
                                       ident_t *qual)
{
   LOCAL_TEXT_BUF tb = tb_new();
   tb_istr(tb, modname);
   tb_upcase(tb);

   ident_t unit = ident_new(tb_get(tb));
   ident_t q = ident_prefix(lib_name(lib), unit, '.');
   object_t *obj = lib_get_generic(lib, q, NULL);
   if (obj != NULL && qual != NULL)
      *qual = q;
   return obj;
}

static vlog_node_t elab_config_vlog_cell(object_t *obj, ident_t expected_cell)
{
   if (obj == NULL)
      return NULL;

   vlog_node_t m = vlog_from_object(obj);
   if (m == NULL)
      return NULL;

   if (vlog_kind(m) != V_MODULE && vlog_kind(m) != V_PROGRAM
       && vlog_kind(m) != V_PRIMITIVE)
      return NULL;

   if (vlog_ident2(m) != expected_cell)
      return NULL;

   return m;
}

static tree_t elab_config_vhdl_entity(object_t *obj)
{
   if (obj == NULL)
      return NULL;

   tree_t t = tree_from_object(obj);
   return (t != NULL && tree_kind(t) == T_ENTITY) ? t : NULL;
}

static bool elab_config_obj_matches_cell(object_t *obj, ident_t cell)
{
   return elab_config_vlog_cell(obj, cell) != NULL
      || elab_config_vhdl_entity(obj) != NULL;
}

static object_t *elab_config_find_target(ident_t target, const elab_ctx_t *ctx,
                                         ident_t *qual)
{
   const char *str = istr(target), *dot = strchr(str, '.');
   if (dot != NULL) {
      char *lname LOCAL = xstrndup(str, dot - str);
      lib_t lib = elab_config_find_lib(ident_new(lname));
      if (lib == NULL)
         return NULL;
      return elab_find_unit_in_lib(lib, ident_new(dot + 1), qual);
   }

   // IEEE 1800-2017 33.4.1.6: if library name is omitted, inherit parent cell's library
   return elab_find_unit_in_lib(ctx->library, target, qual);
}

static object_t *elab_config_find_in_liblist(vlog_node_t rule, ident_t cell,
                                             ident_t *qual)
{
   if (vlog_config_rule_is_empty_liblist(rule))
      return NULL;

   const int nlibs = vlog_params(rule);
   for (int i = 0; i < nlibs; i++) {
      vlog_node_t item = vlog_param(rule, i);
      lib_t lib = elab_config_find_lib(vlog_ident(item));
      if (lib == NULL)
         continue;

      object_t *obj = elab_find_unit_in_lib(lib, cell, qual);
      if (elab_config_obj_matches_cell(obj, cell))
         return obj;
   }

   return NULL;
}

static bool elab_config_cell_matches(vlog_node_t r, ident_t cell,
                                     ident_t cur_lib)
{
   const char *str = istr(vlog_ident(r)), *dot = strchr(str, '.');
   ident_t rcell = dot != NULL ? ident_new(dot + 1) : vlog_ident(r);
   if (rcell != cell)
      return false;

   if (dot == NULL)
      return true;

   if (cur_lib == NULL)
      return false;

   char *lname LOCAL = xstrndup(str, dot - str);
   ident_t rlib = ident_new(lname);
   if (ident_casecmp(rlib, well_known(W_WORK)))
      rlib = lib_name(lib_work());

   return ident_casecmp(rlib, cur_lib);
}

static bool elab_config_bind(const elab_ctx_t *ctx, vlog_node_t list,
                             vlog_node_t inst, vlog_node_t *mod,
                             tree_t *entity, vlog_node_t *newlist,
                             vlog_node_t *out_liblist)
{
   // Apply the instance, cell, inherited, and default clauses of a
   // configuration (IEEE 1800-2017 33.4), tracking `use` targets, parameter
   // overrides, and `liblist` clauses separately per selection level

   ident_t path = ident_prefix(ctx->cfg_path, vlog_ident(inst), '.');
   ident_t cell = vlog_ident(list);

   vlog_node_t inst_use = NULL, inst_lib = NULL, cell_lib = NULL;
   A(vlog_node_t) inst_prules = AINIT;
   A(vlog_node_t) cell_prules = AINIT;

   const int nrules = vlog_stmts(ctx->config);
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(ctx->config, i);
      switch (vlog_subkind(r)) {
      case V_CONFIG_INSTANCE:
         if (vlog_ident(r) == path) {
            if (vlog_config_rule_has_liblist(r))
               inst_lib = r;
            else {
               if (vlog_has_ident2(r))
                  inst_use = r;
               if (vlog_params(r) > 0)
                  APUSH(inst_prules, r);
            }
         }
         break;
      case V_CONFIG_CELL:
         if (vlog_config_rule_has_liblist(r) && vlog_ident(r) == cell)
            cell_lib = r;
         break;
      default:
         break;
      }
   }

   // Effective liblist (instance > cell > inherited > default):
   // `use` clauses never alter the active liblist (33.4.1.6)
   vlog_node_t eff_liblist = inst_lib ?: cell_lib ?: ctx->cfg_liblist;
   *out_liblist = eff_liblist;

   // Resolve candidate binding from eff_liblist (or parent cell's library
   // when no liblist is selected or the selected liblist is empty, 33.4.1.5)
   ident_t lib_qual = NULL;
   object_t *lib_obj = NULL;
   const bool non_empty_liblist = eff_liblist != NULL
      && !vlog_config_rule_is_empty_liblist(eff_liblist);
   if (non_empty_liblist)
      lib_obj = elab_config_find_in_liblist(eff_liblist, cell, &lib_qual);
   else {
      object_t *cand = elab_find_unit_in_lib(ctx->library, cell, &lib_qual);
      if (elab_config_obj_matches_cell(cand, cell))
         lib_obj = cand;
   }

   ident_t cur_lib = lib_obj != NULL ? ident_until(lib_qual, '.')
      : (non_empty_liblist ? NULL : lib_name(ctx->library));

   vlog_node_t cell_use = NULL;
   for (int i = 0; i < nrules; i++) {
      vlog_node_t r = vlog_stmt(ctx->config, i);
      if (vlog_subkind(r) == V_CONFIG_CELL && !vlog_config_rule_has_liblist(r)
          && elab_config_cell_matches(r, cell, cur_lib)) {
         if (vlog_has_ident2(r))
            cell_use = r;
         if (vlog_params(r) > 0)
            APUSH(cell_prules, r);
      }
   }

   ident_t target = NULL;
   vlog_node_t use_rule = inst_use ?: cell_use;
   if (use_rule != NULL) {
      target = vlog_ident2(use_rule);
      ident_t target_cell = elab_config_cell(target);
      ident_t qual = NULL;
      object_t *obj = elab_config_find_target(target, ctx, &qual);
      vlog_node_t m = elab_config_vlog_cell(obj, target_cell);
      tree_t ent = m == NULL ? elab_config_vhdl_entity(obj) : NULL;
      if (m == NULL && ent == NULL) {
         error_at(vlog_loc(use_rule), "cell %pQ of configuration "
                  "'%s' not found in library %pI or any other library",
                  target, istr(vlog_ident2(ctx->config)),
                  lib_name(ctx->library));
         ACLEAR(cell_prules);
         ACLEAR(inst_prules);
         return false;
      }

      *mod = m;
      *entity = ent;
   }
   else if (lib_obj != NULL) {
      *mod = elab_config_vlog_cell(lib_obj, cell);
      *entity = *mod == NULL ? elab_config_vhdl_entity(lib_obj) : NULL;
   }
   else if (non_empty_liblist) {
      LOCAL_TEXT_BUF tb = tb_new();
      const int nlibs = vlog_params(eff_liblist);
      for (int k = 0; k < nlibs; k++)
         tb_printf(tb, "%s%s", k > 0 ? ", " : "",
                   istr(vlog_ident(vlog_param(eff_liblist, k))));
      error_at(vlog_loc(eff_liblist), "cell %pQ of configuration "
               "'%s' not found in liblist (%s)",
               cell, istr(vlog_ident2(ctx->config)), tb_get(tb));
      ACLEAR(cell_prules);
      ACLEAR(inst_prules);
      return false;
   }
   else if (eff_liblist != NULL) {
      // Explicit empty `liblist;` searches only the parent cell's library
      error_at(vlog_loc(eff_liblist), "cell %pQ of configuration "
               "'%s' not found in library %pI",
               cell, istr(vlog_ident2(ctx->config)), lib_name(ctx->library));
      ACLEAR(cell_prules);
      ACLEAR(inst_prules);
      return false;
   }

   const unsigned n_prules = cell_prules.count + inst_prules.count;
   if (target == NULL && n_prules == 0) {
      ACLEAR(cell_prules);
      ACLEAR(inst_prules);
      return true;
   }

   // Combine parameter overrides in precedence order: cell rules then instance rules
   A(vlog_node_t) prules = AINIT;
   for (unsigned i = 0; i < cell_prules.count; i++)
      APUSH(prules, cell_prules.items[i]);
   for (unsigned i = 0; i < inst_prules.count; i++)
      APUSH(prules, inst_prules.items[i]);
   ACLEAR(cell_prules);
   ACLEAR(inst_prules);

   vlog_node_t copy = vlog_new(V_INST_LIST);
   vlog_set_ident(copy, target ? elab_config_cell(target) : cell);
   vlog_set_loc(copy, vlog_loc(list));
   vlog_add_stmt(copy, inst);

   // Parameters given by a clause replace those of the instance
   const int nparams = vlog_params(list);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(list, i);
      bool replaced = false;
      for (unsigned j = 0; j < prules.count && vlog_has_ident(p); j++) {
         const int ncp = vlog_params(prules.items[j]);
         for (int k = 0; k < ncp; k++)
            replaced |= vlog_ident(vlog_param(prules.items[j], k)) == vlog_ident(p);
      }

      if (!replaced)
         vlog_add_param(copy, p);
   }

   // Keep the last override for each parameter name across cell/instance rules
   for (unsigned j = 0; j < prules.count; j++) {
      const int ncp = vlog_params(prules.items[j]);
      for (int k = 0; k < ncp; k++) {
         vlog_node_t pk = vlog_param(prules.items[j], k);
         bool shadowed = false;
         if (vlog_has_ident(pk)) {
            for (unsigned j2 = j; j2 < prules.count && !shadowed; j2++) {
               const int ncp2 = vlog_params(prules.items[j2]);
               const int kstart = (j2 == j) ? k + 1 : 0;
               for (int k2 = kstart; k2 < ncp2 && !shadowed; k2++) {
                  vlog_node_t pk2 = vlog_param(prules.items[j2], k2);
                  if (vlog_has_ident(pk2) && vlog_ident(pk2) == vlog_ident(pk))
                     shadowed = true;
               }
            }
         }
         if (!shadowed)
            vlog_add_param(copy, pk);
      }
   }

   ACLEAR(prules);
   *newlist = copy;
   return true;
}

static bool elab_copy_all_cb(vlog_node_t v, void *ctx);

typedef struct {
   ident_t name;
   int     width;
   bool    input;   // The actual is not something that can be driven
} bb_port_t;

static bool elab_black_box_vlog_allowed(const elab_ctx_t *ctx)
{
   // A Verilog module has no library, so a list of libraries has to name
   // the work library to include it
   return elab_black_box_allowed(lib_name(ctx->library));
}

static bool elab_port_value_is_const(vlog_node_t value)
{
   if (vlog_kind(value) == V_CONCAT) {
      const int nparams = vlog_params(value);
      for (int i = 0; i < nparams; i++) {
         if (elab_port_value_is_const(vlog_param(value, i)))
            return true;
      }
      return false;
   }

   vlog_node_t base = value;
   while (vlog_kind(base) == V_BIT_SELECT
          || vlog_kind(base) == V_PART_SELECT
          || vlog_kind(base) == V_MEMBER_REF) {
      if (vlog_kind(base) == V_MEMBER_REF) {
         vlog_node_t pt = vlog_get_type(vlog_value(base));
         if (pt != NULL
             && (vlog_kind(pt) == V_CLASS_DECL
                 || (vlog_kind(pt) == V_DATA_TYPE
                     && vlog_subkind(pt) == DT_VIRTUAL)))
            break;
      }
      base = vlog_value(base);
   }

   if (vlog_kind(base) == V_REF && vlog_has_ref(base)) {
      vlog_node_t decl = vlog_ref(base);
      switch (vlog_kind(decl)) {
      case V_VAR_DECL:
      case V_LOCAL_DECL:
         return !!(vlog_flags(decl) & VLOG_F_CONST);
      case V_PARAM_DECL:
      case V_LOCALPARAM:
      case V_GENVAR_DECL:
      case V_ENUM_NAME:
         return true;
      default:
         return false;
      }
   }

   return false;
}

static bool elab_port_can_be_driven(vlog_node_t conn, vlog_node_t value)
{
   const bool sv_conn = conn != NULL
      && (vlog_flags(conn) & VLOG_F_SYSTEMVERILOG)
      && elab_port_value_is_variable(value);

   if (!vlog_is_net(value) && !sv_conn && !elab_port_drives_variable(value))
      return false;

   if (vlog_kind(value) == V_CONCAT && vlog_has_value(value))
      return false;   // Replication cannot be driven

   if (elab_port_value_is_const(value))
      return false;

   return true;
}

static vlog_node_t elab_black_box_module(vlog_node_t list, ident_t modname,
                                         const elab_ctx_t *ctx)
{
   // Generate a module for an instance list whose module cannot be found:
   // its ports are those that the instances connect, with the widths of
   // the actuals and no direction known, and its parameters those that
   // the instances set

   A(bb_port_t) ports = AINIT;
   A(ident_t) params = AINIT;

   const int ninst = vlog_stmts(list);
   for (int i = 0; i < ninst; i++) {
      vlog_node_t inst = vlog_stmt(list, i);
      const int nconns = vlog_params(inst);
      for (int j = 0; j < nconns; j++) {
         vlog_node_t conn = vlog_param(inst, j);
         if (vlog_flags(conn) & VLOG_F_WILDCARD)
            continue;

         ident_t name;
         if (vlog_has_ident(conn))
            name = vlog_ident(conn);
         else
            name = ident_sprintf("p%d", j);

         int width = 1;
         bool input = false;
         if (vlog_has_value(conn)) {
            vlog_node_t value = vlog_value(conn);
            const unsigned size = vlog_width(value);
            if (size > 0 && size < (1 << 20))
               width = size;

            if (!elab_port_can_be_driven(conn, value))
               input = true;
         }

         bool have = false;
         for (int k = 0; k < ports.count && !have; k++) {
            if (ports.items[k].name == name) {
               ports.items[k].width = MAX(ports.items[k].width, width);
               ports.items[k].input |= input;
               have = true;
            }
         }

         if (!have) {
            bb_port_t p = { .name = name, .width = width, .input = input };
            APUSH(ports, p);
         }
      }
   }

   const int nparams = vlog_params(list);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(list, i);
      ident_t name = vlog_has_ident(p) ? vlog_ident(p) : ident_sprintf("P%d", i);

      bool have = false;
      for (int k = 0; k < params.count && !have; k++)
         have = params.items[k] == name;

      if (!have)
         APUSH(params, name);
   }

   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "module \\%s$bb%u ", istr(modname), (*ctx->nshims)++);

   for (int i = 0; i < params.count; i++)
      tb_printf(tb, "%s \\%s = 0", i == 0 ? "#(parameter" : ", parameter",
                istr(params.items[i]));
   if (params.count > 0)
      tb_cat(tb, ") ");

   tb_cat(tb, "(");
   for (int i = 0; i < ports.count; i++) {
      tb_printf(tb, "%s%s wire", i > 0 ? ", " : "",
                ports.items[i].input ? "input" : "inout");
      if (ports.items[i].width > 1)
         tb_printf(tb, " [%d:0]", ports.items[i].width - 1);
      tb_printf(tb, " \\%s ", istr(ports.items[i].name));
   }
   tb_cat(tb, ");\nendmodule\n");

   ACLEAR(ports);
   ACLEAR(params);

   const int base_errors = error_count();

   // The parser allocates objects in its own arena so set aside the one
   // used for the elaborated design while it runs
   object_arena_t *saved = detach_global_arena();

   file_ref_t file_ref = loc_file_ref("<black-box>", NULL);
   input_from_buffer(tb_get(tb), tb_len(tb), file_ref, SOURCE_VERILOG);

   vlog_node_t mod = vlog_parse();
   if (mod != NULL && vlog_parse() != NULL   // Consume end of file
       && error_count() == base_errors)
      fatal_trace("more than one module in generated black box");

   if (mod != NULL && error_count() == base_errors) {
      vlog_check(mod);
      if (error_count() == base_errors) {
         vlog_simp(mod);
         vlog_set_flags(mod, vlog_flags(mod) | VLOG_F_BLACKBOX);
      }
   }

   freeze_global_arena();
   attach_global_arena(saved);

   if (error_count() != base_errors)
      return NULL;

   return vlog_copy(mod, elab_copy_all_cb, NULL);
}

static const loc_t *elab_block_self_protect_loc(tree_t it);

static void elab_verilog_instance_list(vlog_node_t v, const elab_ctx_t *ctx)
{
   if (vlog_flags(v) & VLOG_F_FROM_BIND) {
      const loc_t *vloc = vlog_loc(v);
      for (tree_t anc = ctx->block_parents != NULL
              ? hash_get(ctx->block_parents, ctx->out) : NULL;
           anc != NULL;
           anc = hash_get(ctx->block_parents, anc)) {
         const loc_t *ploc = elab_block_self_protect_loc(anc);
         if (ploc == NULL)
            continue;
         if (loc_is_protected(vloc) && vloc->file_ref == ploc->file_ref)
            break;
         const protect_rights_t *r = protect_get_rights(loc_rights_id(ploc));
         if (!(r->flags & PROT_R_CHILD_VISIBLE)) {
            error_at(vloc, "cannot bind into child of protected scope %pI",
                     tree_ident(anc));
            return;
         }
      }
   }

   ident_t modname = vlog_ident(v);
   ident_t libname = lib_name(ctx->library);

   if (ctx->config != NULL) {
      // Consult configuration rules before default library lookup so packages,
      // differently-cased modules, or VHDL entities in work do not shadow
      // configuration bindings
      const int nstmts = vlog_stmts(v);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t inst = vlog_stmt(v, i);
         assert(vlog_kind(inst) == V_MOD_INST);

         vlog_node_t imod = NULL, ilist = v, iliblist = NULL;
         tree_t ientity = NULL;
         if (!elab_config_bind(ctx, v, inst, &imod, &ientity, &ilist,
                               &iliblist))
            continue;

         if (ientity != NULL) {
            vlog_node_t vlist = ilist;
            if (vlog_stmts(vlist) > 1) {
               vlist = vlog_new(V_INST_LIST);
               vlog_set_ident(vlist, vlog_ident(ilist));
               vlog_set_loc(vlist, vlog_loc(ilist));
               const int nparams = vlog_params(ilist);
               for (int p = 0; p < nparams; p++)
                  vlog_add_param(vlist, vlog_param(ilist, p));
               vlog_add_stmt(vlist, inst);
            }
            elab_verilog_vhdl_instance_list(vlist, ientity, ctx);
            continue;
         }

         if (imod == NULL && elab_black_box_vlog_allowed(ctx)) {
            imod = elab_black_box_module(ilist, modname, ctx);
            if (imod == NULL)
               continue;
            elab_black_box(vlog_loc(inst), modname, libname);
         }

         if (imod == NULL) {
            error_at(vlog_loc(inst), "module %pQ not found in library %pI or "
                     "any other library", modname, libname);
            continue;
         }

         elab_ctx_t inst_ctx = *ctx;
         inst_ctx.cfg_liblist = iliblist;

         if (vlog_ranges(inst) == 0) {
            elab_verilog_module(NULL, vlog_ident(inst), imod, ilist, inst,
                                NULL, &inst_ctx);
            continue;
         }

         const int count = elab_instance_array_count(inst);
         for (int j = 0; j < count; j++) {
            vlog_node_t elem = elab_array_element(inst, j, count);
            elab_verilog_module(NULL, vlog_ident(elem), imod, ilist, elem,
                                NULL, &inst_ctx);
         }
      }
      return;
   }

   ident_t qual;
   object_t *obj = elab_find_instance_unit(v, ctx, &qual);

   vlog_node_t mod = NULL;
   bool black_box = false;
   if (obj == NULL && elab_black_box_vlog_allowed(ctx)) {
      mod = elab_black_box_module(v, modname, ctx);
      if (mod == NULL)
         return;

      elab_black_box(vlog_loc(v), modname, libname);
      black_box = true;
   }
   else if (obj == NULL) {
      error_at(vlog_loc(v), "module %pQ not found in library %pI or any "
               "other library", modname, libname);
      return;
   }
   else
      mod = vlog_from_object(obj);

   if (black_box)
      ;
   else if (mod == NULL) {
      tree_t entity = tree_from_object(obj);
      if (entity != NULL && tree_kind(entity) == T_ENTITY) {
         elab_verilog_vhdl_instance_list(v, entity, ctx);
         return;
      }

      error_at(&obj->loc, "unit %pI is not a Verilog module or VHDL entity",
               qual);
      return;
   }
   else if (vlog_kind(mod) != V_MODULE && vlog_kind(mod) != V_PROGRAM
            && vlog_kind(mod) != V_PRIMITIVE) {
      // Modules and packages have separate name spaces (1800-2017 section
      // 3.13) but one library unit name here
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "cannot instantiate %pQ as library unit %pI is not a "
                  "module, interface, program or primitive", modname, qual);
      diag_hint(d, vlog_loc(mod), "%pI declared here", qual);
      if (vlog_kind(mod) == V_PACKAGE)
         diag_hint(d, NULL, "a module and a package with the same name "
                   "cannot be in the same library");
      diag_emit(d);
      return;
   }
   else if (vlog_ident2(mod) != modname) {
      diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
      diag_printf(d, "name of Verilog module %pQ in library unit %pI "
                  "does not match name %pQ in module instance %pQ",
                  vlog_ident2(mod), qual, modname,
                  vlog_ident(vlog_stmt(v, 0)));
      diag_hint(d, NULL, "this tool does not preserve case sensitivity "
                "in module names");
      diag_emit(d);
      return;
   }

   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t inst = vlog_stmt(v, i);
      assert(vlog_kind(inst) == V_MOD_INST);

      if (vlog_ranges(inst) == 0) {
         elab_verilog_module(NULL, vlog_ident(inst), mod, v, inst, NULL,
                             ctx);
         continue;
      }

      const int count = elab_instance_array_count(inst);
      for (int j = 0; j < count; j++) {
         vlog_node_t elem = elab_array_element(inst, j, count);
         elab_verilog_module(NULL, vlog_ident(elem), mod, v, elem, NULL,
                             ctx);
      }
   }
}

static void elab_architecture(tree_t inst, tree_t arch, const elab_ctx_t *ctx);

static tree_t elab_constant_field(tree_t ref);

static tree_t elab_constant_aggregate(tree_t t)
{
   // Follow a record generic or constant to the aggregate giving its value

   switch (tree_kind(t)) {
   case T_AGGREGATE:
      return t;
   case T_QUALIFIED:
      return elab_constant_aggregate(tree_value(t));
   case T_REF:
      {
         tree_t decl = tree_ref(t);
         const tree_kind_t kind = tree_kind(decl);
         if ((kind == T_GENERIC_DECL || kind == T_CONST_DECL)
             && tree_has_value(decl))
            return elab_constant_aggregate(tree_value(decl));

         return NULL;
      }
   case T_RECORD_REF:
      {
         tree_t field = elab_constant_field(t);
         return field != NULL ? elab_constant_aggregate(field) : NULL;
      }
   default:
      return NULL;
   }
}

static tree_t elab_constant_field(tree_t ref)
{
   // Value of a field selected from a record with a constant value

   tree_t aggr = elab_constant_aggregate(tree_value(ref));
   if (aggr == NULL)
      return NULL;

   tree_t field = tree_ref(ref);
   const int nassocs = tree_assocs(aggr);
   for (int i = 0; i < nassocs; i++) {
      tree_t a = tree_assoc(aggr, i);
      switch (tree_subkind(a)) {
      case A_POS:
         if (tree_pos(a) == tree_pos(field))
            return tree_value(a);
         break;
      case A_NAMED:
         {
            tree_t name = tree_name(a);
            if (tree_kind(name) == T_REF
                && tree_ident(name) == tree_ident(field))
               return tree_value(a);
         }
         break;
      case A_OTHERS:
         return tree_value(a);
      default:
         break;
      }
   }

   return NULL;
}

static bool elab_is_enum_generic(type_t type)
{
   // User defined enumeration types take the position of the value

   return type_is_enum(type) && !type_eq(type, std_type(NULL, STD_BOOLEAN))
      && !type_eq(type, type_elem(std_type(NULL, STD_STRING)))
      && !type_eq(type, ieee_type(IEEE_STD_ULOGIC));
}

static bool elab_eval_call(tree_t t, const int64_t *arg, int nparams,
                           const elab_ctx_t *ctx, int64_t *result)
{
   // Evaluate a call to a user function with all arguments known

   if (ctx == NULL || tree_kind(tree_ref(t)) == T_GENERIC_DECL)
      return false;

   tree_t call = tree_new(T_FCALL);
   tree_set_loc(call, tree_loc(t));
   tree_set_ident(call, tree_ident(t));
   tree_set_ref(call, tree_ref(t));
   tree_set_type(call, tree_type(t));
   tree_set_flag(call, tree_flags(t));

   for (int i = 0; i < nparams; i++) {
      tree_t p = tree_param(t, i);
      if (tree_subkind(p) != P_POS)
         return false;

      tree_t value = tree_value(p);
      type_t type = tree_type(value);

      tree_t lit = NULL;
      if (type_is_integer(type) || type_is_enum(type))
         lit = get_discrete_lit(value, type, arg[i]);

      if (lit == NULL)
         return false;

      add_param(call, lit, P_POS, NULL);
   }

   if (!eval_possible(call, ctx->registry, ctx->mir))
      return false;

   tree_t folded = eval_try_fold(ctx->jit, call, ctx->registry, NULL, NULL);
   if (folded == call)
      return false;
   else if (folded_int(folded, result))
      return true;
   else if (tree_kind(folded) == T_REF && tree_has_ref(folded)
            && tree_kind(tree_ref(folded)) == T_ENUM_LIT) {
      *result = tree_pos(tree_ref(folded));
      return true;
   }

   return false;
}

static bool elab_eval_generic_expr(tree_t t, tree_t entity,
                                   const int64_t *gvals, int64_t *result,
                                   const elab_ctx_t *ctx)
{
   // Evaluate a simple integer expression involving generics of the
   // entity for which values have been chosen

   switch (tree_kind(t)) {
   case T_LITERAL:
      return folded_int(t, result);
   case T_QUALIFIED:
      return elab_eval_generic_expr(tree_value(t), entity, gvals, result, ctx);
   case T_TYPE_CONV:
      return elab_eval_generic_expr(tree_value(t), entity, gvals, result, ctx);
   case T_RECORD_REF:
      {
         tree_t value = elab_constant_field(t);
         return value != NULL
            && elab_eval_generic_expr(value, entity, gvals, result, ctx);
      }
   case T_REF:
      {
         tree_t decl = tree_ref(t);
         if (tree_kind(decl) == T_GENERIC_DECL) {
            if (entity == NULL)
               return false;

            // Only discrete generics have a value in gvals
            type_t type = tree_type(decl);
            if (!type_is_integer(type) && !elab_is_enum_generic(type)
                && !type_eq(type, std_type(NULL, STD_BOOLEAN)))
               return false;

            const int ngenerics = tree_generics(entity);
            for (int i = 0; i < ngenerics; i++) {
               if (tree_generic(entity, i) == decl) {
                  *result = gvals[i];
                  return true;
               }
            }
         }
         else if (tree_kind(decl) == T_CONST_DECL && tree_has_value(decl))
            return elab_eval_generic_expr(tree_value(decl), entity, gvals,
                                          result, ctx);
         else if (tree_kind(decl) == T_ENUM_LIT
                  && elab_is_enum_generic(tree_type(decl))) {
            *result = tree_pos(decl);
            return true;
         }

         return false;
      }
   case T_FCALL:
      {
         const int nparams = tree_params(t);
         if (nparams < 1 || nparams > 4 || !tree_has_ref(t))
            return false;

         int64_t arg[4] = { 0, 0, 0, 0 };
         for (int i = 0; i < nparams; i++) {
            tree_t value = tree_value(tree_param(t, i));
            if (!elab_eval_generic_expr(value, entity, gvals, &arg[i], ctx))
               return false;
         }

         // Fail rather than overflow or trap
         switch (tree_subkind(tree_ref(t))) {
         case S_NEGATE:
            return nparams == 1 && !__builtin_sub_overflow(0, arg[0], result);
         case S_ADD:
            return nparams == 2
               && !__builtin_add_overflow(arg[0], arg[1], result);
         case S_SUB:
            return nparams == 2
               && !__builtin_sub_overflow(arg[0], arg[1], result);
         case S_MUL:
            return nparams == 2
               && !__builtin_mul_overflow(arg[0], arg[1], result);
         case S_DIV:
            if (arg[1] == 0 || (arg[0] == INT64_MIN && arg[1] == -1))
               return false;
            *result = arg[0] / arg[1];
            return nparams == 2;
         case S_REM:
            if (arg[1] == 0 || (arg[0] == INT64_MIN && arg[1] == -1))
               return false;
            *result = arg[0] % arg[1];
            return nparams == 2;
         case S_MOD:
            if (arg[1] == 0 || (arg[0] == INT64_MIN && arg[1] == -1))
               return false;
            *result = arg[0] % arg[1];
            if (*result != 0 && ((*result < 0) != (arg[1] < 0)))
               *result += arg[1];
            return nparams == 2;
         case S_ABS:
            if (arg[0] == INT64_MIN)
               return false;
            *result = llabs(arg[0]);
            return nparams == 1;
         case S_EXP:
            return nparams == 2 && arg[1] >= 0
               && ipow_safe(arg[0], arg[1], result);
         default:
            return elab_eval_call(t, arg, nparams, ctx, result);
         }
      }
   default:
      return false;
   }
}

static int64_t elab_range_width(tree_t r, int64_t left, int64_t right)
{
   // Returns the number of elements in a range, zero if it is null, or
   // a negative value if there are too many to represent

   const bool up = tree_subkind(r) == RANGE_TO;
   if (up ? left > right : left < right)
      return 0;

   int64_t diff;
   if (__builtin_sub_overflow(up ? right : left, up ? left : right, &diff)
       || diff == INT64_MAX)
      return -1;

   return diff + 1;
}

static bool elab_vlog_real_value(vlog_node_t v, double *value)
{
   switch (vlog_kind(v)) {
   case V_REAL:
      *value = vlog_dval(v);
      return true;
   case V_NUMBER:
      {
         number_t n = vlog_number(v);
         if (!number_is_defined(n))
            return false;
         *value = number_integer(n);
         return true;
      }
   case V_REF:
      return elab_vlog_real_value(vlog_ref(v), value);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && elab_vlog_real_value(vlog_value(v), value);
   default:
      return false;
   }
}

static bool elab_vlog_string_value(vlog_node_t v, text_buf_t *tb)
{
   switch (vlog_kind(v)) {
   case V_STRING:
   case V_NUMBER:
      {
         // A string literal is a vector with eight bits per character
         number_t n = vlog_number(v);
         if (!number_is_defined(n))
            return false;

         bool leading = true;
         for (int i = number_width(n) / 8 - 1; i >= 0; i--) {
            const uint8_t byte = number_byte(n, i);
            if (byte != 0 || !leading) {
               tb_append(tb, byte);
               leading = false;
            }
         }
         return true;
      }
   case V_REF:
      return elab_vlog_string_value(vlog_ref(v), tb);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && elab_vlog_string_value(vlog_value(v), tb);
   default:
      return false;
   }
}

static bool elab_is_vector_generic(type_t type)
{
   if (!type_is_array(type) || dimension_of(type) != 1)
      return false;

   type_t elem = type_elem(type);
   return type_eq(elem, ieee_type(IEEE_STD_ULOGIC))
      || type_eq(elem, std_type(NULL, STD_BIT));
}

static bool elab_is_logic_generic(type_t type)
{
   // A scalar std_ulogic or std_logic generic takes a one bit parameter

   return type_is_enum(type)
      && type_eq(type_base_recur(type), ieee_type(IEEE_STD_ULOGIC));
}

static char elab_logic_char(tree_t lit)
{
   // Map an element of a bit string to a Verilog four-state value
   switch (istr(tree_ident(lit))[1]) {
   case '0': case 'L': return '0';
   case '1': case 'H': return '1';
   case 'Z':           return 'z';
   default:            return 'x';
   }
}

static bool elab_vlog_number(vlog_node_t v, number_t *n)
{
   switch (vlog_kind(v)) {
   case V_NUMBER:
      *n = vlog_number(v);
      return true;
   case V_REF:
      return elab_vlog_number(vlog_ref(v), n);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && elab_vlog_number(vlog_value(v), n);
   default:
      return false;
   }
}

static bool elab_vlog_binary_string(vlog_node_t v, number_t *n)
{
   // A string literal of only zero and one digits maps to a bit vector
   // with one bit per character when it crosses into a VHDL vector generic

   switch (vlog_kind(v)) {
   case V_STRING:
      {
         LOCAL_TEXT_BUF tb = tb_new();
         if (!elab_vlog_string_value(v, tb) || tb_len(tb) == 0)
            return false;

         const char *str = tb_get(tb);
         LOCAL_TEXT_BUF bits = tb_new();
         for (size_t i = 0; i < tb_len(tb); i++) {
            if (str[i] == '_')
               continue;
            if (str[i] != '0' && str[i] != '1')
               return false;
            tb_append(bits, str[i]);
         }
         if (tb_len(bits) == 0)
            return false;

         char *lit = xasprintf("%zu'b%s", tb_len(bits), tb_get(bits));
         *n = number_new(lit, vlog_loc(v));
         free(lit);
         return true;
      }
   case V_REF:
      return elab_vlog_binary_string(vlog_ref(v), n);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      return vlog_has_value(v) && elab_vlog_binary_string(vlog_value(v), n);
   default:
      return false;
   }
}

static void elab_vhdl_name(ident_t id, text_buf_t *tb)
{
   // Append the name of a VHDL port or generic as it would be spelled in
   // Verilog: basic identifiers are case-insensitive so use lower case
   // and extended identifiers are case-sensitive

   const char *str = istr(id);
   if (str[0] != '\\') {
      tb_istr(tb, id);
      tb_downcase(tb);
      return;
   }

   tb_catn(tb, str + 1, strlen(str) - 2);   // Without the backslashes
}

static bool elab_vlog_name_match(ident_t vlog_id, ident_t vhdl_id)
{
   if (istr(vhdl_id)[0] != '\\')
      return ident_casecmp(vlog_id, vhdl_id);

   LOCAL_TEXT_BUF tb = tb_new();
   elab_vhdl_name(vhdl_id, tb);
   return strcmp(istr(vlog_id), tb_get(tb)) == 0;
}

static bool elab_vlog_name(vlog_node_t node, tree_t decl, text_buf_t *tb)
{
   // Spell the name of a VHDL port or generic as a Verilog escaped
   // identifier so that it cannot be mistaken for a keyword.  Verilog
   // names are case-sensitive so pick the spelling used for the
   // parameter overrides or port connections of node if there is one.

   LOCAL_TEXT_BUF name = tb_new();
   elab_vhdl_name(tree_ident(decl), name);

   const int nparams = vlog_params(node);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(node, i);
      if (vlog_has_ident(p)
          && elab_vlog_name_match(vlog_ident(p), tree_ident(decl))) {
         tb_rewind(name);
         tb_istr(name, vlog_ident(p));
         break;
      }
   }

   // An escaped identifier is a backslash followed by printable
   // characters and terminated by white space
   for (const char *p = tb_get(name); *p != '\0'; p++) {
      if (*p <= ' ' || *p > '~') {
         error_at(tree_loc(decl), "name %pI cannot be represented as a "
                  "Verilog identifier for mixed language instantiation",
                  tree_ident(decl));
         return false;
      }
   }

   tb_printf(tb, "\\%s ", tb_get(name));
   return true;
}

static vlog_node_t elab_vlog_param_override(vlog_node_t list, tree_t g,
                                            int nth)
{
   // Find the override given for a generic in the parameter overrides of
   // a Verilog instance list

   const int nparams = vlog_params(list);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(list, i);
      if (vlog_has_ident(p)) {
         if (elab_vlog_name_match(vlog_ident(p), tree_ident(g)))
            return p;
      }
      else if (i == nth)
         return p;
   }

   return NULL;
}

static bool elab_vlog_param_value(vlog_node_t list, tree_t g, int nth,
                                  int64_t *value)
{
   vlog_node_t p = elab_vlog_param_override(list, g, nth);
   return p != NULL && vlog_has_value(p)
      && vlog_get_const(vlog_value(p), value);
}

static tree_t elab_generic_default(tree_t g, const elab_ctx_t *ctx)
{
   // Return the default value of a generic, evaluating it if it is not
   // already a literal, or NULL if this is not possible

   if (!tree_has_value(g))
      return NULL;

   tree_t def = tree_value(g);
   switch (tree_kind(def)) {
   case T_LITERAL:
   case T_STRING:
      return def;
   default:
      break;
   }

   if (!eval_possible(def, ctx->registry, ctx->mir))
      return NULL;

   tree_t folded = eval_try_fold(ctx->jit, def, ctx->registry, NULL, NULL);
   return folded != def ? folded : NULL;
}

static bool elab_copy_all_cb(vlog_node_t v, void *ctx)
{
   return true;
}

static bool elab_vector_default(tree_t def, int64_t width, int64_t left,
                                bool up, bool try_eval, const elab_ctx_t *ctx,
                                text_buf_t *tb)
{
   // Append the Verilog four-state values for the default value of a
   // vector generic

   switch (tree_kind(def)) {
   case T_STRING:
      for (int i = 0, n = tree_chars(def); i < n; i++)
         tb_append(tb, elab_logic_char(tree_ref(tree_char(def, i))));
      return true;
   case T_REF:
      {
         tree_t decl = tree_ref(def);
         if (tree_kind(decl) == T_CONST_DECL && tree_has_value(decl))
            return elab_vector_default(tree_value(decl), width, left, up,
                                       try_eval, ctx, tb);
         else
            return false;
      }
   case T_AGGREGATE:
      {
         const int nassocs = tree_assocs(def);

         // Without known bounds only a positional aggregate can be handled
         const int size = width >= 0 ? width : nassocs;
         char *buf LOCAL = xmalloc(size + 1);
         bool *set LOCAL = xcalloc_array(MAX(size, 1), sizeof(bool));
         memset(buf, 'x', size);
         buf[size] = '\0';

         int pos = 0;
         char others = 0;
         for (int i = 0; i < nassocs; i++) {
            tree_t a = tree_assoc(def, i);
            tree_t value = tree_value(a);
            if (tree_kind(value) != T_REF
                || tree_kind(tree_ref(value)) != T_ENUM_LIT)
               goto try_eval;

            const char ch = elab_logic_char(tree_ref(value));

            int64_t lo, hi;
            switch (tree_subkind(a)) {
            case A_POS:
               lo = hi = pos++;
               break;
            case A_OTHERS:
               others = ch;
               continue;
            case A_NAMED:
               {
                  int64_t idx;
                  if (width < 0 || !folded_int(tree_name(a), &idx))
                     goto try_eval;
                  lo = hi = up ? idx - left : left - idx;
               }
               break;
            case A_RANGE:
               {
                  tree_t r = tree_range(a, 0);
                  int64_t l, rr;
                  if (width < 0 || !folded_int(tree_left(r), &l)
                      || !folded_int(tree_right(r), &rr))
                     goto try_eval;
                  lo = up ? l - left : left - l;
                  hi = up ? rr - left : left - rr;
                  if (lo > hi) {
                     const int64_t tmp = lo;
                     lo = hi;
                     hi = tmp;
                  }
               }
               break;
            default:
               goto try_eval;
            }

            if (lo < 0 || hi >= size)
               goto try_eval;

            for (int64_t j = lo; j <= hi; j++) {
               buf[j] = ch;
               set[j] = true;
            }
         }

         for (int i = 0; i < size; i++) {
            if (!set[i] && others == 0)
               goto try_eval;
            else if (!set[i])
               buf[i] = others;
         }

         tb_cat(tb, buf);
         return true;
      }
   default:
      break;
   }

 try_eval:
   if (!try_eval || !eval_possible(def, ctx->registry, ctx->mir))
      return false;

   // The result is a string or positional aggregate if it succeeded
   tree_t folded = eval_try_fold(ctx->jit, def, ctx->registry, NULL, NULL);
   if (folded == def)
      return false;

   tb_rewind(tb);
   return elab_vector_default(folded, width, left, up, false, ctx, tb);
}

static vlog_node_t elab_no_default(tree_t g, tree_t entity)
{
   error_at(tree_loc(g), "cannot evaluate default value of generic %pI of "
            "VHDL entity %pI so it must be set by a parameter override in "
            "the Verilog instance", tree_ident(g), tree_ident(entity));
   return NULL;
}

typedef struct {
   tree_t              entity;
   const int64_t      *gvals;
   const elab_ctx_t   *ctx;
} generic_env_t;

static bool elab_composite_length(tree_t r, int64_t *len,
                                  const generic_env_t *env)
{
   // The bounds may depend on a field of a record generic's default value

   if (folded_length(r, len))
      return true;

   int64_t left, right;
   if (tree_subkind(r) == RANGE_EXPR
       || !elab_eval_generic_expr(tree_left(r), env->entity, env->gvals,
                                  &left, env->ctx)
       || !elab_eval_generic_expr(tree_right(r), env->entity, env->gvals,
                                  &right, env->ctx))
      return false;

   *len = elab_range_width(r, left, right);
   return *len >= 0;
}

static int64_t elab_composite_width(type_t type, const generic_env_t *env)
{
   // Number of bits in the flattened form of a composite port, or a
   // negative value if it cannot be represented

   if (type_is_record(type)) {
      type_t base = type_base_recur(type);

      int64_t total = 0;
      for (int i = 0, n = type_fields(base); i < n; i++) {
         const int64_t w = elab_composite_width(tree_type(type_field(base, i)), env);
         if (w < 0)
            return -1;

         total += w;
      }

      return total;
   }
   else if (type_is_array(type)) {
      if (type_is_unconstrained(type))
         return -1;

      int64_t total = elab_composite_width(type_elem(type), env);
      if (total < 0)
         return -1;

      for (int i = 0, n = dimension_of(type); i < n; i++) {
         int64_t len;
         tree_t r = range_of(type, i);
         if (r == NULL || !elab_composite_length(r, &len, env))
            return -1;

         total *= len;
      }

      return total;
   }
   else if (type_is_integer(type))
      return 32;
   else if (type_eq(type_base_recur(type), ieee_type(IEEE_STD_ULOGIC)))
      return 1;
   else
      return -1;
}

static inline bool elab_is_composite_port(type_t type)
{
   return type_is_record(type)
      || (type_is_array(type) && (type_is_record(type_elem(type))
                                  || type_is_array(type_elem(type))
                                  || type_is_integer(type_elem(type))
                                  || dimension_of(type) > 1));
}

static bool elab_connect_composite(tree_t inst, tree_t eport, tree_t formal,
                                   tree_t vport, int64_t width,
                                   int64_t *offset, const generic_env_t *env);

static bool elab_connect_leaf(tree_t inst, tree_t eport, tree_t formal,
                              tree_t vport, int64_t width, int64_t *offset,
                              const generic_env_t *env)
{
   // Connect part of the flat Verilog port to this element of the record
   // where the first element is the leftmost bits

   type_t ftype = tree_type(formal);
   type_t vtype = tree_type(vport);
   type_t ptype = type_base_recur(vtype);

   tree_t actual;
   type_t atype;
   int64_t nbits = 1;

   type_t t_integer = std_type(NULL, STD_INTEGER);

   if (type_is_array(ftype) || type_is_integer(ftype)) {
      if (type_is_integer(ftype))
         nbits = 32;
      else {
         tree_t fr = range_of(ftype, 0);
         if (fr == NULL || !elab_composite_length(fr, &nbits, env))
            return false;
      }

      const int64_t hi = width - 1 - *offset;
      const int64_t lo = hi - nbits + 1;

      tree_t r = tree_new(T_RANGE);
      tree_set_subkind(r, RANGE_DOWNTO);
      tree_set_left(r, get_int_lit(eport, t_integer, hi));
      tree_set_right(r, get_int_lit(eport, t_integer, lo));
      tree_set_type(r, t_integer);
      tree_set_loc(r, tree_loc(eport));

      tree_t c = tree_new(T_CONSTRAINT);
      tree_set_subkind(c, C_INDEX);
      tree_set_loc(c, tree_loc(eport));
      tree_add_range(c, r);

      atype = type_new(T_SUBTYPE);
      type_set_base(atype, ptype);
      type_set_constraint(atype, c);

      actual = tree_new(T_ARRAY_SLICE);
      tree_set_value(actual, make_ref(vport));
      tree_add_range(actual, r);
      tree_set_type(actual, atype);
      tree_set_loc(actual, tree_loc(eport));
   }
   else {
      atype = type_elem(ptype);

      tree_t idx = tree_new(T_PARAM);
      tree_set_subkind(idx, P_POS);
      tree_set_pos(idx, 0);
      tree_set_value(idx, get_int_lit(eport, t_integer, width - 1 - *offset));
      tree_set_loc(idx, tree_loc(eport));

      actual = tree_new(T_ARRAY_REF);
      tree_set_value(actual, make_ref(vport));
      tree_add_param(actual, idx);
      tree_set_type(actual, atype);
      tree_set_loc(actual, tree_loc(eport));
   }

   *offset += nbits;

   tree_t conv = tree_new(T_CONV_FUNC);
   tree_set_loc(conv, tree_loc(eport));

   if (tree_subkind(eport) == PORT_IN) {
      tree_t func = elab_to_vhdl(atype, ftype, true);
      if (func == NULL)
         return false;

      tree_set_ref(conv, func);
      tree_set_ident(conv, tree_ident(func));
      tree_set_type(conv, type_result(tree_type(func)));
      tree_set_value(conv, actual);

      add_param(inst, conv, P_NAMED, formal);
   }
   else {
      tree_t func = elab_to_verilog(ftype, atype, true);
      if (func == NULL)
         return false;

      tree_set_ref(conv, func);
      tree_set_ident(conv, tree_ident(func));
      tree_set_type(conv, type_result(tree_type(func)));
      tree_set_value(conv, formal);

      add_param(inst, actual, P_NAMED, conv);
   }

   return true;
}

static bool elab_connect_array(tree_t inst, tree_t eport, tree_t formal,
                               tree_t vport, int64_t width, int64_t *offset,
                               int dim, int64_t *index,
                               const generic_env_t *env)
{
   type_t type = tree_type(formal);

   if (dim == dimension_of(type)) {
      tree_t ref = tree_new(T_ARRAY_REF);
      tree_set_value(ref, formal);
      tree_set_type(ref, type_elem(type));
      tree_set_loc(ref, tree_loc(eport));

      for (int i = 0; i < dim; i++) {
         tree_t idx = tree_new(T_PARAM);
         tree_set_subkind(idx, P_POS);
         tree_set_pos(idx, i);
         tree_set_value(idx, get_int_lit(eport, index_type_of(type, i),
                                         index[i]));
         tree_set_loc(idx, tree_loc(eport));
         tree_add_param(ref, idx);
      }

      return elab_connect_composite(inst, eport, ref, vport, width, offset, env);
   }

   tree_t r = range_of(type, dim);
   int64_t left, right;
   if (tree_subkind(r) == RANGE_EXPR
       || !elab_eval_generic_expr(tree_left(r), env->entity, env->gvals,
                                  &left, env->ctx)
       || !elab_eval_generic_expr(tree_right(r), env->entity, env->gvals,
                                  &right, env->ctx))
      return false;
   else if (elab_range_width(r, left, right) == 0)
      return true;

   const int64_t step = tree_subkind(r) == RANGE_DOWNTO ? -1 : 1;
   for (int64_t i = left;; i += step) {
      index[dim] = i;
      if (!elab_connect_array(inst, eport, formal, vport, width, offset,
                              dim + 1, index, env))
         return false;
      else if (i == right)
         break;
   }

   return true;
}

static bool elab_connect_composite(tree_t inst, tree_t eport, tree_t formal,
                                   tree_t vport, int64_t width, int64_t *offset,
                              const generic_env_t *env)
{
   type_t type = tree_type(formal);

   if (type_is_record(type)) {
      type_t base = type_base_recur(type);

      for (int i = 0, n = type_fields(base); i < n; i++) {
         tree_t f = type_field(base, i);

         tree_t ref = tree_new(T_RECORD_REF);
         tree_set_value(ref, formal);
         tree_set_ident(ref, tree_ident(f));
         tree_set_ref(ref, f);
         tree_set_type(ref, tree_type(f));
         tree_set_loc(ref, tree_loc(eport));

         if (!elab_connect_composite(inst, eport, ref, vport, width, offset, env))
            return false;
      }

      return true;
   }
   else if (elab_is_composite_port(type)) {
      int64_t index[4];
      assert(dimension_of(type) <= ARRAY_LEN(index));
      return elab_connect_array(inst, eport, formal, vport, width, offset,
                                0, index, env);
   }
   else
      return elab_connect_leaf(inst, eport, formal, vport, width, offset, env);
}

static bool elab_is_simple_generic(type_t type)
{
   // Other types have no Verilog equivalent and can only take their default

   return type_is_real(type) || type_eq(type, std_type(NULL, STD_STRING))
      || elab_is_vector_generic(type) || type_is_integer(type)
      || elab_is_enum_generic(type) || elab_is_logic_generic(type)
      || type_eq(type, std_type(NULL, STD_BOOLEAN));
}

static bool elab_verilog_port_open(vlog_node_t inst, tree_t eport, int pos);

static vlog_node_t elab_vhdl_shim_module(vlog_node_t list, tree_t entity,
                                         const elab_ctx_t *ctx)
{
   // Generate a Verilog module with the same ports as the VHDL entity
   // which can be instantiated from Verilog and bound to the entity

   // The module name must differ from the entity and from the shims for
   // other instance lists as it also names the unit and arena
   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "module \\%s$%u ", istr(vlog_ident(list)), (*ctx->nshims)++);

   // An override for a name that is not a generic of the entity is
   // ignored with a warning
   const int noverrides = vlog_params(list);
   LOCAL_BIT_MASK extra;
   mask_init(&extra, MAX(noverrides, 1));
   int nextra = 0;
   for (int i = 0; i < noverrides; i++) {
      vlog_node_t p = vlog_param(list, i);
      if (!vlog_has_ident(p))
         continue;

      bool found = false;
      for (int j = 0; j < tree_generics(entity) && !found; j++) {
         tree_t g = tree_generic(entity, j);
         found = elab_vlog_name_match(vlog_ident(p), tree_ident(g));
      }

      if (!found) {
         warn_at(vlog_loc(p), "parameter %pQ not found in VHDL entity %pI, "
                 "ignoring the override", vlog_ident(p), tree_ident(entity));
         mask_set(&extra, i);
         nextra++;
      }
   }

   // Each VHDL generic becomes a Verilog parameter
   const int ngenerics = tree_generics(entity);
   int64_t *gvals LOCAL = xcalloc_array(MAX(ngenerics, 1), sizeof(int64_t));
   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(entity, i);
      type_t type = tree_type(g);

      if (tree_class(g) != C_CONSTANT) {
         error_at(tree_loc(g), "generic %pI of VHDL entity %pI is not a "
                  "constant", tree_ident(g), tree_ident(entity));
         return NULL;
      }

      LOCAL_TEXT_BUF nametb = tb_new();
      if (!elab_vlog_name(list, g, nametb))
         return NULL;

      const char *name = tb_get(nametb);

      tb_printf(tb, "%s ", i == 0 ? "#(parameter" : ", parameter");

      const bool overridden =
         elab_vlog_param_override(list, g, i) != NULL;

      if (type_is_real(type)) {
         tb_printf(tb, "real %s", name);

         tree_t def = overridden ? NULL : elab_generic_default(g, ctx);
         if (def != NULL && tree_kind(def) == T_LITERAL
             && tree_subkind(def) == L_REAL) {
            char buf[64];
            checked_sprintf(buf, sizeof(buf), "%.17g", tree_dval(def));
            tb_printf(tb, " = %s%s", buf,
                      strpbrk(buf, ".en") == NULL ? ".0" : "");
         }
         else if (!overridden && tree_has_value(g))
            return elab_no_default(g, entity);
      }
      else if (type_eq(type, std_type(NULL, STD_STRING))) {
         tb_printf(tb, "%s", name);

         tree_t str = overridden ? NULL : elab_generic_default(g, ctx);
         if (str != NULL && tree_kind(str) == T_STRING) {
            tb_cat(tb, " = \"");
            for (int j = 0, n = tree_chars(str); j < n; j++) {
               const int ch = assume_int(tree_char(str, j));
               if (ch == '"' || ch == '\\')
                  tb_append(tb, '\\');
               if (ch >= ' ' && ch < 127)
                  tb_append(tb, ch);
            }
            tb_append(tb, '"');
         }
         else if (!overridden && tree_has_value(g))
            return elab_no_default(g, entity);
      }
      else if (elab_is_logic_generic(type)) {
         tb_printf(tb, "[0:0] %s", name);

         tree_t def = overridden || !tree_has_value(g) ? NULL : tree_value(g);
         if (def != NULL && tree_kind(def) == T_REF && tree_has_ref(def)
             && tree_kind(tree_ref(def)) == T_ENUM_LIT)
            tb_printf(tb, " = 1'b%c", elab_logic_char(tree_ref(def)));
         else if (def != NULL)
            return elab_no_default(g, entity);
      }
      else if (elab_is_vector_generic(type)) {
         int64_t left = 0, right, width = -1;
         tree_t r = NULL;
         if (!type_is_unconstrained(type) && (r = range_of(type, 0)) != NULL
             && elab_eval_generic_expr(tree_left(r), entity, gvals, &left, ctx)
             && elab_eval_generic_expr(tree_right(r), entity, gvals, &right,
                                       ctx)) {
            width = elab_range_width(r, left, right);
            if (width == 0) {
               error_at(tree_loc(g), "generic %pI of VHDL entity %pI has a "
                        "null range which cannot be set from Verilog",
                        tree_ident(g), tree_ident(entity));
               return NULL;
            }
         }

         if (width < 0 && overridden) {
            // An unconstrained generic takes the width of the actual
            vlog_node_t o = elab_vlog_param_override(list, g, i);
            if (o != NULL && vlog_has_value(o)) {
               vlog_node_t val = vlog_value(o);
               number_t bnum;
               if (vlog_kind(val) == V_NUMBER)
                  width = vlog_width(val);
               else if (elab_vlog_binary_string(val, &bnum))
                  width = number_width(bnum);
            }
         }

         LOCAL_TEXT_BUF bits = tb_new();
         const bool have_def = tree_has_value(g)
            && elab_vector_default(tree_value(g), width, left,
                                   width >= 0 && r != NULL
                                   && tree_subkind(r) == RANGE_TO,
                                   true, ctx, bits);

         if (!have_def && !overridden && tree_has_value(g))
            return elab_no_default(g, entity);
         else if (width < 0 && have_def)
            width = tb_len(bits);
         else if (width < 0) {
            error_at(tree_loc(g), "generic %pI of VHDL entity %pI must have "
                     "constant bounds or a default value to be set from "
                     "Verilog", tree_ident(g), tree_ident(entity));
            return NULL;
         }

         tb_printf(tb, "[%"PRIi64":0] %s", width - 1, name);

         if (have_def)
            tb_printf(tb, " = %d'b%s", (int)tb_len(bits), tb_get(bits));
      }
      else if (type_is_integer(type) || elab_is_enum_generic(type)
               || type_eq(type, std_type(NULL, STD_BOOLEAN))) {
         tb_cat(tb, name);

         if (overridden)
            (void)elab_vlog_param_value(list, g, i, &gvals[i]);
         else if (tree_has_value(g)) {
            bool b;
            tree_t def;
            if (elab_eval_generic_expr(tree_value(g), entity, gvals,
                                       &gvals[i], ctx))
               tb_printf(tb, " = %"PRIi64, gvals[i]);
            else if (folded_bool(tree_value(g), &b)) {
               gvals[i] = b;
               tb_printf(tb, " = %d", b);
            }
            else if ((def = elab_generic_default(g, ctx)) != NULL
                     && folded_int(def, &gvals[i]))
               tb_printf(tb, " = %"PRIi64, gvals[i]);
            else if (def != NULL && folded_bool(def, &b)) {
               gvals[i] = b;
               tb_printf(tb, " = %d", b);
            }
            else
               return elab_no_default(g, entity);
         }
      }
      else if (!overridden && tree_has_value(g))
         tb_printf(tb, "%s = 0", name);   // Keeps its default value
      else {
         error_at(tree_loc(g), "only generics of integer, BOOLEAN, REAL, "
                  "STRING, or bit vector type are supported for mixed "
                  "language instantiation");
         return NULL;
      }

      if (i == ngenerics - 1 && nextra == 0)
         tb_cat(tb, ") ");
   }

   for (int i = 0, n = 0; i < noverrides; i++) {
      if (!mask_test(&extra, i))
         continue;

      tb_printf(tb, "%s \\%s = 0", ngenerics + n == 0 ? "#(parameter"
                : ", parameter", istr(vlog_ident(vlog_param(list, i))));

      if (++n == nextra)
         tb_cat(tb, ") ");
   }

   tb_append(tb, '(');

   assert(vlog_stmts(list) > 0);
   vlog_node_t first = vlog_stmt(list, 0);

   const generic_env_t env = { entity, gvals, ctx };

   const int nports = tree_ports(entity);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(entity, i);

      const char *dir;
      switch (tree_subkind(p)) {
      case PORT_IN:  dir = "input"; break;
      case PORT_OUT:
      case PORT_BUFFER: dir = "output"; break;
      case PORT_INOUT: dir = "inout"; break;
      default:
         error_at(tree_loc(p), "only input, output, buffer, and inout ports "
                  "are supported for mixed language instantiation");
         return NULL;
      }

      type_t type = tree_type(p);

      char range[64] = "";
      if (type_is_integer(type))
         checked_sprintf(range, sizeof(range), " [31:0]");
      else if (elab_is_composite_port(type)) {
         // Reported when the ports are connected if it cannot be flattened
         const int64_t width = elab_composite_width(type, &env);
         if (width > 0)
            checked_sprintf(range, sizeof(range), " [%"PRIi64":0]", width - 1);
      }
      else if (type_is_array(type)) {
         int64_t left, right;
         tree_t r;
         if (type_is_unconstrained(type) || (r = range_of(type, 0)) == NULL) {
            error_at(tree_loc(p), "port %pI of VHDL entity %pI must have "
                     "constant bounds to be instantiated from Verilog",
                     tree_ident(p), tree_ident(entity));
            return NULL;
         }
         else if (!elab_eval_generic_expr(tree_left(r), entity, gvals, &left,
                                          ctx)
                  || !elab_eval_generic_expr(tree_right(r), entity, gvals,
                                             &right, ctx)
                  || elab_range_width(r, left, right) < 0) {
            error_at(tree_loc(p), "cannot compute the bounds of port %pI of "
                     "VHDL entity %pI which may only depend on integer and "
                     "BOOLEAN generics to be instantiated from Verilog",
                     tree_ident(p), tree_ident(entity));
            return NULL;
         }
         else if (elab_range_width(r, left, right) == 0) {
            // A zero-width port left open in every instance has no Verilog
            // net so the shim declares a placeholder; this is allowed even
            // when the port has no default value.
            bool all_open = true;
            for (int j = 0; all_open && j < vlog_stmts(list); j++)
               all_open = elab_verilog_port_open(vlog_stmt(list, j), p, i);

            if (!all_open) {
               error_at(tree_loc(p), "port %pI of VHDL entity %pI has a null "
                        "range which cannot be instantiated from Verilog",
                        tree_ident(p), tree_ident(entity));
               return NULL;
            }

            left = right = 0;
         }

         checked_sprintf(range, sizeof(range), " [%"PRIi64":%"PRIi64"]",
                         left, right);
      }

      LOCAL_TEXT_BUF name = tb_new();
      if (!elab_vlog_name(first, p, name))
         return NULL;

      if (type_is_real(type))
         tb_printf(tb, "%s%s real %s", i > 0 ? ", " : "", dir, tb_get(name));
      else
         tb_printf(tb, "%s%s wire%s %s", i > 0 ? ", " : "", dir, range,
                   tb_get(name));
   }

   tb_cat(tb, ");\nendmodule\n");

   const int base_errors = error_count();

   // The parser allocates objects in its own arena so set aside the one
   // used for the elaborated design while it runs
   object_arena_t *saved = detach_global_arena();

   file_ref_t file_ref = loc_file_ref("<vhdl-entity-shim>", NULL);
   input_from_buffer(tb_get(tb), tb_len(tb), file_ref, SOURCE_VERILOG);

   vlog_node_t mod = vlog_parse();
   if (mod != NULL && vlog_parse() != NULL   // Consume end of file
       && error_count() == base_errors)
      fatal_trace("more than one module in generated shim");

   if (mod != NULL && error_count() == base_errors) {
      vlog_check(mod);
      if (error_count() == base_errors)
         vlog_simp(mod);
   }

   freeze_global_arena();
   attach_global_arena(saved);

   if (error_count() != base_errors)
      return NULL;

   // Copy into the arena for the elaborated design so that it does not
   // depend on a unit that cannot be loaded from a library
   return vlog_copy(mod, elab_copy_all_cb, NULL);
}

static bool elab_verilog_port_open(vlog_node_t inst, tree_t eport, int pos)
{
   // True if this instance has no connection for the VHDL port

   const int nparams = vlog_params(inst);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t conn = vlog_param(inst, i);
      if (vlog_has_ident(conn)
          ? elab_vlog_name_match(vlog_ident(conn), tree_ident(eport))
          : i == pos)
         return !vlog_has_value(conn);
   }

   return true;
}

static tree_t elab_enum_string_literal(tree_t g, type_t type, vlog_node_t d)
{
   // A string parameter whose text is the name of a literal of an
   // enumeration generic selects that literal

   if (!type_is_enum(type) || type_eq(type, ieee_type(IEEE_STD_ULOGIC)))
      return NULL;

   LOCAL_TEXT_BUF tb = tb_new();
   if (!elab_vlog_string_value(d, tb) || tb_len(tb) == 0)
      return NULL;

   type_t base = type_base_recur(type);
   const int nlits = type_enum_literals(base);
   ident_t name = ident_new(tb_get(tb));
   for (int i = 0; i < nlits; i++) {
      if (ident_casecmp(tree_ident(type_enum_literal(base, i)), name))
         return get_enum_lit(g, type, i);
   }

   return NULL;
}

static void elab_vhdl_in_verilog(tree_t entity, vlog_node_t inst_v,
                                 vlog_node_t list, const elab_instance_t *ei,
                                 elab_ctx_t *ctx)
{
   // Instantiate the VHDL entity inside the shim block and connect its
   // ports to the ports of the shim

   ident_t name = ident_rfrom(tree_ident(entity), '.') ?: tree_ident(entity);

   tree_t inst = tree_new(T_INSTANCE);
   tree_set_ident(inst, name);
   tree_set_loc(inst, tree_loc(entity));
   tree_set_class(inst, C_ENTITY);
   tree_set_ref(inst, entity);

   const int ngenerics = tree_generics(entity);
   int64_t *gvals LOCAL = xcalloc_array(MAX(ngenerics, 1), sizeof(int64_t));
   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(entity, i);
      type_t type = tree_type(g);

      tree_t value = NULL;
      const int ndecls = elab_is_simple_generic(type) ? vlog_decls(ei->body) : 0;
      for (int j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(ei->body, j);
         if (vlog_kind(d) != V_LOCALPARAM
             || !elab_vlog_name_match(vlog_ident(d), tree_ident(g)))
            continue;

         int64_t ival;
         double dval;
         if (type_is_real(type)) {
            if (!elab_vlog_real_value(d, &dval)) {
               error_at(tree_loc(g), "value of parameter %pQ is not a "
                        "constant real", vlog_ident(d));
               return;
            }

            value = get_real_lit(g, type, dval);
         }
         else if (type_eq(type, std_type(NULL, STD_STRING))) {
            LOCAL_TEXT_BUF tb = tb_new();
            if (!elab_vlog_string_value(d, tb)) {
               error_at(tree_loc(g), "value of parameter %pQ is not a "
                        "constant string", vlog_ident(d));
               return;
            }

            value = tree_new(T_STRING);
            tree_set_loc(value, tree_loc(g));

            type_t elem = type_base_recur(type_elem(type));
            const char *str = tb_get(tb);
            for (int k = 0; k < tb_len(tb); k++) {
               tree_t lit = type_enum_literal(elem, (unsigned char)str[k]);
               tree_add_char(value, make_ref(lit));
            }

            tree_set_type(value, subtype_for_string(value, type));
         }
         else if (elab_is_logic_generic(type)) {
            number_t num;
            if (!elab_vlog_number(d, &num)) {
               error_at(tree_loc(g), "value of parameter %pQ is not a "
                        "constant vector", vlog_ident(d));
               return;
            }

            const char lname[] =
               { '\'', toupper_iso88591("01zx"[number_bit(num, 0)]), '\'', 0 };
            type_t base = type_base_recur(type);
            for (int l = 0, n = type_enum_literals(base); l < n; l++) {
               tree_t it = type_enum_literal(base, l);
               if (strcmp(istr(tree_ident(it)), lname) == 0) {
                  value = make_ref(it);
                  break;
               }
            }
            assert(value != NULL);
         }
         else if (elab_is_vector_generic(type)) {
            number_t num;
            bool have_num = false;
            vlog_node_t o = elab_vlog_param_override(list, g, i);
            if (o != NULL && vlog_has_value(o))
               have_num = elab_vlog_binary_string(vlog_value(o), &num);
            if (!have_num && !elab_vlog_number(d, &num)) {
               error_at(tree_loc(g), "value of parameter %pQ is not a "
                        "constant vector", vlog_ident(d));
               return;
            }

            type_t elem = type_base_recur(type_elem(type));
            const bool is_bit = type_eq(elem, std_type(NULL, STD_BIT));

            // The override takes the width of the parameter as in a
            // Verilog assignment unless the generic is unconstrained
            const unsigned nbits = number_width(num);
            const unsigned width =
               type_is_unconstrained(type) ? nbits : vlog_width(d);
            const vlog_logic_t ext =
               number_signed(num) ? number_bit(num, nbits - 1) : LOGIC_0;

            value = tree_new(T_STRING);
            tree_set_loc(value, tree_loc(g));

            for (int k = width - 1; k >= 0; k--) {
               const vlog_logic_t bit = k < nbits ? number_bit(num, k) : ext;
               const char ch = "01zx"[bit];
               if (is_bit && ch != '0' && ch != '1') {
                  error_at(tree_loc(g), "parameter %pQ has undefined bits "
                           "which cannot be converted to type %pT",
                           vlog_ident(d), type);
                  return;
               }

               const char lname[] = { '\'', toupper_iso88591(ch), '\'', 0 };
               tree_t lit = NULL;
               for (int l = 0, n = type_enum_literals(elem); l < n; l++) {
                  tree_t it = type_enum_literal(elem, l);
                  if (strcmp(istr(tree_ident(it)), lname) == 0) {
                     lit = it;
                     break;
                  }
               }
               assert(lit != NULL);

               tree_add_char(value, make_ref(lit));
            }

            tree_set_type(value, subtype_for_string(value, type));
         }
         else if ((value = elab_enum_string_literal(g, type, d)) != NULL)
            ;
         else if (!vlog_get_const(d, &ival)) {
            error_at(tree_loc(g), "value of parameter %pQ is not a defined "
                     "constant", vlog_ident(d));
            return;
         }
         else if (type_is_integer(type))
            value = get_int_lit(g, type, ival);
         else if (elab_is_enum_generic(type)) {
            value = get_discrete_lit(g, type, ival);
            if (value == NULL) {
               error_at(tree_loc(g), "value %"PRIi64" of parameter %pQ is out "
                        "of range for type %pT", ival, vlog_ident(d), type);
               return;
            }
         }
         else
            value = get_enum_lit(g, type, ival != 0);
         break;
      }

      if (value == NULL && tree_has_value(g))
         value = tree_value(g);
      else if (value == NULL) {
         error_at(tree_loc(g), "missing value for generic %pI with no "
                  "default", tree_ident(g));
         return;
      }

      tree_t map = tree_new(T_PARAM);
      tree_set_loc(map, tree_loc(g));
      tree_set_subkind(map, P_POS);
      tree_set_pos(map, i);
      tree_set_value(map, value);

      tree_add_genmap(inst, map);

      bool bval;
      if (!folded_int(value, &gvals[i]) && folded_bool(value, &bval))
         gvals[i] = bval;
      else if (tree_kind(value) == T_REF && tree_has_ref(value)
               && tree_kind(tree_ref(value)) == T_ENUM_LIT)
         gvals[i] = tree_pos(tree_ref(value));
   }

   const generic_env_t env = { entity, gvals, ctx };

   const int nports = tree_ports(entity);
   assert(tree_ports(ei->block) == nports);

   bool have_named = false;
   for (int i = 0; i < nports; i++) {
      tree_t eport = tree_port(entity, i);
      tree_t vport = tree_port(ei->block, i);

      type_t btype = tree_type(eport);
      type_t vtype = tree_type(vport);

      if (tree_subkind(eport) == PORT_IN && tree_has_value(eport)
          && elab_verilog_port_open(inst_v, eport, i)) {
         // Leave the port open so that it takes its default value
         have_named = true;
         continue;
      }

      if (type_is_array(btype)) {
         tree_t r = range_of(btype, 0);
         int64_t l, rr;
         if (r != NULL
             && elab_eval_generic_expr(tree_left(r), entity, gvals, &l, ctx)
             && elab_eval_generic_expr(tree_right(r), entity, gvals, &rr, ctx)
             && elab_range_width(r, l, rr) == 0
             && elab_verilog_port_open(inst_v, eport, i)) {
            // The shim has only a placeholder net for a zero-width open
            // port.  An input needs an empty actual to match its length;
            // an output may simply be left open.
            if (tree_subkind(eport) == PORT_IN) {
               tree_t empty = tree_new(T_STRING);
               tree_set_loc(empty, tree_loc(eport));
               tree_set_type(empty, btype);
               add_param(inst, empty, P_NAMED, make_ref(eport));
            }
            have_named = true;
            continue;
         }
      }

      if (tree_subkind(eport) != PORT_INOUT
          && type_is_real(btype) && type_is_real(vtype)) {
         if (have_named)
            add_param(inst, make_ref(vport), P_NAMED, make_ref(eport));
         else
            add_param(inst, make_ref(vport), P_POS, NULL);
         continue;
      }

      if (elab_is_composite_port(btype)
          && elab_composite_width(btype, &env) > 0) {
         if (tree_subkind(eport) == PORT_INOUT) {
            error_at(tree_loc(eport), "sorry, inout port %pI with composite "
                     "type cannot be instantiated from Verilog",
                     tree_ident(eport));
            return;
         }

         int64_t offset = 0;
         if (!elab_connect_composite(inst, eport, make_ref(eport), vport,
                                     elab_composite_width(btype, &env), &offset,
                                     &env)) {
            error_at(tree_loc(eport), "cannot connect Verilog net to VHDL "
                     "port %pI with type %pT", tree_ident(eport), btype);
            return;
         }

         have_named = true;
         continue;
      }

      tree_t conv = tree_new(T_CONV_FUNC);
      tree_set_loc(conv, tree_loc(eport));

      if (tree_subkind(eport) == PORT_INOUT) {
         // Convert in both directions
         tree_t in_func = elab_to_vhdl(vtype, btype, true);
         tree_t out_func = elab_to_verilog(btype, vtype, true);
         if (in_func == NULL || out_func == NULL) {
            error_at(tree_loc(eport), "cannot connect Verilog net to VHDL "
                     "inout port %pI with type %pT", tree_ident(eport), btype);
            return;
         }

         tree_set_ref(conv, in_func);
         tree_set_ident(conv, tree_ident(in_func));
         tree_set_type(conv, type_result(tree_type(in_func)));
         tree_set_value(conv, make_ref(vport));

         tree_t oconv = tree_new(T_CONV_FUNC);
         tree_set_loc(oconv, tree_loc(eport));
         tree_set_ref(oconv, out_func);
         tree_set_ident(oconv, tree_ident(out_func));
         tree_set_type(oconv, type_result(tree_type(out_func)));
         tree_set_value(oconv, make_ref(eport));

         add_param(inst, conv, P_NAMED, oconv);
         have_named = true;
      }
      else if (tree_subkind(eport) == PORT_IN) {
         tree_t func = elab_to_vhdl(vtype, btype, true);
         if (func == NULL) {
            error_at(tree_loc(eport), "cannot connect Verilog net to VHDL "
                     "input port %pI with type %pT", tree_ident(eport), btype);
            return;
         }

         tree_set_ref(conv, func);
         tree_set_ident(conv, tree_ident(func));
         tree_set_type(conv, type_result(tree_type(func)));
         tree_set_value(conv, make_ref(vport));

         if (have_named)
            add_param(inst, conv, P_NAMED, make_ref(eport));
         else
            add_param(inst, conv, P_POS, NULL);
      }
      else {
         tree_t func = elab_to_verilog(btype, vtype, true);
         if (func == NULL) {
            error_at(tree_loc(eport), "cannot connect VHDL output port %pI "
                     "with type %pT to Verilog net", tree_ident(eport), btype);
            return;
         }

         tree_set_ref(conv, func);
         tree_set_ident(conv, tree_ident(func));
         tree_set_type(conv, type_result(tree_type(func)));
         tree_set_value(conv, make_ref(eport));

         add_param(inst, make_ref(vport), P_NAMED, conv);
         have_named = true;
      }
   }

   // The shim block is lowered to MIR and has no VHDL parent unit so
   // create a placeholder that exposes its port variables to the entity
   ident_t qual = ctx->cloned;
   assert(qual != NULL);

   mir_shape_t *shape = mir_get_shape(ctx->mir, qual);
   assert(shape != NULL);

   int *slots LOCAL = xmalloc_array(nports, sizeof(int));
   for (int i = 0; i < nports; i++) {
      slots[i] = mir_find_slot(shape, tree_ident(tree_port(ctx->out, i)));
      assert(slots[i] >= 0);
   }

   ctx->lowered = lower_verilog_parent(ctx->registry, qual, ctx->dotted,
                                       ctx->out, slots);

   tree_t arch = elab_pick_arch(entity, tree_loc(entity), ctx);
   elab_architecture(inst, arch, ctx);

   ctx->lowered = NULL;   // Placeholder is never emitted
}

static void elab_verilog_vhdl_instance_list(vlog_node_t v, tree_t entity,
                                            const elab_ctx_t *ctx)
{
   v = elab_resolve_param_hrefs(v, ctx);

   vlog_node_t shim = elab_vhdl_shim_module(v, entity, ctx);
   if (shim == NULL)
      return;

   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t inst = vlog_stmt(v, i);
      assert(vlog_kind(inst) == V_MOD_INST);

      if (vlog_ranges(inst) == 0) {
         elab_verilog_module(NULL, vlog_ident(inst), shim, v, inst, entity,
                             ctx);
         continue;
      }

      const int count = elab_instance_array_count(inst);
      for (int j = 0; j < count; j++) {
         vlog_node_t elem = elab_array_element(inst, j, count);
         elab_verilog_module(NULL, vlog_ident(elem), shim, v, elem, entity,
                             ctx);
      }
   }
}

static void elab_gen_check_cb(vlog_node_t v, void *ctx)
{
   vlog_node_t *found = ctx;

   if (*found != NULL)
      return;

   switch (vlog_kind(v)) {
   case V_HIER_REF:
   case V_MOD_REF:
   case V_DEFPARAM:
   case V_FUNC_DECL:
   case V_TASK_DECL:
   case V_CLASS_DECL:
   case V_CONSTRUCTOR:
   case V_DPI_EXPORT:
      *found = v;
      break;
   default:
      break;
   }
}

typedef enum {
   GEN_SHARE_OFF,       // Lower every iteration of a loop separately
   GEN_SHARE_ON,        // Share the body of loops which allow it
   GEN_SHARE_FORCE,     // Share every loop which has a cacheable body
   GEN_SHARE_ITER,      // Runtime genvar but one body per iteration
} gen_share_mode_t;

static gen_share_mode_t elab_gen_share_mode(void)
{
   static int mode = -1;
   if (mode == -1) {
      const char *env = getenv("NVC_GEN_SHARE");
      if (env == NULL || strcmp(env, "on") == 0)
         mode = GEN_SHARE_ON;
      else if (strcmp(env, "off") == 0)
         mode = GEN_SHARE_OFF;
      else if (strcmp(env, "force") == 0)
         mode = GEN_SHARE_FORCE;
      else if (strcmp(env, "iter") == 0)
         mode = GEN_SHARE_ITER;
      else
         fatal("invalid value '%s' for NVC_GEN_SHARE: expected off, on, "
               "force or iter", env);
   }

   return mode;
}

static bool elab_gen_cacheable(vlog_node_t tmpl, const elab_ctx_t *ctx,
                               vlog_node_t *where)
{
   // A generate block may share its body with the same block of other
   // instances of the enclosing body if nothing in it depends on where
   // it is in the hierarchy

   *where = NULL;

   if (ctx->cloned == NULL || ctx->cover != NULL)
      return false;

   ident_t id = vlog_ident(tmpl);
   for (unsigned i = 0; i < ctx->ndefparams; i++) {
      if (ctx->defparams[i].npath > 0
          && ctx->defparams[i].path[0] == ident_until(id, '['))
         return false;
   }

   vlog_node_t cached = hash_get(ctx->gencheck, tmpl);
   if (cached != NULL) {
      *where = cached == tmpl ? NULL : cached;
      return cached == tmpl;
   }

   vlog_node_t found = NULL;
   vlog_visit(tmpl, elab_gen_check_cb, &found);

   hash_put(ctx->gencheck, tmpl, found ?: tmpl);
   *where = found;
   return found == NULL;
}

static void elab_verilog_gen_block(vlog_node_t tmpl, vlog_node_t genvar,
                                   int32_t index, bool shared,
                                   const elab_ctx_t *ctx)
{
   // Elaborate the block tmpl or, if genvar is not NULL, the iteration of
   // a for-generate loop where genvar has the value index.  If shared
   // then the genvar is a variable of the body which is lowered once for
   // all iterations.

   const bool one_body = shared && elab_gen_share_mode() != GEN_SHARE_ITER;

   const elab_gen_key_t key = {
      .parent    = ctx->cloned,
      .block     = tmpl,
      .index     = one_body ? 0 : index,
      .has_index = genvar != NULL && !one_body,
   };

   elab_gen_entry_t *ge = NULL;
   vlog_node_t unused;
   const bool cacheable = shared || elab_gen_cacheable(tmpl, ctx, &unused);
   if (cacheable)
      ge = ghash_get(ctx->gencache, &key);

   vlog_node_t v;
   if (ge != NULL)
      v = ge->src;
   else if (shared) {
      v = vlog_generate_shared(tmpl, genvar, ctx->cloned);
      vlog_fold(v, ctx->mir, ctx->jit);
   }
   else if (genvar != NULL) {
      ident_t prefix = cacheable ? ctx->cloned : ctx->dotted;
      v = vlog_generate_instance(tmpl, genvar, index, prefix);
      vlog_fold(v, ctx->mir, ctx->jit);
   }
   else
      v = tmpl;

   ident_t id = vlog_ident(v);
   if (shared)
      id = ident_sprintf("%s[%d]", istr(id), index);

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, id);
   tree_set_loc(b, vlog_loc(v));

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);

   ident_t ndotted = ident_prefix(ctx->dotted, id, '.');

   elab_ctx_t new_ctx = {
      .out    = b,
      .dotted = ndotted,
   };
   elab_inherit_context(&new_ctx, ctx);

   // The hierarchical name of an instance in the block, which an instance
   // clause of a configuration names, goes through the block (33.4.1.6)
   if (ctx->config != NULL) {
      new_ctx.cfg_path = ident_prefix(ctx->cfg_path, id, '.');
      new_ctx.cfg_liblist = vlog_config_effective_liblist(
         ctx->config, new_ctx.cfg_path, NULL, ctx->cfg_liblist);
   }

   new_ctx.defparams  = ctx->defparams;
   new_ctx.ndefparams = ctx->ndefparams;

   if (ctx->ndefparams > 0) {
      // A path through the block continues inside it
      elab_defparam_t *all =
         pool_malloc(ctx->pool, 2 * ctx->ndefparams * sizeof(elab_defparam_t));
      unsigned nall = 0;
      for (unsigned i = 0; i < ctx->ndefparams; i++) {
         const elab_defparam_t *dp = &(ctx->defparams[i]);
         all[nall++] = *dp;
         if (dp->npath > 1 && dp->path[0] == id) {
            *dp->passed = true;
            all[nall] = *dp;
            all[nall].path++;
            all[nall].npath--;
            nall++;
         }
      }

      new_ctx.defparams = all;
      new_ctx.ndefparams = nall;
   }

   vlog_node_t body;
   if (ge != NULL)
      body = ge->body;
   else {
      ident_t id2 = ident_prefix(cacheable ? ctx->cloned : ctx->dotted,
                                 one_body ? vlog_ident(v) : id, '%');

      // The branches of a conditional generate construct may have the
      // same name and more than one of them has a body when the
      // enclosing body is shared by the iterations of a loop
      void *count = hash_get(ctx->genids, id2);
      hash_put(ctx->genids, id2, (void *)((uintptr_t)count + 1));
      if (count != NULL)
         id2 = ident_sprintf("%s#%u", istr(id2), (unsigned)(uintptr_t)count);

      vlog_set_instance_scope(NULL);
      body = vlog_new_instance(v, NULL, id2);
      if (ctx->dp_home != NULL)
         vlog_set_sv_std(body, vlog_sv_std((vlog_node_t)ctx->dp_home));
      if (shared)
         vlog_set_flags(body, VLOG_F_GEN_SHARED);
      vlog_fold(body, ctx->mir, ctx->jit);
   }

   unsigned nbody = 0;
   const int nbstmts = vlog_stmts(body);
   for (int i = 0; i < nbstmts; i++) {
      if (vlog_kind(vlog_stmt(body, i)) == V_DEFPARAM)
         nbody++;
   }

   if (nbody > 0) {
      // The last defparam in a module for a parameter takes effect
      elab_defparam_t *all = pool_malloc(
         ctx->pool, (new_ctx.ndefparams + nbody) * sizeof(elab_defparam_t));
      unsigned nown = 0;
      elab_collect_defparams(body, all, &nown, ctx, ctx->dp_home);

      // The name of the block containing the defparam may start the path
      for (unsigned i = 0; i < nown; i++) {
         elab_defparam_t *dp = &(all[i]);
         if (dp->npath > 1 && dp->path[0] == id) {
            dp->path++;
            dp->npath--;
         }
      }

      unsigned nall = 0;
      elab_defparam_t *merged = pool_malloc(
         ctx->pool, (new_ctx.ndefparams + nown) * sizeof(elab_defparam_t));
      unsigned next = 0;
      for (unsigned i = 0; i < new_ctx.ndefparams; i++) {
         const elab_defparam_t *dp = &(new_ctx.defparams[i]);
         for (; next < nown && dp->home == all[next].home
                 && all[next].line < dp->line; next++)
            merged[nall++] = all[next];
         merged[nall++] = *dp;
      }
      for (; next < nown; next++)
         merged[nall++] = all[next];

      new_ctx.defparams = merged;
      new_ctx.ndefparams = nall;
   }

   elab_cover_inst(&new_ctx, ident_until(id, '['), CSCOPE_INSTANCE, NULL);

   tree_t wrap, block;
   if (ge != NULL) {
      wrap = ge->wrap;
      block = ge->block;
   }
   else {
      wrap = tree_new(T_VERILOG);
      tree_set_ident(wrap, one_body ? vlog_ident(v) : id);
      tree_set_loc(wrap, vlog_loc(body));
      tree_set_vlog(wrap, body);

      block = tree_new(T_BLOCK);
      tree_set_loc(block, vlog_loc(v));
      tree_set_ident(block, ndotted);

      vlog_trans(body, block);

      vlog_cover_block(body, ctx->cover, new_ctx.cscope);

      const elab_island_find_t find = { &new_ctx, body };
      vlog_island_set_find_mod(elab_island_find_mod, (void *)&find);
      vlog_lower_instance(ctx->mir, body, ctx->cloned, block, ctx->cover,
                          new_ctx.cscope);
      vlog_island_set_find_mod(NULL, NULL);
      ctx->stats->gen_bodies++;

      elab_gen_body_t gb = { .block = v, .body = body, .where = b };
      APUSH(*ctx->gen_bodies, gb);

      if (cacheable) {
         ge = pool_calloc(ctx->pool, sizeof(elab_gen_entry_t));
         ge->key   = key;
         ge->body  = body;
         ge->src   = v;
         ge->block = block;
         ge->wrap  = wrap;

         ghash_put(ctx->gencache, &(ge->key), ge);
      }
   }

   ctx->stats->gen_scopes++;

   if (shared) {
      // The block function passes the value of the genvar to the body
      tree_t map = tree_new(T_PARAM);
      tree_set_subkind(map, P_POS);
      tree_set_pos(map, 0);
      tree_set_loc(map, tree_loc(b));

      tree_t lit = tree_new(T_LITERAL);
      tree_set_subkind(lit, L_INT);
      tree_set_ival(lit, index);
      tree_set_loc(lit, tree_loc(b));
      tree_set_type(lit, std_type(NULL, STD_INTEGER));

      tree_set_value(map, lit);
      tree_add_genmap(b, map);
   }

   hash_put(ctx->block_parents, b, ctx->out);

   new_ctx.cloned = vlog_ident(body);

   elab_push_scope(wrap, &new_ctx);

   elab_decls(block, &new_ctx);
   elab_verilog_processes(body, &new_ctx);

   elab_lower(b, &new_ctx);

   if (elab_new_errors(&new_ctx) == 0)
      elab_verilog_sub_blocks(body, &new_ctx);

   elab_check_defparams(body, &new_ctx);

   elab_pop_scope(&new_ctx);
}

static void elab_verilog_block(vlog_node_t v, const elab_ctx_t *ctx)
{
   elab_verilog_gen_block(v, NULL, 0, false, ctx);
}

static vlog_node_t elab_gen_find_mod(vlog_node_t list, vlog_node_t inst,
                                     void *arg)
{
   const elab_ctx_t *ctx = arg;

   if (ctx->config != NULL)
      return NULL;   // May be bound to another module for each instance

   ident_t qual;
   object_t *obj = elab_find_instance_unit(list, ctx, &qual);
   return obj != NULL ? vlog_from_object(obj) : NULL;
}

static vlog_node_t elab_find_cell(ident_t cell, void *arg)
{
   ident_t qual;
   object_t *obj = elab_config_find_target(cell, arg, &qual);
   return elab_config_vlog_cell(obj, elab_config_cell(cell));
}

static vlog_node_t elab_island_find_mod(vlog_node_t list, vlog_node_t inst,
                                        void *arg)
{
   // The island analysis of a body needs the ports of the modules it
   // instantiates, also those a configuration binds (as reheat_find_mod
   // when the design is read from the library), bound with the path of
   // the instance whose body it is as elab_config_bind does
   const elab_island_find_t *f = arg;
   if (f->ctx->config == NULL)
      return elab_gen_find_mod(list, inst, (void *)f->ctx);

   return vlog_config_inst_mod(f->ctx->config, f->body, f->ctx->cfg_path,
                               f->ctx->cfg_liblist, list, inst,
                               elab_find_cell, (void *)f->ctx);
}

static bool elab_gen_share_loop(vlog_node_t v, const elab_ctx_t *ctx)
{
   // True if the body of for-generate loop v is lowered once for all
   // iterations: the decision depends only on v and is made once

   const gen_share_mode_t mode = elab_gen_share_mode();
   if (mode == GEN_SHARE_OFF)
      return false;

   const bool verbose = getenv("NVC_GEN_SHARE_VERBOSE") != NULL;

   vlog_node_t s0 = vlog_stmt(v, 0), where = NULL;
   if (!elab_gen_cacheable(s0, ctx, &where)) {
      if (verbose && where != NULL && hash_get(ctx->gencheck, v) == NULL) {
         diag_t *d = diag_new(DIAG_NOTE, vlog_loc(v));
         diag_printf(d, "generate block %s is lowered for each iteration",
                     istr(vlog_ident(s0)));
         diag_hint(d, vlog_loc(where), "%s", vlog_kind_str(vlog_kind(where)));
         diag_emit(d);
         hash_put(ctx->gencheck, v, (void *)2);
      }
      return false;
   }

   void *cached = hash_get(ctx->gencheck, v);
   if (cached != NULL)
      return cached == (void *)1;

   const char *why = NULL;
   bool ok = vlog_gen_shareable(v, elab_gen_find_mod, (void *)ctx,
                                &why, &where);

   if (!ok && mode == GEN_SHARE_FORCE && strcmp(why, "genvar type") != 0
       && strcmp(why, "loop initialisation") != 0)
      ok = true;

   if (!ok && verbose) {
      diag_t *d = diag_new(DIAG_NOTE, vlog_loc(v));
      diag_printf(d, "generate block %s is lowered for each iteration",
                  istr(vlog_ident(s0)));
      diag_hint(d, vlog_loc(where), "%s", why);
      diag_emit(d);
   }

   hash_put(ctx->gencheck, v, ok ? (void *)1 : (void *)2);
   return ok;
}

static void *elab_verilog_for_generate_test_cb(jit_scalar_t *args, void *ctx)
{
   const uint64_t abits = args[0].integer;
   const uint64_t bbits = args[1].integer;
   return (void *)(uintptr_t)(abits == 1 && bbits == 0);
}

static void *elab_verilog_for_generate_index_cb(jit_scalar_t *args, void *ctx)
{
   const uint64_t abits = args[0].integer;
   const uint64_t bbits = args[1].integer;

   (void)bbits;   // TODO: check not X/Z

   int32_t *index = ctx;
   *index = abits;

   return NULL;
}

static void elab_verilog_if_generate(vlog_node_t v, const elab_ctx_t *ctx)
{
   void *context = *mptr_get(ctx->scope->privdata);
   const int nconds = vlog_conds(v);

   for (int i = 0; i < nconds; i++) {
      vlog_node_t c = vlog_cond(v, i);

      if (vlog_has_value(c)) {
         mir_unit_t *test = vlog_lower_thunk(ctx->mir, ctx->cloned,
                                             vlog_value(c));
         bool taken = jit_call_thunk2(ctx->jit, test, context,
                                      elab_verilog_for_generate_test_cb,
                                      NULL) != NULL;
         mir_unit_free(test);

         if (!taken)
            continue;
      }

      // First true condition (or else branch): elaborate its contents
      elab_verilog_sub_blocks(c, ctx);
      return;
   }
}

static void elab_verilog_for_generate(vlog_node_t v, const elab_ctx_t *ctx)
{
   mir_unit_t *init = vlog_lower_thunk(ctx->mir, ctx->cloned, vlog_left(v));
   mir_unit_t *test = vlog_lower_thunk(ctx->mir, ctx->cloned, vlog_value(v));
   mir_unit_t *step = vlog_lower_thunk(ctx->mir, ctx->cloned, vlog_right(v));

   void *context = *mptr_get(ctx->scope->privdata);

   jit_call_thunk2(ctx->jit, init, context, NULL, NULL);

   vlog_node_t genvar = vlog_ref(vlog_target(vlog_stmt(vlog_left(v), 0)));
   assert(vlog_kind(genvar) == V_GENVAR_DECL);

   vlog_node_t ref = vlog_new(V_REF);
   vlog_set_ref(ref, genvar);
   vlog_set_loc(ref, vlog_loc(genvar));

   mir_unit_t *get_var = vlog_lower_thunk(ctx->mir, ctx->cloned, ref);

   vlog_node_t s0 = vlog_stmt(v, 0);
   assert(vlog_kind(s0) == V_GEN_BLOCK);

   const bool shared = elab_gen_share_loop(v, ctx);
   if (shared)
      ctx->stats->for_shared++;
   else
      ctx->stats->for_copy++;

   // It is an error if the genvar takes a value twice (1800-2017 section
   // 27.4) which would otherwise be an endless loop
   hset_t *seen = hset_new(64);

   while (jit_call_thunk2(ctx->jit, test, context,
                          elab_verilog_for_generate_test_cb, NULL)) {
      int32_t index;
      jit_call_thunk2(ctx->jit, get_var, context,
                      elab_verilog_for_generate_index_cb, &index);

      const void *key = (void *)((uintptr_t)(uint32_t)index + 1);
      if (hset_contains(seen, key)) {
         diag_t *d = diag_new(DIAG_ERROR, vlog_loc(vlog_value(v)));
         diag_printf(d, "genvar %pQ takes the value %d more than once in "
                     "this loop generate construct", vlog_ident(genvar),
                     index);
         diag_hint(d, NULL, "the loop would not terminate (IEEE 1800-2017 "
                   "section 27.4)");
         diag_emit(d);
         break;
      }

      hset_insert(seen, key);

      elab_verilog_gen_block(s0, genvar, index, shared, ctx);

      jit_call_thunk2(ctx->jit, step, context, NULL, NULL);
   }

   hset_free(seen);

   mir_unit_free(get_var);
   mir_unit_free(init);
   mir_unit_free(test);
   mir_unit_free(step);
}

static bool elab_is_scope_init(vlog_node_t s)
{
   // Added by the parser to initialise packages and specialised classes

   if (vlog_kind(s) != V_INITIAL || vlog_stmts(s) != 1)
      return false;

   vlog_node_t call = vlog_stmt(s, 0);
   return vlog_kind(call) == V_SYS_TCALL
      && ident_starts_with(vlog_ident(call), ident_new("$__init:"));
}

static void elab_verilog_processes(vlog_node_t v, const elab_ctx_t *ctx)
{
   const int nstmts = vlog_stmts(v);

   // Everything must be initialised before any other process runs
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(v, i);
      if (elab_is_scope_init(s)) {
         tree_t w = tree_new(T_VERILOG);
         tree_set_ident(w, vlog_ident(s));
         tree_set_loc(w, vlog_loc(s));
         tree_set_vlog(w, s);

         tree_add_stmt(ctx->out, w);
      }
   }

   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(v, i);

      if (elab_is_scope_init(s))
         continue;

      switch (vlog_kind(s)) {
      case V_INITIAL:
         if (vlog_stmts(s) == 1) {
            vlog_node_t c = vlog_stmt(s, 0);
            if (vlog_kind(c) == V_SYS_TCALL && (vlog_flags(c) & VLOG_F_CONST)) {
               ident_t id = vlog_ident(c);
               if (id == ident_new("$error") || id == ident_new("$fatal"))
                  error_at(vlog_loc(c), "elaboration %s task encountered",
                           istr(id));
            }
         }
         // Fall-through
      case V_ALWAYS:
      case V_FINAL:
      case V_ASSIGN:
      case V_UDP_TABLE:
         {
            tree_t w = tree_new(T_VERILOG);
            tree_set_ident(w, vlog_ident(s));
            tree_set_loc(w, vlog_loc(s));
            tree_set_vlog(w, s);

            tree_add_stmt(ctx->out, w);
         }
         break;
      case V_GATE_INST:
         if (vlog_gate_dimension(s) == NULL) {
            tree_t w = tree_new(T_VERILOG);
            tree_set_ident(w, vlog_ident(s));
            tree_set_loc(w, vlog_loc(s));
            tree_set_vlog(w, s);

            tree_add_stmt(ctx->out, w);
         }
         break;
      case V_SPECIFY:
         if (opt_get_int(OPT_NO_SPECIFY) || opt_get_int(OPT_NO_TIMING_CHECKS))
            break;   // Only the timing checks are elaborated
         {
            const bool sdf_tchecks = !!(vlog_flags(v) & VLOG_F_SDF_TCHECK);
            int n_stmts = vlog_stmts(s);
            for (int i = 0; i < n_stmts; i++) {
               vlog_node_t stmt = vlog_stmt(s, i);

               if (vlog_kind(stmt) == V_TCHECK
                   && (sdf_tchecks || !vlog_tcheck_inert(stmt))) {
                  tree_t wrap = tree_new(T_VERILOG);
                  tree_set_loc(wrap, vlog_loc(stmt));
                  tree_set_vlog(wrap, stmt);
                  tree_add_stmt(ctx->out, wrap);
               }
            }
         }
         break;
      case V_INST_LIST:
      case V_GEN_BLOCK:
      case V_IF_GENERATE:
      case V_FOR_GENERATE:
      case V_DEFPARAM:
         break;
      case V_ASSUME:
         if (vlog_subkind(s) == V_ASSERT_RESTRICT)
            break;   // Formal-only constraint; ignored by simulation
         // Fall through
      default:
         fatal_at(vlog_loc(s), "sorry, this Verilog statement is not "
                  "currently supported");
      }
   }
}

static void elab_verilog_sub_blocks(vlog_node_t v, const elab_ctx_t *ctx)
{
   const int nstmts = vlog_stmts(v);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(v, i);

      const vlog_kind_t kind = vlog_kind(s);
      switch (kind) {
      case V_INST_LIST:
         elab_verilog_instance_list(s, ctx);
         break;
      case V_GEN_BLOCK:
         elab_verilog_block(s, ctx);
         break;
      case V_IF_GENERATE:
         elab_verilog_if_generate(s, ctx);
         break;
      case V_FOR_GENERATE:
         elab_verilog_for_generate(s, ctx);
         break;
      default:
         break;
      }
   }
}

static void elab_mixed_bad_generic(tree_t cg, vlog_node_t d)
{
   // Report once per generic of the component rather than for every
   // instance
   static hash_t *reported = NULL;
   if (reported == NULL)
      reported = hash_new(16);

   if (hash_get(reported, cg) != NULL)
      return;

   hash_put(reported, cg, cg);

   const char *vkind = "untyped";
   vlog_node_t pdt = vlog_type(d);
   if (vlog_kind(pdt) == V_DATA_TYPE) {
      switch (vlog_subkind(pdt)) {
      case DT_IMPLICIT: vkind = "untyped"; break;
      case DT_REAL: vkind = "real"; break;
      case DT_REALTIME: vkind = "realtime"; break;
      case DT_SHORTREAL: vkind = "shortreal"; break;
      case DT_STRING: vkind = "string"; break;
      case DT_TIME: vkind = "time"; break;
      case DT_INTEGER: vkind = "integer"; break;
      default: vkind = "integral"; break;
      }
   }
   else
      vkind = "user-defined type";

   error_at(tree_loc(cg), "generic %pI should have type INTEGER, BOOLEAN, "
            "REAL, an enumeration type, or a bit vector to match "
            "corresponding Verilog parameter %pQ of %s type",
            tree_ident(cg), vlog_ident(d), vkind);
}

static vlog_node_t elab_mixed_generics(tree_t comp, vlog_node_t mod,
                                       const elab_ctx_t *ctx)
{
   vlog_node_t stmt = vlog_new(V_MOD_INST);
   vlog_set_ident(stmt, vlog_ident2(mod));
   vlog_set_loc(stmt, tree_loc(comp));

   vlog_node_t list = vlog_new(V_INST_LIST);
   vlog_set_ident(list, vlog_ident2(mod));
   vlog_add_stmt(list, stmt);
   vlog_set_loc(list, tree_loc(comp));

   const int vhdl_ngenerics = tree_generics(comp);
   const int vlog_ndecls = vlog_decls(mod);

   LOCAL_BIT_MASK have;
   mask_init(&have, vhdl_ngenerics);

   bool named = false;
   for (int i = 0; i < vlog_ndecls; i++) {
      vlog_node_t d = vlog_decl(mod, i);
      if (vlog_kind(d) != V_PARAM_DECL)
         continue;

      ident_t name = vlog_ident(d);

      tree_t cg = NULL;
      int cpos = -1;
      for (int j = 0; j < vhdl_ngenerics; j++) {
         tree_t gj = tree_generic(comp, j);
         if (ident_casecmp(tree_ident(gj), name)) {
            cg = gj;
            mask_set(&have, (cpos = j));
            break;
         }
      }

      if (cg == NULL && vlog_has_value(d)) {
         named = true;
         continue;
      }
      else if (cg == NULL) {
         error_at(tree_loc(comp), "missing matching VHDL generic declaration "
                  "for Verilog parameter %pQ with no default value in "
                  "component %pI", name, tree_ident(comp));
         return NULL;
      }

      type_t ctype = tree_type(cg);

      if (!type_is_real(ctype) && !type_is_integer(ctype)
          && !type_eq(ctype, std_type(NULL, STD_BOOLEAN))
          && !elab_is_enum_generic(ctype)
          && !type_eq(ctype, std_type(NULL, STD_STRING))
          && !elab_is_vector_generic(ctype)
          && !elab_is_logic_generic(ctype)) {
         elab_mixed_bad_generic(cg, d);
         return NULL;
      }

      tree_t value = find_generic_map(ctx->out, cpos, cg);
      if (value == NULL)
         fatal_at(tree_loc(ctx->out), "cannot get value of generic %pI",
                  tree_ident(cg));
      const bool is_default = (tree_kind(value) == T_OPEN && tree_has_value(cg))
         || (tree_has_value(cg) && value == tree_value(cg));
      if (is_default && (tree_flags(cg) & TREE_F_PREDEFINED) && vlog_has_value(d)) {
         named = true;
         continue;
      }
      else if (tree_kind(value) == T_OPEN && tree_has_value(cg))
         value = tree_value(cg);

      switch (tree_kind(value)) {
      case T_LITERAL:
      case T_STRING:
         break;
      case T_REF:
         if (tree_has_ref(value) && tree_kind(tree_ref(value)) == T_ENUM_LIT)
            break;
         // Fall-through
      default:
         // The actual may call a function declared in the parent
         value = elab_eval_expr(value, ctx->parent);
         break;
      }

      number_t n;
      int64_t ival;
      bool bval;
      double dval;
      vlog_node_t num = NULL;
      if (type_is_real(ctype) && folded_real(value, &dval)) {
         // The assignment to the parameter converts a real value to its
         // type with rounding and an untyped parameter takes the real type
         num = vlog_new(V_REAL);
         vlog_set_dval(num, dval);
      }
      else if (type_eq(ctype, std_type(NULL, STD_INTEGER))) {
         const int64_t ival = assume_int(value);

         vlog_node_t pdt = vlog_type(d);
         if (vlog_kind(pdt) == V_DATA_TYPE && vlog_ranges(pdt) == 0
             && (vlog_subkind(pdt) == DT_BIT || vlog_subkind(pdt) == DT_LOGIC)
             && (ival < 0 || ival > 1)) {
            error_at(tree_loc(cg), "value %"PRIi64" of generic %pI is outside "
                     "the range 0 to 1 of the one bit Verilog parameter",
                     ival, tree_ident(cg));
            return NULL;
         }

         n = number_from_int(ival);
      }
      else if (type_eq(ctype, std_type(NULL, STD_BOOLEAN))
               && folded_bool(value, &bval))
         n = number_from_bool(bval);
      else if (elab_is_enum_generic(ctype)
               && elab_eval_generic_expr(value, NULL, NULL, &ival, ctx))
         n = number_from_int(ival);
      else if (elab_is_logic_generic(ctype)
               && tree_kind(value) == T_REF && tree_has_ref(value)
               && tree_kind(tree_ref(value)) == T_ENUM_LIT) {
         const char ch = elab_logic_char(tree_ref(value));
         if (ch != '0' && ch != '1') {
            error_at(tree_loc(cg), "value of std_logic generic %pI must be "
                     "'0' or '1' to match a Verilog parameter",
                     tree_ident(cg));
            return NULL;
         }
         n = number_from_bool(ch == '1');
      }
      else if (type_eq(ctype, std_type(NULL, STD_STRING))
               && tree_kind(value) == T_STRING) {
         const int nchars = tree_chars(value);
         char *bytes LOCAL = xmalloc(nchars + 1);
         for (int j = 0; j < nchars; j++) {
            tree_t ch = tree_char(value, j);
            if (tree_kind(ch) != T_REF || !tree_has_ref(ch)
                || tree_kind(tree_ref(ch)) != T_ENUM_LIT) {
               error_at(tree_loc(cg), "sorry, the value of generic %pI cannot "
                        "be converted to a Verilog parameter",
                        tree_ident(cg));
               return NULL;
            }
            bytes[j] = istr(tree_ident(tree_ref(ch)))[1];
         }

         n = number_from_string(bytes, nchars);
      }
      else if (elab_is_vector_generic(ctype) && tree_kind(value) == T_STRING
               && tree_chars(value) > 0) {
         LOCAL_TEXT_BUF tb = tb_new();
         tb_printf(tb, "%d'b", tree_chars(value));
         bool ok = true;
         for (int j = 0, nchars = tree_chars(value); j < nchars; j++) {
            tree_t ch = tree_char(value, j);
            if (tree_kind(ch) != T_REF || !tree_has_ref(ch)
                || tree_kind(tree_ref(ch)) != T_ENUM_LIT) {
               ok = false;
               break;
            }
            tb_append(tb, elab_logic_char(tree_ref(ch)));
         }

         if (!ok) {
            error_at(tree_loc(cg), "sorry, the value of generic %pI cannot "
                     "be converted to a Verilog parameter", tree_ident(cg));
            return NULL;
         }

         n = number_new(tb_get(tb), tree_loc(cg));
      }
      else {
         elab_mixed_bad_generic(cg, d);
         return NULL;
      }

      if (num == NULL) {
         num = vlog_new(V_NUMBER);
         vlog_set_number(num, n);
      }

      vlog_node_t pa = vlog_new(V_PARAM_ASSIGN);
      vlog_set_value(pa, num);
      if (named) vlog_set_ident(pa, vlog_ident(d));

      vlog_add_param(list, pa);
   }

   for (int i = 0; i < vhdl_ngenerics; i++) {
      if (!mask_test(&have, i)) {
         tree_t g = tree_generic(comp, i);
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(g));
         diag_printf(d, "generic %pI not found in Verilog module %pQ",
                     tree_ident(g), vlog_ident2(mod));
         diag_emit(d);
      }
   }

   return list;
}

static void elab_mixed_instance(tree_t inst, tree_t comp, vlog_node_t mod,
                                const elab_ctx_t *ctx)
{
   ident_t ndotted = ident_prefix(ctx->dotted, tree_ident(inst), '.');

   elab_ctx_t new_ctx = {
      .dotted = ndotted,
      .inst   = inst,
   };
   elab_inherit_context(&new_ctx, ctx);

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, tree_ident(inst));
   tree_set_loc(b, tree_loc(inst));

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);
   new_ctx.out = b;

   elab_push_scope(comp, &new_ctx);
   elab_generics(comp, inst, &new_ctx);
   elab_ports(comp, inst, &new_ctx);

   if (elab_new_errors(&new_ctx) == 0)
      elab_lower(b, &new_ctx);

   vlog_node_t list = elab_mixed_generics(comp, mod, &new_ctx);
   if (list != NULL)
      elab_verilog_module(comp, vlog_ident2(mod), mod, list, NULL, NULL,
                          &new_ctx);

   elab_pop_scope(&new_ctx);
}

typedef struct {
   tree_t gen;
   tree_t config;
} elab_index_config_t;

typedef struct {
   tree_t inst;
   tree_t spec;
} elab_saved_spec_t;

typedef struct {
   elab_saved_spec_t *items;
   unsigned           count, limit;
} elab_spec_save_t;

// Set while elaborating an iteration with overridden component bindings
// as the instance trees are shared so cannot be used as cache keys
static bool                 bindings_overridden = false;
static elab_index_config_t *index_configs = NULL;
static unsigned             n_index_configs = 0, max_index_configs = 0;

static void elab_note_index_config(tree_t gen, tree_t config)
{
   // A block configuration with an index specification applies to only
   // some iterations of a for generate statement
   if (n_index_configs == max_index_configs) {
      max_index_configs = MAX(16, max_index_configs * 2);
      index_configs = xrealloc_array(index_configs, max_index_configs,
                                     sizeof(elab_index_config_t));
   }

   index_configs[n_index_configs++] = (elab_index_config_t){ gen, config };
}

static bool elab_is_incremental_binding(tree_t spec)
{
   // A binding indication with no entity aspect from a component
   // configuration or a configuration specification

   if (!tree_has_value(spec))
      return false;

   tree_t bind = tree_value(spec);
   return tree_kind(bind) == T_BINDING && tree_class(bind) == C_DEFAULT
      && !tree_has_ref(bind);
}

static void elab_merge_maps(tree_t out, tree_t entity, tree_t base,
                            tree_t incr, bool generics)
{
   // Combine the generic or port maps of two binding indications
   // according to LRM 08 section 7.3.2.1: an association in the
   // incremental binding indication replaces any association in the
   // primary binding indication for the same formal

   const int nformals = generics ? tree_generics(entity) : tree_ports(entity);

   tree_t *values LOCAL = xcalloc_array(MAX(nformals, 1), sizeof(tree_t));
   tree_t src[2] = { base, incr };

   tree_list_t extra = AINIT;

   for (int pass = 0; pass < 2; pass++) {
      const int nmaps = generics ? tree_genmaps(src[pass])
         : tree_params(src[pass]);
      for (int i = 0; i < nmaps; i++) {
         tree_t m = generics ? tree_genmap(src[pass], i)
            : tree_param(src[pass], i);

         int pos = -1;
         if (tree_subkind(m) == P_POS)
            pos = tree_pos(m);
         else {
            tree_t name = tree_name(m);
            if (tree_kind(name) == T_REF) {
               ident_t id = tree_ident(name);
               for (int j = 0; j < nformals; j++) {
                  tree_t f = generics ? tree_generic(entity, j)
                     : tree_port(entity, j);
                  if (ident_casecmp(tree_ident(f), id)) {
                     pos = j;
                     break;
                  }
               }
            }
         }

         if (pos >= 0 && pos < nformals)
            values[pos] = tree_value(m);
         else if (pass == 0)
            APUSH(extra, m);   // Partial association of a formal
         else {
            error_at(tree_loc(m), "formal %s of the incremental binding "
                     "indication is not %s of entity %pI",
                     tree_subkind(m) == P_POS ? "(positional)"
                     : istr(tree_ident(name_to_ref(tree_name(m)))),
                     generics ? "a generic" : "a port", tree_ident(entity));
         }
      }
   }

   bool dense = true;
   for (int i = 0; i < nformals; i++) {
      if (values[i] == NULL) {
         dense = false;
         continue;
      }

      tree_t formal = generics ? tree_generic(entity, i) : tree_port(entity, i);

      tree_t m = tree_new(T_PARAM);
      tree_set_loc(m, tree_loc(values[i]));
      tree_set_value(m, values[i]);

      if (dense) {
         tree_set_subkind(m, P_POS);
         tree_set_pos(m, i);
      }
      else {
         tree_set_subkind(m, P_NAMED);
         tree_set_name(m, make_ref(formal));
      }

      if (generics)
         tree_add_genmap(out, m);
      else
         tree_add_param(out, m);
   }

   for (int i = 0; i < extra.count; i++) {
      if (generics)
         tree_add_genmap(out, extra.items[i]);
      else
         tree_add_param(out, extra.items[i]);
   }

   ACLEAR(extra);
}

static tree_t elab_merge_binding(tree_t base, tree_t incr)
{
   // Result of combining the primary binding indication BASE with the
   // incremental binding indication INCR

   assert(tree_has_ref(base));

   tree_t entity = primary_unit_of(tree_ref(base));

   tree_t bind = tree_new(T_BINDING);
   tree_set_loc(bind, tree_loc(base));
   tree_set_class(bind, tree_class(base));
   tree_set_ref(bind, tree_ref(base));
   if (tree_has_ident(base))
      tree_set_ident(bind, tree_ident(base));
   if (tree_has_ident2(base))
      tree_set_ident2(bind, tree_ident2(base));

   elab_merge_maps(bind, entity, base, incr, true);
   elab_merge_maps(bind, entity, base, incr, false);

   return bind;
}

static tree_t elab_merge_spec(tree_t spec, tree_t base, tree_t bind)
{
   // New configuration specification with the binding BIND and the
   // block configuration of SPEC

   tree_t t = tree_new(T_SPEC);
   tree_set_loc(t, tree_loc(spec));
   if (tree_has_ident(spec))
      tree_set_ident(t, tree_ident(spec));
   if (tree_has_ident2(spec))
      tree_set_ident2(t, tree_ident2(spec));
   if (tree_has_ref(spec))
      tree_set_ref(t, tree_ref(spec));
   tree_set_value(t, bind);

   tree_t from = tree_decls(spec) > 0 || base == NULL ? spec : base;
   const int ndecls = tree_decls(from);
   for (int i = 0; i < ndecls; i++)
      tree_add_decl(t, tree_decl(from, i));

   return t;
}

static void elab_bind_components_save(tree_t block, tree_t config,
                                      elab_spec_save_t *save);

static void elab_bind_components(tree_t block, tree_t config)
{
   elab_bind_components_save(block, config, NULL);
}

static void elab_bind_components_save(tree_t block, tree_t config,
                                      elab_spec_save_t *save)
{
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      switch (tree_kind(s)) {
      case T_INSTANCE:
         {
            if (tree_class(s) != C_COMPONENT)
               break;

            tree_t spec = NULL, incr = NULL;
            const int ndecls = tree_decls(config);
            for (int j = 0; j < ndecls; j++) {
               tree_t d = tree_decl(config, j);
               if (tree_kind(d) != T_SPEC)
                  continue;
               else if (tree_ident2(d) != tree_ident2(s)
                        && !(tree_has_ref(d) && tree_has_ref(s)
                             && tree_ref(d) == tree_ref(s)))
                  continue;

               bool apply = false;
               if (tree_has_ident(d)) {
                  ident_t match = tree_ident(d);
                  if (match == well_known(W_ALL))
                     apply = true;
                  else if (ident_casecmp(match, tree_ident(s)))
                     apply = true;
               }
               else if (elab_is_incremental_binding(d) ? incr == NULL
                        : spec == NULL)
                  apply = true;

               if (apply) {
                  if (elab_is_incremental_binding(d))
                     incr = d;
                  else if (spec != NULL) {
                     // vhdl_config_instance places component configurations
                     // before architecture configuration specifications, so D
                     // is the primary configuration specification and SPEC is
                     // the component configuration.
                     tree_t bb = tree_has_value(d) ? tree_value(d) : NULL;
                     tree_t sb = tree_has_value(spec) ? tree_value(spec) : NULL;
                     if (bb != NULL && sb != NULL && tree_has_ref(bb)
                         && tree_has_ref(sb) && tree_class(bb) == tree_class(sb)
                         && (tree_ref(bb) == tree_ref(sb)
                             || (tree_class(bb) == C_ENTITY
                                 && primary_unit_of(tree_ref(bb))
                                    == primary_unit_of(tree_ref(sb))
                                 && (!tree_has_ident2(bb)
                                     || !tree_has_ident2(sb))))) {
                        tree_t bind = elab_merge_binding(bb, sb);
                        spec = elab_merge_spec(spec, d, bind);
                     }
                     else
                        spec = d;
                  }
                  else
                     spec = d;
               }
            }

            if (incr != NULL) {
               // Combine the incremental binding indication with the
               // binding indication of a configuration specification;
               // the default binding indication is combined when the
               // component is elaborated
               tree_t base = spec ?: tree_has_spec(s) ? tree_spec(s) : NULL;
               if (base == NULL)
                  spec = incr;
               else if (!tree_has_value(base) || !tree_has_ref(tree_value(base)))
                  spec = tree_decls(incr) == 0 ? NULL : elab_merge_spec(
                     incr, base, tree_has_value(base) ? tree_value(base) : NULL);
               else {
                  tree_t bind = elab_merge_binding(tree_value(base),
                                                   tree_value(incr));
                  spec = elab_merge_spec(incr, base, bind);
               }
            }
            else if (spec != NULL && tree_has_spec(s) && save == NULL) {
               tree_t base = tree_spec(s);
               tree_t bb = tree_has_value(base) ? tree_value(base) : NULL;
               tree_t sb = tree_has_value(spec) ? tree_value(spec) : NULL;

               // LRM 08 section 7.3.2.1: a component configuration whose
               // entity aspect names the same design entity or configuration
               // as an existing configuration specification is an incremental
               // binding indication
               if (bb != NULL && sb != NULL && tree_has_ref(bb)
                   && tree_has_ref(sb) && tree_class(bb) == tree_class(sb)
                   && (tree_ref(bb) == tree_ref(sb)
                       || (tree_class(bb) == C_ENTITY
                           && primary_unit_of(tree_ref(bb))
                              == primary_unit_of(tree_ref(sb))
                           && (!tree_has_ident2(bb) || !tree_has_ident2(sb))))) {
                  tree_t bind = elab_merge_binding(bb, sb);
                  spec = elab_merge_spec(spec, base, bind);
               }
               else
                  break;   // Configuration specification takes precedence
            }

            if (spec != NULL) {
               if (save != NULL) {
                  if (save->count == save->limit) {
                     save->limit = MAX(8, save->limit * 2);
                     save->items = xrealloc_array(save->items, save->limit,
                                                  sizeof(elab_saved_spec_t));
                  }

                  save->items[save->count++] = (elab_saved_spec_t) {
                     s, tree_has_spec(s) ? tree_spec(s) : NULL
                  };
               }

               tree_set_spec(s, spec);
            }
         }
         break;

      case T_FOR_GENERATE:
      case T_BLOCK:
         {
            const int ndecls = tree_decls(config);
            for (int j = 0; j < ndecls; j++) {
               tree_t d = tree_decl(config, j);
               if (tree_kind(d) != T_BLOCK_CONFIG)
                  continue;
               else if (!ident_casecmp(tree_ident(d), tree_ident(s)))
                  continue;
               else if (tree_kind(s) == T_FOR_GENERATE
                        && (tree_has_value(d) || tree_ranges(d) > 0)) {
                  // Applies to only some of the iterations
                  if (save == NULL)
                     elab_note_index_config(s, d);
                  continue;
               }

               elab_bind_components_save(s, d, save);
               break;
            }
         }
         break;

      case T_IF_GENERATE:
         {
            const int nconds = tree_conds(s);
            const int ndecls = tree_decls(config);
            for (int j = 0; j < ndecls; j++) {
               tree_t d = tree_decl(config, j);
               if (tree_kind(d) != T_BLOCK_CONFIG)
                  continue;
               else if (!ident_casecmp(tree_ident(d), tree_ident(s)))
                  continue;

               tree_t alt = NULL;
               if (tree_has_value(d) && tree_kind(tree_value(d)) == T_REF) {
                  ident_t label = tree_ident(tree_value(d));
                  for (int k = 0; k < nconds; k++) {
                     tree_t c = tree_cond(s, k);
                     if (tree_has_ident(c)
                         && ident_casecmp(tree_ident(c), label)) {
                        alt = c;
                        break;
                     }
                  }
               }
               else if (!tree_has_value(d))
                  alt = tree_cond(s, 0);

               if (alt != NULL)
                  elab_bind_components_save(alt, d, save);
            }
         }
         break;

      case T_CASE_GENERATE:
         {
            const int nalts = tree_stmts(s);
            const int ndecls = tree_decls(config);
            for (int j = 0; j < ndecls; j++) {
               tree_t d = tree_decl(config, j);
               if (tree_kind(d) != T_BLOCK_CONFIG)
                  continue;
               else if (!ident_casecmp(tree_ident(d), tree_ident(s)))
                  continue;
               else if (!tree_has_value(d)
                        || tree_kind(tree_value(d)) != T_REF)
                  continue;

               ident_t label = tree_ident(tree_value(d));
               for (int k = 0; k < nalts; k++) {
                  tree_t a = tree_stmt(s, k);
                  if (tree_has_ident(a) && ident_casecmp(tree_ident(a), label))
                     elab_bind_components_save(a, d, save);
               }
            }
         }
         break;

      default:
         break;
      }
   }
}

static void elab_cover_inst(elab_ctx_t *ctx, ident_t block_name,
                            cover_scope_kind_t kind, const loc_t *loc)
{
   if (ctx->cover == NULL)
      return;

   tree_t block = ctx->out;
   cover_obj_t parent = ctx->cscope;

   if (ctx->parent != NULL && ctx->parent->shim) {
      // The architecture of a VHDL entity instantiated from Verilog takes
      // the place of the generated Verilog shim in the hierarchy
      block = ctx->parent->out;
      parent = ctx->parent->parent->cscope;
   }
   else if (ctx->parent != NULL && tree_decls(ctx->parent->out) > 0) {
      tree_t hier = tree_decl(ctx->parent->out, 0);
      assert(tree_kind(hier) == T_HIER);

      if (tree_kind(tree_ref(hier)) == T_COMPONENT) {
         // Collapse this coverage scope with the block for the
         // component above
         block = ctx->parent->out;
         parent = ctx->parent->cscope;
      }
   }

   cover_obj_t parent_inst = cover_get_obj(ctx->cover, parent, COV_ATTR_INST);

   cover_obj_t inst = cover_inst_new(ctx->cover, tree_ident(block), parent_inst,
                                     block_name, lib_name(ctx->library),
                                     ctx->dotted);
   if (loc == NULL || !loc_invalid_p(tree_loc(block)))
      loc = tree_loc(block);

   ctx->cscope = cover_scope_new(ctx->cover, inst, COVER_NULL_OBJ, kind,
                                 tree_ident(block), *loc);
}

static void elab_cover_block(elab_ctx_t *ctx, tree_t unit)
{
   elab_cover_inst(ctx, ident_rfrom(tree_ident(unit), '.'), CSCOPE_INSTANCE,
                   NULL);
}

typedef struct {
   mem_pool_t *pool;
   A(elab_vunit_t) found;
} vunit_search_t;

static int elab_compare_vunit(const void *a, const void *b)
{
   const elab_vunit_t *va = a, *vb = b;
   return strcmp(istr(tree_ident(va->unit)), istr(tree_ident(vb->unit)));
}

static void elab_find_vunit_cb(lib_t lib, ident_t name, int kind, void *context)
{
   vunit_search_t *params = context;

   if (kind != T_VUNIT)
      return;

   tree_t unit = lib_get(lib, name);
   if (unit == NULL || !tree_has_ident2(unit))
      return;   // Not bound to a design unit

   // The binding is LIB.ENTITY[-ARCH]{.LABEL}
   char *spec LOCAL = xstrdup(istr(tree_ident2(unit)));

   char *save;
   const char *lib_s = strtok_r(spec, ".", &save);
   char *entity = strtok_r(NULL, ".", &save);
   if (lib_s == NULL || entity == NULL)
      return;

   char *arch = strchr(entity, '-');
   if (arch != NULL)
      *arch++ = '\0';

   elab_vunit_t v = {
      .unit   = unit,
      .entity = ident_sprintf("%s.%s", lib_s, entity),
      .arch   = arch != NULL ? ident_new(arch) : NULL,
   };

   A(ident_t) labels = AINIT;
   for (char *label; (label = strtok_r(NULL, ".", &save)); )
      APUSH(labels, ident_new(label));

   v.nlabels = labels.count;
   v.labels = pool_malloc_array(params->pool, MAX(labels.count, 1),
                                sizeof(ident_t));
   for (unsigned i = 0; i < labels.count; i++)
      v.labels[i] = labels.items[i];

   ACLEAR(labels);

   APUSH(params->found, v);
}

static const elab_vunit_list_t *elab_find_vunits(lib_t lib,
                                                 const elab_ctx_t *ctx)
{
   elab_vunit_list_t *list = hash_get(ctx->vucache, lib);
   if (list != NULL)
      return list;

   vunit_search_t params = { .pool = ctx->pool };
   lib_walk_index(lib, elab_find_vunit_cb, &params);

   list = pool_calloc(ctx->pool, sizeof(elab_vunit_list_t));
   list->count = params.found.count;
   list->items = pool_malloc_array(ctx->pool, MAX(list->count, 1),
                                   sizeof(elab_vunit_t));

   if (list->count > 0) {
      memcpy(list->items, params.found.items,
             list->count * sizeof(elab_vunit_t));
      qsort(list->items, list->count, sizeof(elab_vunit_t),
            elab_compare_vunit);
   }

   ACLEAR(params.found);

   hash_put(ctx->vucache, lib, list);
   return list;
}

static bool elab_vunit_arch_matches(const elab_vunit_t *v, tree_t arch,
                                    bool final)
{
   // An explicit architecture name restricts the first level of the
   // binding; the final design unit must be the one that the names in
   // the verification unit were resolved against
   if (v->arch != NULL && v->nlabels == 0)
      return ident_prefix(v->entity, v->arch, '-') == tree_ident(arch);
   else if (final)
      return tree_ident(tree_primary(v->unit)) == tree_ident(arch);
   else
      return v->arch == NULL
         || ident_prefix(v->entity, v->arch, '-') == tree_ident(arch);
}

static void elab_bind_vunits(tree_t inst, tree_t arch, elab_ctx_t *ctx,
                             tree_t **vunits, unsigned *nvunits)
{
   // Find the verification units to bind to this instance and the
   // partially matched paths to pass on to sub-blocks

   const elab_vunit_list_t *list = elab_find_vunits(ctx->library, ctx->parent);

   ident_t entity = tree_ident(tree_primary(arch));
   ident_t label = tree_ident(inst);

   *vunits = NULL;
   *nvunits = 0;

   if (list->count == 0 && ctx->parent->npending == 0)
      return;

   elab_vunit_pending_t *pending =
      pool_malloc_array(ctx->pool, list->count + ctx->parent->npending + 1,
                        sizeof(elab_vunit_pending_t));
   unsigned npending = 0;

   tree_t *bound = pool_malloc_array(ctx->pool, list->count
                                     + ctx->parent->npending + 1,
                                     sizeof(tree_t));
   unsigned nbound = 0;

   for (unsigned i = 0; i < ctx->parent->npending; i++) {
      const elab_vunit_pending_t *p = &(ctx->parent->pending[i]);
      if (ctx->parent->via_component) {
         // The component instance label has already been matched
         if (p->pos < p->vunit->nlabels)
            pending[npending++] = *p;
         else if (elab_vunit_arch_matches(p->vunit, arch, true))
            bound[nbound++] = p->vunit->unit;
      }
      else if (p->vunit->labels[p->pos] != label)
         continue;
      else if (p->pos + 1 == p->vunit->nlabels) {
         if (elab_vunit_arch_matches(p->vunit, arch, true))
            bound[nbound++] = p->vunit->unit;
      }
      else
         pending[npending++] = (elab_vunit_pending_t){ p->vunit, p->pos + 1 };
   }

   for (unsigned i = 0; i < list->count; i++) {
      const elab_vunit_t *v = &(list->items[i]);
      if (v->entity != entity)
         continue;
      else if (v->nlabels == 0) {
         if (elab_vunit_arch_matches(v, arch, false))
            bound[nbound++] = v->unit;
      }
      else if (elab_vunit_arch_matches(v, arch, false))
         pending[npending++] = (elab_vunit_pending_t){ v, 0 };
   }

   ctx->pending = pending;
   ctx->npending = npending;

   *vunits = bound;
   *nvunits = nbound;
}

static void elab_pass_vunits(ident_t label, elab_ctx_t *ctx, bool component)
{
   // Pass on the instance paths of verification units which continue
   // through a block, generate statement or component instance

   const elab_ctx_t *parent = ctx->parent;
   if (parent->npending == 0)
      return;

   elab_vunit_pending_t *pending =
      pool_malloc_array(ctx->pool, parent->npending,
                        sizeof(elab_vunit_pending_t));
   unsigned npending = 0;

   for (unsigned i = 0; i < parent->npending; i++) {
      const elab_vunit_pending_t *p = &(parent->pending[i]);
      if (p->vunit->labels[p->pos] != label)
         continue;
      else if (component || p->pos + 1 < p->vunit->nlabels)
         pending[npending++] = (elab_vunit_pending_t){ p->vunit, p->pos + 1 };
   }

   ctx->pending = pending;
   ctx->npending = npending;
   ctx->via_component = component;
}

static void elab_config_vunits(tree_t config, elab_ctx_t *ctx,
                               tree_t **vunits, unsigned *nvunits)
{
   // Add the verification units bound by a configuration (IEEE
   // 1076-2008 section 7.3.4) to those bound in their declaration

   unsigned count = 0;
   const int ndecls = tree_decls(config);
   for (int i = 0; i < ndecls; i++) {
      if (tree_kind(tree_decl(config, i)) == T_VUNIT)
         count++;
   }

   if (count == 0)
      return;

   tree_t *all = pool_malloc_array(ctx->pool, *nvunits + count,
                                   sizeof(tree_t));
   for (unsigned i = 0; i < *nvunits; i++)
      all[i] = (*vunits)[i];

   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(config, i);
      if (tree_kind(d) == T_VUNIT)
         all[(*nvunits)++] = d;
   }

   *vunits = all;
}

static void elab_architecture(tree_t inst, tree_t arch, const elab_ctx_t *ctx)
{
   ident_t label = tree_ident(inst);
   ident_t ndotted = ident_prefix(ctx->dotted, label, '.');

   gen_island_list_t gen_islands = AINIT;
   elab_ctx_t new_ctx = {
      .dotted      = ndotted,
      .inst        = ctx->parent != NULL ? inst : NULL,
      .gen_islands = &gen_islands,
      .arch        = arch,
   };
   elab_inherit_context(&new_ctx, ctx);

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, label);
   tree_set_loc(b, tree_loc(inst));

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);
   new_ctx.out = b;

   new_ctx.library = lib_require(ident_until(tree_ident(arch), '.'));

   elab_cover_block(&new_ctx, arch);

   mod_cache_t *mc = elab_cached_module(tree_to_object(arch), &new_ctx);
   mc->count++;

   tree_t *vunits;
   unsigned nvunits;
   elab_bind_vunits(inst, arch, &new_ctx, &vunits, &nvunits);

   elab_instance_t *ei = ghash_get(mc->instances, inst);
   if (nvunits == 0 && ei != NULL && !ei->has_vunits
       && elab_can_clone_instance(ei, &new_ctx))
      new_ctx.cloned = tree_ident(ei->block);
   else {
      ei = pool_calloc(ctx->pool, sizeof(elab_instance_t));
      ei->block = vhdl_architecture_instance(arch, inst, new_ctx.dotted,
                                             vunits, nvunits);
      ei->cscope = new_ctx.cscope;
      ei->first = b;
      ei->has_vunits = nvunits > 0;

      elab_fold_generics(ei->block, &new_ctx);

      elab_context(arch);
      elab_context(tree_primary(arch));

      ghash_put(mc->instances, inst, ei);
      mc->unique++;
   }

   elab_push_scope(arch, &new_ctx);
   elab_generics(ei->block, inst, &new_ctx);
   elab_ports(ei->block, inst, &new_ctx);
   elab_decls(ei->block, &new_ctx);
   elab_vhdl_processes(ei->block, &new_ctx);

   if (elab_new_errors(&new_ctx) == 0) {
      vhdl_cover_block(b, new_ctx.cover, new_ctx.cscope);
      elab_lower(b, &new_ctx);
   }

   if (elab_new_errors(&new_ctx) == 0) {
      elab_vhdl_sub_blocks(ei->block, &new_ctx);
      const bool ok = (elab_new_errors(&new_ctx) == 0);
      const bool skip_islands = (opt_get_int(OPT_VHDL_ENGINE) == VHDL_ENGINE_CORE
         && opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER
         && !opt_get_int(OPT_DEBUG_STMTS));
      elab_flush_gen_islands(&gen_islands, &new_ctx, ok && !skip_islands);
      if (ok && !skip_islands)
         elab_vhdl_islands(b, &new_ctx);
   }
   else
      elab_flush_gen_islands(&gen_islands, &new_ctx, false);

   elab_pop_scope(&new_ctx);
}

static void elab_configuration(tree_t inst, tree_t unit, const elab_ctx_t *ctx)
{
   ident_t label = tree_ident(inst);
   ident_t ndotted = ident_prefix(ctx->dotted, label, '.');

   gen_island_list_t gen_islands = AINIT;
   elab_ctx_t new_ctx = {
      .dotted      = ndotted,
      .inst        = ctx->parent != NULL ? inst : NULL,
      .gen_islands = &gen_islands,
   };
   elab_inherit_context(&new_ctx, ctx);

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, label);
   tree_set_loc(b, tree_loc(inst));

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);
   new_ctx.out = b;

   new_ctx.library = lib_require(ident_until(tree_ident(unit), '.'));

   // The block configuration follows any use clauses and attribute
   // specifications of the configuration declarative part
   tree_t config = tree_decl(unit, tree_decls(unit) - 1);
   assert(tree_kind(config) == T_BLOCK_CONFIG);

   tree_t arch = tree_ref(config);
   assert(tree_kind(arch) == T_ARCH);

   elab_cover_block(&new_ctx, arch);

   mod_cache_t *mc = elab_cached_module(tree_to_object(unit), &new_ctx);
   mc->count++;

   tree_t *vunits;
   unsigned nvunits;
   elab_bind_vunits(inst, arch, &new_ctx, &vunits, &nvunits);
   elab_config_vunits(config, &new_ctx, &vunits, &nvunits);

   elab_instance_t *ei = ghash_get(mc->instances, inst);
   if (nvunits == 0 && ei != NULL && !ei->has_vunits
       && elab_can_clone_instance(ei, &new_ctx))
      new_ctx.cloned = tree_ident(ei->block);
   else {
      ei = pool_calloc(ctx->pool, sizeof(elab_instance_t));
      ei->block = vhdl_config_instance(config, inst, new_ctx.dotted,
                                       vunits, nvunits);
      ei->cscope = new_ctx.cscope;
      ei->first = b;
      ei->has_vunits = nvunits > 0;

      elab_bind_components(ei->block, ei->block);
      elab_fold_generics(ei->block, &new_ctx);

      elab_context(arch);
      elab_context(tree_primary(arch));

      ghash_put(mc->instances, inst, ei);
      mc->unique++;
   }

   elab_push_scope(arch, &new_ctx);
   elab_generics(ei->block, inst, &new_ctx);
   elab_ports(ei->block, inst, &new_ctx);
   elab_decls(ei->block, &new_ctx);
   elab_vhdl_processes(ei->block, &new_ctx);

   if (error_count() == 0) {
      vhdl_cover_block(b, new_ctx.cover, new_ctx.cscope);
      elab_lower(b, &new_ctx);
      elab_vhdl_sub_blocks(ei->block, &new_ctx);
      const bool ok = (error_count() == 0);
      elab_flush_gen_islands(&gen_islands, &new_ctx, ok);
      if (ok)
         elab_vhdl_islands(b, &new_ctx);
   }
   else
      elab_flush_gen_islands(&gen_islands, &new_ctx, false);

   elab_pop_scope(&new_ctx);
}

static void elab_component(tree_t inst, tree_t comp, const elab_ctx_t *ctx)
{
   if (tree_has_spec(inst) && !tree_has_value(tree_spec(inst))
       && tree_has_ident2(tree_spec(inst))
       && strncmp(istr(tree_ident2(tree_spec(inst))), "(MISSING).", 10) == 0) {
      // An entity that was missing when the instance was analysed with
      // --black-box-missing, its ports those of the port map
      ident_t full = ident_until(ident_from(tree_ident2(tree_spec(inst)),
                                            '.'), '-');
      ident_t lib_i = ident_until(full, '.');
      ident_t lib_n = lib_i != full ? lib_i : lib_name(ctx->library);
      if (!elab_black_box_allowed(lib_n)) {
         error_at(tree_loc(inst), "cannot find entity %pI in library %pI: it "
                  "was missing when the design was analysed with "
                  "--black-box-missing, elaborate with the option too",
                  ident_from(full, '.') ?: full, lib_n);
         return;
      }

      elab_black_box(tree_loc(inst), ident_from(full, '.') ?: full, lib_n);
   }
   else if (tree_has_spec(inst) && elab_is_incremental_binding(tree_spec(inst))) {
      // Incremental binding indication of a component configuration
      // combined with the default binding indication
      tree_t spec = tree_spec(inst);
      tree_t base = elab_default_binding(inst, ctx);
      if (base == NULL)
         return;   // Error already reported

      tree_t bind = elab_merge_binding(base, tree_value(spec));
      tree_set_spec(inst, elab_merge_spec(spec, NULL, bind));
   }
   else if (!tree_has_spec(inst)) {
      tree_t bind = elab_default_binding(inst, ctx);
      if (bind == NULL) {
         // The component may be declared in a package of another library
         // which also contains the module
         lib_t lib = ctx->library;
         ident_t full_i = tree_ident(comp);
         ident_t lib_i = ident_until(full_i, '.');
         if (lib_i != full_i && lib_i != well_known(W_WORK))
            lib = elab_find_lib(lib_i, ctx);

         ident_t prefix = lib_name(lib);
         ident_t qual = ident_prefix(prefix, tree_ident2(inst), '.');

         object_t *obj = lib_get_generic(lib, qual, NULL);
         if (obj == NULL && lib == ctx->library) {
            // Libraries visible at the instance before any other
            elab_libset_t set = {};
            unsigned nscope;
            elab_visible_libs(&set, &nscope, ctx);
            for (unsigned i = 0; obj == NULL && i < nscope; i++) {
               ident_t q = ident_prefix(lib_name(set.libs[i]),
                                        tree_ident2(inst), '.');
               object_t *o = lib_get_generic(set.libs[i], q, NULL);
               if (vlog_from_object(o) != NULL)
                  obj = o;
            }
            free(set.libs);
         }
         if (obj == NULL) {
            // Any other library containing a module with this name
            lib_t other;
            obj = lib_search_generic(ident_rfrom(qual, '.'),
                                     elab_is_instantiable, &other);
         }

         vlog_node_t mod = vlog_from_object(obj);
         if (mod != NULL) {
            elab_mixed_instance(inst, comp, mod, ctx);
            return;
         }
      }

      if (bind == NULL) {
         ident_t full_i = tree_ident(comp);
         ident_t lib_i = ident_until(full_i, '.');
         ident_t lib_n = lib_i != full_i ? lib_i : lib_name(ctx->library);
         if (elab_black_box_allowed(lib_n))
            elab_black_box(tree_loc(inst), tree_ident2(inst), lib_n);
      }

      tree_t spec = tree_new(T_SPEC);
      tree_set_loc(spec, tree_loc(inst));
      tree_set_ident(spec, tree_ident(inst));
      tree_set_value(spec, bind);

      tree_set_spec(inst, spec);
   }

   if (tree_has_spec(inst) && tree_has_value(tree_spec(inst))) {
      tree_t spec = tree_spec(inst);
      tree_t bind = tree_value(spec);
      if (tree_kind(bind) == T_BINDING && tree_class(bind) == C_ENTITY
          && !tree_has_ref(bind) && tree_has_ident(bind)) {
         ident_t qual = tree_ident(bind);
         lib_t lib = elab_find_lib(qual, ctx);
         if (lib != NULL) {
            ident_t full = ident_prefix(lib_name(lib),
                                        ident_rfrom(qual, '.') ?: qual, '.');
            object_t *obj = lib_get_generic(lib, full, NULL);
            vlog_node_t mod = vlog_from_object(obj);
            if (mod != NULL) {
               elab_mixed_instance(inst, comp, mod, ctx);
               return;
            }
         }
      }
      if (tree_kind(bind) == T_BINDING && tree_class(bind) == C_ENTITY
          && tree_has_ref(bind) && tree_kind(tree_ref(bind)) == T_ENTITY
          && tree_has_ident2(bind)) {
         tree_t entity = tree_ref(bind);
         ident_t ename = tree_ident(entity);
         lib_t lib = elab_find_lib(ename, ctx);
         ident_t qent = ident_prefix(lib_name(lib), ident_rfrom(ename, '.'), '.');
         ident_t aname = ident_prefix(qent, tree_ident2(bind), '-');
         tree_t arch = lib_get(lib, aname);
         if (arch == NULL || tree_kind(arch) != T_ARCH) {
            error_at(tree_loc(bind), "design unit %pI not found in library %pI",
                     ident_rfrom(aname, '.'), lib_name(lib));
            return;
         }

         tree_t nbind = tree_new(T_BINDING);
         tree_set_loc(nbind, tree_loc(bind));
         tree_set_class(nbind, C_ENTITY);
         tree_set_ident(nbind, tree_ident(bind));
         tree_set_ident2(nbind, tree_ident2(bind));
         tree_set_ref(nbind, arch);

         const int ngenmaps = tree_genmaps(bind);
         for (int i = 0; i < ngenmaps; i++)
            tree_add_genmap(nbind, tree_genmap(bind, i));

         const int nparams = tree_params(bind);
         for (int i = 0; i < nparams; i++)
            tree_add_param(nbind, tree_param(bind, i));

         tree_set_spec(inst, elab_merge_spec(spec, NULL, nbind));
      }
   }

   ident_t ndotted = ident_prefix(ctx->dotted, tree_ident(inst), '.');

   elab_ctx_t new_ctx = {
      .dotted = ndotted,
      .inst   = inst,
   };
   elab_inherit_context(&new_ctx, ctx);
   elab_pass_vunits(tree_ident(inst), &new_ctx, true);

   mod_cache_t *mc = elab_cached_module(tree_to_object(comp), &new_ctx);
   mc->count++;

   elab_instance_t *ei =
      bindings_overridden ? NULL : ghash_get(mc->instances, inst);
   if (elab_can_clone_instance(ei, &new_ctx))
      new_ctx.cloned = tree_ident(ei->block);
   else {
      ei = pool_calloc(ctx->pool, sizeof(elab_instance_t));
      ei->block = vhdl_component_instance(comp, inst, ndotted);
      ei->cscope = new_ctx.cscope;

      elab_fold_generics(ei->block, ctx);

      if (!bindings_overridden)
         ghash_put(mc->instances, inst, ei);
      mc->unique++;
   }

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, tree_ident(inst));
   tree_set_loc(b, tree_loc(inst));

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);
   new_ctx.out = b;

   elab_push_scope(comp, &new_ctx);
   elab_generics(ei->block, inst, &new_ctx);
   elab_ports(ei->block, inst, &new_ctx);

   if (elab_new_errors(&new_ctx) == 0) {
      elab_lower(b, &new_ctx);
      elab_vhdl_sub_blocks(ei->block, &new_ctx);
   }

   elab_pop_scope(&new_ctx);
}

static void elab_instance(tree_t t, const elab_ctx_t *ctx)
{
   if (ctx->depth == MAX_DEPTH) {
      diag_t *d = diag_new(DIAG_ERROR, tree_loc(t));
      diag_printf(d, "maximum instantiation depth of %d reached", MAX_DEPTH);
      diag_hint(d, NULL, "this is likely caused by unbounded recursion");
      diag_emit(d);
      return;
   }

   tree_t new = elab_override_instance_generics(t, ctx);

   tree_t ref = tree_ref(t);
   switch (tree_kind(ref)) {
   case T_ENTITY:
      {
         tree_t arch = NULL;
         ident_t arch_name = NULL;
         if (tree_class(t) == C_ENTITY && tree_has_ident2(t)
             && ident_runtil(tree_ident2(t), '-') != tree_ident2(t)) {
            arch_name = ident_rfrom(tree_ident2(t), '-');
            // The architecture named in a direct entity instantiation is
            // not looked up until now
            ident_t ename = tree_ident(ref);
            lib_t lib = elab_find_lib(ename, ctx);
            ident_t qual =
               ident_prefix(ident_prefix(lib_name(lib), ident_rfrom(ename, '.'),
                                         '.'), arch_name, '-');
            if ((arch = lib_get_qualified(qual)) == NULL
                || tree_kind(arch) != T_ARCH) {
               fatal_at(tree_loc(new), "architecture %pI of entity %pI not "
                        "found", arch_name, tree_ident(ref));
            }
         }
         else
            arch = elab_pick_arch(ref, tree_loc(new), ctx);
         elab_architecture(new, arch, ctx);
      }
      break;
   case T_ARCH:
      elab_architecture(new, ref, ctx);
      break;
   case T_COMPONENT:
      elab_component(new, ref, ctx);
      break;
   case T_CONFIGURATION:
      elab_configuration(new, ref, ctx);
      break;
   default:
      should_not_reach_here();
   }
}

static void elab_decls(tree_t t, const elab_ctx_t *ctx)
{
   const int ndecls = tree_decls(t);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(t, i);

      switch (tree_kind(d)) {
      case T_SIGNAL_DECL:
      case T_IMPLICIT_SIGNAL:
      case T_ALIAS:
      case T_FILE_DECL:
      case T_VAR_DECL:
      case T_CONST_DECL:
      case T_FUNC_BODY:
      case T_PROC_BODY:
      case T_FUNC_INST:
      case T_PROC_INST:
      case T_PROT_DECL:
      case T_PROT_BODY:
      case T_TYPE_DECL:
      case T_SUBTYPE_DECL:
      case T_PACK_BODY:
      case T_PACKAGE:
      case T_PACK_INST:
      case T_PSL_DECL:
      case T_ATTR_SPEC:
      case T_VERILOG:
         tree_add_decl(ctx->out, d);
         break;
      case T_FUNC_DECL:
      case T_PROC_DECL:
         if (!is_open_coded_builtin(tree_subkind(d)))
            tree_add_decl(ctx->out, d);
         break;
      default:
         break;
      }
   }
}

static void elab_push_scope(tree_t t, elab_ctx_t *ctx)
{
   tree_t h = tree_new(T_HIER);
   tree_set_loc(h, tree_loc(t));
   tree_set_subkind(h, tree_kind(t));
   tree_set_ref(h, t);

   tree_set_ident(h, tree_kind(t) == T_VERILOG
                  ? elab_ctx_sdf_dotted(ctx) : ctx->dotted);
   tree_set_ident2(h, ctx->cloned ?: ctx->dotted);

   tree_add_decl(ctx->out, h);
}

static void elab_pop_scope(elab_ctx_t *ctx)
{
   if (ctx->lowered != NULL)
      unit_registry_finalise(ctx->registry, ctx->lowered);
}

static tree_t elab_eval_expr(tree_t t, const elab_ctx_t *ctx)
{
   void *context = *mptr_get(ctx->scope->privdata);
   return eval_must_fold(ctx->jit, t, ctx->registry, ctx->lowered, context);
}

static void elab_generate_range(tree_t r, int64_t *low, int64_t *high,
                                const elab_ctx_t *ctx)
{
   if (tree_subkind(r) == RANGE_EXPR) {
      tree_t value = tree_value(r);
      assert(tree_kind(value) == T_ATTR_REF);

      tree_t tmp = tree_new(T_ATTR_REF);
      tree_set_name(tmp, tree_name(value));
      tree_set_type(tmp, tree_type(r));
      tree_set_subkind(tmp, ATTR_LOW);

      tree_t tlow = elab_eval_expr(tmp, ctx);
      if (folded_int(tlow, low)) {
         tree_set_subkind(tmp, ATTR_HIGH);

         tree_t thigh = elab_eval_expr(tmp, ctx);
         if (folded_int(thigh, high))
            return;
      }

      error_at(tree_loc(r), "generate range is not static");
      *low = *high = 0;
   }
   else if (!folded_bounds(r, low, high)) {
      tree_t left  = elab_eval_expr(tree_left(r), ctx);
      tree_t right = elab_eval_expr(tree_right(r), ctx);

      int64_t ileft, iright;
      if (folded_int(left, &ileft) && folded_int(right, &iright)) {
         const bool asc = (tree_subkind(r) == RANGE_TO);
         *low = asc ? ileft : iright;
         *high = asc ? iright : ileft;
      }
      else {
         error_at(tree_loc(r), "generate range is not static");
         *low = *high = 0;
      }
   }
}

static tree_t elab_find_index_config(tree_t gen, int64_t index,
                                    const elab_ctx_t *ctx)
{
   for (unsigned i = 0; i < n_index_configs; i++) {
      if (index_configs[i].gen != gen)
         continue;

      tree_t d = index_configs[i].config;

      if (tree_has_value(d)) {
         tree_t value = tree_value(d);

         if (tree_kind(value) == T_REF && tree_has_ref(value)
             && is_type_decl(tree_ref(value))) {
            // Subtype name as discrete range
            int64_t low, high;
            elab_generate_range(range_of(tree_type(value), 0), &low, &high,
                                ctx);

            if (index >= low && index <= high)
               return d;
            else
               continue;
         }

         int64_t folded;
         if (!folded_int(value, &folded)) {
            tree_t result = elab_eval_expr(value, ctx);
            if (!folded_int(result, &folded))
               continue;
         }

         if (folded == index)
            return d;
      }
      else if (tree_ranges(d) > 0) {
         int64_t low, high;
         elab_generate_range(tree_range(d, 0), &low, &high, ctx);

         if (index >= low && index <= high)
            return d;
      }
   }

   return NULL;
}

static ident_t elab_generate_label(ident_t label, tree_t g, int64_t i)
{
   // The index of an iteration is given by its enumeration literal for
   // enumeration types
   type_t type = tree_type(g);
   if (type_is_enum(type)) {
      type_t base = type_base_recur(type);
      if (i >= 0 && i < type_enum_literals(base)) {
         ident_t lit = tree_ident(type_enum_literal(base, i));
         return ident_sprintf("%s(%s)", istr(label), istr(lit));
      }
   }

   return ident_sprintf("%s(%"PRIi64")", istr(label), i);
}

static void elab_for_generate(tree_t t, const elab_ctx_t *ctx)
{
   int64_t low, high;
   elab_generate_range(tree_range(t, 0), &low, &high, ctx);

   if (high > low && (uint64_t)high - (uint64_t)low >= INT32_MAX) {
      // Each iteration is a separate block
      error_at(tree_loc(tree_range(t, 0)), "generate range %"PRIi64" to "
               "%"PRIi64" has %"PRIu64" iterations which is more than the "
               "maximum supported %d", low, high,
               (uint64_t)high - (uint64_t)low + 1, INT32_MAX);
      return;
   }

   ident_t label = tree_ident(t), first = NULL;

   for (int64_t i = low; i <= high; i++) {
      tree_t g = tree_decl(t, 0);
      assert(tree_kind(g) == T_GENERIC_DECL);

      ident_t id = elab_generate_label(label, g, i);
      ident_t ndotted = ident_prefix(ctx->dotted, id, '.');

      tree_t b = tree_new(T_BLOCK);
      tree_set_ident(b, id);
      tree_set_loc(b, tree_loc(t));

      tree_add_stmt(ctx->out, b);
      hash_put(ctx->block_parents, b, ctx->out);

      tree_t map = tree_new(T_PARAM);
      tree_set_subkind(map, P_POS);
      tree_set_loc(map, tree_loc(g));
      tree_set_value(map, get_int_lit(g, NULL, i));

      tree_add_generic(b, g);
      tree_add_genmap(b, map);

      elab_ctx_t new_ctx = {
         .out     = b,
         .dotted  = ndotted,
      };
      elab_inherit_context(&new_ctx, ctx);
      elab_pass_vunits(label, &new_ctx, false);

      if (i == low)
         first = ndotted;
      else
         new_ctx.cloned = first;

      elab_cover_block(&new_ctx, t);
      elab_push_scope(t, &new_ctx);

      if (elab_new_errors(&new_ctx) == 0) {
         elab_decls(t, &new_ctx);
         elab_vhdl_processes(t, &new_ctx);
      }

      if (elab_new_errors(&new_ctx) == 0) {
         vhdl_cover_block(b, new_ctx.cover, new_ctx.cscope);
         elab_lower(b, &new_ctx);

         // A block configuration for this iteration overrides the
         // bindings of the instances in the statement for its duration
         elab_spec_save_t save = {};
         tree_t icfg = elab_find_index_config(t, i, ctx);
         const bool was_overridden = bindings_overridden;
         if (icfg != NULL) {
            elab_bind_components_save(t, icfg, &save);
            bindings_overridden = true;
         }

         elab_vhdl_sub_blocks(t, &new_ctx);

         bindings_overridden = was_overridden;

         for (unsigned k = save.count; k > 0; k--) {
            elab_saved_spec_t *it = &(save.items[k - 1]);
            if (it->spec != NULL)
               tree_set_spec(it->inst, it->spec);
            else
               tree_clear_spec(it->inst);
         }

         free(save.items);
      }

      elab_finish_gen_block(b, &new_ctx);
   }
}

static bool elab_generate_test(tree_t value, const elab_ctx_t *ctx)
{
   bool test;
   if (folded_bool(value, &test))
      return test;

   tree_t folded = elab_eval_expr(value, ctx);

   if (folded_bool(folded, &test))
      return test;

   error_at(tree_loc(value), "generate expression is not static");
   return false;
}

static void elab_if_generate(tree_t t, const elab_ctx_t *ctx)
{
   const int nconds = tree_conds(t);
   for (int i = 0; i < nconds; i++) {
      tree_t cond = tree_cond(t, i);
      if (!tree_has_value(cond) || elab_generate_test(tree_value(cond), ctx)) {
         tree_t b = tree_new(T_BLOCK);
         tree_set_loc(b, tree_loc(cond));
         tree_set_ident(b, tree_ident(cond));

         tree_add_stmt(ctx->out, b);
         hash_put(ctx->block_parents, b, ctx->out);

         ident_t name = tree_ident(cond);
         ident_t ndotted = ident_prefix(ctx->dotted, name, '.');

         elab_ctx_t new_ctx = {
            .out    = b,
            .dotted = ndotted,
         };
         elab_inherit_context(&new_ctx, ctx);
         elab_pass_vunits(tree_ident(t), &new_ctx, false);

         elab_cover_block(&new_ctx, t);
         elab_push_scope(t, &new_ctx);
         elab_decls(cond, &new_ctx);
         elab_vhdl_processes(cond, &new_ctx);

         if (error_count() == 0) {
            vhdl_cover_block(b, new_ctx.cover, new_ctx.cscope);
            elab_lower(b, &new_ctx);
            elab_vhdl_sub_blocks(cond, &new_ctx);
         }

         elab_finish_gen_block(b, &new_ctx);
         return;
      }
   }
}

static void elab_case_generate(tree_t t, const elab_ctx_t *ctx)
{
   void *context = *mptr_get(ctx->scope->privdata);
   tree_t chosen = eval_case(ctx->jit, t, ctx->lowered, context);
   if (chosen == NULL)
      return;

   ident_t id = tree_has_ident(chosen) ? tree_ident(chosen) : tree_ident(t);

   tree_t b = tree_new(T_BLOCK);
   tree_set_loc(b, tree_loc(chosen));
   tree_set_ident(b, id);

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);

   ident_t ndotted = ident_prefix(ctx->dotted, id, '.');

   elab_ctx_t new_ctx = {
      .out    = b,
      .dotted = ndotted,
   };
   elab_inherit_context(&new_ctx, ctx);
   elab_pass_vunits(tree_ident(t), &new_ctx, false);

   elab_cover_block(&new_ctx, t);
   elab_push_scope(t, &new_ctx);
   elab_decls(chosen, &new_ctx);
   elab_vhdl_processes(chosen, &new_ctx);

   if (error_count() == 0) {
      vhdl_cover_block(b, new_ctx.cover, new_ctx.cscope);
      elab_lower(b, &new_ctx);
      elab_vhdl_sub_blocks(chosen, &new_ctx);
   }

   elab_finish_gen_block(b, &new_ctx);
}

typedef struct {
   tree_t      agg;
   tree_t      port;
   type_t      proxy_type;
   port_mode_t mode;
   tree_t      proxy_port;
} sigassoc_item_t;

typedef A(sigassoc_item_t) sigassoc_list_t;

static bool elab_sigassoc_is_signal_ref(tree_t t)
{
   for (;;) {
      switch (tree_kind(t)) {
      case T_ARRAY_REF:
      case T_ARRAY_SLICE:
      case T_RECORD_REF:
         t = tree_value(t);
         break;
      case T_REF:
         if (!tree_has_ref(t))
            return false;
         else {
            tree_t d = tree_ref(t);
            const tree_kind_t dk = tree_kind(d);
            if (dk == T_SIGNAL_DECL)
               return true;
            else if (dk == T_PORT_DECL)
               return tree_class(d) == C_SIGNAL;
            else if (dk == T_ALIAS && tree_has_value(d))
               t = tree_value(d);
            else
               return false;
         }
         break;
      default:
         return false;
      }
   }
}

static tree_t elab_sigassoc_base_decl(tree_t t)
{
   for (;;) {
      switch (tree_kind(t)) {
      case T_ARRAY_REF:
      case T_ARRAY_SLICE:
      case T_RECORD_REF:
         t = tree_value(t);
         break;
      case T_REF:
         if (!tree_has_ref(t))
            return NULL;
         else {
            tree_t d = tree_ref(t);
            if (tree_kind(d) == T_ALIAS && tree_has_value(d))
               t = tree_value(d);
            else
               return d;
         }
         break;
      default:
         return NULL;
      }
   }
}

static void elab_sigassoc_collect_cb(tree_t t, void *ctx)
{
   sigassoc_list_t *list = ctx;
   const tree_kind_t kind = tree_kind(t);
   if (kind != T_PCALL && kind != T_FCALL
       && kind != T_PROT_PCALL && kind != T_PROT_FCALL)
      return;

   if (!tree_has_ref(t))
      return;

   tree_t decl = tree_ref(t);
   const int nparams = tree_params(t);
   const int nports = tree_ports(decl);
   for (int i = 0; i < nparams && i < nports; i++) {
      tree_t p = tree_param(t, i);
      tree_t v = tree_value(p);
      if (tree_kind(v) != T_AGGREGATE || tree_assocs(v) <= 1)
         continue;

      tree_t port = tree_port(decl, i);
      if (tree_class(port) == C_SIGNAL && type_is_array(tree_type(port))) {
         sigassoc_item_t item = {
            .agg  = v,
            .port = port,
            .mode = tree_subkind(port),
         };
         APUSH(*list, item);
      }
   }
}

static bool elab_process_has_sigassoc(tree_t proc)
{
   sigassoc_list_t list = AINIT;
   tree_visit(proc, elab_sigassoc_collect_cb, &list);
   const bool found = list.count > 0;
   ACLEAR(list);
   return found;
}

static void elab_sigassoc_collect_drivers_cb(tree_t t, void *ctx)
{
   hset_t *drivers = ctx;
   const tree_kind_t kind = tree_kind(t);
   if (kind == T_SIGNAL_ASSIGN || kind == T_DUMMY_DRIVER) {
      tree_t d = elab_sigassoc_base_decl(tree_target(t));
      if (d != NULL)
         hset_insert(drivers, d);
   }
}

static tree_t elab_sigassoc_index_lit(type_t idx_type, int64_t val)
{
   if (type_is_enum(idx_type)) {
      type_t base = type_base_recur(idx_type);
      return make_ref(type_enum_literal(base, (unsigned)val));
   }
   else {
      tree_t lit = tree_new(T_LITERAL);
      tree_set_subkind(lit, L_INT);
      tree_set_ival(lit, val);
      tree_set_type(lit, idx_type);
      return lit;
   }
}

static int elab_cmp_int64(const void *a, const void *b)
{
   int64_t x = *(const int64_t *)a;
   int64_t y = *(const int64_t *)b;
   return (x > y) - (x < y);
}

static bool elab_sigassoc_validate(tree_t proc, sigassoc_list_t *list)
{
   hset_t *drivers = NULL;

   for (unsigned i = 0; i < list->count; i++) {
      sigassoc_item_t *it = &(list->items[i]);
      type_t ptype = tree_type(it->port);
      tree_t agg = it->agg;
      const int nassocs = tree_assocs(agg);

      if (!type_is_homogeneous(ptype) || dimension_of(ptype) != 1)
         return false;

      int64_t *indices LOCAL = xmalloc_array(nassocs, sizeof(int64_t));
      for (int j = 0; j < nassocs; j++) {
         tree_t a = tree_assoc(agg, j);
         if (tree_subkind(a) != A_NAMED || !tree_has_name(a))
            return false;
         if (!folded_int(tree_name(a), &indices[j]))
            return false;
         tree_t actual = tree_value(a);
         if (!elab_sigassoc_is_signal_ref(actual))
            return false;

         if (it->mode != PORT_IN && !type_is_resolved(tree_type(actual))) {
            if (drivers == NULL) {
               drivers = hset_new(16);
               tree_visit(proc, elab_sigassoc_collect_drivers_cb, drivers);
            }
            tree_t d = elab_sigassoc_base_decl(actual);
            if (d != NULL && hset_contains(drivers, d)) {
               hset_free(drivers);
               return false;
            }
         }
      }

      if (!type_is_unconstrained(ptype) && type_const_bounds(ptype)) {
         it->proxy_type = ptype;
      }
      else if (type_is_unconstrained(ptype)) {
         qsort(indices, nassocs, sizeof(int64_t), elab_cmp_int64);
         for (int j = 1; j < nassocs; j++) {
            if (indices[j] != indices[j - 1] + 1) {
               if (drivers != NULL) hset_free(drivers);
               return false;   // Duplicate or gap in unconstrained range
            }
         }

         const int64_t min_i = indices[0];
         const int64_t max_i = indices[nassocs - 1];
         type_t idx_type = index_type_of(ptype, 0);
         const range_kind_t dir = direction_of(idx_type, 0);

         tree_t r = tree_new(T_RANGE);
         tree_set_loc(r, tree_loc(agg));
         tree_set_subkind(r, dir);
         tree_set_type(r, idx_type);
         tree_set_left(r, elab_sigassoc_index_lit(
                          idx_type, dir == RANGE_TO ? min_i : max_i));
         tree_set_right(r, elab_sigassoc_index_lit(
                           idx_type, dir == RANGE_TO ? max_i : min_i));

         tree_t c = tree_new(T_CONSTRAINT);
         tree_set_loc(c, tree_loc(agg));
         tree_set_subkind(c, C_INDEX);
         tree_add_range(c, r);

         type_t sub = type_new(T_SUBTYPE);
         type_set_base(sub, ptype);
         type_set_constraint(sub, c);
         it->proxy_type = sub;
      }
      else {
         if (drivers != NULL) hset_free(drivers);
         return false;
      }
   }

   if (drivers != NULL)
      hset_free(drivers);

   return true;
}

static void elab_sigassoc_collect_nodes_cb(tree_t t, void *ctx)
{
   APUSH(*(tree_list_t *)ctx, t);
}

static bool elab_sigassoc_copy_pred(tree_t t, void *ctx)
{
   return false;
}

typedef struct {
   sigassoc_list_t *list;
   unsigned         pos;
} sigassoc_replace_t;

static void elab_sigassoc_replace_cb(tree_t t, void *ctx)
{
   sigassoc_replace_t *r = ctx;
   const tree_kind_t kind = tree_kind(t);
   if (kind != T_PCALL && kind != T_FCALL
       && kind != T_PROT_PCALL && kind != T_PROT_FCALL)
      return;

   if (!tree_has_ref(t))
      return;

   tree_t decl = tree_ref(t);
   const int nparams = tree_params(t);
   const int nports = tree_ports(decl);
   for (int i = 0; i < nparams && i < nports; i++) {
      tree_t p = tree_param(t, i);
      tree_t v = tree_value(p);
      if (tree_kind(v) != T_AGGREGATE || tree_assocs(v) <= 1)
         continue;

      tree_t port = tree_port(decl, i);
      if (tree_class(port) == C_SIGNAL && type_is_array(tree_type(port))) {
         assert(r->pos < r->list->count);
         tree_t ref = make_ref(r->list->items[r->pos++].proxy_port);
         tree_set_loc(ref, tree_loc(v));
         tree_set_value(p, ref);
      }
   }
}

static void elab_sigassoc_process(tree_t proc, const elab_ctx_t *ctx)
{
   sigassoc_list_t list = AINIT;
   tree_visit(proc, elab_sigassoc_collect_cb, &list);
   assert(list.count > 0);

   if (!elab_sigassoc_validate(proc, &list)) {
      sigassoc_item_t *first = &(list.items[0]);
      error_at(tree_loc(first->agg), "sorry, individual association of several "
               "elements of signal parameter %pI is not yet supported",
               tree_ident(first->port));
      ACLEAR(list);
      return;
   }

   ident_t id = ident_prefix(tree_ident(proc), ident_new("sigassoc"), '$');
   ident_t ndotted = ident_prefix(ctx->dotted, id, '.');

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, id);
   tree_set_loc(b, tree_loc(proc));

   tree_t h = tree_new(T_HIER);
   tree_set_loc(h, tree_loc(proc));
   tree_set_subkind(h, T_BLOCK);
   tree_set_ref(h, b);
   tree_set_ident(h, ndotted);
   tree_set_ident2(h, ndotted);
   tree_add_decl(b, h);

   for (unsigned i = 0; i < list.count; i++) {
      sigassoc_item_t *it = &(list.items[i]);
      ident_t pname = ident_sprintf("sig_%u", i);

      tree_t pport = tree_new(T_PORT_DECL);
      tree_set_loc(pport, tree_loc(it->agg));
      tree_set_ident(pport, pname);
      tree_set_type(pport, it->proxy_type);
      tree_set_class(pport, C_SIGNAL);
      tree_set_subkind(pport, it->mode);
      tree_add_port(b, pport);
      it->proxy_port = pport;

      type_t elem_type = type_elem(it->proxy_type);
      const int nassocs = tree_assocs(it->agg);
      bool any_init = false, init_ok = (it->mode != PORT_IN);
      for (int j = 0; j < nassocs; j++) {
         tree_t a = tree_assoc(it->agg, j);

         tree_t aref = tree_new(T_ARRAY_REF);
         tree_set_loc(aref, tree_loc(a));
         tree_set_value(aref, make_ref(pport));
         tree_set_type(aref, elem_type);
         add_param(aref, tree_name(a), P_POS, NULL);

         tree_t pm = tree_new(T_PARAM);
         tree_set_loc(pm, tree_loc(a));
         tree_set_subkind(pm, P_NAMED);
         tree_set_name(pm, aref);
         tree_set_value(pm, tree_value(a));
         tree_add_param(b, pm);

         if (init_ok) {
            tree_t actual = tree_value(a);
            if (tree_kind(actual) == T_REF && tree_has_ref(actual)) {
               tree_t d = tree_ref(actual);
               if ((tree_kind(d) == T_SIGNAL_DECL
                    || tree_kind(d) == T_PORT_DECL)
                   && tree_has_value(d)) {
                  if (is_literal(tree_value(d)))
                     any_init = true;
                  else
                     init_ok = false;
               }
            }
            else
               init_ok = false;
         }
      }

      if (any_init && init_ok) {
         tree_t init_agg = tree_new(T_AGGREGATE);
         tree_set_loc(init_agg, tree_loc(it->agg));
         tree_set_type(init_agg, it->proxy_type);
         for (int j = 0; j < nassocs; j++) {
            tree_t a = tree_assoc(it->agg, j);
            tree_t d = tree_ref(tree_value(a));
            tree_t iv = tree_has_value(d)
               ? tree_value(d)
               : tree_left(range_of(elem_type, 0));

            tree_t ia = tree_new(T_ASSOC);
            tree_set_loc(ia, tree_loc(a));
            tree_set_subkind(ia, A_NAMED);
            tree_set_name(ia, tree_name(a));
            tree_set_value(ia, iv);
            tree_add_assoc(init_agg, ia);
         }
         tree_set_value(pport, init_agg);
      }
   }

   tree_list_t nodes = AINIT;
   tree_visit(proc, elab_sigassoc_collect_nodes_cb, &nodes);

   tree_t roots[] = { proc };
   object_copy_ctx_t *cctx = tree_copy_begin(roots, 1, elab_sigassoc_copy_pred,
                                             NULL, NULL, NULL, NULL, NULL);
   for (unsigned i = 0; i < nodes.count; i++)
      tree_copy_mark(nodes.items[i], cctx);
   tree_copy_finish(roots, 1, cctx);
   ACLEAR(nodes);

   tree_t proc_copy = roots[0];
   sigassoc_replace_t rep = { .list = &list, .pos = 0 };
   tree_visit(proc_copy, elab_sigassoc_replace_cb, &rep);
   assert(rep.pos == list.count);

   tree_add_stmt(b, proc_copy);
   tree_add_stmt(ctx->out, b);

   ACLEAR(list);

   elab_ctx_t new_ctx = {
      .out    = b,
      .dotted = ndotted,
   };
   elab_inherit_context(&new_ctx, ctx);
   elab_lower(b, &new_ctx);
   elab_finish_gen_block(b, &new_ctx);
}

static void elab_vhdl_processes(tree_t t, const elab_ctx_t *ctx)
{
   const int nstmts = tree_stmts(t);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(t, i);

      switch (tree_kind(s)) {
      case T_PROCESS:
         if (!elab_process_has_sigassoc(s)) {
            tree_add_stmt(ctx->out, s);
            if (ctx->stats != NULL)
               ctx->stats->vhdl_procs++;
         }
         break;
      case T_PSL_DIRECT:
         tree_add_stmt(ctx->out, s);
         break;
      default:
         break;
      }
   }
}

static void elab_vhdl_sub_blocks(tree_t t, const elab_ctx_t *ctx)
{
   const int nstmts = tree_stmts(t);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(t, i);

      switch (tree_kind(s)) {
      case T_INSTANCE:
         elab_instance(s, ctx);
         break;
      case T_BLOCK:
         elab_vhdl_block(s, ctx);
         break;
      case T_FOR_GENERATE:
         elab_for_generate(s, ctx);
         break;
      case T_IF_GENERATE:
         elab_if_generate(s, ctx);
         break;
      case T_CASE_GENERATE:
         elab_case_generate(s, ctx);
         break;
      case T_PROCESS:
         if (elab_process_has_sigassoc(s))
            elab_sigassoc_process(s, ctx);
         break;
      case T_PSL_DIRECT:
         break;
      default:
         fatal_trace("unexpected statement %s", tree_kind_str(tree_kind(s)));
      }
   }
}

static void elab_vhdl_block(tree_t t, const elab_ctx_t *ctx)
{
   ident_t id = tree_ident(t);

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, id);
   tree_set_loc(b, tree_loc(t));

   tree_add_stmt(ctx->out, b);
   hash_put(ctx->block_parents, b, ctx->out);

   ident_t ndotted = ident_prefix(ctx->dotted, id, '.');

   elab_ctx_t new_ctx = {
      .out    = b,
      .dotted = ndotted,
   };
   elab_inherit_context(&new_ctx, ctx);
   elab_pass_vunits(tree_ident(t), &new_ctx, false);

   elab_cover_block(&new_ctx, t);
   elab_push_scope(t, &new_ctx);
   elab_generics(t, t, &new_ctx);
   elab_ports(t, t, &new_ctx);
   elab_decls(t, &new_ctx);
   elab_vhdl_processes(t, &new_ctx);

   if (elab_new_errors(&new_ctx) == 0) {
      vhdl_cover_block(b, new_ctx.cover, new_ctx.cscope);
      elab_lower(b, &new_ctx);
      elab_vhdl_sub_blocks(t, &new_ctx);
   }

   elab_finish_gen_block(b, &new_ctx);
}

static tree_t elab_top_level_binding(tree_t arch, const elab_ctx_t *ctx)
{
   tree_t inst = tree_new(T_INSTANCE);
   tree_set_ident(inst, ident_rfrom(tree_ident(tree_primary(arch)), '.'));
   tree_set_loc(inst, tree_loc(arch));
   tree_set_ref(inst, arch);
   tree_set_class(inst, C_ARCHITECTURE);

   tree_t entity = tree_primary(arch);
   const int ngenerics = tree_generics(entity);

   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(entity, i);
      ident_t name = tree_ident(g);
      tree_flags_t flags = tree_flags(g);

      if (flags & TREE_F_PREDEFINED)
         continue;    // Predefined generic subprograms
      else if (tree_class(g) != C_CONSTANT) {
         error_at(tree_loc(g), "only constant top-level generics are "
                  "supported");
         continue;
      }

      tree_t value = elab_find_generic_override(g, ctx);

      if (value == NULL && (flags & TREE_F_VITAL))
         value = vital_override_generic(g);

      if (value == NULL && tree_has_value(g))
         value = tree_value(g);

      if (value == NULL) {
         error_at(tree_loc(g), "generic %pI of top-level entity must have "
                  "default value or be specified using -gNAME=VALUE", name);
         continue;
      }

      tree_t map = tree_new(T_PARAM);
      tree_set_subkind(map, P_POS);
      tree_set_pos(map, i);
      tree_set_value(map, value);

      tree_add_genmap(inst, map);
   }

   const int nports = tree_ports(entity);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(entity, i);

      tree_t m = tree_new(T_PARAM);
      tree_set_subkind(m, P_POS);
      tree_set_pos(m, i);

      if (tree_class(p) == C_VARIABLE) {
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(p));
         diag_printf(d, "top-level port %pI with variable class cannot be "
                     "unconnected", tree_ident(p));
         diag_lrm(d, STD_19, "6.5.6.3");
         diag_emit(d);
      }
      else if (tree_subkind(p) == PORT_IN && tree_has_value(p)) {
         if (is_unbounded_default(tree_value(p)))
            error_at(tree_loc(p), "unconnected top-level port %pI cannot "
                     "have unconstrained type %pT with a default value "
                     "that has an others choice and no index range",
                     tree_ident(p), tree_type(p));

         tree_set_value(m, tree_value(p));
      }
      else {
         type_t type = tree_type(p);
         if (type_is_unconstrained(type))
            error_at(tree_loc(p), "unconnected top-level port %pI cannot have "
                     "unconstrained type %pT", tree_ident(p), type);

         tree_t open = tree_new(T_OPEN);
         tree_set_type(open, type);
         tree_set_loc(open, tree_loc(p));

         tree_set_value(m, open);
      }

      tree_add_param(inst, m);
   }

   return inst;
}

void elab_set_generic(const char *name, const char *value)
{
   ident_t id = ident_new(name);

   for (generic_list_t *it = generic_override; it != NULL; it = it->next) {
      if (it->name == id)
         fatal("generic %s already has value '%s'", name, it->value);
   }

   generic_list_t *new = xmalloc(sizeof(generic_list_t));
   new->name  = id;
   new->value = xstrdup(value);
   new->next  = generic_override;

   generic_override = new;
}

typedef struct {
   const elab_ctx_t *ctx;
   hset_t           *seen;
   unsigned          log10;
   vlog_node_t       scaled;     // A module with a time unit
   vlog_node_t       unscaled;   // A module using the default time unit
} elab_precision_t;

static void elab_scan_vhdl_precision(tree_t arch, elab_precision_t *p);

static void elab_vhdl_root(tree_t t, const elab_ctx_t *ctx)
{
   tree_t arch = t;
   switch (tree_kind(t)) {
   case T_ENTITY:
      arch = elab_pick_arch(t, tree_loc(t), ctx);
      // Fall-through
   case T_ARCH:
      {
         tree_t bind = elab_top_level_binding(arch, ctx);

         if (error_count() == 0)
            elab_architecture(bind, arch, ctx);
      }
      break;
   case T_CONFIGURATION:
      {
         // The block configuration follows any use clauses and attribute
         // specifications of the configuration declarative part
         tree_t config = tree_decl(t, tree_decls(t) - 1);
         assert(tree_kind(config) == T_BLOCK_CONFIG);

         tree_t inst = elab_top_level_binding(tree_ref(config), ctx);

         if (error_count() == 0)
            elab_configuration(inst, t, ctx);
      }
      break;
   default:
      fatal("%pI is not a suitable top-level unit", tree_ident(t));
   }
}

static void elab_scan_precision(vlog_node_t mod, elab_precision_t *p);
static void elab_scan_vhdl_precision(tree_t arch, elab_precision_t *p);

static void elab_scan_package_precision(ident_t name, elab_precision_t *p)
{
   // A package or compilation unit that is used by a module and every
   // package it imports

   if (name == NULL)
      return;

   lib_t lib = lib_find(ident_until(name, '.'));
   if (lib == NULL)
      return;

   object_t *obj = lib_get_generic(lib, name, NULL);
   vlog_node_t pack = obj != NULL ? vlog_from_object(obj) : NULL;
   if (pack == NULL || hset_contains(p->seen, pack))
      return;

   switch (vlog_kind(pack)) {
   case V_PACKAGE:
      {
         const unsigned log10 = VLOG_TIME_LOG10(vlog_ival(pack));
         if (log10 != VLOG_TIME_UNSCALED)
            p->log10 = MIN(p->log10, log10);
         else
            p->log10 = MIN(p->log10, VLOG_DEFAULT_LOG10);
      }
      break;
   case V_NAMESPACE:
      break;
   default:
      return;
   }

   hset_insert(p->seen, pack);

   const int ndecls = vlog_decls(pack);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(pack, i);
      if (vlog_kind(d) == V_IMPORT_DECL && vlog_has_ref(d))
         elab_scan_package_precision(vlog_ident(vlog_ref(d)), p);
   }
}

static void elab_scan_precision_cb(vlog_node_t v, void *arg)
{
   elab_precision_t *p = arg;

   ident_t qual;
   object_t *obj = elab_find_instance_unit(v, p->ctx, &qual);
   if (obj == NULL)
      return;

   vlog_node_t mod = vlog_from_object(obj);
   if (mod != NULL)
      elab_scan_precision(mod, p);
   else {
      tree_t entity = tree_from_object(obj);
      if (entity != NULL && tree_kind(entity) == T_ENTITY
          && !hset_contains(p->seen, entity)) {
         hset_insert(p->seen, entity);
         elab_scan_vhdl_precision(elab_pick_arch(entity, tree_loc(entity),
                                                 p->ctx), p);
      }
   }
}

static void elab_scan_precision(vlog_node_t mod, elab_precision_t *p)
{
   // The time precision of the design is the smallest of any module
   // that might be instantiated

   if (hset_contains(p->seen, mod))
      return;

   hset_insert(p->seen, mod);

   if (vlog_kind(mod) == V_MODULE) {
      const unsigned log10 = VLOG_TIME_LOG10(vlog_ival(mod));
      if (log10 != VLOG_TIME_UNSCALED) {
         p->log10 = MIN(p->log10, log10);
         if (p->scaled == NULL)
            p->scaled = mod;
      }
      else {
         p->log10 = MIN(p->log10, VLOG_DEFAULT_LOG10);
         if (p->unscaled == NULL)
            p->unscaled = mod;
      }

      const int nstmts = vlog_stmts(mod);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(mod, i);
         if (vlog_kind(s) != V_INITIAL || vlog_stmts(s) != 1)
            continue;

         vlog_node_t call = vlog_stmt(s, 0);
         if (vlog_kind(call) != V_SYS_TCALL)
            continue;

         const char *name = istr(vlog_ident(call));
         if (strncmp(name, "$__init:", 8) == 0)
            elab_scan_package_precision(ident_new(name + 8), p);
      }
   }

   vlog_visit_only(mod, elab_scan_precision_cb, p, V_INST_LIST);
}

static void elab_scan_vhdl_instance_cb(tree_t t, void *arg)
{
   elab_precision_t *p = arg;

   if (tree_kind(t) != T_INSTANCE || !tree_has_ref(t))
      return;

   tree_t ref = tree_ref(t);
   ident_t name = tree_ident(ref), qual;
   if (tree_kind(ref) == T_COMPONENT)
      name = ident_rfrom(name, '.') ?: name;
   else if (tree_kind(ref) != T_ENTITY)
      return;

   object_t *obj = elab_find_unit_by_name(name, p->ctx, &qual);
   if (obj == NULL)
      return;

   vlog_node_t mod = vlog_from_object(obj);
   if (mod != NULL) {
      elab_scan_precision(mod, p);
      return;
   }

   tree_t entity = tree_from_object(obj);
   if (entity != NULL && tree_kind(entity) == T_ENTITY
       && !hset_contains(p->seen, entity)) {
      hset_insert(p->seen, entity);
      elab_scan_vhdl_precision(elab_pick_arch(entity, tree_loc(entity),
                                              p->ctx), p);
   }
}

static void elab_scan_vhdl_precision(tree_t arch, elab_precision_t *p)
{
   tree_visit_only(arch, elab_scan_vhdl_instance_cb, p, T_INSTANCE);
}

static vlog_node_t elab_vlog_generic_value(vlog_node_t decl, const char *str)
{
   // Value of a parameter given on the command line: a string in
   // quotes or for a string parameter, a real number for a real
   // parameter or with a fraction or exponent, otherwise a Verilog number

   vlog_node_t type = vlog_has_type(decl) ? vlog_get_type(decl) : NULL;
   const bool is_string = type != NULL && vlog_kind(type) == V_DATA_TYPE
      && vlog_subkind(type) == DT_STRING;
   const size_t len = strlen(str);

   if (str[0] == '"' || is_string) {
      const bool quoted = str[0] == '"' && len >= 2 && str[len - 1] == '"';
      vlog_node_t v = vlog_new(V_STRING);
      vlog_set_number(v, quoted ? number_from_string(str + 1, len - 2)
                      : number_from_string(str, len));
      vlog_set_loc(v, vlog_loc(decl));
      return v;
   }

   char *end;
   const double real = strtod(str, &end);
   if (*end == '\0' && end != str
       && ((type != NULL && vlog_is_real(type)) || strpbrk(str, ".eE"))) {
      vlog_node_t v = vlog_new(V_REAL);
      vlog_set_dval(v, real);
      vlog_set_loc(v, vlog_loc(decl));
      return v;
   }

   vlog_node_t v = vlog_new(V_NUMBER);
   vlog_set_number(v, number_new(str, vlog_loc(decl)));
   vlog_set_loc(v, vlog_loc(decl));
   return v;
}

static void elab_verilog_root(vlog_node_t v, const elab_ctx_t *ctx)
{
   if (vlog_kind(v) != V_MODULE && vlog_kind(v) != V_PROGRAM
       && vlog_kind(v) != V_PRIMITIVE) {
      error_at(vlog_loc(v), "%s %pQ cannot be elaborated as a top-level "
               "unit", vlog_kind(v) == V_PACKAGE ? "package" : "this unit",
               vlog_ident2(v));
      return;
   }

   ident_t label = vlog_ident2(v);

   vlog_node_t stmt = vlog_new(V_MOD_INST);
   vlog_set_ident(stmt, label);

   // Parameters of the top-level module may be given with -g
   A(vlog_node_t) overrides = AINIT;
   const int ndecls = vlog_decls(v);
   for (int i = 0; i < ndecls && generic_override != NULL; i++) {
      vlog_node_t d = vlog_decl(v, i);
      if (vlog_kind(d) != V_PARAM_DECL)
         continue;

      ident_t name = vlog_ident(d);

      generic_list_t **it, *tmp;
      for (it = &generic_override;
           *it && (*it)->name != name && !ident_casecmp((*it)->name, name);
           it = &((*it)->next))
         ;

      if (*it == NULL)
         continue;

      vlog_node_t assign = vlog_new(V_PARAM_ASSIGN);
      vlog_set_ident(assign, name);
      vlog_set_value(assign, elab_vlog_generic_value(d, (*it)->value));
      vlog_set_loc(assign, vlog_loc(d));
      APUSH(overrides, assign);

      *it = (tmp = (*it))->next;
      free(tmp->value);
      free(tmp);
   }

   vlog_node_t list = vlog_new(V_INST_LIST);
   vlog_set_ident(list, label);
   vlog_add_stmt(list, stmt);
   vlog_set_loc(list, vlog_loc(v));

   for (int i = 0; i < overrides.count; i++)
      vlog_add_param(list, overrides.items[i]);
   ACLEAR(overrides);

   elab_ctx_t root_ctx = *ctx;
   if (ctx->config != NULL) {
      vlog_node_t def = vlog_config_default_liblist(ctx->config);
      root_ctx.cfg_liblist = vlog_config_effective_liblist(
         ctx->config, label, label, def);
   }

   elab_verilog_module(NULL, label, v, list, stmt, NULL, &root_ctx);
}

static vlog_node_t elab_hier_ref_decl(tree_t b, ident_t id)
{
   const int ndecls = tree_decls(b);
   for (int i = 0; i < ndecls; i++) {
      tree_t wrap = tree_decl(b, i);
      if (tree_kind(wrap) != T_VERILOG)
         continue;

      vlog_node_t vd = tree_vlog(wrap);
      if (vlog_kind(vd) != V_PORT_MAP && vlog_has_ident(vd)
          && vlog_ident(vd) == id)
         return vd;
   }

   return NULL;
}

static bool elab_has_child_block(tree_t b, ident_t id)
{
   return vlog_block_find_child(b, id) != NULL;
}

static tree_t elab_find_vhdl_signal(tree_t b, ident_t id)
{
   b = vlog_hier_target_block(b, id);

   tree_t obj = vlog_hier_vhdl_port(b, id);
   const int ndecls = tree_decls(b);
   for (int i = 0; obj == NULL && i < ndecls; i++) {
      tree_t d = tree_decl(b, i);
      if (tree_kind(d) == T_SIGNAL_DECL && ident_casecmp(tree_ident(d), id))
         obj = d;
   }

   return obj;
}

static bool elab_mod_ref_has_block(tree_t b, vlog_node_t mr)
{
   // The name selects an instance or a VHDL generate block, which may be
   // one level down in the shim of a VHDL entity instantiated from Verilog

   ident_t id = vlog_ident(mr);

   ident_t alt = id;
   int64_t index;
   if (vlog_params(mr) > 0 && vlog_get_const(vlog_param(mr, 0), &index))
      alt = ident_sprintf("%s(%"PRIi64")", istr(id), index);

   if (elab_has_child_block(b, id) || elab_has_child_block(b, alt))
      return true;

   return tree_stmts(b) == 1 && tree_kind(tree_stmt(b, 0)) == T_BLOCK
      && (elab_has_child_block(tree_stmt(b, 0), id)
          || elab_has_child_block(tree_stmt(b, 0), alt));
}

static bool elab_is_vhdl_record_signal(tree_t b, ident_t id)
{
   tree_t obj = elab_find_vhdl_signal(b, id);
   if (obj == NULL)
      return false;

   type_t type = tree_type(obj);
   while (type_is_array(type))
      type = type_elem(type);

   return type_is_record(type);
}

static vlog_node_t elab_vhdl_dim(const loc_t *loc, vlog_dimension_kind_t kind,
                                 int64_t left, int64_t right)
{
   vlog_node_t l = vlog_new(V_NUMBER);
   vlog_set_number(l, number_from_int(left));
   vlog_set_loc(l, loc);

   vlog_node_t r = vlog_new(V_NUMBER);
   vlog_set_number(r, number_from_int(right));
   vlog_set_loc(r, loc);

   vlog_node_t dim = vlog_new(V_DIMENSION);
   vlog_set_subkind(dim, kind);
   vlog_set_left(dim, l);
   vlog_set_right(dim, r);
   vlog_set_loc(dim, loc);
   return dim;
}

static bool elab_vhdl_is_logic_array(type_t type)
{
   // An array of standard logic with any number of nested dimensions

   type_t std_ulogic = ieee_type(IEEE_STD_ULOGIC);

   while (type_is_array(type))
      type = type_elem(type);

   return type_eq(type_base_recur(type), std_ulogic);
}

static vlog_node_t elab_vhdl_data_type(const loc_t *loc, ident_t name,
                                       type_t type, vlog_node_t *bounds,
                                       bool quiet)
{
   // Standard logic scalars and vectors have a Verilog equivalent

   type_t std_ulogic = ieee_type(IEEE_STD_ULOGIC);

   vlog_node_t dt = vlog_new(V_DATA_TYPE);
   vlog_set_subkind(dt, DT_LOGIC);
   vlog_set_loc(dt, loc);

   *bounds = NULL;

   if (type_is_array(type) && elab_vhdl_is_logic_array(type)) {
      // Each dimension of an array of vectors is a packed dimension
      for (type_t t = type; type_is_array(t); t = type_elem(t)) {
         const int ndims = dimension_of(t);
         for (int i = 0; i < ndims; i++) {
            int64_t low, high;
            tree_t r;
            if (!type_const_bounds(t) || (r = range_of(t, i)) == NULL
                || tree_subkind(r) == RANGE_EXPR
                || !folded_bounds(r, &low, &high) || low > high) {
               if (!quiet)
                  error_at(loc, "sorry, the bounds of VHDL signal %pI must be "
                           "known during elaboration to be the target of a "
                           "hierarchical reference", name);
               return NULL;
            }

            const bool downto = tree_subkind(r) == RANGE_DOWNTO;
            vlog_add_range(dt, elab_vhdl_dim(loc, V_DIM_PACKED,
                                             downto ? high : low,
                                             downto ? low : high));
         }
      }
   }
   else if (type_is_integer(type)) {
      // The bounds are kept to bind to the signal
      int64_t low, high;
      tree_t r = range_of(type, 0);
      if (r == NULL || tree_subkind(r) == RANGE_EXPR
          || !folded_bounds(r, &low, &high)) {
         if (!quiet)
            error_at(loc, "sorry, the bounds of VHDL signal %pI must be "
                     "known during elaboration to be the target of a "
                     "hierarchical reference", name);
         return NULL;
      }

      vlog_set_subkind(dt, DT_INT);
      vlog_set_flags(dt, VLOG_F_SIGNED);

      *bounds = elab_vhdl_dim(loc, V_DIM_PACKED, low, high);
   }
   else if (!type_eq(type_base_recur(type), std_ulogic)) {
      if (!quiet)
         error_at(loc, "sorry, only VHDL signals of type STD_LOGIC, "
                  "STD_LOGIC_VECTOR or INTEGER can be the target of a "
                  "hierarchical reference");
      return NULL;
   }

   return dt;
}

static vlog_node_t elab_hier_ref_vhdl(vlog_node_t v, tree_t obj)
{
   vlog_node_t d_bounds;
   vlog_node_t dt = elab_vhdl_data_type(vlog_loc(v), tree_ident(obj),
                                        tree_type(obj), &d_bounds, false);
   if (dt == NULL)
      return v;

   vlog_node_t d = vlog_new(V_VAR_DECL);
   if (d_bounds != NULL)
      vlog_set_value(d, d_bounds);
   vlog_set_ident(d, tree_ident(obj));
   vlog_set_type(d, dt);
   vlog_set_flags(d, VLOG_F_VHDL);
   vlog_set_loc(d, vlog_loc(v));

   vlog_set_ident(v, tree_ident(obj));
   vlog_set_ref(v, d);
   return v;
}

static bool elab_vhdl_array_dim(const loc_t *loc, ident_t name, type_t type,
                                vlog_node_t *dim)
{
   // A one dimensional array of records with constant bounds

   int64_t low, high;
   tree_t r;
   if (dimension_of(type) != 1 || !type_is_record(type_elem(type))
       || !type_const_bounds(type) || (r = range_of(type, 0)) == NULL
       || tree_subkind(r) == RANGE_EXPR || !folded_bounds(r, &low, &high)
       || low > high) {
      error_at(loc, "sorry, %pI must be a one dimensional array of records "
               "with bounds known during elaboration to be the target of a "
               "hierarchical reference", name);
      return false;
   }

   const bool downto = tree_subkind(r) == RANGE_DOWNTO;
   *dim = elab_vhdl_dim(loc, V_DIM_UNPACKED, downto ? high : low,
                        downto ? low : high);
   return true;
}

static vlog_node_t elab_vhdl_record_decl(const loc_t *loc, type_t type)
{
   // Describe a VHDL record as an unpacked structure so that the layout
   // of the record of signals can be recreated

   type_t base = type_base_recur(type);

   vlog_node_t s = vlog_new(V_STRUCT_DECL);
   vlog_set_ident(s, type_ident(base));
   vlog_set_loc(s, loc);

   const int nfields = type_fields(base);
   for (int i = 0; i < nfields; i++) {
      tree_t f = type_field(base, i);
      type_t ft = tree_type(f);

      vlog_node_t fd = vlog_new(V_VAR_DECL);
      vlog_set_ident(fd, tree_ident(f));
      vlog_set_flags(fd, VLOG_F_VHDL);
      vlog_set_loc(fd, loc);

      vlog_node_t ftype, bounds = NULL;
      if (type_is_record(ft))
         ftype = elab_vhdl_record_decl(loc, ft);
      else if (type_is_array(ft) && type_is_record(type_elem_recur(ft))) {
         vlog_node_t dim;
         if (!elab_vhdl_array_dim(loc, tree_ident(f), ft, &dim))
            return NULL;

         vlog_add_range(fd, dim);
         ftype = elab_vhdl_record_decl(loc, type_elem(ft));
      }
      else if (type_is_array(ft) && !type_const_bounds(ft)) {
         error_at(loc, "sorry, element %pI of VHDL record type %pI has "
                  "bounds which are not known during elaboration", tree_ident(f),
                  type_ident(base));
         return NULL;
      }
      else {
         // Elements which cannot be named still take up space in the record
         ftype = elab_vhdl_data_type(loc, tree_ident(f), ft, &bounds, true);
         if (ftype == NULL) {
            ftype = vlog_new(V_DATA_TYPE);
            vlog_set_subkind(ftype, DT_LOGIC);
            vlog_set_loc(ftype, loc);
         }
      }

      if (ftype == NULL)
         return NULL;

      vlog_set_type(fd, ftype);
      if (bounds != NULL)
         vlog_set_value(fd, bounds);

      vlog_add_decl(s, fd);
   }

   return s;
}

static vlog_node_t elab_vhdl_path_step(vlog_node_t src, ident_t id,
                                       vlog_node_t decl, vlog_node_t prev)
{
   vlog_node_t step = vlog_new(V_MOD_REF);
   vlog_set_ident(step, id);
   vlog_set_ref(step, decl);
   vlog_set_loc(step, vlog_loc(src));
   if (prev != NULL)
      vlog_set_value(step, prev);

   if (vlog_kind(src) == V_MOD_REF) {
      const int nparams = vlog_params(src);
      for (int i = 0; i < nparams; i++)
         vlog_add_param(step, vlog_param(src, i));
   }

   return step;
}

static bool elab_hier_ref_vhdl_path(vlog_node_t v, tree_t obj,
                                    vlog_node_t *steps, int nsteps)
{
   // The first step is the VHDL signal and the others select an element
   // of it or an element of an array of records

   const loc_t *loc = vlog_loc(v);
   type_t type = tree_type(obj);

   vlog_node_t root = vlog_new(V_VAR_DECL);
   vlog_set_ident(root, tree_ident(obj));
   vlog_set_flags(root, VLOG_F_VHDL);
   vlog_set_loc(root, loc);

   type_t rec_type = type;
   if (type_is_array(type)) {
      vlog_node_t dim;
      if (!elab_vhdl_array_dim(loc, tree_ident(obj), type, &dim))
         return false;

      vlog_add_range(root, dim);
      rec_type = type_elem(type);
   }

   vlog_node_t s = elab_vhdl_record_decl(loc, rec_type);
   if (s == NULL)
      return false;

   vlog_set_type(root, s);

   vlog_node_t path = elab_vhdl_path_step(steps[0], tree_ident(obj), root, NULL);
   if (vlog_params(path) != vlog_ranges(root)) {
      error_at(vlog_loc(steps[0]), "VHDL signal %pQ %s", tree_ident(obj),
               vlog_ranges(root) > 0 ? "is an array of records and must be "
               "indexed" : "is not an array and cannot be indexed");
      return false;
   }

   vlog_node_t fd = root;
   for (int i = 1; i < nsteps; i++) {
      vlog_node_t src = steps[i];
      ident_t id = vlog_ident(src);

      if (vlog_kind(vlog_type(fd)) != V_STRUCT_DECL) {
         error_at(vlog_loc(src), "%pQ is not a record element", id);
         return false;
      }

      vlog_node_t st = vlog_type(fd);
      type_t base = type_base_recur(rec_type);
      const int nfields = vlog_decls(st);

      fd = NULL;
      for (int j = 0; j < nfields; j++) {
         vlog_node_t f = vlog_decl(st, j);
         if (ident_casecmp(vlog_ident(f), id)) {
            fd = f;
            rec_type = tree_type(type_field(base, j));
            break;
         }
      }

      if (fd == NULL) {
         error_at(vlog_loc(src), "VHDL record type %pI has no element named "
                  "%pQ", type_ident(base), id);
         return false;
      }

      path = elab_vhdl_path_step(src, vlog_ident(fd), fd, path);

      if (vlog_params(path) != vlog_ranges(fd)) {
         error_at(vlog_loc(src), "element %pQ of VHDL record %s", id,
                  vlog_ranges(fd) > 0 ? "is an array of records and must be "
                  "indexed" : "is not an array and cannot be indexed");
         return false;
      }

      if (type_is_array(rec_type) && vlog_ranges(fd) > 0)
         rec_type = type_elem(rec_type);
   }

   if (vlog_kind(vlog_type(fd)) == V_STRUCT_DECL) {
      error_at(loc, "sorry, a hierarchical reference to a whole VHDL record "
               "signal %pQ is not supported", vlog_ident(path));
      return false;
   }

   vlog_node_t bounds;
   vlog_node_t dt = elab_vhdl_data_type(loc, vlog_ident(fd), rec_type, &bounds,
                                        false);
   if (dt == NULL)
      return false;

   vlog_node_t d = vlog_new(V_VAR_DECL);
   vlog_set_ident(d, vlog_ident(fd));
   vlog_set_type(d, dt);
   vlog_set_flags(d, VLOG_F_VHDL | VLOG_F_VHDL_PATH);
   vlog_set_ref(d, root);
   vlog_set_value(d, path);
   vlog_set_loc(d, loc);

   vlog_set_ident(v, tree_ident(obj));
   vlog_set_ref(v, d);
   return true;
}

static vlog_node_t elab_hier_ref_inst_array(tree_t b, ident_t id)
{
   if (tree_decls(b) == 0)
      return NULL;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return NULL;

   vlog_node_t body = tree_vlog(tree_ref(h));
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) == V_INST_LIST) {
         const int ninst = vlog_stmts(s);
         for (int j = 0; j < ninst; j++) {
            vlog_node_t inst = vlog_stmt(s, j);
            if (vlog_kind(inst) == V_MOD_INST && vlog_has_ident(inst)
                && vlog_ident(inst) == id && vlog_ranges(inst) > 0)
               return inst;
         }
      }
      else if (vlog_kind(s) == V_MOD_INST && vlog_has_ident(s)
               && vlog_ident(s) == id && vlog_ranges(s) > 0)
         return s;
   }

   return NULL;
}

static vlog_node_t elab_hier_ref_modport(tree_t b, ident_t id)
{
   if (tree_decls(b) == 0)
      return NULL;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return NULL;

   vlog_node_t body = tree_vlog(tree_ref(h));
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      if (vlog_kind(d) == V_MODPORT && vlog_ident(d) == id)
         return d;
   }

   return NULL;
}

static vlog_node_t elab_hier_ref_generic(tree_t b, ident_t id, const loc_t *loc)
{
   // The value of an integer generic of a VHDL instance

   if (tree_kind(b) != T_BLOCK)
      return NULL;

   const int ngenerics = tree_generics(b);
   for (int i = 0; i < ngenerics; i++) {
      tree_t g = tree_generic(b, i);
      int64_t value;
      if (tree_class(g) == C_CONSTANT && ident_casecmp(tree_ident(g), id)
          && type_is_integer(tree_type(g))
          && folded_int(tree_value(tree_genmap(b, i)), &value)) {
         vlog_node_t n = vlog_new(V_NUMBER);
         vlog_set_number(n, number_from_int(value));
         vlog_set_loc(n, loc);
         return n;
      }
   }

   return NULL;
}

static vlog_node_t elab_shared_body(tree_t b)
{
   // The body of a generate block shared by the iterations of a loop

   if (tree_kind(b) != T_BLOCK || tree_decls(b) == 0 || tree_genmaps(b) == 0)
      return NULL;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return NULL;

   vlog_node_t body = tree_vlog(tree_ref(h));
   if (vlog_kind(body) != V_INST_BODY)
      return NULL;

   if ((vlog_flags(body) & VLOG_F_GEN_SHARED) && tree_genmaps(b) == 1)
      return body;
   if ((vlog_flags(body) & VLOG_F_PARAM_SHARED) && (tree_genmaps(b) & 1) == 0)
      return body;

   return NULL;
}

typedef struct {
   hash_t *values;    // Genvar of a shared body to its value
   hash_t *depends;   // Local parameter to whether it uses one of those
   hash_t *done;      // Local parameter to its value with them substituted
} elab_gen_subst_t;

typedef struct {
   elab_gen_subst_t *gs;
   bool              found;
} elab_gen_depends_t;

static bool elab_gen_lp_depends(elab_gen_subst_t *gs, vlog_node_t lp);

static void elab_gen_depends_cb(vlog_node_t v, void *arg)
{
   elab_gen_depends_t *gd = arg;

   if (vlog_kind(v) != V_REF || !vlog_has_ref(v))
      return;

   vlog_node_t d = vlog_ref(v);
   if (hash_get(gd->gs->values, d) != NULL)
      gd->found = true;
   else if (vlog_kind(d) == V_LOCALPARAM && elab_gen_lp_depends(gd->gs, d))
      gd->found = true;
}

static bool elab_gen_lp_depends(elab_gen_subst_t *gs, vlog_node_t lp)
{
   // True if the value of a local parameter uses the genvar of a loop
   // being substituted, directly or through another local parameter

   void *memo = hash_get(gs->depends, lp);
   if (memo != NULL)
      return memo == (void *)1;
   else if (!vlog_has_value(lp))
      return false;

   hash_put(gs->depends, lp, (void *)2);

   elab_gen_depends_t gd = { .gs = gs };
   vlog_visit(vlog_value(lp), elab_gen_depends_cb, &gd);

   hash_put(gs->depends, lp, gd.found ? (void *)1 : (void *)2);
   return gd.found;
}

static bool elab_gen_has_subst(elab_gen_subst_t *gs, vlog_node_t v)
{
   elab_gen_depends_t gd = { .gs = gs };
   vlog_visit(v, elab_gen_depends_cb, &gd);
   return gd.found;
}

static vlog_node_t elab_gen_subst_value(vlog_node_t v, elab_gen_subst_t *gs)
{
   // Rebuild expression v with the genvars replaced by their values, or
   // return NULL if it uses them in an expression which is not supported

   if (!elab_gen_has_subst(gs, v))
      return v;

   vlog_node_t new = NULL;
   switch (vlog_kind(v)) {
   case V_REF:
      {
         vlog_node_t d = vlog_ref(v);
         if ((new = hash_get(gs->values, d)) != NULL)
            return new;
         else if ((new = hash_get(gs->done, d)) != NULL)
            return new;

         new = elab_gen_subst_value(vlog_value(d), gs);
         if (new != NULL)
            hash_put(gs->done, d, new);
         return new;
      }
   case V_BINARY:
      {
         vlog_node_t left = elab_gen_subst_value(vlog_left(v), gs);
         vlog_node_t right = elab_gen_subst_value(vlog_right(v), gs);
         if (left == NULL || right == NULL)
            return NULL;

         new = vlog_new(V_BINARY);
         vlog_set_subkind(new, vlog_subkind(v));
         vlog_set_left(new, left);
         vlog_set_right(new, right);
      }
      break;
   case V_UNARY:
      {
         vlog_node_t value = elab_gen_subst_value(vlog_value(v), gs);
         if (value == NULL)
            return NULL;

         new = vlog_new(V_UNARY);
         vlog_set_subkind(new, vlog_subkind(v));
         vlog_set_value(new, value);
      }
      break;
   case V_COND_EXPR:
      {
         vlog_node_t value = elab_gen_subst_value(vlog_value(v), gs);
         vlog_node_t left = elab_gen_subst_value(vlog_left(v), gs);
         vlog_node_t right = elab_gen_subst_value(vlog_right(v), gs);
         if (value == NULL || left == NULL || right == NULL)
            return NULL;

         new = vlog_new(V_COND_EXPR);
         vlog_set_value(new, value);
         vlog_set_left(new, left);
         vlog_set_right(new, right);
      }
      break;
   default:
      return NULL;
   }

   vlog_set_loc(new, vlog_loc(v));
   return new;
}

static vlog_node_t elab_gen_param_value(tree_t b, vlog_node_t d,
                                        hash_t *parents)
{
   // The value of a parameter of an iteration of a loop whose body is
   // shared may depend on the genvar of this or an enclosing loop and
   // these are substituted by their values for the iteration

   elab_gen_subst_t gs = {};

   for (tree_t it = b; it != NULL; it = hash_get(parents, it)) {
      vlog_node_t body = elab_shared_body(it);
      if (body == NULL)
         continue;

      if (gs.values == NULL) {
         gs.values = hash_new(4);
         gs.depends = hash_new(16);
         gs.done = hash_new(16);
      }

      const int ndecls = vlog_decls(body);
      if (vlog_flags(body) & VLOG_F_GEN_SHARED) {
         vlog_node_t gv = vlog_decl(body, ndecls - 1);
         assert(vlog_kind(gv) == V_GENVAR_DECL);

         vlog_node_t num = vlog_new(V_NUMBER);
         vlog_set_loc(num, vlog_loc(gv));
         vlog_set_number(num, number_from_int(
                            tree_ival(tree_value(tree_genmap(it, 0)))));
         hash_put(gs.values, gv, num);
      }
      else if (vlog_flags(body) & VLOG_F_PARAM_SHARED) {
         int gp = 0;
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t p = vlog_decl(body, i);
            if (vlog_kind(p) != V_LOCALPARAM
                || !(vlog_flags(p) & VLOG_F_RUNTIME_PARAM))
               continue;
            assert(gp + 1 < tree_genmaps(it));
            jit_scalar_t a = { .integer = tree_ival(tree_value(tree_genmap(it, gp))) };
            jit_scalar_t b = { .integer = tree_ival(tree_value(tree_genmap(it, gp + 1))) };
            gp += 2;

            vlog_node_t num = vlog_new(V_NUMBER);
            vlog_set_loc(num, vlog_loc(p));
            vlog_set_number(num, number_from_jit(vlog_width(p),
                                                 vlog_is_signed(p), a, b));
            hash_put(gs.values, p, num);
         }
      }
   }

   if (gs.values == NULL)
      return vlog_value(d);

   vlog_node_t result;
   if (vlog_kind(d) == V_GENVAR_DECL
       || (vlog_kind(d) == V_LOCALPARAM
           && (vlog_flags(d) & VLOG_F_RUNTIME_PARAM)))
      result = hash_get(gs.values, d);
   else if ((result = elab_gen_subst_value(vlog_value(d), &gs)) == NULL) {
      error_at(vlog_loc(d), "sorry, the value of this parameter of a "
               "generate block shared by the iterations of a loop cannot "
               "be found from outside the block");
      result = vlog_value(d);
   }

   hash_free(gs.values);
   hash_free(gs.depends);
   hash_free(gs.done);
   return result;
}

static vlog_node_t elab_hier_ref_param(tree_t b, ident_t id, hash_t *parents,
                                       vlog_node_t *decl_out)
{
   // The value of a parameter is known for each instance

   if (decl_out != NULL)
      *decl_out = NULL;

   if (tree_decls(b) == 0)
      return NULL;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return NULL;

   vlog_node_t body = tree_vlog(tree_ref(h));
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      const vlog_kind_t kind = vlog_kind(d);
      if ((kind == V_PARAM_DECL || kind == V_LOCALPARAM)
          && vlog_ident(d) == id
          && (vlog_has_value(d)
              || (kind == V_LOCALPARAM
                  && (vlog_flags(d) & VLOG_F_RUNTIME_PARAM)
                  && elab_shared_body(b) == body))) {
         if (decl_out != NULL)
            *decl_out = d;
         return elab_gen_param_value(b, d, parents);
      }
      else if (kind == V_GENVAR_DECL && vlog_ident(d) == id
               && i == ndecls - 1 && elab_shared_body(b) == body)
         return elab_gen_param_value(b, d, parents);   // Genvar of the block
   }

   return NULL;
}

static vlog_node_t elab_hier_ref_enum(tree_t b, ident_t id)
{
   // An enumeration literal declared in the module of an instance (23.6)

   if (tree_decls(b) == 0)
      return NULL;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return NULL;

   vlog_node_t body = tree_vlog(tree_ref(h));
   const int ndecls = vlog_decls(body);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(body, i);
      switch (vlog_kind(d)) {
      case V_TYPE_DECL:
      case V_VAR_DECL:
      case V_NET_DECL:
         break;
      default:
         continue;
      }

      vlog_node_t t = vlog_has_type(d) ? vlog_get_type(d) : NULL;
      if (t == NULL || vlog_kind(t) != V_ENUM_DECL)
         continue;

      const int nnames = vlog_decls(t);
      for (int j = 0; j < nnames; j++) {
         vlog_node_t en = vlog_decl(t, j);
         if (vlog_kind(en) == V_ENUM_NAME && vlog_ident(en) == id)
            return en;
      }
   }

   return NULL;
}

static const loc_t *elab_tree_protect_loc(tree_t t)
{
   if (t == NULL)
      return NULL;
   if (tree_kind(t) == T_VERILOG) {
      const loc_t *vl = vlog_unit_protect_loc(tree_vlog(t));
      if (vl != NULL)
         return vl;
   }
   const loc_t *loc = tree_loc(t);
   if (loc_is_protected(loc))
      return loc;
   switch (tree_kind(t)) {
   case T_ARCH:
   case T_ENTITY:
   case T_PACKAGE:
   case T_PACK_BODY:
      {
         if (tree_kind(t) == T_ENTITY || tree_kind(t) == T_PACKAGE) {
            const int ng = tree_generics(t);
            for (int i = 0; i < ng; i++) {
               loc = tree_loc(tree_generic(t, i));
               if (loc_is_protected(loc))
                  return loc;
            }
         }
         if (tree_kind(t) == T_ENTITY) {
            const int np = tree_ports(t);
            for (int i = 0; i < np; i++) {
               loc = tree_loc(tree_port(t, i));
               if (loc_is_protected(loc))
                  return loc;
            }
         }
         const int nd = tree_decls(t);
         for (int i = 0; i < nd; i++) {
            loc = elab_tree_protect_loc(tree_decl(t, i));
            if (loc != NULL)
               return loc;
         }
         if (tree_kind(t) == T_ARCH) {
            const int ns = tree_stmts(t);
            for (int i = 0; i < ns; i++) {
               tree_t s = tree_stmt(t, i);
               if (tree_kind(s) == T_BLOCK)
                  continue;
               loc = tree_loc(s);
               if (loc_is_protected(loc))
                  return loc;
            }
         }
      }
      break;
   default:
      break;
   }
   return NULL;
}

static const loc_t *elab_block_self_protect_loc(tree_t it)
{
   const loc_t *loc = elab_tree_protect_loc(it);
   if (loc != NULL)
      return loc;
   if (tree_kind(it) != T_BLOCK)
      return NULL;
   const int ng = tree_generics(it);
   for (int i = 0; i < ng; i++) {
      loc = tree_loc(tree_generic(it, i));
      if (loc_is_protected(loc))
         return loc;
   }
   const int np = tree_ports(it);
   for (int i = 0; i < np; i++) {
      loc = tree_loc(tree_port(it, i));
      if (loc_is_protected(loc))
         return loc;
   }
   if (tree_decls(it) > 0) {
      tree_t d0 = tree_decl(it, 0);
      if (tree_kind(d0) == T_HIER && tree_has_ref(d0)) {
         loc = elab_tree_protect_loc(tree_ref(d0));
         if (loc != NULL)
            return loc;
      }
      const int ndecls = tree_decls(it);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(it, i);
         if (tree_kind(d) == T_VERILOG || tree_kind(d) == T_SIGNAL_DECL
             || tree_kind(d) == T_VAR_DECL || tree_kind(d) == T_CONST_DECL) {
            loc = elab_tree_protect_loc(d);
            if (loc != NULL)
               return loc;
         }
      }
   }
   const int ns = tree_stmts(it);
   for (int i = 0; i < ns; i++) {
      tree_t s = tree_stmt(it, i);
      if (tree_kind(s) == T_BLOCK)
         continue;
      loc = tree_loc(s);
      if (loc_is_protected(loc))
         return loc;
   }
   return NULL;
}

static const loc_t *elab_block_protect_loc(tree_t b, hash_t *parents)
{
   for (tree_t it = b; it != NULL;
        it = parents != NULL ? hash_get(parents, it) : NULL) {
      const loc_t *loc = elab_block_self_protect_loc(it);
      if (loc != NULL) {
         if (it == b)
            return loc;
         const protect_rights_t *r = protect_get_rights(loc_rights_id(loc));
         if (!(r->flags & PROT_R_CHILD_VISIBLE))
            return loc;
         return NULL;
      }
   }
   return NULL;
}

static bool elab_is_from_bind(vlog_node_t v)
{
   return v != NULL && vlog_kind(v) == V_HIER_REF
      && (vlog_flags(v) & VLOG_F_FROM_BIND);
}

static const loc_t *elab_caller_protect_loc(vlog_node_t v, tree_t caller)
{
   if (elab_is_from_bind(v)) {
      const loc_t *vl = vlog_loc(v);
      return loc_is_protected(vl) ? vl : NULL;
   }
   return elab_block_protect_loc(caller, NULL);
}

static bool elab_crosses_into_protected(vlog_node_t v, tree_t caller,
                                        tree_t target, hash_t *parents,
                                        const loc_t **tloc_out)
{
   const loc_t *tloc = elab_block_protect_loc(target, parents);
   if (tloc == NULL)
      return false;
   const loc_t *cloc = elab_caller_protect_loc(v, caller);
   if (cloc != NULL && cloc->file_ref == tloc->file_ref)
      return false;
   if (tloc_out != NULL)
      *tloc_out = tloc;
   return true;
}

static bool elab_block_is_port(tree_t b, ident_t id)
{
   if (b == NULL || id == NULL || tree_kind(b) != T_BLOCK)
      return false;
   if (vlog_hier_vhdl_port(b, id) != NULL)
      return true;
   const int nports = tree_ports(b);
   for (int i = 0; i < nports; i++) {
      if (ident_casecmp(tree_ident(tree_port(b, i)), id))
         return true;
   }
   if (tree_decls(b) > 0) {
      tree_t h = tree_decl(b, 0);
      if (tree_kind(h) == T_HIER && tree_has_ref(h)
          && tree_kind(tree_ref(h)) == T_VERILOG) {
         vlog_node_t body = tree_vlog(tree_ref(h));
         if (vlog_kind(body) == V_INST_BODY || vlog_kind(body) == V_MODULE) {
            const int vp = vlog_ports(body);
            for (int i = 0; i < vp; i++) {
               vlog_node_t p = vlog_port(body, i);
               if (vlog_has_ident(p) && vlog_ident(p) == id)
                  return true;
            }
            const int vd = vlog_decls(body);
            for (int i = 0; i < vd; i++) {
               vlog_node_t d = vlog_decl(body, i);
               if (vlog_kind(d) == V_PORT_DECL && vlog_ident(d) == id)
                  return true;
            }
         }
      }
   }
   return false;
}

static tree_t elab_walk_protected_blocker(vlog_node_t v, tree_t caller,
                                          tree_t target, hash_t *parents)
{
   if (target == NULL || parents == NULL)
      return NULL;
   const bool from_bind = elab_is_from_bind(v);
   const loc_t *cloc = elab_caller_protect_loc(v, caller);
   for (tree_t it = hash_get(parents, target); it != NULL;
        it = hash_get(parents, it)) {
      if (!from_bind && it == caller)
         break;
      const loc_t *tloc = elab_block_self_protect_loc(it);
      if (tloc != NULL) {
         if (cloc != NULL && cloc->file_ref == tloc->file_ref)
            break;
         const protect_rights_t *r = protect_get_rights(loc_rights_id(tloc));
         if (!(r->flags & PROT_R_CHILD_VISIBLE))
            return it;
      }
      if (from_bind && it == caller)
         break;
   }
   return NULL;
}

static bool elab_check_walk_protected(vlog_node_t v, tree_t caller,
                                      tree_t target, hash_t *parents)
{
   tree_t blocker = elab_walk_protected_blocker(v, caller, target, parents);
   if (blocker != NULL) {
      error_at(vlog_loc(v), "cannot descend into protected scope %pI",
               tree_ident(blocker));
      return false;
   }
   return true;
}

static bool elab_check_hier_member_access(vlog_node_t v, tree_t caller,
                                          tree_t target, ident_t id,
                                          hash_t *parents)
{
   if (elab_walk_protected_blocker(v, caller, target, parents) != NULL) {
      error_at(vlog_loc(v), "cannot access protected object %pQ", id);
      return false;
   }
   const loc_t *tloc = NULL;
   if (!elab_crosses_into_protected(v, caller, target, parents, &tloc))
      return true;
   if (elab_block_is_port(target, id))
      return true;
   const protect_rights_t *r = protect_get_rights(loc_rights_id(tloc));
   if (protect_rights_allows(r, PROT_VIS_VPI, istr(id)))
      return true;
   error_at(vlog_loc(v), "cannot access protected object %pQ", id);
   return false;
}

static tree_t elab_walk_mod_refs(vlog_node_t v, vlog_node_t href,
                                 tree_t where, hash_t *parents)
{
   // A name declared in an enclosing scope of a generate block

   vlog_node_t root = v;
   while (vlog_has_value(root))
      root = vlog_value(root);

   tree_t res = NULL;
   bool done = false;

   if (vlog_has_ref(root)) {
      const bool is_port = vlog_kind(vlog_ref(root)) == V_IFACE_PORT;
      for (tree_t it = where; it != NULL; it = hash_get(parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         else if (is_port
                  ? vlog_iface_port_target(
                     it, vlog_ref(root), vlog_ranges(vlog_ref(root)) > 0
                     ? vlog_mod_ref_name(root) : NULL) != NULL
                  : elab_has_child_block(it, vlog_mod_ref_name(root))) {
            res = vlog_walk_mod_refs(v, it);
            done = true;
            break;
         }
      }
   }
   else if (vlog_kind(root) == V_MOD_REF) {
      // The name of a generate block in this scope or one which encloses it
      ident_t name = vlog_mod_ref_name(root);
      for (tree_t it = where; it != NULL; it = hash_get(parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         else if (elab_has_child_block(it, name)) {
            res = vlog_walk_mod_refs(v, it);
            done = true;
            break;
         }
      }

      // An upwards name can also be that of an enclosing instance or of
      // its module
      for (tree_t it = where; !done && it != NULL; it = hash_get(parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         else if (vlog_block_is_named(it, name)) {
            vlog_set_mod_ref_alias(name, it);
            res = vlog_walk_mod_refs(v, where);
            vlog_set_mod_ref_alias(NULL, NULL);
            done = true;
            break;
         }
      }
   }

   if (!done)
      res = vlog_walk_mod_refs(v, where);

   if (res != NULL
       && !elab_check_walk_protected(href ?: v, where, res, parents))
      return NULL;

   return res;
}

static void elab_check_net_assign(vlog_node_t v)
{
   // A net cannot be the target of a procedural assignment

   vlog_node_t target = vlog_target(v);
   while (vlog_kind(target) == V_BIT_SELECT || vlog_kind(target) == V_PART_SELECT)
      target = vlog_value(target);

   if (vlog_kind(target) == V_HIER_REF && vlog_has_ref(target)
       && vlog_is_net(target))
      error_at(vlog_loc(target), "illegal reference to net %pQ in a "
               "procedural assignment", vlog_ident(target));
}

static void elab_check_handle_value(vlog_node_t value, vlog_node_t type,
                                    const elab_href_ctx_t *hctx)
{
   // A virtual interface variable can only refer to an instance of the
   // interface with the same parameters as its type

   if (vlog_kind(value) == V_COND_EXPR) {
      elab_check_handle_value(vlog_left(value), type, hctx);
      elab_check_handle_value(vlog_right(value), type, hctx);
      return;
   }

   if (type == NULL || vlog_kind(type) != V_DATA_TYPE
       || vlog_subkind(type) != DT_VIRTUAL)
      return;

   if (vlog_kind(value) != V_HIER_REF
       || vlog_ident(value) != ident_new("$self")) {
      vlog_node_t vtype = vlog_get_type(value);
      if (vtype != NULL && vlog_kind(vtype) == V_DATA_TYPE
          && vlog_subkind(vtype) == DT_VIRTUAL) {
         vlog_node_t lspec = vlog_virtual_spec(type);
         vlog_node_t rspec = vlog_virtual_spec(vtype);
         if (lspec != NULL && rspec != NULL
             && vlog_ident(lspec) != vlog_ident(rspec))
            error_at(vlog_loc(value), "cannot assign virtual interface of "
                     "type %pQ with different parameter values",
                     vlog_ident2(rspec));
      }
      return;
   }

   vlog_node_t mr = vlog_value(value);
   if (mr != NULL && vlog_kind(mr) == V_MOD_REF && vlog_has_ref(mr)) {
      vlog_node_t mdecl = vlog_ref(mr);
      if ((vlog_kind(mdecl) == V_IFACE_PORT || vlog_kind(mdecl) == V_MOD_INST)
          && vlog_ranges(mdecl) > vlog_params(mr)) {
         error_at(vlog_loc(value), "cannot assign interface array %pQ to a "
                  "scalar virtual interface", vlog_ident(mdecl));
         return;
      }
   }

   vlog_node_t spec = vlog_virtual_spec(type);
   const bool unresolved = spec == NULL && vlog_virtual_unresolved(type);

   tree_t b = elab_walk_mod_refs(vlog_value(value), value, hctx->where,
                                 hctx->parents);
   if (b == NULL || tree_decls(b) == 0)
      return;

   tree_t h = tree_decl(b, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return;

   vlog_node_t body = tree_vlog(tree_ref(h));
   if (!(vlog_flags(body) & VLOG_F_INTERFACE))
      return;

   if (vlog_has_ident(type)) {
      ident_t bname = ident_rfrom(vlog_ident2(body), '.');
      ident_t tname = ident_rfrom(vlog_ident(type), '.');
      if (bname != tname) {
         error_at(vlog_loc(value), "cannot assign an instance of interface %pQ "
                  "to virtual interface %pQ", bname, tname);
         return;
      }
   }

   if (spec == NULL && !unresolved)
      return;
   else if (unresolved)
      warn_at(vlog_loc(value), "the parameters of the virtual interface type "
              "are not known so cannot check that instance of %pQ has the "
              "same layout", vlog_ident2(body));
   else if (vlog_ident(body) != vlog_ident(spec)
            && vlog_ident2(body) == vlog_ident2(spec))
      error_at(vlog_loc(value), "cannot assign an instance of interface %pQ "
               "to a virtual interface with different parameter values",
               vlog_ident2(body));
}

static vlog_node_t elab_virtual_element(vlog_node_t type)
{
   // A virtual interface type or the element type of an array of them

   if (type == NULL || vlog_kind(type) != V_DATA_TYPE)
      return NULL;
   else if (vlog_subkind(type) == DT_VIRTUAL)
      return type;
   else if ((vlog_subkind(type) == DT_QUEUE || vlog_subkind(type) == DT_DYNARRAY)
            && vlog_has_type(type))
      return elab_virtual_element(vlog_get_type(vlog_type(type)));

   return NULL;
}

static void elab_check_handle_pattern(vlog_node_t pattern, vlog_node_t type,
                                      const elab_href_ctx_t *hctx)
{
   const int nparams = vlog_params(pattern);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t item = vlog_param(pattern, i);
      if (vlog_kind(item) != V_PATTERN_ITEM)
         continue;

      vlog_node_t expr = vlog_right(item);
      if (vlog_kind(expr) == V_PATTERN_EXPR)
         elab_check_handle_pattern(expr, type, hctx);
      else
         elab_check_handle_value(expr, type, hctx);
   }
}

static vlog_node_t elab_expand_instance_array_expr(vlog_node_t value,
                                                   vlog_node_t ttype,
                                                   const elab_href_ctx_t *hctx);

static void elab_check_array_copy(vlog_node_t value, vlog_node_t target_type,
                                  const elab_href_ctx_t *hctx)
{
   // Handles in an assignment pattern or concatenation for an array of
   // virtual interfaces

   vlog_node_t ttype = elab_virtual_element(target_type);
   if (ttype == NULL)
      return;

   if (vlog_kind(value) == V_PATTERN_EXPR)
      elab_check_handle_pattern(value, ttype, hctx);
   else if (vlog_kind(value) == V_CONCAT) {
      const int nparams = vlog_params(value);
      for (int i = 0; i < nparams; i++) {
         vlog_node_t p = vlog_param(value, i);
         vlog_node_t expanded = elab_expand_instance_array_expr(
            p, target_type, hctx);
         if (expanded != p && vlog_kind(expanded) == V_PATTERN_EXPR)
            elab_check_handle_pattern(expanded, ttype, hctx);
         else
            elab_check_handle_value(p, ttype, hctx);
      }
   }
}

static vlog_node_t elab_rewrite_hier_ref_cb(vlog_node_t v, void *arg);

static vlog_node_t elab_expand_inst_array_dim(vlog_node_t mr, vlog_node_t decl,
                                              vlog_node_t ttype,
                                              vlog_node_t *indices,
                                              int dim, int ndims,
                                              const loc_t *loc,
                                              const elab_href_ctx_t *hctx)
{
   if (dim == ndims) {
      vlog_node_t emr = vlog_new(V_MOD_REF);
      vlog_set_ident(emr, vlog_ident(mr));
      vlog_set_ref(emr, decl);
      vlog_set_loc(emr, vlog_loc(mr));
      if (vlog_has_value(mr))
         vlog_set_value(emr, vlog_value(mr));
      for (int k = 0; k < ndims; k++)
         vlog_add_param(emr, indices[k]);

      vlog_node_t elem = vlog_new(V_HIER_REF);
      vlog_set_value(elem, emr);
      vlog_set_ident(elem, ident_new("$self"));
      vlog_set_loc(elem, loc);
      vlog_set_global_flags(elem, VLOG_GF_HIER_REF);
      return elab_rewrite_hier_ref_cb(elem, (void *)hctx);
   }

   int64_t left, right;
   vlog_node_t range = (dim == 0 && vlog_params(mr) == 1
                        && vlog_kind(vlog_param(mr, 0)) == V_DIMENSION)
      ? vlog_param(mr, 0) : vlog_range(decl, dim);
   if (!vlog_bounds(range, &left, &right))
      return NULL;

   const int step = left <= right ? 1 : -1;

   vlog_node_t pattern = vlog_new(V_PATTERN_EXPR);
   vlog_set_type(pattern, ttype);
   vlog_set_loc(pattern, loc);

   vlog_node_t elem_type = (vlog_kind(ttype) == V_DATA_TYPE
                            && vlog_has_type(ttype))
      ? vlog_get_type(vlog_type(ttype)) : ttype;

   for (int64_t i = left; step > 0 ? i <= right : i >= right; i += step) {
      vlog_node_t index = vlog_new(V_NUMBER);
      vlog_set_number(index, number_from_int(i));
      vlog_set_loc(index, loc);
      indices[dim] = index;

      vlog_node_t elem = elab_expand_inst_array_dim(
         mr, decl, elem_type, indices, dim + 1, ndims, loc, hctx);
      if (elem == NULL)
         return NULL;

      vlog_node_t item = vlog_new(V_PATTERN_ITEM);
      vlog_set_right(item, elem);
      vlog_add_param(pattern, item);
   }

   return pattern;
}

static vlog_node_t elab_expand_instance_array_expr(vlog_node_t value,
                                                   vlog_node_t ttype,
                                                   const elab_href_ctx_t *hctx)
{
   // An array of virtual interfaces takes the elements of an array of
   // instances or interface ports

   if (vlog_kind(value) != V_HIER_REF || vlog_ident(value) != ident_new("$self"))
      return value;
   else if (elab_virtual_element(ttype) == NULL
            || elab_virtual_element(ttype) == ttype)
      return value;

   vlog_node_t mr = vlog_value(value);
   if (vlog_kind(mr) != V_MOD_REF || !vlog_has_ref(mr))
      return value;

   const bool is_slice = vlog_params(mr) == 1
      && vlog_kind(vlog_param(mr, 0)) == V_DIMENSION;
   if (vlog_params(mr) != 0 && !is_slice)
      return value;

   vlog_node_t decl = vlog_ref(mr);
   const int ndims = vlog_ranges(decl);
   if ((vlog_kind(decl) != V_MOD_INST && vlog_kind(decl) != V_IFACE_PORT)
       || ndims < 1 || ndims > 16 || (is_slice && ndims != 1))
      return value;

   vlog_node_t indices[16];
   vlog_node_t pattern = elab_expand_inst_array_dim(
      mr, decl, ttype, indices, 0, ndims, vlog_loc(value), hctx);
   return pattern != NULL ? pattern : value;
}

static void elab_expand_instance_array(vlog_node_t v,
                                       const elab_href_ctx_t *hctx)
{
   vlog_node_t value = vlog_value(v), ttype = vlog_get_type(vlog_target(v));
   vlog_node_t expanded = elab_expand_instance_array_expr(value, ttype, hctx);
   if (expanded != value)
      vlog_set_value(v, expanded);
}

static bool elab_structs_compatible(vlog_node_t a, vlog_node_t b, int depth)
{
   if (a == b || depth > 8)
      return true;
   if (vlog_decls(a) != vlog_decls(b))
      return false;

   const int ndecls = vlog_decls(a);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t fa = vlog_decl(a, i), fb = vlog_decl(b, i);
      if (vlog_ident(fa) != vlog_ident(fb))
         return false;
      vlog_node_t ta = vlog_has_type(fa) ? vlog_get_type(vlog_type(fa)) : NULL;
      vlog_node_t tb = vlog_has_type(fb) ? vlog_get_type(vlog_type(fb)) : NULL;
      if (ta == NULL || tb == NULL)
         continue;
      if (vlog_kind(ta) != vlog_kind(tb))
         return false;
      if (vlog_kind(ta) == V_DATA_TYPE && vlog_subkind(ta) != vlog_subkind(tb))
         return false;
      if (vlog_kind(ta) == V_STRUCT_DECL
          && !elab_structs_compatible(ta, tb, depth + 1))
         return false;
   }
   return true;
}

static void elab_check_handle_assign(vlog_node_t v,
                                     const elab_href_ctx_t *hctx)
{
   elab_check_net_assign(v);
   elab_expand_instance_array(v, hctx);
   vlog_node_t ltype = vlog_get_type(vlog_target(v));
   vlog_node_t rtype = vlog_get_type(vlog_value(v));
   if (ltype != NULL && rtype != NULL && ltype != rtype
       && vlog_kind(ltype) == V_STRUCT_DECL
       && vlog_kind(rtype) == V_STRUCT_DECL
       && !(vlog_flags(ltype) & VLOG_F_PACKED)
       && !(vlog_flags(rtype) & VLOG_F_PACKED)
       && !elab_structs_compatible(ltype, rtype, 0))
      error_at(vlog_loc(vlog_value(v)), "incompatible unpacked struct types "
               "in assignment");
   elab_check_handle_value(vlog_value(v), ltype, hctx);
   elab_check_array_copy(vlog_value(v), ltype, hctx);
}

static vlog_node_t elab_find_ctor(vlog_node_t class)
{
   for (vlog_node_t c = class;; c = vlog_ref(c)) {
      const int ndecls = vlog_decls(c);
      for (int i = 0; i < ndecls; i++) {
         if (vlog_kind(vlog_decl(c, i)) == V_CONSTRUCTOR)
            return vlog_decl(c, i);
      }

      if (!vlog_has_ref(c))
         return NULL;
   }
}

static void elab_check_handle_call(vlog_node_t v, const elab_href_ctx_t *hctx)
{
   // The arguments of a call are checked against the types of the formals

   vlog_node_t decl = NULL;
   switch (vlog_kind(v)) {
   case V_USER_FCALL:
   case V_USER_TCALL:
      decl = vlog_has_ref(v) ? vlog_ref(v) : NULL;
      break;
   case V_METHOD_CALL:
      if (vlog_subkind(v) == V_METHOD_CLASS && vlog_has_ref(v))
         decl = vlog_ref(v);
      else if (vlog_subkind(v) == V_METHOD_ARR_INSERT && vlog_params(v) == 2) {
         vlog_node_t qtype = vlog_get_type(vlog_value(v));
         if (qtype != NULL && vlog_kind(qtype) == V_DATA_TYPE
             && vlog_has_type(qtype))
            elab_check_handle_value(vlog_param(v, 1), vlog_get_type(
                                       vlog_type(qtype)), hctx);
      }
      else if ((vlog_subkind(v) == V_METHOD_PUSH_BACK
                || vlog_subkind(v) == V_METHOD_PUSH_FRONT)
               && vlog_params(v) == 1) {
         vlog_node_t qtype = vlog_get_type(vlog_value(v));
         if (qtype != NULL && vlog_kind(qtype) == V_DATA_TYPE
             && vlog_has_type(qtype))
            elab_check_handle_value(vlog_param(v, 0), vlog_get_type(
                                       vlog_type(qtype)), hctx);
      }
      break;
   case V_CLASS_NEW:
      if (vlog_has_type(v) && vlog_kind(vlog_type(v)) == V_CLASS_DECL)
         decl = elab_find_ctor(vlog_type(v));
      break;
   default:
      break;
   }

   if (decl == NULL)
      return;

   const bool is_ctor = vlog_kind(decl) == V_CONSTRUCTOR;
   if (vlog_kind(decl) != V_FUNC_DECL && vlog_kind(decl) != V_TASK_DECL
       && !is_ctor)
      return;

   const int nformals = is_ctor ? vlog_params(decl) : vlog_ports(decl);
   const int nparams = MIN(vlog_params(v), nformals);
   for (int i = 0; i < nparams; i++) {
      vlog_node_t actual = vlog_param(v, i);
      int fpos = i;
      if (vlog_kind(actual) == V_NAMED_ARG) {
         ident_t name = vlog_ident(actual);
         actual = vlog_has_value(actual) ? vlog_value(actual) : NULL;
         for (fpos = 0; fpos < nformals; fpos++) {
            vlog_node_t f = is_ctor ? vlog_param(decl, fpos)
               : vlog_port(decl, fpos);
            if (vlog_kind(f) == V_REF && vlog_has_ref(f))
               f = vlog_ref(f);
            if (vlog_has_ident(f) && vlog_ident(f) == name)
               break;
         }

         if (actual == NULL || fpos == nformals)
            continue;
      }

      vlog_node_t formal = is_ctor ? vlog_param(decl, fpos)
         : vlog_port(decl, fpos);
      if (vlog_kind(formal) == V_REF && vlog_has_ref(formal))
         formal = vlog_ref(formal);

      if (vlog_kind(formal) != V_TF_PORT_DECL && vlog_kind(formal) != V_PORT_DECL
          && vlog_kind(formal) != V_VAR_DECL)
         continue;

      vlog_node_t ftype = vlog_get_type(formal);
      vlog_node_t expanded = elab_expand_instance_array_expr(actual, ftype, hctx);
      if (expanded != actual) {
         if (vlog_kind(vlog_param(v, i)) == V_NAMED_ARG)
            vlog_set_value(vlog_param(v, i), expanded);
         else
            vlog_set_param(v, i, expanded);
         actual = expanded;
      }

      elab_check_handle_value(actual, ftype, hctx);
      elab_check_array_copy(actual, ftype, hctx);
   }
}

typedef struct {
   ident_t name;
   bool    found;
} find_named_blk_t;

static void elab_find_named_blk_cb(vlog_node_t v, void *ctx)
{
   find_named_blk_t *f = ctx;
   if (f->found)
      return;

   const vlog_kind_t k = vlog_kind(v);
   if ((k == V_SEQ_BLOCK || k == V_FORK)
       && vlog_has_ident(v) && vlog_ident(v) == f->name)
      f->found = true;
}

static bool elab_has_named_proc_block(tree_t b, ident_t name)
{
   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) != T_VERILOG)
         continue;

      find_named_blk_t f = { .name = name, .found = false };
      vlog_visit(tree_vlog(s), elab_find_named_blk_cb, &f);
      if (f.found)
         return true;
   }
   return false;
}

static ident_t elab_static_base_name(ident_t id)
{
   const char *s = istr(id);
   const char *p = strstr(s, "$static");
   return p != NULL ? ident_new_n(s, p - s) : id;
}

static vlog_node_t elab_find_blk_var_rec(vlog_node_t n, const ident_t *path,
                                         int npath, ident_t var_name)
{
   if (n == NULL)
      return NULL;

   const vlog_kind_t k = vlog_kind(n);
   if (k == V_GEN_BLOCK || k == V_MOD_INST || k == V_INST_LIST)
      return NULL;

   if ((k == V_SEQ_BLOCK || k == V_FORK) && vlog_has_ident(n)) {
      if (vlog_ident(n) == path[0]) {
         if (npath == 1) {
            const int ndecls = vlog_decls(n);
            for (int i = 0; i < ndecls; i++) {
               vlog_node_t d = vlog_decl(n, i);
               if (vlog_kind(d) == V_VAR_DECL
                   && elab_static_base_name(vlog_ident(d)) == var_name)
                  return d;
            }
            return NULL;
         }
         path++;
         npath--;
      }
      else
         return NULL;   // Different named scope along the path
   }

   switch (k) {
   case V_INITIAL:
   case V_ALWAYS:
   case V_FINAL:
   case V_SEQ_BLOCK:
   case V_FORK:
   case V_TIMING:
   case V_FOR_LOOP:
   case V_FOREACH:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREVER:
   case V_COND:
   case V_CASE_ITEM:
      {
         const int nstmts = vlog_stmts(n);
         for (int i = 0; i < nstmts; i++) {
            vlog_node_t r = elab_find_blk_var_rec(vlog_stmt(n, i), path,
                                                  npath, var_name);
            if (r != NULL)
               return r;
         }
      }
      break;
   case V_IF:
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      {
         const int nconds = vlog_conds(n);
         for (int i = 0; i < nconds; i++) {
            vlog_node_t r = elab_find_blk_var_rec(vlog_cond(n, i), path,
                                                  npath, var_name);
            if (r != NULL)
               return r;
         }
      }
      break;
   case V_CASE:
      {
         const int nstmts = vlog_stmts(n);
         for (int i = 0; i < nstmts; i++) {
            vlog_node_t r = elab_find_blk_var_rec(vlog_stmt(n, i), path,
                                                  npath, var_name);
            if (r != NULL)
               return r;
         }
      }
      break;
   default:
      break;
   }

   return NULL;
}

static vlog_node_t elab_find_block_static(tree_t b, const ident_t *path,
                                          int npath, ident_t var_name)
{
   if (npath <= 0)
      return NULL;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) != T_VERILOG)
         continue;

      vlog_node_t r = elab_find_blk_var_rec(tree_vlog(s), path, npath, var_name);
      if (r != NULL)
         return r;
   }

   return NULL;
}

static bool elab_find_named_proc_path_rec(vlog_node_t n, const ident_t *path,
                                          int npath)
{
   if (n == NULL || npath <= 0)
      return false;

   const vlog_kind_t k = vlog_kind(n);
   if (k == V_GEN_BLOCK || k == V_MOD_INST || k == V_INST_LIST)
      return false;

   if ((k == V_SEQ_BLOCK || k == V_FORK) && vlog_has_ident(n)) {
      if (vlog_ident(n) == path[0]) {
         if (npath == 1)
            return true;
         path++;
         npath--;
      }
      else
         return false;
   }

   switch (k) {
   case V_INITIAL:
   case V_ALWAYS:
   case V_FINAL:
   case V_SEQ_BLOCK:
   case V_FORK:
   case V_TIMING:
   case V_FOR_LOOP:
   case V_FOREACH:
   case V_WHILE:
   case V_DO_WHILE:
   case V_REPEAT:
   case V_FOREVER:
   case V_CASE_ITEM:
      {
         const int nstmts = vlog_stmts(n);
         for (int i = 0; i < nstmts; i++) {
            if (elab_find_named_proc_path_rec(vlog_stmt(n, i), path, npath))
               return true;
         }
      }
      break;
   case V_IF:
   case V_ASSERT:
   case V_ASSUME:
   case V_COVER:
      {
         const int nconds = vlog_conds(n);
         for (int i = 0; i < nconds; i++) {
            if (elab_find_named_proc_path_rec(vlog_cond(n, i), path, npath))
               return true;
         }
      }
      break;
   case V_CASE:
      {
         const int nstmts = vlog_stmts(n);
         for (int i = 0; i < nstmts; i++) {
            if (elab_find_named_proc_path_rec(vlog_stmt(n, i), path, npath))
               return true;
         }
      }
      break;
   default:
      break;
   }

   return false;
}

static bool elab_has_named_proc_path(tree_t b, const ident_t *path, int npath)
{
   if (npath <= 0)
      return false;

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) != T_VERILOG)
         continue;
      if (elab_find_named_proc_path_rec(tree_vlog(s), path, npath))
         return true;
   }
   return false;
}

static ident_t elab_block_scope_name(tree_t b, hash_t *parents)
{
   tree_t chain[32];
   int depth = 0;
   for (tree_t it = b; it != NULL && tree_kind(it) == T_BLOCK
           && depth < (int)ARRAY_LEN(chain);
        it = hash_get(parents, it))
      chain[depth++] = it;

   ident_t name = lib_name(lib_work());
   for (int i = depth - 1; i >= 0; i--)
      name = ident_prefix(name, tree_ident(chain[i]), '.');
   return name;
}

static bool elab_can_walk_mod_root(vlog_node_t root, tree_t where,
                                   hash_t *parents)
{
   assert(!vlog_has_value(root));

   if (vlog_has_ref(root)) {
      const bool is_port = vlog_kind(vlog_ref(root)) == V_IFACE_PORT;
      for (tree_t it = where; it != NULL; it = hash_get(parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         else if (is_port
                  ? vlog_iface_port_target(
                     it, vlog_ref(root), vlog_ranges(vlog_ref(root)) > 0
                     ? vlog_mod_ref_name(root) : NULL) != NULL
                  : elab_has_child_block(it, vlog_mod_ref_name(root)))
            return true;
      }
      return false;
   }

   if (vlog_kind(root) != V_MOD_REF)
      return false;

   ident_t name = vlog_mod_ref_name(root);
   for (tree_t it = where; it != NULL; it = hash_get(parents, it)) {
      if (tree_kind(it) != T_BLOCK)
         break;
      else if (elab_has_child_block(it, name) || vlog_block_is_named(it, name))
         return true;
   }

   tree_t top = tree_container(where);
   return top != NULL && tree_kind(top) == T_ELAB
      && elab_has_child_block(top, name);
}

static void elab_rewrite_hier_ref_pre_cb(vlog_node_t v, void *arg)
{
   // A nested generate block is rewritten from its own scope
   elab_href_ctx_t *hctx = arg;
   if (vlog_kind(v) == V_GEN_BLOCK && v != hctx->root)
      hctx->gen_depth++;
   else if (hctx->gen_depth == 0
            && (vlog_kind(v) == V_INITIAL || vlog_kind(v) == V_ALWAYS
                || vlog_kind(v) == V_FINAL || vlog_kind(v) == V_TASK_DECL
                || vlog_kind(v) == V_FUNC_DECL))
      hctx->proc_depth++;
   else if (vlog_kind(v) == V_DEFPARAM) {
      // The target is resolved when the parameter is overridden
      if (defparam_targets == NULL)
         defparam_targets = hset_new(16);
      hset_insert(defparam_targets, vlog_target(v));
   }
   else if (vlog_kind(v) == V_DISABLE && hctx->gen_depth == 0
            && tree_kind(hctx->where) == T_BLOCK
            && vlog_has_value(v) && vlog_kind(vlog_value(v)) == V_HIER_REF) {
      // Hierarchical disable of a named procedural block or fork, either in
      // this instance (e.g. disable t.named; or disable fork_blk.begin_blk;)
      // or in another instance (e.g. disable child0.init.fork_blk;).
      vlog_node_t target = vlog_value(v);
      vlog_node_t mods[16];
      int nmods = 0;
      for (vlog_node_t it = vlog_value(target); ; it = vlog_value(it)) {
         if (nmods == (int)ARRAY_LEN(mods)) {
            nmods = 0;
            break;
         }
         mods[nmods++] = it;
         if (!vlog_has_value(it))
            break;
      }

      if (nmods > 0) {
         for (int i = 0; i < nmods / 2; i++) {
            vlog_node_t tmp = mods[i];
            mods[i] = mods[nmods - 1 - i];
            mods[nmods - 1 - i] = tmp;
         }

         int consumed = 0;
         tree_t pb = elab_can_walk_mod_root(mods[0], hctx->where, hctx->parents)
            ? elab_walk_mod_refs(mods[0], target, hctx->where, hctx->parents)
            : NULL;
         if (pb != NULL) {
            consumed = 1;
            while (consumed < nmods
                   && elab_mod_ref_has_block(pb, mods[consumed])) {
               tree_t next = elab_walk_mod_refs(mods[consumed], target,
                                                hctx->where, hctx->parents);
               if (next == NULL)
                  break;
               pb = next;
               consumed++;
            }
         }
         else {
            pb = hctx->where;
         }

         bool proc_plain = true;
         ident_t proc_path[17];
         int nproc = 0;
         for (int i = consumed; i < nmods; i++) {
            if (vlog_params(mods[i]) > 0) {
               proc_plain = false;
               break;
            }
            proc_path[nproc++] = vlog_ident(mods[i]);
         }
         proc_path[nproc++] = vlog_ident(target);

         if (proc_plain
             && elab_hier_ref_decl(pb, vlog_ident(target)) == NULL
             && (elab_has_named_proc_path(pb, proc_path, nproc)
                 || (pb == hctx->where
                     && elab_has_named_proc_block(pb, vlog_ident(target))))) {
            if (pb == hctx->where)
               vlog_set_value(v, NULL);
            else {
               if (!elab_check_hier_member_access(target, hctx->where, pb,
                                                  vlog_ident(target),
                                                  hctx->parents))
                  return;
               vlog_node_t mref = vlog_new(V_MOD_REF);
               vlog_set_ident(mref, elab_block_scope_name(pb, hctx->parents));
               vlog_set_loc(mref, vlog_loc(target));
               vlog_set_value(v, mref);
            }
            return;
         }
      }

      if (call_values == NULL)
         call_values = hset_new(16);
      hset_insert(call_values, vlog_value(v));
   }
   else if (vlog_kind(v) == V_METHOD_CALL
            && vlog_has_value(v)
            && vlog_kind(vlog_value(v)) == V_HIER_REF) {
      if (call_values == NULL)
         call_values = hset_new(16);
      hset_insert(call_values, vlog_value(v));
   }
}

static vlog_node_t elab_hier_ref_vhdl_record(vlog_node_t v,
                                             const elab_href_ctx_t *hctx)
{
   // A name which selects an element of a VHDL record signal or of an
   // array of records

   vlog_node_t mods[16];
   int nmods = 0;
   for (vlog_node_t it = vlog_value(v); ; it = vlog_value(it)) {
      if (nmods == ARRAY_LEN(mods))
         return NULL;

      mods[nmods++] = it;
      if (!vlog_has_value(it))
         break;
   }

   // The names were collected from the end of the path
   for (int i = 0; i < nmods / 2; i++) {
      vlog_node_t tmp = mods[i];
      mods[i] = mods[nmods - 1 - i];
      mods[nmods - 1 - i] = tmp;
   }

   tree_t pb = elab_walk_mod_refs(mods[0], v, hctx->where, hctx->parents);
   for (int i = 1; pb != NULL && i < nmods; i++) {
      ident_t id = vlog_ident(mods[i]);
      if (elab_mod_ref_has_block(pb, mods[i])) {
         pb = elab_walk_mod_refs(mods[i], v, hctx->where, hctx->parents);
         continue;
      }
      if (!elab_is_vhdl_record_signal(pb, id))
         return NULL;
      tree_t tblk = vlog_hier_target_block(pb, id);
      if (!elab_check_hier_member_access(v, hctx->where, tblk, id,
                                         hctx->parents))
         return v;

      tree_t obj = elab_find_vhdl_signal(pb, id);
      assert(obj != NULL);

      vlog_node_t steps[nmods - i + 1];
      for (int j = i; j < nmods; j++)
         steps[j - i] = mods[j];
      steps[nmods - i] = v;

      if (elab_hier_ref_vhdl_path(v, obj, steps, nmods - i + 1))
         vlog_set_value(v, mods[i - 1]);

      return v;
   }

   return NULL;
}

static vlog_node_t elab_hier_ref_member(vlog_node_t base, ident_t id,
                                        const loc_t *loc)
{
   // A member of a structure, union or class reached through a variable

   vlog_node_t type = vlog_get_type(base), f = NULL;
   if (type != NULL && vlog_kind(type) == V_CLASS_DECL)
      f = vlog_class_member(type, id);
   else if (type != NULL
            && (vlog_kind(type) == V_STRUCT_DECL
                || vlog_kind(type) == V_UNION_DECL)) {
      const int nfields = vlog_decls(type);
      for (int i = 0; i < nfields && f == NULL; i++) {
         if (vlog_ident(vlog_decl(type, i)) == id)
            f = vlog_decl(type, i);
      }
   }
   else if (type != NULL && vlog_kind(type) == V_DATA_TYPE
            && vlog_subkind(type) == DT_VIRTUAL) {
      vlog_node_t iface = vlog_virtual_iface(type);
      if (iface != NULL) {
         ident_t alt = strchr(istr(id), '$') == NULL
            ? ident_sprintf("%s$ev", istr(id)) : NULL;
         const int ndecls = vlog_decls(iface);
         for (int i = 0; i < ndecls && f == NULL; i++) {
            vlog_node_t d = vlog_decl(iface, i);
            if (!vlog_has_ident(d))
               continue;
            if (vlog_ident(d) == id)
               f = d;
            else if (alt != NULL && vlog_ident(d) == alt) {
               f = d;
               id = alt;
            }
         }
         if (f == NULL) {
            const char *dollar = strchr(istr(id), '$');
            if (dollar != NULL && dollar != istr(id)) {
               ident_t mp = ident_new_n(istr(id), dollar - istr(id));
               for (int i = 0; i < ndecls && f == NULL; i++) {
                  vlog_node_t d = vlog_decl(iface, i);
                  if (vlog_kind(d) == V_MODPORT && vlog_ident(d) == mp) {
                     ident_t stripped = ident_new(dollar + 1);
                     for (int j = 0; j < ndecls && f == NULL; j++) {
                        vlog_node_t d2 = vlog_decl(iface, j);
                        if (vlog_has_ident(d2) && vlog_ident(d2) == stripped)
                           f = d2;
                     }
                     if (f != NULL)
                        id = stripped;
                  }
               }
            }
         }
      }
   }

   if (f == NULL)
      return NULL;

   vlog_node_t member = vlog_new(V_MEMBER_REF);
   vlog_set_value(member, base);
   vlog_set_ident(member, id);
   vlog_set_ref(member, f);
   vlog_set_loc(member, loc);
   return member;
}

static vlog_node_t elab_hier_ref_select(vlog_node_t base, vlog_node_t mr)
{
   // The indices select an element of an unpacked array

   const int nindex = vlog_params(mr);
   if (nindex == 0)
      return base;

   vlog_node_t bs = vlog_new(V_BIT_SELECT);
   vlog_set_value(bs, base);
   vlog_set_loc(bs, vlog_loc(mr));
   for (int i = 0; i < nindex; i++)
      vlog_add_param(bs, vlog_param(mr, i));

   return bs;
}

static vlog_node_t elab_hier_ref_variable(vlog_node_t v,
                                          const elab_href_ctx_t *hctx)
{
   // The path names a variable of an instance followed by members of it

   vlog_node_t mods[16];
   int nmods = 0;
   for (vlog_node_t it = vlog_value(v); ; it = vlog_value(it)) {
      if (nmods == ARRAY_LEN(mods))
         return NULL;

      mods[nmods++] = it;
      if (!vlog_has_value(it))
         break;
   }

   // The names were collected from the end of the path
   for (int i = 0; i < nmods / 2; i++) {
      vlog_node_t tmp = mods[i];
      mods[i] = mods[nmods - 1 - i];
      mods[nmods - 1 - i] = tmp;
   }

   // Check if the path starts with a local named-block prefix (e.g. A.B.x)
   // before walking module instances (which reports an error if not found)
   if (nmods >= 2 && vlog_kind(mods[0]) == V_MOD_REF
       && (!vlog_has_ref(mods[0])
           || vlog_kind(vlog_ref(mods[0])) == V_SEQ_BLOCK
           || vlog_kind(vlog_ref(mods[0])) == V_FORK)
       && vlog_params(mods[0]) == 0) {
      ident_t first = vlog_ident(mods[0]);
      bool is_mod_or_blk = false;
      for (tree_t it = hctx->where; it != NULL && !is_mod_or_blk;
           it = hash_get(hctx->parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         if (elab_has_child_block(it, first) || vlog_block_is_named(it, first)
             || elab_hier_ref_decl(it, first) != NULL)
            is_mod_or_blk = true;
      }

      if (!is_mod_or_blk) {
         bool all_plain = true;
         for (int k = 0; k < nmods && all_plain; k++)
            all_plain = (vlog_params(mods[k]) == 0);

         if (all_plain) {
            ident_t path[16];
            for (int k = 0; k < nmods; k++)
               path[k] = vlog_ident(mods[k]);

            for (tree_t it = hctx->where; it != NULL;
                 it = hash_get(hctx->parents, it)) {
               if (tree_kind(it) != T_BLOCK)
                  break;
               vlog_node_t bd = elab_find_block_static(it, path, nmods,
                                                       vlog_ident(v));
               if (bd != NULL) {
                  vlog_node_t mr = vlog_new(V_MOD_REF);
                  vlog_set_ident(mr, tree_ident(it));
                  vlog_set_loc(mr, vlog_loc(mods[0]));
                  vlog_set_value(v, mr);
                  vlog_set_ident(v, vlog_ident(bd));
                  return NULL;
               }
            }
         }
      }
   }

   for (int i = 1; i < nmods; i++) {
      tree_t pb = elab_walk_mod_refs(mods[i - 1], v, hctx->where, hctx->parents);
      if (pb == NULL)
         return v;

      ident_t id = vlog_ident(mods[i]);
      bool const_idx = true;
      for (int p = 0; p < vlog_params(mods[i]) && const_idx; p++) {
         int64_t val;
         const_idx = vlog_get_const(vlog_param(mods[i], p), &val);
      }
      ident_t mname = const_idx ? vlog_mod_ref_name(mods[i]) : id;
      if (elab_has_child_block(pb, mname)
          || vlog_iface_port_target(pb, NULL, mname) != NULL
          || elab_hier_ref_modport(pb, mname) != NULL) {
         const loc_t *tloc = NULL;
         if (elab_crosses_into_protected(v, hctx->where, pb, hctx->parents, &tloc)
             && !(protect_get_rights(loc_rights_id(tloc))->flags
                  & PROT_R_CHILD_VISIBLE)) {
            error_at(vlog_loc(v),
                     "cannot access child instance %pQ inside protected scope",
                     mname);
            return v;
         }
         continue;
      }

      if (!elab_check_hier_member_access(v, hctx->where, pb, id, hctx->parents))
         return v;

      vlog_node_t vd = elab_hier_ref_decl(pb, id);
      if (vd == NULL) {
         vlog_node_t pdecl = NULL;
         vlog_node_t param = elab_hier_ref_param(pb, id, hctx->parents, &pdecl);
         if (param != NULL && pdecl != NULL && vlog_has_type(pdecl)) {
            elab_href_ctx_t sub = *hctx;
            sub.where = pb;
            sub.root = NULL;
            sub.gen_depth = 0;
            vlog_node_t rewritten = vlog_rewrite(
               param, elab_rewrite_hier_ref_pre_cb,
               elab_rewrite_hier_ref_cb, &sub);

            vlog_node_t lp = vlog_new(V_LOCALPARAM);
            vlog_set_loc(lp, vlog_loc(pdecl));
            vlog_set_ident(lp, vlog_ident(pdecl));
            vlog_set_type(lp, vlog_type(pdecl));
            vlog_set_value(lp, rewritten);
            const int nranges = vlog_ranges(pdecl);
            for (int r = 0; r < nranges; r++)
               vlog_add_range(lp, vlog_range(pdecl, r));

            vlog_node_t base = vlog_new(V_REF);
            vlog_set_loc(base, vlog_loc(mods[i]));
            vlog_set_ident(base, id);
            vlog_set_ref(base, lp);

            base = elab_hier_ref_select(base, mods[i]);
            for (int j = i + 1; j < nmods; j++) {
               vlog_node_t m = elab_hier_ref_member(base, vlog_ident(mods[j]),
                                                    vlog_loc(mods[j]));
               if (m == NULL) {
                  error_at(vlog_loc(mods[j]), "%pQ has no member named %pQ",
                           vlog_ident(mods[j - 1]), vlog_ident(mods[j]));
                  return v;
               }
               base = elab_hier_ref_select(m, mods[j]);
            }

            vlog_node_t m = elab_hier_ref_member(base, vlog_ident(v),
                                                 vlog_loc(v));
            if (m != NULL)
               return m;

            error_at(vlog_loc(v), "%pQ has no member named %pQ",
                     vlog_ident(mods[nmods - 1]), vlog_ident(v));
            return v;
         }

         if (i == nmods - 1 && vlog_params(mods[i]) == 0) {
            ident_t cbsig = ident_sprintf("%s$%s", istr(id),
                                          istr(vlog_ident(v)));
            if (elab_hier_ref_decl(pb, cbsig) != NULL) {
               vlog_set_value(v, mods[i - 1]);
               vlog_set_ident(v, cbsig);
               return NULL;
            }
         }

         // Try resolving remaining unindexed segments as named procedural
         // blocks containing a hoisted static variable (e.g. d.first.n,
         // test.A.B.value, test.FOR.FOREACH.INNER.value)
         bool all_plain = true;
         for (int k = i; k < nmods && all_plain; k++)
            all_plain = (vlog_params(mods[k]) == 0);

         if (all_plain) {
            ident_t path[16];
            for (int k = i; k < nmods; k++)
               path[k - i] = vlog_ident(mods[k]);
            vlog_node_t bd = elab_find_block_static(pb, path, nmods - i,
                                                    vlog_ident(v));
            if (bd != NULL) {
               vlog_set_value(v, mods[i - 1]);
               vlog_set_ident(v, vlog_ident(bd));
               return NULL;
            }
         }

         // Also try shorter prefixes when accessing a member/element of a
         // named-block variable (e.g. inst.blk.s.field)
         for (int k = nmods - 1; k > i; k--) {
            bool prefix_plain = true;
            for (int m = i; m < k && prefix_plain; m++)
               prefix_plain = (vlog_params(mods[m]) == 0);
            if (!prefix_plain)
               continue;

            ident_t path[16];
            for (int m = i; m < k; m++)
               path[m - i] = vlog_ident(mods[m]);
            vd = elab_find_block_static(pb, path, k - i, vlog_ident(mods[k]));
            if (vd != NULL) {
               vlog_node_t base = vlog_new(V_HIER_REF);
               vlog_set_value(base, mods[i - 1]);
               vlog_set_ident(base, vlog_ident(vd));
               vlog_set_ref(base, vd);
               vlog_set_loc(base, vlog_loc(v));
               vlog_set_flags(base, vlog_flags(v) & VLOG_F_FROM_BIND);
               vlog_set_global_flags(base, VLOG_GF_HIER_REF);

               base = elab_hier_ref_select(base, mods[k]);

               for (int j = k + 1; j < nmods; j++) {
                  vlog_node_t mem = elab_hier_ref_member(base, vlog_ident(mods[j]),
                                                         vlog_loc(mods[j]));
                  if (mem == NULL) {
                     error_at(vlog_loc(mods[j]), "%pQ has no member named %pQ",
                              vlog_ident(mods[j - 1]), vlog_ident(mods[j]));
                     return v;
                  }
                  base = elab_hier_ref_select(mem, mods[j]);
               }

               vlog_node_t mem = elab_hier_ref_member(base, vlog_ident(v),
                                                      vlog_loc(v));
               if (mem != NULL)
                  return mem;
               else if (call_values != NULL && hset_contains(call_values, v))
                  return base;

               error_at(vlog_loc(v), "%pQ has no member named %pQ",
                        vlog_ident(mods[nmods - 1]), vlog_ident(v));
               return v;
            }
         }
         return NULL;
      }
      else if (vlog_kind(vd) == V_IFACE_PORT)
         continue;

      vlog_node_t base = vlog_new(V_HIER_REF);
      vlog_set_value(base, mods[i - 1]);
      vlog_set_ident(base, id);
      vlog_set_ref(base, vd);
      vlog_set_loc(base, vlog_loc(v));
      vlog_set_flags(base, vlog_flags(v) & VLOG_F_FROM_BIND);
      vlog_set_global_flags(base, VLOG_GF_HIER_REF);

      base = elab_hier_ref_select(base, mods[i]);

      for (int j = i + 1; j < nmods; j++) {
         vlog_node_t m = elab_hier_ref_member(base, vlog_ident(mods[j]),
                                              vlog_loc(mods[j]));
         if (m == NULL) {
            error_at(vlog_loc(mods[j]), "%pQ has no member named %pQ",
                     vlog_ident(mods[j - 1]), vlog_ident(mods[j]));
            return v;
         }

         base = elab_hier_ref_select(m, mods[j]);
      }

      vlog_node_t m = elab_hier_ref_member(base, vlog_ident(v), vlog_loc(v));
      if (m != NULL)
         return m;
      else if (call_values != NULL && hset_contains(call_values, v))
         return base;   // A built-in method of the variable

      error_at(vlog_loc(v), "%pQ has no member named %pQ",
               vlog_ident(mods[nmods - 1]), vlog_ident(v));
      return v;
   }

   return NULL;
}

static vlog_node_t elab_find_unit_subr(ident_t unit_prefix, ident_t name)
{
   // IEEE 1800-2017 23.8.1: before searching enclosing instances, look in
   // the complete compilation unit of the reference (including subroutines
   // declared or explicitly imported after the module, 26.3).
   ident_t lib_id = ident_until(unit_prefix, '.');
   lib_t lib = lib_id != NULL ? lib_find(lib_id) : NULL;
   if (lib == NULL)
      return NULL;

   for (int i = 1; ; i++) {
      ident_t ns_name = ident_sprintf("%s$%d", istr(unit_prefix), i);
      object_t *obj = lib_get_generic(lib, ns_name, NULL);
      if (obj == NULL)
         break;

      vlog_node_t ns = vlog_from_object(obj);
      if (ns == NULL || vlog_kind(ns) != V_NAMESPACE)
         continue;

      const int ndecls = vlog_decls(ns);
      for (int j = 0; j < ndecls; j++) {
         vlog_node_t d = vlog_decl(ns, j);
         switch (vlog_kind(d)) {
         case V_FUNC_DECL:
         case V_TASK_DECL:
            if (vlog_ident(d) == name)
               return d;
            break;
         case V_IMPORT_DECL:
            if (vlog_has_ident(d) && vlog_ident(d) == name
                && vlog_has_ref(d)) {
               vlog_node_t m = vlog_scope_member(vlog_ref(d), name);
               if (m != NULL && (vlog_kind(m) == V_FUNC_DECL
                                 || vlog_kind(m) == V_TASK_DECL))
                  return m;
            }
            break;
         default:
            break;
         }
      }
   }

   return NULL;
}

static vlog_node_t elab_rewrite_hier_ref_cb(vlog_node_t v, void *arg)
{
   elab_href_ctx_t *hctx = arg;

   if (vlog_kind(v) == V_GEN_BLOCK && v != hctx->root) {
      hctx->gen_depth--;
      return v;
   }
   else if (hctx->gen_depth > 0)
      return v;
   else if (vlog_kind(v) == V_INITIAL || vlog_kind(v) == V_ALWAYS
            || vlog_kind(v) == V_FINAL || vlog_kind(v) == V_TASK_DECL
            || vlog_kind(v) == V_FUNC_DECL) {
      assert(hctx->proc_depth > 0);
      hctx->proc_depth--;
      return v;
   }
   else if (defparam_targets != NULL && hset_contains(defparam_targets, v))
      return v;
   else if (vlog_kind(v) == V_METHOD_CALL) {
      // A method of a class handle reached by a hierarchical reference
      vlog_node_t member = vlog_value(v);
      const bool resolved = vlog_subkind(v) != V_METHOD_USER || vlog_has_ref(v);

      // A method of an element selected from a variable
      vlog_node_t root = member;
      while (vlog_kind(root) == V_BIT_SELECT)
         root = vlog_value(root);

      if (!resolved && root != member && vlog_kind(root) == V_HIER_REF
          && vlog_has_ref(root))
         vlog_resolve_method(v);
      else if ((vlog_kind(member) == V_HIER_REF
                || vlog_kind(member) == V_MEMBER_REF)
          && vlog_has_ref(member)) {
         vlog_node_t decl = vlog_ref(member);
         if (vlog_kind(decl) == V_FUNC_DECL || vlog_kind(decl) == V_TASK_DECL) {
            if (vlog_kind(member) == V_MEMBER_REF) {
               vlog_set_value(v, vlog_value(member));
               vlog_set_ref(v, decl);
               vlog_set_subkind(v, V_METHOD_CLASS);
            }
            else if (vlog_kind(member) == V_HIER_REF
                     && (vlog_global_flags(member) & VLOG_GF_CLASS_STATIC)) {
               vlog_set_ref(v, decl);
               vlog_set_subkind(v, V_METHOD_CLASS);
               vlog_set_ident(v, vlog_ident(decl));
            }
            else if (vlog_ident(v) != vlog_ident(decl))
               vlog_set_ident(v, vlog_ident(decl));
         }
         else if (!resolved)
            vlog_resolve_method(v);
      }
      else if (!resolved && vlog_kind(member) == V_METHOD_CALL
               && vlog_get_type(member) != NULL)
         vlog_resolve_method(v);
      elab_check_handle_call(v, hctx);
      return v;
   }
   else if (vlog_kind(v) == V_BASSIGN || vlog_kind(v) == V_NBASSIGN) {
      elab_check_handle_assign(v, hctx);
      return v;
   }
   else if (vlog_kind(v) == V_ASSIGN) {
      vlog_node_t ltype = vlog_get_type(vlog_target(v));
      elab_check_handle_value(vlog_value(v), ltype, hctx);
      elab_check_array_copy(vlog_value(v), ltype, hctx);
      return v;
   }
   else if (vlog_kind(v) == V_SYS_TCALL || vlog_kind(v) == V_SYS_FCALL) {
      // The %p of a structure reached by a hierarchical name is expanded
      // now that the name is bound
      return vlog_simp_format(v);
   }
   else if (vlog_kind(v) == V_RETURN) {
      if (vlog_has_value(v) && vlog_has_ref(v))
         elab_check_handle_value(vlog_value(v), vlog_get_type(vlog_ref(v)),
                                 hctx);
      return v;
   }
   else if (vlog_kind(v) == V_VAR_DECL || vlog_kind(v) == V_LOCAL_DECL) {
      if (vlog_has_value(v)) {
         elab_check_handle_value(vlog_value(v), vlog_get_type(v), hctx);
         elab_check_array_copy(vlog_value(v), vlog_get_type(v), hctx);
      }
      return v;
   }
   else if (vlog_kind(v) == V_USER_FCALL || vlog_kind(v) == V_USER_TCALL
            || vlog_kind(v) == V_CLASS_NEW) {
      elab_check_handle_call(v, hctx);
      return v;
   }
   else if (vlog_kind(v) != V_HIER_REF)
      return v;
   else if (vlog_has_ref(v) && vlog_kind(vlog_ref(v)) == V_VAR_DECL
            && (vlog_flags(vlog_ref(v)) & VLOG_F_VHDL_PATH))
      return v;
   else if (vlog_has_ref(v) && vlog_kind(vlog_value(v)) == V_MOD_REF
            && !vlog_has_ref(vlog_value(v))
            && vlog_ident(vlog_value(v)) == ident_new("$unit"))
      return v;

   if (vlog_ident(v) == ident_new("$global_clock$v")) {
      // The global clocking of this instance or the closest enclosing one
      tree_t found = NULL;
      for (tree_t it = hctx->where; it != NULL && found == NULL;
           it = hash_get(hctx->parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         else if (elab_hier_ref_decl(it, vlog_ident(v)) != NULL)
            found = it;
      }

      if (found == NULL) {
         error_at(vlog_loc(v), "no global clocking declaration is visible "
                  "for $global_clock");
         return v;
      }

      if (!vlog_has_ref(v)) {
         vlog_node_t mr = vlog_new(V_MOD_REF);
         vlog_set_ident(mr, tree_ident(found));
         vlog_set_loc(mr, vlog_loc(v));
         vlog_set_value(v, mr);
      }
   }

   if (vlog_kind(vlog_value(v)) == V_MOD_REF && !vlog_has_ref(vlog_value(v))
       && ident_starts_with(vlog_ident(vlog_value(v)), ident_new("$unit_fwd:"))) {
      ident_t unit_prefix = ident_new(istr(vlog_ident(vlog_value(v))) + 10);
      vlog_node_t ud = elab_find_unit_subr(unit_prefix, vlog_ident(v));
      if (ud != NULL) {
         vlog_node_t mr = vlog_new(V_MOD_REF);
         vlog_set_ident(mr, ident_new("$unit"));
         vlog_set_loc(mr, vlog_loc(v));
         vlog_set_value(v, mr);
         vlog_set_ref(v, ud);
         return v;
      }

      error_at(vlog_loc(v), "%pQ is not declared in compilation unit $unit",
               vlog_ident(v));
      return v;
   }

   if (vlog_kind(vlog_value(v)) == V_MOD_REF && !vlog_has_ref(vlog_value(v))
       && ident_starts_with(vlog_ident(vlog_value(v)), ident_new("$upward:"))) {
      // IEEE 1800-2017 23.8.1: search the complete compilation unit of the
      // reference before searching enclosing instances
      ident_t unit_prefix = ident_new(istr(vlog_ident(vlog_value(v))) + 8);
      vlog_node_t ud = elab_find_unit_subr(unit_prefix, vlog_ident(v));
      if (ud != NULL) {
         vlog_node_t mr = vlog_new(V_MOD_REF);
         vlog_set_ident(mr, ident_new("$unit"));
         vlog_set_loc(mr, vlog_loc(v));
         vlog_set_value(v, mr);
         vlog_set_ref(v, ud);
         return v;
      }

      // A subroutine called by its simple name which is not declared in
      // the module or its compilation unit is looked for in the instances
      // above (1800-2017 23.8, 23.8.1)
      tree_t found = NULL;
      for (tree_t it = hash_get(hctx->parents, hctx->where);
           it != NULL && found == NULL; it = hash_get(hctx->parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;

         vlog_node_t d = elab_hier_ref_decl(it, vlog_ident(v));
         if (d != NULL && (vlog_kind(d) == V_FUNC_DECL
                           || vlog_kind(d) == V_TASK_DECL))
            found = it;
      }

      if (found == NULL) {
         error_at(vlog_loc(v), "no visible declaration for %pQ in this "
                  "module or the modules which instantiate it",
                  vlog_ident(v));
         return v;
      }

      // Build the full path from the root block down to found so that an
      // intermediate scope with the same name cannot shadow it
      A(tree_t) path = AINIT;
      for (tree_t it = found; it != NULL && tree_kind(it) == T_BLOCK;
           it = hash_get(hctx->parents, it))
         APUSH(path, it);
      const int npath = path.count;

      vlog_node_t mr = NULL;
      for (int i = npath - 1; i >= 0; i--) {
         vlog_node_t step = vlog_new(V_MOD_REF);
         vlog_set_ident(step, tree_ident(path.items[i]));
         vlog_set_loc(step, vlog_loc(v));
         if (mr != NULL)
            vlog_set_value(step, mr);
         mr = step;
      }
      ACLEAR(path);
      vlog_set_value(v, mr);
   }

   vlog_node_t prefix = vlog_value(v);

   // A nested class of an interface or module instance may be used as a
   // scope for its static members, as in iface_inst.cls.method()
   if (vlog_kind(prefix) == V_MOD_REF && vlog_has_value(prefix)
       && !vlog_has_ref(prefix)) {
      vlog_node_t parent = vlog_value(prefix);
      if (vlog_kind(parent) == V_MOD_REF && vlog_has_ref(parent)
          && (vlog_kind(vlog_ref(parent)) == V_MOD_INST
              || vlog_kind(vlog_ref(parent)) == V_IFACE_PORT)) {
         tree_t pb = elab_walk_mod_refs(parent, v, hctx->where, hctx->parents);
         if (pb != NULL && tree_decls(pb) > 0) {
            if (!elab_check_hier_member_access(v, hctx->where, pb,
                                               vlog_ident(prefix),
                                               hctx->parents))
               return v;
            tree_t h = tree_decl(pb, 0);
            vlog_node_t cls = NULL;
            if (tree_kind(h) == T_HIER && tree_has_ref(h)
                && tree_kind(tree_ref(h)) == T_VERILOG) {
               vlog_node_t body = tree_vlog(tree_ref(h));
               const int ndecls = vlog_decls(body);
               for (int i = 0; i < ndecls && cls == NULL; i++) {
                  vlog_node_t d = vlog_decl(body, i);
                  if (vlog_kind(d) == V_CLASS_DECL
                      && vlog_ident(d) == vlog_ident(prefix))
                     cls = d;
               }
            }
            if (cls != NULL) {
               vlog_node_t member = vlog_scope_member(cls, vlog_ident(v));
               if (member != NULL
                   && (vlog_kind(member) == V_FUNC_DECL
                       || vlog_kind(member) == V_TASK_DECL)) {
                  vlog_set_ref(v, member);
                  vlog_set_global_flags(v, vlog_global_flags(v)
                                        | VLOG_GF_CLASS_STATIC);
                  return v;
               }
            }
         }
      }
   }

   // An instance array or interface port array (whole, partially indexed, or
   // sliced) is expanded into individual element connections by elaboration
   if (vlog_kind(prefix) == V_MOD_REF
       && vlog_has_ref(prefix)
       && (vlog_kind(vlog_ref(prefix)) == V_MOD_INST
           || vlog_kind(vlog_ref(prefix)) == V_IFACE_PORT)
       && vlog_ranges(vlog_ref(prefix)) > 0
       && (vlog_params(prefix) < vlog_ranges(vlog_ref(prefix))
           || (vlog_params(prefix) > 0
               && vlog_kind(vlog_param(prefix, vlog_params(prefix) - 1))
                  == V_DIMENSION)))
      return v;

   // A name before the member may be a structure variable or clocking block
   if (vlog_has_value(prefix)) {
      vlog_node_t rec = elab_hier_ref_variable(v, hctx);
      if (rec != NULL)
         return rec;

      prefix = vlog_value(v);
      if (vlog_has_value(prefix)) {
         rec = elab_hier_ref_vhdl_record(v, hctx);
         if (rec != NULL)
            return rec;

         prefix = vlog_value(v);
      }
   }
   else if (vlog_kind(prefix) == V_MOD_REF
            && (!vlog_has_ref(prefix)
                || vlog_kind(vlog_ref(prefix)) == V_SEQ_BLOCK
                || vlog_kind(vlog_ref(prefix)) == V_FORK)
            && vlog_params(prefix) == 0) {
      ident_t cbname = vlog_ident(prefix);
      ident_t cbsig = ident_sprintf("%s$%s", istr(cbname), istr(vlog_ident(v)));
      for (tree_t it = hctx->where; it != NULL;
           it = hash_get(hctx->parents, it)) {
         if (tree_kind(it) != T_BLOCK)
            break;
         else if (elab_has_child_block(it, cbname))
            break;
         else if (elab_hier_ref_decl(it, cbsig) != NULL) {
            vlog_node_t mr = vlog_new(V_MOD_REF);
            vlog_set_ident(mr, tree_ident(it));
            vlog_set_loc(mr, vlog_loc(prefix));
            vlog_set_value(v, mr);
            vlog_set_ident(v, cbsig);
            prefix = mr;
            break;
         }
         else {
            vlog_node_t bd = elab_find_block_static(it, &cbname, 1,
                                                    vlog_ident(v));
            if (bd != NULL) {
               vlog_node_t mr = vlog_new(V_MOD_REF);
               vlog_set_ident(mr, tree_ident(it));
               vlog_set_loc(mr, vlog_loc(prefix));
               vlog_set_value(v, mr);
               vlog_set_ident(v, vlog_ident(bd));
               prefix = mr;
               break;
            }
         }
      }
   }

   tree_t b = elab_walk_mod_refs(prefix, v, hctx->where, hctx->parents);
   if (b == NULL)
      return v;

   ident_t id = vlog_ident(v);

   if (id == ident_new("$self"))
      return v;   // Context of the instance itself

   {
      bool target_prog = false, caller_prog = false;
      for (tree_t it = b; it != NULL && tree_kind(it) == T_BLOCK;
           it = hash_get(hctx->parents, it)) {
         if (tree_decls(it) == 0)
            continue;
         tree_t h = tree_decl(it, 0);
         if (tree_kind(h) != T_HIER || !tree_has_ref(h)
             || tree_kind(tree_ref(h)) != T_VERILOG)
            continue;
         vlog_node_t body = tree_vlog(tree_ref(h));
         if (vlog_flags(body) & VLOG_F_GEN_BODY)
            continue;
         target_prog = !!(vlog_flags(body) & VLOG_F_PROGRAM);
         break;
      }
      if (target_prog) {
         for (tree_t it = hctx->where; it != NULL && tree_kind(it) == T_BLOCK;
              it = hash_get(hctx->parents, it)) {
            if (tree_decls(it) == 0)
               continue;
            tree_t h = tree_decl(it, 0);
            if (tree_kind(h) != T_HIER || !tree_has_ref(h)
                || tree_kind(tree_ref(h)) != T_VERILOG)
               continue;
            vlog_node_t body = tree_vlog(tree_ref(h));
            if (vlog_flags(body) & VLOG_F_GEN_BODY)
               continue;
            caller_prog = !!(vlog_flags(body) & VLOG_F_PROGRAM);
            break;
         }
         if (!caller_prog && hctx->proc_depth == 0) {
            error_at(vlog_loc(v), "cannot reference program item %pQ from "
                     "outside a program", id);
            return v;
         }
      }
   }

   vlog_node_t mp = elab_hier_ref_modport(b, id);
   if (mp != NULL) {
      // A modport selected from an interface instance used as a value
      vlog_set_ident(v, ident_new("$self"));
      return v;
   }

   vlog_node_t inst_arr = elab_hier_ref_inst_array(b, id);
   if (inst_arr != NULL
       || vlog_iface_port_target(b, NULL, id) != NULL
       || elab_has_child_block(b, id)) {
      const loc_t *tloc = NULL;
      if (elab_crosses_into_protected(v, hctx->where, b, hctx->parents, &tloc)
          && !(protect_get_rights(loc_rights_id(tloc))->flags
               & PROT_R_CHILD_VISIBLE)) {
         error_at(vlog_loc(v),
                  "cannot access child instance %pQ inside protected scope", id);
         return v;
      }
      // An instance or interface port used as a value
      vlog_node_t next = vlog_new(V_MOD_REF);
      vlog_set_ident(next, id);
      vlog_set_value(next, prefix);
      vlog_set_loc(next, vlog_loc(v));
      if (inst_arr != NULL)
         vlog_set_ref(next, inst_arr);

      vlog_set_value(v, next);
      vlog_set_ident(v, ident_new("$self"));
      // Rewritten again and checked with the new prefix
      return v;
   }

   b = vlog_hier_target_block(b, id);

   if (!elab_check_hier_member_access(v, hctx->where, b, id, hctx->parents))
      return v;

   tree_t port = vlog_hier_vhdl_port(b, id);
   if (port != NULL)
      return elab_hier_ref_vhdl(v, port);

   vlog_node_t pdecl = NULL;
   vlog_node_t param = elab_hier_ref_param(b, id, hctx->parents, &pdecl);
   if (param != NULL) {
      // The value may contain names that are only bound relative to the
      // instance it belongs to and that instance may not be rewritten yet
      elab_href_ctx_t sub = *hctx;
      sub.where = b;
      sub.root = NULL;
      sub.gen_depth = 0;
      vlog_node_t rewritten = vlog_rewrite(param, elab_rewrite_hier_ref_pre_cb,
                                           elab_rewrite_hier_ref_cb, &sub);
      vlog_node_t pt = pdecl != NULL && vlog_has_type(pdecl)
         ? vlog_get_type(pdecl) : NULL;
      if (pdecl != NULL
          && (vlog_ranges(pdecl) > 0
              || (pt != NULL && (vlog_kind(pt) == V_STRUCT_DECL
                                 || vlog_kind(pt) == V_UNION_DECL)))) {
         // Preserve the unpacked dimensions or struct/union type of the
         // parameter so selections and member accesses know its layout
         vlog_node_t lp = vlog_new(V_LOCALPARAM);
         vlog_set_loc(lp, vlog_loc(pdecl));
         vlog_set_ident(lp, vlog_ident(pdecl));
         vlog_set_type(lp, vlog_type(pdecl));
         vlog_set_value(lp, rewritten);
         const int nranges = vlog_ranges(pdecl);
         for (int i = 0; i < nranges; i++)
            vlog_add_range(lp, vlog_range(pdecl, i));

         vlog_node_t ref = vlog_new(V_REF);
         vlog_set_loc(ref, vlog_loc(v));
         vlog_set_ident(ref, vlog_ident(v));
         vlog_set_ref(ref, lp);
         return ref;
      }
      if (pdecl != NULL && vlog_has_type(pdecl)
          && vlog_kind(rewritten) == V_NUMBER
          && (vlog_flags(rewritten) & VLOG_F_FILL)) {
         vlog_node_t base = vlog_get_type(vlog_type(pdecl));
         if (base != NULL && vlog_kind(base) == V_DATA_TYPE
             && (vlog_subkind(base) == DT_LOGIC
                 || vlog_subkind(base) == DT_BIT)) {
            vlog_node_t cast = vlog_new(V_CAST);
            vlog_set_subkind(cast, V_CAST_TYPE);
            vlog_set_type(cast, base);
            vlog_set_value(cast, rewritten);
            vlog_set_loc(cast, vlog_loc(v));
            return cast;
         }
      }
      return rewritten;
   }

   vlog_node_t en = elab_hier_ref_enum(b, id);
   if (en != NULL) {
      vlog_node_t ref = vlog_new(V_REF);
      vlog_set_ident(ref, id);
      vlog_set_ref(ref, en);
      vlog_set_loc(ref, vlog_loc(v));
      return ref;
   }

   param = elab_hier_ref_generic(b, id, vlog_loc(v));
   if (param != NULL)
      return param;

   const int ndecls = tree_decls(b);
   for (int i = 0; i < ndecls; i++) {
      tree_t wrap = tree_decl(b, i);

      if (tree_kind(wrap) == T_SIGNAL_DECL
          && ident_casecmp(tree_ident(wrap), id))
         return elab_hier_ref_vhdl(v, wrap);

      if (tree_kind(wrap) != T_VERILOG)
         continue;

      vlog_node_t vd = tree_vlog(wrap);
      if (vlog_kind(vd) == V_PORT_MAP || vlog_ident(vd) != id)
         continue;

      switch (vlog_kind(vd)) {
      case V_FUNC_DECL:
      case V_TASK_DECL:
         vlog_set_ref(v, vd);

         if (call_values == NULL || !hset_contains(call_values, v)) {
            // A subroutine called without parentheses
            vlog_node_t call = vlog_new(V_METHOD_CALL);
            vlog_set_value(call, v);
            vlog_set_ident(call, vlog_ident(v));
            vlog_set_loc(call, vlog_loc(v));
            vlog_set_global_flags(call, VLOG_GF_HIER_REF);
            return call;
         }

         return v;
      case V_NET_DECL:
      case V_VAR_DECL:
         vlog_set_ref(v, vd);
         return v;
      default:
         {
            diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
            diag_printf(d, "target of hierarchical reference must be a net "
                        "or variable");
            diag_hint(d, vlog_loc(vd), "%pQ refers to this object", id);
            diag_emit(d);
         }
      }
   }

   // Check tasks/functions exported into this interface via a modport export
   // declaration (IEEE 1800-2017 25.7.2) in a connected provider module.
   if (hctx->iface_conns != NULL) {
      for (unsigned i = 0; i < hctx->iface_conns->count; i++) {
         const elab_iface_conn_t *c = &(hctx->iface_conns->items[i]);
         if (!tree_has_ref(c->wrap) || tree_ref(c->wrap) != b)
            continue;

         ident_t exp_name = ident_sprintf("$mpexp$%s$%s",
                                          istr(vlog_ident(c->port)), istr(id));
         vlog_node_t vd = elab_hier_ref_decl(c->owner, exp_name);
         if (vd == NULL || (vlog_kind(vd) != V_TASK_DECL
                            && vlog_kind(vd) != V_FUNC_DECL))
            continue;

         A(tree_t) path = AINIT;
         for (tree_t it = c->owner; it != NULL && tree_kind(it) == T_BLOCK;
              it = hash_get(hctx->parents, it))
            APUSH(path, it);

         vlog_node_t mr = NULL;
         for (int j = path.count - 1; j >= 0; j--) {
            vlog_node_t step = vlog_new(V_MOD_REF);
            vlog_set_ident(step, tree_ident(path.items[j]));
            vlog_set_loc(step, vlog_loc(v));
            if (mr != NULL)
               vlog_set_value(step, mr);
            mr = step;
         }
         ACLEAR(path);

         vlog_set_value(v, mr);
         vlog_set_ident(v, exp_name);
         vlog_set_ref(v, vd);

         if (call_values == NULL || !hset_contains(call_values, v)) {
            vlog_node_t call = vlog_new(V_METHOD_CALL);
            vlog_set_value(call, v);
            vlog_set_ident(call, exp_name);
            vlog_set_loc(call, vlog_loc(v));
            vlog_set_global_flags(call, VLOG_GF_HIER_REF);
            return call;
         }

         return v;
      }
   }

   tree_t h = tree_decl(b, 0);
   assert(tree_kind(h) == T_HIER);

   diag_t *d = diag_new(DIAG_ERROR, vlog_loc(v));
   diag_printf(d, "name %pQ not found in %pQ", id, tree_ident(b));
   diag_hint(d, tree_loc(b), "%pQ is an instance of %pI", tree_ident(b),
             tree_ident(tree_ref(h)));
   diag_emit(d);

   return v;
}

static void elab_fold_hrefs(mod_cache_t *mc, const elab_ctx_t *ctx)
{
   vlog_node_t v = vlog_from_object(mc->object);
   if (v == NULL)
      return;
   else if (!(vlog_global_flags(v) & VLOG_GF_HIER_REF)
            && !vlog_bind_has_hier_ref(v))
      return;

   for (int pass = 0; pass < 2; pass++) {
      ghash_t *tab = pass == 0 ? mc->instances : mc->shared_instances;
      if (tab == NULL)
         continue;
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           ghash_iter(tab, &it, &key, &value); ) {
         for (elab_instance_t *ei = value; ei != NULL; ei = ei->chain) {
            elab_href_ctx_t hctx = {
               .where        = ei->first,
               .parents      = ctx->block_parents,
               .iface_first  = ctx->iface_first,
               .iface_values = ctx->iface_values,
               .iface_conns  = ctx->iface_conns,
               .root         = ei->body,
            };
            vlog_rewrite(ei->body, elab_rewrite_hier_ref_pre_cb,
                         elab_rewrite_hier_ref_cb, &hctx);
            vlog_fold(ei->body, ctx->mir, ctx->jit);
         }
      }
   }
}

static tree_t elab_iface_conn_target(const elab_iface_conn_t *c,
                                     const elab_ctx_t *ctx)
{
   ident_t name = vlog_ident(c->port);

   if (c->value == NULL) {
      // Implicit connection to an instance or port with the same name, for
      // an element of an array the name includes the index; the early
      // lookup of a parameterised interface body has no wrapper yet
      if (c->wrap != NULL)
         name = tree_ident(c->wrap);
      const int nstmts = tree_stmts(c->parent);
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(c->parent, i);
         if (tree_kind(s) == T_BLOCK && ident_casecmp(tree_ident(s), name))
            return s;
      }

      tree_t target = vlog_iface_port_target(c->parent, NULL, name);
      if (target == NULL)
         error_at(&c->loc, "interface port %pQ must be connected", name);

      return target;
   }

   if (vlog_kind(c->value) == V_REF) {
      // A bound instance may connect to a sibling bound interface instance
      ident_t ref_name = vlog_ident(c->value);
      const int nstmts = tree_stmts(c->parent);
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(c->parent, i);
         if (tree_kind(s) == T_BLOCK && ident_casecmp(tree_ident(s), ref_name))
            return s;
      }

      tree_t target = vlog_iface_port_target(c->parent, NULL, ref_name);
      if (target != NULL)
         return target;
   }

   if (vlog_kind(c->value) != V_HIER_REF) {
      error_at(&c->loc, "interface port %pQ must be connected to an instance "
               "of an interface or another interface port", name);
      return NULL;
   }

   hset_insert(ctx->iface_values, c->value);

   vlog_node_t prefix = vlog_value(c->value);
   ident_t id = vlog_ident(c->value);

   if (id == ident_new("$self"))
      return elab_walk_mod_refs(prefix, c->value, c->parent, ctx->block_parents);

   vlog_node_t next = vlog_new(V_MOD_REF);
   vlog_set_ident(next, id);
   vlog_set_value(next, prefix);
   vlog_set_loc(next, &c->loc);

   return elab_walk_mod_refs(next, c->value, c->parent, ctx->block_parents);
}

static ident_t elab_iface_conn_parent_mp(tree_t parent_blk, ident_t port_name,
                                         const elab_ctx_t *ctx)
{
   for (int i = 0; i < ctx->iface_conns->count; i++) {
      const elab_iface_conn_t *pc = &(ctx->iface_conns->items[i]);
      if (pc->owner == parent_blk && vlog_ident(pc->port) == port_name)
         return pc->effective_mp;
   }
   return NULL;
}

static void elab_iface_conn_resolve(elab_iface_conn_t *c,
                                    const elab_ctx_t *ctx)
{
   tree_t target = elab_iface_conn_target(c, ctx);
   if (target == NULL)
      return;

   tree_t h = tree_decl(target, 0);
   vlog_node_t body = NULL;
   if (tree_kind(h) == T_HIER && tree_has_ref(h)
       && tree_kind(tree_ref(h)) == T_VERILOG)
      body = tree_vlog(tree_ref(h));

   if (body == NULL || !(vlog_flags(body) & VLOG_F_INTERFACE)) {
      error_at(&c->loc, "interface port %pQ must be connected to an "
               "instance of an interface", vlog_ident(c->port));
      return;
   }

   ident_t expect = vlog_ident2(c->port);
   if (expect != ident_new("interface") && expect != vlog_ident2(body)) {
      error_at(&c->loc, "interface port %pQ has interface %pQ but is "
               "connected to an instance of %pQ", vlog_ident(c->port),
               expect, vlog_ident2(body));
      return;
   }

   // Check modport compatibility (IEEE 1800-2017 25.5)
   ident_t actual_mp = NULL;
   if (c->value == NULL) {
      actual_mp = elab_iface_conn_parent_mp(c->parent, vlog_ident(c->port), ctx);
   }
   else if (vlog_kind(c->value) == V_HIER_REF) {
      ident_t hid = vlog_ident(c->value);
      if (hid != ident_new("$self")) {
         if (elab_hier_ref_modport(target, hid) != NULL)
            actual_mp = hid;
      }
      else {
         vlog_node_t prefix = vlog_value(c->value);
         if (prefix != NULL && vlog_kind(prefix) == V_MOD_REF
             && vlog_has_ref(prefix)
             && vlog_kind(vlog_ref(prefix)) == V_IFACE_PORT) {
            vlog_node_t pport = vlog_ref(prefix);
            actual_mp = elab_iface_conn_parent_mp(c->parent, vlog_ident(pport),
                                                  ctx);
            if (actual_mp == NULL && vlog_has_ref(pport))
               actual_mp = vlog_ident(vlog_ref(pport));
         }
      }
   }

   ident_t port_mp = vlog_has_ref(c->port)
      ? vlog_ident(vlog_ref(c->port)) : NULL;
   if (port_mp != NULL && elab_hier_ref_modport(target, port_mp) == NULL) {
      error_at(&c->loc, "interface %pQ has no modport %pQ required by port %pQ",
               vlog_ident2(body), port_mp, vlog_ident(c->port));
      return;
   }
   if (port_mp != NULL && actual_mp != NULL && port_mp != actual_mp) {
      error_at(&c->loc, "cannot connect modport %pQ.%pQ to port %pQ requiring "
               "modport %pQ.%pQ", vlog_ident2(body), actual_mp,
               vlog_ident(c->port), vlog_ident2(body), port_mp);
      return;
   }

   c->effective_mp = port_mp ?: actual_mp;
   tree_set_ref(c->wrap, target);
}

static void elab_iface_conns(const elab_ctx_t *ctx)
{
   // The order is such that the port of a parent is resolved first
   for (int i = 0; i < ctx->iface_conns->count; i++)
      elab_iface_conn_resolve(&(ctx->iface_conns->items[i]), ctx);
}

static void elab_ignore_diag(diag_t *d, void *context)
{
}

static void elab_early_iface_conns(const elab_ctx_t *ctx, int first)
{
   // The interface instance may be known before the end of elaboration
   // which allows hierarchical names through the port to be bound when
   // the instances below this one are created.  Report any errors later.

   void *saved_ctx;
   diag_consumer_t saved = diag_get_consumer(&saved_ctx);
   diag_set_consumer(elab_ignore_diag, NULL);

   for (int i = first; i < ctx->iface_conns->count; i++) {
      elab_iface_conn_t *c = &(ctx->iface_conns->items[i]);
      if (!tree_has_ref(c->wrap))
         elab_iface_conn_resolve(c, ctx);
   }

   diag_set_consumer(saved, saved_ctx);
}

static void elab_set_design_precision(const elab_ctx_t *ctx)
{
   // The time precision of the design is the smallest of all the roots

   elab_precision_t p = {
      .ctx   = ctx,
      .seen  = hset_new(16),
      .log10 = UINT_MAX,
   };

   for (int i = 0; i < ctx->nroots; i++) {
      tree_t vhdl = tree_from_object(ctx->roots[i]);
      if (vhdl != NULL && tree_kind(vhdl) != T_CONFIGURATION) {
         tree_t top = vhdl;
         if (tree_kind(vhdl) == T_ENTITY)
            top = elab_pick_arch(vhdl, tree_loc(vhdl), ctx);

         elab_scan_vhdl_precision(top, &p);
      }

      vlog_node_t vlog = vlog_from_object(ctx->roots[i]);
      if (vlog != NULL)
         elab_scan_precision(vlog, &p);
   }

   hset_free(p.seen);

   if (p.scaled != NULL && p.unscaled != NULL) {
      // 3.14.2.3: a design element without a time unit takes the
      // default of the tool, which is unlikely to be intended when other
      // design elements have one.  IEEE 1364-2005 19.8 makes this an
      // error; it is a warning here so that such designs still run
      diag_t *d = diag_new(DIAG_WARN, vlog_loc(p.unscaled));
      diag_printf(d, "%s has no time unit and uses the default time unit "
                  "and precision of 1ns/1ns but %s has a time unit", istr(vlog_ident2(p.unscaled)),
                  istr(vlog_ident2(p.scaled)));
      diag_hint(d, vlog_loc(p.unscaled), "no `timescale or timeunit");
      diag_hint(d, vlog_loc(p.scaled), "has a time unit");
      diag_emit(d);
   }

   vlog_set_design_precision(p.log10 != UINT_MAX ? p.log10 : 6);
}

static void elab_fold_port_maps(tree_t block, const elab_ctx_t *ctx)
{
   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t child = tree_stmt(block, i);
      if (tree_kind(child) != T_BLOCK)
         continue;

      if (tree_kind(block) == T_BLOCK) {
         elab_href_ctx_t hctx = {
            .where        = block,
            .parents      = ctx->block_parents,
            .iface_first  = ctx->iface_first,
            .iface_values = ctx->iface_values,
         };

         const int ndecls = tree_decls(child);
         for (int j = 0; j < ndecls; j++) {
            tree_t d = tree_decl(child, j);
            if (tree_kind(d) != T_VERILOG)
               continue;

            vlog_node_t map = tree_vlog(d);
            if (vlog_kind(map) == V_PORT_MAP) {
               bool has_href = false;
               vlog_visit_only(map, elab_find_href_cb, &has_href, V_HIER_REF);
               if (has_href)
                  vlog_rewrite(map, elab_rewrite_hier_ref_pre_cb,
                               elab_rewrite_hier_ref_cb, &hctx);
            }
         }
      }

      elab_fold_port_maps(child, ctx);
   }
}

static void elab_find_unbound_href_cb(vlog_node_t v, void *arg)
{
   if (!vlog_has_ref(v) && vlog_ident(v) != ident_new("$self"))
      *(bool *)arg = true;
}

typedef struct {
   const elab_ctx_t *ctx;
   hset_t           *seen;
} elab_ns_ctx_t;

static void elab_try_fold_ns(ident_t ns_name, const elab_ctx_t *ctx,
                             hset_t *seen)
{
   if (ns_name == NULL || hset_contains(seen, ns_name))
      return;
   hset_insert(seen, ns_name);

   ident_t lib_id = ident_until(ns_name, '.');
   if (lib_id == NULL || lib_id == ns_name)
      return;
   lib_t lib = lib_find(lib_id);
   if (lib == NULL)
      return;

   object_t *obj = lib_get_generic(lib, ns_name, NULL);
   vlog_node_t ns = obj != NULL ? vlog_from_object(obj) : NULL;
   if (ns == NULL || vlog_kind(ns) != V_NAMESPACE)
      return;

   bool found = false;
   vlog_visit_only(ns, elab_find_unbound_href_cb, &found, V_HIER_REF);
   if (!found)
      return;

   vlog_node_t copy = vlog_copy(ns, elab_copy_all_cb, NULL);
   elab_href_ctx_t hctx = {
      .where        = ctx->out,
      .parents      = ctx->block_parents,
      .iface_first  = ctx->iface_first,
      .iface_values = ctx->iface_values,
      .root         = copy,
   };
   vlog_rewrite(copy, elab_rewrite_hier_ref_pre_cb,
                elab_rewrite_hier_ref_cb, &hctx);
   vlog_fold(copy, ctx->mir, ctx->jit);

   tree_t wrap = tree_new(T_VERILOG);
   tree_set_ident(wrap, ns_name);
   tree_set_loc(wrap, vlog_loc(ns));
   tree_set_vlog(wrap, copy);
   tree_add_decl(ctx->out, wrap);
}

static void elab_find_ns_ref_cb(vlog_node_t v, void *arg)
{
   elab_ns_ctx_t *nc = arg;
   vlog_node_t target = NULL;
   switch (vlog_kind(v)) {
   case V_USER_FCALL:
   case V_USER_TCALL:
   case V_REF:
      if (vlog_has_ref(v))
         target = vlog_ref(v);
      break;
   case V_DATA_TYPE:
      if (vlog_has_type(v))
         target = vlog_get_type(v);
      break;
   default:
      break;
   }

   if (target == NULL)
      return;

   switch (vlog_kind(target)) {
   case V_FUNC_DECL:
   case V_TASK_DECL:
   case V_CONSTRUCTOR:
   case V_CLASS_DECL:
   case V_VAR_DECL:
      if (!vlog_has_ident2(target))
         return;
      break;
   default:
      return;
   }

   ident_t id = vlog_ident2(target);
   while (id != NULL && strchr(istr(id), '$') != NULL) {
      elab_try_fold_ns(id, nc->ctx, nc->seen);
      ident_t up = ident_runtil(id, '.');
      if (up == id)
         break;
      id = up;
   }
}

static void elab_fold_ns_in_block(tree_t b, const elab_ctx_t *ctx,
                                  hset_t *seen, hset_t *bodies)
{
   if (tree_kind(b) == T_BLOCK && tree_decls(b) > 0) {
      tree_t hier = tree_decl(b, 0);
      if (tree_kind(hier) == T_HIER && tree_subkind(hier) == T_VERILOG
          && tree_has_ref(hier) && tree_kind(tree_ref(hier)) == T_VERILOG) {
         vlog_node_t body = tree_vlog(tree_ref(hier));
         if (!hset_contains(bodies, body)) {
            hset_insert(bodies, body);
            elab_ns_ctx_t nc = { .ctx = ctx, .seen = seen };
            vlog_visit(body, elab_find_ns_ref_cb, &nc);
         }
      }
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK) {
         elab_fold_ns_in_block(s, ctx, seen, bodies);
         continue;
      }
      else if (tree_kind(s) != T_VERILOG)
         continue;

      vlog_node_t init = tree_vlog(s);
      if (!elab_is_scope_init(init))
         continue;

      ident_t ns_name = ident_new(istr(vlog_ident(vlog_stmt(init, 0))) + 8);
      elab_try_fold_ns(ns_name, ctx, seen);
   }
}

static void elab_fold_ns_hrefs(const elab_ctx_t *ctx)
{
   // Compilation-unit namespaces ($unit) are frozen library units, so a
   // namespace with hierarchical references inside a class method or
   // subroutine is copied, rewritten against the elaborated design, and
   // attached to the T_ELAB unit for lowering and visibility planning.
   hset_t *seen = hset_new(16);
   hset_t *bodies = hset_new(32);
   elab_fold_ns_in_block(ctx->out, ctx, seen, bodies);
   hset_free(bodies);
   hset_free(seen);
}

static void elab_root_cb(void *arg)
{
   elab_ctx_t *ctx = arg;

   elab_set_design_precision(ctx);

   for (int i = 0; i < ctx->nroots; i++) {
      tree_t vhdl = tree_from_object(ctx->roots[i]);
      if (vhdl != NULL)
         elab_vhdl_root(vhdl, ctx);

      vlog_node_t vlog = vlog_from_object(ctx->roots[i]);
      if (vlog != NULL)
         elab_verilog_root(vlog, ctx);
   }

   elab_iface_conns(ctx);

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(ctx->modcache, &it, &key, &value); )
      elab_fold_hrefs(value, ctx);

   for (int i = 0; i < ctx->gen_bodies->count; i++) {
      const elab_gen_body_t *gb = &(ctx->gen_bodies->items[i]);
      elab_href_ctx_t hctx = {
         .where   = gb->where,
         .parents = ctx->block_parents,
         .iface_first  = ctx->iface_first,
         .iface_values = ctx->iface_values,
         .root    = gb->body,
      };
      vlog_rewrite(gb->body, elab_rewrite_hier_ref_pre_cb,
                   elab_rewrite_hier_ref_cb, &hctx);
      vlog_fold(gb->body, ctx->mir, ctx->jit);

      // The instances below the block are elaborated from the original
      hctx.root = gb->block;
      vlog_rewrite(gb->block, elab_rewrite_hier_ref_pre_cb,
                   elab_rewrite_hier_ref_cb, &hctx);
   }

   elab_fold_port_maps(ctx->out, ctx);

   elab_fold_ns_hrefs(ctx);
}

static int elab_compar_modcache(const void *a, const void *b)
{
   const mod_cache_t *mc_a = a, *mc_b = b;

   if (mc_b->count < mc_a->count)
      return -1;
   else if (mc_b->count > mc_a->count)
      return 1;
   else
      return 0;
}

static void elab_print_stats(const elab_ctx_t *ctx)
{
   const unsigned count = hash_members(ctx->modcache);
   mod_cache_t *sorted LOCAL = xmalloc_array(count, sizeof(mod_cache_t));

   int pos = 0;
   const void *key;
   mod_cache_t *mc;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(ctx->modcache, &it, &key, (void *)&mc); )
      sorted[pos++] = *mc;
   assert(pos == count);

   qsort(sorted, count, sizeof(mod_cache_t), elab_compar_modcache);

   nvc_printf("\n$bold$%-50s %10s %10s$$\n", "Design Unit", "Instances",
              "Unique");

   for (int i = 0; i < count; i++) {
      ident_t name = NULL;

      tree_t vhdl = tree_from_object(sorted[i].object);
      if (vhdl != NULL)
         name = tree_ident(vhdl);

      vlog_node_t vlog = vlog_from_object(sorted[i].object);
      if (vlog != NULL)
         name = vlog_ident(vlog);

      printf("%-50s %10d %10d\n", istr(name), sorted[i].count,
             sorted[i].unique);
   }

   const elab_stats_t *st = ctx->stats;
   if (st->vlog_scopes + st->gen_scopes > 0) {
      printf("\nVerilog instance scopes  %u\n", st->vlog_scopes);
      printf("Generate block scopes    %u\n", st->gen_scopes);
      printf("Generate block bodies    %u\n", st->gen_bodies);
      printf("For-generate loops       %u copied, %u shared\n",
             st->for_copy, st->for_shared);
   }

   printf("\n");
}

typedef struct {
   tree_t      owner;
   const void *decl;
   uint32_t    bit;
} elab_alias_key_t;

typedef struct {
   elab_alias_key_t *keys;
   uint32_t         *parent;
   uint8_t          *rank;
   uint32_t         *ht;
   uint32_t          ht_mask;
   uint32_t          count;
   uint32_t          cap;
} elab_alias_uf_t;

static void elab_alias_uf_free(elab_alias_uf_t *uf)
{
   free(uf->keys);
   free(uf->parent);
   free(uf->rank);
   free(uf->ht);
}

static uint32_t elab_alias_uf_find(elab_alias_uf_t *uf, uint32_t x)
{
   while (uf->parent[x] != x) {
      uf->parent[x] = uf->parent[uf->parent[x]];
      x = uf->parent[x];
   }
   return x;
}

static inline uint32_t elab_alias_key_hash(elab_alias_key_t k)
{
   uint64_t h = ((uint64_t)(uintptr_t)k.owner * 0x9e3779b97f4a7c15ULL)
                ^ ((uint64_t)(uintptr_t)k.decl * 0xbf58476d1ce4e5b9ULL)
                ^ ((uint64_t)k.bit * 0x94d049bb133111ebULL);
   h ^= h >> 30;
   h *= 0xbf58476d1ce4e5b9ULL;
   h ^= h >> 27;
   return (uint32_t)h;
}

static void elab_alias_uf_rehash(elab_alias_uf_t *uf, uint32_t new_cap)
{
   uint32_t ht_sz = 32;
   while (ht_sz < 2 * new_cap)
      ht_sz <<= 1;

   uint32_t *nht = xcalloc_array(ht_sz, sizeof(uint32_t));
   const uint32_t mask = ht_sz - 1;
   for (uint32_t i = 0; i < uf->count; i++) {
      uint32_t h = elab_alias_key_hash(uf->keys[i]) & mask;
      while (nht[h] != 0)
         h = (h + 1) & mask;
      nht[h] = i + 1;
   }
   free(uf->ht);
   uf->ht = nht;
   uf->ht_mask = mask;
}

static uint32_t elab_alias_uf_get(elab_alias_uf_t *uf, elab_alias_key_t k)
{
   if (uf->ht == NULL || uf->count + 1 >= uf->cap) {
      const uint32_t ncap = uf->cap == 0 ? 64 : uf->cap * 2;
      uf->keys   = xrealloc_array(uf->keys, ncap, sizeof(elab_alias_key_t));
      uf->parent = xrealloc_array(uf->parent, ncap, sizeof(uint32_t));
      uf->rank   = xrealloc_array(uf->rank, ncap, sizeof(uint8_t));
      uf->cap    = ncap;
      elab_alias_uf_rehash(uf, ncap);
   }

   uint32_t h = elab_alias_key_hash(k) & uf->ht_mask;
   while (uf->ht[h] != 0) {
      const uint32_t id = uf->ht[h] - 1;
      if (uf->keys[id].owner == k.owner && uf->keys[id].decl == k.decl
          && uf->keys[id].bit == k.bit)
         return id;
      h = (h + 1) & uf->ht_mask;
   }

   const uint32_t id = uf->count++;
   uf->keys[id]   = k;
   uf->parent[id] = id;
   uf->rank[id]   = 0;
   uf->ht[h]      = id + 1;
   return id;
}

static bool elab_alias_uf_union(elab_alias_uf_t *uf,
                                elab_alias_key_t a, elab_alias_key_t b)
{
   const uint32_t na = elab_alias_uf_get(uf, a);
   const uint32_t nb = elab_alias_uf_get(uf, b);
   const uint32_t ra = elab_alias_uf_find(uf, na);
   const uint32_t rb = elab_alias_uf_find(uf, nb);
   if (ra == rb)
      return false;

   if (uf->rank[ra] < uf->rank[rb])
      uf->parent[ra] = rb;
   else {
      uf->parent[rb] = ra;
      if (uf->rank[ra] == uf->rank[rb])
         uf->rank[ra]++;
   }
   return true;
}

static vlog_node_t elab_block_vlog_body(tree_t b)
{
   if (tree_decls(b) == 0)
      return NULL;
   tree_t hier = tree_decl(b, 0);
   if (tree_kind(hier) != T_HIER || tree_subkind(hier) != T_VERILOG
       || !tree_has_ref(hier))
      return NULL;
   tree_t wrap = tree_ref(hier);
   if (tree_kind(wrap) != T_VERILOG)
      return NULL;
   vlog_node_t body = tree_vlog(wrap);
   const vlog_kind_t k = vlog_kind(body);
   if (k == V_INST_BODY || k == V_GEN_BLOCK || k == V_MODULE)
      return body;
   return NULL;
}

static bool elab_has_any_vlog_alias(tree_t b)
{
   vlog_node_t body = elab_block_vlog_body(b);
   if (body != NULL) {
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (vlog_kind(s) == V_GATE_INST && vlog_subkind(s) == V_GATE_ALIAS)
            return true;
      }
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK && elab_has_any_vlog_alias(s))
         return true;
   }
   return false;
}

typedef A(tree_t) elab_block_list_t;

static void elab_collect_blocks(tree_t b, tree_t parent, hash_t *parent_map,
                                elab_block_list_t *blocks)
{
   if (parent != NULL)
      hash_put(parent_map, b, parent);
   APUSH(*blocks, b);

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         elab_collect_blocks(s, b, parent_map, blocks);
   }
}

static tree_t elab_vlog_decl_owner(hash_t *parent_map, tree_t cur_block,
                                   vlog_node_t decl)
{
   for (tree_t tb = cur_block; tb != NULL; tb = hash_get(parent_map, tb)) {
      vlog_node_t body = elab_block_vlog_body(tb);
      if (body == NULL)
         break;
      const int ndecls = vlog_decls(body);
      for (int i = 0; i < ndecls; i++) {
         if (vlog_decl(body, i) == decl)
            return tb;
      }
   }
   return cur_block;
}

static bool elab_eval_vlog_int(hash_t *parent_map, tree_t cur_block,
                               vlog_node_t v, int64_t *out)
{
   if (vlog_get_const(v, out))
      return true;

   switch (vlog_kind(v)) {
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         if (vlog_kind(d) == V_GENVAR_DECL) {
            for (tree_t tb = cur_block; tb != NULL;
                 tb = hash_get(parent_map, tb)) {
               vlog_node_t body = elab_block_vlog_body(tb);
               if (body == NULL)
                  break;
               if (vlog_kind(body) == V_INST_BODY
                   && (vlog_flags(body) & VLOG_F_GEN_SHARED)
                   && tree_genmaps(tb) == 1) {
                  const int nd = vlog_decls(body);
                  if (nd > 0 && vlog_decl(body, nd - 1) == d) {
                     *out = tree_ival(tree_value(tree_genmap(tb, 0)));
                     return true;
                  }
               }
            }
         }
      }
      return false;
   case V_UNARY:
      {
         int64_t a;
         if (!elab_eval_vlog_int(parent_map, cur_block, vlog_value(v), &a))
            return false;
         if (vlog_subkind(v) == V_UNARY_NEG) {
            *out = -a;
            return true;
         }
         return false;
      }
   case V_BINARY:
      {
         int64_t a, b;
         if (!elab_eval_vlog_int(parent_map, cur_block, vlog_left(v), &a)
             || !elab_eval_vlog_int(parent_map, cur_block, vlog_right(v), &b))
            return false;
         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:  *out = a + b; return true;
         case V_BINARY_MINUS: *out = a - b; return true;
         case V_BINARY_TIMES: *out = a * b; return true;
         default: return false;
         }
      }
   default:
      return false;
   }
}

static bool elab_vlog_net_bounds(vlog_node_t d, int64_t *left, int64_t *right,
                                 uint32_t *width)
{
   if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
      d = vlog_ref(d);
   if (vlog_kind(d) != V_NET_DECL)
      return false;
   if (vlog_ranges(d) > 0)
      return false;   // Unpacked net array

   vlog_node_t dt = vlog_type(d);
   if (vlog_ranges(dt) == 0) {
      *left = 0;
      *right = 0;
      *width = 1;
      return true;
   }
   if (vlog_ranges(dt) != 1)
      return false;

   vlog_node_t r = vlog_range(dt, 0);
   int64_t l, ri;
   if (!vlog_get_const(vlog_left(r), &l) || !vlog_get_const(vlog_right(r), &ri))
      return false;

   const int64_t w = (l >= ri ? l - ri : ri - l) + 1;
   if (w <= 0 || w > 4096)
      return false;

   *left = l;
   *right = ri;
   *width = (uint32_t)w;
   return true;
}

typedef A(elab_alias_key_t) elab_alias_bits_t;

static bool elab_vlog_expr_bits(hash_t *parent_map, tree_t cur_block,
                                vlog_node_t expr, elab_alias_bits_t *out)
{
   switch (vlog_kind(expr)) {
   case V_REF:
      {
         if (!vlog_has_ref(expr))
            return false;
         vlog_node_t d = vlog_ref(expr);
         if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
            d = vlog_ref(d);
         int64_t left, right;
         uint32_t w;
         if (!elab_vlog_net_bounds(d, &left, &right, &w))
            return false;
         tree_t owner = elab_vlog_decl_owner(parent_map, cur_block, d);
         // Emit bits in MSB-to-LSB order (normalized 0 = LSB, w-1 = MSB)
         for (uint32_t k = 0; k < w; k++) {
            const elab_alias_key_t key = { owner, d, w - 1 - k };
            APUSH(*out, key);
         }
         return true;
      }
   case V_BIT_SELECT:
      {
         if (vlog_params(expr) != 1)
            return false;
         vlog_node_t base = vlog_value(expr);
         if (vlog_kind(base) != V_REF || !vlog_has_ref(base))
            return false;
         vlog_node_t d = vlog_ref(base);
         if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
            d = vlog_ref(d);
         int64_t left, right, idx;
         uint32_t w;
         if (!elab_vlog_net_bounds(d, &left, &right, &w))
            return false;
         if (!elab_eval_vlog_int(parent_map, cur_block, vlog_param(expr, 0), &idx))
            return false;
         const int64_t off = left >= right ? (idx - right) : (right - idx);
         if (off < 0 || off >= (int64_t)w)
            return false;
         tree_t owner = elab_vlog_decl_owner(parent_map, cur_block, d);
         const elab_alias_key_t key = { owner, d, (uint32_t)off };
         APUSH(*out, key);
         return true;
      }
   case V_PART_SELECT:
      {
         vlog_node_t base = vlog_value(expr);
         if (vlog_kind(base) != V_REF || !vlog_has_ref(base))
            return false;
         vlog_node_t d = vlog_ref(base);
         if (vlog_kind(d) == V_PORT_DECL && vlog_has_ref(d))
            d = vlog_ref(d);
         int64_t left, right, pl, pr;
         uint32_t w;
         if (!elab_vlog_net_bounds(d, &left, &right, &w))
            return false;
         if (!elab_eval_vlog_int(parent_map, cur_block, vlog_left(expr), &pl)
             || !elab_eval_vlog_int(parent_map, cur_block, vlog_right(expr), &pr))
            return false;

         int64_t msb_idx, lsb_idx;
         switch (vlog_subkind(expr)) {
         case V_RANGE_CONST:
            msb_idx = pl;
            lsb_idx = pr;
            break;
         case V_RANGE_POS:
            if (pr <= 0) return false;
            if (left >= right) { msb_idx = pl + pr - 1; lsb_idx = pl; }
            else               { msb_idx = pl; lsb_idx = pl + pr - 1; }
            break;
         case V_RANGE_NEG:
            if (pr <= 0) return false;
            if (left >= right) { msb_idx = pl; lsb_idx = pl - pr + 1; }
            else               { msb_idx = pl - pr + 1; lsb_idx = pl; }
            break;
         default:
            return false;
         }

         const int64_t off_msb = left >= right ? (msb_idx - right) : (right - msb_idx);
         const int64_t off_lsb = left >= right ? (lsb_idx - right) : (right - lsb_idx);
         if (off_msb < 0 || off_msb >= (int64_t)w
             || off_lsb < 0 || off_lsb >= (int64_t)w || off_msb < off_lsb)
            return false;

         tree_t owner = elab_vlog_decl_owner(parent_map, cur_block, d);
         for (int64_t b = off_msb; b >= off_lsb; b--) {
            const elab_alias_key_t key = { owner, d, (uint32_t)b };
            APUSH(*out, key);
         }
         return true;
      }
   case V_CONCAT:
      {
         const int n = vlog_params(expr);
         for (int i = 0; i < n; i++) {
            if (!elab_vlog_expr_bits(parent_map, cur_block,
                                     vlog_param(expr, i), out))
               return false;
         }
         return true;
      }
   default:
      return false;
   }
}

static bool elab_vhdl_expr_bits(tree_t expr, elab_alias_bits_t *out)
{
   while (tree_kind(expr) == T_CONV_FUNC)
      expr = tree_value(expr);

   switch (tree_kind(expr)) {
   case T_REF:
      {
         tree_t d = tree_ref(expr);
         if (tree_kind(d) != T_SIGNAL_DECL && tree_kind(d) != T_PORT_DECL)
            return false;
         type_t t = tree_type(d);
         if (type_is_scalar(t)) {
            const elab_alias_key_t key = { NULL, d, 0 };
            APUSH(*out, key);
            return true;
         }
         if (type_is_array(t) && dimension_of(t) == 1) {
            int64_t len;
            if (!folded_length(range_of(t, 0), &len) || len <= 0 || len > 4096)
               return false;
            for (int64_t k = 0; k < len; k++) {
               const elab_alias_key_t key = { NULL, d, (uint32_t)k };
               APUSH(*out, key);
            }
            return true;
         }
         return false;
      }
   case T_ARRAY_REF:
      {
         tree_t base = tree_value(expr);
         if (tree_kind(base) != T_REF || tree_params(expr) != 1)
            return false;
         tree_t d = tree_ref(base);
         if (tree_kind(d) != T_SIGNAL_DECL && tree_kind(d) != T_PORT_DECL)
            return false;
         type_t t = tree_type(d);
         if (!type_is_array(t) || dimension_of(t) != 1)
            return false;
         tree_t r = range_of(t, 0);
         int64_t l, ri, idx;
         if (!folded_int(tree_left(r), &l) || !folded_int(tree_right(r), &ri)
             || !folded_int(tree_value(tree_param(expr, 0)), &idx))
            return false;
         const int64_t off = tree_subkind(r) == RANGE_TO ? (idx - l) : (l - idx);
         const int64_t len = (tree_subkind(r) == RANGE_TO ? (ri - l) : (l - ri)) + 1;
         if (off < 0 || off >= len)
            return false;
         const elab_alias_key_t key = { NULL, d, (uint32_t)off };
         APUSH(*out, key);
         return true;
      }
   case T_ARRAY_SLICE:
      {
         tree_t base = tree_value(expr);
         if (tree_kind(base) != T_REF)
            return false;
         tree_t d = tree_ref(base);
         if (tree_kind(d) != T_SIGNAL_DECL && tree_kind(d) != T_PORT_DECL)
            return false;
         type_t t = tree_type(d);
         if (!type_is_array(t) || dimension_of(t) != 1)
            return false;
         tree_t r = range_of(t, 0);
         tree_t sr = tree_range(expr, 0);
         int64_t l, ri, sl, sri;
         if (!folded_int(tree_left(r), &l) || !folded_int(tree_right(r), &ri)
             || !folded_int(tree_left(sr), &sl) || !folded_int(tree_right(sr), &sri))
            return false;
         const int64_t len = (tree_subkind(r) == RANGE_TO ? (ri - l) : (l - ri)) + 1;
         const int64_t slen = (tree_subkind(sr) == RANGE_TO ? (sri - sl) : (sl - sri)) + 1;
         if (slen <= 0 || slen > 4096)
            return false;
         const int64_t step = tree_subkind(sr) == RANGE_TO ? 1 : -1;
         for (int64_t k = 0; k < slen; k++) {
            const int64_t idx = sl + k * step;
            const int64_t off = tree_subkind(r) == RANGE_TO ? (idx - l) : (l - idx);
            if (off < 0 || off >= len)
               return false;
            const elab_alias_key_t key = { NULL, d, (uint32_t)off };
            APUSH(*out, key);
         }
         return true;
      }
   default:
      return false;
   }
}

static bool elab_vhdl_decl_bits(tree_t d, elab_alias_bits_t *out)
{
   type_t t = tree_type(d);
   if (type_is_scalar(t)) {
      const elab_alias_key_t key = { NULL, d, 0 };
      APUSH(*out, key);
      return true;
   }
   if (type_is_array(t) && dimension_of(t) == 1) {
      int64_t len;
      if (!folded_length(range_of(t, 0), &len) || len <= 0 || len > 4096)
         return false;
      for (int64_t k = 0; k < len; k++) {
         const elab_alias_key_t key = { NULL, d, (uint32_t)k };
         APUSH(*out, key);
      }
      return true;
   }
   return false;
}

static void elab_check_net_aliases(tree_t top)
{
   if (tree_stmts(top) == 0)
      return;

   tree_t root = tree_stmt(top, 0);
   if (tree_kind(root) != T_BLOCK || !elab_has_any_vlog_alias(root))
      return;

   hash_t *parent_map = hash_new(64);
   elab_block_list_t blocks = AINIT;
   elab_collect_blocks(root, NULL, parent_map, &blocks);

   elab_alias_uf_t uf = {};
   elab_alias_bits_t ba = AINIT, bb = AINIT;

   // Pass 1: union all inout port connections (VHDL->VHDL, VHDL->Verilog,
   // and Verilog->Verilog) as legal port connections.
   for (unsigned bi = 0; bi < blocks.count; bi++) {
      tree_t b = blocks.items[bi];
      vlog_node_t body = elab_block_vlog_body(b);

      if (body == NULL) {
         const int nparams = tree_params(b);
         const int nports = tree_ports(b);
         for (int i = 0; i < nparams && i < nports; i++) {
            tree_t port = tree_port(b, i);
            if (tree_subkind(port) != PORT_INOUT)
               continue;
            tree_t val = tree_value(tree_param(b, i));
            if (tree_kind(val) == T_OPEN)
               continue;
            ba.count = 0;
            bb.count = 0;
            if (elab_vhdl_decl_bits(port, &ba)
                && elab_vhdl_expr_bits(val, &bb)
                && ba.count == bb.count) {
               for (unsigned k = 0; k < ba.count; k++)
                  elab_alias_uf_union(&uf, ba.items[k], bb.items[k]);
            }
         }
         continue;
      }

      // Mixed VHDL->Verilog port maps (tree_params on Verilog block)
      if (vlog_kind(body) == V_INST_BODY) {
         const int vlog_nports = vlog_ports(body);
         const int vhdl_nparams = tree_params(b);
         for (int i = 0; i < vlog_nports && i < vhdl_nparams; i++) {
            tree_t val = tree_value(tree_param(b, i));
            if (tree_kind(val) == T_OPEN)
               continue;
            vlog_node_t pref = vlog_port(body, i);
            vlog_node_t port = vlog_ref(pref);
            if (vlog_kind(port) != V_PORT_DECL
                || vlog_subkind(port) != V_PORT_INOUT)
               continue;
            ba.count = 0;
            bb.count = 0;
            if (elab_vlog_expr_bits(parent_map, b, pref, &ba)
                && elab_vhdl_expr_bits(val, &bb)
                && ba.count == bb.count) {
               for (unsigned k = 0; k < ba.count; k++)
                  elab_alias_uf_union(&uf, ba.items[k], bb.items[k]);
            }
         }
      }

      // Verilog->Verilog V_PORT_MAPs
      tree_t parent_b = hash_get(parent_map, b);
      if (parent_b != NULL) {
         const int ndecls = tree_decls(b);
         for (int j = 1; j < ndecls; j++) {
            tree_t td = tree_decl(b, j);
            if (tree_kind(td) != T_VERILOG)
               continue;
            vlog_node_t pm = tree_vlog(td);
            if (vlog_kind(pm) != V_PORT_MAP || !vlog_has_ref(pm))
               continue;
            vlog_node_t port = vlog_ref(pm);
            if (vlog_kind(port) != V_PORT_DECL
                || vlog_subkind(port) != V_PORT_INOUT)
               continue;
            vlog_node_t pnet = vlog_has_ref(port) ? vlog_ref(port) : port;
            int64_t left, right;
            uint32_t pw;
            if (!elab_vlog_net_bounds(pnet, &left, &right, &pw))
               continue;
            ba.count = 0;
            for (uint32_t k = 0; k < pw; k++) {
               const elab_alias_key_t key = { b, pnet, pw - 1 - k };
               APUSH(ba, key);
            }
            bb.count = 0;
            if (elab_vlog_expr_bits(parent_map, parent_b, vlog_value(pm), &bb)
                && ba.count == bb.count) {
               for (unsigned k = 0; k < ba.count; k++)
                  elab_alias_uf_union(&uf, ba.items[k], bb.items[k]);
            }
         }
      }
   }

   // Pass 2: union port-expression jumpers (.A(w), .B(w)) — legal to collapse
   // to the same net per IEEE 1800-2017 23.2.2.1 / 23.3.3.
   for (unsigned bi = 0; bi < blocks.count; bi++) {
      tree_t b = blocks.items[bi];
      vlog_node_t body = elab_block_vlog_body(b);
      if (body == NULL)
         continue;
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (vlog_kind(s) != V_GATE_INST || vlog_subkind(s) != V_GATE_ALIAS
             || !vlog_has_ref(s))
            continue;
         ba.count = 0;
         bb.count = 0;
         if (elab_vlog_expr_bits(parent_map, b, vlog_target(s), &ba)
             && elab_vlog_expr_bits(parent_map, b, vlog_param(s, 0), &bb)
             && ba.count == bb.count) {
            for (unsigned k = 0; k < ba.count; k++)
               elab_alias_uf_union(&uf, ba.items[k], bb.items[k]);
         }
      }
   }

   // Pass 3: check explicit `alias` statements (IEEE 1800-2017 10.11) —
   // reject any static, partial, transitive, generate-block, or port-collapsed
   // self-alias at elaboration time (-e).
   for (unsigned bi = 0; bi < blocks.count; bi++) {
      tree_t b = blocks.items[bi];
      vlog_node_t body = elab_block_vlog_body(b);
      if (body == NULL)
         continue;
      const int nstmts = vlog_stmts(body);
      for (int i = 0; i < nstmts; i++) {
         vlog_node_t s = vlog_stmt(body, i);
         if (vlog_kind(s) != V_GATE_INST || vlog_subkind(s) != V_GATE_ALIAS
             || vlog_has_ref(s))
            continue;
         ba.count = 0;
         bb.count = 0;
         if (elab_vlog_expr_bits(parent_map, b, vlog_target(s), &ba)
             && elab_vlog_expr_bits(parent_map, b, vlog_param(s, 0), &bb)
             && ba.count == bb.count) {
            for (unsigned k = 0; k < ba.count; k++) {
               if (!elab_alias_uf_union(&uf, ba.items[k], bb.items[k])) {
                  const loc_t *loc = vlog_loc(s);
                  ACLEAR(ba);
                  ACLEAR(bb);
                  elab_alias_uf_free(&uf);
                  ACLEAR(blocks);
                  hash_free(parent_map);
                  fatal_at(loc, "net bit cannot be aliased to itself");
               }
            }
         }
      }
   }

   ACLEAR(ba);
   ACLEAR(bb);
   elab_alias_uf_free(&uf);
   ACLEAR(blocks);
   hash_free(parent_map);
}

static void elab_sparse_plan_free(void *arg)
{
   vlog_sparse_plan_free(arg);
}

tree_t elab(object_t **top, int ntop, jit_t *jit, unit_registry_t *ur,
            mir_context_t *mc, cover_data_t *cover, sdf_annot_t *sdf,
            rt_model_t *m)
{
   assert(ntop >= 1);

   make_new_arena();

   elab_nblack = 0;
   elab_vhdl_vlog = false;
   if (elab_black_seen != NULL) {
      hset_free(elab_black_seen);
      elab_black_seen = NULL;
   }


   if (elab_ic_types != NULL) {
      hash_free(elab_ic_types);
      elab_ic_types = NULL;
   }

   ident_t name = NULL;

   tree_t vhdl = tree_from_object(top[0]);
   if (vhdl != NULL)
      name = ident_prefix(tree_ident(vhdl), well_known(W_ELAB), '.');

   vlog_node_t vlog = vlog_from_object(top[0]);
   if (vlog != NULL)
      name = ident_prefix(vlog_ident(vlog), well_known(W_ELAB), '.');

   // A configuration is elaborated as the cells of its design statement
   vlog_node_t config = NULL;
   object_t **cells LOCAL = NULL;
   if (vlog != NULL && vlog_kind(vlog) == V_CONFIG) {
      config = vlog;

      const int ncells = vlog_params(config);
      if (ncells == 0)
         fatal("configuration %pQ has no design statement",
               vlog_ident2(config));

      cells = xmalloc_array(ncells, sizeof(object_t *));
      for (int i = 0; i < ncells; i++) {
         vlog_node_t d = vlog_param(config, i);
         const char *str = istr(vlog_ident(d)), *dot = strchr(str, '.');

         lib_t lib = elab_vlog_mod_lib(config, lib_work());
         if (dot != NULL) {
            char *libname LOCAL = xstrndup(str, dot - str);
            if (ident_casecmp(ident_new(libname), ident_new("work")))
               lib = lib_work();
            else if ((lib = lib_find(ident_new(libname))) == NULL)
               fatal("library %s not found", libname);
            str = dot + 1;
         }

         LOCAL_TEXT_BUF tb = tb_new();
         tb_cat(tb, str);
         tb_upcase(tb);

         ident_t qual = ident_prefix(lib_name(lib), ident_new(tb_get(tb)), '.');
         if ((cells[i] = lib_get_generic(lib, qual, NULL)) == NULL)
            fatal("cannot find unit %pI in library %pI", qual, lib_name(lib));
      }

      top = cells;
      ntop = ncells;
   }

   if (vhdl == NULL && vlog == NULL)
      fatal("top level is not a VHDL design unit or Verilog module");

   bool has_vlog_root = false;
   bool all_vlog_roots = (ntop > 0);
   for (int i = 0; i < ntop; i++) {
      if (vlog_from_object(top[i]) != NULL)
         has_vlog_root = true;
      else
         all_vlog_roots = false;
   }

   mir_context_t *elab_mc = mc;
   unit_registry_t *elab_ur = ur;
   jit_t *elab_jit = jit;
   rt_model_t *elab_m = m;
   if (has_vlog_root) {
      elab_mc  = mir_context_new();
      elab_ur  = unit_registry_new(elab_mc);
      elab_jit = jit_new(elab_ur, elab_mc);
      elab_m   = model_new(elab_jit, cover);
   }

   vlog_set_fold_context(elab_mc, elab_jit);

   tree_t e = tree_new(T_ELAB);
   tree_set_ident(e, name);
   tree_set_loc(e, &(top[0]->loc));

   lib_t work = lib_work();
   vlog_load_binds(work, top, ntop);

   lib_t top_lib = work;
   if (config != NULL && ntop > 0) {
      vlog_node_t tv = vlog_from_object(top[0]);
      if (tv != NULL)
         top_lib = elab_vlog_mod_lib(tv, work);
   }

   unsigned nshims = 0;
   elab_stats_t stats = {};
   iface_conn_list_t iface_conns = AINIT;
   gen_body_list_t gen_bodies = AINIT;

   elab_ctx_t ctx = {
      .out       = e,
      .roots     = top,
      .nroots    = ntop,
      .cover     = cover,
      .library   = top_lib,
      .jit       = elab_jit,
      .sdf       = sdf,
      .registry  = elab_ur,
      .mir       = elab_mc,
      .modcache  = hash_new(16),
      .gencache  = ghash_new(16, elab_hash_gen_key, elab_cmp_gen_key),
      .gencheck  = hash_new(16),
      .genids    = hash_new(16),
      .mracache  = hash_new(16),
      .vucache   = hash_new(16),
      .iface_conns = &iface_conns,
      .gen_bodies = &gen_bodies,
      .block_parents = hash_new(16),
      .iface_first = hash_new(16),
      .iface_units = hash_new(16),
      .iface_values = hset_new(16),
      .nshims    = &nshims,
      .stats     = &stats,
      .dotted    = lib_name(work),
      .config    = config,
      .model     = elab_m,
      .scope     = create_scope(elab_m, e, NULL),
      .pool      = pool_new(),
   };

   const bool preserve_stmts =
      cover_enabled(cover, COVER_MASK_STMT | COVER_MASK_BRANCH
                    | COVER_MASK_EXPRESSION | COVER_MASK_ASSERTION
                    | COVER_MASK_FUNCTIONAL);

   elab_sv_only_mode = all_vlog_roots && !elab_any_lib_has_vhdl_entity();
   vlog_lower_set_elab_only(has_vlog_root);
   vlog_lower_set_elaborating(true);
   vlog_fold_set_preserve_stmts(preserve_stmts);
   call_with_model(elab_m, elab_root_cb, &ctx);
   vlog_fold_set_preserve_stmts(false);
   vlog_lower_set_elaborating(false);
   vlog_lower_set_elab_only(false);
   elab_sv_only_mode = false;

   tree_set_ival(e, vlog_design_precision());

   lint_flush();

   if (opt_get_int(OPT_ELAB_STATS))
      elab_print_stats(&ctx);

   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        hash_iter(ctx.modcache, &it, &key, &value); ) {
      mod_cache_t *mc = value;
      ghash_free(mc->instances);
      if (mc->shared_instances != NULL)
         ghash_free(mc->shared_instances);
   }

   hash_free(ctx.modcache);
   ghash_free(ctx.gencache);
   hash_free(ctx.gencheck);
   hash_free(ctx.genids);
   hash_free(ctx.mracache);
   hash_free(ctx.vucache);
   ACLEAR(iface_conns);
   ACLEAR(gen_bodies);
   hash_free(ctx.block_parents);
   hash_free(ctx.iface_first);
   hash_free(ctx.iface_units);
   hset_free(ctx.iface_values);
   pool_free(ctx.pool);

   if (elab_path_seen != NULL) {
      hset_free(elab_path_seen);
      elab_path_seen = NULL;
   }
   if (elab_vhdl_path_mods != NULL) {
      hset_free(elab_vhdl_path_mods);
      elab_vhdl_path_mods = NULL;
   }
   if (elab_path_reach != NULL) {
      hash_free(elab_path_reach);
      elab_path_reach = NULL;
   }
   if (elab_path_levels != NULL) {
      hash_free(elab_path_levels);
      elab_path_levels = NULL;
   }
   if (sdf != NULL)
      sdf_annot_attach_late_blobs(sdf, ctx.out);

   if (elab_sdf_path_mods != NULL) {
      hset_free(elab_sdf_path_mods);
      elab_sdf_path_mods = NULL;
   }
   if (elab_sdf_net_mods != NULL) {
      hset_free(elab_sdf_net_mods);
      elab_sdf_net_mods = NULL;
   }
   if (elab_parent_inst_maps != NULL) {
      for (unsigned i = 0; i < elab_parent_inst_map_list.count; i++)
         hash_free(elab_parent_inst_map_list.items[i]);
      ACLEAR(elab_parent_inst_map_list);
      hash_free(elab_parent_inst_maps);
      elab_parent_inst_maps = NULL;
   }
   if (elab_sdf_queried != NULL) {
      hset_free(elab_sdf_queried);
      elab_sdf_queried = NULL;
   }
   if (elab_sdf_cache != NULL) {
      hash_free(elab_sdf_cache);
      elab_sdf_cache = NULL;
   }
   if (elab_mod_d0_cache != NULL) {
      hash_iter_t it = HASH_BEGIN;
      const void *key;
      void *val;
      while (hash_iter(elab_mod_d0_cache, &it, &key, &val))
         free(val);
      hash_free(elab_mod_d0_cache);
      elab_mod_d0_cache = NULL;
   }
   if (elab_skip_lower_cache != NULL) {
      hash_free(elab_skip_lower_cache);
      elab_skip_lower_cache = NULL;
   }

   if (error_count() > 0) {
      if (has_vlog_root) {
         model_free(elab_m);
         if (jit_free(elab_jit)) {
            unit_registry_free(elab_ur);
            mir_context_free(elab_mc);
         }
         vlog_lower_forget_context();
         vhdl_island_lower_forget();
         dpi_forget_design();
         vlog_set_fold_context(mc, jit);
      }
      return NULL;
   }

   if (opt_get_verbose(OPT_ELAB_VERBOSE, NULL))
      dump(e);

   if (cover_enabled(cover, COVER_MASK_STMT | COVER_MASK_BRANCH
                     | COVER_MASK_EXPRESSION))
      vlog_cover_design_units(e, cover);

   for (generic_list_t *it = generic_override; it != NULL; it = it->next)
      warnf("generic value for %pI not used", it->name);

   if (stats.missing_port_suppressed > 0)
      notef("suppressed %u additional missing port connection warnings "
            "(use --verbose to show all)", stats.missing_port_suppressed);

   const int vhdl_eng = opt_get_int(OPT_VHDL_ENGINE);
   const bool want_vhdl_core = opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER
      && opt_get_int(OPT_ISLAND_FAST)
      && cover == NULL
      && !opt_get_int(OPT_DEBUG_STMTS)
      && !access_is_full(NULL)
      && ((vhdl_eng == VHDL_ENGINE_CORE && stats.vhdl_procs > 0)
          || (vhdl_eng == VHDL_ENGINE_AUTO && stats.vhdl_procs >= 64))
      && vhdl_core_has_eligible_subtree(e);
   if (!want_vhdl_core)
      vhdl_core_reset_cache();

   if (!has_vlog_root && !want_vhdl_core) {
      ident_t b0_name = tree_ident(tree_stmt(e, 0));
      ident_t vu_name = ident_prefix(lib_name(ctx.library), b0_name, '.');
      unit_registry_flush(ur, vu_name);
   }

   const bool sv_auto = opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_AUTO
      && opt_get_int(OPT_RTL_ISLANDS) == RTL_ISLANDS_HIER;
   const bool need_sparse = has_vlog_root || stats.vlog_scopes > 0
      || stats.gen_bodies > 0;
   vlog_sparse_plan_t *elab_sparse = NULL;
   vlog_sparse_plan_t *saved_sparse = NULL;
   bool sparse_owned_by_mc = false;
   if (need_sparse && (sv_auto || !reheat_skip_elab_lower())) {
      elab_sparse = vlog_sparse_plan_build(e);
      saved_sparse = vlog_sparse_plan_set_current(elab_sparse);
      if (has_vlog_root && !reheat_skip_elab_lower() && mc != NULL) {
         mir_context_on_free(mc, elab_sparse_plan_free, elab_sparse);
         sparse_owned_by_mc = true;
      }
   }

   // --sv-engine=auto: the engine of each Verilog subtree is chosen once
   // the whole design is elaborated and kept in the design for a later run
   if (sv_auto)
      reheat_sv_auto(e, true);

   // A Verilog root or a VHDL root with Verilog scopes is flattened by
   // reheat_lower_at_elab (from elab() or nvc.c) after the temporary
   // elaboration context and arena are released, so do not call
   // svcore_prepare_design twice here; unit_test calls elab() directly.
   if (!reheat_skip_elab_lower() && !want_vhdl_core && !has_vlog_root
       && stats.vlog_scopes > 0 && opt_get_int(OPT_UNIT_TEST))
      svcore_prepare_design(e, mc, cover, true);

   if (elab_sparse != NULL && !sparse_owned_by_mc) {
      vlog_sparse_plan_set_current(saved_sparse);
      vlog_sparse_plan_free(elab_sparse);
   }

   elab_check_net_aliases(e);

   if (has_vlog_root) {
      model_finalize_net_aliases(elab_m, false);
      model_free(elab_m);
      if (jit_free(elab_jit)) {
         unit_registry_free(elab_ur);
         mir_context_free(elab_mc);
      }
      vlog_lower_forget_context();
      vhdl_island_lower_forget();
      dpi_forget_design();
      vlog_set_fold_context(mc, jit);

      freeze_global_arena();

      if (reheat_skip_elab_lower())
         reheat_mark_elab_deferred(true);
      else
         reheat_lower_at_elab(e, ur, mc, cover, m);
      return e;
   }

   elab_vhdl_vlog = (stats.vlog_scopes > 0 || stats.gen_bodies > 0);
   elab_vhdl_core = want_vhdl_core;
   freeze_global_arena();
   return e;
}
