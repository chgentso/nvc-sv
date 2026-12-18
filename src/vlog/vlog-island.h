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

#ifndef _VLOG_ISLAND_H
#define _VLOG_ISLAND_H

#include "prim.h"
#include "vlog/vlog-phase.h"

#include <stdbool.h>
#include <stdint.h>

#define NVC_ISLAND_MAX_NODES 8000
#define NVC_ISLAND_MAX_SCC 8
#define NVC_ISLAND_MAX_BIT_SCC 64     // Processes of a bit-level acyclic cycle
#define NVC_ISLAND_MAX_SCC_SNAP_ELEMS 32
#define ISLAND_GUARD_MAX_WORDS 8      // Per signal of a run guard
#define ISLAND_GUARD_MAX_BYTES 1024   // Copies of one run guard

// Non-overlapping 1-based engine proc_id ranges (registered via
// vlog_island_register_engine_proc and claimed via rt_engine_claim_proc).
// IPROC_REPORT processes use [1, isl->nprocs].
#define ENGINE_PROC_CCONE_BASE   0x100000u
#define ENGINE_PROC_HELPER_BASE  0x200000u
#define ENGINE_VERIFY_BEGIN_FLAG 0x80000000u

typedef enum {
   ISIG_INTERNAL = 0,
   ISIG_BOUNDARY_IN,
   ISIG_BOUNDARY_OUT,
   ISIG_BOUNDARY_INOUT,
   ISIG_CLOCK,
   ISIG_RESET,
} island_sig_kind_t;

typedef enum {
   ISIG_EJ_NONE = 0,
   ISIG_EJ_MULTI_DRIVER,
   ISIG_EJ_INOUT_PORT,
   ISIG_EJ_NETTYPE,
   ISIG_EJ_ALIAS,
   ISIG_EJ_FORCE_TARGET,
   ISIG_EJ_HIER_REF,
   ISIG_EJ_DYNAMIC_TYPE,
   ISIG_EJ_REAL_TYPE,
   ISIG_EJ_MIXED_PORT,
   ISIG_EJ_SHARED_EJECTED,
   ISIG_EJ_UNSUPPORTED_TYPE,
   ISIG_EJ_FORCE_HELD,      // Flat: a variable the kernel forces (or holds
                            // with a procedural assign) that only
                            // non-blocking assignments of flip-flop
                            // processes write otherwise
   ISIG_EJ_MAX
} island_sig_eject_reason_t;

typedef struct {
   vlog_node_t               decl;
   vlog_node_t               port;
   ident_t                   name;
   ident_t                   gen_path;
   ident_t                   orig_name;
   uint32_t                  width;
   uint32_t                  nelems;
   bool                      two_state;
   bool                      decl_two_state;   // Declared with a 2-state type
   bool                      is_external;
   island_sig_kind_t         kind;
   island_sig_eject_reason_t eject_reason;
   uint32_t                  a_off;
   uint32_t                  b_off;
   uint32_t                  nwords;
   uint32_t                  touch_off;   // Element write log or zero
   uint32_t                  glitch_off;  // Overwritten NBA log or zero
   bool                      rtl_only;    // Written only by island processes
   bool                      multi_nba;   // May get several NBAs in a step
   bool                      arm_evt;     // Event word before a_off
   bool                      sampled;     // Read by C-cone leaves (needs shadow)
} island_sig_t;

typedef enum {
   IPROC_ASSIGN = 0,
   IPROC_COMB,
   IPROC_FF,
   IPROC_REPORT,
} island_proc_kind_t;

typedef enum {
   IPROC_EJ_NONE = 0,
   IPROC_EJ_INITIAL,
   IPROC_EJ_FINAL,
   IPROC_EJ_DELAY,
   IPROC_EJ_EVENT_OR_WAIT,
   IPROC_EJ_FORK_JOIN,
   IPROC_EJ_FORCE_RELEASE,
   IPROC_EJ_SVA_HELPER,
   IPROC_EJ_SVA_KERNEL,
   IPROC_EJ_REPORT,
   IPROC_EJ_SYSCALL,
   IPROC_EJ_UNSUPPORTED_STMT,
   IPROC_EJ_UNSUPPORTED_EXPR,
   IPROC_EJ_HIER_REF,
   IPROC_EJ_DYNAMIC_OP,
   IPROC_EJ_MULTI_CLOCK,
   IPROC_EJ_NON_RTL_SENSITIVITY,
   IPROC_EJ_MIXED_ASSIGN_IN_FF,
   IPROC_EJ_LATCH,
   IPROC_EJ_GATE_OR_UDP,
   IPROC_EJ_MULTI_DRIVER_TARGET,
   IPROC_EJ_TOO_LARGE,
   IPROC_EJ_MAX
} island_proc_eject_reason_t;

// Bits [lo, hi] of island signal sig (bit lo*width.. across the elements
// of a memory), see island_proc_t wranges and rranges
typedef struct {
   uint32_t sig;
   uint64_t lo;
   uint64_t hi;
} island_bit_range_t;

typedef struct {
   vlog_node_t        stmt;
   vlog_node_t        orig_stmt;
   island_proc_kind_t kind;
   bool               from_gen;
   int                domain_id;
   uint32_t          *reads;
   uint32_t           nreads;
   uint32_t          *writes;
   uint32_t           nwrites;
   uint32_t           node_count;
   int                topo_order;
   int                topo_level;
   int                scc_id;
   bool               in_cycle;
   bool               self_loop;
   // A fused always @(...) block runs only after an event on its event
   // control, as without islands: arm_off is the offset of its state word
   // (0 if the block always runs), arm_snap[k] the a-plane offset of the
   // value of event expression k when the simulation started, with the b
   // plane arm_plane[k] bytes after it, and arm_sig[k] the island signal
   // the expression selects from; arm_init[k] is set when that signal is
   // continuously driven, so it has an event when the simulation starts if
   // it is then driven to a value with a 0 or 1 bit (see fire_init_events)
   uint32_t           arm_off;
   uint32_t           n_arm;
   uint32_t          *arm_snap;
   uint32_t          *arm_plane;
   uint32_t          *arm_sig;
   bool              *arm_init;
   // Bits of signal arm_sig[k] event expression k selects, when it is a
   // constant select of a signal of at most 64 bits which is not the
   // whole signal, else zero
   uint64_t          *arm_mask;
   uint32_t           arm_tmp;   // Scratch planes shared by the island
   // Bits [arm_lo[k], arm_hi[k]] of island signal arm_sig[k] that event
   // expression k selects, numbered as island_bit_range_t (the whole
   // signal unless a constant select); arm_dyn when an expression selects
   // with a non-constant index (the range is then the whole signal).
   // arm_recheck when running the block again without an event can change
   // its outputs: it reads a bit outside its event expressions or calls a
   // function, so an armed block must still test its expressions
   uint64_t          *arm_lo;
   uint64_t          *arm_hi;
   bool               arm_dyn;
   bool               arm_recheck;
   // Only from vlog_island_analyze_flat: the bits of each signal the
   // process writes and reads.  A signal of writes (reads) with no entry
   // here is written (read) as a whole; ranges_whole means every signal
   // is (the process calls a function, for example).
   island_bit_range_t *wranges;
   uint32_t            nwranges;
   island_bit_range_t *rranges;
   uint32_t            nrranges;
   bool                ranges_whole;
   // An always @* block without arm_off runs only after a signal it reads
   // and does not write changed from its value at time zero, and one that
   // reports unique or priority violations (or such an always_comb block)
   // only when one changed since it last ran:
   // guard_off is the offset of its state word (0 if the block always
   // runs, see ISLAND_GUARD_*), guard_snap[k] the a-plane offset of the
   // copy of island signal guard_sig[k] (b plane after it), guard_init[k]
   // as arm_init; guard_star for always @*, which waits for an event at
   // time zero.  The guard of an always_comb block compares the values of
   // the expressions of its implicit sensitivity list (guard_expr[k], with
   // its b plane guard_plane[k] bytes after guard_snap[k]) instead of
   // whole signals; guard_expr is NULL for an always @* block.
   uint32_t           guard_off;
   uint32_t           n_guard;
   uint32_t          *guard_sig;
   uint32_t          *guard_snap;
   uint32_t          *guard_plane;
   vlog_node_t       *guard_expr;
   // Of a block which reports unique or priority violations: the bits of
   // signal guard_sig[k] its expression selects (see arm_mask, and all
   // bits for a whole signal), zero if not known.  An update of a
   // flip-flop process which changes one of them makes the block run
   // after the commit, even when a later update of the time step restores
   // the old value.
   uint64_t          *guard_mask;
   bool              *guard_init;
   bool               guard_star;
   // Reports unique or priority violations and so must not run again
   // without an event, but neither guard_off nor arm_off can tell exactly
   // when it has one: the block is not fused
   bool               no_fuse;
   bool               reports;   // Has unique or priority statements
   // Only of an always_comb block which reports unique or priority
   // violations (rep_comb): the bits it waits on, as without islands.
   // Bits [rep_lo[k], rep_hi[k]] of island signal rep_sig[k], numbered as
   // island_bit_range_t, are one term of its implicit sensitivity list
   // (the signals it writes itself are not).  rep_ok is false when the
   // terms are not all known exactly (a non-constant index, a whole
   // unpacked array): the block has no exact guard.
   bool               rep_comb;
   bool               rep_ok;
   uint32_t           n_rep;
   uint32_t          *rep_sig;
   uint64_t          *rep_lo;
   uint64_t          *rep_hi;
   // Only of IPROC_REPORT: true when a constant-false guard makes every
   // report/assertion action unreachable (predicate is constant 0), and
   // true when the report is combinational (always_comb / always @(*)/@(sig))
   bool               report_dead;
   bool               report_comb;
   // Only from vlog_island_analyze_flat, of IPROC_ASSIGN: a continuous
   // assignment with a constant delay to a whole one-bit net; its cone
   // gives the value and the delay to the runtime (x_svsim_delay), which
   // updates the net when the delay has passed
   bool               delayed;
   // Only from vlog_island_analyze_flat, of IPROC_FF: the signals that its
   // non-blocking assignments with a constant intra-assignment delay
   // write (a subset of writes).  The sample gives each such update and
   // its delay to the runtime (x_svsim_nba_delay), which makes it in the
   // non-blocking region of the time step the delay ends in; these
   // signals have no next values and no other writer
   uint32_t          *dly_writes;
   uint32_t           ndly_writes;
   // Only from vlog_island_analyze_flat, of IPROC_ASSIGN: stmt is an
   // initial block that only sets whole variables to constants
   // (init_block_ok); its cone runs once, at time zero.  Nothing else
   // writes those variables except non-blocking assignments with a delay
   // (dly_writes), which cannot update them at time zero.
   bool               init;
   // Only from vlog_island_analyze_flat, of the continuous assignments of
   // a combinational cycle: the cycle is one of whole processes only, as
   // no bit of a signal it writes depends on itself (a carry chain written
   // as vectors).  Evaluating the processes again while a value they read
   // changes reaches the one fixed point in a bounded number of passes.
   bool               bit_acyclic;
   // Only from vlog_island_analyze_flat, of IPROC_ASSIGN targeting a tri0
   // or tri1 net: the synthesized pullup/pulldown gate absorbed into this
   // continuous assignment (z -> 0 / z -> 1).  Owned by svsim whenever
   // this assignment is lowered as a cone.
   vlog_node_t        elided_pull;
   // Only from vlog_island_analyze_flat, of IPROC_COMB: the combinational
   // block contains one or more delay-free non-blocking assignments, lowered
   // via x_svsim_nba_delay(..., 0) to commit in SVSIM_SLOT_NBA.
   bool               has_nba;
} island_proc_t;

// State word of an island_proc_t run guard
#define ISLAND_GUARD_RUN    0   // Runs on the next evaluation
#define ISLAND_GUARD_CHECK  1   // Runs when a guard signal changed
#define ISLAND_GUARD_ALWAYS 2   // Has run: runs on every evaluation

// State word of a fused always @(...) block (island_proc_t arm_off)
#define ISLAND_ARM_NONE     0   // No snapshot: the block always runs
#define ISLAND_ARM_WAITING  1   // No event yet since time zero
#define ISLAND_ARM_ARMED    2   // Runs when an expression changed since
                                // it last ran
#define ISLAND_ARM_PENDING  3   // An event happened: runs on the next call

typedef struct {
   int       clk_sig;
   uint32_t  clk_bit;            // MSB-first bit index within clk_sig (0 for 1-bit)
   bool      clk_posedge;
   int       rst_sig;
   uint32_t  rst_bit;            // MSB-first bit index within rst_sig (0 for 1-bit)
   bool      rst_posedge;
   uint32_t *ff_procs;
   uint32_t  nff_procs;
   uint32_t *report_procs;
   uint32_t  nreport_procs;
   uint32_t  report_hit_off;     // Byte offset in state/next_state for hit words
   uint32_t  n_report_hit_words; // Number of uint64_t hit words reserved
} island_domain_t;

typedef struct {
   vlog_node_t                stmt;
   island_proc_eject_reason_t reason;
} island_ejected_proc_t;

// A continuous assignment that copies one whole island signal into
// another (assign dst = src, same width and representation, dst has no
// other driver).  EXCLUSIVE: no other process of the island reads either
// signal, so the island need not run when src changes if the runtime
// keeps dst equal to src (rt_island_set_copy).
typedef struct {
   uint32_t dst;
   uint32_t src;
   bool     exclusive;
} island_copy_t;

typedef enum {
   CCONE_HELPER_POSTPONED_SAMPLE = 0,
   CCONE_HELPER_TICK_SYNC,
   CCONE_HELPER_DISABLE_WATCH,
} ccone_helper_kind_t;

typedef enum {
   CCONE_HIST_PAST = 0,
   CCONE_HIST_ROSE,
   CCONE_HIST_FELL,
   CCONE_HIST_STABLE,
   CCONE_HIST_CHANGED,
} ccone_hist_kind_t;

typedef struct {
   vlog_node_t       call;   // V_SYS_FCALL ($past/$rose/$fell/$stable/$changed)
   vlog_node_t       arg;    // vlog_param(call, 0)
   vlog_node_t       gate;   // Optional gating expr for $past(..., gate), or NULL
   ccone_hist_kind_t kind;
   uint8_t           depth;  // History ticks (1..64)
   uint32_t          width;  // Bit width of arg (0 if determined at lowering)
} island_ccone_hist_t;

typedef struct _island_ccone {
   vlog_node_t          stmt;               // V_ALWAYS assertion process
   vlog_node_t          orig_stmt;          // Pre-generate stmt (or same as stmt)
   vlog_node_t          assert_stmt;        // V_ASSERT / V_ASSUME / V_COVER
   uint32_t             proc_idx;           // Index in module's proc list
   uint32_t             proc_id;            // Engine proc_id (ENGINE_PROC_CCONE_BASE + ...)
   vlog_node_t          clock_decl;         // Clock net/var declaration
   int32_t              clk_sig;            // Local index in isl->sigs[], or -1
   bool                 clk_posedge;        // true=posedge, false=negedge
   vlog_node_t         *leaves;             // [nleaves] leaf exprs in vlog_sva_tree order
   uint32_t             nleaves;
   vlog_node_t         *read_decls;         // [nread_decls] module decls needing shadows
   vlog_node_t         *sampled_var_decls;  // [nread_decls] matching $sampled.* decls
   int32_t             *read_sigs;          // [nread_decls] local index in isl->sigs[], or -1
   uint32_t             nread_decls;
   bool                 has_disable;
   bool                 disable_in_engine;  // Pure non-reconvergent comb predicate
   vlog_node_t          disable_expr;       // Stripped of trailing || $disableN
   vlog_node_t          disable_flag_decl;  // $disableN decl, or NULL
   vlog_node_t         *disable_decls;      // [ndisable_decls] module decls read by disable_expr
   int32_t             *disable_sigs;       // [ndisable_decls] local index in isl->sigs[], or -1
   uint32_t             ndisable_decls;
   island_ccone_hist_t *hists;              // [nhists] sampled-value history slots
   uint32_t             nhists;
   bool                 has_history;        // nhists > 0
   bool                 is_cover;           // V_COVER
   bool                 is_assume;          // V_ASSUME
   bool                 has_pass_action;    // Has non-empty pass action block
   vlog_node_t          tick_sync_stmt;     // Associated $tick_sync* V_ALWAYS, or NULL
   vlog_node_t          disable_watch_stmt; // Associated $disable_watch* V_ALWAYS, or NULL
   int32_t              island_idx;         // Owning island index in plan->islands[], or -1
} island_ccone_t;

typedef struct {
   vlog_node_t         stmt;         // V_ALWAYS ($postponed_a* / $tick_sync* / $disable_watch*)
   vlog_node_t         orig_stmt;
   ccone_helper_kind_t kind;
   uint32_t            proc_id;      // ENGINE_PROC_HELPER_BASE + ... (0 if not replaceable)
   vlog_node_t         target_decl;  // $sampled.x / $tickN / $disableN
   vlog_node_t         source_decl;  // x / clk / NULL
   bool                replaceable;  // True iff safe to claim & disable in engine
   bool                dead_orphan;  // True iff zero live consumers in module
} island_ccone_helper_t;

typedef struct {
   uint32_t out_sig;      // Local signal index in isl->sigs[] (P net)
   uint8_t  nin;          // Number of reaching 1-bit D0 inputs (2..6)
   uint8_t  ndepths;      // Number of distinct depth ranks (2..6)
   uint32_t in_sig[6];    // Local signal indices in isl->sigs[]
   uint8_t  in_rank[6];   // Sorted depth rank (0..ndepths-1) per input
} island_replay_t;

typedef struct {
   uint32_t ff_proc;      // Local process index in isl->procs[] (IPROC_FF)
   uint32_t read_sig;     // Local signal index in isl->sigs[]
   uint8_t  mode;         // 0 = pre-step old value, 1 = depth-c replay
   uint8_t  nin;          // For mode 1: number of 1-bit D0 inputs (1..6)
   uint8_t  le_mask;      // For mode 1: bit i set iff depth(in_sig[i]) <= c_depth
   uint32_t in_sig[6];    // For mode 1: local signal indices of D0 inputs
} island_ff_staged_t;

typedef struct _vlog_island {
   ident_t          mod_name;
   ident_t          body_name;
   uint32_t         island_id;
   island_sig_t    *sigs;
   uint32_t         nsigs;
   island_proc_t   *procs;
   uint32_t         nprocs;
   island_domain_t *domains;
   uint32_t         ndomains;
   uint32_t        *topo_order;
   uint32_t         ntopo;
   uint32_t         comb_levels;
   uint32_t         comb_sccs;
   uint32_t         n_assign;
   uint32_t         n_comb;
   uint32_t         n_ff;
   uint32_t         n_report;
   uint32_t         n_report_dead;
   uint32_t         n_comb_report;
   uint32_t         comb_report_hit_off;
   uint32_t         comb_report_ran_off;
   uint32_t         n_comb_report_hit_words;
   uint32_t         n_internal_sigs;
   uint32_t         n_boundary_in;
   uint32_t         n_boundary_out;
   uint32_t         n_boundary_inout;
   uint32_t         n_clock_sigs;
   uint32_t         n_reset_sigs;
   uint32_t         header_bytes;
   uint32_t         state_bytes;
   uint32_t         total_nodes;
   island_copy_t         *copies;
   uint32_t               ncopies;
   const hash_t          *gen_orig_map;
   island_ccone_t        *ccones;
   uint32_t               nccones;
   island_ccone_helper_t *ccone_helpers;
   uint32_t               nccone_helpers;
   vlog_node_t           *sampled_decls;
   uint32_t               nsampled_decls;
   island_replay_t       *replays;
   uint32_t               nreplays;
   island_ff_staged_t    *ff_staged;
   uint32_t               nff_staged;
} vlog_island_t;

typedef struct {
   ident_t                mod_name;
   ident_t                body_name;
   vlog_island_t        **islands;
   uint32_t               nislands;
   island_ejected_proc_t *ejected_procs;
   uint32_t               nejected_procs;
   uint32_t               proc_eject_counts[IPROC_EJ_MAX];
   uint32_t               sig_eject_counts[ISIG_EJ_MAX];
   uint32_t               n_total_procs;
   uint32_t               n_fused_procs;
   uint32_t               n_report_procs;
   uint32_t               n_ejected_sigs;
   bool                   has_mixed_ports;
   // Only from vlog_island_analyze_flat: the generate constructs of the
   // body that were expanded into processes (from_gen) and generate-local
   // signals, and the other statements of their scopes (instances,
   // initial blocks and the like) with the expansion's substitutions
   vlog_node_t           *expanded_gens;
   uint32_t               nexpanded_gens;
   vlog_node_t           *gen_ext_stmts;
   uint32_t               ngen_ext_stmts;
   hash_t                *gen_orig_map;
   island_ccone_t        *ccones;
   uint32_t               nccones;
   island_ccone_helper_t *ccone_helpers;
   uint32_t               nccone_helpers;
   vlog_node_t           *sampled_decls;
   uint32_t               nsampled_decls;
} vlog_island_plan_t;

void vlog_island_set_find_mod(vlog_find_mod_fn_t fn, void *ctx);

// The body whose instance lists the module finder is asked about, for a
// finder which depends on the path of its instances
void vlog_island_set_find_body(vlog_node_t body);
vlog_node_t vlog_island_find_body(void);
void vlog_island_set_d0_mask(vlog_node_t body, uint64_t mask);
uint64_t vlog_island_get_d0_mask(vlog_node_t body);

// The module or interface instance INST of an instance list instantiates,
// or every instance of it when INST is NULL, while the elaborator lowers
// the body that contains it (NULL if not known)
vlog_node_t vlog_island_inst_mod(vlog_node_t list, vlog_node_t inst);
bool vlog_island_body_is_mixed(vlog_node_t body);
vlog_island_plan_t *vlog_island_analyze(vlog_node_t body, bool is_mixed);
vlog_island_plan_t *vlog_island_analyze_flat(vlog_node_t body, bool is_mixed);
vlog_island_plan_t *vlog_island_analyze_ex(vlog_node_t body, bool is_mixed,
                                           bool flat, bool no_assert_report);
vlog_island_plan_t *vlog_island_analyze_gen_ccones(vlog_node_t body);
bool vlog_island_stmt_has_imm_assert(vlog_node_t s);
vlog_node_t vlog_island_event_ctrl(vlog_node_t s);
vlog_node_t vlog_island_orig_node(const vlog_island_t *isl, vlog_node_t v);
void vlog_island_plan_free(vlog_island_plan_t *plan);

// --2state=islands: a process the shared analysis finds eligible is
// lowered with two-state values whichever engine runs it (or none), like the
// island or cone it would have been in; ROOT is the module that owns the
// generate block STMT is in (NULL outside one)
bool vlog_island_kernel_two_state(vlog_node_t stmt, ident_t root);

// --2state=islands: the variables of BODY which only eligible processes
// write, whichever engine runs them; they start at zero rather than x
hset_t *vlog_island_rtl_only_decls(vlog_node_t body, bool is_mixed);

// One of the variables vlog_island_rtl_only_decls found, for the processes
// lowered after it
bool vlog_island_rtl_only_var(vlog_node_t decl);

// Whether an always_comb block writes the variable: its first value has an
// event although the variable starts at zero
bool vlog_island_comb0_var(vlog_node_t decl);
void vlog_island_dump(const vlog_island_plan_t *plan);

const char *vlog_island_sig_eject_str(island_sig_eject_reason_t r);
const char *vlog_island_proc_eject_str(island_proc_eject_reason_t r);

#endif  // _VLOG_ISLAND_H
