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

#ifndef _RT_SPARSE_H
#define _RT_SPARSE_H

#include "prim.h"

#include <stdbool.h>
#include <stdint.h>

#define SV_SPARSE_PAGE_SHIFT     10
#define SV_SPARSE_PAGE_SIZE      (1u << SV_SPARSE_PAGE_SHIFT)
#define SV_SPARSE_PAGE_MASK      (SV_SPARSE_PAGE_SIZE - 1u)
#define SV_SPARSE_FLAT_MAX_COUNT (INT64_C(1) << 30)

typedef enum {
   SV_SPARSE_VEC2  = 0,
   SV_SPARSE_VEC4  = 1,
   SV_SPARSE_REAL  = 2,
   SV_SPARSE_WIDE2 = 3,
   SV_SPARSE_WIDE4 = 4,
} sv_sparse_kind_t;

sv_sparse_t *x_sv_sparse_new(int64_t count, uint32_t cell_bytes, uint32_t kind,
                             uint32_t width, const void *default_cell,
                             object_t *where);
void *x_sv_sparse_ref(sv_sparse_t *s, int64_t index, int32_t for_write);
void x_sv_sparse_store_wide(void *dst_cell, const void *src_val,
                            uint32_t nwords, uint32_t is_4state);

sv_sparse_t *rt_sparse_find(rt_scope_t *scope, vlog_node_t decl);
bool rt_sparse_page_present(sv_sparse_t *s, int64_t index);
void rt_sparse_stats(rt_model_t *m, uint64_t *arrays, uint64_t *pages,
                     uint64_t *bytes);
void rt_sparse_free(rt_model_t *m);

int64_t rt_sparse_count(const sv_sparse_t *s);
uint32_t rt_sparse_cell_bytes(const sv_sparse_t *s);
sv_sparse_kind_t rt_sparse_kind(const sv_sparse_t *s);
uint32_t rt_sparse_width(const sv_sparse_t *s);
uint32_t rt_sparse_nwords(const sv_sparse_t *s);
const void *rt_sparse_default_cell(const sv_sparse_t *s);

rt_sparse_mgr_t **rt_sparse_model_ref(rt_model_t *m);
void rt_sparse_destroy(sv_sparse_t *s);

#endif  // _RT_SPARSE_H
