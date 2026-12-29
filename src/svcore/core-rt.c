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

#include "util.h"
#include "array.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit.h"
#include "jit/jit-cache.h"
#include "jit/jit-priv.h"
#include "mir/mir-node.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "rt/island.h"
#include "rt/assert.h"
#include "rt/model.h"
#include "rt/structs.h"
#include "rt/sva.h"
#include "rt/wave.h"
#include "svcore/core-bc.h"
#include "svcore/core-ir.h"
#include "svcore/core-mt.h"
#include "svcore/core-rt.h"
#include "vhdl/vhdl-core-lower.h"
#include "svsim/svsim-rt.h"
#include "thread.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zstd.h>
#ifdef __MINGW32__
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef CRITICAL_SECTION   svll_mutex_t;
typedef CONDITION_VARIABLE svll_cond_t;
static inline void svll_mutex_init(svll_mutex_t *m)    { InitializeCriticalSection(m); }
static inline void svll_mutex_destroy(svll_mutex_t *m) { DeleteCriticalSection(m); }
static inline void svll_mutex_lock(svll_mutex_t *m)    { EnterCriticalSection(m); }
static inline void svll_mutex_unlock(svll_mutex_t *m)  { LeaveCriticalSection(m); }
static inline void svll_cond_init(svll_cond_t *c)      { InitializeConditionVariable(c); }
static inline void svll_cond_destroy(svll_cond_t *c)   { (void)c; }
static inline void svll_cond_signal(svll_cond_t *c)    { WakeConditionVariable(c); }
static inline void svll_cond_broadcast(svll_cond_t *c) { WakeAllConditionVariable(c); }
static inline void svll_cond_wait(svll_cond_t *c, svll_mutex_t *m) {
   SleepConditionVariableCS(c, m, INFINITE);
}
static inline void svll_cond_timedwait_ms(svll_cond_t *c, svll_mutex_t *m, uint32_t ms) {
   SleepConditionVariableCS(c, m, ms);
}
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t svll_mutex_t;
typedef pthread_cond_t  svll_cond_t;
static inline void svll_mutex_init(svll_mutex_t *m)    { pthread_mutex_init(m, NULL); }
static inline void svll_mutex_destroy(svll_mutex_t *m) { pthread_mutex_destroy(m); }
static inline void svll_mutex_lock(svll_mutex_t *m)    { pthread_mutex_lock(m); }
static inline void svll_mutex_unlock(svll_mutex_t *m)  { pthread_mutex_unlock(m); }
static inline void svll_cond_init(svll_cond_t *c)      { pthread_cond_init(c, NULL); }
static inline void svll_cond_destroy(svll_cond_t *c)   { pthread_cond_destroy(c); }
static inline void svll_cond_signal(svll_cond_t *c)    { pthread_cond_signal(c); }
static inline void svll_cond_broadcast(svll_cond_t *c) { pthread_cond_broadcast(c); }
static inline void svll_cond_wait(svll_cond_t *c, svll_mutex_t *m) {
   pthread_cond_wait(c, m);
}
static inline void svll_cond_timedwait_ms(svll_cond_t *c, svll_mutex_t *m, uint32_t ms) {
   struct timespec ts;
   clock_gettime(CLOCK_REALTIME, &ts);
   ts.tv_sec += ms / 1000u;
   ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
   if (ts.tv_nsec >= 1000000000L) {
      ts.tv_sec += 1;
      ts.tv_nsec -= 1000000000L;
   }
   (void)pthread_cond_timedwait(c, m, &ts);
}
#endif

////////////////////////////////////////////////////////////////////////////////
// Serialized Binary Descriptor Format (persisted in .elab.mir const data)

#define CORE_DESC_MAGIC    0x45524F43u   // "CORE"
#define CORE_DESC_VERSION  33u

typedef struct {
   uint32_t off;     // Offset into u64_pool
   uint16_t lo_w;    // First non-zero 64-bit word index
   uint16_t n_w;     // Number of contiguous stored words (0 => empty)
} core_desc_smask_t;

typedef enum {
   CORE_DOM_DERIVED     = (1u << 0),
   CORE_DOM_COMB_INIT   = (1u << 1),
   CORE_DOM_TWO_STATE   = (1u << 2),
   CORE_DOM_INIT_INV    = (1u << 3),   // COMB_INIT through an inversion
   CORE_DOM_VHDL_RISING = (1u << 4),   // IEEE 1164 rising_edge / falling_edge
   CORE_DOM_VHDL_EVENT1 = (1u << 5),   // clk'event and clk='1' (or '0')
} core_desc_dom_flags_t;

typedef enum {
   CORE_IO_TWO_STATE  = (1u << 0),
   CORE_IO_CLOCK      = (1u << 1),
   CORE_IO_ASYNC_RST  = (1u << 2),
   CORE_IO_WRITABLE   = (1u << 3),
   CORE_IO_WR_PROC    = (1u << 4),
   CORE_IO_VHDL_SCHED = (1u << 5),   // Publish via next-delta sched_island_publish
   CORE_IO_INIT_STD_U = (1u << 6),   // Uninitialized std_logic ('U' at t=0)
   CORE_IO_SCALAR_INT = (1u << 7),   // Scalar integer/enum rt_signal_t
   CORE_IO_INIT_ZERO  = (1u << 8),   // Explicit all-zero memory initializer
   CORE_IO_INIT_TABLE = (1u << 9),   // Explicit memory init table in u64_pool
   CORE_IO_SV_SIG     = (1u << 10),  // Signal uses Verilog/SV encoding (0/1/Z/X)
} core_desc_io_flags_t;

typedef enum {
   CORE_MAT_TWO_STATE  = (1u << 0),
   CORE_MAT_IS_MEM     = (1u << 1),
   CORE_MAT_SCALARISED = (1u << 2),
   CORE_MAT_WRITABLE   = (1u << 3),
   CORE_MAT_MEM_DOWN   = (1u << 4),
   CORE_MAT_DUMP_ONLY  = (1u << 5),   // Only a waveform dump reads the net
   CORE_MAT_SCALAR_INT = (1u << 7),   // Scalar integer/enum rt_signal_t
   CORE_MAT_SV_SIG     = (1u << 8),   // Signal uses Verilog/SV encoding (0/1/Z/X)
} core_desc_mat_flags_t;

typedef enum {
   VHDL_MODE_B    = 0,
   VHDL_MODE_CORE = 1,
} vhdl_core_mode_t;

typedef enum {
   CORE_INIT_X     = 0,
   CORE_INIT_Z     = 1,
   CORE_INIT_ZERO  = 2,
   CORE_INIT_CONST = 3,
   CORE_INIT_NET_X = 4,   // Guard sensitivity: a net with a driver
   CORE_INIT_STD_U = 5,   // Uninitialized VHDL std_logic ('U' -> a=0, b=1)
} core_desc_init_kind_t;

typedef struct {
   uint32_t magic;
   uint32_t version;
   uint32_t total_bytes;
   uint32_t root_name_str;

   uint32_t n_state_words;
   uint32_t n_next_words;
   uint32_t n_x_bits;
   uint32_t undriven_x_bit;

   uint32_t n_inputs;
   uint32_t n_outputs;
   uint32_t n_mats;
   uint32_t n_mems;
   uint32_t n_inits;

   uint32_t n_steps;
   uint32_t n_comb_parts;
   uint32_t n_latch_steps;
   uint32_t n_clk_domains;
   uint32_t n_ff_banks;
   uint32_t n_mw_banks;
   uint32_t n_memwrs;
   uint32_t n_arst_domains;
   uint32_t n_arst_banks;

   uint32_t n_slot_ranges;
   uint32_t n_rd_grps;
   uint32_t n_chg_grps;
   uint32_t n_ff_subs;
   uint32_t n_astars;
   uint32_t n_astar_sens;
   uint32_t n_viols;
   uint32_t n_svas;
   uint32_t n_sva_hists;
   uint32_t n_u32_pool;
   uint32_t n_u64_pool;
   uint32_t strtab_bytes;
   uint32_t step_gating_ok;
   uint32_t wave_dirty;
   uint32_t step_mask_words;
   uint32_t xmask_words;
   uint32_t n_passthroughs;
   uint32_t has_cutouts;
   uint32_t n_ext_inputs;
   uint32_t flags;   // core_reg_flags_t (CORE_REG_VHDL)
   uint32_t n_vhdl_states;
   uint32_t n_vhdl_cutouts;
   uint32_t n_bc_shapes;
   uint32_t n_bc_ins;
   uint32_t n_bc_u32;
   uint32_t n_bc_u64;
   uint32_t n_bc_scc_outs;
   uint32_t bc_raw_bytes;
   uint32_t bc_comp_bytes;
   uint32_t bc_pad;
} core_desc_hdr_t;

typedef struct {
   uint32_t slot;
   uint32_t width;
   uint32_t nwords;
   uint32_t x_bit;
   uint32_t flags;
   uint32_t name_str;
   uint32_t prod_kind;
   uint32_t prod_idx;
   uint32_t cons_ff_off;
   uint32_t cons_ff_count;
   uint32_t cons_mw_off;
   uint32_t cons_mw_count;
   core_desc_smask_t dirty_steps;
} core_desc_io_t;

typedef struct {
   uint32_t slot;
   uint32_t width;
   uint32_t nwords;
   uint32_t flags;        // core_vhdl_state_flags_t
   uint32_t mem_idx;
   uint32_t elem_stride;
   uint32_t depth;
   uint32_t x_bit;
} core_desc_vhdl_state_t;

typedef struct {
   uint32_t slot;
   uint32_t width;
   uint32_t nwords;
   uint32_t nelems;
   uint32_t flags;
   uint32_t block_str;
   uint32_t decl_str;
   uint32_t slot_pool_off;
   uint32_t prod_kind;
   uint32_t prod_idx;
} core_desc_mat_t;

typedef struct {
   uint32_t width;
   uint32_t nwords;
   uint32_t depth;
   uint32_t x_bit;
   uint32_t flags;
   uint32_t init_u64_off; // u64_pool offset when CORE_IO_INIT_TABLE is set
} core_desc_mem_t;

typedef struct {
   uint32_t slot;
   uint32_t width;
   uint32_t nwords;
   uint32_t kind;
   uint32_t u64_off;
   uint32_t x_bit;
} core_desc_init_t;

typedef struct {
   uint32_t kind;
   uint32_t idx;
   uint32_t chg_off;
   uint32_t chg_count;
} core_desc_step_t;

typedef struct {
   uint32_t cons_ff_off;
   uint32_t cons_ff_count;
   uint32_t cons_mw_off;
   uint32_t cons_mw_count;
   uint32_t flags;
   uint32_t pad;
   core_desc_smask_t succ;
} core_desc_chg_grp_t;

typedef struct {
   uint32_t bc_shape_idx;
   uint32_t smap_off;
   uint32_t x_bit;
   uint32_t is_scc;
   uint32_t wr_off;
   uint32_t wr_count;
   uint32_t rd_off;
   uint32_t rd_count;
   core_desc_smask_t dep_mask;
} core_desc_comb_t;

typedef struct {
   uint32_t bc_shape_idx;
   uint32_t smap_off;
   uint32_t x_bit;
   uint32_t wr_off;
   uint32_t wr_count;
   uint32_t rd_off;
   uint32_t rd_count;
   uint32_t pad;
   core_desc_smask_t dep_mask;
} core_desc_latch_t;

typedef struct {
   uint32_t clk_slot;
   uint32_t clk_bit;
   uint32_t clk_edge;
   uint32_t is_derived;
   uint32_t ff_bank_off;
   uint32_t ff_bank_count;
   uint32_t mw_bank_off;
   uint32_t mw_bank_count;
} core_desc_clk_dom_t;

typedef struct {
   uint32_t rel_off;
   uint32_t nwords;
   uint32_t cons_ff_off;
   uint32_t cons_ff_count;
   uint32_t cons_mw_off;
   uint32_t cons_mw_count;
   uint32_t flags;
   uint32_t pad;
   core_desc_smask_t dirty_steps;
} core_desc_ff_sub_t;

typedef struct {
   uint32_t bc_shape_idx;
   uint32_t smap_off;
   uint32_t state_off;
   uint32_t next_off;
   uint32_t nwords;
   uint32_t x_bit;
   uint32_t rd_off;
   uint32_t rd_count;
   uint32_t cons_ff_off;
   uint32_t cons_ff_count;
   uint32_t cons_mw_off;
   uint32_t cons_mw_count;
   uint32_t sub_off;
   uint32_t sub_count;
   core_desc_smask_t dep_mask;
   core_desc_smask_t dirty_steps;
} core_desc_ff_bank_t;

typedef struct {
   uint32_t bc_shape_idx;
   uint32_t smap_off;
   uint32_t mw_off;
   uint32_t mw_count;
   uint32_t rd_off;
   uint32_t rd_count;
   core_desc_smask_t dep_mask;
   core_desc_smask_t dirty_steps;
} core_desc_mw_bank_t;

typedef struct {
   uint32_t mem_idx;
   uint32_t next_off;
   uint32_t bit_lo;
   uint32_t bit_width;
} core_desc_memwr_t;

typedef struct {
   uint32_t rst_slot;
   uint32_t rst_bit;
   uint32_t rst_edge;
   uint32_t is_derived;
   uint32_t bank_off;
   uint32_t bank_count;
   uint32_t mw_bank_off;
   uint32_t mw_bank_count;
   uint32_t xedge_ff_off;
   uint32_t xedge_ff_count;
   uint32_t xedge_mw_off;
   uint32_t xedge_mw_count;
   uint32_t xedge_p_off;
   uint32_t xedge_p_count;
} core_desc_arst_dom_t;

typedef struct {
   uint32_t bc_shape_idx;
   uint32_t smap_off;
   uint32_t aff_ff_off;
   uint32_t aff_ff_count;
   core_desc_smask_t dep_mask;
   core_desc_smask_t dirty_steps;
} core_desc_arst_bank_t;

typedef struct {
   uint32_t x_bit;
   uint32_t sr_off;
   uint32_t sr_count;
} core_desc_rd_grp_t;

typedef struct {
   uint32_t unfired_slot;
   uint32_t sens_off;
   uint32_t sens_count;
   uint32_t cons_ff_off;
   uint32_t cons_ff_count;
   uint32_t cons_mw_off;
   uint32_t cons_mw_count;
   uint32_t mem_off;      // u32_pool: memories whose writes fire the block
   uint32_t mem_count;
   uint32_t flags;
   core_desc_smask_t dirty_steps;
} core_desc_astar_t;

typedef struct {
   uint32_t slot;
   uint32_t width;
   uint32_t nwords;
   uint32_t init_kind;
   uint32_t u64_off;
   uint32_t multi_nba_bank;
} core_desc_astar_sens_t;

typedef enum {
   CORE_VIOL_F_IS_CASE     = (1u << 0),
   CORE_VIOL_F_IS_SEQ      = (1u << 1),
   CORE_VIOL_F_COND_CONST1 = (1u << 2),
   CORE_VIOL_F_RST_CONST1  = (1u << 3),
} core_desc_viol_flags_t;

typedef struct {
   uint32_t kind;
   uint32_t flags;
   uint32_t cond_slot;
   uint32_t rst_slot;
   uint32_t clk_dom_id;
   uint32_t arst_dom_id;
   uint32_t sens_off;
   uint32_t sens_count;
} core_desc_viol_t;

typedef enum {
   CORE_SVA_F_LEAF_CONST = (1u << 0),
   CORE_SVA_F_HAS_DIS    = (1u << 1),
   CORE_SVA_F_DIS_CONST  = (1u << 2),
   CORE_SVA_F_DIS_CONST1 = (1u << 3),
   CORE_SVA_F_IS_COVER   = (1u << 4),
   CORE_SVA_F_IS_ASSUME  = (1u << 5),
   CORE_SVA_F_HAS_PASS   = (1u << 6),
} core_desc_sva_flags_t;

typedef struct {
   uint32_t clk_dom_id;
   uint32_t flags;
   uint32_t leaf_slot;
   uint32_t dis_slot;
   uint64_t leaf_const_mask;
   uint32_t nleaves;
   uint32_t pad;
} core_desc_sva_t;

typedef enum {
   CORE_SVA_HF_ARG_CONST   = (1u << 0),
   CORE_SVA_HF_HAS_GATE    = (1u << 1),
   CORE_SVA_HF_GATE_CONST  = (1u << 2),
   CORE_SVA_HF_GATE_CONST1 = (1u << 3),
} core_desc_sva_hist_flags_t;

typedef struct {
   uint32_t          sva_idx;
   uint32_t          flags;
   uint32_t          depth;
   uint32_t          width;
   uint32_t          out_slot;
   uint32_t          out_x_bit;
   uint32_t          arg_slot;
   uint32_t          gate_slot;
   uint64_t          arg_const_a;
   uint64_t          arg_const_b;
   core_desc_smask_t dirty_steps;
} core_desc_sva_hist_t;

typedef struct {
   uint32_t in_idx;
   uint32_t block_str;
   uint32_t decl_str;
} core_desc_ext_in_t;

typedef struct {
   const core_desc_hdr_t        *hdr;
   const core_desc_io_t         *inputs;
   const core_desc_io_t         *outputs;
   const core_desc_mat_t        *mats;
   const core_desc_ext_in_t     *ext_inputs;
   const core_desc_mem_t        *mems;
   const core_desc_init_t       *inits;
   const core_desc_step_t       *steps;
   const core_desc_comb_t       *comb_parts;
   const core_desc_latch_t      *latch_steps;
   const core_desc_clk_dom_t    *clk_domains;
   const core_desc_ff_bank_t    *ff_banks;
   const core_desc_mw_bank_t    *mw_banks;
   const core_desc_memwr_t      *memwrs;
   const core_desc_arst_dom_t   *arst_domains;
   const core_desc_arst_bank_t  *arst_banks;
   const core_slot_range_t      *slot_ranges;
   const core_desc_rd_grp_t     *rd_grps;
   const core_desc_chg_grp_t    *chg_grps;
   const core_desc_ff_sub_t     *ff_subs;
   const core_desc_astar_t      *astars;
   const core_desc_astar_sens_t *astar_sens;
   const core_desc_viol_t       *viols;
   const core_desc_sva_t        *svas;
   const core_desc_sva_hist_t   *sva_hists;
   const core_desc_vhdl_state_t *vhdl_states;
   const uint32_t               *vhdl_cutouts;
   const uint32_t               *u32_pool;
   const uint64_t               *u64_pool;
   const char                   *strtab;
   const uint8_t                *bc_comp_ptr;
   core_bc_view_t                bc;
} core_desc_view_t;

////////////////////////////////////////////////////////////////////////////////
// Descriptor Builder

typedef struct {
   A(char)  strtab;
   shash_t *str_dedup;
} strtab_builder_t;

static uint32_t strtab_add(strtab_builder_t *sb, const char *s)
{
   if (s == NULL)
      s = "";
   void *ex = shash_get(sb->str_dedup, s);
   if (ex != NULL)
      return (uint32_t)((uintptr_t)ex - 1u);

   const uint32_t off = sb->strtab.count;
   const size_t len = strlen(s) + 1;
   ARESERVE(sb->strtab, off + len);
   memcpy(sb->strtab.items + off, s, len);
   sb->strtab.count = off + (uint32_t)len;
   shash_put(sb->str_dedup, s, (void *)(uintptr_t)(off + 1u));
   return off;
}

static int cmp_slot_range(const void *a, const void *b)
{
   const core_slot_range_t *ra = a, *rb = b;
   if (ra->slot != rb->slot)
      return ra->slot < rb->slot ? -1 : 1;
   if (ra->nwords != rb->nwords)
      return ra->nwords < rb->nwords ? -1 : 1;
   return 0;
}

static int cmp_rd_slot(const void *a, const void *b)
{
   const core_rd_slot_t *ra = a, *rb = b;
   if (ra->x_bit != rb->x_bit)
      return ra->x_bit < rb->x_bit ? -1 : 1;
   if (ra->slot != rb->slot)
      return ra->slot < rb->slot ? -1 : 1;
   if (ra->nwords != rb->nwords)
      return ra->nwords < rb->nwords ? -1 : 1;
   return 0;
}

typedef A(core_slot_range_t) slot_range_list_t;
typedef A(core_desc_rd_grp_t) rd_grp_list_t;

static void build_rd_grps(core_rd_slot_t *tmp, uint32_t n,
                          slot_range_list_t *sr_out, rd_grp_list_t *grp_out,
                          uint32_t *grp_off, uint32_t *grp_count)
{
   *grp_off = grp_out->count;
   if (n == 0) {
      *grp_count = 0;
      return;
   }
   qsort(tmp, n, sizeof(core_rd_slot_t), cmp_rd_slot);
   uint32_t i = 0;
   while (i < n) {
      const uint16_t xb = tmp[i].x_bit;
      const uint32_t sr_start = sr_out->count;
      core_slot_range_t cur = { .slot = tmp[i].slot, .nwords = tmp[i].nwords };
      i++;
      while (i < n && tmp[i].x_bit == xb) {
         const uint32_t cur_end = cur.slot + cur.nwords;
         const uint32_t nxt_end = tmp[i].slot + tmp[i].nwords;
         if (tmp[i].slot <= cur_end) {
            if (nxt_end > cur_end)
               cur.nwords = nxt_end - cur.slot;
         }
         else {
            APUSH(*sr_out, cur);
            cur.slot = tmp[i].slot;
            cur.nwords = tmp[i].nwords;
         }
         i++;
      }
      APUSH(*sr_out, cur);
      core_desc_rd_grp_t grp = {
         .x_bit    = xb,
         .sr_off   = sr_start,
         .sr_count = sr_out->count - sr_start,
      };
      APUSH(*grp_out, grp);
   }
   *grp_count = grp_out->count - *grp_off;
}

static void coalesce_ranges(core_slot_range_t *tmp, uint32_t n,
                            slot_range_list_t *out,
                            uint32_t *wr_off, uint32_t *wr_count)
{
   *wr_off = out->count;
   if (n == 0) {
      *wr_count = 0;
      return;
   }
   qsort(tmp, n, sizeof(core_slot_range_t), cmp_slot_range);
   core_slot_range_t cur = tmp[0];
   for (uint32_t i = 1; i < n; i++) {
      const uint32_t cur_end = cur.slot + cur.nwords;
      const uint32_t nxt_end = tmp[i].slot + tmp[i].nwords;
      if (tmp[i].slot <= cur_end) {
         if (nxt_end > cur_end)
            cur.nwords = nxt_end - cur.slot;
      }
      else {
         APUSH(*out, cur);
         cur = tmp[i];
      }
   }
   APUSH(*out, cur);
   *wr_count = out->count - *wr_off;
}

static inline size_t align8(size_t n)
{
   return (n + 7u) & ~(size_t)7u;
}

typedef A(uint64_t) u64_list_t;

static core_desc_smask_t pack_smask(u64_list_t *u64_pool, const uint64_t *mask,
                                    uint32_t smw)
{
   core_desc_smask_t res = { 0, 0, 0 };
   if (mask == NULL || smw == 0)
      return res;
   uint32_t lo = 0;
   while (lo < smw && mask[lo] == 0)
      lo++;
   if (lo == smw)
      return res;
   uint32_t hi = smw;
   while (hi > lo && mask[hi - 1u] == 0)
      hi--;
   res.off = u64_pool->count;
   res.lo_w = (uint16_t)lo;
   res.n_w = (uint16_t)(hi - lo);
   for (uint32_t w = lo; w < hi; w++)
      APUSH(*u64_pool, mask[w]);
   return res;
}

static inline void desc_smask_or(uint64_t *dst, const uint64_t *u64_pool,
                                 core_desc_smask_t m)
{
   if (m.n_w == 0)
      return;
   const uint64_t *src = u64_pool + m.off;
   uint64_t *d = dst + m.lo_w;
   for (uint32_t k = 0; k < m.n_w; k++)
      d[k] |= src[k];
}

static inline bool desc_xmask_overlaps(const uint64_t *has_x,
                                       const uint64_t *u64_pool,
                                       core_desc_smask_t m)
{
   if (m.n_w == 0)
      return false;
   const uint64_t *src = u64_pool + m.off;
   const uint64_t *hx = has_x + m.lo_w;
   uint64_t acc = 0;
   for (uint32_t k = 0; k < m.n_w; k++)
      acc |= (hx[k] & src[k]);
   return acc != 0;
}

static inline bool desc_xmask_test(const uint64_t *u64_pool,
                                   core_desc_smask_t m, uint32_t bit)
{
   const uint32_t w = bit >> 6;
   if (w < m.lo_w || w >= (uint32_t)m.lo_w + m.n_w)
      return false;
   return (u64_pool[m.off + (w - m.lo_w)] & (UINT64_C(1) << (bit & 63u))) != 0;
}

static int32_t port_copy_source(const core_region_t *r, const core_sched_t *s,
                                int32_t nid)
{
   // A net connected to the output port of a cutout (or driven purely by a
   // chain of direct copies of a writable cut-point input) is the input of the
   // region which the port drives: the guard of an always @ reading the net
   // watches the events of that input, as the kernel has
   const core_net_t *net = &(r->nets.items[nid]);
   if (net->driver_v < 0)
      return nid;

   if (net->flags & CORE_NET_PORT_COPY) {
      const core_vert_t *v = &(r->verts.items[net->driver_v]);
      if (v->op == CORE_OP_NET_RD && v->a >= 0 && v->a < (int32_t)r->nets.count) {
         const core_net_t *src = &(r->nets.items[v->a]);
         if ((src->flags & CORE_NET_INPUT) && src->width == net->width
             && src->is_two_state == net->is_two_state
             && s->net_slot[v->a] != CORE_NO_SLOT)
            return v->a;
      }
   }

   // Statement-level cut points (e.g. assign #d o = i) leave the cell inside
   // the region and expose the target as a CORE_NET_INPUT | CORE_NET_WRITABLE
   // input without setting CORE_NET_PORT_COPY on the connected parent net.
   if (!(net->flags & (CORE_NET_FF | CORE_NET_LATCH | CORE_NET_INPUT))
       && net->init_v < 0) {
      int32_t cur = nid;
      for (int hop = 0; hop < 8 && cur >= 0; hop++) {
         const core_net_t *cn = &(r->nets.items[cur]);
         if (cn->driver_v < 0
             || r->verts.items[cn->driver_v].op != CORE_OP_NET_RD)
            break;
         int32_t nxt = r->verts.items[cn->driver_v].a;
         while (nxt >= 0 && nxt < (int32_t)r->nets.count
                && r->nets.items[nxt].alias_to >= 0)
            nxt = r->nets.items[nxt].alias_to;
         if (nxt < 0 || nxt >= (int32_t)r->nets.count)
            break;
         const core_net_t *sn = &(r->nets.items[nxt]);
         if (sn->width != net->width || sn->is_two_state != net->is_two_state)
            break;
         if ((sn->flags & CORE_NET_INPUT) && (sn->flags & CORE_NET_WRITABLE)) {
            if (s->net_slot[nxt] != CORE_NO_SLOT)
               return nxt;
            break;
         }
         if ((sn->flags & (CORE_NET_FF | CORE_NET_LATCH | CORE_NET_INPUT))
             || sn->init_v >= 0)
            break;
         cur = nxt;
      }
   }

   return nid;
}

static inline size_t core_bc_payload_bytes(uint32_t n_ins, uint32_t n_u32,
                                           uint32_t n_u64, uint32_t n_scc_outs)
{
   return align8((size_t)n_ins      * sizeof(core_bc_ins_t))
        + align8((size_t)n_u32      * sizeof(uint32_t))
        + align8((size_t)n_u64      * sizeof(uint64_t))
        + align8((size_t)n_scc_outs * sizeof(core_bc_scc_out_t));
}

void *svcore_build_desc(const core_region_t *r, size_t *out_size)
{
   assert(r != NULL && r->sched != NULL && !r->sched->failed);
   const core_sched_t *s = r->sched;
   const uint32_t smw = s->step_mask_words;
   const uint32_t xmw = s->xmask_words;

   strtab_builder_t sb = {
      .strtab    = AINIT,
      .str_dedup = shash_new(256),
   };
   (void)strtab_add(&sb, "");

   A(core_desc_io_t) inputs = AINIT;
   A(core_desc_io_t) outputs = AINIT;
   A(core_desc_mat_t) mats = AINIT;
   A(core_desc_ext_in_t) ext_inputs = AINIT;
   A(core_desc_mem_t) mems = AINIT;
   A(core_desc_init_t) inits = AINIT;
   A(core_desc_step_t) steps = AINIT;
   A(core_desc_comb_t) comb_parts = AINIT;
   A(core_desc_latch_t) latch_steps = AINIT;
   A(core_desc_clk_dom_t) clk_domains = AINIT;
   A(core_desc_ff_bank_t) ff_banks = AINIT;
   A(core_desc_mw_bank_t) mw_banks = AINIT;
   A(core_desc_memwr_t) memwrs = AINIT;
   A(core_desc_arst_dom_t) arst_domains = AINIT;
   A(core_desc_arst_bank_t) arst_banks = AINIT;
   slot_range_list_t slot_ranges = AINIT;
   rd_grp_list_t rd_grps = AINIT;
   A(core_desc_chg_grp_t) chg_grps = AINIT;
   A(core_desc_ff_sub_t) ff_subs = AINIT;
   A(core_desc_astar_t) astars = AINIT;
   A(core_desc_astar_sens_t) astar_sens = AINIT;
   A(core_desc_viol_t) viols = AINIT;
   A(core_desc_sva_t) svas = AINIT;
   A(core_desc_sva_hist_t) sva_hists = AINIT;
   A(core_desc_vhdl_state_t) vhdl_states = AINIT;
   A(uint32_t) vhdl_cutouts = AINIT;
   A(uint32_t) u32_pool = AINIT;
   u64_list_t u64_pool = AINIT;

   const uint32_t root_name_str = strtab_add(&sb, istr(r->root_name));

   // Map writable input/output/mat indices from r->writables
   uint32_t *wr_in_to_out LOCAL = xmalloc_array(MAX(1u, r->inputs.count),
                                                sizeof(uint32_t));
   uint8_t *wr_in_proc LOCAL = xcalloc_array(MAX(1u, r->inputs.count), 1);
   uint8_t *wr_out_flags LOCAL = xcalloc_array(MAX(1u, r->outputs.count), 1);
   uint8_t *wr_mat_flag LOCAL = xcalloc_array(MAX(1u, r->mat_nets.count), 1);
   for (unsigned i = 0; i < r->inputs.count; i++)
      wr_in_to_out[i] = CORE_NO_SLOT;
   for (unsigned i = 0; i < r->writables.count; i++) {
      const core_writable_t *cw = &(r->writables.items[i]);
      if (cw->in_idx < r->inputs.count) {
         wr_in_to_out[cw->in_idx] = cw->out_idx;
         if (cw->is_proc_var)
            wr_in_proc[cw->in_idx] = 1;
      }
      if (cw->out_idx < r->outputs.count) {
         wr_out_flags[cw->out_idx] |= CORE_IO_WRITABLE;
         if (cw->is_proc_var)
            wr_out_flags[cw->out_idx] |= CORE_IO_WR_PROC;
      }
      if (cw->mat_idx < r->mat_nets.count)
         wr_mat_flag[cw->mat_idx] = 1;
   }

   // Inputs
   for (unsigned i = 0; i < r->inputs.count; i++) {
      const int32_t nid = r->inputs.items[i];
      const core_net_t *net = &(r->nets.items[nid]);
      uint32_t fl = 0;
      if (net->is_two_state) fl |= CORE_IO_TWO_STATE;
      if (net->flags & CORE_NET_CLOCK) fl |= CORE_IO_CLOCK;
      if (net->flags & CORE_NET_ASYNC_RST) fl |= CORE_IO_ASYNC_RST;
      if (net->flags & CORE_NET_SCALAR_INT) fl |= CORE_IO_SCALAR_INT;
      if (net->flags & CORE_NET_INIT_STD_U) fl |= CORE_IO_INIT_STD_U;
      if (net->flags & CORE_NET_SV_SIG) fl |= CORE_IO_SV_SIG;
      if (wr_in_to_out[i] != CORE_NO_SLOT) {
         fl |= CORE_IO_WRITABLE;
         if (wr_in_proc[i])
            fl |= CORE_IO_WR_PROC;
      }
      const uint32_t cff_off = u32_pool.count;
      if (s->in_cons_ff != NULL) {
         for (unsigned k = 0; k < s->in_cons_ff[i].count; k++)
            APUSH(u32_pool, s->in_cons_ff[i].items[k]);
      }
      const uint32_t cff_cnt = u32_pool.count - cff_off;
      const uint32_t cmw_off = u32_pool.count;
      if (s->in_cons_mw != NULL) {
         for (unsigned k = 0; k < s->in_cons_mw[i].count; k++)
            APUSH(u32_pool, s->in_cons_mw[i].items[k]);
      }
      const uint32_t cmw_cnt = u32_pool.count - cmw_off;
      core_desc_io_t io = {
         .slot          = s->net_slot[nid],
         .width         = net->width,
         .nwords        = core_nwords(net->width),
         .x_bit         = s->net_x_bit[nid],
         .flags         = fl,
         .name_str      = strtab_add(&sb, istr(net->hier_name)),
         .prod_idx      = wr_in_to_out[i],
         .cons_ff_off   = cff_off,
         .cons_ff_count = cff_cnt,
         .cons_mw_off   = cmw_off,
         .cons_mw_count = cmw_cnt,
      };
      if (s->in_dirty_steps != NULL && smw > 0)
         io.dirty_steps = pack_smask(&u64_pool, s->in_dirty_steps + (size_t)i * smw,
                                     smw);
      APUSH(inputs, io);
   }

   // Outputs
   for (unsigned i = 0; i < r->outputs.count; i++) {
      const int32_t nid = r->outputs.items[i];
      const core_net_t *net = &(r->nets.items[nid]);
      uint32_t fl = wr_out_flags[i];
      if (net->is_two_state) fl |= CORE_IO_TWO_STATE;
      if ((r->flags & CORE_REG_VHDL) && !(net->flags & CORE_NET_SV_SIG))
         fl |= CORE_IO_VHDL_SCHED;
      if (net->flags & CORE_NET_SCALAR_INT) fl |= CORE_IO_SCALAR_INT;
      if (net->flags & CORE_NET_INIT_STD_U) fl |= CORE_IO_INIT_STD_U;
      if (net->flags & CORE_NET_SV_SIG) fl |= CORE_IO_SV_SIG;
      core_desc_io_t io = {
         .slot      = s->net_slot[nid],
         .width     = net->width,
         .nwords    = core_nwords(net->width),
         .x_bit     = s->net_x_bit[nid],
         .flags     = fl,
         .name_str  = strtab_add(&sb, istr(net->hier_name)),
         .prod_kind = s->out_prod_kind != NULL ? s->out_prod_kind[i] : CORE_PROD_ALWAYS,
         .prod_idx  = s->out_prod_idx != NULL ? s->out_prod_idx[i] : 0,
      };
      APUSH(outputs, io);
   }

   // Materialised nets (targets of external V_HIER_REF reads)
   for (unsigned i = 0; i < r->mat_nets.count; i++) {
      const core_mat_t *m = &(r->mat_nets.items[i]);
      tree_t hier = tree_decl(m->block, 0);
      assert(tree_kind(hier) == T_HIER);
      const uint32_t blk_s = strtab_add(&sb, istr(tree_ident(hier)));
      const char *dname = (m->decl != NULL)
         ? istr(vlog_ident(m->decl))
         : (i < r->vhdl_mat_binds.count && r->vhdl_mat_binds.items[i].decl != NULL
            ? istr(tree_ident(r->vhdl_mat_binds.items[i].decl)) : "");
      const uint32_t dec_s = strtab_add(&sb, dname);

      int32_t cur_nid = m->raw_nid;
      while (r->nets.items[cur_nid].alias_to >= 0)
         cur_nid = r->nets.items[cur_nid].alias_to;
      const core_net_t *net = &(r->nets.items[cur_nid]);

      uint32_t fl = 0;
      if (net->is_two_state) fl |= CORE_MAT_TWO_STATE;
      if (net->flags & CORE_NET_SCALAR_INT) fl |= CORE_MAT_SCALAR_INT;
      if (net->flags & CORE_NET_SV_SIG) fl |= CORE_MAT_SV_SIG;
      if (wr_mat_flag[i]
          || ((net->flags & CORE_NET_WRITABLE) && !(net->flags & CORE_NET_INPUT)))
         fl |= CORE_MAT_WRITABLE;
      uint32_t slot = CORE_NO_SLOT;
      uint32_t pool_off = 0;

      if (m->dump_only && !(fl & CORE_MAT_WRITABLE))
         fl |= CORE_MAT_DUMP_ONLY;

      if (m->is_mem) {
         fl |= CORE_MAT_IS_MEM;
         if (!net->mem_up)
            fl |= CORE_MAT_MEM_DOWN;
         slot = s->mem_idx_of_net[cur_nid];
         assert(slot != CORE_NO_SLOT);
      }
      else if (m->is_scalarised) {
         fl |= CORE_MAT_SCALARISED;
         if (m->decl != NULL && vlog_ranges(m->decl) == 1) {
            int64_t l = 0, rr = 0;
            if (vlog_bounds(vlog_range(m->decl, 0), &l, &rr) && l > rr)
               fl |= CORE_MAT_MEM_DOWN;
         }
         pool_off = u32_pool.count;
         for (uint32_t k = 0; k < m->nelems; k++) {
            int32_t enid = m->raw_nid + (int32_t)k;
            while (r->nets.items[enid].alias_to >= 0)
               enid = r->nets.items[enid].alias_to;
            APUSH(u32_pool, s->net_slot[enid]);
         }
      }
      else {
         slot = s->net_slot[cur_nid];
         assert(slot != CORE_NO_SLOT);
      }

      core_desc_mat_t dm = {
         .slot          = slot,
         .width         = net->width,
         .nwords        = core_nwords(net->width),
         .nelems        = m->nelems,
         .flags         = fl,
         .block_str     = blk_s,
         .decl_str      = dec_s,
         .slot_pool_off = pool_off,
         .prod_kind     = s->mat_prod_kind != NULL ? s->mat_prod_kind[i] : CORE_PROD_ALWAYS,
         .prod_idx      = s->mat_prod_idx != NULL ? s->mat_prod_idx[i] : 0,
      };
      APUSH(mats, dm);
   }

   for (unsigned i = 0; i < r->ext_inputs.count; i++) {
      const core_ext_input_t *ei = &(r->ext_inputs.items[i]);
      core_desc_ext_in_t dei = {
         .in_idx    = ei->in_idx,
         .block_str = strtab_add(&sb, istr(ei->target_hier)),
         .decl_str  = strtab_add(&sb, istr(ei->target_decl)),
      };
      APUSH(ext_inputs, dei);
   }

   // Memories
   for (unsigned i = 0; i < r->memories.count; i++) {
      const core_net_t *net = &(r->nets.items[r->memories.items[i]]);
      const uint32_t nw = core_nwords(net->width);
      uint32_t mfl = net->is_two_state ? CORE_IO_TWO_STATE : 0;
      if (net->flags & CORE_NET_SV_SIG) mfl |= CORE_IO_SV_SIG;
      uint32_t init_off = 0;
      if (net->has_mem_init && net->mem_init_a != NULL) {
         mfl |= CORE_IO_INIT_TABLE;
         init_off = u64_pool.count;
         const size_t ntot = (size_t)net->mem_depth * nw;
         for (size_t wi = 0; wi < ntot; wi++)
            APUSH(u64_pool, net->mem_init_a[wi]);
         if (!(mfl & CORE_IO_TWO_STATE)) {
            if (net->mem_init_b != NULL) {
               for (size_t wi = 0; wi < ntot; wi++)
                  APUSH(u64_pool, net->mem_init_b[wi]);
            }
            else {
               for (size_t wi = 0; wi < ntot; wi++)
                  APUSH(u64_pool, UINT64_C(0));
            }
         }
      }
      else if ((r->flags & CORE_REG_VHDL) && !(net->flags & CORE_NET_SV_SIG)
               && !(net->flags & CORE_NET_INIT_STD_U)) {
         mfl |= CORE_IO_INIT_ZERO;
      }
      core_desc_mem_t dm = {
         .width        = net->width,
         .nwords       = nw,
         .depth        = net->mem_depth,
         .x_bit        = s->mem_x_bit[i],
         .flags        = mfl,
         .init_u64_off = init_off,
      };
      APUSH(mems, dm);
   }

   // Initializers for all slotted non-input non-pure-comb nets (and SCC nets)
   for (unsigned nid = 0; nid < r->nets.count; nid++) {
      const core_net_t *net = &(r->nets.items[nid]);
      if (net->alias_to >= 0 || net->is_mem)
         continue;
      const uint32_t slot = s->net_slot[nid];
      if (slot == CORE_NO_SLOT)
         continue;
      if (net->flags & CORE_NET_INPUT)
         continue;

      const bool is_state = (net->flags & (CORE_NET_FF | CORE_NET_LATCH)) != 0;
      const bool is_undriven = !is_state && net->driver_v < 0
         && !(net->flags & CORE_NET_ASTAR_UNFIRED);
      const bool is_scc = s->net_in_scc[nid] != 0;
      const bool is_asens = s->net_is_astar_sens != NULL
         && s->net_is_astar_sens[nid] != 0;
      if (!is_state && !is_undriven && !is_scc && !is_asens)
         continue;

      const uint32_t nw = core_nwords(net->width);
      uint32_t kind = CORE_INIT_X;
      uint32_t u64_off = 0;

      if (net->init_v >= 0
          && r->verts.items[net->init_v].op == CORE_OP_CONST) {
         const core_vert_t *cv = &(r->verts.items[net->init_v]);
         kind = CORE_INIT_CONST;
         u64_off = u64_pool.count;
         for (uint32_t w = 0; w < nw; w++) {
            uint64_t ca = w < cv->const_nwords ? r->const_a.items[cv->const_off + w] : 0;
            if (net->is_two_state) {
               uint64_t cb = w < cv->const_nwords ? r->const_b.items[cv->const_off + w] : 0;
               ca &= ~cb;
            }
            APUSH(u64_pool, ca);
         }
         for (uint32_t w = 0; w < nw; w++) {
            uint64_t cb = (net->is_two_state || w >= cv->const_nwords)
               ? 0 : r->const_b.items[cv->const_off + w];
            APUSH(u64_pool, cb);
         }
      }
      else if (net->is_two_state) {
         kind = CORE_INIT_ZERO;
      }
      else if (net->flags & CORE_NET_INIT_STD_U) {
         kind = CORE_INIT_STD_U;
      }
      else if (is_undriven && net->decl != NULL
               && vlog_kind(net->decl) == V_NET_DECL) {
         kind = CORE_INIT_Z;
      }
      else {
         kind = CORE_INIT_X;
      }

      core_desc_init_t di = {
         .slot    = slot,
         .width   = net->width,
         .nwords  = nw,
         .kind    = kind,
         .u64_off = u64_off,
         .x_bit   = s->net_x_bit[nid],
      };
      APUSH(inits, di);
   }

   // Steps & per-step output-change groups
   for (unsigned i = 0; i < s->steps.count; i++) {
      const uint32_t cg_off = chg_grps.count;
      const uint32_t s_off = s->step_chg_off != NULL ? s->step_chg_off[i] : 0;
      const uint32_t s_cnt = s->step_chg_count != NULL ? s->step_chg_count[i] : 0;
      for (uint32_t g = 0; g < s_cnt; g++) {
         const core_chg_group_t *cg = &(s->chg_groups.items[s_off + g]);
         const uint32_t cff_off = u32_pool.count;
         for (unsigned k = 0; k < cg->cons_ff.count; k++)
            APUSH(u32_pool, cg->cons_ff.items[k]);
         const uint32_t cff_cnt = u32_pool.count - cff_off;
         const uint32_t cmw_off = u32_pool.count;
         for (unsigned k = 0; k < cg->cons_mw.count; k++)
            APUSH(u32_pool, cg->cons_mw.items[k]);
         const uint32_t cmw_cnt = u32_pool.count - cmw_off;
         core_desc_chg_grp_t dcg = {
            .cons_ff_off   = cff_off,
            .cons_ff_count = cff_cnt,
            .cons_mw_off   = cmw_off,
            .cons_mw_count = cmw_cnt,
            .flags         = cg->flags,
         };
         if (cg->succ_off != UINT32_MAX && smw > 0)
            dcg.succ = pack_smask(&u64_pool, s->smask_pool.items + cg->succ_off,
                                  smw);
         APUSH(chg_grps, dcg);
      }
      core_desc_step_t st = {
         .kind      = (uint32_t)s->steps.items[i].kind,
         .idx       = s->steps.items[i].idx,
         .chg_off   = cg_off,
         .chg_count = chg_grps.count - cg_off,
      };
      APUSH(steps, st);
   }

   // Comb partitions + their written & producer-grouped read slot ranges
   A(core_slot_range_t) tmp_ranges = AINIT;
   A(core_rd_slot_t) tmp_rd = AINIT;
   for (unsigned p = 0; p < s->comb_parts.count; p++) {
      const core_comb_part_t *cp = &(s->comb_parts.items[p]);
      tmp_ranges.count = 0;
      for (unsigned i = 0; i < cp->verts.count; i++) {
         const int32_t vid = cp->verts.items[i];
         const uint32_t vslot = s->vert_slot[vid];
         if (vslot != CORE_NO_SLOT && r->verts.items[vid].op != CORE_OP_NET_RD) {
            core_slot_range_t sr = {
               .slot   = vslot,
               .nwords = core_nwords(r->verts.items[vid].width),
            };
            APUSH(tmp_ranges, sr);
         }
      }
      for (unsigned i = 0; i < cp->out_nets.count; i++) {
         const int32_t nid = cp->out_nets.items[i];
         const uint32_t nslot = s->net_slot[nid];
         if (nslot != CORE_NO_SLOT) {
            core_slot_range_t sr = {
               .slot   = nslot,
               .nwords = core_nwords(r->nets.items[nid].width),
            };
            APUSH(tmp_ranges, sr);
         }
      }

      uint32_t wr_off = 0, wr_count = 0;
      coalesce_ranges(tmp_ranges.items, tmp_ranges.count, &slot_ranges,
                      &wr_off, &wr_count);

      tmp_rd.count = 0;
      for (unsigned i = 0; i < cp->rd_slots.count; i++)
         APUSH(tmp_rd, cp->rd_slots.items[i]);
      uint32_t rd_off = 0, rd_count = 0;
      build_rd_grps(tmp_rd.items, tmp_rd.count, &slot_ranges, &rd_grps,
                    &rd_off, &rd_count);

      uint32_t smap_off = CORE_NO_SLOT;
      if (cp->smap_2s.count > 0) {
         smap_off = u32_pool.count;
         for (unsigned k = 0; k < cp->smap_2s.count; k++)
            APUSH(u32_pool, cp->smap_2s.items[k]);
      }

      core_desc_comb_t dc = {
         .bc_shape_idx = cp->bc_shape_idx,
         .smap_off     = smap_off,
         .x_bit        = cp->x_bit,
         .is_scc       = cp->is_scc ? 1u : 0u,
         .wr_off       = wr_off,
         .wr_count     = wr_count,
         .rd_off       = rd_off,
         .rd_count     = rd_count,
      };
      if (cp->dep_mask_off != UINT32_MAX && xmw > 0)
         dc.dep_mask = pack_smask(&u64_pool,
                                  s->xmask_pool.items + cp->dep_mask_off, xmw);
      APUSH(comb_parts, dc);
   }

   // Latch steps + their written & read slot ranges
   for (unsigned l = 0; l < s->latch_steps.count; l++) {
      const core_latch_step_t *ls = &(s->latch_steps.items[l]);
      tmp_ranges.count = 0;
      for (unsigned i = 0; i < ls->latch_ids.count; i++) {
         const int32_t nid = r->latches.items[ls->latch_ids.items[i]].net_id;
         core_slot_range_t sr = {
            .slot   = s->net_slot[nid],
            .nwords = core_nwords(r->nets.items[nid].width),
         };
         APUSH(tmp_ranges, sr);
      }

      uint32_t wr_off = 0, wr_count = 0;
      coalesce_ranges(tmp_ranges.items, tmp_ranges.count, &slot_ranges,
                      &wr_off, &wr_count);

      tmp_rd.count = 0;
      for (unsigned i = 0; i < ls->rd_slots.count; i++)
         APUSH(tmp_rd, ls->rd_slots.items[i]);
      uint32_t rd_off = 0, rd_count = 0;
      build_rd_grps(tmp_rd.items, tmp_rd.count, &slot_ranges, &rd_grps,
                    &rd_off, &rd_count);

      uint32_t smap_off = CORE_NO_SLOT;
      if (ls->smap_2s.count > 0) {
         smap_off = u32_pool.count;
         for (unsigned k = 0; k < ls->smap_2s.count; k++)
            APUSH(u32_pool, ls->smap_2s.items[k]);
      }

      core_desc_latch_t dl = {
         .bc_shape_idx = ls->bc_shape_idx,
         .smap_off     = smap_off,
         .x_bit        = ls->x_bit,
         .wr_off       = wr_off,
         .wr_count     = wr_count,
         .rd_off       = rd_off,
         .rd_count     = rd_count,
      };
      if (ls->dep_mask_off != UINT32_MAX && xmw > 0)
         dl.dep_mask = pack_smask(&u64_pool,
                                  s->xmask_pool.items + ls->dep_mask_off, xmw);
      APUSH(latch_steps, dl);
   }

   // Map ff_id -> ff_bank_id for async reset x_bit rescan
   uint32_t *ff_to_bank LOCAL = xmalloc_array(MAX(1u, r->ffs.count), sizeof(uint32_t));
   for (unsigned i = 0; i < r->ffs.count; i++)
      ff_to_bank[i] = UINT32_MAX;

   // FF banks
   for (unsigned b = 0; b < s->ff_banks.count; b++) {
      const core_ff_bank_t *bk = &(s->ff_banks.items[b]);
      for (unsigned i = 0; i < bk->ff_ids.count; i++)
         ff_to_bank[bk->ff_ids.items[i]] = b;
      tmp_rd.count = 0;
      for (unsigned i = 0; i < bk->rd_slots.count; i++)
         APUSH(tmp_rd, bk->rd_slots.items[i]);
      uint32_t rd_off = 0, rd_count = 0;
      build_rd_grps(tmp_rd.items, tmp_rd.count, &slot_ranges, &rd_grps,
                    &rd_off, &rd_count);
      const uint32_t cff_off = u32_pool.count;
      if (s->ff_cons_ff != NULL) {
         for (unsigned k = 0; k < s->ff_cons_ff[b].count; k++)
            APUSH(u32_pool, s->ff_cons_ff[b].items[k]);
      }
      const uint32_t cff_cnt = u32_pool.count - cff_off;
      const uint32_t cmw_off = u32_pool.count;
      if (s->ff_cons_mw != NULL) {
         for (unsigned k = 0; k < s->ff_cons_mw[b].count; k++)
            APUSH(u32_pool, s->ff_cons_mw[b].items[k]);
      }
      const uint32_t cmw_cnt = u32_pool.count - cmw_off;
      const uint32_t sub_off = ff_subs.count;
      for (uint32_t si = 0; si < bk->sub_count; si++) {
         const core_ff_sub_t *sub = &(s->ff_subs.items[bk->sub_off + si]);
         const uint32_t sff_off = u32_pool.count;
         for (unsigned k = 0; k < sub->cons_ff.count; k++)
            APUSH(u32_pool, sub->cons_ff.items[k]);
         const uint32_t sff_cnt = u32_pool.count - sff_off;
         const uint32_t smw_off = u32_pool.count;
         for (unsigned k = 0; k < sub->cons_mw.count; k++)
            APUSH(u32_pool, sub->cons_mw.items[k]);
         const uint32_t smw_cnt = u32_pool.count - smw_off;
         core_desc_ff_sub_t dsub = {
            .rel_off       = sub->rel_off,
            .nwords        = sub->nwords,
            .cons_ff_off   = sff_off,
            .cons_ff_count = sff_cnt,
            .cons_mw_off   = smw_off,
            .cons_mw_count = smw_cnt,
            .flags         = sub->flags,
         };
         if (sub->dirty_steps_off != UINT32_MAX && smw > 0)
            dsub.dirty_steps = pack_smask(&u64_pool,
                                          s->smask_pool.items + sub->dirty_steps_off,
                                          smw);
         APUSH(ff_subs, dsub);
      }
      const uint32_t sub_cnt = ff_subs.count - sub_off;
      uint32_t smap_off = CORE_NO_SLOT;
      if (bk->smap_2s.count > 0) {
         smap_off = u32_pool.count;
         for (unsigned k = 0; k < bk->smap_2s.count; k++)
            APUSH(u32_pool, bk->smap_2s.items[k]);
      }
      core_desc_ff_bank_t db = {
         .bc_shape_idx  = bk->bc_shape_idx,
         .smap_off      = smap_off,
         .state_off     = bk->state_off,
         .next_off      = bk->next_off,
         .nwords        = bk->nwords,
         .x_bit         = bk->x_bit,
         .rd_off        = rd_off,
         .rd_count      = rd_count,
         .cons_ff_off   = cff_off,
         .cons_ff_count = cff_cnt,
         .cons_mw_off   = cmw_off,
         .cons_mw_count = cmw_cnt,
         .sub_off       = sub_off,
         .sub_count     = sub_cnt,
      };
      if (bk->dep_mask_off != UINT32_MAX && xmw > 0)
         db.dep_mask = pack_smask(&u64_pool,
                                  s->xmask_pool.items + bk->dep_mask_off, xmw);
      if (bk->dirty_steps_off != UINT32_MAX && smw > 0)
         db.dirty_steps = pack_smask(&u64_pool,
                                     s->smask_pool.items + bk->dirty_steps_off,
                                     smw);
      APUSH(ff_banks, db);
   }

   // Memwr entries
   for (unsigned i = 0; i < r->memwrs.count; i++) {
      const core_memwr_t *mw = &(r->memwrs.items[i]);
      core_desc_memwr_t dm = {
         .mem_idx   = s->mem_idx_of_net[mw->mem_id],
         .next_off  = s->memwr_next_off[i],
         .bit_lo    = mw->bit_lo,
         .bit_width = mw->bit_width,
      };
      APUSH(memwrs, dm);
   }

   // Memwr banks
   for (unsigned m = 0; m < s->mw_banks.count; m++) {
      const core_memwr_bank_t *mb = &(s->mw_banks.items[m]);
      const uint32_t mw_off = u32_pool.count;
      for (unsigned i = 0; i < mb->memwr_ids.count; i++)
         APUSH(u32_pool, (uint32_t)mb->memwr_ids.items[i]);
      tmp_rd.count = 0;
      for (unsigned i = 0; i < mb->rd_slots.count; i++)
         APUSH(tmp_rd, mb->rd_slots.items[i]);
      uint32_t rd_off = 0, rd_count = 0;
      build_rd_grps(tmp_rd.items, tmp_rd.count, &slot_ranges, &rd_grps,
                    &rd_off, &rd_count);
      uint32_t smap_off = CORE_NO_SLOT;
      if (mb->smap_2s.count > 0) {
         smap_off = u32_pool.count;
         for (unsigned k = 0; k < mb->smap_2s.count; k++)
            APUSH(u32_pool, mb->smap_2s.items[k]);
      }
      core_desc_mw_bank_t dm = {
         .bc_shape_idx = mb->bc_shape_idx,
         .smap_off     = smap_off,
         .mw_off       = mw_off,
         .mw_count   = mb->memwr_ids.count,
         .rd_off     = rd_off,
         .rd_count   = rd_count,
      };
      if (mb->dep_mask_off != UINT32_MAX && xmw > 0)
         dm.dep_mask = pack_smask(&u64_pool,
                                  s->xmask_pool.items + mb->dep_mask_off, xmw);
      if (mb->dirty_steps_off != UINT32_MAX && smw > 0)
         dm.dirty_steps = pack_smask(&u64_pool,
                                     s->smask_pool.items + mb->dirty_steps_off,
                                     smw);
      APUSH(mw_banks, dm);
   }
   ACLEAR(tmp_rd);

   // Clock domains
   for (unsigned d = 0; d < s->clk_domains.count; d++) {
      const core_clk_domain_t *cd = &(s->clk_domains.items[d]);
      const uint32_t fb_off = u32_pool.count;
      for (unsigned i = 0; i < cd->ff_bank_ids.count; i++)
         APUSH(u32_pool, cd->ff_bank_ids.items[i]);
      const uint32_t mb_off = u32_pool.count;
      for (unsigned i = 0; i < cd->mw_bank_ids.count; i++)
         APUSH(u32_pool, cd->mw_bank_ids.items[i]);
      const core_net_t *cnet = &(r->nets.items[cd->clk_net]);
      uint32_t dflags = cd->is_derived ? CORE_DOM_DERIVED : 0u;
      if (cd->clk_t0 & CORE_CLK_T0_COMB) {
         // Resolved from a derived comb clock: its time-zero edge, seen
         // through the polarity of the source
         dflags |= CORE_DOM_COMB_INIT;
         if (cd->clk_t0 & CORE_CLK_T0_INV)
            dflags |= CORE_DOM_INIT_INV;
         if (cd->clk_t0 & CORE_CLK_T0_2S)
            dflags |= CORE_DOM_TWO_STATE;
      }
      else {
         if (cd->is_derived
             && (cnet->flags & (CORE_NET_FF | CORE_NET_LATCH)) == 0
             && cnet->driver_v >= 0 && cnet->init_v < 0)
            dflags |= CORE_DOM_COMB_INIT;
         if (cnet->is_two_state)
            dflags |= CORE_DOM_TWO_STATE;
      }
      if (cd->clk_t0 & CORE_CLK_VHDL_RISING)
         dflags |= CORE_DOM_VHDL_RISING;
      if (cd->clk_t0 & CORE_CLK_VHDL_EVENT1)
         dflags |= CORE_DOM_VHDL_EVENT1;
      core_desc_clk_dom_t dc = {
         .clk_slot      = s->net_slot[cd->clk_net],
         .clk_bit       = cd->clk_bit,
         .clk_edge      = (uint32_t)cd->clk_edge,
         .is_derived    = dflags,
         .ff_bank_off   = fb_off,
         .ff_bank_count = cd->ff_bank_ids.count,
         .mw_bank_off   = mb_off,
         .mw_bank_count = cd->mw_bank_ids.count,
      };
      APUSH(clk_domains, dc);
   }

   // Async-reset banks
   uint8_t *bk_seen LOCAL = xcalloc_array(MAX(1u, s->ff_banks.count), 1);
   for (unsigned a = 0; a < s->arst_banks.count; a++) {
      const core_arst_bank_t *ab = &(s->arst_banks.items[a]);
      const uint32_t aff_off = u32_pool.count;
      for (unsigned i = 0; i < ab->ff_ids.count; i++) {
         const uint32_t bkid = ff_to_bank[ab->ff_ids.items[i]];
         if (bkid != UINT32_MAX && !bk_seen[bkid]) {
            bk_seen[bkid] = 1;
            APUSH(u32_pool, bkid);
         }
      }
      const uint32_t aff_cnt = u32_pool.count - aff_off;
      for (uint32_t k = 0; k < aff_cnt; k++)
         bk_seen[u32_pool.items[aff_off + k]] = 0;

      uint32_t smap_off = CORE_NO_SLOT;
      if (ab->smap_4s.count > 0) {
         smap_off = u32_pool.count;
         for (unsigned k = 0; k < ab->smap_4s.count; k++)
            APUSH(u32_pool, ab->smap_4s.items[k]);
      }

      core_desc_arst_bank_t da = {
         .bc_shape_idx = ab->bc_shape_idx,
         .smap_off     = smap_off,
         .aff_ff_off   = aff_off,
         .aff_ff_count = aff_cnt,
      };
      if (ab->dep_mask_off != UINT32_MAX && xmw > 0)
         da.dep_mask = pack_smask(&u64_pool,
                                  s->xmask_pool.items + ab->dep_mask_off, xmw);
      if (ab->dirty_steps_off != UINT32_MAX && smw > 0)
         da.dirty_steps = pack_smask(&u64_pool,
                                     s->smask_pool.items + ab->dirty_steps_off,
                                     smw);
      APUSH(arst_banks, da);
   }

   // Async-reset domains
   for (unsigned d = 0; d < s->arst_domains.count; d++) {
      const core_arst_domain_t *ad = &(s->arst_domains.items[d]);
      const uint32_t bk_off = u32_pool.count;
      for (unsigned i = 0; i < ad->bank_ids.count; i++)
         APUSH(u32_pool, ad->bank_ids.items[i]);
      const uint32_t mwb_off = u32_pool.count;
      for (unsigned i = 0; i < ad->mw_bank_ids.count; i++)
         APUSH(u32_pool, ad->mw_bank_ids.items[i]);
      const uint32_t xff_off = u32_pool.count;
      for (unsigned i = 0; i < ad->xedge_ff_bank_ids.count; i++)
         APUSH(u32_pool, ad->xedge_ff_bank_ids.items[i]);
      const uint32_t xmw_off = u32_pool.count;
      for (unsigned i = 0; i < ad->xedge_mw_bank_ids.count; i++)
         APUSH(u32_pool, ad->xedge_mw_bank_ids.items[i]);
      const uint32_t xp_off = u32_pool.count;
      for (unsigned i = 0; i < ad->xedge_partial_bank_ids.count; i++)
         APUSH(u32_pool, ad->xedge_partial_bank_ids.items[i]);
      const core_net_t *rnet = &(r->nets.items[ad->rst_net]);
      uint32_t rflags = ad->is_derived ? CORE_DOM_DERIVED : 0u;
      if (ad->is_derived && (rnet->flags & (CORE_NET_FF | CORE_NET_LATCH)) == 0
          && rnet->driver_v >= 0 && rnet->init_v < 0)
         rflags |= CORE_DOM_COMB_INIT;
      if (rnet->is_two_state)
         rflags |= CORE_DOM_TWO_STATE;
      core_desc_arst_dom_t da = {
         .rst_slot       = s->net_slot[ad->rst_net],
         .rst_bit        = ad->rst_bit,
         .rst_edge       = (uint32_t)ad->rst_edge,
         .is_derived     = rflags,
         .bank_off       = bk_off,
         .bank_count     = ad->bank_ids.count,
         .mw_bank_off    = mwb_off,
         .mw_bank_count  = ad->mw_bank_ids.count,
         .xedge_ff_off   = xff_off,
         .xedge_ff_count = ad->xedge_ff_bank_ids.count,
         .xedge_mw_off   = xmw_off,
         .xedge_mw_count = ad->xedge_mw_bank_ids.count,
         .xedge_p_off    = xp_off,
         .xedge_p_count  = ad->xedge_partial_bank_ids.count,
      };
      APUSH(arst_domains, da);
   }

   // Level-sensitive always-@* time-0 fire guards
   for (unsigned ai = 0; ai < s->astars.count; ai++) {
      const core_sched_astar_t *sa = &(s->astars.items[ai]);
      if (sa->unfired_slot == CORE_NO_SLOT)
         continue;
      const uint32_t s_off = astar_sens.count;
      for (unsigned j = 0; j < sa->sens_nets.count; j++) {
         const int32_t snid = port_copy_source(r, s, sa->sens_nets.items[j]);
         const uint32_t sl = s->net_slot[snid];
         if (sl == CORE_NO_SLOT)
            continue;
         const core_net_t *sn = &(r->nets.items[snid]);
         const uint32_t nw = core_nwords(sn->width);
         uint32_t kind = CORE_INIT_X;
         uint32_t u64_off = 0;
         if (sn->init_v >= 0 && r->verts.items[sn->init_v].op == CORE_OP_CONST) {
            const core_vert_t *cv = &(r->verts.items[sn->init_v]);
            kind = CORE_INIT_CONST;
            u64_off = u64_pool.count;
            for (uint32_t w = 0; w < nw; w++) {
               uint64_t ca = w < cv->const_nwords ? r->const_a.items[cv->const_off + w] : 0;
               if (sn->is_two_state) {
                  uint64_t cb = w < cv->const_nwords ? r->const_b.items[cv->const_off + w] : 0;
                  ca &= ~cb;
               }
               APUSH(u64_pool, ca);
            }
            for (uint32_t w = 0; w < nw; w++) {
               uint64_t cb = (sn->is_two_state || w >= cv->const_nwords)
                  ? 0 : r->const_b.items[cv->const_off + w];
               APUSH(u64_pool, cb);
            }
         }
         else if (sn->is_two_state) {
            kind = CORE_INIT_ZERO;
         }
         else if (!(sn->flags & (CORE_NET_FF | CORE_NET_LATCH | CORE_NET_INPUT))
                  && sn->driver_v < 0 && sn->decl != NULL
                  && vlog_kind(sn->decl) == V_NET_DECL) {
            kind = CORE_INIT_Z;
         }
         else if (!(sn->flags & (CORE_NET_FF | CORE_NET_LATCH | CORE_NET_INPUT))
                  && sn->decl != NULL && vlog_kind(sn->decl) == V_NET_DECL) {
            // A driven net has an event at time zero only if its first
            // value has a bit which is 0 or 1, as in the kernel (see
            // fire_init_events): x or z is no change from the initial
            // value, such as a net connected to an output port whose
            // continuous assignment has a delay
            kind = CORE_INIT_NET_X;
         }
         else if (!(sn->flags & (CORE_NET_FF | CORE_NET_LATCH | CORE_NET_INPUT))
                  && sn->driver_v >= 0) {
            // A variable driven purely by a direct copy of a writable
            // cut-point net input (e.g. `logic a; mod_dly u(.q(a));` where
            // u's delayed assign was ejected as a statement-level cut point)
            // behaves like a boundary net input at time zero.
            int32_t cur = snid;
            for (int hop = 0; hop < 8 && cur >= 0; hop++) {
               const core_net_t *cn = &(r->nets.items[cur]);
               if ((cn->flags & CORE_NET_INPUT)
                   && (cn->flags & CORE_NET_WRITABLE)
                   && cn->decl != NULL && vlog_kind(cn->decl) == V_NET_DECL) {
                  kind = CORE_INIT_NET_X;
                  break;
               }
               if (cn->driver_v < 0
                   || r->verts.items[cn->driver_v].op != CORE_OP_NET_RD)
                  break;
               cur = r->verts.items[cn->driver_v].a;
               while (cur >= 0 && r->nets.items[cur].alias_to >= 0)
                  cur = r->nets.items[cur].alias_to;
            }
         }
         uint32_t mnba_bk = CORE_NO_SLOT;
         if (sn->flags & CORE_NET_MULTI_NBA) {
            for (unsigned b = 0; b < s->ff_banks.count && mnba_bk == CORE_NO_SLOT; b++) {
               const core_ff_bank_t *bk = &(s->ff_banks.items[b]);
               for (unsigned fi = 0; fi < bk->ff_ids.count; fi++) {
                  if (r->ffs.items[bk->ff_ids.items[fi]].net_id == snid) {
                     mnba_bk = b;
                     break;
                  }
               }
            }
         }
         core_desc_astar_sens_t dsn = {
            .slot           = sl,
            .width          = sn->width,
            .nwords         = nw,
            .init_kind      = kind,
            .u64_off        = u64_off,
            .multi_nba_bank = mnba_bk,
         };
         APUSH(astar_sens, dsn);
      }
      const uint32_t cff_off = u32_pool.count;
      for (unsigned k = 0; k < sa->cons_ff.count; k++)
         APUSH(u32_pool, sa->cons_ff.items[k]);
      const uint32_t cmw_off = u32_pool.count;
      for (unsigned k = 0; k < sa->cons_mw.count; k++)
         APUSH(u32_pool, sa->cons_mw.items[k]);
      const uint32_t amem_off = u32_pool.count;
      for (unsigned k = 0; k < sa->mem_sens.count; k++)
         APUSH(u32_pool, sa->mem_sens.items[k]);
      core_desc_astar_t da = {
         .unfired_slot  = sa->unfired_slot,
         .sens_off      = s_off,
         .sens_count    = astar_sens.count - s_off,
         .cons_ff_off   = cff_off,
         .cons_ff_count = sa->cons_ff.count,
         .cons_mw_off   = cmw_off,
         .cons_mw_count = sa->cons_mw.count,
         .mem_off       = amem_off,
         .mem_count     = sa->mem_sens.count,
         .flags         = sa->flags,
      };
      if (sa->dirty_steps_off != UINT32_MAX && smw > 0)
         da.dirty_steps = pack_smask(&u64_pool,
                                     s->smask_pool.items + sa->dirty_steps_off,
                                     smw);
      APUSH(astars, da);
   }

   // Unique/unique0/priority violation checks
   for (unsigned i = 0; i < s->viols.count; i++) {
      const core_sched_viol_t *sv = &(s->viols.items[i]);
      uint32_t s_off = 0, s_cnt = 0;
      if (sv->sens_slots.count > 0) {
         tmp_ranges.count = 0;
         for (unsigned k = 0; k < sv->sens_slots.count; k++)
            APUSH(tmp_ranges, sv->sens_slots.items[k]);
         coalesce_ranges(tmp_ranges.items, tmp_ranges.count,
                         &slot_ranges, &s_off, &s_cnt);
      }
      uint32_t vflags = 0;
      if (sv->is_case)     vflags |= CORE_VIOL_F_IS_CASE;
      if (sv->is_seq)      vflags |= CORE_VIOL_F_IS_SEQ;
      if (sv->cond_const1) vflags |= CORE_VIOL_F_COND_CONST1;
      if (sv->rst_const1)  vflags |= CORE_VIOL_F_RST_CONST1;
      core_desc_viol_t dv = {
         .kind        = sv->kind,
         .flags       = vflags,
         .cond_slot   = sv->cond_slot,
         .rst_slot    = sv->rst_slot,
         .clk_dom_id  = sv->clk_dom_id,
         .arst_dom_id = sv->arst_dom_id,
         .sens_off    = s_off,
         .sens_count  = s_cnt,
      };
      APUSH(viols, dv);
   }
   ACLEAR(tmp_ranges);

   for (unsigned i = 0; i < s->svas.count; i++) {
      const core_sched_sva_t *sv = &(s->svas.items[i]);
      uint32_t sflags = 0;
      if (sv->leaf_is_const) sflags |= CORE_SVA_F_LEAF_CONST;
      if (sv->has_disable)   sflags |= CORE_SVA_F_HAS_DIS;
      if (sv->dis_is_const)  sflags |= CORE_SVA_F_DIS_CONST;
      if (sv->dis_const1)    sflags |= CORE_SVA_F_DIS_CONST1;
      if (sv->is_cover)      sflags |= CORE_SVA_F_IS_COVER;
      if (sv->is_assume)     sflags |= CORE_SVA_F_IS_ASSUME;
      if (sv->has_pass)      sflags |= CORE_SVA_F_HAS_PASS;
      core_desc_sva_t ds = {
         .clk_dom_id      = sv->clk_dom_id,
         .flags           = sflags,
         .leaf_slot       = sv->leaf_slot,
         .dis_slot        = sv->dis_slot,
         .leaf_const_mask = sv->leaf_const_mask,
         .nleaves         = sv->nleaves,
      };
      APUSH(svas, ds);
   }

   for (unsigned i = 0; i < s->sva_hists.count; i++) {
      const core_sched_sva_hist_t *sh = &(s->sva_hists.items[i]);
      uint32_t hflags = 0;
      if (sh->arg_is_const)  hflags |= CORE_SVA_HF_ARG_CONST;
      if (sh->has_gate)      hflags |= CORE_SVA_HF_HAS_GATE;
      if (sh->gate_is_const) hflags |= CORE_SVA_HF_GATE_CONST;
      if (sh->gate_const1)   hflags |= CORE_SVA_HF_GATE_CONST1;
      const uint64_t *dm = (smw > 0 && sh->dirty_steps_off != UINT32_MAX)
         ? (s->smask_pool.items + sh->dirty_steps_off) : NULL;
      core_desc_sva_hist_t dh = {
         .sva_idx     = sh->sva_idx,
         .flags       = hflags,
         .depth       = sh->depth,
         .width       = sh->width,
         .out_slot    = sh->out_slot,
         .out_x_bit   = sh->out_x_bit,
         .arg_slot    = sh->arg_slot,
         .gate_slot   = sh->gate_slot,
         .arg_const_a = sh->arg_const_a,
         .arg_const_b = sh->arg_const_b,
         .dirty_steps = pack_smask(&u64_pool, dm, smw),
      };
      APUSH(sva_hists, dh);
   }

   for (unsigned i = 0; i < r->vhdl_state_binds.count; i++) {
      const core_vhdl_state_bind_t *sb = &(r->vhdl_state_binds.items[i]);
      core_desc_vhdl_state_t ds = {
         .slot        = CORE_NO_SLOT,
         .width       = sb->width,
         .nwords      = sb->nwords,
         .flags       = sb->flags,
         .mem_idx     = (sb->kind == CORE_VHDL_STATE_MEM) ? (uint32_t)sb->mem_idx : CORE_NO_SLOT,
         .elem_stride = sb->elem_stride,
         .depth       = sb->depth,
         .x_bit       = CORE_NO_SLOT,
      };
      if (sb->kind != CORE_VHDL_STATE_MEM) {
         const int32_t cnid = core_net_find((core_region_t *)r, sb->net_id);
         const core_net_t *net = &(r->nets.items[cnid]);
         ds.slot = s->net_slot[cnid];
         ds.x_bit = s->net_x_bit[cnid];
         ds.width = net->width;
         ds.nwords = core_nwords(net->width);
         if (net->flags & CORE_NET_SCALAR_INT)
            ds.flags |= CORE_VS_SCALAR_INT;
         if (net->is_two_state)
            ds.flags |= CORE_VS_TWO_STATE;
         if (net->flags & CORE_NET_SV_SIG)
            ds.flags |= CORE_VS_SV_LOGIC;
      }
      APUSH(vhdl_states, ds);
   }
   for (unsigned i = 0; i < r->cutouts.count; i++) {
      const ident_t cname = r->cutouts.items[i].hier_name;
      if (cname != NULL)
         APUSH(vhdl_cutouts, strtab_add(&sb, istr(cname)));
   }

   // Compute total aligned size
   size_t total = align8(sizeof(core_desc_hdr_t));
   total += align8(inputs.count       * sizeof(core_desc_io_t));
   total += align8(outputs.count      * sizeof(core_desc_io_t));
   total += align8(mats.count         * sizeof(core_desc_mat_t));
   total += align8(ext_inputs.count   * sizeof(core_desc_ext_in_t));
   total += align8(mems.count         * sizeof(core_desc_mem_t));
   total += align8(inits.count        * sizeof(core_desc_init_t));
   total += align8(steps.count        * sizeof(core_desc_step_t));
   total += align8(comb_parts.count   * sizeof(core_desc_comb_t));
   total += align8(latch_steps.count  * sizeof(core_desc_latch_t));
   total += align8(clk_domains.count  * sizeof(core_desc_clk_dom_t));
   total += align8(ff_banks.count     * sizeof(core_desc_ff_bank_t));
   total += align8(mw_banks.count     * sizeof(core_desc_mw_bank_t));
   total += align8(memwrs.count       * sizeof(core_desc_memwr_t));
   total += align8(arst_domains.count * sizeof(core_desc_arst_dom_t));
   total += align8(arst_banks.count   * sizeof(core_desc_arst_bank_t));
   total += align8(slot_ranges.count  * sizeof(core_slot_range_t));
   total += align8(rd_grps.count      * sizeof(core_desc_rd_grp_t));
   total += align8(chg_grps.count     * sizeof(core_desc_chg_grp_t));
   total += align8(ff_subs.count      * sizeof(core_desc_ff_sub_t));
   total += align8(astars.count       * sizeof(core_desc_astar_t));
   total += align8(astar_sens.count   * sizeof(core_desc_astar_sens_t));
   total += align8(viols.count        * sizeof(core_desc_viol_t));
   total += align8(svas.count         * sizeof(core_desc_sva_t));
   total += align8(sva_hists.count    * sizeof(core_desc_sva_hist_t));
   total += align8(vhdl_states.count  * sizeof(core_desc_vhdl_state_t));
   total += align8(vhdl_cutouts.count * sizeof(uint32_t));
   const core_bc_buf_t *bc = (const core_bc_buf_t *)r->bc_buf;
   const uint32_t n_bc_shapes   = bc ? bc->n_shapes   : 0u;
   const uint32_t n_bc_ins      = bc ? bc->n_ins      : 0u;
   const uint32_t n_bc_u32      = bc ? bc->n_u32      : 0u;
   const uint32_t n_bc_u64      = bc ? bc->n_u64      : 0u;
   const uint32_t n_bc_scc_outs = bc ? bc->n_scc_outs : 0u;

   const size_t bc_raw_bytes = core_bc_payload_bytes(n_bc_ins, n_bc_u32,
                                                     n_bc_u64, n_bc_scc_outs);
   uint8_t *bc_raw_buf = NULL;
   uint8_t *bc_comp_buf = NULL;
   size_t bc_comp_bytes = 0;
   if (bc != NULL && bc_raw_bytes > 0) {
      bc_raw_buf = xcalloc(bc_raw_bytes);
      size_t boff = 0;
      if (n_bc_ins > 0 && bc->ins != NULL)
         memcpy(bc_raw_buf + boff, bc->ins, (size_t)n_bc_ins * sizeof(core_bc_ins_t));
      boff += align8((size_t)n_bc_ins * sizeof(core_bc_ins_t));
      if (n_bc_u32 > 0 && bc->u32_pool != NULL)
         memcpy(bc_raw_buf + boff, bc->u32_pool, (size_t)n_bc_u32 * sizeof(uint32_t));
      boff += align8((size_t)n_bc_u32 * sizeof(uint32_t));
      if (n_bc_u64 > 0 && bc->u64_pool != NULL)
         memcpy(bc_raw_buf + boff, bc->u64_pool, (size_t)n_bc_u64 * sizeof(uint64_t));
      boff += align8((size_t)n_bc_u64 * sizeof(uint64_t));
      if (n_bc_scc_outs > 0 && bc->scc_outs != NULL)
         memcpy(bc_raw_buf + boff, bc->scc_outs, (size_t)n_bc_scc_outs * sizeof(core_bc_scc_out_t));
      boff += align8((size_t)n_bc_scc_outs * sizeof(core_bc_scc_out_t));
      assert(boff == bc_raw_bytes);

      const size_t bound = ZSTD_compressBound(bc_raw_bytes);
      if (bc_raw_bytes >= 256u && bc_raw_bytes <= UINT32_MAX && bound <= UINT32_MAX) {
         bc_comp_buf = xmalloc(bound);
         const size_t clen = ZSTD_compress(bc_comp_buf, bound,
                                           bc_raw_buf, bc_raw_bytes, 3);
         if (!ZSTD_isError(clen) && clen < bc_raw_bytes) {
            bc_comp_bytes = clen;
         }
         else {
            free(bc_comp_buf);
            bc_comp_buf = NULL;
         }
      }
   }

   total += align8(u32_pool.count     * sizeof(uint32_t));
   total += align8(u64_pool.count     * sizeof(uint64_t));
   total += align8(sb.strtab.count);
   total += align8((size_t)n_bc_shapes * sizeof(core_bc_shape_t));
   total += align8(bc_comp_bytes > 0 ? bc_comp_bytes : bc_raw_bytes);

   uint8_t *blob = xcalloc(total);
   core_desc_hdr_t hdr = {
      .magic          = CORE_DESC_MAGIC,
      .version        = CORE_DESC_VERSION,
      .total_bytes    = (uint32_t)total,
      .root_name_str  = root_name_str,
      .n_state_words  = s->n_state_words,
      .n_next_words   = s->n_next_words,
      .n_x_bits       = s->n_x_bits,
      .undriven_x_bit = s->undriven_x_bit,
      .n_inputs       = inputs.count,
      .n_outputs      = outputs.count,
      .n_mats         = mats.count,
      .n_mems         = mems.count,
      .n_inits        = inits.count,
      .n_steps        = steps.count,
      .n_comb_parts   = comb_parts.count,
      .n_latch_steps  = latch_steps.count,
      .n_clk_domains  = clk_domains.count,
      .n_ff_banks     = ff_banks.count,
      .n_mw_banks     = mw_banks.count,
      .n_memwrs       = memwrs.count,
      .n_arst_domains = arst_domains.count,
      .n_arst_banks   = arst_banks.count,
      .n_slot_ranges  = slot_ranges.count,
      .n_rd_grps      = rd_grps.count,
      .n_chg_grps     = chg_grps.count,
      .n_ff_subs      = ff_subs.count,
      .n_astars       = astars.count,
      .n_astar_sens   = astar_sens.count,
      .n_viols        = viols.count,
      .n_svas         = svas.count,
      .n_sva_hists    = sva_hists.count,
      .n_u32_pool     = u32_pool.count,
      .n_u64_pool     = u64_pool.count,
      .strtab_bytes   = sb.strtab.count,
      .step_gating_ok  = s->step_gating_ok ? 1u : 0u,
      .wave_dirty      = s->wave_dirty ? 1u : 0u,
      .step_mask_words = smw,
      .xmask_words     = xmw,
      .n_passthroughs  = r->passthroughs.count,
      .has_cutouts    = (r->cutouts.count > 0 || r->cutout_shells.count > 0)
                           ? 1u : 0u,
      .n_ext_inputs   = ext_inputs.count,
      .flags          = r->flags,
      .n_vhdl_states  = vhdl_states.count,
      .n_vhdl_cutouts = vhdl_cutouts.count,
      .n_bc_shapes    = n_bc_shapes,
      .n_bc_ins       = n_bc_ins,
      .n_bc_u32       = n_bc_u32,
      .n_bc_u64       = n_bc_u64,
      .n_bc_scc_outs  = n_bc_scc_outs,
      .bc_raw_bytes   = (uint32_t)bc_raw_bytes,
      .bc_comp_bytes  = (uint32_t)bc_comp_bytes,
   };

   size_t off = 0;
#define APPEND_SEC(ptr, sz) do { \
   const void *p_ = (ptr); \
   if ((sz) > 0 && p_ != NULL) memcpy(blob + off, p_, (sz)); \
   off += align8((sz)); \
} while (0)

   APPEND_SEC(&hdr, sizeof(hdr));
   APPEND_SEC(inputs.items,       inputs.count       * sizeof(core_desc_io_t));
   APPEND_SEC(outputs.items,      outputs.count      * sizeof(core_desc_io_t));
   APPEND_SEC(mats.items,         mats.count         * sizeof(core_desc_mat_t));
   APPEND_SEC(ext_inputs.items,   ext_inputs.count   * sizeof(core_desc_ext_in_t));
   APPEND_SEC(mems.items,         mems.count         * sizeof(core_desc_mem_t));
   APPEND_SEC(inits.items,        inits.count        * sizeof(core_desc_init_t));
   APPEND_SEC(steps.items,        steps.count        * sizeof(core_desc_step_t));
   APPEND_SEC(comb_parts.items,   comb_parts.count   * sizeof(core_desc_comb_t));
   APPEND_SEC(latch_steps.items,  latch_steps.count  * sizeof(core_desc_latch_t));
   APPEND_SEC(clk_domains.items,  clk_domains.count  * sizeof(core_desc_clk_dom_t));
   APPEND_SEC(ff_banks.items,     ff_banks.count     * sizeof(core_desc_ff_bank_t));
   APPEND_SEC(mw_banks.items,     mw_banks.count     * sizeof(core_desc_mw_bank_t));
   APPEND_SEC(memwrs.items,       memwrs.count       * sizeof(core_desc_memwr_t));
   APPEND_SEC(arst_domains.items, arst_domains.count * sizeof(core_desc_arst_dom_t));
   APPEND_SEC(arst_banks.items,   arst_banks.count   * sizeof(core_desc_arst_bank_t));
   APPEND_SEC(slot_ranges.items,  slot_ranges.count  * sizeof(core_slot_range_t));
   APPEND_SEC(rd_grps.items,      rd_grps.count      * sizeof(core_desc_rd_grp_t));
   APPEND_SEC(chg_grps.items,     chg_grps.count     * sizeof(core_desc_chg_grp_t));
   APPEND_SEC(ff_subs.items,      ff_subs.count      * sizeof(core_desc_ff_sub_t));
   APPEND_SEC(astars.items,       astars.count       * sizeof(core_desc_astar_t));
   APPEND_SEC(astar_sens.items,   astar_sens.count   * sizeof(core_desc_astar_sens_t));
   APPEND_SEC(viols.items,        viols.count        * sizeof(core_desc_viol_t));
   APPEND_SEC(svas.items,         svas.count         * sizeof(core_desc_sva_t));
   APPEND_SEC(sva_hists.items,    sva_hists.count    * sizeof(core_desc_sva_hist_t));
   APPEND_SEC(vhdl_states.items,  vhdl_states.count  * sizeof(core_desc_vhdl_state_t));
   APPEND_SEC(vhdl_cutouts.items, vhdl_cutouts.count * sizeof(uint32_t));
   APPEND_SEC(u32_pool.items,     u32_pool.count     * sizeof(uint32_t));
   APPEND_SEC(u64_pool.items,     u64_pool.count     * sizeof(uint64_t));
   APPEND_SEC(sb.strtab.items,    sb.strtab.count);
   if (bc != NULL) {
      APPEND_SEC(bc->shapes, (size_t)n_bc_shapes * sizeof(core_bc_shape_t));
      if (bc_comp_bytes > 0)
         APPEND_SEC(bc_comp_buf, bc_comp_bytes);
      else if (bc_raw_bytes > 0)
         APPEND_SEC(bc_raw_buf, bc_raw_bytes);
   }
   free(bc_comp_buf);
   free(bc_raw_buf);
#undef APPEND_SEC
   assert(off == total);

   ACLEAR(inputs);
   ACLEAR(outputs);
   ACLEAR(mats);
   ACLEAR(ext_inputs);
   ACLEAR(mems);
   ACLEAR(inits);
   ACLEAR(steps);
   ACLEAR(comb_parts);
   ACLEAR(latch_steps);
   ACLEAR(clk_domains);
   ACLEAR(ff_banks);
   ACLEAR(mw_banks);
   ACLEAR(memwrs);
   ACLEAR(arst_domains);
   ACLEAR(arst_banks);
   ACLEAR(slot_ranges);
   ACLEAR(rd_grps);
   ACLEAR(chg_grps);
   ACLEAR(ff_subs);
   ACLEAR(astars);
   ACLEAR(astar_sens);
   ACLEAR(viols);
   ACLEAR(svas);
   ACLEAR(sva_hists);
   ACLEAR(vhdl_states);
   ACLEAR(vhdl_cutouts);
   ACLEAR(u32_pool);
   ACLEAR(u64_pool);
   ACLEAR(sb.strtab);
   shash_free(sb.str_dedup);

   *out_size = total;
   return blob;
}

static bool core_desc_parse(const void *blob, size_t size, core_desc_view_t *v)
{
   if (blob == NULL || size < sizeof(core_desc_hdr_t))
      return false;

   const uint8_t *p = blob;
   const core_desc_hdr_t *h = (const core_desc_hdr_t *)p;
   if (h->magic != CORE_DESC_MAGIC || h->version != CORE_DESC_VERSION
       || h->total_bytes > size)
      return false;

   size_t off = align8(sizeof(core_desc_hdr_t));
#define TAKE_SEC(field, cnt, type) do { \
   const size_t sz = (size_t)(cnt) * sizeof(type); \
   if (off + align8(sz) > size) return false; \
   v->field = (cnt) > 0 ? (const type *)(p + off) : NULL; \
   off += align8(sz); \
} while (0)

   v->hdr = h;
   TAKE_SEC(inputs,       h->n_inputs,       core_desc_io_t);
   TAKE_SEC(outputs,      h->n_outputs,      core_desc_io_t);
   TAKE_SEC(mats,         h->n_mats,         core_desc_mat_t);
   TAKE_SEC(ext_inputs,   h->n_ext_inputs,   core_desc_ext_in_t);
   TAKE_SEC(mems,         h->n_mems,         core_desc_mem_t);
   TAKE_SEC(inits,        h->n_inits,        core_desc_init_t);
   TAKE_SEC(steps,        h->n_steps,        core_desc_step_t);
   TAKE_SEC(comb_parts,   h->n_comb_parts,   core_desc_comb_t);
   TAKE_SEC(latch_steps,  h->n_latch_steps,  core_desc_latch_t);
   TAKE_SEC(clk_domains,  h->n_clk_domains,  core_desc_clk_dom_t);
   TAKE_SEC(ff_banks,     h->n_ff_banks,     core_desc_ff_bank_t);
   TAKE_SEC(mw_banks,     h->n_mw_banks,     core_desc_mw_bank_t);
   TAKE_SEC(memwrs,       h->n_memwrs,       core_desc_memwr_t);
   TAKE_SEC(arst_domains, h->n_arst_domains, core_desc_arst_dom_t);
   TAKE_SEC(arst_banks,   h->n_arst_banks,   core_desc_arst_bank_t);
   TAKE_SEC(slot_ranges,  h->n_slot_ranges,  core_slot_range_t);
   TAKE_SEC(rd_grps,      h->n_rd_grps,      core_desc_rd_grp_t);
   TAKE_SEC(chg_grps,     h->n_chg_grps,     core_desc_chg_grp_t);
   TAKE_SEC(ff_subs,      h->n_ff_subs,      core_desc_ff_sub_t);
   TAKE_SEC(astars,       h->n_astars,       core_desc_astar_t);
   TAKE_SEC(astar_sens,   h->n_astar_sens,   core_desc_astar_sens_t);
   TAKE_SEC(viols,        h->n_viols,        core_desc_viol_t);
   TAKE_SEC(svas,         h->n_svas,         core_desc_sva_t);
   TAKE_SEC(sva_hists,    h->n_sva_hists,    core_desc_sva_hist_t);
   TAKE_SEC(vhdl_states,  h->n_vhdl_states,  core_desc_vhdl_state_t);
   TAKE_SEC(vhdl_cutouts, h->n_vhdl_cutouts, uint32_t);
   TAKE_SEC(u32_pool,     h->n_u32_pool,     uint32_t);
   TAKE_SEC(u64_pool,     h->n_u64_pool,     uint64_t);
   TAKE_SEC(strtab,       h->strtab_bytes,   char);
   v->bc.n_shapes   = h->n_bc_shapes;
   v->bc.n_ins      = h->n_bc_ins;
   v->bc.n_u32      = h->n_bc_u32;
   v->bc.n_u64      = h->n_bc_u64;
   v->bc.n_scc_outs = h->n_bc_scc_outs;
   TAKE_SEC(bc.shapes, h->n_bc_shapes, core_bc_shape_t);
   // Validate memory descriptors and CORE_IO_INIT_TABLE pool bounds (P1-9)
   for (uint32_t mi = 0; mi < h->n_mems; mi++) {
      const core_desc_mem_t *dm = &(v->mems[mi]);
      if (dm->nwords != core_nwords(dm->width))
         return false;
      if (dm->flags & CORE_IO_INIT_TABLE) {
         const uint64_t planes = (dm->flags & CORE_IO_TWO_STATE) ? 1u : 2u;
         uint64_t ntot = 0, need = 0;
         if (__builtin_mul_overflow((uint64_t)dm->depth, (uint64_t)dm->nwords, &ntot)
             || __builtin_mul_overflow(ntot, planes, &need)
             || need > (uint64_t)h->n_u64_pool
             || (uint64_t)dm->init_u64_off > (uint64_t)h->n_u64_pool - need)
            return false;
      }
   }
   const size_t exp_raw = core_bc_payload_bytes(h->n_bc_ins, h->n_bc_u32,
                                                h->n_bc_u64, h->n_bc_scc_outs);
   if (h->bc_raw_bytes != exp_raw)
      return false;
   if (h->bc_comp_bytes > 0) {
      if (off + align8(h->bc_comp_bytes) > size)
         return false;
      v->bc_comp_ptr = p + off;
      off += align8(h->bc_comp_bytes);
      v->bc.ins      = NULL;
      v->bc.u32_pool = NULL;
      v->bc.u64_pool = NULL;
      v->bc.scc_outs = NULL;
   }
   else {
      v->bc_comp_ptr = NULL;
      TAKE_SEC(bc.ins,      h->n_bc_ins,      core_bc_ins_t);
      TAKE_SEC(bc.u32_pool, h->n_bc_u32,      uint32_t);
      TAKE_SEC(bc.u64_pool, h->n_bc_u64,      uint64_t);
      TAKE_SEC(bc.scc_outs, h->n_bc_scc_outs, core_bc_scc_out_t);
   }
#undef TAKE_SEC
   return true;
}

static inline const char *desc_str(const core_desc_view_t *v, uint32_t off)
{
   assert(off < v->hdr->strtab_bytes);
   return v->strtab + off;
}

////////////////////////////////////////////////////////////////////////////////
// Runtime Structures

typedef struct {
   void                 *hot_fn;
   void                 *cold_fn;
   uint32_t              calls;
   uint8_t               cold_queued;
   uint8_t               hot_queued;
   uint8_t               cache_probed;   // 0=unprobed, 1=probing, 2=done
   uint8_t               is_4s;
   uint8_t               wdirty;
   uint8_t               digest[32];
   core_rt_region_t     *bc_reg;
   const core_bc_view_t *view;
   uint32_t              shape_idx;
} core_unit_code_t;

typedef struct {
   core_unit_code_t *uc;
   uint32_t          used;
} core_code_ent_t;

typedef struct {
   core_rt_region_t     *bc_reg;
   const core_bc_view_t *view;
   uint32_t              shape_idx;
   bool                  is_4s;
   bool                  wdirty;
   bool                  cold_o0;
   bool                  upgrade_hot;
   bool                  is_t2;
   core_unit_code_t     *uc;
   core_bc_t2_desc_t    *t2_desc;
   void                **t2_fn_out;
} core_llvm_job_t;

typedef struct {
   void               *raw_fn;
   void               *raw_fn_wd;
   core_unit_code_t   *code;
   core_unit_code_t   *code_wd;
   const uint32_t     *smap;
   uint32_t            shape_idx;
   uint8_t             is_4s;
} core_jit_fn_t;

typedef struct {
   rt_signal_t *sig;
   int32_t      offset;
} core_sig_bind_t;

// Matches MIR_TYPE_SIGNAL frame variable layout (jit-irgen.c:1897)
typedef struct {
   sig_shared_t *shared;
   int32_t       offset;
} core_sig_ref_t;

typedef struct {
   uint8_t  streak;
   uint8_t  backoff;
   uint16_t skip;
   uint32_t x_hint;
   uint64_t clean_epoch;
   uint64_t clean_gen;
   uint64_t dep_bloom64;
   uint8_t  clean_val;
} core_bail_state_t;

typedef struct {
   uint32_t word_slot;
   uint32_t dom_off;
   uint32_t dom_count;
   uint64_t prev_a;
   uint64_t prev_b;
} core_clk_wgrp_t;

typedef struct {
   int32_t  in_idx;
   uint32_t bit;
} core_dom_in_t;

typedef struct _core_rt_region core_rt_region_t;

typedef struct {
   core_rt_region_t *reg;
   uint32_t          in_idx;
} core_watch_ctx_t;

typedef struct {
   uint32_t          rel_off;
   uint32_t          nwords;
   uint32_t          flags;
   uint32_t          cons_ff_off;
   uint32_t          cons_ff_count;
   uint32_t          cons_mw_off;
   uint32_t          cons_mw_count;
   core_desc_smask_t dirty_steps;
   uint64_t          ff_mask[4];
   core_desc_smask_t ff_smask;
   uint64_t          mw_mask;
} core_rt_ff_run_t;

typedef struct {
   uint64_t a;
   uint64_t b;
} core_pub_shadow_t;

typedef struct {
   core_rt_region_t *reg;
   uint32_t          in_idx;
   uint32_t          slot;
   uint32_t          nwords;
   uint32_t          width;
   bool              two_state;
} core_bridge_dst_t;

typedef struct {
   rt_signal_t       *sig;
   core_rt_region_t  *src_reg;      // NULL if svsim producer
   uint32_t           src_entry;    // out idx (< n_outputs) or n_outputs + mat idx
   uint32_t           src_slot;
   uint32_t           width;
   uint32_t           nwords;
   bool               src_2s;
   bool               has_svsim_dst;
   uint32_t           svsim_dst_g;
   bool               active;
   bool               has_vhdl;
   uint32_t           n_dsts;
   core_bridge_dst_t *dsts;
   // Cold VHDL/mixed bridge fields kept at the tail
   bool               vhdl_sched;
   bool               queued_next_delta;
   bool               pend_src_2s;
   bool               has_sv_dst;
   uint32_t           n_mode_b;
   uint64_t           pend_a_inline;
   uint64_t           pend_b_inline;
   uint64_t          *pend_a_heap;
   uint64_t          *pend_b_heap;
   uint8_t            n_port_sigs;
   rt_signal_t      **port_sigs;     // Upstream SOURCE_PORT hop signals
} core_bridge_t;

// Pre-filter for a publish entry (parallel to pub_pool): the one-word entries
// whose publish is decided by the shadow compare alone are checked in a tight
// loop without touching the descriptors or the signal
typedef struct {
   uint32_t slot;
   uint32_t e;      // Entry number in pub_sh, with CORE_PUB_TWO_STATE set
                    // for a two-state entry
   uint64_t wm;     // Mask of the value bits, zero if not a fast entry
} core_pub_fast_t;

#define CORE_PUB_TWO_STATE UINT32_C(0x80000000)

// Regions with fewer materialised entries (no waveform) keep the plain loop
#define CORE_PUB_FAST_MIN_MATS 256

typedef struct {
   uint32_t       start_si;
   uint32_t       end_si;
   core_jit_fn_t  fn;
   const void   **smaps;
   uint64_t      *dep_xmask;
   uint64_t       dep_bloom64;
   uint64_t       clean_epoch;
   uint64_t       clean_gen;
   uint32_t       poll_cnt;
   bool           ready;
} core_tier2_sb_t;

#define CORE_TIER2_MAX_SBS 16u

struct _core_rt_region {
   rt_svcore_mgr_t  *mgr;
   rt_scope_t       *root_scope;
   void             *desc_buf;
   core_desc_view_t  d;
   uint8_t          *bc_unpacked;
   core_bc_view_t    bc_unpacked_view;
   uint8_t           bc_ready;

   uint64_t         *state_a;
   uint64_t         *state_b;
   uint64_t         *next_a;
   uint64_t         *next_b;
   uint64_t        **mem_a;
   uint64_t        **mem_b;
   uint64_t        **mem_clean;     // Per-mem bitmap: 1 bit per 64-entry clean block
   uint64_t        **mem_blk_wr;    // Per-mem 64-bit mask per 64-entry block of 2s writes
   bool              mem_touched;
   uint32_t          xmw;
   uint32_t          n_x_slots;
   uint64_t          has_x_inline[CORE_XMASK_INLINE_WORDS];
   uint64_t         *has_x;

   uint8_t          *in_has_x;
   uint32_t          in_x_bucket_inline[64];
   uint32_t         *in_x_bucket_cnt;
   bool              x_bit_overflow;
   uint32_t          sat_x_cnt;
   uint8_t          *comb_has_x;
   uint8_t          *latch_has_x;
   uint8_t          *ff_cur_has_x;

   core_jit_fn_t    *comb_2s;
   core_jit_fn_t    *comb_4s;
   core_jit_fn_t    *latch_2s;
   core_jit_fn_t    *latch_4s;
   core_jit_fn_t    *ff_2s;
   core_jit_fn_t    *ff_4s;
   core_jit_fn_t    *mw_2s;
   core_jit_fn_t    *mw_4s;
   core_jit_fn_t    *arst_4s;

   core_bail_state_t *comb_bail;
   core_bail_state_t *latch_bail;
   core_bail_state_t *ff_bail;
   core_bail_state_t *mw_bail;

   uint64_t         *comb_4s_cnt;
   uint64_t         *ff_4s_cnt;
   uint64_t         *mw_4s_cnt;

   core_sig_bind_t  *in_sigs;
   core_sig_bind_t  *out_sigs;
   core_bridge_t   **out_bridge;
   core_sig_bind_t  *mat_sigs;
   core_sig_bind_t  *state_sigs;      // VHDL Mode-B state bindings
   uint8_t          *mat_is_alias;
   wave_direct_t   **mat_direct;      // Fed straight to the dump, or NULL
   core_bridge_t   **mat_bridge;
   bool              bridge_in_dirty;
   core_sig_ref_t   *in_refs;
   core_sig_ref_t   *out_refs;
   core_sig_ref_t   *mat_refs;
   core_sig_ref_t   *pt_refs;
   rt_watch_t      **in_watches;
   core_watch_ctx_t *watch_ctxs;

   uint8_t          *in_dirty;
   uint8_t          *in_event_seen;
   A(uint32_t)       dirty_ins;
   uint32_t          smw;
   uint64_t          dirty_steps_inline[CORE_STEP_MASK_INLINE_WORDS];
   uint64_t          ran_steps_inline[CORE_STEP_MASK_INLINE_WORDS];
   uint64_t          todo_steps_inline[CORE_STEP_MASK_INLINE_WORDS];
   uint64_t         *dirty_steps;
   uint64_t         *ran_steps;
   uint64_t         *todo_steps;
   uint8_t          *in_changed;
   A(uint32_t)       changed_ins;
   uint8_t          *ff_bank_changed;
   A(uint32_t)       changed_ff_banks;
   uint8_t          *mem_changed;
   uint8_t          *mem_dirty_all;
   A(uint32_t)       changed_mems;
   A(uint64_t)       dirty_mem_elems;  // (mem_idx << 32) | addr

   // Producer-indexed CSR lists for O(dirty_producers) output/mat publishing
   bool              pub_index_ready;
   uint32_t         *pub_pool;         // (idx << 1) | is_mat
   core_pub_fast_t  *pub_fast;         // [pool size], NULL for the plain loop
   uint32_t         *pub_step_off;
   uint32_t         *pub_step_cnt;
   uint32_t         *pub_ff_off;
   uint32_t         *pub_ff_cnt;
   uint32_t         *pub_in_off;
   uint32_t         *pub_in_cnt;
   uint32_t         *pub_mem_off;
   uint32_t         *pub_mem_cnt;
   uint32_t          pub_always_off;
   uint32_t          pub_always_cnt;
   uint64_t         *pub_sh_ok;        // [(n_outputs + n_mats + 63) / 64]
   core_pub_shadow_t *pub_sh;          // [n_outputs + n_mats] last published 1-word (a, b)

   // Write-site dirty tracking for --wave (NULL when !wave_dirty)
   uint64_t         *wdirty_bmap;      // [(n_state_words + 63) / 64]
   uint32_t         *wdirty_list;      // [1 + n_state_words]: [0]=cnt, [1..cnt]=slot
   uint32_t         *slot_pub;         // [n_state_words]: 0=none, (code<<1)|1=1, (off<<1)=multi
   uint32_t         *slot_pub_pool;    // [0] unused; count-prefixed (idx<<1)|is_mat lists
   uint64_t         *wdirty_pub_seen;  // [(n_outputs + n_mats + 63) / 64]
   A(uint32_t)       wdirty_seen_list;

   uint8_t          *prev_clk;
   uint8_t          *prev_rst;
   uint8_t          *clk_triggered;
   A(uint32_t)       triggered_clks;
   uint8_t          *arst_pending;
   A(uint32_t)       pending_arsts;
   uint8_t          *arst_x_triggered;
   A(uint32_t)       triggered_arst_x;
   uint8_t          *arst_xp_pending;
   A(uint32_t)       pending_arst_xp;
   uint8_t          *ff_bank_dirty;
   uint8_t          *ff_bank_pending;
   A(uint32_t)       pending_ff_banks;
   uint8_t          *ff_bank_4s;
   uint8_t          *ff_bank_has_x;
   uint8_t          *mw_bank_dirty;
   uint8_t          *mw_bank_last_en;
   uint8_t          *mw_bank_pending;
   A(uint32_t)       pending_mw_banks;
   uint32_t          n_unfired_astars;
   uint8_t          *astar_unfired;
   uint8_t          *astar_queued;
   uint8_t          *astar_mem_hit;     // a memory of the guard was written
   uint32_t         *mem_astar_off;     // memory -> astars CSR
   uint32_t         *mem_astar_pool;
   A(uint32_t)       dirty_astars;
   uint32_t         *in_astar_off;
   uint32_t         *in_astar_pool;
   uint32_t         *ff_astar_off;
   uint32_t         *ff_astar_pool;
   uint32_t         *step_astar_off;
   uint32_t         *step_astar_pool;
   uint32_t         *astar_in_idx;
   uint32_t         *astar_init_off;
   uint64_t         *astar_init_a;
   uint64_t         *astar_init_b;
   uint8_t          *mw_bank_4s;
   uint64_t         *mw_bank_en_mask;

   uint32_t          n_triggered_clks;
   uint32_t          n_pending_commits;
   uint32_t          n_dirty_banks;
   bool              bank_mask_ok;
   bool              bank_dyn_mask_ok;
   uint32_t          ff_mask_words;
   uint64_t          ff_dirty_mask[4];
   uint64_t         *ff_dirty_words;
   uint64_t          mw_dirty_mask;
   uint64_t          mw_last_en_mask;
   uint64_t         *bank_mask_pool;
   uint64_t        (*chg_ff_mask)[4];
   core_desc_smask_t *chg_ff_smask;
   uint64_t         *chg_mw_mask;
   uint8_t          *chg_has_back;
   uint64_t        (*ff_sub_ff_mask)[4];
   core_desc_smask_t *ff_sub_ff_smask;
   uint64_t         *ff_sub_mw_mask;
   core_rt_ff_run_t *ff_runs;
   uint32_t         *ff_run_off;
   uint32_t         *ff_run_cnt;
   uint32_t          n_ff_runs;
   uint64_t        (*cd_ff_mask)[4];
   core_desc_smask_t *cd_ff_smask;
   uint64_t         *cd_mw_mask;
   uint64_t          b_epoch;
   uint64_t          has_x_set_epoch;
   uint64_t          b_bloom_mask;
   uint64_t          b_bloom_gen;
   uint64_t         *xbit_b_epoch;
   uint16_t          b_chg_ring[64];
   A(uint32_t)       prim_clk_doms;
   A(uint32_t)       deriv_clk_doms;
   A(core_clk_wgrp_t) deriv_clk_wgrps;
   A(uint32_t)       deriv_clk_wdoms;
   A(uint32_t)       prim_arst_doms;
   A(uint32_t)       deriv_arst_doms;
   A(core_clk_wgrp_t) deriv_arst_wgrps;
   A(uint32_t)       deriv_arst_wdoms;
   uint8_t          *in_pure_clk;
   uint32_t         *in_clk_dom_off;
   uint32_t         *in_clk_dom_cnt;
   A(uint32_t)       in_clk_dom_pool;
   core_dom_in_t    *clk_dom_in;
   core_dom_in_t    *arst_dom_in;
   uint32_t         *in_dom_clk_off;
   uint32_t         *in_dom_clk_cnt;
   A(uint32_t)       in_dom_clk_pool;
   uint32_t         *in_dom_arst_off;
   uint32_t         *in_dom_arst_cnt;
   A(uint32_t)       in_dom_arst_pool;
   uint8_t          *prim_clk_dirty;
   A(uint32_t)       dirty_prim_clks;
   uint8_t          *prim_arst_dirty;
   A(uint32_t)       dirty_prim_arsts;
   bool              has_unmapped_prim_clk;
   bool              has_unmapped_prim_arst;
   bool              clk_check_all;
   bool              rst_check_all;
   uint8_t          *ff_feeds_deriv_clk;
   uint8_t          *ff_feeds_deriv_arst;
   bool              deriv_clk_always;
   bool              deriv_arst_always;
   bool              deriv_clk_ff_chg;
   bool              deriv_arst_ff_chg;
   bool              deriv_clk_step_chg;
   bool              deriv_arst_step_chg;
   uint8_t          *in_feeds_out;
   uint8_t          *ff_feeds_out;
   bool              has_always_out;
   bool              has_mem_out;
   bool              out_pub_dirty;
   bool              clk_in_changed;
   bool              rst_in_changed;
   bool              in_dirty_q;
   bool              in_trig_q;
   bool              in_commit_q;
   bool              in_viol_q;
   bool              has_comb_viols;
   bool              has_seq_viols;
   uint8_t          *comb_viol_active;
   uint8_t          *comb_viol_saw_zero;
   uint64_t         *comb_viol_hash;
   uint8_t          *seq_viol_hit;
   bool              has_svas;
   bool              has_sva_dis;
   bool              in_sva_pend_q;
   uint64_t          sva_shadow_time;
   sva_t           **sva_objs;
   rt_proc_t       **sva_procs;
   uint8_t          *sva_use_dfa;
   uint8_t          *sva_armed;
   uint8_t          *sva_has_quiet;
   uint64_t         (*sva_quiet_bits)[SVA_QUIET_WORDS];
   uint8_t          *sva_sticky_dis;
   uint64_t         *sva_preponed_mask;
   uint32_t         *sva_hist_off;
   uint32_t         *sva_hist_cnt;
   uint32_t         *sva_hist_pool;
   uint32_t         *sva_hbuf_off;
   uint64_t         *sva_hbuf_a;
   uint64_t         *sva_hbuf_b;
   uint64_t         *sva_preponed_ha;
   uint64_t         *sva_preponed_hb;
   uint8_t          *sva_preponed_hgate;
   uint32_t         *cd_sva_off;
   uint32_t         *cd_sva_cnt;
   uint32_t         *cd_sva_pool;
   uint8_t          *sva_clk_pending;
   A(uint32_t)       sva_pend_clks;
   bool              dirty;
   bool              force_4s;
   bool              two_state_mode;
   bool              is_vhdl;
   svcore_mt_reg_t  *mt;
   svcore_mt_lazy_t  mt_lazy;

   // Stats
   uint64_t          st_comb_2s;
   uint64_t          st_comb_4s;
   uint64_t          st_comb_bails;
   uint64_t          st_latch_2s;
   uint64_t          st_latch_4s;
   uint64_t          st_latch_bails;
   uint64_t          st_ff_2s;
   uint64_t          st_ff_4s;
   uint64_t          st_ff_bails;
   uint64_t          st_mw_2s;
   uint64_t          st_mw_4s;
   uint64_t          st_mw_bails;
   uint64_t          st_arst_calls;
   uint64_t          st_memwr_commits;
   uint64_t          st_active_steps;
   uint64_t          st_nba_steps;
   uint64_t          st_out_publishes;
   uint64_t          st_comb_skipped;
   uint64_t          st_ff_unchanged;
   uint64_t          st_ff_skipped;
   uint64_t          st_mw_skipped;

   // Lazy Tier-2 _2s superblock megakernels (built at runtime after threshold)
   bool              tier2_tried;
   uint32_t          tier2_n_sbs;
   core_tier2_sb_t  *tier2_sbs;
   int16_t          *tier2_sb_at;
   uint64_t          st_tier2_calls;
   uint64_t          st_tier2_bails;

   // Cold VHDL-only fields kept at the end so pure-SV hot fields stay compact
   uint8_t           vhdl_mode;        // 0 = Mode B, 1 = core
   uint8_t           vhdl_muted;       // 1 while core owns the region
   uint16_t          vhdl_promote_attempts;
   uint16_t          vhdl_quick_demotes;
   uint64_t          vhdl_promoted_at_edges;
   uint64_t          vhdl_next_try;
   uint64_t          vhdl_clk_edges;
   uint64_t          vhdl_promotions;
   uint64_t          vhdl_demotions;
   bool              vhdl_publish_suppressed;
   bool              vhdl_self_pub;
   bool              vhdl_ext_observed;
   uint8_t           vhdl_trap_pending;
   uint8_t           vhdl_guard_reason;
   bool              vhdl_ieee_warn_on;
   uint8_t           vhdl_deopt_pending;
   uint32_t          n_9s_ext_units;
   uint32_t          n_9s_ext_mems;
   uint32_t          n_9s_ext_states;
   uint32_t          n_9s_ext_untracked;
   uint64_t         *has_9s;
   uint64_t         *has_9s_ext;
   uint64_t         *vhdl_slot_9s_ext_bmap;
   uint8_t          *vhdl_state_held;
   uint8_t          *vhdl_in_held;
   uint8_t          *vhdl_held_bytes;
   size_t            vhdl_held_bytes_cap;
   uint32_t         *vhdl_state_boff;
   uint32_t         *vhdl_in_boff;
   uint8_t         **vhdl_mem_held_rows;
   uint8_t         **vhdl_mem_held_data;
   uint32_t         *vhdl_mem_n_held_rows;
   uint64_t          has_9s_inline[CORE_XMASK_INLINE_WORDS];
   uint64_t          has_9s_ext_inline[CORE_XMASK_INLINE_WORDS];
   A(rt_signal_t *)  vhdl_interior_sigs;
   bool              vhdl_post_ff_dirty;
   bool              has_vhdl_clk_dom;
   uint8_t          *vhdl_clk_dom;
   uint8_t          *vhdl_ff_bank;
   uint8_t          *vhdl_mw_bank;
   uint8_t          *vhdl_arst_dom;
   A(core_bridge_t *) vhdl_in_bridges;
   A(uint32_t)       delta_chg_ins;
   uint8_t          *in_delta_chg;
   uint64_t         *vhdl_deferred_steps;
   bool              vhdl_has_def_steps;
   A(uint32_t)       vhdl_post_ff_banks;
   A(uint32_t)       vhdl_post_mw_banks;
   uint64_t         *obs_steps_mask;
   bool              obs_steps_built;
};

#define CORE_VHDL_WCACHE_SIZE 1024u
typedef struct {
   rt_signal_t *sig;
   uint32_t     gen;
   uint8_t      has_driven;
   uint8_t      pad[3];
} core_vhdl_wcache_ent_t;

struct _rt_svcore_mgr {
   rt_model_t           *model;
   A(core_rt_region_t *) regions;
   A(core_rt_region_t *) dirty_regs;
   A(core_rt_region_t *) trig_regs;
   A(core_rt_region_t *) commit_regs;
   A(core_rt_region_t *) viol_regs;
   A(core_rt_region_t *) sva_pend_regs;
   A(rt_proc_t *)        sva_wakes;
   hset_t               *root_scopes;
   hset_t               *cutout_root_scopes;
   hset_t               *shell_scopes;
   A(void *)             shell_dummies;
   shash_t              *region_map;   // "<root_hier>" -> core_rt_region_t *
   shash_t              *mat_map;      // "<block_hier>.<decl>" -> core_sig_ref_t *
   hash_t               *direct_map;   // Signal fed to the dump -> core_direct_t
   hash_t               *bridge_map;   // rt_signal_t * -> core_bridge_t *
   A(core_bridge_t *)    bridges;
   bool                  bridges_built;
   bool                  wave_attached;
   uint32_t              st_bridges_cc;
   uint32_t              st_bridges_cs;
   uint32_t              st_bridges_sc;
   bool                  any_dirty;
   bool                  any_trigs;
   bool                  any_commits;
   bool                  any_viol_pending;
   bool                  any_sva_pending;
   bool                  in_reset;
   bool                  stats_printed;
   bool                  force_4s;
   bool                  all_native_no_trap;
   bool                  trace;
   uint32_t              st_dump_only;   // Mats only a dump reads
   uint32_t              st_direct;      // Of those fed straight to the dump
   uint32_t              st_mats;        // Materialised nets in all
   uint32_t              st_outs;        // Region outputs in all
   uint32_t              st_skip[6];     // Dump-only nets left to the kernel, by cause
   svcore_mt_pool_t     *mt_pool;
   uint64_t              vhdl_tick;
   hash_t               *vhdl_sig_reg_map; // rt_signal_t * -> core_vhdl_sig_link_t *
   core_vhdl_wcache_ent_t *vhdl_wcache;
   uint32_t              vhdl_wcache_gen;
   uint32_t              any_vhdl_core_active;
   uint32_t              any_vhdl_core_tick;
   bool                  has_vhdl_regs;
   uint64_t              vhdl_demote_seq;
   A(core_bridge_t *)    pending_vhdl_bridges;
   uint32_t              pending_vhdl_bridges_sv_dst;
   uint32_t              st_bridges_vhdl;

   // Direct core_bc -> LLVM code sharing & async compile pool
   jit_t                *jit;
   core_loader_t        *loader;
   jit_cache_t          *jit_cache;
   core_code_ent_t      *code_tbl;
   uint32_t              code_tbl_cap;
   uint32_t              code_tbl_n;
   nvc_lock_t            code_tbl_lock;
   core_llvm_job_t      *llvm_q;
   uint32_t              llvm_q_head;
   uint32_t              llvm_q_tail;
   uint32_t              llvm_q_cap;
   uint32_t              llvm_in_flight;
   uint32_t              llvm_pending;
   svll_mutex_t          llvm_q_mtx;
   svll_mutex_t          bc_mtx;
   svll_cond_t           llvm_q_cv;
   svll_cond_t           llvm_idle_cv;
   nvc_thread_t        **llvm_threads;
   uint8_t              *llvm_done;
   unsigned              llvm_nthreads;
   bool                  llvm_stop;
   bool                  verify_llvm;
   bool                  sync_llvm;
};

typedef struct core_vhdl_sig_link {
   core_rt_region_t          *reg;
   bool                       is_interior;
   bool                       is_driven_or_interior;
   struct core_vhdl_sig_link *next;
} core_vhdl_sig_link_t;

////////////////////////////////////////////////////////////////////////////////
// Bit Helpers & x_bit Tracking

static inline uint64_t width_mask64(uint32_t w)
{
   return w >= 64 ? UINT64_MAX : (w == 0 ? 0 : ((UINT64_C(1) << w) - 1));
}

static inline uint64_t word_mask(uint32_t width, uint32_t widx)
{
   const uint32_t nw = core_nwords(width);
   if (widx + 1u < nw)
      return UINT64_MAX;
   const uint32_t rem = width & 63u;
   return rem == 0 ? UINT64_MAX : width_mask64(rem);
}

static inline bool xbit_test(const core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0)
      return false;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   return (reg->has_x[bit >> 6] & (UINT64_C(1) << (bit & 63u))) != 0;
}

static inline void xbit_set(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   reg->has_x[bit >> 6] |= UINT64_C(1) << (bit & 63u);
}

static inline void xbit_clear(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   reg->has_x[bit >> 6] &= ~(UINT64_C(1) << (bit & 63u));
}

static inline void reg_xbit_set(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   const uint64_t mask = UINT64_C(1) << (bit & 63u);
   if (unlikely((reg->has_x[bit >> 6] & mask) == 0)) {
      reg->has_x[bit >> 6] |= mask;
      reg->has_x_set_epoch++;
   }
}

static inline void reg_xbit_put(core_rt_region_t *reg, uint32_t bit, bool v)
{
   if (v) reg_xbit_set(reg, bit);
   else   xbit_clear(reg, bit);
}

static inline bool reg_unit_has_x(const core_rt_region_t *reg,
                                  const uint8_t *prod_has_x,
                                  uint32_t unit_idx, uint32_t bit)
{
   if (unlikely(reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u))
      return prod_has_x[unit_idx] != 0;
   return xbit_test(reg, bit);
}

static inline void reg_unit_xbit_put(core_rt_region_t *reg,
                                     uint8_t *prod_has_x,
                                     uint32_t unit_idx, uint32_t bit, bool v)
{
   if (unlikely(reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u)) {
      const uint8_t old = prod_has_x[unit_idx];
      const uint8_t nw  = v ? 1u : 0u;
      if (old != nw) {
         prod_has_x[unit_idx] = nw;
         if (nw) {
            if (reg->sat_x_cnt++ == 0)
               reg_xbit_set(reg, CORE_XMASK_MAX_BITS - 1u);
         }
         else {
            assert(reg->sat_x_cnt > 0);
            if (--reg->sat_x_cnt == 0)
               xbit_clear(reg, CORE_XMASK_MAX_BITS - 1u);
         }
      }
      return;
   }
   reg_xbit_put(reg, bit, v);
}

static inline void reg_9s_set(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0 || reg->has_9s == NULL)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   reg->has_9s[bit >> 6] |= UINT64_C(1) << (bit & 63u);
   reg_xbit_set(reg, bit);
}

static inline void reg_9s_clear(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0 || reg->has_9s == NULL)
      return;
   if (reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   reg->has_9s[bit >> 6] &= ~(UINT64_C(1) << (bit & 63u));
}

static inline void reg_9s_set_mt(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0 || reg->has_9s == NULL)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   const uint64_t mask = UINT64_C(1) << (bit & 63u);
   if ((load_acquire(&reg->has_9s[bit >> 6]) & mask) == 0)
      __atomic_fetch_or(&reg->has_9s[bit >> 6], mask, __ATOMIC_RELEASE);
}

static inline void reg_9s_clear_mt(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0 || reg->has_9s == NULL)
      return;
   if (reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   const uint64_t mask = UINT64_C(1) << (bit & 63u);
   if ((load_acquire(&reg->has_9s[bit >> 6]) & mask) != 0)
      __atomic_fetch_and(&reg->has_9s[bit >> 6], ~mask, __ATOMIC_RELEASE);
}

static inline void reg_9s_ext_set(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0 || reg->has_9s_ext == NULL)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   reg->has_9s_ext[bit >> 6] |= UINT64_C(1) << (bit & 63u);
   reg_9s_set(reg, bit);
}

static inline void reg_9s_ext_clear(core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0 || reg->has_9s_ext == NULL)
      return;
   if (reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u)
      return;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   reg->has_9s_ext[bit >> 6] &= ~(UINT64_C(1) << (bit & 63u));
}

static inline bool vhdl_slot_is_9s_ext(const core_rt_region_t *reg,
                                       uint32_t slot, uint32_t nwords)
{
   if (likely(reg->n_9s_ext_units == 0 || reg->vhdl_slot_9s_ext_bmap == NULL)
       || slot == CORE_NO_SLOT)
      return false;
   const uint32_t nsw = reg->d.hdr->n_state_words;
   for (uint32_t w = 0; w < nwords && slot + w < nsw; w++) {
      const uint32_t sl = slot + w;
      if ((reg->vhdl_slot_9s_ext_bmap[sl >> 6] & (UINT64_C(1) << (sl & 63u))) != 0)
         return true;
   }
   return false;
}

static inline void vhdl_ensure_slot_bmap(core_rt_region_t *reg)
{
   if (reg->vhdl_slot_9s_ext_bmap == NULL) {
      const uint32_t nsw = MAX(1u, reg->d.hdr->n_state_words);
      reg->vhdl_slot_9s_ext_bmap = xcalloc_array((nsw + 63u) / 64u, sizeof(uint64_t));
   }
}

static inline void vhdl_slot_9s_ext_mark(core_rt_region_t *reg,
                                         uint32_t slot, uint32_t nwords)
{
   if (slot == CORE_NO_SLOT)
      return;
   vhdl_ensure_slot_bmap(reg);
   const uint32_t nsw = reg->d.hdr->n_state_words;
   for (uint32_t w = 0; w < nwords && slot + w < nsw; w++) {
      const uint32_t sl = slot + w;
      reg->vhdl_slot_9s_ext_bmap[sl >> 6] |= UINT64_C(1) << (sl & 63u);
   }
}

static inline void vhdl_slot_9s_ext_clear(core_rt_region_t *reg,
                                          uint32_t slot, uint32_t nwords)
{
   if (reg->vhdl_slot_9s_ext_bmap == NULL || slot == CORE_NO_SLOT)
      return;
   const uint32_t nsw = reg->d.hdr->n_state_words;
   for (uint32_t w = 0; w < nwords && slot + w < nsw; w++) {
      const uint32_t sl = slot + w;
      reg->vhdl_slot_9s_ext_bmap[sl >> 6] &= ~(UINT64_C(1) << (sl & 63u));
   }
}

static void vhdl_ensure_held_bytes(core_rt_region_t *reg)
{
   if (reg->vhdl_held_bytes != NULL)
      return;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   reg->vhdl_state_boff = xcalloc_array(MAX(1u, h->n_vhdl_states), sizeof(uint32_t));
   reg->vhdl_in_boff = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   size_t total = 0;
   for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
      const core_desc_vhdl_state_t *ds = &(d->vhdl_states[i]);
      if ((ds->flags & (CORE_VS_MEM | CORE_VS_SCALAR_INT | CORE_VS_TWO_STATE
                        | CORE_VS_SV_LOGIC)) != 0)
         continue;
      reg->vhdl_state_boff[i] = (uint32_t)total;
      total += ds->width;
   }
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      const core_desc_io_t *io = &(d->inputs[i]);
      if ((io->flags & (CORE_IO_SCALAR_INT | CORE_IO_TWO_STATE
                        | CORE_IO_SV_SIG)) != 0)
         continue;
      reg->vhdl_in_boff[i] = (uint32_t)total;
      total += io->width;
   }
   reg->vhdl_held_bytes_cap = MAX((size_t)1, total);
   reg->vhdl_held_bytes = xcalloc(reg->vhdl_held_bytes_cap);
   reg->vhdl_state_held = xcalloc_array(MAX(1u, h->n_vhdl_states), 1);
   reg->vhdl_in_held = xcalloc_array(MAX(1u, h->n_inputs), 1);
}

static void vhdl_ensure_mem_held(core_rt_region_t *reg, uint32_t mi,
                                 uint32_t depth, uint32_t width)
{
   const uint32_t nmems = MAX(1u, reg->d.hdr->n_mems);
   if (reg->vhdl_mem_held_rows == NULL) {
      reg->vhdl_mem_held_rows = xcalloc_array(nmems, sizeof(uint8_t *));
      reg->vhdl_mem_held_data = xcalloc_array(nmems, sizeof(uint8_t *));
      reg->vhdl_mem_n_held_rows = xcalloc_array(nmems, sizeof(uint32_t));
   }
   if (reg->vhdl_mem_held_rows[mi] == NULL) {
      reg->vhdl_mem_held_rows[mi] = xcalloc(MAX(1u, depth));
      reg->vhdl_mem_held_data[mi] = xcalloc(MAX((size_t)1, (size_t)depth * width));
   }
}

static inline bool vhdl_xbit_tracked(const core_rt_region_t *reg, uint32_t xb)
{
   return xb != CORE_NO_SLOT && reg->n_x_slots > 0
      && (!reg->x_bit_overflow || xb < CORE_XMASK_MAX_BITS - 1u);
}

static void vhdl_9s_ext_reset(core_rt_region_t *reg)
{
   const core_desc_hdr_t *h = reg->d.hdr;
   if (reg->xmw > 0 && reg->has_9s != NULL)
      memset(reg->has_9s, 0, (size_t)reg->xmw * sizeof(uint64_t));
   if (reg->xmw > 0 && reg->has_9s_ext != NULL)
      memset(reg->has_9s_ext, 0, (size_t)reg->xmw * sizeof(uint64_t));
   reg->n_9s_ext_units = 0;
   reg->n_9s_ext_mems = 0;
   reg->n_9s_ext_states = 0;
   reg->n_9s_ext_untracked = 0;
   reg->vhdl_deopt_pending = 0;
   if (reg->vhdl_slot_9s_ext_bmap != NULL) {
      const uint32_t nsw = MAX(1u, h->n_state_words);
      memset(reg->vhdl_slot_9s_ext_bmap, 0,
             ((nsw + 63u) / 64u) * sizeof(uint64_t));
   }
   if (reg->vhdl_state_held != NULL)
      memset(reg->vhdl_state_held, 0, MAX(1u, h->n_vhdl_states));
   if (reg->vhdl_in_held != NULL)
      memset(reg->vhdl_in_held, 0, MAX(1u, h->n_inputs));
   if (reg->vhdl_mem_held_rows != NULL) {
      for (uint32_t mi = 0; mi < h->n_mems; mi++) {
         if (reg->vhdl_mem_held_rows[mi] != NULL)
            memset(reg->vhdl_mem_held_rows[mi], 0,
                   MAX(1u, reg->d.mems[mi].depth));
         reg->vhdl_mem_n_held_rows[mi] = 0;
      }
   }
}

static void vhdl_9s_ext_clear_state_range(core_rt_region_t *reg,
                                          uint32_t slot, uint32_t nwords,
                                          uint32_t x_bit)
{
   if (likely(reg->n_9s_ext_units == 0 || reg->vhdl_slot_9s_ext_bmap == NULL)
       || !vhdl_slot_is_9s_ext(reg, slot, nwords))
      return;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   if (reg->vhdl_state_held != NULL) {
      const uint32_t end = slot + nwords;
      for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
         if (!reg->vhdl_state_held[i])
            continue;
         const core_desc_vhdl_state_t *ds = &(d->vhdl_states[i]);
         if ((ds->flags & CORE_VS_MEM) || ds->slot == CORE_NO_SLOT)
            continue;
         if (ds->slot < end && ds->slot + ds->nwords > slot) {
            reg->vhdl_state_held[i] = 0;
            vhdl_slot_9s_ext_clear(reg, ds->slot, ds->nwords);
            if (reg->n_9s_ext_states > 0)
               reg->n_9s_ext_states--;
            if (reg->n_9s_ext_units > 0)
               reg->n_9s_ext_units--;
            if (ds->x_bit != CORE_NO_SLOT)
               reg_9s_ext_clear(reg, ds->x_bit);
         }
      }
   }
   vhdl_slot_9s_ext_clear(reg, slot, nwords);
   if (x_bit != CORE_NO_SLOT && !vhdl_slot_is_9s_ext(reg, slot, nwords))
      reg_9s_ext_clear(reg, x_bit);
}

static inline bool vhdl_dep_hits_9s_ext(const core_rt_region_t *reg,
                                        core_desc_smask_t dep_mask)
{
   if (likely(reg->n_9s_ext_units == 0 || reg->has_9s_ext == NULL))
      return false;
   return desc_xmask_overlaps(reg->has_9s_ext, reg->d.u64_pool, dep_mask);
}

static bool vhdl_dirty_steps_hit_9s_ext(const core_rt_region_t *reg)
{
   if (likely(reg->n_9s_ext_units == 0))
      return false;
   if (reg->has_9s_ext == NULL || reg->dirty_steps == NULL)
      return true;
   const core_desc_view_t *d = &(reg->d);
   const uint32_t nsteps = d->hdr->n_steps;
   for (uint32_t w = 0; w < reg->smw; w++) {
      uint64_t mask = reg->dirty_steps[w];
      while (mask != 0) {
         const uint32_t bit = (uint32_t)__builtin_ctzll(mask);
         mask &= mask - 1u;
         const uint32_t si = w * 64u + bit;
         if (si >= nsteps)
            continue;
         const core_desc_step_t *st = &(d->steps[si]);
         if (st->kind == CORE_STEP_COMB) {
            if (desc_xmask_overlaps(reg->has_9s_ext, d->u64_pool,
                                    d->comb_parts[st->idx].dep_mask))
               return true;
         }
         else if (st->kind == CORE_STEP_LATCH) {
            if (desc_xmask_overlaps(reg->has_9s_ext, d->u64_pool,
                                    d->latch_steps[st->idx].dep_mask))
               return true;
         }
         else if (st->kind == CORE_STEP_SCC) {
            if (st->idx < d->hdr->n_comb_parts) {
               if (desc_xmask_overlaps(reg->has_9s_ext, d->u64_pool,
                                       d->comb_parts[st->idx].dep_mask))
                  return true;
            }
            else
               return true;
         }
      }
   }
   return false;
}

static inline bool vhdl_step_pre_check(core_rt_region_t *reg,
                                       core_desc_smask_t dep_mask)
{
   if (likely(!reg->is_vhdl))
      return false;
   if (unlikely(vhdl_dep_hits_9s_ext(reg, dep_mask))) {
      __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
      if (unlikely(getenv("NVC_VHDL_CORE_DUMP") != NULL)) {
         printf("VHDL-DEOPT-WHY %s: 9s_ext overlap (n=%u)",
                desc_str(&reg->d, reg->d.hdr->root_name_str), reg->n_9s_ext_units);
         for (uint32_t m = 0; m < dep_mask.n_w; m++) {
            uint64_t ov = reg->has_9s_ext[(uint32_t)dep_mask.lo_w + m] & reg->d.u64_pool[dep_mask.off + m];
            while (ov != 0) {
               uint32_t b = (uint32_t)__builtin_ctzll(ov);
               ov &= ov - 1u;
               printf(" xb=%u", ((uint32_t)dep_mask.lo_w + m) * 64u + b);
            }
         }
         printf("\n");
      }
      return true;
   }
   return false;
}

static inline void vhdl_post_4s_check(core_rt_region_t *reg, uint32_t x_bit,
                                      int64_t ret, bool is_mt)
{
   if (likely(!reg->is_vhdl))
      return;
   if (x_bit != CORE_NO_SLOT) {
      if ((ret & CBC_RET_OUT_U) != 0) {
         if (is_mt) reg_9s_set_mt(reg, x_bit);
         else       reg_9s_set(reg, x_bit);
      }
      else if (!is_mt) {
         reg_9s_clear(reg, x_bit);
      }
   }
   if (unlikely((ret & CBC_RET_VHDL_TRAP) != 0)) {
      __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
      if (unlikely(getenv("NVC_VHDL_CORE_DUMP") != NULL))
         printf("VHDL-DEOPT-WHY %s: vhdl_trap (x_bit=%u)\n",
                desc_str(&reg->d, reg->d.hdr->root_name_str), x_bit);
   }
   else if (unlikely((ret & CBC_RET_IEEE_WARN) != 0
                     && reg->vhdl_ieee_warn_on
                     && !reg->vhdl_publish_suppressed)) {
      __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
      if (unlikely(getenv("NVC_VHDL_CORE_DUMP") != NULL))
         printf("VHDL-DEOPT-WHY %s: ieee_warn (x_bit=%u)\n",
                desc_str(&reg->d, reg->d.hdr->root_name_str), x_bit);
   }
}

static inline int64_t vhdl_strip_2s_ieee_warn(core_rt_region_t *reg,
                                              uint32_t x_bit, int64_t ret,
                                              bool is_vhdl_reg)
{
   if (unlikely(is_vhdl_reg && (ret & CBC_RET_IEEE_WARN) != 0)) {
      if (reg->vhdl_ieee_warn_on && !reg->vhdl_publish_suppressed) {
         __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
         if (unlikely(getenv("NVC_VHDL_CORE_DUMP") != NULL))
            printf("VHDL-DEOPT-WHY %s: ieee_warn_2s (x_bit=%u)\n",
                   desc_str(&reg->d, reg->d.hdr->root_name_str), x_bit);
      }
      return ret & ~CBC_RET_IEEE_WARN;
   }
   return ret;
}

static inline uint8_t read_state_bit4(const core_rt_region_t *reg,
                                      uint32_t slot, uint32_t bit)
{
   const uint32_t w = slot + (bit >> 6);
   const uint32_t b = bit & 63u;
   const uint8_t a = (uint8_t)((reg->state_a[w] >> b) & 1u);
   const uint8_t bv = (uint8_t)((reg->state_b[w] >> b) & 1u);
   return (uint8_t)((bv << 1) | a);
}

// IEEE 1800 Table 9-2 / IEEE 1164 edge detection:
// 0 = '0', 1 = '1', 2 = 'Z' (or 'U' for CORE_REG_VHDL), 3 = 'X'
static inline bool is_clk_edge(uint8_t old_v, uint8_t cur_v, core_edge_t edge,
                               uint32_t dom_flags)
{
   if (old_v == cur_v)
      return false;
   if (dom_flags & CORE_DOM_VHDL_RISING) {
      // Exact IEEE 1164 rising_edge / falling_edge: 'U'->'1' is FALSE
      if (edge == CORE_EDGE_POS)
         return old_v == 0 && cur_v == 1;
      if (edge == CORE_EDGE_NEG)
         return old_v == 1 && cur_v == 0;
      return false;
   }
   if (dom_flags & CORE_DOM_VHDL_EVENT1) {
      // Legacy VHDL clk'event and clk='1' (or '0'): 'U'->'1' is TRUE
      if (edge == CORE_EDGE_POS)
         return cur_v == 1 && old_v != 1;
      if (edge == CORE_EDGE_NEG)
         return cur_v == 0 && old_v != 0;
      return false;
   }
   if (edge == CORE_EDGE_POS)
      return (old_v == 0 && cur_v != 0) || (cur_v == 1 && old_v != 1);
   if (edge == CORE_EDGE_NEG)
      return (old_v == 1 && cur_v != 1) || (cur_v == 0 && old_v != 0);
   return false;
}

// Async reset enters its active level (0 for negedge, 1 for posedge)
static inline bool is_arst_active_edge(uint8_t old_v, uint8_t cur_v,
                                       core_edge_t edge)
{
   if (old_v == cur_v)
      return false;
   if (edge == CORE_EDGE_NEG)
      return cur_v == 0;
   if (edge == CORE_EDGE_POS)
      return cur_v == 1;
   return false;
}

// IEEE 1800 Table 9-2: async reset edge into X/Z (1->X/Z for negedge, 0->X/Z for posedge)
static inline bool is_arst_x_edge(uint8_t old_v, uint8_t cur_v,
                                  core_edge_t edge)
{
   if (old_v == cur_v)
      return false;
   if (edge == CORE_EDGE_NEG)
      return old_v == 1 && (cur_v == 2 || cur_v == 3);
   if (edge == CORE_EDGE_POS)
      return old_v == 0 && (cur_v == 2 || cur_v == 3);
   return false;
}

////////////////////////////////////////////////////////////////////////////////
// Direct Native JIT Dispatch (guarded batch)

static __thread jit_scalar_t *core_batch_args = NULL;
static __thread tlab_t       *core_tlab = NULL;
static __thread jit_t        *core_jit = NULL;
static __thread bool          core_unguarded = false;
static __thread bool          core_trap_hit = false;

static uint32_t code_tbl_hash(const uint8_t d[32], uint8_t is_4s, uint8_t wdirty)
{
   uint64_t h;
   memcpy(&h, d, sizeof(h));
   h ^= ((uint64_t)is_4s << 56) ^ ((uint64_t)wdirty << 48);
   h *= UINT64_C(0x9e3779b97f4a7c15);
   return (uint32_t)(h ^ (h >> 32));
}

static const core_bc_view_t *svcore_ensure_bc_slow(core_rt_region_t *reg)
{
   if (reg->d.hdr->bc_comp_bytes == 0u) {
      reg->bc_unpacked_view = reg->d.bc;
      store_release(&reg->bc_ready, 1u);
      return &reg->bc_unpacked_view;
   }
   svll_mutex_lock(&reg->mgr->bc_mtx);
   if (!load_acquire(&reg->bc_ready)) {
      const core_desc_hdr_t *h = reg->d.hdr;
      const uint32_t raw_sz = h->bc_raw_bytes;
      const uint32_t comp_sz = h->bc_comp_bytes;
      uint8_t *buf = xmalloc(raw_sz);
      const size_t got = ZSTD_decompress(buf, raw_sz, reg->d.bc_comp_ptr, comp_sz);
      if (ZSTD_isError(got) || got != raw_sz)
         fatal_trace("svcore: failed to decompress bc_pool (%s, got=%zu, exp=%u)",
                     ZSTD_isError(got) ? ZSTD_getErrorName(got) : "size mismatch",
                     got, raw_sz);
      if (unlikely(reg->mgr->trace))
         printf("SVCORE-TRACE: unpack bc_pool %s: %u -> %u bytes\n",
                desc_str(&reg->d, h->root_name_str), comp_sz, raw_sz);
      core_bc_view_t uv = reg->d.bc;
      size_t off = 0;
      uv.ins = uv.n_ins ? (const core_bc_ins_t *)(buf + off) : NULL;
      off += align8((size_t)uv.n_ins * sizeof(core_bc_ins_t));
      uv.u32_pool = uv.n_u32 ? (const uint32_t *)(buf + off) : NULL;
      off += align8((size_t)uv.n_u32 * sizeof(uint32_t));
      uv.u64_pool = uv.n_u64 ? (const uint64_t *)(buf + off) : NULL;
      off += align8((size_t)uv.n_u64 * sizeof(uint64_t));
      uv.scc_outs = uv.n_scc_outs ? (const core_bc_scc_out_t *)(buf + off) : NULL;
      off += align8((size_t)uv.n_scc_outs * sizeof(core_bc_scc_out_t));
      assert(off == raw_sz);
      reg->bc_unpacked = buf;
      reg->bc_unpacked_view = uv;
      store_release(&reg->bc_ready, 1u);
   }
   svll_mutex_unlock(&reg->mgr->bc_mtx);
   return &reg->bc_unpacked_view;
}

static inline const core_bc_view_t *svcore_ensure_bc(core_rt_region_t *reg)
{
   if (likely(load_acquire(&reg->bc_ready)))
      return &reg->bc_unpacked_view;
   return svcore_ensure_bc_slow(reg);
}

static core_unit_code_t *mgr_get_unit_code(rt_svcore_mgr_t *mgr,
                                           core_rt_region_t *bc_reg,
                                           const core_bc_view_t *view,
                                           uint32_t shape_idx,
                                           bool is_4s, bool wdirty)
{
   const core_bc_shape_t *sh = &view->shapes[shape_idx];
   const uint8_t f4 = is_4s ? 1u : 0u;
   const uint8_t wd = wdirty ? 1u : 0u;
   SCOPED_LOCK(mgr->code_tbl_lock);
   if ((mgr->code_tbl_n + 1u) * 2u >= mgr->code_tbl_cap) {
      const uint32_t ncap = MAX(256u, mgr->code_tbl_cap * 2u);
      core_code_ent_t *nt = xcalloc_array(ncap, sizeof(core_code_ent_t));
      for (uint32_t i = 0; i < mgr->code_tbl_cap; i++) {
         if (!mgr->code_tbl[i].used) continue;
         const core_unit_code_t *uc = mgr->code_tbl[i].uc;
         uint32_t h = code_tbl_hash(uc->digest, uc->is_4s, uc->wdirty) & (ncap - 1u);
         while (nt[h].used) h = (h + 1u) & (ncap - 1u);
         nt[h] = mgr->code_tbl[i];
      }
      free(mgr->code_tbl);
      mgr->code_tbl = nt;
      mgr->code_tbl_cap = ncap;
   }
   uint32_t h = code_tbl_hash(sh->digest, f4, wd) & (mgr->code_tbl_cap - 1u);
   while (mgr->code_tbl[h].used) {
      core_unit_code_t *uc = mgr->code_tbl[h].uc;
      if (uc->is_4s == f4 && uc->wdirty == wd
          && memcmp(uc->digest, sh->digest, 32u) == 0)
         return uc;
      h = (h + 1u) & (mgr->code_tbl_cap - 1u);
   }
   core_unit_code_t *uc = xcalloc(sizeof(core_unit_code_t));
   uc->is_4s = f4;
   uc->wdirty = wd;
   uc->bc_reg = bc_reg;
   uc->view = view;
   uc->shape_idx = shape_idx;
   memcpy(uc->digest, sh->digest, 32u);
   mgr->code_tbl[h].uc = uc;
   mgr->code_tbl[h].used = 1u;
   mgr->code_tbl_n++;
   return uc;
}

static void mgr_llvm_run_job(rt_svcore_mgr_t *mgr, const core_llvm_job_t *job)
{
   if (load_acquire(&mgr->llvm_stop)) {
      if (job->t2_desc != NULL) {
         core_bc_t2_desc_free(job->t2_desc);
         free(job->t2_desc);
      }
      return;
   }
   if (job->is_t2) {
      const char *rname = job->bc_reg != NULL
         ? desc_str(&(job->bc_reg->d), job->bc_reg->d.hdr->root_name_str)
         : NULL;
      void *fn = svcore_llvm_try_load_cached_tier2_sb(
         mgr->loader, mgr->jit_cache, job->t2_desc, rname);
      if (fn == NULL) {
         bool hit = false;
         const core_bc_view_t *view = job->bc_reg
            ? svcore_ensure_bc(job->bc_reg) : job->view;
         fn = svcore_llvm_compile_tier2_sb(
            mgr->loader, mgr->jit_cache, view, job->t2_desc, rname, &hit);
      }
      if (fn != NULL && job->t2_fn_out != NULL && !load_acquire(&mgr->llvm_stop))
         store_release(job->t2_fn_out, fn);
      if (job->t2_desc != NULL) {
         core_bc_t2_desc_free(job->t2_desc);
         free(job->t2_desc);
      }
      return;
   }
   void *hot_fn = load_acquire(&job->uc->hot_fn);
   void *cold_fn = load_acquire(&job->uc->cold_fn);
   if ((job->cold_o0 && hot_fn == NULL && cold_fn == NULL)
       || (!job->cold_o0 && hot_fn == NULL)) {
      bool hit = false;
      core_rt_region_t *bc_reg = job->uc->bc_reg;
      const core_bc_view_t *uc_view = job->uc->view;
      const uint32_t uc_shape_idx = job->uc->shape_idx;
      const core_bc_view_t *view = bc_reg ? svcore_ensure_bc(bc_reg) : uc_view;
      void *fn = svcore_llvm_compile_unit_tier(
         mgr->loader, mgr->jit_cache, view, uc_shape_idx,
         job->is_4s, job->wdirty, job->cold_o0, job->upgrade_hot, &hit);
      if (fn != NULL && !load_acquire(&mgr->llvm_stop)) {
         if (job->cold_o0)
            store_release(&job->uc->cold_fn, fn);
         else
            store_release(&job->uc->hot_fn, fn);
      }
   }
}

typedef struct {
   rt_svcore_mgr_t *mgr;
   unsigned         idx;
} svll_worker_arg_t;

static inline bool mgr_llvm_busy(const rt_svcore_mgr_t *mgr)
{
   return __atomic_load_n(&mgr->llvm_pending, __ATOMIC_ACQUIRE) > 0u;
}

static void *mgr_llvm_worker(void *arg)
{
   svll_worker_arg_t *wa = arg;
   rt_svcore_mgr_t *mgr = wa->mgr;
   const unsigned idx = wa->idx;
   free(wa);

   for (;;) {
      svll_mutex_lock(&mgr->llvm_q_mtx);
      while (mgr->llvm_q_head >= mgr->llvm_q_tail && !load_acquire(&mgr->llvm_stop))
         svll_cond_wait(&mgr->llvm_q_cv, &mgr->llvm_q_mtx);
      if (load_acquire(&mgr->llvm_stop) && mgr->llvm_q_head >= mgr->llvm_q_tail) {
         store_release(&mgr->llvm_done[idx], 1);
         svll_cond_broadcast(&mgr->llvm_idle_cv);
         svll_mutex_unlock(&mgr->llvm_q_mtx);
         break;
      }
      core_llvm_job_t job = mgr->llvm_q[mgr->llvm_q_head++];
      mgr->llvm_in_flight++;
      svll_mutex_unlock(&mgr->llvm_q_mtx);

      mgr_llvm_run_job(mgr, &job);

      svll_mutex_lock(&mgr->llvm_q_mtx);
      mgr->llvm_in_flight--;
      __atomic_sub_fetch(&mgr->llvm_pending, 1u, __ATOMIC_RELEASE);
      if (mgr->llvm_q_head >= mgr->llvm_q_tail && mgr->llvm_in_flight == 0)
         svll_cond_broadcast(&mgr->llvm_idle_cv);
      svll_mutex_unlock(&mgr->llvm_q_mtx);
   }
   return NULL;
}

static void mgr_llvm_enqueue_job(rt_svcore_mgr_t *mgr, core_llvm_job_t job)
{
   if (mgr->loader == NULL) {
      if (job.t2_desc != NULL) {
         core_bc_t2_desc_free(job.t2_desc);
         free(job.t2_desc);
      }
      return;
   }
   const int nworkers = opt_get_int(OPT_JIT_WORKERS);
   const bool use_async = !mgr->sync_llvm && opt_get_int(OPT_JIT_ASYNC) != 0 && nworkers > 0;
   if (!use_async) {
      if (job.cold_o0 && !mgr->sync_llvm) {
         if (job.t2_desc != NULL) {
            core_bc_t2_desc_free(job.t2_desc);
            free(job.t2_desc);
         }
         return;
      }
      mgr_llvm_run_job(mgr, &job);
      return;
   }

   svll_mutex_lock(&mgr->llvm_q_mtx);
   if (load_acquire(&mgr->llvm_stop)) {
      svll_mutex_unlock(&mgr->llvm_q_mtx);
      if (job.t2_desc != NULL) {
         core_bc_t2_desc_free(job.t2_desc);
         free(job.t2_desc);
      }
      return;
   }
   if (mgr->llvm_threads == NULL) {
      unsigned nt = MIN((unsigned)nworkers, MAX(1u, thread_max_workers()));
      mgr->llvm_nthreads = nt;
      mgr->llvm_threads = xcalloc_array(nt, sizeof(nvc_thread_t *));
      mgr->llvm_done = xcalloc_array(nt, 1);
      for (unsigned i = 0; i < nt; i++) {
         svll_worker_arg_t *wa = xmalloc(sizeof(svll_worker_arg_t));
         wa->mgr = mgr;
         wa->idx = i;
         mgr->llvm_threads[i] = thread_create(mgr_llvm_worker, wa,
                                              "svcore-ll-%u", i);
      }
   }
   if (mgr->llvm_q_tail >= mgr->llvm_q_cap) {
      const uint32_t live = mgr->llvm_q_tail - mgr->llvm_q_head;
      if (mgr->llvm_q_head > 0 && live * 2u < mgr->llvm_q_cap) {
         memmove(mgr->llvm_q, mgr->llvm_q + mgr->llvm_q_head,
                 (size_t)live * sizeof(core_llvm_job_t));
         mgr->llvm_q_head = 0;
         mgr->llvm_q_tail = live;
      }
      else {
         const uint32_t ncap = MAX(256u, mgr->llvm_q_cap * 2u);
         mgr->llvm_q = xrealloc_array(mgr->llvm_q, ncap, sizeof(core_llvm_job_t));
         mgr->llvm_q_cap = ncap;
      }
   }
   mgr->llvm_q[mgr->llvm_q_tail++] = job;
   __atomic_fetch_add(&mgr->llvm_pending, 1u, __ATOMIC_RELEASE);
   svll_cond_signal(&mgr->llvm_q_cv);
   svll_mutex_unlock(&mgr->llvm_q_mtx);
}

static void mgr_llvm_enqueue(rt_svcore_mgr_t *mgr, core_rt_region_t *bc_reg,
                             const core_bc_view_t *view,
                             uint32_t shape_idx, bool is_4s, bool wdirty,
                             bool cold_o0, bool upgrade_hot,
                             core_unit_code_t *uc)
{
   mgr_llvm_enqueue_job(mgr, (core_llvm_job_t){
      .bc_reg = bc_reg, .view = view, .shape_idx = shape_idx,
      .is_4s = is_4s, .wdirty = wdirty,
      .cold_o0 = cold_o0, .upgrade_hot = upgrade_hot,
      .is_t2 = false, .uc = uc,
   });
}

static void *mgr_probe_cache_once(rt_svcore_mgr_t *mgr, core_unit_code_t *uc,
                                  const core_bc_shape_t *sh,
                                  bool is_4s, bool wdirty)
{
   uint8_t st = load_acquire(&uc->cache_probed);
   if (st == 0) {
      if (atomic_cas(&uc->cache_probed, 0, 1)) {
         bool is_cold = false;
         void *fn = svcore_llvm_try_load_cached_tier(
            mgr->loader, mgr->jit_cache, sh, is_4s, wdirty, &is_cold);
         if (fn != NULL) {
            if (is_cold)
               store_release(&uc->cold_fn, fn);
            else
               store_release(&uc->hot_fn, fn);
         }
         store_release(&uc->cache_probed, 2);
         return fn;
      }
      st = load_acquire(&uc->cache_probed);
   }
   while (st == 1) {
      spin_wait();
      st = load_acquire(&uc->cache_probed);
   }
   void *h = load_acquire(&uc->hot_fn);
   return h != NULL ? h : load_acquire(&uc->cold_fn);
}

static void mgr_maybe_tierup(rt_svcore_mgr_t *mgr, const core_bc_view_t *view,
                             uint32_t shape_idx, bool is_4s, bool wdirty,
                             core_unit_code_t *uc, void **fn_inout,
                             void **slot_p)
{
   const int cfg_thresh = opt_get_int(OPT_JIT_THRESHOLD);
   if (cfg_thresh <= 0)
      return;
   const uint32_t cold_thresh = (cfg_thresh >= 10) ? 10u : (uint32_t)cfg_thresh;
   const uint32_t hot_thresh  = (cfg_thresh >= 100) ? (uint32_t)cfg_thresh : 100u;
   core_rt_region_t *bc_reg = uc->bc_reg;
   const core_bc_view_t *uc_view = uc->view != NULL ? uc->view : view;
   const uint32_t uc_shape_idx = uc->view != NULL ? uc->shape_idx : shape_idx;
   const core_bc_shape_t *sh = &uc_view->shapes[uc_shape_idx];

   void *hot_fn = load_acquire(&uc->hot_fn);
   if (hot_fn != NULL) {
      store_release(slot_p, hot_fn);
      *fn_inout = hot_fn;
      return;
   }
   void *cold_fn = load_acquire(&uc->cold_fn);
   if (cold_fn == NULL && load_acquire(&uc->cache_probed) != 2) {
      (void)mgr_probe_cache_once(mgr, uc, sh, is_4s, wdirty);
      hot_fn = load_acquire(&uc->hot_fn);
      if (hot_fn != NULL) {
         store_release(slot_p, hot_fn);
         *fn_inout = hot_fn;
         return;
      }
      cold_fn = load_acquire(&uc->cold_fn);
   }

   const uint32_t c = atomic_fetch_add(&uc->calls, 1u) + 1u;
   if (cold_fn == NULL) {
      if (c == 1u && svcore_llvm_was_hot(mgr->jit_cache, sh, is_4s, wdirty)
          && atomic_cas(&uc->hot_queued, 0, 1)) {
         mgr_llvm_enqueue(mgr, bc_reg, uc_view, uc_shape_idx, is_4s, wdirty, false, true, uc);
      }
      else if (c >= hot_thresh && atomic_cas(&uc->hot_queued, 0, 1)) {
         svcore_llvm_mark_hot(mgr->jit_cache, sh, is_4s, wdirty);
         mgr_llvm_enqueue(mgr, bc_reg, uc_view, uc_shape_idx, is_4s, wdirty, false, true, uc);
      }
      else if (c >= cold_thresh && atomic_cas(&uc->cold_queued, 0, 1)) {
         mgr_llvm_enqueue(mgr, bc_reg, uc_view, uc_shape_idx, is_4s, wdirty, true, false, uc);
      }
   }
   else if (c >= hot_thresh && atomic_cas(&uc->hot_queued, 0, 1)) {
      if (opt_get_int(OPT_JIT_LOG))
         debugf("svcore_llvm kind=%u %s%s is hot: recompiling with optimisation",
                sh->kind, is_4s ? "4s" : "2s", wdirty ? "_wd" : "");
      svcore_llvm_mark_hot(mgr->jit_cache, sh, is_4s, wdirty);
      mgr_llvm_enqueue(mgr, bc_reg, uc_view, uc_shape_idx, is_4s, wdirty, false, true, uc);
   }

   hot_fn = load_acquire(&uc->hot_fn);
   if (hot_fn != NULL) {
      store_release(slot_p, hot_fn);
      *fn_inout = hot_fn;
      return;
   }
   *fn_inout = load_acquire(&uc->cold_fn);
}

static void core_verify_call(core_rt_region_t *reg, core_jit_fn_t *jf,
                             bool is_4s, bool wdirty, bool is_bank, void *fn)
{
   const core_desc_hdr_t *h = reg->d.hdr;
   const size_t sw = h->n_state_words;
   const size_t nw = h->n_next_words;
   const size_t wbw = (sw + 63u) / 64u;
   uint64_t *sa0 = xmalloc_array(MAX(1u, sw), sizeof(uint64_t));
   uint64_t *sb0 = is_4s ? xmalloc_array(MAX(1u, sw), sizeof(uint64_t)) : NULL;
   uint64_t *na0 = is_bank ? xmalloc_array(MAX(1u, nw), sizeof(uint64_t)) : NULL;
   uint64_t *nb0 = (is_bank && is_4s) ? xmalloc_array(MAX(1u, nw), sizeof(uint64_t)) : NULL;
   uint64_t *wbm0 = wdirty ? xmalloc_array(MAX(1u, wbw), sizeof(uint64_t)) : NULL;
   uint32_t *wls0 = wdirty ? xmalloc_array(sw + 1u, sizeof(uint32_t)) : NULL;

   uint64_t *sa1 = xmalloc_array(MAX(1u, sw), sizeof(uint64_t));
   uint64_t *sb1 = is_4s ? xmalloc_array(MAX(1u, sw), sizeof(uint64_t)) : NULL;
   uint64_t *na1 = is_bank ? xmalloc_array(MAX(1u, nw), sizeof(uint64_t)) : NULL;
   uint64_t *nb1 = (is_bank && is_4s) ? xmalloc_array(MAX(1u, nw), sizeof(uint64_t)) : NULL;
   uint64_t *wbm1 = wdirty ? xmalloc_array(MAX(1u, wbw), sizeof(uint64_t)) : NULL;
   uint32_t *wls1 = wdirty ? xmalloc_array(sw + 1u, sizeof(uint32_t)) : NULL;

   if (sw) {
      memcpy(sa0, reg->state_a, sw * sizeof(uint64_t));
      memcpy(sa1, sa0, sw * sizeof(uint64_t));
   }
   if (sb0 && sw) {
      memcpy(sb0, reg->state_b, sw * sizeof(uint64_t));
      memcpy(sb1, sb0, sw * sizeof(uint64_t));
   }
   if (na0 && nw) {
      memcpy(na0, reg->next_a, nw * sizeof(uint64_t));
      memcpy(na1, na0, nw * sizeof(uint64_t));
   }
   if (nb0 && nw) {
      memcpy(nb0, reg->next_b, nw * sizeof(uint64_t));
      memcpy(nb1, nb0, nw * sizeof(uint64_t));
   }
   if (wbm0 && wbw) {
      memcpy(wbm0, reg->wdirty_bmap, wbw * sizeof(uint64_t));
      memcpy(wbm1, wbm0, wbw * sizeof(uint64_t));
   }
   if (wls0) {
      memcpy(wls0, reg->wdirty_list, (sw + 1u) * sizeof(uint32_t));
      memcpy(wls1, wls0, (sw + 1u) * sizeof(uint32_t));
   }

   int64_t r_llvm;
   if (!is_bank && !is_4s && !wdirty)
      r_llvm = ((svcore_step_2s_fn_t)fn)(sa0, reg->mem_a, reg->mem_b, reg->mem_clean, jf->smap);
   else if (!is_bank && !is_4s && wdirty)
      r_llvm = ((svcore_step_2s_wd_fn_t)fn)(sa0, reg->mem_a, reg->mem_b, reg->mem_clean, wbm0, wls0, jf->smap);
   else if (!is_bank && is_4s && !wdirty)
      r_llvm = ((svcore_step_4s_fn_t)fn)(sa0, sb0, reg->mem_a, reg->mem_b, jf->smap);
   else if (!is_bank && is_4s && wdirty)
      r_llvm = ((svcore_step_4s_wd_fn_t)fn)(sa0, sb0, reg->mem_a, reg->mem_b, wbm0, wls0, jf->smap);
   else if (is_bank && !is_4s)
      r_llvm = ((svcore_bank_2s_fn_t)fn)(sa0, na0, reg->mem_a, reg->mem_b, reg->mem_clean, jf->smap);
   else
      r_llvm = ((svcore_bank_4s_fn_t)fn)(sa0, sb0, na0, nb0, reg->mem_a, reg->mem_b, jf->smap);

   const int64_t r_int = core_bc_interp(
      svcore_ensure_bc(reg), jf->shape_idx, is_4s, wdirty,
      sa1, sb1, na1, nb1,
      (uint64_t *const *)reg->mem_a, (uint64_t *const *)reg->mem_b,
      (uint64_t *const *)reg->mem_clean, wbm1, wls1, jf->smap);

   if (r_llvm != r_int
       || (sw && memcmp(sa0, sa1, sw * sizeof(uint64_t)) != 0)
       || (sb0 && sw && memcmp(sb0, sb1, sw * sizeof(uint64_t)) != 0)
       || (na0 && nw && memcmp(na0, na1, nw * sizeof(uint64_t)) != 0)
       || (nb0 && nw && memcmp(nb0, nb1, nw * sizeof(uint64_t)) != 0)
       || (wbm0 && wbw && memcmp(wbm0, wbm1, wbw * sizeof(uint64_t)) != 0)
       || (wls0 && memcmp(wls0, wls1, (wls1[0] + 1u) * sizeof(uint32_t)) != 0)) {
      fatal_trace("SVCORE-VERIFY-LLVM mismatch: shape=%u kind=%u is_4s=%d wdirty=%d "
                  "ret_llvm=%"PRIi64" ret_interp=%"PRIi64,
                  jf->shape_idx, reg->d.bc.shapes[jf->shape_idx].kind,
                  (int)is_4s, (int)wdirty, r_llvm, r_int);
   }
   free(sa0); free(sb0); free(na0); free(nb0); free(wbm0); free(wls0);
   free(sa1); free(sb1); free(na1); free(nb1); free(wbm1); free(wls1);
}

static __attribute__((noinline)) int64_t core_dispatch_slow(
   core_rt_region_t *reg, core_jit_fn_t *jf, bool is_4s, bool wdirty, bool is_bank)
{
   rt_svcore_mgr_t *mgr = reg->mgr;
   core_unit_code_t *uc = wdirty ? jf->code_wd : jf->code;
   void **slot_p = wdirty ? &jf->raw_fn_wd : &jf->raw_fn;
   void *fn = NULL;
   if (uc != NULL && mgr != NULL && mgr->loader != NULL
       && opt_get_int(OPT_JIT_THRESHOLD) > 0) {
      fn = load_acquire(&uc->hot_fn);
      if (fn != NULL)
         store_release(slot_p, fn);
      else
         mgr_maybe_tierup(mgr, &reg->d.bc, jf->shape_idx, is_4s, wdirty,
                          uc, &fn, slot_p);
   }
   if (fn != NULL) {
      if (unlikely(mgr != NULL && mgr->verify_llvm))
         core_verify_call(reg, jf, is_4s, wdirty, is_bank, fn);
      if (!is_bank && !is_4s && !wdirty)
         return ((svcore_step_2s_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b, reg->mem_clean, jf->smap);
      if (!is_bank && !is_4s && wdirty)
         return ((svcore_step_2s_wd_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b, reg->mem_clean,
                                             reg->wdirty_bmap, reg->wdirty_list, jf->smap);
      if (!is_bank && is_4s && !wdirty)
         return ((svcore_step_4s_fn_t)fn)(reg->state_a, reg->state_b, reg->mem_a, reg->mem_b, jf->smap);
      if (!is_bank && is_4s && wdirty)
         return ((svcore_step_4s_wd_fn_t)fn)(reg->state_a, reg->state_b, reg->mem_a, reg->mem_b,
                                             reg->wdirty_bmap, reg->wdirty_list, jf->smap);
      if (is_bank && !is_4s)
         return ((svcore_bank_2s_fn_t)fn)(reg->state_a, reg->next_a, reg->mem_a, reg->mem_b, reg->mem_clean, jf->smap);
      return ((svcore_bank_4s_fn_t)fn)(reg->state_a, reg->state_b, reg->next_a, reg->next_b,
                                       reg->mem_a, reg->mem_b, jf->smap);
   }
   return core_bc_interp(svcore_ensure_bc(reg), jf->shape_idx, is_4s, wdirty,
                         reg->state_a, reg->state_b, reg->next_a, reg->next_b,
                         (uint64_t *const *)reg->mem_a,
                         (uint64_t *const *)reg->mem_b,
                         (uint64_t *const *)reg->mem_clean,
                         reg->wdirty_bmap, reg->wdirty_list, jf->smap);
}

static void core_record_trap(core_rt_region_t *reg, int64_t ret)
{
   uint8_t expected = 0;
   if (__atomic_compare_exchange_n(&reg->vhdl_trap_pending, &expected, 1,
                                   false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
      __atomic_store_n(&reg->vhdl_guard_reason, (uint8_t)(-ret - 1),
                       __ATOMIC_RELEASE);
}

static inline int64_t call_unit_2s_at(core_rt_region_t *reg, core_jit_fn_t *jf,
                                      jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, false, false, false, fn);
      return ((svcore_step_2s_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b,
                                       reg->mem_clean, jf->smap);
   }
   return core_dispatch_slow(reg, jf, false, false, false);
}

static inline int64_t call_unit_4s_at(core_rt_region_t *reg, core_jit_fn_t *jf,
                                      jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, true, false, false, fn);
      return ((svcore_step_4s_fn_t)fn)(reg->state_a, reg->state_b, reg->mem_a,
                                       reg->mem_b, jf->smap);
   }
   return core_dispatch_slow(reg, jf, true, false, false);
}

static inline int64_t call_unit_2s_wd_at(core_rt_region_t *reg, core_jit_fn_t *jf,
                                         jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn_wd);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, false, true, false, fn);
      return ((svcore_step_2s_wd_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b,
                                          reg->mem_clean, reg->wdirty_bmap,
                                          reg->wdirty_list, jf->smap);
   }
   return core_dispatch_slow(reg, jf, false, true, false);
}

static inline int64_t call_unit_4s_wd_at(core_rt_region_t *reg, core_jit_fn_t *jf,
                                         jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn_wd);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, true, true, false, fn);
      return ((svcore_step_4s_wd_fn_t)fn)(reg->state_a, reg->state_b, reg->mem_a,
                                          reg->mem_b, reg->wdirty_bmap,
                                          reg->wdirty_list, jf->smap);
   }
   return core_dispatch_slow(reg, jf, true, true, false);
}

static inline int64_t call_unit_4s_wd(core_rt_region_t *reg, core_jit_fn_t *jf)
{
   return call_unit_4s_wd_at(reg, jf, core_batch_args, core_tlab);
}

static inline int64_t call_unit_2s(core_rt_region_t *reg, core_jit_fn_t *jf)
{
   return call_unit_2s_at(reg, jf, core_batch_args, core_tlab);
}

static inline int64_t call_unit_4s(core_rt_region_t *reg, core_jit_fn_t *jf)
{
   return call_unit_4s_at(reg, jf, core_batch_args, core_tlab);
}

static inline int64_t call_ff_2s_at(core_rt_region_t *reg, core_jit_fn_t *jf,
                                    jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, false, false, true, fn);
      return ((svcore_bank_2s_fn_t)fn)(reg->state_a, reg->next_a, reg->mem_a,
                                       reg->mem_b, reg->mem_clean, jf->smap);
   }
   return core_dispatch_slow(reg, jf, false, false, true);
}

static inline int64_t call_ff_4s_at(core_rt_region_t *reg, core_jit_fn_t *jf,
                                    jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, true, false, true, fn);
      return ((svcore_bank_4s_fn_t)fn)(reg->state_a, reg->state_b, reg->next_a,
                                       reg->next_b, reg->mem_a, reg->mem_b,
                                       jf->smap);
   }
   return core_dispatch_slow(reg, jf, true, false, true);
}

static inline int64_t call_ff_2s(core_rt_region_t *reg, core_jit_fn_t *jf)
{
   return call_ff_2s_at(reg, jf, core_batch_args, core_tlab);
}

static inline int64_t call_ff_4s(core_rt_region_t *reg, core_jit_fn_t *jf)
{
   return call_ff_4s_at(reg, jf, core_batch_args, core_tlab);
}

typedef struct {
   bool (*fn)(rt_model_t *, rt_svcore_mgr_t *, void *);
   rt_model_t      *m;
   rt_svcore_mgr_t *mgr;
   void            *arg;
   bool             ok;
} core_guard_t;

static void core_guard_tramp(void *arg)
{
   core_guard_t *g = arg;
   jit_t *jit = rt_island_model_jit(g->m);
   jit_batch_ctx_t batch;
   jit_batch_begin(jit, &batch);
   core_batch_args = batch.args;
   core_jit = jit;
   g->ok = (*g->fn)(g->m, g->mgr, g->arg);
   core_batch_args = NULL;
   core_jit = NULL;
   jit_batch_end(&batch);
}

static bool core_run_guarded(rt_model_t *m, rt_svcore_mgr_t *mgr,
                             bool (*fn)(rt_model_t *, rt_svcore_mgr_t *, void *),
                             void *arg)
{
   if (core_batch_args != NULL && !core_unguarded)
      return (*fn)(m, mgr, arg);

   jit_scalar_t *saved_args = core_batch_args;
   tlab_t       *saved_tlab = core_tlab;
   jit_t        *saved_jit  = core_jit;
   const bool    saved_unguarded = core_unguarded;

   tlab_t *tlab = rt_svsim_model_tlab(m), null_tlab;
   if (tlab == NULL) {
      null_tlab = jit_null_tlab(rt_island_model_jit(m));
      tlab = &null_tlab;
   }

   core_guard_t g = { .fn = fn, .m = m, .mgr = mgr, .arg = arg, .ok = false };
   core_tlab = tlab;
   core_unguarded = false;
   const bool ran = jit_run_guarded(rt_island_model_jit(m), core_guard_tramp, &g);
   core_batch_args = saved_args;
   core_tlab = saved_tlab;
   core_jit = saved_jit;
   core_unguarded = saved_unguarded;
   if (tlab != &null_tlab && (tlab->alloc != 0 || tlab->mem_dirty != 0))
      tlab_reset(tlab);
   return ran && g.ok;
}

static bool core_run_fast(rt_model_t *m, rt_svcore_mgr_t *mgr,
                          bool (*fn)(rt_model_t *, rt_svcore_mgr_t *, void *),
                          void *arg)
{
   if (core_batch_args != NULL)
      return (*fn)(m, mgr, arg) && !core_trap_hit;

   if (likely(mgr != NULL && mgr->all_native_no_trap)) {
      jit_scalar_t args[16];
      jit_t *jit = rt_island_model_jit(m);
      tlab_t *tlab = rt_svsim_model_tlab(m), null_tlab;
      if (tlab == NULL) {
         null_tlab = jit_null_tlab(jit);
         tlab = &null_tlab;
      }
      core_batch_args = args;
      core_tlab = tlab;
      core_jit = jit;
      core_unguarded = true;
      core_trap_hit = false;
      const bool ok = (*fn)(m, mgr, arg);
      const bool trapped = core_trap_hit;
      core_trap_hit = false;
      core_unguarded = false;
      core_batch_args = NULL;
      core_tlab = NULL;
      core_jit = NULL;
      if (tlab != &null_tlab && (tlab->alloc != 0 || tlab->mem_dirty != 0))
         tlab_reset(tlab);
      return ok && !trapped;
   }

   return core_run_guarded(m, mgr, fn, arg);
}

////////////////////////////////////////////////////////////////////////////////
// 4-State Conversion: rt_signal_t <-> (a, b) uint64_t Planes

static inline uint64_t get_packed_bits(const uint64_t *src, uint32_t nw,
                                       uint32_t lo, uint32_t count)
{
   const uint32_t w = lo >> 6;
   const uint32_t sh = lo & 63u;
   uint64_t v = (w < nw) ? (src[w] >> sh) : 0;
   if (sh != 0 && sh + count > 64u && w + 1u < nw)
      v |= src[w + 1u] << (64u - sh);
   return v & width_mask64(count);
}

static void read_signal_to_ab_ex(const rt_signal_t *sig, int32_t sig_off,
                                 uint32_t width, uint32_t nwords,
                                 bool two_state, bool is_vhdl,
                                 bool is_scalar_int,
                                 uint64_t *dst_a, uint64_t *dst_b)
{
   memset(dst_a, 0, nwords * sizeof(uint64_t));
   memset(dst_b, 0, nwords * sizeof(uint64_t));

   if (sig == NULL)
      return;

   if (unlikely(is_scalar_int)) {
      const uint32_t sz = sig->nexus.size > 0
         ? sig->nexus.size : sig->shared.size;
      const uint8_t *src = sig->shared.data + (size_t)sig_off * sz;
      uint64_t v = 0;
      if (sz == 1)      v = *(const uint8_t *)src;
      else if (sz == 2) { uint16_t t; memcpy(&t, src, 2); v = t; }
      else if (sz == 4) { uint32_t t; memcpy(&t, src, 4); v = t; }
      else if (sz == 8) { memcpy(&v, src, 8); }
      dst_a[0] = v & word_mask(width, 0);
      dst_b[0] = 0;
      return;
   }

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool is4 = (sig->shared.flags & SIG_F_PACKED4) != 0;
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = is4 ? src_a + sig_nw : NULL;

      if (sig_off == 0 && width == sig_w) {
         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t wm = word_mask(width, w);
            uint64_t av = src_a[w] & wm;
            uint64_t bv = src_b != NULL ? (src_b[w] & wm) : 0;
            if (two_state) {
               av &= ~bv;
               bv = 0;
            }
            dst_a[w] = av;
            dst_b[w] = bv;
         }
         return;
      }

      const uint32_t lo = sig_w - ((uint32_t)sig_off + width);
      for (uint32_t w = 0; w < nwords; w++) {
         const uint32_t cnt = MIN(64u, width - w * 64u);
         uint64_t av = get_packed_bits(src_a, sig_nw, lo + w * 64u, cnt);
         uint64_t bv = src_b != NULL
            ? get_packed_bits(src_b, sig_nw, lo + w * 64u, cnt) : 0;
         if (two_state) {
            av &= ~bv;
            bv = 0;
         }
         dst_a[w] = av;
         dst_b[w] = bv;
      }
      return;
   }

   // Byte-per-bit, MSB-first
   static const uint8_t std_map_sv[9]   = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   static const uint8_t std_map_vhdl[9] = { 2, 3, 0, 1, 3, 3, 0, 1, 3 };
   const uint8_t *std_map = is_vhdl ? std_map_vhdl : std_map_sv;
   const bool is_std = (sig->shared.flags & SIG_F_STD_LOGIC) != 0
      || (is_vhdl && !two_state && !is_scalar_int);
   const uint8_t *src = sig->shared.data + sig_off;

   uint32_t i = 0;
   if (!is_std) {
      const uint64_t gather = UINT64_C(0x8040201008040201);
      const uint64_t ones   = UINT64_C(0x0101010101010101);
      for (; i + 8u <= width; i += 8u, src += 8) {
         uint64_t x;
         memcpy(&x, src, sizeof(x));
         uint64_t ra = ((x & ones) * gather) >> 56;
         uint64_t rb = (((x >> 1) & ones) * gather) >> 56;
         if (two_state) {
            ra &= ~rb;
            rb = 0;
         }
         const uint32_t lo = width - 8u - i;
         const uint32_t dw = lo >> 6, sh = lo & 63u;
         dst_a[dw] |= ra << sh;
         dst_b[dw] |= rb << sh;
         if (sh > 56u) {
            dst_a[dw + 1u] |= ra >> (64u - sh);
            dst_b[dw + 1u] |= rb >> (64u - sh);
         }
      }
   }
   for (; i < width; i++) {
      uint8_t v = *src++;
      v = is_std ? (v < 9 ? std_map[v] : 3) : (v & 3u);
      uint64_t av = v & 1u;
      uint64_t bv = (v >> 1) & 1u;
      if (two_state) {
         av &= ~bv;
         bv = 0;
      }
      const uint32_t dbit = width - 1u - i;
      const uint32_t dw = dbit >> 6;
      dst_a[dw] |= av << (dbit & 63u);
      dst_b[dw] |= bv << (dbit & 63u);
   }
}

static inline void read_signal_to_ab(const rt_signal_t *sig, int32_t sig_off,
                                     uint32_t width, uint32_t nwords,
                                     bool two_state,
                                     uint64_t *dst_a, uint64_t *dst_b)
{
   read_signal_to_ab_ex(sig, sig_off, width, nwords, two_state, false, false,
                        dst_a, dst_b);
}

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
static inline uint64_t scatter_byte_msb(uint8_t v)
{
   const uint64_t rep = (uint64_t)v * UINT64_C(0x0101010101010101);
   const uint64_t m = rep & UINT64_C(0x0102040810204080);
   return ((m + UINT64_C(0x7f7f7f7f7f7f7f7f)) >> 7)
      & UINT64_C(0x0101010101010101);
}
#endif

static inline void encode_u64_msb(uint64_t aw, uint64_t bw, uint32_t width,
                                  bool is_std, bool is_vhdl, uint8_t *dst)
{
   static const uint8_t to_std_sv[4]   = { 2, 3, 4, 1 };
   static const uint8_t to_std_vhdl[4] = { 2, 3, 0, 1 };
   const uint8_t *to_std = is_vhdl ? to_std_vhdl : to_std_sv;
   if (likely(!is_std)) {
      uint32_t rem = width;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      if (bw == 0) {
         while (rem >= 8u) {
            rem -= 8u;
            const uint64_t out = scatter_byte_msb((uint8_t)(aw >> rem));
            memcpy(dst, &out, 8);
            dst += 8;
         }
         while (rem-- > 0)
            *dst++ = (uint8_t)((aw >> rem) & 1u);
         return;
      }
      while (rem >= 8u) {
         rem -= 8u;
         const uint64_t out = scatter_byte_msb((uint8_t)(aw >> rem))
            | (scatter_byte_msb((uint8_t)(bw >> rem)) << 1);
         memcpy(dst, &out, 8);
         dst += 8;
      }
#endif
      while (rem-- > 0)
         *dst++ = (uint8_t)(((aw >> rem) & 1u) | (((bw >> rem) & 1u) << 1));
   }
   else {
      for (uint32_t bit = width; bit-- > 0; ) {
         const uint8_t v = (uint8_t)(((aw >> bit) & 1u)
                                     | (((bw >> bit) & 1u) << 1));
         *dst++ = to_std[v];
      }
   }
}

static void encode_ab_to_bytes(const uint64_t *a, const uint64_t *b,
                               uint32_t width, uint32_t nwords,
                               bool two_state, bool is_std, bool is_vhdl,
                               uint8_t *dst)
{
   for (uint32_t w = nwords; w-- > 0; ) {
      const uint32_t bits = (w == nwords - 1u) ? ((width - 1u) % 64u) + 1u : 64u;
      encode_u64_msb(a[w], two_state ? 0 : b[w], bits, is_std, is_vhdl, dst);
      dst += bits;
   }
}

static bool publish_ab_to_signal_ex(rt_model_t *m, rt_signal_t *sig,
                                    int32_t sig_off, const uint64_t *a,
                                    const uint64_t *b, uint32_t width,
                                    uint32_t nwords, bool two_state,
                                    bool is_vhdl, bool vhdl_sched,
                                    bool is_scalar_int, bool in_reset)
{
   if (sig == NULL)
      return false;

   if (unlikely(is_scalar_int)) {
      const uint32_t sz = sig->nexus.size > 0
         ? sig->nexus.size : sig->shared.size;
      uint8_t buf[8];
      const uint64_t v = a[0] & word_mask(width, 0);
      if (sz == 1)      buf[0] = (uint8_t)v;
      else if (sz == 2) { uint16_t t = (uint16_t)v; memcpy(buf, &t, 2); }
      else if (sz == 4) { uint32_t t = (uint32_t)v; memcpy(buf, &t, 4); }
      else if (sz == 8) { memcpy(buf, &v, 8); }
      const bool diff = memcmp(sig->shared.data + (size_t)sig_off * sz,
                               buf, sz) != 0;
      const bool need_drv = !vhdl_sched
         && !(sig->shared.flags & SIG_F_PACKED)
         && rt_model_sig_needs_driving_pub(sig);
      if ((vhdl_sched || need_drv) && model_can_create_delta(m)) {
         if (diff || ((vhdl_sched || need_drv) && !in_reset)) {
            sched_island_publish(m, sig, buf, sig_off, 1);
            return true;
         }
         return false;
      }
      if (diff || need_drv) {
         if (need_drv)
            deposit_signal_driving(m, sig, buf, sig_off, 1);
         else
            deposit_signal(m, sig, buf, sig_off, 1);
         return diff;
      }
      return false;
   }

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool is4 = (sig->shared.flags & SIG_F_PACKED4) != 0;
      const uint64_t *cur_a = (const uint64_t *)sig->shared.data;
      const uint64_t *cur_b = is4 ? cur_a + sig_nw : NULL;

      if (sig_off == 0 && width == sig_w) {
         bool same = true;
         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t wm = word_mask(width, w);
            const uint64_t av = a[w] & wm;
            const uint64_t bv = two_state ? 0 : (b[w] & wm);
            if ((cur_a[w] & wm) != av
                || (cur_b != NULL && (cur_b[w] & wm) != bv)) {
               same = false;
               break;
            }
         }
         if (same)
            return false;
      }

      if (vhdl_sched && model_can_create_delta(m)) {
         uint8_t sbuf[256];
         uint8_t *bytes = width <= sizeof(sbuf) ? sbuf : xmalloc(width);
         encode_ab_to_bytes(a, b, width, nwords, two_state, false, is_vhdl,
                            bytes);
         sched_island_publish(m, sig, bytes, sig_off, width);
         if (bytes != sbuf)
            free(bytes);
         return true;
      }

      const uint32_t flags = two_state ? PACK_SRC_VEC2 : 0;
      if (nwords == 1)
         rt_island_deposit_packed(m, sig, (uint32_t)sig_off, width,
                                  a[0], two_state ? 0 : b[0],
                                  flags | PACK_SRC_SCALAR);
      else
         rt_island_deposit_packed(m, sig, (uint32_t)sig_off, width,
                                  (uint64_t)(uintptr_t)a,
                                  two_state ? 0 : (uint64_t)(uintptr_t)b,
                                  flags);
      return true;
   }

   const bool is_std = (sig->shared.flags & SIG_F_STD_LOGIC) != 0
      || (is_vhdl && !two_state && !is_scalar_int);
   uint8_t sbuf[256];
   uint8_t *bytes = width <= sizeof(sbuf) ? sbuf : xmalloc(width);
   encode_ab_to_bytes(a, b, width, nwords, two_state, is_std, is_vhdl, bytes);

   const bool need_drv = !vhdl_sched
      && !(sig->shared.flags & SIG_F_PACKED)
      && rt_model_sig_needs_driving_pub(sig);
   bool deposited = false;
   const bool diff = memcmp(sig->shared.data + sig_off, bytes, width) != 0;
   if ((vhdl_sched || need_drv) && model_can_create_delta(m)) {
      if (diff || ((vhdl_sched || need_drv) && !in_reset)) {
         sched_island_publish(m, sig, bytes, sig_off, width);
         deposited = true;
      }
   }
   else if (diff || need_drv) {
      if (need_drv)
         deposit_signal_driving(m, sig, bytes, sig_off, width);
      else
         deposit_signal(m, sig, bytes, sig_off, width);
      deposited = diff;
   }

   if (bytes != sbuf)
      free(bytes);
   return deposited;
}

static inline bool publish_ab_to_signal(rt_model_t *m, rt_signal_t *sig,
                                        int32_t sig_off, const uint64_t *a,
                                        const uint64_t *b, uint32_t width,
                                        uint32_t nwords, bool two_state)
{
   return publish_ab_to_signal_ex(m, sig, sig_off, a, b, width, nwords,
                                  two_state, false, false, false, false);
}

static bool publish_ab_to_writable_signal(rt_model_t *m, rt_signal_t *sig,
                                          int32_t sig_off, const uint64_t *a,
                                          const uint64_t *b, uint32_t width,
                                          uint32_t nwords, bool two_state,
                                          bool is_proc_var,
                                          bool *blocked_by_force_out)
{
   if (sig == NULL)
      return false;

   if (sig->shared.flags & SIG_F_PACKED)
      return rt_svcore_publish_writable_signal(
         m, sig, sig_off, a, b, NULL, width, nwords, two_state, is_proc_var,
         blocked_by_force_out);

   const bool is_std = (sig->shared.flags & SIG_F_STD_LOGIC) != 0;
   uint8_t sbuf[256];
   uint8_t *bytes = width <= sizeof(sbuf) ? sbuf : xmalloc(width);
   encode_ab_to_bytes(a, b, width, nwords, two_state, is_std, false, bytes);

   const bool pub = rt_svcore_publish_writable_signal(
      m, sig, sig_off, a, b, bytes, width, nwords, two_state, is_proc_var,
      blocked_by_force_out);

   if (bytes != sbuf)
      free(bytes);
   return pub;
}

////////////////////////////////////////////////////////////////////////////////
// Region State Operations

static void update_input_xbit(core_rt_region_t *reg, uint32_t idx, bool now_x)
{
   const uint32_t xb = reg->d.inputs[idx].x_bit;
   if (xb == CORE_NO_SLOT || reg->n_x_slots == 0)
      return;
   const uint32_t bkt = xb < reg->n_x_slots ? xb : (reg->n_x_slots - 1u);
   const bool was_x = reg->in_has_x[idx] != 0;
   if (now_x == was_x)
      return;
   reg->in_has_x[idx] = now_x ? 1 : 0;
   if (now_x) {
      reg->in_x_bucket_cnt[bkt]++;
      reg_xbit_set(reg, bkt);
   }
   else {
      assert(reg->in_x_bucket_cnt[bkt] > 0);
      if (--reg->in_x_bucket_cnt[bkt] == 0)
         xbit_clear(reg, bkt);
   }
}

static inline bool reg_has_dirty_banks(const core_rt_region_t *reg)
{
   if (likely(reg->bank_mask_ok))
      return (reg->ff_dirty_mask[0] | reg->ff_dirty_mask[1]
              | reg->ff_dirty_mask[2] | reg->ff_dirty_mask[3]
              | reg->mw_dirty_mask | reg->mw_last_en_mask) != 0;
   if (likely(reg->bank_dyn_mask_ok)) {
      uint64_t acc = reg->mw_dirty_mask | reg->mw_last_en_mask;
      if (acc != 0)
         return true;
      for (uint32_t w = 0; w < reg->ff_mask_words; w++)
         acc |= reg->ff_dirty_words[w];
      return acc != 0;
   }
   return reg->n_dirty_banks != 0;
}

static inline void set_ff_bank_dirty(core_rt_region_t *reg, uint32_t b)
{
   if (likely(reg->bank_mask_ok)) {
      reg->ff_dirty_mask[b >> 6] |= UINT64_C(1) << (b & 63u);
      return;
   }
   if (likely(reg->bank_dyn_mask_ok)) {
      reg->ff_dirty_words[b >> 6] |= UINT64_C(1) << (b & 63u);
      return;
   }
   if (!reg->ff_bank_dirty[b]) {
      reg->ff_bank_dirty[b] = 1;
      reg->n_dirty_banks++;
   }
}

static inline void clear_ff_bank_dirty(core_rt_region_t *reg, uint32_t b)
{
   if (likely(reg->bank_mask_ok)) {
      reg->ff_dirty_mask[b >> 6] &= ~(UINT64_C(1) << (b & 63u));
      return;
   }
   if (likely(reg->bank_dyn_mask_ok)) {
      reg->ff_dirty_words[b >> 6] &= ~(UINT64_C(1) << (b & 63u));
      return;
   }
   if (reg->ff_bank_dirty[b]) {
      reg->ff_bank_dirty[b] = 0;
      reg->n_dirty_banks--;
   }
}

static inline void set_mw_bank_dirty(core_rt_region_t *reg, uint32_t m)
{
   if (likely(reg->bank_mask_ok || reg->bank_dyn_mask_ok)) {
      reg->mw_dirty_mask |= UINT64_C(1) << m;
      return;
   }
   if (!reg->mw_bank_dirty[m]) {
      if (!reg->mw_bank_last_en[m])
         reg->n_dirty_banks++;
      reg->mw_bank_dirty[m] = 1;
   }
}

static inline void clear_mw_bank_dirty(core_rt_region_t *reg, uint32_t m)
{
   if (likely(reg->bank_mask_ok || reg->bank_dyn_mask_ok)) {
      reg->mw_dirty_mask &= ~(UINT64_C(1) << m);
      return;
   }
   if (reg->mw_bank_dirty[m]) {
      reg->mw_bank_dirty[m] = 0;
      if (!reg->mw_bank_last_en[m])
         reg->n_dirty_banks--;
   }
}

static inline void set_mw_bank_last_en(core_rt_region_t *reg, uint32_t m, uint8_t v)
{
   if (likely(reg->bank_mask_ok || reg->bank_dyn_mask_ok)) {
      const uint64_t bit = UINT64_C(1) << m;
      if (v) reg->mw_last_en_mask |= bit;
      else   reg->mw_last_en_mask &= ~bit;
      return;
   }
   if (reg->mw_bank_last_en[m] != v) {
      reg->mw_bank_last_en[m] = v;
      if (!reg->mw_bank_dirty[m]) {
         if (v) reg->n_dirty_banks++;
         else   reg->n_dirty_banks--;
      }
   }
}

static inline void mark_dirty_banks(core_rt_region_t *reg,
                                    uint32_t ff_off, uint32_t ff_cnt,
                                    uint32_t mw_off, uint32_t mw_cnt)
{
   const uint32_t *pool = reg->d.u32_pool;
   for (uint32_t i = 0; i < ff_cnt; i++)
      set_ff_bank_dirty(reg, pool[ff_off + i]);
   for (uint32_t i = 0; i < mw_cnt; i++)
      set_mw_bank_dirty(reg, pool[mw_off + i]);
}

static inline void bump_b_epoch_any(core_rt_region_t *reg)
{
   const uint64_t e = ++reg->b_epoch;
   reg->b_chg_ring[e & 63u] = UINT16_MAX;
   reg->b_bloom_mask = 0;
   reg->b_bloom_gen++;
}

static inline void bump_xbit_b_epoch(core_rt_region_t *reg, uint32_t xb)
{
   if (reg->n_x_slots == 0)
      return;
   const uint32_t bkt = xb < reg->n_x_slots ? xb : (reg->n_x_slots - 1u);
   const uint64_t e = ++reg->b_epoch;
   reg->xbit_b_epoch[bkt] = e;
   reg->b_chg_ring[e & 63u] = (uint16_t)bkt;
   reg->b_bloom_mask |= (UINT64_C(1) << (bkt & 63u));
   if (unlikely((e & 4095u) == 0
                && __builtin_popcountll(reg->b_bloom_mask) >= 48)) {
      reg->b_bloom_mask = 0;
      reg->b_bloom_gen++;
   }
}

static inline void mgr_enqueue_dirty(core_rt_region_t *reg)
{
   reg->dirty = true;
   rt_svcore_mgr_t *mgr = reg->mgr;
   if (!reg->in_dirty_q) {
      reg->in_dirty_q = true;
      APUSH(mgr->dirty_regs, reg);
   }
   mgr->any_dirty = true;
}

static inline void mgr_enqueue_trig(core_rt_region_t *reg)
{
   rt_svcore_mgr_t *mgr = reg->mgr;
   if (!reg->in_trig_q) {
      reg->in_trig_q = true;
      APUSH(mgr->trig_regs, reg);
   }
   mgr->any_trigs = true;
}

static inline void mgr_enqueue_commit(core_rt_region_t *reg)
{
   rt_svcore_mgr_t *mgr = reg->mgr;
   if (!reg->in_commit_q) {
      reg->in_commit_q = true;
      APUSH(mgr->commit_regs, reg);
   }
   mgr->any_commits = true;
}

static inline void mgr_enqueue_viol(core_rt_region_t *reg)
{
   rt_svcore_mgr_t *mgr = reg->mgr;
   if (!reg->in_viol_q) {
      reg->in_viol_q = true;
      APUSH(mgr->viol_regs, reg);
   }
   mgr->any_viol_pending = true;
}

static inline bool viol_slot_def1(const core_rt_region_t *reg, uint32_t slot)
{
   return slot != CORE_NO_SLOT
      && ((reg->state_a[slot] & ~reg->state_b[slot]) & 1u) != 0;
}

static inline void note_comb_viols_eval(core_rt_region_t *reg)
{
   if (likely(!reg->has_comb_viols))
      return;
   const core_desc_view_t *d = &(reg->d);
   const uint32_t nv = d->hdr->n_viols;
   for (uint32_t i = 0; i < nv; i++) {
      const core_desc_viol_t *vl = &(d->viols[i]);
      if (vl->flags & CORE_VIOL_F_IS_SEQ)
         continue;
      const bool cur = (vl->flags & CORE_VIOL_F_COND_CONST1)
         || viol_slot_def1(reg, vl->cond_slot);
      if (!cur)
         reg->comb_viol_saw_zero[i] = 1;
   }
   mgr_enqueue_viol(reg);
}

static uint64_t hash_viol_sens(const core_rt_region_t *reg,
                               const core_desc_viol_t *vl)
{
   const core_desc_view_t *d = &(reg->d);
   uint64_t h = UINT64_C(14695981039346656037);
   for (uint32_t k = 0; k < vl->sens_count; k++) {
      const core_slot_range_t *sr = &(d->slot_ranges[vl->sens_off + k]);
      for (uint32_t w = 0; w < sr->nwords; w++) {
         h ^= reg->state_a[sr->slot + w];
         h *= UINT64_C(1099511628211);
         h ^= reg->state_b[sr->slot + w];
         h *= UINT64_C(1099511628211);
      }
   }
   return h;
}

static const char *viol_message(const core_desc_viol_t *vl)
{
   const bool is_case = (vl->flags & CORE_VIOL_F_IS_CASE) != 0;
   switch ((core_viol_kind_t)vl->kind) {
   case CORE_VIOL_UNIQUE_NONE:
      return is_case
         ? "unique case violation: no case item matches and there is no default"
         : "unique if violation: no condition matches and there is no else";
   case CORE_VIOL_UNIQUE_MULTI:
      return is_case
         ? "unique case violation: more than one case item matches"
         : "unique if violation: more than one condition matches";
   case CORE_VIOL_UNIQUE0_MULTI:
      return is_case
         ? "unique0 case violation: more than one case item matches"
         : "unique0 if violation: more than one condition matches";
   case CORE_VIOL_PRIORITY_NONE:
      return is_case
         ? "priority case violation: no case item matches and there is no default"
         : "priority if violation: no condition matches and there is no else";
   }
   return "unique case violation";
}

static inline void queue_prod_astars(core_rt_region_t *reg,
                                     const uint32_t *pool,
                                     uint32_t lo, uint32_t hi)
{
   for (uint32_t k = lo; k < hi; k++) {
      const uint32_t ai = pool[k];
      if (reg->astar_unfired[ai] && !reg->astar_queued[ai]) {
         reg->astar_queued[ai] = 1;
         APUSH(reg->dirty_astars, ai);
      }
   }
}

static __attribute__((noinline)) void wdirty_mark_slot_slow(core_rt_region_t *reg,
                                                           uint32_t slot)
{
   const uint32_t wi = slot >> 6;
   const uint64_t bit = UINT64_C(1) << (slot & 63u);
   if ((reg->wdirty_bmap[wi] & bit) == 0) {
      reg->wdirty_bmap[wi] |= bit;
      const uint32_t c = reg->wdirty_list[0] + 1u;
      reg->wdirty_list[c] = slot;
      reg->wdirty_list[0] = c;
      if (reg->slot_pub != NULL && reg->slot_pub[slot] != 0)
         reg->out_pub_dirty = true;
   }
}

static inline void wdirty_mark_slot(core_rt_region_t *reg, uint32_t slot)
{
   if (likely(reg->wdirty_bmap == NULL))
      return;
   wdirty_mark_slot_slow(reg, slot);
}

static inline void clear_wdirty(core_rt_region_t *reg)
{
   if (reg->wdirty_list == NULL)
      return;
   const uint32_t cnt = reg->wdirty_list[0];
   for (uint32_t k = 1; k <= cnt; k++)
      reg->wdirty_bmap[reg->wdirty_list[k] >> 6] = 0;
   reg->wdirty_list[0] = 0;
}

static bool vhdl_input_clean(rt_model_t *m, const core_rt_region_t *reg,
                             uint32_t i);
static inline void vhdl_mark_delta_chg_in(core_rt_region_t *reg, uint32_t idx)
{
   if (likely(!reg->is_vhdl))
      return;
   if (unlikely(reg->in_delta_chg == NULL))
      reg->in_delta_chg = xcalloc_array(MAX(1u, reg->d.hdr->n_inputs), 1);
   if (!reg->in_delta_chg[idx]) {
      reg->in_delta_chg[idx] = 1;
      APUSH(reg->delta_chg_ins, idx);
   }
}

static inline void vhdl_clear_delta_chg(core_rt_region_t *reg)
{
   if (likely(!reg->is_vhdl))
      return;
   if (reg->in_delta_chg != NULL) {
      for (unsigned i = 0; i < reg->delta_chg_ins.count; i++)
         reg->in_delta_chg[reg->delta_chg_ins.items[i]] = 0;
   }
   reg->delta_chg_ins.count = 0;
}

static inline bool region_has_triggered_vhdl_dom(const core_rt_region_t *reg)
{
   if (reg->vhdl_clk_dom != NULL) {
      for (unsigned ti = 0; ti < reg->triggered_clks.count; ti++) {
         if (reg->vhdl_clk_dom[reg->triggered_clks.items[ti]])
            return true;
      }
   }
   if (reg->vhdl_arst_dom != NULL) {
      for (unsigned ti = 0; ti < reg->triggered_arst_x.count; ti++) {
         if (reg->vhdl_arst_dom[reg->triggered_arst_x.items[ti]])
            return true;
      }
      for (unsigned ti = 0; ti < reg->pending_arsts.count; ti++) {
         if (reg->vhdl_arst_dom[reg->pending_arsts.items[ti]])
            return true;
      }
      for (unsigned ti = 0; ti < reg->pending_arst_xp.count; ti++) {
         if (reg->vhdl_arst_dom[reg->pending_arst_xp.items[ti]])
            return true;
      }
   }
   return false;
}

static void vhdl_core_demote(rt_model_t *m, core_rt_region_t *reg);

static inline void queue_input_clk_doms(core_rt_region_t *reg, uint32_t idx,
                                        const core_desc_io_t *io)
{
   reg->clk_in_changed = true;
   if (unlikely(reg->clk_check_all || reg->has_unmapped_prim_clk
                || (io->flags & CORE_IO_WR_PROC) != 0)) {
      reg->clk_check_all = true;
      return;
   }
   const uint32_t off = reg->in_dom_clk_off[idx];
   const uint32_t cnt = reg->in_dom_clk_cnt[idx];
   for (uint32_t k = 0; k < cnt; k++) {
      const uint32_t di = reg->in_dom_clk_pool.items[off + k];
      if (!reg->prim_clk_dirty[di]) {
         reg->prim_clk_dirty[di] = 1;
         APUSH(reg->dirty_prim_clks, di);
      }
   }
}

static inline void queue_input_arst_doms(core_rt_region_t *reg, uint32_t idx,
                                         const core_desc_io_t *io)
{
   reg->rst_in_changed = true;
   if (unlikely(reg->rst_check_all || reg->has_unmapped_prim_arst
                || (io->flags & CORE_IO_WR_PROC) != 0)) {
      reg->rst_check_all = true;
      return;
   }
   const uint32_t off = reg->in_dom_arst_off[idx];
   const uint32_t cnt = reg->in_dom_arst_cnt[idx];
   for (uint32_t k = 0; k < cnt; k++) {
      const uint32_t di = reg->in_dom_arst_pool.items[off + k];
      if (!reg->prim_arst_dirty[di]) {
         reg->prim_arst_dirty[di] = 1;
         APUSH(reg->dirty_prim_arsts, di);
      }
   }
}

static inline void clear_prim_dom_queues(core_rt_region_t *reg)
{
   reg->clk_in_changed = false;
   reg->rst_in_changed = false;
   reg->clk_check_all = false;
   reg->rst_check_all = false;
   for (unsigned k = 0; k < reg->dirty_prim_clks.count; k++)
      reg->prim_clk_dirty[reg->dirty_prim_clks.items[k]] = 0;
   reg->dirty_prim_clks.count = 0;
   for (unsigned k = 0; k < reg->dirty_prim_arsts.count; k++)
      reg->prim_arst_dirty[reg->dirty_prim_arsts.items[k]] = 0;
   reg->dirty_prim_arsts.count = 0;
}

static inline void apply_input_changed(core_rt_region_t *reg, uint32_t idx,
                                       const core_desc_io_t *io,
                                       uint64_t *sa, uint64_t *sb_p,
                                       bool changed, bool b_changed,
                                       uint64_t any_b)
{
   if (b_changed) {
      if (io->x_bit != CORE_NO_SLOT)
         bump_xbit_b_epoch(reg, io->x_bit);
      else
         bump_b_epoch_any(reg);
   }

   if (changed) {
      if (unlikely((io->flags & CORE_IO_WR_PROC) != 0)
          && !reg->mgr->in_reset
          && io->prod_idx < reg->d.hdr->n_outputs) {
         const core_desc_io_t *oio = &(reg->d.outputs[io->prod_idx]);
         if (oio->slot != CORE_NO_SLOT) {
            const uint32_t nw = io->nwords;
            memcpy(reg->state_a + oio->slot, sa, nw * sizeof(uint64_t));
            memcpy(reg->state_b + oio->slot, sb_p, nw * sizeof(uint64_t));
            if (unlikely(reg->wdirty_bmap != NULL)) {
               for (uint32_t w = 0; w < nw; w++)
                  wdirty_mark_slot(reg, oio->slot + w);
            }
            if (oio->prod_kind == CORE_PROD_FF) {
               const uint32_t bi = oio->prod_idx;
               set_ff_bank_dirty(reg, bi);
               if (any_b != 0) {
                  const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[bi]);
                  reg_unit_xbit_put(reg, reg->ff_cur_has_x, bi, bk->x_bit, true);
                  bump_xbit_b_epoch(reg, bk->x_bit);
               }
            }
            else if (oio->prod_kind == CORE_PROD_STEP
                     && reg->d.hdr->step_gating_ok) {
               core_smask_set(reg->dirty_steps, oio->prod_idx, reg->smw);
            }
         }
      }
      if (io->flags & CORE_IO_CLOCK)
         queue_input_clk_doms(reg, idx, io);
      if (io->flags & CORE_IO_ASYNC_RST)
         queue_input_arst_doms(reg, idx, io);
      if (reg->d.hdr->step_gating_ok)
         desc_smask_or(reg->dirty_steps, reg->d.u64_pool, io->dirty_steps);
      mark_dirty_banks(reg, io->cons_ff_off, io->cons_ff_count,
                       io->cons_mw_off, io->cons_mw_count);
      if (unlikely(reg->n_unfired_astars > 0 && reg->in_astar_off != NULL)) {
         const uint32_t lo = reg->in_astar_off[idx];
         const uint32_t hi = reg->in_astar_off[idx + 1];
         if (unlikely(lo < hi))
            queue_prod_astars(reg, reg->in_astar_pool, lo, hi);
      }
      if (reg->in_feeds_out[idx] && !reg->in_changed[idx]) {
         reg->in_changed[idx] = 1;
         APUSH(reg->changed_ins, idx);
         reg->out_pub_dirty = true;
      }
   }
}

static uint8_t vhdl_classify_raw_bytes(const uint8_t *data, uint32_t width)
{
   uint8_t cls = 0;
   for (uint32_t k = 0; k < width; k++) {
      const uint8_t v = data[k];
      if (v == 2u || v == 3u)
         continue;
      if (v == 0u || v == 1u)
         cls = 1;
      else
         return 2;
   }
   return cls;
}

static void vhdl_sync_sig(rt_model_t *m, const rt_signal_t *sig);

static uint8_t vhdl_classify_sig_nosync(const rt_signal_t *sig,
                                        int32_t off, uint32_t width,
                                        uint32_t flags)
{
   if (sig == NULL)
      return 2;
   if ((flags & (CORE_VS_SCALAR_INT | CORE_VS_TWO_STATE)) != 0)
      return 0;
   if ((sig->shared.flags & SIG_F_PACKED) != 0) {
      if ((sig->shared.flags & SIG_F_PACKED4) == 0)
         return 0;
      const uint32_t nwords = core_nwords(width);
      uint64_t sa[16], sb[16];
      uint64_t *ta = sa, *tb = sb;
      if (nwords > ARRAY_LEN(sa)) {
         ta = xmalloc_array(nwords, sizeof(uint64_t));
         tb = xmalloc_array(nwords, sizeof(uint64_t));
      }
      read_signal_to_ab_ex(sig, off, width, nwords, false,
                           (flags & CORE_VS_SV_LOGIC) == 0, false, ta, tb);
      uint64_t any_b = 0;
      for (uint32_t w = 0; w < nwords; w++) any_b |= tb[w];
      if (ta != sa) { free(ta); free(tb); }
      return any_b != 0 ? 1 : 0;
   }
   const uint8_t *data = sig->shared.data + off;
   if ((flags & CORE_VS_SV_LOGIC) && !(sig->shared.flags & SIG_F_STD_LOGIC)) {
      for (uint32_t i = 0; i < width; i++)
         if ((data[i] & 3u) > 1u)
            return 1;
      return 0;
   }
   return vhdl_classify_raw_bytes(data, width);
}

static inline uint8_t vhdl_classify_sig(rt_model_t *m, const rt_signal_t *sig,
                                        int32_t off, uint32_t width,
                                        uint32_t flags)
{
   vhdl_sync_sig(m, sig);
   return vhdl_classify_sig_nosync(sig, off, width, flags);
}

static bool vhdl_sig_raw_tier_b(rt_model_t *m, const rt_signal_t *sig,
                                int32_t off, uint32_t width, uint32_t flags)
{
   return vhdl_classify_sig(m, sig, off, width, flags) == 2;
}

static uint8_t read_and_classify_vhdl_std_bytes(const uint8_t *src,
                                                uint32_t width, uint32_t nwords,
                                                bool two_state,
                                                uint64_t *dst_a, uint64_t *dst_b)
{
   static const uint8_t std_map_vhdl[9] = { 2, 3, 0, 1, 3, 3, 0, 1, 3 };
   memset(dst_a, 0, (size_t)nwords * sizeof(uint64_t));
   memset(dst_b, 0, (size_t)nwords * sizeof(uint64_t));
   uint8_t cls = 0;
   for (uint32_t i = 0; i < width; i++) {
      const uint8_t raw = src[i];
      if (likely(raw == 2u || raw == 3u)) {
         const uint32_t dbit = width - 1u - i;
         dst_a[dbit >> 6] |= (uint64_t)(raw & 1u) << (dbit & 63u);
         continue;
      }
      if (raw == 0u || raw == 1u)
         cls = 1;
      else
         return 2;
      uint8_t v = std_map_vhdl[raw];
      uint64_t av = v & 1u;
      uint64_t bv = (v >> 1) & 1u;
      if (two_state) {
         av &= ~bv;
         bv = 0;
      }
      const uint32_t dbit = width - 1u - i;
      const uint32_t dw = dbit >> 6;
      const uint32_t sh = dbit & 63u;
      dst_a[dw] |= av << sh;
      dst_b[dw] |= bv << sh;
   }
   return cls;
}

static bool ingest_one_input(core_rt_region_t *reg, uint32_t idx)
{
   const core_desc_io_t *io = &(reg->d.inputs[idx]);
   if (io->slot == CORE_NO_SLOT)
      return false;

   const core_sig_bind_t *sb = &(reg->in_sigs[idx]);
   if (sb->sig == NULL)
      return false;

   const bool ts = reg->two_state_mode || (io->flags & CORE_IO_TWO_STATE) != 0;
   const uint32_t nw = io->nwords;
   uint64_t ta_buf[4], tb_buf[4], *ta = ta_buf, *tb = tb_buf, *heap = NULL;
   bool have_ab = false;

   const bool is_vhdl_in = unlikely(reg->is_vhdl)
      && (io->flags & CORE_IO_SV_SIG) == 0
      && (io->flags & (CORE_IO_SCALAR_INT | CORE_IO_TWO_STATE)) == 0;
   bool was_held = false;
   if (is_vhdl_in && reg->vhdl_mode == VHDL_MODE_CORE && !reg->two_state_mode) {
      uint8_t cls;
      if (likely((sb->sig->shared.flags & SIG_F_PACKED) == 0)) {
         vhdl_sync_sig(reg->mgr->model, sb->sig);
         if (nw > 4) {
            heap = xmalloc_array(nw * 2u, sizeof(uint64_t));
            ta = heap;
            tb = heap + nw;
         }
         cls = read_and_classify_vhdl_std_bytes(
            sb->sig->shared.data + sb->offset, io->width, nw, ts, ta, tb);
         have_ab = (cls != 2);
      }
      else {
         cls = vhdl_classify_sig(reg->mgr->model, sb->sig,
                                 sb->offset, io->width, CORE_VS_STD_LOGIC);
      }
      if (cls == 2) {
         free(heap);
         vhdl_mark_delta_chg_in(reg, idx);
         if ((io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) != 0) {
            vhdl_core_demote(reg->mgr->model, reg);
            return false;
         }
         vhdl_ensure_held_bytes(reg);
         if (!(sb->sig->shared.flags & SIG_F_PACKED))
            memcpy(reg->vhdl_held_bytes + reg->vhdl_in_boff[idx],
                   sb->sig->shared.data + sb->offset, io->width);
         if (!reg->vhdl_in_held[idx]) {
            reg->vhdl_in_held[idx] = 1;
            reg->n_9s_ext_units++;
            if (!vhdl_xbit_tracked(reg, io->x_bit))
               reg->n_9s_ext_untracked++;
         }
         vhdl_slot_9s_ext_mark(reg, io->slot, io->nwords);
         reg->state_b[io->slot] |= 1u;
         if (io->x_bit != CORE_NO_SLOT)
            reg_9s_ext_set(reg, io->x_bit);
         if (io->cons_ff_count > 0 || io->cons_mw_count > 0
             || io->dirty_steps.n_w > 0
             || reg->in_feeds_out[idx] || reg->has_always_out
             || !reg->d.hdr->step_gating_ok
             || (io->flags & CORE_IO_WRITABLE) != 0) {
            __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
            vhdl_core_demote(reg->mgr->model, reg);
         }
         return false;
      }
      if (unlikely(reg->vhdl_in_held != NULL && reg->vhdl_in_held[idx])) {
         was_held = true;
         reg->vhdl_in_held[idx] = 0;
         vhdl_slot_9s_ext_clear(reg, io->slot, io->nwords);
         if (!vhdl_xbit_tracked(reg, io->x_bit) && reg->n_9s_ext_untracked > 0)
            reg->n_9s_ext_untracked--;
         if (reg->n_9s_ext_units > 0)
            reg->n_9s_ext_units--;
         if (io->x_bit != CORE_NO_SLOT) {
            bool bucket_held = false;
            if (reg->d.hdr->n_inputs > 32u) {
               for (uint32_t j = 0; j < reg->d.hdr->n_inputs; j++) {
                  if (j != idx && reg->d.inputs[j].x_bit == io->x_bit
                      && reg->vhdl_in_held[j]) {
                     bucket_held = true;
                     break;
                  }
               }
            }
            if (!bucket_held)
               reg_9s_ext_clear(reg, io->x_bit);
         }
      }
      if (io->x_bit != CORE_NO_SLOT && reg->n_x_slots > 0) {
         const uint32_t bkt = io->x_bit < reg->n_x_slots
            ? io->x_bit : (reg->n_x_slots - 1u);
         if (cls == 1) reg_9s_set(reg, io->x_bit);
         else if (!reg->in_has_x[idx] || reg->in_x_bucket_cnt[bkt] <= 1u)
            reg_9s_clear(reg, io->x_bit);
      }
   }

   uint64_t *sa = reg->state_a + io->slot;
   uint64_t *sb_p = reg->state_b + io->slot;
   bool changed = was_held;
   bool b_changed = was_held;

   // Fast path for 1-bit byte-per-bit Verilog signals (clocks, resets, enables)
   if (likely(!have_ab
              && io->width == 1
              && (reg->d.hdr->flags & CORE_REG_VHDL) == 0
              && !(sb->sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC)))) {
      const uint8_t v = sb->sig->shared.data[sb->offset] & 3u;
      uint64_t av = v & 1u;
      uint64_t bv = (v >> 1) & 1u;
      if (ts) {
         av &= ~bv;
         bv = 0;
      }
      if (*sa == av && *sb_p == bv) {
         if (unlikely(reg->n_unfired_astars > 0 && reg->in_event_seen[idx]
                      && reg->in_astar_off != NULL)) {
            const uint32_t lo = reg->in_astar_off[idx];
            const uint32_t hi = reg->in_astar_off[idx + 1];
            if (lo < hi) {
               queue_prod_astars(reg, reg->in_astar_pool, lo, hi);
               return true;
            }
         }
         if (reg->two_state_mode
             && (io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) != 0) {
            if (io->flags & CORE_IO_CLOCK)
               queue_input_clk_doms(reg, idx, io);
            if (io->flags & CORE_IO_ASYNC_RST)
               queue_input_arst_doms(reg, idx, io);
            return true;
         }
         return false;
      }
      changed = true;
      if (*sb_p != bv) {
         b_changed = true;
         *sb_p = bv;
         update_input_xbit(reg, idx, bv != 0);
      }
      *sa = av;
      if (unlikely(reg->wdirty_bmap != NULL))
         wdirty_mark_slot(reg, io->slot);
   }
   else {
      if (!have_ab) {
         if (nw > 4) {
            heap = xmalloc_array(nw * 2u, sizeof(uint64_t));
            ta = heap;
            tb = heap + nw;
         }

         const bool is_vhdl = unlikely(reg->is_vhdl)
            && (io->flags & CORE_IO_SV_SIG) == 0;
         const bool is_sint = (io->flags & CORE_IO_SCALAR_INT) != 0;
         read_signal_to_ab_ex(sb->sig, sb->offset, io->width, nw, ts,
                              is_vhdl, is_sint, ta, tb);
      }

      uint64_t any_b = 0;
      for (uint32_t w = 0; w < nw; w++) {
         if (sa[w] != ta[w] || sb_p[w] != tb[w]) {
            if (sb_p[w] != tb[w])
               b_changed = true;
            sa[w] = ta[w];
            sb_p[w] = tb[w];
            changed = true;
            if (unlikely(reg->wdirty_bmap != NULL))
               wdirty_mark_slot(reg, io->slot + w);
         }
         any_b |= tb[w];
      }

      if (b_changed)
         update_input_xbit(reg, idx, any_b != 0);

      free(heap);
      if (!changed
          && unlikely(reg->n_unfired_astars > 0 && reg->in_event_seen[idx]
                      && reg->in_astar_off != NULL)) {
         const uint32_t lo = reg->in_astar_off[idx];
         const uint32_t hi = reg->in_astar_off[idx + 1];
         if (lo < hi) {
            queue_prod_astars(reg, reg->in_astar_pool, lo, hi);
            return true;
         }
      }
      if (!changed
          && reg->two_state_mode
          && (io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) != 0) {
         if (io->flags & CORE_IO_CLOCK)
            queue_input_clk_doms(reg, idx, io);
         if (io->flags & CORE_IO_ASYNC_RST)
            queue_input_arst_doms(reg, idx, io);
         return true;
      }
   }

   uint64_t any_b = 0;
   if (b_changed || unlikely(changed && (io->flags & CORE_IO_WR_PROC) != 0)) {
      for (uint32_t w = 0; w < io->nwords; w++)
         any_b |= sb_p[w];
   }
   if (changed)
      vhdl_mark_delta_chg_in(reg, idx);
   apply_input_changed(reg, idx, io, sa, sb_p, changed, b_changed, any_b);

   return changed;
}

static bool ingest_dirty_inputs(core_rt_region_t *reg)
{
   bool any_changed = false;
   for (unsigned i = 0; i < reg->dirty_ins.count; i++) {
      const uint32_t idx = reg->dirty_ins.items[i];
      reg->in_dirty[idx] = 0;
      if (ingest_one_input(reg, idx))
         any_changed = true;
      if (unlikely(reg->is_vhdl && reg->vhdl_mode == VHDL_MODE_B))
         break;
   }
   reg->dirty_ins.count = 0;
   return any_changed;
}

static inline void zero_slot_ranges_b(core_rt_region_t *reg,
                                      uint32_t wr_off, uint32_t wr_count)
{
   const core_slot_range_t *sr = reg->d.slot_ranges + wr_off;
   for (uint32_t i = 0; i < wr_count; i++)
      memset(reg->state_b + sr[i].slot, 0, sr[i].nwords * sizeof(uint64_t));
}

static inline void zero_slot_ranges_b_wd(core_rt_region_t *reg,
                                         uint32_t wr_off, uint32_t wr_count)
{
   const core_slot_range_t *sr = reg->d.slot_ranges + wr_off;
   for (uint32_t i = 0; i < wr_count; i++) {
      for (uint32_t w = 0; w < sr[i].nwords; w++) {
         const uint32_t sl = sr[i].slot + w;
         if (reg->state_b[sl] != 0) {
            reg->state_b[sl] = 0;
            wdirty_mark_slot(reg, sl);
         }
      }
   }
}

static inline bool bail_allow_2s(core_bail_state_t *bs)
{
   if (likely(bs->skip == 0))
      return true;
   bs->skip--;
   return false;
}

static inline void bail_on_ok(core_bail_state_t *bs)
{
   if (unlikely(bs->streak || bs->backoff || bs->skip)) {
      bs->streak = 0;
      bs->backoff = 0;
      bs->skip = 0;
   }
}

static inline void bail_on_bail(core_bail_state_t *bs)
{
   if (++bs->streak >= 4u) {
      bs->streak = 0;
      if (bs->backoff < 6u)
         bs->backoff++;
      bs->skip = (uint16_t)(32u << bs->backoff);
   }
}

static inline bool slot_ranges_have_x(const uint64_t *sb,
                                      const core_slot_range_t *sr,
                                      uint32_t sc, uint32_t *hint_out)
{
   for (uint32_t i = 0; i < sc; i++) {
      const uint32_t base = sr[i].slot;
      const uint32_t nw = sr[i].nwords;
      if (likely(nw == 1u)) {
         if (unlikely(sb[base] != 0)) {
            *hint_out = base;
            return true;
         }
      }
      else {
         for (uint32_t w = 0; w < nw; w++) {
            if (unlikely(sb[base + w] != 0)) {
               *hint_out = base + w;
               return true;
            }
         }
      }
   }
   return false;
}

static __attribute__((noinline)) bool unit_can_run_2s_slow(
   const core_rt_region_t *reg, core_desc_smask_t dep_mask,
   uint32_t grp_off, uint32_t grp_count, core_bail_state_t *bs)
{
   const uint64_t *sb = reg->state_b;
   const uint64_t *u64_pool = reg->d.u64_pool;
   const core_desc_rd_grp_t *grps = reg->d.rd_grps + grp_off;
   const core_slot_range_t *srs = reg->d.slot_ranges;

   if (likely(bs->clean_epoch != 0)) {
      if (bs->clean_val == 0) {
         // Fast O(1) reject: check previously-tainted state_b word directly
         if (likely(sb[bs->x_hint] != 0))
            return false;
      }
      else if (bs->clean_val == 1) {
         // Previously clean (with dep_mask overlapping has_x): check state_b ring first
         const uint64_t cur = reg->b_epoch;
         const uint64_t ce = bs->clean_epoch;
         if (likely(cur - ce <= 64u)) {
            uint32_t only_xb = UINT32_MAX;
            bool multi_hit = false;
            for (uint64_t e = ce + 1u; e <= cur; e++) {
               const uint16_t xb = reg->b_chg_ring[e & 63u];
               if (unlikely(xb == UINT16_MAX)) {
                  multi_hit = true;
                  break;
               }
               if (desc_xmask_test(u64_pool, dep_mask, xb)) {
                  if (only_xb == UINT32_MAX)
                     only_xb = xb;
                  else if (only_xb != xb) {
                     multi_hit = true;
                     break;
                  }
               }
            }
            if (likely(!multi_hit && only_xb == UINT32_MAX)) {
               bs->clean_epoch = cur;
               bs->clean_gen = reg->b_bloom_gen;
               return bail_allow_2s(bs);
            }
            if (!multi_hit && only_xb != UINT32_MAX) {
               if (xbit_test(reg, only_xb)) {
                  // grps[] is sorted ascending by x_bit
                  uint32_t lo = 0, hi = grp_count;
                  while (lo < hi) {
                     const uint32_t mid = lo + ((hi - lo) >> 1);
                     if (grps[mid].x_bit < only_xb)
                        lo = mid + 1u;
                     else
                        hi = mid;
                  }
                  if (lo < grp_count && grps[lo].x_bit == only_xb) {
                     uint32_t hint = 0;
                     if (slot_ranges_have_x(sb, srs + grps[lo].sr_off,
                                            grps[lo].sr_count, &hint)) {
                        bs->x_hint = hint;
                        bs->clean_val = 0;
                        bs->clean_epoch = cur;
                        return false;
                     }
                  }
               }
               else if (!desc_xmask_overlaps(reg->has_x, u64_pool, dep_mask)) {
                  bs->clean_val = 2;
                  bs->clean_epoch = reg->has_x_set_epoch;
                  return bail_allow_2s(bs);
               }
               bs->clean_epoch = cur;
               bs->clean_gen = reg->b_bloom_gen;
               return bail_allow_2s(bs);
            }
         }
         // Multiple producers changed state_b: check if overlap cleared first
         if (!desc_xmask_overlaps(reg->has_x, u64_pool, dep_mask)) {
            bs->clean_val = 2;
            bs->clean_epoch = reg->has_x_set_epoch;
            return bail_allow_2s(bs);
         }
         for (uint32_t g = 0; g < grp_count; g++) {
            const uint32_t xb = grps[g].x_bit;
            if (!xbit_test(reg, xb) || reg->xbit_b_epoch[xb] <= ce)
               continue;
            uint32_t hint = 0;
            if (slot_ranges_have_x(sb, srs + grps[g].sr_off,
                                   grps[g].sr_count, &hint)) {
               bs->x_hint = hint;
               bs->clean_val = 0;
               bs->clean_epoch = cur;
               return false;
            }
         }
         bs->clean_epoch = cur;
         bs->clean_gen = reg->b_bloom_gen;
         return bail_allow_2s(bs);
      }
   }

   for (uint32_t g = 0; g < grp_count; g++) {
      if (!xbit_test(reg, grps[g].x_bit))
         continue;
      uint32_t hint = 0;
      if (slot_ranges_have_x(sb, srs + grps[g].sr_off,
                             grps[g].sr_count, &hint)) {
         bs->x_hint = hint;
         bs->clean_val = 0;
         bs->clean_epoch = reg->b_epoch;
         return false;
      }
   }
   bs->clean_val = 1;
   bs->clean_epoch = reg->b_epoch;
   bs->clean_gen = reg->b_bloom_gen;
   return bail_allow_2s(bs);
}

static inline bool unit_can_run_2s(const core_rt_region_t *reg,
                                   core_desc_smask_t dep_mask,
                                   uint32_t grp_off, uint32_t grp_count,
                                   core_bail_state_t *bs)
{
   if (reg->two_state_mode)
      return bail_allow_2s(bs);
   if (likely(bs->clean_val == 2)) {
      if (likely(bs->clean_epoch == reg->has_x_set_epoch))
         return bail_allow_2s(bs);
   }
   else if (likely(bs->clean_epoch != 0)) {
      if (bs->clean_val == 0) {
         if (likely(reg->state_b[bs->x_hint] != 0))
            return false;
      }
      else {
         if (likely(bs->clean_epoch == reg->b_epoch))
            return bail_allow_2s(bs);
         if (likely(bs->clean_gen == reg->b_bloom_gen
                    && (reg->b_bloom_mask & bs->dep_bloom64) == 0))
            return bail_allow_2s(bs);
         return unit_can_run_2s_slow(reg, dep_mask, grp_off, grp_count, bs);
      }
   }
   if (unlikely(desc_xmask_overlaps(reg->has_x, reg->d.u64_pool, dep_mask)))
      return unit_can_run_2s_slow(reg, dep_mask, grp_off, grp_count, bs);
   bs->clean_val = 2;
   bs->clean_epoch = reg->has_x_set_epoch;
   return bail_allow_2s(bs);
}

static inline uint32_t all_grps_mask(uint32_t cnt)
{
   return cnt >= 32u ? UINT32_MAX : ((UINT32_C(1) << cnt) - 1u);
}

static inline __attribute__((always_inline)) uint32_t eval_one_step_impl(
   core_rt_region_t *reg, uint32_t si, bool f4,
   jit_scalar_t *args, tlab_t *tlab, bool t2_bailed, bool is_vhdl_reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_step_t *st = &(d->steps[si]);
   if (unlikely(reg->n_unfired_astars > 0 && reg->step_astar_off != NULL)) {
      const uint32_t lo = reg->step_astar_off[si];
      const uint32_t hi = reg->step_astar_off[si + 1];
      if (unlikely(lo < hi))
         queue_prod_astars(reg, reg->step_astar_pool, lo, hi);
   }
   if (unlikely(st->kind == CORE_STEP_LATCH)) {
      const core_desc_latch_t *ls = &(d->latch_steps[st->idx]);
      if (unlikely(is_vhdl_reg && vhdl_step_pre_check(reg, ls->dep_mask)))
         return 0u;
      core_bail_state_t *bs = &(reg->latch_bail[st->idx]);
      bool ran_2s = false;
      bool bailed_2s = false;
      bool changed = false;
      if (!f4 && unit_can_run_2s(reg, ls->dep_mask, ls->rd_off, ls->rd_count, bs)) {
         int64_t ret = call_unit_2s_at(reg, &(reg->latch_2s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         ret = vhdl_strip_2s_ieee_warn(reg, ls->x_bit, ret, is_vhdl_reg);
         if (likely((ret & 1) == 0)) {
            bail_on_ok(bs);
            reg->st_latch_2s++;
            ran_2s = true;
            changed = (ret & 2) != 0;
            if (unlikely(reg_unit_has_x(reg, reg->latch_has_x, st->idx, ls->x_bit))) {
               zero_slot_ranges_b(reg, ls->wr_off, ls->wr_count);
               reg_unit_xbit_put(reg, reg->latch_has_x, st->idx, ls->x_bit, false);
               changed = true;
            }
         }
         else {
            bail_on_bail(bs);
            reg->st_latch_bails++;
            bailed_2s = true;
         }
      }
      if (!ran_2s) {
         const int64_t ret = call_unit_4s_at(reg, &(reg->latch_4s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         reg->st_latch_4s++;
         if (unlikely(is_vhdl_reg))
            vhdl_post_4s_check(reg, ls->x_bit, ret, false);
         reg_unit_xbit_put(reg, reg->latch_has_x, st->idx, ls->x_bit, (ret & 1) != 0);
         if (unlikely((ret & 4) != 0))
            bump_xbit_b_epoch(reg, ls->x_bit);
         changed = bailed_2s || ((ret & 2) != 0);
      }
      return changed ? all_grps_mask(st->chg_count) : 0u;
   }
   else {
      const core_desc_comb_t *cp = &(d->comb_parts[st->idx]);
      if (unlikely(is_vhdl_reg && vhdl_step_pre_check(reg, cp->dep_mask)))
         return 0u;
      core_bail_state_t *bs = &(reg->comb_bail[st->idx]);
      const bool multi_grp = (!cp->is_scc && d->hdr->step_gating_ok && st->chg_count > 0);
      bool ran_2s = false;
      bool bailed_2s = false;
      uint32_t cmask = 0;
      if (unlikely(t2_bailed)) {
         bail_on_bail(bs);
         reg->st_comb_bails++;
         bailed_2s = true;
      }
      else if (!f4 && unit_can_run_2s(reg, cp->dep_mask, cp->rd_off, cp->rd_count, bs)) {
         int64_t ret = call_unit_2s_at(reg, &(reg->comb_2s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         ret = vhdl_strip_2s_ieee_warn(reg, cp->x_bit, ret, is_vhdl_reg);
         if (likely((ret & 1) == 0)) {
            bail_on_ok(bs);
            reg->st_comb_2s++;
            ran_2s = true;
            cmask = likely(multi_grp)
               ? (uint32_t)((uint64_t)ret >> 3)
               : ((ret & 2) != 0 ? all_grps_mask(st->chg_count) : 0u);
            if (unlikely(reg_unit_has_x(reg, reg->comb_has_x, st->idx, cp->x_bit))) {
               zero_slot_ranges_b(reg, cp->wr_off, cp->wr_count);
               reg_unit_xbit_put(reg, reg->comb_has_x, st->idx, cp->x_bit, false);
               cmask = all_grps_mask(st->chg_count);
            }
         }
         else {
            bail_on_bail(bs);
            reg->st_comb_bails++;
            bailed_2s = true;
         }
      }
      if (!ran_2s) {
         const int64_t ret = call_unit_4s_at(reg, &(reg->comb_4s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         reg->st_comb_4s++;
         reg->comb_4s_cnt[st->idx]++;
         if (unlikely(is_vhdl_reg))
            vhdl_post_4s_check(reg, cp->x_bit, ret, false);
         reg_unit_xbit_put(reg, reg->comb_has_x, st->idx, cp->x_bit, (ret & 1) != 0);
         if (unlikely((ret & 4) != 0))
            bump_xbit_b_epoch(reg, cp->x_bit);
         if (unlikely(bailed_2s))
            cmask = all_grps_mask(st->chg_count);
         else
            cmask = likely(multi_grp)
               ? (uint32_t)((uint64_t)ret >> 3)
               : ((ret & 2) != 0 ? all_grps_mask(st->chg_count) : 0u);
      }
      return cmask;
   }
}

static inline __attribute__((always_inline)) uint32_t eval_one_step_wd_impl(
   core_rt_region_t *reg, uint32_t si, bool f4,
   jit_scalar_t *args, tlab_t *tlab, bool is_vhdl_reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_step_t *st = &(d->steps[si]);
   if (unlikely(reg->n_unfired_astars > 0 && reg->step_astar_off != NULL)) {
      const uint32_t lo = reg->step_astar_off[si];
      const uint32_t hi = reg->step_astar_off[si + 1];
      if (unlikely(lo < hi))
         queue_prod_astars(reg, reg->step_astar_pool, lo, hi);
   }
   if (unlikely(st->kind == CORE_STEP_LATCH)) {
      const core_desc_latch_t *ls = &(d->latch_steps[st->idx]);
      if (unlikely(is_vhdl_reg && vhdl_step_pre_check(reg, ls->dep_mask)))
         return 0u;
      core_bail_state_t *bs = &(reg->latch_bail[st->idx]);
      bool ran_2s = false;
      bool bailed_2s = false;
      bool changed = false;
      if (!f4 && unit_can_run_2s(reg, ls->dep_mask, ls->rd_off, ls->rd_count, bs)) {
         int64_t ret = call_unit_2s_wd_at(reg, &(reg->latch_2s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         ret = vhdl_strip_2s_ieee_warn(reg, ls->x_bit, ret, is_vhdl_reg);
         if (likely((ret & 1) == 0)) {
            bail_on_ok(bs);
            reg->st_latch_2s++;
            ran_2s = true;
            changed = (ret & 2) != 0;
            if (unlikely(reg_unit_has_x(reg, reg->latch_has_x, st->idx, ls->x_bit))) {
               zero_slot_ranges_b_wd(reg, ls->wr_off, ls->wr_count);
               reg_unit_xbit_put(reg, reg->latch_has_x, st->idx, ls->x_bit, false);
               changed = true;
            }
         }
         else {
            bail_on_bail(bs);
            reg->st_latch_bails++;
            bailed_2s = true;
         }
      }
      if (!ran_2s) {
         const int64_t ret = call_unit_4s_wd_at(reg, &(reg->latch_4s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         reg->st_latch_4s++;
         if (unlikely(is_vhdl_reg))
            vhdl_post_4s_check(reg, ls->x_bit, ret, false);
         reg_unit_xbit_put(reg, reg->latch_has_x, st->idx, ls->x_bit, (ret & 1) != 0);
         if (unlikely((ret & 4) != 0))
            bump_xbit_b_epoch(reg, ls->x_bit);
         changed = bailed_2s || ((ret & 2) != 0);
      }
      return changed ? all_grps_mask(st->chg_count) : 0u;
   }
   else {
      const core_desc_comb_t *cp = &(d->comb_parts[st->idx]);
      if (unlikely(is_vhdl_reg && vhdl_step_pre_check(reg, cp->dep_mask)))
         return 0u;
      core_bail_state_t *bs = &(reg->comb_bail[st->idx]);
      const bool multi_grp = (!cp->is_scc && d->hdr->step_gating_ok && st->chg_count > 0);
      bool ran_2s = false;
      bool bailed_2s = false;
      uint32_t cmask = 0;
      if (!f4 && unit_can_run_2s(reg, cp->dep_mask, cp->rd_off, cp->rd_count, bs)) {
         int64_t ret = call_unit_2s_wd_at(reg, &(reg->comb_2s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         ret = vhdl_strip_2s_ieee_warn(reg, cp->x_bit, ret, is_vhdl_reg);
         if (likely((ret & 1) == 0)) {
            bail_on_ok(bs);
            reg->st_comb_2s++;
            ran_2s = true;
            cmask = likely(multi_grp)
               ? (uint32_t)((uint64_t)ret >> 3)
               : ((ret & 2) != 0 ? all_grps_mask(st->chg_count) : 0u);
            if (unlikely(reg_unit_has_x(reg, reg->comb_has_x, st->idx, cp->x_bit))) {
               zero_slot_ranges_b_wd(reg, cp->wr_off, cp->wr_count);
               reg_unit_xbit_put(reg, reg->comb_has_x, st->idx, cp->x_bit, false);
               cmask = all_grps_mask(st->chg_count);
            }
         }
         else {
            bail_on_bail(bs);
            reg->st_comb_bails++;
            bailed_2s = true;
         }
      }
      if (!ran_2s) {
         const int64_t ret = call_unit_4s_wd_at(reg, &(reg->comb_4s[st->idx]), args, tlab);
         if (unlikely(is_vhdl_reg && ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         reg->st_comb_4s++;
         reg->comb_4s_cnt[st->idx]++;
         if (unlikely(is_vhdl_reg))
            vhdl_post_4s_check(reg, cp->x_bit, ret, false);
         reg_unit_xbit_put(reg, reg->comb_has_x, st->idx, cp->x_bit, (ret & 1) != 0);
         if (unlikely((ret & 4) != 0))
            bump_xbit_b_epoch(reg, cp->x_bit);
         if (unlikely(bailed_2s))
            cmask = all_grps_mask(st->chg_count);
         else
            cmask = likely(multi_grp)
               ? (uint32_t)((uint64_t)ret >> 3)
               : ((ret & 2) != 0 ? all_grps_mask(st->chg_count) : 0u);
      }
      return cmask;
   }
}

static __attribute__((noinline)) uint32_t eval_one_step(core_rt_region_t *reg,
                                                        uint32_t si, bool f4,
                                                        jit_scalar_t *args,
                                                        tlab_t *tlab,
                                                        bool t2_bailed)
{
   return eval_one_step_impl(reg, si, f4, args, tlab, t2_bailed, false);
}

static __attribute__((noinline)) uint32_t eval_one_step_vhdl(core_rt_region_t *reg,
                                                             uint32_t si, bool f4,
                                                             jit_scalar_t *args,
                                                             tlab_t *tlab,
                                                             bool t2_bailed)
{
   return eval_one_step_impl(reg, si, f4, args, tlab, t2_bailed, true);
}

static __attribute__((noinline)) uint32_t eval_one_step_wd(core_rt_region_t *reg,
                                                           uint32_t si, bool f4,
                                                           jit_scalar_t *args,
                                                           tlab_t *tlab)
{
   return eval_one_step_wd_impl(reg, si, f4, args, tlab, false);
}

static __attribute__((noinline)) uint32_t eval_one_step_wd_vhdl(core_rt_region_t *reg,
                                                                uint32_t si, bool f4,
                                                                jit_scalar_t *args,
                                                                tlab_t *tlab)
{
   return eval_one_step_wd_impl(reg, si, f4, args, tlab, true);
}

static inline uint32_t eval_one_step_ex(core_rt_region_t *reg, uint32_t si, bool f4,
                                         jit_scalar_t *args, tlab_t *tlab,
                                         bool wdirty, bool t2_bailed,
                                         bool is_vhdl_reg)
{
   if (unlikely(is_vhdl_reg))
      return wdirty ? eval_one_step_wd_vhdl(reg, si, f4, args, tlab)
                    : eval_one_step_vhdl(reg, si, f4, args, tlab, t2_bailed);
   return wdirty ? eval_one_step_wd(reg, si, f4, args, tlab)
                 : eval_one_step(reg, si, f4, args, tlab, t2_bailed);
}

////////////////////////////////////////////////////////////////////////////////
// Lazy Tier-2 _2s Superblock Megakernels (zero compile/elab tax)

static inline bool tier2_sb_can_run_2s(const core_rt_region_t *reg,
                                       core_tier2_sb_t *sb,
                                       bool is_vhdl_reg)
{
   if (unlikely(is_vhdl_reg && reg->n_9s_ext_units > 0)) {
      if (reg->n_9s_ext_mems > 0 || reg->n_9s_ext_states > 0
          || reg->n_9s_ext_untracked > 0
          || sb->dep_xmask == NULL || reg->has_9s_ext == NULL)
         return false;
      const uint32_t xmw = reg->xmw;
      for (uint32_t k = 0; k < xmw; k++) {
         if ((reg->has_9s_ext[k] & sb->dep_xmask[k]) != 0)
            return false;
      }
   }
   if (reg->two_state_mode)
      return true;
   if (likely(sb->clean_epoch == reg->b_epoch))
      return true;
   if (likely(sb->clean_gen == reg->b_bloom_gen
              && (reg->b_bloom_mask & sb->dep_bloom64) == 0))
      return true;
   const uint32_t xmw = reg->xmw;
   for (uint32_t k = 0; k < xmw; k++) {
      if ((reg->has_x[k] & sb->dep_xmask[k]) != 0)
         return false;
   }
   sb->clean_epoch = reg->b_epoch;
   sb->clean_gen = reg->b_bloom_gen;
   return true;
}

static inline bool tier2_sb_ready(core_rt_region_t *reg, core_tier2_sb_t *sb)
{
   (void)reg;
   if (likely(sb->ready))
      return true;
   if (load_acquire(&sb->fn.raw_fn) != NULL) {
      sb->ready = true;
      return true;
   }
   return false;
}

static inline int64_t call_tier2_sb(core_rt_region_t *reg, core_tier2_sb_t *sb,
                                    uint64_t *todo, uint64_t *fd,
                                    uint64_t *mwd_ptr, jit_scalar_t *args,
                                    tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&sb->fn.raw_fn);
   return ((svcore_tier2_sb_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b,
                                     reg->mem_clean, todo, fd, reg->ran_steps,
                                     mwd_ptr, (const uint32_t *const *)sb->smaps);
}

static void tier2_try_build(core_rt_region_t *reg)
{
   reg->tier2_tried = true;
   rt_svcore_mgr_t *mgr = reg->mgr;
   if (mgr == NULL || mgr->loader == NULL || mgr->verify_llvm
       || (reg->mt != NULL && !reg->mt->mt_bypass)
       || reg->wdirty_bmap != NULL)
      return;
   if (!reg->bank_mask_ok && !reg->bank_dyn_mask_ok)
      return;

   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   const uint32_t max_steps = reg->is_vhdl ? CORE_BC_TIER2_MAX_STEPS : 64u;
   if (!h->step_gating_ok || h->n_steps < 2u || h->n_steps > max_steps
       || reg->smw > 4u)
      return;

   core_tier2_sb_t tmp[CORE_TIER2_MAX_SBS];
   core_bc_t2_desc_t *tmp_desc[CORE_TIER2_MAX_SBS] = { 0 };
   uint32_t nsbs = 0;

   const uint64_t max_4s = (reg->st_nba_steps / 20u) + 8u;
   uint32_t si = 0;
   while (si < h->n_steps && nsbs < CORE_TIER2_MAX_SBS) {
      const uint32_t run_start = si;
      while (si < h->n_steps) {
         const core_desc_step_t *st = &(d->steps[si]);
         if (st->kind != CORE_STEP_COMB)
            break;
         const core_desc_comb_t *cp = &(d->comb_parts[st->idx]);
         if (cp->is_scc || cp->bc_shape_idx >= d->bc.n_shapes)
            break;
         if ((d->bc.shapes[cp->bc_shape_idx].flags & CBC_SHAPE_HAS_TRAP) != 0)
            break;
         if (!reg->two_state_mode && reg->comb_4s_cnt[st->idx] > max_4s)
            break;
         si++;
      }
      const uint32_t run_len = si - run_start;
      if (run_len >= 2u) {
         core_tier2_sb_t sb = {
            .start_si = run_start,
            .end_si   = si,
            .smaps    = xcalloc_array(run_len, sizeof(void *)),
         };
         if (!reg->two_state_mode && reg->xmw > 0)
            sb.dep_xmask = xcalloc_array(reg->xmw, sizeof(uint64_t));

         core_bc_t2_desc_t *td = xcalloc(sizeof(core_bc_t2_desc_t));
         td->n_steps = run_len;
         td->steps = xcalloc_array(run_len, sizeof(core_bc_t2_step_t));
         A(uint64_t) ff_pool = AINIT;
         A(uint64_t) succ_pool = AINIT;

         for (uint32_t k = run_start; k < si; k++) {
            const uint32_t rel = k - run_start;
            const core_desc_step_t *st = &(d->steps[k]);
            const core_desc_comb_t *cp = &(d->comb_parts[st->idx]);
            const core_bc_shape_t *sh = &d->bc.shapes[cp->bc_shape_idx];
            sb.smaps[rel] = reg->comb_2s[st->idx].smap;
            if (sb.dep_xmask != NULL) {
               const core_desc_smask_t dm = cp->dep_mask;
               for (uint32_t m = 0; m < dm.n_w; m++) {
                  const uint64_t wv = d->u64_pool[dm.off + m];
                  sb.dep_xmask[(uint32_t)dm.lo_w + m] |= wv;
                  sb.dep_bloom64 |= wv;
               }
               if (cp->x_bit != CORE_NO_SLOT && reg->n_x_slots > 0) {
                  const uint32_t eff_xb = cp->x_bit < reg->n_x_slots
                     ? cp->x_bit : (reg->n_x_slots - 1u);
                  const uint32_t xw = eff_xb >> 6;
                  const uint64_t xb = UINT64_C(1) << (eff_xb & 63u);
                  sb.dep_xmask[xw] |= xb;
                  sb.dep_bloom64 |= xb;
               }
            }

            core_bc_t2_step_t *ts = &td->steps[rel];
            ts->shape_idx = cp->bc_shape_idx;
            ts->si = k;
            ts->step_gated = h->step_gating_ok ? 1u : 0u;
            ts->chg_count = (uint8_t)MIN(st->chg_count, CORE_BC_MAX_CHG_GROUPS);
            for (uint32_t g = 0; g < ts->chg_count; g++) {
               const uint32_t gi = st->chg_off + g;
               const core_desc_chg_grp_t *cg = &(d->chg_grps[gi]);
               ts->chg_flags[g] = cg->flags;
               ts->chg_back[g] = reg->chg_has_back[gi];
               ts->mw_mask[g] = reg->chg_mw_mask[gi];
               if (reg->bank_mask_ok) {
                  ts->ff_lo_w[g] = 0;
                  ts->ff_pool_off[g] = ff_pool.count;
                  uint32_t nw = 0;
                  for (uint32_t fk = 0; fk < 4u; fk++) {
                     if (reg->chg_ff_mask[gi][fk] != 0) nw = fk + 1u;
                  }
                  for (uint32_t fk = 0; fk < nw; fk++)
                     APUSH(ff_pool, reg->chg_ff_mask[gi][fk]);
                  ts->ff_n_w[g] = nw;
               }
               else if (reg->bank_dyn_mask_ok) {
                  const core_desc_smask_t fsm = reg->chg_ff_smask[gi];
                  ts->ff_lo_w[g] = fsm.lo_w;
                  ts->ff_pool_off[g] = ff_pool.count;
                  ts->ff_n_w[g] = fsm.n_w;
                  for (uint32_t fk = 0; fk < fsm.n_w; fk++)
                     APUSH(ff_pool, reg->bank_mask_pool[fsm.off + fk]);
               }
               const core_desc_smask_t ssm = cg->succ;
               ts->succ_lo_w[g] = ssm.lo_w;
               ts->succ_pool_off[g] = succ_pool.count;
               ts->succ_n_w[g] = ssm.n_w;
               for (uint32_t sk = 0; sk < ssm.n_w; sk++)
                  APUSH(succ_pool, d->u64_pool[ssm.off + sk]);
            }
            (void)sh;
         }
         td->n_ff_pool = ff_pool.count;
         td->ff_pool = ff_pool.items;
         td->n_succ_pool = succ_pool.count;
         td->succ_pool = succ_pool.items;

         // Canonical digest covering shapes, step indices, and routing masks
         const size_t t_steps = (size_t)td->n_steps * sizeof(core_bc_t2_step_t);
         const size_t t_ff = (size_t)td->n_ff_pool * sizeof(uint64_t);
         const size_t t_su = (size_t)td->n_succ_pool * sizeof(uint64_t);
         const size_t t_sh = (size_t)td->n_steps * 32u;
         const size_t tot = 12u + t_sh + t_steps + t_ff + t_su;
         uint8_t *hbuf LOCAL = xmalloc(tot);
         uint8_t *hp = hbuf;
         uint32_t hdr[3] = { td->n_steps, td->n_ff_pool, td->n_succ_pool };
         memcpy(hp, hdr, 12u); hp += 12u;
         for (uint32_t rel = 0; rel < td->n_steps; rel++) {
            memcpy(hp, d->bc.shapes[td->steps[rel].shape_idx].digest, 32u);
            hp += 32u;
         }
         memcpy(hp, td->steps, t_steps); hp += t_steps;
         if (t_ff) { memcpy(hp, td->ff_pool, t_ff); hp += t_ff; }
         if (t_su) { memcpy(hp, td->succ_pool, t_su); hp += t_su; }
         jit_cache_sha256(hbuf, tot, td->digest);

         tmp[nsbs] = sb;
         tmp_desc[nsbs] = td;
         nsbs++;
      }
      else {
         si++;
      }
   }

   if (nsbs == 0)
      return;

   reg->tier2_sbs = xmalloc_array(nsbs, sizeof(core_tier2_sb_t));
   memcpy(reg->tier2_sbs, tmp, nsbs * sizeof(core_tier2_sb_t));
   reg->tier2_n_sbs = nsbs;
   reg->tier2_sb_at = xmalloc_array(h->n_steps, sizeof(int16_t));
   for (uint32_t i = 0; i < h->n_steps; i++)
      reg->tier2_sb_at[i] = -1;

   for (uint32_t k = 0; k < nsbs; k++) {
      const uint32_t s0 = reg->tier2_sbs[k].start_si;
      if (reg->is_vhdl) {
         const uint32_t s1 = reg->tier2_sbs[k].end_si;
         for (uint32_t si = s0; si + 1u < s1; si++)
            reg->tier2_sb_at[si] = (int16_t)k;
      }
      else {
         reg->tier2_sb_at[s0] = (int16_t)k;
      }
      mgr_llvm_enqueue_job(mgr, (core_llvm_job_t){
         .bc_reg = reg,
         .view = &d->bc,
         .is_t2 = true,
         .t2_desc = tmp_desc[k],
         .t2_fn_out = &reg->tier2_sbs[k].fn.raw_fn,
      });
   }
}

static inline __attribute__((always_inline)) bool eval_region_steps_ex(
   core_rt_region_t *reg, bool force_4s_override, bool force_all, bool wdirty,
   bool is_vhdl_reg)
{
   const core_desc_view_t *d = &(reg->d);
   const uint32_t nsteps = d->hdr->n_steps;
   const bool f4 = reg->force_4s || force_4s_override;

   reg->deriv_clk_step_chg = false;
   reg->deriv_arst_step_chg = false;

   if (nsteps == 0)
      return false;

   jit_scalar_t *args = core_batch_args;
   tlab_t *tlab = core_tlab;

   const uint32_t smw = reg->smw;
   if (!d->hdr->step_gating_ok || force_all) {
      if (smw > 0)
         memset(reg->dirty_steps, 0, (size_t)smw * sizeof(uint64_t));
      for (uint32_t i = 0; i < nsteps; i++) {
         uint32_t cmask = eval_one_step_ex(reg, i, f4, args, tlab, wdirty, false, is_vhdl_reg);
         if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
            return true;
         if (cmask != 0) {
            const core_desc_step_t *st = &(d->steps[i]);
            const core_desc_chg_grp_t *grps = d->chg_grps + st->chg_off;
            while (cmask != 0) {
               const uint32_t g = (uint32_t)__builtin_ctz(cmask);
               cmask &= cmask - 1u;
               const core_desc_chg_grp_t *cg = &(grps[g]);
               mark_dirty_banks(reg, cg->cons_ff_off, cg->cons_ff_count,
                                cg->cons_mw_off, cg->cons_mw_count);
            }
         }
      }
      if (!wdirty && d->hdr->step_gating_ok && smw > 0)
         core_smask_set_all(reg->ran_steps, smw, nsteps);
      reg->out_pub_dirty = true;
      reg->deriv_clk_step_chg = true;
      reg->deriv_arst_step_chg = true;
      return true;
   }

   if (!core_smask_any(reg->dirty_steps, smw)) {
      reg->st_comb_skipped += nsteps;
      return false;
   }

   const uint64_t *u64_pool = d->u64_pool;
   uint64_t *todo = reg->todo_steps;
   memcpy(todo, reg->dirty_steps, (size_t)smw * sizeof(uint64_t));
   memset(reg->dirty_steps, 0, (size_t)smw * sizeof(uint64_t));

   uint32_t ran_cnt = 0;
   bool any_changed = false;

   // Fast bitmask path (register-cached bank dirty masks + precomputed backward flag)
   if (likely(reg->bank_mask_ok)) {
      uint64_t fd0 = reg->ff_dirty_mask[0];
      uint64_t fd1 = reg->ff_dirty_mask[1];
      uint64_t fd2 = reg->ff_dirty_mask[2];
      uint64_t fd3 = reg->ff_dirty_mask[3];
      uint64_t mwd = reg->mw_dirty_mask;
      const core_desc_step_t *steps = d->steps;
      const core_desc_chg_grp_t *all_grps = d->chg_grps;
      const uint64_t (*chg_ff)[4] = reg->chg_ff_mask;
      const uint64_t *chg_mw = reg->chg_mw_mask;
      const uint8_t *chg_back = reg->chg_has_back;

      int32_t t2_bail_si = -1;
      bool any_back;
      do {
         any_back = false;
         for (uint32_t w = 0; w < smw; w++) {
            while (todo[w] != 0) {
               const uint32_t bit = (uint32_t)__builtin_ctzll(todo[w]);
               todo[w] &= todo[w] - 1u;
               const uint32_t si = w * 64u + bit;
               if (likely(si < nsteps)) {
                  if (!wdirty && !f4 && reg->tier2_n_sbs > 0
                      && likely(reg->n_unfired_astars == 0)
                      && likely((int32_t)si != t2_bail_si)
                      && reg->tier2_sb_at[si] >= 0) {
                     core_tier2_sb_t *sb = &(reg->tier2_sbs[reg->tier2_sb_at[si]]);
                     if (tier2_sb_ready(reg, sb)
                         && tier2_sb_can_run_2s(reg, sb, is_vhdl_reg)) {
                        todo[w] |= (UINT64_C(1) << bit);
                        reg->ff_dirty_mask[0] = fd0;
                        reg->ff_dirty_mask[1] = fd1;
                        reg->ff_dirty_mask[2] = fd2;
                        reg->ff_dirty_mask[3] = fd3;
                        int64_t t2r = call_tier2_sb(
                           reg, sb, todo, reg->ff_dirty_mask, &mwd, args, tlab);
                        if (unlikely(is_vhdl_reg && t2r < 0)) {
                           core_record_trap(reg, t2r);
                           return any_changed;
                        }
                        t2r = vhdl_strip_2s_ieee_warn(reg, CORE_NO_SLOT, t2r,
                                                      is_vhdl_reg);
                        fd0 = reg->ff_dirty_mask[0];
                        fd1 = reg->ff_dirty_mask[1];
                        fd2 = reg->ff_dirty_mask[2];
                        fd3 = reg->ff_dirty_mask[3];
                        const uint32_t sb_ran = (uint32_t)((uint64_t)t2r >> 16);
                        ran_cnt += sb_ran;
                        reg->st_comb_2s += sb_ran;
                        reg->st_tier2_calls++;
                        if (t2r & 2)  any_changed = true;
                        if (t2r & 4)  reg->out_pub_dirty = true;
                        if (t2r & 8)  reg->deriv_clk_step_chg = true;
                        if (t2r & 16) reg->deriv_arst_step_chg = true;
                        if (unlikely((t2r & 1) != 0)) {
                           reg->st_tier2_bails++;
                           const uint32_t bsi = (uint32_t)(((uint64_t)t2r >> 8) & 0xffu);
                           t2_bail_si = (int32_t)bsi;
                           if (unlikely(t2r & 32)) {
                              any_back = true;
                              break;
                           }
                           if (bsi != si)
                              continue;
                           todo[w] &= ~(UINT64_C(1) << bit);
                        }
                        else if (unlikely(t2r & 32)) {
                           any_back = true;
                           break;
                        }
                        else {
                           continue;
                        }
                     }
                  }
                  const bool t2_bailed = unlikely((int32_t)si == t2_bail_si);
                  if (unlikely(t2_bailed))
                     t2_bail_si = -1;
                  ran_cnt++;
                  uint32_t cmask = eval_one_step_ex(reg, si, f4, args, tlab, wdirty, t2_bailed, is_vhdl_reg);
                  if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending)) {
                     reg->ff_dirty_mask[0] = fd0;
                     reg->ff_dirty_mask[1] = fd1;
                     reg->ff_dirty_mask[2] = fd2;
                     reg->ff_dirty_mask[3] = fd3;
                     reg->mw_dirty_mask = mwd;
                     return any_changed;
                  }
                  if (cmask != 0) {
                     any_changed = true;
                     const uint32_t chg_off = steps[si].chg_off;
                     uint32_t cflags = 0;
                     bool step_back = false;
                     while (cmask != 0) {
                        const uint32_t g = (uint32_t)__builtin_ctz(cmask);
                        cmask &= cmask - 1u;
                        const uint32_t gi = chg_off + g;
                        const core_desc_chg_grp_t *cg = &(all_grps[gi]);
                        cflags |= cg->flags;
                        const uint64_t *fm = chg_ff[gi];
                        fd0 |= fm[0]; fd1 |= fm[1]; fd2 |= fm[2]; fd3 |= fm[3];
                        mwd |= chg_mw[gi];
                        desc_smask_or(todo, u64_pool, cg->succ);
                        if (unlikely(chg_back[gi]))
                           step_back = true;
                     }
                     if (unlikely(cflags != 0)) {
                        if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT)) {
                           core_smask_set(reg->ran_steps, si, smw);
                           reg->out_pub_dirty = true;
                        }
                        if (cflags & CORE_CHG_FEEDS_DCLK)
                           reg->deriv_clk_step_chg = true;
                        if (cflags & CORE_CHG_FEEDS_DARST)
                           reg->deriv_arst_step_chg = true;
                     }
                     if (unlikely(step_back)) {
                        // Restart immediately from word 0 so consumers of a
                        // self-reading latch/UDP never evaluate with mixed
                        // old/new state from an earlier word.
                        any_back = true;
                        break;
                     }
                  }
               }
            }
            if (unlikely(any_back))
               break;
         }
      } while (unlikely(any_back));
      reg->ff_dirty_mask[0] = fd0;
      reg->ff_dirty_mask[1] = fd1;
      reg->ff_dirty_mask[2] = fd2;
      reg->ff_dirty_mask[3] = fd3;
      reg->mw_dirty_mask = mwd;

      if (wdirty && reg->wdirty_list[0] != 0)
         reg->out_pub_dirty = true;
      if (ran_cnt < nsteps)
         reg->st_comb_skipped += (nsteps - ran_cnt);
      return any_changed;
   }

   // Dynamic sparse bitmask path (>256 FF banks, <=64 mw banks) with 64-bit todo_sum
   if (likely(reg->bank_dyn_mask_ok)) {
      uint64_t *fd = reg->ff_dirty_words;
      const uint64_t *bpool = reg->bank_mask_pool;
      uint64_t mwd = reg->mw_dirty_mask;
      const core_desc_step_t *steps = d->steps;
      const core_desc_chg_grp_t *all_grps = d->chg_grps;
      const core_desc_smask_t *chg_ff = reg->chg_ff_smask;
      const uint64_t *chg_mw = reg->chg_mw_mask;
      const uint8_t *chg_back = reg->chg_has_back;

      if (likely(smw <= 64u)) {
         uint64_t todo_sum = 0;
         for (uint32_t w = 0; w < smw; w++) {
            if (todo[w] != 0)
               todo_sum |= UINT64_C(1) << w;
         }
         int32_t t2_bail_si = -1;
         bool any_back;
         do {
            any_back = false;
            uint32_t w = 0;
            while (true) {
               const uint64_t rem = todo_sum & (~UINT64_C(0) << w);
               if (rem == 0)
                  break;
               w = (uint32_t)__builtin_ctzll(rem);
               while (todo[w] != 0) {
                  const uint32_t bit = (uint32_t)__builtin_ctzll(todo[w]);
                  todo[w] &= todo[w] - 1u;
                  const uint32_t si = w * 64u + bit;
                  if (likely(si < nsteps)) {
                     if (!wdirty && !f4 && reg->tier2_n_sbs > 0
                         && likely(reg->n_unfired_astars == 0)
                         && likely((int32_t)si != t2_bail_si)
                         && reg->tier2_sb_at[si] >= 0) {
                        core_tier2_sb_t *sb = &(reg->tier2_sbs[reg->tier2_sb_at[si]]);
                        if (tier2_sb_ready(reg, sb)
                            && tier2_sb_can_run_2s(reg, sb, is_vhdl_reg)) {
                           todo[w] |= (UINT64_C(1) << bit);
                           int64_t t2r = call_tier2_sb(
                              reg, sb, todo, fd, &mwd, args, tlab);
                           if (unlikely(is_vhdl_reg && t2r < 0)) {
                              core_record_trap(reg, t2r);
                              reg->mw_dirty_mask = mwd;
                              return any_changed;
                           }
                           t2r = vhdl_strip_2s_ieee_warn(reg, CORE_NO_SLOT, t2r,
                                                         is_vhdl_reg);
                           const uint32_t sb_ran = (uint32_t)((uint64_t)t2r >> 16);
                           ran_cnt += sb_ran;
                           reg->st_comb_2s += sb_ran;
                           reg->st_tier2_calls++;
                           for (uint32_t tw = 0; tw < smw; tw++) {
                              if (todo[tw] != 0)
                                 todo_sum |= (UINT64_C(1) << tw);
                           }
                           if (t2r & 2)  any_changed = true;
                           if (t2r & 4)  reg->out_pub_dirty = true;
                           if (t2r & 8)  reg->deriv_clk_step_chg = true;
                           if (t2r & 16) reg->deriv_arst_step_chg = true;
                           if (unlikely((t2r & 1) != 0)) {
                              reg->st_tier2_bails++;
                              const uint32_t bsi = (uint32_t)(((uint64_t)t2r >> 8) & 0xffu);
                              t2_bail_si = (int32_t)bsi;
                              if (unlikely(t2r & 32)) {
                                 if (todo[w] == 0)
                                    todo_sum &= ~(UINT64_C(1) << w);
                                 any_back = true;
                                 break;
                              }
                              if (bsi != si)
                                 continue;
                              todo[w] &= ~(UINT64_C(1) << bit);
                           }
                           else if (unlikely(t2r & 32)) {
                              if (todo[w] == 0)
                                 todo_sum &= ~(UINT64_C(1) << w);
                              any_back = true;
                              break;
                           }
                           else {
                              continue;
                           }
                        }
                     }
                     const bool t2_bailed = unlikely((int32_t)si == t2_bail_si);
                     if (unlikely(t2_bailed))
                        t2_bail_si = -1;
                     ran_cnt++;
                     uint32_t cmask = eval_one_step_ex(reg, si, f4, args, tlab, wdirty, t2_bailed, is_vhdl_reg);
                     if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending)) {
                        reg->mw_dirty_mask = mwd;
                        return any_changed;
                     }
                     if (cmask != 0) {
                        any_changed = true;
                        const uint32_t chg_off = steps[si].chg_off;
                        uint32_t cflags = 0;
                        bool step_back = false;
                        while (cmask != 0) {
                           const uint32_t g = (uint32_t)__builtin_ctz(cmask);
                           cmask &= cmask - 1u;
                           const uint32_t gi = chg_off + g;
                           const core_desc_chg_grp_t *cg = &(all_grps[gi]);
                           cflags |= cg->flags;
                           desc_smask_or(fd, bpool, chg_ff[gi]);
                           mwd |= chg_mw[gi];
                           const core_desc_smask_t sm = cg->succ;
                           if (sm.n_w > 0) {
                              const uint64_t *src = u64_pool + sm.off;
                              for (uint32_t k = 0; k < sm.n_w; k++) {
                                 const uint64_t v = src[k];
                                 if (v != 0) {
                                    const uint32_t wk = (uint32_t)sm.lo_w + k;
                                    todo[wk] |= v;
                                    todo_sum |= UINT64_C(1) << wk;
                                 }
                              }
                           }
                           if (unlikely(chg_back[gi]))
                              step_back = true;
                        }
                        if (unlikely(cflags != 0)) {
                           if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT)) {
                              core_smask_set(reg->ran_steps, si, smw);
                              reg->out_pub_dirty = true;
                           }
                           if (cflags & CORE_CHG_FEEDS_DCLK)
                              reg->deriv_clk_step_chg = true;
                           if (cflags & CORE_CHG_FEEDS_DARST)
                              reg->deriv_arst_step_chg = true;
                        }
                        if (unlikely(step_back)) {
                           if (todo[w] == 0)
                              todo_sum &= ~(UINT64_C(1) << w);
                           any_back = true;
                           break;
                        }
                     }
                  }
               }
               if (unlikely(any_back))
                  break;
               todo_sum &= ~(UINT64_C(1) << w);
               if (++w >= smw)
                  break;
            }
         } while (unlikely(any_back));
      }
      else {
         bool any_back;
         do {
            any_back = false;
            for (uint32_t w = 0; w < smw; w++) {
               while (todo[w] != 0) {
                  const uint32_t bit = (uint32_t)__builtin_ctzll(todo[w]);
                  todo[w] &= todo[w] - 1u;
                  const uint32_t si = w * 64u + bit;
                  if (likely(si < nsteps)) {
                     ran_cnt++;
                     uint32_t cmask = eval_one_step_ex(reg, si, f4, args, tlab, wdirty, false, is_vhdl_reg);
                     if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending)) {
                        reg->mw_dirty_mask = mwd;
                        return any_changed;
                     }
                     if (cmask != 0) {
                        any_changed = true;
                        const uint32_t chg_off = steps[si].chg_off;
                        uint32_t cflags = 0;
                        bool step_back = false;
                        while (cmask != 0) {
                           const uint32_t g = (uint32_t)__builtin_ctz(cmask);
                           cmask &= cmask - 1u;
                           const uint32_t gi = chg_off + g;
                           const core_desc_chg_grp_t *cg = &(all_grps[gi]);
                           cflags |= cg->flags;
                           desc_smask_or(fd, bpool, chg_ff[gi]);
                           mwd |= chg_mw[gi];
                           desc_smask_or(todo, u64_pool, cg->succ);
                           if (unlikely(chg_back[gi]))
                              step_back = true;
                        }
                        if (unlikely(cflags != 0)) {
                           if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT)) {
                              core_smask_set(reg->ran_steps, si, smw);
                              reg->out_pub_dirty = true;
                           }
                           if (cflags & CORE_CHG_FEEDS_DCLK)
                              reg->deriv_clk_step_chg = true;
                           if (cflags & CORE_CHG_FEEDS_DARST)
                              reg->deriv_arst_step_chg = true;
                        }
                        if (unlikely(step_back)) {
                           any_back = true;
                           break;
                        }
                     }
                  }
               }
               if (unlikely(any_back))
                  break;
            }
         } while (unlikely(any_back));
      }
      reg->mw_dirty_mask = mwd;

      if (wdirty && reg->wdirty_list[0] != 0)
         reg->out_pub_dirty = true;
      if (ran_cnt < nsteps)
         reg->st_comb_skipped += (nsteps - ran_cnt);
      return any_changed;
   }

   bool any_backward = false;
   do {
      any_backward = false;
      for (uint32_t w = 0; w < smw; w++) {
         while (todo[w] != 0) {
            const uint32_t bit = (uint32_t)__builtin_ctzll(todo[w]);
            todo[w] &= todo[w] - 1u;
            const uint32_t si = w * 64u + bit;
            if (si < nsteps) {
               ran_cnt++;
               uint32_t cmask = eval_one_step_ex(reg, si, f4, args, tlab, wdirty, false, is_vhdl_reg);
               if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
                  return any_changed;
               if (cmask != 0) {
                  any_changed = true;
                  const core_desc_step_t *st = &(d->steps[si]);
                  const core_desc_chg_grp_t *grps = d->chg_grps + st->chg_off;
                  uint32_t cflags = 0;
                  bool step_back = false;
                  while (cmask != 0) {
                     const uint32_t g = (uint32_t)__builtin_ctz(cmask);
                     cmask &= cmask - 1u;
                     const core_desc_chg_grp_t *cg = &(grps[g]);
                     cflags |= cg->flags;
                     mark_dirty_banks(reg, cg->cons_ff_off, cg->cons_ff_count,
                                      cg->cons_mw_off, cg->cons_mw_count);
                     const core_desc_smask_t sm = cg->succ;
                     if (sm.n_w > 0) {
                        const uint64_t *src = u64_pool + sm.off;
                        for (uint32_t k = 0; k < sm.n_w; k++) {
                           const uint32_t wk = (uint32_t)sm.lo_w + k;
                           const uint64_t add = src[k];
                           if (add != 0) {
                              todo[wk] |= add;
                              if (unlikely(wk < w
                                           || (wk == w
                                               && (add & ((UINT64_C(1) << bit) - 1u)) != 0)))
                                 step_back = true;
                           }
                        }
                     }
                  }
                  if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT)) {
                     core_smask_set(reg->ran_steps, si, smw);
                     reg->out_pub_dirty = true;
                  }
                  if (cflags & CORE_CHG_FEEDS_DCLK)
                     reg->deriv_clk_step_chg = true;
                  if (cflags & CORE_CHG_FEEDS_DARST)
                     reg->deriv_arst_step_chg = true;
                  if (unlikely(step_back)) {
                     any_backward = true;
                     break;
                  }
               }
            }
         }
         if (unlikely(any_backward))
            break;
      }
   } while (unlikely(any_backward));

   if (wdirty && reg->wdirty_list[0] != 0)
      reg->out_pub_dirty = true;
   if (ran_cnt < nsteps)
      reg->st_comb_skipped += (nsteps - ran_cnt);
   return any_changed;
}

static __attribute__((noinline)) bool eval_region_steps_wd(
   core_rt_region_t *reg, bool force_4s_override, bool force_all)
{
   if (unlikely(reg->is_vhdl))
      return eval_region_steps_ex(reg, force_4s_override, force_all, true, true);
   return eval_region_steps_ex(reg, force_4s_override, force_all, true, false);
}

static __attribute__((noinline)) bool eval_region_steps_vhdl(
   core_rt_region_t *reg, bool force_4s_override, bool force_all)
{
   return eval_region_steps_ex(reg, force_4s_override, force_all, false, true);
}

static bool eval_region_steps(core_rt_region_t *reg, bool force_4s_override,
                              bool force_all)
{
   if (unlikely(reg->wdirty_bmap != NULL))
      return eval_region_steps_wd(reg, force_4s_override, force_all);
   if (unlikely(reg->is_vhdl))
      return eval_region_steps_vhdl(reg, force_4s_override, force_all);
   return eval_region_steps_ex(reg, force_4s_override, force_all, false, false);
}

static uint8_t read_raw_sig_bit4(const rt_signal_t *sig, int32_t sig_off,
                                 uint32_t width, uint32_t bit, bool use_last)
{
   const uint8_t *data = sig->shared.data + (use_last ? sig->shared.size : 0);
   const uint32_t msb_off = (uint32_t)sig_off + width - 1u - bit;
   uint64_t a, b;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const uint64_t *src_a = (const uint64_t *)data;
      const uint32_t sbit = sig_w - 1u - msb_off;
      a = (src_a[sbit >> 6] >> (sbit & 63u)) & 1u;
      b = (sig->shared.flags & SIG_F_PACKED4)
         ? (src_a[sig_nw + (sbit >> 6)] >> (sbit & 63u)) & 1u : 0;
   }
   else {
      static const uint8_t std_map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
      const uint8_t raw = data[msb_off];
      const uint8_t v = (sig->shared.flags & SIG_F_STD_LOGIC)
         ? (raw < 9 ? std_map[raw] : 3) : (raw & 3u);
      a = v & 1u;
      b = (v >> 1) & 1u;
   }
   return (uint8_t)((b << 1) | a);
}

static int32_t find_input_for_slot(const core_desc_view_t *d, uint32_t slot,
                                   uint32_t bit, uint32_t *out_bit)
{
   for (uint32_t i = 0; i < d->hdr->n_inputs; i++) {
      const core_desc_io_t *io = &(d->inputs[i]);
      if (io->slot == CORE_NO_SLOT)
         continue;
      if (slot >= io->slot && slot < io->slot + io->nwords) {
         const uint32_t ib = (slot - io->slot) * 64u + bit;
         if (ib < io->width) {
            *out_bit = ib;
            return (int32_t)i;
         }
      }
   }
   return -1;
}

static inline uint8_t read_prim_dom_in_bit4(const core_rt_region_t *reg,
                                            core_dom_in_t di,
                                            uint32_t slot, uint32_t bit)
{
   if (reg->two_state_mode && di.in_idx >= 0) {
      const core_sig_bind_t *sb = &(reg->in_sigs[di.in_idx]);
      const rt_signal_t *sig = sb->sig;
      if (likely(sig != NULL)) {
         const core_desc_io_t *io = &(reg->d.inputs[di.in_idx]);
         if (likely(io->width == 1
                    && !(sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC))))
            return sig->shared.data[sb->offset] & 3u;
         return read_raw_sig_bit4(sig, sb->offset, io->width, di.bit, false);
      }
   }
   return read_state_bit4(reg, slot, bit);
}

static bool check_clk_domains(core_rt_region_t *reg, bool want_derived)
{
   const core_desc_view_t *d = &(reg->d);
   bool any = false;
   if (want_derived) {
      const uint64_t *sa = reg->state_a;
      const uint64_t *sb = reg->state_b;
      for (unsigned gi = 0; gi < reg->deriv_clk_wgrps.count; gi++) {
         core_clk_wgrp_t *wg = &(reg->deriv_clk_wgrps.items[gi]);
         const uint64_t wa = sa[wg->word_slot];
         const uint64_t wb = sb[wg->word_slot];
         if (likely(wa == wg->prev_a && wb == wg->prev_b))
            continue;
         wg->prev_a = wa;
         wg->prev_b = wb;
         const uint32_t *doms = reg->deriv_clk_wdoms.items + wg->dom_off;
         for (uint32_t k = 0; k < wg->dom_count; k++) {
            const uint32_t i = doms[k];
            const core_desc_clk_dom_t *cd = &(d->clk_domains[i]);
            const uint32_t b = cd->clk_bit & 63u;
            const uint8_t cur = (uint8_t)((((wb >> b) & 1u) << 1) | ((wa >> b) & 1u));
            const uint8_t old = reg->prev_clk[i];
            if (cur != old) {
               reg->prev_clk[i] = cur;
               if (is_clk_edge(old, cur, (core_edge_t)cd->clk_edge,
                               cd->is_derived)) {
                  if (!reg->clk_triggered[i]) {
                     reg->clk_triggered[i] = 1;
                     APUSH(reg->triggered_clks, i);
                     reg->n_triggered_clks++;
                     mgr_enqueue_trig(reg);
                  }
                  any = true;
               }
            }
         }
      }
      return any;
   }

   const bool check_all = reg->clk_check_all || reg->has_unmapped_prim_clk;
   const uint32_t *list;
   unsigned count;
   if (likely(!check_all)) {
      list = reg->dirty_prim_clks.items;
      count = reg->dirty_prim_clks.count;
      for (unsigned k = 0; k < count; k++)
         reg->prim_clk_dirty[list[k]] = 0;
      reg->dirty_prim_clks.count = 0;
   }
   else {
      reg->clk_check_all = false;
      for (unsigned k = 0; k < reg->dirty_prim_clks.count; k++)
         reg->prim_clk_dirty[reg->dirty_prim_clks.items[k]] = 0;
      reg->dirty_prim_clks.count = 0;
      list = reg->prim_clk_doms.items;
      count = reg->prim_clk_doms.count;
   }

   for (unsigned k = 0; k < count; k++) {
      const uint32_t i = list[k];
      const core_desc_clk_dom_t *cd = &(d->clk_domains[i]);
      const uint8_t cur = read_prim_dom_in_bit4(reg, reg->clk_dom_in[i],
                                                cd->clk_slot, cd->clk_bit);
      const uint8_t old = reg->prev_clk[i];
      if (cur != old) {
         reg->prev_clk[i] = cur;
         if (is_clk_edge(old, cur, (core_edge_t)cd->clk_edge,
                         cd->is_derived)) {
            if (!reg->clk_triggered[i]) {
               reg->clk_triggered[i] = 1;
               APUSH(reg->triggered_clks, i);
               reg->n_triggered_clks++;
               mgr_enqueue_trig(reg);
            }
            any = true;
         }
      }
   }
   return any;
}

static bool check_arst_domains(core_rt_region_t *reg, bool want_derived)
{
   const core_desc_view_t *d = &(reg->d);
   bool any = false;
   if (want_derived) {
      const uint64_t *sa = reg->state_a;
      const uint64_t *sb = reg->state_b;
      for (unsigned gi = 0; gi < reg->deriv_arst_wgrps.count; gi++) {
         core_clk_wgrp_t *wg = &(reg->deriv_arst_wgrps.items[gi]);
         const uint64_t wa = sa[wg->word_slot];
         const uint64_t wb = sb[wg->word_slot];
         if (likely(wa == wg->prev_a && wb == wg->prev_b))
            continue;
         wg->prev_a = wa;
         wg->prev_b = wb;
         const uint32_t *doms = reg->deriv_arst_wdoms.items + wg->dom_off;
         for (uint32_t k = 0; k < wg->dom_count; k++) {
            const uint32_t i = doms[k];
            const core_desc_arst_dom_t *ad = &(d->arst_domains[i]);
            const uint32_t b = ad->rst_bit & 63u;
            const uint8_t cur = (uint8_t)((((wb >> b) & 1u) << 1) | ((wa >> b) & 1u));
            const uint8_t old = reg->prev_rst[i];
            if (cur != old) {
               reg->prev_rst[i] = cur;
               if (is_arst_active_edge(old, cur, (core_edge_t)ad->rst_edge)) {
                  if (!reg->arst_pending[i]) {
                     reg->arst_pending[i] = 1;
                     APUSH(reg->pending_arsts, i);
                     reg->n_pending_commits++;
                     mgr_enqueue_commit(reg);
                  }
                  any = true;
               }
               else if (is_arst_x_edge(old, cur, (core_edge_t)ad->rst_edge)) {
                  if (!reg->arst_x_triggered[i]) {
                     reg->arst_x_triggered[i] = 1;
                     APUSH(reg->triggered_arst_x, i);
                     reg->n_triggered_clks++;
                     mgr_enqueue_trig(reg);
                  }
                  any = true;
               }
            }
         }
      }
      return any;
   }

   const bool check_all = reg->rst_check_all || reg->has_unmapped_prim_arst;
   const uint32_t *list;
   unsigned count;
   if (likely(!check_all)) {
      list = reg->dirty_prim_arsts.items;
      count = reg->dirty_prim_arsts.count;
      for (unsigned k = 0; k < count; k++)
         reg->prim_arst_dirty[list[k]] = 0;
      reg->dirty_prim_arsts.count = 0;
   }
   else {
      reg->rst_check_all = false;
      for (unsigned k = 0; k < reg->dirty_prim_arsts.count; k++)
         reg->prim_arst_dirty[reg->dirty_prim_arsts.items[k]] = 0;
      reg->dirty_prim_arsts.count = 0;
      list = reg->prim_arst_doms.items;
      count = reg->prim_arst_doms.count;
   }

   for (unsigned k = 0; k < count; k++) {
      const uint32_t i = list[k];
      const core_desc_arst_dom_t *ad = &(d->arst_domains[i]);
      const uint8_t cur = read_prim_dom_in_bit4(reg, reg->arst_dom_in[i],
                                                ad->rst_slot, ad->rst_bit);
      const uint8_t old = reg->prev_rst[i];
      if (cur != old) {
         reg->prev_rst[i] = cur;
         if (is_arst_active_edge(old, cur, (core_edge_t)ad->rst_edge)) {
            if (!reg->arst_pending[i]) {
               reg->arst_pending[i] = 1;
               APUSH(reg->pending_arsts, i);
               reg->n_pending_commits++;
               mgr_enqueue_commit(reg);
            }
            any = true;
         }
         else if (!(d->hdr->flags & CORE_REG_VHDL)
                  && is_arst_x_edge(old, cur, (core_edge_t)ad->rst_edge)) {
            if (!reg->arst_x_triggered[i]) {
               reg->arst_x_triggered[i] = 1;
               APUSH(reg->triggered_arst_x, i);
               reg->n_triggered_clks++;
               mgr_enqueue_trig(reg);
            }
            any = true;
         }
      }
   }
   return any;
}

static inline __attribute__((always_inline)) void sample_one_ff_bank_ex(
   core_rt_region_t *reg, uint32_t bkid, bool f4,
   jit_scalar_t *args, tlab_t *tlab, bool is_vhdl_reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_ff_bank_t *bk = &(d->ff_banks[bkid]);
   if (unlikely(is_vhdl_reg && vhdl_step_pre_check(reg, bk->dep_mask))) {
      if (reg->vhdl_mode == VHDL_MODE_CORE) {
         reg->n_pending_commits++;
         mgr_enqueue_commit(reg);
      }
      return;
   }
   core_bail_state_t *bs = &(reg->ff_bail[bkid]);
   bool ran_2s = false;
   bool has_dirty_x = false;
   if (!f4 && !reg->two_state_mode
       && (unlikely(is_vhdl_reg)
           || unlikely(reg_unit_has_x(reg, reg->ff_cur_has_x, bkid, bk->x_bit)))) {
      for (uint32_t w = 0; w < bk->nwords; w++)
         if (reg->state_b[bk->state_off + w] != 0) {
            has_dirty_x = true;
            break;
         }
   }
   int64_t ret_2s = 0;
   if (!f4 && !has_dirty_x
       && unit_can_run_2s(reg, bk->dep_mask, bk->rd_off, bk->rd_count, bs)) {
      ret_2s = call_ff_2s_at(reg, &(reg->ff_2s[bkid]), args, tlab);
      if (unlikely(is_vhdl_reg && ret_2s < 0)) {
         core_record_trap(reg, ret_2s);
         if (reg->vhdl_mode == VHDL_MODE_CORE) {
            reg->n_pending_commits++;
            mgr_enqueue_commit(reg);
         }
         return;
      }
      ret_2s = vhdl_strip_2s_ieee_warn(reg, bk->x_bit, ret_2s, is_vhdl_reg);
      if (likely((ret_2s & 1) == 0)) {
         bail_on_ok(bs);
         reg->st_ff_2s++;
         reg->ff_bank_4s[bkid] = 0;
         reg->ff_bank_has_x[bkid] = 0;
         ran_2s = true;
      }
      else {
         bail_on_bail(bs);
         reg->st_ff_bails++;
      }
   }
   if (ran_2s && (ret_2s & 2) == 0 && !reg->ff_bank_pending[bkid]
       && (reg->two_state_mode || !xbit_test(reg, bk->x_bit))
       && reg->n_unfired_astars == 0) {
      reg->st_ff_unchanged++;
      return;
   }
   if (!ran_2s) {
      const int64_t hx = call_ff_4s_at(reg, &(reg->ff_4s[bkid]), args, tlab);
      if (unlikely(is_vhdl_reg && hx < 0)) {
         core_record_trap(reg, hx);
         if (reg->vhdl_mode == VHDL_MODE_CORE) {
            reg->n_pending_commits++;
            mgr_enqueue_commit(reg);
         }
         return;
      }
      reg->st_ff_4s++;
      reg->ff_4s_cnt[bkid]++;
      if (unlikely(is_vhdl_reg))
         vhdl_post_4s_check(reg, bk->x_bit, hx, false);
      reg->ff_bank_4s[bkid] = 1;
      reg->ff_bank_has_x[bkid] = ((hx & 1) != 0) ? 1 : 0;
   }
   if (!reg->ff_bank_pending[bkid]) {
      reg->ff_bank_pending[bkid] = 1;
      APUSH(reg->pending_ff_banks, bkid);
      reg->n_pending_commits++;
      mgr_enqueue_commit(reg);
   }
}

static inline __attribute__((always_inline)) void sample_one_mw_bank_ex(
   core_rt_region_t *reg, uint32_t mbid, bool f4,
   jit_scalar_t *args, tlab_t *tlab, bool is_vhdl_reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_mw_bank_t *mb = &(d->mw_banks[mbid]);
   if (unlikely(is_vhdl_reg && vhdl_step_pre_check(reg, mb->dep_mask))) {
      if (reg->vhdl_mode == VHDL_MODE_CORE) {
         reg->n_pending_commits++;
         mgr_enqueue_commit(reg);
      }
      return;
   }
   core_bail_state_t *bs = &(reg->mw_bail[mbid]);
   bool ran_2s = false;
   uint64_t en_mask = 0;
   if (!f4 && unit_can_run_2s(reg, mb->dep_mask, mb->rd_off, mb->rd_count, bs)) {
      int64_t ret = call_ff_2s_at(reg, &(reg->mw_2s[mbid]), args, tlab);
      if (unlikely(is_vhdl_reg && ret < 0)) {
         core_record_trap(reg, ret);
         if (reg->vhdl_mode == VHDL_MODE_CORE) {
            reg->n_pending_commits++;
            mgr_enqueue_commit(reg);
         }
         return;
      }
      ret = vhdl_strip_2s_ieee_warn(reg, CORE_NO_SLOT, ret, is_vhdl_reg);
      if (likely((ret & 1) == 0)) {
         bail_on_ok(bs);
         reg->st_mw_2s++;
         reg->mw_bank_4s[mbid] = 0;
         en_mask = ((uint64_t)ret >> 1) & CBC_MW_EN_MASK;
         ran_2s = true;
      }
      else {
         bail_on_bail(bs);
         reg->st_mw_bails++;
      }
   }
   if (!ran_2s) {
      const int64_t ret = call_ff_4s_at(reg, &(reg->mw_4s[mbid]), args, tlab);
      if (unlikely(is_vhdl_reg && ret < 0)) {
         core_record_trap(reg, ret);
         if (reg->vhdl_mode == VHDL_MODE_CORE) {
            reg->n_pending_commits++;
            mgr_enqueue_commit(reg);
         }
         return;
      }
      reg->st_mw_4s++;
      reg->mw_4s_cnt[mbid]++;
      if (unlikely(is_vhdl_reg))
         vhdl_post_4s_check(reg, CORE_NO_SLOT, ret, false);
      reg->mw_bank_4s[mbid] = 1;
      en_mask = ((uint64_t)ret >> 1) & CBC_MW_EN_MASK;
   }
   reg->mw_bank_en_mask[mbid] = en_mask;
   if (en_mask == 0 && !reg->mw_bank_pending[mbid]) {
      set_mw_bank_last_en(reg, mbid, 0);
      return;
   }
   if (!reg->mw_bank_pending[mbid]) {
      reg->mw_bank_pending[mbid] = 1;
      APUSH(reg->pending_mw_banks, mbid);
      reg->n_pending_commits++;
      mgr_enqueue_commit(reg);
   }
}

static inline void mgr_enqueue_sva_pend(core_rt_region_t *reg)
{
   if (!reg->in_sva_pend_q) {
      reg->in_sva_pend_q = true;
      APUSH(reg->mgr->sva_pend_regs, reg);
      reg->mgr->any_sva_pending = true;
   }
}

static inline uint64_t core_sva_read_leaf_mask(const core_rt_region_t *reg,
                                               uint32_t si)
{
   const core_desc_sva_t *ds = &(reg->d.svas[si]);
   const uint64_t mask = ds->nleaves >= 64 ? UINT64_MAX
      : ((UINT64_C(1) << ds->nleaves) - 1u);
   if (ds->flags & CORE_SVA_F_LEAF_CONST)
      return ds->leaf_const_mask & mask;
   if (ds->leaf_slot == CORE_NO_SLOT)
      return 0;
   return (reg->state_a[ds->leaf_slot] & ~reg->state_b[ds->leaf_slot]) & mask;
}

static inline bool core_sva_read_live_dis(const core_rt_region_t *reg,
                                          uint32_t si)
{
   const core_desc_sva_t *ds = &(reg->d.svas[si]);
   if (!(ds->flags & CORE_SVA_F_HAS_DIS))
      return false;
   if (ds->flags & CORE_SVA_F_DIS_CONST)
      return (ds->flags & CORE_SVA_F_DIS_CONST1) != 0;
   if (ds->dis_slot == CORE_NO_SLOT)
      return false;
   return ((reg->state_a[ds->dis_slot] & ~reg->state_b[ds->dis_slot]) & 1u) != 0;
}

static void core_sva_snapshot_preponed(rt_model_t *m, core_rt_region_t *reg)
{
   const uint64_t now = m != NULL ? (uint64_t)model_now(m, NULL) : 0;
   if (now == reg->sva_shadow_time)
      return;
   reg->sva_shadow_time = now;

   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   for (uint32_t si = 0; si < h->n_svas; si++)
      reg->sva_preponed_mask[si] = core_sva_read_leaf_mask(reg, si);

   for (uint32_t hi = 0; hi < h->n_sva_hists; hi++) {
      const core_desc_sva_hist_t *dh = &(d->sva_hists[hi]);
      const uint64_t wm = width_mask64(dh->width);
      uint64_t ha = 0, hb = 0;
      if (dh->flags & CORE_SVA_HF_ARG_CONST) {
         ha = dh->arg_const_a & wm;
         hb = dh->arg_const_b & wm;
      }
      else if (dh->arg_slot != CORE_NO_SLOT) {
         ha = reg->state_a[dh->arg_slot] & wm;
         hb = reg->state_b[dh->arg_slot] & wm;
      }
      if (reg->two_state_mode) {
         ha &= ~hb;
         hb = 0;
      }
      reg->sva_preponed_ha[hi] = ha;
      reg->sva_preponed_hb[hi] = hb;

      uint8_t gate = 1;
      if (dh->flags & CORE_SVA_HF_HAS_GATE) {
         if (dh->flags & CORE_SVA_HF_GATE_CONST)
            gate = (dh->flags & CORE_SVA_HF_GATE_CONST1) ? 1 : 0;
         else if (dh->gate_slot != CORE_NO_SLOT)
            gate = ((reg->state_a[dh->gate_slot] & ~reg->state_b[dh->gate_slot]) & 1u) ? 1 : 0;
         else
            gate = 0;
      }
      reg->sva_preponed_hgate[hi] = gate;
   }
}

static void core_sva_check_disables(core_rt_region_t *reg)
{
   const uint32_t ns = reg->d.hdr->n_svas;
   for (uint32_t si = 0; si < ns; si++) {
      if (reg->sva_sticky_dis[si])
         continue;
      if (core_sva_read_live_dis(reg, si))
         reg->sva_sticky_dis[si] = 1;
   }
}

static inline void sample_one_ff_bank(core_rt_region_t *reg, uint32_t bkid, bool f4,
                                      jit_scalar_t *args, tlab_t *tlab)
{
   if (unlikely(reg->is_vhdl))
      sample_one_ff_bank_ex(reg, bkid, f4, args, tlab, true);
   else
      sample_one_ff_bank_ex(reg, bkid, f4, args, tlab, false);
}

static inline void sample_one_mw_bank(core_rt_region_t *reg, uint32_t mbid, bool f4,
                                      jit_scalar_t *args, tlab_t *tlab)
{
   if (unlikely(reg->is_vhdl))
      sample_one_mw_bank_ex(reg, mbid, f4, args, tlab, true);
   else
      sample_one_mw_bank_ex(reg, mbid, f4, args, tlab, false);
}

static inline __attribute__((always_inline)) void sample_triggered_clks_ex(
   core_rt_region_t *reg, bool is_vhdl_reg)
{
   if (reg->triggered_clks.count == 0 && reg->triggered_arst_x.count == 0)
      return;

   const core_desc_view_t *d = &(reg->d);
   const bool f4 = reg->force_4s;
   jit_scalar_t *args = core_batch_args;
   tlab_t *tlab = core_tlab;
   svcore_mt_reg_t *mt = reg->mt;
   svcore_mt_pool_t *mt_pool = reg->mgr->mt_pool;

   if (unlikely(reg->triggered_arst_x.count > 0 && mt != NULL))
      svcore_mt_invalidate_presample(mt);

   for (unsigned ti = 0; ti < reg->triggered_clks.count; ti++) {
      const uint32_t i = reg->triggered_clks.items[ti];
      reg->clk_triggered[i] = 0;

      if (unlikely(reg->has_svas && reg->cd_sva_cnt[i] > 0)) {
         if (!reg->sva_clk_pending[i]) {
            reg->sva_clk_pending[i] = 1;
            APUSH(reg->sva_pend_clks, i);
            mgr_enqueue_sva_pend(reg);
         }
      }

      if (unlikely(reg->has_seq_viols)) {
         const uint32_t nv = d->hdr->n_viols;
         for (uint32_t vi = 0; vi < nv; vi++) {
            const core_desc_viol_t *vl = &(d->viols[vi]);
            if (!(vl->flags & CORE_VIOL_F_IS_SEQ) || vl->clk_dom_id != i)
               continue;
            const bool hit = (vl->flags & CORE_VIOL_F_COND_CONST1)
               || viol_slot_def1(reg, vl->cond_slot);
            reg->seq_viol_hit[vi] = hit ? 1 : 0;
            if (hit)
               mgr_enqueue_viol(reg);
         }
      }

      if (likely(reg->bank_mask_ok)) {
         const uint64_t *cm = reg->cd_ff_mask[i];
         const bool has_pre = unlikely(mt != NULL && mt->has_presampled && !f4);
         uint32_t mt_miss_buf[256];
         uint32_t n_mt_miss = 0;
         const bool use_mt_sample = (mt != NULL && mt_pool != NULL
                                  && (mt->ewma_calibrated || mt->cal_phase == 2u) && !mt->mt_bypass);
         for (unsigned w = 0; w < 4; w++) {
            const uint64_t dom_m = cm[w];
            if (dom_m == 0)
               continue;
            uint64_t act = dom_m & reg->ff_dirty_mask[w];
            uint64_t pre = has_pre ? (dom_m & mt->presampled_ff[w] & ~act) : 0u;
            if (has_pre && (act & mt->presampled_ff[w]) != 0u)
               mt->presampled_ff[w] &= ~act;
            if (pre != 0u) {
               mt->presampled_ff[w] &= ~pre;
               mt->presample_hits += (uint32_t)__builtin_popcountll(pre);
               uint64_t pm = pre;
               while (pm != 0u) {
                  const uint32_t bkid = w * 64u + (uint32_t)__builtin_ctzll(pm);
                  pm &= pm - 1u;
                  reg->ff_bank_4s[bkid] = mt->presample_4s[bkid];
                  reg->ff_bank_has_x[bkid] = mt->presample_has_x[bkid];
                  if (!reg->ff_bank_pending[bkid]) {
                     reg->ff_bank_pending[bkid] = 1;
                     APUSH(reg->pending_ff_banks, bkid);
                     reg->n_pending_commits++;
                     mgr_enqueue_commit(reg);
                  }
               }
            }
            if (act == 0) {
               reg->st_ff_skipped += (uint32_t)__builtin_popcountll(dom_m & ~pre);
               continue;
            }
            reg->ff_dirty_mask[w] &= ~act;
            reg->st_ff_skipped += (uint32_t)__builtin_popcountll(dom_m & ~(act | pre));
            if (use_mt_sample) {
               while (act != 0) {
                  const uint32_t bkid = w * 64u + (uint32_t)__builtin_ctzll(act);
                  act &= act - 1u;
                  mt_miss_buf[n_mt_miss++] = bkid;
               }
            }
            else {
               while (act != 0) {
                  const uint32_t bkid = w * 64u + (uint32_t)__builtin_ctzll(act);
                  act &= act - 1u;
                  sample_one_ff_bank_ex(reg, bkid, f4, args, tlab, is_vhdl_reg);
                  if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
                     goto clk_trap_out;
               }
            }
         }
         if (n_mt_miss > 0) {
            mt->presample_misses += n_mt_miss;
            if (n_mt_miss >= 16u) {
               svcore_mt_run_active_sample(mt_pool, mt, mt_miss_buf, n_mt_miss, f4);
               const uint32_t active_t = MIN(mt_pool->nthreads, mt->n_tiles);
               for (uint32_t ti2 = 0; ti2 < active_t; ti2++) {
                  reg->st_ff_2s    += mt_pool->workers[ti2].st_ff_2s;
                  reg->st_ff_4s    += mt_pool->workers[ti2].st_ff_4s;
                  reg->st_ff_bails += mt_pool->workers[ti2].st_ff_bails;
               }
               for (uint32_t mi = 0; mi < n_mt_miss; mi++) {
                  const uint32_t bkid = mt_miss_buf[mi];
                  if (!reg->ff_bank_pending[bkid]) {
                     reg->ff_bank_pending[bkid] = 1;
                     APUSH(reg->pending_ff_banks, bkid);
                     reg->n_pending_commits++;
                     mgr_enqueue_commit(reg);
                  }
               }
               if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
                  goto clk_trap_out;
            }
            else {
               for (uint32_t mi = 0; mi < n_mt_miss; mi++) {
                  sample_one_ff_bank_ex(reg, mt_miss_buf[mi], f4, args, tlab, is_vhdl_reg);
                  if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
                     goto clk_trap_out;
               }
            }
         }
         if (has_pre) {
            uint64_t any_p = 0;
            for (unsigned w = 0; w < 4; w++)
               any_p |= mt->presampled_ff[w];
            mt->has_presampled = (any_p != 0u);
         }

         const uint64_t mw_dom = reg->cd_mw_mask[i];
         if (mw_dom != 0) {
            uint64_t act = mw_dom & (reg->mw_dirty_mask | reg->mw_last_en_mask);
            reg->mw_dirty_mask &= ~act;
            reg->st_mw_skipped += (uint32_t)__builtin_popcountll(mw_dom & ~act);
            while (act != 0) {
               const uint32_t mbid = (uint32_t)__builtin_ctzll(act);
               act &= act - 1u;
               sample_one_mw_bank_ex(reg, mbid, f4, args, tlab, is_vhdl_reg);
               if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
                  goto clk_trap_out;
            }
         }
         continue;
      }

      if (likely(reg->bank_dyn_mask_ok)) {
         const core_desc_smask_t cm = reg->cd_ff_smask[i];
         const uint64_t *src = reg->bank_mask_pool + cm.off;
         const bool has_pre = unlikely(mt != NULL && mt->has_presampled && !f4);
         const bool use_mt_sample = (mt != NULL && mt_pool != NULL
                                  && (mt->ewma_calibrated || mt->cal_phase == 2u) && !mt->mt_bypass);
         uint32_t sbuf_miss[256];
         uint32_t *miss_buf = use_mt_sample
            ? (d->hdr->n_ff_banks <= 256u ? sbuf_miss
               : xmalloc_array(d->hdr->n_ff_banks, sizeof(uint32_t)))
            : NULL;
         uint32_t n_mt_miss = 0;
         for (uint32_t k = 0; k < cm.n_w; k++) {
            const uint64_t dom_m = src[k];
            if (dom_m == 0)
               continue;
            const uint32_t w = (uint32_t)cm.lo_w + k;
            uint64_t act = dom_m & reg->ff_dirty_words[w];
            uint64_t pre = has_pre ? (dom_m & mt->presampled_ff[w] & ~act) : 0u;
            if (has_pre && (act & mt->presampled_ff[w]) != 0u)
               mt->presampled_ff[w] &= ~act;
            if (pre != 0u) {
               mt->presampled_ff[w] &= ~pre;
               mt->presample_hits += (uint32_t)__builtin_popcountll(pre);
               uint64_t pm = pre;
               while (pm != 0u) {
                  const uint32_t bkid = w * 64u + (uint32_t)__builtin_ctzll(pm);
                  pm &= pm - 1u;
                  reg->ff_bank_4s[bkid] = mt->presample_4s[bkid];
                  reg->ff_bank_has_x[bkid] = mt->presample_has_x[bkid];
                  if (!reg->ff_bank_pending[bkid]) {
                     reg->ff_bank_pending[bkid] = 1;
                     APUSH(reg->pending_ff_banks, bkid);
                     reg->n_pending_commits++;
                     mgr_enqueue_commit(reg);
                  }
               }
            }
            if (act == 0) {
               reg->st_ff_skipped += (uint32_t)__builtin_popcountll(dom_m & ~pre);
               continue;
            }
            reg->ff_dirty_words[w] &= ~act;
            reg->st_ff_skipped += (uint32_t)__builtin_popcountll(dom_m & ~(act | pre));
            if (use_mt_sample) {
               while (act != 0) {
                  const uint32_t bkid = w * 64u + (uint32_t)__builtin_ctzll(act);
                  act &= act - 1u;
                  miss_buf[n_mt_miss++] = bkid;
               }
            }
            else {
               while (act != 0) {
                  const uint32_t bkid = w * 64u + (uint32_t)__builtin_ctzll(act);
                  act &= act - 1u;
                  sample_one_ff_bank_ex(reg, bkid, f4, args, tlab, is_vhdl_reg);
                  if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending)) {
                     if (miss_buf != NULL && miss_buf != sbuf_miss)
                        free(miss_buf);
                     goto clk_trap_out;
                  }
               }
            }
         }
         if (n_mt_miss > 0) {
            mt->presample_misses += n_mt_miss;
            if (n_mt_miss >= 16u) {
               svcore_mt_run_active_sample(mt_pool, mt, miss_buf, n_mt_miss, f4);
               const uint32_t active_t = MIN(mt_pool->nthreads, mt->n_tiles);
               for (uint32_t ti2 = 0; ti2 < active_t; ti2++) {
                  reg->st_ff_2s    += mt_pool->workers[ti2].st_ff_2s;
                  reg->st_ff_4s    += mt_pool->workers[ti2].st_ff_4s;
                  reg->st_ff_bails += mt_pool->workers[ti2].st_ff_bails;
               }
               for (uint32_t mi = 0; mi < n_mt_miss; mi++) {
                  const uint32_t bkid = miss_buf[mi];
                  if (!reg->ff_bank_pending[bkid]) {
                     reg->ff_bank_pending[bkid] = 1;
                     APUSH(reg->pending_ff_banks, bkid);
                     reg->n_pending_commits++;
                     mgr_enqueue_commit(reg);
                  }
               }
               if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending)) {
                  if (miss_buf != NULL && miss_buf != sbuf_miss)
                     free(miss_buf);
                  goto clk_trap_out;
               }
            }
            else {
               for (uint32_t mi = 0; mi < n_mt_miss; mi++) {
                  sample_one_ff_bank_ex(reg, miss_buf[mi], f4, args, tlab, is_vhdl_reg);
                  if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending)) {
                     if (miss_buf != NULL && miss_buf != sbuf_miss)
                        free(miss_buf);
                     goto clk_trap_out;
                  }
               }
            }
         }
         if (miss_buf != NULL && miss_buf != sbuf_miss)
            free(miss_buf);
         if (has_pre) {
            uint64_t any_p = 0;
            for (uint32_t w = 0; w < mt->ff_mask_words; w++)
               any_p |= mt->presampled_ff[w];
            mt->has_presampled = (any_p != 0u);
         }

         const uint64_t mw_dom = reg->cd_mw_mask[i];
         if (mw_dom != 0) {
            uint64_t act = mw_dom & (reg->mw_dirty_mask | reg->mw_last_en_mask);
            reg->mw_dirty_mask &= ~act;
            reg->st_mw_skipped += (uint32_t)__builtin_popcountll(mw_dom & ~act);
            while (act != 0) {
               const uint32_t mbid = (uint32_t)__builtin_ctzll(act);
               act &= act - 1u;
               sample_one_mw_bank_ex(reg, mbid, f4, args, tlab, is_vhdl_reg);
               if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
                  goto clk_trap_out;
            }
         }
         continue;
      }

      const core_desc_clk_dom_t *cd = &(d->clk_domains[i]);

      // Sample dirty FF banks only
      for (uint32_t k = 0; k < cd->ff_bank_count; k++) {
         const uint32_t bkid = d->u32_pool[cd->ff_bank_off + k];
         if (!reg->ff_bank_dirty[bkid]) {
            reg->st_ff_skipped++;
            continue;
         }
         clear_ff_bank_dirty(reg, bkid);
         sample_one_ff_bank_ex(reg, bkid, f4, args, tlab, is_vhdl_reg);
         if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
            goto clk_trap_out;
      }

      // Sample dirty or previously-enabled Memwr banks only
      for (uint32_t k = 0; k < cd->mw_bank_count; k++) {
         const uint32_t mbid = d->u32_pool[cd->mw_bank_off + k];
         if (!reg->mw_bank_dirty[mbid] && !reg->mw_bank_last_en[mbid]) {
            reg->st_mw_skipped++;
            continue;
         }
         clear_mw_bank_dirty(reg, mbid);
         sample_one_mw_bank_ex(reg, mbid, f4, args, tlab, is_vhdl_reg);
         if (unlikely(is_vhdl_reg && reg->vhdl_trap_pending))
            goto clk_trap_out;
      }
      continue;

    clk_trap_out:
      {
         // Preserve trapped and remaining clock domains so vhdl_collect_edge_sigs
         // hands every edge from this delta to Mode B.
         unsigned dst = 0;
         for (unsigned rti = ti; rti < reg->triggered_clks.count; rti++)
            reg->triggered_clks.items[dst++] = reg->triggered_clks.items[rti];
         reg->triggered_clks.count = dst;
         return;
      }
   }

   reg->triggered_clks.count = 0;

   // Async-reset edges into X/Z execute the else branch of processes sensitive
   // to that async-reset domain (IEEE 1800 Table 9-2 / section 12.4).
   for (unsigned ti = 0; ti < reg->triggered_arst_x.count; ti++) {
      const uint32_t ad_i = reg->triggered_arst_x.items[ti];
      reg->arst_x_triggered[ad_i] = 0;
      const core_desc_arst_dom_t *ad = &(d->arst_domains[ad_i]);
      if (unlikely(reg->has_seq_viols)) {
         const uint32_t nv = d->hdr->n_viols;
         for (uint32_t vi = 0; vi < nv; vi++) {
            const core_desc_viol_t *vl = &(d->viols[vi]);
            if (!(vl->flags & CORE_VIOL_F_IS_SEQ) || vl->arst_dom_id != ad_i)
               continue;
            // Only else-branch violations (those without rst_slot/rst_const1) fire on X/Z edge
            if (vl->rst_slot != CORE_NO_SLOT || (vl->flags & CORE_VIOL_F_RST_CONST1))
               continue;
            const bool hit = (vl->flags & CORE_VIOL_F_COND_CONST1)
               || viol_slot_def1(reg, vl->cond_slot);
            reg->seq_viol_hit[vi] = hit ? 1 : 0;
            if (hit)
               mgr_enqueue_viol(reg);
         }
      }
      for (uint32_t k = 0; k < ad->xedge_ff_count; k++) {
         const uint32_t bkid = d->u32_pool[ad->xedge_ff_off + k];
         if (!reg->ff_bank_pending[bkid])
            sample_one_ff_bank(reg, bkid, true, args, tlab);
      }
      for (uint32_t k = 0; k < ad->xedge_mw_count; k++) {
         const uint32_t mbid = d->u32_pool[ad->xedge_mw_off + k];
         if (!reg->mw_bank_pending[mbid])
            sample_one_mw_bank(reg, mbid, true, args, tlab);
      }
      if (ad->xedge_p_count > 0 && !reg->arst_xp_pending[ad_i]) {
         reg->arst_xp_pending[ad_i] = 1;
         APUSH(reg->pending_arst_xp, ad_i);
         reg->n_pending_commits++;
         mgr_enqueue_commit(reg);
      }
   }
   reg->triggered_arst_x.count = 0;
   reg->n_triggered_clks = 0;
}

static __attribute__((noinline)) void sample_triggered_clks_vhdl(
   core_rt_region_t *reg)
{
   sample_triggered_clks_ex(reg, true);
}

static void sample_triggered_clks(core_rt_region_t *reg)
{
   if (unlikely(reg->is_vhdl))
      sample_triggered_clks_vhdl(reg);
   else
      sample_triggered_clks_ex(reg, false);
}

static __attribute__((noinline)) void sample_triggered_clks_mixed(
   core_rt_region_t *reg, bool want_vhdl)
{
   if (reg->triggered_clks.count == 0 && reg->triggered_arst_x.count == 0)
      return;

   uint32_t keep_clks_s[32], *keep_clks = keep_clks_s;
   uint32_t n_keep_clks = 0;
   if (reg->triggered_clks.count > ARRAY_LEN(keep_clks_s))
      keep_clks = xmalloc_array(reg->triggered_clks.count, sizeof(uint32_t));
   unsigned run_clks = 0;
   for (unsigned ti = 0; ti < reg->triggered_clks.count; ti++) {
      const uint32_t ci = reg->triggered_clks.items[ti];
      const bool is_v = (reg->vhdl_clk_dom != NULL && reg->vhdl_clk_dom[ci] != 0);
      if (is_v == want_vhdl)
         reg->triggered_clks.items[run_clks++] = ci;
      else
         keep_clks[n_keep_clks++] = ci;
   }
   reg->triggered_clks.count = run_clks;

   uint32_t keep_ax_s[32], *keep_ax = keep_ax_s;
   uint32_t n_keep_ax = 0;
   if (reg->triggered_arst_x.count > ARRAY_LEN(keep_ax_s))
      keep_ax = xmalloc_array(reg->triggered_arst_x.count, sizeof(uint32_t));
   unsigned run_ax = 0;
   for (unsigned ti = 0; ti < reg->triggered_arst_x.count; ti++) {
      const uint32_t ai = reg->triggered_arst_x.items[ti];
      const bool is_v = (reg->vhdl_arst_dom != NULL && reg->vhdl_arst_dom[ai] != 0);
      if (is_v == want_vhdl)
         reg->triggered_arst_x.items[run_ax++] = ai;
      else
         keep_ax[n_keep_ax++] = ai;
   }
   reg->triggered_arst_x.count = run_ax;

   if (run_clks > 0 || run_ax > 0)
      sample_triggered_clks_ex(reg, want_vhdl);

   for (uint32_t k = 0; k < n_keep_clks; k++)
      APUSH(reg->triggered_clks, keep_clks[k]);
   for (uint32_t k = 0; k < n_keep_ax; k++)
      APUSH(reg->triggered_arst_x, keep_ax[k]);
   reg->n_triggered_clks = reg->triggered_clks.count + reg->triggered_arst_x.count;

   if (keep_clks != keep_clks_s)
      free(keep_clks);
   if (keep_ax != keep_ax_s)
      free(keep_ax);
}

static bool insert_bits_words(uint64_t *dst, uint32_t dst_nw,
                              const uint64_t *src, uint32_t bit_lo,
                              uint32_t bit_width)
{
   bool changed = false;
   uint32_t rem = bit_width;
   uint32_t src_bit = 0;
   uint32_t dst_bit = bit_lo;
   while (rem > 0) {
      const uint32_t dw = dst_bit >> 6;
      const uint32_t dsh = dst_bit & 63u;
      const uint32_t take = MIN(rem, 64u - dsh);

      const uint32_t sw = src_bit >> 6;
      const uint32_t ssh = src_bit & 63u;
      uint64_t val = src != NULL ? (src[sw] >> ssh) : 0;
      if (src != NULL && ssh != 0 && ssh + take > 64u)
         val |= src[sw + 1u] << (64u - ssh);

      const uint64_t m = width_mask64(take);
      if (dw < dst_nw) {
         const uint64_t oldv = dst[dw];
         const uint64_t newv = (oldv & ~(m << dsh)) | ((val & m) << dsh);
         if (newv != oldv) {
            dst[dw] = newv;
            changed = true;
         }
      }

      rem -= take;
      src_bit += take;
      dst_bit += take;
   }
   return changed;
}

static void clear_change_trackers(core_rt_region_t *reg)
{
   reg->out_pub_dirty = false;
   if (reg->smw > 0)
      memset(reg->ran_steps, 0, (size_t)reg->smw * sizeof(uint64_t));
   for (unsigned i = 0; i < reg->changed_ins.count; i++)
      reg->in_changed[reg->changed_ins.items[i]] = 0;
   reg->changed_ins.count = 0;
   for (unsigned i = 0; i < reg->changed_ff_banks.count; i++)
      reg->ff_bank_changed[reg->changed_ff_banks.items[i]] = 0;
   reg->changed_ff_banks.count = 0;
   for (unsigned i = 0; i < reg->changed_mems.count; i++) {
      const uint32_t mi = reg->changed_mems.items[i];
      reg->mem_changed[mi] = 0;
      reg->mem_dirty_all[mi] = 0;
   }
   reg->changed_mems.count = 0;
   reg->dirty_mem_elems.count = 0;
}

////////////////////////////////////////////////////////////////////////////////
// VHDL Mode-B <-> core switching

static inline void vhdl_sync_sig(rt_model_t *m, const rt_signal_t *sig)
{
   if (m != NULL && sig != NULL && (sig->shared.flags & SIG_F_ISLAND))
      rt_island_sync_if_unobserved(m, (rt_signal_t *)sig);
}

static bool vhdl_sig_clean(rt_model_t *m, const rt_signal_t *sig, int32_t off,
                           uint32_t width, uint32_t flags)
{
   if (sig == NULL)
      return false;
   vhdl_sync_sig(m, sig);
   if (flags & CORE_VS_SCALAR_INT)
      return true;
   const uint8_t *data = sig->shared.data + off;
   if (sig->shared.flags & SIG_F_PACKED) {
      if (width == 0)
         return true;
      const uint32_t nwords = core_nwords(width);
      uint64_t sa[16], sb[16];
      uint64_t *ta = sa, *tb = sb;
      if (nwords > ARRAY_LEN(sa)) {
         ta = xmalloc_array(nwords, sizeof(uint64_t));
         tb = xmalloc_array(nwords, sizeof(uint64_t));
      }
      read_signal_to_ab_ex(sig, off, width, nwords, false,
                           (flags & CORE_VS_SV_LOGIC) == 0, false, ta, tb);
      bool ok = true;
      for (uint32_t w = 0; w < nwords; w++)
         if (tb[w] != 0) {
            ok = false;
            break;
         }
      if (ta != sa) {
         free(ta);
         free(tb);
      }
      return ok;
   }
   if ((flags & CORE_VS_SV_LOGIC) && !(sig->shared.flags & SIG_F_STD_LOGIC)) {
      for (uint32_t i = 0; i < width; i++)
         if ((data[i] & 3u) > 1u)
            return false;
      return true;
   }
   if (flags & CORE_VS_STD_LOGIC) {
      for (uint32_t i = 0; i < width; i++) {
         const uint8_t v = data[i];
         // 2='0', 3='1', 6='L', 7='H' map to 0/1 in the two-state core
         if (v != 2u && v != 3u && v != 6u && v != 7u)
            return false;
      }
      return true;
   }
   for (uint32_t i = 0; i < width; i++)
      if (data[i] > 1u)
         return false;
   return true;
}

static bool vhdl_input_clean(rt_model_t *m, const core_rt_region_t *reg,
                             uint32_t i)
{
   const core_desc_io_t *io = &(reg->d.inputs[i]);
   const core_sig_bind_t *sb = &(reg->in_sigs[i]);
   if (sb->sig == NULL)
      return false;
   if ((io->flags & (CORE_IO_SCALAR_INT | CORE_IO_TWO_STATE | CORE_IO_SV_SIG)) != 0) {
      const uint32_t flags =
         (io->flags & CORE_IO_SCALAR_INT ? CORE_VS_SCALAR_INT : 0)
         | (io->flags & CORE_IO_TWO_STATE ? CORE_VS_TWO_STATE : 0)
         | (io->flags & CORE_IO_SV_SIG ? CORE_VS_SV_LOGIC : 0);
      return vhdl_sig_clean(m, sb->sig, sb->offset, io->width, flags);
   }
   vhdl_sync_sig(m, sb->sig);
   if (sb->sig->shared.flags & SIG_F_PACKED)
      return vhdl_sig_clean(m, sb->sig, sb->offset, io->width,
                            CORE_VS_STD_LOGIC);
   const uint8_t *data = sb->sig->shared.data + sb->offset;
   for (uint32_t k = 0; k < io->width; k++) {
      // 2='0', 3='1', 6='L', 7='H': definite two-state values (weak L/H
      // come from open std_ulogic ports with default 'L'/'H' and map to 0/1)
      const uint8_t v = data[k];
      if (v != 2u && v != 3u && v != 6u && v != 7u)
         return false;
   }
   return true;
}

static bool vhdl_core_can_promote(rt_model_t *m, const core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   const bool dbg = (getenv("NVC_VHDL_CORE_DUMP") != NULL
                     && atoi(getenv("NVC_VHDL_CORE_DUMP")) >= 2);
   if (!(h->flags & CORE_REG_VHDL_PROMOTABLE))
      return false;
   if (reg->vhdl_ext_observed)
      return false;
   if (h->n_vhdl_states > 0 && reg->state_sigs == NULL)
      return false;
   bool ok = true;
   unsigned shown = 0;
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      if (rt_signal_has_force(m, reg->in_sigs[i].sig)) {
         if (dbg && shown++ < 40)
            printf("VHDL-PROMO-BLOCK %s: forced input %s\n",
                   desc_str(d, h->root_name_str),
                   desc_str(d, d->inputs[i].name_str));
         ok = false;
         if (!dbg) return false;
      }
      const core_desc_io_t *io = &(d->inputs[i]);
      if ((io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) != 0
          && (io->flags & (CORE_IO_SCALAR_INT | CORE_IO_TWO_STATE | CORE_IO_SV_SIG)) == 0
          && vhdl_sig_raw_tier_b(m, reg->in_sigs[i].sig, reg->in_sigs[i].offset,
                                 io->width, CORE_VS_STD_LOGIC)) {
         if (dbg && shown++ < 40)
            printf("VHDL-PROMO-BLOCK %s: tier-b clk/rst input %s\n",
                   desc_str(d, h->root_name_str),
                   desc_str(d, d->inputs[i].name_str));
         ok = false;
         if (!dbg) return false;
      }
   }
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      if (rt_signal_has_force(m, reg->out_sigs[i].sig)) {
         ok = false;
         if (!dbg) return false;
      }
   }
   for (uint32_t i = 0; i < h->n_mats; i++) {
      if (rt_signal_has_force(m, reg->mat_sigs[i].sig)) {
         ok = false;
         if (!dbg) return false;
      }
   }
   for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
      const core_sig_bind_t *sb = &(reg->state_sigs[i]);
      if (sb->sig == NULL) {
         if (dbg && shown++ < 40)
            printf("VHDL-PROMO-BLOCK %s: null state[%u]\n",
                   desc_str(d, h->root_name_str), i);
         ok = false;
         if (!dbg) return false;
      }
      else if (rt_signal_has_force(m, sb->sig)) {
         ok = false;
         if (!dbg) return false;
      }
   }
   for (unsigned i = 0; i < reg->vhdl_interior_sigs.count; i++) {
      if (rt_signal_has_force(m, reg->vhdl_interior_sigs.items[i])) {
         ok = false;
         if (!dbg) return false;
      }
   }
   return ok;
}

static void vhdl_read_words(rt_model_t *m, const rt_signal_t *sig, int32_t off,
                            uint32_t width, uint32_t nwords, uint32_t flags,
                            uint64_t *a, uint64_t *b)
{
   vhdl_sync_sig(m, sig);
   const bool ts = (flags & CORE_VS_TWO_STATE) != 0;
   const bool is_vhdl = (flags & CORE_VS_SV_LOGIC) == 0;
   read_signal_to_ab_ex(sig, off, width, nwords, ts, is_vhdl,
                        (flags & CORE_VS_SCALAR_INT) != 0, a, b);
}

static inline bool smask_overlaps(const uint64_t *a, const uint64_t *b,
                                  uint32_t smw)
{
   for (uint32_t w = 0; w < smw; w++) {
      if ((a[w] & b[w]) != 0)
         return true;
   }
   return false;
}

static bool bc_shape_has_bail_if(core_rt_region_t *reg, uint32_t sh_i)
{
   const core_desc_view_t *d = &(reg->d);
   if (sh_i >= d->bc.n_shapes)
      return false;
   const core_bc_shape_t *sh = &(d->bc.shapes[sh_i]);
   if (sh->flags & CBC_SHAPE_HAS_TRAP)
      return true;
   const core_bc_view_t *bv = svcore_ensure_bc(reg);
   if (bv == NULL || bv->ins == NULL)
      return true;
   const core_bc_ins_t *ins = bv->ins + sh->ins_off;
   const bool check_iw = reg->vhdl_ieee_warn_on;
   for (uint32_t i = 0; i < sh->n_ins; i++) {
      const core_bc_ins_t *in = &ins[i];
      const core_bc_op_t op = (core_bc_op_t)in->op;
      if (op == CBC_BAIL_IF)
         return true;
      if ((op == CBC_DIV || op == CBC_MOD || op == CBC_VMOD)
          && (in->flags & CBC_F_SV_4S) == 0)
         return true;
      if ((op == CBC_MEM_RD || op == CBC_MEM_WR)
          && (in->flags & CBC_F_POW2_INBOUNDS) == 0)
         return true;
      if (op == CBC_DYN_EXTRACT
          && (in->flags & (CBC_F_OOB_ZERO | CBC_F_IDX_FULL_OK)) == 0)
         return true;
      if (op == CBC_DYN_INSERT)
         return true;
      if (check_iw && (in->flags & CBC_F_IEEE_WARN) != 0) {
         switch (op) {
         case CBC_COERCE_2S:
         case CBC_NEG:
         case CBC_ABS:
         case CBC_ADD:
         case CBC_SUB:
         case CBC_MUL:
         case CBC_DIV:
         case CBC_MOD:
         case CBC_VMOD:
         case CBC_EQ:
         case CBC_NEQ:
         case CBC_LT:
         case CBC_LE:
         case CBC_GT:
         case CBC_GE:
            return true;
         default:
            break;
         }
      }
   }
   return false;
}

static void vhdl_build_obs_steps_mask(core_rt_region_t *reg)
{
   free(reg->obs_steps_mask);
   reg->obs_steps_mask = NULL;
   reg->obs_steps_built = true;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   if (!reg->is_vhdl || (h->flags & CORE_REG_MIXED_FUSED) != 0
       || !h->step_gating_ok || h->n_steps == 0 || reg->smw == 0)
      return;

   const uint32_t S = h->n_steps;
   const uint32_t smw = reg->smw;
   uint64_t *obs = xcalloc_array(smw, sizeof(uint64_t));

   // 1. Direct outputs produced by a step
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      const core_desc_io_t *io = &(d->outputs[i]);
      if (io->slot != CORE_NO_SLOT && reg->out_sigs[i].sig != NULL
          && io->prod_kind == CORE_PROD_STEP && io->prod_idx < S)
         core_smask_set(obs, io->prod_idx, smw);
   }
   // 2. All live non-writable non-alias materialised signals (covers observer
   //    cutouts, lazy bridges, and external access reads)
   for (uint32_t i = 0; i < h->n_mats; i++) {
      const core_desc_mat_t *dm = &(d->mats[i]);
      if (dm->slot == CORE_NO_SLOT || reg->mat_sigs[i].sig == NULL
          || dm->prod_kind != CORE_PROD_STEP || dm->prod_idx >= S)
         continue;
      if ((dm->flags & CORE_MAT_WRITABLE) != 0 || reg->mat_is_alias[i])
         continue;
      core_smask_set(obs, dm->prod_idx, smw);
   }
   // 3. Latches, comb steps with guards/traps, and astar-feeding steps
   for (uint32_t si = 0; si < S; si++) {
      const core_desc_step_t *st = &(d->steps[si]);
      if (st->kind == CORE_STEP_LATCH) {
         core_smask_set(obs, si, smw);
      }
      else if (bc_shape_has_bail_if(reg, d->comb_parts[st->idx].bc_shape_idx)) {
         core_smask_set(obs, si, smw);
      }
      if (reg->n_unfired_astars > 0 && reg->step_astar_off != NULL
          && reg->step_astar_off[si] < reg->step_astar_off[si + 1]) {
         core_smask_set(obs, si, smw);
      }
      if (reg->deriv_clk_doms.count > 0 || reg->deriv_arst_doms.count > 0) {
         const uint32_t wr_off = (st->kind == CORE_STEP_LATCH)
            ? d->latch_steps[st->idx].wr_off : d->comb_parts[st->idx].wr_off;
         const uint32_t wr_count = (st->kind == CORE_STEP_LATCH)
            ? d->latch_steps[st->idx].wr_count : d->comb_parts[st->idx].wr_count;
         bool feeds_deriv = false;
         for (uint32_t r = 0; r < wr_count && !feeds_deriv; r++) {
            const core_slot_range_t *sr = &(d->slot_ranges[wr_off + r]);
            const uint32_t lo = sr->slot, hi = sr->slot + sr->nwords;
            for (unsigned k = 0; k < reg->deriv_clk_doms.count; k++) {
               const core_desc_clk_dom_t *cd = &(d->clk_domains[reg->deriv_clk_doms.items[k]]);
               const uint32_t cw = cd->clk_slot + (cd->clk_bit >> 6);
               if (cw >= lo && cw < hi) { feeds_deriv = true; break; }
            }
            for (unsigned k = 0; !feeds_deriv && k < reg->deriv_arst_doms.count; k++) {
               const core_desc_arst_dom_t *ad = &(d->arst_domains[reg->deriv_arst_doms.items[k]]);
               const uint32_t rw = ad->rst_slot + (ad->rst_bit >> 6);
               if (rw >= lo && rw < hi) { feeds_deriv = true; break; }
            }
         }
         if (feeds_deriv)
            core_smask_set(obs, si, smw);
      }
   }
   // 4. Transitive backward closure along step->step edges
   for (uint32_t rev = S; rev > 0; rev--) {
      const uint32_t si = rev - 1u;
      if (core_smask_test(obs, si, smw))
         continue;
      const core_desc_step_t *st = &(d->steps[si]);
      for (uint32_t g = 0; g < st->chg_count; g++) {
         const core_desc_chg_grp_t *cg = &(d->chg_grps[st->chg_off + g]);
         const uint64_t *src = d->u64_pool + cg->succ.off;
         bool hit = false;
         for (uint32_t k = 0; k < cg->succ.n_w; k++) {
            const uint32_t wi = (uint32_t)cg->succ.lo_w + k;
            if (wi < smw && (src[k] & obs[wi]) != 0) {
               hit = true;
               break;
            }
         }
         if (hit) {
            core_smask_set(obs, si, smw);
            break;
         }
      }
   }
   reg->obs_steps_mask = obs;
}

static void vhdl_core_clear_queues(core_rt_region_t *reg)
{
   clear_prim_dom_queues(reg);
   reg->dirty_ins.count = 0;
   vhdl_clear_delta_chg(reg);
   reg->vhdl_has_def_steps = false;
   if (reg->in_dirty != NULL)
      memset(reg->in_dirty, 0, MAX(1u, reg->d.hdr->n_inputs));
   if (reg->in_event_seen != NULL)
      memset(reg->in_event_seen, 0, MAX(1u, reg->d.hdr->n_inputs));
   if (reg->clk_triggered != NULL)
      memset(reg->clk_triggered, 0, MAX(1u, reg->d.hdr->n_clk_domains));
   reg->triggered_clks.count = 0;
   if (reg->arst_pending != NULL)
      memset(reg->arst_pending, 0, MAX(1u, reg->d.hdr->n_arst_domains));
   reg->pending_arsts.count = 0;
   if (reg->arst_x_triggered != NULL)
      memset(reg->arst_x_triggered, 0, MAX(1u, reg->d.hdr->n_arst_domains));
   reg->triggered_arst_x.count = 0;
   if (reg->arst_xp_pending != NULL)
      memset(reg->arst_xp_pending, 0, MAX(1u, reg->d.hdr->n_arst_domains));
   reg->pending_arst_xp.count = 0;
   if (reg->ff_bank_pending != NULL)
      memset(reg->ff_bank_pending, 0, MAX(1u, reg->d.hdr->n_ff_banks));
   reg->pending_ff_banks.count = 0;
   if (reg->mw_bank_pending != NULL)
      memset(reg->mw_bank_pending, 0, MAX(1u, reg->d.hdr->n_mw_banks));
   reg->pending_mw_banks.count = 0;
   reg->n_triggered_clks = 0;
   reg->n_pending_commits = 0;
   reg->dirty_astars.count = 0;
   reg->vhdl_post_ff_dirty = false;
   reg->vhdl_post_ff_banks.count = 0;
   reg->vhdl_post_mw_banks.count = 0;
   reg->dirty = false;
   reg->vhdl_post_ff_dirty = false;
   reg->vhdl_post_ff_banks.count = 0;
   reg->vhdl_post_mw_banks.count = 0;
   reg->in_dirty_q = false;
   reg->in_trig_q = false;
   reg->in_commit_q = false;
   reg->in_viol_q = false;
}

static void vhdl_core_sync_edges(core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   for (uint32_t i = 0; i < h->n_clk_domains; i++) {
      const core_desc_clk_dom_t *cd = &(d->clk_domains[i]);
      reg->prev_clk[i] = read_state_bit4(reg, cd->clk_slot, cd->clk_bit);
   }
   for (uint32_t i = 0; i < h->n_arst_domains; i++) {
      const core_desc_arst_dom_t *ad = &(d->arst_domains[i]);
      reg->prev_rst[i] = read_state_bit4(reg, ad->rst_slot, ad->rst_bit);
   }
   for (unsigned gi = 0; gi < reg->deriv_clk_wgrps.count; gi++) {
      core_clk_wgrp_t *wg = &(reg->deriv_clk_wgrps.items[gi]);
      wg->prev_a = reg->state_a[wg->word_slot];
      wg->prev_b = reg->state_b[wg->word_slot];
   }
   for (unsigned gi = 0; gi < reg->deriv_arst_wgrps.count; gi++) {
      core_clk_wgrp_t *wg = &(reg->deriv_arst_wgrps.items[gi]);
      wg->prev_a = reg->state_a[wg->word_slot];
      wg->prev_b = reg->state_b[wg->word_slot];
   }
}

static void vhdl_core_pack_state(rt_model_t *m, core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   const uint32_t nsw = MAX(1u, h->n_state_words);
   memset(reg->state_a, 0, nsw * sizeof(uint64_t));
   memset(reg->state_b, 0, nsw * sizeof(uint64_t));
   memset(reg->next_a, 0, MAX(1u, h->n_next_words) * sizeof(uint64_t));
   memset(reg->next_b, 0, MAX(1u, h->n_next_words) * sizeof(uint64_t));
   for (uint32_t mi = 0; mi < h->n_mems; mi++) {
      const size_t words = (size_t)d->mems[mi].depth * d->mems[mi].nwords;
      memset(reg->mem_a[mi], 0, MAX((size_t)1, words) * sizeof(uint64_t));
      memset(reg->mem_b[mi], 0, MAX((size_t)1, words) * sizeof(uint64_t));
   }
   if (reg->xmw > 0)
      memset(reg->has_x, 0, (size_t)reg->xmw * sizeof(uint64_t));
   vhdl_9s_ext_reset(reg);
   reg->vhdl_ieee_warn_on = (opt_get_int(OPT_IEEE_WARNINGS) != IEEE_WARNINGS_OFF);
   reg->has_x_set_epoch++;
   memset(reg->in_has_x, 0, MAX(1u, h->n_inputs));
   memset(reg->in_x_bucket_cnt, 0,
          (size_t)MAX(1u, reg->n_x_slots) * sizeof(uint32_t));
   memset(reg->comb_bail, 0, MAX(1u, h->n_comb_parts) * sizeof(core_bail_state_t));
   memset(reg->latch_bail, 0, MAX(1u, h->n_latch_steps) * sizeof(core_bail_state_t));
   memset(reg->ff_bail, 0, MAX(1u, h->n_ff_banks) * sizeof(core_bail_state_t));
   memset(reg->mw_bail, 0, MAX(1u, h->n_mw_banks) * sizeof(core_bail_state_t));
   for (uint32_t i = 0; i < h->n_comb_parts; i++) {
      uint64_t bm = 0;
      const core_desc_smask_t sm = d->comb_parts[i].dep_mask;
      for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
      reg->comb_bail[i].dep_bloom64 = bm;
   }
   for (uint32_t i = 0; i < h->n_latch_steps; i++) {
      uint64_t bm = 0;
      const core_desc_smask_t sm = d->latch_steps[i].dep_mask;
      for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
      reg->latch_bail[i].dep_bloom64 = bm;
   }
   for (uint32_t i = 0; i < h->n_ff_banks; i++) {
      uint64_t bm = 0;
      const core_desc_smask_t sm = d->ff_banks[i].dep_mask;
      for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
      reg->ff_bail[i].dep_bloom64 = bm;
   }
   for (uint32_t i = 0; i < h->n_mw_banks; i++) {
      uint64_t bm = 0;
      const core_desc_smask_t sm = d->mw_banks[i].dep_mask;
      for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
      reg->mw_bail[i].dep_bloom64 = bm;
   }
   if (reg->ff_cur_has_x != NULL)
      memset(reg->ff_cur_has_x, 0, MAX(1u, h->n_ff_banks));
   if (reg->in_has_x != NULL)
      memset(reg->in_has_x, 0, MAX(1u, h->n_inputs));
   if (reg->ff_bank_has_x != NULL)
      memset(reg->ff_bank_has_x, 0, MAX(1u, h->n_ff_banks));
   if (reg->x_bit_overflow) {
      if (reg->comb_has_x != NULL)
         memset(reg->comb_has_x, 0, MAX(1u, h->n_comb_parts));
      if (reg->latch_has_x != NULL)
         memset(reg->latch_has_x, 0, MAX(1u, h->n_latch_steps));
   }
   if (reg->ff_bank_4s != NULL)
      memset(reg->ff_bank_4s, 0, MAX(1u, h->n_ff_banks));
   if (reg->mw_bank_4s != NULL)
      memset(reg->mw_bank_4s, 0, MAX(1u, h->n_mw_banks));
   if (reg->mw_bank_en_mask != NULL)
      memset(reg->mw_bank_en_mask, 0, MAX(1u, h->n_mw_banks) * sizeof(uint64_t));
   reg->mw_last_en_mask = 0;
   clear_prim_dom_queues(reg);
   reg->deriv_clk_step_chg = false;
   reg->deriv_arst_step_chg = false;
   reg->deriv_clk_ff_chg = false;
   reg->deriv_arst_ff_chg = false;
   if (reg->pub_sh_ok != NULL) {
      const uint32_t nent = h->n_outputs + h->n_mats;
      memset(reg->pub_sh_ok, 0, MAX(1u, (nent + 63u) / 64u) * sizeof(uint64_t));
   }
   if (reg->mt != NULL)
      svcore_mt_reg_clear_state(reg->mt);
   reg->sat_x_cnt = 0;
   reg->b_epoch = 1;
   if (reg->xbit_b_epoch != NULL)
      memset(reg->xbit_b_epoch, 0, MAX(1u, reg->n_x_slots) * sizeof(uint64_t));

   // Seed any undriven / constant-initialized internal nets before packing
   // live FF and input values over them (P2-1).
   for (uint32_t i = 0; i < h->n_inits; i++) {
      const core_desc_init_t *di = &(d->inits[i]);
      const uint32_t sl = di->slot;
      if (sl == CORE_NO_SLOT)
         continue;
      if (di->kind == CORE_INIT_CONST) {
         for (uint32_t w = 0; w < di->nwords; w++) {
            const uint64_t wm = word_mask(di->width, w);
            reg->state_a[sl + w] = d->u64_pool[di->u64_off + w] & wm;
            reg->state_b[sl + w] = d->u64_pool[di->u64_off + di->nwords + w] & wm;
         }
      }
      else if (di->kind == CORE_INIT_STD_U || di->kind == CORE_INIT_Z) {
         for (uint32_t w = 0; w < di->nwords; w++) {
            reg->state_a[sl + w] = 0;
            reg->state_b[sl + w] = word_mask(di->width, w);
         }
         if (di->x_bit != CORE_NO_SLOT
             && (!reg->x_bit_overflow || di->x_bit < CORE_XMASK_MAX_BITS - 1u))
            reg_xbit_set(reg, di->x_bit);
      }
      else if (di->kind == CORE_INIT_X) {
         for (uint32_t w = 0; w < di->nwords; w++) {
            const uint64_t wm = word_mask(di->width, w);
            reg->state_a[sl + w] = wm;
            reg->state_b[sl + w] = wm;
         }
         if (di->x_bit != CORE_NO_SLOT
             && (!reg->x_bit_overflow || di->x_bit < CORE_XMASK_MAX_BITS - 1u))
            reg_xbit_set(reg, di->x_bit);
      }
   }

   uint64_t stack_a[16], stack_b[16];
   for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
      const core_desc_vhdl_state_t *ds = &(d->vhdl_states[i]);
      const core_sig_bind_t *sb = &(reg->state_sigs[i]);
      if (sb->sig == NULL)
         continue;
      uint64_t *ta = stack_a, *tb = stack_b;
      if (ds->nwords > ARRAY_LEN(stack_a)) {
         ta = xmalloc_array(ds->nwords, sizeof(uint64_t));
         tb = xmalloc_array(ds->nwords, sizeof(uint64_t));
      }
      if (ds->flags & CORE_VS_MEM) {
         const core_desc_mem_t *dm = &(d->mems[ds->mem_idx]);
         const bool inv = (dm->flags & CORE_IO_TWO_STATE) == 0;
         const bool down = (ds->flags & CORE_VS_MEM_DOWN) != 0;
         const size_t nblks = ((size_t)dm->depth + 63u) / 64u;
         const size_t nbwords = (nblks + 63u) / 64u;
         if (reg->mem_clean != NULL && reg->mem_clean[ds->mem_idx] != NULL)
            memset(reg->mem_clean[ds->mem_idx], 0, MAX((size_t)1, nbwords) * sizeof(uint64_t));
         if (reg->mem_blk_wr != NULL && reg->mem_blk_wr[ds->mem_idx] != NULL)
            memset(reg->mem_blk_wr[ds->mem_idx], 0, MAX((size_t)1, nblks) * sizeof(uint64_t));
         bool any_x = false;
         bool any_9s = false;
         bool any_9s_ext = false;
         const bool is_vhdl_std = (ds->flags & (CORE_VS_SCALAR_INT
                                                | CORE_VS_TWO_STATE
                                                | CORE_VS_SV_LOGIC)) == 0;
         vhdl_sync_sig(m, sb->sig);
         const bool ts = (ds->flags & CORE_VS_TWO_STATE) != 0;
         const bool is_vhdl = (ds->flags & CORE_VS_SV_LOGIC) == 0;
         const bool is_int = (ds->flags & CORE_VS_SCALAR_INT) != 0;
         for (uint32_t a = 0; a < ds->depth; a++) {
            const uint32_t sig_a = down ? (ds->depth - 1u - a) : a;
            const int32_t elem_off = sb->offset + (int32_t)(sig_a * ds->elem_stride);
            uint8_t cls = 0;
            if (is_vhdl_std && !reg->two_state_mode)
               cls = vhdl_classify_sig_nosync(sb->sig, elem_off, ds->width, ds->flags);
            read_signal_to_ab_ex(sb->sig, elem_off, ds->width, ds->nwords,
                                 ts, is_vhdl, is_int, ta, tb);
            uint64_t *ma = reg->mem_a[ds->mem_idx]
               + (size_t)a * ds->nwords;
            uint64_t *mb = reg->mem_b[ds->mem_idx]
               + (size_t)a * ds->nwords;
            bool elem_clean = (cls == 0);
            for (uint32_t w = 0; w < ds->nwords; w++) {
               const uint64_t wm = word_mask(ds->width, w);
               const uint64_t xm = inv ? wm : 0;
               const uint64_t bw = tb[w] & wm;
               if (bw != 0) elem_clean = false;
               ma[w] = (ta[w] & wm) ^ xm;
               mb[w] = bw ^ xm;
            }
            if (cls == 2) {
               vhdl_ensure_mem_held(reg, ds->mem_idx, ds->depth, ds->width);
               if (!(sb->sig->shared.flags & SIG_F_PACKED))
                  memcpy(reg->vhdl_mem_held_data[ds->mem_idx] + (size_t)a * ds->width,
                         sb->sig->shared.data + elem_off, ds->width);
               reg->vhdl_mem_held_rows[ds->mem_idx][a] = 1;
               if (reg->vhdl_mem_n_held_rows[ds->mem_idx]++ == 0)
                  reg->n_9s_ext_mems++;
               reg->n_9s_ext_units++;
               if (inv) mb[0] &= ~UINT64_C(1);
               else     mb[0] |= UINT64_C(1);
               elem_clean = false;
               any_9s_ext = true;
               any_9s = true;
               any_x = true;
            }
            else if (cls == 1) {
               any_9s = true;
               any_x = true;
            }
            if (elem_clean) {
               if (reg->mem_blk_wr != NULL && reg->mem_blk_wr[ds->mem_idx] != NULL)
                  reg->mem_blk_wr[ds->mem_idx][a >> 6] |= UINT64_C(1) << (a & 63u);
            }
            else
               any_x = true;
         }
         if (reg->mem_clean != NULL && reg->mem_blk_wr != NULL
             && reg->mem_clean[ds->mem_idx] != NULL
             && reg->mem_blk_wr[ds->mem_idx] != NULL) {
            for (size_t bk = 0; bk < nblks; bk++) {
               const uint32_t rem = (bk + 1u == nblks && (dm->depth & 63u) != 0)
                  ? (dm->depth & 63u) : 64u;
               const uint64_t full = (rem == 64u) ? UINT64_MAX
                  : ((UINT64_C(1) << rem) - 1u);
               if ((reg->mem_blk_wr[ds->mem_idx][bk] & full) == full)
                  reg->mem_clean[ds->mem_idx][bk >> 6] |= UINT64_C(1) << (bk & 63u);
            }
         }
         if (dm->x_bit != CORE_NO_SLOT
             && (!reg->x_bit_overflow || dm->x_bit < CORE_XMASK_MAX_BITS - 1u)) {
            if (any_9s_ext) reg_9s_ext_set(reg, dm->x_bit);
            else if (any_9s) reg_9s_set(reg, dm->x_bit);
            else if (any_x) reg_xbit_set(reg, dm->x_bit);
         }
      }
      else {
         const bool is_vhdl_std = (ds->flags & (CORE_VS_SCALAR_INT
                                                | CORE_VS_TWO_STATE
                                                | CORE_VS_SV_LOGIC)) == 0;
         uint8_t cls = 0;
         if (is_vhdl_std && !reg->two_state_mode)
            cls = vhdl_classify_sig(m, sb->sig, sb->offset, ds->width, ds->flags);
         vhdl_read_words(m, sb->sig, sb->offset, ds->width, ds->nwords,
                         ds->flags, ta, tb);
         if (ds->slot != CORE_NO_SLOT) {
            bool any_b = false;
            for (uint32_t w = 0; w < ds->nwords; w++) {
               reg->state_a[ds->slot + w] = ta[w];
               reg->state_b[ds->slot + w] = tb[w];
               if (tb[w] != 0)
                  any_b = true;
            }
            if (cls == 2) {
               if (unlikely(getenv("NVC_VHDL_CORE_DUMP") != NULL))
                  printf("VHDL-9S-EXT %s: state[%u] slot=%u width=%u flags=0x%x x_bit=%u b0=%u\n",
                         desc_str(d, h->root_name_str), i,
                         ds->slot, ds->width, ds->flags, ds->x_bit,
                         (sb->sig->shared.flags & SIG_F_PACKED) ? 99u
                         : (unsigned)sb->sig->shared.data[sb->offset]);
               vhdl_ensure_held_bytes(reg);
               if (!(sb->sig->shared.flags & SIG_F_PACKED))
                  memcpy(reg->vhdl_held_bytes + reg->vhdl_state_boff[i],
                         sb->sig->shared.data + sb->offset, ds->width);
               reg->vhdl_state_held[i] = 1;
               reg->n_9s_ext_states++;
               reg->n_9s_ext_units++;
               vhdl_slot_9s_ext_mark(reg, ds->slot, ds->nwords);
               reg->state_b[ds->slot] |= 1u;
               any_b = true;
               if (ds->x_bit != CORE_NO_SLOT
                   && (!reg->x_bit_overflow
                       || ds->x_bit < CORE_XMASK_MAX_BITS - 1u))
                  reg_9s_ext_set(reg, ds->x_bit);
            }
            else if ((any_b || cls == 1) && ds->x_bit != CORE_NO_SLOT
                     && (!reg->x_bit_overflow
                         || ds->x_bit < CORE_XMASK_MAX_BITS - 1u)) {
               if (cls == 1) reg_9s_set(reg, ds->x_bit);
               else          reg_xbit_set(reg, ds->x_bit);
            }
         }
      }
      if (ta != stack_a) {
         free(ta);
         free(tb);
      }
   }
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      const core_desc_io_t *io = &(d->inputs[i]);
      const core_sig_bind_t *sb = &(reg->in_sigs[i]);
      if (io->slot == CORE_NO_SLOT || sb->sig == NULL)
         continue;
      uint32_t flags = (io->flags & CORE_IO_SCALAR_INT ? CORE_VS_SCALAR_INT : 0)
         | (io->flags & CORE_IO_TWO_STATE ? CORE_VS_TWO_STATE : 0)
         | (io->flags & CORE_IO_SV_SIG ? CORE_VS_SV_LOGIC : 0);
      uint64_t *ta = stack_a, *tb = stack_b;
      if (io->nwords > ARRAY_LEN(stack_a)) {
         ta = xmalloc_array(io->nwords, sizeof(uint64_t));
         tb = xmalloc_array(io->nwords, sizeof(uint64_t));
      }
      const bool is_vhdl_in = (flags & (CORE_VS_SCALAR_INT
                                        | CORE_VS_TWO_STATE
                                        | CORE_VS_SV_LOGIC)) == 0;
      uint8_t cls = 0;
      if (is_vhdl_in && !reg->two_state_mode)
         cls = vhdl_classify_sig(m, sb->sig, sb->offset, io->width, flags);
      vhdl_read_words(m, sb->sig, sb->offset, io->width, io->nwords, flags,
                      ta, tb);
      bool any_b = false;
      for (uint32_t w = 0; w < io->nwords; w++) {
         reg->state_a[io->slot + w] = ta[w];
         reg->state_b[io->slot + w] = tb[w];
         if (tb[w] != 0) any_b = true;
      }
      if (cls == 2) {
         if (unlikely(getenv("NVC_VHDL_CORE_DUMP") != NULL))
            printf("VHDL-9S-EXT %s: in[%u] name=%s width=%u flags=0x%x x_bit=%u\n",
                   desc_str(d, h->root_name_str), i,
                   desc_str(d, io->name_str), io->width, flags, io->x_bit);
         vhdl_ensure_held_bytes(reg);
         if (!(sb->sig->shared.flags & SIG_F_PACKED))
            memcpy(reg->vhdl_held_bytes + reg->vhdl_in_boff[i],
                   sb->sig->shared.data + sb->offset, io->width);
         reg->vhdl_in_held[i] = 1;
         reg->n_9s_ext_units++;
         if (!vhdl_xbit_tracked(reg, io->x_bit))
            reg->n_9s_ext_untracked++;
         vhdl_slot_9s_ext_mark(reg, io->slot, io->nwords);
         reg->state_b[io->slot] |= 1u;
         if (io->x_bit != CORE_NO_SLOT) {
            update_input_xbit(reg, i, true);
            reg_9s_ext_set(reg, io->x_bit);
         }
      }
      else if ((cls == 1 || any_b) && io->x_bit != CORE_NO_SLOT) {
         update_input_xbit(reg, i, true);
         if (cls == 1) reg_9s_set(reg, io->x_bit);
         else          reg_xbit_set(reg, io->x_bit);
      }
      if (ta != stack_a) {
         free(ta);
         free(tb);
      }
   }
   (void)m;
   if (reg->x_bit_overflow) {
      for (uint32_t b = 0; b < h->n_ff_banks; b++) {
         const core_desc_ff_bank_t *bk = &(d->ff_banks[b]);
         if (bk->x_bit < CORE_XMASK_MAX_BITS - 1u)
            continue;
         uint64_t acc = 0;
         for (uint32_t w = 0; w < bk->nwords; w++)
            acc |= reg->state_b[bk->state_off + w];
         if (acc != 0)
            reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit, true);
      }
      for (uint32_t l = 0; l < h->n_latch_steps; l++) {
         const core_desc_latch_t *ls = &(d->latch_steps[l]);
         if (ls->x_bit < CORE_XMASK_MAX_BITS - 1u)
            continue;
         uint64_t acc = 0;
         for (uint32_t r = 0; r < ls->wr_count; r++) {
            const core_slot_range_t *sr = &(d->slot_ranges[ls->wr_off + r]);
            for (uint32_t w = 0; w < sr->nwords; w++)
               acc |= reg->state_b[sr->slot + w];
         }
         if (acc != 0)
            reg_unit_xbit_put(reg, reg->latch_has_x, l, ls->x_bit, true);
      }
      for (uint32_t p = 0; p < h->n_comb_parts; p++) {
         const core_desc_comb_t *cp = &(d->comb_parts[p]);
         if (cp->x_bit < CORE_XMASK_MAX_BITS - 1u)
            continue;
         uint64_t acc = 0;
         for (uint32_t r = 0; r < cp->wr_count; r++) {
            const core_slot_range_t *sr = &(d->slot_ranges[cp->wr_off + r]);
            for (uint32_t w = 0; w < sr->nwords; w++)
               acc |= reg->state_b[sr->slot + w];
         }
         if (acc != 0)
            reg_unit_xbit_put(reg, reg->comb_has_x, p, cp->x_bit, true);
      }
   }
   clear_change_trackers(reg);
   reg->vhdl_publish_suppressed = true;
   eval_region_steps(reg, false, true);
   reg->vhdl_publish_suppressed = false;
   if (reg->dirty_steps != NULL && reg->smw > 0)
      memset(reg->dirty_steps, 0, (size_t)reg->smw * sizeof(uint64_t));
   if (reg->ran_steps != NULL && reg->smw > 0)
      memset(reg->ran_steps, 0, (size_t)reg->smw * sizeof(uint64_t));
   clear_change_trackers(reg);
   vhdl_core_clear_queues(reg);
   vhdl_core_sync_edges(reg);
   if (reg->ff_bank_dirty != NULL)
      memset(reg->ff_bank_dirty, 1, MAX(1u, h->n_ff_banks));
   if (reg->mw_bank_dirty != NULL)
      memset(reg->mw_bank_dirty, 1, MAX(1u, h->n_mw_banks));
   if (reg->mw_bank_last_en != NULL)
      memset(reg->mw_bank_last_en, 1, MAX(1u, h->n_mw_banks));
   reg->n_dirty_banks = h->n_ff_banks + h->n_mw_banks;
   memset(reg->ff_dirty_mask, 0, sizeof(reg->ff_dirty_mask));
   reg->mw_dirty_mask = 0;
   reg->mw_last_en_mask = 0;
   if (reg->bank_mask_ok) {
      for (uint32_t b = 0; b < h->n_ff_banks; b++)
         reg->ff_dirty_mask[b >> 6] |= UINT64_C(1) << (b & 63u);
      for (uint32_t mbi = 0; mbi < h->n_mw_banks && mbi < 64u; mbi++) {
         reg->mw_dirty_mask |= UINT64_C(1) << mbi;
         reg->mw_last_en_mask |= UINT64_C(1) << mbi;
      }
   }
   else if (reg->bank_dyn_mask_ok) {
      memset(reg->ff_dirty_words, 0, reg->ff_mask_words * sizeof(uint64_t));
      for (uint32_t b = 0; b < h->n_ff_banks; b++)
         reg->ff_dirty_words[b >> 6] |= UINT64_C(1) << (b & 63u);
      for (uint32_t mbi = 0; mbi < h->n_mw_banks && mbi < 64u; mbi++) {
         reg->mw_dirty_mask |= UINT64_C(1) << mbi;
         reg->mw_last_en_mask |= UINT64_C(1) << mbi;
      }
   }
   for (unsigned k = 0; k < 64; k++)
      reg->b_chg_ring[k] = UINT16_MAX;
   reg->out_pub_dirty = false;
}

static bool svcore_vhdl_bridges_ready;
static void svcore_vhdl_bridges_on_promote(rt_model_t *m, core_rt_region_t *reg);
static void svcore_vhdl_bridges_on_demote(rt_model_t *m, core_rt_region_t *reg);

static bool vhdl_core_promote(rt_model_t *m, core_rt_region_t *reg)
{
   vhdl_core_pack_state(m, reg);
   reg->b_bloom_mask = 0;
   reg->b_bloom_gen++;
   for (uint32_t k = 0; k < reg->tier2_n_sbs; k++) {
      reg->tier2_sbs[k].clean_epoch = 0;
      reg->tier2_sbs[k].clean_gen = 0;
   }
   if (reg->vhdl_trap_pending || reg->vhdl_deopt_pending) {
      reg->vhdl_trap_pending = 0;
      reg->vhdl_deopt_pending = 0;
      vhdl_core_clear_queues(reg);
      reg->out_pub_dirty = false;
      return false;
   }
   reg->vhdl_muted = 1;
   reg->vhdl_mode = VHDL_MODE_CORE;
   reg->mgr->any_vhdl_core_active++;
   reg->vhdl_promotions++;
   reg->vhdl_promote_attempts = 0;
   reg->vhdl_promoted_at_edges = reg->vhdl_clk_edges;
   reg->vhdl_next_try = 0;
   rt_island_vhdl_mute(m, &reg->vhdl_muted, true, NULL, 0, NULL, 0);
   if (svcore_vhdl_bridges_ready)
      svcore_vhdl_bridges_on_promote(m, reg);
   return true;
}

static bool commit_mw_bank(core_rt_region_t *reg, uint32_t mb_i, bool was_4s,
                           uint64_t en_mask, bool update_last_en);

// Apply FF/memory next-state that was sampled at an earlier clock edge in
// this time step but whose NBA commit has not run yet.  VHDL processes update
// their signals in the delta of the edge, so before switching back to Mode B
// those updates must be part of the state handed over.
static void vhdl_core_apply_pending_commits(core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   for (unsigned pi = 0; pi < reg->pending_ff_banks.count; pi++) {
      const uint32_t b = reg->pending_ff_banks.items[pi];
      reg->ff_bank_pending[b] = 0;
      const core_desc_ff_bank_t *bk = &(d->ff_banks[b]);
      const uint32_t nw = bk->nwords;
      uint64_t *sa = reg->state_a + bk->state_off;
      uint64_t *sb = reg->state_b + bk->state_off;
      const uint64_t *na = reg->next_a + bk->next_off;
      const uint64_t *nb = reg->next_b + bk->next_off;
      if (reg->ff_bank_4s[b] != 0) {
         memcpy(sa, na, (size_t)nw * sizeof(uint64_t));
         memcpy(sb, nb, (size_t)nw * sizeof(uint64_t));
      }
      else {
         memcpy(sa, na, (size_t)nw * sizeof(uint64_t));
         memset(sb, 0, (size_t)nw * sizeof(uint64_t));
      }
   }
   for (unsigned pi = 0; pi < reg->pending_mw_banks.count; pi++) {
      const uint32_t mb_i = reg->pending_mw_banks.items[pi];
      reg->mw_bank_pending[mb_i] = 0;
      (void)commit_mw_bank(reg, mb_i, reg->mw_bank_4s[mb_i] != 0,
                           reg->mw_bank_en_mask[mb_i], false);
   }
}

static bool vhdl_core_unpack_signal_mode(rt_model_t *m, uint8_t *mute_flag,
                                         rt_signal_t *sig,
                                         int32_t off, const uint64_t *a,
                                         const uint64_t *b, uint32_t width,
                                         uint32_t nwords, uint32_t flags,
                                         int act_mode)
{
   if (sig == NULL)
      return false;
   const bool ts = (flags & CORE_VS_TWO_STATE) != 0;
   const bool silent_kern = (act_mode >= 2);
   bool changed = false;
   if ((flags & CORE_VS_SCALAR_INT) != 0) {
      const uint32_t sz = sig->nexus.size > 0
         ? sig->nexus.size : sig->shared.size;
      uint8_t sbuf[8];
      const uint64_t v = a[0] & word_mask(width, 0);
      if (sz == 1)
         sbuf[0] = (uint8_t)v;
      else if (sz == 2) {
         uint16_t t = (uint16_t)v;
         memcpy(sbuf, &t, 2);
      }
      else if (sz == 4) {
         uint32_t t = (uint32_t)v;
         memcpy(sbuf, &t, 4);
      }
      else
         memcpy(sbuf, &v, 8);
      const size_t boff = (size_t)off * sz;
      if (act_mode != 2 && boff + sz <= sig->shared.size
          && memcmp(sig->shared.data + boff, sbuf, sz) != 0)
         changed = true;
      if (!(sig->shared.flags & SIG_F_PACKED)) {
         const bool put = (act_mode == 3)
            ? rt_island_put_bytes_exact_silent_kernel(m, sig, sbuf, off, 1)
            : (act_mode == 2)
            ? rt_island_put_bytes_silent(m, sig, sbuf, off, 1)
            : (act_mode == 0)
            ? rt_island_put_bytes(m, sig, sbuf, off, 1, false)
            : rt_island_put_bytes_exact(m, sig, sbuf, off, 1);
         if (put)
            return changed;
         if (mute_flag != NULL)
            rt_model_sync_vhdl_demote_driver(m, mute_flag, sig, off, sbuf, 1);
         if (silent_kern && boff + sz <= sig->shared.size) {
            memcpy(sig->shared.data + boff, sbuf, sz);
            memcpy(sig->shared.data + sig->shared.size + boff, sbuf, sz);
            return changed;
         }
      }
   }
   else if (!(sig->shared.flags & SIG_F_PACKED)) {
      const bool is_vhdl = (flags & CORE_VS_SV_LOGIC) == 0;
      const bool is_std = is_vhdl ? !ts
         : (sig->shared.flags & SIG_F_STD_LOGIC) != 0;
      uint8_t sbuf[256];
      uint8_t *bytes = width <= sizeof(sbuf) ? sbuf : xmalloc(width);
      encode_ab_to_bytes(a, b, width, nwords, ts, is_std, is_vhdl, bytes);
      if (act_mode != 2 && (size_t)off + width <= sig->shared.size
          && memcmp(sig->shared.data + off, bytes, width) != 0)
         changed = true;
      const bool put = (act_mode == 3)
         ? rt_island_put_bytes_exact_silent_kernel(m, sig, bytes, off, width)
         : (act_mode == 2)
         ? rt_island_put_bytes_silent(m, sig, bytes, off, width)
         : (act_mode == 0)
         ? rt_island_put_bytes(m, sig, bytes, off, width, false)
         : rt_island_put_bytes_exact(m, sig, bytes, off, width);
      if (!put && mute_flag != NULL)
         rt_model_sync_vhdl_demote_driver(m, mute_flag, sig, off, bytes, width);
      if (!put && silent_kern && (size_t)off + width <= sig->shared.size) {
         memcpy(sig->shared.data + off, bytes, width);
         memcpy(sig->shared.data + sig->shared.size + off, bytes, width);
         if (bytes != sbuf)
            free(bytes);
         return changed;
      }
      if (bytes != sbuf)
         free(bytes);
      if (put)
         return changed;
   }
   if (silent_kern)
      return changed;
   changed |= publish_ab_to_signal_ex(m, sig, off, a, b, width, nwords, ts,
                                      (flags & CORE_VS_SV_LOGIC) == 0,
                                      false, (flags & CORE_VS_SCALAR_INT) != 0,
                                      false);
   return changed;
}

static uint8_t vhdl_sig_prev_raw(rt_signal_t *sig, int32_t bit_off)
{
   if (sig == NULL || bit_off < 0)
      return 0u;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sw = sig->bit_width;
      if ((uint32_t)bit_off >= sw)
         return 0u;
      const uint32_t nw = (sw + 63u) / 64u;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *la = (const uint64_t *)(sig->shared.data + sig->shared.size);
      const uint64_t *lb = is4 ? la + nw : NULL;
      const uint32_t sb = sw - 1u - (uint32_t)bit_off;
      const uint64_t a = (la[sb / 64u] >> (sb & 63u)) & 1u;
      const uint64_t b = lb != NULL ? ((lb[sb / 64u] >> (sb & 63u)) & 1u) : 0u;
      return (uint8_t)((b << 1) | a);
   }
   if ((uint32_t)bit_off >= sig->shared.size)
      return 0u;
   return sig->shared.data[sig->shared.size + (uint32_t)bit_off];
}

static uint8_t vhdl_sig_cur_raw(rt_signal_t *sig, int32_t bit_off)
{
   if (sig == NULL || bit_off < 0)
      return 0u;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sw = sig->bit_width;
      if ((uint32_t)bit_off >= sw)
         return 0u;
      const uint32_t nw = (sw + 63u) / 64u;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *ca = (const uint64_t *)sig->shared.data;
      const uint64_t *cb = is4 ? ca + nw : NULL;
      const uint32_t sb = sw - 1u - (uint32_t)bit_off;
      const uint64_t a = (ca[sb / 64u] >> (sb & 63u)) & 1u;
      const uint64_t b = cb != NULL ? ((cb[sb / 64u] >> (sb & 63u)) & 1u) : 0u;
      return (uint8_t)((b << 1) | a);
   }
   if ((uint32_t)bit_off >= sig->shared.size)
      return 0u;
   return sig->shared.data[(uint32_t)bit_off];
}

static void vhdl_push_edge_sig(rt_vhdl_edge_sig_t *arr, unsigned *cnt,
                               unsigned cap, rt_signal_t *sig,
                               int32_t bit_off, uint8_t prev_raw)
{
   if (sig == NULL || *cnt >= cap)
      return;
   for (unsigned i = 0; i < *cnt; i++)
      if (arr[i].sig == sig && arr[i].bit_off == bit_off)
         return;
   arr[*cnt].sig = sig;
   arr[*cnt].bit_off = bit_off;
   arr[*cnt].prev_raw = prev_raw;
   (*cnt)++;
}

static void vhdl_push_slot_edge(const core_rt_region_t *reg,
                                uint32_t slot, uint32_t bit,
                                rt_vhdl_edge_sig_t *out, unsigned *n_out,
                                unsigned cap)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   const uint32_t wslot = slot + (bit >> 6);
   const uint32_t brem = bit & 63u;
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      const core_desc_io_t *io = &(d->inputs[i]);
      if (io->slot == CORE_NO_SLOT || reg->in_sigs[i].sig == NULL)
         continue;
      if (wslot >= io->slot && wslot < io->slot + io->nwords) {
         const uint32_t bidx = (wslot - io->slot) * 64u + brem;
         if (bidx < io->width) {
            const int32_t off = reg->in_sigs[i].offset + (int32_t)(io->width - 1u - bidx);
            vhdl_push_edge_sig(out, n_out, cap, reg->in_sigs[i].sig, off,
                               vhdl_sig_prev_raw(reg->in_sigs[i].sig, off));
         }
         return;
      }
   }
   for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
      const core_desc_vhdl_state_t *ds = &(d->vhdl_states[i]);
      if ((ds->flags & CORE_VS_MEM) || ds->slot == CORE_NO_SLOT
          || reg->state_sigs[i].sig == NULL)
         continue;
      if (wslot >= ds->slot && wslot < ds->slot + ds->nwords) {
         const uint32_t bidx = (wslot - ds->slot) * 64u + brem;
         if (bidx < ds->width) {
            const int32_t off = reg->state_sigs[i].offset + (int32_t)(ds->width - 1u - bidx);
            vhdl_push_edge_sig(out, n_out, cap, reg->state_sigs[i].sig, off,
                               vhdl_sig_cur_raw(reg->state_sigs[i].sig, off));
         }
         return;
      }
   }
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      const core_desc_io_t *io = &(d->outputs[i]);
      if (io->slot == CORE_NO_SLOT || reg->out_sigs[i].sig == NULL)
         continue;
      if (wslot >= io->slot && wslot < io->slot + io->nwords) {
         const uint32_t bidx = (wslot - io->slot) * 64u + brem;
         if (bidx < io->width) {
            const int32_t off = reg->out_sigs[i].offset + (int32_t)(io->width - 1u - bidx);
            vhdl_push_edge_sig(out, n_out, cap, reg->out_sigs[i].sig, off,
                               vhdl_sig_cur_raw(reg->out_sigs[i].sig, off));
         }
         return;
      }
   }
   for (uint32_t i = 0; i < h->n_mats; i++) {
      const core_desc_mat_t *dm = &(d->mats[i]);
      if ((dm->flags & (CORE_MAT_IS_MEM | CORE_MAT_SCALARISED))
          || dm->slot == CORE_NO_SLOT || reg->mat_sigs[i].sig == NULL)
         continue;
      if (wslot >= dm->slot && wslot < dm->slot + dm->nwords) {
         const uint32_t bidx = (wslot - dm->slot) * 64u + brem;
         if (bidx < dm->width) {
            const int32_t off = reg->mat_sigs[i].offset + (int32_t)(dm->width - 1u - bidx);
            vhdl_push_edge_sig(out, n_out, cap, reg->mat_sigs[i].sig, off,
                               vhdl_sig_cur_raw(reg->mat_sigs[i].sig, off));
         }
         return;
      }
   }
}

static void vhdl_collect_edge_sigs(const core_rt_region_t *reg,
                                   bool have_pending, bool apply_pending,
                                   rt_vhdl_edge_sig_t *out, unsigned *n_out,
                                   unsigned cap)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   *n_out = 0;
   if (!apply_pending) {
      for (unsigned ti = 0; ti < reg->triggered_clks.count; ti++) {
         const uint32_t ci = reg->triggered_clks.items[ti];
         const core_desc_clk_dom_t *cd = &(d->clk_domains[ci]);
         vhdl_push_slot_edge(reg, cd->clk_slot, cd->clk_bit, out, n_out, cap);
      }
   }
   if (!have_pending) {
      for (unsigned i = 0; i < reg->dirty_ins.count; i++) {
         const uint32_t idx = reg->dirty_ins.items[i];
         const core_desc_io_t *io = &(d->inputs[idx]);
         const core_sig_bind_t *sb = &(reg->in_sigs[idx]);
         if ((io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) == 0
             || sb->sig == NULL)
            continue;
         for (uint32_t b = 0; b < io->width; b++) {
            const int32_t off = sb->offset + (int32_t)b;
            vhdl_push_edge_sig(out, n_out, cap, sb->sig, off,
                               vhdl_sig_prev_raw(sb->sig, off));
         }
      }
      return;
   }
   if (apply_pending)
      return;
   // Discarding tainted sampled FF/MW/arst updates: find the clock/arst
   // signals that triggered them so Mode B re-samples those exact domains.
   for (uint32_t c = 0; c < h->n_clk_domains; c++) {
      const core_desc_clk_dom_t *cd = &(d->clk_domains[c]);
      bool hit = false;
      for (uint32_t k = 0; k < cd->ff_bank_count && !hit; k++) {
         const uint32_t b = d->u32_pool[cd->ff_bank_off + k];
         if (reg->ff_bank_pending[b] != 0)
            hit = true;
      }
      for (uint32_t k = 0; k < cd->mw_bank_count && !hit; k++) {
         const uint32_t mb = d->u32_pool[cd->mw_bank_off + k];
         if (reg->mw_bank_pending[mb] != 0)
            hit = true;
      }
      if (!hit)
         continue;
      vhdl_push_slot_edge(reg, cd->clk_slot, cd->clk_bit, out, n_out, cap);
   }
   for (unsigned ai = 0; ai < reg->pending_arsts.count; ai++) {
      const core_desc_arst_dom_t *ad =
         &(d->arst_domains[reg->pending_arsts.items[ai]]);
      vhdl_push_slot_edge(reg, ad->rst_slot, ad->rst_bit, out, n_out, cap);
   }
   for (unsigned ai = 0; ai < reg->pending_arst_xp.count; ai++) {
      const core_desc_arst_dom_t *ad =
         &(d->arst_domains[reg->pending_arst_xp.items[ai]]);
      vhdl_push_slot_edge(reg, ad->rst_slot, ad->rst_bit, out, n_out, cap);
   }
}

static void vhdl_core_demote(rt_model_t *m, core_rt_region_t *reg)
{
   if (reg->vhdl_mode != VHDL_MODE_CORE)
      return;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   reg->vhdl_mode = VHDL_MODE_B;
   if (reg->mgr->any_vhdl_core_active > 0)
      reg->mgr->any_vhdl_core_active--;
   reg->mgr->vhdl_demote_seq++;
   reg->vhdl_demotions++;
   if (svcore_vhdl_bridges_ready)
      svcore_vhdl_bridges_on_demote(m, reg);
   const bool has_clk = (h->n_clk_domains > 0);
   const uint64_t progress = has_clk ? reg->vhdl_clk_edges : reg->mgr->vhdl_tick;
   if (progress - reg->vhdl_promoted_at_edges >= 64u)
      reg->vhdl_quick_demotes = 0;
   else if (reg->vhdl_quick_demotes < UINT16_MAX)
      reg->vhdl_quick_demotes++;
   const uint32_t bo_shift = MIN((uint32_t)reg->vhdl_quick_demotes, 10u);
   reg->vhdl_next_try = progress + (UINT64_C(2) << bo_shift);
   reg->vhdl_publish_suppressed = true;
   if (reg->mt != NULL)
      svcore_mt_invalidate_presample(reg->mt);
   const bool deopt = __atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE) != 0;
   const bool pending_taint = deopt;
   const bool have_pending =
      reg->pending_ff_banks.count > 0 || reg->pending_mw_banks.count > 0
      || reg->pending_arsts.count > 0 || reg->pending_arst_xp.count > 0;
   const bool had_trap = reg->vhdl_trap_pending != 0;
   const bool apply_pending = !had_trap && have_pending && !pending_taint
      && reg->pending_arsts.count == 0 && reg->pending_arst_xp.count == 0;
   reg->vhdl_trap_pending = 0;
   __atomic_store_n(&reg->vhdl_deopt_pending, 0u, __ATOMIC_RELEASE);
   bool same_delta_in_taint = false;
   if (!have_pending && !pending_taint && reg->triggered_clks.count == 0
       && h->n_inputs > 0) {
      for (unsigned i = 0; i < reg->dirty_ins.count; i++) {
         const uint32_t idx = reg->dirty_ins.items[i];
         if ((d->inputs[idx].flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) == 0
             && !vhdl_input_clean(m, reg, idx)) {
            same_delta_in_taint = true;
            break;
         }
      }
   }
   (void)same_delta_in_taint;
   // Capture ONLY current-delta changed input signal pointers BEFORE
   // vhdl_core_clear_queues so Mode-B unmute wakes only processes sensitive
   // to signals that changed in THIS delta (B1 / P0-1).
   rt_signal_t *dirty_sigs_s[64];
   rt_signal_t **dirty_sigs = dirty_sigs_s;
   unsigned n_dirty_sigs = 0;
   const unsigned max_dirty_sigs = reg->delta_chg_ins.count + reg->dirty_ins.count;
   if (max_dirty_sigs > ARRAY_LEN(dirty_sigs_s))
      dirty_sigs = xmalloc_array(max_dirty_sigs, sizeof(rt_signal_t *));
   for (unsigned i = 0; i < reg->delta_chg_ins.count; i++) {
      rt_signal_t *ds = reg->in_sigs[reg->delta_chg_ins.items[i]].sig;
      if (ds != NULL)
         dirty_sigs[n_dirty_sigs++] = ds;
   }
   for (unsigned i = 0; i < reg->dirty_ins.count; i++) {
      const uint32_t idx = reg->dirty_ins.items[i];
      if (reg->in_delta_chg != NULL && reg->in_delta_chg[idx])
         continue;
      rt_signal_t *ds = reg->in_sigs[idx].sig;
      if (ds != NULL)
         dirty_sigs[n_dirty_sigs++] = ds;
   }
   rt_vhdl_edge_sig_t edge_sigs[128];
   unsigned n_edge_sigs = 0;
   vhdl_collect_edge_sigs(reg, have_pending, apply_pending,
                          edge_sigs, &n_edge_sigs, ARRAY_LEN(edge_sigs));
   // Record which pending FF/MW banks are being committed in this delta
   // (or committed at t+0d->t+1d with post-FF comb still pending) so
   // unchanged vhdl_states from earlier promoted cycles sync silently.
   A(uint32_t) pend_ff_snap = AINIT;
   A(uint32_t) pend_mw_snap = AINIT;
   if (reg->vhdl_post_ff_dirty) {
      for (unsigned pi = 0; pi < reg->vhdl_post_ff_banks.count; pi++)
         APUSH(pend_ff_snap, reg->vhdl_post_ff_banks.items[pi]);
      for (unsigned pi = 0; pi < reg->vhdl_post_mw_banks.count; pi++)
         APUSH(pend_mw_snap, reg->vhdl_post_mw_banks.items[pi]);
   }
   if (apply_pending) {
      for (unsigned pi = 0; pi < reg->pending_ff_banks.count; pi++)
         APUSH(pend_ff_snap, reg->pending_ff_banks.items[pi]);
      for (unsigned pi = 0; pi < reg->pending_mw_banks.count; pi++)
         APUSH(pend_mw_snap, reg->pending_mw_banks.items[pi]);
      vhdl_core_apply_pending_commits(reg);
   }
   else if (have_pending) {
      // Discard the sampled next state and let Mode B recompute the edge
      reg->pending_ff_banks.count = 0;
      reg->pending_mw_banks.count = 0;
   }

   A(rt_signal_t *) chg_wake_sigs = AINIT;
   for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
      const core_desc_vhdl_state_t *ds = &(d->vhdl_states[i]);
      const core_sig_bind_t *sb = &(reg->state_sigs[i]);
      if (sb->sig == NULL)
         continue;
      bool st_dirty_delta = false;
      if (apply_pending || pend_ff_snap.count > 0 || pend_mw_snap.count > 0) {
         if (ds->flags & CORE_VS_MEM) {
            for (unsigned pi = 0; pi < pend_mw_snap.count && !st_dirty_delta; pi++) {
               const core_desc_mw_bank_t *mb = &(d->mw_banks[pend_mw_snap.items[pi]]);
               for (uint32_t k = 0; k < mb->mw_count; k++) {
                  if (d->memwrs[mb->mw_off + k].mem_idx == ds->mem_idx) {
                     st_dirty_delta = true;
                     break;
                  }
               }
            }
         }
         else if (ds->slot != CORE_NO_SLOT) {
            const uint32_t st_end = ds->slot + ds->nwords;
            for (unsigned pi = 0; pi < pend_ff_snap.count; pi++) {
               const core_desc_ff_bank_t *bk = &(d->ff_banks[pend_ff_snap.items[pi]]);
               if (ds->slot < bk->state_off + bk->nwords && st_end > bk->state_off) {
                  st_dirty_delta = true;
                  break;
               }
            }
         }
      }
      const bool exact_state_sync = st_dirty_delta
         || (h->flags & CORE_REG_MIXED_FUSED) != 0
         || (ds->flags & CORE_VS_SV_LOGIC) != 0;
      if (ds->flags & CORE_VS_MEM) {
         const core_desc_mem_t *dm = &(d->mems[ds->mem_idx]);
         const bool inv = (dm->flags & CORE_IO_TWO_STATE) == 0;
         const bool down = (ds->flags & CORE_VS_MEM_DOWN) != 0;
         bool mem_chg = false;
         uint64_t stack_a[16], stack_b[16];
         uint64_t *ta = stack_a, *tb = stack_b;
         if (ds->nwords > ARRAY_LEN(stack_a)) {
            ta = xmalloc_array(ds->nwords, sizeof(uint64_t));
            tb = xmalloc_array(ds->nwords, sizeof(uint64_t));
         }
         for (uint32_t a = 0; a < ds->depth; a++) {
            const uint32_t sig_a = down ? (ds->depth - 1u - a) : a;
            const int32_t elem_off = sb->offset + (int32_t)(sig_a * ds->elem_stride);
            if (unlikely(reg->vhdl_mem_held_rows != NULL
                         && reg->vhdl_mem_n_held_rows[ds->mem_idx] > 0
                         && reg->vhdl_mem_held_rows[ds->mem_idx][a])) {
               if (!(sb->sig->shared.flags & SIG_F_PACKED)) {
                  const uint8_t *hb = reg->vhdl_mem_held_data[ds->mem_idx]
                     + (size_t)a * ds->width;
                  if ((size_t)elem_off + ds->width <= sb->sig->shared.size
                      && memcmp(sb->sig->shared.data + elem_off, hb, ds->width) != 0)
                     mem_chg = true;
                  if (exact_state_sync) {
                     rt_island_put_bytes_exact(m, sb->sig, hb, elem_off, ds->width);
                  }
                  else if (!rt_island_put_bytes_exact_silent_kernel(
                              m, sb->sig, hb, elem_off, ds->width)
                           && (size_t)elem_off + ds->width <= sb->sig->shared.size) {
                     memcpy(sb->sig->shared.data + elem_off, hb, ds->width);
                     memcpy(sb->sig->shared.data + sb->sig->shared.size + elem_off,
                            hb, ds->width);
                  }
               }
               continue;
            }
            const uint64_t *ma = reg->mem_a[ds->mem_idx]
               + (size_t)a * ds->nwords;
            const uint64_t *mb = reg->mem_b[ds->mem_idx]
               + (size_t)a * ds->nwords;
            for (uint32_t w = 0; w < ds->nwords; w++) {
               const uint64_t wm = word_mask(ds->width, w);
               const uint64_t xm = inv ? wm : 0;
               ta[w] = (ma[w] ^ xm) & wm;
               tb[w] = (mb[w] ^ xm) & wm;
            }
            // Mark internal Mode-B island fanout of changed FFs/mems so
            // combinational nets reading them (e.g. XOR trees) recompute on
            // resume; only push to chg_wake_sigs for current-delta changes.
            if (vhdl_core_unpack_signal_mode(m, &reg->vhdl_muted, sb->sig, elem_off,
                                             ta, tb, ds->width, ds->nwords,
                                             ds->flags, st_dirty_delta ? 0 : (exact_state_sync ? 1 : 3)))
               mem_chg = true;
         }
         if (mem_chg)
            APUSH(chg_wake_sigs, sb->sig);
         if (ta != stack_a) {
            free(ta);
            free(tb);
         }
      }
      else if (ds->slot != CORE_NO_SLOT) {
         bool st_chg = false;
         if (unlikely(reg->vhdl_state_held != NULL && reg->vhdl_state_held[i])) {
            if (!(sb->sig->shared.flags & SIG_F_PACKED)) {
               const uint8_t *hb = reg->vhdl_held_bytes + reg->vhdl_state_boff[i];
               if ((size_t)sb->offset + ds->width <= sb->sig->shared.size
                   && memcmp(sb->sig->shared.data + sb->offset, hb, ds->width) != 0)
                  st_chg = true;
               if (exact_state_sync) {
                  rt_island_put_bytes_exact(m, sb->sig, hb, sb->offset, ds->width);
               }
               else if (!rt_island_put_bytes_exact_silent_kernel(
                           m, sb->sig, hb, sb->offset, ds->width)
                        && (size_t)sb->offset + ds->width <= sb->sig->shared.size) {
                  memcpy(sb->sig->shared.data + sb->offset, hb, ds->width);
                  memcpy(sb->sig->shared.data + sb->sig->shared.size + sb->offset,
                         hb, ds->width);
               }
            }
         }
         else {
            if (vhdl_core_unpack_signal_mode(m, &reg->vhdl_muted, sb->sig, sb->offset,
                                             reg->state_a + ds->slot,
                                             reg->state_b + ds->slot,
                                             ds->width, ds->nwords,
                                             ds->flags, st_dirty_delta ? 0 : (exact_state_sync ? 1 : 3)))
               st_chg = true;
         }
         if (st_chg)
            APUSH(chg_wake_sigs, sb->sig);
      }
   }
   ACLEAR(pend_ff_snap);
   ACLEAR(pend_mw_snap);
   // When demoting due to trap, X-taint, or with pending dirty inputs, skip
   // unpacking combinational outputs/mats so Mode B recomputes exact 9-state
   // values without overwriting live cutout-driven or newly updated signals.
   // Unpack silently so earlier promoted-cycle transitions do not spuriously
   // wake unrelated sibling processes.
   if (!had_trap && !pending_taint && reg->dirty_ins.count == 0) {
      for (uint32_t i = 0; i < h->n_outputs; i++) {
         const core_desc_io_t *io = &(d->outputs[i]);
         const core_sig_bind_t *sb = &(reg->out_sigs[i]);
         if (io->slot == CORE_NO_SLOT || sb->sig == NULL)
            continue;
         uint32_t flags = (io->flags & CORE_IO_SCALAR_INT ? CORE_VS_SCALAR_INT : 0)
            | (io->flags & CORE_IO_TWO_STATE ? CORE_VS_TWO_STATE : 0)
            | (io->flags & CORE_IO_SV_SIG ? CORE_VS_SV_LOGIC : 0);
         const int act_mode = ((h->flags & CORE_REG_MIXED_FUSED) != 0
                               || (flags & CORE_VS_SV_LOGIC) != 0) ? 1 : 2;
         (void)vhdl_core_unpack_signal_mode(m, &reg->vhdl_muted, sb->sig, sb->offset,
                                            reg->state_a + io->slot,
                                            reg->state_b + io->slot,
                                            io->width, io->nwords, flags,
                                            act_mode);
      }
      for (uint32_t i = 0; i < h->n_mats; i++) {
         const core_desc_mat_t *dm = &(d->mats[i]);
         const core_sig_bind_t *sb = &(reg->mat_sigs[i]);
         if (dm->slot == CORE_NO_SLOT || sb->sig == NULL
             || (dm->flags & (CORE_MAT_IS_MEM | CORE_MAT_SCALARISED)))
            continue;
         uint32_t flags = (dm->flags & CORE_MAT_SCALAR_INT ? CORE_VS_SCALAR_INT : 0)
            | (dm->flags & CORE_MAT_TWO_STATE ? CORE_VS_TWO_STATE : 0)
            | (dm->flags & CORE_MAT_SV_SIG ? CORE_VS_SV_LOGIC : 0);
         const int act_mode = ((h->flags & CORE_REG_MIXED_FUSED) != 0
                               || (flags & CORE_VS_SV_LOGIC) != 0) ? 1 : 2;
         (void)vhdl_core_unpack_signal_mode(m, &reg->vhdl_muted, sb->sig, sb->offset,
                                            reg->state_a + dm->slot,
                                            reg->state_b + dm->slot,
                                            dm->width, dm->nwords, flags,
                                            act_mode);
      }
   }
   vhdl_core_clear_queues(reg);
   reg->vhdl_publish_suppressed = false;
   clear_change_trackers(reg);
   reg->vhdl_muted = 0;
   if ((reg->d.hdr->flags & CORE_REG_VHDL_PROMOTABLE)
       && !reg->vhdl_ext_observed && reg->vhdl_quick_demotes < 32)
      reg->mgr->any_vhdl_core_tick++;
   rt_vhdl_pre_in_t *pre_ins = NULL;
   uint8_t *pre_bytes = NULL;
   unsigned n_pre_ins = 0;
   // Always capture pre-edge input values on any non-applied clocked demote
   // (including deopt / IEEE warning / trap / discarded pending banks) so
   // Mode-B FF re-sampling never suffers post-edge hold-time shoot-through.
   if (!apply_pending && n_edge_sigs > 0 && h->n_inputs > 0) {
      size_t total_bytes = 0;
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         const core_desc_io_t *io = &(d->inputs[i]);
         const core_sig_bind_t *sb = &(reg->in_sigs[i]);
         if (io->slot == CORE_NO_SLOT || sb->sig == NULL)
            continue;
         if (io->flags & CORE_IO_SCALAR_INT) {
            const uint32_t sz = sb->sig->nexus.size > 0
               ? sb->sig->nexus.size : sb->sig->shared.size;
            if (sz != 1 && sz != 2 && sz != 4 && sz != 8)
               continue;
            total_bytes += sz;
         }
         else
            total_bytes += io->width;
      }
      if (total_bytes > 0) {
         pre_ins = xmalloc_array(h->n_inputs, sizeof(rt_vhdl_pre_in_t));
         pre_bytes = xmalloc(total_bytes);
         uint8_t *bp = pre_bytes;
         for (uint32_t i = 0; i < h->n_inputs; i++) {
            const core_desc_io_t *io = &(d->inputs[i]);
            const core_sig_bind_t *sb = &(reg->in_sigs[i]);
            if (io->slot == CORE_NO_SLOT || sb->sig == NULL)
               continue;
            const bool is_int = (io->flags & CORE_IO_SCALAR_INT) != 0;
            uint32_t cnt = 0;
            if (is_int) {
               const uint32_t sz = sb->sig->nexus.size > 0
                  ? sb->sig->nexus.size : sb->sig->shared.size;
               const uint64_t v = reg->state_a[io->slot] & word_mask(io->width, 0);
               if (sz == 1)      bp[0] = (uint8_t)v;
               else if (sz == 2) { uint16_t t = (uint16_t)v; memcpy(bp, &t, 2); }
               else if (sz == 4) { uint32_t t = (uint32_t)v; memcpy(bp, &t, 4); }
               else if (sz == 8) { memcpy(bp, &v, 8); }
               else              continue;
               pre_ins[n_pre_ins++] = (rt_vhdl_pre_in_t){
                  .sig    = sb->sig,
                  .offset = (uint32_t)sb->offset,
                  .count  = 1,
                  .bytes  = bp,
               };
               bp += sz;
            }
            else {
               const bool ts = (io->flags & CORE_IO_TWO_STATE) != 0;
               const bool is_vhdl = (io->flags & CORE_IO_SV_SIG) == 0;
               const bool is_std = is_vhdl ? !ts
                  : (sb->sig->shared.flags & SIG_F_STD_LOGIC) != 0;
               cnt = io->width;
               if (unlikely(reg->vhdl_in_held != NULL && reg->vhdl_in_held[i]))
                  memcpy(bp, reg->vhdl_held_bytes + reg->vhdl_in_boff[i], cnt);
               else
                  encode_ab_to_bytes(reg->state_a + io->slot,
                                     reg->state_b + io->slot,
                                     io->width, io->nwords, ts, is_std, is_vhdl, bp);
               pre_ins[n_pre_ins++] = (rt_vhdl_pre_in_t){
                  .sig    = sb->sig,
                  .offset = (uint32_t)sb->offset,
                  .count  = cnt,
                  .bytes  = bp,
               };
               bp += cnt;
            }
         }
      }
   }
   // Include changed FF/MW state signals in the dirty set passed to
   // rt_island_vhdl_mute_ex so Mode-B islands reading those FFs recompute
   // instead of silently absorbing the updated value into isl->sigs.
   rt_signal_t *all_dirty_s[128];
   rt_signal_t **all_dirty = all_dirty_s;
   unsigned n_all_dirty = n_dirty_sigs + chg_wake_sigs.count;
   if (n_all_dirty > ARRAY_LEN(all_dirty_s))
      all_dirty = xmalloc_array(n_all_dirty, sizeof(rt_signal_t *));
   if (n_dirty_sigs > 0)
      memcpy(all_dirty, dirty_sigs, n_dirty_sigs * sizeof(rt_signal_t *));
   if (chg_wake_sigs.count > 0)
      memcpy(all_dirty + n_dirty_sigs, chg_wake_sigs.items,
             chg_wake_sigs.count * sizeof(rt_signal_t *));
   rt_island_vhdl_mute_ex(m, &reg->vhdl_muted, false, edge_sigs, n_edge_sigs,
                          pre_ins, n_pre_ins, all_dirty, n_all_dirty);
   if (all_dirty != all_dirty_s)
      free(all_dirty);
   free(pre_ins);
   free(pre_bytes);
   rt_model_wake_vhdl_muted(m, &reg->vhdl_muted);
   for (unsigned i = 0; i < n_dirty_sigs; i++)
      rt_model_wake_vhdl_muted_on_sig(m, &reg->vhdl_muted, dirty_sigs[i]);
   if (dirty_sigs != dirty_sigs_s)
      free(dirty_sigs);
   for (unsigned i = 0; i < chg_wake_sigs.count; i++)
      rt_model_wake_vhdl_muted_on_sig(m, &reg->vhdl_muted,
                                      chg_wake_sigs.items[i]);
   ACLEAR(chg_wake_sigs);
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      if (reg->out_sigs[i].sig != NULL)
         rt_model_sync_vhdl_demote_port(m, &reg->vhdl_muted,
                                        reg->out_sigs[i].sig);
   }
   for (uint32_t i = 0; i < h->n_mats; i++) {
      if (reg->mat_sigs[i].sig != NULL)
         rt_model_sync_vhdl_demote_port(m, &reg->vhdl_muted,
                                        reg->mat_sigs[i].sig);
   }
}

static void vhdl_reg_map_sig(rt_svcore_mgr_t *mgr, rt_signal_t *sig,
                             core_rt_region_t *reg, bool is_interior,
                             bool is_driven_or_interior)
{
   if (sig == NULL)
      return;
   sig->shared.flags |= SIG_F_VHDL_CORE;
   if (mgr->vhdl_sig_reg_map == NULL) {
      mgr->vhdl_sig_reg_map = hash_new(256);
      mgr->vhdl_wcache = xcalloc_array(CORE_VHDL_WCACHE_SIZE,
                                       sizeof(core_vhdl_wcache_ent_t));
      mgr->vhdl_wcache_gen = 1;
   }
   mgr->vhdl_wcache_gen++;
   core_vhdl_sig_link_t *head = hash_get(mgr->vhdl_sig_reg_map, sig);
   for (core_vhdl_sig_link_t *p = head; p != NULL; p = p->next) {
      if (p->reg == reg) {
         if (!is_interior)
            p->is_interior = false;
         if (is_driven_or_interior)
            p->is_driven_or_interior = true;
         return;
      }
   }
   core_vhdl_sig_link_t *node = xcalloc(sizeof(core_vhdl_sig_link_t));
   node->reg = reg;
   node->is_interior = is_interior;
   node->is_driven_or_interior = is_driven_or_interior;
   node->next = head;
   hash_put(mgr->vhdl_sig_reg_map, sig, node);
}

static void vhdl_reg_mark_input_only(rt_svcore_mgr_t *mgr, rt_signal_t *sig,
                                     core_rt_region_t *reg)
{
   if (sig == NULL || mgr->vhdl_sig_reg_map == NULL)
      return;
   mgr->vhdl_wcache_gen++;
   for (core_vhdl_sig_link_t *p = hash_get(mgr->vhdl_sig_reg_map, sig);
        p != NULL; p = p->next) {
      if (p->reg == reg) {
         p->is_interior = false;
         p->is_driven_or_interior = false;
         return;
      }
   }
}

static void vhdl_reg_map_scope_sigs(rt_svcore_mgr_t *mgr, rt_scope_t *s,
                                    core_rt_region_t *reg, rt_scope_t **cuts,
                                    unsigned n_cuts)
{
   if (s == NULL || vhdl_core_block_is_cutout(s->where))
      return;
   for (unsigned i = 0; i < n_cuts; i++)
      if (cuts[i] != NULL && cuts[i] == s)
         return;
   for (unsigned i = 0; i < s->signals.count; i++) {
      rt_signal_t *sig = s->signals.items[i];
      vhdl_reg_map_sig(mgr, sig, reg, true, true);
      APUSH(reg->vhdl_interior_sigs, sig);
   }
   for (unsigned i = 0; i < s->children.count; i++)
      vhdl_reg_map_scope_sigs(mgr, s->children.items[i], reg, cuts, n_cuts);
}

static void vhdl_collect_cutout_scopes(rt_scope_t *s, shash_t *cut_names,
                                       rt_scope_t ***cuts_io,
                                       unsigned *n_io, unsigned *cap_io)
{
   if (s == NULL)
      return;
   if (s->where != NULL && tree_kind(s->where) == T_BLOCK
       && tree_decls(s->where) > 0) {
      tree_t h = tree_decl(s->where, 0);
      if (h != NULL && tree_kind(h) == T_HIER
          && shash_get(cut_names, istr(tree_ident(h))) != NULL) {
         if (*n_io == *cap_io) {
            *cap_io = *cap_io > 0 ? *cap_io * 2u : 8u;
            *cuts_io = xrealloc_array(*cuts_io, *cap_io, sizeof(rt_scope_t *));
         }
         (*cuts_io)[(*n_io)++] = s;
         return;
      }
   }
   for (unsigned i = 0; i < s->children.count; i++)
      vhdl_collect_cutout_scopes(s->children.items[i], cut_names,
                                 cuts_io, n_io, cap_io);
}

static bool vhdl_state_sigs_all_bound(const core_rt_region_t *reg)
{
   const core_desc_hdr_t *h = reg->d.hdr;
   if (h->n_vhdl_states == 0)
      return true;
   if (reg->state_sigs == NULL)
      return false;
   for (uint32_t i = 0; i < h->n_vhdl_states; i++)
      if (reg->state_sigs[i].sig == NULL)
         return false;
   return true;
}

void rt_svcore_attach_vhdl_mode_b(rt_model_t *m, rt_scope_t *root_scope,
                                  const char *root_name,
                                  tree_t *cutout_blocks, unsigned n_cutouts,
                                  tree_t *obs_procs, unsigned n_obs)
{
   if (m == NULL || root_scope == NULL || root_name == NULL)
      return;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->region_map == NULL)
      return;
   core_rt_region_t *reg = shash_get(mgr->region_map, root_name);
   if (reg == NULL)
      return;
   const core_desc_hdr_t *h = reg->d.hdr;
   unsigned n_cuts = 0, cap_cuts = n_cutouts + h->n_vhdl_cutouts;
   rt_scope_t **cuts = cap_cuts > 0
      ? xmalloc_array(cap_cuts, sizeof(rt_scope_t *)) : NULL;
   for (unsigned i = 0; i < n_cutouts; i++) {
      rt_scope_t *cs = find_scope(m, cutout_blocks[i]);
      if (cs != NULL)
         cuts[n_cuts++] = cs;
   }
   if (h->n_vhdl_cutouts > 0 && n_cuts < h->n_vhdl_cutouts) {
      shash_t *cut_names = shash_new(MAX(16u, h->n_vhdl_cutouts * 2u));
      for (uint32_t i = 0; i < h->n_vhdl_cutouts; i++) {
         shash_put(cut_names, desc_str(&reg->d, reg->d.vhdl_cutouts[i]),
                   (void *)(uintptr_t)1);
      }
      vhdl_collect_cutout_scopes(root_scope, cut_names,
                                 &cuts, &n_cuts, &cap_cuts);
      shash_free(cut_names);
   }
   rt_model_attach_vhdl_mute(m, root_scope, &reg->vhdl_muted, cuts, n_cuts,
                             obs_procs, n_obs);
   rt_island_attach_vhdl_mute(m, root_scope, &reg->vhdl_muted, cuts, n_cuts);
   if (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS
       && (h->flags & CORE_REG_VHDL_PROMOTABLE) != 0
       && !reg->vhdl_ext_observed
       && vhdl_state_sigs_all_bound(reg))
      reg->vhdl_muted = 1;
   if (reg->d.hdr->flags & CORE_REG_VHDL_PROMOTABLE)
      mgr->any_vhdl_core_tick++;
   vhdl_reg_map_scope_sigs(mgr, root_scope, reg, cuts, n_cuts);
   // Pure inputs are handled by rt_svcore_input_watch + vhdl_input_clean;
   // mark them input-only first, then re-promote any signal that is also
   // driven/internal (inout, state, out, mat).
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      vhdl_reg_map_sig(mgr, reg->in_sigs[i].sig, reg, false, false);
      vhdl_reg_mark_input_only(mgr, reg->in_sigs[i].sig, reg);
   }
   for (uint32_t i = 0; i < h->n_vhdl_states; i++)
      vhdl_reg_map_sig(mgr, reg->state_sigs[i].sig, reg, true, true);
   for (uint32_t i = 0; i < h->n_outputs; i++)
      vhdl_reg_map_sig(mgr, reg->out_sigs[i].sig, reg, false, true);
   for (uint32_t i = 0; i < h->n_mats; i++)
      vhdl_reg_map_sig(mgr, reg->mat_sigs[i].sig, reg, false, true);
   free(cuts);
}

bool rt_svcore_has_vhdl_active(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL && mgr->any_vhdl_core_active != 0;
}

bool rt_svcore_has_vhdl_tick(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL && mgr->any_vhdl_core_tick != 0;
}

uint64_t rt_svcore_vhdl_demote_seq(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL ? mgr->vhdl_demote_seq : 0;
}

void rt_svcore_vhdl_pre_island(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->any_dirty || mgr->any_vhdl_core_active == 0)
      return;
   for (unsigned i = 0; i < mgr->dirty_regs.count; i++) {
      core_rt_region_t *reg = mgr->dirty_regs.items[i];
      if ((reg->d.hdr->flags & CORE_REG_VHDL) == 0
          || reg->vhdl_mode != VHDL_MODE_CORE)
         continue;
      if (reg->two_state_mode)
         continue;
      for (unsigned k = 0; k < reg->dirty_ins.count; k++) {
         const uint32_t idx = reg->dirty_ins.items[k];
         const core_desc_io_t *io = &(reg->d.inputs[idx]);
         if ((io->flags & (CORE_IO_SCALAR_INT | CORE_IO_TWO_STATE | CORE_IO_SV_SIG)) != 0)
            continue;
         if (vhdl_sig_raw_tier_b(m, reg->in_sigs[idx].sig,
                                 reg->in_sigs[idx].offset, io->width,
                                 CORE_VS_STD_LOGIC)) {
            if ((io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) != 0
                || io->cons_ff_count > 0 || io->cons_mw_count > 0
                || io->dirty_steps.n_w > 0
                || reg->in_feeds_out[idx] || reg->has_always_out
                || !reg->d.hdr->step_gating_ok
                || (io->flags & CORE_IO_WRITABLE) != 0) {
               vhdl_core_demote(m, reg);
               break;
            }
         }
      }
   }
}

void rt_svcore_vhdl_on_sig_force(rt_model_t *m, rt_signal_t *sig)
{
   if (m == NULL || sig == NULL)
      return;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->any_vhdl_core_active == 0
       || mgr->vhdl_sig_reg_map == NULL)
      return;
   for (core_vhdl_sig_link_t *p = hash_get(mgr->vhdl_sig_reg_map, sig);
        p != NULL; p = p->next) {
      if (p->reg->vhdl_mode == VHDL_MODE_CORE)
         vhdl_core_demote(m, p->reg);
   }
}

void rt_svcore_vhdl_on_sig_write(rt_model_t *m, rt_signal_t *sig)
{
   if (m == NULL || sig == NULL)
      return;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->any_vhdl_core_active == 0
       || mgr->vhdl_sig_reg_map == NULL)
      return;
   const uint32_t wi =
      (uint32_t)(((uintptr_t)sig >> 6) & (CORE_VHDL_WCACHE_SIZE - 1u));
   core_vhdl_wcache_ent_t *we = mgr->vhdl_wcache != NULL
      ? &mgr->vhdl_wcache[wi] : NULL;
   if (likely(we != NULL && we->sig == sig
              && we->gen == mgr->vhdl_wcache_gen)) {
      if (likely(!we->has_driven))
         return;
   }
   bool any_driven = false;
   for (core_vhdl_sig_link_t *p = hash_get(mgr->vhdl_sig_reg_map, sig);
        p != NULL; p = p->next) {
      if (p->is_driven_or_interior) {
         any_driven = true;
         if (p->reg->vhdl_mode == VHDL_MODE_CORE
             && !p->reg->vhdl_publish_suppressed
             && !p->reg->vhdl_self_pub)
            vhdl_core_demote(m, p->reg);
      }
   }
   if (we != NULL) {
      we->sig = sig;
      we->gen = mgr->vhdl_wcache_gen;
      we->has_driven = any_driven ? 1u : 0u;
   }
}

void rt_svcore_vhdl_on_observer_attached_from(rt_model_t *m, rt_signal_t *sig,
                                               const uint8_t *owner_mute)
{
   if (m == NULL || sig == NULL)
      return;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->vhdl_sig_reg_map == NULL)
      return;
   const rt_proc_t *ap = get_active_proc();
   for (core_vhdl_sig_link_t *p = hash_get(mgr->vhdl_sig_reg_map, sig);
        p != NULL; p = p->next) {
      if (ap != NULL && ap->vhdl_core_mute == &p->reg->vhdl_muted)
         continue;
      if (owner_mute != NULL && owner_mute == &p->reg->vhdl_muted)
         continue;
      if (p->is_interior) {
         if (!p->reg->vhdl_ext_observed
             && getenv("NVC_VHDL_CORE_DUMP") != NULL) {
            printf("VHDL-EXT-OBS %s: sig=%s proc=%s ra=%p\n",
                   desc_str(&p->reg->d, p->reg->d.hdr->root_name_str),
                   sig->where ? istr(tree_ident(sig->where)) : "?",
                   ap && ap->name ? istr(ap->name) : "<none>",
                   __builtin_return_address(0));
            fflush(stdout);
         }
         p->reg->vhdl_ext_observed = true;
         if (p->reg->vhdl_mode == VHDL_MODE_CORE)
            vhdl_core_demote(m, p->reg);
      }
   }
}

void rt_svcore_vhdl_on_observer_attached(rt_model_t *m, rt_signal_t *sig)
{
   rt_svcore_vhdl_on_observer_attached_from(m, sig, NULL);
}

static bool vhdl_tick_inner(rt_model_t *m, rt_svcore_mgr_t *mgr, void *arg)
{
   (void)arg;
   const uint64_t tick = mgr->vhdl_tick;
   uint32_t still_pending = 0;
   for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
      core_rt_region_t *reg = mgr->regions.items[ri];
      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;
      if (!(h->flags & CORE_REG_VHDL) || reg->vhdl_mode != VHDL_MODE_B)
         continue;
      if (!(h->flags & CORE_REG_VHDL_PROMOTABLE) || reg->vhdl_ext_observed)
         continue;
      if (reg->vhdl_quick_demotes >= 32)
         continue;
      still_pending++;
      if (reg->dirty || reg->dirty_ins.count > 0
          || reg->n_pending_commits > 0
          || reg->pending_ff_banks.count > 0
          || reg->pending_mw_banks.count > 0)
         continue;

      bool has_clk = false;
      for (uint32_t i = 0; i < h->n_inputs; i++)
         if ((reg->d.inputs[i].flags & CORE_IO_CLOCK) != 0) {
            has_clk = true;
            break;
         }
      const uint64_t progress = has_clk ? reg->vhdl_clk_edges : tick;
      if (reg->vhdl_promote_attempts == 0 && reg->vhdl_next_try == 0) {
         if (progress < 2u)
            continue;
      }
      else if (progress < reg->vhdl_next_try)
         continue;

      const bool can = vhdl_core_can_promote(m, reg);
      if (!can || !vhdl_core_promote(m, reg)) {
         if (getenv("NVC_VHDL_CORE_DUMP") != NULL)
            printf("VHDL-PROMO-FAIL %s: attempt=%u progress=%" PRIu64 " can=%d\n",
                   desc_str(d, h->root_name_str), reg->vhdl_promote_attempts,
                   progress, (int)can);
         const uint32_t shift = MIN((uint32_t)reg->vhdl_promote_attempts, 16u);
         reg->vhdl_promote_attempts++;
         reg->vhdl_next_try = progress + (UINT64_C(2) << shift);
      }
   }
   mgr->any_vhdl_core_tick = still_pending;
   return true;
}

void rt_svcore_vhdl_tick(rt_model_t *m, rt_svcore_mgr_t *mgr, bool settled)
{
   if (mgr == NULL || mgr->any_vhdl_core_tick == 0)
      return;
   mgr->vhdl_tick++;
   if (!settled)
      return;
   (void)core_run_guarded(m, mgr, vhdl_tick_inner, NULL);
}

// Last published value for a single-word non-writable output/mat entry:
// skips chasing rt_signal_t and encoding/comparing when the slot is unchanged.
// pub_sh_ok is cleared on every publish_all (including time-0 reset).
static inline bool pub_shadow_same(core_rt_region_t *reg, uint32_t e,
                                   uint32_t slot, uint32_t width, bool ts)
{
   const uint64_t wm = word_mask(width, 0);
   const uint64_t a = reg->state_a[slot] & wm;
   const uint64_t b = ts ? 0 : (reg->state_b[slot] & wm);
   const uint64_t bit = UINT64_C(1) << (e & 63u);
   core_pub_shadow_t *sh = &(reg->pub_sh[e]);
   if ((reg->pub_sh_ok[e >> 6] & bit) && sh->a == a && sh->b == b)
      return true;
   sh->a = a;
   sh->b = b;
   reg->pub_sh_ok[e >> 6] |= bit;
   return false;
}

static bool bridge_deliver_ab(rt_model_t *m, core_bridge_t *br,
                              const uint64_t *a, const uint64_t *b,
                              bool src_2s);
static void svcore_queue_vhdl_bridge(rt_svcore_mgr_t *mgr, core_bridge_t *br,
                                     const uint64_t *a, const uint64_t *b,
                                     bool src_2s);

static inline bool publish_one_output(rt_model_t *m, core_rt_region_t *reg,
                                      uint32_t i)
{
   if (unlikely(reg->is_vhdl
                && (reg->vhdl_publish_suppressed || reg->vhdl_mode == VHDL_MODE_B)))
      return false;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_io_t *io = &(d->outputs[i]);
   if (io->slot == CORE_NO_SLOT || reg->out_sigs[i].sig == NULL)
      return false;
   const bool ts = reg->two_state_mode
      || (io->flags & CORE_IO_TWO_STATE) != 0;
   const bool is_vhdl_reg = unlikely(reg->is_vhdl);
   if (unlikely(is_vhdl_reg && !ts && vhdl_slot_is_9s_ext(reg, io->slot, io->nwords)))
      return false;
   bool pub = false;
   if (unlikely((io->flags & CORE_IO_WRITABLE) != 0)) {
      const bool is_proc = (io->flags & CORE_IO_WR_PROC) != 0;
      bool blocked = false;
      const bool prev_self_pub = is_vhdl_reg ? reg->vhdl_self_pub : false;
      if (is_vhdl_reg) reg->vhdl_self_pub = true;
      pub = publish_ab_to_writable_signal(
         m, reg->out_sigs[i].sig, reg->out_sigs[i].offset,
         reg->state_a + io->slot, reg->state_b + io->slot,
         io->width, io->nwords, ts, is_proc, &blocked);
      if (is_vhdl_reg) reg->vhdl_self_pub = prev_self_pub;
      if (unlikely(blocked && is_proc)) {
         read_signal_to_ab(reg->out_sigs[i].sig, reg->out_sigs[i].offset,
                           io->width, io->nwords, ts,
                           reg->state_a + io->slot,
                           reg->state_b + io->slot);
         if (unlikely(reg->wdirty_bmap != NULL)) {
            for (uint32_t w = 0; w < io->nwords; w++)
               wdirty_mark_slot(reg, io->slot + w);
         }
         if (io->prod_kind == CORE_PROD_FF) {
            const uint32_t bi = io->prod_idx;
            set_ff_bank_dirty(reg, bi);
            uint64_t any_b = 0;
            for (uint32_t w = 0; w < io->nwords; w++)
               any_b |= reg->state_b[io->slot + w];
            if (any_b != 0) {
               const core_desc_ff_bank_t *bk = &(d->ff_banks[bi]);
               reg_unit_xbit_put(reg, reg->ff_cur_has_x, bi, bk->x_bit, true);
               bump_xbit_b_epoch(reg, bk->x_bit);
            }
         }
         else if (io->prod_kind == CORE_PROD_STEP && d->hdr->step_gating_ok)
            core_smask_set(reg->dirty_steps, io->prod_idx, reg->smw);
      }
   }
   else {
      if (io->nwords == 1 && pub_shadow_same(reg, i, io->slot, io->width, ts))
         return false;
      if (unlikely(reg->out_bridge != NULL && reg->out_bridge[i] != NULL)) {
         core_bridge_t *br = reg->out_bridge[i];
         if (likely(br->active && br->n_mode_b == 0)) {
            if (unlikely(br->vhdl_sched && !reg->mgr->in_reset)) {
               svcore_queue_vhdl_bridge(reg->mgr, br,
                                        reg->state_a + io->slot,
                                        reg->state_b + io->slot, ts);
               reg->st_out_publishes++;
               return true;
            }
            if (bridge_deliver_ab(m, br,
                                  reg->state_a + io->slot,
                                  reg->state_b + io->slot, ts)) {
               reg->st_out_publishes++;
               return true;
            }
            return false;
         }
      }
      const bool is_vhdl = is_vhdl_reg && (io->flags & CORE_IO_SV_SIG) == 0;
      const bool vhdl_sched = (io->flags & CORE_IO_VHDL_SCHED) != 0;
      const bool is_sint = (io->flags & CORE_IO_SCALAR_INT) != 0;
      const bool prev_self_pub = is_vhdl_reg ? reg->vhdl_self_pub : false;
      if (is_vhdl_reg) reg->vhdl_self_pub = true;
      pub = publish_ab_to_signal_ex(m, reg->out_sigs[i].sig,
                                    reg->out_sigs[i].offset,
                                    reg->state_a + io->slot,
                                    reg->state_b + io->slot,
                                    io->width, io->nwords, ts,
                                    is_vhdl, vhdl_sched, is_sint,
                                    reg->mgr->in_reset);
      if (is_vhdl_reg) reg->vhdl_self_pub = prev_self_pub;
   }
   if (pub) {
      if (unlikely(reg->mgr->in_reset)
          && io->prod_kind != CORE_PROD_FF
          && io->prod_kind != CORE_PROD_MEM)
         model_svsim_init_event(m, reg->out_sigs[i].sig,
                                (uint32_t)reg->out_sigs[i].offset,
                                (int32_t)io->width);
      reg->st_out_publishes++;
      return true;
   }
   return false;
}

static inline bool publish_one_mat(rt_model_t *m, core_rt_region_t *reg,
                                   uint32_t i, bool publish_all)
{
   const bool is_vhdl_reg = unlikely(reg->is_vhdl);
   if (unlikely(is_vhdl_reg
                && (reg->vhdl_publish_suppressed || reg->vhdl_mode == VHDL_MODE_B)))
      return false;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_mat_t *dm = &(d->mats[i]);
   if ((dm->flags & CORE_MAT_WRITABLE) || reg->mat_is_alias[i])
      return false;
   rt_signal_t *sig = reg->mat_sigs[i].sig;
   if (sig == NULL)
      return false;
   const int32_t base_off = reg->mat_sigs[i].offset;
   const bool ts = reg->two_state_mode
      || (dm->flags & CORE_MAT_TWO_STATE) != 0;

   if (!(dm->flags & (CORE_MAT_IS_MEM | CORE_MAT_SCALARISED))) {
      if (dm->slot == CORE_NO_SLOT)
         return false;
      if (unlikely(is_vhdl_reg && !ts && vhdl_slot_is_9s_ext(reg, dm->slot, dm->nwords)))
         return false;
      if (dm->prod_kind == CORE_PROD_INPUT
          && dm->prod_idx < d->hdr->n_inputs
          && sig == reg->in_sigs[dm->prod_idx].sig
          && base_off == reg->in_sigs[dm->prod_idx].offset)
         return false;
      if (dm->nwords == 1
          && pub_shadow_same(reg, d->hdr->n_outputs + i, dm->slot,
                             dm->width, ts))
         return false;
      if (unlikely(reg->mat_direct != NULL) && reg->mat_direct[i] != NULL) {
         // Only the dump reads the net: it takes the value from the state
         wave_direct_queue(reg->mat_direct[i]);
         return false;
      }
      if (unlikely(reg->mat_bridge != NULL && reg->mat_bridge[i] != NULL)) {
         core_bridge_t *br = reg->mat_bridge[i];
         if (likely(br->active && br->n_mode_b == 0)) {
            if (unlikely(br->vhdl_sched && !reg->mgr->in_reset)) {
               svcore_queue_vhdl_bridge(reg->mgr, br,
                                        reg->state_a + dm->slot,
                                        reg->state_b + dm->slot, ts);
               reg->st_out_publishes++;
               return true;
            }
            if (bridge_deliver_ab(m, br,
                                  reg->state_a + dm->slot,
                                  reg->state_b + dm->slot, ts)) {
               reg->st_out_publishes++;
               return true;
            }
            return false;
         }
      }
      const bool is_vhdl = is_vhdl_reg && (dm->flags & CORE_MAT_SV_SIG) == 0;
      const bool vhdl_sched = is_vhdl;
      const bool is_sint = (dm->flags & CORE_MAT_SCALAR_INT) != 0;
      const bool prev_self_pub = is_vhdl_reg ? reg->vhdl_self_pub : false;
      if (is_vhdl_reg) reg->vhdl_self_pub = true;
      const bool mat_pub = publish_ab_to_signal_ex(m, sig, base_off,
                                  reg->state_a + dm->slot,
                                  reg->state_b + dm->slot,
                                  dm->width, dm->nwords, ts,
                                  is_vhdl, vhdl_sched, is_sint,
                                  reg->mgr->in_reset);
      if (is_vhdl_reg) reg->vhdl_self_pub = prev_self_pub;
      if (mat_pub) {
         if (unlikely(reg->mgr->in_reset)
             && dm->prod_kind != CORE_PROD_FF
             && dm->prod_kind != CORE_PROD_MEM)
            model_svsim_init_event(m, sig, (uint32_t)base_off,
                                   (int32_t)dm->width);
         reg->st_out_publishes++;
         return true;
      }
      return false;
   }
   else if (dm->flags & CORE_MAT_IS_MEM) {
      const uint32_t mi = dm->slot;
      const uint32_t stride = dm->nwords;
      const bool down = (dm->flags & CORE_MAT_MEM_DOWN) != 0;
      const bool inv = (d->mems[mi].flags & CORE_IO_TWO_STATE) == 0;
      const bool is_vhdl_m = is_vhdl_reg && (dm->flags & CORE_MAT_SV_SIG) == 0;
      const bool vhdl_sched_m = is_vhdl_m;
      const bool is_sint_m = (dm->flags & CORE_MAT_SCALAR_INT) != 0;
      uint64_t stack_a[8], stack_b[8];
      uint64_t *tmp_a = stride <= 8 ? stack_a : xmalloc_array(stride, sizeof(uint64_t));
      uint64_t *tmp_b = stride <= 8 ? stack_b : xmalloc_array(stride, sizeof(uint64_t));
      bool any = false;
      const bool prev_self_pub = is_vhdl_reg ? reg->vhdl_self_pub : false;
      if (is_vhdl_reg) reg->vhdl_self_pub = true;
      if (!publish_all && !reg->mem_dirty_all[mi]) {
         for (unsigned k = 0; k < reg->dirty_mem_elems.count; k++) {
            const uint64_t de = reg->dirty_mem_elems.items[k];
            if ((uint32_t)(de >> 32) != mi)
               continue;
            const uint32_t e = (uint32_t)de;
            if (e >= dm->nelems)
               continue;
            if (unlikely(is_vhdl_reg && !ts && reg->vhdl_mem_held_rows != NULL
                         && reg->vhdl_mem_n_held_rows[mi] > 0
                         && reg->vhdl_mem_held_rows[mi][e]))
               continue;
            const uint32_t sig_e = down ? (dm->nelems - 1u - e) : e;
            const uint64_t *ea = reg->mem_a[mi] + (size_t)e * stride;
            const uint64_t *eb = reg->mem_b[mi] + (size_t)e * stride;
            if (inv) {
               for (uint32_t w = 0; w < stride; w++) {
                  const uint64_t wm = word_mask(dm->width, w);
                  tmp_a[w] = (ea[w] ^ wm) & wm;
                  tmp_b[w] = (eb[w] ^ wm) & wm;
               }
               ea = tmp_a;
               eb = tmp_b;
            }
            if (publish_ab_to_signal_ex(m, sig, base_off + (int32_t)(sig_e * dm->width),
                                        ea, eb, dm->width, stride, ts,
                                        is_vhdl_m, vhdl_sched_m, is_sint_m,
                                        reg->mgr->in_reset)) {
               reg->st_out_publishes++;
               any = true;
            }
         }
         if (is_vhdl_reg) reg->vhdl_self_pub = prev_self_pub;
         if (tmp_a != stack_a) {
            free(tmp_a);
            free(tmp_b);
         }
         return any;
      }
      for (uint32_t e = 0; e < dm->nelems; e++) {
         if (unlikely(is_vhdl_reg && !ts && reg->vhdl_mem_held_rows != NULL
                      && reg->vhdl_mem_n_held_rows[mi] > 0
                      && reg->vhdl_mem_held_rows[mi][e]))
            continue;
         const uint32_t sig_e = down ? (dm->nelems - 1u - e) : e;
         const uint64_t *ea = reg->mem_a[mi] + (size_t)e * stride;
         const uint64_t *eb = reg->mem_b[mi] + (size_t)e * stride;
         if (inv) {
            for (uint32_t w = 0; w < stride; w++) {
               const uint64_t wm = word_mask(dm->width, w);
               tmp_a[w] = (ea[w] ^ wm) & wm;
               tmp_b[w] = (eb[w] ^ wm) & wm;
            }
            ea = tmp_a;
            eb = tmp_b;
         }
         if (publish_ab_to_signal_ex(m, sig, base_off + (int32_t)(sig_e * dm->width),
                                     ea, eb, dm->width, stride, ts,
                                     is_vhdl_m, vhdl_sched_m, is_sint_m,
                                     reg->mgr->in_reset)) {
            reg->st_out_publishes++;
            any = true;
         }
      }
      if (is_vhdl_reg) reg->vhdl_self_pub = prev_self_pub;
      if (tmp_a != stack_a) {
         free(tmp_a);
         free(tmp_b);
      }
      return any;
   }
   else if (dm->flags & CORE_MAT_SCALARISED) {
      const bool down = (dm->flags & CORE_MAT_MEM_DOWN) != 0;
      const bool prev_self_pub = is_vhdl_reg ? reg->vhdl_self_pub : false;
      if (is_vhdl_reg) reg->vhdl_self_pub = true;
      bool any = false;
      const bool is_vhdl_s = is_vhdl_reg && (dm->flags & CORE_MAT_SV_SIG) == 0;
      const bool is_sint_s = (dm->flags & CORE_MAT_SCALAR_INT) != 0;
      for (uint32_t e = 0; e < dm->nelems; e++) {
         const uint32_t sl = d->u32_pool[dm->slot_pool_off + e];
         if (sl == CORE_NO_SLOT)
            continue;
         if (unlikely(is_vhdl_reg && !ts && vhdl_slot_is_9s_ext(reg, sl, dm->nwords)))
            continue;
         const uint32_t sig_e = down ? (dm->nelems - 1u - e) : e;
         if (publish_ab_to_signal_ex(m, sig, base_off + (int32_t)(sig_e * dm->width),
                                     reg->state_a + sl, reg->state_b + sl,
                                     dm->width, dm->nwords, ts,
                                     is_vhdl_s, is_vhdl_s, is_sint_s,
                                     reg->mgr->in_reset)) {
            reg->st_out_publishes++;
            any = true;
         }
      }
      if (is_vhdl_reg) reg->vhdl_self_pub = prev_self_pub;
      return any;
   }
   return false;
}

static inline bool publish_pub_slice(rt_model_t *m, core_rt_region_t *reg,
                                     uint32_t off, uint32_t cnt)
{
   bool any = false;
   const uint32_t *pool = reg->pub_pool + off;
   if (reg->pub_fast != NULL) {
      const core_pub_fast_t *fast = reg->pub_fast + off;
      const uint64_t *sa = reg->state_a, *sb = reg->state_b;
      const uint64_t bmode = reg->two_state_mode ? 0 : UINT64_MAX;
      const core_pub_shadow_t *sh = reg->pub_sh;
      const uint64_t *ok = reg->pub_sh_ok;
      for (uint32_t k = 0; k < cnt; k++) {
         const core_pub_fast_t *f = &(fast[k]);
         if (likely(f->wm != 0)) {
            const uint32_t e = f->e & ~CORE_PUB_TWO_STATE;
            const uint64_t bm = f->wm
               & ~(uint64_t)(int64_t)((int32_t)f->e >> 31);
            if (((ok[e >> 6] >> (e & 63u)) & 1u)
                && sh[e].a == (sa[f->slot] & f->wm)
                && sh[e].b == (sb[f->slot] & bm & bmode))
               continue;
         }
         const uint32_t code = pool[k];
         if (code & 1u)
            any |= publish_one_mat(m, reg, code >> 1, false);
         else
            any |= publish_one_output(m, reg, code >> 1);
      }
      return any;
   }
   for (uint32_t k = 0; k < cnt; k++) {
      const uint32_t code = pool[k];
      if (code & 1u)
         any |= publish_one_mat(m, reg, code >> 1, false);
      else
         any |= publish_one_output(m, reg, code >> 1);
   }
   return any;
}

static void build_pub_index(core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;

   free(reg->pub_pool);
   free(reg->pub_fast);
   reg->pub_fast = NULL;
   free(reg->slot_pub);
   reg->slot_pub = NULL;
   free(reg->slot_pub_pool);
   reg->slot_pub_pool = NULL;
   free(reg->wdirty_pub_seen);
   reg->wdirty_pub_seen = NULL;
   free(reg->pub_step_off);
   free(reg->pub_step_cnt);
   free(reg->pub_ff_off);
   free(reg->pub_ff_cnt);
   free(reg->pub_in_off);
   free(reg->pub_in_cnt);
   free(reg->pub_mem_off);
   free(reg->pub_mem_cnt);
   free(reg->pub_sh_ok);
   free(reg->pub_sh);

   const uint32_t nent = h->n_outputs + h->n_mats;
   reg->pub_sh_ok    = xcalloc_array(MAX(1u, (nent + 63u) / 64u), sizeof(uint64_t));
   reg->pub_sh       = xcalloc_array(MAX(1u, nent), sizeof(core_pub_shadow_t));
   reg->pub_step_off = xcalloc_array(MAX(1u, h->n_steps), sizeof(uint32_t));
   reg->pub_step_cnt = xcalloc_array(MAX(1u, h->n_steps), sizeof(uint32_t));
   reg->pub_ff_off   = xcalloc_array(MAX(1u, h->n_ff_banks), sizeof(uint32_t));
   reg->pub_ff_cnt   = xcalloc_array(MAX(1u, h->n_ff_banks), sizeof(uint32_t));
   reg->pub_in_off   = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->pub_in_cnt   = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->pub_mem_off  = xcalloc_array(MAX(1u, h->n_mems), sizeof(uint32_t));
   reg->pub_mem_cnt  = xcalloc_array(MAX(1u, h->n_mems), sizeof(uint32_t));
   reg->pub_always_off = 0;
   reg->pub_always_cnt = 0;

   uint32_t total = 0;

   // Pass 1: count active publishable items per producer
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      const core_desc_io_t *io = &(d->outputs[i]);
      if (io->slot == CORE_NO_SLOT || reg->out_sigs[i].sig == NULL)
         continue;
      switch ((core_prod_kind_t)io->prod_kind) {
      case CORE_PROD_CONST:  break;
      case CORE_PROD_STEP:
         if (io->prod_idx < h->n_steps) { reg->pub_step_cnt[io->prod_idx]++; total++; }
         break;
      case CORE_PROD_FF:
         if (io->prod_idx < h->n_ff_banks) { reg->pub_ff_cnt[io->prod_idx]++; total++; }
         break;
      case CORE_PROD_INPUT:
         if (io->prod_idx < h->n_inputs) { reg->pub_in_cnt[io->prod_idx]++; total++; }
         break;
      case CORE_PROD_MEM:
         if (io->prod_idx < h->n_mems) { reg->pub_mem_cnt[io->prod_idx]++; total++; }
         break;
      case CORE_PROD_ALWAYS:
         reg->pub_always_cnt++; total++;
         break;
      }
   }

   for (uint32_t i = 0; i < h->n_mats; i++) {
      const core_desc_mat_t *dm = &(d->mats[i]);
      if ((dm->flags & CORE_MAT_WRITABLE) || reg->mat_is_alias[i])
         continue;
      rt_signal_t *sig = reg->mat_sigs[i].sig;
      if (sig == NULL)
         continue;
      if (!(dm->flags & (CORE_MAT_IS_MEM | CORE_MAT_SCALARISED))) {
         if (dm->slot == CORE_NO_SLOT)
            continue;
         if (dm->prod_kind == CORE_PROD_INPUT
             && dm->prod_idx < h->n_inputs
             && sig == reg->in_sigs[dm->prod_idx].sig
             && reg->mat_sigs[i].offset == reg->in_sigs[dm->prod_idx].offset)
            continue;
      }
      switch ((core_prod_kind_t)dm->prod_kind) {
      case CORE_PROD_CONST:  break;
      case CORE_PROD_STEP:
         if (dm->prod_idx < h->n_steps) { reg->pub_step_cnt[dm->prod_idx]++; total++; }
         break;
      case CORE_PROD_FF:
         if (dm->prod_idx < h->n_ff_banks) { reg->pub_ff_cnt[dm->prod_idx]++; total++; }
         break;
      case CORE_PROD_INPUT:
         if (dm->prod_idx < h->n_inputs) { reg->pub_in_cnt[dm->prod_idx]++; total++; }
         break;
      case CORE_PROD_MEM:
         if (dm->prod_idx < h->n_mems) { reg->pub_mem_cnt[dm->prod_idx]++; total++; }
         break;
      case CORE_PROD_ALWAYS:
         reg->pub_always_cnt++; total++;
         break;
      }
   }

   reg->pub_pool = xmalloc_array(MAX(1u, total), sizeof(uint32_t));
   uint32_t cur = 0;
   for (uint32_t i = 0; i < h->n_steps; i++) {
      reg->pub_step_off[i] = cur;
      cur += reg->pub_step_cnt[i];
      reg->pub_step_cnt[i] = 0;
   }
   for (uint32_t i = 0; i < h->n_ff_banks; i++) {
      reg->pub_ff_off[i] = cur;
      cur += reg->pub_ff_cnt[i];
      reg->pub_ff_cnt[i] = 0;
   }
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      reg->pub_in_off[i] = cur;
      cur += reg->pub_in_cnt[i];
      reg->pub_in_cnt[i] = 0;
   }
   for (uint32_t i = 0; i < h->n_mems; i++) {
      reg->pub_mem_off[i] = cur;
      cur += reg->pub_mem_cnt[i];
      reg->pub_mem_cnt[i] = 0;
   }
   reg->pub_always_off = cur;
   reg->pub_always_cnt = 0;

   // Pass 2: populate CSR pool
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      const core_desc_io_t *io = &(d->outputs[i]);
      if (io->slot == CORE_NO_SLOT || reg->out_sigs[i].sig == NULL)
         continue;
      const uint32_t code = (i << 1);
      switch ((core_prod_kind_t)io->prod_kind) {
      case CORE_PROD_CONST:  break;
      case CORE_PROD_STEP:
         if (io->prod_idx < h->n_steps)
            reg->pub_pool[reg->pub_step_off[io->prod_idx] + reg->pub_step_cnt[io->prod_idx]++] = code;
         break;
      case CORE_PROD_FF:
         if (io->prod_idx < h->n_ff_banks)
            reg->pub_pool[reg->pub_ff_off[io->prod_idx] + reg->pub_ff_cnt[io->prod_idx]++] = code;
         break;
      case CORE_PROD_INPUT:
         if (io->prod_idx < h->n_inputs)
            reg->pub_pool[reg->pub_in_off[io->prod_idx] + reg->pub_in_cnt[io->prod_idx]++] = code;
         break;
      case CORE_PROD_MEM:
         if (io->prod_idx < h->n_mems)
            reg->pub_pool[reg->pub_mem_off[io->prod_idx] + reg->pub_mem_cnt[io->prod_idx]++] = code;
         break;
      case CORE_PROD_ALWAYS:
         reg->pub_pool[reg->pub_always_off + reg->pub_always_cnt++] = code;
         break;
      }
   }

   for (uint32_t i = 0; i < h->n_mats; i++) {
      const core_desc_mat_t *dm = &(d->mats[i]);
      if ((dm->flags & CORE_MAT_WRITABLE) || reg->mat_is_alias[i])
         continue;
      rt_signal_t *sig = reg->mat_sigs[i].sig;
      if (sig == NULL)
         continue;
      if (!(dm->flags & (CORE_MAT_IS_MEM | CORE_MAT_SCALARISED))) {
         if (dm->slot == CORE_NO_SLOT)
            continue;
         if (dm->prod_kind == CORE_PROD_INPUT
             && dm->prod_idx < h->n_inputs
             && sig == reg->in_sigs[dm->prod_idx].sig
             && reg->mat_sigs[i].offset == reg->in_sigs[dm->prod_idx].offset)
            continue;
      }
      const uint32_t code = (i << 1) | 1u;
      switch ((core_prod_kind_t)dm->prod_kind) {
      case CORE_PROD_CONST:  break;
      case CORE_PROD_STEP:
         if (dm->prod_idx < h->n_steps)
            reg->pub_pool[reg->pub_step_off[dm->prod_idx] + reg->pub_step_cnt[dm->prod_idx]++] = code;
         break;
      case CORE_PROD_FF:
         if (dm->prod_idx < h->n_ff_banks)
            reg->pub_pool[reg->pub_ff_off[dm->prod_idx] + reg->pub_ff_cnt[dm->prod_idx]++] = code;
         break;
      case CORE_PROD_INPUT:
         if (dm->prod_idx < h->n_inputs)
            reg->pub_pool[reg->pub_in_off[dm->prod_idx] + reg->pub_in_cnt[dm->prod_idx]++] = code;
         break;
      case CORE_PROD_MEM:
         if (dm->prod_idx < h->n_mems)
            reg->pub_pool[reg->pub_mem_off[dm->prod_idx] + reg->pub_mem_cnt[dm->prod_idx]++] = code;
         break;
      case CORE_PROD_ALWAYS:
         reg->pub_pool[reg->pub_always_off + reg->pub_always_cnt++] = code;
         break;
      }
   }

   // Pre-filter entries, for regions with many materialised nets (a waveform)
   if (reg->wdirty_bmap != NULL) {
      const uint32_t nsw = MAX(1u, h->n_state_words);
      uint32_t *cnts = xcalloc_array(nsw, sizeof(uint32_t));
      uint32_t *offs = xcalloc_array(nsw, sizeof(uint32_t));
      reg->slot_pub = xcalloc_array(nsw, sizeof(uint32_t));
      reg->wdirty_pub_seen = xcalloc_array(MAX(1u, (nent + 63u) / 64u),
                                           sizeof(uint64_t));

      for (uint32_t k = 0; k < total; k++) {
         const uint32_t code = reg->pub_pool[k], i = code >> 1;
         if (code & 1u) {
            const core_desc_mat_t *dm = &(d->mats[i]);
            if (dm->flags & CORE_MAT_IS_MEM)
               continue;
            if (dm->flags & CORE_MAT_SCALARISED) {
               for (uint32_t e = 0; e < dm->nelems; e++) {
                  const uint32_t sl = d->u32_pool[dm->slot_pool_off + e];
                  if (sl == CORE_NO_SLOT)
                     continue;
                  for (uint32_t w = 0; w < dm->nwords && sl + w < h->n_state_words; w++)
                     cnts[sl + w]++;
               }
            }
            else if (dm->slot != CORE_NO_SLOT) {
               for (uint32_t w = 0; w < dm->nwords && dm->slot + w < h->n_state_words; w++)
                  cnts[dm->slot + w]++;
            }
         }
         else {
            const core_desc_io_t *io = &(d->outputs[i]);
            if (io->slot != CORE_NO_SLOT) {
               for (uint32_t w = 0; w < io->nwords && io->slot + w < h->n_state_words; w++)
                  cnts[io->slot + w]++;
            }
         }
      }

      uint32_t pool_sz = 1u; // index 0 unused so (off << 1) != 0
      for (uint32_t sl = 0; sl < h->n_state_words; sl++) {
         if (cnts[sl] > 1u) {
            offs[sl] = pool_sz;
            pool_sz += 1u + cnts[sl];
         }
      }
      reg->slot_pub_pool = xcalloc_array(pool_sz, sizeof(uint32_t));
      for (uint32_t sl = 0; sl < h->n_state_words; sl++) {
         if (cnts[sl] > 1u) {
            reg->slot_pub[sl] = offs[sl] << 1;
            reg->slot_pub_pool[offs[sl]] = 0;
         }
      }

#define ADD_SLOT_PUB(sl_expr, code_val) do {                         \
   const uint32_t _sl = (sl_expr);                                   \
   if (cnts[_sl] == 1u)                                              \
      reg->slot_pub[_sl] = ((code_val) << 1) | 1u;                   \
   else if (cnts[_sl] > 1u) {                                        \
      const uint32_t _off = offs[_sl];                               \
      const uint32_t _n = reg->slot_pub_pool[_off]++;                \
      reg->slot_pub_pool[_off + 1u + _n] = (code_val);               \
   }                                                                 \
} while (0)

      for (uint32_t k = 0; k < total; k++) {
         const uint32_t code = reg->pub_pool[k], i = code >> 1;
         if (code & 1u) {
            const core_desc_mat_t *dm = &(d->mats[i]);
            if (dm->flags & CORE_MAT_IS_MEM)
               continue;
            if (dm->flags & CORE_MAT_SCALARISED) {
               for (uint32_t e = 0; e < dm->nelems; e++) {
                  const uint32_t sl = d->u32_pool[dm->slot_pool_off + e];
                  if (sl == CORE_NO_SLOT)
                     continue;
                  for (uint32_t w = 0; w < dm->nwords && sl + w < h->n_state_words; w++)
                     ADD_SLOT_PUB(sl + w, code);
               }
            }
            else if (dm->slot != CORE_NO_SLOT) {
               for (uint32_t w = 0; w < dm->nwords && dm->slot + w < h->n_state_words; w++)
                  ADD_SLOT_PUB(dm->slot + w, code);
            }
         }
         else {
            const core_desc_io_t *io = &(d->outputs[i]);
            if (io->slot != CORE_NO_SLOT) {
               for (uint32_t w = 0; w < io->nwords && io->slot + w < h->n_state_words; w++)
                  ADD_SLOT_PUB(io->slot + w, code);
            }
         }
      }
#undef ADD_SLOT_PUB
      free(cnts);
      free(offs);
   }
   else {
      uint32_t n_pub_mats = 0;
      for (uint32_t k = 0; k < total; k++)
         n_pub_mats += reg->pub_pool[k] & 1u;
      if (n_pub_mats >= CORE_PUB_FAST_MIN_MATS) {
         reg->pub_fast = xmalloc_array(MAX(1u, total), sizeof(core_pub_fast_t));
         for (uint32_t k = 0; k < total; k++) {
            const uint32_t code = reg->pub_pool[k], i = code >> 1;
            core_pub_fast_t *f = &(reg->pub_fast[k]);
            f->e = 0;
            f->slot = 0;
            f->wm = 0;
            uint32_t slot, width, nwords, e;
            bool two_state, simple;
            if (code & 1u) {
               const core_desc_mat_t *dm = &(d->mats[i]);
               slot = dm->slot;
               width = dm->width;
               nwords = dm->nwords;
               e = h->n_outputs + i;
               two_state = (dm->flags & CORE_MAT_TWO_STATE) != 0;
               simple = !(dm->flags & (CORE_MAT_IS_MEM | CORE_MAT_SCALARISED
                                       | CORE_MAT_WRITABLE));
            }
            else {
               const core_desc_io_t *io = &(d->outputs[i]);
               slot = io->slot;
               width = io->width;
               nwords = io->nwords;
               e = i;
               two_state = (io->flags & CORE_IO_TWO_STATE) != 0;
               simple = !(io->flags & CORE_IO_WRITABLE);
            }
            if (!simple || nwords != 1 || slot == CORE_NO_SLOT)
               continue;
            f->slot = slot;
            f->e = e | (two_state ? CORE_PUB_TWO_STATE : 0);
            f->wm = word_mask(width, 0);
         }
      }
   }

   reg->has_always_out = (reg->pub_always_cnt > 0);
   reg->pub_index_ready = true;
}

static inline bool publish_one_code_wdirty(rt_model_t *m, core_rt_region_t *reg,
                                           uint32_t code)
{
   if (code & 1u) {
      const uint32_t i = code >> 1;
      if (likely(reg->mat_direct != NULL && reg->mat_direct[i] != NULL)) {
         wave_direct_queue(reg->mat_direct[i]);
         return false;
      }
      const core_desc_mat_t *dm = &(reg->d.mats[i]);
      if (unlikely(dm->nwords > 1u || (dm->flags & CORE_MAT_SCALARISED))) {
         const uint32_t e = reg->d.hdr->n_outputs + i;
         const uint64_t bit = UINT64_C(1) << (e & 63u);
         if (reg->wdirty_pub_seen[e >> 6] & bit)
            return false;
         reg->wdirty_pub_seen[e >> 6] |= bit;
         APUSH(reg->wdirty_seen_list, e);
      }
      return publish_one_mat(m, reg, i, false);
   }
   else {
      const uint32_t i = code >> 1;
      const core_desc_io_t *io = &(reg->d.outputs[i]);
      if (unlikely(io->nwords > 1u)) {
         const uint64_t bit = UINT64_C(1) << (i & 63u);
         if (reg->wdirty_pub_seen[i >> 6] & bit)
            return false;
         reg->wdirty_pub_seen[i >> 6] |= bit;
         APUSH(reg->wdirty_seen_list, i);
      }
      return publish_one_output(m, reg, i);
   }
}

static void svcore_build_bridges(rt_model_t *m, rt_svcore_mgr_t *mgr);

static bool publish_region_outputs(rt_model_t *m, core_rt_region_t *reg,
                                   bool publish_all)
{
   if (unlikely(!reg->mgr->bridges_built && !reg->mgr->in_reset
                && !reg->mgr->wave_attached && model_procs_started(m)))
      svcore_build_bridges(m, reg->mgr);

   if (!publish_all && !reg->out_pub_dirty && !reg->has_always_out
       && !(reg->wdirty_list != NULL && reg->wdirty_list[0] != 0))
      return false;

   const core_desc_view_t *d = &(reg->d);
   bool any = false;

   if (likely(!publish_all && reg->pub_index_ready && reg->wdirty_list != NULL)) {
      const uint32_t *slot_pub = reg->slot_pub;
      const uint32_t *sp_pool = reg->slot_pub_pool;
      for (uint32_t k = 1; k <= reg->wdirty_list[0]; k++) {
         const uint32_t sl = reg->wdirty_list[k];
         const uint32_t sp = slot_pub[sl];
         if (sp == 0)
            continue;
         if (likely(sp & 1u))
            any |= publish_one_code_wdirty(m, reg, sp >> 1);
         else {
            const uint32_t off = sp >> 1;
            const uint32_t cnt = sp_pool[off];
            for (uint32_t j = 0; j < cnt; j++)
               any |= publish_one_code_wdirty(m, reg, sp_pool[off + 1u + j]);
         }
      }
      if (unlikely(reg->wdirty_seen_list.count > 0)) {
         for (unsigned k = 0; k < reg->wdirty_seen_list.count; k++) {
            const uint32_t e = reg->wdirty_seen_list.items[k];
            reg->wdirty_pub_seen[e >> 6] &= ~(UINT64_C(1) << (e & 63u));
         }
         reg->wdirty_seen_list.count = 0;
      }
      clear_wdirty(reg);

      for (unsigned k = 0; k < reg->changed_mems.count; k++) {
         const uint32_t mi = reg->changed_mems.items[k];
         if (reg->pub_mem_cnt[mi] > 0)
            any |= publish_pub_slice(m, reg, reg->pub_mem_off[mi],
                                     reg->pub_mem_cnt[mi]);
      }

      clear_change_trackers(reg);
      return any;
   }

   if (likely(!publish_all && reg->pub_index_ready)) {
      const uint32_t smw = reg->smw;
      const uint32_t nsteps = d->hdr->n_steps;
      for (uint32_t w = 0; w < smw; w++) {
         uint64_t bits = reg->ran_steps[w];
         while (bits != 0) {
            const uint32_t si = w * 64u + (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            if (likely(si < nsteps) && reg->pub_step_cnt[si] > 0)
               any |= publish_pub_slice(m, reg, reg->pub_step_off[si],
                                        reg->pub_step_cnt[si]);
         }
      }
      for (unsigned k = 0; k < reg->changed_ff_banks.count; k++) {
         const uint32_t b = reg->changed_ff_banks.items[k];
         if (reg->pub_ff_cnt[b] > 0)
            any |= publish_pub_slice(m, reg, reg->pub_ff_off[b],
                                     reg->pub_ff_cnt[b]);
      }
      for (unsigned k = 0; k < reg->changed_ins.count; k++) {
         const uint32_t ii = reg->changed_ins.items[k];
         if (reg->pub_in_cnt[ii] > 0)
            any |= publish_pub_slice(m, reg, reg->pub_in_off[ii],
                                     reg->pub_in_cnt[ii]);
      }
      for (unsigned k = 0; k < reg->changed_mems.count; k++) {
         const uint32_t mi = reg->changed_mems.items[k];
         if (reg->pub_mem_cnt[mi] > 0)
            any |= publish_pub_slice(m, reg, reg->pub_mem_off[mi],
                                     reg->pub_mem_cnt[mi]);
      }
      if (unlikely(reg->pub_always_cnt > 0))
         any |= publish_pub_slice(m, reg, reg->pub_always_off,
                                  reg->pub_always_cnt);

      clear_change_trackers(reg);
      return any;
   }

   const uint32_t nent = d->hdr->n_outputs + d->hdr->n_mats;
   if (reg->pub_sh_ok != NULL)
      memset(reg->pub_sh_ok, 0, MAX(1u, (nent + 63u) / 64u) * sizeof(uint64_t));

   for (uint32_t i = 0; i < d->hdr->n_outputs; i++)
      any |= publish_one_output(m, reg, i);

   for (uint32_t i = 0; i < d->hdr->n_mats; i++)
      any |= publish_one_mat(m, reg, i, true);

   clear_wdirty(reg);
   clear_change_trackers(reg);
   return any;
}

////////////////////////////////////////////////////////////////////////////////
// Nets fed straight to the waveform

typedef struct {
   core_rt_region_t *reg;
   uint32_t          mat;
} core_direct_t;

// Write the value of a net into its kernel signal without an event: the
// signal is about to be read by something which cannot see the engine
static void sync_ab_silent(rt_signal_t *sig, int32_t sig_off,
                           const uint64_t *a, const uint64_t *b,
                           uint32_t width, uint32_t nwords, bool two_state)
{
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63u) / 64u;
      const bool is4 = (sig->shared.flags & SIG_F_PACKED4) != 0;
      uint64_t *eff_a = (uint64_t *)sig->shared.data;
      uint64_t *eff_b = is4 ? eff_a + sig_nw : NULL;
      uint64_t *last_a = (uint64_t *)(sig->shared.data + sig->shared.size);
      uint64_t *last_b = is4 ? last_a + sig_nw : NULL;

      for (uint32_t k = 0; k < width; k++) {
         const uint32_t src_bit = width - 1u - k;
         const uint32_t sig_bit = sig_w - 1u - ((uint32_t)sig_off + k);
         const uint64_t av = (a[src_bit / 64u] >> (src_bit & 63u)) & 1u;
         const uint64_t bv = two_state ? 0
            : ((b[src_bit / 64u] >> (src_bit & 63u)) & 1u);
         const uint64_t bit = UINT64_C(1) << (sig_bit & 63u);
         const uint32_t widx = sig_bit / 64u;
         eff_a[widx] = (eff_a[widx] & ~bit) | (av ? bit : 0);
         last_a[widx] = (last_a[widx] & ~bit) | (av ? bit : 0);
         if (eff_b != NULL) {
            eff_b[widx] = (eff_b[widx] & ~bit) | (bv ? bit : 0);
            last_b[widx] = (last_b[widx] & ~bit) | (bv ? bit : 0);
         }
      }
      return;
   }

   const bool is_std = (sig->shared.flags & SIG_F_STD_LOGIC) != 0;
   uint8_t sbuf[256];
   uint8_t *bytes = width <= sizeof(sbuf) ? sbuf : xmalloc(width);
   encode_ab_to_bytes(a, b, width, nwords, two_state, is_std, false, bytes);
   memcpy(sig->shared.data + sig_off, bytes, width);
   memcpy(sig->shared.data + sig->shared.size + sig_off, bytes, width);
   if (bytes != sbuf)
      free(bytes);
}

void rt_svcore_wdirect_leave(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);

   // Something other than the dump uses the signal.  The net goes back to
   // the kernel for good, with the value of the engine written to the
   // signal before the user looks at it
   sig->shared.flags &= ~(SIG_F_ISLAND | SIG_F_WDIRECT);

   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->direct_map == NULL)
      return;

   core_direct_t *ent = hash_get(mgr->direct_map, sig);
   if (ent == NULL)
      return;

   hash_delete(mgr->direct_map, sig);

   core_rt_region_t *reg = ent->reg;
   const uint32_t i = ent->mat;
   const core_desc_mat_t *dm = &(reg->d.mats[i]);
   const bool ts = reg->two_state_mode
      || (dm->flags & CORE_MAT_TWO_STATE) != 0;

   reg->mat_direct[i] = NULL;

   sync_ab_silent(sig, reg->mat_sigs[i].offset, reg->state_a + dm->slot,
                  reg->state_b + dm->slot, dm->width, dm->nwords, ts);

   // The kernel signal now equals the engine and the shadow says so: only
   // a real change of the engine publishes again, so a value a client puts
   // into the signal next stays until then, as when the net was never direct
   const uint32_t e = reg->d.hdr->n_outputs + i;
   if (reg->pub_sh_ok != NULL) {
      const uint64_t bit = UINT64_C(1) << (e & 63u);
      if (dm->nwords == 1) {
         const uint64_t wm = word_mask(dm->width, 0);
         reg->pub_sh[e].a = reg->state_a[dm->slot] & wm;
         reg->pub_sh[e].b = ts ? 0 : (reg->state_b[dm->slot] & wm);
         reg->pub_sh_ok[e >> 6] |= bit;
      }
      else
         reg->pub_sh_ok[e >> 6] &= ~bit;
   }
   free(ent);
}

void rt_svcore_wave_detach(rt_model_t *m)
{
   // The dump is closed: every net which is still direct goes back to the
   // kernel with its current value
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->direct_map == NULL)
      return;

   A(rt_signal_t *) sigs = AINIT;
   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN; hash_iter(mgr->direct_map, &it, &key, &value); )
      APUSH(sigs, (rt_signal_t *)key);

   for (unsigned i = 0; i < sigs.count; i++)
      rt_svcore_wdirect_leave(m, sigs.items[i]);

   ACLEAR(sigs);
}

////////////////////////////////////////////////////////////////////////////////
// Direct 64-Bit Arena Bridges (svcore <-> svcore and svcore <-> svsim)

static inline bool bridge_sync_sig_shadow_ex(rt_signal_t *sig, uint32_t width,
                                             uint32_t nwords, const uint64_t *a,
                                             const uint64_t *b, bool src_2s,
                                             bool do_write, bool vhdl_src)
{
   if (sig->shared.flags & SIG_F_PACKED) {
      const bool is4 = (sig->shared.flags & SIG_F_PACKED4) != 0;
      uint64_t *dst_a = (uint64_t *)sig->shared.data;
      uint64_t *dst_b = is4 ? dst_a + nwords : NULL;
      bool changed = false;
      for (uint32_t w = 0; w < nwords; w++) {
         const uint64_t wm = word_mask(width, w);
         const uint64_t av = a[w] & wm;
         const uint64_t bv = (src_2s || b == NULL) ? 0 : (b[w] & wm);
         if (dst_a[w] != av) {
            if (do_write)
               dst_a[w] = av;
            changed = true;
         }
         if (dst_b != NULL && dst_b[w] != bv) {
            if (do_write)
               dst_b[w] = bv;
            changed = true;
         }
      }
      return changed;
   }
   const bool is_std = (sig->shared.flags & SIG_F_STD_LOGIC) != 0;
   if (likely(width == 1)) {
      uint8_t nv;
      if (unlikely(is_std)) {
         nv = (src_2s || b == NULL || !(b[0] & 1u))
            ? (uint8_t)(2u + (a[0] & 1u))
            : (uint8_t)(vhdl_src ? (a[0] & 1u) : 1u);
      }
      else {
         nv = (uint8_t)((a[0] & 1u)
            | ((src_2s || b == NULL) ? 0u : ((b[0] & 1u) << 1)));
      }
      if (sig->shared.data[0] == nv)
         return false;
      if (do_write) {
         if (unlikely(is_std && sig->shared.size > 0))
            sig->shared.data[sig->shared.size] = sig->shared.data[0];
         sig->shared.data[0] = nv;
      }
      return true;
   }
   uint8_t stack_buf[256];
   uint8_t *tmp = (width <= sizeof(stack_buf)) ? stack_buf : xmalloc(width);
   encode_ab_to_bytes(a, b, width, nwords, src_2s, is_std,
                      is_std && vhdl_src, tmp);
   const bool changed = (memcmp(sig->shared.data, tmp, width) != 0);
   if (changed && do_write) {
      if (unlikely(is_std && sig->shared.size > 0))
         memcpy(sig->shared.data + sig->shared.size, sig->shared.data,
                sig->shared.size);
      memcpy(sig->shared.data, tmp, width);
   }
   if (tmp != stack_buf)
      free(tmp);
   return changed;
}

static inline void bridge_deliver_to_svcore(rt_model_t *m,
                                            core_bridge_dst_t *dst,
                                            const uint64_t *a,
                                            const uint64_t *b,
                                            bool src_2s)
{
   core_rt_region_t *reg = dst->reg;
   const uint32_t idx = dst->in_idx;
   const core_desc_io_t *io = &(reg->d.inputs[idx]);
   uint64_t *sa = reg->state_a + dst->slot;
   uint64_t *sb = reg->state_b + dst->slot;
   const uint32_t nw = dst->nwords;
   const uint32_t width = dst->width;
   const bool ts = dst->two_state;
   bool changed = false;
   bool b_changed = false;
   bool sva_snap = false;
   uint64_t any_b = 0;
   uint64_t any_u = 0;

   for (uint32_t w = 0; w < nw; w++) {
      const uint64_t wm = word_mask(width, w);
      uint64_t av = a[w] & wm;
      uint64_t bv = (src_2s || b == NULL) ? 0 : (b[w] & wm);
      if (ts) {
         av &= ~bv;
         bv = 0;
      }
      if (sa[w] != av || sb[w] != bv) {
         if (unlikely(!sva_snap && reg->has_svas)) {
            core_sva_snapshot_preponed(m, reg);
            sva_snap = true;
         }
         if (sb[w] != bv)
            b_changed = true;
         sa[w] = av;
         sb[w] = bv;
         changed = true;
         if (unlikely(reg->wdirty_bmap != NULL))
            wdirty_mark_slot(reg, dst->slot + w);
      }
      any_b |= bv;
      any_u |= (~av & bv);
   }

   if (unlikely(reg->is_vhdl && !ts
                && (io->flags & (CORE_IO_SV_SIG | CORE_IO_TWO_STATE
                                 | CORE_IO_SCALAR_INT)) == 0)) {
      if (unlikely(reg->vhdl_in_held != NULL && reg->vhdl_in_held[idx])) {
         reg->vhdl_in_held[idx] = 0;
         vhdl_slot_9s_ext_clear(reg, io->slot, io->nwords);
         if (!vhdl_xbit_tracked(reg, io->x_bit) && reg->n_9s_ext_untracked > 0)
            reg->n_9s_ext_untracked--;
         if (reg->n_9s_ext_units > 0)
            reg->n_9s_ext_units--;
         if (io->x_bit != CORE_NO_SLOT) {
            bool bucket_held = false;
            if (reg->d.hdr->n_inputs > 32u) {
               for (uint32_t j = 0; j < reg->d.hdr->n_inputs; j++) {
                  if (j != idx && reg->d.inputs[j].x_bit == io->x_bit
                      && reg->vhdl_in_held[j]) {
                     bucket_held = true;
                     break;
                  }
               }
            }
            if (!bucket_held)
               reg_9s_ext_clear(reg, io->x_bit);
         }
      }
   }

   if (changed) {
      vhdl_mark_delta_chg_in(reg, idx);
      if (b_changed) {
         update_input_xbit(reg, idx, any_b != 0);
         if (unlikely(reg->is_vhdl && !ts && io->x_bit != CORE_NO_SLOT
                      && reg->n_x_slots > 0
                      && (io->flags & (CORE_IO_SV_SIG | CORE_IO_TWO_STATE
                                       | CORE_IO_SCALAR_INT)) == 0)) {
            const uint32_t bkt = io->x_bit < reg->n_x_slots
               ? io->x_bit : (reg->n_x_slots - 1u);
            if (any_u != 0)
               reg_9s_set(reg, io->x_bit);
            else if (reg->in_x_bucket_cnt[bkt] == 0)
               reg_9s_clear(reg, io->x_bit);
         }
      }
      apply_input_changed(reg, idx, io, sa, sb, true, b_changed, any_b);
      if (unlikely(reg->n_unfired_astars > 0 && !reg->mgr->in_reset))
         reg->in_event_seen[idx] = 1;
      reg->bridge_in_dirty = true;
      mgr_enqueue_dirty(reg);
   }
   else if (unlikely(reg->n_unfired_astars > 0 && !reg->mgr->in_reset
                     && reg->in_astar_off != NULL)) {
      const uint32_t lo = reg->in_astar_off[idx];
      const uint32_t hi = reg->in_astar_off[idx + 1];
      if (lo < hi) {
         reg->in_event_seen[idx] = 1;
         queue_prod_astars(reg, reg->in_astar_pool, lo, hi);
         reg->bridge_in_dirty = true;
         mgr_enqueue_dirty(reg);
      }
   }
   else if (reg->two_state_mode
            && (io->flags & (CORE_IO_CLOCK | CORE_IO_ASYNC_RST)) != 0) {
      if (io->flags & CORE_IO_CLOCK)
         queue_input_clk_doms(reg, idx, io);
      if (io->flags & CORE_IO_ASYNC_RST)
         queue_input_arst_doms(reg, idx, io);
      reg->bridge_in_dirty = true;
      mgr_enqueue_dirty(reg);
   }
}

static bool bridge_deliver_ab(rt_model_t *m, core_bridge_t *br,
                              const uint64_t *a, const uint64_t *b,
                              bool src_2s)
{
   if (unlikely(br->has_vhdl)) {
      bool vhdl_src = false;
      if (br->src_reg != NULL && br->src_reg->is_vhdl) {
         const core_desc_view_t *sd = &(br->src_reg->d);
         if (br->src_entry < sd->hdr->n_outputs)
            vhdl_src = (sd->outputs[br->src_entry].flags & CORE_IO_SV_SIG) == 0;
         else if (br->src_entry - sd->hdr->n_outputs < sd->hdr->n_mats)
            vhdl_src = (sd->mats[br->src_entry - sd->hdr->n_outputs].flags & CORE_MAT_SV_SIG) == 0;
         else
            vhdl_src = true;
      }
      uint64_t sv_a_buf[8];
      uint64_t *sv_a = NULL;
      if (vhdl_src && !src_2s && b != NULL) {
         sv_a = br->nwords <= ARRAY_LEN(sv_a_buf)
            ? sv_a_buf : xmalloc_array(br->nwords, sizeof(uint64_t));
         for (uint32_t w = 0; w < br->nwords; w++)
            sv_a[w] = (a[w] | b[w]) & word_mask(br->width, w);
      }
      const uint64_t *sa_sv = sv_a != NULL ? sv_a : a;
      const bool is_std = (br->sig->shared.flags & SIG_F_STD_LOGIC) != 0;
      const uint64_t *sh_a = is_std ? a : sa_sv;
      if (br->has_svsim_dst) {
         if (!bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                        sh_a, b, src_2s, false, vhdl_src)) {
            if (sv_a != NULL && sv_a != sv_a_buf) free(sv_a);
            return false;
         }
         rt_svsim_mgr_t *svm = *rt_svsim_model_ref(m);
         if (unlikely(!rt_svsim_bridge_write_ab(svm, br->svsim_dst_g, sa_sv, b,
                                                br->width, br->nwords, src_2s))) {
            rt_svcore_bridge_teardown(m, br->sig);
            publish_ab_to_signal_ex(m, br->sig, 0, sa_sv, b, br->width, br->nwords,
                                    src_2s, false, false, false, false);
            if (sv_a != NULL && sv_a != sv_a_buf) free(sv_a);
            return true;
         }
         bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                   sh_a, b, src_2s, true, vhdl_src);
      }
      else if (!bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                          sh_a, b, src_2s, true, vhdl_src)) {
         if (sv_a != NULL && sv_a != sv_a_buf) free(sv_a);
         return false;
      }
      if (unlikely(br->n_port_sigs > 0)) {
         for (uint8_t p = 0; p < br->n_port_sigs; p++)
            bridge_sync_sig_shadow_ex(br->port_sigs[p], br->width, br->nwords,
                                      sh_a, b, src_2s, true, vhdl_src);
      }
      for (uint32_t k = 0; k < br->n_dsts; k++) {
         const bool dst_sv = !br->dsts[k].reg->is_vhdl
            || (br->dsts[k].reg->d.inputs[br->dsts[k].in_idx].flags & CORE_IO_SV_SIG) != 0;
         bridge_deliver_to_svcore(m, &(br->dsts[k]), dst_sv ? sa_sv : a, b, src_2s);
      }
      if (sv_a != NULL && sv_a != sv_a_buf) free(sv_a);
      return true;
   }
   if (br->has_svsim_dst) {
      if (!bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                     a, b, src_2s, false, false))
         return false;
      rt_svsim_mgr_t *svm = *rt_svsim_model_ref(m);
      if (unlikely(!rt_svsim_bridge_write_ab(svm, br->svsim_dst_g, a, b,
                                             br->width, br->nwords, src_2s))) {
         rt_svcore_bridge_teardown(m, br->sig);
         publish_ab_to_signal_ex(m, br->sig, 0, a, b, br->width, br->nwords,
                                 src_2s, false, false, false, false);
         return true;
      }
      bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                a, b, src_2s, true, false);
   }
   else if (!bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                       a, b, src_2s, true, false))
      return false;
   for (uint32_t k = 0; k < br->n_dsts; k++)
      bridge_deliver_to_svcore(m, &(br->dsts[k]), a, b, src_2s);
   return true;
}

static void svcore_queue_vhdl_bridge(rt_svcore_mgr_t *mgr, core_bridge_t *br,
                                     const uint64_t *a, const uint64_t *b,
                                     bool src_2s)
{
   if (br->nwords == 1) {
      const uint64_t wm = word_mask(br->width, 0);
      br->pend_a_inline = a[0] & wm;
      br->pend_b_inline = (src_2s || b == NULL) ? 0 : (b[0] & wm);
   }
   else {
      if (br->pend_a_heap == NULL) {
         br->pend_a_heap = xmalloc_array(br->nwords, sizeof(uint64_t));
         br->pend_b_heap = xmalloc_array(br->nwords, sizeof(uint64_t));
      }
      for (uint32_t w = 0; w < br->nwords; w++) {
         const uint64_t wm = word_mask(br->width, w);
         br->pend_a_heap[w] = a[w] & wm;
         br->pend_b_heap[w] = (src_2s || b == NULL) ? 0 : (b[w] & wm);
      }
   }
   br->pend_src_2s = src_2s;
   if (!br->queued_next_delta) {
      br->queued_next_delta = true;
      APUSH(mgr->pending_vhdl_bridges, br);
      if (br->has_sv_dst)
         mgr->pending_vhdl_bridges_sv_dst++;
   }
}

static void svcore_drain_pending_vhdl_bridges(rt_model_t *m,
                                              rt_svcore_mgr_t *mgr,
                                              svcore_slot_t slot)
{
   if (likely(mgr->pending_vhdl_bridges.count == 0))
      return;
   const unsigned n = mgr->pending_vhdl_bridges.count;
   unsigned keep = 0;
   for (unsigned i = 0; i < n; i++) {
      core_bridge_t *br = mgr->pending_vhdl_bridges.items[i];
      if (!br->queued_next_delta)
         continue;
      if (slot == SVCORE_SLOT_UPDATE && !br->has_sv_dst) {
         mgr->pending_vhdl_bridges.items[keep++] = br;
         continue;
      }
      br->queued_next_delta = false;
      if (br->has_sv_dst && mgr->pending_vhdl_bridges_sv_dst > 0)
         mgr->pending_vhdl_bridges_sv_dst--;
      const uint64_t *pa = br->nwords == 1 ? &br->pend_a_inline : br->pend_a_heap;
      const uint64_t *pb = br->nwords == 1 ? &br->pend_b_inline : br->pend_b_heap;
      if (unlikely(!br->active || br->n_mode_b > 0)) {
         const bool vhdl_src = br->vhdl_sched;
         const bool prev_self = (br->src_reg != NULL && br->src_reg->is_vhdl)
            ? br->src_reg->vhdl_self_pub : false;
         if (br->src_reg != NULL && br->src_reg->is_vhdl)
            br->src_reg->vhdl_self_pub = true;
         rt_signal_t *pub_sig = br->n_port_sigs > 0 ? br->port_sigs[0] : br->sig;
         publish_ab_to_signal_ex(m, pub_sig, 0, pa, pb, br->width, br->nwords,
                                 br->pend_src_2s, vhdl_src, false, false, false);
         if (br->src_reg != NULL && br->src_reg->is_vhdl)
            br->src_reg->vhdl_self_pub = prev_self;
      }
      else {
         (void)bridge_deliver_ab(m, br, pa, pb, br->pend_src_2s);
      }
   }
   mgr->pending_vhdl_bridges.count = keep;
}

static bool svcore_br_seen(core_bridge_t *const *list, unsigned n,
                           const core_bridge_t *br)
{
   for (unsigned i = 0; i < n; i++) {
      if (list[i] == br)
         return true;
   }
   return false;
}

static bool bridge_vhdl_chain_safe(rt_signal_t *const *chain, unsigned n_chain,
                                   uint32_t width,
                                   const core_rt_region_t *src_reg,
                                   const core_bridge_dst_t *dsts, uint32_t n_dsts);

static void svcore_vhdl_bridge_promote_one(rt_model_t *m, core_bridge_t *br)
{
   if (!br->active || br->n_mode_b == 0)
      return;
   if (--br->n_mode_b != 0)
      return;
   {
      rt_signal_t *chain[9];
      unsigned n_chain = 0;
      chain[n_chain++] = br->sig;
      for (uint8_t p = 0; p < br->n_port_sigs && n_chain < ARRAY_LEN(chain); p++)
         chain[n_chain++] = br->port_sigs[p];
      if (!bridge_vhdl_chain_safe(chain, n_chain, br->width, br->src_reg,
                                  br->dsts, br->n_dsts)) {
         rt_svcore_bridge_teardown(m, br->sig);
         return;
      }
   }
   if (br->src_reg != NULL) {
      core_rt_region_t *sreg = br->src_reg;
      if (sreg->pub_sh_ok != NULL)
         sreg->pub_sh_ok[br->src_entry >> 6] &=
            ~(UINT64_C(1) << (br->src_entry & 63u));
      const bool vhdl_src = br->vhdl_sched;
      bridge_sync_sig_shadow_ex(br->sig, br->width, br->nwords,
                                sreg->state_a + br->src_slot,
                                sreg->state_b + br->src_slot,
                                br->src_2s, true, vhdl_src);
      for (uint8_t p = 0; p < br->n_port_sigs; p++)
         bridge_sync_sig_shadow_ex(br->port_sigs[p], br->width, br->nwords,
                                   sreg->state_a + br->src_slot,
                                   sreg->state_b + br->src_slot,
                                   br->src_2s, true, vhdl_src);
   }
   br->sig->shared.flags = (br->sig->shared.flags
                            & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
      | SIG_F_CORE_BRIDGE;
   for (uint8_t p = 0; p < br->n_port_sigs; p++) {
      br->port_sigs[p]->shared.flags = (br->port_sigs[p]->shared.flags
                                        & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
         | SIG_F_CORE_BRIDGE;
   }
}

static void svcore_vhdl_bridge_demote_one(rt_model_t *m, core_bridge_t *br)
{
   if (!br->active)
      return;
   if (br->n_mode_b++ != 0)
      return;
   br->sig->shared.flags &= ~SIG_F_CORE_BRIDGE;
   for (uint8_t p = 0; p < br->n_port_sigs; p++)
      br->port_sigs[p]->shared.flags &= ~SIG_F_CORE_BRIDGE;
   if (br->src_reg != NULL && br->src_reg->pub_sh_ok != NULL)
      br->src_reg->pub_sh_ok[br->src_entry >> 6] &=
         ~(UINT64_C(1) << (br->src_entry & 63u));
   if (br->queued_next_delta) {
      br->queued_next_delta = false;
      if (br->has_sv_dst && br->src_reg != NULL
          && br->src_reg->mgr->pending_vhdl_bridges_sv_dst > 0)
         br->src_reg->mgr->pending_vhdl_bridges_sv_dst--;
      const uint64_t *pa = br->nwords == 1 ? &br->pend_a_inline : br->pend_a_heap;
      const uint64_t *pb = br->nwords == 1 ? &br->pend_b_inline : br->pend_b_heap;
      const bool prev_self = (br->src_reg != NULL && br->src_reg->is_vhdl)
         ? br->src_reg->vhdl_self_pub : false;
      if (br->src_reg != NULL && br->src_reg->is_vhdl)
         br->src_reg->vhdl_self_pub = true;
      rt_signal_t *pub_sig = br->n_port_sigs > 0 ? br->port_sigs[0] : br->sig;
      publish_ab_to_signal_ex(m, pub_sig, 0, pa, pb, br->width, br->nwords,
                              br->pend_src_2s, br->vhdl_sched, true, false,
                              false);
      if (br->src_reg != NULL && br->src_reg->is_vhdl)
         br->src_reg->vhdl_self_pub = prev_self;
   }
   else if (br->src_reg != NULL && br->src_slot != CORE_NO_SLOT
            && !(br->sig->shared.flags & SIG_F_PACKED)
            && br->width > 0 && br->nwords > 0) {
      // Flush the latest live arena value silently into kernel signal data,
      // shadow buffer, and any muted island state so a demoting consumer or
      // producer never reads the stale t_promote value.
      core_rt_region_t *sreg = br->src_reg;
      const uint64_t *sa = sreg->state_a + br->src_slot;
      const uint64_t *sb = br->src_2s ? NULL : (sreg->state_b + br->src_slot);
      const bool vhdl_src = br->vhdl_sched;
      const bool is_std = vhdl_src ? !br->src_2s
         : (br->sig->shared.flags & SIG_F_STD_LOGIC) != 0;
      uint8_t sbuf[256];
      uint8_t *bytes = br->width <= sizeof(sbuf) ? sbuf : xmalloc(br->width);
      encode_ab_to_bytes(sa, sb, br->width, br->nwords, br->src_2s, is_std,
                         vhdl_src, bytes);
      if (br->width <= br->sig->shared.size) {
         if (!rt_island_put_bytes_silent(m, br->sig, bytes, 0, br->width))
            memcpy(br->sig->shared.data, bytes, br->width);
         memcpy(br->sig->shared.data + br->sig->shared.size,
                br->sig->shared.data, br->sig->shared.size);
      }
      for (uint8_t p = 0; p < br->n_port_sigs; p++) {
         rt_signal_t *ps = br->port_sigs[p];
         if (ps->shared.size >= br->width && !(ps->shared.flags & SIG_F_PACKED)) {
            if (!rt_island_put_bytes_silent(m, ps, bytes, 0, br->width))
               memcpy(ps->shared.data, bytes, br->width);
            memcpy(ps->shared.data + ps->shared.size, ps->shared.data,
                   ps->shared.size);
         }
      }
      if (bytes != sbuf)
         free(bytes);
   }
   else if (br->sig->shared.size > 0 && !(br->sig->shared.flags & SIG_F_PACKED)) {
      memcpy(br->sig->shared.data + br->sig->shared.size, br->sig->shared.data,
             br->sig->shared.size);
      for (uint8_t p = 0; p < br->n_port_sigs; p++) {
         rt_signal_t *ps = br->port_sigs[p];
         if (ps->shared.size > 0 && !(ps->shared.flags & SIG_F_PACKED))
            memcpy(ps->shared.data + ps->shared.size, ps->shared.data,
                   ps->shared.size);
      }
   }
}

static void svcore_vhdl_bridges_on_promote(rt_model_t *m, core_rt_region_t *reg)
{
   const core_desc_hdr_t *h = reg->d.hdr;
   if (reg->out_bridge == NULL && reg->mat_bridge == NULL
       && reg->vhdl_in_bridges.count == 0)
      return;
   A(core_bridge_t *) seen = AINIT;
   if (reg->out_bridge != NULL) {
      for (uint32_t i = 0; i < h->n_outputs; i++) {
         core_bridge_t *br = reg->out_bridge[i];
         if (br != NULL && !svcore_br_seen(seen.items, seen.count, br)) {
            APUSH(seen, br);
            svcore_vhdl_bridge_promote_one(m, br);
         }
      }
   }
   if (reg->mat_bridge != NULL) {
      for (uint32_t i = 0; i < h->n_mats; i++) {
         core_bridge_t *br = reg->mat_bridge[i];
         if (br != NULL && !svcore_br_seen(seen.items, seen.count, br)) {
            APUSH(seen, br);
            svcore_vhdl_bridge_promote_one(m, br);
         }
      }
   }
   for (unsigned i = 0; i < reg->vhdl_in_bridges.count; i++) {
      core_bridge_t *br = reg->vhdl_in_bridges.items[i];
      if (br != NULL && !svcore_br_seen(seen.items, seen.count, br)) {
         APUSH(seen, br);
         svcore_vhdl_bridge_promote_one(m, br);
      }
   }
   ACLEAR(seen);
}

static void svcore_vhdl_bridges_on_demote(rt_model_t *m, core_rt_region_t *reg)
{
   const core_desc_hdr_t *h = reg->d.hdr;
   if (reg->out_bridge == NULL && reg->mat_bridge == NULL
       && reg->vhdl_in_bridges.count == 0)
      return;
   A(core_bridge_t *) seen = AINIT;
   if (reg->out_bridge != NULL) {
      for (uint32_t i = 0; i < h->n_outputs; i++) {
         core_bridge_t *br = reg->out_bridge[i];
         if (br != NULL && !svcore_br_seen(seen.items, seen.count, br)) {
            APUSH(seen, br);
            svcore_vhdl_bridge_demote_one(m, br);
         }
      }
   }
   if (reg->mat_bridge != NULL) {
      for (uint32_t i = 0; i < h->n_mats; i++) {
         core_bridge_t *br = reg->mat_bridge[i];
         if (br != NULL && !svcore_br_seen(seen.items, seen.count, br)) {
            APUSH(seen, br);
            svcore_vhdl_bridge_demote_one(m, br);
         }
      }
   }
   for (unsigned i = 0; i < reg->vhdl_in_bridges.count; i++) {
      core_bridge_t *br = reg->vhdl_in_bridges.items[i];
      if (br != NULL && !svcore_br_seen(seen.items, seen.count, br)) {
         APUSH(seen, br);
         svcore_vhdl_bridge_demote_one(m, br);
      }
   }
   ACLEAR(seen);
}

bool rt_svcore_bridge_write_ab(rt_model_t *m, rt_signal_t *sig,
                               uint32_t width, uint32_t nwords,
                               const uint64_t *a, const uint64_t *b,
                               bool src_2s)
{
   if (m == NULL || sig == NULL)
      return false;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->bridge_map == NULL)
      return false;
   core_bridge_t *br = hash_get(mgr->bridge_map, sig);
   if (br == NULL || !br->active || br->src_reg != NULL
       || br->width != width || br->nwords != nwords)
      return false;
   const bool changed = bridge_sync_sig_shadow_ex(sig, width, nwords,
                                                  a, b, src_2s, true, false);
   if (!changed)
      return true;
   for (uint32_t k = 0; k < br->n_dsts; k++) {
      core_bridge_dst_t *dst = &(br->dsts[k]);
      core_rt_region_t *dreg = dst->reg;
      if (unlikely(dreg->in_trig_q || dreg->n_triggered_clks > 0
                   || dreg->triggered_arst_x.count > 0)) {
         if (!dreg->in_dirty[dst->in_idx]) {
            dreg->in_dirty[dst->in_idx] = 1;
            APUSH(dreg->dirty_ins, dst->in_idx);
         }
         if (unlikely(dreg->n_unfired_astars > 0 && !dreg->mgr->in_reset))
            dreg->in_event_seen[dst->in_idx] = 1;
         mgr_enqueue_dirty(dreg);
      }
      else
         bridge_deliver_to_svcore(m, dst, a, b, src_2s);
   }
   return true;
}

void rt_svcore_bridge_teardown(rt_model_t *m, rt_signal_t *sig)
{
   if (sig == NULL)
      return;
   sig->shared.flags &= ~SIG_F_CORE_BRIDGE;
   if (m == NULL)
      return;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->bridge_map == NULL)
      return;
   core_bridge_t *br = hash_get(mgr->bridge_map, sig);
   if (br == NULL || !br->active)
      return;
   const bool was_queued = br->queued_next_delta;
   br->active = false;
   if (was_queued) {
      br->queued_next_delta = false;
      if (br->has_sv_dst && mgr->pending_vhdl_bridges_sv_dst > 0)
         mgr->pending_vhdl_bridges_sv_dst--;
   }
   br->sig->shared.flags &= ~SIG_F_CORE_BRIDGE;
   hash_delete(mgr->bridge_map, br->sig);
   for (uint8_t p = 0; p < br->n_port_sigs; p++) {
      rt_signal_t *ps = br->port_sigs[p];
      ps->shared.flags &= ~SIG_F_CORE_BRIDGE;
      hash_delete(mgr->bridge_map, ps);
      if (ps->shared.size > 0 && !(ps->shared.flags & SIG_F_PACKED))
         memcpy(ps->shared.data + ps->shared.size, ps->shared.data,
                ps->shared.size);
   }
   hash_delete(mgr->bridge_map, sig);

   if (br->src_reg != NULL) {
      core_rt_region_t *reg = br->src_reg;
      const uint32_t no = reg->d.hdr->n_outputs;
      if (br->src_entry < no) {
         if (reg->out_bridge != NULL && reg->out_bridge[br->src_entry] == br)
            reg->out_bridge[br->src_entry] = NULL;
      }
      else {
         const uint32_t mi = br->src_entry - no;
         if (reg->mat_bridge != NULL && reg->mat_bridge[mi] == br)
            reg->mat_bridge[mi] = NULL;
      }
      if (reg->mat_bridge != NULL) {
         for (uint32_t mi = 0; mi < reg->d.hdr->n_mats; mi++) {
            if (reg->mat_bridge[mi] == br)
               reg->mat_bridge[mi] = NULL;
         }
      }
      if (reg->pub_sh_ok != NULL)
         reg->pub_sh_ok[br->src_entry >> 6] &=
            ~(UINT64_C(1) << (br->src_entry & 63u));
   }
   if (was_queued) {
      const uint64_t *pa = br->nwords == 1 ? &br->pend_a_inline : br->pend_a_heap;
      const uint64_t *pb = br->nwords == 1 ? &br->pend_b_inline : br->pend_b_heap;
      const bool prev_self = (br->src_reg != NULL && br->src_reg->is_vhdl)
         ? br->src_reg->vhdl_self_pub : false;
      if (br->src_reg != NULL && br->src_reg->is_vhdl)
         br->src_reg->vhdl_self_pub = true;
      rt_signal_t *pub_sig = br->n_port_sigs > 0 ? br->port_sigs[0] : br->sig;
      publish_ab_to_signal_ex(m, pub_sig, 0, pa, pb, br->width, br->nwords,
                              br->pend_src_2s, br->vhdl_sched, true, false,
                              false);
      if (br->src_reg != NULL && br->src_reg->is_vhdl)
         br->src_reg->vhdl_self_pub = prev_self;
   }
   else if (sig->shared.size > 0 && !(sig->shared.flags & SIG_F_PACKED)) {
      memcpy(sig->shared.data + sig->shared.size, sig->shared.data,
             sig->shared.size);
   }
}

static void svcore_teardown_all_bridges(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL || mgr->bridge_map == NULL)
      return;
   for (unsigned i = 0; i < mgr->bridges.count; i++) {
      core_bridge_t *br = mgr->bridges.items[i];
      if (br->active)
         rt_svcore_bridge_teardown(m, br->sig);
   }
}

static void svcore_free_bridges(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL)
      return;
   svcore_teardown_all_bridges(m, mgr);
   for (unsigned i = 0; i < mgr->bridges.count; i++) {
      core_bridge_t *br = mgr->bridges.items[i];
      free(br->pend_a_heap);
      free(br->pend_b_heap);
      free(br->port_sigs);
      free(br->dsts);
      free(br);
   }
   ACLEAR(mgr->bridges);
   mgr->pending_vhdl_bridges.count = 0;
   mgr->pending_vhdl_bridges_sv_dst = 0;
   svcore_vhdl_bridges_ready = false;
   if (mgr->bridge_map != NULL) {
      hash_free(mgr->bridge_map);
      mgr->bridge_map = NULL;
   }
   for (unsigned r = 0; r < mgr->regions.count; r++) {
      core_rt_region_t *reg = mgr->regions.items[r];
      if (reg->out_bridge != NULL)
         memset(reg->out_bridge, 0,
                MAX(1u, reg->d.hdr->n_outputs) * sizeof(core_bridge_t *));
      if (reg->mat_bridge != NULL)
         memset(reg->mat_bridge, 0,
                MAX(1u, reg->d.hdr->n_mats) * sizeof(core_bridge_t *));
      reg->vhdl_in_bridges.count = 0;
      reg->bridge_in_dirty = false;
   }
   mgr->bridges_built = false;
   mgr->st_bridges_cc = 0;
   mgr->st_bridges_cs = 0;
   mgr->st_bridges_sc = 0;
   mgr->st_bridges_vhdl = 0;
}

typedef struct {
   bool                 poisoned;
   A(core_bridge_dst_t) dsts;
} bridge_in_list_t;

static inline bool bridge_sig_safe(const rt_signal_t *sig, uint32_t width,
                                   bool allow_svsim)
{
   if (sig == NULL)
      return false;
   uint32_t bad = SIG_F_WDIRECT | SIG_F_VPI_HELD
      | SIG_F_VPI_PUT | SIG_F_OBSERVED | SIG_F_POLL_WATCHED
      | SIG_F_STD_LOGIC | SIG_F_NB_DEFERQ | SIG_F_VHDL_CORE
      | SIG_F_CORE_BRIDGE | SIG_F_PACKED_DRIVEN | SIG_F_CACHE_EVENT
      | SIG_F_EXT_NONCORE;
   if (!allow_svsim)
      bad |= SIG_F_ISLAND;
   else if (!rt_svsim_owns(sig))
      return false;
   if (sig->shared.flags & bad)
      return false;
   const uint32_t sig_w = (sig->shared.flags & SIG_F_PACKED)
      ? sig->bit_width : sig->shared.size;
   if (sig_w != width)
      return false;
   return rt_model_sig_only_sv_inline_watchers(sig);
}

typedef struct {
   rt_svcore_mgr_t *mgr;
   rt_svsim_mgr_t  *svm;
   hash_t          *in_map;
   hash_t          *prod_cnt;
} svsim_br_ctx_t;

static void svsim_bridge_cb(rt_signal_t *sig, uint32_t g, uint32_t width,
                            uint32_t nwords, bool two_state, void *arg)
{
   svsim_br_ctx_t *ctx = arg;
   rt_svcore_mgr_t *mgr = ctx->mgr;
   if (hash_get(mgr->bridge_map, sig) != NULL)
      return;
   if ((uintptr_t)hash_get(ctx->prod_cnt, sig) > 0)
      return;
   bridge_in_list_t *il = hash_get(ctx->in_map, sig);
   if (il == NULL || il->poisoned || il->dsts.count == 0)
      return;
   if (!bridge_sig_safe(sig, width, true))
      return;
   uint32_t chk_g = SVSIM_NONE;
   if (!rt_svsim_bridge_lookup(ctx->svm, sig, 0, width, false, &chk_g)
       || chk_g != g)
      return;
   for (unsigned k = 0; k < il->dsts.count; k++) {
      if (il->dsts.items[k].width != width)
         return;
   }
   core_bridge_t *br = xcalloc(sizeof(core_bridge_t));
   br->sig     = sig;
   br->src_reg = NULL;
   br->width   = width;
   br->nwords  = nwords;
   br->src_2s  = two_state;
   br->active  = true;
   br->n_dsts  = il->dsts.count;
   br->dsts    = xmalloc_array(br->n_dsts, sizeof(core_bridge_dst_t));
   memcpy(br->dsts, il->dsts.items, br->n_dsts * sizeof(core_bridge_dst_t));
   bool has_vhdl = (br->src_reg != NULL && br->src_reg->is_vhdl);
   for (uint32_t k = 0; !has_vhdl && k < br->n_dsts; k++)
      has_vhdl = br->dsts[k].reg->is_vhdl;
   br->has_vhdl = has_vhdl;
   hash_put(mgr->bridge_map, sig, br);
   APUSH(mgr->bridges, br);
   sig->shared.flags = (sig->shared.flags
                        & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
      | SIG_F_CORE_BRIDGE;
   mgr->st_bridges_sc++;
}

static bool bridge_vhdl_chain_safe(rt_signal_t *const *chain, unsigned n_chain,
                                   uint32_t width,
                                   const core_rt_region_t *src_reg,
                                   const core_bridge_dst_t *dsts, uint32_t n_dsts)
{
   if (n_chain == 0 || chain[0] == NULL || n_dsts == 0)
      return false;
   rt_signal_t *dst_sig = chain[n_chain - 1];
   const uint32_t sig_w = (dst_sig->shared.flags & SIG_F_PACKED)
      ? dst_sig->bit_width : dst_sig->shared.size;
   if (sig_w != width)
      return false;
   const uint8_t *src_mute = (src_reg != NULL && src_reg->is_vhdl)
      ? &src_reg->vhdl_muted : NULL;
   const uint8_t *dm_s[16];
   const uint8_t **dm = dm_s;
   if (n_dsts > ARRAY_LEN(dm_s))
      dm = xmalloc_array(n_dsts, sizeof(const uint8_t *));
   for (uint32_t k = 0; k < n_dsts; k++)
      dm[k] = dsts[k].reg->is_vhdl ? &dsts[k].reg->vhdl_muted : NULL;
   const bool ok = rt_model_sig_vhdl_port_bridge_safe(chain, n_chain, src_mute,
                                                      dm, n_dsts, n_dsts);
   if (dm != dm_s)
      free(dm);
   return ok;
}

#define BRIDGE_MAX_PORT_HOPS 8

static unsigned bridge_resolve_port_chain(hash_t *in_map, rt_signal_t *src_sig,
                                          rt_signal_t **chain_out)
{
   unsigned n = 0;
   rt_signal_t *cur = src_sig;
   chain_out[n++] = cur;
   if (hash_get(in_map, cur) != NULL)
      return n;
   while (n < BRIDGE_MAX_PORT_HOPS) {
      rt_signal_t *nxt = rt_model_sig_port_next_out(cur);
      if (nxt == NULL)
         break;
      chain_out[n++] = nxt;
      if (hash_get(in_map, nxt) != NULL)
         return n;
      cur = nxt;
   }
   return n;
}

static void bridge_register_vhdl_in(core_bridge_t *br)
{
   for (uint32_t k = 0; k < br->n_dsts; k++) {
      core_rt_region_t *dreg = br->dsts[k].reg;
      if (!svcore_br_seen(dreg->vhdl_in_bridges.items,
                          dreg->vhdl_in_bridges.count, br))
         APUSH(dreg->vhdl_in_bridges, br);
   }
}

static void svcore_build_bridges(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr->bridges_built || mgr->in_reset || mgr->wave_attached || m == NULL
       || !model_procs_started(m))
      return;
   mgr->bridges_built = true;

   const char *nb = getenv("NVC_SVCORE_NO_BRIDGE");
   if (nb != NULL && *nb != '\0' && atoi(nb) > 0)
      return;

   rt_svsim_mgr_t *svm = *rt_svsim_model_ref(m);
   if (mgr->regions.count < 2 && svm == NULL)
      return;

   if (mgr->bridge_map == NULL)
      mgr->bridge_map = hash_new(64);

   hash_t *in_map = hash_new(64);
   hash_t *prod_cnt = hash_new(64);
   hash_t *prod_owner = hash_new(64);
   A(bridge_in_list_t *) in_lists = AINIT;

   for (unsigned r = 0; r < mgr->regions.count; r++) {
      core_rt_region_t *reg = mgr->regions.items[r];
      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;
      const bool is_vhdl = (h->flags & CORE_REG_VHDL) != 0;
      const bool vhdl_in_ok = !is_vhdl
         || (((h->flags & CORE_REG_VHDL_PROMOTABLE) != 0)
             && !reg->vhdl_ext_observed);
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         rt_signal_t *sig = reg->in_sigs[i].sig;
         if (sig == NULL)
            continue;
         bridge_in_list_t *il = hash_get(in_map, sig);
         if (il == NULL) {
            il = xcalloc(sizeof(bridge_in_list_t));
            hash_put(in_map, sig, il);
            APUSH(in_lists, il);
         }
         const core_desc_io_t *io = &(d->inputs[i]);
         const uint32_t sig_w = (sig->shared.flags & SIG_F_PACKED)
            ? sig->bit_width : sig->shared.size;
         if (!vhdl_in_ok || io->slot == CORE_NO_SLOT
             || reg->in_sigs[i].offset != 0
             || io->width != sig_w
             || (io->flags & (CORE_IO_SCALAR_INT | CORE_IO_WRITABLE))) {
            il->poisoned = true;
            continue;
         }
         const core_bridge_dst_t dst = {
            .reg       = reg,
            .in_idx    = i,
            .slot      = io->slot,
            .nwords    = io->nwords,
            .width     = io->width,
            .two_state = reg->two_state_mode
               || (io->flags & CORE_IO_TWO_STATE) != 0,
         };
         APUSH(il->dsts, dst);
      }
      for (uint32_t i = 0; i < h->n_outputs; i++) {
         rt_signal_t *sig = reg->out_sigs[i].sig;
         if (sig == NULL)
            continue;
         void *prev = hash_get(prod_owner, sig);
         if (prev == NULL) {
            hash_put(prod_owner, sig, reg);
            hash_put(prod_cnt, sig, (void *)(uintptr_t)1u);
         }
         else if (prev != reg) {
            hash_put(prod_cnt, sig, (void *)(uintptr_t)2u);
         }
      }
      for (uint32_t i = 0; i < h->n_mats; i++) {
         const core_desc_mat_t *dm = &(d->mats[i]);
         rt_signal_t *sig = reg->mat_sigs[i].sig;
         if (sig == NULL || reg->mat_is_alias[i])
            continue;
         if (dm->prod_kind == CORE_PROD_INPUT
             && dm->prod_idx < h->n_inputs
             && sig == reg->in_sigs[dm->prod_idx].sig
             && reg->mat_sigs[i].offset == reg->in_sigs[dm->prod_idx].offset)
            continue;
         void *prev = hash_get(prod_owner, sig);
         if (prev == NULL) {
            hash_put(prod_owner, sig, reg);
            hash_put(prod_cnt, sig, (void *)(uintptr_t)1u);
         }
         else if (prev != reg) {
            hash_put(prod_cnt, sig, (void *)(uintptr_t)2u);
         }
      }
   }

   for (unsigned r = 0; r < mgr->regions.count; r++) {
      core_rt_region_t *reg = mgr->regions.items[r];
      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;
      const bool src_is_vhdl = (h->flags & CORE_REG_VHDL) != 0;
      if (src_is_vhdl
          && (((h->flags & CORE_REG_VHDL_PROMOTABLE) == 0)
              || reg->vhdl_ext_observed))
         continue;

      for (uint32_t i = 0; i < h->n_outputs; i++) {
         const core_desc_io_t *io = &(d->outputs[i]);
         rt_signal_t *src_sig = reg->out_sigs[i].sig;
         if (src_sig == NULL || io->slot == CORE_NO_SLOT
             || reg->out_sigs[i].offset != 0
             || (io->flags & (CORE_IO_WRITABLE | CORE_IO_SCALAR_INT)))
            continue;
         if (!src_is_vhdl && (io->flags & CORE_IO_VHDL_SCHED))
            continue;
         if (hash_get(mgr->bridge_map, src_sig) != NULL)
            continue;
         if ((uintptr_t)hash_get(prod_cnt, src_sig) > 1u)
            continue;
         rt_signal_t *chain[BRIDGE_MAX_PORT_HOPS];
         unsigned n_chain = 1;
         chain[0] = src_sig;
         bridge_in_list_t *il = hash_get(in_map, src_sig);
         if (il == NULL && src_is_vhdl) {
            n_chain = bridge_resolve_port_chain(in_map, src_sig, chain);
            il = hash_get(in_map, chain[n_chain - 1]);
         }
         rt_signal_t *sig = chain[n_chain - 1];
         if (sig != src_sig && hash_get(mgr->bridge_map, sig) != NULL)
            continue;
         if (il != NULL && il->poisoned)
            continue;
         uint32_t n_dsts = il != NULL ? il->dsts.count : 0;
         bool self_loop = false;
         bool has_vhdl = src_is_vhdl;
         bool has_sv_dst = false;
         for (uint32_t k = 0; k < n_dsts; k++) {
            if (il->dsts.items[k].reg == reg
                || il->dsts.items[k].width != io->width) {
               self_loop = true;
               break;
            }
            if (il->dsts.items[k].reg->is_vhdl)
               has_vhdl = true;
            else
               has_sv_dst = true;
         }
         if (self_loop)
            continue;
         const bool vhdl_path = has_vhdl || n_chain > 1
            || (sig->shared.flags & (SIG_F_VHDL_CORE | SIG_F_STD_LOGIC)) != 0;
         uint32_t svsim_g = SVSIM_NONE;
         bool has_svsim = false;
         if (vhdl_path) {
            if (n_dsts == 0)
               continue;
            if (!bridge_vhdl_chain_safe(chain, n_chain, io->width, reg,
                                        il->dsts.items, n_dsts))
               continue;
         }
         else {
            if (!bridge_sig_safe(sig, io->width, false))
               continue;
            has_svsim = (svm != NULL)
               && rt_svsim_bridge_lookup(svm, sig, 0, io->width, true, &svsim_g);
            if (n_dsts == 0 && !has_svsim)
               continue;
            const bool needs_svsim = (sig->shared.flags & SIG_F_SVSIM) != 0
               || rt_model_sig_has_svsim_watch(sig)
               || (svm != NULL && rt_svsim_sig_has_any_net(svm, sig));
            if (needs_svsim && !has_svsim)
               continue;
         }

         core_bridge_t *br = xcalloc(sizeof(core_bridge_t));
         br->sig           = sig;
         br->src_reg       = reg;
         br->src_entry     = i;
         br->src_slot      = io->slot;
         br->width         = io->width;
         br->nwords        = io->nwords;
         br->src_2s        = reg->two_state_mode
            || (io->flags & CORE_IO_TWO_STATE) != 0;
         br->has_svsim_dst = has_svsim;
         br->svsim_dst_g   = svsim_g;
         br->active        = true;
         br->has_vhdl      = vhdl_path;
         br->vhdl_sched    = (io->flags & CORE_IO_VHDL_SCHED) != 0;
         br->has_sv_dst    = has_sv_dst;
         br->n_dsts        = n_dsts;
         if (n_dsts > 0) {
            br->dsts = xmalloc_array(n_dsts, sizeof(core_bridge_dst_t));
            memcpy(br->dsts, il->dsts.items,
                   n_dsts * sizeof(core_bridge_dst_t));
         }
         if (n_chain > 1) {
            br->n_port_sigs = (uint8_t)(n_chain - 1u);
            br->port_sigs = xmalloc_array(br->n_port_sigs, sizeof(rt_signal_t *));
            for (unsigned p = 0; p + 1u < n_chain; p++) {
               br->port_sigs[p] = chain[p];
               hash_put(mgr->bridge_map, chain[p], br);
            }
         }
         uint32_t nb = (reg->is_vhdl && reg->vhdl_mode == VHDL_MODE_B) ? 1u : 0u;
         if (vhdl_path) {
            A(core_rt_region_t *) seen_r = AINIT;
            for (uint32_t k = 0; k < n_dsts; k++) {
               core_rt_region_t *dr = br->dsts[k].reg;
               if (!dr->is_vhdl || dr->vhdl_mode != VHDL_MODE_B)
                  continue;
               bool dup = false;
               for (unsigned s = 0; s < seen_r.count; s++) {
                  if (seen_r.items[s] == dr) { dup = true; break; }
               }
               if (!dup) {
                  APUSH(seen_r, dr);
                  nb++;
               }
            }
            ACLEAR(seen_r);
            bridge_register_vhdl_in(br);
         }
         br->n_mode_b = nb;
         hash_put(mgr->bridge_map, sig, br);
         APUSH(mgr->bridges, br);
         if (reg->out_bridge == NULL)
            reg->out_bridge = xcalloc_array(MAX(1u, h->n_outputs),
                                            sizeof(core_bridge_t *));
         reg->out_bridge[i] = br;
         // Also attach the same bridge to any mat entry in this region that
         // mirrors src_sig so publish_one_mat uses the bridge.
         for (uint32_t mi = 0; mi < h->n_mats; mi++) {
            if (reg->mat_sigs[mi].sig == src_sig && reg->mat_sigs[mi].offset == 0
                && !reg->mat_is_alias[mi]
                && d->mats[mi].width == io->width
                && d->mats[mi].slot == io->slot) {
               if (reg->mat_bridge == NULL)
                  reg->mat_bridge = xcalloc_array(MAX(1u, h->n_mats),
                                                  sizeof(core_bridge_t *));
               reg->mat_bridge[mi] = br;
            }
         }
         if (nb == 0) {
            sig->shared.flags = (sig->shared.flags
                                 & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
               | SIG_F_CORE_BRIDGE;
            for (uint8_t p = 0; p < br->n_port_sigs; p++) {
               br->port_sigs[p]->shared.flags = (br->port_sigs[p]->shared.flags
                                                 & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
                  | SIG_F_CORE_BRIDGE;
            }
         }
         if (vhdl_path)  mgr->st_bridges_vhdl++;
         if (n_dsts > 0) mgr->st_bridges_cc++;
         if (has_svsim)  mgr->st_bridges_cs++;
      }

      for (uint32_t i = 0; i < h->n_mats; i++) {
         const core_desc_mat_t *dm = &(d->mats[i]);
         rt_signal_t *src_sig = reg->mat_sigs[i].sig;
         if (src_sig == NULL || dm->slot == CORE_NO_SLOT
             || reg->mat_sigs[i].offset != 0
             || reg->mat_is_alias[i]
             || (reg->mat_direct != NULL && reg->mat_direct[i] != NULL)
             || (dm->flags & (CORE_MAT_WRITABLE | CORE_MAT_IS_MEM
                              | CORE_MAT_SCALARISED | CORE_MAT_SCALAR_INT)))
            continue;
         if (dm->prod_kind == CORE_PROD_INPUT
             && dm->prod_idx < h->n_inputs
             && src_sig == reg->in_sigs[dm->prod_idx].sig
             && reg->mat_sigs[i].offset == reg->in_sigs[dm->prod_idx].offset)
            continue;
         if (hash_get(mgr->bridge_map, src_sig) != NULL)
            continue;
         if ((uintptr_t)hash_get(prod_cnt, src_sig) > 1u)
            continue;
         rt_signal_t *chain[BRIDGE_MAX_PORT_HOPS];
         unsigned n_chain = 1;
         chain[0] = src_sig;
         bridge_in_list_t *il = hash_get(in_map, src_sig);
         if (il == NULL && src_is_vhdl) {
            n_chain = bridge_resolve_port_chain(in_map, src_sig, chain);
            il = hash_get(in_map, chain[n_chain - 1]);
         }
         rt_signal_t *sig = chain[n_chain - 1];
         if (sig != src_sig && hash_get(mgr->bridge_map, sig) != NULL)
            continue;
         if (il != NULL && il->poisoned)
            continue;
         uint32_t n_dsts = il != NULL ? il->dsts.count : 0;
         bool self_loop = false;
         bool has_vhdl = src_is_vhdl;
         bool has_sv_dst = false;
         for (uint32_t k = 0; k < n_dsts; k++) {
            if (il->dsts.items[k].reg == reg
                || il->dsts.items[k].width != dm->width) {
               self_loop = true;
               break;
            }
            if (il->dsts.items[k].reg->is_vhdl)
               has_vhdl = true;
            else
               has_sv_dst = true;
         }
         if (self_loop)
            continue;
         const bool vhdl_path = has_vhdl || n_chain > 1
            || (sig->shared.flags & (SIG_F_VHDL_CORE | SIG_F_STD_LOGIC)) != 0;
         uint32_t svsim_g = SVSIM_NONE;
         bool has_svsim = false;
         if (vhdl_path) {
            if (n_dsts == 0)
               continue;
            if (!bridge_vhdl_chain_safe(chain, n_chain, dm->width, reg,
                                        il->dsts.items, n_dsts))
               continue;
         }
         else {
            if (!bridge_sig_safe(sig, dm->width, false))
               continue;
            has_svsim = (svm != NULL)
               && rt_svsim_bridge_lookup(svm, sig, 0, dm->width, true, &svsim_g);
            if (n_dsts == 0 && !has_svsim)
               continue;
            const bool needs_svsim = (sig->shared.flags & SIG_F_SVSIM) != 0
               || rt_model_sig_has_svsim_watch(sig)
               || (svm != NULL && rt_svsim_sig_has_any_net(svm, sig));
            if (needs_svsim && !has_svsim)
               continue;
         }

         core_bridge_t *br = xcalloc(sizeof(core_bridge_t));
         br->sig           = sig;
         br->src_reg       = reg;
         br->src_entry     = h->n_outputs + i;
         br->src_slot      = dm->slot;
         br->width         = dm->width;
         br->nwords        = dm->nwords;
         br->src_2s        = reg->two_state_mode
            || (dm->flags & CORE_MAT_TWO_STATE) != 0;
         br->has_svsim_dst = has_svsim;
         br->svsim_dst_g   = svsim_g;
         br->active        = true;
         br->has_vhdl      = vhdl_path;
         br->vhdl_sched    = src_is_vhdl && (dm->flags & CORE_MAT_SV_SIG) == 0;
         br->has_sv_dst    = has_sv_dst;
         br->n_dsts        = n_dsts;
         if (n_dsts > 0) {
            br->dsts = xmalloc_array(n_dsts, sizeof(core_bridge_dst_t));
            memcpy(br->dsts, il->dsts.items,
                   n_dsts * sizeof(core_bridge_dst_t));
         }
         if (n_chain > 1) {
            br->n_port_sigs = (uint8_t)(n_chain - 1u);
            br->port_sigs = xmalloc_array(br->n_port_sigs, sizeof(rt_signal_t *));
            for (unsigned p = 0; p + 1u < n_chain; p++) {
               br->port_sigs[p] = chain[p];
               hash_put(mgr->bridge_map, chain[p], br);
            }
         }
         uint32_t nb = (reg->is_vhdl && reg->vhdl_mode == VHDL_MODE_B) ? 1u : 0u;
         if (vhdl_path) {
            A(core_rt_region_t *) seen_r = AINIT;
            for (uint32_t k = 0; k < n_dsts; k++) {
               core_rt_region_t *dr = br->dsts[k].reg;
               if (!dr->is_vhdl || dr->vhdl_mode != VHDL_MODE_B)
                  continue;
               bool dup = false;
               for (unsigned s = 0; s < seen_r.count; s++) {
                  if (seen_r.items[s] == dr) { dup = true; break; }
               }
               if (!dup) {
                  APUSH(seen_r, dr);
                  nb++;
               }
            }
            ACLEAR(seen_r);
            bridge_register_vhdl_in(br);
         }
         br->n_mode_b = nb;
         hash_put(mgr->bridge_map, sig, br);
         APUSH(mgr->bridges, br);
         if (reg->mat_bridge == NULL)
            reg->mat_bridge = xcalloc_array(MAX(1u, h->n_mats),
                                            sizeof(core_bridge_t *));
         reg->mat_bridge[i] = br;
         if (nb == 0) {
            sig->shared.flags = (sig->shared.flags
                                 & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
               | SIG_F_CORE_BRIDGE;
            for (uint8_t p = 0; p < br->n_port_sigs; p++) {
               br->port_sigs[p]->shared.flags = (br->port_sigs[p]->shared.flags
                                                 & ~(SIG_F_FAST_NOOP | SIG_F_FAST_DIRECT))
                  | SIG_F_CORE_BRIDGE;
            }
         }
         if (vhdl_path)  mgr->st_bridges_vhdl++;
         if (n_dsts > 0) mgr->st_bridges_cc++;
         if (has_svsim)  mgr->st_bridges_cs++;
      }
   }

   if (mgr->st_bridges_vhdl > 0)
      svcore_vhdl_bridges_ready = true;

   if (svm != NULL) {
      svsim_br_ctx_t ctx = {
         .mgr = mgr, .svm = svm, .in_map = in_map, .prod_cnt = prod_cnt
      };
      rt_svsim_bridge_iter(svm, svsim_bridge_cb, &ctx);
   }

   for (unsigned i = 0; i < in_lists.count; i++) {
      ACLEAR(in_lists.items[i]->dsts);
      free(in_lists.items[i]);
   }
   ACLEAR(in_lists);
   hash_free(in_map);
   hash_free(prod_cnt);
   hash_free(prod_owner);

   if (unlikely(mgr->trace)
       && (mgr->st_bridges_cc || mgr->st_bridges_cs || mgr->st_bridges_sc
           || mgr->st_bridges_vhdl))
      printf("SVCORE-BRIDGE: cc=%u cs=%u sc=%u vhdl=%u\n",
             mgr->st_bridges_cc, mgr->st_bridges_cs, mgr->st_bridges_sc,
             mgr->st_bridges_vhdl);
}

void rt_svcore_wave_attach(rt_model_t *m, wave_dumper_t *wd)
{
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL)
      return;
   mgr->wave_attached = true;
   svcore_teardown_all_bridges(m, mgr);

   // A kernel signal is shared by every net connected to it.  It only goes
   // direct when nothing but the dump reads each of them
   hset_t *shared = hset_new(1024);
   for (unsigned r = 0; r < mgr->regions.count; r++) {
      core_rt_region_t *reg = mgr->regions.items[r];
      const core_desc_view_t *d = &(reg->d);

      for (uint32_t i = 0; i < d->hdr->n_inputs; i++) {
         if (reg->in_sigs[i].sig != NULL)
            hset_insert(shared, reg->in_sigs[i].sig);
      }
      for (uint32_t i = 0; i < d->hdr->n_outputs; i++) {
         if (reg->out_sigs[i].sig != NULL)
            hset_insert(shared, reg->out_sigs[i].sig);
      }
      for (uint32_t i = 0; i < d->hdr->n_passthroughs; i++) {
         if (reg->pt_refs[i].shared != NULL)
            hset_insert(shared, container_of(reg->pt_refs[i].shared,
                                             rt_signal_t, shared));
      }
      for (uint32_t i = 0; i < d->hdr->n_mats; i++) {
         const core_desc_mat_t *dm = &(d->mats[i]);
         if (reg->mat_sigs[i].sig != NULL
             && (!(dm->flags & CORE_MAT_DUMP_ONLY)
                 || (dm->flags & CORE_MAT_WRITABLE)))
            hset_insert(shared, reg->mat_sigs[i].sig);
      }
   }

   for (unsigned r = 0; r < mgr->regions.count; r++) {
      core_rt_region_t *reg = mgr->regions.items[r];
      const core_desc_view_t *d = &(reg->d);
      if (d->hdr->flags & CORE_REG_VHDL)
         continue;

      for (uint32_t i = 0; i < d->hdr->n_mats; i++) {
         const core_desc_mat_t *dm = &(d->mats[i]);
         mgr->st_mats++;
         mgr->st_outs += (i == 0) ? d->hdr->n_outputs : 0;
         mgr->st_dump_only += (dm->flags & CORE_MAT_DUMP_ONLY) != 0;
         if (!(dm->flags & CORE_MAT_DUMP_ONLY))
            continue;
         else if (dm->flags & (CORE_MAT_WRITABLE | CORE_MAT_IS_MEM
                               | CORE_MAT_SCALARISED)) {
            mgr->st_skip[0]++;
            continue;
         }
         else if (reg->mat_is_alias[i] || dm->slot == CORE_NO_SLOT) {
            mgr->st_skip[1]++;
            continue;
         }

         rt_signal_t *sig = reg->mat_sigs[i].sig;
         if (sig == NULL || (sig->shared.flags & SIG_F_ISLAND)
             || hset_contains(shared, sig)) {
            mgr->st_skip[3]++;
            continue;
         }

         if (dm->prod_kind == CORE_PROD_INPUT
             && dm->prod_idx < d->hdr->n_inputs
             && sig == reg->in_sigs[dm->prod_idx].sig) {
            mgr->st_skip[3]++;
            continue;
         }

         const bool ts = reg->two_state_mode
            || (dm->flags & CORE_MAT_TWO_STATE) != 0;

         uint64_t sinit[8], *init_a = sinit, *init_b = sinit + 4;
         if (dm->nwords > 4)
            init_a = xmalloc_array(2 * dm->nwords, sizeof(uint64_t)),
               init_b = init_a + dm->nwords;
         read_signal_to_ab(sig, reg->mat_sigs[i].offset, dm->width,
                           dm->nwords, ts, init_a, init_b);

         wave_direct_t *w = wave_direct_new(wd, sig, reg->mat_sigs[i].offset,
                                            dm->width, reg->state_a + dm->slot,
                                            ts ? NULL : reg->state_b + dm->slot,
                                            init_a, init_b);
         if (init_a != sinit)
            free(init_a);
         if (w == NULL) {
            mgr->st_skip[4]++;
            continue;
         }

         if (reg->mat_direct == NULL)
            reg->mat_direct = xcalloc_array(MAX(1u, d->hdr->n_mats),
                                            sizeof(wave_direct_t *));
         if (mgr->direct_map == NULL)
            mgr->direct_map = hash_new(1024);

         core_direct_t *ent = xmalloc(sizeof(core_direct_t));
         ent->reg = reg;
         ent->mat = i;

         reg->mat_direct[i] = w;
         hash_put(mgr->direct_map, sig, ent);
         sig->shared.flags |= SIG_F_ISLAND | SIG_F_WDIRECT;
         mgr->st_direct++;
      }
   }

   // An alias or constant is fed to the dump with the net it shares.  Count
   // the ones whose net stays on the kernel path
   for (unsigned r = 0; r < mgr->regions.count; r++) {
      core_rt_region_t *reg = mgr->regions.items[r];
      for (uint32_t i = 0; i < reg->d.hdr->n_mats; i++) {
         const core_desc_mat_t *dm = &(reg->d.mats[i]);
         if ((dm->flags & CORE_MAT_DUMP_ONLY)
             && !(dm->flags & (CORE_MAT_WRITABLE | CORE_MAT_IS_MEM
                               | CORE_MAT_SCALARISED))
             && reg->mat_is_alias[i] && dm->slot != CORE_NO_SLOT
             && (mgr->direct_map == NULL
                 || hash_get(mgr->direct_map, reg->mat_sigs[i].sig) == NULL))
            mgr->st_skip[2]++;
      }
   }

   hset_free(shared);
}

////////////////////////////////////////////////////////////////////////////////
// Registration & Lifecycle

static rt_svcore_mgr_t *get_or_create_mgr(rt_model_t *m)
{
   rt_svcore_mgr_t **ref = rt_svcore_model_ref(m);
   if (*ref == NULL) {
      rt_svcore_mgr_t *mgr = xcalloc(sizeof(rt_svcore_mgr_t));
      mgr->model              = m;
      mgr->root_scopes        = hset_new(16);
      mgr->cutout_root_scopes = hset_new(16);
      mgr->shell_scopes       = hset_new(16);
      mgr->region_map         = shash_new(32);
      mgr->mat_map            = shash_new(32);
      svll_mutex_init(&mgr->llvm_q_mtx);
      svll_mutex_init(&mgr->bc_mtx);
      svll_cond_init(&mgr->llvm_q_cv);
      svll_cond_init(&mgr->llvm_idle_cv);

      const char *e4s = getenv("NVC_SV_CORE_4S");
      mgr->force_4s = (e4s != NULL && *e4s != '\0' && atoi(e4s) > 0);
      const char *etr = getenv("NVC_SV_CORE_TRACE");
      mgr->trace = (etr != NULL && *etr != '\0' && atoi(etr) > 0);

      *ref = mgr;
   }
   return *ref;
}

static bool astar_sens_snapshot(const core_rt_region_t *reg, uint32_t s)
{
   // The value at the end of time zero is kept for an input and for a
   // driven net: a later change from it fires the guard
   return reg->astar_in_idx[s] != CORE_NO_SLOT
      || reg->d.astar_sens[s].init_kind == CORE_INIT_NET_X;
}

void *x_svcore_register(const void *desc_blob, size_t size)
{
   rt_model_t *m = get_model();
   rt_svcore_mgr_t *mgr = get_or_create_mgr(m);

   core_rt_region_t *reg = xcalloc(sizeof(core_rt_region_t));
   reg->mgr        = mgr;
   reg->root_scope = get_active_scope(m);
   reg->force_4s   = mgr->force_4s;

   reg->desc_buf = xmalloc(size);
   memcpy(reg->desc_buf, desc_blob, size);

   if (!core_desc_parse(reg->desc_buf, size, &(reg->d)))
      fatal_trace("svcore: corrupt region descriptor (%zu bytes)", size);
   if (reg->d.hdr->bc_comp_bytes == 0u) {
      reg->bc_unpacked_view = reg->d.bc;
      store_release(&reg->bc_ready, 1u);
   }

   const core_desc_hdr_t *h = reg->d.hdr;

   reg->state_a = xcalloc_aligned(64, MAX(1u, h->n_state_words) * sizeof(uint64_t));
   reg->state_b = xcalloc_aligned(64, MAX(1u, h->n_state_words) * sizeof(uint64_t));
   reg->next_a  = xcalloc_aligned(64, MAX(1u, h->n_next_words) * sizeof(uint64_t));
   reg->next_b  = xcalloc_aligned(64, MAX(1u, h->n_next_words) * sizeof(uint64_t));

   if (h->wave_dirty != 0) {
      const uint32_t nsw = MAX(1u, h->n_state_words);
      reg->wdirty_bmap = xcalloc_array((nsw + 63u) / 64u, sizeof(uint64_t));
      reg->wdirty_list = xcalloc_array(1u + nsw, sizeof(uint32_t));
   }

   if (h->n_mems > 0) {
      reg->mem_a = xcalloc_array(h->n_mems, sizeof(uint64_t *));
      reg->mem_b = xcalloc_array(h->n_mems, sizeof(uint64_t *));
      reg->mem_clean = xcalloc_array(h->n_mems, sizeof(uint64_t *));
      reg->mem_blk_wr = xcalloc_array(h->n_mems, sizeof(uint64_t *));
      for (uint32_t i = 0; i < h->n_mems; i++) {
         const size_t words = (size_t)reg->d.mems[i].depth
            * reg->d.mems[i].nwords;
         reg->mem_a[i] = xcalloc_array(MAX((size_t)1, words), sizeof(uint64_t));
         reg->mem_b[i] = xcalloc_array(MAX((size_t)1, words), sizeof(uint64_t));
         const size_t nblks = ((size_t)reg->d.mems[i].depth + 63u) / 64u;
         const size_t nbwords = (nblks + 63u) / 64u;
         reg->mem_clean[i] = xcalloc_array(MAX((size_t)1, nbwords), sizeof(uint64_t));
         reg->mem_blk_wr[i] = xcalloc_array(MAX((size_t)1, nblks), sizeof(uint64_t));
      }
   }

   reg->in_has_x  = xcalloc_array(MAX(1u, h->n_inputs), 1);
   reg->in_dirty  = xcalloc_array(MAX(1u, h->n_inputs), 1);
   reg->in_event_seen = xcalloc_array(MAX(1u, h->n_inputs), 1);
   reg->in_changed = xcalloc_array(MAX(1u, h->n_inputs), 1);
   reg->in_sigs   = xcalloc_array(MAX(1u, h->n_inputs), sizeof(core_sig_bind_t));
   reg->in_refs   = xcalloc_array(MAX(1u, h->n_inputs), sizeof(core_sig_ref_t));
   reg->in_watches = xcalloc_array(MAX(1u, h->n_inputs), sizeof(rt_watch_t *));
   reg->watch_ctxs = xcalloc_array(MAX(1u, h->n_inputs), sizeof(core_watch_ctx_t));
   reg->out_sigs  = xcalloc_array(MAX(1u, h->n_outputs), sizeof(core_sig_bind_t));
   reg->out_refs  = xcalloc_array(MAX(1u, h->n_outputs), sizeof(core_sig_ref_t));
   reg->mat_sigs  = xcalloc_array(MAX(1u, h->n_mats), sizeof(core_sig_bind_t));
   if (h->n_vhdl_states > 0)
      reg->state_sigs = xcalloc_array(h->n_vhdl_states, sizeof(core_sig_bind_t));
   reg->mat_is_alias = xcalloc_array(MAX(1u, h->n_mats), 1);
   reg->mat_refs  = xcalloc_array(MAX(1u, h->n_mats), sizeof(core_sig_ref_t));
   if (h->n_passthroughs > 0)
      reg->pt_refs = xcalloc_array(h->n_passthroughs, sizeof(core_sig_ref_t));

   reg->comb_2s   = xcalloc_array(MAX(1u, h->n_comb_parts), sizeof(core_jit_fn_t));
   reg->comb_4s   = xcalloc_array(MAX(1u, h->n_comb_parts), sizeof(core_jit_fn_t));
   reg->latch_2s  = xcalloc_array(MAX(1u, h->n_latch_steps), sizeof(core_jit_fn_t));
   reg->latch_4s  = xcalloc_array(MAX(1u, h->n_latch_steps), sizeof(core_jit_fn_t));
   reg->ff_2s     = xcalloc_array(MAX(1u, h->n_ff_banks), sizeof(core_jit_fn_t));
   reg->ff_4s     = xcalloc_array(MAX(1u, h->n_ff_banks), sizeof(core_jit_fn_t));
   reg->mw_2s     = xcalloc_array(MAX(1u, h->n_mw_banks), sizeof(core_jit_fn_t));
   reg->mw_4s     = xcalloc_array(MAX(1u, h->n_mw_banks), sizeof(core_jit_fn_t));
   reg->arst_4s   = xcalloc_array(MAX(1u, h->n_arst_banks), sizeof(core_jit_fn_t));

   reg->comb_bail   = xcalloc_array(MAX(1u, h->n_comb_parts), sizeof(core_bail_state_t));
   reg->latch_bail  = xcalloc_array(MAX(1u, h->n_latch_steps), sizeof(core_bail_state_t));
   reg->ff_bail     = xcalloc_array(MAX(1u, h->n_ff_banks), sizeof(core_bail_state_t));
   reg->mw_bail     = xcalloc_array(MAX(1u, h->n_mw_banks), sizeof(core_bail_state_t));
   reg->comb_4s_cnt = xcalloc_array(MAX(1u, h->n_comb_parts), sizeof(uint64_t));
   reg->ff_4s_cnt   = xcalloc_array(MAX(1u, h->n_ff_banks), sizeof(uint64_t));
   reg->mw_4s_cnt   = xcalloc_array(MAX(1u, h->n_mw_banks), sizeof(uint64_t));

   reg->smw = h->step_mask_words;
   if (reg->smw <= CORE_STEP_MASK_INLINE_WORDS) {
      reg->dirty_steps = reg->dirty_steps_inline;
      reg->ran_steps   = reg->ran_steps_inline;
      reg->todo_steps  = reg->todo_steps_inline;
   }
   else {
      reg->dirty_steps = xcalloc_array(reg->smw, sizeof(uint64_t));
      reg->ran_steps   = xcalloc_array(reg->smw, sizeof(uint64_t));
      reg->todo_steps  = xcalloc_array(reg->smw, sizeof(uint64_t));
   }

   reg->prev_clk        = xcalloc_array(MAX(1u, h->n_clk_domains), 1);
   reg->prev_rst        = xcalloc_array(MAX(1u, h->n_arst_domains), 1);
   reg->clk_triggered   = xcalloc_array(MAX(1u, h->n_clk_domains), 1);
   reg->arst_pending    = xcalloc_array(MAX(1u, h->n_arst_domains), 1);
   reg->arst_x_triggered = xcalloc_array(MAX(1u, h->n_arst_domains), 1);
   reg->arst_xp_pending  = xcalloc_array(MAX(1u, h->n_arst_domains), 1);
   if (h->n_viols > 0) {
      reg->comb_viol_active   = xcalloc_array(h->n_viols, 1);
      reg->comb_viol_saw_zero = xcalloc_array(h->n_viols, 1);
      reg->comb_viol_hash     = xcalloc_array(h->n_viols, sizeof(uint64_t));
      reg->seq_viol_hit       = xcalloc_array(h->n_viols, 1);
      for (uint32_t vi = 0; vi < h->n_viols; vi++) {
         if (reg->d.viols[vi].flags & CORE_VIOL_F_IS_SEQ)
            reg->has_seq_viols = true;
         else
            reg->has_comb_viols = true;
      }
   }
   reg->ff_bank_dirty   = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->ff_bank_pending = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->ff_bank_4s      = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->ff_bank_has_x   = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->xmw = h->xmask_words;
   reg->n_x_slots = MIN(h->n_x_bits, (uint32_t)CORE_XMASK_MAX_BITS);
   reg->is_vhdl = (h->flags & CORE_REG_VHDL) != 0;
   if (reg->is_vhdl) {
      mgr->has_vhdl_regs = true;
      if ((h->flags & CORE_REG_MIXED_FUSED) != 0) {
         const core_desc_view_t *d = &(reg->d);
         reg->vhdl_ff_bank  = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
         reg->vhdl_mw_bank  = xcalloc_array(MAX(1u, h->n_mw_banks), 1);
         reg->vhdl_clk_dom  = xcalloc_array(MAX(1u, h->n_clk_domains), 1);
         reg->vhdl_arst_dom = xcalloc_array(MAX(1u, h->n_arst_domains), 1);
         for (uint32_t i = 0; i < h->n_vhdl_states; i++) {
            const core_desc_vhdl_state_t *ds = &(d->vhdl_states[i]);
            if (ds->flags & CORE_VS_SV_LOGIC)
               continue;
            if (ds->flags & CORE_VS_MEM) {
               for (uint32_t mb = 0; mb < h->n_mw_banks; mb++) {
                  const core_desc_mw_bank_t *mwb = &(d->mw_banks[mb]);
                  for (uint32_t k = 0; k < mwb->mw_count; k++) {
                     const uint32_t mw_i = d->u32_pool[mwb->mw_off + k];
                     if (d->memwrs[mw_i].mem_idx == ds->mem_idx) {
                        reg->vhdl_mw_bank[mb] = 1;
                        break;
                     }
                  }
               }
            }
            else if (ds->slot != CORE_NO_SLOT) {
               const uint32_t s_lo = ds->slot;
               const uint32_t s_hi = ds->slot + ds->nwords;
               for (uint32_t bk = 0; bk < h->n_ff_banks; bk++) {
                  const core_desc_ff_bank_t *fb = &(d->ff_banks[bk]);
                  if (s_lo < fb->state_off + fb->nwords && fb->state_off < s_hi)
                     reg->vhdl_ff_bank[bk] = 1;
               }
            }
         }
         for (uint32_t ci = 0; ci < h->n_clk_domains; ci++) {
            const core_desc_clk_dom_t *cd = &(d->clk_domains[ci]);
            bool is_v = (cd->is_derived
                         & (CORE_DOM_VHDL_RISING | CORE_DOM_VHDL_EVENT1)) != 0;
            for (uint32_t k = 0; !is_v && k < cd->ff_bank_count; k++)
               is_v = reg->vhdl_ff_bank[d->u32_pool[cd->ff_bank_off + k]] != 0;
            for (uint32_t k = 0; !is_v && k < cd->mw_bank_count; k++)
               is_v = reg->vhdl_mw_bank[d->u32_pool[cd->mw_bank_off + k]] != 0;
            if (is_v) {
               reg->vhdl_clk_dom[ci] = 1;
               reg->has_vhdl_clk_dom = true;
            }
         }
         for (uint32_t ai = 0; ai < h->n_arst_domains; ai++) {
            const core_desc_arst_dom_t *ad = &(d->arst_domains[ai]);
            bool is_v = false;
            for (uint32_t k = 0; !is_v && k < ad->bank_count; k++) {
               const uint32_t ab_i = d->u32_pool[ad->bank_off + k];
               const core_desc_arst_bank_t *ab = &(d->arst_banks[ab_i]);
               for (uint32_t j = 0; !is_v && j < ab->aff_ff_count; j++)
                  is_v = reg->vhdl_ff_bank[d->u32_pool[ab->aff_ff_off + j]] != 0;
            }
            for (uint32_t k = 0; !is_v && k < ad->mw_bank_count; k++)
               is_v = reg->vhdl_mw_bank[d->u32_pool[ad->mw_bank_off + k]] != 0;
            if (is_v) {
               reg->vhdl_arst_dom[ai] = 1;
               reg->has_vhdl_clk_dom = true;
            }
         }
      }
   }
   if (reg->xmw <= CORE_XMASK_INLINE_WORDS) {
      reg->has_x = reg->has_x_inline;
      if (reg->is_vhdl) {
         reg->has_9s = reg->has_9s_inline;
         reg->has_9s_ext = reg->has_9s_ext_inline;
      }
   }
   else {
      reg->has_x = xcalloc_array(reg->xmw, sizeof(uint64_t));
      if (reg->is_vhdl) {
         reg->has_9s = xcalloc_array(reg->xmw, sizeof(uint64_t));
         reg->has_9s_ext = xcalloc_array(reg->xmw, sizeof(uint64_t));
      }
   }
   reg->xbit_b_epoch = xcalloc_array(MAX(1u, reg->n_x_slots), sizeof(uint64_t));
   if (reg->n_x_slots <= ARRAY_LEN(reg->in_x_bucket_inline))
      reg->in_x_bucket_cnt = reg->in_x_bucket_inline;
   else
      reg->in_x_bucket_cnt = xcalloc_array(reg->n_x_slots, sizeof(uint32_t));

   reg->x_bit_overflow  = (h->n_x_bits > CORE_XMASK_MAX_BITS);
   if (reg->x_bit_overflow) {
      reg->comb_has_x   = xcalloc_array(MAX(1u, h->n_comb_parts), 1);
      reg->latch_has_x  = xcalloc_array(MAX(1u, h->n_latch_steps), 1);
      reg->ff_cur_has_x = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   }
   reg->ff_bank_changed = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->mem_changed     = xcalloc_array(MAX(1u, h->n_mems), 1);
   reg->mem_dirty_all   = xcalloc_array(MAX(1u, h->n_mems), 1);
   reg->mw_bank_dirty   = xcalloc_array(MAX(1u, h->n_mw_banks), 1);
   reg->mw_bank_last_en = xcalloc_array(MAX(1u, h->n_mw_banks), 1);
   reg->mw_bank_pending = xcalloc_array(MAX(1u, h->n_mw_banks), 1);
   reg->mw_bank_4s      = xcalloc_array(MAX(1u, h->n_mw_banks), 1);
   reg->mw_bank_en_mask = xcalloc_array(MAX(1u, h->n_mw_banks), sizeof(uint64_t));
   reg->in_feeds_out       = xcalloc_array(MAX(1u, h->n_inputs), 1);
   reg->in_pure_clk        = xcalloc_array(MAX(1u, h->n_inputs), 1);
   reg->in_clk_dom_off     = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->in_clk_dom_cnt     = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->clk_dom_in         = xmalloc_array(MAX(1u, h->n_clk_domains), sizeof(core_dom_in_t));
   reg->arst_dom_in        = xmalloc_array(MAX(1u, h->n_arst_domains), sizeof(core_dom_in_t));
   reg->in_dom_clk_off     = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->in_dom_clk_cnt     = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->in_dom_arst_off    = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->in_dom_arst_cnt    = xcalloc_array(MAX(1u, h->n_inputs), sizeof(uint32_t));
   reg->prim_clk_dirty     = xcalloc_array(MAX(1u, h->n_clk_domains), 1);
   reg->prim_arst_dirty    = xcalloc_array(MAX(1u, h->n_arst_domains), 1);
   for (uint32_t i = 0; i < MAX(1u, h->n_clk_domains); i++) {
      reg->clk_dom_in[i].in_idx = -1;
      reg->clk_dom_in[i].bit = 0;
   }
   for (uint32_t i = 0; i < MAX(1u, h->n_arst_domains); i++) {
      reg->arst_dom_in[i].in_idx = -1;
      reg->arst_dom_in[i].bit = 0;
   }
   reg->ff_feeds_out       = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->ff_feeds_deriv_clk = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
   reg->ff_feeds_deriv_arst = xcalloc_array(MAX(1u, h->n_ff_banks), 1);

   // Precompute primary vs derived clock/arst domain lists and producer masks
   for (uint32_t i = 0; i < h->n_clk_domains; i++) {
      const core_desc_clk_dom_t *cd = &(reg->d.clk_domains[i]);
      if (cd->is_derived & CORE_DOM_DERIVED) {
         APUSH(reg->deriv_clk_doms, i);
         const uint32_t wslot = cd->clk_slot + (cd->clk_bit >> 6);
         bool found = false;
         for (uint32_t b = 0; b < h->n_ff_banks; b++) {
            const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[b]);
            if (wslot >= bk->state_off && wslot < bk->state_off + bk->nwords) {
               reg->ff_feeds_deriv_clk[b] = 1;
               found = true;
            }
         }
         if (h->step_gating_ok) {
            for (uint32_t si = 0; si < h->n_steps; si++) {
               const core_desc_step_t *st = &(reg->d.steps[si]);
               const uint32_t wo = st->kind == CORE_STEP_LATCH
                  ? reg->d.latch_steps[st->idx].wr_off
                  : reg->d.comb_parts[st->idx].wr_off;
               const uint32_t wc = st->kind == CORE_STEP_LATCH
                  ? reg->d.latch_steps[st->idx].wr_count
                  : reg->d.comb_parts[st->idx].wr_count;
               for (uint32_t k = 0; k < wc; k++) {
                  const core_slot_range_t sr = reg->d.slot_ranges[wo + k];
                  if (wslot >= sr.slot && wslot < sr.slot + sr.nwords)
                     found = true;
               }
            }
         }
         if (!found)
            reg->deriv_clk_always = true;
      }
      else {
         APUSH(reg->prim_clk_doms, i);
         uint32_t ib = 0;
         const int32_t in_idx = find_input_for_slot(&(reg->d), cd->clk_slot,
                                                    cd->clk_bit, &ib);
         reg->clk_dom_in[i].in_idx = in_idx;
         reg->clk_dom_in[i].bit = ib;
         if (in_idx >= 0 && (reg->d.inputs[in_idx].flags & CORE_IO_CLOCK) != 0)
            reg->in_dom_clk_cnt[in_idx]++;
         else
            reg->has_unmapped_prim_clk = true;
      }
   }
   if (reg->prim_clk_doms.count > 0 && !reg->has_unmapped_prim_clk) {
      uint32_t off = 0;
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         reg->in_dom_clk_off[i] = off;
         off += reg->in_dom_clk_cnt[i];
         reg->in_dom_clk_cnt[i] = 0;
      }
      ARESERVE(reg->in_dom_clk_pool, off);
      reg->in_dom_clk_pool.count = off;
      for (unsigned k = 0; k < reg->prim_clk_doms.count; k++) {
         const uint32_t di = reg->prim_clk_doms.items[k];
         const int32_t in_idx = reg->clk_dom_in[di].in_idx;
         reg->in_dom_clk_pool.items[reg->in_dom_clk_off[in_idx]
                                    + reg->in_dom_clk_cnt[in_idx]++] = di;
      }
   }
   else if (reg->has_unmapped_prim_clk) {
      memset(reg->in_dom_clk_cnt, 0, MAX(1u, h->n_inputs) * sizeof(uint32_t));
   }
   // Group derived clock domains by 64-bit state word slot (e.g. PLIC kid_clk[1..32])
   if (reg->deriv_clk_doms.count > 0) {
      uint8_t *used LOCAL = xcalloc_array(reg->deriv_clk_doms.count, 1);
      for (unsigned i = 0; i < reg->deriv_clk_doms.count; i++) {
         if (used[i])
            continue;
         const uint32_t d0 = reg->deriv_clk_doms.items[i];
         const core_desc_clk_dom_t *cd0 = &(reg->d.clk_domains[d0]);
         const uint32_t ws = cd0->clk_slot + (cd0->clk_bit >> 6);
         const uint32_t off = reg->deriv_clk_wdoms.count;
         for (unsigned j = i; j < reg->deriv_clk_doms.count; j++) {
            if (used[j])
               continue;
            const uint32_t dj = reg->deriv_clk_doms.items[j];
            const core_desc_clk_dom_t *cdj = &(reg->d.clk_domains[dj]);
            if (cdj->clk_slot + (cdj->clk_bit >> 6) == ws) {
               used[j] = 1;
               APUSH(reg->deriv_clk_wdoms, dj);
            }
         }
         core_clk_wgrp_t wg = {
            .word_slot = ws,
            .dom_off   = off,
            .dom_count = reg->deriv_clk_wdoms.count - off,
         };
         APUSH(reg->deriv_clk_wgrps, wg);
      }
   }
   for (uint32_t i = 0; i < h->n_arst_domains; i++) {
      const core_desc_arst_dom_t *ad = &(reg->d.arst_domains[i]);
      if (ad->is_derived & CORE_DOM_DERIVED) {
         APUSH(reg->deriv_arst_doms, i);
         const uint32_t wslot = ad->rst_slot + (ad->rst_bit >> 6);
         bool found = false;
         for (uint32_t b = 0; b < h->n_ff_banks; b++) {
            const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[b]);
            if (wslot >= bk->state_off && wslot < bk->state_off + bk->nwords) {
               reg->ff_feeds_deriv_arst[b] = 1;
               found = true;
            }
         }
         if (h->step_gating_ok) {
            for (uint32_t si = 0; si < h->n_steps; si++) {
               const core_desc_step_t *st = &(reg->d.steps[si]);
               const uint32_t wo = st->kind == CORE_STEP_LATCH
                  ? reg->d.latch_steps[st->idx].wr_off
                  : reg->d.comb_parts[st->idx].wr_off;
               const uint32_t wc = st->kind == CORE_STEP_LATCH
                  ? reg->d.latch_steps[st->idx].wr_count
                  : reg->d.comb_parts[st->idx].wr_count;
               for (uint32_t k = 0; k < wc; k++) {
                  const core_slot_range_t sr = reg->d.slot_ranges[wo + k];
                  if (wslot >= sr.slot && wslot < sr.slot + sr.nwords)
                     found = true;
               }
            }
         }
         if (!found)
            reg->deriv_arst_always = true;
      }
      else {
         APUSH(reg->prim_arst_doms, i);
         uint32_t ib = 0;
         const int32_t in_idx = find_input_for_slot(&(reg->d), ad->rst_slot,
                                                    ad->rst_bit, &ib);
         reg->arst_dom_in[i].in_idx = in_idx;
         reg->arst_dom_in[i].bit = ib;
         if (in_idx >= 0 && (reg->d.inputs[in_idx].flags & CORE_IO_ASYNC_RST) != 0)
            reg->in_dom_arst_cnt[in_idx]++;
         else
            reg->has_unmapped_prim_arst = true;
      }
   }
   if (reg->prim_arst_doms.count > 0 && !reg->has_unmapped_prim_arst) {
      uint32_t off = 0;
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         reg->in_dom_arst_off[i] = off;
         off += reg->in_dom_arst_cnt[i];
         reg->in_dom_arst_cnt[i] = 0;
      }
      ARESERVE(reg->in_dom_arst_pool, off);
      reg->in_dom_arst_pool.count = off;
      for (unsigned k = 0; k < reg->prim_arst_doms.count; k++) {
         const uint32_t di = reg->prim_arst_doms.items[k];
         const int32_t in_idx = reg->arst_dom_in[di].in_idx;
         reg->in_dom_arst_pool.items[reg->in_dom_arst_off[in_idx]
                                     + reg->in_dom_arst_cnt[in_idx]++] = di;
      }
   }
   else if (reg->has_unmapped_prim_arst) {
      memset(reg->in_dom_arst_cnt, 0, MAX(1u, h->n_inputs) * sizeof(uint32_t));
   }
   if (reg->deriv_arst_doms.count > 0) {
      const uint32_t nsw = MAX(1u, h->n_state_words);
      int32_t *wgrp_map LOCAL = xmalloc_array(nsw, sizeof(int32_t));
      memset(wgrp_map, 0xff, nsw * sizeof(int32_t));
      A(uint32_t) w_counts = AINIT;
      for (unsigned k = 0; k < reg->deriv_arst_doms.count; k++) {
         const uint32_t di = reg->deriv_arst_doms.items[k];
         const core_desc_arst_dom_t *ad = &(reg->d.arst_domains[di]);
         const uint32_t ws = ad->rst_slot + (ad->rst_bit >> 6);
         if (wgrp_map[ws] < 0) {
            wgrp_map[ws] = (int32_t)reg->deriv_arst_wgrps.count;
            core_clk_wgrp_t wg = { .word_slot = ws };
            APUSH(reg->deriv_arst_wgrps, wg);
            APUSH(w_counts, 0u);
         }
         w_counts.items[wgrp_map[ws]]++;
      }
      uint32_t off = 0;
      for (unsigned gi = 0; gi < reg->deriv_arst_wgrps.count; gi++) {
         reg->deriv_arst_wgrps.items[gi].dom_off = off;
         reg->deriv_arst_wgrps.items[gi].dom_count = w_counts.items[gi];
         off += w_counts.items[gi];
         w_counts.items[gi] = 0;
      }
      ARESERVE(reg->deriv_arst_wdoms, off);
      reg->deriv_arst_wdoms.count = off;
      for (unsigned k = 0; k < reg->deriv_arst_doms.count; k++) {
         const uint32_t di = reg->deriv_arst_doms.items[k];
         const core_desc_arst_dom_t *ad = &(reg->d.arst_domains[di]);
         const uint32_t ws = ad->rst_slot + (ad->rst_bit >> 6);
         const int32_t gi = wgrp_map[ws];
         const uint32_t pos = reg->deriv_arst_wgrps.items[gi].dom_off
            + w_counts.items[gi]++;
         reg->deriv_arst_wdoms.items[pos] = di;
      }
      ACLEAR(w_counts);
   }

   if (h->n_svas > 0) {
      reg->has_svas = true;
      reg->sva_shadow_time = UINT64_MAX;
      reg->sva_objs          = xcalloc_array(h->n_svas, sizeof(sva_t *));
      reg->sva_procs         = xcalloc_array(h->n_svas, sizeof(rt_proc_t *));
      reg->sva_use_dfa       = xcalloc_array(h->n_svas, 1);
      reg->sva_armed         = xcalloc_array(h->n_svas, 1);
      reg->sva_has_quiet     = xcalloc_array(h->n_svas, 1);
      reg->sva_quiet_bits    = xcalloc_array(h->n_svas,
                                             sizeof(*reg->sva_quiet_bits));
      reg->sva_sticky_dis    = xcalloc_array(h->n_svas, 1);
      reg->sva_preponed_mask = xcalloc_array(h->n_svas, sizeof(uint64_t));
      reg->cd_sva_off        = xcalloc_array(MAX(1u, h->n_clk_domains),
                                             sizeof(uint32_t));
      reg->cd_sva_cnt        = xcalloc_array(MAX(1u, h->n_clk_domains),
                                             sizeof(uint32_t));
      reg->cd_sva_pool       = xcalloc_array(h->n_svas, sizeof(uint32_t));
      reg->sva_clk_pending   = xcalloc_array(MAX(1u, h->n_clk_domains), 1);

      for (uint32_t si = 0; si < h->n_svas; si++) {
         const core_desc_sva_t *ds = &(reg->d.svas[si]);
         if (ds->flags & CORE_SVA_F_HAS_DIS)
            reg->has_sva_dis = true;
         if (ds->clk_dom_id < h->n_clk_domains)
            reg->cd_sva_cnt[ds->clk_dom_id]++;
      }
      uint32_t cur_off = 0;
      for (uint32_t d = 0; d < h->n_clk_domains; d++) {
         reg->cd_sva_off[d] = cur_off;
         cur_off += reg->cd_sva_cnt[d];
         reg->cd_sva_cnt[d] = 0;
      }
      for (uint32_t si = 0; si < h->n_svas; si++) {
         const uint32_t cd = reg->d.svas[si].clk_dom_id;
         if (cd < h->n_clk_domains)
            reg->cd_sva_pool[reg->cd_sva_off[cd] + reg->cd_sva_cnt[cd]++] = si;
      }

      if (h->n_sva_hists > 0) {
         reg->sva_hist_off       = xcalloc_array(h->n_svas, sizeof(uint32_t));
         reg->sva_hist_cnt       = xcalloc_array(h->n_svas, sizeof(uint32_t));
         reg->sva_hist_pool      = xcalloc_array(h->n_sva_hists, sizeof(uint32_t));
         reg->sva_hbuf_off       = xcalloc_array(h->n_sva_hists, sizeof(uint32_t));
         reg->sva_preponed_ha    = xcalloc_array(h->n_sva_hists, sizeof(uint64_t));
         reg->sva_preponed_hb    = xcalloc_array(h->n_sva_hists, sizeof(uint64_t));
         reg->sva_preponed_hgate = xcalloc_array(h->n_sva_hists, 1);

         uint32_t tot_depth = 0;
         for (uint32_t hi = 0; hi < h->n_sva_hists; hi++) {
            const core_desc_sva_hist_t *dh = &(reg->d.sva_hists[hi]);
            reg->sva_hbuf_off[hi] = tot_depth;
            tot_depth += MAX(1u, dh->depth);
            if (dh->sva_idx < h->n_svas)
               reg->sva_hist_cnt[dh->sva_idx]++;
         }
         reg->sva_hbuf_a = xcalloc_array(MAX(1u, tot_depth), sizeof(uint64_t));
         reg->sva_hbuf_b = xcalloc_array(MAX(1u, tot_depth), sizeof(uint64_t));

         uint32_t hoff = 0;
         for (uint32_t si = 0; si < h->n_svas; si++) {
            reg->sva_hist_off[si] = hoff;
            hoff += reg->sva_hist_cnt[si];
            reg->sva_hist_cnt[si] = 0;
         }
         for (uint32_t hi = 0; hi < h->n_sva_hists; hi++) {
            const uint32_t si = reg->d.sva_hists[hi].sva_idx;
            if (si < h->n_svas)
               reg->sva_hist_pool[reg->sva_hist_off[si] + reg->sva_hist_cnt[si]++] = hi;
         }
      }
   }

   // Precompute output-producer fast-skip masks
   for (uint32_t i = 0; i < h->n_outputs; i++) {
      const core_desc_io_t *io = &(reg->d.outputs[i]);
      switch ((core_prod_kind_t)io->prod_kind) {
      case CORE_PROD_ALWAYS: reg->has_always_out = true; break;
      case CORE_PROD_STEP:   break;
      case CORE_PROD_FF:     if (io->prod_idx < h->n_ff_banks) reg->ff_feeds_out[io->prod_idx] = 1; break;
      case CORE_PROD_INPUT:  if (io->prod_idx < h->n_inputs) reg->in_feeds_out[io->prod_idx] = 1; break;
      case CORE_PROD_MEM:    reg->has_mem_out = true; break;
      case CORE_PROD_CONST:  break;
      }
   }
   for (uint32_t i = 0; i < h->n_mats; i++) {
      const core_desc_mat_t *dm = &(reg->d.mats[i]);
      switch ((core_prod_kind_t)dm->prod_kind) {
      case CORE_PROD_ALWAYS: reg->has_always_out = true; break;
      case CORE_PROD_STEP:   break;
      case CORE_PROD_FF:     if (dm->prod_idx < h->n_ff_banks) reg->ff_feeds_out[dm->prod_idx] = 1; break;
      case CORE_PROD_INPUT:  if (dm->prod_idx < h->n_inputs) reg->in_feeds_out[dm->prod_idx] = 1; break;
      case CORE_PROD_MEM:    reg->has_mem_out = true; break;
      case CORE_PROD_CONST:  break;
      }
   }

   // Precompute backward-edge flags & compact 256-bit FF / 64-bit MW dirty masks
   reg->bank_mask_ok = (h->n_ff_banks <= 256u && h->n_mw_banks <= 64u);
   reg->bank_dyn_mask_ok = (!reg->bank_mask_ok && h->n_ff_banks > 256u
                            && h->n_mw_banks <= 64u);
   if (reg->bank_mask_ok) {
      reg->chg_ff_mask    = xcalloc_array(MAX(1u, h->n_chg_grps), sizeof(*reg->chg_ff_mask));
      reg->chg_mw_mask    = xcalloc_array(MAX(1u, h->n_chg_grps), sizeof(uint64_t));
      reg->chg_has_back   = xcalloc_array(MAX(1u, h->n_chg_grps), sizeof(uint8_t));
      reg->ff_sub_ff_mask = xcalloc_array(MAX(1u, h->n_ff_subs), sizeof(*reg->ff_sub_ff_mask));
      reg->ff_sub_mw_mask = xcalloc_array(MAX(1u, h->n_ff_subs), sizeof(uint64_t));
      reg->cd_ff_mask     = xcalloc_array(MAX(1u, h->n_clk_domains), sizeof(*reg->cd_ff_mask));
      reg->cd_mw_mask     = xcalloc_array(MAX(1u, h->n_clk_domains), sizeof(uint64_t));

      for (uint32_t i = 0; i < h->n_chg_grps; i++) {
         const core_desc_chg_grp_t *cg = &(reg->d.chg_grps[i]);
         for (uint32_t k = 0; k < cg->cons_ff_count; k++) {
            const uint32_t b = reg->d.u32_pool[cg->cons_ff_off + k];
            reg->chg_ff_mask[i][b >> 6] |= UINT64_C(1) << (b & 63u);
         }
         for (uint32_t k = 0; k < cg->cons_mw_count; k++) {
            const uint32_t m = reg->d.u32_pool[cg->cons_mw_off + k];
            reg->chg_mw_mask[i] |= UINT64_C(1) << m;
         }
      }
      if (h->step_gating_ok) {
         for (uint32_t si = 0; si < h->n_steps; si++) {
            const core_desc_step_t *st = &(reg->d.steps[si]);
            const uint32_t w_si = si >> 6;
            const uint32_t b_si = si & 63u;
            const uint64_t lt_mask = (UINT64_C(1) << b_si) - 1u;
            for (uint32_t g = 0; g < st->chg_count; g++) {
               const uint32_t gi = st->chg_off + g;
               const core_desc_smask_t sm = reg->d.chg_grps[gi].succ;
               bool back = false;
               if (sm.n_w > 0) {
                  if (sm.lo_w < w_si)
                     back = true;
                  else if (sm.lo_w == w_si
                           && (reg->d.u64_pool[sm.off] & lt_mask) != 0)
                     back = true;
               }
               reg->chg_has_back[gi] = back ? 1 : 0;
            }
         }
      }
      for (uint32_t i = 0; i < h->n_ff_subs; i++) {
         const core_desc_ff_sub_t *sub = &(reg->d.ff_subs[i]);
         for (uint32_t k = 0; k < sub->cons_ff_count; k++) {
            const uint32_t b = reg->d.u32_pool[sub->cons_ff_off + k];
            reg->ff_sub_ff_mask[i][b >> 6] |= UINT64_C(1) << (b & 63u);
         }
         for (uint32_t k = 0; k < sub->cons_mw_count; k++) {
            const uint32_t m = reg->d.u32_pool[sub->cons_mw_off + k];
            reg->ff_sub_mw_mask[i] |= UINT64_C(1) << m;
         }
      }
      for (uint32_t i = 0; i < h->n_clk_domains; i++) {
         const core_desc_clk_dom_t *cd = &(reg->d.clk_domains[i]);
         for (uint32_t k = 0; k < cd->ff_bank_count; k++) {
            const uint32_t b = reg->d.u32_pool[cd->ff_bank_off + k];
            reg->cd_ff_mask[i][b >> 6] |= UINT64_C(1) << (b & 63u);
         }
         for (uint32_t k = 0; k < cd->mw_bank_count; k++) {
            const uint32_t m = reg->d.u32_pool[cd->mw_bank_off + k];
            reg->cd_mw_mask[i] |= UINT64_C(1) << m;
         }
      }
   }
   else if (reg->bank_dyn_mask_ok) {
      const uint32_t fmw = (h->n_ff_banks + 63u) / 64u;
      reg->ff_mask_words = fmw;
      reg->ff_dirty_words = xcalloc_array(fmw, sizeof(uint64_t));
      reg->chg_ff_smask = xcalloc_array(MAX(1u, h->n_chg_grps),
                                        sizeof(core_desc_smask_t));
      reg->chg_mw_mask = xcalloc_array(MAX(1u, h->n_chg_grps), sizeof(uint64_t));
      reg->chg_has_back = xcalloc_array(MAX(1u, h->n_chg_grps), 1);
      reg->ff_sub_ff_smask = xcalloc_array(MAX(1u, h->n_ff_subs),
                                           sizeof(core_desc_smask_t));
      reg->ff_sub_mw_mask = xcalloc_array(MAX(1u, h->n_ff_subs), sizeof(uint64_t));
      reg->cd_ff_smask = xcalloc_array(MAX(1u, h->n_clk_domains),
                                       sizeof(core_desc_smask_t));
      reg->cd_mw_mask = xcalloc_array(MAX(1u, h->n_clk_domains), sizeof(uint64_t));

      A(uint64_t) bpool = AINIT;
      uint64_t *tmp = xcalloc_array(fmw, sizeof(uint64_t));

      for (uint32_t i = 0; i < h->n_chg_grps; i++) {
         const core_desc_chg_grp_t *cg = &(reg->d.chg_grps[i]);
         if (cg->cons_ff_count > 0) {
            uint32_t lo = fmw, hi = 0;
            for (uint32_t k = 0; k < cg->cons_ff_count; k++) {
               const uint32_t b = reg->d.u32_pool[cg->cons_ff_off + k];
               const uint32_t w = b >> 6;
               tmp[w] |= UINT64_C(1) << (b & 63u);
               if (w < lo) lo = w;
               if (w > hi) hi = w;
            }
            const uint32_t off = bpool.count;
            for (uint32_t w = lo; w <= hi; w++) {
               APUSH(bpool, tmp[w]);
               tmp[w] = 0;
            }
            reg->chg_ff_smask[i] = (core_desc_smask_t){
               .off = off, .lo_w = (uint16_t)lo, .n_w = (uint16_t)(hi - lo + 1u)
            };
         }
         for (uint32_t k = 0; k < cg->cons_mw_count; k++) {
            const uint32_t m = reg->d.u32_pool[cg->cons_mw_off + k];
            reg->chg_mw_mask[i] |= UINT64_C(1) << m;
         }
      }
      if (h->step_gating_ok) {
         for (uint32_t si = 0; si < h->n_steps; si++) {
            const core_desc_step_t *st = &(reg->d.steps[si]);
            const uint32_t w_si = si >> 6;
            const uint32_t b_si = si & 63u;
            const uint64_t lt_mask = (UINT64_C(1) << b_si) - 1u;
            for (uint32_t g = 0; g < st->chg_count; g++) {
               const uint32_t gi = st->chg_off + g;
               const core_desc_smask_t sm = reg->d.chg_grps[gi].succ;
               bool back = false;
               if (sm.n_w > 0) {
                  if (sm.lo_w < w_si)
                     back = true;
                  else if (sm.lo_w == w_si
                           && (reg->d.u64_pool[sm.off] & lt_mask) != 0)
                     back = true;
               }
               reg->chg_has_back[gi] = back ? 1 : 0;
            }
         }
      }
      for (uint32_t i = 0; i < h->n_ff_subs; i++) {
         const core_desc_ff_sub_t *sub = &(reg->d.ff_subs[i]);
         if (sub->cons_ff_count > 0) {
            uint32_t lo = fmw, hi = 0;
            for (uint32_t k = 0; k < sub->cons_ff_count; k++) {
               const uint32_t b = reg->d.u32_pool[sub->cons_ff_off + k];
               const uint32_t w = b >> 6;
               tmp[w] |= UINT64_C(1) << (b & 63u);
               if (w < lo) lo = w;
               if (w > hi) hi = w;
            }
            const uint32_t off = bpool.count;
            for (uint32_t w = lo; w <= hi; w++) {
               APUSH(bpool, tmp[w]);
               tmp[w] = 0;
            }
            reg->ff_sub_ff_smask[i] = (core_desc_smask_t){
               .off = off, .lo_w = (uint16_t)lo, .n_w = (uint16_t)(hi - lo + 1u)
            };
         }
         for (uint32_t k = 0; k < sub->cons_mw_count; k++) {
            const uint32_t m = reg->d.u32_pool[sub->cons_mw_off + k];
            reg->ff_sub_mw_mask[i] |= UINT64_C(1) << m;
         }
      }
      for (uint32_t i = 0; i < h->n_clk_domains; i++) {
         const core_desc_clk_dom_t *cd = &(reg->d.clk_domains[i]);
         if (cd->ff_bank_count > 0) {
            uint32_t lo = fmw, hi = 0;
            for (uint32_t k = 0; k < cd->ff_bank_count; k++) {
               const uint32_t b = reg->d.u32_pool[cd->ff_bank_off + k];
               const uint32_t w = b >> 6;
               tmp[w] |= UINT64_C(1) << (b & 63u);
               if (w < lo) lo = w;
               if (w > hi) hi = w;
            }
            const uint32_t off = bpool.count;
            for (uint32_t w = lo; w <= hi; w++) {
               APUSH(bpool, tmp[w]);
               tmp[w] = 0;
            }
            reg->cd_ff_smask[i] = (core_desc_smask_t){
               .off = off, .lo_w = (uint16_t)lo, .n_w = (uint16_t)(hi - lo + 1u)
            };
         }
         for (uint32_t k = 0; k < cd->mw_bank_count; k++) {
            const uint32_t m = reg->d.u32_pool[cd->mw_bank_off + k];
            reg->cd_mw_mask[i] |= UINT64_C(1) << m;
         }
      }
      free(tmp);
      if (bpool.count > 0) {
         reg->bank_mask_pool = xmalloc_array(bpool.count, sizeof(uint64_t));
         memcpy(reg->bank_mask_pool, bpool.items, bpool.count * sizeof(uint64_t));
      }
      ACLEAR(bpool);
   }

   // Coalesce adjacent FF sub-ranges within each bank that share contiguous
   // offsets and identical effective wake masks into multi-word runs.
   if (h->step_gating_ok && h->n_ff_banks > 0 && h->n_ff_subs > 0) {
      reg->ff_runs = xmalloc_array(h->n_ff_subs, sizeof(core_rt_ff_run_t));
      reg->ff_run_off = xcalloc_array(h->n_ff_banks, sizeof(uint32_t));
      reg->ff_run_cnt = xcalloc_array(h->n_ff_banks, sizeof(uint32_t));
      uint32_t n_runs = 0;
      for (uint32_t b = 0; b < h->n_ff_banks; b++) {
         const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[b]);
         reg->ff_run_off[b] = n_runs;
         if (bk->sub_count == 0)
            continue;
         for (uint32_t si = 0; si < bk->sub_count; si++) {
            const uint32_t gi = bk->sub_off + si;
            const core_desc_ff_sub_t *sub = &(reg->d.ff_subs[gi]);
            core_rt_ff_run_t cur = {
               .rel_off       = sub->rel_off,
               .nwords        = sub->nwords,
               .flags         = sub->flags,
               .cons_ff_off   = sub->cons_ff_off,
               .cons_ff_count = sub->cons_ff_count,
               .cons_mw_off   = sub->cons_mw_off,
               .cons_mw_count = sub->cons_mw_count,
               .dirty_steps   = sub->dirty_steps,
            };
            if (reg->bank_mask_ok) {
               memcpy(cur.ff_mask, reg->ff_sub_ff_mask[gi], sizeof(cur.ff_mask));
               cur.mw_mask = reg->ff_sub_mw_mask[gi];
            }
            else if (reg->bank_dyn_mask_ok) {
               cur.ff_smask = reg->ff_sub_ff_smask[gi];
               cur.mw_mask = reg->ff_sub_mw_mask[gi];
            }

            bool merge = false;
            if (si > 0) {
               core_rt_ff_run_t *prev = &(reg->ff_runs[n_runs - 1u]);
               if (prev->rel_off + prev->nwords == cur.rel_off
                   && prev->flags == cur.flags
                   && prev->dirty_steps.lo_w == cur.dirty_steps.lo_w
                   && prev->dirty_steps.n_w == cur.dirty_steps.n_w
                   && (cur.dirty_steps.n_w == 0
                       || memcmp(reg->d.u64_pool + prev->dirty_steps.off,
                                 reg->d.u64_pool + cur.dirty_steps.off,
                                 (size_t)cur.dirty_steps.n_w * sizeof(uint64_t)) == 0)) {
                  if (reg->bank_mask_ok) {
                     merge = (prev->mw_mask == cur.mw_mask
                              && memcmp(prev->ff_mask, cur.ff_mask,
                                        sizeof(cur.ff_mask)) == 0);
                  }
                  else if (reg->bank_dyn_mask_ok) {
                     merge = (prev->mw_mask == cur.mw_mask
                              && prev->ff_smask.lo_w == cur.ff_smask.lo_w
                              && prev->ff_smask.n_w == cur.ff_smask.n_w
                              && (cur.ff_smask.n_w == 0
                                  || memcmp(reg->bank_mask_pool + prev->ff_smask.off,
                                            reg->bank_mask_pool + cur.ff_smask.off,
                                            (size_t)cur.ff_smask.n_w * sizeof(uint64_t)) == 0));
                  }
                  else {
                     merge = (prev->cons_ff_count == cur.cons_ff_count
                              && prev->cons_mw_count == cur.cons_mw_count
                              && (cur.cons_ff_count == 0
                                  || memcmp(reg->d.u32_pool + prev->cons_ff_off,
                                            reg->d.u32_pool + cur.cons_ff_off,
                                            (size_t)cur.cons_ff_count * sizeof(uint32_t)) == 0)
                              && (cur.cons_mw_count == 0
                                  || memcmp(reg->d.u32_pool + prev->cons_mw_off,
                                            reg->d.u32_pool + cur.cons_mw_off,
                                            (size_t)cur.cons_mw_count * sizeof(uint32_t)) == 0));
                  }
               }
               if (merge)
                  prev->nwords += cur.nwords;
            }
            if (!merge)
               reg->ff_runs[n_runs++] = cur;
         }
         reg->ff_run_cnt[b] = n_runs - reg->ff_run_off[b];
      }
      reg->n_ff_runs = n_runs;
   }

   if (h->n_astars > 0) {
      reg->astar_unfired = xcalloc_array(h->n_astars, 1);
      reg->astar_queued = xcalloc_array(h->n_astars, 1);
      reg->astar_mem_hit = xcalloc_array(h->n_astars, 1);
      reg->mem_astar_off = xcalloc_array(h->n_mems + 1u, sizeof(uint32_t));
      uint32_t nmp = 0;
      for (uint32_t ai = 0; ai < h->n_astars; ai++) {
         const core_desc_astar_t *as = &(reg->d.astars[ai]);
         for (uint32_t k = 0; k < as->mem_count; k++) {
            const uint32_t mi = reg->d.u32_pool[as->mem_off + k];
            if (mi < h->n_mems) {
               reg->mem_astar_off[mi + 1]++;
               nmp++;
            }
         }
      }
      for (uint32_t mi = 0; mi < h->n_mems; mi++)
         reg->mem_astar_off[mi + 1] += reg->mem_astar_off[mi];
      if (nmp > 0) {
         reg->mem_astar_pool = xmalloc_array(nmp, sizeof(uint32_t));
         uint32_t *fill LOCAL = xmalloc_array(h->n_mems + 1u, sizeof(uint32_t));
         memcpy(fill, reg->mem_astar_off, (h->n_mems + 1u) * sizeof(uint32_t));
         for (uint32_t ai = 0; ai < h->n_astars; ai++) {
            const core_desc_astar_t *as = &(reg->d.astars[ai]);
            for (uint32_t k = 0; k < as->mem_count; k++) {
               const uint32_t mi = reg->d.u32_pool[as->mem_off + k];
               if (mi < h->n_mems)
                  reg->mem_astar_pool[fill[mi]++] = ai;
            }
         }
      }
   }

   if (h->n_astar_sens > 0) {
      reg->astar_in_idx = xmalloc_array(h->n_astar_sens, sizeof(uint32_t));
      reg->astar_init_off = xcalloc_array(h->n_astar_sens, sizeof(uint32_t));
      for (uint32_t s = 0; s < h->n_astar_sens; s++)
         reg->astar_in_idx[s] = CORE_NO_SLOT;

      typedef struct { uint32_t ai; uint32_t sn_idx; int32_t next; } as_node_t;
      const uint32_t nsw = MAX(1u, h->n_state_words);
      int32_t *slot_head = xmalloc_array(nsw, sizeof(int32_t));
      memset(slot_head, 0xff, nsw * sizeof(int32_t));
      A(as_node_t) nodes = AINIT;
      int32_t *mnba_head = NULL;
      if (h->n_ff_banks > 0) {
         mnba_head = xmalloc_array(h->n_ff_banks, sizeof(int32_t));
         memset(mnba_head, 0xff, h->n_ff_banks * sizeof(int32_t));
      }
      A(as_node_t) mnba_nodes = AINIT;

      for (uint32_t ai = 0; ai < h->n_astars; ai++) {
         const core_desc_astar_t *as = &(reg->d.astars[ai]);
         for (uint32_t k = 0; k < as->sens_count; k++) {
            const uint32_t sn_idx = as->sens_off + k;
            const core_desc_astar_sens_t *sn = &(reg->d.astar_sens[sn_idx]);
            for (uint32_t w = 0; w < sn->nwords; w++) {
               const uint32_t sl = sn->slot + w;
               if (sl < nsw) {
                  const int32_t nid = (int32_t)nodes.count;
                  as_node_t nd = { .ai = ai, .sn_idx = sn_idx, .next = slot_head[sl] };
                  APUSH(nodes, nd);
                  slot_head[sl] = nid;
               }
            }
            if (mnba_head != NULL && sn->multi_nba_bank < h->n_ff_banks) {
               const int32_t nid = (int32_t)mnba_nodes.count;
               as_node_t nd = { .ai = ai, .sn_idx = sn_idx,
                                .next = mnba_head[sn->multi_nba_bank] };
               APUSH(mnba_nodes, nd);
               mnba_head[sn->multi_nba_bank] = nid;
            }
         }
      }

      uint32_t *seen = xcalloc_array(MAX(1u, h->n_astars), sizeof(uint32_t));
      uint32_t stamp = 0;

      // Inputs -> astars + O(1) astar_in_idx match
      reg->in_astar_off = xcalloc_array(h->n_inputs + 1u, sizeof(uint32_t));
      A(uint32_t) in_pool = AINIT;
      for (uint32_t ii = 0; ii < h->n_inputs; ii++) {
         reg->in_astar_off[ii] = in_pool.count;
         const core_desc_io_t *io = &(reg->d.inputs[ii]);
         if (io->slot == CORE_NO_SLOT)
            continue;
         stamp++;
         for (uint32_t w = 0; w < io->nwords; w++) {
            const uint32_t sl = io->slot + w;
            if (sl >= nsw)
               break;
            for (int32_t nid = slot_head[sl]; nid >= 0; nid = nodes.items[nid].next) {
               const uint32_t ai = nodes.items[nid].ai;
               const uint32_t sn_idx = nodes.items[nid].sn_idx;
               if (w == 0 && reg->astar_in_idx[sn_idx] == CORE_NO_SLOT) {
                  const core_desc_astar_sens_t *sn = &(reg->d.astar_sens[sn_idx]);
                  if (sn->slot == io->slot && sn->width == io->width)
                     reg->astar_in_idx[sn_idx] = ii;
               }
               if (seen[ai] != stamp) {
                  seen[ai] = stamp;
                  APUSH(in_pool, ai);
               }
            }
         }
      }
      reg->in_astar_off[h->n_inputs] = in_pool.count;
      if (in_pool.count > 0) {
         reg->in_astar_pool = xmalloc_array(in_pool.count, sizeof(uint32_t));
         memcpy(reg->in_astar_pool, in_pool.items, in_pool.count * sizeof(uint32_t));
      }
      ACLEAR(in_pool);

      // FF banks -> astars (slot overlap + multi_nba_bank)
      reg->ff_astar_off = xcalloc_array(h->n_ff_banks + 1u, sizeof(uint32_t));
      A(uint32_t) ff_pool = AINIT;
      for (uint32_t b = 0; b < h->n_ff_banks; b++) {
         reg->ff_astar_off[b] = ff_pool.count;
         const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[b]);
         stamp++;
         for (uint32_t w = 0; w < bk->nwords; w++) {
            const uint32_t sl = bk->state_off + w;
            if (sl >= nsw)
               break;
            for (int32_t nid = slot_head[sl]; nid >= 0; nid = nodes.items[nid].next) {
               const uint32_t ai = nodes.items[nid].ai;
               if (seen[ai] != stamp) {
                  seen[ai] = stamp;
                  APUSH(ff_pool, ai);
               }
            }
         }
         if (mnba_head != NULL) {
            for (int32_t nid = mnba_head[b]; nid >= 0; nid = mnba_nodes.items[nid].next) {
               const uint32_t ai = mnba_nodes.items[nid].ai;
               if (seen[ai] != stamp) {
                  seen[ai] = stamp;
                  APUSH(ff_pool, ai);
               }
            }
         }
      }
      reg->ff_astar_off[h->n_ff_banks] = ff_pool.count;
      if (ff_pool.count > 0) {
         reg->ff_astar_pool = xmalloc_array(ff_pool.count, sizeof(uint32_t));
         memcpy(reg->ff_astar_pool, ff_pool.items, ff_pool.count * sizeof(uint32_t));
      }
      ACLEAR(ff_pool);

      // Steps (comb + latch) -> astars
      reg->step_astar_off = xcalloc_array(h->n_steps + 1u, sizeof(uint32_t));
      A(uint32_t) st_pool = AINIT;
      for (uint32_t si = 0; si < h->n_steps; si++) {
         reg->step_astar_off[si] = st_pool.count;
         const core_desc_step_t *st = &(reg->d.steps[si]);
         const uint32_t woff = (st->kind == CORE_STEP_LATCH)
            ? reg->d.latch_steps[st->idx].wr_off
            : reg->d.comb_parts[st->idx].wr_off;
         const uint32_t wcnt = (st->kind == CORE_STEP_LATCH)
            ? reg->d.latch_steps[st->idx].wr_count
            : reg->d.comb_parts[st->idx].wr_count;
         stamp++;
         for (uint32_t k = 0; k < wcnt; k++) {
            const core_slot_range_t *sr = &(reg->d.slot_ranges[woff + k]);
            for (uint32_t w = 0; w < sr->nwords; w++) {
               const uint32_t sl = sr->slot + w;
               if (sl >= nsw)
                  break;
               for (int32_t nid = slot_head[sl]; nid >= 0; nid = nodes.items[nid].next) {
                  const uint32_t ai = nodes.items[nid].ai;
                  if (seen[ai] != stamp) {
                     seen[ai] = stamp;
                     APUSH(st_pool, ai);
                  }
               }
            }
         }
      }
      reg->step_astar_off[h->n_steps] = st_pool.count;
      if (st_pool.count > 0) {
         reg->step_astar_pool = xmalloc_array(st_pool.count, sizeof(uint32_t));
         memcpy(reg->step_astar_pool, st_pool.items, st_pool.count * sizeof(uint32_t));
      }
      ACLEAR(st_pool);

      free(seen);
      free(mnba_head);
      ACLEAR(mnba_nodes);
      ACLEAR(nodes);
      free(slot_head);

      uint32_t tot_words = 0;
      for (uint32_t s = 0; s < h->n_astar_sens; s++) {
         if (astar_sens_snapshot(reg, s)) {
            reg->astar_init_off[s] = tot_words;
            tot_words += reg->d.astar_sens[s].nwords;
         }
      }
      if (tot_words > 0) {
         reg->astar_init_a = xcalloc_array(tot_words, sizeof(uint64_t));
         reg->astar_init_b = xcalloc_array(tot_words, sizeof(uint64_t));
      }
   }

   APUSH(mgr->regions, reg);
   if (reg->root_scope != NULL) {
      hset_insert(mgr->root_scopes, reg->root_scope);
      if (h->has_cutouts)
         hset_insert(mgr->cutout_root_scopes, reg->root_scope);
   }
   shash_put(mgr->region_map, desc_str(&(reg->d), h->root_name_str), reg);

   return reg;
}

void x_svcore_bind(void *reg_ptr, uint32_t kind, uint32_t idx,
                   sig_shared_t *ss, int32_t offset)
{
   core_rt_region_t *reg = reg_ptr;
   assert(reg != NULL);
   rt_signal_t *sig = ss != NULL ? container_of(ss, rt_signal_t, shared) : NULL;

   switch ((svcore_bind_kind_t)kind) {
   case SVCORE_BIND_INPUT:
      assert(idx < reg->d.hdr->n_inputs);
      reg->in_sigs[idx].sig    = sig;
      reg->in_sigs[idx].offset = offset;
      reg->in_refs[idx].shared = ss;
      reg->in_refs[idx].offset = offset;
      if (ss != NULL && !(reg->d.inputs[idx].flags & CORE_IO_WRITABLE)) {
         const char *nm = desc_str(&(reg->d), reg->d.inputs[idx].name_str);
         if (nm[0] != '\0' && shash_get(reg->mgr->mat_map, nm) == NULL)
            shash_put(reg->mgr->mat_map, nm, &(reg->in_refs[idx]));
      }
      break;

   case SVCORE_BIND_OUTPUT:
      assert(idx < reg->d.hdr->n_outputs);
      reg->out_sigs[idx].sig    = sig;
      reg->out_sigs[idx].offset = offset;
      reg->out_refs[idx].shared = ss;
      reg->out_refs[idx].offset = offset;
      if (ss != NULL) {
         sig->shared.flags |= SIG_F_EXT_READ;
         const char *nm = desc_str(&(reg->d), reg->d.outputs[idx].name_str);
         if (nm[0] != '\0' && shash_get(reg->mgr->mat_map, nm) == NULL)
            shash_put(reg->mgr->mat_map, nm, &(reg->out_refs[idx]));
      }
      break;

   case SVCORE_BIND_MAT:
      {
         assert(idx < reg->d.hdr->n_mats);
         reg->mat_sigs[idx].sig    = sig;
         reg->mat_sigs[idx].offset = offset;
         reg->mat_refs[idx].shared = ss;
         reg->mat_refs[idx].offset = offset;

         const core_desc_mat_t *dm = &(reg->d.mats[idx]);
         LOCAL_TEXT_BUF tb = tb_new();
         tb_printf(tb, "%s.%s", desc_str(&(reg->d), dm->block_str),
                   desc_str(&(reg->d), dm->decl_str));
         if (shash_get(reg->mgr->mat_map, tb_get(tb)) == NULL)
            shash_put(reg->mgr->mat_map, tb_get(tb), &(reg->mat_refs[idx]));
      }
      break;

   case SVCORE_BIND_PASSTHROUGH:
      assert(idx < reg->d.hdr->n_passthroughs);
      reg->pt_refs[idx].shared = ss;
      reg->pt_refs[idx].offset = offset;
      break;

   case SVCORE_BIND_STATE:
      assert(idx < reg->d.hdr->n_vhdl_states);
      reg->state_sigs[idx].sig = sig;
      reg->state_sigs[idx].offset = offset;
      break;
   }
}

void *x_svcore_find_region(const char *root_name, size_t len)
{
   rt_model_t *m = get_model();
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   assert(mgr != NULL);

   char *buf LOCAL = xmalloc(len + 1);
   memcpy(buf, root_name, len);
   buf[len] = '\0';

   core_rt_region_t *reg = shash_get(mgr->region_map, buf);
   assert(reg != NULL);
   return reg;
}

void *x_svcore_register_shell(void)
{
   rt_model_t *m = get_model();
   rt_svcore_mgr_t *mgr = get_or_create_mgr(m);
   rt_scope_t *s = get_active_scope(m);
   if (s != NULL)
      hset_insert(mgr->shell_scopes, s);
   void *dummy = xcalloc(sizeof(uint64_t));
   APUSH(mgr->shell_dummies, dummy);
   return dummy;
}

void x_svcore_get_passthrough(void *reg_ptr, uint32_t idx,
                              sig_shared_t **ss_out, int32_t *off_out)
{
   core_rt_region_t *reg = reg_ptr;
   assert(reg != NULL);
   assert(idx < reg->d.hdr->n_passthroughs);
   *ss_out  = reg->pt_refs[idx].shared;
   *off_out = reg->pt_refs[idx].offset;
}

void x_svcore_get_mat(void *reg_ptr, uint32_t idx,
                      sig_shared_t **ss_out, int32_t *off_out)
{
   core_rt_region_t *reg = reg_ptr;
   assert(reg != NULL);
   assert(idx < reg->d.hdr->n_mats);
   *ss_out  = reg->mat_refs[idx].shared;
   *off_out = reg->mat_refs[idx].offset;
}

void x_svcore_bind_sva(void *reg_ptr, uint32_t sva_idx, void *sva_ptr)
{
   core_rt_region_t *reg = reg_ptr;
   assert(reg != NULL);
   assert(sva_idx < reg->d.hdr->n_svas);
   sva_t *sva = sva_ptr;
   reg->sva_objs[sva_idx] = sva;
   reg->sva_procs[sva_idx] = get_active_proc();
   if (sva != NULL) {
      reg->sva_use_dfa[sva_idx] = sva_has_dfa(sva) ? 1 : 0;
      reg->sva_has_quiet[sva_idx] = sva_probe_quiet(
         sva, reg->sva_quiet_bits[sva_idx], SVA_QUIET_MAX_LEAVES) ? 1 : 0;
      sva_set_notify(sva, &(reg->sva_armed[sva_idx]));
   }
}

bool rt_svcore_is_active_model(rt_model_t *m)
{
   if (m == NULL)
      return false;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   return mgr != NULL && mgr->regions.count > 0;
}

bool rt_svcore_lookup_block_sig(rt_model_t *m, tree_t block, ident_t decl_name,
                                rt_signal_t **sig_out, int32_t *off_out)
{
   core_sig_ref_t *ref = rt_svcore_hier_var(m, block, decl_name);
   if (ref == NULL || ref->shared == NULL)
      return false;
   if (sig_out != NULL)
      *sig_out = container_of(ref->shared, rt_signal_t, shared);
   if (off_out != NULL)
      *off_out = ref->offset;
   return true;
}

bool rt_svcore_is_root_scope(rt_model_t *m, rt_scope_t *s)
{
   if (m == NULL || s == NULL)
      return false;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   return mgr != NULL && hset_contains(mgr->root_scopes, s);
}

bool rt_svcore_scope_has_cutouts(rt_model_t *m, rt_scope_t *s)
{
   if (m == NULL || s == NULL)
      return false;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   return mgr != NULL && hset_contains(mgr->cutout_root_scopes, s);
}

bool rt_svcore_is_shell_scope(rt_model_t *m, rt_scope_t *s)
{
   if (m == NULL || s == NULL)
      return false;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   return mgr != NULL && hset_contains(mgr->shell_scopes, s);
}

bool rt_svcore_is_vhdl_cutout_name(rt_model_t *m, const char *dotted)
{
   if (m == NULL || dotted == NULL)
      return false;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL)
      return false;
   for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
      const core_rt_region_t *reg = mgr->regions.items[ri];
      const core_desc_hdr_t *h = reg->d.hdr;
      if (h == NULL || h->n_vhdl_cutouts == 0 || reg->d.vhdl_cutouts == NULL)
         continue;
      for (uint32_t i = 0; i < h->n_vhdl_cutouts; i++) {
         const char *cname = desc_str(&reg->d, reg->d.vhdl_cutouts[i]);
         if (cname != NULL && strcmp(cname, dotted) == 0)
            return true;
      }
   }
   return false;
}

void *rt_svcore_hier_var(rt_model_t *m, tree_t block, ident_t name)
{
   if (m == NULL || block == NULL || name == NULL)
      return NULL;
   rt_svcore_mgr_t *mgr = *rt_svcore_model_ref(m);
   if (mgr == NULL || mgr->mat_map == NULL)
      return NULL;

   if (tree_decls(block) == 0)
      return NULL;
   tree_t h = tree_decl(block, 0);
   if (tree_kind(h) != T_HIER)
      return NULL;

   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "%s.%s", istr(tree_ident(h)), istr(name));
   return shash_get(mgr->mat_map, tb_get(tb));
}

////////////////////////////////////////////////////////////////////////////////
// Inline Input Watch

void rt_svcore_input_watch(rt_model_t *m, rt_watch_t *w)
{
   (void)m;
   core_watch_ctx_t *wc = w->user_data;
   core_rt_region_t *reg = wc->reg;
   const uint32_t idx = wc->in_idx;
   if ((reg->d.hdr->flags & CORE_REG_VHDL) != 0
       && reg->vhdl_mode == VHDL_MODE_B) {
      if (!reg->mgr->in_reset
          && (reg->d.inputs[idx].flags & CORE_IO_CLOCK) != 0)
         reg->vhdl_clk_edges++;
      return;
   }

   if (!reg->in_dirty[idx]) {
      reg->in_dirty[idx] = 1;
      APUSH(reg->dirty_ins, idx);
   }
   if (unlikely(reg->n_unfired_astars > 0 && !reg->mgr->in_reset))
      reg->in_event_seen[idx] = 1;
   mgr_enqueue_dirty(reg);
}

static void svcore_input_watch_cb(uint64_t now, rt_signal_t *signal,
                                  rt_watch_t *watch, void *user)
{
   (void)now;
   (void)signal;
   (void)user;
   rt_svcore_input_watch(get_model(), watch);
}

////////////////////////////////////////////////////////////////////////////////
// Time-Zero Reset

static void bind_unit_fn(rt_svcore_mgr_t *mgr, core_rt_region_t *bc_reg,
                         const core_bc_view_t *bc,
                         const uint32_t *u32_pool, uint32_t shape_idx,
                         uint32_t smap_off, bool is_4s, bool has_wd,
                         core_jit_fn_t *jf)
{
   jf->raw_fn    = NULL;
   jf->raw_fn_wd = NULL;
   jf->code      = NULL;
   jf->code_wd   = NULL;
   jf->shape_idx = shape_idx;
   jf->is_4s     = is_4s ? 1u : 0u;
   jf->smap      = (smap_off != CORE_NO_SLOT) ? (u32_pool + smap_off) : NULL;
   if (shape_idx < bc->n_shapes) {
      jf->code = mgr_get_unit_code(mgr, bc_reg, bc, shape_idx, is_4s, false);
      if (has_wd)
         jf->code_wd = mgr_get_unit_code(mgr, bc_reg, bc, shape_idx, is_4s, true);
   }
}

static void compile_region_units(jit_t *jit, core_rt_region_t *reg)
{
   rt_svcore_mgr_t *mgr = reg->mgr;
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   const bool wd = h->wave_dirty != 0;

   if (jit != NULL && mgr->jit == NULL)
      mgr->jit = jit;
#ifdef ENABLE_LLVM
   if (mgr->loader == NULL && jit != NULL) {
      mgr->loader    = core_loader_new();
      extern jit_cache_t *jit_get_jit_cache(jit_t *j);
      mgr->jit_cache = jit_get_jit_cache(jit);
      const char *ve = getenv("NVC_SVCORE_VERIFY_LLVM");
      mgr->verify_llvm = (ve != NULL && *ve != '\0' && atoi(ve) > 0);
      const char *se = getenv("NVC_SVCORE_SYNC_LLVM");
      mgr->sync_llvm = mgr->verify_llvm
         || (se != NULL && *se != '\0' && atoi(se) > 0);
   }
#endif

   for (uint32_t i = 0; i < h->n_comb_parts; i++) {
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->comb_parts[i].bc_shape_idx,
                   d->comb_parts[i].smap_off, false, wd, &reg->comb_2s[i]);
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->comb_parts[i].bc_shape_idx,
                   d->comb_parts[i].smap_off, true, wd, &reg->comb_4s[i]);
   }
   for (uint32_t i = 0; i < h->n_latch_steps; i++) {
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->latch_steps[i].bc_shape_idx,
                   d->latch_steps[i].smap_off, false, wd, &reg->latch_2s[i]);
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->latch_steps[i].bc_shape_idx,
                   d->latch_steps[i].smap_off, true, wd, &reg->latch_4s[i]);
   }
   for (uint32_t i = 0; i < h->n_ff_banks; i++) {
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->ff_banks[i].bc_shape_idx,
                   d->ff_banks[i].smap_off, false, false, &reg->ff_2s[i]);
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->ff_banks[i].bc_shape_idx,
                   d->ff_banks[i].smap_off, true, false, &reg->ff_4s[i]);
   }
   for (uint32_t i = 0; i < h->n_mw_banks; i++) {
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->mw_banks[i].bc_shape_idx,
                   d->mw_banks[i].smap_off, false, false, &reg->mw_2s[i]);
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->mw_banks[i].bc_shape_idx,
                   d->mw_banks[i].smap_off, true, false, &reg->mw_4s[i]);
   }
   for (uint32_t i = 0; i < h->n_arst_banks; i++) {
      bind_unit_fn(mgr, reg, &d->bc, d->u32_pool, d->arst_banks[i].bc_shape_idx,
                   d->arst_banks[i].smap_off, true, wd, &reg->arst_4s[i]);
   }
}

static void svcore_mt_init_region(rt_svcore_mgr_t *mgr, jit_t *jit,
                                  core_rt_region_t *reg);

void rt_svcore_reset(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   vhdl_core_reset_cache();
   svcore_free_bridges(m, mgr);
   jit_t *jit = rt_island_model_jit(m);

   mgr->any_vhdl_core_active = 0;
   mgr->any_vhdl_core_tick = 0;
   // All emitted svcore units and Tier-2 superblocks are pure arithmetic,
   // memory, and branching with guarded div/rem and zero traps or longjmps.
   mgr->all_native_no_trap = true;

   for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
      core_rt_region_t *reg = mgr->regions.items[ri];
      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;

      const bool two_state = (opt_get_int(OPT_TWO_STATE) >= TWO_STATE_ISLANDS);
      reg->two_state_mode = two_state;

      compile_region_units(jit, reg);
      const bool direct_2s_fused = two_state
         && (h->flags & CORE_REG_VHDL) != 0
         && (h->flags & CORE_REG_MIXED_FUSED) != 0
         && (h->flags & CORE_REG_VHDL_PROMOTABLE) != 0
         && (h->flags & CORE_REG_VHDL_DEF_9S_INIT) == 0
         && !reg->vhdl_ext_observed
         && vhdl_state_sigs_all_bound(reg);
      reg->vhdl_mode = ((h->flags & CORE_REG_VHDL) && !direct_2s_fused)
         ? VHDL_MODE_B : VHDL_MODE_CORE;
      reg->vhdl_muted = direct_2s_fused ? 1 : 0;
      reg->vhdl_promote_attempts = 0;
      reg->vhdl_quick_demotes = 0;
      reg->vhdl_promoted_at_edges = 0;
      reg->vhdl_next_try = 0;
      reg->vhdl_clk_edges = 0;
      reg->vhdl_promotions = direct_2s_fused ? 1 : 0;
      reg->vhdl_demotions = 0;
      reg->vhdl_publish_suppressed = false;
      reg->vhdl_ieee_warn_on = (opt_get_int(OPT_IEEE_WARNINGS) != IEEE_WARNINGS_OFF);
      reg->obs_steps_built = false;
      free(reg->obs_steps_mask);
      reg->obs_steps_mask = NULL;
      vhdl_9s_ext_reset(reg);
      if (direct_2s_fused) {
         mgr->any_vhdl_core_active++;
         rt_island_vhdl_mute(m, &reg->vhdl_muted, true, NULL, 0, NULL, 0);
      }
      else if ((h->flags & CORE_REG_VHDL) && (h->flags & CORE_REG_VHDL_PROMOTABLE)
               && !reg->vhdl_ext_observed)
         mgr->any_vhdl_core_tick++;

      // Reset flat state & X bitmask
      memset(reg->state_a, 0, MAX(1u, h->n_state_words) * sizeof(uint64_t));
      memset(reg->state_b, 0, MAX(1u, h->n_state_words) * sizeof(uint64_t));
      memset(reg->next_a, 0, MAX(1u, h->n_next_words) * sizeof(uint64_t));
      memset(reg->next_b, 0, MAX(1u, h->n_next_words) * sizeof(uint64_t));
      if (reg->xmw > 0)
         memset(reg->has_x, 0, (size_t)reg->xmw * sizeof(uint64_t));
      reg->has_x_set_epoch = 1;
      memset(reg->in_has_x, 0, MAX(1u, h->n_inputs));
      memset(reg->in_x_bucket_cnt, 0,
             (size_t)MAX(1u, reg->n_x_slots) * sizeof(uint32_t));
      memset(reg->comb_bail, 0, MAX(1u, h->n_comb_parts) * sizeof(core_bail_state_t));
      memset(reg->latch_bail, 0, MAX(1u, h->n_latch_steps) * sizeof(core_bail_state_t));
      memset(reg->ff_bail, 0, MAX(1u, h->n_ff_banks) * sizeof(core_bail_state_t));
      memset(reg->mw_bail, 0, MAX(1u, h->n_mw_banks) * sizeof(core_bail_state_t));

      // Apply state initialisers (X, Z, 0, or const init_v)
      reg->sat_x_cnt = 0;
      if (reg->x_bit_overflow) {
         memset(reg->comb_has_x, 0, MAX(1u, h->n_comb_parts));
         memset(reg->latch_has_x, 0, MAX(1u, h->n_latch_steps));
         memset(reg->ff_cur_has_x, 0, MAX(1u, h->n_ff_banks));
      }
      for (uint32_t i = 0; i < h->n_inits; i++) {
         const core_desc_init_t *di = &(d->inits[i]);
         uint64_t *sa = reg->state_a + di->slot;
         uint64_t *sb = reg->state_b + di->slot;
         uint64_t any_b = 0;
         for (uint32_t w = 0; w < di->nwords; w++) {
            const uint64_t wm = word_mask(di->width, w);
            switch ((core_desc_init_kind_t)di->kind) {
            case CORE_INIT_X:
            case CORE_INIT_NET_X:
               sa[w] = two_state ? 0 : wm;
               sb[w] = two_state ? 0 : wm;
               break;
            case CORE_INIT_Z:
            case CORE_INIT_STD_U:
               sa[w] = 0;
               sb[w] = two_state ? 0 : wm;
               break;
            case CORE_INIT_ZERO:
               sa[w] = 0;
               sb[w] = 0;
               break;
            case CORE_INIT_CONST:
               sa[w] = d->u64_pool[di->u64_off + w] & wm;
               sb[w] = d->u64_pool[di->u64_off + di->nwords + w] & wm;
               if (two_state) {
                  sa[w] &= ~sb[w];
                  sb[w] = 0;
               }
               break;
            }
            any_b |= sb[w];
         }
         if (any_b != 0 && di->x_bit != CORE_NO_SLOT
             && (!reg->x_bit_overflow || di->x_bit < CORE_XMASK_MAX_BITS - 1u))
            xbit_set(reg, di->x_bit);
      }
      if (reg->x_bit_overflow) {
         for (uint32_t b = 0; b < h->n_ff_banks; b++) {
            const core_desc_ff_bank_t *bk = &(d->ff_banks[b]);
            if (bk->x_bit < CORE_XMASK_MAX_BITS - 1u)
               continue;
            uint64_t acc = 0;
            for (uint32_t w = 0; w < bk->nwords; w++)
               acc |= reg->state_b[bk->state_off + w];
            if (acc != 0)
               reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit, true);
         }
         for (uint32_t l = 0; l < h->n_latch_steps; l++) {
            const core_desc_latch_t *ls = &(d->latch_steps[l]);
            if (ls->x_bit < CORE_XMASK_MAX_BITS - 1u)
               continue;
            uint64_t acc = 0;
            for (uint32_t r = 0; r < ls->wr_count; r++) {
               const core_slot_range_t *sr = &(d->slot_ranges[ls->wr_off + r]);
               for (uint32_t w = 0; w < sr->nwords; w++)
                  acc |= reg->state_b[sr->slot + w];
            }
            if (acc != 0)
               reg_unit_xbit_put(reg, reg->latch_has_x, l, ls->x_bit, true);
         }
         for (uint32_t p = 0; p < h->n_comb_parts; p++) {
            const core_desc_comb_t *cp = &(d->comb_parts[p]);
            if (cp->x_bit < CORE_XMASK_MAX_BITS - 1u)
               continue;
            uint64_t acc = 0;
            for (uint32_t r = 0; r < cp->wr_count; r++) {
               const core_slot_range_t *sr = &(d->slot_ranges[cp->wr_off + r]);
               for (uint32_t w = 0; w < sr->nwords; w++)
                  acc |= reg->state_b[sr->slot + w];
            }
            if (acc != 0)
               reg_unit_xbit_put(reg, reg->comb_has_x, p, cp->x_bit, true);
         }
      }

      // Initialise always-@* time-0 unfired guards to 1 (unfired)
      reg->dirty_astars.count = 0;
      reg->n_unfired_astars = h->n_astars;
      for (uint32_t ai = 0; ai < h->n_astars; ai++) {
         const uint32_t sl = d->astars[ai].unfired_slot;
         reg->state_a[sl] = 1;
         reg->state_b[sl] = 0;
         reg->astar_unfired[ai] = 1;
         reg->astar_mem_hit[ai] = 0;
         reg->astar_queued[ai] = 1;
         APUSH(reg->dirty_astars, ai);
      }

      // Initialise memories: 4-state memories use inverted storage
      // (stored = logical ^ wm) so zero-backed pages from xcalloc_array
      // already represent all-X in 4-state mode without faulting untouched
      // memory at reset.  2-state memories store logical values directly
      // (zero-backed pages = all 0).
      bool any_mem_written = false;
      for (uint32_t i = 0; i < h->n_mems; i++) {
         const core_desc_mem_t *dm = &(d->mems[i]);
         const bool inv = (dm->flags & CORE_IO_TWO_STATE) == 0;
         const bool ts = two_state || !inv;
         if (dm->flags & CORE_IO_INIT_TABLE) {
            const size_t ntot = (size_t)dm->depth * dm->nwords;
            const uint64_t *src_a = d->u64_pool + dm->init_u64_off;
            const uint64_t *src_b = inv ? (src_a + ntot) : NULL;
            const size_t nblks = ((size_t)dm->depth + 63u) / 64u;
            const size_t nbwords = (nblks + 63u) / 64u;
            memset(reg->mem_clean[i], 0, MAX((size_t)1, nbwords) * sizeof(uint64_t));
            memset(reg->mem_blk_wr[i], 0, MAX((size_t)1, nblks) * sizeof(uint64_t));
            bool any_x = false;
            for (uint32_t e = 0; e < dm->depth; e++) {
               uint64_t *ma = reg->mem_a[i] + (size_t)e * dm->nwords;
               uint64_t *mb = reg->mem_b[i] + (size_t)e * dm->nwords;
               const uint64_t *sa = src_a + (size_t)e * dm->nwords;
               const uint64_t *sb = src_b ? (src_b + (size_t)e * dm->nwords) : NULL;
               bool elem_clean = true;
               for (uint32_t w = 0; w < dm->nwords; w++) {
                  const uint64_t wm = word_mask(dm->width, w);
                  const uint64_t xm = inv ? wm : 0;
                  const uint64_t bw = (sb != NULL && !ts) ? (sb[w] & wm) : 0;
                  if (bw != 0) elem_clean = false;
                  ma[w] = (sa[w] & wm) ^ xm;
                  mb[w] = bw ^ xm;
               }
               if (elem_clean)
                  reg->mem_blk_wr[i][e >> 6] |= UINT64_C(1) << (e & 63u);
               else
                  any_x = true;
            }
            for (size_t bk = 0; bk < nblks; bk++) {
               const uint32_t rem = (bk + 1u == nblks && (dm->depth & 63u) != 0)
                  ? (dm->depth & 63u) : 64u;
               const uint64_t full = (rem == 64u) ? UINT64_MAX
                  : ((UINT64_C(1) << rem) - 1u);
               if ((reg->mem_blk_wr[i][bk] & full) == full)
                  reg->mem_clean[i][bk >> 6] |= UINT64_C(1) << (bk & 63u);
            }
            if (any_x && dm->x_bit != CORE_NO_SLOT
                && (!reg->x_bit_overflow || dm->x_bit < CORE_XMASK_MAX_BITS - 1u))
               reg_xbit_set(reg, dm->x_bit);
            any_mem_written = true;
         }
         else if (inv && (ts || (dm->flags & CORE_IO_INIT_ZERO))) {
            // 4-state memory running under --2state: logical 0 => stored wm
            const size_t words = (size_t)dm->depth * dm->nwords;
            if (dm->width == dm->nwords * 64u) {
               memset(reg->mem_a[i], 0xff, words * sizeof(uint64_t));
               memset(reg->mem_b[i], 0xff, words * sizeof(uint64_t));
            }
            else {
               for (uint32_t e = 0; e < dm->depth; e++) {
                  uint64_t *ma = reg->mem_a[i] + (size_t)e * dm->nwords;
                  uint64_t *mb = reg->mem_b[i] + (size_t)e * dm->nwords;
                  for (uint32_t w = 0; w < dm->nwords; w++) {
                     const uint64_t wm = word_mask(dm->width, w);
                     ma[w] = wm;
                     mb[w] = wm;
                  }
               }
            }
            any_mem_written = true;
            const size_t nblks = ((size_t)dm->depth + 63u) / 64u;
            const size_t nbwords = (nblks + 63u) / 64u;
            memset(reg->mem_clean[i], 0xff, MAX((size_t)1, nbwords) * sizeof(uint64_t));
            memset(reg->mem_blk_wr[i], 0xff, MAX((size_t)1, nblks) * sizeof(uint64_t));
            if (nblks > 0 && (dm->depth & 63u) != 0)
               reg->mem_blk_wr[i][nblks - 1u] = (UINT64_C(1) << (dm->depth & 63u)) - 1u;
            if (nbwords > 0 && (nblks & 63u) != 0)
               reg->mem_clean[i][nbwords - 1u] = (UINT64_C(1) << (nblks & 63u)) - 1u;
         }
         else if (reg->mem_touched) {
            const size_t words = (size_t)dm->depth * dm->nwords;
            memset(reg->mem_a[i], 0, words * sizeof(uint64_t));
            memset(reg->mem_b[i], 0, words * sizeof(uint64_t));
            const size_t nblks = ((size_t)dm->depth + 63u) / 64u;
            const size_t nbwords = (nblks + 63u) / 64u;
            memset(reg->mem_clean[i], 0, MAX((size_t)1, nbwords) * sizeof(uint64_t));
            memset(reg->mem_blk_wr[i], 0, MAX((size_t)1, nblks) * sizeof(uint64_t));
         }
         else if (!inv) {
            const size_t nblks = ((size_t)dm->depth + 63u) / 64u;
            const size_t nbwords = (nblks + 63u) / 64u;
            memset(reg->mem_clean[i], 0xff, MAX((size_t)1, nbwords) * sizeof(uint64_t));
            memset(reg->mem_blk_wr[i], 0xff, MAX((size_t)1, nblks) * sizeof(uint64_t));
            if (nblks > 0 && (dm->depth & 63u) != 0)
               reg->mem_blk_wr[i][nblks - 1u] = (UINT64_C(1) << (dm->depth & 63u)) - 1u;
            if (nbwords > 0 && (nblks & 63u) != 0)
               reg->mem_clean[i][nbwords - 1u] = (UINT64_C(1) << (nblks & 63u)) - 1u;
         }
      }
      reg->mem_touched = any_mem_written;

      // Resolve external V_HIER_REF read inputs (e.g. glbl.GSR) now that all
      // scopes across all top-level units have been elaborated
      for (uint32_t ei = 0; ei < h->n_ext_inputs; ei++) {
         const core_desc_ext_in_t *de = &(d->ext_inputs[ei]);
         assert(de->in_idx < h->n_inputs);
         if (reg->in_sigs[de->in_idx].sig != NULL)
            continue;
         const char *bname = desc_str(d, de->block_str);
         const char *dname = desc_str(d, de->decl_str);
         LOCAL_TEXT_BUF tb = tb_new();
         tb_printf(tb, "%s.%s", bname, dname);
         core_sig_ref_t *mref = shash_get(mgr->mat_map, tb_get(tb));
         if (mref != NULL && mref->shared != NULL) {
            reg->in_sigs[de->in_idx].sig =
               container_of(mref->shared, rt_signal_t, shared);
            reg->in_sigs[de->in_idx].offset = mref->offset;
         }
         else {
            rt_signal_t *sig = NULL;
            int32_t off = 0;
            if (rt_svcore_lookup_hier_sig(m, bname, dname, &sig, &off)) {
               reg->in_sigs[de->in_idx].sig    = sig;
               reg->in_sigs[de->in_idx].offset = off;
            }
         }
      }

      // Attach inline kernel watches on all primary inputs (BEFORE rt_svsim_reset
      // so svsim automatically marks parent nets driving core inputs as SVSIM_NET_PUB!)
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         rt_signal_t *sig = reg->in_sigs[i].sig;
         if (sig == NULL || reg->in_watches[i] != NULL)
            continue;
         sig->shared.flags |= SIG_F_EXT_READ;
         reg->watch_ctxs[i].reg    = reg;
         reg->watch_ctxs[i].in_idx = i;
         rt_watch_t *w = watch_new(m, svcore_input_watch_cb,
                                   &(reg->watch_ctxs[i]), WATCH_EVENT, 1);
         watch_set_inline_svcore(w, true);
         const bool packed = (sig->shared.flags & SIG_F_PACKED) != 0;
         const uint32_t sw = signal_width(sig);
         int w_off = packed ? 0 : reg->in_sigs[i].offset;
         int w_cnt = packed ? (int)sw : (int)d->inputs[i].width;
         if (!packed && sw > 0) {
            if (w_off < 0 || (uint32_t)w_off >= sw) {
               w_off = 0;
               w_cnt = (int)sw;
            }
            else if ((uint32_t)(w_off + w_cnt) > sw)
               w_cnt = (int)(sw - (uint32_t)w_off);
         }
         model_set_event_cb(m, sig, w_off, w_cnt, w);
         reg->in_watches[i] = w;
      }

      reg->dirty_ins.count = 0;
      memset(reg->in_dirty, 0, MAX(1u, h->n_inputs));
      memset(reg->in_event_seen, 0, MAX(1u, h->n_inputs));
      memset(reg->comb_bail, 0, MAX(1u, h->n_comb_parts) * sizeof(core_bail_state_t));
      memset(reg->latch_bail, 0, MAX(1u, h->n_latch_steps) * sizeof(core_bail_state_t));
      memset(reg->ff_bail, 0, MAX(1u, h->n_ff_banks) * sizeof(core_bail_state_t));
      memset(reg->mw_bail, 0, MAX(1u, h->n_mw_banks) * sizeof(core_bail_state_t));
      clear_change_trackers(reg);
      if (h->step_gating_ok && reg->smw > 0)
         core_smask_set_all(reg->dirty_steps, reg->smw, h->n_steps);
      else if (reg->smw > 0)
         memset(reg->dirty_steps, 0, (size_t)reg->smw * sizeof(uint64_t));
      memset(reg->clk_triggered, 0, MAX(1u, h->n_clk_domains));
      reg->triggered_clks.count = 0;
      memset(reg->arst_pending, 0, MAX(1u, h->n_arst_domains));
      reg->pending_arsts.count = 0;
      memset(reg->arst_x_triggered, 0, MAX(1u, h->n_arst_domains));
      reg->triggered_arst_x.count = 0;
      memset(reg->arst_xp_pending, 0, MAX(1u, h->n_arst_domains));
      reg->pending_arst_xp.count = 0;
      memset(reg->ff_bank_dirty, 1, MAX(1u, h->n_ff_banks));
      memset(reg->ff_bank_pending, 0, MAX(1u, h->n_ff_banks));
      reg->pending_ff_banks.count = 0;
      memset(reg->mw_bank_dirty, 1, MAX(1u, h->n_mw_banks));
      memset(reg->mw_bank_last_en, 1, MAX(1u, h->n_mw_banks));
      memset(reg->mw_bank_pending, 0, MAX(1u, h->n_mw_banks));
      reg->pending_mw_banks.count = 0;
      reg->n_dirty_banks = h->n_ff_banks + h->n_mw_banks;
      memset(reg->ff_dirty_mask, 0, sizeof(reg->ff_dirty_mask));
      reg->mw_dirty_mask = 0;
      reg->mw_last_en_mask = 0;
      if (reg->bank_mask_ok) {
         for (uint32_t b = 0; b < h->n_ff_banks; b++)
            reg->ff_dirty_mask[b >> 6] |= UINT64_C(1) << (b & 63u);
         for (uint32_t m = 0; m < h->n_mw_banks; m++) {
            reg->mw_dirty_mask |= UINT64_C(1) << m;
            reg->mw_last_en_mask |= UINT64_C(1) << m;
         }
      }
      else if (reg->bank_dyn_mask_ok) {
         memset(reg->ff_dirty_words, 0, reg->ff_mask_words * sizeof(uint64_t));
         for (uint32_t b = 0; b < h->n_ff_banks; b++)
            reg->ff_dirty_words[b >> 6] |= UINT64_C(1) << (b & 63u);
         for (uint32_t m = 0; m < h->n_mw_banks; m++) {
            reg->mw_dirty_mask |= UINT64_C(1) << m;
            reg->mw_last_en_mask |= UINT64_C(1) << m;
         }
      }
      reg->n_triggered_clks = 0;
      reg->n_pending_commits = 0;
      reg->b_epoch = 1;
      reg->b_bloom_mask = 0;
      reg->b_bloom_gen = 1;
      for (uint32_t k = 0; k < reg->tier2_n_sbs; k++) {
         reg->tier2_sbs[k].clean_epoch = 0;
         reg->tier2_sbs[k].clean_gen = 0;
      }
      memset(reg->xbit_b_epoch, 0, MAX(1u, reg->n_x_slots) * sizeof(uint64_t));
      for (uint32_t i = 0; i < h->n_comb_parts; i++) {
         uint64_t bm = 0;
         const core_desc_smask_t sm = d->comb_parts[i].dep_mask;
         for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
         reg->comb_bail[i].dep_bloom64 = bm;
      }
      for (uint32_t i = 0; i < h->n_latch_steps; i++) {
         uint64_t bm = 0;
         const core_desc_smask_t sm = d->latch_steps[i].dep_mask;
         for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
         reg->latch_bail[i].dep_bloom64 = bm;
      }
      for (uint32_t i = 0; i < h->n_ff_banks; i++) {
         uint64_t bm = 0;
         const core_desc_smask_t sm = d->ff_banks[i].dep_mask;
         for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
         reg->ff_bail[i].dep_bloom64 = bm;
      }
      for (uint32_t i = 0; i < h->n_mw_banks; i++) {
         uint64_t bm = 0;
         const core_desc_smask_t sm = d->mw_banks[i].dep_mask;
         for (uint32_t k = 0; k < sm.n_w; k++) bm |= d->u64_pool[sm.off + k];
         reg->mw_bail[i].dep_bloom64 = bm;
      }
      for (unsigned k = 0; k < 64; k++)
         reg->b_chg_ring[k] = UINT16_MAX;
      clear_prim_dom_queues(reg);
      reg->deriv_clk_ff_chg = false;
      reg->deriv_arst_ff_chg = false;
      reg->in_dirty_q = false;
      reg->in_trig_q = false;
      reg->in_commit_q = false;
      reg->in_viol_q = false;
      if (h->n_viols > 0) {
         memset(reg->comb_viol_active, 0, h->n_viols);
         memset(reg->comb_viol_saw_zero, 0, h->n_viols);
         memset(reg->comb_viol_hash, 0, h->n_viols * sizeof(uint64_t));
         memset(reg->seq_viol_hit, 0, h->n_viols);
      }
      reg->dirty = false;
      const uint32_t mt_nthreads = (uint32_t)opt_get_int(OPT_SIM_THREADS);
      const bool is_pure_vhdl_reg = reg->is_vhdl
         && (h->flags & CORE_REG_MIXED_FUSED) == 0;
      const bool mt_elig = (!mgr->verify_llvm && mt_nthreads > 1u
                            && !is_pure_vhdl_reg
                            && h->step_gating_ok
                            && (reg->bank_mask_ok || reg->bank_dyn_mask_ok)
                            && (h->n_steps >= 32u || h->n_ff_banks >= 16u));
      svcore_mt_lazy_init(&reg->mt_lazy, mt_elig);
      if (!mt_elig && reg->mt != NULL) {
         svcore_mt_reg_free(reg->mt);
         reg->mt = NULL;
      }
      else if (reg->mt_lazy.force)
         svcore_mt_init_region(mgr, jit, reg);
      else if (reg->mt != NULL)
         svcore_mt_reg_reset(reg->mt);

      // Mark writable output signals with SIG_F_REGISTER iff procedural variable
      for (uint32_t i = 0; i < h->n_outputs; i++) {
         const core_desc_io_t *io = &(d->outputs[i]);
         if ((io->flags & CORE_IO_WRITABLE) && reg->out_sigs[i].sig != NULL)
            rt_svcore_set_signal_register(reg->out_sigs[i].sig,
                                          (io->flags & CORE_IO_WR_PROC) != 0);
      }

      // Deduplicate aliased materialised signals sharing an already-published
      // output or earlier materialised rt_signal_t
      memset(reg->mat_is_alias, 0, MAX(1u, h->n_mats));
      if (h->n_mats > 0) {
         hset_t *pub_sigs = hset_new(MAX(16u, (h->n_outputs + h->n_mats) * 2));
         for (uint32_t i = 0; i < h->n_outputs; i++) {
            if (reg->out_sigs[i].sig != NULL && reg->out_sigs[i].offset == 0)
               hset_insert(pub_sigs, reg->out_sigs[i].sig);
         }
         for (uint32_t i = 0; i < h->n_mats; i++) {
            const core_desc_mat_t *dm = &(d->mats[i]);
            if (dm->flags & (CORE_MAT_WRITABLE | CORE_MAT_IS_MEM | CORE_MAT_SCALARISED))
               continue;
            rt_signal_t *sig = reg->mat_sigs[i].sig;
            if (sig == NULL || reg->mat_sigs[i].offset != 0)
               continue;
            if (hset_contains(pub_sigs, sig))
               reg->mat_is_alias[i] = 1;
            else
               hset_insert(pub_sigs, sig);
         }
         hset_free(pub_sigs);
      }

      build_pub_index(reg);

      // Identify pure 1-bit clock inputs for idle-region fast-skip
      reg->in_clk_dom_pool.count = 0;
      memset(reg->in_pure_clk, 0, MAX(1u, h->n_inputs));
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         const core_desc_io_t *io = &(d->inputs[i]);
         rt_signal_t *sig = reg->in_sigs[i].sig;
         reg->in_clk_dom_off[i] = reg->in_clk_dom_pool.count;
         reg->in_clk_dom_cnt[i] = 0;
         if (sig == NULL || io->slot == CORE_NO_SLOT || io->width != 1)
            continue;
         if (io->flags & CORE_IO_WRITABLE)
            continue;
         if (!(io->flags & CORE_IO_CLOCK) || (io->flags & CORE_IO_ASYNC_RST))
            continue;
         if ((d->hdr->flags & CORE_REG_VHDL) != 0
             || (sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC)))
            continue;
         if (!h->step_gating_ok || io->dirty_steps.n_w > 0)
            continue;
         if (io->cons_ff_count != 0 || io->cons_mw_count != 0)
            continue;
         if (reg->in_feeds_out[i] || reg->has_always_out
             || reg->has_seq_viols || reg->has_svas)
            continue;
         for (unsigned k = 0; k < reg->prim_clk_doms.count; k++) {
            const uint32_t di = reg->prim_clk_doms.items[k];
            const core_desc_clk_dom_t *cd = &(d->clk_domains[di]);
            if (cd->clk_slot == io->slot && cd->clk_bit == 0)
               APUSH(reg->in_clk_dom_pool, di);
         }
         reg->in_clk_dom_cnt[i] = reg->in_clk_dom_pool.count - reg->in_clk_dom_off[i];
         reg->in_pure_clk[i] = 1;
      }
      if (reg->has_svas) {
         memset(reg->sva_sticky_dis, 0, h->n_svas);
         memset(reg->sva_clk_pending, 0, MAX(1u, h->n_clk_domains));
         reg->sva_pend_clks.count = 0;
         reg->in_sva_pend_q = false;
         reg->sva_shadow_time = UINT64_MAX;
      }
   }

   mgr->dirty_regs.count = 0;
   mgr->trig_regs.count = 0;
   mgr->commit_regs.count = 0;
   mgr->viol_regs.count = 0;
   mgr->sva_pend_regs.count = 0;
   mgr->sva_wakes.count = 0;
   mgr->any_dirty = false;
   mgr->any_trigs = false;
   mgr->any_commits = false;
   mgr->any_viol_pending = false;
   mgr->any_sva_pending = false;
}

static bool slot_differs_from_init(const core_rt_region_t *reg, uint32_t sn_idx)
{
   const core_desc_astar_sens_t *sn = &(reg->d.astar_sens[sn_idx]);
   const uint64_t *sa = reg->state_a + sn->slot;
   const uint64_t *sb = reg->state_b + sn->slot;
   if (reg->astar_init_a != NULL) {
      const uint32_t ii = reg->astar_in_idx[sn_idx];
      if (ii != CORE_NO_SLOT && reg->in_sigs[ii].sig != NULL) {
         if (reg->mgr->in_reset) {
            const rt_signal_t *sig = reg->in_sigs[ii].sig;
            if (!rt_model_has_init_event(reg->mgr->model, sig))
               return false;
            const core_desc_io_t *io = &(reg->d.inputs[ii]);
            const bool is_2s = reg->two_state_mode
               || (io->flags & CORE_IO_TWO_STATE) != 0
               || (sig->shared.flags & (SIG_F_TWO_STATE | SIG_F_PACKED2)) != 0;
            for (uint32_t w = 0; w < sn->nwords; w++) {
               const uint64_t wm = word_mask(sn->width, w);
               if (is_2s ? ((sa[w] & wm) != 0) : ((~sb[w] & wm) != 0))
                  return true;
            }
            return false;
         }
         if (reg->in_event_seen[ii]) {
            // A kernel process which gives the net a value with no 0 or
            // 1 bit in the first delta cycle at time zero, such as the x
            // of a variable output port no process has written yet, runs
            // before the kernel processes waiting for the net start: no
            // always @ block in the kernel sees it (as svsim_t0_unknown)
            unsigned deltas;
            if (model_now(reg->mgr->model, &deltas) != 0 || deltas != 0)
               return true;
            const core_desc_io_t *io = &(reg->d.inputs[ii]);
            const rt_signal_t *sig = reg->in_sigs[ii].sig;
            const bool is_2s = reg->two_state_mode
               || (io->flags & CORE_IO_TWO_STATE) != 0
               || (sig->shared.flags & (SIG_F_TWO_STATE | SIG_F_PACKED2)) != 0;
            for (uint32_t w = 0; w < sn->nwords; w++) {
               const uint64_t wm = word_mask(sn->width, w);
               if (is_2s ? ((sa[w] & wm) != 0) : ((~sb[w] & wm) != 0))
                  return true;
            }
            return false;
         }
         const uint32_t off = reg->astar_init_off[sn_idx];
         for (uint32_t w = 0; w < sn->nwords; w++) {
            const uint64_t wm = word_mask(sn->width, w);
            if ((sa[w] & wm) != reg->astar_init_a[off + w]
                || (sb[w] & wm) != reg->astar_init_b[off + w])
               return true;
         }
         return false;
      }
   }
   const bool ts = reg->two_state_mode;
   if (sn->init_kind == CORE_INIT_NET_X) {
      if (reg->mgr->in_reset || reg->astar_init_a == NULL) {
         // The first value of a driven net is an event only if a bit is
         // 0 or 1 (1 in two-state, where x and z read as 0)
         for (uint32_t w = 0; w < sn->nwords; w++) {
            const uint64_t wm = word_mask(sn->width, w);
            if (ts ? ((sa[w] & wm) != 0) : ((~sb[w] & wm) != 0))
               return true;
         }
         return false;
      }
      // After time zero any change from the value it had then
      const uint32_t off = reg->astar_init_off[sn_idx];
      for (uint32_t w = 0; w < sn->nwords; w++) {
         const uint64_t wm = word_mask(sn->width, w);
         if ((sa[w] & wm) != reg->astar_init_a[off + w]
             || (sb[w] & wm) != reg->astar_init_b[off + w])
            return true;
      }
      return false;
   }
   for (uint32_t w = 0; w < sn->nwords; w++) {
      const uint64_t wm = word_mask(sn->width, w);
      uint64_t ea = 0, eb = 0;
      switch ((core_desc_init_kind_t)sn->init_kind) {
      case CORE_INIT_X:
      case CORE_INIT_NET_X:
         ea = ts ? 0 : wm;
         eb = ts ? 0 : wm;
         break;
      case CORE_INIT_Z:
      case CORE_INIT_STD_U:
         ea = 0;
         eb = ts ? 0 : wm;
         break;
      case CORE_INIT_ZERO:
         ea = 0;
         eb = 0;
         break;
      case CORE_INIT_CONST:
         ea = reg->d.u64_pool[sn->u64_off + w] & wm;
         eb = reg->d.u64_pool[sn->u64_off + sn->nwords + w] & wm;
         if (ts) {
            ea &= ~eb;
            eb = 0;
         }
         break;
      }
      if ((sa[w] & wm) != ea || (sb[w] & wm) != eb)
         return true;
   }
   return false;
}

static void queue_all_unfired_astars(core_rt_region_t *reg)
{
   const uint32_t n = reg->d.hdr->n_astars;
   for (uint32_t ai = 0; ai < n; ai++) {
      if (reg->astar_unfired[ai] && !reg->astar_queued[ai]) {
         reg->astar_queued[ai] = 1;
         APUSH(reg->dirty_astars, ai);
      }
   }
}

static bool check_unfired_astars(core_rt_region_t *reg,
                                 const uint32_t *clocked_banks,
                                 uint32_t n_clocked)
{
   const unsigned n = reg->dirty_astars.count;
   if (likely(n == 0))
      return false;
   reg->dirty_astars.count = 0;

   const core_desc_view_t *d = &(reg->d);
   bool any = false;
   for (unsigned i = 0; i < n; i++) {
      const uint32_t ai = reg->dirty_astars.items[i];
      reg->astar_queued[ai] = 0;
      if (!reg->astar_unfired[ai])
         continue;
      const core_desc_astar_t *as = &(d->astars[ai]);
      bool triggered = reg->astar_mem_hit[ai] != 0;
      for (uint32_t k = 0; k < as->sens_count && !triggered; k++) {
         const uint32_t sn_idx = as->sens_off + k;
         const core_desc_astar_sens_t *sn = &(d->astar_sens[sn_idx]);
         if (slot_differs_from_init(reg, sn_idx)) {
            triggered = true;
            break;
         }
         if (n_clocked > 0 && sn->multi_nba_bank != CORE_NO_SLOT) {
            for (uint32_t cb = 0; cb < n_clocked; cb++) {
               if (clocked_banks[cb] == sn->multi_nba_bank) {
                  triggered = true;
                  break;
               }
            }
            if (triggered)
               break;
         }
      }
      if (triggered) {
         reg->state_a[as->unfired_slot] = 0;
         reg->astar_unfired[ai] = 0;
         reg->astar_mem_hit[ai] = 0;
         reg->n_unfired_astars--;
         if (d->hdr->step_gating_ok)
            desc_smask_or(reg->dirty_steps, d->u64_pool, as->dirty_steps);
         mark_dirty_banks(reg, as->cons_ff_off, as->cons_ff_count,
                          as->cons_mw_off, as->cons_mw_count);
         if (as->flags & CORE_CHG_FEEDS_OUT)
            reg->out_pub_dirty = true;
         if (as->flags & CORE_CHG_FEEDS_DCLK)
            reg->deriv_clk_step_chg = true;
         if (as->flags & CORE_CHG_FEEDS_DARST)
            reg->deriv_arst_step_chg = true;
         any = true;
      }
   }
   return any;
}

typedef struct {
   bool  first;
   bool *progress;
} core_reset_arg_t;

static void core_sva_init_hist_preinput(core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;

   // Before primary inputs are ingested from the parent scope, seed 4-state
   // input slots to X (matching the reset-time value of $sampled.<port> in
   // the kernel before $postponed_a runs) and evaluate comb steps so any
   // combinational $past(expr) sees the exact pre-input reset state.
   if (!reg->two_state_mode) {
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         const core_desc_io_t *io = &(d->inputs[i]);
         if (io->slot == CORE_NO_SLOT || (io->flags & CORE_IO_TWO_STATE) != 0)
            continue;
         uint64_t *sa = reg->state_a + io->slot;
         uint64_t *sb = reg->state_b + io->slot;
         for (uint32_t w = 0; w < io->nwords; w++) {
            const uint64_t wm = word_mask(io->width, w);
            sa[w] = wm;
            sb[w] = wm;
         }
         update_input_xbit(reg, i, true);
      }
   }

   eval_region_steps(reg, !reg->two_state_mode, true);

   for (uint32_t hi = 0; hi < h->n_sva_hists; hi++) {
      const core_desc_sva_hist_t *dh = &(d->sva_hists[hi]);
      const uint64_t wm = width_mask64(dh->width);
      uint64_t ha = 0, hb = 0;
      if (dh->flags & CORE_SVA_HF_ARG_CONST) {
         ha = dh->arg_const_a & wm;
         hb = dh->arg_const_b & wm;
      }
      else if (dh->arg_slot != CORE_NO_SLOT) {
         ha = reg->state_a[dh->arg_slot] & wm;
         hb = reg->state_b[dh->arg_slot] & wm;
      }
      if (reg->two_state_mode) {
         ha &= ~hb;
         hb = 0;
      }

      const uint32_t off = reg->sva_hbuf_off[hi];
      const uint32_t dep = MAX(1u, dh->depth);
      for (uint32_t k = 0; k < dep; k++) {
         reg->sva_hbuf_a[off + k] = ha;
         reg->sva_hbuf_b[off + k] = hb;
      }

      if (dh->out_slot != CORE_NO_SLOT) {
         reg->state_a[dh->out_slot] = ha;
         reg->state_b[dh->out_slot] = hb;
         if (dh->out_x_bit != CORE_NO_SLOT) {
            reg_xbit_put(reg, dh->out_x_bit, hb != 0);
            bump_xbit_b_epoch(reg, dh->out_x_bit);
         }
      }
   }

   if (h->step_gating_ok && reg->smw > 0)
      core_smask_set_all(reg->dirty_steps, reg->smw, h->n_steps);
}

static bool core_eval_reset_inner(rt_model_t *m, rt_svcore_mgr_t *mgr, void *arg)
{
   core_reset_arg_t *ra = arg;
   mgr->in_reset = true;

   for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
      core_rt_region_t *reg = mgr->regions.items[ri];
      const core_desc_hdr_t *h = reg->d.hdr;

      if ((h->flags & CORE_REG_VHDL) != 0 && reg->vhdl_mode == VHDL_MODE_B) {
         reg->dirty_ins.count = 0;
         memset(reg->in_dirty, 0, MAX(1u, h->n_inputs));
         memset(reg->in_event_seen, 0, MAX(1u, h->n_inputs));
         reg->dirty = false;
         continue;
      }

      if (ra->first && reg->has_svas && h->n_sva_hists > 0)
         core_sva_init_hist_preinput(reg);

      bool in_changed = false;
      for (uint32_t i = 0; i < h->n_inputs; i++) {
         if (ingest_one_input(reg, i))
            in_changed = true;
      }
      reg->dirty_ins.count = 0;
      memset(reg->in_dirty, 0, MAX(1u, h->n_inputs));
      memset(reg->in_event_seen, 0, MAX(1u, h->n_inputs));
      reg->dirty = false;

      if (ra->first || in_changed) {
         // Always evaluate reset passes in exact 4-state mode (unless --2state)
         // to establish exact state_b & has_x invariants for every step.
         if (unlikely(reg->n_unfired_astars > 0)) {
            queue_all_unfired_astars(reg);
            (void)check_unfired_astars(reg, NULL, 0);
         }
         eval_region_steps(reg, !reg->two_state_mode, true);
         if ((h->flags & CORE_REG_VHDL) != 0 && reg->vhdl_mode == VHDL_MODE_CORE
             && (reg->vhdl_trap_pending
                 || __atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE))) {
            vhdl_core_demote(m, reg);
            continue;
         }
         while (unlikely(reg->dirty_astars.count > 0)
                && check_unfired_astars(reg, NULL, 0))
            eval_region_steps(reg, !reg->two_state_mode, !h->step_gating_ok);
         note_comb_viols_eval(reg);
         if (publish_region_outputs(m, reg, true))
            *(ra->progress) = true;
      }
   }

   mgr->any_dirty = false;
   mgr->in_reset = false;
   return true;
}

bool rt_svcore_eval_reset(rt_model_t *m, rt_svcore_mgr_t *mgr, bool first,
                          bool *progress)
{
   if (mgr == NULL || mgr->regions.count == 0)
      return true;
   core_reset_arg_t ra = { .first = first, .progress = progress };
   return core_run_guarded(m, mgr, core_eval_reset_inner, &ra);
}

static uint8_t read_sig_last_bit4(const rt_signal_t *sig, int32_t sig_off,
                                  uint32_t width, uint32_t bit, bool two_state)
{
   uint8_t v = read_raw_sig_bit4(sig, sig_off, width, bit, true);
   if (two_state) {
      uint8_t a = v & 1u, b = (v >> 1) & 1u;
      a &= ~b;
      v = a;
   }
   return v;
}

void rt_svcore_mark_reset_edges(rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
      core_rt_region_t *reg = mgr->regions.items[ri];
      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;

      if ((h->flags & CORE_REG_VHDL) != 0 && reg->vhdl_mode == VHDL_MODE_B)
         continue;

      if (reg->astar_init_a != NULL) {
         for (uint32_t s = 0; s < h->n_astar_sens; s++) {
            if (!astar_sens_snapshot(reg, s))
               continue;
            const core_desc_astar_sens_t *sn = &(d->astar_sens[s]);
            const uint32_t off = reg->astar_init_off[s];
            for (uint32_t w = 0; w < sn->nwords; w++) {
               const uint64_t wm = word_mask(sn->width, w);
               reg->astar_init_a[off + w] = reg->state_a[sn->slot + w] & wm;
               reg->astar_init_b[off + w] = reg->state_b[sn->slot + w] & wm;
            }
         }
      }

      for (uint32_t i = 0; i < h->n_clk_domains; i++) {
         const core_desc_clk_dom_t *cd = &(d->clk_domains[i]);
         const uint8_t cur = (cd->is_derived & CORE_DOM_DERIVED)
            ? read_state_bit4(reg, cd->clk_slot, cd->clk_bit)
            : read_prim_dom_in_bit4(reg, reg->clk_dom_in[i],
                                    cd->clk_slot, cd->clk_bit);
         reg->prev_clk[i] = cur;

         bool has_init_edge = false;
         uint8_t init_v = cur;
         if (cd->is_derived & CORE_DOM_COMB_INIT) {
            // x (0 in two-state) to the first value of the derived net;
            // through an inversion its two-state start is 1 at the source
            init_v = (reg->two_state_mode
                      || (cd->is_derived & CORE_DOM_TWO_STATE))
               ? ((cd->is_derived & CORE_DOM_INIT_INV) ? 1u : 0u) : 3u;
            has_init_edge = (cur != init_v);
         }
         else if (cd->is_derived & CORE_DOM_DERIVED)
            ;
         else {
            const core_dom_in_t di = reg->clk_dom_in[i];
            if (di.in_idx >= 0) {
               const rt_signal_t *sig = reg->in_sigs[di.in_idx].sig;
               if (sig != NULL && rt_model_has_init_event(mgr->model, sig)) {
                  const core_desc_io_t *io = &(d->inputs[di.in_idx]);
                  init_v = read_sig_last_bit4(sig, reg->in_sigs[di.in_idx].offset,
                                              io->width, di.bit, false);
                  has_init_edge = (cur != init_v);
               }
            }
         }
         if (has_init_edge
             && is_clk_edge(init_v, cur, (core_edge_t)cd->clk_edge,
                            cd->is_derived)) {
            if (!reg->clk_triggered[i]) {
               reg->clk_triggered[i] = 1;
               APUSH(reg->triggered_clks, i);
               reg->n_triggered_clks++;
               mgr_enqueue_trig(reg);
            }
         }
      }
      for (unsigned gi = 0; gi < reg->deriv_clk_wgrps.count; gi++) {
         core_clk_wgrp_t *wg = &(reg->deriv_clk_wgrps.items[gi]);
         wg->prev_a = reg->state_a[wg->word_slot];
         wg->prev_b = reg->state_b[wg->word_slot];
      }
      for (unsigned gi = 0; gi < reg->deriv_arst_wgrps.count; gi++) {
         core_clk_wgrp_t *wg = &(reg->deriv_arst_wgrps.items[gi]);
         wg->prev_a = reg->state_a[wg->word_slot];
         wg->prev_b = reg->state_b[wg->word_slot];
      }
      for (uint32_t i = 0; i < h->n_arst_domains; i++) {
         const core_desc_arst_dom_t *ad = &(d->arst_domains[i]);
         const uint8_t cur = (ad->is_derived & CORE_DOM_DERIVED)
            ? read_state_bit4(reg, ad->rst_slot, ad->rst_bit)
            : read_prim_dom_in_bit4(reg, reg->arst_dom_in[i],
                                    ad->rst_slot, ad->rst_bit);
         reg->prev_rst[i] = cur;

         bool has_init_edge = false;
         uint8_t init_v = cur;
         if (ad->is_derived & CORE_DOM_DERIVED) {
            if (ad->is_derived & CORE_DOM_COMB_INIT) {
               init_v = (reg->two_state_mode
                         || (ad->is_derived & CORE_DOM_TWO_STATE)) ? 0u : 3u;
               has_init_edge = (cur != init_v);
            }
         }
         else {
            const core_dom_in_t di = reg->arst_dom_in[i];
            if (di.in_idx >= 0) {
               const rt_signal_t *sig = reg->in_sigs[di.in_idx].sig;
               if (sig != NULL && rt_model_has_init_event(mgr->model, sig)) {
                  const core_desc_io_t *io = &(d->inputs[di.in_idx]);
                  init_v = read_sig_last_bit4(sig, reg->in_sigs[di.in_idx].offset,
                                              io->width, di.bit, false);
                  has_init_edge = (cur != init_v);
               }
            }
         }
         if (!has_init_edge && (h->flags & CORE_REG_VHDL) != 0
             && reg->vhdl_mode == VHDL_MODE_CORE) {
            if ((ad->rst_edge == CORE_EDGE_POS && cur == 1u)
                || (ad->rst_edge == CORE_EDGE_NEG && cur == 0u)) {
               if (!reg->arst_pending[i]) {
                  reg->arst_pending[i] = 1;
                  APUSH(reg->pending_arsts, i);
                  reg->n_pending_commits++;
                  mgr_enqueue_commit(reg);
               }
            }
         }
         if (has_init_edge) {
            if (is_arst_active_edge(init_v, cur, (core_edge_t)ad->rst_edge)) {
               if (!reg->arst_pending[i]) {
                  reg->arst_pending[i] = 1;
                  APUSH(reg->pending_arsts, i);
                  reg->n_pending_commits++;
                  mgr_enqueue_commit(reg);
               }
            }
            else if (is_arst_x_edge(init_v, cur, (core_edge_t)ad->rst_edge)) {
               if (!reg->arst_x_triggered[i]) {
                  reg->arst_x_triggered[i] = 1;
                  APUSH(reg->triggered_arst_x, i);
                  reg->n_triggered_clks++;
                  mgr_enqueue_trig(reg);
               }
            }
         }
      }

      reg->dirty_ins.count = 0;
      memset(reg->in_dirty, 0, MAX(1u, h->n_inputs));
      memset(reg->in_event_seen, 0, MAX(1u, h->n_inputs));
      clear_prim_dom_queues(reg);
      reg->deriv_clk_ff_chg = false;
      reg->deriv_arst_ff_chg = false;
      reg->in_dirty_q = false;
      reg->dirty = false;

      if (reg->has_svas) {
         reg->sva_shadow_time = UINT64_MAX;
         core_sva_snapshot_preponed(mgr->model, reg);
      }
   }
   mgr->dirty_regs.count = 0;
   mgr->any_dirty = false;
   mgr->any_trigs = (mgr->trig_regs.count > 0);
   mgr->any_commits = (mgr->commit_regs.count > 0);
}

////////////////////////////////////////////////////////////////////////////////
// Active & NBA Delta-Cycle Execution

bool rt_svcore_has_dirty(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL && mgr->any_dirty;
}

bool rt_svcore_has_update_dirty(const rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL)
      return false;
   if (unlikely(mgr->pending_vhdl_bridges_sv_dst > 0))
      return true;
   if (!mgr->any_dirty)
      return false;
   for (unsigned i = 0; i < mgr->dirty_regs.count; i++) {
      const core_rt_region_t *reg = mgr->dirty_regs.items[i];
      if ((reg->d.hdr->flags & CORE_REG_VHDL) == 0)
         return true;
   }
   return false;
}

bool rt_svcore_has_pending(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL
      && (mgr->any_dirty || mgr->any_trigs
          || mgr->pending_vhdl_bridges.count > 0);
}

bool rt_svcore_has_commits(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL && mgr->any_commits;
}

bool rt_svcore_has_viols(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL && mgr->any_viol_pending;
}

bool rt_svcore_has_sva_pend(const rt_svcore_mgr_t *mgr)
{
   return mgr != NULL && mgr->any_sva_pending;
}

static bool core_eval_svas_inner(rt_model_t *m, rt_svcore_mgr_t *mgr, void *arg)
{
   (void)arg;
   const unsigned n = mgr->sva_pend_regs.count;
   for (unsigned ri = 0; ri < n; ri++) {
      core_rt_region_t *reg = mgr->sva_pend_regs.items[ri];
      reg->in_sva_pend_q = false;
      if (reg->sva_pend_clks.count == 0)
         continue;

      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;
      core_sva_snapshot_preponed(m, reg);

      bool hist_dirtied = false;

      for (unsigned ci = 0; ci < reg->sva_pend_clks.count; ci++) {
         const uint32_t cd = reg->sva_pend_clks.items[ci];
         reg->sva_clk_pending[cd] = 0;
         const uint32_t lo = reg->cd_sva_off[cd];
         const uint32_t hi = lo + reg->cd_sva_cnt[cd];
         for (uint32_t k = lo; k < hi; k++) {
            const uint32_t si = reg->cd_sva_pool[k];
            const uint64_t leaf_mask = reg->sva_preponed_mask[si];

            int disable_val = 0;
            if (d->svas[si].flags & CORE_SVA_F_HAS_DIS) {
               const bool live_dis = core_sva_read_live_dis(reg, si);
               const uint8_t sticky = reg->sva_sticky_dis[si];
               reg->sva_sticky_dis[si] = 0;
               disable_val = live_dis ? 1 : (sticky ? 2 : 0);
            }

            // Shift any $past/$rose/$fell/$stable/$changed history slots
            if (reg->sva_hist_cnt != NULL && reg->sva_hist_cnt[si] > 0) {
               const uint32_t hlo = reg->sva_hist_off[si];
               const uint32_t hhi = hlo + reg->sva_hist_cnt[si];
               for (uint32_t hk = hlo; hk < hhi; hk++) {
                  const uint32_t hid = reg->sva_hist_pool[hk];
                  if (!reg->sva_preponed_hgate[hid])
                     continue;
                  const core_desc_sva_hist_t *dh = &(d->sva_hists[hid]);
                  const uint32_t dep = MAX(1u, dh->depth);
                  const uint32_t boff = reg->sva_hbuf_off[hid];
                  for (uint32_t j = dep - 1u; j > 0; j--) {
                     reg->sva_hbuf_a[boff + j] = reg->sva_hbuf_a[boff + j - 1u];
                     reg->sva_hbuf_b[boff + j] = reg->sva_hbuf_b[boff + j - 1u];
                  }
                  reg->sva_hbuf_a[boff] = reg->sva_preponed_ha[hid];
                  reg->sva_hbuf_b[boff] = reg->sva_preponed_hb[hid];

                  const uint64_t new_a = reg->sva_hbuf_a[boff + dep - 1u];
                  const uint64_t new_b = reg->sva_hbuf_b[boff + dep - 1u];
                  if (dh->out_slot != CORE_NO_SLOT
                      && (reg->state_a[dh->out_slot] != new_a
                          || reg->state_b[dh->out_slot] != new_b)) {
                     const bool b_chg = (reg->state_b[dh->out_slot] != new_b);
                     reg->state_a[dh->out_slot] = new_a;
                     reg->state_b[dh->out_slot] = new_b;
                     if (b_chg && dh->out_x_bit != CORE_NO_SLOT) {
                        reg_xbit_put(reg, dh->out_x_bit, new_b != 0);
                        bump_xbit_b_epoch(reg, dh->out_x_bit);
                     }
                     if (h->step_gating_ok && dh->dirty_steps.n_w > 0)
                        desc_smask_or(reg->dirty_steps, d->u64_pool,
                                      dh->dirty_steps);
                     hist_dirtied = true;
                  }
               }
            }

            sva_t *sva = reg->sva_objs[si];
            if (unlikely(sva == NULL))
               continue;

            const bool quiet_hit = (reg->sva_has_quiet[si]
               && leaf_mask < (UINT64_C(1) << SVA_QUIET_MAX_LEAVES)
               && ((reg->sva_quiet_bits[si][leaf_mask >> 6]
                    >> (leaf_mask & 63u)) & 1u));
            if (reg->sva_armed[si] == 0
                && (disable_val == 1 || quiet_hit)) {
               sva_account_outcome(
                  sva, sva_quiet_outcome(sva, leaf_mask, disable_val), 1);
               continue;
            }

            bool need_action = false;
            if (likely(reg->sva_use_dfa[si]))
               need_action = sva_dfa_tick_engine(sva, leaf_mask, disable_val);
            else {
               (void)sva_tick(sva, leaf_mask, disable_val);
               need_action = sva_has_action(sva);
            }

            if (unlikely(need_action) && reg->sva_procs[si] != NULL)
               APUSH(mgr->sva_wakes, reg->sva_procs[si]);
         }
      }
      reg->sva_pend_clks.count = 0;

      if (hist_dirtied)
         (void)eval_region_steps(reg, false, !h->step_gating_ok);
   }
   mgr->sva_pend_regs.count = 0;
   mgr->any_sva_pending = false;
   return true;
}

void rt_svcore_eval_svas(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->any_sva_pending)
      return;

   mgr->sva_wakes.count = 0;
   (void)core_run_guarded(m, mgr, core_eval_svas_inner, NULL);
   if (mgr->sva_wakes.count > 0) {
      model_svsim_wake_sva_procs(m, mgr->sva_wakes.items,
                                 mgr->sva_wakes.count);
      mgr->sva_wakes.count = 0;
   }
}

void rt_svcore_check_violations(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   (void)m;
   if (mgr == NULL || !mgr->any_viol_pending)
      return;

   for (unsigned ri = 0; ri < mgr->viol_regs.count; ri++) {
      core_rt_region_t *reg = mgr->viol_regs.items[ri];
      reg->in_viol_q = false;
      const core_desc_view_t *d = &(reg->d);
      const uint32_t nv = d->hdr->n_viols;
      for (uint32_t vi = 0; vi < nv; vi++) {
         const core_desc_viol_t *vl = &(d->viols[vi]);
         if (vl->flags & CORE_VIOL_F_IS_SEQ) {
            if (reg->seq_viol_hit[vi]) {
               reg->seq_viol_hit[vi] = 0;
               sv_report_warning(viol_message(vl));
            }
         }
         else {
            const bool cur = (vl->flags & CORE_VIOL_F_COND_CONST1)
               || viol_slot_def1(reg, vl->cond_slot);
            if (!cur) {
               reg->comb_viol_active[vi] = 0;
               reg->comb_viol_saw_zero[vi] = 0;
            }
            else {
               const uint64_t h = hash_viol_sens(reg, vl);
               if (!reg->comb_viol_active[vi]
                   || reg->comb_viol_saw_zero[vi]
                   || h != reg->comb_viol_hash[vi]) {
                  sv_report_warning(viol_message(vl));
               }
               reg->comb_viol_active[vi] = 1;
               reg->comb_viol_saw_zero[vi] = 0;
               reg->comb_viol_hash[vi] = h;
            }
         }
      }
   }
   mgr->viol_regs.count = 0;
   mgr->any_viol_pending = false;
}

static bool core_commit_inner(rt_model_t *m, rt_svcore_mgr_t *mgr, void *arg);

static bool core_eval_inner(rt_model_t *m, rt_svcore_mgr_t *mgr, void *arg)
{
   const svcore_slot_t slot = (svcore_slot_t)(uintptr_t)arg;

   // Drain queued IEEE 1076 next-delta VHDL bridge updates at the start of
   // delta d+1 before sampling clocks or running Phase A.
   if (unlikely(mgr->pending_vhdl_bridges.count > 0))
      svcore_drain_pending_vhdl_bridges(m, mgr, slot);

   // In the process slot, sample clock domains triggered during this delta's
   // update phase (or deferred from the previous delta's process slot) BEFORE
   // ingesting blocking-assignment changes made during this delta's processes.
   // Any new clock edges detected in Phase A below stay in trig_regs and will
   // be sampled in the next delta cycle, matching kernel always @(posedge),
   // svsim (trig_cur/trig_next), and dynamic SV pollers.
   if (slot == SVCORE_SLOT_PROCESS && mgr->trig_regs.count > 0) {
      if (unlikely(mgr->has_vhdl_regs)) {
         unsigned keep = 0;
         for (unsigned ti = 0; ti < mgr->trig_regs.count; ti++) {
            core_rt_region_t *reg = mgr->trig_regs.items[ti];
            const bool pure_vhdl_core = reg->is_vhdl
               && (reg->d.hdr->flags & CORE_REG_MIXED_FUSED) == 0
               && reg->vhdl_mode == VHDL_MODE_CORE;
            if (pure_vhdl_core) {
               mgr->trig_regs.items[keep++] = reg;
               continue;
            }
            const bool mixed_vhdl_core = reg->is_vhdl
               && (reg->d.hdr->flags & CORE_REG_MIXED_FUSED) != 0
               && reg->has_vhdl_clk_dom
               && reg->vhdl_mode == VHDL_MODE_CORE;
            if (mixed_vhdl_core) {
               if (reg->n_triggered_clks > 0)
                  sample_triggered_clks_mixed(reg, false);
               if (reg->n_triggered_clks > 0) {
                  mgr->trig_regs.items[keep++] = reg;
                  continue;
               }
               reg->in_trig_q = false;
               continue;
            }
            reg->in_trig_q = false;
            if (reg->is_vhdl && reg->vhdl_mode == VHDL_MODE_B) {
               reg->n_triggered_clks = 0;
               reg->triggered_clks.count = 0;
               continue;
            }
            if (reg->n_triggered_clks > 0)
               sample_triggered_clks(reg);
         }
         mgr->trig_regs.count = keep;
      }
      else {
         for (unsigned ti = 0; ti < mgr->trig_regs.count; ti++) {
            core_rt_region_t *reg = mgr->trig_regs.items[ti];
            reg->in_trig_q = false;
            if (reg->n_triggered_clks > 0)
               sample_triggered_clks(reg);
         }
         mgr->trig_regs.count = 0;
      }
   }

   // Phase A: settle all dirty regions (including core->core cascades such as
   // clock generators feeding downstream core regions).
   for (unsigned pass = 0; pass < 16 && mgr->dirty_regs.count > 0; pass++) {
      bool any_eval = false;
      const unsigned n = mgr->dirty_regs.count;
      core_rt_region_t *sbuf[32];
      core_rt_region_t **batch = n <= 32 ? sbuf
         : xmalloc_array(n, sizeof(core_rt_region_t *));
      memcpy(batch, mgr->dirty_regs.items, n * sizeof(core_rt_region_t *));
      mgr->dirty_regs.count = 0;

      for (unsigned bi = 0; bi < n; bi++) {
         if (unlikely(core_trap_hit)) {
            if (batch != sbuf)
               free(batch);
            mgr->any_dirty = (mgr->dirty_regs.count > 0);
            mgr->any_trigs = (mgr->trig_regs.count > 0);
            return false;
         }
         core_rt_region_t *reg = batch[bi];
         reg->in_dirty_q = false;
         if (!reg->dirty)
            continue;
         if ((reg->d.hdr->flags & CORE_REG_VHDL) != 0
             && reg->vhdl_mode == VHDL_MODE_B) {
            reg->dirty = false;
            continue;
         }

         // CORE_REG_VHDL skips pre-procq SVCORE_SLOT_UPDATE so external VHDL
         // processes in procq observe delta-k old values of DUT outputs.
         if (slot == SVCORE_SLOT_UPDATE
             && (reg->d.hdr->flags & CORE_REG_VHDL) != 0) {
            mgr_enqueue_dirty(reg);
            continue;
         }

         reg->dirty = false;
         any_eval = true;

         // Fast-skip idle region woken solely by a pure 1-bit clock toggle
         if (reg->dirty_ins.count == 1
             && !reg->bridge_in_dirty
             && !reg->vhdl_post_ff_dirty
             && !reg_has_dirty_banks(reg)
             && !(reg->mt != NULL && reg->mt->has_presampled)
             && reg->n_triggered_clks == 0
             && !core_smask_any(reg->dirty_steps, reg->smw)) {
            const uint32_t idx = reg->dirty_ins.items[0];
            if (likely(reg->in_pure_clk[idx])) {
               const core_desc_io_t *io = &(reg->d.inputs[idx]);
               const core_sig_bind_t *sb = &(reg->in_sigs[idx]);
               const bool is_vhdl = unlikely(reg->is_vhdl)
                  && (io->flags & CORE_IO_SV_SIG) == 0;
               if (unlikely(is_vhdl && reg->vhdl_mode == VHDL_MODE_CORE
                            && !reg->two_state_mode
                            && vhdl_sig_raw_tier_b(m, sb->sig, sb->offset,
                                                   io->width, CORE_VS_STD_LOGIC))) {
                  vhdl_core_demote(m, reg);
                  continue;
               }
               if (unlikely(is_vhdl && reg->vhdl_in_held != NULL
                            && reg->vhdl_in_held[idx])) {
                  reg->vhdl_in_held[idx] = 0;
                  vhdl_slot_9s_ext_clear(reg, io->slot, io->nwords);
                  if (!vhdl_xbit_tracked(reg, io->x_bit)
                      && reg->n_9s_ext_untracked > 0)
                     reg->n_9s_ext_untracked--;
                  if (reg->n_9s_ext_units > 0)
                     reg->n_9s_ext_units--;
                  if (io->x_bit != CORE_NO_SLOT)
                     reg_9s_ext_clear(reg, io->x_bit);
               }
               reg->dirty_ins.count = 0;
               reg->in_dirty[idx] = 0;
               uint8_t raw = sb->sig->shared.data[sb->offset];
               uint8_t v;
               if ((sb->sig->shared.flags & SIG_F_STD_LOGIC) != 0
                   || (is_vhdl && (io->flags & (CORE_IO_TWO_STATE | CORE_IO_SCALAR_INT)) == 0)) {
                  static const uint8_t std_map_sv[9]   = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
                  static const uint8_t std_map_vhdl[9] = { 2, 3, 0, 1, 3, 3, 0, 1, 3 };
                  const uint8_t *sm = is_vhdl ? std_map_vhdl : std_map_sv;
                  v = raw < 9 ? sm[raw] : 3;
               }
               else
                  v = raw & 3u;
               uint64_t av = v & 1u;
               uint64_t bv = (v >> 1) & 1u;
               if (reg->two_state_mode || (io->flags & CORE_IO_TWO_STATE) != 0) {
                  av &= ~bv;
                  bv = 0;
               }
               const uint8_t cur4 = (uint8_t)((bv << 1) | av);
               if (unlikely(is_vhdl && (reg->state_a[io->slot] != av
                                        || reg->state_b[io->slot] != bv)))
                  vhdl_mark_delta_chg_in(reg, idx);
               reg->state_a[io->slot] = av;
               if (unlikely(reg->state_b[io->slot] != bv)) {
                  reg->state_b[io->slot] = bv;
                  update_input_xbit(reg, idx, bv != 0);
                  if (is_vhdl && io->x_bit != CORE_NO_SLOT) {
                     if (bv != 0) reg_9s_set(reg, io->x_bit);
                     else         reg_9s_clear(reg, io->x_bit);
                  }
                  if (io->x_bit != CORE_NO_SLOT)
                     bump_xbit_b_epoch(reg, io->x_bit);
                  else
                     bump_b_epoch_any(reg);
               }
               const uint32_t off = reg->in_clk_dom_off[idx];
               const uint32_t cnt = reg->in_clk_dom_cnt[idx];
               for (uint32_t k = 0; k < cnt; k++)
                  reg->prev_clk[reg->in_clk_dom_pool.items[off + k]] = cur4;
               continue;
            }
         }

         if (unlikely(reg->has_svas))
            core_sva_snapshot_preponed(m, reg);

         const bool br_chg = reg->bridge_in_dirty;
         reg->bridge_in_dirty = false;
         const bool post_ff = unlikely(reg->vhdl_post_ff_dirty);
         // Keep vhdl_post_ff_dirty / vhdl_post_{ff,mw}_banks live through
         // eval_region_steps() so a t+1d trap/deopt demotion wakes Mode-B
         // processes and cutouts on newly committed FF/MW banks.
         if (unlikely(post_ff && reg->vhdl_has_def_steps
                      && reg->vhdl_deferred_steps != NULL)) {
            for (uint32_t w = 0; w < reg->smw; w++)
               reg->dirty_steps[w] |= reg->vhdl_deferred_steps[w];
            memset(reg->vhdl_deferred_steps, 0, reg->smw * sizeof(uint64_t));
            reg->vhdl_has_def_steps = false;
         }
         const bool in_chg = ingest_dirty_inputs(reg) || br_chg || post_ff;
         if ((reg->d.hdr->flags & CORE_REG_VHDL) != 0
             && reg->vhdl_mode == VHDL_MODE_B) {
            if (unlikely(post_ff)) {
               reg->vhdl_post_ff_dirty = false;
               reg->vhdl_post_ff_banks.count = 0;
               reg->vhdl_post_mw_banks.count = 0;
            }
            continue;
         }
         if (in_chg) {
            reg->st_active_steps++;
            if (reg->clk_in_changed) {
               reg->clk_in_changed = false;
               (void)check_clk_domains(reg, false);
            }
            if (reg->rst_in_changed) {
               reg->rst_in_changed = false;
               (void)check_arst_domains(reg, false);
            }
            if (unlikely(reg->dirty_astars.count > 0))
               (void)check_unfired_astars(reg, NULL, 0);
            bool ran_steps = eval_region_steps(reg, false, false);
            if (unlikely(reg->dirty_astars.count > 0)) {
               bool dclk = reg->deriv_clk_step_chg;
               bool darst = reg->deriv_arst_step_chg;
               while (reg->dirty_astars.count > 0
                      && check_unfired_astars(reg, NULL, 0)) {
                  ran_steps |= eval_region_steps(reg, false,
                                                 !reg->d.hdr->step_gating_ok);
                  dclk |= reg->deriv_clk_step_chg;
                  darst |= reg->deriv_arst_step_chg;
               }
               reg->deriv_clk_step_chg = dclk;
               reg->deriv_arst_step_chg = darst;
            }
            if (unlikely(reg->has_comb_viols))
               note_comb_viols_eval(reg);
            if (unlikely(reg->has_sva_dis))
               core_sva_check_disables(reg);
            if (ran_steps || post_ff) {
               if (reg->deriv_clk_doms.count > 0
                   && (reg->deriv_clk_always || reg->deriv_clk_step_chg
                       || (post_ff && reg->deriv_clk_ff_chg))) {
                  if (post_ff)
                     reg->deriv_clk_ff_chg = false;
                  (void)check_clk_domains(reg, true);
               }
               if (reg->deriv_arst_doms.count > 0
                   && (reg->deriv_arst_always || reg->deriv_arst_step_chg
                       || (post_ff && reg->deriv_arst_ff_chg))) {
                  if (post_ff)
                     reg->deriv_arst_ff_chg = false;
                  (void)check_arst_domains(reg, true);
               }
            }
            if (unlikely(reg->is_vhdl)
                && reg->vhdl_mode == VHDL_MODE_CORE
                && (reg->vhdl_trap_pending
                    || __atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE))) {
               vhdl_core_demote(m, reg);
            }
            if (unlikely(post_ff)) {
               reg->vhdl_post_ff_dirty = false;
               reg->vhdl_post_ff_banks.count = 0;
               reg->vhdl_post_mw_banks.count = 0;
            }
            if ((!reg->is_vhdl || reg->vhdl_mode == VHDL_MODE_CORE)
                && (reg->out_pub_dirty || reg->has_always_out))
               (void)publish_region_outputs(m, reg, false);
         }
      }

      if (batch != sbuf)
         free(batch);
      if (!any_eval)
         break;
   }

   // VHDL clocked signal assignments (after 0 ns) sample edges detected
   // during this delta's Phase A and commit in t + 1d rather than waiting for
   // the SystemVerilog NBA region.  Post-FF combinational outputs are deferred
   // to t + 1d Phase A (publishing at t + 2d) to match IEEE 1076 semantics.
   if (unlikely(mgr->has_vhdl_regs)
       && slot == SVCORE_SLOT_PROCESS && mgr->trig_regs.count > 0) {
      unsigned keep = 0;
      for (unsigned ti = 0; ti < mgr->trig_regs.count; ti++) {
         core_rt_region_t *reg = mgr->trig_regs.items[ti];
         const bool pure_vhdl_core = reg->is_vhdl
            && (reg->d.hdr->flags & CORE_REG_MIXED_FUSED) == 0
            && reg->vhdl_mode == VHDL_MODE_CORE;
         const bool mixed_vhdl_core = reg->is_vhdl
            && (reg->d.hdr->flags & CORE_REG_MIXED_FUSED) != 0
            && reg->has_vhdl_clk_dom
            && reg->vhdl_mode == VHDL_MODE_CORE;
         if (!pure_vhdl_core && !mixed_vhdl_core) {
            mgr->trig_regs.items[keep++] = reg;
            continue;
         }
         if (mixed_vhdl_core) {
            if (reg->n_triggered_clks > 0
                && region_has_triggered_vhdl_dom(reg)) {
               // Sample BOTH VHDL and SV triggered domains before the VHDL
               // t+0d -> t+1d commit overwrites state_a so SV FFs sharing the
               // clock never suffer a 1-cycle hold-time shoot-through (P0-2).
               reg->in_trig_q = false;
               sample_triggered_clks(reg);
               continue;
            }
            if (reg->n_triggered_clks > 0) {
               mgr->trig_regs.items[keep++] = reg;
               continue;
            }
            reg->in_trig_q = false;
            continue;
         }
         reg->in_trig_q = false;
         if (reg->n_triggered_clks > 0)
            sample_triggered_clks(reg);
      }
      mgr->trig_regs.count = keep;
   }

   mgr->any_dirty = (mgr->dirty_regs.count > 0);
   mgr->any_trigs = (mgr->trig_regs.count > 0);

   if (unlikely(mgr->has_vhdl_regs)
       && slot == SVCORE_SLOT_PROCESS && mgr->commit_regs.count > 0) {
      bool any_vhdl_commit = false;
      for (unsigned ci = 0; ci < mgr->commit_regs.count; ci++) {
         const core_rt_region_t *r = mgr->commit_regs.items[ci];
         if (r->is_vhdl
             && ((r->d.hdr->flags & CORE_REG_MIXED_FUSED) == 0
                 || r->has_vhdl_clk_dom)
             && r->vhdl_mode == VHDL_MODE_CORE
             && r->n_pending_commits > 0) {
            any_vhdl_commit = true;
            break;
         }
      }
      if (any_vhdl_commit) {
         if (!core_commit_inner(m, mgr, (void *)(uintptr_t)1))
            return false;
         mgr->any_dirty = (mgr->dirty_regs.count > 0);
         mgr->any_trigs = (mgr->trig_regs.count > 0);
      }
   }
   if (unlikely(mgr->has_vhdl_regs)) {
      for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
         core_rt_region_t *r = mgr->regions.items[ri];
         if (r->is_vhdl && r->delta_chg_ins.count > 0)
            vhdl_clear_delta_chg(r);
      }
   }
   return true;
}

bool rt_svcore_eval(rt_model_t *m, rt_svcore_mgr_t *mgr, svcore_slot_t slot)
{
   if (mgr == NULL)
      return true;
   if (slot == SVCORE_SLOT_UPDATE
       ? !(mgr->any_dirty || mgr->pending_vhdl_bridges_sv_dst > 0)
       : !(mgr->any_dirty || mgr->any_trigs
           || mgr->pending_vhdl_bridges.count > 0))
      return true;
   return core_run_fast(m, mgr, core_eval_inner, (void *)(uintptr_t)slot);
}

static bool commit_mw_bank(core_rt_region_t *reg, uint32_t mb_i, bool was_4s,
                           uint64_t en_mask, bool update_last_en)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   const core_desc_mw_bank_t *mb = &(d->mw_banks[mb_i]);
   bool bank_changed = false;
   const bool any_valid = (en_mask != 0);
   const uint32_t stride = mb->mw_count > 0
      ? ((mb->mw_count + CBC_MW_MAX_CHUNKS - 1u) / CBC_MW_MAX_CHUNKS) : 1u;

   while (en_mask != 0) {
      const uint32_t chunk = (uint32_t)__builtin_ctzll(en_mask);
      en_mask &= en_mask - 1u;
      const uint32_t k0 = chunk * stride;
      const uint32_t k1 = MIN(mb->mw_count, k0 + stride);
      for (uint32_t k = k0; k < k1; k++) {
         const uint32_t mi = d->u32_pool[mb->mw_off + k];
         const core_desc_memwr_t *mw = &(d->memwrs[mi]);
         const uint32_t off = mw->next_off;
         if (reg->next_a[off + 0] == 0)
            continue;

         const core_desc_mem_t *dm = &(d->mems[mw->mem_idx]);
         const uint64_t addr = reg->next_a[off + 1];
         assert(addr < dm->depth);

         uint64_t *ma = reg->mem_a[mw->mem_idx] + (size_t)addr * dm->nwords;
         uint64_t *mb_p = reg->mem_b[mw->mem_idx] + (size_t)addr * dm->nwords;
         const uint64_t *da = reg->next_a + off + 2u;
         const uint64_t *db = was_4s ? (reg->next_b + off + 2u) : NULL;
         const bool inv = (dm->flags & CORE_IO_TWO_STATE) == 0;
         const bool ts = reg->two_state_mode || !inv;
         bool wrote_chg = false;
         reg->mem_touched = true;

         if (mw->bit_lo == 0 && mw->bit_width == dm->width) {
            if (unlikely(reg->vhdl_mem_held_rows != NULL
                         && reg->vhdl_mem_n_held_rows[mw->mem_idx] > 0
                         && reg->vhdl_mem_held_rows[mw->mem_idx][addr])) {
               reg->vhdl_mem_held_rows[mw->mem_idx][addr] = 0;
               if (--reg->vhdl_mem_n_held_rows[mw->mem_idx] == 0
                   && reg->n_9s_ext_mems > 0)
                  reg->n_9s_ext_mems--;
               if (reg->n_9s_ext_units > 0)
                  reg->n_9s_ext_units--;
               if (reg->vhdl_mem_n_held_rows[mw->mem_idx] == 0
                   && dm->x_bit != CORE_NO_SLOT)
                  reg_9s_ext_clear(reg, dm->x_bit);
               wrote_chg = true;
            }
            if (db != NULL && !ts) {
               for (uint32_t w = 0; w < dm->nwords; w++) {
                  const uint64_t wm = word_mask(dm->width, w);
                  const uint64_t xm = inv ? wm : 0;
                  const uint64_t sa = (da[w] & wm) ^ xm;
                  const uint64_t sb = (db[w] & wm) ^ xm;
                  if (ma[w] != sa || mb_p[w] != sb) {
                     ma[w] = sa;
                     mb_p[w] = sb;
                     wrote_chg = true;
                  }
               }
            }
            else {
               for (uint32_t w = 0; w < dm->nwords; w++) {
                  const uint64_t wm = word_mask(dm->width, w);
                  const uint64_t xm = inv ? wm : 0;
                  const uint64_t sa = (da[w] & wm) ^ xm;
                  const uint64_t sb = xm;
                  if (ma[w] != sa || mb_p[w] != sb) {
                     ma[w] = sa;
                     mb_p[w] = sb;
                     wrote_chg = true;
                  }
               }
            }
         }
         else if (!inv) {
            if (unlikely(reg->vhdl_mem_held_rows != NULL
                         && reg->vhdl_mem_n_held_rows[mw->mem_idx] > 0
                         && reg->vhdl_mem_held_rows[mw->mem_idx][addr])) {
               __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
               continue;
            }
            if (insert_bits_words(ma, dm->nwords, da, mw->bit_lo, mw->bit_width))
               wrote_chg = true;
            if (insert_bits_words(mb_p, dm->nwords, ts ? NULL : db,
                                  mw->bit_lo, mw->bit_width))
               wrote_chg = true;
         }
         else {
            if (unlikely(reg->vhdl_mem_held_rows != NULL
                         && reg->vhdl_mem_n_held_rows[mw->mem_idx] > 0
                         && reg->vhdl_mem_held_rows[mw->mem_idx][addr])) {
               __atomic_store_n(&reg->vhdl_deopt_pending, 1u, __ATOMIC_RELEASE);
               continue;
            }
            const uint32_t sw = core_nwords(mw->bit_width);
            uint64_t stack_a[8], stack_b[8];
            uint64_t *ia = sw <= 8 ? stack_a : xmalloc_array(sw, sizeof(uint64_t));
            uint64_t *ib = sw <= 8 ? stack_b : xmalloc_array(sw, sizeof(uint64_t));
            for (uint32_t w = 0; w < sw; w++) {
               const uint64_t wm = word_mask(mw->bit_width, w);
               ia[w] = (da[w] & wm) ^ wm;
               ib[w] = ((db != NULL && !ts) ? (db[w] & wm) : 0) ^ wm;
            }
            if (insert_bits_words(ma, dm->nwords, ia, mw->bit_lo, mw->bit_width))
               wrote_chg = true;
            if (insert_bits_words(mb_p, dm->nwords, ib, mw->bit_lo, mw->bit_width))
               wrote_chg = true;
            if (ia != stack_a) {
               free(ia);
               free(ib);
            }
         }
         reg->st_memwr_commits++;
         if (inv && !ts) {
            bool entry_clean = true;
            for (uint32_t w = 0; w < dm->nwords; w++) {
               const uint64_t wm = word_mask(dm->width, w);
               if (mb_p[w] != wm) {
                  entry_clean = false;
                  break;
               }
            }
            const uint64_t blk = addr >> 6;
            const uint64_t bbit = UINT64_C(1) << (addr & 63u);
            const uint64_t cbit = UINT64_C(1) << (blk & 63u);
            if (entry_clean) {
               const uint64_t new_wr = reg->mem_blk_wr[mw->mem_idx][blk] | bbit;
               reg->mem_blk_wr[mw->mem_idx][blk] = new_wr;
               const uint64_t blk_rem = dm->depth - (blk << 6);
               const uint64_t full = blk_rem >= 64u ? UINT64_MAX
                  : ((UINT64_C(1) << blk_rem) - 1u);
               if (new_wr == full)
                  reg->mem_clean[mw->mem_idx][blk >> 6] |= cbit;
            }
            else {
               reg->mem_blk_wr[mw->mem_idx][blk] &= ~bbit;
               reg->mem_clean[mw->mem_idx][blk >> 6] &= ~cbit;
            }
         }
         if (wrote_chg) {
            bank_changed = true;
            if (unlikely(reg->n_unfired_astars > 0
                         && reg->mem_astar_off != NULL)) {
               for (uint32_t q = reg->mem_astar_off[mw->mem_idx];
                    q < reg->mem_astar_off[mw->mem_idx + 1]; q++) {
                  const uint32_t ai = reg->mem_astar_pool[q];
                  if (reg->astar_unfired[ai]) {
                     reg->astar_mem_hit[ai] = 1;
                     if (!reg->astar_queued[ai]) {
                        reg->astar_queued[ai] = 1;
                        APUSH(reg->dirty_astars, ai);
                     }
                  }
               }
            }
            if (reg->has_mem_out) {
               if (!reg->mem_changed[mw->mem_idx]) {
                  reg->mem_changed[mw->mem_idx] = 1;
                  APUSH(reg->changed_mems, mw->mem_idx);
                  reg->out_pub_dirty = true;
               }
               if (!reg->mem_dirty_all[mw->mem_idx]) {
                  if (reg->dirty_mem_elems.count < 256u) {
                     const uint64_t de = ((uint64_t)mw->mem_idx << 32)
                        | (uint32_t)addr;
                     APUSH(reg->dirty_mem_elems, de);
                  }
                  else {
                     reg->mem_dirty_all[mw->mem_idx] = 1;
                  }
               }
            }
         }
      }
   }
   if (update_last_en)
      set_mw_bank_last_en(reg, mb_i, any_valid ? 1 : 0);
   if (bank_changed && h->step_gating_ok)
      desc_smask_or(reg->dirty_steps, d->u64_pool, mb->dirty_steps);
   return bank_changed;
}

static inline __attribute__((always_inline)) bool commit_pending_ff_banks_ex(
   core_rt_region_t *reg, bool wdirty)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   bool any_state_changed = false;

   // 1. Commit pending FF banks (skip unchanged banks; sub-range wake on change)
   uint64_t fd0 = reg->ff_dirty_mask[0], fd1 = reg->ff_dirty_mask[1];
   uint64_t fd2 = reg->ff_dirty_mask[2], fd3 = reg->ff_dirty_mask[3];
   uint64_t mwd = reg->mw_dirty_mask;
   const bool use_bmask = reg->bank_mask_ok;
   const bool use_dyn_bmask = reg->bank_dyn_mask_ok;

   for (unsigned pi = 0; pi < reg->pending_ff_banks.count; pi++) {
      const uint32_t b = reg->pending_ff_banks.items[pi];
      reg->ff_bank_pending[b] = 0;
      if (unlikely(reg->n_unfired_astars > 0 && reg->ff_astar_off != NULL)) {
         const uint32_t lo = reg->ff_astar_off[b];
         const uint32_t hi = reg->ff_astar_off[b + 1];
         if (unlikely(lo < hi))
            queue_prod_astars(reg, reg->ff_astar_pool, lo, hi);
      }

      const core_desc_ff_bank_t *bk = &(d->ff_banks[b]);
      uint64_t *sa = reg->state_a + bk->state_off;
      uint64_t *sb = reg->state_b + bk->state_off;
      const uint64_t *na = reg->next_a + bk->next_off;
      const size_t nbytes = (size_t)bk->nwords * sizeof(uint64_t);
      const bool is_4s = (reg->ff_bank_4s[b] != 0);
      const bool clear_x = (!is_4s && unlikely(
         reg_unit_has_x(reg, reg->ff_cur_has_x, b, bk->x_bit)));

      // Fast whole-bank unchanged early-out (skip redundant check on tiny multi-sub banks)
      const uint32_t rcnt = (reg->ff_run_cnt != NULL) ? reg->ff_run_cnt[b] : bk->sub_count;
      if (!(rcnt > 1u && bk->nwords <= 4u && h->step_gating_ok)) {
         if (!is_4s && !clear_x) {
            if (memcmp(sa, na, nbytes) == 0) {
               reg->st_ff_unchanged++;
               continue;
            }
         }
         else if (is_4s) {
            const uint64_t *nb = reg->next_b + bk->next_off;
            if (memcmp(sa, na, nbytes) == 0 && memcmp(sb, nb, nbytes) == 0) {
               reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit,
                                 reg->ff_bank_has_x[b] != 0);
               reg->st_ff_unchanged++;
               continue;
            }
         }
      }

      if (rcnt > 1u && h->step_gating_ok) {
         const core_rt_ff_run_t *runs = reg->ff_runs + reg->ff_run_off[b];
         const uint64_t *nb = is_4s ? (reg->next_b + bk->next_off) : NULL;
         bool changed = false;
         bool b_changed = false;
         uint32_t cflags = 0;

         for (uint32_t ri = 0; ri < rcnt; ri++) {
            const core_rt_ff_run_t *run = &(runs[ri]);
            const uint32_t rel = run->rel_off;
            const uint32_t snw = run->nwords;
            bool sub_chg = false;

            if (likely(!is_4s && !clear_x && !wdirty)) {
               uint64_t diff_a = 0;
               if (snw == 1u) {
                  const uint64_t nv = na[rel];
                  diff_a = sa[rel] ^ nv;
                  if (diff_a != 0)
                     sa[rel] = nv;
               }
               else {
                  for (uint32_t w = 0; w < snw; w++)
                     diff_a |= (sa[rel + w] ^ na[rel + w]);
                  if (diff_a != 0) {
                     for (uint32_t w = 0; w < snw; w++)
                        sa[rel + w] = na[rel + w];
                  }
               }
               sub_chg = (diff_a != 0);
            }
            else if (is_4s && !wdirty) {
               uint64_t diff_a = 0, diff_b = 0, b01 = 0;
               for (uint32_t w = 0; w < snw; w++) {
                  diff_a |= (sa[rel + w] ^ na[rel + w]);
                  diff_b |= (sb[rel + w] ^ nb[rel + w]);
                  b01 |= (~sb[rel + w] & nb[rel + w]);
               }
               if (diff_a != 0) {
                  for (uint32_t w = 0; w < snw; w++)
                     sa[rel + w] = na[rel + w];
               }
               if (diff_b != 0) {
                  for (uint32_t w = 0; w < snw; w++)
                     sb[rel + w] = nb[rel + w];
                  if (b01 != 0)
                     b_changed = true;
               }
               sub_chg = ((diff_a | diff_b) != 0);
            }
            else if (clear_x && !wdirty) {
               uint64_t diff_a = 0, diff_b = 0;
               for (uint32_t w = 0; w < snw; w++) {
                  diff_a |= (sa[rel + w] ^ na[rel + w]);
                  diff_b |= sb[rel + w];
               }
               if (diff_a != 0) {
                  for (uint32_t w = 0; w < snw; w++)
                     sa[rel + w] = na[rel + w];
               }
               if (diff_b != 0)
                  memset(sb + rel, 0, (size_t)snw * sizeof(uint64_t));
               sub_chg = ((diff_a | diff_b) != 0);
            }
            else {
               for (uint32_t w = 0; w < snw; w++) {
                  bool wc = false;
                  if (sa[rel + w] != na[rel + w]) {
                     sa[rel + w] = na[rel + w];
                     sub_chg = true;
                     wc = true;
                  }
                  if (is_4s) {
                     if (sb[rel + w] != nb[rel + w]) {
                        if ((~sb[rel + w] & nb[rel + w]) != 0)
                           b_changed = true;
                        sb[rel + w] = nb[rel + w];
                        sub_chg = true;
                        wc = true;
                     }
                  }
                  else if (clear_x) {
                     if (sb[rel + w] != 0) {
                        sb[rel + w] = 0;
                        sub_chg = true;
                        wc = true;
                     }
                  }
                  if (wdirty && wc)
                     wdirty_mark_slot(reg, bk->state_off + rel + w);
               }
            }

            if (sub_chg) {
               changed = true;
               desc_smask_or(reg->dirty_steps, d->u64_pool, run->dirty_steps);
               if (likely(use_bmask)) {
                  const uint64_t *fm = run->ff_mask;
                  fd0 |= fm[0]; fd1 |= fm[1]; fd2 |= fm[2]; fd3 |= fm[3];
                  mwd |= run->mw_mask;
               }
               else if (likely(use_dyn_bmask)) {
                  desc_smask_or(reg->ff_dirty_words, reg->bank_mask_pool,
                                run->ff_smask);
                  mwd |= run->mw_mask;
               }
               else {
                  mark_dirty_banks(reg, run->cons_ff_off, run->cons_ff_count,
                                   run->cons_mw_off, run->cons_mw_count);
               }
               cflags |= run->flags;
            }
         }

         if (is_4s) {
            reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit,
                              reg->ff_bank_has_x[b] != 0);
            if (unlikely(reg->is_vhdl && reg->n_9s_ext_units > 0))
               vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                             bk->x_bit);
         }
         else if (clear_x) {
            reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit, false);
            if (unlikely(reg->is_vhdl)) {
               reg_9s_clear(reg, bk->x_bit);
               if (unlikely(reg->n_9s_ext_units > 0))
                  vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                                bk->x_bit);
            }
         }

         if (b_changed)
            bump_xbit_b_epoch(reg, bk->x_bit);

         if (changed) {
            any_state_changed = true;
            if (cflags & CORE_CHG_FEEDS_DCLK)
               reg->deriv_clk_ff_chg = true;
            if (cflags & CORE_CHG_FEEDS_DARST)
               reg->deriv_arst_ff_chg = true;
            if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT) && !reg->ff_bank_changed[b]) {
               reg->ff_bank_changed[b] = 1;
               APUSH(reg->changed_ff_banks, b);
               reg->out_pub_dirty = true;
            }
         }
         else {
            reg->st_ff_unchanged++;
         }
         continue;
      }

      bool changed = false;
      bool b_changed = false;

      if (is_4s) {
         const uint64_t *nb = reg->next_b + bk->next_off;
         if (wdirty) {
            for (uint32_t w = 0; w < bk->nwords; w++) {
               bool wc = false;
               if (sa[w] != na[w]) {
                  sa[w] = na[w];
                  changed = true;
                  wc = true;
               }
               if (sb[w] != nb[w]) {
                  if ((~sb[w] & nb[w]) != 0)
                     b_changed = true;
                  sb[w] = nb[w];
                  changed = true;
                  wc = true;
               }
               if (wc)
                  wdirty_mark_slot(reg, bk->state_off + w);
            }
         }
         else {
            if (memcmp(sa, na, nbytes) != 0) {
               memcpy(sa, na, nbytes);
               changed = true;
            }
            if (memcmp(sb, nb, nbytes) != 0) {
               uint64_t b01 = 0;
               for (uint32_t w = 0; w < bk->nwords; w++) {
                  b01 |= (~sb[w] & nb[w]);
                  sb[w] = nb[w];
               }
               if (b01 != 0)
                  b_changed = true;
               changed = true;
            }
         }
         reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit,
                           reg->ff_bank_has_x[b] != 0);
         if (unlikely(reg->is_vhdl && reg->n_9s_ext_units > 0))
            vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                          bk->x_bit);
      }
      else if (clear_x) {
         if (wdirty) {
            for (uint32_t w = 0; w < bk->nwords; w++) {
               bool wc = false;
               if (sa[w] != na[w]) {
                  sa[w] = na[w];
                  changed = true;
                  wc = true;
               }
               if (sb[w] != 0) {
                  sb[w] = 0;
                  wc = true;
               }
               if (wc)
                  wdirty_mark_slot(reg, bk->state_off + w);
            }
            changed = true;
         }
         else {
            if (memcmp(sa, na, nbytes) != 0) {
               memcpy(sa, na, nbytes);
               changed = true;
            }
            memset(sb, 0, nbytes);
            changed = true;
         }
         reg_unit_xbit_put(reg, reg->ff_cur_has_x, b, bk->x_bit, false);
         if (unlikely(reg->is_vhdl)) {
            reg_9s_clear_mt(reg, bk->x_bit);
            if (unlikely(reg->n_9s_ext_units > 0))
               vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                             bk->x_bit);
         }
      }
      else if (wdirty) {
         for (uint32_t w = 0; w < bk->nwords; w++) {
            if (sa[w] != na[w]) {
               sa[w] = na[w];
               wdirty_mark_slot(reg, bk->state_off + w);
            }
         }
         changed = true;
      }
      else {
         memcpy(sa, na, nbytes);
         changed = true;
      }

      if (b_changed)
         bump_xbit_b_epoch(reg, bk->x_bit);

      if (changed) {
         any_state_changed = true;
         if (h->step_gating_ok)
            desc_smask_or(reg->dirty_steps, d->u64_pool, bk->dirty_steps);
         if (likely(use_bmask && rcnt == 1u)) {
            if (reg->ff_runs != NULL) {
               const core_rt_ff_run_t *run = &(reg->ff_runs[reg->ff_run_off[b]]);
               const uint64_t *fm = run->ff_mask;
               fd0 |= fm[0]; fd1 |= fm[1]; fd2 |= fm[2]; fd3 |= fm[3];
               mwd |= run->mw_mask;
            }
            else {
               const uint64_t *fm = reg->ff_sub_ff_mask[bk->sub_off];
               fd0 |= fm[0]; fd1 |= fm[1]; fd2 |= fm[2]; fd3 |= fm[3];
               mwd |= reg->ff_sub_mw_mask[bk->sub_off];
            }
         }
         else if (likely(use_dyn_bmask && rcnt == 1u)) {
            if (reg->ff_runs != NULL) {
               const core_rt_ff_run_t *run = &(reg->ff_runs[reg->ff_run_off[b]]);
               desc_smask_or(reg->ff_dirty_words, reg->bank_mask_pool,
                             run->ff_smask);
               mwd |= run->mw_mask;
            }
            else {
               desc_smask_or(reg->ff_dirty_words, reg->bank_mask_pool,
                             reg->ff_sub_ff_smask[bk->sub_off]);
               mwd |= reg->ff_sub_mw_mask[bk->sub_off];
            }
         }
         else {
            reg->ff_dirty_mask[0] = fd0; reg->ff_dirty_mask[1] = fd1;
            reg->ff_dirty_mask[2] = fd2; reg->ff_dirty_mask[3] = fd3;
            reg->mw_dirty_mask = mwd;
            mark_dirty_banks(reg, bk->cons_ff_off, bk->cons_ff_count,
                             bk->cons_mw_off, bk->cons_mw_count);
            fd0 = reg->ff_dirty_mask[0]; fd1 = reg->ff_dirty_mask[1];
            fd2 = reg->ff_dirty_mask[2]; fd3 = reg->ff_dirty_mask[3];
            mwd = reg->mw_dirty_mask;
         }
         if (reg->ff_feeds_deriv_clk[b])
            reg->deriv_clk_ff_chg = true;
         if (reg->ff_feeds_deriv_arst[b])
            reg->deriv_arst_ff_chg = true;
         if (!wdirty && reg->ff_feeds_out[b] && !reg->ff_bank_changed[b]) {
            reg->ff_bank_changed[b] = 1;
            APUSH(reg->changed_ff_banks, b);
            reg->out_pub_dirty = true;
         }
      }
      else {
         reg->st_ff_unchanged++;
      }
   }
   if (likely(use_bmask)) {
      reg->ff_dirty_mask[0] = fd0; reg->ff_dirty_mask[1] = fd1;
      reg->ff_dirty_mask[2] = fd2; reg->ff_dirty_mask[3] = fd3;
      reg->mw_dirty_mask = mwd;
   }
   else if (likely(use_dyn_bmask)) {
      reg->mw_dirty_mask = mwd;
   }
   return any_state_changed;
}

static __attribute__((noinline)) bool commit_pending_ff_banks_wd(
   core_rt_region_t *reg)
{
   return commit_pending_ff_banks_ex(reg, true);
}

static bool core_commit_inner(rt_model_t *m, rt_svcore_mgr_t *mgr, void *arg)
{
   const bool vhdl_only = (arg != NULL);
   const unsigned n = mgr->commit_regs.count;
   if (n == 0) {
      mgr->any_commits = false;
      return true;
   }

   core_rt_region_t *sbuf[32];
   core_rt_region_t **batch = n <= 32 ? sbuf
      : xmalloc_array(n, sizeof(core_rt_region_t *));
   memcpy(batch, mgr->commit_regs.items, n * sizeof(core_rt_region_t *));
   mgr->commit_regs.count = 0;

   for (unsigned bi = 0; bi < n; bi++) {
      if (unlikely(core_trap_hit)) {
         if (vhdl_only) {
            for (unsigned ri = bi; ri < n; ri++) {
               batch[ri]->in_commit_q = true;
               APUSH(mgr->commit_regs, batch[ri]);
            }
         }
         if (batch != sbuf)
            free(batch);
         mgr->any_commits = (mgr->commit_regs.count > 0);
         return false;
      }
      core_rt_region_t *reg = batch[bi];
      const bool is_mixed_vhdl = reg->is_vhdl
         && (reg->d.hdr->flags & CORE_REG_MIXED_FUSED) != 0
         && reg->has_vhdl_clk_dom;
      if (vhdl_only
          && !(reg->is_vhdl
               && ((reg->d.hdr->flags & CORE_REG_MIXED_FUSED) == 0
                   || reg->has_vhdl_clk_dom)
               && reg->vhdl_mode == VHDL_MODE_CORE)) {
         APUSH(mgr->commit_regs, reg);
         continue;
      }
      reg->in_commit_q = false;
      if (reg->n_pending_commits == 0)
         continue;
      if ((reg->d.hdr->flags & CORE_REG_VHDL) != 0
          && reg->vhdl_mode == VHDL_MODE_B) {
         reg->n_pending_commits = 0;
         reg->pending_ff_banks.count = 0;
         reg->pending_mw_banks.count = 0;
         reg->pending_arsts.count = 0;
         reg->pending_arst_xp.count = 0;
         continue;
      }
      if ((reg->d.hdr->flags & CORE_REG_VHDL) != 0
          && reg->vhdl_mode == VHDL_MODE_CORE
          && (reg->vhdl_trap_pending
              || __atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE)
              || (reg->pending_arsts.count > 0 && reg->n_9s_ext_units > 0))) {
         vhdl_core_demote(m, reg);
         continue;
      }

      // For mixed-fused regions in the VHDL t+1d commit pass, temporarily
      // stash SV FF/MW/arst pending entries so only VHDL banks commit now and
      // SV banks remain queued for SVCORE_SLOT_NBA.
      A(uint32_t) saved_sv_ff  = AINIT;
      A(uint32_t) saved_sv_mw  = AINIT;
      A(uint32_t) saved_sv_ar  = AINIT;
      A(uint32_t) saved_sv_axp = AINIT;
      A(uint32_t) vhdl_comm_ff = AINIT;
      A(uint32_t) vhdl_comm_mw = AINIT;
      uint64_t prev_dsteps_s[8], *prev_dsteps = NULL;
      if (unlikely(vhdl_only && is_mixed_vhdl)) {
         unsigned wf = 0;
         for (unsigned pi = 0; pi < reg->pending_ff_banks.count; pi++) {
            const uint32_t b = reg->pending_ff_banks.items[pi];
            if (reg->vhdl_ff_bank[b])
               reg->pending_ff_banks.items[wf++] = b;
            else
               APUSH(saved_sv_ff, b);
         }
         reg->pending_ff_banks.count = wf;
         unsigned wm = 0;
         for (unsigned pi = 0; pi < reg->pending_mw_banks.count; pi++) {
            const uint32_t mb = reg->pending_mw_banks.items[pi];
            if (reg->vhdl_mw_bank[mb])
               reg->pending_mw_banks.items[wm++] = mb;
            else
               APUSH(saved_sv_mw, mb);
         }
         reg->pending_mw_banks.count = wm;
         unsigned wa = 0;
         for (unsigned pi = 0; pi < reg->pending_arsts.count; pi++) {
            const uint32_t ad = reg->pending_arsts.items[pi];
            if (reg->vhdl_arst_dom[ad])
               reg->pending_arsts.items[wa++] = ad;
            else
               APUSH(saved_sv_ar, ad);
         }
         reg->pending_arsts.count = wa;
         unsigned wx = 0;
         for (unsigned pi = 0; pi < reg->pending_arst_xp.count; pi++) {
            const uint32_t ad = reg->pending_arst_xp.items[pi];
            if (reg->vhdl_arst_dom[ad])
               reg->pending_arst_xp.items[wx++] = ad;
            else
               APUSH(saved_sv_axp, ad);
         }
         reg->pending_arst_xp.count = wx;
         if (wf == 0 && wm == 0 && wa == 0 && wx == 0) {
            for (unsigned pi = 0; pi < saved_sv_ff.count; pi++)
               APUSH(reg->pending_ff_banks, saved_sv_ff.items[pi]);
            for (unsigned pi = 0; pi < saved_sv_mw.count; pi++)
               APUSH(reg->pending_mw_banks, saved_sv_mw.items[pi]);
            for (unsigned pi = 0; pi < saved_sv_ar.count; pi++)
               APUSH(reg->pending_arsts, saved_sv_ar.items[pi]);
            for (unsigned pi = 0; pi < saved_sv_axp.count; pi++)
               APUSH(reg->pending_arst_xp, saved_sv_axp.items[pi]);
            ACLEAR(saved_sv_ff);
            ACLEAR(saved_sv_mw);
            ACLEAR(saved_sv_ar);
            ACLEAR(saved_sv_axp);
            reg->in_commit_q = true;
            APUSH(mgr->commit_regs, reg);
            continue;
         }
      }

      const core_desc_view_t *d = &(reg->d);
      const core_desc_hdr_t *h = d->hdr;
      if (unlikely(reg->has_svas))
         core_sva_snapshot_preponed(m, reg);
      reg->st_nba_steps++;
      reg->n_pending_commits = 0;
      if (unlikely(!reg->tier2_tried)) {
         const int t2_mode = opt_get_int(OPT_JIT_TIER2);
         if (t2_mode != JIT_TIER2_OFF && !opt_get_int(OPT_FAST_COMPILE)) {
            const bool mt_pending =
               (reg->mt == NULL && reg->mt_lazy.eligible && !reg->mt_lazy.tried)
               || (reg->mt != NULL && !reg->mt->ewma_calibrated);
            const uint64_t thresh =
               (t2_mode == JIT_TIER2_ON
                || getenv("NVC_SV_CORE_TIER2_FORCE") != NULL) ? 4u : 2000u;
            if (!mt_pending && reg->st_nba_steps >= thresh)
               tier2_try_build(reg);
         }
         else {
            reg->tier2_tried = true;
         }
      }

      bool any_state_changed = false;
      bool ran_steps = false;
      uint32_t n_clk_bks = reg->pending_ff_banks.count;

      const uint32_t mt_min_bks = MIN(16u, h->n_ff_banks);
      if (unlikely(!vhdl_only && reg->mt != NULL && svcore_mt_should_run(reg->mt)
                   && (reg->mt->cal_phase != 2u || n_clk_bks >= mt_min_bks)
                   && reg->pending_arsts.count == 0
                   && reg->pending_arst_xp.count == 0
                   && reg->n_9s_ext_units == 0)) {
         if (unlikely(mgr->mt_pool == NULL)) {
            const uint32_t sim_threads = (uint32_t)opt_get_int(OPT_SIM_THREADS);
            uint32_t max_tiles = reg->mt->n_tiles;
            for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
               const core_rt_region_t *r = mgr->regions.items[ri];
               if (r->mt != NULL) {
                  max_tiles = MAX(max_tiles, r->mt->n_tiles);
               }
               else if (r->mt_lazy.eligible && !r->mt_lazy.bypassed) {
                  const core_desc_hdr_t *rh = r->d.hdr;
                  max_tiles = MAX(max_tiles,
                                  svcore_mt_tile_count(sim_threads,
                                                       rh->n_steps,
                                                       rh->n_ff_banks));
               }
            }
            mgr->mt_pool = svcore_mt_pool_new(mgr, rt_island_model_jit(m),
                                              max_tiles);
         }
         // 1. Commit pending memory write banks in canonical order on thread 0
         //    so multi-port SRAM writes are 100% deterministic.
         for (unsigned pi = 0; pi < reg->pending_mw_banks.count; pi++) {
            const uint32_t mb_i = reg->pending_mw_banks.items[pi];
            reg->mw_bank_pending[mb_i] = 0;

            const bool was_4s = reg->mw_bank_4s[mb_i] != 0;
            const uint64_t en_mask = reg->mw_bank_en_mask[mb_i];
            if (commit_mw_bank(reg, mb_i, was_4s, en_mask, true))
               any_state_changed = true;
         }
         reg->pending_mw_banks.count = 0;

         // 2. Fused 1-epoch parallel FF commit + MTask DAG + hot FF presample
         const bool mt_probing = unlikely(reg->mt->cal_phase == 2u);
         const uint64_t mt_t0 = mt_probing ? get_timestamp_ns() : 0;
         bool mt_st = false, mt_step = false;
         (void)svcore_mt_run_nba_fused(mgr->mt_pool, reg->mt,
                                       reg->force_4s,
                                       reg->wdirty_bmap != NULL,
                                       true,
                                       &mt_st, &mt_step);
         any_state_changed |= mt_st;
         ran_steps |= mt_step;
         reg->pending_ff_banks.count = 0;

         if (unlikely(mt_probing && n_clk_bks >= mt_min_bks && any_state_changed))
            svcore_mt_record_mt_sample(reg->mt, get_timestamp_ns() - mt_t0);

         if (unlikely(reg->dirty_astars.count > 0)) {
            if (check_unfired_astars(reg, reg->pending_ff_banks.items, n_clk_bks)) {
               svcore_mt_invalidate_presample(reg->mt);
               ran_steps |= eval_region_steps(reg, false,
                                              !reg->d.hdr->step_gating_ok);
            }
            bool dclk = reg->deriv_clk_step_chg;
            bool darst = reg->deriv_arst_step_chg;
            while (reg->dirty_astars.count > 0
                   && check_unfired_astars(reg, NULL, 0)) {
               svcore_mt_invalidate_presample(reg->mt);
               ran_steps |= eval_region_steps(reg, false,
                                              !reg->d.hdr->step_gating_ok);
               dclk |= reg->deriv_clk_step_chg;
               darst |= reg->deriv_arst_step_chg;
            }
            reg->deriv_clk_step_chg = dclk;
            reg->deriv_arst_step_chg = darst;
         }
      }
      else {
      const bool mt_lazy_cal = unlikely(reg->mt == NULL
                                        && reg->mt_lazy.eligible
                                        && !reg->mt_lazy.tried
                                        && reg->pending_arsts.count == 0
                                        && reg->pending_arst_xp.count == 0);
      const bool mt_calibrating = unlikely(mt_lazy_cal
                                           || (reg->mt != NULL
                                               && !reg->mt->ewma_calibrated
                                               && reg->pending_arsts.count == 0
                                               && reg->pending_arst_xp.count == 0));
      const uint64_t mt_st_t0 = mt_calibrating ? get_timestamp_ns() : 0;

      const bool stash_vhdl_steps = unlikely(
         vhdl_only && is_mixed_vhdl
         && (saved_sv_ff.count + saved_sv_mw.count
             + saved_sv_ar.count + saved_sv_axp.count) > 0
         && reg->smw > 0);
      if (stash_vhdl_steps) {
         prev_dsteps = reg->smw <= ARRAY_LEN(prev_dsteps_s)
            ? prev_dsteps_s : xmalloc_array(reg->smw, sizeof(uint64_t));
         memcpy(prev_dsteps, reg->dirty_steps, reg->smw * sizeof(uint64_t));
      }
      if (unlikely(vhdl_only)) {
         for (unsigned pi = 0; pi < reg->pending_ff_banks.count; pi++)
            APUSH(vhdl_comm_ff, reg->pending_ff_banks.items[pi]);
         for (unsigned pi = 0; pi < reg->pending_mw_banks.count; pi++)
            APUSH(vhdl_comm_mw, reg->pending_mw_banks.items[pi]);
      }

      any_state_changed = unlikely(reg->wdirty_bmap != NULL)
         ? commit_pending_ff_banks_wd(reg)
         : commit_pending_ff_banks_ex(reg, false);
      n_clk_bks = reg->pending_ff_banks.count;
      reg->pending_ff_banks.count = 0;

      // 2. Commit pending memory write banks
      for (unsigned pi = 0; pi < reg->pending_mw_banks.count; pi++) {
         const uint32_t mb_i = reg->pending_mw_banks.items[pi];
         reg->mw_bank_pending[mb_i] = 0;

         const bool was_4s = reg->mw_bank_4s[mb_i] != 0;
         const uint64_t en_mask = reg->mw_bank_en_mask[mb_i];
         if (commit_mw_bank(reg, mb_i, was_4s, en_mask, true))
            any_state_changed = true;
      }
      reg->pending_mw_banks.count = 0;

      // 3. Apply pending async-reset domains (override FF/mem commits if same step)
      for (unsigned pi = 0; pi < reg->pending_arsts.count; pi++) {
         const uint32_t ad_i = reg->pending_arsts.items[pi];
         reg->arst_pending[ad_i] = 0;

         const core_desc_arst_dom_t *ad = &(d->arst_domains[ad_i]);
         if (unlikely(reg->has_seq_viols)) {
            const uint32_t nv = d->hdr->n_viols;
            for (uint32_t vi = 0; vi < nv; vi++) {
               const core_desc_viol_t *vl = &(d->viols[vi]);
               if (!(vl->flags & CORE_VIOL_F_IS_SEQ) || vl->arst_dom_id != ad_i)
                  continue;
               if (vl->rst_slot == CORE_NO_SLOT && !(vl->flags & CORE_VIOL_F_RST_CONST1))
                  continue;
               const bool hit = (vl->flags & CORE_VIOL_F_RST_CONST1)
                  || viol_slot_def1(reg, vl->rst_slot);
               reg->seq_viol_hit[vi] = hit ? 1 : 0;
               if (hit)
                  mgr_enqueue_viol(reg);
            }
         }
         // 3a. Sample reset-branch memory writes before FF state is overwritten
         for (uint32_t k = 0; k < ad->mw_bank_count; k++) {
            const uint32_t mb_i = d->u32_pool[ad->mw_bank_off + k];
            const int64_t ret = call_ff_4s(reg, &(reg->mw_4s[mb_i]));
            if (unlikely(ret < 0)) {
               core_record_trap(reg, ret);
               break;
            }
            reg->st_mw_4s++;
            vhdl_post_4s_check(reg, CORE_NO_SLOT, ret, false);
            reg->mw_bank_en_mask[mb_i] = ((uint64_t)ret >> 1) & CBC_MW_EN_MASK;
         }
         if (unlikely(reg->vhdl_trap_pending))
            break;
         // 3b. Apply reset-branch FF writes
         for (uint32_t k = 0; k < ad->bank_count; k++) {
            const uint32_t ab_i = d->u32_pool[ad->bank_off + k];
            const core_desc_arst_bank_t *ab = &(d->arst_banks[ab_i]);
            const int64_t ar_ret = (reg->wdirty_bmap != NULL
                   ? call_unit_4s_wd(reg, &(reg->arst_4s[ab_i]))
                   : call_unit_4s(reg, &(reg->arst_4s[ab_i])));
            if (unlikely(ar_ret < 0)) {
               core_record_trap(reg, ar_ret);
               break;
            }
            vhdl_post_4s_check(reg, CORE_NO_SLOT, ar_ret, false);
            reg->st_arst_calls++;
            if (unlikely(reg->wdirty_list != NULL && reg->wdirty_list[0] != 0))
               reg->out_pub_dirty = true;
            bump_b_epoch_any(reg);
            any_state_changed = true;
            if (h->step_gating_ok)
               desc_smask_or(reg->dirty_steps, d->u64_pool, ab->dirty_steps);

            // Recompute exact x_bit and mark dirty for every affected FF bank
            for (uint32_t j = 0; j < ab->aff_ff_count; j++) {
               const uint32_t bkid = d->u32_pool[ab->aff_ff_off + j];
               const core_desc_ff_bank_t *bk = &(d->ff_banks[bkid]);
               uint64_t acc = 0;
               const uint64_t *bp = reg->state_b + bk->state_off;
               for (uint32_t w = 0; w < bk->nwords; w++)
                  acc |= bp[w];
               reg_unit_xbit_put(reg, reg->ff_cur_has_x, bkid, bk->x_bit, acc != 0);
               bump_xbit_b_epoch(reg, bk->x_bit);
               set_ff_bank_dirty(reg, bkid);
               mark_dirty_banks(reg, bk->cons_ff_off, bk->cons_ff_count,
                                bk->cons_mw_off, bk->cons_mw_count);
               if (reg->ff_feeds_deriv_clk[bkid])
                  reg->deriv_clk_ff_chg = true;
               if (reg->ff_feeds_deriv_arst[bkid])
                  reg->deriv_arst_ff_chg = true;
               if (unlikely(reg->n_unfired_astars > 0 && reg->ff_astar_off != NULL)) {
                  const uint32_t lo = reg->ff_astar_off[bkid];
                  const uint32_t hi = reg->ff_astar_off[bkid + 1];
                  if (unlikely(lo < hi))
                     queue_prod_astars(reg, reg->ff_astar_pool, lo, hi);
               }
               if (reg->ff_feeds_out[bkid] && !reg->ff_bank_changed[bkid]) {
                  reg->ff_bank_changed[bkid] = 1;
                  APUSH(reg->changed_ff_banks, bkid);
                  reg->out_pub_dirty = true;
               }
            }
         }
         // 3c. Commit reset-branch memory writes
         if (!reg->vhdl_trap_pending) {
            for (uint32_t k = 0; k < ad->mw_bank_count; k++) {
               const uint32_t mb_i = d->u32_pool[ad->mw_bank_off + k];
               if (commit_mw_bank(reg, mb_i, true, reg->mw_bank_en_mask[mb_i], false))
                  any_state_changed = true;
            }
         }
         else
            break;
      }
      reg->pending_arsts.count = 0;

      // 3d. Apply partial-reset FF X/Z-edge updates (rst_in_d merged vectors)
      for (unsigned pi = 0; !reg->vhdl_trap_pending && pi < reg->pending_arst_xp.count; pi++) {
         const uint32_t ad_i = reg->pending_arst_xp.items[pi];
         reg->arst_xp_pending[ad_i] = 0;

         const core_desc_arst_dom_t *ad = &(d->arst_domains[ad_i]);
         for (uint32_t k = 0; k < ad->xedge_p_count; k++) {
            const uint32_t ab_i = d->u32_pool[ad->xedge_p_off + k];
            const core_desc_arst_bank_t *ab = &(d->arst_banks[ab_i]);
            const int64_t ar_ret = (reg->wdirty_bmap != NULL
                   ? call_unit_4s_wd(reg, &(reg->arst_4s[ab_i]))
                   : call_unit_4s(reg, &(reg->arst_4s[ab_i])));
            if (unlikely(ar_ret < 0)) {
               core_record_trap(reg, ar_ret);
               break;
            }
            vhdl_post_4s_check(reg, CORE_NO_SLOT, ar_ret, false);
            reg->st_arst_calls++;
            if (unlikely(reg->wdirty_list != NULL && reg->wdirty_list[0] != 0))
               reg->out_pub_dirty = true;
            bump_b_epoch_any(reg);
            any_state_changed = true;
            if (h->step_gating_ok)
               desc_smask_or(reg->dirty_steps, d->u64_pool, ab->dirty_steps);

            for (uint32_t j = 0; j < ab->aff_ff_count; j++) {
               const uint32_t bkid = d->u32_pool[ab->aff_ff_off + j];
               const core_desc_ff_bank_t *bk = &(d->ff_banks[bkid]);
               uint64_t acc = 0;
               const uint64_t *bp = reg->state_b + bk->state_off;
               for (uint32_t w = 0; w < bk->nwords; w++)
                  acc |= bp[w];
               reg_unit_xbit_put(reg, reg->ff_cur_has_x, bkid, bk->x_bit, acc != 0);
               bump_xbit_b_epoch(reg, bk->x_bit);
               set_ff_bank_dirty(reg, bkid);
               mark_dirty_banks(reg, bk->cons_ff_off, bk->cons_ff_count,
                                bk->cons_mw_off, bk->cons_mw_count);
               if (reg->ff_feeds_deriv_clk[bkid])
                  reg->deriv_clk_ff_chg = true;
               if (reg->ff_feeds_deriv_arst[bkid])
                  reg->deriv_arst_ff_chg = true;
               if (unlikely(reg->n_unfired_astars > 0 && reg->ff_astar_off != NULL)) {
                  const uint32_t lo = reg->ff_astar_off[bkid];
                  const uint32_t hi = reg->ff_astar_off[bkid + 1];
                  if (unlikely(lo < hi))
                     queue_prod_astars(reg, reg->ff_astar_pool, lo, hi);
               }
               if (reg->ff_feeds_out[bkid] && !reg->ff_bank_changed[bkid]) {
                  reg->ff_bank_changed[bkid] = 1;
                  APUSH(reg->changed_ff_banks, bkid);
                  reg->out_pub_dirty = true;
               }
            }
         }
      }
      reg->pending_arst_xp.count = 0;

      // 4. Settle combinational logic & latches driven by newly committed state.
      //    For IEEE 1076 VHDL FF commits (vhdl_only), defer post-FF comb
      //    evaluation to t + 1d Phase A so FF -> out lands at t + 1d and
      //    FF -> comb -> out lands at t + 2d.
      if (!vhdl_only && !reg->vhdl_trap_pending) {
         if (unlikely(reg->dirty_astars.count > 0))
            (void)check_unfired_astars(reg, reg->pending_ff_banks.items, n_clk_bks);
         ran_steps = eval_region_steps(reg, false, false);
         if (!reg->vhdl_trap_pending && unlikely(reg->dirty_astars.count > 0)) {
            bool dclk = reg->deriv_clk_step_chg;
            bool darst = reg->deriv_arst_step_chg;
            while (!reg->vhdl_trap_pending && reg->dirty_astars.count > 0
                   && check_unfired_astars(reg, NULL, 0)) {
               ran_steps |= eval_region_steps(reg, false,
                                              !reg->d.hdr->step_gating_ok);
               dclk |= reg->deriv_clk_step_chg;
               darst |= reg->deriv_arst_step_chg;
            }
            reg->deriv_clk_step_chg = dclk;
            reg->deriv_arst_step_chg = darst;
         }
      }
      if (unlikely(!vhdl_only && mt_calibrating)) {
         const uint64_t dt_ns = get_timestamp_ns() - mt_st_t0;
         const bool jit_ready = (reg->st_nba_steps >= 110
                                 && !mgr_llvm_busy(mgr));
         const bool valid = (n_clk_bks >= mt_min_bks && any_state_changed
                             && jit_ready);
         if (reg->mt == NULL) {
            if (svcore_mt_lazy_record_st(&reg->mt_lazy, dt_ns, valid,
                                         jit_ready)) {
               svcore_mt_init_region(mgr, rt_island_model_jit(m), reg);
               svcore_mt_seed_from_lazy(reg->mt, &reg->mt_lazy);
            }
         }
         else if (valid) {
            svcore_mt_record_st_sample(reg->mt, dt_ns);
         }
      }
      }

      if (unlikely(vhdl_only && is_mixed_vhdl)) {
         const uint32_t kept = saved_sv_ff.count + saved_sv_mw.count
            + saved_sv_ar.count + saved_sv_axp.count;
         if (kept > 0 && reg->vhdl_mode == VHDL_MODE_CORE
             && !reg->vhdl_trap_pending
             && !__atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE)) {
            if (prev_dsteps != NULL) {
               if (reg->vhdl_deferred_steps == NULL)
                  reg->vhdl_deferred_steps = xcalloc_array(MAX(1u, reg->smw),
                                                           sizeof(uint64_t));
               bool any_new = false;
               for (uint32_t w = 0; w < reg->smw; w++) {
                  const uint64_t nb = reg->dirty_steps[w] & ~prev_dsteps[w];
                  if (nb != 0) {
                     reg->vhdl_deferred_steps[w] |= nb;
                     any_new = true;
                  }
                  reg->dirty_steps[w] = prev_dsteps[w];
               }
               if (any_new)
                  reg->vhdl_has_def_steps = true;
            }
            for (unsigned pi = 0; pi < saved_sv_ff.count; pi++)
               APUSH(reg->pending_ff_banks, saved_sv_ff.items[pi]);
            for (unsigned pi = 0; pi < saved_sv_mw.count; pi++)
               APUSH(reg->pending_mw_banks, saved_sv_mw.items[pi]);
            for (unsigned pi = 0; pi < saved_sv_ar.count; pi++)
               APUSH(reg->pending_arsts, saved_sv_ar.items[pi]);
            for (unsigned pi = 0; pi < saved_sv_axp.count; pi++)
               APUSH(reg->pending_arst_xp, saved_sv_axp.items[pi]);
            reg->n_pending_commits = kept;
            reg->in_commit_q = true;
            APUSH(mgr->commit_regs, reg);
         }
         if (prev_dsteps != NULL && prev_dsteps != prev_dsteps_s)
            free(prev_dsteps);
         ACLEAR(saved_sv_ff);
         ACLEAR(saved_sv_mw);
         ACLEAR(saved_sv_ar);
         ACLEAR(saved_sv_axp);
      }

      if ((reg->d.hdr->flags & CORE_REG_VHDL) != 0
          && reg->vhdl_mode == VHDL_MODE_CORE
          && (reg->vhdl_trap_pending
              || __atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE))) {
         ACLEAR(vhdl_comm_ff);
         ACLEAR(vhdl_comm_mw);
         vhdl_core_demote(m, reg);
      }
      else if (vhdl_only) {
         if (reg->out_pub_dirty || reg->has_always_out)
            (void)publish_region_outputs(m, reg, false);
         if (any_state_changed
             && (core_smask_any(reg->dirty_steps, reg->smw)
                 || reg->vhdl_has_def_steps
                 || reg->dirty_astars.count > 0
                 || reg->deriv_clk_ff_chg
                 || reg->deriv_arst_ff_chg)) {
            if (unlikely(!reg->obs_steps_built))
               vhdl_build_obs_steps_mask(reg);
            const bool need_obs_delta = reg->obs_steps_mask == NULL
               || reg->mgr->wave_attached
               || reg->has_always_out
               || reg->has_comb_viols
               || reg->has_sva_dis
               || reg->has_svas
               || reg->vhdl_has_def_steps
               || vhdl_dirty_steps_hit_9s_ext(reg)
               || (h->flags & CORE_REG_MIXED_FUSED) != 0
               || reg->dirty_astars.count > 0
               || reg->deriv_clk_ff_chg
               || reg->deriv_arst_ff_chg
               || smask_overlaps(reg->dirty_steps, reg->obs_steps_mask, reg->smw)
               || (reg->vhdl_has_def_steps && reg->vhdl_deferred_steps != NULL
                   && smask_overlaps(reg->vhdl_deferred_steps,
                                     reg->obs_steps_mask, reg->smw));
            if (need_obs_delta) {
               reg->vhdl_post_ff_dirty = true;
               for (unsigned pi = 0; pi < vhdl_comm_ff.count; pi++)
                  APUSH(reg->vhdl_post_ff_banks, vhdl_comm_ff.items[pi]);
               for (unsigned pi = 0; pi < vhdl_comm_mw.count; pi++)
                  APUSH(reg->vhdl_post_mw_banks, vhdl_comm_mw.items[pi]);
               mgr_enqueue_dirty(reg);
            }
            else {
               // Only internal FF->comb->FF.d steps are dirty (zero external
               // observers at t+1d). Settle them inline to avoid an extra
               // kernel delta round-trip while keeping FF.d exact.
               (void)eval_region_steps(reg, false, false);
               if (reg->wdirty_list != NULL)
                  clear_wdirty(reg);
               else if (reg->out_pub_dirty && reg->ran_steps != NULL
                        && reg->smw > 0)
                  memset(reg->ran_steps, 0,
                         (size_t)reg->smw * sizeof(uint64_t));
               reg->out_pub_dirty = false;
               if (unlikely(reg->vhdl_trap_pending
                            || __atomic_load_n(&reg->vhdl_deopt_pending,
                                               __ATOMIC_ACQUIRE))) {
                  reg->vhdl_post_ff_dirty = true;
                  for (unsigned pi = 0; pi < vhdl_comm_ff.count; pi++)
                     APUSH(reg->vhdl_post_ff_banks, vhdl_comm_ff.items[pi]);
                  for (unsigned pi = 0; pi < vhdl_comm_mw.count; pi++)
                     APUSH(reg->vhdl_post_mw_banks, vhdl_comm_mw.items[pi]);
                  vhdl_core_demote(m, reg);
               }
            }
         }
         ACLEAR(vhdl_comm_ff);
         ACLEAR(vhdl_comm_mw);
      }
      else if (any_state_changed || ran_steps) {
         if (unlikely(reg->has_comb_viols))
            note_comb_viols_eval(reg);
         if (unlikely(reg->has_sva_dis))
            core_sva_check_disables(reg);
         // 5. Check derived clocks & derived async resets driven by committed FFs
         if (reg->deriv_clk_doms.count > 0
             && (reg->deriv_clk_always || reg->deriv_clk_ff_chg
                 || reg->deriv_clk_step_chg)) {
            reg->deriv_clk_ff_chg = false;
            if (check_clk_domains(reg, true))
               mgr_enqueue_dirty(reg);
         }
         if (reg->deriv_arst_doms.count > 0
             && (reg->deriv_arst_always || reg->deriv_arst_ff_chg
                 || reg->deriv_arst_step_chg)) {
            reg->deriv_arst_ff_chg = false;
            if (check_arst_domains(reg, true) && reg->n_triggered_clks > 0)
               mgr_enqueue_dirty(reg);
         }

         if (unlikely(reg->is_vhdl)
             && reg->vhdl_mode == VHDL_MODE_CORE
             && (reg->vhdl_trap_pending
                 || __atomic_load_n(&reg->vhdl_deopt_pending, __ATOMIC_ACQUIRE))) {
            vhdl_core_demote(m, reg);
         }
         else if ((!reg->is_vhdl || reg->vhdl_mode == VHDL_MODE_CORE)
                  && (reg->out_pub_dirty || reg->has_always_out))
            (void)publish_region_outputs(m, reg, false);
      }
   }

   if (batch != sbuf)
      free(batch);

   mgr->any_commits = (mgr->commit_regs.count > 0);
   return true;
}

bool rt_svcore_commit(rt_model_t *m, rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->any_commits)
      return true;
   return core_run_fast(m, mgr, core_commit_inner, NULL);
}

////////////////////////////////////////////////////////////////////////////////
// SVCORE-MT Runtime Callbacks & Region Schedule Builder

static inline void mt_u32_push(uint32_t **arr, uint32_t *cnt, uint32_t *cap,
                               uint32_t val)
{
   if (unlikely(*cnt >= *cap)) {
      *cap = *cap == 0 ? 32u : (*cap * 2u);
      *arr = xrealloc_array(*arr, *cap, sizeof(uint32_t));
   }
   (*arr)[(*cnt)++] = val;
}

static inline bool xbit_test_mt(const core_rt_region_t *reg, uint32_t bit)
{
   if (reg->n_x_slots == 0)
      return false;
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   return (__atomic_load_n(&reg->has_x[bit >> 6], __ATOMIC_ACQUIRE)
           & (UINT64_C(1) << (bit & 63u))) != 0;
}

static inline bool desc_xmask_overlaps_mt(const core_rt_region_t *reg,
                                          const uint64_t *u64_pool,
                                          core_desc_smask_t sm)
{
   const uint64_t *src = u64_pool + sm.off;
   for (uint32_t k = 0; k < sm.n_w; k++) {
      if ((__atomic_load_n(&reg->has_x[(uint32_t)sm.lo_w + k], __ATOMIC_ACQUIRE)
           & src[k]) != 0u)
         return true;
   }
   return false;
}

static inline bool reg_unit_has_x_mt(const core_rt_region_t *reg,
                                     const uint8_t *prod_has_x,
                                     uint32_t unit_idx, uint32_t bit)
{
   if (unlikely(reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u))
      return prod_has_x[unit_idx] != 0;
   return xbit_test_mt(reg, bit);
}

static inline void reg_unit_xbit_put_mt(core_rt_region_t *reg,
                                        uint8_t *prod_has_x,
                                        uint32_t prod_idx, uint32_t bit,
                                        bool v)
{
   if (reg->n_x_slots == 0)
      return;
   if (unlikely(reg->x_bit_overflow && bit >= CORE_XMASK_MAX_BITS - 1u)) {
      const uint8_t old = prod_has_x[prod_idx];
      const uint8_t nw  = v ? 1u : 0u;
      if (old != nw) {
         prod_has_x[prod_idx] = nw;
         const uint32_t sb = CORE_XMASK_MAX_BITS - 1u;
         const uint64_t mask = UINT64_C(1) << (sb & 63u);
         if (nw) {
            if (__atomic_fetch_add(&reg->sat_x_cnt, 1u, __ATOMIC_ACQ_REL) == 0u) {
               __atomic_fetch_or(&reg->has_x[sb >> 6], mask, __ATOMIC_RELEASE);
               __atomic_add_fetch(&reg->has_x_set_epoch, 1u, __ATOMIC_RELEASE);
            }
         }
         else {
            if (__atomic_sub_fetch(&reg->sat_x_cnt, 1u, __ATOMIC_ACQ_REL) == 0u)
               __atomic_fetch_and(&reg->has_x[sb >> 6], ~mask, __ATOMIC_RELEASE);
         }
      }
      return;
   }
   if (bit >= reg->n_x_slots)
      bit = reg->n_x_slots - 1u;
   const uint64_t mask = UINT64_C(1) << (bit & 63u);
   const bool cur_bit =
      (__atomic_load_n(&reg->has_x[bit >> 6], __ATOMIC_RELAXED) & mask) != 0;
   if (unlikely(v != cur_bit)) {
      if (v) {
         __atomic_fetch_or(&reg->has_x[bit >> 6], mask, __ATOMIC_RELEASE);
         __atomic_add_fetch(&reg->has_x_set_epoch, 1u, __ATOMIC_RELEASE);
      }
      else {
         __atomic_fetch_and(&reg->has_x[bit >> 6], ~mask, __ATOMIC_RELEASE);
      }
   }
}

static inline void bump_xbit_b_epoch_mt(core_rt_region_t *reg, uint32_t xb)
{
   if (reg->n_x_slots == 0)
      return;
   const uint32_t bkt = xb < reg->n_x_slots ? xb : (reg->n_x_slots - 1u);
   const uint64_t e = __atomic_add_fetch(&reg->b_epoch, 1u, __ATOMIC_ACQ_REL);
   __atomic_store_n(&reg->xbit_b_epoch[bkt], e, __ATOMIC_RELEASE);
}

static __attribute__((noinline)) bool unit_can_run_2s_slow_mt(
   const core_rt_region_t *reg, core_desc_smask_t dep_mask,
   uint32_t grp_off, uint32_t grp_count, core_bail_state_t *bs)
{
   const uint64_t *sb = reg->state_b;
   const uint64_t *u64_pool = reg->d.u64_pool;
   const core_desc_rd_grp_t *grps = reg->d.rd_grps + grp_off;
   const core_slot_range_t *srs = reg->d.slot_ranges;

   if (likely(bs->clean_epoch != 0)) {
      if (bs->clean_val == 0) {
         if (likely(sb[bs->x_hint] != 0))
            return false;
      }
      else if (bs->clean_val == 1) {
         const uint64_t cur = __atomic_load_n(&reg->b_epoch, __ATOMIC_ACQUIRE);
         const uint64_t ce  = bs->clean_epoch;
         if (!desc_xmask_overlaps_mt(reg, u64_pool, dep_mask)) {
            bs->clean_val = 2;
            bs->clean_epoch =
               __atomic_load_n(&reg->has_x_set_epoch, __ATOMIC_ACQUIRE);
            return bail_allow_2s(bs);
         }
         for (uint32_t g = 0; g < grp_count; g++) {
            const uint32_t xb = grps[g].x_bit;
            if (!xbit_test_mt(reg, xb)
                || __atomic_load_n(&reg->xbit_b_epoch[xb], __ATOMIC_ACQUIRE) <= ce)
               continue;
            uint32_t hint = 0;
            if (slot_ranges_have_x(sb, srs + grps[g].sr_off,
                                   grps[g].sr_count, &hint)) {
               bs->x_hint = hint;
               bs->clean_val = 0;
               bs->clean_epoch = cur;
               return false;
            }
         }
         bs->clean_epoch = cur;
         return bail_allow_2s(bs);
      }
   }

   for (uint32_t g = 0; g < grp_count; g++) {
      if (!xbit_test_mt(reg, grps[g].x_bit))
         continue;
      uint32_t hint = 0;
      if (slot_ranges_have_x(sb, srs + grps[g].sr_off,
                             grps[g].sr_count, &hint)) {
         bs->x_hint = hint;
         bs->clean_val = 0;
         bs->clean_epoch = __atomic_load_n(&reg->b_epoch, __ATOMIC_ACQUIRE);
         return false;
      }
   }
   bs->clean_val = 1;
   bs->clean_epoch = __atomic_load_n(&reg->b_epoch, __ATOMIC_ACQUIRE);
   return bail_allow_2s(bs);
}

static inline bool unit_can_run_2s_mt(const core_rt_region_t *reg,
                                      core_desc_smask_t dep_mask,
                                      uint32_t grp_off, uint32_t grp_count,
                                      core_bail_state_t *bs)
{
   if (likely(bs->clean_val == 2)) {
      if (likely(bs->clean_epoch
                 == __atomic_load_n(&reg->has_x_set_epoch, __ATOMIC_ACQUIRE)))
         return bail_allow_2s(bs);
   }
   else if (likely(bs->clean_epoch != 0)) {
      if (bs->clean_val == 0) {
         if (likely(reg->state_b[bs->x_hint] != 0))
            return false;
      }
      else {
         if (likely(bs->clean_epoch
                    == __atomic_load_n(&reg->b_epoch, __ATOMIC_ACQUIRE)))
            return bail_allow_2s(bs);
         return unit_can_run_2s_slow_mt(reg, dep_mask, grp_off, grp_count, bs);
      }
   }
   if (unlikely(desc_xmask_overlaps_mt(reg, reg->d.u64_pool, dep_mask)))
      return unit_can_run_2s_slow_mt(reg, dep_mask, grp_off, grp_count, bs);
   bs->clean_val = 2;
   bs->clean_epoch = __atomic_load_n(&reg->has_x_set_epoch, __ATOMIC_ACQUIRE);
   return bail_allow_2s(bs);
}

static inline void wdirty_mark_slot_mt(svcore_mt_worker_t *w, uint32_t slot)
{
   const uint32_t wd = slot >> 6;
   const uint64_t bit = UINT64_C(1) << (slot & 63u);
   if ((w->wdirty_bmap[wd] & bit) == 0u) {
      w->wdirty_bmap[wd] |= bit;
      w->wdirty_list[++w->wdirty_list[0]] = slot;
   }
}

static inline void zero_slot_ranges_b_wd_mt(core_rt_region_t *reg,
                                            svcore_mt_worker_t *w,
                                            uint32_t wr_off, uint32_t wr_count)
{
   const core_slot_range_t *srs = reg->d.slot_ranges + wr_off;
   uint64_t *sb = reg->state_b;
   for (uint32_t i = 0; i < wr_count; i++) {
      const uint32_t base = srs[i].slot;
      const uint32_t nw   = srs[i].nwords;
      for (uint32_t k = 0; k < nw; k++) {
         if (sb[base + k] != 0u) {
            sb[base + k] = 0u;
            wdirty_mark_slot_mt(w, base + k);
         }
      }
   }
}

static inline int64_t call_unit_2s_wd_mt(core_rt_region_t *reg,
                                         svcore_mt_worker_t *w,
                                         core_jit_fn_t *jf,
                                         jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn_wd);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, false, true, false, fn);
      return ((svcore_step_2s_wd_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b,
                                          reg->mem_clean, w->wdirty_bmap,
                                          w->wdirty_list, jf->smap);
   }
   rt_svcore_mgr_t *mgr = reg->mgr;
   core_unit_code_t *uc = jf->code_wd;
   if (uc != NULL && mgr != NULL && mgr->loader != NULL
       && opt_get_int(OPT_JIT_THRESHOLD) > 0) {
      fn = load_acquire(&uc->hot_fn);
      if (fn != NULL)
         store_release(&jf->raw_fn_wd, fn);
      else
         mgr_maybe_tierup(mgr, &reg->d.bc, jf->shape_idx, false, true,
                          uc, &fn, &jf->raw_fn_wd);
      if (fn != NULL) {
         if (unlikely(mgr->verify_llvm))
            core_verify_call(reg, jf, false, true, false, fn);
         return ((svcore_step_2s_wd_fn_t)fn)(reg->state_a, reg->mem_a, reg->mem_b,
                                             reg->mem_clean, w->wdirty_bmap,
                                             w->wdirty_list, jf->smap);
      }
   }
   return core_bc_interp(svcore_ensure_bc(reg), jf->shape_idx, false, true,
                         reg->state_a, NULL, NULL, NULL,
                         (uint64_t *const *)reg->mem_a,
                         (uint64_t *const *)reg->mem_b,
                         (uint64_t *const *)reg->mem_clean,
                         w->wdirty_bmap, w->wdirty_list, jf->smap);
}

static inline int64_t call_unit_4s_wd_mt(core_rt_region_t *reg,
                                         svcore_mt_worker_t *w,
                                         core_jit_fn_t *jf,
                                         jit_scalar_t *args, tlab_t *tlab)
{
   (void)args; (void)tlab;
   void *fn = load_acquire(&jf->raw_fn_wd);
   if (likely(fn != NULL)) {
      if (unlikely(reg->mgr != NULL && reg->mgr->verify_llvm))
         core_verify_call(reg, jf, true, true, false, fn);
      return ((svcore_step_4s_wd_fn_t)fn)(reg->state_a, reg->state_b, reg->mem_a,
                                          reg->mem_b, w->wdirty_bmap,
                                          w->wdirty_list, jf->smap);
   }
   rt_svcore_mgr_t *mgr = reg->mgr;
   core_unit_code_t *uc = jf->code_wd;
   if (uc != NULL && mgr != NULL && mgr->loader != NULL
       && opt_get_int(OPT_JIT_THRESHOLD) > 0) {
      fn = load_acquire(&uc->hot_fn);
      if (fn != NULL)
         store_release(&jf->raw_fn_wd, fn);
      else
         mgr_maybe_tierup(mgr, &reg->d.bc, jf->shape_idx, true, true,
                          uc, &fn, &jf->raw_fn_wd);
      if (fn != NULL) {
         if (unlikely(mgr->verify_llvm))
            core_verify_call(reg, jf, true, true, false, fn);
         return ((svcore_step_4s_wd_fn_t)fn)(reg->state_a, reg->state_b, reg->mem_a,
                                             reg->mem_b, w->wdirty_bmap,
                                             w->wdirty_list, jf->smap);
      }
   }
   return core_bc_interp(svcore_ensure_bc(reg), jf->shape_idx, true, true,
                         reg->state_a, reg->state_b, NULL, NULL,
                         (uint64_t *const *)reg->mem_a,
                         (uint64_t *const *)reg->mem_b,
                         (uint64_t *const *)reg->mem_clean,
                         w->wdirty_bmap, w->wdirty_list, jf->smap);
}

static inline void mt_or_ff_dirty_bmask(svcore_mt_worker_t *w,
                                        const uint64_t fm[4])
{
   w->ff_dirty_acc[0] |= fm[0];
   w->ff_dirty_acc[1] |= fm[1];
   w->ff_dirty_acc[2] |= fm[2];
   w->ff_dirty_acc[3] |= fm[3];
}

static inline void mt_or_ff_dirty_smask(core_rt_region_t *reg,
                                        svcore_mt_worker_t *w,
                                        core_desc_smask_t sm)
{
   const uint64_t *src = reg->bank_mask_pool + sm.off;
   uint64_t *dst = w->ff_dirty_acc + sm.lo_w;
   for (uint32_t k = 0; k < sm.n_w; k++)
      dst[k] |= src[k];
}

static inline void mt_scatter_smask_to_tasks(svcore_mt_reg_t *mt,
                                             const uint64_t *u64_pool,
                                             core_desc_smask_t sm)
{
   const uint32_t nsteps = mt->n_steps;
   const uint64_t *src = u64_pool + sm.off;
   for (uint32_t k = 0; k < sm.n_w; k++) {
      uint64_t bits = src[k];
      const uint32_t base = ((uint32_t)sm.lo_w + k) * 64u;
      while (bits != 0u) {
         const uint32_t si = base + (uint32_t)__builtin_ctzll(bits);
         bits &= bits - 1u;
         if (likely(si < nsteps))
            svcore_mt_mark_task_step(mt, mt->step_to_task[si],
                                     mt->step_local_idx[si]);
      }
   }
}

void svcore_rt_mt_init_tls(jit_t *jit, tlab_t *tlab, jit_scalar_t *args)
{
   core_jit        = jit;
   core_tlab       = tlab;
   core_batch_args = args;
}

uint32_t svcore_rt_mt_state_words(const core_rt_region_t *reg)
{
   return reg->d.hdr->n_state_words;
}

void svcore_rt_mt_restore_presampled_to_dirty(core_rt_region_t *reg,
                                              const svcore_mt_reg_t *mt)
{
   if (reg->bank_mask_ok) {
      for (unsigned w = 0; w < 4u; w++)
         reg->ff_dirty_mask[w] |= mt->presampled_ff[w];
   }
   else if (reg->bank_dyn_mask_ok) {
      for (uint32_t w = 0; w < mt->ff_mask_words; w++)
         reg->ff_dirty_words[w] |= mt->presampled_ff[w];
   }
}

bool svcore_rt_mt_ff_is_pending(const core_rt_region_t *reg, uint32_t bkid)
{
   return reg->ff_bank_pending[bkid] != 0;
}

bool svcore_rt_mt_ff_is_dirty_and_clear(core_rt_region_t *reg, uint32_t bkid)
{
   const uint32_t w = bkid >> 6;
   const uint64_t bit = UINT64_C(1) << (bkid & 63u);
   uint64_t *slot = reg->bank_mask_ok
      ? &(reg->ff_dirty_mask[w]) : &(reg->ff_dirty_words[w]);
   if ((__atomic_load_n(slot, __ATOMIC_ACQUIRE) & bit) == 0u)
      return false;
   const uint64_t old = __atomic_fetch_and(slot, ~bit, __ATOMIC_ACQ_REL);
   return (old & bit) != 0u;
}

const uint64_t *svcore_rt_mt_ff_dirty_ptr(const core_rt_region_t *reg)
{
   return reg->bank_mask_ok ? reg->ff_dirty_mask : reg->ff_dirty_words;
}

void svcore_rt_mt_seed_initial_dirty(core_rt_region_t *reg, svcore_mt_reg_t *mt)
{
   if (mt->n_ff_banks > 0) {
      memset(mt->pending_ff_mask, 0, mt->ff_mask_words * sizeof(uint64_t));
      for (unsigned pi = 0; pi < reg->pending_ff_banks.count; pi++) {
         const uint32_t b = reg->pending_ff_banks.items[pi];
         mt->pending_ff_mask[b >> 6] |= UINT64_C(1) << (b & 63u);
      }
   }

   const uint32_t smw = reg->smw;
   const uint32_t nsteps = mt->n_steps;
   for (uint32_t w = 0; w < smw; w++) {
      uint64_t bits = reg->dirty_steps[w];
      if (bits == 0u)
         continue;
      reg->dirty_steps[w] = 0u;
      const uint32_t base = w * 64u;
      while (bits != 0u) {
         const uint32_t si = base + (uint32_t)__builtin_ctzll(bits);
         bits &= bits - 1u;
         if (likely(si < nsteps))
            svcore_mt_mark_task_step(mt, mt->step_to_task[si],
                                     mt->step_local_idx[si]);
      }
   }
}

void svcore_rt_mt_commit_ff_bank(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                 svcore_mt_worker_t *w, uint32_t b,
                                 bool wdirty)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   reg->ff_bank_pending[b] = 0;

   if (unlikely(reg->n_unfired_astars > 0 && reg->ff_astar_off != NULL)) {
      if (reg->ff_astar_off[b] < reg->ff_astar_off[b + 1u])
         mt_u32_push(&w->astar_ff_hits, &w->n_astar_ff_hits,
                     &w->astar_ff_cap, b);
   }

   const core_desc_ff_bank_t *bk = &(d->ff_banks[b]);
   uint64_t *sa = reg->state_a + bk->state_off;
   uint64_t *sb = reg->state_b + bk->state_off;
   const uint64_t *na = reg->next_a + bk->next_off;
   const size_t nbytes = (size_t)bk->nwords * sizeof(uint64_t);
   const bool is_4s = (reg->ff_bank_4s[b] != 0);
   const bool clear_x = (!is_4s && unlikely(
      reg_unit_has_x_mt(reg, reg->ff_cur_has_x, b, bk->x_bit)));

   const uint32_t rcnt = (reg->ff_run_cnt != NULL) ? reg->ff_run_cnt[b] : bk->sub_count;
   if (!(rcnt > 1u && bk->nwords <= 4u && h->step_gating_ok)) {
      if (!is_4s && !clear_x) {
         if (memcmp(sa, na, nbytes) == 0) {
            w->st_ff_unchg++;
            return;
         }
      }
      else if (is_4s) {
         const uint64_t *nb = reg->next_b + bk->next_off;
         if (memcmp(sa, na, nbytes) == 0 && memcmp(sb, nb, nbytes) == 0) {
            reg_unit_xbit_put_mt(reg, reg->ff_cur_has_x, b,
                                 bk->x_bit, reg->ff_bank_has_x[b] != 0);
            w->st_ff_unchg++;
            return;
         }
      }
   }

   if (rcnt > 1u && h->step_gating_ok) {
      const core_rt_ff_run_t *runs = reg->ff_runs + reg->ff_run_off[b];
      const uint64_t *nb = is_4s ? (reg->next_b + bk->next_off) : NULL;
      bool changed = false;
      bool b_changed = false;
      uint32_t cflags = 0;

      for (uint32_t ri = 0; ri < rcnt; ri++) {
         const core_rt_ff_run_t *run = &(runs[ri]);
         const uint32_t rel = run->rel_off;
         const uint32_t snw = run->nwords;
         bool sub_chg = false;

         if (likely(!is_4s && !clear_x && !wdirty)) {
            uint64_t diff_a = 0;
            for (uint32_t k = 0; k < snw; k++)
               diff_a |= (sa[rel + k] ^ na[rel + k]);
            if (diff_a != 0) {
               for (uint32_t k = 0; k < snw; k++)
                  sa[rel + k] = na[rel + k];
               sub_chg = true;
            }
         }
         else if (is_4s && !wdirty) {
            uint64_t diff_a = 0, diff_b = 0, b01 = 0;
            for (uint32_t k = 0; k < snw; k++) {
               diff_a |= (sa[rel + k] ^ na[rel + k]);
               diff_b |= (sb[rel + k] ^ nb[rel + k]);
               b01 |= (~sb[rel + k] & nb[rel + k]);
            }
            if (diff_a != 0) {
               for (uint32_t k = 0; k < snw; k++)
                  sa[rel + k] = na[rel + k];
            }
            if (diff_b != 0) {
               for (uint32_t k = 0; k < snw; k++)
                  sb[rel + k] = nb[rel + k];
               if (b01 != 0)
                  b_changed = true;
            }
            sub_chg = ((diff_a | diff_b) != 0);
         }
         else {
            for (uint32_t k = 0; k < snw; k++) {
               bool wc = false;
               if (sa[rel + k] != na[rel + k]) {
                  sa[rel + k] = na[rel + k];
                  sub_chg = true;
                  wc = true;
               }
               if (is_4s) {
                  if (sb[rel + k] != nb[rel + k]) {
                     if ((~sb[rel + k] & nb[rel + k]) != 0)
                        b_changed = true;
                     sb[rel + k] = nb[rel + k];
                     sub_chg = true;
                     wc = true;
                  }
               }
               else if (clear_x && sb[rel + k] != 0u) {
                  sb[rel + k] = 0u;
                  sub_chg = true;
                  wc = true;
               }
               if (wdirty && wc)
                  wdirty_mark_slot_mt(w, bk->state_off + rel + k);
            }
         }

         if (sub_chg) {
            changed = true;
            mt_scatter_smask_to_tasks(mt, d->u64_pool, run->dirty_steps);
            if (reg->bank_mask_ok)
               mt_or_ff_dirty_bmask(w, run->ff_mask);
            else
               mt_or_ff_dirty_smask(reg, w, run->ff_smask);
            w->mw_dirty_acc |= run->mw_mask;
            cflags |= run->flags;
         }
      }

      if (is_4s) {
         reg_unit_xbit_put_mt(reg, reg->ff_cur_has_x, b,
                              bk->x_bit, reg->ff_bank_has_x[b] != 0);
         if (unlikely(reg->n_9s_ext_units > 0))
            vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                          bk->x_bit);
      }
      else if (clear_x) {
         reg_unit_xbit_put_mt(reg, reg->ff_cur_has_x, b,
                              bk->x_bit, false);
         if (unlikely(reg->d.hdr->flags & CORE_REG_VHDL)) {
            reg_9s_clear_mt(reg, bk->x_bit);
            if (unlikely(reg->n_9s_ext_units > 0))
               vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                             bk->x_bit);
         }
      }

      if (b_changed)
         bump_xbit_b_epoch_mt(reg, bk->x_bit);

      if (changed) {
         w->any_state_changed = true;
         if (cflags & CORE_CHG_FEEDS_DCLK)
            w->deriv_clk_ff_chg = true;
         if (cflags & CORE_CHG_FEEDS_DARST)
            w->deriv_arst_ff_chg = true;
         if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT)) {
            mt_u32_push(&w->changed_ff_hits, &w->n_changed_ff_hits,
                        &w->changed_ff_cap, b);
            w->out_pub_dirty = true;
         }
      }
      else {
         w->st_ff_unchg++;
      }
      return;
   }

   bool changed = false;
   bool b_changed = false;
   if (is_4s) {
      const uint64_t *nb = reg->next_b + bk->next_off;
      if (wdirty) {
         for (uint32_t k = 0; k < bk->nwords; k++) {
            bool wc = false;
            if (sa[k] != na[k]) { sa[k] = na[k]; changed = true; wc = true; }
            if (sb[k] != nb[k]) {
               if ((~sb[k] & nb[k]) != 0) b_changed = true;
               sb[k] = nb[k]; changed = true; wc = true;
            }
            if (wc) wdirty_mark_slot_mt(w, bk->state_off + k);
         }
      }
      else {
         if (memcmp(sa, na, nbytes) != 0) { memcpy(sa, na, nbytes); changed = true; }
         if (memcmp(sb, nb, nbytes) != 0) {
            uint64_t b01 = 0;
            for (uint32_t k = 0; k < bk->nwords; k++) {
               b01 |= (~sb[k] & nb[k]);
               sb[k] = nb[k];
            }
            if (b01 != 0) b_changed = true;
            changed = true;
         }
      }
      reg_unit_xbit_put_mt(reg, reg->ff_cur_has_x, b,
                           bk->x_bit, reg->ff_bank_has_x[b] != 0);
      if (unlikely(reg->n_9s_ext_units > 0))
         vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                       bk->x_bit);
   }
   else if (clear_x) {
      if (wdirty) {
         for (uint32_t k = 0; k < bk->nwords; k++) {
            bool wc = false;
            if (sa[k] != na[k]) { sa[k] = na[k]; changed = true; wc = true; }
            if (sb[k] != 0u) { sb[k] = 0u; wc = true; }
            if (wc) wdirty_mark_slot_mt(w, bk->state_off + k);
         }
         changed = true;
      }
      else {
         if (memcmp(sa, na, nbytes) != 0) { memcpy(sa, na, nbytes); changed = true; }
         memset(sb, 0, nbytes);
         changed = true;
      }
      reg_unit_xbit_put_mt(reg, reg->ff_cur_has_x, b,
                           bk->x_bit, false);
      if (unlikely(reg->d.hdr->flags & CORE_REG_VHDL)) {
         reg_9s_clear(reg, bk->x_bit);
         if (unlikely(reg->n_9s_ext_units > 0))
            vhdl_9s_ext_clear_state_range(reg, bk->state_off, bk->nwords,
                                          bk->x_bit);
      }
   }
   else if (wdirty) {
      for (uint32_t k = 0; k < bk->nwords; k++) {
         if (sa[k] != na[k]) {
            sa[k] = na[k];
            wdirty_mark_slot_mt(w, bk->state_off + k);
         }
      }
      changed = true;
   }
   else {
      memcpy(sa, na, nbytes);
      changed = true;
   }

   if (b_changed)
      bump_xbit_b_epoch_mt(reg, bk->x_bit);

   if (changed) {
      w->any_state_changed = true;
      mt_scatter_smask_to_tasks(mt, d->u64_pool, bk->dirty_steps);
      if (rcnt == 1u) {
         if (reg->ff_runs != NULL) {
            const core_rt_ff_run_t *run = &(reg->ff_runs[reg->ff_run_off[b]]);
            if (reg->bank_mask_ok)
               mt_or_ff_dirty_bmask(w, run->ff_mask);
            else
               mt_or_ff_dirty_smask(reg, w, run->ff_smask);
            w->mw_dirty_acc |= run->mw_mask;
         }
         else {
            if (reg->bank_mask_ok)
               mt_or_ff_dirty_bmask(w, reg->ff_sub_ff_mask[bk->sub_off]);
            else
               mt_or_ff_dirty_smask(reg, w, reg->ff_sub_ff_smask[bk->sub_off]);
            w->mw_dirty_acc |= reg->ff_sub_mw_mask[bk->sub_off];
         }
      }
      else {
         const uint32_t *pool = d->u32_pool;
         for (uint32_t i = 0; i < bk->cons_ff_count; i++) {
            const uint32_t cb = pool[bk->cons_ff_off + i];
            w->ff_dirty_acc[cb >> 6] |= UINT64_C(1) << (cb & 63u);
         }
         for (uint32_t i = 0; i < bk->cons_mw_count; i++)
            w->mw_dirty_acc |= UINT64_C(1) << pool[bk->cons_mw_off + i];
      }
      if (reg->ff_feeds_deriv_clk[b])
         w->deriv_clk_ff_chg = true;
      if (reg->ff_feeds_deriv_arst[b])
         w->deriv_arst_ff_chg = true;
      if (!wdirty && reg->ff_feeds_out[b]) {
         mt_u32_push(&w->changed_ff_hits, &w->n_changed_ff_hits,
                     &w->changed_ff_cap, b);
         w->out_pub_dirty = true;
      }
   }
   else {
      w->st_ff_unchg++;
   }
}

uint32_t svcore_rt_mt_eval_step(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                svcore_mt_worker_t *w, uint32_t si,
                                bool f4, bool wdirty,
                                uint64_t *local_todo_u, uint32_t cur_task_id,
                                uint64_t *cross_tasks_mask)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_step_t *st = &(d->steps[si]);
   jit_scalar_t *args = core_batch_args;
   tlab_t *tlab = core_tlab;

   if (unlikely(reg->n_unfired_astars > 0 && reg->step_astar_off != NULL)) {
      if (reg->step_astar_off[si] < reg->step_astar_off[si + 1u])
         mt_u32_push(&w->astar_step_hits, &w->n_astar_step_hits,
                     &w->astar_step_cap, si);
   }

   uint32_t cmask = 0;
   if (unlikely(st->kind == CORE_STEP_LATCH)) {
      const core_desc_latch_t *ls = &(d->latch_steps[st->idx]);
      if (unlikely(vhdl_step_pre_check(reg, ls->dep_mask)))
         return 0u;
      core_bail_state_t *bs = &(reg->latch_bail[st->idx]);
      bool ran_2s = false, bailed_2s = false, changed = false;
      if (!f4 && unit_can_run_2s_mt(reg, ls->dep_mask, ls->rd_off, ls->rd_count, bs)) {
         int64_t ret = wdirty
            ? call_unit_2s_wd_mt(reg, w, &(reg->latch_2s[st->idx]), args, tlab)
            : call_unit_2s_at(reg, &(reg->latch_2s[st->idx]), args, tlab);
         if (unlikely(ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         ret = vhdl_strip_2s_ieee_warn(reg, ls->x_bit, ret, reg->is_vhdl);
         if (likely((ret & 1) == 0)) {
            bail_on_ok(bs);
            w->st_latch_2s++;
            ran_2s = true;
            changed = (ret & 2) != 0;
            if (unlikely(reg_unit_has_x_mt(reg, reg->latch_has_x, st->idx, ls->x_bit))) {
               if (wdirty)
                  zero_slot_ranges_b_wd_mt(reg, w, ls->wr_off, ls->wr_count);
               else
                  zero_slot_ranges_b(reg, ls->wr_off, ls->wr_count);
               reg_unit_xbit_put_mt(reg, reg->latch_has_x, st->idx,
                                    ls->x_bit, false);
               changed = true;
            }
         }
         else {
            bail_on_bail(bs);
            w->st_latch_bails++;
            bailed_2s = true;
         }
      }
      if (!ran_2s) {
         const int64_t ret = wdirty
            ? call_unit_4s_wd_mt(reg, w, &(reg->latch_4s[st->idx]), args, tlab)
            : call_unit_4s_at(reg, &(reg->latch_4s[st->idx]), args, tlab);
         if (unlikely(ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         w->st_latch_4s++;
         vhdl_post_4s_check(reg, ls->x_bit, ret, true);
         reg_unit_xbit_put_mt(reg, reg->latch_has_x, st->idx,
                              ls->x_bit, (ret & 1) != 0);
         if (unlikely((ret & 4) != 0))
            bump_xbit_b_epoch_mt(reg, ls->x_bit);
         changed = bailed_2s || ((ret & 2) != 0);
      }
      cmask = changed ? all_grps_mask(st->chg_count) : 0u;
   }
   else {
      const core_desc_comb_t *cp = &(d->comb_parts[st->idx]);
      if (unlikely(vhdl_step_pre_check(reg, cp->dep_mask)))
         return 0u;
      core_bail_state_t *bs = &(reg->comb_bail[st->idx]);
      const bool multi_grp = (!cp->is_scc && d->hdr->step_gating_ok && st->chg_count > 0);
      bool ran_2s = false, bailed_2s = false;
      if (!f4 && unit_can_run_2s_mt(reg, cp->dep_mask, cp->rd_off, cp->rd_count, bs)) {
         int64_t ret = wdirty
            ? call_unit_2s_wd_mt(reg, w, &(reg->comb_2s[st->idx]), args, tlab)
            : call_unit_2s_at(reg, &(reg->comb_2s[st->idx]), args, tlab);
         if (unlikely(ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         ret = vhdl_strip_2s_ieee_warn(reg, cp->x_bit, ret, reg->is_vhdl);
         if (likely((ret & 1) == 0)) {
            bail_on_ok(bs);
            w->st_comb_2s++;
            ran_2s = true;
            cmask = likely(multi_grp)
               ? (uint32_t)((uint64_t)ret >> 3)
               : ((ret & 2) != 0 ? all_grps_mask(st->chg_count) : 0u);
            if (unlikely(reg_unit_has_x_mt(reg, reg->comb_has_x, st->idx, cp->x_bit))) {
               if (wdirty)
                  zero_slot_ranges_b_wd_mt(reg, w, cp->wr_off, cp->wr_count);
               else
                  zero_slot_ranges_b(reg, cp->wr_off, cp->wr_count);
               reg_unit_xbit_put_mt(reg, reg->comb_has_x, st->idx,
                                    cp->x_bit, false);
               cmask = all_grps_mask(st->chg_count);
            }
         }
         else {
            bail_on_bail(bs);
            w->st_comb_bails++;
            bailed_2s = true;
         }
      }
      if (!ran_2s) {
         const int64_t ret = wdirty
            ? call_unit_4s_wd_mt(reg, w, &(reg->comb_4s[st->idx]), args, tlab)
            : call_unit_4s_at(reg, &(reg->comb_4s[st->idx]), args, tlab);
         if (unlikely(ret < 0)) {
            core_record_trap(reg, ret);
            return 0u;
         }
         w->st_comb_4s++;
         reg->comb_4s_cnt[st->idx]++;
         vhdl_post_4s_check(reg, cp->x_bit, ret, true);
         reg_unit_xbit_put_mt(reg, reg->comb_has_x, st->idx,
                              cp->x_bit, (ret & 1) != 0);
         if (unlikely((ret & 4) != 0))
            bump_xbit_b_epoch_mt(reg, cp->x_bit);
         if (unlikely(bailed_2s))
            cmask = all_grps_mask(st->chg_count);
         else
            cmask = likely(multi_grp)
               ? (uint32_t)((uint64_t)ret >> 3)
               : ((ret & 2) != 0 ? all_grps_mask(st->chg_count) : 0u);
      }
   }

   if (cmask != 0u) {
      w->any_step_changed = true;
      const uint32_t chg_off = st->chg_off;
      const core_desc_chg_grp_t *all_grps = d->chg_grps;
      const uint64_t *u64_pool = d->u64_pool;
      const uint32_t nsteps = mt->n_steps;
      uint32_t cflags = 0;

      uint32_t m = cmask;
      while (m != 0u) {
         const uint32_t g = (uint32_t)__builtin_ctz(m);
         m &= m - 1u;
         const uint32_t gi = chg_off + g;
         const core_desc_chg_grp_t *cg = &(all_grps[gi]);
         cflags |= cg->flags;

         if (reg->bank_mask_ok)
            mt_or_ff_dirty_bmask(w, reg->chg_ff_mask[gi]);
         else
            mt_or_ff_dirty_smask(reg, w, reg->chg_ff_smask[gi]);
         w->mw_dirty_acc |= reg->chg_mw_mask[gi];

         // Propagate successor steps: intra-task with 0 atomics, cross-task atomic
         const uint64_t *src = u64_pool + cg->succ.off;
         for (uint32_t k = 0; k < cg->succ.n_w; k++) {
            uint64_t bits = src[k];
            const uint32_t base = ((uint32_t)cg->succ.lo_w + k) * 64u;
            while (bits != 0u) {
               const uint32_t dst = base + (uint32_t)__builtin_ctzll(bits);
               bits &= bits - 1u;
               if (likely(dst < nsteps)) {
                  if (unlikely(dst <= si)) {
                     w->hit_back_edge = true;
                     w->back_todo_acc[dst >> 6] |= UINT64_C(1) << (dst & 63u);
                  }
                  else {
                     const uint32_t dtask = mt->step_to_task[dst];
                     const uint32_t dli   = mt->step_local_idx[dst];
                     if (dtask == cur_task_id) {
                        local_todo_u[dli >> 6] |= UINT64_C(1) << (dli & 63u);
                     }
                     else {
                        svcore_mt_mark_task_step(mt, dtask, dli);
                        *cross_tasks_mask |= (UINT64_C(1) << dtask);
                     }
                  }
               }
            }
         }
      }

      if (unlikely(cflags != 0u)) {
         if (!wdirty && (cflags & CORE_CHG_FEEDS_OUT)) {
            w->ran_steps_acc[si >> 6] |= UINT64_C(1) << (si & 63u);
            w->out_pub_dirty = true;
         }
         if (cflags & CORE_CHG_FEEDS_DCLK)
            w->deriv_clk_step_chg = true;
         if (cflags & CORE_CHG_FEEDS_DARST)
            w->deriv_arst_step_chg = true;
      }
   }

   return cmask;
}

void svcore_rt_mt_presample_ff_bank(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                    svcore_mt_worker_t *w, uint32_t bkid,
                                    bool f4)
{
   // Never speculatively pre-sample cold uncompiled FF banks: avoids j->mir_lock
   // contention and spurious background LLVM compilation of never-triggered banks.
   if (unlikely(load_acquire(&reg->ff_2s[bkid].raw_fn) == NULL
                && load_acquire(&reg->ff_4s[bkid].raw_fn) == NULL))
      return;

   const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[bkid]);
   if (unlikely((reg->d.hdr->flags & CORE_REG_VHDL) != 0
                && vhdl_dep_hits_9s_ext(reg, bk->dep_mask)))
      return;
   core_bail_state_t *bs = &(reg->ff_bail[bkid]);
   jit_scalar_t *args = core_batch_args;
   tlab_t *tlab = core_tlab;
   bool ran_2s = false;
   if (!f4 && unit_can_run_2s_mt(reg, bk->dep_mask, bk->rd_off, bk->rd_count, bs)) {
      int64_t ret = call_ff_2s_at(reg, &(reg->ff_2s[bkid]), args, tlab);
      if (unlikely(ret < 0))
         return;
      if (unlikely((reg->d.hdr->flags & CORE_REG_VHDL) != 0
                   && (ret & CBC_RET_IEEE_WARN) != 0)) {
         if (reg->vhdl_ieee_warn_on && !reg->vhdl_publish_suppressed)
            return;
         ret &= ~CBC_RET_IEEE_WARN;
      }
      if (likely((ret & 1) == 0)) {
         bail_on_ok(bs);
         w->st_ff_2s++;
         if (unlikely(mt->presample_4s[bkid] != 0))
            mt->presample_4s[bkid] = 0;
         if (unlikely(mt->presample_has_x[bkid] != 0))
            mt->presample_has_x[bkid] = 0;
         ran_2s = true;
      }
      else {
         bail_on_bail(bs);
         w->st_ff_bails++;
      }
   }
   if (!ran_2s) {
      const int64_t hx = call_ff_4s_at(reg, &(reg->ff_4s[bkid]), args, tlab);
      if (unlikely(hx < 0))
         return;
      w->st_ff_4s++;
      reg->ff_4s_cnt[bkid]++;
      if (unlikely((reg->d.hdr->flags & CORE_REG_VHDL) != 0)) {
         if (unlikely((hx & (CBC_RET_VHDL_TRAP | CBC_RET_IEEE_WARN)) != 0))
            return;
         if (bk->x_bit != CORE_NO_SLOT && (hx & CBC_RET_OUT_U) != 0)
            reg_9s_set_mt(reg, bk->x_bit);
      }
      mt->presample_4s[bkid] = 1;
      mt->presample_has_x[bkid] = ((hx & 1) != 0) ? 1 : 0;
   }
   w->presampled_acc[bkid >> 6] |= UINT64_C(1) << (bkid & 63u);
}

void svcore_rt_mt_sample_ff_bank(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                                 svcore_mt_worker_t *w, uint32_t bkid,
                                 bool f4)
{
   (void)mt;
   const core_desc_ff_bank_t *bk = &(reg->d.ff_banks[bkid]);
   if (unlikely((reg->d.hdr->flags & CORE_REG_VHDL) != 0
                && vhdl_dep_hits_9s_ext(reg, bk->dep_mask)))
      return;
   core_bail_state_t *bs = &(reg->ff_bail[bkid]);
   jit_scalar_t *args = core_batch_args;
   tlab_t *tlab = core_tlab;
   bool ran_2s = false;
   if (!f4 && unit_can_run_2s_mt(reg, bk->dep_mask, bk->rd_off, bk->rd_count, bs)) {
      int64_t ret = call_ff_2s_at(reg, &(reg->ff_2s[bkid]), args, tlab);
      if (unlikely(ret < 0)) {
         core_record_trap(reg, ret);
         return;
      }
      ret = vhdl_strip_2s_ieee_warn(reg, bk->x_bit, ret, reg->is_vhdl);
      if (likely((ret & 1) == 0)) {
         bail_on_ok(bs);
         w->st_ff_2s++;
         if (unlikely(reg->ff_bank_4s[bkid] != 0))
            reg->ff_bank_4s[bkid] = 0;
         if (unlikely(reg->ff_bank_has_x[bkid] != 0))
            reg->ff_bank_has_x[bkid] = 0;
         ran_2s = true;
      }
      else {
         bail_on_bail(bs);
         w->st_ff_bails++;
      }
   }
   if (!ran_2s) {
      const int64_t hx = call_ff_4s_at(reg, &(reg->ff_4s[bkid]), args, tlab);
      if (unlikely(hx < 0)) {
         core_record_trap(reg, hx);
         return;
      }
      w->st_ff_4s++;
      reg->ff_4s_cnt[bkid]++;
      vhdl_post_4s_check(reg, bk->x_bit, hx, true);
      reg->ff_bank_4s[bkid] = 1;
      reg->ff_bank_has_x[bkid] = ((hx & 1) != 0) ? 1 : 0;
   }
}

void svcore_rt_mt_reduce_epoch(core_rt_region_t *reg, svcore_mt_reg_t *mt,
                               svcore_mt_pool_t *pool, bool wdirty)
{
   const uint32_t T = MIN(pool->nthreads, mt->n_tiles);
   const uint32_t smw = mt->smw;
   const uint32_t fmw = mt->ff_mask_words;

   uint64_t ran_tot = 0;
   bool any_back = false;
   bool any_pre  = false;
   bool deriv_clk_step = false;
   bool deriv_arst_step = false;

   uint64_t *reg_ff_dirty = reg->bank_mask_ok
      ? reg->ff_dirty_mask : reg->ff_dirty_words;

   for (uint32_t t = 0; t < T; t++) {
      svcore_mt_worker_t *w = &(pool->workers[t]);
      for (uint32_t wi = 0; wi < fmw; wi++)
         reg_ff_dirty[wi] |= w->ff_dirty_acc[wi];
      reg->mw_dirty_mask |= w->mw_dirty_acc;
      reg->st_comb_2s    += w->st_comb_2s;
      reg->st_comb_4s    += w->st_comb_4s;
      reg->st_comb_bails += w->st_comb_bails;
      reg->st_latch_2s   += w->st_latch_2s;
      reg->st_latch_4s   += w->st_latch_4s;
      reg->st_latch_bails += w->st_latch_bails;
      reg->st_ff_2s      += w->st_ff_2s;
      reg->st_ff_4s      += w->st_ff_4s;
      reg->st_ff_bails   += w->st_ff_bails;
      reg->st_ff_unchanged += w->st_ff_unchg;
      ran_tot += w->st_comb_ran;

      if (w->deriv_clk_ff_chg)   reg->deriv_clk_ff_chg = true;
      if (w->deriv_arst_ff_chg)  reg->deriv_arst_ff_chg = true;
      if (w->deriv_clk_step_chg) deriv_clk_step = true;
      if (w->deriv_arst_step_chg) deriv_arst_step = true;
      if (w->out_pub_dirty)      reg->out_pub_dirty = true;

      if (w->out_pub_dirty && !wdirty) {
         for (uint32_t wi = 0; wi < smw; wi++)
            reg->ran_steps[wi] |= w->ran_steps_acc[wi];
      }
      for (uint32_t i = 0; i < w->n_changed_ff_hits; i++) {
         const uint32_t b = w->changed_ff_hits[i];
         if (!reg->ff_bank_changed[b]) {
            reg->ff_bank_changed[b] = 1;
            APUSH(reg->changed_ff_banks, b);
         }
      }
      if (unlikely(w->n_astar_ff_hits > 0)) {
         for (uint32_t i = 0; i < w->n_astar_ff_hits; i++) {
            const uint32_t b = w->astar_ff_hits[i];
            queue_prod_astars(reg, reg->ff_astar_pool,
                              reg->ff_astar_off[b], reg->ff_astar_off[b + 1u]);
         }
      }
      if (unlikely(w->n_astar_step_hits > 0)) {
         for (uint32_t i = 0; i < w->n_astar_step_hits; i++) {
            const uint32_t si = w->astar_step_hits[i];
            queue_prod_astars(reg, reg->step_astar_pool,
                              reg->step_astar_off[si], reg->step_astar_off[si + 1u]);
         }
      }
      if (unlikely(w->hit_back_edge)) {
         any_back = true;
         for (uint32_t wi = 0; wi < smw; wi++)
            reg->dirty_steps[wi] |= w->back_todo_acc[wi];
      }
      if (unlikely(wdirty && w->wdirty_list != NULL && w->wdirty_list[0] != 0u)) {
         const uint32_t cnt = w->wdirty_list[0];
         for (uint32_t i = 1u; i <= cnt; i++)
            wdirty_mark_slot(reg, w->wdirty_list[i]);
         reg->out_pub_dirty = true;
      }
   }

   // Second pass: apply presampled bits AFTER all workers' ff_dirty_acc are merged
   if (pool->epoch_do_presample && !any_back) {
      for (uint32_t t = 0; t < T; t++) {
         svcore_mt_worker_t *w = &(pool->workers[t]);
         for (uint32_t wi = 0; wi < fmw; wi++) {
            const uint64_t pm = w->presampled_acc[wi];
            if (pm != 0u) {
               mt->presampled_ff[wi] |= pm;
               reg_ff_dirty[wi] &= ~pm;
               any_pre = true;
            }
         }
      }
   }

   reg->deriv_clk_step_chg  = deriv_clk_step;
   reg->deriv_arst_step_chg = deriv_arst_step;
   if (ran_tot < mt->n_steps)
      reg->st_comb_skipped += (mt->n_steps - ran_tot);

   // Invalidate b_chg_ring shortcuts if b_epoch advanced during the MT epoch
   // (exact xbit_b_epoch[] is already up-to-date).
   for (unsigned k = 0; k < 64; k++)
      reg->b_chg_ring[k] = UINT16_MAX;
   reg->b_bloom_mask = 0;
   reg->b_bloom_gen++;

   if (any_pre)
      mt->has_presampled = true;

   // Converge rare backward latch feedback edges deterministically on thread 0
   if (unlikely(any_back)) {
      svcore_mt_invalidate_presample(mt);
      (void)eval_region_steps(reg, false, false);
   }
}

static void svcore_mt_init_region(rt_svcore_mgr_t *mgr, jit_t *jit,
                                  core_rt_region_t *reg)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h  = d->hdr;
   uint32_t nthreads = (uint32_t)opt_get_int(OPT_SIM_THREADS);
   if (mgr != NULL && mgr->mt_pool != NULL)
      nthreads = MIN(nthreads, mgr->mt_pool->nthreads);
   if (nthreads <= 1u || (mgr != NULL && mgr->verify_llvm) || !h->step_gating_ok
       || !(reg->bank_mask_ok || reg->bank_dyn_mask_ok)
       || (h->n_steps < 32u && h->n_ff_banks < 16u))
      return;

   if (reg->mt != NULL) {
      svcore_mt_reg_reset(reg->mt);
      return;
   }
   (void)jit;

   const uint32_t S = h->n_steps;
   const uint32_t B = h->n_ff_banks;
   const uint32_t fmw = reg->bank_mask_ok ? 4u : reg->ff_mask_words;

   uint32_t *step_irs LOCAL = xcalloc_array(MAX(1u, S), sizeof(uint32_t));
   uint32_t *ff_nw    LOCAL = xcalloc_array(MAX(1u, B), sizeof(uint32_t));
   uint32_t *ff_cd    LOCAL = xcalloc_array(MAX(1u, B), sizeof(uint32_t));
   uint8_t  *ff_elig  LOCAL = xcalloc_array(MAX(1u, B), 1);

   for (uint32_t si = 0; si < S; si++) {
      const core_desc_step_t *st = &(d->steps[si]);
      if (st->kind == CORE_STEP_LATCH) {
         const core_desc_latch_t *ls = &(d->latch_steps[st->idx]);
         step_irs[si] = MAX(100u, (ls->rd_count + ls->wr_count) * 40u);
      }
      else {
         const core_desc_comb_t *cp = &(d->comb_parts[st->idx]);
         step_irs[si] = MAX(100u, (cp->rd_count + cp->wr_count) * 40u);
      }
   }

   for (uint32_t b = 0; b < B; b++)
      ff_nw[b] = d->ff_banks[b].nwords;

   // Map FF banks to clock domains and determine primary root-clock presample eligibility
   bool any_presample = false;
   uint8_t *arst_aff LOCAL = xcalloc_array(MAX(1u, B), 1);
   for (uint32_t a = 0; a < h->n_arst_banks; a++) {
      const core_desc_arst_bank_t *ab = &(d->arst_banks[a]);
      for (uint32_t j = 0; j < ab->aff_ff_count; j++) {
         const uint32_t b = d->u32_pool[ab->aff_ff_off + j];
         if (b < B)
            arst_aff[b] = 1;
      }
   }
   for (uint32_t ci = 0; ci < h->n_clk_domains; ci++) {
      const core_desc_clk_dom_t *cd = &(d->clk_domains[ci]);
      for (uint32_t k = 0; k < cd->ff_bank_count; k++) {
         const uint32_t b = d->u32_pool[cd->ff_bank_off + k];
         if (b < B) {
            ff_cd[b] = ci;
            const uint32_t sh_i = d->ff_banks[b].bc_shape_idx;
            const bool is_vhdl_ff = (reg->vhdl_ff_bank != NULL
                                     && reg->vhdl_ff_bank[b] != 0);
            if (!is_vhdl_ff
                && (sh_i >= d->bc.n_shapes
                    || (d->bc.shapes[sh_i].flags & CBC_SHAPE_HAS_TRAP) == 0)) {
               ff_elig[b] = 1;
               any_presample = true;
            }
         }
      }
   }

   // Build CSR for forward step->step edges
   A(uint32_t) s_succ_pool = AINIT;
   uint32_t *s_succ_off LOCAL = xcalloc_array(S + 1u, sizeof(uint32_t));
   A(uint32_t) s_ff_pool = AINIT;
   uint32_t *s_ff_off LOCAL = xcalloc_array(S + 1u, sizeof(uint32_t));
   for (uint32_t si = 0; si < S; si++) {
      s_succ_off[si] = s_succ_pool.count;
      s_ff_off[si]   = s_ff_pool.count;
      const core_desc_step_t *st = &(d->steps[si]);
      for (uint32_t g = 0; g < st->chg_count; g++) {
         const core_desc_chg_grp_t *cg = &(d->chg_grps[st->chg_off + g]);
         const uint64_t *src = d->u64_pool + cg->succ.off;
         for (uint32_t k = 0; k < cg->succ.n_w; k++) {
            uint64_t bits = src[k];
            const uint32_t base = ((uint32_t)cg->succ.lo_w + k) * 64u;
            while (bits != 0u) {
               const uint32_t dst = base + (uint32_t)__builtin_ctzll(bits);
               bits &= bits - 1u;
               if (dst > si && dst < S)
                  APUSH(s_succ_pool, dst);
            }
         }
         for (uint32_t j = 0; j < cg->cons_ff_count; j++) {
            const uint32_t b = d->u32_pool[cg->cons_ff_off + j];
            if (b < B)
               APUSH(s_ff_pool, b);
         }
      }
   }
   s_succ_off[S] = s_succ_pool.count;
   s_ff_off[S]   = s_ff_pool.count;

   // Build CSR for FF bank -> fanout step edges
   A(uint32_t) f_step_pool = AINIT;
   uint32_t *f_step_off LOCAL = xcalloc_array(B + 1u, sizeof(uint32_t));
   for (uint32_t b = 0; b < B; b++) {
      f_step_off[b] = f_step_pool.count;
      const core_desc_ff_bank_t *bk = &(d->ff_banks[b]);
      const uint64_t *src = d->u64_pool + bk->dirty_steps.off;
      for (uint32_t k = 0; k < bk->dirty_steps.n_w; k++) {
         uint64_t bits = src[k];
         const uint32_t base = ((uint32_t)bk->dirty_steps.lo_w + k) * 64u;
         while (bits != 0u) {
            const uint32_t dst = base + (uint32_t)__builtin_ctzll(bits);
            bits &= bits - 1u;
            if (dst < S)
               APUSH(f_step_pool, dst);
         }
      }
   }
   f_step_off[B] = f_step_pool.count;

   svcore_mt_graph_in_t gin = {
      .n_steps           = S,
      .n_ff_banks        = B,
      .smw               = reg->smw,
      .ff_mask_words     = fmw,
      .step_irs          = step_irs,
      .ff_nwords         = ff_nw,
      .ff_clk_dom        = ff_cd,
      .ff_presample_elig = ff_elig,
      .presample_enabled = any_presample,
      .step_succ_off     = s_succ_off,
      .step_succ_pool    = s_succ_pool.items,
      .ff_step_off       = f_step_off,
      .ff_step_pool      = f_step_pool.items,
      .step_ff_off       = s_ff_off,
      .step_ff_pool      = s_ff_pool.items,
   };

   reg->mt = svcore_mt_reg_build(reg, nthreads, &gin);

   ACLEAR(s_succ_pool);
   ACLEAR(s_ff_pool);
   ACLEAR(f_step_pool);
}

////////////////////////////////////////////////////////////////////////////////
// Stats & Cleanup

static int core_rt_stats_level(void)
{
   const char *env = getenv("NVC_SV_CORE_STATS");
   if (env != NULL && *env != '\0') {
      const int v = atoi(env);
      if (v > 0)
         return v;
   }
   const char *venv = getenv("NVC_VHDL_CORE_STATS");
   if (venv != NULL && *venv != '\0') {
      const int v = atoi(venv);
      if (v > 0)
         return v;
   }
   return opt_get_int(OPT_RT_STATS) != 0 ? 1 : 0;
}

static void describe_xbit(const core_rt_region_t *reg, uint32_t xb,
                          char *buf, size_t len)
{
   const core_desc_view_t *d = &(reg->d);
   const core_desc_hdr_t *h = d->hdr;
   if (xb == h->undriven_x_bit) {
      checked_sprintf(buf, len, "undriven(b%u)", xb);
      return;
   }
   for (uint32_t i = 0; i < h->n_ff_banks; i++) {
      if (d->ff_banks[i].x_bit == xb) {
         checked_sprintf(buf, len, "ff_bank[%u](b%u)", i, xb);
         return;
      }
   }
   for (uint32_t i = 0; i < h->n_comb_parts; i++) {
      if (d->comb_parts[i].x_bit == xb) {
         checked_sprintf(buf, len, "comb[%u](b%u)", i, xb);
         return;
      }
   }
   for (uint32_t i = 0; i < h->n_latch_steps; i++) {
      if (d->latch_steps[i].x_bit == xb) {
         checked_sprintf(buf, len, "latch[%u](b%u)", i, xb);
         return;
      }
   }
   for (uint32_t i = 0; i < h->n_inputs; i++) {
      if (d->inputs[i].x_bit == xb) {
         checked_sprintf(buf, len, "in[%u:%s](b%u)", i,
                         desc_str(d, d->inputs[i].name_str), xb);
         return;
      }
   }
   checked_sprintf(buf, len, "bit%u", xb);
}

static void print_xmask_overlap(const core_rt_region_t *reg,
                                core_desc_smask_t dep_mask)
{
   int shown = 0;
   const uint64_t *src = reg->d.u64_pool + dep_mask.off;
   for (uint32_t k = 0; k < dep_mask.n_w; k++) {
      const uint32_t w = (uint32_t)dep_mask.lo_w + k;
      uint64_t bits = reg->has_x[w] & src[k];
      while (bits != 0) {
         const uint32_t xb = w * 64u + (uint32_t)__builtin_ctzll(bits);
         bits &= bits - 1u;
         if (shown < 6) {
            char label[96];
            describe_xbit(reg, xb, label, sizeof(label));
            printf(" %s", label);
         }
         shown++;
      }
   }
   if (shown > 6)
      printf(" ...(+%d)", shown - 6);
   else if (shown == 0)
      printf(" (cleared-by-end)");
}

void rt_svcore_print_stats(rt_svcore_mgr_t *mgr)
{
   const int lvl = core_rt_stats_level();
   if (mgr == NULL || mgr->stats_printed || lvl <= 0)
      return;
   mgr->stats_printed = true;

   uint64_t c2 = 0, c4 = 0, cb = 0;
   uint64_t l2 = 0, l4 = 0, lb = 0;
   uint64_t f2 = 0, f4 = 0, fb = 0;
   uint64_t m2 = 0, m4 = 0, mb = 0;
   uint64_t arst = 0, mwc = 0, act = 0, nba = 0, pub = 0;
   uint64_t cskip = 0, funchg = 0, fskip = 0, mskip = 0;
   uint32_t t2_sbs = 0;
   uint64_t t2_calls = 0, t2_bails = 0;

   for (unsigned i = 0; i < mgr->regions.count; i++) {
      const core_rt_region_t *r = mgr->regions.items[i];
      c2 += r->st_comb_2s;   c4 += r->st_comb_4s;   cb += r->st_comb_bails;
      l2 += r->st_latch_2s;  l4 += r->st_latch_4s;  lb += r->st_latch_bails;
      f2 += r->st_ff_2s;     f4 += r->st_ff_4s;     fb += r->st_ff_bails;
      m2 += r->st_mw_2s;     m4 += r->st_mw_4s;     mb += r->st_mw_bails;
      arst += r->st_arst_calls;
      mwc  += r->st_memwr_commits;
      act  += r->st_active_steps;
      nba  += r->st_nba_steps;
      pub  += r->st_out_publishes;
      cskip  += r->st_comb_skipped;
      funchg += r->st_ff_unchanged;
      fskip  += r->st_ff_skipped;
      mskip  += r->st_mw_skipped;
      t2_sbs   += r->tier2_n_sbs;
      t2_calls += r->st_tier2_calls;
      t2_bails += r->st_tier2_bails;
   }

   const uint64_t tot_2s = c2 + l2 + f2 + m2;
   const uint64_t tot_4s = c4 + l4 + f4 + m4;
   const double pct_2s = (tot_2s + tot_4s) > 0
      ? 100.0 * (double)tot_2s / (double)(tot_2s + tot_4s) : 0.0;

   printf("SVCORE-RT: regions=%u 2s_share=%.1f%% "
          "comb=(2s=%"PRIu64" 4s=%"PRIu64" bails=%"PRIu64" skip=%"PRIu64") "
          "latch=(2s=%"PRIu64" 4s=%"PRIu64" bails=%"PRIu64") "
          "ff=(2s=%"PRIu64" 4s=%"PRIu64" bails=%"PRIu64" unchg=%"PRIu64" skip=%"PRIu64") "
          "mw=(2s=%"PRIu64" 4s=%"PRIu64" bails=%"PRIu64" commits=%"PRIu64" skip=%"PRIu64") "
          "arst=%"PRIu64" active=%"PRIu64" nba=%"PRIu64" pub=%"PRIu64,
          mgr->regions.count, pct_2s,
          c2, c4, cb, cskip, l2, l4, lb, f2, f4, fb, funchg, fskip,
          m2, m4, mb, mwc, mskip, arst, act, nba, pub);
   if (t2_sbs > 0)
      printf(" tier2=(sb=%u calls=%"PRIu64" bails=%"PRIu64")",
             t2_sbs, t2_calls, t2_bails);
   printf("\n");

   uint64_t vprom = 0, vdem = 0;
   unsigned vmode_b = 0, vcore = 0;
   for (unsigned i = 0; i < mgr->regions.count; i++) {
      const core_rt_region_t *r = mgr->regions.items[i];
      vprom += r->vhdl_promotions;
      vdem += r->vhdl_demotions;
      if ((r->d.hdr->flags & CORE_REG_VHDL) != 0) {
         if (r->vhdl_mode == VHDL_MODE_CORE)
            vcore++;
         else
            vmode_b++;
      }
   }
   if (vcore + vmode_b > 0)
      printf("SVCORE-VHDL: promoted=%"PRIu64" demoted=%"PRIu64" mode=%s "
             "regions_mode_b=%u regions_core=%u\n",
             vprom, vdem, vcore > 0 ? "core" : "mode_b", vmode_b, vcore);

   for (unsigned i = 0; i < mgr->regions.count; i++) {
      const svcore_mt_reg_t *mt = mgr->regions.items[i]->mt;
      const svcore_mt_lazy_t *lz = &(mgr->regions.items[i]->mt_lazy);
      if (mt == NULL) {
         if (lz->eligible && lz->st_epochs > 0)
            printf("SVCORE-MT: region[%u] lazy-bypass st_epochs=%"PRIu64
                   " st_samples=%u ewma=%.1fus\n",
                   i, lz->st_epochs, lz->st_samples,
                   (double)lz->ewma_nba_ns / 1000.0);
         continue;
      }
      const uint64_t ptot = mt->presample_hits + mt->presample_misses;
      const double ppct = ptot > 0
         ? 100.0 * (double)mt->presample_hits / (double)ptot : 0.0;
      printf("SVCORE-MT: region[%u] threads=%u tasks=%u epochs=%"PRIu64
             " presample=%.1f%% (%"PRIu64"/%"PRIu64") steals=%"PRIu64
             " build=%.2fms st=%.1fus mt=%.1fus ewma=%.1fus bypass=%s\n",
             i, mt->n_tiles, mt->n_tasks, mt->mt_epochs,
             ppct, mt->presample_hits, ptot, mt->total_steals,
             (double)mt->build_us / 1000.0,
             (double)mt->st_probe_ns / 1000.0,
             (double)mt->mt_probe_ns / 1000.0,
             (double)mt->ewma_nba_ns / 1000.0,
             mt->mt_bypass ? "yes" : "no");
   }
   if (mgr->st_dump_only > 0)
      printf("SVCORE-RT: wave direct nets=%u of %u dump-only of %u mats, %u outputs (kernel path: "
             "mem/writable=%u alias/const=%u (of those on the kernel path %u) input/shared=%u "
             "refused=%u)\n", mgr->st_direct, mgr->st_dump_only, mgr->st_mats,
             mgr->st_outs,
             mgr->st_skip[0], mgr->st_skip[1], mgr->st_skip[2],
             mgr->st_skip[3], mgr->st_skip[4]);

   if (lvl >= 2) {
      for (unsigned ri = 0; ri < mgr->regions.count; ri++) {
         const core_rt_region_t *r = mgr->regions.items[ri];
         const core_desc_view_t *d = &(r->d);
         const core_desc_hdr_t *h = d->hdr;
         if (r->st_comb_4s + r->st_ff_4s + r->st_mw_4s == 0)
            continue;
         printf("SVCORE-RT-4S region[%u] %s (x_bits=%u):\n",
                ri, desc_str(d, h->root_name_str), h->n_x_bits);
         // Top 10 most-called _4s comb parts
         uint8_t *used LOCAL = xcalloc_array(MAX(1u, h->n_comb_parts), 1);
         for (int top = 0; top < 10; top++) {
            int best = -1;
            for (uint32_t p = 0; p < h->n_comb_parts; p++) {
               if (!used[p] && r->comb_4s_cnt[p] > 0
                   && (best < 0 || r->comb_4s_cnt[p] > r->comb_4s_cnt[best]))
                  best = (int)p;
            }
            if (best < 0)
               break;
            used[best] = 1;
            printf("  comb[%d] 4s=%"PRIu64" x_bit=%u(now=%d) dep_has_x:",
                   best, r->comb_4s_cnt[best], d->comb_parts[best].x_bit,
                   xbit_test(r, d->comb_parts[best].x_bit) ? 1 : 0);
            print_xmask_overlap(r, d->comb_parts[best].dep_mask);
            printf("\n");
         }
         // Top 5 most-called _4s FF banks
         uint8_t *fused LOCAL = xcalloc_array(MAX(1u, h->n_ff_banks), 1);
         for (int top = 0; top < 5; top++) {
            int best = -1;
            for (uint32_t b = 0; b < h->n_ff_banks; b++) {
               if (!fused[b] && r->ff_4s_cnt[b] > 0
                   && (best < 0 || r->ff_4s_cnt[b] > r->ff_4s_cnt[best]))
                  best = (int)b;
            }
            if (best < 0)
               break;
            fused[best] = 1;
            printf("  ff_bank[%d] 4s=%"PRIu64" nwords=%u x_bit=%u(now=%d) dep_has_x:",
                   best, r->ff_4s_cnt[best], d->ff_banks[best].nwords,
                   d->ff_banks[best].x_bit,
                   xbit_test(r, d->ff_banks[best].x_bit) ? 1 : 0);
            print_xmask_overlap(r, d->ff_banks[best].dep_mask);
            printf("\n");
         }
         // Top 5 most-called _4s MW banks
         uint8_t *mused LOCAL = xcalloc_array(MAX(1u, h->n_mw_banks), 1);
         for (int top = 0; top < 5; top++) {
            int best = -1;
            for (uint32_t m = 0; m < h->n_mw_banks; m++) {
               if (!mused[m] && r->mw_4s_cnt[m] > 0
                   && (best < 0 || r->mw_4s_cnt[m] > r->mw_4s_cnt[best]))
                  best = (int)m;
            }
            if (best < 0)
               break;
            mused[best] = 1;
            printf("  mw_bank[%d] 4s=%"PRIu64" dep_has_x:",
                   best, r->mw_4s_cnt[best]);
            print_xmask_overlap(r, d->mw_banks[best].dep_mask);
            printf("\n");
         }
      }
   }
   fflush(stdout);
}

void rt_svcore_mgr_free(rt_svcore_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   // Optional cache drain (NVC_JIT_CACHE_DRAIN=<seconds>): enqueue cold O0
   // jobs for executed-but-uncompiled shapes and wait up to <seconds> for completion.
   const char *drain_env = getenv("NVC_JIT_CACHE_DRAIN");
   const int drain_secs = drain_env != NULL ? atoi(drain_env) : 0;
   const bool do_drain = drain_secs > 0 && mgr->loader != NULL
      && mgr->jit_cache != NULL && opt_get_int(OPT_JIT_CACHE)
      && opt_get_int(OPT_JIT_WORKERS) > 0 && opt_get_int(OPT_JIT_ASYNC);

   if (do_drain && mgr->code_tbl != NULL) {
      for (uint32_t i = 0; i < mgr->code_tbl_cap; i++) {
         if (!mgr->code_tbl[i].used) continue;
         core_unit_code_t *uc = mgr->code_tbl[i].uc;
         if (uc->view != NULL && uc->calls > 0
             && load_acquire(&uc->hot_fn) == NULL
             && load_acquire(&uc->cold_fn) == NULL
             && atomic_cas(&uc->cold_queued, 0, 1)) {
            mgr_llvm_enqueue(mgr, uc->bc_reg, uc->view, uc->shape_idx,
                             uc->is_4s != 0, uc->wdirty != 0,
                             true, false, uc);
         }
      }
   }

   bool abandoned = false;
   if (mgr->llvm_threads != NULL) {
      if (do_drain) {
         const uint64_t deadline = get_timestamp_us() + (uint64_t)drain_secs * 1000000u;
         svll_mutex_lock(&mgr->llvm_q_mtx);
         while (mgr->llvm_q_head < mgr->llvm_q_tail || mgr->llvm_in_flight > 0) {
            const uint64_t now = get_timestamp_us();
            if (now >= deadline) break;
            const uint64_t rem_ms = MIN((uint64_t)50u, (deadline - now + 999u) / 1000u);
            svll_cond_timedwait_ms(&mgr->llvm_idle_cv, &mgr->llvm_q_mtx, (uint32_t)MAX(1u, rem_ms));
         }
         svll_mutex_unlock(&mgr->llvm_q_mtx);
      }

      // Drop unstarted queued jobs immediately and signal stop.
      svll_mutex_lock(&mgr->llvm_q_mtx);
      const uint32_t dropped = mgr->llvm_q_tail - mgr->llvm_q_head;
      for (uint32_t i = mgr->llvm_q_head; i < mgr->llvm_q_tail; i++) {
         if (mgr->llvm_q[i].t2_desc != NULL) {
            core_bc_t2_desc_free(mgr->llvm_q[i].t2_desc);
            free(mgr->llvm_q[i].t2_desc);
            mgr->llvm_q[i].t2_desc = NULL;
         }
      }
      mgr->llvm_q_head = 0;
      mgr->llvm_q_tail = 0;
      if (dropped > 0)
         __atomic_sub_fetch(&mgr->llvm_pending, dropped, __ATOMIC_RELEASE);
      store_release(&mgr->llvm_stop, true);
      svll_cond_broadcast(&mgr->llvm_q_cv);
      svll_mutex_unlock(&mgr->llvm_q_mtx);

      // Wait up to 200 ms grace period (matching jit_pool_stop_and_join).
      const uint64_t grace_end = get_timestamp_us() + 200000u;
      for (;;) {
         bool all_done = true;
         for (unsigned i = 0; i < mgr->llvm_nthreads; i++) {
            if (mgr->llvm_threads[i] != NULL && !load_acquire(&mgr->llvm_done[i]))
               all_done = false;
         }
         if (all_done || get_timestamp_us() >= grace_end)
            break;
         svll_mutex_lock(&mgr->llvm_q_mtx);
         svll_cond_timedwait_ms(&mgr->llvm_idle_cv, &mgr->llvm_q_mtx, 5u);
         svll_mutex_unlock(&mgr->llvm_q_mtx);
      }

      for (unsigned i = 0; i < mgr->llvm_nthreads; i++) {
         if (mgr->llvm_threads[i] == NULL) continue;
         if (load_acquire(&mgr->llvm_done[i])) {
            thread_join(mgr->llvm_threads[i]);
            mgr->llvm_threads[i] = NULL;
         }
         else {
            if (!thread_abandon(mgr->llvm_threads[i]))
               thread_join(mgr->llvm_threads[i]);
            else
               abandoned = true;
            mgr->llvm_threads[i] = NULL;
         }
      }
      if (!abandoned) {
         free(mgr->llvm_threads);
         free(mgr->llvm_done);
         mgr->llvm_threads = NULL;
         mgr->llvm_done = NULL;
      }
      else if (mgr->jit != NULL) {
         jit_mark_abandoned(mgr->jit);
      }
   }
   if (!abandoned) {
      free(mgr->llvm_q);
      mgr->llvm_q = NULL;
      svll_cond_destroy(&mgr->llvm_idle_cv);
      svll_cond_destroy(&mgr->llvm_q_cv);
      svll_mutex_destroy(&mgr->llvm_q_mtx);
      svll_mutex_destroy(&mgr->bc_mtx);
      if (mgr->code_tbl != NULL) {
         for (uint32_t i = 0; i < mgr->code_tbl_cap; i++)
            if (mgr->code_tbl[i].used) free(mgr->code_tbl[i].uc);
         free(mgr->code_tbl);
         mgr->code_tbl = NULL;
      }
   }
   svcore_free_bridges(mgr->model, mgr);
   svcore_mt_pool_free(mgr->mt_pool);
   mgr->mt_pool = NULL;
   if (!abandoned) {
      core_loader_free(mgr->loader);
      mgr->loader = NULL;
   }

   for (unsigned i = 0; i < mgr->regions.count; i++) {
      core_rt_region_t *reg = mgr->regions.items[i];
      const core_desc_hdr_t *h = reg->d.hdr;
      if (mgr->model != NULL) {
         for (uint32_t k = 0; k < h->n_inputs; k++) {
            if (reg->in_watches[k] != NULL)
               watch_free(mgr->model, reg->in_watches[k]);
         }
      }
      if (reg->mem_a != NULL) {
         for (uint32_t k = 0; k < h->n_mems; k++) {
            free(reg->mem_a[k]);
            free(reg->mem_b[k]);
            free(reg->mem_clean[k]);
            free(reg->mem_blk_wr[k]);
         }
         free(reg->mem_a);
         free(reg->mem_b);
         free(reg->mem_clean);
         free(reg->mem_blk_wr);
      }
      if (!abandoned && reg->tier2_sbs != NULL) {
         for (uint32_t k = 0; k < reg->tier2_n_sbs; k++) {
            free(reg->tier2_sbs[k].smaps);
            free(reg->tier2_sbs[k].dep_xmask);
         }
         free(reg->tier2_sbs);
      }
      free(reg->tier2_sb_at);
      if (!abandoned) {
         free(reg->desc_buf);
         free(reg->bc_unpacked);
      }
      xfree_aligned(reg->state_a);
      xfree_aligned(reg->state_b);
      xfree_aligned(reg->next_a);
      xfree_aligned(reg->next_b);
      free(reg->in_has_x);
      free(reg->comb_has_x);
      free(reg->latch_has_x);
      free(reg->ff_cur_has_x);
      free(reg->in_dirty);
      free(reg->in_event_seen);
      ACLEAR(reg->dirty_ins);
      free(reg->in_changed);
      ACLEAR(reg->changed_ins);
      free(reg->ff_bank_changed);
      ACLEAR(reg->changed_ff_banks);
      free(reg->mem_changed);
      free(reg->mem_dirty_all);
      ACLEAR(reg->changed_mems);
      ACLEAR(reg->dirty_mem_elems);
      free(reg->pub_pool);
      free(reg->pub_fast);
      free(reg->pub_step_off);
      free(reg->pub_step_cnt);
      free(reg->pub_ff_off);
      free(reg->pub_ff_cnt);
      free(reg->pub_in_off);
      free(reg->pub_in_cnt);
      free(reg->pub_mem_off);
      free(reg->pub_mem_cnt);
      free(reg->pub_sh_ok);
      free(reg->pub_sh);
      free(reg->wdirty_bmap);
      free(reg->wdirty_list);
      free(reg->slot_pub);
      free(reg->slot_pub_pool);
      free(reg->wdirty_pub_seen);
      ACLEAR(reg->wdirty_seen_list);
      free(reg->in_sigs);
      free(reg->in_refs);
      free(reg->in_watches);
      free(reg->watch_ctxs);
      free(reg->state_sigs);
      free(reg->out_sigs);
      free(reg->out_refs);
      free(reg->out_bridge);
      free(reg->mat_sigs);
      free(reg->mat_is_alias);
      free(reg->mat_direct);
      free(reg->mat_bridge);
      free(reg->mat_refs);
      free(reg->pt_refs);
      free(reg->comb_2s);
      free(reg->comb_4s);
      free(reg->latch_2s);
      free(reg->latch_4s);
      free(reg->ff_2s);
      free(reg->ff_4s);
      free(reg->mw_2s);
      free(reg->mw_4s);
      free(reg->arst_4s);
      free(reg->comb_bail);
      free(reg->latch_bail);
      free(reg->ff_bail);
      free(reg->mw_bail);
      free(reg->comb_4s_cnt);
      free(reg->ff_4s_cnt);
      free(reg->mw_4s_cnt);
      free(reg->prev_clk);
      free(reg->prev_rst);
      free(reg->clk_triggered);
      ACLEAR(reg->triggered_clks);
      free(reg->arst_pending);
      ACLEAR(reg->pending_arsts);
      free(reg->arst_x_triggered);
      ACLEAR(reg->triggered_arst_x);
      free(reg->arst_xp_pending);
      ACLEAR(reg->pending_arst_xp);
      free(reg->comb_viol_active);
      free(reg->comb_viol_saw_zero);
      free(reg->comb_viol_hash);
      free(reg->seq_viol_hit);
      free(reg->sva_objs);
      free(reg->sva_procs);
      free(reg->sva_use_dfa);
      free(reg->sva_armed);
      free(reg->sva_has_quiet);
      free(reg->sva_quiet_bits);
      free(reg->sva_sticky_dis);
      free(reg->sva_preponed_mask);
      free(reg->sva_hist_off);
      free(reg->sva_hist_cnt);
      free(reg->sva_hist_pool);
      free(reg->sva_hbuf_off);
      free(reg->sva_hbuf_a);
      free(reg->sva_hbuf_b);
      free(reg->sva_preponed_ha);
      free(reg->sva_preponed_hb);
      free(reg->sva_preponed_hgate);
      free(reg->cd_sva_off);
      free(reg->cd_sva_cnt);
      free(reg->cd_sva_pool);
      free(reg->sva_clk_pending);
      ACLEAR(reg->sva_pend_clks);
      free(reg->ff_bank_dirty);
      free(reg->ff_bank_pending);
      ACLEAR(reg->pending_ff_banks);
      free(reg->ff_bank_4s);
      free(reg->ff_bank_has_x);
      free(reg->mw_bank_dirty);
      free(reg->mw_bank_last_en);
      free(reg->mw_bank_pending);
      ACLEAR(reg->pending_mw_banks);
      ACLEAR(reg->dirty_astars);
      free(reg->astar_unfired);
      free(reg->astar_queued);
      free(reg->astar_mem_hit);
      free(reg->mem_astar_off);
      free(reg->mem_astar_pool);
      free(reg->in_astar_off);
      free(reg->in_astar_pool);
      free(reg->ff_astar_off);
      free(reg->ff_astar_pool);
      free(reg->step_astar_off);
      free(reg->step_astar_pool);
      free(reg->astar_in_idx);
      free(reg->astar_init_off);
      free(reg->astar_init_a);
      free(reg->astar_init_b);
      free(reg->mw_bank_4s);
      free(reg->mw_bank_en_mask);
      free(reg->ff_dirty_words);
      free(reg->bank_mask_pool);
      free(reg->chg_ff_mask);
      free(reg->chg_ff_smask);
      free(reg->chg_mw_mask);
      free(reg->chg_has_back);
      free(reg->ff_sub_ff_mask);
      free(reg->ff_sub_ff_smask);
      free(reg->ff_sub_mw_mask);
      free(reg->ff_runs);
      free(reg->ff_run_off);
      free(reg->ff_run_cnt);
      free(reg->cd_ff_mask);
      free(reg->cd_ff_smask);
      free(reg->cd_mw_mask);
      ACLEAR(reg->prim_clk_doms);
      ACLEAR(reg->deriv_clk_doms);
      ACLEAR(reg->deriv_clk_wgrps);
      ACLEAR(reg->deriv_clk_wdoms);
      ACLEAR(reg->prim_arst_doms);
      ACLEAR(reg->deriv_arst_doms);
      ACLEAR(reg->deriv_arst_wgrps);
      ACLEAR(reg->deriv_arst_wdoms);
      free(reg->in_pure_clk);
      free(reg->in_clk_dom_off);
      free(reg->in_clk_dom_cnt);
      ACLEAR(reg->in_clk_dom_pool);
      free(reg->clk_dom_in);
      free(reg->arst_dom_in);
      free(reg->in_dom_clk_off);
      free(reg->in_dom_clk_cnt);
      ACLEAR(reg->in_dom_clk_pool);
      free(reg->in_dom_arst_off);
      free(reg->in_dom_arst_cnt);
      ACLEAR(reg->in_dom_arst_pool);
      free(reg->prim_clk_dirty);
      ACLEAR(reg->dirty_prim_clks);
      free(reg->prim_arst_dirty);
      ACLEAR(reg->dirty_prim_arsts);
      free(reg->in_feeds_out);
      free(reg->ff_feeds_out);
      free(reg->ff_feeds_deriv_clk);
      free(reg->ff_feeds_deriv_arst);
      if (reg->smw > CORE_STEP_MASK_INLINE_WORDS) {
         free(reg->dirty_steps);
         free(reg->ran_steps);
         free(reg->todo_steps);
      }
      if (reg->xmw > CORE_XMASK_INLINE_WORDS) {
         free(reg->has_x);
         free(reg->has_9s);
         free(reg->has_9s_ext);
      }
      free(reg->vhdl_slot_9s_ext_bmap);
      free(reg->vhdl_state_held);
      free(reg->vhdl_in_held);
      free(reg->vhdl_held_bytes);
      free(reg->vhdl_state_boff);
      free(reg->vhdl_in_boff);
      if (reg->vhdl_mem_held_rows != NULL) {
         for (uint32_t mi = 0; mi < reg->d.hdr->n_mems; mi++) {
            free(reg->vhdl_mem_held_rows[mi]);
            free(reg->vhdl_mem_held_data[mi]);
         }
         free(reg->vhdl_mem_held_rows);
         free(reg->vhdl_mem_held_data);
         free(reg->vhdl_mem_n_held_rows);
      }
      free(reg->xbit_b_epoch);
      if (reg->in_x_bucket_cnt != reg->in_x_bucket_inline)
         free(reg->in_x_bucket_cnt);
      ACLEAR(reg->vhdl_interior_sigs);
      free(reg->vhdl_clk_dom);
      free(reg->vhdl_ff_bank);
      free(reg->vhdl_mw_bank);
      free(reg->vhdl_arst_dom);
      ACLEAR(reg->vhdl_in_bridges);
      ACLEAR(reg->delta_chg_ins);
      free(reg->in_delta_chg);
      free(reg->vhdl_deferred_steps);
      ACLEAR(reg->vhdl_post_ff_banks);
      ACLEAR(reg->vhdl_post_mw_banks);
      free(reg->obs_steps_mask);
      svcore_mt_reg_free(reg->mt);
      if (!abandoned)
         free(reg);
   }

   if (!abandoned)
      ACLEAR(mgr->regions);
   ACLEAR(mgr->dirty_regs);
   ACLEAR(mgr->trig_regs);
   ACLEAR(mgr->commit_regs);
   ACLEAR(mgr->viol_regs);
   ACLEAR(mgr->sva_pend_regs);
   ACLEAR(mgr->sva_wakes);
   ACLEAR(mgr->pending_vhdl_bridges);
   if (mgr->root_scopes != NULL) hset_free(mgr->root_scopes);
   if (mgr->cutout_root_scopes != NULL) hset_free(mgr->cutout_root_scopes);
   if (mgr->shell_scopes != NULL) hset_free(mgr->shell_scopes);
   for (unsigned i = 0; i < mgr->shell_dummies.count; i++)
      free(mgr->shell_dummies.items[i]);
   ACLEAR(mgr->shell_dummies);
   if (mgr->region_map != NULL) shash_free(mgr->region_map);
   if (mgr->mat_map != NULL) shash_free(mgr->mat_map);
   if (mgr->direct_map != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(mgr->direct_map, &it, &key, &value); )
         free(value);
      hash_free(mgr->direct_map);
   }
   if (mgr->vhdl_sig_reg_map != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(mgr->vhdl_sig_reg_map, &it, &key, &value); ) {
         core_vhdl_sig_link_t *p = value;
         while (p != NULL) {
            core_vhdl_sig_link_t *next = p->next;
            free(p);
            p = next;
         }
      }
      hash_free(mgr->vhdl_sig_reg_map);
   free(mgr->vhdl_wcache);
   }
   if (!abandoned)
      free(mgr);
}
