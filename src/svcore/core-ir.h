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
   CORE_NET_ASTAR_UNFIRED = (1u << 9),
   CORE_NET_MULTI_NBA     = (1u << 10),
   CORE_NET_PROC_COMB     = (1u << 11),
   CORE_NET_DIRECT_SLICE  = (1u << 12), // Synthetic $astar_sl_* or direct port-slice alias
   CORE_NET_PORT_COPY     = (1u << 13), // Whole net fed by an output port of a cutout
   CORE_NET_SVA_HIST      = (1u << 14), // Synthetic $past/$rose/... history output net
   CORE_NET_INIT_STD_U    = (1u << 15), // Uninitialized VHDL std_logic ('U' at t=0)
   CORE_NET_SCALAR_INT    = (1u << 16), // VHDL scalar integer/enum rt_signal_t
   CORE_NET_SV_SIG        = (1u << 17), // Verilog/SV signal encoding (0/1/Z/X)
   CORE_NET_GUARD_ROOT    = (1u << 18), // Un-DCEable VHDL assert/report guard root
} core_net_flags_t;

typedef enum {
   CORE_EDGE_NONE = 0,
   CORE_EDGE_POS  = 1,
   CORE_EDGE_NEG  = 2,
} core_edge_t;

// Time-zero rule of a clock resolved through a combinational chain (an
// inverter, a polarity select): the original clock net starts at x (0 in
// two-state) and its continuous assignment makes an edge at time zero even
// when the source net has no event then
typedef enum {
   CORE_CLK_T0_COMB = (1u << 0),   // Original clock was a derived comb net
   CORE_CLK_T0_INV  = (1u << 1),   // Odd number of inversions to the source
   CORE_CLK_T0_2S   = (1u << 2),   // Original clock net is two-state
   CORE_CLK_VHDL_RISING = (1u << 3), // IEEE 1164 rising_edge / falling_edge
   CORE_CLK_VHDL_EVENT1 = (1u << 4), // clk'event and clk='1' (or '0' for NEG)
} core_clk_t0_t;

typedef enum {
   CORE_REG_VHDL            = (1u << 0), // VHDL RTL region (next-delta publish, skip UPDATE slot)
   CORE_REG_VHDL_PROMOTABLE = (1u << 1), // all state can be bound to VHDL/SV signals
   CORE_REG_SV_ROOT         = (1u << 2), // Root block is Verilog/SV (registered by vlog-lower.c)
   CORE_REG_MIXED_FUSED     = (1u << 3), // Fused mixed VHDL<->SV single region
   CORE_REG_VHDL_DEF_9S_INIT = (1u << 4), // Deferred Tier-B 9-state signal init
} core_reg_flags_t;

#define CORE_VHDL_BIND_MAX_DEPTH 8

typedef struct {
   tree_t   decl;
   tree_t   owner_block;
   int      field_path[CORE_VHDL_BIND_MAX_DEPTH];
   uint8_t  path_len;
   uint32_t bit_off;
} core_vhdl_bind_t;

typedef enum {
   CORE_VHDL_STATE_FF    = 1,
   CORE_VHDL_STATE_LATCH = 2,
   CORE_VHDL_STATE_MEM   = 3,
} core_vhdl_state_kind_t;

typedef enum {
   CORE_VS_STD_LOGIC  = (1u << 0),
   CORE_VS_SCALAR_INT = (1u << 1),
   CORE_VS_TWO_STATE  = (1u << 2),
   CORE_VS_MEM        = (1u << 3),
   CORE_VS_ARRAY_ELEM = (1u << 4), // element of an unpacked array signal
   CORE_VS_SV_LOGIC   = (1u << 5), // SV 4-state logic signal (0/1/Z/X)
   CORE_VS_MEM_DOWN   = (1u << 6), // Descending memory storage order (!mem_up)
} core_vhdl_state_flags_t;

typedef struct {
   core_vhdl_bind_t bind;
   vlog_node_t vlog_decl;  // Set when flags & CORE_VS_SV_LOGIC
   tree_t      vlog_block; // Owning SV T_BLOCK when flags & CORE_VS_SV_LOGIC
   uint8_t  kind;          // core_vhdl_state_kind_t
   uint32_t width;
   uint32_t nwords;
   uint32_t flags;         // core_vhdl_state_flags_t
   int32_t  net_id;        // FF/latch core net
   int32_t  mem_idx;       // index into r->memories for MEM
   uint32_t elem_stride;   // bytes per element in the VHDL/SV memory signal
   uint32_t depth;
} core_vhdl_state_bind_t;

typedef enum {
   CORE_OP_CONST,
   CORE_OP_NET_RD,
   CORE_OP_MEM_RD,

   // Unary
   CORE_OP_NOT,
   CORE_OP_LNOT,
   CORE_OP_NEG,
   CORE_OP_ABS,
   CORE_OP_COERCE_2S,
   CORE_OP_TRI0,
   CORE_OP_TRI1,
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
   CORE_OP_VMOD,
   CORE_OP_SHL,
   CORE_OP_SHR,
   CORE_OP_ASHR,
   CORE_OP_ROL,
   CORE_OP_ROR,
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
   CORE_OP_CASE_ARM,
   CORE_OP_CONST_LUT,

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

   // Transactional guard (subkind = core_guard_reason_t, a = 1b cond, b = passthrough or -1)
   CORE_OP_GUARD,

   CORE_OP_COUNT
} core_op_t;

typedef enum {
   CORE_GUARD_DIV_ZERO  = 0,
   CORE_GUARD_RANGE_OOB = 1,
   CORE_GUARD_INDEX_OOB = 2,
   CORE_GUARD_METAVAL   = 3,
   CORE_GUARD_ASSERT    = 4,
   CORE_GUARD_IEEE_WARN = 5,
   CORE_GUARD_COUNT
} core_guard_reason_t;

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
   bool             has_mem_init;
   uint32_t         mem_depth;
   int64_t          mem_lo;
   bool             mem_up;
   uint64_t        *mem_init_a;  // depth * nwords logical A plane (heap owned)
   uint64_t        *mem_init_b;  // depth * nwords logical B plane (NULL if 2s)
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
   uint8_t     clk_t0;      // core_clk_t0_t flags (0 = the clock net itself)
   int32_t     rst_net;
   uint32_t    rst_bit;
   core_edge_t rst_edge;
   int32_t     rst_val_v;
   int32_t     en_v;
   int32_t     d_v;
   bool        rst_in_d;       // d_v already encodes clocked-edge reset behaviour
   int32_t     xedge_rst_net;  // Async-reset net in sensitivity list (even else-only)
   uint32_t    xedge_rst_bit;
   core_edge_t xedge_rst_edge;
   int32_t     xedge_d_v;      // Partial-reset X/Z-edge next-state (when rst_in_d)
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
   uint8_t     clk_t0;      // core_clk_t0_t flags (0 = the clock net itself)
   int32_t     rst_net;
   uint32_t    rst_bit;
   core_edge_t rst_edge;
   int32_t     xedge_rst_net;
   uint32_t    xedge_rst_bit;
   core_edge_t xedge_rst_edge;
   int32_t     en_v;
   int32_t     addr_v;
   int32_t     data_v;
   uint32_t    bit_lo;
   uint32_t    bit_width;
} core_memwr_t;

typedef enum {
   CORE_VIOL_UNIQUE_NONE   = 0,  // unique case/if: no match and no default/else
   CORE_VIOL_UNIQUE_MULTI  = 1,  // unique case/if: more than one matches
   CORE_VIOL_UNIQUE0_MULTI = 2,  // unique0 case/if: more than one matches
   CORE_VIOL_PRIORITY_NONE = 3,  // priority case/if: no match and no default/else
} core_viol_kind_t;

typedef struct {
   uint8_t     kind;        // core_viol_kind_t
   bool        is_case;     // true = case, false = if
   bool        is_seq;      // true = clocked/arst always, false = comb always
   int32_t     cond_v;      // 1-bit 2s vertex: 1 iff violation occurs
   int32_t     rst_cond_v;  // 1-bit 2s vertex for active async-reset edge (-1 if none)
   int32_t     sel_v;       // Comb case selector vertex for repeat-check (-1 if none/seq)
   int32_t     clk_net;     // Clock net (-1 if comb)
   uint32_t    clk_bit;
   core_edge_t clk_edge;
   int32_t     rst_net;     // Async-reset net (-1 if none)
   uint32_t    rst_bit;
   core_edge_t rst_edge;
} core_viol_t;

typedef struct {
   uint32_t    sva_idx;     // Owning index in r->svas
   uint8_t     depth;       // 1..64
   uint32_t    width;       // Bit width of arg (<= 64)
   int32_t     arg_v;       // Expression vertex for sampled arg
   int32_t     gate_v;      // Optional 1-bit 2s gate vertex, or -1
   int32_t     out_nid;     // Synthetic CORE_NET_SVA_HIST net id
} core_sva_hist_t;

typedef struct {
   tree_t      block;       // Owning block (T_BLOCK)
   vlog_node_t stmt;        // V_ALWAYS assertion process
   int32_t     clk_net;     // Clock net id in r->nets
   uint32_t    clk_bit;     // Bit offset in clk_net
   core_edge_t clk_edge;    // CORE_EDGE_POS / CORE_EDGE_NEG
   uint8_t     clk_t0;      // core_clk_t0_t flags
   uint8_t     nleaves;     // 1..SVA_DFA_MAX_LEAVES
   int32_t     leaf_mask_v; // nleaves-bit 2s vertex: bit k = leaf_k truth
   int32_t     dis_v;       // 1-bit 2s vertex for live disable iff, or -1
   bool        has_disable;
   bool        is_cover;
   bool        is_assume;
   bool        has_pass;
} core_sva_t;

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
   int32_t     raw_nid;       // First net id (base_net_id if scalarised unpacked)
   uint32_t    nelems;        // 1 for scalar/packed, depth for unpacked/mem
   bool        is_mem;
   bool        is_scalarised;
   bool        dump_only;     // Only a waveform dump reads it
   tree_t      block;
   vlog_node_t decl;
} core_mat_t;

typedef enum {
   CORE_VERT_NO_Z           = (1u << 0),
   CORE_VERT_OOB_ZERO       = (1u << 1),
   CORE_VERT_GUARDED_MEM_RD = (1u << 2),
   CORE_VERT_GUARD_INV      = (1u << 3),
   CORE_VERT_GUARD_ON_X     = (1u << 4),
   CORE_VERT_IEEE_WARN      = (1u << 5),
   CORE_VERT_SV_4S          = (1u << 6),
} core_vert_flags_t;

typedef enum {
   CORE_ARM_PREDS    = 0,
   CORE_ARM_PAT_LOOP = 1,
   CORE_ARM_PAT_ROM  = 2,
} core_case_arm_mode_t;

typedef struct {
   uint32_t pre_verts;
   uint32_t pre_expr_verts;
   uint32_t post_verts;
   uint32_t post_expr_verts;
   uint32_t n_wire_subs;
   uint32_t n_const_folds;
   uint32_t n_alg_simps;
   uint32_t n_slice_simps;
   uint32_t n_word_asm;
   uint32_t n_cse_hits;
   uint32_t n_case_arm_groups;
   uint32_t n_case_luts;
   uint32_t n_case_roms;
   uint32_t n_known_2s;
   uint32_t n_iters;
   uint64_t opt_us;
} core_opt_stats_t;

typedef struct {
   int32_t    unfired_nid;
   A(int32_t) sens_nets;
} core_astar_t;

typedef enum {
   CORE_CUTOUT_INPUT,       // Cut-out child input port (driven by R -> R's CORE_NET_OUTPUT)
   CORE_CUTOUT_OUTPUT,      // Cut-out child output port (drives R -> R's CORE_NET_INPUT)
   CORE_CUTOUT_PASSTHROUGH, // Aliased directly to a root port slice of R
} core_cutout_port_kind_t;

typedef struct {
   vlog_node_t             formal;  // Child V_PORT_DECL
   core_cutout_port_kind_t kind;
   uint32_t                io_idx;  // Index into r->outputs, r->inputs, or r->passthroughs
} core_cutout_port_t;

typedef struct {
   tree_t                block;     // Cut-out child T_BLOCK
   ident_t               hier_name;
   A(core_cutout_port_t) ports;
} core_cutout_t;

typedef struct {
   vlog_node_t root_port;   // Root block V_PORT_DECL
   uint32_t    sig_offset;  // Element offset in MSB-first root port signal
} core_passthrough_t;

typedef struct {
   uint32_t    in_idx;       // Index into r->inputs
   ident_t     target_hier;  // Target block hier name (e.g. LIB.glbl)
   ident_t     target_decl;  // Target signal/var decl name (e.g. GSR)
} core_ext_input_t;

typedef struct {
   uint32_t    out_idx;      // Index into r->outputs
   uint32_t    in_idx;       // Index into r->inputs (watches the same rt_signal_t)
   uint32_t    mat_idx;      // Index into r->mat_nets (owns rt_signal_t + hier map)
   bool        is_proc_var;  // true = FF/latch/undriven var; false = comb/net
} core_writable_t;

typedef struct {
   tree_t           block;
   ident_t          hier_name;
   ident_t          parent_obs_unit; // Parent $core_obs unit if is_gen, else NULL
   bool             is_gen;
   A(vlog_node_t)   stmts;       // Coexisting read-only observer processes
   A(uint32_t)      sva_indices; // Parallel to stmts: r->svas idx or UINT32_MAX
   A(vlog_node_t)   sva_decls;   // Synthetic SVA helper vars declared in block
   A(vlog_node_t)   funcs;       // Pure local V_FUNC_DECLs called by observers
   A(uint32_t)      mat_indices; // Indices into r->mat_nets owned by this block
} core_obs_block_t;

typedef struct {
   int32_t          id;
   tree_t           root_block;
   ident_t          root_name;
   uint32_t         flags;          // core_reg_flags_t (CORE_REG_VHDL)
   bool             two_state_mode;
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
   A(core_viol_t)   viols;
   A(core_sva_t)    svas;
   A(core_sva_hist_t) sva_hists;
   A(core_opaque_t) opaques;
   A(int32_t)       inputs;
   A(int32_t)       outputs;
   A(vlog_node_t)   input_ports;   // V_PORT_DECL parallel to inputs (NULL for cut-outs)
   A(vlog_node_t)   output_ports;  // V_PORT_DECL parallel to outputs (NULL for cut-outs)
   A(core_mat_t)    mat_nets;      // Materialised nets targeted by V_HIER_REF
   A(core_astar_t)  astars;        // Level-sensitive always-@* time-0 fire guards
   A(core_cutout_t) cutouts;       // Ineligible child instances cut out as boundaries
   A(tree_t)        cutout_shells; // Absorbed intermediate blocks above any cut-out
   A(core_passthrough_t) passthroughs; // Root port slices aliased into cut-out children
   A(core_ext_input_t)   ext_inputs;   // External V_HIER_REF read inputs
   A(ident_t)            init_pkgs;    // Packages requiring $__init:<pkg> at t=0
   A(core_obs_block_t)   obs_blocks;   // Absorbed blocks with coexisting observer procs
   A(core_writable_t)    writables;    // Writable cut points (force/release/uvm_hdl/VHDL)

   // VHDL region bindings (populated when flags & CORE_REG_VHDL)
   A(core_vhdl_bind_t)   vhdl_in_binds;
   A(core_vhdl_bind_t)   vhdl_out_binds;
   A(core_vhdl_bind_t)   vhdl_mat_binds;
   A(core_vhdl_state_bind_t) vhdl_state_binds;
   A(tree_t)             vhdl_obs_procs;
   bool                  vhdl_fusion_unpromotable;

   // Stats populated during flattening
   uint32_t         n_collapsed_nets;
   uint32_t         n_materialised;
   uint32_t         n_const_verts;
   uint32_t         n_net_rd_verts;
   uint32_t         n_mem_rd_verts;
   uint32_t         n_expr_verts;

   // Stats populated during optimisation (core-opt.c)
   core_opt_stats_t opt;

   // Pre-serialised descriptor blob (built before releasing graph/sched)
   void            *desc_blob;
   size_t           desc_size;
   bool             desc_built;

   // Deduplicated compact bytecode pool (Option 2B, CORE_DESC_VERSION 28)
   void            *bc_buf;

   // Populated by svcore_schedule_region (core-sched.c)
   struct _core_sched *sched;
} core_region_t;

#define CORE_NO_SLOT             UINT32_MAX
#define CORE_XMASK_INLINE_WORDS  8u
#define CORE_XMASK_MAX_BITS      65534u
#define CORE_STEP_MASK_INLINE_WORDS 4u
#define CORE_MAX_CHG_GROUPS      32
#define CORE_MAX_FF_SUBS         32
#define CORE_SCC_MAX_SIZE        64
#define CORE_SCC_MAX_ITERS       16
#define CORE_PART_TARGET_IRS     9000
#define CORE_PART_MAX_IRS        20000
#define CORE_FF_BANK_MAX_IRS     16000
#define CORE_FF_BANK_MAX_FFS     600
#define CORE_RST_FF_BANK_MAX_FFS 256
#define CORE_UNRST_FF_BANK_MAX_FFS 128

typedef struct {
   uint32_t slot;
   uint32_t nwords;
} core_slot_range_t;

typedef struct {
   uint32_t slot;
   uint16_t nwords;
   uint16_t x_bit;
} core_rd_slot_t;

typedef A(core_slot_range_t) core_slot_range_list_t;
typedef A(core_rd_slot_t) core_rd_slot_list_t;
typedef A(uint32_t) core_u32_list_t;

typedef enum {
   CORE_PROD_ALWAYS = 0,
   CORE_PROD_STEP   = 1,
   CORE_PROD_FF     = 2,
   CORE_PROD_INPUT  = 3,
   CORE_PROD_MEM    = 4,
   CORE_PROD_CONST  = 5,
} core_prod_kind_t;

typedef enum {
   CORE_STEP_COMB,
   CORE_STEP_SCC,
   CORE_STEP_LATCH,
} core_step_kind_t;

typedef enum {
   CORE_CHG_FEEDS_OUT   = (1u << 0),
   CORE_CHG_FEEDS_DCLK  = (1u << 1),
   CORE_CHG_FEEDS_DARST = (1u << 2),
} core_chg_flags_t;

typedef struct {
   uint32_t        succ_off;
   core_u32_list_t cons_ff;
   core_u32_list_t cons_mw;
   uint32_t        flags;
} core_chg_group_t;

typedef struct {
   core_step_kind_t kind;
   uint32_t         idx;
} core_step_t;

typedef struct {
   uint32_t    id;
   bool        is_scc;
   A(int32_t)  verts;
   A(int32_t)  out_nets;       // Slotted comb nets written by this partition
   A(int32_t)  scc_slots;      // State word offsets checked for convergence (SCC)
   uint32_t    est_irs;
   uint32_t    x_bit;
   uint32_t    dep_mask_off;
   core_rd_slot_list_t rd_slots;
   core_u32_list_t guarded_slots; // Sorted state slots guarded by mux/and/or in _2s
   ident_t     sym_2s;
   ident_t     sym_4s;
   core_u32_list_t smap_2s;
   core_u32_list_t smap_4s;
   uint32_t    mir_nodes_2s;
   uint32_t    mir_nodes_4s;
   uint32_t    bc_shape_idx;
   uint32_t    n_chg_groups;
} core_comb_part_t;

typedef struct {
   uint32_t    id;
   A(int32_t)  latch_ids;      // Indices into r->latches
   uint32_t    x_bit;
   uint32_t    dep_mask_off;
   core_rd_slot_list_t rd_slots;
   core_u32_list_t guarded_slots; // Sorted state slots guarded by mux/and/or in _2s
   ident_t     sym_2s;
   ident_t     sym_4s;
   core_u32_list_t smap_2s;
   core_u32_list_t smap_4s;
   uint32_t    mir_nodes_2s;
   uint32_t    mir_nodes_4s;
   uint32_t    bc_shape_idx;
} core_latch_step_t;

typedef struct {
   uint32_t        rel_off;
   uint32_t        nwords;
   uint32_t        dirty_steps_off;
   core_u32_list_t cons_ff;
   core_u32_list_t cons_mw;
   uint32_t        flags;
} core_ff_sub_t;

typedef struct {
   uint32_t    id;
   uint32_t    clk_dom_id;
   A(int32_t)  ff_ids;         // Indices into r->ffs (contiguous in state & next)
   uint32_t    state_off;      // First word in state_a[] / state_b[]
   uint32_t    next_off;       // First word in next_a[] / next_b[]
   uint32_t    nwords;         // Total words across all FFs in bank
   uint32_t    est_irs;
   uint32_t    x_bit;
   uint32_t    sub_off;        // First sub-range in s->ff_subs
   uint32_t    sub_count;      // Number of contiguous sub-ranges
   uint32_t    dirty_steps_off;
   uint32_t    dep_mask_off;
   core_rd_slot_list_t rd_slots;
   core_u32_list_t guarded_slots; // Sorted state slots guarded by mux/and/or in _2s
   ident_t     sym_2s;
   ident_t     sym_4s;
   core_u32_list_t smap_2s;
   core_u32_list_t smap_4s;
   uint32_t    mir_nodes_2s;
   uint32_t    mir_nodes_4s;
   uint32_t    bc_shape_idx;
} core_ff_bank_t;

typedef struct {
   uint32_t    id;
   uint32_t    clk_dom_id;
   A(int32_t)  memwr_ids;      // Indices into r->memwrs
   uint32_t    est_irs;
   uint32_t    dirty_steps_off;
   uint32_t    dep_mask_off;
   core_rd_slot_list_t rd_slots;
   core_u32_list_t guarded_slots; // Sorted state slots guarded by mux/and/or in _2s
   ident_t     sym_2s;
   ident_t     sym_4s;
   core_u32_list_t smap_2s;
   core_u32_list_t smap_4s;
   uint32_t    mir_nodes_2s;
   uint32_t    mir_nodes_4s;
   uint32_t    bc_shape_idx;
} core_memwr_bank_t;

typedef struct {
   uint32_t    id;
   int32_t     clk_net;
   uint32_t    clk_bit;
   core_edge_t clk_edge;
   uint8_t     clk_t0;      // core_clk_t0_t flags of the processes
   bool        is_derived;
   A(int32_t)  ff_ids;
   A(int32_t)  memwr_ids;
   A(uint32_t) ff_bank_ids;
   A(uint32_t) mw_bank_ids;
} core_clk_domain_t;

typedef struct {
   uint32_t    id;
   uint32_t    arst_dom_id;
   bool        is_xedge;
   A(int32_t)  ff_ids;
   uint32_t    est_irs;
   uint32_t    dirty_steps_off;
   uint32_t    dep_mask_off;
   ident_t     sym_4s;
   core_u32_list_t smap_4s;
   uint32_t    mir_nodes_4s;
   uint32_t    bc_shape_idx;
} core_arst_bank_t;

typedef struct {
   uint32_t    id;
   int32_t     rst_net;
   uint32_t    rst_bit;
   core_edge_t rst_edge;
   bool        is_derived;
   bool        is_vhdl;
   A(int32_t)  ff_ids;
   A(uint32_t) bank_ids;
   A(uint32_t) mw_bank_ids;
   A(uint32_t) xedge_ff_bank_ids;
   A(uint32_t) xedge_mw_bank_ids;
   A(int32_t)  xedge_partial_ff_ids;
   A(uint32_t) xedge_partial_bank_ids;
} core_arst_domain_t;

typedef struct {
   uint8_t               kind;
   bool                  is_case;
   bool                  is_seq;
   bool                  cond_const1;
   bool                  rst_const1;
   uint32_t              cond_slot;
   uint32_t              rst_slot;
   uint32_t              clk_dom_id;
   uint32_t              arst_dom_id;
   core_slot_range_list_t sens_slots;
} core_sched_viol_t;

typedef struct {
   int32_t         unfired_nid;
   uint32_t        unfired_slot;
   A(int32_t)      sens_nets;
   core_u32_list_t mem_sens;     // memories (index) whose writes fire it
   uint32_t        dirty_steps_off;
   core_u32_list_t cons_ff;
   core_u32_list_t cons_mw;
   uint32_t        flags;
} core_sched_astar_t;

typedef struct {
   uint32_t sva_idx;
   uint8_t  depth;
   uint32_t width;
   uint32_t out_slot;
   uint32_t out_x_bit;
   uint32_t arg_slot;       // CORE_NO_SLOT if arg is constant
   uint64_t arg_const_a;
   uint64_t arg_const_b;
   bool     arg_is_const;
   uint32_t gate_slot;      // CORE_NO_SLOT if ungated or constant
   bool     has_gate;
   bool     gate_is_const;
   bool     gate_const1;
   uint32_t dirty_steps_off;
} core_sched_sva_hist_t;

typedef struct {
   uint32_t clk_dom_id;
   uint8_t  nleaves;
   uint32_t leaf_slot;      // CORE_NO_SLOT if leaf_mask is constant
   uint64_t leaf_const_mask;
   bool     leaf_is_const;
   uint32_t dis_slot;       // CORE_NO_SLOT if no disable or constant
   bool     has_disable;
   bool     dis_is_const;
   bool     dis_const1;
   bool     is_cover;
   bool     is_assume;
   bool     has_pass;
} core_sched_sva_t;

typedef struct _core_sched {
   bool                  failed;
   const char           *fail_reason;

   uint32_t             *net_slot;        // [r->nets.count] word off or CORE_NO_SLOT
   uint32_t             *vert_slot;       // [r->verts.count] word off or CORE_NO_SLOT
   int32_t              *vert_part;       // [r->verts.count] comb_part id or -1
   uint8_t              *net_in_scc;      // [r->nets.count] 1 if comb net breaks an SCC
   uint8_t              *net_is_astar_sens; // [r->nets.count] 1 if live astar sens net
   uint32_t             *net_x_bit;       // [r->nets.count]
   uint32_t             *vert_x_bit;      // [r->verts.count]
   uint32_t             *mem_idx_of_net;  // [r->nets.count]
   uint32_t             *mem_x_bit;       // [r->memories.count]
   uint32_t             *memwr_next_off;  // [r->memwrs.count]

   bool                  step_gating_ok;
   bool                  wave_dirty;      // Write-site dirty marking for --wave
   uint32_t              step_mask_words;
   A(uint64_t)           smask_pool;      // Flat pool for step bitmasks
   uint32_t              xmask_words;
   A(uint64_t)           xmask_pool;      // Flat pool for x_bit dep_masks
   uint64_t             *step_succ;       // [nsteps * step_mask_words]
   uint64_t             *in_dirty_steps;  // [r->inputs.count * step_mask_words]
   core_u32_list_t      *in_cons_ff;      // [r->inputs.count] direct FF bank consumers
   core_u32_list_t      *in_cons_mw;      // [r->inputs.count] direct MW bank consumers
   core_u32_list_t      *step_cons_ff;    // [s->steps.count] direct FF bank consumers
   core_u32_list_t      *step_cons_mw;    // [s->steps.count] direct MW bank consumers
   core_u32_list_t      *ff_cons_ff;      // [s->ff_banks.count] direct FF bank consumers
   core_u32_list_t      *ff_cons_mw;      // [s->ff_banks.count] direct MW bank consumers
   uint32_t              n_in_cons;
   uint32_t              n_step_cons;
   uint32_t              n_ff_cons;
   uint8_t              *slot_chg_grp;    // [n_state_words] group id 0..31 per written slot
   A(core_chg_group_t)   chg_groups;      // Flat pool across all steps
   uint32_t             *step_chg_off;    // [n_steps] offset into chg_groups
   uint32_t             *step_chg_count;  // [n_steps] number of groups (0..32)
   A(core_ff_sub_t)      ff_subs;         // Flat pool of contiguous FF bank sub-ranges
   uint8_t              *out_prod_kind;   // [r->outputs.count]
   uint32_t             *out_prod_idx;    // [r->outputs.count]
   uint8_t              *mat_prod_kind;   // [r->mat_nets.count]
   uint32_t             *mat_prod_idx;    // [r->mat_nets.count]

   uint32_t              n_state_words;
   uint32_t              n_next_words;
   uint32_t              n_x_bits;
   uint32_t              undriven_x_bit;

   A(core_step_t)        steps;
   A(core_comb_part_t)   comb_parts;
   A(core_latch_step_t)  latch_steps;

   A(core_clk_domain_t)  clk_domains;
   A(core_ff_bank_t)     ff_banks;
   A(core_memwr_bank_t)  mw_banks;
   A(core_arst_domain_t) arst_domains;
   A(core_arst_bank_t)   arst_banks;
   A(core_sched_astar_t) astars;
   A(core_sched_viol_t)  viols;
   A(core_sched_sva_t)   svas;
   A(core_sched_sva_hist_t) sva_hists;

   uint32_t              n_live_verts;
   uint32_t              n_ssa_verts;
   uint32_t              n_slot_verts;
   uint32_t              n_sccs;
   uint32_t              max_scc_size;
   uint32_t              max_part_est_irs;
   uint32_t              n_bypassed_extracts;
   uint64_t              sched_us;
   uint64_t              emit_us;
} core_sched_t;

typedef struct {
   core_region_t *region;
   uint32_t       cutout_idx;
} core_cutout_entry_t;

typedef struct {
   core_region_t *region;
   uint32_t       obs_idx;
} core_obs_entry_t;

typedef struct _core_design {
   tree_t           top;
   A(core_region_t *) regions;
   hash_t          *root_map;          // active root tree_t -> core_region_t *
   hash_t          *shell_map;         // active shell tree_t -> core_region_t *
   hash_t          *cutout_map;        // active cutout tree_t -> core_cutout_entry_t *
   hash_t          *obs_map;           // active obs block tree_t -> core_obs_entry_t *
   A(core_cutout_entry_t) cutout_entries;
   A(core_obs_entry_t)    obs_entries;
   uint64_t         build_us;
   uint64_t         opt_us;
   uint64_t         sched_us;
   uint64_t         emit_us;
   uint64_t         precompile_us;
   uint32_t         census_units;     // NVC_SV_CORE_CENSUS: units emitted,
   uint32_t         census_exact;     // distinct by content,
   uint32_t         census_shape;     // distinct with state offsets renumbered
   uint32_t         shared_units;     // duplicate units deduplicated by shape
   uint32_t         emitted_units;    // distinct MIR units emitted into mc
   uint32_t         precompile_units; // units queued by svcore_precompile_design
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

static inline void core_xmask_set(uint64_t *mask, uint32_t bit, uint32_t xmw)
{
   if (xmw == 0)
      return;
   if (bit >= CORE_XMASK_MAX_BITS)
      bit = CORE_XMASK_MAX_BITS - 1u;
   const uint32_t w = bit >> 6;
   if (w < xmw)
      mask[w] |= UINT64_C(1) << (bit & 63u);
}

static inline void core_smask_set(uint64_t *mask, uint32_t bit, uint32_t nwords)
{
   const uint32_t w = bit >> 6;
   if (w < nwords)
      mask[w] |= UINT64_C(1) << (bit & 63u);
}

static inline void core_smask_or(uint64_t *dst, const uint64_t *src,
                                 uint32_t nwords)
{
   for (uint32_t i = 0; i < nwords; i++)
      dst[i] |= src[i];
}

static inline bool core_smask_any(const uint64_t *m, uint32_t nwords)
{
   uint64_t acc = 0;
   for (uint32_t i = 0; i < nwords; i++)
      acc |= m[i];
   return acc != 0;
}

static inline bool core_smask_test(const uint64_t *m, uint32_t bit,
                                   uint32_t nwords)
{
   const uint32_t w = bit >> 6;
   if (w >= nwords)
      return true;
   return (m[w] & (UINT64_C(1) << (bit & 63u))) != 0;
}

static inline void core_smask_set_all(uint64_t *m, uint32_t nwords,
                                      uint32_t n_steps)
{
   for (uint32_t i = 0; i < nwords; i++) {
      if (n_steps == 0) {
         m[i] = 0;
      }
      else if (n_steps >= 64u) {
         m[i] = UINT64_MAX;
         n_steps -= 64u;
      }
      else {
         m[i] = (UINT64_C(1) << n_steps) - 1u;
         n_steps = 0;
      }
   }
}

core_design_t *svcore_build_regions(tree_t top);
core_design_t *svcore_get_design(void);
void core_region_free(core_region_t *r);
void svcore_reset(void);
void svcore_release_region_graph(core_region_t *r);
void svcore_release_sched(core_design_t *d);
const char *core_op_name(core_op_t op);

// Mixed-language single-region fusion hooks (core-build.c <-> vhdl-core-lower.c)
bool svcore_can_fuse_into_vhdl(tree_t b_comp_or_vlog);
bool svcore_flatten_into_vhdl_region(core_region_t *r, tree_t b_comp_or_vlog,
                                     const int32_t *comp_port_nids,
                                     unsigned n_comp_ports,
                                     hset_t *absorbed_blocks);
void svcore_remove_absorbed_regions(core_design_t *d, hset_t *absorbed_blocks);
bool svcore_region_has_sv_root(const core_region_t *r);
bool svcore_body_in_mixed_fused(vlog_node_t body);

bool svcore_is_enabled(cover_data_t *cover);
bool svcore_region_is_active(const core_region_t *r);
core_region_t *svcore_find_region_by_root(tree_t block);
core_region_t *svcore_find_region_by_shell(tree_t block);
core_region_t *svcore_find_region_member(tree_t block);
bool svcore_is_region_root(tree_t block);
void svcore_note_region_root(tree_t block);
bool svcore_region_has_cutouts(tree_t block);
bool svcore_is_cutout_shell(tree_t block);
void svcore_note_cutout_shell(tree_t block);
bool svcore_is_cutout_root(tree_t block);
const core_cutout_t *svcore_find_cutout(tree_t block, ident_t *root_name_out);
core_region_t *svcore_find_cutout_region(tree_t block);
const core_obs_block_t *svcore_find_obs_block(tree_t block,
                                              core_region_t **reg_out);
void svcore_register_obs_sva(ident_t proc_sym, uint32_t sva_idx);
uint32_t svcore_lookup_obs_sva(ident_t proc_sym);
void svcore_prepare_design(tree_t top, mir_context_t *mc, cover_data_t *cover,
                           bool precompile);

// core-opt.c
void svcore_opt_region(core_region_t *r);
void svcore_opt_design(core_design_t *d);

// core-sched.c
bool svcore_schedule_region(core_region_t *r);
void svcore_schedule_design(core_design_t *d);
void svcore_sched_free(core_sched_t *s);

// core-emit.c
void svcore_emit_region(core_region_t *r, mir_context_t *mc);
void svcore_emit_design(core_design_t *d, mir_context_t *mc);
void svcore_precompile_design(core_design_t *d, mir_context_t *mc);
void svcore_queue_precompile_design(core_design_t *d);
bool svcore_has_pending_precompile(void);
void svcore_run_deferred_precompile(mir_context_t *mc);
void svcore_clear_pending_precompile(void);

// core-bc.c
void svcore_bc_build_region(core_region_t *r, bool share_en,
                            uint32_t *shared_out, uint32_t *emitted_out);
void svcore_bc_specialize_singletons(core_design_t *d);
void svcore_bc_free_region(core_region_t *r);
void svcore_bc_init_precompile(core_design_t *d, int mode);
void svcore_bc_run_precompile(void);
bool svcore_bc_has_pending_precompile(void);
void svcore_bc_clear_pending_precompile(void);
void svcore_bc_precompile_design(core_design_t *d, int mode);
void svcore_bc_census_design(core_design_t *d, bool share_en);

#endif  // _SVCORE_CORE_IR_H
