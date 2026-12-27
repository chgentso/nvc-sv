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
#include "access.h"
#include "array.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "object.h"
#include "option.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-util.h"
#include "jit/jit.h"
#include "jit/jit-ffi.h"
#include "mir/mir-persist.h"
#include "rt/island.h"
#include "rt/sva.h"
#include "rt/tcheckstage.h"
#include "svcore/core-rt.h"
#include "svsim/svsim-census.h"
#include "svsim/svsim-mt.h"
#include "svsim/svsim-plan.h"
#include "svsim/svsim-rt.h"


#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <sys/mman.h>
#endif

#ifdef __MINGW32__
// The Windows C runtime has no aligned_alloc and cannot free its blocks with free
#include <malloc.h>
#define svsim_aligned_alloc(a, n) _aligned_malloc((n), (a))
#define svsim_aligned_free(p) _aligned_free(p)
#else
#define svsim_aligned_alloc(a, n) aligned_alloc((a), (n))
#define svsim_aligned_free(p) free(p)
#endif

// Run-time manager of --sv-engine=fast.
//
// Registration (x_svsim_module, x_svsim_instance) only records the
// descriptors.  At model reset (svsim_finish) the local nets of all
// instances are unified into global nets (a port net collapsed onto its
// actual is the same kernel signal at the same offset), the state arena is
// laid out, the combinational cones are levelized over the global graph
// and numbered in level order, and the edge groups are merged per clock
// net and edge.
//
// Scheduling follows the kernel's delta cycles through three slots (see
// svsim.h, "Scheduling model"):
//
//   update phase    kernel signal updates; ingress stores and marks
//   SLOT_UPDATE     the dirty combinational cones settle in level order
//   processes       kernel processes; blocking ingress
//   SLOT_PROCESS    FF samples of the edges visible in this delta, then
//                   the dirty combinational cones settle
//   NBA region      kernel NBAs (ingress), then SLOT_NBA: FF commits and
//                   the combinational cones they woke settle
//
// Edge groups triggered from the start of the kernel processes to the end
// of SLOT_PROCESS sample in the next delta cycle, others in the current
// one.  Published nets are deposited at the end of each slot call, so the
// kernel processes of the same time step see their settled values.

#define SVSIM_DEFAULT_PASS_LIMIT 10000

// Alignment and size granule of the read-only zero words (svsim_zero_b),
// a multiple of the page size of every host
#define SVSIM_ZERO_ALIGN 65536

// Huge-page allocation for large state arenas (matches HUGE_PAGE_SIZE in
// util.c and island.c): 2 MB aligned mmap + MADV_HUGEPAGE on Linux when
// !ASAN_ENABLED and NVC_SVSIM_HUGEPAGE != "0"
#define SVSIM_HUGEPAGE_SIZE ((size_t)2 << 20)
#define SVSIM_ARENA_HP_MIN  ((size_t)256 << 10)   // Scalar arena: 256 KB
#define SVSIM_MEM_HP_MIN    ((size_t)1 << 20)     // PackedMem pool: 1 MB

// svsim_inst_ctx_t.plane_delta of an arena without B planes: not a valid
// distance, an address formed with it is not canonical and faults
#define SVSIM_NO_PLANE ((intptr_t)1 << 62)

// Run-time-only net flags kept in svsim_hotrec_t.flags beside the static
// ones, and the subset that sends a mark to the slow path
#define SVSIM_NET_QUEUED   (1u << 24)   // In the publish queue
#define SVSIM_NET_EDGES    (1u << 25)   // Has edge groups
#define SVSIM_NET_INITEV   (1u << 26)   // Kernel signal has a time-zero
                                        // event (SIG_F_INIT_EVENT)
#define SVSIM_NET_SLINK    (1u << 27)   // Bridged by slice-links (slink_dn/up)
#define SVSIM_NET_TOUCHALL (1u << 28)   // Memory in touch_all
#define SVSIM_NET_KOBS     (1u << 29)   // Kernel processes wait on it
#define SVSIM_NET_GLITCHQ  (1u << 30)   // In the glitch list
#define SVSIM_NET_FWD      (1u << 23)   // Source of copies the runtime
                                        // makes (svsim_forward)
#define SVSIM_NET_FWDQ     (1u << 22)   // Quiet copy (svsim_build_edge_fwd)
#define SVSIM_NET_MEMREL   (1u << 21)   // Kernel copy given back
                                        // (svsim_mem_release)
#define SVSIM_NET_KNOWN    (1u << 20)   // Four-state net with a two-state
                                        // name: its unknown bits start
                                        // zero (svsim_unify_nets)
#define SVSIM_NET_FF_IN    (1u << 19)   // Feeds a flip-flop's sampled inputs
                                        // directly or through comb cones
#define SVSIM_NET_CC_IN    (1u << 31)   // C-cone sampled or disable input
#define SVSIM_NET_SLOW     (SVSIM_NET_PUB | SVSIM_NET_GLITCH | SVSIM_NET_EDGES \
                            | SVSIM_NET_FORCED | SVSIM_NET_FWD | SVSIM_NET_SLINK \
                            | SVSIM_NET_CC_IN)

// Net slice-link direction bits stored in svsim_hotrec_t.slink_in
#define SVSIM_SLINK_IN_DN   (1u << 0)   // Driven from enclosing parent via slink_dn
#define SVSIM_SLINK_IN_UP   (1u << 1)   // Driven from enclosed children via slink_up
#define SVSIM_SLINK_COVERED (1u << 2)   // 100% covered by slink_up, 0 kernel drivers
#define SVSIM_SLINK_SVSRC   (1u << 3)   // Sourced by svsim (written or slink chain)

// Net slice-link bits stored in svsim_hotrec_t.slink_out: the net has entries
// in slink_dn (children it drives) or slink_up (enclosing nets it drives)
#define SVSIM_SLINK_OUT_DN  (1u << 0)
#define SVSIM_SLINK_OUT_UP  (1u << 1)

typedef struct {
   uint32_t target;    // Global net index of destination
   uint32_t lsb_off;   // LSB-first bit offset within wider enclosing net
   uint32_t width;     // Width in bits of narrower net
   uint32_t pad;
   uint64_t bit_mask;  // Single-word mask in word (lsb_off >> 6): top_mask(width) << sh
} svsim_slink_t;

#define SVSIM_U1_NONE    0
#define SVSIM_U1_DIRECT  1   // 64-entry table: slink_dn_u1[u1_off + bit]
#define SVSIM_U1_COMPACT 2   // popcount(unique1_mask)-entry table

typedef struct {
   uint64_t unique1_mask;  // Bits in word w owned by a unique 1-bit slink_dn child
   uint32_t u1_off;        // Offset into slink_dn_u1[]
   uint32_t sw_lo;         // Remaining single-word children in slink_dn[sw_lo..sw_hi)
   uint32_t sw_hi;
   uint8_t  u1_kind;       // SVSIM_U1_*
   uint8_t  pad[3];
} svsim_slink_word_t;

typedef struct {
   uint32_t prev_off;      // Word offset into slink_dn_prev (prev_a, then prev_b if !src_two)
   uint32_t word_off;      // Index into slink_dn_words[word_off..word_off + src_nw)
   uint32_t dn_lo;         // == slink_dn_lo[g]
   uint32_t cross_lo;      // Cross-word / multi-word children in slink_dn[cross_lo..cross_hi)
   uint32_t cross_hi;      // == slink_dn_lo[g + 1]
   uint8_t  primed;        // 0 = cold (run full exact scan), 1 = prev snapshot valid
   uint8_t  pad[3];
} svsim_slink_par_t;

_Static_assert(sizeof(svsim_slink_par_t) == 24, "svsim_slink_par_t must be 24 bytes");

typedef enum {
   PHASE_AFTER,   // NBA region and the update phase of the next cycle
   PHASE_PROC,    // From the end of SLOT_UPDATE to the end of SLOT_PROCESS
} svsim_phase_t;

// Two-level bit set over cone ids.  `hdr->lo` is a lower bound of the
// first word that may be non-zero: a drain restarts there when a mark
// lands behind the scan position (a cycle in the cone graph).  `hdr` sits
// SVSIM_L0_HDR_OFF bytes immediately before `w` so JIT fast-mark code
// reaches `hdr` via `ctx + ctx->dirty_rel - SVSIM_L0_HDR_OFF`.
typedef struct {
   uint64_t       *w;
   uint64_t       *s;
   svsim_l0_hdr_t *hdr;
   void           *raw;     // Original heap allocation before meta_slab pack
   uint32_t        nw;
} svsim_bits_t;

#define SVSIM_HAUX_VAL1_WATCH   (1u << 0)  // Sync bit 0 into mgr->val1[]
#define SVSIM_HAUX_HAS_SENS     (1u << 1)  // Has entries in sens_net_lo[]
#define SVSIM_HAUX_LUT_CONST    (1u << 2)  // Baked constant into LUT/FFLUT
#define SVSIM_HAUX_STAGE_P      (1u << 3)  // P net of >= 1 hosted stage
#define SVSIM_HAUX_STAGE_SRC    (1u << 4)  // Source/stamp net of >= 1 hosted PATH stage
#define SVSIM_HAUX_STAGE_DST    (1u << 5)  // Destination net of a hosted stage
#define SVSIM_HAUX_STAGE_QUEUED (1u << 6)  // Queued in mgr->stage_q
#define SVSIM_HAUX_REPLAY_IN    (1u << 7)  // Tracked for M3 replay / staged FF
#define SVSIM_HAUX_TCHECK       (1u << 8)  // Watched by >= 1 hosted timing check
#define SVSIM_HAUX_TCHECK_Q     (1u << 9)  // Queued in mgr->tc_dirty this step
#define SVSIM_HAUX_STAGE_STAMP  (1u << 10) // Source net has edge stamps

// Hot 64-byte net record (1 cache line per global net): holds everything
// touched on scalar mark, edge test, slink push, forward, and publish-enqueue
// paths so none of them need to touch cold svsim_net_t.
// Comb fan-out in fan[nets[g].fan_lo..fan_hi), FF arm list in
// fan[fan_hi..ff_hi), and comb dirty-bitset words in fanw[fw_lo..fw_hi).
typedef struct {
   uint32_t flags;         // 0..3:   SVSIM_NET_* (static + runtime + QUEUED)
   uint32_t fw_lo;         // 4..7:   comb fan-out words start in fanw[]
   uint32_t fw_hi;         // 8..11:  comb fan-out words end in fanw[]
   uint32_t fan_hi;        // 12..15: FF arm list start in fan[]
   uint32_t ff_hi;         // 16..19: FF arm list end in fan[]
   uint32_t eg_lo;         // 20..23: edge groups start in net_groups[]
   uint32_t eg_hi;         // 24..27: edge groups end in net_groups[]
   uint32_t a_off;         // 28..31: arena plane A word offset (or mem id)
   uint32_t next_off;      // 32..35: FFW plane A' word offset, or UINT32_MAX
   uint32_t nwords;        // 36..39: 64-bit words per element per plane
   uint32_t width;         // 40..43: bits per element
   uint32_t slink_dn_par;  // 44..47: index in slink_dn_par[], or SVSIM_NONE
   uint32_t slclk;         // 48..51: index in slclk[] + 1, or 0
   uint8_t  last_clk;      // 52:     bit 0 at last edge test (b << 1 | a)
   uint8_t  written;       // 53:     non-zero if any cone writes this net
   uint8_t  slink_in;      // 54:     SVSIM_SLINK_IN_* / COVERED / SVSRC
   uint8_t  slink_out;     // 55:     SVSIM_SLINK_OUT_*
   uint16_t aux;           // 56..57: SVSIM_HAUX_*
   uint8_t  pad[2];        // 58..59: reserved for Option D
   uint32_t reserved;      // 60..63: reserved for Option D
} svsim_hotrec_t;

_Static_assert(sizeof(svsim_hotrec_t) == 64, "svsim_hotrec_t must be 64 bytes");

// Cones of one word of the dirty bit set
typedef struct {
   uint64_t mask;
   uint32_t w;
   uint32_t pad;
} svsim_fanw_t;

#define SVSIM_FAN_PROC  (UINT32_C(1) << 31)

// Cold metadata for a global net (kernel bridge, memory shape, init/reset)
typedef struct {
   rt_signal_t  *sig;       // Kernel signal, or NULL
   rt_watch_t   *watch;     // Ingress watch
   uint32_t      nelems;
   uint32_t      inst;      // An instance that declares the net
   uint32_t      local;     // Its local index there
   uint32_t      fan_lo;    // Comb fan-out start in fan[]
   int32_t       sig_off;   // Offset of the net in the signal
} svsim_net_t;

// A clock bit through a slice link (svsim_build_slclk): a one-bit slink_dn
// child that nothing but its edge groups looks at keeps no store of its
// own and is not marked; the push-down of its parent tests its edges here
// (svsim_slclk_update), and its slot of slink_dn_u1 holds the index of the
// entry with SVSIM_U1_CLK set.  The value and the last edge-tested value
// of the child live in st until svsim_slclk_off gives them back.
typedef struct {
   uint32_t net;       // The child
   uint32_t ng_lo;     // Its edge groups in slclk_ng[ng_lo..ng_lo + ng_n)
   uint32_t u1_slot;   // Its slot in slink_dn_u1
   uint16_t ng_n;
   uint8_t  pad;
   uint8_t  st;        // SVSIM_SLCLK_*
} svsim_slclk_t;

#define SVSIM_U1_CLK         (UINT32_C(1) << 31)
#define SVSIM_SLCLK_VAL(st)  ((st) & 3u)          // Value (b << 1 | a)
#define SVSIM_SLCLK_LAST(st) (((st) >> 2) & 3u)   // last_clk
#define SVSIM_SLCLK_TWO      0x10u                 // 2-state child
#define SVSIM_SLCLK_T0       0x20u                 // The time-zero test of
                                                   // svsim_edge_test applies

typedef struct {
   size_t        off;          // Byte offset in mgr->mem_arena (plane A)
   size_t        plane_bytes;  // ALIGN_UP((size_t)nelems * esz, 8)
   uint32_t      esz;          // Packed element stride (1, 2, 4, 8, nwords*8)
} svsim_mem_t;

typedef struct {
   union {
      svsim_chunk_fn_t    fn;
      jit_fast_entry_fn_t native_fn;
   };
   void             *aux;
   svsim_inst_ctx_t *ctx;
   uint32_t          local;
   uint8_t           kind;
   uint8_t           flags;
   uint16_t          run_n  : 12;  // Cones of the run starting here (labels
                                   // local..local + run_n - 1),
                                   // SVSIM_MODE_RUN
   uint16_t          lut    : 1;   // Native 1-bit table evaluator (mgr->luts)
   uint16_t          snap   : 1;   // Has nets in self_nets (svsim_self_snap)
   uint16_t          hold   : 1;   // Its marks wait for the end of its run
                                   // (svsim_call_held)
   uint16_t          native : 1;   // Direct compiled entry (native_fn(aux,...))
} svsim_disp_t;

_Static_assert(sizeof(svsim_disp_t) == 32, "svsim_disp_t must stay 32 bytes");
#define SVSIM_RUN_MAX  ((1u << 12) - 1)

// The values before a put from VPI of the nets on its signal that cones
// write (svsim_vhold_take)
typedef struct {
   uint32_t  g;
   uint64_t *a;
   uint64_t *b;
} svsim_vhold_save_t;

typedef A(svsim_vhold_save_t) svsim_vhold_saves_t;

// Bits of a net that cones write with a value put from VPI or forced
// (svsim_vhold_*): nwords words each of the held bits, the forced bits, the
// bits held while the inputs of the combinational process that writes the
// net keep their values, the value put or forced (A, B), the value the
// writers last gave them (A, B) and the value of the writers of the whole
// net before the writer that runs (A, B); the values of those inputs then
typedef struct {
   uint32_t  g;
   bool      checked;      // svsim_vhold_resolve ran in this writer run
   uint64_t *mask;
   uint64_t *fmask;
   uint64_t *cmask;
   A(uint64_t) inputs;
   bool      stale;        // An input changed since (svsim_vhold_note)
   uint64_t *val_a;
   uint64_t *val_b;
   uint64_t *drv_a;
   uint64_t *drv_b;
   uint64_t *pre_a;
   uint64_t *pre_b;
   bool      pend;         // A writer changed value (svsim_vhold_flush)
} svsim_vhold_t;

// A writer of a net in vholds runs through svsim_vhold_chunk in place of
// its chunk function, which this keeps
typedef struct {
   uint32_t   id;
   uint8_t    native;
   void      *fn;
   A(uint32_t) nets;       // The nets it writes
} svsim_vwrap_t;

#define SVSIM_LUT_OUT_2S      (1u << 0)
#define SVSIM_LUT_FWD_2S      (1u << 1)
#define SVSIM_LUT_CONST       (1u << 2)
#define SVSIM_LUT_HAS_B       (1u << 3)
#define SVSIM_LUT_INLINE_MARK (1u << 4)
#define SVSIM_LUT_V1_ONLY     (1u << 5)

typedef struct __attribute__((aligned(64))) {
   uint64_t tab_a;       // 64-bit truth table A plane (idx = bit i for in i)
   union {
      uint64_t tab_b;    // 64-bit truth table B plane (when SVSIM_LUT_HAS_B)
      uint64_t fw_mask;  // Single-word l0 dirty mask (when SVSIM_LUT_INLINE_MARK)
   } u;
   uint32_t in_off[6];   // Arena word offsets of dynamic 1-bit inputs
   uint32_t out_off;     // Arena word offset of primary 1-bit output
   uint32_t fwd_off;     // Arena word offset of fused copy target, or SVSIM_NONE
   uint32_t out_g;       // Net id to mark (copy target if fused, else raw_g)
   uint32_t ff_k;        // Sole FF index to arm when INLINE_MARK, or SVSIM_NONE
   uint16_t fw_w;        // Single-word l0 word index when INLINE_MARK
   uint8_t  nin;         // Number of dynamic inputs (1..6)
   uint8_t  probed;      // 0 = pending, 1 = ready, 2 = rejected
   uint8_t  flags;       // SVSIM_LUT_*
   uint8_t  in_4s_mask;  // Bit i set iff dynamic input i has a B-plane word
   uint8_t  pad[2];
} svsim_lut_t;

_Static_assert(sizeof(svsim_lut_t) == 64, "svsim_lut_t must fit 1 cache line");

#define SVSIM_FFLUT_OUT_2S   (1u << 0)
#define SVSIM_FFLUT_HAS_B    (1u << 1)
#define SVSIM_FFLUT_CONST    (1u << 2)
#define SVSIM_FFLUT_DLY      (1u << 3)
#define SVSIM_FFLUT_SELF_ARM (1u << 4)   // Re-arm self on commit (non-idempotent)

typedef struct __attribute__((aligned(64))) {
   uint64_t tab_a;       // 64-bit next-state truth table A (bit 0 = q_cur)
   uint64_t tab_b;       // 64-bit next-state truth table B
   uint32_t in_off[6];   // Arena word offsets of dynamic 1-bit inputs (0 = out)
   uint32_t out_next;    // Word offset in next_a/next_b plane
   uint32_t out_g;       // Primary output global net id
   uint32_t dly_g;       // Fused delayed output global net id, or SVSIM_NONE
   uint32_t dly_after;   // Fused constant delay (> 0 if SVSIM_FFLUT_DLY)
   uint8_t  nin;         // Number of dynamic inputs (1..6, includes out_g at 0)
   uint8_t  probed;      // 0 = pending, 1 = ready, 2 = rejected
   uint8_t  flags;       // SVSIM_FFLUT_*
   uint8_t  in_4s_mask;  // Bit i set iff dynamic input i has a B-plane word
   uint8_t  dly_map;     // 2 bits per 4-state value v (0..3) -> delayed bits
   uint8_t  pad[3];
} svsim_fflut_t;

_Static_assert(sizeof(svsim_fflut_t) == 64, "svsim_fflut_t must fit 1 cache line");

typedef struct {
   uint32_t net;
   uint32_t bit;        // LSB-first bit index within net (0 for 1-bit)
   uint32_t edge;
   uint32_t mem_lo;     // FF cone ids in ffmem[mem_lo..mem_hi)
   uint32_t mem_hi;
   uint32_t armed_wlo;  // First word in mgr->eg_armed for mem_lo..mem_hi
   uint32_t cc_lo;      // C-cone ids in ccmem[cc_lo..cc_hi)
   uint32_t cc_hi;
   uint32_t cc_active_hi; // Active C-cones in ccmem[cc_lo..cc_active_hi)
   uint32_t serial;     // Delta serial it is queued for, or 0
   uint32_t narmed;     // Armed members (svsim_arm)
   uint32_t pend_ticks; // Clock ticks queued for Observed phase
   uint64_t ticks;      // Committed Observed clock ticks
   uint8_t  last_clk;   // Bit value at last edge test (for multi-bit nets)
} svsim_egroup_t;

typedef struct {
   uint32_t net;      // Derived clock global net id
   uint32_t root;     // Root clock global net id
   uint32_t src;      // Direct source net id
   uint32_t cone;     // Writer cone id (0..ncomb-1)
   uint8_t  pol;      // 0 = same polarity, 1 = inverted
   uint8_t  z_to_x;   // 1 if f(z) == x, 0 if f(z) == z
} svsim_dclk_ent_t;

// An entry of net_groups: the group id and, in the top two bits, its
// svsim_edge_kind_t, so that an edge test does not load the groups its
// edge does not trigger
#define SVSIM_NG_SHIFT      30
#define SVSIM_NG_GROUP(e)   ((e) & ((UINT32_C(1) << SVSIM_NG_SHIFT) - 1))
#define SVSIM_NG_EDGE(e)    ((e) >> SVSIM_NG_SHIFT)

// Armed flip-flop skipping: an FF cone whose read set did not change
// since it last ran computes the next values it computed then, which its
// commit already made the current values (it is the only writer of those
// nets, or the cone is armed by every change of them), so its sample and
// commit are skipped.  A cone is armed by any change of a net it reads
// (data, enable, synchronous or asynchronous set/reset level, memory
// index, the memory), of a net it writes that has another writer, and by
// every write from outside (VPI put, deposit, $readmemh, hierarchical
// write, release); a cone that writes a net with a glitch reader, reads
// or writes a forced net or left a glitch in its last sample is never
// skipped.  NVC_SVSIM_ARM=0 runs every cone on each edge.
// High bit of svsim_ffstate_t.group[1] when an FF cone (sequential UDP)
// belongs to more than two edge groups: low bits index mgr->ff_extra_lo[]
#define SVSIM_EG_EXTRA (UINT32_C(1) << 31)

typedef struct {
   uint32_t group;
   uint32_t bit;
} svsim_ff_extra_eg_t;

typedef struct {
   uint64_t                  prev_bits;      // Packed previous inputs (z->x)
   uint64_t                  raw_prev_bits;  // Un-normalized previous inputs
   const svsim_seq_row_t    *rows;           // Rows in descriptor blob
   uint32_t                  nrows;
   uint32_t                  out_g;       // Global net of output q
   uint32_t                  out_off;     // Arena word offset of output q
   uint32_t                  out_next;    // Next-plane word offset of output q
   uint32_t                  k;           // FF index (id - ncomb)
   uint32_t                  in_off[SVSIM_SEQUDP_MAX_INPUTS];
   uint8_t                   in_2s[SVSIM_SEQUDP_MAX_INPUTS];
   uint8_t                   ninputs;
   uint8_t                   out_2s;
   uint8_t                   has_init;
   uint8_t                   init_val;    // SVSIM_SEQ_VAL_{0, 1, X}
   uint8_t                   has_level_row;
} svsim_sequdp_rt_t;

typedef struct {
   uint32_t serial;     // Delta serial of the last sample
   uint8_t  in_commit;
   uint8_t  nforced;    // Forced nets it reads or writes: never skipped
                        // while non-zero (svsim_pin_net)
   uint8_t  pinned;     // Never skipped
   uint8_t  is_report;  // Clocked R-cone (SVSIM_CF_REPORT with report_proc_id)
   uint32_t group[2];   // Edge groups (clock, async) or SVSIM_NONE
} svsim_ffstate_t;

_Static_assert(sizeof(svsim_ffstate_t) == 16,
               "svsim_ffstate_t must stay 16 bytes");

// A chunk function of generated code (svsim_jit_chunk)
typedef struct {
   jit_t               *jit;
   jit_handle_t         handle;
   jit_fast_entry_fn_t  native_fn;
   void                *native_func;
} svsim_jit_fn_t;

struct _rt_svsim_module {
   svsim_desc_t      desc;
   const void       *blob;
   svsim_chunk_fn_t *chunk_fn;
   void            **chunk_aux;
   shash_t          *gen_names;   // Generate-local net path -> local + 1
   svsim_jit_fn_t   *ccone_eval_fn; // [desc.hdr->nccones]
   svsim_jit_fn_t   *ccone_hist_fn; // [desc.hdr->nccones]
   svsim_jit_fn_t   *ccone_dis_fn;  // [desc.hdr->nccones]
};

typedef struct {
   rt_svsim_module_t *mod;
   svsim_inst_ctx_t  *ctx;
   sig_shared_t     **sigs;
   int32_t           *sig_offsets;
   uint32_t          *net_ids;
   uint32_t           block_off;   // First word of the instance block
   uint32_t           next_off;    // First word in FFW plane A'
   bool               own_ctx;     // Allocated by x_svsim_inst_new
   bool               link;        // Port link (x_svsim_link): no scope,
                                   // its nets are not names of a body
   bool               claimed;     // Report/C-cone procs claimed for this instance
   bool               need_marks;  // Stores of its SVSIM_NET_UNMARKED nets
                                   // mark (svsim_need_marks)
   rt_scope_t        *scope;       // Instance scope, or NULL
   uint8_t           *ccone_shadow;   // [mod->desc.hdr->shadow_bytes]
   rt_signal_t      **ccone_dis_sigs; // [mod->desc.hdr->nccones]
   rt_signal_t      **ccone_samp_sigs;// [mod->desc.hdr->nsampled]
} svsim_inst_t;

typedef struct {
   uint32_t     inst;
   uint32_t     local;          // Index in mod->desc.ccones[]
   uint32_t     proc_id;
   uint32_t     flags;          // svsim_ccone_flags_t
   uint32_t     last_serial;    // Delta serial of last queue on ccone_pend
   uint32_t     eg_idx;         // Owning edge group index
   uint32_t     eg_pos;         // Current slot inside ccmem[eg->cc_lo..cc_hi)
   uint32_t     hist_depth;     // Max history depth (0 if history-free)
   uint32_t     hist_rem;       // Clean cycles remaining before history steady-state
   uint8_t      armed;          // Target of sva_set_notify
   uint8_t      pre_armed;      // Snapshot of armed before kernel tick (verify)
   uint8_t      has_quiet;      // quiet_bits valid
   uint8_t      use_dfa;        // sva_has_dfa(cc->sva) cached at bind time
   uint8_t      sticky_disable; // Async disable_in_engine triggered since last tick
   uint8_t      bound;          // proc/sva/quiet/notify bound
   uint8_t      last_quiet;     // Previous eval was quiet & inputs clean
   uint8_t      inputs_dirty;   // Any sampled/disable input changed
   uint8_t      cc_parked;      // Parked in ccmem[eg->cc_active_hi..eg->cc_hi)
   uint8_t      park_outcome;   // Last quiet outcome (sva_quiet_outcome_t)
   uint8_t      pend_inline_outcome; // Outcome for pend_inline_ticks
   uint8_t      in_ccone_pend;  // Already queued in mgr->ccone_pend
   int64_t      dirty_step;     // Last time step (fs) an input changed
   uint32_t     pend_inline_ticks; // Inline fast-skip ticks pending Observed
   uint64_t     parked_at_tick; // eg->ticks when parked
   rt_proc_t   *proc;
   sva_t       *sva;
   uint8_t     *hist_buf;       // [ccd->hist_bytes] or NULL
   rt_signal_t *dis_sig;        // Kernel $disableN signal or NULL
   uint64_t     quiet_bits[SVA_QUIET_WORDS];
} svsim_ccone_rt_t;

typedef struct {
   uint32_t     net;       // Global net id
   uint32_t     nwords;
   uint32_t     width;
   uint8_t      is_port;   // Port net (T=0 shadow starts at x/0)
   uint8_t      two_state;
   uint16_t     pad;
   rt_signal_t *samp_sig;  // Optional $sampled.* kernel sig for T=0 init
   uint64_t    *src_a;
   uint64_t    *src_b;
   uint64_t    *dst_a;
   uint64_t    *dst_b;
} svsim_sampled_copy_t;

// An element of a memory a sample wrote into the next values
typedef struct {
   uint32_t net;
   uint32_t elem;
} svsim_touch_t;

#define SVSIM_DLY_VALID  (1u << 0)
#define SVSIM_DLY_DRIVEN (1u << 1)
#define SVSIM_DLY_DEEP   (1u << 2)

// Pending update queue of a one-bit net (or one bit of a multi-bit vector
// net): inline head plus optional pooled overflow chain sorted by `due`.
typedef struct {
   uint64_t due;        // Time of the earliest pending update
   uint32_t ovf;        // Pool index + 1 of next pending entry, or 0
   uint8_t  bits;       // Value (b << 1 | a) of earliest pending update
   uint8_t  flags;      // SVSIM_DLY_*
   uint8_t  drv_bits;   // Last driven value (for force/release restore)
   uint8_t  pad;
} svsim_delay_t;

_Static_assert(sizeof(svsim_delay_t) == 16, "svsim_delay_t must be 16 bytes");

typedef struct {
   uint64_t due;
   uint32_t next;       // Pool index + 1, or 0
   uint8_t  bits;
   uint8_t  pad[3];
} svsim_dly_ovf_t;

typedef struct {
   uint32_t     net;      // Global net id (or SVSIM_NONE for direct-signal bit)
   uint32_t     bit;      // Bit index in svsim LSB-first order (0..width-1)
   rt_signal_t *sig;      // Non-NULL for direct-signal dst mirror
   uint32_t     sig_off;  // Byte offset in sig->shared.data[]
   uint8_t      deposit;  // 1 if kernel observers exist -> deposit_signal
   uint8_t      pad[3];
} svsim_dly_vec_t;

// A non-blocking assignment with an intra-assignment delay
// (x_svsim_nba_delay) waiting for its time step or, in that time step, for
// the non-blocking region
typedef struct {
   uint32_t net;
   uint32_t lsb;        // Least significant bit it updates (bit 0 of the
                        // net is its least significant bit)
   uint32_t width;      // Bits updated, at most 64
   uint32_t pad;
   uint64_t a, b;       // Their values, bit 0 for bit lsb
} svsim_dnba_t;

// The nets with an update due at one time: pooled inside svsim's min-heap
typedef struct _svsim_dslot {
   uint64_t        when;
   A(uint32_t)     nets;   // Delay queue ids (0..nnets-1 for 1-bit, >=nnets for vec)
   A(svsim_dnba_t) nbas;   // Delayed non-blocking assignments, in order
   struct _svsim_dslot *next;  // Next exact time in the same wheel bucket
   uint8_t         touch_kernel; // A queued update can publish/wake the kernel
} svsim_dslot_t;

typedef struct {
   uint64_t       key;
   svsim_dslot_t *val;     // NULL marks an empty slot
} svsim_dslot_ent_t;

// 4096-slot hierarchical bitmap timing wheel for near-horizon delayed
// updates.  Simulation time is in femtoseconds; a slot spans 8192 fs
// (8.192 ps) and the wheel covers 33.5 ns.  Several exact timestamps may
// share a bucket (sorted list, usually one entry).
#define SVSIM_WHEEL_BITS    12u
#define SVSIM_WHEEL_SHIFT   13u
#define SVSIM_WHEEL_SIZE    (1u << SVSIM_WHEEL_BITS)
#define SVSIM_WHEEL_HORIZON ((uint64_t)SVSIM_WHEEL_SIZE << SVSIM_WHEEL_SHIFT)

typedef struct {
   uint64_t       base_time;
   uint64_t       l0_map;
   uint64_t       l1_map[64];
   svsim_dslot_t *slots[SVSIM_WHEEL_SIZE];
} svsim_twheel_t;

// Deduplicated immutable shape view for hosted stages (D3)
typedef struct {
   const rt_path_shape_hdr_t  *shdr;
   const rt_path_shape_path_t *paths;
   const rt_path_stamp_desc_t *stamps_desc;
   const rt_path_bit_desc_t   *bits;
   const rt_path_inst_t       *insts;
   const uint16_t             *peers;
} svsim_stage_shape_t;

// Compact 16-byte hosted stage record (D3)
typedef struct {
   uint32_t p_net;       // Watched P global net id, or ksrc index | SVSIM_STAGE_P_KSRC
   uint32_t dst_net;     // Destination global net id
   uint32_t shape_idx;   // Index into mgr->stage_shapes[]
   uint32_t val_off;     // Offset into mgr->stage_vals (rt_pd_cval_pool_t)
} svsim_stage_t;

_Static_assert(sizeof(svsim_stage_t) == 16, "svsim_stage_t must be 16 bytes");

// Inline 2-state delay cache for the common unconditional 1-bit stages
typedef struct {
   uint32_t d01, d10;    // delay for 0->1 and 1->0 (fs)
   uint32_t r01, r10;    // reject limit for 0->1 and 1->0 (fs)
   uint32_t src_slot;    // stage_src_last[] slot for a single-source PATH stage
   uint8_t  simple_2s;
   uint8_t  is_net;
   uint8_t  pad[2];
} svsim_stage_fast_t;

typedef struct {
   uint64_t tab_a;       // Probed 2-state truth table A
   uint64_t tab_b;       // Probed 2-state truth table B
   uint64_t last_step;   // Time step of chg_mask / depth_mask
   uint32_t p_g;         // Global net ID of P
   uint32_t in_g[6];     // Global net IDs of D0 inputs
   uint32_t kstage_idx;  // Kernel stage index (if non-hosted), or SVSIM_NONE
   uint32_t slice_lo;    // Topological cone slice in mgr->replay_cones[]
   uint32_t slice_hi;
   uint8_t  nin;         // 2..6
   uint8_t  ndepths;     // 2..6
   uint8_t  in_rank[6];  // Depth rank 0..ndepths-1
   uint8_t  chg_mask;    // Changed input mask in last_step
   uint8_t  depth_mask;  // Changed depth-rank mask in last_step
   uint8_t  probed;      // 0 = pending, 1 = ready
} svsim_replay_t;

typedef struct {
   uint32_t rep_idx;
   uint8_t  in_idx;
   uint8_t  rank;
} svsim_replay_fan_t;

typedef struct {
   uint64_t tab_a;       // Mode 1: probed truth table A
   uint64_t tab_b;       // Mode 1: probed truth table B
   uint32_t read_g;      // Global net ID of read signal
   uint32_t in_g[6];     // Mode 1: D0 input global nets
   uint32_t slice_lo;    // Mode 1: cone slice
   uint32_t slice_hi;
   uint8_t  mode;        // 0 = pre-step old value, 1 = depth-c replay
   uint8_t  nin;         // Mode 1: 1..6
   uint8_t  le_mask;     // Mode 1: inputs with depth <= c_depth
   uint8_t  probed;      // Mode 1: 0 = pending, 1 = ready
} svsim_ff_staged_t;
#define SVSIM_STAGE_P_KSRC (UINT32_C(1) << 31)

// Stamp back-reference from a source global net to a hosted PATH stage's stamp
typedef struct {
   uint32_t stage_idx;
   uint16_t stamp_idx;
   uint8_t  posedge;
   uint8_t  pad;
} svsim_stage_stamp_ref_t;

// Kernel-source hub for hosted NET stages whose source is not svsim-driven
typedef struct {
   rt_svsim_mgr_t *mgr;
   rt_signal_t    *sig;
   rt_watch_t     *watch;
   uint32_t        offset;
   uint32_t        width;
   uint32_t        st_lo;     // Range in mgr->ksrc_stages[st_lo..st_hi)
   uint32_t        st_hi;
   uint32_t        prev_off;  // Offset into mgr->ksrc_prev[]
} svsim_ksrc_t;

typedef struct _svsim_census svsim_census_t;   // svsim-census-rt.h
// One word of a bit range an always @(...) cone waits on (the event table
// of its descriptor): the cone runs only when the masked bits differ from
// their copy in sens_snap[2 * i] (A) and [2 * i + 1] (B)
typedef struct {
   uint32_t net;
   uint32_t word;       // Word of the net's A plane
   uint32_t cone;       // Combinational cone id
   uint32_t pad;
   uint64_t mask;
} svsim_sens_t;

// sens_mode of a combinational cone
#define SVSIM_SENS_OFF    0   // Woken by every change of a net it reads
#define SVSIM_SENS_FIRST  1   // Tests its event table until it first ran
#define SVSIM_SENS_ALWAYS 2   // Always tests its event table

// A copy the runtime makes (svsim_forward): the net and the word offset
// of its A plane
typedef struct {
   uint32_t net;
   uint32_t a_off;
   uint32_t quiet;      // Not marked while edge forwarding is on
} svsim_fwd_t;

// The kernel copy of a memory given back to the system (svsim_mem_release)
typedef struct {
   uint32_t  net;
   uint8_t  *base;      // Released range, page aligned
   size_t    len;
   uint8_t   fill;      // Initial value of every byte of the signal
} svsim_memrel_t;

// A blocking ingress during PHASE_PROC while flip-flops are queued in
// trig_cur: applied after svsim_sample_ffs (before svsim_settle_l0) so
// flip-flops sampled at this edge see the old value while combinational
// cones still settle in the same slot.
typedef struct {
   uint32_t net;
   uint32_t e_lo;
   uint32_t e_hi;
   uint32_t off;
   bool     has_b;
} svsim_defer_in_t;

typedef A(rt_svsim_module_t *) module_list_t;
typedef A(svsim_inst_t) inst_list_t;
typedef A(uint32_t) u32_list_t;

static int32_t svsim_link_chunk(void *aux, svsim_inst_ctx_t *ctx,
                                uint32_t local, uint32_t mode);

struct _rt_svsim_mgr {
   rt_model_t               *model;
   const svsim_kernel_ops_t *ops;
   void                     *ops_arg;

   module_list_t   modules;
   inst_list_t     insts;
   hash_t         *mod_map;      // Descriptor blob -> module
   ihash_t        *link_mods;    // Layout of a port link -> svsim_link_t
   bool            finished;
   bool            error;
   bool            in_reset;
   bool            mark_hold;    // A cone with disp.hold is running
   uint8_t         mark_slow;    // in_reset | mark_hold: x_svsim_mark
                                 // leaves its fast path
   bool            t0_pending;   // Latency-0 start-up at 0+0 not done
   bool            t0_published; // 2-state nets published at reset
   bool            in_defer_flush;
   bool            in_update_loop;
   bool            in_publish;   // svsim_kernel_publish_range deposits
   svsim_phase_t   phase;

   // State
   uint64_t       *arena;        // Scalar planes A, [B], [FFW A'], [FFW B']
   size_t          arena_mmap_bytes;   // >0 if huge-page mapped
   uint32_t        arena_words;  // Words per A/B plane
   uint32_t        ff_words;     // Words per FFW A'/B' plane
   size_t          next_words;   // Words from plane A to FFW plane A'
   bool            b_planes;     // The arena has planes B and B'
   uint64_t       *zero_b;       // Read-only zero words: the unknown plane
                                 // of every 2-state net (svsim_zero_b)
   size_t          zero_bytes;
   uint64_t       *shadow;
   uint32_t        shadow_words;
   uint8_t        *mem_arena;    // Contiguous PackedMem pool (nelems > 1)
   size_t          mem_bytes;    // Total bytes of mem_arena
   size_t          mem_mmap_bytes;     // >0 if huge-page mapped
   svsim_mem_t    *mems;         // [nmems] indexed by nets[g].a_off
   uint32_t        nmems;

   // Hot metadata slab (huge-page backed when >= SVSIM_ARENA_HP_MIN)
   uint8_t        *meta_slab;
   size_t          meta_mmap_bytes;
   uint32_t        nfan;
   uint32_t        nfanw;
   uint32_t        nmtab;
   uint32_t        nffmem;
   uint32_t        n_net_groups;
   uint32_t        n_own_groups;

   // Nets
   uint32_t        nnets;
   svsim_hotrec_t *hot;
   svsim_net_t    *nets;
   uint32_t       *fan;
   svsim_fanw_t   *fanw;
   svsim_mtab_t   *mtab;         // Mark tables of all instances
   uint32_t       *mtab_lo;      // [nnets + 1]: entries of each net in
   uint32_t       *mtab_ent;     // mtab_ent[mtab_lo[g]..mtab_lo[g + 1])
   uint32_t       *fwd_lo;       // [nnets + 1]: nets copied from each net
   svsim_fwd_t    *fwd;          // in fwd[fwd_lo[g]..fwd_lo[g + 1])
   uint32_t       *fwd_qhi;      // [nnets]: end of the copies of g that
                                 // svsim_forward visits with edge_fwd
   bool            edge_fwd;     // Edge groups of quiet copies merged
                                 // into their sources
   uint32_t       *own_groups;   // Saved net_groups and eg_lo/eg_hi
   uint32_t       *own_eg;       // ranges (2 per net) of each net
   bool            dclk_active;  // Derived-clock edge groups merged
   bool            dclk_done;    // Post-t0 derived-clock pass attempted
   bool            dclk_slab_orig; // dclk_orig_* pointers live inside meta_slab
   uint32_t        ndclk;        // Merged derived-clock nets
   svsim_dclk_ent_t *dclk_ents;  // [ndclk]
   uint8_t        *dclk_flag;    // [nnets] 1 iff net is a merged derived clock
   uint8_t        *dclk_cone;    // [ncomb] 1 iff cone is a merged derived clock
   svsim_egroup_t *dclk_orig_groups;
   uint32_t        dclk_orig_ngroups;
   uint32_t       *dclk_orig_ffmem;
   uint32_t        dclk_orig_nffmem;
   uint32_t       *dclk_orig_ccmem;
   uint32_t        dclk_orig_nccmem;
   uint32_t       *dclk_orig_net_groups;
   uint32_t        dclk_orig_n_net_groups;
   uint32_t       *dclk_orig_eg_range;   // [2 * nnets]
   uint32_t       *dclk_orig_ff_groups;  // [2 * nff]
   svsim_ff_extra_eg_t *dclk_orig_ff_extra;
   uint32_t        dclk_orig_nff_extra;
   uint32_t       *dclk_orig_fan;
   uint32_t       *dclk_orig_fan_hi;     // [nnets]
   uint32_t       *dclk_orig_ff_hi;      // [nnets]
   svsim_fanw_t   *dclk_orig_fanw;
   svsim_egroup_t *dclk_new_groups;      // Heap-allocated merged arrays when
   uint32_t       *dclk_new_ffmem;       // dclk_slab_orig is true
   uint32_t       *dclk_new_net_groups;
   svsim_fanw_t   *dclk_new_fanw;
   uint32_t       *dclk_new_fwd_qhi;     // Rebuilt edge_fwd arrays when
   uint32_t       *dclk_new_efwd_groups; // dclk_slab_orig is true
   svsim_fanw_t   *dclk_restored_fanw;   // Rebuilt fanw if meta_slab != NULL
   A(svsim_memrel_t) memrel;     // Kernel copies given back
   hash_t         *sig_map;      // rt_signal_t * -> first net + 1
   uint32_t       *sig_next;     // Next net on the same signal + 1
   uint32_t           *slink_dn_lo;       // [nnets + 1]: P -> C slice-links
   svsim_slink_t      *slink_dn;
   svsim_slink_par_t  *slink_dn_par;      // [nslink_dn_par]
   svsim_slink_word_t *slink_dn_words;    // [nslink_dn_words]
   uint32_t           *slink_dn_u1;       // [nslink_dn_u1]
   uint64_t           *slink_dn_prev;     // [nslink_dn_prev]
   uint32_t           *slink_up_lo;       // [nnets + 1]: C -> P slice-links
   svsim_slink_t      *slink_up;
   uint32_t            nslink_dn;
   uint32_t            nslink_dn_par;
   uint32_t            nslink_dn_words;
   uint32_t            nslink_dn_u1;
   uint32_t            nslink_dn_prev;
   uint32_t            nslink_up;
   svsim_slclk_t      *slclk;             // Clock bits (svsim_build_slclk)
   uint32_t           *slclk_ng;          // Their net_groups entries
   uint32_t            nslclk;
   uint32_t            nslclk_off;        // Given back (svsim_slclk_off)
   bool                slclk_on;          // NVC_SVSIM_SLCLK

   // Cones in level order: combinational cones first, then FF cones
   uint32_t        ncones;
   uint32_t        ncomb;
   svsim_disp_t   *disp;
   uint32_t       *cone_stmt;
   uint32_t       *cone_name;
   uint32_t       *net_writer;   // Combinational cone writing a net
   uint32_t       *cw_lo;        // [nnets + 1] into cw
   uint32_t       *cw;           // Every combinational cone writing a net
                                 // (elements of a memory, bits of a
                                 // vector: several)
   uint32_t       *self_lo;      // [ncomb + 1] into self_nets
   uint32_t       *self_nets;    // Nets an always_comb cone reads and
                                 // writes, or every net a cone with
                                 // disp.hold writes
   u32_list_t      self_snap;    // Their values before the cone runs
   uint8_t        *sens_mode;    // [ncomb] or NULL: SVSIM_SENS_*
   uint32_t       *sens_lo;      // [ncomb + 1] into sens
   svsim_sens_t   *sens;         // Event bits of always @(...) cones
   uint64_t       *sens_snap;    // Their values when the cone last waited
   uint8_t        *sens_pend;    // [ncomb]: an update changed an event bit
                                 // and a later one restored it
   uint32_t       *sens_net_lo;  // [nnets + 1] into sens_net_ent: the
   uint32_t       *sens_net_ent; // entries of sens on each net
   uint32_t       *cone_inst;
   uint32_t       *cone_local;   // Index of the cone in its descriptor
   uint8_t        *cone_cyc;     // Combinational cone on a cycle
   uint8_t        *cone_dead;    // Never scheduled (svsim_find_dead)
   uint8_t        *net_dead;     // [nnets] or NULL: written by dead cones
   uint32_t        n_dead;
   svsim_ffstate_t *ff;          // Indexed by cone id - ncomb
   uint8_t        *ff_armed;     // [nff]: inputs changed since the last
                                 // sample (svsim_arm); kept out of ff so
                                 // that a mark tests a small array
   uint32_t        nff;
   uint32_t       *ffw_lo;       // [nnets + 1]: FF writers of each net in
   uint32_t       *ffw;          // ffw[ffw_lo[g]..ffw_lo[g + 1])
   bool            arm_on;       // Armed skipping (NVC_SVSIM_ARM)
   bool            hold_on;      // Held marks of cones on a cycle of
                                 // several cones (NVC_SVSIM_HOLD)
   uint32_t        cur_ff;       // FF being sampled, or SVSIM_NONE
   bool            sample_quiet; // Last SVSIM_MODE_SAMPLE changed no next value

   // Clocked R-cone report processes
   bool            report_own;      // Claim and wake R-cone kernel procs
   bool            checker_verify;  // NVC_CHECKER_VERIFY=1
   bool            slot_proc_tail;  // Phase 2 of SLOT_PROCESS after report wake
   uint32_t        n_reports;       // Number of live R-cones
   uint32_t       *report_proc_id;  // [nff] 1-based engine proc_id (if n_reports > 0)
   rt_proc_t     **report_proc;     // [nff] claimed rt_proc_t * (if n_reports > 0)
   u32_list_t      report_hits;     // Cone ids of hit R-cones in current delta
   uint64_t        n_report_hits;   // Total R-cone hits

   // Concurrent SVA C-cones
   bool                  ccone_own;
   uint32_t              nccones;
   svsim_ccone_rt_t     *ccones;
   uint32_t             *ccmem;          // C-cone indices per edge group
   uint32_t              nccmem;
   uint32_t             *cc_dis_lo;      // [nnets + 1] into cc_dis
   uint32_t             *cc_dis;         // C-cones with disable_in_engine on net g
   uint32_t             *cc_in_lo;       // [nnets + 1] into cc_in
   uint32_t             *cc_in;          // History-free C-cones reading net g
   svsim_sampled_copy_t *sampled_copies; // Flat copy list for snapshot_shadows
   uint32_t              n_sampled_copies;
   uint32_t             *samp_lo;        // [nnets + 1] into samp_idx
   uint32_t             *samp_idx;       // Indices into sampled_copies[]
   uint8_t              *samp_dirty;     // [nnets] queued in shadow_dirty
   u32_list_t            shadow_dirty;   // Global nets modified since last snapshot
   bool                  shadow_full_sync; // Sync all sampled copies on next step
   int64_t               shadow_step;    // Time step (fs) of current shadow
   u32_list_t            ccone_pend;     // Pending C-cones for Observed phase
   u32_list_t            ccone_eg_pend;  // Edge groups with pending ticks
   u32_list_t            ccone_inline_pend; // C-cones with pending inline skips
   u32_list_t            cc_dis_dirty;   // Deferred disable nets touched inside JIT
   A(rt_proc_t *)        ccone_wakes;    // Kernel action-tail procs to wake
   uint64_t              n_ccone_evals;
   uint64_t              n_ccone_skips;
   uint64_t              n_ccone_parked_skips;
   uint64_t              n_ccone_ticks;
   uint64_t              n_ccone_wakes;
   uint64_t              n_shadow_copies;

   // Edge groups
   uint32_t        ngroups;
   svsim_egroup_t *groups;
   uint32_t       *ffmem;
   uint32_t       *net_groups;   // Group ids by clock net (eg_lo..eg_hi),
                                 // each with its edge kind in the top
                                 // bits (SVSIM_NG_*)

   // Scheduling
   svsim_bits_t    l0;           // Dirty combinational cones
   svsim_bits_t    reset_todo;   // always_comb cones of the reset passes
   u32_list_t      trig_a;
   u32_list_t      trig_b;
   u32_list_t     *trig_cur;
   u32_list_t     *trig_next;
   uint32_t        serial;       // Delta serial of trig_cur
   u32_list_t      commits;
   A(svsim_touch_t) touch;       // Memory elements to commit
   u32_list_t      touch_all;    // Memories to commit as a whole
   u32_list_t      glitches;     // Registers updated and restored
   u32_list_t      pubq;
   u32_list_t      t0ev;         // Observed from before 0+0 (svsim_t0_events)
   A(svsim_defer_in_t) defer_in; // Blocking ingresses waiting for FF samples
   A(uint64_t)     defer_words;  // Saved A/B words for defer_in
   u32_list_t      publish_in;   // Inputs woken while in_publish
   uint32_t        pass_limit;

   bool            fast2s;       // Run 2-state variants (NVC_SVSIM_2S=1)
   bool            unmarked;     // Stores of SVSIM_NET_UNMARKED nets do
                                 // not mark (NVC_SVSIM_UNMARKED)
   bool            runs;         // Runs of cones in one call
                                 // (SVSIM_MODE_RUN, NVC_SVSIM_RUN)
   bool            fwd_on;       // Copies made by the runtime
                                 // (NVC_SVSIM_FWD)
   bool            stage_on;     // Hosted path/net stages (NVC_SVSIM_STAGE)
   bool            all_marked;   // Every mark_all set (svsim_set_forced)
   bool            mark_hook;    // cen != NULL || s0_stats != NULL
   bool            slow_eval;    // nforced > 0 || cen != NULL || s0_stats != NULL
   uint32_t        nforced;      // Nets with SVSIM_NET_FORCED

   // Statistics
   uint64_t        n_visits;
   uint64_t        n_marks;
   uint64_t        n_ff_runs;    // FF samples
   uint64_t        n_ff_skips;   // FF cones skipped on their edge
   uint64_t        n_group_skips;   // Edge groups skipped as a whole
   uint64_t        n_fast;       // Calls of a 2-state variant
   uint64_t        n_runs;       // Calls in SVSIM_MODE_RUN
   uint64_t        n_fwd;        // Copies made by the runtime
   uint32_t        n_quiet;      // Quiet copies (svsim_build_edge_fwd)
   uint64_t        n_deopt[SVSIM_DEOPT_COUNT];

   svsim_census_t *cen;          // NVC_SVSIM_CENSUS, else NULL

   // Delayed updates (x_svsim_delay & hosted stages) + pooled min-heap
   svsim_delay_t   *dly;           // [dly_cap] pending update queues, or NULL
   uint32_t         dly_cnt;       // Active queue slots (nnets + dly_vec_cnt)
   uint32_t         dly_cap;
   svsim_dly_vec_t *dly_vec;       // [dly_vec_cnt] mapping for q >= nnets
   uint32_t         dly_vec_cnt;
   uint32_t         dly_vec_cap;
   svsim_dly_ovf_t *dly_ovf;       // Pooled overflow nodes for depth > 1
   uint32_t         dly_ovf_cnt;
   uint32_t         dly_ovf_cap;
   uint32_t         dly_ovf_free;  // Freelist head (index + 1, or 0)
   svsim_dslot_t  **dly_heap;      // Min-heap of active time slots by `when`
   uint32_t         dly_heap_cnt;
   uint32_t         dly_heap_cap;
   svsim_dslot_t  **dly_pool;      // Recycled empty time slots
   uint32_t         dly_pool_cnt;
   uint32_t         dly_pool_cap;
   svsim_dslot_t     *dly_last_slot; // Cached slot for the most recent timestamp
   svsim_dslot_ent_t *dly_slot_map;  // Open-addressed map when heap_cnt > 16
   uint32_t           dly_slot_cap;  // Power of two (or 0)
   uint32_t           dly_slot_cnt;  // Live entries in dly_slot_map
   svsim_twheel_t    *twheel;        // Near-horizon timing wheel, or NULL
   uint64_t         dly_armed_when;// Earliest time armed with kernel timeout
   bool             dly_armed;     // True if a kernel timeout is armed
   bool             dly_suspended; // Fast-forward loop owns timeout arming
   bool             tc_violated;   // A hosted timing check violated this step
   uint64_t         n_dly_sched;   // Updates scheduled
   uint64_t         n_dly_cancel;  // Pending entries cancelled/rejected
   uint64_t         n_dly_commit;  // Updates matured
   uint64_t         n_dly_after0;  // Zero-delay immediate stores
   uint64_t         n_dly_deep;    // Schedules resulting in depth > 1
   uint32_t         dly_max_depth; // Max pending queue depth observed

   // Delayed non-blocking assignments (x_svsim_nba_delay) of this time
   // step, made in its non-blocking region
   A(svsim_dnba_t) dnba_due;
   uint64_t        n_dnba_sched; // Scheduled
   uint64_t        n_dnba_commit;// Made and changed their net

   // Armed FF bitset per edge group (svsim_build_arming / svsim_sample_ffs)
   uint64_t       *eg_armed;     // Packed 64-bit armed bitset per edge group
   uint32_t       *ff_eg_bit;    // [2*nff] bit index in eg_armed per group[0/1]
   uint32_t       *ff_extra_lo;  // CSR offsets for FFs with > 2 edge groups
   svsim_ff_extra_eg_t *ff_extra_eg; // Extra (group, armed bit) pairs
   uint32_t        n_ff_extra;   // Count of FFs with extra edge groups

   // Native sequential UDP evaluators (svsim_build_sequdps / svsim_eval_sequdp)
   svsim_sequdp_rt_t *sequdps;   // [nsequdps] per-instance runtime state
   uint32_t       *ff_sequdp;    // [nff] 1-based index in sequdps[], or 0
   u32_list_t      sequdp_chg;   // Indices in sequdps[] with pending commits
   uint32_t        nsequdps;
   uint64_t        n_sequdp_evals;

   // Native 1-bit table/LUT evaluators (svsim_build_luts / svsim_eval_lut)
   svsim_lut_t    *luts;         // [nluts] 64-byte aligned descriptors
   uint32_t       *lut_raw_g;    // [nluts] primary output net id (cold)
   uint32_t       *disp_lut;     // [ncomb] cone id -> index in luts[]
   uint64_t       *lut_mask;     // [l0.nw] bitset of active LUT cones
   uint8_t        *val1;         // [arena_words] dense 1-byte (b<<1|a) mirror
   uint32_t       *v1_only_nets; // [nv1_only] nets with deferred arena writes
   uint32_t        nv1_only;
   bool            val1_dirty;   // v1_only_nets hold updates not yet in arena
   uint32_t       *v1_dirty_luts;   // [nluts] LUTs with such an update
   uint32_t        nv1_dirty;
   uint32_t        nluts;
   uint8_t         luts_fast_flags; // SVSIM_LUT_V1_ONLY | SVSIM_LUT_INLINE_MARK
   uint64_t        n_lut_evals;
   // LUT candidates and support masks probed before dead-code pruning
   uint32_t       *pre_lut_cids;
   uint32_t       *pre_lut_raws;
   svsim_lut_t    *pre_luts;
   uint32_t        n_pre_luts;
   uint64_t       *cone_supp_mask; // [ncones] bits over descriptor reads

   // Native 1-bit FF evaluators (svsim_build_ffluts / svsim_eval_fflut)
   svsim_fflut_t  *ffluts;       // [nffluts] 64-byte aligned descriptors
   uint32_t       *ff_lut;       // [nff] 1-based index in ffluts[], or 0
   uint32_t       *fflut_k;      // [nffluts] FF index k (id - ncomb)
   u32_list_t      ff_chg;       // Indices in ffluts[] with pending commits
   uint32_t        nffluts;
   uint32_t        nffluts_dly;  // Native FFs with fused constant-delay output
   uint64_t        n_fflut_evals;
   uint64_t        n_fflut_skip; // Native FF samples that left state unchanged

   bool            in_probe;     // Suppresses marks during truth-table probe
   bool            in_dly_probe; // Captures x_svsim_delay calls during probe
   bool            probe_bad;    // Set if probed cone calls delay/touch/glitch
   uint32_t        probe_marks;  // Marks emitted in one probed invocation
   uint32_t        probe_dly_calls;
   uint32_t        probe_dly_g;
   uint8_t         probe_dly_bits;
   int64_t         probe_dly_after;

   A(svsim_vhold_t) vholds;      // Values put from VPI (svsim_vhold_*)
   A(svsim_vwrap_t) vwraps;      // Their writers (svsim_vhold_chunk)
   A(uint64_t)     vhold_snap;   // Values before a writer ran
   uint32_t        vhold_run;    // Cone run by svsim_vhold_chunk
   uint32_t        vhold_pend;   // Holds to end (svsim_vhold_flush)
   bool            release_woke; // Writers woken by a release
                                 // (rt_svsim_release_now)
   struct _svsim_s0_stats *s0_stats; // NVC_SVSIM_RTSTATS, else NULL

   // Hosted NET and PATH stages (Step A / M2; kept at end for 0% overhead when unused)
   bool                     built;
   bool                     pre_finished;
   bool                     stages_inited;
   uint32_t                 nstages;
   uint32_t                 nstages_path;
   uint32_t                 nstages_net;
   svsim_stage_t           *stages;          // [nstages] 16-byte compact records
   svsim_stage_fast_t      *stage_fast;      // [nstages] inline 1-bit delay cache
   uint32_t                *stage_dly_base;  // [nstages] base queue id in mgr->dly[]
   uint32_t                *stage_prev_off;  // [nstages] byte offset in stage_prev[]
   uint8_t                 *stage_prev;      // flat prev bits for svsim-sourced stages
   svsim_stage_shape_t     *stage_shapes;    // [n_stage_shapes]
   uint32_t                 n_stage_shapes;
   rt_pd_cval_pool_t        stage_vals;      // Compact design value blob (D3)
   uint32_t                *stage_p_lo;      // [nnets + 1] CSR into stage_p_list[]
   uint32_t                *stage_p_list;
   uint32_t                *stage_src_lo;    // [nstages] start in stage_srcs[]
   uint32_t                *stage_srcs;      // Source global net ids for PATH stages
   uint32_t                *stage_stamp_lo;  // [nstages] start in stage_stamps[]
   int64_t                 *stage_stamps;    // Edge stamp timestamps (-1 if none)
   uint32_t                *stage_src_slot;  // [nnets] slot in stage_src_last[] or SVSIM_NONE
   uint64_t                *stage_src_last;  // [n_stage_src_nets] last-event time
   uint8_t                 *stage_src_prev;  // [n_stage_src_nets] prev bit 0 for edge stamps
   uint32_t                 n_stage_src_nets;
   uint32_t                *stage_stamp_net_lo;   // [n_stage_src_nets + 1]
   svsim_stage_stamp_ref_t *stage_stamp_net_list;
   uint32_t                *stage_dst_idx;   // [nnets] stage idx + 1, or 0
   svsim_ksrc_t            *ksrcs;           // [nksrcs] kernel-source NET hubs
   uint32_t                 nksrcs;
   uint32_t                *ksrc_stages;     // Stage indices grouped by ksrc
   uint8_t                 *ksrc_prev;       // Flat prev bits for ksrcs
   u32_list_t               stage_q;         // Dirty stage P / src nets for slot flush
   uint64_t                 n_stage_cb_path;
   uint64_t                 n_stage_cb_net;

   // M3 depth-ordered replay & staged FF sampling (kept at end for 0% RTL overhead)
   svsim_replay_t          *replays;         // [nreplays]
   uint32_t                 nreplays;
   uint32_t                *replay_p_idx;    // [nnets] 1-based index in replays[], or 0
   uint32_t                *replay_in_slot;  // [nnets] slot in replay_in_*[], or SVSIM_NONE
   uint32_t                 n_replay_in;
   uint64_t                *replay_in_step;  // [n_replay_in]
   uint8_t                 *replay_in_old;   // [n_replay_in]
   uint8_t                 *replay_in_cur;   // [n_replay_in]
   uint32_t                *replay_fan_lo;   // [n_replay_in + 1]
   svsim_replay_fan_t      *replay_fan;
   uint32_t                *replay_cones;    // Flat topological cone-id slices
   svsim_ff_staged_t       *ff_staged;       // [n_ff_staged]
   uint32_t                 n_ff_staged;
   uint32_t                *ff_staged_lo;    // [nff + 1] CSR into ff_staged[]
   u32_list_t               kstage_replay_q; // Dirty non-hosted/kernel-stage replays
   uint64_t                 n_replays;
   uint64_t                 n_ff_staged_hits;

   // Hosted SDF timing checks (rt_tcheck_stage_t)
   uint32_t                 n_tc_pins;
   uint32_t                 n_tc_checks;
   uint32_t                *tc_net_pin;      // [nnets] pin idx or SVSIM_NONE
   struct _svsim_tc_pin    *tc_pins;         // [n_tc_pins]
   struct _svsim_tc_check  *tc_checks;       // [n_tc_checks]
   struct _svsim_tc_target *tc_targets;      // Flat target list for pins
   uint32_t                *tc_sig_nets;     // Flat stage-sig -> global net map
   u32_list_t               tc_dirty;        // Dirty pin indices for end-of-step

   // YAWNS conservative positive-delay multi-core engine (NULL when threads<=1)
   svsim_mt_t              *mt;
   bool                     mt_tried;
};

static __thread svsim_mt_tile_t *svsim_tls_tile = NULL;
static __thread bool             svsim_tls_in_probe = false;

static inline bool svsim_in_probe(const rt_svsim_mgr_t *mgr)
{
   return unlikely(mgr->mt != NULL && svsim_tls_tile != NULL)
      ? svsim_tls_in_probe : mgr->in_probe;
}

static inline uint64_t svsim_cur_now(const rt_svsim_mgr_t *mgr)
{
   if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
      return svsim_tls_tile->cur_now;
   return mgr->model != NULL ? model_now(mgr->model, NULL) : 0;
}

static void svsim_mt_mark(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                          uint32_t g);

static svsim_census_t *census_new(void);
static void census_report(rt_svsim_mgr_t *mgr);
static void census_free(svsim_census_t *c);
static struct _svsim_s0_stats *svsim_s0_new(void) __attribute__((noinline, cold));
static void svsim_s0_note_net(rt_svsim_mgr_t *mgr, uint32_t off)
   __attribute__((noinline, cold));
static void svsim_s0_note_lut(rt_svsim_mgr_t *mgr, uint32_t li, uint32_t idx,
                              bool changed, uint32_t ooff, uint32_t foff,
                              uint32_t ff_k) __attribute__((noinline, cold));
static void svsim_s0_note_fflut(rt_svsim_mgr_t *mgr, uint32_t k,
                                const uint32_t *io)
   __attribute__((noinline, cold));
static void svsim_s0_report_and_free(rt_svsim_mgr_t *mgr)
   __attribute__((noinline, cold));
static bool svsim_count_pass(rt_svsim_mgr_t *mgr, unsigned *passes);
static void svsim_after_ingress(rt_svsim_mgr_t *mgr, bool blocking);
static void svsim_finish(rt_svsim_mgr_t *mgr);
static void svsim_delay_free(rt_svsim_mgr_t *mgr);
static void svsim_stages_free(rt_svsim_mgr_t *mgr);
static bool svsim_kernel_observed(const rt_signal_t *sig);
static bool svsim_is_sequdp_out(const rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_stages_reset(rt_svsim_mgr_t *mgr);
static void svsim_tchecks_reset(rt_svsim_mgr_t *mgr);
static void svsim_tchecks_free(rt_svsim_mgr_t *mgr);
static void svsim_need_marks(rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_watch_input(rt_model_t *m, rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_flush_stages(rt_svsim_mgr_t *mgr, uint64_t now);
static __attribute__((noinline, cold))
bool svsim_flush_stages_loop(rt_svsim_mgr_t *mgr, bool finishing);
static __attribute__((noinline)) void svsim_mark_stage_net(rt_svsim_mgr_t *mgr, uint32_t g, svsim_hotrec_t *h, uint32_t aux);
// Iterates over the global nets on a kernel signal
#define FOR_SIG_NETS(mgr, sig, g)                                        \
   for (uint32_t g = (uint32_t)(uintptr_t)hash_get((mgr)->sig_map, (sig)); \
        g-- != 0; g = (mgr)->sig_next[g])

static void svsim_kernel_publish(void *arg, rt_svsim_mgr_t *mgr,
                                 uint32_t net);
static void svsim_kernel_publish_elem(void *arg, rt_svsim_mgr_t *mgr,
                                      uint32_t net, uint32_t elem);
static void svsim_kernel_request_delta(void *arg);
static bool svsim_kernel_limit(void *arg, rt_svsim_mgr_t *mgr,
                               unsigned passes);

static int32_t svsim_jit_chunk(void *aux, svsim_inst_ctx_t *ctx,
                               uint32_t local, uint32_t mode);
static bool svsim_run_guarded(rt_model_t *m, rt_svsim_mgr_t *mgr,
                              bool (*fn)(rt_model_t *, rt_svsim_mgr_t *,
                                         void *),
                              void *arg);
static void svsim_sync_silent(rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_flush_val1_to_arena(rt_svsim_mgr_t *mgr);
static void svsim_luts_drop_fast(rt_svsim_mgr_t *mgr, bool drop_inline);
static void svsim_refresh_sampled_ptrs(rt_svsim_mgr_t *mgr);
static void svsim_mark_ccone_in(rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_flush_ccone_dis(rt_svsim_mgr_t *mgr);
static void svsim_bind_ccone(rt_svsim_mgr_t *mgr, svsim_ccone_rt_t *cc);

static inline void svsim_copy_sampled(const svsim_sampled_copy_t *sc)
{
   const uint32_t nw = sc->nwords;
   if (likely(nw == 1)) {
      sc->dst_a[0] = sc->src_a[0];
      sc->dst_b[0] = sc->src_b[0];
   }
   else {
      memcpy(sc->dst_a, sc->src_a, (size_t)nw * sizeof(uint64_t));
      memcpy(sc->dst_b, sc->src_b, (size_t)nw * sizeof(uint64_t));
   }
}

__attribute__((noinline))
static void svsim_snapshot_shadows_slow(rt_svsim_mgr_t *mgr, int64_t now)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   mgr->shadow_step = now;
   const svsim_sampled_copy_t *copies = mgr->sampled_copies;
   if (unlikely(mgr->shadow_full_sync)) {
      mgr->shadow_full_sync = false;
      const uint32_t n = mgr->n_sampled_copies;
      for (uint32_t i = 0; i < n; i++)
         svsim_copy_sampled(&(copies[i]));
      mgr->n_shadow_copies += n;
      for (unsigned i = 0; i < mgr->shadow_dirty.count; i++)
         mgr->samp_dirty[mgr->shadow_dirty.items[i]] = 0;
      mgr->shadow_dirty.count = 0;
      return;
   }

   for (unsigned i = 0; i < mgr->shadow_dirty.count; i++) {
      const uint32_t g = mgr->shadow_dirty.items[i];
      mgr->samp_dirty[g] = 0;
      const uint32_t lo = mgr->samp_lo[g];
      const uint32_t hi = mgr->samp_lo[g + 1u];
      for (uint32_t k = lo; k < hi; k++)
         svsim_copy_sampled(&(copies[mgr->samp_idx[k]]));
      mgr->n_shadow_copies += hi - lo;
   }
   mgr->shadow_dirty.count = 0;
}

static inline void svsim_snapshot_shadows(rt_svsim_mgr_t *mgr)
{
   if (likely(mgr->n_sampled_copies == 0) || unlikely(mgr->in_reset))
      return;
   const int64_t now = mgr->model != NULL ? model_now(mgr->model, NULL) : 0;
   if (likely(mgr->shadow_step == now))
      return;
   if (likely(!mgr->shadow_full_sync && mgr->shadow_dirty.count == 0)) {
      mgr->shadow_step = now;
      return;
   }
   svsim_snapshot_shadows_slow(mgr, now);
}

static const svsim_kernel_ops_t svsim_kernel_ops = {
   .publish         = svsim_kernel_publish,
   .publish_elem    = svsim_kernel_publish_elem,
   .request_delta   = svsim_kernel_request_delta,
   .iteration_limit = svsim_kernel_limit,
};

////////////////////////////////////////////////////////////////////////////////
// Bit sets

static void bits_init(svsim_bits_t *b, uint32_t nbits)
{
   b->nw = (nbits + 63) / 64;
   const uint32_t ns = (b->nw + 63) / 64;
   const size_t wbytes = (size_t)MAX(b->nw, 1) * sizeof(uint64_t);
   b->raw = xcalloc(SVSIM_L0_HDR_OFF + wbytes + 63);
   uint8_t *aligned = (uint8_t *)ALIGN_UP((uintptr_t)b->raw, 64);
   b->hdr = (svsim_l0_hdr_t *)aligned;
   b->w   = (uint64_t *)(aligned + SVSIM_L0_HDR_OFF);
   b->s   = xcalloc_array(MAX(ns, 1), sizeof(uint64_t));
   b->hdr->s         = b->s;
   b->hdr->lo        = b->nw;
   b->hdr->mark_slow = 0;
}

static void bits_free(svsim_bits_t *b)
{
   free(b->raw);
   free(b->s);
   b->raw = NULL;
   b->hdr = NULL;
   b->w   = NULL;
   b->s   = NULL;
}

static inline void svsim_update_mark_slow(rt_svsim_mgr_t *mgr)
{
   const uint8_t slow = mgr->in_reset || mgr->mark_hold || mgr->in_probe
      || (mgr->mt != NULL);
   mgr->mark_slow = slow;
   if (mgr->l0.hdr != NULL)
      mgr->l0.hdr->mark_slow = slow;
}

static inline void bits_set(svsim_bits_t *b, uint32_t i)
{
   const uint32_t w = i >> 6;
   b->w[w] |= UINT64_C(1) << (i & 63);
   b->s[w >> 6] |= UINT64_C(1) << (w & 63);
   if (w < b->hdr->lo)
      b->hdr->lo = w;
}

static inline bool bits_test(const svsim_bits_t *b, uint32_t i)
{
   return !!(b->w[i >> 6] & (UINT64_C(1) << (i & 63)));
}

static inline void bits_clear(svsim_bits_t *b, uint32_t i)
{
   const uint32_t w = i >> 6;
   b->w[w] &= ~(UINT64_C(1) << (i & 63));
   if (b->w[w] == 0)
      b->s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
}

// First non-zero word at or after b->hdr->lo, or b->nw; moves lo up to it
static inline uint32_t bits_first_word(svsim_bits_t *b)
{
   const uint32_t lo = b->hdr->lo;
   uint32_t sw = lo >> 6;
   const uint32_t ns = (b->nw + 63) / 64;
   if (sw >= ns)
      return (b->hdr->lo = b->nw);
   uint64_t s = b->s[sw] & (~UINT64_C(0) << (lo & 63));
   while (s == 0) {
      if (++sw >= ns)
         return (b->hdr->lo = b->nw);
      s = b->s[sw];
   }
   return (b->hdr->lo = sw * 64 + __builtin_ctzll(s));
}

static inline bool bits_empty(svsim_bits_t *b)
{
   return bits_first_word(b) >= b->nw;
}

// Summary bits of words [lo, hi] after the words changed in place
static inline void bits_resummarise(svsim_bits_t *b, uint32_t lo, uint32_t hi)
{
   for (uint32_t w = lo; w <= hi; w++) {
      const uint64_t bit = UINT64_C(1) << (w & 63);
      if (b->w[w] != 0)
         b->s[w >> 6] |= bit;
      else
         b->s[w >> 6] &= ~bit;
   }
}

static inline uint64_t bits_take_word(svsim_bits_t *b, uint32_t w)
{
   const uint64_t bits = b->w[w];
   b->w[w] = 0;
   b->s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
   return bits;
}

static inline void bits_put_word(svsim_bits_t *b, uint32_t w, uint64_t bits)
{
   if (bits == 0)
      return;
   b->w[w] |= bits;
   b->s[w >> 6] |= UINT64_C(1) << (w & 63);
   if (w < b->hdr->lo)
      b->hdr->lo = w;
}

////////////////////////////////////////////////////////////////////////////////
// Tracing (NVC_SVSIM_TRACE=1)

static int svsim_trace_on = -1;

static bool svsim_tracing(void)
{
   if (unlikely(svsim_trace_on < 0)) {
      const char *env = getenv("NVC_SVSIM_TRACE");
      svsim_trace_on = env != NULL && *env != '\0' && *env != '0';
   }
   return svsim_trace_on;
}

static void svsim_trace_net(rt_svsim_mgr_t *mgr, const char *what, uint32_t g);

////////////////////////////////////////////////////////////////////////////////
// Values

static inline uint64_t *net_a(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->nets[g].nelems == 1);
   return mgr->arena + mgr->hot[g].a_off;
}

// A 2-state net (SVSIM_NET_TWO_STATE) has no unknown words in the arena:
// its B and B' read as the shared zero words, which are read-only (a
// store to them is a bug)
static inline bool net_two_state(rt_svsim_mgr_t *mgr, uint32_t g)
{
   return !!(mgr->hot[g].flags & SVSIM_NET_TWO_STATE);
}

static inline uint64_t *net_b(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->nets[g].nelems == 1);
   if (net_two_state(mgr, g))
      return mgr->zero_b;
   return mgr->arena + mgr->arena_words + mgr->hot[g].a_off;
}

static inline uint64_t *net_next_a(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->nets[g].nelems == 1);
   assert(mgr->hot[g].next_off != UINT32_MAX);
   return mgr->arena + mgr->next_words + mgr->hot[g].next_off;
}

static inline uint64_t *net_next_b(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->nets[g].nelems == 1);
   if (net_two_state(mgr, g))
      return mgr->zero_b;
   assert(mgr->hot[g].next_off != UINT32_MAX);
   return mgr->arena + mgr->next_words + mgr->ff_words
      + mgr->hot[g].next_off;
}

static inline uint32_t svsim_packed_esz(uint32_t width, uint32_t nwords)
{
   if (width <= 8)
      return 1;
   else if (width <= 16)
      return 2;
   else if (width <= 32)
      return 4;
   else if (width <= 64)
      return 8;
   else
      return nwords * 8;
}

static inline const svsim_mem_t *net_mem(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->nets[g].nelems > 1);
   return &(mgr->mems[mgr->hot[g].a_off]);
}

static inline uint8_t *mem_a(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   return mgr->mem_arena + net_mem(mgr, g)->off;
}

static inline uint8_t *mem_b(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(!net_two_state(mgr, g));
   const svsim_mem_t *m = net_mem(mgr, g);
   return mgr->mem_arena + m->off + m->plane_bytes;
}

static inline uint8_t *mem_next_a(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->hot[g].flags & SVSIM_NET_FFW);
   const svsim_mem_t *m = net_mem(mgr, g);
   const size_t nplanes = net_two_state(mgr, g) ? 1u : 2u;
   return mgr->mem_arena + m->off + nplanes * m->plane_bytes;
}

static inline uint8_t *mem_next_b(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert((mgr->hot[g].flags & SVSIM_NET_FFW) && !net_two_state(mgr, g));
   const svsim_mem_t *m = net_mem(mgr, g);
   return mgr->mem_arena + m->off + 3 * m->plane_bytes;
}

static inline uint64_t mem_plane_read_elem(const uint8_t *plane, uint32_t esz,
                                           uint32_t e, uint32_t w)
{
   uint64_t v = 0;
   if (esz <= 8)
      memcpy(&v, plane + (size_t)e * esz, esz);
   else
      memcpy(&v, plane + (size_t)e * esz + (size_t)w * 8, 8);
   return v;
}

static inline void mem_plane_write_elem(uint8_t *plane, uint32_t esz,
                                        uint32_t e, uint32_t w, uint64_t val)
{
   if (esz <= 8)
      memcpy(plane + (size_t)e * esz, &val, esz);
   else
      memcpy(plane + (size_t)e * esz + (size_t)w * 8, &val, 8);
}

static inline uint64_t mem_plane_read64(const uint8_t *plane, size_t word)
{
   uint64_t v;
   memcpy(&v, plane + word * 8, 8);
   return v;
}

static inline void mem_plane_write64(uint8_t *plane, size_t word, uint64_t val)
{
   memcpy(plane + word * 8, &val, 8);
}

// A net an FF cone writes changed outside a commit (an external write, a
// forced value): its next values follow, so that a commit does not write
// back the value it had before
static inline void svsim_sync_next(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (!(h->flags & SVSIM_NET_FFW))
      return;
   if (unlikely(h->flags & SVSIM_NET_MEM)) {
      const size_t bytes = net_mem(mgr, g)->plane_bytes;
      memcpy(mem_next_a(mgr, g), mem_a(mgr, g), bytes);
      if (!(h->flags & SVSIM_NET_TWO_STATE))
         memcpy(mem_next_b(mgr, g), mem_b(mgr, g), bytes);
      return;
   }
   const size_t bytes = (size_t)h->nwords * sizeof(uint64_t);
   memcpy(net_next_a(mgr, g), net_a(mgr, g), bytes);
   if (!(h->flags & SVSIM_NET_TWO_STATE))
      memcpy(net_next_b(mgr, g), net_b(mgr, g), bytes);
}

static inline uint64_t top_mask(uint32_t width)
{
   const uint32_t r = width & 63;
   return r == 0 ? ~UINT64_C(0) : (UINT64_C(1) << r) - 1;
}

// Bits [lo, lo + count) of a packed plane of nw words, count <= 64
static inline uint64_t svsim_get_bits(const uint64_t *src, uint32_t nw,
                                      uint32_t lo, uint32_t count)
{
   const uint32_t w = lo / 64, sh = lo & 63;
   uint64_t v = src[w] >> sh;
   if (sh != 0 && sh + count > 64 && w + 1 < nw)
      v |= src[w + 1] << (64 - sh);
   return count == 64 ? v : v & ((UINT64_C(1) << count) - 1);
}

static bool svsim_store_words(uint64_t *dst_a, uint64_t *dst_b,
                              const uint64_t *src_a, const uint64_t *src_b,
                              uint32_t nwords, uint32_t width, bool two_state)
{
   const uint64_t tm = top_mask(width);
   bool changed = false;
   for (uint32_t i = 0; i < nwords; i++) {
      const uint64_t msk = (i == nwords - 1) ? tm : ~UINT64_C(0);
      uint64_t a = src_a[i] & msk;
      uint64_t b = src_b != NULL ? (src_b[i] & msk) : 0;
      if (two_state) {
         a &= ~b;   // Unknown bits read as 0
         b = 0;
      }
      if (dst_a[i] != a || dst_b[i] != b) {
         dst_a[i] = a;
         if (!two_state)
            dst_b[i] = b;   // dst_b is the shared zero words otherwise
         changed = true;
      }
   }
   return changed;
}


static inline uint8_t net_bit(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t bit)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t w = bit >> 6, sh = bit & 63u;
   if (unlikely(h->flags & SVSIM_NET_MEM)) {
      const uint32_t esz = net_mem(mgr, g)->esz;
      const uint64_t a = (mem_plane_read_elem(mem_a(mgr, g), esz, 0, w) >> sh) & 1u;
      const uint64_t b = (h->flags & SVSIM_NET_TWO_STATE)
         ? 0 : ((mem_plane_read_elem(mem_b(mgr, g), esz, 0, w) >> sh) & 1u);
      return (uint8_t)((b << 1) | a);
   }
   const uint64_t a = (net_a(mgr, g)[w] >> sh) & 1u;
   const uint64_t b = (h->flags & SVSIM_NET_TWO_STATE)
      ? 0 : ((net_b(mgr, g)[w] >> sh) & 1u);
   return (uint8_t)((b << 1) | a);
}

static inline uint8_t net_bit0(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(h->flags & SVSIM_NET_MEM)) {
      const uint32_t esz = net_mem(mgr, g)->esz;
      const uint64_t a = mem_plane_read_elem(mem_a(mgr, g), esz, 0, 0) & 1;
      const uint64_t b = (h->flags & SVSIM_NET_TWO_STATE)
         ? 0 : (mem_plane_read_elem(mem_b(mgr, g), esz, 0, 0) & 1);
      return (uint8_t)((b << 1) | a);
   }
   const uint64_t a = net_a(mgr, g)[0] & 1;
   const uint64_t b = net_b(mgr, g)[0] & 1;
   return (uint8_t)((b << 1) | a);
}

// IEEE 1800-2017 table 9-2: 0->1, 0->x/z and x/z->1 are positive edges,
// mirrored for negative edges (values as b << 1 | a: 0, 1, z = 2, x = 3)
static inline bool svsim_is_posedge(uint8_t old_v, uint8_t new_v)
{
   return (old_v == 0 && new_v != 0) || (old_v >= 2 && new_v == 1);
}

static inline bool svsim_is_negedge(uint8_t old_v, uint8_t new_v)
{
   return (old_v == 1 && new_v != 1) || (old_v >= 2 && new_v == 0);
}

////////////////////////////////////////////////////////////////////////////////
// Armed flip-flops

static inline __attribute__((always_inline)) void
svsim_arm(rt_svsim_mgr_t *mgr, uint32_t k)
{
   if (likely(mgr->eg_armed != NULL)) {
      // With no branch on the armed state: marks arm flip-flops already
      // armed in no order the predictor can learn.  Only the first arm
      // counts and sets the group bits (an armed flip-flop that never
      // samples has neither: svsim_arm_all)
      const uint32_t first = mgr->ff_armed[k] ^ 1u;
      const uint64_t fm = UINT64_C(0) - first;
      mgr->ff_armed[k] = 1;
      const svsim_ffstate_t *fs = &(mgr->ff[k]);
      mgr->groups[fs->group[0]].narmed += first;
      const uint32_t b0 = mgr->ff_eg_bit[2 * k];
      mgr->eg_armed[b0 >> 6] |= (UINT64_C(1) << (b0 & 63)) & fm;
      const uint32_t g1 = fs->group[1];
      if (likely((int32_t)g1 >= 0)) {
         mgr->groups[g1].narmed += first;
         const uint32_t b1 = mgr->ff_eg_bit[2 * k + 1];
         mgr->eg_armed[b1 >> 6] |= (UINT64_C(1) << (b1 & 63)) & fm;
      }
      else if (unlikely(g1 != SVSIM_NONE)) {
         const uint32_t ei = g1 & ~SVSIM_EG_EXTRA;
         for (uint32_t p = mgr->ff_extra_lo[ei];
              p < mgr->ff_extra_lo[ei + 1]; p++) {
            const svsim_ff_extra_eg_t *ex = &(mgr->ff_extra_eg[p]);
            mgr->groups[ex->group].narmed += first;
            mgr->eg_armed[ex->bit >> 6] |=
               (UINT64_C(1) << (ex->bit & 63)) & fm;
         }
      }
      return;
   }
   if (mgr->ff_armed[k])
      return;
   mgr->ff_armed[k] = 1;
   const svsim_ffstate_t *fs = &(mgr->ff[k]);
   mgr->groups[fs->group[0]].narmed++;
   const uint32_t g1 = fs->group[1];
   if (likely((int32_t)g1 >= 0))
      mgr->groups[g1].narmed++;
   else if (unlikely(g1 != SVSIM_NONE)) {
      const uint32_t ei = g1 & ~SVSIM_EG_EXTRA;
      for (uint32_t p = mgr->ff_extra_lo[ei];
           p < mgr->ff_extra_lo[ei + 1]; p++)
         mgr->groups[mgr->ff_extra_eg[p].group].narmed++;
   }
}

static inline __attribute__((always_inline)) void
svsim_disarm(rt_svsim_mgr_t *mgr, uint32_t k)
{
   const svsim_ffstate_t *fs = &(mgr->ff[k]);
   if (!mgr->ff_armed[k] || fs->pinned || fs->nforced)
      return;
   mgr->ff_armed[k] = 0;
   mgr->groups[fs->group[0]].narmed--;
   if (likely(mgr->eg_armed != NULL)) {
      const uint32_t b0 = mgr->ff_eg_bit[2 * k];
      mgr->eg_armed[b0 >> 6] &= ~(UINT64_C(1) << (b0 & 63));
   }
   const uint32_t g1 = fs->group[1];
   if (likely((int32_t)g1 >= 0)) {
      mgr->groups[g1].narmed--;
      if (likely(mgr->eg_armed != NULL)) {
         const uint32_t b1 = mgr->ff_eg_bit[2 * k + 1];
         mgr->eg_armed[b1 >> 6] &= ~(UINT64_C(1) << (b1 & 63));
      }
   }
   else if (unlikely(g1 != SVSIM_NONE)) {
      const uint32_t ei = g1 & ~SVSIM_EG_EXTRA;
      for (uint32_t p = mgr->ff_extra_lo[ei];
           p < mgr->ff_extra_lo[ei + 1]; p++) {
         const svsim_ff_extra_eg_t *ex = &(mgr->ff_extra_eg[p]);
         mgr->groups[ex->group].narmed--;
         if (likely(mgr->eg_armed != NULL))
            mgr->eg_armed[ex->bit >> 6] &= ~(UINT64_C(1) << (ex->bit & 63));
      }
   }
}

static void svsim_arm_all(rt_svsim_mgr_t *mgr)
{
   for (uint32_t k = 0; k < mgr->nff; k++) {
      if (mgr->cone_dead != NULL && mgr->cone_dead[mgr->ncomb + k])
         mgr->ff_armed[k] = 1;   // Never samples, never counted
      else
         svsim_arm(mgr, k);
   }
}

// A write from outside the cones (VPI put, deposit, $readmemh,
// hierarchical write, release) changed net g: the FF cones that write it
// run on their next edge, as they would assign it again
static void svsim_arm_writers(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (mgr->ffw_lo == NULL)
      return;
   for (uint32_t i = mgr->ffw_lo[g]; i < mgr->ffw_lo[g + 1]; i++)
      svsim_arm(mgr, mgr->ffw[i]);
}

static void svsim_edge_fwd_off(rt_svsim_mgr_t *mgr);
static void svsim_build_edge_fwd(rt_svsim_mgr_t *mgr);
static void svsim_dclk_off(rt_svsim_mgr_t *mgr);
static void svsim_build_dclk(rt_svsim_mgr_t *mgr);
static void svsim_build_armed_bits(rt_svsim_mgr_t *mgr);
static void svsim_build_luts(rt_svsim_mgr_t *mgr);
static void svsim_build_ffluts(rt_svsim_mgr_t *mgr);
static void svsim_build_val1(rt_svsim_mgr_t *mgr);
static void svsim_sync_val1_all(rt_svsim_mgr_t *mgr);

// Net g is forced or released: every combinational cone that writes it
// (LATENCY0: only continuous assignments) runs again
static void svsim_wake_comb_writers(rt_svsim_mgr_t *mgr, uint32_t g,
                                    bool latency0)
{
   for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
      const uint32_t w = mgr->cw[i];
      if (!latency0 || svsim_cone_latency(mgr->disp[w].kind) == 0) {
         if (unlikely(mgr->dclk_active && mgr->dclk_cone[w]))
            svsim_dclk_off(mgr);
         if (unlikely(mgr->edge_fwd && (mgr->disp[w].flags & SVSIM_CF_COPY)))
            svsim_edge_fwd_off(mgr);
         bits_set(&(mgr->l0), w);
      }
   }
}

// Net g is forced: the flip-flops that read or write it sample on every
// edge while it is (count: g has just become forced), and at the next one
static void svsim_pin_net(rt_svsim_mgr_t *mgr, uint32_t g, bool count)
{
   if (mgr->ffw_lo == NULL)
      return;
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++) {
      svsim_arm(mgr, mgr->fan[i]);
      svsim_ffstate_t *fs = &(mgr->ff[mgr->fan[i]]);
      if (count && fs->nforced < UINT8_MAX)
         fs->nforced++;
   }
   for (uint32_t i = mgr->ffw_lo[g]; i < mgr->ffw_lo[g + 1]; i++) {
      svsim_arm(mgr, mgr->ffw[i]);
      svsim_ffstate_t *fs = &(mgr->ff[mgr->ffw[i]]);
      if (count && fs->nforced < UINT8_MAX)
         fs->nforced++;
   }
}

// Net g is no longer forced (a saturated count stays)
static void svsim_unpin_net(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (mgr->ffw_lo == NULL)
      return;
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++) {
      svsim_ffstate_t *fs = &(mgr->ff[mgr->fan[i]]);
      if (fs->nforced > 0 && fs->nforced < UINT8_MAX)
         fs->nforced--;
   }
   for (uint32_t i = mgr->ffw_lo[g]; i < mgr->ffw_lo[g + 1]; i++) {
      svsim_ffstate_t *fs = &(mgr->ff[mgr->ffw[i]]);
      if (fs->nforced > 0 && fs->nforced < UINT8_MAX)
         fs->nforced--;
   }
}

////////////////////////////////////////////////////////////////////////////////
// Marks

static void svsim_trigger(rt_svsim_mgr_t *mgr, uint32_t group)
{
   svsim_egroup_t *eg = &(mgr->groups[group]);
   if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL)) {
      svsim_mt_tile_t *tile = svsim_tls_tile;
      const uint32_t target = tile->serial + (tile->cur_ff != SVSIM_NONE);
      if (eg->serial == target)
         return;
      eg->serial = target;
      if (tile->cur_ff != SVSIM_NONE)
         APUSH(*tile->trig_next, group);
      else
         APUSH(*tile->trig_cur, group);
      return;
   }
   const uint32_t target = mgr->serial + (mgr->phase == PHASE_PROC);
   if (eg->serial == target)
      return;
   eg->serial = target;
   if (mgr->phase == PHASE_PROC)
      APUSH(*mgr->trig_next, group);
   else
      APUSH(*mgr->trig_cur, group);
}

// Bit 0 of the kernel signal of net g, its current or its last value
// (b << 1 | a)
static uint8_t svsim_sig_bit(const rt_svsim_mgr_t *mgr, uint32_t g,
                             uint32_t bit, bool last)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const rt_signal_t *sig = n->sig;
   const uint8_t *data = sig->shared.data + (last ? sig->shared.size : 0);
   const uint32_t msb_off = n->sig_off + mgr->hot[g].width - 1 - bit;
   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63) / 64;
      const uint64_t *src_a = (const uint64_t *)data;
      const uint32_t sbit = sig_w - 1 - msb_off;
      const uint64_t a = (src_a[sbit / 64] >> (sbit & 63)) & 1;
      const uint64_t b = (sig->shared.flags & SIG_F_PACKED4)
         ? (src_a[sig_nw + sbit / 64] >> (sbit & 63)) & 1 : 0;
      return (uint8_t)((b << 1) | a);
   }

   static const uint8_t std_map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   const uint8_t v = data[msb_off];
   if (sig->shared.flags & SIG_F_STD_LOGIC)
      return v < 9 ? std_map[v] : 3;
   return v & 3;
}

static inline uint8_t svsim_sig_bit0(const rt_svsim_mgr_t *mgr, uint32_t g,
                                     bool last)
{
   return svsim_sig_bit(mgr, g, 0, last);
}

// The value whose changes are edges: an input that svsim holds as 2-state
// (--2state) has edges from and to x and z in its kernel signal
static inline uint8_t svsim_edge_bit(rt_svsim_mgr_t *mgr, uint32_t g,
                                     uint32_t bit)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely((h->flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM))
                == SVSIM_NET_TWO_STATE
                && !h->written
                && !(h->slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP)))) {
      if (mgr->nets[g].sig != NULL)
         return svsim_sig_bit(mgr, g, bit, false);
   }
   return net_bit(mgr, g, bit);
}

static inline uint8_t svsim_edge_bit0(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely((h->flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM))
                == SVSIM_NET_TWO_STATE
                && !h->written
                && !(h->slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP)))) {
      if (mgr->nets[g].sig != NULL)
         return svsim_sig_bit0(mgr, g, false);
   }
   return net_bit0(mgr, g);
}

static inline void svsim_sync_last_clk(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_hotrec_t *h = &(mgr->hot[g]);
   h->last_clk = svsim_edge_bit0(mgr, g);
   if (unlikely(h->width > 1 && (h->flags & SVSIM_NET_EDGES))) {
      for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
         const uint32_t ent = mgr->net_groups[i];
         if (SVSIM_NG_EDGE(ent) == SVSIM_EDGE_ANY)
            continue;
         svsim_egroup_t *eg = &(mgr->groups[SVSIM_NG_GROUP(ent)]);
         eg->last_clk = svsim_edge_bit(mgr, g, eg->bit);
      }
   }
}

static void svsim_edge_test(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_hotrec_t *h = &(mgr->hot[g]);
   const bool suppress = mgr->in_reset
      || (unlikely(mgr->t0_pending) && mgr->phase == PHASE_AFTER
          && !h->written
          && !(h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_SVSRC))
          && mgr->nets[g].sig != NULL && mgr->model != NULL
          && !rt_model_has_init_event(mgr->model, mgr->nets[g].sig));

   if (unlikely(h->width > 1)) {
      h->last_clk = svsim_edge_bit0(mgr, g);
      for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
         const uint32_t ent = mgr->net_groups[i];
         const uint32_t group = SVSIM_NG_GROUP(ent);
         const uint32_t ek = SVSIM_NG_EDGE(ent);
         if (ek == SVSIM_EDGE_ANY) {
            if (!suppress)
               svsim_trigger(mgr, group);
            continue;
         }
         svsim_egroup_t *eg = &(mgr->groups[group]);
         const uint8_t old_v = eg->last_clk;
         const uint8_t new_v = svsim_edge_bit(mgr, g, eg->bit);
         eg->last_clk = new_v;
         if (suppress)
            continue;
         if (ek == SVSIM_EDGE_POS ? svsim_is_posedge(old_v, new_v)
                                  : svsim_is_negedge(old_v, new_v))
            svsim_trigger(mgr, group);
      }
      return;
   }

   const uint8_t old_v = h->last_clk;
   const uint8_t new_v = svsim_edge_bit0(mgr, g);
   h->last_clk = new_v;

   if (suppress)
      return;

   // A whole-net change of a wider net is an event for SVSIM_EDGE_ANY
   // even when bit 0 is unchanged
   const bool pos = svsim_is_posedge(old_v, new_v);
   const bool neg = svsim_is_negedge(old_v, new_v);

   for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
      const uint32_t ent = mgr->net_groups[i];
      const uint32_t group = SVSIM_NG_GROUP(ent);
      switch (SVSIM_NG_EDGE(ent)) {
      case SVSIM_EDGE_POS:
         if (pos)
            svsim_trigger(mgr, group);
         break;
      case SVSIM_EDGE_NEG:
         if (neg)
            svsim_trigger(mgr, group);
         break;
      default:
         svsim_trigger(mgr, group);
         break;
      }
   }
}

static void svsim_publish_now(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (unlikely(svsim_tracing()))
      svsim_trace_net(mgr, "publish", g);
   (*mgr->ops->publish)(mgr->ops_arg, mgr, g);
}

static void svsim_read_signal(rt_svsim_mgr_t *mgr, uint32_t g,
                              uint64_t *a, uint64_t *b);

static bool svsim_mem_store_unpacked(rt_svsim_mgr_t *mgr, uint32_t g,
                                     uint32_t e_lo, uint32_t e_hi,
                                     const uint64_t *src_a,
                                     const uint64_t *src_b)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const svsim_mem_t *m = net_mem(mgr, g);
   const uint32_t nw = h->nwords, esz = m->esz;
   const uint32_t cnt = e_hi - e_lo;
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   const uint64_t tm = top_mask(h->width);
   uint8_t *ma = mem_a(mgr, g);
   uint8_t *mb = two_state ? NULL : mem_b(mgr, g);
   bool changed = false;

   switch (esz) {
   case 1:
      {
         uint8_t *pa = ma + e_lo;
         if (two_state) {
            for (uint32_t e = 0; e < cnt; e++) {
               uint64_t a = src_a[e] & tm;
               if (src_b != NULL)
                  a &= ~(src_b[e] & tm);
               const uint8_t av = (uint8_t)a;
               if (pa[e] != av) {
                  pa[e] = av;
                  changed = true;
               }
            }
         }
         else {
            uint8_t *pb = mb + e_lo;
            for (uint32_t e = 0; e < cnt; e++) {
               const uint8_t av = (uint8_t)(src_a[e] & tm);
               const uint8_t bv = src_b != NULL ? (uint8_t)(src_b[e] & tm) : 0;
               if (pa[e] != av || pb[e] != bv) {
                  pa[e] = av;
                  pb[e] = bv;
                  changed = true;
               }
            }
         }
      }
      return changed;

   case 2:
      {
         uint8_t *pa = ma + (size_t)e_lo * 2;
         if (two_state) {
            for (uint32_t e = 0; e < cnt; e++) {
               uint64_t a = src_a[e] & tm;
               if (src_b != NULL)
                  a &= ~(src_b[e] & tm);
               const uint16_t av = (uint16_t)a;
               uint16_t oa;
               memcpy(&oa, pa + (size_t)e * 2, 2);
               if (oa != av) {
                  memcpy(pa + (size_t)e * 2, &av, 2);
                  changed = true;
               }
            }
         }
         else {
            uint8_t *pb = mb + (size_t)e_lo * 2;
            for (uint32_t e = 0; e < cnt; e++) {
               const uint16_t av = (uint16_t)(src_a[e] & tm);
               const uint16_t bv = src_b != NULL ? (uint16_t)(src_b[e] & tm) : 0;
               uint16_t oa, ob;
               memcpy(&oa, pa + (size_t)e * 2, 2);
               memcpy(&ob, pb + (size_t)e * 2, 2);
               if (oa != av || ob != bv) {
                  memcpy(pa + (size_t)e * 2, &av, 2);
                  memcpy(pb + (size_t)e * 2, &bv, 2);
                  changed = true;
               }
            }
         }
      }
      return changed;

   case 4:
      {
         uint8_t *pa = ma + (size_t)e_lo * 4;
         if (two_state) {
            for (uint32_t e = 0; e < cnt; e++) {
               uint64_t a = src_a[e] & tm;
               if (src_b != NULL)
                  a &= ~(src_b[e] & tm);
               const uint32_t av = (uint32_t)a;
               uint32_t oa;
               memcpy(&oa, pa + (size_t)e * 4, 4);
               if (oa != av) {
                  memcpy(pa + (size_t)e * 4, &av, 4);
                  changed = true;
               }
            }
         }
         else {
            uint8_t *pb = mb + (size_t)e_lo * 4;
            for (uint32_t e = 0; e < cnt; e++) {
               const uint32_t av = (uint32_t)(src_a[e] & tm);
               const uint32_t bv = src_b != NULL ? (uint32_t)(src_b[e] & tm) : 0;
               uint32_t oa, ob;
               memcpy(&oa, pa + (size_t)e * 4, 4);
               memcpy(&ob, pb + (size_t)e * 4, 4);
               if (oa != av || ob != bv) {
                  memcpy(pa + (size_t)e * 4, &av, 4);
                  memcpy(pb + (size_t)e * 4, &bv, 4);
                  changed = true;
               }
            }
         }
      }
      return changed;

   case 8:
      {
         uint8_t *pa = ma + (size_t)e_lo * 8;
         if (two_state) {
            for (uint32_t e = 0; e < cnt; e++) {
               uint64_t av = src_a[e] & tm;
               if (src_b != NULL)
                  av &= ~(src_b[e] & tm);
               uint64_t oa;
               memcpy(&oa, pa + (size_t)e * 8, 8);
               if (oa != av) {
                  memcpy(pa + (size_t)e * 8, &av, 8);
                  changed = true;
               }
            }
         }
         else {
            uint8_t *pb = mb + (size_t)e_lo * 8;
            for (uint32_t e = 0; e < cnt; e++) {
               const uint64_t av = src_a[e] & tm;
               const uint64_t bv = src_b != NULL ? (src_b[e] & tm) : 0;
               uint64_t oa, ob;
               memcpy(&oa, pa + (size_t)e * 8, 8);
               memcpy(&ob, pb + (size_t)e * 8, 8);
               if (oa != av || ob != bv) {
                  memcpy(pa + (size_t)e * 8, &av, 8);
                  memcpy(pb + (size_t)e * 8, &bv, 8);
                  changed = true;
               }
            }
         }
      }
      return changed;

   default:
      {
         uint8_t *pa = ma + (size_t)e_lo * esz;
         uint8_t *pb = two_state ? NULL : mb + (size_t)e_lo * esz;
         for (uint32_t e = 0; e < cnt; e++) {
            uint8_t *ea = pa + (size_t)e * esz;
            uint8_t *eb = two_state ? NULL : pb + (size_t)e * esz;
            for (uint32_t w = 0; w < nw; w++) {
               const uint64_t msk = (w == nw - 1) ? tm : ~UINT64_C(0);
               uint64_t a = src_a[(size_t)e * nw + w] & msk;
               uint64_t b = src_b != NULL ? (src_b[(size_t)e * nw + w] & msk) : 0;
               if (two_state) {
                  a &= ~b;
                  uint64_t oa;
                  memcpy(&oa, ea + (size_t)w * 8, 8);
                  if (oa != a) {
                     memcpy(ea + (size_t)w * 8, &a, 8);
                     changed = true;
                  }
               }
               else {
                  uint64_t oa, ob;
                  memcpy(&oa, ea + (size_t)w * 8, 8);
                  memcpy(&ob, eb + (size_t)w * 8, 8);
                  if (oa != a || ob != b) {
                     memcpy(ea + (size_t)w * 8, &a, 8);
                     memcpy(eb + (size_t)w * 8, &b, 8);
                     changed = true;
                  }
               }
            }
         }
      }
      return changed;
   }
}

static void svsim_forward(rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_slink_push_down(rt_svsim_mgr_t *mgr, uint32_t g,
                                  bool from_ingress, bool force_mark);
static void svsim_slink_push_up(rt_svsim_mgr_t *mgr, uint32_t g);
static inline void svsim_mark_words_range(rt_svsim_mgr_t *mgr,
                                          uint32_t fw_lo, uint32_t fw_hi);
static inline void svsim_mark_words(rt_svsim_mgr_t *mgr,
                                    const svsim_hotrec_t *h);
static void svsim_sens_note(rt_svsim_mgr_t *mgr, uint32_t g,
                            const uint64_t *a, const uint64_t *b);
static inline bool svsim_has_sens(rt_svsim_mgr_t *mgr, uint32_t g);

static inline void svsim_slink_unprime(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const uint32_t p = mgr->hot[g].slink_dn_par;
   if (p != SVSIM_NONE)
      mgr->slink_dn_par[p].primed = 0;
}

static inline void svsim_slink_unprime_all(rt_svsim_mgr_t *mgr)
{
   for (uint32_t p = 0; p < mgr->nslink_dn_par; p++)
      mgr->slink_dn_par[p].primed = 0;
}

static inline void svsim_sync_val1_net(rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_flush_val1_to_arena(rt_svsim_mgr_t *mgr);
static void svsim_luts_drop_fast(rt_svsim_mgr_t *mgr, bool drop_inline);

static void svsim_vhold_mark(rt_svsim_mgr_t *mgr, uint32_t g);

__attribute__((noinline))
static void svsim_forced_store(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // A net that is or was forced: the kernel signal holds the forced bits
   // (a deposit does not change them) and the svsim net takes its value
   // back from it.  A writer that svsim_vhold_chunk runs has its value
   // noted first.
   if (unlikely(mgr->vhold_run != SVSIM_NONE))
      svsim_vhold_mark(mgr, g);

   svsim_publish_now(mgr, g);
   svsim_slink_unprime(mgr, g);

   const svsim_net_t *n = &(mgr->nets[g]);
   svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t words = h->nwords * n->nelems;
   uint64_t buf[8], *a = buf, *b = buf + 4, *heap = NULL;
   if (words > 4) {
      heap = xmalloc_array(words * 2, sizeof(uint64_t));
      a = heap;
      b = heap + words;
   }
   svsim_read_signal(mgr, g, a, b);
   if (n->nelems > 1)
      svsim_mem_store_unpacked(mgr, g, 0, n->nelems, a, b);
   else {
      const bool two_state = net_two_state(mgr, g);
      for (uint32_t w = 0; w < words; w++) {
         net_a(mgr, g)[w] = two_state ? a[w] & ~b[w] : a[w];
         if (!two_state)
            net_b(mgr, g)[w] = b[w];
      }
      if (h->aux & SVSIM_HAUX_VAL1_WATCH)
         svsim_sync_val1_net(mgr, g);
   }
   svsim_sync_next(mgr, g);
   free(heap);

   // Keep overlapping slice-linked forced nets on the same signal coherent
   if (n->sig != NULL && n->nelems == 1
       && (mgr->slink_dn != NULL || mgr->slink_up != NULL)) {
      const int32_t g_lo = n->sig_off;
      const int32_t g_hi = n->sig_off + (int32_t)h->width;
      FOR_SIG_NETS(mgr, n->sig, o) {
         if (o == g)
            continue;
         const svsim_net_t *on = &(mgr->nets[o]);
         svsim_hotrec_t *oh = &(mgr->hot[o]);
         if (on->nelems != 1 || !(oh->flags & SVSIM_NET_SLINK)
             || !(oh->flags & SVSIM_NET_FORCED))
            continue;
         const int32_t o_lo = on->sig_off;
         const int32_t o_hi = on->sig_off + (int32_t)oh->width;
         if (o_hi <= g_lo || g_hi <= o_lo)
            continue;

         uint64_t obuf[8], *oa = obuf, *ob = obuf + 4, *oheap = NULL;
         if (oh->nwords > 4) {
            oheap = xmalloc_array(oh->nwords * 2, sizeof(uint64_t));
            oa = oheap;
            ob = oheap + oh->nwords;
         }
         svsim_read_signal(mgr, o, oa, ob);
         const bool two_o = !!(oh->flags & SVSIM_NET_TWO_STATE);
         if (unlikely(svsim_has_sens(mgr, o)) && !mgr->in_reset)
            svsim_sens_note(mgr, o, oa, two_o ? NULL : ob);
         const bool ochanged = svsim_store_words(
            net_a(mgr, o), net_b(mgr, o), oa, ob, oh->nwords, oh->width, two_o);
         free(oheap);
         if (ochanged) {
            if (oh->aux & SVSIM_HAUX_VAL1_WATCH)
               svsim_sync_val1_net(mgr, o);
            svsim_slink_unprime(mgr, o);
            svsim_sync_next(mgr, o);
            if (unlikely(mgr->in_reset)) {
               for (uint32_t i = on->fan_lo; i < oh->fan_hi; i++) {
                  const uint32_t id = mgr->fan[i] & ~SVSIM_FAN_PROC;
                  if ((oh->flags & SVSIM_NET_INITEV)
                      || !(mgr->disp[id].flags & SVSIM_CF_ARM_WAIT))
                     bits_set(&(mgr->l0), id);
               }
            }
            else {
               svsim_mark_words(mgr, oh);
               for (uint32_t i = oh->fan_hi; i < oh->ff_hi; i++)
                  svsim_arm(mgr, mgr->fan[i]);
            }
            if (oh->flags & SVSIM_NET_EDGES)
               svsim_edge_test(mgr, o);
            if (oh->flags & SVSIM_NET_FWD)
               svsim_forward(mgr, o);
            if (unlikely(oh->flags & SVSIM_NET_CC_IN))
               svsim_mark_ccone_in(mgr, o);
         }
      }
   }
}

__attribute__((noinline))
static void svsim_mark_slow_ex(rt_svsim_mgr_t *mgr, uint32_t g,
                               bool from_ingress, bool force_mark)
{
   svsim_hotrec_t *h = &(mgr->hot[g]);

   if (h->flags & SVSIM_NET_FORCED) {
      // The edges are those of the value it takes back
      svsim_forced_store(mgr, g);
      if (h->flags & SVSIM_NET_EDGES)
         svsim_edge_test(mgr, g);
      if (h->flags & SVSIM_NET_FWD)
         svsim_forward(mgr, g);
      if (unlikely(h->flags & SVSIM_NET_CC_IN)) {
         if (mgr->nccones > 0)
            svsim_mark_ccone_in(mgr, g);
         if (unlikely(h->aux & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC
                                | SVSIM_HAUX_REPLAY_IN | SVSIM_HAUX_TCHECK)))
            svsim_mark_stage_net(mgr, g, h, h->aux);
      }
      return;
   }

   if (h->flags & SVSIM_NET_EDGES)
      svsim_edge_test(mgr, g);

   if ((h->flags & (SVSIM_NET_PUB | SVSIM_NET_GLITCH)) && !from_ingress) {
      if (!h->written
          && !(h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN)))
         ;   // Kernel ingress
      else if (h->flags & SVSIM_NET_GLITCH)
         svsim_publish_now(mgr, g);   // Every store is an event
      else if ((h->flags & SVSIM_NET_QUEUED) == 0) {
         h->flags |= SVSIM_NET_QUEUED;
         APUSH(mgr->pubq, g);
      }
   }

   if (h->flags & SVSIM_NET_SLINK) {
      // A slink child that drives nothing itself (a clock bit fanned out to
      // many instances) needs no look at the slink tables
      const uint8_t out = h->slink_out;
      if (out & SVSIM_SLINK_OUT_DN)
         svsim_slink_push_down(mgr, g, from_ingress, force_mark);
      if (out & SVSIM_SLINK_OUT_UP)
         svsim_slink_push_up(mgr, g);
   }

   if (h->flags & SVSIM_NET_FWD)
      svsim_forward(mgr, g);

   if (unlikely(h->flags & SVSIM_NET_CC_IN)) {
      if (mgr->nccones > 0)
         svsim_mark_ccone_in(mgr, g);
      if (unlikely(h->aux & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC
                             | SVSIM_HAUX_REPLAY_IN | SVSIM_HAUX_TCHECK)))
         svsim_mark_stage_net(mgr, g, h, h->aux);
   }
}

// Whether net g has a bit that is 0 or 1 (for a two-state net: one that
// is 1), so that its value at time zero is an event (fire_init_events)
static bool svsim_net_t0_known(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   if (h->flags & SVSIM_NET_MEM)
      return true;   // A memory: any change, its elements are not tested
   const uint64_t *p = two_state ? net_a(mgr, g) : net_b(mgr, g);
   for (uint32_t w = 0; w < h->nwords; w++) {
      const uint64_t msk = (w == h->nwords - 1)
         ? top_mask(h->width) : ~UINT64_C(0);
      if ((two_state ? p[w] : ~p[w]) & msk)
         return true;
   }
   return false;
}

__attribute__((noinline))
static void svsim_mark_reset_ex(rt_svsim_mgr_t *mgr, uint32_t g,
                                bool from_ingress)
{
   // A change in the reset passes is an event when the simulation starts
   // only for a net with a time-zero event (one driven by a continuous
   // assignment, a port): an always @* block reading another net (a
   // variable an always_comb block wrote at time zero) does not run, nor
   // does one reading a net still x or z, which has not changed from its
   // initial value (fire_init_events)
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const bool initev = (h->flags & SVSIM_NET_INITEV)
      && svsim_net_t0_known(mgr, g);
   for (uint32_t i = mgr->nets[g].fan_lo; i < h->fan_hi; i++) {
      const uint32_t id = mgr->fan[i] & ~SVSIM_FAN_PROC;
      if (initev || !(mgr->disp[id].flags & SVSIM_CF_ARM_WAIT))
         bits_set(&(mgr->l0), id);
   }
   if (unlikely(h->flags & SVSIM_NET_SLOW))
      svsim_mark_slow_ex(mgr, g, from_ingress, false);
}

// The combinational readers of a net become dirty: one update per word
// of the bit set (the first word is the lowest)
static inline void svsim_mark_words_range(rt_svsim_mgr_t *mgr,
                                          uint32_t fw_lo, uint32_t fw_hi)
{
   svsim_bits_t *b = &(mgr->l0);
   const svsim_fanw_t *fw = mgr->fanw + fw_lo;
   const svsim_fanw_t *end = mgr->fanw + fw_hi;
   if (fw == end)
      return;
   if (fw->w < b->hdr->lo)
      b->hdr->lo = fw->w;
   for (; fw < end; fw++) {
      b->w[fw->w] |= fw->mask;
      b->s[fw->w >> 6] |= UINT64_C(1) << (fw->w & 63);
   }
}

static inline void svsim_mark_words(rt_svsim_mgr_t *mgr,
                                    const svsim_hotrec_t *h)
{
   svsim_mark_words_range(mgr, h->fw_lo, h->fw_hi);
}

static void census_mark(rt_svsim_mgr_t *mgr, uint32_t g);
static void census_ingress(rt_svsim_mgr_t *mgr, uint32_t g);
static void census_after_reset(rt_svsim_mgr_t *mgr);

static inline void svsim_sync_val1_net(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t off = h->a_off;
   const uint64_t a = mgr->arena[off] & 1u;
   const uint64_t b = (h->flags & SVSIM_NET_TWO_STATE)
      ? 0u : (mgr->arena[mgr->arena_words + off] & 1u);
   mgr->val1[off] = (uint8_t)((b << 1) | a);
}

static void svsim_sync_val1_all(rt_svsim_mgr_t *mgr)
{
   if (mgr->val1 == NULL)
      return;
   mgr->val1_dirty = false;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if ((h->flags & SVSIM_NET_FWDQ) && mgr->edge_fwd)
         continue;
      if (h->width == 1 && !(h->flags & SVSIM_NET_MEM) && h->nwords == 1)
         svsim_sync_val1_net(mgr, g);
   }
}

__attribute__((noinline))
static void svsim_flush_val1_to_arena(rt_svsim_mgr_t *mgr)
{
   if (!mgr->val1_dirty)
      return;
   mgr->val1_dirty = false;
   const uint8_t *v1 = mgr->val1;
   uint64_t *arena_a = mgr->arena;
   uint64_t *arena_b = mgr->arena + mgr->arena_words;

   // Only the outputs of the tables evaluated since the last flush: the
   // flush runs whenever a fallback reads the arena, so a walk over all
   // the nets deferred would make each of those reads cost the design
   for (uint32_t i = 0; i < mgr->nv1_dirty; i++) {
      svsim_lut_t *lut = &(mgr->luts[mgr->v1_dirty_luts[i]]);
      lut->pad[0] = 0;
      const uint8_t v = v1[lut->out_off];
      arena_a[lut->out_off] = v & 1u;
      if (!(lut->flags & SVSIM_LUT_OUT_2S))
         arena_b[lut->out_off] = (v >> 1) & 1u;
      if (lut->fwd_off != SVSIM_NONE) {
         const uint8_t f = v1[lut->fwd_off];
         arena_a[lut->fwd_off] = f & 1u;
         if (!(lut->flags & SVSIM_LUT_FWD_2S))
            arena_b[lut->fwd_off] = (f >> 1) & 1u;
      }
   }
   mgr->nv1_dirty = 0;
}

__attribute__((noinline))
static void svsim_luts_drop_fast(rt_svsim_mgr_t *mgr, bool drop_inline)
{
   const uint8_t mask = SVSIM_LUT_V1_ONLY
      | (drop_inline ? SVSIM_LUT_INLINE_MARK : 0);
   if (!(mgr->luts_fast_flags & mask))
      return;
   svsim_flush_val1_to_arena(mgr);
   for (uint32_t i = 0; i < mgr->nluts; i++) {
      if ((mgr->luts[i].flags & SVSIM_LUT_INLINE_MARK) && drop_inline)
         mgr->luts[i].u.tab_b = 0;
      mgr->luts[i].flags &= ~mask;
   }
   mgr->luts_fast_flags &= ~mask;
}

static void svsim_drop_v1_only_for_cone(rt_svsim_mgr_t *mgr, uint32_t id)
{
   if (mgr->nv1_only == 0 || !(mgr->luts_fast_flags & SVSIM_LUT_V1_ONLY))
      return;
   svsim_flush_val1_to_arena(mgr);
   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   const svsim_desc_t *desc = &(inst->mod->desc);
   const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
   for (uint32_t r = 0; r < cd->nreads; r++) {
      const uint32_t rg = inst->net_ids[desc->list[cd->reads + r]];
      for (uint32_t i = 0; i < mgr->nluts; i++) {
         if (mgr->luts[i].out_g == rg || mgr->lut_raw_g[i] == rg)
            mgr->luts[i].flags &= ~SVSIM_LUT_V1_ONLY;
      }
   }
}

static inline void svsim_mark_fast(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   svsim_mark_words(mgr, h);
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++)
      svsim_arm(mgr, mgr->fan[i]);
   if (unlikely(h->flags & SVSIM_NET_SLOW))
      svsim_mark_slow_ex(mgr, g, false, false);
}

static inline void svsim_mark_ex_body(rt_svsim_mgr_t *mgr, uint32_t g,
                                      bool from_ingress, bool force_mark)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(h->aux & SVSIM_HAUX_VAL1_WATCH))
      svsim_sync_val1_net(mgr, g);
   svsim_mark_words(mgr, h);
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++)
      svsim_arm(mgr, mgr->fan[i]);
   if (unlikely(h->flags & SVSIM_NET_SLOW))
      svsim_mark_slow_ex(mgr, g, from_ingress, force_mark);
}

__attribute__((noinline, cold))
static void svsim_mark_ex_hooked(rt_svsim_mgr_t *mgr, uint32_t g,
                                 bool from_ingress, bool force_mark)
{
   if (unlikely(mgr->in_reset)) {
      svsim_mark_reset_ex(mgr, g, from_ingress);
      return;
   }
   if (mgr->cen != NULL)
      census_mark(mgr, g);
   if (mgr->s0_stats != NULL)
      svsim_s0_note_net(mgr, mgr->hot[g].a_off);
   svsim_mark_ex_body(mgr, g, from_ingress, force_mark);
}

static inline void svsim_mark_ex(rt_svsim_mgr_t *mgr, uint32_t g,
                                 bool from_ingress, bool force_mark)
{
   if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL)) {
      if (unlikely(svsim_tls_in_probe))
         return;
      svsim_mt_mark(mgr, svsim_tls_tile, g);
      return;
   }

   if (unlikely(mgr->mark_hook)) {
      svsim_mark_ex_hooked(mgr, g, from_ingress, force_mark);
      return;
   }

   if (unlikely(mgr->in_reset)) {
      svsim_mark_reset_ex(mgr, g, from_ingress);
      return;
   }

   svsim_mark_ex_body(mgr, g, from_ingress, force_mark);
}

static inline void svsim_mark(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_mark_ex(mgr, g, false, false);
}

// Copies (SVSIM_CF_COPY) of net g that the runtime makes when g changes,
// in place of a call of their cone: the copy changes its net and marks it
// as the cone would (the cone runs in the same slot, after the source
// changed, so the copy takes the value of the source when it runs).  The
// cone itself only runs where its dirty bit is set directly: at time zero,
// after a release.
__attribute__((noinline))
static void svsim_forward(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const uint32_t nwords = mgr->hot[g].nwords;
   const uint64_t *sa = net_a(mgr, g), *sb = net_b(mgr, g);
   const uint32_t hi = mgr->edge_fwd ? mgr->fwd_qhi[g] : mgr->fwd_lo[g + 1];
   for (uint32_t i = mgr->fwd_lo[g]; i < hi; i++) {
      const uint32_t d = mgr->fwd[i].net;
      if (mgr->fwd[i].quiet && mgr->edge_fwd) {
         // Shares the storage of g (svsim_build_edge_fwd): only its own
         // copies that are not quiet need a store
         svsim_forward(mgr, d);
         continue;
      }
      // A copy has the value set of its source (SVSIM_CF_COPY)
      uint64_t *da = mgr->arena + mgr->fwd[i].a_off;
      bool changed = false;
      if (net_two_state(mgr, d)) {
         for (uint32_t w = 0; w < nwords; w++) {
            if (da[w] != sa[w]) {
               da[w] = sa[w];
               changed = true;
            }
         }
      }
      else {
         uint64_t *db = da + mgr->arena_words;
         for (uint32_t w = 0; w < nwords; w++) {
            if (da[w] != sa[w] || db[w] != sb[w]) {
               da[w] = sa[w];
               db[w] = sb[w];
               changed = true;
            }
         }
      }
      mgr->n_fwd++;
      if (changed)
         svsim_mark(mgr, d);
   }
}

static void svsim_mtab_update(rt_svsim_mgr_t *mgr, uint32_t g);

// Edge forwarding stops when a quiet copy is written, forced or observed
// from outside: the copies are marked again and test their own edges
static void svsim_edge_fwd_off(rt_svsim_mgr_t *mgr)
{
   if (!mgr->edge_fwd)
      return;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   mgr->edge_fwd = false;

   // The quiet copies take back storage of their own, with the value of
   // the storage they shared
   for (uint32_t i = 0; i < mgr->fwd_lo[mgr->nnets]; i++) {
      if (!mgr->fwd[i].quiet)
         continue;
      const uint32_t d = mgr->fwd[i].net;
      const svsim_hotrec_t *h = &(mgr->hot[d]);
      uint64_t *ra = mgr->arena + mgr->fwd[i].a_off;
      memcpy(ra, net_a(mgr, d), h->nwords * sizeof(uint64_t));
      if (!net_two_state(mgr, d))
         memcpy(ra + mgr->arena_words, net_b(mgr, d),
                h->nwords * sizeof(uint64_t));
   }
   for (uint32_t i = 0; i < mgr->fwd_lo[mgr->nnets]; i++) {
      if (mgr->fwd[i].quiet)
         mgr->hot[mgr->fwd[i].net].a_off = mgr->fwd[i].a_off;
   }
   svsim_refresh_sampled_ptrs(mgr);

   // Each net has its own edge groups again: a source with none of its
   // own no longer tests edges for its copies, and the copies are no
   // longer quiet; the mark table follows the flags
   uint32_t *tmp = mgr->net_groups;
   mgr->net_groups = mgr->own_groups;
   mgr->own_groups = tmp;

   if (mgr->nluts > 0) {
      for (uint32_t id = 0; id < mgr->ncomb; id++)
         mgr->disp[id].lut = 0;
      if (mgr->lut_mask != NULL)
         memset(mgr->lut_mask, 0, mgr->l0.nw * sizeof(uint64_t));
   }
   if (mgr->ff_lut != NULL)
      memset(mgr->ff_lut, 0, mgr->nff * sizeof(uint32_t));
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const uint32_t old = h->flags;
      h->eg_lo = mgr->own_eg[2 * g];
      h->eg_hi = mgr->own_eg[2 * g + 1];
      h->flags &= ~(SVSIM_NET_FWDQ | SVSIM_NET_EDGES);
      if (h->eg_hi > h->eg_lo)
         h->flags |= SVSIM_NET_EDGES;
      if (old & SVSIM_NET_FWDQ)
         svsim_sync_last_clk(mgr, g);
      if (h->flags != old)
         svsim_mtab_update(mgr, g);
   }
}

// The copy entry of quiet copy g and its source, or false
static bool svsim_fwd_source(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t *fi,
                             uint32_t *src)
{
   const uint32_t nnets = mgr->nnets;
   const uint32_t nfwd = mgr->fwd_lo[nnets];
   uint32_t i = 0;
   while (i < nfwd && mgr->fwd[i].net != g)
      i++;
   if (i == nfwd || !mgr->fwd[i].quiet)
      return false;

   // The source s has fwd_lo[s] <= i < fwd_lo[s + 1]
   uint32_t lo = 0, hi = nnets;
   while (hi - lo > 1) {
      const uint32_t mid = lo + (hi - lo) / 2;
      if (mgr->fwd_lo[mid] <= i)
         lo = mid;
      else
         hi = mid;
   }
   *fi = i;
   *src = lo;
   return true;
}

// Where the edge groups of net g (its own and those of its quiet copies)
// start in the merged list of net a, which has them as one run
// (svsim_build_edge_fwd), or UINT32_MAX
static uint32_t svsim_eg_run(rt_svsim_mgr_t *mgr, uint32_t a, uint32_t g)
{
   const svsim_hotrec_t *ha = &(mgr->hot[a]), *hg = &(mgr->hot[g]);
   const uint32_t len = hg->eg_hi - hg->eg_lo;
   for (uint32_t p = ha->eg_lo; p + len <= ha->eg_hi; p++) {
      if (memcmp(mgr->net_groups + p, mgr->net_groups + hg->eg_lo,
                 len * sizeof(uint32_t)) == 0)
         return p;
   }
   return UINT32_MAX;
}

// Quiet copy g is looked at from outside (a kernel observer attaches, as a
// hierarchical reference of a test bench does when its process first
// runs): g alone stops being quiet, edge forwarding stays on for the
// others.  It takes back storage of its own with the value of the storage
// it shared, which its own quiet copies share from now on; the merged
// edge groups of the nets up its chain lose its run, it tests the edges of
// its own groups and those of its quiet copies, and its source stores it
// again (svsim_forward)
static void rt_svsim_mt_demote(rt_svsim_mgr_t *mgr);

static void svsim_fwdq_unquiet(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->edge_fwd && (mgr->hot[g].flags & SVSIM_NET_FWDQ));
   if (unlikely(mgr->mt != NULL))
      rt_svsim_mt_demote(mgr);
   if (unlikely(mgr->luts_fast_flags))
      svsim_luts_drop_fast(mgr, true);

   uint32_t fi, src;
   if (!svsim_fwd_source(mgr, g, &fi, &src)) {
      svsim_edge_fwd_off(mgr);
      return;
   }

   // The nets up the chain of g, to the first one that is not quiet, and
   // where its run starts in their merged lists: checked before anything
   // changes
   const uint32_t len = mgr->hot[g].eg_hi - mgr->hot[g].eg_lo;
   u32_list_t chain = AINIT, runs = AINIT;
   for (uint32_t a = src;;) {
      const uint32_t p = len > 0 ? svsim_eg_run(mgr, a, g) : 0;
      uint32_t afi, asrc;
      if (p == UINT32_MAX || chain.count > mgr->nnets) {
         ACLEAR(chain);
         ACLEAR(runs);
         svsim_edge_fwd_off(mgr);
         return;
      }
      APUSH(chain, a);
      APUSH(runs, p);
      if (!(mgr->hot[a].flags & SVSIM_NET_FWDQ))
         break;
      else if (!svsim_fwd_source(mgr, a, &afi, &asrc)) {
         ACLEAR(chain);
         ACLEAR(runs);
         svsim_edge_fwd_off(mgr);
         return;
      }
      a = asrc;
   }

   // Storage of its own, with the value of the storage it shared
   const svsim_hotrec_t *hg = &(mgr->hot[g]);
   const uint32_t own = mgr->fwd[fi].a_off;
   uint64_t *ra = mgr->arena + own;
   memcpy(ra, net_a(mgr, g), hg->nwords * sizeof(uint64_t));
   if (!net_two_state(mgr, g))
      memcpy(ra + mgr->arena_words, net_b(mgr, g),
             hg->nwords * sizeof(uint64_t));
   u32_list_t stack = AINIT;
   APUSH(stack, g);
   while (stack.count > 0) {
      const uint32_t x = stack.items[--stack.count];
      mgr->hot[x].a_off = own;
      for (uint32_t i = mgr->fwd_lo[x]; i < mgr->fwd_lo[x + 1]; i++) {
         if (mgr->fwd[i].quiet)
            APUSH(stack, mgr->fwd[i].net);
      }
   }
   ACLEAR(stack);

   // Its run leaves the merged lists up the chain
   for (unsigned k = 0; k < chain.count && len > 0; k++) {
      const uint32_t a = chain.items[k], p = runs.items[k];
      svsim_hotrec_t *ha = &(mgr->hot[a]);
      memmove(mgr->net_groups + p, mgr->net_groups + p + len,
              (ha->eg_hi - p - len) * sizeof(uint32_t));
      ha->eg_hi -= len;
      if (!(ha->flags & SVSIM_NET_FWDQ) && ha->eg_hi == ha->eg_lo) {
         ha->flags &= ~SVSIM_NET_EDGES;
         svsim_mtab_update(mgr, a);
      }
   }
   ACLEAR(chain);
   ACLEAR(runs);

   // The source stores it again: among the copies svsim_forward visits
   if (fi >= mgr->fwd_qhi[src]) {
      const uint32_t q = mgr->fwd_qhi[src]++;
      const svsim_fwd_t tmp = mgr->fwd[q];
      mgr->fwd[q] = mgr->fwd[fi];
      mgr->fwd[fi] = tmp;
      fi = q;
   }
   mgr->fwd[fi].quiet = 0;
   mgr->n_quiet--;

   svsim_hotrec_t *h = &(mgr->hot[g]);
   h->flags &= ~(SVSIM_NET_FWDQ | SVSIM_NET_EDGES);
   if (h->eg_hi > h->eg_lo)
      h->flags |= SVSIM_NET_EDGES;
   svsim_sync_last_clk(mgr, g);
   svsim_mtab_update(mgr, g);
   svsim_refresh_sampled_ptrs(mgr);
}

// Clock bit g (svsim_build_slclk) is looked at from outside (forced,
// released, written, read, watched): it takes back a store of its own
// with its value and is marked and tests its own edges from now on
__attribute__((noinline))
static void svsim_slclk_off(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_hotrec_t *h = &(mgr->hot[g]);
   const svsim_slclk_t *e = &(mgr->slclk[h->slclk - 1]);
   assert(e->net == g);
   const uint8_t v = SVSIM_SLCLK_VAL(e->st);
   net_a(mgr, g)[0] = v & 1u;
   if (!net_two_state(mgr, g))
      net_b(mgr, g)[0] = v >> 1;
   if (h->aux & SVSIM_HAUX_VAL1_WATCH)
      svsim_sync_val1_net(mgr, g);
   h->last_clk = SVSIM_SLCLK_LAST(e->st);
   mgr->slink_dn_u1[e->u1_slot] = g;
   h->slclk = 0;
   mgr->nslclk_off++;
}

static void svsim_slclk_off_all(rt_svsim_mgr_t *mgr);

static inline void svsim_check_fwdq(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (unlikely(mgr->dclk_active && mgr->dclk_flag[g]))
      svsim_dclk_off(mgr);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(h->flags & SVSIM_NET_FWDQ))
      svsim_edge_fwd_off(mgr);
   if (unlikely(mgr->nslclk > mgr->nslclk_off) && h->slclk != 0)
      svsim_slclk_off(mgr, g);
}

// While a cone with disp.hold runs, the stores it makes to nets that are
// not forced wake nobody: the runtime compares those nets with their
// values before the run when it ends (svsim_call_held)
static inline bool svsim_mark_held(rt_svsim_mgr_t *mgr, uint32_t g)
{
   return !(mgr->hot[g].flags & SVSIM_NET_FORCED);
}

void x_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local)
{
   rt_svsim_mgr_t *mgr = ctx->mgr;
   if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL)) {
      if (unlikely(svsim_tls_in_probe))
         return;
      svsim_mt_mark(mgr, svsim_tls_tile, ctx->net_ids[local]);
      return;
   }
   if (likely(!mgr->mark_slow)) {
      const svsim_mtab_t *e = (const svsim_mtab_t *)ctx->marks + local;
      if (e->kind != SVSIM_MARK_SLOW) {
         if (e->kind <= SVSIM_MARK_WORD) {
            svsim_bits_t *b = &(mgr->l0);
            b->w[e->w] |= e->mask;
            b->s[e->w >> 6] |= UINT64_C(1) << (e->w & 63);
            if (e->w < b->hdr->lo)
               b->hdr->lo = e->w;
            if (e->kind == SVSIM_MARK_WORD_NOFF)
               return;
         }
         else if (e->kind == SVSIM_MARK_WORDS) {
            svsim_mark_words_range(mgr, e->w, (uint32_t)e->mask);
         }
         else if (e->kind == SVSIM_MARK_EDGE) {
            const uint32_t g = e->w;
            svsim_mark_words(mgr, &(mgr->hot[g]));
            for (uint32_t i = e->ff_lo; i < e->ff_hi; i++)
               svsim_arm(mgr, mgr->fan[i]);
            svsim_edge_test(mgr, g);
            return;
         }
         for (uint32_t i = e->ff_lo; i < e->ff_hi; i++)
            svsim_arm(mgr, mgr->fan[i]);
         return;
      }
   }
   else if (mgr->in_probe) {
      if (++mgr->probe_marks > 1)
         mgr->probe_bad = true;
      return;
   }
   else if (mgr->mark_hold && svsim_mark_held(mgr, ctx->net_ids[local]))
      return;
   svsim_mark(mgr, ctx->net_ids[local]);
}

// The mark table entries of net g after its flags or fan-out changed
static void svsim_mtab_update(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (mgr->mtab_lo == NULL)
      return;
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   svsim_mtab_t e = {
      .kind  = SVSIM_MARK_SLOW,
      .ff_lo = h->fan_hi,
      .ff_hi = h->ff_hi,
   };
   if (mgr->cen != NULL)
      ;   // The census counts the marks that reach svsim_mark
   else if (h->aux & SVSIM_HAUX_VAL1_WATCH)
      ;   // Keep dense 1-bit mirror synced on JIT stores
   else if ((h->flags & SVSIM_NET_SLOW) == SVSIM_NET_EDGES) {
      e.kind = SVSIM_MARK_EDGE;
      e.w    = g;
   }
   else if (h->flags & SVSIM_NET_SLOW)
      ;
   else if (h->fw_hi == h->fw_lo)
      e.kind = SVSIM_MARK_NONE;
   else if (h->fw_hi == h->fw_lo + 1) {
      e.kind = (e.ff_lo == e.ff_hi) ? SVSIM_MARK_WORD_NOFF : SVSIM_MARK_WORD;
      e.w    = mgr->fanw[h->fw_lo].w;
      e.mask = mgr->fanw[h->fw_lo].mask;
   }
   else {
      e.kind = SVSIM_MARK_WORDS;
      e.w    = h->fw_lo;
      e.mask = h->fw_hi;
   }
   for (uint32_t i = mgr->mtab_lo[g]; i < mgr->mtab_lo[g + 1]; i++)
      mgr->mtab[mgr->mtab_ent[i]] = e;
}

static void svsim_build_mtab(rt_svsim_mgr_t *mgr)
{
   free(mgr->mtab);
   free(mgr->mtab_lo);
   free(mgr->mtab_ent);
   mgr->mtab = NULL;
   mgr->mtab_lo = NULL;
   mgr->mtab_ent = NULL;

   uint32_t total = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++)
      total += mgr->insts.items[i].mod->desc.hdr->nnets;

   mgr->nmtab = total;
   mgr->mtab = xcalloc_array(MAX(total, 1), sizeof(svsim_mtab_t));
   mgr->mtab_lo = xcalloc_array(mgr->nnets + 1, sizeof(uint32_t));
   mgr->mtab_ent = xmalloc_array(MAX(total, 1), sizeof(uint32_t));

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      for (uint32_t k = 0; k < inst->mod->desc.hdr->nnets; k++) {
         if (inst->net_ids[k] != SVSIM_NONE)   // Not an observer
            mgr->mtab_lo[inst->net_ids[k] + 1]++;
      }
   }
   for (uint32_t g = 0; g < mgr->nnets; g++)
      mgr->mtab_lo[g + 1] += mgr->mtab_lo[g];
   uint32_t *fill LOCAL = xmalloc_array(MAX(mgr->nnets, 1), sizeof(uint32_t));
   memcpy(fill, mgr->mtab_lo, mgr->nnets * sizeof(uint32_t));

   uint32_t base = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      inst->ctx->marks = mgr->mtab + base;
      for (uint32_t k = 0; k < inst->mod->desc.hdr->nnets; k++) {
         if (inst->net_ids[k] != SVSIM_NONE)
            mgr->mtab_ent[fill[inst->net_ids[k]]++] = base + k;
      }
      base += inst->mod->desc.hdr->nnets;
   }

   for (uint32_t g = 0; g < mgr->nnets; g++)
      svsim_mtab_update(mgr, g);
}

void rt_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local)
{
   rt_svsim_mgr_t *mgr = ctx->mgr;
   if (mgr->mark_hold && svsim_mark_held(mgr, ctx->net_ids[local]))
      return;
   svsim_mark(mgr, ctx->net_ids[local]);
}

void x_svsim_touch(svsim_inst_ctx_t *ctx, uint32_t local, int64_t elem)
{
   rt_svsim_mgr_t *mgr = ctx->mgr;
   if (unlikely(mgr->in_probe)) {
      mgr->probe_bad = true;
      return;
   }
   const uint32_t g = ctx->net_ids[local];
   if (elem < 0) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if (!(h->flags & SVSIM_NET_TOUCHALL)) {
         h->flags |= SVSIM_NET_TOUCHALL;
         APUSH(mgr->touch_all, g);
      }
   }
   else if (elem < mgr->nets[g].nelems) {
      const svsim_touch_t t = { g, (uint32_t)elem };
      APUSH(mgr->touch, t);
   }
}

// A commit changed element `elem` of memory g: its readers wake, and a
// published memory deposits that element only
static void svsim_mark_elem(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t elem)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if ((h->flags & (SVSIM_NET_SLOW & ~SVSIM_NET_PUB)) || mgr->in_reset
       || mgr->ops->publish_elem == NULL || !(h->flags & SVSIM_NET_PUB)
       || (h->flags & SVSIM_NET_QUEUED)) {
      svsim_mark(mgr, g);
      return;
   }

   svsim_mark_words(mgr, h);
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++)
      svsim_arm(mgr, mgr->fan[i]);
   (*mgr->ops->publish_elem)(mgr->ops_arg, mgr, g, elem);
}

// An update of net g to the values a/b (B NULL for a 2-state net) that a
// later update of the time step may restore: an always @(...) cone waiting
// on a bit it changes has an event, which its event table, comparing the
// values when it runs, would not see
__attribute__((noinline))
static void svsim_sens_note(rt_svsim_mgr_t *mgr, uint32_t g,
                            const uint64_t *a, const uint64_t *b)
{
   const bool two = !!(mgr->hot[g].flags & SVSIM_NET_TWO_STATE);
   for (uint32_t k = mgr->sens_net_lo[g]; k < mgr->sens_net_lo[g + 1]; k++) {
      const svsim_sens_t *e = &(mgr->sens[mgr->sens_net_ent[k]]);
      if (((a[e->word] ^ net_a(mgr, g)[e->word]) & e->mask)
          || (!two && b != NULL
              && ((b[e->word] ^ net_b(mgr, g)[e->word]) & e->mask)))
         mgr->sens_pend[e->cone] = 1;
   }
}

__attribute__((noinline))
static void svsim_sens_note_word(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t word,
                                 uint64_t new_a, uint64_t new_b)
{
   const bool two = !!(mgr->hot[g].flags & SVSIM_NET_TWO_STATE);
   const uint64_t da = new_a ^ net_a(mgr, g)[word];
   const uint64_t db = two ? 0 : (new_b ^ net_b(mgr, g)[word]);
   for (uint32_t k = mgr->sens_net_lo[g]; k < mgr->sens_net_lo[g + 1]; k++) {
      const svsim_sens_t *e = &(mgr->sens[mgr->sens_net_ent[k]]);
      if (e->word == word && ((da & e->mask) || (db & e->mask)))
         mgr->sens_pend[e->cone] = 1;
   }
}

static inline bool svsim_has_sens(rt_svsim_mgr_t *mgr, uint32_t g)
{
   return (mgr->hot[g].aux & SVSIM_HAUX_HAS_SENS) != 0;
}

// The edge groups of clock bit idx after its parent pushed the value
// (b << 1 | a) down to it: what a store of the child, its mark and its
// edge test (svsim_edge_test) do, without the store and the mark.  A
// push that must mark (force) tests the edges of an unchanged value too.
static void svsim_slclk_update(rt_svsim_mgr_t *mgr, uint32_t idx,
                               uint64_t va, uint64_t vb, bool force)
{
   svsim_slclk_t *e = &(mgr->slclk[idx]);
   const uint8_t st = e->st;
   if (st & SVSIM_SLCLK_TWO) {
      va &= ~vb;
      vb = 0;
   }
   const uint8_t new_v = (uint8_t)((vb << 1) | va);
   if (new_v == SVSIM_SLCLK_VAL(st) && likely(!force))
      return;
   const uint8_t old_v = SVSIM_SLCLK_LAST(st);
   e->st = (uint8_t)((st & ~0xfu) | (new_v << 2) | new_v);

   if (mgr->in_reset)
      return;
   else if (unlikely(mgr->t0_pending) && mgr->phase == PHASE_AFTER
            && (st & SVSIM_SLCLK_T0) && mgr->model != NULL
            && !rt_model_has_init_event(mgr->model, mgr->nets[e->net].sig))
      return;   // As svsim_edge_test

   const bool pos = svsim_is_posedge(old_v, new_v);
   const bool neg = svsim_is_negedge(old_v, new_v);
   const uint32_t *ng = mgr->slclk_ng + e->ng_lo;
   for (uint32_t i = 0; i < e->ng_n; i++) {
      const uint32_t group = SVSIM_NG_GROUP(ng[i]);
      switch (SVSIM_NG_EDGE(ng[i])) {
      case SVSIM_EDGE_POS:
         if (pos)
            svsim_trigger(mgr, group);
         break;
      case SVSIM_EDGE_NEG:
         if (neg)
            svsim_trigger(mgr, group);
         break;
      default:
         svsim_trigger(mgr, group);
         break;
      }
   }
}

static inline void svsim_slink_update_word(rt_svsim_mgr_t *mgr, uint32_t dst,
                                           uint64_t va, uint64_t vb,
                                           bool from_ingress)
{
   if (unlikely(mgr->hot[dst].flags & SVSIM_NET_FORCED))
      return;
   const bool dst_two = !!(mgr->hot[dst].flags & SVSIM_NET_TWO_STATE);
   uint64_t *da = net_a(mgr, dst);
   if (dst_two) {
      va &= ~vb;
      if (da[0] != va) {
         if (unlikely(svsim_has_sens(mgr, dst)) && !mgr->in_reset)
            svsim_sens_note(mgr, dst, &va, NULL);
         da[0] = va;
         svsim_sync_next(mgr, dst);
         svsim_mark_ex(mgr, dst, from_ingress, false);
      }
   }
   else {
      uint64_t *db = net_b(mgr, dst);
      if (da[0] != va || db[0] != vb) {
         if (unlikely(svsim_has_sens(mgr, dst)) && !mgr->in_reset)
            svsim_sens_note(mgr, dst, &va, &vb);
         da[0] = va;
         db[0] = vb;
         svsim_sync_next(mgr, dst);
         svsim_mark_ex(mgr, dst, from_ingress, false);
      }
   }
}

static inline void svsim_slink_push_entry(rt_svsim_mgr_t *mgr,
                                          const svsim_slink_t *e,
                                          const uint64_t *sa,
                                          const uint64_t *sb,
                                          uint32_t src_nw, bool src_two,
                                          bool from_ingress, bool force_mark)
{
   const uint32_t dst = e->target;
   const svsim_hotrec_t *dh = &(mgr->hot[dst]);
   if (unlikely(dh->flags & SVSIM_NET_FORCED))
      return;

   const bool dst_two = !!(dh->flags & SVSIM_NET_TWO_STATE);
   const uint32_t width = e->width;

   if (dh->nwords == 1) {
      const uint32_t w0 = e->lsb_off >> 6;
      const uint32_t sh = e->lsb_off & 63u;
      const uint64_t msk = top_mask(width);
      uint64_t va = sa[w0] >> sh;
      if (sh != 0 && sh + width > 64u && w0 + 1 < src_nw)
         va |= sa[w0 + 1] << (64u - sh);
      va &= msk;
      uint64_t vb = 0;
      if (!src_two) {
         vb = sb[w0] >> sh;
         if (sh != 0 && sh + width > 64u && w0 + 1 < src_nw)
            vb |= sb[w0 + 1] << (64u - sh);
         vb &= msk;
      }
      if (dh->slclk != 0) {
         svsim_slclk_update(mgr, dh->slclk - 1, va, vb, force_mark);
         return;
      }
      if (dst_two) {
         va &= ~vb;
         vb = 0;
      }
      uint64_t *da = net_a(mgr, dst);
      uint64_t *db = dst_two ? NULL : net_b(mgr, dst);
      const bool changed = (da[0] != va) || (!dst_two && db[0] != vb);
      if (changed) {
         if (unlikely(svsim_has_sens(mgr, dst)) && !mgr->in_reset)
            svsim_sens_note(mgr, dst, &va, dst_two ? NULL : &vb);
         da[0] = va;
         if (!dst_two)
            db[0] = vb;
         svsim_sync_next(mgr, dst);
         svsim_mark_ex(mgr, dst, from_ingress, false);
      }
      else if (unlikely(force_mark))
         svsim_mark_ex(mgr, dst, from_ingress, true);
      return;
   }

   const uint32_t dst_nw = dh->nwords;
   uint64_t buf[16], *ta = buf, *tb = buf + 8, *heap = NULL;
   if (dst_nw > 8) {
      heap = xmalloc_array(dst_nw * 2, sizeof(uint64_t));
      ta = heap;
      tb = heap + dst_nw;
   }
   for (uint32_t k = 0; k < dst_nw; k++) {
      const uint32_t cnt = MIN(64u, width - k * 64u);
      uint64_t va = svsim_get_bits(sa, src_nw, e->lsb_off + k * 64u, cnt);
      uint64_t vb = src_two ? 0
         : svsim_get_bits(sb, src_nw, e->lsb_off + k * 64u, cnt);
      if (dst_two) {
         va &= ~vb;
         vb = 0;
      }
      ta[k] = va;
      tb[k] = vb;
   }
   if (unlikely(svsim_has_sens(mgr, dst)) && !mgr->in_reset)
      svsim_sens_note(mgr, dst, ta, dst_two ? NULL : tb);
   const bool changed = svsim_store_words(
      net_a(mgr, dst), net_b(mgr, dst), ta, dst_two ? NULL : tb,
      dst_nw, width, dst_two);
   free(heap);
   if (changed) {
      svsim_sync_next(mgr, dst);
      svsim_mark_ex(mgr, dst, from_ingress, false);
   }
   else if (unlikely(force_mark))
      svsim_mark_ex(mgr, dst, from_ingress, true);
}

static inline void svsim_slink_dispatch_word(rt_svsim_mgr_t *mgr,
                                             const svsim_slink_word_t *wd,
                                             uint64_t dw,
                                             const uint64_t *sa,
                                             const uint64_t *sb,
                                             uint32_t w, bool src_two,
                                             bool from_ingress)
{
   uint64_t u1m = dw & wd->unique1_mask;
   if (u1m != 0) {
      const uint32_t *u1_base = mgr->slink_dn_u1 + wd->u1_off;
      if (likely(wd->u1_kind == SVSIM_U1_DIRECT)) {
         do {
            const unsigned bit = (unsigned)__builtin_ctzll(u1m);
            u1m &= u1m - 1u;
            const uint32_t dst = u1_base[bit];
            const uint64_t va = (sa[w] >> bit) & 1u;
            const uint64_t vb = src_two ? 0 : ((sb[w] >> bit) & 1u);
            if (dst & SVSIM_U1_CLK)
               svsim_slclk_update(mgr, dst & ~SVSIM_U1_CLK, va, vb, false);
            else
               svsim_slink_update_word(mgr, dst, va, vb, from_ingress);
         } while (u1m != 0);
      }
      else {
         const uint64_t mask = wd->unique1_mask;
         do {
            const unsigned bit = (unsigned)__builtin_ctzll(u1m);
            u1m &= u1m - 1u;
            const uint32_t idx = (uint32_t)__builtin_popcountll(
               mask & ((UINT64_C(1) << bit) - 1u));
            const uint32_t dst = u1_base[idx];
            const uint64_t va = (sa[w] >> bit) & 1u;
            const uint64_t vb = src_two ? 0 : ((sb[w] >> bit) & 1u);
            if (dst & SVSIM_U1_CLK)
               svsim_slclk_update(mgr, dst & ~SVSIM_U1_CLK, va, vb, false);
            else
               svsim_slink_update_word(mgr, dst, va, vb, from_ingress);
         } while (u1m != 0);
      }
   }

   for (uint32_t i = wd->sw_lo; i < wd->sw_hi; i++) {
      const svsim_slink_t *e = &(mgr->slink_dn[i]);
      if (!(dw & e->bit_mask))
         continue;
      const uint32_t sh = e->lsb_off & 63u;
      const uint64_t va = (sa[w] & e->bit_mask) >> sh;
      const uint64_t vb = src_two ? 0 : ((sb[w] & e->bit_mask) >> sh);
      svsim_slink_update_word(mgr, e->target, va, vb, from_ingress);
   }
}

__attribute__((noinline))
static void svsim_slink_push_down(rt_svsim_mgr_t *mgr, uint32_t g,
                                  bool from_ingress, bool force_mark)
{
   const svsim_hotrec_t *ph = &(mgr->hot[g]);
   const uint32_t p = ph->slink_dn_par;
   if (unlikely(p == SVSIM_NONE))
      return;

   const uint32_t src_nw = ph->nwords;
   const bool src_two = !!(ph->flags & SVSIM_NET_TWO_STATE);
   const uint64_t *sa = net_a(mgr, g);
   const uint64_t *sb = src_two ? NULL : net_b(mgr, g);
   svsim_slink_par_t *par = &(mgr->slink_dn_par[p]);
   uint64_t *pa = mgr->slink_dn_prev + par->prev_off;
   uint64_t *pb = src_two ? NULL : pa + src_nw;

   if (unlikely(!par->primed || force_mark)) {
      memcpy(pa, sa, src_nw * sizeof(uint64_t));
      if (!src_two)
         memcpy(pb, sb, src_nw * sizeof(uint64_t));
      par->primed = 1;
      for (uint32_t i = par->dn_lo; i < par->cross_hi; i++)
         svsim_slink_push_entry(mgr, &(mgr->slink_dn[i]), sa, sb, src_nw,
                                src_two, from_ingress, force_mark);
      return;
   }

   if (src_nw == 1) {
      uint64_t dw = sa[0] ^ pa[0];
      if (!src_two)
         dw |= sb[0] ^ pb[0];
      if (dw == 0)
         return;
      pa[0] = sa[0];
      if (!src_two)
         pb[0] = sb[0];
      assert(par->cross_lo == par->cross_hi);
      svsim_slink_dispatch_word(mgr, &(mgr->slink_dn_words[par->word_off]),
                                dw, sa, sb, 0, src_two, from_ingress);
      return;
   }

   uint64_t diff_stack[16];
   uint64_t *diff = diff_stack;
   uint64_t *diff_heap = NULL;
   if (unlikely(src_nw > 16))
      diff = diff_heap = xmalloc_array(src_nw, sizeof(uint64_t));

   uint64_t any_diff = 0;
   for (uint32_t w = 0; w < src_nw; w++) {
      uint64_t dw = sa[w] ^ pa[w];
      if (!src_two)
         dw |= sb[w] ^ pb[w];
      diff[w] = dw;
      if (dw != 0) {
         pa[w] = sa[w];
         if (!src_two)
            pb[w] = sb[w];
         any_diff |= dw;
      }
   }
   if (any_diff == 0) {
      if (unlikely(diff_heap != NULL))
         free(diff_heap);
      return;
   }

   const svsim_slink_word_t *words = mgr->slink_dn_words + par->word_off;
   for (uint32_t w = 0; w < src_nw; w++) {
      const uint64_t dw = diff[w];
      if (dw != 0)
         svsim_slink_dispatch_word(mgr, &(words[w]), dw, sa, sb, w, src_two,
                                   from_ingress);
   }

   for (uint32_t i = par->cross_lo; i < par->cross_hi; i++) {
      const svsim_slink_t *e = &(mgr->slink_dn[i]);
      const uint32_t w0 = e->lsb_off >> 6;
      const uint32_t w1 = (e->lsb_off + e->width - 1u) >> 6;
      bool hit = false;
      for (uint32_t w = w0; w <= w1; w++) {
         uint64_t m = ~UINT64_C(0);
         if (w == w0)
            m &= ~UINT64_C(0) << (e->lsb_off & 63u);
         if (w == w1) {
            const uint32_t end_rem = (e->lsb_off + e->width) & 63u;
            if (end_rem != 0)
               m &= (UINT64_C(1) << end_rem) - 1u;
         }
         if (diff[w] & m) {
            hit = true;
            break;
         }
      }
      if (hit)
         svsim_slink_push_entry(mgr, e, sa, sb, src_nw, src_two,
                                from_ingress, false);
   }

   if (unlikely(diff_heap != NULL))
      free(diff_heap);
}

__attribute__((noinline))
static void svsim_slink_push_up(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *sh = &(mgr->hot[g]);
   const uint32_t src_nw = sh->nwords;
   const bool src_two = !!(sh->flags & SVSIM_NET_TWO_STATE);
   const uint64_t *sa = net_a(mgr, g);
   const uint64_t *sb = src_two ? NULL : net_b(mgr, g);

   for (uint32_t i = mgr->slink_up_lo[g]; i < mgr->slink_up_lo[g + 1]; i++) {
      const svsim_slink_t *e = &(mgr->slink_up[i]);
      const uint32_t dst = e->target;
      if (mgr->hot[dst].flags & SVSIM_NET_FORCED)
         continue;

      const bool dst_two = !!(mgr->hot[dst].flags & SVSIM_NET_TWO_STATE);
      const bool check_sens = unlikely(svsim_has_sens(mgr, dst))
         && !mgr->in_reset;
      uint64_t *da = net_a(mgr, dst);
      uint64_t *db = dst_two ? NULL : net_b(mgr, dst);

      bool changed = false;
      uint32_t rem = e->width;
      uint32_t src_bit = 0;
      uint32_t dst_bit = e->lsb_off;
      while (rem > 0) {
         const uint32_t w = dst_bit >> 6;
         const uint32_t sh = dst_bit & 63u;
         const uint32_t take = MIN(rem, 64u - sh);
         const uint64_t mask = (take == 64u ? ~UINT64_C(0)
                                : ((UINT64_C(1) << take) - 1)) << sh;

         const uint32_t sw = src_bit >> 6;
         const uint32_t ssh = src_bit & 63u;
         uint64_t va = sa[sw] >> ssh;
         if (ssh != 0 && ssh + take > 64u && sw + 1 < src_nw)
            va |= sa[sw + 1] << (64u - ssh);
         uint64_t vb = 0;
         if (!src_two) {
            vb = sb[sw] >> ssh;
            if (ssh != 0 && ssh + take > 64u && sw + 1 < src_nw)
               vb |= sb[sw + 1] << (64u - ssh);
         }
         if (dst_two) {
            va &= ~vb;
            vb = 0;
         }

         const uint64_t new_a = (da[w] & ~mask) | ((va << sh) & mask);
         if (dst_two) {
            if (new_a != da[w]) {
               if (check_sens)
                  svsim_sens_note_word(mgr, dst, w, new_a, 0);
               da[w] = new_a;
               changed = true;
            }
         }
         else {
            const uint64_t new_b = (db[w] & ~mask) | ((vb << sh) & mask);
            if (new_a != da[w] || new_b != db[w]) {
               if (check_sens)
                  svsim_sens_note_word(mgr, dst, w, new_a, new_b);
               da[w] = new_a;
               db[w] = new_b;
               changed = true;
            }
         }

         rem -= take;
         src_bit += take;
         dst_bit += take;
      }

      if (changed) {
         svsim_sync_next(mgr, dst);
         svsim_mark_ex(mgr, dst, false, false);
      }
   }
}

void x_svsim_glitch(svsim_inst_ctx_t *ctx, uint32_t local)
{
   rt_svsim_mgr_t *mgr = ctx->mgr;
   if (unlikely(mgr->in_probe)) {
      mgr->probe_bad = true;
      return;
   }
   const uint32_t g = ctx->net_ids[local];
   svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(svsim_has_sens(mgr, g)) && !(h->flags & SVSIM_NET_MEM))
      svsim_sens_note(mgr, g, net_next_a(mgr, g), net_next_b(mgr, g));
   if (!(h->flags & SVSIM_NET_GLITCHQ)) {
      h->flags |= SVSIM_NET_GLITCHQ;
      APUSH(mgr->glitches, g);
   }

   // Running the sample again with the same inputs leaves the same glitch,
   // an event for the readers of the register: it is not skipped next time
   if (mgr->cur_ff != SVSIM_NONE)
      svsim_arm(mgr, mgr->cur_ff);
}

////////////////////////////////////////////////////////////////////////////////
// Unified delayed-update primitive (D1) & pooled min-heap (D2)

static void svsim_dly_ensure(rt_svsim_mgr_t *mgr, uint32_t need)
{
   if (likely(mgr->dly != NULL && need <= mgr->dly_cap))
      return;
   uint32_t ncap = MAX(mgr->nnets, 16u);
   while (ncap < need)
      ncap *= 2;
   mgr->dly = xrealloc_array(mgr->dly, ncap, sizeof(svsim_delay_t));
   memset(mgr->dly + mgr->dly_cap, 0,
          (ncap - mgr->dly_cap) * sizeof(svsim_delay_t));
   mgr->dly_cap = ncap;
   if (mgr->dly_cnt < mgr->nnets)
      mgr->dly_cnt = mgr->nnets;
}

static inline uint32_t svsim_dly_alloc_ovf(rt_svsim_mgr_t *mgr)
{
   if (mgr->dly_ovf_free != 0) {
      const uint32_t idx = mgr->dly_ovf_free - 1;
      mgr->dly_ovf_free = mgr->dly_ovf[idx].next;
      mgr->dly_ovf[idx].next = 0;
      return idx + 1;
   }
   if (mgr->dly_ovf_cnt == mgr->dly_ovf_cap) {
      mgr->dly_ovf_cap = MAX(mgr->dly_ovf_cap * 2, 64u);
      mgr->dly_ovf = xrealloc_array(mgr->dly_ovf, mgr->dly_ovf_cap,
                                    sizeof(svsim_dly_ovf_t));
   }
   const uint32_t idx = mgr->dly_ovf_cnt++;
   mgr->dly_ovf[idx].next = 0;
   return idx + 1;
}

static inline void svsim_dly_free_ovf_chain(rt_svsim_mgr_t *mgr, uint32_t head)
{
   while (head != 0) {
      const uint32_t idx = head - 1;
      const uint32_t next = mgr->dly_ovf[idx].next;
      mgr->dly_ovf[idx].next = mgr->dly_ovf_free;
      mgr->dly_ovf_free = head;
      mgr->n_dly_cancel++;
      head = next;
   }
}

// Stores bits (b << 1 | a) in one-bit net g (q < nnets) or one bit of a
// vector net (q >= nnets) and marks it as a store of its writer would.
// The first update of the driver is an event even if the value is the
// initial value of the net, as for the kernel driver.
static void svsim_delay_store(rt_svsim_mgr_t *mgr, uint32_t q, uint8_t bits)
{
   svsim_delay_t *d = &(mgr->dly[q]);
   const bool first = !(d->flags & SVSIM_DLY_DRIVEN);
   d->flags |= SVSIM_DLY_DRIVEN;
   d->drv_bits = bits;

   if (likely(q < mgr->nnets)) {
      const uint32_t g = q;
      if (unlikely(mgr->hot[g].flags & SVSIM_NET_FORCED))
         return;

      uint64_t a = bits & 1, b = bits >> 1;
      if (unlikely(svsim_has_sens(mgr, g)) && !mgr->in_reset)
         svsim_sens_note(mgr, g, &a, &b);
      if (!svsim_store_words(net_a(mgr, g), net_b(mgr, g), &a, &b, 1, 1,
                             false)) {
         const svsim_net_t *n = &(mgr->nets[g]);
         if (first && n->sig != NULL && mgr->model != NULL && !mgr->in_reset
             && svsim_tls_tile == NULL) {
            svsim_mark(mgr, g);
            model_svsim_t0_event(mgr->model, n->sig, n->sig_off, 1);
         }
         return;
      }
      if (unlikely(svsim_tracing()))
         svsim_trace_net(mgr, "delayed update", g);
      svsim_mark(mgr, g);
      return;
   }

   const svsim_dly_vec_t *dv = &(mgr->dly_vec[q - mgr->nnets]);
   if (dv->net != SVSIM_NONE) {
      const uint32_t g = dv->net;
      const uint32_t bit = dv->bit;
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (unlikely(h->flags & SVSIM_NET_FORCED))
         return;

      const uint32_t w = bit >> 6;
      const uint32_t sh = bit & 63;
      const uint64_t mask = UINT64_C(1) << sh;
      uint64_t *na = net_a(mgr, g);
      uint64_t *nb = net_b(mgr, g);
      const uint8_t cur = (uint8_t)(((na[w] >> sh) & 1u)
                                    | (((nb[w] >> sh) & 1u) << 1));
      if (bits == cur) {
         const svsim_net_t *n = &(mgr->nets[g]);
         if (first && n->sig != NULL && mgr->model != NULL && !mgr->in_reset
             && svsim_tls_tile == NULL) {
            svsim_mark(mgr, g);
            model_svsim_t0_event(mgr->model, n->sig,
                                 n->sig_off + (h->width - 1 - bit), 1);
         }
         return;
      }

      const uint64_t new_a = (na[w] & ~mask) | ((uint64_t)(bits & 1u) << sh);
      const uint64_t new_b = (nb[w] & ~mask) | ((uint64_t)((bits >> 1) & 1u) << sh);
      if (unlikely(svsim_has_sens(mgr, g)) && !mgr->in_reset) {
         uint64_t *ta LOCAL = xmalloc_array(h->nwords * 2, sizeof(uint64_t));
         memcpy(ta, na, h->nwords * sizeof(uint64_t));
         memcpy(ta + h->nwords, nb, h->nwords * sizeof(uint64_t));
         ta[w] = new_a;
         ta[h->nwords + w] = new_b;
         svsim_sens_note(mgr, g, ta, ta + h->nwords);
      }
      na[w] = new_a;
      nb[w] = new_b;
      if (unlikely(svsim_tracing()))
         svsim_trace_net(mgr, "delayed update", g);
      svsim_mark(mgr, g);
      if (dv->sig != NULL && !(h->flags & SVSIM_NET_PUB))
         dv->sig->shared.data[dv->sig_off] = (uint8_t)(bits | RT_PD_ST_STRONG);
      return;
   }

   if (dv->sig != NULL) {
      const uint8_t byte = (uint8_t)(bits | RT_PD_ST_STRONG);
      const uint8_t cur = dv->sig->shared.data[dv->sig_off] & 3u;
      if (bits == cur && !first)
         return;
      if (dv->deposit
          || dv->sig->nexus.pending != NULL
          || (dv->sig->shared.flags
              & (SIG_F_POLL_WATCHED | SIG_F_EXT_READ | SIG_F_OBSERVED))
          || svsim_kernel_observed(dv->sig)) {
         if (mgr->model != NULL && mgr->stages_inited)
            deposit_signal(mgr->model, dv->sig, &byte, (int)dv->sig_off, 1);
         else
            dv->sig->shared.data[dv->sig_off] = byte;
      }
      else
         dv->sig->shared.data[dv->sig_off] = byte;
   }
}

static inline svsim_dslot_t *svsim_dmap_get(const rt_svsim_mgr_t *mgr,
                                            uint64_t key)
{
   const svsim_dslot_ent_t *tab = mgr->dly_slot_map;
   const uint32_t mask = mgr->dly_slot_cap - 1;
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   for (;;) {
      svsim_dslot_t *v = tab[i].val;
      if (v == NULL)
         return NULL;
      if (tab[i].key == key)
         return v;
      i = (i + 1) & mask;
   }
}

static void svsim_dmap_insert_raw(svsim_dslot_ent_t *tab, uint32_t mask,
                                  uint64_t key, svsim_dslot_t *val)
{
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   while (tab[i].val != NULL)
      i = (i + 1) & mask;
   tab[i].key = key;
   tab[i].val = val;
}

static void svsim_dmap_resize(rt_svsim_mgr_t *mgr, uint32_t new_cap)
{
   svsim_dslot_ent_t *old = mgr->dly_slot_map;
   const uint32_t old_cap = mgr->dly_slot_cap;
   svsim_dslot_ent_t *tab = xcalloc_array(new_cap, sizeof(svsim_dslot_ent_t));
   const uint32_t mask = new_cap - 1;
   if (old != NULL) {
      for (uint32_t i = 0; i < old_cap; i++) {
         if (old[i].val != NULL)
            svsim_dmap_insert_raw(tab, mask, old[i].key, old[i].val);
      }
      free(old);
   }
   mgr->dly_slot_map = tab;
   mgr->dly_slot_cap = new_cap;
}

static inline void svsim_dmap_put(rt_svsim_mgr_t *mgr, uint64_t key,
                                  svsim_dslot_t *val)
{
   if (unlikely((mgr->dly_slot_cnt + 1) * 2 > mgr->dly_slot_cap))
      svsim_dmap_resize(mgr, MAX(mgr->dly_slot_cap * 2, 64u));
   svsim_dslot_ent_t *tab = mgr->dly_slot_map;
   const uint32_t mask = mgr->dly_slot_cap - 1;
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   for (;;) {
      if (tab[i].val == NULL) {
         tab[i].key = key;
         tab[i].val = val;
         mgr->dly_slot_cnt++;
         return;
      }
      if (tab[i].key == key) {
         tab[i].val = val;
         return;
      }
      i = (i + 1) & mask;
   }
}

static inline void svsim_dmap_del(rt_svsim_mgr_t *mgr, uint64_t key)
{
   svsim_dslot_ent_t *tab = mgr->dly_slot_map;
   const uint32_t mask = mgr->dly_slot_cap - 1;
   uint32_t i = (uint32_t)mix_bits_64(key) & mask;
   for (;;) {
      svsim_dslot_t *v = tab[i].val;
      if (v == NULL)
         return;
      if (tab[i].key == key)
         break;
      i = (i + 1) & mask;
   }
   mgr->dly_slot_cnt--;
   uint32_t j = i;
   for (;;) {
      j = (j + 1) & mask;
      if (tab[j].val == NULL) {
         tab[i].val = NULL;
         break;
      }
      const uint32_t k = (uint32_t)mix_bits_64(tab[j].key) & mask;
      if ((i <= j) ? (k <= i || k > j) : (k <= i && k > j)) {
         tab[i] = tab[j];
         i = j;
      }
   }
   if (unlikely(mgr->dly_slot_cap > 1024
                && mgr->dly_slot_cnt * 8 < mgr->dly_slot_cap))
      svsim_dmap_resize(mgr, mgr->dly_slot_cap >> 2);
}

static inline void svsim_dly_arm_earliest(rt_svsim_mgr_t *mgr);

static inline uint64_t svsim_twheel_block(uint64_t t)
{
   return t & ~(SVSIM_WHEEL_HORIZON - 1);
}

static inline bool svsim_twheel_empty(const rt_svsim_mgr_t *mgr)
{
   return mgr->twheel == NULL || mgr->twheel->l0_map == 0;
}

static svsim_twheel_t *svsim_twheel_ensure(rt_svsim_mgr_t *mgr, uint64_t now)
{
   svsim_twheel_t *w = mgr->twheel;
   if (w == NULL) {
      w = xcalloc(sizeof(svsim_twheel_t));
      w->base_time = svsim_twheel_block(now);
      mgr->twheel = w;
   }
   else if (w->l0_map == 0)
      w->base_time = svsim_twheel_block(now);
   return w;
}

static svsim_dslot_t *svsim_twheel_get_slot_slow(rt_svsim_mgr_t *mgr,
                                                 uint64_t when, uint64_t now)
{
   if (when < now || when - now >= SVSIM_WHEEL_HORIZON)
      return NULL;
   uint64_t base = svsim_twheel_block(now);
   if (mgr->twheel != NULL && mgr->twheel->l0_map != 0)
      base = mgr->twheel->base_time;
   if (when < base || when - base >= SVSIM_WHEEL_HORIZON)
      return NULL;

   svsim_twheel_t *w = svsim_twheel_ensure(mgr, now);
   const uint32_t idx =
      (uint32_t)((when - base) >> SVSIM_WHEEL_SHIFT);
   svsim_dslot_t **pp = &(w->slots[idx]);
   while (*pp != NULL && (*pp)->when < when)
      pp = &((*pp)->next);
   if (*pp != NULL && (*pp)->when == when)
      return *pp;

   svsim_dslot_t *ds;
   if (mgr->dly_pool_cnt > 0)
      ds = mgr->dly_pool[--mgr->dly_pool_cnt];
   else
      ds = xcalloc(sizeof(svsim_dslot_t));
   ds->when = when;
   ds->nets.count = 0;
   ds->nbas.count = 0;
   ds->next = *pp;
   ds->touch_kernel = 0;
   *pp = ds;

   const uint32_t g = idx >> 6;
   w->l1_map[g] |= UINT64_C(1) << (idx & 63);
   w->l0_map |= UINT64_C(1) << g;
   if (unlikely(!mgr->dly_armed || when < mgr->dly_armed_when))
      svsim_dly_arm_earliest(mgr);
   return ds;
}

static inline bool svsim_twheel_next(const rt_svsim_mgr_t *mgr, uint64_t *when)
{
   const svsim_twheel_t *w = mgr->twheel;
   if (w == NULL || w->l0_map == 0)
      return false;
   const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
   const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
   const uint32_t idx = g * 64u + b;
   const svsim_dslot_t *ds = w->slots[idx];
   assert(ds != NULL);
   *when = ds->when;
   return true;
}

static inline svsim_dslot_t *svsim_twheel_take(rt_svsim_mgr_t *mgr,
                                               uint64_t now)
{
   svsim_twheel_t *w = mgr->twheel;
   if (w == NULL || w->l0_map == 0)
      return NULL;
   const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
   const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
   const uint32_t idx = g * 64u + b;
   svsim_dslot_t *ds = w->slots[idx];
   assert(ds != NULL);
   w->slots[idx] = ds->next;
   ds->next = NULL;
   if (w->slots[idx] == NULL) {
      w->l1_map[g] &= ~(UINT64_C(1) << b);
      if (w->l1_map[g] == 0)
         w->l0_map &= ~(UINT64_C(1) << g);
   }
   if (w->l0_map == 0)
      w->base_time = svsim_twheel_block(now);
   return ds;
}

static void svsim_twheel_free(rt_svsim_mgr_t *mgr)
{
   svsim_twheel_t *w = mgr->twheel;
   if (w == NULL)
      return;
   for (uint32_t i = 0; i < SVSIM_WHEEL_SIZE; i++) {
      svsim_dslot_t *ds = w->slots[i];
      while (ds != NULL) {
         svsim_dslot_t *next = ds->next;
         ACLEAR(ds->nets);
         ACLEAR(ds->nbas);
         free(ds);
         ds = next;
      }
   }
   free(w);
   mgr->twheel = NULL;
}

static void svsim_dheap_push(rt_svsim_mgr_t *mgr, svsim_dslot_t *ds)
{
   if (mgr->dly_heap_cnt == mgr->dly_heap_cap) {
      mgr->dly_heap_cap = MAX(mgr->dly_heap_cap * 2, 16u);
      mgr->dly_heap = xrealloc_array(mgr->dly_heap, mgr->dly_heap_cap,
                                     sizeof(svsim_dslot_t *));
   }
   uint32_t i = mgr->dly_heap_cnt++;
   while (i > 0) {
      const uint32_t p = (i - 1) >> 1;
      if (mgr->dly_heap[p]->when <= ds->when)
         break;
      mgr->dly_heap[i] = mgr->dly_heap[p];
      i = p;
   }
   mgr->dly_heap[i] = ds;

   if (mgr->dly_slot_map != NULL)
      svsim_dmap_put(mgr, ds->when, ds);
   else if (mgr->dly_heap_cnt > 16) {
      svsim_dmap_resize(mgr, 64u);
      for (uint32_t k = 0; k < mgr->dly_heap_cnt; k++)
         svsim_dmap_put(mgr, mgr->dly_heap[k]->when, mgr->dly_heap[k]);
   }
}

static svsim_dslot_t *svsim_dheap_pop(rt_svsim_mgr_t *mgr)
{
   assert(mgr->dly_heap_cnt > 0);
   svsim_dslot_t *top = mgr->dly_heap[0];
   if (mgr->dly_slot_map != NULL)
      svsim_dmap_del(mgr, top->when);

   const uint32_t n = --mgr->dly_heap_cnt;
   if (n > 0) {
      svsim_dslot_t *last = mgr->dly_heap[n];
      uint32_t i = 0;
      for (;;) {
         uint32_t l = 2 * i + 1;
         if (l >= n)
            break;
         uint32_t r = l + 1;
         uint32_t s = (r < n && mgr->dly_heap[r]->when < mgr->dly_heap[l]->when)
            ? r : l;
         if (last->when <= mgr->dly_heap[s]->when)
            break;
         mgr->dly_heap[i] = mgr->dly_heap[s];
         i = s;
      }
      mgr->dly_heap[i] = last;
   }
   return top;
}

static void svsim_dslot_recycle(rt_svsim_mgr_t *mgr, svsim_dslot_t *ds)
{
   ds->nets.count = 0;
   ds->nbas.count = 0;
   ds->next = NULL;
   ds->when = 0;
   ds->touch_kernel = 0;
   if (mgr->dly_pool_cnt < 64) {
      if (mgr->dly_pool_cnt == mgr->dly_pool_cap) {
         mgr->dly_pool_cap = MAX(mgr->dly_pool_cap * 2, 16u);
         mgr->dly_pool = xrealloc_array(mgr->dly_pool, mgr->dly_pool_cap,
                                        sizeof(svsim_dslot_t *));
      }
      mgr->dly_pool[mgr->dly_pool_cnt++] = ds;
   }
   else {
      ACLEAR(ds->nets);
      ACLEAR(ds->nbas);
      free(ds);
   }
}

static void svsim_delay_timeout_cb(rt_model_t *m, void *arg);

static inline void svsim_dly_arm_earliest(rt_svsim_mgr_t *mgr)
{
   if (mgr->model == NULL || mgr->dly_suspended)
      return;
   uint64_t next_when;
   if (unlikely(mgr->mt != NULL)) {
      if (!svsim_mt_global_next_due(mgr->mt, &next_when))
         return;
   }
   else {
      bool have = svsim_twheel_next(mgr, &next_when);
      if (mgr->dly_heap_cnt > 0
          && (!have || mgr->dly_heap[0]->when < next_when)) {
         next_when = mgr->dly_heap[0]->when;
         have = true;
      }
      if (!have)
         return;
   }
   if (!mgr->dly_armed || next_when < mgr->dly_armed_when) {
      mgr->dly_armed = true;
      mgr->dly_armed_when = next_when;
      model_set_timeout_cb(mgr->model, next_when, svsim_delay_timeout_cb, mgr);
   }
}
static inline __attribute__((always_inline)) svsim_dslot_t *
svsim_twheel_get_slot(rt_svsim_mgr_t *mgr, uint64_t when, uint64_t now)
{
   static int no_wheel = -1;
   if (unlikely(no_wheel < 0)) {
      const char *e = getenv("NVC_SVSIM_NO_WHEEL");
      no_wheel = e != NULL && *e != '\0' && strcmp(e, "0") != 0;
   }
   if (unlikely(no_wheel))
      return NULL;

   svsim_twheel_t *w = mgr->twheel;
   if (likely(w != NULL && w->l0_map != 0)) {
      const uint64_t base = w->base_time;
      if (likely(when >= now && when >= base && when - base < SVSIM_WHEEL_HORIZON)) {
         const uint32_t idx = (uint32_t)((when - base) >> SVSIM_WHEEL_SHIFT);
         svsim_dslot_t **pp = &(w->slots[idx]);
         svsim_dslot_t *ds = *pp;
         if (likely(ds == NULL)) {
            if (likely(mgr->dly_pool_cnt > 0))
               ds = mgr->dly_pool[--mgr->dly_pool_cnt];
            else
               ds = xcalloc(sizeof(svsim_dslot_t));
            ds->when = when;
            ds->nets.count = 0;
            ds->nbas.count = 0;
            ds->next = NULL;
            ds->touch_kernel = 0;
            *pp = ds;
            const uint32_t g = idx >> 6;
            w->l1_map[g] |= UINT64_C(1) << (idx & 63);
            w->l0_map |= UINT64_C(1) << g;
            if (unlikely(!mgr->dly_armed || when < mgr->dly_armed_when))
               svsim_dly_arm_earliest(mgr);
            return ds;
         }
         if (likely(ds->when == when))
            return ds;
      }
   }
   return svsim_twheel_get_slot_slow(mgr, when, now);
}


void rt_svsim_delay_pop_due(rt_svsim_mgr_t *mgr, uint64_t now)
{
   if (unlikely(mgr->mt != NULL)) {
      svsim_mt_t *mt = mgr->mt;
      if (mgr->finished)
         svsim_snapshot_shadows(mgr);
      for (uint32_t t = 0; t < mt->n_tiles; t++) {
         svsim_mt_tile_t *tile = &(mt->tiles[t]);
         uint64_t wnext;
         while (svsim_mt_tile_next_when(tile, &wnext) && wnext <= now) {
            svsim_mt_dslot_t *ds = svsim_mt_dslot_pop(tile);
            if (mgr->finished) {
               const uint64_t slot_when = ds->when;
               const unsigned n = ds->nets.count;
               const uint32_t *items = ds->nets.items;
               for (unsigned i = 0; i < n; i++) {
                  const uint32_t q = items[i];
                  svsim_delay_t *d = &(mgr->dly[q]);
                  if (!(d->flags & SVSIM_DLY_VALID) || d->due != slot_when)
                     continue;
                  const uint8_t bits = d->bits;
                  if (d->ovf == 0)
                     d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
                  else {
                     const uint32_t idx = d->ovf - 1;
                     svsim_mt_ovf_t *ov = &(tile->dly_ovf[idx]);
                     d->due  = ov->due;
                     d->bits = ov->bits;
                     d->ovf  = ov->next;
                     if (d->ovf == 0)
                        d->flags &= ~SVSIM_DLY_DEEP;
                     ov->next = tile->dly_ovf_free;
                     tile->dly_ovf_free = idx + 1;
                  }
                  mgr->n_dly_commit++;
                  svsim_delay_store(mgr, q, bits);
               }
            }
            svsim_mt_dslot_recycle(tile, ds);
         }
      }
      svsim_mt_mark_popped(mt, now);
      return;
   }

   uint64_t next_w = UINT64_MAX, next_h = UINT64_MAX;
   if (!svsim_twheel_next(mgr, &next_w))
      next_w = UINT64_MAX;
   if (mgr->dly_heap_cnt > 0)
      next_h = mgr->dly_heap[0]->when;
   if (next_w > now && next_h > now)
      return;

   if (mgr->finished)
      svsim_snapshot_shadows(mgr);

   for (;;) {
      if (!svsim_twheel_next(mgr, &next_w))
         next_w = UINT64_MAX;
      next_h = mgr->dly_heap_cnt > 0 ? mgr->dly_heap[0]->when : UINT64_MAX;
      const uint64_t next = MIN(next_w, next_h);
      if (next > now)
         break;

      svsim_dslot_t *ds;
      const bool from_wheel = next_w < next_h;
      if (from_wheel) {
         ds = svsim_twheel_take(mgr, now);
         if (ds == NULL)
            break;
      }
      else {
         ds = svsim_dheap_pop(mgr);
         if (mgr->dly_last_slot == ds)
            mgr->dly_last_slot = NULL;
      }

      if (mgr->finished) {
         const uint64_t slot_when = ds->when;
         const unsigned n = ds->nets.count;
         const uint32_t *items = ds->nets.items;
         for (unsigned i = 0; i < n; i++) {
            if (i + 4 < n)
               __builtin_prefetch(&(mgr->dly[items[i + 4]]));
            if (i + 2 < n) {
               const uint32_t q2 = items[i + 2];
               if (q2 < mgr->nnets) {
                  __builtin_prefetch(&(mgr->hot[q2]));
                  __builtin_prefetch(net_a(mgr, q2));
               }
               else {
                  const svsim_dly_vec_t *dv2 = &(mgr->dly_vec[q2 - mgr->nnets]);
                  __builtin_prefetch(dv2);
                  if (dv2->net != SVSIM_NONE && dv2->net < mgr->nnets)
                     __builtin_prefetch(&(mgr->hot[dv2->net]));
               }
            }
            const uint32_t q = items[i];
            svsim_delay_t *d = &(mgr->dly[q]);
            if (!(d->flags & SVSIM_DLY_VALID) || d->due != slot_when)
               continue;   // Replaced, cancelled or made already
            const uint8_t bits = d->bits;
            if (d->ovf == 0)
               d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
            else {
               const uint32_t idx = d->ovf - 1;
               svsim_dly_ovf_t *ov = &(mgr->dly_ovf[idx]);
               d->due  = ov->due;
               d->bits = ov->bits;
               d->ovf  = ov->next;
               if (d->ovf == 0)
                  d->flags &= ~SVSIM_DLY_DEEP;
               ov->next = mgr->dly_ovf_free;
               mgr->dly_ovf_free = idx + 1;
            }
            mgr->n_dly_commit++;
            svsim_delay_store(mgr, q, bits);
         }
         for (unsigned i = 0; i < ds->nbas.count; i++)
            APUSH(mgr->dnba_due, ds->nbas.items[i]);
      }

      svsim_dslot_recycle(mgr, ds);
   }

   if (mgr->twheel != NULL && mgr->twheel->l0_map == 0
       && now >= mgr->twheel->base_time + SVSIM_WHEEL_HORIZON)
      mgr->twheel->base_time = svsim_twheel_block(now);
}

static void svsim_delay_timeout_cb(rt_model_t *m, void *arg)
{
   // The updates of one time come due: those not replaced or cancelled
   // since are made at the start of the time step, as the kernel updates
   // the driver of the net, and the slots of this delta cycle propagate
   // them.  The delayed non-blocking assignments wait for the non-blocking
   // region of the time step (svsim_commit_body), as the kernel's do.
   rt_svsim_mgr_t *mgr = arg;
   const uint64_t now = model_now(m, NULL);
   if (mgr->dly_armed && mgr->dly_armed_when == now)
      mgr->dly_armed = false;
   rt_svsim_delay_pop_due(mgr, now);
   svsim_dly_arm_earliest(mgr);
}

// The slot of the updates due at time WHEN: a direct ring slot for the
// near-horizon block, else svsim's overflow min-heap
static svsim_dslot_t *svsim_dslot_get_heap(rt_svsim_mgr_t *mgr, uint64_t when,
                                           uint64_t now)
{
   svsim_dslot_t *ds = mgr->dly_last_slot;
   if (likely(ds != NULL && ds->when == when))
      return ds;

   if (mgr->dly_slot_map != NULL)
      ds = svsim_dmap_get(mgr, when);
   else {
      ds = NULL;
      for (uint32_t i = 0; i < mgr->dly_heap_cnt; i++) {
         if (mgr->dly_heap[i]->when == when) {
            ds = mgr->dly_heap[i];
            break;
         }
      }
   }

   if (ds == NULL) {
      if (mgr->dly_pool_cnt > 0)
         ds = mgr->dly_pool[--mgr->dly_pool_cnt];
      else
         ds = xcalloc(sizeof(svsim_dslot_t));
      ds->when = when;
      ds->nets.count = 0;
      ds->nbas.count = 0;
      svsim_dheap_push(mgr, ds);
      svsim_dly_arm_earliest(mgr);
   }
   mgr->dly_last_slot = ds;
   return ds;
}

static inline svsim_dslot_t *svsim_dslot_get(rt_svsim_mgr_t *mgr,
                                             uint64_t when, uint64_t now)
{
   svsim_dslot_t *ds = svsim_twheel_get_slot(mgr, when, now);
   if (likely(ds != NULL))
      return ds;
   return svsim_dslot_get_heap(mgr, when, now);
}

// Unified delayed-update schedule mirroring insert_transaction / sched_driver:
//   - after <= 0: drop all pending entries and store immediately.
//   - after > 0: clamp reject to [0, after]; let when = now + after,
//     cut = when - reject. Drop pending entries at >= when and entries in
//     [cut, when) with value != bits; append (when, bits) if distinct from
//     the surviving tail (or from current value when queue is empty and driven).
static inline void svsim_dslot_push_net(rt_svsim_mgr_t *mgr,
                                        svsim_dslot_t *ds, uint32_t q)
{
   if (!ds->touch_kernel) {
      if (q < mgr->nnets) {
         if (mgr->hot[q].flags & (SVSIM_NET_PUB | SVSIM_NET_KOBS
                                  | SVSIM_NET_EDGES))
            ds->touch_kernel = 1;
      }
      else {
         const svsim_dly_vec_t *dv = &(mgr->dly_vec[q - mgr->nnets]);
         if (dv->net != SVSIM_NONE && dv->net < mgr->nnets
             && (mgr->hot[dv->net].flags & (SVSIM_NET_PUB | SVSIM_NET_KOBS
                                            | SVSIM_NET_EDGES)))
            ds->touch_kernel = 1;
         else if (dv->sig != NULL && dv->deposit)
            ds->touch_kernel = 1;
      }
   }
   APUSH(ds->nets, q);
}

static void svsim_delay_sched_at(rt_svsim_mgr_t *mgr, uint32_t q, uint8_t bits,
                                 uint64_t now, int64_t after, int64_t reject)
{
   bits &= 3u;
   if (unlikely(mgr->mt != NULL)) {
      svsim_mt_t *mt = mgr->mt;
      if (likely(q < mt->dly_cap)) {
         if (svsim_tls_tile != NULL) {
            const uint8_t dst_t = mt->dly_tile[q];
            if (dst_t != svsim_tls_tile->tid) {
               assert(after >= (int64_t)mt->delta_cut);
               const svsim_mt_msg_t msg = {
                  .src_now = now,
                  .after   = after,
                  .reject  = reject,
                  .q       = q,
                  .bits    = bits,
               };
               svsim_mt_outbox_push(svsim_tls_tile, dst_t, &msg);
               return;
            }
            svsim_mt_rt_sched_local(mgr, svsim_tls_tile, q, bits,
                                    now, after, reject);
            return;
         }
         const uint8_t dst_t = mt->dly_tile[q];
         svsim_mt_rt_sched_local(mgr, &(mt->tiles[dst_t]), q, bits,
                                 now, after, reject);
         if (after > 0 && (!mgr->dly_armed
                           || now + (uint64_t)after < mgr->dly_armed_when))
            svsim_dly_arm_earliest(mgr);
         return;
      }
   }

   svsim_dly_ensure(mgr, q + 1);
   svsim_delay_t *d = &(mgr->dly[q]);

   if (after <= 0) {
      if (d->flags & SVSIM_DLY_VALID) {
         mgr->n_dly_cancel++;
         if (d->ovf != 0) {
            svsim_dly_free_ovf_chain(mgr, d->ovf);
            d->ovf = 0;
         }
         d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
      }
      mgr->n_dly_after0++;
      svsim_delay_store(mgr, q, bits);
      return;
   }

   const uint64_t when = now + (uint64_t)after;
   const uint64_t rej = (reject < 0 || reject > after)
      ? (uint64_t)after : (uint64_t)reject;
   const uint64_t cut = when - rej;

   // Fast path: empty queue
   if (!(d->flags & SVSIM_DLY_VALID)) {
      if ((d->flags & SVSIM_DLY_DRIVEN) && bits == d->drv_bits)
         return;
      d->due   = when;
      d->bits  = bits;
      d->flags |= SVSIM_DLY_VALID;
      mgr->n_dly_sched++;
      if (mgr->dly_max_depth < 1)
         mgr->dly_max_depth = 1;
      svsim_dslot_t *ds_ = svsim_dslot_get(mgr, when, now);
      svsim_dslot_push_net(mgr, ds_, q);
      return;
   }

   // Fast path: single pending entry (no overflow chain)
   if (likely(d->ovf == 0)) {
      if (d->due >= when || (d->due >= cut && d->bits != bits)) {
         // Existing entry is dropped or pulse-rejected
         mgr->n_dly_cancel++;
         if ((d->flags & SVSIM_DLY_DRIVEN) && bits == d->drv_bits) {
            d->flags &= ~SVSIM_DLY_VALID;
            return;
         }
         d->due  = when;
         d->bits = bits;
         mgr->n_dly_sched++;
         svsim_dslot_t *ds_ = svsim_dslot_get(mgr, when, now);
         svsim_dslot_push_net(mgr, ds_, q);
         return;
      }
      // Existing entry (d->due < when) survives
      if (d->bits == bits)
         return;   // Tail already has value `bits`; earlier time stands

      // Depth becomes 2 (PATHPULSE r < after)
      const uint32_t ov_id = svsim_dly_alloc_ovf(mgr);
      svsim_dly_ovf_t *ov = &(mgr->dly_ovf[ov_id - 1]);
      ov->due  = when;
      ov->bits = bits;
      ov->next = 0;
      d->ovf   = ov_id;
      d->flags |= SVSIM_DLY_DEEP;
      mgr->n_dly_sched++;
      mgr->n_dly_deep++;
      if (mgr->dly_max_depth < 2)
         mgr->dly_max_depth = 2;
      svsim_dslot_t *ds_ = svsim_dslot_get(mgr, when, now);
      svsim_dslot_push_net(mgr, ds_, q);
      return;
   }

   // General deep path (d->ovf != 0): filter inline head + overflow chain
   bool head_kept = false;
   uint32_t ov_cur = d->ovf;
   d->ovf = 0;

   // Check inline head
   if (d->due < when && !(d->due >= cut && d->bits != bits)) {
      head_kept = true;
   }
   else {
      mgr->n_dly_cancel++;
      if (d->due >= when) {
         svsim_dly_free_ovf_chain(mgr, ov_cur);
         ov_cur = 0;
      }
   }

   uint32_t kept_tail = 0;   // 1-based ovf index of tail, or 0 if tail is inline head
   uint32_t depth = head_kept ? 1u : 0u;
   uint8_t tail_bits = head_kept ? d->bits : 0u;

   while (ov_cur != 0) {
      const uint32_t idx = ov_cur - 1;
      svsim_dly_ovf_t *ov = &(mgr->dly_ovf[idx]);
      const uint32_t next = ov->next;

      if (ov->due >= when) {
         svsim_dly_free_ovf_chain(mgr, ov_cur);
         break;
      }
      if (ov->due >= cut && ov->bits != bits) {
         ov->next = mgr->dly_ovf_free;
         mgr->dly_ovf_free = ov_cur;
         mgr->n_dly_cancel++;
         ov_cur = next;
         continue;
      }

      // Keep this node
      if (!head_kept) {
         d->due  = ov->due;
         d->bits = ov->bits;
         head_kept = true;
         tail_bits = ov->bits;
         depth = 1;
         ov->next = mgr->dly_ovf_free;
         mgr->dly_ovf_free = ov_cur;
      }
      else {
         ov->next = 0;
         if (kept_tail == 0)
            d->ovf = ov_cur;
         else
            mgr->dly_ovf[kept_tail - 1].next = ov_cur;
         kept_tail = ov_cur;
         tail_bits = ov->bits;
         depth++;
      }
      ov_cur = next;
   }

   if (!head_kept) {
      d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
      if ((d->flags & SVSIM_DLY_DRIVEN) && bits == d->drv_bits)
         return;
      d->due   = when;
      d->bits  = bits;
      d->flags |= SVSIM_DLY_VALID;
      mgr->n_dly_sched++;
      if (mgr->dly_max_depth < 1)
         mgr->dly_max_depth = 1;
      svsim_dslot_t *ds_ = svsim_dslot_get(mgr, when, now);
      svsim_dslot_push_net(mgr, ds_, q);
      return;
   }

   if (tail_bits == bits) {
      if (d->ovf == 0)
         d->flags &= ~SVSIM_DLY_DEEP;
      return;
   }

   const uint32_t new_id = svsim_dly_alloc_ovf(mgr);
   svsim_dly_ovf_t *nov = &(mgr->dly_ovf[new_id - 1]);
   nov->due  = when;
   nov->bits = bits;
   nov->next = 0;
   if (kept_tail == 0)
      d->ovf = new_id;
   else
      mgr->dly_ovf[kept_tail - 1].next = new_id;
   d->flags |= SVSIM_DLY_DEEP;
   depth++;
   mgr->n_dly_sched++;
   mgr->n_dly_deep++;
   if (depth > mgr->dly_max_depth)
      mgr->dly_max_depth = depth;
   svsim_dslot_t *ds_ = svsim_dslot_get(mgr, when, now);
   svsim_dslot_push_net(mgr, ds_, q);
}

static inline void svsim_delay_direct(rt_svsim_mgr_t *mgr, uint32_t g,
                                      uint8_t bits, int64_t after)
{
   if (after <= 0 || mgr->model == NULL) {
      svsim_delay_sched_at(mgr, g, bits, 0, 0, 0);
      return;
   }
   const uint64_t now = svsim_cur_now(mgr);
   svsim_delay_sched_at(mgr, g, bits, now, after, after);
}

void rt_svsim_delay_sched_test(rt_svsim_mgr_t *mgr, uint32_t g, uint8_t bits,
                               uint64_t now, int64_t after, int64_t reject)
{
   svsim_delay_sched_at(mgr, g, bits, now, after, reject);
}

rt_event_fn_t rt_svsim_timeout_fn(void)
{
   return svsim_delay_timeout_cb;
}

uint64_t rt_svsim_next_due(const rt_svsim_mgr_t *mgr)
{
   uint64_t when;
   if (mgr == NULL || !rt_svsim_delay_next_due(mgr, &when))
      return TIME_HIGH;
   return when;
}

bool rt_svsim_next_due_touches_kernel(const rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL)
      return true;

   uint64_t next_w = 0;
   const bool have_w = svsim_twheel_next(mgr, &next_w);
   const bool have_h = mgr->dly_heap_cnt > 0;
   if (!have_w && !have_h)
      return false;

   if (have_w && (!have_h || next_w < mgr->dly_heap[0]->when)) {
      const svsim_twheel_t *w = mgr->twheel;
      const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
      const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
      return w->slots[g * 64u + b]->touch_kernel != 0;
   }
   if (have_w && have_h && next_w == mgr->dly_heap[0]->when) {
      const svsim_twheel_t *w = mgr->twheel;
      const uint32_t g = (uint32_t)__builtin_ctzll(w->l0_map);
      const uint32_t b = (uint32_t)__builtin_ctzll(w->l1_map[g]);
      return w->slots[g * 64u + b]->touch_kernel != 0
         || mgr->dly_heap[0]->touch_kernel != 0;
   }
   return mgr->dly_heap[0]->touch_kernel != 0;
}

void rt_svsim_disarm_timeout(rt_svsim_mgr_t *mgr)
{
   if (mgr != NULL) {
      mgr->dly_armed = false;
      mgr->dly_suspended = true;
   }
}

void rt_svsim_rearm_timeout(rt_svsim_mgr_t *mgr)
{
   if (mgr != NULL) {
      mgr->dly_suspended = false;
      svsim_dly_arm_earliest(mgr);
   }
}

bool rt_svsim_take_tc_violated(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->tc_violated)
      return false;
   mgr->tc_violated = false;
   return true;
}

bool rt_svsim_ok(const rt_svsim_mgr_t *mgr)
{
   return mgr != NULL && !mgr->error;
}

bool rt_svsim_can_fast_forward(const rt_svsim_mgr_t *mgr)
{
   return mgr != NULL && mgr->finished && !mgr->error && mgr->mt == NULL
      && !mgr->in_reset && !mgr->t0_pending && mgr->nforced == 0
      && mgr->vhold_pend == 0 && mgr->nccones == 0 && mgr->n_reports == 0;
}

bool rt_svsim_delay_next_due(const rt_svsim_mgr_t *mgr, uint64_t *when_out)
{
   if (unlikely(mgr->mt != NULL))
      return svsim_mt_global_next_due(mgr->mt, when_out);
   uint64_t next;
   bool have = svsim_twheel_next(mgr, &next);
   if (mgr->dly_heap_cnt > 0
       && (!have || mgr->dly_heap[0]->when < next)) {
      next = mgr->dly_heap[0]->when;
      have = true;
   }
   if (!have)
      return false;
   if (when_out != NULL)
      *when_out = next;
   return true;
}

void x_svsim_delay(svsim_inst_ctx_t *ctx, uint32_t local, uint8_t bits,
                   int64_t after)
{
   rt_svsim_mgr_t *mgr = ctx->mgr;
   const uint32_t g = ctx->net_ids[local];
   if (unlikely(svsim_in_probe(mgr))) {
      if (likely(svsim_tls_tile == NULL)) {
         if (mgr->in_dly_probe) {
            mgr->probe_dly_calls++;
            mgr->probe_dly_g = g;
            mgr->probe_dly_bits = bits & 3;
            mgr->probe_dly_after = after;
            if (mgr->probe_dly_calls > 1)
               mgr->probe_bad = true;
         }
         else
            mgr->probe_bad = true;
      }
      return;
   }
   svsim_delay_direct(mgr, g, bits, after);
}

void x_svsim_nba_delay(svsim_inst_ctx_t *ctx, uint32_t local, int64_t pos,
                       int64_t width, const uint8_t *bits, int64_t after)
{
   rt_svsim_mgr_t *mgr = ctx->mgr;
   if (unlikely(mgr->in_probe)) {
      mgr->probe_bad = true;
      return;
   }

   const uint32_t g = ctx->net_ids[local];
   const int64_t W = mgr->hot[g].width;
   assert(mgr->nets[g].nelems == 1);
   assert(width >= 1 && width <= 64);

   // Bits outside the net are not updated
   svsim_dnba_t u = { .net = g };
   int64_t lo = W, hi = -1;
   for (int64_t i = 0; i < width; i++) {
      const int64_t bit = W - 1 - (pos + i);   // From the least significant
      if (bit >= 0 && bit < W) {
         lo = MIN(lo, bit);
         hi = MAX(hi, bit);
      }
   }
   if (hi < lo)
      return;
   u.lsb = lo;
   u.width = hi - lo + 1;
   for (int64_t i = 0; i < width; i++) {
      const int64_t bit = W - 1 - (pos + i);
      if (bit >= lo && bit <= hi) {
         u.a |= (uint64_t)(bits[i] & 1) << (bit - lo);
         u.b |= (uint64_t)((bits[i] >> 1) & 1) << (bit - lo);
      }
   }

   mgr->n_dnba_sched++;
   if (after <= 0 || mgr->model == NULL)
      APUSH(mgr->dnba_due, u);   // The non-blocking region of this step
   else {
      const uint64_t now = model_now(mgr->model, NULL);
      const uint64_t when = now + after;
      svsim_dslot_t *ds_ = svsim_dslot_get(mgr, when, now);
      if (!ds_->touch_kernel && u.net < mgr->nnets
          && (mgr->hot[u.net].flags & (SVSIM_NET_PUB | SVSIM_NET_KOBS
                                       | SVSIM_NET_EDGES)))
         ds_->touch_kernel = 1;
      APUSH(ds_->nbas, u);
   }
}

static bool svsim_dnba_store(rt_svsim_mgr_t *mgr, const svsim_dnba_t *u)
{
   const uint32_t g = u->net;
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(h->flags & SVSIM_NET_FORCED))
      return false;
   const bool two = !!(h->flags & SVSIM_NET_TWO_STATE);
   uint64_t a[2], b[2];
   const uint32_t w0 = u->lsb / 64, w1 = (u->lsb + u->width - 1) / 64;
   const uint32_t sh = u->lsb % 64;
   const uint64_t mask = top_mask(u->width);
   assert(w1 < h->nwords && w1 <= w0 + 1);

   bool changed = false;
   for (uint32_t w = w0; w <= w1; w++) {
      uint64_t m, va, vb;
      if (w == w0) {
         m = mask << sh;
         va = u->a << sh;
         vb = u->b << sh;
      }
      else {
         m = mask >> (64 - sh);
         va = u->a >> (64 - sh);
         vb = u->b >> (64 - sh);
      }
      const uint64_t ca = net_a(mgr, g)[w], cb = net_b(mgr, g)[w];
      a[w - w0] = (ca & ~m) | (va & m);
      b[w - w0] = two ? 0 : ((cb & ~m) | (vb & m));
      if (two)
         a[w - w0] &= ~(vb & m);   // Unknown bits read as 0
      changed |= a[w - w0] != ca || (!two && b[w - w0] != cb);
   }
   if (!changed)
      return false;

   if (unlikely(svsim_has_sens(mgr, g)) && !mgr->in_reset) {
      uint64_t *na LOCAL = xmalloc_array(h->nwords * 2, sizeof(uint64_t));
      memcpy(na, net_a(mgr, g), h->nwords * sizeof(uint64_t));
      memcpy(na + h->nwords, net_b(mgr, g), h->nwords * sizeof(uint64_t));
      for (uint32_t w = w0; w <= w1; w++) {
         na[w] = a[w - w0];
         na[h->nwords + w] = b[w - w0];
      }
      svsim_sens_note(mgr, g, na, two ? NULL : na + h->nwords);
   }

   for (uint32_t w = w0; w <= w1; w++) {
      net_a(mgr, g)[w] = a[w - w0];
      if (!two)
         net_b(mgr, g)[w] = b[w - w0];
   }
   if (mgr->val1 != NULL && h->width == 1 && mgr->nets[g].nelems == 1)
      svsim_sync_val1_net(mgr, g);
   return true;
}

// The delayed non-blocking assignments due in this time step, in the
// non-blocking region before the commits of the flip-flops sampled in it,
// as the kernel makes them.  Each update that changes a variable is an
// event: a published one is deposited at once, so a kernel process waiting
// on it wakes also when a later update of the step restores the value.
static void svsim_apply_dnbas(rt_svsim_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->dnba_due.count; i++) {
      const svsim_dnba_t *u = &(mgr->dnba_due.items[i]);
      if (svsim_dnba_store(mgr, u)) {
         mgr->n_dnba_commit++;
         if (unlikely(svsim_tracing()))
            svsim_trace_net(mgr, "delayed non-blocking update", u->net);
         if (mgr->hot[u->net].flags & SVSIM_NET_PUB)
            svsim_publish_now(mgr, u->net);
         svsim_mark(mgr, u->net);
      }
   }
   mgr->dnba_due.count = 0;
}

static void svsim_delay_free(rt_svsim_mgr_t *mgr)
{
   if (mgr->mt != NULL) {
      svsim_mt_destroy(mgr->mt);
      mgr->mt = NULL;
   }
   for (uint32_t i = 0; i < mgr->dly_heap_cnt; i++) {
      svsim_dslot_t *ds = mgr->dly_heap[i];
      ACLEAR(ds->nets);
      ACLEAR(ds->nbas);
      free(ds);
   }
   free(mgr->dly_heap);
   mgr->dly_heap = NULL;
   mgr->dly_heap_cnt = mgr->dly_heap_cap = 0;

   svsim_twheel_free(mgr);

   for (uint32_t i = 0; i < mgr->dly_pool_cnt; i++) {
      svsim_dslot_t *ds = mgr->dly_pool[i];
      ACLEAR(ds->nets);
      ACLEAR(ds->nbas);
      free(ds);
   }
   free(mgr->dly_pool);
   mgr->dly_pool = NULL;
   mgr->dly_pool_cnt = mgr->dly_pool_cap = 0;

   free(mgr->dly);
   mgr->dly = NULL;
   mgr->dly_cnt = mgr->dly_cap = 0;
   free(mgr->dly_vec);
   mgr->dly_vec = NULL;
   mgr->dly_vec_cnt = mgr->dly_vec_cap = 0;
   free(mgr->dly_ovf);
   mgr->dly_ovf = NULL;
   mgr->dly_ovf_cnt = mgr->dly_ovf_cap = mgr->dly_ovf_free = 0;
   mgr->dly_last_slot = NULL;
   mgr->dly_armed = false;
   mgr->dly_armed_when = 0;

   ACLEAR(mgr->dnba_due);
   if (mgr->dly_slot_map != NULL) {
      free(mgr->dly_slot_map);
      mgr->dly_slot_map = NULL;
      mgr->dly_slot_cap = 0;
      mgr->dly_slot_cnt = 0;
   }
}

////////////////////////////////////////////////////////////////////////////////
// Hosted NET and PATH stages (Step A / M2)

static inline uint8_t svsim_stage_read_bit(rt_svsim_mgr_t *mgr,
                                           uint32_t g, uint32_t msb_bit)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t bit = h->width - 1 - msb_bit;
   const uint32_t w = bit >> 6, sh = bit & 63;
   const uint64_t a = (net_a(mgr, g)[w] >> sh) & 1u;
   const uint64_t b = (h->flags & SVSIM_NET_TWO_STATE)
      ? 0u : ((net_b(mgr, g)[w] >> sh) & 1u);
   return (uint8_t)((b << 1) | a);
}

static inline uint8_t svsim_stage_read_bit0(rt_svsim_mgr_t *mgr,
                                            uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint64_t a = net_a(mgr, g)[0] & 1u;
   const uint64_t b = (h->flags & SVSIM_NET_TWO_STATE)
      ? 0u : (net_b(mgr, g)[0] & 1u);
   return (uint8_t)((b << 1) | a);
}

static inline void svsim_tc_note_pin(rt_svsim_mgr_t *mgr, uint32_t g,
                                     uint32_t pin_idx, uint8_t cur);

static __attribute__((noinline)) void svsim_mark_stage_net(rt_svsim_mgr_t *mgr, uint32_t g, svsim_hotrec_t *h, uint32_t aux)
{
   if (unlikely(!mgr->stages_inited))
      return;
   uint64_t now = 0;
   bool have_now = false;
   if (aux & SVSIM_HAUX_STAGE_SRC) {
      now = svsim_cur_now(mgr);
      have_now = true;
      const uint32_t slot = h->reserved;
      mgr->stage_src_last[slot] = now;
      if (unlikely(aux & SVSIM_HAUX_STAGE_STAMP)) {
         const uint32_t lo = mgr->stage_stamp_net_lo[slot];
         const uint32_t hi = mgr->stage_stamp_net_lo[slot + 1];
         if (lo < hi) {
            const uint8_t cur = svsim_stage_read_bit0(mgr, g);
            const uint8_t old = mgr->stage_src_prev[slot];
            mgr->stage_src_prev[slot] = cur;
            for (uint32_t k = lo; k < hi; k++) {
               const svsim_stage_stamp_ref_t *sr = &(mgr->stage_stamp_net_list[k]);
               if (pd_match_edge(sr->posedge != 0, old, cur))
                  mgr->stage_stamps[mgr->stage_stamp_lo[sr->stage_idx] + sr->stamp_idx]
                     = (int64_t)now;
            }
         }
      }
   }
   if ((aux & SVSIM_HAUX_STAGE_P) && !(aux & SVSIM_HAUX_STAGE_QUEUED)
       && likely(!mgr->in_reset)) {
      h->aux = (uint16_t)(aux | SVSIM_HAUX_STAGE_QUEUED);
      if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
         APUSH(svsim_tls_tile->stage_q, g);
      else
         APUSH(mgr->stage_q, g);
   }
   if (unlikely(aux & SVSIM_HAUX_TCHECK)) {
      const uint32_t pin_idx = mgr->tc_net_pin[g];
      const uint8_t cur = svsim_stage_read_bit0(mgr, g);
      svsim_tc_note_pin(mgr, g, pin_idx, cur);
   }
   if (unlikely(aux & SVSIM_HAUX_REPLAY_IN)) {
      const uint32_t slot = mgr->replay_in_slot[g];
      const uint8_t cur = svsim_stage_read_bit0(mgr, g);
      if (!have_now)
         now = svsim_cur_now(mgr);
      if (unlikely(now == 0 || mgr->in_reset || mgr->t0_pending)) {
         mgr->replay_in_cur[slot] = cur;
      }
      else if (cur != mgr->replay_in_cur[slot]) {
         if (mgr->replay_in_step[slot] != now) {
            mgr->replay_in_old[slot] = mgr->replay_in_cur[slot];
            mgr->replay_in_step[slot] = now;
         }
         mgr->replay_in_cur[slot] = cur;
         const uint32_t lo = mgr->replay_fan_lo[slot];
         const uint32_t hi = mgr->replay_fan_lo[slot + 1];
         for (uint32_t k = lo; k < hi; k++) {
            const svsim_replay_fan_t *rf = &(mgr->replay_fan[k]);
            svsim_replay_t *r = &(mgr->replays[rf->rep_idx]);
            if (r->last_step != now) {
               r->last_step = now;
               r->chg_mask = 0;
               r->depth_mask = 0;
            }
            r->chg_mask |= (uint8_t)(1u << rf->in_idx);
            r->depth_mask |= (uint8_t)(1u << rf->rank);
            if ((r->depth_mask & (r->depth_mask - 1)) != 0) {
               const uint32_t pg = r->p_g;
               svsim_hotrec_t *ph = &(mgr->hot[pg]);
               if ((ph->aux & SVSIM_HAUX_STAGE_P)
                   && !(ph->aux & SVSIM_HAUX_STAGE_QUEUED)) {
                  ph->aux |= SVSIM_HAUX_STAGE_QUEUED;
                  if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
                     APUSH(svsim_tls_tile->stage_q, pg);
                  else
                     APUSH(mgr->stage_q, pg);
               }
               else if (r->kstage_idx != SVSIM_NONE) {
                  APUSH(mgr->kstage_replay_q, rf->rep_idx);
                  if (mgr->stage_q.count == 0)
                     APUSH(mgr->stage_q, SVSIM_NONE);
               }
            }
         }
      }
   }
}

static void svsim_stage_eval_conds(rt_svsim_mgr_t *mgr,
                                   const svsim_stage_shape_t *sh,
                                   const uint32_t *srcs,
                                   uint8_t *enabled)
{
   const rt_path_shape_hdr_t *shdr = sh->shdr;
   for (uint32_t i = 0; i < shdr->npaths; i++) {
      const rt_path_shape_path_t *p = &(sh->paths[i]);
      switch (p->cond_kind) {
      case RT_PD_COND_NONE:
      case RT_PD_COND_IFNONE:
         enabled[i] = 1;
         break;
      case RT_PD_COND_BIT1:
         enabled[i] = (svsim_stage_read_bit0(mgr, srcs[p->cond_arg]) != 0);
         break;
      case RT_PD_COND_BIT0:
         enabled[i] = (svsim_stage_read_bit0(mgr, srcs[p->cond_arg]) != 1);
         break;
      case RT_PD_COND_AND: {
         uint8_t ok = 1;
         for (uint32_t l = 0; l < p->cond_arg; l++) {
            if (svsim_stage_read_bit0(mgr, srcs[p->cond_srcs[l]])
                == p->cond_invs[l]) {
               ok = 0;
               break;
            }
         }
         enabled[i] = ok;
         break;
      }
      default:
         should_not_reach_here();
      }
   }
   pd_eval_ifnone(shdr, sh->paths, sh->peers, enabled);
}

static inline bool svsim_call(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t mode);
static void svsim_flush_val1_to_arena(rt_svsim_mgr_t *mgr);
static void svsim_sync_val1_net(rt_svsim_mgr_t *mgr, uint32_t g);

static __attribute__((noinline, cold))
void svsim_replay_run_slice(rt_svsim_mgr_t *mgr, uint32_t slice_lo,
                            uint32_t slice_hi)
{
   for (uint32_t c = slice_lo; c < slice_hi; c++)
      svsim_call(mgr, mgr->replay_cones[c], SVSIM_MODE_EXACT);
}

static inline void svsim_replay_write_bit0(rt_svsim_mgr_t *mgr, uint32_t g,
                                           uint8_t v)
{
   net_a(mgr, g)[0] = v & 1u;
   if (!(mgr->hot[g].flags & SVSIM_NET_TWO_STATE))
      net_b(mgr, g)[0] = (v >> 1) & 1u;
   if (mgr->val1 != NULL)
      mgr->val1[mgr->hot[g].a_off] = v;
}

static __attribute__((noinline, cold))
uint8_t svsim_replay_eval_slice(rt_svsim_mgr_t *mgr, uint32_t slice_lo,
                                       uint32_t slice_hi, uint32_t out_g,
                                       const uint32_t *in_g, uint8_t nin,
                                       const uint8_t *vals)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   uint8_t saved[6];
   for (uint8_t i = 0; i < nin; i++) {
      saved[i] = svsim_stage_read_bit0(mgr, in_g[i]);
      svsim_replay_write_bit0(mgr, in_g[i], vals[i]);
   }

   const bool prev_probe = svsim_in_probe(mgr);
   if (unlikely(svsim_tls_tile != NULL))
      svsim_tls_in_probe = true;
   else {
      mgr->in_probe = true;
      svsim_update_mark_slow(mgr);
   }

   svsim_replay_run_slice(mgr, slice_lo, slice_hi);

   const uint8_t res = svsim_stage_read_bit0(mgr, out_g);

   for (uint8_t i = 0; i < nin; i++)
      svsim_replay_write_bit0(mgr, in_g[i], saved[i]);

   // Restore internal nets of the slice to their settled values
   svsim_replay_run_slice(mgr, slice_lo, slice_hi);

   if (unlikely(svsim_tls_tile != NULL))
      svsim_tls_in_probe = prev_probe;
   else {
      mgr->in_probe = prev_probe;
      svsim_update_mark_slow(mgr);
   }
   return res;
}

static __attribute__((noinline, cold))
void svsim_replay_probe(rt_svsim_mgr_t *mgr, uint32_t slice_lo,
                               uint32_t slice_hi, uint32_t out_g,
                               const uint32_t *in_g, uint8_t nin,
                               uint64_t *tab_a_out, uint64_t *tab_b_out)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   uint8_t saved[6];
   for (uint8_t i = 0; i < nin; i++)
      saved[i] = svsim_stage_read_bit0(mgr, in_g[i]);

   const bool prev_probe = svsim_in_probe(mgr);
   if (unlikely(svsim_tls_tile != NULL))
      svsim_tls_in_probe = true;
   else {
      mgr->in_probe = true;
      svsim_update_mark_slow(mgr);
   }

   uint64_t ta = 0, tb = 0;
   const uint32_t ncomb = 1u << nin;
   for (uint32_t idx = 0; idx < ncomb; idx++) {
      for (uint8_t i = 0; i < nin; i++)
         svsim_replay_write_bit0(mgr, in_g[i], (uint8_t)((idx >> i) & 1u));
      svsim_replay_run_slice(mgr, slice_lo, slice_hi);
      const uint8_t v = svsim_stage_read_bit0(mgr, out_g);
      if (v & 1u) ta |= UINT64_C(1) << idx;
      if (v & 2u) tb |= UINT64_C(1) << idx;
   }

   for (uint8_t i = 0; i < nin; i++)
      svsim_replay_write_bit0(mgr, in_g[i], saved[i]);
   svsim_replay_run_slice(mgr, slice_lo, slice_hi);

   if (unlikely(svsim_tls_tile != NULL))
      svsim_tls_in_probe = prev_probe;
   else {
      mgr->in_probe = prev_probe;
      svsim_update_mark_slow(mgr);
   }

   *tab_a_out = ta;
   *tab_b_out = tb;
}

static __attribute__((noinline, cold)) bool
svsim_t0_z2x_skip_delay(rt_svsim_mgr_t *mgr,
                        const rt_path_shape_hdr_t *shdr,
                        const uint32_t *srcs)
{
   // Net/interconnect stages always settle z->x immediately at time 0.
   // Module path stages bypass their delay at time 0 when no path source
   // has a known 0/1 value: uninitialized SDF chains, upstream stages,
   // and sequential UDP outputs (still z before time-0 settling) settle
   // immediately to x, whereas cells with a known 0/1 source keep their
   // IEEE 1800-2017 30.5.3 path delay (vlog_path_t0).
   if (shdr->kind == RT_PD_KIND_NET)
      return true;
   for (uint32_t i = 0; i < shdr->nsrcs; i++) {
      const uint32_t g = srcs[i];
      const uint32_t w = mgr->hot[g].width;
      for (uint32_t b = 0; b < w; b++) {
         if (svsim_stage_read_bit(mgr, g, b) < 2u)
            return false;
      }
   }
   return true;
}

static void svsim_stage_feed_1bit(rt_svsim_mgr_t *mgr, uint32_t s,
                                  uint64_t now, uint8_t nv)
{
   const svsim_stage_t *st = &(mgr->stages[s]);
   const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
   const rt_path_shape_hdr_t *shdr = sh->shdr;
   const uint32_t dly_base = mgr->stage_dly_base[s];
   uint8_t *prev = mgr->stage_prev + mgr->stage_prev_off[s];

   const uint8_t ov = prev[0];
   if (nv == ov)
      return;
   prev[0] = nv;

   if (likely(mgr->stage_fast != NULL && ((ov | nv) <= 1))) {
      const svsim_stage_fast_t *f = &(mgr->stage_fast[s]);
      if (likely(f->simple_2s)) {
         const int64_t d = nv ? f->d01 : f->d10;
         const int64_t r = nv ? f->r01 : f->r10;
         if (likely(f->is_net)) {
            if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
               svsim_tls_tile->st_stage_net++;
            else
               mgr->n_stage_cb_net++;
            svsim_delay_sched_at(mgr, dly_base, nv, now, d, r);
            return;
         }
         if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
            svsim_tls_tile->st_stage_path++;
         else
            mgr->n_stage_cb_path++;
         const uint64_t le = mgr->stage_src_last[f->src_slot];
         const int64_t age = (le <= now) ? (int64_t)(now - le) : INT64_MAX;
         const int64_t spent = (age == INT64_MAX) ? (int64_t)now : age;
         int64_t after = d > spent ? d - spent : 0;
         int64_t reject = r < after ? r : after;
         svsim_delay_sched_at(mgr, dly_base, nv, now, after, reject);
         return;
      }
   }

   const int tr = pd_trans_lut[ov][nv];
   if (shdr->kind == RT_PD_KIND_NET) {
      if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
         svsim_tls_tile->st_stage_net++;
      else
         mgr->n_stage_cb_net++;
      int64_t d, r;
      if (unlikely(now == 0) && ov == 2u && nv == 3u)
         d = r = 0;
      else
         pd_cval_entry_get(&(mgr->stage_vals), st->val_off, 0, tr, &d, &r);
      svsim_delay_sched_at(mgr, dly_base, nv, now, d, r);
      return;
   }

   if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
      svsim_tls_tile->st_stage_path++;
   else
      mgr->n_stage_cb_path++;
   const uint32_t *srcs = mgr->stage_srcs + mgr->stage_src_lo[s];
   uint8_t en_stack[64];
   uint8_t *enabled = NULL;
   if (shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE)) {
      enabled = (shdr->npaths <= 64) ? en_stack : xmalloc(shdr->npaths);
      svsim_stage_eval_conds(mgr, sh, srcs, enabled);
   }

   int64_t age_stack[64], st_stack[16];
   int64_t *src_ages = (shdr->nsrcs <= 64)
      ? age_stack : xmalloc_array(shdr->nsrcs, sizeof(int64_t));
   for (uint32_t i = 0; i < shdr->nsrcs; i++) {
      const uint32_t slot = mgr->stage_src_slot[srcs[i]];
      const uint64_t le = mgr->stage_src_last[slot];
      src_ages[i] = (le <= now) ? (int64_t)(now - le) : INT64_MAX;
   }

   int64_t *stamp_ages = (shdr->nstamps <= 16)
      ? st_stack : xmalloc_array(shdr->nstamps, sizeof(int64_t));
   const int64_t *stamps = mgr->stage_stamps + mgr->stage_stamp_lo[s];
   for (uint32_t i = 0; i < shdr->nstamps; i++)
      stamp_ages[i] = (stamps[i] < 0)
         ? INT64_MAX : (int64_t)now - stamps[i];

   int64_t after, reject;
   if (unlikely(now == 0) && ov == 2u && nv == 3u
       && svsim_t0_z2x_skip_delay(mgr, shdr, srcs)) {
      after = 0;
      reject = 0;
   }
   else
      pd_select_delay_impl(shdr, sh->insts, &(sh->bits[0]), true,
                           NULL, NULL, NULL, &(mgr->stage_vals), st->val_off,
                           enabled, src_ages, stamp_ages,
                           tr, now, &after, &reject);
   svsim_delay_sched_at(mgr, dly_base, nv, now, after, reject);

   if (enabled != NULL && enabled != en_stack) free(enabled);
   if (src_ages != age_stack) free(src_ages);
   if (stamp_ages != st_stack) free(stamp_ages);
}

static __attribute__((noinline, cold))
void svsim_eval_stage_replay(rt_svsim_mgr_t *mgr, uint32_t s,
                                    svsim_replay_t *r, uint64_t now,
                                    bool is_kstage)
{
   mgr->n_replays++;

   uint8_t old_v[6], new_v[6];
   uint8_t unk = 0;
   for (uint8_t i = 0; i < r->nin; i++) {
      const uint32_t g = r->in_g[i];
      const uint32_t slot = mgr->replay_in_slot[g];
      new_v[i] = svsim_stage_read_bit0(mgr, g);
      old_v[i] = (mgr->replay_in_step[slot] == now)
         ? mgr->replay_in_old[slot] : new_v[i];
      unk |= old_v[i] | new_v[i];
   }

   const bool use_lut = (r->probed != 2) && ((unk & 2u) == 0)
      && (mgr->nforced == 0);
   if (use_lut && !r->probed) {
      svsim_replay_probe(mgr, r->slice_lo, r->slice_hi, r->p_g,
                         r->in_g, r->nin, &(r->tab_a), &(r->tab_b));
      r->probed = 1;
   }

   if (is_kstage) {
      // Ensure kernel source signals have updated last_event == now before
      // feeding the kernel path stage.
      for (uint8_t i = 0; i < r->nin; i++) {
         const uint32_t g = r->in_g[i];
         const uint32_t slot = mgr->replay_in_slot[g];
         if (mgr->replay_in_step[slot] == now && mgr->nets[g].sig != NULL)
            svsim_publish_now(mgr, g);
      }
   }

   for (uint8_t d = 0; d < r->ndepths; d++) {
      if (!(r->depth_mask & (1u << d)))
         continue;
      uint8_t vd;
      if (use_lut) {
         uint32_t idx = 0;
         for (uint8_t i = 0; i < r->nin; i++) {
            const uint8_t vi = (r->in_rank[i] <= d) ? new_v[i] : old_v[i];
            idx |= (uint32_t)(vi & 1u) << i;
         }
         vd = (uint8_t)((((r->tab_b >> idx) & 1u) << 1)
                        | ((r->tab_a >> idx) & 1u));
      }
      else {
         uint8_t stage_v[6];
         for (uint8_t i = 0; i < r->nin; i++)
            stage_v[i] = (r->in_rank[i] <= d) ? new_v[i] : old_v[i];
         vd = svsim_replay_eval_slice(mgr, r->slice_lo, r->slice_hi, r->p_g,
                                      r->in_g, r->nin, stage_v);
      }

      if (is_kstage)
         model_path_stage_replay_val(mgr->model, r->kstage_idx, now, vd);
      else
         svsim_stage_feed_1bit(mgr, s, now, vd);
   }
}

static void svsim_eval_stage(rt_svsim_mgr_t *mgr, uint32_t s, uint64_t now)
{
   const svsim_stage_t *st = &(mgr->stages[s]);
   const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
   const rt_path_shape_hdr_t *shdr = sh->shdr;
   const uint32_t width = shdr->width;
   const uint32_t p_g = st->p_net;
   const uint32_t dly_base = mgr->stage_dly_base[s];
   uint8_t *prev = mgr->stage_prev + mgr->stage_prev_off[s];

   // Fast 1-bit path (the overwhelming common case)
   if (likely(width == 1)) {
      if (unlikely(mgr->replay_p_idx != NULL && mgr->replay_p_idx[p_g] != 0
                   && shdr->kind == RT_PD_KIND_PORT)) {
         svsim_replay_t *r = &(mgr->replays[mgr->replay_p_idx[p_g] - 1]);
         if (unlikely(r->last_step == now
                      && (r->depth_mask & (r->depth_mask - 1)) != 0
                      && !(mgr->hot[p_g].flags & SVSIM_NET_FORCED))) {
            svsim_eval_stage_replay(mgr, s, r, now, false);
            return;
         }
      }
      const uint8_t nv = svsim_stage_read_bit0(mgr, p_g);
      svsim_stage_feed_1bit(mgr, s, now, nv);
      return;
   }

   // General multi-bit vector stage
   uint32_t chg_idx_stack[64];
   uint8_t old_val_stack[64];
   uint32_t *chg_bits = (width <= 64)
      ? chg_idx_stack : xmalloc_array(width, sizeof(uint32_t));
   uint8_t *old_vals = (width <= 64)
      ? old_val_stack : xmalloc(width);
   uint32_t nchg = 0;

   for (uint32_t b = 0; b < width; b++) {
      const uint8_t nv = svsim_stage_read_bit(mgr, p_g, b);
      const uint8_t ov = prev[b];
      if (nv != ov) {
         prev[b] = nv;
         old_vals[nchg] = ov;
         chg_bits[nchg++] = b;
      }
   }

   if (nchg == 0) {
      if (chg_bits != chg_idx_stack) free(chg_bits);
      if (old_vals != old_val_stack) free(old_vals);
      return;
   }

   if (shdr->kind == RT_PD_KIND_NET) {
      mgr->n_stage_cb_net++;
      const bool all_full = !!(shdr->flags & RT_PD_SHAPE_ALL_FULL);
      for (uint32_t k = 0; k < nchg; k++) {
         const uint32_t b = chg_bits[k];
         const uint8_t ov = old_vals[k], nv = prev[b];
         const int tr = pd_trans_lut[ov][nv];
         const rt_path_bit_desc_t *bd = all_full ? &(sh->bits[0]) : &(sh->bits[b]);
         int64_t after, reject;
         if (unlikely(now == 0) && ov == 2u && nv == 3u) {
            after = 0;
            reject = 0;
         }
         else
            pd_select_delay_impl(shdr, sh->insts, bd, true,
                                 NULL, NULL, NULL, &(mgr->stage_vals), st->val_off,
                                 NULL, NULL, NULL, tr, now, &after, &reject);
         svsim_delay_sched_at(mgr, dly_base + b, nv, now, after, reject);
      }
      if (chg_bits != chg_idx_stack) free(chg_bits);
      if (old_vals != old_val_stack) free(old_vals);
      return;
   }

   mgr->n_stage_cb_path++;
   const uint32_t *srcs = mgr->stage_srcs + mgr->stage_src_lo[s];
   uint8_t en_stack[64];
   uint8_t *enabled = NULL;
   if (shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE)) {
      enabled = (shdr->npaths <= 64) ? en_stack : xmalloc(shdr->npaths);
      svsim_stage_eval_conds(mgr, sh, srcs, enabled);
   }

   int64_t age_stack[64], st_stack[16];
   int64_t *src_ages = (shdr->nsrcs <= 64)
      ? age_stack : xmalloc_array(shdr->nsrcs, sizeof(int64_t));
   for (uint32_t i = 0; i < shdr->nsrcs; i++) {
      const uint32_t slot = mgr->stage_src_slot[srcs[i]];
      const uint64_t le = mgr->stage_src_last[slot];
      src_ages[i] = (le <= now) ? (int64_t)(now - le) : INT64_MAX;
   }

   int64_t *stamp_ages = (shdr->nstamps <= 16)
      ? st_stack : xmalloc_array(shdr->nstamps, sizeof(int64_t));
   const int64_t *stamps = mgr->stage_stamps + mgr->stage_stamp_lo[s];
   for (uint32_t i = 0; i < shdr->nstamps; i++)
      stamp_ages[i] = (stamps[i] < 0)
         ? INT64_MAX : (int64_t)now - stamps[i];

   const uint32_t vflags = mgr->stage_vals.u32[st->val_off] & RT_PD_CV_FLAGS_MASK;
   const bool all_full = !!(shdr->flags & RT_PD_SHAPE_ALL_FULL);
   const bool hoist = all_full
      && !!(vflags & RT_PD_VALS_UNIFORM_TRANS)
      && !(vflags & RT_PD_VALS_PER_INST);

   if (hoist) {
      int64_t after, reject;
      pd_select_delay_impl(shdr, sh->insts, &(sh->bits[0]), true,
                           NULL, NULL, NULL, &(mgr->stage_vals), st->val_off,
                           enabled, src_ages, stamp_ages,
                           0, now, &after, &reject);
      if (unlikely(now == 0)
          && svsim_t0_z2x_skip_delay(mgr, shdr, srcs)) {
         for (uint32_t k = 0; k < nchg; k++) {
            const uint32_t b = chg_bits[k];
            if (old_vals[k] == 2u && prev[b] == 3u)
               svsim_delay_sched_at(mgr, dly_base + b, prev[b], now, 0, 0);
            else
               svsim_delay_sched_at(mgr, dly_base + b, prev[b], now, after, reject);
         }
      }
      else {
         for (uint32_t k = 0; k < nchg; k++) {
            const uint32_t b = chg_bits[k];
            svsim_delay_sched_at(mgr, dly_base + b, prev[b], now, after, reject);
         }
      }
   }
   else {
      for (uint32_t k = 0; k < nchg; k++) {
         const uint32_t b = chg_bits[k];
         const uint8_t ov = old_vals[k], nv = prev[b];
         const int tr = pd_trans_lut[ov][nv];
         const rt_path_bit_desc_t *bd = all_full ? &(sh->bits[0]) : &(sh->bits[b]);
         int64_t after, reject;
         if (unlikely(now == 0) && ov == 2u && nv == 3u
             && svsim_t0_z2x_skip_delay(mgr, shdr, srcs)) {
            after = 0;
            reject = 0;
         }
         else
            pd_select_delay_impl(shdr, sh->insts, bd, true,
                                 NULL, NULL, NULL, &(mgr->stage_vals), st->val_off,
                                 enabled, src_ages, stamp_ages,
                                 tr, now, &after, &reject);
         svsim_delay_sched_at(mgr, dly_base + b, nv, now, after, reject);
      }
   }

   if (chg_bits != chg_idx_stack) free(chg_bits);
   if (old_vals != old_val_stack) free(old_vals);
   if (enabled != NULL && enabled != en_stack) free(enabled);
   if (src_ages != age_stack) free(src_ages);
   if (stamp_ages != st_stack) free(stamp_ages);
}

static void svsim_flush_stages(rt_svsim_mgr_t *mgr, uint64_t now)
{
   if (mgr->stage_q.count == 0)
      return;

   // Snapshot current queue so after==0 stores that enqueue downstream stage
   // nets are processed on the next iteration cleanly.
   uint32_t q_stack[64];
   const uint32_t nq = mgr->stage_q.count;
   uint32_t *q = (nq <= 64) ? q_stack : xmalloc_array(nq, sizeof(uint32_t));
   memcpy(q, mgr->stage_q.items, nq * sizeof(uint32_t));
   mgr->stage_q.count = 0;

   for (uint32_t i = 0; i < nq; i++) {
      if (q[i] != SVSIM_NONE)
         mgr->hot[q[i]].aux &= ~SVSIM_HAUX_STAGE_QUEUED;
   }

   // Evaluate all hosted stages whose P net changed in this slot (source
   // timestamps and edge stamps were already updated on mark).
   for (uint32_t i = 0; i < nq; i++) {
      const uint32_t g = q[i];
      if (g == SVSIM_NONE || !(mgr->hot[g].aux & SVSIM_HAUX_STAGE_P))
         continue;
      const uint32_t lo = mgr->stage_p_lo[g];
      const uint32_t hi = mgr->stage_p_lo[g + 1];
      for (uint32_t k = lo; k < hi; k++) {
         const uint32_t s = mgr->stage_p_list[k];
         const svsim_stage_fast_t *f =
            mgr->stage_fast != NULL ? &(mgr->stage_fast[s]) : NULL;
         if (likely(mgr->mt == NULL && f != NULL && f->simple_2s
                    && f->is_net)) {
            const svsim_stage_t *st = &(mgr->stages[s]);
            const uint32_t prev_off = mgr->stage_prev_off[s];
            const uint8_t nv = svsim_stage_read_bit0(mgr, st->p_net);
            const uint8_t ov = mgr->stage_prev[prev_off];
            if (nv == ov)
               continue;
            if (unlikely((ov | nv) > 1u)) {
               svsim_eval_stage(mgr, s, now);
               continue;
            }
            mgr->stage_prev[prev_off] = nv;
            mgr->n_stage_cb_net++;
            const int64_t d = nv ? (int64_t)f->d01 : (int64_t)f->d10;
            if (likely(d > 0)) {
               const uint32_t dq = mgr->stage_dly_base[s];
               svsim_delay_t *dly = &(mgr->dly[dq]);
               if (likely(!(dly->flags & SVSIM_DLY_VALID))) {
                  if ((dly->flags & SVSIM_DLY_DRIVEN)
                      && nv == dly->drv_bits)
                     continue;
                  const uint64_t when = now + (uint64_t)d;
                  dly->due   = when;
                  dly->bits  = nv;
                  dly->flags |= SVSIM_DLY_VALID;
                  mgr->n_dly_sched++;
                  if (mgr->dly_max_depth < 1)
                     mgr->dly_max_depth = 1;
                  svsim_dslot_t *ds = svsim_dslot_get(mgr, when, now);
                  svsim_dslot_push_net(mgr, ds, dq);
                  continue;
               }
            }
            const int64_t r = nv ? (int64_t)f->r01 : (int64_t)f->r10;
            svsim_delay_sched_at(mgr, mgr->stage_dly_base[s], nv, now, d, r);
            continue;
         }
         svsim_eval_stage(mgr, s, now);
      }
   }

   if (q != q_stack)
      free(q);
}

static bool svsim_settle_l0_any(rt_svsim_mgr_t *mgr, bool finishing);

static __attribute__((noinline, cold))
void svsim_flush_kstage_replays(rt_svsim_mgr_t *mgr, uint64_t now)
{
   if (mgr->kstage_replay_q.count == 0)
      return;
   const uint32_t nq = mgr->kstage_replay_q.count;
   uint32_t q_stack[32];
   uint32_t *q = (nq <= 32) ? q_stack : xmalloc_array(nq, sizeof(uint32_t));
   memcpy(q, mgr->kstage_replay_q.items, nq * sizeof(uint32_t));
   mgr->kstage_replay_q.count = 0;

   for (uint32_t i = 0; i < nq; i++) {
      svsim_replay_t *r = &(mgr->replays[q[i]]);
      if (r->last_step == now && (r->depth_mask & (r->depth_mask - 1)) != 0
          && r->kstage_idx != SVSIM_NONE
          && !(mgr->hot[r->p_g].flags & SVSIM_NET_FORCED)) {
         svsim_eval_stage_replay(mgr, 0, r, now, true);
         r->depth_mask = 0;   // Dedup within the same slot flush
      }
   }
   if (q != q_stack)
      free(q);
}

static __attribute__((noinline, cold))
bool svsim_flush_stages_loop(rt_svsim_mgr_t *mgr, bool finishing)
{
   const uint64_t now = mgr->model != NULL ? model_now(mgr->model, NULL) : 0;
   unsigned passes = 0;
   while (mgr->stage_q.count > 0 || mgr->kstage_replay_q.count > 0) {
      svsim_flush_stages(mgr, now);
      svsim_flush_kstage_replays(mgr, now);
      if (mgr->l0.hdr->lo < mgr->l0.nw) {
         if (svsim_count_pass(mgr, &passes))
            return false;
         if (!svsim_settle_l0_any(mgr, finishing))
            return false;
      }
   }
   return true;
}

static void svsim_ksrc_watch_cb(uint64_t now, rt_signal_t *signal,
                                rt_watch_t *watch, void *user)
{
   svsim_ksrc_t *ks = user;
   rt_svsim_mgr_t *mgr = ks->mgr;
   if (unlikely(!mgr->stages_inited))
      return;

   uint8_t *prev = mgr->ksrc_prev + ks->prev_off;
   const uint32_t width = ks->width;
   bool any_after0 = false;

   if (likely(width == 1)) {
      const uint8_t nv = signal->shared.data[ks->offset] & 3u;
      const uint8_t ov = prev[0];
      if (nv == ov)
         return;
      prev[0] = nv;
      const int tr = pd_trans_lut[ov][nv];
      const uint64_t before_a0 = mgr->n_dly_after0;

      if (unlikely(now == 0) && ov == 2u && nv == 3u) {
         for (uint32_t i = ks->st_lo; i < ks->st_hi; i++) {
            const uint32_t s = mgr->ksrc_stages[i];
            mgr->n_stage_cb_net++;
            svsim_delay_sched_at(mgr, mgr->stage_dly_base[s], nv, now, 0, 0);
         }
      }
      else {
         for (uint32_t i = ks->st_lo; i < ks->st_hi; i++) {
            const uint32_t s = mgr->ksrc_stages[i];
            const svsim_stage_t *st = &(mgr->stages[s]);
            mgr->n_stage_cb_net++;
            int64_t d, r;
            pd_cval_entry_get(&(mgr->stage_vals), st->val_off, 0, tr, &d, &r);
            svsim_delay_sched_at(mgr, mgr->stage_dly_base[s], nv, now, d, r);
         }
      }
      any_after0 = (mgr->n_dly_after0 != before_a0);
   }
   else {
      const uint8_t *pdata = signal->shared.data + ks->offset;
      const uint64_t before_a0 = mgr->n_dly_after0;
      for (uint32_t b = 0; b < width; b++) {
         const uint8_t nv = pdata[b] & 3u;
         const uint8_t ov = prev[b];
         if (nv == ov)
            continue;
         prev[b] = nv;
         if (unlikely(now == 0) && ov == 2u && nv == 3u) {
            for (uint32_t i = ks->st_lo; i < ks->st_hi; i++) {
               const uint32_t s = mgr->ksrc_stages[i];
               svsim_delay_sched_at(mgr, mgr->stage_dly_base[s] + b, nv, now, 0, 0);
            }
            continue;
         }
         const int tr = pd_trans_lut[ov][nv];
         for (uint32_t i = ks->st_lo; i < ks->st_hi; i++) {
            const uint32_t s = mgr->ksrc_stages[i];
            const svsim_stage_t *st = &(mgr->stages[s]);
            const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
            const bool all_full = !!(sh->shdr->flags & RT_PD_SHAPE_ALL_FULL);
            const rt_path_bit_desc_t *bd =
               all_full ? &(sh->bits[0]) : &(sh->bits[b]);
            int64_t d, r;
            pd_select_delay_impl(sh->shdr, sh->insts, bd, true,
                                 NULL, NULL, NULL, &(mgr->stage_vals),
                                 st->val_off, NULL, NULL, NULL,
                                 tr, now, &d, &r);
            svsim_delay_sched_at(mgr, mgr->stage_dly_base[s] + b, nv, now, d, r);
         }
      }
      mgr->n_stage_cb_net += (ks->st_hi - ks->st_lo);
      any_after0 = (mgr->n_dly_after0 != before_a0);
   }

   if (any_after0 && mgr->model != NULL)
      svsim_after_ingress(mgr, model_blocking_update(mgr->model));
}

static uint32_t svsim_find_exact_net(const rt_svsim_mgr_t *mgr,
                                     const rt_signal_t *sig,
                                     uint32_t offset, uint32_t width)
{
   if (sig == NULL || mgr->sig_map == NULL)
      return SVSIM_NONE;
   FOR_SIG_NETS(mgr, sig, g) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (n->nelems == 1 && n->sig_off == (int32_t)offset && h->width == width)
         return g;
   }
   return SVSIM_NONE;
}

static uint32_t svsim_dly_alloc_vec(rt_svsim_mgr_t *mgr, uint32_t g,
                                    uint32_t width)
{
   if (width == 1)
      return g;
   svsim_dly_ensure(mgr, mgr->nnets + mgr->dly_vec_cnt + width);
   const uint32_t base = mgr->nnets + mgr->dly_vec_cnt;
   if (mgr->dly_vec_cnt + width > mgr->dly_vec_cap) {
      uint32_t ncap = MAX(mgr->dly_vec_cap * 2, 64u);
      while (ncap < mgr->dly_vec_cnt + width)
         ncap *= 2;
      mgr->dly_vec = xrealloc_array(mgr->dly_vec, ncap, sizeof(svsim_dly_vec_t));
      mgr->dly_vec_cap = ncap;
   }
   for (uint32_t b = 0; b < width; b++) {
      mgr->dly_vec[mgr->dly_vec_cnt++] = (svsim_dly_vec_t){
         .net = g,
         .bit = width - 1 - b,   // MSB-first b -> svsim LSB-first bit
      };
   }
   mgr->dly_cnt = mgr->nnets + mgr->dly_vec_cnt;
   return base;
}

static uint32_t svsim_dly_alloc_sig(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                                    uint32_t sig_off, uint32_t width)
{
   svsim_dly_ensure(mgr, mgr->nnets + mgr->dly_vec_cnt + width);
   const uint32_t base = mgr->nnets + mgr->dly_vec_cnt;
   if (mgr->dly_vec_cnt + width > mgr->dly_vec_cap) {
      uint32_t ncap = MAX(mgr->dly_vec_cap * 2, 64u);
      while (ncap < mgr->dly_vec_cnt + width)
         ncap *= 2;
      mgr->dly_vec = xrealloc_array(mgr->dly_vec, ncap, sizeof(svsim_dly_vec_t));
      mgr->dly_vec_cap = ncap;
   }
   const uint8_t dep = svsim_kernel_observed(sig) ? 1u : 0u;
   for (uint32_t b = 0; b < width; b++) {
      const uint32_t boff = sig_off + b;
      uint32_t g_found = SVSIM_NONE;
      uint32_t bit_found = 0;
      if (mgr->sig_map != NULL) {
         FOR_SIG_NETS(mgr, sig, o) {
            const svsim_net_t *on = &(mgr->nets[o]);
            const svsim_hotrec_t *oh = &(mgr->hot[o]);
            if (on->nelems == 1 && (int32_t)boff >= on->sig_off
                && (int32_t)boff < on->sig_off + (int32_t)oh->width) {
               g_found = o;
               bit_found = oh->width - 1 - (boff - (uint32_t)on->sig_off);
               break;
            }
         }
      }
      mgr->dly_vec[mgr->dly_vec_cnt++] = (svsim_dly_vec_t){
         .net     = g_found,
         .bit     = bit_found,
         .sig     = sig,
         .sig_off = boff,
         .deposit = dep,
      };
   }
   mgr->dly_cnt = mgr->nnets + mgr->dly_vec_cnt;
   return base;
}

static void svsim_build_replays(rt_model_t *m, rt_svsim_mgr_t *mgr);

static void svsim_build_stage_fast(rt_svsim_mgr_t *mgr)
{
   if (mgr->nstages == 0)
      return;
   mgr->stage_fast = xcalloc_array(mgr->nstages, sizeof(svsim_stage_fast_t));

   const int tr01 = pd_trans_lut[0][1];
   const int tr10 = pd_trans_lut[1][0];

   for (uint32_t s = 0; s < mgr->nstages; s++) {
      const svsim_stage_t *st = &(mgr->stages[s]);
      const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
      const rt_path_shape_hdr_t *shdr = sh->shdr;
      if (shdr->width != 1
          || (shdr->flags & (RT_PD_SHAPE_HAS_COND | RT_PD_SHAPE_HAS_IFNONE
                             | RT_PD_SHAPE_HAS_STAMPS)))
         continue;

      const bool is_net = shdr->kind == RT_PD_KIND_NET;
      const bool is_port = shdr->kind == RT_PD_KIND_PORT;
      if (!is_net && !is_port)
         continue;
      const rt_path_bit_desc_t *bd =
         (shdr->flags & RT_PD_SHAPE_ALL_FULL) ? &(sh->bits[0]) : &(sh->bits[0]);
      if (bd->count > 1)
         continue;

      const uint32_t p_g = st->p_net & ~SVSIM_STAGE_P_KSRC;
      if (!(st->p_net & SVSIM_STAGE_P_KSRC) && mgr->replay_p_idx != NULL
          && p_g < mgr->nnets && mgr->replay_p_idx[p_g] != 0)
         continue;

      uint32_t src_slot = 0;
      if (is_port) {
         if (shdr->npaths != 1 || shdr->nsrcs != 1 || shdr->nstamps != 0
             || shdr->ninsts != 1 || mgr->stage_src_slot == NULL)
            continue;
         const uint32_t sg = mgr->stage_srcs[mgr->stage_src_lo[s]];
         src_slot = mgr->stage_src_slot[sg];
         if (src_slot == SVSIM_NONE)
            continue;
      }

      int64_t src_ages[1] = { 0 };
      int64_t d01, r01, d10, r10;
      if (is_net) {
         pd_select_delay_impl(shdr, sh->insts, bd, true,
                              NULL, NULL, NULL, &(mgr->stage_vals),
                              st->val_off, NULL, NULL, NULL, tr01, 0,
                              &d01, &r01);
         pd_select_delay_impl(shdr, sh->insts, bd, true,
                              NULL, NULL, NULL, &(mgr->stage_vals),
                              st->val_off, NULL, NULL, NULL, tr10, 0,
                              &d10, &r10);
      }
      else {
         pd_select_delay_impl(shdr, sh->insts, bd, true,
                              NULL, NULL, NULL, &(mgr->stage_vals),
                              st->val_off, NULL, src_ages, NULL, tr01, 0,
                              &d01, &r01);
         pd_select_delay_impl(shdr, sh->insts, bd, true,
                              NULL, NULL, NULL, &(mgr->stage_vals),
                              st->val_off, NULL, src_ages, NULL, tr10, 0,
                              &d10, &r10);
      }
      if (d01 < 0 || d10 < 0 || r01 < 0 || r10 < 0
          || d01 > UINT32_MAX || d10 > UINT32_MAX
          || r01 > UINT32_MAX || r10 > UINT32_MAX)
         continue;

      svsim_stage_fast_t *f = &(mgr->stage_fast[s]);
      f->d01 = (uint32_t)d01;
      f->d10 = (uint32_t)d10;
      f->r01 = (uint32_t)r01;
      f->r10 = (uint32_t)r10;
      f->src_slot = src_slot;
      f->simple_2s = 1;
      f->is_net = is_net ? 1 : 0;
   }
}

static void svsim_mark_kernel_stage_nets(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                         uint32_t i)
{
   rt_path_stage_info_t info;
   model_path_stage_info(m, i, &info);
   const uint32_t pg = svsim_find_exact_net(mgr, info.port_sig,
                                            info.port_offset, info.shdr->width);
   if (pg != SVSIM_NONE)
      mgr->hot[pg].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
   const uint32_t dg = svsim_find_exact_net(mgr, info.dst_sig,
                                            info.dst_offset, info.dst_count);
   if (dg != SVSIM_NONE)
      mgr->hot[dg].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
   if (info.shdr->kind == RT_PD_KIND_PORT) {
      for (uint32_t s = 0; s < info.shdr->nsrcs; s++) {
         rt_signal_t *ssig = NULL;
         uint32_t soff = 0, scnt = 0;
         model_path_stage_src_info(m, i, s, &ssig, &soff, &scnt, NULL);
         const uint32_t sg = svsim_find_exact_net(mgr, ssig, soff, scnt);
         if (sg != SVSIM_NONE)
            mgr->hot[sg].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
      }
   }
}

void rt_svsim_adopt_stages(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || m == NULL)
      return;

   if (!mgr->pre_finished && !mgr->finished) {
      svsim_finish(mgr);
      mgr->pre_finished = true;
   }

   const uint32_t total = model_path_stage_count(m);
   if (total == 0) {
      svsim_build_replays(m, mgr);
      return;
   }

   if (!mgr->stage_on) {
      for (uint32_t i = 0; i < total; i++) {
         model_path_stage_attach_kernel(m, i);
         svsim_mark_kernel_stage_nets(m, mgr, i);
      }
      svsim_build_replays(m, mgr);
      return;
   }

   // Pass 1: qualify stages and claim destinations so downstream NET stages
   // see upstream hosted PATH destinations as svsim-driven.
   uint8_t *qual = xcalloc(total);
   uint32_t *cand_dst = xmalloc_array(total, sizeof(uint32_t));
   uint32_t *cand_p   = xmalloc_array(total, sizeof(uint32_t));
   hash_t *claimed_sigs = hash_new(64);
   uint32_t nqual = 0;
   uint32_t r_thunk = 0, r_err = 0, r_mdst = 0, r_sole = 0, r_kproc = 0;
   uint32_t r_pack = 0, r_dmiss = 0, r_dflg = 0, r_pmiss = 0, r_pkdrv = 0;
   uint32_t r_smiss = 0;

   for (uint32_t i = 0; i < total; i++) {
      rt_path_stage_info_t info;
      model_path_stage_info(m, i, &info);
      const rt_path_shape_hdr_t *shdr = info.shdr;

      if (shdr->n_thunk_conds > 0) { r_thunk++; continue; }
      if (info.has_error_ne_reject || info.has_uid) { r_err++; continue; }
      if (shdr->ndsts != 1 || shdr->width == 0) { r_mdst++; continue; }
      if (!info.dst_sole_driver) { r_sole++; continue; }
      if (info.dst_has_kproc) { r_kproc++; continue; }
      if ((info.port_sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC))
          || (info.dst_sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC))) {
         r_pack++;
         continue;
      }

      const uint32_t dst_g = svsim_find_exact_net(mgr, info.dst_sig,
                                                  info.dst_offset,
                                                  info.dst_count);
      if (dst_g != SVSIM_NONE) {
         const svsim_hotrec_t *dh = &(mgr->hot[dst_g]);
         if (dh->written || (dh->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN))
             || (dh->flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM
                              | SVSIM_NET_FORCED | SVSIM_NET_GLITCH))
             || (dh->aux & SVSIM_HAUX_STAGE_DST)) {
            r_dflg++;
            continue;
         }
      }
      else {
         // Direct-signal / sub-slice destination mode: all overlapping svsim
         // nets on dst_sig must be completely contained, unclaimed, and safe.
         if (hash_get(claimed_sigs, info.dst_sig) != NULL) {
            r_dflg++;
            continue;
         }
         bool sub_ok = true;
         uint32_t nsub = 0;
         if (mgr->sig_map != NULL) {
            const int32_t d_lo = (int32_t)info.dst_offset;
            const int32_t d_hi = d_lo + (int32_t)info.dst_count;
            FOR_SIG_NETS(mgr, info.dst_sig, o) {
               const svsim_net_t *on = &(mgr->nets[o]);
               const svsim_hotrec_t *oh = &(mgr->hot[o]);
               const int32_t o_lo = on->sig_off;
               const int32_t o_hi = o_lo + (int32_t)(oh->width * on->nelems);
               if (o_hi <= d_lo || o_lo >= d_hi)
                  continue;
               if (on->nelems != 1 || o_lo < d_lo || o_hi > d_hi
                   || oh->written
                   || (oh->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN))
                   || (oh->flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM
                                    | SVSIM_NET_FORCED | SVSIM_NET_GLITCH))
                   || (oh->aux & SVSIM_HAUX_STAGE_DST)) {
                  sub_ok = false;
                  break;
               }
               nsub++;
            }
         }
         if (!sub_ok || nsub == 0) {
            if (!sub_ok) r_dflg++; else r_dmiss++;
            continue;
         }
      }

      const uint32_t p_g = svsim_find_exact_net(mgr, info.port_sig,
                                                info.port_offset, shdr->width);
      if (shdr->kind == RT_PD_KIND_PORT) {
         if (p_g == SVSIM_NONE) { r_pmiss++; continue; }
         const svsim_hotrec_t *ph = &(mgr->hot[p_g]);
         if (!(ph->written || (ph->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN)))
             || (ph->flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM))) {
            r_pkdrv++;
            continue;
         }

         bool srcs_ok = true;
         for (uint32_t s = 0; s < shdr->nsrcs; s++) {
            rt_signal_t *ssig = NULL;
            uint32_t soff = 0, scnt = 0;
            model_path_stage_src_info(m, i, s, &ssig, &soff, &scnt, NULL);
            if (ssig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC)) {
               srcs_ok = false;
               break;
            }
            const uint32_t sg = svsim_find_exact_net(mgr, ssig, soff, scnt);
            if (sg == SVSIM_NONE || (mgr->hot[sg].flags & SVSIM_NET_MEM)) {
               srcs_ok = false;
               break;
            }
         }
         for (uint32_t st = 0; srcs_ok && st < shdr->nstamps; st++) {
            if (info.stamps_desc[st].is_vhdl)
               srcs_ok = false;
         }
         if (!srcs_ok) { r_smiss++; continue; }
      }
      else {
         // RT_PD_KIND_NET: P may be svsim-driven OR a kernel signal (ksrc hub)
         if (p_g != SVSIM_NONE
             && (mgr->hot[p_g].flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM))) {
            r_pkdrv++;
            continue;
         }
      }

      qual[i] = 1;
      cand_dst[i] = dst_g;
      cand_p[i] = p_g;
      if (dst_g != SVSIM_NONE) {
         mgr->hot[dst_g].written = 1;
         mgr->hot[dst_g].aux |= SVSIM_HAUX_STAGE_DST;
         if (mgr->nets[dst_g].inst == UINT32_MAX) {
            rt_signal_t *dsig = mgr->nets[dst_g].sig;
            if (dsig != NULL) {
               dsig->shared.flags |= SIG_F_ISLAND | SIG_F_SVSIM;
               if (svsim_kernel_observed(dsig))
                  mgr->hot[dst_g].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
            }
         }
      }
      else {
         hash_put(claimed_sigs, info.dst_sig, (void *)(uintptr_t)1);
         if (mgr->sig_map != NULL) {
            const int32_t d_lo = (int32_t)info.dst_offset;
            const int32_t d_hi = d_lo + (int32_t)info.dst_count;
            FOR_SIG_NETS(mgr, info.dst_sig, o) {
               const svsim_net_t *on = &(mgr->nets[o]);
               const svsim_hotrec_t *oh = &(mgr->hot[o]);
               const int32_t o_lo = on->sig_off;
               const int32_t o_hi = o_lo + (int32_t)oh->width;
               if (o_lo >= d_lo && o_hi <= d_hi) {
                  mgr->hot[o].written = 1;
                  mgr->hot[o].aux |= SVSIM_HAUX_STAGE_DST;
               }
            }
         }
      }
      nqual++;
   }
   hash_free(claimed_sigs);

   if (mgr->s0_stats != NULL)
      fprintf(stderr, "SVSIM-RT: adopt total=%u hosted=%u rej=[thunk=%u err=%u"
              " mdst=%u sole=%u kproc=%u pack=%u dmiss=%u dflg=%u pmiss=%u"
              " pkdrv=%u smiss=%u]\n",
              total, nqual, r_thunk, r_err, r_mdst, r_sole, r_kproc,
              r_pack, r_dmiss, r_dflg, r_pmiss, r_pkdrv, r_smiss);

   if (nqual == 0) {
      free(qual);
      free(cand_dst);
      free(cand_p);
      for (uint32_t i = 0; i < total; i++) {
         model_path_stage_attach_kernel(m, i);
         svsim_mark_kernel_stage_nets(m, mgr, i);
      }
      svsim_build_replays(m, mgr);
      return;
   }

   // Pass 2: materialize compact 16-byte stage records, deduplicated shapes,
   // compact value blob, ksrc hubs, and source/stamp CSR tables.
   mgr->nstages = nqual;
   mgr->stages = xcalloc_array(nqual, sizeof(svsim_stage_t));
   mgr->stage_dly_base = xcalloc_array(nqual, sizeof(uint32_t));
   mgr->stage_prev_off = xcalloc_array(nqual, sizeof(uint32_t));
   mgr->stage_src_lo = xcalloc_array(nqual, sizeof(uint32_t));
   mgr->stage_stamp_lo = xcalloc_array(nqual, sizeof(uint32_t));
   mgr->stage_dst_idx = xcalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));

   hash_t *shape_map = hash_new(64);
   A(svsim_stage_shape_t) shapes = AINIT;
   A(uint32_t) all_srcs = AINIT;
   A(int64_t) all_stamps = AINIT;
   uint32_t prev_bytes = 0;

   // Deduplicate kernel-source hubs by (sig, offset, width)
   hash_t *ksrc_map = hash_new(64);
   A(svsim_ksrc_t) ksrc_list = AINIT;
   uint32_t *stage_ksrc = xmalloc_array(nqual, sizeof(uint32_t));
   uint32_t ksrc_prev_bytes = 0;

   uint32_t *p_cnt = xcalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));
   uint32_t si = 0;

   for (uint32_t i = 0; i < total; i++) {
      if (!qual[i]) {
         model_path_stage_attach_kernel(m, i);
         // If a non-hosted kernel PATH stage reads a source net driven by a
         // hosted svsim stage or svsim cone, publish that source net so its
         // kernel signal's last_event stays current for pd_src_last_event.
         rt_path_stage_info_t kinfo;
         model_path_stage_info(m, i, &kinfo);
         const uint32_t kpg = svsim_find_exact_net(mgr, kinfo.port_sig,
                                                   kinfo.port_offset,
                                                   kinfo.shdr->width);
         if (kpg != SVSIM_NONE)
            mgr->hot[kpg].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
         const uint32_t kdg = svsim_find_exact_net(mgr, kinfo.dst_sig,
                                                   kinfo.dst_offset,
                                                   kinfo.dst_count);
         if (kdg != SVSIM_NONE)
            mgr->hot[kdg].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
         if (kinfo.shdr->kind == RT_PD_KIND_PORT) {
            for (uint32_t s = 0; s < kinfo.shdr->nsrcs; s++) {
               rt_signal_t *ssig = NULL;
               uint32_t soff = 0, scnt = 0;
               model_path_stage_src_info(m, i, s, &ssig, &soff, &scnt, NULL);
               const uint32_t sg = svsim_find_exact_net(mgr, ssig, soff, scnt);
               if (sg != SVSIM_NONE
                   && (mgr->hot[sg].written
                       || (mgr->hot[sg].slink_in
                           & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN))
                       || (mgr->hot[sg].aux & SVSIM_HAUX_STAGE_DST)))
                  mgr->hot[sg].flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
            }
         }
         continue;
      }

      rt_path_stage_info_t info;
      model_path_stage_info(m, i, &info);
      const rt_path_shape_hdr_t *shdr = info.shdr;
      const uint32_t dst_g = cand_dst[i];
      uint32_t p_g = cand_p[i];

      // Deduplicate shape pointer
      void *sfound = hash_get(shape_map, shdr);
      uint32_t sh_idx;
      if (sfound != NULL)
         sh_idx = (uint32_t)((uintptr_t)sfound - 1);
      else {
         sh_idx = shapes.count;
         svsim_stage_shape_t ss = {
            .shdr        = info.shdr,
            .paths       = info.paths,
            .stamps_desc = info.stamps_desc,
            .bits        = info.bits,
            .insts       = info.insts,
            .peers       = info.peers,
         };
         APUSH(shapes, ss);
         hash_put(shape_map, shdr, (void *)(uintptr_t)(sh_idx + 1));
      }

      // Pack value slice into compact design value blob
      const uint32_t val_off = info.cval_pool != NULL
         ? pd_cval_copy_slice(&(mgr->stage_vals), info.cval_pool, info.cval_off)
         : pd_cval_pack(&(mgr->stage_vals), info.vhdr,
                        info.ventries, info.vpool);

      const uint32_t dly_base = (dst_g != SVSIM_NONE)
         ? svsim_dly_alloc_vec(mgr, dst_g, shdr->width)
         : svsim_dly_alloc_sig(mgr, info.dst_sig, info.dst_offset, shdr->width);
      mgr->stage_dly_base[si] = dly_base;
      if (dst_g != SVSIM_NONE)
         mgr->stage_dst_idx[dst_g] = si + 1;

      bool use_ksrc = false;
      if (shdr->kind == RT_PD_KIND_NET) {
         mgr->nstages_net++;
         if (p_g == SVSIM_NONE
             || !(mgr->hot[p_g].written
                  || (mgr->hot[p_g].slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN))))
            use_ksrc = true;
      }
      else
         mgr->nstages_path++;

      if (use_ksrc) {
         // Find or create ksrc hub for (port_sig, port_offset, width)
         uint32_t kidx = SVSIM_NONE;
         void *khead = hash_get(ksrc_map, info.port_sig);
         if (khead != NULL) {
            for (uint32_t k = (uint32_t)((uintptr_t)khead - 1);
                 k < ksrc_list.count; k++) {
               if (ksrc_list.items[k].sig == info.port_sig
                   && ksrc_list.items[k].offset == info.port_offset
                   && ksrc_list.items[k].width == shdr->width) {
                  kidx = k;
                  break;
               }
            }
         }
         if (kidx == SVSIM_NONE) {
            kidx = ksrc_list.count;
            svsim_ksrc_t ks = {
               .mgr      = mgr,
               .sig      = info.port_sig,
               .offset   = info.port_offset,
               .width    = shdr->width,
               .prev_off = ksrc_prev_bytes,
            };
            ksrc_prev_bytes += shdr->width;
            APUSH(ksrc_list, ks);
            if (khead == NULL)
               hash_put(ksrc_map, info.port_sig, (void *)(uintptr_t)(kidx + 1));
         }
         stage_ksrc[si] = kidx;
         mgr->stages[si] = (svsim_stage_t){
            .p_net     = kidx | SVSIM_STAGE_P_KSRC,
            .dst_net   = dst_g,
            .shape_idx = sh_idx,
            .val_off   = val_off,
         };
      }
      else {
         stage_ksrc[si] = SVSIM_NONE;
         mgr->stage_prev_off[si] = prev_bytes;
         prev_bytes += shdr->width;
         mgr->hot[p_g].flags |= SVSIM_NET_CC_IN;
         mgr->hot[p_g].aux |= SVSIM_HAUX_STAGE_P;
         p_cnt[p_g]++;
         mgr->stages[si] = (svsim_stage_t){
            .p_net     = p_g,
            .dst_net   = dst_g,
            .shape_idx = sh_idx,
            .val_off   = val_off,
         };
      }

      mgr->stage_src_lo[si] = all_srcs.count;
      mgr->stage_stamp_lo[si] = all_stamps.count;
      if (shdr->kind == RT_PD_KIND_PORT) {
         for (uint32_t s = 0; s < shdr->nsrcs; s++) {
            rt_signal_t *ssig = NULL;
            uint32_t soff = 0, scnt = 0;
            model_path_stage_src_info(m, i, s, &ssig, &soff, &scnt, NULL);
            const uint32_t sg = svsim_find_exact_net(mgr, ssig, soff, scnt);
            assert(sg != SVSIM_NONE);
            APUSH(all_srcs, sg);
            mgr->hot[sg].flags |= SVSIM_NET_CC_IN;
            mgr->hot[sg].aux |= SVSIM_HAUX_STAGE_SRC;
            if (!mgr->hot[sg].written
                && !(mgr->hot[sg].slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP)))
               mgr->hot[sg].flags |= SVSIM_NET_INPUT;
         }
         for (uint32_t st = 0; st < shdr->nstamps; st++)
            APUSH(all_stamps, -1);
      }

      model_path_stage_set_hosted(m, i, true);
      si++;
   }

   hash_free(shape_map);
   hash_free(ksrc_map);
   free(qual);
   free(cand_dst);
   free(cand_p);

   mgr->n_stage_shapes = shapes.count;
   mgr->stage_shapes = shapes.items;
   mgr->stage_prev = prev_bytes > 0 ? xcalloc(prev_bytes) : NULL;
   mgr->stage_srcs = all_srcs.items;
   mgr->stage_stamps = all_stamps.items;

   // Build stage_p_lo / stage_p_list CSR
   mgr->stage_p_lo = xcalloc_array(mgr->nnets + 1, sizeof(uint32_t));
   uint32_t p_tot = 0;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      mgr->stage_p_lo[g] = p_tot;
      p_tot += p_cnt[g];
   }
   mgr->stage_p_lo[mgr->nnets] = p_tot;
   mgr->stage_p_list = p_tot > 0 ? xmalloc_array(p_tot, sizeof(uint32_t)) : NULL;
   memset(p_cnt, 0, MAX(mgr->nnets, 1u) * sizeof(uint32_t));
   for (uint32_t s = 0; s < nqual; s++) {
      if (mgr->stages[s].p_net & SVSIM_STAGE_P_KSRC)
         continue;
      const uint32_t pg = mgr->stages[s].p_net;
      mgr->stage_p_list[mgr->stage_p_lo[pg] + p_cnt[pg]++] = s;
   }
   free(p_cnt);

   // Build ksrc_stages CSR
   mgr->nksrcs = ksrc_list.count;
   mgr->ksrcs = ksrc_list.items;
   if (mgr->nksrcs > 0) {
      uint32_t *kcnt = xcalloc_array(mgr->nksrcs, sizeof(uint32_t));
      uint32_t ktot = 0;
      for (uint32_t s = 0; s < nqual; s++) {
         if (stage_ksrc[s] != SVSIM_NONE) {
            kcnt[stage_ksrc[s]]++;
            ktot++;
         }
      }
      uint32_t cur = 0;
      for (uint32_t k = 0; k < mgr->nksrcs; k++) {
         mgr->ksrcs[k].st_lo = cur;
         cur += kcnt[k];
         mgr->ksrcs[k].st_hi = cur;
         kcnt[k] = 0;
      }
      mgr->ksrc_stages = xmalloc_array(ktot, sizeof(uint32_t));
      for (uint32_t s = 0; s < nqual; s++) {
         const uint32_t k = stage_ksrc[s];
         if (k != SVSIM_NONE)
            mgr->ksrc_stages[mgr->ksrcs[k].st_lo + kcnt[k]++] = s;
      }
      mgr->ksrc_prev = xcalloc(MAX(ksrc_prev_bytes, 1u));
      free(kcnt);
   }
   free(stage_ksrc);

   // Build source-slot & edge-stamp CSR tables for hosted PATH stages
   if (mgr->nstages_path > 0) {
      mgr->stage_src_slot = xmalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));
      uint32_t nsrc_nets = 0;
      for (uint32_t g = 0; g < mgr->nnets; g++) {
         if (mgr->hot[g].aux & SVSIM_HAUX_STAGE_SRC) {
            mgr->stage_src_slot[g] = nsrc_nets;
            mgr->hot[g].reserved = nsrc_nets;
            nsrc_nets++;
         }
         else
            mgr->stage_src_slot[g] = SVSIM_NONE;
      }
      mgr->n_stage_src_nets = nsrc_nets;
      mgr->stage_src_last = xmalloc_array(MAX(nsrc_nets, 1u), sizeof(uint64_t));
      mgr->stage_src_prev = xcalloc(MAX(nsrc_nets, 1u));
      for (uint32_t u = 0; u < nsrc_nets; u++)
         mgr->stage_src_last[u] = TIME_HIGH;

      uint32_t *st_cnt = xcalloc_array(MAX(nsrc_nets, 1u), sizeof(uint32_t));
      for (uint32_t s = 0; s < nqual; s++) {
         const svsim_stage_shape_t *sh = &(mgr->stage_shapes[mgr->stages[s].shape_idx]);
         const uint32_t *srcs = mgr->stage_srcs + mgr->stage_src_lo[s];
         for (uint32_t j = 0; j < sh->shdr->nstamps; j++) {
            const uint32_t sg = srcs[sh->stamps_desc[j].src_idx];
            st_cnt[mgr->stage_src_slot[sg]]++;
         }
      }
      mgr->stage_stamp_net_lo = xcalloc_array(nsrc_nets + 1, sizeof(uint32_t));
      uint32_t st_tot = 0;
      for (uint32_t u = 0; u < nsrc_nets; u++) {
         mgr->stage_stamp_net_lo[u] = st_tot;
         st_tot += st_cnt[u];
      }
      mgr->stage_stamp_net_lo[nsrc_nets] = st_tot;
      mgr->stage_stamp_net_list = st_tot > 0
         ? xmalloc_array(st_tot, sizeof(svsim_stage_stamp_ref_t)) : NULL;
      memset(st_cnt, 0, MAX(nsrc_nets, 1u) * sizeof(uint32_t));
      for (uint32_t s = 0; s < nqual; s++) {
         const svsim_stage_shape_t *sh = &(mgr->stage_shapes[mgr->stages[s].shape_idx]);
         const uint32_t *srcs = mgr->stage_srcs + mgr->stage_src_lo[s];
         for (uint32_t j = 0; j < sh->shdr->nstamps; j++) {
            const uint32_t sg = srcs[sh->stamps_desc[j].src_idx];
            const uint32_t slot = mgr->stage_src_slot[sg];
            mgr->hot[sg].aux |= SVSIM_HAUX_STAGE_STAMP;
            mgr->stage_stamp_net_list[mgr->stage_stamp_net_lo[slot] + st_cnt[slot]++] =
               (svsim_stage_stamp_ref_t){
                  .stage_idx = s,
                  .stamp_idx = (uint16_t)j,
                  .posedge   = sh->stamps_desc[j].posedge,
               };
         }
      }
      free(st_cnt);
   }

   svsim_build_replays(m, mgr);
   svsim_build_stage_fast(mgr);
}

static void svsim_collect_inst_slice(const rt_svsim_mgr_t *mgr,
                                     uint32_t inst_idx, uint32_t out_g,
                                     const uint32_t *in_g, uint8_t nin,
                                     const uint32_t *inst_comb_lo,
                                     const uint32_t *inst_comb_list,
                                     u32_list_t *out_cones, bool *pure_out)
{
   if (pure_out != NULL)
      *pure_out = false;
   const uint32_t lo = inst_comb_lo[inst_idx];
   const uint32_t hi = inst_comb_lo[inst_idx + 1];
   const uint32_t nc = hi - lo;
   if (nc == 0)
      return;

   const svsim_inst_t *inst = &(mgr->insts.items[inst_idx]);
   const svsim_desc_t *desc = &(inst->mod->desc);

   bool *want_net = xcalloc_array(desc->hdr->nnets, sizeof(bool));
   bool *stop_net = xcalloc_array(desc->hdr->nnets, sizeof(bool));
   bool *wr_net   = xcalloc_array(desc->hdr->nnets, sizeof(bool));
   bool *picked   = xcalloc_array(nc, sizeof(bool));

   for (uint32_t ln = 0; ln < desc->hdr->nnets; ln++) {
      const uint32_t g = inst->net_ids[ln];
      if (g == out_g)
         want_net[ln] = true;
      for (uint8_t k = 0; k < nin; k++) {
         if (g == in_g[k])
            stop_net[ln] = true;
      }
   }

   bool changed = true;
   while (changed) {
      changed = false;
      for (uint32_t j = 0; j < nc; j++) {
         if (picked[j])
            continue;
         const uint32_t cid = inst_comb_list[lo + j];
         const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[cid]]);
         bool hits = false;
         for (uint32_t w = 0; w < cd->nwrites; w++) {
            const uint32_t ln = desc->list[cd->writes + w];
            if (want_net[ln]) {
               hits = true;
               break;
            }
         }
         if (!hits)
            continue;
         picked[j] = true;
         changed = true;
         for (uint32_t w = 0; w < cd->nwrites; w++)
            wr_net[desc->list[cd->writes + w]] = true;
         for (uint32_t r = 0; r < cd->nreads; r++) {
            const uint32_t ln = desc->list[cd->reads + r];
            if (!stop_net[ln] && !want_net[ln])
               want_net[ln] = true;
         }
      }
   }

   bool pure = true;
   for (uint32_t ln = 0; ln < desc->hdr->nnets; ln++) {
      if (want_net[ln] && !stop_net[ln] && !wr_net[ln]) {
         pure = false;
         break;
      }
   }
   if (pure_out != NULL)
      *pure_out = pure;

   for (uint32_t j = 0; j < nc; j++) {
      if (picked[j])
         APUSH(*out_cones, inst_comb_list[lo + j]);
   }

   free(want_net);
   free(stop_net);
   free(wr_net);
   free(picked);
}

static void svsim_build_replays(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   bool any = false;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      if (inst->mod != NULL && inst->mod->desc.hdr->replay_off != 0) {
         any = true;
         break;
      }
   }
   if (!any)
      return;

   // Build per-instance combinational cone CSR (already in topological order)
   const uint32_t ninst = mgr->insts.count;
   uint32_t *ic_cnt = xcalloc_array(MAX(ninst, 1u), sizeof(uint32_t));
   for (uint32_t id = 0; id < mgr->ncomb; id++)
      ic_cnt[mgr->cone_inst[id]]++;
   uint32_t *ic_lo = xcalloc_array(ninst + 1, sizeof(uint32_t));
   uint32_t ic_tot = 0;
   for (uint32_t i = 0; i < ninst; i++) {
      ic_lo[i] = ic_tot;
      ic_tot += ic_cnt[i];
   }
   ic_lo[ninst] = ic_tot;
   uint32_t *ic_list = ic_tot > 0 ? xmalloc_array(ic_tot, sizeof(uint32_t)) : NULL;
   memset(ic_cnt, 0, MAX(ninst, 1u) * sizeof(uint32_t));
   for (uint32_t id = 0; id < mgr->ncomb; id++) {
      const uint32_t ii = mgr->cone_inst[id];
      ic_list[ic_lo[ii] + ic_cnt[ii]++] = id;
   }
   free(ic_cnt);

   // Build per-instance FF cone lookup: (inst, local_cone) -> global ff k
   uint32_t *if_cnt = xcalloc_array(MAX(ninst, 1u), sizeof(uint32_t));
   for (uint32_t k = 0; k < mgr->nff; k++)
      if_cnt[mgr->cone_inst[mgr->ncomb + k]]++;
   uint32_t *if_lo = xcalloc_array(ninst + 1, sizeof(uint32_t));
   uint32_t if_tot = 0;
   for (uint32_t i = 0; i < ninst; i++) {
      if_lo[i] = if_tot;
      if_tot += if_cnt[i];
   }
   if_lo[ninst] = if_tot;
   uint32_t *if_list = if_tot > 0 ? xmalloc_array(if_tot, sizeof(uint32_t)) : NULL;
   memset(if_cnt, 0, MAX(ninst, 1u) * sizeof(uint32_t));
   for (uint32_t k = 0; k < mgr->nff; k++) {
      const uint32_t ii = mgr->cone_inst[mgr->ncomb + k];
      if_list[if_lo[ii] + if_cnt[ii]++] = k;
   }
   free(if_cnt);

   // Map non-hosted kernel stages by p_g for hostoff / r_kproc fallback
   const uint32_t total_st = m != NULL ? model_path_stage_count(m) : 0;
   uint32_t *kstage_by_p = NULL;
   if (total_st > 0) {
      kstage_by_p = xmalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));
      for (uint32_t g = 0; g < mgr->nnets; g++)
         kstage_by_p[g] = SVSIM_NONE;
      for (uint32_t s = 0; s < total_st; s++) {
         rt_path_stage_info_t info;
         model_path_stage_info(m, s, &info);
         if (info.shdr->kind != RT_PD_KIND_PORT || info.shdr->width != 1)
            continue;
         const uint32_t pg = svsim_find_exact_net(mgr, info.port_sig,
                                                  info.port_offset, 1);
         if (pg != SVSIM_NONE && !(mgr->hot[pg].aux & SVSIM_HAUX_STAGE_P))
            kstage_by_p[pg] = s;
      }
   }

   A(svsim_replay_t) reps = AINIT;
   u32_list_t rcones = AINIT;
   typedef struct {
      uint32_t          ff_k;
      svsim_ff_staged_t st;
   } ff_st_tmp_t;
   A(ff_st_tmp_t) ff_tmps = AINIT;

   for (uint32_t ii = 0; ii < ninst; ii++) {
      const svsim_inst_t *inst = &(mgr->insts.items[ii]);
      if (inst->mod == NULL || inst->mod->desc.hdr->replay_off == 0)
         continue;
      const svsim_desc_t *desc = &(inst->mod->desc);
      const uint32_t *w = desc->list + (desc->hdr->replay_off - 1);
      uint32_t pos = 0;

      // 1. Stage replays
      const uint32_t nrep = w[pos++];
      for (uint32_t i = 0; i < nrep; i++) {
         const uint32_t out_ln = w[pos++];
         const uint32_t meta = w[pos++];
         const uint8_t nin = (uint8_t)(meta & 0xFF);
         const uint8_t ndepths = (uint8_t)((meta >> 8) & 0xFF);
         uint32_t in_g[6] = { 0 };
         uint8_t  in_rank[6] = { 0 };
         bool ok = (nin >= 2 && nin <= 6 && ndepths >= 2);
         for (uint8_t k = 0; k < nin; k++) {
            const uint32_t ln = w[pos++];
            in_g[k] = inst->net_ids[ln];
            if (in_g[k] == SVSIM_NONE)
               ok = false;
         }
         for (uint8_t k = 0; k < nin; k++)
            in_rank[k] = (uint8_t)w[pos++];

         const uint32_t p_g = inst->net_ids[out_ln];
         if (!ok || p_g == SVSIM_NONE)
            continue;

         const bool has_hosted = !!(mgr->hot[p_g].aux & SVSIM_HAUX_STAGE_P);
         const uint32_t kst = (!has_hosted && kstage_by_p != NULL)
            ? kstage_by_p[p_g] : SVSIM_NONE;
         if (!has_hosted && kst == SVSIM_NONE)
            continue;

         const uint32_t slo = rcones.count;
         bool pure = false;
         svsim_collect_inst_slice(mgr, ii, p_g, in_g, nin, ic_lo, ic_list,
                                  &rcones, &pure);
         const uint32_t shi = rcones.count;
         if (slo == shi)
            continue;

         svsim_replay_t r = {
            .last_step  = TIME_HIGH,
            .p_g        = p_g,
            .kstage_idx = kst,
            .slice_lo   = slo,
            .slice_hi   = shi,
            .nin        = nin,
            .ndepths    = ndepths,
            .probed     = pure ? 0 : 2,
         };
         for (uint8_t k = 0; k < nin; k++) {
            r.in_g[k] = in_g[k];
            r.in_rank[k] = in_rank[k];
         }
         APUSH(reps, r);
      }

      // 2. Staged FF reads
      const uint32_t nff = w[pos++];
      for (uint32_t i = 0; i < nff; i++) {
         const uint32_t ff_lc = w[pos++];
         const uint32_t read_ln = w[pos++];
         const uint32_t meta = w[pos++];
         const uint8_t mode = (uint8_t)(meta & 0xFF);
         const uint8_t nin = (uint8_t)((meta >> 8) & 0xFF);
         const uint8_t le_mask = (uint8_t)((meta >> 16) & 0xFF);
         uint32_t in_g[6] = { 0 };
         bool ok = true;
         if (mode == 1) {
            for (uint8_t k = 0; k < nin; k++) {
               const uint32_t ln = w[pos++];
               in_g[k] = inst->net_ids[ln];
               if (in_g[k] == SVSIM_NONE)
                  ok = false;
            }
         }
         const uint32_t read_g = inst->net_ids[read_ln];
         if (!ok || read_g == SVSIM_NONE)
            continue;

         uint32_t ff_k = SVSIM_NONE;
         for (uint32_t j = if_lo[ii]; j < if_lo[ii + 1]; j++) {
            const uint32_t k = if_list[j];
            if (mgr->cone_local[mgr->ncomb + k] == ff_lc) {
               ff_k = k;
               break;
            }
         }
         if (ff_k == SVSIM_NONE)
            continue;

         svsim_ff_staged_t st = {
            .read_g  = read_g,
            .mode    = mode,
            .nin     = nin,
            .le_mask = le_mask,
         };
         if (mode == 1) {
            const uint32_t slo = rcones.count;
            bool pure = false;
            svsim_collect_inst_slice(mgr, ii, read_g, in_g, nin, ic_lo,
                                     ic_list, &rcones, &pure);
            const uint32_t shi = rcones.count;
            if (slo == shi)
               continue;
            st.slice_lo = slo;
            st.slice_hi = shi;
            st.probed = pure ? 0 : 2;
            for (uint8_t k = 0; k < nin; k++)
               st.in_g[k] = in_g[k];
         }
         APUSH(ff_tmps, ((ff_st_tmp_t){ .ff_k = ff_k, .st = st }));
      }
   }

   free(kstage_by_p);
   free(ic_lo);
   free(ic_list);
   free(if_lo);
   free(if_list);

   if (reps.count == 0 && ff_tmps.count == 0) {
      ACLEAR(reps);
      ACLEAR(rcones);
      ACLEAR(ff_tmps);
      return;
   }

   mgr->replays = reps.items;
   mgr->nreplays = reps.count;
   mgr->replay_cones = rcones.items;

   // Allocate replay_in_slot for all tracked input / FF-read nets
   mgr->replay_in_slot = xmalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));
   for (uint32_t g = 0; g < mgr->nnets; g++)
      mgr->replay_in_slot[g] = SVSIM_NONE;

   uint32_t n_rin = 0;
   if (mgr->nreplays > 0) {
      mgr->replay_p_idx = xcalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));
      for (uint32_t i = 0; i < mgr->nreplays; i++) {
         const svsim_replay_t *r = &(mgr->replays[i]);
         mgr->replay_p_idx[r->p_g] = i + 1;
         for (uint8_t k = 0; k < r->nin; k++) {
            const uint32_t g = r->in_g[k];
            if (mgr->replay_in_slot[g] == SVSIM_NONE) {
               mgr->replay_in_slot[g] = n_rin++;
               mgr->hot[g].flags |= SVSIM_NET_CC_IN;
               mgr->hot[g].aux |= SVSIM_HAUX_REPLAY_IN;
            }
         }
      }
   }

   if (ff_tmps.count > 0) {
      for (uint32_t i = 0; i < ff_tmps.count; i++) {
         const svsim_ff_staged_t *st = &(ff_tmps.items[i].st);
         if (st->mode == 0) {
            const uint32_t g = st->read_g;
            if (mgr->replay_in_slot[g] == SVSIM_NONE) {
               mgr->replay_in_slot[g] = n_rin++;
               mgr->hot[g].flags |= SVSIM_NET_CC_IN;
               mgr->hot[g].aux |= SVSIM_HAUX_REPLAY_IN;
            }
         }
         else {
            for (uint8_t k = 0; k < st->nin; k++) {
               const uint32_t g = st->in_g[k];
               if (mgr->replay_in_slot[g] == SVSIM_NONE) {
                  mgr->replay_in_slot[g] = n_rin++;
                  mgr->hot[g].flags |= SVSIM_NET_CC_IN;
                  mgr->hot[g].aux |= SVSIM_HAUX_REPLAY_IN;
               }
            }
         }
      }

      // Build ff_staged_lo CSR
      uint32_t *fc = xcalloc_array(MAX(mgr->nff, 1u), sizeof(uint32_t));
      for (uint32_t i = 0; i < ff_tmps.count; i++)
         fc[ff_tmps.items[i].ff_k]++;
      mgr->ff_staged_lo = xcalloc_array(mgr->nff + 1, sizeof(uint32_t));
      uint32_t ftot = 0;
      for (uint32_t k = 0; k < mgr->nff; k++) {
         mgr->ff_staged_lo[k] = ftot;
         ftot += fc[k];
      }
      mgr->ff_staged_lo[mgr->nff] = ftot;
      mgr->n_ff_staged = ftot;
      mgr->ff_staged = xmalloc_array(ftot, sizeof(svsim_ff_staged_t));
      memset(fc, 0, MAX(mgr->nff, 1u) * sizeof(uint32_t));
      for (uint32_t i = 0; i < ff_tmps.count; i++) {
         const uint32_t k = ff_tmps.items[i].ff_k;
         mgr->ff_staged[mgr->ff_staged_lo[k] + fc[k]++] = ff_tmps.items[i].st;
      }
      free(fc);
   }
   ACLEAR(ff_tmps);

   mgr->n_replay_in = n_rin;
   mgr->replay_in_step = xmalloc_array(MAX(n_rin, 1u), sizeof(uint64_t));
   mgr->replay_in_old  = xcalloc(MAX(n_rin, 1u));
   mgr->replay_in_cur  = xcalloc(MAX(n_rin, 1u));
   for (uint32_t u = 0; u < n_rin; u++)
      mgr->replay_in_step[u] = TIME_HIGH;

   // Build replay_fan_lo / replay_fan CSR
   mgr->replay_fan_lo = xcalloc_array(n_rin + 1, sizeof(uint32_t));
   uint32_t *rf_cnt = xcalloc_array(MAX(n_rin, 1u), sizeof(uint32_t));
   for (uint32_t i = 0; i < mgr->nreplays; i++) {
      const svsim_replay_t *r = &(mgr->replays[i]);
      for (uint8_t k = 0; k < r->nin; k++)
         rf_cnt[mgr->replay_in_slot[r->in_g[k]]]++;
   }
   uint32_t rf_tot = 0;
   for (uint32_t u = 0; u < n_rin; u++) {
      mgr->replay_fan_lo[u] = rf_tot;
      rf_tot += rf_cnt[u];
   }
   mgr->replay_fan_lo[n_rin] = rf_tot;
   mgr->replay_fan = rf_tot > 0
      ? xmalloc_array(rf_tot, sizeof(svsim_replay_fan_t)) : NULL;
   memset(rf_cnt, 0, MAX(n_rin, 1u) * sizeof(uint32_t));
   for (uint32_t i = 0; i < mgr->nreplays; i++) {
      const svsim_replay_t *r = &(mgr->replays[i]);
      for (uint8_t k = 0; k < r->nin; k++) {
         const uint32_t slot = mgr->replay_in_slot[r->in_g[k]];
         mgr->replay_fan[mgr->replay_fan_lo[slot] + rf_cnt[slot]++] =
            (svsim_replay_fan_t){
               .rep_idx = i,
               .in_idx  = k,
               .rank    = r->in_rank[k],
            };
      }
   }
   free(rf_cnt);

   // Clear V1_ONLY / INLINE_MARK on any LUT whose output is tracked by replay
   for (uint32_t i = 0; i < mgr->nluts; i++) {
      svsim_lut_t *lut = &(mgr->luts[i]);
      if ((mgr->hot[lut->out_g].aux & SVSIM_HAUX_REPLAY_IN)
          || (mgr->hot[mgr->lut_raw_g[i]].aux & SVSIM_HAUX_REPLAY_IN))
         lut->flags &= ~(SVSIM_LUT_V1_ONLY | SVSIM_LUT_INLINE_MARK);
   }
}

static void svsim_replays_reset(rt_svsim_mgr_t *mgr)
{
   if (mgr->n_replay_in == 0)
      return;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const uint32_t slot = mgr->replay_in_slot[g];
      if (slot == SVSIM_NONE)
         continue;
      const uint8_t v = svsim_stage_read_bit0(mgr, g);
      mgr->replay_in_cur[slot] = v;
      mgr->replay_in_old[slot] = v;
      mgr->replay_in_step[slot] = TIME_HIGH;
   }
   for (uint32_t i = 0; i < mgr->nreplays; i++) {
      mgr->replays[i].last_step = TIME_HIGH;
      mgr->replays[i].chg_mask = 0;
      mgr->replays[i].depth_mask = 0;
   }
   mgr->kstage_replay_q.count = 0;
}

static void svsim_stages_reset(rt_svsim_mgr_t *mgr)
{
   // Also sync svsim-driven P nets of non-hosted kernel PORT stages silently
   // so path_stage_sync_post_svsim_reset drives their settled t0 value at T=0.
   if (mgr->model != NULL) {
      const uint32_t total_st = model_path_stage_count(mgr->model);
      for (uint32_t s = 0; s < total_st; s++) {
         rt_path_stage_info_t info;
         model_path_stage_info(mgr->model, s, &info);
         if (info.shdr->kind != RT_PD_KIND_PORT)
            continue;
         const uint32_t pg = svsim_find_exact_net(mgr, info.port_sig,
                                                  info.port_offset,
                                                  info.shdr->width);
         if (pg != SVSIM_NONE
             && !(mgr->hot[pg].aux & SVSIM_HAUX_STAGE_P)
             && (mgr->hot[pg].written
                 || (mgr->hot[pg].slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN)))
             && !(mgr->hot[pg].flags & SVSIM_NET_FORCED))
            svsim_sync_silent(mgr, pg);
      }
   }
   svsim_replays_reset(mgr);
   if (mgr->nstages == 0) {
      svsim_tchecks_reset(mgr);
      mgr->stages_inited = true;
      return;
   }

   rt_model_t *m = mgr->model;
   svsim_dly_ensure(mgr, MAX(mgr->dly_cnt, mgr->nnets));

   // Attach kernel watches for ksrc NET hubs and capture initial values
   for (uint32_t k = 0; k < mgr->nksrcs; k++) {
      svsim_ksrc_t *ks = &(mgr->ksrcs[k]);
      uint8_t *prev = mgr->ksrc_prev + ks->prev_off;
      for (uint32_t b = 0; b < ks->width; b++)
         prev[b] = ks->sig->shared.data[ks->offset + b] & 3u;
      if (ks->watch == NULL && m != NULL) {
         ks->watch = watch_new(m, svsim_ksrc_watch_cb, ks, WATCH_EVENT, 1);
         ks->watch->wakeable.reschedule = 1;
         ks->sig->shared.flags &= ~SIG_F_FAST_DIRECT;
         model_set_event_cb(m, ks->sig, ks->offset, ks->width, ks->watch);
      }
   }

   // Refresh source net timestamps & initial bit 0 for PATH stages
   if (mgr->nstages_path > 0) {
      for (uint32_t g = 0; g < mgr->nnets; g++) {
         const uint32_t slot = mgr->stage_src_slot[g];
         if (slot == SVSIM_NONE)
            continue;
         mgr->stage_src_prev[slot] = svsim_stage_read_bit0(mgr, g);
         uint64_t le = TIME_HIGH;
         const rt_signal_t *sig = mgr->nets[g].sig;
         if (sig != NULL) {
            const uint32_t off = (uint32_t)mgr->nets[g].sig_off;
            const uint32_t cnt = mgr->hot[g].width;
            uint32_t pos = 0;
            const rt_nexus_t *nx = &(sig->nexus);
            for (uint32_t i = 0; i < sig->n_nexus && nx != NULL;
                 i++, nx = nx->chain) {
               const uint32_t n_lo = pos, n_hi = pos + nx->width;
               pos = n_hi;
               if (n_hi <= off || n_lo >= off + cnt)
                  continue;
               if (nx->last_event < le)
                  le = nx->last_event;
            }
         }
         mgr->stage_src_last[slot] = le;
      }
   }

   // Initialize hosted stage destinations and time-0 NET schedules.
   // Run PORT stages first so virtual link nets driving downstream NET stages
   // have their initial time-0 value before NET stages read them.
   for (int pass = 0; pass < 2; pass++) {
   for (uint32_t s = 0; s < mgr->nstages; s++) {
      const svsim_stage_t *st = &(mgr->stages[s]);
      const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
      if ((pass == 0) != (sh->shdr->kind == RT_PD_KIND_PORT))
         continue;
      const uint32_t width = sh->shdr->width;
      const uint32_t dst_g = st->dst_net;
      const uint32_t dly_base = mgr->stage_dly_base[s];
      const bool is_ksrc = !!(st->p_net & SVSIM_STAGE_P_KSRC);

      if (sh->shdr->kind == RT_PD_KIND_NET) {
         // Start dst at x when the source is already unknown (x) at time 0,
         // and at z otherwise (scheduling settled 0/1 values through z->v).
         if (dst_g != SVSIM_NONE) {
            const uint32_t nw = mgr->hot[dst_g].nwords;
            uint64_t *da = net_a(mgr, dst_g), *db = net_b(mgr, dst_g);
            for (uint32_t w = 0; w < nw; w++) {
               da[w] = 0;
               db[w] = (w == nw - 1) ? top_mask(width) : ~UINT64_C(0);
            }
            for (uint32_t b = 0; b < width; b++) {
               mgr->dly[dly_base + b].flags |= SVSIM_DLY_DRIVEN;
               mgr->dly[dly_base + b].drv_bits = 2u;
            }
            if (mgr->hot[dst_g].aux & SVSIM_HAUX_STAGE_SRC)
               mgr->stage_src_last[mgr->stage_src_slot[dst_g]] = 0;
         }
         else {
            for (uint32_t b = 0; b < width; b++)
               svsim_delay_store(mgr, dly_base + b, 2u);
         }

         const bool all_full = !!(sh->shdr->flags & RT_PD_SHAPE_ALL_FULL);
         for (uint32_t b = 0; b < width; b++) {
            uint8_t v;
            if (is_ksrc) {
               const svsim_ksrc_t *ks = &(mgr->ksrcs[st->p_net & ~SVSIM_STAGE_P_KSRC]);
               v = mgr->ksrc_prev[ks->prev_off + b];
            }
            else {
               v = svsim_stage_read_bit(mgr, st->p_net, b);
               mgr->stage_prev[mgr->stage_prev_off[s] + b] = v;
            }
            if (v == 3u) {
               if (dst_g != SVSIM_NONE) {
                  net_a(mgr, dst_g)[b >> 6] |= UINT64_C(1) << (b & 63);
                  mgr->dly[dly_base + b].drv_bits = 3u;
               }
               else
                  svsim_delay_store(mgr, dly_base + b, 3u);
            }
            else if (v != 2u) {
               const int tr = pd_trans_lut[2u][v];
               const rt_path_bit_desc_t *bd =
                  all_full ? &(sh->bits[0]) : &(sh->bits[b]);
               int64_t after = 0, reject = 0;
               pd_select_delay_impl(sh->shdr, sh->insts, bd, true,
                                    NULL, NULL, NULL, &(mgr->stage_vals),
                                    st->val_off, NULL, NULL, NULL,
                                    tr, 0, &after, &reject);
               svsim_delay_sched_at(mgr, dly_base + b, v, 0, after, reject);
            }
         }
      }
      else {
         // PATH stage: copy initial P value to dst (except when P is a
         // sequential UDP output whose kernel wire starts at z before the
         // t0_published pass delivers its initial x value).
         const bool xudp_p = !(mgr->hot[st->p_net].flags & SVSIM_NET_TWO_STATE)
            && svsim_is_sequdp_out(mgr, st->p_net);
         if (dst_g == SVSIM_NONE) {
            for (uint32_t b = 0; b < width; b++) {
               const uint8_t v = xudp_p ? 2u : svsim_stage_read_bit(mgr, st->p_net, b);
               mgr->stage_prev[mgr->stage_prev_off[s] + b] = v;
               svsim_delay_store(mgr, dly_base + b, v);
            }
         }
         else if (xudp_p) {
            const uint32_t nw = mgr->hot[dst_g].nwords;
            uint64_t *da = net_a(mgr, dst_g), *db = net_b(mgr, dst_g);
            for (uint32_t w = 0; w < nw; w++) {
               da[w] = 0;
               db[w] = (w == nw - 1) ? top_mask(width) : ~UINT64_C(0);
            }
            for (uint32_t b = 0; b < width; b++) {
               mgr->stage_prev[mgr->stage_prev_off[s] + b] = 2u;
               mgr->dly[dly_base + b].flags |= SVSIM_DLY_DRIVEN;
               mgr->dly[dly_base + b].drv_bits = 2u;
            }
         }
         else {
            uint64_t *da = net_a(mgr, dst_g), *db = net_b(mgr, dst_g);
            const uint64_t *pa = net_a(mgr, st->p_net), *pb = net_b(mgr, st->p_net);
            const uint32_t nw = mgr->hot[dst_g].nwords;
            memcpy(da, pa, nw * sizeof(uint64_t));
            memcpy(db, pb, nw * sizeof(uint64_t));
            for (uint32_t b = 0; b < width; b++) {
               const uint8_t v = svsim_stage_read_bit(mgr, st->p_net, b);
               mgr->stage_prev[mgr->stage_prev_off[s] + b] = v;
               mgr->dly[dly_base + b].flags |= SVSIM_DLY_DRIVEN;
               mgr->dly[dly_base + b].drv_bits = v;
            }
         }
      }

      if (dst_g != SVSIM_NONE) {
         if (mgr->hot[dst_g].aux & SVSIM_HAUX_VAL1_WATCH)
            svsim_sync_val1_net(mgr, dst_g);
         svsim_sync_next(mgr, dst_g);
         if (mgr->hot[dst_g].flags & SVSIM_NET_PUB)
            svsim_publish_now(mgr, dst_g);
      }
   }
   }

   mgr->stage_q.count = 0;
   svsim_tchecks_reset(mgr);
   mgr->stages_inited = true;
}

static bool svsim_reset_propagate_stages(rt_svsim_mgr_t *mgr)
{
   bool changed = false;
   for (uint32_t s = 0; s < mgr->nstages; s++) {
      const svsim_stage_t *st = &(mgr->stages[s]);
      if (st->p_net & SVSIM_STAGE_P_KSRC)
         continue;
      const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
      const uint32_t width = sh->shdr->width;
      const uint32_t dst_g = st->dst_net;
      const uint32_t dly_base = mgr->stage_dly_base[s];
      uint8_t *prev = mgr->stage_prev + mgr->stage_prev_off[s];

      bool st_chg = false;
      for (uint32_t b = 0; b < width; b++) {
         const uint8_t v = svsim_stage_read_bit(mgr, st->p_net, b);
         if (v == 3u && prev[b] == 2u) {
            prev[b] = 3u;
            if (dst_g != SVSIM_NONE) {
               const uint32_t w = b >> 6, shb = b & 63;
               net_a(mgr, dst_g)[w] |= UINT64_C(1) << shb;
               net_b(mgr, dst_g)[w] |= UINT64_C(1) << shb;
               mgr->dly[dly_base + b].drv_bits = 3u;
            }
            else
               svsim_delay_store(mgr, dly_base + b, 3u);
            st_chg = true;
         }
      }
      if (st_chg) {
         changed = true;
         if (dst_g != SVSIM_NONE) {
            if (mgr->hot[dst_g].aux & SVSIM_HAUX_VAL1_WATCH)
               svsim_sync_val1_net(mgr, dst_g);
            svsim_sync_next(mgr, dst_g);
            svsim_mark(mgr, dst_g);
         }
      }
   }
   return changed;
}

static void svsim_stages_free(rt_svsim_mgr_t *mgr)
{
   free(mgr->stages);
   free(mgr->stage_fast);
   free(mgr->stage_dly_base);
   free(mgr->stage_prev_off);
   free(mgr->stage_prev);
   free(mgr->stage_shapes);
   free(mgr->stage_vals.u32);
   free(mgr->stage_vals.i64);
   free(mgr->stage_p_lo);
   free(mgr->stage_p_list);
   free(mgr->stage_src_lo);
   free(mgr->stage_srcs);
   free(mgr->stage_stamp_lo);
   free(mgr->stage_stamps);
   free(mgr->stage_src_slot);
   free(mgr->stage_src_last);
   free(mgr->stage_src_prev);
   free(mgr->stage_stamp_net_lo);
   free(mgr->stage_stamp_net_list);
   free(mgr->stage_dst_idx);
   free(mgr->ksrcs);
   free(mgr->ksrc_stages);
   free(mgr->ksrc_prev);
   ACLEAR(mgr->stage_q);
   free(mgr->replays);
   free(mgr->replay_p_idx);
   free(mgr->replay_in_slot);
   free(mgr->replay_in_step);
   free(mgr->replay_in_old);
   free(mgr->replay_in_cur);
   free(mgr->replay_fan_lo);
   free(mgr->replay_fan);
   free(mgr->replay_cones);
   free(mgr->ff_staged);
   free(mgr->ff_staged_lo);
   ACLEAR(mgr->kstage_replay_q);
   svsim_tchecks_free(mgr);
}

void rt_svsim_stage_stats(const rt_svsim_mgr_t *mgr,
                          uint32_t *hosted_path, uint32_t *hosted_net,
                          uint64_t *cbs_path, uint64_t *cbs_net,
                          uint64_t *tx_sched, uint64_t *tx_cancel,
                          uint64_t *tx_mature, uint64_t *tx_after0,
                          uint64_t *tx_deep, uint32_t *max_depth)
{
   if (mgr == NULL)
      return;
   if (hosted_path != NULL) *hosted_path = mgr->nstages_path;
   if (hosted_net  != NULL) *hosted_net  = mgr->nstages_net;
   if (cbs_path    != NULL) *cbs_path    = mgr->n_stage_cb_path;
   if (cbs_net     != NULL) *cbs_net     = mgr->n_stage_cb_net;
   if (tx_sched    != NULL) *tx_sched    = mgr->n_dly_sched;
   if (tx_cancel   != NULL) *tx_cancel   = mgr->n_dly_cancel;
   if (tx_mature   != NULL) *tx_mature   = mgr->n_dly_commit;
   if (tx_after0   != NULL) *tx_after0   = mgr->n_dly_after0;
   if (tx_deep     != NULL) *tx_deep     = mgr->n_dly_deep;
   if (max_depth   != NULL) *max_depth   = mgr->dly_max_depth;
}

////////////////////////////////////////////////////////////////////////////////
// Hosted SDF timing checks (rt_tcheck_stage_t) in svsim

typedef struct _svsim_tc_target {
   uint32_t check_id;
   uint8_t  mode;        // 0=general, 1..7=fast modes (matches model.c)
   uint8_t  pad[3];
} svsim_tc_target_t;

typedef struct _svsim_tc_pin {
   uint32_t   net;
   uint32_t   pos_lo, pos_hi;
   uint32_t   neg_lo, neg_hi;
   uint32_t   lvl_lo, lvl_hi;
   u32_list_t armed;         // Check indices with active data stamp1
   uint64_t   last_event;
   uint8_t    cur_val;
   uint8_t    old_val;
   uint8_t    inline_ref_ok;
   uint8_t    edge_filter;   // 1=pos only, 2=neg only, 0=mixed
   uint8_t    ref_have;
   uint8_t    queued;
   uint8_t    pad[2];
   int64_t    ref_stamp;
} svsim_tc_pin_t;

typedef struct _svsim_tc_check {
   uint32_t pin0;
   uint32_t pin1;
   int64_t  lim0;
   int64_t  lim1;
   int64_t  stamp0;
   int64_t  stamp1;
   const rt_tcheck_entry_desc_t *ed;
   uint32_t stage_idx;
   uint32_t check_idx;
   uint8_t  have0;
   uint8_t  have1;
   uint8_t  armed;
   uint8_t  use_ref_pin;
   uint32_t sig_map_off;
   uint32_t last_eval_iter;
   int64_t  dly0;
   int64_t  dly1;
   int64_t  last_eval_now;
} svsim_tc_check_t;

static inline void svsim_tc_note_pin(rt_svsim_mgr_t *mgr, uint32_t g,
                                     uint32_t pin_idx, uint8_t cur)
{
   if (pin_idx == SVSIM_NONE)
      return;
   svsim_tc_pin_t *pin = &(mgr->tc_pins[pin_idx]);
   if (unlikely(mgr->in_reset)) {
      pin->cur_val = cur;
      pin->old_val = cur;
      return;
   }
   if (cur != pin->cur_val) {
      pin->old_val = pin->cur_val;
      pin->cur_val = cur;
      if (!pin->queued) {
         pin->queued = 1;
         if (unlikely(mgr->mt != NULL && svsim_tls_tile != NULL))
            APUSH(svsim_tls_tile->tc_dirty, pin_idx);
         else
            APUSH(mgr->tc_dirty, pin_idx);
      }
   }
}

static inline bool svsim_tc_match_edge(bool posedge, uint8_t old,
                                       uint8_t cur, uint64_t now)
{
   if (unlikely(now == 0 && old >= 2))
      return false;
   return pd_match_edge(posedge, old, cur);
}

static inline bool svsim_tc_event_occurred(const rt_svsim_mgr_t *mgr,
                                           uint32_t pin_idx, uint8_t edge,
                                           uint64_t now)
{
   const svsim_tc_pin_t *pin = &(mgr->tc_pins[pin_idx]);
   if (pin->last_event != now)
      return false;
   if (edge == RT_TC_EDGE_LEVEL)
      return now > 0 || pin->old_val < 2;
   switch (edge) {
   case RT_TC_EDGE_POSEDGE:
      return svsim_tc_match_edge(true, pin->old_val, pin->cur_val, now);
   case RT_TC_EDGE_NEGEDGE:
      return svsim_tc_match_edge(false, pin->old_val, pin->cur_val, now);
   default:
      return svsim_tc_match_edge(true, pin->old_val, pin->cur_val, now)
         || svsim_tc_match_edge(false, pin->old_val, pin->cur_val, now);
   }
}

static inline bool svsim_tc_eval_cond(rt_svsim_mgr_t *mgr,
                                      uint32_t sig_off,
                                      const rt_tcheck_cond_t *c)
{
   switch (c->kind) {
   case RT_TC_COND_NONE:
      return true;
   case RT_TC_COND_FALSE:
      return false;
   case RT_TC_COND_BIT_MASK: {
      const uint32_t g = mgr->tc_sig_nets[sig_off + c->sigs[0]];
      const uint8_t v = svsim_stage_read_bit0(mgr, g);
      return ((c->masks[0] >> v) & 1u) != 0;
   }
   case RT_TC_COND_AND:
      for (uint8_t i = 0; i < c->nargs; i++) {
         const uint32_t g = mgr->tc_sig_nets[sig_off + c->sigs[i]];
         const uint8_t v = svsim_stage_read_bit0(mgr, g);
         if (((c->masks[i] >> v) & 1u) == 0)
            return false;
      }
      return true;
   case RT_TC_COND_OR:
      for (uint8_t i = 0; i < c->nargs; i++) {
         const uint32_t g = mgr->tc_sig_nets[sig_off + c->sigs[i]];
         const uint8_t v = svsim_stage_read_bit0(mgr, g);
         if (((c->masks[i] >> v) & 1u) != 0)
            return true;
      }
      return false;
   case RT_TC_COND_EQ_SIG: {
      const uint8_t va = svsim_stage_read_bit0(
         mgr, mgr->tc_sig_nets[sig_off + c->sigs[0]]);
      const uint8_t vb = svsim_stage_read_bit0(
         mgr, mgr->tc_sig_nets[sig_off + c->sigs[1]]);
      switch (c->nargs) {
      case RT_TC_EQ_LOG:  return va <= 1 && vb <= 1 && va == vb;
      case RT_TC_EQ_CASE: return va == vb;
      case RT_TC_NE_LOG:  return va <= 1 && vb <= 1 && va != vb;
      case RT_TC_NE_CASE: return va != vb;
      default:            return false;
      }
   }
   default:
      should_not_reach_here();
   }
}

static inline void svsim_tc_sync_ref(rt_svsim_mgr_t *mgr, svsim_tc_check_t *ck)
{
   if (ck->use_ref_pin) {
      const svsim_tc_pin_t *rp = &(mgr->tc_pins[ck->pin0]);
      if (rp->ref_have && (!ck->have0 || rp->ref_stamp > ck->stamp0)) {
         ck->stamp0 = rp->ref_stamp;
         ck->have0  = 1;
      }
   }
}

static inline void svsim_tc_arm_data(rt_svsim_mgr_t *mgr, svsim_tc_check_t *ck,
                                     uint32_t check_id)
{
   if (ck->use_ref_pin && !ck->armed) {
      svsim_tc_pin_t *rp = &(mgr->tc_pins[ck->pin0]);
      if (rp->inline_ref_ok) {
         ck->armed = 1;
         APUSH(rp->armed, check_id);
      }
   }
}

static inline void svsim_tc_report_viol(rt_model_t *m, uint32_t stage_idx,
                                        uint32_t check_idx, uint64_t now,
                                        int64_t stamp, int64_t limit)
{
   if (unlikely(svsim_tls_tile != NULL)) {
      const svsim_mt_viol_t v = {
         .now       = now,
         .stamp     = stamp,
         .limit     = limit,
         .stage_idx = stage_idx,
         .check_idx = check_idx,
      };
      APUSH(svsim_tls_tile->viols, v);
      return;
   }
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr != NULL)
      mgr->tc_violated = true;
   model_tcheck_report_violation(m, stage_idx, check_idx, stamp, limit);
}

static void svsim_tc_eval_one(rt_model_t *m, rt_svsim_mgr_t *mgr,
                              uint32_t check_id, uint64_t now, uint32_t iter)
{
   svsim_tc_check_t *ck = &(mgr->tc_checks[check_id]);
   if (ck->last_eval_now == (int64_t)now && ck->last_eval_iter == iter)
      return;
   ck->last_eval_now  = (int64_t)now;
   ck->last_eval_iter = iter;

   const rt_tcheck_entry_desc_t *ed = ck->ed;
   const int64_t inow = (int64_t)now;

   if (likely(ed->kind == V_TCHECK_SETUPHOLD || ed->kind == V_TCHECK_RECREM)) {
      svsim_tc_sync_ref(mgr, ck);
      const bool ref_now = svsim_tc_event_occurred(mgr, ck->pin0, ed->ev0_edge, now)
         && svsim_tc_eval_cond(mgr, ck->sig_map_off, &(ed->ev0_cond));
      const bool data_now = svsim_tc_event_occurred(mgr, ck->pin1, ed->ev1_edge, now)
         && svsim_tc_eval_cond(mgr, ck->sig_map_off, &(ed->ev1_cond));
      if (!ref_now && !data_now)
         return;

      const bool ts = svsim_tc_eval_cond(mgr, ck->sig_map_off, &(ed->ts_cond));
      const bool tc = svsim_tc_eval_cond(mgr, ck->sig_map_off, &(ed->tc_cond));
      const bool check_ok = (ref_now && data_now) ? (ts && tc) : tc;

      const int64_t old_ref  = ck->stamp0;
      const int64_t old_data = ck->stamp1;
      const int64_t ref_time  = ref_now ? inow : old_ref;
      const int64_t data_time = data_now ? inow : old_data;
      const bool have_ref  = ref_now || ck->have0;
      const bool have_data = data_now || ck->have1;

      if (check_ok && have_ref && have_data) {
         const int64_t setup = ck->lim0;
         const int64_t hold  = ck->lim1;
         const int64_t shift = ck->dly1 - ck->dly0;
         const int64_t diff  = data_time - ref_time - shift;
         const int64_t lo    = -setup;
         const bool lo_ok = (setup != 0) ? (diff > lo) : (diff >= lo);
         if (unlikely(lo_ok && diff < hold)) {
            const int64_t stamp_disp = ref_now ? data_time : ref_time;
            const int64_t limit_disp = (diff < 0) ? setup - shift
               : hold + shift;
            svsim_tc_report_viol(m, ck->stage_idx, ck->check_idx,
                                 now, stamp_disp, limit_disp);
         }
      }

      if (ref_now && ts) {
         ck->stamp0 = inow;
         ck->have0  = 1;
      }
      if (data_now && ts) {
         ck->stamp1 = inow;
         ck->have1  = 1;
         svsim_tc_arm_data(mgr, ck, check_id);
      }
      return;
   }

   const bool stamp_cond = svsim_tc_event_occurred(mgr, ck->pin0, ed->ev0_edge, now)
      && svsim_tc_eval_cond(mgr, ck->sig_map_off, &(ed->ev0_cond));
   const bool check_cond = svsim_tc_event_occurred(mgr, ck->pin1, ed->ev1_edge, now)
      && svsim_tc_eval_cond(mgr, ck->sig_map_off, &(ed->ev1_cond));

   if (check_cond) {
      const int64_t limit = ck->lim0;
      switch (ed->kind) {
      case V_TCHECK_SKEW: {
         const int64_t stamp = stamp_cond ? inow : ck->stamp0;
         const bool stamped = ck->have0 || stamp_cond;
         if (unlikely(stamped && (inow - stamp) > limit))
            svsim_tc_report_viol(m, ck->stage_idx, ck->check_idx,
                                 now, stamp, limit);
         break;
      }
      case V_TCHECK_WIDTH:
      case V_TCHECK_PERIOD: {
         if (ck->have0) {
            const int64_t diff = inow - ck->stamp0;
            bool viol = diff < limit;
            if (ed->kind == V_TCHECK_WIDTH)
               viol = viol && (diff > ck->lim1);
            if (unlikely(viol))
               svsim_tc_report_viol(m, ck->stage_idx, ck->check_idx,
                                    now, ck->stamp0, limit);
         }
         break;
      }
      default: {
         const bool fail_simul = (ed->kind == V_TCHECK_HOLD
                                  || ed->kind == V_TCHECK_RECOVERY);
         const int64_t stamp = ck->stamp0;
         bool ok = !ck->have0 || (inow - stamp) >= limit;
         int64_t stamp_disp = stamp;
         if (fail_simul) {
            if (stamp_cond && limit > 0)
               ok = false;
            if (stamp_cond)
               stamp_disp = inow;
         }
         if (unlikely(!ok))
            svsim_tc_report_viol(m, ck->stage_idx, ck->check_idx,
                                 now, stamp_disp, limit);
         break;
      }
      }
   }

   if (stamp_cond) {
      ck->stamp0 = inow;
      ck->have0  = 1;
   }
}

static inline __attribute__((always_inline))
void svsim_tc_eval_target(rt_model_t *m, rt_svsim_mgr_t *mgr,
                          uint32_t check_id, uint8_t mode,
                          uint64_t now, uint32_t iter)
{
   if (likely(mode != 0)) {
      svsim_tc_check_t *ck = &(mgr->tc_checks[check_id]);
      const int64_t inow = (int64_t)now;
      if (mode <= 2) {
         const uint32_t other_pin = (mode == 1) ? ck->pin1 : ck->pin0;
         if (likely(mgr->tc_pins[other_pin].last_event != now)) {
            if (mode == 1) {
               if (ck->have1) {
                  const int64_t diff  = ck->stamp1 - inow;
                  const int64_t setup = ck->lim0;
                  const bool lo_ok = (setup != 0)
                     ? (diff > -setup) : (diff >= -setup);
                  if (unlikely(lo_ok && diff < ck->lim1))
                     svsim_tc_report_viol(
                        m, ck->stage_idx, ck->check_idx, now,
                        ck->stamp1, (diff < 0) ? setup : ck->lim1);
               }
               ck->stamp0 = inow;
               ck->have0  = 1;
            }
            else {
               svsim_tc_sync_ref(mgr, ck);
               if (ck->have0) {
                  const int64_t diff  = inow - ck->stamp0;
                  const int64_t setup = ck->lim0;
                  const bool lo_ok = (setup != 0)
                     ? (diff > -setup) : (diff >= -setup);
                  if (unlikely(lo_ok && diff < ck->lim1))
                     svsim_tc_report_viol(
                        m, ck->stage_idx, ck->check_idx, now,
                        ck->stamp0, (diff < 0) ? setup : ck->lim1);
               }
               ck->stamp1 = inow;
               ck->have1  = 1;
               svsim_tc_arm_data(mgr, ck, check_id);
            }
            return;
         }
      }
      else if (mode == 4) {
         if (likely(mgr->tc_pins[ck->pin1].last_event != now)) {
            ck->stamp0 = inow;
            ck->have0  = 1;
            return;
         }
      }
      else if (mode == 5) {
         if (likely(mgr->tc_pins[ck->pin0].last_event != now)) {
            if (ck->have0 && unlikely((inow - ck->stamp0) < ck->lim0))
               svsim_tc_report_viol(m, ck->stage_idx, ck->check_idx,
                                    now, ck->stamp0, ck->lim0);
            return;
         }
      }
      else if (mode == 6) {
         ck->stamp0 = inow;
         ck->have0  = 1;
         return;
      }
      else if (mode == 7) {
         if (ck->have0) {
            const int64_t diff = inow - ck->stamp0;
            if (unlikely(diff < ck->lim0 && diff > ck->lim1))
               svsim_tc_report_viol(m, ck->stage_idx, ck->check_idx,
                                    now, ck->stamp0, ck->lim0);
         }
         return;
      }
   }
   svsim_tc_eval_one(m, mgr, check_id, now, iter);
}

void rt_svsim_eval_tchecks(rt_model_t *m, rt_svsim_mgr_t *mgr,
                           uint64_t now, uint32_t iter)
{
   const uint32_t ndirty = mgr->tc_dirty.count;
   if (likely(ndirty == 0))
      return;

   const uint32_t *dirty = mgr->tc_dirty.items;
   for (uint32_t i = 0; i < ndirty; i++) {
      svsim_tc_pin_t *pin = &(mgr->tc_pins[dirty[i]]);
      pin->queued = 0;
      pin->last_event = now;
   }

   for (uint32_t i = 0; i < ndirty; i++) {
      svsim_tc_pin_t *pin = &(mgr->tc_pins[dirty[i]]);
      const uint8_t old = pin->old_val;
      const uint8_t cur = pin->cur_val;

      if (pin->inline_ref_ok) {
         const bool pos = (pin->edge_filter == 1);
         if (!svsim_tc_match_edge(pos, old, cur, now))
            continue;
         const int64_t inow = (int64_t)now;
         uint32_t j = 0;
         while (j < pin->armed.count) {
            const uint32_t cid = pin->armed.items[j];
            svsim_tc_eval_target(m, mgr, cid, 1u, now, iter);
            svsim_tc_check_t *ck = &(mgr->tc_checks[cid]);
            if ((__int128)ck->stamp1 + (__int128)ck->lim0 < (__int128)inow) {
               ck->armed = 0;
               pin->armed.items[j] = pin->armed.items[--pin->armed.count];
            }
            else
               j++;
         }
         pin->ref_stamp = inow;
         pin->ref_have  = 1;
         continue;
      }

      if (pin->edge_filter == 1) {
         if (svsim_tc_match_edge(true, old, cur, now)) {
            for (uint32_t t = pin->pos_lo; t < pin->pos_hi; t++)
               svsim_tc_eval_target(m, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, iter);
         }
      }
      else if (pin->edge_filter == 2) {
         if (svsim_tc_match_edge(false, old, cur, now)) {
            for (uint32_t t = pin->neg_lo; t < pin->neg_hi; t++)
               svsim_tc_eval_target(m, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, iter);
         }
      }
      else {
         if (pin->lvl_lo < pin->lvl_hi && (now > 0 || old < 2)) {
            for (uint32_t t = pin->lvl_lo; t < pin->lvl_hi; t++)
               svsim_tc_eval_target(m, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, iter);
         }
         if (pin->pos_lo < pin->pos_hi
             && svsim_tc_match_edge(true, old, cur, now)) {
            for (uint32_t t = pin->pos_lo; t < pin->pos_hi; t++)
               svsim_tc_eval_target(m, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, iter);
         }
         if (pin->neg_lo < pin->neg_hi
             && svsim_tc_match_edge(false, old, cur, now)) {
            for (uint32_t t = pin->neg_lo; t < pin->neg_hi; t++)
               svsim_tc_eval_target(m, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, iter);
         }
      }
   }

   mgr->tc_dirty.count = 0;
}

static void svsim_tchecks_reset(rt_svsim_mgr_t *mgr)
{
   for (uint32_t p = 0; p < mgr->n_tc_pins; p++) {
      svsim_tc_pin_t *pin = &(mgr->tc_pins[p]);
      const uint8_t v = svsim_stage_read_bit0(mgr, pin->net);
      pin->cur_val    = v;
      pin->old_val    = v;
      pin->ref_have   = 0;
      pin->ref_stamp  = 0;
      pin->last_event = TIME_HIGH;
      pin->queued = 0;
      pin->armed.count = 0;
   }
   for (uint32_t c = 0; c < mgr->n_tc_checks; c++) {
      svsim_tc_check_t *ck = &(mgr->tc_checks[c]);
      ck->stamp0        = 0;
      ck->stamp1        = 0;
      ck->last_eval_now = -1;
      ck->last_eval_iter = 0;
      ck->have0         = 0;
      ck->have1         = 0;
      ck->armed         = 0;
   }
   mgr->tc_dirty.count = 0;
}

static void svsim_tchecks_free(rt_svsim_mgr_t *mgr)
{
   if (mgr->tc_pins != NULL) {
      for (uint32_t p = 0; p < mgr->n_tc_pins; p++)
         ACLEAR(mgr->tc_pins[p].armed);
      free(mgr->tc_pins);
      mgr->tc_pins = NULL;
   }
   free(mgr->tc_net_pin);   mgr->tc_net_pin = NULL;
   free(mgr->tc_checks);    mgr->tc_checks = NULL;
   free(mgr->tc_targets);   mgr->tc_targets = NULL;
   free(mgr->tc_sig_nets);  mgr->tc_sig_nets = NULL;
   ACLEAR(mgr->tc_dirty);
   mgr->n_tc_pins = 0;
   mgr->n_tc_checks = 0;
}

static bool svsim_tc_sig_eligible(const rt_svsim_mgr_t *mgr,
                                  const rt_model_t *m, uint32_t stage_idx,
                                  uint32_t sidx,
                                  const rt_tcheck_sig_desc_t *sdescs,
                                  uint32_t *g_out)
{
   if (sdescs[sidx].is_vhdl)
      return false;
   rt_signal_t *sig = NULL;
   uint32_t off = 0, cnt = 0;
   model_tcheck_stage_sig_info(m, stage_idx, sidx, &sig, &off, &cnt);
   if (sig == NULL || cnt != 1
       || (sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC)))
      return false;
   const uint32_t g = svsim_find_exact_net(mgr, sig, off, 1);
   if (g == SVSIM_NONE
       || (mgr->hot[g].flags & (SVSIM_NET_TWO_STATE | SVSIM_NET_MEM)))
      return false;
   if (g_out != NULL)
      *g_out = g;
   return true;
}

static bool svsim_tc_cond_eligible(const rt_svsim_mgr_t *mgr,
                                   const rt_model_t *m, uint32_t stage_idx,
                                   const rt_tcheck_cond_t *c,
                                   const rt_tcheck_sig_desc_t *sdescs)
{
   const int nsig = (c->kind == RT_TC_COND_BIT_MASK) ? 1
      : (c->kind == RT_TC_COND_EQ_SIG) ? 2
      : (c->kind == RT_TC_COND_AND || c->kind == RT_TC_COND_OR) ? c->nargs : 0;
   for (int j = 0; j < nsig; j++) {
      if (!svsim_tc_sig_eligible(mgr, m, stage_idx, c->sigs[j], sdescs, NULL))
         return false;
   }
   return true;
}

static bool svsim_kernel_observed_other(const rt_signal_t *sig,
                                        const rt_watch_t *ignore)
{
   if (sig->shared.flags & (SIG_F_POLL_WATCHED | SIG_F_EXT_READ))
      return true;
   const rt_wakeable_t *ign = ignore != NULL ? &(ignore->wakeable) : NULL;
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
      void *pending = nx->pending;
      if (pending == NULL)
         continue;
      else if (pointer_tag(pending) == 1) {
         if (untag_pointer(pending, rt_wakeable_t) != ign)
            return true;
         continue;
      }
      const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
      for (unsigned j = 0; j < p->count; j++) {
         if (p->wake[j] != NULL && p->wake[j] != ign)
            return true;
      }
   }
   return false;
}

void rt_svsim_prune_unused_pub(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->stage_on || mgr->nstages == 0)
      return;
   if (opt_get_int(OPT_RTL_ISLANDS) != RTL_ISLANDS_HIER
       || opt_get_int(OPT_DEBUG_STMTS))
      return;

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if (!(h->flags & SVSIM_NET_PUB))
         continue;
      if (h->flags & (SVSIM_NET_WATCHED | SVSIM_NET_KOBS
                      | SVSIM_NET_FORCED | SVSIM_NET_GLITCH))
         continue;
      const svsim_net_t *n = &(mgr->nets[g]);
      if (n->inst < mgr->insts.count) {
         const svsim_desc_t *d = &(mgr->insts.items[n->inst].mod->desc);
         if (n->local < d->hdr->nnets
             && (d->nets[n->local].flags & SVSIM_NET_PUB))
            continue;
      }
      if (n->sig != NULL
          && (svsim_kernel_observed_other(n->sig, n->watch)
              || (n->sig->shared.flags & SIG_F_OBSERVED)))
         continue;
      h->flags &= ~SVSIM_NET_PUB;
   }
}

void rt_svsim_adopt_tchecks(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || m == NULL)
      return;

   const uint32_t total = model_tcheck_stage_count(m);
   if (total == 0)
      return;

   if (!mgr->pre_finished && !mgr->finished) {
      svsim_finish(mgr);
      mgr->pre_finished = true;
   }

   const char *no_env = getenv("NVC_SVSIM_NO_TCHECK_ADOPT");
   const bool disabled = !mgr->stage_on
      || opt_get_int(OPT_STRICT_TIMING_CHECKS)
      || (no_env != NULL && *no_env != '\0' && strcmp(no_env, "0") != 0);
   if (disabled) {
      for (uint32_t i = 0; i < total; i++)
         model_tcheck_stage_attach_kernel(m, i);
      return;
   }

   uint8_t *qual = xcalloc(total);
   uint32_t nhosted = 0;
   uint32_t total_checks = 0;
   uint32_t total_sig_map = 0;

   for (uint32_t i = 0; i < total; i++) {
      const rt_tcheck_shape_hdr_t *shdr = NULL;
      const rt_tcheck_entry_desc_t *entries = NULL;
      const rt_tcheck_sig_desc_t *sdescs = NULL;
      model_tcheck_stage_info(m, i, &shdr, &entries, &sdescs);

      bool ok = true;
      uint32_t nact = 0;
      for (uint32_t c = 0; c < shdr->nchecks; c++) {
         uint16_t ev0 = 0, ev1 = 0;
         if (!model_tcheck_stage_check_info(m, i, c, NULL, NULL, NULL, NULL,
                                            &ev0, &ev1))
            continue;
         nact++;
         const rt_tcheck_entry_desc_t *ed = &(entries[c]);
         if (!svsim_tc_sig_eligible(mgr, m, i, ev0, sdescs, NULL)
             || !svsim_tc_sig_eligible(mgr, m, i, ev1, sdescs, NULL)
             || !svsim_tc_cond_eligible(mgr, m, i, &(ed->ev0_cond), sdescs)
             || !svsim_tc_cond_eligible(mgr, m, i, &(ed->ev1_cond), sdescs)
             || !svsim_tc_cond_eligible(mgr, m, i, &(ed->ts_cond), sdescs)
             || !svsim_tc_cond_eligible(mgr, m, i, &(ed->tc_cond), sdescs)) {
            ok = false;
            break;
         }
      }

      if (ok && nact > 0) {
         qual[i] = 1;
         nhosted++;
         total_checks += nact;
         total_sig_map += shdr->nsigs;
      }
      else
         model_tcheck_stage_attach_kernel(m, i);
   }

   if (nhosted == 0) {
      free(qual);
      return;
   }

   mgr->tc_net_pin = xmalloc_array(MAX(mgr->nnets, 1u), sizeof(uint32_t));
   for (uint32_t g = 0; g < mgr->nnets; g++)
      mgr->tc_net_pin[g] = SVSIM_NONE;

   A(svsim_tc_pin_t) pins = AINIT;
   mgr->tc_checks = xcalloc_array(total_checks, sizeof(svsim_tc_check_t));
   mgr->tc_sig_nets = total_sig_map > 0
      ? xmalloc_array(total_sig_map, sizeof(uint32_t)) : NULL;

   typedef struct {
      uint32_t pin;
      uint32_t check_id;
      uint8_t  bucket;   // 0=lvl, 1=pos, 2=neg
      uint8_t  mode;
   } tc_tmp_tgt_t;
   A(tc_tmp_tgt_t) tmp_tgts = AINIT;

   uint32_t ck_idx = 0;
   uint32_t sig_off = 0;

   for (uint32_t i = 0; i < total; i++) {
      if (!qual[i])
         continue;

      const rt_tcheck_shape_hdr_t *shdr = NULL;
      const rt_tcheck_entry_desc_t *entries = NULL;
      const rt_tcheck_sig_desc_t *sdescs = NULL;
      model_tcheck_stage_info(m, i, &shdr, &entries, &sdescs);

      const uint32_t my_sig_off = sig_off;
      for (uint32_t s = 0; s < shdr->nsigs; s++) {
         uint32_t g = SVSIM_NONE;
         if (svsim_tc_sig_eligible(mgr, m, i, s, sdescs, &g)) {
            mgr->tc_sig_nets[my_sig_off + s] = g;
            // Keep condition-read nets live and watched if undriven inputs
            mgr->hot[g].aux |= SVSIM_HAUX_TCHECK;
            if (!mgr->hot[g].written
                && !(mgr->hot[g].slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP))
                && !(mgr->hot[g].aux & SVSIM_HAUX_STAGE_DST)) {
               mgr->hot[g].flags |= SVSIM_NET_INPUT;
               if (mgr->built && mgr->nets[g].watch == NULL
                   && mgr->nets[g].sig != NULL)
                  svsim_watch_input(m, mgr, g);
            }
         }
         else
            mgr->tc_sig_nets[my_sig_off + s] = SVSIM_NONE;
      }
      sig_off += shdr->nsigs;

      for (uint32_t c = 0; c < shdr->nchecks; c++) {
         int64_t lim0 = 0, lim1 = 0, dly0 = 0, dly1 = 0;
         uint16_t ev0 = 0, ev1 = 0;
         if (!model_tcheck_stage_check_info(m, i, c, &lim0, &lim1, &dly0, &dly1,
                                            &ev0, &ev1))
            continue;

         const rt_tcheck_entry_desc_t *ed = &(entries[c]);
         const uint32_t g0 = mgr->tc_sig_nets[my_sig_off + ev0];
         const uint32_t g1 = mgr->tc_sig_nets[my_sig_off + ev1];
         assert(g0 != SVSIM_NONE && g1 != SVSIM_NONE);

         uint32_t p0 = mgr->tc_net_pin[g0];
         if (p0 == SVSIM_NONE) {
            p0 = pins.count;
            mgr->tc_net_pin[g0] = p0;
            svsim_tc_pin_t np = {
               .net           = g0,
               .inline_ref_ok = 1,
               .last_event    = TIME_HIGH,
            };
            APUSH(pins, np);
            mgr->hot[g0].flags |= SVSIM_NET_CC_IN;
            mgr->hot[g0].aux   |= SVSIM_HAUX_TCHECK;
            svsim_need_marks(mgr, g0);
         }

         uint32_t p1 = mgr->tc_net_pin[g1];
         if (p1 == SVSIM_NONE) {
            p1 = pins.count;
            mgr->tc_net_pin[g1] = p1;
            svsim_tc_pin_t np = {
               .net           = g1,
               .inline_ref_ok = 1,
               .last_event    = TIME_HIGH,
            };
            APUSH(pins, np);
            mgr->hot[g1].flags |= SVSIM_NET_CC_IN;
            mgr->hot[g1].aux   |= SVSIM_HAUX_TCHECK;
            svsim_need_marks(mgr, g1);
         }

         const bool no_cond =
            ed->ev0_cond.kind == RT_TC_COND_NONE
            && ed->ev1_cond.kind == RT_TC_COND_NONE
            && ed->ts_cond.kind == RT_TC_COND_NONE
            && ed->tc_cond.kind == RT_TC_COND_NONE;
         const bool delayed = dly0 != 0 || dly1 != 0;

         uint8_t mode0 = 0, mode1 = 0;
         if (no_cond && !delayed) {
            if ((ed->kind == V_TCHECK_SETUPHOLD || ed->kind == V_TCHECK_RECREM)
                && ev0 != ev1) {
               mode0 = 1u;
               mode1 = 2u;
            }
            else if ((ed->kind == V_TCHECK_HOLD || ed->kind == V_TCHECK_RECOVERY)
                     && ev0 != ev1)
               mode0 = 4u;
            else if ((ed->kind == V_TCHECK_SETUP || ed->kind == V_TCHECK_REMOVAL)
                     && ev0 != ev1)
               mode1 = 5u;
            else if (ed->kind == V_TCHECK_WIDTH
                     && (ed->ev0_edge == RT_TC_EDGE_POSEDGE
                         || ed->ev0_edge == RT_TC_EDGE_NEGEDGE)) {
               mode0 = 6u;
               mode1 = 7u;
            }
         }

         const uint32_t cid = ck_idx++;
         mgr->tc_checks[cid] = (svsim_tc_check_t){
            .ed            = ed,
            .stage_idx     = i,
            .check_idx     = c,
            .pin0          = p0,
            .pin1          = p1,
            .sig_map_off   = my_sig_off,
            .lim0          = lim0,
            .lim1          = lim1,
            .dly0          = dly0,
            .dly1          = dly1,
            .last_eval_now = -1,
            .use_ref_pin   = (mode0 == 1u) ? 1u : 0u,
         };

#define ADD_TGT(p_, edge_, m_) do {                                        \
            if ((m_) != 1u) pins.items[(p_)].inline_ref_ok = 0;            \
            switch (edge_) {                                               \
            case RT_TC_EDGE_LEVEL:                                         \
               APUSH(tmp_tgts, ((tc_tmp_tgt_t){ (p_), cid, 0, (m_) }));    \
               break;                                                      \
            case RT_TC_EDGE_POSEDGE:                                       \
               APUSH(tmp_tgts, ((tc_tmp_tgt_t){ (p_), cid, 1, (m_) }));    \
               break;                                                      \
            case RT_TC_EDGE_NEGEDGE:                                       \
               APUSH(tmp_tgts, ((tc_tmp_tgt_t){ (p_), cid, 2, (m_) }));    \
               break;                                                      \
            case RT_TC_EDGE_EDGE:                                          \
               APUSH(tmp_tgts, ((tc_tmp_tgt_t){ (p_), cid, 1, (m_) }));    \
               APUSH(tmp_tgts, ((tc_tmp_tgt_t){ (p_), cid, 2, (m_) }));    \
               break;                                                      \
            }                                                              \
         } while (0)

         ADD_TGT(p0, ed->ev0_edge, mode0);
         if (ev1 != ev0 || ed->ev1_edge != ed->ev0_edge)
            ADD_TGT(p1, ed->ev1_edge, mode1);
#undef ADD_TGT
      }
   }

   free(qual);

   mgr->n_tc_pins   = pins.count;
   mgr->tc_pins     = pins.items;
   mgr->n_tc_checks = ck_idx;

   // Build flat CSR target arrays per pin (lvl, pos, neg)
   uint32_t *cnts = xcalloc_array(MAX(mgr->n_tc_pins, 1u) * 3u, sizeof(uint32_t));
   for (uint32_t t = 0; t < tmp_tgts.count; t++)
      cnts[tmp_tgts.items[t].pin * 3u + tmp_tgts.items[t].bucket]++;

   uint32_t off = 0;
   for (uint32_t p = 0; p < mgr->n_tc_pins; p++) {
      svsim_tc_pin_t *pin = &(mgr->tc_pins[p]);
      const uint32_t nl = cnts[p * 3u + 0];
      const uint32_t np = cnts[p * 3u + 1];
      const uint32_t nn = cnts[p * 3u + 2];
      pin->lvl_lo = off; off += nl; pin->lvl_hi = off;
      pin->pos_lo = off; off += np; pin->pos_hi = off;
      pin->neg_lo = off; off += nn; pin->neg_hi = off;
      if (nl == 0 && nn == 0 && np > 0)
         pin->edge_filter = 1;
      else if (nl == 0 && np == 0 && nn > 0)
         pin->edge_filter = 2;
      else {
         pin->edge_filter = 0;
         pin->inline_ref_ok = 0;
      }
   }

   mgr->tc_targets = off > 0
      ? xmalloc_array(off, sizeof(svsim_tc_target_t)) : NULL;
   memset(cnts, 0, MAX(mgr->n_tc_pins, 1u) * 3u * sizeof(uint32_t));
   for (uint32_t t = 0; t < tmp_tgts.count; t++) {
      const tc_tmp_tgt_t *tt = &(tmp_tgts.items[t]);
      const svsim_tc_pin_t *pin = &(mgr->tc_pins[tt->pin]);
      const uint32_t base = (tt->bucket == 0) ? pin->lvl_lo
         : (tt->bucket == 1) ? pin->pos_lo : pin->neg_lo;
      const uint32_t pos = base + cnts[tt->pin * 3u + tt->bucket]++;
      mgr->tc_targets[pos] = (svsim_tc_target_t){
         .check_id = tt->check_id,
         .mode     = tt->mode,
      };
   }

   free(cnts);
   ACLEAR(tmp_tgts);

   if (mgr->s0_stats != NULL)
      fprintf(stderr, "SVSIM-RT: tchecks total=%u hosted=%u pins=%u checks=%u\n",
              total, nhosted, mgr->n_tc_pins, mgr->n_tc_checks);


}

static bool svsim_commit_mem_elem(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t elem)
{
   const svsim_mem_t *m = net_mem(mgr, g);
   const uint32_t esz = m->esz;
   const size_t off = (size_t)elem * esz;
   uint8_t *ma = mem_a(mgr, g) + off;
   const uint8_t *mna = mem_next_a(mgr, g) + off;
   if (net_two_state(mgr, g)) {
      switch (esz) {
      case 1:
         if (*ma == *mna)
            return false;
         *ma = *mna;
         return true;
      case 2:
         {
            uint16_t a, na;
            memcpy(&a, ma, 2);
            memcpy(&na, mna, 2);
            if (a == na)
               return false;
            memcpy(ma, &na, 2);
            return true;
         }
      case 4:
         {
            uint32_t a, na;
            memcpy(&a, ma, 4);
            memcpy(&na, mna, 4);
            if (a == na)
               return false;
            memcpy(ma, &na, 4);
            return true;
         }
      case 8:
         {
            uint64_t a, na;
            memcpy(&a, ma, 8);
            memcpy(&na, mna, 8);
            if (a == na)
               return false;
            memcpy(ma, &na, 8);
            return true;
         }
      default:
         if (memcmp(ma, mna, esz) == 0)
            return false;
         memcpy(ma, mna, esz);
         return true;
      }
   }
   uint8_t *mb = mem_b(mgr, g) + off;
   const uint8_t *mnb = mem_next_b(mgr, g) + off;
   switch (esz) {
   case 1:
      if (*ma == *mna && *mb == *mnb)
         return false;
      *ma = *mna;
      *mb = *mnb;
      return true;
   case 2:
      {
         uint16_t a, na, b, nb;
         memcpy(&a, ma, 2);
         memcpy(&na, mna, 2);
         memcpy(&b, mb, 2);
         memcpy(&nb, mnb, 2);
         if (a == na && b == nb)
            return false;
         memcpy(ma, &na, 2);
         memcpy(mb, &nb, 2);
         return true;
      }
   case 4:
      {
         uint32_t a, na, b, nb;
         memcpy(&a, ma, 4);
         memcpy(&na, mna, 4);
         memcpy(&b, mb, 4);
         memcpy(&nb, mnb, 4);
         if (a == na && b == nb)
            return false;
         memcpy(ma, &na, 4);
         memcpy(mb, &nb, 4);
         return true;
      }
   case 8:
      {
         uint64_t a, na, b, nb;
         memcpy(&a, ma, 8);
         memcpy(&na, mna, 8);
         memcpy(&b, mb, 8);
         memcpy(&nb, mnb, 8);
         if (a == na && b == nb)
            return false;
         memcpy(ma, &na, 8);
         memcpy(mb, &nb, 8);
         return true;
      }
   default:
      {
         bool changed = false;
         if (memcmp(ma, mna, esz) != 0) {
            memcpy(ma, mna, esz);
            changed = true;
         }
         if (memcmp(mb, mnb, esz) != 0) {
            memcpy(mb, mnb, esz);
            changed = true;
         }
         return changed;
      }
   }
}

static bool svsim_commit_mem_all(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_mem_t *m = net_mem(mgr, g);
   const size_t bytes = m->plane_bytes;
   uint8_t *ma = mem_a(mgr, g);
   const uint8_t *mna = mem_next_a(mgr, g);
   bool changed = false;
   if (memcmp(ma, mna, bytes) != 0) {
      memcpy(ma, mna, bytes);
      changed = true;
   }
   if (!net_two_state(mgr, g)) {
      uint8_t *mb = mem_b(mgr, g);
      const uint8_t *mnb = mem_next_b(mgr, g);
      if (memcmp(mb, mnb, bytes) != 0) {
         memcpy(mb, mnb, bytes);
         changed = true;
      }
   }
   return changed;
}

// The memory elements the samples of this time step wrote
static void svsim_commit_touched(rt_svsim_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->touch.count; i++) {
      const svsim_touch_t *t = &(mgr->touch.items[i]);
      if (mgr->hot[t->net].flags & SVSIM_NET_TOUCHALL)
         continue;   // Compared as a whole below
      if (svsim_commit_mem_elem(mgr, t->net, t->elem))
         svsim_mark_elem(mgr, t->net, t->elem);
   }
   mgr->touch.count = 0;

   for (unsigned i = 0; i < mgr->touch_all.count; i++) {
      const uint32_t g = mgr->touch_all.items[i];
      mgr->hot[g].flags &= ~SVSIM_NET_TOUCHALL;
      if (svsim_commit_mem_all(mgr, g))
         svsim_mark(mgr, g);
   }
   mgr->touch_all.count = 0;
}

static void svsim_flush_publish(rt_svsim_mgr_t *mgr)
{
   // Published nets are deposited once per slot with their final value
   const unsigned n = mgr->pubq.count;
   if (n == 0)
      return;
   const uint32_t *items = mgr->pubq.items;
   const bool direct = (mgr->ops->publish == svsim_kernel_publish)
      && !svsim_tracing();
   if (likely(direct)) {
      rt_model_t *m = mgr->ops_arg;
      for (unsigned i = 0; i < n; i++) {
         if (i + 4 < n) {
            const uint32_t g4 = items[i + 4];
            __builtin_prefetch(&(mgr->hot[g4]));
            __builtin_prefetch(&(mgr->nets[g4]));
         }
         if (i + 2 < n) {
            const uint32_t g2 = items[i + 2];
            const svsim_net_t *n2 = &(mgr->nets[g2]);
            if (n2->sig != NULL)
               __builtin_prefetch(n2->sig);
#ifdef NDEBUG
            __builtin_prefetch(mgr->arena + mgr->hot[g2].a_off);
#else
            if (n2->nelems == 1)
               __builtin_prefetch(net_a(mgr, g2));
#endif
         }
         const uint32_t g = items[i];
         mgr->hot[g].flags &= ~SVSIM_NET_QUEUED;
         svsim_kernel_publish(m, mgr, g);
      }
   }
   else {
      for (unsigned i = 0; i < n; i++) {
         const uint32_t g = items[i];
         mgr->hot[g].flags &= ~SVSIM_NET_QUEUED;
         svsim_publish_now(mgr, g);
      }
   }
   mgr->pubq.count = 0;
}

////////////////////////////////////////////////////////////////////////////////
// Cone dispatch

// The slot entry points run the chunk functions inside one guarded JIT
// batch (svsim_run_guarded): direct native dispatch and the trampoline
// both enter the function with the batch argument array
static __thread jit_scalar_t *svsim_batch_args = NULL;
static __thread tlab_t       *svsim_tlab = NULL;

__attribute__((noinline))
static void svsim_try_resolve_disp(svsim_disp_t *e)
{
   svsim_jit_fn_t *jf = e->aux;
   jit_fast_entry_fn_t jfn = __atomic_load_n(&jf->native_fn, __ATOMIC_ACQUIRE);
   if (jfn == NULL) {
      void *func = jit_try_resolve_native(jf->jit, jf->handle, &jfn);
      if (func == NULL)
         return;
      __atomic_store_n(&jf->native_func, func, __ATOMIC_RELAXED);
      __atomic_store_n(&jf->native_fn, jfn, __ATOMIC_RELEASE);
   }
   e->native_fn = jfn;
   e->aux       = __atomic_load_n(&jf->native_func, __ATOMIC_RELAXED);
   e->native    = 1;
   if (unlikely(svsim_tracing()))
      fprintf(stderr, "svsim: resolved native entry 0x%"PRIxPTR" (func %p) "
              "for local %u\n", (uintptr_t)e->native_fn, e->aux,
              e->local);
}

static inline int32_t svsim_invoke_disp(svsim_disp_t *e, svsim_inst_ctx_t *ctx,
                                        uint32_t mode)
{
   if (likely(e->native)) {
      jit_scalar_t *args = svsim_batch_args;
      assert(args != NULL);
      args[0].pointer = ctx->inst;
      args[1].pointer = ctx->a_base;
      args[2].pointer = ctx;
      args[3].integer = e->local;
      args[4].integer = mode;
      (*e->native_fn)(e->aux, NULL, args, svsim_tlab);
      return (int32_t)args[0].integer;
   }

   const int32_t rc = (*e->fn)(e->aux, ctx, e->local, mode);
   if (e->fn == svsim_jit_chunk)
      svsim_try_resolve_disp(e);
   return rc;
}

static bool census_call(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t mode);

static inline bool svsim_call_impl(rt_svsim_mgr_t *mgr, uint32_t id,
                                   uint32_t mode)
{
   svsim_disp_t *e = &(mgr->disp[id]);
   svsim_inst_ctx_t *ctx = e->ctx;
   if (unlikely(svsim_tls_tile != NULL))
      svsim_tls_tile->st_visits++;
   else
      mgr->n_visits++;
   if ((e->flags & SVSIM_CF_FAST) && mgr->fast2s
       && (mode == SVSIM_MODE_EXACT || mode == SVSIM_MODE_SAMPLE)) {
      // The 2-state variant (svsim.h, "Result of a generated function")
      mode = (mode == SVSIM_MODE_SAMPLE)
         ? SVSIM_MODE_SAMPLE_FAST : SVSIM_MODE_FAST;
      if (likely(svsim_tls_tile == NULL))
         mgr->n_fast++;
   }
   int32_t rc = svsim_invoke_disp(e, ctx, mode);
   if (likely(rc == SVSIM_OK))
      return true;
   else if (rc == SVSIM_SAMPLE_QUIET) {
      if (unlikely(svsim_tls_tile != NULL))
         svsim_tls_tile->sample_quiet = true;
      else
         mgr->sample_quiet = true;
      return true;
   }
   else if (rc > 0) {
      // Deopt: run the exact variant
      if (rc < SVSIM_DEOPT_COUNT && likely(svsim_tls_tile == NULL))
         mgr->n_deopt[rc]++;
      const uint32_t exact = (mode == SVSIM_MODE_SAMPLE_FAST)
         ? SVSIM_MODE_SAMPLE : SVSIM_MODE_EXACT;
      if (mode != exact) {
         rc = svsim_invoke_disp(e, ctx, exact);
         if (rc == SVSIM_OK)
            return true;
         else if (rc == SVSIM_SAMPLE_QUIET) {
            if (unlikely(svsim_tls_tile != NULL))
               svsim_tls_tile->sample_quiet = true;
            else
               mgr->sample_quiet = true;
            return true;
         }
      }
      if (rc > 0)
         fatal_trace("svsim cone %u returned deopt code %d from its exact "
                     "variant", id, rc);
   }
   if (unlikely(svsim_tls_tile != NULL))
      svsim_tls_tile->hit_error = true;
   else
      mgr->error = true;
   return false;
}

static inline bool svsim_call(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t mode)
{
   if (unlikely(mgr->cen != NULL))
      return census_call(mgr, id, mode);
   return svsim_call_impl(mgr, id, mode);
}

// A run of combinational cones of one chunk function in one call
// (SVSIM_MODE_RUN): the cone `id` and each later cone of the run whose
// dirty bit is set.  No cone of a run wakes a cone at or before itself
// (svsim_finish).
static inline bool svsim_call_run(rt_svsim_mgr_t *mgr, uint32_t id)
{
   svsim_disp_t *e = &(mgr->disp[id]);
   svsim_inst_ctx_t *ctx = e->ctx;
   mgr->n_visits++;
   mgr->n_runs++;
   ctx->run_base = (intptr_t)id - (intptr_t)e->local;
   ctx->run_end = e->local + e->run_n;
   const int32_t rc = svsim_invoke_disp(e, ctx, SVSIM_MODE_RUN);
   if (likely(rc == SVSIM_OK))
      return true;
   else if (rc > 0)
      fatal_trace("svsim cone %u returned deopt code %d from a run", id, rc);
   mgr->error = true;
   return false;
}

static bool svsim_count_pass(rt_svsim_mgr_t *mgr, unsigned *passes)
{
   if (!(*mgr->ops->iteration_limit)(mgr->ops_arg, mgr, ++(*passes)))
      return false;
   mgr->error = true;
   return true;
}

static void svsim_self_snap(rt_svsim_mgr_t *mgr, uint32_t id)
{
   ATRIM(mgr->self_snap, 0);
   for (uint32_t i = mgr->self_lo[id]; i < mgr->self_lo[id + 1]; i++) {
      const uint32_t g = mgr->self_nets[i];
      const svsim_net_t *n = &(mgr->nets[g]);
      if (n->nelems > 1) {
         const size_t nchunks = net_mem(mgr, g)->plane_bytes / 8;
         const uint8_t *ma = mem_a(mgr, g);
         const bool two = net_two_state(mgr, g);
         const uint8_t *mb = two ? NULL : mem_b(mgr, g);
         for (size_t k = 0; k < nchunks; k++) {
            const uint64_t a = mem_plane_read64(ma, k);
            const uint64_t b = two ? 0 : mem_plane_read64(mb, k);
            APUSH(mgr->self_snap, (uint32_t)a);
            APUSH(mgr->self_snap, (uint32_t)(a >> 32));
            APUSH(mgr->self_snap, (uint32_t)b);
            APUSH(mgr->self_snap, (uint32_t)(b >> 32));
         }
         continue;
      }
      for (uint32_t k = 0; k < mgr->hot[g].nwords; k++) {
         const uint64_t a = net_a(mgr, g)[k], b = net_b(mgr, g)[k];
         APUSH(mgr->self_snap, (uint32_t)a);
         APUSH(mgr->self_snap, (uint32_t)(a >> 32));
         APUSH(mgr->self_snap, (uint32_t)b);
         APUSH(mgr->self_snap, (uint32_t)(b >> 32));
      }
   }
}

static bool svsim_self_same(rt_svsim_mgr_t *mgr, uint32_t id)
{
   uint32_t j = 0;
   for (uint32_t i = mgr->self_lo[id]; i < mgr->self_lo[id + 1]; i++) {
      const uint32_t g = mgr->self_nets[i];
      const svsim_net_t *n = &(mgr->nets[g]);
      if (n->nelems > 1) {
         const size_t nchunks = net_mem(mgr, g)->plane_bytes / 8;
         const uint8_t *ma = mem_a(mgr, g);
         const bool two = net_two_state(mgr, g);
         const uint8_t *mb = two ? NULL : mem_b(mgr, g);
         for (size_t k = 0; k < nchunks; k++, j += 4) {
            const uint64_t a = mem_plane_read64(ma, k);
            const uint64_t b = two ? 0 : mem_plane_read64(mb, k);
            const uint32_t *s = mgr->self_snap.items + j;
            if (a != (s[0] | ((uint64_t)s[1] << 32))
                || b != (s[2] | ((uint64_t)s[3] << 32)))
               return false;
         }
         continue;
      }
      for (uint32_t k = 0; k < mgr->hot[g].nwords; k++, j += 4) {
         const uint64_t a = net_a(mgr, g)[k], b = net_b(mgr, g)[k];
         const uint32_t *s = mgr->self_snap.items + j;
         if (a != (s[0] | ((uint64_t)s[1] << 32))
             || b != (s[2] | ((uint64_t)s[3] << 32)))
            return false;
      }
   }
   return true;
}

// A combinational cone on a cycle through other combinational cones (of
// other bodies: the lowering keeps such cycles inside one body in the
// kernel, eject_wake_cycles) may store a net more than once in one run, a
// default value and then the value of a branch.  Each such store would
// wake the readers even when the run ends with the value the net had, and
// around the cycle these transient stores wake the cones forever (a ready
// signal of a handshake set to 0 and back to 1 in each cone), where the
// kernel settles.  Its marks wait for the end of the run: then only the
// nets that end with another value wake their readers, test their edges
// and are published, which drops zero-width glitches only (IEEE 1800
// per-time-step equivalence).  self_nets holds every net it writes and
// self_snap their values before the run.
static bool svsim_call_held(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t mode)
{
   assert(!mgr->mark_hold);
   mgr->mark_hold = true;
   svsim_update_mark_slow(mgr);
   const bool ok = svsim_call(mgr, id, mode);
   mgr->mark_hold = false;
   svsim_update_mark_slow(mgr);
   if (!ok)
      return false;

   uint32_t j = 0;
   for (uint32_t i = mgr->self_lo[id]; i < mgr->self_lo[id + 1]; i++) {
      const uint32_t g = mgr->self_nets[i];
      const svsim_net_t *n = &(mgr->nets[g]);
      bool changed = false;
      if (n->nelems > 1) {
         const size_t nchunks = net_mem(mgr, g)->plane_bytes / 8;
         const uint8_t *ma = mem_a(mgr, g);
         const bool two = net_two_state(mgr, g);
         const uint8_t *mb = two ? NULL : mem_b(mgr, g);
         for (size_t k = 0; k < nchunks; k++, j += 4) {
            const uint64_t a = mem_plane_read64(ma, k);
            const uint64_t b = two ? 0 : mem_plane_read64(mb, k);
            const uint32_t *v = mgr->self_snap.items + j;
            changed |= a != (v[0] | ((uint64_t)v[1] << 32))
               || b != (v[2] | ((uint64_t)v[3] << 32));
         }
      }
      else {
         const uint32_t nw = mgr->hot[g].nwords;
         for (uint32_t k = 0; k < nw; k++, j += 4) {
            const uint64_t a = net_a(mgr, g)[k], b = net_b(mgr, g)[k];
            const uint32_t *v = mgr->self_snap.items + j;
            changed |= a != (v[0] | ((uint64_t)v[1] << 32))
               || b != (v[2] | ((uint64_t)v[3] << 32));
         }
      }
      if (changed && !(mgr->hot[g].flags & SVSIM_NET_FORCED))
         svsim_mark(mgr, g);   // A forced net was marked at the store
   }
   return true;
}

////////////////////////////////////////////////////////////////////////////////
// Values put from VPI on nets that cones write

// A value put from VPI on bits of a net (vpi_put_now) stays until one of
// its drivers changes value (IEEE 1800-2017 38.34), as the kernel keeps it
// (put_driver_held).  After a writer of the net ran, a bit with the value
// the writers gave it before takes the value put again, one with another
// value loses the hold (svsim_vhold_resolve).  A forced bit of a net that
// continuous assignments write notes the value they give it, which it
// takes when released (svsim_vhold_release), as in the kernel
// (release_signal_now).  The writers run one at a time for that, not in
// runs or as tables (svsim_vhold_writers).

static svsim_vhold_t *svsim_vhold_find(rt_svsim_mgr_t *mgr, uint32_t g)
{
   for (unsigned i = 0; i < mgr->vholds.count; i++) {
      if (mgr->vholds.items[i].g == g)
         return &(mgr->vholds.items[i]);
   }
   return NULL;
}

static bool svsim_cone_writes(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t g)
{
   for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
      if (mgr->cw[i] == id)
         return true;
   }
   return false;
}

static vlog_node_t svsim_inst_body(const svsim_inst_t *inst);

static vlog_node_t svsim_write_decl(rt_svsim_mgr_t *mgr, uint32_t id,
                                    uint32_t g)
{
   // The declaration of net g that cone id writes, or NULL
   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   const svsim_desc_t *d = &(inst->mod->desc);
   const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
   vlog_node_t body = svsim_inst_body(inst);
   if (body == NULL)
      return NULL;
   for (uint32_t w = 0; w < cd->nwrites; w++) {
      const uint32_t k = d->list[cd->writes + w];
      if (inst->net_ids[k] == g && d->nets[k].decl != SVSIM_NONE
          && d->nets[k].decl < (uint32_t)vlog_decls(body))
         return vlog_decl(body, d->nets[k].decl);
   }
   return NULL;
}

static bool svsim_assign_var(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t g)
{
   // Cone id is a continuous assignment to variable g: a value put on it
   // stays until the assignment runs again, as one a combinational
   // process writes; a release gives it the value of the assignment
   if (mgr->disp[id].kind != SVSIM_CONE_ASSIGN)
      return false;
   vlog_node_t decl = svsim_write_decl(mgr, id, g);
   return decl != NULL && vlog_kind(decl) == V_VAR_DECL;
}

static uint32_t svsim_comb_writer(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // The combinational process or the continuous assignment to a variable
   // that alone writes net g, or SVSIM_NONE
   if (mgr->nets[g].nelems != 1 || mgr->cw_lo[g + 1] - mgr->cw_lo[g] != 1)
      return SVSIM_NONE;
   const uint32_t id = mgr->cw[mgr->cw_lo[g]];
   if (mgr->disp[id].kind != SVSIM_CONE_COMB && !svsim_assign_var(mgr, id, g))
      return SVSIM_NONE;
   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   const svsim_desc_t *d = &(inst->mod->desc);
   const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
   for (uint32_t r = 0; r < cd->nreads; r++) {
      const uint32_t rg = inst->net_ids[d->list[cd->reads + r]];
      if (rg == SVSIM_NONE
          || (mgr->nets[rg].nelems != 1 && !svsim_cone_writes(mgr, id, rg)))
         return SVSIM_NONE;   // Not noted (svsim_vhold_inputs)
   }
   return id;
}

static bool svsim_vhold_inputs(rt_svsim_mgr_t *mgr, svsim_vhold_t *h,
                               bool take)
{
   // The values of the inputs of the process that writes net h->g: noted
   // (take), or whether they are those noted
   const uint32_t id = mgr->cw[mgr->cw_lo[h->g]];
   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   const svsim_desc_t *d = &(inst->mod->desc);
   const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   if (take) {
      ATRIM(h->inputs, 0);
      h->stale = false;
   }
   unsigned j = 0;
   for (uint32_t r = 0; r < cd->nreads; r++) {
      const uint32_t rg = inst->net_ids[d->list[cd->reads + r]];
      if (svsim_cone_writes(mgr, id, rg))
         continue;   // Its own output (a latch), not an input
      svsim_check_fwdq(mgr, rg);
      for (uint32_t w = 0; w < mgr->hot[rg].nwords; w++, j += 2) {
         const uint64_t a = net_a(mgr, rg)[w], b = net_b(mgr, rg)[w];
         if (take) {
            APUSH(h->inputs, a);
            APUSH(h->inputs, b);
         }
         else if (j + 1 >= h->inputs.count || h->inputs.items[j] != a
                  || h->inputs.items[j + 1] != b)
            return false;
      }
   }
   if (take && h->inputs.count == 0)
      APUSH(h->inputs, 0);   // No inputs: count > 0 marks the hold
   return true;
}

static void svsim_vhold_resolve(rt_svsim_mgr_t *mgr, svsim_vhold_t *h)
{
   const uint32_t g = h->g;
   const bool two = net_two_state(mgr, g);
   uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   // A combinational process runs again when an input changes (IEEE
   // 1800-2017 9.2.2.2): what it assigns then takes the place of the value
   // put, which stays otherwise
   const bool ran = h->inputs.count > 0
      && (h->stale || !svsim_vhold_inputs(mgr, h, false));
   // A net keeps the value put while its writers keep their values.  When
   // one of them changes value every bit of the net takes the value of its
   // writers (IEEE 1800-2017 38.34): the bits the writer changed now, the
   // others once the cones of this pass ran (svsim_vhold_flush), so that a
   // writer of other bits that changes value in the same pass is seen
   // with its new value, as the kernel does (put_driver_held)
   bool drv_changed = false;
   for (uint32_t w = 0; w < mgr->hot[g].nwords; w++) {
      const uint64_t bw = two ? 0 : b[w];
      const uint64_t chg = ((a[w] ^ h->pre_a[w]) | (bw ^ h->pre_b[w]))
         & ~h->cmask[w];
      drv_changed |= chg != 0;
   }
   if (drv_changed && !h->pend) {
      h->pend = true;
      mgr->vhold_pend++;
   }
   for (uint32_t w = 0; w < mgr->hot[g].nwords; w++) {
      const uint64_t bw = two ? 0 : b[w];
      const uint64_t same =
         (~((a[w] ^ h->drv_a[w]) | (bw ^ h->drv_b[w])) & h->mask[w])
         | (ran ? 0 : h->cmask[w]);
      h->mask[w] &= same;
      h->cmask[w] &= same;
      // A forced bit keeps the value its writers give it for a release
      const uint64_t fm = h->fmask[w];
      h->drv_a[w] = (h->drv_a[w] & ~fm) | (a[w] & fm);
      h->drv_b[w] = (h->drv_b[w] & ~fm) | (bw & fm);
      const uint64_t m = same | fm;
      a[w] = (a[w] & ~m) | (h->val_a[w] & m);
      if (!two)
         b[w] = (b[w] & ~m) | (h->val_b[w] & m);
   }
   if (mgr->hot[g].aux & SVSIM_HAUX_VAL1_WATCH)
      svsim_sync_val1_net(mgr, g);
   h->checked = true;
}

__attribute__((noinline, cold))
static void svsim_vhold_mark(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // A writer of a forced net with a value put from VPI on other bits
   // stored it: the value is noted before the forced bits take their value
   // back (svsim_forced_store)
   svsim_vhold_t *h = svsim_vhold_find(mgr, g);
   if (h != NULL && !h->checked && svsim_cone_writes(mgr, mgr->vhold_run, g))
      svsim_vhold_resolve(mgr, h);
}

static void svsim_vhold_pre(rt_svsim_mgr_t *mgr, uint32_t id)
{
   // A net with one writer, which gives all its bits a value, keeps the
   // value put or forced while it runs, so that the writer reads it back
   // (a chain of assignments in one cone): svsim_vhold_resolve sees the
   // value the writer gave the bits.  A net with several writers has the
   // bits a writer does not give a value hold the value the writers gave
   // them last.
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   for (unsigned i = 0; i < mgr->vholds.count; i++) {
      svsim_vhold_t *h = &(mgr->vholds.items[i]);
      h->checked = false;
      if (!svsim_cone_writes(mgr, id, h->g))
         continue;
      const uint32_t g = h->g;
      const bool two = net_two_state(mgr, g);
      uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      // The value the writers give the net now, which svsim_vhold_resolve
      // compares with the value after the writer ran
      for (uint32_t w = 0; w < mgr->hot[g].nwords; w++) {
         const uint64_t m = h->mask[w] | h->fmask[w];
         h->pre_a[w] = (a[w] & ~m) | (h->drv_a[w] & m);
         h->pre_b[w] = two ? 0 : ((b[w] & ~m) | (h->drv_b[w] & m));
      }
      if (mgr->cw_lo[g + 1] - mgr->cw_lo[g] < 2)
         continue;
      for (uint32_t w = 0; w < mgr->hot[g].nwords; w++) {
         const uint64_t m = h->mask[w] | h->fmask[w];
         a[w] = (a[w] & ~m) | (h->drv_a[w] & m);
         if (!two)
            b[w] = (b[w] & ~m) | (h->drv_b[w] & m);
      }
      if (mgr->hot[g].aux & SVSIM_HAUX_VAL1_WATCH)
         svsim_sync_val1_net(mgr, g);
   }
}

static void svsim_vhold_unmark(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // The writers of net g, which has no hold any more, run as before but
   // for runs and tables
   for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
      const uint32_t id = mgr->cw[i];
      bool other = false;
      for (unsigned j = 0; j < mgr->vholds.count && !other; j++)
         other = svsim_cone_writes(mgr, id, mgr->vholds.items[j].g);
      for (unsigned j = 0; j < mgr->vwraps.count && !other; j++) {
         svsim_vwrap_t *vw = &(mgr->vwraps.items[j]);
         if (vw->id != id)
            continue;
         svsim_disp_t *e = &(mgr->disp[id]);
         memcpy(&(e->fn), &(vw->fn), sizeof(void *));
         e->native = vw->native;
         ACLEAR(vw->nets);
         mgr->vwraps.items[j] = mgr->vwraps.items[--mgr->vwraps.count];
         break;
      }
   }
}

static void svsim_vhold_prune(rt_svsim_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->vholds.count; ) {
      svsim_vhold_t *h = &(mgr->vholds.items[i]);
      bool any = false;
      for (uint32_t w = 0; w < mgr->hot[h->g].nwords && !any; w++)
         any = (h->mask[w] | h->fmask[w] | h->cmask[w]) != 0;
      if (any) {
         i++;
         continue;
      }
      const uint32_t g = h->g;
      free(h->mask);
      ACLEAR(h->inputs);
      mgr->vholds.items[i] = mgr->vholds.items[--mgr->vholds.count];
      svsim_vhold_unmark(mgr, g);
   }
}

static void svsim_vhold_post(rt_svsim_mgr_t *mgr, uint32_t id)
{
   for (unsigned i = 0; i < mgr->vholds.count; i++) {
      svsim_vhold_t *h = &(mgr->vholds.items[i]);
      if (!h->checked && svsim_cone_writes(mgr, id, h->g))
         svsim_vhold_resolve(mgr, h);
   }
}

__attribute__((noinline, cold))
static bool svsim_vhold_flush(rt_svsim_mgr_t *mgr)
{
   // The cones of this pass ran: the held bits of a net one of whose
   // writers changed value take the value the writers give them
   // (svsim_vhold_resolve).  Whether a net changed.
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   bool any = false;
   for (unsigned i = 0; i < mgr->vholds.count; i++) {
      svsim_vhold_t *h = &(mgr->vholds.items[i]);
      if (!h->pend)
         continue;
      h->pend = false;
      const uint32_t g = h->g;
      const bool two = net_two_state(mgr, g);
      uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      bool changed = false;
      for (uint32_t w = 0; w < mgr->hot[g].nwords; w++) {
         const uint64_t m = h->mask[w];
         const uint64_t na = (a[w] & ~m) | (h->drv_a[w] & m);
         changed |= na != a[w];
         a[w] = na;
         if (!two) {
            const uint64_t nb = (b[w] & ~m) | (h->drv_b[w] & m);
            changed |= nb != b[w];
            b[w] = nb;
         }
         h->mask[w] = 0;
      }
      if (mgr->hot[g].aux & SVSIM_HAUX_VAL1_WATCH)
         svsim_sync_val1_net(mgr, g);
      if (changed) {
         svsim_mark(mgr, g);
         any = true;
      }
   }
   mgr->vhold_pend = 0;
   svsim_vhold_prune(mgr);
   return any;
}

static int32_t svsim_vhold_chunk(void *aux, svsim_inst_ctx_t *ctx,
                                 uint32_t local, uint32_t mode)
{
   // The chunk function of a writer of a net in vholds
   // (svsim_vhold_writers): the writer runs with its marks held until the
   // values put or forced are kept or given up, then the nets it changed
   // are marked, as svsim_call_held does
   rt_svsim_mgr_t *mgr = ctx->mgr;
   svsim_vwrap_t *vw = NULL;
   for (unsigned i = 0; i < mgr->vwraps.count && vw == NULL; i++) {
      const svsim_disp_t *e = &(mgr->disp[mgr->vwraps.items[i].id]);
      if (e->ctx == ctx && e->local == local && e->aux == aux)
         vw = &(mgr->vwraps.items[i]);
   }
   assert(vw != NULL);
   const uint32_t id = vw->id;
   svsim_disp_t *e = &(mgr->disp[id]);

   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   ATRIM(mgr->vhold_snap, 0);
   for (unsigned i = 0; i < vw->nets.count; i++) {
      const uint32_t g = vw->nets.items[i];
      if (mgr->nets[g].nelems != 1)
         continue;
      for (uint32_t w = 0; w < mgr->hot[g].nwords; w++) {
         APUSH(mgr->vhold_snap, net_a(mgr, g)[w]);
         APUSH(mgr->vhold_snap, net_b(mgr, g)[w]);
      }
   }

   assert(mgr->vhold_run == SVSIM_NONE);
   const bool outer_hold = mgr->mark_hold;   // svsim_call_held
   mgr->vhold_run = id;
   mgr->mark_hold = true;
   svsim_update_mark_slow(mgr);
   svsim_vhold_pre(mgr, id);

   memcpy(&(e->fn), &(vw->fn), sizeof(void *));
   e->native = vw->native;
   const int32_t rc = svsim_invoke_disp(e, ctx, mode);
   memcpy(&(vw->fn), &(e->fn), sizeof(void *));   // Resolved since
   vw->native = e->native;
   e->fn = svsim_vhold_chunk;
   e->native = 0;

   mgr->mark_hold = outer_hold;
   svsim_update_mark_slow(mgr);
   svsim_vhold_post(mgr, id);
   mgr->vhold_run = SVSIM_NONE;

   unsigned j = 0;
   for (unsigned i = 0; i < vw->nets.count; i++) {
      const uint32_t g = vw->nets.items[i];
      bool changed = mgr->nets[g].nelems != 1;   // A memory: not noted
      if (!changed) {
         for (uint32_t w = 0; w < mgr->hot[g].nwords; w++, j += 2)
            changed |= net_a(mgr, g)[w] != mgr->vhold_snap.items[j]
               || net_b(mgr, g)[w] != mgr->vhold_snap.items[j + 1];
      }
      if (changed && !(mgr->hot[g].flags & SVSIM_NET_FORCED))
         svsim_mark(mgr, g);   // A forced net was marked at the store
   }
   svsim_vhold_prune(mgr);
   return rc;
}

static inline bool svsim_call_snap(rt_svsim_mgr_t *mgr, uint32_t id,
                                   uint32_t mode)
{
   svsim_self_snap(mgr, id);
   if (mgr->disp[id].hold)
      return svsim_call_held(mgr, id, mode);
   return svsim_call(mgr, id, mode);
}

// A latency-0 cone run: through svsim_call_snap when it has nets in
// self_nets (always_comb self reads, held marks)
static inline bool svsim_call_l0(rt_svsim_mgr_t *mgr, uint32_t id,
                                 uint32_t mode)
{
   if (unlikely(mgr->disp[id].snap))
      return svsim_call_snap(mgr, id, mode);
   return svsim_call(mgr, id, mode);
}

static void svsim_sens_take(rt_svsim_mgr_t *mgr, uint32_t id)
{
   for (uint32_t i = mgr->sens_lo[id]; i < mgr->sens_lo[id + 1]; i++) {
      const svsim_sens_t *e = &(mgr->sens[i]);
      const bool two = !!(mgr->hot[e->net].flags & SVSIM_NET_TWO_STATE);
      if (mgr->nets[e->net].nelems > 1) {
         mgr->sens_snap[2 * i] =
            mem_plane_read64(mem_a(mgr, e->net), e->word) & e->mask;
         mgr->sens_snap[2 * i + 1] = two ? 0
            : (mem_plane_read64(mem_b(mgr, e->net), e->word) & e->mask);
      }
      else {
         mgr->sens_snap[2 * i] = net_a(mgr, e->net)[e->word] & e->mask;
         mgr->sens_snap[2 * i + 1] =
            two ? 0 : (net_b(mgr, e->net)[e->word] & e->mask);
      }
   }
}

// Whether an always @(...) cone with an event table has an event: some
// bit of an event expression differs from its value when the cone last
// started waiting (IEEE 1800-2017 9.4.2).  A change of another bit of the
// same net is not one: the block reads only bits of its event expressions
// after its first run, unless SVSIM_SENS_ALWAYS
__attribute__((noinline))
static bool svsim_sens_event(rt_svsim_mgr_t *mgr, uint32_t id)
{
   for (uint32_t i = mgr->sens_lo[id]; i < mgr->sens_lo[id + 1]; i++) {
      const svsim_sens_t *e = &(mgr->sens[i]);
      const bool two = !!(mgr->hot[e->net].flags & SVSIM_NET_TWO_STATE);
      if (mgr->nets[e->net].nelems > 1) {
         if ((mem_plane_read64(mem_a(mgr, e->net), e->word) & e->mask)
             != mgr->sens_snap[2 * i])
            return true;
         else if (!two
                  && (mem_plane_read64(mem_b(mgr, e->net), e->word) & e->mask)
                     != mgr->sens_snap[2 * i + 1])
            return true;
      }
      else {
         if ((net_a(mgr, e->net)[e->word] & e->mask) != mgr->sens_snap[2 * i])
            return true;
         else if (!two
                  && (net_b(mgr, e->net)[e->word] & e->mask)
                     != mgr->sens_snap[2 * i + 1])
            return true;
      }
   }
   return false;
}

// Drains the latency-0 cones in level order until none is dirty.  Every
// mark at or behind the scan position (a cycle in the global graph) is one
// more pass, which the kernel counts like an update-phase iteration
// Native 1-bit table/LUT evaluator for pure combinational cones with <= 6
// dynamic 1-bit inputs and a single 1-bit output.  Lazily probes the exact
// compiled cone on all 2^nin 2-state input combinations once after reset;
// falls back to the exact cone whenever any input has unknown bits or any
// force is active.
static void svsim_invalidate_const_luts(rt_svsim_mgr_t *mgr, uint32_t g)
{
   mgr->hot[g].aux &= ~SVSIM_HAUX_LUT_CONST;
   for (uint32_t id = 0; id < mgr->ncomb; id++) {
      if (!mgr->disp[id].lut)
         continue;
      svsim_lut_t *lut = &(mgr->luts[mgr->disp_lut[id]]);
      if (!(lut->flags & SVSIM_LUT_CONST))
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *desc = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
      for (uint32_t r = 0; r < cd->nreads; r++) {
         if (inst->net_ids[desc->list[cd->reads + r]] == g) {
            lut->probed = 2;
            mgr->disp[id].lut = 0;
            if (mgr->lut_mask != NULL)
               mgr->lut_mask[id >> 6] &= ~(UINT64_C(1) << (id & 63));
            svsim_drop_v1_only_for_cone(mgr, id);
            if (mgr->pre_luts != NULL) {
               for (uint32_t pi = 0; pi < mgr->n_pre_luts; pi++) {
                  if (mgr->pre_lut_cids[pi] == id) {
                     mgr->pre_luts[pi].probed = 2;
                     break;
                  }
               }
            }
            break;
         }
      }
   }
   if (mgr->ff_lut != NULL) {
      for (uint32_t fi = 0; fi < mgr->nffluts; fi++) {
         svsim_fflut_t *fl = &(mgr->ffluts[fi]);
         const uint32_t k = mgr->fflut_k[fi];
         if (mgr->ff_lut[k] == 0 || !(fl->flags & SVSIM_FFLUT_CONST))
            continue;
         const uint32_t id = mgr->ncomb + k;
         const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
         const svsim_desc_t *desc = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
         bool hit = false;
         for (uint32_t r = 0; r < cd->nreads && !hit; r++)
            hit = inst->net_ids[desc->list[cd->reads + r]] == g;
         if (!hit && (fl->flags & SVSIM_FFLUT_DLY)) {
            const uint32_t og = fl->out_g;
            if (mgr->hot[og].fan_hi == mgr->nets[og].fan_lo + 1) {
               const uint32_t did = mgr->fan[mgr->nets[og].fan_lo]
                  & ~SVSIM_FAN_PROC;
               const svsim_inst_t *di = &(mgr->insts.items[mgr->cone_inst[did]]);
               const svsim_desc_t *dd = &(di->mod->desc);
               const svsim_cone_desc_t *dcd = &(dd->cones[mgr->cone_local[did]]);
               for (uint32_t r = 0; r < dcd->nreads && !hit; r++)
                  hit = di->net_ids[dd->list[dcd->reads + r]] == g;
            }
         }
         if (hit) {
            fl->probed = 2;
            mgr->ff_lut[k] = 0;
            svsim_drop_v1_only_for_cone(mgr, id);
         }
      }
   }
}

static void svsim_lut_apply_inline_mark(rt_svsim_mgr_t *mgr, uint32_t id,
                                        uint32_t li, svsim_lut_t *lut)
{
   if (lut->flags & SVSIM_LUT_HAS_B)
      return;
   const uint32_t raw_g = mgr->lut_raw_g[li];
   const uint32_t og = lut->out_g;
   const svsim_hotrec_t *oh = &(mgr->hot[og]);
   const bool fwd_ok = lut->fwd_off == SVSIM_NONE
      || (mgr->hot[raw_g].flags & SVSIM_NET_SLOW) == SVSIM_NET_FWD;
   if (fwd_ok && (oh->flags & SVSIM_NET_SLOW) == 0
       && (oh->fw_hi - oh->fw_lo) <= 1
       && (oh->ff_hi - oh->fan_hi) <= 1
       && (oh->fw_hi == oh->fw_lo
           || mgr->fanw[oh->fw_lo].w <= UINT16_MAX)) {
      lut->flags |= SVSIM_LUT_INLINE_MARK;
      mgr->luts_fast_flags |= SVSIM_LUT_INLINE_MARK;
      if (oh->fw_hi > oh->fw_lo) {
         lut->fw_w = (uint16_t)mgr->fanw[oh->fw_lo].w;
         lut->u.fw_mask = mgr->fanw[oh->fw_lo].mask;
      }
      else {
         lut->fw_w = 0;
         lut->u.fw_mask = 0;
      }
      lut->ff_k = oh->ff_hi > oh->fan_hi ? mgr->fan[oh->fan_hi] : SVSIM_NONE;
   }
}

typedef enum {
   SVSIM_PROBE_DEFER,
   SVSIM_PROBE_OK,
   SVSIM_PROBE_REJECT,
} svsim_probe_lut_rc_t;

// Probe the exact compiled cone on all input combinations.  The 2-state
// truth table uses the 0/1 combinations; for dead-code pruning the support
// over all four-state values is returned in *supp_out (bit i set iff
// dynamic input i can change the output).  All written nets and inputs are
// saved and restored.
__attribute__((noinline))
static svsim_probe_lut_rc_t svsim_probe_lut_full(rt_svsim_mgr_t *mgr,
                                                 uint32_t id,
                                                 svsim_lut_t *lut,
                                                 uint8_t *supp_out)
{
   if (mgr->in_reset || mgr->t0_pending || mgr->nforced > 0 || mgr->cen != NULL)
      return SVSIM_PROBE_DEFER;

   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   svsim_disp_t *e = &(mgr->disp[id]);
   svsim_inst_ctx_t *ctx = e->ctx;
   uint64_t *arena_a = mgr->arena;
   uint64_t *arena_b = mgr->b_planes ? (mgr->arena + mgr->arena_words) : NULL;

   const uint32_t nin = lut->nin;
   const uint8_t m4 = lut->in_4s_mask;
   const bool out_2s = !!(lut->flags & SVSIM_LUT_OUT_2S);
   const uint32_t ooff = lut->out_off;
   const bool is_comb = e->kind == SVSIM_CONE_COMB;

   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   const svsim_desc_t *d = &(inst->mod->desc);
   const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
   if (cd->nwrites > 16)
      return SVSIM_PROBE_REJECT;

   uint32_t nw = 0;
   uint32_t woff[16];
   uint8_t w2s[16];
   uint64_t save_wa[16], save_wb[16];
   for (uint32_t w = 0; w < cd->nwrites; w++) {
      const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
      if (g == SVSIM_NONE)
         continue;
      const svsim_hotrec_t *wh = &(mgr->hot[g]);
      if (wh->nwords != 1 || mgr->nets[g].nelems != 1)
         return SVSIM_PROBE_REJECT;
      bool dup = false;
      for (uint32_t j = 0; j < nw && !dup; j++)
         dup = woff[j] == wh->a_off;
      if (dup)
         continue;
      woff[nw] = wh->a_off;
      w2s[nw] = net_two_state(mgr, g) ? 1 : 0;
      save_wa[nw] = arena_a[woff[nw]];
      save_wb[nw] = w2s[nw] ? 0 : arena_b[woff[nw]];
      nw++;
   }

   uint64_t save_in_a[6], save_in_b[6];
   for (uint32_t i = 0; i < nin; i++) {
      save_in_a[i] = arena_a[lut->in_off[i]];
      save_in_b[i] = (m4 & (1u << i)) ? arena_b[lut->in_off[i]] : 0;
   }

   mgr->in_probe = true;
   mgr->probe_bad = false;
   svsim_update_mark_slow(mgr);

   uint32_t rad[6], stride[6];
   uint32_t total = 1;
   for (uint32_t i = 0; i < nin; i++) {
      stride[i] = total;
      rad[i] = (supp_out != NULL && (m4 & (1u << i))) ? 4u : 2u;
      total *= rad[i];
   }
   uint8_t *outs = supp_out != NULL ? xmalloc(MAX(total, 1u)) : NULL;

   uint64_t tab_a = 0, tab_b = 0;
   bool ok = true;
   for (uint32_t idx = 0; idx < total && ok; idx++) {
      bool all2 = true;
      uint32_t idx01 = 0;
      for (uint32_t i = 0; i < nin; i++) {
         const uint32_t dg = (idx / stride[i]) % rad[i];
         arena_a[lut->in_off[i]] = dg & 1u;
         if (m4 & (1u << i))
            arena_b[lut->in_off[i]] = (dg >> 1) & 1u;
         if (dg >= 2)
            all2 = false;
         else if (dg)
            idx01 |= 1u << i;
      }
      if (is_comb) {
         for (uint32_t w = 0; w < nw; w++) {
            arena_a[woff[w]] = 0;
            if (!w2s[w])
               arena_b[woff[w]] = 0;
         }
      }
      mgr->probe_marks = 0;
      int32_t rc = svsim_invoke_disp(e, ctx, SVSIM_MODE_EXACT);
      if (rc != SVSIM_OK || mgr->probe_bad) {
         ok = false;
         break;
      }
      const uint64_t oa = arena_a[ooff] & 1u;
      const uint64_t ob = out_2s ? 0 : (arena_b[ooff] & 1u);
      if (outs != NULL)
         outs[idx] = (uint8_t)((ob << 1) | oa);
      if (all2) {
         tab_a |= oa << idx01;
         tab_b |= ob << idx01;
         if (is_comb && oa == 0 && ob == 0) {
            // Verify output is driven rather than latched on this vector
            arena_a[ooff] = 1;
            if (!out_2s)
               arena_b[ooff] = 0;
            mgr->probe_marks = 0;
            rc = svsim_invoke_disp(e, ctx, SVSIM_MODE_EXACT);
            if (rc != SVSIM_OK || mgr->probe_bad
                || (arena_a[ooff] & 1u) != 0
                || (!out_2s && (arena_b[ooff] & 1u) != 0)) {
               ok = false;
               break;
            }
         }
      }
   }

   for (uint32_t i = 0; i < nin; i++) {
      arena_a[lut->in_off[i]] = save_in_a[i];
      if (m4 & (1u << i))
         arena_b[lut->in_off[i]] = save_in_b[i];
   }
   for (uint32_t w = 0; w < nw; w++) {
      arena_a[woff[w]] = save_wa[w];
      if (!w2s[w])
         arena_b[woff[w]] = save_wb[w];
   }

   mgr->in_probe = false;
   svsim_update_mark_slow(mgr);

   if (!ok) {
      free(outs);
      return SVSIM_PROBE_REJECT;
   }

   uint8_t supp = 0;
   if (supp_out != NULL) {
      for (uint32_t k = 0; k < nin; k++) {
         bool dep = false;
         for (uint32_t idx = 0; idx < total && !dep; idx++) {
            if ((idx / stride[k]) % rad[k] != 0)
               continue;
            const uint8_t base = outs[idx];
            for (uint32_t v = 1; v < rad[k]; v++) {
               if (outs[idx + v * stride[k]] != base) {
                  dep = true;
                  break;
               }
            }
         }
         if (dep)
            supp |= (uint8_t)(1u << k);
      }
      *supp_out = supp;
      free(outs);

      if (supp != 0) {
      // Compact the dynamic inputs to those in the support and re-index the
      // 2-state truth table over the kept inputs
      const uint64_t old_tab_a = tab_a;
      const uint64_t old_tab_b = tab_b;
      uint32_t kept_pos[6];
      uint32_t new_in_off[6] = {0};
      uint8_t new_m4 = 0;
      uint8_t new_nin = 0;
      for (uint32_t i = 0; i < nin; i++) {
         if (!(supp & (1u << i)))
            continue;
         kept_pos[new_nin] = i;
         new_in_off[new_nin] = lut->in_off[i];
         if (m4 & (1u << i))
            new_m4 |= (uint8_t)(1u << new_nin);
         new_nin++;
      }
      uint64_t new_tab_a = 0, new_tab_b = 0;
      const uint32_t nnew = UINT32_C(1) << new_nin;
      for (uint32_t ni = 0; ni < nnew; ni++) {
         uint32_t oi = 0;
         for (uint32_t j = 0; j < new_nin; j++) {
            if ((ni >> j) & 1u)
               oi |= 1u << kept_pos[j];
         }
         if ((old_tab_a >> oi) & 1u)
            new_tab_a |= UINT64_C(1) << ni;
         if ((old_tab_b >> oi) & 1u)
            new_tab_b |= UINT64_C(1) << ni;
      }
      lut->nin = new_nin;
      for (uint32_t j = 0; j < 6; j++)
         lut->in_off[j] = j < new_nin ? new_in_off[j] : 0;
      lut->in_4s_mask = new_m4;
      tab_a = new_tab_a;
      tab_b = new_tab_b;
      }
   }

   lut->tab_a = tab_a;
   if (tab_b != 0) {
      lut->u.tab_b = tab_b;
      lut->flags |= SVSIM_LUT_HAS_B;
   }
   else {
      lut->u.tab_b = 0;
      lut->flags &= ~SVSIM_LUT_HAS_B;
   }
   lut->probed = 1;
   return SVSIM_PROBE_OK;
}

__attribute__((noinline))
static bool svsim_probe_lut(rt_svsim_mgr_t *mgr, uint32_t id, svsim_lut_t *lut)
{
   const svsim_probe_lut_rc_t rc = svsim_probe_lut_full(mgr, id, lut, NULL);
   if (rc == SVSIM_PROBE_DEFER)
      return false;
   if (rc == SVSIM_PROBE_REJECT) {
      svsim_disp_t *e = &(mgr->disp[id]);
      lut->probed = 2;
      e->lut = 0;
      if (mgr->lut_mask != NULL)
         mgr->lut_mask[id >> 6] &= ~(UINT64_C(1) << (id & 63));
      svsim_drop_v1_only_for_cone(mgr, id);
      return false;
   }
   const uint32_t li = mgr->disp_lut[id];
   svsim_lut_apply_inline_mark(mgr, id, li, lut);
   return true;
}

__attribute__((always_inline))
static inline bool svsim_eval_lut_body(rt_svsim_mgr_t *mgr, uint32_t id,
                                       uint32_t li, svsim_lut_t *lut,
                                       bool track_s0)
{
   uint8_t *v1 = mgr->val1;
   const uint32_t *io = lut->in_off;
   // Unused inputs read the 0 byte past the arena (svsim_build_val1)
   const uint32_t v0 = v1[io[0]], va = v1[io[1]], vb = v1[io[2]];
   const uint32_t vc = v1[io[3]];
   uint32_t unk = v0 | va | vb | vc;
   uint32_t idx = (v0 & 1u) | ((va & 1u) << 1) | ((vb & 1u) << 2)
      | ((vc & 1u) << 3);
   if (lut->nin > 4) {
      const uint32_t vd = v1[io[4]], ve = v1[io[5]];
      unk |= vd | ve;
      idx |= ((vd & 1u) << 4) | ((ve & 1u) << 5);
   }

   if (unlikely(unk & 2u)) {
      if (unlikely(mgr->val1_dirty))
         svsim_flush_val1_to_arena(mgr);
      return svsim_call_l0(mgr, id, SVSIM_MODE_EXACT);
   }

   const uint8_t flags = lut->flags;
   const uint64_t oa = (lut->tab_a >> idx) & 1u;
   const uint64_t ob = unlikely(flags & SVSIM_LUT_HAS_B)
      ? ((lut->u.tab_b >> idx) & 1u) : 0;
   const uint8_t nval = (uint8_t)((ob << 1) | oa);
   const uint32_t ooff = lut->out_off;

   mgr->n_visits++;
   mgr->n_lut_evals++;

   if (track_s0)
      svsim_s0_note_lut(mgr, li, idx, v1[ooff] != nval, ooff, lut->fwd_off,
                        lut->ff_k);

   if (v1[ooff] == nval)
      return true;

   v1[ooff] = nval;
   const uint32_t foff = lut->fwd_off;
   if (likely(flags & SVSIM_LUT_V1_ONLY)) {
      mgr->val1_dirty = true;
      if (!lut->pad[0]) {
         lut->pad[0] = 1;
         mgr->v1_dirty_luts[mgr->nv1_dirty++] = li;
      }
      if (foff != SVSIM_NONE) {
         mgr->n_fwd++;
         if (v1[foff] == nval)
            return true;
         v1[foff] = nval;
      }
      if (likely(flags & SVSIM_LUT_INLINE_MARK)) {
         if (lut->u.fw_mask != 0) {
            svsim_bits_t *b = &(mgr->l0);
            const uint32_t fw = lut->fw_w;
            b->w[fw] |= lut->u.fw_mask;
            b->s[fw >> 6] |= UINT64_C(1) << (fw & 63);
            if (fw < b->hdr->lo)
               b->hdr->lo = fw;
         }
         if (lut->ff_k != SVSIM_NONE)
            svsim_arm(mgr, lut->ff_k);
         return true;
      }
      svsim_mark_fast(mgr, lut->out_g);
      return true;
   }

   uint64_t *arena_a = mgr->arena;
   arena_a[ooff] = oa;
   if (!(flags & SVSIM_LUT_OUT_2S))
      arena_a[mgr->arena_words + ooff] = ob;

   if (foff != SVSIM_NONE) {
      const uint32_t raw_g = mgr->lut_raw_g[li];
      if (likely((mgr->hot[raw_g].flags & SVSIM_NET_SLOW) == SVSIM_NET_FWD)) {
         mgr->n_fwd++;
         if (v1[foff] == nval)
            return true;
         v1[foff] = nval;
         arena_a[foff] = oa;
         if (!(flags & SVSIM_LUT_FWD_2S))
            arena_a[mgr->arena_words + foff] = ob;
         if (likely(flags & SVSIM_LUT_INLINE_MARK)) {
            if (lut->u.fw_mask != 0) {
               svsim_bits_t *b = &(mgr->l0);
               const uint32_t fw = lut->fw_w;
               b->w[fw] |= lut->u.fw_mask;
               b->s[fw >> 6] |= UINT64_C(1) << (fw & 63);
               if (fw < b->hdr->lo)
                  b->hdr->lo = fw;
            }
            if (lut->ff_k != SVSIM_NONE)
               svsim_arm(mgr, lut->ff_k);
            return true;
         }
         svsim_mark_fast(mgr, lut->out_g);
      }
      else
         svsim_mark_fast(mgr, raw_g);
   }
   else if (likely(flags & SVSIM_LUT_INLINE_MARK)) {
      if (lut->u.fw_mask != 0) {
         svsim_bits_t *b = &(mgr->l0);
         const uint32_t fw = lut->fw_w;
         b->w[fw] |= lut->u.fw_mask;
         b->s[fw >> 6] |= UINT64_C(1) << (fw & 63);
         if (fw < b->hdr->lo)
            b->hdr->lo = fw;
      }
      if (lut->ff_k != SVSIM_NONE)
         svsim_arm(mgr, lut->ff_k);
   }
   else
      svsim_mark_fast(mgr, lut->out_g);

   return true;
}

__attribute__((noinline, cold))
static bool svsim_eval_lut_slow(rt_svsim_mgr_t *mgr, uint32_t id,
                                uint32_t li, svsim_lut_t *lut)
{
   if (mgr->nforced > 0 || mgr->cen != NULL) {
      if (unlikely(mgr->val1_dirty))
         svsim_flush_val1_to_arena(mgr);
      return svsim_call_l0(mgr, id, SVSIM_MODE_EXACT);
   }
   return svsim_eval_lut_body(mgr, id, li, lut, true);
}

static inline bool svsim_eval_lut(rt_svsim_mgr_t *mgr, uint32_t id)
{
   const uint32_t li = mgr->disp_lut[id];
   svsim_lut_t *lut = &(mgr->luts[li]);
   if (unlikely(lut->probed != 1)) {
      if (lut->probed == 2 || !svsim_probe_lut(mgr, id, lut)) {
         if (unlikely(mgr->val1_dirty))
            svsim_flush_val1_to_arena(mgr);
         return svsim_call_l0(mgr, id, SVSIM_MODE_EXACT);
      }
   }
   if (unlikely(mgr->slow_eval))
      return svsim_eval_lut_slow(mgr, id, li, lut);
   return svsim_eval_lut_body(mgr, id, li, lut, false);
}

static bool svsim_settle_l0(rt_svsim_mgr_t *mgr)
{
   svsim_bits_t *b = &(mgr->l0);
   svsim_l0_hdr_t *hdr = b->hdr;
   const uint64_t *lmask = mgr->lut_mask;
   unsigned passes = 0;

   for (;;) {
      const uint32_t w = bits_first_word(b);
      if (w >= b->nw)
         return true;

      // The word is scanned in place: a mark ahead in it is picked up
      // by the next find-first-set, in level order
      uint64_t *wp = &(b->w[w]);
      uint64_t bits = *wp;
      unsigned bit = __builtin_ctzll(bits);
      const uint64_t lm = lmask != NULL ? lmask[w] : 0;
      hdr->lo = w + 1;   // Lowered only by a mark at or behind word w
      for (;;) {
         *wp = bits & ~(UINT64_C(1) << bit);

         const uint32_t id = w * 64 + bit;

         // The context of the next dirty cone of this word is most likely
         // not in the cache (one per instance)
         const uint64_t rest = bits & (bits - 1);
         if (rest != 0) {
            const unsigned nbit = __builtin_ctzll(rest);
            const uint32_t nid = w * 64 + nbit;
            if (lmask != NULL && ((lm >> nbit) & 1u))
               __builtin_prefetch(&(mgr->luts[mgr->disp_lut[nid]]));
            else
               __builtin_prefetch(mgr->disp[nid].ctx);
         }

         if ((lm >> bit) & 1u) {
            if (!svsim_eval_lut(mgr, id))
               return false;
            bits = *wp;
         }
         else {
            svsim_disp_t *const de = &(mgr->disp[id]);
            const uint32_t run_n = de->run_n;
            if (run_n > 1) {
               // The run clears the bits of the cones it evaluates and wakes
               // only later ones: go on from the first dirty cone
               if (!svsim_call_run(mgr, id))
                  return false;
               bits_resummarise(b, w, (id + run_n - 1) >> 6);
               hdr->lo = w;
               break;
            }

            // A cone with an event table runs only on an event; one with
            // self-read or held nets snapshots them before it runs
            const bool self = de->snap;
            if (unlikely(de->flags & (SVSIM_CF_ARM_WAIT | SVSIM_CF_REPORT))
                && mgr->sens_mode != NULL && mgr->sens_mode[id] != 0) {
               // An always @(...) block waiting on part of a net, or an
               // always_comb block that reports violations
               const bool ev = mgr->sens_pend[id] || svsim_sens_event(mgr, id);
               mgr->sens_pend[id] = 0;
               if (unlikely(svsim_tracing()))
                  fprintf(stderr, "svsim: cone %u event table: %s\n", id,
                          ev ? "event" : "no event");
               if (ev) {
                  if (!svsim_call_l0(mgr, id, SVSIM_MODE_EXACT))
                     return false;
                  if (mgr->sens_mode[id] == SVSIM_SENS_FIRST)
                     mgr->sens_mode[id] = SVSIM_SENS_OFF;
                  else
                     svsim_sens_take(mgr, id);
               }
               else if (unlikely(self))
                  svsim_self_snap(mgr, id);   // Not run: nothing changed
            }
            else if (!svsim_call_l0(mgr, id, SVSIM_MODE_EXACT))
               return false;

            bits = *wp;
            if (unlikely(self) && (bits & (UINT64_C(1) << bit))
                && svsim_self_same(mgr, id)) {
               // An always_comb block is woken by its own writes only when
               // a value it reads ends different from what it was
               bits &= ~(UINT64_C(1) << bit);
               *wp = bits;
               if (hdr->lo == w && !(bits & ((UINT64_C(2) << bit) - 1)))
                  hdr->lo = w + 1;
            }
            if (unlikely(de->flags & SVSIM_CF_ARM_WAIT)
                && (bits & (UINT64_C(1) << bit))) {
               // An always @(...) block waits for its event control again
               // only after it ran: its own stores do not wake it
               bits &= ~(UINT64_C(1) << bit);
               *wp = bits;
               if (hdr->lo == w && !(bits & ((UINT64_C(2) << bit) - 1)))
                  hdr->lo = w + 1;
            }
         }
         if (unlikely(hdr->lo <= w)) {
            if (hdr->lo < w) {
               // Woke a cone in an earlier word: start again there
               if (svsim_count_pass(mgr, &passes))
                  return false;
               break;
            }
            hdr->lo = w + 1;
            if ((bits & ((UINT64_C(2) << bit) - 1))
                && svsim_count_pass(mgr, &passes))
               return false;   // Woke a cone at or before this one
         }
         if (bits == 0) {
            b->s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
            break;
         }
         bit = __builtin_ctzll(bits);
      }
   }
}

static inline bool svsim_call_report(rt_svsim_mgr_t *mgr, uint32_t id,
                                     bool *hit_out)
{
   svsim_disp_t *e = &(mgr->disp[id]);
   mgr->n_visits++;
   const int32_t rc = svsim_invoke_disp(e, e->ctx, SVSIM_MODE_SAMPLE);
   if (likely(rc == SVSIM_OK)) {
      *hit_out = false;
      return true;
   }
   else if (rc == SVSIM_REPORT_HIT) {
      *hit_out = true;
      return true;
   }
   else if (rc > 0)
      fatal_trace("svsim report cone %u returned unexpected code %d", id, rc);
   mgr->error = true;
   return false;
}

static void svsim_sync_report_reads(rt_svsim_mgr_t *mgr, uint32_t id)
{
   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   const svsim_desc_t *d = &(inst->mod->desc);
   const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);

   for (uint32_t r = 0; r < cd->nreads; r++) {
      const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (n->sig == NULL)
         continue;
      const bool driven = h->written
         || (h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN));
      if (driven && (!(h->flags & SVSIM_NET_PUB)
                     || (h->flags & SVSIM_NET_QUEUED)))
         svsim_sync_silent(mgr, g);
   }

   if (cd->edge != SVSIM_NONE) {
      const uint32_t cg = inst->net_ids[d->edges[cd->edge].net];
      const svsim_net_t *cn = &(mgr->nets[cg]);
      const svsim_hotrec_t *ch = &(mgr->hot[cg]);
      const bool driven = ch->written
         || (ch->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN));
      if (driven && cn->sig != NULL
          && (!(ch->flags & SVSIM_NET_PUB)
              || (ch->flags & SVSIM_NET_QUEUED)))
         svsim_sync_silent(mgr, cg);
   }
}

static void svsim_run_report_hits(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   const uint32_t nhits = mgr->report_hits.count;
   if (nhits == 0)
      return;

   rt_proc_t *buf[16];
   rt_proc_t **procs = nhits <= ARRAY_LEN(buf)
      ? buf : xmalloc_array(nhits, sizeof(rt_proc_t *));
   uint32_t nprocs = 0;

   for (uint32_t i = 0; i < nhits; i++) {
      const uint32_t id = mgr->report_hits.items[i];
      const uint32_t k = id - mgr->ncomb;
      rt_proc_t *p = mgr->report_proc[k];
      if (p == NULL && m != NULL) {
         p = rt_engine_get_proc(m, mgr->disp[id].ctx->inst,
                                mgr->report_proc_id[k]);
         mgr->report_proc[k] = p;
      }
      if (p != NULL)
         procs[nprocs++] = p;
   }
   mgr->report_hits.count = 0;

   // Run woken kernel report processes in create_seq order before NBA commit
   for (uint32_t i = 1; i < nprocs; i++) {
      rt_proc_t *v = procs[i];
      uint32_t j = i;
      for (; j > 0 && procs[j - 1]->create_seq > v->create_seq; j--)
         procs[j] = procs[j - 1];
      procs[j] = v;
   }

   // If kernel processes executed blocking writes to FF/R-cone inputs earlier
   // in this delta cycle, svsim deferred those ingresses in mgr->defer_in so
   // svsim's arena still holds the pre-edge values while the kernel signals
   // already hold the post-write values.  Temporarily mirror the pre-edge
   // arena values into those kernel signals while the woken report processes
   // run, then restore them before svsim_flush_defer_in runs.
   typedef struct {
      rt_signal_t *sig;
      size_t       off;
      size_t       size;
   } svsim_defer_save_t;
   svsim_defer_save_t *saved_sigs = NULL;
   uint32_t nsaved = 0;
   uint8_t *saved_bytes = NULL;
   if (unlikely(mgr->defer_in.count > 0)) {
      saved_sigs = xmalloc_array(mgr->defer_in.count, sizeof(svsim_defer_save_t));
      size_t total_bytes = 0;
      for (uint32_t i = 0; i < mgr->defer_in.count; i++) {
         const uint32_t g = mgr->defer_in.items[i].net;
         rt_signal_t *sig = mgr->nets[g].sig;
         if (sig == NULL || (mgr->hot[g].flags & SVSIM_NET_FORCED))
            continue;
         bool seen = false;
         for (uint32_t j = 0; j < nsaved; j++) {
            if (saved_sigs[j].sig == sig) {
               seen = true;
               break;
            }
         }
         if (!seen) {
            saved_sigs[nsaved++] = (svsim_defer_save_t){
               .sig  = sig,
               .off  = total_bytes,
               .size = sig->shared.size,
            };
            total_bytes += sig->shared.size;
         }
      }
      if (total_bytes > 0) {
         saved_bytes = xmalloc(total_bytes);
         for (uint32_t j = 0; j < nsaved; j++)
            memcpy(saved_bytes + saved_sigs[j].off,
                   saved_sigs[j].sig->shared.data, saved_sigs[j].size);
      }
      for (uint32_t i = 0; i < mgr->defer_in.count; i++) {
         const uint32_t g = mgr->defer_in.items[i].net;
         if (mgr->nets[g].sig != NULL
             && !(mgr->hot[g].flags & SVSIM_NET_FORCED))
            svsim_sync_silent(mgr, g);
      }
   }

   for (uint32_t i = 0; i < nprocs; i++)
      rt_engine_run_report_proc(m, procs[i]);

   if (unlikely(nsaved > 0)) {
      for (uint32_t j = 0; j < nsaved; j++)
         memcpy(saved_sigs[j].sig->shared.data,
                saved_bytes + saved_sigs[j].off, saved_sigs[j].size);
      free(saved_bytes);
   }
   free(saved_sigs);

   if (procs != buf)
      free(procs);
}

__attribute__((noinline))
static bool svsim_probe_fflut(rt_svsim_mgr_t *mgr, uint32_t k, uint32_t id,
                              svsim_fflut_t *fl)
{
   if (mgr->in_reset || mgr->t0_pending || mgr->nforced > 0 || mgr->cen != NULL)
      return false;

   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   svsim_disp_t *e = &(mgr->disp[id]);
   uint64_t *arena_a = mgr->arena;
   uint64_t *arena_b = mgr->b_planes ? (mgr->arena + mgr->arena_words) : NULL;
   uint64_t *next_a = mgr->arena + mgr->next_words;
   uint64_t *next_b = mgr->b_planes
      ? (mgr->arena + mgr->next_words + mgr->ff_words) : NULL;

   const uint32_t nin = fl->nin;
   const uint8_t m4 = fl->in_4s_mask;
   const bool out_2s = !!(fl->flags & SVSIM_FFLUT_OUT_2S);
   const uint32_t noff = fl->out_next;

   uint64_t orig_a[6], orig_b[6];
   for (uint32_t i = 0; i < nin; i++) {
      const uint32_t o = fl->in_off[i];
      orig_a[i] = arena_a[o];
      orig_b[i] = (m4 & (1u << i)) ? arena_b[o] : 0;
   }
   const uint64_t orig_na = next_a[noff];
   const uint64_t orig_nb = out_2s ? 0 : next_b[noff];

   uint64_t tab_a = 0, tab_b = 0;
   bool ok = true;

   mgr->in_probe = true;
   mgr->in_dly_probe = false;
   mgr->probe_bad = false;
   svsim_update_mark_slow(mgr);

   const uint32_t ncomb = 1u << nin;
   for (uint32_t idx = 0; idx < ncomb; idx++) {
      for (uint32_t i = 0; i < nin; i++) {
         const uint32_t o = fl->in_off[i];
         arena_a[o] = (idx >> i) & 1u;
         if (m4 & (1u << i))
            arena_b[o] = 0;
      }
      // Next value starts at current q (input bit 0), matching uncommitted hold
      next_a[noff] = idx & 1u;
      if (!out_2s)
         next_b[noff] = 0;

      mgr->probe_marks = 0;
      const int32_t rc = svsim_invoke_disp(e, e->ctx, SVSIM_MODE_SAMPLE);
      if (rc < 0 || mgr->probe_bad || mgr->probe_marks > 0) {
         ok = false;
         break;
      }

      const uint64_t oa = next_a[noff] & 1u;
      const uint64_t ob = out_2s ? 0 : (next_b[noff] & 1u);
      tab_a |= oa << idx;
      tab_b |= ob << idx;
   }

   for (uint32_t i = 0; i < nin; i++) {
      const uint32_t o = fl->in_off[i];
      arena_a[o] = orig_a[i];
      if (m4 & (1u << i))
         arena_b[o] = orig_b[i];
   }
   next_a[noff] = orig_na;
   if (!out_2s)
      next_b[noff] = orig_nb;

   if (!ok) {
      mgr->in_probe = false;
      svsim_update_mark_slow(mgr);
      fl->probed = 2;
      mgr->ff_lut[k] = 0;
      svsim_drop_v1_only_for_cone(mgr, id);
      return false;
   }

   fl->tab_a = tab_a;
   fl->tab_b = tab_b;
   if (tab_b != 0)
      fl->flags |= SVSIM_FFLUT_HAS_B;

   // Check whether the next-state table is idempotent in q_cur (bit 0):
   // f(f(q, x), x) == f(q, x) for all 2-state outputs.  When an FF reads its
   // own state (e.g. for X-enable hold), an idempotent FF does not need to
   // re-arm itself after a 2-state toggle.
   bool idemp = true;
   const uint32_t npairs = 1u << (nin - 1);
   for (uint32_t m = 0; m < npairs && idemp; m++) {
      const uint32_t i0 = m << 1;
      const uint32_t i1 = i0 | 1u;
      if (((tab_b >> i0) & 1u) == 0) {
         const uint32_t o0 = (uint32_t)((tab_a >> i0) & 1u);
         const uint32_t nxt = i0 | o0;
         if (((tab_a >> nxt) & 1u) != o0 || ((tab_b >> nxt) & 1u) != 0)
            idemp = false;
      }
      if (((tab_b >> i1) & 1u) == 0) {
         const uint32_t o1 = (uint32_t)((tab_a >> i1) & 1u);
         const uint32_t nxt = i0 | o1;
         if (((tab_a >> nxt) & 1u) != o1 || ((tab_b >> nxt) & 1u) != 0)
            idemp = false;
      }
   }

   // Probe a sole combinational fanout cone for a pure constant-delay 1-bit
   // assign (e.g. assign #D Q = q_r) so commit can schedule the delay directly.
   // Allow out_g to have either no FF readers or only this FF itself.
   const uint32_t og = fl->out_g;
   const bool self_ff_only =
      mgr->hot[og].ff_hi == mgr->hot[og].fan_hi
      || (mgr->hot[og].ff_hi == mgr->hot[og].fan_hi + 1
          && mgr->fan[mgr->hot[og].fan_hi] == k);
   if (mgr->hot[og].fan_hi == mgr->nets[og].fan_lo + 1
       && self_ff_only
       && (mgr->hot[og].flags & SVSIM_NET_SLOW) == 0
       && !svsim_has_sens(mgr, og)) {
      const uint32_t did = mgr->fan[mgr->nets[og].fan_lo] & ~SVSIM_FAN_PROC;
      svsim_disp_t *de = &(mgr->disp[did]);
      if (de->run_n <= 1 && !de->snap && !de->hold
          && !(de->flags & (SVSIM_CF_REPORT | SVSIM_CF_SELF_READ
                            | SVSIM_CF_COPY | SVSIM_CF_ARM_WAIT))
          && (mgr->sens_mode == NULL || mgr->sens_mode[did] == 0)) {
         const svsim_inst_t *di = &(mgr->insts.items[mgr->cone_inst[did]]);
         const svsim_desc_t *dd = &(di->mod->desc);
         const svsim_cone_desc_t *dcd = &(dd->cones[mgr->cone_local[did]]);
         if (!di->link && di->mod->chunk_fn[dcd->chunk] == svsim_jit_chunk
             && dcd->nwrites == 1 && dcd->nreads >= 1 && dcd->nreads <= 8) {
            const uint32_t dg = di->net_ids[dd->list[dcd->writes]];
            const svsim_hotrec_t *dh = &(mgr->hot[dg]);
            bool d_ok = dg != og && dh->width == 1 && !(dh->flags & SVSIM_NET_MEM)
               && dh->nwords == 1
               && !(dh->flags & (SVSIM_NET_GLITCH | SVSIM_NET_FORCED));
            uint32_t dconst[8];
            uint32_t ndconst = 0;
            bool reads_og = false;
            for (uint32_t r = 0; r < dcd->nreads && d_ok; r++) {
               const uint32_t rg = di->net_ids[dd->list[dcd->reads + r]];
               if (rg == og)
                  reads_og = true;
               else {
                  const svsim_hotrec_t *rh = &(mgr->hot[rg]);
                  if (rh->written || rh->slink_in != 0
                      || (rh->flags & SVSIM_NET_FORCED))
                     d_ok = false;
                  else
                     dconst[ndconst++] = rg;
               }
            }
            if (d_ok && reads_og) {
               const uint32_t doff = dh->a_off;
               const bool d_2s = net_two_state(mgr, dg);
               const uint64_t orig_da = arena_a[doff];
               const uint64_t orig_db = d_2s ? 0 : arena_b[doff];
               const uint32_t ooff = fl->in_off[0];
               const uint32_t nvals = out_2s ? 2u : 4u;
               int64_t first_after = 0;
               uint8_t dmap = 0;

               mgr->in_dly_probe = true;
               for (uint32_t v = 0; v < nvals; v++) {
                  arena_a[ooff] = v & 1u;
                  if (!out_2s)
                     arena_b[ooff] = (v >> 1) & 1u;
                  mgr->probe_bad = false;
                  mgr->probe_marks = 0;
                  mgr->probe_dly_calls = 0;
                  const int32_t rc = svsim_invoke_disp(de, de->ctx,
                                                       SVSIM_MODE_EXACT);
                  if (rc < 0 || mgr->probe_bad || mgr->probe_marks > 0
                      || mgr->probe_dly_calls != 1
                      || mgr->probe_dly_g != dg
                      || mgr->probe_dly_after <= 0
                      || mgr->probe_dly_after > UINT32_MAX
                      || (v > 0 && mgr->probe_dly_after != first_after)
                      || arena_a[doff] != orig_da
                      || (!d_2s && arena_b[doff] != orig_db)) {
                     d_ok = false;
                     break;
                  }
                  if (v == 0)
                     first_after = mgr->probe_dly_after;
                  dmap |= (uint8_t)((mgr->probe_dly_bits & 3u) << (2 * v));
               }
               mgr->in_dly_probe = false;
               arena_a[ooff] = orig_a[0];
               if (!out_2s)
                  arena_b[ooff] = orig_b[0];
               arena_a[doff] = orig_da;
               if (!d_2s)
                  arena_b[doff] = orig_db;

               if (d_ok) {
                  de->lut = 0;
                  if (mgr->lut_mask != NULL)
                     mgr->lut_mask[did >> 6] &= ~(UINT64_C(1) << (did & 63));
                  fl->dly_g = dg;
                  fl->dly_after = (uint32_t)first_after;
                  fl->dly_map = dmap;
                  fl->flags |= SVSIM_FFLUT_DLY;
                  if (mgr->hot[og].ff_hi > mgr->hot[og].fan_hi && !idemp)
                     fl->flags |= SVSIM_FFLUT_SELF_ARM;
                  if (ndconst > 0) {
                     fl->flags |= SVSIM_FFLUT_CONST;
                     for (uint32_t i = 0; i < ndconst; i++)
                        mgr->hot[dconst[i]].aux |= SVSIM_HAUX_LUT_CONST;
                  }
                  mgr->nffluts_dly++;
               }
            }
         }
      }
   }

   mgr->in_probe = false;
   svsim_update_mark_slow(mgr);
   fl->probed = 1;
   return true;
}

__attribute__((always_inline))
static inline bool svsim_eval_fflut_body(rt_svsim_mgr_t *mgr, uint32_t k,
                                         uint32_t id, svsim_ffstate_t *fs,
                                         uint32_t fi, svsim_fflut_t *fl,
                                         bool track_s0)
{
   const uint8_t *v1 = mgr->val1;
   const uint32_t *io = fl->in_off;
   // Unused inputs read the 0 byte past the arena (svsim_build_val1)
   const uint32_t v0 = v1[io[0]], va = v1[io[1]], vb = v1[io[2]];
   const uint32_t vc = v1[io[3]], vd = v1[io[4]], ve = v1[io[5]];
   const uint32_t unk = v0 | va | vb | vc | vd | ve;
   const uint32_t idx = (v0 & 1u) | ((va & 1u) << 1) | ((vb & 1u) << 2)
      | ((vc & 1u) << 3) | ((vd & 1u) << 4) | ((ve & 1u) << 5);

   if (unlikely(unk & 2u))
      goto fallback;

   const uint64_t na = (fl->tab_a >> idx) & 1u;
   const uint64_t nb = (fl->flags & SVSIM_FFLUT_HAS_B)
      ? ((fl->tab_b >> idx) & 1u) : 0;
   const uint64_t ca = idx & 1u;

   mgr->n_visits++;
   mgr->n_fflut_evals++;

   if (track_s0)
      svsim_s0_note_fflut(mgr, k, io);

   if ((na == ca) & (nb == 0) & !fs->in_commit) {
      mgr->n_fflut_skip++;
      return true;
   }

   const uint32_t noff = fl->out_next;
   mgr->arena[mgr->next_words + noff] = na;
   if (!(fl->flags & SVSIM_FFLUT_OUT_2S))
      mgr->arena[mgr->next_words + mgr->ff_words + noff] = nb;

   if (!fs->in_commit) {
      fs->in_commit = 1;
      APUSH(mgr->ff_chg, fi);
   }
   return true;

fallback:
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   mgr->cur_ff = k;
   const bool ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
   mgr->cur_ff = SVSIM_NONE;
   if (!ok)
      return false;
   if (!fs->in_commit) {
      fs->in_commit = 1;
      APUSH(mgr->commits, id);
   }
   return true;
}

__attribute__((noinline, cold))
static bool svsim_eval_fflut_slow(rt_svsim_mgr_t *mgr, uint32_t k,
                                  uint32_t id, svsim_ffstate_t *fs,
                                  uint32_t fi, svsim_fflut_t *fl)
{
   if (mgr->nforced > 0 || mgr->cen != NULL) {
      if (unlikely(mgr->val1_dirty))
         svsim_flush_val1_to_arena(mgr);
      mgr->cur_ff = k;
      const bool ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
      mgr->cur_ff = SVSIM_NONE;
      if (!ok)
         return false;
      if (!fs->in_commit) {
         fs->in_commit = 1;
         APUSH(mgr->commits, id);
      }
      return true;
   }
   return svsim_eval_fflut_body(mgr, k, id, fs, fi, fl, true);
}

__attribute__((always_inline))
static inline bool svsim_eval_fflut(rt_svsim_mgr_t *mgr, uint32_t k,
                                    uint32_t id, svsim_ffstate_t *fs)
{
   const uint32_t fi = mgr->ff_lut[k] - 1;
   svsim_fflut_t *fl = &(mgr->ffluts[fi]);
   if (unlikely(fl->probed != 1)) {
      if (fl->probed == 2 || !svsim_probe_fflut(mgr, k, id, fl)) {
         if (unlikely(mgr->val1_dirty))
            svsim_flush_val1_to_arena(mgr);
         mgr->cur_ff = k;
         const bool ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
         mgr->cur_ff = SVSIM_NONE;
         if (!ok)
            return false;
         if (!fs->in_commit) {
            fs->in_commit = 1;
            APUSH(mgr->commits, id);
         }
         return true;
      }
   }
   if (unlikely(mgr->slow_eval))
      return svsim_eval_fflut_slow(mgr, k, id, fs, fi, fl);
   return svsim_eval_fflut_body(mgr, k, id, fs, fi, fl, false);
}

static inline uint64_t svsim_sequdp_pack_inputs(const rt_svsim_mgr_t *mgr,
                                                const svsim_sequdp_rt_t *su,
                                                uint64_t *raw_out)
{
   uint64_t bits = 0, raw = 0;
   const uint64_t *aa = mgr->arena;
   const uint64_t *ab = mgr->arena + mgr->arena_words;
   for (uint32_t j = 0; j < su->ninputs; j++) {
      const uint32_t off = su->in_off[j];
      const uint32_t rv = (uint32_t)(aa[off] & 1u)
         | (su->in_2s[j] ? 0u : (uint32_t)((ab[off] & 1u) << 1));
      const uint32_t v = rv | (rv >> 1);   // z(2) -> x(3) per IEEE 1800-2017 29.6
      raw  |= UINT64_C(1) << (4u * j + rv);
      bits |= UINT64_C(1) << (4u * j + v);
   }
   *raw_out = raw;
   return bits;
}

static inline uint32_t svsim_sequdp_cur_q(const rt_svsim_mgr_t *mgr,
                                          const svsim_sequdp_rt_t *su)
{
   const uint64_t *aa = mgr->arena;
   const uint64_t *ab = mgr->arena + mgr->arena_words;
   const uint32_t v = (uint32_t)(aa[su->out_off] & 1u)
      | (su->out_2s ? 0u : (uint32_t)((ab[su->out_off] & 1u) << 1));
   return v | (v >> 1);
}

static __attribute__((noinline)) void
svsim_eval_sequdp(rt_svsim_mgr_t *mgr, uint32_t k, svsim_ffstate_t *fs)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   const uint32_t si = mgr->ff_sequdp[k] - 1;
   svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);

   uint64_t raw_bits = 0;
   const uint64_t cur_bits = svsim_sequdp_pack_inputs(mgr, su, &raw_bits);
   const uint64_t prev_bits = su->prev_bits;
   const uint64_t raw_prev = su->raw_prev_bits;
   const uint64_t diff_bits = cur_bits ^ prev_bits;
   su->prev_bits = cur_bits;
   su->raw_prev_bits = raw_bits;

   mgr->n_visits++;
   mgr->n_sequdp_evals++;

   // z is x for the table (IEEE 1800-2017 29.6): an input going from z to
   // x is no change and the table is not evaluated
   if (raw_bits == raw_prev || diff_bits == 0)
      return;

   const uint32_t cur_q = svsim_sequdp_cur_q(mgr, su);
   const uint8_t q_bit = (uint8_t)(1u << cur_q);

   uint8_t next_val = SVSIM_SEQ_VAL_X;
   const svsim_seq_row_t *rows = su->rows;
   const uint32_t nrows = su->nrows;
   for (uint32_t i = 0; i < nrows; i++) {
      const svsim_seq_row_t *r = &(rows[i]);
      if ((r->q_allow & q_bit)
          && (((cur_bits & r->cur_reject) | (prev_bits & r->prev_reject)) == 0)
          && (r->edge_col_mask == 0 || (diff_bits & r->edge_col_mask) != 0)) {
         next_val = r->next_val;
         break;
      }
   }

   if (next_val == SVSIM_SEQ_VAL_HOLD)
      return;

   if (next_val == cur_q && !fs->in_commit)
      return;

   const uint32_t noff = su->out_next;
   const uint64_t na = next_val & 1u;
   const uint64_t nb = (next_val >> 1) & 1u;
   mgr->arena[mgr->next_words + noff] = su->out_2s ? (na & ~nb) : na;
   if (!su->out_2s)
      mgr->arena[mgr->next_words + mgr->ff_words + noff] = nb;

   if (!fs->in_commit) {
      fs->in_commit = 1;
      if (unlikely(svsim_tls_tile != NULL))
         APUSH(svsim_tls_tile->sequdp_chg, si);
      else
         APUSH(mgr->sequdp_chg, si);
   }
}

static __attribute__((noinline)) void svsim_commit_sequdps(rt_svsim_mgr_t *mgr)
{
   uint64_t *arena_a = mgr->arena;
   uint64_t *arena_b = mgr->arena + mgr->arena_words;
   uint64_t *next_a = mgr->arena + mgr->next_words;
   uint64_t *next_b = mgr->arena + mgr->next_words + mgr->ff_words;
   const bool fast_ok = !mgr->slow_eval && !unlikely(svsim_tracing());
   for (unsigned i = 0; i < mgr->sequdp_chg.count; i++) {
      const uint32_t si = mgr->sequdp_chg.items[i];
      const svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);
      mgr->ff[su->k].in_commit = 0;
      const uint32_t og = su->out_g;
      if (unlikely(mgr->hot[og].flags & SVSIM_NET_FORCED))
         continue;
      const uint32_t noff = su->out_next;
      const uint32_t ooff = su->out_off;
      const uint64_t na = next_a[noff] & 1u;
      const uint64_t nb = su->out_2s ? 0 : (next_b[noff] & 1u);
      bool chg;
      if (su->out_2s) {
         chg = arena_a[ooff] != na;
         if (chg)
            arena_a[ooff] = na;
      }
      else {
         chg = (arena_a[ooff] != na) | (arena_b[ooff] != nb);
         if (chg) {
            arena_a[ooff] = na;
            arena_b[ooff] = nb;
         }
      }
      if (chg) {
         if (mgr->val1 != NULL)
            mgr->val1[ooff] = (uint8_t)((nb << 1) | na);
         if (likely(fast_ok))
            svsim_mark_fast(mgr, og);
         else
            svsim_mark_ex(mgr, og, false, false);
      }
   }
   mgr->sequdp_chg.count = 0;
}

__attribute__((noinline))
static bool svsim_sample_ff_staged(rt_svsim_mgr_t *mgr, uint32_t k,
                                   uint32_t id, svsim_ffstate_t *fs,
                                   bool allow_fflut)
{
   const uint32_t lo = mgr->ff_staged_lo[k];
   const uint32_t hi = mgr->ff_staged_lo[k + 1];
   const uint64_t now = mgr->model != NULL ? model_now(mgr->model, NULL) : 0;

   bool any_chg = false;
   if (likely(now > 0 && !mgr->in_reset && !mgr->t0_pending)) {
      for (uint32_t i = lo; i < hi; i++) {
         const svsim_ff_staged_t *st = &(mgr->ff_staged[i]);
         if (st->mode == 0) {
            const uint32_t slot = mgr->replay_in_slot[st->read_g];
            if (mgr->replay_in_step[slot] == now) {
               any_chg = true;
               break;
            }
         }
         else {
            for (uint8_t j = 0; j < st->nin; j++) {
               const uint32_t slot = mgr->replay_in_slot[st->in_g[j]];
               if (mgr->replay_in_step[slot] == now) {
                  any_chg = true;
                  break;
               }
            }
            if (any_chg)
               break;
         }
      }
   }

   if (!any_chg) {
      if (allow_fflut && mgr->ff_lut != NULL && mgr->ff_lut[k] != 0)
         return svsim_eval_fflut(mgr, k, id, fs);
      mgr->cur_ff = k;
      const bool ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
      mgr->cur_ff = SVSIM_NONE;
      if (!ok)
         return false;
      if (!fs->in_commit) {
         fs->in_commit = 1;
         APUSH(mgr->commits, id);
      }
      return true;
   }

   mgr->n_ff_staged_hits++;
   mgr->n_replays++;

   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   const uint32_t nst = hi - lo;
   uint8_t saved_stack[16];
   uint8_t *saved = (nst <= 16) ? saved_stack : xmalloc(nst);

   for (uint32_t i = 0; i < nst; i++) {
      svsim_ff_staged_t *st = &(mgr->ff_staged[lo + i]);
      saved[i] = svsim_stage_read_bit0(mgr, st->read_g);
      if (mgr->hot[st->read_g].flags & SVSIM_NET_FORCED)
         continue;

      uint8_t val = saved[i];
      if (st->mode == 0) {
         const uint32_t slot = mgr->replay_in_slot[st->read_g];
         if (mgr->replay_in_step[slot] == now)
            val = mgr->replay_in_old[slot];
      }
      else {
         uint8_t stage_v[6];
         uint8_t unk = 0;
         for (uint8_t j = 0; j < st->nin; j++) {
            const uint32_t g = st->in_g[j];
            const uint32_t slot = mgr->replay_in_slot[g];
            const uint8_t nv = svsim_stage_read_bit0(mgr, g);
            const uint8_t ov = (mgr->replay_in_step[slot] == now)
               ? mgr->replay_in_old[slot] : nv;
            stage_v[j] = (st->le_mask & (1u << j)) ? nv : ov;
            unk |= stage_v[j];
         }
         if (st->probed != 2 && (unk & 2u) == 0 && mgr->nforced == 0) {
            if (!st->probed) {
               svsim_replay_probe(mgr, st->slice_lo, st->slice_hi, st->read_g,
                                  st->in_g, st->nin, &(st->tab_a), &(st->tab_b));
               st->probed = 1;
            }
            uint32_t idx = 0;
            for (uint8_t j = 0; j < st->nin; j++)
               idx |= (uint32_t)(stage_v[j] & 1u) << j;
            val = (uint8_t)((((st->tab_b >> idx) & 1u) << 1)
                            | ((st->tab_a >> idx) & 1u));
         }
         else
            val = svsim_replay_eval_slice(mgr, st->slice_lo, st->slice_hi,
                                          st->read_g, st->in_g, st->nin,
                                          stage_v);
      }

      if (val != saved[i])
         svsim_replay_write_bit0(mgr, st->read_g, val);
   }

   bool ok;
   if (allow_fflut && mgr->ff_lut != NULL && mgr->ff_lut[k] != 0)
      ok = svsim_eval_fflut(mgr, k, id, fs);
   else {
      mgr->cur_ff = k;
      ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
      mgr->cur_ff = SVSIM_NONE;
      if (ok && !fs->in_commit) {
         fs->in_commit = 1;
         APUSH(mgr->commits, id);
      }
   }

   for (uint32_t i = 0; i < nst; i++) {
      const svsim_ff_staged_t *st = &(mgr->ff_staged[lo + i]);
      if (!(mgr->hot[st->read_g].flags & SVSIM_NET_FORCED))
         svsim_replay_write_bit0(mgr, st->read_g, saved[i]);
   }

   if (saved != saved_stack)
      free(saved);

   // Re-arm FF k so the restored new data value is sampled on the next edge
   svsim_arm(mgr, k);
   return ok;
}

static inline __attribute__((always_inline))
bool svsim_sample_ffs_body(rt_svsim_mgr_t *mgr, bool has_staged)
{
   u32_list_t *trig = mgr->trig_cur;
   const uint32_t ncomb = mgr->ncomb;
   const bool verify = mgr->checker_verify;
   const bool own = mgr->report_own;
   const bool cc_active = mgr->ccone_own || verify;
   for (unsigned i = 0; i < trig->count; i++) {
      svsim_egroup_t *eg = &(mgr->groups[trig->items[i]]);
      if (unlikely(eg->cc_hi > eg->cc_lo) && cc_active) {
         if (likely(!verify)) {
            if (eg->pend_ticks == 0)
               APUSH(mgr->ccone_eg_pend, trig->items[i]);
            eg->pend_ticks++;
         }
         const uint32_t end = unlikely(verify) ? eg->cc_hi : eg->cc_active_hi;
         if (likely(!verify)) {
            const uint32_t parked = eg->cc_hi - end;
            mgr->n_ccone_evals += parked;
            mgr->n_ccone_skips += parked;
            mgr->n_ccone_parked_skips += parked;
         }
         for (uint32_t j = eg->cc_lo; j < end; j++) {
            const uint32_t cci = mgr->ccmem[j];
            svsim_ccone_rt_t *cc = &(mgr->ccones[cci]);
            if (cc->last_serial != mgr->serial) {
               cc->last_serial = mgr->serial;
               if (likely(mgr->ccone_own && !verify && cc->last_quiet
                          && !cc->inputs_dirty && !cc->armed
                          && !cc->sticky_disable
                          && (cc->dis_sig == NULL
                              || !model_svsim_read_int_sig(cc->dis_sig)))) {
                  mgr->n_ccone_evals++;
                  mgr->n_ccone_skips++;
                  if (cc->sva != NULL && cc->park_outcome != SVA_Q_NONE) {
                     if (cc->pend_inline_ticks == 0) {
                        cc->pend_inline_outcome = cc->park_outcome;
                        APUSH(mgr->ccone_inline_pend, cci);
                     }
                     cc->pend_inline_ticks++;
                  }
                  continue;
               }
               if (unlikely(verify)) {
                  if (!cc->bound)
                     svsim_bind_ccone(mgr, cc);
                  cc->pre_armed = cc->armed;
               }
               if (!cc->in_ccone_pend) {
                  cc->in_ccone_pend = 1;
                  APUSH(mgr->ccone_pend, cci);
               }
            }
         }
      }
      if (eg->narmed == 0) {
         // No member is armed: the whole group is skipped
         if (unlikely(verify)) {
            for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
               const uint32_t id = mgr->ffmem[j];
               const uint32_t k = id - ncomb;
               svsim_ffstate_t *fs = &(mgr->ff[k]);
               if (fs->is_report && fs->serial != mgr->serial) {
                  fs->serial = mgr->serial;
                  rt_checker_verify_engine_hit(mgr->model,
                                               mgr->disp[id].ctx->inst,
                                               mgr->report_proc_id[k], false);
               }
            }
         }
         mgr->n_ff_skips += eg->mem_hi - eg->mem_lo;
         mgr->n_group_skips++;
         continue;
      }
      if (likely(!verify && mgr->eg_armed != NULL)) {
         const uint32_t base = eg->mem_lo;
         const uint32_t total = eg->mem_hi - base;
         const uint32_t nw = (total + 63) >> 6;
         uint64_t *aw = mgr->eg_armed + eg->armed_wlo;
         uint32_t handled = 0;
         for (uint32_t wi = 0; wi < nw; wi++) {
            uint64_t m = aw[wi];
            while (m != 0) {
               const uint32_t bit = __builtin_ctzll(m);
               m &= m - 1;
               const uint32_t j = base + (wi << 6) + bit;
               const uint32_t id = mgr->ffmem[j];
               const uint32_t k = id - ncomb;
               svsim_ffstate_t *fs = &(mgr->ff[k]);
               handled++;
               if (fs->serial == mgr->serial)
                  continue;   // Already sampled in this delta (other edge)
               if (unlikely(fs->is_report)) {
                  if (!own)
                     continue;
                  fs->serial = mgr->serial;
                  svsim_disarm(mgr, k);
                  mgr->n_ff_runs++;
                  bool hit = false;
                  if (!svsim_call_report(mgr, id, &hit))
                     return false;
                  if (hit) {
                     svsim_arm(mgr, k);
                     mgr->n_report_hits++;
                     APUSH(mgr->report_hits, id);
                  }
                  continue;
               }
               fs->serial = mgr->serial;
               svsim_disarm(mgr, k);   // Marks of its inputs from now on arm it
               mgr->n_ff_runs++;
               if (unlikely(mgr->ff_sequdp != NULL)
                   && unlikely(mgr->ff_sequdp[k] != 0)) {
                  svsim_eval_sequdp(mgr, k, fs);
                  continue;
               }
               if (has_staged
                   && unlikely(mgr->ff_staged_lo[k] < mgr->ff_staged_lo[k + 1])) {
                  if (!svsim_sample_ff_staged(mgr, k, id, fs, true))
                     return false;
                  continue;
               }
               if (mgr->ff_lut != NULL && mgr->ff_lut[k] != 0) {
                  if (!svsim_eval_fflut(mgr, k, id, fs))
                     return false;
                  continue;
               }
               mgr->cur_ff = k;
               mgr->sample_quiet = false;
               const bool ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
               mgr->cur_ff = SVSIM_NONE;
               if (!ok)
                  return false;
               if (mgr->sample_quiet)
                  continue;   // Nothing for the commit to copy
               if (!fs->in_commit) {
                  fs->in_commit = 1;
                  APUSH(mgr->commits, id);
               }
            }
         }
         mgr->n_ff_skips += total - handled;
         continue;
      }
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         const uint32_t id = mgr->ffmem[j];
         const uint32_t k = id - ncomb;
         svsim_ffstate_t *fs = &(mgr->ff[k]);
         if (fs->serial == mgr->serial)
            continue;   // Already sampled in this delta (other edge)
         if (unlikely(fs->is_report)) {
            if (!own && !verify)
               continue;   // Kernel process runs on its own sensitivity
            if (!mgr->ff_armed[k]) {
               mgr->n_ff_skips++;
               if (unlikely(verify)) {
                  fs->serial = mgr->serial;
                  rt_checker_verify_engine_hit(mgr->model,
                                               mgr->disp[id].ctx->inst,
                                               mgr->report_proc_id[k], false);
               }
               continue;
            }
            fs->serial = mgr->serial;
            svsim_disarm(mgr, k);
            mgr->n_ff_runs++;
            bool hit = false;
            if (!svsim_call_report(mgr, id, &hit))
               return false;
            if (hit) {
               // Keep armed so consecutive clock edges with unchanged inputs
               // still re-evaluate and fire the report
               svsim_arm(mgr, k);
               mgr->n_report_hits++;
               if (own)
                  APUSH(mgr->report_hits, id);
            }
            if (unlikely(verify))
               rt_checker_verify_engine_hit(mgr->model,
                                            mgr->disp[id].ctx->inst,
                                            mgr->report_proc_id[k], hit);
            continue;
         }
         else if (!mgr->ff_armed[k]) {
            mgr->n_ff_skips++;
            continue;
         }
         fs->serial = mgr->serial;
         svsim_disarm(mgr, k);   // Marks of its inputs from now on arm it
         mgr->n_ff_runs++;
         if (unlikely(mgr->ff_sequdp != NULL)
             && unlikely(mgr->ff_sequdp[k] != 0)) {
            svsim_eval_sequdp(mgr, k, fs);
            continue;
         }
         if (has_staged
             && unlikely(mgr->ff_staged_lo[k] < mgr->ff_staged_lo[k + 1])) {
            if (!svsim_sample_ff_staged(mgr, k, id, fs, false))
               return false;
            continue;
         }
         mgr->cur_ff = k;
         const bool ok = svsim_call(mgr, id, SVSIM_MODE_SAMPLE);
         mgr->cur_ff = SVSIM_NONE;
         if (!ok)
            return false;
         if (!fs->in_commit) {
            fs->in_commit = 1;
            APUSH(mgr->commits, id);
         }
      }
   }
   trig->count = 0;
   return true;
}

static __attribute__((noinline, cold))
bool svsim_sample_ffs_staged(rt_svsim_mgr_t *mgr)
{
   return svsim_sample_ffs_body(mgr, true);
}

static bool svsim_sample_ffs(rt_svsim_mgr_t *mgr)
{
   if (unlikely(mgr->ff_staged_lo != NULL))
      return svsim_sample_ffs_staged(mgr);
   return svsim_sample_ffs_body(mgr, false);
}

////////////////////////////////////////////////////////////////////////////////
// Kernel slots

static void svsim_t0_events(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   // Observers attached before the simulation started (value-change
   // callbacks of a start-of-simulation callback) see the first value of
   // an always_comb output as a change at 0+0, as when the kernel runs the
   // block; no process waits yet, so only those observers wake.  A value
   // still all x is no change.
   for (unsigned i = 0; i < mgr->t0ev.count; i++) {
      const uint32_t g = mgr->t0ev.items[i];
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      bool known = !!(h->flags & SVSIM_NET_TWO_STATE);
      if (!known) {
         if (n->nelems > 1) {
            const svsim_mem_t *m_mem = net_mem(mgr, g);
            const uint8_t *mb = mem_b(mgr, g);
            for (uint32_t e = 0; e < n->nelems && !known; e++) {
               for (uint32_t w = 0; w < h->nwords && !known; w++) {
                  const uint64_t msk = (w == h->nwords - 1)
                     ? top_mask(h->width) : ~UINT64_C(0);
                  known = (~mem_plane_read_elem(mb, m_mem->esz, e, w)
                           & msk) != 0;
               }
            }
         }
         else {
            const uint64_t *b = net_b(mgr, g);
            for (uint32_t w = 0; w < h->nwords && !known; w++) {
               const uint64_t msk = (w == h->nwords - 1)
                  ? top_mask(h->width) : ~UINT64_C(0);
               known = (~b[w] & msk) != 0;
            }
         }
      }
      if (known && m != NULL && n->sig != NULL)
         model_svsim_t0_event(m, n->sig, n->sig_off, h->width * n->nelems);
   }
   ACLEAR(mgr->t0ev);
}

__attribute__((noinline))
static void svsim_flush_defer_in(rt_svsim_mgr_t *mgr);

// The latency-0 cones woken in the delta cycle that ran $finish (its
// process slot and the settling of model_finish_settle): the continuous assignments
// and port connections complete the cycle as the kernel assignments they
// replace do, but a combinational process (always, always_comb, always @*)
// woken by them would run only in another delta cycle, which the kernel
// does not start.  Such cones stay dirty, so the time step ends there.
// Runs are not used: a run may hold processes.
static bool svsim_settle_l0_finish(rt_svsim_mgr_t *mgr)
{
   svsim_bits_t *b = &(mgr->l0);
   u32_list_t held = AINIT;
   unsigned passes = 0;
   uint32_t last = UINT32_MAX;
   bool ok = true;

   for (;;) {
      const uint32_t w = bits_first_word(b);
      if (w >= b->nw)
         break;

      const uint32_t id = w * 64 + __builtin_ctzll(b->w[w]);
      bits_clear(b, id);

      if (mgr->disp[id].kind == SVSIM_CONE_COMB) {
         APUSH(held, id);
         continue;
      }

      if (last != UINT32_MAX && id <= last
          && svsim_count_pass(mgr, &passes)) {
         ok = false;
         break;
      }
      last = id;

      if (!svsim_call_l0(mgr, id, SVSIM_MODE_EXACT)) {
         ok = false;
         break;
      }
   }

   for (unsigned i = 0; i < held.count; i++)
      bits_set(b, held.items[i]);
   ACLEAR(held);
   return ok;
}

static inline __attribute__((always_inline))
bool svsim_settle_l0_any(rt_svsim_mgr_t *mgr, bool finishing)
{
   for (;;) {
      if (!(finishing ? svsim_settle_l0_finish(mgr) : svsim_settle_l0(mgr)))
         return false;
      else if (likely(mgr->vhold_pend == 0) || !svsim_vhold_flush(mgr))
         return true;
   }
}

// The body of rt_svsim_eval and rt_svsim_eval_finish: `finishing` is a
// constant in each, so the normal slots do not test it
static inline __attribute__((always_inline))
bool svsim_eval_slot(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot,
                     bool finishing)
{
   switch (slot) {
   case SVSIM_SLOT_UPDATE:
      // The cones of inputs changed in the update phase settle before the
      // processes of this delta cycle run.  At 0+0 they run after the
      // processes have started waiting (SLOT_PROCESS), so their first
      // value is an event as for kernel assignments.
      if (unlikely(mgr->t0ev.count > 0))
         svsim_t0_events(m, mgr);
      if (!mgr->t0_pending) {
         if (!svsim_settle_l0_any(mgr, finishing))
            return false;
         if (unlikely(mgr->stage_q.count > 0)
             && !svsim_flush_stages_loop(mgr, finishing))
            return false;
      }
      svsim_flush_publish(mgr);
      if (!mgr->t0_pending && unlikely(mgr->cc_dis_dirty.count > 0))
         svsim_flush_ccone_dis(mgr);
      mgr->phase = PHASE_PROC;
      return true;

   case SVSIM_SLOT_PROCESS:
      {
         assert(mgr->phase == PHASE_PROC);
         if (!mgr->slot_proc_tail) {
            mgr->t0_pending = false;

            if (mgr->trig_cur->count > 0 && !svsim_sample_ffs(mgr))
               return false;

            if (unlikely(mgr->report_hits.count > 0)) {
               // Sync unpublished pre-edge read nets now, before defer_in or
               // combinational settling mutates the arena; rt_svsim_eval runs
               // the woken kernel processes outside jit_batch_begin, then
               // re-enters to finish the slot.
               for (uint32_t i = 0; i < mgr->report_hits.count; i++)
                  svsim_sync_report_reads(mgr, mgr->report_hits.items[i]);
               mgr->slot_proc_tail = true;
               return true;
            }
         }
         mgr->slot_proc_tail = false;

         if (unlikely(mgr->defer_in.count > 0))
            svsim_flush_defer_in(mgr);

         // Delay-free sequential UDPs update in the Active region (IEEE
         // 1800-2017 4.4 / 29.5), after all simultaneously triggered FFs and
         // sequential UDPs have sampled pre-update values, so combinational
         // cones, level-sensitive latches, and Active/#0 observers see the
         // new state before NBA.
         if (unlikely(mgr->sequdp_chg.count > 0))
            svsim_commit_sequdps(mgr);

         if (!svsim_settle_l0_any(mgr, finishing))
            return false;
         if (unlikely(mgr->stage_q.count > 0)
             && !svsim_flush_stages_loop(mgr, finishing))
            return false;

         if (unlikely(mgr->stage_q.count > 0))
         svsim_flush_stages(mgr, 0);
      svsim_flush_publish(mgr);
         if (unlikely(mgr->cc_dis_dirty.count > 0))
            svsim_flush_ccone_dis(mgr);

         // The next delta cycle begins
         u32_list_t *tl = mgr->trig_cur;
         mgr->trig_cur = mgr->trig_next;
         mgr->trig_next = tl;
         mgr->serial++;

         mgr->phase = PHASE_AFTER;
         if (unlikely(!mgr->dclk_done && !finishing && !mgr->t0_pending
                      && mgr->trig_cur->count == 0
                      && mgr->trig_next->count == 0
                      && mgr->nforced == 0)) {
            mgr->dclk_done = true;
            svsim_build_dclk(mgr);
         }
         return true;
      }

   case SVSIM_SLOT_NBA:
      rt_svsim_commit(m, mgr);
      return !mgr->error;
   }

   return true;
}

static bool svsim_eval_inner(rt_model_t *m, rt_svsim_mgr_t *mgr, void *arg)
{
   return svsim_eval_slot(m, mgr, *(svsim_slot_t *)arg, false);
}

static bool svsim_eval_finish_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                    void *arg)
{
   return svsim_eval_slot(m, mgr, *(svsim_slot_t *)arg, true);
}

static inline __attribute__((always_inline))
bool svsim_eval_common(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot,
                       bool finishing)
{
   if (mgr == NULL || !mgr->finished)
      return true;
   else if (mgr->error)
      return false;

   svsim_snapshot_shadows(mgr);

   bool (*fn)(rt_model_t *, rt_svsim_mgr_t *, void *) =
      finishing ? svsim_eval_finish_inner : svsim_eval_inner;
   bool ok = svsim_run_guarded(m, mgr, fn, &slot);
   if (unlikely(mgr->slot_proc_tail)) {
      if (ok && mgr->report_hits.count > 0)
         svsim_run_report_hits(m, mgr);
      else
         mgr->report_hits.count = 0;
      if (!ok) {
         mgr->slot_proc_tail = false;
         return false;
      }
      ok = svsim_run_guarded(m, mgr, fn, &slot);
   }
   return ok;
}

bool rt_svsim_eval(rt_model_t *m, rt_svsim_mgr_t *mgr, svsim_slot_t slot)
{
   return svsim_eval_common(m, mgr, slot, false);
}

bool rt_svsim_eval_finish(rt_model_t *m, rt_svsim_mgr_t *mgr,
                          svsim_slot_t slot)
{
   // The update and process slots of the delta cycle that ran $finish
   // (model_finish_settle): see svsim_settle_l0_finish
   assert(slot != SVSIM_SLOT_NBA);
   return svsim_eval_common(m, mgr, slot, true);
}

void rt_svsim_set_update_loop(rt_svsim_mgr_t *mgr, bool active)
{
   if (mgr != NULL)
      mgr->in_update_loop = active;
}

bool rt_svsim_has_dirty(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->finished)
      return false;
   return mgr->trig_cur->count > 0 || !bits_empty(&(mgr->l0))
      || mgr->pubq.count > 0 || mgr->cc_dis_dirty.count > 0
      || mgr->stage_q.count > 0;
}

bool rt_svsim_has_commits(rt_svsim_mgr_t *mgr)
{
   return mgr != NULL && (mgr->commits.count > 0 || mgr->ff_chg.count > 0
                          || mgr->dnba_due.count > 0);
}

static inline __attribute__((always_inline))
bool svsim_commit_body(rt_svsim_mgr_t *mgr, bool finishing)
{

   assert(mgr->phase == PHASE_AFTER);

   // Commits run in the NBA region, after which the marked processes and
   // edge groups run in the next delta cycle
   if (unlikely(mgr->dnba_due.count > 0))
      svsim_apply_dnbas(mgr);

   if (mgr->ff_chg.count > 0) {
      uint64_t *arena_a = mgr->arena;
      uint64_t *arena_b = mgr->arena + mgr->arena_words;
      uint64_t *next_a = mgr->arena + mgr->next_words;
      uint64_t *next_b = mgr->arena + mgr->next_words + mgr->ff_words;
      const bool dly_ok = !mgr->slow_eval && !unlikely(svsim_tracing());
      for (unsigned i = 0; i < mgr->ff_chg.count; i++) {
         const uint32_t fi = mgr->ff_chg.items[i];
         const svsim_fflut_t *fl = &(mgr->ffluts[fi]);
         const uint32_t k = mgr->fflut_k[fi];
         mgr->ff[k].in_commit = 0;
         const uint32_t noff = fl->out_next;
         const uint32_t ooff = fl->in_off[0];
         const bool out_2s = !!(fl->flags & SVSIM_FFLUT_OUT_2S);
         const uint64_t na = next_a[noff] & 1u;
         const uint64_t nb = out_2s ? 0 : (next_b[noff] & 1u);
         bool chg;
         if (out_2s) {
            chg = arena_a[ooff] != na;
            if (chg)
               arena_a[ooff] = na;
         }
         else {
            chg = (arena_a[ooff] != na) | (arena_b[ooff] != nb);
            if (chg) {
               arena_a[ooff] = na;
               arena_b[ooff] = nb;
            }
         }
         if (chg) {
            const uint32_t v = (uint32_t)((nb << 1) | na);
            if (mgr->val1 != NULL)
               mgr->val1[ooff] = (uint8_t)v;
            const uint32_t og = fl->out_g;
            if ((fl->flags & SVSIM_FFLUT_DLY) && likely(dly_ok)
                && likely((mgr->hot[og].flags & SVSIM_NET_SLOW) == 0)) {
               if (unlikely((fl->flags & SVSIM_FFLUT_SELF_ARM)
                            || (nb != 0 && mgr->hot[og].ff_hi > mgr->hot[og].fan_hi)))
                  svsim_arm(mgr, k);
               const uint8_t dbits = (fl->dly_map >> (v * 2)) & 3u;
               svsim_delay_direct(mgr, fl->dly_g, dbits, fl->dly_after);
            }
            else if (likely(dly_ok))
               svsim_mark_fast(mgr, og);
            else
               svsim_mark_ex(mgr, og, false, false);
         }
      }
      mgr->ff_chg.count = 0;
   }

   assert(mgr->sequdp_chg.count == 0);

   for (unsigned i = 0; i < mgr->commits.count; i++) {
      const uint32_t id = mgr->commits.items[i];
      mgr->ff[id - mgr->ncomb].in_commit = 0;
      if (!svsim_call(mgr, id, SVSIM_MODE_COMMIT))
         return false;
   }
   mgr->commits.count = 0;

   svsim_commit_touched(mgr);

   // A register an earlier update of this step changed: its readers wake
   // even if the last update restored the value
   for (unsigned i = 0; i < mgr->glitches.count; i++) {
      const uint32_t g = mgr->glitches.items[i];
      mgr->hot[g].flags &= ~SVSIM_NET_GLITCHQ;
      svsim_mark(mgr, g);
   }
   mgr->glitches.count = 0;

   if (!svsim_settle_l0_any(mgr, finishing))
      return false;
   if (unlikely(mgr->stage_q.count > 0)
       && !svsim_flush_stages_loop(mgr, finishing))
      return false;

   svsim_flush_publish(mgr);
   if (unlikely(mgr->cc_dis_dirty.count > 0))
      svsim_flush_ccone_dis(mgr);
   return true;
}

static bool svsim_commit_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                               void *arg)
{
   return svsim_commit_body(mgr, false);
}

static bool svsim_commit_finish_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                      void *arg)
{
   return svsim_commit_body(mgr, true);
}

void rt_svsim_commit(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || mgr->error)
      return;

   svsim_snapshot_shadows(mgr);

   (void)svsim_run_guarded(m, mgr, svsim_commit_inner, NULL);
}

void rt_svsim_commit_finish(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   // The NBA region of the time step that ran $finish: the combinational
   // processes woken by the commits need another delta cycle, which is not
   // run (svsim_settle_l0_finish)
   if (mgr == NULL || mgr->error)
      return;

   if (unlikely(mgr->slot_proc_tail)) {
      // A report process called $finish/$fatal and unwound out of
      // svsim_run_report_hits before SVSIM_SLOT_PROCESS finished.
      mgr->report_hits.count = 0;
      svsim_slot_t slot = SVSIM_SLOT_PROCESS;
      if (!svsim_run_guarded(m, mgr, svsim_eval_finish_inner, &slot))
         return;
   }

   svsim_snapshot_shadows(mgr);

   (void)svsim_run_guarded(m, mgr, svsim_commit_finish_inner, NULL);
}

////////////////////////////////////////////////////////////////////////////////
// Concurrent SVA C-cones

static inline int64_t svsim_call_jit_fn(svsim_jit_fn_t *jf, jit_scalar_t *args)
{
   assert(jf != NULL && jf->jit != NULL);
   if (likely(jf->native_fn != NULL)) {
      (*jf->native_fn)(jf->native_func, NULL, args, svsim_tlab);
      return args[0].integer;
   }
   jit_call_args_guarded(jf->jit, jf->handle, args, svsim_tlab);
   const int64_t ret = args[0].integer;
   jit_fast_entry_fn_t jfn = NULL;
   void *func = jit_try_resolve_native(jf->jit, jf->handle, &jfn);
   if (func != NULL) {
      jf->native_func = func;
      jf->native_fn   = jfn;
   }
   return ret;
}

static inline void svsim_ccone_park(rt_svsim_mgr_t *mgr, uint32_t cci)
{
   svsim_ccone_rt_t *cc = &(mgr->ccones[cci]);
   if (cc->cc_parked)
      return;
   svsim_egroup_t *eg = &(mgr->groups[cc->eg_idx]);
   assert(eg->cc_active_hi > eg->cc_lo && cc->eg_pos < eg->cc_active_hi);
   const uint32_t last = --eg->cc_active_hi;
   const uint32_t pos = cc->eg_pos;
   if (pos != last) {
      const uint32_t other = mgr->ccmem[last];
      mgr->ccmem[pos] = other;
      mgr->ccmem[last] = cci;
      mgr->ccones[other].eg_pos = pos;
      cc->eg_pos = last;
   }
   cc->parked_at_tick = eg->ticks;
   cc->cc_parked = 1;
}

static inline void svsim_ccone_unpark(rt_svsim_mgr_t *mgr, uint32_t cci)
{
   svsim_ccone_rt_t *cc = &(mgr->ccones[cci]);
   if (!cc->cc_parked)
      return;
   svsim_egroup_t *eg = &(mgr->groups[cc->eg_idx]);
   assert(eg->cc_active_hi < eg->cc_hi && cc->eg_pos >= eg->cc_active_hi);
   const uint64_t delta = eg->ticks - cc->parked_at_tick;
   if (delta > 0 && cc->sva != NULL && cc->park_outcome != SVA_Q_NONE)
      sva_account_outcome(cc->sva, cc->park_outcome, delta);
   const uint32_t dst = eg->cc_active_hi++;
   const uint32_t pos = cc->eg_pos;
   if (pos != dst) {
      const uint32_t other = mgr->ccmem[dst];
      mgr->ccmem[pos] = other;
      mgr->ccmem[dst] = cci;
      mgr->ccones[other].eg_pos = pos;
      cc->eg_pos = dst;
   }
   cc->cc_parked = 0;
}

static void svsim_fill_ccone_live(rt_svsim_mgr_t *mgr,
                                  const svsim_inst_t *inst,
                                  const svsim_ccone_desc_t *ccd,
                                  uint8_t *live_buf)
{
   const svsim_desc_t *d = &(inst->mod->desc);
   uint32_t off = 0;
   for (uint32_t r = 0; r < ccd->ndis_nets; r++) {
      const uint32_t g = inst->net_ids[d->list[ccd->dis_nets + r]];
      const uint32_t nw = mgr->hot[g].nwords;
      if (likely(nw == 1)) {
         *(uint64_t *)(live_buf + off) = net_a(mgr, g)[0];
         off += 8u;
         *(uint64_t *)(live_buf + off) = net_b(mgr, g)[0];
         off += 8u;
      }
      else {
         const size_t bytes = (size_t)nw * sizeof(uint64_t);
         memcpy(live_buf + off, net_a(mgr, g), bytes);
         off += (uint32_t)bytes;
         memcpy(live_buf + off, net_b(mgr, g), bytes);
         off += (uint32_t)bytes;
      }
   }
}

static void svsim_bind_ccone(rt_svsim_mgr_t *mgr, svsim_ccone_rt_t *cc)
{
   if (cc->bound || mgr->model == NULL)
      return;
   const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
   cc->proc = rt_engine_get_proc(mgr->model, inst->ctx->inst, cc->proc_id);
   cc->sva = cc->proc != NULL ? sva_for_proc(cc->proc) : NULL;
   if (cc->sva != NULL) {
      cc->bound = 1;
      cc->use_dfa = sva_has_dfa(cc->sva) ? 1 : 0;
      cc->has_quiet = sva_probe_quiet(cc->sva, cc->quiet_bits,
                                      SVA_QUIET_MAX_LEAVES) ? 1 : 0;
      if (mgr->ccone_own || mgr->checker_verify)
         sva_set_notify(cc->sva, &(cc->armed));
      if (mgr->checker_verify)
         rt_checker_verify_register_sva(
            mgr->model, cc->sva, !!(cc->flags & SVSIM_CCF_DISABLE_ENGINE));
   }
}

static bool svsim_check_ccone_dis_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                        void *arg)
{
   (void)m;
   const uint32_t g = *(const uint32_t *)arg;
   const uint32_t lo = mgr->cc_dis_lo[g];
   const uint32_t hi = mgr->cc_dis_lo[g + 1u];
   uint64_t stack_buf[32];

   for (uint32_t i = lo; i < hi; i++) {
      svsim_ccone_rt_t *cc = &(mgr->ccones[mgr->cc_dis[i]]);
      if (cc->sticky_disable)
         continue;
      if (!cc->armed && !mgr->checker_verify)
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
      const svsim_ccone_desc_t *ccd = &(inst->mod->desc.ccones[cc->local]);
      svsim_jit_fn_t *jf = &(inst->mod->ccone_dis_fn[cc->local]);
      if (jf->jit == NULL)
         continue;

      uint8_t *live_buf = (uint8_t *)stack_buf;
      uint8_t *heap_buf = NULL;
      if (ccd->dis_bytes > sizeof(stack_buf)) {
         heap_buf = xmalloc(ccd->dis_bytes);
         live_buf = heap_buf;
      }
      svsim_fill_ccone_live(mgr, inst, ccd, live_buf);

      jit_scalar_t args[4];
      args[0].pointer = inst->ctx->inst;
      args[1].pointer = live_buf;
      if (svsim_call_jit_fn(jf, args) != 0)
         cc->sticky_disable = 1;
      free(heap_buf);
   }
   return true;
}

static void svsim_flush_ccone_dis(rt_svsim_mgr_t *mgr)
{
   for (unsigned i = 0; i < mgr->cc_dis_dirty.count; i++) {
      uint32_t gg = mgr->cc_dis_dirty.items[i];
      (void)svsim_check_ccone_dis_inner(mgr->model, mgr, &gg);
   }
   mgr->cc_dis_dirty.count = 0;
}

static void svsim_mark_ccone_in(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (mgr->samp_lo != NULL && mgr->samp_lo[g] < mgr->samp_lo[g + 1u]
       && !mgr->samp_dirty[g]) {
      mgr->samp_dirty[g] = 1;
      APUSH(mgr->shadow_dirty, g);
   }

   if (mgr->cc_in_lo != NULL) {
      const uint32_t lo = mgr->cc_in_lo[g];
      const uint32_t hi = mgr->cc_in_lo[g + 1u];
      if (lo < hi) {
         const int64_t now = mgr->model != NULL
            ? (int64_t)model_now(mgr->model, NULL) : 0;
         for (uint32_t i = lo; i < hi; i++) {
            const uint32_t cci = mgr->cc_in[i];
            svsim_ccone_rt_t *cc = &(mgr->ccones[cci]);
            cc->inputs_dirty = 1;
            cc->last_quiet = 0;
            cc->dirty_step = now;
            if (cc->hist_depth > 0)
               cc->hist_rem = cc->hist_depth + 1u;
            if (cc->cc_parked)
               svsim_ccone_unpark(mgr, cci);
            const svsim_egroup_t *eg = &(mgr->groups[cc->eg_idx]);
            if (eg->pend_ticks > 0 && (mgr->ccone_own || mgr->checker_verify)) {
               cc->pend_inline_ticks = 0;
               cc->pend_inline_outcome = SVA_Q_NONE;
               if (!cc->in_ccone_pend) {
                  if (unlikely(mgr->checker_verify)) {
                     if (!cc->bound)
                        svsim_bind_ccone(mgr, cc);
                     cc->pre_armed = cc->armed;
                  }
                  cc->in_ccone_pend = 1;
                  APUSH(mgr->ccone_pend, cci);
               }
            }
         }
      }
   }

   if (mgr->in_reset || mgr->cc_dis_lo == NULL || mgr->model == NULL
       || (!mgr->ccone_own && !mgr->checker_verify))
      return;
   const uint32_t lo = mgr->cc_dis_lo[g];
   const uint32_t hi = mgr->cc_dis_lo[g + 1u];
   bool any = false;
   for (uint32_t i = lo; i < hi && !any; i++) {
      const svsim_ccone_rt_t *cc = &(mgr->ccones[mgr->cc_dis[i]]);
      if (!cc->sticky_disable && (cc->armed || mgr->checker_verify))
         any = true;
   }
   if (!any)
      return;

   // Defer evaluation until the end of the settled delta so mid-delta
   // transients (e.g. multi-NBA overwrites or comb glitches before settle)
   // do not falsely latch sticky_disable.
   APUSH(mgr->cc_dis_dirty, g);
}

bool rt_svsim_has_ccone_pend(rt_svsim_mgr_t *mgr)
{
   return mgr != NULL
      && (mgr->ccone_pend.count > 0
          || mgr->ccone_eg_pend.count > 0
          || mgr->ccone_inline_pend.count > 0);
}

static bool svsim_eval_ccones_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                    void *arg)
{
   (void)arg;
   const bool own = mgr->ccone_own;
   const bool verify = mgr->checker_verify;
   const int64_t now = m != NULL ? (int64_t)model_now(m, NULL) : 0;
   uint64_t stack_live[32];

   if (unlikely(mgr->cc_dis_dirty.count > 0))
      svsim_flush_ccone_dis(mgr);

   mgr->ccone_wakes.count = 0;

   for (uint32_t i = 0; i < mgr->ccone_pend.count; i++) {
      const uint32_t cci = mgr->ccone_pend.items[i];
      svsim_ccone_rt_t *cc = &(mgr->ccones[cci]);
      cc->in_ccone_pend = 0;
      if (!cc->bound)
         svsim_bind_ccone(mgr, cc);
      if (cc->sva == NULL)
         continue;

      const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
      const svsim_ccone_desc_t *ccd = &(inst->mod->desc.ccones[cc->local]);
      svsim_jit_fn_t *jf = &(inst->mod->ccone_eval_fn[cc->local]);
      if (jf->jit == NULL)
         continue;

      uint8_t *live_buf = (uint8_t *)stack_live;
      uint8_t *heap_buf = NULL;
      if (ccd->dis_bytes > sizeof(stack_live)) {
         heap_buf = xmalloc(ccd->dis_bytes);
         live_buf = heap_buf;
      }
      if (ccd->ndis_nets > 0)
         svsim_fill_ccone_live(mgr, inst, ccd, live_buf);

      uint64_t out[3] = { 0, 0, 0 };
      jit_scalar_t *args = svsim_batch_args;
      args[0].pointer = inst->ctx->inst;
      args[1].pointer = live_buf;
      args[2].pointer = inst->ccone_shadow;
      args[3].pointer = cc->hist_buf;
      args[4].pointer = out;
      (void)svsim_call_jit_fn(jf, args);
      free(heap_buf);

      const uint64_t leaf_mask = out[0];
      int disable_now = out[2] != 0 ? 1 : 0;

      if (cc->flags & SVSIM_CCF_DISABLE_ENGINE) {
         if (disable_now == 0 && cc->sticky_disable)
            disable_now = 2;
         cc->sticky_disable = 0;
      }
      else if (cc->dis_sig != NULL) {
         if (disable_now == 0 && model_svsim_read_int_sig(cc->dis_sig))
            disable_now = 2;
         if (own)
            model_svsim_clear_int_sig(cc->dis_sig);
      }

      mgr->n_ccone_evals++;

      const uint8_t armed = unlikely(verify) ? cc->pre_armed : cc->armed;
      const bool quiet_leaf = (cc->has_quiet
         && leaf_mask < (UINT64_C(1) << SVA_QUIET_MAX_LEAVES)
         && ((cc->quiet_bits[leaf_mask >> 6] >> (leaf_mask & 63)) & 1));
      const bool fast_skip = (armed == 0)
         && (disable_now == 1 || quiet_leaf);

      const bool need_pass =
         !!(cc->flags & (SVSIM_CCF_HAS_PASS | SVSIM_CCF_IS_COVER));

      if (unlikely(verify)) {
         rt_checker_verify_engine_sva(m, cc->sva, leaf_mask, disable_now,
                                      fast_skip, fast_skip, armed != 0,
                                      cc->armed != 0, need_pass);
         continue;
      }

      if (!own)
         continue;

      if (cc->hist_rem > 0 && cc->dirty_step < now)
         cc->hist_rem--;

      if (fast_skip) {
         mgr->n_ccone_skips++;
         const sva_quiet_outcome_t outcome =
            sva_quiet_outcome(cc->sva, leaf_mask, disable_now);
         sva_account_outcome(cc->sva, outcome, 1);
         cc->park_outcome = outcome;
         if (mgr->arm_on && cc->hist_rem == 0 && cc->dirty_step < now) {
            cc->inputs_dirty = 0;
            cc->last_quiet = 1;
            svsim_ccone_park(mgr, cci);
         }
         continue;
      }
      cc->last_quiet = 0;
      cc->park_outcome = SVA_Q_NONE;

      mgr->n_ccone_ticks++;
      if (likely(cc->use_dfa)) {
         if (unlikely(sva_dfa_tick_engine(cc->sva, leaf_mask, disable_now))
             && cc->proc != NULL) {
            mgr->n_ccone_wakes++;
            APUSH(mgr->ccone_wakes, cc->proc);
         }
      }
      else {
         (void)sva_tick(cc->sva, leaf_mask, disable_now);

         const unsigned fails = sva_result(cc->sva, SVA_RESULT_FAIL_ACTIONS);
         const unsigned passes = need_pass
            ? sva_result(cc->sva, SVA_RESULT_PASS_ACTIONS) : 0;
         const unsigned events = sva_nevents(cc->sva);
         if (fails + passes + events > 0 && cc->proc != NULL) {
            mgr->n_ccone_wakes++;
            APUSH(mgr->ccone_wakes, cc->proc);
         }
      }
   }

   mgr->ccone_pend.count = 0;
   return true;
}

void rt_svsim_eval_ccones(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || mgr->error)
      return;

   for (uint32_t i = 0; i < mgr->ccone_eg_pend.count; i++) {
      svsim_egroup_t *eg = &(mgr->groups[mgr->ccone_eg_pend.items[i]]);
      eg->ticks += eg->pend_ticks;
      eg->pend_ticks = 0;
   }
   mgr->ccone_eg_pend.count = 0;

   for (uint32_t i = 0; i < mgr->ccone_inline_pend.count; i++) {
      svsim_ccone_rt_t *cc = &(mgr->ccones[mgr->ccone_inline_pend.items[i]]);
      if (cc->sva != NULL && cc->pend_inline_outcome != SVA_Q_NONE
          && cc->pend_inline_ticks > 0)
         sva_account_outcome(cc->sva, cc->pend_inline_outcome,
                             cc->pend_inline_ticks);
      cc->pend_inline_ticks = 0;
      cc->pend_inline_outcome = SVA_Q_NONE;
   }
   mgr->ccone_inline_pend.count = 0;

   if (mgr->ccone_pend.count == 0)
      return;

   (void)svsim_run_guarded(m, mgr, svsim_eval_ccones_inner, NULL);
   if (mgr->ccone_wakes.count > 0) {
      model_svsim_wake_sva_procs(m, mgr->ccone_wakes.items,
                                 mgr->ccone_wakes.count);
      mgr->ccone_wakes.count = 0;
   }
}

void rt_svsim_flush_cover(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   for (uint32_t i = 0; i < mgr->nccones; i++) {
      svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
      if (cc->cc_parked && cc->sva != NULL) {
         const svsim_egroup_t *eg = &(mgr->groups[cc->eg_idx]);
         const uint64_t delta = eg->ticks - cc->parked_at_tick;
         if (delta > 0 && cc->park_outcome != SVA_Q_NONE)
            sva_account_outcome(cc->sva, cc->park_outcome, delta);
         cc->parked_at_tick = eg->ticks;
      }
   }
}

////////////////////////////////////////////////////////////////////////////////
// Ingress

static void svsim_after_ingress(rt_svsim_mgr_t *mgr, bool blocking)
{
   // A change in the update phase is handled by the slots of this delta
   // cycle and one by a process by SLOT_PROCESS; a change in the NBA
   // region (or later) needs a delta cycle of its own
   if (blocking && mgr->phase == PHASE_AFTER && rt_svsim_has_dirty(mgr))
      (*mgr->ops->request_delta)(mgr->ops_arg);
}

static inline bool svsim_should_defer(const rt_svsim_mgr_t *mgr, uint32_t g,
                                      bool blocking)
{
   // A blocking write of a kernel process in PHASE_PROC while flip-flops
   // are queued to sample in this delta cycle: hold inputs that feed
   // flip-flop data/control until after svsim_sample_ffs so the flip-flops
   // see the old value (as in --rtl-islands=off, where nets, ports and
   // continuous assignments update after the processes), while pure clock
   // inputs, combinational-only inputs, and update-slot settles run at once.
   return unlikely(blocking)
      && (mgr->hot[g].flags & (SVSIM_NET_FF_IN | SVSIM_NET_FORCED))
         == SVSIM_NET_FF_IN
      && mgr->phase == PHASE_PROC && mgr->trig_cur->count > 0
      && !mgr->in_update_loop && !mgr->in_defer_flush
      && !mgr->in_reset && !mgr->t0_pending && !mgr->hot[g].written;
}

static bool svsim_slice_differs(rt_svsim_mgr_t *mgr, uint32_t dst,
                                uint32_t base_bit, const uint64_t *a,
                                const uint64_t *b, uint32_t width)
{
   const bool dst_two = !!(mgr->hot[dst].flags & SVSIM_NET_TWO_STATE);
   const uint64_t *da = net_a(mgr, dst);
   const uint64_t *db = dst_two ? NULL : net_b(mgr, dst);
   for (uint32_t bit = 0; bit < width; bit++) {
      const uint32_t sb = base_bit + bit;
      const uint32_t sw = sb >> 6, ssh = sb & 63u;
      uint64_t av = (a[sw] >> ssh) & 1u;
      uint64_t bv = b != NULL ? ((b[sw] >> ssh) & 1u) : 0;
      if (dst_two) {
         av &= ~bv;
         bv = 0;
      }
      const uint32_t dw = bit >> 6, dsh = bit & 63u;
      if (((da[dw] >> dsh) & 1u) != av
          || (!dst_two && ((db[dw] >> dsh) & 1u) != bv))
         return true;
   }
   return false;
}

// svsim_defer_slink_edges for clock bit idx: its value is that of its
// last push (SVSIM_SLCLK_VAL) until the deferred ingress is applied
static void svsim_slclk_defer(rt_svsim_mgr_t *mgr, uint32_t idx,
                              uint32_t bit, const uint64_t *a,
                              const uint64_t *b)
{
   svsim_slclk_t *e = &(mgr->slclk[idx]);
   const uint32_t w = bit >> 6, sh = bit & 63u;
   uint8_t av = (uint8_t)((a[w] >> sh) & 1u);
   uint8_t bv = b != NULL ? (uint8_t)((b[w] >> sh) & 1u) : 0;
   if (e->st & SVSIM_SLCLK_TWO) {
      av &= (uint8_t)~bv;
      bv = 0;
   }
   const uint8_t new_v = (uint8_t)((bv << 1) | av);
   const uint8_t old_v = SVSIM_SLCLK_LAST(e->st);
   e->st = (uint8_t)((e->st & ~0xcu) | (new_v << 2));
   const bool pos = svsim_is_posedge(old_v, new_v);
   const bool neg = svsim_is_negedge(old_v, new_v);
   const bool changed = new_v != SVSIM_SLCLK_VAL(e->st);
   const uint32_t *ng = mgr->slclk_ng + e->ng_lo;
   for (uint32_t i = 0; i < e->ng_n; i++) {
      const uint32_t group = SVSIM_NG_GROUP(ng[i]);
      switch (SVSIM_NG_EDGE(ng[i])) {
      case SVSIM_EDGE_POS:
         if (pos)
            svsim_trigger(mgr, group);
         break;
      case SVSIM_EDGE_NEG:
         if (neg)
            svsim_trigger(mgr, group);
         break;
      default:
         if (changed)
            svsim_trigger(mgr, group);
         break;
      }
   }
}

static void svsim_defer_slink_edges(rt_svsim_mgr_t *mgr, uint32_t g,
                                    uint32_t base_bit, const uint64_t *a,
                                    const uint64_t *b)
{
   for (uint32_t i = mgr->slink_dn_lo[g]; i < mgr->slink_dn_lo[g + 1]; i++) {
      const svsim_slink_t *e = &(mgr->slink_dn[i]);
      const uint32_t dst = e->target;
      svsim_hotrec_t *dh = &(mgr->hot[dst]);
      if (dh->flags & SVSIM_NET_FORCED)
         continue;
      const uint32_t bit = base_bit + e->lsb_off;
      if (unlikely(dh->slclk != 0)) {
         svsim_slclk_defer(mgr, dh->slclk - 1, bit, a, b);
         continue;
      }
      if (unlikely(dh->flags & SVSIM_NET_EDGES)) {
         const bool dst_two = !!(dh->flags & SVSIM_NET_TWO_STATE);
         if (unlikely(dh->width > 1)) {
            bool any_checked = false, any_changed = false;
            for (uint32_t j = dh->eg_lo; j < dh->eg_hi; j++) {
               const uint32_t ent = mgr->net_groups[j];
               const uint32_t group = SVSIM_NG_GROUP(ent);
               const uint32_t ek = SVSIM_NG_EDGE(ent);
               if (ek == SVSIM_EDGE_ANY) {
                  if (!any_checked) {
                     any_checked = true;
                     any_changed = svsim_slice_differs(mgr, dst, bit, a, b,
                                                       e->width);
                  }
                  if (any_changed)
                     svsim_trigger(mgr, group);
                  continue;
               }
               svsim_egroup_t *eg = &(mgr->groups[group]);
               const uint8_t old_v = eg->last_clk;
               const uint32_t eb = bit + eg->bit;
               const uint32_t w = eb >> 6, sh = eb & 63u;
               uint8_t av = (uint8_t)((a[w] >> sh) & 1u);
               uint8_t bv = b != NULL ? (uint8_t)((b[w] >> sh) & 1u) : 0;
               if (dst_two) {
                  av &= (uint8_t)~bv;
                  bv = 0;
               }
               const uint8_t new_v = (uint8_t)((bv << 1) | av);
               eg->last_clk = new_v;
               if (ek == SVSIM_EDGE_POS ? svsim_is_posedge(old_v, new_v)
                                        : svsim_is_negedge(old_v, new_v))
                  svsim_trigger(mgr, group);
            }
         }
         else {
            const uint8_t old_v = dh->last_clk;
            const uint32_t w = bit >> 6, sh = bit & 63u;
            uint8_t av = (uint8_t)((a[w] >> sh) & 1u);
            uint8_t bv = b != NULL ? (uint8_t)((b[w] >> sh) & 1u) : 0;
            if (dst_two) {
               av &= (uint8_t)~bv;
               bv = 0;
            }
            const uint8_t new_v = (uint8_t)((bv << 1) | av);
            dh->last_clk = new_v;
            const bool pos = svsim_is_posedge(old_v, new_v);
            const bool neg = svsim_is_negedge(old_v, new_v);
            bool any_checked = false, any_changed = false;
            for (uint32_t j = dh->eg_lo; j < dh->eg_hi; j++) {
               const uint32_t ent = mgr->net_groups[j];
               const uint32_t group = SVSIM_NG_GROUP(ent);
               switch (SVSIM_NG_EDGE(ent)) {
               case SVSIM_EDGE_POS:
                  if (pos)
                     svsim_trigger(mgr, group);
                  break;
               case SVSIM_EDGE_NEG:
                  if (neg)
                     svsim_trigger(mgr, group);
                  break;
               default:
                  if (!any_checked) {
                     any_checked = true;
                     any_changed = svsim_slice_differs(mgr, dst, bit, a, b,
                                                       e->width);
                  }
                  if (any_changed)
                     svsim_trigger(mgr, group);
                  break;
               }
            }
         }
      }
      if (mgr->slink_dn_lo[dst] < mgr->slink_dn_lo[dst + 1])
         svsim_defer_slink_edges(mgr, dst, bit, a, b);
   }
}

__attribute__((noinline))
static void svsim_defer_ingress(rt_svsim_mgr_t *mgr, uint32_t g,
                                uint32_t e_lo, uint32_t e_hi,
                                const uint64_t *a, const uint64_t *b)
{
   svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t words = h->nwords * (e_hi - e_lo);
   const uint32_t off = mgr->defer_words.count;
   const uint32_t need = words * (b != NULL ? 2u : 1u);
   ARESERVE(mgr->defer_words, off + need);
   memcpy(mgr->defer_words.items + off, a, words * sizeof(uint64_t));
   if (b != NULL)
      memcpy(mgr->defer_words.items + off + words, b,
             words * sizeof(uint64_t));
   mgr->defer_words.count = off + need;

   // A net that is both a clock/async-edge control and an FF data input
   // (e.g. an async reset) triggers its edge groups for the next delta cycle
   // (trig_next) even if a second blocking write in this delta restores it.
   if (unlikely(h->flags & SVSIM_NET_EDGES) && e_lo == 0) {
      const bool two = !!(h->flags & SVSIM_NET_TWO_STATE);
      if (unlikely(h->width > 1)) {
         for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
            const uint32_t ent = mgr->net_groups[i];
            const uint32_t group = SVSIM_NG_GROUP(ent);
            const uint32_t ek = SVSIM_NG_EDGE(ent);
            if (ek == SVSIM_EDGE_ANY) {
               svsim_trigger(mgr, group);
               continue;
            }
            svsim_egroup_t *eg = &(mgr->groups[group]);
            const uint8_t old_v = eg->last_clk;
            const uint32_t w = eg->bit >> 6, sh = eg->bit & 63u;
            uint8_t av = (uint8_t)((a[w] >> sh) & 1u);
            uint8_t bv = b != NULL ? (uint8_t)((b[w] >> sh) & 1u) : 0;
            if (two) {
               av &= (uint8_t)~bv;
               bv = 0;
            }
            const uint8_t new_v = (uint8_t)((bv << 1) | av);
            eg->last_clk = new_v;
            if (ek == SVSIM_EDGE_POS ? svsim_is_posedge(old_v, new_v)
                                     : svsim_is_negedge(old_v, new_v))
               svsim_trigger(mgr, group);
         }
      }
      else {
         const uint8_t old_v = h->last_clk;
         uint8_t av = (uint8_t)(a[0] & 1u);
         uint8_t bv = b != NULL ? (uint8_t)(b[0] & 1u) : 0;
         if (two) {
            av &= (uint8_t)~bv;
            bv = 0;
         }
         const uint8_t new_v = (uint8_t)((bv << 1) | av);
         h->last_clk = new_v;
         const bool pos = svsim_is_posedge(old_v, new_v);
         const bool neg = svsim_is_negedge(old_v, new_v);
         for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
            const uint32_t ent = mgr->net_groups[i];
            const uint32_t group = SVSIM_NG_GROUP(ent);
            switch (SVSIM_NG_EDGE(ent)) {
            case SVSIM_EDGE_POS:
               if (pos)
                  svsim_trigger(mgr, group);
               break;
            case SVSIM_EDGE_NEG:
               if (neg)
                  svsim_trigger(mgr, group);
               break;
            default:
               svsim_trigger(mgr, group);
               break;
            }
         }
      }
   }
   if (unlikely(h->flags & SVSIM_NET_SLINK) && e_lo == 0
       && !(h->flags & SVSIM_NET_MEM) && mgr->slink_dn != NULL)
      svsim_defer_slink_edges(mgr, g, 0, a, b);

   const svsim_defer_in_t d = {
      .net   = g,
      .e_lo  = e_lo,
      .e_hi  = e_hi,
      .off   = off,
      .has_b = b != NULL,
   };
   APUSH(mgr->defer_in, d);
}

// Whether net g takes a value with no bit 0 or 1 (for a two-state net: no
// bit 1) from the kernel in the first delta cycle at time zero, such as
// the x a port process copies from a variable output port no process has
// written yet.  The kernel processes waiting for the net start in that
// cycle after the port process, and a net driven to x or z when the
// simulation starts has no event (fire_init_events), so no always @
// block in the kernel sees it.
static bool svsim_t0_unknown(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (mgr->model == NULL || mgr->in_reset)
      return false;

   unsigned deltas;
   if (model_now(mgr->model, &deltas) != 0 || deltas != 0)
      return false;

   return !svsim_net_t0_known(mgr, g);
}

// The readers of net g after such an update: an always @ block waiting
// for the net does not run, as in the kernel (1800-2017 9.4.2), while
// the other cones, which take the value of their inputs, do
__attribute__((noinline, cold))
static void svsim_mark_t0_unknown(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (h->aux & SVSIM_HAUX_VAL1_WATCH)
      svsim_sync_val1_net(mgr, g);
   for (uint32_t i = mgr->nets[g].fan_lo; i < h->fan_hi; i++) {
      const uint32_t id = mgr->fan[i] & ~SVSIM_FAN_PROC;
      if (!(mgr->disp[id].flags & SVSIM_CF_ARM_WAIT))
         bits_set(&(mgr->l0), id);
   }
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++)
      svsim_arm(mgr, mgr->fan[i]);
   if (unlikely(h->flags & SVSIM_NET_SLOW))
      svsim_mark_slow_ex(mgr, g, true, true);
}

void rt_svsim_ingress(rt_svsim_mgr_t *mgr, uint32_t g, const uint64_t *a,
                      const uint64_t *b, bool blocking)
{
   assert(g < mgr->nnets);
   svsim_snapshot_shadows(mgr);
   if (unlikely(svsim_should_defer(mgr, g, blocking))) {
      svsim_defer_ingress(mgr, g, 0, mgr->nets[g].nelems, a, b);
      return;
   }
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const bool is_mem = !!(h->flags & SVSIM_NET_MEM);
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   bool changed = false;
   // Each update is an event of an always @(...) block waiting on the bits
   // it changes, whatever a later update of the time step does: also the
   // non-blocking assignments of a process in the kernel, which reach us
   // as blocking updates of its signal (the NBA region stores directly)
   if (unlikely(svsim_has_sens(mgr, g)) && !is_mem && !mgr->in_reset)
      svsim_sens_note(mgr, g, a, b);   // Each update is an event
   if (!is_mem)
      changed = svsim_store_words(net_a(mgr, g), net_b(mgr, g), a, b,
                                  h->nwords, h->width, two_state);
   else
      changed = svsim_mem_store_unpacked(mgr, g, 0, mgr->nets[g].nelems, a, b);

   if (unlikely(changed && (h->aux & SVSIM_HAUX_LUT_CONST) && !mgr->in_reset))
      svsim_invalidate_const_luts(mgr, g);

   if (unlikely(mgr->cen != NULL) && changed)
      census_ingress(mgr, g);

   // An event of the kernel signal of a net no cone writes wakes its
   // readers even when the value is the one svsim has: the time-zero
   // event of an initialised net (fire_init_events) and a value that
   // changed and changed back in one delta cycle are events for kernel
   // processes too.  An event of a net a cone writes is its publication.
   if (!changed && (h->written || mgr->in_reset))
      return;
   else if (changed)
      svsim_sync_next(mgr, g);

   if (unlikely(svsim_tracing()))
      svsim_trace_net(mgr, blocking ? "ingress (blocking)" : "ingress", g);

   if (unlikely(svsim_t0_unknown(mgr, g)))
      svsim_mark_t0_unknown(mgr, g);
   else
      svsim_mark_ex(mgr, g, true, !changed);
   svsim_after_ingress(mgr, blocking);
}

static void svsim_read_signal_range(rt_svsim_mgr_t *mgr, uint32_t g,
                                    uint32_t e_lo, uint32_t e_hi,
                                    uint64_t *a, uint64_t *b);

// Reads the kernel signal of a net into a/b (nwords * nelems each)
static void svsim_read_signal(rt_svsim_mgr_t *mgr, uint32_t g,
                              uint64_t *a, uint64_t *b)
{
   svsim_read_signal_range(mgr, g, 0, mgr->nets[g].nelems, a, b);
}

// Same for elements [e_lo, e_hi) of a memory, into a/b from index 0
static void svsim_read_signal_range(rt_svsim_mgr_t *mgr, uint32_t g,
                                    uint32_t e_lo, uint32_t e_hi,
                                    uint64_t *a, uint64_t *b)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const rt_signal_t *sig = n->sig;
   const uint32_t words = h->nwords * (e_hi - e_lo);
   memset(a, 0, words * sizeof(uint64_t));
   memset(b, 0, words * sizeof(uint64_t));

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63) / 64;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = is4 ? src_a + sig_nw : NULL;

      if (n->sig_off == 0 && n->nelems == 1 && h->width == sig_w) {
         memcpy(a, src_a, h->nwords * sizeof(uint64_t));
         if (src_b != NULL)
            memcpy(b, src_b, h->nwords * sizeof(uint64_t));
         return;
      }

      // Bits [sig_off, sig_off + width * nelems) counted from the MSB:
      // bit 0 of element e is bit lo of the signal counted from the LSB
      for (uint32_t e = e_lo; e < e_hi; e++) {
         const uint32_t lo = sig_w - (n->sig_off + (e + 1) * h->width);
         uint64_t *da = a + (e - e_lo) * h->nwords;
         uint64_t *db = b + (e - e_lo) * h->nwords;
         for (uint32_t w = 0; w < h->nwords; w++) {
            const uint32_t count = MIN(64, h->width - w * 64);
            da[w] = svsim_get_bits(src_a, sig_nw, lo + w * 64, count);
            if (src_b != NULL)
               db[w] = svsim_get_bits(src_b, sig_nw, lo + w * 64, count);
         }
      }
      return;
   }

   // One byte per bit, MSB first: SystemVerilog logic (b << 1 | a) or
   // std_logic
   static const uint8_t std_map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   const bool is_std = !!(sig->shared.flags & SIG_F_STD_LOGIC);
   const uint8_t *src = sig->shared.data + n->sig_off + e_lo * h->width;
   for (uint32_t e = 0; e < e_hi - e_lo; e++) {
      uint32_t i = 0;
      if (!is_std) {
         // Eight bits at a time: bit 0 of byte k (the more significant
         // first) goes to bit 7 - k
         const uint64_t gather = UINT64_C(0x8040201008040201);
         const uint64_t ones = UINT64_C(0x0101010101010101);
         for (; i + 8 <= h->width; i += 8, src += 8) {
            uint64_t x;
            memcpy(&x, src, sizeof(x));
            const uint64_t ra = ((x & ones) * gather) >> 56;
            const uint64_t rb = (((x >> 1) & ones) * gather) >> 56;
            const uint32_t lo = h->width - 8 - i;   // Lowest bit written
            const uint32_t dw = e * h->nwords + lo / 64, sh = lo & 63;
            a[dw] |= ra << sh;
            b[dw] |= rb << sh;
            if (sh > 56) {
               a[dw + 1] |= ra >> (64 - sh);
               b[dw + 1] |= rb >> (64 - sh);
            }
         }
      }
      for (; i < h->width; i++) {
         uint8_t v = *src++;
         v = is_std ? (v < 9 ? std_map[v] : 3) : (v & 3);
         const uint32_t dbit = h->width - 1 - i;
         const uint32_t dw = e * h->nwords + dbit / 64;
         a[dw] |= (uint64_t)(v & 1) << (dbit & 63);
         b[dw] |= (uint64_t)(v >> 1) << (dbit & 63);
      }
   }
}

static void svsim_ingest_signal(rt_svsim_mgr_t *mgr, uint32_t g,
                                bool blocking)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t words = mgr->hot[g].nwords * n->nelems;
   uint64_t buf[8], *a = buf, *b = buf + 4, *heap = NULL;
   if (words > 4) {
      heap = xmalloc_array(words * 2, sizeof(uint64_t));
      a = heap;
      b = heap + words;
   }
   svsim_read_signal(mgr, g, a, b);
   rt_svsim_ingress(mgr, g, a, b, blocking);
   free(heap);
}

static void svsim_ingest_elems_apply(rt_svsim_mgr_t *mgr, uint32_t g,
                                     uint32_t e_lo, uint32_t e_hi,
                                     const uint64_t *a, const uint64_t *b,
                                     bool blocking)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t words = h->nwords * (e_hi - e_lo);
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   bool changed = false;
   if (n->nelems > 1)
      changed = svsim_mem_store_unpacked(mgr, g, e_lo, e_hi, a, b);
   else {
      for (uint32_t e = 0; e < e_hi - e_lo; e++) {
         const size_t o = (size_t)(e_lo + e) * h->nwords;
         changed |= svsim_store_words(net_a(mgr, g) + o, net_b(mgr, g) + o,
                                      a + e * h->nwords,
                                      b != NULL ? b + e * h->nwords : NULL,
                                      h->nwords, h->width, two_state);
      }
   }

   if (changed && (h->flags & SVSIM_NET_FFW)) {
      if (n->nelems > 1) {
         const uint32_t esz = net_mem(mgr, g)->esz;
         const size_t o = (size_t)e_lo * esz;
         const size_t bytes = (size_t)(e_hi - e_lo) * esz;
         memcpy(mem_next_a(mgr, g) + o, mem_a(mgr, g) + o, bytes);
         if (!two_state)
            memcpy(mem_next_b(mgr, g) + o, mem_b(mgr, g) + o, bytes);
      }
      else {
         const size_t o = (size_t)e_lo * h->nwords;
         const size_t bytes = (size_t)words * sizeof(uint64_t);
         memcpy(net_next_a(mgr, g) + o, net_a(mgr, g) + o, bytes);
         if (!two_state)
            memcpy(net_next_b(mgr, g) + o, net_b(mgr, g) + o, bytes);
      }
   }
   if (changed && unlikely(svsim_tracing()))
      svsim_trace_net(mgr, "ingress (element)", g);
   if (changed || !h->written) {
      svsim_mark_ex(mgr, g, true, !changed);
      svsim_after_ingress(mgr, blocking);
   }
}

__attribute__((noinline))
static void svsim_flush_defer_in(rt_svsim_mgr_t *mgr)
{
   const bool prev = mgr->in_defer_flush;
   mgr->in_defer_flush = true;
   for (unsigned i = 0; i < mgr->defer_in.count; i++) {
      const svsim_defer_in_t d = mgr->defer_in.items[i];
      const svsim_net_t *n = &(mgr->nets[d.net]);
      const uint32_t words = mgr->hot[d.net].nwords * (d.e_hi - d.e_lo);
      const uint64_t *a = mgr->defer_words.items + d.off;
      const uint64_t *b = d.has_b ? a + words : NULL;
      if (d.e_lo == 0 && d.e_hi == n->nelems)
         rt_svsim_ingress(mgr, d.net, a, b, true);
      else
         svsim_ingest_elems_apply(mgr, d.net, d.e_lo, d.e_hi, a, b, true);
   }
   mgr->defer_in.count = 0;
   mgr->defer_words.count = 0;
   mgr->in_defer_flush = prev;
}

// An event of the nexus nx of a memory input: only the elements it
// covers are read (a process writing one element at a time would copy
// the whole memory on each write otherwise)
// Bits [lo, hi) of the kernel signal of memory g changed: reads the
// elements they cover; false if the range is not inside the net
static bool svsim_ingest_bits(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t lo,
                              uint32_t hi, bool blocking)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t n_lo = n->sig_off, n_hi = n_lo + h->width * n->nelems;
   if (n->nelems == 1 || lo < n_lo || hi > n_hi || lo >= hi || mgr->in_reset)
      return false;

   const uint32_t e_lo = (lo - n_lo) / h->width;
   const uint32_t e_hi = (hi - n_lo + h->width - 1) / h->width;
   const uint32_t words = h->nwords * (e_hi - e_lo);
   uint64_t buf[8], *a = buf, *b = buf + 4, *heap = NULL;
   if (words > 4) {
      heap = xmalloc_array(words * 2, sizeof(uint64_t));
      a = heap;
      b = heap + words;
   }
   svsim_read_signal_range(mgr, g, e_lo, e_hi, a, b);

   if (svsim_should_defer(mgr, g, blocking))
      svsim_defer_ingress(mgr, g, e_lo, e_hi, a, b);
   else
      svsim_ingest_elems_apply(mgr, g, e_lo, e_hi, a, b, blocking);
   free(heap);
   return true;
}

static void svsim_vhold_input(rt_svsim_mgr_t *mgr, uint32_t g);

void rt_svsim_input_watch(rt_model_t *m, rt_watch_t *w)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   const uint32_t g = (uint32_t)(uintptr_t)w->user_data;
   if (unlikely(mgr->vholds.count > 0))
      svsim_vhold_input(mgr, g);
   if (unlikely(mgr->in_publish)) {
      // The signal is half updated: read once the deposit is done
      // (svsim_kernel_publish_range)
      for (unsigned i = 0; i < mgr->publish_in.count; i++) {
         if (mgr->publish_in.items[i] == g)
            return;
      }
      APUSH(mgr->publish_in, g);
      return;
   }
   const bool blocking = model_blocking_update(m);
   const rt_nexus_t *nx = model_wake_nexus(m);
   const svsim_net_t *n = &(mgr->nets[g]);
   if (nx != NULL && n->nelems > 1 && nx->signal == n->sig && nx->size > 0
       && !(n->sig->shared.flags & SIG_F_PACKED)) {
      const uint32_t lo = nx->offset / nx->size;
      if (svsim_ingest_bits(mgr, g, lo, lo + nx->width, blocking))
         return;
   }
   svsim_ingest_signal(mgr, g, blocking);
}

static void svsim_input_watch_cb(uint64_t now, rt_signal_t *signal,
                                 rt_watch_t *watch, void *user)
{
   // Only reached if the watch is not run inline
   (void)now;
   (void)signal;
   (void)user;
   rt_svsim_input_watch(get_model(), watch);
}

////////////////////////////////////////////////////////////////////////////////
// Egress to the kernel

static void svsim_kernel_publish_range(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                       uint32_t g, uint32_t e_lo,
                                       uint32_t e_hi);

// A memory that no kernel process waits on: its kernel signal is a copy
// that kernel reads (hierarchical names, $display, $writememh) take values
// from, so values are written into it without events (a deposit of each
// element would split the signal into one nexus per element, at a cost
// that grows with the number already split)
static bool svsim_silent_mem(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   return n->nelems > 1 && n->sig != NULL
      && !(n->sig->shared.flags & SIG_F_PACKED)
      && !(mgr->hot[g].flags & (SVSIM_NET_KOBS | SVSIM_NET_WATCHED
                                | SVSIM_NET_GLITCH | SVSIM_NET_FORCED));
}

static void svsim_kernel_publish(void *arg, rt_svsim_mgr_t *mgr, uint32_t g)
{
   rt_model_t *m = arg;
   const svsim_net_t *n = &(mgr->nets[g]);
   if (n->sig == NULL)
      return;

   if (mgr->in_reset && (mgr->hot[g].flags & SVSIM_NET_INITEV))
      model_svsim_init_event(m, n->sig, n->sig_off, mgr->hot[g].width * n->nelems);

   svsim_kernel_publish_range(m, mgr, g, 0, n->nelems);
}

static void svsim_kernel_publish_elem(void *arg, rt_svsim_mgr_t *mgr,
                                      uint32_t g, uint32_t elem)
{
   if (unlikely(svsim_tracing()))
      svsim_trace_net(mgr, "publish element", g);
   if (mgr->nets[g].sig != NULL)
      svsim_kernel_publish_range(arg, mgr, g, elem, elem + 1);
}

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
// Scatter 8 bits (MSB first) to 8 bytes with value 0 or 1 in each byte
static inline uint64_t svsim_scatter_byte(uint8_t v)
{
   const uint64_t rep = (uint64_t)v * UINT64_C(0x0101010101010101);
   const uint64_t m = rep & UINT64_C(0x0102040810204080);
   return ((m + UINT64_C(0x7f7f7f7f7f7f7f7f)) >> 7)
      & UINT64_C(0x0101010101010101);
}
#endif

static inline void svsim_encode_u64_bits(uint64_t aw, uint64_t bw,
                                         uint32_t width, bool is_std,
                                         uint8_t *dst)
{
   static const uint8_t to_std[4] = { 2, 3, 4, 1 };
   if (likely(!is_std)) {
      uint32_t rem = width;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      if (bw == 0) {
         while (rem >= 8) {
            rem -= 8;
            const uint64_t out = svsim_scatter_byte((uint8_t)(aw >> rem));
            memcpy(dst, &out, 8);
            dst += 8;
         }
         while (rem-- > 0)
            *dst++ = (uint8_t)((aw >> rem) & 1);
         return;
      }
      while (rem >= 8) {
         rem -= 8;
         const uint64_t out = svsim_scatter_byte((uint8_t)(aw >> rem))
            | (svsim_scatter_byte((uint8_t)(bw >> rem)) << 1);
         memcpy(dst, &out, 8);
         dst += 8;
      }
#endif
      while (rem-- > 0)
         *dst++ = (uint8_t)(((aw >> rem) & 1) | (((bw >> rem) & 1) << 1));
   }
   else {
      for (uint32_t bit = width; bit-- > 0; ) {
         const uint8_t v = (uint8_t)(((aw >> bit) & 1)
                                     | (((bw >> bit) & 1) << 1));
         *dst++ = to_std[v];
      }
   }
}

__attribute__((noinline))
static void svsim_encode_mem_bytes(rt_svsim_mgr_t *mgr, uint32_t g,
                                   uint32_t e_lo, uint32_t e_hi,
                                   bool is_std, uint8_t *dst)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const svsim_mem_t *mm = net_mem(mgr, g);
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   const uint8_t *ma = mem_a(mgr, g);
   const uint8_t *mb = two_state ? NULL : mem_b(mgr, g);
   const uint32_t width = h->width;
   const uint32_t nwords = h->nwords;
   const uint32_t cnt = e_hi - e_lo;

   switch (mm->esz) {
   case 1:
      {
         const uint8_t *pa = ma + e_lo;
         const uint8_t *pb = two_state ? NULL : mb + e_lo;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
         if (width == 8 && likely(!is_std)) {
            if (pb == NULL) {
               for (uint32_t e = 0; e < cnt; e++, dst += 8) {
                  const uint64_t out = svsim_scatter_byte(pa[e]);
                  memcpy(dst, &out, 8);
               }
            }
            else {
               for (uint32_t e = 0; e < cnt; e++, dst += 8) {
                  const uint64_t out = svsim_scatter_byte(pa[e])
                     | (svsim_scatter_byte(pb[e]) << 1);
                  memcpy(dst, &out, 8);
               }
            }
            return;
         }
#endif
         for (uint32_t e = 0; e < cnt; e++, dst += width)
            svsim_encode_u64_bits(pa[e], pb != NULL ? pb[e] : 0, width,
                                  is_std, dst);
      }
      break;

   case 2:
      {
         const uint8_t *pa = ma + (size_t)e_lo * 2;
         const uint8_t *pb = two_state ? NULL : mb + (size_t)e_lo * 2;
         for (uint32_t e = 0; e < cnt; e++, dst += width) {
            uint16_t av, bv = 0;
            memcpy(&av, pa + (size_t)e * 2, 2);
            if (pb != NULL)
               memcpy(&bv, pb + (size_t)e * 2, 2);
            svsim_encode_u64_bits(av, bv, width, is_std, dst);
         }
      }
      break;

   case 4:
      {
         const uint8_t *pa = ma + (size_t)e_lo * 4;
         const uint8_t *pb = two_state ? NULL : mb + (size_t)e_lo * 4;
         for (uint32_t e = 0; e < cnt; e++, dst += width) {
            uint32_t av, bv = 0;
            memcpy(&av, pa + (size_t)e * 4, 4);
            if (pb != NULL)
               memcpy(&bv, pb + (size_t)e * 4, 4);
            svsim_encode_u64_bits(av, bv, width, is_std, dst);
         }
      }
      break;

   case 8:
      {
         const uint8_t *pa = ma + (size_t)e_lo * 8;
         const uint8_t *pb = two_state ? NULL : mb + (size_t)e_lo * 8;
         for (uint32_t e = 0; e < cnt; e++, dst += width) {
            uint64_t av, bv = 0;
            memcpy(&av, pa + (size_t)e * 8, 8);
            if (pb != NULL)
               memcpy(&bv, pb + (size_t)e * 8, 8);
            svsim_encode_u64_bits(av, bv, width, is_std, dst);
         }
      }
      break;

   default:
      {
         const uint8_t *pa = ma + (size_t)e_lo * mm->esz;
         const uint8_t *pb = two_state ? NULL : mb + (size_t)e_lo * mm->esz;
         const uint32_t top_bits = ((width - 1) & 63) + 1;
         for (uint32_t e = 0; e < cnt; e++) {
            const uint8_t *ea = pa + (size_t)e * mm->esz;
            const uint8_t *eb = pb != NULL ? pb + (size_t)e * mm->esz : NULL;
            for (uint32_t w = nwords; w-- > 0; ) {
               uint64_t av, bv = 0;
               memcpy(&av, ea + (size_t)w * 8, 8);
               if (eb != NULL)
                  memcpy(&bv, eb + (size_t)w * 8, 8);
               const uint32_t bits = (w == nwords - 1) ? top_bits : 64;
               svsim_encode_u64_bits(av, bv, bits, is_std, dst);
               dst += bits;
            }
         }
      }
      break;
   }
}

static inline void svsim_encode_bytes(rt_svsim_mgr_t *mgr, uint32_t g,
                                      uint32_t e_lo, uint32_t e_hi,
                                      bool is_std, uint8_t *dst)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(h->flags & SVSIM_NET_MEM)) {
      svsim_encode_mem_bytes(mgr, g, e_lo, e_hi, is_std, dst);
      return;
   }
   if (unlikely(e_lo >= e_hi))
      return;
   const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   const uint32_t width = h->width;
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   if (likely(width <= 64)) {
      svsim_encode_u64_bits(a[0], two_state ? 0 : b[0], width, is_std, dst);
      return;
   }
   const uint32_t nwords = h->nwords;
   const uint32_t top_bits = ((width - 1) & 63) + 1;
   for (uint32_t w = nwords; w-- > 0; ) {
      const uint32_t bits = (w == nwords - 1) ? top_bits : 64;
      svsim_encode_u64_bits(a[w], two_state ? 0 : b[w], bits, is_std, dst);
      dst += bits;
   }
}

static void svsim_kernel_publish_range(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                       uint32_t g, uint32_t e_lo,
                                       uint32_t e_hi)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   rt_signal_t *sig = n->sig;

   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   const uint32_t sflags = sig->shared.flags;

   if (unlikely((sflags & SIG_F_CORE_BRIDGE) != 0)
       && !mgr->in_reset && n->nelems == 1 && n->sig_off == 0
       && e_lo == 0 && e_hi == 1
       && !(h->flags & SVSIM_NET_FORCED) && mgr->vholds.count == 0) {
      if (rt_svcore_bridge_write_ab(m, sig, h->width, h->nwords,
                                    net_a(mgr, g), net_b(mgr, g), two_state))
         return;
   }

   if (likely(h->width == 1 && n->nelems == 1
              && !(sflags & (SIG_F_PACKED | SIG_F_STD_LOGIC))
              && e_lo == 0 && e_hi == 1)) {
      const uint8_t v = (uint8_t)((net_a(mgr, g)[0] & 1u)
         | (two_state ? 0u : ((net_b(mgr, g)[0] & 1u) << 1)));
      const uint32_t first = n->sig_off;
      if (sig->shared.data[first] == v)
         return;
      if (likely(n->watch == NULL))
         deposit_signal(m, sig, &v, first, 1);
      else {
         const bool nested = mgr->in_publish;
         mgr->in_publish = true;
         deposit_signal(m, sig, &v, first, 1);
         mgr->in_publish = nested;
         while (!nested && unlikely(mgr->publish_in.count > 0)) {
            const uint32_t ig = mgr->publish_in.items[--mgr->publish_in.count];
            svsim_ingest_signal(mgr, ig, model_blocking_update(m));
         }
      }
      return;
   }

   if (sflags & SIG_F_PACKED) {
      const uint32_t flags = two_state ? PACK_SRC_VEC2 : 0;
      if (n->nelems > 1) {
         const svsim_mem_t *mm = net_mem(mgr, g);
         const uint8_t *ma = mem_a(mgr, g);
         const uint8_t *mb = two_state ? NULL : mem_b(mgr, g);
         for (uint32_t e = e_lo; e < e_hi; e++) {
            const uint32_t msb_off = n->sig_off + e * h->width;
            if (h->nwords == 1)
               rt_island_deposit_packed(
                  m, sig, msb_off, h->width,
                  mem_plane_read_elem(ma, mm->esz, e, 0),
                  two_state ? 0 : mem_plane_read_elem(mb, mm->esz, e, 0),
                  flags | PACK_SRC_SCALAR);
            else {
               const uint8_t *ea = ma + (size_t)e * mm->esz;
               const uint8_t *eb = two_state ? NULL : mb + (size_t)e * mm->esz;
               rt_island_deposit_packed(m, sig, msb_off, h->width,
                                        (uint64_t)(uintptr_t)ea,
                                        (uint64_t)(uintptr_t)eb, flags);
            }
         }
         return;
      }

      const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      for (uint32_t e = e_lo; e < e_hi; e++) {
         const uint64_t *ea = a + e * h->nwords, *eb = b + e * h->nwords;
         const uint32_t msb_off = n->sig_off + e * h->width;
         if (h->nwords == 1)
            rt_island_deposit_packed(m, sig, msb_off, h->width, ea[0],
                                     eb[0], flags | PACK_SRC_SCALAR);
         else
            rt_island_deposit_packed(m, sig, msb_off, h->width,
                                     (uint64_t)(uintptr_t)ea,
                                     (uint64_t)(uintptr_t)eb, flags);
      }
      return;
   }

   const bool is_std = !!(sig->shared.flags & SIG_F_STD_LOGIC);
   const uint32_t total = h->width * (e_hi - e_lo);
   const uint32_t first = n->sig_off + h->width * e_lo;
   uint8_t buf[256], *bytes = total <= sizeof(buf) ? buf : xmalloc(total);
   svsim_encode_bytes(mgr, g, e_lo, e_hi, is_std, bytes);
   if (memcmp(sig->shared.data + first, bytes, total) == 0)
      ;
   else if (svsim_silent_mem(mgr, g) && !mgr->in_reset)
      memcpy(sig->shared.data + first, bytes, total);
   else if (likely(n->watch == NULL))
      deposit_signal(m, sig, bytes, first, total);
   else {
      // The deposit wakes the watches of each nexus of the range as it
      // updates it, each watch once: the input watch of the net itself (a
      // net a cone writes, watched since a scheduled deposit split its
      // signal: rt_svsim_on_ext_deposit) would read the bits of the
      // nexuses after the first one still old, a glitch, an edge that
      // never happened.  The inputs it wakes read the signal when all of
      // it is updated.
      const bool nested = mgr->in_publish;
      mgr->in_publish = true;
      deposit_signal(m, sig, bytes, first, total);
      mgr->in_publish = nested;
      while (!nested && unlikely(mgr->publish_in.count > 0)) {
         const uint32_t ig = mgr->publish_in.items[--mgr->publish_in.count];
         svsim_ingest_signal(mgr, ig, model_blocking_update(m));
      }
   }
   if (bytes != buf)
      free(bytes);
}

static void svsim_kernel_request_delta(void *arg)
{
   rt_island_request_delta(arg);
}

static bool svsim_kernel_limit(void *arg, rt_svsim_mgr_t *mgr,
                               unsigned passes)
{
   (void)mgr;
   return model_svsim_iteration_limit(arg, passes);
}

// The hint the kernel gives for an active process (iteration_limit_proc_cb)
static void svsim_proc_hint(rt_scope_t *s, const char *name, diag_t *d)
{
   ident_t id = ident_new(name);
   const loc_t *loc = NULL;
   if (s->where != NULL) {
      const int nstmts = tree_stmts(s->where);
      for (int i = 0; i < nstmts && loc == NULL; i++) {
         tree_t t = tree_stmt(s->where, i);
         if (tree_kind(t) == T_PROCESS && tree_ident(t) == id)
            loc = tree_loc(t);
         else if (tree_kind(t) == T_VERILOG) {
            vlog_node_t v = tree_vlog(t);
            if (vlog_has_ident(v) && vlog_ident(v) == id)
               loc = vlog_loc(v);
         }
      }
   }

   LOCAL_TEXT_BUF tb = tb_new();
   get_path_name(s, tb);
   tb_append(tb, ':');
   tb_istr(tb, ident_downcase(id));
   diag_hint(d, loc, "process %s is active", tb_get(tb));
}

void rt_svsim_limit_hints(rt_svsim_mgr_t *mgr, diag_t *d)
{
   // Called by the kernel when the delta cycle limit is reached: the
   // cones still waiting to run are the ones in the loop
   if (mgr == NULL || !mgr->finished)
      return;

   unsigned nhints = 0;
   svsim_bits_t *sets[] = { &(mgr->l0) };
   for (unsigned s = 0; s < ARRAY_LEN(sets); s++) {
      for (uint32_t w = 0; w < sets[s]->nw && nhints < 8; w++) {
         for (uint64_t bits = sets[s]->w[w]; bits && nhints < 8;
              bits &= bits - 1) {
            const uint32_t id = w * 64 + __builtin_ctzll(bits);
            const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
            const svsim_desc_t *desc = &(inst->mod->desc);
            const uint32_t name = mgr->cone_name[id];
            if (inst->scope != NULL && name != SVSIM_NONE)
               svsim_proc_hint(inst->scope, svsim_desc_str(desc, name), d);
            else
               diag_hint(d, NULL, "%s %u of %s is active",
                         svsim_cone_kind_str(mgr->disp[id].kind),
                         mgr->cone_stmt[id],
                         svsim_desc_str(desc, desc->hdr->name));
            nhints++;
         }
      }
   }
}

////////////////////////////////////////////////////////////////////////////////
// Arena allocation

// Allocate zeroed arena storage, backed by 2 MB transparent huge pages on
// Linux when bytes >= hp_min (off under ASan and with NVC_SVSIM_HUGEPAGE=0).
static void *svsim_alloc_arena(size_t bytes, size_t hp_min, size_t *mmap_bytes)
{
   *mmap_bytes = 0;
   if (bytes == 0)
      return NULL;

#if defined __linux__ && !ASAN_ENABLED
   const char *env = getenv("NVC_SVSIM_HUGEPAGE");
   const bool hp_on = env == NULL || *env == '\0' || *env != '0';
   if (hp_on && bytes >= hp_min) {
      const size_t mapsz = ALIGN_UP(bytes, SVSIM_HUGEPAGE_SIZE);
      void *ptr = map_huge_pages(SVSIM_HUGEPAGE_SIZE, mapsz);
      if (ptr != NULL) {
         *mmap_bytes = mapsz;
         return ptr;
      }
   }
#else
   (void)hp_min;
#endif

   return xcalloc(bytes);
}

static void svsim_free_arena(void *ptr, size_t mmap_bytes)
{
   if (ptr == NULL)
      return;
   if (mmap_bytes > 0)
      nvc_munmap(ptr, mmap_bytes);
   else
      free(ptr);
}

////////////////////////////////////////////////////////////////////////////////
// Registration

rt_svsim_mgr_t *rt_svsim_mgr_new(rt_model_t *m, const svsim_kernel_ops_t *ops,
                                 void *ops_arg)
{
   rt_svsim_mgr_t *mgr = xcalloc(sizeof(rt_svsim_mgr_t));
   mgr->model   = m;
   mgr->ops     = ops != NULL ? ops : &svsim_kernel_ops;
   mgr->ops_arg = ops != NULL ? ops_arg : m;
   mgr->mod_map = hash_new(16);
   mgr->phase   = PHASE_AFTER;
   mgr->serial  = 1;
   mgr->pass_limit = SVSIM_DEFAULT_PASS_LIMIT;
   mgr->vhold_run = SVSIM_NONE;
   mgr->cur_ff  = SVSIM_NONE;

   const char *arm = getenv("NVC_SVSIM_ARM");
   mgr->arm_on = arm == NULL || *arm == '\0' || *arm != '0';
   const char *henv = getenv("NVC_SVSIM_HOLD");
   mgr->hold_on = henv == NULL || *henv == '\0' || *henv != '0';

   const char *fenv = getenv("NVC_SVSIM_2S");
   mgr->fast2s = fenv != NULL && *fenv != '\0' && *fenv != '0';
   const char *uenv = getenv("NVC_SVSIM_UNMARKED");
   mgr->unmarked = uenv == NULL || *uenv == '\0' || *uenv != '0';
   const char *renv = getenv("NVC_SVSIM_RUN");
   mgr->runs = renv == NULL || *renv == '\0' || *renv != '0';
   if (svsim_census_level() > 0) {
      mgr->cen = census_new();
      if (svsim_census_level() > 1) {
         mgr->runs = false;       // Count every cone call
         mgr->unmarked = false;   // and every change of a net
      }
   }
   const char *wenv = getenv("NVC_SVSIM_FWD");
   mgr->fwd_on = wenv == NULL || *wenv == '\0' || *wenv != '0';
   const char *cenv = getenv("NVC_SVSIM_SLCLK");
   mgr->slclk_on = cenv == NULL || *cenv == '\0' || *cenv != '0';
   const char *stenv = getenv("NVC_SVSIM_STAGE");
   mgr->stage_on = stenv == NULL || *stenv == '\0' || *stenv != '0';
   const char *rts = getenv("NVC_SVSIM_RTSTATS");
   if (rts != NULL && *rts != '\0' && *rts != '0')
      mgr->s0_stats = svsim_s0_new();
   mgr->mark_hook = mgr->cen != NULL || mgr->s0_stats != NULL;
   mgr->slow_eval = mgr->mark_hook;
   return mgr;
}

void rt_svsim_mgr_free(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL)
      return;

   if (mgr->cen != NULL && mgr->finished)
      census_report(mgr);
   if (mgr->cen != NULL) {
      census_free(mgr->cen);
      mgr->cen = NULL;
   }

   const char *stats = getenv("NVC_SVSIM_RTSTATS");
   if (stats != NULL && *stats != '\0' && *stats != '0' && mgr->finished) {
      const uint64_t total = mgr->n_ff_runs + mgr->n_ff_skips;
      unsigned npub = 0, nhidden = 0, nwatched = 0;
      for (uint32_t g = 0; g < mgr->nnets; g++) {
         npub += !!(mgr->hot[g].flags & SVSIM_NET_PUB);
         nhidden += mgr->nets[g].sig == NULL
            && (mgr->hot[g].flags & SVSIM_NET_HIDDEN);
         nwatched += mgr->nets[g].watch != NULL;
      }
      fprintf(stderr, "SVSIM-RT: ff=%u groups=%u samples=%"PRIu64
              " skipped=%"PRIu64" (%.1f%%) group-skips=%"PRIu64
              " visits=%"PRIu64" runs=%"PRIu64" copies=%"PRIu64
              " quiet=%u%s memrel=%u arm=%s planes=%u ff_words=%u"
              " slink_dn=%u slink_up=%u slclk=%u/%u watched=%u pub=%u"
              " dead=%u hidden=%u",
              mgr->nff,
              mgr->ngroups, mgr->n_ff_runs, mgr->n_ff_skips,
              total ? 100.0 * mgr->n_ff_skips / total : 0.0,
              mgr->n_group_skips, mgr->n_visits, mgr->n_runs, mgr->n_fwd,
              mgr->n_quiet, mgr->own_groups != NULL && !mgr->edge_fwd
              ? " (off)" : "", mgr->memrel.count,
              mgr->arm_on ? "on" : "off", mgr->b_planes ? 4 : 2,
              mgr->ff_words, mgr->nslink_dn, mgr->nslink_up,
              mgr->nslclk - mgr->nslclk_off, mgr->nslclk, nwatched,
              npub, mgr->n_dead, nhidden);
      if (mgr->n_reports > 0)
         fprintf(stderr, " reports=%u report_hits=%"PRIu64,
                 mgr->n_reports, mgr->n_report_hits);
      if (mgr->ndclk > 0)
         fprintf(stderr, " dclk=%u%s", mgr->ndclk,
                 mgr->dclk_active ? "" : "(off)");
      if (mgr->n_dly_sched > 0)
         fprintf(stderr, " delayed=%"PRIu64"/%"PRIu64, mgr->n_dly_commit,
                 mgr->n_dly_sched);
      if (mgr->n_dnba_sched > 0)
         fprintf(stderr, " delayed_nba=%"PRIu64"/%"PRIu64,
                 mgr->n_dnba_commit, mgr->n_dnba_sched);
      unsigned nlinks = 0;
      for (unsigned i = 0; i < mgr->insts.count; i++)
         nlinks += mgr->insts.items[i].link;
      if (nlinks > 0)
         fprintf(stderr, " links=%u", nlinks);
      if (mgr->nluts > 0)
         fprintf(stderr, " luts=%u lut_evals=%"PRIu64,
                 mgr->nluts, mgr->n_lut_evals);
      if (mgr->nffluts > 0)
         fprintf(stderr, " ffluts=%u(dly=%u) fflut_evals=%"PRIu64
                 " fflut_skip=%"PRIu64,
                 mgr->nffluts, mgr->nffluts_dly, mgr->n_fflut_evals,
                 mgr->n_fflut_skip);
      if (mgr->nccones > 0)
         fprintf(stderr, " ccones=%u cc_evals=%"PRIu64" cc_skips=%"PRIu64
                 " cc_parked=%"PRIu64" cc_ticks=%"PRIu64" cc_wakes=%"PRIu64
                 " shadow_copies=%"PRIu64,
                 mgr->nccones, mgr->n_ccone_evals, mgr->n_ccone_skips,
                 mgr->n_ccone_parked_skips, mgr->n_ccone_ticks,
                 mgr->n_ccone_wakes, mgr->n_shadow_copies);
      fputc('\n', stderr);
   }
   if (mgr->s0_stats != NULL)
      svsim_s0_report_and_free(mgr);
   const char *senv = getenv("NVC_SVSIM_STATS");
   if (senv != NULL && atoi(senv) > 0 && mgr->finished) {
      uint64_t ndeopt = 0;
      for (int i = 1; i < SVSIM_DEOPT_COUNT; i++)
         ndeopt += mgr->n_deopt[i];
      mir_persist_stats_t pstats;
      jit_t *jit = mgr->model != NULL ? rt_island_model_jit(mgr->model) : NULL;
      mir_persist_get_stats(jit != NULL ? jit_get_mir(jit) : NULL, &pstats);
      printf("SVSIM-RUN: visits=%"PRIu64" fast=%"PRIu64" deopt=%"PRIu64
             " (%.2f%% of fast) unknown=%"PRIu64" memrow=%"PRIu64
             " xstore=%"PRIu64" other=%"PRIu64" recovered=%u\n",
             mgr->n_visits, mgr->n_fast, ndeopt,
             mgr->n_fast ? 100.0 * ndeopt / mgr->n_fast : 0.0,
             mgr->n_deopt[SVSIM_DEOPT_UNKNOWN],
             mgr->n_deopt[SVSIM_DEOPT_MEMROW],
             mgr->n_deopt[SVSIM_DEOPT_XSTORE],
             ndeopt - mgr->n_deopt[SVSIM_DEOPT_UNKNOWN]
             - mgr->n_deopt[SVSIM_DEOPT_MEMROW]
             - mgr->n_deopt[SVSIM_DEOPT_XSTORE],
             pstats.recovered_units);
   }

   svsim_delay_free(mgr);
   svsim_stages_free(mgr);
   free(mgr->eg_armed);
   free(mgr->ff_eg_bit);
   free(mgr->ff_extra_lo);
   free(mgr->ff_extra_eg);
   free(mgr->sequdps);
   free(mgr->ff_sequdp);
   ACLEAR(mgr->sequdp_chg);
   svsim_aligned_free(mgr->luts);
   free(mgr->lut_raw_g);
   free(mgr->disp_lut);
   free(mgr->lut_mask);
   free(mgr->pre_lut_cids);
   free(mgr->pre_lut_raws);
   svsim_aligned_free(mgr->pre_luts);
   free(mgr->cone_supp_mask);
   free(mgr->val1);
   free(mgr->v1_only_nets);
   free(mgr->v1_dirty_luts);
   svsim_aligned_free(mgr->ffluts);
   free(mgr->ff_lut);
   free(mgr->fflut_k);
   ACLEAR(mgr->ff_chg);

   for (unsigned i = 0; i < mgr->modules.count; i++) {
      rt_svsim_module_t *mod = mgr->modules.items[i];
      bool link = false;
      for (uint32_t c = 0; c < MAX(mod->desc.hdr->nchunks, 1); c++) {
         if (mod->chunk_fn[c] == svsim_jit_chunk)
            free(mod->chunk_aux[c]);
         else if (mod->chunk_fn[c] == svsim_link_chunk) {
            free(mod->chunk_aux[c]);
            link = true;
         }
      }
      if (link)
         free((void *)mod->blob);   // Made by x_svsim_link
      free(mod->chunk_fn);
      free(mod->chunk_aux);
      free(mod->ccone_eval_fn);
      free(mod->ccone_hist_fn);
      free(mod->ccone_dis_fn);
      if (mod->gen_names != NULL)
         shash_free(mod->gen_names);
      free(mod);
   }
   ACLEAR(mgr->modules);

   for (uint32_t i = 0; i < mgr->nccones; i++) {
      if (mgr->ccones[i].sva != NULL
          && (mgr->ccone_own || mgr->checker_verify))
         sva_set_notify(mgr->ccones[i].sva, NULL);
      free(mgr->ccones[i].hist_buf);
   }
   free(mgr->ccones);
   free(mgr->ccmem);
   free(mgr->cc_dis_lo);
   free(mgr->cc_dis);
   free(mgr->cc_in_lo);
   free(mgr->cc_in);
   free(mgr->sampled_copies);
   free(mgr->samp_lo);
   free(mgr->samp_idx);
   free(mgr->samp_dirty);
   ACLEAR(mgr->shadow_dirty);
   ACLEAR(mgr->ccone_pend);
   ACLEAR(mgr->ccone_eg_pend);
   ACLEAR(mgr->ccone_inline_pend);
   ACLEAR(mgr->cc_dis_dirty);
   ACLEAR(mgr->ccone_wakes);

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      free(inst->sigs);
      free(inst->sig_offsets);
      free(inst->ccone_shadow);
      free(inst->ccone_dis_sigs);
      free(inst->ccone_samp_sigs);
      if (mgr->meta_slab == NULL) {
         free(inst->net_ids);
         free(inst->ctx->mems);
      }
      if (inst->own_ctx) {
         free(inst->ctx->slots);
         if (mgr->meta_slab == NULL)
            free(inst->ctx);
      }
      else {
         inst->ctx->mems = NULL;
         inst->ctx->net_ids = NULL;
         inst->ctx->marks = NULL;
      }
   }
   ACLEAR(mgr->insts);

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      if (mgr->nets[g].watch != NULL && mgr->model != NULL)
         watch_free(mgr->model, mgr->nets[g].watch);
   }

   hash_free(mgr->mod_map);
   if (mgr->link_mods != NULL)
      ihash_free(mgr->link_mods);
   if (mgr->sig_map != NULL)
      hash_free(mgr->sig_map);
   svsim_free_arena(mgr->arena, mgr->arena_mmap_bytes);
   svsim_free_arena(mgr->mem_arena, mgr->mem_mmap_bytes);
   if (mgr->zero_b != NULL) {
      nvc_memprotect(mgr->zero_b, mgr->zero_bytes, MEM_RW);
      nvc_munmap(mgr->zero_b, mgr->zero_bytes);
   }
   free(mgr->shadow);
   free(mgr->slclk);
   free(mgr->slclk_ng);
   ACLEAR(mgr->touch);
   ACLEAR(mgr->touch_all);
   ACLEAR(mgr->glitches);
   if (mgr->meta_slab != NULL) {
      svsim_free_arena(mgr->meta_slab, mgr->meta_mmap_bytes);
      mgr->l0.w = mgr->l0.s = NULL;
      mgr->l0.hdr = NULL;
      mgr->l0.raw = NULL;
   }
   else {
      free(mgr->mems);
      svsim_aligned_free(mgr->hot);
      free(mgr->nets);
      free(mgr->slink_dn_lo);
      free(mgr->slink_dn);
      free(mgr->slink_dn_par);
      free(mgr->slink_dn_words);
      free(mgr->slink_dn_u1);
      free(mgr->slink_dn_prev);
      free(mgr->slink_up_lo);
      free(mgr->slink_up);
      free(mgr->fan);
      free(mgr->fanw);
      free(mgr->mtab);
      free(mgr->fwd_lo);
      free(mgr->fwd);
      free(mgr->own_groups);
      free(mgr->fwd_qhi);
      free(mgr->disp);
      free(mgr->ff);
      free(mgr->ff_armed);
      free(mgr->groups);
      free(mgr->ffmem);
      free(mgr->net_groups);
      bits_free(&(mgr->l0));
   }
   free(mgr->mtab_lo);
   free(mgr->mtab_ent);
   ACLEAR(mgr->memrel);
   free(mgr->own_eg);
   free(mgr->dclk_ents);
   free(mgr->dclk_flag);
   free(mgr->dclk_cone);
   if (!mgr->dclk_slab_orig) {
      free(mgr->dclk_orig_groups);
      free(mgr->dclk_orig_ffmem);
      free(mgr->dclk_orig_net_groups);
   }
   free(mgr->dclk_orig_ccmem);
   free(mgr->dclk_orig_eg_range);
   free(mgr->dclk_orig_ff_groups);
   free(mgr->dclk_orig_ff_extra);
   free(mgr->dclk_orig_fan);
   free(mgr->dclk_orig_fan_hi);
   free(mgr->dclk_orig_ff_hi);
   free(mgr->dclk_new_groups);
   free(mgr->dclk_new_ffmem);
   free(mgr->dclk_new_net_groups);
   free(mgr->dclk_new_fanw);
   free(mgr->dclk_new_fwd_qhi);
   free(mgr->dclk_new_efwd_groups);
   free(mgr->dclk_restored_fanw);
   free(mgr->sig_next);
   free(mgr->cone_stmt);
   free(mgr->cone_name);
   free(mgr->net_writer);
   free(mgr->cw_lo);
   free(mgr->cw);
   free(mgr->self_lo);
   free(mgr->self_nets);
   ACLEAR(mgr->self_snap);
   free(mgr->sens_mode);
   free(mgr->sens_lo);
   free(mgr->sens);
   free(mgr->sens_snap);
   free(mgr->sens_pend);
   free(mgr->sens_net_lo);
   free(mgr->sens_net_ent);
   free(mgr->cone_inst);
   free(mgr->cone_local);
   free(mgr->cone_cyc);
   free(mgr->cone_dead);
   free(mgr->net_dead);
   free(mgr->ffw_lo);
   free(mgr->ffw);
   bits_free(&(mgr->reset_todo));
   ACLEAR(mgr->trig_a);
   ACLEAR(mgr->trig_b);
   ACLEAR(mgr->commits);
   ACLEAR(mgr->pubq);
   ACLEAR(mgr->t0ev);
   ACLEAR(mgr->defer_in);
   ACLEAR(mgr->defer_words);
   ACLEAR(mgr->publish_in);
   for (unsigned i = 0; i < mgr->vholds.count; i++) {
      free(mgr->vholds.items[i].mask);
      ACLEAR(mgr->vholds.items[i].inputs);
   }
   ACLEAR(mgr->vholds);
   for (unsigned i = 0; i < mgr->vwraps.count; i++)
      ACLEAR(mgr->vwraps.items[i].nets);
   ACLEAR(mgr->vwraps);
   ACLEAR(mgr->vhold_snap);
   ACLEAR(mgr->report_hits);
   free(mgr->report_proc_id);
   free(mgr->report_proc);
   free(mgr);
}

rt_svsim_module_t *rt_svsim_add_module(rt_svsim_mgr_t *mgr, const void *blob,
                                       size_t size)
{
   rt_svsim_module_t *mod = hash_get(mgr->mod_map, blob);
   if (mod != NULL)
      return mod;

   if (mgr->finished)
      fatal_trace("svsim module registered after model reset");

   mod = xcalloc(sizeof(rt_svsim_module_t));
   const char *why;
   if (!svsim_desc_parse(blob, size, &(mod->desc), &why))
      fatal_trace("invalid svsim module descriptor: %s", why);

   mod->blob = blob;
   const uint32_t nchunks = MAX(mod->desc.hdr->nchunks, 1);
   mod->chunk_fn  = xcalloc_array(nchunks, sizeof(svsim_chunk_fn_t));
   mod->chunk_aux = xcalloc_array(nchunks, sizeof(void *));
   if (mod->desc.hdr->nccones > 0) {
      mod->ccone_eval_fn = xcalloc_array(mod->desc.hdr->nccones,
                                         sizeof(svsim_jit_fn_t));
      mod->ccone_hist_fn = xcalloc_array(mod->desc.hdr->nccones,
                                         sizeof(svsim_jit_fn_t));
      mod->ccone_dis_fn  = xcalloc_array(mod->desc.hdr->nccones,
                                         sizeof(svsim_jit_fn_t));
   }

   hash_put(mgr->mod_map, blob, mod);
   APUSH(mgr->modules, mod);
   return mod;
}

void rt_svsim_module_set_chunk(rt_svsim_module_t *mod, uint32_t chunk,
                               svsim_chunk_fn_t fn, void *aux)
{
   assert(chunk < MAX(mod->desc.hdr->nchunks, 1));
   mod->chunk_fn[chunk]  = fn;
   mod->chunk_aux[chunk] = aux;
}

const svsim_desc_t *rt_svsim_module_desc(rt_svsim_module_t *mod)
{
   return &(mod->desc);
}

void rt_svsim_add_instance(rt_svsim_mgr_t *mgr, rt_svsim_module_t *mod,
                           svsim_inst_ctx_t *ctx, sig_shared_t **sigs,
                           const int32_t *sig_offsets, uint64_t **port_slots)
{
   if (mgr->finished)
      fatal_trace("svsim instance registered after model reset");

   const uint32_t nnets = mod->desc.hdr->nnets;

   svsim_inst_t inst = {
      .mod     = mod,
      .ctx     = ctx,
      .net_ids = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t)),
   };
   if (mod->desc.hdr->shadow_bytes > 0)
      inst.ccone_shadow = xcalloc(mod->desc.hdr->shadow_bytes);
   if (mod->desc.hdr->nccones > 0)
      inst.ccone_dis_sigs = xcalloc_array(mod->desc.hdr->nccones,
                                          sizeof(rt_signal_t *));
   if (mod->desc.hdr->nsampled > 0)
      inst.ccone_samp_sigs = xcalloc_array(mod->desc.hdr->nsampled,
                                           sizeof(rt_signal_t *));

   if (sigs != NULL) {
      inst.sigs = xmalloc_array(MAX(nnets, 1), sizeof(sig_shared_t *));
      memcpy(inst.sigs, sigs, nnets * sizeof(sig_shared_t *));
   }
   if (sig_offsets != NULL) {
      inst.sig_offsets = xmalloc_array(MAX(nnets, 1), sizeof(int32_t));
      memcpy(inst.sig_offsets, sig_offsets, nnets * sizeof(int32_t));
   }

   memset(ctx, 0, sizeof(svsim_inst_ctx_t));
   ctx->slots   = port_slots;
   ctx->mgr     = mgr;
   ctx->net_ids = inst.net_ids;

   APUSH(mgr->insts, inst);
}

static rt_svsim_mgr_t *svsim_model_mgr(void)
{
   rt_model_t *m = get_model();
   rt_svsim_mgr_t **ref = rt_svsim_model_ref(m);
   if (*ref == NULL)
      *ref = rt_svsim_mgr_new(m, NULL, NULL);
   return *ref;
}

void *x_svsim_module(const void *desc, size_t size)
{
   return rt_svsim_add_module(svsim_model_mgr(), desc, size);
}

void x_svsim_instance(void *module, svsim_inst_ctx_t *ctx,
                      sig_shared_t **sigs, const int32_t *sig_offsets,
                      uint64_t **port_slots)
{
   rt_svsim_add_instance(svsim_model_mgr(), module, ctx, sigs, sig_offsets,
                         port_slots);
}

void x_svsim_finish(void)
{
   // Nothing to do: the manager is built at model reset, once every
   // instance init unit has run
}

////////////////////////////////////////////////////////////////////////////////
// Generated code

static inline size_t svsim_ctx_bytes(uint32_t nports)
{
   return SVSIM_CTX_SLOT_OFF + 2 * (size_t)MAX(nports, 1u) * sizeof(intptr_t);
}

static int32_t svsim_jit_chunk(void *aux, svsim_inst_ctx_t *ctx,
                               uint32_t local, uint32_t mode)
{
   const svsim_jit_fn_t *jf = aux;
   jit_scalar_t *args = svsim_batch_args;
   assert(args != NULL);

   args[0].pointer = ctx->inst;
   args[1].pointer = ctx->a_base;
   args[2].pointer = ctx;
   args[3].integer = local;
   args[4].integer = mode;

   jit_call_args_guarded(jf->jit, jf->handle, args, svsim_tlab);
   return (int32_t)args[0].integer;
}

svsim_inst_ctx_t *rt_svsim_add_own_instance(rt_svsim_mgr_t *mgr,
                                            rt_svsim_module_t *mod,
                                            sig_shared_t **sigs,
                                            const int32_t *sig_offsets)
{
   const uint32_t nports = mod->desc.hdr->nports;
   const uint32_t nnets = mod->desc.hdr->nnets;

   svsim_inst_ctx_t *ctx = xcalloc(svsim_ctx_bytes(nports));
   uint64_t **slots = xcalloc_array(MAX(nports, 1u), sizeof(uint64_t *));
   sig_shared_t **tmp_sigs LOCAL = NULL;
   int32_t *tmp_offs LOCAL = NULL;
   if (sigs == NULL) {
      tmp_sigs = xcalloc_array(MAX(nnets, 1u), sizeof(sig_shared_t *));
      sigs = tmp_sigs;
   }
   if (sig_offsets == NULL) {
      tmp_offs = xcalloc_array(MAX(nnets, 1u), sizeof(int32_t));
      sig_offsets = tmp_offs;
   }

   rt_svsim_add_instance(mgr, mod, ctx, sigs, sig_offsets, slots);
   mgr->insts.items[mgr->insts.count - 1].own_ctx = true;
   ctx->net_base = mgr->insts.count - 1;
   return ctx;
}

////////////////////////////////////////////////////////////////////////////////
// Port links
//
// A port connected to a concatenation of nets or of constant selects of
// them (the carry outputs of a netlist cell connected bit by bit) is a
// continuous assignment between the port and the parts.  Instead of a
// kernel process per connection, the init code of the instance registers
// a link (x_svsim_link): an instance of a descriptor made here with a net
// for the port (net 0) and one for each part of the concatenation (nets
// 1..n, the most significant part first) and one continuous assignment
// cone, evaluated by svsim_link_chunk.  The nets are port nets bound to
// the kernel signals of the port and of the parts, so they are the global
// nets of whatever else svsim runs on those signals.

typedef struct {
   uint32_t dir;        // SVSIM_LINK_IN: parts to port, else port to parts
   uint32_t width;      // Bits of the port
   uint32_t nparts;
   uint64_t const_mask; // Constant bit positions (SVSIM_LINK_IN only)
   uint64_t const_a;    // Constant A-plane bits (masked by const_mask)
   uint64_t const_b;    // Constant B-plane bits (masked by const_mask)
   uint64_t pd_mask;    // Per-bit pull-down: z -> 0 (SVSIM_LINK_IN only)
   uint64_t pu_mask;    // Per-bit pull-up:   z -> 1 (SVSIM_LINK_IN only)
   uint64_t xor0_mask;  // Per-bit ^ 1'b0: z/x -> x (SVSIM_LINK_IN only)
   uint64_t xor1_mask;  // Per-bit ^ 1'b1: inv, z/x -> x (SVSIM_LINK_IN only)
   uint32_t lsb[64];    // Least significant bit of each dynamic part
   uint32_t pw[64];     // Width of each dynamic part
} svsim_link_t;

static inline uint64_t svsim_link_mask(uint32_t w)
{
   return w >= 64 ? ~UINT64_C(0) : (UINT64_C(1) << w) - 1;
}

static int32_t svsim_link_chunk(void *aux, svsim_inst_ctx_t *ctx,
                                uint32_t local, uint32_t mode)
{
   // The context of the link instance is followed by the distance from
   // a_base to the A word of each port slot (svsim.h, SVSIM_CTX_SLOT_OFF)
   const svsim_link_t *l = aux;
   const intptr_t pd = ctx->plane_delta;
   const intptr_t *slot = (const intptr_t *)((char *)ctx + SVSIM_CTX_SLOT_OFF);
#define LINK_A(k) ((uint64_t *)((char *)ctx->a_base + slot[(k)]))
   uint64_t *pa = LINK_A(0);
   uint64_t *pb = (uint64_t *)((char *)pa + pd);
   const uint64_t pmask = svsim_link_mask(l->width);

   if (l->dir == SVSIM_LINK_IN) {
      uint64_t a = l->const_a, b = l->const_b;
      for (uint32_t k = 0; k < l->nparts; k++) {
         const uint64_t *ea = LINK_A(k + 1);
         const uint64_t *eb = (const uint64_t *)((const char *)ea + pd);
         const uint64_t m = svsim_link_mask(l->pw[k]);
         const unsigned shift = l->lsb[k];
         uint64_t va = *ea & m;
         uint64_t vb = *eb & m;
         const uint64_t pdm = (l->pd_mask >> shift) & m;
         const uint64_t pum = (l->pu_mask >> shift) & m;
         if (pdm | pum) {
            const uint64_t z = ~va & vb;
            va |= z & pum;
            vb &= ~(z & (pdm | pum));
         }
         const uint64_t x0m = (l->xor0_mask >> shift) & m;
         const uint64_t x1m = (l->xor1_mask >> shift) & m;
         if (x0m | x1m) {
            const uint64_t xm = x0m | x1m;
            va = (va & ~xm) | (((va ^ x1m) | vb) & xm);
         }
         a |= va << shift;
         b |= vb << shift;
      }
      if (((*pa ^ a) | (*pb ^ b)) & pmask) {
         *pa = (*pa & ~pmask) | a;
         *pb = (*pb & ~pmask) | b;
         x_svsim_mark(ctx, 0);
      }
   }
   else {
      for (uint32_t k = 0; k < l->nparts; k++) {
         uint64_t *ea = LINK_A(k + 1);
         uint64_t *eb = (uint64_t *)((char *)ea + pd);
         const uint64_t m = svsim_link_mask(l->pw[k]);
         const uint64_t a = (*pa >> l->lsb[k]) & m;
         const uint64_t b = (*pb >> l->lsb[k]) & m;
         if (((*ea ^ a) | (*eb ^ b)) & m) {
            *ea = (*ea & ~m) | a;
            *eb = (*eb & ~m) | b;
            x_svsim_mark(ctx, k + 1);
         }
      }
   }

#undef LINK_A
   return SVSIM_OK;
}

void *x_svsim_link_xform(uint32_t dir, uint32_t width, uint64_t starts,
                         uint64_t const_mask, uint64_t const_a,
                         uint64_t const_b, uint64_t pd_mask,
                         uint64_t pu_mask, uint64_t xor0_mask,
                         uint64_t xor1_mask)
{
   // STARTS has bit i set where a dynamic part starts (its least significant
   // bit) in a port of WIDTH bits; CONST_MASK marks constant bit positions
   // (SVSIM_LINK_IN only), whose values come from CONST_A / CONST_B.
   rt_svsim_mgr_t *mgr = svsim_model_mgr();
   const uint64_t pmask = svsim_link_mask(width);
   if (width == 0 || width > 64 || !((starts | const_mask) & 1)
       || (starts & ~pmask) != 0 || (const_mask & ~pmask) != 0
       || (starts & const_mask) != 0
       || (dir != SVSIM_LINK_IN
           && (const_mask | pd_mask | pu_mask | xor0_mask | xor1_mask) != 0)
       || ((pd_mask | pu_mask | xor0_mask | xor1_mask) & (~pmask | const_mask)))
      fatal_trace("invalid svsim port link layout");

   const_a &= const_mask;
   const_b &= const_mask;

   if (mgr->link_mods == NULL)
      mgr->link_mods = ihash_new(16);

   uint64_t key = (starts * UINT64_C(0x9e3779b97f4a7c15))
      ^ ((uint64_t)width << 1) ^ (dir == SVSIM_LINK_IN);
   if (const_mask != 0) {
      key ^= const_mask * UINT64_C(0xbf58476d1ce4e5b9);
      key ^= const_a * UINT64_C(0x94d049bb133111eb);
      key ^= const_b * UINT64_C(0x517cc1b727220a95);
   }
   if (pd_mask | pu_mask | xor0_mask | xor1_mask) {
      key ^= pd_mask * UINT64_C(0xd6e8feb86659fd93);
      key ^= pu_mask * UINT64_C(0xa5a3564e27f886e9);
      key ^= xor0_mask * UINT64_C(0x2545f4914f6cdd1d);
      key ^= xor1_mask * UINT64_C(0x9e3779b185ebca87);
   }
   rt_svsim_module_t *mod = NULL;
   for (uint64_t k = key;; k++) {
      // Open addressing on collisions of the layout key
      rt_svsim_module_t *m = ihash_get(mgr->link_mods, k);
      if (m == NULL) {
         svsim_link_t *l = xcalloc(sizeof(svsim_link_t));
         l->dir = dir;
         l->width = width;
         l->const_mask = const_mask;
         l->const_a = const_a;
         l->const_b = const_b;
         l->pd_mask = pd_mask;
         l->pu_mask = pu_mask;
         l->xor0_mask = xor0_mask;
         l->xor1_mask = xor1_mask;
         uint32_t pos[64], pw[64], n = 0;
         for (uint32_t i = 0; i < width; ) {
            if (const_mask & (UINT64_C(1) << i)) {
               i++;
               continue;
            }
            if (!(starts & (UINT64_C(1) << i)))
               fatal_trace("invalid svsim port link dynamic start");
            const uint32_t lsb = i++;
            while (i < width && !(const_mask & (UINT64_C(1) << i))
                   && !(starts & (UINT64_C(1) << i)))
               i++;
            pos[n] = lsb;
            pw[n] = i - lsb;
            n++;
         }
         l->nparts = n;
         for (uint32_t j = 0; j < n; j++) {
            // Part 0 is the most significant
            l->lsb[j] = pos[n - 1 - j];
            l->pw[j]  = pw[n - 1 - j];
         }

         svsim_desc_builder_t *b = svsim_desc_builder_new("$svsim_link");
         const uint32_t pin = dir == SVSIM_LINK_IN
            ? SVSIM_NET_OUTPUT : SVSIM_NET_INPUT;
         const uint32_t ein = dir == SVSIM_LINK_IN
            ? SVSIM_NET_INPUT : SVSIM_NET_OUTPUT;
         svsim_desc_add_port_net(b, "port", width, 1, pin, SVSIM_NONE);
         uint32_t parts[64];
         for (uint32_t j = 0; j < n; j++) {
            char name[16];
            checked_sprintf(name, sizeof(name), "part%u", j);
            parts[j] = svsim_desc_add_port_net(b, name, l->pw[j], 1, ein,
                                               SVSIM_NONE);
         }
         const uint32_t port = 0;
         if (dir == SVSIM_LINK_IN)
            svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, SVSIM_CF_RESET_RUN, 0, 0,
                                parts, n, &port, 1, SVSIM_NONE, SVSIM_NONE);
         else
            svsim_desc_add_cone(b, SVSIM_CONE_ASSIGN, SVSIM_CF_RESET_RUN, 0, 0,
                                &port, 1, parts, n, SVSIM_NONE, SVSIM_NONE);
         size_t size;
         void *blob = svsim_desc_finish(b, &size);
         svsim_desc_builder_free(b);

         m = rt_svsim_add_module(mgr, blob, size);
         rt_svsim_module_set_chunk(m, 0, svsim_link_chunk, l);
         ihash_put(mgr->link_mods, k, m);
         mod = m;
         break;
      }
      const svsim_link_t *l = m->chunk_aux[0];
      uint64_t mstarts = 0;
      for (uint32_t j = 0; j < l->nparts; j++)
         mstarts |= UINT64_C(1) << l->lsb[j];
      if (l->dir == dir && l->width == width && mstarts == starts
          && l->const_mask == const_mask && l->const_a == const_a
          && l->const_b == const_b && l->pd_mask == pd_mask
          && l->pu_mask == pu_mask && l->xor0_mask == xor0_mask
          && l->xor1_mask == xor1_mask) {
         mod = m;
         break;
      }
   }

   svsim_inst_ctx_t *ctx = rt_svsim_add_own_instance(mgr, mod, NULL, NULL);
   mgr->insts.items[mgr->insts.count - 1].link = true;
   return ctx;
}

void *x_svsim_link_const(uint32_t dir, uint32_t width, uint64_t starts,
                         uint64_t const_mask, uint64_t const_a,
                         uint64_t const_b)
{
   return x_svsim_link_xform(dir, width, starts, const_mask, const_a, const_b,
                             0, 0, 0, 0);
}

void *x_svsim_link(uint32_t dir, uint32_t width, uint64_t starts)
{
   return x_svsim_link_xform(dir, width, starts, 0, 0, 0, 0, 0, 0, 0);
}

void *x_svsim_inst_new(void *module)
{
   rt_svsim_mgr_t *mgr = svsim_model_mgr();
   svsim_inst_ctx_t *ctx = rt_svsim_add_own_instance(mgr, module, NULL, NULL);
   mgr->insts.items[mgr->insts.count - 1].scope =
      rt_island_model_active_scope(mgr->model);
   return ctx;
}

// The generate-local net of an instance that the kernel signal of a
// generate scope below it stands for: the lowering names such a net
// "%BLK[2]%INNER.name" after its generate scope path, the kernel scope of
// the signal is "<instance>.BLK[2].INNER"
static uint32_t svsim_gen_local(svsim_inst_t *inst, sig_shared_t *ss)
{
   rt_svsim_module_t *mod = inst->mod;
   const svsim_desc_t *d = &(mod->desc);

   if (mod->gen_names == NULL) {
      mod->gen_names = shash_new(64);
      LOCAL_TEXT_BUF tb = tb_new();
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         const char *name = svsim_desc_str(d, nd->name);
         if (nd->decl != SVSIM_NONE || name[0] != '%')
            continue;
         tb_rewind(tb);
         for (const char *p = name + 1; *p != '\0'; p++)
            tb_append(tb, *p == '%' ? '.' : *p);
         shash_put(mod->gen_names, tb_get(tb), (void *)(uintptr_t)(k + 1));
      }
   }

   rt_signal_t *sig = container_of(ss, rt_signal_t, shared);
   if (inst->scope == NULL || sig->parent == NULL || sig->where == NULL)
      return SVSIM_NONE;

   const char *iname = istr(inst->scope->name);
   const size_t ilen = strlen(iname);
   const char *pname = istr(sig->parent->name);
   if (strncmp(pname, iname, ilen) != 0 || pname[ilen] != '.')
      return SVSIM_NONE;

   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "%s.%s", pname + ilen + 1,
             istr(object_ident((object_t *)sig->where)));
   const uintptr_t v = (uintptr_t)shash_get(mod->gen_names, tb_get(tb));
   return v == 0 ? SVSIM_NONE : v - 1;
}

void x_svsim_bind(void *ctx, uint32_t local, sig_shared_t *ss,
                  int32_t offset)
{
   svsim_inst_ctx_t *c = ctx;
   rt_svsim_mgr_t *mgr = c->mgr;
   assert(!mgr->finished && c->net_base < mgr->insts.count);
   svsim_inst_t *inst = &(mgr->insts.items[c->net_base]);
   if (local != SVSIM_NONE && local >= SVSIM_BIND_CCONE_SAMP_BASE) {
      const uint32_t idx = local - SVSIM_BIND_CCONE_SAMP_BASE;
      assert(idx < inst->mod->desc.hdr->nsampled && ss != NULL);
      inst->ccone_samp_sigs[idx] = container_of(ss, rt_signal_t, shared);
      return;
   }
   if (local != SVSIM_NONE && local >= SVSIM_BIND_CCONE_DIS_BASE) {
      const uint32_t idx = local - SVSIM_BIND_CCONE_DIS_BASE;
      assert(idx < inst->mod->desc.hdr->nccones && ss != NULL);
      inst->ccone_dis_sigs[idx] = container_of(ss, rt_signal_t, shared);
      return;
   }
   if (local == SVSIM_NONE && (local = svsim_gen_local(inst, ss)) == SVSIM_NONE)
      return;   // Not a net of the cones
   assert(inst->ctx == c && local < inst->mod->desc.hdr->nnets);
   inst->sigs[local] = ss;
   inst->sig_offsets[local] = offset;
}

static void svsim_claim_reports(rt_svsim_mgr_t *mgr, svsim_inst_t *inst)
{
   if (inst->claimed || mgr->model == NULL || inst->ctx->inst == NULL)
      return;
   inst->claimed = true;

   const bool can_claim = rt_engine_can_claim(mgr->model);
   const bool verify = rt_checker_verify_enabled(mgr->model);
   if (!can_claim && !verify)
      return;

   const svsim_desc_t *d = &(inst->mod->desc);
   const svsim_desc_header_t *h = d->hdr;
   if (can_claim) {
      for (uint32_t i = 0; i < h->ncones; i++) {
         if (d->cones[i].report_proc_id != 0)
            rt_engine_claim_proc(mgr->model, inst->ctx->inst,
                                 d->cones[i].report_proc_id);
      }
      for (uint32_t i = 0; i < h->nccone_helpers; i++)
         rt_engine_claim_proc(mgr->model, inst->ctx->inst,
                              d->list[h->ccone_helpers + i]);
   }
   for (uint32_t i = 0; i < h->nccones; i++)
      rt_engine_claim_proc(mgr->model, inst->ctx->inst, d->ccones[i].proc_id);
   for (uint32_t i = 0; i < h->ndead_reports; i++)
      rt_engine_claim_dead_proc(mgr->model, inst->ctx->inst,
                                d->list[h->dead_reports + i]);
}

void x_svsim_chunk(void *ctx, uint32_t chunk, ffi_closure_t *closure)
{
   svsim_inst_ctx_t *c = ctx;
   rt_svsim_mgr_t *mgr = c->mgr;
   svsim_inst_t *inst = &(mgr->insts.items[c->net_base]);
   rt_svsim_module_t *mod = inst->mod;

   c->inst = closure->args[0].pointer;
   svsim_claim_reports(mgr, inst);

   if (chunk >= SVSIM_CHUNK_CCONE_EVAL_BASE) {
      svsim_jit_fn_t *dst = NULL;
      if (chunk >= SVSIM_CHUNK_CCONE_DIS_BASE) {
         const uint32_t idx = chunk - SVSIM_CHUNK_CCONE_DIS_BASE;
         assert(idx < mod->desc.hdr->nccones);
         dst = &(mod->ccone_dis_fn[idx]);
      }
      else if (chunk >= SVSIM_CHUNK_CCONE_HIST_BASE) {
         const uint32_t idx = chunk - SVSIM_CHUNK_CCONE_HIST_BASE;
         assert(idx < mod->desc.hdr->nccones);
         dst = &(mod->ccone_hist_fn[idx]);
      }
      else {
         const uint32_t idx = chunk - SVSIM_CHUNK_CCONE_EVAL_BASE;
         assert(idx < mod->desc.hdr->nccones);
         dst = &(mod->ccone_eval_fn[idx]);
      }
      if (dst->jit == NULL) {
         dst->jit = rt_island_model_jit(mgr->model);
         dst->handle = closure->handle;
      }
      else
         assert(dst->handle == closure->handle);
      return;
   }

   // The function is shared by all instances of the module
   if (mod->chunk_fn[chunk] == NULL) {
      svsim_jit_fn_t *jf = xcalloc(sizeof(svsim_jit_fn_t));
      jf->jit = rt_island_model_jit(mgr->model);
      jf->handle = closure->handle;
      rt_svsim_module_set_chunk(mod, chunk, svsim_jit_chunk, jf);
   }
   else
      assert(((svsim_jit_fn_t *)mod->chunk_aux[chunk])->handle
             == closure->handle);
}

typedef struct {
   bool (*fn)(rt_model_t *, rt_svsim_mgr_t *, void *);
   rt_model_t     *m;
   rt_svsim_mgr_t *mgr;
   void           *arg;
   bool            ok;
} svsim_guard_t;

static void svsim_guard_tramp(void *arg)
{
   svsim_guard_t *g = arg;
   jit_t *jit = rt_island_model_jit(g->m);
   jit_batch_ctx_t batch;
   jit_batch_begin(jit, &batch);
   svsim_batch_args = batch.args;
   g->ok = (*g->fn)(g->m, g->mgr, g->arg);
   svsim_batch_args = NULL;
   jit_batch_end(&batch);
}

// Runs fn with the chunk functions of generated code callable; returns
// false if fn failed or the generated code raised an error
static bool svsim_run_guarded(rt_model_t *m, rt_svsim_mgr_t *mgr,
                              bool (*fn)(rt_model_t *, rt_svsim_mgr_t *,
                                         void *),
                              void *arg)
{
   if (m == NULL || svsim_batch_args != NULL)
      return (*fn)(m, mgr, arg);

   tlab_t *tlab = rt_svsim_model_tlab(m), null_tlab;
   if (tlab == NULL) {
      null_tlab = jit_null_tlab(rt_island_model_jit(m));
      tlab = &null_tlab;
   }

   svsim_guard_t g = { .fn = fn, .m = m, .mgr = mgr, .arg = arg };
   svsim_tlab = tlab;
   const bool ran = jit_run_guarded(rt_island_model_jit(m),
                                    svsim_guard_tramp, &g);
   svsim_batch_args = NULL;
   svsim_tlab = NULL;
   if (tlab != &null_tlab && (tlab->alloc != 0 || tlab->mem_dirty != 0))
      tlab_reset(tlab);   // Nothing the chunk functions allocate is live
   if (!ran)
      mgr->error = true;
   return ran && g.ok;
}

////////////////////////////////////////////////////////////////////////////////
// Building the global graph

typedef struct {
   rt_signal_t *sig;
   int32_t      off;
   uint32_t     width;
   uint32_t     nelems;
   uint32_t     net;
   uint32_t     next;   // Chain of nets on the same signal, + 1
} svsim_sigkey_t;

static uint32_t svsim_unify_nets(rt_svsim_mgr_t *mgr)
{
   // Local nets with the same kernel signal, offset and shape are one
   // global net (a port connected to a slice of a wider net is a net of
   // its own, kept current through the kernel signal).
   // At most one of them may own storage in its instance block; the others
   // are port nets that reach it through a port slot.
   A(svsim_sigkey_t) keys = AINIT;
   mgr->sig_map = hash_new(256);

   uint32_t nglobal = 0;
   A(uint32_t) owner = AINIT;     // Owning instance + 1 per global net
   A(uint32_t) owner_local = AINIT;
   A(int32_t) gsig_off = AINIT;
   A(rt_signal_t *) gsig = AINIT;

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         rt_signal_t *sig = NULL;
         if (inst->sigs != NULL && inst->sigs[k] != NULL)
            sig = container_of(inst->sigs[k], rt_signal_t, shared);
         const int32_t off = inst->sig_offsets ? inst->sig_offsets[k] : 0;

         if (nd->flags & SVSIM_NET_OBSERVER) {
            // No storage: matched to the global nets on its signal by
            // svsim_boundary_pub
            inst->net_ids[k] = SVSIM_NONE;
            continue;
         }

         uint32_t g = UINT32_MAX;
         if (sig != NULL) {
            for (uintptr_t e = (uintptr_t)hash_get(mgr->sig_map, sig);
                 e != 0; e = keys.items[e - 1].next) {
               const svsim_sigkey_t *key = &(keys.items[e - 1]);
               if (key->off == off && key->width == nd->width
                   && key->nelems == nd->nelems) {
                  g = key->net;
                  break;
               }
            }
         }

         const bool is_port = !!(nd->flags & SVSIM_NET_PORT)
            || d->hdr->ncones == 0;

         if (g == UINT32_MAX) {
            g = nglobal++;
            APUSH(owner, is_port ? 0 : i + 1);
            APUSH(owner_local, k);
            APUSH(gsig, sig);
            APUSH(gsig_off, off);
            if (sig != NULL) {
               svsim_sigkey_t key = {
                  .sig    = sig,
                  .off    = off,
                  .width  = nd->width,
                  .nelems = nd->nelems,
                  .net  = g,
                  .next = (uintptr_t)hash_get(mgr->sig_map, sig),
               };
               APUSH(keys, key);
               hash_put(mgr->sig_map, sig, (void *)(uintptr_t)keys.count);
            }
         }
         else if (!is_port) {
            // Only one of the nets on a signal may own storage
            if (owner.items[g] != 0) {
               const svsim_inst_t *oi = &(mgr->insts.items[owner.items[g] - 1]);
               const svsim_desc_t *od = &(oi->mod->desc);
               fatal_trace("svsim nets %s of %s and %s of %s share storage "
                           "but neither is a port net",
                           svsim_desc_str(od,
                                          od->nets[owner_local.items[g]].name),
                           svsim_desc_str(od, od->hdr->name),
                           svsim_desc_str(d, nd->name),
                           svsim_desc_str(d, d->hdr->name));
            }
            owner.items[g] = i + 1;
            owner_local.items[g] = k;
         }
         inst->net_ids[k] = g;
      }
   }

   // Allocate virtual svsim link nets for single-driver RT_PD_KIND_PORT
   // destinations that feed RT_PD_KIND_NET stages (e.g. FPGA routed cell
   // outputs between IOPATH and INTERCONNECT) and have no existing svsim net.
   typedef struct {
      uint32_t net;
      uint32_t width;
   } svsim_vlink_init_t;
   A(svsim_vlink_init_t) vlinks = AINIT;
   const char *no_vlink_env = getenv("NVC_SVSIM_NO_VLINK");
   const bool vlink_on = mgr->model != NULL && mgr->stage_on
      && (no_vlink_env == NULL || *no_vlink_env == '\0'
          || strcmp(no_vlink_env, "0") == 0);
   const uint32_t total_stages = vlink_on
      ? model_path_stage_count(mgr->model) : 0;
   if (total_stages > 0) {
      hash_t *net_src_sigs = hash_new(256);
      for (uint32_t i = 0; i < total_stages; i++) {
         rt_path_stage_info_t info;
         model_path_stage_info(mgr->model, i, &info);
         if (info.shdr->kind == RT_PD_KIND_NET && info.port_sig != NULL
             && info.dst_sig != NULL && info.dst_sole_driver
             && !info.dst_has_kproc
             && hash_get(mgr->sig_map, info.dst_sig) != NULL)
            hash_put(net_src_sigs, info.port_sig, (void *)(uintptr_t)1);
      }

      for (uint32_t i = 0; i < total_stages; i++) {
         rt_path_stage_info_t info;
         model_path_stage_info(mgr->model, i, &info);
         const rt_path_shape_hdr_t *shdr = info.shdr;
         if (shdr->kind != RT_PD_KIND_PORT)
            continue;
         if (shdr->n_thunk_conds > 0 || info.has_error_ne_reject || info.has_uid
             || shdr->ndsts != 1 || shdr->width == 0
             || !info.dst_sole_driver || info.dst_has_kproc)
            continue;
         if (info.port_sig == NULL || info.dst_sig == NULL)
            continue;
         if ((info.port_sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC))
             || (info.dst_sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC)))
            continue;
         if (hash_get(net_src_sigs, info.dst_sig) == NULL)
            continue;

         bool overlaps = false;
         const int32_t d_lo = (int32_t)info.dst_offset;
         const int32_t d_hi = d_lo + (int32_t)info.dst_count;
         for (uintptr_t e = (uintptr_t)hash_get(mgr->sig_map, info.dst_sig);
              e != 0; e = keys.items[e - 1].next) {
            const svsim_sigkey_t *key = &(keys.items[e - 1]);
            const int32_t k_lo = key->off;
            const int32_t k_hi = k_lo + (int32_t)(key->width * key->nelems);
            if (k_hi > d_lo && k_lo < d_hi) {
               overlaps = true;
               break;
            }
         }
         if (overlaps)
            continue;

         const uint32_t g = nglobal++;
         APUSH(owner, 0u);
         APUSH(owner_local, 0u);
         APUSH(gsig, info.dst_sig);
         APUSH(gsig_off, (int32_t)info.dst_offset);
         APUSH(vlinks, ((svsim_vlink_init_t){ g, info.dst_count }));
         svsim_sigkey_t key = {
            .sig    = info.dst_sig,
            .off    = (int32_t)info.dst_offset,
            .width  = info.dst_count,
            .nelems = 1,
            .net    = g,
            .next   = (uintptr_t)hash_get(mgr->sig_map, info.dst_sig),
         };
         APUSH(keys, key);
         hash_put(mgr->sig_map, info.dst_sig, (void *)(uintptr_t)keys.count);
      }
      hash_free(net_src_sigs);
   }

   mgr->nnets = nglobal;
   mgr->nets  = xcalloc_array(MAX(nglobal, 1), sizeof(svsim_net_t));
   const size_t hot_bytes = (size_t)MAX(nglobal, 1u) * sizeof(svsim_hotrec_t);
   mgr->hot = svsim_aligned_alloc(64, hot_bytes);
   if (mgr->hot == NULL)
      fatal_trace("svsim: out of memory allocating hot records");
   memset(mgr->hot, 0, hot_bytes);

   // Instance blocks first, then storage for global nets that only port
   // nets refer to (an svsim port whose actual is a kernel net)
   uint32_t words = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      inst->block_off = words;
      if (inst->mod->desc.hdr->ncones > 0)
         words += inst->mod->desc.hdr->block_words;
   }

   for (uint32_t g = 0; g < nglobal; g++) {
      svsim_net_t *n = &(mgr->nets[g]);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      n->sig          = gsig.items[g];
      n->sig_off      = gsig_off.items[g];
      n->inst         = UINT32_MAX;
      h->next_off     = UINT32_MAX;
      h->slink_dn_par = SVSIM_NONE;
   }

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         const uint32_t g = inst->net_ids[k];
         if (g == SVSIM_NONE)
            continue;   // Observer
         svsim_net_t *n = &(mgr->nets[g]);
         svsim_hotrec_t *h = &(mgr->hot[g]);
         if (n->inst == UINT32_MAX) {
            n->inst   = i;
            n->local  = k;
            h->width  = nd->width;
            n->nelems = nd->nelems;
            h->nwords = nd->nwords;
            h->flags  = nd->flags & ~SVSIM_NET_PORT;
            if (n->sig != NULL)
               h->flags &= ~(SVSIM_NET_HIDDEN | SVSIM_NET_ZINIT);
         }
         else if (h->width != nd->width || n->nelems != nd->nelems)
            fatal_trace("svsim net %s is connected to a net of another shape",
                        svsim_desc_str(d, nd->name));
         else {
            // The union of the observer flags of all its names
            h->flags |= nd->flags
               & (SVSIM_NET_PUB | SVSIM_NET_CLOCK | SVSIM_NET_INPUT
                  | SVSIM_NET_OUTPUT | SVSIM_NET_GLITCH | SVSIM_NET_FFW);

            // A two-state name shares a signal with a four-state one only
            // where no unknown bit can reach it (a two-state output port
            // collapsed into a four-state net by vlog_lower_block).  The
            // global net is four-state, so that the four-state cones have
            // their unknown words, and those words start zero and stay
            // so: the two-state cones store only plane A
            if ((h->flags ^ nd->flags) & SVSIM_NET_TWO_STATE) {
               h->flags &= ~SVSIM_NET_TWO_STATE;
               h->flags |= SVSIM_NET_KNOWN;
            }
         }
         if (owner.items[g] == i + 1 && owner_local.items[g] == k
             && nd->nelems == 1)
            h->a_off = inst->block_off + nd->offset;
      }
   }

   for (unsigned i = 0; i < vlinks.count; i++) {
      const svsim_vlink_init_t *vl = &(vlinks.items[i]);
      svsim_net_t *n = &(mgr->nets[vl->net]);
      svsim_hotrec_t *h = &(mgr->hot[vl->net]);
      n->nelems = 1;
      h->width  = vl->width;
      h->nwords = (vl->width + 63u) / 64u;
      h->flags  = 0;
   }
   ACLEAR(vlinks);

   uint32_t nmems = 0;
   for (uint32_t g = 0; g < nglobal; g++) {
      if (mgr->nets[g].nelems > 1)
         mgr->hot[g].a_off = nmems++;
      else if (owner.items[g] == 0) {
         mgr->hot[g].a_off = words;
         words += mgr->hot[g].nwords;
      }
   }
   mgr->nmems = nmems;

   // From here on sig_map holds the first global net of each signal and
   // sig_next chains the others
   hash_free(mgr->sig_map);
   mgr->sig_map = hash_new(256);
   mgr->sig_next = xcalloc_array(MAX(nglobal, 1), sizeof(uint32_t));
   for (uint32_t g = nglobal; g-- > 0; ) {
      rt_signal_t *sig = mgr->nets[g].sig;
      if (sig != NULL) {
         mgr->sig_next[g] = (uintptr_t)hash_get(mgr->sig_map, sig);
         hash_put(mgr->sig_map, sig, (void *)(uintptr_t)(g + 1));
      }
   }

   ACLEAR(keys);
   ACLEAR(owner);
   ACLEAR(owner_local);
   ACLEAR(gsig);
   ACLEAR(gsig_off);
   return words;
}

typedef struct {
   uint32_t inst;
   uint32_t local;
} svsim_cref_t;

static void census_after_finish(rt_svsim_mgr_t *mgr, const svsim_cref_t *cref,
                                const uint32_t *rank, uint32_t ncomb);

// Levelizes the combinational cones (latency 0 and processes) over the
// global net graph: the strongly connected components with Tarjan's
// algorithm (iterative), then a topological order of the components that
// keeps the registration order where the graph allows; cones of a cycle
// keep their registration order.  Returns the order as cone indices and
// sets cyc[c] for a cone on a cycle: SVSIM_CYC_SCC for a component of more
// than one cone, SVSIM_CYC_SELF for a cone that reads a net it writes.
#define SVSIM_CYC_SELF 1
#define SVSIM_CYC_SCC  2

static uint32_t *svsim_levelize(rt_svsim_mgr_t *mgr, const svsim_cref_t *cref,
                                uint32_t ncomb, const uint32_t *wr_lo,
                                const uint32_t *wr_list, const uint32_t *rd_lo,
                                const uint32_t *rd_cones, uint8_t *cyc)
{
   // Successors of cone c: readers of every net c writes
   uint32_t *index = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t *low   = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint8_t  *on    = xcalloc_array(MAX(ncomb, 1), 1);
   uint32_t *stack = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t *order = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t *comp  = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   uint32_t norder = 0, ncomp = 0, sp = 0, next_index = 0;

   typedef struct { uint32_t c, wi, ri; } frame_t;
   frame_t *call = xmalloc_array(MAX(ncomb, 1), sizeof(frame_t));

   for (uint32_t c = 0; c < ncomb; c++)
      index[c] = UINT32_MAX;

   // Strongly connected components (comp)
   for (uint32_t root = 0; root < ncomb; root++) {
      if (index[root] != UINT32_MAX)
         continue;

      uint32_t depth = 0;
      call[depth++] = (frame_t){ root, wr_lo[root], 0 };
      index[root] = low[root] = next_index++;
      stack[sp++] = root;
      on[root] = 1;

      while (depth > 0) {
         frame_t *f = &(call[depth - 1]);
         bool pushed = false;
         while (f->wi < wr_lo[f->c + 1]) {
            const uint32_t net = wr_list[f->wi];
            const uint32_t r0 = rd_lo[net], r1 = rd_lo[net + 1];
            if (f->ri < r1 - r0) {
               const uint32_t s = rd_cones[r0 + f->ri++];
               if (index[s] == UINT32_MAX) {
                  index[s] = low[s] = next_index++;
                  stack[sp++] = s;
                  on[s] = 1;
                  call[depth++] = (frame_t){ s, wr_lo[s], 0 };
                  pushed = true;
                  break;
               }
               else if (on[s] && index[s] < low[f->c])
                  low[f->c] = index[s];
            }
            else {
               f->wi++;
               f->ri = 0;
            }
         }
         if (pushed)
            continue;

         const uint32_t c = f->c;
         if (low[c] == index[c]) {
            // Pop the SCC
            while (sp > 0) {
               const uint32_t s = stack[--sp];
               on[s] = 0;
               comp[s] = ncomp;
               if (s == c)
                  break;
            }
            ncomp++;
         }
         depth--;
         if (depth > 0) {
            frame_t *p = &(call[depth - 1]);
            if (low[c] < low[p->c])
               low[p->c] = low[c];
         }
      }
   }

   // Topological order of the SCCs, the one with the lowest cone index
   // first among those ready (the order in which the kernel would start
   // the processes), cones of an SCC in index order
   uint32_t *indeg = xcalloc_array(MAX(ncomp, 1), sizeof(uint32_t));
   uint32_t *cmin = xmalloc_array(MAX(ncomp, 1), sizeof(uint32_t));
   uint32_t *cfirst = xcalloc_array(ncomp + 1, sizeof(uint32_t));
   uint32_t *cmem = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   for (uint32_t k = 0; k < ncomp; k++)
      cmin[k] = UINT32_MAX;
   for (uint32_t c = 0; c < ncomb; c++) {
      cmin[comp[c]] = MIN(cmin[comp[c]], c);
      cfirst[comp[c] + 1]++;
      for (uint32_t w = wr_lo[c]; w < wr_lo[c + 1]; w++) {
         const uint32_t net = wr_list[w];
         for (uint32_t r = rd_lo[net]; r < rd_lo[net + 1]; r++) {
            if (comp[rd_cones[r]] != comp[c])
               indeg[comp[rd_cones[r]]]++;
         }
      }
   }
   for (uint32_t k = 0; k < ncomp; k++)
      cfirst[k + 1] += cfirst[k];
   for (uint32_t c = 0; c < ncomb; c++) {
      cyc[c] = cfirst[comp[c] + 1] - cfirst[comp[c]] > 1 ? SVSIM_CYC_SCC : 0;
      for (uint32_t w = wr_lo[c]; w < wr_lo[c + 1]; w++) {
         const uint32_t net = wr_list[w];
         for (uint32_t r = rd_lo[net]; r < rd_lo[net + 1]; r++) {
            if (rd_cones[r] == c)
               cyc[c] |= SVSIM_CYC_SELF;
         }
      }
   }
   {
      uint32_t *fill = xmalloc_array(MAX(ncomp, 1), sizeof(uint32_t));
      memcpy(fill, cfirst, ncomp * sizeof(uint32_t));
      for (uint32_t c = 0; c < ncomb; c++)   // Ascending inside an SCC
         cmem[fill[comp[c]]++] = c;
      free(fill);
   }

   // Binary min-heap of ready SCCs keyed by cmin
   uint32_t *heap = xmalloc_array(MAX(ncomp, 1), sizeof(uint32_t));
   uint32_t nheap = 0;
#define HEAP_LESS(x, y) (cmin[heap[x]] < cmin[heap[y]])
#define HEAP_SWAP(x, y) do { uint32_t t_ = heap[x]; heap[x] = heap[y]; \
      heap[y] = t_; } while (0)
   for (uint32_t k = 0; k < ncomp; k++) {
      if (indeg[k] != 0)
         continue;
      uint32_t i = nheap++;
      heap[i] = k;
      for (; i > 0 && HEAP_LESS(i, (i - 1) / 2); i = (i - 1) / 2)
         HEAP_SWAP(i, (i - 1) / 2);
   }

   // A component taken out of order (the next cone of the instance) is
   // skipped when it comes out of the heap
   uint8_t *done = xcalloc_array(MAX(ncomp, 1), sizeof(uint8_t));
   uint32_t chained = UINT32_MAX;

   while (nheap > 0 || chained != UINT32_MAX) {
      uint32_t k;
      if (chained != UINT32_MAX) {
         k = chained;
         chained = UINT32_MAX;
      }
      else {
         k = heap[0];
         heap[0] = heap[--nheap];
         for (uint32_t i = 0;;) {
            uint32_t m = i;
            const uint32_t l = 2 * i + 1, r = 2 * i + 2;
            if (l < nheap && HEAP_LESS(l, m))
               m = l;
            if (r < nheap && HEAP_LESS(r, m))
               m = r;
            if (m == i)
               break;
            HEAP_SWAP(i, m);
            i = m;
         }
         if (done[k])
            continue;
      }
      done[k] = 1;
      for (uint32_t j = cfirst[k]; j < cfirst[k + 1]; j++) {
         const uint32_t c = cmem[j];
         order[norder++] = c;
         for (uint32_t w = wr_lo[c]; w < wr_lo[c + 1]; w++) {
            const uint32_t net = wr_list[w];
            for (uint32_t r = rd_lo[net]; r < rd_lo[net + 1]; r++) {
               const uint32_t s = comp[rd_cones[r]];
               if (s == k || --indeg[s] != 0)
                  continue;
               uint32_t i = nheap++;
               heap[i] = s;
               for (; i > 0 && HEAP_LESS(i, (i - 1) / 2); i = (i - 1) / 2)
                  HEAP_SWAP(i, (i - 1) / 2);
            }
         }
      }

      // The next cone of the same instance goes next if it is ready, so
      // that consecutive cones of a chunk function form runs
      // (SVSIM_MODE_RUN)
      const uint32_t last = cmem[cfirst[k + 1] - 1];
      if (last + 1 < ncomb && cref[last + 1].inst == cref[last].inst) {
         const uint32_t t = comp[last + 1];
         if (t != k && indeg[t] == 0 && !done[t])
            chained = t;
      }
   }
   free(done);
#undef HEAP_LESS
#undef HEAP_SWAP

   free(heap);
   free(indeg);
   free(cmin);
   free(cfirst);
   free(cmem);
   free(comp);

   assert(norder == ncomb);
   free(index);
   free(low);
   free(on);
   free(stack);
   free(call);
   return order;
}

static inline bool svsim_has_slink_up(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   return mgr->slink_up != NULL
      && mgr->slink_up_lo[g] < mgr->slink_up_lo[g + 1u];
}

// The global nets local net k of an instance names: its own, or for an
// observer every global net on its kernel signal at its offset
static void svsim_name_nets(rt_svsim_mgr_t *mgr, const svsim_inst_t *inst,
                            uint32_t k, u32_list_t *out)
{
   ATRIM(*out, 0);
   if (inst->net_ids[k] != SVSIM_NONE) {
      APUSH(*out, inst->net_ids[k]);
      return;
   }
   else if (inst->sigs == NULL || inst->sigs[k] == NULL)
      return;

   rt_signal_t *sig = container_of(inst->sigs[k], rt_signal_t, shared);
   const int32_t off = inst->sig_offsets != NULL ? inst->sig_offsets[k] : 0;
   for (uint32_t e = (uintptr_t)hash_get(mgr->sig_map, sig); e != 0;
        e = mgr->sig_next[e - 1]) {
      if (mgr->nets[e - 1].sig_off == off)
         APUSH(*out, e - 1);
   }

   const svsim_net_desc_t *nd = &(inst->mod->desc.nets[k]);
   if (out->count > 1 && !(nd->flags & SVSIM_NET_OBS_PORT)) {
      uint32_t sig_w = 0;
      if (sig->shared.flags & (SIG_F_PACKED | SIG_F_PACKED4))
         sig_w = sig->bit_width;
      else if (sig->nexus.size > 0)
         sig_w = sig->shared.size / sig->nexus.size;
      if (sig_w > 0) {
         bool any = false;
         for (unsigned i = 0; i < out->count && !any; i++) {
            const uint32_t og = out->items[i];
            any = (uint64_t)mgr->hot[og].width * mgr->nets[og].nelems == sig_w;
         }
         if (any) {
            unsigned keep = 0;
            for (unsigned i = 0; i < out->count; i++) {
               const uint32_t og = out->items[i];
               if ((uint64_t)mgr->hot[og].width * mgr->nets[og].nelems == sig_w)
                  out->items[keep++] = og;
            }
            ATRIM(*out, keep);
         }
      }
   }
}

static bool svsim_obs_port_bridge(const svsim_inst_t *inst,
                                  const rt_signal_t *sig, int32_t off)
{
   if (inst->sigs == NULL)
      return false;
   const svsim_desc_t *d = &(inst->mod->desc);
   int32_t best_off = -1;
   bool found = false, pub = false;
   for (uint32_t k = 0; k < d->hdr->nnets; k++) {
      const svsim_net_desc_t *nd = &(d->nets[k]);
      if (!(nd->flags & SVSIM_NET_OBS_PORT)
          || inst->sigs[k] != &sig->shared)
         continue;
      const int32_t k_off = inst->sig_offsets != NULL
         ? inst->sig_offsets[k] : 0;
      if (k_off > off)
         continue;
      if (!found || k_off > best_off) {
         found = true;
         best_off = k_off;
         pub = !!(nd->flags & SVSIM_NET_PUB);
      }
      else if (k_off == best_off)
         pub |= !!(nd->flags & SVSIM_NET_PUB);
   }
   return found && !pub;
}

// Reverse slice-link maps built on demand: dn_parent[C] is the unique
// parent feeding C via slink_dn (or SVSIM_NONE), and rev_up[rev_up_lo[P]..+1]
// lists every child C feeding P via slink_up.
static void svsim_build_slink_rev(const rt_svsim_mgr_t *mgr,
                                  uint32_t **dn_parent_out,
                                  uint32_t **rev_up_lo_out,
                                  uint32_t **rev_up_out)
{
   const uint32_t nnets = mgr->nnets;
   uint32_t *dn_parent = NULL;
   if (mgr->slink_dn != NULL) {
      dn_parent = xmalloc_array(MAX(nnets, 1u), sizeof(uint32_t));
      for (uint32_t g = 0; g < nnets; g++)
         dn_parent[g] = SVSIM_NONE;
      for (uint32_t p = 0; p < nnets; p++) {
         for (uint32_t k = mgr->slink_dn_lo[p]; k < mgr->slink_dn_lo[p + 1]; k++)
            dn_parent[mgr->slink_dn[k].target] = p;
      }
   }

   uint32_t *rev_up_lo = NULL, *rev_up = NULL;
   if (mgr->slink_up != NULL) {
      rev_up_lo = xcalloc_array(nnets + 1u, sizeof(uint32_t));
      for (uint32_t c = 0; c < nnets; c++) {
         for (uint32_t k = mgr->slink_up_lo[c]; k < mgr->slink_up_lo[c + 1]; k++)
            rev_up_lo[mgr->slink_up[k].target + 1]++;
      }
      for (uint32_t g = 0; g < nnets; g++)
         rev_up_lo[g + 1] += rev_up_lo[g];
      rev_up = xmalloc_array(MAX(rev_up_lo[nnets], 1u), sizeof(uint32_t));
      uint32_t *fill LOCAL = xmalloc_array(MAX(nnets, 1u), sizeof(uint32_t));
      memcpy(fill, rev_up_lo, nnets * sizeof(uint32_t));
      for (uint32_t c = 0; c < nnets; c++) {
         for (uint32_t k = mgr->slink_up_lo[c]; k < mgr->slink_up_lo[c + 1]; k++)
            rev_up[fill[mgr->slink_up[k].target]++] = c;
      }
   }

   *dn_parent_out = dn_parent;
   *rev_up_lo_out = rev_up_lo;
   *rev_up_out    = rev_up;
}

static bool svsim_is_gen_scope(const rt_scope_t *s)
{
   if (s == NULL || s->kind != SCOPE_INSTANCE || s->where == NULL
       || tree_kind(s->where) != T_BLOCK || tree_decls(s->where) == 0)
      return false;
   tree_t hier = tree_decl(s->where, 0);
   if (tree_kind(hier) != T_HIER || tree_kind(tree_ref(hier)) != T_VERILOG)
      return false;
   vlog_node_t body = tree_vlog(tree_ref(hier));
   return body != NULL && (vlog_flags(body) & VLOG_F_GEN_BODY);
}

// Whether written or slice-assembled net g must be kept current in its
// kernel signal: a kernel process of a body run by svsim reads it
// (SVSIM_NET_PUB), or one of its ports leads to an instance that svsim
// does not run or that does not share the net (the port is not collapsed
// onto the actual, or the instance is not registered).  The descriptors
// list every port and every whole or slice actual of a child port for this
// (svsim-lower.c).
static void svsim_boundary_pub(rt_svsim_mgr_t *mgr)
{
   const unsigned ninst = mgr->insts.count;

   // Nearest instance scope above each instance, as an instance index
   hash_t *scope_inst = hash_new(MAX(16u, ninst * 2));
   bool known = true;
   for (unsigned i = 0; i < ninst; i++) {
      rt_scope_t *s = mgr->insts.items[i].scope;
      if (mgr->insts.items[i].link)
         continue;   // Not a body: x_svsim_link
      else if (s == NULL)
         known = false;
      else if (!svsim_is_gen_scope(s))
         hash_put(scope_inst, s, (void *)(uintptr_t)(i + 1));
   }

   uint32_t *parent = xmalloc_array(MAX(ninst, 1), sizeof(uint32_t));
   for (unsigned i = 0; i < ninst; i++) {
      parent[i] = SVSIM_NONE;
      rt_scope_t *s = mgr->insts.items[i].scope;
      if (s == NULL)
         continue;
      rt_scope_t *p = s->parent;
      while (p != NULL) {
         if (hash_get(scope_inst, p) != NULL)
            break;
         if (p->kind != SCOPE_INSTANCE || svsim_is_gen_scope(p))
            p = p->parent;
         else
            break;
      }
      void *v = p != NULL ? hash_get(scope_inst, p) : NULL;
      if (v != NULL)
         parent[i] = (uintptr_t)v - 1;
   }
   hash_free(scope_inst);

   // Names of each global net (CSR)
   const uint32_t nnets = mgr->nnets;
   uint32_t *lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
   u32_list_t tmp = AINIT;
   for (unsigned i = 0; i < ninst; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      if (inst->link)
         continue;   // Kept current only for the kernel (svsim_attach_kernel)
      for (uint32_t k = 0; k < inst->mod->desc.hdr->nnets; k++) {
         svsim_name_nets(mgr, inst, k, &tmp);
         for (unsigned t = 0; t < tmp.count; t++)
            lo[tmp.items[t] + 1]++;
      }
   }
   for (uint32_t g = 0; g < nnets; g++)
      lo[g + 1] += lo[g];
   typedef struct { uint32_t inst, local; } name_t;
   name_t *names = xmalloc_array(MAX(lo[nnets], 1), sizeof(name_t));
   uint32_t *fill = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   memcpy(fill, lo, nnets * sizeof(uint32_t));
   for (unsigned i = 0; i < ninst; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      if (inst->link)
         continue;
      for (uint32_t k = 0; k < inst->mod->desc.hdr->nnets; k++) {
         svsim_name_nets(mgr, inst, k, &tmp);
         for (unsigned t = 0; t < tmp.count; t++)
            names[fill[tmp.items[t]]++] = (name_t){ i, k };
      }
   }
   free(fill);

   uint32_t *dn_parent = NULL, *rev_up_lo = NULL, *rev_up = NULL;
   if (mgr->slink_dn != NULL || mgr->slink_up != NULL)
      svsim_build_slink_rev(mgr, &dn_parent, &rev_up_lo, &rev_up);
   free(dn_parent);

   uint32_t *vstamp = (mgr->slink_dn != NULL || rev_up_lo != NULL)
      ? xcalloc_array(MAX(nnets, 1u), sizeof(uint32_t)) : NULL;
   uint32_t stamp = 0;
   u32_list_t bfs = AINIT;
   A(name_t) seen_children = AINIT;

   for (uint32_t g = 0; g < nnets; g++) {
      const bool driven = mgr->hot[g].written
         || (mgr->hot[g].slink_in & SVSIM_SLINK_IN_UP);
      if (!driven || (mgr->hot[g].flags & SVSIM_NET_PUB))
         continue;

      bool pub = false;
      for (uint32_t x = lo[g]; x < lo[g + 1] && !pub; x++) {
         const svsim_inst_t *inst = &(mgr->insts.items[names[x].inst]);
         const svsim_net_desc_t *nd = &(inst->mod->desc.nets[names[x].local]);

         if (nd->flags & SVSIM_NET_PUB) {
            pub = true;   // An observer read by a kernel process
            continue;
         }
         else if (!known) {
            pub = !!(nd->flags & SVSIM_NET_OUTPUT);   // Conservative
            continue;
         }

         if (nd->flags & (SVSIM_NET_PORT | SVSIM_NET_OBS_PORT)) {
            const uint32_t p = parent[names[x].inst];
            bool shared = false;
            for (uint32_t y = lo[g]; y < lo[g + 1] && !shared; y++)
               shared = p != SVSIM_NONE && names[y].inst == p;
            if (!shared && p != SVSIM_NONE && mgr->slink_up != NULL
                && mgr->nets[g].sig != NULL) {
               const rt_signal_t *gsig = mgr->nets[g].sig;
               const int32_t goff = mgr->nets[g].sig_off;
               uint32_t cur = g;
               while (!shared && mgr->slink_up_lo[cur] < mgr->slink_up_lo[cur + 1]) {
                  cur = mgr->slink_up[mgr->slink_up_lo[cur]].target;
                  for (uint32_t y = lo[cur]; y < lo[cur + 1] && !shared; y++)
                     shared = names[y].inst == p;
                  uint32_t anc = p;
                  while (!shared && anc != SVSIM_NONE
                         && svsim_obs_port_bridge(&(mgr->insts.items[anc]),
                                                  gsig, goff)) {
                     anc = parent[anc];
                     for (uint32_t y = lo[cur]; y < lo[cur + 1] && !shared; y++)
                        shared = anc != SVSIM_NONE && names[y].inst == anc;
                  }
               }
            }
            // A port of an instance svsim runs below a parent svsim runs
            // that has a kernel signal of its own: the port is not
            // connected, or the parent connects it through an expression,
            // whose kernel process waits on the signal and so makes it
            // observed (svsim_attach_kernel).  A port on a slice of a
            // wider net without an enclosing slink_up parent shares the
            // signal with other nets, but whatever reads that signal
            // outside svsim is seen too: a kernel process of the parent
            // through its observer net (SVSIM_NET_PUB), a process that
            // waits on it or a hierarchical name in svsim_attach_kernel,
            // a net that takes its value from the signal through its
            // input watch below, VPI and waves when they attach
            // (rt_svsim_on_observer_attached).
            pub = !shared && p == SVSIM_NONE;
         }

         if (!pub && nd->nchild > 0) {
            uint32_t start_g = g;
            if ((nd->flags & SVSIM_NET_OBS_PORT) && mgr->slink_up != NULL
                && mgr->nets[g].sig != NULL && svsim_has_slink_up(mgr, g)) {
               uint32_t top = g;
               while (mgr->slink_up_lo[top] < mgr->slink_up_lo[top + 1])
                  top = mgr->slink_up[mgr->slink_up_lo[top]].target;
               const rt_signal_t *gsig = mgr->nets[g].sig;
               const int32_t goff = mgr->nets[g].sig_off;
               uint32_t anc = names[x].inst;
               bool linked_to_anc = false;
               while (anc != SVSIM_NONE
                      && svsim_obs_port_bridge(&(mgr->insts.items[anc]),
                                               gsig, goff)) {
                  anc = parent[anc];
                  for (uint32_t y = lo[top];
                       y < lo[top + 1] && !linked_to_anc; y++)
                     linked_to_anc = anc != SVSIM_NONE && names[y].inst == anc;
                  if (linked_to_anc)
                     break;
               }
               if (linked_to_anc)
                  start_g = top;
            }

            uint32_t nchild = 0;
            ATRIM(bfs, 0);
            ATRIM(seen_children, 0);
            if (vstamp != NULL) {
               if (++stamp == 0) {
                  memset(vstamp, 0, MAX(nnets, 1u) * sizeof(uint32_t));
                  stamp = 1;
               }
               vstamp[start_g] = stamp;
            }
            APUSH(bfs, start_g);

            for (unsigned bi = 0; bi < bfs.count; bi++) {
               const uint32_t cg = bfs.items[bi];
               for (uint32_t y = lo[cg]; y < lo[cg + 1]; y++) {
                  const svsim_inst_t *ci = &(mgr->insts.items[names[y].inst]);
                  const svsim_net_desc_t *cd =
                     &(ci->mod->desc.nets[names[y].local]);
                  if ((cd->flags & (SVSIM_NET_PORT | SVSIM_NET_OBS_PORT))
                      && parent[names[y].inst] == names[x].inst) {
                     bool dup = false;
                     for (unsigned si = 0; si < seen_children.count && !dup; si++)
                        dup = seen_children.items[si].inst == names[y].inst
                           && seen_children.items[si].local == names[y].local;
                     if (!dup) {
                        APUSH(seen_children, names[y]);
                        nchild++;
                     }
                  }
               }
               if (mgr->slink_dn != NULL) {
                  for (uint32_t k = mgr->slink_dn_lo[cg];
                       k < mgr->slink_dn_lo[cg + 1]; k++) {
                     const uint32_t tgt = mgr->slink_dn[k].target;
                     if (vstamp[tgt] != stamp) {
                        vstamp[tgt] = stamp;
                        APUSH(bfs, tgt);
                     }
                  }
               }
               if (rev_up_lo != NULL) {
                  for (uint32_t k = rev_up_lo[cg]; k < rev_up_lo[cg + 1]; k++) {
                     const uint32_t src = rev_up[k];
                     if (vstamp[src] != stamp) {
                        vstamp[src] = stamp;
                        APUSH(bfs, src);
                     }
                  }
               }
            }
            pub = nchild < nd->nchild;
         }
      }

      if (pub)
         mgr->hot[g].flags |= SVSIM_NET_PUB;
   }

   ACLEAR(seen_children);
   ACLEAR(bfs);
   free(vstamp);
   free(rev_up_lo);
   free(rev_up);
   ACLEAR(tmp);
   free(lo);
   free(names);
   free(parent);
}

// Flip-flop state: edge groups, the FF writers of each net and the FF part
// of each net's fan-out (svsim_arm)
static void svsim_build_arming(rt_svsim_mgr_t *mgr, const svsim_cref_t *cref)
{
   const uint32_t ncomb = mgr->ncomb, nff = mgr->ncones - ncomb;
   const uint32_t nnets = mgr->nnets;
   mgr->nff = nff;

   for (uint32_t k = 0; k < nff; k++)
      mgr->ff[k].group[0] = mgr->ff[k].group[1] = SVSIM_NONE;
   uint32_t *ff_gcnt LOCAL = xcalloc_array(MAX(nff, 1u), sizeof(uint32_t));
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      const svsim_egroup_t *eg = &(mgr->groups[i]);
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++)
         ff_gcnt[mgr->ffmem[j] - ncomb]++;
   }
   uint32_t n_extra_ffs = 0, n_extra_ents = 0;
   for (uint32_t k = 0; k < nff; k++) {
      if (ff_gcnt[k] > 2) {
         n_extra_ffs++;
         n_extra_ents += ff_gcnt[k] - 1;
      }
   }
   uint32_t *extra_fill LOCAL = NULL;
   if (n_extra_ffs > 0) {
      mgr->n_ff_extra = n_extra_ffs;
      mgr->ff_extra_lo = xcalloc_array(n_extra_ffs + 1, sizeof(uint32_t));
      mgr->ff_extra_eg = xcalloc_array(n_extra_ents,
                                       sizeof(svsim_ff_extra_eg_t));
      extra_fill = xmalloc_array(n_extra_ffs, sizeof(uint32_t));
      uint32_t ei = 0, off = 0;
      for (uint32_t k = 0; k < nff; k++) {
         if (ff_gcnt[k] > 2) {
            mgr->ff[k].group[1] = SVSIM_EG_EXTRA | ei;
            mgr->ff_extra_lo[ei] = off;
            extra_fill[ei] = off;
            off += ff_gcnt[k] - 1;
            ei++;
         }
      }
      mgr->ff_extra_lo[n_extra_ffs] = off;
   }
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      const svsim_egroup_t *eg = &(mgr->groups[i]);
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         svsim_ffstate_t *fs = &(mgr->ff[mgr->ffmem[j] - ncomb]);
         if (fs->group[0] == SVSIM_NONE)
            fs->group[0] = i;
         else if (fs->group[1] == SVSIM_NONE)
            fs->group[1] = i;
         else {
            assert(fs->group[1] & SVSIM_EG_EXTRA);
            const uint32_t ei = fs->group[1] & ~SVSIM_EG_EXTRA;
            mgr->ff_extra_eg[extra_fill[ei]++].group = i;
         }
      }
   }
   for (uint32_t k = 0; k < nff; k++)
      assert(mgr->ff[k].group[0] != SVSIM_NONE);   // Every FF has a clock

   // Writers of each net (any cone kind), and FF writers as a CSR
   uint32_t *nwr = xcalloc_array(nnets + 1, sizeof(uint32_t));
   mgr->ffw_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
   for (uint32_t c = 0; c < mgr->ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         nwr[g]++;
         if (c >= ncomb)
            mgr->ffw_lo[g + 1]++;
      }
   }
   for (uint32_t g = 0; g < nnets; g++)
      mgr->ffw_lo[g + 1] += mgr->ffw_lo[g];
   mgr->ffw = xmalloc_array(MAX(mgr->ffw_lo[nnets], 1), sizeof(uint32_t));
   uint32_t *fill = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   memcpy(fill, mgr->ffw_lo, nnets * sizeof(uint32_t));

   // Nets that arm each FF cone: its reads, and its writes that another
   // cone writes too (a change by the other writer is undone when this
   // one runs again)
   uint32_t *stamp = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++)
      stamp[g] = SVSIM_NONE;
   uint32_t *ffr_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
   u32_list_t pairs = AINIT;   // (net, ff) pairs
   uint32_t nrep = 0;
   for (uint32_t c = ncomb; c < mgr->ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[cref[c].local]);
      if (cd->report_proc_id != 0)
         nrep++;
   }
   mgr->n_reports = nrep;
   if (nrep > 0) {
      mgr->report_proc_id = xcalloc_array(MAX(nff, 1u), sizeof(uint32_t));
      mgr->report_proc = xcalloc_array(MAX(nff, 1u), sizeof(rt_proc_t *));
   }

   for (uint32_t c = ncomb; c < mgr->ncones; c++) {
      const uint32_t k = c - ncomb;
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      svsim_ffstate_t *fs = &(mgr->ff[k]);

      fs->pinned = !mgr->arm_on || !!(cd->flags & SVSIM_CF_NO_SKIP);
      if (cd->report_proc_id != 0) {
         fs->is_report = 1;
         mgr->report_proc_id[k] = cd->report_proc_id;
      }
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         mgr->ffw[fill[g]++] = k;
      }

      if (!mgr->arm_on)
         continue;

      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
         if (stamp[g] != k) {
            stamp[g] = k;
            APUSH(pairs, g);
            APUSH(pairs, k);
            ffr_lo[g + 1]++;
         }
      }
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         if (nwr[g] > 1 && stamp[g] != k) {
            stamp[g] = k;
            APUSH(pairs, g);
            APUSH(pairs, k);
            ffr_lo[g + 1]++;
         }
      }
   }

   // The fan-out of each net becomes its combinational readers followed
   // by the FF cones it arms
   for (uint32_t g = 0; g < nnets; g++)
      ffr_lo[g + 1] += ffr_lo[g];
   const uint32_t ncombfan = nnets > 0 ? mgr->hot[nnets - 1].fan_hi : 0;
   uint32_t *fan = xmalloc_array(MAX(ncombfan + ffr_lo[nnets], 1),
                                 sizeof(uint32_t));
   uint32_t out = 0;
   for (uint32_t g = 0; g < nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const uint32_t lo = out;
      for (uint32_t i = mgr->nets[g].fan_lo; i < h->fan_hi; i++)
         fan[out++] = mgr->fan[i];
      mgr->nets[g].fan_lo = lo;
      h->fan_hi = out;
      fill[g] = out;
      out += ffr_lo[g + 1] - ffr_lo[g];
      h->ff_hi = out;
   }
   for (unsigned i = 0; i < pairs.count; i += 2)
      fan[fill[pairs.items[i]]++] = pairs.items[i + 1];
   free(mgr->fan);
   mgr->fan = fan;
   mgr->nfan = ncombfan + ffr_lo[nnets];

   ACLEAR(pairs);
   free(ffr_lo);
   free(stamp);
   free(fill);
   free(nwr);
}

// The combinational fan-out of each net as words of the dirty bit set
// (svsim_mark_words), the lowest word first
static void svsim_build_fanw(rt_svsim_mgr_t *mgr)
{
   A(svsim_fanw_t) fw = AINIT;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      h->fw_lo = fw.count;
      uint32_t lo_w = UINT32_MAX;
      for (uint32_t i = mgr->nets[g].fan_lo; i < h->fan_hi; i++) {
         const uint32_t id = mgr->fan[i] & ~SVSIM_FAN_PROC;
         const uint32_t w = id >> 6;
         const uint64_t bit = UINT64_C(1) << (id & 63);
         bool found = false;
         for (unsigned k = fw.count; k > h->fw_lo && !found; k--) {
            if (fw.items[k - 1].w == w) {
               fw.items[k - 1].mask |= bit;
               found = true;
            }
         }
         if (!found) {
            const svsim_fanw_t e = { .mask = bit, .w = w };
            APUSH(fw, e);
            if (w < lo_w) {
               // Keep the lowest word first
               lo_w = w;
               const svsim_fanw_t t = fw.items[h->fw_lo];
               fw.items[h->fw_lo] = fw.items[fw.count - 1];
               fw.items[fw.count - 1] = t;
            }
         }
      }
      h->fw_hi = fw.count;
   }
   mgr->fanw = fw.items;   // Ownership moves
   mgr->nfanw = fw.count;
}

// The unknown words of every 2-state net (net_b): zeros, mapped read-only
// so that a store to them faults
static void svsim_zero_b(rt_svsim_mgr_t *mgr, size_t words)
{
   mgr->zero_bytes = ALIGN_UP(MAX(words, 1) * sizeof(uint64_t),
                              SVSIM_ZERO_ALIGN);
   mgr->zero_b = nvc_memalign(SVSIM_ZERO_ALIGN, mgr->zero_bytes);
   nvc_memprotect(mgr->zero_b, mgr->zero_bytes, MEM_RO);
}

// Marks every net that feeds a flip-flop's sampled inputs, directly or
// through combinational cones (including copies and slice-links): pure
// clock inputs and combinational-only inputs do not carry SVSIM_NET_FF_IN
// and need no deferral.
static void svsim_mark_ff_inputs(rt_svsim_mgr_t *mgr)
{
   if (mgr->nff == 0)
      return;

   uint32_t *dn_parent = NULL, *rev_up_lo = NULL, *rev_up = NULL;
   if (mgr->slink_dn != NULL || mgr->slink_up != NULL)
      svsim_build_slink_rev(mgr, &dn_parent, &rev_up_lo, &rev_up);

   u32_list_t work = AINIT;
   for (uint32_t id = mgr->ncomb; id < mgr->ncones; id++) {
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
         if (!(mgr->hot[g].flags & SVSIM_NET_FF_IN)) {
            mgr->hot[g].flags |= SVSIM_NET_FF_IN;
            APUSH(work, g);
         }
      }
   }

   while (work.count > 0) {
      const uint32_t g = APOP(work);
      for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
         const uint32_t id = mgr->cw[i];
         const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
         const svsim_desc_t *d = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
         for (uint32_t r = 0; r < cd->nreads; r++) {
            const uint32_t rg = inst->net_ids[d->list[cd->reads + r]];
            if (!(mgr->hot[rg].flags & SVSIM_NET_FF_IN)) {
               mgr->hot[rg].flags |= SVSIM_NET_FF_IN;
               APUSH(work, rg);
            }
         }
      }
      if (dn_parent != NULL && (mgr->hot[g].slink_in & SVSIM_SLINK_IN_DN)) {
         const uint32_t pg = dn_parent[g];
         if (pg != SVSIM_NONE && !(mgr->hot[pg].flags & SVSIM_NET_FF_IN)) {
            mgr->hot[pg].flags |= SVSIM_NET_FF_IN;
            APUSH(work, pg);
         }
      }
      if (rev_up_lo != NULL && (mgr->hot[g].slink_in & SVSIM_SLINK_IN_UP)) {
         for (uint32_t k = rev_up_lo[g]; k < rev_up_lo[g + 1]; k++) {
            const uint32_t cg = rev_up[k];
            if (!(mgr->hot[cg].flags & SVSIM_NET_FF_IN)) {
               mgr->hot[cg].flags |= SVSIM_NET_FF_IN;
               APUSH(work, cg);
            }
         }
      }
   }
   ACLEAR(work);
   free(dn_parent);
   free(rev_up_lo);
   free(rev_up);
}

typedef struct {
   uint32_t g;
   uint32_t off;
   uint32_t width;
   uint32_t end;
   int      parent;
   int      up_parent;
   bool     written;
   bool     kdrv;
   bool     blocked;
   bool     can_up;
} slink_cand_t;

typedef struct {
   uint32_t width;
   uint32_t off;
   uint32_t idx;
} slink_ord_t;

static int slink_cand_cmp_pos(const void *pa, const void *pb)
{
   const slink_cand_t *a = pa, *b = pb;
   if (a->off != b->off)
      return a->off < b->off ? -1 : 1;
   if (a->width != b->width)
      return a->width > b->width ? -1 : 1;
   return a->g < b->g ? -1 : (a->g > b->g ? 1 : 0);
}

static int slink_ord_cmp_w(const void *pa, const void *pb)
{
   const slink_ord_t *a = pa, *b = pb;
   if (a->width != b->width)
      return a->width < b->width ? -1 : 1;
   if (a->off != b->off)
      return a->off < b->off ? -1 : 1;
   return a->idx < b->idx ? -1 : (a->idx > b->idx ? 1 : 0);
}

// Bridges scalar sub-slice global nets sharing the same kernel rt_signal_t*
// directly inside svsim (slink_dn: P -> C, slink_up: C -> P), keeping exact
// kernel net resolution wherever two writers or a writer and kernel driver
// overlap.
static void svsim_build_slinks(rt_svsim_mgr_t *mgr)
{
   const uint32_t nnets = mgr->nnets;
   if (nnets < 2 || mgr->sig_map == NULL)
      return;

   typedef struct { uint32_t src, dst, lsb_off, width; } spair_t;
   typedef struct { uint32_t lo, hi; } range_t;

   A(spair_t) dn_pairs = AINIT, up_pairs = AINIT;
   A(slink_cand_t) cands = AINIT;
   A(slink_ord_t) ord = AINIT;
   A(range_t) mems = AINIT, cfl = AINIT;

   for (uint32_t head = 0; head < nnets; head++) {
      rt_signal_t *sig = mgr->nets[head].sig;
      if (sig == NULL
          || (uintptr_t)hash_get(mgr->sig_map, sig) != head + 1u)
         continue;
      if (sig->shared.flags & SIG_F_ISLAND)
         continue;

      const bool packed = !!(sig->shared.flags & SIG_F_PACKED);
      if (sig->n_nexus > 0 && packed) {
         if ((sig->nexus.flags & (NET_F_FORCED | NET_F_INOUT))
             || (sig->resolution != NULL
                 && !(sig->nexus.flags & NET_F_R_IDENT)))
            continue;
      }

      ATRIM(cands, 0);
      ATRIM(mems, 0);
      FOR_SIG_NETS(mgr, sig, g) {
         const svsim_net_t *n = &(mgr->nets[g]);
         const svsim_hotrec_t *h = &(mgr->hot[g]);
         if (n->nelems > 1) {
            if (n->sig_off >= 0 && h->width > 0) {
               const range_t mr = {
                  (uint32_t)n->sig_off,
                  (uint32_t)n->sig_off + h->width * n->nelems,
               };
               APUSH(mems, mr);
            }
            continue;
         }
         if (h->width == 0 || n->sig_off < 0)
            continue;
         const slink_cand_t item = {
            .g         = g,
            .off       = (uint32_t)n->sig_off,
            .width     = h->width,
            .end       = (uint32_t)n->sig_off + h->width,
            .parent    = -1,
            .up_parent = -1,
            .written   = h->written != 0,
            .blocked   = !!(h->flags & SVSIM_NET_FORCED),
         };
         APUSH(cands, item);
      }

      const uint32_t cnt = cands.count;
      if (cnt < 2)
         continue;

      qsort(cands.items, cnt, sizeof(slink_cand_t), slink_cand_cmp_pos);

      ATRIM(cfl, 0);
      for (uint32_t i = 0; i < cnt; i++) {
         slink_cand_t *ci = &(cands.items[i]);
         for (unsigned mi = 0; mi < mems.count; mi++) {
            if (mems.items[mi].lo < ci->end && ci->off < mems.items[mi].hi) {
               ci->blocked = true;
               ci->kdrv = true;
            }
         }
         if (packed && (sig->shared.flags & SIG_F_PACKED_DRIVEN))
            ci->kdrv = true;
         if (sig->n_nexus > 0) {
            if (packed) {
               if (sig->nexus.n_sources > 0)
                  ci->kdrv = true;
            }
            else {
               const rt_nexus_t *nx = &(sig->nexus);
               for (uint32_t ni = 0; ni < sig->n_nexus && nx != NULL;
                    ni++, nx = nx->chain) {
                  const uint32_t nsz = nx->size > 0 ? nx->size : 1u;
                  const uint32_t nlo = (uint32_t)(nx->offset / nsz);
                  const uint32_t nhi = nlo + nx->width;
                  if (nlo < ci->end && ci->off < nhi) {
                     if ((nx->flags & (NET_F_FORCED | NET_F_INOUT))
                         || (sig->resolution != NULL
                             && !(nx->flags & NET_F_R_IDENT)))
                        ci->blocked = true;
                     if (nx->n_sources > 0)
                        ci->kdrv = true;
                  }
               }
            }
         }
         if (ci->blocked || (ci->written && ci->kdrv))
            APUSH(cfl, ((range_t){ ci->off, ci->end }));
      }

      // Two overlapping svsim writers require kernel net resolution
      for (uint32_t i = 0; i < cnt; i++) {
         if (!cands.items[i].written)
            continue;
         for (uint32_t j = i + 1; j < cnt
              && cands.items[j].off < cands.items[i].end; j++) {
            if (!cands.items[j].written)
               continue;
            const uint32_t lo = MAX(cands.items[i].off, cands.items[j].off);
            const uint32_t hi = MIN(cands.items[i].end, cands.items[j].end);
            if (lo < hi)
               APUSH(cfl, ((range_t){ lo, hi }));
         }
      }

      for (unsigned ci = 0; ci < cfl.count; ci++) {
         const range_t r = cfl.items[ci];
         for (uint32_t k = 0; k < cnt && cands.items[k].off < r.hi; k++) {
            if (cands.items[k].end > r.lo)
               cands.items[k].blocked = true;
         }
      }

      // Narrowest enclosing unblocked parent per candidate (always at p < i
      // because cands is sorted by off ASC, width DESC)
      for (uint32_t i = 0; i < cnt; i++) {
         slink_cand_t *ci = &(cands.items[i]);
         ci->can_up = !ci->blocked && ci->written;
         if (ci->blocked)
            continue;
         uint32_t best_w = UINT32_MAX;
         bool best_wr = false;
         for (uint32_t p = i; p-- > 0; ) {
            const slink_cand_t *cp = &(cands.items[p]);
            if (cp->blocked || cp->end < ci->end || cp->width <= ci->width)
               continue;
            if (cp->width < best_w
                || (cp->width == best_w && cp->written && !best_wr)) {
               best_w = cp->width;
               best_wr = cp->written;
               ci->parent = (int)p;
            }
         }
         ci->up_parent = ci->parent;
      }

      ATRIM(ord, 0);
      for (uint32_t i = 0; i < cnt; i++) {
         const slink_ord_t o = { cands.items[i].width, cands.items[i].off, i };
         APUSH(ord, o);
      }
      qsort(ord.items, cnt, sizeof(slink_ord_t), slink_ord_cmp_w);

      // Bottom-up (width ASC): build slink_up for parents 100% covered by
      // disjoint svsim writers with zero kernel drivers; uncovered parents
      // pass their can_up children upward to their enclosing ancestor.
      for (uint32_t oi = 0; oi < cnt; oi++) {
         const uint32_t p = ord.items[oi].idx;
         slink_cand_t *cp = &(cands.items[p]);
         if (cp->written)
            continue;
         if (!cp->blocked && !cp->kdrv) {
            uint32_t cur = cp->off;
            bool ok = true;
            for (uint32_t c = p + 1; c < cnt && cands.items[c].off < cp->end; c++) {
               const slink_cand_t *cc = &(cands.items[c]);
               if (cc->up_parent != (int)p || !cc->can_up)
                  continue;
               if (cc->off != cur) {
                  ok = false;
                  break;
               }
               cur = cc->end;
            }
            if (ok && cur == cp->end) {
               cp->can_up = true;
               mgr->hot[cp->g].slink_in |=
                  SVSIM_SLINK_IN_UP | SVSIM_SLINK_COVERED | SVSIM_SLINK_SVSRC;
               mgr->hot[cp->g].flags |= SVSIM_NET_SLINK;
               for (uint32_t c = p + 1; c < cnt && cands.items[c].off < cp->end; c++) {
                  const slink_cand_t *cc = &(cands.items[c]);
                  if (cc->up_parent != (int)p || !cc->can_up)
                     continue;
                  const uint32_t msb_rel = cc->off - cp->off;
                  const uint32_t lsb_rel = cp->width - (msb_rel + cc->width);
                  const spair_t e = { cc->g, cp->g, lsb_rel, cc->width };
                  APUSH(up_pairs, e);
                  mgr->hot[cc->g].flags |= SVSIM_NET_SLINK;
               }
               continue;
            }
         }
         for (uint32_t c = p + 1; c < cnt && cands.items[c].off < cp->end; c++) {
            if (cands.items[c].up_parent == (int)p)
               cands.items[c].up_parent = cp->up_parent;
         }
      }

      // slink_dn: narrowest parent -> non-driven enclosed child
      for (uint32_t c = 0; c < cnt; c++) {
         const slink_cand_t *cc = &(cands.items[c]);
         if (cc->blocked || cc->written
             || (mgr->hot[cc->g].slink_in & SVSIM_SLINK_IN_UP)
             || cc->parent < 0)
            continue;
         const slink_cand_t *cp = &(cands.items[cc->parent]);
         const uint32_t msb_rel = cc->off - cp->off;
         const uint32_t lsb_rel = cp->width - (msb_rel + cc->width);
         const spair_t e = { cp->g, cc->g, lsb_rel, cc->width };
         APUSH(dn_pairs, e);
         mgr->hot[cc->g].slink_in |= SVSIM_SLINK_IN_DN;
         mgr->hot[cp->g].flags |= SVSIM_NET_SLINK;
         mgr->hot[cc->g].flags |= SVSIM_NET_SLINK;
      }

      // Propagate svsim-source ownership top-down along slink_dn (width DESC)
      for (uint32_t i = 0; i < cnt; i++) {
         if (cands.items[i].written)
            mgr->hot[cands.items[i].g].slink_in |= SVSIM_SLINK_SVSRC;
      }
      for (uint32_t oi = cnt; oi-- > 0; ) {
         const slink_cand_t *cc = &(cands.items[ord.items[oi].idx]);
         if ((mgr->hot[cc->g].slink_in & SVSIM_SLINK_IN_DN) && cc->parent >= 0
             && (mgr->hot[cands.items[cc->parent].g].slink_in
                 & SVSIM_SLINK_SVSRC))
            mgr->hot[cc->g].slink_in |= SVSIM_SLINK_SVSRC;
      }

      // Propagate SVSIM_NET_INPUT bottom-up to non-svsim-driven roots (width ASC)
      for (uint32_t oi = 0; oi < cnt; oi++) {
         const slink_cand_t *cc = &(cands.items[ord.items[oi].idx]);
         if (!(mgr->hot[cc->g].slink_in & SVSIM_SLINK_IN_DN) || cc->parent < 0)
            continue;
         const uint32_t gp = cands.items[cc->parent].g;
         if ((mgr->hot[cc->g].flags & SVSIM_NET_INPUT)
             && !mgr->hot[gp].written
             && !(mgr->hot[gp].slink_in & SVSIM_SLINK_IN_UP))
            mgr->hot[gp].flags |= SVSIM_NET_INPUT;
      }
   }

   ACLEAR(cfl);
   ACLEAR(mems);
   ACLEAR(ord);
   ACLEAR(cands);

   if (dn_pairs.count > 0) {
      mgr->nslink_dn = dn_pairs.count;
      mgr->slink_dn_lo = xcalloc_array(nnets + 1u, sizeof(uint32_t));
      for (unsigned i = 0; i < dn_pairs.count; i++)
         mgr->slink_dn_lo[dn_pairs.items[i].src + 1u]++;
      for (uint32_t g = 0; g < nnets; g++) {
         mgr->slink_dn_lo[g + 1u] += mgr->slink_dn_lo[g];
         if (mgr->slink_dn_lo[g + 1u] > mgr->slink_dn_lo[g])
            mgr->hot[g].slink_out |= SVSIM_SLINK_OUT_DN;
      }
      mgr->slink_dn = xmalloc_array(dn_pairs.count, sizeof(svsim_slink_t));
      uint32_t *fill LOCAL = xmalloc_array(nnets, sizeof(uint32_t));
      memcpy(fill, mgr->slink_dn_lo, nnets * sizeof(uint32_t));
      for (unsigned i = 0; i < dn_pairs.count; i++) {
         const spair_t p = dn_pairs.items[i];
         mgr->slink_dn[fill[p.src]++] = (svsim_slink_t){
            .target   = p.dst,
            .lsb_off  = p.lsb_off,
            .width    = p.width,
            .bit_mask = 0,
         };
      }

      uint32_t npar = 0, total_words = 0, total_prev = 0;
      uint32_t max_nw = 0, max_cnt = 0;
      for (uint32_t g = 0; g < nnets; g++) {
         const uint32_t cnt = mgr->slink_dn_lo[g + 1u] - mgr->slink_dn_lo[g];
         if (cnt > 0) {
            mgr->hot[g].slink_dn_par = npar++;
            const uint32_t nw = mgr->hot[g].nwords;
            total_words += nw;
            total_prev += net_two_state(mgr, g) ? nw : 2u * nw;
            max_nw = MAX(max_nw, nw);
            max_cnt = MAX(max_cnt, cnt);
         }
         else
            mgr->hot[g].slink_dn_par = SVSIM_NONE;
      }

      mgr->nslink_dn_par   = npar;
      mgr->nslink_dn_words = total_words;
      mgr->nslink_dn_prev  = total_prev;
      mgr->slink_dn_par    = xcalloc_array(npar, sizeof(svsim_slink_par_t));
      mgr->slink_dn_words  = xcalloc_array(total_words,
                                           sizeof(svsim_slink_word_t));
      mgr->slink_dn_prev   = xcalloc_array(total_prev, sizeof(uint64_t));

      u32_list_t u1_buf = AINIT;
      uint64_t *seen1 LOCAL = xmalloc_array(MAX(max_nw, 1u), sizeof(uint64_t));
      uint64_t *dup1 LOCAL = xmalloc_array(MAX(max_nw, 1u), sizeof(uint64_t));
      uint32_t *sw_cnt LOCAL = xmalloc_array(MAX(max_nw, 1u), sizeof(uint32_t));
      uint32_t *sw_pos LOCAL = xmalloc_array(MAX(max_nw, 1u), sizeof(uint32_t));
      svsim_slink_t *tmp LOCAL = xmalloc_array(MAX(max_cnt, 1u),
                                               sizeof(svsim_slink_t));

      uint32_t prev_pos = 0, word_pos = 0;
      for (uint32_t g = 0; g < nnets; g++) {
         const uint32_t p = mgr->hot[g].slink_dn_par;
         if (p == SVSIM_NONE)
            continue;
         const uint32_t lo = mgr->slink_dn_lo[g];
         const uint32_t hi = mgr->slink_dn_lo[g + 1u];
         const uint32_t cnt = hi - lo;
         const uint32_t src_nw = mgr->hot[g].nwords;
         const bool src_two = net_two_state(mgr, g);

         svsim_slink_par_t *par = &(mgr->slink_dn_par[p]);
         par->prev_off = prev_pos;
         prev_pos += src_two ? src_nw : 2u * src_nw;
         par->word_off = word_pos;
         word_pos += src_nw;
         par->dn_lo = lo;
         par->primed = 0;

         svsim_slink_word_t *words = mgr->slink_dn_words + par->word_off;
         memset(seen1, 0, src_nw * sizeof(uint64_t));
         memset(dup1, 0, src_nw * sizeof(uint64_t));
         memset(sw_cnt, 0, src_nw * sizeof(uint32_t));

         for (uint32_t i = lo; i < hi; i++) {
            const svsim_slink_t *e = &(mgr->slink_dn[i]);
            if (mgr->hot[e->target].nwords == 1 && e->width == 1) {
               const uint32_t w = e->lsb_off >> 6;
               const uint64_t bit = UINT64_C(1) << (e->lsb_off & 63u);
               assert(w < src_nw);
               if (seen1[w] & bit)
                  dup1[w] |= bit;
               else
                  seen1[w] |= bit;
            }
         }

         for (uint32_t w = 0; w < src_nw; w++)
            words[w].unique1_mask = seen1[w] & ~dup1[w];

         uint32_t u1_total = 0;
         for (uint32_t i = lo; i < hi; i++) {
            const svsim_slink_t *e = &(mgr->slink_dn[i]);
            const uint32_t w0 = e->lsb_off >> 6;
            const uint32_t sh = e->lsb_off & 63u;
            if (mgr->hot[e->target].nwords == 1 && sh + e->width <= 64u) {
               assert(w0 < src_nw);
               if (e->width == 1
                   && (words[w0].unique1_mask & (UINT64_C(1) << sh)))
                  u1_total++;
               else
                  sw_cnt[w0]++;
            }
         }

         uint32_t pos = lo + u1_total;
         for (uint32_t w = 0; w < src_nw; w++) {
            words[w].sw_lo = pos;
            sw_pos[w] = pos;
            pos += sw_cnt[w];
            words[w].sw_hi = pos;
            const uint64_t m = words[w].unique1_mask;
            if (m == 0) {
               words[w].u1_kind = SVSIM_U1_NONE;
               words[w].u1_off = 0;
            }
            else {
               const unsigned pc = (unsigned)__builtin_popcountll(m);
               words[w].u1_off = u1_buf.count;
               if (pc >= 4) {
                  words[w].u1_kind = SVSIM_U1_DIRECT;
                  ARESERVE(u1_buf, u1_buf.count + 64u);
                  for (unsigned b = 0; b < 64u; b++)
                     u1_buf.items[u1_buf.count + b] = SVSIM_NONE;
                  u1_buf.count += 64u;
               }
               else {
                  words[w].u1_kind = SVSIM_U1_COMPACT;
                  ARESERVE(u1_buf, u1_buf.count + pc);
                  for (unsigned b = 0; b < pc; b++)
                     u1_buf.items[u1_buf.count + b] = SVSIM_NONE;
                  u1_buf.count += pc;
               }
            }
         }
         par->cross_lo = pos;
         par->cross_hi = hi;
         assert(pos <= hi);

         memcpy(tmp, mgr->slink_dn + lo, cnt * sizeof(svsim_slink_t));
         uint32_t u1_pos = lo, cross_pos = pos;
         for (uint32_t k = 0; k < cnt; k++) {
            svsim_slink_t e = tmp[k];
            const uint32_t w0 = e.lsb_off >> 6;
            const uint32_t sh = e.lsb_off & 63u;
            if (mgr->hot[e.target].nwords == 1 && sh + e.width <= 64u) {
               e.bit_mask = top_mask(e.width) << sh;
               if (e.width == 1 && (words[w0].unique1_mask & e.bit_mask)) {
                  mgr->slink_dn[u1_pos++] = e;
                  const uint32_t idx = words[w0].u1_kind == SVSIM_U1_DIRECT
                     ? sh
                     : (uint32_t)__builtin_popcountll(
                          words[w0].unique1_mask & ((UINT64_C(1) << sh) - 1u));
                  u1_buf.items[words[w0].u1_off + idx] = e.target;
               }
               else
                  mgr->slink_dn[sw_pos[w0]++] = e;
            }
            else {
               e.bit_mask = 0;
               mgr->slink_dn[cross_pos++] = e;
            }
         }
         assert(u1_pos == lo + u1_total);
         assert(cross_pos == hi);
      }

      assert(prev_pos == total_prev);
      assert(word_pos == total_words);
      if (u1_buf.count > 0) {
         mgr->nslink_dn_u1 = u1_buf.count;
         mgr->slink_dn_u1 = u1_buf.items;   // Ownership moves
      }
      else
         ACLEAR(u1_buf);
   }

   if (up_pairs.count > 0) {
      mgr->nslink_up = up_pairs.count;
      mgr->slink_up_lo = xcalloc_array(nnets + 1u, sizeof(uint32_t));
      for (unsigned i = 0; i < up_pairs.count; i++)
         mgr->slink_up_lo[up_pairs.items[i].src + 1u]++;
      for (uint32_t g = 0; g < nnets; g++) {
         mgr->slink_up_lo[g + 1u] += mgr->slink_up_lo[g];
         if (mgr->slink_up_lo[g + 1u] > mgr->slink_up_lo[g])
            mgr->hot[g].slink_out |= SVSIM_SLINK_OUT_UP;
      }
      mgr->slink_up = xmalloc_array(up_pairs.count, sizeof(svsim_slink_t));
      uint32_t *fill LOCAL = xmalloc_array(nnets, sizeof(uint32_t));
      memcpy(fill, mgr->slink_up_lo, nnets * sizeof(uint32_t));
      for (unsigned i = 0; i < up_pairs.count; i++) {
         const spair_t p = up_pairs.items[i];
         mgr->slink_up[fill[p.src]++] = (svsim_slink_t){
            .target  = p.dst,
            .lsb_off = p.lsb_off,
            .width   = p.width,
         };
      }
   }

   ACLEAR(dn_pairs);
   ACLEAR(up_pairs);
}

// Augmented per-net reader cones for levelization, adding transitive slink
// paths whose [sig_off, sig_off + width) intervals actually overlap the source
// net so disjoint sub-slices sharing a parent bus do not create false cycles.
static void svsim_build_aug_readers(const rt_svsim_mgr_t *mgr, uint32_t ncomb,
                                    const uint32_t *rd_lo,
                                    const uint32_t *rd_cones,
                                    uint32_t **aug_lo_out,
                                    uint32_t **aug_cones_out)
{
   const uint32_t nnets = mgr->nnets;
   uint32_t *aug_lo = xcalloc_array(nnets + 1u, sizeof(uint32_t));
   u32_list_t out = AINIT, q = AINIT;
   uint32_t *nstamp LOCAL = xmalloc_array(MAX(nnets, 1u), sizeof(uint32_t));
   uint32_t *cstamp LOCAL = xmalloc_array(MAX(ncomb, 1u), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++)
      nstamp[g] = UINT32_MAX;
   for (uint32_t c = 0; c < ncomb; c++)
      cstamp[c] = UINT32_MAX;

   for (uint32_t g = 0; g < nnets; g++) {
      aug_lo[g] = out.count;
      if (!(mgr->hot[g].flags & SVSIM_NET_SLINK)) {
         for (uint32_t k = rd_lo[g]; k < rd_lo[g + 1u]; k++)
            APUSH(out, rd_cones[k]);
         continue;
      }

      const int32_t g_lo = mgr->nets[g].sig_off;
      const int32_t g_hi = g_lo + (int32_t)mgr->hot[g].width;
      ATRIM(q, 0);
      nstamp[g] = g;
      APUSH(q, g);

      for (unsigned qi = 0; qi < q.count; qi++) {
         const uint32_t u = q.items[qi];
         for (uint32_t k = rd_lo[u]; k < rd_lo[u + 1u]; k++) {
            const uint32_t c = rd_cones[k];
            if (cstamp[c] != g) {
               cstamp[c] = g;
               APUSH(out, c);
            }
         }
         if (mgr->slink_up != NULL) {
            for (uint32_t k = mgr->slink_up_lo[u];
                 k < mgr->slink_up_lo[u + 1u]; k++) {
               const uint32_t t = mgr->slink_up[k].target;
               const int32_t t_lo = mgr->nets[t].sig_off;
               const int32_t t_hi = t_lo + (int32_t)mgr->hot[t].width;
               if (nstamp[t] != g && t_lo < g_hi && g_lo < t_hi) {
                  nstamp[t] = g;
                  APUSH(q, t);
               }
            }
         }
         if (mgr->slink_dn != NULL) {
            for (uint32_t k = mgr->slink_dn_lo[u];
                 k < mgr->slink_dn_lo[u + 1u]; k++) {
               const uint32_t t = mgr->slink_dn[k].target;
               const int32_t t_lo = mgr->nets[t].sig_off;
               const int32_t t_hi = t_lo + (int32_t)mgr->hot[t].width;
               if (nstamp[t] != g && t_lo < g_hi && g_lo < t_hi) {
                  nstamp[t] = g;
                  APUSH(q, t);
               }
            }
         }
      }
   }
   aug_lo[nnets] = out.count;

   ACLEAR(q);
   *aug_lo_out = aug_lo;
   *aug_cones_out = out.items;   // Ownership moves
}

// Nets hidden by the elaboration-time access plan (SVSIM_NET_HIDDEN) have no
// kernel signal in the persisted MIR.  When a run asks to observe them with
// --wave, materialise their kernel signals in their owning scopes before net
// unification so they behave identically to non-hidden signals.
static void svsim_unhide_visible(rt_svsim_mgr_t *mgr)
{
   if (!access_has_wave_specs())
      return;

   svsim_plan_t *plan = svsim_plan_current();

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      if (inst->scope == NULL || inst->scope->where == NULL)
         continue;

      bool any_hidden = false;
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         if ((d->nets[k].flags & SVSIM_NET_HIDDEN)
             && (inst->sigs == NULL || inst->sigs[k] == NULL)) {
            any_hidden = true;
            break;
         }
      }
      if (!any_hidden)
         continue;

      tree_t block = inst->scope->where;
      if (tree_kind(block) != T_BLOCK || tree_decls(block) == 0)
         continue;
      tree_t hier = tree_decl(block, 0);
      if (tree_kind(hier) != T_HIER || tree_kind(tree_ref(hier)) != T_VERILOG)
         continue;
      vlog_node_t body = tree_vlog(tree_ref(hier));
      const uint32_t ndecls = (uint32_t)vlog_decls(body);

      hash_t *wraps = NULL;

      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         if (!(nd->flags & SVSIM_NET_HIDDEN)
             || (inst->sigs != NULL && inst->sigs[k] != NULL))
            continue;
         if (nd->decl == SVSIM_NONE || nd->decl >= ndecls)
            continue;

         vlog_node_t decl = vlog_decl(body, nd->decl);
         if (plan != NULL
             && svsim_plan_level(plan, block, decl, NULL) == ACCESS_NONE)
            continue;

         if (wraps == NULL) {
            const int bdecls = tree_decls(block);
            wraps = hash_new(MAX(bdecls * 2, 16));
            for (int j = 0; j < bdecls; j++) {
               tree_t td = tree_decl(block, j);
               if (tree_kind(td) == T_VERILOG)
                  hash_put(wraps, tree_vlog(td), td);
            }
         }

         tree_t wrap = hash_get(wraps, decl);
         if (wrap == NULL)
            continue;

         const int64_t count = (int64_t)nd->width * MAX(nd->nelems, 1u);
         jit_scalar_t val = { .integer = LOGIC_X };
         sig_flags_t sflags = SIG_F_INIT_EVENT;
         if (nd->flags & SVSIM_NET_ZINIT) {
            const bool trireg = vlog_kind(decl) == V_NET_DECL
               && vlog_subkind(decl) == V_NET_TRIREG;
            val.integer = trireg
               ? LOGIC_X | MAKE_STRENGTH(V_STRENGTH_MEDIUM, V_STRENGTH_MEDIUM)
               : LOGIC_Z;
            sflags |= NET_F_R_IDENT;
         }
         else if (nd->flags & SVSIM_NET_TWO_STATE) {
            val.integer = LOGIC_0;
            sflags |= SIG_F_TWO_STATE;
         }

         sig_shared_t *ss = model_init_signal_in_scope(
            mgr->model, inst->scope, count, 1, val, true, sflags, wrap);

         if (inst->sigs == NULL)
            inst->sigs = xcalloc_array(MAX(d->hdr->nnets, 1u),
                                       sizeof(sig_shared_t *));
         inst->sigs[k] = ss;
      }

      if (wraps != NULL)
         hash_free(wraps);
   }
}

static void svsim_finish(rt_svsim_mgr_t *mgr)
{
   assert(!mgr->finished);
   mgr->finished = true;

   svsim_unhide_visible(mgr);

   const uint32_t block_words = svsim_unify_nets(mgr);
   const uint32_t nnets = mgr->nnets;

   // Cones: count and collect before state allocation so SVSIM_NET_FFW is
   // known when laying out PackedMem buffers
   uint32_t ncones = 0, nshadow = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      ncones += mgr->insts.items[i].mod->desc.hdr->ncones;
      nshadow += 2 * mgr->insts.items[i].mod->desc.hdr->shadow_words;
   }
   mgr->shadow_words = nshadow;
   mgr->shadow = xcalloc_array(MAX(nshadow, 1), sizeof(uint64_t));

   svsim_cref_t *cref = xmalloc_array(MAX(ncones, 1), sizeof(svsim_cref_t));
   uint32_t ncomb = 0, nff = 0;
   for (int pass = 0; pass < 2; pass++) {
      for (unsigned i = 0; i < mgr->insts.count; i++) {
         const svsim_desc_t *d = &(mgr->insts.items[i].mod->desc);
         for (uint32_t c = 0; c < d->hdr->ncones; c++) {
            const bool is_ff = d->cones[c].kind == SVSIM_CONE_FF;
            if (is_ff != (pass == 1))
               continue;
            cref[pass == 0 ? ncomb++ : ncomb + nff++] =
               (svsim_cref_t){ i, c };
         }
      }
   }
   assert(ncomb + nff == ncones);

   // FF writes count as written nets and reserve A'/B' storage
   for (uint32_t c = ncomb; c < ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         mgr->hot[g].written = 1;
         if (w + cd->ndly < cd->nwrites)
            mgr->hot[g].flags |= SVSIM_NET_FFW;
      }
   }

   // Scalar state arena: A, [B], [FFW A'], [FFW B']; 4-state nets start
   // as x, 2-state nets as 0 (rt_svsim_reset copies kernel values over them).
   // Combinational-only scalar nets allocate no A'/B' storage.
   // Unpacked memories (nelems > 1) live in mgr->mem_arena as PackedMem
   // buffers, keeping B/B' absent when 2-state and A'/B' absent unless FFW.
   size_t zero_words = 0;
   mgr->b_planes = false;
   for (uint32_t g = 0; g < nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      if (n->nelems > 1)
         continue;
      if (net_two_state(mgr, g))
         zero_words = MAX(zero_words, (size_t)mgr->hot[g].nwords);
      else
         mgr->b_planes = true;
   }
   svsim_zero_b(mgr, zero_words);

   uint32_t ff_w = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      inst->next_off = ff_w;
      ff_w += d->hdr->ff_words;
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         if ((nd->flags & (SVSIM_NET_PORT | SVSIM_NET_MEM))
             || !(nd->flags & SVSIM_NET_FFW))
            continue;
         const uint32_t g = inst->net_ids[k];
         assert(g != SVSIM_NONE && mgr->nets[g].nelems == 1);
         assert(mgr->hot[g].next_off == UINT32_MAX);
         mgr->hot[g].next_off = inst->next_off + nd->offset;
      }
   }
   for (uint32_t g = 0; g < nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if (mgr->nets[g].nelems == 1 && (h->flags & SVSIM_NET_FFW)
          && h->next_off == UINT32_MAX) {
         h->next_off = ff_w;
         ff_w += h->nwords;
      }
   }

   mgr->arena_words = block_words;
   mgr->ff_words    = ff_w;
   mgr->next_words  = (mgr->b_planes ? 2 : 1) * (size_t)block_words;
   const size_t total_scalar_words =
      mgr->next_words + (mgr->b_planes ? 2 : 1) * (size_t)ff_w;
   mgr->arena = svsim_alloc_arena(MAX(total_scalar_words, 1) * sizeof(uint64_t),
                                  SVSIM_ARENA_HP_MIN, &mgr->arena_mmap_bytes);

   mgr->mems = xcalloc_array(MAX(mgr->nmems, 1), sizeof(svsim_mem_t));
   size_t mem_bytes = 0;
   for (uint32_t g = 0; g < nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (n->nelems <= 1)
         continue;
      const uint32_t id = h->a_off;
      assert(id < mgr->nmems);
      const uint32_t esz = svsim_packed_esz(h->width, h->nwords);
      const size_t plane = ALIGN_UP((size_t)n->nelems * esz, 8);
      const size_t nplanes = (net_two_state(mgr, g) ? 1u : 2u)
         * ((h->flags & SVSIM_NET_FFW) ? 2u : 1u);
      mgr->mems[id] = (svsim_mem_t){
         .off         = mem_bytes,
         .plane_bytes = plane,
         .esz         = esz,
      };
      mem_bytes += nplanes * plane;
   }
   mgr->mem_bytes = mem_bytes;
   mgr->mem_arena = svsim_alloc_arena(mem_bytes, SVSIM_MEM_HP_MIN,
                                      &mgr->mem_mmap_bytes);

   // Writes of combinational cones (CSR) and readers of each net
   uint32_t *wr_lo = xcalloc_array(ncomb + 1, sizeof(uint32_t));
   uint32_t *rd_cnt = xcalloc_array(nnets + 1, sizeof(uint32_t));
   for (uint32_t c = 0; c < ncomb; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[cref[c].local]);
      wr_lo[c + 1] = wr_lo[c] + cd->nwrites;
      for (uint32_t r = 0; r < cd->nreads; r++)
         rd_cnt[inst->net_ids[inst->mod->desc.list[cd->reads + r]] + 1]++;
   }
   uint32_t *wr_list = xmalloc_array(MAX(wr_lo[ncomb], 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++)
      rd_cnt[g + 1] += rd_cnt[g];
   uint32_t *rd_lo = rd_cnt;
   uint32_t *rd_cones = xmalloc_array(MAX(rd_lo[nnets], 1), sizeof(uint32_t));
   uint32_t *rd_fill = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   memcpy(rd_fill, rd_lo, nnets * sizeof(uint32_t));

   for (uint32_t c = 0; c < ncomb; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         wr_list[wr_lo[c] + w] = g;
         mgr->hot[g].written = 1;
      }
      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
         // A net read twice by a cone is one fan-out entry
         bool dup = false;
         for (uint32_t k = rd_lo[g]; k < rd_fill[g]; k++)
            dup |= (rd_cones[k] == c);
         if (!dup)
            rd_cones[rd_fill[g]++] = c;
      }
   }

   // Compact the reader lists (duplicates removed above)
   {
      uint32_t out = 0;
      for (uint32_t g = 0; g < nnets; g++) {
         const uint32_t lo = rd_lo[g], hi = rd_fill[g];
         rd_lo[g] = out;
         for (uint32_t k = lo; k < hi; k++)
            rd_cones[out++] = rd_cones[k];
      }
      rd_lo[nnets] = out;
   }

   svsim_build_slinks(mgr);

   uint32_t *aug_rd_lo = NULL, *aug_rd_cones = NULL;
   if (mgr->slink_dn != NULL || mgr->slink_up != NULL)
      svsim_build_aug_readers(mgr, ncomb, rd_lo, rd_cones,
                              &aug_rd_lo, &aug_rd_cones);

   uint8_t *cyc LOCAL = xcalloc_array(MAX(ncomb, 1), sizeof(uint8_t));
   uint32_t *order = svsim_levelize(
      mgr, cref, ncomb, wr_lo, wr_list,
      aug_rd_lo != NULL ? aug_rd_lo : rd_lo,
      aug_rd_cones != NULL ? aug_rd_cones : rd_cones, cyc);
   free(aug_rd_lo);
   free(aug_rd_cones);
   uint32_t *rank = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
   for (uint32_t i = 0; i < ncomb; i++)
      rank[order[i]] = i;

   // Dispatch table in level order, FF cones after the combinational ones
   mgr->ncones    = ncones;
   mgr->ncomb     = ncomb;
   mgr->disp      = xcalloc_array(MAX(ncones, 1), sizeof(svsim_disp_t));
   mgr->cone_stmt = xcalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   mgr->cone_name = xcalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   mgr->cone_inst = xcalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   mgr->cone_local = xcalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   mgr->cone_cyc  = xcalloc_array(MAX(ncones, 1), sizeof(uint8_t));
   mgr->ff        = xcalloc_array(MAX(nff, 1), sizeof(svsim_ffstate_t));
   mgr->ff_armed  = xcalloc_array(MAX(nff, 1), sizeof(uint8_t));

   uint32_t shadow_off = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      svsim_inst_ctx_t *ctx = inst->ctx;
      const svsim_desc_t *d = &(inst->mod->desc);
      ctx->a_base      = mgr->arena + inst->block_off;
      // Generated code forms no B address for a 2-state net; without B
      // planes the distance gives an address that faults if one were
      ctx->plane_delta = mgr->b_planes
         ? (intptr_t)block_words * sizeof(uint64_t) : SVSIM_NO_PLANE;
      ctx->next_delta  = d->hdr->ff_words > 0
         ? ((intptr_t)mgr->next_words + (intptr_t)inst->next_off
            - (intptr_t)inst->block_off) * (intptr_t)sizeof(uint64_t)
         : SVSIM_NO_PLANE;
      ctx->ff_plane_delta = mgr->b_planes
         ? (intptr_t)mgr->ff_words * (intptr_t)sizeof(uint64_t)
         : SVSIM_NO_PLANE;
      ctx->shadow      = mgr->shadow + shadow_off;
      ctx->net_base    = i;
      ctx->mark_all    = !mgr->unmarked;
      ctx->mgr         = mgr;
      ctx->net_ids     = inst->net_ids;
      shadow_off += 2 * d->hdr->shadow_words;

      ctx->mems = d->hdr->nmems > 0
         ? xcalloc_array(d->hdr->nmems, sizeof(svsim_mem_slot_t)) : NULL;
      intptr_t *slot_off = inst->own_ctx
         ? (intptr_t *)((char *)ctx + SVSIM_CTX_SLOT_OFF) : NULL;
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const svsim_net_desc_t *nd = &(d->nets[k]);
         if (nd->flags & SVSIM_NET_MEM) {
            const uint32_t g = inst->net_ids[k];
            const svsim_mem_t *mm = net_mem(mgr, g);
            const bool two = net_two_state(mgr, g);
            const bool ffw = !!(mgr->hot[g].flags & SVSIM_NET_FFW);
            assert(ctx->mems != NULL && nd->offset < d->hdr->nmems);
            ctx->mems[nd->offset] = (svsim_mem_slot_t){
               .base     = mgr->mem_arena + mm->off,
               .b_off    = two ? -1 : (intptr_t)mm->plane_bytes,
               .next_off = ffw
                  ? (intptr_t)((two ? 1u : 2u) * mm->plane_bytes) : 0,
            };
         }
         else if (nd->flags & SVSIM_NET_PORT) {
            assert(ctx->slots != NULL);
            const uint32_t g = inst->net_ids[k];
            uint64_t *a = mgr->arena + mgr->hot[g].a_off;
            ctx->slots[nd->offset] = a;
            if (slot_off != NULL) {
               slot_off[nd->offset] =
                  (char *)a - (char *)ctx->a_base;
               slot_off[d->hdr->nports + nd->offset] =
                  (mgr->hot[g].flags & SVSIM_NET_FFW)
                  ? (char *)net_next_a(mgr, g) - (char *)ctx->a_base
                  : SVSIM_NO_PLANE;
            }
         }
      }
   }

   for (uint32_t c = 0; c < ncones; c++) {
      const uint32_t id = c < ncomb ? rank[c] : c;
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[cref[c].local]);
      svsim_disp_t *e = &(mgr->disp[id]);
      if (cd->sequdp != SVSIM_NONE) {
         e->fn  = NULL;
         e->aux = NULL;
      }
      else {
         e->fn  = inst->mod->chunk_fn[cd->chunk];
         e->aux = inst->mod->chunk_aux[cd->chunk];
         if (e->fn == NULL)
            fatal_trace("svsim chunk %u of %s has no function", cd->chunk,
                        svsim_desc_str(&(inst->mod->desc),
                                       inst->mod->desc.hdr->name));
      }
      e->ctx   = inst->ctx;
      e->local = cd->local;
      e->kind  = cd->kind;
      e->flags = cd->flags;
      mgr->cone_stmt[id] = cd->stmt;
      mgr->cone_name[id] = cd->name;
      mgr->cone_inst[id] = cref[c].inst;
      mgr->cone_local[id] = cref[c].local;
      mgr->cone_cyc[id] = c < ncomb && cyc[c];
   }

   // Runs (SVSIM_MODE_RUN): consecutive case labels of one chunk function
   // of one instance at consecutive places in the level order.  A cone of
   // a run must not wake a cone at or before itself (none is on a cycle)
   // nor need the checks of svsim_settle_l0 after it ran (always_comb
   // blocks that read their own writes, always @(...) blocks)
   uint8_t *in_run LOCAL = xcalloc_array(MAX(ncomb, 1), sizeof(uint8_t));
   for (uint32_t c = 0; c < ncomb; c++) {
      const svsim_disp_t *e = &(mgr->disp[rank[c]]);
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_cone_desc_t *cd = &(inst->mod->desc.cones[cref[c].local]);
      in_run[rank[c]] = mgr->runs && !cyc[c] && e->fn == svsim_jit_chunk
         && !(e->flags & (SVSIM_CF_SELF_READ | SVSIM_CF_ARM_WAIT))
         && !((e->flags & SVSIM_CF_FAST) && mgr->fast2s)
         && cd->sens == SVSIM_NONE;   // Runs only on an event
   }
   for (uint32_t id = ncomb; id-- > 0; ) {
      svsim_disp_t *e = &(mgr->disp[id]);
      const svsim_disp_t *n = &(mgr->disp[id + 1]);
      if (in_run[id] && id + 1 < ncomb && in_run[id + 1]
          && n->ctx == e->ctx && n->aux == e->aux
          && n->local == e->local + 1 && n->run_n < SVSIM_RUN_MAX)
         e->run_n = n->run_n + 1;
      else
         e->run_n = 1;
   }

   mgr->net_writer = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++)
      mgr->net_writer[g] = SVSIM_NONE;
   for (uint32_t c = 0; c < ncomb; c++) {
      for (uint32_t w = wr_lo[c]; w < wr_lo[c + 1]; w++)
         mgr->net_writer[wr_list[w]] = rank[c];
   }

   mgr->cw_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
   for (uint32_t w = 0; w < wr_lo[ncomb]; w++)
      mgr->cw_lo[wr_list[w] + 1]++;
   for (uint32_t g = 0; g < nnets; g++)
      mgr->cw_lo[g + 1] += mgr->cw_lo[g];
   mgr->cw = xmalloc_array(MAX(wr_lo[ncomb], 1), sizeof(uint32_t));
   {
      uint32_t *fill LOCAL = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
      memcpy(fill, mgr->cw_lo, nnets * sizeof(uint32_t));
      for (uint32_t c = 0; c < ncomb; c++) {
         for (uint32_t w = wr_lo[c]; w < wr_lo[c + 1]; w++)
            mgr->cw[fill[wr_list[w]]++] = rank[c];
      }
   }

   // Nets with an event when the simulation starts: those a continuous
   // assignment drives (as x_put_driver records it), those an always_comb
   // block drives, which runs once at time zero after the other processes
   // have started (IEEE 1800-2017 9.2.2.2), and kernel nets that have
   // one; not a variable another process writes at time zero, nor one a
   // flip-flop writes, which keeps its initial value until the flip-flop
   // first assigns it (also an output port collapsed with the net it
   // drives)
   for (uint32_t g = 0; g < nnets; g++) {
      if (mgr->hot[g].slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP))
         continue;
      const uint32_t w = mgr->net_writer[g];
      const rt_signal_t *sig = mgr->nets[g].sig;
      if (w != SVSIM_NONE ? (svsim_cone_latency(mgr->disp[w].kind) == 0
                             || (mgr->disp[w].kind == SVSIM_CONE_COMB
                                 && (mgr->disp[w].flags & SVSIM_CF_RESET_RUN)))
          : (sig != NULL && (sig->shared.flags & SIG_F_INIT_EVENT)
             && !(mgr->hot[g].flags & SVSIM_NET_FFW)))
         mgr->hot[g].flags |= SVSIM_NET_INITEV;
   }
   for (uint32_t c = ncomb; c < ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      if (cd->sequdp == SVSIM_NONE)
         continue;
      const svsim_sequdp_desc_t *sd = &(d->sequdps[cd->sequdp]);
      if (sd->has_init && sd->init_val != SVSIM_SEQ_VAL_X) {
         const uint32_t og = inst->net_ids[d->list[cd->writes]];
         mgr->hot[og].flags |= SVSIM_NET_INITEV;
      }
   }
   if (mgr->slink_up != NULL) {
      bool again = true;
      while (again) {
         again = false;
         for (uint32_t g = 0; g < nnets; g++) {
            const bool g_init = !!(mgr->hot[g].flags & SVSIM_NET_INITEV);
            const bool g_glitch = !!(mgr->hot[g].flags & SVSIM_NET_GLITCH);
            if (!g_init && !g_glitch)
               continue;
            for (uint32_t k = mgr->slink_up_lo[g];
                 k < mgr->slink_up_lo[g + 1u]; k++) {
               const uint32_t dst = mgr->slink_up[k].target;
               if (g_init && !(mgr->hot[dst].flags & SVSIM_NET_INITEV)) {
                  mgr->hot[dst].flags |= SVSIM_NET_INITEV;
                  again = true;
               }
               if (g_glitch && !(mgr->hot[dst].flags & SVSIM_NET_GLITCH)) {
                  mgr->hot[dst].flags |= SVSIM_NET_GLITCH;
                  again = true;
               }
            }
         }
      }
   }
   if (mgr->slink_dn != NULL) {
      bool again = true;
      while (again) {
         again = false;
         for (uint32_t g = 0; g < nnets; g++) {
            if (!(mgr->hot[g].flags & SVSIM_NET_INITEV))
               continue;
            if (mgr->net_writer[g] == SVSIM_NONE
                && !(mgr->hot[g].slink_in & SVSIM_SLINK_IN_UP)
                && (mgr->hot[g].flags & SVSIM_NET_FFW))
               continue;
            const bool parent_up =
               !!(mgr->hot[g].slink_in & SVSIM_SLINK_IN_UP);
            for (uint32_t k = mgr->slink_dn_lo[g];
                 k < mgr->slink_dn_lo[g + 1u]; k++) {
               const uint32_t dst = mgr->slink_dn[k].target;
               if (mgr->hot[dst].flags & SVSIM_NET_INITEV)
                  continue;
               bool take = true;
               if (parent_up && mgr->nets[dst].sig != NULL) {
                  take = false;
                  const int32_t d_lo = mgr->nets[dst].sig_off;
                  const int32_t d_hi = d_lo + (int32_t)mgr->hot[dst].width;
                  FOR_SIG_NETS(mgr, mgr->nets[dst].sig, o) {
                     const svsim_net_t *on = &(mgr->nets[o]);
                     const svsim_hotrec_t *oh = &(mgr->hot[o]);
                     if (!oh->written || on->nelems != 1
                         || !(oh->flags & SVSIM_NET_SLINK)
                         || !(oh->flags & SVSIM_NET_INITEV))
                        continue;
                     if (mgr->net_writer[o] == SVSIM_NONE
                         && (oh->flags & SVSIM_NET_FFW))
                        continue;
                     const int32_t o_lo = on->sig_off;
                     const int32_t o_hi = o_lo + (int32_t)oh->width;
                     if (o_lo < d_hi && d_lo < o_hi) {
                        take = true;
                        break;
                     }
                  }
               }
               if (take) {
                  mgr->hot[dst].flags |= SVSIM_NET_INITEV;
                  again = true;
               }
            }
         }
      }
   }

   // Nets an always_comb cone reads and writes (svsim_self_same), or
   // every net a combinational process on a cycle through other cones
   // writes (svsim_call_held)
   mgr->self_lo = xcalloc_array(ncomb + 1, sizeof(uint32_t));
   {
      u32_list_t self = AINIT;
      uint32_t *by_id = xmalloc_array(MAX(ncomb, 1), sizeof(uint32_t));
      for (uint32_t c = 0; c < ncomb; c++)
         by_id[rank[c]] = c;
      for (uint32_t id = 0; id < ncomb; id++) {
         mgr->self_lo[id] = self.count;
         svsim_disp_t *e = &(mgr->disp[id]);
         if (e->kind != SVSIM_CONE_COMB)
            continue;
         const uint32_t c = by_id[id];
         const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
         const svsim_desc_t *d = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
         if ((cyc[c] & SVSIM_CYC_SCC) && mgr->hold_on) {
            for (uint32_t w = 0; w < cd->nwrites; w++) {
               const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
               bool dup = false;
               for (uint32_t k = mgr->self_lo[id]; k < self.count && !dup; k++)
                  dup = self.items[k] == g;
               if (!dup)
                  APUSH(self, g);
            }
            e->hold = e->snap = self.count > mgr->self_lo[id];
            continue;
         }
         else if (!(e->flags & SVSIM_CF_SELF_READ)
                  || (e->flags & SVSIM_CF_ARM_WAIT))
            continue;
         for (uint32_t r = 0; r < cd->nreads; r++) {
            const uint32_t rl = d->list[cd->reads + r];
            for (uint32_t w = 0; w < cd->nwrites; w++) {
               if (d->list[cd->writes + w] == rl) {
                  APUSH(self, inst->net_ids[rl]);
                  break;
               }
            }
         }
      }
      mgr->self_lo[ncomb] = self.count;
      for (uint32_t id = 0; id < ncomb; id++)
         mgr->disp[id].snap |= mgr->self_lo[id + 1] > mgr->self_lo[id];
      mgr->self_nets = self.items;   // Ownership moves
      free(by_id);
   }

   // Event tables of always @(...) cones (svsim_sens_event): each bit
   // range as masked words of its net
   {
      bool any = false;
      for (uint32_t c = 0; c < ncomb && !any; c++) {
         const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
         any = inst->mod->desc.cones[cref[c].local].sens != SVSIM_NONE;
      }
      if (any) {
         uint32_t *by_id = xmalloc_array(ncomb, sizeof(uint32_t));
         for (uint32_t c = 0; c < ncomb; c++)
            by_id[rank[c]] = c;
         A(svsim_sens_t) sens = AINIT;
         mgr->sens_mode = xcalloc_array(ncomb, sizeof(uint8_t));
         mgr->sens_lo = xcalloc_array(ncomb + 1, sizeof(uint32_t));
         for (uint32_t id = 0; id < ncomb; id++) {
            mgr->sens_lo[id] = sens.count;
            const uint32_t c = by_id[id];
            const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
            const svsim_desc_t *d = &(inst->mod->desc);
            const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
            if (cd->sens == SVSIM_NONE)
               continue;
            assert(cd->flags & (SVSIM_CF_ARM_WAIT | SVSIM_CF_REPORT));
            const uint32_t hdr = d->list[cd->sens];
            const uint32_t n = hdr & ~SVSIM_SENS_RECHECK;
            for (uint32_t k = 0; k < n; k++) {
               const uint32_t *t = d->list + cd->sens + 1 + 3 * k;
               const uint32_t g = inst->net_ids[t[0]];
               const svsim_net_t *net = &(mgr->nets[g]);
               const svsim_hotrec_t *nh = &(mgr->hot[g]);
               uint32_t lo = t[1], hi = t[2];
               uint32_t elem = 0;
               if (nh->width != d->nets[t[0]].width
                   || net->nelems != d->nets[t[0]].nelems
                   || (uint64_t)hi >= (uint64_t)nh->width * net->nelems
                   || lo / nh->width != hi / nh->width) {
                  // Not the shape the lowering saw, or more than one
                  // element of a memory: the whole net
                  if (net->nelems > 1) {
                     const size_t nchunks = net_mem(mgr, g)->plane_bytes / 8;
                     for (size_t cw = 0; cw < nchunks; cw++)
                        APUSH(sens, ((svsim_sens_t){ g, (uint32_t)cw, id,
                                                     0, ~UINT64_C(0) }));
                  }
                  else {
                     const uint32_t whole = nh->nwords;
                     for (uint32_t w = 0; w < whole; w++)
                        APUSH(sens, ((svsim_sens_t){ g, w, id,
                                                     0, ~UINT64_C(0) }));
                  }
                  continue;
               }
               // A part of one element of a memory, or of a vector
               elem = lo / nh->width;
               lo %= nh->width;
               hi %= nh->width;
               // Bit 0 of the range numbering is the most significant
               const uint32_t slo = nh->width - 1 - hi;
               const uint32_t shi = nh->width - 1 - lo;
               for (uint32_t w = slo / 64; w <= shi / 64; w++) {
                  const uint32_t b0 = MAX(slo, w * 64) - w * 64;
                  const uint32_t b1 = MIN(shi, w * 64 + 63) - w * 64;
                  const uint64_t mask = (b1 == 63 ? ~UINT64_C(0)
                                         : (UINT64_C(1) << (b1 + 1)) - 1)
                     & ~((UINT64_C(1) << b0) - 1);
                  if (net->nelems > 1) {
                     const size_t boff = (size_t)elem * net_mem(mgr, g)->esz
                        + (size_t)w * 8;
                     APUSH(sens, ((svsim_sens_t){ g, (uint32_t)(boff / 8), id,
                                                  0, mask << ((boff & 7u) * 8u) }));
                  }
                  else
                     APUSH(sens, ((svsim_sens_t){ g, w, id, 0, mask }));
               }
            }
            mgr->sens_mode[id] = (hdr & SVSIM_SENS_RECHECK)
               ? SVSIM_SENS_ALWAYS : SVSIM_SENS_FIRST;
         }
         mgr->sens_lo[ncomb] = sens.count;
         mgr->sens = sens.items;   // Ownership moves
         mgr->sens_snap = xcalloc_array(MAX(2 * sens.count, 1u),
                                        sizeof(uint64_t));
         mgr->sens_pend = xcalloc_array(ncomb, sizeof(uint8_t));
         mgr->sens_net_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
         for (uint32_t i = 0; i < sens.count; i++) {
            mgr->sens_net_lo[sens.items[i].net + 1]++;
            mgr->hot[sens.items[i].net].aux |= SVSIM_HAUX_HAS_SENS;
         }
         for (uint32_t g = 0; g < nnets; g++)
            mgr->sens_net_lo[g + 1] += mgr->sens_net_lo[g];
         mgr->sens_net_ent = xmalloc_array(MAX(sens.count, 1u),
                                           sizeof(uint32_t));
         uint32_t *fill = xmalloc_array(nnets + 1, sizeof(uint32_t));
         memcpy(fill, mgr->sens_net_lo, (nnets + 1) * sizeof(uint32_t));
         for (uint32_t i = 0; i < sens.count; i++)
            mgr->sens_net_ent[fill[sens.items[i].net]++] = i;
         free(fill);
         free(by_id);
      }
   }

   // Copies the runtime makes itself (svsim_forward): a copy cone that
   // is the only writer of its net, not on a cycle, leaves the fan-out of
   // its source (NVC_SVSIM_FWD=0 keeps every copy a cone)
   uint8_t *fwd_cone LOCAL = xcalloc_array(MAX(ncomb, 1), sizeof(uint8_t));
   mgr->fwd_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
   if (mgr->fwd_on) {
      uint8_t *ffw LOCAL = xcalloc_array(MAX(nnets, 1), sizeof(uint8_t));
      for (uint32_t c = ncomb; c < ncones; c++) {
         const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
         const svsim_desc_t *d = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
         for (uint32_t w = 0; w < cd->nwrites; w++)
            ffw[inst->net_ids[d->list[cd->writes + w]]] = 1;
      }

      u32_list_t pairs = AINIT;   // (source, copy)
      for (uint32_t c = 0; c < ncomb; c++) {
         const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
         const svsim_desc_t *d = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
         if (!(cd->flags & SVSIM_CF_COPY) || cyc[c] || cd->nreads != 1
             || cd->nwrites != 1 || cd->kind != SVSIM_CONE_ASSIGN)
            continue;
         const uint32_t gs = inst->net_ids[d->list[cd->reads]];
         const uint32_t gd = inst->net_ids[d->list[cd->writes]];
         const svsim_net_t *ns = &(mgr->nets[gs]), *nd = &(mgr->nets[gd]);
         const svsim_hotrec_t *hs = &(mgr->hot[gs]), *hd = &(mgr->hot[gd]);
         const uint32_t two = SVSIM_NET_TWO_STATE;
         if (gs == gd || hs->width != hd->width || hs->nwords != hd->nwords
             || ns->nelems != 1 || nd->nelems != 1 || ffw[gd]
             || mgr->net_writer[gd] != rank[c]
             || (hs->flags & two) != (hd->flags & two))
            continue;
         fwd_cone[c] = 1;
         APUSH(pairs, gs);
         APUSH(pairs, gd);
         mgr->fwd_lo[gs + 1]++;
      }
      for (uint32_t g = 0; g < nnets; g++)
         mgr->fwd_lo[g + 1] += mgr->fwd_lo[g];
      mgr->fwd = xmalloc_array(MAX(mgr->fwd_lo[nnets], 1),
                               sizeof(svsim_fwd_t));
      uint32_t *fill LOCAL = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
      memcpy(fill, mgr->fwd_lo, nnets * sizeof(uint32_t));
      for (unsigned i = 0; i < pairs.count; i += 2) {
         const uint32_t gd = pairs.items[i + 1];
         const svsim_fwd_t f = { gd, mgr->hot[gd].a_off };
         mgr->fwd[fill[pairs.items[i]]++] = f;
         mgr->hot[pairs.items[i]].flags |= SVSIM_NET_FWD;
      }
      ACLEAR(pairs);
   }

   // Fan-out per net: latency-0 readers, then process readers, by rank
   uint32_t *fan = xmalloc_array(MAX(rd_lo[nnets], 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const uint32_t start = rd_lo[g];
      uint32_t out = start;
      mgr->nets[g].fan_lo = start;
      for (uint32_t k = rd_lo[g]; k < rd_lo[g + 1]; k++) {
         if (fwd_cone[rd_cones[k]])
            continue;   // svsim_forward
         const uint32_t id = rank[rd_cones[k]];
         const bool l0 = svsim_cone_latency(mgr->disp[id].kind) == 0;
         fan[out++] = id | (l0 ? 0 : SVSIM_FAN_PROC);
      }
      // Ascending order keeps the marks of one net cache friendly
      for (uint32_t i = start + 1; i < out; i++) {
         const uint32_t v = fan[i];
         uint32_t j = i;
         for (; j > start && fan[j - 1] > v; j--)
            fan[j] = fan[j - 1];
         fan[j] = v;
      }
      h->fan_hi = out;
   }
   mgr->fan = fan;
   mgr->nfan = rd_lo[nnets];
   if (ncones >= SVSIM_FAN_PROC)
      fatal("sorry, more than %u svsim cones are not supported",
            SVSIM_FAN_PROC - 1);

   // Instantiate concurrent SVA C-cones and sampled shadow copy descriptors
   {
      uint32_t total_cc = 0, total_samp = 0;
      for (unsigned i = 0; i < mgr->insts.count; i++) {
         const svsim_desc_header_t *h = mgr->insts.items[i].mod->desc.hdr;
         total_cc += h->nccones;
         total_samp += h->nsampled;
      }
      mgr->nccones = total_cc;
      if (total_cc > 0) {
         mgr->ccones = xcalloc_array(total_cc, sizeof(svsim_ccone_rt_t));
         uint32_t cci = 0;
         for (unsigned i = 0; i < mgr->insts.count; i++) {
            const svsim_inst_t *inst = &(mgr->insts.items[i]);
            const svsim_desc_t *d = &(inst->mod->desc);
            for (uint32_t j = 0; j < d->hdr->nccones; j++) {
               const svsim_ccone_desc_t *ccd = &(d->ccones[j]);
               svsim_ccone_rt_t *cc = &(mgr->ccones[cci++]);
               cc->inst = i;
               cc->local = j;
               cc->proc_id = ccd->proc_id;
               cc->flags = ccd->flags;
               if (ccd->flags & SVSIM_CCF_HAS_HIST)
                  cc->hist_depth = MAX(ccd->hist_depth, 1u);
               if (ccd->hist_bytes > 0)
                  cc->hist_buf = xcalloc(ccd->hist_bytes);
               if (inst->ccone_dis_sigs != NULL)
                  cc->dis_sig = inst->ccone_dis_sigs[j];
            }
         }

         // Build CSR of disable_in_engine C-cones per disable net
         mgr->cc_dis_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
         for (uint32_t i = 0; i < total_cc; i++) {
            const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
            if (!(cc->flags & SVSIM_CCF_HAS_DIS_FN))
               continue;
            const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
            const svsim_desc_t *d = &(inst->mod->desc);
            const svsim_ccone_desc_t *ccd = &(d->ccones[cc->local]);
            for (uint32_t r = 0; r < ccd->ndis_nets; r++) {
               const uint32_t g = inst->net_ids[d->list[ccd->dis_nets + r]];
               mgr->cc_dis_lo[g + 1]++;
            }
         }
         for (uint32_t g = 0; g < nnets; g++)
            mgr->cc_dis_lo[g + 1] += mgr->cc_dis_lo[g];
         if (mgr->cc_dis_lo[nnets] > 0) {
            mgr->cc_dis = xmalloc_array(mgr->cc_dis_lo[nnets],
                                        sizeof(uint32_t));
            uint32_t *dfill LOCAL = xmalloc_array(MAX(nnets, 1u),
                                                  sizeof(uint32_t));
            memcpy(dfill, mgr->cc_dis_lo, nnets * sizeof(uint32_t));
            for (uint32_t i = 0; i < total_cc; i++) {
               const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
               if (!(cc->flags & SVSIM_CCF_HAS_DIS_FN))
                  continue;
               const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
               const svsim_desc_t *d = &(inst->mod->desc);
               const svsim_ccone_desc_t *ccd = &(d->ccones[cc->local]);
               for (uint32_t r = 0; r < ccd->ndis_nets; r++) {
                  const uint32_t g = inst->net_ids[d->list[ccd->dis_nets + r]];
                  mgr->cc_dis[dfill[g]++] = i;
                  mgr->hot[g].flags |= SVSIM_NET_CC_IN;
               }
            }
         }

         // Build CSR of C-cones per sampled/disable input net for quiet
         // parking across unchanged cycles (including settled-history C-cones)
         mgr->cc_in_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
         for (uint32_t i = 0; i < total_cc; i++) {
            const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
            const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
            const svsim_desc_t *d = &(inst->mod->desc);
            const svsim_ccone_desc_t *ccd = &(d->ccones[cc->local]);
            for (uint32_t r = 0; r < ccd->nreads; r++) {
               const uint32_t g = inst->net_ids[d->list[ccd->reads + r]];
               mgr->cc_in_lo[g + 1]++;
            }
            for (uint32_t r = 0; r < ccd->ndis_nets; r++) {
               const uint32_t g = inst->net_ids[d->list[ccd->dis_nets + r]];
               mgr->cc_in_lo[g + 1]++;
            }
         }
         for (uint32_t g = 0; g < nnets; g++)
            mgr->cc_in_lo[g + 1] += mgr->cc_in_lo[g];
         if (mgr->cc_in_lo[nnets] > 0) {
            mgr->cc_in = xmalloc_array(mgr->cc_in_lo[nnets], sizeof(uint32_t));
            uint32_t *ifill LOCAL = xmalloc_array(MAX(nnets, 1u),
                                                  sizeof(uint32_t));
            memcpy(ifill, mgr->cc_in_lo, nnets * sizeof(uint32_t));
            for (uint32_t i = 0; i < total_cc; i++) {
               const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
               const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
               const svsim_desc_t *d = &(inst->mod->desc);
               const svsim_ccone_desc_t *ccd = &(d->ccones[cc->local]);
               for (uint32_t r = 0; r < ccd->nreads; r++) {
                  const uint32_t g = inst->net_ids[d->list[ccd->reads + r]];
                  mgr->cc_in[ifill[g]++] = i;
                  mgr->hot[g].flags |= SVSIM_NET_CC_IN;
               }
               for (uint32_t r = 0; r < ccd->ndis_nets; r++) {
                  const uint32_t g = inst->net_ids[d->list[ccd->dis_nets + r]];
                  mgr->cc_in[ifill[g]++] = i;
                  mgr->hot[g].flags |= SVSIM_NET_CC_IN;
               }
            }
         }
      }
      mgr->n_sampled_copies = total_samp;
      if (total_samp > 0) {
         mgr->sampled_copies = xcalloc_array(total_samp,
                                             sizeof(svsim_sampled_copy_t));
         mgr->samp_lo = xcalloc_array(nnets + 1, sizeof(uint32_t));
         mgr->samp_dirty = xcalloc_array(MAX(nnets, 1u), sizeof(uint8_t));
         uint32_t si = 0;
         for (unsigned i = 0; i < mgr->insts.count; i++) {
            const svsim_inst_t *inst = &(mgr->insts.items[i]);
            const svsim_desc_t *d = &(inst->mod->desc);
            for (uint32_t j = 0; j < d->hdr->nsampled; j++) {
               const svsim_sampled_desc_t *sd = &(d->sampled[j]);
               const uint32_t g = inst->net_ids[sd->net];
               svsim_sampled_copy_t *sc = &(mgr->sampled_copies[si++]);
               sc->net       = g;
               sc->nwords    = sd->nwords;
               sc->width     = d->nets[sd->net].width;
               sc->is_port   = !!(d->nets[sd->net].flags & SVSIM_NET_PORT);
               sc->two_state = net_two_state(mgr, g);
               sc->samp_sig  = inst->ccone_samp_sigs != NULL
                  ? inst->ccone_samp_sigs[j] : NULL;
               sc->dst_a     = (uint64_t *)(inst->ccone_shadow + sd->a_off);
               sc->dst_b     = (uint64_t *)(inst->ccone_shadow + sd->b_off);
               mgr->samp_lo[g + 1]++;
               mgr->hot[g].flags |= SVSIM_NET_CC_IN;
            }
         }
         for (uint32_t g = 0; g < nnets; g++)
            mgr->samp_lo[g + 1] += mgr->samp_lo[g];
         mgr->samp_idx = xmalloc_array(total_samp, sizeof(uint32_t));
         uint32_t *sfill LOCAL = xmalloc_array(MAX(nnets, 1u),
                                               sizeof(uint32_t));
         memcpy(sfill, mgr->samp_lo, nnets * sizeof(uint32_t));
         for (uint32_t k = 0; k < total_samp; k++)
            mgr->samp_idx[sfill[mgr->sampled_copies[k].net]++] = k;
      }
   }

   // Edge groups merged per (clock net, bit, edge) over all instances (FF + C-cones)
   typedef struct { uint32_t net, bit, edge, id; uint8_t is_cc; } eg_ent_t;
   A(eg_ent_t) ents = AINIT;
   for (uint32_t c = ncomb; c < ncones; c++) {
      const svsim_inst_t *inst = &(mgr->insts.items[cref[c].inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[cref[c].local]);
      if (cd->sequdp != SVSIM_NONE) {
         const svsim_sequdp_desc_t *sd = &(d->sequdps[cd->sequdp]);
         for (uint32_t ei = 0; ei < sd->nedges; ei++) {
            const svsim_edge_desc_t *ed =
               &(d->edges[d->list[sd->edges + ei]]);
            eg_ent_t ent = { inst->net_ids[ed->net], ed->bit, ed->edge, c, 0 };
            APUSH(ents, ent);
         }
         continue;
      }
      const svsim_edge_desc_t *ed = &(d->edges[cd->edge]);
      eg_ent_t ent = { inst->net_ids[ed->net], ed->bit, ed->edge, c, 0 };
      APUSH(ents, ent);
      // An FF cone with an async set/reset is also a member of its async
      // group (svsim_cone_desc_t async_edge)
      if (cd->async_edge != SVSIM_NONE) {
         const svsim_edge_desc_t *ae = &(d->edges[cd->async_edge]);
         eg_ent_t a = { inst->net_ids[ae->net], ae->bit, ae->edge, c, 0 };
         APUSH(ents, a);
      }
   }
   for (uint32_t i = 0; i < mgr->nccones; i++) {
      const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
      const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_edge_desc_t *ed = &(d->edges[d->ccones[cc->local].edge]);
      eg_ent_t ent = { inst->net_ids[ed->net], ed->bit, ed->edge, i, 1 };
      APUSH(ents, ent);
   }

   // Sort by (net, bit, edge, is_cc, id)
   for (uint32_t i = 1; i < ents.count; i++) {
      const eg_ent_t v = ents.items[i];
      uint32_t j = i;
      for (; j > 0; j--) {
         const eg_ent_t *p = &(ents.items[j - 1]);
         if (p->net < v.net
             || (p->net == v.net && p->bit < v.bit)
             || (p->net == v.net && p->bit == v.bit && p->edge < v.edge)
             || (p->net == v.net && p->bit == v.bit && p->edge == v.edge
                 && p->is_cc < v.is_cc)
             || (p->net == v.net && p->bit == v.bit && p->edge == v.edge
                 && p->is_cc == v.is_cc && p->id <= v.id))
            break;
         ents.items[j] = *p;
      }
      ents.items[j] = v;
   }

   // Deduplicate identical (net, bit, edge, is_cc, id) entries (e.g. two ports
   // of a sequential UDP bound to the same parent net)
   if (ents.count > 1) {
      uint32_t out = 1;
      for (uint32_t i = 1; i < ents.count; i++) {
         const eg_ent_t *a = &(ents.items[out - 1]);
         const eg_ent_t *b = &(ents.items[i]);
         if (a->net != b->net || a->bit != b->bit || a->edge != b->edge
             || a->is_cc != b->is_cc || a->id != b->id)
            ents.items[out++] = *b;
      }
      ents.count = out;
   }

   uint32_t nff_ents = 0, ncc_ents = 0;
   for (uint32_t i = 0; i < ents.count; i++) {
      if (ents.items[i].is_cc)
         ncc_ents++;
      else
         nff_ents++;
   }

   mgr->groups = xcalloc_array(MAX(ents.count, 1), sizeof(svsim_egroup_t));
   mgr->ffmem  = xmalloc_array(MAX(nff_ents, 1), sizeof(uint32_t));
   mgr->ccmem  = ncc_ents > 0 ? xmalloc_array(ncc_ents, sizeof(uint32_t)) : NULL;
   mgr->net_groups = xmalloc_array(MAX(ents.count, 1), sizeof(uint32_t));
   mgr->nffmem = nff_ents;
   mgr->nccmem = ncc_ents;
   mgr->n_net_groups = ents.count;
   uint32_t ng = 0, ff_pos = 0, cc_pos = 0;
   for (uint32_t i = 0; i < ents.count; i++) {
      if (i == 0 || ents.items[i].net != ents.items[i - 1].net
          || ents.items[i].bit != ents.items[i - 1].bit
          || ents.items[i].edge != ents.items[i - 1].edge) {
         svsim_egroup_t *eg = &(mgr->groups[ng++]);
         eg->net    = ents.items[i].net;
         eg->bit    = ents.items[i].bit;
         eg->edge   = ents.items[i].edge;
         eg->mem_lo = ff_pos;
         eg->mem_hi = ff_pos;
         eg->cc_lo  = cc_pos;
         eg->cc_hi  = cc_pos;
         eg->cc_active_hi = cc_pos;
      }
      if (ents.items[i].is_cc) {
         const uint32_t cci = ents.items[i].id;
         const uint32_t pos = cc_pos++;
         mgr->ccmem[pos] = cci;
         mgr->ccones[cci].eg_idx = ng - 1;
         mgr->ccones[cci].eg_pos = pos;
         mgr->ccones[cci].cc_parked = 0;
         mgr->groups[ng - 1].cc_hi = cc_pos;
         mgr->groups[ng - 1].cc_active_hi = cc_pos;
      }
      else {
         mgr->ffmem[ff_pos++] = ents.items[i].id;
         mgr->groups[ng - 1].mem_hi = ff_pos;
      }
   }
   mgr->ngroups = ng;

   if (ng >= (UINT32_C(1) << SVSIM_NG_SHIFT))
      fatal("too many edge groups for --sv-engine=fast");
   for (uint32_t i = 0; i < ng; i++) {
      assert(mgr->groups[i].edge >= SVSIM_EDGE_POS
             && mgr->groups[i].edge <= SVSIM_EDGE_ANY);
      mgr->net_groups[i] = i | (mgr->groups[i].edge << SVSIM_NG_SHIFT);
      svsim_hotrec_t *h = &(mgr->hot[mgr->groups[i].net]);
      if (h->eg_hi == 0)
         h->eg_lo = i;
      h->eg_hi = i + 1;
      h->flags |= SVSIM_NET_EDGES;
   }
   ACLEAR(ents);

   svsim_build_arming(mgr, cref);
   svsim_mark_ff_inputs(mgr);
   svsim_build_fanw(mgr);

   svsim_boundary_pub(mgr);

   bits_init(&(mgr->l0), ncones);
   svsim_update_mark_slow(mgr);
   bits_init(&(mgr->reset_todo), ncones);
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_ctx_t *ctx = mgr->insts.items[i].ctx;
      ctx->dirty_rel = (char *)mgr->l0.w - (char *)ctx;
   }
   mgr->trig_cur  = &(mgr->trig_a);
   mgr->trig_next = &(mgr->trig_b);

   if (mgr->cen != NULL)
      census_after_finish(mgr, cref, rank, ncomb);

   free(rank);
   free(order);
   free(wr_lo);
   free(wr_list);
   free(rd_lo);
   free(rd_cones);
   free(rd_fill);
   free(cref);
}

////////////////////////////////////////////////////////////////////////////////
// Time zero

// Whether a kernel process or watch already waits on sig, or it is read
// from outside (a hierarchical reference from another module, which the
// descriptors cannot see): processes start waiting before the model
// reset builds the manager
static bool svsim_kernel_observed(const rt_signal_t *sig)
{
   if (sig->shared.flags & (SIG_F_POLL_WATCHED | SIG_F_EXT_READ))
      return true;
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
      void *pending = nx->pending;
      if (pending == NULL)
         continue;
      else if (pointer_tag(pending) == 1)
         return true;
      const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
      for (unsigned j = 0; j < p->count; j++) {
         if (p->wake[j] != NULL)
            return true;
      }
   }
   return false;
}

// A kernel process or VPI observes net g, which the lowering did not see
// (a hierarchical name in another module): if its writer stores it
// without a mark (SVSIM_NET_UNMARKED), the stores of its instance mark
// from now on, so that it is published
static void svsim_need_marks(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   if (n->inst >= mgr->insts.count)
      return;
   svsim_inst_t *inst = &(mgr->insts.items[n->inst]);
   if (inst->mod->desc.nets[n->local].flags & SVSIM_NET_UNMARKED) {
      inst->ctx->mark_all = 1;
      inst->need_marks = true;
   }
}

// Changes of the kernel signal of net g enter svsim (ingress)
static void svsim_watch_input(rt_model_t *m, rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_net_t *n = &(mgr->nets[g]);
   assert(n->watch == NULL);
   n->watch = watch_new(m, svsim_input_watch_cb, (void *)(uintptr_t)g,
                        WATCH_EVENT, 1);
   watch_set_inline_svsim(n->watch, true);
   const bool packed = !!(n->sig->shared.flags & SIG_F_PACKED);
   model_set_event_cb(m, n->sig, packed ? 0 : n->sig_off,
                      packed ? n->sig->bit_width
                      : (int)(mgr->hot[g].width * n->nelems), n->watch);
}

static void svsim_attach_kernel(rt_svsim_mgr_t *mgr)
{
   rt_model_t *m = mgr->model;
   mgr->checker_verify = (m != NULL && rt_checker_verify_enabled(m));
   mgr->report_own = rt_engine_can_claim(m);
   mgr->ccone_own = mgr->report_own;

   if (mgr->nccones > 0) {
      if (!mgr->ccone_own) {
         // C-cone kernel assertions and helpers stayed active (verify / VPI /
         // debugger): ensure every net they read, disable, or clock on is
         // published to kernel signals.
         for (uint32_t i = 0; i < mgr->nccones; i++) {
            const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
            const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
            const svsim_desc_t *d = &(inst->mod->desc);
            const svsim_ccone_desc_t *ccd = &(d->ccones[cc->local]);
            const uint32_t cg = inst->net_ids[d->edges[ccd->edge].net];
            if (mgr->nets[cg].sig != NULL)
               mgr->nets[cg].sig->shared.flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
            for (uint32_t r = 0; r < ccd->nreads; r++) {
               const uint32_t g = inst->net_ids[d->list[ccd->reads + r]];
               if (mgr->nets[g].sig != NULL)
                  mgr->nets[g].sig->shared.flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
            }
            for (uint32_t r = 0; r < ccd->ndis_nets; r++) {
               const uint32_t g = inst->net_ids[d->list[ccd->dis_nets + r]];
               if (mgr->nets[g].sig != NULL)
                  mgr->nets[g].sig->shared.flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
            }
         }
      }
      if (m != NULL && (mgr->ccone_own || mgr->checker_verify)) {
         for (uint32_t i = 0; i < mgr->nccones; i++)
            svsim_bind_ccone(mgr, &(mgr->ccones[i]));
      }
   }

   if (mgr->n_reports > 0) {
      if (!mgr->report_own) {
         // Report kernel processes stayed active (e.g. NVC_CHECKER_VERIFY=1,
         // VPI --load, debugger): ensure every net they read is published.
         for (uint32_t id = mgr->ncomb; id < mgr->ncones; id++) {
            if (!mgr->ff[id - mgr->ncomb].is_report)
               continue;
            const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
            const svsim_desc_t *d = &(inst->mod->desc);
            const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
            for (uint32_t r = 0; r < cd->nreads; r++) {
               const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
               if (mgr->nets[g].sig != NULL)
                  mgr->nets[g].sig->shared.flags |= SIG_F_EXT_READ | SIG_F_EXT_NONCORE;
            }
         }
      }
      else if (m != NULL) {
         for (uint32_t id = mgr->ncomb; id < mgr->ncones; id++) {
            const uint32_t k = id - mgr->ncomb;
            if (!mgr->ff[k].is_report)
               continue;
            const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
            mgr->report_proc[k] = rt_engine_get_proc(m, inst->ctx->inst,
                                                     mgr->report_proc_id[k]);
         }
      }
   }

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_net_t *n = &(mgr->nets[g]);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if (h->flags
          & (SVSIM_NET_SLINK | SVSIM_NET_CC_IN | SVSIM_NET_EDGES))
         svsim_need_marks(mgr, g);
      if (n->sig == NULL)
         continue;
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if (driven) {
         // Storage owned by svsim: external accesses go through island.c
         n->sig->shared.flags |= SIG_F_ISLAND | SIG_F_SVSIM;
         if (!svsim_has_slink_up(mgr, g) && svsim_kernel_observed(n->sig)) {
            h->flags |= SVSIM_NET_PUB | SVSIM_NET_KOBS;
            svsim_need_marks(mgr, g);
         }
      }

      // A net a cone or slink drives changes only through svsim and the
      // external write hooks: its publications need not come back as ingress.
      // When a non-linked net watches sig, any unlinked svsim writer/hub
      // overlapping it must keep sig current so the watch sees its updates.
      if ((h->flags & SVSIM_NET_INPUT) && !h->written
          && !(h->slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP))
          && m != NULL) {
         svsim_watch_input(m, mgr, g);
         if (n->nelems == 1 && (mgr->slink_dn != NULL || mgr->slink_up != NULL)) {
            const int32_t g_lo = n->sig_off;
            const int32_t g_hi = n->sig_off + (int32_t)h->width;
            FOR_SIG_NETS(mgr, n->sig, o) {
               if (o == g)
                  continue;
               const svsim_net_t *on = &(mgr->nets[o]);
               const svsim_hotrec_t *oh = &(mgr->hot[o]);
               const bool o_drv = oh->written
                  || (oh->slink_in & SVSIM_SLINK_IN_UP);
               if (!o_drv || svsim_has_slink_up(mgr, o)
                   || (oh->flags & SVSIM_NET_PUB))
                  continue;
               const int32_t o_lo = on->sig_off;
               const int32_t o_hi = on->sig_off + (int32_t)(oh->width * on->nelems);
               if (o_lo < g_hi && g_lo < o_hi) {
                  mgr->hot[o].flags |= SVSIM_NET_PUB;
                  svsim_need_marks(mgr, o);
               }
            }
         }
      }
   }
}

// Dead cones (--access not full): cones whose writes reach no live net.
// Live are the nets something outside the cones can see: published or
// observed by the kernel, glitch readers, forced, and every net the access
// plan makes visible under one of its names; then, backwards, the nets a
// live cone reads (its data, clock and asynchronous nets).  Cones that
// may report, that write nothing or that are on a combinational cycle (a
// cycle that does not settle must still stop the run) are live.  A dead
// cone is never scheduled: it leaves the fan-out of its inputs, its edge
// groups and the time-zero start-up.  Its nets are hidden, so nothing can
// read their stale values (NVC_SVSIM_DEAD=0 keeps every cone).
static void svsim_find_dead(rt_svsim_mgr_t *mgr)
{
   svsim_plan_t *plan = svsim_plan_current();
   if (plan == NULL || mgr->ncones == 0)
      return;

   const char *env = getenv("NVC_SVSIM_DEAD");
   if (env != NULL && *env == '0')
      return;

   const uint32_t nnets = mgr->nnets, ncones = mgr->ncones;
   const uint32_t ncomb = mgr->ncomb;

   // Nets visible under one of their names
   uint8_t *named = xcalloc_array(MAX(nnets, 1), sizeof(uint8_t));
   u32_list_t names = AINIT;
   vlog_node_t byname_body = NULL;   // Body of the declarations by name
   hash_t *byname = NULL;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      tree_t block = inst->scope != NULL ? inst->scope->where : NULL;
      vlog_node_t body = NULL;
      if (block != NULL && tree_kind(block) == T_BLOCK
          && tree_decls(block) > 0) {
         tree_t hier = tree_decl(block, 0);
         if (tree_kind(hier) == T_HIER
             && tree_kind(tree_ref(hier)) == T_VERILOG)
            body = tree_vlog(tree_ref(hier));
      }

      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         // An observer net (no storage) names the global nets on its
         // kernel signal
         svsim_name_nets(mgr, inst, k, &names);

         bool all = true;
         for (unsigned t = 0; t < names.count; t++)
            all &= named[names.items[t]];
         if (names.count == 0 || all)
            continue;

         const svsim_net_desc_t *nd = &(d->nets[k]);
         const char *name = svsim_desc_str(d, nd->name);
         vlog_node_t decl = NULL;
         if (body == NULL)
            ;
         else if (nd->decl != SVSIM_NONE) {
            if (nd->decl < (uint32_t)vlog_decls(body))
               decl = vlog_decl(body, nd->decl);
         }
         else if (nd->flags & SVSIM_NET_OBSERVER) {
            // Observer nets are named by their declaration (the first of
            // that name)
            if (body != byname_body) {
               if (byname != NULL)
                  hash_free(byname);
               const int ndecls = vlog_decls(body);
               byname = hash_new(MAX(ndecls * 2, 16));
               byname_body = body;
               for (int j = ndecls - 1; j >= 0; j--) {
                  vlog_node_t dj = vlog_decl(body, j);
                  if (vlog_has_ident(dj))
                     hash_put(byname, vlog_ident(dj), dj);
               }
            }
            decl = hash_get(byname, ident_new(name));
         }
         else if (name[0] != '%')
            continue;   // A temporary

         // A net of a generate scope, or one not found: visible
         const bool vis = decl == NULL
            || svsim_plan_level(plan, block, decl, NULL) != ACCESS_NONE;
         for (unsigned t = 0; vis && t < names.count; t++)
            named[names.items[t]] = 1;
      }
   }
   ACLEAR(names);
   if (byname != NULL)
      hash_free(byname);

   // Writers of each net (CSR)
   uint32_t *wlo = xcalloc_array(nnets + 1, sizeof(uint32_t));
   for (uint32_t id = 0; id < ncones; id++) {
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
      for (uint32_t w = 0; w < cd->nwrites; w++)
         wlo[inst->net_ids[d->list[cd->writes + w]] + 1]++;
   }
   for (uint32_t g = 0; g < nnets; g++)
      wlo[g + 1] += wlo[g];
   uint32_t *wfill = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   memcpy(wfill, wlo, nnets * sizeof(uint32_t));
   uint32_t *wcone = xmalloc_array(MAX(wlo[nnets], 1), sizeof(uint32_t));
   for (uint32_t id = 0; id < ncones; id++) {
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         wcone[wfill[g]++] = id;
      }
   }
   free(wfill);

   uint32_t *dn_parent = NULL, *rev_up_lo = NULL, *rev_up = NULL;
   if (mgr->slink_dn != NULL || mgr->slink_up != NULL)
      svsim_build_slink_rev(mgr, &dn_parent, &rev_up_lo, &rev_up);

   uint8_t *nlive = xcalloc_array(MAX(nnets, 1), sizeof(uint8_t));
   uint8_t *clive = xcalloc_array(MAX(ncones, 1), sizeof(uint8_t));
   u32_list_t work = AINIT;   // Live cones whose reads are not visited
   u32_list_t nwork = AINIT;  // Live nets whose writers / slink producers are not visited

#define MAKE_LIVE(g_) do {            \
      if (!nlive[(g_)]) {             \
         nlive[(g_)] = 1;             \
         APUSH(nwork, (g_));          \
      }                               \
   } while (0)

   const uint32_t seen = SVSIM_NET_PUB | SVSIM_NET_KOBS | SVSIM_NET_GLITCH
      | SVSIM_NET_FORCED | SVSIM_NET_WATCHED;

   for (uint32_t g = 0; g < nnets; g++) {
      if ((mgr->hot[g].flags & seen) || named[g]
          || (mgr->hot[g].aux
              & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC | SVSIM_HAUX_STAGE_DST
                 | SVSIM_HAUX_TCHECK)))
         MAKE_LIVE(g);
   }

   for (uint32_t i = 0; i < mgr->nccones; i++) {
      const svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
      const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_ccone_desc_t *ccd = &(d->ccones[cc->local]);
      MAKE_LIVE(inst->net_ids[d->edges[ccd->edge].net]);
      for (uint32_t r = 0; r < ccd->nreads; r++)
         MAKE_LIVE(inst->net_ids[d->list[ccd->reads + r]]);
      for (uint32_t r = 0; r < ccd->ndis_nets; r++)
         MAKE_LIVE(inst->net_ids[d->list[ccd->dis_nets + r]]);
   }

   for (uint32_t id = 0; id < ncones; id++) {
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_cone_desc_t *cd =
         &(inst->mod->desc.cones[mgr->cone_local[id]]);
      if (!clive[id] && (cd->nwrites == 0 || mgr->cone_cyc[id]
                         || (cd->flags & SVSIM_CF_REPORT))) {
         clive[id] = 1;
         APUSH(work, id);
      }
   }

   while (nwork.count > 0 || work.count > 0) {
      while (nwork.count > 0) {
         const uint32_t g = APOP(nwork);
         for (uint32_t i = wlo[g]; i < wlo[g + 1]; i++) {
            if (!clive[wcone[i]]) {
               clive[wcone[i]] = 1;
               APUSH(work, wcone[i]);
            }
         }
         if (dn_parent != NULL && (mgr->hot[g].slink_in & SVSIM_SLINK_IN_DN)) {
            const uint32_t pg = dn_parent[g];
            if (pg != SVSIM_NONE)
               MAKE_LIVE(pg);
         }
         if (rev_up_lo != NULL && (mgr->hot[g].slink_in & SVSIM_SLINK_IN_UP)) {
            for (uint32_t k = rev_up_lo[g]; k < rev_up_lo[g + 1]; k++)
               MAKE_LIVE(rev_up[k]);
         }
      }
      while (work.count > 0) {
         const uint32_t id = APOP(work);
         const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
         const svsim_desc_t *d = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);

         uint32_t enets[2] = { SVSIM_NONE, SVSIM_NONE };
         if (cd->kind == SVSIM_CONE_FF && cd->edge != SVSIM_NONE)
            enets[0] = inst->net_ids[d->edges[cd->edge].net];
         if (cd->kind == SVSIM_CONE_FF && cd->async_edge != SVSIM_NONE)
            enets[1] = inst->net_ids[d->edges[cd->async_edge].net];

         const uint64_t sm = mgr->cone_supp_mask != NULL
            ? mgr->cone_supp_mask[id] : ~UINT64_C(0);
         for (uint32_t r = 0; r < cd->nreads + 2; r++) {
            if (r < cd->nreads && r < 64 && !((sm >> r) & 1u))
               continue;
            const uint32_t g = r < cd->nreads
               ? inst->net_ids[d->list[cd->reads + r]] : enets[r - cd->nreads];
            if (g != SVSIM_NONE)
               MAKE_LIVE(g);
         }
      }
   }

#undef MAKE_LIVE

   ACLEAR(nwork);
   ACLEAR(work);

   // A net a dead cone writes (or a dead slink_up hub) has no value from then on
   uint8_t *ndead_net = xcalloc_array(MAX(nnets, 1), sizeof(uint8_t));
   for (uint32_t g = 0; g < nnets; g++) {
      for (uint32_t i = wlo[g]; i < wlo[g + 1] && !ndead_net[g]; i++)
         ndead_net[g] = !clive[wcone[i]];
      if (!nlive[g] && (mgr->hot[g].slink_in & SVSIM_SLINK_IN_UP))
         ndead_net[g] = 1;
   }
   free(nlive);
   free(dn_parent);
   free(rev_up_lo);
   free(rev_up);

   free(wlo);
   free(wcone);
   free(named);

   uint32_t ndead = 0;
   for (uint32_t id = 0; id < ncones; id++) {
      clive[id] = !clive[id];   // Now dead
      ndead += clive[id];
   }

   if (ndead == 0) {
      free(ndead_net);
      free(clive);
      return;
   }

   mgr->n_dead = ndead;
   mgr->cone_dead = clive;
   mgr->net_dead = ndead_net;

   // Out of the fan-out of every net: combinational readers, then the FF
   // cones a change arms
   for (uint32_t g = 0; g < nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      uint32_t out = mgr->nets[g].fan_lo;
      for (uint32_t i = mgr->nets[g].fan_lo; i < h->fan_hi; i++) {
         if (!mgr->cone_dead[mgr->fan[i] & ~SVSIM_FAN_PROC])
            mgr->fan[out++] = mgr->fan[i];
      }
      const uint32_t comb_hi = out;
      for (uint32_t i = h->fan_hi; i < h->ff_hi; i++) {
         if (!mgr->cone_dead[ncomb + mgr->fan[i]])
            mgr->fan[out++] = mgr->fan[i];
      }
      h->fan_hi = comb_hi;
      h->ff_hi = out;
   }

   free(mgr->fanw);
   svsim_build_fanw(mgr);

   // Out of the edge groups
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      svsim_egroup_t *eg = &(mgr->groups[i]);
      uint32_t out = eg->mem_lo;
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         if (!mgr->cone_dead[mgr->ffmem[j]])
            mgr->ffmem[out++] = mgr->ffmem[j];
      }
      eg->mem_hi = out;
   }
}

static void svsim_sync_all_next(rt_svsim_mgr_t *mgr)
{
   for (uint32_t g = 0; g < mgr->nnets; g++)
      svsim_sync_next(mgr, g);
}

typedef struct {
   uint32_t net;
   uint32_t bit;
   uint32_t edge;
   uint32_t id;
   uint8_t  is_cc;
} svsim_dclk_eg_ent_t;

static int svsim_dclk_eg_cmp(const void *pa, const void *pb)
{
   const svsim_dclk_eg_ent_t *a = pa, *b = pb;
   if (a->net != b->net)
      return a->net < b->net ? -1 : 1;
   if (a->bit != b->bit)
      return a->bit < b->bit ? -1 : 1;
   if (a->edge != b->edge)
      return a->edge < b->edge ? -1 : 1;
   if (a->is_cc != b->is_cc)
      return a->is_cc < b->is_cc ? -1 : 1;
   if (a->id != b->id)
      return a->id < b->id ? -1 : 1;
   return 0;
}

static bool svsim_probe_dclk_cone(rt_svsim_mgr_t *mgr, uint32_t c,
                                  uint32_t s, uint32_t d,
                                  uint8_t *pol_out, uint8_t *z_to_x_out)
{
   svsim_disp_t *e = &(mgr->disp[c]);
   svsim_inst_ctx_t *ctx = e->ctx;
   uint64_t *arena_a = mgr->arena;
   uint64_t *arena_b = mgr->b_planes ? (mgr->arena + mgr->arena_words) : NULL;

   const uint32_t sa = mgr->hot[s].a_off;
   const uint32_t da = mgr->hot[d].a_off;
   const bool s_2s = net_two_state(mgr, s);
   const bool d_2s = net_two_state(mgr, d);

   const uint64_t save_sa = arena_a[sa];
   const uint64_t save_sb = s_2s ? 0 : arena_b[sa];
   const uint64_t save_da = arena_a[da];
   const uint64_t save_db = d_2s ? 0 : arena_b[da];

   mgr->in_probe = true;
   mgr->probe_bad = false;
   svsim_update_mark_slow(mgr);

   uint8_t out[4] = { 0, 0, 0, 0 };
   const uint32_t nvals = s_2s ? 2u : 4u;
   bool ok = true;
   for (uint32_t v = 0; v < nvals && ok; v++) {
      arena_a[sa] = v & 1u;
      if (!s_2s)
         arena_b[sa] = (v >> 1) & 1u;
      arena_a[da] = 0;
      if (!d_2s)
         arena_b[da] = 0;
      mgr->probe_marks = 0;
      const int32_t rc = svsim_invoke_disp(e, ctx, SVSIM_MODE_EXACT);
      if (rc != SVSIM_OK || mgr->probe_bad) {
         ok = false;
         break;
      }
      const uint8_t oa = (uint8_t)(arena_a[da] & 1u);
      const uint8_t ob = d_2s ? 0 : (uint8_t)(arena_b[da] & 1u);
      out[v] = (uint8_t)((ob << 1) | oa);
   }

   mgr->in_probe = false;
   svsim_update_mark_slow(mgr);

   arena_a[sa] = save_sa;
   if (!s_2s)
      arena_b[sa] = save_sb;
   arena_a[da] = save_da;
   if (!d_2s)
      arena_b[da] = save_db;

   if (!ok)
      return false;

   if (out[0] == 0 && out[1] == 1) {
      if (!s_2s && (out[3] != 3 || (out[2] != 2 && out[2] != 3)))
         return false;
      *pol_out = 0;
      *z_to_x_out = (!s_2s && out[2] == 3) ? 1 : 0;
      return true;
   }
   if (out[0] == 1 && out[1] == 0) {
      if (!s_2s && (out[3] != 3 || out[2] != 3))
         return false;
      *pol_out = 1;
      *z_to_x_out = 1;
      return true;
   }
   return false;
}

static void svsim_dclk_off(rt_svsim_mgr_t *mgr)
{
   if (!mgr->dclk_active)
      return;
   if (unlikely(mgr->mt != NULL))
      rt_svsim_mt_demote(mgr);
   if (mgr->edge_fwd)
      svsim_edge_fwd_off(mgr);
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   mgr->dclk_active = false;

   // Restore each derived clock net's value and last_clk from its root
   for (uint32_t i = 0; i < mgr->ndclk; i++) {
      const svsim_dclk_ent_t *de = &(mgr->dclk_ents[i]);
      const uint32_t d = de->net;
      const uint8_t rv = svsim_edge_bit0(mgr, de->root);
      uint8_t dv;
      if (rv == 0)
         dv = de->pol ? 1 : 0;
      else if (rv == 1)
         dv = de->pol ? 0 : 1;
      else if (rv == 2)
         dv = (de->pol || de->z_to_x) ? 3 : 2;
      else
         dv = 3;

      *net_a(mgr, d) = dv & 1u;
      if (!net_two_state(mgr, d))
         *net_b(mgr, d) = (dv >> 1) & 1u;
      if (mgr->val1 != NULL)
         mgr->val1[d] = dv;
      mgr->hot[d].last_clk = dv;
   }

   // Remap any currently queued triggers in trig_cur / trig_next
   A(uint32_t) saved_cur = AINIT;
   A(uint32_t) saved_next = AINIT;
   if (mgr->trig_cur->count > 0 || mgr->trig_next->count > 0) {
      for (uint32_t og = 0; og < mgr->dclk_orig_ngroups; og++) {
         const svsim_egroup_t *oeg = &(mgr->dclk_orig_groups[og]);
         uint32_t rnet = oeg->net, redge = oeg->edge;
         if (mgr->dclk_flag[rnet]) {
            for (uint32_t i = 0; i < mgr->ndclk; i++) {
               if (mgr->dclk_ents[i].net == rnet) {
                  rnet = mgr->dclk_ents[i].root;
                  if (mgr->dclk_ents[i].pol) {
                     if (redge == SVSIM_EDGE_POS)
                        redge = SVSIM_EDGE_NEG;
                     else if (redge == SVSIM_EDGE_NEG)
                        redge = SVSIM_EDGE_POS;
                  }
                  break;
               }
            }
         }
         const svsim_hotrec_t *rh = &(mgr->hot[rnet]);
         for (uint32_t k = rh->eg_lo; k < rh->eg_hi; k++) {
            const uint32_t mg = SVSIM_NG_GROUP(mgr->net_groups[k]);
            if (mgr->groups[mg].edge == redge
                && mgr->groups[mg].bit == oeg->bit) {
               if (mgr->groups[mg].serial == mgr->serial)
                  APUSH(saved_cur, og);
               else if (mgr->groups[mg].serial == mgr->serial + 1)
                  APUSH(saved_next, og);
               break;
            }
         }
      }
      mgr->trig_cur->count = 0;
      mgr->trig_next->count = 0;
   }

   // Restore unmerged groups, ffmem, ccmem, net_groups, and fan
   if (!mgr->dclk_slab_orig) {
      free(mgr->groups);
      free(mgr->ffmem);
      free(mgr->net_groups);
      free(mgr->fan);
      free(mgr->fanw);
      mgr->groups = mgr->dclk_orig_groups;
      mgr->ffmem = mgr->dclk_orig_ffmem;
      mgr->net_groups = mgr->dclk_orig_net_groups;
      mgr->fan = mgr->dclk_orig_fan;
      mgr->fanw = mgr->dclk_orig_fanw;
      mgr->dclk_orig_groups = NULL;
      mgr->dclk_orig_ffmem = NULL;
      mgr->dclk_orig_net_groups = NULL;
      mgr->dclk_orig_fan = NULL;
      mgr->dclk_orig_fanw = NULL;
   }
   else {
      mgr->groups = mgr->dclk_orig_groups;
      mgr->ffmem = mgr->dclk_orig_ffmem;
      mgr->net_groups = mgr->dclk_orig_net_groups;
      mgr->fanw = mgr->dclk_orig_fanw;
      memcpy(mgr->fan, mgr->dclk_orig_fan, mgr->nfan * sizeof(uint32_t));
   }
   free(mgr->ccmem);
   mgr->ccmem = mgr->dclk_orig_ccmem;
   mgr->dclk_orig_ccmem = NULL;

   mgr->ngroups = mgr->dclk_orig_ngroups;
   mgr->nffmem = mgr->dclk_orig_nffmem;
   mgr->nccmem = mgr->dclk_orig_nccmem;
   mgr->n_net_groups = mgr->dclk_orig_n_net_groups;

   for (uint32_t k = 0; k < mgr->nff; k++) {
      mgr->ff[k].group[0] = mgr->dclk_orig_ff_groups[2 * k];
      mgr->ff[k].group[1] = mgr->dclk_orig_ff_groups[2 * k + 1];
   }
   if (mgr->dclk_orig_ff_extra != NULL)
      memcpy(mgr->ff_extra_eg, mgr->dclk_orig_ff_extra,
             mgr->dclk_orig_nff_extra * sizeof(svsim_ff_extra_eg_t));
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      svsim_egroup_t *eg = &(mgr->groups[i]);
      eg->narmed = 0;
      eg->serial = 0;
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         if (mgr->ff_armed[mgr->ffmem[j] - mgr->ncomb])
            eg->narmed++;
      }
      for (uint32_t j = eg->cc_lo; j < eg->cc_hi; j++) {
         const uint32_t cci = mgr->ccmem[j];
         mgr->ccones[cci].eg_idx = i;
         mgr->ccones[cci].eg_pos = j;
         mgr->ccones[cci].cc_parked = 0;
      }
      eg->cc_active_hi = eg->cc_hi;
   }

   for (unsigned i = 0; i < saved_cur.count; i++) {
      const uint32_t og = saved_cur.items[i];
      mgr->groups[og].serial = mgr->serial;
      APUSH(*mgr->trig_cur, og);
   }
   for (unsigned i = 0; i < saved_next.count; i++) {
      const uint32_t og = saved_next.items[i];
      mgr->groups[og].serial = mgr->serial + 1;
      APUSH(*mgr->trig_next, og);
   }
   ACLEAR(saved_cur);
   ACLEAR(saved_next);

   if (unlikely(mgr->luts_fast_flags))
      svsim_luts_drop_fast(mgr, true);
   if (mgr->ff_lut != NULL)
      memset(mgr->ff_lut, 0, mgr->nff * sizeof(uint32_t));

   free(mgr->eg_armed);
   free(mgr->ff_eg_bit);
   mgr->eg_armed = NULL;
   mgr->ff_eg_bit = NULL;
   svsim_build_armed_bits(mgr);

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      h->fan_hi = mgr->dclk_orig_fan_hi[g];
      h->ff_hi = mgr->dclk_orig_ff_hi[g];
      h->eg_lo = mgr->dclk_orig_eg_range[2 * g];
      h->eg_hi = mgr->dclk_orig_eg_range[2 * g + 1];
      h->flags &= ~SVSIM_NET_EDGES;
      if (h->eg_hi > h->eg_lo) {
         h->flags |= SVSIM_NET_EDGES;
         if (unlikely(h->width > 1))
            svsim_sync_last_clk(mgr, g);
      }
   }
   if (!mgr->dclk_slab_orig)
      free(mgr->fanw);
   svsim_build_fanw(mgr);
   if (mgr->dclk_slab_orig) {
      free(mgr->dclk_restored_fanw);
      mgr->dclk_restored_fanw = mgr->fanw;
   }
   for (uint32_t g = 0; g < mgr->nnets; g++)
      svsim_mtab_update(mgr, g);
}

// Derived-clock merging with a polarity bit: when a 1-bit net d is driven
// solely by a buffer, inverter, or xor-with-known-2-state-constant of
// another 1-bit net s, and d is read only by posedge/negedge edge groups
// (no comb/FF data readers, no kernel/wave/VPI observers), merge d's edge
// group subscribers directly into s's edge group (flipping posedge <->
// negedge when inverted) and remove d's writer cone from s's fanout.
// Turned off cleanly by svsim_dclk_off() if d is ever forced/observed.
static void svsim_build_dclk(rt_svsim_mgr_t *mgr)
{
   const char *env = getenv("NVC_SVSIM_DCLK");
   if (env != NULL && strcmp(env, "0") == 0)
      return;
   if (mgr->ngroups == 0 || mgr->ncomb == 0 || mgr->cen != NULL || !mgr->arm_on)
      return;
   if (mgr->nforced > 0 || mgr->in_reset || mgr->t0_pending)
      return;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);

   const uint32_t nnets = mgr->nnets;
   const uint32_t ncomb = mgr->ncomb;
   const uint32_t loud = (SVSIM_NET_SLOW & ~(SVSIM_NET_EDGES | SVSIM_NET_FWD))
      | SVSIM_NET_KOBS | SVSIM_NET_WATCHED | SVSIM_NET_CC_IN | SVSIM_NET_FWDQ;

   A(svsim_dclk_ent_t) ents = AINIT;
   for (uint32_t d = 0; d < nnets; d++) {
      const svsim_hotrec_t *hd = &(mgr->hot[d]);
      const svsim_net_t *nd = &(mgr->nets[d]);
      if (hd->width != 1 || nd->nelems != 1)
         continue;
      if (hd->flags & loud)
         continue;
      if (hd->aux & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC
                     | SVSIM_HAUX_STAGE_DST | SVSIM_HAUX_TCHECK))
         continue;
      if (hd->eg_hi <= hd->eg_lo)
         continue;
      if (hd->fan_hi != nd->fan_lo || hd->fan_hi != hd->ff_hi)
         continue;
      if (mgr->fwd_lo[d] != mgr->fwd_lo[d + 1])
         continue;

      const uint32_t c = mgr->net_writer[d];
      if (c >= ncomb || (mgr->cone_dead != NULL && mgr->cone_dead[c]))
         continue;
      if (mgr->cone_cyc != NULL && mgr->cone_cyc[c])
         continue;

      const svsim_disp_t *e = &(mgr->disp[c]);
      if (e->kind != SVSIM_CONE_ASSIGN || e->snap || e->hold
          || (e->flags & (SVSIM_CF_REPORT | SVSIM_CF_SELF_READ)))
         continue;

      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[c]]);
      if (inst->link)
         continue;
      const svsim_desc_t *desc = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[c]]);
      if (cd->ndly != 0 || cd->nwrites != 1 || cd->nreads != 1)
         continue;

      const uint32_t s = inst->net_ids[desc->list[cd->reads]];
      if (s == d || s >= nnets)
         continue;
      const svsim_hotrec_t *hs = &(mgr->hot[s]);
      if (hs->width != 1 || mgr->nets[s].nelems != 1)
         continue;
      if (net_two_state(mgr, d) != net_two_state(mgr, s))
         continue;
      if (net_two_state(mgr, s) && (hs->flags & SVSIM_NET_WATCHED))
         continue;

      // Reject if any FF subscriber uses extra edge groups (sequential UDP)
      bool has_any = false, has_extra = false;
      for (uint32_t k = hd->eg_lo; k < hd->eg_hi && !has_extra; k++) {
         const uint32_t ng_ent = mgr->net_groups[k];
         if (SVSIM_NG_EDGE(ng_ent) == SVSIM_EDGE_ANY)
            has_any = true;
         const svsim_egroup_t *eg = &(mgr->groups[SVSIM_NG_GROUP(ng_ent)]);
         for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
            const uint32_t fk = mgr->ffmem[j] - ncomb;
            if (mgr->ff[fk].group[1] != SVSIM_NONE
                && (mgr->ff[fk].group[1] & SVSIM_EG_EXTRA)) {
               has_extra = true;
               break;
            }
         }
      }
      if (has_extra)
         continue;

      uint8_t pol = 0, z_to_x = 0;
      if (e->flags & SVSIM_CF_COPY) {
         pol = 0;
         z_to_x = 0;
      }
      else if (!svsim_probe_dclk_cone(mgr, c, s, d, &pol, &z_to_x))
         continue;

      if (has_any && (pol != 0 || z_to_x != 0))
         continue;

      svsim_dclk_ent_t de = {
         .net    = d,
         .root   = s,
         .src    = s,
         .cone   = c,
         .pol    = pol,
         .z_to_x = z_to_x,
      };
      APUSH(ents, de);
   }

   if (ents.count == 0) {
      ACLEAR(ents);
      return;
   }

   // If edge_fwd is active, turn it off before replacing net_groups/groups
   const bool had_edge_fwd = mgr->edge_fwd;
   if (had_edge_fwd)
      svsim_edge_fwd_off(mgr);

   mgr->dclk_slab_orig = (mgr->meta_slab != NULL);
   mgr->dclk_orig_fanw = mgr->fanw;

   mgr->ndclk = ents.count;
   mgr->dclk_ents = ents.items;   // Ownership moves
   mgr->dclk_flag = xcalloc_array(MAX(nnets, 1u), sizeof(uint8_t));
   mgr->dclk_cone = xcalloc_array(MAX(ncomb, 1u), sizeof(uint8_t));
   uint32_t *dclk_idx LOCAL = xmalloc_array(MAX(nnets, 1u), sizeof(uint32_t));
   for (uint32_t i = 0; i < mgr->ndclk; i++) {
      const svsim_dclk_ent_t *de = &(mgr->dclk_ents[i]);
      mgr->dclk_flag[de->net] = 1;
      mgr->dclk_cone[de->cone] = 1;
      dclk_idx[de->net] = i;
   }

   // Save original unmerged state for svsim_dclk_off()
   mgr->dclk_orig_groups = mgr->groups;
   mgr->dclk_orig_ngroups = mgr->ngroups;
   mgr->dclk_orig_ffmem = mgr->ffmem;
   mgr->dclk_orig_nffmem = mgr->nffmem;
   mgr->dclk_orig_ccmem = mgr->ccmem;
   mgr->dclk_orig_nccmem = mgr->nccmem;
   mgr->dclk_orig_net_groups = mgr->net_groups;
   mgr->dclk_orig_n_net_groups = mgr->n_net_groups;
   mgr->dclk_orig_eg_range = xmalloc_array(2 * (size_t)MAX(nnets, 1u),
                                           sizeof(uint32_t));
   mgr->dclk_orig_fan_hi = xmalloc_array(MAX(nnets, 1u), sizeof(uint32_t));
   mgr->dclk_orig_ff_hi = xmalloc_array(MAX(nnets, 1u), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++) {
      mgr->dclk_orig_eg_range[2 * g] = mgr->hot[g].eg_lo;
      mgr->dclk_orig_eg_range[2 * g + 1] = mgr->hot[g].eg_hi;
      mgr->dclk_orig_fan_hi[g] = mgr->hot[g].fan_hi;
      mgr->dclk_orig_ff_hi[g] = mgr->hot[g].ff_hi;
   }
   mgr->dclk_orig_ff_groups = xmalloc_array(2 * (size_t)MAX(mgr->nff, 1u),
                                            sizeof(uint32_t));
   for (uint32_t k = 0; k < mgr->nff; k++) {
      mgr->dclk_orig_ff_groups[2 * k] = mgr->ff[k].group[0];
      mgr->dclk_orig_ff_groups[2 * k + 1] = mgr->ff[k].group[1];
   }
   if (mgr->n_ff_extra > 0) {
      const uint32_t nent = mgr->ff_extra_lo[mgr->n_ff_extra];
      mgr->dclk_orig_nff_extra = nent;
      mgr->dclk_orig_ff_extra = xmalloc_array(MAX(nent, 1u),
                                              sizeof(svsim_ff_extra_eg_t));
      memcpy(mgr->dclk_orig_ff_extra, mgr->ff_extra_eg,
             nent * sizeof(svsim_ff_extra_eg_t));
   }
   mgr->dclk_orig_fan = xmalloc_array(MAX(mgr->nfan, 1u), sizeof(uint32_t));
   memcpy(mgr->dclk_orig_fan, mgr->fan, mgr->nfan * sizeof(uint32_t));

   // Collect remapped (net, bit, edge, is_cc, id) entries across all edge groups
   A(svsim_dclk_eg_ent_t) meg = AINIT;
   const uint32_t old_ng = mgr->dclk_orig_ngroups;
   uint32_t *old_rnet LOCAL = xmalloc_array(MAX(old_ng, 1u), sizeof(uint32_t));
   uint32_t *old_rbit LOCAL = xmalloc_array(MAX(old_ng, 1u), sizeof(uint32_t));
   uint32_t *old_redge LOCAL = xmalloc_array(MAX(old_ng, 1u), sizeof(uint32_t));
   for (uint32_t og = 0; og < old_ng; og++) {
      const svsim_egroup_t *eg = &(mgr->dclk_orig_groups[og]);
      uint32_t rnet = eg->net, rbit = eg->bit, redge = eg->edge;
      if (mgr->dclk_flag[rnet]) {
         const svsim_dclk_ent_t *de = &(mgr->dclk_ents[dclk_idx[rnet]]);
         rnet = de->root;
         if (de->pol) {
            if (redge == SVSIM_EDGE_POS)
               redge = SVSIM_EDGE_NEG;
            else if (redge == SVSIM_EDGE_NEG)
               redge = SVSIM_EDGE_POS;
         }
      }
      old_rnet[og] = rnet;
      old_rbit[og] = rbit;
      old_redge[og] = redge;
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         svsim_dclk_eg_ent_t e = { rnet, rbit, redge, mgr->dclk_orig_ffmem[j], 0 };
         APUSH(meg, e);
      }
      for (uint32_t j = eg->cc_lo; j < eg->cc_hi; j++) {
         svsim_dclk_eg_ent_t e = { rnet, rbit, redge, mgr->dclk_orig_ccmem[j], 1 };
         APUSH(meg, e);
      }
   }

   if (meg.count > 1) {
      qsort(meg.items, meg.count, sizeof(svsim_dclk_eg_ent_t),
            svsim_dclk_eg_cmp);
      uint32_t out = 1;
      for (uint32_t i = 1; i < meg.count; i++) {
         const svsim_dclk_eg_ent_t *a = &(meg.items[out - 1]);
         const svsim_dclk_eg_ent_t *b = &(meg.items[i]);
         if (a->net != b->net || a->bit != b->bit || a->edge != b->edge
             || a->is_cc != b->is_cc || a->id != b->id)
            meg.items[out++] = *b;
      }
      meg.count = out;
   }

   uint32_t nff_ents = 0, ncc_ents = 0;
   for (uint32_t i = 0; i < meg.count; i++) {
      if (meg.items[i].is_cc)
         ncc_ents++;
      else
         nff_ents++;
   }

   svsim_egroup_t *new_groups = xcalloc_array(MAX(meg.count, 1u),
                                              sizeof(svsim_egroup_t));
   uint32_t *new_ffmem = xmalloc_array(MAX(nff_ents, 1u), sizeof(uint32_t));
   uint32_t *new_ccmem = ncc_ents > 0
      ? xmalloc_array(ncc_ents, sizeof(uint32_t)) : NULL;
   uint32_t *new_ng = xmalloc_array(MAX(meg.count, 1u), sizeof(uint32_t));

   uint32_t ng = 0, ff_pos = 0, cc_pos = 0;
   for (uint32_t i = 0; i < meg.count; i++) {
      if (i == 0 || meg.items[i].net != meg.items[i - 1].net
          || meg.items[i].bit != meg.items[i - 1].bit
          || meg.items[i].edge != meg.items[i - 1].edge) {
         svsim_egroup_t *eg = &(new_groups[ng++]);
         eg->net = meg.items[i].net;
         eg->bit = meg.items[i].bit;
         eg->edge = meg.items[i].edge;
         eg->mem_lo = ff_pos;
         eg->mem_hi = ff_pos;
         eg->cc_lo = cc_pos;
         eg->cc_hi = cc_pos;
         eg->cc_active_hi = cc_pos;
      }
      if (meg.items[i].is_cc) {
         const uint32_t cci = meg.items[i].id;
         const uint32_t pos = cc_pos++;
         new_ccmem[pos] = cci;
         mgr->ccones[cci].eg_idx = ng - 1;
         mgr->ccones[cci].eg_pos = pos;
         mgr->ccones[cci].cc_parked = 0;
         new_groups[ng - 1].cc_hi = cc_pos;
         new_groups[ng - 1].cc_active_hi = cc_pos;
      }
      else {
         new_ffmem[ff_pos++] = meg.items[i].id;
         new_groups[ng - 1].mem_hi = ff_pos;
      }
   }
   ACLEAR(meg);

   mgr->groups = new_groups;
   mgr->ngroups = ng;
   mgr->ffmem = new_ffmem;
   mgr->nffmem = nff_ents;
   mgr->ccmem = new_ccmem;
   mgr->nccmem = ncc_ents;
   mgr->net_groups = new_ng;
   mgr->n_net_groups = ng;

   for (uint32_t g = 0; g < nnets; g++) {
      mgr->hot[g].eg_lo = 0;
      mgr->hot[g].eg_hi = 0;
      mgr->hot[g].flags &= ~SVSIM_NET_EDGES;
   }
   for (uint32_t i = 0; i < ng; i++) {
      new_ng[i] = i | (new_groups[i].edge << SVSIM_NG_SHIFT);
      svsim_hotrec_t *h = &(mgr->hot[new_groups[i].net]);
      if (h->eg_hi == 0)
         h->eg_lo = i;
      h->eg_hi = i + 1;
      h->flags |= SVSIM_NET_EDGES;
   }

   // Build old_group -> new_group map and remap ff[].group[0..1]
   uint32_t *gmap LOCAL = xmalloc_array(MAX(old_ng, 1u), sizeof(uint32_t));
   for (uint32_t og = 0; og < old_ng; og++) {
      const svsim_egroup_t *old_eg = &(mgr->dclk_orig_groups[og]);
      if (old_eg->mem_lo == old_eg->mem_hi
          && old_eg->cc_lo == old_eg->cc_hi) {
         // Pruned empty edge group has no entries in meg/new_groups
         gmap[og] = SVSIM_NONE;
         continue;
      }
      const svsim_hotrec_t *h = &(mgr->hot[old_rnet[og]]);
      uint32_t mapped = SVSIM_NONE;
      for (uint32_t k = h->eg_lo; k < h->eg_hi; k++) {
         const uint32_t gi = SVSIM_NG_GROUP(new_ng[k]);
         if (new_groups[gi].edge == old_redge[og]
             && new_groups[gi].bit == old_rbit[og]) {
            mapped = gi;
            break;
         }
      }
      assert(mapped != SVSIM_NONE);
      gmap[og] = mapped;
   }

   for (uint32_t k = 0; k < mgr->nff; k++) {
      svsim_ffstate_t *fs = &(mgr->ff[k]);
      if (fs->group[0] != SVSIM_NONE)
         fs->group[0] = gmap[fs->group[0]];
      if (fs->group[1] != SVSIM_NONE && !(fs->group[1] & SVSIM_EG_EXTRA)) {
         const uint32_t g1 = gmap[fs->group[1]];
         fs->group[1] = (g1 == fs->group[0]) ? SVSIM_NONE : g1;
      }
   }
   if (mgr->n_ff_extra > 0) {
      const uint32_t nent = mgr->ff_extra_lo[mgr->n_ff_extra];
      for (uint32_t p = 0; p < nent; p++)
         mgr->ff_extra_eg[p].group = gmap[mgr->ff_extra_eg[p].group];
   }

   for (uint32_t i = 0; i < ng; i++) {
      svsim_egroup_t *eg = &(new_groups[i]);
      uint32_t na = 0;
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         if (mgr->ff_armed[new_ffmem[j] - ncomb])
            na++;
      }
      eg->narmed = na;
   }

   // Remove merged derived-clock cones from their source nets' fanout slices
   uint8_t *src_touched LOCAL = xcalloc_array(MAX(nnets, 1u), sizeof(uint8_t));
   for (uint32_t i = 0; i < mgr->ndclk; i++) {
      const svsim_dclk_ent_t *de = &(mgr->dclk_ents[i]);
      if (!(mgr->disp[de->cone].flags & SVSIM_CF_COPY))
         src_touched[de->src] = 1;
   }
   for (uint32_t s = 0; s < nnets; s++) {
      if (!src_touched[s])
         continue;
      uint32_t out = mgr->nets[s].fan_lo;
      const uint32_t old_fan_hi = mgr->hot[s].fan_hi;
      const uint32_t old_ff_hi = mgr->hot[s].ff_hi;
      for (uint32_t k = out; k < old_fan_hi; k++) {
         const uint32_t cid = mgr->fan[k] & ~SVSIM_FAN_PROC;
         if (!mgr->dclk_cone[cid])
            mgr->fan[out++] = mgr->fan[k];
      }
      const uint32_t new_fan_hi = out;
      for (uint32_t k = old_fan_hi; k < old_ff_hi; k++)
         mgr->fan[out++] = mgr->fan[k];
      mgr->hot[s].fan_hi = new_fan_hi;
      mgr->hot[s].ff_hi = out;
   }

   if (mgr->dclk_slab_orig) {
      mgr->dclk_new_groups = new_groups;
      mgr->dclk_new_ffmem = new_ffmem;
      mgr->dclk_new_net_groups = new_ng;
   }

   // Sync last_clk on root nets that newly gained SVSIM_NET_EDGES
   for (uint32_t i = 0; i < mgr->ndclk; i++) {
      const uint32_t r = mgr->dclk_ents[i].root;
      if (mgr->dclk_orig_eg_range[2 * r] == mgr->dclk_orig_eg_range[2 * r + 1])
         mgr->hot[r].last_clk = svsim_edge_bit0(mgr, r);
   }

   free(mgr->eg_armed);
   free(mgr->ff_eg_bit);
   mgr->eg_armed = NULL;
   mgr->ff_eg_bit = NULL;
   svsim_build_armed_bits(mgr);

   svsim_build_fanw(mgr);
   if (mgr->dclk_slab_orig)
      mgr->dclk_new_fanw = mgr->fanw;

   if (had_edge_fwd) {
      // Re-enable edge_fwd on the merged groups so quiet copies (e.g. clock
      // buffers on RTL designs) stay quiet, then rebuild LUTs/FFLUTs/val1.
      free(mgr->own_eg);
      mgr->own_eg = NULL;
      if (!mgr->dclk_slab_orig) {
         free(mgr->own_groups);
         free(mgr->fwd_qhi);
      }
      mgr->own_groups = NULL;
      mgr->n_own_groups = 0;
      mgr->fwd_qhi = NULL;
      mgr->n_quiet = 0;
      for (uint32_t i = 0; i < mgr->fwd_lo[nnets]; i++)
         mgr->fwd[i].quiet = 0;
      svsim_build_edge_fwd(mgr);
      if (mgr->dclk_slab_orig && mgr->edge_fwd) {
         mgr->dclk_new_fwd_qhi = mgr->fwd_qhi;
         mgr->dclk_new_efwd_groups = mgr->net_groups;
      }

      svsim_aligned_free(mgr->luts);          mgr->luts = NULL;
      free(mgr->lut_raw_g);     mgr->lut_raw_g = NULL;
      free(mgr->disp_lut);      mgr->disp_lut = NULL;
      free(mgr->lut_mask);      mgr->lut_mask = NULL;
      mgr->nluts = 0;
      mgr->luts_fast_flags = 0;
      svsim_aligned_free(mgr->ffluts);        mgr->ffluts = NULL;
      free(mgr->ff_lut);        mgr->ff_lut = NULL;
      free(mgr->fflut_k);       mgr->fflut_k = NULL;
      mgr->nffluts = 0;
      mgr->nffluts_dly = 0;
      free(mgr->val1);          mgr->val1 = NULL;
      free(mgr->v1_only_nets);  mgr->v1_only_nets = NULL;
      free(mgr->v1_dirty_luts); mgr->v1_dirty_luts = NULL;
      mgr->nv1_only = 0;
      mgr->nv1_dirty = 0;
      mgr->val1_dirty = false;
      svsim_build_luts(mgr);
      svsim_build_ffluts(mgr);
      svsim_build_val1(mgr);
      svsim_sync_val1_all(mgr);
   }
   else if (mgr->nluts > 0 && mgr->luts_fast_flags) {
      // Root nets that newly gained SVSIM_NET_EDGES and source nets whose
      // fanout slices changed can no longer use V1_ONLY / INLINE_MARK LUT
      // fast paths (which skip arena writes and svsim_edge_test).
      svsim_flush_val1_to_arena(mgr);
      uint8_t *lut_bad LOCAL = xcalloc_array(MAX(nnets, 1u), sizeof(uint8_t));
      for (uint32_t i = 0; i < mgr->ndclk; i++) {
         lut_bad[mgr->dclk_ents[i].root] = 1;
         lut_bad[mgr->dclk_ents[i].src] = 1;
      }
      for (uint32_t li = 0; li < mgr->nluts; li++) {
         svsim_lut_t *lut = &(mgr->luts[li]);
         if ((lut->flags & (SVSIM_LUT_V1_ONLY | SVSIM_LUT_INLINE_MARK))
             && (lut_bad[lut->out_g] || lut_bad[mgr->lut_raw_g[li]])) {
            if (lut->flags & SVSIM_LUT_INLINE_MARK)
               lut->u.tab_b = 0;
            lut->flags &= ~(SVSIM_LUT_V1_ONLY | SVSIM_LUT_INLINE_MARK);
         }
      }
   }

   if (mgr->nluts > 0) {
      for (uint32_t i = 0; i < mgr->ndclk; i++) {
         const uint32_t c = mgr->dclk_ents[i].cone;
         mgr->disp[c].lut = 0;
         if (mgr->lut_mask != NULL)
            mgr->lut_mask[c >> 6] &= ~(UINT64_C(1) << (c & 63));
      }
   }

   for (uint32_t g = 0; g < nnets; g++)
      svsim_mtab_update(mgr, g);

   mgr->dclk_active = true;
}

// A copy the runtime makes (svsim_forward) is quiet when nothing but its
// edge groups looks at it: no cone reads it, the kernel does not observe
// it, it is not forced.  It then shares the storage of its source (only
// the runtime reads it: its copy cone, which still writes its own storage
// at time zero, stores the same value), and the edge test of the source
// triggers its groups as well (the copy has the same edges); the groups
// of a net become its own and those of its quiet copies, recursively.
// Turned off for good by svsim_edge_fwd_off.
static void svsim_build_edge_fwd(rt_svsim_mgr_t *mgr)
{
   const uint32_t nnets = mgr->nnets;
   if (mgr->fwd == NULL || mgr->fwd_lo[nnets] == 0 || !mgr->arm_on)
      return;

   const uint32_t loud = (SVSIM_NET_SLOW & ~(SVSIM_NET_EDGES | SVSIM_NET_FWD))
      | SVSIM_NET_KOBS | SVSIM_NET_WATCHED;
   bool any = false;
   for (uint32_t i = 0; i < mgr->fwd_lo[nnets]; i++) {
      const uint32_t d = mgr->fwd[i].net;
      const svsim_hotrec_t *h = &(mgr->hot[d]);
      if (!(h->flags & loud) && h->fw_lo == h->fw_hi
          && h->fan_hi == h->ff_hi) {
         mgr->fwd[i].quiet = 1;
         mgr->n_quiet++;
         any = true;
      }
   }
   if (!any)
      return;

   mgr->own_eg = xmalloc_array(2 * (size_t)MAX(nnets, 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++) {
      mgr->own_eg[2 * g] = mgr->hot[g].eg_lo;
      mgr->own_eg[2 * g + 1] = mgr->hot[g].eg_hi;
   }

   // Groups of g and its quiet copies, depth first
   A(uint32_t) merged = AINIT;
   u32_list_t stack = AINIT;
   for (uint32_t g = 0; g < nnets; g++) {
      const uint32_t lo = merged.count;
      APUSH(stack, g);
      while (stack.count > 0) {
         const uint32_t n = stack.items[--stack.count];
         for (uint32_t k = mgr->own_eg[2 * n]; k < mgr->own_eg[2 * n + 1]; k++)
            APUSH(merged, mgr->net_groups[k]);
         for (uint32_t i = mgr->fwd_lo[n]; i < mgr->fwd_lo[n + 1]; i++) {
            if (mgr->fwd[i].quiet)
               APUSH(stack, mgr->fwd[i].net);
         }
      }
      mgr->hot[g].eg_lo = lo;
      mgr->hot[g].eg_hi = merged.count;
      if (merged.count > lo)
         mgr->hot[g].flags |= SVSIM_NET_EDGES;
   }

   for (uint32_t i = 0; i < mgr->fwd_lo[nnets]; i++) {
      if (mgr->fwd[i].quiet)
         mgr->hot[mgr->fwd[i].net].flags |= SVSIM_NET_FWDQ;
   }

   // The copies of each net in the order: not quiet, quiet with copies of
   // their own, quiet; svsim_forward visits the first two kinds
   mgr->fwd_qhi = xmalloc_array(MAX(nnets, 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nnets; g++) {
      const uint32_t lo = mgr->fwd_lo[g], hi = mgr->fwd_lo[g + 1];
      uint32_t out = lo;
      for (int pass = 0; pass < 3; pass++) {
         for (uint32_t i = out; i < hi; i++) {
            const svsim_fwd_t f = mgr->fwd[i];
            const bool sub = !!(mgr->hot[f.net].flags & SVSIM_NET_FWD);
            const int kind = !f.quiet ? 0 : sub ? 1 : 2;
            if (kind == pass) {
               mgr->fwd[i] = mgr->fwd[out];
               mgr->fwd[out++] = f;
            }
         }
         if (pass == 1)
            mgr->fwd_qhi[g] = out;
      }
   }

   // Quiet copies share the storage of the first net up their chain that
   // is not quiet: top down from each such net
   for (uint32_t g = 0; g < nnets; g++) {
      if (mgr->hot[g].flags & SVSIM_NET_FWDQ)
         continue;
      APUSH(stack, g);
      while (stack.count > 0) {
         const uint32_t n = stack.items[--stack.count];
         for (uint32_t i = mgr->fwd_lo[n]; i < mgr->fwd_lo[n + 1]; i++) {
            if (mgr->fwd[i].quiet) {
               mgr->hot[mgr->fwd[i].net].a_off = mgr->hot[g].a_off;
               APUSH(stack, mgr->fwd[i].net);
            }
         }
      }
   }
   ACLEAR(stack);

   mgr->own_groups = mgr->net_groups;
   mgr->n_own_groups = mgr->n_net_groups;
   mgr->net_groups = merged.items;   // Ownership moves
   mgr->n_net_groups = merged.count;
   mgr->edge_fwd = true;
   for (uint32_t g = 0; g < nnets; g++)
      svsim_mtab_update(mgr, g);
}

static bool svsim_mem_plan_hier_write(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_plan_t *plan = svsim_plan_current();
   if (plan == NULL)
      return false;

   const svsim_net_t *n = &(mgr->nets[g]);
   if (n->inst >= mgr->insts.count)
      return false;

   const svsim_inst_t *inst = &(mgr->insts.items[n->inst]);
   if (inst->scope == NULL || inst->scope->where == NULL)
      return false;

   tree_t block = inst->scope->where;
   if (tree_kind(block) != T_BLOCK || tree_decls(block) == 0)
      return false;
   tree_t hier = tree_decl(block, 0);
   if (tree_kind(hier) != T_HIER || tree_kind(tree_ref(hier)) != T_VERILOG)
      return false;

   vlog_node_t body = tree_vlog(tree_ref(hier));
   const svsim_desc_t *d = &(inst->mod->desc);
   if (n->local >= d->hdr->nnets)
      return false;

   const uint32_t di = d->nets[n->local].decl;
   if (di == SVSIM_NONE || di >= (uint32_t)vlog_decls(body))
      return false;

   return svsim_plan_has_hier_write(plan, block, vlog_decl(body, di));
}

// Check whether a large memory's kernel signal still holds its uniform
// single-byte initial fill value (x_init_signal).  When it does, return
// true with *fill_out set so rt_svsim_reset can fill svsim's own arena
// directly; and on Linux, when nothing outside svsim is planned to observe
// the signal, release its kernel pages back to the OS with MADV_DONTNEED.
static bool svsim_mem_init_and_release(rt_svsim_mgr_t *mgr, uint32_t g,
                                       uint8_t *fill_out)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   rt_signal_t *sig = n->sig;
   const uint32_t avoid = SVSIM_NET_PUB | SVSIM_NET_GLITCH | SVSIM_NET_INPUT
      | SVSIM_NET_KOBS | SVSIM_NET_WATCHED | SVSIM_NET_FORCED
      | SVSIM_NET_MEMREL;
   if (n->nelems < 2 || sig == NULL || !h->written || n->sig_off != 0
       || (h->flags & avoid) || mgr->model == NULL
       || (sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC))
       || (size_t)h->width * n->nelems != sig->shared.size
       || 3 * (size_t)sig->shared.size < rt_island_mem_release_min()
       || mgr->sig_next[g] != 0
       || (uintptr_t)hash_get(mgr->sig_map, sig) != g + 1)
      return false;

   uint32_t esz;
   uint64_t fill;
   if (!model_signal_init_fill(mgr->model, sig, &esz, &fill) || esz != 1)
      return false;

   const uint8_t fb = (uint8_t)(fill & 0xff);
   const size_t size = sig->shared.size;
   const bool pristine = sig->n_nexus == 1
      && sig->nexus.n_sources == 0
      && sig->nexus.last_event == TIME_HIGH
      && !(sig->nexus.flags & (NET_F_FORCED | NET_F_EFFECTIVE));
   if (sig->shared.data[0] != fb)
      return false;
   if (!pristine
       && memcmp(sig->shared.data, sig->shared.data + 1, size - 1) != 0)
      return false;

   *fill_out = fb;

#ifdef __linux__
   // Skip releasing pages when the access plan already knows a procedural
   // hierarchical assignment (e.g. a testbench RAM loader) will immediately
   // bind and re-fault the entire memory at time zero.
   if (!svsim_mem_plan_hier_write(mgr, g)
       && (pristine || (sig->shared.flags & SIG_F_LAZY_DRIVING)
           || memcmp(sig->shared.data, sig->shared.data + 1,
                     3 * size - 1) == 0)) {
      const size_t pagesz = 4096;
      const uintptr_t lo = (uintptr_t)sig->shared.data;
      const uintptr_t hi = lo + 3 * size;
      uint8_t *start =
         (uint8_t *)((lo + pagesz - 1) & ~(uintptr_t)(pagesz - 1));
      uint8_t *end = (uint8_t *)(hi & ~(uintptr_t)(pagesz - 1));
      if (end > start + pagesz
          && madvise(start, end - start, MADV_DONTNEED) == 0) {
         const svsim_memrel_t r = {
            .net  = g,
            .base = start,
            .len  = end - start,
            .fill = fb,
         };
         APUSH(mgr->memrel, r);
         mgr->hot[g].flags |= SVSIM_NET_MEMREL;
      }
   }
#endif
   return true;
}

static void svsim_mem_unrelease(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (likely(!(mgr->hot[g].flags & SVSIM_NET_MEMREL)))
      return;
   mgr->hot[g].flags &= ~SVSIM_NET_MEMREL;
   rt_signal_t *sig = mgr->nets[g].sig;
   const bool lazy_drv = sig != NULL
      && (sig->shared.flags & SIG_F_LAZY_DRIVING) != 0;
   for (unsigned i = 0; i < mgr->memrel.count; i++) {
      svsim_memrel_t *r = &(mgr->memrel.items[i]);
      if (r->net == g && r->base != NULL) {
         size_t len = r->len;
         if (lazy_drv) {
            uint8_t *eff_end = sig->shared.data + sig->shared.size;
            if (r->base >= eff_end)
               len = 0;
            else if (r->base + len > eff_end)
               len = (size_t)(eff_end - r->base);
         }
         if (len > 0)
            memset(r->base, r->fill, len);
         r->base = NULL;
      }
   }
}

static void svsim_mem_unrelease_sig(rt_svsim_mgr_t *mgr, rt_signal_t *sig)
{
   FOR_SIG_NETS(mgr, sig, g)
      svsim_mem_unrelease(mgr, g);
}

void rt_svsim_mem_unrelease(rt_model_t *m, rt_signal_t *sig)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr != NULL && mgr->sig_map != NULL && mgr->memrel.count > 0)
      svsim_mem_unrelease_sig(mgr, sig);
}

// Pack the hot runtime metadata tables into a single contiguous slab
// (2 MB huge-page backed when >= SVSIM_ARENA_HP_MIN) so per-cycle table
// lookups do not scatter across 4 KB heap pages.
static void svsim_pack_meta_slab(rt_svsim_mgr_t *mgr)
{
   assert(mgr->meta_slab == NULL);

   const uint32_t nnets = mgr->nnets;
   const uint32_t ncones = mgr->ncones;
   const uint32_t nff = mgr->nff;
   const uint32_t l0_nw = MAX(mgr->l0.nw, 1u);
   const uint32_t l0_ns = MAX((mgr->l0.nw + 63u) / 64u, 1u);

   size_t total_inst_mems = 0;
   size_t total_inst_nets = 0;
   size_t sz_ictx = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_header_t *h = inst->mod->desc.hdr;
      total_inst_mems += h->nmems;
      total_inst_nets += MAX(h->nnets, 1u);
      if (inst->own_ctx)
         sz_ictx += ALIGN_UP(svsim_ctx_bytes(h->nports), 64);
   }

   const size_t sz_hot   = (size_t)MAX(nnets, 1u) * sizeof(svsim_hotrec_t);
   const size_t sz_nets  = (size_t)MAX(nnets, 1u) * sizeof(svsim_net_t);
   const size_t sz_sdlo  = mgr->slink_dn_lo != NULL
      ? (size_t)(nnets + 1u) * sizeof(uint32_t) : 0;
   const size_t sz_sd    = mgr->slink_dn != NULL
      ? (size_t)MAX(mgr->nslink_dn, 1u) * sizeof(svsim_slink_t) : 0;
   const size_t sz_sdp   = mgr->slink_dn_par != NULL
      ? (size_t)MAX(mgr->nslink_dn_par, 1u) * sizeof(svsim_slink_par_t) : 0;
   const size_t sz_sdw   = mgr->slink_dn_words != NULL
      ? (size_t)MAX(mgr->nslink_dn_words, 1u) * sizeof(svsim_slink_word_t) : 0;
   const size_t sz_sdu1  = mgr->slink_dn_u1 != NULL
      ? (size_t)mgr->nslink_dn_u1 * sizeof(uint32_t) : 0;
   const size_t sz_sdprv = mgr->slink_dn_prev != NULL
      ? (size_t)MAX(mgr->nslink_dn_prev, 1u) * sizeof(uint64_t) : 0;
   const size_t sz_sulo  = mgr->slink_up_lo != NULL
      ? (size_t)(nnets + 1u) * sizeof(uint32_t) : 0;
   const size_t sz_su    = mgr->slink_up != NULL
      ? (size_t)MAX(mgr->nslink_up, 1u) * sizeof(svsim_slink_t) : 0;
   const size_t sz_disp  = (size_t)MAX(ncones, 1u) * sizeof(svsim_disp_t);
   const size_t sz_ff    = (size_t)MAX(nff, 1u) * sizeof(svsim_ffstate_t);
   const size_t sz_ffarm = (size_t)MAX(nff, 1u) * sizeof(uint8_t);
   const size_t sz_mtab  = (size_t)MAX(mgr->nmtab, 1u) * sizeof(svsim_mtab_t);
   const size_t sz_fan   = (size_t)MAX(mgr->nfan, 1u) * sizeof(uint32_t);
   const size_t sz_fanw  = mgr->fanw != NULL
      ? (size_t)mgr->nfanw * sizeof(svsim_fanw_t) : 0;
   const size_t sz_l0w   = SVSIM_L0_HDR_OFF + (size_t)l0_nw * sizeof(uint64_t);
   const size_t sz_l0s   = (size_t)l0_ns * sizeof(uint64_t);
   const size_t sz_grp   = (size_t)MAX(mgr->ngroups, 1u)
      * sizeof(svsim_egroup_t);
   const size_t sz_ffmem = (size_t)MAX(mgr->nffmem, 1u) * sizeof(uint32_t);
   const size_t sz_ngrp  = mgr->net_groups != NULL
      ? (size_t)MAX(mgr->n_net_groups, 1u) * sizeof(uint32_t) : 0;
   const size_t sz_ogrp  = mgr->own_groups != NULL
      ? (size_t)MAX(mgr->n_own_groups, 1u) * sizeof(uint32_t) : 0;
   const size_t sz_flo   = (size_t)(nnets + 1u) * sizeof(uint32_t);
   const size_t sz_fwd   = mgr->fwd != NULL
      ? (size_t)MAX(mgr->fwd_lo[nnets], 1u) * sizeof(svsim_fwd_t) : 0;
   const size_t sz_fqhi  = mgr->fwd_qhi != NULL
      ? (size_t)MAX(nnets, 1u) * sizeof(uint32_t) : 0;
   const size_t sz_mems  = (size_t)MAX(mgr->nmems, 1u) * sizeof(svsim_mem_t);
   const size_t sz_imems = total_inst_mems * sizeof(svsim_mem_slot_t);
   const size_t sz_inets = total_inst_nets * sizeof(uint32_t);

   size_t total = 0;
#define ADD_SLICE(sz) do { if ((sz) > 0) total += ALIGN_UP((sz), 64); } while (0)
   ADD_SLICE(sz_hot);
   ADD_SLICE(sz_nets);
   ADD_SLICE(sz_sdlo);
   ADD_SLICE(sz_sd);
   ADD_SLICE(sz_sdp);
   ADD_SLICE(sz_sdw);
   ADD_SLICE(sz_sdu1);
   ADD_SLICE(sz_sdprv);
   ADD_SLICE(sz_sulo);
   ADD_SLICE(sz_su);
   ADD_SLICE(sz_disp);
   ADD_SLICE(sz_ff);
   ADD_SLICE(sz_ffarm);
   ADD_SLICE(sz_mtab);
   ADD_SLICE(sz_fan);
   ADD_SLICE(sz_fanw);
   ADD_SLICE(sz_l0w);
   ADD_SLICE(sz_l0s);
   ADD_SLICE(sz_grp);
   ADD_SLICE(sz_ffmem);
   ADD_SLICE(sz_ngrp);
   ADD_SLICE(sz_ogrp);
   ADD_SLICE(sz_flo);
   ADD_SLICE(sz_fwd);
   ADD_SLICE(sz_fqhi);
   ADD_SLICE(sz_mems);
   ADD_SLICE(sz_imems);
   ADD_SLICE(sz_inets);
   ADD_SLICE(sz_ictx);
#undef ADD_SLICE

   uint8_t *slab = svsim_alloc_arena(total + 63, SVSIM_ARENA_HP_MIN,
                                     &mgr->meta_mmap_bytes);
   mgr->meta_slab = slab;
   uint8_t *base = (uint8_t *)ALIGN_UP((uintptr_t)slab, 64);
   size_t off = 0;

#define MOVE_SLICE_F(ptr, sz, freefn) do {                       \
      if ((sz) > 0) {                                             \
         void *dst_ = base + off;                                 \
         memcpy(dst_, (ptr), (sz));                               \
         freefn(ptr);                                             \
         (ptr) = dst_;                                            \
         off += ALIGN_UP((sz), 64);                               \
      }                                                           \
   } while (0)
#define MOVE_SLICE(ptr, sz) MOVE_SLICE_F(ptr, sz, free)

   // hot comes from svsim_aligned_alloc, which free cannot release on Windows
   MOVE_SLICE_F(mgr->hot, sz_hot, svsim_aligned_free);
   MOVE_SLICE(mgr->nets, sz_nets);
   MOVE_SLICE(mgr->slink_dn_lo, sz_sdlo);
   MOVE_SLICE(mgr->slink_dn, sz_sd);
   MOVE_SLICE(mgr->slink_dn_par, sz_sdp);
   MOVE_SLICE(mgr->slink_dn_words, sz_sdw);
   MOVE_SLICE(mgr->slink_dn_u1, sz_sdu1);
   MOVE_SLICE(mgr->slink_dn_prev, sz_sdprv);
   MOVE_SLICE(mgr->slink_up_lo, sz_sulo);
   MOVE_SLICE(mgr->slink_up, sz_su);
   MOVE_SLICE(mgr->disp, sz_disp);
   MOVE_SLICE(mgr->ff, sz_ff);
   MOVE_SLICE(mgr->ff_armed, sz_ffarm);
   MOVE_SLICE(mgr->mtab, sz_mtab);
   MOVE_SLICE(mgr->fan, sz_fan);
   MOVE_SLICE(mgr->fanw, sz_fanw);
   {
      // l0 header sits SVSIM_L0_HDR_OFF bytes immediately before l0.w
      uint8_t *l0_dst = base + off;
      memcpy(l0_dst, mgr->l0.hdr, sz_l0w);
      free(mgr->l0.raw);
      mgr->l0.raw = NULL;
      mgr->l0.hdr = (svsim_l0_hdr_t *)l0_dst;
      mgr->l0.w   = (uint64_t *)(l0_dst + SVSIM_L0_HDR_OFF);
      off += ALIGN_UP(sz_l0w, 64);
   }
   MOVE_SLICE(mgr->l0.s, sz_l0s);
   mgr->l0.hdr->s = mgr->l0.s;
   svsim_update_mark_slow(mgr);
   MOVE_SLICE(mgr->groups, sz_grp);
   MOVE_SLICE(mgr->ffmem, sz_ffmem);
   MOVE_SLICE(mgr->net_groups, sz_ngrp);
   MOVE_SLICE(mgr->own_groups, sz_ogrp);
   MOVE_SLICE(mgr->fwd_lo, sz_flo);
   MOVE_SLICE(mgr->fwd, sz_fwd);
   MOVE_SLICE(mgr->fwd_qhi, sz_fqhi);
   MOVE_SLICE(mgr->mems, sz_mems);
#undef MOVE_SLICE
#undef MOVE_SLICE_F

   svsim_mem_slot_t *imems = sz_imems > 0
      ? (svsim_mem_slot_t *)(base + off) : NULL;
   if (sz_imems > 0)
      off += ALIGN_UP(sz_imems, 64);

   uint32_t *inets = sz_inets > 0 ? (uint32_t *)(base + off) : NULL;
   if (sz_inets > 0)
      off += ALIGN_UP(sz_inets, 64);

   uint8_t *ictx = sz_ictx > 0 ? base + off : NULL;
   if (sz_ictx > 0)
      off += ALIGN_UP(sz_ictx, 64);
   assert(off == total);

   uint32_t mtab_base = 0;
   size_t mem_pos = 0, net_pos = 0, ctx_pos = 0;
   for (unsigned i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      svsim_inst_ctx_t *ctx = inst->ctx;
      const svsim_desc_header_t *h = inst->mod->desc.hdr;

      if (inst->own_ctx) {
         const size_t csz = svsim_ctx_bytes(h->nports);
         svsim_inst_ctx_t *dst = (svsim_inst_ctx_t *)(ictx + ctx_pos);
         memcpy(dst, ctx, csz);
         free(dst->slots);
         dst->slots = NULL;
         free(ctx);
         inst->ctx = ctx = dst;
         ctx_pos += ALIGN_UP(csz, 64);
      }

      ctx->marks = mgr->mtab + mtab_base;
      mtab_base += h->nnets;

      ctx->dirty_rel = (char *)mgr->l0.w - (char *)ctx;

      if (h->nmems > 0) {
         svsim_mem_slot_t *dst = imems + mem_pos;
         memcpy(dst, ctx->mems, (size_t)h->nmems * sizeof(svsim_mem_slot_t));
         free(ctx->mems);
         ctx->mems = dst;
         mem_pos += h->nmems;
      }

      const uint32_t ncnt = MAX(h->nnets, 1u);
      uint32_t *ndst = inets + net_pos;
      memcpy(ndst, inst->net_ids, (size_t)ncnt * sizeof(uint32_t));
      free(inst->net_ids);
      inst->net_ids = ndst;
      ctx->net_ids = ndst;
      net_pos += ncnt;
   }
   assert(mem_pos == total_inst_mems);
   assert(net_pos == total_inst_nets);
   assert(ctx_pos == sz_ictx);

   for (uint32_t id = 0; id < ncones; id++) {
      svsim_disp_t *e = &(mgr->disp[id]);
      e->ctx = mgr->insts.items[mgr->cone_inst[id]].ctx;
      if (e->fn == svsim_jit_chunk)
         svsim_try_resolve_disp(e);
   }
}

static void svsim_refresh_sampled_ptrs(rt_svsim_mgr_t *mgr)
{
   for (uint32_t i = 0; i < mgr->n_sampled_copies; i++) {
      svsim_sampled_copy_t *sc = &(mgr->sampled_copies[i]);
      sc->src_a = net_a(mgr, sc->net);
      sc->src_b = net_b(mgr, sc->net);
   }
}

static bool svsim_init_ccone_hists_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                         void *arg)
{
   (void)m;
   (void)arg;
   for (uint32_t i = 0; i < mgr->nccones; i++) {
      svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
      if (!(cc->flags & SVSIM_CCF_HAS_HIST) || cc->hist_buf == NULL)
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[cc->inst]);
      svsim_jit_fn_t *jf = &(inst->mod->ccone_hist_fn[cc->local]);
      if (jf->jit == NULL)
         continue;
      jit_scalar_t *args = svsim_batch_args;
      args[0].pointer = inst->ctx->inst;
      args[1].pointer = inst->ccone_shadow;
      args[2].pointer = cc->hist_buf;
      (void)svsim_call_jit_fn(jf, args);
   }
   return true;
}

static void svsim_read_scalar_sig(const rt_signal_t *sig, uint32_t width,
                                  uint32_t nwords, bool two_state,
                                  uint64_t *a, uint64_t *b)
{
   memset(a, 0, (size_t)nwords * sizeof(uint64_t));
   memset(b, 0, (size_t)nwords * sizeof(uint64_t));

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63) / 64;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const uint64_t *src_a = (const uint64_t *)sig->shared.data;
      const uint64_t *src_b = is4 ? src_a + sig_nw : NULL;
      const uint32_t nw = MIN(nwords, sig_nw);
      memcpy(a, src_a, (size_t)nw * sizeof(uint64_t));
      if (src_b != NULL) {
         if (two_state) {
            for (uint32_t w = 0; w < nw; w++)
               a[w] &= ~src_b[w];
         }
         else
            memcpy(b, src_b, (size_t)nw * sizeof(uint64_t));
      }
      const uint64_t tm = top_mask(width);
      a[nwords - 1] &= tm;
      b[nwords - 1] &= tm;
      return;
   }

   static const uint8_t std_map[9] = { 3, 3, 0, 1, 2, 3, 0, 1, 3 };
   const bool is_std = !!(sig->shared.flags & SIG_F_STD_LOGIC);
   const uint32_t cnt = MIN(width, sig->shared.size);
   const uint8_t *src = sig->shared.data;
   for (uint32_t i = 0; i < cnt; i++) {
      uint8_t v = src[i];
      v = is_std ? (v < 9 ? std_map[v] : 3) : (v & 3);
      if (two_state && (v & 2))
         v = 0;
      const uint32_t dbit = cnt - 1 - i;
      const uint32_t dw = dbit / 64;
      a[dw] |= (uint64_t)(v & 1) << (dbit & 63);
      b[dw] |= (uint64_t)(v >> 1) << (dbit & 63);
   }
}

static void svsim_reset_ccones(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   mgr->shadow_step = 0;
   mgr->shadow_full_sync = true;
   for (unsigned i = 0; i < mgr->shadow_dirty.count; i++)
      mgr->samp_dirty[mgr->shadow_dirty.items[i]] = 0;
   mgr->shadow_dirty.count = 0;
   mgr->ccone_pend.count = 0;
   mgr->ccone_eg_pend.count = 0;
   mgr->ccone_inline_pend.count = 0;
   mgr->cc_dis_dirty.count = 0;
   mgr->ccone_wakes.count = 0;

   for (uint32_t i = 0; i < mgr->n_sampled_copies; i++) {
      svsim_sampled_copy_t *sc = &(mgr->sampled_copies[i]);
      if (sc->samp_sig != NULL) {
         svsim_read_scalar_sig(sc->samp_sig, sc->width, sc->nwords,
                               sc->two_state, sc->dst_a, sc->dst_b);
      }
      else if (sc->is_port) {
         if (sc->two_state) {
            memset(sc->dst_a, 0, (size_t)sc->nwords * sizeof(uint64_t));
            memset(sc->dst_b, 0, (size_t)sc->nwords * sizeof(uint64_t));
         }
         else {
            const uint64_t tm = top_mask(sc->width);
            for (uint32_t w = 0; w < sc->nwords; w++) {
               const uint64_t msk = (w == sc->nwords - 1) ? tm : ~UINT64_C(0);
               sc->dst_a[w] = msk;
               sc->dst_b[w] = msk;
            }
         }
      }
      else {
         memcpy(sc->dst_a, sc->src_a, (size_t)sc->nwords * sizeof(uint64_t));
         memcpy(sc->dst_b, sc->src_b, (size_t)sc->nwords * sizeof(uint64_t));
      }
   }

   for (uint32_t g = 0; g < mgr->ngroups; g++) {
      mgr->groups[g].cc_active_hi = mgr->groups[g].cc_hi;
      mgr->groups[g].pend_ticks = 0;
      mgr->groups[g].ticks = 0;
   }

   bool any_hist = false;
   for (uint32_t i = 0; i < mgr->nccones; i++) {
      svsim_ccone_rt_t *cc = &(mgr->ccones[i]);
      cc->last_serial = 0;
      cc->sticky_disable = 0;
      cc->last_quiet = 0;
      cc->inputs_dirty = 1;
      cc->cc_parked = 0;
      cc->park_outcome = SVA_Q_NONE;
      cc->pend_inline_outcome = SVA_Q_NONE;
      cc->pend_inline_ticks = 0;
      cc->in_ccone_pend = 0;
      cc->parked_at_tick = 0;
      cc->hist_rem = cc->hist_depth > 0 ? cc->hist_depth + 1u : 0u;
      cc->dirty_step = -1;
      if ((cc->flags & SVSIM_CCF_HAS_HIST) && cc->hist_buf != NULL)
         any_hist = true;
   }

   if (any_hist && m != NULL)
      (void)svsim_run_guarded(m, mgr, svsim_init_ccone_hists_inner, NULL);

   // Now that hist_init has captured the reset-time $sampled.* initial
   // history, mirror post-init live values into ccone_shadow for step 0
   // (matching $postponed_a's initial 0ms+0 always_comb copy).
   for (uint32_t i = 0; i < mgr->n_sampled_copies; i++)
      svsim_copy_sampled(&(mgr->sampled_copies[i]));
}

// Grow a 64-byte aligned array: the element types are aligned(64) so the
// compiler may use aligned vector moves on them, which malloc/realloc
// (16-byte alignment) does not satisfy
static void *svsim_aligned_grow(void *old, size_t old_n, size_t new_n,
                                size_t size)
{
   void *p = svsim_aligned_alloc(64, new_n * size);
   if (p == NULL)
      fatal("out of memory");
   if (old != NULL) {
      memcpy(p, old, old_n * size);
      svsim_aligned_free(old);
   }
   return p;
}

static bool svsim_net_plan_visible(svsim_plan_t *plan,
                                   const svsim_inst_t *inst, uint32_t local)
{
   if (plan == NULL)
      return true;

   tree_t block = inst->scope != NULL ? inst->scope->where : NULL;
   vlog_node_t body = NULL;
   if (block != NULL && tree_kind(block) == T_BLOCK
       && tree_decls(block) > 0) {
      tree_t hier = tree_decl(block, 0);
      if (tree_kind(hier) == T_HIER
          && tree_kind(tree_ref(hier)) == T_VERILOG)
         body = tree_vlog(tree_ref(hier));
   }
   if (body == NULL)
      return true;

   const svsim_desc_t *d = &inst->mod->desc;
   if (local >= d->hdr->nnets)
      return true;
   const svsim_net_desc_t *nd = &d->nets[local];
   if (nd->decl == SVSIM_NONE || nd->decl >= (uint32_t)vlog_decls(body))
      return true;
   vlog_node_t decl = vlog_decl(body, nd->decl);
   return svsim_plan_level(plan, block, decl, NULL) != ACCESS_NONE;
}

static void svsim_prebuild_luts(rt_svsim_mgr_t *mgr)
{
   if (mgr->cone_supp_mask != NULL)
      return;

   const char *env = getenv("NVC_NO_SVSIM_LUT");
   if (env != NULL && *env != '\0' && *env != '0')
      return;
   if (mgr->ncomb == 0 || mgr->arena == NULL)
      return;

   const char *dce_env = getenv("NVC_SVSIM_NO_LUT_DCE");
   const bool dce_on = !(dce_env != NULL && *dce_env != '\0'
                         && *dce_env != '0');

   mgr->cone_supp_mask = xmalloc_array(MAX(mgr->ncones, 1u),
                                       sizeof(uint64_t));
   for (uint32_t i = 0; i < mgr->ncones; i++)
      mgr->cone_supp_mask[i] = ~UINT64_C(0);

   uint32_t *cids = NULL;
   uint32_t *raws = NULL;
   svsim_lut_t *tmp = NULL;
   uint32_t cap = 0, n = 0;
   svsim_plan_t *plan = svsim_plan_current();

   for (uint32_t id = 0; id < mgr->ncomb; id++) {
      svsim_disp_t *e = &(mgr->disp[id]);
      if (e->snap || e->hold)
         continue;
      if (e->flags & (SVSIM_CF_REPORT | SVSIM_CF_SELF_READ | SVSIM_CF_COPY))
         continue;
      // A cone with an event table keeps its exact evaluator, but its
      // support mask still prunes the reads that cannot change its output
      const bool lut_allowed =
         mgr->sens_mode == NULL || mgr->sens_mode[id] == 0;

      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      if (inst->link)
         continue;
      const svsim_desc_t *desc = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
      if (inst->mod->chunk_fn[cd->chunk] != svsim_jit_chunk)
         continue;
      if (cd->nwrites == 0 || cd->nreads == 0 || cd->nreads > 16)
         continue;

      uint32_t wg[16];
      uint32_t nwg = 0;
      bool bad = false;
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[desc->list[cd->writes + w]];
         if (g == SVSIM_NONE)
            continue;
         bool dup = false;
         for (uint32_t k = 0; k < nwg && !dup; k++)
            dup = wg[k] == g;
         if (dup)
            continue;
         if (nwg >= 16) {
            bad = true;
            break;
         }
         wg[nwg++] = g;
      }
      if (bad || nwg == 0)
         continue;

      uint32_t primary = SVSIM_NONE;
      if (nwg == 1)
         primary = wg[0];
      else {
         unsigned needed = 0;
         for (uint32_t w = 0; w < nwg; w++) {
            const uint32_t g = wg[w];
            const svsim_hotrec_t *gh = &(mgr->hot[g]);
            const svsim_net_t *gn = &(mgr->nets[g]);
            const uint32_t seen = SVSIM_NET_PUB | SVSIM_NET_KOBS
               | SVSIM_NET_WATCHED | SVSIM_NET_FORCED | SVSIM_NET_GLITCH
               | SVSIM_NET_SLOW | SVSIM_NET_FWDQ;
            bool need = (gh->flags & seen) != 0
               || (gh->aux & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC
                              | SVSIM_HAUX_STAGE_DST | SVSIM_HAUX_TCHECK
                              | SVSIM_HAUX_REPLAY_IN)) != 0
               || gh->fan_hi > gn->fan_lo
               || gh->ff_hi > gh->fan_hi
               || svsim_has_sens(mgr, g)
               || (mgr->fwd_lo != NULL && mgr->fwd_lo[g] < mgr->fwd_lo[g + 1])
               || svsim_net_plan_visible(plan, &mgr->insts.items[gn->inst],
                                         gn->local);
            if (need) {
               needed++;
               if (primary == SVSIM_NONE)
                  primary = g;
               else if (primary != g)
                  primary = SVSIM_NONE;
            }
         }
         if (needed != 1 || primary == SVSIM_NONE)
            continue;
      }

      const svsim_hotrec_t *oh = &(mgr->hot[primary]);
      if (oh->width != 1 || (oh->flags & SVSIM_NET_MEM) || oh->nwords != 1
          || (oh->flags & (SVSIM_NET_GLITCH | SVSIM_NET_FORCED)))
         continue;
      bool wshape_ok = true;
      for (uint32_t w = 0; w < nwg && wshape_ok; w++) {
         const svsim_hotrec_t *wh = &(mgr->hot[wg[w]]);
         if (wh->nwords != 1 || mgr->nets[wg[w]].nelems != 1)
            wshape_ok = false;
      }
      if (!wshape_ok)
         continue;

      uint32_t all_in[16];
      uint32_t nall = 0;
      for (uint32_t r = 0; r < cd->nreads && !bad; r++) {
         const uint32_t rg = inst->net_ids[desc->list[cd->reads + r]];
         if (rg == SVSIM_NONE) {
            bad = true;
            break;
         }
         for (uint32_t w = 0; w < nwg && !bad; w++)
            if (wg[w] == rg)
               bad = true;
         const svsim_hotrec_t *rh = &(mgr->hot[rg]);
         if (rh->width != 1 || (rh->flags & SVSIM_NET_MEM) || rh->nwords != 1) {
            bad = true;
            break;
         }
         bool dup = false;
         for (uint32_t k = 0; k < nall && !dup; k++)
            dup = all_in[k] == rg;
         if (!dup)
            all_in[nall++] = rg;
      }
      if (bad || nall == 0)
         continue;

      uint32_t dyn_in[6];
      uint32_t ndyn = 0;
      uint32_t const_in[16];
      uint32_t nconst = 0;
      if (nall <= 6) {
         for (uint32_t i = 0; i < nall; i++)
            dyn_in[ndyn++] = all_in[i];
      }
      else {
         for (uint32_t i = 0; i < nall; i++) {
            const uint32_t rg = all_in[i];
            const svsim_hotrec_t *rh = &(mgr->hot[rg]);
            if (rh->written || rh->slink_in != 0
                || (rh->flags & SVSIM_NET_FORCED)) {
               if (ndyn >= 6) {
                  bad = true;
                  break;
               }
               dyn_in[ndyn++] = rg;
            }
            else
               const_in[nconst++] = rg;
         }
         if (bad || ndyn == 0)
            continue;
      }

      svsim_lut_t lut = {
         .out_off = oh->a_off,
         .fwd_off = SVSIM_NONE,
         .out_g   = primary,
         .ff_k    = SVSIM_NONE,
         .nin     = (uint8_t)ndyn,
         .probed  = 0,
         .flags   = (net_two_state(mgr, primary) ? SVSIM_LUT_OUT_2S : 0)
                    | (nconst > 0 ? SVSIM_LUT_CONST : 0),
         .in_4s_mask = 0,
      };
      for (uint32_t i = 0; i < ndyn; i++) {
         lut.in_off[i] = mgr->hot[dyn_in[i]].a_off;
         if (!net_two_state(mgr, dyn_in[i]))
            lut.in_4s_mask |= (uint8_t)(1u << i);
      }

      if (nconst == 0) {
         uint8_t supp = 0;
         const bool can_dce = dce_on && lut_allowed
            && !(e->flags & SVSIM_CF_ARM_WAIT);
         const svsim_probe_lut_rc_t prc =
            svsim_probe_lut_full(mgr, id, &lut, can_dce ? &supp : NULL);
         if (prc == SVSIM_PROBE_REJECT)
            continue;
         if (prc == SVSIM_PROBE_OK && can_dce
             && (supp != 0 || svsim_cone_latency(e->kind) == 0
                 || (e->flags & SVSIM_CF_RESET_RUN))) {
            uint64_t rmask = 0;
            for (uint32_t r = 0; r < cd->nreads; r++) {
               const uint32_t rg = inst->net_ids[desc->list[cd->reads + r]];
               bool include = false;
               for (uint32_t i = 0; i < ndyn; i++) {
                  if (dyn_in[i] == rg) {
                     include = (supp & (1u << i)) != 0;
                     break;
                  }
               }
               if (include)
                  rmask |= UINT64_C(1) << r;
            }
            mgr->cone_supp_mask[id] = rmask;
         }
      }
      if (!lut_allowed)
         continue;
      for (uint32_t i = 0; i < nconst; i++)
         mgr->hot[const_in[i]].aux |= SVSIM_HAUX_LUT_CONST;

      if (n == cap) {
         const uint32_t ncap = cap == 0 ? 64 : cap * 2;
         cids = xrealloc_array(cids, ncap, sizeof(uint32_t));
         raws = xrealloc_array(raws, ncap, sizeof(uint32_t));
         tmp = svsim_aligned_grow(tmp, cap, ncap, sizeof(svsim_lut_t));
         cap = ncap;
      }
      cids[n] = id;
      raws[n] = primary;
      tmp[n] = lut;
      n++;
   }

   mgr->pre_lut_cids = cids;
   mgr->pre_lut_raws = raws;
   mgr->pre_luts = tmp;
   mgr->n_pre_luts = n;
}

static bool svsim_prebuild_cb(rt_model_t *m, rt_svsim_mgr_t *mgr, void *arg)
{
   (void)m;
   (void)arg;
   svsim_prebuild_luts(mgr);
   return !mgr->error;
}

static void svsim_build_luts(rt_svsim_mgr_t *mgr)
{
   const char *env = getenv("NVC_NO_SVSIM_LUT");
   if (env != NULL && *env != '\0' && *env != '0')
      return;
   if (mgr->ncomb == 0 || mgr->arena == NULL)
      return;

   if (mgr->cone_supp_mask == NULL && mgr->n_pre_luts == 0
       && mgr->pre_luts == NULL)
      svsim_prebuild_luts(mgr);
   if (mgr->n_pre_luts == 0)
      return;

   if (mgr->luts != NULL) {
      svsim_aligned_free(mgr->luts);
      mgr->luts = NULL;
   }
   free(mgr->lut_raw_g);
   mgr->lut_raw_g = NULL;
   free(mgr->disp_lut);
   mgr->disp_lut = NULL;
   free(mgr->lut_mask);
   mgr->lut_mask = NULL;
   mgr->nluts = 0;
   mgr->luts_fast_flags = 0;
   for (uint32_t id = 0; id < mgr->ncomb; id++)
      mgr->disp[id].lut = 0;

   uint32_t alive = 0;
   for (uint32_t i = 0; i < mgr->n_pre_luts; i++) {
      const uint32_t cid = mgr->pre_lut_cids[i];
      if (mgr->cone_dead != NULL && mgr->cone_dead[cid])
         continue;
      if (mgr->pre_luts[i].probed == 2)
         continue;
      alive++;
   }
   if (alive == 0)
      return;

   svsim_lut_t *luts = svsim_aligned_alloc(64, (size_t)alive * sizeof(svsim_lut_t));
   if (luts == NULL)
      fatal("out of memory");
   uint32_t *raws = xmalloc_array(alive, sizeof(uint32_t));
   uint32_t *cids = xmalloc_array(alive, sizeof(uint32_t));
   uint32_t *disp_lut = xcalloc_array(mgr->ncomb, sizeof(uint32_t));
   uint64_t *lut_mask = xcalloc_array(MAX(mgr->l0.nw, 1u), sizeof(uint64_t));

   uint32_t n = 0;
   for (uint32_t i = 0; i < mgr->n_pre_luts; i++) {
      const uint32_t cid = mgr->pre_lut_cids[i];
      if (mgr->cone_dead != NULL && mgr->cone_dead[cid])
         continue;
      if (mgr->pre_luts[i].probed == 2)
         continue;

      svsim_lut_t lut = mgr->pre_luts[i];
      const uint32_t raw_g = mgr->pre_lut_raws[i];
      if (unlikely(lut.probed == 0) && !(lut.flags & SVSIM_LUT_CONST)) {
         if (svsim_probe_lut_full(mgr, cid, &lut, NULL) != SVSIM_PROBE_OK)
            continue;
      }
      lut.out_g = raw_g;
      lut.fwd_off = SVSIM_NONE;
      lut.ff_k = SVSIM_NONE;
      lut.pad[0] = 0;

      // Fuse a sole non-quiet SVSIM_CF_COPY (e.g. assign O = o_r)
      if (mgr->fwd_lo != NULL
          && mgr->fwd_lo[raw_g] + 1 == mgr->fwd_lo[raw_g + 1]
          && !mgr->fwd[mgr->fwd_lo[raw_g]].quiet
          && mgr->nets[raw_g].fan_lo == mgr->hot[raw_g].fan_hi
          && mgr->hot[raw_g].fan_hi == mgr->hot[raw_g].ff_hi
          && (mgr->hot[raw_g].flags & SVSIM_NET_SLOW) == SVSIM_NET_FWD) {
         const uint32_t fg = mgr->fwd[mgr->fwd_lo[raw_g]].net;
         const svsim_hotrec_t *fh = &(mgr->hot[fg]);
         if (fh->width == 1 && !(fh->flags & SVSIM_NET_MEM) && fh->nwords == 1
             && !(fh->flags & (SVSIM_NET_GLITCH | SVSIM_NET_FORCED))) {
            lut.fwd_off = fh->a_off;
            lut.out_g = fg;
            if (net_two_state(mgr, fg))
               lut.flags |= SVSIM_LUT_FWD_2S;
         }
      }

      const uint32_t li = n;
      luts[li] = lut;
      raws[li] = raw_g;
      cids[li] = cid;
      disp_lut[cid] = li;
      mgr->disp[cid].lut = 1;
      lut_mask[cid >> 6] |= UINT64_C(1) << (cid & 63);
      n++;
   }

   mgr->luts = luts;
   mgr->lut_raw_g = raws;
   mgr->disp_lut = disp_lut;
   mgr->lut_mask = lut_mask;
   mgr->nluts = n;

   for (uint32_t i = 0; i < n; i++) {
      const uint32_t cid = cids[i];
      svsim_lut_t *lut = &(mgr->luts[i]);
      if (lut->probed == 1 && !(lut->flags & SVSIM_LUT_HAS_B))
         svsim_lut_apply_inline_mark(mgr, cid, i, lut);
      for (uint32_t p = cid; p-- > 0 && cid - p <= SVSIM_RUN_MAX; ) {
         if (mgr->disp[p].run_n > cid - p)
            mgr->disp[p].run_n = cid - p;
      }
      mgr->disp[cid].run_n = 1;
   }

   free(cids);
}

static void svsim_build_armed_bits(rt_svsim_mgr_t *mgr)
{
   if (mgr->ngroups == 0 || mgr->nff == 0)
      return;

   uint32_t nw_total = 0;
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      svsim_egroup_t *eg = &(mgr->groups[i]);
      eg->armed_wlo = nw_total;
      nw_total += (eg->mem_hi - eg->mem_lo + 63) >> 6;
   }
   mgr->eg_armed = xcalloc_array(MAX(nw_total, 1u), sizeof(uint64_t));
   mgr->ff_eg_bit = xcalloc_array(MAX(mgr->nff * 2, 1u), sizeof(uint32_t));

   const uint32_t ncomb = mgr->ncomb;
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      const svsim_egroup_t *eg = &(mgr->groups[i]);
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         const uint32_t k = mgr->ffmem[j] - ncomb;
         const svsim_ffstate_t *fs = &(mgr->ff[k]);
         const uint32_t b = (eg->armed_wlo << 6) + (j - eg->mem_lo);
         if (fs->group[0] == i)
            mgr->ff_eg_bit[2 * k] = b;
         else if (fs->group[1] == i)
            mgr->ff_eg_bit[2 * k + 1] = b;
         else {
            assert(fs->group[1] != SVSIM_NONE
                   && (fs->group[1] & SVSIM_EG_EXTRA));
            const uint32_t ei = fs->group[1] & ~SVSIM_EG_EXTRA;
            for (uint32_t p = mgr->ff_extra_lo[ei];
                 p < mgr->ff_extra_lo[ei + 1]; p++) {
               if (mgr->ff_extra_eg[p].group == i) {
                  mgr->ff_extra_eg[p].bit = b;
                  break;
               }
            }
         }
         if (mgr->ff_armed[k])
            mgr->eg_armed[b >> 6] |= UINT64_C(1) << (b & 63);
      }
   }
}

static void svsim_build_ffluts(rt_svsim_mgr_t *mgr)
{
   const char *env = getenv("NVC_NO_SVSIM_FFLUT");
   if (env != NULL && *env != '\0' && *env != '0')
      return;
   if (mgr->nff == 0 || mgr->arena == NULL)
      return;

   uint32_t *ks = NULL;
   svsim_fflut_t *tmp = NULL;
   uint32_t cap = 0, n = 0;
   const uint32_t ncomb = mgr->ncomb;

   for (uint32_t k = 0; k < mgr->nff; k++) {
      const uint32_t id = ncomb + k;
      if (mgr->cone_dead != NULL && mgr->cone_dead[id])
         continue;
      if (mgr->ff[k].is_report)
         continue;
      const svsim_disp_t *e = &(mgr->disp[id]);
      if (e->flags & (SVSIM_CF_REPORT | SVSIM_CF_NO_SKIP))
         continue;

      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      if (inst->link)
         continue;
      const svsim_desc_t *desc = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
      if (inst->mod->chunk_fn[cd->chunk] != svsim_jit_chunk)
         continue;
      if (cd->nwrites != 1 || cd->nreads > 16 || cd->ndly != 0)
         continue;

      const uint32_t out_g = inst->net_ids[desc->list[cd->writes]];
      const svsim_hotrec_t *oh = &(mgr->hot[out_g]);
      if (oh->width != 1 || (oh->flags & SVSIM_NET_MEM) || oh->nwords != 1
          || oh->next_off == UINT32_MAX)
         continue;
      if (oh->flags & (SVSIM_NET_GLITCH | SVSIM_NET_FORCED))
         continue;
      // Require unique writer (sole FF writer and no combinational writers)
      if (mgr->ffw_lo[out_g + 1] - mgr->ffw_lo[out_g] != 1)
         continue;
      if (mgr->cw_lo != NULL && mgr->cw_lo[out_g + 1] != mgr->cw_lo[out_g])
         continue;

      // Collect dynamic 1-bit inputs; bit 0 is always out_g (current state q)
      uint32_t all_in[17];
      all_in[0] = out_g;
      uint32_t nall = 1;
      bool bad = false;
      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t rg = inst->net_ids[desc->list[cd->reads + r]];
         const svsim_hotrec_t *rh = &(mgr->hot[rg]);
         if (rh->width != 1 || (rh->flags & SVSIM_NET_MEM) || rh->nwords != 1) {
            bad = true;
            break;
         }
         bool dup = false;
         for (uint32_t j = 0; j < nall && !dup; j++)
            dup = all_in[j] == rg;
         if (!dup)
            all_in[nall++] = rg;
      }
      if (bad)
         continue;

      uint32_t dyn_in[6];
      dyn_in[0] = out_g;
      uint32_t ndyn = 1;
      uint32_t const_in[16];
      uint32_t nconst = 0;
      if (nall <= 6) {
         for (uint32_t i = 1; i < nall; i++)
            dyn_in[ndyn++] = all_in[i];
      }
      else {
         for (uint32_t i = 1; i < nall; i++) {
            const uint32_t rg = all_in[i];
            const svsim_hotrec_t *rh = &(mgr->hot[rg]);
            if (rh->written || rh->slink_in != 0
                || (rh->flags & SVSIM_NET_FORCED)) {
               if (ndyn >= 6) {
                  bad = true;
                  break;
               }
               dyn_in[ndyn++] = rg;
            }
            else
               const_in[nconst++] = rg;
         }
         if (bad)
            continue;
      }

      if (n == cap) {
         const uint32_t ncap = cap == 0 ? 64 : cap * 2;
         ks = xrealloc_array(ks, ncap, sizeof(uint32_t));
         tmp = svsim_aligned_grow(tmp, cap, ncap, sizeof(svsim_fflut_t));
         cap = ncap;
      }

      svsim_fflut_t fl = {
         .out_next = oh->next_off,
         .out_g    = out_g,
         .dly_g    = SVSIM_NONE,
         .nin      = (uint8_t)ndyn,
         .probed   = 0,
         .flags    = (net_two_state(mgr, out_g) ? SVSIM_FFLUT_OUT_2S : 0)
                     | (nconst > 0 ? SVSIM_FFLUT_CONST : 0),
         .in_4s_mask = 0,
      };
      for (uint32_t i = 0; i < ndyn; i++) {
         fl.in_off[i] = mgr->hot[dyn_in[i]].a_off;
         if (!net_two_state(mgr, dyn_in[i]))
            fl.in_4s_mask |= (uint8_t)(1u << i);
      }
      for (uint32_t i = 0; i < nconst; i++)
         mgr->hot[const_in[i]].aux |= SVSIM_HAUX_LUT_CONST;

      ks[n] = k;
      tmp[n] = fl;
      n++;
   }

   if (n == 0) {
      free(ks);
      svsim_aligned_free(tmp);
      return;
   }

   mgr->ffluts = svsim_aligned_alloc(64, (size_t)n * sizeof(svsim_fflut_t));
   if (mgr->ffluts == NULL)
      fatal("out of memory");
   memcpy(mgr->ffluts, tmp, (size_t)n * sizeof(svsim_fflut_t));
   mgr->ff_lut = xcalloc_array(mgr->nff, sizeof(uint32_t));
   mgr->fflut_k = ks;
   for (uint32_t i = 0; i < n; i++)
      mgr->ff_lut[ks[i]] = i + 1;
   mgr->nffluts = n;
   svsim_aligned_free(tmp);
}

static void svsim_build_val1(rt_svsim_mgr_t *mgr)
{
   if ((mgr->nluts == 0 && mgr->nffluts == 0) || mgr->arena_words == 0)
      return;

   // One byte past the arena words stays 0 (a known 0): the unused inputs
   // of a table read it, so the evaluators gather all six inputs with no
   // branch on the input count (the lookup index bits they add are 0)
   mgr->val1 = xcalloc_array(mgr->arena_words + 1, sizeof(uint8_t));
   uint8_t *off_used LOCAL = xcalloc_array(mgr->arena_words, sizeof(uint8_t));

   for (uint32_t i = 0; i < mgr->nluts; i++) {
      for (uint32_t j = mgr->luts[i].nin; j < 6; j++)
         mgr->luts[i].in_off[j] = mgr->arena_words;
   }
   for (uint32_t i = 0; i < mgr->nffluts; i++) {
      for (uint32_t j = mgr->ffluts[i].nin; j < 6; j++)
         mgr->ffluts[i].in_off[j] = mgr->arena_words;
   }

   for (uint32_t i = 0; i < mgr->nluts; i++) {
      const svsim_lut_t *lut = &(mgr->luts[i]);
      for (uint32_t j = 0; j < lut->nin; j++)
         off_used[lut->in_off[j]] = 1;
      off_used[lut->out_off] = 1;
      if (lut->fwd_off != SVSIM_NONE)
         off_used[lut->fwd_off] = 1;
   }
   for (uint32_t i = 0; i < mgr->nffluts; i++) {
      const svsim_fflut_t *fl = &(mgr->ffluts[i]);
      for (uint32_t j = 0; j < fl->nin; j++)
         off_used[fl->in_off[j]] = 1;
   }

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if (h->width == 1 && !(h->flags & SVSIM_NET_MEM) && h->nwords == 1
          && off_used[h->a_off]) {
         h->aux |= SVSIM_HAUX_VAL1_WATCH;
         svsim_need_marks(mgr, g);
         svsim_mtab_update(mgr, g);
      }
   }

   // Mark LUTs whose outputs are read exclusively by native LUT/FF evaluators
   // (and have no slow flags or event-table sensors) so arena stores can be
   // deferred until any fallback or external read.
   if (mgr->nluts > 0) {
      uint8_t *seen LOCAL = xcalloc_array(MAX(mgr->nnets, 1u), sizeof(uint8_t));
      uint32_t *list = NULL;
      uint32_t cap = 0, nv1 = 0;
      for (uint32_t i = 0; i < mgr->nluts; i++) {
         svsim_lut_t *lut = &(mgr->luts[i]);
         const uint32_t raw_g = mgr->lut_raw_g[i];
         const uint32_t og = lut->out_g;
         const bool fused = lut->fwd_off != SVSIM_NONE;
         if (fused && (mgr->hot[raw_g].flags & SVSIM_NET_SLOW) != SVSIM_NET_FWD)
            continue;
         if ((mgr->hot[og].flags & SVSIM_NET_SLOW) != 0 || svsim_has_sens(mgr, og))
            continue;
         const svsim_hotrec_t *oh = &(mgr->hot[og]);
         bool all_native = true;
         for (uint32_t j = mgr->nets[og].fan_lo; j < oh->fan_hi && all_native; j++) {
            const uint32_t rid = mgr->fan[j] & ~SVSIM_FAN_PROC;
            if (!mgr->disp[rid].lut)
               all_native = false;
         }
         for (uint32_t j = oh->fan_hi; j < oh->ff_hi && all_native; j++) {
            const uint32_t fk = mgr->fan[j];
            if (mgr->ff_lut == NULL || mgr->ff_lut[fk] == 0)
               all_native = false;
         }
         if (!all_native)
            continue;
         lut->flags |= SVSIM_LUT_V1_ONLY;
         mgr->luts_fast_flags |= SVSIM_LUT_V1_ONLY;
         uint32_t add[2] = { raw_g, og };
         const uint32_t nadd = fused ? 2u : 1u;
         for (uint32_t a = 0; a < nadd; a++) {
            if (!seen[add[a]]) {
               seen[add[a]] = 1;
               if (nv1 == cap) {
                  cap = cap == 0 ? 64 : cap * 2;
                  list = xrealloc_array(list, cap, sizeof(uint32_t));
               }
               list[nv1++] = add[a];
            }
         }
      }
      mgr->v1_only_nets = list;
      mgr->nv1_only = nv1;
      free(mgr->v1_dirty_luts);
      mgr->v1_dirty_luts = xcalloc_array(mgr->nluts, sizeof(uint32_t));
      mgr->nv1_dirty = 0;
      for (uint32_t i = 0; i < mgr->nluts; i++)
         mgr->luts[i].pad[0] = 0;
   }

   svsim_sync_val1_all(mgr);
}

static void svsim_build_sequdps(rt_svsim_mgr_t *mgr)
{
   if (mgr->nff == 0 || mgr->arena == NULL)
      return;

   const uint32_t ncomb = mgr->ncomb;
   uint32_t count = 0;
   for (uint32_t k = 0; k < mgr->nff; k++) {
      const uint32_t id = ncomb + k;
      if (mgr->cone_dead != NULL && mgr->cone_dead[id])
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_cone_desc_t *cd =
         &(inst->mod->desc.cones[mgr->cone_local[id]]);
      if (cd->sequdp != SVSIM_NONE)
         count++;
   }
   if (count == 0)
      return;

   mgr->sequdps = xcalloc_array(count, sizeof(svsim_sequdp_rt_t));
   mgr->ff_sequdp = xcalloc_array(mgr->nff, sizeof(uint32_t));

   uint32_t si = 0;
   for (uint32_t k = 0; k < mgr->nff; k++) {
      const uint32_t id = ncomb + k;
      if (mgr->cone_dead != NULL && mgr->cone_dead[id])
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
      if (cd->sequdp == SVSIM_NONE)
         continue;

      const svsim_sequdp_desc_t *sd = &(d->sequdps[cd->sequdp]);
      const uint32_t og = inst->net_ids[d->list[cd->writes]];
      svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);
      su->rows          = d->seq_rows + sd->rows;
      su->nrows         = sd->nrows;
      su->out_g         = og;
      su->out_off       = mgr->hot[og].a_off;
      su->out_next      = mgr->hot[og].next_off;
      su->k             = k;
      su->ninputs       = sd->ninputs;
      su->out_2s        = net_two_state(mgr, og) ? 1 : 0;
      su->has_init      = sd->has_init;
      su->init_val      = sd->init_val;
      su->has_level_row = sd->has_level_row;
      for (uint32_t j = 0; j < sd->ninputs; j++) {
         const uint32_t ig = inst->net_ids[d->list[sd->inputs + j]];
         su->in_off[j] = mgr->hot[ig].a_off;
         su->in_2s[j]  = net_two_state(mgr, ig) ? 1 : 0;
      }
      mgr->ff_sequdp[k] = si + 1;
      si++;
   }
   mgr->nsequdps = count;
}

static void svsim_build_all(rt_svsim_mgr_t *mgr)
{
   if (!mgr->pre_finished)
      svsim_finish(mgr);
   svsim_attach_kernel(mgr);
   // Provisional mark table so the generated cones can be probed before
   // dead-code pruning; rebuilt from the pruned fan-out below
   svsim_build_mtab(mgr);
   if (mgr->model != NULL)
      svsim_run_guarded(mgr->model, mgr, svsim_prebuild_cb, NULL);
   else
      svsim_prebuild_luts(mgr);
   svsim_find_dead(mgr);
   svsim_build_edge_fwd(mgr);
   svsim_build_mtab(mgr);
   svsim_pack_meta_slab(mgr);
   svsim_refresh_sampled_ptrs(mgr);
   svsim_build_luts(mgr);
   svsim_build_armed_bits(mgr);
   svsim_build_ffluts(mgr);
   svsim_build_sequdps(mgr);
   svsim_build_val1(mgr);
   mgr->built = true;
}

static void svsim_mem_fill_plane(uint8_t *plane, uint32_t nelems, uint32_t esz,
                                 uint32_t nwords, size_t plane_bytes,
                                 uint64_t tm, bool ones)
{
   if (!ones) {
      memset(plane, 0, plane_bytes);
      return;
   }
   const size_t data_bytes = (size_t)nelems * esz;
   switch (esz) {
   case 1:
      memset(plane, (uint8_t)tm, nelems);
      break;
   case 2:
      {
         const uint16_t v = (uint16_t)tm;
         if (v == 0xffffu)
            memset(plane, 0xff, data_bytes);
         else {
            for (uint32_t e = 0; e < nelems; e++)
               memcpy(plane + (size_t)e * 2, &v, 2);
         }
      }
      break;
   case 4:
      {
         const uint32_t v = (uint32_t)tm;
         if (v == 0xffffffffu)
            memset(plane, 0xff, data_bytes);
         else {
            for (uint32_t e = 0; e < nelems; e++)
               memcpy(plane + (size_t)e * 4, &v, 4);
         }
      }
      break;
   case 8:
      if (tm == ~UINT64_C(0))
         memset(plane, 0xff, data_bytes);
      else {
         for (uint32_t e = 0; e < nelems; e++)
            memcpy(plane + (size_t)e * 8, &tm, 8);
      }
      break;
   default:
      if (tm == ~UINT64_C(0))
         memset(plane, 0xff, data_bytes);
      else if (nelems > 0) {
         memset(plane, 0xff, (size_t)(nwords - 1) * 8);
         memcpy(plane + (size_t)(nwords - 1) * 8, &tm, 8);
         for (uint32_t e = 1; e < nelems; e++)
            memcpy(plane + (size_t)e * esz, plane, esz);
      }
      break;
   }
   if (plane_bytes > data_bytes)
      memset(plane + data_bytes, 0, plane_bytes - data_bytes);
}

// Initial value of memory g from the byte its kernel copy was filled with
// (one byte per bit, b << 1 | a)
static void svsim_mem_fill(rt_svsim_mgr_t *mgr, uint32_t g, uint8_t fill)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const svsim_mem_t *mm = net_mem(mgr, g);
   const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
   const uint64_t tm = top_mask(h->width);
   uint8_t *ma = mem_a(mgr, g);
   if (two_state)
      svsim_mem_fill_plane(ma, n->nelems, mm->esz, h->nwords,
                           mm->plane_bytes, tm, (fill & 3) == 1);
   else {
      uint8_t *mb = mem_b(mgr, g);
      svsim_mem_fill_plane(ma, n->nelems, mm->esz, h->nwords,
                           mm->plane_bytes, tm, !!(fill & 1));
      svsim_mem_fill_plane(mb, n->nelems, mm->esz, h->nwords,
                           mm->plane_bytes, tm, !!(fill & 2));
   }
}

void rt_svsim_stamp_t0(rt_svsim_mgr_t *mgr)
{
   // The sequential primitives that have no initial value (or x) drive
   // their outputs in the kernel's own reset, before the module path
   // stages run; the nets are bound to their kernel signals by now but the
   // manager is built later (model_svsim_stamp_t0)
   rt_model_t *m = mgr->model;
   if (m == NULL)
      return;

   for (uint32_t i = 0; i < mgr->insts.count; i++) {
      svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t c = 0; c < d->hdr->ncones; c++) {
         const svsim_cone_desc_t *cd = &(d->cones[c]);
         if (cd->sequdp == SVSIM_NONE)
            continue;
         const svsim_sequdp_desc_t *sd = &(d->sequdps[cd->sequdp]);
         if (sd->has_init && sd->init_val != SVSIM_SEQ_VAL_X)
            continue;
         const uint32_t local = d->list[cd->writes];
         if (inst->sigs[local] != NULL)
            model_svsim_stamp_t0(
               m, container_of(inst->sigs[local], rt_signal_t, shared),
               inst->sig_offsets[local]);
      }
   }
}

static void svsim_delay_reset(rt_svsim_mgr_t *mgr)
{
   if (mgr->twheel != NULL) {
      svsim_twheel_t *w = mgr->twheel;
      for (uint32_t i = 0; i < SVSIM_WHEEL_SIZE; i++) {
         svsim_dslot_t *ds = w->slots[i];
         while (ds != NULL) {
            svsim_dslot_t *next = ds->next;
            svsim_dslot_recycle(mgr, ds);
            ds = next;
         }
         w->slots[i] = NULL;
      }
      memset(w->l1_map, 0, sizeof(w->l1_map));
      w->l0_map = 0;
      w->base_time = 0;
   }
   for (uint32_t i = 0; i < mgr->dly_heap_cnt; i++)
      svsim_dslot_recycle(mgr, mgr->dly_heap[i]);
   mgr->dly_heap_cnt = 0;
   mgr->dly_last_slot = NULL;
   if (mgr->dly_slot_map != NULL) {
      memset(mgr->dly_slot_map, 0,
             (size_t)mgr->dly_slot_cap * sizeof(svsim_dslot_ent_t));
      mgr->dly_slot_cnt = 0;
   }
   for (uint32_t q = 0; q < mgr->dly_cnt; q++) {
      mgr->dly[q].flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
      mgr->dly[q].ovf = 0;
   }
   mgr->dly_ovf_cnt = 0;
   mgr->dly_ovf_free = 0;
   mgr->dnba_due.count = 0;
   mgr->dly_armed = false;
   mgr->dly_suspended = false;
   mgr->tc_violated = false;
   if (mgr->mt != NULL)
      svsim_mt_reset(mgr->mt);
}

void rt_svsim_reset(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   (void)m;
   if (mgr == NULL)
      return;

   if (!mgr->built)
      svsim_build_all(mgr);
   svsim_delay_reset(mgr);
   svsim_slclk_off_all(mgr);

   // Initial state: the kernel value where the net has a signal (declared
   // initial values, inputs), else x (4-state) or 0 (2-state)
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if ((h->flags & SVSIM_NET_FWDQ) && mgr->edge_fwd)
         continue;   // Shares the storage of its source
      svsim_mem_unrelease(mgr, g);   // A second reset
      const bool two_state = !!(h->flags & SVSIM_NET_TWO_STATE);
      if (n->nelems > 1) {
         const svsim_mem_t *mm = net_mem(mgr, g);
         uint8_t *ma = mem_a(mgr, g);
         uint8_t *mb = two_state ? NULL : mem_b(mgr, g);
         uint8_t init_fb = 0;
         if (n->sig != NULL && svsim_mem_init_and_release(mgr, g, &init_fb))
            svsim_mem_fill(mgr, g, init_fb);
         else if (n->sig != NULL
                  && !(n->sig->shared.flags & (SIG_F_PACKED | SIG_F_STD_LOGIC))
                  && h->width == 8) {
            const uint64_t gather = UINT64_C(0x8040201008040201);
            const uint64_t ones = UINT64_C(0x0101010101010101);
            const uint8_t *src = n->sig->shared.data + n->sig_off;
            if (two_state) {
               for (uint32_t e = 0; e < n->nelems; e++, src += 8) {
                  uint64_t x;
                  memcpy(&x, src, sizeof(x));
                  const uint8_t ra = (uint8_t)(((x & ones) * gather) >> 56);
                  const uint8_t rb = (uint8_t)((((x >> 1) & ones) * gather) >> 56);
                  ma[e] = ra & (uint8_t)~rb;
               }
            }
            else {
               for (uint32_t e = 0; e < n->nelems; e++, src += 8) {
                  uint64_t x;
                  memcpy(&x, src, sizeof(x));
                  ma[e] = (uint8_t)(((x & ones) * gather) >> 56);
                  mb[e] = (uint8_t)((((x >> 1) & ones) * gather) >> 56);
               }
            }
            if (mm->plane_bytes > n->nelems) {
               memset(ma + n->nelems, 0, mm->plane_bytes - n->nelems);
               if (mb != NULL)
                  memset(mb + n->nelems, 0, mm->plane_bytes - n->nelems);
            }
         }
         else if (n->sig != NULL) {
            const uint32_t batch = MAX(1u, MIN(n->nelems, 256u / h->nwords));
            const size_t bufw = (size_t)batch * h->nwords;
            uint64_t buf[512], *ta = buf, *tb = buf + 256, *heap = NULL;
            if (bufw > 256) {
               heap = xmalloc_array(bufw * 2, sizeof(uint64_t));
               ta = heap;
               tb = heap + bufw;
            }
            for (uint32_t e0 = 0; e0 < n->nelems; e0 += batch) {
               const uint32_t e1 = MIN(e0 + batch, n->nelems);
               svsim_read_signal_range(mgr, g, e0, e1, ta, tb);
               if (h->flags & SVSIM_NET_KNOWN) {
                  const size_t wcnt = (size_t)(e1 - e0) * h->nwords;
                  for (size_t w = 0; w < wcnt; w++) {
                     ta[w] &= ~tb[w];
                     tb[w] = 0;
                  }
               }
               svsim_mem_store_unpacked(mgr, g, e0, e1, ta, tb);
            }
            free(heap);
         }
         else if (two_state)
            memset(ma, 0, mm->plane_bytes);
         else if ((h->flags & (SVSIM_NET_HIDDEN | SVSIM_NET_ZINIT))
                  == (SVSIM_NET_HIDDEN | SVSIM_NET_ZINIT))
            svsim_mem_fill(mgr, g, 2);
         else
            svsim_mem_fill(mgr, g, 3);
         if (h->flags & SVSIM_NET_KNOWN) {
            for (size_t cw = 0; cw < mm->plane_bytes / 8; cw++) {
               const uint64_t av = mem_plane_read64(ma, cw);
               const uint64_t bv = mem_plane_read64(mb, cw);
               mem_plane_write64(ma, cw, av & ~bv);
               mem_plane_write64(mb, cw, 0);
            }
         }
         h->last_clk = svsim_edge_bit0(mgr, g);
         continue;
      }

      const uint32_t words = h->nwords;
      uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      if (n->sig != NULL && two_state) {
         // The unknown bits of the kernel value read as 0
         uint64_t buf[4], *tmp = words > 4
            ? xmalloc_array(words, sizeof(uint64_t)) : buf;
         svsim_read_signal(mgr, g, a, tmp);
         for (uint32_t w = 0; w < words; w++)
            a[w] &= ~tmp[w];
         if (tmp != buf)
            free(tmp);
      }
      else if (n->sig != NULL)
         svsim_read_signal(mgr, g, a, b);
      else if (two_state)
         memset(a, 0, words * sizeof(uint64_t));
      else if ((h->flags & (SVSIM_NET_HIDDEN | SVSIM_NET_ZINIT))
               == (SVSIM_NET_HIDDEN | SVSIM_NET_ZINIT)) {
         // A hidden net starts as z, as its kernel signal would have
         const uint64_t tm = top_mask(h->width);
         for (uint32_t w = 0; w < h->nwords; w++) {
            const uint64_t msk = (w == h->nwords - 1) ? tm : ~UINT64_C(0);
            a[w] = 0;
            b[w] = msk;
         }
      }
      else {
         const uint64_t tm = top_mask(h->width);
         for (uint32_t w = 0; w < h->nwords; w++) {
            const uint64_t msk = (w == h->nwords - 1) ? tm : ~UINT64_C(0);
            a[w] = msk;
            b[w] = msk;
         }
      }
      if (h->flags & SVSIM_NET_KNOWN) {
         for (uint32_t w = 0; w < words; w++) {
            a[w] &= ~b[w];
            b[w] = 0;
         }
      }
      svsim_sync_last_clk(mgr, g);
   }

   if (mgr->cen != NULL)
      census_after_reset(mgr);

   svsim_slink_unprime_all(mgr);
   svsim_sync_all_next(mgr);
   svsim_sync_val1_all(mgr);

   // Every FF cone runs on its first edge
   svsim_arm_all(mgr);

   // Continuous assignments evaluate at 0+0 (start-up); combinational
   // processes that run at time zero (always_comb) in the reset passes
   for (uint32_t id = 0; id < mgr->ncomb; id++) {
      if (mgr->cone_dead != NULL && mgr->cone_dead[id])
         continue;
      else if (svsim_cone_latency(mgr->disp[id].kind) == 0)
         bits_set(&(mgr->l0), id);
      else if (mgr->disp[id].flags & SVSIM_CF_RESET_RUN)
         bits_set(&(mgr->reset_todo), id);
   }

   mgr->t0_pending = true;
   mgr->t0_published = false;
   mgr->sequdp_chg.count = 0;
   mgr->defer_in.count = 0;
   mgr->defer_words.count = 0;
   mgr->report_hits.count = 0;
   mgr->slot_proc_tail = false;
   mgr->in_defer_flush = false;
   mgr->in_update_loop = false;
   mgr->phase = PHASE_AFTER;

   if (mgr->nccones > 0 || mgr->n_sampled_copies > 0)
      svsim_reset_ccones(m, mgr);

   if (mgr->nstages > 0 || mgr->nreplays > 0 || mgr->n_ff_staged > 0
       || mgr->n_tc_checks > 0)
      svsim_stages_reset(mgr);
}

typedef struct {
   bool  first;
   bool *progress;
} svsim_reset_ctx_t;

static bool svsim_kernel_observed(const rt_signal_t *sig);
static bool svsim_is_sequdp_out(const rt_svsim_mgr_t *mgr, uint32_t g);

static bool svsim_eval_reset_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                   void *arg)
{
   (void)m;
   svsim_reset_ctx_t *rc = arg;
   bool *progress = rc->progress;

   // Continuous assignments and always_comb blocks settle in the reset
   // passes, as the kernel computes the first values of continuous
   // assignments before time zero; their outputs then have an event when
   // the simulation starts (model_svsim_init_event).  The inputs are read
   // again on each pass as the kernel's own drivers settle.  An always @*
   // block first runs on an event: one woken here runs at 0+0.
   mgr->in_reset = true;
   svsim_update_mark_slow(mgr);

   for (uint32_t g = 0; g < mgr->nnets; g++) {
      if ((mgr->hot[g].flags & SVSIM_NET_INPUT) && mgr->nets[g].sig != NULL
          && !mgr->hot[g].written
          && !(mgr->hot[g].slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP)))
         svsim_ingest_signal(mgr, g, false);
   }

   if (rc->first && (mgr->slink_up != NULL || mgr->slink_dn != NULL)) {
      if (mgr->slink_up != NULL) {
         for (uint32_t g = 0; g < mgr->nnets; g++) {
            if ((mgr->hot[g].flags & SVSIM_NET_SLINK)
                && mgr->slink_up_lo[g] < mgr->slink_up_lo[g + 1u])
               svsim_slink_push_up(mgr, g);
         }
      }
      if (mgr->slink_dn != NULL) {
         for (uint32_t g = 0; g < mgr->nnets; g++) {
            if ((mgr->hot[g].flags & SVSIM_NET_SLINK)
                && !(mgr->hot[g].slink_in & SVSIM_SLINK_IN_DN)
                && mgr->slink_dn_lo[g] < mgr->slink_dn_lo[g + 1u])
               svsim_slink_push_down(mgr, g, false, false);
         }
      }
   }

   if (rc->first && mgr->nsequdps > 0) {
      // Sequential UDP outputs are reg variables (IEEE 1800-2017 29.7):
      // those with an initial statement start at init_val (emitting a
      // time-zero event when 0 or 1); those without start at x (not z
      // from a connected parent wire), with no time-zero event unless a
      // level row below drives 0 or 1.
      uint64_t *aa = mgr->arena;
      uint64_t *ab = mgr->arena + mgr->arena_words;
      for (uint32_t si = 0; si < mgr->nsequdps; si++) {
         const svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);
         const uint8_t iv = su->has_init ? su->init_val : SVSIM_SEQ_VAL_X;
         const uint32_t ooff = su->out_off;
         const uint64_t na = iv & 1u;
         const uint64_t nb = (iv >> 1) & 1u;
         aa[ooff] = su->out_2s ? (na & ~nb) : na;
         if (!su->out_2s)
            ab[ooff] = nb;
         if (mgr->val1 != NULL)
            mgr->val1[ooff] = su->out_2s ? (uint8_t)(na & ~nb) : iv;
         if (su->has_init && iv != SVSIM_SEQ_VAL_X)
            svsim_mark(mgr, su->out_g);
      }
   }

   svsim_bits_t *todo = &(mgr->reset_todo), *l0 = &(mgr->l0);
   for (uint32_t w = 0; w < todo->nw; w++)
      bits_put_word(l0, w, bits_take_word(todo, w));
   todo->hdr->lo = todo->nw;

   const uint64_t before = mgr->n_visits;
   bool ok = true;
   unsigned passes = 0;
   for (bool again = true; again && ok; ) {
      again = false;
      for (uint32_t id = 0; id < mgr->ncomb && ok; id++) {
         if (!bits_test(l0, id))
            continue;
         else if (mgr->disp[id].flags & SVSIM_CF_ARM_WAIT)
            continue;
         bits_clear(l0, id);
         l0->hdr->lo = l0->nw;
         const bool self = mgr->disp[id].snap;
         ok = self ? svsim_call_snap(mgr, id, SVSIM_MODE_RESET)
            : svsim_call(mgr, id, SVSIM_MODE_RESET);
         if (ok && self && bits_test(l0, id) && svsim_self_same(mgr, id))
            bits_clear(l0, id);   // See svsim_settle_l0
         // A cone woken at or behind this one needs another sweep
         for (uint32_t k = l0->hdr->lo * 64; k <= id && ok && !again; k++)
            again = bits_test(l0, k)
               && !(mgr->disp[k].flags & SVSIM_CF_ARM_WAIT);
      }
      if (ok && mgr->nsequdps > 0) {
         // Sequential UDPs without an initial statement evaluate their
         // level-only rows at time zero (matching vlog_lower_seq_udp)
         uint64_t *aa = mgr->arena;
         uint64_t *ab = mgr->arena + mgr->arena_words;
         for (uint32_t si = 0; si < mgr->nsequdps; si++) {
            const svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);
            if (su->has_init || !su->has_level_row)
               continue;
            uint64_t cur_bits = 0;
            for (uint32_t j = 0; j < su->ninputs; j++) {
               const uint32_t off = su->in_off[j];
               uint32_t v = (uint32_t)(aa[off] & 1u)
                  | (su->in_2s[j] ? 0u : (uint32_t)((ab[off] & 1u) << 1));
               v |= (v >> 1);
               cur_bits |= UINT64_C(1) << (4u * j + v);
            }
            const uint32_t ooff = su->out_off;
            uint32_t cur_q = (uint32_t)(aa[ooff] & 1u)
               | (su->out_2s ? 0u : (uint32_t)((ab[ooff] & 1u) << 1));
            cur_q |= (cur_q >> 1);
            const uint8_t q_bit = (uint8_t)(1u << cur_q);

            uint8_t next_val = SVSIM_SEQ_VAL_HOLD;
            for (uint32_t r = 0; r < su->nrows; r++) {
               const svsim_seq_row_t *row = &(su->rows[r]);
               if (row->edge_col_mask == 0 && (row->q_allow & q_bit)
                   && (cur_bits & row->cur_reject) == 0) {
                  next_val = row->next_val;
                  break;
               }
            }
            if (next_val != SVSIM_SEQ_VAL_HOLD && next_val != cur_q) {
               const uint64_t na = next_val & 1u;
               const uint64_t nb = (next_val >> 1) & 1u;
               aa[ooff] = su->out_2s ? (na & ~nb) : na;
               if (!su->out_2s)
                  ab[ooff] = nb;
               if (mgr->val1 != NULL)
                  mgr->val1[ooff] = su->out_2s ? (uint8_t)(na & ~nb) : next_val;
               svsim_mark(mgr, su->out_g);
               mgr->n_visits++;
               again = true;
            }
         }
      }
      if (mgr->nstages > 0 && svsim_reset_propagate_stages(mgr))
         again = true;
      l0->hdr->lo = 0;
      if (again && svsim_count_pass(mgr, &passes))
         ok = false;
   }

   if (ok && !mgr->t0_published) {
      // A 2-state net starts as 0 where its kernel signal starts as x:
      // the kernel signal takes the svsim value before time zero (so does
      // a sequential UDP output that starts at x, below)
      mgr->t0_published = true;
      for (uint32_t g = 0; g < mgr->nnets; g++) {
         svsim_hotrec_t *h = &(mgr->hot[g]);
         const bool svsrc = h->written
            || (h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_SVSRC));
         // A sequential UDP output without an initial statement starts at
         // x (the reg of IEEE 1800-2017 29.7) where the kernel signal of
         // its connected net starts at z
         const bool xudp = svsrc && !(h->flags & SVSIM_NET_TWO_STATE)
            && svsim_is_sequdp_out(mgr, g);
         if (svsrc && ((h->flags & SVSIM_NET_TWO_STATE) || xudp)) {
            if ((h->flags & SVSIM_NET_PUB) && !(h->flags & SVSIM_NET_QUEUED)) {
               h->flags |= SVSIM_NET_QUEUED;
               APUSH(mgr->pubq, g);
            }
            if (unlikely(h->aux & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC
                                   | SVSIM_HAUX_TCHECK)))
               svsim_mark_stage_net(mgr, g, h, h->aux);
         }
      }
   }

   if (ok) {
      if (unlikely(mgr->stage_q.count > 0))
         svsim_flush_stages(mgr, 0);
      svsim_flush_publish(mgr);
   }

   mgr->in_reset = false;
   svsim_update_mark_slow(mgr);
   svsim_sync_val1_all(mgr);

   if (progress != NULL && mgr->n_visits != before)
      *progress = true;
   return ok;
}

bool rt_svsim_eval_reset(rt_model_t *m, rt_svsim_mgr_t *mgr, bool first,
                         bool *progress)
{
   if (mgr == NULL || !mgr->finished)
      return true;

   svsim_reset_ctx_t rc = { .first = first, .progress = progress };
   return svsim_run_guarded(m, mgr, svsim_eval_reset_inner, &rc);
}

static bool svsim_is_sequdp_out(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (mgr->ff_sequdp == NULL)
      return false;
   for (uint32_t i = mgr->ffw_lo[g]; i < mgr->ffw_lo[g + 1]; i++) {
      if (mgr->ff_sequdp[mgr->ffw[i]] != 0)
         return true;
   }
   return false;
}

static bool svsim_slink_bit_initev(const rt_svsim_mgr_t *mgr, uint32_t g,
                                   uint32_t bit)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (n->sig == NULL || n->sig_off < 0 || h->width == 0 || bit >= h->width)
      return false;
   const int32_t b0 = n->sig_off + (int32_t)h->width - 1 - (int32_t)bit;
   FOR_SIG_NETS(mgr, n->sig, o) {
      const svsim_net_t *on = &(mgr->nets[o]);
      const svsim_hotrec_t *oh = &(mgr->hot[o]);
      if (!oh->written || on->nelems != 1 || on->sig_off < 0)
         continue;
      if (!(oh->flags & SVSIM_NET_SLINK))
         continue;
      if (on->sig_off <= b0 && b0 < on->sig_off + (int32_t)oh->width) {
         return (oh->flags & SVSIM_NET_INITEV)
            && (mgr->net_writer[o] != SVSIM_NONE
                || !(oh->flags & SVSIM_NET_FFW)
                || svsim_is_sequdp_out(mgr, o));
      }
   }
   return true;
}

static inline bool svsim_slink_bit0_initev(const rt_svsim_mgr_t *mgr,
                                           uint32_t g)
{
   return svsim_slink_bit_initev(mgr, g, 0);
}

static bool svsim_has_reset_run(const rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_sync_silent(rt_svsim_mgr_t *mgr, uint32_t g);
static void svsim_flush_val1_to_arena(rt_svsim_mgr_t *mgr);
static void svsim_luts_drop_fast(rt_svsim_mgr_t *mgr, bool drop_inline);

static vlog_node_t svsim_inst_body(const svsim_inst_t *inst)
{
   tree_t block = inst->scope != NULL ? inst->scope->where : NULL;
   if (block == NULL || tree_kind(block) != T_BLOCK || tree_decls(block) == 0)
      return NULL;
   tree_t hier = tree_decl(block, 0);
   if (tree_kind(hier) != T_HIER || tree_kind(tree_ref(hier)) != T_VERILOG)
      return NULL;
   return tree_vlog(tree_ref(hier));
}

// --2state-time0: an always @(...) block of vlog_always_time0_2state runs
// once at time zero, as its kernel process (vlog_lower_always_time0) and
// the island arm snapshot do, on the values at the end of the reset passes
static void svsim_mark_time0(rt_svsim_mgr_t *mgr)
{
   for (uint32_t id = 0; id < mgr->ncomb; id++) {
      if (!(mgr->disp[id].flags & SVSIM_CF_ARM_WAIT)
          || mgr->cone_stmt[id] == SVSIM_NONE)
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      vlog_node_t body = svsim_inst_body(inst);
      if (body == NULL || mgr->cone_stmt[id] >= vlog_stmts(body)
          || !vlog_always_time0_2state(vlog_stmt(body, mgr->cone_stmt[id])))
         continue;
      if (mgr->sens_mode != NULL && mgr->sens_mode[id] != SVSIM_SENS_OFF)
         mgr->sens_pend[id] = 1;
      bits_set(&(mgr->l0), id);
   }
}

static inline bool svsim_lo_empty(const uint32_t *lo, uint32_t g)
{
   return lo == NULL || lo[g] == lo[g + 1];
}

// Clock bit g (svsim_slclk_t): a one-bit unique slink_dn child that only
// its edge groups look at: no cone reads it (no combinational, process or
// flip-flop fan-out, no always @(...) event bits, no copies, no sampled or
// C-cone inputs), no cone writes it, the kernel does not observe it, it
// is not forced, watched or published and drives no slice links itself
static bool svsim_slclk_ok(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t loud = SVSIM_NET_PUB | SVSIM_NET_GLITCH | SVSIM_NET_FORCED
      | SVSIM_NET_FWD | SVSIM_NET_FWDQ | SVSIM_NET_CC_IN | SVSIM_NET_KOBS
      | SVSIM_NET_WATCHED | SVSIM_NET_MEMREL | SVSIM_NET_QUEUED
      | SVSIM_NET_GLITCHQ | SVSIM_NET_FFW;
   return n->nelems == 1 && h->width == 1 && h->nwords == 1 && !h->written
      && (h->slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP))
         == SVSIM_SLINK_IN_DN
      && h->slink_out == 0 && n->watch == NULL && h->slclk == 0
      && h->eg_hi > h->eg_lo && h->eg_hi - h->eg_lo <= UINT16_MAX
      && (h->flags & SVSIM_NET_EDGES) && !(h->flags & loud)
      && n->fan_lo == h->fan_hi && h->fan_hi == h->ff_hi
      && h->fw_lo == h->fw_hi
      && svsim_lo_empty(mgr->sens_net_lo, g)
      && svsim_lo_empty(mgr->fwd_lo, g)
      && svsim_lo_empty(mgr->ffw_lo, g)
      && svsim_lo_empty(mgr->cw_lo, g)
      && svsim_lo_empty(mgr->samp_lo, g)
      && svsim_lo_empty(mgr->cc_in_lo, g)
      && svsim_lo_empty(mgr->cc_dis_lo, g)
      && (mgr->net_dead == NULL || !mgr->net_dead[g]);
}

// Clock bits through slice links (svsim_slclk_t), from the end of the
// reset passes, when the values and last_clk of every net are those the
// simulation starts with
static void svsim_build_slclk(rt_svsim_mgr_t *mgr)
{
   if (!mgr->slclk_on || mgr->slink_dn_u1 == NULL || mgr->slclk != NULL)
      return;

   A(svsim_slclk_t) ents = AINIT;
   A(uint32_t) ng = AINIT;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const uint32_t p = mgr->hot[g].slink_dn_par;
      if (p == SVSIM_NONE)
         continue;
      const svsim_slink_par_t *par = &(mgr->slink_dn_par[p]);
      const uint32_t nw = mgr->hot[g].nwords;
      for (uint32_t w = 0; w < nw; w++) {
         const svsim_slink_word_t *wd = &(mgr->slink_dn_words[par->word_off + w]);
         uint32_t nslot = 0;
         if (wd->u1_kind == SVSIM_U1_DIRECT)
            nslot = 64;
         else if (wd->u1_kind == SVSIM_U1_COMPACT)
            nslot = (uint32_t)__builtin_popcountll(wd->unique1_mask);
         for (uint32_t k = 0; k < nslot; k++) {
            const uint32_t slot = wd->u1_off + k;
            const uint32_t c = mgr->slink_dn_u1[slot];
            if (c == SVSIM_NONE || (c & SVSIM_U1_CLK) || !svsim_slclk_ok(mgr, c))
               continue;
            const svsim_net_t *cn = &(mgr->nets[c]);
            svsim_hotrec_t *ch = &(mgr->hot[c]);
            const bool two = !!(ch->flags & SVSIM_NET_TWO_STATE);
            const uint8_t v = (uint8_t)((net_a(mgr, c)[0] & 1u)
               | (two ? 0 : (net_b(mgr, c)[0] & 1u) << 1));
            const bool t0 = cn->sig != NULL
               && !(ch->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_SVSRC));
            const svsim_slclk_t e = {
               .net     = c,
               .ng_lo   = ng.count,
               .u1_slot = slot,
               .ng_n    = (uint16_t)(ch->eg_hi - ch->eg_lo),
               .st      = (uint8_t)(v | ((ch->last_clk & 3u) << 2)
                                    | (two ? SVSIM_SLCLK_TWO : 0)
                                    | (t0 ? SVSIM_SLCLK_T0 : 0)),
            };
            for (uint32_t i = ch->eg_lo; i < ch->eg_hi; i++)
               APUSH(ng, mgr->net_groups[i]);
            mgr->slink_dn_u1[slot] = ents.count | SVSIM_U1_CLK;
            ch->slclk = ents.count + 1;
            APUSH(ents, e);
         }
      }
   }

   mgr->slclk = ents.items;     // Ownership moves
   mgr->nslclk = ents.count;
   mgr->slclk_ng = ng.items;
}

// Every clock bit takes back its store (a second reset)
static void svsim_slclk_off_all(rt_svsim_mgr_t *mgr)
{
   for (uint32_t i = 0; i < mgr->nslclk; i++) {
      const uint32_t g = mgr->slclk[i].net;
      if (mgr->hot[g].slclk != 0)
         svsim_slclk_off(mgr, g);
   }
}

void rt_svsim_mark_reset_edges(rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->finished)
      return;

   // Sync hosted stage destinations to their post-reset settled P values
   // (matching path_stage_reset_all order) and snapshot replay_in_cur.
   for (uint32_t s = 0; s < mgr->nstages; s++) {
      const svsim_stage_t *st = &(mgr->stages[s]);
      const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
      const uint32_t width = sh->shdr->width;
      const uint32_t dly_base = mgr->stage_dly_base[s];
      uint8_t *prev = mgr->stage_prev + mgr->stage_prev_off[s];
      if (sh->shdr->kind == RT_PD_KIND_NET) {
         if (st->p_net & SVSIM_STAGE_P_KSRC)
            continue;
         const bool all_full = !!(sh->shdr->flags & RT_PD_SHAPE_ALL_FULL);
         bool any = false;
         for (uint32_t b = 0; b < width; b++) {
            const uint8_t v = svsim_stage_read_bit(mgr, st->p_net, b);
            const uint8_t ov = prev[b];
            if (v != ov) {
               prev[b] = v;
               any = true;
               const int tr = pd_trans_lut[ov][v];
               const rt_path_bit_desc_t *bd =
                  all_full ? &(sh->bits[0]) : &(sh->bits[b]);
               int64_t after = 0, reject = 0;
               pd_select_delay_impl(sh->shdr, sh->insts, bd, true,
                                    NULL, NULL, NULL, &(mgr->stage_vals),
                                    st->val_off, NULL, NULL, NULL,
                                    tr, 0, &after, &reject);
               svsim_delay_sched_at(mgr, dly_base + b, v, 0, after, reject);
            }
         }
         if (any)
            mgr->n_stage_cb_net++;
         continue;
      }
      // PORT stage: in kernel off mode path_stage_reset_all runs before
      // combinational V_ASSIGN/V_NET_DECL effective values settle, so t0
      // changes on P schedule through the path delay at now=0.
      bool any = false;
      for (uint32_t b = 0; b < width; b++) {
         if (svsim_stage_read_bit(mgr, st->p_net, b) != prev[b]) {
            any = true;
            break;
         }
      }
      if (any)
         svsim_eval_stage(mgr, s, 0);
   }
   // Also sync svsim-driven P nets of non-hosted kernel PORT stages silently
   // so path_stage_sync_post_svsim_reset drives their settled t0 value at T=0.
   if (mgr->model != NULL) {
      const uint32_t total_st = model_path_stage_count(mgr->model);
      for (uint32_t s = 0; s < total_st; s++) {
         rt_path_stage_info_t info;
         model_path_stage_info(mgr->model, s, &info);
         if (info.shdr->kind != RT_PD_KIND_PORT)
            continue;
         const uint32_t pg = svsim_find_exact_net(mgr, info.port_sig,
                                                  info.port_offset,
                                                  info.shdr->width);
         if (pg != SVSIM_NONE
             && !(mgr->hot[pg].aux & SVSIM_HAUX_STAGE_P)
             && (mgr->hot[pg].written
                 || (mgr->hot[pg].slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN)))
             && !(mgr->hot[pg].flags & SVSIM_NET_FORCED))
            svsim_sync_silent(mgr, pg);
      }
   }
   svsim_replays_reset(mgr);

   // Synchronise non-published reset-evaluated nets silently into their
   // kernel signals before 0+0 processes (e.g. output-port #xinit) inspect
   // resolved kernel storage directly
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      const bool sequdp_out = svsim_is_sequdp_out(mgr, g);
      if (driven && n->nelems == 1 && !svsim_has_slink_up(mgr, g)
          && !(h->flags & SVSIM_NET_FORCED)
          && (!(h->flags & SVSIM_NET_PUB) || sequdp_out)
          && (mgr->net_dead == NULL || !mgr->net_dead[g])
          && (sequdp_out || svsim_has_reset_run(mgr, g)))
         svsim_sync_silent(mgr, g);
   }

   // Edges are counted from the values at the end of the reset passes,
   // as the kernel's edge-triggered processes start waiting at 0+0, except
   // for an input whose kernel signal has an event when the simulation
   // starts (fire_init_events): that event is a change from the value the
   // signal had before it was first driven (its last value)
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool has_initev = (h->flags & SVSIM_NET_EDGES) && !h->written
         && !(h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_SVSRC))
         && n->sig != NULL && n->nelems == 1 && mgr->model != NULL
         && rt_model_has_init_event(mgr->model, n->sig);
      h->last_clk = has_initev ? svsim_sig_bit0(mgr, g, true)
                               : svsim_edge_bit0(mgr, g);
      if (unlikely(h->width > 1 && (h->flags & SVSIM_NET_EDGES))) {
         for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
            const uint32_t ent = mgr->net_groups[i];
            if (SVSIM_NG_EDGE(ent) == SVSIM_EDGE_ANY)
               continue;
            svsim_egroup_t *eg = &(mgr->groups[SVSIM_NG_GROUP(ent)]);
            eg->last_clk = has_initev ? svsim_sig_bit(mgr, g, eg->bit, true)
                                      : svsim_edge_bit(mgr, g, eg->bit);
         }
      }
   }

   // An always @(...) block starts waiting at time zero: its event bits
   // are compared with their values at the end of the reset passes, or,
   // on a net with an event when the simulation starts, with the value
   // before it was first driven (x, a 2-state net 0): see
   // svsim_mark_reset and the island arm snapshot (arm_init)
   for (uint32_t id = 0; mgr->sens_mode != NULL && id < mgr->ncomb; id++) {
      if (mgr->sens_mode[id] == SVSIM_SENS_OFF)
         continue;
      svsim_sens_take(mgr, id);
      for (uint32_t i = mgr->sens_lo[id]; i < mgr->sens_lo[id + 1]; i++) {
         const svsim_sens_t *e = &(mgr->sens[i]);
         // A variable a flip-flop assigns has no such event, whatever
         // its kernel signal records for its initial value
         const uint32_t f = mgr->hot[e->net].flags;
         if ((f & SVSIM_NET_INITEV)
             && (!(f & SVSIM_NET_FFW) || svsim_is_sequdp_out(mgr, e->net))
             && (mgr->disp[id].flags & SVSIM_CF_ARM_WAIT)) {
            const bool two = f & SVSIM_NET_TWO_STATE;
            mgr->sens_snap[2 * i] = two ? 0 : e->mask;
            mgr->sens_snap[2 * i + 1] = two ? 0 : e->mask;
         }
      }
   }

   if (vlog_two_state_time0())
      svsim_mark_time0(mgr);

   svsim_sync_all_next(mgr);

   // Capture settled time-0 input values for sequential UDPs so edges count
   // from the end of the reset passes (matching vlog_lower_seq_udp first_var)
   for (uint32_t si = 0; si < mgr->nsequdps; si++) {
      svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);
      su->prev_bits = svsim_sequdp_pack_inputs(mgr, su, &(su->raw_prev_bits));
   }

   mgr->trig_cur->count = 0;

   // A net a continuous assignment drives changes from x when the
   // simulation starts (IEEE 1800-2017 10.3.2): a flip-flop clocked or
   // reset by it sees that edge at time zero
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const uint32_t f = h->flags;
      const bool svsrc = h->written
         || (h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_SVSRC));
      if ((f & SVSIM_NET_EDGES) && (f & SVSIM_NET_INITEV)
          && svsrc && !(f & SVSIM_NET_MEM)) {
         // A two-state net starts at 0, not x; one with a kernel
         // signal is what that signal is (packed 2-state signals carry
         // SIG_F_PACKED2 rather than SIG_F_TWO_STATE)
         const rt_signal_t *sig = mgr->nets[g].sig;
         const bool two = sig != NULL
            ? !!(sig->shared.flags & (SIG_F_TWO_STATE | SIG_F_PACKED2))
            : net_two_state(mgr, g);
         const uint8_t init_v = two ? 0 : 3;
         if (unlikely(h->width > 1)) {
            bool any_test = false;
            for (uint32_t i = h->eg_lo; i < h->eg_hi; i++) {
               const uint32_t ent = mgr->net_groups[i];
               const uint32_t ek = SVSIM_NG_EDGE(ent);
               if (ek == SVSIM_EDGE_ANY) {
                  if (!(h->slink_in & SVSIM_SLINK_IN_DN)
                      || svsim_slink_bit0_initev(mgr, g))
                     any_test = true;
                  continue;
               }
               svsim_egroup_t *eg = &(mgr->groups[SVSIM_NG_GROUP(ent)]);
               if (!(h->slink_in & SVSIM_SLINK_IN_DN)
                   || svsim_slink_bit_initev(mgr, g, eg->bit)) {
                  eg->last_clk = init_v;
                  any_test = true;
               }
            }
            if (any_test)
               svsim_edge_test(mgr, g);
         }
         else if (!(h->slink_in & SVSIM_SLINK_IN_DN)
                  || svsim_slink_bit0_initev(mgr, g)) {
            h->last_clk = init_v;
            svsim_edge_test(mgr, g);
         }
      }
   }
   svsim_build_slclk(mgr);
}

////////////////////////////////////////////////////////////////////////////////
// External access to svsim-owned signals

// Writes the svsim value of net g into its kernel signal without an
// event: the kernel signal of a net nobody observed is stale, and a read
// or a new observer takes the current value from it (an event here would
// be spurious, and a deposit can run triggers of the reader itself)
static void svsim_sync_silent(rt_svsim_mgr_t *mgr, uint32_t g)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   rt_signal_t *sig = n->sig;
   if (sig == NULL || (h->flags & SVSIM_NET_FORCED))
      return;
   svsim_mem_unrelease(mgr, g);

   if (sig->shared.flags & SIG_F_PACKED) {
      const uint32_t sig_w = sig->bit_width;
      const uint32_t sig_nw = (sig_w + 63) / 64;
      const bool is4 = !!(sig->shared.flags & SIG_F_PACKED4);
      const bool two = !!(h->flags & SVSIM_NET_TWO_STATE);
      uint64_t *dst_a = (uint64_t *)sig->shared.data;
      uint64_t *dst_b = is4 ? dst_a + sig_nw : NULL;
      if (n->nelems > 1) {
         const svsim_mem_t *mm = net_mem(mgr, g);
         const uint8_t *ma = mem_a(mgr, g);
         const uint8_t *mb = two ? NULL : mem_b(mgr, g);
         for (uint32_t e = 0; e < n->nelems; e++) {
            for (uint32_t i = 0; i < h->width; i++) {
               const uint32_t msb_bit = n->sig_off + e * h->width + i;
               const uint32_t sbit = sig_w - 1 - msb_bit;
               const uint32_t dbit = h->width - 1 - i;
               const uint32_t w = dbit / 64;
               const uint64_t va =
                  (mem_plane_read_elem(ma, mm->esz, e, w) >> (dbit & 63)) & 1;
               const uint64_t vb = two ? 0
                  : ((mem_plane_read_elem(mb, mm->esz, e, w) >> (dbit & 63)) & 1);
               const uint64_t m = UINT64_C(1) << (sbit & 63);
               if (dst_b == NULL)
                  dst_a[sbit / 64] = (dst_a[sbit / 64] & ~m) | (va & ~vb ? m : 0);
               else {
                  dst_a[sbit / 64] = (dst_a[sbit / 64] & ~m) | (va ? m : 0);
                  dst_b[sbit / 64] = (dst_b[sbit / 64] & ~m) | (vb ? m : 0);
               }
            }
         }
         return;
      }

      const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      for (uint32_t i = 0; i < h->width; i++) {
         const uint32_t msb_bit = n->sig_off + i;
         const uint32_t sbit = sig_w - 1 - msb_bit;
         const uint32_t dbit = h->width - 1 - i;
         const uint32_t w = dbit / 64;
         const uint64_t va = (a[w] >> (dbit & 63)) & 1;
         const uint64_t vb = (b[w] >> (dbit & 63)) & 1;
         const uint64_t m = UINT64_C(1) << (sbit & 63);
         if (dst_b == NULL)
            dst_a[sbit / 64] = (dst_a[sbit / 64] & ~m) | (va & ~vb ? m : 0);
         else {
            dst_a[sbit / 64] = (dst_a[sbit / 64] & ~m) | (va ? m : 0);
            dst_b[sbit / 64] = (dst_b[sbit / 64] & ~m) | (vb ? m : 0);
         }
      }
      return;
   }

   const bool is_std = !!(sig->shared.flags & SIG_F_STD_LOGIC);
   svsim_encode_bytes(mgr, g, 0, n->nelems, is_std,
                      sig->shared.data + n->sig_off);
}

static bool svsim_has_reset_run(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
      if (mgr->disp[mgr->cw[i]].flags & SVSIM_CF_RESET_RUN)
         return true;
   }
   if (svsim_is_sequdp_out(mgr, g))
      return true;
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (!(h->slink_in & SVSIM_SLINK_IN_UP) || n->sig == NULL || n->sig_off < 0)
      return false;
   const int32_t g_lo = n->sig_off;
   const int32_t g_hi = n->sig_off + (int32_t)h->width;
   FOR_SIG_NETS(mgr, n->sig, cg) {
      const svsim_net_t *cn = &(mgr->nets[cg]);
      const svsim_hotrec_t *ch = &(mgr->hot[cg]);
      if (!ch->written || cn->nelems != 1 || cn->sig_off < g_lo
          || cn->sig_off + (int32_t)ch->width > g_hi)
         continue;
      for (uint32_t i = mgr->cw_lo[cg]; i < mgr->cw_lo[cg + 1]; i++) {
         if (mgr->disp[mgr->cw[i]].flags & SVSIM_CF_RESET_RUN)
            return true;
      }
   }
   return false;
}

static void svsim_sync_all_on(rt_model_t *m, rt_signal_t *sig)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   FOR_SIG_NETS(mgr, sig, g) {
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if (driven && !svsim_has_slink_up(mgr, g)
          && !(h->flags & SVSIM_NET_PUB))
         svsim_sync_silent(mgr, g);
   }
}

void rt_svsim_sync_to_signal(rt_model_t *m, rt_signal_t *sig)
{
   svsim_sync_all_on(m, sig);
}

void rt_svsim_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig)
{
   svsim_sync_all_on(m, sig);
}

void rt_svsim_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count)
{
   (void)offset;
   (void)count;
   svsim_sync_all_on(m, sig);
}

void rt_svsim_on_ext_deposit(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);
   // A value written into the kernel signal from outside (hierarchical
   // write, $readmemh into a published net) enters like an input.  A
   // scheduled deposit (a hierarchical non-blocking assignment, a VPI
   // put with a delay) changes the kernel signal only when it matures,
   // after this call: a net a cone writes, which svsim does not watch,
   // is watched from now on, with its kernel signal kept current so that
   // the change of the deposited bits is all that comes back
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   svsim_snapshot_shadows(mgr);
   FOR_SIG_NETS(mgr, sig, g) {
      svsim_check_fwdq(mgr, g);
      svsim_mem_unrelease(mgr, g);
      svsim_arm_writers(mgr, g);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if (driven && !svsim_has_slink_up(mgr, g)
          && !(h->flags & SVSIM_NET_PUB))
         svsim_sync_silent(mgr, g);
   }
   FOR_SIG_NETS(mgr, sig, g) {
      svsim_net_t *n = &(mgr->nets[g]);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      if (h->written && n->watch == NULL && n->sig != NULL) {
         h->flags |= SVSIM_NET_PUB | SVSIM_NET_WATCHED;
         svsim_need_marks(mgr, g);
         svsim_mtab_update(mgr, g);
         svsim_watch_input(m, mgr, g);
      }
      svsim_ingest_signal(mgr, g, model_blocking_update(m));
   }
}

void rt_svsim_on_observer_attached(rt_model_t *m, rt_signal_t *sig)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);
   // A new kernel reader: keep the signal current from now on
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   FOR_SIG_NETS(mgr, sig, g) {
      if (unlikely(mgr->mt != NULL
                   && (g >= mgr->mt->dly_cap || !mgr->mt->dly_bdy[g])))
         rt_svsim_mt_demote(mgr);
      // A clock bit through a slice link (svsim_build_slclk) keeps no
      // store of its own: the kernel reads the bits of the signal, which
      // the net that drives them keeps current.  A quiet copy is quiet no
      // longer (svsim_fwdq_unquiet)
      if (unlikely(mgr->dclk_active && mgr->dclk_flag[g]))
         svsim_dclk_off(mgr);
      if (unlikely(mgr->hot[g].flags & SVSIM_NET_FWDQ) && mgr->edge_fwd)
         svsim_fwdq_unquiet(mgr, g);
      svsim_mem_unrelease(mgr, g);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if (driven && !svsim_has_slink_up(mgr, g)
          && !(h->flags & SVSIM_NET_WATCHED)) {
         if (!(h->flags & SVSIM_NET_PUB))
            svsim_sync_silent(mgr, g);
         if (mgr->t0_pending && !mgr->in_reset
             && mgr->phase == PHASE_AFTER) {
            // Attached before the simulation starts (a start-of-simulation
            // callback), not by a process waiting at 0+0: the value an
            // always_comb block computed in the reset passes is one the
            // kernel gives the net at 0+0, an event for this observer
            // then (svsim_t0_events)
            if (svsim_has_reset_run(mgr, g))
               APUSH(mgr->t0ev, g);
         }
         h->flags |= SVSIM_NET_PUB | SVSIM_NET_WATCHED;
         svsim_need_marks(mgr, g);
         svsim_mtab_update(mgr, g);
         if (unlikely(mgr->luts_fast_flags))
            svsim_luts_drop_fast(mgr, true);
      }
   }
   sig->shared.flags |= SIG_F_OBSERVED;
}

void rt_svsim_on_hier_bound(rt_model_t *m, rt_signal_t *sig)
{
   // A hierarchical reference bound to SIG may read or deposit elements
   // without attaching a kernel event wait.  Keep multi-element unpacked
   // memories eligible for svsim_silent_mem (SVSIM_NET_PUB without
   // SVSIM_NET_WATCHED or SIG_F_OBSERVED), so element-by-element deposits
   // update sig->shared.data directly instead of splitting nexuses; if a
   // kernel process or observer later waits on SIG, x_sched_event or
   // model_set_event_cb calls rt_svsim_on_observer_attached to upgrade it.
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;

   bool any_net = false;
   bool all_unpacked_mem = true;
   FOR_SIG_NETS(mgr, sig, g) {
      any_net = true;
      const svsim_net_t *n = &(mgr->nets[g]);
      if (n->nelems <= 1 || n->sig == NULL
          || (n->sig->shared.flags & SIG_F_PACKED)) {
         all_unpacked_mem = false;
         break;
      }
   }

   if (!any_net || !all_unpacked_mem) {
      rt_svsim_on_observer_attached(m, sig);
      return;
   }

   FOR_SIG_NETS(mgr, sig, g) {
      if (unlikely(mgr->mt != NULL
                   && (g >= mgr->mt->dly_cap || !mgr->mt->dly_bdy[g])))
         rt_svsim_mt_demote(mgr);
      if (unlikely(mgr->dclk_active && mgr->dclk_flag[g]))
         svsim_dclk_off(mgr);
      if (unlikely(mgr->hot[g].flags & SVSIM_NET_FWDQ) && mgr->edge_fwd)
         svsim_fwdq_unquiet(mgr, g);
      svsim_mem_unrelease(mgr, g);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if (driven && !svsim_has_slink_up(mgr, g)
          && !(h->flags & SVSIM_NET_PUB)) {
         svsim_sync_silent(mgr, g);
         h->flags |= SVSIM_NET_PUB;
         svsim_need_marks(mgr, g);
         svsim_mtab_update(mgr, g);
         if (unlikely(mgr->luts_fast_flags))
            svsim_luts_drop_fast(mgr, true);
      }
   }
}


svsim_hdl_t rt_svsim_hdl_net(rt_model_t *m, rt_scope_t *scope,
                             vlog_node_t decl, uint32_t *g)
{
   // A run-time tool names DECL of the instance SCOPE (a uvm_hdl_* path
   // the access plan could not see): where its value is

   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || scope == NULL)
      return SVSIM_HDL_KERNEL;

   for (unsigned i = 0; i < mgr->insts.count; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      if (inst->scope != scope)
         continue;

      tree_t block = scope->where;
      if (block == NULL || tree_kind(block) != T_BLOCK
          || tree_decls(block) == 0)
         break;
      tree_t hier = tree_decl(block, 0);
      if (tree_kind(hier) != T_HIER || tree_kind(tree_ref(hier)) != T_VERILOG)
         break;
      vlog_node_t body = tree_vlog(tree_ref(hier));
      const int ndecls = vlog_decls(body);

      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const uint32_t di = d->nets[k].decl;
         if (di == SVSIM_NONE || di >= (uint32_t)ndecls
             || vlog_decl(body, di) != decl)
            continue;

         const uint32_t gk = inst->net_ids[k];
         if (gk == SVSIM_NONE)
            continue;
         else if (mgr->net_dead != NULL && mgr->net_dead[gk])
            return SVSIM_HDL_DEAD;
         else if (mgr->nets[gk].sig != NULL)
            return SVSIM_HDL_KERNEL;   // Synchronised on access
         else if (mgr->nets[gk].nelems != 1)
            return SVSIM_HDL_DEAD;     // Not supported yet

         *g = gk;
         return SVSIM_HDL_ARENA;
      }
      break;
   }

   return SVSIM_HDL_KERNEL;
}

void rt_svsim_hdl_read(rt_model_t *m, uint32_t g, uint32_t offset,
                       uint32_t count, uint8_t *bytes)
{
   // Bits [offset, offset + count) from the MSB of a net only svsim holds,
   // as kernel values (bit 0 the A plane, bit 1 the B plane)

   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   assert(mgr != NULL && g < mgr->nnets);
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   svsim_check_fwdq(mgr, g);

   const uint32_t width = mgr->hot[g].width;
   const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   for (uint32_t i = 0; i < count; i++) {
      const uint32_t bit = width - 1 - (offset + i);
      bytes[i] = ((a[bit / 64] >> (bit & 63)) & 1)
         | (((b[bit / 64] >> (bit & 63)) & 1) << 1);
   }
}

void rt_svsim_hdl_deposit(rt_model_t *m, uint32_t g, uint32_t offset,
                          uint32_t count, const uint8_t *bytes)
{
   // A deposit into a net only svsim holds: an input of its readers until
   // a cone writes it again, as a deposit on a kernel signal

   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   assert(mgr != NULL && g < mgr->nnets);
   svsim_snapshot_shadows(mgr);
   svsim_check_fwdq(mgr, g);
   svsim_arm_writers(mgr, g);
   if (unlikely(mgr->cen != NULL))
      census_ingress(mgr, g);

   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const uint32_t words = h->nwords;
   uint64_t buf[8], *a = buf, *b = buf + 4, *heap = NULL;
   if (words > 4) {
      heap = xmalloc_array(words * 2, sizeof(uint64_t));
      a = heap;
      b = heap + words;
   }
   memcpy(a, net_a(mgr, g), words * sizeof(uint64_t));
   memcpy(b, net_b(mgr, g), words * sizeof(uint64_t));

   for (uint32_t i = 0; i < count; i++) {
      const uint32_t bit = h->width - 1 - (offset + i);
      const uint64_t mask = UINT64_C(1) << (bit & 63);
      a[bit / 64] = (a[bit / 64] & ~mask) | ((bytes[i] & 1) ? mask : 0);
      b[bit / 64] = (b[bit / 64] & ~mask) | ((bytes[i] & 2) ? mask : 0);
   }

   rt_svsim_ingress(mgr, g, a, b, model_blocking_update(m));
   free(heap);
}

// A process or VPI writes bits [offset, offset + count) (from the MSB) of
// a net a cone drives: the kernel signal takes the value and so does the
// svsim net, until the cone runs again; a memory reads only the elements
// written
static void svsim_ext_write(rt_model_t *m, rt_signal_t *sig, uint32_t offset,
                            uint32_t count)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   const bool blocking = model_blocking_update(m);
   FOR_SIG_NETS(mgr, sig, g) {
      const svsim_net_t *n = &(mgr->nets[g]);
      if (offset >= n->sig_off + mgr->hot[g].width * n->nelems
          || offset + count <= n->sig_off)
         continue;   // Another net on the signal
      svsim_check_fwdq(mgr, g);
      svsim_arm_writers(mgr, g);
      if (unlikely(mgr->cen != NULL))
         census_ingress(mgr, g);   // A write from outside
      if (!svsim_ingest_bits(mgr, g, offset, offset + count, blocking))
         svsim_ingest_signal(mgr, g, blocking);
   }
}

// No bit of net g is forced any more (the release of a force, the
// deassign of a procedural assign): its stores, its readers and writers
// and the stores of unmarked nets take the paths without checks again,
// so a hold costs nothing once none is active
static void svsim_unforce(rt_svsim_mgr_t *mgr, uint32_t g)
{
   assert(mgr->hot[g].flags & SVSIM_NET_FORCED);
   assert(mgr->nforced > 0);
   mgr->hot[g].flags &= ~SVSIM_NET_FORCED;
   svsim_mtab_update(mgr, g);
   svsim_unpin_net(mgr, g);

   if (--mgr->nforced == 0) {
      mgr->slow_eval = mgr->mark_hook;
      mgr->all_marked = false;
      for (unsigned i = 0; i < mgr->insts.count; i++) {
         svsim_inst_t *inst = &(mgr->insts.items[i]);
         inst->ctx->mark_all = !mgr->unmarked || inst->need_marks;
      }
   }
}

static bool svsim_force_wakes(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t g);

static void svsim_set_forced(rt_model_t *m, rt_signal_t *sig)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   FOR_SIG_NETS(mgr, sig, g) {
      svsim_check_fwdq(mgr, g);
      svsim_mem_unrelease(mgr, g);
      svsim_slink_unprime(mgr, g);
      const bool was = !!(mgr->hot[g].flags & SVSIM_NET_FORCED);
      mgr->hot[g].flags |= SVSIM_NET_FORCED;
      svsim_mtab_update(mgr, g);
      svsim_pin_net(mgr, g, !was);
      mgr->nforced += !was;
      if (mgr->nforced > 0)
         mgr->slow_eval = true;

      // A block that assigns a variable before it reads it does not have
      // it in its read set (early_stmt in svsim-lower.c), but runs again
      // when it is forced, as a block that reads it would: it computes
      // its other outputs from the forced value.  One that only writes it
      // does not (svsim_force_wakes).
      for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
         const uint32_t w = mgr->cw[i];
         if (!svsim_force_wakes(mgr, w, g))
            continue;
         if (unlikely(mgr->edge_fwd && (mgr->disp[w].flags & SVSIM_CF_COPY)))
            svsim_edge_fwd_off(mgr);
         bits_set(&(mgr->l0), w);
      }
   }

   // Every store marks from now on, so that a forced value is put back
   // at once (SVSIM_NET_UNMARKED)
   if (!mgr->all_marked) {
      for (unsigned i = 0; i < mgr->insts.count; i++)
         mgr->insts.items[i].ctx->mark_all = 1;
      mgr->all_marked = true;
   }
}

typedef struct {
   vlog_node_t decl;
   vlog_node_t ctrl;     // First event control
   bool        found;
} svsim_sens_find_t;

static void svsim_find_ctrl_cb(vlog_node_t v, void *arg)
{
   svsim_sens_find_t *sf = arg;
   if (sf->ctrl == NULL && vlog_kind(v) == V_EVENT_CONTROL)
      sf->ctrl = v;
}

static void svsim_find_ref_cb(vlog_node_t v, void *arg)
{
   svsim_sens_find_t *sf = arg;
   if (vlog_kind(v) == V_REF && vlog_has_ref(v) && vlog_ref(v) == sf->decl)
      sf->found = true;
}

static bool svsim_force_wakes(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t g)
{
   // Whether a force of net g, which combinational process id writes,
   // runs the process again: the kernel runs it on an event of its event
   // control (always_comb has its sensitivity made explicit), so a block
   // that only writes the net does not run, nor does a continuous
   // assignment to a variable
   const uint8_t kind = mgr->disp[id].kind;
   if (kind != SVSIM_CONE_COMB && kind != SVSIM_CONE_ASSIGN)
      return true;
   svsim_sens_find_t sf = { .decl = svsim_write_decl(mgr, id, g) };
   if (sf.decl == NULL)
      return true;
   else if (kind == SVSIM_CONE_ASSIGN)
      return vlog_kind(sf.decl) != V_VAR_DECL;
   const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
   vlog_node_t body = svsim_inst_body(inst);
   if (mgr->cone_stmt[id] == SVSIM_NONE
       || mgr->cone_stmt[id] >= vlog_stmts(body))
      return true;
   vlog_visit(vlog_stmt(body, mgr->cone_stmt[id]), svsim_find_ctrl_cb, &sf);
   if (sf.ctrl == NULL)
      return true;
   vlog_visit(sf.ctrl, svsim_find_ref_cb, &sf);
   return sf.found;
}

// A force from outside (VPI, $deposit-like tools) is seen at once, as the
// forced value of a variable is in the kernel (vpi_write_signal): bits
// still forced are released without the island hooks, so that the
// deposit takes, and the force keeps the value from the next delta cycle
static void svsim_force_prepare(rt_model_t *m, rt_signal_t *sig,
                                uint32_t offset, uint32_t count)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   bool forced = false;
   FOR_SIG_NETS(mgr, sig, g)
      forced |= !!(mgr->hot[g].flags & SVSIM_NET_FORCED);
   if (forced)
      model_svsim_release(m, sig, offset, count);
}

// Whether every svsim net on kernel signal sig is 2-state (--2state)
static bool svsim_sig_two_state(rt_svsim_mgr_t *mgr, rt_signal_t *sig)
{
   if (mgr == NULL || mgr->sig_map == NULL)
      return false;
   bool any = false;
   FOR_SIG_NETS(mgr, sig, g) {
      if (!net_two_state(mgr, g))
         return false;
      any = true;
   }
   return any;
}

static void svsim_sync_before_partial_write(rt_model_t *m, rt_signal_t *sig)
{
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   FOR_SIG_NETS(mgr, sig, g) {
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if (!(h->flags & SVSIM_NET_MEM) && driven && !svsim_has_slink_up(mgr, g)
          && !(h->flags & (SVSIM_NET_PUB | SVSIM_NET_FORCED)))
         svsim_sync_silent(mgr, g);
   }
}

static bool svsim_assign_net(rt_svsim_mgr_t *mgr, uint32_t g);

static bool svsim_vhold_net(rt_svsim_mgr_t *mgr, uint32_t g, uint32_t offset,
                            uint32_t count, bool net)
{
   // A value put on bits of net g stays: on a net that continuous
   // assignments write until they change its value, on a variable that a
   // combinational process writes until the process runs again
   const svsim_net_t *n = &(mgr->nets[g]);
   return ((net && svsim_assign_net(mgr, g))
           || svsim_comb_writer(mgr, g) != SVSIM_NONE)
      && offset < n->sig_off + mgr->hot[g].width && offset + count > n->sig_off;
}

static void svsim_vhold_save(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                             uint32_t offset, uint32_t count,
                             svsim_vhold_saves_t *saves)
{
   if (mgr == NULL || mgr->sig_map == NULL
       || !(sig->shared.flags & (SIG_F_VPI_HELD | SIG_F_VPI_PUT)))
      return;
   const bool net = !!(sig->shared.flags & SIG_F_VPI_HELD);
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   FOR_SIG_NETS(mgr, sig, g) {
      if (!svsim_vhold_net(mgr, g, offset, count, net))
         continue;
      const uint32_t nw = mgr->hot[g].nwords;
      svsim_vhold_save_t sv = {
         .g = g,
         .a = xmalloc_array(2 * nw, sizeof(uint64_t)),
      };
      sv.b = sv.a + nw;
      svsim_check_fwdq(mgr, g);
      memcpy(sv.a, net_a(mgr, g), nw * sizeof(uint64_t));
      memcpy(sv.b, net_b(mgr, g), nw * sizeof(uint64_t));
      APUSH(*saves, sv);
   }
}

static void svsim_vhold_writers(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // The writers of net g run one at a time through svsim_vhold_chunk, a
   // copy too rather than the runtime (svsim_forward).  Copies of nets
   // keep storage of their own when the net has several writers
   // (svsim_vhold_pre changes its value while one runs).
   if (mgr->cw_lo[g + 1] - mgr->cw_lo[g] > 1)
      svsim_edge_fwd_off(mgr);
   for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
      const uint32_t id = mgr->cw[i];
      svsim_disp_t *e = &(mgr->disp[id]);
      if (mgr->dclk_active && mgr->dclk_cone[id])
         svsim_dclk_off(mgr);
      if (mgr->edge_fwd && (e->flags & SVSIM_CF_COPY))
         svsim_edge_fwd_off(mgr);
      if (e->fn == svsim_vhold_chunk && !e->native)
         continue;   // Wrapped for another net

      svsim_vwrap_t vw = { .id = id, .native = e->native };
      memcpy(&(vw.fn), &(e->fn), sizeof(void *));
      for (uint32_t k = 0; k < mgr->nnets; k++) {
         if (svsim_cone_writes(mgr, id, k))
            APUSH(vw.nets, k);
      }
      APUSH(mgr->vwraps, vw);
      e->fn = svsim_vhold_chunk;
      e->native = 0;

      if (e->lut) {
         e->lut = 0;
         if (mgr->lut_mask != NULL)
            mgr->lut_mask[id >> 6] &= ~(UINT64_C(1) << (id & 63));
      }
      e->run_n = 1;
      for (uint32_t p = id; p-- > 0 && id - p <= SVSIM_RUN_MAX; ) {
         if (mgr->disp[p].run_n > id - p)
            mgr->disp[p].run_n = id - p;
      }
   }
}

static svsim_vhold_t *svsim_vhold_new(rt_svsim_mgr_t *mgr, uint32_t g)
{
   const uint32_t nw = mgr->hot[g].nwords;
   const svsim_vhold_t new = {
      .g    = g,
      .mask = xcalloc_array(9 * nw, sizeof(uint64_t)),
   };
   APUSH(mgr->vholds, new);
   svsim_vhold_t *h = &(mgr->vholds.items[mgr->vholds.count - 1]);
   h->fmask = h->mask + nw;
   h->cmask = h->fmask + nw;
   h->val_a = h->cmask + nw;
   h->val_b = h->val_a + nw;
   h->drv_a = h->val_b + nw;
   h->drv_b = h->drv_a + nw;
   h->pre_a = h->drv_b + nw;
   h->pre_b = h->pre_a + nw;
   svsim_vhold_writers(mgr, g);
   return h;
}

static bool svsim_assign_net(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // Net g has continuous assignments as its writers: a release gives it
   // the value they give it (IEEE 1800-2017 10.6.2)
   if (mgr->nets[g].nelems != 1 || mgr->cw_lo[g] == mgr->cw_lo[g + 1])
      return false;
   for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++) {
      const uint8_t kind = mgr->disp[mgr->cw[i]].kind;
      if (kind != SVSIM_CONE_ASSIGN && kind != SVSIM_CONE_CONNECT)
         return false;
   }
   return true;
}

static void svsim_vhold_force_save(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count,
                                   svsim_vhold_saves_t *saves)
{
   // The values of the nets that continuous assignments write before bits
   // of signal sig are forced (svsim_vhold_force_take)
   if (mgr == NULL || mgr->sig_map == NULL)
      return;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   FOR_SIG_NETS(mgr, sig, g) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *nh = &(mgr->hot[g]);
      if (!svsim_assign_net(mgr, g) || offset >= n->sig_off + nh->width
          || offset + count <= n->sig_off)
         continue;
      const uint32_t nw = nh->nwords;
      svsim_vhold_save_t sv = {
         .g = g,
         .a = xmalloc_array(2 * nw, sizeof(uint64_t)),
      };
      sv.b = sv.a + nw;
      svsim_check_fwdq(mgr, g);
      memcpy(sv.a, net_a(mgr, g), nw * sizeof(uint64_t));
      memcpy(sv.b, net_b(mgr, g), nw * sizeof(uint64_t));
      APUSH(*saves, sv);
   }
}

static void svsim_vhold_force_take(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                                   uint32_t offset, uint32_t count,
                                   svsim_vhold_saves_t *saves)
{
   // Bits [offset, offset + count) of signal sig are forced: those of nets
   // that continuous assignments write keep the value the assignments give
   // them, which they take when released, as the kernel does
   // (release_signal_now).  A value put before is not kept.
   if (unlikely(mgr != NULL && mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   for (unsigned i = 0; i < saves->count; i++) {
      const svsim_vhold_save_t *sv = &(saves->items[i]);
      const uint32_t g = sv->g;
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *nh = &(mgr->hot[g]);
      // The forced value is that of the kernel signal
      uint64_t buf[8], *a = buf, *b = buf + 4, *heap = NULL;
      if (nh->nwords > 4) {
         heap = xmalloc_array(2 * nh->nwords, sizeof(uint64_t));
         a = heap;
         b = heap + nh->nwords;
      }
      svsim_read_signal(mgr, g, a, b);
      svsim_vhold_t *h = svsim_vhold_find(mgr, g);
      if (h == NULL)
         h = svsim_vhold_new(mgr, g);
      const uint32_t lo = MAX(offset, (uint32_t)n->sig_off);
      const uint32_t hi = MIN(offset + count, n->sig_off + nh->width);
      for (uint32_t k = lo; k < hi; k++) {
         const uint32_t bit = nh->width - 1 - (k - n->sig_off);
         const uint32_t w = bit / 64;
         const uint64_t m = UINT64_C(1) << (bit & 63);
         if (!((h->mask[w] | h->fmask[w]) & m)) {
            h->drv_a[w] = (h->drv_a[w] & ~m) | (sv->a[w] & m);
            h->drv_b[w] = (h->drv_b[w] & ~m) | (sv->b[w] & m);
         }
         h->mask[w] &= ~m;
         h->fmask[w] |= m;
         h->val_a[w] = (h->val_a[w] & ~m) | (a[w] & m);
         h->val_b[w] = (h->val_b[w] & ~m) | (b[w] & m);
      }
      free(heap);
      free(sv->a);
   }
   ACLEAR(*saves);
}

static void svsim_vhold_keep(rt_svsim_mgr_t *mgr, uint32_t g,
                             uint32_t offset, uint32_t count)
{
   // Bits [offset, offset + count) of the signal of net g, a variable a
   // combinational process writes, are released: they keep their value
   // until the process runs again (IEEE 1800-2017 10.6.2), when an input
   // changes, even if a cone that reads nothing new runs it
   const uint32_t id = svsim_comb_writer(mgr, g);
   if (id == SVSIM_NONE || bits_test(&(mgr->l0), id))
      return;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t width = mgr->hot[g].width;
   const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   svsim_vhold_t *h = svsim_vhold_find(mgr, g);
   if (h == NULL)
      h = svsim_vhold_new(mgr, g);
   const uint32_t lo = MAX(offset, (uint32_t)n->sig_off);
   const uint32_t hi = MIN(offset + count, n->sig_off + width);
   for (uint32_t k = lo; k < hi; k++) {
      const uint32_t bit = width - 1 - (k - n->sig_off);
      const uint32_t w = bit / 64;
      const uint64_t m = UINT64_C(1) << (bit & 63);
      h->cmask[w] |= m;
      h->val_a[w] = (h->val_a[w] & ~m) | (a[w] & m);
      h->val_b[w] = (h->val_b[w] & ~m) | (b[w] & m);
   }
   svsim_vhold_inputs(mgr, h, true);
}

static bool svsim_vhold_release(rt_svsim_mgr_t *mgr, uint32_t g,
                                uint32_t offset, uint32_t count)
{
   // Bits [offset, offset + count) of the signal of net g are released:
   // those that a continuous assignment writes take the value it gives
   // them now (svsim_vhold_force_take), with no cone run
   svsim_vhold_t *h = svsim_vhold_find(mgr, g);
   if (h == NULL)
      return false;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t width = mgr->hot[g].width;
   const bool two = net_two_state(mgr, g);
   uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   const uint32_t lo = MAX(offset, (uint32_t)n->sig_off);
   const uint32_t hi = MIN(offset + count, n->sig_off + width);
   bool any = false;
   for (uint32_t k = lo; k < hi; k++) {
      const uint32_t bit = width - 1 - (k - n->sig_off);
      const uint32_t w = bit / 64;
      const uint64_t m = UINT64_C(1) << (bit & 63);
      if (!(h->fmask[w] & m))
         continue;
      h->fmask[w] &= ~m;
      a[w] = (a[w] & ~m) | (h->drv_a[w] & m);
      if (!two)
         b[w] = (b[w] & ~m) | (h->drv_b[w] & m);
      any = true;
   }
   if (mgr->hot[g].aux & SVSIM_HAUX_VAL1_WATCH)
      svsim_sync_val1_net(mgr, g);
   svsim_vhold_prune(mgr);
   return any;
}

static void svsim_vhold_take(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                             uint32_t offset, uint32_t count,
                             svsim_vhold_saves_t *saves)
{
   // Bits [offset, offset + count) of signal sig (from its left) took a
   // value put from VPI: those of nets that continuous assignments write
   // keep it until an assignment changes their value, those of a variable
   // a combinational process writes until the process runs again, except
   // bits that are forced
   if (unlikely(mgr != NULL && mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   for (unsigned i = 0; i < saves->count; i++) {
      const svsim_vhold_save_t *sv = &(saves->items[i]);
      const uint32_t g = sv->g;
      const svsim_net_t *n = &(mgr->nets[g]);
      const uint32_t width = mgr->hot[g].width;
      const uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
      const bool comb = svsim_comb_writer(mgr, g) != SVSIM_NONE;
      const bool assign = svsim_assign_net(mgr, g);

      svsim_vhold_t *h = svsim_vhold_find(mgr, g);
      const uint32_t lo = MAX(offset, (uint32_t)n->sig_off);
      const uint32_t hi = MIN(offset + count, n->sig_off + width);
      for (uint32_t k = lo; k < hi; k++) {
         const uint32_t bit = width - 1 - (k - n->sig_off);
         const uint32_t w = bit / 64;
         const uint64_t m = UINT64_C(1) << (bit & 63);
         const bool held = h != NULL && ((h->mask[w] | h->cmask[w]) & m);
         if (!held && !((a[w] ^ sv->a[w]) & m) && !((b[w] ^ sv->b[w]) & m))
            continue;   // The value it has: nothing to keep
         else if ((h != NULL && (h->fmask[w] & m))
                  || (!assign && signal_is_forced(sig, k, 1)))
            continue;   // The forced bits of a net assignments write
                        // are those of fmask: the kernel signal may
                        // have the force on all its bits
         if (h == NULL)
            h = svsim_vhold_new(mgr, g);
         if (comb) {
            if (!(h->cmask[w] & m)) {   // The value it gave (svsim_vhold_cdrop)
               h->drv_a[w] = (h->drv_a[w] & ~m) | (sv->a[w] & m);
               h->drv_b[w] = (h->drv_b[w] & ~m) | (sv->b[w] & m);
            }
            h->cmask[w] |= m;
         }
         else if (!held) {
            h->mask[w] |= m;
            h->drv_a[w] = (h->drv_a[w] & ~m) | (sv->a[w] & m);
            h->drv_b[w] = (h->drv_b[w] & ~m) | (sv->b[w] & m);
         }
         h->val_a[w] = (h->val_a[w] & ~m) | (a[w] & m);
         h->val_b[w] = (h->val_b[w] & ~m) | (b[w] & m);
      }
      if (comb && h != NULL) {
         svsim_vhold_inputs(mgr, h, true);   // From this put on
         if (bits_test(&(mgr->l0), svsim_comb_writer(mgr, g)))
            h->stale = true;   // It runs after the put
      }
      free(sv->a);
   }
   ACLEAR(*saves);
}

static void svsim_vhold_note(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                             svsim_vhold_saves_t *saves)
{
   // A put, force or release changed nets of signal sig (their values
   // before in saves): a value put on a variable whose combinational
   // process reads one is not kept, the process runs again even if the
   // value changes back
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   for (unsigned i = 0; i < saves->count; i++) {
      const svsim_vhold_save_t *sv = &(saves->items[i]);
      const uint32_t g = sv->g;
      bool changed = false;
      for (uint32_t w = 0; w < mgr->hot[g].nwords && !changed; w++)
         changed = net_a(mgr, g)[w] != sv->a[w] || net_b(mgr, g)[w] != sv->b[w];
      for (unsigned j = 0; changed && j < mgr->vholds.count; j++) {
         svsim_vhold_t *h = &(mgr->vholds.items[j]);
         if (h->inputs.count == 0)
            continue;
         const uint32_t id = mgr->cw[mgr->cw_lo[h->g]];
         const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
         const svsim_desc_t *d = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
         for (uint32_t r = 0; r < cd->nreads; r++) {
            if (inst->net_ids[d->list[cd->reads + r]] == g) {
               h->stale = true;
               break;
            }
         }
      }
      free(sv->a);
   }
   ACLEAR(*saves);
}

__attribute__((noinline))
static void svsim_vhold_input(rt_svsim_mgr_t *mgr, uint32_t g)
{
   // Kernel signal of input net g changed: a value put on a variable whose
   // combinational process reads it is not kept (svsim_vhold_note)
   for (unsigned j = 0; j < mgr->vholds.count; j++) {
      svsim_vhold_t *h = &(mgr->vholds.items[j]);
      if (h->inputs.count == 0)
         continue;
      const uint32_t id = mgr->cw[mgr->cw_lo[h->g]];
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[mgr->cone_local[id]]);
      for (uint32_t r = 0; r < cd->nreads; r++) {
         if (inst->net_ids[d->list[cd->reads + r]] == g) {
            h->stale = true;
            break;
         }
      }
   }
}

static void svsim_vhold_note_save(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                                  svsim_vhold_saves_t *saves)
{
   if (mgr == NULL || mgr->vholds.count == 0 || mgr->sig_map == NULL)
      return;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   FOR_SIG_NETS(mgr, sig, g) {
      if (mgr->nets[g].nelems != 1)
         continue;
      const uint32_t nw = mgr->hot[g].nwords;
      svsim_vhold_save_t sv = {
         .g = g,
         .a = xmalloc_array(2 * nw, sizeof(uint64_t)),
      };
      sv.b = sv.a + nw;
      svsim_check_fwdq(mgr, g);
      memcpy(sv.a, net_a(mgr, g), nw * sizeof(uint64_t));
      memcpy(sv.b, net_b(mgr, g), nw * sizeof(uint64_t));
      APUSH(*saves, sv);
   }
}

static void svsim_vhold_cdrop_h(rt_svsim_mgr_t *mgr, svsim_vhold_t *h,
                                uint32_t offset, uint32_t count)
{
   // Bits [offset, offset + count) of the signal of net h->g are forced: a
   // value put on a variable a combinational process writes is not kept.
   // Those of a variable a continuous assignment writes take the value it
   // gave them (svsim_vhold_take), as the kernel's driver has, which the
   // force notes for a release
   const uint32_t g = h->g;
   const uint32_t id = svsim_comb_writer(mgr, g);
   const bool drv = id != SVSIM_NONE && mgr->disp[id].kind == SVSIM_CONE_ASSIGN;
   if (drv && unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   const svsim_net_t *n = &(mgr->nets[g]);
   const uint32_t width = mgr->hot[g].width;
   const bool two = net_two_state(mgr, g);
   uint64_t *a = net_a(mgr, g), *b = net_b(mgr, g);
   const uint32_t lo = MAX(offset, (uint32_t)n->sig_off);
   const uint32_t hi = MIN(offset + count, n->sig_off + width);
   bool any = false;
   for (uint32_t k = lo; k < hi; k++) {
      const uint32_t bit = width - 1 - (k - n->sig_off);
      const uint32_t w = bit / 64;
      const uint64_t m = UINT64_C(1) << (bit & 63);
      if (!(h->cmask[w] & m))
         continue;
      any = true;
      h->cmask[w] &= ~m;
      if (drv) {
         a[w] = (a[w] & ~m) | (h->drv_a[w] & m);
         if (!two)
            b[w] = (b[w] & ~m) | (h->drv_b[w] & m);
      }
   }
   if (any && drv && (mgr->hot[g].aux & SVSIM_HAUX_VAL1_WATCH))
      svsim_sync_val1_net(mgr, g);
}

static void svsim_vhold_cdrop(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                              uint32_t offset, uint32_t count)
{
   // Bits [offset, offset + count) of signal sig are forced
   if (mgr == NULL || mgr->vholds.count == 0)
      return;
   for (unsigned i = 0; i < mgr->vholds.count; i++) {
      svsim_vhold_t *h = &(mgr->vholds.items[i]);
      if (mgr->nets[h->g].sig == sig)
         svsim_vhold_cdrop_h(mgr, h, offset, count);
   }
   svsim_vhold_prune(mgr);
}

bool rt_svsim_put_bytes(rt_model_t *m, rt_signal_t *sig,
                        const uint8_t *bytes, uint32_t offset, uint32_t count,
                        bool is_force)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr != NULL)
      svsim_snapshot_shadows(mgr);
   rt_svsim_mem_unrelease(m, sig);   // Before the kernel copy changes

   uint8_t buf[64], *two = NULL;
   if (is_force && !(sig->shared.flags & SIG_F_STD_LOGIC)
       && svsim_sig_two_state(mgr, sig)) {
      // A value forced on a 2-state net is 2-state, unknown bits 0 (one
      // byte per bit, b << 1 | a), as the RTL islands keep it
      two = count > sizeof(buf) ? xmalloc(count) : buf;
      for (uint32_t i = 0; i < count; i++)
         two[i] = (bytes[i] & 3) == 1;
      bytes = two;
   }
   bool silent = !is_force && mgr != NULL && mgr->sig_map != NULL;
   if (silent) {
      FOR_SIG_NETS(mgr, sig, g)
         silent &= svsim_silent_mem(mgr, g);
   }
   if (!silent)
      svsim_sync_before_partial_write(m, sig);

   svsim_vhold_saves_t saves = AINIT, notes = AINIT;
   svsim_vhold_note_save(mgr, sig, &notes);
   if (is_force) {
      svsim_vhold_cdrop(mgr, sig, offset, count);
      svsim_vhold_force_save(mgr, sig, offset, count, &saves);
      svsim_force_prepare(m, sig, offset, count);
      deposit_signal(m, sig, bytes, offset, count);
      rt_island_force_unowned_bytes(m, sig, bytes, offset, count);
      svsim_set_forced(m, sig);
   }
   else if (silent)
      memcpy(sig->shared.data + offset, bytes, count);   // svsim_silent_mem
   else {
      svsim_vhold_save(mgr, sig, offset, count, &saves);
      deposit_signal(m, sig, bytes, offset, count);
   }
   svsim_ext_write(m, sig, offset, count);
   if (notes.count > 0)
      svsim_vhold_note(mgr, sig, &notes);
   if (saves.count > 0 && is_force)
      svsim_vhold_force_take(mgr, sig, offset, count, &saves);
   else if (saves.count > 0)
      svsim_vhold_take(mgr, sig, offset, count, &saves);
   if (two != buf)
      free(two);
   return true;
}

bool rt_svsim_put_packed(rt_model_t *m, rt_signal_t *sig, uint32_t msb_off,
                         uint32_t count, uint64_t a_val, uint64_t b_val,
                         uint32_t src_flags, bool is_force)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr != NULL)
      svsim_snapshot_shadows(mgr);
   rt_svsim_mem_unrelease(m, sig);   // Before the kernel copy changes
   svsim_sync_before_partial_write(m, sig);

   uint64_t buf[4], *two = NULL;
   if (is_force && !(src_flags & PACK_SRC_VEC2)
       && svsim_sig_two_state(*rt_svsim_model_ref(m), sig)) {
      // A value forced on a 2-state net is 2-state, unknown bits 0, as
      // the RTL islands keep it
      if (src_flags & PACK_SRC_SCALAR)
         a_val &= ~b_val;
      else {
         const uint32_t nw = (count + 63) / 64;
         const uint64_t *sa = (const uint64_t *)(uintptr_t)a_val;
         const uint64_t *sb = (const uint64_t *)(uintptr_t)b_val;
         two = nw > ARRAY_LEN(buf) ? xmalloc_array(nw, sizeof(uint64_t)) : buf;
         for (uint32_t w = 0; w < nw; w++)
            two[w] = sa[w] & ~sb[w];
         a_val = (uintptr_t)two;
      }
      b_val = 0;
      src_flags |= PACK_SRC_VEC2;
   }

   svsim_vhold_saves_t saves = AINIT, notes = AINIT;
   svsim_vhold_note_save(mgr, sig, &notes);
   if (is_force) {
      svsim_vhold_cdrop(mgr, sig, msb_off, count);
      svsim_vhold_force_save(mgr, sig, msb_off, count, &saves);
      svsim_force_prepare(m, sig, msb_off, count);
      rt_island_deposit_unowned_packed(m, sig, msb_off, count, a_val, b_val,
                                       src_flags);
      rt_island_force_unowned_packed(m, sig, msb_off, count, a_val, b_val,
                                     src_flags);
      svsim_set_forced(m, sig);
   }
   else {
      svsim_vhold_save(mgr, sig, msb_off, count, &saves);
      rt_island_deposit_unowned_packed(m, sig, msb_off, count, a_val, b_val,
                                       src_flags);
   }
   svsim_ext_write(m, sig, msb_off, count);
   if (notes.count > 0)
      svsim_vhold_note(mgr, sig, &notes);
   if (saves.count > 0 && is_force)
      svsim_vhold_force_take(mgr, sig, msb_off, count, &saves);
   else if (saves.count > 0)
      svsim_vhold_take(mgr, sig, msb_off, count, &saves);
   if (two != buf)
      free(two);
   return true;
}

bool rt_svsim_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                uint32_t offset, uint32_t count)
{
   if (unlikely(sig != NULL && (sig->shared.flags & SIG_F_CORE_BRIDGE)))
      rt_svcore_bridge_teardown(m, sig);
   // The kernel releases its signal; a net written by a continuous
   // assignment then takes the value of the assignment again (its cone
   // runs), a variable keeps its value until it is next assigned (IEEE
   // 1800-2017 10.6.2), and the signal takes the svsim value at the end of
   // the next slot.  Stores of the net keep reading the kernel signal
   // back (SVSIM_NET_FORCED stays set), for the bits still forced.
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || mgr->sig_map == NULL)
      return false;

   // A release of bits that are not forced changes nothing (as
   // release_signal_now): the writers of the net do not run again, which
   // would take back a value deposited on other bits they write (a packed
   // signal: when none of its bits is forced)
   mgr->release_woke = false;
   if (!signal_is_forced(sig, offset, count))
      return true;

   svsim_snapshot_shadows(mgr);
   rt_svsim_mem_unrelease(m, sig);
   model_svsim_release(m, sig, offset, count);

   // The released bits of a net that continuous assignments write take
   // the value the assignments give them now, as the kernel's
   // (svsim_vhold_release), and the assignments run again with the other
   // cones that wait (one may compute other nets from it); the writers of
   // other nets run again at once (rt_svsim_release_now)
   u32_list_t released = AINIT;
   FOR_SIG_NETS(mgr, sig, g) {
      svsim_check_fwdq(mgr, g);
      svsim_mem_unrelease(mgr, g);
      svsim_slink_unprime(mgr, g);
      // A variable a continuous assignment writes takes the value it gave
      // the released bits (svsim_vhold_release) and the assignment does
      // not run again: a value put after the release stays
      const uint32_t aw = svsim_comb_writer(mgr, g);
      const bool avar =
         aw != SVSIM_NONE && mgr->disp[aw].kind == SVSIM_CONE_ASSIGN;
      if (svsim_vhold_release(mgr, g, offset, count))
         APUSH(released, g);
      else if (!avar) {
         for (uint32_t i = mgr->cw_lo[g]; i < mgr->cw_lo[g + 1]; i++)
            mgr->release_woke |=
               svsim_cone_latency(mgr->disp[mgr->cw[i]].kind) == 0;
         svsim_vhold_keep(mgr, g, offset, count);
      }
      if (!avar)
         svsim_wake_comb_writers(mgr, g, true);
      svsim_arm_writers(mgr, g);
      svsim_hotrec_t *h = &(mgr->hot[g]);
      const bool driven = h->written || (h->slink_in & SVSIM_SLINK_IN_UP);
      if ((driven && !svsim_has_slink_up(mgr, g))
          || !(h->slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP))) {
         if (!(h->flags & SVSIM_NET_QUEUED)) {
            h->flags |= SVSIM_NET_QUEUED;
            APUSH(mgr->pubq, g);
         }
      }
      if (!(h->flags & SVSIM_NET_FORCED)
          && mgr->slink_dn != NULL
          && mgr->slink_dn_lo[g] < mgr->slink_dn_lo[g + 1u])
         svsim_slink_push_down(mgr, g, false, false);
      if (unlikely(h->flags & SVSIM_NET_CC_IN))
         svsim_mark_ccone_in(mgr, g);
   }
   // Once no bit of the signal is forced its nets are not either (nets
   // on one signal overlap: a port collapsed into a bit of its actual)
   uint32_t sig_bits = 0;
   FOR_SIG_NETS(mgr, sig, g) {
      const svsim_net_t *n = &(mgr->nets[g]);
      sig_bits = MAX(sig_bits, n->sig_off + mgr->hot[g].width * n->nelems);
   }
   if (!signal_is_forced(sig, 0, sig_bits)) {
      FOR_SIG_NETS(mgr, sig, g) {
         if (mgr->hot[g].flags & SVSIM_NET_FORCED) {
            svsim_unforce(mgr, g);
            if (unlikely(mgr->hot[g].aux & SVSIM_HAUX_STAGE_DST)
                && mgr->stage_dst_idx != NULL && mgr->stage_dst_idx[g] != 0) {
               const uint32_t s = mgr->stage_dst_idx[g] - 1;
               const uint32_t dly_base = mgr->stage_dly_base[s];
               const uint32_t width = mgr->hot[g].width;
               uint64_t *na = net_a(mgr, g), *nb = net_b(mgr, g);
               for (uint32_t b = 0; b < width; b++) {
                  const svsim_delay_t *d = &(mgr->dly[dly_base + b]);
                  if (!(d->flags & SVSIM_DLY_DRIVEN))
                     continue;
                  const uint32_t lsb = width - 1 - b;
                  const uint32_t w = lsb >> 6, sh = lsb & 63;
                  const uint64_t msk = UINT64_C(1) << sh;
                  na[w] = (na[w] & ~msk) | ((uint64_t)(d->drv_bits & 1u) << sh);
                  nb[w] = (nb[w] & ~msk) | ((uint64_t)((d->drv_bits >> 1) & 1u) << sh);
               }
               if (mgr->hot[g].aux & SVSIM_HAUX_VAL1_WATCH)
                  svsim_sync_val1_net(mgr, g);
               APUSH(released, g);
            }
         }
      }
   }
   for (unsigned i = 0; i < released.count; i++) {
      // Its kernel signal and readers see the value now
      svsim_publish_now(mgr, released.items[i]);
      svsim_mark(mgr, released.items[i]);
   }
   ACLEAR(released);
   svsim_after_ingress(mgr, model_blocking_update(m));
   return true;
}

static bool svsim_settle_now(rt_model_t *m, rt_svsim_mgr_t *mgr, void *arg)
{
   if (!svsim_settle_l0_any(mgr, false))
      return false;
   if (unlikely(mgr->stage_q.count > 0 || mgr->kstage_replay_q.count > 0)
       && !svsim_flush_stages_loop(mgr, false))
      return false;
   svsim_flush_publish(mgr);
   return true;
}

void rt_svsim_release_now(rt_model_t *m, rt_signal_t *sig)
{
   // A released net takes the value of its continuous assignment at once
   // (IEEE 1800-2017 10.6.2; a procedural or VPI release of a
   // SystemVerilog signal, rt_island_release_slice): the latency-0 writer
   // that rt_svsim_vpi_release_slice woke runs and the net is published,
   // so that a read right after the release sees it.  A variable a
   // process writes keeps its value until it is next assigned
   rt_svsim_mgr_t *mgr = *rt_svsim_model_ref(m);
   if (mgr == NULL || !mgr->release_woke || !mgr->finished || mgr->t0_pending
       || mgr->error || svsim_batch_args != NULL || bits_empty(&(mgr->l0)))
      return;
   mgr->release_woke = false;

   svsim_snapshot_shadows(mgr);
   (void)svsim_run_guarded(m, mgr, svsim_settle_now, NULL);
}

bool rt_svsim_sig_has_any_net(rt_svsim_mgr_t *mgr, rt_signal_t *sig)
{
   if (mgr == NULL || sig == NULL || mgr->sig_map == NULL)
      return false;
   FOR_SIG_NETS(mgr, sig, g) {
      (void)g;
      return true;
   }
   return false;
}

bool rt_svsim_bridge_lookup(rt_svsim_mgr_t *mgr, rt_signal_t *sig,
                            int32_t off, uint32_t width,
                            bool require_unowned_input, uint32_t *g_out)
{
   if (mgr == NULL || sig == NULL || off != 0 || mgr->in_reset
       || mgr->vholds.count > 0 || mgr->sig_map == NULL)
      return false;
   uint32_t found = SVSIM_NONE;
   uint32_t matches = 0;
   FOR_SIG_NETS(mgr, sig, g) {
      matches++;
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (n->nelems != 1 || n->sig_off != 0 || h->width != width
          || (h->flags & (SVSIM_NET_FORCED | SVSIM_NET_MEM))
          || (h->aux & SVSIM_HAUX_STAGE_P))
         return false;
      if (require_unowned_input
          && (h->written
              || (h->slink_in & (SVSIM_SLINK_IN_DN | SVSIM_SLINK_IN_UP))
              || !(h->flags & SVSIM_NET_INPUT)))
         return false;
      found = g;
   }
   if (matches != 1 || found == SVSIM_NONE)
      return false;
   *g_out = found;
   return true;
}

bool rt_svsim_bridge_write_ab(rt_svsim_mgr_t *mgr, uint32_t g,
                              const uint64_t *a, const uint64_t *b,
                              uint32_t width, uint32_t nwords, bool src_2s)
{
   if (unlikely(mgr == NULL || mgr->in_reset || mgr->vholds.count > 0))
      return false;
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely((h->flags & (SVSIM_NET_FORCED | SVSIM_NET_MEM))
                || h->width != width || h->nwords != nwords))
      return false;
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   uint64_t zb[8], *b_heap = NULL;
   const uint64_t *b_ptr = (src_2s || b == NULL) ? NULL : b;
   if (b_ptr == NULL) {
      if (nwords <= ARRAY_LEN(zb)) {
         memset(zb, 0, (size_t)nwords * sizeof(uint64_t));
         b_ptr = zb;
      }
      else {
         b_heap = xcalloc_array(nwords, sizeof(uint64_t));
         b_ptr = b_heap;
      }
   }
   rt_svsim_ingress(mgr, g, a, b_ptr, model_blocking_update(mgr->model));
   free(b_heap);
   return true;
}

void rt_svsim_bridge_iter(rt_svsim_mgr_t *mgr,
                          void (*cb)(rt_signal_t *sig, uint32_t g,
                                     uint32_t width, uint32_t nwords,
                                     bool two_state, void *arg),
                          void *arg)
{
   if (mgr == NULL || mgr->in_reset || mgr->vholds.count > 0)
      return;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (n->sig == NULL || n->nelems != 1 || n->sig_off != 0
          || !(h->flags & SVSIM_NET_PUB)
          || !(h->written || (h->slink_in & SVSIM_SLINK_IN_UP))
          || (h->flags & (SVSIM_NET_FORCED | SVSIM_NET_MEM)))
         continue;
      cb(n->sig, g, h->width, h->nwords,
         !!(h->flags & SVSIM_NET_TWO_STATE), arg);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Introspection (tests, statistics)

static void svsim_trace_net(rt_svsim_mgr_t *mgr, const char *what, uint32_t g)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   const char *mod_name = "<vlink>";
   const char *net_name = "<vlink>";
   if (n->inst < mgr->insts.count) {
      const svsim_inst_t *inst = &(mgr->insts.items[n->inst]);
      const svsim_desc_t *d = &(inst->mod->desc);
      mod_name = svsim_desc_str(d, d->hdr->name);
      net_name = svsim_desc_str(d, d->nets[n->local].name);
   }

   unsigned deltas = 0;
   const int64_t now = mgr->model != NULL ? model_now(mgr->model, &deltas) : 0;

   LOCAL_TEXT_BUF tb = tb_new();
   if (n->nelems > 1) {
      const svsim_mem_t *mm = net_mem(mgr, g);
      const uint8_t *ma = mem_a(mgr, g);
      const bool two = !!(h->flags & SVSIM_NET_TWO_STATE);
      const uint8_t *mb = two ? NULL : mem_b(mgr, g);
      for (uint32_t w = h->nwords; w-- > 0; )
         tb_printf(tb, "%s%016"PRIx64"/%016"PRIx64,
                   w + 1 < h->nwords ? " " : "",
                   mem_plane_read_elem(ma, mm->esz, 0, w),
                   two ? 0 : mem_plane_read_elem(mb, mm->esz, 0, w));
   }
   else {
      for (uint32_t w = h->nwords; w-- > 0; )
         tb_printf(tb, "%s%016"PRIx64"/%016"PRIx64,
                   w + 1 < h->nwords ? " " : "",
                   net_a(mgr, g)[w], net_b(mgr, g)[w]);
   }

   fprintf(stderr, "svsim: %"PRIi64"+%u %s %s.%s#%u = %s\n", now, deltas, what,
           mod_name, net_name, g, tb_get(tb));
}

uint32_t rt_svsim_net_id(svsim_inst_ctx_t *ctx, uint32_t local)
{
   return ctx->net_ids[local];
}

void rt_svsim_net_value(rt_svsim_mgr_t *mgr, uint32_t g, uint64_t *a,
                        uint64_t *b)
{
   if (unlikely(mgr->val1_dirty))
      svsim_flush_val1_to_arena(mgr);
   const svsim_net_t *n = &(mgr->nets[g]);
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (n->nelems > 1) {
      const svsim_mem_t *mm = net_mem(mgr, g);
      const uint8_t *ma = mem_a(mgr, g);
      const bool two = !!(h->flags & SVSIM_NET_TWO_STATE);
      const uint8_t *mb = two ? NULL : mem_b(mgr, g);
      for (uint32_t e = 0; e < n->nelems; e++) {
         for (uint32_t w = 0; w < h->nwords; w++) {
            a[(size_t)e * h->nwords + w] =
               mem_plane_read_elem(ma, mm->esz, e, w);
            if (b != NULL)
               b[(size_t)e * h->nwords + w] =
                  two ? 0 : mem_plane_read_elem(mb, mm->esz, e, w);
         }
      }
      return;
   }
   else if (h->slclk != 0) {
      const uint8_t v = SVSIM_SLCLK_VAL(mgr->slclk[h->slclk - 1].st);
      a[0] = v & 1u;
      if (b != NULL)
         b[0] = v >> 1;
      return;
   }
   const uint32_t words = h->nwords;
   memcpy(a, net_a(mgr, g), words * sizeof(uint64_t));
   if (b != NULL)
      memcpy(b, net_b(mgr, g), words * sizeof(uint64_t));
}

uint32_t rt_svsim_cone_rank(rt_svsim_mgr_t *mgr, svsim_inst_ctx_t *ctx,
                            uint32_t local_cone)
{
   // Rank (level order) of a cone, by instance and local index
   for (uint32_t id = 0; id < mgr->ncones; id++) {
      const svsim_disp_t *e = &(mgr->disp[id]);
      if (e->ctx != ctx)
         continue;
      if (mgr->cone_local[id] == local_cone)
         return id;
   }
   return UINT32_MAX;
}

void rt_svsim_get_stats(rt_svsim_mgr_t *mgr, rt_svsim_stats_t *st)
{
   st->nnets   = mgr->nnets;
   st->ncones  = mgr->ncones;
   st->ncomb   = mgr->ncomb;
   st->ngroups = mgr->ngroups;
   st->visits  = mgr->n_visits;
   st->ff_runs  = mgr->n_ff_runs;
   st->ff_skips = mgr->n_ff_skips;
   st->arena_words = mgr->arena_words;
   st->ff_words = mgr->ff_words;
   st->slink_dn = mgr->nslink_dn;
   st->slink_up = mgr->nslink_up;
   uint32_t npub = 0, nwatched = 0;
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      npub += !!(mgr->hot[g].flags & SVSIM_NET_PUB);
      nwatched += mgr->nets[g].watch != NULL;
   }
   st->npub = npub;
   st->nwatched = nwatched;
}

bool rt_svsim_finish_now(rt_svsim_mgr_t *mgr)
{
   if (!mgr->built)
      svsim_build_all(mgr);
   return true;
}

#include "svsim/svsim-census-rt.h"

////////////////////////////////////////////////////////////////////////////////
// S0 runtime statistics (gated on NVC_SVSIM_RTSTATS)

struct _svsim_s0_stats {
   uint32_t  nluts;
   uint8_t  *lut_prev_idx;
   uint8_t  *lut_step_chg;
   uint64_t *lut_step_time;
   uint64_t *lut_counted_step;
   uint64_t  lut_eval_steps;
   uint64_t  lut_eval_last_step;
   uint64_t  lut_multi_events;
   uint64_t  lut_multi_steps;
   uint64_t  lut_multi_last_step;

   uint32_t  arena_words;
   uint64_t *net_chg_step;
   uint32_t  nff;
   uint64_t *ff_clk_step;
   uint64_t *ff_coinc_step;
   uint64_t  ff_clk_data_events;
   uint64_t  ff_clk_data_steps;
   uint64_t  ff_clk_data_last_step;
};

static struct _svsim_s0_stats *svsim_s0_new(void)
{
   struct _svsim_s0_stats *s0 = xcalloc(sizeof(struct _svsim_s0_stats));
   s0->lut_eval_last_step    = UINT64_MAX;
   s0->lut_multi_last_step   = UINT64_MAX;
   s0->ff_clk_data_last_step = UINT64_MAX;
   return s0;
}

static void svsim_s0_ensure_nets(rt_svsim_mgr_t *mgr, struct _svsim_s0_stats *s0)
{
   if (unlikely(s0->arena_words < mgr->arena_words && mgr->arena_words > 0)) {
      const uint32_t old = s0->arena_words;
      s0->net_chg_step = xrealloc_array(s0->net_chg_step, mgr->arena_words,
                                        sizeof(uint64_t));
      for (uint32_t i = old; i < mgr->arena_words; i++)
         s0->net_chg_step[i] = UINT64_MAX;
      s0->arena_words = mgr->arena_words;
   }
   if (unlikely(s0->nff < mgr->nff && mgr->nff > 0)) {
      const uint32_t old = s0->nff;
      s0->ff_clk_step = xrealloc_array(s0->ff_clk_step, mgr->nff,
                                       sizeof(uint64_t));
      s0->ff_coinc_step = xrealloc_array(s0->ff_coinc_step, mgr->nff,
                                         sizeof(uint64_t));
      for (uint32_t i = old; i < mgr->nff; i++) {
         s0->ff_clk_step[i] = UINT64_MAX;
         s0->ff_coinc_step[i] = UINT64_MAX;
      }
      s0->nff = mgr->nff;
   }
}

static void svsim_s0_note_net(rt_svsim_mgr_t *mgr, uint32_t off)
{
   struct _svsim_s0_stats *s0 = mgr->s0_stats;
   svsim_s0_ensure_nets(mgr, s0);
   if (off < s0->arena_words && mgr->model != NULL)
      s0->net_chg_step[off] = (uint64_t)model_now(mgr->model, NULL);
}

static void svsim_s0_record_ff_coinc(struct _svsim_s0_stats *s0, uint32_t k,
                                     uint64_t now)
{
   if (k < s0->nff && s0->ff_coinc_step[k] != now) {
      s0->ff_coinc_step[k] = now;
      s0->ff_clk_data_events++;
      if (s0->ff_clk_data_last_step != now) {
         s0->ff_clk_data_last_step = now;
         s0->ff_clk_data_steps++;
      }
   }
}

static void svsim_s0_note_lut(rt_svsim_mgr_t *mgr, uint32_t li, uint32_t idx,
                              bool changed, uint32_t ooff, uint32_t foff,
                              uint32_t ff_k)
{
   struct _svsim_s0_stats *s0 = mgr->s0_stats;
   if (unlikely(s0->nluts < mgr->nluts)) {
      const uint32_t old = s0->nluts;
      s0->lut_prev_idx = xrealloc(s0->lut_prev_idx, mgr->nluts);
      s0->lut_step_chg = xrealloc(s0->lut_step_chg, mgr->nluts);
      s0->lut_step_time = xrealloc_array(s0->lut_step_time, mgr->nluts,
                                         sizeof(uint64_t));
      s0->lut_counted_step = xrealloc_array(s0->lut_counted_step, mgr->nluts,
                                            sizeof(uint64_t));
      for (uint32_t i = old; i < mgr->nluts; i++) {
         s0->lut_prev_idx[i] = 0;
         s0->lut_step_chg[i] = 0;
         s0->lut_step_time[i] = UINT64_MAX;
         s0->lut_counted_step[i] = UINT64_MAX;
      }
      s0->nluts = mgr->nluts;
   }
   svsim_s0_ensure_nets(mgr, s0);

   const uint64_t now = mgr->model != NULL ? (uint64_t)model_now(mgr->model, NULL) : 0;
   if (s0->lut_eval_last_step != now) {
      s0->lut_eval_last_step = now;
      s0->lut_eval_steps++;
   }

   if (s0->lut_step_time[li] == UINT64_MAX) {
      s0->lut_prev_idx[li] = (uint8_t)idx;
      s0->lut_step_time[li] = now;
      s0->lut_step_chg[li] = 0;
   }
   else if (s0->lut_step_time[li] != now) {
      const uint8_t diff = (uint8_t)(idx ^ s0->lut_prev_idx[li]);
      s0->lut_prev_idx[li] = (uint8_t)idx;
      s0->lut_step_time[li] = now;
      s0->lut_step_chg[li] = diff;
      if (__builtin_popcount(diff) >= 2) {
         s0->lut_counted_step[li] = now;
         s0->lut_multi_events++;
         if (s0->lut_multi_last_step != now) {
            s0->lut_multi_last_step = now;
            s0->lut_multi_steps++;
         }
      }
   }
   else {
      const uint8_t diff = (uint8_t)(idx ^ s0->lut_prev_idx[li]);
      s0->lut_prev_idx[li] = (uint8_t)idx;
      s0->lut_step_chg[li] |= diff;
      if (s0->lut_counted_step[li] != now
          && __builtin_popcount(s0->lut_step_chg[li]) >= 2) {
         s0->lut_counted_step[li] = now;
         s0->lut_multi_events++;
         if (s0->lut_multi_last_step != now) {
            s0->lut_multi_last_step = now;
            s0->lut_multi_steps++;
         }
      }
   }

   if (changed) {
      if (ooff < s0->arena_words)
         s0->net_chg_step[ooff] = now;
      if (foff != SVSIM_NONE && foff < s0->arena_words)
         s0->net_chg_step[foff] = now;
      if (ff_k != SVSIM_NONE && ff_k < s0->nff && s0->ff_clk_step[ff_k] == now)
         svsim_s0_record_ff_coinc(s0, ff_k, now);
   }
}

static void svsim_s0_note_fflut(rt_svsim_mgr_t *mgr, uint32_t k,
                                const uint32_t *io)
{
   struct _svsim_s0_stats *s0 = mgr->s0_stats;
   svsim_s0_ensure_nets(mgr, s0);
   const uint64_t now = mgr->model != NULL ? (uint64_t)model_now(mgr->model, NULL) : 0;
   if (k < s0->nff)
      s0->ff_clk_step[k] = now;
   // io[0] is current Q; io[1..5] are data/enable/reset inputs
   for (int j = 1; j < 6; j++) {
      const uint32_t off = io[j];
      if (off < s0->arena_words && s0->net_chg_step[off] == now) {
         svsim_s0_record_ff_coinc(s0, k, now);
         break;
      }
   }
}

static void svsim_s0_report_and_free(rt_svsim_mgr_t *mgr)
{
   struct _svsim_s0_stats *s0 = mgr->s0_stats;
   mgr->s0_stats = NULL;
   if (s0 == NULL)
      return;

   if (mgr->finished) {
      uint32_t eg_hist[4] = { 0 }; // 1, 2, 3..16, >16
      uint32_t eg_watched = 0, eg_internal = 0;
      for (uint32_t i = 0; i < mgr->ngroups; i++) {
         const svsim_egroup_t *eg = &(mgr->groups[i]);
         const uint32_t n = eg->mem_hi - eg->mem_lo;
         if (n <= 1) eg_hist[0]++;
         else if (n == 2) eg_hist[1]++;
         else if (n <= 16) eg_hist[2]++;
         else eg_hist[3]++;
         if (eg->net < mgr->nnets && mgr->nets[eg->net].watch != NULL)
            eg_watched++;
         else
            eg_internal++;
      }
      fprintf(stderr, "SVSIM-RT: detail stage=%s lut_multi_in=%"PRIu64" (steps=%"PRIu64"/%"PRIu64")"
              " ff_clk_data=%"PRIu64" (steps=%"PRIu64")"
              " replays=%"PRIu64" ff_staged=%"PRIu64" (nrep=%u nffst=%u)"
              " egroups=%u(watched=%u internal=%u"
              " sz=[1:%u 2:%u 3-16:%u >16:%u])\n",
              mgr->stage_on ? "on" : "off",
              s0->lut_multi_events, s0->lut_multi_steps, s0->lut_eval_steps,
              s0->ff_clk_data_events, s0->ff_clk_data_steps,
              mgr->n_replays, mgr->n_ff_staged_hits,
              mgr->nreplays, mgr->n_ff_staged,
              mgr->ngroups, eg_watched, eg_internal,
              eg_hist[0], eg_hist[1], eg_hist[2], eg_hist[3]);
   }

   free(s0->lut_prev_idx);
   free(s0->lut_step_chg);
   free(s0->lut_step_time);
   free(s0->lut_counted_step);
   free(s0->net_chg_step);
   free(s0->ff_clk_step);
   free(s0->ff_coinc_step);
   free(s0);
}


////////////////////////////////////////////////////////////////////////////////
// YAWNS Conservative Positive-Delay Multi-Core Windowing (SVSIM-MT)

static uint64_t svsim_mt_stage_min_delay(const rt_svsim_mgr_t *mgr, uint32_t s)
{
   const svsim_stage_t *st = &(mgr->stages[s]);
   const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
   const rt_path_shape_hdr_t *shdr = sh->shdr;

   if (st->p_net & SVSIM_STAGE_P_KSRC)
      return 0;
   if (st->dst_net == SVSIM_NONE)
      return 0;

   // Only RT_PD_KIND_NET (INTERCONNECT) stages unconditionally schedule at
   // now + d (spent == 0). RT_PD_KIND_PORT (IOPATH/DEVICE) stages implement
   // IEEE 1800-2017 30.5.3 elapsed-time subtraction (after = max(0, d - spent))
   // and can yield after < dmin (down to 0) on unannotated inputs, async
   // resets/enables, intra-module delays, conditional paths, or unrouted
   // partial-bit vectors. Treat PORT stages conservatively as zero-delay edges.
   if (shdr->kind == RT_PD_KIND_PORT)
      return 0;

   const uint32_t h0 = mgr->stage_vals.u32[st->val_off];
   if (h0 & (RT_PD_VALS_ALL_ZERO | RT_PD_VALS_HAS_ZERO_DLY))
      return 0;

   const uint32_t nent = (h0 & RT_PD_CV_SINGLE)
      ? 1u : (h0 >> RT_PD_CV_NENT_SHIFT);
   uint64_t dmin = UINT64_MAX;
   for (uint32_t e = 0; e < nent; e++) {
      for (int tr = 0; tr < RT_PD_COUNT; tr++) {
         int64_t d = 0, r = 0;
         pd_cval_entry_get(&(mgr->stage_vals), st->val_off, e, tr, &d, &r);
         if (d <= 0)
            return 0;
         if ((uint64_t)d < dmin)
            dmin = (uint64_t)d;
      }
   }
   return dmin == UINT64_MAX ? 0 : dmin;
}

static bool svsim_mt_net_is_active_bdy(const rt_svsim_mgr_t *mgr, uint32_t g)
{
   const svsim_hotrec_t *h = &(mgr->hot[g]);
   if (h->flags & (SVSIM_NET_FORCED | SVSIM_NET_GLITCH
                   | SVSIM_NET_KOBS | SVSIM_NET_WATCHED))
      return true;
   if ((h->flags & SVSIM_NET_PUB)
       && (h->written || (h->slink_in & (SVSIM_SLINK_IN_UP | SVSIM_SLINK_IN_DN)))) {
      const rt_signal_t *sig = mgr->nets[g].sig;
      if (sig != NULL) {
         if (sig->shared.flags & (SIG_F_POLL_WATCHED | SIG_F_OBSERVED))
            return true;
         const rt_nexus_t *nx = &(sig->nexus);
         for (uint32_t i = 0; i < sig->n_nexus; i++, nx = nx->chain) {
            void *pending = nx->pending;
            if (pending == NULL)
               continue;
            else if (pointer_tag(pending) == 1)
               return true;
            const rt_pending_t *p = untag_pointer(pending, rt_pending_t);
            for (unsigned j = 0; j < p->count; j++) {
               if (p->wake[j] != NULL)
                  return true;
            }
         }
      }
   }
   return false;
}

static void svsim_mt_add_tc_cond_edges(const rt_svsim_mgr_t *mgr,
                                       uint32_t base_net,
                                       uint32_t sig_map_off,
                                       const rt_tcheck_cond_t *c,
                                       svsim_mt_zedge_list_t *zedges)
{
   const int nsig = (c->kind == RT_TC_COND_BIT_MASK) ? 1
      : (c->kind == RT_TC_COND_EQ_SIG) ? 2
      : (c->kind == RT_TC_COND_AND || c->kind == RT_TC_COND_OR) ? c->nargs : 0;
   for (int j = 0; j < nsig; j++) {
      const uint32_t cg = mgr->tc_sig_nets[sig_map_off + c->sigs[j]];
      if (cg < mgr->nnets && cg != base_net)
         APUSH(*zedges, ((svsim_mt_zedge_t){ base_net, cg }));
   }
}

static bool svsim_mt_preprobe_inner(rt_model_t *m, rt_svsim_mgr_t *mgr,
                                    void *arg)
{
   (void)m;
   (void)arg;
   if (mgr->nluts > 0 && mgr->disp_lut != NULL) {
      for (uint32_t id = 0; id < mgr->ncomb; id++) {
         if (mgr->lut_mask != NULL
             && ((mgr->lut_mask[id >> 6] >> (id & 63)) & 1u)) {
            svsim_lut_t *lut = &(mgr->luts[mgr->disp_lut[id]]);
            if (lut->probed == 0)
               svsim_probe_lut(mgr, id, lut);
         }
      }
   }
   if (mgr->nffluts > 0 && mgr->ff_lut != NULL) {
      for (uint32_t k = 0; k < mgr->nff; k++) {
         if (mgr->ff_lut[k] != 0) {
            svsim_fflut_t *fl = &(mgr->ffluts[mgr->ff_lut[k] - 1]);
            if (fl->probed == 0)
               svsim_probe_fflut(mgr, k, mgr->ncomb + k, fl);
         }
      }
   }
   return true;
}

void rt_svsim_mt_init(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || m == NULL || mgr->mt != NULL || mgr->mt_tried)
      return;
   mgr->mt_tried = true;

   const int req_threads = opt_get_int(OPT_SIM_THREADS);
   if (req_threads <= 1)
      return;

   const char *no_env = getenv("NVC_NO_SVSIM_MT");
   if (no_env != NULL && *no_env != '\0' && strcmp(no_env, "0") != 0)
      return;

   if (!mgr->finished)
      return;

   if (mgr->nstages < 4 || mgr->nnets < 4 || mgr->slow_eval
       || mgr->nccones > 0 || mgr->n_reports > 0)
      return;

   // Intra-assignment delayed NBAs (x_svsim_nba_delay) mutate single-thread
   // queues (mgr->dnba_due, mgr->n_dnba_sched, mgr->twheel, m->eventq_heap)
   // and bypass tile->safe_heap/bdy_heap; exclude designs that use them.
   for (uint32_t id = 0; id < mgr->ncones; id++) {
      if (mgr->cone_dead != NULL && mgr->cone_dead[id])
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *desc = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
      if (cd->ndly > 0)
         return;
   }

   const char *fenv = getenv("NVC_SVSIM_MT_FORCE");
   const bool force_mt = (fenv != NULL && *fenv != '\0' && strcmp(fenv, "0") != 0);
   if (!force_mt && mgr->nstages < 2u * SVSIM_MT_MIN_STAGES_PER_TILE)
      return;

   // Ensure mgr->dly is pre-sized for all static nets + vector stages so no
   // worker thread can ever trigger a realloc of mgr->dly.
   svsim_dly_ensure(mgr, MAX(mgr->nnets, mgr->dly_cnt));

   const uint32_t nnets = mgr->nnets;
   const uint32_t ncomb = mgr->ncomb;
   const uint32_t dly_cnt = MAX(nnets, mgr->dly_cnt);

   uint32_t *net_weight = xcalloc_array(nnets, sizeof(uint32_t));
   uint8_t  *net_bdy    = xcalloc_array(nnets, sizeof(uint8_t));
   uint32_t *comb_net   = xmalloc_array(MAX(ncomb, 1u), sizeof(uint32_t));
   for (uint32_t c = 0; c < ncomb; c++)
      comb_net[c] = SVSIM_NONE;

   svsim_mt_zedge_list_t zedges = AINIT;
   A(svsim_mt_pedge_t) pedges = AINIT;

   uint32_t bdy_pub = 0, bdy_cone = 0, bdy_st = 0, bdy_tc = 0, bdy_rep = 0, bdy_dv = 0;
   for (uint32_t g = 0; g < nnets; g++) {
      if (svsim_mt_net_is_active_bdy(mgr, g)) {
         net_bdy[g] = 1;
         bdy_pub++;
      }
   }

   // 1. Cones (combinational + FF): all reads & writes of a cone stay together
   for (uint32_t id = 0; id < mgr->ncones; id++) {
      if (mgr->cone_dead != NULL && mgr->cone_dead[id])
         continue;
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *desc = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
      uint32_t rep = SVSIM_NONE;
      const bool cone_bdy = (id < ncomb) && mgr->disp[id].hold;
      if (cone_bdy)
         bdy_cone++;
      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t rg = inst->net_ids[desc->list[cd->reads + r]];
         if (rg >= nnets)
            continue;
         if (rep == SVSIM_NONE)
            rep = rg;
         else if (rg != rep)
            APUSH(zedges, ((svsim_mt_zedge_t){ rep, rg }));
         if (cone_bdy)
            net_bdy[rg] = 1;
      }
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t wg = inst->net_ids[desc->list[cd->writes + w]];
         if (wg >= nnets)
            continue;
         if (rep == SVSIM_NONE)
            rep = wg;
         else if (wg != rep)
            APUSH(zedges, ((svsim_mt_zedge_t){ rep, wg }));
         if (cone_bdy)
            net_bdy[wg] = 1;
      }
      if (rep != SVSIM_NONE) {
         net_weight[rep] += 2u;
         if (id < ncomb)
            comb_net[id] = rep;
      }
   }

   // 2. Edge groups: clock net + all member FF cones stay together
   for (uint32_t i = 0; i < mgr->ngroups; i++) {
      const svsim_egroup_t *eg = &(mgr->groups[i]);
      const uint32_t cg = eg->net;
      if (cg >= nnets)
         continue;
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         const uint32_t id = mgr->ffmem[j];
         const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
         const svsim_desc_t *desc = &(inst->mod->desc);
         const svsim_cone_desc_t *cd = &(desc->cones[mgr->cone_local[id]]);
         for (uint32_t r = 0; r < cd->nreads; r++) {
            const uint32_t rg = inst->net_ids[desc->list[cd->reads + r]];
            if (rg < nnets && rg != cg) {
               APUSH(zedges, ((svsim_mt_zedge_t){ cg, rg }));
               break;
            }
         }
         for (uint32_t w = 0; w < cd->nwrites; w++) {
            const uint32_t wg = inst->net_ids[desc->list[cd->writes + w]];
            if (wg < nnets && wg != cg) {
               APUSH(zedges, ((svsim_mt_zedge_t){ cg, wg }));
               break;
            }
         }
      }
   }

   // 3. Forwarding copies & slice-links (zero delay)
   for (uint32_t g = 0; g < nnets; g++) {
      if (mgr->fwd_lo != NULL) {
         for (uint32_t i = mgr->fwd_lo[g]; i < mgr->fwd_lo[g + 1]; i++) {
            const uint32_t d = mgr->fwd[i].net;
            if (d < nnets && d != g)
               APUSH(zedges, ((svsim_mt_zedge_t){ g, d }));
         }
      }
      if (mgr->slink_dn_lo != NULL) {
         for (uint32_t i = mgr->slink_dn_lo[g]; i < mgr->slink_dn_lo[g + 1]; i++) {
            const uint32_t d = mgr->slink_dn[i].target;
            if (d < nnets && d != g)
               APUSH(zedges, ((svsim_mt_zedge_t){ g, d }));
         }
      }
      if (mgr->slink_up_lo != NULL) {
         for (uint32_t i = mgr->slink_up_lo[g]; i < mgr->slink_up_lo[g + 1]; i++) {
            const uint32_t d = mgr->slink_up[i].target;
            if (d < nnets && d != g)
               APUSH(zedges, ((svsim_mt_zedge_t){ g, d }));
         }
      }
   }

   // 4. Hosted SDF stages (NET & PORT)
   // High-fanout global nets (e.g. clock/reset buffers driving >= 64 INTERCONNECT
   // stages) are treated as boundary roots: they only transition in model_cycle
   // on thread 0 (which schedules each destination directly into its tile's
   // delay heap with 0 outbox traffic), so their outgoing INTERCONNECT edges
   // never fire during parallel epochs and do not constrain Delta_cut.
   uint32_t *net_stage_out = xcalloc_array(nnets, sizeof(uint32_t));
   for (uint32_t s = 0; s < mgr->nstages; s++) {
      const svsim_stage_t *st = &(mgr->stages[s]);
      if (st->p_net & SVSIM_STAGE_P_KSRC)
         continue;
      const uint32_t pg = st->p_net;
      if (pg >= nnets)
         continue;
      const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
      if (sh->shdr->kind == RT_PD_KIND_NET
          && st->dst_net != SVSIM_NONE && st->dst_net < nnets
          && st->dst_net != pg)
         net_stage_out[pg]++;
   }

   for (uint32_t s = 0; s < mgr->nstages; s++) {
      const svsim_stage_t *st = &(mgr->stages[s]);
      const svsim_stage_shape_t *sh = &(mgr->stage_shapes[st->shape_idx]);
      const rt_path_shape_hdr_t *shdr = sh->shdr;
      if (st->p_net & SVSIM_STAGE_P_KSRC) {
         if (st->dst_net < nnets)
            net_weight[st->dst_net] += 1u;
         continue;
      }
      const uint32_t pg = st->p_net;
      if (pg >= nnets)
         continue;

      if (shdr->kind == RT_PD_KIND_NET && net_stage_out[pg] >= 256u) {
         net_bdy[pg] = 1;
         if (st->dst_net != SVSIM_NONE && st->dst_net < nnets)
            net_weight[st->dst_net] += 1u;
         continue;
      }

      net_weight[pg] += 2u;

      if (shdr->kind == RT_PD_KIND_PORT) {
         const uint32_t *srcs = mgr->stage_srcs + mgr->stage_src_lo[s];
         for (uint32_t k = 0; k < shdr->nsrcs; k++) {
            const uint32_t sg = srcs[k];
            if (sg < nnets && sg != pg)
               APUSH(zedges, ((svsim_mt_zedge_t){ pg, sg }));
         }
      }

      if (st->dst_net == SVSIM_NONE || st->dst_net >= nnets) {
         net_bdy[pg] = 1;
         bdy_st++;
         continue;
      }

      const uint64_t dmin = svsim_mt_stage_min_delay(mgr, s);
      if (dmin > 0 && st->dst_net != pg)
         APUSH(pedges, ((svsim_mt_pedge_t){ pg, st->dst_net, dmin }));
      else if (st->dst_net != pg)
         APUSH(zedges, ((svsim_mt_zedge_t){ pg, st->dst_net }));
   }
   free(net_stage_out);

   // 5. Hosted timing checks: all pins & condition nets of a check stay together
   for (uint32_t c = 0; c < mgr->n_tc_checks; c++) {
      const svsim_tc_check_t *ck = &(mgr->tc_checks[c]);
      const uint32_t g0 = mgr->tc_pins[ck->pin0].net;
      if (g0 >= nnets)
         continue;
      net_weight[g0] += 1u;
      if (ck->pin1 != SVSIM_NONE) {
         const uint32_t g1 = mgr->tc_pins[ck->pin1].net;
         if (g1 < nnets && g1 != g0)
            APUSH(zedges, ((svsim_mt_zedge_t){ g0, g1 }));
      }
      svsim_mt_add_tc_cond_edges(mgr, g0, ck->sig_map_off,
                                 &(ck->ed->ev0_cond), &zedges);
      svsim_mt_add_tc_cond_edges(mgr, g0, ck->sig_map_off,
                                 &(ck->ed->ev1_cond), &zedges);
      svsim_mt_add_tc_cond_edges(mgr, g0, ck->sig_map_off,
                                 &(ck->ed->ts_cond), &zedges);
      svsim_mt_add_tc_cond_edges(mgr, g0, ck->sig_map_off,
                                 &(ck->ed->tc_cond), &zedges);
      if (ck->ed->has_notifier) {
         net_bdy[g0] = 1;
         bdy_tc++;
      }
   }

   // 6. Replays & staged FF sampling
   for (uint32_t i = 0; i < mgr->nreplays; i++) {
      const svsim_replay_t *r = &(mgr->replays[i]);
      if (r->p_g >= nnets)
         continue;
      for (uint8_t j = 0; j < r->nin; j++) {
         if (r->in_g[j] < nnets && r->in_g[j] != r->p_g)
            APUSH(zedges, ((svsim_mt_zedge_t){ r->p_g, r->in_g[j] }));
      }
      if (r->kstage_idx != SVSIM_NONE) {
         net_bdy[r->p_g] = 1;
         bdy_rep++;
      }
   }
   if (mgr->ff_staged_lo != NULL) {
      for (uint32_t k = 0; k < mgr->nff; k++) {
         for (uint32_t j = mgr->ff_staged_lo[k]; j < mgr->ff_staged_lo[k + 1]; j++) {
            const svsim_ff_staged_t *fs = &(mgr->ff_staged[j]);
            if (fs->read_g >= nnets)
               continue;
            for (uint8_t i = 0; i < fs->nin; i++) {
               if (fs->in_g[i] < nnets && fs->in_g[i] != fs->read_g)
                  APUSH(zedges, ((svsim_mt_zedge_t){ fs->read_g, fs->in_g[i] }));
            }
         }
      }
   }

   // 7. Delay queue -> global net mapping
   uint32_t *dly_q_net = xmalloc_array(dly_cnt, sizeof(uint32_t));
   for (uint32_t q = 0; q < nnets; q++)
      dly_q_net[q] = q;
   for (uint32_t q = nnets; q < dly_cnt; q++) {
      const svsim_dly_vec_t *dv = &(mgr->dly_vec[q - nnets]);
      dly_q_net[q] = dv->net;
      if (dv->net != SVSIM_NONE && dv->net < nnets && dv->sig != NULL
          && dv->deposit) {
         net_bdy[dv->net] = 1;
         bdy_dv++;
      }
   }

   const svsim_mt_graph_t graph = {
      .nnets      = nnets,
      .ncomb      = ncomb,
      .nstages    = mgr->nstages,
      .dly_cnt    = dly_cnt,
      .dly_cap    = mgr->dly_cap,
      .net_weight = net_weight,
      .net_bdy    = net_bdy,
      .comb_net   = comb_net,
      .dly_q_net  = dly_q_net,
      .zedges     = zedges.items,
      .n_zedges   = zedges.count,
      .pedges     = pedges.items,
      .n_pedges   = pedges.count,
   };

   if (pedges.count > 0) {
      svsim_flush_val1_to_arena(mgr);

      // Pre-probe all LUTs and FFLUTs on thread 0 so parallel tiles run 100%
      // native C evaluators without falling back to JIT for unprobed cells.
      svsim_run_guarded(m, mgr, svsim_mt_preprobe_inner, NULL);

      // Disable V1_ONLY / INLINE_MARK after pre-probing so newly probed LUTs
      // do not re-set SVSIM_LUT_INLINE_MARK or write global v1_dirty_luts /
      // mgr->l0 during parallel epochs.
      svsim_luts_drop_fast(mgr, true);

      jit_t *jit = rt_island_model_jit(m);
      mgr->mt = svsim_mt_create(mgr, jit, &graph, (uint32_t)req_threads);
   }

   if (mgr->mt != NULL) {
      svsim_update_mark_slow(mgr);
      (void)bdy_pub; (void)bdy_cone; (void)bdy_st;
      (void)bdy_tc; (void)bdy_rep; (void)bdy_dv;

      // Migrate any currently pending global dly_heap entries + ovf chains
      // into their owning tiles' private heaps and ovf pools.
      svsim_mt_t *mt = mgr->mt;
      const uint64_t mig_now = model_now(m, NULL);
      if (mgr->twheel != NULL) {
         svsim_twheel_t *w = mgr->twheel;
         for (uint32_t idx = 0; idx < SVSIM_WHEEL_SIZE; idx++) {
            svsim_dslot_t *ds = w->slots[idx];
            w->slots[idx] = NULL;
            while (ds != NULL) {
               svsim_dslot_t *next = ds->next;
               ds->next = NULL;
               const uint64_t when = ds->when;
               for (unsigned i = 0; i < ds->nets.count; i++) {
                  const uint32_t q = ds->nets.items[i];
                  if (q >= mt->dly_cap)
                     continue;
                  const uint8_t tid = mt->dly_tile[q];
                  svsim_mt_tile_t *tile = &(mt->tiles[tid]);
                  svsim_mt_dslot_t *tds = svsim_mt_dslot_get(tile, when,
                                                             mt->dly_bdy[q] != 0,
                                                             mig_now);
                  svsim_mt_dslot_push_q(tile, tds, q, when);
               }
               svsim_dslot_recycle(mgr, ds);
               ds = next;
            }
         }
         w->l0_map = 0;
         memset(w->l1_map, 0, sizeof(w->l1_map));
         w->base_time = 0;
      }
      while (mgr->dly_heap_cnt > 0) {
         svsim_dslot_t *ds = svsim_dheap_pop(mgr);
         if (mgr->dly_last_slot == ds)
            mgr->dly_last_slot = NULL;
         const uint64_t when = ds->when;
         for (unsigned i = 0; i < ds->nets.count; i++) {
            const uint32_t q = ds->nets.items[i];
            if (q >= mt->dly_cap)
               continue;
            const uint8_t tid = mt->dly_tile[q];
            svsim_mt_tile_t *tile = &(mt->tiles[tid]);
            svsim_mt_dslot_t *tds = svsim_mt_dslot_get(tile, when,
                                                       mt->dly_bdy[q] != 0,
                                                       mig_now);
            svsim_mt_dslot_push_q(tile, tds, q, when);
         }
         svsim_dslot_recycle(mgr, ds);
      }
      // Migrate any deep overflow chains from mgr->dly_ovf into tile->dly_ovf
      for (uint32_t q = 0; q < mt->dly_cap; q++) {
         svsim_delay_t *d = &(mgr->dly[q]);
         if ((d->flags & SVSIM_DLY_VALID) && d->ovf != 0) {
            svsim_mt_tile_t *tile = &(mt->tiles[mt->dly_tile[q]]);
            uint32_t old_cur = d->ovf;
            uint32_t new_head = 0, new_tail = 0;
            while (old_cur != 0) {
               const svsim_dly_ovf_t *oov = &(mgr->dly_ovf[old_cur - 1]);
               const uint32_t nid = svsim_mt_ovf_alloc(tile);
               svsim_mt_ovf_t *nov = &(tile->dly_ovf[nid - 1]);
               nov->due  = oov->due;
               nov->bits = oov->bits;
               nov->next = 0;
               if (new_head == 0)
                  new_head = nid;
               else
                  tile->dly_ovf[new_tail - 1].next = nid;
               new_tail = nid;
               old_cur = oov->next;
            }
            svsim_dly_free_ovf_chain(mgr, d->ovf);
            d->ovf = new_head;
         }
      }
   }

   free(net_weight);
   free(net_bdy);
   free(comb_net);
   free(dly_q_net);
   ACLEAR(zedges);
   ACLEAR(pedges);
}

bool rt_svsim_mt_active(rt_model_t *m, rt_svsim_mgr_t *mgr)
{
   if (mgr == NULL || !mgr->finished || mgr->error)
      return false;
   if (unlikely(!mgr->mt_tried && mgr->dclk_done))
      rt_svsim_mt_init(m, mgr);
   return mgr->mt != NULL && mgr->nforced == 0 && mgr->vhold_pend == 0;
}

static void rt_svsim_mt_demote(rt_svsim_mgr_t *mgr)
{
   svsim_mt_t *mt = mgr->mt;
   if (mt == NULL)
      return;

   // Migrate pending tile delay heaps & overflow chains back to single-thread mgr
   const uint64_t now = mgr->model != NULL ? model_now(mgr->model, NULL) : 0;
   for (uint32_t t = 0; t < mt->n_tiles; t++) {
      svsim_mt_tile_t *tile = &(mt->tiles[t]);
      uint64_t wnext;
      while (svsim_mt_tile_next_when(tile, &wnext)) {
         svsim_mt_dslot_t *tds = svsim_mt_dslot_pop(tile);
         const uint64_t when = tds->when;
         svsim_dslot_t *ds = svsim_dslot_get(mgr, when, now);
         for (unsigned i = 0; i < tds->nets.count; i++)
            svsim_dslot_push_net(mgr, ds, tds->nets.items[i]);
         svsim_mt_dslot_recycle(tile, tds);
      }
   }

   for (uint32_t q = 0; q < mt->dly_cap; q++) {
      svsim_delay_t *d = &(mgr->dly[q]);
      if ((d->flags & SVSIM_DLY_VALID) && d->ovf != 0) {
         svsim_mt_tile_t *tile = &(mt->tiles[mt->dly_tile[q]]);
         uint32_t old_cur = d->ovf;
         uint32_t new_head = 0, new_tail = 0;
         while (old_cur != 0) {
            const svsim_mt_ovf_t *oov = &(tile->dly_ovf[old_cur - 1]);
            const uint32_t nid = svsim_dly_alloc_ovf(mgr);
            svsim_dly_ovf_t *nov = &(mgr->dly_ovf[nid - 1]);
            nov->due  = oov->due;
            nov->bits = oov->bits;
            nov->next = 0;
            if (new_head == 0)
               new_head = nid;
            else
               mgr->dly_ovf[new_tail - 1].next = nid;
            new_tail = nid;
            old_cur = oov->next;
         }
         svsim_mt_ovf_free_chain(tile, d->ovf);
         d->ovf = new_head;
      }
   }

   mgr->mt = NULL;
   svsim_mt_destroy(mt);
   svsim_update_mark_slow(mgr);
   mgr->dly_armed = false;
   svsim_dly_arm_earliest(mgr);
}

bool rt_svsim_mt_advance(rt_model_t *m, rt_svsim_mgr_t *mgr, uint64_t stop_time)
{
   if (!rt_svsim_mt_active(m, mgr))
      return false;
   const bool did = svsim_mt_advance_loop(m, mgr, mgr->mt, stop_time, &(mgr->serial));
   if (unlikely(mgr->mt != NULL && mgr->mt->demoted))
      rt_svsim_mt_demote(mgr);
   return did;
}

bool svsim_mt_rt_can_advance(rt_svsim_mgr_t *mgr)
{
   return mgr != NULL && mgr->mt != NULL && mgr->finished && !mgr->error
      && mgr->nforced == 0 && mgr->vhold_pend == 0
      && mgr->dly_heap_cnt == 0 && svsim_twheel_empty(mgr)
      && mgr->dnba_due.count == 0
      && mgr->trig_cur->count == 0
      && mgr->commits.count == 0
      && mgr->ff_chg.count == 0
      && mgr->stage_q.count == 0
      && mgr->tc_dirty.count == 0
      && bits_empty(&(mgr->l0));
}

rt_event_fn_t svsim_mt_rt_timeout_fn(void)
{
   return svsim_delay_timeout_cb;
}

void svsim_mt_rt_arm_earliest(rt_svsim_mgr_t *mgr)
{
   svsim_dly_arm_earliest(mgr);
}

void svsim_mt_rt_disarm_dly(rt_svsim_mgr_t *mgr)
{
   mgr->dly_armed = false;
}

void svsim_mt_rt_clear_tls(void)
{
   svsim_tls_tile   = NULL;
   svsim_batch_args = NULL;
   svsim_tlab       = NULL;
}

void svsim_mt_rt_clear_tile_queued(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   for (uint32_t i = 0; i < tile->pubq.count; i++) {
      const uint32_t g = tile->pubq.items[i];
      if (g < mgr->nnets)
         mgr->hot[g].flags &= ~SVSIM_NET_QUEUED;
   }
   for (uint32_t i = 0; i < tile->stage_q.count; i++) {
      const uint32_t g = tile->stage_q.items[i];
      if (g < mgr->nnets)
         mgr->hot[g].aux &= ~SVSIM_HAUX_STAGE_QUEUED;
   }
   for (uint32_t i = 0; i < tile->tc_dirty.count; i++) {
      const uint32_t p = tile->tc_dirty.items[i];
      if (p < mgr->n_tc_pins)
         mgr->tc_pins[p].queued = 0;
   }
}

void svsim_mt_rt_report_viol(rt_model_t *m, const svsim_mt_viol_t *v)
{
   model_tcheck_report_violation(m, v->stage_idx, v->check_idx,
                                 v->stamp, v->limit);
}

void svsim_mt_rt_flush_stats(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   mgr->n_visits        += tile->st_visits;
   mgr->n_lut_evals     += tile->st_lut_evals;
   mgr->n_ff_runs       += tile->st_ff_runs;
   mgr->n_ff_skips      += tile->st_ff_skips;
   mgr->n_fflut_evals   += tile->st_fflut_evals;
   mgr->n_fflut_skip    += tile->st_fflut_skip;
   mgr->n_dly_sched     += tile->st_dly_sched;
   mgr->n_dly_cancel    += tile->st_dly_cancel;
   mgr->n_dly_commit    += tile->st_dly_commit;
   mgr->n_dly_after0    += tile->st_dly_after0;
   mgr->n_dly_deep      += tile->st_dly_deep;
   mgr->n_stage_cb_path += tile->st_stage_path;
   mgr->n_stage_cb_net  += tile->st_stage_net;
   mgr->n_fwd           += tile->st_fwd;

   tile->st_visits = tile->st_lut_evals = tile->st_ff_runs = 0;
   tile->st_ff_skips = tile->st_fflut_evals = tile->st_fflut_skip = 0;
   tile->st_dly_sched = tile->st_dly_cancel = tile->st_dly_commit = 0;
   tile->st_dly_after0 = tile->st_dly_deep = 0;
   tile->st_stage_path = tile->st_stage_net = tile->st_fwd = 0;
   tile->st_steps = tile->st_cross_msgs = 0;
}

void svsim_mt_rt_flush_pubq(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   for (uint32_t i = 0; i < tile->pubq.count; i++) {
      const uint32_t g = tile->pubq.items[i];
      mgr->hot[g].flags &= ~SVSIM_NET_QUEUED;
      svsim_sync_silent(mgr, g);
   }
   tile->pubq.count = 0;
}

void svsim_mt_rt_sched_local(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                             uint32_t q, uint8_t bits, uint64_t now,
                             int64_t after, int64_t reject)
{
   bits &= 3u;
   svsim_delay_t *d = &(mgr->dly[q]);
   const bool is_bdy = mgr->mt->dly_bdy[q] != 0;

   if (after <= 0) {
      if (d->flags & SVSIM_DLY_VALID) {
         tile->st_dly_cancel++;
         if (d->ovf != 0) {
            svsim_mt_ovf_free_chain(tile, d->ovf);
            d->ovf = 0;
         }
         d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
      }
      tile->st_dly_after0++;
      svsim_delay_store(mgr, q, bits);
      return;
   }

   const uint64_t when = now + (uint64_t)after;
   const uint64_t rej = (reject < 0 || reject > after)
      ? (uint64_t)after : (uint64_t)reject;
   const uint64_t cut = when - rej;

   if (!(d->flags & SVSIM_DLY_VALID)) {
      if ((d->flags & SVSIM_DLY_DRIVEN) && bits == d->drv_bits)
         return;
      d->due   = when;
      d->bits  = bits;
      d->flags |= SVSIM_DLY_VALID;
      tile->st_dly_sched++;
      { svsim_mt_dslot_t *tds_ = svsim_mt_dslot_get(tile, when, is_bdy, now); svsim_mt_dslot_push_q(tile, tds_, q, when); }
      return;
   }

   if (likely(d->ovf == 0)) {
      if (d->due >= when || (d->due >= cut && d->bits != bits)) {
         tile->st_dly_cancel++;
         if ((d->flags & SVSIM_DLY_DRIVEN) && bits == d->drv_bits) {
            d->flags &= ~SVSIM_DLY_VALID;
            return;
         }
         d->due  = when;
         d->bits = bits;
         tile->st_dly_sched++;
         { svsim_mt_dslot_t *tds_ = svsim_mt_dslot_get(tile, when, is_bdy, now); svsim_mt_dslot_push_q(tile, tds_, q, when); }
         return;
      }
      if (d->bits == bits)
         return;

      const uint32_t ov_id = svsim_mt_ovf_alloc(tile);
      svsim_mt_ovf_t *ov = &(tile->dly_ovf[ov_id - 1]);
      ov->due  = when;
      ov->bits = bits;
      ov->next = 0;
      d->ovf   = ov_id;
      d->flags |= SVSIM_DLY_DEEP;
      tile->st_dly_sched++;
      tile->st_dly_deep++;
      { svsim_mt_dslot_t *tds_ = svsim_mt_dslot_get(tile, when, is_bdy, now); svsim_mt_dslot_push_q(tile, tds_, q, when); }
      return;
   }

   bool head_kept = false;
   uint32_t ov_cur = d->ovf;
   d->ovf = 0;

   if (d->due < when && !(d->due >= cut && d->bits != bits)) {
      head_kept = true;
   }
   else {
      tile->st_dly_cancel++;
      if (d->due >= when) {
         svsim_mt_ovf_free_chain(tile, ov_cur);
         ov_cur = 0;
      }
   }

   uint32_t kept_tail = 0;
   uint8_t tail_bits = head_kept ? d->bits : 0u;

   while (ov_cur != 0) {
      const uint32_t idx = ov_cur - 1;
      svsim_mt_ovf_t *ov = &(tile->dly_ovf[idx]);
      const uint32_t next = ov->next;

      if (ov->due >= when) {
         svsim_mt_ovf_free_chain(tile, ov_cur);
         break;
      }
      if (ov->due >= cut && ov->bits != bits) {
         ov->next = tile->dly_ovf_free;
         tile->dly_ovf_free = ov_cur;
         tile->st_dly_cancel++;
         ov_cur = next;
         continue;
      }

      if (!head_kept) {
         d->due  = ov->due;
         d->bits = ov->bits;
         head_kept = true;
         tail_bits = ov->bits;
         ov->next = tile->dly_ovf_free;
         tile->dly_ovf_free = ov_cur;
      }
      else {
         ov->next = 0;
         if (kept_tail == 0)
            d->ovf = ov_cur;
         else
            tile->dly_ovf[kept_tail - 1].next = ov_cur;
         kept_tail = ov_cur;
         tail_bits = ov->bits;
      }
      ov_cur = next;
   }

   if (!head_kept) {
      d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
      if ((d->flags & SVSIM_DLY_DRIVEN) && bits == d->drv_bits)
         return;
      d->due   = when;
      d->bits  = bits;
      d->flags |= SVSIM_DLY_VALID;
      tile->st_dly_sched++;
      { svsim_mt_dslot_t *tds_ = svsim_mt_dslot_get(tile, when, is_bdy, now); svsim_mt_dslot_push_q(tile, tds_, q, when); }
      return;
   }

   if (tail_bits == bits) {
      if (d->ovf == 0)
         d->flags &= ~SVSIM_DLY_DEEP;
      return;
   }

   const uint32_t new_id = svsim_mt_ovf_alloc(tile);
   svsim_mt_ovf_t *nov = &(tile->dly_ovf[new_id - 1]);
   nov->due  = when;
   nov->bits = bits;
   nov->next = 0;
   if (kept_tail == 0)
      d->ovf = new_id;
   else
      tile->dly_ovf[kept_tail - 1].next = new_id;
   d->flags |= SVSIM_DLY_DEEP;
   tile->st_dly_sched++;
   tile->st_dly_deep++;
   { svsim_mt_dslot_t *tds_ = svsim_mt_dslot_get(tile, when, is_bdy, now); svsim_mt_dslot_push_q(tile, tds_, q, when); }
}

static void svsim_mt_forward(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                             uint32_t g)
{
   const uint32_t nwords = mgr->hot[g].nwords;
   const uint64_t *sa = net_a(mgr, g), *sb = net_b(mgr, g);
   const uint32_t hi = mgr->edge_fwd ? mgr->fwd_qhi[g] : mgr->fwd_lo[g + 1];
   for (uint32_t i = mgr->fwd_lo[g]; i < hi; i++) {
      const uint32_t d = mgr->fwd[i].net;
      if (mgr->fwd[i].quiet && mgr->edge_fwd) {
         svsim_mt_forward(mgr, tile, d);
         continue;
      }
      uint64_t *da = mgr->arena + mgr->fwd[i].a_off;
      bool changed = false;
      if (net_two_state(mgr, d)) {
         for (uint32_t w = 0; w < nwords; w++) {
            if (da[w] != sa[w]) {
               da[w] = sa[w];
               changed = true;
            }
         }
      }
      else {
         uint64_t *db = da + mgr->arena_words;
         for (uint32_t w = 0; w < nwords; w++) {
            if (da[w] != sa[w] || db[w] != sb[w]) {
               da[w] = sa[w];
               db[w] = sb[w];
               changed = true;
            }
         }
      }
      tile->st_fwd++;
      if (changed)
         svsim_mt_mark(mgr, tile, d);
   }
}

static void svsim_mt_mark(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                          uint32_t g)
{
#ifdef DEBUG
   if (unlikely(tile->mt->net_tile[g] != tile->tid))
      fatal_trace("svsim-mt: net %u owned by tile %u marked on tile %u",
                  g, tile->mt->net_tile[g], tile->tid);
#endif
   svsim_hotrec_t *h = &(mgr->hot[g]);
   if (unlikely(h->aux & SVSIM_HAUX_VAL1_WATCH))
      svsim_sync_val1_net(mgr, g);

   const uint32_t *c2l = tile->mt->comb_to_local;
   for (uint32_t i = mgr->nets[g].fan_lo; i < h->fan_hi; i++) {
      const uint32_t id = mgr->fan[i] & ~SVSIM_FAN_PROC;
      const uint32_t loc = c2l[id];
#ifdef DEBUG
      if (unlikely(loc >= tile->n_comb || tile->local_to_comb[loc] != id))
         fatal_trace("svsim-mt: comb %u (loc %u) marked on wrong tile %u (net %u)",
                     id, loc, tile->tid, g);
#endif
      svsim_mt_l0_set(tile, loc);
   }
   for (uint32_t i = h->fan_hi; i < h->ff_hi; i++)
      svsim_arm(mgr, mgr->fan[i]);

   if (unlikely(h->flags & SVSIM_NET_SLOW)) {
      if (h->flags & SVSIM_NET_EDGES)
         svsim_edge_test(mgr, g);
      if ((h->flags & SVSIM_NET_PUB) && h->written
          && (h->flags & SVSIM_NET_QUEUED) == 0) {
         h->flags |= SVSIM_NET_QUEUED;
         APUSH(tile->pubq, g);
      }
      if (h->flags & SVSIM_NET_SLINK) {
         const uint8_t out = h->slink_out;
         if (out & SVSIM_SLINK_OUT_DN)
            svsim_slink_push_down(mgr, g, false, false);
         if (out & SVSIM_SLINK_OUT_UP)
            svsim_slink_push_up(mgr, g);
      }
      if (h->flags & SVSIM_NET_FWD)
         svsim_mt_forward(mgr, tile, g);
      if (unlikely(h->flags & SVSIM_NET_CC_IN)) {
         if (unlikely(h->aux & (SVSIM_HAUX_STAGE_P | SVSIM_HAUX_STAGE_SRC
                                | SVSIM_HAUX_REPLAY_IN | SVSIM_HAUX_TCHECK)))
            svsim_mark_stage_net(mgr, g, h, h->aux);
      }
   }
}

static inline uint32_t svsim_mt_l0_first(svsim_mt_tile_t *tile)
{
   const uint32_t nw = tile->l0_nw;
   uint32_t w = tile->l0_lo;
   if (w >= nw)
      return nw;
   if (tile->l0_w[w] != 0)
      return w;
   uint32_t sw = w >> 6;
   uint64_t sm = tile->l0_s[sw] & (~UINT64_C(0) << (w & 63));
   while (sm == 0) {
      sw++;
      if ((sw << 6) >= nw) {
         tile->l0_lo = nw;
         return nw;
      }
      sm = tile->l0_s[sw];
   }
   w = (sw << 6) + __builtin_ctzll(sm);
   tile->l0_lo = w;
   return w;
}

static inline bool svsim_mt_eval_lut(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                                     uint32_t id)
{
   const uint32_t li = mgr->disp_lut[id];
   svsim_lut_t *lut = &(mgr->luts[li]);
   if (unlikely(lut->probed != 1))
      return svsim_call_impl(mgr, id, SVSIM_MODE_EXACT);
   uint8_t *v1 = mgr->val1;
   const uint32_t *io = lut->in_off;
   const uint32_t v0 = v1[io[0]], va = v1[io[1]], vb = v1[io[2]];
   const uint32_t vc = v1[io[3]];
   uint32_t unk = v0 | va | vb | vc;
   uint32_t idx = (v0 & 1u) | ((va & 1u) << 1) | ((vb & 1u) << 2)
      | ((vc & 1u) << 3);
   if (lut->nin > 4) {
      const uint32_t vd = v1[io[4]], ve = v1[io[5]];
      unk |= vd | ve;
      idx |= ((vd & 1u) << 4) | ((ve & 1u) << 5);
   }
   if (unlikely(unk & 2u))
      return svsim_call_impl(mgr, id, SVSIM_MODE_EXACT);
   const uint8_t flags = lut->flags;
   const uint64_t oa = (lut->tab_a >> idx) & 1u;
   const uint64_t ob = unlikely(flags & SVSIM_LUT_HAS_B)
      ? ((lut->u.tab_b >> idx) & 1u) : 0;
   const uint8_t nval = (uint8_t)((ob << 1) | oa);
   const uint32_t ooff = lut->out_off;

   tile->st_visits++;
   tile->st_lut_evals++;
   if (v1[ooff] == nval)
      return true;

   v1[ooff] = nval;
   uint64_t *arena_a = mgr->arena;
   arena_a[ooff] = oa;
   if (!(flags & SVSIM_LUT_OUT_2S))
      arena_a[mgr->arena_words + ooff] = ob;

   const uint32_t foff = lut->fwd_off;
   if (foff != SVSIM_NONE) {
      const uint32_t raw_g = mgr->lut_raw_g[li];
      if (likely((mgr->hot[raw_g].flags & SVSIM_NET_SLOW) == SVSIM_NET_FWD)) {
         tile->st_fwd++;
         if (v1[foff] == nval)
            return true;
         v1[foff] = nval;
         arena_a[foff] = oa;
         if (!(flags & SVSIM_LUT_FWD_2S))
            arena_a[mgr->arena_words + foff] = ob;
         svsim_mt_mark(mgr, tile, lut->out_g);
      }
      else
         svsim_mt_mark(mgr, tile, raw_g);
   }
   else
      svsim_mt_mark(mgr, tile, lut->out_g);

   return true;
}

static bool svsim_mt_settle_l0(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   const uint32_t nw = tile->l0_nw;
   const uint64_t *lmask = mgr->lut_mask;
   unsigned passes = 0;

   for (;;) {
      const uint32_t w = svsim_mt_l0_first(tile);
      if (w >= nw)
         return true;

      uint64_t *wp = &(tile->l0_w[w]);
      uint64_t bits = *wp;
      unsigned bit = __builtin_ctzll(bits);
      tile->l0_lo = w + 1;
      for (;;) {
         *wp = bits & ~(UINT64_C(1) << bit);
         const uint32_t loc = w * 64 + bit;
         const uint32_t id = tile->local_to_comb[loc];

         if (lmask != NULL && ((lmask[id >> 6] >> (id & 63)) & 1u)) {
            if (!svsim_mt_eval_lut(mgr, tile, id))
               return false;
         }
         else {
            if (!svsim_call_impl(mgr, id, SVSIM_MODE_EXACT))
               return false;
         }

         bits = *wp;
         if (bits == 0) {
            tile->l0_s[w >> 6] &= ~(UINT64_C(1) << (w & 63));
            break;
         }
         const unsigned nbit = __builtin_ctzll(bits);
         if (nbit <= bit) {
            if (++passes > mgr->pass_limit) {
               tile->hit_error = true;
               return false;
            }
         }
         bit = nbit;
      }
      if (tile->l0_lo <= w) {
         if (++passes > mgr->pass_limit) {
            tile->hit_error = true;
            return false;
         }
      }
   }
}

static void svsim_mt_flush_stages(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                                  uint64_t now)
{
   if (tile->stage_q.count == 0)
      return;

   uint32_t q_stack[64];
   const uint32_t nq = tile->stage_q.count;
   uint32_t *q = (nq <= 64) ? q_stack : xmalloc_array(nq, sizeof(uint32_t));
   memcpy(q, tile->stage_q.items, nq * sizeof(uint32_t));
   tile->stage_q.count = 0;

   for (uint32_t i = 0; i < nq; i++)
      mgr->hot[q[i]].aux &= ~SVSIM_HAUX_STAGE_QUEUED;

   for (uint32_t i = 0; i < nq; i++) {
      const uint32_t g = q[i];
      if (!(mgr->hot[g].aux & SVSIM_HAUX_STAGE_P))
         continue;
      const uint32_t lo = mgr->stage_p_lo[g];
      const uint32_t hi = mgr->stage_p_lo[g + 1];
      for (uint32_t k = lo; k < hi; k++) {
         const uint32_t s = mgr->stage_p_list[k];
         const svsim_stage_fast_t *f =
            mgr->stage_fast != NULL ? &(mgr->stage_fast[s]) : NULL;
         if (likely(f != NULL && f->simple_2s && f->is_net)) {
            const svsim_stage_t *st = &(mgr->stages[s]);
            const uint32_t prev_off = mgr->stage_prev_off[s];
            const uint8_t nv = svsim_stage_read_bit0(mgr, st->p_net);
            const uint8_t ov = mgr->stage_prev[prev_off];
            if (nv == ov)
               continue;
            if (unlikely((ov | nv) > 1u)) {
               svsim_eval_stage(mgr, s, now);
               continue;
            }
            mgr->stage_prev[prev_off] = nv;
            tile->st_stage_net++;
            const int64_t d = nv ? (int64_t)f->d01 : (int64_t)f->d10;
            const int64_t r = nv ? (int64_t)f->r01 : (int64_t)f->r10;
            const uint32_t dq = mgr->stage_dly_base[s];
            if (likely(d > 0 && mgr->mt->dly_tile[dq] == tile->tid)) {
               svsim_delay_t *dly = &(mgr->dly[dq]);
               if (likely(!(dly->flags & SVSIM_DLY_VALID))) {
                  if ((dly->flags & SVSIM_DLY_DRIVEN)
                      && nv == dly->drv_bits)
                     continue;
                  const uint64_t when = now + (uint64_t)d;
                  dly->due   = when;
                  dly->bits  = nv;
                  dly->flags |= SVSIM_DLY_VALID;
                  tile->st_dly_sched++;
                  svsim_mt_dslot_t *tds =
                     svsim_mt_dslot_get(tile, when,
                                        mgr->mt->dly_bdy[dq] != 0, now);
                  svsim_mt_dslot_push_q(tile, tds, dq, when);
                  continue;
               }
            }
            svsim_delay_sched_at(mgr, dq, nv, now, d, r);
            continue;
         }
         svsim_eval_stage(mgr, s, now);
      }
   }

   if (q != q_stack)
      free(q);
}

static inline bool svsim_mt_eval_fflut(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                                       uint32_t k, uint32_t id, svsim_ffstate_t *fs)
{
   const uint32_t fi = mgr->ff_lut[k] - 1;
   svsim_fflut_t *fl = &(mgr->ffluts[fi]);
   if (unlikely(fl->probed != 1)) {
      tile->cur_ff = k;
      tile->sample_quiet = false;
      const bool ok = svsim_call_impl(mgr, id, SVSIM_MODE_SAMPLE);
      tile->cur_ff = SVSIM_NONE;
      if (!ok)
         return false;
      if (!tile->sample_quiet && !fs->in_commit) {
         fs->in_commit = 1;
         APUSH(tile->commits, id);
      }
      return true;
   }

   const uint8_t *v1 = mgr->val1;
   const uint32_t *io = fl->in_off;
   const uint32_t v0 = v1[io[0]], va = v1[io[1]], vb = v1[io[2]];
   const uint32_t vc = v1[io[3]], vd = v1[io[4]], ve = v1[io[5]];
   const uint32_t unk = v0 | va | vb | vc | vd | ve;
   if (unlikely(unk & 2u)) {
      tile->cur_ff = k;
      tile->sample_quiet = false;
      const bool ok = svsim_call_impl(mgr, id, SVSIM_MODE_SAMPLE);
      tile->cur_ff = SVSIM_NONE;
      if (!ok)
         return false;
      if (!tile->sample_quiet && !fs->in_commit) {
         fs->in_commit = 1;
         APUSH(tile->commits, id);
      }
      return true;
   }

   const uint32_t idx = (v0 & 1u) | ((va & 1u) << 1) | ((vb & 1u) << 2)
      | ((vc & 1u) << 3) | ((vd & 1u) << 4) | ((ve & 1u) << 5);
   const uint64_t na = (fl->tab_a >> idx) & 1u;
   const uint64_t nb = (fl->flags & SVSIM_FFLUT_HAS_B)
      ? ((fl->tab_b >> idx) & 1u) : 0;
   const uint64_t ca = idx & 1u;

   tile->st_visits++;
   tile->st_fflut_evals++;
   if ((na == ca) & (nb == 0) & !fs->in_commit) {
      tile->st_fflut_skip++;
      return true;
   }

   const uint32_t noff = fl->out_next;
   mgr->arena[mgr->next_words + noff] = na;
   if (!(fl->flags & SVSIM_FFLUT_OUT_2S))
      mgr->arena[mgr->next_words + mgr->ff_words + noff] = nb;

   if (!fs->in_commit) {
      fs->in_commit = 1;
      APUSH(tile->ff_chg, fi);
   }
   return true;
}

static bool svsim_mt_sample_ffs(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   svsim_mt_u32_list_t *trig = tile->trig_cur;
   const uint32_t ncomb = mgr->ncomb;
   const bool use_abits = mgr->eg_armed != NULL;

   for (unsigned i = 0; i < trig->count; i++) {
      const svsim_egroup_t *eg = &(mgr->groups[trig->items[i]]);
      if (eg->narmed == 0)
         continue;
      if (use_abits) {
         const uint32_t base = eg->mem_lo;
         const uint32_t total = eg->mem_hi - base;
         const uint32_t nw = (total + 63) >> 6;
         const uint64_t *aw = mgr->eg_armed + eg->armed_wlo;
         uint32_t handled = 0;
         for (uint32_t wi = 0; wi < nw; wi++) {
            uint64_t m = aw[wi];
            while (m != 0) {
               const uint32_t bit = __builtin_ctzll(m);
               m &= m - 1;
               const uint32_t j = base + (wi << 6) + bit;
               const uint32_t id = mgr->ffmem[j];
               const uint32_t k = id - ncomb;
               svsim_ffstate_t *fs = &(mgr->ff[k]);
               handled++;
               if (fs->serial == tile->serial)
                  continue;
               fs->serial = tile->serial;
               svsim_disarm(mgr, k);
               tile->st_ff_runs++;
               if (unlikely(mgr->ff_sequdp != NULL && mgr->ff_sequdp[k] != 0)) {
                  svsim_eval_sequdp(mgr, k, fs);
                  continue;
               }
               if (mgr->ff_lut != NULL && mgr->ff_lut[k] != 0) {
                  if (!svsim_mt_eval_fflut(mgr, tile, k, id, fs))
                     return false;
                  continue;
               }
               tile->cur_ff = k;
               tile->sample_quiet = false;
               const bool ok = svsim_call_impl(mgr, id, SVSIM_MODE_SAMPLE);
               tile->cur_ff = SVSIM_NONE;
               if (!ok)
                  return false;
               if (!tile->sample_quiet && !fs->in_commit) {
                  fs->in_commit = 1;
                  APUSH(tile->commits, id);
               }
            }
         }
         tile->st_ff_skips += total - handled;
         continue;
      }
      for (uint32_t j = eg->mem_lo; j < eg->mem_hi; j++) {
         const uint32_t id = mgr->ffmem[j];
         const uint32_t k = id - ncomb;
         svsim_ffstate_t *fs = &(mgr->ff[k]);
         if (fs->serial == tile->serial)
            continue;
         if (!mgr->ff_armed[k]) {
            tile->st_ff_skips++;
            continue;
         }
         fs->serial = tile->serial;
         svsim_disarm(mgr, k);
         tile->st_ff_runs++;
         if (unlikely(mgr->ff_sequdp != NULL && mgr->ff_sequdp[k] != 0)) {
            svsim_eval_sequdp(mgr, k, fs);
            continue;
         }
         tile->cur_ff = k;
         tile->sample_quiet = false;
         const bool ok = svsim_call_impl(mgr, id, SVSIM_MODE_SAMPLE);
         tile->cur_ff = SVSIM_NONE;
         if (!ok)
            return false;
         if (!tile->sample_quiet && !fs->in_commit) {
            fs->in_commit = 1;
            APUSH(tile->commits, id);
         }
      }
   }
   trig->count = 0;
   return true;
}

static void svsim_mt_commit_sequdps(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   uint64_t *arena_a = mgr->arena;
   uint64_t *arena_b = mgr->arena + mgr->arena_words;
   uint64_t *next_a = mgr->arena + mgr->next_words;
   uint64_t *next_b = mgr->arena + mgr->next_words + mgr->ff_words;
   for (unsigned i = 0; i < tile->sequdp_chg.count; i++) {
      const uint32_t si = tile->sequdp_chg.items[i];
      const svsim_sequdp_rt_t *su = &(mgr->sequdps[si]);
      mgr->ff[su->k].in_commit = 0;
      const uint32_t og = su->out_g;
      const uint32_t noff = su->out_next;
      const uint32_t ooff = su->out_off;
      const uint64_t na = next_a[noff] & 1u;
      const uint64_t nb = su->out_2s ? 0u : (next_b[noff] & 1u);
      bool chg;
      if (su->out_2s) {
         chg = arena_a[ooff] != na;
         if (chg)
            arena_a[ooff] = na;
      }
      else {
         chg = (arena_a[ooff] != na) | (arena_b[ooff] != nb);
         if (chg) {
            arena_a[ooff] = na;
            arena_b[ooff] = nb;
         }
      }
      if (chg) {
         if (mgr->val1 != NULL)
            mgr->val1[ooff] = (uint8_t)((nb << 1) | na);
         svsim_mt_mark(mgr, tile, og);
      }
   }
   tile->sequdp_chg.count = 0;
}

static bool svsim_mt_commit_ffs(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile)
{
   if (tile->ff_chg.count > 0) {
      uint64_t *arena_a = mgr->arena;
      uint64_t *arena_b = mgr->arena + mgr->arena_words;
      uint64_t *next_a = mgr->arena + mgr->next_words;
      uint64_t *next_b = mgr->arena + mgr->next_words + mgr->ff_words;
      for (unsigned i = 0; i < tile->ff_chg.count; i++) {
         const uint32_t fi = tile->ff_chg.items[i];
         const svsim_fflut_t *fl = &(mgr->ffluts[fi]);
         const uint32_t k = mgr->fflut_k[fi];
         mgr->ff[k].in_commit = 0;
         const uint32_t noff = fl->out_next;
         const uint32_t ooff = fl->in_off[0];
         const bool out_2s = !!(fl->flags & SVSIM_FFLUT_OUT_2S);
         const uint64_t na = next_a[noff] & 1u;
         const uint64_t nb = out_2s ? 0 : (next_b[noff] & 1u);
         bool chg;
         if (out_2s) {
            chg = arena_a[ooff] != na;
            if (chg)
               arena_a[ooff] = na;
         }
         else {
            chg = (arena_a[ooff] != na) | (arena_b[ooff] != nb);
            if (chg) {
               arena_a[ooff] = na;
               arena_b[ooff] = nb;
            }
         }
         if (chg) {
            const uint32_t v = (uint32_t)((nb << 1) | na);
            if (mgr->val1 != NULL)
               mgr->val1[ooff] = (uint8_t)v;
            const uint32_t og = fl->out_g;
            if ((fl->flags & SVSIM_FFLUT_DLY)
                && likely((mgr->hot[og].flags & SVSIM_NET_SLOW) == 0)) {
               if (unlikely((fl->flags & SVSIM_FFLUT_SELF_ARM)
                            || (nb != 0 && mgr->hot[og].ff_hi > mgr->hot[og].fan_hi)))
                  svsim_arm(mgr, k);
               const uint8_t dbits = (fl->dly_map >> (v * 2)) & 3u;
               svsim_delay_sched_at(mgr, fl->dly_g, dbits,
                                    tile->cur_now, fl->dly_after, fl->dly_after);
            }
            else
               svsim_mt_mark(mgr, tile, og);
         }
      }
      tile->ff_chg.count = 0;
   }

   for (unsigned i = 0; i < tile->commits.count; i++) {
      const uint32_t id = tile->commits.items[i];
      mgr->ff[id - mgr->ncomb].in_commit = 0;
      if (!svsim_call_impl(mgr, id, SVSIM_MODE_COMMIT))
         return false;
   }
   tile->commits.count = 0;
   return true;
}

static void svsim_mt_eval_tchecks(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                                  uint64_t now)
{
   const uint32_t ndirty = tile->tc_dirty.count;
   if (likely(ndirty == 0))
      return;

   const uint32_t *dirty = tile->tc_dirty.items;
   for (uint32_t i = 0; i < ndirty; i++) {
      svsim_tc_pin_t *pin = &(mgr->tc_pins[dirty[i]]);
      pin->queued = 0;
      pin->last_event = now;
   }

   for (uint32_t i = 0; i < ndirty; i++) {
      svsim_tc_pin_t *pin = &(mgr->tc_pins[dirty[i]]);
      const uint8_t old = pin->old_val;
      const uint8_t cur = pin->cur_val;

      if (pin->inline_ref_ok) {
         const bool pos = (pin->edge_filter == 1);
         if (!svsim_tc_match_edge(pos, old, cur, now))
            continue;
         const int64_t inow = (int64_t)now;
         uint32_t j = 0;
         while (j < pin->armed.count) {
            const uint32_t cid = pin->armed.items[j];
            svsim_tc_eval_target(mgr->model, mgr, cid, 1u, now, 0);
            svsim_tc_check_t *ck = &(mgr->tc_checks[cid]);
            if ((__int128)ck->stamp1 + (__int128)ck->lim0 < (__int128)inow) {
               ck->armed = 0;
               pin->armed.items[j] = pin->armed.items[--pin->armed.count];
            }
            else
               j++;
         }
         pin->ref_stamp = inow;
         pin->ref_have  = 1;
         continue;
      }

      if (pin->edge_filter == 1) {
         if (svsim_tc_match_edge(true, old, cur, now)) {
            for (uint32_t t = pin->pos_lo; t < pin->pos_hi; t++)
               svsim_tc_eval_target(mgr->model, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, 0);
         }
      }
      else if (pin->edge_filter == 2) {
         if (svsim_tc_match_edge(false, old, cur, now)) {
            for (uint32_t t = pin->neg_lo; t < pin->neg_hi; t++)
               svsim_tc_eval_target(mgr->model, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, 0);
         }
      }
      else {
         if (pin->lvl_lo < pin->lvl_hi && (now > 0 || old < 2)) {
            for (uint32_t t = pin->lvl_lo; t < pin->lvl_hi; t++)
               svsim_tc_eval_target(mgr->model, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, 0);
         }
         if (pin->pos_lo < pin->pos_hi
             && svsim_tc_match_edge(true, old, cur, now)) {
            for (uint32_t t = pin->pos_lo; t < pin->pos_hi; t++)
               svsim_tc_eval_target(mgr->model, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, 0);
         }
         if (pin->neg_lo < pin->neg_hi
             && svsim_tc_match_edge(false, old, cur, now)) {
            for (uint32_t t = pin->neg_lo; t < pin->neg_hi; t++)
               svsim_tc_eval_target(mgr->model, mgr, mgr->tc_targets[t].check_id,
                                    mgr->tc_targets[t].mode, now, 0);
         }
      }
   }

   tile->tc_dirty.count = 0;
}

void svsim_mt_rt_exec_tile_epoch(rt_svsim_mgr_t *mgr, svsim_mt_tile_t *tile,
                                 uint64_t horizon)
{
   svsim_tls_tile   = tile;
   svsim_batch_args = tile->batch_args;
   svsim_tlab       = tile->tlab;

   uint64_t wnext;
   while (svsim_mt_tile_next_when(tile, &wnext) && wnext < horizon) {
      const uint64_t ts = wnext;
      tile->cur_now = ts;
      tile->max_exec_now = ts;
      tile->st_steps++;

      do {
         const svsim_mt_dslot_t *ns = svsim_mt_tile_next_slot(tile);
         assert(ns == NULL || !ns->has_bdy);
         (void)ns;
         svsim_mt_dslot_t *ds = svsim_mt_dslot_pop(tile);

         const unsigned n = ds->nets.count;
         const uint32_t *items = ds->nets.items;
         for (unsigned i = 0; i < n; i++) {
            const uint32_t q = items[i];
            svsim_delay_t *d = &(mgr->dly[q]);
            if (!(d->flags & SVSIM_DLY_VALID) || d->due != ts)
               continue;
            const uint8_t bits = d->bits;
            if (d->ovf == 0)
               d->flags &= ~(SVSIM_DLY_VALID | SVSIM_DLY_DEEP);
            else {
               const uint32_t idx = d->ovf - 1;
               svsim_mt_ovf_t *ov = &(tile->dly_ovf[idx]);
               d->due  = ov->due;
               d->bits = ov->bits;
               d->ovf  = ov->next;
               if (d->ovf == 0)
                  d->flags &= ~SVSIM_DLY_DEEP;
               ov->next = tile->dly_ovf_free;
               tile->dly_ovf_free = idx + 1;
            }
            tile->st_dly_commit++;
            svsim_delay_store(mgr, q, bits);
         }
         svsim_mt_dslot_recycle(tile, ds);
      } while (svsim_mt_tile_next_when(tile, &wnext) && wnext == ts);

      // Local delta-cycle settle loop at timestamp `ts`
      for (;;) {
         // 1. Update / comb settle + hosted stage flush (handles after==0)
         do {
            if (!svsim_mt_settle_l0(mgr, tile)) {
               tile->hit_error = true;
               goto done;
            }
            if (tile->stage_q.count > 0)
               svsim_mt_flush_stages(mgr, tile, ts);
         } while (tile->l0_lo < tile->l0_nw || tile->stage_q.count > 0);

         // 2. Process slot: FF sampling
         if (tile->trig_cur->count > 0) {
            if (!svsim_mt_sample_ffs(mgr, tile)) {
               tile->hit_error = true;
               goto done;
            }
            svsim_mt_u32_list_t *tl = tile->trig_cur;
            tile->trig_cur = tile->trig_next;
            tile->trig_next = tl;
            tile->serial++;
         }

         // 3. Delay-free sequential UDP commits (Active region)
         if (unlikely(tile->sequdp_chg.count > 0)) {
            svsim_mt_commit_sequdps(mgr, tile);
            do {
               if (!svsim_mt_settle_l0(mgr, tile)) {
                  tile->hit_error = true;
                  goto done;
               }
               if (tile->stage_q.count > 0)
                  svsim_mt_flush_stages(mgr, tile, ts);
            } while (tile->l0_lo < tile->l0_nw || tile->stage_q.count > 0);
         }

         // 4. NBA slot: FF commits
         if (tile->ff_chg.count > 0 || tile->commits.count > 0) {
            if (!svsim_mt_commit_ffs(mgr, tile)) {
               tile->hit_error = true;
               goto done;
            }
            continue;
         }

         if (tile->trig_cur->count == 0
             && tile->l0_lo >= tile->l0_nw
             && tile->stage_q.count == 0)
            break;
      }

      // 5. Postponed timing checks at `ts`
      if (tile->tc_dirty.count > 0)
         svsim_mt_eval_tchecks(mgr, tile, ts);
   }

done:
   svsim_tls_tile   = NULL;
   svsim_batch_args = NULL;
   svsim_tlab       = NULL;
}
