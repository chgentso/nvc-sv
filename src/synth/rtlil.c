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

#include "synth/rtlil.h"
#include "hash.h"

#include <assert.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
   char    *name;
   bool     is_str;
   bool     is_bits;
   bool     is_bitstr;
   int64_t  ival;
   int      width;
   uint64_t bval;
   char    *sval;
   char    *bitstr;
} rtlil_param_t;

typedef struct {
   char       *port;
   rtlil_sig_t sig;
} rtlil_conn_t;

struct _rtlil_cell {
   rtlil_design_t *design;
   char          *type;
   char          *name;
   int            nparams;
   int            cap_params;
   rtlil_param_t *params;
   int            nconns;
   int            cap_conns;
   rtlil_conn_t  *conns;
   char          *src;
   rtlil_cell_t  *next;
};

struct _rtlil_wire {
   rtlil_design_t   *design;
   char             *name;
   char             *bind_expr;
   int               id;
   int               width;
   rtlil_port_dir_t  dir;
   bool              has_init;
   rtlil_sig_t       init;
   rtlil_wire_t     *next;
};

struct _rtlil_mod {
   rtlil_design_t *design;
   char           *name;
   rtlil_wire_t   *wires;
   rtlil_wire_t  **wtail;
   shash_t        *wire_map;
   rtlil_cell_t   *cells;
   rtlil_cell_t  **ctail;
   int             next_wire_id;
   int             next_auto_wire;
   int             next_auto_cell;
   rtlil_mod_t    *next;
};

struct _rtlil_design {
   mem_pool_t  *pool;
   rtlil_mod_t *mods;
   rtlil_mod_t **mtail;
   int          nmods;
   int          autoidx;
};

static char const_char(rtlil_const_t c);

static char *pool_strdup(rtlil_design_t *d, const char *s)
{
   size_t len = strlen(s);
   char *copy = pool_malloc(d->pool, len + 1);
   memcpy(copy, s, len + 1);
   return copy;
}

static char *pool_printf(rtlil_design_t *d, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   char *buf = NULL;
   if (vasprintf(&buf, fmt, ap) < 0)
      fatal("failed to format string");
   va_end(ap);

   char *copy = pool_strdup(d, buf);
   free(buf);
   return copy;
}

rtlil_design_t *rtlil_design_new(void)
{
   rtlil_design_t *d = xcalloc(sizeof(rtlil_design_t));
   d->pool = pool_new();
   d->mods = NULL;
   d->mtail = &d->mods;
   d->nmods = 0;
   d->autoidx = 1;
   return d;
}

void rtlil_design_free(rtlil_design_t *d)
{
   if (d == NULL)
      return;

   for (rtlil_mod_t *m = d->mods; m != NULL; m = m->next) {
      for (rtlil_cell_t *c = m->cells; c != NULL; c = c->next) {
         free(c->params);
         free(c->conns);
      }
      shash_free(m->wire_map);
   }

   pool_free(d->pool);
   free(d);
}

rtlil_mod_t *rtlil_add_module(rtlil_design_t *d, const char *name)
{
   assert(d != NULL);
   assert(name != NULL && name[0] != '\0');

   rtlil_mod_t *m = pool_calloc(d->pool, sizeof(rtlil_mod_t));
   m->design = d;
   m->name = pool_strdup(d, name);
   m->wires = NULL;
   m->wtail = &m->wires;
   m->wire_map = shash_new(64);
   m->cells = NULL;
   m->ctail = &m->cells;
   m->next_wire_id = 1;
   m->next_auto_wire = 1;
   m->next_auto_cell = 1;
   m->next = NULL;

   *(d->mtail) = m;
   d->mtail = &m->next;
   d->nmods++;

   return m;
}

rtlil_mod_t *rtlil_find_module(rtlil_design_t *d, const char *name)
{
   for (rtlil_mod_t *m = d->mods; m != NULL; m = m->next) {
      if (strcmp(m->name, name) == 0)
         return m;
   }
   return NULL;
}

int rtlil_module_count(const rtlil_design_t *d)
{
   return d->nmods;
}

rtlil_mod_t *rtlil_module_at(rtlil_design_t *d, int index)
{
   int i = 0;
   for (rtlil_mod_t *m = d->mods; m != NULL; m = m->next, i++) {
      if (i == index)
         return m;
   }
   return NULL;
}

const char *rtlil_module_name(const rtlil_mod_t *m)
{
   return m->name;
}

static rtlil_wire_t *find_wire_in(const rtlil_mod_t *m, const char *name)
{
   return shash_get(m->wire_map, name);
}

rtlil_wire_t *rtlil_add_wire(rtlil_mod_t *m, const char *name, int width,
                             rtlil_port_dir_t dir)
{
   assert(m != NULL);
   if (width <= 0)
      fatal("sorry, wire '%s' in module '%s' has non-positive width (%d) "
            "and is not synthesizable for formal",
            name != NULL ? name : "<auto>", m->name, width);

   rtlil_design_t *d = m->design;
   char *w_name;
   if (name == NULL) {
      do {
         w_name = pool_printf(d, "auto_w%d", m->next_auto_wire++);
      } while (find_wire_in(m, w_name) != NULL);
   }
   else {
      assert(name[0] != '\0');
      if (find_wire_in(m, name) != NULL)
         fatal("duplicate RTLIL wire '%s' in module '%s'", name, m->name);
      w_name = pool_strdup(d, name);
   }

   rtlil_wire_t *w = pool_calloc(d->pool, sizeof(rtlil_wire_t));
   w->design = d;
   w->name = w_name;
   w->id = m->next_wire_id++;
   w->width = width;
   w->dir = dir;
   w->has_init = false;
   w->init = (rtlil_sig_t){ 0, NULL };
   w->next = NULL;

   *(m->wtail) = w;
   m->wtail = &w->next;
   shash_put(m->wire_map, w->name, w);

   return w;
}

rtlil_wire_t *rtlil_find_wire(rtlil_mod_t *m, const char *name)
{
   return find_wire_in(m, name);
}

const char *rtlil_wire_name(const rtlil_wire_t *w)
{
   return w->name;
}

int rtlil_wire_width(const rtlil_wire_t *w)
{
   return w->width;
}

rtlil_port_dir_t rtlil_wire_dir(const rtlil_wire_t *w)
{
   return w->dir;
}

void rtlil_wire_set_bind_expr(rtlil_wire_t *w, const char *expr)
{
   assert(w != NULL);
   w->bind_expr = expr != NULL ? pool_strdup(w->design, expr) : NULL;
}

const char *rtlil_wire_bind_expr(const rtlil_wire_t *w)
{
   assert(w != NULL);
   return w->bind_expr;
}

int rtlil_wire_count(const rtlil_mod_t *m)
{
   int n = 0;
   for (const rtlil_wire_t *w = m->wires; w != NULL; w = w->next)
      n++;
   return n;
}

rtlil_wire_t *rtlil_wire_at(const rtlil_mod_t *m, int index)
{
   int i = 0;
   for (rtlil_wire_t *w = m->wires; w != NULL; w = w->next, i++)
      if (i == index)
         return w;
   return NULL;
}

void rtlil_wire_set_init(rtlil_wire_t *w, rtlil_sig_t init)
{
   assert(init.width == w->width);
   w->has_init = true;
   w->init = init;
}

static rtlil_bit_t const_bit(rtlil_const_t c)
{
   rtlil_bit_t b;
   b.is_const = true;
   b.wire = NULL;
   b.bit = 0;
   b.cval = c;
   return b;
}

static rtlil_bit_t wire_bit(rtlil_wire_t *w, int bit)
{
   rtlil_bit_t b;
   b.is_const = false;
   b.wire = w;
   b.bit = bit;
   b.cval = RTLIL_CONST_0;
   return b;
}

static rtlil_sig_t alloc_sig(rtlil_mod_t *m, int width)
{
   assert(width > 0);
   rtlil_sig_t s;
   s.width = width;
   s.bits = pool_malloc_array(m->design->pool, width, sizeof(rtlil_bit_t));
   return s;
}

rtlil_sig_t rtlil_sig_from_wire(rtlil_mod_t *m, rtlil_wire_t *w)
{
   rtlil_sig_t s = alloc_sig(m, w->width);
   for (int i = 0; i < w->width; i++)
      s.bits[i] = wire_bit(w, i);
   return s;
}

rtlil_sig_t rtlil_sig_const(rtlil_mod_t *m, int width, uint64_t value)
{
   rtlil_sig_t s = alloc_sig(m, width);
   for (int i = 0; i < width; i++) {
      bool one = i < 64 && ((value >> i) & 1);
      s.bits[i] = const_bit(one ? RTLIL_CONST_1 : RTLIL_CONST_0);
   }
   return s;
}

rtlil_sig_t rtlil_sig_const_bits(rtlil_mod_t *m, int width,
                                 const char *bits_msb)
{
   assert(bits_msb != NULL);
   rtlil_sig_t s = alloc_sig(m, width);
   int len = (int)strlen(bits_msb);

   for (int i = 0; i < width; i++) {
      int pos = len - 1 - i;
      char c = pos >= 0 ? bits_msb[pos] : '0';
      switch (c) {
      case '0': s.bits[i] = const_bit(RTLIL_CONST_0); break;
      case '1': s.bits[i] = const_bit(RTLIL_CONST_1); break;
      case 'x': case 'X': case '-': s.bits[i] = const_bit(RTLIL_CONST_X); break;
      case 'z': case 'Z': s.bits[i] = const_bit(RTLIL_CONST_Z); break;
      default:
         fatal("invalid constant bit '%c' in RTLIL signal", c);
      }
   }
   return s;
}

rtlil_sig_t rtlil_sig_zero(rtlil_mod_t *m, int width)
{
   return rtlil_sig_const(m, width, 0);
}

rtlil_sig_t rtlil_sig_one(rtlil_mod_t *m, int width)
{
   return rtlil_sig_const(m, width, 1);
}

rtlil_sig_t rtlil_sig_x(rtlil_mod_t *m, int width)
{
   rtlil_sig_t s = alloc_sig(m, width);
   for (int i = 0; i < width; i++)
      s.bits[i] = const_bit(RTLIL_CONST_X);
   return s;
}

rtlil_sig_t rtlil_sig_z(rtlil_mod_t *m, int width)
{
   rtlil_sig_t s = alloc_sig(m, width);
   for (int i = 0; i < width; i++)
      s.bits[i] = const_bit(RTLIL_CONST_Z);
   return s;
}

rtlil_sig_t rtlil_sig_slice(rtlil_mod_t *m, rtlil_sig_t s, int offset,
                            int width)
{
   assert(offset >= 0 && width > 0 && offset + width <= s.width);
   rtlil_sig_t r = alloc_sig(m, width);
   for (int i = 0; i < width; i++)
      r.bits[i] = s.bits[offset + i];
   return r;
}

rtlil_sig_t rtlil_sig_bit(rtlil_mod_t *m, rtlil_sig_t s, int index)
{
   return rtlil_sig_slice(m, s, index, 1);
}

rtlil_sig_t rtlil_sig_resize(rtlil_mod_t *m, rtlil_sig_t s, int width,
                             bool sign_extend)
{
   assert(width > 0);
   if (width == s.width)
      return s;

   rtlil_sig_t r = alloc_sig(m, width);
   int n = width < s.width ? width : s.width;
   for (int i = 0; i < n; i++)
      r.bits[i] = s.bits[i];

   if (width > s.width) {
      rtlil_bit_t fill = sign_extend ? s.bits[s.width - 1]
         : const_bit(RTLIL_CONST_0);
      for (int i = s.width; i < width; i++)
         r.bits[i] = fill;
   }
   return r;
}

rtlil_sig_t rtlil_sig_concat(rtlil_mod_t *m, const rtlil_sig_t *parts, int n)
{
   assert(n > 0);
   int total = 0;
   for (int i = 0; i < n; i++) {
      assert(parts[i].width > 0);
      total += parts[i].width;
   }

   rtlil_sig_t r = alloc_sig(m, total);
   int pos = 0;
   for (int i = n - 1; i >= 0; i--) {
      for (int j = 0; j < parts[i].width; j++)
         r.bits[pos++] = parts[i].bits[j];
   }
   return r;
}

rtlil_sig_t rtlil_sig_replicate(rtlil_mod_t *m, rtlil_sig_t s, int count)
{
   assert(count > 0);
   rtlil_sig_t r = alloc_sig(m, s.width * count);
   for (int i = 0; i < count; i++) {
      for (int j = 0; j < s.width; j++)
         r.bits[i * s.width + j] = s.bits[j];
   }
   return r;
}

rtlil_cell_t *rtlil_add_cell(rtlil_mod_t *m, const char *type,
                             const char *name)
{
   assert(m != NULL);
   assert(type != NULL && type[0] != '\0');

   rtlil_design_t *d = m->design;
   rtlil_cell_t *c = pool_calloc(d->pool, sizeof(rtlil_cell_t));
   c->design = d;

   if (type[0] == '$' || type[0] == '\\')
      c->type = pool_strdup(d, type);
   else
      c->type = pool_printf(d, "$%s", type);

   if (name == NULL)
      c->name = pool_printf(d, "auto_c%d", m->next_auto_cell++);
   else
      c->name = pool_strdup(d, name);

   c->next = NULL;
   *(m->ctail) = c;
   m->ctail = &c->next;

   return c;
}

static rtlil_param_t *add_param(rtlil_cell_t *c, const char *name)
{
   assert(c != NULL);
   assert(name != NULL && name[0] != '\0');

   if (c->nparams == c->cap_params) {
      int cap = c->cap_params ? c->cap_params * 2 : 8;
      rtlil_param_t *np = realloc(c->params, cap * sizeof(rtlil_param_t));
      if (np == NULL)
         fatal("out of memory");
      c->params = np;
      c->cap_params = cap;
   }

   rtlil_param_t *p = &c->params[c->nparams++];
   memset(p, 0, sizeof(*p));
   p->name = pool_strdup(c->design, name);
   return p;
}

rtlil_cell_t *rtlil_cell_param_int(rtlil_cell_t *c, const char *name,
                                   int64_t value)
{
   rtlil_param_t *p = add_param(c, name);
   p->ival = value;
   return c;
}

rtlil_cell_t *rtlil_cell_param_str(rtlil_cell_t *c, const char *name,
                                   const char *value)
{
   rtlil_param_t *p = add_param(c, name);
   p->is_str = true;
   p->sval = pool_strdup(c->design, value);
   return c;
}

rtlil_cell_t *rtlil_cell_param_bits(rtlil_cell_t *c, const char *name,
                                    int width, uint64_t value)
{
   rtlil_param_t *p = add_param(c, name);
   p->is_bits = true;
   p->width = width;
   p->bval = value;
   return c;
}

static void cell_param_const(rtlil_cell_t *c, const char *name,
                             rtlil_sig_t sig)
{
   rtlil_param_t *p = add_param(c, name);
   p->is_bitstr = true;
   p->width = sig.width;
   p->bitstr = pool_malloc(c->design->pool, sig.width + 1);

   for (int i = 0; i < sig.width; i++) {
      rtlil_bit_t b = sig.bits[sig.width - 1 - i];
      if (!b.is_const)
         fatal("RTLIL parameter '%s' must be constant", name);
      p->bitstr[i] = const_char(b.cval);
   }
   p->bitstr[sig.width] = '\0';
}

rtlil_cell_t *rtlil_cell_connect(rtlil_cell_t *c, const char *port,
                                 rtlil_sig_t sig)
{
   assert(c != NULL);
   assert(port != NULL && port[0] != '\0');
   assert(sig.width > 0);

   if (c->nconns == c->cap_conns) {
      int cap = c->cap_conns ? c->cap_conns * 2 : 8;
      rtlil_conn_t *nc = realloc(c->conns, cap * sizeof(rtlil_conn_t));
      if (nc == NULL)
         fatal("out of memory");
      c->conns = nc;
      c->cap_conns = cap;
   }

   rtlil_conn_t *k = &c->conns[c->nconns++];
   k->port = pool_strdup(c->design, port);
   k->sig = sig;
   return c;
}

rtlil_cell_t *rtlil_cell_set_src(rtlil_cell_t *c, const char *src)
{
   assert(c != NULL);
   if (src == NULL)
      c->src = NULL;
   else
      c->src = pool_strdup(c->design, src);
   return c;
}

rtlil_sig_t rtlil_unop(rtlil_mod_t *m, const char *type, rtlil_sig_t a,
                       int y_width, bool a_signed)
{
   assert(y_width > 0);
   rtlil_sig_t y = rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, y_width,
                                                         RTLIL_PORT_NONE));
   rtlil_cell_t *c = rtlil_add_cell(m, type, NULL);
   rtlil_cell_param_int(c, "A_SIGNED", a_signed ? 1 : 0);
   rtlil_cell_param_int(c, "A_WIDTH", a.width);
   rtlil_cell_param_int(c, "Y_WIDTH", y_width);
   rtlil_cell_connect(c, "A", a);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

rtlil_sig_t rtlil_binop(rtlil_mod_t *m, const char *type, rtlil_sig_t a,
                        rtlil_sig_t b, int y_width, bool a_signed,
                        bool b_signed)
{
   assert(y_width > 0);
   rtlil_sig_t y = rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, y_width,
                                                         RTLIL_PORT_NONE));
   rtlil_cell_t *c = rtlil_add_cell(m, type, NULL);
   rtlil_cell_param_int(c, "A_SIGNED", a_signed ? 1 : 0);
   rtlil_cell_param_int(c, "A_WIDTH", a.width);
   rtlil_cell_param_int(c, "B_SIGNED", b_signed ? 1 : 0);
   rtlil_cell_param_int(c, "B_WIDTH", b.width);
   rtlil_cell_param_int(c, "Y_WIDTH", y_width);
   rtlil_cell_connect(c, "A", a);
   rtlil_cell_connect(c, "B", b);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

rtlil_sig_t rtlil_not(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$not", a, a.width, false);
}

rtlil_sig_t rtlil_pos(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$pos", a, a.width, false);
}

rtlil_sig_t rtlil_neg(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$neg", a, a.width, false);
}

rtlil_sig_t rtlil_logic_not(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$logic_not", a, 1, false);
}

rtlil_sig_t rtlil_reduce_and(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$reduce_and", a, 1, false);
}

rtlil_sig_t rtlil_reduce_or(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$reduce_or", a, 1, false);
}

rtlil_sig_t rtlil_reduce_xor(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$reduce_xor", a, 1, false);
}

rtlil_sig_t rtlil_reduce_bool(rtlil_mod_t *m, rtlil_sig_t a)
{
   return rtlil_unop(m, "$reduce_bool", a, 1, false);
}

rtlil_sig_t rtlil_sig_bool(rtlil_mod_t *m, rtlil_sig_t s)
{
   if (s.width == 1)
      return s;
   return rtlil_reduce_bool(m, s);
}

#define WIDTH_MAX(a, b) ((a).width > (b).width ? (a).width : (b).width)

rtlil_sig_t rtlil_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$and", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$or", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_xor(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$xor", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_xnor(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$xnor", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_add(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$add", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_sub(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$sub", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_mul(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$mul", a, b, WIDTH_MAX(a, b), false, false);
}

rtlil_sig_t rtlil_shl(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$shl", a, b, a.width, false, false);
}

rtlil_sig_t rtlil_shr(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$shr", a, b, a.width, false, false);
}

rtlil_sig_t rtlil_sshl(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$sshl", a, b, a.width, true, false);
}

rtlil_sig_t rtlil_sshr(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$sshr", a, b, a.width, true, false);
}

static rtlil_sig_t compare(rtlil_mod_t *m, const char *type, rtlil_sig_t a,
                           rtlil_sig_t b)
{
   return rtlil_binop(m, type, a, b, 1, false, false);
}

rtlil_sig_t rtlil_eq(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$eq", a, b);
}

rtlil_sig_t rtlil_ne(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$ne", a, b);
}

rtlil_sig_t rtlil_eqx(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$eqx", a, b);
}

rtlil_sig_t rtlil_nex(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$nex", a, b);
}

rtlil_sig_t rtlil_lt(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$lt", a, b);
}

rtlil_sig_t rtlil_le(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$le", a, b);
}

rtlil_sig_t rtlil_gt(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$gt", a, b);
}

rtlil_sig_t rtlil_ge(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return compare(m, "$ge", a, b);
}

rtlil_sig_t rtlil_logic_and(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$logic_and", a, b, 1, false, false);
}

rtlil_sig_t rtlil_logic_or(rtlil_mod_t *m, rtlil_sig_t a, rtlil_sig_t b)
{
   return rtlil_binop(m, "$logic_or", a, b, 1, false, false);
}

rtlil_sig_t rtlil_mux(rtlil_mod_t *m, rtlil_sig_t sel, rtlil_sig_t when_true,
                      rtlil_sig_t when_false)
{
   assert(sel.width == 1);
   assert(when_true.width == when_false.width);
   int width = when_true.width;

   rtlil_sig_t y = rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, width,
                                                         RTLIL_PORT_NONE));
   rtlil_cell_t *c = rtlil_add_cell(m, "$mux", NULL);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_connect(c, "A", when_false);
   rtlil_cell_connect(c, "B", when_true);
   rtlil_cell_connect(c, "S", sel);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

rtlil_sig_t rtlil_pmux(rtlil_mod_t *m, rtlil_sig_t sel,
                       const rtlil_sig_t *cases, int ncases,
                       rtlil_sig_t default_sig)
{
   assert(ncases > 0);
   assert(sel.width == ncases);
   int width = default_sig.width;

   rtlil_sig_t y = rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, width,
                                                         RTLIL_PORT_NONE));
   rtlil_sig_t *bparts = xcalloc_array(ncases, sizeof(rtlil_sig_t));
   for (int i = 0; i < ncases; i++) {
      assert(cases[i].width == width);
      // Yosys $pmux selects B[i*WIDTH +: WIDTH] when S[i] is set; concat
      // places parts[0] in the MSBs and parts[ncases-1] in the LSBs.
      bparts[ncases - 1 - i] = cases[i];
   }
   rtlil_sig_t b = rtlil_sig_concat(m, bparts, ncases);
   free(bparts);

   rtlil_cell_t *c = rtlil_add_cell(m, "$pmux", NULL);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_param_int(c, "S_WIDTH", ncases);
   rtlil_cell_connect(c, "A", default_sig);
   rtlil_cell_connect(c, "B", b);
   rtlil_cell_connect(c, "S", sel);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

static rtlil_sig_t new_reg(rtlil_mod_t *m, int width)
{
   return rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, width,
                                                RTLIL_PORT_NONE));
}

rtlil_sig_t rtlil_dff(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                      rtlil_sig_t d, bool clk_polarity)
{
   assert(clk.width == 1);
   int width = d.width;
   rtlil_sig_t q = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$dff", name);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_param_bits(c, "CLK_POLARITY", 1, clk_polarity ? 1 : 0);
   rtlil_cell_connect(c, "CLK", clk);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

rtlil_sig_t rtlil_sdff(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                       rtlil_sig_t d, rtlil_sig_t srst, rtlil_sig_t srst_value,
                       bool clk_polarity, bool srst_polarity)
{
   assert(clk.width == 1 && srst.width == 1);
   int width = d.width;
   assert(srst_value.width == width);
   rtlil_sig_t q = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$sdff", name);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_param_bits(c, "CLK_POLARITY", 1, clk_polarity ? 1 : 0);
   rtlil_cell_param_bits(c, "SRST_POLARITY", 1, srst_polarity ? 1 : 0);
   cell_param_const(c, "SRST_VALUE", srst_value);
   rtlil_cell_connect(c, "CLK", clk);
   rtlil_cell_connect(c, "SRST", srst);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

rtlil_sig_t rtlil_adff(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                       rtlil_sig_t d, rtlil_sig_t arst, rtlil_sig_t arst_value,
                       bool clk_polarity, bool arst_polarity)
{
   assert(clk.width == 1 && arst.width == 1);
   int width = d.width;
   assert(arst_value.width == width);
   rtlil_sig_t q = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$adff", name);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_param_bits(c, "CLK_POLARITY", 1, clk_polarity ? 1 : 0);
   rtlil_cell_param_bits(c, "ARST_POLARITY", 1, arst_polarity ? 1 : 0);
   cell_param_const(c, "ARST_VALUE", arst_value);
   rtlil_cell_connect(c, "CLK", clk);
   rtlil_cell_connect(c, "ARST", arst);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

rtlil_sig_t rtlil_dffe(rtlil_mod_t *m, const char *name, rtlil_sig_t clk,
                       rtlil_sig_t en, rtlil_sig_t d, bool clk_polarity,
                       bool en_polarity)
{
   assert(clk.width == 1 && en.width == 1);
   int width = d.width;
   rtlil_sig_t q = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$dffe", name);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_param_bits(c, "CLK_POLARITY", 1, clk_polarity ? 1 : 0);
   rtlil_cell_param_bits(c, "EN_POLARITY", 1, en_polarity ? 1 : 0);
   rtlil_cell_connect(c, "CLK", clk);
   rtlil_cell_connect(c, "EN", en);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

rtlil_sig_t rtlil_ff(rtlil_mod_t *m, const char *name, rtlil_sig_t d)
{
   int width = d.width;
   rtlil_sig_t q = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$ff", name);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_connect(c, "D", d);
   rtlil_cell_connect(c, "Q", q);
   return q;
}

rtlil_sig_t rtlil_initstate(rtlil_mod_t *m)
{
   rtlil_sig_t y = new_reg(m, 1);
   rtlil_cell_t *c = rtlil_add_cell(m, "$initstate", NULL);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

rtlil_sig_t rtlil_anyseq(rtlil_mod_t *m, int width)
{
   assert(width > 0);
   rtlil_sig_t y = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$anyseq", NULL);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

rtlil_sig_t rtlil_anyconst(rtlil_mod_t *m, int width)
{
   assert(width > 0);
   rtlil_sig_t y = new_reg(m, width);
   rtlil_cell_t *c = rtlil_add_cell(m, "$anyconst", NULL);
   rtlil_cell_param_int(c, "WIDTH", width);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

static rtlil_cell_t *formal_cell(rtlil_mod_t *m, const char *type,
                                 const char *name, rtlil_sig_t a,
                                 rtlil_sig_t en)
{
   rtlil_sig_t ab = rtlil_sig_bool(m, a);
   rtlil_sig_t eb = rtlil_sig_bool(m, en);
   rtlil_cell_t *c = rtlil_add_cell(m, type, name);
   rtlil_cell_connect(c, "A", ab);
   rtlil_cell_connect(c, "EN", eb);
   return c;
}

rtlil_cell_t *rtlil_assert(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                           rtlil_sig_t en)
{
   return formal_cell(m, "$assert", name, a, en);
}

rtlil_cell_t *rtlil_assume(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                           rtlil_sig_t en)
{
   return formal_cell(m, "$assume", name, a, en);
}

rtlil_cell_t *rtlil_cover(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                          rtlil_sig_t en)
{
   return formal_cell(m, "$cover", name, a, en);
}

rtlil_cell_t *rtlil_fair(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                         rtlil_sig_t en)
{
   return formal_cell(m, "$fair", name, a, en);
}

rtlil_cell_t *rtlil_live(rtlil_mod_t *m, const char *name, rtlil_sig_t a,
                         rtlil_sig_t en)
{
   return formal_cell(m, "$live", name, a, en);
}

// Emitter

static void emit_const(FILE *out, int width, const char *bits_msb)
{
   fprintf(out, "%d'%s", width, bits_msb);
}

static void emit_bits_value(FILE *out, int width, uint64_t value)
{
   fprintf(out, "%d'", width);
   for (int i = width - 1; i >= 0; i--)
      fputc(i < 64 && ((value >> i) & 1) ? '1' : '0', out);
}

static char const_char(rtlil_const_t c)
{
   switch (c) {
   case RTLIL_CONST_0: return '0';
   case RTLIL_CONST_1: return '1';
   case RTLIL_CONST_X: return 'x';
   case RTLIL_CONST_Z: return 'z';
   }
   return 'x';
}

typedef struct {
   bool         is_wire;
   rtlil_wire_t *wire;
   int          msb;
   int          lsb;
   int          width;
   char         cbits[65];
} sig_chunk_t;

static void emit_chunk(FILE *out, const sig_chunk_t *ch)
{
   if (ch->is_wire) {
      fprintf(out, "\\%s", ch->wire->name);
      if (ch->width == ch->wire->width && ch->lsb == 0) {
         // Full wire reference
      }
      else if (ch->msb == ch->lsb)
         fprintf(out, " [%d]", ch->msb);
      else
         fprintf(out, " [%d:%d]", ch->msb, ch->lsb);
   }
   else {
      emit_const(out, ch->width, ch->cbits);
   }
}

static void emit_sig(FILE *out, rtlil_sig_t s)
{
   assert(s.width > 0);

   sig_chunk_t inline_chunks[128];
   sig_chunk_t *chunks = inline_chunks;
   int cap = 128;
   int nchunks = 0;
   int i = s.width - 1;
   while (i >= 0) {
      rtlil_bit_t b = s.bits[i];
      if (nchunks == cap) {
         int ncap = cap * 2;
         if (chunks == inline_chunks) {
            chunks = xmalloc_array(ncap, sizeof(sig_chunk_t));
            memcpy(chunks, inline_chunks, nchunks * sizeof(sig_chunk_t));
         }
         else
            chunks = xrealloc_array(chunks, ncap, sizeof(sig_chunk_t));
         cap = ncap;
      }

      sig_chunk_t *ch = &chunks[nchunks++];
      memset(ch, 0, sizeof(*ch));

      if (b.is_const) {
         ch->is_wire = false;
         int j = i;
         int n = 0;
         while (j >= 0 && s.bits[j].is_const && n < 64) {
            ch->cbits[n++] = const_char(s.bits[j].cval);
            j--;
         }
         ch->cbits[n] = '\0';
         ch->width = n;
         ch->msb = i;
         ch->lsb = j + 1;
         i = j;
      }
      else {
         ch->is_wire = true;
         ch->wire = b.wire;
         int j = i;
         while (j > 0 && !s.bits[j - 1].is_const
                && s.bits[j - 1].wire == b.wire
                && s.bits[j - 1].bit == s.bits[j].bit - 1)
            j--;
         ch->msb = s.bits[i].bit;
         ch->lsb = s.bits[j].bit;
         ch->width = i - j + 1;
         i = j - 1;
      }
   }

   if (nchunks == 1) {
      emit_chunk(out, &chunks[0]);
   }
   else {
      fputc('{', out);
      for (int k = 0; k < nchunks; k++) {
         fputc(' ', out);
         emit_chunk(out, &chunks[k]);
      }
      fputs(" }", out);
   }

   if (chunks != inline_chunks)
      free(chunks);
}

static void emit_param(FILE *out, const rtlil_param_t *p)
{
   fprintf(out, "    parameter \\%s ", p->name);
   if (p->is_str) {
      fputc('"', out);
      for (const char *s = p->sval; *s != '\0'; s++) {
         if (*s == '"' || *s == '\\')
            fputc('\\', out);
         if (*s == '\n')
            fputs("\\n", out);
         else
            fputc(*s, out);
      }
      fputc('"', out);
   }
   else if (p->is_bits) {
      emit_bits_value(out, p->width, p->bval);
   }
   else if (p->is_bitstr) {
      fprintf(out, "%d'%s", p->width, p->bitstr);
   }
   else {
      fprintf(out, "%" PRId64, p->ival);
   }
   fputc('\n', out);
}

static const char *port_dir_name(rtlil_port_dir_t dir)
{
   switch (dir) {
   case RTLIL_PORT_INPUT: return "input";
   case RTLIL_PORT_OUTPUT: return "output";
   case RTLIL_PORT_INOUT: return "inout";
   case RTLIL_PORT_NONE: return NULL;
   }
   return NULL;
}

void rtlil_write(const rtlil_design_t *d, FILE *out)
{
   assert(d != NULL && out != NULL);

   fprintf(out, "autoidx %d\n", d->autoidx);

   for (const rtlil_mod_t *m = d->mods; m != NULL; m = m->next) {
      fprintf(out, "module \\%s\n", m->name);

      for (const rtlil_wire_t *w = m->wires; w != NULL; w = w->next) {
         if (w->has_init) {
            fputs("  attribute \\init ", out);
            emit_sig(out, w->init);
            fputc('\n', out);
         }
         fputs("  wire", out);
         if (w->width != 1)
            fprintf(out, " width %d", w->width);
         const char *dir = port_dir_name(w->dir);
         if (dir != NULL)
            fprintf(out, " %s %d", dir, w->id);
         fprintf(out, " \\%s\n", w->name);
      }

      for (const rtlil_cell_t *c = m->cells; c != NULL; c = c->next) {
         if (c->src != NULL) {
            fprintf(out, "  attribute \\src \"");
            for (const char *s = c->src; *s != '\0'; s++) {
               if (*s == '"' || *s == '\\')
                  fputc('\\', out);
               fputc(*s, out);
            }
            fputs("\"\n", out);
         }
         fprintf(out, "  cell %s \\%s\n", c->type, c->name);
         for (int i = 0; i < c->nparams; i++)
            emit_param(out, &c->params[i]);
         for (int i = 0; i < c->nconns; i++) {
            fprintf(out, "    connect \\%s ", c->conns[i].port);
            emit_sig(out, c->conns[i].sig);
            fputc('\n', out);
         }
         fputs("  end\n", out);
      }

      fputs("end\n", out);
   }
}
