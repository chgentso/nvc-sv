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
#include "common.h"
#include "diag.h"
#include "fsm.h"
#include "ident.h"
#include "lint.h"
#include "parse.h"
#include "lib.h"
#include "option.h"
#include "phase.h"
#include "protect.h"
#include "scan.h"
#include "scandeps.h"
#include "vlog/vlog-util.h"
#include "tree.h"
#include "type.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-phase.h"

#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <ctype.h>
#include <strings.h>

typedef struct {
   text_buf_t *tb;
   text_buf_t *inst;
   ident_t    *seen;
   unsigned    nseen, maxseen;
} scan_ctx_t;

static void scan_json_str_ex(text_buf_t *tb, const char *str, bool latin1)
{
   const unsigned char *p = (const unsigned char *)str;
   const unsigned char *end = p + strlen(str);

   tb_append(tb, '"');
   while (p < end) {
      switch (*p) {
      case '"':  tb_cat(tb, "\\\""); p++; break;
      case '\\': tb_cat(tb, "\\\\"); p++; break;
      case '\n': tb_cat(tb, "\\n"); p++; break;
      case '\r': tb_cat(tb, "\\r"); p++; break;
      case '\t': tb_cat(tb, "\\t"); p++; break;
      default:
         if (*p < 0x20 || *p == 0x7f) {
            tb_printf(tb, "\\u%04x", *p);
            p++;
         }
         else if (*p >= 0x80) {
            if (!latin1) {
               const size_t n = utf8_valid_len(p, end);
               if (n > 0) {
                  for (size_t i = 0; i < n; i++)
                     tb_append(tb, p[i]);
                  p += n;
                  break;
               }
            }
            tb_append(tb, 0xc0 | (*p >> 6));
            tb_append(tb, 0x80 | (*p & 0x3f));
            p++;
         }
         else {
            tb_append(tb, *p);
            p++;
         }
      }
   }
   tb_append(tb, '"');
}

void scan_json_string(text_buf_t *tb, const char *str)
{
   scan_json_str_ex(tb, str, !utf8_is_valid(str));
}

static void scan_json_path(text_buf_t *tb, const char *str)
{
   scan_json_str_ex(tb, str, false);
}

static void scan_json_list_item(text_buf_t *tb, unsigned *count,
                                const char *str)
{
   if ((*count)++ > 0)
      tb_append(tb, ',');
   scan_json_string(tb, str);
}

static ident_t scan_unit_name(ident_t name)
{
   // Remove an architecture or package body suffix
   if (strchr(istr(name), '\\') == NULL) {
      ident_t base = ident_runtil(name, '-');
      if (base != name)
         return base;
   }

   return name;
}

static ident_t scan_resolve_work(ident_t name)
{
   // The name WORK is an alias for the working library in an instantiation
   ident_t lib = ident_until(name, '.');
   if (lib != name && ident_casecmp(lib, well_known(W_WORK)))
      return ident_prefix(lib_name(lib_work()), ident_from(name, '.'), '.');

   return name;
}

static void scan_instance_cb(tree_t inst, void *context)
{
   scan_ctx_t *ctx = context;

   ident_t name = NULL;
   switch (tree_class(inst)) {
   case C_COMPONENT:
   case C_ENTITY:
   case C_CONFIGURATION:
      if (tree_has_ident2(inst))
         name = scan_resolve_work(scan_unit_name(tree_ident2(inst)));
      break;
   default:
      break;
   }

   if (name == NULL)
      return;

   if (tree_class(inst) != C_COMPONENT)
      lib_scan_note(name);   // Checked when the unit is analysed

   for (unsigned i = 0; i < ctx->nseen; i++) {
      if (ctx->seen[i] == name)
         return;
   }

   if (ctx->nseen == ctx->maxseen) {
      ctx->maxseen = MAX(8, ctx->maxseen * 2);
      ctx->seen = xrealloc_array(ctx->seen, ctx->maxseen, sizeof(ident_t));
   }

   ctx->seen[ctx->nseen++] = name;

   if (ctx->nseen > 1)
      tb_append(ctx->inst, ',');
   scan_json_string(ctx->inst, istr(name));
}


// ---------------------------------------------------------------------
// Symbols and references (--scan --symbols)

typedef struct {
   text_buf_t *syms;
   text_buf_t *refs;
   text_buf_t *extra;  // Fields for the next symbol, see sym_extra_str
   unsigned    nsyms, nrefs;
   const char *file;
   bool        vhdl;
   bool        any_case;   // Compare names without regard to case
   loc_t       uses[256];
   unsigned    nuses;
} sym_ctx_t;

static bool scan_want_symbols = false;

void scan_set_symbols(bool enable)
{
   scan_want_symbols = enable;
}

static bool scan_want_fsm = false;

void scan_set_fsm(bool enable)
{
   scan_want_fsm = enable;
}

static bool sym_word_char(char c)
{
   return isalnum((unsigned char)c) || c == '_' || c == '$';
}

static bool sym_is_plain_ident(const char *name)
{
   if (name[0] == '\0')
      return false;
   if (!isalpha((unsigned char)name[0]) && name[0] != '_')
      return false;
   for (const char *p = name + 1; *p != '\0'; p++) {
      if (!sym_word_char(*p))
         return false;
   }
   return true;
}

// Find NAME as a whole word within the source range of LOC and return
// its 1-based line and column and length in bytes
static bool sym_name_pos(const loc_t *loc, const char *name, bool ci,
                         bool last, unsigned *line, unsigned *col,
                         unsigned *len)
{
   if (loc_invalid_p(loc))
      return false;

   const char *src = loc_get_source(loc);
   if (src == NULL)
      return false;

   const size_t nlen = strlen(name);
   if (nlen == 0)
      return false;

   const bool vhdl_ext = (name[0] == '\\');
   const bool plain = sym_is_plain_ident(name);

   const unsigned end_line = loc->first_line + loc->line_delta;
   const unsigned end_col = loc->first_column + loc->column_delta;
   const bool single = loc->line_delta == 0;

   bool found = false, found_esc = false;
   unsigned cur = loc->first_line;
   const char *ptr = src;
   while (cur <= end_line && cur < loc->first_line + 40) {
      const char *eol = strchr(ptr, '\n');
      size_t linelen = eol ? (size_t)(eol - ptr) : strlen(ptr);
      size_t from = cur == loc->first_line ? loc->first_column : 0;
      size_t to = linelen;
      if (single && end_col + 1 < to)
         to = end_col + 1;
      for (size_t i = from; i + nlen <= to; i++) {
         if (ci ? strncasecmp(ptr + i, name, nlen) : strncmp(ptr + i, name, nlen))
            continue;
         // SystemVerilog escaped identifiers strip the leading backslash in
         // the AST; match \<name> terminated by whitespace or end of line.
         if (!vhdl_ext && i > 0 && ptr[i - 1] == '\\'
             && (i + nlen == linelen || isspace((unsigned char)ptr[i + nlen]))) {
            *line = cur;
            *col = i;
            *len = nlen + 1;
            found = true;
            found_esc = true;
            if (!last)
               return true;
            continue;
         }
         if (found_esc)
            continue;
         if (i > 0 && sym_word_char(ptr[i - 1]))
            continue;
         if (i + nlen < linelen && sym_word_char(ptr[i + nlen]))
            continue;
         *line = cur;
         *col = i + 1;
         *len = nlen;
         found = true;
         if (!last && (plain || vhdl_ext))
            return true;
      }
      if (eol == NULL)
         break;
      ptr = eol + 1;
      cur++;
   }

   return found;
}

static void sym_json_pos(text_buf_t *tb, const loc_t *loc, const char *file,
                         const char *name, bool ci, bool last)
{
   unsigned line = 0, col = 0, len = 0;
   if (!sym_name_pos(loc, name, ci, last, &line, &col, &len)) {
      if (loc_invalid_p(loc))
         return;
      line = loc->first_line;
      col = loc->first_column + 1;
      len = loc->line_delta == 0 ? loc->column_delta + 1 : 0;
   }
   tb_printf(tb, ",\"line\":%u,\"col\":%u,\"len\":%u", line, col, len);
   const char *f = loc_file_str(loc);
   if (f != NULL && strcmp(f, file) != 0) {
      tb_cat(tb, ",\"file\":");
      scan_json_path(tb, f);
   }
}

static void sym_json_span(text_buf_t *tb, const loc_t *loc)
{
   if (loc_invalid_p(loc))
      return;
   tb_printf(tb, ",\"span\":[%u,%u", loc->first_line, loc->first_column + 1);
   // The end is clamped for very long constructs
   if (loc->line_delta < DELTA_INVALID)
      tb_printf(tb, ",%u", loc->first_line + loc->line_delta);
   tb_append(tb, ']');
}

// The declaration text in front of NAME (the type, direction and so on of a
// Verilog declaration) up to the previous delimiter on the same line
static char *sym_prefix_text(const loc_t *loc, unsigned line, unsigned col)
{
   loc_t at = *loc;
   at.first_line = line;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL || col < 2)
      return NULL;

   const char *end = src + col - 1;
   const char *start = end;
   // Back to the previous delimiter that is not inside brackets, such as the
   // call in [$clog2(N)-1:0]
   int depth = 0;
   while (start > src) {
      const char c = start[-1];
      if (strchr(")]}", c))
         depth++;
      else if (strchr("([{", c)) {
         if (depth == 0)
            break;
         depth--;
      }
      else if (depth == 0 && strchr(",;", c))
         break;
      start--;
   }
   while (start < end && isspace((unsigned char)*start))
      start++;
   while (end > start && isspace((unsigned char)end[-1]))
      end--;
   if (end <= start || end - start > 80)
      return NULL;

   char *copy = xmalloc(end - start + 1);
   char *out = copy;
   bool space = false;
   for (const char *p = start; p < end; p++) {
      if (isspace((unsigned char)*p))
         space = true;
      else {
         if (space && out > copy)
            *out++ = ' ';
         space = false;
         *out++ = *p;
      }
   }
   *out = '\0';
   return copy;
}


// The type shared by the names of a declaration such as pkg::t_e a, b;
// for the second and later names: the text before the first name
static char *sym_shared_type_text(const loc_t *loc, unsigned line,
                                  unsigned col)
{
   loc_t at = *loc;
   at.first_line = line;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL || col < 2)
      return NULL;

   const char *end = src + col - 1;
   const char *start = end;
   int depth = 0;
   while (start > src) {
      const char c = start[-1];
      if (strchr(")]}", c))
         depth++;
      else if (strchr("([{", c)) {
         if (depth == 0)
            break;
         depth--;
      }
      else if (depth == 0 && c == ';')
         break;
      start--;
   }

   // The first declarator ends at the first comma outside brackets
   const char *comma = NULL;
   depth = 0;
   for (const char *p = start; p < end && comma == NULL; p++) {
      if (strchr("([{", *p))
         depth++;
      else if (strchr(")]}", *p))
         depth--;
      else if (depth == 0 && *p == ',')
         comma = p;
      else if (depth == 0 && *p == '=')
         break;   // Initial value: not a type
   }

   if (comma == NULL)
      return NULL;

   // Drop the first name with its dimensions and initial value
   const char *stop = comma;
   depth = 0;
   for (const char *p = start; p < comma; p++) {
      if (strchr("([{", *p))
         depth++;
      else if (strchr(")]}", *p))
         depth--;
      else if (depth == 0 && *p == '=') {
         stop = p;
         break;
      }
   }
   while (stop > start && isspace((unsigned char)stop[-1]))
      stop--;
   while (stop > start && stop[-1] == ']') {
      int d = 0;
      while (stop > start) {
         stop--;
         if (*stop == ']')
            d++;
         else if (*stop == '[' && --d == 0)
            break;
      }
      while (stop > start && isspace((unsigned char)stop[-1]))
         stop--;
   }
   while (stop > start && (isalnum((unsigned char)stop[-1])
                           || stop[-1] == '_' || stop[-1] == '$'))
      stop--;
   while (stop > start && isspace((unsigned char)stop[-1]))
      stop--;
   if (stop <= start || stop - start > 80)
      return NULL;

   // Must look like a type: not a list of names
   bool space = false;
   char *copy = xmalloc(stop - start + 1), *out = copy;
   for (const char *p = start; p < stop; p++) {
      if (isspace((unsigned char)*p))
         space = true;
      else {
         if (space && out > copy)
            *out++ = ' ';
         space = false;
         *out++ = *p;
      }
   }
   *out = '\0';
   return copy;
}

// Extra fields for the next symbol written by sym_add: call these zero or
// more times and then sym_add, which writes and clears them
static void sym_extra_key(sym_ctx_t *sc, const char *key)
{
   tb_printf(sc->extra, ",\"%s\":", key);
}

static void UNUSED sym_extra_str(sym_ctx_t *sc, const char *key,
                                 const char *text)
{
   if (text == NULL || *text == '\0')
      return;

   sym_extra_key(sc, key);
   scan_json_string(sc->extra, text);
}

static void UNUSED sym_extra_int(sym_ctx_t *sc, const char *key,
                                 int64_t value)
{
   sym_extra_key(sc, key);
   tb_printf(sc->extra, "%lld", (long long)value);
}

static void UNUSED sym_extra_raw(sym_ctx_t *sc, const char *key,
                                 const char *json)
{
   sym_extra_key(sc, key);
   tb_cat(sc->extra, json);
}

// The source text covered by LOC with white space collapsed to single
// spaces and cut at MAX characters (zero for no limit); comments (-- in
// VHDL, // in Verilog, /* */ in both) are removed.  Returns NULL if the
// source cannot be read.
static char UNUSED *sym_loc_text(sym_ctx_t *sc, const loc_t *loc,
                                 unsigned max)
{
   if (loc_invalid_p(loc))
      return NULL;

   loc_t at = *loc;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL)
      return NULL;

   // Skip to the first line then to the first column
   const char *p = src + loc->first_column;
   // The end column of a location that spans lines may not be known
   const bool clip = loc->column_delta < DELTA_INVALID;
   const unsigned end_line = loc->line_delta < DELTA_INVALID
      ? loc->first_line + loc->line_delta : UINT_MAX;
   const unsigned end_col = loc->first_column + loc->column_delta;

   text_buf_t *tb = tb_new();
   bool space = false, instr = false;
   unsigned line = loc->first_line, col = loc->first_column;
   for (; *p != '\0' && line <= end_line; p++, col++) {
      if (*p == '\n') {
         line++;
         col = (unsigned)-1;
         space = true;
         instr = false;
         continue;
      }
      if (clip && line == end_line && col > end_col)
         break;

      if (!instr) {
         // A comment is white space
         const bool eol = sc->vhdl ? (p[0] == '-' && p[1] == '-')
            : (p[0] == '/' && p[1] == '/');
         if (eol) {
            while (p[1] != '\0' && p[1] != '\n') {
               p++;
               col++;
            }
            space = true;
            continue;
         }
         else if (p[0] == '/' && p[1] == '*') {
            p += 2;
            col += 2;
            while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) {
               if (*p == '\n') {
                  line++;
                  col = (unsigned)-1;
               }
               p++;
               col++;
            }
            if (*p == '\0')
               break;
            p++;
            col++;
            space = true;
            continue;
         }
      }

      if (isspace((unsigned char)*p)) {
         space = true;
         continue;
      }
      if (space && tb_len(tb) > 0)
         tb_append(tb, ' ');
      space = false;
      if (max > 0 && tb_len(tb) >= max) {
         tb_cat(tb, "...");
         break;
      }
      if (sc->vhdl && !instr && p[0] == '\'' && p[1] != '\0' && p[2] == '\'') {
         // Character literal such as '"' or '-'
         tb_append(tb, p[0]);
         tb_append(tb, p[1]);
         p += 2;
         col += 2;
      }
      else if (*p == '"')
         instr = !instr;
      tb_append(tb, *p);
   }

   char *result = tb_claim(tb);
   tb_free(tb);
   return result;
}

static void sym_add(sym_ctx_t *sc, const char *name, const char *kind,
                    const char *detail, const char *container,
                    const loc_t *loc)
{
   if (loc_invalid_p(loc) || *name == '\0') {
      tb_rewind(sc->extra);
      return;
   }

   unsigned l, c, n;
   if (!sym_name_pos(loc, name, sc->vhdl, false, &l, &c, &n)) {
      tb_rewind(sc->extra);
      return;
   }

   char *prefix LOCAL = NULL;
   if (!sc->vhdl && detail == NULL && strcmp(kind, "typedef") != 0
       && strcmp(kind, "class") != 0 && strcmp(kind, "modport") != 0
       && strcmp(kind, "enum-literal") != 0 && strcmp(kind, "instance") != 0) {
      prefix = sym_prefix_text(loc, l, c);
      if (prefix == NULL && (strcmp(kind, "variable") == 0
                             || strcmp(kind, "net") == 0))
         prefix = sym_shared_type_text(loc, l, c);
      detail = prefix;
   }

   if (sc->nsyms++ > 0)
      tb_append(sc->syms, ',');

   tb_cat(sc->syms, "{\"name\":");
   scan_json_string(sc->syms, name);
   tb_printf(sc->syms, ",\"kind\":\"%s\"", kind);
   if (detail != NULL && *detail) {
      tb_cat(sc->syms, ",\"detail\":");
      scan_json_string(sc->syms, detail);
   }
   tb_cat(sc->syms, ",\"container\":");
   scan_json_string(sc->syms, container);
   tb_cat(sc->syms, tb_get(sc->extra));
   tb_rewind(sc->extra);
   sym_json_pos(sc->syms, loc, sc->file, name, sc->vhdl, false);
   sym_json_span(sc->syms, loc);
   tb_append(sc->syms, '}');
}

static void sym_add_ref(sym_ctx_t *sc, const char *name, const char *kind,
                        const loc_t *loc, bool last, const loc_t *target,
                        const char *target_name, const char *hint)
{
   if (loc_invalid_p(loc))
      return;

   unsigned l, c, n;
   if (!sym_name_pos(loc, name, sc->vhdl || sc->any_case, last, &l, &c, &n))
      return;

   if (sc->nrefs++ > 0)
      tb_append(sc->refs, ',');

   tb_cat(sc->refs, "{\"name\":");
   scan_json_string(sc->refs, name);
   tb_printf(sc->refs, ",\"kind\":\"%s\"", kind);
   tb_printf(sc->refs, ",\"line\":%u,\"col\":%u,\"len\":%u", l, c, n);
   const char *f = loc_file_str(loc);
   if (f != NULL && strcmp(f, sc->file) != 0) {
      tb_cat(sc->refs, ",\"file\":");
      scan_json_path(sc->refs, f);
   }

   if (target != NULL && target_name != NULL
       && sym_name_pos(target, target_name, sc->vhdl, false, &l, &c, &n)) {
      tb_printf(sc->refs, ",\"to\":[%u,%u]", l, c);
      const char *tf = loc_file_str(target);
      if (tf != NULL && strcmp(tf, sc->file) != 0) {
         tb_cat(sc->refs, ",\"to_file\":");
         scan_json_path(sc->refs, tf);
      }
   }

   if (hint != NULL) {
      tb_cat(sc->refs, ",\"hint\":");
      scan_json_string(sc->refs, hint);
   }

   tb_append(sc->refs, '}');
}

static const char *sym_simple(ident_t id)
{
   // The part after the last dot, for a name qualified with its library
   const char *s = istr(id);
   if (s[0] == '\\')
      return s;
   const char *dot = strrchr(s, '.');
   return dot ? dot + 1 : s;
}

static const char *sym_mode_str(unsigned mode)
{
   switch (mode) {
   case PORT_IN:      return "in";
   case PORT_OUT:     return "out";
   case PORT_INOUT:   return "inout";
   case PORT_BUFFER:  return "buffer";
   case PORT_LINKAGE: return "linkage";
   default:           return "";
   }
}

// Text of a VHDL interface declaration read from the source: the subtype
// indication (without mode) and the default expression, whitespace and
// comments squeezed out.  Constraints and defaults are not kept in a form
// that prints back to source so the text is taken from the file.
static void vhdl_sym_squeeze(text_buf_t *tb, const char *start, const char *end)
{
   bool space = false;
   for (const char *p = start; p < end; p++) {
      if (p[0] == '-' && p + 1 < end && p[1] == '-') {
         while (p < end && *p != '\n')
            p++;
         space = true;
         continue;
      }
      if (isspace((unsigned char)*p))
         space = true;
      else {
         if (space && tb_len(tb) > 0)
            tb_append(tb, ' ');
         space = false;
         tb_append(tb, *p);
      }
   }
}

static bool vhdl_sym_word_at(const char *p, const char *end, const char *word)
{
   const size_t n = strlen(word);
   return p + n <= end && strncasecmp(p, word, n) == 0
      && (p + n == end || !sym_word_char(p[n]))
      && !sym_word_char(p[-1]);
}

bool vhdl_sym_decl_text(const loc_t *loc, const char *name,
                           text_buf_t *type)
{
   unsigned l, c, n;
   if (!sym_name_pos(loc, name, true, false, &l, &c, &n))
      return false;

   loc_t at = *loc;
   at.first_line = l;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL)
      return false;

   const char *p = src + c - 1 + n;
   const char *limit = p + 4000;
   const char *end = p;
   while (end < limit && *end != '\0')
      end++;

   // Skip the rest of the identifier list up to the colon
   while (p < end && *p != ':') {
      if (*p == ';' || *p == ')' || *p == '(')
         return false;
      p++;
   }
   if (p >= end)
      return false;
   p++;

   // The extent of the declaration: to a semicolon or unbalanced
   // parenthesis at depth zero
   const char *tstart = p, *istart = NULL, *stop = end;
   int depth = 0;
   bool instr = false;
   for (const char *q = p; q < end; q++) {
      if (q[0] == '-' && q + 1 < end && q[1] == '-') {
         while (q < end && *q != '\n')
            q++;
         continue;
      }
      if (*q == '"') {
         instr = !instr;
         continue;
      }
      if (instr)
         continue;
      if (*q == '\'' && q + 2 < end && q[2] == '\'') {
         q += 2;
         continue;
      }
      if (*q == '(')
         depth++;
      else if (*q == ')') {
         if (depth-- == 0) {
            stop = q;
            break;
         }
      }
      else if (*q == ';' && depth == 0) {
         stop = q;
         break;
      }
      else if (*q == ':' && depth == 0 && q + 1 < end && q[1] == '='
               && istart == NULL)
         istart = q;
   }

   const char *tend = istart ?: stop;

   // Mode and class words in front of the subtype indication
   static const char *const words[] =
      { "in", "out", "inout", "buffer", "linkage", "signal", "constant",
        "variable" };
   bool more = true;
   while (more) {
      more = false;
      while (tstart < tend && isspace((unsigned char)*tstart))
         tstart++;
      for (size_t i = 0; i < ARRAY_LEN(words); i++) {
         if (vhdl_sym_word_at(tstart, tend, words[i])) {
            tstart += strlen(words[i]);
            more = true;
            break;
         }
      }
   }
   if (tend - tstart > 400)
      return false;
   vhdl_sym_squeeze(type, tstart, tend);
   if (tb_len(type) >= 4) {
      const char *t = tb_get(type);
      const size_t len = tb_len(type);
      if (len > 4 && strcasecmp(t + len - 4, " bus") == 0)
         tb_trim(type, len - 4);
   }

   return true;
}

// Is TYPE made of bits: BIT or STD_ULOGIC or an array of them
static bool vhdl_sym_bits_p(type_t type)
{
   if (type_is_array(type))
      type = type_elem(type);

   if (type_is_array(type) || !type_is_enum(type))
      return false;

   ident_t id = type_ident(type_base_recur(type));
   const char *name = istr(id);
   return strcmp(name, "STD.STANDARD.BIT") == 0
      || strcmp(name, "IEEE.STD_LOGIC_1164.STD_ULOGIC") == 0;
}

// Value of an integer expression made of literals and constants whose
// value is such an expression; the scan does not fold them
static bool vhdl_sym_int(tree_t e, int64_t *value, int depth)
{
   if (depth > 16)
      return false;

   if (folded_int(e, value))
      return true;

   switch (tree_kind(e)) {
   case T_REF:
      if (tree_has_ref(e)) {
         tree_t d = tree_ref(e);
         if (tree_kind(d) == T_CONST_DECL && tree_has_value(d))
            return vhdl_sym_int(tree_value(d), value, depth + 1);
      }
      return false;

   case T_QUALIFIED:
   case T_TYPE_CONV:
      return vhdl_sym_int(tree_value(e), value, depth + 1);

   case T_FCALL:
      {
         if (!tree_has_ident(e))
            return false;
         const char *op = istr(tree_ident(e));
         const unsigned n = tree_params(e);
         int64_t a, b = 0;
         if (n < 1 || n > 2 || !vhdl_sym_int(tree_value(tree_param(e, 0)),
                                             &a, depth + 1))
            return false;
         if (n == 2 && !vhdl_sym_int(tree_value(tree_param(e, 1)), &b,
                                     depth + 1))
            return false;
         if (n == 2 && strcmp(op, "\"+\"") == 0)
            *value = a + b;
         else if (n == 2 && strcmp(op, "\"-\"") == 0)
            *value = a - b;
         else if (n == 2 && strcmp(op, "\"*\"") == 0)
            *value = a * b;
         else if (n == 1 && strcmp(op, "\"-\"") == 0)
            *value = -a;
         else
            return false;
         return true;
      }

   default:
      return false;
   }
}

static bool vhdl_sym_length(tree_t r, int64_t *length)
{
   if (tree_kind(r) != T_RANGE)
      return false;

   const range_kind_t dir = tree_subkind(r);
   if (dir != RANGE_TO && dir != RANGE_DOWNTO)
      return false;

   int64_t left, right;
   if (!vhdl_sym_int(tree_left(r), &left, 0)
       || !vhdl_sym_int(tree_right(r), &right, 0))
      return false;

   const int64_t n = (dir == RANGE_TO ? right - left : left - right) + 1;
   *length = MAX(n, 0);
   return true;
}

// Number of bits when the type is made of bits and every bound is known
static bool vhdl_sym_width(type_t type, int64_t *width)
{
   if (!vhdl_sym_bits_p(type))
      return false;

   if (!type_is_array(type)) {
      *width = 1;
      return true;
   }

   while (type_kind(type) == T_SUBTYPE && !type_has_constraint(type))
      type = type_base(type);

   if (type_kind(type) != T_SUBTYPE)
      return false;

   tree_t c = type_constraint(type);
   if (tree_subkind(c) != C_INDEX)
      return false;

   int64_t total = 1;
   const int nr = tree_ranges(c);
   for (int i = 0; i < nr; i++) {
      int64_t len;
      if (!vhdl_sym_length(tree_range(c, i), &len))
         return false;
      total *= len;
   }

   *width = total;
   return *width >= 1;
}

static const char *vhdl_sym_direction(unsigned mode)
{
   switch (mode) {
   case PORT_IN:      return "input";
   case PORT_OUT:     return "output";
   case PORT_INOUT:   return "inout";
   case PORT_BUFFER:  return "buffer";
   case PORT_LINKAGE: return "linkage";
   default:           return NULL;
   }
}

// The parameter of the for-generate being listed: it is declared as a
// generic but has no type indication of its own in the source
static tree_t vhdl_sym_gen_param = NULL;

// Fields of a port or generic taken from the source text and the tree
static void vhdl_sym_interface(sym_ctx_t *sc, tree_t d, const char *name)
{
   if (tree_kind(d) == T_PORT_DECL)
      sym_extra_str(sc, "direction", vhdl_sym_direction(tree_subkind(d)));
   else {
      const char *class = NULL;
      switch (tree_class(d)) {
      case C_TYPE:      class = "type"; break;
      case C_PACKAGE:   class = "package"; break;
      case C_FUNCTION:
      case C_PROCEDURE: class = "subprogram"; break;
      default: break;
      }
      if (class != NULL) {
         sym_extra_str(sc, "class", class);
         return;
      }
   }

   LOCAL_TEXT_BUF type = tb_new();
   if (vhdl_sym_decl_text(tree_loc(d), name, type))
      sym_extra_str(sc, "type", tb_get(type));

   int64_t width;
   if (tree_kind(d) == T_PORT_DECL && tree_has_type(d)
       && vhdl_sym_width(tree_type(d), &width))
      sym_extra_int(sc, "width", width);

   if (tree_kind(d) == T_GENERIC_DECL && tree_has_value(d)) {
      char *text LOCAL = sym_loc_text(sc, tree_loc(tree_value(d)), 200);
      sym_extra_str(sc, "default", text);
   }
}


static void vhdl_sym_scope(sym_ctx_t *sc, tree_t t, const char *path);
static void vhdl_sym_stmt(sym_ctx_t *sc, tree_t s, const char *path);

static void vhdl_sym_decl(sym_ctx_t *sc, tree_t d, const char *path)
{
   const char *kind = NULL, *detail = NULL;
   char *tmp LOCAL = NULL;
   bool scope = false;

   switch (tree_kind(d)) {
   case T_PORT_DECL:
      kind = "port";
      tmp = xasprintf("%s %s", sym_mode_str(tree_subkind(d)),
                      type_pp(tree_type(d)));
      detail = tmp;
      break;
   case T_PARAM_DECL:
      kind = "param";
      tmp = xasprintf("%s %s", sym_mode_str(tree_subkind(d)),
                      type_pp(tree_type(d)));
      detail = tmp;
      break;
   case T_GENERIC_DECL:
      kind = "generic";
      if (tree_has_type(d))
         detail = type_pp(tree_type(d));
      break;
   case T_SIGNAL_DECL:
      kind = "signal";
      detail = type_pp(tree_type(d));
      break;
   case T_VAR_DECL:
      kind = "variable";
      detail = type_pp(tree_type(d));
      break;
   case T_CONST_DECL:
      kind = "constant";
      detail = type_pp(tree_type(d));
      break;
   case T_FILE_DECL:
      kind = "file";
      detail = type_pp(tree_type(d));
      break;
   case T_ALIAS:
      kind = "alias";
      if (tree_has_type(d))
         detail = type_pp(tree_type(d));
      break;
   case T_ATTR_DECL:
      kind = "attribute";
      detail = type_pp(tree_type(d));
      break;
   case T_TYPE_DECL:
   case T_SUBTYPE_DECL:
      kind = tree_kind(d) == T_TYPE_DECL ? "type" : "subtype";
      scope = true;
      break;
   case T_FUNC_DECL:
   case T_FUNC_BODY:
      if (tree_subkind(d) != S_USER)
         return;
      kind = "function";
      scope = true;
      detail = type_pp(tree_type(d));
      break;
   case T_PROC_DECL:
   case T_PROC_BODY:
      if (tree_subkind(d) != S_USER)
         return;
      kind = "procedure";
      scope = true;
      detail = type_pp(tree_type(d));
      break;
   case T_COMPONENT:
      kind = "component";
      scope = true;
      break;
   case T_PROT_DECL:
   case T_PROT_BODY:
      kind = "protected";
      scope = true;
      break;
   case T_PACKAGE:
   case T_PACK_INST:
      kind = "package";
      scope = true;
      break;
   case T_ENUM_LIT:
      kind = "enum-literal";
      if (tree_has_type(d) && type_has_ident(tree_type(d)))
         sym_extra_str(sc, "type", sym_simple(type_ident(tree_type(d))));
      break;
   case T_FIELD_DECL:
      kind = "field";
      detail = type_pp(tree_type(d));
      break;
   case T_VIEW_DECL:
      kind = "view";
      break;
   default:
      return;
   }

   const char *name = sym_simple(tree_ident(d));

   if ((tree_kind(d) == T_PORT_DECL || tree_kind(d) == T_GENERIC_DECL)
       && d != vhdl_sym_gen_param)
      vhdl_sym_interface(sc, d, name);

   sym_add(sc, name, kind, detail, path, tree_loc(d));

   if (!scope)
      return;

   char *sub LOCAL = xasprintf("%s.%s", path, name);
   if (tree_kind(d) == T_TYPE_DECL || tree_kind(d) == T_SUBTYPE_DECL) {
      type_t type = tree_type(d);
      switch (type_kind(type)) {
      case T_RECORD:
         for (unsigned i = 0; i < type_fields(type); i++)
            vhdl_sym_decl(sc, type_field(type, i), sub);
         break;
      case T_ENUM:
         for (unsigned i = 0; i < type_enum_literals(type); i++)
            vhdl_sym_decl(sc, type_enum_literal(type, i), sub);
         break;
      default:
         break;
      }
   }
   else if (tree_kind(d) != T_PACK_INST)
      vhdl_sym_scope(sc, d, sub);
}

// The generation scheme of a generate statement as written: "for I in 0
// to N - 1", "if W > 4" or "case N"
static bool vhdl_sym_scheme(const loc_t *loc, const char *name,
                            text_buf_t *tb)
{
   unsigned l, c, n;
   if (!sym_name_pos(loc, name, true, false, &l, &c, &n))
      return false;

   loc_t at = *loc;
   at.first_line = l;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL)
      return false;

   const char *p = src + c - 1 + n;
   const char *end = p;
   while (end < p + 400 && *end != '\0')
      end++;

   while (p < end && (isspace((unsigned char)*p) || *p == ':'))
      p++;

   for (const char *q = p; q < end; q++) {
      if (q[0] == '-' && q + 1 < end && q[1] == '-') {
         while (q < end && *q != '\n')
            q++;
         continue;
      }
      if (vhdl_sym_word_at(q, end, "generate")) {
         // An alternative label is not part of the condition
         if (vhdl_sym_word_at(p, q, "if")) {
            const char *a = p + 2;
            while (a < q && isspace((unsigned char)*a))
               a++;
            const char *e = a;
            while (e < q && sym_word_char(*e))
               e++;
            const char *f = e;
            while (f < q && isspace((unsigned char)*f))
               f++;
            if (e > a && f < q && *f == ':' && (f + 1 == q || f[1] != '=')) {
               tb_cat(tb, "if");
               p = f + 1;
            }
         }
         vhdl_sym_squeeze(tb, p, q);
         return tb_len(tb) > 0;
      }
   }

   return false;
}

static void vhdl_sym_branch(sym_ctx_t *sc, tree_t b, const char *gen,
                            const char *path, const char *parent)
{
   // An alternative label replaces the generate label in the instance path
   const char *sub = path;
   char *tmp LOCAL = NULL;
   if (tree_has_ident(b)) {
      const char *name = sym_simple(tree_ident(b));
      if (strcasecmp(name, gen) != 0) {
         sym_extra_str(sc, "gen", tree_kind(b) == T_COND_STMT ? "if" : "case");
         sym_add(sc, name, "generate", "alternative", parent, tree_loc(b));
         tmp = xasprintf("%s.%s", parent, name);
         sub = tmp;
      }
   }

   for (unsigned j = 0; j < tree_decls(b); j++)
      vhdl_sym_decl(sc, tree_decl(b, j), sub);
   for (unsigned j = 0; j < tree_stmts(b); j++)
      vhdl_sym_stmt(sc, tree_stmt(b, j), sub);
}

// The generic map of an instance as written, for the generic_map field
static void vhdl_sym_generic_map(sym_ctx_t *sc, tree_t s)
{
   const int n = tree_genmaps(s);
   if (n == 0)
      return;

   LOCAL_TEXT_BUF tb = tb_new();
   tb_append(tb, '[');
   for (int i = 0; i < n; i++) {
      tree_t m = tree_genmap(s, i);
      if (!tree_has_value(m) || tree_kind(tree_value(m)) == T_OPEN)
         continue;

      // Defaults added by the parser for what is not mapped have the
      // location of the whole instance
      const loc_t *vloc = tree_loc(tree_value(m));
      if (vloc->first_line == tree_loc(s)->first_line
          && vloc->first_column == tree_loc(s)->first_column)
         continue;

      char *value LOCAL = sym_loc_text(sc, vloc, 200);
      if (value == NULL)
         continue;

      if (tb_len(tb) > 1)
         tb_append(tb, ',');
      tb_append(tb, '{');
      if (tree_subkind(m) == P_NAMED) {
         char *name LOCAL = sym_loc_text(sc, tree_loc(tree_name(m)), 100);
         if (name != NULL) {
            tb_cat(tb, "\"name\":");
            scan_json_string(tb, name);
            tb_append(tb, ',');
         }
      }
      tb_cat(tb, "\"value\":");
      scan_json_string(tb, value);
      tb_append(tb, '}');
   }
   tb_append(tb, ']');

   if (tb_len(tb) > 2)
      sym_extra_raw(sc, "generic_map", tb_get(tb));
}

static void vhdl_sym_stmt(sym_ctx_t *sc, tree_t s, const char *path)
{
   const char *kind = NULL;
   switch (tree_kind(s)) {
   case T_PROCESS:      kind = "process"; break;
   case T_BLOCK:        kind = "block"; break;
   case T_FOR_GENERATE:
   case T_IF_GENERATE:
   case T_CASE_GENERATE: kind = "generate"; break;
   case T_INSTANCE:     kind = "instance"; break;
   default:
      return;
   }

   if (!tree_has_ident(s))
      return;

   const char *name = sym_simple(tree_ident(s));
   // Implicit labels given to unlabelled statements
   if (strncmp(name, "line_", 5) == 0 || name[0] == '_')
      return;

   const char *detail = NULL;
   char *tmp LOCAL = NULL;
   if (tree_kind(s) == T_INSTANCE && tree_has_ident2(s)) {
      ident_t unit = scan_unit_name(tree_ident2(s));
      tmp = xasprintf("%s", sym_simple(unit));
      detail = tmp;
      sym_extra_str(sc, "unit", istr(unit));
      vhdl_sym_generic_map(sc, s);
   }

   LOCAL_TEXT_BUF scheme = tb_new();
   switch (tree_kind(s)) {
   case T_FOR_GENERATE:
   case T_IF_GENERATE:
   case T_CASE_GENERATE:
      sym_extra_str(sc, "gen", tree_kind(s) == T_FOR_GENERATE ? "for"
                    : tree_kind(s) == T_IF_GENERATE ? "if" : "case");
      if (tree_kind(s) == T_FOR_GENERATE
          && vhdl_sym_scheme(tree_loc(s), name, scheme)) {
         // Without the keyword
         const char *text = tb_get(scheme);
         if (strncasecmp(text, "for ", 4) == 0)
            text += 4;
         sym_extra_str(sc, "range", text);
      }
      break;
   default:
      break;
   }

   sym_add(sc, name, kind, detail, path, tree_loc(s));

   if (tree_kind(s) != T_INSTANCE) {
      char *sub LOCAL = xasprintf("%s.%s", path, name);
      vhdl_sym_scope(sc, s, sub);
   }
}

static void vhdl_sym_scope(sym_ctx_t *sc, tree_t t, const char *path)
{
   bool generics = false, ports = false, decls = false, stmts = false;
   switch (tree_kind(t)) {
   case T_ENTITY:
   case T_BLOCK:
      generics = ports = decls = stmts = true;
      break;
   case T_ARCH:
      decls = stmts = true;
      break;
   case T_PACKAGE:
      generics = decls = true;
      break;
   case T_PACK_BODY:
   case T_PROT_DECL:
   case T_PROT_BODY:
      decls = true;
      break;
   case T_PROCESS:
   case T_FOR_GENERATE:
      decls = stmts = true;
      break;
   case T_FUNC_BODY:
   case T_PROC_BODY:
      ports = decls = true;
      break;
   case T_FUNC_DECL:
   case T_PROC_DECL:
      ports = true;
      break;
   case T_COMPONENT:
      generics = ports = true;
      break;
   case T_IF_GENERATE:
   case T_CASE_GENERATE:
      {
         const char *dot = strrchr(path, '.');
         char *parent LOCAL = dot ? xstrndup(path, dot - path) : xstrdup(path);
         const char *gen = dot ? dot + 1 : path;
         const bool is_if = tree_kind(t) == T_IF_GENERATE;
         const unsigned n = is_if ? tree_conds(t) : tree_stmts(t);
         for (unsigned i = 0; i < n; i++)
            vhdl_sym_branch(sc, is_if ? tree_cond(t, i) : tree_stmt(t, i),
                            gen, path, parent);
      }
      return;
   default:
      return;
   }

   if (generics)
      for (unsigned i = 0; i < tree_generics(t); i++)
         vhdl_sym_decl(sc, tree_generic(t, i), path);
   if (ports)
      for (unsigned i = 0; i < tree_ports(t); i++)
         vhdl_sym_decl(sc, tree_port(t, i), path);
   if (decls) {
      for (unsigned i = 0; i < tree_decls(t); i++) {
         if (tree_kind(t) == T_FOR_GENERATE && i == 0)
            vhdl_sym_gen_param = tree_decl(t, i);
         vhdl_sym_decl(sc, tree_decl(t, i), path);
      }
      vhdl_sym_gen_param = NULL;
   }
   if (stmts)
      for (unsigned i = 0; i < tree_stmts(t); i++)
         vhdl_sym_stmt(sc, tree_stmt(t, i), path);
}

static bool vhdl_sym_decl_p(tree_t d)
{
   switch (tree_kind(d)) {
   case T_PORT_DECL:
   case T_PARAM_DECL:
   case T_GENERIC_DECL:
   case T_SIGNAL_DECL:
   case T_VAR_DECL:
   case T_CONST_DECL:
   case T_FILE_DECL:
   case T_ALIAS:
   case T_ATTR_DECL:
   case T_TYPE_DECL:
   case T_SUBTYPE_DECL:
   case T_COMPONENT:
   case T_ENUM_LIT:
   case T_FIELD_DECL:
   case T_PROT_DECL:
   case T_PROT_BODY:
      return true;
   case T_FUNC_DECL:
   case T_FUNC_BODY:
   case T_PROC_DECL:
   case T_PROC_BODY:
      return tree_subkind(d) == S_USER;
   default:
      return false;
   }
}

static void vhdl_ref_cb(tree_t t, void *context)
{
   sym_ctx_t *sc = context;

   switch (tree_kind(t)) {
   case T_REF:
      {
         if (!tree_has_ident(t))
            return;
         const char *name = sym_simple(tree_ident(t));
         const loc_t *target = NULL;
         const char *tname = NULL;
         if (tree_has_ref(t)) {
            tree_t d = tree_ref(t);
            if (vhdl_sym_decl_p(d) && tree_has_ident(d)) {
               target = tree_loc(d);
               tname = sym_simple(tree_ident(d));
            }
         }
         sym_add_ref(sc, name, "name", tree_loc(t), false, target, tname, NULL);
      }
      break;

   case T_FCALL:
   case T_PCALL:
   case T_PROT_FCALL:
   case T_PROT_PCALL:
      {
         if (!tree_has_ident(t))
            return;
         const char *name = sym_simple(tree_ident(t));
         if (!isalpha((unsigned char)name[0]) && name[0] != '\\')
            return;   // Operator
         const loc_t *target = NULL;
         const char *tname = NULL;
         if (tree_has_ref(t)) {
            tree_t d = tree_ref(t);
            if (vhdl_sym_decl_p(d)) {
               target = tree_loc(d);
               tname = sym_simple(tree_ident(d));
            }
         }
         sym_add_ref(sc, name, "call", tree_loc(t), false, target, tname, NULL);
      }
      break;

   case T_RECORD_REF:
      {
         if (!tree_has_ref(t))
            return;
         tree_t d = tree_ref(t);
         if (tree_kind(d) != T_FIELD_DECL)
            return;
         const char *name = sym_simple(tree_ident(d));
         sym_add_ref(sc, name, "field", tree_loc(t), true, tree_loc(d), name,
                     NULL);
      }
      break;

   case T_INSTANCE:
      {
         if (!tree_has_ident2(t))
            return;
         ident_t unit = scan_resolve_work(scan_unit_name(tree_ident2(t)));
         const char *simple = sym_simple(unit);
         // Skip the label which comes first
         loc_t loc = *tree_loc(t);
         const char *kind = tree_class(t) == C_COMPONENT ? "component"
            : "entity";
         sym_add_ref(sc, simple, kind, &loc, tree_class(t) == C_COMPONENT,
                     NULL, NULL, istr(unit));
      }
      break;

   case T_USE:
      {
         // The context clause is shared by the units which follow it
         const loc_t *loc = tree_loc(t);
         for (unsigned i = 0; i < sc->nuses; i++) {
            if (sc->uses[i].first_line == loc->first_line
                && sc->uses[i].first_column == loc->first_column
                && sc->uses[i].file_ref == loc->file_ref)
               return;
         }
         if (sc->nuses < ARRAY_LEN(sc->uses))
            sc->uses[sc->nuses++] = *loc;
         ident_t unit = tree_ident(t);
         ident_t u = scan_resolve_work(unit);
         const char *simple = sym_simple(u);
         sym_add_ref(sc, simple, "use", tree_loc(t), false, NULL, NULL, istr(u));
      }
      break;

   default:
      break;
   }
}

static void vlog_sym_scope(sym_ctx_t *sc, vlog_node_t v, const char *path);
static void vlog_sym_stmts(sym_ctx_t *sc, vlog_node_t v, const char *path);

// Evaluate a constant expression made only of literals: a parameter has no
// value that is known without elaborating an instance
static bool vlog_sym_eval(vlog_node_t v, int64_t *value, int depth)
{
   if (v == NULL || depth > 32)
      return false;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      {
         number_t n = vlog_number(v);
         if (!number_is_defined(n) || number_width(n) > 63)
            return false;
         *value = number_integer(n);
         return true;
      }
   case V_UNARY:
      {
         int64_t a;
         if (!vlog_sym_eval(vlog_value(v), &a, depth + 1))
            return false;
         switch (vlog_subkind(v)) {
         case V_UNARY_IDENTITY: *value = a; return true;
         case V_UNARY_NEG:      *value = -(uint64_t)a; return true;
         default:               return false;
         }
      }
   case V_BINARY:
      {
         int64_t a, b;
         if (!vlog_sym_eval(vlog_left(v), &a, depth + 1)
             || !vlog_sym_eval(vlog_right(v), &b, depth + 1))
            return false;
         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:  *value = (uint64_t)a + (uint64_t)b; return true;
         case V_BINARY_MINUS: *value = (uint64_t)a - (uint64_t)b; return true;
         case V_BINARY_TIMES: return !__builtin_mul_overflow(a, b, value);
         case V_BINARY_DIVIDE:
            if (b == 0 || (a == INT64_MIN && b == -1))
               return false;
            *value = a / b;
            return true;
         case V_BINARY_MOD:
            if (b == 0 || (a == INT64_MIN && b == -1))
               return false;
            *value = a % b;
            return true;
         case V_BINARY_SHIFT_LL:
         case V_BINARY_SHIFT_LA:
            if (b < 0 || b > 62)
               return false;
            *value = (uint64_t)a << b;
            return true;
         case V_BINARY_SHIFT_RL:
         case V_BINARY_SHIFT_RA:
            if (b < 0 || b > 62)
               return false;
            *value = a >> b;
            return true;
         case V_BINARY_EXP:
            {
               if (b < 0 || b > 62)
                  return false;
               int64_t r = 1;
               for (int64_t i = 0; i < b; i++) {
                  if (__builtin_mul_overflow(r, a, &r))
                     return false;
               }
               *value = r;
               return true;
            }
         default:
            return false;
         }
      }
   case V_SYS_FCALL:
      if (vlog_has_ident(v) && vlog_ident(v) == ident_new("$clog2")
          && vlog_params(v) == 1) {
         int64_t a;
         if (!vlog_sym_eval(vlog_param(v, 0), &a, depth + 1) || a < 0)
            return false;
         int64_t r = 0;
         while (r < 62 && ((int64_t)1 << r) < a)
            r++;
         *value = r;
         return true;
      }
      return false;
   case V_CONCAT:
      return vlog_params(v) == 1 && !vlog_has_value(v)
         && vlog_sym_eval(vlog_param(v, 0), value, depth + 1);
   default:
      return false;
   }
}

// Bits of a declaration of a type made of bits if all the bounds are
// literals; unpacked dimensions are not counted
static bool vlog_sym_width(vlog_node_t d, int64_t *width)
{
   if (!vlog_has_type(d))
      return false;

   vlog_node_t dt = vlog_type(d);
   if (vlog_kind(dt) != V_DATA_TYPE || vlog_has_type(dt))
      return false;

   int64_t w;
   switch (vlog_subkind(dt)) {
   case DT_IMPLICIT:
   case DT_LOGIC:
   case DT_BIT:      w = 1; break;
   case DT_BYTE:     w = 8; break;
   case DT_SHORTINT: w = 16; break;
   case DT_INT:
   case DT_INTEGER:  w = 32; break;
   case DT_LONGINT:
   case DT_TIME:     w = 64; break;
   default:          return false;
   }

   const int nranges = vlog_ranges(dt);
   if (nranges > 0)
      w = 1;   // The range of an integer atom type is explicit

   for (int i = 0; i < nranges; i++) {
      vlog_node_t r = vlog_range(dt, i);
      int64_t left, right;
      if (vlog_subkind(r) == V_DIM_UNSIZED || !vlog_has_left(r)
          || !vlog_sym_eval(vlog_left(r), &left, 0)
          || !vlog_sym_eval(vlog_right(r), &right, 0))
         return false;
      const int64_t n = (left > right ? left - right : right - left) + 1;
      if (__builtin_mul_overflow(w, n, &w) || w > INT_MAX)
         return false;
   }

   *width = w;
   return true;
}

// Like sym_prefix_text but a delimiter inside the parentheses of a call in
// a packed dimension does not end the text
static char *vlog_sym_prefix_text(const loc_t *loc, unsigned line,
                                  unsigned col)
{
   loc_t at = *loc;
   at.first_line = line;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL || col < 2)
      return NULL;

   const char *end = src + col - 1;
   const char *start = end;
   int depth = 0;
   while (start > src) {
      const char ch = start[-1];
      if (ch == ')')
         depth++;
      else if (ch == '(' && depth > 0)
         depth--;
      else if (depth == 0 && strchr("(,{;", ch))
         break;
      start--;
   }
   while (start < end && isspace((unsigned char)*start))
      start++;
   while (end > start && isspace((unsigned char)end[-1]))
      end--;
   if (end <= start || end - start > 120)
      return NULL;

   char *copy = xmalloc(end - start + 1);
   char *out = copy;
   bool space = false;
   for (const char *p = start; p < end; p++) {
      if (isspace((unsigned char)*p))
         space = true;
      else {
         if (space && out > copy)
            *out++ = ' ';
         space = false;
         *out++ = *p;
      }
   }
   *out = '\0';
   return copy;
}

// The words of a declaration that precede its type: direction, parameter
static char *vlog_sym_type_text(const char *prefix, bool strip_dir)
{
   if (prefix == NULL)
      return NULL;

   static const char *const words[] = {
      "input", "output", "inout", "ref", "parameter", "localparam", "var",
      "type",
   };

   const char *p = prefix;
   for (bool again = true; again; ) {
      again = false;
      while (*p == ' ')
         p++;
      for (unsigned i = 0; i < ARRAY_LEN(words); i++) {
         const size_t n = strlen(words[i]);
         if (strncmp(p, words[i], n) == 0 && (p[n] == ' ' || p[n] == '\0')
             && (strip_dir || i >= 4)) {
            p += n;
            again = true;
            break;
         }
      }
   }

   return *p ? xstrdup(p) : NULL;
}

// Unpacked dimensions written after the name of a declaration
static char *vlog_sym_unpacked_text(const loc_t *loc, const char *name)
{
   unsigned l, c, n;
   if (!sym_name_pos(loc, name, false, false, &l, &c, &n))
      return NULL;

   loc_t at = *loc;
   at.first_line = l;
   at.line_delta = 0;
   at.first_column = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL)
      return NULL;

   const char *p = src + c - 1 + n;
   const char *eol = strchr(p, '\n');
   const char *end = eol ? eol : p + strlen(p);
   while (p < end && isspace((unsigned char)*p))
      p++;

   LOCAL_TEXT_BUF tb = tb_new();
   while (p < end && *p == '[') {
      int depth = 0;
      for (; p < end; p++) {
         if (*p == '[')
            depth++;
         else if (*p == ']' && --depth == 0) {
            tb_append(tb, *p++);
            break;
         }
         if (!isspace((unsigned char)*p))
            tb_append(tb, *p);
      }
      while (p < end && isspace((unsigned char)*p))
         p++;
   }

   return tb_len(tb) > 0 ? tb_claim(tb) : NULL;
}

// The extra fields of a declaration of the kinds the scan describes
static void vlog_sym_fields(sym_ctx_t *sc, vlog_node_t d, const char *name,
                            const char *kind)
{
   const loc_t *loc = vlog_loc(d);
   unsigned l, c, n;
   if (!sym_name_pos(loc, name, false, false, &l, &c, &n))
      return;

   const bool is_iface = vlog_kind(d) == V_IFACE_PORT;
   const bool is_port = vlog_kind(d) == V_PORT_DECL || is_iface;
   const bool is_tf_port = vlog_kind(d) == V_TF_PORT_DECL;
   const bool is_var = vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_NET_DECL;
   const bool is_param = !strcmp(kind, "parameter")
      || !strcmp(kind, "localparam");

   if (is_port && !is_iface) {
      switch (vlog_subkind(d)) {
      case V_PORT_INPUT:  sym_extra_str(sc, "direction", "input"); break;
      case V_PORT_OUTPUT: sym_extra_str(sc, "direction", "output"); break;
      case V_PORT_INOUT:  sym_extra_str(sc, "direction", "inout"); break;
      case V_PORT_REF:    sym_extra_str(sc, "direction", "ref"); break;
      }
   }

   if (is_port || is_param || is_tf_port || is_var) {
      if (!is_iface && vlog_has_type(d)
          && (vlog_kind(vlog_type(d)) == V_STRUCT_DECL
              || vlog_kind(vlog_type(d)) == V_UNION_DECL)) {
         const char *agg = vlog_kind(vlog_type(d)) == V_STRUCT_DECL
            ? "struct" : "union";
         sym_extra_str(sc, "type", agg);
      }
      else {
         char *prefix LOCAL = vlog_sym_prefix_text(loc, l, c);
         if (prefix == NULL && is_var)
            prefix = sym_shared_type_text(loc, l, c);
         char *type LOCAL = vlog_sym_type_text(prefix, is_port || is_tf_port);
         if (type != NULL && vlog_kind(d) == V_NET_DECL) {
            const char *sp = strchr(type, ' ');
            if (sp != NULL && sp[1] != '[' && sp[1] != '\0'
                && (!strncmp(type, "wire ", 5) || !strncmp(type, "tri ", 4)
                    || !strncmp(type, "uwire ", 6) || !strncmp(type, "wand ", 5)
                    || !strncmp(type, "wor ", 4))) {
               char *rest = xstrdup(sp + 1);
               free(type);
               type = rest;
            }
         }
         sym_extra_str(sc, "type", type);
      }
   }

   if (is_port && !is_iface) {
      char *unpacked LOCAL = vlog_sym_unpacked_text(loc, name);
      sym_extra_str(sc, "unpacked", unpacked);

      int64_t w;
      if (vlog_sym_width(d, &w))
         sym_extra_int(sc, "width", w);
   }

   if (is_param) {
      if (vlog_kind(d) == V_TYPE_DECL) {
         // The default of a type parameter is the text after the equals
         char *text LOCAL = sym_loc_text(sc, loc, 200);
         const char *eq = text ? strchr(text, '=') : NULL;
         sym_extra_str(sc, "class", "type");
         if (eq != NULL) {
            while (*++eq == ' ')
               ;
            sym_extra_str(sc, "default", eq);
         }
      }
      else if (vlog_has_value(d)) {
         char *text LOCAL = sym_loc_text(sc, vlog_loc(vlog_value(d)), 200);
         sym_extra_str(sc, "default", text);
      }
   }
}

static void vlog_sym_type_members(sym_ctx_t *sc, vlog_node_t type,
                                  const char *tname, const char *path,
                                  const char *tdecl);

static vlog_node_t vlog_sym_last_type = NULL;

// The literals of an enumeration and the members of a structure or union
// which a declaration gives names to
static void vlog_sym_type_members(sym_ctx_t *sc, vlog_node_t type,
                                  const char *tname, const char *path,
                                  const char *tdecl)
{
   switch (vlog_kind(type)) {
   case V_ENUM_DECL:
      {
         if (tdecl == NULL && vlog_sym_last_type == type)
            return;   // Shared by several variables

         vlog_sym_last_type = type;

         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t lit = vlog_decl(type, i);
            if (!vlog_has_ident(lit))
               continue;

            sym_extra_str(sc, "type", tname);
            sym_add(sc, sym_simple(vlog_ident(lit)), "enum-literal", NULL,
                    path, vlog_loc(lit));
         }
      }
      break;
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      {
         if (tdecl == NULL && vlog_sym_last_type == type)
            return;

         vlog_sym_last_type = type;

         char *container LOCAL = tdecl != NULL
            ? xasprintf("%s.%s", path, tdecl) : xstrdup(path);

         const int ndecls = vlog_decls(type);
         for (int i = 0; i < ndecls; i++) {
            vlog_node_t m = vlog_decl(type, i);
            if (!vlog_has_ident(m))
               continue;

            const char *mname = sym_simple(vlog_ident(m));
            char *mtype LOCAL = NULL;
            bool inline_agg = false;
            if (vlog_has_type(m)
                && (vlog_kind(vlog_type(m)) == V_STRUCT_DECL
                    || vlog_kind(vlog_type(m)) == V_UNION_DECL)) {
               mtype = xstrdup(vlog_kind(vlog_type(m)) == V_STRUCT_DECL
                               ? "struct" : "union");
               inline_agg = true;
            }
            else {
               unsigned ml, mc, mn;
               if (sym_name_pos(vlog_loc(m), mname, false, false,
                                &ml, &mc, &mn)) {
                  char *prefix LOCAL = sym_prefix_text(vlog_loc(m), ml, mc);
                  mtype = vlog_sym_type_text(prefix, false);
               }
            }

            if (mtype != NULL)
               sym_extra_str(sc, "type", mtype);
            sym_add(sc, mname, "field", mtype, container, vlog_loc(m));

            if (vlog_has_type(m) && vlog_kind(vlog_type(m)) != V_TYPE_DECL)
               vlog_sym_type_members(sc, vlog_type(m), NULL, container,
                                     inline_agg ? mname : NULL);
         }
      }
      break;
   default:
      break;
   }
}

static void vlog_sym_decl(sym_ctx_t *sc, vlog_node_t d, const char *path)
{
   const char *kind = NULL, *detail = NULL;
   bool scope = false;

   switch (vlog_kind(d)) {
   case V_PORT_DECL:
      kind = "port";
      switch (vlog_subkind(d)) {
      case V_PORT_INPUT:  detail = "input"; break;
      case V_PORT_OUTPUT: detail = "output"; break;
      case V_PORT_INOUT:  detail = "inout"; break;
      default: break;
      }
      detail = NULL;   // Taken from the source text
      break;
   case V_IFACE_PORT:
      kind = "port";
      break;
   case V_TF_PORT_DECL:
      kind = "param";
      break;
   case V_PARAM_DECL:
      kind = "parameter";
      break;
   case V_LOCALPARAM:
      kind = "localparam";
      break;
   case V_NET_DECL:
      kind = "net";
      break;
   case V_VAR_DECL:
      kind = "variable";
      break;
   case V_GENVAR_DECL:
      kind = "genvar";
      break;
   case V_TYPE_DECL:
      kind = (vlog_flags(d) & VLOG_F_TYPEPARAM) ? "parameter" : "typedef";
      break;
   case V_FUNC_DECL:
      kind = "function";
      scope = true;
      break;
   case V_TASK_DECL:
      kind = "task";
      scope = true;
      break;
   case V_CLASS_DECL:
      kind = "class";
      scope = true;
      break;
   case V_MODPORT:
      kind = "modport";
      break;
   case V_ENUM_NAME:
      kind = "enum-literal";
      break;
   case V_ENUM_DECL:
      // Members of an anonymous enumeration are declared in the scope
      for (unsigned i = 0; i < vlog_decls(d); i++)
         vlog_sym_decl(sc, vlog_decl(d, i), path);
      return;
   case V_CONSTRUCTOR:
      kind = "function";
      scope = true;
      break;
   case V_IMPORT_DECL:
      // Not reached by vlog_visit, so the reference is made here
      if (vlog_has_ref(d) && vlog_has_ident(vlog_ref(d))) {
         const char *pname = sym_simple(vlog_ident(vlog_ref(d)));
         char *hint LOCAL = xasprintf("?%s", pname);
         // The location may be only the part after the package name
         loc_t line = *vlog_loc(d);
         line.first_column = 0;
         line.line_delta = 0;
         line.column_delta = DELTA_INVALID;
         sc->any_case = true;   // Package names are folded to upper case
         sym_add_ref(sc, pname, "import", &line, false, NULL, NULL, hint);
         sc->any_case = false;
      }
      return;
   default:
      return;
   }

   if (!vlog_has_ident(d))
      return;

   const char *name = istr(vlog_ident(d));
   if (detail == NULL
       && (vlog_kind(d) == V_VAR_DECL || vlog_kind(d) == V_NET_DECL
           || vlog_kind(d) == V_PORT_DECL || vlog_kind(d) == V_TF_PORT_DECL)
       && vlog_has_type(d)) {
      if (vlog_kind(vlog_type(d)) == V_STRUCT_DECL)
         detail = "struct";
      else if (vlog_kind(vlog_type(d)) == V_UNION_DECL)
         detail = "union";
   }
   vlog_sym_fields(sc, d, name, kind);
   sym_add(sc, name, kind, detail, path, vlog_loc(d));

   switch (vlog_kind(d)) {
   case V_TYPE_DECL:
      if (!(vlog_flags(d) & VLOG_F_TYPEPARAM) && vlog_has_type(d))
         vlog_sym_type_members(sc, vlog_type(d), name, path, name);
      break;
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_PORT_DECL:
   case V_TF_PORT_DECL:
      // The members of an enumeration or structure declared with the
      // variable
      if (vlog_has_type(d) && vlog_kind(vlog_type(d)) != V_TYPE_DECL)
         vlog_sym_type_members(sc, vlog_type(d), NULL, path, name);
      break;
   default:
      break;
   }

   if (scope) {
      char *sub LOCAL = xasprintf("%s.%s", path, name);
      vlog_sym_scope(sc, d, sub);
   }
}

// The text of the parentheses of a for generate: i = 0; i < N; i++
static char *vlog_sym_for_range(sym_ctx_t *sc, vlog_node_t v)
{
   char *text LOCAL = sym_loc_text(sc, vlog_loc(v), 0);
   if (text == NULL)
      return NULL;

   const char *open = strchr(text, '(');
   if (open == NULL)
      return NULL;

   int depth = 0;
   for (const char *p = open; *p; p++) {
      if (*p == '(')
         depth++;
      else if (*p == ')' && --depth == 0) {
         char *range = xstrndup(open + 1, p - open - 1);
         char *start = range;
         while (*start == ' ')
            start++;
         size_t len = strlen(start);
         while (len > 0 && start[len - 1] == ' ')
            start[--len] = '\0';
         char *result = xstrdup(start);
         free(range);
         return result;
      }
   }

   return NULL;
}

// The unit and parameter assignments of an instantiation
static void vlog_sym_inst_fields(sym_ctx_t *sc, vlog_node_t list)
{
   if (vlog_has_ident(list))
      sym_extra_str(sc, "unit", sym_simple(vlog_ident(list)));

   const int nparams = vlog_params(list);
   if (nparams == 0)
      return;

   LOCAL_TEXT_BUF tb = tb_new();
   tb_append(tb, '[');
   int count = 0;
   for (int i = 0; i < nparams; i++) {
      vlog_node_t p = vlog_param(list, i);
      if (vlog_kind(p) != V_PARAM_ASSIGN || !vlog_has_value(p))
         continue;

      char *value LOCAL = sym_loc_text(sc, vlog_loc(vlog_value(p)), 200);
      if (value == NULL)
         continue;

      if (count++ > 0)
         tb_append(tb, ',');
      tb_append(tb, '{');
      if (vlog_has_ident(p)) {
         tb_cat(tb, "\"name\":");
         scan_json_string(tb, sym_simple(vlog_ident(p)));
         tb_append(tb, ',');
      }
      tb_cat(tb, "\"value\":");
      scan_json_string(tb, value);
      tb_append(tb, '}');
   }
   tb_append(tb, ']');

   if (count > 0)
      sym_extra_raw(sc, "generic_map", tb_get(tb));
}

// A generate block is a symbol of its own.  The name of an unnamed block
// is the one the elaborator gives it and does not appear in the source so
// the symbol is placed at the start of the block.
static void vlog_sym_gen_block(sym_ctx_t *sc, vlog_node_t b, const char *gen,
                               const char *range, const char *path)
{
   if (vlog_kind(b) != V_GEN_BLOCK || !vlog_has_ident(b))
      return;

   const char *name = sym_simple(vlog_ident(b));
   const loc_t *loc = vlog_loc(b);
   if (!loc_invalid_p(loc)) {
      if (sc->nsyms++ > 0)
         tb_append(sc->syms, ',');

      tb_cat(sc->syms, "{\"name\":");
      scan_json_string(sc->syms, name);
      tb_cat(sc->syms, ",\"kind\":\"generate\",\"container\":");
      scan_json_string(sc->syms, path);
      tb_printf(sc->syms, ",\"gen\":\"%s\"", gen);
      if (range != NULL) {
         tb_cat(sc->syms, ",\"range\":");
         scan_json_string(sc->syms, range);
      }
      sym_json_pos(sc->syms, loc, sc->file, name, false, false);
      sym_json_span(sc->syms, loc);
      tb_append(sc->syms, '}');
   }

   char *sub LOCAL = xasprintf("%s.%s", path, name);
   for (unsigned i = 0; i < vlog_decls(b); i++)
      vlog_sym_decl(sc, vlog_decl(b, i), sub);
   vlog_sym_stmts(sc, b, sub);
}

// Is the conditional generate construct a case generate?  Both are the
// same node kind but the source of a case starts with the keyword.
static bool vlog_sym_is_case(vlog_node_t v)
{
   const loc_t *loc = vlog_loc(v);
   if (loc_invalid_p(loc))
      return false;

   loc_t at = *loc;
   at.line_delta = 0;
   const char *src = loc_get_source(&at);
   if (src == NULL)
      return false;

   src += loc->first_column;
   return strncmp(src, "case", 4) == 0 && !sym_word_char(src[4]);
}

static void vlog_sym_stmts(sym_ctx_t *sc, vlog_node_t v, const char *path)
{
   for (unsigned i = 0; i < vlog_stmts(v); i++) {
      vlog_node_t s = vlog_stmt(v, i);
      switch (vlog_kind(s)) {
      case V_INST_LIST:
         for (unsigned j = 0; j < vlog_stmts(s); j++) {
            vlog_node_t inst = vlog_stmt(s, j);
            if (vlog_kind(inst) == V_MOD_INST && vlog_has_ident(inst)) {
               vlog_sym_inst_fields(sc, s);
               sym_add(sc, sym_simple(vlog_ident(inst)), "instance",
                       vlog_has_ident(s) ? istr(vlog_ident(s)) : NULL, path,
                       vlog_loc(inst));
            }
         }
         break;
      case V_GEN_BLOCK:
         vlog_sym_gen_block(sc, s, "block", NULL, path);
         break;
      case V_FOR_GENERATE:
         {
            char *range LOCAL = vlog_sym_for_range(sc, s);
            for (unsigned j = 0; j < vlog_stmts(s); j++)
               vlog_sym_gen_block(sc, vlog_stmt(s, j), "for", range, path);
         }
         break;
      case V_IF_GENERATE:
         {
            const char *gen = vlog_sym_is_case(s) ? "case" : "if";
            for (unsigned j = 0; j < vlog_conds(s); j++) {
               vlog_node_t c = vlog_cond(s, j);
               for (unsigned k = 0; k < vlog_stmts(c); k++)
                  vlog_sym_gen_block(sc, vlog_stmt(c, k), gen, NULL, path);
            }
         }
         break;
      default:
         break;
      }
   }
}

static void vlog_sym_scope(sym_ctx_t *sc, vlog_node_t v, const char *path)
{
   bool ports = false, decls = false, stmts = false;
   switch (vlog_kind(v)) {
   case V_MODULE:
   case V_PROGRAM:
      ports = decls = stmts = true;
      break;
   case V_PACKAGE:
   case V_CLASS_DECL:
      decls = true;
      break;
   case V_FUNC_DECL:
   case V_TASK_DECL:
   case V_CONSTRUCTOR:
      ports = decls = true;
      break;
   default:
      return;
   }

   if (ports && vlog_kind(v) != V_CONSTRUCTOR)
      for (unsigned i = 0; i < vlog_ports(v); i++)
         vlog_sym_decl(sc, vlog_port(v, i), path);
   if (decls)
      for (unsigned i = 0; i < vlog_decls(v); i++)
         vlog_sym_decl(sc, vlog_decl(v, i), path);
   if (stmts)
      vlog_sym_stmts(sc, v, path);
}

static void vlog_ref_cb(vlog_node_t v, void *context)
{
   sym_ctx_t *sc = context;

   switch (vlog_kind(v)) {
   case V_REF:
   case V_USER_FCALL:
   case V_USER_TCALL:
   case V_MEMBER_REF:
      {
         if (!vlog_has_ident(v))
            return;
         const char *name = istr(vlog_ident(v));
         const loc_t *target = NULL;
         const char *tname = NULL;
         if (vlog_has_ref(v)) {
            vlog_node_t d = vlog_ref(v);
            if (vlog_has_ident(d)) {
               target = vlog_loc(d);
               tname = istr(vlog_ident(d));
            }
         }
         sym_add_ref(sc, name,
                     vlog_kind(v) == V_REF ? "name"
                     : vlog_kind(v) == V_MEMBER_REF ? "field" : "call",
                     vlog_loc(v), vlog_kind(v) == V_MEMBER_REF, target, tname,
                     NULL);
      }
      break;

   case V_INST_LIST:
      {
         if (!vlog_has_ident(v) || vlog_stmts(v) == 0)
            return;
         char *hint LOCAL = xasprintf("?%s", istr(vlog_ident(v)));
         sym_add_ref(sc, istr(vlog_ident(v)), "module", vlog_loc(v), false,
                     NULL, NULL, hint);
      }
      break;

   default:
      break;
   }
}

static void scan_vhdl_unit(tree_t unit, text_buf_t *units, unsigned *nunits,
                           ident_t **provided, unsigned *nprovided,
                           sym_ctx_t *sc)
{
   const char *kind = NULL;
   bool has_ports = false;
   ident_t name = tree_ident(unit);

   switch (tree_kind(unit)) {
   case T_ENTITY:
      kind = "entity";
      has_ports = tree_ports(unit) > 0;
      break;
   case T_ARCH:
      kind = "architecture";
      lib_scan_note(scan_unit_name(name));
      break;
   case T_PACKAGE:
   case T_PACK_INST:
      kind = "package";
      break;
   case T_PACK_BODY:
      kind = "package-body";
      lib_scan_note(scan_unit_name(name));
      break;
   case T_CONFIGURATION:
      kind = "configuration";
      if (tree_has_ident2(unit)) {
         ident_t entity = scan_unit_name(tree_ident2(unit));
         if (ident_runtil(entity, '.') == entity)
            entity = ident_prefix(ident_until(name, '.'), entity, '.');
         lib_scan_note(entity);
      }
      break;
   case T_CONTEXT:
      kind = "context";
      break;
   case T_VUNIT:
      kind = "vunit";
      break;
   default:
      return;
   }

   scan_ctx_t ctx = { .tb = units, .inst = tb_new() };
   tree_visit_only(unit, scan_instance_cb, &ctx, T_INSTANCE);

   if ((*nunits)++ > 0)
      tb_append(units, ',');

   tb_cat(units, "{\"name\":");
   scan_json_string(units, istr(name));
   tb_printf(units, ",\"kind\":\"%s\"", kind);
   if (tree_kind(unit) == T_ENTITY)
      tb_printf(units, ",\"ports\":%s", has_ports ? "true" : "false");
   tb_printf(units, ",\"instantiates\":[%s]", tb_get(ctx.inst));

   if (sc != NULL) {
      const char *simple = sym_simple(name);
      if (tree_kind(unit) == T_ARCH) {
         const char *dash = strrchr(simple, '-');
         if (dash != NULL)
            simple = dash + 1;
      }
      else if (tree_kind(unit) == T_PACK_BODY)
         simple = sym_simple(scan_unit_name(name));
      sym_json_pos(units, tree_loc(unit), sc->file, simple, true, false);
      sym_json_span(units, tree_loc(unit));
      vhdl_sym_scope(sc, unit, istr(name));
      tree_visit(unit, vhdl_ref_cb, sc);
   }

   tb_append(units, '}');

   tb_free(ctx.inst);
   free(ctx.seen);

   // Units which are not primary (and so cannot be required) are not
   // recorded as provided
   ident_t prov = NULL;
   switch (tree_kind(unit)) {
   case T_ENTITY:
   case T_PACKAGE:
   case T_PACK_INST:
   case T_CONFIGURATION:
   case T_CONTEXT:
   case T_VUNIT:
      prov = name;
      break;
   default:
      break;
   }

   if (prov != NULL) {
      *provided = xrealloc_array(*provided, *nprovided + 1, sizeof(ident_t));
      (*provided)[(*nprovided)++] = prov;
   }
}

static void scan_inst_list_cb(vlog_node_t v, void *context)
{
   scan_ctx_t *ctx = context;

   if (vlog_stmts(v) == 0 || !vlog_has_ident(v))
      return;   // Not an instantiation

   ident_t name = vlog_ident(v);
   if (name == error_marker())
      return;

   for (unsigned i = 0; i < ctx->nseen; i++) {
      if (ctx->seen[i] == name)
         return;
   }

   if (ctx->nseen == ctx->maxseen) {
      ctx->maxseen = MAX(8, ctx->maxseen * 2);
      ctx->seen = xrealloc_array(ctx->seen, ctx->maxseen, sizeof(ident_t));
   }

   ctx->seen[ctx->nseen++] = name;

   if (ctx->nseen > 1)
      tb_append(ctx->inst, ',');
   scan_json_string(ctx->inst, istr(name));
}

static bool scan_vlog_has_ports(vlog_node_t unit)
{
   if (vlog_ports(unit) > 0)
      return true;

   const unsigned ndecls = vlog_decls(unit);
   for (unsigned i = 0; i < ndecls; i++) {
      if (vlog_kind(vlog_decl(unit, i)) == V_IFACE_PORT)
         return true;
   }

   return false;
}

static void scan_vlog_unit(vlog_node_t unit, text_buf_t *units,
                           unsigned *nunits, ident_t **provided,
                           unsigned *nprovided, sym_ctx_t *sc)
{
   const char *kind = NULL;
   bool has_ports = false;

   switch (vlog_kind(unit)) {
   case V_MODULE:
      if (vlog_flags(unit) & VLOG_F_INTERFACE)
         kind = "interface";
      else if (vlog_flags(unit) & VLOG_F_CHECKER)
         kind = "checker";
      else
         kind = "module";
      has_ports = scan_vlog_has_ports(unit);
      break;
   case V_PROGRAM:
      kind = "program";
      has_ports = scan_vlog_has_ports(unit);
      break;
   case V_PACKAGE:
      kind = "package";
      break;
   case V_PRIMITIVE:
      kind = "primitive";
      break;
   case V_CONFIG:
      kind = "configuration";
      break;
   default:
      return;
   }

   ident_t name = vlog_ident(unit);
   ident_t simple = vlog_has_ident2(unit) ? vlog_ident2(unit)
      : ident_rfrom(name, '.');

   if (simple == error_marker())
      return;   // Syntax error in the name: there is no unit to report

   scan_ctx_t ctx = { .tb = units, .inst = tb_new() };
   vlog_visit_only(unit, scan_inst_list_cb, &ctx, V_INST_LIST);

   if ((*nunits)++ > 0)
      tb_append(units, ',');

   tb_cat(units, "{\"name\":");
   scan_json_string(units, istr(name));
   tb_printf(units, ",\"kind\":\"%s\"", kind);
   if (vlog_kind(unit) == V_MODULE || vlog_kind(unit) == V_PROGRAM)
      tb_printf(units, ",\"ports\":%s", has_ports ? "true" : "false");
   tb_printf(units, ",\"instantiates\":[%s]", tb_get(ctx.inst));

   if (sc != NULL) {
      sym_json_pos(units, vlog_loc(unit), sc->file, istr(simple), false, false);
      sym_json_span(units, vlog_loc(unit));
      vlog_sym_scope(sc, unit, istr(name));
      vlog_visit(unit, vlog_ref_cb, sc);
   }

   tb_append(units, '}');

   tb_free(ctx.inst);
   free(ctx.seen);

   // A reference to the unit by name from the same file is satisfied
   char *ref LOCAL = xasprintf("?%s", istr(simple));
   *provided = xrealloc_array(*provided, *nprovided + 2, sizeof(ident_t));
   (*provided)[(*nprovided)++] = name;
   (*provided)[(*nprovided)++] = ident_new(ref);
}

unsigned scan_file_deps(const char *file, text_buf_t *json)
{
   // Parse the file as analysis would but without any libraries present:
   // references to missing units are recorded instead of being errors

   lib_t prev = lib_work();
   lib_t work = lib_tmp(istr(lib_name(prev)));   // Fresh for each file
   lib_set_work(work);

   lib_set_scan_mode(true);
   diag_set_scan_filter(true);
   const unsigned old_limit = set_error_limit(UINT_MAX);

   // Generated sources such as large ROM initialisers and packages with
   // many covergroups (each expanded to a class) can exceed the default
   // arena size and a scan must not die on those: the address space is
   // only committed when used
   const size_t old_arena = opt_get_size(OPT_ARENA_SIZE);
   opt_set_size(OPT_ARENA_SIZE, MAX(old_arena, (size_t)1 << 28));

   lib_scan_clear();

   const unsigned base_errors = diag_scan_errors();

   LOCAL_TEXT_BUF units = tb_new();
   unsigned nunits = 0, nprovided = 0;
   ident_t *provided = NULL;
   const char *language = "vhdl";

   sym_ctx_t sctx = { .file = file };
   sym_ctx_t *sc = NULL;
   if (scan_want_symbols) {
      sc = &sctx;
      sctx.syms = tb_new();
      sctx.refs = tb_new();
      sctx.extra = tb_new();
   }

   LOCAL_TEXT_BUF fsms = scan_want_fsm ? tb_new() : NULL;
   unsigned nfsms = 0;

   const bool recovering = parse_recovery();
   if (recovering) {
      lint_errors_reset();
      vlog_fsm_reset_skipped();
      vhdl_fsm_reset_skipped();
   }

   input_from_file(file);

   switch (source_kind()) {
   case SOURCE_VHDL:
      {
         tree_t unit;
         while ((unit = parse())) {
            lib_put(work, unit);
            sctx.vhdl = true;
            scan_vhdl_unit(unit, units, &nunits, &provided, &nprovided, sc);
            if (fsms != NULL)
               vhdl_fsm_scan(unit, fsms, &nfsms);
         }
      }
      break;

   case SOURCE_VERILOG:
      {
         language = "verilog";

         // Each file is scanned as if it were alone unless the files are
         // to be treated as one compilation unit
         if (!opt_get_int(OPT_SINGLE_UNIT))
            vlog_preprocess_reset();

         LOCAL_TEXT_BUF tb = tb_new();
         input_record_includes(true);
         vlog_preprocess(tb, true);
         input_record_includes(false);

         file_ref_t file_ref = loc_file_ref(file, NULL);
         input_from_buffer(tb_get(tb), tb_len(tb), file_ref, SOURCE_VERILOG);

         vlog_node_t unit;
         while ((unit = vlog_parse())) {
            if (is_top_level(unit))
               lib_put_vlog(work, unit);
            sctx.vhdl = false;
            scan_vlog_unit(unit, units, &nunits, &provided, &nprovided, sc);
            if (fsms != NULL)
               vlog_fsm_scan(unit, fsms, &nfsms);
         }
         protect_wipe((void *)tb_get(tb), tb_len(tb));
      }
      break;

   case SOURCE_SDF:
      language = "sdf";
      break;
   }

   tb_cat(json, "{\"file\":");
   scan_json_path(json, file);
   tb_printf(json, ",\"language\":\"%s\",\"units\":[%s],\"requires\":[",
             language, tb_get(units));

   unsigned count, nreq = 0;
   const ident_t *refs = lib_scan_refs(&count);
   ident_t *done = xmalloc_array(MAX(count, 1), sizeof(ident_t));
   for (unsigned i = 0; i < count; i++) {
      ident_t ref = scan_unit_name(refs[i]);
      if (ref == well_known(W_STD_STANDARD))
         continue;

      bool skip = false;
      for (unsigned j = 0; j < nprovided && !skip; j++)
         skip = provided[j] == ref;
      for (unsigned j = 0; j < nreq && !skip; j++)
         skip = done[j] == ref;

      if (!skip) {
         done[nreq] = ref;
         scan_json_list_item(json, &nreq, istr(ref));
      }
   }
   free(done);
   free(provided);

   tb_cat(json, "],\"includes\":[");

   unsigned nincl = 0;
   if (!strcmp(language, "verilog")) {
      unsigned n;
      const char *const *files = input_included_files(&n);
      for (unsigned i = 0; i < n; i++)
         scan_json_list_item(json, &nincl, files[i]);
   }

   tb_cat(json, "]");

   if (sc != NULL) {
      tb_printf(json, ",\"symbols\":[%s],\"refs\":[%s]", tb_get(sctx.syms),
                tb_get(sctx.refs));
      tb_free(sctx.syms);
      tb_free(sctx.refs);
      tb_free(sctx.extra);
   }

   if (nfsms > 0)
      tb_printf(json, ",\"fsms\":[%s]", tb_get(fsms));

   if (recovering) {
      LOCAL_TEXT_BUF spans = tb_new();
      lint_damaged_spans(loc_file_ref(file, NULL), spans);
      if (tb_len(spans) > 0)
         tb_printf(json, ",\"damaged\":[%s]", tb_get(spans));

      const unsigned skipped = vlog_fsm_skipped() + vhdl_fsm_skipped();
      if (skipped > 0)
         tb_printf(json, ",\"fsms_skipped\":%u", skipped);
   }

   const unsigned errors = diag_scan_errors() - base_errors;
   if (errors > 0)
      tb_printf(json, ",\"errors\":%u", errors);

   tb_cat(json, "}\n");

   opt_set_size(OPT_ARENA_SIZE, old_arena);
   set_error_limit(old_limit);
   diag_set_scan_filter(false);
   lib_set_scan_mode(false);

   lib_set_work(prev);
   lib_free(work);

   return errors;
}
