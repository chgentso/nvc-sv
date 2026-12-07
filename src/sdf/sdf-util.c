//
//  Copyright (C) 2024  Nick Gasson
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
#include "hash.h"
#include "sdf/sdf-util.h"

#include "ident.h"

#include <inttypes.h>
#include <stdlib.h>

sdf_file_t *sdf_file_new(int exp_hier_cells, int exp_wild_cells)
{
   sdf_file_t *sdf_file = xcalloc(sizeof(struct _sdf_file));

   sdf_file->hier_map = hash_new(exp_hier_cells);
   sdf_file->name_map = hash_new(exp_wild_cells);
   sdf_file->cond_map = hash_new(64);

   sdf_file->nports = sdf_file->nconds = 1;
   sdf_file->maxports = sdf_file->maxconds = 64;
   sdf_file->ports = xcalloc_array(64, sizeof(sdf_port_t));
   sdf_file->conds = xcalloc_array(64, sizeof(ident_t));

   sdf_file->port_hash_size = 1024;
   sdf_file->port_hash = xcalloc_array(1024, sizeof(uint32_t));

   return sdf_file;
}

void sdf_file_free(sdf_file_t *sdf_file)
{
   hash_free(sdf_file->cond_map);
   free(sdf_file->cells);
   free(sdf_file->recs);
   free(sdf_file->vals);
   free(sdf_file->ports);
   free(sdf_file->port_hash);
   free(sdf_file->conds);
   hash_free(sdf_file->name_map);
   hash_free(sdf_file->hier_map);

   free(sdf_file);
}

static void dump_port(const sdf_file_t *f, text_buf_t *tb, uint32_t idx)
{
   static const char *const edges[] = {
      "", "posedge ", "negedge ", "01 ", "10 ", "0z ", "z1 ", "1z ", "z0 "
   };

   if (idx == 0) {
      tb_cat(tb, "-");
      return;
   }

   const sdf_port_t *p = &(f->ports[idx]);
   tb_printf(tb, "%s%s", edges[p->edge], istr(p->name));
   if (p->lo >= 0 && p->hi == p->lo)
      tb_printf(tb, "[%d]", p->lo);
   else if (p->lo >= 0)
      tb_printf(tb, "[%d:%d]", p->lo, p->hi);
   if (p->cond != 0)
      tb_printf(tb, " ?(%s)", istr(f->conds[p->cond]));
}

void sdf_file_dump(const sdf_file_t *f, text_buf_t *tb)
{
   static const char *const kinds[] = {
      "IOPATH", "PORT", "INTERCONNECT", "NETDELAY", "DEVICE", "PATHPULSE",
      "PATHPULSEPERCENT",
   };
   static const char *const tkinds[] = {
      "SETUP", "HOLD", "SETUPHOLD", "RECOVERY", "REMOVAL", "RECREM", "SKEW",
      "BIDIRECTSKEW", "WIDTH", "PERIOD", "NOCHANGE",
   };

   for (unsigned i = 0; i < f->ncells; i++) {
      const sdf_cell_t *c = &(f->cells[i]);
      tb_printf(tb, "CELL %s %s\n", istr(c->celltype),
                c->instance ? istr(c->instance) : "-");

      for (unsigned j = 0; j < c->nrecs; j++) {
         const sdf_srec_t *r = &(f->recs[c->first + j]);

         tb_printf(tb, "  %s%s%s ",
                   r->kind == S_REC_TCHECK ? tkinds[r->tkind] : kinds[r->kind],
                   (r->flags & S_REC_F_INCREMENT) ? " INCR" : "",
                   (r->flags & S_REC_F_CONDELSE) ? " ELSE" : "");

         dump_port(f, tb, r->a);
         if (r->b != 0 || r->kind == S_REC_IOPATH
             || r->kind == S_REC_INTERCONNECT || r->kind == S_REC_TCHECK) {
            tb_cat(tb, " ");
            dump_port(f, tb, r->b);
         }

         if (r->cond != 0)
            tb_printf(tb, " COND(%s)", istr(f->conds[r->cond]));
         if (r->scond != 0)
            tb_printf(tb, " SCOND(%s)", istr(f->conds[r->scond]));
         if (r->ccond != 0)
            tb_printf(tb, " CCOND(%s)", istr(f->conds[r->ccond]));

         tb_cat(tb, " :");
         for (unsigned k = 0; k < r->nvals; k++) {
            if (r->present & (1 << k))
               tb_printf(tb, " %"PRIi64, f->vals[r->vals + k]);
            else
               tb_cat(tb, " -");
         }
         tb_cat(tb, "\n");
      }
   }
}
