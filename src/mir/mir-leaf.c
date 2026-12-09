//
//  Copyright (C) 2025-2026  Nick Gasson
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
#include "ident.h"
#include "mir/mir-leaf.h"
#include "mir/mir-priv.h"
#include "mir/mir-structs.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static inline uint32_t leaf_hash_ident(ident_t id)
{
   uintptr_t x = (uintptr_t)id;
   x ^= x >> 33;
   x *= UINT64_C(0xff51afd7ed558ccd);
   x ^= x >> 33;
   x *= UINT64_C(0xc4ceb9fe1a85ec53);
   x ^= x >> 33;
   return (uint32_t)x;
}

bool mir_leaf_desc_enabled(void)
{
   static int cached = -1;
   if (unlikely(cached < 0)) {
      const char *env = getenv("NVC_LEAF_DESC");
      cached = (env == NULL || strcmp(env, "0") != 0) ? 1 : 0;
   }
   return cached != 0;
}

static mir_leaf_table_t *mir_ensure_leaf_table(mir_context_t *mc)
{
   if (unlikely(mc->leaf_table == NULL))
      mc->leaf_table = xcalloc(sizeof(mir_leaf_table_t));
   return mc->leaf_table;
}

void mir_leaf_table_free(mir_leaf_table_t *lt)
{
   if (lt == NULL)
      return;

   free(lt->descs);
   free(lt->ports);
   free(lt->links);
   free(lt->parts);
   free(lt->res_fns);
   free(lt->stages);
   free(lt->stage_shapes);
   free(lt->shape_blobs);
   free(lt->stage_srcs);
   free(lt->cvals.u32);
   free(lt->cvals.i64);
   free(lt->tcheck_slots);
   free(lt->tcheck_cache_off);
   free(lt->tcheck_cache_len);
   free(lt->htab);
   free(lt);
}

mir_leaf_table_t *mir_get_leaf_table(mir_context_t *mc)
{
   return mc != NULL ? mc->leaf_table : NULL;
}

void mir_release_leaf_table(mir_context_t *mc)
{
   if (mc != NULL && mc->leaf_table != NULL) {
      mir_leaf_table_free(mc->leaf_table);
      mc->leaf_table = NULL;
   }
}

void mir_leaf_table_rebuild_index(mir_leaf_table_t *lt)
{
   free(lt->htab);
   lt->htab = NULL;
   lt->htab_cap = 0;

   if (lt->ndescs == 0)
      return;

   uint32_t cap = 64u;
   while (lt->ndescs * 5u > cap * 3u)
      cap *= 2u;

   uint32_t *tab = xcalloc_array(cap, sizeof(uint32_t));
   const uint32_t mask = cap - 1u;

   for (uint32_t i = 0; i < lt->ndescs; i++) {
      uint32_t slot = leaf_hash_ident(lt->descs[i].qual) & mask;
      while (tab[slot] != 0) {
         if (lt->descs[tab[slot] - 1u].qual == lt->descs[i].qual)
            break;
         slot = (slot + 1u) & mask;
      }
      tab[slot] = i + 1u;
   }

   lt->htab = tab;
   lt->htab_cap = cap;
}

static void leaf_htab_grow(mir_leaf_table_t *lt)
{
   const uint32_t new_cap = lt->htab_cap == 0 ? 64u : lt->htab_cap * 2u;
   uint32_t *new_tab = xcalloc_array(new_cap, sizeof(uint32_t));
   const uint32_t mask = new_cap - 1u;

   for (uint32_t i = 0; i < lt->ndescs; i++) {
      uint32_t slot = leaf_hash_ident(lt->descs[i].qual) & mask;
      while (new_tab[slot] != 0)
         slot = (slot + 1u) & mask;
      new_tab[slot] = i + 1u;
   }

   free(lt->htab);
   lt->htab = new_tab;
   lt->htab_cap = new_cap;
}

const leaf_desc_t *mir_get_leaf_desc(mir_context_t *mc, ident_t qual)
{
   if (mc == NULL || qual == NULL)
      return NULL;

   const mir_leaf_table_t *lt = mc->leaf_table;
   if (lt == NULL || lt->htab_cap == 0)
      return NULL;

   const uint32_t mask = lt->htab_cap - 1u;
   uint32_t slot = leaf_hash_ident(qual) & mask;
   for (;;) {
      const uint32_t entry = lt->htab[slot];
      if (entry == 0)
         return NULL;
      const leaf_desc_t *d = &lt->descs[entry - 1u];
      if (d->qual == qual)
         return d;
      slot = (slot + 1u) & mask;
   }
}

bool mir_has_leaf_desc(mir_context_t *mc, ident_t qual)
{
   return mir_get_leaf_desc(mc, qual) != NULL;
}

uint8_t mir_leaf_intern_res_fn(mir_context_t *mc, ident_t pkg_name,
                               ident_t var_name)
{
   mir_leaf_table_t *lt = mir_ensure_leaf_table(mc);

   for (uint32_t i = 0; i < lt->nres_fns; i++) {
      if (lt->res_fns[i].pkg_name == pkg_name
          && lt->res_fns[i].var_name == var_name)
         return (uint8_t)i;
   }

   assert(lt->nres_fns < LEAF_RES_NONE);

   if (lt->nres_fns == lt->max_res_fns) {
      lt->max_res_fns = lt->max_res_fns == 0 ? 8u : lt->max_res_fns * 2u;
      lt->res_fns = xrealloc_array(lt->res_fns, lt->max_res_fns,
                                   sizeof(leaf_res_fn_t));
   }

   const uint32_t idx = lt->nres_fns++;
   lt->res_fns[idx].pkg_name = pkg_name;
   lt->res_fns[idx].var_name = var_name;
   return (uint8_t)idx;
}

uint32_t mir_leaf_add_link(mir_context_t *mc, const leaf_link_t *link,
                           const leaf_part_t *parts, uint16_t nparts)
{
   mir_leaf_table_t *lt = mir_ensure_leaf_table(mc);

   uint32_t part_base = lt->nparts;
   if (nparts > 0) {
      if (lt->nparts + nparts > lt->max_parts) {
         uint32_t cap = lt->max_parts == 0 ? 64u : lt->max_parts * 2u;
         while (cap < lt->nparts + nparts)
            cap *= 2u;
         lt->parts = xrealloc_array(lt->parts, cap, sizeof(leaf_part_t));
         lt->max_parts = cap;
      }
      memcpy(&lt->parts[part_base], parts, nparts * sizeof(leaf_part_t));
      lt->nparts += nparts;
   }

   if (lt->nlinks == lt->max_links) {
      lt->max_links = lt->max_links == 0 ? 32u : lt->max_links * 2u;
      lt->links = xrealloc_array(lt->links, lt->max_links, sizeof(leaf_link_t));
   }

   const uint32_t idx = lt->nlinks++;
   lt->links[idx] = *link;
   lt->links[idx].part_base = part_base;
   lt->links[idx].nparts = nparts;
   return idx;
}

bool mir_leaf_intern_stage_shape(mir_context_t *mc, const void *blob,
                                 uint32_t blob_size,
                                 const leaf_stage_src_t *srcs, uint16_t nsrcs,
                                 uint16_t *idx_out)
{
   mir_leaf_table_t *lt = mir_ensure_leaf_table(mc);

   for (uint32_t i = 0; i < lt->nstage_shapes; i++) {
      const leaf_stage_shape_t *sh = &lt->stage_shapes[i];
      if (sh->blob_size == blob_size && sh->nsrcs == nsrcs
          && memcmp(lt->shape_blobs + sh->blob_off, blob, blob_size) == 0
          && (nsrcs == 0
              || memcmp(&lt->stage_srcs[sh->src_base], srcs,
                        nsrcs * sizeof(leaf_stage_src_t)) == 0)) {
         *idx_out = (uint16_t)i;
         return true;
      }
   }

   if (lt->nstage_shapes >= UINT16_MAX)
      return false;

   const uint32_t aligned_size = (blob_size + 7u) & ~7u;
   const uint32_t blob_off = lt->shape_blobs_len;
   if (lt->shape_blobs_len + aligned_size > lt->max_shape_blobs) {
      uint32_t cap = lt->max_shape_blobs == 0 ? 512u : lt->max_shape_blobs * 2u;
      while (cap < lt->shape_blobs_len + aligned_size)
         cap *= 2u;
      lt->shape_blobs = xrealloc(lt->shape_blobs, cap);
      lt->max_shape_blobs = cap;
   }
   memcpy(lt->shape_blobs + blob_off, blob, blob_size);
   if (aligned_size > blob_size)
      memset(lt->shape_blobs + blob_off + blob_size, 0,
             aligned_size - blob_size);
   lt->shape_blobs_len += aligned_size;

   const uint32_t src_base = lt->nstage_srcs;
   if (nsrcs > 0) {
      if (lt->nstage_srcs + nsrcs > lt->max_stage_srcs) {
         uint32_t cap = lt->max_stage_srcs == 0 ? 64u : lt->max_stage_srcs * 2u;
         while (cap < lt->nstage_srcs + nsrcs)
            cap *= 2u;
         lt->stage_srcs = xrealloc_array(lt->stage_srcs, cap,
                                         sizeof(leaf_stage_src_t));
         lt->max_stage_srcs = cap;
      }
      memcpy(&lt->stage_srcs[src_base], srcs,
             nsrcs * sizeof(leaf_stage_src_t));
      lt->nstage_srcs += nsrcs;
   }

   if (lt->nstage_shapes == lt->max_stage_shapes) {
      lt->max_stage_shapes = lt->max_stage_shapes == 0
         ? 32u : lt->max_stage_shapes * 2u;
      lt->stage_shapes = xrealloc_array(lt->stage_shapes, lt->max_stage_shapes,
                                        sizeof(leaf_stage_shape_t));
   }

   const uint32_t idx = lt->nstage_shapes++;
   lt->stage_shapes[idx] = (leaf_stage_shape_t){
      .blob_off  = blob_off,
      .blob_size = blob_size,
      .src_base  = src_base,
      .nsrcs     = nsrcs,
      .pad       = 0,
   };
   *idx_out = (uint16_t)idx;
   return true;
}

uint32_t mir_leaf_add_cval(mir_context_t *mc,
                           const rt_path_vals_hdr_t *vhdr,
                           const rt_path_val_entry_t *ventries,
                           const int64_t *vpool)
{
   mir_leaf_table_t *lt = mir_ensure_leaf_table(mc);
   return pd_cval_pack(&(lt->cvals), vhdr, ventries, vpool);
}

uint32_t mir_leaf_intern_tcheck_slots(mir_context_t *mc,
                                      const int64_t *slots, uint32_t nslots)
{
   mir_leaf_table_t *lt = mir_ensure_leaf_table(mc);
   assert(nslots > 0);

   uint64_t h = UINT64_C(14695981039346656037);
   const uint8_t *p = (const uint8_t *)slots;
   const size_t nbytes = (size_t)nslots * sizeof(int64_t);
   for (size_t i = 0; i < nbytes; i++) {
      h ^= p[i];
      h *= UINT64_C(1099511628211);
   }

   if (lt->tcheck_cache_cap == 0) {
      lt->tcheck_cache_cap = 1024u;
      lt->tcheck_cache_off = xcalloc_array(lt->tcheck_cache_cap,
                                           sizeof(uint32_t));
      lt->tcheck_cache_len = xcalloc_array(lt->tcheck_cache_cap,
                                           sizeof(uint32_t));
   }

   const uint32_t slot = (uint32_t)(h & (lt->tcheck_cache_cap - 1u));
   const uint32_t cached = lt->tcheck_cache_off[slot];
   if (cached != 0 && lt->tcheck_cache_len[slot] == nslots
       && memcmp(&lt->tcheck_slots[cached - 1u], slots, nbytes) == 0)
      return cached - 1u;

   const uint32_t off = lt->ntcheck_slots;
   if (lt->ntcheck_slots + nslots > lt->max_tcheck_slots) {
      uint32_t cap = lt->max_tcheck_slots == 0
         ? 256u : lt->max_tcheck_slots * 2u;
      while (cap < lt->ntcheck_slots + nslots)
         cap *= 2u;
      lt->tcheck_slots = xrealloc_array(lt->tcheck_slots, cap, sizeof(int64_t));
      lt->max_tcheck_slots = cap;
   }
   memcpy(&lt->tcheck_slots[off], slots, nbytes);
   lt->ntcheck_slots += nslots;

   lt->tcheck_cache_off[slot] = off + 1u;
   lt->tcheck_cache_len[slot] = nslots;
   return off;
}

void mir_leaf_put_desc(mir_context_t *mc, const leaf_desc_t *desc,
                       const leaf_port_t *ports, uint16_t nports,
                       const leaf_stage_t *stages, uint16_t nstages)
{
   mir_leaf_table_t *lt = mir_ensure_leaf_table(mc);

   if (lt->htab_cap == 0 || (lt->ndescs + 1u) * 5u > lt->htab_cap * 3u)
      leaf_htab_grow(lt);

   uint32_t port_base = lt->nports;
   if (nports > 0) {
      if (lt->nports + nports > lt->max_ports) {
         uint32_t cap = lt->max_ports == 0 ? 128u : lt->max_ports * 2u;
         while (cap < lt->nports + nports)
            cap *= 2u;
         lt->ports = xrealloc_array(lt->ports, cap, sizeof(leaf_port_t));
         lt->max_ports = cap;
      }
      memcpy(&lt->ports[port_base], ports, nports * sizeof(leaf_port_t));
      lt->nports += nports;
   }

   uint32_t stage_base = lt->nstages;
   if (nstages > 0) {
      if (lt->nstages + nstages > lt->max_stages) {
         uint32_t cap = lt->max_stages == 0 ? 128u : lt->max_stages * 2u;
         while (cap < lt->nstages + nstages)
            cap *= 2u;
         lt->stages = xrealloc_array(lt->stages, cap, sizeof(leaf_stage_t));
         lt->max_stages = cap;
      }
      memcpy(&lt->stages[stage_base], stages, nstages * sizeof(leaf_stage_t));
      lt->nstages += nstages;
   }

   if (lt->ndescs == lt->max_descs) {
      lt->max_descs = lt->max_descs == 0 ? 64u : lt->max_descs * 2u;
      lt->descs = xrealloc_array(lt->descs, lt->max_descs, sizeof(leaf_desc_t));
   }

   const uint32_t idx = lt->ndescs++;
   lt->descs[idx] = *desc;
   lt->descs[idx].port_base  = port_base;
   lt->descs[idx].nports     = nports;
   lt->descs[idx].stage_base = stage_base;
   lt->descs[idx].nstages    = nstages;

   const uint32_t mask = lt->htab_cap - 1u;
   uint32_t slot = leaf_hash_ident(desc->qual) & mask;
   while (lt->htab[slot] != 0) {
      if (lt->descs[lt->htab[slot] - 1u].qual == desc->qual) {
         lt->htab[slot] = idx + 1u;
         return;
      }
      slot = (slot + 1u) & mask;
   }
   lt->htab[slot] = idx + 1u;
}
