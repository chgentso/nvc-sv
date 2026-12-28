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

#ifndef _SVCORE_CORE_LOADER_H
#define _SVCORE_CORE_LOADER_H

#include <stddef.h>

typedef struct core_loader core_loader_t;

void core_loader_init_target(void);
core_loader_t *core_loader_new(void);
void *core_loader_load_obj(core_loader_t *ld, const char *name,
                           const void *obj_data, size_t obj_sz);
void core_loader_free(core_loader_t *ld);

#endif  // _SVCORE_CORE_LOADER_H
