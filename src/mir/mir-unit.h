//
//  Copyright (C) 2024-2025  Nick Gasson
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

#ifndef _MIR_UNIT_H
#define _MIR_UNIT_H

#include "prim.h"

typedef union _mir_block mir_block_t;
typedef union _mir_value mir_value_t;

typedef enum {
   MIR_UNIT_FUNCTION,
   MIR_UNIT_PROCESS,
   MIR_UNIT_INSTANCE,
   MIR_UNIT_PROCEDURE,
   MIR_UNIT_PACKAGE,
   MIR_UNIT_PROTECTED,
   MIR_UNIT_THUNK,
   MIR_UNIT_PROPERTY,
} mir_unit_kind_t;

typedef struct {
   int (*begin_block)(mir_unit_t *, mir_block_t, int, void *);
   int (*value)(mir_unit_t *, mir_value_t, void *);
   void (*end_node)(mir_unit_t *, mir_block_t, mir_value_t, void *);
} mir_annotate_t;

typedef void (*mir_lower_fn_t)(mir_unit_t *, object_t *);
typedef void (*mir_cleanup_fn_t)(void *);
typedef mir_unit_t *(*mir_missing_fn_t)(mir_context_t *mc, ident_t name,
                                        void *ctx);

mir_context_t *mir_context_new(void);
void mir_context_free(mir_context_t *mc);
void mir_context_on_free(mir_context_t *mc, mir_cleanup_fn_t fn, void *arg);
void mir_set_missing_handler(mir_context_t *mc, mir_missing_fn_t fn, void *ctx);
mir_unit_t *mir_try_recover_missing(mir_context_t *mc, ident_t name);
bool mir_is_recovering(const mir_context_t *mc);

bool mir_put_unit(mir_context_t *mc, mir_unit_t *mu);
void mir_replace_unit(mir_context_t *mc, mir_unit_t *mu);
mir_unit_t *mir_get_unit(mir_context_t *mc, ident_t name);
bool mir_contains_unit(mir_context_t *mc, ident_t name);
bool mir_get_precomputed_hash(mir_context_t *mc, ident_t name,
                              uint8_t digest[32], object_t **obj_out,
                              bool *has_loci);
void mir_unit_set_precomputed_hash(mir_unit_t *mu, const uint8_t digest[32],
                                   bool has_loci);

typedef bool (*mir_file_fn_t)(const char *file, void *ctx);
void mir_lower_file(mir_context_t *mc, mir_file_fn_t fn, void *ctx);
mir_shape_t *mir_get_shape(mir_context_t *mc, ident_t name);
void mir_defer(mir_context_t *mc, ident_t name, ident_t parent,
               mir_unit_kind_t kind, mir_lower_fn_t fn, object_t *object);

unsigned mir_count_linkage(mir_unit_t *mu);
ident_t mir_get_linkage(mir_unit_t *mu, unsigned nth);

mir_unit_t *mir_import(mir_context_t *mc, vcode_unit_t vu);

mir_unit_t *mir_unit_new(mir_context_t *mc, ident_t name, object_t *obj,
                         mir_unit_kind_t kind, mir_shape_t *parent);
void mir_dump(mir_unit_t *mu);
void mir_annotate(mir_unit_t *mu, const mir_annotate_t *cb, void *ctx);
void mir_unit_free(mir_unit_t *mu);
void mir_unit_free_arrays(mir_unit_t *mu);
void mir_unit_shrink(mir_unit_t *mu);
void mir_context_drop_units(mir_context_t *mc);
void mir_free_function(mir_context_t *mc, ident_t name);
bool mir_is_instance(mir_context_t *mc, ident_t name);
void mir_free_instance(mir_context_t *mc, ident_t name);
void mir_unit_discard(mir_unit_t *mu);
mir_unit_kind_t mir_get_kind(mir_unit_t *mu);
object_t *mir_get_object(mir_unit_t *mu);
ident_t mir_get_parent(mir_unit_t *mu);
ident_t mir_get_shape_parent(mir_shape_t *shape);
void mir_unit_set_deferred_parent(mir_unit_t *mu, ident_t parent);
ident_t mir_unit_deferred_parent(mir_unit_t *mu);
void mir_unit_set_parent(mir_unit_t *mu, mir_shape_t *parent);
mir_context_t *mir_get_context(mir_unit_t *mu);
ident_t mir_get_unit_name(mir_unit_t *mu);
void mir_unit_move(mir_unit_t *dst, mir_unit_t *src);
int mir_find_slot(mir_shape_t *shape, ident_t name);

mir_value_t mir_search_object(mir_unit_t *mu, const void *obj, int *hops);
void mir_put_object(mir_unit_t *mu, const void *obj, mir_value_t value);
void mir_clear_objects(mir_unit_t *mu);

void *mir_get_priv(mir_unit_t *mu, const void *obj);
void mir_put_priv(mir_unit_t *mu, const void *obj, void *value);

void *mir_malloc(mir_unit_t *mu, size_t size);

#ifdef DEBUG
void mir_compare_layout(mir_unit_t *a, mir_unit_t *b);
#endif

typedef enum {
   MIR_PASS_GVN = (1 << 0),
   MIR_PASS_DCE = (1 << 1),
   MIR_PASS_CFG = (1 << 2),
   MIR_PASS_RA  = (1 << 3),
} mir_pass_t;

#define MIR_PASS_O0 (MIR_PASS_CFG | MIR_PASS_RA)
#define MIR_PASS_O1 (MIR_PASS_O0 | MIR_PASS_GVN | MIR_PASS_DCE)
#define MIR_PASS_O2 (MIR_PASS_O1)

void mir_optimise(mir_unit_t *mu, mir_pass_t passes);

typedef struct {
   uint64_t      *vals;
   unsigned       val_cap;
   unsigned char *cpool;
   size_t         cpool_cap;
} mir_eval_scratch_t;

bool mir_eval_svcore(mir_unit_t *mu, mir_eval_scratch_t *scratch,
                     int64_t *args, uint8_t *state_io);
void mir_eval_scratch_free(mir_eval_scratch_t *scratch);

typedef struct {
   object_t *locus;
   uint32_t  node_id;
} mir_locus_map_t;

bool mir_unit_cache_hash(mir_unit_t *mu, uint8_t digest[32], bool *has_loci);
bool mir_unit_cache_hash_loci(mir_unit_t *mu, uint8_t digest[32],
                              mir_locus_map_t **loci_out,
                              unsigned *nloci_out, bool *has_loci);
bool mir_get_locus_by_id(mir_unit_t *mu, uint32_t node_id, object_t **out);

#endif  // _MIR_UNIT_H
