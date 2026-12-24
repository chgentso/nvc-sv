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

#ifndef _FORMAL_SVA_LVAR_H
#define _FORMAL_SVA_LVAR_H

#include "formal/temp-nfa.h"
#include "prim.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"

// Returns true if the SVA property/sequence AST uses local variables or
// sequence match items.
bool sva_lvar_needed(vlog_node_t body);

// Compute the maximum finite attempt lifetime in clock ticks for BODY,
// or -1 if unbounded.
int sva_lvar_max_lifetime(vlog_node_t body);

// Synthesize an SVA concurrent directive that uses local variables into M
// using static bounded K-slot duplication (each overlapping start cycle gets
// its own statically allocated monitor slot and local-variable registers).
// Rejects unbounded overlapping local-variable lifetimes with a clean sorry.
bool sva_lvar_emit(rtlil_mod_t *m, synth_ctx_t *ctx, vlog_node_t mod,
                   vlog_node_t directive, vlog_node_t body,
                   vlog_node_t clk_expr, bool clk_rising,
                   vlog_node_t disable, temp_directive_t dir,
                   int didx, bool mod_multiclock);

#endif  // _FORMAL_SVA_LVAR_H
