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

#ifndef _MIR_PRIV_H
#define _MIR_PRIV_H

#include "prim.h"
#include "mir/mir-node.h"
#include "mir/mir-structs.h"

#ifdef DEBUG
#define MIR_ASSERT(expr, ...) do                                        \
      if (unlikely(!(expr))) {                                          \
         mir_dump(mu);                                                  \
         fatal_trace(__VA_ARGS__);                                      \
      } while (0)
#else
#define MIR_ASSERT(expr, ...)
#endif

typedef enum {
   UNIT_DEFERRED = 1,
   UNIT_GENERATED = 2,
   UNIT_FREED = 3,
   UNIT_LAZY_PERSIST = 4,
} unit_state_t;

enum {
   MIR_PERSIST_HASH_VALID = (1u << 0),
   MIR_PERSIST_HAS_LOCI   = (1u << 1),
   MIR_PERSIST_HAS_SHAPE  = (1u << 2),
   MIR_PERSIST_HAS_VREGS  = (1u << 3),
   MIR_PERSIST_HAS_COMMENTS = (1u << 4),
};

typedef struct __attribute__((aligned(8))) {
   ident_t   name;
   object_t *object;
   uint64_t  off;
   uint32_t  comp_len;
   uint32_t  raw_len;
   uint32_t  adler32;
   uint32_t  dir_idx;
   uint8_t   digest[32];
   uint8_t   flags;
   uint8_t   __pad[7];
} mir_lazy_stub_t;

STATIC_ASSERT((sizeof(mir_lazy_stub_t) & 7) == 0);

void mir_persist_free(struct _mir_persist *p);
void mir_elab_meta_free(struct _mir_elab_meta *m);
void mir_leaf_table_free(struct _mir_leaf_table *lt);
mir_unit_t *mir_persist_materialize_stub(mir_context_t *mc,
                                         mir_lazy_stub_t *stub);
void mir_unit_free_memory(mir_unit_t *mu);
void *mir_node_array_alloc(size_t count, size_t elem);
void *mir_node_array_realloc(void *ptr, size_t old_count, size_t new_count,
                             size_t elem);
void mir_node_array_free(void *ptr, size_t count, size_t elem);
mir_shape_t *mir_unit_ensure_shape(mir_unit_t *mu);

const type_data_t *mir_type_data(mir_unit_t *mu, mir_type_t type);
const stamp_data_t *mir_stamp_data(mir_unit_t *mu, mir_stamp_t stamp);
node_data_t *mir_node_data(mir_unit_t *mu, mir_value_t value);
block_data_t *mir_block_data(mir_unit_t *mu, mir_block_t block);
const param_data_t *mir_param_data(mir_unit_t *mu, mir_value_t param);
const var_data_t *mir_var_data(mir_unit_t *mu, mir_value_t value);

const mir_value_t *mir_get_args(mir_unit_t *mu, const node_data_t *nd);
void mir_set_arg(mir_unit_t *mu, node_data_t *n, unsigned nth,
                 mir_value_t value);

bool mir_same_type(mir_unit_t *mu, mir_type_t a, mir_type_t b);
bool mir_is_top(mir_unit_t *mu, mir_type_t type, mir_stamp_t stamp);

mir_type_t mir_get_var_pointer(mir_unit_t *mu, mir_type_t type);

mir_stamp_t mir_stamp_elem(mir_unit_t *mu, mir_stamp_t stamp);
mir_stamp_t mir_stamp_add(mir_unit_t *mu, mir_stamp_t left, mir_stamp_t right);
mir_stamp_t mir_stamp_sub(mir_unit_t *mu, mir_stamp_t left, mir_stamp_t right);
mir_stamp_t mir_stamp_mul(mir_unit_t *mu, mir_stamp_t left, mir_stamp_t right);
mir_stamp_t mir_stamp_div(mir_unit_t *mu, mir_stamp_t left, mir_stamp_t right);
mir_stamp_t mir_stamp_rem(mir_unit_t *mu, mir_stamp_t left, mir_stamp_t right);
mir_stamp_t mir_stamp_cmp(mir_unit_t *mu, mir_cmp_t cmp, mir_stamp_t left,
                          mir_stamp_t right);
mir_stamp_t mir_stamp_union(mir_unit_t *mu, mir_stamp_t left,
                            mir_stamp_t right);
mir_stamp_t mir_stamp_cast(mir_unit_t *mu, mir_type_t type, mir_stamp_t stamp);

bool mir_stamp_const(mir_unit_t *mu, mir_stamp_t stamp, int64_t *cval);

bool mir_is_terminator(mir_op_t op);

void mir_free_types(type_tab_t *tab);
void *mir_global_malloc(mir_context_t *mc, size_t fixed, size_t nelems,
                        size_t size);

#endif  // _MIR_PRIV_H
