//
//  Copyright (C) 2023-2026  Nick Gasson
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
#include "cov/cov-api.h"
#include "cov/cov-priv.h"
#include "cov/cov-structs.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "option.h"

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

////////////////////////////////////////////////////////////////////////////////
// Common helpers

static bool cover_bin_is_excluded(const cover_data_t *db, cover_obj_t bin)
{
   const cover_flags_t flags = cover_get_flags(db, bin);
   if (flags & (COV_FLAG_EXCLUDED | COV_FLAG_EXCLUDED_USER))
      return true;

   const cover_mask_t mask = cover_get_u32(db, COVER_NULL_OBJ,
                                           COV_ATTR_MASK, 0);
   if ((mask & COVER_MASK_EXCLUDE_UNREACHABLE) && (flags & COV_FLAG_UNREACHABLE))
      return true;

   return false;
}

////////////////////////////////////////////////////////////////////////////////
// Cobertura XML export

typedef struct _cobertura_class cobertura_class_t;

typedef struct {
   loc_t       loc;
   cover_src_t source;
   unsigned    hits;
   unsigned    flags;
   unsigned    hit_flags;
} cobertura_cond_t;

typedef struct {
   unsigned            lineno;
   unsigned            stmt_hits;
   A(cobertura_cond_t) conds;
} cobertura_line_t;

typedef struct _cobertura_class {
   char              *file;
   file_ref_t         file_ref;
   ident_t            name;
   cobertura_class_t *next;
   unsigned           nlines;
   unsigned           maxlines;
   cobertura_line_t  *lines;
} cobertura_class_t;

typedef struct {
   hash_t             *class_map;
   cobertura_class_t  *classes;
   const cover_data_t *data;
   const char         *relative;
} cobertura_report_t;

static cobertura_class_t *cobertura_find_class(cobertura_report_t *report,
                                               ident_t block_name,
                                               const loc_t *loc)
{
   // There is a class for each block name and source file as the same
   // block name may be used in more than one file

   LOCAL_TEXT_BUF tb = tb_new();
   get_relative_path(tb, report->relative, loc_file_str(loc) ?: "");

   ident_t key = ident_sprintf("%s|%s", istr(block_name ?: ident_new("")),
                              tb_get(tb));

   cobertura_class_t *c = hash_get(report->class_map, key);
   if (c != NULL)
      return c;

   c = xcalloc(sizeof(cobertura_class_t));
   c->name = block_name;
   c->file = tb_claim(tb);
   c->file_ref = loc->file_ref;
   c->next = report->classes;

   report->classes = c;
   hash_put(report->class_map, key, c);
   return c;
}

static cobertura_class_t *cobertura_get_class(cobertura_report_t *report,
                                              cover_obj_t scope)
{
   cover_obj_t inst = cover_get_obj(report->data, scope, COV_ATTR_INST);
   ident_t block_name = cover_get_ident(report->data, inst,
                                        COV_ATTR_BLOCK_NAME);

   cover_obj_t item0 = cover_at(report->data, scope, COV_REL_ITEMS, 0);
   cover_obj_t child0 = cover_at(report->data, scope, COV_REL_CHILDREN, 0);

   if (cover_is_null(item0) && cover_is_null(child0)) {
      // Instance root scopes have no parent scope: take the location of
      // the first nested instance, such as a generate block, which is in
      // the file of this block
      cover_obj_t inst0 = cover_at(report->data, inst, COV_REL_CHILDREN, 0);
      if (!cover_is_null(inst0))
         child0 = cover_get_obj(report->data, inst0, COV_ATTR_ROOT);
   }

   // For instance scopes location will be in the instantiating file
   loc_t loc;
   if (!cover_is_null(item0))
      loc = cover_get_loc(report->data, item0, COV_ATTR_LOC);
   else if (!cover_is_null(child0))
      loc = cover_get_loc(report->data, child0, COV_ATTR_LOC);
   else
      loc = cover_get_loc(report->data, scope, COV_ATTR_LOC);

   return cobertura_find_class(report, block_name, &loc);
}

static cobertura_line_t *cobertura_get_line(cobertura_class_t *class,
                                            const loc_t *loc)
{
   if (class->nlines > 0) {
      cobertura_line_t *last = &(class->lines[class->nlines - 1]);
      if (last->lineno == loc->first_line)  // Most likely
         return last;

      for (int i = 0; i < class->nlines - 1; i++) {
         cobertura_line_t *line = &(class->lines[i]);
         if (line->lineno == loc->first_line)
            return line;
      }
   }

   if (class->nlines == class->maxlines) {
      class->maxlines = MAX(class->maxlines * 2, 100);
      class->lines = xrealloc_array(class->lines, class->maxlines,
                                    sizeof(cobertura_line_t));
   }

   cobertura_line_t *line = &(class->lines[class->nlines++]);
   memset(line, '\0', sizeof(cobertura_line_t));
   line->lineno = loc->first_line;
   return line;
}

static cobertura_cond_t *cobertura_get_cond(cobertura_line_t *line,
                                            const loc_t *loc,
                                            cover_src_t source)
{
   for (int i = 0; i < line->conds.count; i++) {
      cobertura_cond_t *cond = &(line->conds.items[i]);
      if (cond->source == source && loc_eq(&(cond->loc), loc))
         return cond;
   }

   APUSH(line->conds, ((cobertura_cond_t) {
      .loc = *loc,
      .source = source,
   }));
   return &ATOP(line->conds);
}

static void cobertura_export_scope(cobertura_report_t *report,
                                   cobertura_class_t *class, cover_obj_t scope)
{
   cover_iter_t item_it = cover_begin(report->data, scope, COV_REL_ITEMS);
   cover_obj_t item;
   while (cover_next(&item_it, &item)) {
      const cover_item_kind_t kind = cover_get_kind(report->data, item);
      if (kind != COV_ITEM_STMT && kind != COV_ITEM_BRANCH)
         continue;

      loc_t loc = cover_get_loc(report->data, item, COV_ATTR_LOC);

      // Code from an included file belongs in a class for that file
      cobertura_class_t *iclass = class;
      if (loc.file_ref != FILE_INVALID && loc.file_ref != class->file_ref)
         iclass = cobertura_find_class(report, class->name, &loc);

      switch (kind) {
      case COV_ITEM_STMT:
         {
            cover_obj_t bin = cover_at(report->data, item, COV_REL_BINS, 0);
            if (cover_bin_is_excluded(report->data, bin))
               continue;

            cobertura_line_t *l = cobertura_get_line(iclass, &loc);
            l->stmt_hits += cover_get_u32(report->data, bin, COV_ATTR_DATA, 0);
         }
         break;
      case COV_ITEM_BRANCH:
         {
            cover_obj_t bins[2];
            int nbins = cover_rel(report->data, item, COV_REL_BINS, 0, bins, 2);
            assert(nbins <= ARRAY_LEN(bins));

            bool any_active = false;
            for (int j = 0; j < nbins; j++) {
               if (!cover_bin_is_excluded(report->data, bins[j]))
                  any_active = true;
            }
            if (!any_active)
               continue;

            const cover_src_t source =
               cover_get_u32(report->data, item, COV_ATTR_SOURCE,
                             COV_SRC_UNKNOWN);
            cobertura_line_t *l = cobertura_get_line(iclass, &loc);
            cobertura_cond_t *cond = cobertura_get_cond(l, &loc, source);

            for (int j = 0; j < nbins; j++) {
               if (cover_bin_is_excluded(report->data, bins[j]))
                  continue;

               uint32_t data = cover_get_u32(report->data, bins[j],
                                             COV_ATTR_DATA, 0);
               const unsigned flags =
                  cover_get_u32(report->data, bins[j], COV_ATTR_FLAGS, 0);
               cond->hits += data;
               cond->flags |= flags;
               if (data > 0)
                  cond->hit_flags |= flags;
            }
         }
         break;
      default:
         break;
      }
   }

   cover_iter_t child_it = cover_begin(report->data, scope, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child))
      cobertura_export_scope(report, class, child);
}

static void cobertura_export_inst(cobertura_report_t *report, cover_obj_t inst)
{
   cover_obj_t root = cover_get_obj(report->data, inst, COV_ATTR_ROOT);
   cobertura_class_t *class = cobertura_get_class(report, root);

   cobertura_export_scope(report, class, root);

   cover_iter_t it = cover_begin(report->data, inst, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&it, &child))
      cobertura_export_inst(report, child);
}

static void cobertura_class_stats(const cobertura_class_t *class,
                                  int *nlines, int *hitlines,
                                  int *nbranches, int *hitbranches)
{
   *nlines += class->nlines;
   for (int i = 0; i < class->nlines; i++) {
      const cobertura_line_t *line = &(class->lines[i]);
      bool line_hit = line->stmt_hits > 0;
      for (int j = 0; j < line->conds.count; j++) {
         const cobertura_cond_t *cond = &(line->conds.items[j]);
         line_hit |= cond->hits > 0;

         const unsigned flags = cond->flags;
         const unsigned hit_flags = cond->hit_flags;
         *nbranches += !!(flags & COV_FLAG_TRUE)
            + !!(flags & COV_FLAG_FALSE) + !!(flags & COV_FLAG_CHOICE);
         *hitbranches += !!(hit_flags & COV_FLAG_TRUE)
            + !!(hit_flags & COV_FLAG_FALSE)
            + !!(hit_flags & COV_FLAG_CHOICE);
      }

      if (line_hit)
         (*hitlines)++;
   }
}

static void cobertura_print_class(cobertura_class_t *class, FILE *f)
{
   ident_t ename = ident_until(class->name, '-');
   ident_t aname = ident_from(class->name, '-');

   int nlines = 0, hitlines = 0, nbranches = 0, hitbranches = 0;
   cobertura_class_stats(class, &nlines, &hitlines, &nbranches, &hitbranches);

   const double line_rate =
      nlines > 0 ? (double)hitlines / (double)nlines : 1.0;
   const double branch_rate =
      nbranches > 0 ? (double)hitbranches / (double)nbranches : 1.0;

   if (aname != NULL)
      fprintf(f, "<class name=\"%s(%s)\" filename=\"%s\" "
              "line-rate=\"%f\" branch-rate=\"%f\" complexity=\"0.0\" >\n",
              istr(ename), istr(aname), class->file, line_rate, branch_rate);
   else
      fprintf(f, "<class name=\"%s\" filename=\"%s\" "
              "line-rate=\"%f\" branch-rate=\"%f\" complexity=\"0.0\" >\n",
              istr(ename), class->file, line_rate, branch_rate);
   fprintf(f, "<methods/>\n");

   fprintf(f, "<lines>\n");
   for (int i = 0; i < class->nlines; i++) {
      const cobertura_line_t *line = &(class->lines[i]);
      unsigned branch_hits = 0;
      int nbins = 0, hitbins = 0;
      for (int j = 0; j < line->conds.count; j++) {
         const cobertura_cond_t *cond = &(line->conds.items[j]);
         branch_hits = MAX(branch_hits, cond->hits);

         const unsigned flags = cond->flags;
         const unsigned hit_flags = cond->hit_flags;
         nbins += !!(flags & COV_FLAG_TRUE) + !!(flags & COV_FLAG_FALSE)
            + !!(flags & COV_FLAG_CHOICE);
         hitbins += !!(hit_flags & COV_FLAG_TRUE)
            + !!(hit_flags & COV_FLAG_FALSE)
            + !!(hit_flags & COV_FLAG_CHOICE);
      }

      const unsigned hits =
         line->conds.count > 0 ? branch_hits : line->stmt_hits;
      if (line->conds.count > 0) {
         const int pct = nbins > 0 ? 100 * hitbins / nbins : 100;

         fprintf(f, "<line number=\"%d\" hits=\"%d\" branch=\"true\" "
                 "condition-coverage=\"%d %% (%d/%d)\">\n",
                 line->lineno, hits, pct, hitbins, nbins);
         fprintf(f, "<conditions>\n");
         for (int j = 0; j < line->conds.count; j++) {
            const cobertura_cond_t *cond = &(line->conds.items[j]);
            const unsigned flags = cond->flags;
            const unsigned hit_flags = cond->hit_flags;
            const int ntotal = !!(flags & COV_FLAG_TRUE)
               + !!(flags & COV_FLAG_FALSE) + !!(flags & COV_FLAG_CHOICE);
            const int nhit = !!(hit_flags & COV_FLAG_TRUE)
               + !!(hit_flags & COV_FLAG_FALSE)
               + !!(hit_flags & COV_FLAG_CHOICE);
            const int cpct = ntotal > 0 ? 100 * nhit / ntotal : 100;
            const char *type = cond->source == COV_SRC_CASE_CHOICE
               ? "switch" : "jump";

            fprintf(f, "<condition number=\"%d\" type=\"%s\" "
                    "coverage=\"%d %%\"/>\n", j, type, cpct);
         }
         fprintf(f, "</conditions>\n");
         fprintf(f, "</line>\n");
      }
      else
         fprintf(f, "<line number=\"%d\" hits=\"%d\" branch=\"false\"/>\n",
                 line->lineno, hits);
   }
   fprintf(f, "</lines>\n");

   fprintf(f, "</class>\n");
}

void cover_export_cobertura(const cover_data_t *db, FILE *f,
                            const char *relative)
{
   cobertura_report_t report = {
      .class_map = hash_new(64),
      .relative = relative,
      .data = db,
   };

   cover_iter_t it = cover_begin(db, COVER_NULL_OBJ, COV_REL_CHILDREN);
   cover_obj_t root;
   while (cover_next(&it, &root))
      cobertura_export_inst(&report, root);

   fprintf(f, "<?xml version='1.0' encoding='UTF-8'?>\n");
   fprintf(f, "<!DOCTYPE coverage SYSTEM "
           "'http://cobertura.sourceforge.net/xml/coverage-04.dtd'>\n");

   int nlines = 0, hitlines = 0, nbranches = 0, hitbranches = 0;
   for (cobertura_class_t *it = report.classes; it; it = it->next)
      cobertura_class_stats(it, &nlines, &hitlines, &nbranches, &hitbranches);

   const double line_rate =
      nlines > 0 ? (double)hitlines / (double)nlines : 1.0;
   const double branch_rate =
      nbranches > 0 ? (double)hitbranches / (double)nbranches : 1.0;

   time_t timestamp;
   const long override_time = opt_get_int(OPT_COVER_TIMESTAMP);
   if (override_time >= 0)
      timestamp = override_time;
   else
      timestamp = time(NULL);

   const char *version = opt_get_str(OPT_COVER_VERSION) ?: PACKAGE_STRING;

   cover_obj_t root0 = cover_at(db, COVER_NULL_OBJ, COV_REL_CHILDREN, 0);
   ident_t work_name = cover_get_ident(db, root0, COV_ATTR_LIB_NAME);

   fprintf(f, "<coverage version=\"%s\" "
           "line-rate=\"%f\" branch-rate=\"%f\" complexity=\"0.0\" "
           "lines-valid=\"%d\" lines-covered=\"%d\" "
           "branches-valid=\"%d\" branches-covered=\"%d\" "
           "timestamp=\"%llu\">\n",
           version, line_rate, branch_rate, nlines, hitlines, nbranches,
           hitbranches, (long long)timestamp);
   fprintf(f, "<sources>\n");
   fprintf(f, "<source>.</source>\n");
   fprintf(f, "</sources>\n");
   fprintf(f, "<packages>\n");
   fprintf(f, "<package name=\"%s\" "
           "line-rate=\"%f\" branch-rate=\"%f\" complexity=\"0.0\">\n",
           istr(work_name), line_rate, branch_rate);

   fprintf(f, "<classes>\n");
   for (cobertura_class_t *it = report.classes; it; it = it->next)
      cobertura_print_class(it, f);
   fprintf(f, "</classes>\n");

   fprintf(f, "</package>\n");
   fprintf(f, "</packages>\n");
   fprintf(f, "</coverage>\n");

   for (cobertura_class_t *it = report.classes, *tmp; it; it = tmp) {
      tmp = it->next;
      for (int i = 0; i < it->nlines; i++)
         ACLEAR(it->lines[i].conds);
      free(it->lines);
      free(it->file);
      free(it);
   }

   hash_free(report.class_map);
}

////////////////////////////////////////////////////////////////////////////////
// XML dump format for debugging and testing

static void xml_print_attr(FILE *f, const char *s)
{
   for (; *s != '\0'; s++) {
      switch (*s) {
      case '&': fputs("&amp;", f); break;
      case '<': fputs("&lt;", f); break;
      case '>': fputs("&gt;", f); break;
      case '"': fputs("&quot;", f); break;
      default:  fputc(*s, f); break;
      }
   }
}

static void dump_item_xml(const cover_data_t *db, cover_obj_t item, int indent,
                          const char *relative, FILE *f)
{
   const cover_item_kind_t kind = cover_get_kind(db, item);

   if (kind == COV_ITEM_ASSERTION) {
      cover_assert_info_t info;
      cover_get_assert_info(db, item, NULL, &info);

      fprintf(f, "%*s<assertion hier=\"", indent + 2, "");
      xml_print_attr(f, info.base_hier ? istr(info.base_hier) : "");
      fprintf(f, "\" kind=\"%s\" language=\"%s\"",
              info.kind_str, info.lang_str);

      if (info.label != NULL && istr(info.label)[0] != '\0') {
         fprintf(f, " label=\"");
         xml_print_attr(f, istr(info.label));
         fprintf(f, "\"");
      }

      loc_t loc = cover_get_loc(db, item, COV_ATTR_LOC);
      if (loc.file_ref != FILE_INVALID && loc_file_str(&loc) != NULL) {
         LOCAL_TEXT_BUF tb = tb_new();
         get_relative_path(tb, relative, loc_file_str(&loc));
         fprintf(f, " file=\"");
         xml_print_attr(f, tb_get(tb));
         fprintf(f, "\"");
      }

      if (loc.first_line != LINE_INVALID && loc.first_line > 0)
         fprintf(f, " line=\"%d\"", loc.first_line);

      fprintf(f, " attempts=\"%d\" passes=\"%d\" vacuous=\"%d\" "
              "failures=\"%d\" disabled=\"%d\" covered=\"%d\"",
              info.counts[0], info.counts[1], info.counts[2],
              info.counts[3], info.counts[4], info.covered ? 1 : 0);

      if (info.excluded)
         fprintf(f, " excluded=\"1\"");

      fprintf(f, "/>\n");
      return;
   }

   cover_iter_t it = cover_begin(db, item, COV_REL_BINS);
   cover_obj_t bin;
   while (cover_next(&it, &bin)) {
      ident_t hier = cover_get_ident(db, bin, COV_ATTR_HIER);
      uint32_t data = cover_get_u32(db, bin, COV_ATTR_DATA, 0);

      switch (kind) {
      case COV_ITEM_STMT:
         fprintf(f, "%*s<statement hier=\"%s\" data=\"%d\"/>\n", indent + 2, "",
                 istr(hier), data);
         break;
      case COV_ITEM_BRANCH:
         fprintf(f, "%*s<branch hier=\"%s\" data=\"%d\"/>\n", indent + 2, "",
                 istr(hier), data);
         break;
      case COV_ITEM_EXPRESSION:
         fprintf(f, "%*s<expression hier=\"%s\" data=\"%d\"/>\n", indent + 2,
                 "", istr(hier), data);
         break;
      case COV_ITEM_TOGGLE:
         fprintf(f, "%*s<toggle hier=\"%s\" data=\"%d\"/>\n", indent + 2, "",
                 istr(hier), data);
         break;
      case COV_ITEM_FUNCTIONAL:
         fprintf(f, "%*s<functional hier=\"%s\" data=\"%d\"/>\n", indent + 2,
                 "", istr(hier), data);
         break;
      case COV_ITEM_STATE:
         fprintf(f, "%*s<state hier=\"%s\" data=\"%d\"/>\n", indent + 2,
                 "", istr(hier), data);
         break;
      case COV_ITEM_ASSERTION:
         should_not_reach_here();
      }
   }
}

static void dump_scope_xml(const cover_data_t *db, cover_obj_t scope,
                           int indent, const loc_t *loc, const char *relative,
                           FILE *f)
{
   ident_t name = cover_get_ident(db, scope, COV_ATTR_NAME);
   loc_t scope_loc = cover_get_loc(db, scope, COV_ATTR_LOC);

   fprintf(f, "%*s<scope name=\"%s\"", indent, "", istr(name));

   if (scope_loc.file_ref != FILE_INVALID
       && scope_loc.file_ref != loc->file_ref) {
      LOCAL_TEXT_BUF tb = tb_new();
      get_relative_path(tb, relative, loc_file_str(&scope_loc));
      fprintf(f, " file=\"%s\"", tb_get(tb));
   }

   if (scope_loc.first_line != LINE_INVALID && scope_loc.first_line > 0
       && scope_loc.first_line != loc->first_line)
      fprintf(f, " line=\"%d\"", scope_loc.first_line);

   fprintf(f, ">\n");

   cover_iter_t item_it = cover_begin(db, scope, COV_REL_ITEMS);
   cover_obj_t item;
   while (cover_next(&item_it, &item))
      dump_item_xml(db, item, indent, relative, f);

   cover_iter_t child_it = cover_begin(db, scope, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child))
      dump_scope_xml(db, child, indent + 2, &scope_loc, relative, f);

   fprintf(f, "%*s</scope>\n", indent, "");
}

static void dump_inst_xml(const cover_data_t *db, cover_obj_t inst, int indent,
                          const loc_t *loc, const char *relative, FILE *f)
{
   ident_t name = cover_get_ident(db, inst, COV_ATTR_NAME);
   cover_obj_t root = cover_get_obj(db, inst, COV_ATTR_ROOT);
   loc_t scope_loc = cover_get_loc(db, root, COV_ATTR_LOC);

   fprintf(f, "%*s<scope name=\"%s\"", indent, "", istr(name));

   ident_t block_name = cover_get_ident(db, inst, COV_ATTR_BLOCK_NAME);
   if (block_name != NULL)
      fprintf(f, " block_name=\"%s\"", istr(block_name));

   if (cover_get_kind(db, root) == CSCOPE_MODULE)
      fprintf(f, " kind=\"module\"");

   if (scope_loc.file_ref != FILE_INVALID
       && scope_loc.file_ref != loc->file_ref) {
      LOCAL_TEXT_BUF tb = tb_new();
      get_relative_path(tb, relative, loc_file_str(&scope_loc));
      fprintf(f, " file=\"%s\"", tb_get(tb));
   }

   if (scope_loc.first_line != LINE_INVALID && scope_loc.first_line > 0
       && scope_loc.first_line != loc->first_line)
      fprintf(f, " line=\"%d\"", scope_loc.first_line);

   fprintf(f, ">\n");

   if (cover_count(db, root, COV_REL_ITEMS) > 0) {
      cover_iter_t item_it = cover_begin(db, root, COV_REL_ITEMS);
      cover_obj_t item;
      while (cover_next(&item_it, &item))
         dump_item_xml(db, item, indent, relative, f);
   }

   cover_iter_t scope_it = cover_begin(db, root, COV_REL_CHILDREN);
   cover_obj_t scope;
   while (cover_next(&scope_it, &scope))
      dump_scope_xml(db, scope, indent + 2, &scope_loc, relative, f);

   cover_iter_t child_it = cover_begin(db, inst, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child))
      dump_inst_xml(db, child, indent + 2, &scope_loc, relative, f);

   fprintf(f, "%*s</scope>\n", indent, "");
}

void cover_export_xml(const cover_data_t *db, FILE *f, const char *relative)
{
   fprintf(f, "<?xml version=\"1.0\"?>\n");

   cover_obj_t root0 = cover_at(db, COVER_NULL_OBJ, COV_REL_CHILDREN, 0);
   ident_t work_name = cover_get_ident(db, root0, COV_ATTR_LIB_NAME);
   fprintf(f, "<scope name=\"%s\">\n", istr(work_name));

   cover_iter_t it = cover_begin(db, COVER_NULL_OBJ, COV_REL_CHILDREN);
   cover_obj_t root;
   while (cover_next(&it, &root))
      dump_inst_xml(db, root, 2, &LOC_INVALID, relative, f);

   fprintf(f, "</scope>\n");
}

////////////////////////////////////////////////////////////////////////////////
// JSON export

static bool json_valid_utf8(const char *s)
{
   for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      if (*p < 0x80)
         continue;

      int extra;
      if ((*p & 0xe0) == 0xc0 && *p >= 0xc2)
         extra = 1;
      else if ((*p & 0xf0) == 0xe0)
         extra = 2;
      else if ((*p & 0xf8) == 0xf0 && *p <= 0xf4)
         extra = 3;
      else
         return false;

      p++;
      for (; extra > 0; extra--, p++) {
         if ((*p & 0xc0) != 0x80)
            return false;
      }
      p--;
   }

   return true;
}

static void json_print_string(FILE *f, const char *s)
{
   const bool latin1 = !json_valid_utf8(s);

   fputc('"', f);
   for (; *s; s++) {
      const unsigned char c = *s;
      switch (c) {
      case '"':  fputs("\\\"", f); break;
      case '\\': fputs("\\\\", f); break;
      case '\n': fputs("\\n", f); break;
      case '\t': fputs("\\t", f); break;
      case '\r': fputs("\\r", f); break;
      default:
         if (c < 0x20)
            fprintf(f, "\\u%04x", c);
         else if (c >= 0x80 && latin1) {
            fputc(0xc0 | (c >> 6), f);
            fputc(0x80 | (c & 0x3f), f);
         }
         else
            fputc(c, f);
      }
   }
   fputc('"', f);
}

static void json_emit_counts(FILE *f, unsigned covered, unsigned total)
{
   if (total == 0)
      fputs("null", f);
   else {
      const double pct =
         round(((double)covered * 1000.0) / (double)total) / 10.0;
      fprintf(f, "{\"covered\":%u,\"total\":%u,\"percent\":%.1f}",
              covered, total, pct);
   }
}

static void json_emit_stats(FILE *f, const rpt_stats_t *stats)
{
   static const struct {
      const char        *key;
      cover_item_kind_t  kind;
   } kinds[] = {
      { "statement",  COV_ITEM_STMT       },
      { "branch",     COV_ITEM_BRANCH     },
      { "toggle",     COV_ITEM_TOGGLE     },
      { "expression", COV_ITEM_EXPRESSION },
      { "fsm",        COV_ITEM_STATE      },
      { "functional", COV_ITEM_FUNCTIONAL },
      { "assertion",  COV_ITEM_ASSERTION  },
   };

   fputc('{', f);
   unsigned avg_hit = 0, avg_total = 0;
   for (int i = 0; i < ARRAY_LEN(kinds); i++) {
      if (i > 0)
         fputc(',', f);
      fprintf(f, "\"%s\":", kinds[i].key);
      const unsigned h = stats->hit[kinds[i].kind];
      const unsigned t = stats->total[kinds[i].kind];
      json_emit_counts(f, h, t);
      avg_hit += h;
      avg_total += t;
   }
   fputs(",\"average\":", f);
   json_emit_counts(f, avg_hit, avg_total);
   fputc('}', f);
}

static void json_emit_loc(FILE *f, const loc_t *loc, const char *relative)
{
   fputs(",\"file\":", f);
   if (loc->file_ref != FILE_INVALID && loc_file_str(loc) != NULL) {
      LOCAL_TEXT_BUF tb = tb_new();
      get_relative_path(tb, relative, loc_file_str(loc));
      json_print_string(f, tb_get(tb));
   }
   else
      fputs("null", f);

   fputs(",\"line\":", f);
   if (loc->first_line != LINE_INVALID && loc->first_line > 0)
      fprintf(f, "%d", loc->first_line);
   else
      fputs("null", f);
}

static void json_scope_stats(const cover_data_t *db, cover_obj_t inst,
                             cover_obj_t scope, rpt_stats_t *stats)
{
   const cover_mask_t mask = cover_get_u32(db, COVER_NULL_OBJ,
                                           COV_ATTR_MASK, 0);

   cover_iter_t item_it = cover_begin(db, scope, COV_REL_ITEMS);
   cover_obj_t item;
   while (cover_next(&item_it, &item)) {
      const cover_item_kind_t kind = cover_get_kind(db, item);
      if (kind == COV_ITEM_ASSERTION) {
         cover_assert_info_t info;
         cover_get_assert_info(db, item, NULL, &info);
         stats->total[COV_ITEM_ASSERTION]++;
         if (info.excluded || info.covered)
            stats->hit[COV_ITEM_ASSERTION]++;
         continue;
      }

      const int32_t threshold = cover_get_threshold(db, item);
      cover_iter_t bin_it = cover_begin(db, item, COV_REL_BINS);
      cover_obj_t bin;
      while (cover_next(&bin_it, &bin)) {
         stats->total[kind]++;

         const int32_t data =
            (int32_t)cover_get_u32(db, bin, COV_ATTR_DATA, 0);
         const cover_flags_t flags = cover_get_flags(db, bin);

         bool is_hit = (data >= threshold && threshold > 0);
         bool is_excl = !!(flags & COV_FLAG_EXCLUDED);
         if (!is_excl && (mask & COVER_MASK_EXCLUDE_UNREACHABLE)) {
            if (kind == COV_ITEM_TOGGLE && (data & COV_FLAG_UNREACHABLE))
               is_excl = true;
            else if (kind == COV_ITEM_EXPRESSION
                     && (flags & COV_FLAG_UNREACHABLE))
               is_excl = true;
         }

         if (is_hit || is_excl)
            stats->hit[kind]++;
      }
   }

   cover_iter_t child_it = cover_begin(db, scope, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child)) {
      if (cover_equals(cover_get_obj(db, child, COV_ATTR_INST), inst))
         json_scope_stats(db, inst, child, stats);
   }
}

typedef struct {
   cover_obj_t inst;
   rpt_stats_t own;
   rpt_stats_t total;
} json_inst_t;

typedef A(json_inst_t) json_inst_array_t;

static void json_merge_stats(rpt_stats_t *dst, const rpt_stats_t *src)
{
   for (int i = 0; i < NUM_COVER_KINDS; i++) {
      dst->total[i] += src->total[i];
      dst->hit[i] += src->hit[i];
   }
}

static rpt_stats_t json_collect_inst(const cover_data_t *db, cover_obj_t inst,
                                     json_inst_array_t *insts)
{
   const unsigned idx = insts->count;
   APUSH(*insts, ((json_inst_t){ .inst = inst }));

   rpt_stats_t own = {};
   cover_obj_t root = cover_get_obj(db, inst, COV_ATTR_ROOT);
   json_scope_stats(db, inst, root, &own);

   rpt_stats_t total = own;

   cover_iter_t it = cover_begin(db, inst, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&it, &child)) {
      rpt_stats_t sub = json_collect_inst(db, child, insts);
      json_merge_stats(&total, &sub);
   }

   insts->items[idx].own = own;
   insts->items[idx].total = total;
   return total;
}

static void json_emit_assertions_scope(const cover_data_t *db, cover_obj_t inst,
                                       ident_t inst_hier, cover_obj_t scope,
                                       const char *relative, FILE *f,
                                       bool *first)
{
   static const char *const status_str[] = {
      [ASSERT_STATUS_EXCLUDED]     = "excluded",
      [ASSERT_STATUS_FAILED]       = "failed",
      [ASSERT_STATUS_ZERO_ATTEMPT] = "zero_attempt",
      [ASSERT_STATUS_VACUOUS_ONLY] = "vacuous_only",
      [ASSERT_STATUS_UNPASSED]     = "unpassed",
      [ASSERT_STATUS_COVERED]      = "covered",
   };

   cover_iter_t item_it = cover_begin(db, scope, COV_REL_ITEMS);
   cover_obj_t item;
   while (cover_next(&item_it, &item)) {
      if (cover_get_kind(db, item) != COV_ITEM_ASSERTION)
         continue;

      cover_assert_info_t info;
      cover_get_assert_info(db, item, NULL, &info);

      if (!*first)
         fputs(",\n", f);
      *first = false;

      fputs("    {\"hier\":", f);
      json_print_string(f, info.base_hier ? istr(info.base_hier) : "");
      fputs(",\"instance\":", f);
      json_print_string(f, inst_hier ? istr(inst_hier) : "");
      fputs(",\"label\":", f);
      if (info.label != NULL && istr(info.label)[0] != '\0')
         json_print_string(f, istr(info.label));
      else
         fputs("null", f);

      fputs(",\"kind\":", f);
      json_print_string(f, info.kind_str);
      fputs(",\"language\":", f);
      json_print_string(f, info.lang_str);

      loc_t loc = cover_get_loc(db, item, COV_ATTR_LOC);
      json_emit_loc(f, &loc, relative);

      fprintf(f, ",\"attempts\":%d,\"passes\":%d,\"vacuous\":%d"
              ",\"failures\":%d,\"disabled\":%d"
              ",\"covered\":%s,\"excluded\":%s,\"status\":",
              info.counts[0], info.counts[1], info.counts[2],
              info.counts[3], info.counts[4],
              info.covered ? "true" : "false",
              info.excluded ? "true" : "false");
      json_print_string(f, status_str[info.status]);
      fputc('}', f);
   }

   cover_iter_t child_it = cover_begin(db, scope, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child)) {
      if (cover_equals(cover_get_obj(db, child, COV_ATTR_INST), inst))
         json_emit_assertions_scope(db, inst, inst_hier, child, relative, f,
                                    first);
   }
}

static void json_emit_functional_scope(const cover_data_t *db, cover_obj_t inst,
                                       ident_t inst_hier, cover_obj_t scope,
                                       const char *relative, FILE *f,
                                       bool *first)
{
   cover_iter_t item_it = cover_begin(db, scope, COV_REL_ITEMS);
   cover_obj_t item;
   while (cover_next(&item_it, &item)) {
      if (cover_get_kind(db, item) != COV_ITEM_FUNCTIONAL)
         continue;

      ident_t label = cover_get_ident(db, item, COV_ATTR_FUNC_NAME);
      const int32_t atleast = cover_get_threshold(db, item);
      loc_t loc = cover_get_loc(db, item, COV_ATTR_LOC);

      cover_iter_t bin_it = cover_begin(db, item, COV_REL_BINS);
      cover_obj_t bin;
      while (cover_next(&bin_it, &bin)) {
         ident_t hier = cover_get_ident(db, bin, COV_ATTR_HIER);
         const int32_t hits =
            (int32_t)cover_get_u32(db, bin, COV_ATTR_DATA, 0);
         const bool excluded =
            !!(cover_get_flags(db, bin) & COV_FLAG_EXCLUDED);
         const bool covered = !excluded && hits >= atleast && atleast > 0;

         if (!*first)
            fputs(",\n", f);
         *first = false;

         fputs("    {\"hier\":", f);
         json_print_string(f, hier ? istr(hier) : "");
         fputs(",\"instance\":", f);
         json_print_string(f, inst_hier ? istr(inst_hier) : "");
         fputs(",\"label\":", f);
         if (label != NULL && istr(label)[0] != '\0')
            json_print_string(f, istr(label));
         else
            fputs("null", f);

         json_emit_loc(f, &loc, relative);

         fprintf(f, ",\"hits\":%d,\"atleast\":%d,\"covered\":%s"
                 ",\"excluded\":%s}",
                 hits, atleast, covered ? "true" : "false",
                 excluded ? "true" : "false");
      }
   }

   cover_iter_t child_it = cover_begin(db, scope, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child)) {
      if (cover_equals(cover_get_obj(db, child, COV_ATTR_INST), inst))
         json_emit_functional_scope(db, inst, inst_hier, child, relative, f,
                                    first);
   }
}

void cover_export_json(cover_data_t *data, FILE *f, const char *relative)
{
   assert(data != NULL);
   assert(f != NULL);

   json_inst_array_t insts = AINIT;
   rpt_stats_t totals = {};

   cover_iter_t it = cover_begin(data, COVER_NULL_OBJ, COV_REL_CHILDREN);
   cover_obj_t root_inst;
   while (cover_next(&it, &root_inst)) {
      rpt_stats_t sub = json_collect_inst(data, root_inst, &insts);
      json_merge_stats(&totals, &sub);
   }

   cover_obj_t root0 = cover_at(data, COVER_NULL_OBJ, COV_REL_CHILDREN, 0);
   ident_t work_name = NULL;
   if (!cover_is_null(root0))
      work_name = cover_get_ident(data, root0, COV_ATTR_LIB_NAME);

   fputs("{\n  \"schema\":1,\n  \"library\":", f);
   json_print_string(f, work_name ? istr(work_name) : "");

   static const struct {
      cover_mask_t bit;
      const char  *name;
   } mask_names[] = {
      { COVER_MASK_STMT,       "statement"  },
      { COVER_MASK_BRANCH,     "branch"     },
      { COVER_MASK_TOGGLE,     "toggle"     },
      { COVER_MASK_EXPRESSION, "expression" },
      { COVER_MASK_STATE,      "fsm-state"  },
      { COVER_MASK_FUNCTIONAL, "functional" },
      { COVER_MASK_ASSERTION,  "assertion"  },
   };

   const cover_mask_t mask = cover_get_u32(data, COVER_NULL_OBJ,
                                           COV_ATTR_MASK, 0);
   fputs(",\n  \"mask\":[", f);
   bool first_mask = true;
   for (int i = 0; i < ARRAY_LEN(mask_names); i++) {
      if (mask & mask_names[i].bit) {
         if (!first_mask)
            fputc(',', f);
         first_mask = false;
         json_print_string(f, mask_names[i].name);
      }
   }

   fputs("],\n  \"totals\":", f);
   json_emit_stats(f, &totals);

   fputs(",\n  \"instances\":[", f);
   for (unsigned i = 0; i < insts.count; i++) {
      const json_inst_t *ji = &insts.items[i];
      ident_t path = cover_get_ident(data, ji->inst, COV_ATTR_HIER);
      ident_t unit = cover_get_ident(data, ji->inst, COV_ATTR_BLOCK_NAME);
      cover_obj_t parent = cover_get_obj(data, ji->inst, COV_ATTR_PARENT);
      cover_obj_t root = cover_get_obj(data, ji->inst, COV_ATTR_ROOT);
      loc_t loc = cover_get_loc(data, root, COV_ATTR_LOC);

      const bool is_generate =
         !cover_is_null(parent)
         && cover_get_kind(data, root) != CSCOPE_MODULE
         && (unit == NULL || ident_from(unit, '-') == NULL);

      fputs(i == 0 ? "\n" : ",\n", f);
      fputs("    {\"path\":", f);
      json_print_string(f, path ? istr(path) : "");
      fputs(",\"unit\":", f);
      if (unit != NULL)
         json_print_string(f, istr(unit));
      else
         fputs("null", f);

      json_emit_loc(f, &loc, relative);
      fprintf(f, ",\"generate\":%s,\"own\":", is_generate ? "true" : "false");
      json_emit_stats(f, &ji->own);
      fputs(",\"total\":", f);
      json_emit_stats(f, &ji->total);
      fputc('}', f);
   }
   fputs(insts.count > 0 ? "\n  ]" : "]", f);

   fputs(",\n  \"assertions\":[", f);
   bool first_assert = true;
   for (unsigned i = 0; i < insts.count; i++) {
      cover_obj_t inst = insts.items[i].inst;
      ident_t inst_hier = cover_get_ident(data, inst, COV_ATTR_HIER);
      cover_obj_t root = cover_get_obj(data, inst, COV_ATTR_ROOT);
      json_emit_assertions_scope(data, inst, inst_hier, root, relative, f,
                                 &first_assert);
   }
   fputs(first_assert ? "]" : "\n  ]", f);

   fputs(",\n  \"functional\":[", f);
   bool first_func = true;
   for (unsigned i = 0; i < insts.count; i++) {
      cover_obj_t inst = insts.items[i].inst;
      ident_t inst_hier = cover_get_ident(data, inst, COV_ATTR_HIER);
      cover_obj_t root = cover_get_obj(data, inst, COV_ATTR_ROOT);
      json_emit_functional_scope(data, inst, inst_hier, root, relative, f,
                                 &first_func);
   }
   fputs(first_func ? "]\n}\n" : "\n  ]\n}\n", f);

   ACLEAR(insts);
}

////////////////////////////////////////////////////////////////////////////////
// LCOV tracefile export

typedef struct {
   unsigned lineno;
   uint64_t hits;
} lcov_line_t;

typedef struct {
   loc_t       loc;
   cover_src_t source;
   bool        has_true;
   bool        has_false;
   bool        has_choice;
   uint64_t    hits_true;
   uint64_t    hits_false;
   uint64_t    hits_choice;
} lcov_branch_t;

typedef struct {
   char             *path;
   A(lcov_line_t)    lines;
   A(lcov_branch_t)  branches;
} lcov_file_t;

typedef struct {
   const cover_data_t *data;
   const char         *relative;
   hash_t             *file_map;
   A(lcov_file_t *)    files;
} lcov_report_t;

static lcov_file_t *lcov_get_file(lcov_report_t *report, const loc_t *loc)
{
   LOCAL_TEXT_BUF tb = tb_new();
   get_relative_path(tb, report->relative, loc_file_str(loc));

   ident_t key = ident_new(tb_get(tb));
   lcov_file_t *lf = hash_get(report->file_map, key);
   if (lf != NULL)
      return lf;

   lf = xcalloc(sizeof(lcov_file_t));
   lf->path = tb_claim(tb);

   hash_put(report->file_map, key, lf);
   APUSH(report->files, lf);
   return lf;
}

static lcov_line_t *lcov_get_line(lcov_file_t *lf, unsigned lineno)
{
   if (lf->lines.count > 0) {
      lcov_line_t *last = &lf->lines.items[lf->lines.count - 1];
      if (last->lineno == lineno)
         return last;

      for (unsigned i = 0; i < lf->lines.count - 1; i++) {
         if (lf->lines.items[i].lineno == lineno)
            return &lf->lines.items[i];
      }
   }

   APUSH(lf->lines, ((lcov_line_t){ .lineno = lineno }));
   return &ATOP(lf->lines);
}

static lcov_branch_t *lcov_get_branch(lcov_file_t *lf, const loc_t *loc,
                                      cover_src_t source)
{
   for (unsigned i = 0; i < lf->branches.count; i++) {
      lcov_branch_t *b = &lf->branches.items[i];
      if (b->source == source && loc_eq(&b->loc, loc))
         return b;
   }

   APUSH(lf->branches, ((lcov_branch_t){
      .loc    = *loc,
      .source = source,
   }));
   return &ATOP(lf->branches);
}

static void lcov_collect_scope(lcov_report_t *report, cover_obj_t inst,
                               cover_obj_t scope)
{
   cover_iter_t item_it = cover_begin(report->data, scope, COV_REL_ITEMS);
   cover_obj_t item;
   while (cover_next(&item_it, &item)) {
      const cover_item_kind_t kind = cover_get_kind(report->data, item);
      if (kind != COV_ITEM_STMT && kind != COV_ITEM_BRANCH)
         continue;

      loc_t loc = cover_get_loc(report->data, item, COV_ATTR_LOC);
      if (loc.file_ref == FILE_INVALID || loc_file_str(&loc) == NULL
          || loc.first_line == LINE_INVALID || loc.first_line == 0)
         continue;

      switch (kind) {
      case COV_ITEM_STMT:
         {
            cover_obj_t bin = cover_at(report->data, item, COV_REL_BINS, 0);
            if (cover_bin_is_excluded(report->data, bin))
               continue;

            lcov_file_t *lf = lcov_get_file(report, &loc);
            lcov_line_t *l = lcov_get_line(lf, loc.first_line);
            l->hits += cover_get_u32(report->data, bin, COV_ATTR_DATA, 0);
         }
         break;

      case COV_ITEM_BRANCH:
         {
            cover_obj_t bins[2];
            int nbins = cover_rel(report->data, item, COV_REL_BINS, 0, bins, 2);
            assert(nbins <= ARRAY_LEN(bins));

            bool any_active = false;
            for (int j = 0; j < nbins; j++) {
               if (!cover_bin_is_excluded(report->data, bins[j]))
                  any_active = true;
            }
            if (!any_active)
               continue;

            const cover_src_t source =
               cover_get_u32(report->data, item, COV_ATTR_SOURCE,
                             COV_SRC_UNKNOWN);
            lcov_file_t *lf = lcov_get_file(report, &loc);
            lcov_branch_t *b = lcov_get_branch(lf, &loc, source);

            for (int j = 0; j < nbins; j++) {
               if (cover_bin_is_excluded(report->data, bins[j]))
                  continue;

               const uint32_t data =
                  cover_get_u32(report->data, bins[j], COV_ATTR_DATA, 0);
               const cover_flags_t flags =
                  cover_get_flags(report->data, bins[j]);

               if (flags & COV_FLAG_TRUE) {
                  b->has_true = true;
                  b->hits_true += data;
               }
               if (flags & COV_FLAG_FALSE) {
                  b->has_false = true;
                  b->hits_false += data;
               }
               if (flags & COV_FLAG_CHOICE) {
                  b->has_choice = true;
                  b->hits_choice += data;
               }
            }
         }
         break;

      default:
         break;
      }
   }

   cover_iter_t child_it = cover_begin(report->data, scope, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&child_it, &child)) {
      if (cover_equals(cover_get_obj(report->data, child, COV_ATTR_INST), inst))
         lcov_collect_scope(report, inst, child);
   }
}

static void lcov_collect_inst(lcov_report_t *report, cover_obj_t inst)
{
   cover_obj_t root = cover_get_obj(report->data, inst, COV_ATTR_ROOT);
   lcov_collect_scope(report, inst, root);

   cover_iter_t it = cover_begin(report->data, inst, COV_REL_CHILDREN);
   cover_obj_t child;
   while (cover_next(&it, &child))
      lcov_collect_inst(report, child);
}

static int lcov_cmp_file(const void *a, const void *b)
{
   const lcov_file_t *fa = *(const lcov_file_t *const *)a;
   const lcov_file_t *fb = *(const lcov_file_t *const *)b;
   return strcmp(fa->path, fb->path);
}

static int lcov_cmp_line(const void *a, const void *b)
{
   const lcov_line_t *la = a;
   const lcov_line_t *lb = b;
   return (la->lineno > lb->lineno) - (la->lineno < lb->lineno);
}

static int lcov_cmp_branch(const void *a, const void *b)
{
   const lcov_branch_t *ba = a;
   const lcov_branch_t *bb = b;
   if (ba->loc.first_line != bb->loc.first_line)
      return (ba->loc.first_line > bb->loc.first_line)
         - (ba->loc.first_line < bb->loc.first_line);
   if (ba->loc.first_column != bb->loc.first_column)
      return (ba->loc.first_column > bb->loc.first_column)
         - (ba->loc.first_column < bb->loc.first_column);
   return (ba->source > bb->source) - (ba->source < bb->source);
}

static void lcov_emit_brda(FILE *f, unsigned lineno, unsigned block,
                           unsigned branch, uint64_t hits,
                           uint64_t block_total, unsigned *brf, unsigned *brh)
{
   (*brf)++;
   if (hits > 0) {
      (*brh)++;
      fprintf(f, "BRDA:%u,%u,%u,%" PRIu64 "\n", lineno, block, branch, hits);
   }
   else if (block_total > 0)
      fprintf(f, "BRDA:%u,%u,%u,0\n", lineno, block, branch);
   else
      fprintf(f, "BRDA:%u,%u,%u,-\n", lineno, block, branch);
}

void cover_export_lcov(const cover_data_t *db, FILE *f, const char *relative)
{
   assert(db != NULL);
   assert(f != NULL);

   lcov_report_t report = {
      .data     = db,
      .relative = relative,
      .file_map = hash_new(64),
      .files    = AINIT,
   };

   cover_iter_t it = cover_begin(db, COVER_NULL_OBJ, COV_REL_CHILDREN);
   cover_obj_t root;
   while (cover_next(&it, &root))
      lcov_collect_inst(&report, root);

   cover_obj_t root0 = cover_at(db, COVER_NULL_OBJ, COV_REL_CHILDREN, 0);
   ident_t top_name = NULL;
   if (!cover_is_null(root0)) {
      top_name = cover_get_ident(db, root0, COV_ATTR_NAME);
      if (top_name == NULL)
         top_name = cover_get_ident(db, root0, COV_ATTR_LIB_NAME);
   }

   if (report.files.count > 1)
      qsort(report.files.items, report.files.count, sizeof(lcov_file_t *),
            lcov_cmp_file);

   for (unsigned i = 0; i < report.files.count; i++) {
      lcov_file_t *lf = report.files.items[i];
      if (lf->lines.count == 0 && lf->branches.count == 0)
         continue;

      fprintf(f, "TN:%s\n", top_name ? istr(top_name) : "");
      fprintf(f, "SF:%s\n", lf->path);

      if (lf->lines.count > 1)
         qsort(lf->lines.items, lf->lines.count, sizeof(lcov_line_t),
               lcov_cmp_line);

      unsigned lh = 0;
      for (unsigned j = 0; j < lf->lines.count; j++) {
         const lcov_line_t *l = &lf->lines.items[j];
         fprintf(f, "DA:%u,%" PRIu64 "\n", l->lineno, l->hits);
         if (l->hits > 0)
            lh++;
      }
      fprintf(f, "LF:%u\n", lf->lines.count);
      fprintf(f, "LH:%u\n", lh);

      if (lf->branches.count > 0) {
         if (lf->branches.count > 1)
            qsort(lf->branches.items, lf->branches.count,
                  sizeof(lcov_branch_t), lcov_cmp_branch);

         unsigned brf = 0, brh = 0;
         unsigned cur_line = 0, block_idx = 0;
         for (unsigned j = 0; j < lf->branches.count; j++) {
            const lcov_branch_t *b = &lf->branches.items[j];
            if (b->loc.first_line != cur_line) {
               cur_line = b->loc.first_line;
               block_idx = 0;
            }
            else
               block_idx++;

            const uint64_t block_total =
               (b->has_true ? b->hits_true : 0)
               + (b->has_false ? b->hits_false : 0)
               + (b->has_choice ? b->hits_choice : 0);

            unsigned branch_idx = 0;
            if (b->has_true)
               lcov_emit_brda(f, cur_line, block_idx, branch_idx++,
                              b->hits_true, block_total, &brf, &brh);
            if (b->has_false)
               lcov_emit_brda(f, cur_line, block_idx, branch_idx++,
                              b->hits_false, block_total, &brf, &brh);
            if (b->has_choice)
               lcov_emit_brda(f, cur_line, block_idx, branch_idx++,
                              b->hits_choice, block_total, &brf, &brh);
         }
         if (brf > 0) {
            fprintf(f, "BRF:%u\n", brf);
            fprintf(f, "BRH:%u\n", brh);
         }
      }

      fputs("end_of_record\n", f);
   }

   for (unsigned i = 0; i < report.files.count; i++) {
      lcov_file_t *lf = report.files.items[i];
      ACLEAR(lf->lines);
      ACLEAR(lf->branches);
      free(lf->path);
      free(lf);
   }
   ACLEAR(report.files);
   hash_free(report.file_map);
}
