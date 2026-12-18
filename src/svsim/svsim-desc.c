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
#include "svsim/svsim.h"

#include <assert.h>
#include <string.h>

typedef A(svsim_net_desc_t) net_list_t;
typedef A(svsim_cone_desc_t) cone_list_t;
typedef A(svsim_edge_desc_t) edge_list_t;
typedef A(svsim_ccone_desc_t) ccone_list_t;
typedef A(svsim_sampled_desc_t) sampled_list_t;
typedef A(svsim_sequdp_desc_t) sequdp_list_t;
typedef A(svsim_seq_row_t) seq_row_list_t;
typedef A(uint32_t) u32_list_t;
typedef A(char) char_list_t;

struct _svsim_desc_builder {
   net_list_t     nets;
   cone_list_t    cones;
   edge_list_t    edges;
   ccone_list_t   ccones;
   sampled_list_t sampled;
   sequdp_list_t  sequdps;
   seq_row_list_t seq_rows;
   u32_list_t     list;
   char_list_t    strtab;
   uint32_t       name;
   uint32_t       block_words;
   uint32_t       nports;
   uint32_t       nmems;
   uint32_t       shadow_words;
   uint32_t       shadow_bytes;
   uint32_t       nchunks;
   uint32_t       dead_reports;
   uint32_t       ndead_reports;
   uint32_t       ccone_helpers;
   uint32_t       nccone_helpers;
   uint32_t       replay_off;
};

static inline size_t svsim_align8(size_t n)
{
   return (n + 7) & ~(size_t)7;
}

svsim_desc_builder_t *svsim_desc_builder_new(const char *module)
{
   svsim_desc_builder_t *b = xcalloc(sizeof(svsim_desc_builder_t));
   APUSH(b->strtab, '\0');   // Offset zero is the empty string
   b->name = svsim_desc_add_string(b, module);
   return b;
}

void svsim_desc_builder_free(svsim_desc_builder_t *b)
{
   if (b == NULL)
      return;

   ACLEAR(b->nets);
   ACLEAR(b->cones);
   ACLEAR(b->edges);
   ACLEAR(b->ccones);
   ACLEAR(b->sampled);
   ACLEAR(b->sequdps);
   ACLEAR(b->seq_rows);
   ACLEAR(b->list);
   ACLEAR(b->strtab);
   free(b);
}

uint32_t svsim_desc_add_string(svsim_desc_builder_t *b, const char *str)
{
   if (str == NULL || *str == '\0')
      return 0;

   const uint32_t off = b->strtab.count;
   for (const char *p = str; *p; p++)
      APUSH(b->strtab, *p);
   APUSH(b->strtab, '\0');
   return off;
}

static uint32_t svsim_desc_push_net(svsim_desc_builder_t *b, const char *name,
                                    uint32_t width, uint32_t nelems,
                                    uint32_t flags, uint32_t decl,
                                    uint32_t offset)
{
   assert(width > 0 && nelems > 0);
   assert((flags & ~SVSIM_NET_STATIC_MASK) == 0);

   svsim_net_desc_t n = {
      .name   = svsim_desc_add_string(b, name),
      .width  = width,
      .nelems = nelems,
      .nwords = (width + 63) / 64,
      .offset = offset,
      .flags  = flags | (nelems > 1 ? SVSIM_NET_MEM : 0),
      .decl   = decl,
   };
   APUSH(b->nets, n);
   return b->nets.count - 1;
}

uint32_t svsim_desc_add_net(svsim_desc_builder_t *b, const char *name,
                            uint32_t width, uint32_t nelems, uint32_t flags,
                            uint32_t decl)
{
   assert(!(flags & SVSIM_NET_PORT));
   const uint32_t offset = nelems > 1 ? b->nmems++ : 0;
   return svsim_desc_push_net(b, name, width, nelems, flags, decl, offset);
}

uint32_t svsim_desc_add_port_net(svsim_desc_builder_t *b, const char *name,
                                 uint32_t width, uint32_t nelems,
                                 uint32_t flags, uint32_t decl)
{
   const uint32_t offset = nelems > 1 ? b->nmems++ : b->nports++;
   return svsim_desc_push_net(b, name, width, nelems, flags | SVSIM_NET_PORT,
                              decl, offset);
}

uint32_t svsim_desc_add_edge_bit(svsim_desc_builder_t *b, uint32_t net,
                                 uint32_t bit, svsim_edge_kind_t edge,
                                 bool async)
{
   assert(net < b->nets.count);
   b->nets.items[net].flags |= SVSIM_NET_CLOCK;

   svsim_edge_desc_t e = {
      .net   = net,
      .bit   = bit,
      .edge  = edge,
      .async = async,
   };
   APUSH(b->edges, e);
   return b->edges.count - 1;
}

uint32_t svsim_desc_add_edge(svsim_desc_builder_t *b, uint32_t net,
                             svsim_edge_kind_t edge, bool async)
{
   return svsim_desc_add_edge_bit(b, net, 0, edge, async);
}

uint32_t svsim_desc_add_cone(svsim_desc_builder_t *b, svsim_cone_kind_t kind,
                             uint32_t flags, uint32_t chunk, uint32_t local,
                             const uint32_t *reads, uint32_t nreads,
                             const uint32_t *writes, uint32_t nwrites,
                             uint32_t edge, uint32_t stmt)
{
   assert(kind <= SVSIM_CONE_LAST);
   assert((kind == SVSIM_CONE_FF) == (edge != SVSIM_NONE));
   assert(chunk <= UINT16_MAX && flags <= UINT8_MAX);

   svsim_cone_desc_t c = {
      .kind    = kind,
      .flags   = flags,
      .chunk   = chunk,
      .local   = local,
      .reads   = b->list.count,
      .nreads  = nreads,
      .writes  = b->list.count + nreads,
      .nwrites = nwrites,
      .edge    = edge,
      .async_edge = SVSIM_NONE,
      .stmt    = stmt,
      .name    = SVSIM_NONE,
      .sens    = SVSIM_NONE,
      .sequdp  = SVSIM_NONE,
   };

   for (uint32_t i = 0; i < nreads; i++) {
      assert(reads[i] < b->nets.count);
      APUSH(b->list, reads[i]);
   }
   for (uint32_t i = 0; i < nwrites; i++) {
      assert(writes[i] < b->nets.count);
      APUSH(b->list, writes[i]);
   }

   APUSH(b->cones, c);
   if (chunk != SVSIM_CHUNK_NONE)
      b->nchunks = MAX(b->nchunks, chunk + 1);
   return b->cones.count - 1;
}

void svsim_desc_set_nchild(svsim_desc_builder_t *b, uint32_t net,
                           uint32_t nchild)
{
   assert(net < b->nets.count);
   b->nets.items[net].nchild = nchild;
}

void svsim_desc_set_cone_name(svsim_desc_builder_t *b, uint32_t cone,
                              const char *name)
{
   assert(cone < b->cones.count);
   b->cones.items[cone].name = svsim_desc_add_string(b, name);
}

void svsim_desc_set_cone_sens(svsim_desc_builder_t *b, uint32_t cone,
                              const uint32_t *triples, uint32_t n,
                              bool recheck)
{
   assert(cone < b->cones.count);
   assert(b->cones.items[cone].kind == SVSIM_CONE_COMB);
   assert(n < SVSIM_SENS_RECHECK);
   b->cones.items[cone].sens = b->list.count;
   APUSH(b->list, n | (recheck ? SVSIM_SENS_RECHECK : 0));
   for (uint32_t i = 0; i < n; i++) {
      assert(triples[3 * i] < b->nets.count);
      assert(triples[3 * i + 1] <= triples[3 * i + 2]);
      APUSH(b->list, triples[3 * i]);
      APUSH(b->list, triples[3 * i + 1]);
      APUSH(b->list, triples[3 * i + 2]);
   }
}

void svsim_desc_set_async_edge(svsim_desc_builder_t *b, uint32_t cone,
                               uint32_t edge)
{
   assert(cone < b->cones.count && edge < b->edges.count);
   assert(b->cones.items[cone].kind == SVSIM_CONE_FF);
   assert(b->edges.items[edge].async);
   b->cones.items[cone].async_edge = edge;
}

void svsim_desc_set_cone_ndly(svsim_desc_builder_t *b, uint32_t cone,
                              uint32_t ndly)
{
   assert(cone < b->cones.count);
   assert(b->cones.items[cone].kind == SVSIM_CONE_FF);
   assert(ndly <= b->cones.items[cone].nwrites);
   b->cones.items[cone].ndly = ndly;
}

void svsim_desc_set_cone_sequdp(svsim_desc_builder_t *b, uint32_t cone,
                                const svsim_seq_row_t *rows, uint32_t nrows,
                                const uint32_t *edges, uint32_t nedges,
                                const uint32_t *inputs, uint32_t ninputs,
                                bool has_init, uint8_t init_val,
                                bool has_level_row)
{
   assert(cone < b->cones.count);
   assert(b->cones.items[cone].kind == SVSIM_CONE_FF);
   assert(b->cones.items[cone].nwrites == 1);
   assert(b->cones.items[cone].chunk == SVSIM_CHUNK_NONE);
   assert(ninputs >= 1 && ninputs <= SVSIM_SEQUDP_MAX_INPUTS);
   assert(nedges >= 1);

   const uint32_t row_off = b->seq_rows.count;
   for (uint32_t i = 0; i < nrows; i++)
      APUSH(b->seq_rows, rows[i]);

   const uint32_t edge_off = b->list.count;
   for (uint32_t i = 0; i < nedges; i++) {
      assert(edges[i] < b->edges.count);
      APUSH(b->list, edges[i]);
   }

   const uint32_t in_off = b->list.count;
   for (uint32_t i = 0; i < ninputs; i++) {
      assert(inputs[i] < b->nets.count);
      APUSH(b->list, inputs[i]);
   }

   svsim_sequdp_desc_t sd = {
      .rows          = row_off,
      .nrows         = nrows,
      .edges         = edge_off,
      .nedges        = nedges,
      .inputs        = in_off,
      .ninputs       = (uint8_t)ninputs,
      .has_init      = has_init ? 1 : 0,
      .init_val      = init_val,
      .has_level_row = has_level_row ? 1 : 0,
   };
   b->cones.items[cone].sequdp = b->sequdps.count;
   APUSH(b->sequdps, sd);
}

void svsim_desc_set_cone_report_proc(svsim_desc_builder_t *b, uint32_t cone,
                                     uint32_t proc_id)
{
   assert(cone < b->cones.count);
   assert(b->cones.items[cone].kind == SVSIM_CONE_FF);
   assert(b->cones.items[cone].nwrites == 0);
   assert(b->cones.items[cone].flags & SVSIM_CF_REPORT);
   assert(proc_id != 0);
   b->cones.items[cone].report_proc_id = proc_id;
}

void svsim_desc_set_replays(svsim_desc_builder_t *b,
                            const uint32_t *words, uint32_t n)
{
   if (n == 0)
      return;
   b->replay_off = b->list.count + 1;
   for (uint32_t i = 0; i < n; i++)
      APUSH(b->list, words[i]);
}

void svsim_desc_set_dead_reports(svsim_desc_builder_t *b,
                                 const uint32_t *proc_ids, uint32_t n)
{
   assert(b->ndead_reports == 0);
   if (n == 0)
      return;
   b->dead_reports = b->list.count;
   b->ndead_reports = n;
   for (uint32_t i = 0; i < n; i++) {
      assert(proc_ids[i] != 0);
      APUSH(b->list, proc_ids[i]);
   }
}

void svsim_desc_add_sampled(svsim_desc_builder_t *b, uint32_t net,
                            uint32_t a_off, uint32_t b_off, uint32_t nwords)
{
   assert(net < b->nets.count && nwords > 0);
   svsim_sampled_desc_t s = {
      .net    = net,
      .a_off  = a_off,
      .b_off  = b_off,
      .nwords = nwords,
   };
   APUSH(b->sampled, s);
}

void svsim_desc_set_shadow_bytes(svsim_desc_builder_t *b, uint32_t bytes)
{
   b->shadow_bytes = bytes;
}

uint32_t svsim_desc_add_ccone(svsim_desc_builder_t *b, uint32_t proc_id,
                              uint32_t edge, uint32_t flags, uint32_t nleaves,
                              uint32_t hist_bytes, uint32_t hist_depth,
                              const uint32_t *reads, uint32_t nreads,
                              const uint32_t *dis_nets, uint32_t ndis_nets,
                              uint32_t dis_bytes, const char *name)
{
   assert(proc_id != 0 && edge < b->edges.count);

   const uint32_t r_off = b->list.count;
   for (uint32_t i = 0; i < nreads; i++) {
      assert(reads[i] < b->nets.count);
      APUSH(b->list, reads[i]);
   }
   const uint32_t d_off = b->list.count;
   for (uint32_t i = 0; i < ndis_nets; i++) {
      assert(dis_nets[i] < b->nets.count);
      APUSH(b->list, dis_nets[i]);
   }

   svsim_ccone_desc_t cc = {
      .proc_id    = proc_id,
      .edge       = edge,
      .flags      = flags,
      .nleaves    = nleaves,
      .hist_bytes = hist_bytes,
      .reads      = r_off,
      .nreads     = nreads,
      .dis_nets   = d_off,
      .ndis_nets  = ndis_nets,
      .dis_bytes  = dis_bytes,
      .name       = svsim_desc_add_string(b, name),
      .hist_depth = hist_depth,
   };
   APUSH(b->ccones, cc);
   return b->ccones.count - 1;
}

void svsim_desc_set_ccone_helpers(svsim_desc_builder_t *b,
                                  const uint32_t *proc_ids, uint32_t n)
{
   assert(b->nccone_helpers == 0);
   if (n == 0)
      return;
   b->ccone_helpers = b->list.count;
   b->nccone_helpers = n;
   for (uint32_t i = 0; i < n; i++) {
      assert(proc_ids[i] != 0);
      APUSH(b->list, proc_ids[i]);
   }
}

void svsim_desc_set_shadow_words(svsim_desc_builder_t *b, uint32_t words)
{
   b->shadow_words = words;
}

_Static_assert(sizeof(svsim_desc_header_t) == 104, "svsim_desc_header_t size");
_Static_assert(sizeof(svsim_ccone_desc_t) == 48, "svsim_ccone_desc_t size");
_Static_assert(sizeof(svsim_sampled_desc_t) == 16, "svsim_sampled_desc_t size");
_Static_assert(sizeof(svsim_sequdp_desc_t) == 24, "svsim_sequdp_desc_t size");
_Static_assert(sizeof(svsim_seq_row_t) == 32, "svsim_seq_row_t size");

void *svsim_desc_finish(svsim_desc_builder_t *b, size_t *size)
{
   // Lay out non-port non-mem scalar nets with FF-written nets first at
   // 0..ff_words-1 and combinational-only nets after at ff_words..block_words-1
   // so the runtime allocates A'/B' storage only for ff_words.
   uint32_t off = 0;
   for (uint32_t i = 0; i < b->nets.count; i++) {
      svsim_net_desc_t *n = &(b->nets.items[i]);
      if (!(n->flags & (SVSIM_NET_PORT | SVSIM_NET_MEM))
          && (n->flags & SVSIM_NET_FFW)) {
         n->offset = off;
         off += n->nwords;
      }
   }
   const uint32_t ff_words = off;
   for (uint32_t i = 0; i < b->nets.count; i++) {
      svsim_net_desc_t *n = &(b->nets.items[i]);
      if (!(n->flags & (SVSIM_NET_PORT | SVSIM_NET_MEM))
          && !(n->flags & SVSIM_NET_FFW)) {
         n->offset = off;
         off += n->nwords;
      }
   }
   b->block_words = off;

   const size_t s_hdr    = svsim_align8(sizeof(svsim_desc_header_t));
   const size_t s_nets   = svsim_align8(b->nets.count * sizeof(svsim_net_desc_t));
   const size_t s_cones  =
      svsim_align8(b->cones.count * sizeof(svsim_cone_desc_t));
   const size_t s_edges  =
      svsim_align8(b->edges.count * sizeof(svsim_edge_desc_t));
   const size_t s_ccones =
      svsim_align8(b->ccones.count * sizeof(svsim_ccone_desc_t));
   const size_t s_samp   =
      svsim_align8(b->sampled.count * sizeof(svsim_sampled_desc_t));
   const size_t s_sequdp =
      svsim_align8(b->sequdps.count * sizeof(svsim_sequdp_desc_t));
   const size_t s_srows  =
      svsim_align8(b->seq_rows.count * sizeof(svsim_seq_row_t));
   const size_t s_list   = svsim_align8(b->list.count * sizeof(uint32_t));
   const size_t s_str    = svsim_align8(b->strtab.count);
   const size_t total = s_hdr + s_nets + s_cones + s_edges + s_ccones
      + s_samp + s_sequdp + s_srows + s_list + s_str;

   char *blob = xcalloc(total);

   svsim_desc_header_t *h = (svsim_desc_header_t *)blob;
   h->magic          = SVSIM_DESC_MAGIC;
   h->abi            = SVSIM_ABI_VERSION;
   h->nnets          = b->nets.count;
   h->ncones         = b->cones.count;
   h->nedges         = b->edges.count;
   h->nlist          = b->list.count;
   h->nchunks        = b->nchunks;
   h->nports         = b->nports;
   h->nmems          = b->nmems;
   h->block_words    = b->block_words;
   h->shadow_words   = b->shadow_words;
   h->strtab_bytes   = b->strtab.count;
   h->name           = b->name;
   h->ff_words       = ff_words;
   h->dead_reports   = b->dead_reports;
   h->ndead_reports  = b->ndead_reports;
   h->nccones        = b->ccones.count;
   h->nsampled       = b->sampled.count;
   h->shadow_bytes   = b->shadow_bytes;
   h->ccone_helpers  = b->ccone_helpers;
   h->nccone_helpers = b->nccone_helpers;
   h->nsequdps       = b->sequdps.count;
   h->nseq_rows      = b->seq_rows.count;
   h->replay_off     = b->replay_off;
   h->total_bytes    = total;

   char *p = blob + s_hdr;
   if (b->nets.count > 0)
      memcpy(p, b->nets.items, b->nets.count * sizeof(svsim_net_desc_t));
   p += s_nets;
   if (b->cones.count > 0)
      memcpy(p, b->cones.items, b->cones.count * sizeof(svsim_cone_desc_t));
   p += s_cones;
   if (b->edges.count > 0)
      memcpy(p, b->edges.items, b->edges.count * sizeof(svsim_edge_desc_t));
   p += s_edges;
   if (b->ccones.count > 0)
      memcpy(p, b->ccones.items, b->ccones.count * sizeof(svsim_ccone_desc_t));
   p += s_ccones;
   if (b->sampled.count > 0)
      memcpy(p, b->sampled.items,
             b->sampled.count * sizeof(svsim_sampled_desc_t));
   p += s_samp;
   if (b->sequdps.count > 0)
      memcpy(p, b->sequdps.items,
             b->sequdps.count * sizeof(svsim_sequdp_desc_t));
   p += s_sequdp;
   if (b->seq_rows.count > 0)
      memcpy(p, b->seq_rows.items,
             b->seq_rows.count * sizeof(svsim_seq_row_t));
   p += s_srows;
   if (b->list.count > 0)
      memcpy(p, b->list.items, b->list.count * sizeof(uint32_t));
   p += s_list;
   memcpy(p, b->strtab.items, b->strtab.count);

   *size = total;
   return blob;
}

#define DESC_FAIL(msg) do { *why = (msg); return false; } while (0)

bool svsim_desc_parse(const void *blob, size_t size, svsim_desc_t *out,
                      const char **why)
{
   const char *dummy;
   if (why == NULL)
      why = &dummy;

   if (blob == NULL || size < sizeof(svsim_desc_header_t))
      DESC_FAIL("descriptor too small");
   else if (((uintptr_t)blob & 7) != 0)
      DESC_FAIL("descriptor not aligned");

   const svsim_desc_header_t *h = blob;
   if (h->magic != SVSIM_DESC_MAGIC)
      DESC_FAIL("bad descriptor magic");
   else if (h->abi != SVSIM_ABI_VERSION)
      DESC_FAIL("descriptor ABI version mismatch");
   else if (h->total_bytes != size)
      DESC_FAIL("descriptor size mismatch");

   const size_t s_hdr    = svsim_align8(sizeof(svsim_desc_header_t));
   const size_t s_nets   = svsim_align8((size_t)h->nnets
                                        * sizeof(svsim_net_desc_t));
   const size_t s_cones  = svsim_align8((size_t)h->ncones
                                        * sizeof(svsim_cone_desc_t));
   const size_t s_edges  = svsim_align8((size_t)h->nedges
                                        * sizeof(svsim_edge_desc_t));
   const size_t s_ccones = svsim_align8((size_t)h->nccones
                                        * sizeof(svsim_ccone_desc_t));
   const size_t s_samp   = svsim_align8((size_t)h->nsampled
                                        * sizeof(svsim_sampled_desc_t));
   const size_t s_sequdp = svsim_align8((size_t)h->nsequdps
                                        * sizeof(svsim_sequdp_desc_t));
   const size_t s_srows  = svsim_align8((size_t)h->nseq_rows
                                        * sizeof(svsim_seq_row_t));
   const size_t s_list   = svsim_align8((size_t)h->nlist * sizeof(uint32_t));
   const size_t s_str    = svsim_align8(h->strtab_bytes);

   if (s_hdr + s_nets + s_cones + s_edges + s_ccones + s_samp + s_sequdp
       + s_srows + s_list + s_str != size)
      DESC_FAIL("descriptor section sizes do not add up");

   const char *base = blob;
   out->hdr      = h;
   out->nets     = (const svsim_net_desc_t *)(base + s_hdr);
   out->cones    = (const svsim_cone_desc_t *)(base + s_hdr + s_nets);
   out->edges    = (const svsim_edge_desc_t *)(base + s_hdr + s_nets + s_cones);
   out->ccones   = (const svsim_ccone_desc_t *)(base + s_hdr + s_nets + s_cones
                                                + s_edges);
   out->sampled  = (const svsim_sampled_desc_t *)(base + s_hdr + s_nets + s_cones
                                                  + s_edges + s_ccones);
   out->sequdps  = (const svsim_sequdp_desc_t *)(base + s_hdr + s_nets + s_cones
                                                 + s_edges + s_ccones + s_samp);
   out->seq_rows = (const svsim_seq_row_t *)(base + s_hdr + s_nets + s_cones
                                             + s_edges + s_ccones + s_samp
                                             + s_sequdp);
   out->list     = (const uint32_t *)(base + s_hdr + s_nets + s_cones + s_edges
                                      + s_ccones + s_samp + s_sequdp + s_srows);
   out->strtab   = base + s_hdr + s_nets + s_cones + s_edges + s_ccones
      + s_samp + s_sequdp + s_srows + s_list;

   if (h->strtab_bytes == 0 || out->strtab[0] != '\0'
       || out->strtab[h->strtab_bytes - 1] != '\0')
      DESC_FAIL("bad string table");
   else if (h->name >= h->strtab_bytes)
      DESC_FAIL("bad module name");
   else if (h->ff_words > h->block_words)
      DESC_FAIL("ff_words exceeds block_words");
   else if ((uint64_t)h->dead_reports + h->ndead_reports > h->nlist)
      DESC_FAIL("dead_reports outside the list table");
   else if ((uint64_t)h->ccone_helpers + h->nccone_helpers > h->nlist)
      DESC_FAIL("ccone_helpers outside the list table");
   for (uint32_t i = 0; i < h->ndead_reports; i++) {
      if (out->list[h->dead_reports + i] == 0)
         DESC_FAIL("zero dead report proc_id");
   }
   for (uint32_t i = 0; i < h->nccone_helpers; i++) {
      if (out->list[h->ccone_helpers + i] == 0)
         DESC_FAIL("zero ccone helper proc_id");
   }

   for (uint32_t i = 0; i < h->nnets; i++) {
      const svsim_net_desc_t *n = &(out->nets[i]);
      if (n->width == 0 || n->nelems == 0 || n->nwords != (n->width + 63) / 64)
         DESC_FAIL("bad net shape");
      else if (n->name >= h->strtab_bytes)
         DESC_FAIL("bad net name");
      else if (n->flags & SVSIM_NET_MEM) {
         if (n->nelems <= 1 || n->offset >= h->nmems)
            DESC_FAIL("bad memory slot");
      }
      else if (n->nelems > 1)
         DESC_FAIL("memory net without SVSIM_NET_MEM");
      else if (n->flags & SVSIM_NET_PORT) {
         if (n->offset >= h->nports)
            DESC_FAIL("bad port slot");
      }
      else {
         if ((uint64_t)n->offset + n->nwords > h->block_words)
            DESC_FAIL("net outside the instance block");
         if ((n->flags & SVSIM_NET_FFW)
             && (uint64_t)n->offset + n->nwords > h->ff_words)
            DESC_FAIL("FF-written net outside ff_words");
      }
   }

   for (uint32_t i = 0; i < h->nedges; i++) {
      const svsim_edge_desc_t *e = &(out->edges[i]);
      if (e->net >= h->nnets || e->edge == 0 || e->edge > SVSIM_EDGE_ANY)
         DESC_FAIL("bad edge group");
      else if (e->bit > 0 && e->bit >= out->nets[e->net].width)
         DESC_FAIL("edge bit out of range");
      else if (!(out->nets[e->net].flags & SVSIM_NET_CLOCK))
         DESC_FAIL("edge group on a net without the clock flag");
   }

   for (uint32_t i = 0; i < h->ncones; i++) {
      const svsim_cone_desc_t *c = &(out->cones[i]);
      if (c->kind > SVSIM_CONE_LAST)
         DESC_FAIL("bad cone kind");
      else if (c->sequdp == SVSIM_NONE && c->chunk >= h->nchunks)
         DESC_FAIL("bad cone chunk");
      else if (c->sequdp != SVSIM_NONE
               && (c->kind != SVSIM_CONE_FF || c->sequdp >= h->nsequdps
                   || c->nwrites != 1 || c->chunk != SVSIM_CHUNK_NONE))
         DESC_FAIL("bad sequdp cone");
      else if ((c->kind == SVSIM_CONE_FF) != (c->edge != SVSIM_NONE))
         DESC_FAIL("edge group on a non-FF cone or FF cone without one");
      else if (c->edge != SVSIM_NONE && c->edge >= h->nedges)
         DESC_FAIL("bad cone edge group");
      else if (c->async_edge != SVSIM_NONE
               && (c->kind != SVSIM_CONE_FF || c->async_edge >= h->nedges
                   || !out->edges[c->async_edge].async))
         DESC_FAIL("bad cone async group");
      else if ((uint64_t)c->reads + c->nreads > h->nlist
               || (uint64_t)c->writes + c->nwrites > h->nlist)
         DESC_FAIL("cone net list outside the list table");

      for (uint32_t j = 0; j < c->nreads; j++) {
         if (out->list[c->reads + j] >= h->nnets)
            DESC_FAIL("bad cone read");
      }
      for (uint32_t j = 0; j < c->nwrites; j++) {
         if (out->list[c->writes + j] >= h->nnets)
            DESC_FAIL("bad cone write");
      }

      if (c->report_proc_id != 0
          && (c->kind != SVSIM_CONE_FF || c->nwrites != 0
              || !(c->flags & SVSIM_CF_REPORT)))
         DESC_FAIL("bad report cone");

      if (c->ndly != 0) {
         if (c->kind != SVSIM_CONE_FF || c->ndly > c->nwrites)
            DESC_FAIL("bad delayed writes of a cone");
         for (uint32_t j = c->nwrites - c->ndly; j < c->nwrites; j++) {
            const svsim_net_desc_t *n = &(out->nets[out->list[c->writes + j]]);
            if (n->nelems != 1 || (n->flags & SVSIM_NET_FFW))
               DESC_FAIL("bad delayed write of a cone");
         }
      }

      if (c->sens != SVSIM_NONE) {
         if (c->kind != SVSIM_CONE_COMB || c->sens >= h->nlist)
            DESC_FAIL("bad cone event table");
         const uint32_t n = out->list[c->sens] & ~SVSIM_SENS_RECHECK;
         if ((uint64_t)c->sens + 1 + 3 * (uint64_t)n > h->nlist)
            DESC_FAIL("cone event table outside the list table");
         for (uint32_t j = 0; j < n; j++) {
            const uint32_t *t = out->list + c->sens + 1 + 3 * j;
            if (t[0] >= h->nnets || t[1] > t[2]
                || (uint64_t)t[2] >= (uint64_t)out->nets[t[0]].width
                   * out->nets[t[0]].nelems)
               DESC_FAIL("bad cone event expression");
         }
      }
   }

   for (uint32_t i = 0; i < h->nsampled; i++) {
      const svsim_sampled_desc_t *s = &(out->sampled[i]);
      if (s->net >= h->nnets || s->nwords == 0)
         DESC_FAIL("bad sampled net");
      if ((uint64_t)s->a_off + (uint64_t)s->nwords * 8u > h->shadow_bytes
          || (uint64_t)s->b_off + (uint64_t)s->nwords * 8u > h->shadow_bytes)
         DESC_FAIL("sampled net outside shadow buffer");
   }

   for (uint32_t i = 0; i < h->nccones; i++) {
      const svsim_ccone_desc_t *cc = &(out->ccones[i]);
      if (cc->proc_id == 0 || cc->edge >= h->nedges)
         DESC_FAIL("bad ccone descriptor");
      if (cc->name >= h->strtab_bytes)
         DESC_FAIL("bad ccone name");
      if ((uint64_t)cc->reads + cc->nreads > h->nlist
          || (uint64_t)cc->dis_nets + cc->ndis_nets > h->nlist)
         DESC_FAIL("ccone net list outside the list table");
      for (uint32_t j = 0; j < cc->nreads; j++) {
         if (out->list[cc->reads + j] >= h->nnets)
            DESC_FAIL("bad ccone read");
      }
      for (uint32_t j = 0; j < cc->ndis_nets; j++) {
         if (out->list[cc->dis_nets + j] >= h->nnets)
            DESC_FAIL("bad ccone disable net");
      }
   }

   for (uint32_t i = 0; i < h->nsequdps; i++) {
      const svsim_sequdp_desc_t *sd = &(out->sequdps[i]);
      if (sd->ninputs < 1 || sd->ninputs > SVSIM_SEQUDP_MAX_INPUTS
          || sd->nedges < 1)
         DESC_FAIL("bad sequdp descriptor");
      if ((uint64_t)sd->rows + sd->nrows > h->nseq_rows)
         DESC_FAIL("sequdp rows outside seq_rows table");
      if ((uint64_t)sd->edges + sd->nedges > h->nlist
          || (uint64_t)sd->inputs + sd->ninputs > h->nlist)
         DESC_FAIL("sequdp list outside the list table");
      for (uint32_t j = 0; j < sd->nedges; j++) {
         if (out->list[sd->edges + j] >= h->nedges)
            DESC_FAIL("bad sequdp edge");
      }
      for (uint32_t j = 0; j < sd->ninputs; j++) {
         if (out->list[sd->inputs + j] >= h->nnets)
            DESC_FAIL("bad sequdp input");
      }
   }

   *why = NULL;
   return true;
}

const char *svsim_desc_str(const svsim_desc_t *d, uint32_t off)
{
   assert(off < d->hdr->strtab_bytes);
   return d->strtab + off;
}

const char *svsim_cone_kind_str(svsim_cone_kind_t kind)
{
   static const char *map[] = { "assign", "connect", "comb", "ff" };
   assert(kind <= SVSIM_CONE_LAST);
   return map[kind];
}

unsigned svsim_cone_latency(svsim_cone_kind_t kind)
{
   switch (kind) {
   case SVSIM_CONE_ASSIGN:
   case SVSIM_CONE_CONNECT:
      return 0;
   default:
      return 1;
   }
}
