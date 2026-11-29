//
//  Copyright (C) 2026  Nick Gasson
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

#ifndef _SVSIM_PLAN_H
#define _SVSIM_PLAN_H

#include "prim.h"
#include "access.h"

#include <stdio.h>

// Whole-design plan built once from the elaborated tree before the
// simulation starts.  Step 1: the visibility of every Verilog net and
// variable (see access.h), from what is known before time zero.  The
// tree is never changed.

typedef struct _svsim_plan svsim_plan_t;

svsim_plan_t *svsim_plan_build(tree_t top);
void svsim_plan_free(svsim_plan_t *p);

// The plan the run-time access checks use (NULL: everything visible)
void svsim_plan_set_current(svsim_plan_t *p);
svsim_plan_t *svsim_plan_current(void);

// Visibility of DECL (a Verilog net, variable or port declaration) in
// the instance BLOCK, with the reason; ACCESS_RW for an object the plan
// does not know
access_level_t svsim_plan_level(svsim_plan_t *p, tree_t block,
                                vlog_node_t decl, text_buf_t *why);

// Whether a run-time tool may read (or with WRITE also write) DECL in
// BLOCK; if not MSG is set to the diagnostic text, which names NAME
bool svsim_plan_check(tree_t block, vlog_node_t decl, const char *name,
                      bool write, char **msg);

// --access-report: one line per signal with its level and the reason,
// then a summary
void svsim_plan_report(svsim_plan_t *p, FILE *f);

#endif  // _SVSIM_PLAN_H
