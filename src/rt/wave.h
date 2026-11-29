//
//  Copyright (C) 2013-2024  Nick Gasson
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

#ifndef _RT_WAVE_H
#define _RT_WAVE_H

#include "prim.h"

typedef enum {
   WAVE_FORMAT_FST,
   WAVE_FORMAT_VCD
} wave_format_t;

wave_dumper_t *wave_dumper_new(const char *file, const char *gtkw_file,
                               tree_t top, wave_format_t format);
void wave_dumper_free(wave_dumper_t *wd);
void wave_dumper_restart(wave_dumper_t *wd, rt_model_t *m, jit_t *jit);

// Write a complete copy of an FST dump at most this often (wall clock
// seconds, checked at the end of each time step) so that it can be read
// while the simulation runs; a negative value turns this off
void wave_set_flush_interval(double seconds);

void wave_include_glob(const char *glob);
void wave_exclude_glob(const char *glob);
void wave_include_file(const char *base);

// The --include and --exclude globs and those of the include files
typedef void (*wave_glob_fn_t)(const char *glob, bool include, void *ctx);
void wave_glob_iter(wave_glob_fn_t fn, void *ctx);

#endif  // _RT_WAVE_H
