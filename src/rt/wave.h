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
#include "option.h"

typedef enum {
   WAVE_FORMAT_FST,
   WAVE_FORMAT_VCD
} wave_format_t;

wave_dumper_t *wave_dumper_new(const char *file, const char *gtkw_file,
                               tree_t top, wave_format_t format);
void wave_dumper_free(wave_dumper_t *wd);
void wave_dumper_restart(wave_dumper_t *wd, rt_model_t *m, jit_t *jit);

// A net of an engine which is fed to the dump from the engine's own words
// (A and B, B is NULL for a two-state net) instead of through its kernel
// signal.  NULL when the dump or the signal does not allow it.  INIT_A and
// INIT_B are the words the dump holds for the net now
typedef struct _wave_direct wave_direct_t;

wave_direct_t *wave_direct_new(wave_dumper_t *wd, rt_signal_t *sig,
                               int32_t off, uint32_t width, const uint64_t *a,
                               const uint64_t *b, const uint64_t *init_a,
                               const uint64_t *init_b);
void wave_direct_queue(wave_direct_t *d);
bool wave_watch_is_dumper(const rt_watch_t *w);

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

// Whether --dump-arrays dumps an array of LENGTH elements in its first
// dimension and BITS bits in all (an include glob which names the array
// exactly dumps it whatever its size)
static inline bool wave_array_in_limits(uint64_t length, uint64_t bits)
{
   const int limit = opt_get_int(OPT_DUMP_ARRAYS);
   if (limit <= 0 || length > limit)
      return false;

   const size_t max_bits = opt_get_size(OPT_DUMP_ARRAYS_BITS);
   return max_bits == 0 || bits <= max_bits;
}

#endif  // _RT_WAVE_H
