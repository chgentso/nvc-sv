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

#include "util.h"
#include "hash.h"
#include "svsim/svsim-census.h"

#include <stdlib.h>
#include <string.h>

// Lowering-side facts for the run-time census.  The lowering and the run
// happen in one process (elab with -r, or reheat), so a table keyed by the
// descriptor module name carries them over.

typedef struct {
   uint32_t  ncones;
   uint32_t  nprocs;
   uint32_t  nejected;
   uint32_t *nodes;
} census_body_t;

static shash_t *census_bodies = NULL;

int svsim_census_level(void)
{
   static int level = -1;
   if (level < 0) {
      const char *env = getenv("NVC_SVSIM_CENSUS");
      level = (env == NULL || *env == '\0') ? 0 : atoi(env);
      if (level < 0)
         level = 0;
   }
   return level;
}

void svsim_census_add_body(const char *name, uint32_t ncones,
                           const uint32_t *nodes, uint32_t nprocs,
                           uint32_t nejected)
{
   if (svsim_census_level() == 0)
      return;

   if (census_bodies == NULL)
      census_bodies = shash_new(256);

   census_body_t *b = shash_get(census_bodies, name);
   if (b == NULL) {
      b = xcalloc(sizeof(census_body_t));
      shash_put(census_bodies, name, b);
   }
   else
      free(b->nodes);

   b->ncones   = ncones;
   b->nprocs   = nprocs;
   b->nejected = nejected;
   b->nodes    = xmalloc_array(MAX(ncones, 1), sizeof(uint32_t));
   if (ncones > 0)
      memcpy(b->nodes, nodes, ncones * sizeof(uint32_t));
}

const uint32_t *svsim_census_body_nodes(const char *name, uint32_t ncones,
                                        uint32_t *nprocs, uint32_t *nejected)
{
   const census_body_t *b =
      census_bodies != NULL ? shash_get(census_bodies, name) : NULL;
   if (b == NULL || b->ncones != ncones)
      return NULL;
   *nprocs = b->nprocs;
   *nejected = b->nejected;
   return b->nodes;
}
