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

#ifndef _SVCORE_CORE_BC_H
#define _SVCORE_CORE_BC_H

// Compact, self-contained bytecode IR for svcore leaf functions.
// Intentionally decoupled from vlog-node.h, tree.h, mir-unit.h, and core-ir.h
// so core-emit-llvm.c has zero frontend or MIR dependencies.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SVCORE_DIRECT_ABI_VERSION 11u
#define CORE_BC_SCC_MAX_ITERS     16u
#define CORE_BC_MAX_CHG_GROUPS    32u
#define CORE_BC_NO_REG            UINT32_MAX
#define CORE_BC_CHG_SCALAR        0xFEu
#define CORE_BC_CHG_SINK          0xFFu
#define CBC_GUARD_IEEE_WARN       5u
#define CBC_MW_MAX_CHUNKS         58u
#define CBC_MW_EN_MASK            ((UINT64_C(1) << CBC_MW_MAX_CHUNKS) - 1u)
#define CBC_RET_OUT_U             (INT64_C(1) << 60)
#define CBC_RET_IEEE_WARN         (INT64_C(1) << 61)
#define CBC_RET_VHDL_TRAP         (INT64_C(1) << 62)

// Case matching kinds (must match vlog_case_kind_t; verified in core-bc.c)
enum {
   CORE_CK_NORMAL = 0,
   CORE_CK_X      = 1,
   CORE_CK_Z      = 2,
};

// Edge kinds (must match core_edge_t; verified in core-bc.c)
enum {
   CORE_BC_EDGE_NONE = 0,
   CORE_BC_EDGE_POS  = 1,
   CORE_BC_EDGE_NEG  = 2,
};

// Case arm modes (must match core_case_arm_mode_t; verified in core-bc.c)
enum {
   CORE_BC_ARM_PREDS    = 0,
   CORE_BC_ARM_PAT_LOOP = 1,
   CORE_BC_ARM_PAT_ROM  = 2,
};

// Raw C-ABI function signatures (LLVMCCallConv, entry symbol "__nvc_entry")
typedef int64_t (*svcore_step_2s_fn_t)(uint64_t *state_a,
                                       uint64_t *const *mem_a,
                                       uint64_t *const *mem_b,
                                       uint64_t *const *mem_clean,
                                       const uint32_t *smap);

typedef int64_t (*svcore_step_2s_wd_fn_t)(uint64_t *state_a,
                                          uint64_t *const *mem_a,
                                          uint64_t *const *mem_b,
                                          uint64_t *const *mem_clean,
                                          uint64_t *wdirty_bmap,
                                          uint32_t *wdirty_list,
                                          const uint32_t *smap);

typedef int64_t (*svcore_step_4s_fn_t)(uint64_t *state_a,
                                       uint64_t *state_b,
                                       uint64_t *const *mem_a,
                                       uint64_t *const *mem_b,
                                       const uint32_t *smap);

typedef int64_t (*svcore_step_4s_wd_fn_t)(uint64_t *state_a,
                                          uint64_t *state_b,
                                          uint64_t *const *mem_a,
                                          uint64_t *const *mem_b,
                                          uint64_t *wdirty_bmap,
                                          uint32_t *wdirty_list,
                                          const uint32_t *smap);

typedef int64_t (*svcore_bank_2s_fn_t)(const uint64_t *state_a,
                                       uint64_t *next_a,
                                       uint64_t *const *mem_a,
                                       uint64_t *const *mem_b,
                                       uint64_t *const *mem_clean,
                                       const uint32_t *smap);

typedef int64_t (*svcore_bank_4s_fn_t)(const uint64_t *state_a,
                                       const uint64_t *state_b,
                                       uint64_t *next_a,
                                       uint64_t *next_b,
                                       uint64_t *const *mem_a,
                                       uint64_t *const *mem_b,
                                       const uint32_t *smap);

typedef enum {
   CBC_UNIT_COMB  = 0,
   CBC_UNIT_SCC   = 1,
   CBC_UNIT_LATCH = 2,
   CBC_UNIT_FF    = 3,
   CBC_UNIT_MW    = 4,
   CBC_UNIT_ARST  = 5,
} core_bc_unit_kind_t;

typedef enum {
   CBC_SHAPE_SMAP          = (1u << 0),  // state/next/mem offsets index smap[]
   CBC_SHAPE_DEFER_STORES  = (1u << 1),  // _2s transactional bail before stores
   CBC_SHAPE_STEP_GATED    = (1u << 2),  // COMB: _2s skips any_chg tracking
   CBC_SHAPE_FF_ALWAYS_CHG = (1u << 3),  // FF: _2s returns 2 (no en_v diff)
   CBC_SHAPE_WDIRTY_ALL    = (1u << 4),  // wdirty marks all stored slots
   CBC_SHAPE_TWO_STATE_REG = (1u << 5),  // region->two_state_mode
   CBC_SHAPE_HAS_WDIRTY    = (1u << 6),  // region had wave_dirty enabled at emit
   CBC_SHAPE_HAS_TRAP      = (1u << 7),  // shape contains CBC_BAIL_IF
   CBC_SHAPE_VHDL          = (1u << 8),  // VHDL IEEE 1164 UX01 _4s semantics
} core_bc_shape_flags_t;

typedef enum {
   CBC_F_SIGNED         = (1u << 0),
   CBC_F_IS_2S          = (1u << 1),
   CBC_F_GUARDED        = (1u << 2),
   CBC_F_COERCE_2S      = (1u << 3),
   CBC_F_WDIRTY_PUB     = (1u << 4),
   CBC_F_OOB_ZERO       = (1u << 5),
   CBC_F_MEM_INV        = (1u << 6),
   CBC_F_POW2_INBOUNDS  = (1u << 7),
} core_bc_ins_flags_t;

// Aliased flag bits for op-specific meanings (no overlap with flags used by op)
enum {
   CBC_F_GUARDED_MEM_RD = CBC_F_GUARDED,
   CBC_F_GUARD_INV      = CBC_F_COERCE_2S,
   CBC_F_STORE_DEFER    = CBC_F_GUARDED,
   CBC_F_HAS_EN         = CBC_F_GUARDED,
   CBC_F_4S_ONLY        = CBC_F_GUARDED,
   CBC_F_TWO_STATE_MODE = CBC_F_SIGNED,
   CBC_F_IDX_NONNEG     = CBC_F_GUARDED,
   CBC_F_IDX_FULL_OK    = CBC_F_COERCE_2S,
   CBC_F_PAT_CONST      = CBC_F_GUARDED,
   CBC_F_ANY_PAT_B      = CBC_F_GUARDED,
   CBC_F_SCC_FB         = CBC_F_COERCE_2S,
   CBC_F_RHS_2S         = CBC_F_WDIRTY_PUB,
   CBC_F_LHS_2S         = CBC_F_OOB_ZERO,
   CBC_F_STORE_TRACK    = CBC_F_SIGNED,
   CBC_F_BAIL_NONX      = CBC_F_GUARDED,
   CBC_F_LATCH_STORE    = CBC_F_MEM_INV,
   CBC_F_CONST_2S       = CBC_F_IS_2S,
   CBC_F_GUARD_ON_X     = CBC_F_SIGNED,
   CBC_F_IEEE_WARN      = CBC_F_POW2_INBOUNDS,
   CBC_F_SV_4S          = CBC_F_MEM_INV,
};

typedef enum {
   CBC_SCC_OUT_CONV      = (1u << 0),  // checked for fixpoint convergence
   CBC_SCC_OUT_COERCE_2S = (1u << 1),
   CBC_SCC_OUT_WDIRTY    = (1u << 2),
   CBC_SCC_OUT_IS_2S     = (1u << 3),
} core_bc_scc_out_flags_t;

typedef enum {
   // Data / State / Memory
   CBC_CONST = 0,
   CBC_LOAD_STATE,
   CBC_STORE_STATE,
   CBC_STORE_NEXT,
   CBC_MEM_RD,
   CBC_MEM_WR,
   CBC_RST_ACTIVE,
   CBC_BAIL_ANY_X,      // transactional _2s bail if any listed reg is_x
   CBC_BAIL_IF,         // transactional trap bail (ret = -(1 + subkind))
   CBC_LATCH_UPD,       // conditional latch update into state

   // Unary
   CBC_NOT,
   CBC_LNOT,
   CBC_NEG,
   CBC_ABS,
   CBC_COERCE_2S,
   CBC_TRI0,
   CBC_TRI1,
   CBC_RED_AND,
   CBC_RED_OR,
   CBC_RED_XOR,
   CBC_RED_NAND,
   CBC_RED_NOR,
   CBC_RED_XNOR,
   CBC_ZEXT,
   CBC_SEXT,

   // Binary
   CBC_AND,
   CBC_OR,
   CBC_XOR,
   CBC_XNOR,
   CBC_ADD,
   CBC_SUB,
   CBC_MUL,
   CBC_DIV,
   CBC_MOD,
   CBC_VMOD,
   CBC_SHL,
   CBC_SHR,
   CBC_ASHR,
   CBC_ROL,
   CBC_ROR,
   CBC_SHIFT_C,         // subkind: 0=SHL, 1=SHR, 2=ASHR; b=sh_lo, c=sh_hi_nz
   CBC_EQ,
   CBC_NEQ,
   CBC_CEQ,
   CBC_CNEQ,
   CBC_LT,
   CBC_LE,
   CBC_GT,
   CBC_GE,
   CBC_LAND,
   CBC_LOR,

   // Control / Select
   CBC_MUX_IF,
   CBC_TERNARY,
   CBC_CASE_MATCH,
   CBC_CASE_SEL,
   CBC_CASE_ARM_PREDS,
   CBC_CASE_ARM_PAT,
   CBC_CONST_LUT,

   // Bit manipulation
   CBC_EXTRACT,
   CBC_DYN_EXTRACT,
   CBC_CONCAT,
   CBC_PART_INSERT,
   CBC_DYN_INSERT,

   // FF helper
   CBC_FF_EN_RST,       // en/rst mux for FF bank (dst = next Q value)
} core_bc_op_t;

typedef struct {
   uint8_t  op;
   uint8_t  flags;
   uint8_t  subkind;
   uint8_t  extra;
   uint32_t dst;        // SSA virtual register 0..n_regs-1 or CORE_BC_NO_REG
   uint32_t width;      // result/operand bit width
   uint32_t a;
   uint32_t b;
   uint32_t c;
} core_bc_ins_t;

typedef struct {
   uint32_t slot;       // state word offset or smap rank
   uint32_t reg;        // SSA reg holding computed value (or CORE_BC_NO_REG)
   uint32_t width;
   uint8_t  flags;      // core_bc_scc_out_flags_t
   uint8_t  pad[3];
} core_bc_scc_out_t;

typedef struct {
   uint8_t  digest[32]; // canonical SHA-256 of normalized shape & bytecode
   uint8_t  kind;       // core_bc_unit_kind_t
   uint8_t  n_chg_groups;
   uint16_t flags;      // core_bc_shape_flags_t
   uint32_t n_regs;
   uint32_t n_ins;
   uint32_t ins_off;
   uint32_t n_u32;
   uint32_t u32_off;
   uint32_t n_u64;
   uint32_t u64_off;
   uint32_t n_scc_outs;
   uint32_t scc_out_off;
   uint32_t n_smap;     // 0 when !CBC_SHAPE_SMAP
   uint32_t est_irs;
   uint32_t mw_stride;
   uint32_t reserved2;
} core_bc_shape_t;

typedef struct {
   uint32_t                 n_shapes;
   uint32_t                 n_ins;
   uint32_t                 n_u32;
   uint32_t                 n_u64;
   uint32_t                 n_scc_outs;
   const core_bc_shape_t   *shapes;
   const core_bc_ins_t     *ins;
   const uint32_t          *u32_pool;
   const uint64_t          *u64_pool;
   const core_bc_scc_out_t *scc_outs;
} core_bc_view_t;

// Compact standalone copy retained across mir_persist_write_release() for
// deferred precompilation without reopening .elab.mir.
typedef struct {
   uint32_t           n_shapes;
   uint32_t           n_ins;
   uint32_t           n_u32;
   uint32_t           n_u64;
   uint32_t           n_scc_outs;
   uint32_t           cap_shapes;
   uint32_t           cap_ins;
   uint32_t           cap_u32;
   uint32_t           cap_u64;
   uint32_t           cap_scc_outs;
   core_bc_shape_t   *shapes;
   core_bc_ins_t     *ins;
   uint32_t          *u32_pool;
   uint64_t          *u64_pool;
   core_bc_scc_out_t *scc_outs;
} core_bc_buf_t;

static inline uint32_t core_bc_nwords(uint32_t width)
{
   return width == 0 ? 1u : (width + 63u) / 64u;
}

static inline uint64_t core_bc_mask64(uint32_t w)
{
   return w >= 64u ? UINT64_MAX : (w == 0u ? 0u : ((UINT64_C(1) << w) - 1u));
}

static inline uint64_t core_bc_word_mask(uint32_t width, uint32_t widx)
{
   const uint32_t nw = core_bc_nwords(width);
   if (widx + 1u < nw)
      return UINT64_MAX;
   const uint32_t rem = width & 63u;
   return rem == 0u ? UINT64_MAX : core_bc_mask64(rem);
}

static inline core_bc_view_t core_bc_buf_view(const core_bc_buf_t *b)
{
   core_bc_view_t v = {
      .n_shapes   = b->n_shapes,
      .n_ins      = b->n_ins,
      .n_u32      = b->n_u32,
      .n_u64      = b->n_u64,
      .n_scc_outs = b->n_scc_outs,
      .shapes     = b->shapes,
      .ins        = b->ins,
      .u32_pool   = b->u32_pool,
      .u64_pool   = b->u64_pool,
      .scc_outs   = b->scc_outs,
   };
   return v;
}

void core_bc_buf_free(core_bc_buf_t *b);
const char *core_bc_op_name(core_bc_op_t op);

// Lock-free, thread-safe interpreter for any core_bc shape.
// Uses per-call stack/heap scratch with zero shared mutable state.
int64_t core_bc_interp(const core_bc_view_t *view, uint32_t shape_idx,
                       bool is_4s, bool wdirty,
                       uint64_t *state_a, uint64_t *state_b,
                       uint64_t *next_a, uint64_t *next_b,
                       uint64_t *const *mem_a, uint64_t *const *mem_b,
                       uint64_t *const *mem_clean,
                       uint64_t *wdirty_bmap, uint32_t *wdirty_list,
                       const uint32_t *smap);

#include "svcore/core-loader.h"

// Direct LLVM C API backend (src/svcore/core-emit-llvm.c)
typedef struct _jit_cache jit_cache_t;

typedef struct {
   uint8_t is_4s;
   uint8_t wdirty;
   uint8_t opt_tier;   // 0 = cold O0+early-cse, 1 = hot O2/Os
   uint8_t reserved;
} core_llvm_spec_t;

typedef int64_t (*svcore_tier2_sb_fn_t)(uint64_t *state_a,
                                        uint64_t *const *mem_a,
                                        uint64_t *const *mem_b,
                                        uint64_t *const *mem_clean,
                                        uint64_t *todo,
                                        uint64_t *fd,
                                        uint64_t *ran_steps,
                                        uint64_t *mwd,
                                        const uint32_t *const *smaps);

#define CORE_BC_TIER2_MAX_STEPS 256u

typedef struct {
   uint32_t shape_idx;
   uint32_t si;
   uint8_t  chg_count;
   uint8_t  step_gated;
   uint8_t  pad[2];
   uint32_t chg_flags[CORE_BC_MAX_CHG_GROUPS];
   uint8_t  chg_back[CORE_BC_MAX_CHG_GROUPS];
   uint32_t ff_lo_w[CORE_BC_MAX_CHG_GROUPS];
   uint32_t ff_n_w[CORE_BC_MAX_CHG_GROUPS];
   uint32_t ff_pool_off[CORE_BC_MAX_CHG_GROUPS];
   uint32_t pad2;
   uint64_t mw_mask[CORE_BC_MAX_CHG_GROUPS];
   uint32_t succ_lo_w[CORE_BC_MAX_CHG_GROUPS];
   uint32_t succ_n_w[CORE_BC_MAX_CHG_GROUPS];
   uint32_t succ_pool_off[CORE_BC_MAX_CHG_GROUPS];
} core_bc_t2_step_t;

typedef struct {
   uint8_t             digest[32];
   uint32_t            n_steps;
   uint32_t            n_ff_pool;
   uint32_t            n_succ_pool;
   core_bc_t2_step_t  *steps;
   uint64_t           *ff_pool;
   uint64_t           *succ_pool;
} core_bc_t2_desc_t;

static inline void core_bc_t2_desc_free(core_bc_t2_desc_t *td)
{
   if (td == NULL) return;
   free(td->steps);
   free(td->ff_pool);
   free(td->succ_pool);
   memset(td, 0, sizeof(*td));
}

#ifdef ENABLE_LLVM
void *svcore_llvm_compile_unit(core_loader_t *loader, jit_cache_t *cache,
                               const core_bc_view_t *view, uint32_t shape_idx,
                               bool is_4s, bool wdirty, bool force_hot,
                               bool *was_hit_out);

void *svcore_llvm_compile_unit_tier(core_loader_t *loader, jit_cache_t *cache,
                                    const core_bc_view_t *view,
                                    uint32_t shape_idx, bool is_4s,
                                    bool wdirty, bool cold_o0,
                                    bool force_hot, bool *was_hit_out);

void *svcore_llvm_try_load_cached(core_loader_t *loader, jit_cache_t *cache,
                                  const core_bc_shape_t *sh,
                                  bool is_4s, bool wdirty);

void *svcore_llvm_try_load_cached_tier(core_loader_t *loader, jit_cache_t *cache,
                                       const core_bc_shape_t *sh,
                                       bool is_4s, bool wdirty,
                                       bool *is_cold_out);

void *svcore_llvm_try_load_cached_tier2_sb(core_loader_t *loader,
                                           jit_cache_t *cache,
                                           const core_bc_t2_desc_t *desc,
                                           const char *region_name);

void *svcore_llvm_compile_tier2_sb(core_loader_t *loader, jit_cache_t *cache,
                                   const core_bc_view_t *view,
                                   const core_bc_t2_desc_t *desc,
                                   const char *region_name,
                                   bool *was_hit_out);

bool svcore_llvm_was_hot(jit_cache_t *cache, const core_bc_shape_t *sh,
                         bool is_4s, bool wdirty);

void svcore_llvm_mark_hot(jit_cache_t *cache, const core_bc_shape_t *sh,
                          bool is_4s, bool wdirty);

unsigned svcore_llvm_precompile_buf(jit_cache_t *cache,
                                    const core_bc_buf_t *buf,
                                    const uint32_t *shape_indices,
                                    const uint8_t *is_4s_flags,
                                    unsigned count, unsigned nworkers,
                                    bool hot_only, unsigned *hits_out);

const char *svcore_llvm_opt_tier_name(bool hot);
#else
static inline void *svcore_llvm_compile_unit(core_loader_t *loader,
                                             jit_cache_t *cache,
                                             const core_bc_view_t *view,
                                             uint32_t shape_idx,
                                             bool is_4s, bool wdirty,
                                             bool force_hot,
                                             bool *was_hit_out)
{
   (void)loader; (void)cache; (void)view; (void)shape_idx;
   (void)is_4s; (void)wdirty; (void)force_hot;
   if (was_hit_out != NULL) *was_hit_out = false;
   return NULL;
}

static inline void *svcore_llvm_compile_unit_tier(core_loader_t *loader,
                                                  jit_cache_t *cache,
                                                  const core_bc_view_t *view,
                                                  uint32_t shape_idx,
                                                  bool is_4s, bool wdirty,
                                                  bool cold_o0, bool force_hot,
                                                  bool *was_hit_out)
{
   (void)loader; (void)cache; (void)view; (void)shape_idx;
   (void)is_4s; (void)wdirty; (void)cold_o0; (void)force_hot;
   if (was_hit_out != NULL) *was_hit_out = false;
   return NULL;
}

static inline void *svcore_llvm_try_load_cached(core_loader_t *loader,
                                                jit_cache_t *cache,
                                                const core_bc_shape_t *sh,
                                                bool is_4s, bool wdirty)
{
   (void)loader; (void)cache; (void)sh; (void)is_4s; (void)wdirty;
   return NULL;
}

static inline void *svcore_llvm_try_load_cached_tier(core_loader_t *loader,
                                                     jit_cache_t *cache,
                                                     const core_bc_shape_t *sh,
                                                     bool is_4s, bool wdirty,
                                                     bool *is_cold_out)
{
   (void)loader; (void)cache; (void)sh; (void)is_4s; (void)wdirty;
   if (is_cold_out != NULL) *is_cold_out = false;
   return NULL;
}

static inline void *svcore_llvm_try_load_cached_tier2_sb(
   core_loader_t *loader, jit_cache_t *cache, const core_bc_t2_desc_t *desc,
   const char *region_name)
{
   (void)loader; (void)cache; (void)desc; (void)region_name;
   return NULL;
}

static inline void *svcore_llvm_compile_tier2_sb(core_loader_t *loader,
                                                 jit_cache_t *cache,
                                                 const core_bc_view_t *view,
                                                 const core_bc_t2_desc_t *desc,
                                                 const char *region_name,
                                                 bool *was_hit_out)
{
   (void)loader; (void)cache; (void)view; (void)desc; (void)region_name;
   if (was_hit_out != NULL) *was_hit_out = false;
   return NULL;
}

static inline bool svcore_llvm_was_hot(jit_cache_t *cache,
                                       const core_bc_shape_t *sh,
                                       bool is_4s, bool wdirty)
{
   (void)cache; (void)sh; (void)is_4s; (void)wdirty;
   return false;
}

static inline void svcore_llvm_mark_hot(jit_cache_t *cache,
                                        const core_bc_shape_t *sh,
                                        bool is_4s, bool wdirty)
{
   (void)cache; (void)sh; (void)is_4s; (void)wdirty;
}

static inline unsigned svcore_llvm_precompile_buf(jit_cache_t *cache,
                                                  const core_bc_buf_t *buf,
                                                  const uint32_t *shape_indices,
                                                  const uint8_t *is_4s_flags,
                                                  unsigned count,
                                                  unsigned nworkers,
                                                  bool hot_only,
                                                  unsigned *hits_out)
{
   (void)cache; (void)buf; (void)shape_indices; (void)is_4s_flags;
   (void)count; (void)nworkers; (void)hot_only;
   if (hits_out != NULL) *hits_out = 0;
   return 0;
}

static inline const char *svcore_llvm_opt_tier_name(bool hot)
{
   (void)hot;
   return "disabled";
}
#endif

#endif  // _SVCORE_CORE_BC_H
