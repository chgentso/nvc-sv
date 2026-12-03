//
//  Copyright (C) 2023  Nick Gasson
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
#include "rt/model.h"
#include "rt/printer.h"
#include "rt/structs.h"
#include "type.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <stdlib.h>
#include <inttypes.h>
#include <string.h>

typedef void (*type_fn_t)(print_func_t *, const void *, size_t, print_flags_t);

typedef struct _print_func {
   printer_t    *printer;
   type_fn_t     typefn;
   char         *map;
   size_t        stride;
   print_func_t *elem;
   bool          vlog;
} print_func_t;

typedef struct _printer {
   hash_t     *typemap;
   text_buf_t *buf;
} printer_t;

static const char std_logic_map[] = "UX01ZWLH-";

static void begin_quote(print_func_t *f, print_flags_t flags, char enc)
{
   if (flags & PRINT_F_ENCODE)
      tb_append(f->printer->buf, enc);
   else
      tb_append(f->printer->buf, '"');
}

static void end_quote(print_func_t *f, print_flags_t flags)
{
   if (!(flags & PRINT_F_ENCODE))
      tb_append(f->printer->buf, '"');
}

static void int_printer(print_func_t *f, const void *data, size_t size,
                        print_flags_t flags)
{
   assert(size <= 8);
   assert(is_power_of_2(size));

   if (flags & PRINT_F_ENCODE)
      tb_append(f->printer->buf, 'i');

   const int radix = flags & PRINT_F_RADIX;

   if (radix == PRINT_F_HEX || radix == PRINT_F_BIN) {
      uint64_t wide = 0;
      switch (size) {
      case 1: wide = *(uint8_t *)data; break;
      case 2: wide = *(uint16_t *)data; break;
      case 4: wide = *(uint32_t *)data; break;
      case 8: wide = *(uint64_t *)data; break;
      }

      if (radix == PRINT_F_BIN) {
         for (int i = (size * 8) - 1; i >= 0; i--)
            tb_append(f->printer->buf, (wide & (UINT64_C(1) << i)) ? '1' : '0');
      }
      else
         tb_printf(f->printer->buf, "0x%"PRIx64, wide);
   }
   else {
      int64_t wide = 0;
      switch (size) {
      case 1: wide = *(int8_t *)data; break;
      case 2: wide = *(int16_t *)data; break;
      case 4: wide = *(int32_t *)data; break;
      case 8: wide = *(int64_t *)data; break;
      }

      tb_printf(f->printer->buf, "%"PRIi64, wide);
   }
}

static void std_logic_printer(print_func_t *f, const void *data, size_t size,
                              print_flags_t flags)
{
   assert(size == 1);
   if (flags & PRINT_F_ENCODE) {
      tb_append(f->printer->buf, 'l');
      tb_append(f->printer->buf, std_logic_map[*(uint8_t *)data]);
   }
   else {
      const char str[] = { '\'', std_logic_map[*(uint8_t *)data], '\'' };
      tb_catn(f->printer->buf, str, ARRAY_LEN(str));
   }
}

static void std_logic_vector_printer(print_func_t *f, const void *data,
                                     size_t size, print_flags_t flags)
{
   begin_quote(f, flags, 'L');

   for (int i = 0; i < size; i++) {
      const uint8_t bit = *((uint8_t *)data + i);
      assert(bit < ARRAY_LEN(std_logic_map));
      tb_append(f->printer->buf, std_logic_map[bit]);
   }

   end_quote(f, flags);
}

static void bit_printer(print_func_t *f, const void *data, size_t size,
                        print_flags_t flags)
{
   assert(size == 1);
   if (flags & PRINT_F_ENCODE) {
      tb_append(f->printer->buf, 'b');
      tb_append(f->printer->buf, *(uint8_t *)data ? '1' : '0');
   }
   else
      tb_cat(f->printer->buf, *(uint8_t *)data ? "'1'" : "'0'");
}

static void bit_vector_printer(print_func_t *f, const void *data,
                               size_t size, print_flags_t flags)
{
   begin_quote(f, flags, 'B');

   for (int i = 0; i < size; i++)
      tb_append(f->printer->buf, *((uint8_t *)data + i) ? '1' : '0');

   end_quote(f, flags);
}

static void physical_printer(print_func_t *f, const void *data, size_t size,
                             print_flags_t flags)
{
   if (flags & PRINT_F_ENCODE)
      tb_append(f->printer->buf, 'p');

   int_printer(f, data, size, 0);

   tb_append(f->printer->buf, ' ');
   tb_cat(f->printer->buf, f->map);
}

static void enum_printer(print_func_t *f, const void *data, size_t size,
                         print_flags_t flags)
{
   if (flags & PRINT_F_ENCODE)
      tb_append(f->printer->buf, 'e');

   assert(size == 1);
   const int lit = *(uint8_t *)data;
   tb_cat(f->printer->buf, f->map + lit * f->stride);
}

static void make_enum_map(print_func_t *f, type_t type)
{
   int stride = 0;

   const unsigned nlits = type_enum_literals(type);
   for (int i = 0; i < nlits; i++)
      stride = MAX(stride, ident_len(tree_ident(type_enum_literal(type, i))));

   f->stride = stride + 1;
   f->map = xcalloc_array(nlits, f->stride);

   for (int i = 0; i < nlits; i++) {
      ident_t id = tree_ident(type_enum_literal(type, i));
      memcpy(f->map + i*f->stride, istr(id), ident_len(id));
   }
}

static void enum_vector_printer(print_func_t *f, const void *data,
                                size_t size, print_flags_t flags)
{
   if (flags & PRINT_F_ENCODE)
      tb_append(f->printer->buf, 'E');

   flags &= ~PRINT_F_ENCODE;

   tb_append(f->printer->buf, '(');

   for (int i = 0; i < size; i++) {
      if (i > 0) tb_cat(f->printer->buf, ", ");
      (*f->elem->typefn)(f->elem, data + i, 1, flags);
   }

   tb_append(f->printer->buf, ')');
}

static void string_printer(print_func_t *f, const void *data,
                           size_t size, print_flags_t flags)
{
   bool allprint = true;
   for (int i = 0; i < size; i++)
      allprint &= isprint_iso88591(*((uint8_t *)data + i));

   if (allprint) {
      begin_quote(f, flags, 'S');

      for (int i = 0; i < size; i++)
         tb_append(f->printer->buf, *((uint8_t *)data + i));

      end_quote(f, flags);
   }
   else
      enum_vector_printer(f, data, size, flags);
}

static void verilog_printer(print_func_t *f, const void *data, size_t size,
                            print_flags_t flags)
{
   // Four-state value, one byte per bit with the most significant first:
   // 0, 1, z or x as in the waveform dumper
   static const char map[] = "01ZX";
   const uint8_t *bits = data;
   text_buf_t *tb = f->printer->buf;

   const int radix = flags & PRINT_F_RADIX;
   if (radix == PRINT_F_HEX) {
      tb_cat(tb, "0x");
      const size_t lead = size % 4;
      for (size_t i = 0; i < size; ) {
         const size_t n = (i == 0 && lead != 0) ? lead : 4;
         unsigned val = 0, nx = 0, nz = 0;
         for (size_t j = 0; j < n; j++) {
            const unsigned b = bits[i + j] & 3;
            val = (val << 1) | (b & 1);
            nz += (b == 2);
            nx += (b == 3);
         }
         if (nx > 0 || (nz > 0 && nz < n))
            tb_append(tb, 'X');
         else if (nz > 0)
            tb_append(tb, 'Z');
         else
            tb_append(tb, "0123456789ABCDEF"[val]);
         i += n;
      }
   }
   else {
      begin_quote(f, flags, 'L');
      for (size_t i = 0; i < size; i++)
         tb_append(tb, map[bits[i] & 3]);
      end_quote(f, flags);
   }
}

printer_t *printer_new(void)
{
   printer_t *p = xcalloc(sizeof(printer_t));
   p->typemap = hash_new(128);
   p->buf     = tb_new();

   return p;
}

void printer_free(printer_t *p)
{
   hash_iter_t it = HASH_BEGIN;
   const void *key;
   void *value;
   while (hash_iter(p->typemap, &it, &key, &value)) {
      print_func_t *f = value;
      free(f->map);
      free(f);
   }

   hash_free(p->typemap);
   tb_free(p->buf);
   free(p);
}

print_func_t *printer_for(printer_t *p, type_t type)
{
   print_func_t *f = hash_get(p->typemap, type);
   if (f != NULL)
      return f;

   type_t base = type_base_recur(type);
   if ((f = hash_get(p->typemap, base)) != NULL) {
      hash_put(p->typemap, type, f);
      return f;
   }

   f = xcalloc(sizeof(print_func_t));
   f->printer = p;

   switch (type_kind(base)) {
   case T_INTEGER:
      f->typefn = int_printer;
      break;
   case T_ENUM:
      switch (is_well_known(type_ident(base))) {
      case W_IEEE_LOGIC:
      case W_IEEE_ULOGIC:
         f->typefn = std_logic_printer;
         break;
      case W_STD_BIT:
         f->typefn = bit_printer;
         break;
      default:
         f->typefn = enum_printer;
         make_enum_map(f, type);
         break;
      }
      break;
   case T_PHYSICAL:
      f->typefn = physical_printer;
      f->map = xstrdup(istr(tree_ident(type_unit(base, 0))));
      break;
   case T_ARRAY:
      switch (is_well_known(type_ident(base))) {
      case W_IEEE_LOGIC_VECTOR:
      case W_IEEE_ULOGIC_VECTOR:
      case W_IEEE_UNSIGNED:
      case W_IEEE_SIGNED:
         f->typefn = std_logic_vector_printer;
         break;
      case W_STD_BIT_VECTOR:
         f->typefn = bit_vector_printer;
         break;
      case W_STD_STRING:
         f->typefn = string_printer;
         f->elem = printer_for(p, type_elem(base));
         break;
      default:
         {
            type_t elem = type_elem(type);
            if (type_is_enum(elem)) {
               f->typefn = enum_vector_printer;
               f->elem = printer_for(p, type_elem(base));
               break;
            }

            goto invalid;
         }
      }
      break;
   default:
      goto invalid;
   }

   hash_put(p->typemap, type, f);
   return f;

 invalid:
   free(f);
   return NULL;
}

print_func_t *printer_for_verilog(printer_t *p, vlog_node_t decl)
{
   print_func_t *f = hash_get(p->typemap, decl);
   if (f != NULL)
      return f;

   if (vlog_kind(decl) != V_VAR_DECL && vlog_kind(decl) != V_NET_DECL
       && vlog_kind(decl) != V_PORT_DECL)
      return NULL;

   vlog_node_t type = vlog_type(decl);
   if (vlog_kind(type) != V_DATA_TYPE)
      return NULL;

   switch (vlog_subkind(type)) {
   case DT_IMPLICIT:
   case DT_LOGIC:
   case DT_BIT:
   case DT_INTEGER:
      break;
   default:
      return NULL;
   }

   // Unpacked arrays have their dimensions on the declaration
   if (vlog_ranges(decl) > 0 || vlog_ranges(type) > 1)
      return NULL;

   f = xcalloc(sizeof(print_func_t));
   f->printer = p;
   f->typefn  = verilog_printer;
   f->vlog    = true;

   hash_put(p->typemap, decl, f);
   return f;
}

const char *print_signal(print_func_t *fn, rt_signal_t *s, print_flags_t flags)
{
   if (fn->vlog) {
      const size_t total = signal_expand_observed(s, NULL, 0);
      uint64_t *wide LOCAL = xmalloc_array(MAX(total, 1), sizeof(uint64_t));
      uint8_t *bits LOCAL = xmalloc(MAX(total, 1));
      signal_expand_observed(s, wide, total);
      for (size_t i = 0; i < total; i++)
         bits[i] = wide[i] & 3;

      tb_rewind(fn->printer->buf);
      verilog_printer(fn, bits, total, flags);
      return tb_get(fn->printer->buf);
   }

   tb_rewind(fn->printer->buf);
   (*fn->typefn)(fn, s->shared.data, s->shared.size, flags);
   return tb_get(fn->printer->buf);
}

const char *print_raw(print_func_t *fn, const void *data, size_t size,
                      print_flags_t flags)
{
   tb_rewind(fn->printer->buf);
   (*fn->typefn)(fn, data, size, flags);
   return tb_get(fn->printer->buf);
}
