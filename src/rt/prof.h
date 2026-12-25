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

#ifndef _RT_PROF_H
#define _RT_PROF_H

#include "prim.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
   PROF_KIND_VHDL,
   PROF_KIND_SV,
   PROF_KIND_SVCORE,
   PROF_KIND_SVSIM,
   PROF_KIND_ISLAND,
   PROF_KIND_SVA,
   PROF_KIND_RUNTIME,
   PROF_KIND_COUNT
} prof_kind_t;

extern bool rt_prof_enabled_flag;

static inline bool rt_prof_active(void)
{
   return rt_prof_enabled_flag;
}

void rt_prof_enable(const char *output_file);
void rt_prof_start(void);
void rt_prof_stop(void);
void rt_prof_report(void);
void rt_prof_register_code(uintptr_t start, uintptr_t end, const char *name,
                           const char *file, unsigned line, prof_kind_t kind);

#endif   // _RT_PROF_H
