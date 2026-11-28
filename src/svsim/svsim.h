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
//   Two planes allocated together: A holds value bits, B unknown bits
//   (4-state encoding a/b as in the packed kernel signals: 00 = 0,
//   10 = 1, 01 = z, 11 = x).  B = A + plane_delta.  A net of an instance
//   has one word offset in its instance block; its unknown word sits at
//   the same offset in B.  Narrow nets use one 64-bit word, wide nets
//   nwords consecutive words.  2-state code only touches A.
//
// Delta model (verified against --rtl-islands=off, see the K0 note)
//   - SVSIM_CONE_ASSIGN / SVSIM_CONE_CONNECT (continuous assignments,
//     port connections): latency 0.  The kernel evaluates them in the
//     update phase of the delta cycle in which an input changes, so their
//     outputs are visible to processes of that same delta.  svsim
//     evaluates them in SVSIM_SLOT_UPDATE (before processes) and, after a
//     process cone or a commit, in the same slot call.
//   - SVSIM_CONE_COMB (always_comb, always @*, always @(complete list),
//     always_latch): latency 1.  The kernel runs the process in the delta
//     in which an input change is visible; readers see its outputs in the
//     next delta.  svsim evaluates them in SVSIM_SLOT_PROCESS and must not
//     run a COMB cone woken by another COMB cone's output in the same
//     slot call: it runs in the next delta.  This holds for unpublished
//     outputs too, because the number of active delta cycles decides when
//     the NBA region runs and so the delta of every register output.
//   - SVSIM_CONE_FF: samples in SVSIM_SLOT_PROCESS of the delta in which
//     its clock edge is visible (shadow only), commits in SVSIM_SLOT_NBA,
//     which runs only once no delta cycle is pending (IEEE 1800 4.4.2:
//     the NBA region follows an empty active region).
//   - A cone that only ever produces unchanged values never requests a
//     delta cycle.  svsim asks the kernel for another delta cycle while a
//     latency-1 change is pending (rt_svsim_has_dirty) or commits are
//     pending (rt_svsim_has_commits).
//   - A COMB cone is not woken by its own stores (a kernel process is
//     not waiting while it runs); ASSIGN/CONNECT cones are.
//   - Combinational cycles: one pass of an ASSIGN cycle counts as one
//     delta cycle in the reference ("limit of N delta cycles reached");
//     bodies with a local combinational cycle are not eligible in M1.
//   - Time zero: every ASSIGN/CONNECT cone evaluates at 0+0 after the
//     kernel processes started waiting, so its first value is an event
//     at 0+1; COMB cones with SVSIM_CF_RESET_RUN (always_comb) run in the
//     reset passes and produce no event; other COMB cones (always @*)
//     first run when an input changes.  Edges count from the values at
//     the end of the reset passes.
//
// Cones and their order (what the lowering guarantees)
//   - A cone may cover several statements: a chain whose intermediate
//     nets have a single writer, a single reader cone and no observer is
//     merged into one cone (never two COMB statements, so the latency of
//     the chain is unchanged).  Its reads are the reads of the chain from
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
//   - shadow_words: one next-value word per word of each non-memory
//     non-blocking target of each FF cone, plus one written-mask word per
//     64 such targets of the cone (the lowering lays them out).
//     Memories and dynamically indexed targets use the NBA queue.

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define SVSIM_DESC_MAGIC   0x4d535653u   // "SVSM"
#define SVSIM_ABI_VERSION  2

#define SVSIM_NONE         UINT32_MAX     // Absent index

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
} svsim_cone_flags_t;

typedef enum {
   SVSIM_EDGE_POS = 1,
   SVSIM_EDGE_NEG = 2,
   SVSIM_EDGE_ANY = 3,
} svsim_edge_kind_t;

typedef struct {
   uint32_t name;       // Offset of the declared name in the string table
   uint32_t width;      // Bits per element
   uint32_t nelems;     // 1 for a vector, element count of a memory
   uint32_t nwords;     // 64-bit words per element per plane
   uint32_t offset;     // Word offset in the instance block, or the port
                        // slot index with SVSIM_NET_PORT
   uint32_t flags;      // svsim_net_flags_t (static part)
   uint32_t decl;       // Index of the declaration in the body, or
                        // SVSIM_NONE for a temporary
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
} svsim_cone_desc_t;

typedef struct {
   uint32_t net;        // Local net index of the clock or async reset
   uint8_t  edge;       // svsim_edge_kind_t
   uint8_t  async;      // Async set/reset level group
   uint16_t pad;
} svsim_edge_desc_t;

// Header of a module descriptor.  The lowering emits it as constant data
// in the instance init unit: header, then the net, cone, edge and list
// (uint32_t) arrays and the string table, each aligned to 8 bytes.
typedef struct {
   uint32_t magic;          // SVSIM_DESC_MAGIC
   uint16_t abi;            // SVSIM_ABI_VERSION
   uint16_t flags;          // Reserved, zero
   uint32_t nnets;
   uint32_t ncones;
   uint32_t nedges;
   uint32_t nlist;          // Entries of the list table
   uint32_t nchunks;
   uint32_t nports;         // Port slots
   uint32_t block_words;    // Words of one instance block per plane
   uint32_t shadow_words;   // Next-value words per plane (FF shadow)
   uint32_t strtab_bytes;
   uint32_t name;           // Module name in the string table
   uint64_t total_bytes;    // Size of the whole descriptor
} svsim_desc_header_t;

// Parsed (validated) view of a descriptor; points into the blob
typedef struct {
   const svsim_desc_header_t *hdr;
   const svsim_net_desc_t    *nets;
   const svsim_cone_desc_t   *cones;
   const svsim_edge_desc_t   *edges;
   const uint32_t            *list;
   const char                *strtab;
} svsim_desc_t;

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
   uint32_t   cone_base;    // Informational: first cone of the instance
   void      *mgr;          // rt_svsim_mgr_t, for the mark exit
   const uint32_t *net_ids; // Global net of each local net (port nets
                            // share the global net of their actual)
} svsim_inst_ctx_t;

// Mark exit of the generated code: called after a store changed the A or
// B words of local net `local` (for a memory: any element).  The runtime
// wakes the readers, detects clock edges, publishes the net when the
// kernel observes it.  Stores that leave the value unchanged must not
// call it.
void x_svsim_mark(svsim_inst_ctx_t *ctx, uint32_t local);

// Generated chunk functions: "<unit>.$svsim_chunk<N>", MIR parameters
// (context pointer, int32 local, int32 mode), int32 result.  One switch
// over the local cone index; several cones of one instance may be
// evaluated in one call when the mode says so (batching, chunk Q1).
typedef enum {
   SVSIM_MODE_EXACT  = 0,   // 4-state evaluation of a comb cone
   SVSIM_MODE_FAST   = 1,   // 2-state variant (SVSIM_CF_FAST)
   SVSIM_MODE_SAMPLE = 2,   // FF cone: evaluate into the shadow, 4-state
   SVSIM_MODE_SAMPLE_FAST = 3,
   SVSIM_MODE_COMMIT = 4,   // FF cone: copy written shadow words
   SVSIM_MODE_RESET  = 5,   // Time-zero evaluation
} svsim_mode_t;

// Result of a generated function.  A deopt code is returned before any
// store (the runtime then runs the exact variant in the same slot).
typedef enum {
   SVSIM_OK            = 0,
   SVSIM_DEOPT_UNKNOWN = 1,   // An input has unknown bits
   SVSIM_DEOPT_LITERAL = 2,   // Result needs an x/z literal
   SVSIM_DEOPT_RANGE   = 3,   // Out-of-range or unknown index
   SVSIM_DEOPT_DIV0    = 4,   // Division or modulus by zero
   SVSIM_DEOPT_MEMROW  = 5,   // Memory row with unknown bits
   SVSIM_DEOPT_REPORT  = 6,   // A report must be issued (exact path)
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
uint32_t svsim_desc_add_cone(svsim_desc_builder_t *b, svsim_cone_kind_t kind,
                             uint32_t flags, uint32_t chunk, uint32_t local,
                             const uint32_t *reads, uint32_t nreads,
                             const uint32_t *writes, uint32_t nwrites,
                             uint32_t edge, uint32_t stmt);
void svsim_desc_set_async_edge(svsim_desc_builder_t *b, uint32_t cone,
                               uint32_t edge);
void svsim_desc_set_shadow_words(svsim_desc_builder_t *b, uint32_t words);
void *svsim_desc_finish(svsim_desc_builder_t *b, size_t *size);

bool svsim_desc_parse(const void *blob, size_t size, svsim_desc_t *out,
                      const char **why);
const char *svsim_desc_str(const svsim_desc_t *d, uint32_t off);
const char *svsim_cone_kind_str(svsim_cone_kind_t kind);
unsigned svsim_cone_latency(svsim_cone_kind_t kind);

#endif  // _SVSIM_H
