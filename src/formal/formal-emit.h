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

#ifndef _FORMAL_FORMAL_EMIT_H
#define _FORMAL_FORMAL_EMIT_H

#include "util.h"

// Emit the analyzed design unit TOP from the work library as an RTLIL
// monitor module in OUT_PATH (or stdout if NULL or "-").
int formal_emit_rtlil(const char *out_path, const char *top_name);

// Emit a SystemVerilog binding/wrapper file (M5).
int formal_emit_sv(const char *out_path, const char *top_name);

#endif  // _FORMAL_FORMAL_EMIT_H
