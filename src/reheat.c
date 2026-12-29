//
//  Copyright (C) 2026  Nick Gasson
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
#include "common.h"
#include "cov/cov-api.h"
#include "hash.h"
#include "ident.h"
#include "lib.h"
#include "lower.h"
#include "mir/mir-leaf.h"
#include "mir/mir-persist.h"
#include "mir/mir-unit.h"
#include "object.h"
#include "option.h"
#include "phase.h"
#include "rt/model.h"
#include "svcore/core-ir.h"
#include "svcore/core-rt.h"
#include "svsim/svsim-auto.h"
#include "svsim/svsim-lower.h"
#include "svsim/svsim-plan.h"
#include "thread.h"
#include "tree.h"
#include "vcode.h"
#include "vlog/vlog-island.h"
#include "vlog/vlog-island-lower.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"
#include "vhdl/vhdl-island.h"
#include "vhdl/vhdl-island-lower.h"
#include "vhdl/vhdl-core-lower.h"
#include "vhdl/vhdl-phase.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef struct _reheat_ctx reheat_ctx_t;

typedef struct _reheat_ctx {
   const reheat_ctx_t *parent;
   rt_model_t         *model;
   mir_context_t      *mir;
   unit_registry_t    *registry;
   cover_data_t       *cover;
   lower_unit_t       *lowered;
   rt_scope_t         *scope;
   ident_t             dotted;
   ident_t             cloned;
   hset_t             *instances;
   hset_t             *lowered_blocks;
   bool                has_config;
   bool                in_core_cutout_walk;
   bool                in_vhdl_core;
} reheat_ctx_t;

static void reheat_inherit(reheat_ctx_t *ctx, const reheat_ctx_t *parent)
{
   ctx->parent    = parent;
   ctx->model     = parent->model;
   ctx->mir       = parent->mir;
   ctx->registry  = parent->registry;
   ctx->cover     = parent->cover;
   ctx->instances = parent->instances;
   ctx->lowered_blocks = parent->lowered_blocks;
   ctx->has_config = parent->has_config;
   ctx->in_vhdl_core = parent->in_vhdl_core;
}

static bool reheat_is_instantiable(object_t *obj)
{
   if (vlog_from_object(obj) != NULL)
      return true;

   tree_t t = tree_from_object(obj);
   return t != NULL && tree_kind(t) == T_ENTITY;
}

typedef struct {
   ident_t     path;
   lib_t       lib;
   vlog_node_t liblist;
} reheat_config_info_t;

static vlog_node_t reheat_config = NULL;   // Configuration of the design
static tree_t reheat_config_top = NULL;    // Design of reheat_config_paths
static hash_t *reheat_config_paths = NULL; // Body to reheat_config_info_t *

static lib_t reheat_body_lib(vlog_node_t body);

static ident_t reheat_find_inst_cell(vlog_node_t parent_body, ident_t inst_name)
{
   if (parent_body == NULL)
      return NULL;

   ident_t base_name = ident_until(inst_name, '[');
   const int nstmts = vlog_stmts(parent_body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(parent_body, i);
      if (vlog_kind(s) != V_INST_LIST)
         continue;
      const int ninsts = vlog_stmts(s);
      for (int j = 0; j < ninsts; j++) {
         ident_t iname = vlog_ident(vlog_stmt(s, j));
         if (iname == inst_name || iname == base_name)
            return vlog_ident(s);
      }
   }

   return NULL;
}

static void reheat_config_walk(tree_t b, ident_t parent_path,
                               vlog_node_t parent_body, lib_t parent_lib,
                               vlog_node_t parent_liblist)
{
   // The path, library, and active liblist of the instances of each body as
   // elab_config_bind forms them: the labels of the enclosing Verilog module
   // instances and generate blocks, which restart below VHDL
   tree_t hier = tree_decl(b, 0);
   ident_t path = NULL;
   vlog_node_t body = NULL;
   lib_t lib = parent_lib;
   vlog_node_t liblist = parent_liblist;

   if (tree_kind(hier) == T_HIER && tree_subkind(hier) == T_VERILOG
       && tree_has_ref(hier) && tree_kind(tree_ref(hier)) == T_VERILOG) {
      body = tree_vlog(tree_ref(hier));
      path = ident_prefix(parent_path, tree_ident(b), '.');

      const bool is_gen = (vlog_flags(body) & VLOG_F_GEN_BODY) != 0;
      if (!is_gen)
         lib = reheat_body_lib(body);

      if (parent_path == NULL)
         liblist = vlog_config_default_liblist(reheat_config);

      ident_t cell = NULL;
      if (!is_gen) {
         cell = reheat_find_inst_cell(parent_body, tree_ident(b));
         if (cell == NULL && vlog_has_ident2(body))
            cell = vlog_ident2(body);
      }
      ident_t bind_path = is_gen
         ? path
         : ident_prefix(parent_path, ident_until(tree_ident(b), '['), '.');
      liblist = vlog_config_effective_liblist(reheat_config, bind_path, cell,
                                              liblist);

      // A body is analysed for its first instance and shared only by
      // instances with the same active liblist and no instance clauses
      if (hash_get(reheat_config_paths, body) == NULL) {
         reheat_config_info_t *info = xmalloc(sizeof(reheat_config_info_t));
         info->path    = path;
         info->lib     = lib;
         info->liblist = liblist;
         hash_put(reheat_config_paths, body, info);
      }
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK && tree_decls(s) > 0)
         reheat_config_walk(s, path, body, lib, path != NULL ? liblist : NULL);
   }
}

static void reheat_config_find_paths(tree_t top)
{
   if (reheat_config_top == top)
      return;

   if (reheat_config_paths != NULL) {
      hash_iter_t it = HASH_BEGIN;
      const void *key;
      void *val;
      while (hash_iter(reheat_config_paths, &it, &key, &val))
         free(val);
      hash_free(reheat_config_paths);
   }
   reheat_config_paths = hash_new(64);
   reheat_config_top = top;

   const int ntops = tree_stmts(top);
   for (int i = 0; i < ntops; i++) {
      tree_t s = tree_stmt(top, i);
      if (tree_kind(s) == T_BLOCK && tree_decls(s) > 0)
         reheat_config_walk(s, NULL, NULL, lib_work(), NULL);
   }
}

static bool reheat_is_config(tree_t top)
{
   reheat_config = NULL;

   ident_t base = ident_runtil(tree_ident(top), '.');
   if (base == NULL)
      return false;

   ident_t libname = ident_until(base, '.');
   lib_t lib = libname != NULL ? lib_find(libname) : lib_work();
   if (lib == NULL)
      return false;

   object_t *obj = lib_get_generic(lib, base, NULL);
   vlog_node_t v = obj != NULL ? vlog_from_object(obj) : NULL;
   if (v == NULL || vlog_kind(v) != V_CONFIG)
      return false;

   reheat_config = v;
   reheat_config_find_paths(top);
   return true;
}

typedef struct {
   lib_t        lib;
   vlog_node_t  mod;
} reheat_cell_t;

// Looking a module up in the libraries opens a file in each library that
// does not have it, and the design analyses ask once for every instance
// again and again: remember the answers of this elaboration.  The thread
// caches are dropped when the generation changes (the libraries may
// change between two elaborations in one process).
static unsigned reheat_cell_gen = 1;
static __thread hash_t *reheat_cell_cache = NULL;
static __thread unsigned reheat_cell_cache_gen = 0;

static vlog_node_t reheat_find_cell_slow(ident_t cell, void *arg);

static vlog_node_t reheat_find_cell(ident_t cell, void *arg)
{
   const unsigned gen = relaxed_load(&reheat_cell_gen);
   if (reheat_cell_cache == NULL || reheat_cell_cache_gen != gen) {
      if (reheat_cell_cache != NULL) {
         hash_iter_t it = HASH_BEGIN;
         const void *key;
         void *val;
         while (hash_iter(reheat_cell_cache, &it, &key, &val))
            free(val);
         hash_free(reheat_cell_cache);
      }
      reheat_cell_cache = hash_new(256);
      reheat_cell_cache_gen = gen;
   }

   reheat_cell_t *e = hash_get(reheat_cell_cache, cell);
   if (e != NULL && e->lib == arg)
      return e->mod;

   vlog_node_t mod = reheat_find_cell_slow(cell, arg);
   if (e == NULL) {
      e = xmalloc(sizeof(reheat_cell_t));
      hash_put(reheat_cell_cache, cell, e);
   }
   e->lib = arg;
   e->mod = mod;
   return mod;
}

static vlog_node_t reheat_find_cell_slow(ident_t cell, void *arg)
{
   lib_t lib = arg;

   const char *str = istr(cell), *dot = strchr(str, '.');
   if (dot != NULL) {
      char *lname LOCAL = xstrndup(str, dot - str);
      ident_t lib_id = ident_new(lname);
      lib_t target_lib = ident_casecmp(lib_id, well_known(W_WORK))
         ? lib_work() : lib_find(lib_id);
      if (target_lib == NULL)
         return NULL;

      ident_t cname = ident_new(dot + 1);
      LOCAL_TEXT_BUF tb = tb_new();
      tb_cat(tb, dot + 1);
      tb_upcase(tb);

      ident_t qual = ident_prefix(lib_name(target_lib),
                                  ident_new(tb_get(tb)), '.');
      object_t *obj = lib_get_generic(target_lib, qual, NULL);
      vlog_node_t mod = obj != NULL ? vlog_from_object(obj) : NULL;
      return (mod != NULL && (vlog_kind(mod) == V_MODULE
                              || vlog_kind(mod) == V_PROGRAM
                              || vlog_kind(mod) == V_PRIMITIVE)
              && vlog_ident2(mod) == cname) ? mod : NULL;
   }

   LOCAL_TEXT_BUF tb = tb_new();
   tb_istr(tb, cell);
   tb_upcase(tb);

   ident_t unit = ident_new(tb_get(tb));
   object_t *obj = NULL;
   if (lib != NULL) {
      ident_t qual = ident_prefix(lib_name(lib), unit, '.');
      obj = lib_get_generic(lib, qual, NULL);
   }
   if (obj == NULL && reheat_config == NULL) {
      lib_t found = NULL;
      obj = lib_search_generic(unit, reheat_is_instantiable, &found);
   }

   // A primitive too, as elab_gen_find_mod finds when the design is
   // elaborated: its first terminal is its only output
   vlog_node_t mod = obj != NULL ? vlog_from_object(obj) : NULL;
   return (mod != NULL && (vlog_kind(mod) == V_MODULE
                           || vlog_kind(mod) == V_PROGRAM
                           || vlog_kind(mod) == V_PRIMITIVE)
           && vlog_ident2(mod) == cell) ? mod : NULL;
}

static vlog_node_t reheat_find_mod(vlog_node_t list, vlog_node_t inst,
                                   void *arg)
{
   return reheat_find_cell(vlog_ident(list), arg);
}

static vlog_node_t reheat_config_find_mod(vlog_node_t list, vlog_node_t inst,
                                          void *arg)
{
   // As elab_island_find_mod for a design elaborated through a
   // configuration, with the path of the first instance of the body
   assert(reheat_config != NULL);
   vlog_node_t body = vlog_island_find_body();
   reheat_config_info_t *info = body != NULL
      ? hash_get(reheat_config_paths, body) : NULL;
   return vlog_config_inst_mod(reheat_config, info != NULL ? body : NULL,
                               info != NULL ? info->path : NULL,
                               info != NULL ? info->liblist : NULL,
                               list, inst, reheat_find_cell,
                               info != NULL ? info->lib : arg);
}

static bool reheat_is_vhdl_shim(tree_t b)
{
   // A Verilog block containing a VHDL block is the generated shim for
   // a VHDL entity instantiated from Verilog
   return find_vhdl_shim_entity(b) != NULL;
}

static cover_obj_t reheat_cover_scope(cover_data_t *cover, ident_t dotted)
{
   // The root scope of the coverage instance made for the block, if any

   if (cover == NULL)
      return COVER_NULL_OBJ;

   cover_obj_t inst = cover_find(cover, dotted);
   if (cover_is_null(inst))
      return COVER_NULL_OBJ;

   return cover_get_obj(cover, inst, COV_ATTR_ROOT);
}

static lib_t reheat_body_lib(vlog_node_t body)
{
   ident_t libname = ident_until(vlog_ident(body), '.');
   lib_t lib = libname != NULL ? lib_find(libname) : NULL;
   return lib != NULL ? lib : lib_work();
}

static void reheat_set_find_mod(bool has_config, lib_t lib, vlog_node_t body)
{
   if (lib == NULL)
      vlog_island_set_find_mod(NULL, NULL);
   else if (has_config) {
      vlog_island_set_find_mod(reheat_config_find_mod, lib);
      vlog_island_set_find_body(body);
   }
   else
      vlog_island_set_find_mod(reheat_find_mod, lib);
}

static void reheat_lower_vlog_instance(const reheat_ctx_t *ctx,
                                       vlog_node_t body, ident_t parent_cloned,
                                       tree_t b, ident_t dotted)
{
   reheat_set_find_mod(ctx->has_config, reheat_body_lib(body), body);

   vlog_lower_instance(ctx->mir, body, parent_cloned, b, ctx->cover,
                       reheat_cover_scope(ctx->cover, dotted));

   reheat_set_find_mod(ctx->has_config, NULL, NULL);
}

static void reheat_lower_verilog(tree_t b, const reheat_ctx_t *parent,
                                 ident_t parent_cloned)
{
   // Every Verilog instance whose parents are also Verilog is lowered before
   // any code runs as the code which dispatches on the class of an object
   // needs all of the classes

   tree_t hier = tree_decl(b, 0);
   assert(tree_kind(hier) == T_HIER);

   if (tree_subkind(hier) != T_VERILOG || reheat_is_vhdl_shim(b))
      return;

   vlog_node_t body = tree_vlog(tree_ref(hier));

   if (svcore_is_region_root(b) || svcore_is_cutout_shell(b)) {
      core_region_t *vr = svcore_find_region_by_root(b);
      if (vr == NULL)
         vr = svcore_find_region_by_shell(b);
      const bool vr_fused = (vr != NULL && (vr->flags & CORE_REG_MIXED_FUSED));
      if (!vr_fused) {
         vlog_lower_block(parent->mir, parent_cloned, b);
         hset_insert(parent->lowered_blocks, b);
         if (svcore_is_cutout_shell(b) || svcore_region_has_cutouts(b)) {
            const int nstmts = tree_stmts(b);
            for (int i = 0; i < nstmts; i++) {
               tree_t s = tree_stmt(b, i);
               if (tree_kind(s) == T_BLOCK
                   && (svcore_is_cutout_shell(s) || svcore_is_cutout_root(s)))
                  reheat_lower_verilog(s, parent, tree_ident2(hier));
            }
         }
         return;
      }
   }

   if (!hset_contains(parent->instances, body)) {
      reheat_lower_vlog_instance(parent, body, parent_cloned, b,
                                 tree_ident(hier));
      hset_insert(parent->instances, body);
   }

   core_region_t *vm = svcore_find_region_member(b);
   const bool vm_fused = (vm != NULL && (vm->flags & CORE_REG_MIXED_FUSED));
   if (svcore_is_cutout_root(b) || vm_fused
       || !vlog_try_leaf_desc(parent->mir, parent_cloned, b))
      vlog_lower_block(parent->mir, parent_cloned, b);
   hset_insert(parent->lowered_blocks, b);

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         reheat_lower_verilog(s, parent, tree_ident2(hier));
   }
}

typedef struct {
   vlog_node_t        body;
   ident_t            parent_cloned;
   ident_t            dotted;
   tree_t             trans;
   lib_t              lib;
   cover_obj_t        cscope;
   vlog_inst_lower_t *lower;
   uint32_t           weight;
   unsigned           prep_worker;
   bool               is_gen;
   bool               needs_b;
} reheat_inst_t;

typedef struct {
   tree_t  b;
   ident_t parent_cloned;
   int     inst_idx;
} reheat_blk_t;

typedef struct {
   A(reheat_inst_t) insts;
   A(reheat_blk_t)  blocks;
   hset_t          *seen_bodies;
   cover_data_t    *cover;
} reheat_collect_t;

static void reheat_collect_verilog(tree_t b, ident_t parent_cloned,
                                   reheat_collect_t *col)
{
   tree_t hier = tree_decl(b, 0);
   assert(tree_kind(hier) == T_HIER);

   if (tree_subkind(hier) != T_VERILOG || reheat_is_vhdl_shim(b))
      return;

   vlog_node_t body = tree_vlog(tree_ref(hier));

   if (svcore_is_region_root(b) || svcore_is_cutout_shell(b)) {
      core_region_t *vr = svcore_find_region_by_root(b);
      if (vr == NULL)
         vr = svcore_find_region_by_shell(b);
      const bool vr_fused = (vr != NULL && (vr->flags & CORE_REG_MIXED_FUSED));
      if (!vr_fused) {
         reheat_blk_t blk = {
            .b             = b,
            .parent_cloned = parent_cloned,
            .inst_idx      = -1,
         };
         APUSH(col->blocks, blk);
         if (svcore_is_cutout_shell(b) || svcore_region_has_cutouts(b)) {
            const int nstmts = tree_stmts(b);
            for (int i = 0; i < nstmts; i++) {
               tree_t s = tree_stmt(b, i);
               if (tree_kind(s) == T_BLOCK
                   && (svcore_is_cutout_shell(s) || svcore_is_cutout_root(s)))
                  reheat_collect_verilog(s, tree_ident2(hier), col);
            }
         }
         return;
      }
   }

   int inst_idx = -1;
   if (!hset_contains(col->seen_bodies, body)) {
      hset_insert(col->seen_bodies, body);
      inst_idx = (int)col->insts.count;
      const ident_t dotted = tree_ident(hier);
      reheat_inst_t item = {
         .body          = body,
         .parent_cloned = parent_cloned,
         .dotted        = dotted,
         .trans         = b,
         .lib           = reheat_body_lib(body),
         .cscope        = reheat_cover_scope(col->cover, dotted),
         .weight        = (uint32_t)(vlog_stmts(body) + vlog_decls(body)),
         .is_gen        = !!(vlog_flags(body) & VLOG_F_GEN_BODY),
      };
      APUSH(col->insts, item);
   }

   reheat_blk_t blk = {
      .b             = b,
      .parent_cloned = parent_cloned,
      .inst_idx      = inst_idx,
   };
   APUSH(col->blocks, blk);

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         reheat_collect_verilog(s, tree_ident2(hier), col);
   }
}

typedef struct {
   mir_context_t *mc;
   cover_data_t  *cover;
   bool           has_config;
   reheat_inst_t *insts;
   unsigned       ninsts;
   unsigned      *work;
   unsigned       nwork;
   unsigned       next_a;
   unsigned       next_b;
   bool           need_b;
   bool          *worker_keep_arena;
   barrier_t     *bar1;
   barrier_t     *bar2;
   barrier_t     *bar3;
} reheat_par_state_t;

typedef struct {
   reheat_par_state_t *st;
   unsigned            id;
} reheat_worker_arg_t;

static reheat_inst_t *sort_insts_ctx = NULL;

static int reheat_lpt_cmp(const void *pa, const void *pb)
{
   const unsigned ia = *(const unsigned *)pa;
   const unsigned ib = *(const unsigned *)pb;
   const uint32_t wa = sort_insts_ctx[ia].weight;
   const uint32_t wb = sort_insts_ctx[ib].weight;
   if (wa != wb)
      return wa > wb ? -1 : 1;
   return ia < ib ? -1 : (ia > ib ? 1 : 0);
}

static void reheat_retained_arena_free(void *arg)
{
   object_arena_t *arena = arg;
   object_arena_discard(arena);
}

static void reheat_sparse_plan_free(void *arg)
{
   vlog_sparse_plan_t *p = arg;
   if (vlog_sparse_plan_current() == p)
      vlog_sparse_plan_set_current(NULL);
   vlog_sparse_plan_free(p);
}

static void reheat_par_run(reheat_par_state_t *st, unsigned id)
{
   if (id > 0)
      make_scratch_arena();

   for (;;) {
      const unsigned wi = atomic_fetch_add(&st->next_a, 1);
      if (wi >= st->nwork)
         break;

      reheat_inst_t *item = &st->insts[st->work[wi]];
      item->prep_worker = id;
      reheat_set_find_mod(st->has_config, item->lib, item->body);

      item->lower = vlog_lower_instance_prepare(
         st->mc, item->body, NULL, item->parent_cloned,
         item->trans, st->cover, item->cscope, false, true);

      if (vlog_lower_instance_needs_shared_resolve(item->lower)) {
         item->needs_b = true;
         atomic_store(&st->need_b, true);
      }
      else {
         vlog_island_lower_reset_thread_kept_arena();
         vlog_lower_instance_emit(item->lower);
         if (vlog_island_lower_thread_kept_arena())
            atomic_store(&st->worker_keep_arena[id], true);
      }

      reheat_set_find_mod(st->has_config, NULL, NULL);
   }

   barrier_wait(st->bar1);

   if (id == 0 && atomic_load(&st->need_b)) {
      for (unsigned i = 0; i < st->ninsts; i++) {
         if (st->insts[i].needs_b)
            vlog_lower_instance_resolve_shared(st->insts[i].lower);
      }
   }

   barrier_wait(st->bar2);

   if (atomic_load(&st->need_b)) {
      for (;;) {
         const unsigned wi = atomic_fetch_add(&st->next_b, 1);
         if (wi >= st->nwork)
            break;

         reheat_inst_t *item = &st->insts[st->work[wi]];
         if (!item->needs_b)
            continue;

         reheat_set_find_mod(st->has_config, item->lib, item->body);
         vlog_island_lower_reset_thread_kept_arena();
         vlog_lower_instance_emit(item->lower);
         if (vlog_island_lower_thread_kept_arena())
            atomic_store(&st->worker_keep_arena[item->prep_worker], true);
         reheat_set_find_mod(st->has_config, NULL, NULL);
      }
   }

   // Sub-pass B workers may still be reading AST copies allocated during
   // Sub-pass A in another worker's arena until all workers reach bar3.
   barrier_wait(st->bar3);

   if (id > 0) {
      reheat_set_find_mod(st->has_config, NULL, NULL);

      object_arena_t *arena = detach_global_arena();
      if (arena != NULL) {
         if (atomic_load(&st->worker_keep_arena[id]))
            mir_context_on_free(st->mc, reheat_retained_arena_free, arena);
         else
            object_arena_discard(arena);
      }

      vlog_number_thread_cleanup();
      object_thread_cleanup();
   }
}

static void *reheat_worker_entry(void *arg)
{
   reheat_worker_arg_t *wa = arg;
   reheat_par_run(wa->st, wa->id);

   // The cache of this thread goes with it
   if (reheat_cell_cache != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(reheat_cell_cache, &it, &key, &value); )
         free(value);
      hash_free(reheat_cell_cache);
      reheat_cell_cache = NULL;
   }

   return NULL;
}

static bool elab_skip_lower = false;
static bool elab_lower_deferred = false;

void reheat_set_skip_elab_lower(bool skip)
{
   elab_skip_lower = skip;
   if (!skip)
      return;
   elab_lower_deferred = false;
}

bool reheat_skip_elab_lower(void)
{
   return elab_skip_lower;
}

void reheat_mark_elab_deferred(bool deferred)
{
   elab_lower_deferred = deferred;
}

bool reheat_take_elab_deferred(void)
{
   const bool was = elab_lower_deferred;
   elab_lower_deferred = false;
   return was;
}

static bool reheat_force_serial_dumps(void)
{
   if (opt_get_int(OPT_DUMP_ISLANDS) || opt_get_str(OPT_LOWER_VERBOSE) != NULL)
      return true;

   const char *sv_stats = getenv("NVC_SVSIM_STATS");
   return sv_stats != NULL && *sv_stats != '\0' && *sv_stats != '0';
}

static void reheat_lower_verilog_all(tree_t top, int ntops,
                                     const reheat_ctx_t *ctx, int threads)
{
   if (threads <= 1 || reheat_force_serial_dumps()) {
      for (int i = 0; i < ntops; i++)
         reheat_lower_verilog(tree_stmt(top, i), ctx, NULL);
      return;
   }

   reheat_collect_t col = {
      .insts       = AINIT,
      .blocks      = AINIT,
      .seen_bodies = hset_new(64),
      .cover       = ctx->cover,
   };

   for (int i = 0; i < ntops; i++)
      reheat_collect_verilog(tree_stmt(top, i), NULL, &col);

   hset_free(col.seen_bodies);

   unsigned *work LOCAL = xmalloc_array(MAX(col.insts.count, 1u),
                                        sizeof(unsigned));
   unsigned nwork = 0;
   for (unsigned i = 0; i < col.insts.count; i++) {
      if (!col.insts.items[i].is_gen)
         work[nwork++] = i;
   }

   if (nwork < 2) {
      ACLEAR(col.insts);
      ACLEAR(col.blocks);
      for (int i = 0; i < ntops; i++)
         reheat_lower_verilog(tree_stmt(top, i), ctx, NULL);
      return;
   }

   // Phase 1 (serial): deterministic driver discovery, coverage bind, ifaces
   const bool cover_tags =
      cover_enabled(ctx->cover, COVER_MASK_STMT | COVER_MASK_BRANCH
                    | COVER_MASK_EXPRESSION | COVER_MASK_TOGGLE
                    | COVER_MASK_ASSERTION | COVER_MASK_FUNCTIONAL);
   for (unsigned i = 0; i < col.insts.count; i++) {
      reheat_inst_t *item = &col.insts.items[i];
      reheat_set_find_mod(ctx->has_config, item->lib, item->body);
      vlog_find_multi_driver_nets_body(ctx->mir, item->body);
      if (cover_tags && !cover_is_null(item->cscope))
         vlog_cover_bind(item->body, ctx->cover, item->cscope);
      if (vlog_flags(item->body) & VLOG_F_INTERFACE)
         vlog_note_iface_body(item->body);
      reheat_set_find_mod(ctx->has_config, NULL, NULL);
   }

   sort_insts_ctx = col.insts.items;
   qsort(work, nwork, sizeof(unsigned), reheat_lpt_cmp);
   sort_insts_ctx = NULL;

   // Phase 2 (parallel): prepare + emit non-generate instance bodies
   const unsigned nw = MIN((unsigned)threads, nwork);
   bool *worker_keep_arena LOCAL = xcalloc_array(nw, sizeof(bool));
   reheat_par_state_t st = {
      .mc                = ctx->mir,
      .cover             = ctx->cover,
      .has_config        = ctx->has_config,
      .insts             = col.insts.items,
      .ninsts            = col.insts.count,
      .work              = work,
      .nwork             = nwork,
      .worker_keep_arena = worker_keep_arena,
      .bar1              = barrier_new(nw),
      .bar2              = barrier_new(nw),
      .bar3              = barrier_new(nw),
   };

   nvc_thread_t **workers LOCAL = xcalloc_array(nw, sizeof(nvc_thread_t *));
   reheat_worker_arg_t *wargs LOCAL =
      xcalloc_array(nw, sizeof(reheat_worker_arg_t));

   for (unsigned id = 1; id < nw; id++) {
      wargs[id].st = &st;
      wargs[id].id = id;
      workers[id] = thread_create(reheat_worker_entry, &wargs[id],
                                  "vlog-lower-%u", id);
   }

   reheat_par_run(&st, 0);

   for (unsigned id = 1; id < nw; id++)
      thread_join(workers[id]);

   barrier_free(st.bar1);
   barrier_free(st.bar2);
   barrier_free(st.bar3);

   // Phase 3 (serial DFS): finish non-gen parents, lower gen bodies, lower blocks
   for (unsigned i = 0; i < col.blocks.count; i++) {
      const reheat_blk_t *blk = &col.blocks.items[i];
      if (blk->inst_idx >= 0) {
         reheat_inst_t *item = &col.insts.items[blk->inst_idx];
         if (item->is_gen)
            reheat_lower_vlog_instance(ctx, item->body, item->parent_cloned,
                                       item->trans, item->dotted);
         else
            vlog_lower_instance_finish(item->lower, item->parent_cloned);
         hset_insert(ctx->instances, item->body);
      }
      core_region_t *bvm = svcore_find_region_member(blk->b);
      const bool bvm_fused = (bvm != NULL && (bvm->flags & CORE_REG_MIXED_FUSED));
      if (svcore_is_region_root(blk->b) || svcore_is_cutout_shell(blk->b)
          || svcore_is_cutout_root(blk->b) || bvm_fused
          || !vlog_try_leaf_desc(ctx->mir, blk->parent_cloned, blk->b))
         vlog_lower_block(ctx->mir, blk->parent_cloned, blk->b);
      hset_insert(ctx->lowered_blocks, blk->b);
   }

   ACLEAR(col.insts);
   ACLEAR(col.blocks);
}

static lower_unit_t *reheat_make_vhdl_shim_lu(unit_registry_t *ur,
                                              mir_context_t *mc, tree_t b,
                                              ident_t cloned, ident_t dotted)
{
   mir_shape_t *shape = mir_get_shape(mc, cloned);
   if (shape == NULL)
      return NULL;

   const int nports = tree_ports(b);
   int *slots LOCAL = xmalloc_array(nports, sizeof(int));
   for (int i = 0; i < nports; i++) {
      slots[i] = mir_find_slot(shape, tree_ident(tree_port(b, i)));
      assert(slots[i] >= 0);
   }

   return lower_verilog_parent(ur, cloned, dotted, b, slots);
}

static void reheat_block(tree_t b, const reheat_ctx_t *parent)
{
   reheat_ctx_t ctx = {};
   reheat_inherit(&ctx, parent);

   tree_t hier = tree_decl(b, 0);
   assert(tree_kind(hier) == T_HIER);

   ctx.dotted = tree_ident(hier);
   ctx.cloned = tree_ident2(hier);

   bool vc_dual = false;
   core_region_t *vr_root = NULL;
   if (tree_subkind(hier) == T_VERILOG) {
      vr_root = svcore_find_region_by_root(b);
      const bool vr_fused = (vr_root != NULL
                             && (vr_root->flags & CORE_REG_MIXED_FUSED))
         || mir_contains_unit(ctx.mir, vhdl_core_find_helper_sym(ctx.dotted));
      core_region_t *vm = svcore_find_region_member(b);
      const bool vm_fused = (vm != NULL && (vm->flags & CORE_REG_MIXED_FUSED))
         || parent->in_vhdl_core;
      if (vr_fused || vm_fused)
         vc_dual = true;

      if (!hset_contains(ctx.lowered_blocks, b)) {
         vlog_node_t body = tree_vlog(tree_ref(hier));
         const bool have_inst = mir_contains_unit(ctx.mir, vlog_ident(body));
         const bool have_blk = mir_contains_unit(ctx.mir, ctx.dotted)
            || mir_has_leaf_desc(ctx.mir, ctx.dotted);

         if (!have_inst && !have_blk && !hset_contains(ctx.instances, body)) {
            if (vr_fused || vm_fused
                || (!svcore_is_region_root(b) && !svcore_is_cutout_shell(b))) {
               reheat_lower_vlog_instance(&ctx, body, parent->cloned, b,
                                          ctx.dotted);
               hset_insert(ctx.instances, body);
            }
         }
         else if (have_inst && !hset_contains(ctx.instances, body)) {
            // The analysis needs the direction of the ports of each child
            // instance, as when the instance was lowered
            reheat_set_find_mod(ctx.has_config, reheat_body_lib(body), body);
            vlog_lower_note_two_state(body, b);
            reheat_set_find_mod(ctx.has_config, NULL, NULL);
         }

         if (have_inst && ctx.cover != NULL
                  && cover_enabled(ctx.cover, COVER_MASK_STMT
                                   | COVER_MASK_BRANCH
                                   | COVER_MASK_EXPRESSION
                                   | COVER_MASK_TOGGLE
                                   | COVER_MASK_ASSERTION
                                   | COVER_MASK_FUNCTIONAL)
                  && !hset_contains(ctx.instances, body)) {
            vlog_cover_bind(body, ctx.cover,
                            reheat_cover_scope(ctx.cover, ctx.dotted));
            hset_insert(ctx.instances, body);
         }

         if (!have_blk) {
            if (reheat_is_vhdl_shim(b) || vr_fused || vm_fused
                || svcore_is_region_root(b)
                || svcore_is_cutout_shell(b) || svcore_is_cutout_root(b)
                || !vlog_try_leaf_desc(ctx.mir, parent->cloned, b))
               vlog_lower_block(ctx.mir, parent->cloned, b);
         }
         hset_insert(ctx.lowered_blocks, b);
      }

      if (reheat_is_vhdl_shim(b)) {
         // Recreate the placeholder unit which exposes the ports of the
         // shim to the VHDL entity
         ctx.lowered = reheat_make_vhdl_shim_lu(
            ctx.registry, ctx.mir, b, ctx.cloned, ctx.dotted);
         assert(ctx.lowered != NULL);
      }
   }
   else {
      cover_obj_t scope = reheat_cover_scope(ctx.cover, ctx.dotted);
      core_region_t *vc0 = svcore_find_region_member(b);
      const bool vc_root =
         (vc0 != NULL && (vc0->flags & CORE_REG_VHDL)
          && b == vc0->root_block)
         || mir_contains_unit(ctx.mir, vhdl_core_reg_helper_sym(ctx.dotted));
      vc_dual = parent->in_vhdl_core || vc_root
         || (vc0 != NULL && (vc0->flags & CORE_REG_VHDL));
      const bool persisted_unit = mir_contains_unit(ctx.mir, ctx.dotted);

      if (vc_dual) {
         if (persisted_unit)
            ctx.lowered = lower_instance_preserve(ctx.registry, parent->lowered,
                                                  ctx.cover, scope, b);
         else
            ctx.lowered = lower_instance(ctx.registry, parent->lowered,
                                         ctx.cover, scope, b);
      }
      else if ((mir_contains_unit(ctx.mir, vhdl_core_reg_helper_sym(ctx.dotted))
                || parent->in_core_cutout_walk)
               && persisted_unit)
         ctx.lowered = NULL;   // Persisted VHDL svcore region root/shell/cutout in .elab.mir
      else
         ctx.lowered = lower_instance(ctx.registry, parent->lowered, ctx.cover,
                                      scope, b);
   }

   ctx.in_vhdl_core = vc_dual;
   ctx.scope = create_scope(ctx.model, b, parent->scope);

   core_region_t *vcore = svcore_find_region_member(b);
   if (rt_svcore_is_root_scope(ctx.model, ctx.scope)) {
      svcore_note_region_root(b);
      if (vc_dual)
         ctx.in_core_cutout_walk = false;   // dual lowering: keep Mode B alive
      else if (!rt_svcore_scope_has_cutouts(ctx.model, ctx.scope))
         return;
      else
         ctx.in_core_cutout_walk = true;
   }
   else if (rt_svcore_is_shell_scope(ctx.model, ctx.scope)) {
      svcore_note_cutout_shell(b);
      ctx.in_core_cutout_walk = !vc_dual;
   }
   else {
      ctx.in_core_cutout_walk = false;
   }

   if (vc_dual && parent->in_vhdl_core
       && (rt_svcore_is_vhdl_cutout_name(ctx.model, istr(ctx.dotted))
           || mir_contains_unit(ctx.mir,
                                ident_sprintf("%s.$vhdl_island_comb_0",
                                              istr(ctx.dotted)))
           || mir_contains_unit(ctx.mir,
                                ident_sprintf("%s.$vhdl_island_ff_0_0",
                                              istr(ctx.dotted)))))
      svcore_note_cutout_shell(b);

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK) {
         if (ctx.in_core_cutout_walk) {
            tree_t ch = tree_decl(s, 0);
            ident_t cdotted = tree_ident(ch);
            if (!svcore_is_cutout_shell(s) && !svcore_is_cutout_root(s)
                && !mir_contains_unit(ctx.mir, cdotted)
                && !mir_has_leaf_desc(ctx.mir, cdotted))
               continue;
         }
         reheat_block(s, &ctx);
      }
   }

   if (ctx.lowered != NULL && ctx.scope != NULL && tree_subkind(hier) != T_VERILOG) {
      tree_t unit = tree_ref(hier);
      if (unit != NULL && (is_design_unit(unit)
                           || vhdl_island_gen_block_eligible(b))) {
         vcode_unit_t thunk = lower_vhdl_islands(ctx.registry, ctx.lowered,
                                                 ctx.cover, b);
         model_run_island_init(ctx.model, ctx.scope, thunk);
      }
      else if (!vhdl_island_can_inline_gen_block(b)) {
         vcode_unit_t thunk = lower_vhdl_ext_reads(ctx.registry, ctx.lowered, b);
         model_run_island_init(ctx.model, ctx.scope, thunk);
      }
   }

   if (vc_dual && !parent->in_vhdl_core && ctx.scope != NULL) {
      core_region_t *ar = vr_root != NULL ? vr_root : vcore;
      const unsigned nc = ar != NULL ? ar->cutouts.count : 0;
      const unsigned no = ar != NULL ? ar->vhdl_obs_procs.count : 0;
      tree_t *cuts = nc > 0 ? xmalloc_array(nc, sizeof(tree_t)) : NULL;
      tree_t *obs = no > 0 ? xmalloc_array(no, sizeof(tree_t)) : NULL;
      for (unsigned i = 0; i < nc; i++)
         cuts[i] = ar->cutouts.items[i].block;
      for (unsigned i = 0; i < no; i++)
         obs[i] = ar->vhdl_obs_procs.items[i];
      rt_svcore_attach_vhdl_mode_b(ctx.model, ctx.scope,
                                   istr(ctx.dotted), cuts, nc, obs, no);
      free(cuts);
      free(obs);
   }

}

// --sv-engine=auto: the engine of each Verilog subtree, decided once for
// the elaborated design TOP before any of it is lowered (KEEP: and marked
// in the design for a later run).  Returns whether svsim runs any of it.
bool reheat_sv_auto(tree_t top, bool keep)
{
   relaxed_add(&reheat_cell_gen, 1);

   if (opt_get_int(OPT_SV_ENGINE) != SV_ENGINE_AUTO
       || opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_HIER)
      return false;

   // The island analysis makes copies of generate statements: they are
   // not needed once the engines are chosen
   object_arena_t *saved_arena = detach_global_arena();
   make_scratch_arena();

   bool any;
   if (reheat_is_config(top))
      any = svsim_auto_decide(top, reheat_config_find_mod, lib_work(), keep);
   else
      any = svsim_auto_decide(top, reheat_find_mod, lib_work(), keep);

   if (!discard_global_arena_if_last())
      detach_global_arena();
   if (saved_arena != NULL)
      attach_global_arena(saved_arena);

   return any;
}

static void reheat_lower_eager(tree_t top, unit_registry_t *ur,
                               mir_context_t *mc, cover_data_t *cover,
                               rt_model_t *m, bool run_variant)
{
   relaxed_add(&reheat_cell_gen, 1);

   assert(tree_kind(top) == T_ELAB);

   vlog_set_design_precision(tree_ival(top));

   // Always lower canonical MIR at elaboration using default --access=auto
   // visibility, ignoring NVC_ACCESS environment overrides.  The variant
   // of a run is lowered with the visibility of that run.
   if (!run_variant)
      access_defer_env(true);
   // Keep the sparse plan alive for the lifetime of mc so deferred units
   // lowered during mir_persist_write or a chained -r run see the same plan.
   vlog_sparse_plan_t *cur_sparse = vlog_sparse_plan_current();
   if (cur_sparse == NULL || vlog_sparse_plan_top(cur_sparse) != top) {
      vlog_sparse_plan_t *elab_sparse = vlog_sparse_plan_build(top);
      vlog_sparse_plan_set_current(elab_sparse);
      mir_context_on_free(mc, reheat_sparse_plan_free, elab_sparse);
   }

   svsim_plan_t *saved_plan = svsim_plan_current();
   svsim_plan_t *elab_plan = NULL;
   if (!access_is_full(NULL)) {
      elab_plan = svsim_plan_build(top);
      svsim_plan_set_current(elab_plan);
   }
   else
      svsim_plan_set_current(NULL);

   rt_scope_t *root = create_scope(m, top, NULL);

   reheat_ctx_t ctx = {
      .model          = m,
      .scope          = root,
      .cover          = cover,
      .registry       = ur,
      .mir            = mc,
      .instances      = hset_new(16),
      .lowered_blocks = hset_new(16),
      .has_config     = reheat_is_config(top),
   };

   const int ntops = tree_stmts(top);
   vlog_cover_set_db(cover);
   vlog_lower_set_design(mc, top);

   object_arena_t *saved_arena = detach_global_arena();
   make_scratch_arena();

   vlog_island_lower_eager_variants(true);
   vlog_island_lower_lazy_gen(false);
   vlog_island_lower_reset_thread_kept_arena();
   vhdl_island_lower_eager_variants(true);

   // A run does not wait for the compile of what was hot before
   svcore_prepare_design(top, mc, cover, !run_variant);

   reheat_lower_verilog_all(top, ntops, &ctx, opt_get_int(OPT_LOWER_THREADS));

   model_set_preserve_mir(m, true);
   for (int i = 0; i < ntops; i++)
      reheat_block(tree_stmt(top, i), &ctx);
   model_set_preserve_mir(m, false);
   // Keep design alive under unit_test so test_svcore can inspect it
   if (!opt_get_int(OPT_UNIT_TEST))
      svcore_reset();

   vhdl_island_lower_eager_variants(false);
   vlog_island_lower_lazy_gen(false);
   vlog_island_lower_eager_variants(false);

   object_arena_t *lower_arena = detach_global_arena();
   if (lower_arena != NULL) {
      if (vlog_island_lower_keep_arena()
          || vlog_island_lower_thread_kept_arena())
         mir_context_on_free(mc, reheat_retained_arena_free, lower_arena);
      else
         object_arena_discard(lower_arena);
   }
   if (saved_arena != NULL)
      attach_global_arena(saved_arena);

   const svsim_plan_kernel_rec_t *recs = NULL;
   const unsigned nrecs = elab_plan != NULL
      ? svsim_plan_export_kernels(elab_plan, &recs) : 0;

   mir_persist_fp_t fp;
   uint8_t fp_digest[32];
   mir_persist_fp_collect(&fp, fp_digest, top, cover, !run_variant);
   mir_persist_attach_elab_meta(mc, recs, nrecs, &fp, fp_digest);

   svsim_plan_set_current(saved_plan);
   svsim_plan_free(elab_plan);
   if (!run_variant)
      access_defer_env(false);

   hset_free(ctx.instances);
   hset_free(ctx.lowered_blocks);
}

void reheat_lower_at_elab(tree_t top, unit_registry_t *ur, mir_context_t *mc,
                          cover_data_t *cover, rt_model_t *m)
{
   reheat_lower_eager(top, ur, mc, cover, m, false);
}

void reheat_lower_run_variant(tree_t top, unit_registry_t *ur,
                              mir_context_t *mc, cover_data_t *cover,
                              rt_model_t *m)
{
   // The whole design is lowered as the elaboration does, but for the
   // options of this run, so that it can be kept for the next such run
   // (mir_persist_write_variant)
   reheat_sv_auto(top, false);
   reheat_lower_eager(top, ur, mc, cover, m, true);
}

typedef struct {
   tree_t           top;
   unit_registry_t *ur;
   cover_data_t    *cover;
   hset_t          *tried;
   bool             has_config;
   bool             active;
} reheat_missing_ctx_t;

typedef struct {
   tree_t *blocks;
   int     len;
} reheat_chain_t;

typedef struct {
   ident_t            target;
   int                best_score;
   A(tree_t)          cur;
   A(reheat_chain_t)  matches;
} reheat_match_ctx_t;

static void reheat_missing_ctx_free(void *arg)
{
   reheat_missing_ctx_t *mctx = arg;
   if (mctx->tried != NULL)
      hset_free(mctx->tried);
   free(mctx);
}

static int reheat_match_prefix(ident_t cand, ident_t name)
{
   if (cand == NULL)
      return -1;
   if (cand == name)
      return (int)ident_len(cand);

   const size_t clen = ident_len(cand);
   const size_t nlen = ident_len(name);
   if (nlen <= clen)
      return -1;

   const char *cs = istr(cand);
   const char *ns = istr(name);
   if (strncmp(ns, cs, clen) != 0)
      return -1;

   const char sep = ns[clen];
   return (sep == '.' || sep == '$' || sep == '@') ? (int)clen : -1;
}

static int reheat_block_match_score(tree_t b, ident_t target)
{
   tree_t hier = tree_decl(b, 0);
   assert(tree_kind(hier) == T_HIER);

   int score = reheat_match_prefix(tree_ident(hier), target);
   const int cscore = reheat_match_prefix(tree_ident2(hier), target);
   if (cscore > score)
      score = cscore;

   if (tree_subkind(hier) == T_VERILOG) {
      vlog_node_t body = tree_vlog(tree_ref(hier));
      ident_t vident = vlog_ident(body);
      const int vscore = reheat_match_prefix(vident, target);
      if (vscore > score)
         score = vscore;

      ident_t ubase = ident_runtil(vident, '#');
      const int bscore = reheat_match_prefix(ubase, target);
      if (bscore > score)
         score = bscore;
   }

   return score;
}

static void reheat_find_matching_chains(tree_t b, reheat_match_ctx_t *m)
{
   APUSH(m->cur, b);

   const int score = reheat_block_match_score(b, m->target);
   if (score >= 0 && score >= m->best_score) {
      if (score > m->best_score) {
         for (unsigned i = 0; i < m->matches.count; i++)
            free(m->matches.items[i].blocks);
         m->matches.count = 0;
         m->best_score = score;
      }

      reheat_chain_t item = {
         .len    = (int)m->cur.count,
         .blocks = xmalloc_array(m->cur.count, sizeof(tree_t)),
      };
      memcpy(item.blocks, m->cur.items, m->cur.count * sizeof(tree_t));
      APUSH(m->matches, item);
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK)
         reheat_find_matching_chains(s, m);
   }

   APOP(m->cur);
}

static object_arena_t *reheat_begin_verilog_scratch(void)
{
   object_arena_t *saved_arena = detach_global_arena();
   make_scratch_arena();

   vlog_island_lower_eager_variants(true);
   vlog_island_lower_lazy_gen(false);
   vlog_island_lower_reset_thread_kept_arena();

   return saved_arena;
}

static void reheat_end_verilog_scratch(mir_context_t *mc,
                                       object_arena_t *saved_arena)
{
   vlog_island_lower_lazy_gen(false);
   vlog_island_lower_eager_variants(false);

   object_arena_t *lower_arena = detach_global_arena();
   if (lower_arena != NULL) {
      if (vlog_island_lower_keep_arena()
          || vlog_island_lower_thread_kept_arena())
         mir_context_on_free(mc, reheat_retained_arena_free, lower_arena);
      else
         object_arena_discard(lower_arena);
   }
   if (saved_arena != NULL)
      attach_global_arena(saved_arena);
}

static void reheat_recover_verilog_chain(const reheat_missing_ctx_t *mctx,
                                         mir_context_t *mc,
                                         const tree_t *chain, int len)
{
   int start_idx = len - 1;
   while (start_idx > 0) {
      tree_t cur_b = chain[start_idx];
      tree_t cur_h = tree_decl(cur_b, 0);
      vlog_node_t cur_body = tree_vlog(tree_ref(cur_h));

      tree_t prev_b = chain[start_idx - 1];
      tree_t prev_h = tree_decl(prev_b, 0);
      if (tree_subkind(prev_h) != T_VERILOG)
         break;

      const bool is_gen = !!(vlog_flags(cur_body) & VLOG_F_GEN_BODY);
      const bool missing_parent = !mir_contains_unit(mc, tree_ident2(prev_h));
      if (!is_gen && !missing_parent)
         break;

      start_idx--;
   }

   object_arena_t *saved_arena = reheat_begin_verilog_scratch();

   for (int i = start_idx; i < len; i++) {
      tree_t bi = chain[i];
      tree_t hi = tree_decl(bi, 0);
      if (tree_subkind(hi) != T_VERILOG)
         continue;

      vlog_node_t body = tree_vlog(tree_ref(hi));
      ident_t parent_cloned = (i > 0)
         ? tree_ident2(tree_decl(chain[i - 1], 0)) : NULL;

      reheat_set_find_mod(mctx->has_config, reheat_body_lib(body), body);
      vlog_lower_instance(mc, body, parent_cloned, bi, mctx->cover,
                          reheat_cover_scope(mctx->cover, tree_ident(hi)));
      reheat_set_find_mod(mctx->has_config, NULL, NULL);

      vlog_lower_block(mc, parent_cloned, bi);
   }

   reheat_end_verilog_scratch(mc, saved_arena);
}

static bool reheat_recover_verilog_dfs_walk(const reheat_missing_ctx_t *mctx,
                                            mir_context_t *mc, ident_t target,
                                            tree_t b, ident_t parent_cloned,
                                            hset_t *seen_bodies,
                                            bool include_mixed)
{
   if (mir_contains_unit(mc, target))
      return true;

   tree_t hier = tree_decl(b, 0);
   assert(tree_kind(hier) == T_HIER);

   const bool is_vlog = (tree_subkind(hier) == T_VERILOG);
   const bool is_shim = is_vlog && reheat_is_vhdl_shim(b);

   if (is_vlog && (!is_shim || include_mixed)) {
      vlog_node_t body = tree_vlog(tree_ref(hier));
      if (!hset_contains(seen_bodies, body)) {
         hset_insert(seen_bodies, body);
         reheat_set_find_mod(mctx->has_config, reheat_body_lib(body), body);
         vlog_lower_instance(mc, body, parent_cloned, b, mctx->cover,
                             reheat_cover_scope(mctx->cover, tree_ident(hier)));
         reheat_set_find_mod(mctx->has_config, NULL, NULL);
         if (mir_contains_unit(mc, target))
            return true;
      }
   }
   else if (!include_mixed && (!is_vlog || is_shim))
      return false;

   ident_t next_cloned = tree_ident2(hier);
   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      if (tree_kind(s) == T_BLOCK
          && reheat_recover_verilog_dfs_walk(mctx, mc, target, s, next_cloned,
                                             seen_bodies, include_mixed))
         return true;
   }
   return false;
}

static void reheat_recover_shared_island(const reheat_missing_ctx_t *mctx,
                                         mir_context_t *mc, ident_t name)
{
   // Shared island names carry a design-wide sequential ID allocated in DFS
   // elaboration order; if targeted recovery used a different local ID, walk
   // the elaborated Verilog hierarchy in DFS order until NAME materialises.
   object_arena_t *saved_arena = reheat_begin_verilog_scratch();
   hset_t *seen_bodies = hset_new(64);
   const int ntops = tree_stmts(mctx->top);

   for (int pass = 0; pass < 2 && !mir_contains_unit(mc, name); pass++) {
      const bool include_mixed = (pass > 0);
      for (int i = 0; i < ntops; i++) {
         tree_t s = tree_stmt(mctx->top, i);
         if (tree_kind(s) == T_BLOCK
             && reheat_recover_verilog_dfs_walk(mctx, mc, name, s, NULL,
                                                seen_bodies, include_mixed))
            break;
      }
   }

   hset_free(seen_bodies);
   reheat_end_verilog_scratch(mc, saved_arena);
}

static void reheat_recover_vhdl_chain(const reheat_missing_ctx_t *mctx,
                                      mir_context_t *mc, ident_t name,
                                      const tree_t *chain, int len)
{
   unit_registry_t *tmp_ur = unit_registry_new(mc);
   lower_unit_t *cur_lu = NULL;

   for (int i = 0; i < len; i++) {
      tree_t bi = chain[i];
      tree_t hi = tree_decl(bi, 0);
      if (tree_subkind(hi) == T_VERILOG) {
         if (reheat_is_vhdl_shim(bi)) {
            if (!mir_contains_unit(mc, tree_ident2(hi)))
               reheat_recover_verilog_chain(mctx, mc, chain, i + 1);
            cur_lu = reheat_make_vhdl_shim_lu(
               tmp_ur, mc, bi, tree_ident2(hi), tree_ident(hi));
         }
         else
            cur_lu = NULL;
      }
      else {
         cur_lu = lower_instance(tmp_ur, cur_lu, mctx->cover,
                                 reheat_cover_scope(mctx->cover, tree_ident(hi)),
                                 bi);
      }
   }

   vcode_unit_t vu = unit_registry_get(tmp_ur, name);
   if (vu == NULL) {
      for (ident_t sub = ident_runtil(name, '.');
           sub != NULL && sub != name; ) {
         if (unit_registry_query(tmp_ur, sub))
            (void)unit_registry_get(tmp_ur, sub);
         ident_t next = ident_runtil(sub, '.');
         if (next == sub)
            break;
         sub = next;
      }
      vu = unit_registry_get(tmp_ur, name);
   }

   if (vu != NULL && !mir_contains_unit(mc, name))
      unit_registry_import(tmp_ur, vu);

   if (!mir_contains_unit(mc, name) && cur_lu != NULL) {
      tree_t target_b = chain[len - 1];
      tree_t target_h = tree_decl(target_b, 0);
      tree_t unit = tree_ref(target_h);
      if (unit != NULL && (is_design_unit(unit)
                           || vhdl_island_gen_block_eligible(target_b))) {
         vcode_unit_t thunk = lower_vhdl_islands(tmp_ur, cur_lu, mctx->cover,
                                                 target_b);
         if (thunk != NULL)
            vcode_unit_unref(thunk);
      }
      else if (!vhdl_island_can_inline_gen_block(target_b)) {
         vcode_unit_t thunk = lower_vhdl_ext_reads(tmp_ur, cur_lu, target_b);
         if (thunk != NULL)
            vcode_unit_unref(thunk);
      }
   }

   unit_registry_free(tmp_ur);   // Also releases the shim placeholders
}

static mir_unit_t *reheat_recover_missing_unit(mir_context_t *mc, ident_t name,
                                               void *ctx)
{
   reheat_missing_ctx_t *mctx = ctx;
   if (mctx == NULL || mctx->active || name == NULL)
      return NULL;

   if (mctx->tried == NULL)
      mctx->tried = hset_new(32);
   else if (hset_contains(mctx->tried, name))
      return NULL;
   hset_insert(mctx->tried, name);

   mctx->active = true;

   if (mctx->ur != NULL) {
      vcode_unit_t vu = unit_registry_get(mctx->ur, name);
      if (vu != NULL) {
         if (!mir_contains_unit(mc, name))
            unit_registry_import(mctx->ur, vu);
         mir_unit_t *mu = mir_get_unit(mc, name);
         if (mu != NULL) {
            debugf("recovered missing persisted unit %s", istr(name));
            mctx->active = false;
            return mu;
         }
      }
   }

   reheat_match_ctx_t match = {
      .target     = name,
      .best_score = -1,
      .cur        = AINIT,
      .matches    = AINIT,
   };
   const int ntops = tree_stmts(mctx->top);
   for (int i = 0; i < ntops; i++) {
      tree_t s = tree_stmt(mctx->top, i);
      if (tree_kind(s) == T_BLOCK)
         reheat_find_matching_chains(s, &match);
   }
   ACLEAR(match.cur);

   for (unsigned i = 0; i < match.matches.count; i++) {
      reheat_chain_t *ch = &match.matches.items[i];
      tree_t target_b = ch->blocks[ch->len - 1];
      tree_t target_h = tree_decl(target_b, 0);
      if (tree_subkind(target_h) == T_VERILOG)
         reheat_recover_verilog_chain(mctx, mc, ch->blocks, ch->len);
      else
         reheat_recover_vhdl_chain(mctx, mc, name, ch->blocks, ch->len);

      if (mir_contains_unit(mc, name))
         break;
   }

   for (unsigned i = 0; i < match.matches.count; i++)
      free(match.matches.items[i].blocks);
   ACLEAR(match.matches);

   if (!mir_contains_unit(mc, name)
       && strstr(istr(name), ".$island_shared_") != NULL)
      reheat_recover_shared_island(mctx, mc, name);

   if (!mir_contains_unit(mc, name))
      vlog_recover_scope(mc, name);

   mir_unit_t *mu = mir_get_unit(mc, name);
   if (mu != NULL)
      debugf("recovered missing persisted unit %s", istr(name));

   mctx->active = false;
   return mu;
}

void reheat(tree_t top, unit_registry_t *ur, mir_context_t *mc,
            cover_data_t *cover, rt_model_t *m)
{
   assert(tree_kind(top) == T_ELAB);

   reheat_sv_auto(top, false);

   vlog_set_design_precision(tree_ival(top));

   rt_scope_t *root = create_scope(m, top, NULL);

   reheat_ctx_t ctx = {
      .model          = m,
      .scope          = root,
      .cover          = cover,
      .registry       = ur,
      .mir            = mc,
      .instances      = hset_new(16),
      .lowered_blocks = hset_new(16),
      .has_config     = reheat_is_config(top),
   };

   const int ntops = tree_stmts(top);
   vlog_cover_set_db(cover);
   vlog_lower_set_design(mc, top);

   if (mir_persist_try_load(lib_work(), top, mc, cover)) {
      reheat_missing_ctx_t *mctx = xcalloc(sizeof(reheat_missing_ctx_t));
      mctx->top        = top;
      mctx->ur         = ur;
      mctx->cover      = cover;
      mctx->has_config = ctx.has_config;
      mir_set_missing_handler(mc, reheat_recover_missing_unit, mctx);
      mir_context_on_free(mc, reheat_missing_ctx_free, mctx);

      mir_replay_svsim_plan(mc, svsim_plan_current());

      // The --2state=islands analysis of the instances may expand their
      // generate blocks (vlog_lower_note_two_state): the copies are kept
      // for the processes lowered later
      object_arena_t *saved_arena = detach_global_arena();
      make_scratch_arena();

      for (int i = 0; i < ntops; i++)
         reheat_block(tree_stmt(top, i), &ctx);

      model_finish_reheat(m);

      object_arena_t *note_arena = detach_global_arena();
      if (note_arena != NULL)
         mir_context_on_free(mc, reheat_retained_arena_free, note_arena);
      if (saved_arena != NULL)
         attach_global_arena(saved_arena);

      hset_free(ctx.instances);
      hset_free(ctx.lowered_blocks);
      return;
   }

   object_arena_t *saved_arena = detach_global_arena();
   make_scratch_arena();

   if (vlog_sparse_plan_current() == NULL) {
      vlog_sparse_plan_t *local_sparse = vlog_sparse_plan_build(top);
      vlog_sparse_plan_set_current(local_sparse);
      mir_context_on_free(mc, reheat_sparse_plan_free, local_sparse);
   }

   vlog_island_lower_lazy_gen(true);
   vlog_island_lower_reset_thread_kept_arena();

   svcore_prepare_design(top, mc, cover, false);

   reheat_lower_verilog_all(top, ntops, &ctx, opt_get_int(OPT_LOWER_THREADS));

   for (int i = 0; i < ntops; i++)
      reheat_block(tree_stmt(top, i), &ctx);

   model_finish_reheat(m);

   vlog_island_lower_lazy_gen(false);

   // Deferred island variants may read objects made while lowering
   object_arena_t *lower_arena = detach_global_arena();
   if (lower_arena != NULL) {
      if (vlog_island_lower_keep_arena()
          || vlog_island_lower_thread_kept_arena())
         mir_context_on_free(mc, reheat_retained_arena_free, lower_arena);
      else
         object_arena_discard(lower_arena);
   }
   if (saved_arena != NULL)
      attach_global_arena(saved_arena);

   hset_free(ctx.instances);
   hset_free(ctx.lowered_blocks);
}
