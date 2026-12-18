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

// Run-time census of --sv-engine=fast (NVC_SVSIM_CENSUS, see
// svsim-census.h).  This file is included at the end of svsim-rt.c because
// it reads the private layout of the manager; it only reads, except for
// the counters of the census itself.
//
// Definitions (plans/plan-visibility-wdo.md, S0).  Under --access=auto a net
// is visible when something known before time 0 needs it:
//   kref   a kernel process of its body reads it (SVSIM_NET_PUB of any name)
//   kobs   a kernel process waits on it, or a hierarchical name in another
//          module reads it (KOBS, SIG_F_EXT_READ, SIG_F_POLL_WATCHED)
//   bound  svsim_boundary_pub publishes it for an instance outside svsim (a
//          net it publishes only because a port is unconnected or its
//          actual is an expression is not visible: "unconn")
//   glitch SVSIM_NET_GLITCH
//   top    a port of a top-level instance
//   kwrite the kernel changed it after reset (a testbench write through a
//          hierarchical name, $readmemh, a process in another instance): it
//          needs a kernel signal to write into (level 2 only)
// Liveness runs backwards from the visible nets over the cone graph; a cone
// with no writes (it may only report) is a root.  Constants propagate
// forwards from nets no cone and no kernel source writes through
// combinational cones with constant reads.  Everything is per net, not per
// bit, so the shares are lower bounds.

#include <time.h>
#include <unistd.h>

struct _svsim_census {
   uint32_t  ncones;
   uint32_t  nnets;
   uint32_t *cone_local;     // Descriptor cone index of each cone id
   uint64_t *runs;           // Calls per cone id (FF: samples)
   uint64_t *cycles;         // TSC ticks inside the calls (FF: + commits)
   uint64_t *changed;        // Calls during which some net changed
   uint64_t *marks;          // Value changes per global net after reset
   uint64_t *ingress;        // Kernel writes per global net after reset
   bool     *preload;        // Memory with known bits when the run starts
   uint64_t  total_marks;
   uint64_t  reset_calls;
   long      rss_new_kb;
   long      rss_fin_kb;
};

static inline uint64_t census_now(void)
{
#if defined(__x86_64__) || defined(__i386__)
   return __builtin_ia32_rdtsc();
#else
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
#endif
}

static long census_rss_kb(const char *key)
{
   FILE *f = fopen("/proc/self/status", "r");
   if (f == NULL)
      return -1;
   char line[256];
   long v = -1;
   const size_t kl = strlen(key);
   while (fgets(line, sizeof(line), f)) {
      if (strncmp(line, key, kl) == 0) {
         v = atol(line + kl);
         break;
      }
   }
   fclose(f);
   return v;
}

static svsim_census_t *census_new(void)
{
   svsim_census_t *c = xcalloc(sizeof(svsim_census_t));
   c->rss_new_kb = census_rss_kb("VmRSS:");
   return c;
}

static void census_free(svsim_census_t *c)
{
   free(c->cone_local);
   free(c->runs);
   free(c->cycles);
   free(c->changed);
   free(c->marks);
   free(c->ingress);
   free(c->preload);
   free(c);
}

static void census_after_finish(rt_svsim_mgr_t *mgr, const svsim_cref_t *cref,
                                const uint32_t *rank, uint32_t ncomb)
{
   svsim_census_t *c = mgr->cen;
   const uint32_t nc = mgr->ncones, nn = mgr->nnets;
   c->ncones = nc;
   c->nnets  = nn;
   c->rss_fin_kb = census_rss_kb("VmRSS:");
   c->cone_local = xcalloc_array(MAX(nc, 1), sizeof(uint32_t));
   for (uint32_t k = 0; k < nc; k++)
      c->cone_local[k < ncomb ? rank[k] : k] = cref[k].local;
   if (svsim_census_level() > 1) {
      c->runs    = xcalloc_array(MAX(nc, 1), sizeof(uint64_t));
      c->cycles  = xcalloc_array(MAX(nc, 1), sizeof(uint64_t));
      c->changed = xcalloc_array(MAX(nc, 1), sizeof(uint64_t));
      c->marks   = xcalloc_array(MAX(nn, 1), sizeof(uint64_t));
      c->ingress = xcalloc_array(MAX(nn, 1), sizeof(uint64_t));
   }
}

static bool census_call(rt_svsim_mgr_t *mgr, uint32_t id, uint32_t mode)
{
   svsim_census_t *c = mgr->cen;
   if (mode == SVSIM_MODE_RESET || c->runs == NULL) {
      c->reset_calls++;
      return svsim_call_impl(mgr, id, mode);
   }

   const uint64_t m0 = c->total_marks;
   const uint64_t t0 = census_now();
   const bool ok = svsim_call_impl(mgr, id, mode);
   c->cycles[id] += census_now() - t0;
   if (mode != SVSIM_MODE_COMMIT)
      c->runs[id]++;
   if (c->total_marks != m0)
      c->changed[id]++;
   return ok;
}

static void census_mark(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_census_t *c = mgr->cen;
   if (c->marks != NULL) {
      c->marks[g]++;
      c->total_marks++;
   }
}

static void census_after_reset(rt_svsim_mgr_t *mgr)
{
   // A memory that has known bits before the first delta cycle was loaded
   // by the kernel ($readmemh through a hierarchical name, an initial
   // block): its kernel signal is the target of that write
   svsim_census_t *c = mgr->cen;
   c->preload = xcalloc_array(MAX(mgr->nnets, 1), sizeof(bool));
   for (uint32_t g = 0; g < mgr->nnets; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      if (n->nelems <= 1)
         continue;
      const svsim_mem_t *m = net_mem(mgr, g);
      const uint8_t *ma = mem_a(mgr, g);
      const bool two = !!(h->flags & SVSIM_NET_TWO_STATE);
      const uint8_t *mb = two ? NULL : mem_b(mgr, g);
      const uint64_t tm = top_mask(h->width);
      for (uint32_t e = 0; e < n->nelems && !c->preload[g]; e++) {
         for (uint32_t w = 0; w < h->nwords; w++) {
            const uint64_t msk = (w == h->nwords - 1) ? tm : ~UINT64_C(0);
            if (two) {
               if ((mem_plane_read_elem(ma, m->esz, e, w) & msk) != 0) {
                  c->preload[g] = true;
                  break;
               }
            }
            else if ((mem_plane_read_elem(mb, m->esz, e, w) & msk) != msk) {
               c->preload[g] = true;
               break;
            }
         }
      }
   }
}

static void census_ingress(rt_svsim_mgr_t *mgr, uint32_t g)
{
   svsim_census_t *c = mgr->cen;
   if (c->ingress != NULL && !mgr->in_reset)
      c->ingress[g]++;
}

////////////////////////////////////////////////////////////////////////////////
// Analysis

typedef struct {
   uint32_t        index;
   const char     *name;
   uint32_t        ninst;
   uint32_t        nodes;      // Sum of cone nodes, 0 if unknown
   bool            nodes_known;
   uint32_t        nprocs;
   uint32_t        nejected;
   const uint32_t *cone_nodes;
   bool            internal_visible;
   uint64_t        runs, cycles;
   uint64_t        dead_cycles, const_cycles, pconst_cycles;
   uint64_t        sigs_seen;
} cen_mod_t;

enum {
   V_KREF = 1, V_KOBS = 2, V_BOUND = 4, V_GLITCH = 8, V_TOP = 16,
   V_KWRITE = 32,
};

typedef struct {
   uint64_t n, runs, cycles, changed;
} cen_cls_t;

static void cen_add(cen_cls_t *c, uint64_t runs, uint64_t cycles,
                    uint64_t changed)
{
   c->n++;
   c->runs += runs;
   c->cycles += cycles;
   c->changed += changed;
}

static uint32_t cen_uf_find(uint32_t *p, uint32_t x)
{
   while (p[x] != x) {
      p[x] = p[p[x]];
      x = p[x];
   }
   return x;
}

static uint64_t cen_fnv(uint64_t h, uint64_t v)
{
   h ^= v;
   h *= 0x100000001b3ull;
   return h;
}

static void census_report(rt_svsim_mgr_t *mgr)
{
   svsim_census_t *c = mgr->cen;
   const uint32_t nn = mgr->nnets, nc = mgr->ncones, ncomb = mgr->ncomb;
   const unsigned ninst = mgr->insts.count;
   const bool dyn = c->runs != NULL;
   FILE *out = stderr;

   // Modules
   const unsigned nmod = mgr->modules.count;
   cen_mod_t *mods = xcalloc_array(MAX(nmod, 1), sizeof(cen_mod_t));
   for (unsigned i = 0; i < nmod; i++) {
      const svsim_desc_t *d = &(mgr->modules.items[i]->desc);
      mods[i].index = i;
      mods[i].name = svsim_desc_str(d, d->hdr->name);
      mods[i].cone_nodes = svsim_census_body_nodes(mods[i].name,
                                                   d->hdr->ncones,
                                                   &mods[i].nprocs,
                                                   &mods[i].nejected);
      mods[i].nodes_known = mods[i].cone_nodes != NULL;
      if (mods[i].nodes_known) {
         for (uint32_t k = 0; k < d->hdr->ncones; k++)
            mods[i].nodes += mods[i].cone_nodes[k];
      }
   }
   uint32_t *inst_mod = xmalloc_array(MAX(ninst, 1), sizeof(uint32_t));
   for (unsigned i = 0; i < ninst; i++) {
      inst_mod[i] = 0;
      for (unsigned m = 0; m < nmod; m++) {
         if (mgr->modules.items[m] == mgr->insts.items[i].mod) {
            inst_mod[i] = m;
            break;
         }
      }
      mods[inst_mod[i]].ninst++;
   }

   // Instance tree through the scopes
   hash_t *scope_inst = hash_new(MAX(16u, ninst * 2));
   for (unsigned i = 0; i < ninst; i++) {
      rt_scope_t *s = mgr->insts.items[i].scope;
      if (s != NULL)
         hash_put(scope_inst, s, (void *)(uintptr_t)(i + 1));
   }
   uint32_t *parent = xmalloc_array(MAX(ninst, 1), sizeof(uint32_t));
   bool *is_top = xcalloc_array(MAX(ninst, 1), sizeof(bool));
   bool *foreign_parent = xcalloc_array(MAX(ninst, 1), sizeof(bool));
   unsigned nknown = 0;
   for (unsigned i = 0; i < ninst; i++) {
      parent[i] = SVSIM_NONE;
      rt_scope_t *s = mgr->insts.items[i].scope;
      if (s == NULL)
         continue;
      nknown++;
      rt_scope_t *p = s->parent;
      while (p != NULL && p->kind != SCOPE_INSTANCE)
         p = p->parent;
      is_top[i] = p == NULL;
      void *v = p != NULL ? hash_get(scope_inst, p) : NULL;
      if (v != NULL)
         parent[i] = (uintptr_t)v - 1;
      foreign_parent[i] = p != NULL && v == NULL;   // Parent outside svsim
   }
   hash_free(scope_inst);

   // Cones: reads, writes (global nets, deduplicated), edge nets
   uint32_t *rd_lo = xcalloc_array(nc + 1, sizeof(uint32_t));
   uint32_t *wr_lo = xcalloc_array(nc + 1, sizeof(uint32_t));
   u32_list_t rd = AINIT, wr = AINIT;
   uint32_t *stamp = xmalloc_array(MAX(nn, 1), sizeof(uint32_t));
   for (uint32_t g = 0; g < nn; g++)
      stamp[g] = UINT32_MAX;
   for (uint32_t id = 0; id < nc; id++) {
      const svsim_inst_t *inst = &(mgr->insts.items[mgr->cone_inst[id]]);
      const svsim_desc_t *d = &(inst->mod->desc);
      const svsim_cone_desc_t *cd = &(d->cones[c->cone_local[id]]);
      for (uint32_t r = 0; r < cd->nreads; r++) {
         const uint32_t g = inst->net_ids[d->list[cd->reads + r]];
         if (g != SVSIM_NONE && stamp[g] != 2 * id) {
            stamp[g] = 2 * id;
            APUSH(rd, g);
         }
      }
      if (cd->kind == SVSIM_CONE_FF) {
         const uint32_t es[2] = { cd->edge, cd->async_edge };
         for (int e = 0; e < 2; e++) {
            if (es[e] == SVSIM_NONE)
               continue;
            const uint32_t g = inst->net_ids[d->edges[es[e]].net];
            if (g != SVSIM_NONE && stamp[g] != 2 * id) {
               stamp[g] = 2 * id;
               APUSH(rd, g);
            }
         }
      }
      rd_lo[id + 1] = rd.count;
      for (uint32_t w = 0; w < cd->nwrites; w++) {
         const uint32_t g = inst->net_ids[d->list[cd->writes + w]];
         if (g != SVSIM_NONE && stamp[g] != 2 * id + 1) {
            stamp[g] = 2 * id + 1;
            APUSH(wr, g);
         }
      }
      wr_lo[id + 1] = wr.count;
   }
   free(stamp);

#define CD(id) (&(mgr->insts.items[mgr->cone_inst[id]].mod \
                  ->desc.cones[c->cone_local[id]]))

   // Per net: writer and reader cone counts, names, descriptor flags
   uint32_t *nwr = xcalloc_array(MAX(nn, 1), sizeof(uint32_t));
   uint32_t *nrd = xcalloc_array(MAX(nn, 1), sizeof(uint32_t));
   uint32_t *wr1 = xmalloc_array(MAX(nn, 1), sizeof(uint32_t));
   uint32_t *rd1 = xmalloc_array(MAX(nn, 1), sizeof(uint32_t));
   uint32_t *nnames = xcalloc_array(MAX(nn, 1), sizeof(uint32_t));
   uint32_t *nports = xcalloc_array(MAX(nn, 1), sizeof(uint32_t));
   uint32_t *fdesc = xcalloc_array(MAX(nn, 1), sizeof(uint32_t));
   bool *unconn = xcalloc_array(MAX(nn, 1), sizeof(bool));
   bool *foreign = xcalloc_array(MAX(nn, 1), sizeof(bool));   // A name has a neighbour outside svsim
   uint8_t *vis = xcalloc_array(MAX(nn, 1), sizeof(uint8_t));
   for (uint32_t g = 0; g < nn; g++)
      wr1[g] = rd1[g] = SVSIM_NONE;
   for (uint32_t id = 0; id < nc; id++) {
      for (uint32_t k = wr_lo[id]; k < wr_lo[id + 1]; k++) {
         nwr[wr.items[k]]++;
         wr1[wr.items[k]] = id;
      }
      for (uint32_t k = rd_lo[id]; k < rd_lo[id + 1]; k++) {
         nrd[rd.items[k]]++;
         rd1[rd.items[k]] = id;
      }
   }
   for (unsigned i = 0; i < ninst; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const uint32_t g = inst->net_ids[k];
         if (g == SVSIM_NONE)
            continue;
         nnames[g]++;
         fdesc[g] |= d->nets[k].flags;
         const bool port = !!(d->nets[k].flags & SVSIM_NET_PORT);
         nports[g] += port;
         if ((port && foreign_parent[i]) || d->nets[k].nchild > 0)
            foreign[g] = true;
         if (port && is_top[i])
            vis[g] |= V_TOP;
         else if (!port && (d->nets[k].flags & SVSIM_NET_PUB))
            vis[g] |= V_KREF;
         else if (port && (d->nets[k].flags & SVSIM_NET_PUB))
            vis[g] |= V_KREF;
      }
   }
   uint64_t kobs_wait = 0, kobs_ext = 0, kobs_poll = 0;
   for (uint32_t g = 0; g < nn; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const uint32_t hf = mgr->hot[g].flags;
      if (hf & SVSIM_NET_KOBS) {
         vis[g] |= V_KOBS;
         kobs_wait++;
      }
      if (n->sig != NULL
          && (n->sig->shared.flags & (SIG_F_EXT_READ | SIG_F_POLL_WATCHED))) {
         vis[g] |= V_KOBS;
         kobs_ext += !!(n->sig->shared.flags & SIG_F_EXT_READ);
         kobs_poll += !!(n->sig->shared.flags & SIG_F_POLL_WATCHED);
      }
      if ((hf & SVSIM_NET_PUB) && !(vis[g] & (V_KREF | V_KOBS))) {
         if (foreign[g])
            vis[g] |= V_BOUND;
         else
            unconn[g] = true;
      }
      if (fdesc[g] & SVSIM_NET_GLITCH)
         vis[g] |= V_GLITCH;
      if (c->ingress != NULL && c->ingress[g] > 0)
         vis[g] |= V_KWRITE;
      if (c->preload != NULL && c->preload[g])
         vis[g] |= V_KWRITE;
   }

   // Kernel sources of nets nothing in svsim writes
   bool *ksrc = xcalloc_array(MAX(nn, 1), sizeof(bool));
   for (uint32_t g = 0; g < nn; g++) {
      const rt_signal_t *sig = mgr->nets[g].sig;
      if (sig == NULL)
         continue;
      if (sig->shared.flags & SIG_F_PACKED_DRIVEN)
         ksrc[g] = true;
      const rt_nexus_t *nx = &(sig->nexus);
      for (uint32_t i = 0; i < sig->n_nexus && nx != NULL; i++, nx = nx->chain)
         ksrc[g] |= nx->n_sources > 0;
   }

   // Constants, forwards.  A net the tree gives no writer at all is a
   // constant, but the descriptors cannot tell (a kernel process writes a
   // variable without a driver), so there are two sets.  Lower bound
   // (_lo): seeded only by nets whose single writer is a cone that reads
   // nothing (tie-offs).  Upper bound: also seeded by nets no cone writes
   // and no kernel write reached during the run (ingress count 0, needs
   // NVC_SVSIM_CENSUS=2); a whole-design pass would find those from the
   // write sets of all processes.
   bool *cnet_lo = xcalloc_array(MAX(nn, 1), sizeof(bool));
   bool *ccone_lo = xcalloc_array(MAX(nc, 1), sizeof(bool));
   bool *cnet = xcalloc_array(MAX(nn, 1), sizeof(bool));
   bool *ccone = xcalloc_array(MAX(nc, 1), sizeof(bool));
   uint32_t nsrc_const = 0;
   for (int mode = 0; mode < 2; mode++) {
      bool *cn = mode == 0 ? cnet_lo : cnet;
      bool *cc = mode == 0 ? ccone_lo : ccone;
      for (uint32_t g = 0; g < nn; g++) {
         const bool forced = !!(mgr->hot[g].flags & SVSIM_NET_FORCED);
         const bool kw = ksrc[g]
            || (dyn && (c->ingress[g] > 0 || c->marks[g] > 0));
         cn[g] = mode == 1 && dyn && nwr[g] == 0 && !kw && !forced;
         nsrc_const += cn[g];
      }
      for (int pass = 0; pass < 16; pass++) {
         bool changed = false;
         for (uint32_t id = 0; id < ncomb; id++) {
            if (cc[id])
               continue;
            const svsim_cone_desc_t *cd = CD(id);
            if (cd->flags & (SVSIM_CF_SELF_READ | SVSIM_CF_ARM_WAIT))
               continue;
            bool all = true;
            for (uint32_t k = rd_lo[id]; k < rd_lo[id + 1] && all; k++)
               all = cn[rd.items[k]];
            for (uint32_t k = wr_lo[id]; k < wr_lo[id + 1] && all; k++) {
               const uint32_t g = wr.items[k];
               all = nwr[g] == 1 && !ksrc[g]
                  && !(dyn && c->ingress[g] > 0)
                  && !(mgr->hot[g].flags & SVSIM_NET_FORCED);
            }
            if (!all || wr_lo[id + 1] == wr_lo[id])
               continue;
            cc[id] = true;
            changed = true;
            for (uint32_t k = wr_lo[id]; k < wr_lo[id + 1]; k++)
               cn[wr.items[k]] = true;
         }
         if (!changed)
            break;
      }
   }
   uint64_t n_const_lo = 0, n_cone_const_lo = 0;
   cen_cls_t cl_const_lo = {};
   for (uint32_t g = 0; g < nn; g++)
      n_const_lo += cnet_lo[g];
   for (uint32_t id = 0; id < nc; id++) {
      if (ccone_lo[id]) {
         n_cone_const_lo++;
         cen_add(&cl_const_lo, dyn ? c->runs[id] : 0, dyn ? c->cycles[id] : 0,
                 dyn ? c->changed[id] : 0);
      }
   }

   // Liveness, backwards from the visible nets
   bool *lnet = xcalloc_array(MAX(nn, 1), sizeof(bool));
   bool *lcone = xcalloc_array(MAX(nc, 1), sizeof(bool));
   uint32_t *wlo = xcalloc_array(nn + 1, sizeof(uint32_t));
   for (uint32_t k = 0; k < wr.count; k++)
      wlo[wr.items[k] + 1]++;
   for (uint32_t g = 0; g < nn; g++)
      wlo[g + 1] += wlo[g];
   uint32_t *wl = xmalloc_array(MAX(wr.count, 1), sizeof(uint32_t));
   uint32_t *wfill = xmalloc_array(MAX(nn, 1), sizeof(uint32_t));
   memcpy(wfill, wlo, nn * sizeof(uint32_t));
   for (uint32_t id = 0; id < nc; id++) {
      for (uint32_t k = wr_lo[id]; k < wr_lo[id + 1]; k++)
         wl[wfill[wr.items[k]]++] = id;
   }
   free(wfill);
   u32_list_t work = AINIT;
   uint32_t nsidefx = 0;
   for (uint32_t g = 0; g < nn; g++) {
      if (vis[g]) {
         lnet[g] = true;
         APUSH(work, g);
      }
   }
   for (uint32_t id = 0; id < nc; id++) {
      if (wr_lo[id + 1] == wr_lo[id]) {
         lcone[id] = true;   // May only report: a root
         nsidefx++;
         for (uint32_t k = rd_lo[id]; k < rd_lo[id + 1]; k++) {
            const uint32_t g = rd.items[k];
            if (!lnet[g]) {
               lnet[g] = true;
               APUSH(work, g);
            }
         }
      }
   }
   // A net a slice link drives (a port of a child instance, a parent net
   // assembled from its children) is live through the nets that drive it,
   // as in svsim_find_dead
   uint32_t *dn_parent = NULL, *rev_up_lo = NULL, *rev_up = NULL;
   svsim_build_slink_rev(mgr, &dn_parent, &rev_up_lo, &rev_up);
#define CEN_LIVE(h_) do {                \
      if (!lnet[(h_)]) {                 \
         lnet[(h_)] = true;              \
         APUSH(work, (h_));              \
      }                                  \
   } while (0)
   while (work.count > 0) {
      const uint32_t g = work.items[--work.count];
      for (uint32_t k = wlo[g]; k < wlo[g + 1]; k++) {
         const uint32_t id = wl[k];
         if (lcone[id])
            continue;
         lcone[id] = true;
         for (uint32_t r = rd_lo[id]; r < rd_lo[id + 1]; r++)
            CEN_LIVE(rd.items[r]);
      }
      const uint8_t si = mgr->hot[g].slink_in;
      if (dn_parent != NULL && (si & SVSIM_SLINK_IN_DN)
          && dn_parent[g] != SVSIM_NONE)
         CEN_LIVE(dn_parent[g]);
      if (rev_up_lo != NULL && (si & SVSIM_SLINK_IN_UP)) {
         for (uint32_t k = rev_up_lo[g]; k < rev_up_lo[g + 1]; k++)
            CEN_LIVE(rev_up[k]);
      }
   }
#undef CEN_LIVE
   ACLEAR(work);
   free(wlo);
   free(wl);
   free(dn_parent);
   free(rev_up_lo);
   free(rev_up);

   // Cone classes
   enum { K_TOTAL, K_DEAD, K_CONST, K_PCONST, K_LIVE, K_FFCONST, K_COUNT };
   cen_cls_t cls[K_COUNT][3] = {};   // [class][comb, ff, all]
   cen_cls_t cl_assign = {}, cl_connect = {}, cl_comb = {}, cl_ff = {};
   uint64_t const_reads = 0, tot_reads = 0, pc_const_reads = 0, pc_reads = 0;
   uint32_t tot_nodes = 0, dead_nodes = 0, const_nodes = 0;
   uint32_t partial_dead_cones = 0;
   for (uint32_t id = 0; id < nc; id++) {
      const svsim_cone_desc_t *cd = CD(id);
      const uint32_t ix = mgr->cone_inst[id];
      cen_mod_t *mo = &mods[inst_mod[ix]];
      const bool ff = cd->kind == SVSIM_CONE_FF;
      const uint64_t runs = dyn ? c->runs[id] : 0;
      const uint64_t cyc = dyn ? c->cycles[id] : 0;
      const uint64_t chg = dyn ? c->changed[id] : 0;
      const uint32_t nodes = mo->nodes_known ? mo->cone_nodes[c->cone_local[id]]
         : 0;
      uint32_t nconst = 0, nreads = 0;
      for (uint32_t k = rd_lo[id]; k < rd_lo[id + 1]; k++) {
         nreads++;
         nconst += cnet[rd.items[k]];
      }
      tot_nodes += nodes;
      mo->runs += runs;
      mo->cycles += cyc;
      if (cd->kind == SVSIM_CONE_ASSIGN)
         cen_add(&cl_assign, runs, cyc, chg);
      else if (cd->kind == SVSIM_CONE_CONNECT)
         cen_add(&cl_connect, runs, cyc, chg);
      else if (cd->kind == SVSIM_CONE_COMB)
         cen_add(&cl_comb, runs, cyc, chg);
      else
         cen_add(&cl_ff, runs, cyc, chg);

      cen_add(&cls[K_TOTAL][ff], runs, cyc, chg);
      if (!lcone[id]) {
         cen_add(&cls[K_DEAD][ff], runs, cyc, chg);
         mo->dead_cycles += cyc;
         dead_nodes += nodes;
      }
      else {
         cen_add(&cls[K_LIVE][ff], runs, cyc, chg);
         for (uint32_t k = wr_lo[id]; k < wr_lo[id + 1]; k++) {
            if (!lnet[wr.items[k]]) {
               partial_dead_cones++;
               break;
            }
         }
      }
      if (ccone[id]) {
         cen_add(&cls[K_CONST][ff], runs, cyc, chg);
         mo->const_cycles += cyc;
         const_nodes += nodes;
      }
      else if (!ff && nconst > 0 && lcone[id]) {
         cen_add(&cls[K_PCONST][ff], runs, cyc, chg);
         mo->pconst_cycles += cyc;
         pc_const_reads += nconst;
         pc_reads += nreads;
      }
      if (ff) {
         uint32_t nd = 0, nk = 0;
         for (uint32_t k = rd_lo[id]; k < rd_lo[id + 1]; k++) {
            nd++;
            nk += cnet[rd.items[k]];
         }
         // Everything but its clock (the first read is not the clock in
         // general; count FF cones whose reads are all constant but at
         // most two nets, the clock and the reset)
         if (nd > 0 && nk + 2 >= nd && nk > 0 && lcone[id])
            cen_add(&cls[K_FFCONST][ff], runs, cyc, chg);
      }
      const_reads += nconst;
      tot_reads += nreads;
   }
   for (int k = 0; k < K_COUNT; k++) {
      cls[k][2].n = cls[k][0].n + cls[k][1].n;
      cls[k][2].runs = cls[k][0].runs + cls[k][1].runs;
      cls[k][2].cycles = cls[k][0].cycles + cls[k][1].cycles;
      cls[k][2].changed = cls[k][0].changed + cls[k][1].changed;
   }

   // Net classes
   uint64_t n_sig = 0, n_vis = 0, n_dead = 0, n_const = 0, n_hidden = 0;
   uint64_t n_unconn = 0, m_unconn = 0, n_unconn_live = 0;
   uint64_t n_kwrite = 0;
   uint64_t n_kref = 0, n_kobs = 0, n_bound = 0, n_glitch = 0, n_top = 0;
   uint64_t n_hid_dead = 0, n_hid_const = 0, n_hid_live = 0;
   uint64_t n_const_known = 0, n_const_dyn_bad = 0, n_dead_written = 0;
   uint64_t n_dead_unwritten = 0, n_unread_written = 0;
   uint64_t n_mem = 0, n_const_in_dead = 0;
   uint64_t w_mem = 0, w_mem_hidden_live = 0;
   uint64_t w_total = 0, w_dead = 0, w_const = 0, w_hidden = 0, w_hid_live = 0;
   uint64_t b_dead = 0, b_const = 0, b_hidden = 0;
   uint64_t m_vis = 0, m_dead = 0, m_hidlive = 0, m_const = 0, m_total = 0;
   uint64_t i_total = 0, i_vis = 0, i_dead = 0;
   uint64_t dyn_const_nets = 0, dyn_const_written = 0, dyn_const_sw = 0;
   uint32_t n_dyn_const_hidden = 0;
   for (uint32_t g = 0; g < nn; g++) {
      const svsim_net_t *n = &(mgr->nets[g]);
      const svsim_hotrec_t *h = &(mgr->hot[g]);
      const uint32_t words = h->nwords * n->nelems;
      const uint64_t net_bytes = n->nelems > 1
         ? (uint64_t)net_mem(mgr, g)->plane_bytes
           * (net_two_state(mgr, g) ? 1u : 2u)
           * ((h->flags & SVSIM_NET_FFW) ? 2u : 1u)
         : (uint64_t)h->nwords * (mgr->b_planes ? 2u : 1u)
           * ((h->flags & SVSIM_NET_FFW) ? 2u : 1u) * 8u;
      const bool visible = vis[g] != 0;
      const bool dead = !lnet[g];
      const bool constant = cnet[g];
      const uint64_t mk = dyn ? c->marks[g] : 0;
      const uint64_t ig = dyn ? c->ingress[g] : 0;
      n_sig += n->sig != NULL;
      n_mem += n->nelems > 1;
      n_vis += visible;
      n_kref += !!(vis[g] & V_KREF);
      n_kobs += !!(vis[g] & V_KOBS);
      n_bound += !!(vis[g] & V_BOUND);
      n_glitch += !!(vis[g] & V_GLITCH);
      n_top += !!(vis[g] & V_TOP);
      n_kwrite += !!(vis[g] & V_KWRITE);
      if (unconn[g] && !visible) {
         n_unconn++;
         m_unconn += mk;
         n_unconn_live += lnet[g];
      }
      n_hidden += !visible;
      n_dead += dead;
      n_const += constant;
      w_total += words;
      if (n->nelems > 1) {
         w_mem += words;
         w_mem_hidden_live += !visible && !dead && !constant ? words : 0;
      }
      m_total += mk;
      i_total += ig;
      if (visible) {
         m_vis += mk;
         i_vis += ig;
      }
      else if (dead) {
         m_dead += mk;
         i_dead += ig;
         n_hid_dead++;
         w_dead += words;
         b_dead += net_bytes;
      }
      else if (constant) {
         n_hid_const++;
         w_const += words;
         b_const += net_bytes;
         m_const += mk;
      }
      else {
         n_hid_live++;
         w_hid_live += words;
         m_hidlive += mk;
      }
      if (!visible) {
         w_hidden += words;
         b_hidden += net_bytes;
      }
      if (dead && nwr[g] > 0)
         n_dead_written++;
      else if (dead)
         n_dead_unwritten++;
      if (!dead && !visible && nrd[g] == 0)
         n_unread_written++;
      if (constant) {
         bool known = true;
         if (n->nelems > 1) {
            if (!net_two_state(mgr, g)) {
               const size_t nchunks = net_mem(mgr, g)->plane_bytes / 8;
               const uint8_t *mb = mem_b(mgr, g);
               for (size_t c = 0; c < nchunks && known; c++)
                  known &= mem_plane_read64(mb, c) == 0;
            }
         }
         else {
            for (uint32_t w = 0; w < words; w++)
               known &= net_b(mgr, g)[w] == 0;
         }
         n_const_known += known;
         if (dyn && (mk > 0 || ig > 0)) {
            n_const_dyn_bad++;
            if (svsim_census_level() > 2 && n_const_dyn_bad <= 60) {
               const svsim_inst_t *oi = &(mgr->insts.items[n->inst]);
               const svsim_desc_t *od = &(oi->mod->desc);
               fprintf(out, "CENSUS-BAD net=%s.%s src=%d nwr=%u nrd=%u marks=%"
                       PRIu64" ingress=%"PRIu64" flags=%x hot=%x sigflags=%x"
                       " wcone=%d\n",
                       oi->scope ? istr(oi->scope->name) : "?",
                       svsim_desc_str(od, od->nets[n->local].name),
                       ksrc[g], nwr[g], nrd[g], mk, ig, fdesc[g],
                       mgr->hot[g].flags, n->sig ? n->sig->shared.flags : 0,
                       nwr[g] ? (int)CD(wr1[g])->kind : -1);
            }
         }
         n_const_in_dead += dead;
      }
      if (dyn && mk == 0 && ig == 0) {
         dyn_const_nets++;
         dyn_const_written += nwr[g] > 0;
         dyn_const_sw += nwr[g] > 0 && !constant;
         n_dyn_const_hidden += !visible;
      }
   }

   if (svsim_census_level() > 3) {
      for (uint32_t g = 0; g < nn; g++) {
         const svsim_net_t *n = &(mgr->nets[g]);
         const svsim_inst_t *oi = &(mgr->insts.items[n->inst]);
         const svsim_desc_t *od = &(oi->mod->desc);
         fprintf(out, "CENSUS-NET %s.%s vis=%x dead=%d const=%d nwr=%u nrd=%u"
                 " names=%u desc=%x hot=%x sig=%x unconn=%d words=%u ingress=%"PRIu64
                 " marks=%"PRIu64"\n",
                 oi->scope ? istr(oi->scope->name) : "?",
                 svsim_desc_str(od, od->nets[n->local].name), vis[g], !lnet[g],
                 cnet[g], nwr[g], nrd[g], nnames[g], fdesc[g],
                 mgr->hot[g].flags, n->sig ? n->sig->shared.flags : 0, unconn[g],
                 mgr->hot[g].nwords * n->nelems, dyn ? c->ingress[g] : 0,
                 dyn ? c->marks[g] : 0);
      }
   }

   // Local nets and ports
   uint64_t l_nets = 0, l_ports = 0, p_alias = 0, p_alias_hidden = 0,
      p_expr = 0, p_expr_hidden = 0, p_dead = 0, p_const = 0, p_other = 0,
      p_disappear = 0, l_obs = 0, p_vis = 0, p_unread_out = 0;
   uint64_t l_internal = 0;
   for (unsigned i = 0; i < ninst; i++) {
      const svsim_inst_t *inst = &(mgr->insts.items[i]);
      const svsim_desc_t *d = &(inst->mod->desc);
      for (uint32_t k = 0; k < d->hdr->nnets; k++) {
         const uint32_t g = inst->net_ids[k];
         l_nets++;
         if (g == SVSIM_NONE) {
            l_obs++;
            continue;
         }
         if (!(d->nets[k].flags & SVSIM_NET_PORT)) {
            l_internal++;
            if (vis[g] && !is_top[i])
               mods[inst_mod[i]].internal_visible = true;
            continue;
         }
         l_ports++;
         const bool alias = nnames[g] > 1;
         if (vis[g]) {
            p_vis++;
            p_other++;
         }
         else if (!lnet[g]) {
            p_dead++;
            p_disappear++;
            p_unread_out += nwr[g] > 0;
         }
         else if (cnet[g]) {
            p_const++;
            p_disappear++;
         }
         else if (alias) {
            p_alias++;
            p_alias_hidden++;
            p_disappear++;
         }
         else if (nwr[g] > 0) {
            p_expr++;
            p_expr_hidden++;
            p_disappear++;
         }
         else
            p_other++;
      }
   }

   // Cross-instance merge candidates (see the file comment of
   // svsim-lower.c: mergeable() and net_hidden())
   uint32_t *uf = xmalloc_array(MAX(nc, 1), sizeof(uint32_t));
   for (uint32_t id = 0; id < nc; id++)
      uf[id] = id;
   cen_cls_t x_edge_cross = {}, x_edge_intra = {}, x_edge_ffreader = {};
   cen_cls_t dup_cand = {};
   uint64_t x_nets_cross = 0, x_nets_intra = 0, x_ff_reader = 0;
   uint64_t x_saved_runs = 0, x_saved_cycles = 0;
   bool *in_xgroup = xcalloc_array(MAX(nc, 1), sizeof(bool));
   bool *rd_counted = xcalloc_array(MAX(nc, 1), sizeof(bool));
   uint64_t x_marks = 0;
   for (uint32_t g = 0; g < nn; g++) {
      if (vis[g] || nwr[g] != 1 || nrd[g] != 1 || !lnet[g])
         continue;
      if (mgr->nets[g].nelems != 1
          || (fdesc[g] & (SVSIM_NET_CLOCK | SVSIM_NET_MEM | SVSIM_NET_GLITCH)))
         continue;
      const uint32_t u = wr1[g], v = rd1[g];
      if (u == v)
         continue;
      const svsim_cone_desc_t *cu = CD(u), *cv = CD(v);
      if (cu->kind == SVSIM_CONE_FF
          || !(cu->flags & SVSIM_CF_RESET_RUN)
          || (cu->flags & (SVSIM_CF_ARM_WAIT | SVSIM_CF_SELF_READ)))
         continue;
      const bool cross = mgr->cone_inst[u] != mgr->cone_inst[v]
         || nports[g] > 0;
      const uint64_t vruns = dyn ? c->runs[v] : 0;
      const uint64_t ucyc = dyn ? c->cycles[u] : 0;
      if (cv->kind == SVSIM_CONE_FF)
         cen_add(&x_edge_ffreader, vruns, ucyc, 0);
      else {
         cen_add(cross ? &x_edge_cross : &x_edge_intra, vruns, ucyc,
                 dyn ? c->marks[g] : 0);
         if (cross) {
            uf[cen_uf_find(uf, u)] = cen_uf_find(uf, v);
            in_xgroup[u] = in_xgroup[v] = true;
            x_marks += dyn ? c->marks[g] : 0;
            if (!rd_counted[v]) {
               rd_counted[v] = true;
               x_saved_runs += vruns;
            }
            x_saved_cycles += ucyc;
         }
      }
   }
   (void)x_nets_cross; (void)x_nets_intra; (void)x_ff_reader;
   uint64_t x_groups = 0, x_group_cones = 0, x_max_chain = 0;
   uint64_t x_group_runs = 0, x_group_cycles = 0;
   uint32_t *gsize = xcalloc_array(MAX(nc, 1), sizeof(uint32_t));
   for (uint32_t id = 0; id < nc; id++) {
      if (in_xgroup[id])
         gsize[cen_uf_find(uf, id)]++;
   }
   for (uint32_t id = 0; id < nc; id++) {
      if (in_xgroup[id]) {
         x_group_cones++;
         x_group_runs += dyn ? c->runs[id] : 0;
         x_group_cycles += dyn ? c->cycles[id] : 0;
         if (cen_uf_find(uf, id) == id) {
            x_groups++;
            x_max_chain = MAX(x_max_chain, gsize[id]);
         }
      }
   }
   // Duplication of small multi-reader cones
   for (uint32_t g = 0; g < nn; g++) {
      if (vis[g] || nwr[g] != 1 || nrd[g] < 2 || nrd[g] > 3 || !lnet[g])
         continue;
      if (mgr->nets[g].nelems != 1
          || (fdesc[g] & (SVSIM_NET_CLOCK | SVSIM_NET_MEM | SVSIM_NET_GLITCH)))
         continue;
      const uint32_t u = wr1[g];
      const svsim_cone_desc_t *cu = CD(u);
      if (cu->kind == SVSIM_CONE_FF
          || !(cu->flags & SVSIM_CF_RESET_RUN)
          || (cu->flags & (SVSIM_CF_ARM_WAIT | SVSIM_CF_SELF_READ)))
         continue;
      const cen_mod_t *mo = &mods[inst_mod[mgr->cone_inst[u]]];
      if (!mo->nodes_known || mo->cone_nodes[c->cone_local[u]] > 16)
         continue;
      cen_add(&dup_cand, dyn ? c->runs[u] : 0, dyn ? c->cycles[u] : 0, 0);
   }

   // Inline candidates
   uint64_t in_insts[2] = {}, in_runs[2] = {}, in_cycles[2] = {};
   uint64_t in_nodes_total = 0, in_nodes_after[2] = {};
   uint64_t hist[5] = {};
   bool *inl[2];
   inl[0] = xcalloc_array(MAX(ninst, 1), sizeof(bool));   // with visibility
   inl[1] = xcalloc_array(MAX(ninst, 1), sizeof(bool));   // ignoring it
   for (unsigned m = 0; m < nmod; m++)
      in_nodes_total += mods[m].nodes;
   uint64_t inst_runs_total = 0, inst_cycles_total = 0;
   uint64_t *inst_runs = xcalloc_array(MAX(ninst, 1), sizeof(uint64_t));
   uint64_t *inst_cycles = xcalloc_array(MAX(ninst, 1), sizeof(uint64_t));
   for (uint32_t id = 0; id < nc; id++) {
      inst_runs[mgr->cone_inst[id]] += dyn ? c->runs[id] : 0;
      inst_cycles[mgr->cone_inst[id]] += dyn ? c->cycles[id] : 0;
      inst_runs_total += dyn ? c->runs[id] : 0;
      inst_cycles_total += dyn ? c->cycles[id] : 0;
   }
   for (unsigned i = 0; i < ninst; i++) {
      const cen_mod_t *mo = &mods[inst_mod[i]];
      if (is_top[i] || !mo->nodes_known)
         continue;
      const bool small = mo->nodes <= 300 || mo->ninst == 1;
      const bool whole = mo->nejected == 0;
      if (whole && small)
         inl[1][i] = true;
      if (whole && small && !mo->internal_visible)
         inl[0][i] = true;
      hist[mo->nodes <= 50 ? 0 : mo->nodes <= 300 ? 1
           : mo->nodes <= 2000 ? 2 : mo->nodes <= 8000 ? 3 : 4]++;
   }
   for (int v = 0; v < 2; v++) {
      for (unsigned i = 0; i < ninst; i++) {
         if (!inl[v][i])
            continue;
         in_insts[v]++;
         in_runs[v] += inst_runs[i];
         in_cycles[v] += inst_cycles[i];
      }
      // Size after inlining: effective size of an instance is its module
      // plus its inlined children, recursively; a module's size is the
      // largest of its instances; modules with an instance that stays
      // count
      uint64_t *eff = xcalloc_array(MAX(ninst, 1), sizeof(uint64_t));
      for (unsigned i = 0; i < ninst; i++)
         eff[i] = mods[inst_mod[i]].nodes;
      // Children after parents is not guaranteed: iterate to a fixpoint
      // over depth (at most 64 levels)
      for (int pass = 0; pass < 64; pass++) {
         bool ch = false;
         uint64_t *add = xcalloc_array(MAX(ninst, 1), sizeof(uint64_t));
         for (unsigned i = 0; i < ninst; i++) {
            if (inl[v][i] && parent[i] != SVSIM_NONE)
               add[parent[i]] += eff[i];
         }
         for (unsigned i = 0; i < ninst; i++) {
            const uint64_t e = mods[inst_mod[i]].nodes + add[i];
            if (e != eff[i]) {
               eff[i] = e;
               ch = true;
            }
         }
         free(add);
         if (!ch)
            break;
      }
      uint64_t *mseff = xcalloc_array(MAX(nmod, 1), sizeof(uint64_t));
      bool *mstay = xcalloc_array(MAX(nmod, 1), sizeof(bool));
      for (unsigned i = 0; i < ninst; i++) {
         mseff[inst_mod[i]] = MAX(mseff[inst_mod[i]], eff[i]);
         mstay[inst_mod[i]] |= !inl[v][i];
      }
      for (unsigned m = 0; m < nmod; m++)
         in_nodes_after[v] += mstay[m] ? mseff[m] : 0;
      free(eff);
      free(mseff);
      free(mstay);
   }

   // Context variants of modules with several instances
   uint64_t v_mods = 0, v_uniform = 0, v_varying = 0, v_boring_all = 0;
   uint64_t v_var_insts = 0, v_var_runs = 0, v_var_cycles = 0;
   uint64_t v_nonmajor_runs = 0, v_nonmajor_cycles = 0, v_sigs = 0;
   uint64_t v_ctx_runs = 0, v_ctx_cycles = 0;
   {
      uint64_t *sig = xcalloc_array(MAX(ninst, 1), sizeof(uint64_t));
      bool *interesting = xcalloc_array(MAX(ninst, 1), sizeof(bool));
      for (unsigned i = 0; i < ninst; i++) {
         const svsim_inst_t *inst = &(mgr->insts.items[i]);
         const svsim_desc_t *d = &(inst->mod->desc);
         uint64_t h = 0xcbf29ce484222325ull;
         for (uint32_t k = 0; k < d->hdr->nnets; k++) {
            if (!(d->nets[k].flags & SVSIM_NET_PORT))
               continue;
            const uint32_t g = inst->net_ids[k];
            if (g == SVSIM_NONE)
               continue;
            uint32_t state = 0;
            if (cnet[g] && !vis[g]) {
               state = 1;
               h = cen_fnv(h, k);
               if (mgr->nets[g].nelems > 1) {
                  const svsim_mem_t *m = net_mem(mgr, g);
                  const uint8_t *ma = mem_a(mgr, g);
                  const bool two = net_two_state(mgr, g);
                  const uint8_t *mb = two ? NULL : mem_b(mgr, g);
                  const size_t nchunks = m->plane_bytes / 8;
                  for (size_t w = 0; w < nchunks; w++) {
                     h = cen_fnv(h, mem_plane_read64(ma, w));
                     h = cen_fnv(h, two ? 0 : mem_plane_read64(mb, w));
                  }
               }
               else {
                  const uint32_t words = mgr->hot[g].nwords;
                  for (uint32_t w = 0; w < words; w++) {
                     h = cen_fnv(h, net_a(mgr, g)[w]);
                     h = cen_fnv(h, net_b(mgr, g)[w]);
                  }
               }
            }
            else if (!lnet[g]) {
               state = 2;
               h = cen_fnv(h, k * 3 + 2);
            }
            interesting[i] |= state != 0;
         }
         sig[i] = h;
      }
      for (unsigned m = 0; m < nmod; m++) {
         if (mods[m].ninst < 2)
            continue;
         v_mods++;
         // Distinct signatures of its instances
         uint64_t seen[64];
         uint32_t cnt[64];
         unsigned ns = 0;
         bool any_int = false;
         bool overflow = false;
         for (unsigned i = 0; i < ninst; i++) {
            if (inst_mod[i] != m)
               continue;
            any_int |= interesting[i];
            unsigned s;
            for (s = 0; s < ns; s++)
               if (seen[s] == sig[i])
                  break;
            if (s == ns) {
               if (ns == 64) {
                  overflow = true;
                  continue;
               }
               seen[ns] = sig[i];
               cnt[ns++] = 0;
            }
            cnt[s]++;
         }
         v_sigs += ns;
         if (!any_int) {
            v_boring_all++;
            continue;
         }
         if (ns == 1 && !overflow) {
            v_uniform++;
            for (unsigned i = 0; i < ninst; i++) {
               if (inst_mod[i] == m) {
                  v_ctx_runs += inst_runs[i];
                  v_ctx_cycles += inst_cycles[i];
               }
            }
            continue;
         }
         v_varying++;
         uint32_t major = 0;
         for (unsigned s = 0; s < ns; s++)
            major = MAX(major, cnt[s]);
         uint32_t major_sig = 0;
         for (unsigned s = 0; s < ns; s++)
            if (cnt[s] == major) {
               major_sig = (uint32_t)s;
               break;
            }
         for (unsigned i = 0; i < ninst; i++) {
            if (inst_mod[i] != m)
               continue;
            v_var_insts++;
            v_var_runs += inst_runs[i];
            v_var_cycles += inst_cycles[i];
            if (sig[i] != seen[major_sig]) {
               v_nonmajor_runs += inst_runs[i];
               v_nonmajor_cycles += inst_cycles[i];
            }
         }
      }
      free(sig);
      free(interesting);
   }

   // Memory
   const uint64_t arena_bytes =
      (mgr->next_words + (mgr->b_planes ? 2 : 1) * (size_t)mgr->ff_words)
      * sizeof(uint64_t) + mgr->mem_bytes;
   uint64_t desc_bytes = 0;
   for (unsigned m = 0; m < nmod; m++)
      desc_bytes += mgr->modules.items[m]->desc.hdr->total_bytes;
   hash_t *sig_seen = hash_new(MAX(16u, nn * 2));
   uint64_t sig_n = 0, sig_bytes = 0, sig_hid_n = 0, sig_hid_bytes = 0;
   uint64_t sig_dead_bytes = 0, sig_const_bytes = 0;
   uint64_t sig_mem_bytes = 0, sig_hid_mem_bytes = 0;
   for (uint32_t g = 0; g < nn; g++) {
      const rt_signal_t *sig = mgr->nets[g].sig;
      if (sig == NULL || hash_get(sig_seen, sig) != NULL)
         continue;
      hash_put(sig_seen, (void *)sig, (void *)1);
      // The signal is hidden only if every net on it is
      bool hid = true, dead = true, cst = true, ismem = false;
      for (uintptr_t e = (uintptr_t)hash_get(mgr->sig_map, sig); e != 0;
           e = mgr->sig_next[e - 1]) {
         hid &= !vis[e - 1];
         dead &= !lnet[e - 1];
         cst &= cnet[e - 1];
         ismem |= mgr->nets[e - 1].nelems > 1;
      }
      const uint64_t bytes = 192 + 2 * (uint64_t)sig->shared.size
         + 128 * (uint64_t)(sig->n_nexus > 0 ? sig->n_nexus - 1 : 0);
      sig_n++;
      sig_bytes += bytes;
      if (ismem) {
         sig_mem_bytes += bytes;
         sig_hid_mem_bytes += hid ? bytes : 0;
      }
      if (hid) {
         sig_hid_n++;
         sig_hid_bytes += bytes;
         if (dead)
            sig_dead_bytes += bytes;
         else if (cst)
            sig_const_bytes += bytes;
      }
   }
   hash_free(sig_seen);

   // Output
   fprintf(out, "CENSUS-DESIGN insts=%u known_scope=%u modules=%u nets_local=%"
           PRIu64 " nets_global=%u nets_sig=%"PRIu64" nets_mem=%"PRIu64
           " ports_local=%"PRIu64" internal_local=%"PRIu64" observers=%"PRIu64
           " cones=%u comb=%u ff=%u ngroups=%u dyn=%d\n",
           ninst, nknown, nmod, l_nets, nn, n_sig, n_mem, l_ports, l_internal,
           l_obs, nc, ncomb, nc - ncomb, mgr->ngroups, dyn);
   fprintf(out, "CENSUS-VIS visible=%"PRIu64" hidden=%"PRIu64" kref=%"PRIu64
           " kwrite=%"PRIu64" kobs=%"PRIu64" kobs_wait=%"PRIu64" kobs_ext=%"PRIu64" kobs_poll=%"
           PRIu64" bound=%"PRIu64" glitch=%"PRIu64" top=%"PRIu64
           " hidden_dead=%"PRIu64" hidden_const=%"PRIu64" hidden_live=%"PRIu64
           " dead_total=%"PRIu64" dead_written=%"PRIu64" dead_unwritten=%"
           PRIu64" const_total=%"PRIu64" const_src=%u const_known=%"PRIu64
           " const_in_dead=%"PRIu64" const_dyn_violations=%"PRIu64
           " unread_live_hidden=%"PRIu64" unconn=%"PRIu64" unconn_live=%"PRIu64
           " unconn_marks=%"PRIu64"\n",
           n_vis, n_hidden, n_kref, n_kwrite, n_kobs, kobs_wait, kobs_ext, kobs_poll, n_bound, n_glitch, n_top,
           n_hid_dead, n_hid_const, n_hid_live, n_dead, n_dead_written,
           n_dead_unwritten, n_const, nsrc_const, n_const_known,
           n_const_in_dead, n_const_dyn_bad, n_unread_written, n_unconn,
           n_unconn_live, m_unconn);
   fprintf(out, "CENSUS-CONST lo_nets=%"PRIu64" lo_cones=%"PRIu64" lo_runs=%"
           PRIu64" lo_cycles=%"PRIu64" lo_changed=%"PRIu64" hi_src_nets=%u\n",
           n_const_lo, n_cone_const_lo, cl_const_lo.runs, cl_const_lo.cycles,
           cl_const_lo.changed, nsrc_const);
   fprintf(out, "CENSUS-WORDS total=%"PRIu64" hidden=%"PRIu64" dead=%"PRIu64
           " const=%"PRIu64" hidden_live=%"PRIu64" mem=%"PRIu64
           " mem_hidden_live=%"PRIu64"\n", w_total, w_hidden,
           w_dead, w_const, w_hid_live, w_mem, w_mem_hidden_live);
   fprintf(out, "CENSUS-DYNNETS never_changed=%"PRIu64" of_which_written=%"
           PRIu64" written_not_const=%"PRIu64" hidden_never_changed=%u"
           " marks=%"PRIu64" marks_visible=%"PRIu64" marks_dead=%"PRIu64
           " marks_const=%"PRIu64" marks_hidden_live=%"PRIu64" ingress=%"
           PRIu64" ingress_visible=%"PRIu64" ingress_dead=%"PRIu64"\n",
           dyn_const_nets, dyn_const_written, dyn_const_sw,
           n_dyn_const_hidden, m_total, m_vis, m_dead, m_const, m_hidlive,
           i_total, i_vis, i_dead);
   static const char *const kn[] = { "total", "dead", "const", "pconst",
                                     "live", "ffconst" };
   for (int k = 0; k < K_COUNT; k++)
      fprintf(out, "CENSUS-CONES class=%s n=%"PRIu64" comb=%"PRIu64" ff=%"
              PRIu64" runs=%"PRIu64" cycles=%"PRIu64" changed=%"PRIu64
              " nodes=%u\n", kn[k], cls[k][2].n, cls[k][0].n, cls[k][1].n,
              cls[k][2].runs, cls[k][2].cycles, cls[k][2].changed,
              k == K_TOTAL ? tot_nodes : k == K_DEAD ? dead_nodes
              : k == K_CONST ? const_nodes : 0);
   fprintf(out, "CENSUS-KIND assign_n=%"PRIu64" assign_runs=%"PRIu64
           " assign_cycles=%"PRIu64" assign_changed=%"PRIu64
           " connect_n=%"PRIu64" connect_runs=%"PRIu64" connect_cycles=%"PRIu64
           " connect_changed=%"PRIu64" comb_n=%"PRIu64" comb_runs=%"PRIu64
           " comb_cycles=%"PRIu64" comb_changed=%"PRIu64" ff_n=%"PRIu64
           " ff_runs=%"PRIu64" ff_cycles=%"PRIu64" ff_changed=%"PRIu64"\n",
           cl_assign.n, cl_assign.runs, cl_assign.cycles, cl_assign.changed,
           cl_connect.n, cl_connect.runs, cl_connect.cycles,
           cl_connect.changed, cl_comb.n, cl_comb.runs, cl_comb.cycles,
           cl_comb.changed, cl_ff.n, cl_ff.runs, cl_ff.cycles, cl_ff.changed);
   fprintf(out, "CENSUS-READS total=%"PRIu64" const=%"PRIu64
           " pconst_const=%"PRIu64" pconst_reads=%"PRIu64
           " partial_dead_cones=%u sidefx_roots=%u skips=%"PRIu64
           " samples=%"PRIu64"\n", tot_reads, const_reads, pc_const_reads,
           pc_reads, partial_dead_cones, nsidefx, mgr->n_ff_skips,
           mgr->n_ff_runs);
   fprintf(out, "CENSUS-PORTS local=%"PRIu64" visible=%"PRIu64" dead=%"PRIu64
           " const=%"PRIu64" expr_hidden=%"PRIu64" alias_hidden=%"PRIu64
           " other=%"PRIu64" disappear=%"PRIu64" dead_driven=%"PRIu64
           " p_alias=%"PRIu64" p_expr=%"PRIu64"\n",
           l_ports, p_vis, p_dead, p_const, p_expr_hidden, p_alias_hidden,
           p_other, p_disappear, p_unread_out, p_alias, p_expr);
   fprintf(out, "CENSUS-XMERGE cross_edges=%"PRIu64" cross_reader_runs=%"
           PRIu64" cross_writer_cycles=%"PRIu64" cross_marks=%"PRIu64
           " intra_edges=%"PRIu64" intra_reader_runs=%"PRIu64
           " intra_writer_cycles=%"PRIu64" ff_reader_edges=%"PRIu64
           " ff_reader_runs=%"PRIu64" ff_writer_cycles=%"PRIu64
           " groups=%"PRIu64" group_cones=%"PRIu64" max_chain=%"PRIu64
           " group_runs=%"PRIu64" group_cycles=%"PRIu64" saved_runs=%"PRIu64
           " saved_writer_cycles=%"PRIu64" dup_cands=%"PRIu64
           " dup_runs=%"PRIu64" dup_cycles=%"PRIu64"\n",
           x_edge_cross.n, x_edge_cross.runs, x_saved_cycles, x_marks,
           x_edge_intra.n, x_edge_intra.runs, x_edge_intra.cycles,
           x_edge_ffreader.n, x_edge_ffreader.runs, x_edge_ffreader.cycles,
           x_groups, x_group_cones, x_max_chain,
           x_group_runs, x_group_cycles, x_saved_runs, x_saved_cycles,
           dup_cand.n, dup_cand.runs, dup_cand.cycles);
   fprintf(out, "CENSUS-INLINE vis_insts=%"PRIu64" vis_runs=%"PRIu64
           " vis_cycles=%"PRIu64" vis_nodes_after=%"PRIu64
           " novis_insts=%"PRIu64" novis_runs=%"PRIu64" novis_cycles=%"
           PRIu64" novis_nodes_after=%"PRIu64" nodes_before=%"PRIu64
           " tot_runs=%"PRIu64" tot_cycles=%"PRIu64" hist50=%"PRIu64
           " hist300=%"PRIu64" hist2000=%"PRIu64" hist8000=%"PRIu64
           " histbig=%"PRIu64"\n", in_insts[0], in_runs[0], in_cycles[0],
           in_nodes_after[0], in_insts[1], in_runs[1], in_cycles[1],
           in_nodes_after[1], in_nodes_total, inst_runs_total,
           inst_cycles_total, hist[0], hist[1], hist[2], hist[3], hist[4]);
   fprintf(out, "CENSUS-VARIANT mods_multi=%"PRIu64" boring=%"PRIu64
           " uniform=%"PRIu64" varying=%"PRIu64" sigs=%"PRIu64
           " var_insts=%"PRIu64" var_runs=%"PRIu64" var_cycles=%"PRIu64
           " nonmajor_runs=%"PRIu64" nonmajor_cycles=%"PRIu64
           " uniform_runs=%"PRIu64" uniform_cycles=%"PRIu64"\n", v_mods,
           v_boring_all, v_uniform, v_varying, v_sigs, v_var_insts,
           v_var_runs, v_var_cycles, v_nonmajor_runs, v_nonmajor_cycles,
           v_ctx_runs, v_ctx_cycles);
   fprintf(out, "CENSUS-MEM arena_bytes=%"PRIu64" arena_hidden_bytes=%"PRIu64
           " arena_dead_bytes=%"PRIu64" arena_const_bytes=%"PRIu64
           " desc_bytes=%"PRIu64" sig_n=%"PRIu64" sig_bytes_est=%"PRIu64
           " sig_hidden_n=%"PRIu64" sig_hidden_bytes_est=%"PRIu64
           " sig_dead_bytes_est=%"PRIu64" sig_const_bytes_est=%"PRIu64
           " sig_mem_bytes_est=%"PRIu64" sig_hidden_mem_bytes_est=%"PRIu64
           " rss_new_kb=%ld rss_finish_kb=%ld rss_now_kb=%ld hwm_kb=%ld\n",
           arena_bytes, b_hidden, b_dead, b_const, desc_bytes,
           sig_n, sig_bytes, sig_hid_n, sig_hid_bytes, sig_dead_bytes,
           sig_const_bytes, sig_mem_bytes, sig_hid_mem_bytes, c->rss_new_kb, c->rss_fin_kb,
           census_rss_kb("VmRSS:"), census_rss_kb("VmHWM:"));

   // Modules by cycles (or by cones without run counts)
   unsigned *ord = xmalloc_array(MAX(nmod, 1), sizeof(unsigned));
   for (unsigned m = 0; m < nmod; m++)
      ord[m] = m;
   for (unsigned i = 1; i < nmod; i++) {
      const unsigned v = ord[i];
      unsigned j = i;
      for (; j > 0 && (mods[ord[j - 1]].cycles < mods[v].cycles
                       || (mods[ord[j - 1]].cycles == mods[v].cycles
                           && mods[ord[j - 1]].nodes < mods[v].nodes)); j--)
         ord[j] = ord[j - 1];
      ord[j] = v;
   }
   for (unsigned i = 0; i < MIN(nmod, 40u); i++) {
      const cen_mod_t *mo = &mods[ord[i]];
      fprintf(out, "CENSUS-MOD name=%s insts=%u nodes=%u known=%d ejected=%u"
              " runs=%"PRIu64" cycles=%"PRIu64" dead_cycles=%"PRIu64
              " const_cycles=%"PRIu64" pconst_cycles=%"PRIu64"\n", mo->name,
              mo->ninst, mo->nodes, mo->nodes_known, mo->nejected, mo->runs,
              mo->cycles, mo->dead_cycles, mo->const_cycles,
              mo->pconst_cycles);
   }
   // Per module totals as a sidecar for joining with a perf profile
   for (unsigned m = 0; m < nmod; m++) {
      const cen_mod_t *mo = &mods[m];
      if (mo->cycles == 0 && mo->runs == 0)
         continue;
      fprintf(out, "CENSUS-MODALL name=%s cycles=%"PRIu64" dead=%"PRIu64
              " const=%"PRIu64" pconst=%"PRIu64" runs=%"PRIu64"\n", mo->name,
              mo->cycles, mo->dead_cycles, mo->const_cycles,
              mo->pconst_cycles, mo->runs);
   }

   free(ord);
   free(mods);
   free(inst_mod);
   free(parent);
   free(is_top);
   free(rd_lo);
   free(wr_lo);
   ACLEAR(rd);
   ACLEAR(wr);
   free(nwr);
   free(nrd);
   free(wr1);
   free(rd1);
   free(nnames);
   free(nports);
   free(fdesc);
   free(vis);
   free(unconn);
   free(foreign);
   free(foreign_parent);
   free(ksrc);
   free(cnet);
   free(cnet_lo);
   free(ccone_lo);
   free(ccone);
   free(lnet);
   free(lcone);
   free(uf);
   free(in_xgroup);
   free(rd_counted);
   free(gsize);
   free(inl[0]);
   free(inl[1]);
   free(inst_runs);
   free(inst_cycles);
#undef CD
}
