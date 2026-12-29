//
//  Copyright (C) 2026  Nick Gasson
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
#include "hash.h"
#include "ident.h"
#include "option.h"
#include "parse.h"
#include "protect.h"
#include "vlog/vlog-phase.h"

#include <assert.h>
#include <string.h>
#include <stdlib.h>

#define MAX_INCLUDE_DEPTH 100
#define MAX_MACRO_DEPTH   256

static int include_depth = 0;

typedef struct {
   bool  active;
   int   line_delta;
   char *file;
} line_override_t;

static line_override_t line_overrides[MAX_INCLUDE_DEPTH + 1];

static void clear_line_override(int depth)
{
   if (depth >= 0 && depth <= MAX_INCLUDE_DEPTH) {
      free(line_overrides[depth].file);
      line_overrides[depth].file = NULL;
      line_overrides[depth].active = false;
      line_overrides[depth].line_delta = 0;
   }
}

static void parse_line_directive(const char *args, const loc_t *loc)
{
   const char *p = args;
   while (*p == ' ' || *p == '\t')
      p++;
   if (*p < '0' || *p > '9')
      return;

   char *end = NULL;
   long line_no = strtol(p, &end, 10);
   if (end == p)
      return;
   p = end;

   while (*p == ' ' || *p == '\t')
      p++;
   if (*p != '"')
      return;
   p++;

   LOCAL_TEXT_BUF fb = tb_new();
   while (*p != '\0' && *p != '"') {
      if (*p == '\\' && p[1] != '\0')
         p++;
      tb_append(fb, *p++);
   }
   if (*p != '"')
      return;

   if (include_depth >= 0 && include_depth <= MAX_INCLUDE_DEPTH) {
      clear_line_override(include_depth);
      line_overrides[include_depth].active = true;
      line_overrides[include_depth].line_delta =
         (int)line_no - (int)(loc->first_line + 1);
      line_overrides[include_depth].file = xstrdup(tb_get(fb));
   }
}

typedef struct _ifdef_stack ifdef_stack_t;

#define BEGIN(s)                                         \
   EXTEND(s);                                            \
   state.start_loc = LOC_INVALID;                        \

struct _ifdef_stack {
   ifdef_stack_t *next;
   loc_t          loc;
   int            state;
   bool           cond;
};

typedef struct {
   ident_t  name;
   char    *def;
} macro_arg_t;

typedef A(macro_arg_t) arg_list_t;
typedef A(loc_t) loc_stack_t;

typedef struct {
   ident_t     name;
   loc_t       loc;
   text_buf_t *text;
   arg_list_t  args;
   bool        has_args;
   bool        error;
   int         expanding;   // Expansions of this macro in progress
   bool        retired;     // Redefined or undefined while expanding
} macro_t;

typedef enum {
   PP_INITIAL, PP_C_COMMENT,
} pp_mode_t;

typedef enum {
   STRING_CONT_NONE,
   STRING_CONT_LINE,   // Lexed a string which ends in a backslash
   STRING_CONT_NEXT,   // The next line starts inside the string
} string_cont_t;

static string_cont_t string_cont = STRING_CONT_NONE;

static hash_t        *macros;
static text_buf_t    *output;
static ifdef_stack_t *ifdefs = NULL;
static bool           emit_locs;
static bool           in_macro_quote;   // Inside a string made by `" `"
static pp_mode_t      mode;
static parse_state_t  state;
static hash_t        *macro_args = NULL;
static hash_t        *caller_args = NULL;
static loc_stack_t    macro_locs;

extern loc_t yylloc;
extern yylval_t yylval;
extern scan_buf_t yyspan;

static void p_block_of_text(void);
static void p_expression(text_buf_t *tb);
static void p_text_macro_usage(void);

static void free_macro(macro_t *m)
{
   tb_free(m->text);
   for (int i = 0; i < m->args.count; i++)
      free(m->args.items[i].def);
   ACLEAR(m->args);
   free(m);
}

static void retire_macro(macro_t *m)
{
   // The scanner may still be reading the text of a macro which redefines
   // or undefines itself: it is freed when its last expansion ends

   if (m->expanding > 0)
      m->retired = true;
   else
      free_macro(m);
}

static void free_macros(void)
{
   const void *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN; hash_iter(macros, &it, &key, &value); )
      retire_macro(value);

   hash_free(macros);
   macros = NULL;
}

static void undefall_macro(void)
{
   free_macros();
   macros = hash_new(64);
}

static void vlog_define_cb(const char *key, const char *value, void *ctx)
{
   macro_t *m = xcalloc(sizeof(macro_t));
   m->name = ident_new(key);
   m->loc  = LOC_INVALID;
   m->text = tb_new();

   tb_cat(m->text, value);

   hash_put(macros, m->name, m);
}

static token_t lex_identifier(scan_buf_t buf)
{
   char ch;
   while (scan_peek(buf, &ch)) {
      switch (ch) {
      case 'a'...'z':
      case 'A'...'Z':
      case '0'...'9':
      case '_':
         scan_advance(&buf);
         continue;
      default:
         goto out;
      }
   }

 out:
   return make_token(tID, buf, (yylval_t){ .span = buf });
}

static token_t lex_directive(scan_buf_t buf)
{
   char ch;
   while (scan_peek(buf, &ch)) {
      switch (ch) {
      case 'a'...'z':
      case 'A'...'Z':
      case '0'...'9':
      case '_':
         scan_advance(&buf);
         continue;
      default:
         goto out;
      }
   }

 out:
   // TODO: use a DFA here

   if (buf.len == 7 && strncmp(buf.ptr, "`define", buf.len) == 0)
      return make_token(tDEFINE, buf, (yylval_t){ .span = buf });
   if (buf.len == 6 && strncmp(buf.ptr, "`ifdef", buf.len) == 0)
      return make_token(tIFDEF, buf, (yylval_t){ .span = buf });
   if (buf.len == 7 && strncmp(buf.ptr, "`ifndef", buf.len) == 0)
      return make_token(tIFNDEF, buf, (yylval_t){ .span = buf });
   if (buf.len == 6 && strncmp(buf.ptr, "`endif", buf.len) == 0)
      return make_token(tENDIF, buf, (yylval_t){ .span = buf });
   if (buf.len == 5 && strncmp(buf.ptr, "`else", buf.len) == 0)
      return make_token(tCONDELSE, buf, (yylval_t){ .span = buf });
   if (buf.len == 6 && strncmp(buf.ptr, "`elsif", buf.len) == 0)
      return make_token(tCONDELSIF, buf, (yylval_t){ .span = buf });
   if (buf.len == 12 && strncmp(buf.ptr, "`undefineall", buf.len) == 0)
      return make_token(tUNDEFALL, buf, (yylval_t){ .span = buf });
   if (buf.len == 6 && strncmp(buf.ptr, "`undef", buf.len) == 0)
      return make_token(tUNDEF, buf, (yylval_t){ .span = buf });
   if (buf.len == 8 && strncmp(buf.ptr, "`include", buf.len) == 0)
      return make_token(tINCLUDE, buf, (yylval_t){ .span = buf });

   if (buf.len == 10 && strncmp(buf.ptr, "`timescale", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 16 && strncmp(buf.ptr, "`default_nettype", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 9 && strncmp(buf.ptr, "`resetall", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 7 && strncmp(buf.ptr, "`pragma", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 8 && strncmp(buf.ptr, "`protect", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 5 && strncmp(buf.ptr, "`line", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 18 && strncmp(buf.ptr, "`unconnected_drive", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 20 && strncmp(buf.ptr, "`nounconnected_drive", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 15 && strncmp(buf.ptr, "`begin_keywords", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 13 && strncmp(buf.ptr, "`end_keywords", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 11 && strncmp(buf.ptr, "`celldefine", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });
   if (buf.len == 14 && strncmp(buf.ptr, "`endcelldefine", buf.len) == 0)
      return make_token(tTEXT, buf, (yylval_t){ .span = buf });

   return make_token(tMACROUSAGE, buf, (yylval_t){ .span = buf });
}

static bool is_ignored_directive(scan_buf_t span)
{
   return (span.len == 7 && strncmp(span.ptr, "`pragma", span.len) == 0)
      || (span.len == 8 && strncmp(span.ptr, "`protect", span.len) == 0)
      || (span.len == 5 && strncmp(span.ptr, "`line", span.len) == 0);
}

static void append_token_raw(text_buf_t *tb, token_t tok)
{
   switch (tok) {
   case tLPAREN:
   case tRPAREN:
   case tLBRACE:
   case tRBRACE:
   case tLSQUARE:
   case tRSQUARE:
   case tCOMMA:
   case tEQ:
      tb_append(tb, state.last_lval.ch);
      break;
   case tCONTINUATION:
      tb_append(tb, '\\');
      break;
   case tNEWLINE:
      tb_append(tb, '\n');
      break;
   default:
      tb_catn(tb, state.last_lval.span.ptr, state.last_lval.span.len);
      break;
   }
}

static bool line_is_protect_kw(const char *dir_name, const char *args,
                               const char *kw)
{
   const char *p = args;
   while (*p == ' ' || *p == '\t')
      p++;

   if (strcmp(dir_name, "`pragma") == 0) {
      if (strncasecmp(p, "protect", 7) != 0)
         return false;
      p += 7;
      if (*p != ' ' && *p != '\t' && *p != '\0')
         return false;
      while (*p == ' ' || *p == '\t')
         p++;
   }

   size_t kwlen = strlen(kw);
   if (strncasecmp(p, kw, kwlen) != 0)
      return false;
   char after = p[kwlen];
   return after == '\0' || after == ' ' || after == '\t' || after == ','
      || after == '\r' || after == '\n';
}

static void p_protect_envelope(const char *dir_name, const char *first_args,
                               const loc_t *outer_loc)
{
   LOCAL_TEXT_BUF env = tb_new();
   tb_cat(env, dir_name);
   tb_cat(env, first_args);
   tb_append(env, '\n');

   bool closed = line_is_protect_kw(dir_name, first_args, "end_protected");
   while (!closed) {
      if (peek() == tNEWLINE)
         consume(tNEWLINE);
      if (peek() == tEOF)
         break;

      LOCAL_TEXT_BUF line = tb_new();
      const char *first_dir = NULL;
      bool saw_first = false;
      for (token_t next = peek(); next != tNEWLINE && next != tEOF;
           next = peek()) {
         consume(next);
         if (!saw_first && next != tWHITESPACE) {
            saw_first = true;
            if (next == tTEXT && state.last_lval.span.len == 7
                && strncmp(state.last_lval.span.ptr, "`pragma", 7) == 0)
               first_dir = "`pragma";
            else if (next == tTEXT && state.last_lval.span.len == 8
                     && strncmp(state.last_lval.span.ptr, "`protect", 8) == 0)
               first_dir = "`protect";
         }
         append_token_raw(line, next);
      }

      const char *lstr = tb_get(line);
      tb_cat(env, lstr);
      tb_append(env, '\n');

      if (first_dir != NULL) {
         const char *after = strstr(lstr, first_dir);
         if (after != NULL
             && line_is_protect_kw(first_dir, after + strlen(first_dir),
                                   "end_protected"))
            closed = true;
      }
   }

   // Inside an inactive `ifdef branch, skip without requiring keys
   if (ifdefs != NULL && !ifdefs->cond)
      return;

   if (!closed) {
      error_at(outer_loc, "unterminated IEEE 1735 protected envelope");
      return;
   }

   // Under --preprocess (emit_locs == false), pass envelope through verbatim
   if (!emit_locs) {
      tb_catn(output, tb_get(env), tb_len(env));
      return;
   }

   protect_result_t res;
   protect_status_t st = protect_decrypt_envelope(tb_get(env), tb_len(env),
                                                  false, *outer_loc, true,
                                                  &res);
   if (st != PROTECT_OK) {
      protect_free_result(&res);
      return;
   }

   const uint32_t rights_id = protect_intern_rights(&res.rights);
   const file_ref_t pref = loc_file_ref_protected(outer_loc, rights_id);

   tb_printf(output, "\n`__nvc_protect_push %u,%u\n",
             rights_id, outer_loc->first_line);

   if (state.tokenq_head != state.tokenq_tail
       && state.tokenq[state.tokenq_tail].token == tEOF)
      drop_token(&state);

   hash_t *saved_args = macro_args;
   macro_args = NULL;

   push_buffer(res.plaintext, res.plaintext_len, pref);
   while (not_at_token(tEOF))
      p_block_of_text();
   consume(tEOF);
   pop_buffer();

   macro_args = saved_args;

   tb_cat(output, "\n`__nvc_protect_pop\n");
   protect_free_result(&res);
}

static void check_ignored_directive(const char *name, const char *args,
                                    const loc_t *loc)
{
   // IEEE 1800-2017 sections 22.11 and 22.12
   const char *p = args;
   while (isspace_iso88591(*p))
      p++;

   if (strcmp(name, "`pragma") == 0) {
      if (!isalpha_iso88591(*p) && *p != '_')
         error_at(loc, "`pragma requires a pragma name");
      return;
   }

   bool valid = isdigit_iso88591(*p);
   while (isdigit_iso88591(*p))
      p++;

   while (isspace_iso88591(*p))
      p++;

   if (valid && *p == '"') {
      const char *end = strchr(p + 1, '"');
      valid = end != NULL;
      if (valid)
         p = end + 1;
   }
   else
      valid = false;

   if (valid) {
      while (isspace_iso88591(*p))
         p++;

      valid = *p >= '0' && *p <= '2';
      if (valid)
         p++;

      while (isspace_iso88591(*p))
         p++;

      valid = valid && *p == '\0';
   }

   if (!valid)
      error_at(loc, "`line requires a line number, a file name in double "
               "quotes and a level of 0, 1 or 2");
}

static token_t lex_macro_escape(scan_buf_t buf)
{
   // Macro string-construction escapes (IEEE 1800-2017 22.5.1)

   char ch;
   if (!scan_next(&buf, &ch))
      return tEOF;

   switch (ch) {
   case '"':
      return make_token(tMACROQUOTE, buf, (yylval_t){ .span = buf });
   case '`':
      return make_token(tMACROJOIN, buf, (yylval_t){ .span = buf });
   case '\\':
      {
         scan_buf_t look = buf;
         char p2, p3;
         if (scan_peek(look, &p2) && p2 == '`') {
            scan_advance(&look);
            if (scan_peek(look, &p3) && p3 == '"') {
               scan_advance(&look);
               return make_token(tMACROESCQUOTE, look,
                                 (yylval_t){ .span = look });
            }
         }

         return make_token(tTEXT, buf, (yylval_t){ .span = buf });
      }
   default:
      should_not_reach_here();
   }
}

static token_t lex_whitespace(scan_buf_t buf)
{
   char ch;
   while (scan_peek(buf, &ch)) {
      switch (ch) {
      case ' ':
      case '\t':
         scan_advance(&buf);
         continue;
      default:
         goto out;
      }
   }

 out:
   return make_token(tWHITESPACE, buf, (yylval_t){ .span = buf });
}

static token_t lex_newline(scan_buf_t buf)
{
   if (string_cont == STRING_CONT_LINE)
      string_cont = STRING_CONT_NEXT;

   make_token(tNEWLINE, buf, (yylval_t){ .ch = '\n' });
   scan_next_line();
   return tNEWLINE;
}

static token_t lex_dos_newline(scan_buf_t buf)
{
   char ch;
   if (scan_peek(buf, &ch) && ch == '\n') {
      scan_advance(&buf);
      make_token(tNEWLINE, buf, (yylval_t){ .ch = '\n' });
      scan_next_line();
      return tNEWLINE;
   }

   return make_token(tTEXT, buf, (yylval_t){ .span = buf });
}

static token_t lex_continuation(scan_buf_t buf)
{
   char ch;
   if (scan_peek(buf, &ch)) {
      switch (ch) {
      case '\n':
         return make_token(tCONTINUATION, buf, (yylval_t){});
      case '\r':
         scan_advance(&buf);
         if (scan_peek(buf, &ch) && ch == '\n')
            return make_token(tCONTINUATION, buf, (yylval_t){});
         break;
      default:
         break;
      }
   }

   return make_token(tTEXT, buf, (yylval_t){ .span = buf });
}

static token_t lex_string(scan_buf_t buf)
{
   char ch;
   while (scan_peek(buf, &ch)) {
      switch (ch) {
      case '"':
         scan_advance(&buf);
         goto out;
      case '\n':
         return make_token(tTEXT, buf, (yylval_t){ .span = buf });
      case '\\':
         scan_advance(&buf);
         if (scan_peek(buf, &ch) && ch == '\n') {
            // The string continues on the next line
            string_cont = STRING_CONT_LINE;
            return make_token(tTEXT, buf, (yylval_t){ .span = buf });
         }
         else if (scan_peek(buf, &ch))
            scan_advance(&buf);   // Escaped quote does not end the string
         continue;
      default:
         scan_advance(&buf);
         continue;
      }
   }

 out:
   return make_token(tSTRING, buf, (yylval_t){ .span = buf });
}

static token_t lex_text(scan_buf_t buf)
{
   char ch;
   while (scan_peek(buf, &ch)) {
      switch (ch) {
      case '_':
         // Part of a number but not of an identifier following an operator
         if (!isdigit_iso88591(buf.ptr[0]))
            goto out;
         // Fall-through
      case '0'...'9':
      case '?': case '\'':
      case '+': case '-':  case '*':
         scan_advance(&buf);
         continue;
      default:
         goto out;
      }
   }

 out:
   return make_token(tTEXT, buf, (yylval_t){ .span = buf });
}

static token_t lex_line_comment(scan_buf_t buf)
{
   char ch;
   while (scan_peek(buf, &ch)) {
      switch (ch) {
      case '\r':
      case '\n':
         goto out;
      default:
         scan_advance(&buf);
         continue;
      }
   }

 out:
   return make_token(tCOMMENT, buf, (yylval_t){ .span = buf });
}

static token_t lex_c_comment(scan_buf_t buf)
{
   assert(mode == PP_C_COMMENT);

   char last;
   if (!scan_next(&buf, &last)) {
      error_at(&yylloc, "unterminated block comment");
      mode = PP_INITIAL;
      return tEOF;
   }

   if (last == '\r')
      return lex_dos_newline(buf);
   else if (last == '\n')
      return lex_newline(buf);

   for (char peek; scan_peek(buf, &peek); last = peek) {
      if (last == '*' && peek == '/') {
         scan_advance(&buf);
         mode = PP_INITIAL;
         goto out;
      }
      else if (peek == '\n' || peek == '\r')
         goto out;
      else
         scan_advance(&buf);
   }

 out:
   return make_token(tCOMMENT, buf, (yylval_t){ .span = buf });
}

static token_t vlogpp_lex(void)
{
   scan_buf_t buf = get_input_buffer();

   if (mode == PP_C_COMMENT)
      return lex_c_comment(buf);

   char ch;
   if (string_cont == STRING_CONT_NEXT) {
      string_cont = STRING_CONT_NONE;
      if (scan_peek(buf, &ch) && ch != '\n' && ch != '\r')
         return lex_string(buf);
   }

   if (!scan_next(&buf, &ch))
      return tEOF;

   switch (ch) {
   case 'a'...'z':
   case 'A'...'Z':
   case '_':
      return lex_identifier(buf);
   case '`':
      if (scan_peek(buf, &ch)) {
         switch (ch) {
         case 'a'...'z':
         case 'A'...'Z':
         case '_':
            return lex_directive(buf);
         case '"':
         case '`':
         case '\\':
            return lex_macro_escape(buf);
         }
      }
      return lex_text(buf);
   case ' ':
   case '\t':
      return lex_whitespace(buf);
   case '(':
      return make_token(tLPAREN, buf, (yylval_t){ .ch = '(' });
   case ')':
      return make_token(tRPAREN, buf, (yylval_t){ .ch = ')' });
   case '{':
      return make_token(tLBRACE, buf, (yylval_t){ .ch = '{' });
   case '}':
      return make_token(tRBRACE, buf, (yylval_t){ .ch = '}' });
   case '[':
      return make_token(tLSQUARE, buf, (yylval_t){ .ch = '[' });
   case ']':
      return make_token(tRSQUARE, buf, (yylval_t){ .ch = ']' });
   case ',':
      return make_token(tCOMMA, buf, (yylval_t){ .ch = ',' });
   case '=':
      return make_token(tEQ, buf, (yylval_t){ .ch = '=' });
   case '/':
      if (scan_peek(buf, &ch)) {
         if (ch == '/')
            return lex_line_comment(buf);
         else if (ch == '*') {
            scan_advance(&buf);
            mode = PP_C_COMMENT;
            return make_token(tCOMMENT, buf, (yylval_t){ .span = buf });
         }
      }
      return lex_text(buf);
   case '\\':
      return lex_continuation(buf);
   case '\r':
      return lex_dos_newline(buf);
   case '\n':
      return lex_newline(buf);
   case '"':
      return lex_string(buf);
   default:
      return lex_text(buf);
   }
}

static ident_t p_identifier(void)
{
   if (consume(tID))
      return ident_new_n(state.last_lval.span.ptr, state.last_lval.span.len);
   else
      return error_marker();
}

static ident_t p_macro_identifier(void)
{
   ident_t id = p_identifier();
   if (macro_args != NULL) {
      const char *rep = hash_get(macro_args, id);
      if (rep != NULL) {
         while (*rep != '\0' && isspace_iso88591(*rep))
            rep++;
         size_t len = strlen(rep);
         while (len > 0 && isspace_iso88591(rep[len - 1]))
            len--;
         if (len > 0)
            return ident_new_n(rep, len);
      }
   }
   return id;
}

static void skip_formal_space(void)
{
   // The list of formal arguments may continue on the next line

   for (;;) {
      if (optional(tWHITESPACE))
         continue;
      else if (peek() == tNEWLINE) {
         consume(tNEWLINE);
         tb_append(output, '\n');
      }
      else
         break;
   }
}

static void trim_macro_arg(text_buf_t *tb)
{
   // IEEE 1800-2017 22.5.1: leading and trailing white space around an
   // actual argument or default text is stripped before substitution.
   // Preserve one trailing space if it terminates an escaped identifier.
   const char *s = tb_get(tb);
   size_t len = tb_len(tb);
   while (len > 0 && isspace_iso88591(s[len - 1]))
      len--;

   if (len > 0 && len < tb_len(tb)) {
      size_t start = len;
      while (start > 0 && !isspace_iso88591(s[start - 1]))
         start--;
      if (s[start] == '\\')
         len++;   // Keep single space terminating escaped identifier
   }

   tb_trim(tb, len);
}

static macro_arg_t p_formal_argument(void)
{
   // simple_identifier [ = default_text ]

   BEGIN("formal argument");

   macro_arg_t arg = {};

   skip_formal_space();

   arg.name = p_identifier();

   skip_formal_space();

   if (optional(tEQ)) {
      skip_formal_space();

      LOCAL_TEXT_BUF tb = tb_new();
      while (not_at_token(tCOMMA, tRPAREN))
         p_expression(tb);

      trim_macro_arg(tb);
      arg.def = tb_claim(tb);
   }

   return arg;
}

static void p_list_of_formal_arguments(macro_t *m)
{
   // formal_argument { , formal_argument }

   BEGIN("list of formal arguments");

   do {
      APUSH(m->args, p_formal_argument());
   } while (optional(tCOMMA));
}

static bool is_directive_name(ident_t name)
{
   // The compiler directives of Clause 22
   static const char *const names[] = {
      "__FILE__", "__LINE__", "begin_keywords", "celldefine",
      "default_nettype", "define", "else", "elsif", "end_keywords",
      "endcelldefine", "endif", "ifdef", "ifndef", "include", "line",
      "nounconnected_drive", "pragma", "resetall", "timescale",
      "unconnected_drive", "undef", "undefineall",
   };

   for (int i = 0; i < ARRAY_LEN(names); i++) {
      if (strcmp(istr(name), names[i]) == 0)
         return true;
   }

   return false;
}

static macro_t *p_text_macro_name(void)
{
   // text_macro_identifier [ ( list_of_formal_arguments ) ]

   BEGIN("text macro name");

   optional(tWHITESPACE);

   macro_t *m = xcalloc(sizeof(macro_t));
   m->name = p_macro_identifier();
   m->loc  = state.last_loc;
   m->text = tb_new();

   if (is_directive_name(m->name))
      error_at(&state.last_loc, "cannot redefine compiler directive %pQ as a "
               "text macro", m->name);

   if (optional(tLPAREN)) {
      m->has_args = true;
      p_list_of_formal_arguments(m);
      consume(tRPAREN);
   }

   macro_t *old = hash_get(macros, m->name);
   if (old != NULL)
      retire_macro(old);   // Redefined

   hash_put(macros, m->name, m);
   return m;
}

static void p_text_macro_definition(void)
{
   // `define text_macro_name macro_text

   BEGIN("text macro definition");

   consume(tDEFINE);

   macro_t *m = p_text_macro_name();

   optional(tWHITESPACE);

   bool in_block_comment = false;
   while (not_at_token(tEOF) && (in_block_comment || not_at_token(tNEWLINE))) {
      token_t tok = peek();
      switch (tok) {
      case tTEXT:
         consume(tok);
         if (state.last_lval.span.len > 0 && state.last_lval.span.ptr[0] == '"'
             && state.last_lval.span.ptr[state.last_lval.span.len - 1] != '\\')
            error_at(&state.last_loc, "string literal in macro text must "
                     "end on the same line");
         tb_catn(m->text, state.last_lval.span.ptr, state.last_lval.span.len);
         if (peek() == tNEWLINE && string_cont == STRING_CONT_NEXT) {
            consume(tNEWLINE);
            tb_append(m->text, '\n');
            tb_append(output, '\n');
         }
         break;
      case tWHITESPACE:
      case tID:
      case tMACROUSAGE:
      case tSTRING:
      case tMACROQUOTE:
      case tMACROESCQUOTE:
      case tMACROJOIN:
      case tDEFINE:
      case tIFDEF:
      case tIFNDEF:
      case tENDIF:
      case tCONDELSE:
      case tCONDELSIF:
      case tUNDEF:
      case tUNDEFALL:
      case tINCLUDE:
         consume(tok);   // Directives take effect when the macro is expanded
         tb_catn(m->text, state.last_lval.span.ptr, state.last_lval.span.len);
         break;
      case tLPAREN:
      case tRPAREN:
      case tLBRACE:
      case tRBRACE:
      case tLSQUARE:
      case tRSQUARE:
      case tCOMMA:
      case tEQ:
         consume(tok);
         tb_append(m->text, state.last_lval.ch);
         break;
      case tCONTINUATION:
         consume(tok);
         consume(tNEWLINE);
         tb_append(m->text, '\n');
         tb_append(output, '\n');
         break;
      case tCOMMENT:
         consume(tok);
         if (in_block_comment || mode == PP_C_COMMENT) {
            tb_catn(m->text, state.last_lval.span.ptr,
                    state.last_lval.span.len);
            in_block_comment = mode == PP_C_COMMENT;
         }
         else if (state.last_lval.span.len > 0
                  && state.last_lval.span.ptr[state.last_lval.span.len - 1]
                  == '\\') {
            // The comment is removed but the line continuation still counts
            consume(tNEWLINE);
            tb_append(m->text, '\n');
            tb_append(output, '\n');
         }
         break;
      case tNEWLINE:
         assert(in_block_comment);
         consume(tok);
         tb_append(m->text, '\n');
         tb_append(output, '\n');
         break;
      default:
         one_of(tTEXT, tWHITESPACE, tMACROUSAGE);
         break;
      }
   }

   // The last line of a file need not end with a newline
   if (peek() == tNEWLINE)
      consume(tNEWLINE);

   tb_append(output, '\n');
}

static void p_inactive_text_macro_definition(void)
{
   consume(tDEFINE);

   for (;;) {
      const token_t tok = peek();
      switch (tok) {
      case tEOF:
         return;
      case tCONTINUATION:
         consume(tok);
         consume(tNEWLINE);
         tb_append(output, '\n');
         break;
      case tNEWLINE:
         consume(tok);
         tb_append(output, '\n');
         if (mode != PP_C_COMMENT)
            return;
         break;
      default:
         consume(tok);
         break;
      }
   }
}

static void p_inactive_include_directive(void)
{
   consume(tINCLUDE);

   while (not_at_token(tEOF, tNEWLINE))
      consume(peek());

   if (optional(tNEWLINE))
      tb_append(output, '\n');
}

static void p_expression(text_buf_t *tb)
{
   BEGIN("expression");

   // 1800-2023 section 22.5.1: Actual arguments and defaults shall not
   // contain comma or right parenthesis characters outside matched
   // pairs of left and right parentheses (), square brackets [], braces
   // {}, double quotes " ", triple quotes """ """, or an escaped
   // identifier.

   switch (one_of(tTEXT, tLPAREN, tLBRACE, tLSQUARE, tWHITESPACE, tID,
                  tSTRING, tMACROUSAGE, tCOMMA, tEQ, tMACROQUOTE,
                  tMACROESCQUOTE, tMACROJOIN, tNEWLINE, tCOMMENT,
                  tCONTINUATION)) {
   case tNEWLINE:
      // Arguments may be split over several lines
      tb_append(tb, string_cont == STRING_CONT_NEXT ? '\n' : ' ');
      tb_append(output, '\n');
      break;
   case tCOMMENT:
   case tCONTINUATION:
      break;
   case tID:
      {
         // May be an argument of the macro containing this usage
         scan_buf_t span = state.last_lval.span;
         const char *rep = NULL;
         if (caller_args != NULL)
            rep = hash_get(caller_args, ident_new_n(span.ptr, span.len));

         if (rep != NULL)
            tb_cat(tb, rep);
         else
            tb_catn(tb, span.ptr, span.len);
      }
      break;
   case tTEXT:
   case tWHITESPACE:
   case tSTRING:
   case tMACROUSAGE:
   case tMACROQUOTE:
   case tMACROESCQUOTE:
   case tMACROJOIN:
      tb_catn(tb, state.last_lval.span.ptr, state.last_lval.span.len);
      break;
   case tCOMMA:
      tb_append(tb, ',');
      break;
   case tEQ:
      tb_append(tb, '=');
      break;
   case tLPAREN:
      tb_append(tb, '(');
      while (not_at_token(tRPAREN))
         p_expression(tb);
      consume(tRPAREN);
      tb_append(tb, ')');
      break;
   case tLBRACE:
      tb_append(tb, '{');
      while (not_at_token(tRBRACE))
         p_expression(tb);
      consume(tRBRACE);
      tb_append(tb, '}');
      break;
   case tLSQUARE:
      tb_append(tb, '[');
      while (not_at_token(tRSQUARE))
         p_expression(tb);
      consume(tRSQUARE);
      tb_append(tb, ']');
      break;
   }

   if (optional(tWHITESPACE))
      tb_catn(tb, state.last_lval.span.ptr, state.last_lval.span.len);
}

static void p_actual_argument(macro_t *m, int pos)
{
   // expression

   BEGIN("actual argument");

   skip_formal_space();

   LOCAL_TEXT_BUF tb = tb_new();

   while (not_at_token(tCOMMA, tRPAREN))
      p_expression(tb);

   trim_macro_arg(tb);

   if (pos >= m->args.count)
      return;

   char *buf;
   if (tb_len(tb) == 0 && m->args.items[pos].def != NULL)
      buf = xstrdup(m->args.items[pos].def);
   else
      buf = tb_claim(tb);

   hash_put(macro_args, m->args.items[pos].name, buf);
}

static void p_list_of_actual_arguments(macro_t *m)
{
   // actual_argument { , actual_argument }

   BEGIN("list of actual arguments");

   int pos = 0;
   do {
      p_actual_argument(m, pos++);
   } while (optional(tCOMMA));

   if (pos < m->args.count && !m->error) {
      for (int i = pos; i < m->args.count; i++) {
         if (m->args.items[i].def != NULL) {
            char *copy = xstrdup(m->args.items[i].def);
            hash_put(macro_args, m->args.items[i].name, copy);
         }
         else {
            error_at(&state.last_loc, "macro %pQ is missing argument %pQ "
                     "with no default value", m->name, m->args.items[i].name);
            m->error = true;
            break;
         }
      }
   }
   else if (pos != m->args.count && !m->error) {
      bool has_def = false;
      for (int i = pos; i < m->args.count; i++)
         has_def |= (m->args.items[i].def != NULL);

      error_at(&state.last_loc, "macro %pQ requires %s %d arguments, "
               "%d were given", m->name, has_def ? "at most" : "exactly",
               m->args.count, pos);
      m->error = true;
   }
}

static void p_text_macro_usage(void)
{
   // `text_macro_identifier [ ( list_of_actual_arguments ) ]

   BEGIN("text macro usage");

   consume(tMACROUSAGE);

   scan_buf_t span = state.last_lval.span;

   if (span.len == 9 && strncmp(span.ptr, "`__LINE__", span.len) == 0) {
      // Line of the outermost macro if this is in a macro or its arguments
      const loc_t *lloc = macro_locs.count > 0 ? &(macro_locs.items[0]) : &yylloc;
      int line = lloc->first_line;
      if (include_depth >= 0 && include_depth <= MAX_INCLUDE_DEPTH
          && line_overrides[include_depth].active)
         line += line_overrides[include_depth].line_delta;
      tb_printf(output, "%d", line);
      return;
   }

   if (span.len == 9 && strncmp(span.ptr, "`__FILE__", span.len) == 0) {
      const loc_t *floc = macro_locs.count > 0 ? &(macro_locs.items[0]) : &yylloc;
      const char *fname = (include_depth >= 0
                           && include_depth <= MAX_INCLUDE_DEPTH
                           && line_overrides[include_depth].active)
         ? line_overrides[include_depth].file : loc_file_str(floc);
      // IEEE 1800-2017 section 22.13: the expansion is a string literal,
      // so escape the characters a string literal would interpret
      tb_append(output, '"');
      for (const char *p = fname; *p; p++) {
         if (*p == '\\' || *p == '"')
            tb_append(output, '\\');
         tb_append(output, *p);
      }
      tb_append(output, '"');
      return;
   }

   ident_t name = ident_new_n(span.ptr + 1, span.len - 1);

   // The name of the macro may be pasted together from arguments
   for (;;) {
      scan_buf_t look = get_input_buffer();
      if (look.cap < 2 || look.ptr[0] != '`' || look.ptr[1] != '`')
         break;

      // Only an identifier can be part of the name
      char third;
      scan_buf_t after = look;
      scan_advance(&after);
      scan_advance(&after);
      if (!scan_peek(after, &third)
          || !(isalnum_iso88591(third) || third == '_'))
         break;

      consume(tMACROJOIN);

      const token_t next = peek();
      if (next != tID && next != tTEXT)
         break;

      consume(next);

      scan_buf_t part = state.last_lval.span;
      const char *rep = NULL;
      if (next == tID && macro_args != NULL)
         rep = hash_get(macro_args, ident_new_n(part.ptr, part.len));

      if (rep != NULL) {
         // Space next to the argument is not part of the name
         size_t len = strlen(rep);
         while (len > 0 && isspace_iso88591(rep[len - 1]))
            len--;

         name = ident_prefix(name, ident_new_n(rep, len), '\0');
      }
      else
         name = ident_prefix(name, ident_new_n(part.ptr, part.len), '\0');
   }

   macro_t *m = hash_get(macros, name);
   if (m == NULL) {
      warn_at(&yylloc, "macro %pQ undefined", name);

      // Prevent further warnings for this macro name
      macro_t *dummy = xcalloc(sizeof(macro_t));
      dummy->name = name;
      dummy->loc  = LOC_INVALID;
      dummy->text = tb_new();
      dummy->error = true;

      hash_put(macros, name, (m = dummy));
   }

   if (macro_locs.count >= MAX_MACRO_DEPTH) {
      const loc_t *eloc = &state.last_loc;
      if (loc_invalid_p(eloc) && macro_locs.count > 0)
         eloc = &ATOP(macro_locs);

      error_at(eloc, "macro %pQ is nested too deeply: it may expand "
               "itself recursively", name);
      return;
   }

   hash_t *old_args = macro_args;

   if (!m->has_args)
      macro_args = NULL;
   else {
      // Do not use optional() here as we must not consume any more of
      // the input buffer until after the macro is expanded if there are
      // no arguments
      scan_buf_t buf = get_input_buffer();

      bool has_args = false;
      char peek;
      while (scan_peek(buf, &peek)) {
         if (peek == ' ' || peek == '\t')
            scan_advance(&buf);   // Skip over whitespace
         else if (peek == '(') {
            has_args = true;
            break;
         }
         else
            break;
      }

      if (has_args) {
         optional(tWHITESPACE);
         consume(tLPAREN);
         macro_args = hash_new(16);
         caller_args = old_args;
         p_list_of_actual_arguments(m);
         caller_args = NULL;
         consume(tRPAREN);
      }
      else {
         error_at(&state.last_loc, "macro %pQ requires arguments", m->name);
         m->error = true;
         macro_args = NULL;
      }
   }

   // Only emit location tracking when the macro starts and ends at token
   // boundaries.  If the last character output was not whitespace or a
   // newline, or if the macro is immediately followed by token pasting
   // (``) or an identifier character, inserting directives would split
   // the token (e.g. 32'd`MACRO or `PREFIX``_``NAME).
   const size_t outlen = tb_len(output);
   const char last = outlen > 0 ? tb_get(output)[outlen - 1] : '\0';
   const bool at_start_boundary = last == '\0' || last == ' '
      || last == '\t' || last == '\n';
   scan_buf_t after = get_input_buffer();
   char nextch = '\0';
   const bool at_end_join = scan_peek(after, &nextch)
      && (isalnum_iso88591(nextch) || nextch == '_' || nextch == '$'
          || (nextch == '`' && after.cap >= 2 && after.ptr[1] == '`'));
   loc_t loc = state.last_loc;
   if (loc_invalid_p(&loc) && macro_locs.count > 0)
      loc = ATOP(macro_locs);

   const bool emit_loc = emit_locs && at_start_boundary && !at_end_join
      && !in_macro_quote && !loc_invalid_p(&loc);

   if (emit_loc)
      tb_printf(output, "\n`__nvc_push \"`%pi\",%d:%d,%d\n", name,
                loc.first_line, loc.first_column, loc.column_delta);

   APUSH(macro_locs, loc);
   push_buffer(tb_get(m->text), tb_len(m->text), FILE_INVALID);
   m->expanding++;

   while (not_at_token(tEOF))
      p_block_of_text();

   consume(tEOF);

   if (macro_args != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(macro_args, &it, &key, &value); )
         free(value);
      hash_free(macro_args);
   }

   macro_args = old_args;

   pop_buffer();
   APOP(macro_locs);

   if (--m->expanding == 0 && m->retired)
      free_macro(m);

   if (emit_loc)
      tb_printf(output, "\n`__nvc_pop\n");
}

static bool p_ifdef_condition(void)
{
   // text_macro_identifier | ( ifdef_macro_expression )

   BEGIN("ifdef condition");

   optional(tWHITESPACE);

   bool cond = true;
   switch (peek()) {
   case tID:
      {
         ident_t id = p_macro_identifier();
         cond = hash_get(macros, id) != NULL;
      }
      break;
   case tLPAREN:
      consume(tLPAREN);
      fatal_at(&state.last_loc, "sorry, macro expressions are not yet "
               "supported");
   default:
      one_of(tID, tLPAREN);
   }

   return cond;
}

static void p_conditional_compilation_directive(void)
{
   // ifdef_or_ifndef ifdef_condition block_of_text
   //   { `elsif ifdef_condition block_of_text }
   //   [ `else block_of_text ]
   //   `endif

   BEGIN("conditional compilation directive");

   const token_t tok = one_of(tIFDEF, tIFNDEF);

   bool matched = false;

   {
      const bool cond = p_ifdef_condition() ^ (tok == tIFNDEF);

      ifdef_stack_t ifdef = {
         .next = ifdefs,
         .loc  = state.last_loc,
         .cond = cond && (ifdefs ? ifdefs->cond : true),
      };
      ifdefs = &ifdef;

      while (not_at_token(tCONDELSIF, tCONDELSE, tENDIF))
         p_block_of_text();

      matched |= cond;

      ifdefs = ifdef.next;
   }

   while (optional(tCONDELSIF)) {
      const bool cond = p_ifdef_condition() && !matched;

      ifdef_stack_t ifdef = {
         .next = ifdefs,
         .loc  = state.last_loc,
         .cond = cond && (ifdefs ? ifdefs->cond : true),
      };
      ifdefs = &ifdef;

      while (not_at_token(tCONDELSIF, tCONDELSE, tENDIF))
         p_block_of_text();

      matched |= ifdef.cond;

      ifdefs = ifdef.next;
   }

   if (optional(tCONDELSE)) {
      ifdef_stack_t ifdef = {
         .next = ifdefs,
         .loc  = state.last_loc,
         .cond = !matched && (ifdefs ? ifdefs->cond : true),
      };
      ifdefs = &ifdef;

      while (not_at_token(tENDIF))
         p_block_of_text();

      ifdefs = ifdef.next;
   }

   consume(tENDIF);
}

static void p_include_compiler_directive(void)
{
   // `include " filename " | `include < filename >

   BEGIN("include compiler directive");

   consume(tINCLUDE);

   optional(tWHITESPACE);

   char *file_name = NULL;
   loc_t loc;
   switch (peek()) {
   case tSTRING:
      consume(tSTRING);
      loc = state.last_loc;
      file_name = xstrndup(state.last_lval.span.ptr + 1,
                           state.last_lval.span.len - 2);
      break;
   case tERROR:
      // Already printed an error
      drop_token(&state);
      return;
   case tID:
   case tMACROUSAGE:
      {
         // The name of the file is the result of expanding a macro or
         // an argument of the macro containing this directive
         loc = *(peek() == tID ? &yylloc : &state.last_loc);

         text_buf_t *saved = output;
         const bool saved_emit = emit_locs;
         output = tb_new();
         emit_locs = false;
         p_block_of_text();
         text_buf_t *expanded = output;
         output = saved;
         emit_locs = saved_emit;

         const char *text = tb_get(expanded);
         size_t len = tb_len(expanded);
         while (len > 0 && isspace_iso88591(text[0])) {
            text++;
            len--;
         }
         while (len > 0 && isspace_iso88591(text[len - 1]))
            len--;

         if (len < 2 || text[0] != '"' || text[len - 1] != '"') {
            parse_error(&loc, "expected a string for the file name of "
                        "`include");
            tb_free(expanded);
            return;
         }

         file_name = xstrndup(text + 1, len - 2);
         tb_free(expanded);
      }
      break;
   case tMACROQUOTE:
      {
         // Macro-stringified filename: `"..."` inside a macro body
         consume(tMACROQUOTE);
         loc = state.last_loc;

         text_buf_t *saved = output;
         const bool saved_emit = emit_locs;
         const bool saved_mq = in_macro_quote;
         output = tb_new();
         emit_locs = false;
         in_macro_quote = true;
         while (not_at_token(tMACROQUOTE, tNEWLINE, tEOF))
            p_block_of_text();
         if (optional(tMACROQUOTE))
            file_name = xstrdup(tb_get(output));
         else
            parse_error(&loc, "unterminated `\" string in `include");
         tb_free(output);
         output = saved;
         emit_locs = saved_emit;
         in_macro_quote = saved_mq;
         if (file_name == NULL)
            return;
      }
      break;
   default:
      expect(tSTRING);
      return;
   }

   bool saw_newline = false;
   while (!saw_newline && not_at_token(tEOF)) {
      const token_t tok = peek();
      consume(tok);

      switch (tok) {
      case tNEWLINE:
         saw_newline = true;
         break;
      case tCOMMENT:
      case tWHITESPACE:
         break;
      case tTEXT:
         {
            // A semicolon after the file name is ignored
            const char *ptr = state.last_lval.span.ptr;
            for (size_t i = 0; i < state.last_lval.span.len; i++) {
               if (ptr[i] == ';' || isspace_iso88591(ptr[i]))
                  continue;

               parse_error(&state.last_loc, "only white space or a comment "
                           "may appear on the same line as an `include "
                           "directive");
               drop_tokens_until(&state, tNEWLINE);
               saw_newline = true;
               break;
            }
         }
         break;
      default:
         parse_error(&state.last_loc, "only white space or a comment "
                     "may appear on the same line as an `include directive");
         drop_tokens_until(&state, tNEWLINE);
         saw_newline = true;
         break;
      }
   }

   if (ifdefs != NULL && !ifdefs->cond) {
      free(file_name);
      return;
   }

   if (include_depth >= MAX_INCLUDE_DEPTH) {
      error_at(&loc, "`include nested too deeply: file %s may include "
               "itself", file_name);
      free(file_name);
      return;
   }

   if (emit_locs)
      tb_printf(output, "\n`__nvc_push \"%s\",%d:%d,%d\n", file_name,
                loc.first_line, loc.first_column, loc.column_delta);

   // The directive may end the text of a macro so the lookahead is at the
   // end of the buffer it came from: it is read again after the file
   if (state.tokenq_head != state.tokenq_tail
       && state.tokenq[state.tokenq_tail].token == tEOF)
      drop_token(&state);

   push_file(file_name, &loc);

   free(file_name);

   include_depth++;
   clear_line_override(include_depth);

   while (not_at_token(tEOF))
      p_block_of_text();

   consume(tEOF);

   clear_line_override(include_depth);
   include_depth--;

   pop_buffer();

   if (emit_locs)
      tb_printf(output, "\n`__nvc_pop\n");
}

static void p_undef_compiler_directive(void)
{
   // `undef text_macro_identifier

   BEGIN("undef compiler directive");

   consume(tUNDEF);

   optional(tWHITESPACE);

   ident_t id = p_macro_identifier();

   macro_t *old = hash_get(macros, id);
   if (old != NULL) {
      hash_delete(macros, id);
      retire_macro(old);
   }
}

static void p_block_of_text(void)
{
   BEGIN("block of text");

   const token_t tok = peek();
   switch (tok) {
   case tDEFINE:
      if (ifdefs == NULL || ifdefs->cond)
         p_text_macro_definition();
      else
         p_inactive_text_macro_definition();
      break;
   case tMACROUSAGE:
      if (ifdefs == NULL || ifdefs->cond)
         p_text_macro_usage();
      else
         consume(tMACROUSAGE);
      break;
   case tIFDEF:
   case tIFNDEF:
      p_conditional_compilation_directive();
      break;
   case tINCLUDE:
      if (ifdefs == NULL || ifdefs->cond)
         p_include_compiler_directive();
      else
         p_inactive_include_directive();
      break;
   case tUNDEF:
      if (ifdefs == NULL || ifdefs->cond)
         p_undef_compiler_directive();
      else
         consume(tUNDEF);
      break;
   case tUNDEFALL:
      consume(tUNDEFALL);
      if (ifdefs == NULL || ifdefs->cond)
         undefall_macro();
      break;
   case tID:
      if (macro_args != NULL && (ifdefs == NULL || ifdefs->cond)) {
         ident_t name = p_identifier();
         const char *rep = hash_get(macro_args, name);
         if (rep != NULL && strchr(rep, '`') != NULL) {
            // Macros in the argument expand here and any arguments of the
            // calling macro were already replaced
            hash_t *saved_args = macro_args;
            const bool saved_emit = emit_locs;
            macro_args = NULL;
            scan_buf_t look = get_input_buffer();
            if (look.cap >= 2 && look.ptr[0] == '`' && look.ptr[1] == '`')
               emit_locs = false;

            push_buffer(rep, strlen(rep), FILE_INVALID);

            while (not_at_token(tEOF))
               p_block_of_text();

            consume(tEOF);
            pop_buffer();

            emit_locs = saved_emit;
            macro_args = saved_args;
         }
         else if (rep != NULL)
            tb_cat(output, rep);
         else
            tb_catn(output, state.last_lval.span.ptr, state.last_lval.span.len);
         break;
      }
      // Fall-through
   case tTEXT:
   case tWHITESPACE:
   case tCOMMENT:
   case tSTRING:
      consume(tok);
      if (tok == tTEXT && (is_ignored_directive(state.last_lval.span))) {
         // The rest of the line holds arguments which may be an IEEE 1735
         // protected envelope or an ignored directive
         const bool is_pragma = state.last_lval.span.len == 7;
         const bool is_protect = state.last_lval.span.len == 8;
         const char *dir_name = is_pragma ? "`pragma"
            : (is_protect ? "`protect" : "`line");
         const loc_t loc = state.last_loc;
         LOCAL_TEXT_BUF args = tb_new();
         for (token_t next = peek(); next != tNEWLINE && next != tEOF;
              next = peek()) {
            consume(next);
            if (is_pragma || is_protect || next != tCOMMENT)
               append_token_raw(args, next);
         }

         if ((is_pragma || is_protect)
             && line_is_protect_kw(dir_name, tb_get(args), "begin_protected"))
            p_protect_envelope(dir_name, tb_get(args), &loc);
         else if (ifdefs == NULL || ifdefs->cond) {
            check_ignored_directive(dir_name, tb_get(args), &loc);
            if (!is_pragma && !is_protect)
               parse_line_directive(tb_get(args), &loc);
         }
      }
      else if (ifdefs == NULL || ifdefs->cond)
         tb_catn(output, state.last_lval.span.ptr, state.last_lval.span.len);
      break;
   case tNEWLINE:
      consume(tNEWLINE);
      tb_append(output, '\n');
      break;
   case tCONTINUATION:
      consume(tCONTINUATION);
      consume(tNEWLINE);
      if (ifdefs == NULL || ifdefs->cond)
         tb_cat(output, "\\\n");
      else
         tb_append(output, '\n');
      break;
   case tLPAREN:
   case tRPAREN:
   case tLBRACE:
   case tRBRACE:
   case tLSQUARE:
   case tRSQUARE:
   case tCOMMA:
   case tEQ:
      consume(tok);
      if (ifdefs == NULL || ifdefs->cond)
         tb_append(output, state.last_lval.ch);
      break;
   case tMACROQUOTE:
      consume(tMACROQUOTE);
      if (ifdefs == NULL || ifdefs->cond) {
         tb_append(output, '"');
         in_macro_quote = !in_macro_quote;
      }
      break;
   case tMACROESCQUOTE:
      consume(tMACROESCQUOTE);
      if (ifdefs == NULL || ifdefs->cond)
         tb_cat(output, "\\\"");
      break;
   case tMACROJOIN:
      consume(tMACROJOIN);
      break;
   default:
      one_of(tDEFINE, tMACROUSAGE, tIFDEF, tIFNDEF, tINCLUDE, tTEXT,
             tWHITESPACE);
      break;
   }
}

static void p_source_text(void)
{
   BEGIN("source text");

   while (not_at_token(tEOF))
      p_block_of_text();
}

void vlog_preprocess_reset(void)
{
   // Forget macros defined by earlier files: the next file sees only the
   // command line definitions
   if (macros != NULL)
      free_macros();
}

void vlog_preprocess(text_buf_t *tb, bool precise)
{
   // Macros defined in one file are visible in the files which follow
   if (macros == NULL) {
      macros = hash_new(64);
      pp_defines_iter(vlog_define_cb, NULL);
   }

   assert(output == NULL);
   output = tb;

   assert(ifdefs == NULL);
   assert(macro_args == NULL);
   assert(macro_locs.count == 0);

   clear_line_override(0);
   emit_locs = precise;
   in_macro_quote = false;
   mode = PP_INITIAL;

   state.n_correct = RECOVER_THRESH;
   state.tokenq_head = state.tokenq_tail = 0;
   state.lex_fn = vlogpp_lex;

   p_source_text();

   clear_line_override(0);
   assert(ifdefs == NULL);
   assert(macro_args == NULL);
   assert(macro_locs.count == 0);
   output = NULL;
}
