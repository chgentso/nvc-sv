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

#ifndef _FORMAL_SVA_NFA_H
#define _FORMAL_SVA_NFA_H

#include "prim.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"

bool formal_sva_present(vlog_node_t mod);
int formal_sva_emit(rtlil_mod_t *m, synth_ctx_t *ctx, vlog_node_t mod);

// M4 LV-free sub-expression monitors with a custom start trigger (used by
// SVA local-variable live-range splitting).
typedef struct {
   rtlil_sig_t match;
   rtlil_sig_t fail;
   rtlil_sig_t succ_vac;
   rtlil_sig_t alive;
} sva_m4_t;

sva_m4_t sva_emit_lvfree_seq(rtlil_mod_t *m, synth_ctx_t *ctx,
                             vlog_node_t mod, vlog_node_t node,
                             vlog_node_t clk_expr, bool rising,
                             rtlil_sig_t start_en, rtlil_sig_t enable,
                             bool multiclock, rtlil_sig_t mc_edge,
                             int tag);
sva_m4_t sva_emit_lvfree_prop(rtlil_mod_t *m, synth_ctx_t *ctx,
                              vlog_node_t mod, vlog_node_t node,
                              vlog_node_t clk_expr, bool rising,
                              rtlil_sig_t start_en, rtlil_sig_t enable,
                              bool multiclock, rtlil_sig_t mc_edge,
                              int tag);

#endif  // _FORMAL_SVA_NFA_H
