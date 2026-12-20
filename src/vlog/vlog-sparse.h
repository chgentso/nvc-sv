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

#ifndef _VLOG_SPARSE_H
#define _VLOG_SPARSE_H

#include "prim.h"

typedef struct _vlog_sparse_plan vlog_sparse_plan_t;

vlog_sparse_plan_t *vlog_sparse_plan_build(tree_t top);
void vlog_sparse_plan_free(vlog_sparse_plan_t *p);
vlog_sparse_plan_t *vlog_sparse_plan_set_current(vlog_sparse_plan_t *p);
vlog_sparse_plan_t *vlog_sparse_plan_current(void);
tree_t vlog_sparse_plan_top(const vlog_sparse_plan_t *p);

bool vlog_sparse_is(vlog_node_t decl);
bool vlog_sparse_disqualified(vlog_node_t decl, const loc_t **use_loc,
                              const char **reason);
bool vlog_sparse_const_default_expr(vlog_node_t decl, vlog_node_t *expr_out);

#endif  // _VLOG_SPARSE_H
