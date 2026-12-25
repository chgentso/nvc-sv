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

#include "rt/sva-dfa.h"
#include "util.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static bool dfa_is_layered_dag(int nstates, int start, int nvals,
                               const uint16_t *trans)
{
   int depth[SVA_DFA_MAX_STATES];
   int queue[SVA_DFA_MAX_STATES];
   for (int i = 0; i < nstates; i++)
      depth[i] = -1;

   int qh = 0, qt = 0;
   depth[start] = 0;
   queue[qt++] = start;

   while (qh < qt) {
      const int s = queue[qh++];
      const int next_d = depth[s] + 1;
      const uint16_t *row = trans + (size_t)s * nvals;
      for (int v = 0; v < nvals; v++) {
         const unsigned code = SVA_DFA_TR_OUT(row[v]);
         if (code != SVA_DFA_OUT_NEXT && code != SVA_DFA_OUT_COVER_CONT)
            continue;
         const int t = (int)SVA_DFA_TR_NXT(row[v]);
         if (depth[t] == -1) {
            depth[t] = next_d;
            queue[qt++] = t;
         }
         else if (depth[t] != next_d)
            return false;
      }
   }

   return true;
}

static uint16_t fill_leaf_map(sva_dfa_hdr_t *hdr, int nleaves,
                              const uint8_t *leaf_map)
{
   bool identity = true;
   for (int i = 0; i < SVA_DFA_MAX_LEAVES; i++) {
      if (i < nleaves) {
         hdr->leaf_map[i] = leaf_map != NULL ? leaf_map[i] : (uint8_t)i;
         if (hdr->leaf_map[i] != (uint8_t)i)
            identity = false;
      }
      else
         hdr->leaf_map[i] = 0;
   }
   return identity ? SVA_DFA_F_IDENTITY : 0;
}

void *sva_dfa_build_blob_pa(int nstates, int start, int nleaves,
                            const uint8_t *out, const int *nxt,
                            const uint8_t *eot, const uint8_t *leaf_map,
                            size_t *out_size)
{
   if (nstates < 1 || nstates > SVA_DFA_MAX_STATES
       || start < 0 || start >= nstates
       || nleaves < 0 || nleaves > SVA_DFA_MAX_LEAVES)
      return NULL;

   const int nvals = 1 << nleaves;
   const size_t trans_bytes = (size_t)nstates * nvals * sizeof(uint16_t);
   const size_t total_size = sizeof(sva_dfa_hdr_t) + trans_bytes
      + (size_t)nstates;

   uint8_t *blob = xcalloc(total_size);
   sva_dfa_hdr_t *hdr = (sva_dfa_hdr_t *)blob;
   uint16_t *trans = (uint16_t *)(blob + sizeof(sva_dfa_hdr_t));
   uint8_t *eot_dst = blob + sizeof(sva_dfa_hdr_t) + trans_bytes;

   for (int s = 0; s < nstates; s++) {
      for (int v = 0; v < nvals; v++) {
         const size_t idx = (size_t)s * nvals + v;
         const unsigned o = out[idx];
         if (o == SVA_DFA_OUT_NEXT) {
            const int t = nxt[idx];
            assert(t >= 0 && t < nstates);
            trans[idx] = SVA_DFA_TR_PACK(SVA_DFA_OUT_NEXT, t);
         }
         else
            trans[idx] = SVA_DFA_TR_PACK(o, 0);
      }
      eot_dst[s] = eot[s];
   }

   uint16_t flags = fill_leaf_map(hdr, nleaves, leaf_map);
   if (dfa_is_layered_dag(nstates, start, nvals, trans))
      flags |= SVA_DFA_F_LAYERED;

   hdr->magic = SVA_DFA_MAGIC;
   hdr->version = SVA_DFA_VERSION;
   hdr->flags = flags;
   hdr->nstates = (uint16_t)nstates;
   hdr->start = (uint16_t)start;
   hdr->nleaves = (uint8_t)nleaves;
   hdr->nwords = (uint8_t)((nstates + 63) / 64);

   *out_size = total_size;
   return blob;
}

void *sva_dfa_build_blob_seq(int nstates, int start, int nleaves,
                             const uint8_t *succ, const int *nxt,
                             const uint8_t *leaf_map, size_t *out_size)
{
   if (nstates < 1 || nstates > SVA_DFA_MAX_STATES
       || start < 0 || start >= nstates
       || nleaves < 0 || nleaves > SVA_DFA_MAX_LEAVES)
      return NULL;

   const int nvals = 1 << nleaves;
   const size_t trans_bytes = (size_t)nstates * nvals * sizeof(uint16_t);
   const size_t total_size = sizeof(sva_dfa_hdr_t) + trans_bytes
      + (size_t)nstates;

   uint8_t *blob = xcalloc(total_size);
   sva_dfa_hdr_t *hdr = (sva_dfa_hdr_t *)blob;
   uint16_t *trans = (uint16_t *)(blob + sizeof(sva_dfa_hdr_t));
   uint8_t *eot_dst = blob + sizeof(sva_dfa_hdr_t) + trans_bytes;

   for (int s = 0; s < nstates; s++) {
      for (int v = 0; v < nvals; v++) {
         const size_t idx = (size_t)s * nvals + v;
         const bool sc = succ[idx] != 0;
         const int t = nxt[idx];
         if (sc && t >= 0) {
            assert(t < nstates);
            trans[idx] = SVA_DFA_TR_PACK(SVA_DFA_OUT_COVER_CONT, t);
         }
         else if (sc)
            trans[idx] = SVA_DFA_TR_PACK(SVA_DFA_OUT_COVER_DONE, 0);
         else if (t >= 0) {
            assert(t < nstates);
            trans[idx] = SVA_DFA_TR_PACK(SVA_DFA_OUT_NEXT, t);
         }
         else
            trans[idx] = SVA_DFA_TR_PACK(SVA_DFA_OUT_DEAD, 0);
      }
      eot_dst[s] = SVA_DFA_OUT_DEAD;
   }

   uint16_t flags = SVA_DFA_F_COVER_SEQ | fill_leaf_map(hdr, nleaves, leaf_map);
   if (dfa_is_layered_dag(nstates, start, nvals, trans))
      flags |= SVA_DFA_F_LAYERED;

   hdr->magic = SVA_DFA_MAGIC;
   hdr->version = SVA_DFA_VERSION;
   hdr->flags = flags;
   hdr->nstates = (uint16_t)nstates;
   hdr->start = (uint16_t)start;
   hdr->nleaves = (uint8_t)nleaves;
   hdr->nwords = (uint8_t)((nstates + 63) / 64);

   *out_size = total_size;
   return blob;
}

bool sva_dfa_init(sva_dfa_t *dfa, const void *blob, size_t size)
{
   memset(dfa, 0, sizeof(*dfa));
   if (blob == NULL || size < sizeof(sva_dfa_hdr_t))
      return false;

   sva_dfa_hdr_t hdr;
   memcpy(&hdr, blob, sizeof(hdr));
   if (hdr.magic != SVA_DFA_MAGIC || hdr.version != SVA_DFA_VERSION
       || hdr.nstates < 1 || hdr.nstates > SVA_DFA_MAX_STATES
       || hdr.start >= hdr.nstates
       || hdr.nleaves > SVA_DFA_MAX_LEAVES
       || hdr.nwords != (uint8_t)((hdr.nstates + 63u) / 64u))
      return false;

   const uint16_t nvals = (uint16_t)(1u << hdr.nleaves);
   const size_t trans_bytes = (size_t)hdr.nstates * nvals * sizeof(uint16_t);
   const size_t expected = sizeof(sva_dfa_hdr_t) + trans_bytes + hdr.nstates;
   if (size < expected)
      return false;

   const uint8_t *base = blob;
   if (((uintptr_t)base & 1u) != 0) {
      dfa->owned = xmalloc(expected);
      memcpy(dfa->owned, blob, expected);
      base = dfa->owned;
   }

   dfa->trans = (const uint16_t *)(base + sizeof(sva_dfa_hdr_t));
   dfa->eot = base + sizeof(sva_dfa_hdr_t) + trans_bytes;
   dfa->nstates = hdr.nstates;
   dfa->start = hdr.start;
   dfa->nvals = nvals;
   dfa->flags = hdr.flags;
   dfa->nleaves = hdr.nleaves;
   dfa->nwords = hdr.nwords;
   memcpy(dfa->leaf_map, hdr.leaf_map, sizeof(dfa->leaf_map));
   return true;
}

void sva_dfa_fini(sva_dfa_t *dfa)
{
   free(dfa->owned);
   memset(dfa, 0, sizeof(*dfa));
}

void sva_dfa_state_init(sva_dfa_state_t *st)
{
   memset(st, 0, sizeof(*st));
}

void sva_dfa_state_reset(const sva_dfa_t *dfa, sva_dfa_state_t *st)
{
   if (st->total_live == 0)
      return;

   if (st->counts != NULL) {
      for (unsigned w = 0; w < dfa->nwords; w++) {
         uint64_t bits = st->active[w];
         while (bits != 0) {
            const unsigned bit = (unsigned)__builtin_ctzll(bits);
            bits &= bits - 1;
            st->counts[(w << 6) + bit] = 0;
         }
         st->active[w] = 0;
      }
   }
   else {
      for (unsigned w = 0; w < dfa->nwords; w++)
         st->active[w] = 0;
   }

   st->total_live = 0;
}

void sva_dfa_state_fini(sva_dfa_state_t *st)
{
   free(st->counts);
   free(st->next_counts);
   memset(st, 0, sizeof(*st));
}

static inline unsigned dfa_leaf_val(const sva_dfa_t *dfa, uint64_t leaves)
{
   if (likely(dfa->flags & SVA_DFA_F_IDENTITY))
      return (unsigned)(leaves & ((1u << dfa->nleaves) - 1u));

   unsigned val = 0;
   for (unsigned i = 0; i < dfa->nleaves; i++)
      val |= (unsigned)(((leaves >> dfa->leaf_map[i]) & 1u) << i);
   return val;
}

static inline void dfa_ensure_counts(const sva_dfa_t *dfa, sva_dfa_state_t *st)
{
   if (unlikely(st->counts == NULL)) {
      st->counts = xcalloc_array(dfa->nstates, sizeof(uint32_t));
      st->next_counts = xcalloc_array(dfa->nstates, sizeof(uint32_t));
   }
}

void sva_dfa_step(const sva_dfa_t *dfa, sva_dfa_state_t *st, uint64_t leaves,
                  bool can_start, bool is_assert, bool is_cover_prop,
                  sva_dfa_res_t *res)
{
   const unsigned val = dfa_leaf_val(dfa, leaves);
   const uint16_t *trans = dfa->trans;
   const unsigned nvals = dfa->nvals;

   unsigned passes = 0, vpasses = 0, fails = 0;

   // Hottest path: single-word layered DAG (<= 64 states, multiplicity <= 1).
   if (likely((dfa->flags & SVA_DFA_F_LAYERED) && dfa->nwords == 1)) {
      uint64_t cur = st->active[0];
      if (can_start)
         cur |= UINT64_C(1) << dfa->start;

      uint64_t next = 0;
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
      return;
   }

   const unsigned nwords = dfa->nwords;

   // Multi-word layered DAG (65..1024 states, multiplicity <= 1).
   if (dfa->flags & SVA_DFA_F_LAYERED) {
      if (can_start)
         st->active[dfa->start >> 6] |= UINT64_C(1) << (dfa->start & 63u);

      uint64_t next[SVA_DFA_MAX_WORDS];
      for (unsigned w = 0; w < nwords; w++)
         next[w] = 0;

      for (unsigned w = 0; w < nwords; w++) {
         uint64_t cur = st->active[w];
         while (cur != 0) {
            const unsigned bit = (unsigned)__builtin_ctzll(cur);
            cur &= cur - 1;
            const unsigned s = (w << 6) + bit;
            const uint16_t tr = trans[(size_t)s * nvals + val];
            switch (SVA_DFA_TR_OUT(tr)) {
            case SVA_DFA_OUT_NEXT: {
               const unsigned t = SVA_DFA_TR_NXT(tr);
               next[t >> 6] |= UINT64_C(1) << (t & 63u);
               break;
            }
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
            case SVA_DFA_OUT_COVER_CONT: {
               passes++;
               const unsigned t = SVA_DFA_TR_NXT(tr);
               next[t >> 6] |= UINT64_C(1) << (t & 63u);
               break;
            }
            case SVA_DFA_OUT_COVER_DONE:
               passes++;
               break;
            case SVA_DFA_OUT_DEAD:
            default:
               break;
            }
         }
      }

      uint64_t total = 0;
      for (unsigned w = 0; w < nwords; w++) {
         st->active[w] = next[w];
         total += (uint64_t)__builtin_popcountll(next[w]);
      }
      st->total_live = total;
      res->passes = passes;
      res->vpasses = vpasses;
      res->fails = fails;
      return;
   }

   // Non-layered DFA (cyclic or unequal-length diamond): exact per-state
   // multiplicity counts.  When idle, avoid touching/allocating counts[]
   // unless the new attempt stays pending.
   if (st->total_live == 0) {
      if (can_start) {
         const uint16_t tr = trans[(size_t)dfa->start * nvals + val];
         switch (SVA_DFA_TR_OUT(tr)) {
         case SVA_DFA_OUT_NEXT: {
            dfa_ensure_counts(dfa, st);
            const unsigned t = SVA_DFA_TR_NXT(tr);
            st->active[t >> 6] |= UINT64_C(1) << (t & 63u);
            st->counts[t] = 1;
            st->total_live = 1;
            break;
         }
         case SVA_DFA_OUT_SUCC_NV:
            passes = 1;
            break;
         case SVA_DFA_OUT_SUCC_VAC:
            if (!is_cover_prop)
               vpasses = 1;
            break;
         case SVA_DFA_OUT_FAIL:
            if (is_assert)
               fails = 1;
            break;
         case SVA_DFA_OUT_COVER_CONT: {
            passes = 1;
            dfa_ensure_counts(dfa, st);
            const unsigned t = SVA_DFA_TR_NXT(tr);
            st->active[t >> 6] |= UINT64_C(1) << (t & 63u);
            st->counts[t] = 1;
            st->total_live = 1;
            break;
         }
         case SVA_DFA_OUT_COVER_DONE:
            passes = 1;
            break;
         case SVA_DFA_OUT_DEAD:
         default:
            break;
         }
      }
      res->passes = passes;
      res->vpasses = vpasses;
      res->fails = fails;
      return;
   }

   if (can_start) {
      const unsigned s0 = dfa->start;
      st->active[s0 >> 6] |= UINT64_C(1) << (s0 & 63u);
      st->counts[s0] += 1u;
   }

   uint64_t next[SVA_DFA_MAX_WORDS];
   for (unsigned w = 0; w < nwords; w++)
      next[w] = 0;

   uint32_t *counts = st->counts;
   uint32_t *next_counts = st->next_counts;
   uint64_t total = 0;

   for (unsigned w = 0; w < nwords; w++) {
      uint64_t cur = st->active[w];
      while (cur != 0) {
         const unsigned bit = (unsigned)__builtin_ctzll(cur);
         cur &= cur - 1;
         const unsigned s = (w << 6) + bit;
         const uint32_t c = counts[s];
         counts[s] = 0;

         const uint16_t tr = trans[(size_t)s * nvals + val];
         switch (SVA_DFA_TR_OUT(tr)) {
         case SVA_DFA_OUT_NEXT: {
            const unsigned t = SVA_DFA_TR_NXT(tr);
            next[t >> 6] |= UINT64_C(1) << (t & 63u);
            next_counts[t] += c;
            total += c;
            break;
         }
         case SVA_DFA_OUT_SUCC_NV:
            passes += c;
            break;
         case SVA_DFA_OUT_SUCC_VAC:
            if (!is_cover_prop)
               vpasses += c;
            break;
         case SVA_DFA_OUT_FAIL:
            if (is_assert)
               fails += c;
            break;
         case SVA_DFA_OUT_COVER_CONT: {
            passes += c;
            const unsigned t = SVA_DFA_TR_NXT(tr);
            next[t >> 6] |= UINT64_C(1) << (t & 63u);
            next_counts[t] += c;
            total += c;
            break;
         }
         case SVA_DFA_OUT_COVER_DONE:
            passes += c;
            break;
         case SVA_DFA_OUT_DEAD:
         default:
            break;
         }
      }
   }

   for (unsigned w = 0; w < nwords; w++)
      st->active[w] = next[w];
   st->counts = next_counts;
   st->next_counts = counts;  // Already zeroed by the loop above!
   st->total_live = total;

   res->passes = passes;
   res->vpasses = vpasses;
   res->fails = fails;
}

void sva_dfa_finish(const sva_dfa_t *dfa, sva_dfa_state_t *st,
                    bool is_assert, sva_dfa_res_t *res)
{
   unsigned passes = 0, vpasses = 0, fails = 0;

   if (is_assert && st->total_live > 0) {
      const bool layered = (dfa->flags & SVA_DFA_F_LAYERED) != 0;
      for (unsigned w = 0; w < dfa->nwords; w++) {
         uint64_t cur = st->active[w];
         while (cur != 0) {
            const unsigned bit = (unsigned)__builtin_ctzll(cur);
            cur &= cur - 1;
            const unsigned s = (w << 6) + bit;
            const uint32_t c = layered ? 1u : st->counts[s];
            switch (dfa->eot[s]) {
            case SVA_DFA_OUT_SUCC_NV:
               passes += c;
               break;
            case SVA_DFA_OUT_SUCC_VAC:
               vpasses += c;
               break;
            case SVA_DFA_OUT_FAIL:
               fails += c;
               break;
            default:
               break;
            }
         }
      }
   }

   sva_dfa_state_reset(dfa, st);
   res->passes = passes;
   res->vpasses = vpasses;
   res->fails = fails;
}

uint16_t sva_dfa_probe_start(const sva_dfa_t *dfa, uint64_t leaves)
{
   const unsigned val = dfa_leaf_val(dfa, leaves);
   return dfa->trans[(size_t)dfa->start * dfa->nvals + val];
}
