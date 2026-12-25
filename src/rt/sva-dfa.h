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

#ifndef _RT_SVA_DFA_H
#define _RT_SVA_DFA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Compact precompiled DFA runtime for eligible single-clock, LV-free,
// liveness-free, call-free concurrent SVA properties and cover sequences.
// Designed to be self-contained and blob-backed so both the kernel SVA
// runtime (src/rt/sva.c) and fast engines (islands, svsim, svcore) can
// step automata directly on clock edges without AST/history overhead.

#define SVA_DFA_MAGIC      0x41464453u  // "SDFA"
#define SVA_DFA_VERSION    1u
#define SVA_DFA_MAX_LEAVES 8
#define SVA_DFA_MAX_STATES 1024
#define SVA_DFA_MAX_WORDS  ((SVA_DFA_MAX_STATES + 63) / 64)

#define SVA_DFA_F_COVER_SEQ (1u << 0)  // cover sequence (continues on match)
#define SVA_DFA_F_LAYERED   (1u << 1)  // layered DAG: multiplicity <= 1/state
#define SVA_DFA_F_IDENTITY  (1u << 2)  // leaf_map[i] == i for all i

// Outcome codes packed in top 3 bits of uint16_t trans[] entries.
// Values 0..3 match sva_auto_out_t / temp_outcome_t.
typedef enum {
   SVA_DFA_OUT_NEXT       = 0,  // pending -> transition to nxt
   SVA_DFA_OUT_SUCC_NV    = 1,  // finished -> non-vacuous success
   SVA_DFA_OUT_SUCC_VAC   = 2,  // finished -> vacuous success
   SVA_DFA_OUT_FAIL       = 3,  // finished -> failure
   SVA_DFA_OUT_COVER_CONT = 4,  // cover_seq -> match + transition to nxt
   SVA_DFA_OUT_COVER_DONE = 5,  // cover_seq -> match + finish
   SVA_DFA_OUT_DEAD       = 6,  // cover_seq -> no match + finish
} sva_dfa_out_t;

#define SVA_DFA_TR_OUT(tr)  ((unsigned)((tr) >> 13))
#define SVA_DFA_TR_NXT(tr)  ((unsigned)((tr) & 0x1FFFu))
#define SVA_DFA_TR_PACK(out, nxt) \
   ((uint16_t)((((unsigned)(out) & 7u) << 13) | ((unsigned)(nxt) & 0x1FFFu)))

// Flat binary blob header (24 bytes, 8-byte aligned).
// Layout: sva_dfa_hdr_t | uint16_t trans[nstates * (1<<nleaves)] | uint8_t eot[nstates]
typedef struct {
   uint32_t magic;
   uint16_t version;
   uint16_t flags;
   uint16_t nstates;
   uint16_t start;
   uint8_t  nleaves;
   uint8_t  nwords;
   uint8_t  leaf_map[SVA_DFA_MAX_LEAVES];
   uint8_t  pad[2];
} sva_dfa_hdr_t;

typedef struct {
   const uint16_t *trans;   // nstates * nvals packed (out<<13 | nxt)
   const uint8_t  *eot;     // nstates end-of-trace outcomes
   void           *owned;   // non-NULL only if blob required alignment copy
   uint16_t        nstates;
   uint16_t        start;
   uint16_t        nvals;
   uint16_t        flags;
   uint8_t         nleaves;
   uint8_t         nwords;
   uint8_t         leaf_map[SVA_DFA_MAX_LEAVES];
} sva_dfa_t;

typedef struct {
   uint64_t  active[SVA_DFA_MAX_WORDS]; // occupied-state bitvector
   uint32_t *counts;                    // NULL when F_LAYERED
   uint32_t *next_counts;               // NULL when F_LAYERED
   uint64_t  total_live;                // exact active attempt count
} sva_dfa_state_t;

typedef struct {
   unsigned passes;
   unsigned vpasses;
   unsigned fails;
} sva_dfa_res_t;

// Serialize a property automaton (pa_t) or cover sequence (seq_dfa_t) into a
// flat binary blob (caller frees returned pointer).  Returns NULL on invalid
// dimensions.
void *sva_dfa_build_blob_pa(int nstates, int start, int nleaves,
                            const uint8_t *out, const int *nxt,
                            const uint8_t *eot, const uint8_t *leaf_map,
                            size_t *out_size);
void *sva_dfa_build_blob_seq(int nstates, int start, int nleaves,
                             const uint8_t *succ, const int *nxt,
                             const uint8_t *leaf_map, size_t *out_size);

// Initialize/destroy runtime DFA descriptor from a serialized blob.
bool sva_dfa_init(sva_dfa_t *dfa, const void *blob, size_t size);
void sva_dfa_fini(sva_dfa_t *dfa);

// Initialize/reset/destroy mutable per-instance automaton state.
void sva_dfa_state_init(sva_dfa_state_t *st);
void sva_dfa_state_reset(const sva_dfa_t *dfa, sva_dfa_state_t *st);
void sva_dfa_state_fini(sva_dfa_state_t *st);

// Advance all active attempts (plus an optional new attempt at start) by one
// clock tick using sampled leaf bitmask LEAVES.
void sva_dfa_step(const sva_dfa_t *dfa, sva_dfa_state_t *st, uint64_t leaves,
                  bool can_start, bool is_assert, bool is_cover_prop,
                  sva_dfa_res_t *res);

// Evaluate all still-active attempts at end-of-simulation (for SVA_ASSERT)
// and clear the active state.
void sva_dfa_finish(const sva_dfa_t *dfa, sva_dfa_state_t *st,
                    bool is_assert, sva_dfa_res_t *res);

// Inspect single-tick transition from start state for quiet-mask probing.
uint16_t sva_dfa_probe_start(const sva_dfa_t *dfa, uint64_t leaves);

static inline unsigned sva_dfa_leaf_val(const sva_dfa_t *dfa, uint64_t leaves)
{
   if (__builtin_expect((dfa->flags & SVA_DFA_F_IDENTITY) != 0, 1))
      return (unsigned)(leaves & ((1u << dfa->nleaves) - 1u));

   unsigned val = 0;
   for (unsigned i = 0; i < dfa->nleaves; i++)
      val |= (unsigned)(((leaves >> dfa->leaf_map[i]) & 1u) << i);
   return val;
}

// Ultra-tight inline fast path for <= 64-state layered-DAG DFAs (no counts[]).
static inline void sva_dfa_step_layered64(const sva_dfa_t *dfa,
                                          sva_dfa_state_t *st,
                                          uint64_t leaves, bool can_start,
                                          bool is_assert, bool is_cover_prop,
                                          sva_dfa_res_t *res)
{
   const unsigned val = sva_dfa_leaf_val(dfa, leaves);
   const uint16_t *trans = dfa->trans;
   const unsigned nvals = dfa->nvals;

   uint64_t cur = st->active[0];
   if (can_start)
      cur |= UINT64_C(1) << dfa->start;

   uint64_t next = 0;
   unsigned passes = 0, vpasses = 0, fails = 0;

   while (cur != 0) {
      const unsigned s = (unsigned)__builtin_ctzll(cur);
      cur &= cur - 1;
      const uint16_t tr = trans[(size_t)s * nvals + val];
      switch (SVA_DFA_TR_OUT(tr)) {
      case SVA_DFA_OUT_NEXT:
         next |= UINT64_C(1) << SVA_DFA_TR_NXT(tr);
         break;
      case SVA_DFA_OUT_SUCC_NV:
         passes++;
         break;
      case SVA_DFA_OUT_SUCC_VAC:
         if (!is_cover_prop)
            vpasses++;
         break;
      case SVA_DFA_OUT_FAIL:
         if (is_assert)
            fails++;
         break;
      case SVA_DFA_OUT_COVER_CONT:
         passes++;
         next |= UINT64_C(1) << SVA_DFA_TR_NXT(tr);
         break;
      case SVA_DFA_OUT_COVER_DONE:
         passes++;
         break;
      case SVA_DFA_OUT_DEAD:
      default:
         break;
      }
   }

   st->active[0] = next;
   st->total_live = (uint64_t)__builtin_popcountll(next);
   res->passes = passes;
   res->vpasses = vpasses;
   res->fails = fails;
}

#endif  // _RT_SVA_DFA_H
