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

#ifndef _VPI_PRIV_H
#define _VPI_PRIV_H

#define PLI_DLLISPEC

#include "prim.h"
#include "vpi/vpi_user.h"

#include <stdio.h>

const char *vpi_type_str(PLI_INT32 type);
const char *vpi_method_str(PLI_INT32 type);
const char *vpi_property_str(PLI_INT32 property);
const char *vpi_op_type_str(PLI_INT32 subtype);

__attribute__((format(printf, 3, 4)))
void vpi_error(PLI_INT32 sev, const loc_t *loc, const char *fmt, ...);

__attribute__((format(printf, 2, 3)))
void vpi_trace(const char *func, const char *fmt, ...);

void vpi_register_builtins(void);
void vpi_clear_error(void);
void vpi_format_number(int size, bool is_signed, const uint64_t *abits,
                       const uint64_t *bbits, s_vpi_value *val,
                       text_buf_t *tb);
void vpi_format_real(double value, s_vpi_value *val, text_buf_t *tb);

typedef struct _vpi_mem_bulk vpi_mem_bulk_t;

vpi_mem_bulk_t *vpi_mem_bulk_open(vpiHandle mem, int64_t *low, int64_t *high,
                                  int *width);
bool vpi_mem_bulk_write(vpi_mem_bulk_t *b, int64_t addr, const char *word,
                        bool binary);
void vpi_mem_bulk_close(vpi_mem_bulk_t *b);
bool vpi_mem_is_assoc(vpiHandle mem);
bool vpi_mem_is_sparse(vpiHandle mem);
bool vpi_mem_bounds64(vpiHandle mem, int64_t *left, int64_t *right);
bool vpi_mem_read_sparse(vpiHandle mem, int64_t addr, bool binary,
                         text_buf_t *tb);
bool vpi_mem_writemem_assoc(vpiHandle mem, FILE *f, bool binary,
                            bool has_start, int64_t start,
                            bool has_finish, int64_t finish);

#endif  // _VPI_PRIV_H
