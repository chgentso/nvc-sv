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

#include "util.h"
#include "array.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "option.h"
#include "scan.h"
#include "sdf/sdf-annot.h"
#include "sdf/sdf-phase.h"
#include "sdf/sdf-util.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <limits.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#define NO_FILE UINT16_MAX

typedef struct {
   uint16_t file;             // NO_FILE for records not from a file
   uint32_t srec;
   bool     applied;
} origin_t;

typedef struct {
   sdf_inst_t  pub;           // Must be first
   ident_t     hier;
   unsigned    maxrecs;
   unsigned    nvals;
   unsigned    maxvals;
   sdf_rec_t  *recs;
   int64_t    *vals;
   bool        asked;
   bool        resolved;      // Made from SDF files
   bool        consumed;      // The port stages of the instance were made
   // The SDF record each of recs was made from and whether it was applied
   origin_t   *origin;
   uint16_t    cur_file;
   uint32_t    cur_srec;
} annot_inst_t;

// A record of an SDF file that applies to an instance
typedef struct {
   uint16_t file;
   uint32_t cell, rec;
   int32_t  next;
} item_t;

typedef struct {
   int32_t head, tail;
   bool    asked;
} item_list_t;

typedef struct {
   sdf_file_t *sdf;
   ident_t     scope;
   uint8_t    *used;     // Records that matched something
   uint8_t    *applied;  // Records that had an effect or nothing to apply
   bool        cli;      // Named by --sdf: the scope must be in the design
   bool        seen;     // An instance at or below the scope was elaborated
   const char *spelled;  // Scope as written on the command line
   const char *name;     // File name
} annot_file_t;

typedef struct {
   unsigned    npaths, ntchecks;
   unsigned    ncalls;      // $sdf_annotate calls
   vlog_node_t *paths;
   vlog_node_t *tchecks;
} mod_info_t;

typedef enum {
   D_FILE, D_INSTANCE, D_CELLTYPE, D_NOPATH, D_NOCHECK, D_NOPORT, D_COND,
   D_NEG, D_UNSUP, D_NOAPPLY, D_TRUNC, D_NUM
} diag_class_t;

typedef struct {
   vlog_node_t   call;
   ident_t       hier;
   unsigned      call_idx;
   sdf_annot_t  *sub;
   sdf_patch_t  *patches;
   unsigned      npatches, maxpatches;
} late_call_t;

struct _sdf_annot {
   hash_t        *map;        // Instance name to annot_inst_t
   annot_inst_t **insts;      // In the order first added
   unsigned       ninsts;
   unsigned       maxinsts;
   unsigned       nqueries;

   annot_file_t  *files;
   unsigned       nfiles;
   item_t        *items;
   unsigned       nitems, maxitems;
   hash_t        *inst_lists;   // Instance name to item_list_t
   hash_t        *wild_lists;   // Cell type to item_list_t
   hash_t        *modinfo;      // Module body to mod_info_t
   item_list_t  **lists;
   unsigned       nlists, maxlists;

   late_call_t   *late_calls;
   unsigned       nlate, maxlate;
   hash_t        *late_map;     // V_SYS_TCALL to late_call_t*
   hash_t        *stage_uids;   // "hier#port_idx" to (uintptr_t)uid
   uint32_t       next_uid;

   bool           strict, no_calls;
   FILE          *log;
   char          *log_name;
   unsigned       ndiag[D_NUM];
   unsigned       nrecs_seen, nrecs_used, nrecs_unapplied;
   bool           reported;   // Elab said what it did with the records
   unsigned       nretain, nlabel, nenv, npulse_delval;
};

static sdf_annot_t *active_late_annot = NULL;

sdf_annot_t *sdf_annot_new(void)
{
   sdf_annot_t *a = xcalloc(sizeof(sdf_annot_t));
   a->map = hash_new(64);
   a->inst_lists = hash_new(64);
   a->wild_lists = hash_new(64);
   a->modinfo = hash_new(16);
   return a;
}

void sdf_annot_free(sdf_annot_t *a)
{
   if (a == NULL)
      return;

   for (unsigned i = 0; i < a->ninsts; i++) {
      free(a->insts[i]->recs);
      free(a->insts[i]->origin);
      free(a->insts[i]->vals);
      free(a->insts[i]);
   }

   for (unsigned i = 0; i < a->nfiles; i++) {
      sdf_file_free(a->files[i].sdf);
      free(a->files[i].used);
      free(a->files[i].applied);
      free((char *)a->files[i].name);
      free((char *)a->files[i].spelled);
   }

   for (unsigned i = 0; i < a->nlists; i++)
      free(a->lists[i]);

   for (unsigned i = 0; i < a->nlate; i++) {
      sdf_annot_free(a->late_calls[i].sub);
      free(a->late_calls[i].patches);
   }
   free(a->late_calls);
   if (a->late_map != NULL)
      hash_free(a->late_map);
   if (a->stage_uids != NULL)
      hash_free(a->stage_uids);
   if (active_late_annot == a)
      active_late_annot = NULL;

   // The module information is freed as it is not otherwise referenced
   hash_iter_t it = HASH_BEGIN;
   const void *key;
   void *value;
   while (hash_iter(a->modinfo, &it, &key, &value)) {
      mod_info_t *mi = value;
      free(mi->paths);
      free(mi->tchecks);
      free(mi);
   }

   if (a->log != NULL)
      fclose(a->log);
   free(a->log_name);

   hash_free(a->map);
   hash_free(a->inst_lists);
   hash_free(a->wild_lists);
   hash_free(a->modinfo);
   free(a->files);
   free(a->items);
   free(a->lists);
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
   ai->cur_file = NO_FILE;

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
      ai->origin = xrealloc_array(ai->origin, ai->maxrecs, sizeof(origin_t));
   }

   if (ai->nvals + rec->nvals > ai->maxvals) {
      ai->maxvals = MAX(ai->maxvals * 2, ai->nvals + rec->nvals);
      ai->vals = xrealloc_array(ai->vals, ai->maxvals, sizeof(int64_t));
   }

   ai->origin[ai->pub.nrecs] = (origin_t){ ai->cur_file, ai->cur_srec, false };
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

static bool rec_srcport(const rec_line_t *rl, int n, sdf_rec_t *r)
{
   // The port of the driver is a number or, for records made from a file,
   // a name
   const char *s = rl->tok[n];
   if (isalpha((unsigned char)s[0]) || s[0] == '_' || s[0] == '\\') {
      r->src_port_name = ident_new(s);
      return true;
   }

   return rec_index(rl, n, &r->src_port, true);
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
               && rec_srcport(rl, 4, r)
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
            if (r->src_port_name != NULL)
               tb_printf(tb, " %s", istr(r->src_port_name));
            else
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

static void open_log(sdf_annot_t *a, const char *log_file)
{
   // One log is written for the whole run: the first name given wins
   if (a->log != NULL) {
      if (strcmp(a->log_name, log_file))
         warnf("SDF log file %s ignored: the annotation log is written to %s",
               log_file, a->log_name);
      return;
   }

   a->log = fopen(log_file, "w");
   if (a->log == NULL)
      warnf("cannot open SDF log file %s: %s", log_file, strerror(errno));
   else
      a->log_name = xstrdup(log_file);
}

void sdf_annot_set_options(sdf_annot_t *a, bool strict, bool no_calls,
                           const char *log_file)
{
   a->strict   = strict;
   a->no_calls = no_calls;

   if (log_file != NULL)
      open_log(a, log_file);
}

//
// Diagnostics: the first few of each class go to the console, all of them
// to the log file, with a summary at the end
//

#define MAX_DIAG_SHOWN 10

static const char *const diag_names[D_NUM] = {
   "unreadable file", "instance not found", "cell type mismatch",
   "no matching path", "no matching timing check", "no matching port",
   "condition mismatch", "negative value", "unsupported construct",
   "matched but not applied", "truncated file",
};

static void annot_diag(sdf_annot_t *a, diag_class_t c, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   char *msg LOCAL = xvasprintf(fmt, ap);
   va_end(ap);

   const unsigned n = ++(a->ndiag[c]);

   if (a->log != NULL)
      fprintf(a->log, "%s: %s\n", a->strict ? "error" : "warning", msg);

   if (n <= MAX_DIAG_SHOWN) {
      if (a->strict)
         errorf("SDF: %s", msg);
      else
         warnf("SDF: %s", msg);
   }
}

//
// Reading and indexing the files
//

static ident_t full_name(ident_t scope, ident_t inst)
{
   return inst == NULL ? scope : ident_prefix(scope, inst, '.');
}

static ident_t owner_of_port(ident_t base, ident_t name)
{
   // The instance a port named relative to BASE belongs to
   return sdf_path_owner(base, name);
}

static ident_t last_component(ident_t name)
{
   return sdf_path_leaf(name);
}

static void list_push(sdf_annot_t *a, hash_t *h, ident_t key, unsigned file,
                      unsigned cell, unsigned rec)
{
   item_list_t *l = hash_get(h, key);
   if (l == NULL) {
      l = xcalloc(sizeof(item_list_t));
      l->head = l->tail = -1;
      hash_put(h, key, l);

      if (a->nlists == a->maxlists) {
         a->maxlists = MAX(64, a->maxlists * 2);
         a->lists = xrealloc_array(a->lists, a->maxlists,
                                   sizeof(item_list_t *));
      }
      a->lists[a->nlists++] = l;
   }

   if (a->nitems == a->maxitems) {
      a->maxitems = MAX(1024, a->maxitems * 2);
      a->items = xrealloc_array(a->items, a->maxitems, sizeof(item_t));
   }

   const int32_t idx = a->nitems++;
   a->items[idx] = (item_t){ file, cell, rec, -1 };

   if (l->tail >= 0)
      a->items[l->tail].next = idx;
   else
      l->head = idx;
   l->tail = idx;
}

static bool is_wildcard(ident_t inst)
{
   return inst != NULL && strcmp(istr(inst), "*") == 0;
}

static void index_file(sdf_annot_t *a, unsigned fi)
{
   const sdf_file_t *f = a->files[fi].sdf;
   const ident_t scope = a->files[fi].scope;

   for (unsigned ci = 0; ci < f->ncells; ci++) {
      const sdf_cell_t *c = &(f->cells[ci]);
      const bool wild = is_wildcard(c->instance);
      const ident_t base = wild ? scope : full_name(scope, c->instance);

      for (unsigned ri = c->first; ri < c->first + c->nrecs; ri++) {
         const sdf_srec_t *sr = &(f->recs[ri]);
         a->nrecs_seen++;

         if (wild) {
            list_push(a, a->wild_lists, c->celltype, fi, ci, ri);
            continue;
         }

         ident_t owner = base;
         switch (sr->kind) {
         case S_REC_INTERCONNECT:
            owner = owner_of_port(base, f->ports[sr->b].name);
            break;
         case S_REC_PORT:
         case S_REC_NETDELAY:
            owner = owner_of_port(base, f->ports[sr->a].name);
            break;
         }

         list_push(a, a->inst_lists, owner, fi, ci, ri);
      }
   }

   a->nretain += f->nretain;
   a->nlabel += f->nlabel;
   a->nenv += f->ntenv;
   a->npulse_delval += f->npulse_delval;
}

static bool annot_load(sdf_annot_t *a, const char *file, ident_t scope,
                       int mtm, const char *scale, int from, bool hard)
{
   if (access(file, R_OK) != 0) {
      if (hard)
         errorf("cannot read SDF file %s: %s", file, strerror(errno));
      else
         annot_diag(a, D_FILE, "cannot read SDF file %s: %s", file,
                    strerror(errno));
      return false;
   }

   if (mtm < 0) {
      // --delay uses 0 for typical and 1 for minimum
      const int sel = opt_get_int(OPT_DELAY_SELECT);
      mtm = sel == 0 ? 1 : sel == 1 ? 0 : 2;
   }

   // The scale_type of $sdf_annotate names the member of each triple the
   // scale factors apply to, by default the member that is selected
   if (from < 0)
      from = mtm;

   const sdf_flags_t spec =
      from == 0 ? S_F_MIN_VALUES : from == 2 ? S_F_MAX_VALUES : S_F_TYP_VALUES;

   const int base_errors = error_count();

   input_from_sdf_file(file);
   sdf_file_t *sdf = sdf_parse(file, spec);

   if (sdf == NULL || error_count() != base_errors) {
      if (sdf != NULL)
         sdf_file_free(sdf);
      if (!hard)
         annot_diag(a, D_FILE, "cannot read SDF file %s", file);
      return false;
   }

   if (sdf->eof_parens > 0)
      annot_diag(a, D_TRUNC, "unexpected end of file: %u closing "
                 "parenthes%s assumed", sdf->eof_parens,
                 sdf->eof_parens == 1 ? "is" : "es");

   if (scale != NULL) {
      // min:typ:max factors, of which the member that is used applies
      double factor[3] = { 1.0, 1.0, 1.0 };
      if (sscanf(scale, "%lf:%lf:%lf", &factor[0], &factor[1],
                 &factor[2]) != 3)
         annot_diag(a, D_UNSUP, "scale factors '%s' are not of the form "
                    "min:typ:max and are ignored", scale);
      else {
         const double k = factor[mtm];
         for (unsigned i = 0; i < sdf->nrecs; i++) {
            const sdf_srec_t *r = &(sdf->recs[i]);
            if (r->kind == S_REC_PATHPULSEP)
               continue;
            for (unsigned j = 0; j < r->nvals; j++)
               sdf->vals[r->vals + j] = llround(sdf->vals[r->vals + j] * k);
         }
      }
   }

   if (a->nfiles % 8 == 0)
      a->files = xrealloc_array(a->files, a->nfiles + 8, sizeof(annot_file_t));

   a->files[a->nfiles] = (annot_file_t){
      .sdf = sdf, .scope = scope, .used = xcalloc(sdf->nrecs + 1),
      .applied = xcalloc(sdf->nrecs + 1),
      .name = xstrdup(file)
   };
   index_file(a, a->nfiles++);
   return true;
}

bool sdf_annot_add_file(sdf_annot_t *a, const char *file, ident_t scope,
                        int mtm, const char *scale)
{
   assert(scope != NULL);
   return annot_load(a, file, scope, mtm, scale, -1, true);
}

//
// Information about a module taken from the Verilog tree
//

static void count_calls_cb(vlog_node_t v, void *ctx)
{
   if (vlog_ident(v) == ident_new("$sdf_annotate"))
      (*(unsigned *)ctx)++;
}

static mod_info_t *module_info(sdf_annot_t *a, vlog_node_t body)
{
   mod_info_t *mi = hash_get(a->modinfo, body);
   if (mi != NULL)
      return mi;

   mi = xcalloc(sizeof(mod_info_t));
   hash_put(a->modinfo, body, mi);

   vlog_visit_only(body, count_calls_cb, &mi->ncalls, V_SYS_TCALL);

   unsigned maxpaths = 0, maxchecks = 0;
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) != V_SPECIFY)
         continue;

      const int nspec = vlog_stmts(s);
      for (int j = 0; j < nspec; j++) {
         vlog_node_t p = vlog_stmt(s, j);
         if (vlog_kind(p) == V_PATH && !(vlog_subkind(p) & V_PATH_PULSE)) {
            if (mi->npaths == maxpaths) {
               maxpaths = MAX(8, maxpaths * 2);
               mi->paths = xrealloc_array(mi->paths, maxpaths,
                                          sizeof(vlog_node_t));
            }
            mi->paths[mi->npaths++] = p;
         }
         else if (vlog_kind(p) == V_TCHECK) {
            if (mi->ntchecks == maxchecks) {
               maxchecks = MAX(8, maxchecks * 2);
               mi->tchecks = xrealloc_array(mi->tchecks, maxchecks,
                                            sizeof(vlog_node_t));
            }
            mi->tchecks[mi->ntchecks++] = p;
         }
      }
   }

   return mi;
}

static int find_port(vlog_node_t body, ident_t name, unsigned *dir)
{
   const int nports = vlog_ports(body);
   for (int i = 0; i < nports; i++) {
      vlog_node_t pd = vlog_ref(vlog_port(body, i));
      if (vlog_ident(pd) == name) {
         *dir = vlog_subkind(pd);
         return i;
      }
   }

   return -1;
}

static ident_t term_root(vlog_node_t v, int *bit)
{
   *bit = -1;
   if (vlog_kind(v) == V_BIT_SELECT) {
      int64_t b;
      if (vlog_params(v) == 1 && vlog_get_const(vlog_param(v, 0), &b))
         *bit = b;
      v = vlog_value(v);
   }

   while (vlog_kind(v) == V_BIT_SELECT || vlog_kind(v) == V_PART_SELECT)
      v = vlog_value(v);

   return vlog_kind(v) == V_REF ? vlog_ident(v) : NULL;
}

static int sdf_bit(const sdf_port_t *p)
{
   return p->lo >= 0 && p->hi == p->lo ? p->lo : -1;
}

static bool term_matches(vlog_node_t term, const sdf_port_t *p)
{
   int bit;
   ident_t name = term_root(term, &bit);
   if (name == NULL || name != sdf_path_leaf(p->name))
      return false;

   const int sb = sdf_bit(p);
   return sb < 0 || bit < 0 || sb == bit;
}

static bool path_has_term(vlog_node_t path, bool outputs, const sdf_port_t *p)
{
   const int n = outputs ? vlog_decls(path) : vlog_params(path);
   for (int i = 0; i < n; i++) {
      if (term_matches(outputs ? vlog_decl(path, i) : vlog_param(path, i), p))
         return true;
   }

   return false;
}

static bool edge_ok(unsigned sdf_edge, unsigned vlog_edge)
{
   // vlog_edge is V_PATH_* or V_EVENT_*, which have the same order
   STATIC_ASSERT((int)V_PATH_LEVEL == (int)V_EVENT_LEVEL);
   STATIC_ASSERT((int)V_PATH_POSEDGE == (int)V_EVENT_POSEDGE);
   STATIC_ASSERT((int)V_PATH_NEGEDGE == (int)V_EVENT_NEGEDGE);
   STATIC_ASSERT((int)V_PATH_EDGE == (int)V_EVENT_EDGE);

   switch (sdf_edge) {
   case S_EDGE_NONE:
      return true;
   case S_EDGE_POSEDGE:
   case S_EDGE_01:
      return vlog_edge == V_PATH_POSEDGE || vlog_edge == V_PATH_EDGE;
   case S_EDGE_NEGEDGE:
   case S_EDGE_10:
      return vlog_edge == V_PATH_NEGEDGE || vlog_edge == V_PATH_EDGE;
   default:
      return vlog_edge == V_PATH_EDGE;
   }
}

//
// Conditions are compared as token text without parentheses
//

static bool vcond_text(vlog_node_t e, text_buf_t *tb)
{
   static const char *const bin[] = {
      [V_BINARY_OR] = "|", [V_BINARY_AND] = "&", [V_BINARY_PLUS] = "+",
      [V_BINARY_MINUS] = "-", [V_BINARY_TIMES] = "*", [V_BINARY_DIVIDE] = "/",
      [V_BINARY_MOD] = "%", [V_BINARY_LOG_EQ] = "==",
      [V_BINARY_LOG_NEQ] = "!=", [V_BINARY_CASE_EQ] = "===",
      [V_BINARY_CASE_NEQ] = "!==", [V_BINARY_LOG_OR] = "||",
      [V_BINARY_LOG_AND] = "&&", [V_BINARY_SHIFT_LL] = "<<",
      [V_BINARY_SHIFT_RL] = ">>", [V_BINARY_LT] = "<", [V_BINARY_GT] = ">",
      [V_BINARY_LEQ] = "<=", [V_BINARY_GEQ] = ">=", [V_BINARY_XOR] = "^",
      [V_BINARY_XNOR] = "^~",
   };
   static const char *const un[] = {
      [V_UNARY_BITNEG] = "!", [V_UNARY_NOT] = "!", [V_UNARY_NEG] = "-",
      [V_UNARY_IDENTITY] = "+", [V_UNARY_AND] = "&", [V_UNARY_OR] = "|",
      [V_UNARY_XOR] = "^", [V_UNARY_NAND] = "~&", [V_UNARY_NOR] = "~|",
      [V_UNARY_XNOR] = "^~",
   };

   if (tb_len(tb) > 0 && e != NULL)
      tb_cat(tb, " ");

   switch (vlog_kind(e)) {
   case V_REF:
      tb_cat(tb, istr(vlog_ident(e)));
      return true;
   case V_BIT_SELECT:
      {
         int64_t b;
         if (vlog_params(e) != 1 || !vlog_get_const(vlog_param(e, 0), &b)
             || vlog_kind(vlog_value(e)) != V_REF)
            return false;
         tb_printf(tb, "%s[%"PRIi64"]", istr(vlog_ident(vlog_value(e))), b);
         return true;
      }
   case V_NUMBER:
      {
         int64_t v;
         if (!vlog_get_const(e, &v))
            return false;
         tb_printf(tb, "%"PRIi64, v);
         return true;
      }
   case V_UNARY:
      {
         const unsigned k = vlog_subkind(e);
         if (k >= ARRAY_LEN(un) || un[k] == NULL)
            return false;
         tb_cat(tb, un[k]);
         return vcond_text(vlog_value(e), tb);
      }
   case V_BINARY:
      {
         const unsigned k = vlog_subkind(e);
         if (k >= ARRAY_LEN(bin) || bin[k] == NULL)
            return false;
         tb_cat(tb, "( ");
         if (!vcond_text(vlog_left(e), tb))
            return false;
         tb_cat(tb, " ");
         tb_cat(tb, bin[k]);
         if (!vcond_text(vlog_right(e), tb))
            return false;
         tb_cat(tb, " )");
         return true;
      }
   case V_COND_EXPR:
      {
         tb_cat(tb, "( ");
         if (!vcond_text(vlog_value(e), tb))
            return false;
         tb_cat(tb, " ?");
         if (!vcond_text(vlog_left(e), tb))
            return false;
         tb_cat(tb, " :");
         if (!vcond_text(vlog_right(e), tb))
            return false;
         tb_cat(tb, " )");
         return true;
      }
   default:
      return false;
   }
}

typedef struct {
   char **tok;
   int    n;
   int    pos;
} cond_cur_t;

static bool is_scalar_ident(const char *t)
{
   return t[0] != '\0' && t[0] != '(' && t[0] != ')'
      && !isdigit((unsigned char)t[0]) && t[0] != '!' && t[0] != '~'
      && strcmp(t, "&&") != 0 && strcmp(t, "||") != 0
      && strcmp(t, "==") != 0 && strcmp(t, "!=") != 0
      && strcmp(t, "===") != 0 && strcmp(t, "!==") != 0
      && strcmp(t, "?") != 0 && strcmp(t, ":") != 0;
}

static bool is_unary_op(const char *t)
{
   return strcmp(t, "!") == 0 || strcmp(t, "-") == 0 || strcmp(t, "+") == 0
      || strcmp(t, "&") == 0 || strcmp(t, "|") == 0 || strcmp(t, "^") == 0
      || strcmp(t, "~&") == 0 || strcmp(t, "~|") == 0 || strcmp(t, "^~") == 0;
}

static bool is_cmp_or_bit_op(const char *t)
{
   return strcmp(t, "==") == 0 || strcmp(t, "!=") == 0
      || strcmp(t, "===") == 0 || strcmp(t, "!==") == 0
      || strcmp(t, "<") == 0 || strcmp(t, ">") == 0
      || strcmp(t, "<=") == 0 || strcmp(t, ">=") == 0
      || strcmp(t, "&") == 0 || strcmp(t, "|") == 0
      || strcmp(t, "^") == 0 || strcmp(t, "^~") == 0
      || strcmp(t, "+") == 0 || strcmp(t, "-") == 0
      || strcmp(t, "*") == 0 || strcmp(t, "/") == 0
      || strcmp(t, "%") == 0 || strcmp(t, "<<") == 0
      || strcmp(t, ">>") == 0;
}

static char *parse_cond_ternary(cond_cur_t *c);

static char *parse_cond_unary(cond_cur_t *c)
{
   if (c->pos >= c->n)
      return NULL;

   const char *t = c->tok[c->pos];
   if (strcmp(t, "(") == 0) {
      c->pos++;
      char *inner = parse_cond_ternary(c);
      if (inner == NULL || c->pos >= c->n || strcmp(c->tok[c->pos], ")") != 0) {
         free(inner);
         return NULL;
      }
      c->pos++;
      return inner;
   }
   else if (is_unary_op(t) && c->pos + 1 < c->n) {
      c->pos++;
      char *rhs LOCAL = parse_cond_unary(c);
      return rhs != NULL ? xasprintf("%s %s", t, rhs) : NULL;
   }
   else if (strcmp(t, ")") == 0 || strcmp(t, "?") == 0 || strcmp(t, ":") == 0)
      return NULL;
   else {
      c->pos++;
      return xstrdup(t);
   }
}

static char *parse_cond_cmp(cond_cur_t *c)
{
   char *lhs = parse_cond_unary(c);
   if (lhs == NULL)
      return NULL;
   while (c->pos < c->n && is_cmp_or_bit_op(c->tok[c->pos])) {
      const char *op = c->tok[c->pos++];
      char *rhs = parse_cond_unary(c);
      if (rhs == NULL) {
         free(lhs);
         return NULL;
      }
      const bool eq_op = strcmp(op, "==") == 0 || strcmp(op, "===") == 0;
      const bool ne_op = strcmp(op, "!=") == 0 || strcmp(op, "!==") == 0;
      const bool zero = strcmp(rhs, "0") == 0;
      const bool one = strcmp(rhs, "1") == 0;
      if ((eq_op || ne_op) && (zero || one) && is_scalar_ident(lhs)) {
         char *next = (eq_op != one) ? xasprintf("! %s", lhs) : xstrdup(lhs);
         free(lhs);
         free(rhs);
         lhs = next;
      }
      else {
         char *next = xasprintf("( %s %s %s )", lhs, op, rhs);
         free(lhs);
         free(rhs);
         lhs = next;
      }
   }
   return lhs;
}

static char *parse_cond_and(cond_cur_t *c)
{
   char *lhs = parse_cond_cmp(c);
   if (lhs == NULL)
      return NULL;
   while (c->pos < c->n && strcmp(c->tok[c->pos], "&&") == 0) {
      c->pos++;
      char *rhs = parse_cond_cmp(c);
      if (rhs == NULL) {
         free(lhs);
         return NULL;
      }
      char *next = xasprintf("( %s && %s )", lhs, rhs);
      free(lhs);
      free(rhs);
      lhs = next;
   }
   return lhs;
}

static char *parse_cond_or(cond_cur_t *c)
{
   char *lhs = parse_cond_and(c);
   if (lhs == NULL)
      return NULL;
   while (c->pos < c->n && strcmp(c->tok[c->pos], "||") == 0) {
      c->pos++;
      char *rhs = parse_cond_and(c);
      if (rhs == NULL) {
         free(lhs);
         return NULL;
      }
      char *next = xasprintf("( %s || %s )", lhs, rhs);
      free(lhs);
      free(rhs);
      lhs = next;
   }
   return lhs;
}

static char *parse_cond_ternary(cond_cur_t *c)
{
   char *cond = parse_cond_or(c);
   if (cond == NULL)
      return NULL;
   if (c->pos < c->n && strcmp(c->tok[c->pos], "?") == 0) {
      c->pos++;
      char *lhs = parse_cond_ternary(c);
      if (lhs == NULL || c->pos >= c->n || strcmp(c->tok[c->pos], ":") != 0) {
         free(cond);
         free(lhs);
         return NULL;
      }
      c->pos++;
      char *rhs = parse_cond_ternary(c);
      if (rhs == NULL) {
         free(cond);
         free(lhs);
         return NULL;
      }
      char *next = xasprintf("( %s ? %s : %s )", cond, lhs, rhs);
      free(cond);
      free(lhs);
      free(rhs);
      return next;
   }
   return cond;
}

static char *cond_normalise(const char *text)
{
   // Canonicalise scalar comparisons and preserve explicit binary grouping
   char *copy LOCAL = xstrdup(text);
   int cap = 32;
   int n = 0;
   char **tok = xmalloc_array(cap, sizeof(char *));
   char *save = NULL;
   for (char *p = strtok_r(copy, " ", &save); p != NULL;
        p = strtok_r(NULL, " ", &save)) {
      if (n == cap) {
         cap *= 2;
         tok = xrealloc_array(tok, cap, sizeof(char *));
      }
      tok[n++] = p;
   }

   cond_cur_t cur = { .tok = tok, .n = n, .pos = 0 };
   char *res = parse_cond_ternary(&cur);
   free(tok);
   if (cur.pos != cur.n) {
      free(res);
      return NULL;
   }
   return res;
}

static bool cond_equal(vlog_node_t expr, ident_t sdf_text)
{
   text_buf_t *tb = tb_new();
   bool equal = false;
   if (expr != NULL && vcond_text(expr, tb)) {
      char *a LOCAL = cond_normalise(tb_get(tb));
      char *b LOCAL = cond_normalise(istr(sdf_text));
      equal = a != NULL && b != NULL && strcmp(a, b) == 0;
   }
   tb_free(tb);
   return equal;
}

//
// Resolving the records of an instance
//

typedef struct {
   sdf_annot_t      *annot;
   annot_inst_t     *ai;
   ident_t           hier;
   vlog_node_t       body;
   mod_info_t       *mi;
   const sdf_file_t *file;
   ident_t           libpfx;   // Leading component of HIER not in the SDF
   unsigned          used;
} resolve_t;

static void make_vals(resolve_t *rc, const sdf_srec_t *sr, sdf_rec_t *r,
                      int64_t out[SDF_NVALS], bool clamp_tcheck)
{
   const sdf_file_t *f = rc->file;
   int64_t in[SDF_NVALS];
   const unsigned n = MIN(sr->nvals, SDF_NVALS);

   for (unsigned i = 0; i < n; i++)
      in[i] = f->vals[sr->vals + i];

   const bool increment = !!(sr->flags & S_REC_F_INCREMENT);

   switch (r->kind) {
   case SDF_R_PULSE:
      out[0] = in[0];
      out[1] = n > 1 ? in[1] : in[0];
      r->nvals = 2;
      r->present = (sr->present & 1) ? ((sr->present & 2) || n == 1 ? 3 : 1)
         : (sr->present & 2) ? 2 : 0;
      break;
   case SDF_R_TCHECK:
      memcpy(out, in, n * sizeof(int64_t));
      r->nvals = n;
      r->present = sr->present;
      break;
   default:
      sdf_expand_delvals(in, n, sr->present, out, &r->present);
      r->nvals = SDF_NVALS;
      break;
   }

   const bool clamp = r->kind == SDF_R_TCHECK ? clamp_tcheck : !increment;
   bool negative = false;
   if (r->kind != SDF_R_PULSE && clamp) {
      for (unsigned i = 0; i < r->nvals; i++) {
         if ((r->present & (1 << i)) && out[i] < 0) {
            out[i] = 0;
            negative = true;
         }
      }
   }

   if (negative)
      annot_diag(rc->annot, D_NEG, "negative delay in instance %s is set to "
                 "zero", istr(rc->hier));

   if (increment)
      r->flags |= SDF_RF_INCREMENT;
}

static void emit(resolve_t *rc, const sdf_srec_t *sr, sdf_rec_t r,
                 bool clamp_tcheck)
{
   int64_t vals[SDF_NVALS];
   make_vals(rc, sr, &r, vals, clamp_tcheck);

   if (r.kind == SDF_R_NET) {
      // A net delay belongs to the module of its load and is rounded to
      // the time precision of that module
      const vlog_kind_t bk = vlog_kind(rc->body);
      const int64_t ival = bk == V_MODULE || bk == V_INST_BODY
         ? vlog_ival(rc->body) : 0;
      const unsigned log10 = VLOG_TIME_LOG10(ival);
      if (log10 > 0 && log10 != VLOG_TIME_UNSCALED) {
         for (unsigned i = 0; i < r.nvals; i++) {
            if (!(r.present & (1 << i)))
               continue;
            const int64_t mag = vals[i] < 0 ? -vals[i] : vals[i];
            const int64_t rnd = vlog_round_time(mag, log10);
            vals[i] = vals[i] < 0 ? -rnd : rnd;
         }
      }
   }

   if (r.kind == SDF_R_PULSE && (sr->kind == S_REC_PATHPULSEP))
      r.flags |= SDF_RF_PERCENT;

   annot_add_rec(rc->ai, &r, vals);
   rc->used++;
}

static sdf_rec_t new_rec(sdf_rkind_t kind)
{
   return (sdf_rec_t){
      .kind = kind, .dst_bit = -1, .src_bit = -1, .src_port = -1,
      .src_port_bit = -1,
   };
}

static const char *port_str(const sdf_file_t *f, uint32_t idx)
{
   // The result is valid until four more calls
   static char bufs[4][512];
   static unsigned next = 0;
   char *buf = bufs[next++ % 4];
   if (idx == 0)
      return "(all)";

   const sdf_port_t *p = &(f->ports[idx]);
   if (p->lo < 0)
      return istr(p->name);
   else if (p->lo == p->hi)
      checked_sprintf(buf, 512, "%s[%d]", istr(p->name), p->lo);
   else
      checked_sprintf(buf, 512, "%s[%d:%d]", istr(p->name), p->lo, p->hi);
   return buf;
}

static void resolve_paths(resolve_t *rc, const sdf_srec_t *sr, bool pulse)
{
   const sdf_file_t *f = rc->file;
   const sdf_port_t *src = sr->a ? &(f->ports[sr->a]) : NULL;
   const sdf_port_t *dst = sr->b ? &(f->ports[sr->b]) : NULL;
   const bool is_else = !!(sr->flags & S_REC_F_CONDELSE);

   unsigned nmatch = 0;
   bool ports_ok = false;

   for (unsigned n = 0; n < rc->mi->npaths; n++) {
      vlog_node_t p = rc->mi->paths[n];

      if (src != NULL && !path_has_term(p, false, src))
         continue;
      else if (dst != NULL && !path_has_term(p, true, dst))
         continue;

      ports_ok = true;

      const unsigned sub = vlog_subkind(p);
      if (src != NULL && !edge_ok(src->edge, sub & V_PATH_EDGE_MASK))
         continue;
      else if (is_else && !(sub & V_PATH_IFNONE))
         continue;
      else if (sr->cond != 0 && !(vlog_has_value(p)
                                  && cond_equal(vlog_value(p),
                                                f->conds[sr->cond])))
         continue;

      sdf_rec_t r = new_rec(pulse ? SDF_R_PULSE : SDF_R_IOPATH);
      r.target = n;
      if (!pulse) {
         r.dst_bit = sdf_bit(dst);
         r.src_bit = sdf_bit(src);
      }
      emit(rc, sr, r, true);
      nmatch++;
   }

   if (nmatch == 0 && (src != NULL || dst != NULL)) {
      if (ports_ok)
         annot_diag(rc->annot, D_COND, "no path from %s to %s in instance %s "
                    "has the edge or condition of the SDF entry",
                    port_str(f, sr->a), port_str(f, sr->b), istr(rc->hier));
      else
         annot_diag(rc->annot, D_NOPATH, "no module path from %s to %s in "
                    "instance %s", port_str(f, sr->a), port_str(f, sr->b),
                    istr(rc->hier));
   }
   else if (nmatch == 0 && pulse && rc->mi->npaths == 0)
      annot_diag(rc->annot, D_NOPATH, "no module paths in instance %s for "
                 "the pulse limits", istr(rc->hier));
}

static bool tcheck_edge_ok(unsigned sdf_edge, unsigned vlog_edge)
{
   // An edge on the SDF port matches the same edge of the event but not
   // edge, which is any of them, and a port without one matches every event
   // (IEEE 1800-2017 32.4.2)
   switch (sdf_edge) {
   case S_EDGE_NONE:
      return true;
   case S_EDGE_POSEDGE:
   case S_EDGE_01:
      return vlog_edge == V_EVENT_POSEDGE;
   case S_EDGE_NEGEDGE:
   case S_EDGE_10:
      return vlog_edge == V_EVENT_NEGEDGE;
   default:
      return vlog_edge == V_EVENT_EDGE;
   }
}

static bool event_ports_match(vlog_node_t ev, const sdf_file_t *f,
                              uint32_t pidx)
{
   // The signal and the edge of the SDF port are those of the event
   const sdf_port_t *p = &(f->ports[pidx]);

   vlog_node_t t = vlog_param(ev, 0);
   unsigned edge = V_EVENT_LEVEL;
   if (vlog_kind(t) == V_EVENT) {
      edge = vlog_subkind(t);
      t = vlog_value(t);
   }

   return term_matches(t, p) && tcheck_edge_ok(p->edge, edge);
}

static bool event_cond_matches(vlog_node_t ev, const sdf_file_t *f,
                               uint32_t pidx)
{
   // A COND on the SDF port is the &&& condition of the event, a port
   // without one matches events with and without a condition
   const sdf_port_t *p = &(f->ports[pidx]);
   if (p->cond == 0)
      return true;

   return vlog_params(ev) > 1 && cond_equal(vlog_param(ev, 1),
                                            f->conds[p->cond]);
}

static vlog_node_t event_cond(vlog_node_t ev)
{
   return vlog_params(ev) > 1 ? vlog_param(ev, 1) : NULL;
}

static bool tcheck_conds_match(vlog_node_t tc, const sdf_file_t *f,
                               const sdf_srec_t *sr)
{
   // SCOND and CCOND are the conditions of the timestamp event and of the
   // timecheck event of the check (SDF 3.0, IEEE 1800-2017 31.9.2): they
   // are compared with the timestamp_condition and timecheck_condition of
   // $setuphold and $recrem and with the &&& condition of the events that
   // are the timestamp and the timecheck of the other checks.  They are
   // not the conditions of the ports: those are matched with the &&&
   // condition of the event of the port.  An SDF check without SCOND or
   // CCOND annotates the checks whatever their conditions are (32.4.2).
   if (sr->scond == 0 && sr->ccond == 0)
      return true;

   vlog_node_t stamp, check;
   switch (vlog_subkind(tc)) {
   case V_TCHECK_SETUPHOLD:
   case V_TCHECK_RECREM:
      stamp = vlog_has_left(tc) ? vlog_left(tc) : NULL;
      check = vlog_has_right(tc) ? vlog_right(tc) : NULL;
      break;
   case V_TCHECK_WIDTH:
   case V_TCHECK_PERIOD:
      return true;
   default:
      {
         // $removal has the timestamp event second
         const int si = vlog_subkind(tc) == V_TCHECK_REMOVAL ? 1 : 0;
         stamp = event_cond(vlog_param(tc, si));
         check = event_cond(vlog_param(tc, 1 - si));
      }
      break;
   }

   return (sr->scond == 0 || cond_equal(stamp, f->conds[sr->scond]))
      && (sr->ccond == 0 || cond_equal(check, f->conds[sr->ccond]));
}

// One timing check an SDF record annotates (1800-2017 Table 32-2): the
// check, which of the SDF values go to which of its limits, and whether
// the limit may be negative
typedef struct {
   vlog_tcheck_kind_t kind;
   uint8_t            src, nsrc;   // First SDF value and how many
   uint8_t            dst, ndst;   // First limit of the record, how many
   bool               negok;
} tcheck_map_t;

static void emit_tcheck_vals(resolve_t *rc, const sdf_srec_t *sr,
                             unsigned target, const tcheck_map_t *m)
{
   const sdf_file_t *f = rc->file;

   sdf_rec_t r = new_rec(SDF_R_TCHECK);
   r.target = target;
   r.nvals  = m->ndst;

   int64_t vals[SDF_NVALS] = { 0 };
   bool negative = false;
   for (unsigned i = 0; i < m->nsrc; i++) {
      if (!(sr->present & (1 << (m->src + i))))
         continue;

      int64_t v = f->vals[sr->vals + m->src + i];
      if (v < 0 && !m->negok) {
         v = 0;
         negative = true;
      }

      vals[m->dst + i] = v;
      r.present |= 1 << (m->dst + i);
   }

   if (negative)
      annot_diag(rc->annot, D_NEG, "negative delay in instance %s is set to "
                 "zero", istr(rc->hier));

   if (sr->flags & S_REC_F_INCREMENT)
      r.flags |= SDF_RF_INCREMENT;

   annot_add_rec(rc->ai, &r, vals);
   rc->used++;
}

static void resolve_tcheck(resolve_t *rc, const sdf_srec_t *sr)
{
   const sdf_file_t *f = rc->file;

   // Table 32-2.  A limit is a number of the SDF value, setuphold and
   // recrem take both
   const tcheck_map_t *map;
   unsigned nmap;

   static const tcheck_map_t setup_m[] = {
      { V_TCHECK_SETUP, 0, 1, 0, 1, false },
      { V_TCHECK_SETUPHOLD, 0, 1, 0, 2, true },
   };
   static const tcheck_map_t hold_m[] = {
      { V_TCHECK_HOLD, 0, 1, 0, 1, false },
      { V_TCHECK_SETUPHOLD, 0, 1, 1, 2, true },
   };
   static const tcheck_map_t setuphold_m[] = {
      { V_TCHECK_SETUP, 0, 1, 0, 1, false },
      { V_TCHECK_HOLD, 1, 1, 0, 1, false },
      { V_TCHECK_SETUPHOLD, 0, 2, 0, 2, true },
   };
   static const tcheck_map_t recovery_m[] = {
      { V_TCHECK_RECOVERY, 0, 1, 0, 1, false },
      { V_TCHECK_RECREM, 0, 1, 0, 2, true },
   };
   static const tcheck_map_t removal_m[] = {
      { V_TCHECK_REMOVAL, 0, 1, 0, 1, false },
      { V_TCHECK_RECREM, 0, 1, 1, 2, true },
   };
   static const tcheck_map_t recrem_m[] = {
      { V_TCHECK_RECOVERY, 0, 1, 0, 1, false },
      { V_TCHECK_REMOVAL, 1, 1, 0, 1, false },
      { V_TCHECK_RECREM, 0, 2, 0, 2, true },
   };
   static const tcheck_map_t skew_m[] = {
      { V_TCHECK_SKEW, 0, 1, 0, 1, false },
   };
   static const tcheck_map_t width_m[] = {
      { V_TCHECK_WIDTH, 0, 1, 0, 1, false },
   };
   static const tcheck_map_t period_m[] = {
      { V_TCHECK_PERIOD, 0, 1, 0, 1, false },
   };

#define SET_MAP(m) do { map = m; nmap = ARRAY_LEN(m); } while (0)

   switch (sr->tkind) {
   case S_TCHECK_SETUP:     SET_MAP(setup_m); break;
   case S_TCHECK_HOLD:      SET_MAP(hold_m); break;
   case S_TCHECK_SETUPHOLD: SET_MAP(setuphold_m); break;
   case S_TCHECK_RECOVERY:  SET_MAP(recovery_m); break;
   case S_TCHECK_REMOVAL:   SET_MAP(removal_m); break;
   case S_TCHECK_RECREM:    SET_MAP(recrem_m); break;
   case S_TCHECK_SKEW:      SET_MAP(skew_m); break;
   case S_TCHECK_WIDTH:     SET_MAP(width_m); break;
   case S_TCHECK_PERIOD:    SET_MAP(period_m); break;
   default:
      annot_diag(rc->annot, D_UNSUP, "timing check annotation of %s in "
                 "instance %s is not supported: the limits are ignored",
                 sr->tkind == S_TCHECK_BIDIRSKEW ? "BIDIRECTSKEW"
                 : "NOCHANGE", istr(rc->hier));
      return;
   }

#undef SET_MAP

   unsigned nmatch = 0;
   bool ports_ok = false;

   for (unsigned n = 0; n < rc->mi->ntchecks; n++) {
      vlog_node_t tc = rc->mi->tchecks[n];

      const tcheck_map_t *m = NULL;
      for (unsigned i = 0; i < nmap; i++) {
         if (vlog_subkind(tc) == map[i].kind)
            m = &(map[i]);
      }

      if (m == NULL)
         continue;

      const vlog_tcheck_kind_t kind = vlog_subkind(tc);
      if (kind == V_TCHECK_WIDTH || kind == V_TCHECK_PERIOD) {
         // The one event, SDF names a single port
         vlog_node_t ev = vlog_param(tc, 0);
         if (!event_ports_match(ev, f, sr->a))
            continue;

         ports_ok = true;
         if (!event_cond_matches(ev, f, sr->a))
            continue;
      }
      else {
         // SDF names the data event first and then the reference event.
         // $setup does the same, the others are reference then data.
         const int data = kind == V_TCHECK_SETUP ? 0 : 1;
         vlog_node_t ev_a = vlog_param(tc, data);
         vlog_node_t ev_b = vlog_param(tc, 1 - data);
         if (!event_ports_match(ev_a, f, sr->a)
             || !event_ports_match(ev_b, f, sr->b))
            continue;

         ports_ok = true;
         if (!event_cond_matches(ev_a, f, sr->a)
             || !event_cond_matches(ev_b, f, sr->b)
             || !tcheck_conds_match(tc, f, sr))
            continue;
      }

      emit_tcheck_vals(rc, sr, n, m);
      nmatch++;
   }

   if (nmatch == 0 && ports_ok)
      annot_diag(rc->annot, D_COND, "no timing check in instance %s has the "
                 "condition of the SDF check on %s and %s", istr(rc->hier),
                 port_str(f, sr->a), port_str(f, sr->b));
   else if (nmatch == 0)
      annot_diag(rc->annot, D_NOCHECK, "no timing check in instance %s "
                 "matches the SDF check on %s and %s", istr(rc->hier),
                 port_str(f, sr->a), port_str(f, sr->b));
}

static int input_port(resolve_t *rc, const sdf_port_t *p, bool load,
                      bool allow_output, const char *what)
{
   unsigned dir = 0;
   const int idx = find_port(rc->body, last_component(p->name), &dir);
   if (idx < 0 || (load && !allow_output && dir == V_PORT_OUTPUT)) {
      annot_diag(rc->annot, D_NOPORT, "%s %s: no input port %s in instance %s",
                 what, istr(p->name), istr(last_component(p->name)),
                 istr(rc->hier));
      return -1;
   }

   return idx;
}

static void resolve_rec(resolve_t *rc, const sdf_srec_t *sr, ident_t base)
{
   const sdf_file_t *f = rc->file;

   switch (sr->kind) {
   case S_REC_IOPATH:
      resolve_paths(rc, sr, false);
      break;

   case S_REC_PATHPULSE:
   case S_REC_PATHPULSEP:
      resolve_paths(rc, sr, true);
      break;

   case S_REC_TCHECK:
      resolve_tcheck(rc, sr);
      break;

   case S_REC_PORT:
   case S_REC_NETDELAY:
   case S_REC_INTERCONNECT:
      {
         const bool ic = sr->kind == S_REC_INTERCONNECT;
         const sdf_port_t *load = &(f->ports[ic ? sr->b : sr->a]);
         const bool allow_output = ic && sdf_path_is_single(load->name);

         const int idx = input_port(rc, load, true, allow_output,
                                    ic ? "INTERCONNECT to"
                                    : sr->kind == S_REC_PORT ? "PORT"
                                    : "NETDELAY");
         if (idx < 0)
            break;

         sdf_rec_t r = new_rec(SDF_R_NET);
         r.target = idx;
         r.dst_bit = sdf_bit(load);

         if (ic) {
            const sdf_port_t *src = &(f->ports[sr->a]);
            r.src_inst = owner_of_port(base, src->name);
            if (rc->libpfx != NULL)
               r.src_inst = ident_prefix(rc->libpfx, r.src_inst, '.');
            r.src_port_name = last_component(src->name);
            r.src_port_bit = sdf_bit(src);
         }

         emit(rc, sr, r, true);
      }
      break;

   case S_REC_DEVICE:
      {
         sdf_rec_t r = new_rec(SDF_R_DEVICE);
         r.target = -1;

         if (sr->a != 0) {
            unsigned dir;
            const sdf_port_t *p = &(f->ports[sr->a]);
            r.target = find_port(rc->body, last_component(p->name), &dir);
            if (r.target < 0) {
               annot_diag(rc->annot, D_NOPORT, "DEVICE %s: no port %s in "
                          "instance %s", istr(p->name),
                          istr(last_component(p->name)), istr(rc->hier));
               break;
            }
         }

         emit(rc, sr, r, true);
      }
      break;
   }
}

static bool owns_record(const sdf_file_t *f, const sdf_srec_t *sr)
{
   // The record is about the instance of its cell and not another one
   switch (sr->kind) {
   case S_REC_INTERCONNECT:
      return false;
   case S_REC_PORT:
   case S_REC_NETDELAY:
      return sdf_path_is_single(f->ports[sr->a].name);
   default:
      return true;
   }
}

static int item_cmp(const void *a, const void *b)
{
   const item_t *x = a, *y = b;
   if (x->file != y->file)
      return x->file < y->file ? -1 : 1;
   else if (x->rec != y->rec)
      return x->rec < y->rec ? -1 : 1;
   else
      return 0;
}

static bool in_scope(ident_t hier, ident_t scope)
{
   return sdf_path_is_prefix(scope, hier);
}

static const sdf_inst_t *resolve_instance(sdf_annot_t *a, annot_inst_t *ai,
                                          ident_t hier, vlog_node_t body)
{
   ai->resolved = true;

   // The module is named by the original spelling, library prefix aside
   const char *full = istr(vlog_has_ident2(body) ? vlog_ident2(body)
                           : vlog_ident(body));
   const char *dot = strrchr(full, '.');
   ident_t names[2] = { ident_new(full), dot ? ident_new(dot + 1) : NULL };

   // Gather the items: explicit ones then those of wildcard cells
   item_t *tmp = NULL;
   unsigned ntmp = 0, maxtmp = 0;

   // The elaborated names start with the library: SDF names do not
   const char *hs = istr(hier), *hdot = sdf_path_first_sep(hs);
   ident_t short_hier = hdot ? ident_new(hdot + 1) : NULL;
   ident_t libpfx = NULL;

   item_list_t *own = hash_get(a->inst_lists, hier);
   if (own == NULL && short_hier != NULL) {
      own = hash_get(a->inst_lists, short_hier);
      if (own != NULL)
         libpfx = ident_new_n(hs, hdot - hs);
   }

   if (own != NULL)
      own->asked = true;

   for (int pass = 0; pass < 3; pass++) {
      item_list_t *l = pass == 0 ? own
         : names[pass - 1] != NULL ? hash_get(a->wild_lists, names[pass - 1])
         : NULL;

      if (l == NULL)
         continue;

      for (int32_t i = l->head; i >= 0; i = a->items[i].next) {
         const item_t *it = &(a->items[i]);
         if (pass > 0) {
            const ident_t scope = a->files[it->file].scope;
            if (in_scope(hier, scope))
               ;
            else if (short_hier != NULL && in_scope(short_hier, scope))
               libpfx = ident_new_n(hs, hdot - hs);
            else
               continue;
         }

         if (ntmp == maxtmp) {
            maxtmp = MAX(16, maxtmp * 2);
            tmp = xrealloc_array(tmp, maxtmp, sizeof(item_t));
         }
         tmp[ntmp++] = *it;
      }
   }

   if (ntmp == 0)
      return NULL;

   qsort(tmp, ntmp, sizeof(item_t), item_cmp);

   resolve_t rc = {
      .annot = a, .ai = ai, .hier = hier, .body = body,
      .mi = module_info(a, body), .libpfx = libpfx,
   };

   int bad_cell = -1;
   unsigned last_file = UINT_MAX, last_rec = UINT_MAX;

   for (unsigned i = 0; i < ntmp; i++) {
      const item_t *it = &tmp[i];
      if (it->file == last_file && it->rec == last_rec)
         continue;   // Named by both the instance and a wildcard
      last_file = it->file;
      last_rec = it->rec;

      const sdf_file_t *f = a->files[it->file].sdf;
      const sdf_cell_t *c = &(f->cells[it->cell]);
      const sdf_srec_t *sr = &(f->recs[it->rec]);

      if (owns_record(f, sr)) {
         const bool ok = c->celltype == names[0]
            || (names[1] != NULL && c->celltype == names[1]);
         if (!ok) {
            if (bad_cell != (int)it->cell)
               annot_diag(a, D_CELLTYPE, "cell type %s of the SDF entry for "
                          "instance %s does not match module %s: the entry "
                          "is ignored", istr(c->celltype), istr(hier), full);
            bad_cell = it->cell;
            continue;
         }
      }

      rc.file = f;
      ai->cur_file = it->file;
      ai->cur_srec = it->rec;
      const unsigned before = rc.used;
      ident_t base = is_wildcard(c->instance) ? hier
         : full_name(a->files[it->file].scope, c->instance);
      resolve_rec(&rc, sr, base);
      if (rc.used > before)
         a->files[it->file].used[it->rec] = 1;
   }

   ai->cur_file = NO_FILE;

   free(tmp);
   return NULL;
}

static const char *unit_part(const char *top)
{
   // Library prefix of a top-level unit name aside
   const char *dot = strchr(top, '.');
   return dot != NULL ? dot + 1 : top;
}

bool sdf_annot_add_cli_file(sdf_annot_t *a, const char *file, const char *scope,
                            const char *const *tops, int ntops)
{
   // The scope is the instance the top cell of the file stands for.  It is
   // normally written as a path from the top level of the design, with or
   // without the library, but a path relative to the top-level instance is
   // accepted too when it does not start with the name of a top-level unit.
   assert(ntops > 0);

   ident_t where = NULL;
   if (scope == NULL || *scope == '\0')
      where = ident_new(tops[0]);
   else {
      const char *dot = strchr(scope, '.');
      bool absolute = false;
      for (int i = 0; i < ntops && !absolute; i++) {
         const char *top = unit_part(tops[i]);
         const size_t n = strlen(top);
         if (strncmp(scope, top, n) == 0
             && (scope[n] == '.' || scope[n] == '\0'))
            absolute = true;
         else if (dot != NULL && strncmp(dot + 1, top, n) == 0
                  && (dot[1 + n] == '.' || dot[1 + n] == '\0')) {
            absolute = true;
            scope = dot + 1;   // Instance names do not have the library
         }
      }

      if (absolute)
         where = ident_new(scope);
      else if (ntops > 1) {
         errorf("SDF scope %s is relative but the design has %d top-level "
                "units: give the path from the top level, for example "
                "%s.%s", scope, ntops, unit_part(tops[0]), scope);
         return false;
      }
      else
         where = ident_prefix(ident_new(unit_part(tops[0])), ident_new(scope),
                              '.');
   }

   if (!annot_load(a, file, where, -1, NULL, -1, true))
      return false;

   annot_file_t *f = &(a->files[a->nfiles - 1]);
   f->cli = true;
   f->spelled = scope != NULL && *scope != '\0' ? xstrdup(scope) : NULL;
   return true;
}

static void note_scopes(sdf_annot_t *a, ident_t hier)
{
   const char *hs = istr(hier), *hdot = sdf_path_first_sep(hs);
   ident_t short_hier = hdot ? ident_new(hdot + 1) : NULL;

   for (unsigned i = 0; i < a->nfiles; i++) {
      annot_file_t *f = &(a->files[i]);
      if (f->cli && !f->seen && (in_scope(hier, f->scope)
                                 || (short_hier != NULL
                                     && in_scope(short_hier, f->scope))))
         f->seen = true;
   }
}

//
// $sdf_annotate calls are found when the instance that has them is made
//

typedef struct {
   sdf_annot_t *annot;
   ident_t      hier;
   unsigned     nfound;
   unsigned     ordinal;
   unsigned     nin_initial;
   bool         count_only;
   bool         is_late;
} collect_t;

static bool string_arg(vlog_node_t call, unsigned n, char *buf, size_t sz)
{
   if (n >= vlog_params(call))
      return false;

   vlog_node_t v = vlog_param(call, n);
   if (vlog_kind(v) != V_STRING)
      return false;

   // A string is a vector of eight bits per character
   number_t num = vlog_number(v);
   const unsigned width = number_width(num);
   const uint64_t *abits, *bbits;
   number_get(num, &abits, &bbits);

   size_t len = 0;
   for (int bit = width - 8; bit >= 0 && len + 1 < sz; bit -= 8) {
      const unsigned byte = (abits[bit / 64] >> (bit % 64)) & 0xff;
      if (byte != 0)
         buf[len++] = byte;
   }
   buf[len] = '\0';
   return true;
}

static ident_t scope_name(vlog_node_t v)
{
   // An instance named by the second argument
   switch (vlog_kind(v)) {
   case V_REF:
      return vlog_ident(v);
   case V_HIER_REF:
   case V_MOD_REF:
      if (vlog_has_value(v)) {
         // The name of an instance is a reference to $self around it
         ident_t prefix = scope_name(vlog_value(v));
         if (vlog_ident(v) == ident_new("$self"))
            return prefix;
         else if (prefix != NULL)
            return sdf_path_append(prefix, vlog_ident(v));
      }
      return sdf_path_escape(vlog_ident(v));
   default:
      return NULL;
   }
}

static ident_t scope_path(ident_t hier, const char *name)
{
   // The module instance argument is a hierarchical name (1800-2017
   // 23.8): its first component is found in the calling scope or in
   // one of the scopes enclosing it, such as the top level module
   const char *h = istr(hier);
   const char *dot = sdf_path_first_sep(name);
   const size_t n = dot ? (size_t)(dot - name) : strlen(name);

   const char *best = NULL;
   for (const char *p = sdf_path_first_sep(h); p != NULL;
        p = sdf_path_first_sep(p + 1)) {
      const char *comp = p + 1;
      if (strncmp(comp, name, n) == 0 && (comp[n] == '.' || comp[n] == '\0'))
         best = comp + n;
   }

   if (best == NULL)
      return ident_prefix(hier, ident_new(name), '.');

   ident_t base = ident_new_n(h, best - h);
   return dot ? ident_prefix(base, ident_new(dot + 1), '.') : base;
}

static void add_late_call(sdf_annot_t *a, vlog_node_t call, ident_t hier,
                          unsigned call_idx, const char *file, ident_t scope,
                          int sel, const char *scale, int from)
{
   for (unsigned i = 0; i < a->nlate; i++) {
      if (a->late_calls[i].hier == hier
          && a->late_calls[i].call_idx == call_idx)
         return;
   }

   sdf_annot_t *sub = sdf_annot_new();
   sub->no_calls = true;
   sub->strict = a->strict;

   if (!annot_load(sub, file, scope, sel, scale, from, false)) {
      sdf_annot_free(sub);
      return;
   }

   if (a->nlate == a->maxlate) {
      a->maxlate = MAX(4, a->maxlate * 2);
      a->late_calls = xrealloc_array(a->late_calls, a->maxlate,
                                     sizeof(late_call_t));
   }
   if (a->late_map == NULL)
      a->late_map = hash_new(8);
   if (a->stage_uids == NULL) {
      a->stage_uids = hash_new(16);
      a->next_uid = 1;
   }

   late_call_t *lc = &(a->late_calls[a->nlate++]);
   *lc = (late_call_t){
      .call = call, .hier = hier, .call_idx = call_idx, .sub = sub
   };
   hash_put(a->late_map, call, lc);
   active_late_annot = a;
}

static void collect_cb(vlog_node_t v, void *ctx)
{
   collect_t *c = ctx;
   if (vlog_ident(v) != ident_new("$sdf_annotate"))
      return;

   c->nfound++;
   if (c->count_only)
      return;

   // $sdf_annotate (sdf_file [, [module_instance] [, ["config_file"]
   //    [, ["log_file"] [, ["mtm_spec"] [, ["scale_factors"]
   //    [, ["scale_type"]]]]]]]) (1800-2017 32.9).  An empty argument or an
   // empty string is the default.
   char file[1024], scope[512], config[1024], log[1024], mtm[32];
   char scale[128], stype[32];
   if (!string_arg(v, 0, file, sizeof(file)) || file[0] == '\0') {
      annot_diag(c->annot, D_UNSUP, "the file name of $sdf_annotate in "
                 "instance %s is not a constant string: the call is "
                 "ignored, use --sdf", istr(c->hier));
      return;
   }

   ident_t where = c->hier;
   if (string_arg(v, 1, scope, sizeof(scope)) && scope[0] != '\0')
      where = scope_path(c->hier, scope);
   else if (vlog_params(v) > 1 && vlog_kind(vlog_param(v, 1)) != V_EMPTY) {
      ident_t name = scope_name(vlog_param(v, 1));
      if (name != NULL)
         where = scope_path(c->hier, istr(name));
   }

   struct {
      unsigned    pos;
      char       *buf;
      size_t      sz;
      const char *what;
      bool        given;
   } opt[] = {
      { 2, config, sizeof(config), "config_file" },
      { 3, log, sizeof(log), "log_file" },
      { 4, mtm, sizeof(mtm), "mtm_spec" },
      { 5, scale, sizeof(scale), "scale_factors" },
      { 6, stype, sizeof(stype), "scale_type" },
   };

   for (int i = 0; i < ARRAY_LEN(opt); i++) {
      opt[i].buf[0] = '\0';
      if (opt[i].pos >= vlog_params(v)
          || vlog_kind(vlog_param(v, opt[i].pos)) == V_EMPTY)
         continue;
      else if (!string_arg(v, opt[i].pos, opt[i].buf, opt[i].sz))
         annot_diag(c->annot, D_UNSUP, "the %s argument of $sdf_annotate in "
                    "instance %s is not a constant string and is ignored",
                    opt[i].what, istr(c->hier));
      else
         opt[i].given = opt[i].buf[0] != '\0';
   }

   if (opt[0].given)
      annot_diag(c->annot, D_UNSUP, "the SDF configuration file %s of "
                 "$sdf_annotate in instance %s is ignored: configuration "
                 "files are not supported", config, istr(c->hier));

   if (opt[1].given)
      open_log(c->annot, log);

   int sel = -1;
   if (opt[2].given) {
      if (!strcasecmp(mtm, "MINIMUM"))
         sel = 0;
      else if (!strcasecmp(mtm, "TYPICAL"))
         sel = 1;
      else if (!strcasecmp(mtm, "MAXIMUM"))
         sel = 2;
      else if (strcasecmp(mtm, "TOOL_CONTROL"))
         annot_diag(c->annot, D_UNSUP, "mtm_spec '%s' of $sdf_annotate in "
                    "instance %s is not MINIMUM, TYPICAL, MAXIMUM or "
                    "TOOL_CONTROL and is ignored", mtm, istr(c->hier));
   }

   int from = -1;
   if (opt[4].given) {
      if (!strcasecmp(stype, "FROM_MINIMUM"))
         from = 0;
      else if (!strcasecmp(stype, "FROM_TYPICAL"))
         from = 1;
      else if (!strcasecmp(stype, "FROM_MAXIMUM"))
         from = 2;
      else if (strcasecmp(stype, "FROM_MTM"))
         annot_diag(c->annot, D_UNSUP, "scale_type '%s' of $sdf_annotate in "
                    "instance %s is not FROM_MINIMUM, FROM_TYPICAL, "
                    "FROM_MAXIMUM or FROM_MTM and is ignored", stype,
                    istr(c->hier));
   }

   const unsigned ord = c->ordinal++;
   if (c->is_late)
      add_late_call(c->annot, v, c->hier, ord, file, where, sel,
                    opt[3].given ? scale : NULL, from);
   else
      annot_load(c->annot, file, where, sel, opt[3].given ? scale : NULL,
                 from, false);
}

static bool is_sdf_call(vlog_node_t s)
{
   return vlog_kind(s) == V_SYS_TCALL
      && vlog_ident(s) == ident_new("$sdf_annotate");
}

static void collect_initial_calls(vlog_node_t s, collect_t *use, bool late)
{
   switch (vlog_kind(s)) {
   case V_TIMING:
      late = true;
      // Fall-through
   case V_INITIAL:
   case V_SEQ_BLOCK:
      {
         const int nstmts = vlog_stmts(s);
         for (int i = 0; i < nstmts; i++) {
            vlog_node_t c = vlog_stmt(s, i);
            collect_initial_calls(c, use, late);
            if (vlog_kind(c) == V_TIMING && vlog_kind(s) != V_TIMING)
               late = true;
         }
         break;
      }
   case V_SYS_TCALL:
      if (is_sdf_call(s)) {
         use->is_late = late;
         collect_cb(s, use);
      }
      break;
   default:
      use->is_late = late;
      vlog_visit_only(s, collect_cb, use, V_SYS_TCALL);
      break;
   }
}

static void collect_calls(sdf_annot_t *a, ident_t hier, vlog_node_t body)
{
   if (module_info(a, body)->ncalls == 0)
      return;

   // Only calls in an initial block are used
   collect_t all = { .annot = a, .hier = hier, .count_only = true };
   vlog_visit_only(body, collect_cb, &all, V_SYS_TCALL);
   if (all.nfound == 0)
      return;

   collect_t use = { .annot = a, .hier = hier };
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) == V_INITIAL)
         collect_initial_calls(s, &use, false);
   }

   if (use.nfound < all.nfound)
      annot_diag(a, D_UNSUP, "%u $sdf_annotate call%s in instance %s outside "
                 "an initial block ignored, use --sdf", all.nfound - use.nfound,
                 all.nfound - use.nfound == 1 ? "" : "s", istr(hier));
}

static uint32_t get_or_alloc_uid(sdf_annot_t *a, ident_t hier, int port_idx)
{
   ident_t key = ident_sprintf("%s#%d", istr(hier), port_idx);
   void *p = hash_get(a->stage_uids, key);
   if (p != NULL)
      return (uint32_t)(uintptr_t)p;

   const uint32_t uid = a->next_uid++;
   hash_put(a->stage_uids, key, (void *)(uintptr_t)uid);
   return uid;
}

bool sdf_annot_has_late_for(sdf_annot_t *a, ident_t hier, vlog_node_t body)
{
   if (a == NULL || a->nlate == 0)
      return false;

   for (unsigned i = 0; i < a->nlate; i++) {
      if (sdf_annot_instance(a->late_calls[i].sub, hier, body, body) != NULL)
         return true;
   }
   return false;
}

uint32_t sdf_annot_collect_late(sdf_annot_t *a, ident_t hier, vlog_node_t body,
                                int port_idx, const int *vpath_to_local,
                                int total_vpaths)
{
   if (a == NULL || a->nlate == 0 || vpath_to_local == NULL)
      return 0;

   uint32_t uid = 0;
   for (unsigned i = 0; i < a->nlate; i++) {
      late_call_t *lc = &(a->late_calls[i]);
      const sdf_inst_t *inst = sdf_annot_instance(lc->sub, hier, body, body);
      if (inst == NULL)
         continue;

      for (unsigned r = 0; r < inst->nrecs; r++) {
         const sdf_rec_t *rec = &(inst->recs[r]);
         if (rec->kind != SDF_R_IOPATH || rec->present == 0)
            continue;
         if (rec->target < 0 || rec->target >= total_vpaths
             || vpath_to_local[rec->target] < 0)
            continue;

         if (uid == 0)
            uid = get_or_alloc_uid(a, hier, port_idx);

         if (lc->npatches == lc->maxpatches) {
            lc->maxpatches = MAX(8, lc->maxpatches * 2);
            lc->patches = xrealloc_array(lc->patches, lc->maxpatches,
                                         sizeof(sdf_patch_t));
         }
         sdf_patch_t *pt = &(lc->patches[lc->npatches++]);
         memset(pt, 0, sizeof(*pt));
         pt->uid       = uid;
         pt->vpath_idx = (uint32_t)vpath_to_local[rec->target];
         pt->dst_bit   = rec->dst_bit;
         pt->src_bit   = rec->src_bit;
         pt->flags     = rec->flags;
         pt->present   = rec->present;
         for (int t = 0; t < SDF_NVALS; t++) {
            if (rec->present & (1u << t))
               pt->vals[t] = inst->vals[rec->vals + t];
         }
         sdf_annot_applied(lc->sub, inst, r);
      }
      sdf_annot_consumed(lc->sub, inst);
   }
   return uid;
}

const sdf_patch_t *sdf_annot_lookup_late(vlog_node_t call, unsigned *npatches)
{
   *npatches = 0;
   if (active_late_annot == NULL || active_late_annot->late_map == NULL)
      return NULL;

   const late_call_t *lc = hash_get(active_late_annot->late_map, call);
   if (lc == NULL || lc->npatches == 0)
      return NULL;

   *npatches = lc->npatches;
   return lc->patches;
}

const sdf_inst_t *sdf_annot_instance(sdf_annot_t *a, ident_t hier,
                                     vlog_node_t module, vlog_node_t body)
{
   a->nqueries++;
   note_scopes(a, hier);

   if (body == NULL)
      body = module;

   if (body != NULL && !a->no_calls)
      collect_calls(a, hier, body);

   annot_inst_t *ai = hash_get(a->map, hier);
   if (ai != NULL && (ai->resolved || ai->pub.nrecs > 0)) {
      ai->asked = true;
      return ai->pub.nrecs > 0 ? &(ai->pub) : NULL;
   }

   if (body == NULL || a->nfiles == 0)
      return NULL;

   if (ai == NULL)
      ai = annot_find_or_add(a, hier);

   resolve_instance(a, ai, hier, body);

   ai->asked = true;
   return ai->pub.nrecs > 0 ? &(ai->pub) : NULL;
}

void sdf_annot_applied(sdf_annot_t *a, const sdf_inst_t *inst, unsigned rec)
{
   annot_inst_t *ai = (annot_inst_t *)inst;   // The public part is first
   assert(rec < ai->pub.nrecs);
   ai->origin[rec].applied = true;
   a->reported = true;
}

void sdf_annot_consumed(sdf_annot_t *a, const sdf_inst_t *inst)
{
   ((annot_inst_t *)inst)->consumed = true;
   a->reported = true;
}

static void check_applied(sdf_annot_t *a)
{
   if (!a->reported)
      return;   // Only the matcher ran, as in a unit test

   // A record that matched an instance annotated something only if the
   // stages that implement it were made.  Net delays are applied by input
   // port, module path delays by instance; the other kinds are not used
   // until their stages exist
   for (unsigned i = 0; i < a->ninsts; i++) {
      const annot_inst_t *ai = a->insts[i];
      for (unsigned j = 0; j < ai->pub.nrecs; j++) {
         const origin_t *o = &(ai->origin[j]);
         if (o->file == NO_FILE)
            continue;

         bool ok;
         switch (ai->recs[j].kind) {
         case SDF_R_NET:
            ok = o->applied;
            break;
         case SDF_R_IOPATH:
         case SDF_R_PULSE:
         case SDF_R_DEVICE:
            ok = ai->consumed;
            break;
         default:
            ok = true;
         }

         if (ok)
            a->files[o->file].applied[o->srec] = 1;
      }
   }

   for (unsigned i = 0; i < a->nfiles; i++) {
      const annot_file_t *f = &(a->files[i]);
      for (unsigned j = 0; j < f->sdf->nrecs; j++) {
         if (!f->used[j] || f->applied[j])
            continue;

         const sdf_srec_t *sr = &(f->sdf->recs[j]);
         a->nrecs_unapplied++;

         switch (sr->kind) {
         case S_REC_INTERCONNECT:
            annot_diag(a, D_NOAPPLY, "INTERCONNECT %s %s matched but no "
                       "delay could be applied to the load",
                       port_str(f->sdf, sr->a), port_str(f->sdf, sr->b));
            break;
         case S_REC_PORT:
         case S_REC_NETDELAY:
            annot_diag(a, D_NOAPPLY, "%s %s matched but no delay could be "
                       "applied to the port",
                       sr->kind == S_REC_PORT ? "PORT" : "NETDELAY",
                       port_str(f->sdf, sr->a));
            break;
         default:
            annot_diag(a, D_NOAPPLY, "SDF record %u of the file %s matched "
                       "an instance that has no stage for it", j, f->name);
         }
      }
   }
}

typedef struct {
   unsigned target;
   unsigned cur;
   vlog_node_t found;
} find_call_t;

static void find_call_cb(vlog_node_t v, void *ctx)
{
   find_call_t *fc = ctx;
   if (fc->found != NULL || vlog_ident(v) != ident_new("$sdf_annotate"))
      return;
   if (fc->cur == fc->target)
      fc->found = v;
   fc->cur++;
}

static vlog_node_t find_nth_initial_call(vlog_node_t body, unsigned ord)
{
   find_call_t fc = { .target = ord };
   const int nstmts = vlog_stmts(body);
   for (int i = 0; i < nstmts && fc.found == NULL; i++) {
      vlog_node_t s = vlog_stmt(body, i);
      if (vlog_kind(s) == V_INITIAL)
         vlog_visit_only(s, find_call_cb, &fc, V_SYS_TCALL);
   }
   return fc.found;
}

static void attach_late_in_tree(sdf_annot_t *a, tree_t t)
{
   if (t == NULL)
      return;

   const tree_kind_t k = tree_kind(t);
   if (k != T_BLOCK && k != T_ELAB)
      return;

   if (k == T_BLOCK && tree_decls(t) > 0) {
      tree_t h = tree_decl(t, 0);
      if (tree_kind(h) == T_HIER && tree_subkind(h) == T_VERILOG
          && tree_has_ref(h) && tree_kind(tree_ref(h)) == T_VERILOG) {
         ident_t hier = tree_ident(h);
         vlog_node_t body = tree_vlog(tree_ref(h));
         for (unsigned i = 0; i < a->nlate; i++) {
            late_call_t *lc = &(a->late_calls[i]);
            if (lc->hier != hier || lc->npatches == 0)
               continue;

            vlog_node_t call = find_nth_initial_call(body, lc->call_idx);
            if (call == NULL)
               continue;

            const size_t nbytes = (size_t)lc->npatches * sizeof(sdf_patch_t);
            const size_t total = sizeof(uint32_t) + nbytes;
            uint8_t *buf LOCAL = xmalloc(total);
            const uint32_t magic = SDF_PATCH_MAGIC;
            memcpy(buf, &magic, sizeof(magic));
            memcpy(buf + sizeof(magic), lc->patches, nbytes);

            vlog_node_t blob = vlog_new(V_STRING);
            vlog_set_loc(blob, vlog_loc(call));
            vlog_set_number(blob, number_from_string((const char *)buf, total));
            vlog_add_param(call, blob);
         }
      }
   }

   const int nstmts = tree_stmts(t);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(t, i);
      if (tree_kind(s) == T_BLOCK)
         attach_late_in_tree(a, s);
   }
}

void sdf_annot_attach_late_blobs(sdf_annot_t *a, tree_t root)
{
   if (a == NULL || a->nlate == 0 || root == NULL)
      return;
   attach_late_in_tree(a, root);
}

void sdf_annot_finish(sdf_annot_t *a)
{
   if (a->nqueries == 0)
      return;

   // Instances named in a file that the design does not have
   unsigned unused = 0;
   for (unsigned i = 0; i < a->ninsts; i++) {
      if (a->insts[i]->pub.nrecs > 0 && !a->insts[i]->asked && !a->insts[i]->resolved)
         unused++;
   }

   if (unused > 0)
      warnf("SDF annotation for %u instance%s did not match any instance in "
            "the design", unused, unused == 1 ? "" : "s");

   hash_iter_t it = HASH_BEGIN;
   const void *key;
   void *value;
   while (hash_iter(a->inst_lists, &it, &key, &value)) {
      const item_list_t *l = value;
      const annot_file_t *f = &(a->files[a->items[l->head].file]);
      if (!l->asked && (f->seen || !f->cli))
         annot_diag(a, D_INSTANCE, "instance %s in the SDF file is not in "
                    "the design", istr((ident_t)key));
   }

   if (a->nfiles == 0)
      return;

   for (unsigned i = 0; i < a->nfiles; i++) {
      const annot_file_t *f = &(a->files[i]);
      if (f->cli && !f->seen) {
         // One message instead of one per instance of the file
         errorf("SDF scope %s%s%s%s is not an instance of the design: no "
                "entry of the file can be annotated, give the instance path "
                "from the top level", f->spelled ? f->spelled : istr(f->scope),
                f->spelled ? " (" : "", f->spelled ? istr(f->scope) : "",
                f->spelled ? ")" : "");
      }
   }

   check_applied(a);

   unsigned total = 0;
   for (int c = 0; c < D_NUM; c++)
      total += a->ndiag[c];

   for (unsigned i = 0; i < a->nfiles; i++) {
      unsigned used = 0;
      for (unsigned j = 0; j < a->files[i].sdf->nrecs; j++)
         used += a->files[i].used[j];
      a->nrecs_used += used;

      const annot_file_t *f = &(a->files[i]);
      if (used == 0 && f->sdf->nrecs > 0 && (f->seen || !f->cli)) {
         // Nothing matched at all: say so once, whatever the details above
         if (a->strict)
            errorf("SDF file %s annotated none of its %u records",
                   f->name, f->sdf->nrecs);
         else
            warnf("SDF file %s annotated none of its %u records",
                  f->name, f->sdf->nrecs);
      }
   }

   for (unsigned i = 0; i < a->nlate; i++) {
      sdf_annot_t *sub = a->late_calls[i].sub;
      for (unsigned fi = 0; fi < sub->nfiles; fi++) {
         unsigned used = 0;
         for (unsigned j = 0; j < sub->files[fi].sdf->nrecs; j++)
            used += sub->files[fi].used[j];
         a->nrecs_seen += sub->nrecs_seen;
         a->nrecs_used += used;
      }
   }

   const unsigned annotated = a->nrecs_used - a->nrecs_unapplied;
   char *summary LOCAL = a->nrecs_unapplied > 0
      ? xasprintf("SDF: annotated %u of %u records, %u matched but not "
                  "applied, %u warning%s", annotated, a->nrecs_seen,
                  a->nrecs_unapplied, total, total == 1 ? "" : "s")
      : xasprintf("SDF: annotated %u of %u records, %u warning%s", annotated,
                  a->nrecs_seen, total, total == 1 ? "" : "s");

   if (a->nretain > 0 || a->npulse_delval > 0)
      notef("SDF: %u RETAIN entr%s and %u pulse limit%s given with delays "
            "are ignored", a->nretain, a->nretain == 1 ? "y" : "ies",
            a->npulse_delval, a->npulse_delval == 1 ? "" : "s");

   for (int c = 0; c < D_NUM; c++) {
      if (a->ndiag[c] > MAX_DIAG_SHOWN)
         notef("SDF: %u more %s warnings not shown%s", a->ndiag[c] - MAX_DIAG_SHOWN,
               diag_names[c], a->log ? " (see the log file)" : "");
   }

   if (a->log != NULL) {
      fprintf(a->log, "%s\n", summary);
      for (int c = 0; c < D_NUM; c++) {
         if (a->ndiag[c] > 0)
            fprintf(a->log, "  %s: %u\n", diag_names[c], a->ndiag[c]);
      }
   }

   notef("%s", summary);
}
