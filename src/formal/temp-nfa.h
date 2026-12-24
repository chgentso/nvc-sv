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

#ifndef _FORMAL_TEMP_NFA_H
#define _FORMAL_TEMP_NFA_H

#include "prim.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
   TEMP_EXPR_VLOG,
   TEMP_EXPR_VHDL,
   TEMP_EXPR_CLOCK_EDGE,
} temp_expr_kind_t;

typedef struct {
   temp_expr_kind_t kind;
   union {
      vlog_node_t vlog;
      tree_t      vhdl;
      int         clock_id;
   } u;
} temp_expr_t;

typedef struct {
   temp_expr_t expr;
   temp_expr_t enable;
   bool        rising;
   bool        has_enable;
} temp_clock_t;

typedef enum {
   TEMP_OUT_NEXT = 0,
   TEMP_OUT_SUCC_NV,
   TEMP_OUT_SUCC_VAC,
   TEMP_OUT_FAIL,
} temp_outcome_t;

typedef enum {
   TEMP_EDGE_EPSILON,
   TEMP_EDGE_NEXT,
} temp_edge_kind_t;

typedef enum {
   TEMP_ASSERT,
   TEMP_ASSUME,
   TEMP_COVER,
   TEMP_COVER_SEQ,
   TEMP_RESTRICT,
   TEMP_FAIRNESS,
} temp_directive_t;

typedef enum {
   LV_NONE,
   LV_BOUNDED_SLOTS,
} temp_lv_strategy_t;

typedef struct _temp_leaf {
   temp_expr_t expr;
   int         clk_domain;
} temp_leaf_t;

typedef struct _temp_edge {
   unsigned           src;
   unsigned           dst;
   temp_edge_kind_t   kind;
   int                guard_leaf;   // -1 means always true
   struct _temp_edge *next;
} temp_edge_t;

typedef struct _temp_nfa_state {
   unsigned  id;
   bool      is_initial;
   bool      is_accept;
   bool      is_fail;
   bool      is_strong;
   int       buchi_acc_set;
   int       clock_domain_id;

   // Deterministic per-attempt outcome table indexed by leaf valuation.
   uint8_t  *outcome;
   int      *next;
} temp_nfa_state_t;

typedef struct _temp_nfa {
   temp_directive_t directive;

   temp_nfa_state_t *states;
   unsigned          nstates;
   temp_edge_t      *edges;
   unsigned          nedges;

   temp_leaf_t      *leaves;
   unsigned          nleaves;
   unsigned          nvals;

   temp_expr_t       clock;
   bool              clock_rising;
   temp_expr_t       clock_enable;
   bool              has_clock_enable;
   temp_expr_t       disable;
   bool              has_disable;

   // Multi-clock table (nclocks > 0 enables global-$ff edge-pulse mode).
   temp_clock_t     *clocks;
   unsigned          nclocks;
   int               root_clk;

   // Abort hooks (compiled into the automaton when used)
   temp_expr_t       abort_cond;
   bool              has_abort;
   int               abort_kind;

   temp_lv_strategy_t lv_strategy;

   const char       *label;
   const loc_t      *loc;
} temp_nfa_t;

temp_nfa_t *temp_nfa_new(temp_directive_t directive, const char *label,
                         const loc_t *loc);
void temp_nfa_free(temp_nfa_t *nfa);

temp_nfa_state_t *temp_nfa_add_state(temp_nfa_t *nfa);
void temp_nfa_add_edge(temp_nfa_t *nfa, unsigned src, unsigned dst,
                       temp_edge_kind_t kind, int guard_leaf);
int temp_nfa_add_leaf(temp_nfa_t *nfa, temp_expr_t expr);

// Emit the deterministic monitor represented by NFA into M.
// Returns true on success.
bool temp_nfa_emit_rtlil(temp_nfa_t *nfa, rtlil_mod_t *m, synth_ctx_t *ctx,
                         int didx);

#endif  // _FORMAL_TEMP_NFA_H
