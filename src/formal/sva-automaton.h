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

#ifndef _FORMAL_SVA_AUTOMATON_H
#define _FORMAL_SVA_AUTOMATON_H

#include "prim.h"

#include <stdbool.h>
#include <stdint.h>

#define SVA_AUTO_MAX_LEAVES     8
#define SVA_AUTO_MAX_NFA_STATES 64
#define SVA_AUTO_MAX_DFA_STATES 1024
#define SVA_AUTO_MAX_PA_STATES  1024
#define SVA_AUTO_MAX_CLOCKS     8

// Outcome codes match temp_outcome_t in formal/temp-nfa.h.
typedef enum {
   SVA_AUTO_OUT_NEXT     = 0,
   SVA_AUTO_OUT_SUCC_NV  = 1,
   SVA_AUTO_OUT_SUCC_VAC = 2,
   SVA_AUTO_OUT_FAIL     = 3,
} sva_auto_out_t;

typedef struct {
   int      nstates;
   int      nvals;
   uint8_t *succ;
   int     *nxt;
   int      start;
   bool     empty;   // sequence matches the empty word (end = start - 1)
} sva_auto_seq_t;

typedef struct {
   int      nstates;
   int      nleaves;
   int      nvals;
   uint8_t *out;     // nstates * nvals (sva_auto_out_t)
   uint8_t *nv;      // nstates * nvals (non-vacuity bit)
   int     *nxt;     // nstates * nvals (-1 if not NEXT)
   uint8_t *eot;     // nstates (end-of-trace outcome: SUCC_NV/SUCC_VAC/FAIL)
   uint8_t *eot_nv;  // nstates (non-vacuity bit at end-of-trace)
   int      start;
} sva_auto_pa_t;

typedef struct {
   vlog_node_t *leaves;
   int         *leaf_edge_clk;  // >= 0 for clock-edge leaves, -1 for expr
   int          nleaves;
   int          nvals;

   vlog_node_t  clks[SVA_AUTO_MAX_CLOCKS];
   int          nclks;
   int          root_clk;
   int          edge_leaf[SVA_AUTO_MAX_CLOCKS];
   bool         multiclock;
   bool         cover_seq;

   struct {
      vlog_node_t node;
      int         clk;
   } *node_clks;
   int          nnode_clks;

   bool         fatal_on_error; // true: fatal_at() (formal); false: soft fail
   bool         failed;
} sva_auto_ctx_t;

void sva_auto_init(sva_auto_ctx_t *b, bool fatal_on_error);
void sva_auto_fini(sva_auto_ctx_t *b);

int  sva_auto_get_leaf(sva_auto_ctx_t *b, vlog_node_t v);
int  sva_auto_get_edge_leaf(sva_auto_ctx_t *b, int clk);
int  sva_auto_node_clk(const sva_auto_ctx_t *b, vlog_node_t v);
void sva_auto_map_clocks(sva_auto_ctx_t *b, vlog_node_t v, int clk);
void sva_auto_collect_leaves(sva_auto_ctx_t *b, vlog_node_t v);

sva_auto_seq_t *sva_auto_compile_seq(sva_auto_ctx_t *b, vlog_node_t v);
void            sva_auto_seq_free(sva_auto_seq_t *d);

sva_auto_pa_t  *sva_auto_compile_prop(sva_auto_ctx_t *b, vlog_node_t v,
                                      bool align);
void            sva_auto_pa_free(sva_auto_pa_t *p);

#endif  // _FORMAL_SVA_AUTOMATON_H
