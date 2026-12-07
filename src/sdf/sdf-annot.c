//
//  Copyright (C) 2026 Nick Gasson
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
#include "array.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "sdf/sdf-annot.h"

#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
   sdf_inst_t  pub;           // Must be first
   ident_t     hier;
   unsigned    maxrecs;
   unsigned    nvals;
   unsigned    maxvals;
   sdf_rec_t  *recs;
   int64_t    *vals;
   bool        asked;
} annot_inst_t;

struct _sdf_annot {
   hash_t        *map;        // Instance name to annot_inst_t
   annot_inst_t **insts;      // In the order first added
   unsigned       ninsts;
   unsigned       maxinsts;
   unsigned       nqueries;
};

sdf_annot_t *sdf_annot_new(void)
{
   sdf_annot_t *a = xcalloc(sizeof(sdf_annot_t));
   a->map = hash_new(64);
   return a;
}

void sdf_annot_free(sdf_annot_t *a)
{
   if (a == NULL)
      return;

   for (unsigned i = 0; i < a->ninsts; i++) {
      free(a->insts[i]->recs);
      free(a->insts[i]->vals);
      free(a->insts[i]);
   }

   hash_free(a->map);
   free(a->insts);
   free(a);
}

static annot_inst_t *annot_find_or_add(sdf_annot_t *a, ident_t hier)
{
   annot_inst_t *ai = hash_get(a->map, hier);
   if (ai != NULL)
      return ai;

   ai = xcalloc(sizeof(annot_inst_t));
   ai->hier = hier;

   if (a->ninsts == a->maxinsts) {
      a->maxinsts = MAX(16, a->maxinsts * 2);
      a->insts = xrealloc_array(a->insts, a->maxinsts, sizeof(annot_inst_t *));
   }

   a->insts[a->ninsts++] = ai;
   hash_put(a->map, hier, ai);
   return ai;
}

static sdf_rec_t *annot_add_rec(annot_inst_t *ai, const sdf_rec_t *rec,
                                const int64_t *vals)
{
   if (ai->pub.nrecs == ai->maxrecs) {
      ai->maxrecs = MAX(4, ai->maxrecs * 2);
      ai->recs = xrealloc_array(ai->recs, ai->maxrecs, sizeof(sdf_rec_t));
   }

   if (ai->nvals + rec->nvals > ai->maxvals) {
      ai->maxvals = MAX(ai->maxvals * 2, ai->nvals + rec->nvals);
      ai->vals = xrealloc_array(ai->vals, ai->maxvals, sizeof(int64_t));
   }

   sdf_rec_t *r = &(ai->recs[ai->pub.nrecs++]);
   *r = *rec;
   r->vals = ai->nvals;

   memcpy(ai->vals + ai->nvals, vals, rec->nvals * sizeof(int64_t));
   ai->nvals += rec->nvals;

   ai->pub.recs = ai->recs;
   ai->pub.vals = ai->vals;
   return r;
}

static int64_t min_present(int64_t a, int64_t b)
{
   return a < b ? a : b;
}

static int64_t max_present(int64_t a, int64_t b)
{
   return a > b ? a : b;
}

bool sdf_expand_delvals(const int64_t *in, unsigned nin, unsigned present_in,
                        int64_t out[SDF_NVALS], uint16_t *present_out)
{
   // 1800-2017 Table 30-2 for the six known-state transitions: which of
   // the input values gives 01 10 0z z1 1z z0
   static const int8_t map[][6] = {
      [1] = { 0, 0, 0, 0, 0, 0 },
      [2] = { 0, 1, 0, 0, 1, 1 },
      [3] = { 0, 1, 2, 0, 2, 1 },
      [6] = { 0, 1, 2, 3, 4, 5 },
   };

   memset(out, 0, sizeof(int64_t) * SDF_NVALS);
   *present_out = 0;

   if (nin == 12) {
      for (int i = 0; i < SDF_NVALS; i++) {
         if (present_in & (1 << i)) {
            out[i] = in[i];
            *present_out |= 1 << i;
         }
      }
      return true;
   }
   else if (nin != 1 && nin != 2 && nin != 3 && nin != 6)
      return false;

   for (int i = 0; i < 6; i++) {
      const int from = map[nin][i];
      if (present_in & (1 << from)) {
         out[i] = in[from];
         *present_out |= 1 << i;
      }
   }

   // Table 30-3: to x as quickly as possible, from x as slowly as possible
   static const struct { int to, a, b; bool is_min; } xt[] = {
      { SDF_T_0X, SDF_T_0Z, SDF_T_01, true  },
      { SDF_T_1X, SDF_T_1Z, SDF_T_10, true  },
      { SDF_T_ZX, SDF_T_Z1, SDF_T_Z0, true  },
      { SDF_T_X0, SDF_T_Z0, SDF_T_10, false },
      { SDF_T_X1, SDF_T_Z1, SDF_T_01, false },
      { SDF_T_XZ, SDF_T_1Z, SDF_T_0Z, false },
   };

   const uint16_t known = *present_out;
   for (int i = 0; i < ARRAY_LEN(xt); i++) {
      const uint16_t need = (1 << xt[i].a) | (1 << xt[i].b);
      if ((known & need) != need)
         continue;

      out[xt[i].to] = xt[i].is_min
         ? min_present(out[xt[i].a], out[xt[i].b])
         : max_present(out[xt[i].a], out[xt[i].b]);
      *present_out |= 1 << xt[i].to;
   }

   return true;
}

typedef struct {
   const char *file;
   int         line;
   char       *tok[40];
   int         ntok;
} rec_line_t;

static bool rec_error(const rec_line_t *rl, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   char *msg = xvasprintf(fmt, ap);
   va_end(ap);

   errorf("%s:%d: %s", rl->file, rl->line, msg);
   free(msg);
   return false;
}

static bool rec_int(const rec_line_t *rl, int n, int64_t *out, bool *given)
{
   const char *s = rl->tok[n];
   if (given != NULL)
      *given = true;

   if (strcmp(s, "-") == 0) {
      if (given == NULL)
         return rec_error(rl, "expected an integer but have '-'");
      *given = false;
      *out = 0;
      return true;
   }

   char *end;
   errno = 0;
   const int64_t v = strtoll(s, &end, 10);
   if (end == s || *end != '\0' || errno != 0)
      return rec_error(rl, "invalid integer '%s'", s);

   *out = v;
   return true;
}

static bool rec_index(const rec_line_t *rl, int n, int32_t *out, bool minus)
{
   // An index, with -1 or '-' for none if MINUS is set
   int64_t v;
   if (minus && strcmp(rl->tok[n], "-") == 0)
      v = -1;
   else if (!rec_int(rl, n, &v, NULL))
      return false;

   if (v < (minus ? -1 : 0) || v > INT32_MAX)
      return rec_error(rl, "index %"PRIi64" out of range", v);

   *out = v;
   return true;
}

static bool rec_flag(const rec_line_t *rl, int n, sdf_rec_t *r, bool pulse)
{
   const char *s = rl->tok[n];
   if (strcmp(s, "A") == 0)
      return true;
   else if (strcmp(s, "I") == 0) {
      r->flags |= SDF_RF_INCREMENT;
      return true;
   }
   else if (pulse && strcmp(s, "%") == 0) {
      r->flags |= SDF_RF_PERCENT;
      return true;
   }

   return rec_error(rl, "expected %s but have '%s'",
                    pulse ? "A, I or %" : "A or I", s);
}

static bool rec_delvals(const rec_line_t *rl, int first, sdf_rec_t *r,
                        int64_t vals[SDF_NVALS])
{
   const int nin = rl->ntok - first;
   if (nin != 1 && nin != 2 && nin != 3 && nin != 6 && nin != 12)
      return rec_error(rl, "expected 1, 2, 3, 6 or 12 delay values but have "
                       "%d", nin);

   int64_t in[SDF_NVALS];
   unsigned present = 0;
   for (int i = 0; i < nin; i++) {
      bool given;
      if (!rec_int(rl, first + i, &in[i], &given))
         return false;
      else if (given)
         present |= 1 << i;
   }

   r->nvals = SDF_NVALS;
   return sdf_expand_delvals(in, nin, present, vals, &r->present);
}

static bool rec_need(const rec_line_t *rl, int min, int max)
{
   if (rl->ntok < min || rl->ntok > max)
      return rec_error(rl, "wrong number of fields for '%s'", rl->tok[0]);
   return true;
}

static bool rec_parse(const rec_line_t *rl, annot_inst_t *ai, sdf_rec_t *r,
                      int64_t vals[SDF_NVALS], bool *have_rec)
{
   *have_rec = true;
   memset(r, 0, sizeof(*r));
   r->dst_bit = r->src_bit = r->src_port_bit = -1;
   r->src_port = -1;

   switch (rl->tok[0][0]) {
   case 'P':
   case 'R':
      r->kind = rl->tok[0][0] == 'P' ? SDF_R_IOPATH : SDF_R_RETAIN;
      return rec_need(rl, 6, 5 + SDF_NVALS)
         && rec_index(rl, 1, &r->target, false)
         && rec_index(rl, 2, &r->dst_bit, true)
         && rec_index(rl, 3, &r->src_bit, true)
         && rec_flag(rl, 4, r, false)
         && rec_delvals(rl, 5, r, vals);

   case 'U':
      {
         r->kind = SDF_R_PULSE;
         r->nvals = 2;

         bool g0, g1;
         if (!(rec_need(rl, 5, 5)
               && rec_index(rl, 1, &r->target, false)
               && rec_flag(rl, 2, r, true)
               && rec_int(rl, 3, &vals[0], &g0)
               && rec_int(rl, 4, &vals[1], &g1)))
            return false;

         r->present = (g0 ? 1 : 0) | (g1 ? 2 : 0);
         return true;
      }

   case 'N':
      {
         r->kind = SDF_R_NET;
         if (!(rec_need(rl, 8, 7 + SDF_NVALS)
               && rec_index(rl, 1, &r->target, false)
               && rec_index(rl, 2, &r->dst_bit, true)
               && rec_index(rl, 4, &r->src_port, true)
               && rec_index(rl, 5, &r->src_port_bit, true)
               && rec_flag(rl, 6, r, false)
               && rec_delvals(rl, 7, r, vals)))
            return false;

         if (strcmp(rl->tok[3], "-") != 0)
            r->src_inst = ident_new(rl->tok[3]);
         return true;
      }

   case 'D':
      r->kind = SDF_R_DEVICE;
      return rec_need(rl, 4, 3 + SDF_NVALS)
         && rec_index(rl, 1, &r->target, true)
         && rec_flag(rl, 2, r, false)
         && rec_delvals(rl, 3, r, vals);

   case 'T':
      {
         r->kind = SDF_R_TCHECK;
         if (!(rec_need(rl, 4, 5)
               && rec_index(rl, 1, &r->target, false)
               && rec_flag(rl, 2, r, false)))
            return false;

         r->nvals = rl->ntok - 3;
         for (int i = 0; i < r->nvals; i++) {
            bool given;
            if (!rec_int(rl, 3 + i, &vals[i], &given))
               return false;
            else if (given)
               r->present |= 1 << i;
         }
         return true;
      }

   default:
      return rec_error(rl, "unknown record type '%s'", rl->tok[0]);
   }
}

bool sdf_annot_add_records(sdf_annot_t *a, const char *file)
{
   FILE *f = fopen(file, "r");
   if (f == NULL) {
      errorf("cannot open SDF records file %s: %s", file, strerror(errno));
      return false;
   }

   rec_line_t rl = { .file = file };
   annot_inst_t *cur = NULL;
   char *buf = NULL;
   size_t bufsz = 0;
   bool ok = true;

   while (ok && getline(&buf, &bufsz, f) != -1) {
      rl.line++;

      char *hash = strchr(buf, '#');
      if (hash != NULL)
         *hash = '\0';

      rl.ntok = 0;
      char *save = NULL;
      for (char *p = strtok_r(buf, " \t\r\n", &save); p != NULL;
           p = strtok_r(NULL, " \t\r\n", &save)) {
         if (rl.ntok == ARRAY_LEN(rl.tok)) {
            ok = rec_error(&rl, "too many fields");
            break;
         }
         rl.tok[rl.ntok++] = p;
      }

      if (!ok || rl.ntok == 0)
         continue;

      if (strcmp(rl.tok[0], "I") == 0) {
         if ((ok = rec_need(&rl, 2, 2)))
            cur = annot_find_or_add(a, ident_new(rl.tok[1]));
         continue;
      }
      else if (cur == NULL) {
         ok = rec_error(&rl, "record before the first 'I' line");
         continue;
      }

      sdf_rec_t rec;
      int64_t vals[SDF_NVALS];
      bool have;
      if ((ok = rec_parse(&rl, cur, &rec, vals, &have)) && have)
         annot_add_rec(cur, &rec, vals);
   }

   free(buf);
   fclose(f);
   return ok;
}

const sdf_inst_t *sdf_annot_instance(sdf_annot_t *a, ident_t hier,
                                     vlog_node_t module, vlog_node_t body)
{
   a->nqueries++;

   annot_inst_t *ai = hash_get(a->map, hier);
   if (ai == NULL || ai->pub.nrecs == 0)
      return NULL;

   ai->asked = true;
   return &(ai->pub);
}

bool sdf_annot_add_file(sdf_annot_t *a, const char *file, ident_t scope,
                        int mtm, const char *scale)
{
   errorf("reading SDF files is not yet implemented");
   return false;
}

static void dump_vals(text_buf_t *tb, const sdf_rec_t *r, const int64_t *vals)
{
   for (int i = 0; i < r->nvals; i++) {
      if (r->present & (1 << i))
         tb_printf(tb, " %"PRIi64, vals[i]);
      else
         tb_cat(tb, " -");
   }
}

static void dump_bit(text_buf_t *tb, int32_t bit)
{
   if (bit < 0)
      tb_cat(tb, " -");
   else
      tb_printf(tb, " %d", bit);
}

void sdf_annot_dump(sdf_annot_t *a, text_buf_t *tb)
{
   for (unsigned i = 0; i < a->ninsts; i++) {
      const annot_inst_t *ai = a->insts[i];
      if (ai->pub.nrecs == 0)
         continue;

      tb_printf(tb, "I %s\n", istr(ai->hier));

      for (unsigned j = 0; j < ai->pub.nrecs; j++) {
         const sdf_rec_t *r = &(ai->recs[j]);
         const int64_t *vals = ai->vals + r->vals;
         const char flag = r->flags & SDF_RF_INCREMENT ? 'I' : 'A';

         switch ((sdf_rkind_t)r->kind) {
         case SDF_R_IOPATH:
         case SDF_R_RETAIN:
            tb_printf(tb, "%c %d", r->kind == SDF_R_IOPATH ? 'P' : 'R',
                      r->target);
            dump_bit(tb, r->dst_bit);
            dump_bit(tb, r->src_bit);
            tb_printf(tb, " %c", flag);
            dump_vals(tb, r, vals);
            break;
         case SDF_R_PULSE:
            tb_printf(tb, "U %d %c", r->target,
                      r->flags & SDF_RF_PERCENT ? '%' : flag);
            dump_vals(tb, r, vals);
            break;
         case SDF_R_NET:
            tb_printf(tb, "N %d", r->target);
            dump_bit(tb, r->dst_bit);
            tb_printf(tb, " %s", r->src_inst ? istr(r->src_inst) : "-");
            dump_bit(tb, r->src_port);
            dump_bit(tb, r->src_port_bit);
            tb_printf(tb, " %c", flag);
            dump_vals(tb, r, vals);
            break;
         case SDF_R_DEVICE:
            tb_cat(tb, "D");
            dump_bit(tb, r->target);
            tb_printf(tb, " %c", flag);
            dump_vals(tb, r, vals);
            break;
         case SDF_R_TCHECK:
            tb_printf(tb, "T %d %c", r->target, flag);
            dump_vals(tb, r, vals);
            break;
         }

         tb_cat(tb, "\n");
      }
   }
}

void sdf_annot_finish(sdf_annot_t *a)
{
   if (a->nqueries == 0)
      return;

   unsigned unused = 0;
   for (unsigned i = 0; i < a->ninsts; i++) {
      if (a->insts[i]->pub.nrecs > 0 && !a->insts[i]->asked)
         unused++;
   }

   if (unused > 0)
      warnf("SDF annotation for %u instance%s did not match any instance in "
            "the design", unused, unused == 1 ? "" : "s");
}
