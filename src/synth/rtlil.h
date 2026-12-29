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

#ifndef _SYNTH_RTLIL_H
#define _SYNTH_RTLIL_H

#include "util.h"

#include <stdio.h>

typedef struct _rtlil_design rtlil_design_t;
typedef struct _rtlil_mod rtlil_mod_t;
typedef struct _rtlil_wire rtlil_wire_t;
typedef struct _rtlil_cell rtlil_cell_t;

typedef enum {
   RTLIL_PORT_NONE,
   RTLIL_PORT_INPUT,
   RTLIL_PORT_OUTPUT,
   RTLIL_PORT_INOUT,
} rtlil_port_dir_t;

typedef enum {
   RTLIL_CONST_0,
   RTLIL_CONST_1,
   RTLIL_CONST_X,
   RTLIL_CONST_Z,
} rtlil_const_t;

// A single bit of a signal: either a bit of a wire or a constant bit.
typedef struct {
   bool           is_const;
   rtlil_wire_t  *wire;
   int            bit;
   rtlil_const_t  cval;
} rtlil_bit_t;

// A signal is a vector of bits stored least-significant bit first.
// All signal storage is owned by the module's design arena.
typedef struct {
   int           width;
   rtlil_bit_t  *bits;
} rtlil_sig_t;

// Design and module construction
rtlil_design_t *rtlil_design_new(void);
void rtlil_design_free(rtlil_design_t *d);
rtlil_mod_t *rtlil_add_module(rtlil_design_t *d, const char *name);
rtlil_mod_t *rtlil_find_module(rtlil_design_t *d, const char *name);
int rtlil_module_count(const rtlil_design_t *d);
rtlil_mod_t *rtlil_module_at(rtlil_design_t *d, int index);
const char *rtlil_module_name(const rtlil_mod_t *m);

// Wires
rtlil_wire_t *rtlil_add_wire(rtlil_mod_t *m, const char *name, int width,
                             rtlil_port_dir_t dir);
rtlil_wire_t *rtlil_find_wire(rtlil_mod_t *m, const char *name);
const char *rtlil_wire_name(const rtlil_wire_t *w);
int rtlil_wire_width(const rtlil_wire_t *w);
rtlil_port_dir_t rtlil_wire_dir(const rtlil_wire_t *w);
void rtlil_wire_set_init(rtlil_wire_t *w, rtlil_sig_t init);
void rtlil_wire_set_bind_expr(rtlil_wire_t *w, const char *expr);
const char *rtlil_wire_bind_expr(const rtlil_wire_t *w);
int rtlil_wire_count(const rtlil_mod_t *m);
rtlil_wire_t *rtlil_wire_at(const rtlil_mod_t *m, int index);

// Signal constructors
rtlil_sig_t rtlil_sig_from_wire(rtlil_mod_t *m, rtlil_wire_t *w);
rtlil_sig_t rtlil_sig_const(rtlil_mod_t *m, int width, uint64_t value);
rtlil_sig_t rtlil_sig_const_bits(rtlil_mod_t *m, int width,
                                 const char *bits_msb);
rtlil_sig_t rtlil_sig_zero(rtlil_mod_t *m, int width);
rtlil_sig_t rtlil_sig_one(rtlil_mod_t *m, int width);
rtlil_sig_t rtlil_sig_x(rtlil_mod_t *m, int width);
rtlil_sig_t rtlil_sig_z(rtlil_mod_t *m, int width);
rtlil_sig_t rtlil_sig_slice(rtlil_mod_t *m, rtlil_sig_t s, int offset,
                            int width);
rtlil_sig_t rtlil_sig_bit(rtlil_mod_t *m, rtlil_sig_t s, int index);
rtlil_sig_t rtlil_sig_resize(rtlil_mod_t *m, rtlil_sig_t s, int width,
                             bool sign_extend);
// Concatenation with parts[0] as the most-significant part, matching
// the Verilog concatenation operator.
rtlil_sig_t rtlil_sig_concat(rtlil_mod_t *m, const rtlil_sig_t *parts, int n);
rtlil_sig_t rtlil_sig_replicate(rtlil_mod_t *m, rtlil_sig_t s, int count);
rtlil_sig_t rtlil_sig_bool(rtlil_mod_t *m, rtlil_sig_t s);

// Generic cell API
rtlil_cell_t *rtlil_add_cell(rtlil_mod_t *m, const char *type,
                             const char *name);
rtlil_cell_t *rtlil_cell_param_int(rtlil_cell_t *c, const char *name,
                                   int64_t value);
rtlil_cell_t *rtlil_cell_param_str(rtlil_cell_t *c, const char *name,
                                   const char *value);
rtlil_cell_t *rtlil_cell_param_bits(rtlil_cell_t *c, const char *name,
                                    int width, uint64_t value);
rtlil_cell_t *rtlil_cell_connect(rtlil_cell_t *c, const char *port,
                                 rtlil_sig_t sig);
rtlil_cell_t *rtlil_cell_set_src(rtlil_cell_t *c, const char *src);

// Combinational cells
rtlil_sig_t rtlil_unop(rtlil_mod_t *m, const char *type, rtlil_sig_t a,
                       int y_width, bool a_signed);
rtlil_sig_t rtlil_binop(rtlil_mod_t *m, const char *type, rtlil_sig_t a,
                        rtlil_sig_t b, int y_width, bool a_signed,
                        bool b_signed);
rtlil_sig_t rtlil_not(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_pos(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_neg(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_logic_not(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_reduce_and(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_reduce_or(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_reduce_xor(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_reduce_bool(rtlil_mod_t *m, rtlil_sig_t a);
rtlil_sig_t rtlil_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_xor(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_xnor(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_add(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_sub(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_mul(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_shl(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_shr(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_sshl(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_sshr(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_eq(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_ne(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_eqx(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_nex(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_lt(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_le(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_gt(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_ge(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_logic_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_logic_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b);
rtlil_sig_t rtlil_mux(rtlil_mod_t *m, rtlil_sig_t sel, rtlil_sig_t when_true,
                      rtlil_sig_t when_false);
rtlil_sig_t rtlil_pmux(rtlil_mod_t *m, rtlil_sig_t sel,
                       const rtlil_sig_t *cases, int ncases,
                       rtlil_sig_t default_sig);

// Sequential cells
rtlil_sig_t rtlil_dff(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                      rtlil_sig_t d, bool clk_polarity);
rtlil_sig_t rtlil_sdff(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                       rtlil_sig_t d, rtlil_sig_t srst, rtlil_sig_t srst_value,
                       bool clk_polarity, bool srst_polarity);
rtlil_sig_t rtlil_adff(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                       rtlil_sig_t d, rtlil_sig_t arst, rtlil_sig_t arst_value,
                       bool clk_polarity, bool arst_polarity);
rtlil_sig_t rtlil_dffe(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                       rtlil_sig_t en, rtlil_sig_t d, bool clk_polarity,
                       bool en_polarity);
rtlil_sig_t rtlil_ff(rtlil_mod_t *m, const char *name, rtlil_sig_t d);

// Formal cells
rtlil_sig_t rtlil_initstate(rtlil_mod_t *m);
rtlil_sig_t rtlil_anyseq(rtlil_mod_t *m, int width);
rtlil_sig_t rtlil_anyconst(rtlil_mod_t *m, int width);
rtlil_cell_t *rtlil_assert(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                           rtlil_sig_t en);
rtlil_cell_t *rtlil_assume(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                           rtlil_sig_t en);
rtlil_cell_t *rtlil_cover(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                          rtlil_sig_t en);
rtlil_cell_t *rtlil_fair(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                         rtlil_sig_t en);
rtlil_cell_t *rtlil_live(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                         rtlil_sig_t en);

// Deterministic RTLIL text emitter
void rtlil_write(const rtlil_design_t *d, FILE *out);

#endif  // _SYNTH_RTLIL_H
