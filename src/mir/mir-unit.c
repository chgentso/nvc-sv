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
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "lib.h"
#include "mir/mir-node.h"
#include "mir/mir-priv.h"
#include "mir/mir-structs.h"
#include "mir/mir-unit.h"
#include "object.h"
#include "option.h"
#include "sha256.h"
#include "thread.h"
#include "tree.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#define TYPE_TAB_SIZE 256

mir_context_t *mir_context_new(void)
{
   mir_context_t *mc = xcalloc(sizeof(mir_context_t));
   mc->map  = chash_new(32);
   mc->pool = pool_new();

   type_tab_t *tab =
      xcalloc_flex(sizeof(type_tab_t), TYPE_TAB_SIZE, sizeof(type_data_t));
   tab->max_types = TYPE_TAB_SIZE;
   tab->hashtab = xcalloc_array(TYPE_TAB_SIZE, sizeof(uint32_t));

   store_release(&mc->resizing, tab);
   store_release(&mc->typetab, tab);

   return mc;
}

void mir_unit_free_memory(mir_unit_t *mu)
{
#ifdef DEBUG
   if (mu->comments != NULL)
      tb_free(mu->comments);
#endif

   for (int i = 0; i < mu->blocks.count; i++)
      mir_node_array_free(mu->blocks.items[i].nodes,
                          mu->blocks.items[i].max_nodes, sizeof(node_id_t));

   ACLEAR(mu->blocks);
   ACLEAR(mu->params);
   ACLEAR(mu->vars);
   ACLEAR(mu->stamps);
   free(mu->stamp_hash);
   mu->stamp_hash = NULL;
   mu->stamp_hash_cap = 0;
   ACLEAR(mu->linkage);
   ACLEAR(mu->extvars);

   if (mu->shape != NULL) {
      hash_free(mu->shape->objmap);
      mu->shape->objmap = NULL;
   }

   pool_free(mu->pool);

   hash_free(mu->objmap);
   hash_free(mu->privmap);
   free(mu->vregs);
   mir_node_array_free(mu->nodes, mu->max_nodes, sizeof(node_data_t));
   free(mu->argspill);
   free(mu);
}

void mir_unit_free_arrays(mir_unit_t *mu)
{
#ifdef DEBUG
   if (mu->comments != NULL) {
      tb_free(mu->comments);
      mu->comments = NULL;
   }
#endif

   for (int i = 0; i < mu->blocks.count; i++)
      mir_node_array_free(mu->blocks.items[i].nodes,
                          mu->blocks.items[i].max_nodes, sizeof(node_id_t));
   ACLEAR(mu->blocks);
   ACLEAR(mu->params);
   ACLEAR(mu->vars);
   ACLEAR(mu->stamps);
   free(mu->stamp_hash);
   mu->stamp_hash = NULL;
   mu->stamp_hash_cap = 0;
   ACLEAR(mu->linkage);
   ACLEAR(mu->extvars);

   pool_free(mu->pool);
   mu->pool = NULL;

   hash_free(mu->objmap);
   mu->objmap = NULL;
   hash_free(mu->privmap);
   mu->privmap = NULL;

   free(mu->vregs);
   mu->vregs = NULL;
   mu->num_vregs = 0;
   mir_node_array_free(mu->nodes, mu->max_nodes, sizeof(node_data_t));
   mu->nodes = NULL;
   mu->num_nodes = 0;
   mu->max_nodes = 0;
   free(mu->argspill);
   mu->argspill = NULL;
   mu->num_argspill = 0;
   mu->max_argspill = 0;
}

void mir_unit_shrink(mir_unit_t *mu)
{
   if (mu->max_nodes > mu->num_nodes) {
      mu->nodes = mir_node_array_realloc(mu->nodes, mu->max_nodes,
                                         mu->num_nodes,
                                         sizeof(node_data_t));
      mu->max_nodes = mu->num_nodes;
   }

   for (int i = 0; i < mu->blocks.count; i++) {
      block_data_t *bd = &(mu->blocks.items[i]);
      if (bd->max_nodes > bd->num_nodes) {
         bd->nodes = mir_node_array_realloc(bd->nodes, bd->max_nodes,
                                            bd->num_nodes,
                                            sizeof(node_id_t));
         bd->max_nodes = bd->num_nodes;
      }
   }

   if (mu->max_argspill > mu->num_argspill) {
      if (mu->num_argspill == 0) {
         free(mu->argspill);
         mu->argspill = NULL;
      }
      else
         mu->argspill = xrealloc_array(mu->argspill, mu->num_argspill,
                                       sizeof(mir_value_t));
      mu->max_argspill = mu->num_argspill;
   }
}

static void mir_free_unit_cb(const void *key, void *value)
{
   switch (pointer_tag(value)) {
   case UNIT_GENERATED:
      mir_unit_free_memory(untag_pointer(value, mir_unit_t));
      break;
   case UNIT_FREED:
      {
         mir_shape_t *s = untag_pointer(value, mir_shape_t);
         hash_free(s->objmap);
         s->objmap = NULL;
      }
      break;
   case UNIT_LAZY_PERSIST:
      break;
   }
}

void mir_context_drop_units(mir_context_t *mc)
{
   chash_iter(mc->map, mir_free_unit_cb);
   chash_free(mc->map);
   mc->map = chash_new(32);
}

void mir_context_on_free(mir_context_t *mc, mir_cleanup_fn_t fn, void *arg)
{
   SCOPED_LOCK(mc->pool_mtx);
   mir_cleanup_t *c = pool_malloc(mc->pool, sizeof(mir_cleanup_t));
   c->fn        = fn;
   c->arg       = arg;
   c->next      = mc->cleanups;
   mc->cleanups = c;
}

void mir_set_missing_handler(mir_context_t *mc, mir_missing_fn_t fn, void *ctx)
{
   mc->missing_fn  = fn;
   mc->missing_ctx = ctx;
}

bool mir_is_recovering(const mir_context_t *mc)
{
   return mc != NULL && mc->recovering;
}

mir_unit_t *mir_try_recover_missing(mir_context_t *mc, ident_t name)
{
   if (mc == NULL || mc->missing_fn == NULL || mc->recovering || name == NULL)
      return NULL;

   mc->recovering = true;
   mir_unit_t *mu = (*mc->missing_fn)(mc, name, mc->missing_ctx);
   mc->recovering = false;
   if (mu != NULL)
      atomic_add(&mc->missing_recovered, 1);
   return mu;
}

void mir_context_free(mir_context_t *mc)
{
   for (mir_cleanup_t *c = mc->cleanups; c != NULL; c = c->next)
      (*c->fn)(c->arg);

   chash_iter(mc->map, mir_free_unit_cb);
   mir_leaf_table_free(mc->leaf_table);
   mir_persist_free(mc->persist);
   mir_elab_meta_free(mc->elab_meta);
   mir_free_types(mc->typetab);
   pool_free(mc->pool);
   chash_free(mc->map);
   free(mc);
}

mir_unit_t *mir_unit_new(mir_context_t *mc, ident_t name, object_t *object,
                         mir_unit_kind_t kind, mir_shape_t *parent)
{
   mir_unit_t *mu = xcalloc(sizeof(mir_unit_t));
   mu->context = mc;
   mu->name    = name;
   mu->object  = object;
   mu->kind    = kind;
   mu->parent     = parent;
   mu->result     = MIR_NULL_TYPE;
   mu->cursor.loc = LOC_INVALID;

   mir_block_t entry = mir_add_block(mu);
   mir_set_cursor(mu, entry, MIR_APPEND);

   if (object != NULL)
      mir_set_loc(mu, &(object->loc));

   return mu;
}

mir_unit_kind_t mir_get_kind(mir_unit_t *mu)
{
   return mu->kind;
}

object_t *mir_get_object(mir_unit_t *mu)
{
   return mu->object;
}

ident_t mir_get_parent(mir_unit_t *mu)
{
   if (mu->parent != NULL)
      return mu->parent->name;
   else
      return NULL;
}

mir_context_t *mir_get_context(mir_unit_t *mu)
{
   return mu->context;
}

int mir_find_slot(mir_shape_t *shape, ident_t name)
{
   for (int i = 0; i < shape->num_slots; i++) {
      if (shape->slots[i].name == name)
         return i;
   }

   return -1;
}

int mir_shape_search_object(mir_shape_t *shape, const void *obj,
                            ident_t fallback_name, int *hops_out,
                            mir_type_t *type_out)
{
   int hops = 0;
   for (mir_shape_t *s = shape; s != NULL; s = s->parent) {
      hops++;
      if (s->objmap != NULL) {
         void *ptr = hash_get(s->objmap, obj);
         if (ptr != NULL) {
            mir_value_t value = { .bits = (uintptr_t)ptr };
            assert(value.tag == MIR_TAG_VAR);
            assert(value.id < s->num_slots);
            if (hops_out != NULL) *hops_out = hops;
            if (type_out != NULL) *type_out = s->slots[value.id].type;
            return (int)value.id;
         }
      }
      else if (fallback_name != NULL) {
         const int slot = mir_find_slot(s, fallback_name);
         if (slot >= 0) {
            if (hops_out != NULL) *hops_out = hops;
            if (type_out != NULL) *type_out = s->slots[slot].type;
            return slot;
         }
      }
   }

   return -1;
}

bool mir_type_is_unpacked_signal(mir_context_t *mc, mir_type_t type)
{
   if (mir_is_null(type) || type.tag != MIR_TAG_TYPE)
      return false;

   type_tab_t *tab = load_acquire(&mc->typetab);
   if (type.id >= tab->max_types)
      return false;

   const type_data_t *td = &(tab->types[type.id]);
   if (td->class != MIR_TYPE_SIGNAL)
      return false;

   const mir_type_t base = td->u.signal.base;
   if (mir_is_null(base) || base.tag != MIR_TAG_TYPE || base.id >= tab->max_types)
      return false;

   const mir_class_t bcls = tab->types[base.id].class;
   return bcls != MIR_TYPE_VEC2 && bcls != MIR_TYPE_VEC4;
}

ident_t mir_get_shape_parent(mir_shape_t *shape)
{
   return shape->parent ? shape->parent->name : NULL;
}

void mir_unit_set_deferred_parent(mir_unit_t *mu, ident_t parent)
{
   mu->deferred_parent = parent;
}

ident_t mir_unit_deferred_parent(mir_unit_t *mu)
{
   return mu->deferred_parent;
}

void mir_unit_set_parent(mir_unit_t *mu, mir_shape_t *parent)
{
   mu->parent = parent;
   mu->deferred_parent = NULL;
   if (mu->shape != NULL)
      mu->shape->parent = parent;
}

mir_value_t mir_search_object(mir_unit_t *mu, const void *obj, int *hops)
{
   *hops = 0;

   if (mu->objmap != NULL) {
      void *ptr = hash_get(mu->objmap, obj);
      if (ptr != NULL)
         return (mir_value_t){ .bits = (uintptr_t)ptr };
   }

   for (mir_shape_t *s = mu->parent; s != NULL; s = s->parent) {
      (*hops)++;
      if (s->objmap != NULL) {
         void *ptr = hash_get(s->objmap, obj);
         if (ptr != NULL) {
            mir_value_t value = { .bits = (uintptr_t)ptr };
            assert(value.tag == MIR_TAG_VAR);
            return value;
         }
      }
   }

   return MIR_NULL_VALUE;
}

void mir_put_object(mir_unit_t *mu, const void *obj, mir_value_t value)
{
   if (mir_is_null(value)) {
      if (mu->objmap != NULL)
         hash_delete(mu->objmap, obj);
      return;
   }

   if (mu->objmap == NULL)
      mu->objmap = hash_new(16);

   hash_put(mu->objmap, obj, (void *)(uintptr_t)value.bits);
}

void mir_clear_objects(mir_unit_t *mu)
{
   if (mu->objmap != NULL) {
      hash_free(mu->objmap);
      mu->objmap = NULL;
   }
}

void *mir_get_priv(mir_unit_t *mu, const void *obj)
{
   if (mu->privmap == NULL)
      return NULL;
   else
      return hash_get(mu->privmap, obj);
}

void mir_put_priv(mir_unit_t *mu, const void *obj, void *value)
{
   if (mu->privmap == NULL)
      mu->privmap = hash_new(16);

   hash_put(mu->privmap, obj, value);
}

void *mir_malloc(mir_unit_t *mu, size_t size)
{
   if (mu->pool == NULL)
      mu->pool = pool_new();

   return pool_malloc(mu->pool, size);
}

void *mir_global_malloc(mir_context_t *mc, size_t fixed, size_t nelems,
                        size_t size)
{
   SCOPED_LOCK(mc->pool_mtx);
   return pool_malloc_flex(mc->pool, fixed, nelems, size);
}

static mir_shape_t *mir_build_shape(mir_unit_t *mu)
{
   mir_shape_t *sh = mir_global_malloc(mu->context, sizeof(mir_shape_t),
                                       mu->vars.count, sizeof(shape_slot_t));
   sh->name      = mu->name;
   sh->kind      = mu->kind;
   sh->type      = mir_self_type(mu);
   sh->num_slots = mu->vars.count;
   sh->parent    = mu->parent;
   sh->objmap    = mu->objmap;

   mu->objmap = NULL;   // Takes ownership

   for (int i = 0; i < mu->vars.count; i++) {
      const var_data_t *vd = &(mu->vars.items[i]);
      sh->slots[i].name    = vd->name;
      sh->slots[i].type    = vd->type;
      sh->slots[i].pointer = vd->pointer;
   }

   return sh;
}

void mir_unit_free(mir_unit_t *mu)
{
   if (mu->name != NULL) {
      void *ptr = chash_get(mu->context->map, mu->name);
      switch (pointer_tag(ptr)) {
      case UNIT_GENERATED:
         {
            mir_shape_t *sh = mu->shape ?: mir_build_shape(mu);
            chash_put(mu->context->map, mu->name, tag_pointer(sh, UNIT_FREED));

            // The object map now belongs to the shape which is still
            // searched by units lowered later with this unit as parent
            mu->shape = NULL;
         }
         break;
      case UNIT_FREED:
      case UNIT_DEFERRED:
      case UNIT_LAZY_PERSIST:
         should_not_reach_here();
      default:
         break;
      }
   }

   mir_unit_free_memory(mu);
}

void mir_free_function(mir_context_t *mc, ident_t name)
{
   void *ptr = chash_get(mc->map, name);
   if (ptr == NULL || pointer_tag(ptr) != UNIT_GENERATED)
      return;

   mir_unit_t *mu = untag_pointer(ptr, mir_unit_t);
   if (mu->kind == MIR_UNIT_FUNCTION)
      mir_unit_free(mu);
}

bool mir_is_instance(mir_context_t *mc, ident_t name)
{
   void *ptr = chash_get(mc->map, name);
   if (ptr == NULL)
      return false;

   switch (pointer_tag(ptr)) {
   case UNIT_GENERATED:
      {
         mir_unit_t *mu = untag_pointer(ptr, mir_unit_t);
         return mu->kind == MIR_UNIT_INSTANCE;
      }
   case UNIT_FREED:
      {
         mir_shape_t *sh = untag_pointer(ptr, mir_shape_t);
         return sh->kind == MIR_UNIT_INSTANCE;
      }
   default:
      return false;
   }
}

void mir_free_instance(mir_context_t *mc, ident_t name)
{
   void *ptr = chash_get(mc->map, name);
   if (ptr == NULL || pointer_tag(ptr) != UNIT_GENERATED)
      return;

   mir_unit_t *mu = untag_pointer(ptr, mir_unit_t);
   if (mu->kind == MIR_UNIT_INSTANCE)
      mir_unit_free(mu);
}

ident_t mir_get_unit_name(mir_unit_t *mu)
{
   return mu->name;
}

// Give DST, a unit being built by its deferred lowering function, the body
// of SRC, an unregistered unit built under another name, and free SRC
void mir_unit_move(mir_unit_t *dst, mir_unit_t *src)
{
   assert(dst->context == src->context);
   assert(dst->shape == NULL && src->shape == NULL);

   mir_unit_t tmp = *dst;
   *dst = *src;
   dst->name = tmp.name;
   *src = tmp;
   mir_unit_free_memory(src);
}

static void mir_register_unit(mir_context_t *mc, mir_unit_t *mu)
{
   if (opt_get_verbose(OPT_LOWER_VERBOSE, istr(mu->name))) {
      mir_set_cursor(mu, MIR_NULL_BLOCK, MIR_APPEND);
      mir_dump(mu);
   }

   chash_put(mc->map, mu->name, tag_pointer(mu, UNIT_GENERATED));
}

bool mir_put_unit(mir_context_t *mc, mir_unit_t *mu)
{
   assert(mu->context == mc);

   if (mc->recovering && chash_get(mc->map, mu->name) != NULL) {
      mir_unit_discard(mu);
      return false;
   }

#ifdef DEBUG
   void *ptr = chash_get(mc->map, mu->name);
   if (ptr != NULL)
      fatal_trace("%s already registered", istr(mu->name));
#endif

   mir_register_unit(mc, mu);
   return true;
}

void mir_replace_unit(mir_context_t *mc, mir_unit_t *mu)
{
   assert(mu->context == mc);

   void *ptr = chash_get(mc->map, mu->name);
   if (ptr == NULL) {
      mir_put_unit(mc, mu);
      return;
   }

   mir_shape_t *old_shape = NULL;
   switch (pointer_tag(ptr)) {
   case UNIT_GENERATED:
      {
         mir_unit_t *old = untag_pointer(ptr, mir_unit_t);
         old_shape = old->shape;
         old->shape = NULL;
         mir_unit_free_memory(old);
      }
      break;
   case UNIT_FREED:
      old_shape = untag_pointer(ptr, mir_shape_t);
      break;
   case UNIT_DEFERRED:
   case UNIT_LAZY_PERSIST:
      break;
   default:
      should_not_reach_here();
   }

   if (old_shape != NULL) {
      assert(old_shape->kind == mu->kind);
      if (mu->vars.count != old_shape->num_slots)
         fatal_trace("shape slot count mismatch replacing %s (%u != %u)",
                     istr(mu->name), mu->vars.count, old_shape->num_slots);
      for (unsigned i = 0; i < old_shape->num_slots; i++) {
         assert(old_shape->slots[i].name == mu->vars.items[i].name);
         assert(mir_equals(old_shape->slots[i].type, mu->vars.items[i].type));
      }
      if (old_shape->objmap == NULL && mu->objmap != NULL) {
         old_shape->objmap = mu->objmap;
         mu->objmap = NULL;
      }
      if (mu->parent != NULL)
         old_shape->parent = mu->parent;
      mu->shape = old_shape;
   }

   mir_register_unit(mc, mu);
}

static mir_unit_t *mir_lazy_build(mir_context_t *mc, deferred_unit_t *du)
{
   mir_shape_t *parent = NULL;
   if (du->parent != NULL && (parent = mir_get_shape(mc, du->parent)) == NULL)
      fatal_trace("cannot get parent %s of unit %s", istr(du->parent),
                  istr(du->name));

   mir_unit_t *mu = mir_unit_new(mc, du->name, du->object, du->kind, parent);
   (*du->fn)(mu, du->object);

   if (opt_get_verbose(OPT_LOWER_VERBOSE, istr(du->name))) {
      mir_set_cursor(mu, MIR_NULL_BLOCK, MIR_APPEND);
      mir_dump(mu);
   }

   chash_put(mc->map, du->name, tag_pointer(mu, UNIT_GENERATED));
   return mu;
}

static struct {
   mir_file_fn_t fn;
   void         *ctx;
   ident_t      *names;
   int           count, limit;
} lower_file_state;

static void mir_lower_file_cb(const void *key, void *value)
{
   if (pointer_tag(value) != UNIT_DEFERRED)
      return;

   deferred_unit_t *du = untag_pointer(value, deferred_unit_t);
   if (du->object == NULL || loc_invalid_p(&(du->object->loc)))
      return;

   const char *file = loc_file_str(&(du->object->loc));
   if (file == NULL || !(*lower_file_state.fn)(file, lower_file_state.ctx))
      return;

   if (lower_file_state.count == lower_file_state.limit) {
      lower_file_state.limit = MAX(64, lower_file_state.limit * 2);
      lower_file_state.names = xrealloc_array(lower_file_state.names,
                                              lower_file_state.limit,
                                              sizeof(ident_t));
   }

   lower_file_state.names[lower_file_state.count++] = (ident_t)key;
}

void mir_lower_file(mir_context_t *mc, mir_file_fn_t fn, void *ctx)
{
   // Build every unit that is still deferred and declared in a file that
   // fn accepts, and those that building them defers in turn
   for (;;) {
      lower_file_state.fn = fn;
      lower_file_state.ctx = ctx;
      lower_file_state.count = 0;

      chash_iter(mc->map, mir_lower_file_cb);

      const int count = lower_file_state.count;
      ident_t *names = lower_file_state.names;
      lower_file_state.names = NULL;
      lower_file_state.limit = 0;

      for (int i = 0; i < count; i++)
         (void)mir_get_unit(mc, names[i]);

      free(names);

      if (count == 0)
         break;
   }
}

mir_unit_t *mir_get_unit(mir_context_t *mc, ident_t name)
{
   void *ptr = chash_get(mc->map, name);
   if (ptr == NULL)
      return NULL;

   switch (pointer_tag(ptr)) {
   case UNIT_DEFERRED:
      {
         deferred_unit_t *du = untag_pointer(ptr, deferred_unit_t);
         return mir_lazy_build(mc, du);
      }
   case UNIT_GENERATED:
      return untag_pointer(ptr, mir_unit_t);
   case UNIT_LAZY_PERSIST:
      return mir_persist_materialize_stub(
         mc, untag_pointer(ptr, mir_lazy_stub_t));
   case UNIT_FREED:
      fatal_trace("unit %s has already been freed", istr(name));
   default:
      should_not_reach_here();
   }
}

bool mir_contains_unit(mir_context_t *mc, ident_t name)
{
   return chash_get(mc->map, name) != NULL;
}

void mir_unit_set_precomputed_hash(mir_unit_t *mu, const uint8_t digest[32],
                                   bool has_loci)
{
   memcpy(mu->cache_hash, digest, 32);
   mu->cache_hash_has_loci = has_loci;
   mu->cache_hash_valid = true;
}

bool mir_get_precomputed_hash(mir_context_t *mc, ident_t name,
                              uint8_t digest[32], object_t **obj_out,
                              bool *has_loci)
{
   void *ptr = chash_get(mc->map, name);
   if (ptr == NULL)
      return false;

   if (pointer_tag(ptr) == UNIT_GENERATED) {
      const mir_unit_t *mu = untag_pointer(ptr, mir_unit_t);
      if (!mu->cache_hash_valid || mu->cache_hash_has_loci)
         return false;
      memcpy(digest, mu->cache_hash, 32);
      if (obj_out != NULL)
         *obj_out = mu->object;
      if (has_loci != NULL)
         *has_loci = false;
      return true;
   }

   if (pointer_tag(ptr) != UNIT_LAZY_PERSIST)
      return false;

   const mir_lazy_stub_t *stub = untag_pointer(ptr, mir_lazy_stub_t);
   if (!(stub->flags & MIR_PERSIST_HASH_VALID)
       || (stub->flags & MIR_PERSIST_HAS_LOCI))
      return false;

   memcpy(digest, stub->digest, 32);
   if (obj_out != NULL)
      *obj_out = stub->object;
   if (has_loci != NULL)
      *has_loci = false;
   return true;
}

mir_shape_t *mir_unit_ensure_shape(mir_unit_t *mu)
{
   mir_shape_t *sh = load_acquire(&mu->shape);
   if (sh != NULL)
      return sh;

   SCOPED_LOCK(mu->context->shape_mtx);
   sh = load_acquire(&mu->shape);
   if (sh == NULL) {
      sh = mir_build_shape(mu);
      store_release(&mu->shape, sh);
   }
   return sh;
}

void mir_unit_discard(mir_unit_t *mu)
{
   mir_unit_free_memory(mu);
}

mir_shape_t *mir_get_shape(mir_context_t *mc, ident_t name)
{
   void *ptr = chash_get(mc->map, name);
   if (ptr == NULL)
      return NULL;

   switch (pointer_tag(ptr)) {
   case UNIT_DEFERRED:
      {
         deferred_unit_t *du = untag_pointer(ptr, deferred_unit_t);
         return mir_unit_ensure_shape(mir_lazy_build(mc, du));
      }
   case UNIT_LAZY_PERSIST:
      {
         mir_unit_t *mu = mir_persist_materialize_stub(
            mc, untag_pointer(ptr, mir_lazy_stub_t));
         if (mu == NULL)
            mu = mir_try_recover_missing(mc, name);
         return mu != NULL ? mir_unit_ensure_shape(mu) : NULL;
      }
   case UNIT_GENERATED:
      return mir_unit_ensure_shape(untag_pointer(ptr, mir_unit_t));
   case UNIT_FREED:
      return untag_pointer(ptr, mir_shape_t);
   default:
      should_not_reach_here();
   }
}

void mir_defer(mir_context_t *mc, ident_t name, ident_t parent,
               mir_unit_kind_t kind, mir_lower_fn_t fn, object_t *object)
{
   SCOPED_LOCK(mc->defer_mtx);

   void *ptr = chash_get(mc->map, name);
   if (ptr != NULL) {
      if (mc->recovering)
         return;

      switch (pointer_tag(ptr)) {
      case UNIT_DEFERRED:
         {
            deferred_unit_t *du = untag_pointer(ptr, deferred_unit_t);
            assert(du->fn == fn);
            assert(du->kind == kind);
            if (du->object == object)
               return;
         }
         break;   // Redefined by a later design unit
      case UNIT_GENERATED:
         {
            mir_unit_t *mu = untag_pointer(ptr, mir_unit_t);
            assert(mu->kind == kind);
            if (mu->object == object)
               return;
            mir_unit_free_memory(mu);
         }
         break;   // Redefined by a later design unit
      case UNIT_LAZY_PERSIST:
         {
            const mir_lazy_stub_t *stub = untag_pointer(ptr, mir_lazy_stub_t);
            if (stub->object == object)
               return;
         }
         break;
      case UNIT_FREED:
         {
            mir_shape_t *s = untag_pointer(ptr, mir_shape_t);
            (void)s;
            assert(s->kind == kind);
         }
         return;
      default:
         should_not_reach_here();
      }
   }

   deferred_unit_t *du = mir_global_malloc(mc, sizeof(deferred_unit_t), 0, 0);
   du->name   = name;
   du->fn     = fn;
   du->parent = parent;
   du->kind   = kind;
   du->object = object;

   chash_put(mc->map, name, tag_pointer(du, UNIT_DEFERRED));
}

unsigned mir_count_linkage(mir_unit_t *mu)
{
   return mu->linkage.count;
}

ident_t mir_get_linkage(mir_unit_t *mu, unsigned nth)
{
   return AGET(mu->linkage, nth);
}

#ifdef DEBUG
void mir_compare_layout(mir_unit_t *a, mir_unit_t *b)
{
   int apos = 0, bpos = 0;

   while (apos < a->vars.count && bpos < b->vars.count) {
      const var_data_t *av = &(a->vars.items[apos]);
      if (av->flags & MIR_VAR_TEMP) {
         apos++;
         continue;
      }

      const var_data_t *bv = &(b->vars.items[bpos]);
      if (bv->flags & MIR_VAR_TEMP) {
         bpos++;
         continue;
      }

      apos++;
      bpos++;

      if (mir_equals(av->type, bv->type))
         continue;

      const type_data_t *tda = mir_type_data(a, av->type);
      const type_data_t *tdb = mir_type_data(a, bv->type);

      if (tda->class != tdb->class)
         goto differ;

      if (tda->class == MIR_TYPE_CONTEXT)
         continue;

      goto differ;
   }

   while (apos < a->vars.count) {
      if (!(a->vars.items[apos++].flags & MIR_VAR_TEMP))
         goto differ;
   }

   while (bpos < b->vars.count) {
      if (!(b->vars.items[bpos++].flags & MIR_VAR_TEMP))
         goto differ;
   }

   return;

 differ:
   mir_dump(a);
   mir_dump(b);
   fatal_trace("%s and %s have differing layout", istr(a->name), istr(b->name));
}
#endif

typedef struct {
   uint32_t key;
   uint8_t  digest[32];
   bool     used;
} mir_digest_slot_t;

typedef struct {
   mir_digest_slot_t *slots;
   size_t             cap;
   size_t             count;
} mir_digest_memo_t;

static const uint8_t *memo_find(const mir_digest_memo_t *memo, uint32_t key)
{
   if (memo->cap == 0)
      return NULL;

   const size_t mask = memo->cap - 1;
   for (size_t i = knuth_hash(key) & mask; memo->slots[i].used;
        i = (i + 1) & mask) {
      if (memo->slots[i].key == key)
         return memo->slots[i].digest;
   }
   return NULL;
}

static void memo_put(mir_digest_memo_t *memo, uint32_t key,
                     const uint8_t digest[32])
{
   if ((memo->count + 1) * 2 > memo->cap) {
      const size_t newcap = MAX(64, memo->cap * 2);
      mir_digest_slot_t *newslots = xcalloc_array(newcap, sizeof(mir_digest_slot_t));
      const size_t mask = newcap - 1;
      for (size_t i = 0; i < memo->cap; i++) {
         if (!memo->slots[i].used)
            continue;
         size_t idx = knuth_hash(memo->slots[i].key) & mask;
         while (newslots[idx].used)
            idx = (idx + 1) & mask;
         newslots[idx] = memo->slots[i];
      }
      free(memo->slots);
      memo->slots = newslots;
      memo->cap = newcap;
   }

   const size_t mask = memo->cap - 1;
   size_t idx = knuth_hash(key) & mask;
   while (memo->slots[idx].used) {
      if (memo->slots[idx].key == key)
         return;
      idx = (idx + 1) & mask;
   }

   memo->slots[idx].key = key;
   memcpy(memo->slots[idx].digest, digest, 32);
   memo->slots[idx].used = true;
   memo->count++;
}

static void hash_canonical_type(sha256_t *ctx, mir_unit_t *mu, mir_type_t type,
                                mir_digest_memo_t *memo)
{
   if (mir_is_null(type)) {
      sha256_u8(ctx, 0);
      return;
   }

   sha256_u8(ctx, 1);

   const uint8_t *cached = memo_find(memo, type.bits);
   if (cached != NULL) {
      sha256_update(ctx, cached, 32);
      return;
   }

   const type_data_t *td = mir_type_data(mu, type);

   sha256_t tctx;
   sha256_init(&tctx);
   sha256_u32(&tctx, (uint32_t)td->class);
   sha256_u32(&tctx, (uint32_t)td->repr);

   switch (td->class) {
   case _MIR_INVALID_TYPE:
   case MIR_TYPE_OFFSET:
   case MIR_TYPE_LOCUS:
   case MIR_TYPE_OPAQUE:
   case MIR_TYPE_TRIGGER:
      break;
   case MIR_TYPE_INT:
      sha256_u64(&tctx, (uint64_t)td->u.intg.low);
      sha256_u64(&tctx, (uint64_t)td->u.intg.high);
      break;
   case MIR_TYPE_REAL:
      sha256_u64(&tctx, FLOAT_BITS(td->u.real.low));
      sha256_u64(&tctx, FLOAT_BITS(td->u.real.high));
      break;
   case MIR_TYPE_POINTER:
      hash_canonical_type(&tctx, mu, td->u.pointer, memo);
      break;
   case MIR_TYPE_CARRAY:
      sha256_u32(&tctx, td->u.carray.size);
      hash_canonical_type(&tctx, mu, td->u.carray.elem, memo);
      break;
   case MIR_TYPE_UARRAY:
      sha256_u32(&tctx, td->u.uarray.dims);
      hash_canonical_type(&tctx, mu, td->u.uarray.elem, memo);
      break;
   case MIR_TYPE_SIGNAL:
      hash_canonical_type(&tctx, mu, td->u.signal.base, memo);
      break;
   case MIR_TYPE_CONTEXT:
      sha256_str(&tctx, td->u.context != NULL ? istr(td->u.context) : "");
      break;
   case MIR_TYPE_ACCESS:
      hash_canonical_type(&tctx, mu, td->u.access.to, memo);
      break;
   case MIR_TYPE_RECORD:
      sha256_str(&tctx, td->u.record.name != NULL ? istr(td->u.record.name) : "");
      sha256_u32(&tctx, td->u.record.count);
      for (unsigned i = 0; i < td->u.record.count; i++)
         hash_canonical_type(&tctx, mu, td->u.record.fields[i], memo);
      break;
   case MIR_TYPE_CLOSURE:
      hash_canonical_type(&tctx, mu, td->u.closure.rtype, memo);
      break;
   case MIR_TYPE_RESOLUTION:
   case MIR_TYPE_FILE:
      hash_canonical_type(&tctx, mu, td->u.base, memo);
      break;
   case MIR_TYPE_VEC2:
   case MIR_TYPE_VEC4:
      sha256_u32(&tctx, td->u.vec.size);
      sha256_u8(&tctx, td->u.vec.issigned ? 1 : 0);
      break;
   }

   uint8_t digest[32];
   sha256_final(&tctx, digest);
   memo_put(memo, type.bits, digest);
   sha256_update(ctx, digest, sizeof(digest));
}

static void hash_canonical_stamp(sha256_t *ctx, mir_unit_t *mu,
                                 mir_stamp_t stamp, mir_digest_memo_t *memo)
{
   if (mir_is_null(stamp)) {
      sha256_u8(ctx, 0);
      return;
   }

   sha256_u8(ctx, 1);

   const uint8_t *cached = memo_find(memo, stamp.bits);
   if (cached != NULL) {
      sha256_update(ctx, cached, 32);
      return;
   }

   const stamp_data_t *sd = mir_stamp_data(mu, stamp);

   sha256_t sctx;
   sha256_init(&sctx);
   sha256_u32(&sctx, (uint32_t)sd->kind);

   switch (sd->kind) {
   case _MIR_INVALID_STAMP:
      break;
   case MIR_STAMP_INT:
      sha256_u64(&sctx, (uint64_t)sd->u.intg.low);
      sha256_u64(&sctx, (uint64_t)sd->u.intg.high);
      break;
   case MIR_STAMP_REAL:
      sha256_u64(&sctx, FLOAT_BITS(sd->u.real.low));
      sha256_u64(&sctx, FLOAT_BITS(sd->u.real.high));
      break;
   case MIR_STAMP_POINTER:
      sha256_u32(&sctx, (uint32_t)sd->u.pointer.memory);
      hash_canonical_stamp(&sctx, mu, sd->u.pointer.elem, memo);
      break;
   }

   uint8_t digest[32];
   sha256_final(&sctx, digest);
   memo_put(memo, stamp.bits, digest);
   sha256_update(ctx, digest, sizeof(digest));
}

typedef struct {
   A(mir_locus_map_t) map;
   uint32_t          *htab;
   size_t             mask;
} locus_dedup_t;

static uint32_t locus_intern(locus_dedup_t *ld, object_t *locus, uint32_t node_id)
{
   if (ld->htab == NULL && ld->map.count < 16) {
      for (unsigned i = 0; i < ld->map.count; i++) {
         if (ld->map.items[i].locus == locus)
            return i;
      }
      const uint32_t idx = ld->map.count;
      APUSH(ld->map, ((mir_locus_map_t){ .locus = locus, .node_id = node_id }));
      return idx;
   }

   if (ld->htab == NULL) {
      const size_t cap = 64;
      ld->htab = xmalloc_array(cap, sizeof(uint32_t));
      memset(ld->htab, 0xff, cap * sizeof(uint32_t));
      ld->mask = cap - 1;
      for (unsigned i = 0; i < ld->map.count; i++) {
         size_t pos = mix_bits_64((uintptr_t)ld->map.items[i].locus) & ld->mask;
         while (ld->htab[pos] != UINT32_MAX)
            pos = (pos + 1) & ld->mask;
         ld->htab[pos] = i;
      }
   }
   else if ((ld->map.count + 1) * 2 > ld->mask + 1) {
      const size_t cap = (ld->mask + 1) * 2;
      uint32_t *nslots = xmalloc_array(cap, sizeof(uint32_t));
      memset(nslots, 0xff, cap * sizeof(uint32_t));
      const size_t nmask = cap - 1;
      for (unsigned i = 0; i < ld->map.count; i++) {
         size_t pos = mix_bits_64((uintptr_t)ld->map.items[i].locus) & nmask;
         while (nslots[pos] != UINT32_MAX)
            pos = (pos + 1) & nmask;
         nslots[pos] = i;
      }
      free(ld->htab);
      ld->htab = nslots;
      ld->mask = nmask;
   }

   size_t pos = mix_bits_64((uintptr_t)locus) & ld->mask;
   while (ld->htab[pos] != UINT32_MAX) {
      const uint32_t cand = ld->htab[pos];
      if (ld->map.items[cand].locus == locus)
         return cand;
      pos = (pos + 1) & ld->mask;
   }

   const uint32_t idx = ld->map.count;
   ld->htab[pos] = idx;
   APUSH(ld->map, ((mir_locus_map_t){ .locus = locus, .node_id = node_id }));
   return idx;
}

typedef struct {
   sha256_t ctx;
   uint8_t  buf[512];
   size_t   pos;
} mir_hash_buf_t;

static inline void mhb_init(mir_hash_buf_t *b)
{
   sha256_init(&b->ctx);
   b->pos = 0;
}

static inline void mhb_flush(mir_hash_buf_t *b)
{
   if (b->pos > 0) {
      sha256_update(&b->ctx, b->buf, b->pos);
      b->pos = 0;
   }
}

static inline void mhb_write(mir_hash_buf_t *b, const void *data, size_t len)
{
   if (likely(b->pos + len <= sizeof(b->buf))) {
      memcpy(b->buf + b->pos, data, len);
      b->pos += len;
      if (unlikely(b->pos >= sizeof(b->buf) - 64))
         mhb_flush(b);
   }
   else {
      mhb_flush(b);
      sha256_update(&b->ctx, data, len);
   }
}

static inline void mhb_u8(mir_hash_buf_t *b, uint8_t v)
{
   if (unlikely(b->pos + 1 > sizeof(b->buf)))
      mhb_flush(b);
   b->buf[b->pos++] = v;
}

static inline void mhb_u16(mir_hash_buf_t *b, uint16_t v)
{
   if (unlikely(b->pos + 2 > sizeof(b->buf)))
      mhb_flush(b);
   memcpy(b->buf + b->pos, &v, 2);
   b->pos += 2;
}

static inline void mhb_u32(mir_hash_buf_t *b, uint32_t v)
{
   if (unlikely(b->pos + 4 > sizeof(b->buf)))
      mhb_flush(b);
   memcpy(b->buf + b->pos, &v, 4);
   b->pos += 4;
}

static inline void mhb_u64(mir_hash_buf_t *b, uint64_t v)
{
   if (unlikely(b->pos + 8 > sizeof(b->buf)))
      mhb_flush(b);
   memcpy(b->buf + b->pos, &v, 8);
   b->pos += 8;
}

static inline void mhb_str(mir_hash_buf_t *b, const char *s)
{
   const uint32_t len = s != NULL ? (uint32_t)strlen(s) : 0;
   mhb_u32(b, len);
   if (len > 0)
      mhb_write(b, s, len);
}

static inline void mhb_final(mir_hash_buf_t *b, uint8_t out[32])
{
   mhb_flush(b);
   sha256_final(&b->ctx, out);
}

static void mhb_canonical_type(mir_hash_buf_t *b, mir_unit_t *mu,
                               mir_type_t type, mir_digest_memo_t *memo)
{
   if (mir_is_null(type)) {
      mhb_u8(b, 0);
      return;
   }

   mhb_u8(b, 1);

   const uint8_t *cached = memo_find(memo, type.bits);
   if (likely(cached != NULL)) {
      mhb_write(b, cached, 32);
      return;
   }

   sha256_t dummy;
   sha256_init(&dummy);
   hash_canonical_type(&dummy, mu, type, memo);
   cached = memo_find(memo, type.bits);
   assert(cached != NULL);
   mhb_write(b, cached, 32);
}

static void mhb_canonical_stamp(mir_hash_buf_t *b, mir_unit_t *mu,
                                mir_stamp_t stamp, mir_digest_memo_t *memo)
{
   if (mir_is_null(stamp)) {
      mhb_u8(b, 0);
      return;
   }

   mhb_u8(b, 1);

   const uint8_t *cached = memo_find(memo, stamp.bits);
   if (likely(cached != NULL)) {
      mhb_write(b, cached, 32);
      return;
   }

   sha256_t dummy;
   sha256_init(&dummy);
   hash_canonical_stamp(&dummy, mu, stamp, memo);
   cached = memo_find(memo, stamp.bits);
   assert(cached != NULL);
   mhb_write(b, cached, 32);
}

bool mir_unit_cache_hash_loci(mir_unit_t *mu, uint8_t digest[32],
                              mir_locus_map_t **loci_out,
                              unsigned *nloci_out, bool *has_loci)
{
   if (loci_out != NULL)
      *loci_out = NULL;
   if (nloci_out != NULL)
      *nloci_out = 0;
   if (has_loci != NULL)
      *has_loci = false;

   if (mu == NULL || mu->kind == MIR_UNIT_THUNK) {
      memset(digest, 0, 32);
      return false;
   }

   const bool dbg_stmts = opt_get_int(OPT_DEBUG_STMTS) != 0;

   uint32_t *node_dense = mu->num_nodes > 0
      ? xmalloc_array(mu->num_nodes, sizeof(uint32_t)) : NULL;
   if (node_dense != NULL)
      memset(node_dense, 0xff, mu->num_nodes * sizeof(uint32_t));

   uint32_t next_dense = 0;
   for (unsigned b = 0; b < mu->blocks.count; b++) {
      const block_data_t *bd = &(mu->blocks.items[b]);
      for (unsigned i = 0; i < bd->num_nodes; i++) {
         const node_id_t nid = bd->nodes[i];
         const node_data_t *nd = &(mu->nodes[nid]);
         if (nd->op == _MIR_DELETED_OP)
            continue;

         switch (nd->op) {
         case MIR_OP_VAR_UPREF:
         case MIR_OP_LINK_VAR:
         case MIR_OP_STMT_PROBE:
            free(node_dense);
            memset(digest, 0, 32);
            return false;

         case MIR_OP_CONTEXT_UPREF:
            {
               int64_t hops = 0;
               const mir_value_t *args = mir_get_args(mu, nd);
               if (nd->nargs < 1 || !mir_get_const(mu, args[0], &hops)
                   || hops > 0) {
                  free(node_dense);
                  memset(digest, 0, 32);
                  return false;
               }
            }
            break;

         default:
            break;
         }

         node_dense[nid] = next_dense++;
      }
   }

   mir_digest_memo_t type_memo = {};
   mir_digest_memo_t stamp_memo = {};
   locus_dedup_t loci = { .map = AINIT };

   mir_hash_buf_t hb;
   mhb_init(&hb);

   static const char domain[] = "NVC_MIR_HASH_V1";
   mhb_write(&hb, domain, sizeof(domain) - 1);

   mhb_u8(&hb, (uint8_t)mu->kind);
   mhb_u8(&hb, mu->parent != NULL ? 1 : 0);

   object_t *obj = mu->object;
   tree_t tree = obj != NULL ? tree_from_object(obj) : NULL;
   const uint8_t vhdl_only = (tree != NULL
      && (mu->kind == MIR_UNIT_PROCESS
          || tree_kind(tree) == T_FUNC_BODY
          || tree_kind(tree) == T_PROC_BODY
          || tree_kind(tree) == T_PACKAGE
          || tree_kind(tree) == T_PACK_BODY
          || tree_kind(tree) == T_PACK_INST
          || tree_kind(tree) == T_PROT_BODY)) ? 1 : 0;
   mhb_u8(&hb, vhdl_only);
   mhb_u8(&hb, dbg_stmts ? 1 : 0);

   mhb_canonical_type(&hb, mu, mu->result, &type_memo);

   mhb_u32(&hb, mu->params.count);
   for (unsigned i = 0; i < mu->params.count; i++) {
      const param_data_t *pd = &(mu->params.items[i]);
      mhb_canonical_type(&hb, mu, pd->type, &type_memo);
      mhb_canonical_stamp(&hb, mu, pd->stamp, &stamp_memo);
      if (dbg_stmts)
         mhb_str(&hb, pd->name != NULL ? istr(pd->name) : "");
   }

   mhb_u32(&hb, mu->vars.count);
   for (unsigned i = 0; i < mu->vars.count; i++) {
      const var_data_t *vd = &(mu->vars.items[i]);
      mhb_canonical_type(&hb, mu, vd->type, &type_memo);
      mhb_canonical_stamp(&hb, mu, vd->stamp, &stamp_memo);
      mhb_u32(&hb, (uint32_t)vd->flags);
      if (dbg_stmts)
         mhb_str(&hb, vd->name != NULL ? istr(vd->name) : "");
   }

   const uint8_t have_vregs = (mu->vregs != NULL) ? 1 : 0;
   mhb_u8(&hb, have_vregs);
   mhb_u32(&hb, mu->blocks.count);

   for (unsigned b = 0; b < mu->blocks.count; b++) {
      const block_data_t *bd = &(mu->blocks.items[b]);
      mhb_u32(&hb, bd->num_nodes);

      for (unsigned i = 0; i < bd->num_nodes; i++) {
         const node_id_t nid = bd->nodes[i];
         const node_data_t *nd = &(mu->nodes[nid]);
         if (nd->op == _MIR_DELETED_OP)
            continue;

         mhb_u32(&hb, (uint32_t)nd->op);
         mhb_canonical_type(&hb, mu, nd->type, &type_memo);
         mhb_canonical_stamp(&hb, mu, nd->stamp, &stamp_memo);
         mhb_u32(&hb, nd->nargs);

         if (have_vregs) {
            mhb_u32(&hb, mu->vregs[nid].first);
            mhb_u16(&hb, mu->vregs[nid].width);
         }

         const mir_value_t *args = mir_get_args(mu, nd);
         for (unsigned a = 0; a < nd->nargs; a++) {
            const mir_value_t arg = args[a];
            mhb_u8(&hb, (uint8_t)arg.tag);

            switch (arg.tag) {
            case MIR_TAG_NULL:
            case MIR_TAG_COMMENT:
               break;
            case MIR_TAG_BLOCK:
            case MIR_TAG_PARAM:
            case MIR_TAG_VAR:
            case MIR_TAG_ENUM:
               mhb_u32(&hb, arg.id);
               break;
            case MIR_TAG_CONST:
               {
                  int64_t cval = 0;
                  mir_get_const(mu, arg, &cval);
                  mhb_u64(&hb, (uint64_t)cval);
               }
               break;
            case MIR_TAG_NODE:
               assert(arg.id < mu->num_nodes);
               assert(node_dense[arg.id] != UINT32_MAX);
               mhb_u32(&hb, node_dense[arg.id]);
               break;
            case MIR_TAG_LINKAGE:
            case MIR_TAG_EXTVAR:
               {
                  ident_t sym = mir_get_name(mu, arg);
                  mhb_str(&hb, sym != NULL ? istr(sym) : "");
               }
               break;
            case MIR_TAG_TYPE:
               mhb_canonical_type(&hb, mu, (mir_type_t){ .bits = arg.bits },
                                  &type_memo);
               break;
            case MIR_TAG_STAMP:
               mhb_canonical_stamp(&hb, mu, (mir_stamp_t){ .bits = arg.bits },
                                   &stamp_memo);
               break;
            }
         }

         switch (nd->op) {
         case MIR_OP_CONST:
            mhb_u64(&hb, (uint64_t)nd->iconst);
            break;
         case MIR_OP_CONST_REAL:
            mhb_u64(&hb, FLOAT_BITS(nd->dconst));
            break;
         case MIR_OP_CONST_VEC:
            mhb_u64(&hb, nd->bits[0]);
            mhb_u64(&hb, nd->bits[1]);
            break;
         case MIR_OP_CONST_BYTES:
            mhb_u64(&hb, nd->bits[1]);
            if (nd->bits[1] > 0)
               mhb_write(&hb, (const void *)(uintptr_t)nd->bits[0],
                         (size_t)nd->bits[1]);
            break;
         case MIR_OP_DEBUG_LOCUS:
            {
               const uint32_t lidx = locus_intern(&loci, nd->locus, nid);
               mhb_u32(&hb, lidx);

               tree_t where = nd->locus != NULL
                  ? tree_from_object(nd->locus) : NULL;
               const uint8_t wraps = (where != NULL && tree_kind(where) == T_FCALL
                  && (tree_flags(where) & TREE_F_WRAP_OVERFLOW)) ? 1 : 0;
               mhb_u8(&hb, wraps);
            }
            break;
         default:
            break;
         }
      }
   }

   mhb_final(&hb, digest);

   if (has_loci != NULL)
      *has_loci = loci.map.count > 0;

   free(loci.htab);
   if (loci_out != NULL && loci.map.count > 0) {
      *loci_out = loci.map.items;
      if (nloci_out != NULL)
         *nloci_out = loci.map.count;
   }
   else {
      ACLEAR(loci.map);
      if (nloci_out != NULL)
         *nloci_out = 0;
   }

   free(node_dense);
   free(type_memo.slots);
   free(stamp_memo.slots);
   return true;
}

bool mir_unit_cache_hash(mir_unit_t *mu, uint8_t digest[32], bool *has_loci)
{
   return mir_unit_cache_hash_loci(mu, digest, NULL, NULL, has_loci);
}

bool mir_get_locus_by_id(mir_unit_t *mu, uint32_t node_id, object_t **out)
{
   if (mu == NULL || node_id >= mu->num_nodes)
      return false;

   const node_data_t *nd = &(mu->nodes[node_id]);
   if (nd->op != MIR_OP_DEBUG_LOCUS)
      return false;

   *out = nd->locus;
   return true;
}

void mir_eval_scratch_free(mir_eval_scratch_t *scratch)
{
   free(scratch->vals);
   free(scratch->cpool);
   scratch->vals = NULL;
   scratch->val_cap = 0;
   scratch->cpool = NULL;
   scratch->cpool_cap = 0;
}

static inline uint64_t svcore_u64_mask(unsigned bits)
{
   return bits >= 64 ? ~UINT64_C(0) : ((UINT64_C(1) << bits) - 1);
}

static inline int64_t svcore_sext(uint64_t v, unsigned bits)
{
   if (bits == 0 || bits >= 64)
      return (int64_t)v;
   const unsigned sh = 64u - bits;
   return ((int64_t)(v << sh)) >> sh;
}

static inline unsigned svcore_repr_bytes(mir_repr_t repr)
{
   switch (repr) {
   case MIR_REPR_U1:
   case MIR_REPR_I8:
   case MIR_REPR_U8:  return 1;
   case MIR_REPR_I16:
   case MIR_REPR_U16: return 2;
   case MIR_REPR_I32:
   case MIR_REPR_U32: return 4;
   case MIR_REPR_I64:
   case MIR_REPR_U64: return 8;
   default:           return 0;
   }
}

static inline unsigned svcore_repr_bits(mir_repr_t repr)
{
   switch (repr) {
   case MIR_REPR_U1:  return 1;
   case MIR_REPR_I8:
   case MIR_REPR_U8:  return 8;
   case MIR_REPR_I16:
   case MIR_REPR_U16: return 16;
   case MIR_REPR_I32:
   case MIR_REPR_U32: return 32;
   case MIR_REPR_I64:
   case MIR_REPR_U64: return 64;
   default:           return 0;
   }
}

static inline bool svcore_repr_signed(mir_repr_t repr)
{
   switch (repr) {
   case MIR_REPR_I8:
   case MIR_REPR_I16:
   case MIR_REPR_I32:
   case MIR_REPR_I64:
      return true;
   default:
      return false;
   }
}

static bool svcore_scalar_type_ok(mir_unit_t *mu, mir_type_t type,
                                  unsigned *out_bytes)
{
   if (mir_is_null(type))
      return false;
   const type_data_t *td = mir_type_data(mu, type);
   switch (td->class) {
   case MIR_TYPE_INT:
   case MIR_TYPE_OFFSET:
      {
         const unsigned b = svcore_repr_bytes(td->repr);
         if (b == 0)
            return false;
         if (out_bytes) *out_bytes = b;
         return true;
      }
   case MIR_TYPE_POINTER:
      if (out_bytes) *out_bytes = sizeof(void *);
      return true;
   case MIR_TYPE_VEC2:
      if (td->u.vec.size == 0 || td->u.vec.size > 64)
         return false;
      if (out_bytes) *out_bytes = sizeof(uint64_t);
      return true;
   default:
      return false;
   }
}

static inline uint64_t svcore_eval_val(const uint64_t *vals,
                                       const uint64_t *vars,
                                       const int64_t *args,
                                       mir_value_t v)
{
   switch (v.tag) {
   case MIR_TAG_NODE:
      return vals[v.id];
   case MIR_TAG_CONST:
      return (uint64_t)((int64_t)v.id - (1 << (_MIR_ID_BITS - 1)));
   case MIR_TAG_PARAM:
      return (uint64_t)args[v.id];
   case MIR_TAG_VAR:
      return (uint64_t)(uintptr_t)&vars[v.id];
   default:
      return 0;
   }
}

bool mir_eval_svcore(mir_unit_t *mu, mir_eval_scratch_t *scratch,
                     int64_t *args, uint8_t *state_io)
{
   uint8_t state = state_io != NULL ? *state_io : 0;
   if (state == 3)
      return false;

   size_t cpool_need = 0;
   bool has_const_array = (state == 2);

   if (state == 0) {
      if (mu->kind != MIR_UNIT_FUNCTION || mir_is_null(mu->result)
          || mu->blocks.count == 0 || mu->params.count > 16
          || mu->vars.count > 64) {
         if (state_io != NULL) *state_io = 3;
         return false;
      }

      const type_data_t *rtd = mir_type_data(mu, mu->result);
      if (rtd->class != MIR_TYPE_OFFSET && rtd->class != MIR_TYPE_INT) {
         if (state_io != NULL) *state_io = 3;
         return false;
      }

      for (unsigned i = 0; i < mu->params.count; i++) {
         if (!svcore_scalar_type_ok(mu, mu->params.items[i].type, NULL)) {
            if (state_io != NULL) *state_io = 3;
            return false;
         }
      }
      for (unsigned i = 0; i < mu->vars.count; i++) {
         if (!svcore_scalar_type_ok(mu, mu->vars.items[i].type, NULL)) {
            if (state_io != NULL) *state_io = 3;
            return false;
         }
      }

      // Pass 1 (once per unit): validate every op/type before any store.
      for (unsigned b = 0; b < mu->blocks.count; b++) {
         const block_data_t *bd = &mu->blocks.items[b];
         unsigned phi_run = 0;
         for (unsigned i = 0; i < bd->num_nodes; i++) {
            const node_data_t *n = &mu->nodes[bd->nodes[i]];
            if (n->op == MIR_OP_PHI) {
               if (++phi_run > 32) {
                  if (state_io != NULL) *state_io = 3;
                  return false;
               }
            }
            else
               phi_run = 0;

            bool ok = true;
            switch (n->op) {
            case MIR_OP_COMMENT:
            case MIR_OP_CONSUME:
            case MIR_OP_JUMP:
            case MIR_OP_COND:
               break;
            case MIR_OP_RETURN:
               ok = (n->nargs == 1);
               break;
            case MIR_OP_CONST:
               ok = svcore_scalar_type_ok(mu, n->type, NULL);
               break;
            case MIR_OP_CONST_VEC:
               {
                  const type_data_t *td = mir_type_data(mu, n->type);
                  ok = (td->class == MIR_TYPE_VEC2 && td->u.vec.size <= 64);
               }
               break;
            case MIR_OP_CONST_ARRAY:
               {
                  const type_data_t *td = mir_type_data(mu, n->type);
                  unsigned esz = 0;
                  if (td->class != MIR_TYPE_CARRAY || n->nargs < td->u.carray.size
                      || !svcore_scalar_type_ok(mu, td->u.carray.elem, &esz)) {
                     ok = false;
                     break;
                  }
                  const mir_value_t *na = mir_get_args(mu, n);
                  for (unsigned k = 0; k < td->u.carray.size; k++) {
                     const mir_value_t ev = na[k];
                     if (ev.tag == MIR_TAG_CONST)
                        continue;
                     if (ev.tag != MIR_TAG_NODE) {
                        ok = false;
                        break;
                     }
                     const mir_op_t eop = mu->nodes[ev.id].op;
                     if (eop != MIR_OP_CONST && eop != MIR_OP_CONST_VEC) {
                        ok = false;
                        break;
                     }
                  }
                  if (ok) {
                     cpool_need = ALIGN_UP(cpool_need, esz)
                        + (size_t)esz * td->u.carray.size;
                     has_const_array = true;
                  }
               }
               break;
            case MIR_OP_ADDRESS_OF:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  ok = (n->nargs >= 1 && na[0].tag == MIR_TAG_NODE
                        && mu->nodes[na[0].id].op == MIR_OP_CONST_ARRAY);
               }
               break;
            case MIR_OP_LOAD:
               ok = svcore_scalar_type_ok(mu, n->type, NULL);
               break;
            case MIR_OP_STORE:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  if (n->nargs < 2) {
                     ok = false;
                     break;
                  }
                  const type_data_t *ptd =
                     mir_type_data(mu, mir_get_type(mu, na[0]));
                  ok = (ptd->class == MIR_TYPE_POINTER
                        && svcore_scalar_type_ok(mu, ptd->u.pointer, NULL));
               }
               break;
            case MIR_OP_ARRAY_REF:
               {
                  const type_data_t *td = mir_type_data(mu, n->type);
                  ok = (td->class == MIR_TYPE_POINTER
                        && svcore_scalar_type_ok(mu, td->u.pointer, NULL));
               }
               break;
            case MIR_OP_CAST:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  ok = (n->nargs >= 1
                        && svcore_scalar_type_ok(mu, n->type, NULL)
                        && (na[0].tag == MIR_TAG_CONST
                            || svcore_scalar_type_ok(mu, mir_get_type(mu, na[0]),
                                                     NULL)));
               }
               break;
            case MIR_OP_ADD:
            case MIR_OP_SUB:
            case MIR_OP_MUL:
            case MIR_OP_DIV:
            case MIR_OP_REM:
            case MIR_OP_NEG:
            case MIR_OP_AND:
            case MIR_OP_OR:
            case MIR_OP_XOR:
            case MIR_OP_NOT:
            case MIR_OP_SELECT:
            case MIR_OP_PHI:
               ok = svcore_scalar_type_ok(mu, n->type, NULL);
               break;
            case MIR_OP_CMP:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  ok = (n->nargs >= 3
                        && (na[1].tag == MIR_TAG_CONST
                            || svcore_scalar_type_ok(mu, mir_get_type(mu, na[1]),
                                                     NULL)));
               }
               break;
            case MIR_OP_TEST:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  if (n->nargs < 1 || na[0].tag == MIR_TAG_CONST) {
                     ok = false;
                     break;
                  }
                  const type_data_t *td =
                     mir_type_data(mu, mir_get_type(mu, na[0]));
                  ok = (td->class == MIR_TYPE_VEC2 && td->u.vec.size <= 64);
               }
               break;
            case MIR_OP_BINARY:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  if (n->nargs < 3 || na[0].tag != MIR_TAG_ENUM
                      || na[1].tag == MIR_TAG_CONST) {
                     ok = false;
                     break;
                  }
                  const type_data_t *rtd2 = mir_type_data(mu, n->type);
                  const type_data_t *ltd =
                     mir_type_data(mu, mir_get_type(mu, na[1]));
                  if (rtd2->class != MIR_TYPE_VEC2 || rtd2->u.vec.size > 64
                      || ltd->class != MIR_TYPE_VEC2 || ltd->u.vec.size > 64) {
                     ok = false;
                     break;
                  }
                  switch ((mir_vec_op_t)na[0].id) {
                  case MIR_VEC_BIT_AND:
                  case MIR_VEC_BIT_OR:
                  case MIR_VEC_BIT_XOR:
                  case MIR_VEC_ADD:
                  case MIR_VEC_SUB:
                  case MIR_VEC_MUL:
                  case MIR_VEC_SLL:
                  case MIR_VEC_SRL:
                  case MIR_VEC_SRA:
                  case MIR_VEC_LT:
                  case MIR_VEC_LEQ:
                  case MIR_VEC_GT:
                  case MIR_VEC_GEQ:
                  case MIR_VEC_LOG_EQ:
                  case MIR_VEC_LOG_NEQ:
                  case MIR_VEC_CASE_EQ:
                  case MIR_VEC_CASE_NEQ:
                     break;
                  default:
                     ok = false;
                     break;
                  }
               }
               break;
            case MIR_OP_UNARY:
               {
                  const mir_value_t *na = mir_get_args(mu, n);
                  if (n->nargs < 2 || na[0].tag != MIR_TAG_ENUM
                      || na[1].tag == MIR_TAG_CONST) {
                     ok = false;
                     break;
                  }
                  const type_data_t *rtd2 = mir_type_data(mu, n->type);
                  const type_data_t *ltd =
                     mir_type_data(mu, mir_get_type(mu, na[1]));
                  if (rtd2->class != MIR_TYPE_VEC2 || rtd2->u.vec.size > 64
                      || ltd->class != MIR_TYPE_VEC2 || ltd->u.vec.size > 64) {
                     ok = false;
                     break;
                  }
                  switch ((mir_vec_op_t)na[0].id) {
                  case MIR_VEC_BIT_NOT:
                  case MIR_VEC_LOG_NOT:
                  case MIR_VEC_SUB:
                  case MIR_VEC_BIT_AND:
                  case MIR_VEC_BIT_OR:
                  case MIR_VEC_BIT_XOR:
                     break;
                  default:
                     ok = false;
                     break;
                  }
               }
               break;
            default:
               ok = false;
               break;
            }
            if (!ok) {
               if (state_io != NULL) *state_io = 3;
               return false;
            }
         }
      }

      state = has_const_array ? 2 : 1;
      if (state_io != NULL) *state_io = state;
   }
   else if (has_const_array) {
      for (unsigned b = 0; b < mu->blocks.count; b++) {
         const block_data_t *bd = &mu->blocks.items[b];
         for (unsigned i = 0; i < bd->num_nodes; i++) {
            const node_data_t *n = &mu->nodes[bd->nodes[i]];
            if (n->op == MIR_OP_CONST_ARRAY) {
               const type_data_t *td = mir_type_data(mu, n->type);
               unsigned esz = 0;
               svcore_scalar_type_ok(mu, td->u.carray.elem, &esz);
               cpool_need = ALIGN_UP(cpool_need, esz)
                  + (size_t)esz * td->u.carray.size;
            }
         }
      }
   }

   if (mu->num_nodes > scratch->val_cap) {
      const unsigned ncap = MAX(256u, MAX(mu->num_nodes, scratch->val_cap * 2u));
      scratch->vals = xrealloc_array(scratch->vals, ncap, sizeof(uint64_t));
      scratch->val_cap = ncap;
   }
   uint64_t *vals = scratch->vals;

   if (has_const_array && cpool_need > 0) {
      if (cpool_need > scratch->cpool_cap) {
         const size_t ncap = MAX(256u, MAX(cpool_need, scratch->cpool_cap * 2));
         scratch->cpool = xrealloc(scratch->cpool, ncap);
         scratch->cpool_cap = ncap;
      }
      size_t off = 0;
      for (unsigned b = 0; b < mu->blocks.count; b++) {
         const block_data_t *bd = &mu->blocks.items[b];
         for (unsigned i = 0; i < bd->num_nodes; i++) {
            const node_id_t nid = bd->nodes[i];
            const node_data_t *n = &mu->nodes[nid];
            if (n->op == MIR_OP_CONST_ARRAY) {
               const type_data_t *td = mir_type_data(mu, n->type);
               unsigned esz = 0;
               svcore_scalar_type_ok(mu, td->u.carray.elem, &esz);
               off = ALIGN_UP(off, esz);
               unsigned char *p = scratch->cpool + off;
               vals[nid] = (uint64_t)(uintptr_t)p;
               const mir_value_t *na = mir_get_args(mu, n);
               for (unsigned k = 0; k < td->u.carray.size; k++, p += esz) {
                  const mir_value_t ev = na[k];
                  uint64_t cv = 0;
                  if (ev.tag == MIR_TAG_CONST)
                     cv = (uint64_t)((int64_t)ev.id - (1 << (_MIR_ID_BITS - 1)));
                  else if (ev.tag == MIR_TAG_NODE) {
                     const node_data_t *en = &mu->nodes[ev.id];
                     cv = (en->op == MIR_OP_CONST_VEC)
                        ? en->bits[0] : (uint64_t)en->iconst;
                  }
                  memcpy(p, &cv, esz);
               }
               off += (size_t)esz * td->u.carray.size;
            }
            else if (n->op == MIR_OP_ADDRESS_OF) {
               const mir_value_t *na = mir_get_args(mu, n);
               vals[nid] = vals[na[0].id];
            }
         }
      }
   }

   uint64_t vars[64] = {0};
   unsigned cur_bb = 0;
   unsigned prev_bb = UINT32_MAX;

   // Cache the canonical svcore u64 / u64* type IDs so hot ops skip mir_type_data()
   mir_type_t fast_u64 = MIR_NULL_TYPE, fast_u64p = MIR_NULL_TYPE;
   if (mu->params.count > 0) {
      const mir_type_t p0 = mu->params.items[0].type;
      const type_data_t *p0td = mir_type_data(mu, p0);
      if (p0td->class == MIR_TYPE_POINTER) {
         const type_data_t *etd = mir_type_data(mu, p0td->u.pointer);
         if (etd->class == MIR_TYPE_VEC2 && etd->u.vec.size == 64
             && !etd->u.vec.issigned) {
            fast_u64p = p0;
            fast_u64 = p0td->u.pointer;
         }
      }
   }
   const node_data_t *const nodes = mu->nodes;
   const mir_value_t *const argspill = mu->argspill;

   for (;;) {
      const block_data_t *bd = &mu->blocks.items[cur_bb];
      unsigned i = 0;

      // Evaluate any leading PHI nodes simultaneously using prev_bb.
      if (i < bd->num_nodes && mu->nodes[bd->nodes[i]].op == MIR_OP_PHI) {
         uint64_t phi_tmp[32];
         node_id_t phi_ids[32];
         unsigned nphi = 0;
         while (i < bd->num_nodes && mu->nodes[bd->nodes[i]].op == MIR_OP_PHI) {
            const node_id_t nid = bd->nodes[i++];
            const node_data_t *n = &mu->nodes[nid];
            const mir_value_t *na = mir_get_args(mu, n);
            uint64_t pv = 0;
            for (unsigned k = 0; k + 1 < n->nargs; k += 2) {
               if (na[k].id == prev_bb) {
                  pv = svcore_eval_val(vals, vars, args, na[k + 1]);
                  break;
               }
            }
            phi_ids[nphi] = nid;
            phi_tmp[nphi] = pv;
            nphi++;
         }
         for (unsigned k = 0; k < nphi; k++)
            vals[phi_ids[k]] = phi_tmp[k];
      }

      for (; i < bd->num_nodes; i++) {
         const node_id_t nid = bd->nodes[i];
         const node_data_t *n = &nodes[nid];
         const mir_value_t *na = (n->nargs <= MIR_INLINE_ARGS)
            ? n->args : (argspill + n->spilloff);

         switch (n->op) {
         case MIR_OP_COMMENT:
         case MIR_OP_CONSUME:
         case MIR_OP_CONST_ARRAY:
         case MIR_OP_ADDRESS_OF:
            break;
         case MIR_OP_CONST:
            vals[nid] = (uint64_t)n->iconst;
            break;
         case MIR_OP_CONST_VEC:
            vals[nid] = n->bits[0];
            break;
         case MIR_OP_LOAD:
            {
               const void *ptr = (const void *)(uintptr_t)
                  svcore_eval_val(vals, vars, args, na[0]);
               if (likely(n->type.bits == fast_u64.bits
                          || n->type.bits == fast_u64p.bits)) {
                  uint64_t v;
                  memcpy(&v, ptr, 8);
                  vals[nid] = v;
                  break;
               }
               const type_data_t *td = mir_type_data(mu, n->type);
               if (td->class == MIR_TYPE_INT || td->class == MIR_TYPE_OFFSET) {
                  switch (td->repr) {
                  case MIR_REPR_U1:
                  case MIR_REPR_U8:
                     vals[nid] = *(const uint8_t *)ptr;
                     break;
                  case MIR_REPR_I8:
                     vals[nid] = (uint64_t)(int64_t)*(const int8_t *)ptr;
                     break;
                  case MIR_REPR_U16:
                     { uint16_t v; memcpy(&v, ptr, 2); vals[nid] = v; }
                     break;
                  case MIR_REPR_I16:
                     { int16_t v; memcpy(&v, ptr, 2); vals[nid] = (uint64_t)(int64_t)v; }
                     break;
                  case MIR_REPR_U32:
                     { uint32_t v; memcpy(&v, ptr, 4); vals[nid] = v; }
                     break;
                  case MIR_REPR_I32:
                     { int32_t v; memcpy(&v, ptr, 4); vals[nid] = (uint64_t)(int64_t)v; }
                     break;
                  default:
                     { uint64_t v; memcpy(&v, ptr, 8); vals[nid] = v; }
                     break;
                  }
               }
               else {
                  uint64_t v;
                  memcpy(&v, ptr, 8);
                  vals[nid] = v;
               }
            }
            break;
         case MIR_OP_STORE:
            {
               void *ptr = (void *)(uintptr_t)
                  svcore_eval_val(vals, vars, args, na[0]);
               const uint64_t v = svcore_eval_val(vals, vars, args, na[1]);
               if (likely(na[0].tag == MIR_TAG_NODE
                          && nodes[na[0].id].type.bits == fast_u64p.bits)) {
                  memcpy(ptr, &v, 8);
                  break;
               }
               const type_data_t *ptd = mir_type_data(mu, mir_get_type(mu, na[0]));
               const type_data_t *etd = mir_type_data(mu, ptd->u.pointer);
               unsigned sz = 8;
               if (etd->class == MIR_TYPE_INT || etd->class == MIR_TYPE_OFFSET)
                  sz = svcore_repr_bytes(etd->repr);
               memcpy(ptr, &v, sz);
            }
            break;
         case MIR_OP_ARRAY_REF:
            {
               const uintptr_t base = (uintptr_t)
                  svcore_eval_val(vals, vars, args, na[0]);
               const int64_t idx = (int64_t)
                  svcore_eval_val(vals, vars, args, na[1]);
               if (likely(n->type.bits == fast_u64p.bits)) {
                  vals[nid] = (uint64_t)(base + (intptr_t)idx * 8);
                  break;
               }
               const type_data_t *td = mir_type_data(mu, n->type);
               unsigned esz = 8;
               svcore_scalar_type_ok(mu, td->u.pointer, &esz);
               vals[nid] = (uint64_t)(base + (intptr_t)idx * (intptr_t)esz);
            }
            break;
         case MIR_OP_CAST:
            {
               uint64_t v = svcore_eval_val(vals, vars, args, na[0]);
               const type_data_t *dtd = mir_type_data(mu, n->type);
               if (dtd->class == MIR_TYPE_VEC2) {
                  const unsigned rsz = dtd->u.vec.size;
                  const bool is_const = (na[0].tag == MIR_TAG_CONST);
                  bool asigned = true;
                  unsigned asz = 64;
                  mir_class_t aclass = MIR_TYPE_OFFSET;
                  if (!is_const) {
                     const type_data_t *atd = mir_type_data(mu, mir_get_type(mu, na[0]));
                     aclass = atd->class;
                     if (aclass == MIR_TYPE_INT || aclass == MIR_TYPE_OFFSET) {
                        asigned = svcore_repr_signed(atd->repr);
                        asz = svcore_repr_bits(atd->repr);
                     }
                     else if (aclass == MIR_TYPE_POINTER) {
                        asigned = false;
                        asz = 64;
                     }
                     else {
                        asigned = atd->u.vec.issigned;
                        asz = atd->u.vec.size;
                     }
                  }
                  if (asigned && asz < 64)
                     v = (uint64_t)svcore_sext(v, asz) & svcore_u64_mask(rsz);
                  if (aclass == MIR_TYPE_INT && !asigned && asz < 64)
                     v &= svcore_u64_mask(MIN(asz, rsz));
                  if (rsz < asz)
                     v &= svcore_u64_mask(rsz);
               }
               else if ((dtd->class == MIR_TYPE_INT || dtd->class == MIR_TYPE_OFFSET)
                        && na[0].tag != MIR_TAG_CONST) {
                  const type_data_t *atd = mir_type_data(mu, mir_get_type(mu, na[0]));
                  if (atd->class == MIR_TYPE_VEC2 && atd->u.vec.issigned
                      && atd->u.vec.size < 64)
                     v = (uint64_t)svcore_sext(v, atd->u.vec.size);
               }
               vals[nid] = v;
            }
            break;
         case MIR_OP_ADD:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               + svcore_eval_val(vals, vars, args, na[1]);
            break;
         case MIR_OP_SUB:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               - svcore_eval_val(vals, vars, args, na[1]);
            break;
         case MIR_OP_MUL:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               * svcore_eval_val(vals, vars, args, na[1]);
            break;
         case MIR_OP_DIV:
            {
               const int64_t l = (int64_t)svcore_eval_val(vals, vars, args, na[0]);
               const int64_t r = (int64_t)svcore_eval_val(vals, vars, args, na[1]);
               if (r == 0)
                  vals[nid] = 0;
               else if (l == INT64_MIN && r == -1)
                  vals[nid] = (uint64_t)INT64_MIN;
               else
                  vals[nid] = (uint64_t)(l / r);
            }
            break;
         case MIR_OP_REM:
            {
               const int64_t l = (int64_t)svcore_eval_val(vals, vars, args, na[0]);
               const int64_t r = (int64_t)svcore_eval_val(vals, vars, args, na[1]);
               if (r == 0 || (l == INT64_MIN && r == -1))
                  vals[nid] = 0;
               else
                  vals[nid] = (uint64_t)(l % r);
            }
            break;
         case MIR_OP_NEG:
            vals[nid] = (uint64_t)(-(int64_t)svcore_eval_val(vals, vars, args, na[0]));
            break;
         case MIR_OP_AND:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               & svcore_eval_val(vals, vars, args, na[1]);
            break;
         case MIR_OP_OR:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               | svcore_eval_val(vals, vars, args, na[1]);
            break;
         case MIR_OP_XOR:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               ^ svcore_eval_val(vals, vars, args, na[1]);
            break;
         case MIR_OP_NOT:
            vals[nid] = !svcore_eval_val(vals, vars, args, na[0]);
            break;
         case MIR_OP_CMP:
            {
               const int64_t l = (int64_t)svcore_eval_val(vals, vars, args, na[1]);
               const int64_t r = (int64_t)svcore_eval_val(vals, vars, args, na[2]);
               switch ((mir_cmp_t)na[0].id) {
               case MIR_CMP_EQ:  vals[nid] = (l == r); break;
               case MIR_CMP_NEQ: vals[nid] = (l != r); break;
               case MIR_CMP_LT:  vals[nid] = (l <  r); break;
               case MIR_CMP_GT:  vals[nid] = (l >  r); break;
               case MIR_CMP_LEQ: vals[nid] = (l <= r); break;
               case MIR_CMP_GEQ: vals[nid] = (l >= r); break;
               }
            }
            break;
         case MIR_OP_TEST:
            vals[nid] = (svcore_eval_val(vals, vars, args, na[0]) != 0);
            break;
         case MIR_OP_SELECT:
            vals[nid] = svcore_eval_val(vals, vars, args, na[0])
               ? svcore_eval_val(vals, vars, args, na[1])
               : svcore_eval_val(vals, vars, args, na[2]);
            break;
         case MIR_OP_BINARY:
            {
               const mir_vec_op_t vop = (mir_vec_op_t)na[0].id;
               const uint64_t l = svcore_eval_val(vals, vars, args, na[1]);
               const uint64_t r = svcore_eval_val(vals, vars, args, na[2]);
               if (likely(na[1].tag == MIR_TAG_NODE
                          && nodes[na[1].id].type.bits == fast_u64.bits)) {
                  uint64_t res = 0;
                  switch (vop) {
                  case MIR_VEC_BIT_AND: res = l & r; break;
                  case MIR_VEC_BIT_OR:  res = l | r; break;
                  case MIR_VEC_BIT_XOR: res = l ^ r; break;
                  case MIR_VEC_ADD:     res = l + r; break;
                  case MIR_VEC_SUB:     res = l - r; break;
                  case MIR_VEC_MUL:     res = l * r; break;
                  case MIR_VEC_SLL:     res = r < 64 ? (l << r) : 0; break;
                  case MIR_VEC_SRL:     res = r < 64 ? (l >> r) : 0; break;
                  case MIR_VEC_SRA:
                     res = r < 64 ? (uint64_t)((int64_t)l >> r)
                        : ((int64_t)l < 0 ? ~UINT64_C(0) : 0);
                     break;
                  case MIR_VEC_LT:      res = (l < r); break;
                  case MIR_VEC_LEQ:     res = (l <= r); break;
                  case MIR_VEC_GT:      res = (l > r); break;
                  case MIR_VEC_GEQ:     res = (l >= r); break;
                  case MIR_VEC_LOG_EQ:
                  case MIR_VEC_CASE_EQ: res = (l == r); break;
                  case MIR_VEC_LOG_NEQ:
                  case MIR_VEC_CASE_NEQ: res = (l != r); break;
                  default:              should_not_reach_here();
                  }
                  vals[nid] = res;
                  break;
               }
               const type_data_t *ltd = mir_type_data(mu, mir_get_type(mu, na[1]));
               const unsigned sz = ltd->u.vec.size;
               const bool issigned = ltd->u.vec.issigned;
               const uint64_t mask = svcore_u64_mask(sz);
               uint64_t res = 0;
               switch (vop) {
               case MIR_VEC_BIT_AND: res = (l & r) & mask; break;
               case MIR_VEC_BIT_OR:  res = (l | r) & mask; break;
               case MIR_VEC_BIT_XOR: res = (l ^ r) & mask; break;
               case MIR_VEC_ADD:     res = (l + r) & mask; break;
               case MIR_VEC_SUB:     res = (l - r) & mask; break;
               case MIR_VEC_MUL:     res = (l * r) & mask; break;
               case MIR_VEC_SLL:     res = (r < 64 ? (l << r) : 0) & mask; break;
               case MIR_VEC_SRL:     res = (r < 64 ? ((l & mask) >> r) : 0) & mask; break;
               case MIR_VEC_SRA:
                  {
                     const int64_t sl = svcore_sext(l, sz);
                     res = (r < 64 ? (uint64_t)(sl >> r)
                            : (sl < 0 ? ~UINT64_C(0) : 0)) & mask;
                  }
                  break;
               case MIR_VEC_LT:
                  res = issigned ? (svcore_sext(l, sz) < svcore_sext(r, sz))
                                 : ((l & mask) < (r & mask));
                  break;
               case MIR_VEC_LEQ:
                  res = issigned ? (svcore_sext(l, sz) <= svcore_sext(r, sz))
                                 : ((l & mask) <= (r & mask));
                  break;
               case MIR_VEC_GT:
                  res = issigned ? (svcore_sext(l, sz) > svcore_sext(r, sz))
                                 : ((l & mask) > (r & mask));
                  break;
               case MIR_VEC_GEQ:
                  res = issigned ? (svcore_sext(l, sz) >= svcore_sext(r, sz))
                                 : ((l & mask) >= (r & mask));
                  break;
               case MIR_VEC_LOG_EQ:
               case MIR_VEC_CASE_EQ:
                  res = ((l & mask) == (r & mask));
                  break;
               case MIR_VEC_LOG_NEQ:
               case MIR_VEC_CASE_NEQ:
                  res = ((l & mask) != (r & mask));
                  break;
               default:
                  should_not_reach_here();
               }
               vals[nid] = res;
            }
            break;
         case MIR_OP_UNARY:
            {
               const mir_vec_op_t vop = (mir_vec_op_t)na[0].id;
               if (likely(na[1].tag == MIR_TAG_NODE
                          && nodes[na[1].id].type.bits == fast_u64.bits)) {
                  const uint64_t a = svcore_eval_val(vals, vars, args, na[1]);
                  switch (vop) {
                  case MIR_VEC_BIT_NOT: vals[nid] = ~a; break;
                  case MIR_VEC_LOG_NOT: vals[nid] = (a == 0); break;
                  case MIR_VEC_SUB:     vals[nid] = (uint64_t)(-(int64_t)a); break;
                  case MIR_VEC_BIT_AND: vals[nid] = (a == ~UINT64_C(0)); break;
                  case MIR_VEC_BIT_OR:  vals[nid] = (a != 0); break;
                  case MIR_VEC_BIT_XOR: vals[nid] = (uint64_t)__builtin_parityll(a); break;
                  default:              should_not_reach_here();
                  }
                  break;
               }
               const type_data_t *ltd = mir_type_data(mu, mir_get_type(mu, na[1]));
               const unsigned sz = ltd->u.vec.size;
               const uint64_t mask = svcore_u64_mask(sz);
               const uint64_t a = svcore_eval_val(vals, vars, args, na[1]) & mask;
               switch (vop) {
               case MIR_VEC_BIT_NOT: vals[nid] = (~a) & mask; break;
               case MIR_VEC_LOG_NOT: vals[nid] = (a == 0); break;
               case MIR_VEC_SUB:     vals[nid] = ((uint64_t)(-(int64_t)a)) & mask; break;
               case MIR_VEC_BIT_AND: vals[nid] = (a == mask); break;
               case MIR_VEC_BIT_OR:  vals[nid] = (a != 0); break;
               case MIR_VEC_BIT_XOR: vals[nid] = (uint64_t)__builtin_parityll(a); break;
               default:              should_not_reach_here();
               }
            }
            break;
         case MIR_OP_JUMP:
            prev_bb = cur_bb;
            cur_bb = na[0].id;
            goto next_block;
         case MIR_OP_COND:
            prev_bb = cur_bb;
            cur_bb = svcore_eval_val(vals, vars, args, na[0])
               ? na[1].id : na[2].id;
            goto next_block;
         case MIR_OP_RETURN:
            args[0] = (int64_t)svcore_eval_val(vals, vars, args, na[0]);
            return true;
         default:
            should_not_reach_here();
         }
      }
      return false;

    next_block:
      continue;
   }
}
