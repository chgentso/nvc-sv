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

#ifndef _SVSIM_AUTO_H
#define _SVSIM_AUTO_H

// --sv-engine=auto: chooses svsim or the RTL islands for each top-level
// Verilog subtree of the elaborated design before it is lowered

#include "prim.h"
#include "vlog/vlog-island.h"

// Decides the engine of every Verilog subtree below TOP (a T_ELAB tree)
// unless it was decided for TOP already.  FIND_MOD resolves the module of
// an instance list for the island analysis.  With KEEP the bodies that run
// in svsim are marked in the design (it must not be saved yet) so that
// svsim_auto_restore finds the choice again.  Returns whether any body
// runs in svsim.
bool svsim_auto_decide(tree_t top, vlog_find_mod_fn_t find_mod, void *ctx,
                       bool keep);

// The analysis of BODY the elaboration made (vlog_island_analyze_flat):
// the decision uses it instead of analysing BODY again
void svsim_auto_note(vlog_node_t body, const vlog_island_plan_t *plan);

// Takes the choice kept in the elaborated design TOP
void svsim_auto_restore(tree_t top);

// Forgets the decision and the noted analyses: the design is elaborated
// again
void svsim_auto_reset(void);

// The elaboration lowers the design before the engines are chosen: from
// the size of the design TOPS as written, guesses whether it runs in
// svsim, and if so until the next decision every body svsim accepts is
// lowered for svsim and recorded
void svsim_auto_speculate(object_t **tops, int ntops,
                          vlog_find_mod_fn_t find_mod, void *ctx);

// Whether the decision runs every body in the engine the elaboration
// lowered it for: the code lowered then can run as it is
bool svsim_auto_lowered_as_chosen(void);

// Whether the current decision runs BODY in svsim
bool svsim_auto_selects(vlog_node_t body);

// Whether the current decision runs any body in svsim
bool svsim_auto_any(void);

// Prints the decision and the reasons once (NVC_SVSIM_STATS or --stats)
void svsim_auto_report(void);

#endif  // _SVSIM_AUTO_H
