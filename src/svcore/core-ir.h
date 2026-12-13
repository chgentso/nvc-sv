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

#ifndef _SVCORE_CORE_IR_H
#define _SVCORE_CORE_IR_H

#include "array.h"
#include "ident.h"
#include "prim.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
   CORE_NET_INPUT        = (1u << 0),
   CORE_NET_OUTPUT       = (1u << 1),
   CORE_NET_MATERIALISED = (1u << 2),
   CORE_NET_WRITABLE     = (1u << 3),
   CORE_NET_CLOCK        = (1u << 4),
   CORE_NET_ASYNC_RST    = (1u << 5),
   CORE_NET_FF           = (1u << 6),
   CORE_NET_LATCH        = (1u << 7),
   CORE_NET_CONST        = (1u << 8),
} core_net_flags_t;

typedef enum {
   CORE_EDGE_NONE = 0,
   CORE_EDGE_POS  = 1,
   CORE_EDGE_NEG  = 2,
} core_edge_t;

typedef enum {
   CORE_OP_CONST,
   CORE_OP_NET_RD,
   CORE_OP_MEM_RD,

   // Unary
   CORE_OP_NOT,
   CORE_OP_LNOT,
   CORE_OP_NEG,
   CORE_OP_RED_AND,
   CORE_OP_RED_OR,
   CORE_OP_RED_XOR,
   CORE_OP_RED_NAND,
   CORE_OP_RED_NOR,
   CORE_OP_RED_XNOR,
   CORE_OP_ZEXT,
   CORE_OP_SEXT,

   // Binary
   CORE_OP_AND,
   CORE_OP_OR,
   CORE_OP_XOR,
   CORE_OP_XNOR,
   CORE_OP_ADD,
   CORE_OP_SUB,
   CORE_OP_MUL,
   CORE_OP_DIV,
   CORE_OP_MOD,
   CORE_OP_SHL,
   CORE_OP_SHR,
   CORE_OP_ASHR,
   CORE_OP_EQ,
   CORE_OP_NEQ,
   CORE_OP_CEQ,
   CORE_OP_CNEQ,
   CORE_OP_LT,
   CORE_OP_LE,
   CORE_OP_GT,
   CORE_OP_GE,
   CORE_OP_LAND,
   CORE_OP_LOR,

   // Control / Select
   CORE_OP_MUX_IF,
   CORE_OP_TERNARY,
   CORE_OP_CASE_MATCH,
   CORE_OP_CASE_SEL,

   // Bit manipulation
   CORE_OP_EXTRACT,
   CORE_OP_DYN_EXTRACT,
   CORE_OP_CONCAT,
   CORE_OP_PART_INSERT,
   CORE_OP_DYN_INSERT,

   // State & Memory
   CORE_OP_FF,
   CORE_OP_LATCH,
   CORE_OP_MEM_WR,

   // Unhandled fallback
   CORE_OP_OPAQUE,
} core_op_t;

typedef struct {
   uint32_t lo;
   uint32_t width;
   int32_t  val_v;
} core_slice_wr_t;

typedef struct {
   int32_t          id;
   uint32_t         width;
   bool             is_signed;
   bool             is_two_state;
   bool             is_mem;
   uint32_t         mem_depth;
   int64_t          mem_lo;
   bool             mem_up;
   uint32_t         flags;
   tree_t           block;
   vlog_node_t      decl;
   ident_t          hier_name;
   int32_t          alias_to;    // Union-find parent (-1 if canonical root)
   int32_t          driver_v;    // Continuous / combinational driver (-1 if none)
   int32_t          init_v;      // Constant initialiser (-1 if none)
   int32_t          rd_vert;     // Cached CORE_OP_NET_RD vertex (-1 if none)
   A(core_slice_wr_t) slice_wrs;
} core_net_t;

typedef struct {
   int32_t     vert_id;
   int32_t     net_id;
   int32_t     clk_net;
   uint32_t    clk_bit;
   core_edge_t clk_edge;
   int32_t     rst_net;
   uint32_t    rst_bit;
   core_edge_t rst_edge;
   int32_t     rst_val_v;
   int32_t     en_v;
   int32_t     d_v;
} core_ff_t;

typedef struct {
   int32_t vert_id;
   int32_t net_id;
   int32_t en_v;
   int32_t d_v;
} core_latch_t;

typedef struct {
   int32_t     vert_id;
   int32_t     mem_id;
   int32_t     clk_net;
   uint32_t    clk_bit;
   core_edge_t clk_edge;
   int32_t     en_v;
   int32_t     addr_v;
   int32_t     data_v;
   uint32_t    bit_lo;
   uint32_t    bit_width;
} core_memwr_t;

typedef struct {
   int32_t     vert_id;
   const char *reason;
   vlog_node_t node;
   tree_t      block;
} core_opaque_t;

typedef struct {
   int32_t   id;
   core_op_t op;
   uint32_t  width;
   uint8_t   is_signed;
   uint8_t   is_two_state;
   uint8_t   subkind;
   uint8_t   flags;

   int32_t   a;
   int32_t   b;
   int32_t   c;
   uint32_t  arg_off;
   uint32_t  nargs;

   uint32_t  const_off;
   uint32_t  const_nwords;

   uint32_t  bit_lo;
   uint32_t  ins_width;

   int32_t   aux_id;
} core_vert_t;

typedef struct {
   int32_t          id;
   tree_t           root_block;
   ident_t          root_name;
   A(tree_t)        blocks;
   A(core_net_t)    nets;
   A(core_vert_t)   verts;
   A(int32_t)       arg_pool;
   A(uint64_t)      const_a;
   A(uint64_t)      const_b;
   A(int32_t)       memories;
   A(core_ff_t)     ffs;
   A(core_latch_t)  latches;
   A(core_memwr_t)  memwrs;
   A(core_opaque_t) opaques;
   A(int32_t)       inputs;
   A(int32_t)       outputs;

   // Stats populated during flattening
   uint32_t         n_collapsed_nets;
   uint32_t         n_materialised;
   uint32_t         n_const_verts;
   uint32_t         n_net_rd_verts;
   uint32_t         n_mem_rd_verts;
   uint32_t         n_expr_verts;
} core_region_t;

typedef struct _core_design {
   tree_t           top;
   A(core_region_t *) regions;
   uint64_t         build_us;
} core_design_t;

static inline uint32_t core_nwords(uint32_t width)
{
   return width == 0 ? 1 : (width + 63u) / 64u;
}

static inline int32_t core_net_find(core_region_t *r, int32_t id)
{
   int32_t cur = id;
   while (r->nets.items[cur].alias_to >= 0)
      cur = r->nets.items[cur].alias_to;
   // Path compression
   while (r->nets.items[id].alias_to >= 0) {
      int32_t next = r->nets.items[id].alias_to;
      r->nets.items[id].alias_to = cur;
      id = next;
   }
   return cur;
}

core_design_t *svcore_build_regions(tree_t top);
core_design_t *svcore_get_design(void);
void svcore_reset(void);
const char *core_op_name(core_op_t op);

#endif  // _SVCORE_CORE_IR_H
