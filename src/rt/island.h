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

#ifndef _RT_ISLAND_H
#define _RT_ISLAND_H

#include "prim.h"
#include "jit/jit.h"
#include "rt/defs.h"
#include "rt/model.h"
#include "rt/sva.h"

#include <stdint.h>

typedef enum {
   RT_ISIG_IN             = (1u << 0),
   RT_ISIG_OUT            = (1u << 1),
   RT_ISIG_TWO_STATE      = (1u << 2),
   RT_ISIG_IS_NET         = (1u << 3),
   RT_ISIG_COMB_WRITTEN   = (1u << 4),
   RT_ISIG_COMB_READ      = (1u << 5),
   RT_ISIG_FF_WRITTEN     = (1u << 6),
   RT_ISIG_OBSERVED       = (1u << 7),
   RT_ISIG_DIRECT_LINK    = (1u << 8),
   RT_ISIG_STD_LOGIC9     = (1u << 9),
   RT_ISIG_STD_LOGIC_ELEM = (1u << 10),
   RT_ISIG_VHDL_SCHED     = (1u << 11),
   RT_ISIG_VHDL           = (1u << 12),
   RT_ISIG_SOLE_OWNER     = (1u << 13),
   RT_ISIG_LAST_OUT_VALID = (1u << 14),
   RT_ISIG_PRUNED         = (1u << 15),
   RT_ISIG_SPARSE_RAM     = (1u << 16),
   RT_ISIG_PROC_COMB      = (1u << 17),   // Written by always_comb/always @*
   RT_ISIG_RESET_LATE     = (1u << 18),   // Not settled before time zero
   RT_ISIG_ACT            = (1u << 19),   // Change byte read by VHDL comb
   RT_ISIG_SPEC_A         = (1u << 20),   // Island runs its Mode A variant
   RT_ISIG_SPEC_MIX       = (1u << 21),   // A direct target differs in layout
   RT_ISIG_SPEC_HELD      = (1u << 22),   // Mode A: kept as Mode B bytes
   RT_ISIG_SPEC_ROWF      = (1u << 23),   // Mode A layout: row clean bytes
   RT_ISIG_SPEC_ROWS      = (1u << 24),   // Mode A: some rows may be held
   RT_ISIG_MIX_MEMO       = (1u << 25),   // mix_memo is valid
   RT_ISIG_TOUCH_LOG      = (1u << 26),   // SV memory: element write log
   RT_ISIG_GLITCH_LOG     = (1u << 27),   // SV register: overwritten NBA log
   RT_ISIG_DIRECT_PUB     = (1u << 28),   // Direct source also published
   RT_ISIG_CLK_FANOUT     = (1u << 29),   // Leader copy of a clock copy group
   RT_ISIG_SPEC_FB        = (1u << 30),   // SV: kept to undo a variant call
   RT_ISIG_ARM_EVT        = (1u << 31),   // Event word before a_off
} rt_island_sig_flags_t;

// Speculative Mode A clean tracking (NVC_ISLAND_SPEC).  The Mode A state of
// an island has one "held" byte per island signal at
// RT_ISLAND_SPEC_HELD_OFF(hdr_bytes): a packed signal whose value is not all
// '0'/'1' is held, its exact Mode B bytes kept at its x_off in the same
// state half (rt_island_bind_sig_a) and its packed words unused.  The Mode A
// functions test the held byte before every load or store of a packed
// signal and return RT_ISLAND_DEOPT_UNCLEAN when it is set.  A 2D signal
// with RT_ISIG_SPEC_ROWF has one byte per row after its packed rows (in each
// state half, rounded up to 8 bytes): a set byte means the row is held (its
// Mode B bytes at x_off + row * width); loads of the row and partial stores
// into it return RT_ISLAND_DEOPT_ROW, a store of the whole row clears it.
// A sparse RAM keeps its row bytes after its packed rows in its own area.
// A flip-flop function storing a whole value into a held signal writes
// its packed next value and sets the signal's request byte (at
// RT_ISLAND_SPEC_REQ_OFF): the commit packs the signal again.

#define RT_ISLAND_SPEC_HELD_OFF(hdr)   ALIGN_UP((hdr), 8u)
#define RT_ISLAND_SPEC_REQ_OFF(hdr, n) (RT_ISLAND_SPEC_HELD_OFF(hdr) \
                                        + ALIGN_UP((n), 8u))
#define RT_ISLAND_SPEC_ROWF_BYTES(n)   ALIGN_UP((n), 8u)

// Process activity of VHDL island combinational functions: the state of a
// VHDL island with combinational processes starts with one change byte per
// island signal, then a byte that makes every process run, then two 64-bit
// counters (processes run, processes visited) that the comb function only
// updates when NVC_ISLAND_ACT_STATS was set when it was lowered.  A process
// runs when the run-all byte or the change byte of a signal it reads is
// set; a process that reads a signal without RT_ISIG_ACT always runs.  The
// runtime sets the change byte wherever it writes a new value into the
// island state (island_act_mark) and clears them after each call.  Then
// a byte set for the whole run when IEEE warnings are off (not off at time
// 0 only): the run guard of a process whose calls can only report IEEE
// warnings is then not needed (vi_emit_report_guard).
#define RT_ISLAND_ACT_ALL(nsigs)    (nsigs)
#define RT_ISLAND_ACT_CNT(nsigs)    ALIGN_UP((nsigs) + 1u, 8u)
#define RT_ISLAND_ACT_NOWARN(nsigs) (RT_ISLAND_ACT_CNT(nsigs) + 16u)
#define RT_ISLAND_ACT_WBITS(nsigs)  (RT_ISLAND_ACT_CNT(nsigs) + 24u)
#define RT_ISLAND_ACT_WBYTES(nsigs) ((((nsigs) + 63u) >> 6) * 8u)
#define RT_ISLAND_ACT_BYTES(nsigs)  (RT_ISLAND_ACT_WBITS(nsigs) \
                                     + RT_ISLAND_ACT_WBYTES(nsigs))
// Minimum comb-only external outputs before bitmap-driven A2 flush beats
// a contiguous sequential scan (shared between lowering and runtime).
#define RT_ISLAND_EXT_OUT_ACT_MIN   16u

#define RT_IEDGE_CLK_POSEDGE  (1u << 0)
#define RT_IEDGE_RST_POSEDGE  (1u << 1)
#define RT_IEDGE_VHDL         (1u << 2)
#define RT_IEDGE_VHDL_EVENT   (1u << 3)
#define RT_IEDGE_RST_LEVEL    (1u << 4)

// Bit set in the return value of a SystemVerilog flip-flop domain function
// when at least one R-cone report predicate of the domain evaluated to 1.
#define RT_ISLAND_FF_REPORT_HIT (INT64_C(1) << 62)

typedef struct {
   uint32_t  proc_id;
   uint32_t  guard_off;
   uint32_t *read_sigs;
   uint32_t  n_read_sigs;
   uint32_t  cap_read_sigs;
} rt_island_report_t;

// Flags of rt_island_ccone_t
#define RT_ICCONE_CLK_POSEDGE       (1u << 0)
#define RT_ICCONE_HAS_DISABLE       (1u << 1)
#define RT_ICCONE_DISABLE_IN_ENGINE (1u << 2)
#define RT_ICCONE_HAS_PASS_ACTION   (1u << 3)
#define RT_ICCONE_IS_COVER          (1u << 4)

typedef struct {
   uint32_t     sig_idx;
   uint32_t     src_a;
   uint32_t     src_b;      // UINT32_MAX if two-state
   uint32_t     dst_a;
   uint32_t     dst_b;      // UINT32_MAX if two-state
   uint32_t     bytes;
   rt_signal_t *sampled_sig; // Initial $sampled.x signal for t=0 / hist_init
   int32_t      sampled_off;
   bool         is_ext_sampled; // sig itself is parent-scope $sampled.*
} rt_island_shadow_copy_t;

typedef struct _rt_island_ccone {
   struct _rt_island  *isl;
   uint32_t            proc_id;
   uint32_t            clk_sig_idx;
   uint32_t            flags;
   jit_handle_t        eval_handle;
   void               *eval_func;
   jit_fast_entry_fn_t eval_fn;
   jit_handle_t        hist_init_handle;
   jit_handle_t        dis_eval_handle;
   void               *dis_eval_func;
   jit_fast_entry_fn_t dis_eval_fn;
   uint8_t            *hist_state;
   uint32_t            hist_bytes;
   int32_t             dis_sig_idx;       // 1-bit disable_in_engine sig or -1
   rt_signal_t        *disable_flag_sig;  // Kernel $disableN sig or NULL
   int32_t             disable_flag_off;
   uint32_t           *dis_sigs;          // All disable_sigs (for unprune/sync)
   uint32_t            n_dis_sigs;
   rt_proc_t          *proc;
   sva_t              *sva;
   uint8_t             armed;             // Updated via sva_set_notify
   uint8_t             dis_truth;         // 4-bit truth table over 1-bit SV val
   uint8_t             prev_dis;          // Last disable truth of dis_sig_idx
   uint8_t             sticky_disable;    // Async disable latched between ticks
   bool                quiet_probed;
   bool                has_quiet;
   bool                use_dfa;
   bool                dis_probed;
   bool                verify_flag_seen;  // NVC_CHECKER_VERIFY=1 pre-clear snap
   bool                verify_armed_valid;
   uint8_t             verify_armed_pre;
   uint64_t            verify_dis_hash;
   uint64_t            quiet_bits[SVA_QUIET_WORDS];
} rt_island_ccone_t;

#define RT_IFF_STD_LOGIC9   (1u << 0)
#define RT_IFF_TWO_STATE    (1u << 1)
#define RT_IFF_COMB_READ    (1u << 2)
#define RT_IFF_DIRECT_LINK  (1u << 3)
#define RT_IFF_SYNC_OUT     (1u << 4)
#define RT_IFF_SPARSE_RAM   (1u << 5)
#define RT_IFF_ACT          (1u << 6)
#define RT_IFF_TOUCH_LOG    (1u << 7)
#define RT_IFF_RUN          (1u << 8)   // Contiguous words of several signals
#define RT_IFF_GLITCH       (1u << 9)   // Overwritten NBA value log
#define RT_IFF_SPEC_ROWF    (1u << 10)  // Mode A 2D signal with row clean bytes
#define RT_IFF_HAS_NOTIFY   (RT_IFF_DIRECT_LINK | RT_IFF_SYNC_OUT)

// Element write log of a SystemVerilog island memory (RT_ISIG_TOUCH_LOG):
// the flip-flop functions append the index of each element they store to a
// log that follows the planes of the signal in the next-state half, so the
// commit compares and copies only those elements instead of the whole
// memory.  The log is a count followed by RT_ISLAND_TOUCH_CAP entries and a
// spare slot; a count above RT_ISLAND_TOUCH_CAP means the log overflowed
// (or a store was not to a single element) and the commit compares the
// whole signal.  The commit resets the count.
#define RT_ISLAND_TOUCH_CAP        16u
#define RT_ISLAND_TOUCH_MIN_ELEMS  16u
#define RT_ISLAND_TOUCH_BYTES      ((RT_ISLAND_TOUCH_CAP + 2u) * 8u)

// Overwritten non-blocking assignment log of a SystemVerilog island
// register (RT_ISIG_GLITCH_LOG): each non-blocking assignment is an update
// event of its own (IEEE 1800 4.9.4 and 10.4.2), so a register assigned
// more than once in a time step can change and change back, which wakes
// processes waiting for a change or an edge although its final value is
// the old one.  A register with more than one non-blocking assignment in
// the flip-flop processes of its island gets a log that follows its planes
// in the next-state half: a count, then RT_ISLAND_GLITCH_CAP entries of its
// a-plane words and as many of its b-plane words (4-state only), entry E
// word W at index E * nwords + W.  A store that changes a bit which the
// value it overwrites had already changed (against the state or the last
// logged value) appends the overwritten value; the commit publishes the
// logged values in order before the final one, so every bit goes through
// the same transitions as with --rtl-islands=off.  A count above
// RT_ISLAND_GLITCH_CAP means the log overflowed.  The commit resets the
// count.
#define RT_ISLAND_GLITCH_CAP        8u
#define RT_ISLAND_GLITCH_MAX_WORDS  16u
#define RT_ISLAND_GLITCH_BYTES(nwords, two_state) \
   (8u + RT_ISLAND_GLITCH_CAP * (nwords) * 8u * ((two_state) ? 1u : 2u))

#define RT_ISLAND_SPARSE_INLINE_CAP   16u
#define RT_ISLAND_SPARSE_INLINE_DATA  1024u

typedef struct {
   uint64_t sig_and_off;   // low32 = sig_idx, high32 = byte_off
   uint64_t len_and_data;  // low32 = len,     high32 = data_off
} rt_island_sparse_entry_t;

typedef struct {
   uint64_t                 count;
   uint64_t                 data_used;
   uint64_t                 isl_ptr;
   uint64_t                 pad;
   rt_island_sparse_entry_t entries[RT_ISLAND_SPARSE_INLINE_CAP];
   uint8_t                  data[RT_ISLAND_SPARSE_INLINE_DATA];
} rt_island_sparse_log_t;

typedef struct {
   uint32_t a_off;
   uint32_t count;      // STD_LOGIC9: total bytes; 2/4-state: nwords * nelems
   uint32_t sig_idx;
   uint16_t flags;      // RT_IFF_*
   uint16_t b_delta;    // 4-state: (b_off - a_off) >> 3 if < 0xFFFF, else 0xFFFF
} rt_island_ff_desc_t;

#define RT_IDIR_STD_LOGIC9  (1u << 0)
#define RT_IDIR_TWO_STATE   (1u << 1)
#define RT_IDIR_ACT         (1u << 2)   // Set the change byte (flags >> 8)
#define RT_IDIR_MIX         (1u << 3)   // With STD_LOGIC9: Mode A <-> Mode B
#define RT_IDIR_PUB         (1u << 4)   // Source is RT_ISIG_DIRECT_PUB
#define RT_IDIR_SPEC_SV     (1u << 5)   // With MIX: target has SV variants
#define RT_IDIR_NOWAKE      (1u << 6)   // With SPEC_SV: comb does not read it
#define RT_IDIR_MEMO        (1u << 7)   // With MIX: count source bytes memo
#define RT_IDIR_IDX_SHIFT   8u

typedef struct {
   uint32_t src_off;
   uint32_t dst_off;
   uint32_t len;
} rt_island_direct_slice_t;

typedef struct {
   struct _rt_island_sig    *src_s;
   rt_island_direct_slice_t  slice;
} rt_island_direct_in_t;

typedef struct {
   const uint8_t     *src_a;
   union {
      uint8_t                        *dst_a;
      const rt_island_direct_slice_t *slice;   // RT_IDIR_MIX VHDL sliced
   };
   union {
      const uint8_t                *src_b;
      const struct _rt_island_sig  *mix_src;   // RT_IDIR_MIX
   };
   union {
      uint8_t                      *dst_b;
      struct _rt_island_sig        *mix_dst;   // RT_IDIR_MIX
   };
   struct _rt_island *dst_isl;
   uint32_t           count;    // STD_LOGIC9: total bytes; 2/4-state: nwords * nelems
   uint32_t           flags;    // RT_IDIR_*, RT_IDIR_ACT index in bits 8+
} rt_island_direct_desc_t;

typedef struct {
   const uint8_t *src;
   uint8_t       *dst;
   uint32_t       nbytes;
   uint32_t       sig_idx;
} rt_island_in_desc_t;

typedef struct {
   const uint8_t  *src;
   const uint8_t  *cur;
   const uint64_t *word;   // Packed one-word output with a memo (Mode A)
   uint32_t        nbytes;
   uint32_t        sig_idx;
} rt_island_ext_out_desc_t;

typedef struct _rt_island_spec rt_island_spec_t;
typedef struct _rt_super_island rt_super_island_t;
typedef struct _rt_super_domain rt_super_domain_t;

#define RT_ISLAND_STRIDE(bytes) ALIGN_UP(MAX(64u, (bytes)), 64u)

typedef struct {
   uint32_t  sig_idx;
   uint64_t *mask;
   uint64_t *a;
   uint64_t *b;
   uint64_t *saved_a;
   uint64_t *saved_b;
} rt_island_force_t;

// A value put from VPI on bits of a net the island computes, or forced
// (island_hold_*): the bits held, the bits forced, the bits of a variable
// a combinational process writes held, the value put and the value the
// island last gave them, nwords words each
typedef struct {
   uint32_t  sig_idx;
   uint64_t *mask;
   uint64_t *fmask;
   uint64_t *cmask;         // Held while its process's inputs keep their
   uint64_t *inputs;        // values, which these are
   uint32_t  n_inputs;
   bool      stale;         // An input changed since (island_note_put)
   uint64_t *val_a;
   uint64_t *val_b;
   uint64_t *drv_a;
   uint64_t *drv_b;
} rt_island_hold_t;

typedef struct _rt_island_alias {
   rt_signal_t             *sig;
   struct _rt_island_sig   *src_s;
   int32_t                  sig_offset;
   uint32_t                 src_off;
   uint32_t                 width;   // 0 = full src_s
   struct _rt_island_alias *next;
} rt_island_alias_t;

typedef struct _rt_island_act {
   uint32_t off;      // Byte offset of the signal value, 8-byte aligned
   uint32_t nwords;   // Value size in 64-bit words including padding
   uint32_t idx;      // Island signal index (change byte)
} rt_island_act_t;

typedef struct _rt_island_sig {
   // Fields read per value change first (input watch, sync in and out)
   rt_signal_t            *sig;
   struct _rt_island      *isl;
   uint32_t                sig_idx;
   uint32_t                in_idx;
   uint32_t                flags;
   int32_t                 sig_offset;
   uint32_t                a_off;
   uint32_t                b_off;
   uint32_t                width;
   uint32_t                nelems;
   uint32_t                nwords;
   uint8_t                 elem_size;
   uint8_t                 mem_released;   // Kernel copy released (MEM1)
   bool                    in_defer_in;    // In defer_in_q (SV blocking deposit)
   bool                    is_ccone_dis;   // Read by a disable_in_engine C-cone
   bool                    is_comb_rep_read; // Read by a comb R-cone
   uint64_t                last_out_a;
   uint64_t                last_out_b;
   rt_watch_t             *ext_write_watch;
   rt_watch_t             *watch;
   struct _rt_island_sig  *next_owner;
   struct _rt_island_sig **direct_targets;
   rt_island_direct_slice_t *direct_slices; // parallel to direct_targets if any slice
   struct _rt_island_sig  *direct_src;
   rt_island_direct_in_t  *direct_srcs;     // non-NULL when n_direct_srcs > 1
   uint32_t                n_direct_targets;
   uint32_t                n_direct_srcs;
   uint32_t                n_direct_aliases;
   rt_island_alias_t      *direct_aliases;
   uint64_t               *last_out_words;
   uint64_t                gen_key_hash;
   uint64_t                mix_memo;   // Packed source word last unpacked
                                       // into this direct target, or the
                                       // source bytes last packed (<= 8)
   uint8_t                *mix_shadow; // Source bytes last packed (> 8)
   uint32_t               *comb_reads; // Inputs of its combinational
   uint32_t                n_comb_reads; // process (rt_island_add_comb_read)
   bool                    comb_known;
} rt_island_sig_t;

#define RT_VHDL_FF_GENERIC      0
#define RT_VHDL_FF_TWO_STATE_1W 1
#define RT_VHDL_FF_STD_LOGIC9   2

typedef struct _rt_island_domain {
   // Fields used on every clock edge first
   struct _rt_island        *isl;
   uint32_t                  clk_sig_idx;
   uint32_t                  clk_bit;         // MSB-first bit index in clk_sig
   int32_t                   rst_sig_idx;
   uint32_t                  rst_bit;         // MSB-first bit index in rst_sig
   bool                      clk_posedge;
   bool                      rst_posedge;
   uint8_t                   edge_flags;
   uint8_t                   prev_clk;
   uint8_t                   prev_rst;
   bool                      in_sample_q;
   bool                      in_commit_q;
   bool                      vhdl_rst_skip;
   bool                      needs_presync;
   bool                      reset_clk_edge;
   bool                      reset_rst_edge;
   bool                      spec_held_w;   // Writes a held signal
   jit_handle_t              ff_handle;
   void                     *ff_func;
   jit_fast_entry_fn_t       ff_fn;
   uint64_t                  ff_dirty_mask;
   rt_island_ff_desc_t      *ff_runs;      // SV: ff_descs with runs merged
   uint32_t                  n_ff_runs;
   uint32_t                  dom_idx;
   rt_super_domain_t        *super_dom;
   struct _rt_island_domain *ff_batch_next;
   uint32_t                 *write_sigs;
   rt_island_ff_desc_t      *ff_descs;
   uint32_t                 *glitch_resets;   // Unobserved NBA log offsets
   uint32_t                  n_glitch_resets;
   uint32_t                 *arm_words;       // RT_ISIG_ARM_EVT words
   uint32_t                  n_arm_words;
   uint32_t                  n_write_sigs;
   uint32_t                  cap_write_sigs;
   rt_watch_t               *clk_watch;
   rt_watch_t               *rst_watch;
   uint32_t                  report_hit_off;
   uint32_t                  n_report_hit_words;
   rt_island_report_t       *reports;
   uint32_t                  n_reports;
   bool                      in_report_hit_q;
   bool                      has_report_hit;
   uint8_t                   vhdl_ff_kind;
} rt_island_domain_t;

// assign dst = src copying one whole island signal into another
// (rt_island_set_copy); EXCLUSIVE: no other process of the island reads
// or writes either signal
typedef struct {
   uint32_t dst;
   uint32_t src;
   bool     exclusive;
} rt_island_copy_t;

typedef struct {
   uint32_t     dom_idx;
   uint32_t     mask_off;
   uint64_t     init_mask;
   uint64_t     strong_mask;
   uint32_t     nstates;
   psl_node_t   src;
   ident_t      label;
   ident_t      sym_name;
   char        *msg;
   uint32_t     msg_len;
   bool         is_assume;
   bool         is_cover;
   bool         is_never;
   ident_t      cov_qual_name;
   uint32_t     cov_tag;
   int32_t     *cov_counters;
   bool         covered;
   bool         failed;
   bool         sig_searched;
   rt_signal_t *sig;
   // NVC_CHECKER_VERIFY=1 lockstep state
   uint64_t     verify_time;
   int          verify_iter;
   bool         verify_e_seen;
   bool         verify_k_seen;
   bool         verify_in_active;
   bool         verify_k_aborted;
   uint64_t     verify_e_mask;
   uint64_t     verify_k_mask;
   bool         verify_e_strong;
   bool         verify_k_strong;
   uint32_t     verify_e_fails;
   uint32_t     verify_k_fails;
   uint32_t     verify_e_covers;
   uint32_t     verify_k_covers;
} rt_island_psl_t;

typedef struct _rt_island_port_mirror {
   struct _rt_island *isl;
   uint32_t      parent_sig_idx;
   uint32_t      elem_off;
   uint32_t      width;
   rt_signal_t  *child_sig;
   bool          is_out;
   bool          active;
   struct _rt_island_port_mirror *next_for_sig;
} rt_island_port_mirror_t;

typedef struct _rt_island {
   // Fields used by every evaluation first, in two cache lines
   struct _rt_island_mgr *mgr;
   rt_super_island_t     *cluster;
   uint8_t               *state;
   void                  *inst_ctx;
   jit_fast_entry_fn_t    eval_fn;
   void                  *eval_func;
   uint64_t               dirty_in_mask;
   uint32_t               topo_pos;
   uint32_t               n_in_sigs;
   rt_island_in_desc_t   *in_descs;
   rt_island_ext_out_desc_t *ext_out_descs;
   rt_island_direct_desc_t *direct_comb_descs;
   rt_island_sig_t       *sigs;
   uint32_t               n_ext_out_descs;
   uint32_t               n_direct_comb_descs;
   uint32_t               n_obs_sigs;
   uint32_t               n_fb_sigs;
   jit_handle_t           eval_handle;
   bool                   dirty;
   bool                   in_dirty_list;
   bool                   in_defer_dirty;
   bool                   has_dirty_inputs;
   bool                   in_cl_dirty_in;
   bool                   act_on;         // Comb function tests change bytes
   bool                   is_vhdl;
   bool                   has_forces;
   bool                   spec_a;         // Running the Mode A variant now
   uint8_t                spec_sv;        // RT_ISLAND_SPEC_SV_* (SV variants)
   bool                   direct_act;     // A direct comb desc has RT_IDIR_ACT
   bool                   direct_guarded; // A direct comb desc is a source guard
   bool                   in_defer_direct;
   rt_model_t            *model;
   rt_scope_t            *root_scope;
   uint32_t               isl_id;
   uint8_t               *next_state;
   uint32_t               state_bytes;
   uint32_t               total_state_bytes;
   uint32_t               sparse_log_off;
   rt_island_sparse_entry_t *sparse_ovf_entries;
   uint32_t               n_sparse_ovf;
   uint32_t               cap_sparse_ovf;
   uint8_t               *sparse_ovf_data;
   uint32_t               sparse_ovf_data_used;
   uint32_t               cap_sparse_ovf_data;
   uint32_t               nsigs;
   rt_island_domain_t    *domains;
   uint32_t               ndomains;
   uint32_t                *in_sigs;
   uint64_t                *dirty_in_words;
   uint32_t                 dirty_in_nwords;
   uint32_t                *out_sigs;
   uint32_t                 n_out_sigs;
   uint32_t                 *ext_out_sigs;
   uint32_t                  n_ext_out_sigs;
   uint32_t                *direct_comb_outs;
   uint32_t                 n_direct_comb_outs;
   uint32_t              *obs_sigs;
   uint32_t               cap_obs_sigs;
   rt_island_force_t     *forces;
   uint32_t               n_forces;
   uint32_t               cap_forces;
   rt_island_hold_t      *holds;          // Values put from VPI
   uint32_t               n_holds;
   uint32_t              *put_changed;    // Signals put on since the last
   uint32_t               n_put_changed;  // evaluation (island_hold_take)
   uint32_t               cap_put_changed;
   uint32_t               put_epoch;      // mgr->eval_epoch of that list
   bool                   hold_probe;     // Holds not applied (island_hold_eval)
   bool                   hold_busy;      // In island_hold_eval
   uint64_t              *scratch;
   uint32_t               scratch_words;
   uint32_t               dirty_gen;
   rt_island_domain_t    *ff_pending_head;
   rt_island_domain_t    *ff_pending_tail;
   struct _rt_island    **comb_deps;
   uint32_t               n_comb_deps;
   uint32_t               mt_wave_tag;
   uint32_t               pending_vhdl_ff;
   uint32_t              *fb_sigs;
   uint8_t               *fb_shadow;
   bool                   mt_fb_changed;
   bool                   mt_defer_direct;
   bool                   initialized;
   bool                   has_reset_late;
   bool                   need_sync_out;
   bool                   mt_eval_on_main;
   bool                   mt_ff_unsafe;
   rt_island_spec_t      *spec;     // Speculative Mode A variant or NULL
   bool                   spec_held;   // Mode A with held signals
   jit_handle_t           reset_eval_handle;
   void                  *reset_eval_ctx;
   bool                   skip_sv_reset;
   bool                   has_direct_pub;   // A RT_ISIG_DIRECT_PUB source
   rt_island_copy_t      *copies;
   uint32_t               n_copies;
   struct _island_clk_group *clk_fanout;   // RT_ISIG_CLK_FANOUT groups
   // Concurrent SVA C-cone state (copy-before-first-touch shadows & checkers)
   uint8_t               *shadow_state;
   uint64_t               shadow_step;
   uint32_t               shadow_bytes;
   rt_island_shadow_copy_t *shadow_copies;
   uint32_t               n_shadow_copies;
   rt_island_ccone_t     *ccones;
   uint32_t               n_ccones;
   bool                   in_dirty_shadow_in_q;
   bool                   in_dis_check_q;
   bool                   has_ccone_dis;          // Any disable_in_engine C-cone
   bool                   has_ccone_dis_expr;     // Any multi-sig/bit dis_eval
   bool                   has_ccone_dis_internal; // Written by comb/FF inside isl
   bool                   has_ext_sampled;        // Any parent-scope $sampled.*
   uint32_t               comb_report_hit_off;
   uint32_t               comb_report_ran_off;
   uint32_t               n_comb_report_hit_words;
   uint32_t               n_comb_reports;
   rt_island_report_t    *comb_reports;
   bool                   in_comb_report_q;
   // Fused VHDL PSL C-cone directives
   rt_island_psl_t       *psls;
   uint32_t               n_psls;
   uint32_t               psl_hdr_off;
   uint32_t               psl_hdr_bytes;
   uint32_t               psl_ptr_off;
   uint32_t               psl_strong_off;
   uint32_t               psl_strong_nwords;
   uint32_t               n_psl_strong;
   jit_handle_t           psl_init_handle;
   // VHDL-only M1 bitmap-driven feedback / ext-output flush state (kept at
   // end of struct so SV hot cache lines stay unchanged).
   uint64_t              *fb_mask;
   uint64_t              *fb_always_mask;
   uint32_t               n_fb_words;
   uint32_t              *ext_out_word_idx;
   uint64_t              *ext_out_mask;
   uint64_t              *ext_out_always_mask;
   uint32_t              *ext_out_map;
   uint32_t               n_ext_out_words;
   bool                   ext_out_always_full;
   bool                   ext_out_force_full;
   bool                   has_ext_write_watch;
   bool                   act_wbits_used;
   rt_island_port_mirror_t *port_mirrors;
   uint32_t               n_port_mirrors;
   uint32_t               cap_port_mirrors;
   bool                   has_active_port_mirrors;
   uint8_t               *vhdl_core_mute; // Non-NULL while a VHDL core region owns it
   uint8_t                vhdl_muted;     // Cached *vhdl_core_mute for hot loops
   uint8_t                vhdl_pre_edge_synced; // Pre-edge inputs loaded on demote
} rt_island_t;

// Flags of rt_island_set_reset_comb
#define RT_ISLAND_RESET_SKIP   (1u << 0)   // Reset function only records
#define RT_ISLAND_RESET_COMB0  (1u << 1)   // Has an always_comb block

// rt_island_t.spec_sv: a SystemVerilog island running a speculative variant
#define RT_ISLAND_SPEC_SV_A    (1u << 0)   // "$a": state must stay all 0/1
#define RT_ISLAND_SPEC_SV_FB   (1u << 1)   // Keep RT_ISIG_SPEC_FB signals
#define RT_ISLAND_SPEC_SV_ON   (1u << 2)   // "$a" or "$ah"

// Speculative Mode A (NVC_ISLAND_SPEC): a VHDL island lowered in Mode B
// can also carry a packed two-state variant of its functions (and a
// SystemVerilog island two-state variants on its four-state layout, which
// complete with 0 like the four-state functions).  The variant
// returns one of these codes instead of computing a value that two-state
// storage cannot hold (the comb function returns 0 and a flip-flop function
// a mask with bit 63 set when it completed).  It writes nothing visible
// before it returns a code: the caller converts the state back with
// rt_island_spec_unpack and runs the Mode B function instead.
typedef enum {
   RT_ISLAND_DEOPT_NONE    = 0,
   RT_ISLAND_DEOPT_LITERAL = 1,   // std_logic literal other than '0'/'1'
   RT_ISLAND_DEOPT_RANGE   = 2,   // failing range check or zero divisor
   RT_ISLAND_DEOPT_CONV    = 3,   // integer conversion out of range
   RT_ISLAND_DEOPT_REPORT  = 4,   // report statement or failing assertion
   RT_ISLAND_DEOPT_STATE   = 5,   // (runtime) state not all '0'/'1'
   RT_ISLAND_DEOPT_INPUT   = 6,   // (runtime) input value not '0'/'1'
   RT_ISLAND_DEOPT_PUT     = 7,   // (runtime) force, deposit or release
   RT_ISLAND_DEOPT_STRESS  = 8,   // (runtime) NVC_ISLAND_SPEC_STRESS
   RT_ISLAND_DEOPT_UNCLEAN = 9,   // load or store of a held signal
   RT_ISLAND_DEOPT_ROW     = 10,  // load or partial store of a held row
   RT_ISLAND_DEOPT_NOVAR   = 11,  // Mode A function could not be lowered
   RT_ISLAND_DEOPT_XSTORE  = 12,  // SV "$a": store of a value not all 0/1
   RT_ISLAND_DEOPT_COUNT
} rt_island_deopt_t;

struct _rt_island_spec {
   jit_handle_t  eval_handle;     // Mode A comb function
   jit_handle_t *ff_handles;      // Mode A flip-flop function per domain
   jit_handle_t  eval_handle_h;   // The same testing held bytes ("$ah")
   jit_handle_t *ff_handles_h;
   bool          checks;          // Running the "$ah" functions
   uint32_t      state_bytes;     // Mode A state size (one half)
   uint32_t      stride;          // RT_ISLAND_STRIDE(state_bytes)
   uint32_t      hdr_bytes;       // Leading bytes copied unchanged
   uint32_t     *a_off;           // Mode A offset per island signal
   uint32_t     *a_flags;         // Mode A RT_ISIG_* flags per signal
   uint32_t     *b_bytes;         // Mode B storage bytes per signal
   uint8_t      *buf;             // NVC_ISLAND_SPEC_FORCE=A: state + next
   bool          force_a;
   uint64_t      calls_a;
   uint64_t      deopts[RT_ISLAND_DEOPT_COUNT];
   // Run-time switching between the variants on the one live state (see
   // "Speculative Mode A at run time" in island.c)
   jit_handle_t  eval_handle_b;   // Mode B comb function
   jit_handle_t *ff_handles_b;    // Mode B flip-flop function per domain
   uint32_t     *b_off;           // Mode B offset per island signal
   uint32_t      stride_b;        // Mode B state half
   bool          pinned;          // Stays Mode B for the rest of the run
   uint8_t       pin_reason;      // rt_island_deopt_t
   uint32_t      n_deopt;         // Deopts so far (back-off)
   uint32_t      n_report;        // Report deopts so far
   uint32_t      check_ival;      // Promotion check interval (ticks)
   uint64_t      next_check;      // Tick of the next promotion check
   uint64_t      tick_promoted;   // Tick of the last promotion
   uint64_t      ticks_a;         // Ticks spent in Mode A
   uint64_t      promotions;
   uint64_t      failed_checks;
   // Clean tracking (RT_ISLAND_SPEC_HELD_OFF)
   uint32_t     *x_off;           // Mode B bytes of a held packed signal
   uint32_t      sparse_log_off;  // Mode A sparse log (0: no sparse RAM)
   uint32_t      sparse_log_off_b;
   uint32_t      total_bytes;     // Mode A state including sparse RAMs
   uint32_t      total_bytes_b;   // Mode B state including sparse RAMs
   uint32_t      n_unclean;       // Unclean read deopts so far (back-off)
   uint32_t      n_held;          // Held signals now (Mode A)
   uint32_t     *held_list;       // Their indices (island_spec_rebuild)
   uint32_t      n_held_list;
   uint32_t      n_held_rows;     // Held rows at the last promotion
   uint64_t      holds;           // Signals held after promotion
   uint64_t      unholds;
   // Cost of promotion (island_spec_try_promote, island_spec_demote)
   uint64_t      unclean_since;   // Tick+1 of the first check with held
                                  // values since the last clean one
   uint32_t      n_quick;         // Successive deopts soon after promotion
   bool          cost_pinned;     // Retried only every ISLAND_SPEC_COST_RETRY
   uint64_t      cost_pins;
   uint64_t      hold_waits;      // Checks that waited before holding
   // SystemVerilog islands: the variants use the four-state layout (see
   // "Speculative variants of SystemVerilog islands" in island.c)
   bool          sv;
   bool          force_sv;        // NVC_ISLAND_SPEC_FORCE=A
   uint32_t     *fb_sigs;         // Offsets of the RT_ISIG_SPEC_FB words
   uint32_t      n_fb_sigs;       // Number of words
   uint8_t      *fb_buf;          // Their values before the call
   uint64_t      sv_checked;      // Switches from "$a" to "$ah"
   uint64_t      sv_unchecked;    // Switches from "$ah" to "$a"
   uint64_t      tick_unchecked;  // Tick of the last switch to "$a"
   uint32_t      sv_ah_ival;      // Ticks in "$ah" before a recheck
   uint32_t      x_hint_sig;      // Where an unknown bit was last found
   uint64_t      x_hint_word;
};

typedef struct _rt_island_mgr rt_island_mgr_t;

typedef struct {
   sva_t     *sva;
   uint64_t   leaves;
   int        disable;
   rt_proc_t *proc;
   bool       engine_owned;
   bool       already_ticked;
} rt_sva_batch_item_t;

rt_island_mgr_t *rt_island_mgr_new(rt_model_t *m);
void rt_island_mgr_free(rt_island_mgr_t *mgr);
void rt_island_reset_all(rt_island_mgr_t *mgr);
void rt_island_attach_vhdl_mute(rt_model_t *m, rt_scope_t *root_scope,
                                uint8_t *flag, rt_scope_t **cutout_scopes,
                                unsigned n_cutouts);
typedef struct {
   rt_signal_t *sig;
   int32_t      bit_off;
   uint8_t      prev_raw;
} rt_vhdl_edge_sig_t;

typedef struct {
   rt_signal_t   *sig;
   uint32_t       offset;
   uint32_t       count;
   const uint8_t *bytes;
} rt_vhdl_pre_in_t;

void rt_island_vhdl_mute(rt_model_t *m, uint8_t *flag, bool mute,
                         const rt_vhdl_edge_sig_t *edge_sigs,
                         unsigned n_edge_sigs,
                         const rt_vhdl_pre_in_t *pre_ins,
                         unsigned n_pre_ins);
void rt_island_vhdl_mute_ex(rt_model_t *m, uint8_t *flag, bool mute,
                            const rt_vhdl_edge_sig_t *edge_sigs,
                            unsigned n_edge_sigs,
                            const rt_vhdl_pre_in_t *pre_ins,
                            unsigned n_pre_ins,
                            rt_signal_t *const *dirty_sigs,
                            unsigned n_dirty_sigs);
void rt_island_mark_vhdl_sig_stale(rt_model_t *m, uint8_t *flag,
                                   rt_signal_t *sig);
bool rt_island_vhdl_sig_is_comb(rt_model_t *m, uint8_t *flag,
                                rt_signal_t *sig);
bool rt_island_put_bytes_exact(rt_model_t *m, rt_signal_t *sig,
                               const uint8_t *bytes, uint32_t offset,
                               uint32_t count);
bool rt_island_put_bytes_silent(rt_model_t *m, rt_signal_t *sig,
                                const uint8_t *bytes, uint32_t offset,
                                uint32_t count);
bool rt_island_put_bytes_exact_silent_kernel(rt_model_t *m, rt_signal_t *sig,
                                             const uint8_t *bytes,
                                             uint32_t offset, uint32_t count);
bool rt_vhdl_island_watch_owned_by_mutes(const rt_watch_t *w,
                                         const uint8_t *src_mute,
                                         const uint8_t *const *dst_mutes,
                                         unsigned n_dsts);
bool rt_island_eval_sv_reset(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                             tlab_t *tlab, bool first_pass, bool *progress);
void rt_island_mark_sv_reset_edges(rt_island_mgr_t *mgr);
bool rt_island_has_dirty(const rt_island_mgr_t *mgr);
bool rt_island_has_sv_dirty(const rt_island_mgr_t *mgr);
bool rt_island_sv_dirty_has_procs(const rt_island_mgr_t *mgr);
bool rt_island_has_vhdl_pending(const rt_island_mgr_t *mgr);
bool rt_island_eval_dirty(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                          tlab_t *tlab);
bool rt_island_eval_sv_dirty(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                             tlab_t *tlab);
bool rt_island_has_ff_sample(const rt_island_mgr_t *mgr);
bool rt_island_eval_ff(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                       tlab_t *tlab);
bool rt_island_has_report_hits(const rt_island_mgr_t *mgr);
void rt_island_flush_reports(rt_model_t *m, rt_island_mgr_t *mgr);
bool rt_island_has_ff_commits(const rt_island_mgr_t *mgr);
void rt_island_commit_ff(rt_model_t *m, rt_island_mgr_t *mgr, tlab_t *tlab);
bool rt_island_has_pending_ccones(const rt_island_mgr_t *mgr);
bool rt_island_eval_ccones(jit_t *jit, rt_model_t *m, rt_island_mgr_t *mgr,
                           tlab_t *tlab);
void rt_island_end_of_step(rt_model_t *m, rt_island_mgr_t *mgr);
bool rt_island_verify_ccone_pre_clear(rt_island_mgr_t *mgr, const sva_t *sva);
uint32_t rt_island_eval_sva_batch(jit_t *jit, rt_model_t *m,
                                  rt_island_mgr_t **mgr_p,
                                  rt_sva_batch_item_t *items, uint32_t count,
                                  tlab_t *tlab);

bool rt_island_read_sig(rt_island_mgr_t *mgr, rt_signal_t *sig,
                        uint64_t *a_out, uint64_t *b_out,
                        uint32_t *width_out, bool *two_state_out);
void rt_island_sync_to_signal(rt_model_t *m, rt_signal_t *sig);
void rt_island_sync_if_unobserved(rt_model_t *m, rt_signal_t *sig);
void rt_island_sync_slice_to_signal(rt_model_t *m, rt_signal_t *sig,
                                    uint32_t offset, uint32_t count);
void rt_island_on_observer_attached(rt_model_t *m, rt_signal_t *sig);
void rt_island_on_watch_observer_attached(rt_model_t *m, rt_signal_t *sig,
                                          const rt_watch_t *w);
void rt_island_on_hier_bound(rt_model_t *m, rt_signal_t *sig);
bool rt_island_is_input_watch(const rt_watch_t *w);
const uint8_t *rt_island_watch_owner_mute(const rt_watch_t *w);
void rt_island_input_watch_inline(rt_model_t *m, void *user, bool defer_comb);
bool rt_island_edge_watch_hit(rt_model_t *m, rt_watch_t *w);
void rt_island_edge_watch_fire(rt_model_t *m, rt_watch_t *w, bool edge);
void rt_island_promote_deferred(rt_island_mgr_t *mgr);
void rt_island_on_ext_deposit(rt_model_t *m, rt_signal_t *sig);

bool rt_island_vpi_put(rt_model_t *m, rt_signal_t *sig,
                       const uint64_t *a_val, const uint64_t *b_val,
                       uint32_t width, bool is_force);
void rt_island_vpi_release(rt_model_t *m, rt_signal_t *sig);
bool rt_island_put_bytes(rt_model_t *m, rt_signal_t *sig,
                         const uint8_t *bytes, uint32_t offset, uint32_t count,
                         bool is_force);
bool rt_island_put_packed(rt_model_t *m, rt_signal_t *sig,
                          uint32_t msb_off, uint32_t count,
                          uint64_t a_val, uint64_t b_val, uint32_t src_flags,
                          bool is_force);
bool rt_island_vpi_release_slice(rt_model_t *m, rt_signal_t *sig,
                                 uint32_t offset, uint32_t count);
bool rt_island_release_slice(rt_model_t *m, rt_signal_t *sig,
                             uint32_t offset, uint32_t count, bool immediate);
void rt_island_report_forces(rt_island_mgr_t *mgr, rt_signal_t *sig,
                             uint32_t offset, uint32_t count,
                             void (*fn)(uint32_t, uint32_t, void *),
                             void *arg);
bool rt_island_is_forced(rt_island_mgr_t *mgr, rt_signal_t *sig,
                         uint32_t offset, uint32_t count);

void *rt_island_begin(rt_model_t *m, rt_island_mgr_t **mgr_p,
                      jit_handle_t eval_handle, void *inst_ctx,
                      uint32_t state_bytes, uint32_t nsigs,
                      uint32_t ndomains);
void rt_island_set_reset_comb(void *handle, jit_handle_t reset_handle,
                              void *reset_ctx, uint32_t flags);
void rt_island_set_sparse(void *handle, uint32_t sparse_log_off,
                          uint32_t total_state_bytes);
void rt_island_sparse_write(void *isl_ptr, uint32_t sig_idx,
                            uint32_t byte_off, uint32_t len,
                            const uint8_t *data);
void rt_island_bind_sig(void *handle, uint32_t idx, sig_shared_t *ss,
                        int32_t sig_offset, uint32_t a_off, uint32_t b_off,
                        uint32_t width, uint32_t nelems, uint32_t flags);
void rt_island_add_port_mirror(void *handle, uint32_t parent_sig_idx,
                               rt_signal_t *child_sig, uint32_t elem_off,
                               uint32_t width, bool is_out);
void rt_island_set_gen_key(void *handle, uint32_t idx, uint64_t key_hash);
void rt_island_set_copy(void *handle, uint32_t dst_idx, uint32_t src_idx,
                        bool exclusive);
void rt_island_attach_sig(void *handle, uint32_t idx, sig_shared_t *ss,
                          int32_t sig_offset);
void rt_island_apply_forces(void *handle);
void rt_island_add_domain(void *handle, uint32_t dom_idx,
                          jit_handle_t ff_handle, void *inst_ctx,
                          uint32_t clk_sig_idx, int32_t rst_sig_idx,
                          uint32_t edge_flags, uint32_t n_write_sigs);
void rt_island_set_domain_bits(void *handle, uint32_t dom_idx,
                               uint32_t clk_bit, uint32_t rst_bit);
void rt_island_add_domain_write(void *handle, uint32_t dom_idx,
                                uint32_t sig_idx);
void rt_island_set_domain_reports(void *handle, uint32_t dom_idx,
                                  uint32_t hit_off, uint32_t n_words,
                                  uint32_t n_reports);
void rt_island_add_domain_report(void *handle, uint32_t dom_idx,
                                 uint32_t rep_idx, uint32_t proc_id,
                                 uint32_t n_reads);
void rt_island_add_domain_report_read(void *handle, uint32_t dom_idx,
                                      uint32_t rep_idx, uint32_t sig_idx);
void rt_island_set_comb_reports(void *handle, uint32_t hit_off,
                                uint32_t ran_off, uint32_t n_words,
                                uint32_t n_reports);
void rt_island_add_comb_report(void *handle, uint32_t rep_idx,
                               uint32_t proc_id, uint32_t n_reads,
                               uint32_t guard_off);
void rt_island_add_comb_read(void *handle, uint32_t sig_idx,
                             uint32_t read_idx);
void rt_island_add_comb_report_read(void *handle, uint32_t rep_idx,
                                    uint32_t sig_idx);
void rt_island_set_ccones(void *handle, uint32_t shadow_bytes,
                          uint32_t n_shadow_copies, uint32_t n_ccones);
void rt_island_add_shadow_copy(void *handle, uint32_t copy_idx,
                               uint32_t sig_idx, uint32_t dst_a,
                               uint32_t dst_b, sig_shared_t *sampled_ss,
                               int32_t sampled_off);
void rt_island_add_ccone(void *handle, uint32_t cc_idx, uint32_t proc_id,
                         uint32_t clk_sig_idx, uint32_t flags,
                         jit_handle_t eval_handle, void *inst_ctx,
                         jit_handle_t hist_init_handle, uint32_t hist_bytes,
                         int32_t dis_sig_idx);
void rt_island_set_ccone_disable_flag(void *handle, uint32_t cc_idx,
                                      sig_shared_t *flag_ss, int32_t flag_off);
void rt_island_set_ccone_dis_eval(void *handle, uint32_t cc_idx,
                                  jit_handle_t dis_eval_handle);
void rt_island_add_ccone_dis_sig(void *handle, uint32_t cc_idx,
                                 uint32_t sig_idx);
void rt_island_finish(void *handle);
bool rt_island_is_vhdl(const void *handle);
void rt_island_set_variant_a(void *handle, jit_handle_t eval_handle,
                             jit_handle_t eval_handle_h,
                             uint32_t state_bytes, uint32_t hdr_bytes,
                             uint32_t sparse_log_off, uint32_t total_bytes);
void rt_island_bind_sig_a(void *handle, uint32_t idx, uint32_t a_off,
                          uint32_t a_flags, uint32_t b_bytes, uint32_t x_off);
void rt_island_add_domain_a(void *handle, uint32_t dom_idx,
                            jit_handle_t ff_handle, jit_handle_t ff_handle_h);
bool rt_island_spec_pack(const rt_island_t *isl, const uint8_t *b_state,
                         uint8_t *a_state);
void rt_island_spec_unpack(const rt_island_t *isl, const uint8_t *a_state,
                           uint8_t *b_state);

// Runtime hooks provided by model.c
void rt_island_deposit_packed(rt_model_t *m, rt_signal_t *s, uint32_t msb_off,
                              uint32_t count, uint64_t a_val, uint64_t b_val,
                              uint32_t src_flags);
void rt_island_deposit_unowned_packed(rt_model_t *m, rt_signal_t *s,
                                      uint32_t msb_off, uint32_t count,
                                      uint64_t a_val, uint64_t b_val,
                                      uint32_t src_flags);
void rt_island_force_unowned_packed(rt_model_t *m, rt_signal_t *s,
                                    uint32_t msb_off, uint32_t count,
                                    uint64_t a_val, uint64_t b_val,
                                    uint32_t src_flags);
void rt_island_force_unowned_bytes(rt_model_t *m, rt_signal_t *s,
                                   const void *values, int offset,
                                   size_t count);
bool rt_island_set_t0_filter(rt_model_t *m, bool enable);
void rt_island_request_delta(rt_model_t *m);
jit_t *rt_island_model_jit(rt_model_t *m);
rt_island_mgr_t *rt_island_model_mgr(rt_model_t *m);
rt_scope_t *rt_island_model_active_scope(rt_model_t *m);

// Kernel copies of unobserved island memories (see island_mem_release_pass)
size_t rt_island_mem_release_min(void);
void rt_island_mem_unrelease(rt_model_t *m, rt_signal_t *sig);

// Engine ownership of report / checker kernel processes and NVC_CHECKER_VERIFY=1
bool rt_checker_verify_enabled(rt_model_t *m);
bool rt_engine_can_claim(rt_model_t *m);
void rt_engine_claim_proc(rt_model_t *m, void *scope_ctx, uint32_t proc_id);
void rt_engine_mark_comb_report(rt_model_t *m, void *scope_ctx,
                                uint32_t proc_id);
void rt_engine_claim_dead_proc(rt_model_t *m, void *scope_ctx, uint32_t proc_id);
rt_proc_t *rt_engine_get_proc(rt_model_t *m, void *scope_ctx, uint32_t proc_id);
uint32_t rt_engine_get_procs(rt_model_t *m, void *scope_ctx, uint32_t proc_id,
                             rt_proc_t **out, uint32_t cap);
void rt_engine_run_report_proc(rt_model_t *m, rt_proc_t *proc);
void rt_checker_verify_engine_hit(rt_model_t *m, void *scope_ctx,
                                  uint32_t proc_id, bool hit);
void rt_checker_verify_kernel_hit(rt_model_t *m, void *scope_ctx,
                                  uint32_t proc_id);
void rt_checker_verify_step_end(rt_model_t *m);
void rt_model_push_sva_batch(rt_model_t *m, sva_t *sva, uint64_t leaves,
                             int disable, rt_proc_t *proc, bool engine_owned);
void rt_model_push_sva_wake(rt_model_t *m, sva_t *sva, rt_proc_t *proc);
void rt_checker_verify_ccone_engine(rt_model_t *m, const sva_t *sva,
                                    rt_proc_t *proc, uint64_t leaves,
                                    uint64_t unk, int disable, uint8_t armed,
                                    bool fast_quiet, bool post_kernel_dis);

// VHDL PSL C-cone runtime hooks
void rt_island_set_psl(void *handle, uint32_t n_psls, uint32_t hdr_off,
                       uint32_t hdr_bytes, uint32_t ptr_off,
                       uint32_t strong_off, uint32_t strong_nwords,
                       jit_handle_t init_handle);
void rt_island_add_psl(void *handle, uint32_t psl_idx, uint32_t dom_idx,
                       uint32_t mask_off, uint64_t init_mask,
                       uint64_t strong_mask, uint32_t nstates,
                       tree_t stmt, ident_t sym_name);
void rt_island_set_psl_cov(void *handle, uint32_t psl_idx,
                           ident_t qual_name, uint32_t tag);
void rt_island_psl_fail(void *isl_ptr, uint32_t psl_idx, object_t *where,
                        const uint8_t *msg, int32_t msg_len);
void rt_island_psl_cover(void *isl_ptr, uint32_t psl_idx,
                         const uint8_t *msg, int32_t msg_len);
void rt_island_psl_pass(void *isl_ptr, uint32_t psl_idx);
bool rt_island_has_psl_strong(const rt_island_mgr_t *mgr);
void rt_island_check_psl_liveness(rt_model_t *m, rt_island_mgr_t *mgr);
void rt_island_psl_scan_status(rt_model_t *m, rt_island_mgr_t *mgr,
                               bool *has_cover, bool *has_assert,
                               bool *all_covered, bool *all_asserts_covered,
                               bool *any_failed, bool clear);
void rt_island_verify_psl_kernel(rt_model_t *m, rt_island_mgr_t *mgr,
                                 ident_t sym_name, uint64_t k_mask,
                                 bool k_strong, uint32_t k_fails,
                                 uint32_t k_covers, bool k_aborted);
uint32_t rt_island_verify_psl_cov_count(rt_island_mgr_t *mgr, ident_t sym_name);
void rt_island_verify_psl_step_end(rt_island_mgr_t *mgr, bool force_stop);
void rt_model_psl_set_signal(rt_model_t *m, rt_scope_t *scope, ident_t label,
                             bool *searched, rt_signal_t **sig_out, bool value);
void rt_model_psl_diag_fail(rt_model_t *m, rt_scope_t *scope,
                            const uint8_t *msg, int32_t msg_len,
                            object_t *where, ident_t label);
void rt_model_psl_diag_report(rt_model_t *m, rt_scope_t *scope,
                              const uint8_t *msg, int32_t msg_len,
                              object_t *where);

#endif  // _RT_ISLAND_H
