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

#ifndef _SYNTH_EXPR_SYNTH_H
#define _SYNTH_EXPR_SYNTH_H

#include "prim.h"
#include "synth/rtlil.h"

typedef struct _synth_ctx synth_ctx_t;

// Callback for PSL sampled-value built-ins (T_PSL_FCALL) inside expressions.
typedef rtlil_sig_t (*synth_psl_fcall_fn_t)(synth_ctx_t *ctx, psl_node_t p,
                                            type_t type);
typedef rtlil_sig_t (*synth_vlog_fcall_fn_t)(synth_ctx_t *ctx, vlog_node_t v,
                                             int rw, int ctx_signed);
void synth_ctx_set_psl_callback(synth_ctx_t *ctx, synth_psl_fcall_fn_t fn,
                                void *user);
void synth_ctx_set_vlog_callback(synth_ctx_t *ctx, synth_vlog_fcall_fn_t fn,
                                 void *user);
void *synth_ctx_user(synth_ctx_t *ctx);
void *synth_ctx_vlog_user(synth_ctx_t *ctx);
void synth_ctx_set_vlog_clock(synth_ctx_t *ctx, int clk);
int synth_ctx_vlog_clock(synth_ctx_t *ctx);

// Generate-block genvar bindings used while synthesising an unrolled assertion
void synth_ctx_clear_genvars(synth_ctx_t *ctx);
void synth_ctx_add_genvar(synth_ctx_t *ctx, vlog_node_t decl, int64_t value);
bool synth_ctx_lookup_genvar(synth_ctx_t *ctx, vlog_node_t decl,
                             int64_t *value);

// SVA sequence/property local variable wire bindings
void synth_ctx_clear_lvars(synth_ctx_t *ctx);
void synth_ctx_set_lvar(synth_ctx_t *ctx, vlog_node_t decl, rtlil_sig_t sig);
bool synth_ctx_lookup_lvar(synth_ctx_t *ctx, vlog_node_t decl,
                           rtlil_sig_t *sig);

synth_ctx_t *synth_ctx_new(rtlil_mod_t *m, const char *scope);
void synth_ctx_free(synth_ctx_t *ctx);
rtlil_mod_t *synth_ctx_module(synth_ctx_t *ctx);
void synth_ctx_set_scope(synth_ctx_t *ctx, const char *scope);

// Return an input wire for a DUT signal, creating it on first reference.
rtlil_sig_t synth_ctx_input(synth_ctx_t *ctx, const char *name, int width);
// SystemVerilog variant: preserves escaped identifiers without stripping dots
// or mangling characters, disambiguates formal_* reserved names, and tracks
// the SV bind connection expression (defaults to escaped name if NULL).
rtlil_sig_t synth_ctx_input_sv(synth_ctx_t *ctx, const char *name,
                               const char *bind_expr, int width);
// Create or reuse a monitor input wire for an SV hierarchical reference node.
rtlil_sig_t synth_vlog_hier_input(synth_ctx_t *ctx, vlog_node_t v, int width);
rtlil_wire_t *synth_ctx_wire(synth_ctx_t *ctx, const char *name);

// Format a SystemVerilog identifier, escaping non-simple identifiers as \<name> .
char *synth_sv_ident_fmt(const char *name);

// Synthesize a SystemVerilog expression at its self-determined width.
rtlil_sig_t synth_vlog_expr(rtlil_mod_t *m, vlog_node_t expr, synth_ctx_t *ctx);
// Synthesize with an explicit context width (e.g. assignment target width).
rtlil_sig_t synth_vlog_expr_sized(rtlil_mod_t *m, vlog_node_t expr,
                                  synth_ctx_t *ctx, int width);

// Synthesize a VHDL expression.
rtlil_sig_t synth_vhdl_expr(rtlil_mod_t *m, tree_t expr, synth_ctx_t *ctx);

// Width and signedness helpers for VHDL synthesis types.
int synth_vhdl_type_width(type_t type);

// Parameter-aware SystemVerilog width and dimension bounds (handles
// unelaborated parameter arithmetic such as [N-1:0] without modifying
// global vlog_get_const).
bool synth_vlog_bounds(vlog_node_t dim, int64_t *left, int64_t *right);
unsigned synth_vlog_width(vlog_node_t v);
bool synth_vhdl_type_signed(type_t type);

#endif  // _SYNTH_EXPR_SYNTH_H
