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

#ifndef _SVSIM_H
#define _SVSIM_H

// Contract between the SystemVerilog lowering (svsim-lower.c, vlog-lower.c)
// and the svsim runtime (svsim-rt.c) for --sv-engine=fast.
//
// The engine runs the synthesizable part of a SystemVerilog design as
// small compiled functions ("cones") over flat state, instead of one
// function per RTL island.  Results must be identical to
// --rtl-islands=off: reports with time and delta, $finish time and delta,
// waveforms.
//
// Units
//   One module descriptor per module body and parameter set (shared by
//   all instances with that body, as the compiled code is).  It lists the
//   nets, cones and edge groups of the body with local indices.  Each
//   instance registers with the module descriptor, the address of its
//   context record and the kernel signals of its nets (x_svsim_instance).
//
// Flat state
//   Two planes allocated together for scalar nets: A holds value bits, B
//   unknown bits (4-state encoding a/b as in the packed kernel signals:
//   00 = 0, 10 = 1, 01 = z, 11 = x).  B = A + plane_delta.  A scalar net
//   of an instance has one word offset in its instance block; its unknown
//   word sits at the same offset in B.  Narrow nets use one 64-bit word,
//   wide nets nwords consecutive words.  2-state code only touches A.
//   Unpacked memories (nelems > 1, SVSIM_NET_MEM) live outside the scalar
//   block in contiguous PackedMem buffers reached via ctx->mems[mem_slot],
//   omitting B/B' when 2-state and A'/B' when never written by an FF cone.
//
// Scheduling model
//   For SystemVerilog the results must be equivalent to --rtl-islands=off
//   per time step (owner's decision, 2026-11-29): the same value of every
//   signal at the end of each time step, the same report and $display
//   lines with the same text and time, the same visible process
//   activations except that zero-width glitches may disappear, $finish at
//   the same time.  Delta numbers and the order of lines inside a time
//   step where IEEE 1800 leaves it open may differ.
//   - Combinational cones of every kind (ASSIGN, CONNECT, COMB) settle in
//     level order in the slot call that sees a change of one of their
//     inputs: SVSIM_SLOT_UPDATE for changes in the kernel update phase,
//     SVSIM_SLOT_PROCESS for changes made by kernel processes, the NBA
//     slot for commits.  Published outputs are deposited at the end of
//     the slot call, so kernel processes see them in the same time step,
//     before the NBA region (IEEE 1800 4.4.2: it follows an empty active
//     region).
//   - SVSIM_CONE_FF: samples in SVSIM_SLOT_PROCESS of the delta in which
//     its clock edge is visible (next values only), commits in SVSIM_SLOT_NBA,
//     which runs only once no delta cycle is pending.
//   - The reads of an FF cone are complete: every net its sample can
//     depend on (data, enables, synchronous and asynchronous set/reset
//     levels, memory indices and the memory, nets read inside called
//     functions); a net only named in the event control (the clock) need
//     not be listed.  The runtime skips the sample and commit of an FF
//     cone on its edge when none of its reads changed since its last
//     sample (armed skipping; NVC_SVSIM_ARM=0 turns it off), so a missing
//     read is a wrong value.  SVSIM_CF_NO_SKIP keeps a cone running on
//     every edge.
//   - A cone is woken by every store that changes a net it reads, its own
//     stores included (a kernel process with a static sensitivity is
//     woken by its own writes too); a cycle that does not settle stops
//     with the kernel's "limit of N delta cycles reached", one pass of a
//     cycle counting as one delta cycle.  Bodies with a local
//     combinational cycle are not eligible in M1.
//   - svsim asks the kernel for another delta cycle when an input changes
//     in the NBA region or later (rt_svsim_has_dirty) or commits are
//     pending (rt_svsim_has_commits).
//   - Time zero: every ASSIGN/CONNECT cone evaluates at 0+0 after the
//     kernel processes started waiting, so its first value is an event;
//     COMB cones with SVSIM_CF_RESET_RUN (always_comb) run in the reset
//     passes and produce no event; other COMB cones (always @*) first run
//     when an input changes.  Edges count from the values at the end of
//     the reset passes.

// Cones and their order (what the lowering guarantees)
//   - A cone may cover several statements: a chain whose intermediate
//     nets have a single writer, a single reader cone and no observer is
//     merged into one cone (never two COMB statements in chunk L1).  Its reads are the reads of the chain from
//     outside, its writes all nets the chain writes; stmt is the first
//     statement.  A COMB cone requests a delta cycle when any of its
//     writes changes.
//   - The latency-0 cones (ASSIGN, CONNECT) come first, in an order that
//     is topological at bit granularity: a store by cone u never changes
//     a bit that a latency-0 cone v < u of the same instance reads.  A
//     net-level back edge between them (two assignments to different
//     bits of one vector, flagged SVSIM_NET_BITORDER on the net) is a
//     false dependency and needs no re-evaluation of v.
//   - SVSIM_CF_REGION marks the first cone of a region: it and the
//     following latency-0 cones up to the next region head or the first
//     cone of another kind form a connected group that may be evaluated
//     straight through in order, without dirty bits, when any of its
//     inputs changed (dense activity).  Latency-0 cones outside any
//     region have no other latency-0 cone among their readers or writers.
//   - COMB cones follow, then FF cones grouped by edge group, so the
//     members of a group are contiguous.  An FF cone with an asynchronous
//     set or reset is a member of its clock group (edge) and of its
//     async group (async_edge).
//   - Non-blocking assignments of generated FF cones write the next-value
//     planes: the scalar state arena holds A, [B], then FF-written A' and
//     [B'] (ff_words per plane; combinational-only scalar nets have no
//     next-value storage).  For a local FF-written scalar net, A' is
//     next_delta bytes after A; for a port net, the context's trailing
//     slot table holds its A' offset; B' is ff_plane_delta bytes after A'.
//     Outside the window between a sample and its commit A' and B' equal
//     A and B for every net an FF cone writes.  In SVSIM_MODE_COMMIT the
//     cone copies each net it writes from A'/B' when they differ and marks
//     it, except memories: a sample logs each element it writes
//     (x_svsim_touch) and the runtime commits the logged elements after
//     the FF cones.
//   - shadow_words: reserved for hand-built descriptors (unit tests), whose
//     FF functions keep their own next values in svsim_inst_ctx_t.shadow.

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define SVSIM_DESC_MAGIC   0x4d535653u   // "SVSM"
#define SVSIM_ABI_VERSION  19

#define SVSIM_NONE         UINT32_MAX     // Absent index
#define SVSIM_CHUNK_NONE   UINT16_MAX     // Native cone with no JIT chunk

#define SVSIM_SEQUDP_MAX_INPUTS 16

// Next-state / initial value encoding for sequential UDPs
#define SVSIM_SEQ_VAL_0    0   // Logic 0 (a=0, b=0)
#define SVSIM_SEQ_VAL_1    1   // Logic 1 (a=1, b=0)
#define SVSIM_SEQ_VAL_X    3   // Logic x (a=1, b=1)
#define SVSIM_SEQ_VAL_HOLD 4   // '-' (no change)

// High-bit tag ranges for x_svsim_chunk / x_svsim_bind to register C-cone
// evaluator/history/disable closures and kernel $disableN signals without
// adding separate JIT intrinsics.
#define SVSIM_CHUNK_CCONE_EVAL_BASE 0x40000000u
#define SVSIM_CHUNK_CCONE_HIST_BASE 0x50000000u
#define SVSIM_CHUNK_CCONE_DIS_BASE  0x60000000u
#define SVSIM_BIND_CCONE_DIS_BASE   0x40000000u
#define SVSIM_BIND_CCONE_SAMP_BASE  0x50000000u

// Per net flags (svsim_net_desc_t.flags; the runtime keeps a copy per
// global net and adds the run-time bits)
typedef enum {
   SVSIM_NET_PUB       = (1 << 0),   // Kernel signal kept current
   SVSIM_NET_CLOCK     = (1 << 1),   // Edge detection at every store
   SVSIM_NET_MEM       = (1 << 2),   // Unpacked array (nelems > 1)
   SVSIM_NET_PORT      = (1 << 3),   // Storage through a port slot
   SVSIM_NET_INPUT     = (1 << 4),   // Written by the kernel (ingress)
   SVSIM_NET_OUTPUT    = (1 << 5),   // Read by the kernel (egress)
   SVSIM_NET_TWO_STATE = (1 << 6),   // Declared 2-state: B never read
   SVSIM_NET_SIGNED    = (1 << 7),
   SVSIM_NET_GLITCH    = (1 << 8),   // Kernel always @(...) reader: every
                                     // store is an event (T89 log)
   SVSIM_NET_BITORDER  = (1 << 9),   // Net-level back edges between its
                                     // latency-0 writers and readers are
                                     // false (ordered per bit)
   SVSIM_NET_OBSERVER  = (1 << 10),  // No storage: names a kernel net
                                     // (whole actual of child ports) so
                                     // the runtime sees its readers
   SVSIM_NET_OBS_PORT  = (1 << 11),  // Observer of a port of the body
   SVSIM_NET_UNMARKED  = (1 << 12),  // Its combinational writer stores it
                                     // without the mark exit unless the
                                     // context says otherwise: no cone
                                     // reads it and nothing the lowering
                                     // sees observes it
                                     // (svsim_inst_ctx_t.mark_all)
   SVSIM_NET_HIDDEN    = (1 << 13),  // No kernel signal: hidden by the
                                     // access plan (--access) and only
                                     // used by cones
   SVSIM_NET_ZINIT     = (1 << 14),  // Without a kernel signal starts as
                                     // z (a net), not x
   SVSIM_NET_FFW       = (1 << 15),  // Written by an FF cone: has next
                                     // values (A', B')
   SVSIM_NET_STATIC_MASK = 0xffff,

   // Run-time only
   SVSIM_NET_FORCED    = (1 << 16),  // Stores blocked, skipping off
   SVSIM_NET_UNCLEAN   = (1 << 17),  // B plane non-zero
   SVSIM_NET_WATCHED   = (1 << 18),  // Observer attached after time 0
} svsim_net_flags_t;

typedef enum {
   SVSIM_CONE_ASSIGN,    // Continuous assignment (latency 0)
   SVSIM_CONE_CONNECT,   // Port connection expression (latency 0)
   SVSIM_CONE_COMB,      // Combinational process (latency 1)
   SVSIM_CONE_FF,        // Edge-triggered process (sample + commit)
   SVSIM_CONE_LAST = SVSIM_CONE_FF
} svsim_cone_kind_t;

typedef enum {
   SVSIM_CF_FAST      = (1 << 0),   // Has a 2-state variant
   SVSIM_CF_ARM_WAIT  = (1 << 1),   // always @*: waits for a first event
   SVSIM_CF_SELF_READ = (1 << 2),   // Reads its own outputs (latch form)
   SVSIM_CF_NO_SKIP   = (1 << 3),   // FF never skipped (guard list)
   SVSIM_CF_RESET_RUN = (1 << 4),   // Runs in the reset passes at time 0
   SVSIM_CF_REGION    = (1 << 5),   // First cone of a latency-0 region
   SVSIM_CF_COPY      = (1 << 6),   // SVSIM_CONE_ASSIGN of its one read
                                    // net to its one write net, whole and
                                    // of the same width and value set: the
                                    // runtime may copy the words itself
                                    // when the read net changes
   SVSIM_CF_REPORT    = (1 << 7),   // May issue a report or warning: never
                                    // dead (rt svsim_find_dead)
} svsim_cone_flags_t;

typedef enum {
   SVSIM_EDGE_POS = 1,
   SVSIM_EDGE_NEG = 2,
   SVSIM_EDGE_ANY = 3,
} svsim_edge_kind_t;

typedef struct {
   uint32_t name;       // Offset of the declared name in the string table;
                        // a net declared in a generate scope (decl is
                        // SVSIM_NONE) is named after the scope path,
                        // "%BLK[2]%INNER.name" for BLK[2].INNER.name
   uint32_t width;      // Bits per element
   uint32_t nelems;     // 1 for a vector, element count of a memory
   uint32_t nwords;     // 64-bit words per element per plane
   uint32_t offset;     // Word offset in the instance block, memory slot
                        // index (0..nmems-1) for SVSIM_NET_MEM, or scalar
                        // port slot index with SVSIM_NET_PORT
   uint32_t flags;      // svsim_net_flags_t (static part)
   uint32_t decl;       // Index of the declaration in the body, or
                        // SVSIM_NONE for a temporary
   uint32_t nchild;     // Ports of child instances it is the whole actual
                        // of (the runtime looks for their port nets)
} svsim_net_desc_t;

typedef struct {
   uint8_t  kind;       // svsim_cone_kind_t
   uint8_t  flags;      // svsim_cone_flags_t
   uint16_t chunk;      // Chunk function
   uint32_t local;      // Case label inside the chunk function
   uint32_t reads;      // First entry in the list table
   uint32_t nreads;     // Local net indices read (data, enables, indices)
   uint32_t writes;     // First entry in the list table
   uint32_t nwrites;    // Local net indices written
   uint32_t edge;       // SVSIM_CONE_FF: edge group, else SVSIM_NONE
   uint32_t async_edge; // SVSIM_CONE_FF: async set/reset group or
                        // SVSIM_NONE
   uint32_t stmt;       // Index of the process in the body (diagnostics,
                        // report location), SVSIM_NONE for connects
   uint32_t name;       // Name of that process in the string table (the
                        // name of its kernel process), or SVSIM_NONE
   uint32_t sens;       // SVSIM_CONE_COMB of an always @(...) block with
                        // an event expression that selects part of a net,
                        // or of an always_comb block that reports unique
                        // or priority violations (its implicit
                        // sensitivity list; n may be 0): entry of its
                        // event table in the list table, or
                        // SVSIM_NONE.  list[sens] is the number n of
                        // expressions, ORed with SVSIM_SENS_RECHECK, then
                        // n triples (local net, first bit, last bit): bit
                        // 0 is the most significant bit of element 0 (the
                        // numbering of island_bit_range_t)
   uint32_t report_proc_id; // Clocked R-cone (SVSIM_CONE_FF | SVSIM_CF_REPORT
                        // with nwrites == 0): 1-based engine process id for
                        // rt_engine_claim_proc / rt_engine_get_proc, else 0
   uint32_t ndly;       // SVSIM_CONE_FF: the last ndly nets of its writes
                        // are written only by its non-blocking assignments
                        // with an intra-assignment delay
                        // (x_svsim_nba_delay): they have no next values
                        // and the commit leaves them alone
   uint32_t sequdp;     // SVSIM_CONE_FF: index into desc->sequdps[] for a
                        // native sequential UDP, or SVSIM_NONE
} svsim_cone_desc_t;

// The cone may read bits outside its event expressions (or calls a
// function): it runs only when one of them changed, also after its first
// run.  Without it, the runtime tests the expressions only until the cone
// first ran (running it again with unchanged inputs changes nothing)
#define SVSIM_SENS_RECHECK  (UINT32_C(1) << 31)

typedef struct {
   uint32_t net;        // Local net index of the clock or async reset
   uint32_t bit;        // LSB-first bit index within the net (0 for 1-bit)
   uint8_t  edge;       // svsim_edge_kind_t
   uint8_t  async;      // Async set/reset level group
   uint16_t pad;
} svsim_edge_desc_t;

typedef enum {
   SVSIM_CCF_DISABLE_ENGINE = (1 << 0),  // disable iff pure in engine
   SVSIM_CCF_HAS_DISABLE    = (1 << 1),  // has disable iff predicate
   SVSIM_CCF_HAS_PASS       = (1 << 2),  // has non-empty pass/cover action
   SVSIM_CCF_IS_COVER       = (1 << 3),  // cover property
   SVSIM_CCF_HAS_HIST       = (1 << 4),  // has $past/$rose/$fell/$stable/$changed
   SVSIM_CCF_HAS_DIS_FN     = (1 << 5),  // has async disable eval fn
} svsim_ccone_flags_t;

typedef struct {
   uint32_t net;        // Local net index in desc->nets[]
   uint32_t a_off;      // Byte offset of A plane in inst->ccone_shadow
   uint32_t b_off;      // Byte offset of B plane in inst->ccone_shadow
   uint32_t nwords;     // 64-bit words per plane
} svsim_sampled_desc_t;

typedef struct {
   uint32_t proc_id;    // 1-based engine proc_id (ENGINE_PROC_CCONE_BASE + ...)
   uint32_t edge;       // Edge group index in desc->edges[]
   uint32_t flags;      // svsim_ccone_flags_t
   uint32_t nleaves;    // Number of boolean leaves
   uint32_t hist_bytes; // Per-instance history buffer byte size (0 if none)
   uint32_t reads;      // First sampled local net index in list[]
   uint32_t nreads;
   uint32_t dis_nets;   // First disable_expr local net index in list[]
   uint32_t ndis_nets;
   uint32_t dis_bytes;  // Byte size of live_buf for disable_expr
   uint32_t name;       // String table offset (diagnostics)
   uint32_t hist_depth; // Max history depth (0 if history-free)
} svsim_ccone_desc_t;

typedef struct _svsim_seq_row {
   uint64_t cur_reject;    // Bit (4*j + v) set if current input j != v rejects
   uint64_t prev_reject;   // Bit (4*j + v) set if prev input j != v rejects
   uint64_t edge_col_mask; // 0xFULL << (4*j) for the edge column, or 0
   uint8_t  q_allow;       // Bit v (0, 1, 3) set if current state v matches
   uint8_t  next_val;      // SVSIM_SEQ_VAL_{0, 1, X, HOLD}
   uint8_t  pad[6];
} svsim_seq_row_t;

typedef struct {
   uint32_t rows;          // First entry in desc->seq_rows[]
   uint32_t nrows;         // Number of rows in the table
   uint32_t edges;         // First edge group index in desc->list[]
   uint32_t nedges;        // Number of edge groups in desc->list[]
   uint32_t inputs;        // First input local net index in desc->list[]
   uint8_t  ninputs;       // Number of inputs (1..SVSIM_SEQUDP_MAX_INPUTS)
   uint8_t  has_init;      // Non-zero if the UDP has an initial statement
   uint8_t  init_val;      // SVSIM_SEQ_VAL_{0, 1, X}
   uint8_t  has_level_row; // Non-zero if any row has edge_col_mask == 0
} svsim_sequdp_desc_t;

// Header of a module descriptor.  The lowering emits it as constant data
// in the instance init unit: header, then the net, cone, edge, ccone,
// sampled, sequdp, seq_row, list (uint32_t) arrays and the string table,
// each aligned to 8 bytes.
typedef struct {
   uint32_t magic;          // SVSIM_DESC_MAGIC
   uint16_t abi;            // SVSIM_ABI_VERSION
   uint16_t flags;          // Reserved, zero
   uint32_t nnets;
   uint32_t ncones;
   uint32_t nedges;
   uint32_t nlist;          // Entries of the list table
   uint32_t nchunks;
   uint32_t nports;         // Scalar port slots
   uint32_t nmems;          // Packed memory slots (nelems > 1)
   uint32_t block_words;    // Scalar words of one instance block per plane
   uint32_t shadow_words;   // Next-value words per plane (FF shadow)
   uint32_t strtab_bytes;
   uint32_t name;           // Module name in the string table
   uint32_t ff_words;       // FF-written scalar words at 0..ff_words-1
   uint32_t dead_reports;   // First dead report proc_id in list table
   uint32_t ndead_reports;  // Number of dead report proc_ids to claim
   uint32_t nccones;        // Concurrent SVA C-cones
   uint32_t nsampled;       // Sampled nets in inst->ccone_shadow
   uint32_t shadow_bytes;   // Byte size of inst->ccone_shadow
   uint32_t ccone_helpers;  // First replaceable helper proc_id in list table
   uint32_t nccone_helpers; // Number of replaceable helper proc_ids to claim
   uint32_t nsequdps;       // Native sequential UDP descriptors
   uint32_t nseq_rows;      // Packed sequential UDP rows
   uint32_t replay_off;     // 1-based offset in list[] for M3 replay/FF-stage table, or 0
   uint64_t total_bytes;    // Size of the whole descriptor
} svsim_desc_header_t;

// Parsed (validated) view of a descriptor; points into the blob
typedef struct {
   const svsim_desc_header_t  *hdr;
   const svsim_net_desc_t     *nets;
   const svsim_cone_desc_t    *cones;
   const svsim_edge_desc_t    *edges;
   const svsim_ccone_desc_t   *ccones;
   const svsim_sampled_desc_t *sampled;
   const svsim_sequdp_desc_t  *sequdps;
   const svsim_seq_row_t      *seq_rows;
   const uint32_t             *list;
   const char                 *strtab;
} svsim_desc_t;

// Per-instance handle for one unpacked memory (nelems > 1)
typedef struct {
   uint8_t  *base;          // Plane A base pointer (elem 0)
   intptr_t  b_off;         // Bytes from A to B (-1 if 2-state: no B plane)
   intptr_t  next_off;      // Bytes from A/B to A'/B' (0 if no FF writes)
} svsim_mem_slot_t;

// Per instance context record, the first argument of every generated
// function.  The instance init code provides the memory (and the array
// of nports port slot pointers); the runtime fills every field when the
// model is reset, after all instances have registered.  The generated
// code reads the fields at these offsets (layout is part of the ABI).
typedef struct _svsim_inst_ctx {
   uint64_t  *a_base;       // A plane of the instance block
   intptr_t   plane_delta;  // Bytes from an A word to its B word
   uint64_t **slots;        // A word address of each port slot
   uint64_t  *shadow;       // FF next-value words (A, then B)
   uint32_t   net_base;     // Informational: instance index
   uint32_t   mark_all;     // Non-zero once stores of the instance's
                            // SVSIM_NET_UNMARKED nets must mark: a net
                            // may be forced, or a kernel process or VPI
                            // observes such a net (hierarchical name)
   void      *mgr;          // rt_svsim_mgr_t, for the mark exit
   const uint32_t *net_ids; // Global net of each local net (port nets
                            // share the global net of their actual)
   void      *inst;         // Instance context of the generated code
   intptr_t   next_delta;   // Bytes from a local A word to its A' word
   intptr_t   ff_plane_delta; // Bytes from an A' word to its B' word
   intptr_t   dirty_rel;    // Bytes from this context to the first word of
                            // the runtime's dirty bit set of
                            // combinational cones (SVSIM_MODE_RUN)
   intptr_t   run_base;     // SVSIM_MODE_RUN: dirty bit of case label 0
                            // (bit of `local` minus `local`)
   uint64_t   run_end;      // SVSIM_MODE_RUN: case label after the run
   void      *marks;        // Runtime only: mark table of the local nets
   svsim_mem_slot_t *mems;  // Packed memory slots [hdr->nmems]
} svsim_inst_ctx_t;

// A context the runtime allocates for generated code (x_svsim_inst_new)
// is followed by 2 * MAX(nports, 1) intptr_t: [0..nports-1] is the
// distance in bytes from a_base to the A word of each port slot, and
// [nports..2*nports-1] is the distance in bytes from a_base to the A'
// word of each FF-written port slot (SVSIM_NO_PLANE if not FF-written).
#define SVSIM_CTX_SLOT_OFF  sizeof(svsim_inst_ctx_t)

// Mark table entry of a local net of an instance (x_svsim_mark and the
// JIT fast-mark helper): a net without a slow-path flag marks its
// combinational readers (in one word of the dirty bit set, or the words
// of its fanw range) and arms the FF cones fan[ff_lo..ff_hi) without
// looking up its global net.  SVSIM_MARK_WORD_NOFF == 0 is the JIT fast
// path (single word, no FF arming).
typedef enum {
   SVSIM_MARK_WORD_NOFF = 0,  // Readers in word w, mask; ff_lo == ff_hi
   SVSIM_MARK_WORD      = 1,  // Readers in word w, mask; arms fan[ff_lo..ff_hi)
   SVSIM_MARK_WORDS     = 2,  // Readers in fanw[w..mask)
   SVSIM_MARK_EDGE      = 3,  // As svsim_mark for global net w: only clock
                              // edges need the slow path
   SVSIM_MARK_SLOW      = 4,  // svsim_mark on the global net
   SVSIM_MARK_NONE      = 5,  // No combinational reader (may arm FFs)
} svsim_mark_kind_t;

typedef struct {
   uint64_t mask;
   uint32_t w;
   uint32_t kind;
   uint32_t ff_lo;
   uint32_t ff_hi;
} svsim_mtab_t;

_Static_assert(SVSIM_MARK_WORD_NOFF == 0,
               "SVSIM_MARK_WORD_NOFF must be 0 for JIT fast mark check");
_Static_assert(sizeof(svsim_mtab_t) == 24,
               "svsim_mtab_t size must match JIT fast mark helper");
_Static_assert(offsetof(svsim_mtab_t, mask) == 0,
               "svsim_mtab_t.mask offset mismatch");
_Static_assert(offsetof(svsim_mtab_t, w) == 8,
               "svsim_mtab_t.w offset mismatch");
_Static_assert(offsetof(svsim_mtab_t, kind) == 12,
               "svsim_mtab_t.kind offset mismatch");

// Header stored SVSIM_L0_HDR_OFF bytes immediately before mgr->l0.w
// (reached by JIT code as (char *)ctx + ctx->dirty_rel - SVSIM_L0_HDR_OFF)
// so fast marks update l0.w, l0.s and l0.lo without touching the manager
// struct on the heap.
#define SVSIM_L0_HDR_OFF 64

typedef struct {
   uint64_t *s;          // Pointer to l0.s summary bitset
   uint32_t  lo;         // Lowest possibly-dirty word index in l0.w
   uint32_t  mark_slow;  // Non-zero during in_reset || mark_hold
} svsim_l0_hdr_t;

_Static_assert(sizeof(svsim_l0_hdr_t) <= SVSIM_L0_HDR_OFF,
               "svsim_l0_hdr_t exceeds SVSIM_L0_HDR_OFF");
_Static_assert(SVSIM_L0_HDR_OFF % 64 == 0,
               "SVSIM_L0_HDR_OFF must preserve 64-byte alignment of l0.w");

// Mark exit of the generated code: called after a store changed the A or
// B words of local net `local` (for a memory: any element).  The runtime
// wakes the readers, detects clock edges, publishes the net when the
// kernel observes it.  Stores that leave the value unchanged must not
// call it.  A combinational store of an SVSIM_NET_UNMARKED net calls it
// only while the context's `mark_all` is non-zero (a forced value must be
// put back at once, an observer needs the publication).
void x_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local);

// Called by a sample after a non-blocking assignment wrote element `elem`
// of memory `local` into the next-value planes, or with elem < 0 after a
// store that is not to one element (the whole memory is compared at the
// commit).  Elements out of range are ignored.
void x_svsim_touch(svsim_inst_ctx_t *ctx, uint32_t local, int64_t elem);

// Called by a sample when a non-blocking assignment to register `local`,
// which the sample may assign more than once, left a next value that
// differs from the state: the commit marks the register even if its final
// next value equals the state (each update that changes a variable is an
// event)
void x_svsim_glitch(svsim_inst_ctx_t *ctx, uint32_t local);

// Called by the cone of a continuous assignment with a delay to the
// one-bit net `local` (it does not store the net): `bits` is the value of
// the right-hand side (b << 1 | a) and `after` the delay of the update.
// The runtime keeps one pending update per net with the inertial
// cancellation of the kernel driver (a new value replaces a pending one
// with another value, the same value keeps the earlier time) and stores
// and marks the net when its time comes.
void x_svsim_delay(svsim_inst_ctx_t *ctx, uint32_t local, uint8_t bits,
                   int64_t after);

// Called by the sample of a flip-flop cone for a non-blocking assignment
// with an intra-assignment delay to bits of the vector net `local` (one of
// the last ndly writes of the cone): `width` bits starting `pos` bits
// after the most significant bit of the net get `bits` (one byte per bit,
// b << 1 | a, the most significant first) in the non-blocking region of
// the time step `after` later, as a delayed non-blocking assignment of
// the kernel updates its target (transport: every update is made, in the
// order the samples made them)
void x_svsim_nba_delay(svsim_inst_ctx_t *ctx, uint32_t local, int64_t pos,
                       int64_t width, const uint8_t *bits, int64_t after);

// Called by the init code of an instance whose port is connected to a
// concatenation of nets or constant selects of nets: the port is a
// continuous assignment of the parts (SVSIM_LINK_IN, an input port) or to
// them (SVSIM_LINK_OUT).  Returns the context of a link instance with
// net 0 for the port, of WIDTH bits, and nets 1..n for the parts, the
// most significant first; STARTS has bit i set where a part starts in the
// port (bit 0 is the least significant).  The init code binds the nets to
// their kernel signals (x_svsim_bind) and creates no kernel process.
#define SVSIM_LINK_IN  1
#define SVSIM_LINK_OUT 2

void *x_svsim_link(uint32_t dir, uint32_t width, uint64_t starts);
void *x_svsim_link_const(uint32_t dir, uint32_t width, uint64_t starts,
                         uint64_t const_mask, uint64_t const_a,
                         uint64_t const_b);
void *x_svsim_link_xform(uint32_t dir, uint32_t width, uint64_t starts,
                         uint64_t const_mask, uint64_t const_a,
                         uint64_t const_b, uint64_t pd_mask,
                         uint64_t pu_mask, uint64_t xor0_mask,
                         uint64_t xor1_mask);

// Generated chunk functions: "<unit>.$svsim_chunk<N>", MIR parameters
// (instance context, a_base, svsim_inst_ctx_t pointer, local, mode),
// integer result.  One switch over the local cone index; several cones
// of one instance may be evaluated in one call (SVSIM_MODE_RUN).  The
// instance init code registers them with x_svsim_chunk (a closure over
// the instance context).
typedef enum {
   SVSIM_MODE_EXACT  = 0,   // 4-state evaluation of a comb cone
   SVSIM_MODE_FAST   = 1,   // 2-state variant (SVSIM_CF_FAST)
   SVSIM_MODE_SAMPLE = 2,   // FF cone: evaluate into the next values
   SVSIM_MODE_SAMPLE_FAST = 3,
   SVSIM_MODE_COMMIT = 4,   // FF cone: copy the next values that differ
   SVSIM_MODE_RESET  = 5,   // Time-zero evaluation
   SVSIM_MODE_RUN    = 6,   // Combinational cone `local` (exact), then
                            // each following case label up to the
                            // context's run_end whose dirty bit is set,
                            // in order: the bit of label L is
                            // run_base + L in the bit set at
                            // dirty_rel; the function clears it before it
                            // evaluates that cone (the runtime has cleared
                            // the bit of `local`).  The runtime only asks
                            // for runs of cones that cannot wake a cone
                            // at or before themselves.
} svsim_mode_t;

// Result of a generated function.  A deopt code of a 2-state variant
// (SVSIM_CF_FAST) asks the runtime to run the exact variant in the same
// slot.  It may follow stores of the cone: those are the stores the exact
// variant makes first on the same path, with the same values (the inputs
// were all 0/1), and the variant puts back every net the cone may read
// before it writes it, so the exact variant starts from the values the
// cone started with.  Marks, touches and glitch calls made before the
// deopt are made again or are without effect.
typedef enum {
   SVSIM_OK            = 0,
   SVSIM_DEOPT_UNKNOWN = 1,   // An input has unknown bits
   SVSIM_DEOPT_LITERAL = 2,   // Result needs an x/z literal
   SVSIM_DEOPT_RANGE   = 3,   // Out-of-range or unknown index
   SVSIM_DEOPT_DIV0    = 4,   // Division or modulus by zero
   SVSIM_DEOPT_MEMROW  = 5,   // Memory row with unknown bits
   SVSIM_DEOPT_REPORT  = 6,   // A report must be issued (exact path)
   SVSIM_DEOPT_XSTORE  = 7,   // A value to store has unknown bits (x/z
                              // literal, division by zero, select out of
                              // range): computed again by the exact variant
   SVSIM_DEOPT_COUNT,
   SVSIM_REPORT_HIT    = SVSIM_DEOPT_COUNT, // R-cone dry-run predicate hit
   SVSIM_SAMPLE_QUIET  = SVSIM_DEOPT_COUNT + 1,
                              // FF sample (SVSIM_MODE_SAMPLE[_FAST]) of a
                              // cone that writes whole non-memory nets
                              // only: none of them differs from its next
                              // value, so a commit would change nothing
   SVSIM_ERROR         = -1,  // Run-time error, already reported
} svsim_result_t;

// Descriptor building and parsing (svsim-desc.c)
typedef struct _svsim_desc_builder svsim_desc_builder_t;

svsim_desc_builder_t *svsim_desc_builder_new(const char *module);
void svsim_desc_builder_free(svsim_desc_builder_t *b);
uint32_t svsim_desc_add_string(svsim_desc_builder_t *b, const char *str);
uint32_t svsim_desc_add_net(svsim_desc_builder_t *b, const char *name,
                            uint32_t width, uint32_t nelems, uint32_t flags,
                            uint32_t decl);
uint32_t svsim_desc_add_port_net(svsim_desc_builder_t *b, const char *name,
                                 uint32_t width, uint32_t nelems,
                                 uint32_t flags, uint32_t decl);
uint32_t svsim_desc_add_edge(svsim_desc_builder_t *b, uint32_t net,
                             svsim_edge_kind_t edge, bool async);
uint32_t svsim_desc_add_edge_bit(svsim_desc_builder_t *b, uint32_t net,
                                 uint32_t bit, svsim_edge_kind_t edge,
                                 bool async);
uint32_t svsim_desc_add_cone(svsim_desc_builder_t *b, svsim_cone_kind_t kind,
                             uint32_t flags, uint32_t chunk, uint32_t local,
                             const uint32_t *reads, uint32_t nreads,
                             const uint32_t *writes, uint32_t nwrites,
                             uint32_t edge, uint32_t stmt);
void svsim_desc_set_async_edge(svsim_desc_builder_t *b, uint32_t cone,
                               uint32_t edge);
void svsim_desc_set_cone_ndly(svsim_desc_builder_t *b, uint32_t cone,
                              uint32_t ndly);
void svsim_desc_set_cone_sequdp(svsim_desc_builder_t *b, uint32_t cone,
                                const svsim_seq_row_t *rows, uint32_t nrows,
                                const uint32_t *edges, uint32_t nedges,
                                const uint32_t *inputs, uint32_t ninputs,
                                bool has_init, uint8_t init_val,
                                bool has_level_row);
void svsim_desc_set_cone_name(svsim_desc_builder_t *b, uint32_t cone,
                              const char *name);
void svsim_desc_set_cone_sens(svsim_desc_builder_t *b, uint32_t cone,
                              const uint32_t *triples, uint32_t n,
                              bool recheck);
void svsim_desc_set_cone_report_proc(svsim_desc_builder_t *b, uint32_t cone,
                                     uint32_t proc_id);
void svsim_desc_set_dead_reports(svsim_desc_builder_t *b,
                                 const uint32_t *proc_ids, uint32_t n);
void svsim_desc_set_replays(svsim_desc_builder_t *b,
                            const uint32_t *words, uint32_t n);
void svsim_desc_add_sampled(svsim_desc_builder_t *b, uint32_t net,
                            uint32_t a_off, uint32_t b_off, uint32_t nwords);
void svsim_desc_set_shadow_bytes(svsim_desc_builder_t *b, uint32_t bytes);
uint32_t svsim_desc_add_ccone(svsim_desc_builder_t *b, uint32_t proc_id,
                              uint32_t edge, uint32_t flags, uint32_t nleaves,
                              uint32_t hist_bytes, uint32_t hist_depth,
                              const uint32_t *reads, uint32_t nreads,
                              const uint32_t *dis_nets, uint32_t ndis_nets,
                              uint32_t dis_bytes, const char *name);
void svsim_desc_set_ccone_helpers(svsim_desc_builder_t *b,
                                  const uint32_t *proc_ids, uint32_t n);
void svsim_desc_set_nchild(svsim_desc_builder_t *b, uint32_t net,
                           uint32_t nchild);
void svsim_desc_set_shadow_words(svsim_desc_builder_t *b, uint32_t words);
void *svsim_desc_finish(svsim_desc_builder_t *b, size_t *size);

bool svsim_desc_parse(const void *blob, size_t size, svsim_desc_t *out,
                      const char **why);
const char *svsim_desc_str(const svsim_desc_t *d, uint32_t off);
const char *svsim_cone_kind_str(svsim_cone_kind_t kind);
unsigned svsim_cone_latency(svsim_cone_kind_t kind);

#endif  // _SVSIM_H
