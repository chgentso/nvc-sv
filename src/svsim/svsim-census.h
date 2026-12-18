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

#ifndef _SVSIM_CENSUS_H
#define _SVSIM_CENSUS_H

// Diagnostics for --sv-engine=fast: a census of what reduced visibility and
// whole-design optimisation could remove (plans/plan-visibility-wdo.md, S0).
// Nothing here changes the simulation.  NVC_SVSIM_CENSUS=1 prints the
// structural census when the manager is freed; =2 also counts cone calls,
// cycles and net changes while the design runs (cones then run one at a
// time, which is slower but evaluates the same values).

#include "prim.h"

// Level of NVC_SVSIM_CENSUS: 0 off, 1 structure, 2 structure and run counts
int svsim_census_level(void);

// What the lowering knows about a body and the run-time census cannot see:
// the IR size of each cone, in descriptor order, and the processes that
// stay in the kernel
void svsim_census_add_body(const char *name, uint32_t ncones,
                           const uint32_t *nodes, uint32_t nprocs,
                           uint32_t nejected);

// Lookup by descriptor module name; NULL unless the number of cones agrees
const uint32_t *svsim_census_body_nodes(const char *name, uint32_t ncones,
                                        uint32_t *nprocs, uint32_t *nejected);

#endif  // _SVSIM_CENSUS_H
