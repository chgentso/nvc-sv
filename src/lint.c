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
#include "lint.h"
#include "parse.h"
#include "option.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
   loc_t       loc;
   lint_rule_t rule;
   ident_t     name;
   const char *what;
   bool        written;   // Removing it would leave assignments
} lint_decl_t;

typedef A(lint_decl_t) decl_list_t;

static decl_list_t  pending = AINIT;
static hset_t      *hier_names = NULL;
static hset_t      *visited = NULL;

static const struct {
   const char  *name;
   lint_rule_t  rule;
   const char  *languages;   // vhdl, verilog or both
   const char  *phase;       // analysis or elaboration
   const char  *description;
} rule_names[] = {
   { "unused",   LINT_UNUSED,   "vhdl,verilog", "elaboration",
     "Declaration that is never read" },
   { "undriven", LINT_UNDRIVEN, "vhdl,verilog", "elaboration",
     "Signal or variable that is read but never assigned" },
   { "width",    LINT_WIDTH,    "verilog",      "analysis",
     "Assignment or connection that truncates a value" },
   { "latch",    LINT_LATCH,    "vhdl,verilog", "analysis",
     "Combinational process that infers a latch" },
   { "sensitivity", LINT_SENSITIVITY, "vhdl", "analysis",
     "Signal read in a process but missing from its sensitivity list" },
   { "implicit-net", LINT_IMPLICIT, "verilog",    "analysis",
     "Net that is declared implicitly by its use" },
   { "blocking", LINT_BLOCKING, "verilog",      "analysis",
     "Variable assigned with blocking and non-blocking assignments" },
   { "case-default", LINT_CASEDEF, "verilog",   "analysis",
     "Case statement in combinational code without a default" },
   { "unconnected", LINT_UNCONN, "verilog",     "elaboration",
     "Input port left open in an instantiation" },
   { "multidriven", LINT_MULTI, "verilog",      "analysis",
     "Variable assigned as a whole by more than one always block" },
   { "partial",  LINT_PARTIAL,  "vhdl,verilog", "analysis",
     "Note that only part of a unit with errors was checked" },
};

void lint_list_rules(void)
{
   // One line per rule: name, languages, phase, default and description
   // separated by tabs

   for (int i = 0; i < ARRAY_LEN(rule_names); i++)
      printf("%s\t%s\t%s\toff\t%s\n", rule_names[i].name,
             rule_names[i].languages, rule_names[i].phase,
             rule_names[i].description);
}

static const char *rule_name(lint_rule_t rule)
{
   for (int i = 0; i < ARRAY_LEN(rule_names); i++) {
      if (rule_names[i].rule == rule)
         return rule_names[i].name;
   }

   return "all";
}

static bool lookup_rule(const char *name, size_t len, lint_rule_t *rule)
{
   if (len == 3 && strncasecmp(name, "all", 3) == 0) {
      *rule = LINT_ALL;
      return true;
   }

   for (int i = 0; i < ARRAY_LEN(rule_names); i++) {
      if (strlen(rule_names[i].name) == len
          && strncasecmp(name, rule_names[i].name, len) == 0) {
         *rule = rule_names[i].rule;
         return true;
      }
   }

   return false;
}

void lint_parse_option(const char *arg)
{
   int mask = 0;
   bool first = true;

   if (arg != NULL && strcmp(arg, "list") == 0) {
      lint_list_rules();
      exit(EXIT_SUCCESS);
   }
   else if (arg == NULL || *arg == '\0')
      mask = LINT_ALL;
   else {
      for (const char *p = arg; *p != '\0'; first = false) {
         const char *end = strchr(p, ',') ?: p + strlen(p);

         bool remove = false;
         const char *word = p;
         if (*word == '-' || *word == '+') {
            remove = *word == '-';
            word++;
         }

         lint_rule_t rule;
         if (end - word == 4 && strncasecmp(word, "none", 4) == 0) {
            mask = 0;
            rule = 0;
         }
         else if (!lookup_rule(word, end - word, &rule))
         {
            LOCAL_TEXT_BUF tb = tb_new();
            for (int i = 0; i < ARRAY_LEN(rule_names); i++)
               tb_printf(tb, "%s, ", rule_names[i].name);

            fatal("invalid lint rule '%.*s': valid rules are %sall and none",
                  (int)(end - p), p, tb_get(tb));
         }

         if (remove) {
            // A list starting with a removal means all rules but those
            if (first)
               mask = LINT_ALL;
            mask &= ~rule;
         }
         else
            mask |= rule;

         p = *end == ',' ? end + 1 : end;
      }
   }

   opt_set_int(OPT_LINT, mask);
}

////////////////////////////////////////////////////////////////////////////////
// Error regions

typedef struct {
   file_ref_t file;
   unsigned   first_line;
   unsigned   last_line;
   unsigned   first_column;
} error_region_t;

typedef A(error_region_t) region_list_t;

static region_list_t errors = AINIT;
static region_list_t syntax_errors = AINIT;
static region_list_t damage = AINIT;   // Skipped or closed by insertion
static bool          unlocated_error = false;
static bool          regions_on = false;   // Kept for a scan

void lint_set_regions(bool on)
{
   regions_on = on;
}

static bool regions_active(void)
{
   return regions_on || lint_enabled(LINT_ALL);
}

void lint_errors_reset(void)
{
   ACLEAR(errors);
   ACLEAR(syntax_errors);
   ACLEAR(damage);
   unlocated_error = false;
}

static void note_region(region_list_t *list, const loc_t *loc)
{
   const error_region_t r = {
      .file         = loc->file_ref,
      .first_line   = loc->first_line,
      .last_line    = loc->first_line + loc->line_delta,
      .first_column = loc->first_column,
   };
   APUSH(*list, r);
}

void lint_note_error(const loc_t *loc)
{
   if (!regions_active())
      return;
   else if (loc == NULL || loc_invalid_p(loc))
      unlocated_error = true;
   else
      note_region(&errors, loc);
}

void lint_note_syntax_error(const loc_t *loc)
{
   if (!regions_active())
      return;
   else if (loc == NULL || loc_invalid_p(loc))
      unlocated_error = true;
   else
      note_region(&syntax_errors, loc);
}

void lint_note_damage(const loc_t *from, const loc_t *to)
{
   if (!regions_active())
      return;
   else if (loc_invalid_p(from) || loc_invalid_p(to)
            || from->file_ref != to->file_ref)
      return;

   const error_region_t r = {
      .file         = from->file_ref,
      .first_line   = from->first_line,
      .last_line    = MAX(from->first_line + from->line_delta,
                          to->first_line + to->line_delta),
      .first_column = from->first_column,
   };
   APUSH(syntax_errors, r);
   APUSH(damage, r);
}

static bool span_overlaps(const region_list_t *list, const loc_t *span)
{
   const unsigned last = span->first_line + span->line_delta;

   for (unsigned i = 0; i < list->count; i++) {
      const error_region_t *r = &(list->items[i]);
      if (r->file == span->file_ref && r->first_line <= last
          && r->last_line >= span->first_line)
         return true;
   }

   return false;
}

bool lint_span_has_error(const loc_t *span)
{
   if (unlocated_error || loc_invalid_p(span))
      return true;

   return span_overlaps(&errors, span) || span_overlaps(&syntax_errors, span);
}

bool lint_span_syntax_damaged(const loc_t *span)
{
   // Only what the parser could not read: errors for what is missing from
   // a scan do not count
   return !loc_invalid_p(span) && span_overlaps(&syntax_errors, span);
}

static int cmp_region(const void *a, const void *b)
{
   const error_region_t *x = a, *y = b;
   return x->first_line < y->first_line ? -1 : x->first_line > y->first_line;
}

void lint_damaged_spans(file_ref_t file, text_buf_t *out)
{
   region_list_t list = AINIT;
   for (unsigned i = 0; i < syntax_errors.count; i++) {
      if (syntax_errors.items[i].file == file)
         APUSH(list, syntax_errors.items[i]);
   }

   qsort(list.items, list.count, sizeof(error_region_t), cmp_region);

   unsigned n = 0;
   for (unsigned i = 0; i < list.count; ) {
      unsigned first = list.items[i].first_line, last = list.items[i].last_line;
      for (i++; i < list.count && list.items[i].first_line <= last + 1; i++)
         last = MAX(last, list.items[i].last_line);

      tb_printf(out, "%s[%u,%u]", n++ > 0 ? "," : "", first, last);
   }

   ACLEAR(list);
}

bool lint_span_has_damage(const loc_t *span)
{
   if (unlocated_error || loc_invalid_p(span))
      return true;

   return span_overlaps(&damage, span);
}

bool lint_span_has_syntax_error(const loc_t *span)
{
   if (unlocated_error || loc_invalid_p(span))
      return true;

   return span_overlaps(&syntax_errors, span);
}

bool lint_after_syntax_error(const loc_t *unit, const loc_t *at)
{
   if (unlocated_error || loc_invalid_p(unit) || loc_invalid_p(at))
      return true;

   // A unit is checked as soon as it has been parsed so the errors seen
   // so far at or after its start are the ones inside it.  The location of
   // the unit is not reliable for its end.
   bool found = false;
   unsigned line = 0, col = 0;
   for (unsigned i = 0; i < syntax_errors.count; i++) {
      const error_region_t *r = &(syntax_errors.items[i]);
      if (r->file != unit->file_ref || r->first_line < unit->first_line)
         continue;

      if (!found || r->first_line < line
          || (r->first_line == line && r->first_column < col)) {
         found = true;
         line = r->first_line;
         col = r->first_column;
      }
   }

   if (!found || at->file_ref != unit->file_ref)
      return false;

   return at->first_line > line
      || (at->first_line == line && at->first_column >= col);
}

unsigned lint_syntax_error_count(void)
{
   return syntax_errors.count;
}

unsigned lint_error_count(void)
{
   return errors.count + syntax_errors.count + (unlocated_error ? 1 : 0);
}

bool lint_unit_has_syntax_error(const loc_t *unit)
{
   if (unlocated_error || loc_invalid_p(unit))
      return true;

   for (unsigned i = 0; i < syntax_errors.count; i++) {
      const error_region_t *r = &(syntax_errors.items[i]);
      if (r->file == unit->file_ref && r->first_line >= unit->first_line)
         return true;
   }

   return false;
}

bool lint_trusted(const loc_t *unit, const loc_t *construct)
{
   // Level B: when the parser recovers a construct that starts after an
   // error is as good as any other unless the error or a place where the
   // parser skipped or closed text overlaps it
   if (parse_recovery())
      return !lint_span_has_error(construct);

   return !lint_span_has_error(construct)
      && !lint_after_syntax_error(unit, construct);
}

void lint_partial_note(const loc_t *loc, unsigned skipped)
{
   if (!lint_enabled(LINT_PARTIAL) || lint_suppressed(loc, LINT_PARTIAL))
      return;

   diag_t *d = diag_new(DIAG_NOTE, loc);
   diag_rule(d, rule_name(LINT_PARTIAL));

   if (skipped > 0)
      diag_printf(d, "lint is partial for this unit: whole-unit rules and "
                  "%u construct%s with errors were not checked", skipped,
                  skipped == 1 ? "" : "s");
   else
      diag_printf(d, "lint is partial for this unit: whole-unit rules were "
                  "not checked");

   diag_emit(d);
}

bool lint_enabled(lint_rule_t rule)
{
   return (opt_get_int(OPT_LINT) & rule) != 0;
}

static bool line_suppresses(const loc_t *loc, int delta, lint_rule_t rule)
{
   if (loc->first_line < delta)
      return false;

   loc_t at = *loc;
   at.first_line -= delta;
   at.line_delta = 0;

   const char *line = loc_get_source(&at);
   if (line == NULL)
      return false;

   const char *eol = line;
   while (*eol != '\0' && *eol != '\n')
      eol++;

   static const char key[] = "nvc lint_off";
   const size_t klen = sizeof(key) - 1;

   for (const char *p = line; p + klen <= eol; p++) {
      if (strncmp(p, key, klen) != 0)
         continue;

      // An empty list of rules suppresses everything
      const char *w = p + klen;
      bool any = false;
      for (;;) {
         while (w < eol && (*w == ' ' || *w == '\t' || *w == ','))
            w++;

         const char *start = w;
         while (w < eol && (isalnum((unsigned char)*w) || *w == '_'
                            || *w == '-'))
            w++;

         if (w == start)
            break;

         any = true;

         lint_rule_t named;
         if (lookup_rule(start, w - start, &named) && (named & rule))
            return true;
      }

      if (!any)
         return true;
   }

   return false;
}

bool lint_suppressed(const loc_t *loc, lint_rule_t rule)
{
   if (loc_invalid_p(loc))
      return false;

   return line_suppresses(loc, 0, rule) || line_suppresses(loc, 1, rule);
}

bool lint_name_at(const loc_t *loc, const char *name)
{
   // Declarations made up by the compiler are not at a place where
   // their name is written
   const char *line = loc_get_source(loc);
   if (line == NULL)
      return true;

   const char *dollar = strchr(name, '$');
   const size_t len = dollar != NULL ? dollar - name : strlen(name);

   for (unsigned i = 0; i < loc->first_column; i++) {
      if (line[i] == '\0' || line[i] == '\n')
         return true;
   }

   return strncasecmp(line + loc->first_column, name, len) == 0;
}

diag_t *lint_diag(const loc_t *loc, lint_rule_t rule)
{
   if (!lint_enabled(rule) || lint_suppressed(loc, rule))
      return NULL;

   diag_t *d = diag_new(DIAG_WARN, loc);
   diag_rule(d, rule_name(rule));
   return d;
}

void lint_warn(const loc_t *loc, lint_rule_t rule, const char *fmt, ...)
{
   diag_t *d = lint_diag(loc, rule);
   if (d == NULL)
      return;

   va_list ap;
   va_start(ap, fmt);
   diag_vprintf(d, fmt, ap);
   va_end(ap);

   diag_emit(d);
}

void lint_declaration(const loc_t *loc, lint_rule_t rule, ident_t name,
                      const char *what)
{
   lint_declaration_written(loc, rule, name, what, false);
}

void lint_declaration_written(const loc_t *loc, lint_rule_t rule, ident_t name,
                              const char *what, bool written)
{
   if (!lint_enabled(rule))
      return;

   lint_decl_t d = { *loc, rule, name, what, written };
   APUSH(pending, d);
}

void lint_hier_name(ident_t name)
{
   if (hier_names == NULL)
      hier_names = hset_new(64);

   hset_insert(hier_names, name);
}

bool lint_first_visit(const void *key)
{
   if (visited == NULL)
      visited = hset_new(64);

   if (hset_contains(visited, key))
      return false;

   hset_insert(visited, key);
   return true;
}

static bool lint_removable_signal(const loc_t *loc, loc_t *line_loc)
{
   // True if the VHDL signal declaration of a single name is alone on its
   // line so that the line can be removed, and the location of the line
   // without its newline

   const char *line = loc_get_source(loc);
   if (line == NULL)
      return false;

   const char *eol = line;
   while (*eol != '\0' && *eol != '\n')
      eol++;

   // Only "signal" before the name
   const char *p = line;
   while (p < eol && isspace((unsigned char)*p))
      p++;
   if (eol - p < 7 || strncasecmp(p, "signal", 6) != 0
       || !isspace((unsigned char)p[6]))
      return false;

   p += 6;
   while (p < eol && isspace((unsigned char)*p))
      p++;
   if (p != line + loc->first_column)
      return false;

   // The declaration has a single name and ends on this line
   const char *colon = NULL;
   for (const char *q = p; q < eol; q++) {
      if (*q == ',')
         return false;
      else if (*q == ':') {
         colon = q;
         break;
      }
   }

   if (colon == NULL)
      return false;

   const char *semi = memchr(colon, ';', eol - colon);
   if (semi == NULL)
      return false;

   // Nothing but a comment follows
   const char *r = semi + 1;
   while (r < eol && isspace((unsigned char)*r))
      r++;
   if (r != eol && !(eol - r >= 2 && r[0] == '-' && r[1] == '-'))
      return false;

   // No other quote or comment before the semicolon that could hide it
   for (const char *q = colon; q < semi; q++) {
      if (*q == '-' && q[1] == '-')
         return false;
   }

   const size_t len = eol - line;
   if (len == 0)
      return false;

   *line_loc = get_loc(loc->first_line, 0, loc->first_line, len - 1,
                       loc->file_ref);
   return !loc_invalid_p(line_loc);
}

static bool lint_removable_vlog_decl(const loc_t *loc, loc_t *line_loc)
{
   // True if the Verilog net or variable declaration of a single name is
   // alone on its line so that the line can be removed

   const char *line = loc_get_source(loc);
   if (line == NULL)
      return false;

   const char *eol = line;
   while (*eol != '\0' && *eol != '\n')
      eol++;

   const char *name = line + loc->first_column;
   if (name > eol)
      return false;

   const char *p = line;
   while (p < name && isspace((unsigned char)*p))
      p++;

   // The text before the name is a type with no list, port or initial value
   if (p >= name)
      return false;

   static const char *const not_decl[] = {
      "input", "output", "inout", "parameter", "localparam", "ref", "task",
      "function", "typedef", "module", "interface", "class",
   };

   for (unsigned i = 0; i < ARRAY_LEN(not_decl); i++) {
      const size_t n = strlen(not_decl[i]);
      if (strncmp(p, not_decl[i], n) == 0 && !isalnum((unsigned char)p[n])
          && p[n] != '_')
         return false;
   }

   for (const char *q = p; q < name; q++) {
      if (strchr(",;(){}=/", *q))
         return false;
   }

   // Only the end of the declaration follows
   const char *r = name;
   while (r < eol && (isalnum((unsigned char)*r) || *r == '_' || *r == '$'))
      r++;
   while (r < eol && isspace((unsigned char)*r))
      r++;
   if (r >= eol || *r != ';')
      return false;

   r++;
   while (r < eol && isspace((unsigned char)*r))
      r++;
   if (r != eol && !(eol - r >= 2 && r[0] == '/' && r[1] == '/'))
      return false;

   const size_t len = eol - line;
   *line_loc = get_loc(loc->first_line, 0, loc->first_line, len - 1,
                       loc->file_ref);
   return !loc_invalid_p(line_loc);
}

void lint_flush(void)
{
   for (unsigned i = 0; i < pending.count; i++) {
      const lint_decl_t *d = &(pending.items[i]);

      if (hier_names != NULL && hset_contains(hier_names, d->name))
         continue;   // May be referenced from another scope

      if (lint_suppressed(&d->loc, d->rule))
         continue;

      // Names of variables hoisted out of a process have a suffix
      const char *str = istr(d->name);
      const char *dollar = strchr(str, '$');
      const int len = dollar != NULL ? dollar - str : (int)strlen(str);

      const char *msg = d->rule == LINT_UNUSED
         ? "%s '%.*s' is never read" : "%s '%.*s' is never assigned";

      diag_t *diag = diag_new(DIAG_WARN, &d->loc);
      diag_rule(diag, rule_name(d->rule));
      diag_printf(diag, msg, d->what, len, str);

      loc_t line_loc;
      if (d->rule == LINT_UNUSED && strcmp(d->what, "signal") == 0
          && lint_removable_signal(&d->loc, &line_loc))
         diag_fix(diag, &line_loc, "", "Remove the unused signal");
      else if (d->rule == LINT_UNUSED && !d->written
               && (strcmp(d->what, "net") == 0
                   || strcmp(d->what, "variable") == 0)
               && lint_removable_vlog_decl(&d->loc, &line_loc))
         diag_fix(diag, &line_loc, "", d->what[0] == 'n'
                  ? "Remove the unused net" : "Remove the unused variable");

      diag_emit(diag);
   }

   ACLEAR(pending);

   if (hier_names != NULL) {
      hset_free(hier_names);
      hier_names = NULL;
   }

   if (visited != NULL) {
      hset_free(visited);
      visited = NULL;
   }
}
