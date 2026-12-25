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

#ifndef _FORMAL_BUCHI_H
#define _FORMAL_BUCHI_H

#include "formal/temp-nfa.h"
#include "prim.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"

#include <stdbool.h>
#include <stdint.h>

// Sequence DFA descriptor passed from sva-nfa into the LTL/Buchi tableau.
typedef struct {
   int      nstates;
   int      nvals;
   int      start;
   bool     empty;
   uint8_t *succ;   // nstates * nvals
   int     *nxt;    // nstates * nvals (-1 = dead)
} buchi_seq_dfa_t;

typedef buchi_seq_dfa_t *(*buchi_seq_fn_t)(void *user, vlog_node_t seq);
typedef int (*buchi_leaf_fn_t)(void *user, vlog_node_t expr);

// Returns true if the SVA property AST contains liveness / strong LTL
// operators (s_eventually, s_always, s_until, s_until_with, s_nexttime,
// strong(seq), eventually, negated unbounded always/until, or non-Boolean
// until/until_with) that require Buchi/co-Buchi tableau compilation.
bool sva_has_liveness(vlog_node_t body);

// Compile and emit an SVA liveness/full-LTL directive via NNF + GPVW
// transition-based generalized Buchi automaton (TGBA) with automatic
// Weak/Co-Buchi detection:
//   - Weak/Co-Buchi counterexample TGBAs emit pure `$live` (zero `$fair`),
//     composing cleanly with any number of assertions and fairness constraints.
//   - General Büchi counterexample TGBAs (e.g. `s_eventually always p`) emit
//     a degeneralized round-robin monitor with `$fair` + `$live(0)` (or return
//     their acceptance pulse when multiplexing multiple liveness monitors).
//   - Liveness `assume property` (e.g. `always s_eventually p`) emits `$fair`.
bool sva_buchi_emit(rtlil_mod_t *m, synth_ctx_t *ctx,
                    vlog_node_t directive, vlog_node_t body,
                    vlog_node_t disable, temp_directive_t dir,
                    int didx, int nleaves, vlog_node_t *leaves,
                    vlog_node_t clk_expr, bool clk_rising,
                    bool multiclock, int nclks, int root_clk,
                    vlog_node_t *clks, int *leaf_edge_clk,
                    int *leaf_clk_domain,
                    buchi_seq_fn_t seq_fn, buchi_leaf_fn_t leaf_fn,
                    void *user);

#endif  // _FORMAL_BUCHI_H
