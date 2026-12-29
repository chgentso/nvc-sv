//
//  Copyright (C) 2014-2026  Nick Gasson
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
#include "common.h"
#include "diag.h"
#include "hash.h"
#include "lint.h"
#include "lib.h"
#include "names.h"
#include "object.h"
#include "option.h"
#include "parse.h"
#include "phase.h"
#include "printf.h"
#include "psl/psl-node.h"
#include "psl/psl-phase.h"
#include "scan.h"
#include "thread.h"
#include "tree.h"
#include "type.h"
#include "vhdl/vhdl-phase.h"
#include "vhdl/vhdl-util.h"
#include "vlog/vlog-node.h"

#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#include <limits.h>
#include <float.h>
#include <inttypes.h>

typedef A(tree_t) tree_list_t;
typedef A(type_t) type_list_t;

typedef struct _ident_list ident_list_t;

struct _ident_list {
   ident_list_t *next;
   ident_t       ident;
   loc_t         loc;
};

#define LOCAL_IDENT_LIST \
   __attribute__((cleanup(_ident_list_cleanup))) ident_list_t *

static parse_state_t  state;
static nametab_t     *nametab = NULL;
static bool           bootstrapping = false;
static bool           psl_seen_syntax = false;
static tree_list_t    pragmas = AINIT;

typedef A(ident_t) ident_array_t;

typedef struct _vunit_frame vunit_frame_t;

struct _vunit_frame {
   vunit_frame_t *parent;
   tree_t         unit;
   ident_t        name;
   verif_unit_t   kind;
   bool           seen_item;
   tree_list_t   *inherited;
   ident_array_t *labels;
};

static vunit_frame_t *vunit_frame = NULL;
static ident_t        config_name = NULL;
static ident_array_t  config_vunits = AINIT;

extern loc_t yylloc;

#define STD(x, y) (standard() >= (STD_##x) ? y : -1)

typedef void (*add_func_t)(tree_t, tree_t);

#define BEGIN_WITH_HEAD(s, t)                           \
   EXTEND(s);                                           \
   state.start_loc = (t) ? *tree_loc(t) : LOC_INVALID;  \

#define BEGIN(s) BEGIN_WITH_HEAD(s, NULL)

static tree_t p_expression(void);
static tree_t p_expression_with_head(tree_t head);
static tree_t p_conditional_expression(tree_t head);
static tree_t p_sequential_statement(void);
static tree_t p_concurrent_statement(void);
static tree_t p_package_declaration(tree_t unit);
static tree_t p_package_body(tree_t unit);
static tree_t p_package_instantiation_declaration(tree_t unit);
static tree_t p_subprogram_declaration(tree_t spec);
static tree_t p_subprogram_body(tree_t spec);
static tree_t p_subprogram_specification(void);
static tree_t p_name(name_mask_t stop_mask);
static tree_t p_block_configuration(tree_t of);
static tree_t p_protected_type_body(ident_t id);
static type_t p_signature(void);
static type_t p_type_mark(tree_t head);
static tree_t p_function_call(ident_t id, tree_t prefix);
static tree_t p_resolution_indication(void);
static void p_conditional_waveforms(tree_t stmt, tree_t target, tree_t s0);
static hset_t *onebit_generics = NULL;   // Generics from one bit parameters
static void p_generic_map_aspect(tree_t inst, tree_t unit);
static ident_t p_designator(void);
static void p_interface_list(tree_t parent, tree_kind_t kind, bool ordered);
static void p_trailing_label(ident_t label);
static tree_t p_condition(void);
static type_t p_subtype_indication(void);
static tree_t p_record_constraint(type_t base);
static tree_t p_conditional_tail(tree_t expr0);
static tree_t p_qualified_expression(tree_t prefix);
static tree_t p_concurrent_procedure_call_statement(ident_t label, tree_t name);
static tree_t p_subprogram_instantiation_declaration(void);
static tree_t p_record_element_constraint(type_t base);
static void p_selected_waveforms(tree_t stmt, tree_t target, tree_t reject);
static type_t p_index_subtype_definition(tree_t head);
static type_t p_anonymous_type_indication(void);
static void p_alias_declaration(tree_t parent);
static void p_variable_declaration(tree_t parent);
static void p_array_constraint(type_t type, type_t base);
static void p_psl_declaration(tree_t parent);
static tree_t p_psl_or_concurrent_assert(ident_t label);
static void p_concurrent_statement_or_psl(tree_t parent);
static psl_node_t p_psl_sequence(void);
static psl_node_t p_psl_property(void);
static psl_node_t p_psl_fl_property(void);
static psl_node_t p_psl_fl_property_prec(int min_prec);
static psl_node_t psl_as_boolean(psl_node_t p);
static psl_node_t p_psl_sere(void);
static tree_t p_psl_directive(ident_t label);
static psl_node_t p_psl_repeated_sere(psl_node_t head);
static psl_node_t p_psl_braced_sere(void);
static psl_node_t p_hdl_expression(tree_t head, psl_type_t type);
static psl_node_t p_psl_builtin_function_call(void);
static psl_node_t p_psl_union(tree_t head);
static void p_vunit_item(tree_t unit);
static tree_t find_vunit(ident_t name, const loc_t *loc);
static void bind_vunits(tree_t bcfg, const tree_list_t *list);
static void p_verification_unit_binding_indication(tree_list_t *list);

static type_t get_element_subtype(tree_t expr);

////////////////////////////////////////////////////////////////////////////////
// Shared parser functions

token_t parse_peek_nth(parse_state_t *state, int n)
{
   while (((state->tokenq_head - state->tokenq_tail) & (TOKENQ_SIZE - 1)) < n) {
      const token_t token = (*state->lex_fn)();

      int next = (state->tokenq_head + 1) & (TOKENQ_SIZE - 1);
      assert(next != state->tokenq_tail);

      extern yylval_t yylval;
      state->tokenq[state->tokenq_head] = (tokenq_t){ token, yylval, yylloc };
      state->tokenq_head = next;
   }

   const int pos = (state->tokenq_tail + n - 1) & (TOKENQ_SIZE - 1);
   return state->tokenq[pos].token;
}

void drop_token(parse_state_t *state)
{
   assert(state->tokenq_head != state->tokenq_tail);

   if (state->start_loc.first_line == LINE_INVALID)
      state->start_loc = state->tokenq[state->tokenq_tail].loc;

   state->last_lval = state->tokenq[state->tokenq_tail].lval;
   state->last_loc  = state->tokenq[state->tokenq_tail].loc;

   state->tokenq_tail = (state->tokenq_tail + 1) & (TOKENQ_SIZE - 1);

   state->nopt_hist = 0;
}

static bool recovery_mode = false;

void parse_set_recovery(bool on)
{
   recovery_mode = on;
}

static bool recovery_degraded = false;

static int rank_of_head(parse_state_t *state)
{
   // The rank of the next token, looking at what follows it if the language
   // needs that to tell
   const token_t head = parse_peek_nth(state, 1);

   if (state->rank_at_fn != NULL)
      return (*state->rank_at_fn)(state);

   return (*state->rank_fn)(head);
}

bool parse_recovery(void)
{
#ifdef DEBUG
   // Test-only switch to force recovery without --lint
   static int forced = -1;
   if (forced < 0)
      forced = getenv("NVC_FORCE_RECOVERY") != NULL;
   if (forced)
      return true;
#endif
   return recovery_mode && !recovery_degraded;
}

void drop_tokens_until(parse_state_t *state, token_t tok)
{
   token_t next = tEOF;
   do {
      free_token(tok, &state->last_lval);
      next = parse_peek_nth(state, 1);
      drop_token(state);
   } while (tok != next && next != tEOF);

#if TRACE_RECOVERY
   if (parse_peek_nth(state, 1) != tEOF)
      fmt_loc(stdout, &(state->tokenq[state->tokenq_tail].loc));
#endif
}

void parse_vexpect(parse_state_t *state, va_list ap)
{
   if (state->n_correct >= RECOVER_THRESH && !state->mute) {
      tokenq_t tail = state->tokenq[state->tokenq_tail];
      diag_t *d = diag_new(DIAG_ERROR, &(tail.loc));
      diag_scan_visible(d);
      diag_printf(d, "unexpected $yellow$%s$$ while parsing %s, expecting ",
                  token_str(tail.token), state->hint_str);

      bool first = true;
      for (int i = 0; i < state->nopt_hist; i++) {
         diag_printf(d, "%s$yellow$%s$$", i == 0 ? "one of " : ", ",
                     token_str(state->opt_hist[i]));
         first = false;
      }

      int tok = va_arg(ap, int);
      while (tok != -1) {
         const int tmp = tok;
         tok = va_arg(ap, int);

         if (first && (tok != -1))
            diag_printf(d, "one of ");
         else if (!first)
            diag_printf(d, (tok == -1) ? " or " : ", ");

         diag_printf(d, "$yellow$%s$$", token_str(tmp));

         first = false;
      }

      diag_hint(d, &(state->tokenq[state->tokenq_tail].loc),
                "this token was unexpected");

      if (source_kind() == SOURCE_VERILOG) {
         switch (tail.token) {
         case tCONFIG:
         case tENDCONFIG:
         case tDESIGN:
         case tCELL:
         case tINSTANCE:
         case tLIBLIST:
         case tUSE:
         case tLIBRARY:
         case tINCDIR:
         case tINCLUDEWORD:
            diag_hint(d, NULL, "'%s' is a reserved keyword of configuration "
                      "declarations so cannot be used as an identifier: use "
                      "$bold$--keywords=1364-2001-noconfig$$ or an escaped "
                      "identifier", token_str(tail.token));
            break;
         default:
            break;
         }
      }

      diag_emit(d);
   }

   if (recovery_mode && state->rank_fn != NULL) {
      // The unit is getting big: stop trying to read on from errors in it so
      // that it cannot run out of memory where parsing would have stopped
      const bool full = object_global_arena_used_pct() >= RECOVERY_ARENA_PCT;
      if (full && !recovery_degraded) {
         diag_t *d = diag_new(DIAG_NOTE, NULL);
         diag_printf(d, "error recovery stopped for the rest of this unit "
                     "because it is large");
         diag_emit(d);
      }
      recovery_degraded = full;
   }

   bool keep = false;
   if (state->rank_fn != NULL && parse_recovery()) {
      // Rule K: a token that ends or starts a construct is not dropped
      // so that the construct it belongs to can use it
      if (state->n_correct > 0)
         state->stall = 0;

      const token_t token = state->tokenq[state->tokenq_tail].token;
      int rank = rank_of_head(state);
      if (rank > 0 && state->stray_fn != NULL
          && (*state->stray_fn)(token, state->hint_str))
         rank = 0;   // Cannot be what ends this construct

      const int limit = rank >= 2 ? 32 : (rank == 1 ? 4 : (rank < 0 ? 1 : 0));
      keep = state->stall < limit;
   }

   state->n_correct = 0;

   if (keep) {
      state->stall++;

      // Nothing has been consumed in this rule: the token that was not
      // dropped still gives it a location
      if (state->start_loc.first_line == LINE_INVALID) {
         state->start_loc = state->tokenq[state->tokenq_tail].loc;
         state->last_loc  = state->start_loc;
      }
   }
   else {
      drop_token(state);
      state->stall = 0;
   }

   if (state->error_fn != NULL)
      (*state->error_fn)();
}

void parse_expect(parse_state_t *state, ...)
{
   va_list ap;
   va_start(ap, state);
   parse_vexpect(state, ap);
   va_end(ap);
}

bool parse_consume(parse_state_t *state, token_t tok)
{
   if (state->end_missing > 0 && parse_recovery()) {
      // The end that this belongs to was not there: neither is the rest of
      // what goes with it
      if (tok == tSEMI)
         state->end_missing = 0;
      else
         state->end_missing--;
      return true;
   }

   const token_t got = parse_peek_nth(state, 1);
   if (tok != got) {
      const int tail = state->tokenq_tail;
      parse_expect(state, tok, -1);

      if (tok == tEND && state->end_clause && parse_recovery()
          && state->tokenq_tail == tail)
         state->end_missing = 6;

      // A single token that is not wanted, followed by what was expected
      if (state->rank_fn != NULL && parse_recovery()) {
         if (state->tokenq_tail != tail) {
            // The token was dropped
            if (parse_peek_nth(state, 1) != tok)
               return false;
         }
         else if ((*state->rank_fn)(got) > 0 || parse_peek_nth(state, 2) != tok)
            return false;
         else {
            // Kept in case something else can use it: it cannot
            drop_token(state);
            state->stall = 0;
         }

         state->n_correct++;
         drop_token(state);
         return true;
      }

      return false;
   }
   else {
      state->n_correct++;
      drop_token(state);
      return true;
   }
}

bool parse_optional(parse_state_t *state, token_t tok)
{
   if (state->end_missing > 0 && parse_recovery())
      return false;

   if (parse_peek_nth(state, 1) == tok) {
      state->n_correct++;
      drop_token(state);
      return true;
   }
   else {
      if (state->nopt_hist < ARRAY_LEN(state->opt_hist))
         state->opt_hist[state->nopt_hist++] = tok;
      return false;
   }
}

void parse_sync(parse_state_t *state, int level)
{
   // Rule S: skip to the end of the broken construct.  Stops after a
   // semicolon outside brackets or before a token of this level or an
   // enclosing one.
   if (state->rank_fn == NULL || !parse_recovery()) {
      drop_tokens_until(state, tSEMI);
      return;
   }

   int depth = 0;
   bool dropped = false;
   loc_t first = LOC_INVALID, last = LOC_INVALID;

   if (level >= 3 && rank_of_head(state) == 2) {
      // Something that closes a statement, with nothing left to close: it
      // is the only thing wrong here
      lint_note_damage(&state->tokenq[state->tokenq_tail].loc,
                       &state->tokenq[state->tokenq_tail].loc);
      drop_token(state);
      state->stall = 0;
      state->mute = true;
      return;
   }

   for (;;) {
      const token_t next = parse_peek_nth(state, 1);
      if (next == tEOF)
         break;
      else if (depth <= 0 && rank_of_head(state) >= level)
         break;
      else if (rank_of_head(state) >= 4)
         break;   // Never skip a design unit

      if (state->group_fn != NULL)
         depth += (*state->group_fn)(next);

      if (!dropped) {
         first = state->tokenq[state->tokenq_tail].loc;
         dropped = true;
      }
      last = state->tokenq[state->tokenq_tail].loc;

      drop_token(state);
      state->stall = 0;

      if (next == tSEMI && depth <= 0)
         break;
   }

   if (dropped)
      lint_note_damage(&first, &last);

   // What follows may be statements read as module items: stay quiet until
   // something that starts an item is accepted
   if (level >= 3)
      state->mute = true;
}

void parse_skip_close(parse_state_t *state)
{
   // Skip the rest of a bracketed list that cannot be read: up to and
   // including its closing bracket, but not over anything that ends or
   // starts a statement or declaration
   if (state->rank_fn == NULL || !parse_recovery()) {
      drop_tokens_until(state, tRPAREN);
      return;
   }

   int depth = 0;
   for (;;) {
      const token_t next = parse_peek_nth(state, 1);
      if (next == tEOF)
         break;
      else if (depth <= 0 && next == tRPAREN) {
         drop_token(state);
         state->stall = 0;
         break;
      }
      else if (depth <= 0 && rank_of_head(state) >= 1)
         break;

      if (state->group_fn != NULL)
         depth += (*state->group_fn)(next);

      drop_token(state);
      state->stall = 0;
   }
}

void parse_rearm(parse_state_t *state)
{
   // An item that can be told from the garbage that was skipped starts here
   if (state->mute && state->rank_fn != NULL
       && rank_of_head(state) >= 3)
      state->mute = false;
}

bool parse_scan(parse_state_t *state, ...)
{
   va_list ap;
   va_start(ap, state);

   token_t p = parse_peek_nth(state, 1);
   bool found = false;

   while (!found) {
      const int tok = va_arg(ap, token_t);
      if (tok == -1)
         break;
      else if (p == tok)
         found = true;
   }

   va_end(ap);
   return found;
}

token_t parse_one_of(parse_state_t *state, ...)
{
   va_list ap;
   va_start(ap, state);

   token_t p = parse_peek_nth(state, 1);
   bool found = false;

   while (!found) {
      const int tok = va_arg(ap, token_t);
      if (tok == -1)
         break;
      else if (p == tok)
         found = true;
   }

   va_end(ap);

   if (found) {
      state->n_correct++;
      drop_token(state);
      return p;
   }
   else {
      va_start(ap, state);
      parse_vexpect(state, ap);
      va_end(ap);
      return -1;
   }
}

static bool not_at_token_rank(parse_state_t *state, int floor, va_list ap)
{
   token_t p = parse_peek_nth(state, 1);
   if (p == tEOF)
      return false;

   const bool recover = state->rank_fn != NULL && state->stall > 0
      && state->n_correct == 0 && parse_recovery();

   int minrank = 99;
   for (;;) {
      const int tok = va_arg(ap, token_t);
      if (tok == -1)
         break;
      else if (p == tok)
         return false;
      else if (recover) {
         const int r = (*state->rank_fn)(tok);
         if (r < minrank)
            minrank = r;
      }
   }

   if (recover) {
      // Rule X: after an error at a token that nothing in this list can
      // use, a token of an enclosing construct ends the list
      const int r = rank_of_head(state);
      if (r >= 2 && r >= MAX(minrank, floor)) {
         // The end of the construct that was closed by insertion: what
         // it holds that was closed properly is not affected
         lint_note_damage(&state->last_loc, &state->last_loc);
         return false;
      }
   }

   return true;
}

bool parse_not_at_token(parse_state_t *state, ...)
{
   va_list ap;
   va_start(ap, state);
   const bool result = not_at_token_rank(state, 0, ap);
   va_end(ap);
   return result;
}

bool parse_not_at_items(parse_state_t *state, ...)
{
   // The same for a list of items that may start with any token that
   // starts an item: only the end of a design unit ends it early
   va_list ap;
   va_start(ap, state);
   const bool result = not_at_token_rank(state, 4, ap);
   va_end(ap);
   return result;
}

const loc_t *parse_current_loc(parse_state_t *state)
{
   const loc_t *start = &state->start_loc, *end = &state->last_loc;

   static loc_t result;
   result = get_loc(start->first_line,
                    start->first_column,
                    end->first_line + end->line_delta,
                    end->first_column + end->column_delta,
                    start->file_ref);

   if (result.first_line == LINE_INVALID)
      return start;
   else
      return &result;
}

#if TRACE_PARSE
static void parse_trace(parse_state_t *state, int depth, const char *arrow)
{
   const int col = 100 + (depth % 132);
   char buf[128];
   checked_sprintf(buf, sizeof(buf), "$!#%d$%*s%s %s$$\n", col, depth, "",
                   arrow, state->hint_str);
   nvc_printf(buf, "");
}

void parse_trace_in(parse_state_t *state)
{
   parse_trace(state, state->depth, "-->");
   state->depth++;
}

void parse_trace_out(parse_state_t *state)
{
   assert(state->depth > 0);
   state->depth--;
   parse_trace(state, state->depth, "<--");
}
#endif

////////////////////////////////////////////////////////////////////////////////

static void skip_pragma(pragma_kind_t kind)
{
   if (nametab == NULL)
      warn_at(&yylloc, "ignoring pragma outside of design unit");
   else  {
      tree_t p = tree_new(T_PRAGMA);
      tree_set_loc(p, &yylloc);
      tree_set_subkind(p, kind);

      APUSH(pragmas, p);
   }
}

static token_t wrapped_yylex(void)
{
   for (;;) {
      const token_t token = processed_yylex();
      switch (token) {
      case tSYNTHON:
         skip_pragma(PRAGMA_SYNTHESIS_ON);
         break;
      case tSYNTHOFF:
         skip_pragma(PRAGMA_SYNTHESIS_OFF);
         break;
      case tCOVERAGEON:
         skip_pragma(PRAGMA_COVERAGE_ON);
         break;
      case tCOVERAGEOFF:
         skip_pragma(PRAGMA_COVERAGE_OFF);
         break;
      case tTRANSLATEON:
         skip_pragma(PRAGMA_TRANSLATE_ON);
         break;
      case tTRANSLATEOFF:
         skip_pragma(PRAGMA_TRANSLATE_OFF);
         break;
      default:
         return token;
      }
   }
}

static int vhdl_token_rank(token_t tok)
{
   // How far up the grammar a token reaches, used to recover from errors:
   // negative closes or separates a bracketed list, 1 ends a statement or
   // declaration, 2 closes a list of statements, 3 starts a declaration or
   // a concurrent statement and 4 starts or closes a design unit
   switch (tok) {
   case tRPAREN: case tCOMMA:
      return -1;
   case tSEMI:
   case tWAIT: case tIF: case tCASE: case tFOR: case tWHILE: case tLOOP:
   case tRETURN: case tEXIT: case tNEXT: case tASSERT: case tREPORT:
   case tNULL:
      return 1;   // Ends a statement, or starts the next one
   case tEND: case tELSIF: case tELSE: case tWHEN: case tBEGIN:
      return 2;
   case tPROCESS: case tSIGNAL: case tCONSTANT: case tVARIABLE: case tTYPE:
   case tSUBTYPE: case tCOMPONENT: case tFUNCTION: case tPROCEDURE:
   case tATTRIBUTE: case tBLOCK: case tFILE: case tALIAS: case tPURE:
   case tIMPURE: case tSHARED: case tPOSTPONED:
      return 3;
   case tLIBRARY: case tCONTEXT: case tENTITY: case tARCHITECTURE:
   case tPACKAGE: case tCONFIGURATION: case tEOF:
      return 4;
   default:
      return 0;
   }
}

static bool vhdl_token_stray(token_t tok, const char *hint)
{
   // A token that closes or ends a list of statements is not that when it
   // turns up inside a bracketed list: it is more likely to be extra
   if (tok != tEND && tok != tBEGIN && tok != tELSE && tok != tELSIF
       && tok != tWHEN)
      return false;

   static const char *const inside[] = {
      "aggregate", "constraint", "association", "actual", "index", "slice",
   };

   for (int i = 0; hint != NULL && i < ARRAY_LEN(inside); i++) {
      if (strstr(hint, inside[i]) != NULL)
         return true;
   }

   return false;
}

static int vhdl_rank_at(parse_state_t *s)
{
   // A label starts a statement
   const token_t tok = parse_peek_nth(s, 1);
   if (tok == tID && parse_peek_nth(s, 2) == tCOLON)
      return 3;

   return vhdl_token_rank(tok);
}

static int vhdl_token_group(token_t tok)
{
   switch (tok) {
   case tLPAREN:
      return 1;
   case tRPAREN:
      return -1;
   default:
      return 0;
   }
}

static unsigned syntax_errors_seen = 0;

static void vhdl_parse_error_cb(void)
{
   syntax_errors_seen++;
   lint_note_syntax_error(&state.last_loc);
   suppress_errors(nametab);
}

static tree_t error_expr(void)
{
   tree_t t = tree_new(T_REF);
   tree_set_ident(t, error_marker());
   tree_set_type(t, type_new(T_NONE));
   return t;
}

static tree_t solve_target_safe(tree_t target, tree_t value)
{
   // After an error the value may not give the aggregate a type to take
   if (parse_recovery() && syntax_errors_seen > 0
       && tree_kind(target) == T_AGGREGATE && !tree_has_type(target))
      tree_set_type(target, type_new(T_NONE));

   return solve_target(nametab, target, value);
}

static tree_t solve_known_subtype_safe(tree_t value, tree_t target)
{
   // The target of an assignment that had an error may have no type
   if (parse_recovery() && syntax_errors_seen > 0) {
      switch (tree_kind(target)) {
      case T_REF:
      case T_ARRAY_REF:
      case T_ARRAY_SLICE:
      case T_RECORD_REF:
      case T_AGGREGATE:
         if (!tree_has_type(target))
            tree_set_type(target, type_new(T_NONE));
         break;
      default:
         break;
      }
   }

   return solve_known_subtype(nametab, value, target);
}

static tree_t find_binding(tree_t inst)
{
   ident_t name;
   tree_t unit = NULL;
   if (tree_kind(inst) == T_BINDING) {
      name = tree_ident(inst);
      if (tree_has_ident2(inst)) {
         ident_t arch_name = ident_prefix(name, tree_ident2(inst), '-');
         query_name(nametab, arch_name, &unit);
         if (unit == NULL) {
            // LRM 7.3.2.2: the architecture named in an entity aspect need
            // not be analysed until elaboration as long as the entity exists
            tree_t ent = NULL;
            query_name(nametab, name, &ent);
            if (ent != NULL && tree_kind(ent) == T_ENTITY)
               unit = ent;
            else
               name = arch_name;
         }
         else
            name = arch_name;
      }
      else if (tree_class(inst) == C_ENTITY) {
         ident_t lib_i = ident_until(name, '.');
         ident_t unit_i = ident_rfrom(name, '.');
         lib_t lib = NULL;
         if (unit_i != NULL) {
            tree_t ldecl = NULL;
            query_name(nametab, lib_i, &ldecl);
            // A library that was not found has no second identifier
            if (ldecl != NULL && tree_kind(ldecl) == T_LIBRARY
                && tree_has_ident2(ldecl))
               lib = lib_require(tree_ident2(ldecl));
         }
         else {
            lib = lib_work();
            unit_i = name;
         }

         if (lib != NULL) {
            ident_t qual = ident_prefix(lib_name(lib), unit_i, '.');
            object_t *obj = lib_get_generic(lib, qual, NULL);
            if (obj != NULL && vlog_from_object(obj) != NULL) {
               tree_set_ident(inst, qual);
               return NULL;
            }
         }
      }
   }
   else {
      name = tree_ident2(inst);
      if (tree_has_ref(inst))
         unit = tree_ref(inst);
      else if (tree_class(inst) == C_ENTITY && ident_runtil(name, '-') != name) {
         // LRM 1076-2008 7.3.2.2: only the entity is needed at analysis,
         // the architecture is looked up at elaboration: it may be
         // analysed later or be a stale version of the unit being analysed
         tree_t ent = NULL;
         query_name(nametab, ident_runtil(name, '-'), &ent);
         if (ent != NULL && tree_kind(ent) == T_ENTITY)
            unit = ent;
      }
   }

   if (unit == NULL)
      unit = resolve_name(nametab, tree_loc(inst), name);

   if (unit == NULL)
      return NULL;

   const char *what = is_design_unit(unit) ? "design unit" : "object";
   const tree_kind_t kind = tree_kind(unit);
   switch (tree_class(inst)) {
   case C_COMPONENT:
      if (kind != T_COMPONENT) {
         parse_error(tree_loc(inst), "%s %pI is not a component declaration",
                     what, name);
         return NULL;
      }
      break;
   case C_ENTITY:
      if (kind != T_ENTITY && kind != T_ARCH) {
         parse_error(tree_loc(inst), "%s %pI is not an entity", what, name);
         return NULL;
      }
      break;
   case C_CONFIGURATION:
      if (kind != T_CONFIGURATION) {
         parse_error(tree_loc(inst), "%s %pI is not a configuration",
                     what, name);
         return NULL;
      }
      break;
   default:
      break;
   }

   return unit;
}

static void set_label_and_loc(tree_t t, ident_t label, const loc_t *loc)
{
   tree_set_loc(t, loc);

   if (label == NULL)
      label = get_implicit_label(t, nametab);

   tree_set_ident(t, label);
}

static void require_std(vhdl_standard_t which, const char *feature)
{
   static bool warned = false;

   if (standard() < which && !warned) {
      warned = true;

      if (state.n_correct >= RECOVER_THRESH) {
         diag_t *d = diag_new(DIAG_ERROR, CURRENT_LOC);
         diag_printf(d, "%s %s not supported in VHDL-%s",
                     feature, feature[strlen(feature)-1] == 's' ? "are" : "is",
                     standard_text(standard()));
         diag_hint(d, NULL, "pass $bold$--std=%s$$ to enable this feature",
                   standard_text(which));
         diag_emit(d);
      }
   }
}

static tree_t bit_string_to_literal(const char *str, const loc_t *loc)
{
   tree_t t = tree_new(T_STRING);
   tree_set_loc(t, loc);

   const char *p = str;
   int length = -1;

   if (isdigit_iso88591(*p)) {
      require_std(STD_08, "bit string literals with length specifier");
      unsigned long slength = strtoul(p, (char **)&p, 10);
      if (slength > INT32_MAX) {
         error_at(loc, "sorry, bit strings longer than %d elements are "
                  "not supported", INT32_MAX);
         return t;
      }
      length = slength;
   }

   enum { UNSIGNED, SIGNED } mode = UNSIGNED;
   bool has_mode = false;

   switch (*p) {
   case 'U': case 'u': mode = UNSIGNED; has_mode = true; ++p; break;
   case 'S': case 's': mode = SIGNED; has_mode = true; ++p; break;
   }

   char base_ch = *p++;
   int base;
   switch (base_ch) {
   case 'X': case 'x': base = 16; break;
   case 'O': case 'o': base = 8;  break;
   case 'B': case 'b': base = 2;  break;
   case 'D': case 'd':
      if (has_mode) {
         parse_error(loc, "invalid base '%c' for %s bit string", base_ch,
                     mode == SIGNED ? "signed" : "unsigned");
         return t;
      }
      base = 10;
      break;
   default:
      parse_error(loc, "invalid base '%c' for bit string", base_ch);
      return t;
   }

   tree_t one = tree_new(T_REF);
   tree_set_ident(one, ident_new("'1'"));
   tree_set_loc(one, loc);

   tree_t zero = tree_new(T_REF);
   tree_set_ident(zero, ident_new("'0'"));
   tree_set_loc(zero, loc);

   if (base == 10) {
      require_std(STD_08, "decimal bit string literals");

      int ddigits = 0;
      uint8_t *decimal LOCAL = xmalloc(strlen(str));

      for (++p; *p != '\"'; p++) {
         if (!isdigit_iso88591(*p)) {
            parse_error(loc, "invalid digit '%c' in decimal bit string", *p);
            return t;
         }
         else
            decimal[ddigits++] = *p - '0';
      }

      const int maxbits = (length == -1 ? ddigits * 4 : length);
      tree_t *bits LOCAL = xmalloc_array(maxbits, sizeof(tree_t));
      int pos = maxbits - 1;

      for (;;) {
         bool all_zero = true;
         int cout = 0;
         for (int i = 0, cin = 0; i < ddigits; i++, cin = cout) {
            all_zero &= (decimal[i] == 0);
            cout = decimal[i] & 1;
            decimal[i] >>= 1;
            if (cin) decimal[i] += 5;
         }

         if (all_zero)
            break;
         else if (pos < 0 && cout) {
            parse_error(CURRENT_LOC, "excess non-zero digits in "
                        "decimal bit string literal");
            return t;
         }
         else if (pos >= 0)
            bits[pos--] = cout ? one : zero;
      }

      if (length == -1)
         length = maxbits - pos - 1;

      for (int i = maxbits - length; i < maxbits; i++)
         tree_add_char(t, i <= pos ? zero : bits[i]);

      return t;
   }

   tree_t *bits LOCAL = NULL;
   if (length >= 0)
      bits = xmalloc_array(length, sizeof(tree_t));

   tree_t pad = mode == UNSIGNED ? zero : NULL;
   int nbits = 0;
   for (++p; *p != '\"'; p++) {
      const bool extended = (isdigit_iso88591(*p) && *p < '0' + base)
         || (base > 10 && *p >= 'A' && *p < 'A' + base - 10)
         || (base > 10 && *p >= 'a' && *p < 'a' + base - 10);

      int n = (isdigit_iso88591(*p) ? (*p - '0')
               : 10 + (isupper_iso88591(*p) ? (*p - 'A') : (*p - 'a')));
      tree_t digit = NULL;

      if (!extended) {
         if (standard() < STD_08 || !isprint_iso88591(*p)) {
            parse_error(loc, "invalid digit '%c' in bit string", *p);
            return t;
         }
         else if (isdigit_iso88591(*p)) {
            parse_error(loc, "digit '%c' is not valid in a base %d bit "
                        "string", *p, base);
            return t;
         }
         else {
            const char rune[] = { '\'', *p, '\'', '\0' };
            digit = tree_new(T_REF);
            tree_set_ident(digit, ident_new(rune));
            tree_set_loc(digit, loc);
         }
      }

      for (int d = (base >> 1); d > 0; n = n % d, d >>= 1) {
         tree_t bit = extended ? ((n / d) ? one : zero) : digit;
         if (pad == NULL) pad = bit;
         if (length >= 0) {
            tree_t left = nbits == 0 ? bit : bits[0];
            if (nbits < length)
               bits[nbits++] = bit;
            else if (left != pad && tree_ident(left) != tree_ident(pad)) {
               parse_error(CURRENT_LOC, "excess %s digits in bit "
                           "string literal",
                           mode == SIGNED ? "significant" : "non-zero");
               return t;
            }
            else if (length > 0) {
               for (int i = 0; i < length - 1; i++)
                  bits[i] = bits[i + 1];
               bits[length - 1] = bit;
            }
         }
         else
            tree_add_char(t, bit);
      }
   }

   if (mode == SIGNED && length == 0 && pad != NULL)
      parse_error(CURRENT_LOC, "signed bit string literal with length zero "
                  "must be empty");
   else if (mode == SIGNED && length > 0 && nbits == length
            && tree_ident(bits[0]) != tree_ident(pad))
      parse_error(CURRENT_LOC, "excess significant digits in bit string "
                  "literal");
   else if (pad == NULL && nbits < length)
      parse_error(CURRENT_LOC, "signed bit string literal cannot be an "
                  "empty string");
   else if (length >= 0) {
      // Left-pad with sign bit or zero
      int pos = 0;
      for (; pos < length - nbits; pos++)
         tree_add_char(t, pad);
      for (int i = 0; pos < length; pos++, i++)
         tree_add_char(t, bits[i]);
   }

   return t;
}

static tree_t get_time(int64_t fs, const loc_t *loc)
{
   tree_t lit = tree_new(T_LITERAL);
   tree_set_subkind(lit, L_INT);
   tree_set_ival(lit, fs);
   tree_set_loc(lit, loc);
   tree_set_type(lit, std_type(NULL, STD_TIME));

   return lit;
}

static void set_delay_mechanism(tree_t t, tree_t reject)
{
   if (reject == NULL) {
      // Inertial delay with same value as waveform
      // LRM 93 section 8.4 the rejection limit in this case is
      // specified by the time expression of the first waveform
      tree_t assign = (tree_kind(t) == T_COND_ASSIGN ? tree_cond(t, 0) : t);
      if (tree_waveforms(assign) == 0)
         return;

      tree_t w = tree_waveform(assign, 0);
      if (tree_has_delay(w))
         tree_set_reject(t, tree_delay(w));
   }
   else {
      type_t std_time = std_type(NULL, STD_TIME);
      tree_set_reject(t, solve_types(nametab, reject, std_time));
   }
}

static tree_t add_port(tree_t d, const char *name, type_t type,
                       port_mode_t mode, tree_t def)
{
   type_t ftype = tree_type(d);

   tree_t port = tree_new(T_PARAM_DECL);
   tree_set_ident(port, ident_new(name));
   tree_set_loc(port, tree_loc(d));
   tree_set_type(port, type);
   tree_set_subkind(port, mode);

   if (def != NULL)
      tree_set_value(port, def);

   if (type_is_file(type))
      tree_set_class(port, C_FILE);
   else if (mode != PORT_IN)
      tree_set_class(port, C_VARIABLE);
   else
      tree_set_class(port, C_CONSTANT);

   tree_add_port(d, port);
   type_add_param(ftype, type);

   return port;
}

static tree_t builtin_proc(ident_t name, subprogram_kind_t kind, ...)
{
   type_t f = type_new(T_SIGNATURE);
   type_set_ident(f, name);

   tree_t d = tree_new(T_PROC_DECL);
   tree_set_ident(d, name);
   tree_set_type(d, f);
   tree_set_subkind(d, kind);
   tree_set_flag(d, TREE_F_NEVER_WAITS);

   tree_set_flag(d, TREE_F_PREDEFINED);
   tree_set_loc(d, CURRENT_LOC);
   return d;
}

static tree_t builtin_fn(ident_t name, type_t result,
                         subprogram_kind_t kind, ...)
{
   type_t f = type_new(T_SIGNATURE);
   type_set_ident(f, name);
   type_set_result(f, result);

   tree_t d = tree_new(T_FUNC_DECL);
   tree_set_ident(d, name);
   tree_set_type(d, f);
   tree_set_subkind(d, kind);

   va_list ap;
   va_start(ap, kind);
   char *argname;
   while ((argname = va_arg(ap, char*))) {
      type_t type = va_arg(ap, type_t);
      assert(type != NULL);
      add_port(d, argname, type, PORT_IN, NULL);
   }
   va_end(ap);

   tree_set_flag(d, TREE_F_PREDEFINED);
   tree_set_loc(d, CURRENT_LOC);
   return d;
}

static void declare_binary(tree_t container, ident_t name, type_t lhs,
                           type_t rhs, type_t result, subprogram_kind_t kind)
{
   tree_t d = builtin_fn(name, result, kind, "L", lhs, "R", rhs, NULL);
   mangle_func(nametab, d);
   insert_name(nametab, d, NULL);
   tree_add_decl(container, d);
}

static void declare_unary(tree_t container, ident_t name, type_t operand,
                          type_t result, subprogram_kind_t kind)
{
   tree_t d = builtin_fn(name, result, kind, "VALUE", operand, NULL);
   mangle_func(nametab, d);
   insert_name(nametab, d, NULL);
   tree_add_decl(container, d);
}

static void declare_predefined_ops(tree_t container, type_t t)
{
   // Prefined operators are defined in LRM 93 section 7.2

   ident_t mult   = well_known(W_OP_TIMES);
   ident_t div    = well_known(W_OP_DIVIDE);
   ident_t plus   = well_known(W_OP_ADD);
   ident_t minus  = well_known(W_OP_MINUS);
   ident_t cmp_lt = well_known(W_OP_LESS_THAN);
   ident_t cmp_le = well_known(W_OP_LESS_EQUAL);
   ident_t cmp_gt = well_known(W_OP_GREATER_THAN);
   ident_t cmp_ge = well_known(W_OP_GREATER_EQUAL);
   ident_t eq     = well_known(W_OP_EQUAL);
   ident_t neq    = well_known(W_OP_NOT_EQUAL);

   ident_t min_i = NULL, max_i = NULL;
   if (standard() >= STD_08) {
      min_i = ident_new("MINIMUM");
      max_i = ident_new("MAXIMUM");
   }

   // Predefined operators

   tree_t std = find_std(nametab);

   type_t std_bool = std_type(std, STD_BOOLEAN);
   type_t std_int  = NULL;
   type_t std_real = NULL;
   type_t std_uint = NULL;

   type_kind_t kind = type_kind(t);

   switch (kind) {
   case T_SUBTYPE:
      // Use operators of base type
      break;

   case T_FILE:
      // No predefined operators
      break;

   case T_ARRAY:
      // No predefined operators for composites of protected or file types
      if (type_has_protected(t) || type_has_file(t))
         break;

      // Operators on arrays
      declare_binary(container, eq, t, t, std_bool, S_ARRAY_EQ);
      declare_binary(container, neq, t, t, std_bool, S_ARRAY_NEQ);

      if (dimension_of(t) == 1) {
         type_t elem = type_elem(t);
         const bool scalar_elem = type_is_scalar(elem);
         const bool ordered =
            standard() >= STD_19 ? scalar_elem : type_is_discrete(elem);

         if (ordered) {
            declare_binary(container, cmp_lt, t, t, std_bool, S_ARRAY_LT);
            declare_binary(container, cmp_le, t, t, std_bool, S_ARRAY_LE);
            declare_binary(container, cmp_gt, t, t, std_bool, S_ARRAY_GT);
            declare_binary(container, cmp_ge, t, t, std_bool, S_ARRAY_GE);
         }

         ident_t concat = ident_new("\"&\"");
         declare_binary(container, concat, t, t, t, S_CONCAT);
         declare_binary(container, concat, t, elem, t, S_CONCAT);
         declare_binary(container, concat, elem, t, t, S_CONCAT);
         declare_binary(container, concat, elem, elem, t, S_CONCAT);

         if (standard() >= STD_08) {
            if (ordered) {
               declare_binary(container, min_i, t, t, t, S_MINIMUM);
               declare_binary(container, max_i, t, t, t, S_MAXIMUM);
            }

            if (scalar_elem) {
               declare_unary(container, min_i, t, elem, S_MINIMUM);
               declare_unary(container, max_i, t, elem, S_MAXIMUM);
            }
         }

         if (standard() >= STD_08 && type_is_enum(elem)) {
            // Matching relational operator on arrays of BIT of STD_ULOGIC
            switch (is_well_known(type_ident(elem))) {
            case W_IEEE_ULOGIC:
            case W_IEEE_LOGIC:
            case W_STD_BIT:
               declare_binary(container, ident_new("\"?=\""),
                              t, t, elem, S_MATCH_EQ);
               declare_binary(container, ident_new("\"?/=\""),
                              t, t, elem, S_MATCH_NEQ);
            default:
               break;
            }
         }
      }
      break;

   case T_RECORD:
      // Operators on records
      if (type_has_protected(t) || type_has_file(t))
         break;

      declare_binary(container, eq, t, t, std_bool, S_RECORD_EQ);
      declare_binary(container, neq, t, t, std_bool, S_RECORD_NEQ);
      break;

   case T_PHYSICAL:
      std_int  = std_type(std, STD_INTEGER);
      std_real = std_type(std, STD_REAL);
      std_uint = std_type(std, STD_UNIVERSAL_INTEGER);

      // Multiplication
      declare_binary(container, mult, t, std_int, t, S_MUL_PI);
      declare_binary(container, mult, t, std_real, t, S_MUL_PR);
      declare_binary(container, mult, std_int, t, t, S_MUL_IP);
      declare_binary(container, mult, std_real, t, t, S_MUL_RP);

      // Division
      declare_binary(container, div, t, std_int, t, S_DIV_PI);
      declare_binary(container, div, t, std_real, t, S_DIV_PR);
      declare_binary(container, div, t, t, std_uint, S_DIV_PP);

      // Addition
      declare_binary(container, plus, t, t, t, S_ADD);

      // Subtraction
      declare_binary(container, minus, t, t, t, S_SUB);

      // Sign operators
      declare_unary(container, plus, t, t, S_IDENTITY);
      declare_unary(container, minus, t, t, S_NEGATE);

      // Comparison
      declare_binary(container, cmp_lt, t, t, std_bool, S_SCALAR_LT);
      declare_binary(container, cmp_le, t, t, std_bool, S_SCALAR_LE);
      declare_binary(container, cmp_gt, t, t, std_bool, S_SCALAR_GT);
      declare_binary(container, cmp_ge, t, t, std_bool, S_SCALAR_GE);

      // Equality
      declare_binary(container, eq, t, t, std_bool, S_SCALAR_EQ);
      declare_binary(container, neq, t, t, std_bool, S_SCALAR_NEQ);

      // Absolute value
      declare_unary(container, well_known(W_OP_ABS), t, t, S_ABS);

      if (standard() >= STD_08) {
         declare_binary(container, min_i, t, t, t, S_MINIMUM);
         declare_binary(container, max_i, t, t, t, S_MAXIMUM);

         // Modulus and remainder in 2008 only
         declare_binary(container, well_known(W_OP_MOD), t, t, t, S_MOD);
         declare_binary(container, well_known(W_OP_REM), t, t, t, S_REM);
      }

      break;

   case T_INTEGER:
      // Modulus
      declare_binary(container, well_known(W_OP_MOD), t, t, t, S_MOD);

      // Remainder
      declare_binary(container, well_known(W_OP_REM), t, t, t, S_REM);

      // Fall-through
   case T_REAL:
      // Addition
      declare_binary(container, plus, t, t, t, S_ADD);

      // Subtraction
      declare_binary(container, minus, t, t, t, S_SUB);

      // Multiplication
      declare_binary(container, mult, t, t, t, S_MUL);

      // Division
      declare_binary(container, div, t, t, t, S_DIV);

      // Sign operators
      declare_unary(container, plus, t, t, S_IDENTITY);
      declare_unary(container, minus, t, t, S_NEGATE);

      // Exponentiation
      if (!bootstrapping) {
         std_int = std_type(std, STD_INTEGER);
         declare_binary(container, well_known(W_OP_EXPONENT),
                        t, std_int, t, S_EXP);
      }

      // Absolute value
      declare_unary(container, well_known(W_OP_ABS), t, t, S_ABS);

      // Fall-through
   case T_ENUM:
      declare_binary(container, cmp_lt, t, t, std_bool, S_SCALAR_LT);
      declare_binary(container, cmp_le, t, t, std_bool, S_SCALAR_LE);
      declare_binary(container, cmp_gt, t, t, std_bool, S_SCALAR_GT);
      declare_binary(container, cmp_ge, t, t, std_bool, S_SCALAR_GE);

      if (standard() >= STD_08) {
         declare_binary(container, min_i, t, t, t, S_MINIMUM);
         declare_binary(container, max_i, t, t, t, S_MAXIMUM);
      }

      // Fall-through
   default:
      declare_binary(container, eq, t, t, std_bool, S_SCALAR_EQ);
      declare_binary(container, neq, t, t, std_bool, S_SCALAR_NEQ);
      break;
   }

   if (standard() >= STD_08 && !bootstrapping && type_is_representable(t)) {
      // The TO_STRING operators in STD.STANDARD are declared at
      // the end of the package according to LRM 08 section 5.2.6
      declare_unary(container, ident_new("TO_STRING"), t,
                    std_type(NULL, STD_STRING), S_TO_STRING);
   }

   // Logical operators

   bool vec_logical = false;
   if (kind == T_ARRAY && dimension_of(t) == 1) {
      type_t base = type_elem(t);
      vec_logical = (base == std_bool || base == std_type(NULL, STD_BIT));
   }

   if (vec_logical) {
      std_int = std_type(NULL, STD_INTEGER);

      ident_t and  = well_known(W_OP_AND);
      ident_t or   = well_known(W_OP_OR);
      ident_t xor  = well_known(W_OP_XOR);
      ident_t nand = well_known(W_OP_NAND);
      ident_t nor  = well_known(W_OP_NOR);
      ident_t xnor = well_known(W_OP_XNOR);

      declare_binary(container, and, t, t, t, S_ARRAY_AND);
      declare_binary(container, or, t, t, t, S_ARRAY_OR);
      declare_binary(container, xor, t, t, t, S_ARRAY_XOR);
      declare_binary(container, nand, t, t, t, S_ARRAY_NAND);
      declare_binary(container, nor, t, t, t, S_ARRAY_NOR);
      declare_binary(container, xnor, t, t, t, S_ARRAY_XNOR);

      declare_unary(container, well_known(W_OP_NOT), t, t, S_ARRAY_NOT);

      declare_binary(container, ident_new("\"sll\""), t, std_int, t, S_SLL);
      declare_binary(container, ident_new("\"srl\""), t, std_int, t, S_SRL);
      declare_binary(container, ident_new("\"sla\""), t, std_int, t, S_SLA);
      declare_binary(container, ident_new("\"sra\""), t, std_int, t, S_SRA);
      declare_binary(container, ident_new("\"rol\""), t, std_int, t, S_ROL);
      declare_binary(container, ident_new("\"ror\""), t, std_int, t, S_ROR);

      if (standard() >= STD_08) {
         type_t e = type_elem(t);

         declare_unary(container, and, t, e, S_REDUCE_AND);
         declare_unary(container, or, t, e, S_REDUCE_OR);
         declare_unary(container, xor, t, e, S_REDUCE_XOR);
         declare_unary(container, nand, t, e, S_REDUCE_NAND);
         declare_unary(container, nor, t, e, S_REDUCE_NOR);
         declare_unary(container, xnor, t, e, S_REDUCE_XNOR);

         declare_binary(container, and, t, e, t, S_MIXED_AND);
         declare_binary(container, or, t, e, t, S_MIXED_OR);
         declare_binary(container, xor, t, e, t, S_MIXED_XOR);
         declare_binary(container, nand, t, e, t, S_MIXED_NAND);
         declare_binary(container, nor, t, e, t, S_MIXED_NOR);
         declare_binary(container, xnor, t, e, t, S_MIXED_XNOR);

         declare_binary(container, and, e, t, t, S_MIXED_AND);
         declare_binary(container, or, e, t, t, S_MIXED_OR);
         declare_binary(container, xor, e, t, t, S_MIXED_XOR);
         declare_binary(container, nand, e, t, t, S_MIXED_NAND);
         declare_binary(container, nor, e, t, t, S_MIXED_NOR);
         declare_binary(container, xnor, e, t, t, S_MIXED_XNOR);
      }
   }

   // Predefined procedures

   switch (kind) {
   case T_FILE:
      {
         ident_t file_open_i  = ident_new("FILE_OPEN");
         ident_t file_close_i = ident_new("FILE_CLOSE");
         ident_t read_i       = ident_new("READ");
         ident_t write_i      = ident_new("WRITE");
         ident_t endfile_i    = ident_new("ENDFILE");
         ident_t read_mode_i  = ident_new("READ_MODE");

         tree_t read_mode = get_local_decl(nametab, std, read_mode_i, 0);
         assert(read_mode != NULL);

         type_t open_kind   = std_type(NULL, STD_FILE_OPEN_KIND);
         type_t open_status = std_type(NULL, STD_FILE_OPEN_STATUS);
         type_t std_string  = std_type(NULL, STD_STRING);

         tree_t file_open1 = builtin_proc(file_open_i, S_FILE_OPEN1);
         add_port(file_open1, "F", t, PORT_INOUT, NULL);
         add_port(file_open1, "EXTERNAL_NAME", std_string, PORT_IN, NULL);
         add_port(file_open1, "OPEN_KIND", open_kind, PORT_IN,
                  make_ref(read_mode));
         insert_name(nametab, file_open1, file_open_i);
         tree_add_decl(container, file_open1);

         tree_t file_open2 = builtin_proc(file_open_i, S_FILE_OPEN2);
         add_port(file_open2, "STATUS", open_status, PORT_OUT, NULL);
         add_port(file_open2, "F", t, PORT_INOUT, NULL);
         add_port(file_open2, "EXTERNAL_NAME", std_string, PORT_IN, NULL);
         add_port(file_open2, "OPEN_KIND", open_kind, PORT_IN,
                  make_ref(read_mode));
         insert_name(nametab, file_open2, file_open_i);
         tree_add_decl(container, file_open2);

         tree_t file_close = builtin_proc(file_close_i, S_FILE_CLOSE);
         add_port(file_close, "F", t, PORT_INOUT, NULL);
         mangle_func(nametab, file_close);
         insert_name(nametab, file_close, file_close_i);
         tree_add_decl(container, file_close);

         if (standard() >= STD_08) {
            ident_t flush_i = ident_new("FLUSH");

            tree_t flush = builtin_proc(flush_i, S_FILE_FLUSH);
            add_port(flush, "F", t, PORT_IN, NULL);
            mangle_func(nametab, flush);
            insert_name(nametab, flush, flush_i);
            tree_add_decl(container, flush);
         }

         if (standard() >= STD_19) {
            ident_t rewind_i   = ident_new("FILE_REWIND");
            ident_t seek_i     = ident_new("FILE_SEEK");
            ident_t begin_i    = ident_new("FILE_ORIGIN_BEGIN");
            ident_t truncate_i = ident_new("FILE_TRUNCATE");
            ident_t state_i    = ident_new("FILE_STATE");
            ident_t mode_i     = ident_new("FILE_MODE");
            ident_t position_i = ident_new("FILE_POSITION");
            ident_t size_i     = ident_new("FILE_SIZE");
            ident_t canseek_i  = ident_new("FILE_CANSEEK");

            type_t origin_kind = std_type(NULL, STD_FILE_ORIGIN_KIND);
            type_t open_state = std_type(NULL, STD_FILE_OPEN_STATE);

            tree_t origin_begin = get_local_decl(nametab, std, begin_i, 0);
            assert(origin_begin != NULL);

            tree_t file_open3 = builtin_fn(file_open_i, open_status,
                                           S_FILE_OPEN3,
                                           "F", t,
                                           "EXTERNAL_NAME", std_string,
                                           "OPEN_KIND", open_kind,
                                           NULL);
            tree_set_flag(file_open3, TREE_F_IMPURE);
            tree_set_class(tree_port(file_open3, 0), C_FILE);
            tree_set_value(tree_port(file_open3, 2), make_ref(read_mode));
            mangle_func(nametab, file_open3);
            insert_name(nametab, file_open3, file_open_i);
            tree_add_decl(container, file_open3);

            tree_t rewind = builtin_proc(rewind_i, S_FILE_REWIND);
            add_port(rewind, "F", t, PORT_IN, NULL);
            mangle_func(nametab, rewind);
            insert_name(nametab, rewind, rewind_i);
            tree_add_decl(container, rewind);

            std_int = std_type(std, STD_INTEGER);

            tree_t seek = builtin_proc(seek_i, S_FILE_SEEK);
            add_port(seek, "F", t, PORT_IN, NULL);
            add_port(seek, "OFFSET", std_int, PORT_IN, NULL);
            add_port(seek, "ORIGIN", origin_kind, PORT_IN,
                     make_ref(origin_begin));
            mangle_func(nametab, seek);
            insert_name(nametab, seek, seek_i);
            tree_add_decl(container, seek);

            tree_t truncate = builtin_proc(truncate_i, S_FILE_TRUNCATE);
            add_port(truncate, "F", t, PORT_IN, NULL);
            add_port(truncate, "SIZE", std_int, PORT_IN, NULL);
            add_port(truncate, "ORIGIN", origin_kind, PORT_IN,
                     make_ref(origin_begin));
            mangle_func(nametab, truncate);
            insert_name(nametab, truncate, truncate_i);
            tree_add_decl(container, truncate);

            tree_t state = builtin_fn(state_i, open_state, S_FILE_STATE,
                                      "F", t, NULL);
            tree_set_class(tree_port(state, 0), C_FILE);
            mangle_func(nametab, state);
            insert_name(nametab, state, state_i);
            tree_add_decl(container, state);

            tree_t mode = builtin_fn(mode_i, open_kind, S_FILE_MODE,
                                     "F", t, NULL);
            tree_set_class(tree_port(mode, 0), C_FILE);
            mangle_func(nametab, mode);
            insert_name(nametab, mode, mode_i);
            tree_add_decl(container, mode);

            tree_t position = builtin_fn(position_i, std_int, S_FILE_POSITION,
                                         "F", t, "ORIGIN", origin_kind, NULL);
            tree_set_class(tree_port(position, 0), C_FILE);
            tree_set_value(tree_port(position, 1), make_ref(origin_begin));
            mangle_func(nametab, position);
            insert_name(nametab, position, position_i);
            tree_add_decl(container, position);

            tree_t size = builtin_fn(size_i, std_int, S_FILE_SIZE,
                                     "F", t, NULL);
            tree_set_class(tree_port(size, 0), C_FILE);
            mangle_func(nametab, size);
            insert_name(nametab, size, size_i);
            tree_add_decl(container, size);

            tree_t canseek = builtin_fn(canseek_i, std_bool, S_FILE_CANSEEK,
                                        "F", t, NULL);
            tree_set_class(tree_port(canseek, 0), C_FILE);
            mangle_func(nametab, canseek);
            insert_name(nametab, canseek, canseek_i);
            tree_add_decl(container, canseek);
         }

         type_t of = type_designated(t);

         tree_t read = builtin_proc(read_i, S_FILE_READ);
         add_port(read, "F", t, PORT_INOUT, NULL);
         add_port(read, "VALUE", of, PORT_OUT, NULL);
         if (type_is_array(of) && type_is_unconstrained(of)) {
            type_t std_nat = std_type(NULL, STD_NATURAL);
            add_port(read, "LENGTH", std_nat, PORT_OUT, NULL);
         }
         insert_name(nametab, read, read_i);
         tree_add_decl(container, read);

         tree_t write = builtin_proc(write_i, S_FILE_WRITE);
         add_port(write, "F", t, PORT_INOUT, NULL);
         add_port(write, "VALUE", of, PORT_IN, NULL);
         insert_name(nametab, write, write_i);
         tree_add_decl(container, write);

         declare_unary(container, endfile_i, t, std_bool, S_ENDFILE);
      }
      break;

   case T_ACCESS:
      {
         ident_t deallocate_i = ident_new("DEALLOCATE");

         tree_t deallocate = builtin_proc(deallocate_i, S_DEALLOCATE);
         add_port(deallocate, "P", t, PORT_INOUT, NULL);

         mangle_func(nametab, deallocate);
         insert_name(nametab, deallocate, deallocate_i);
         tree_add_decl(container, deallocate);
      }
      break;

   default:
      break;
   }
}

static void declare_alias(tree_t container, tree_t to, ident_t name)
{
   tree_t alias = tree_new(T_ALIAS);
   tree_set_ident(alias, name);
   tree_set_value(alias, make_ref(to));
   tree_set_type(alias, tree_type(to));
   tree_set_flag(alias, TREE_F_PREDEFINED);

   tree_add_decl(container, alias);
}

static void declare_range_record_type(tree_t container, tree_t td)
{
   type_t type = tree_type(td);
   type_t dir_type = std_type(NULL, STD_RANGE_DIRECTION);

   ident_t name = ident_sprintf("%s_range_record", istr(tree_ident(td)));

   type_t rec = type_new(T_RECORD);
   type_set_ident(rec, name);
   mangle_type(nametab, rec);

   tree_t f_left = tree_new(T_FIELD_DECL);
   tree_set_ident(f_left, ident_new("LEFT"));
   tree_set_type(f_left, type);
   tree_set_pos(f_left, 0);
   type_add_field(rec, f_left);

   tree_t f_right = tree_new(T_FIELD_DECL);
   tree_set_ident(f_right, ident_new("RIGHT"));
   tree_set_type(f_right, type);
   tree_set_pos(f_right, 1);
   type_add_field(rec, f_right);

   tree_t f_dir = tree_new(T_FIELD_DECL);
   tree_set_ident(f_dir, ident_new("DIRECTION"));
   tree_set_type(f_dir, dir_type);
   tree_set_pos(f_dir, 2);
   type_add_field(rec, f_dir);

   tree_t decl = tree_new(T_TYPE_DECL);
   tree_set_ident(decl, name);
   tree_set_type(decl, rec);
   tree_set_loc(decl, tree_loc(container));

   tree_add_decl(container, decl);
   declare_predefined_ops(container, rec);

   if (bootstrapping)
      declare_unary(container, ident_new("TO_STRING"), rec,
                    std_type(NULL, STD_STRING), S_TO_STRING);
}

static void declare_additional_standard_operators(tree_t unit)
{
   assert(bootstrapping);

   // The exponentiation operator must be declared here after INTEGER is
   // declared

   type_t std_uint  = std_type(unit, STD_UNIVERSAL_INTEGER);
   type_t std_ureal = std_type(unit, STD_UNIVERSAL_REAL);
   type_t std_int   = std_type(unit, STD_INTEGER);
   type_t std_real  = std_type(unit, STD_REAL);
   type_t std_bit   = std_type(unit, STD_BIT);
   type_t std_bool  = std_type(unit, STD_BOOLEAN);

   ident_t exp_i = well_known(W_OP_EXPONENT);

   declare_binary(unit, exp_i, std_uint, std_int, std_uint, S_EXP);
   declare_binary(unit, exp_i, std_ureal, std_int, std_ureal, S_EXP);
   declare_binary(unit, exp_i, std_int, std_int, std_int, S_EXP);
   declare_binary(unit, exp_i, std_real, std_int, std_real, S_EXP);

   // Logical operators on BIT and BOOLEAN

   const type_t logic_types[] = { std_bit, std_bool };

   for (int i = 0; i < ARRAY_LEN(logic_types); i++) {
      type_t t = logic_types[i];
      declare_binary(unit, ident_new("\"and\""), t, t, t, S_SCALAR_AND);
      declare_binary(unit, ident_new("\"or\""), t, t, t, S_SCALAR_OR);
      declare_binary(unit, ident_new("\"xor\""), t, t, t, S_SCALAR_XOR);
      declare_binary(unit, ident_new("\"nand\""), t, t, t, S_SCALAR_NAND);
      declare_binary(unit, ident_new("\"nor\""), t, t, t, S_SCALAR_NOR);
      declare_binary(unit, ident_new("\"xnor\""), t, t, t, S_SCALAR_XNOR);
      declare_unary(unit, ident_new("\"not\""), t, t, S_SCALAR_NOT);
   }

   // Universal integers and reals have some additional overloaded
   // operators that are not valid for regular integer and real types
   // See LRM 93 section 7.5

   declare_binary(unit, ident_new("\"*\""), std_ureal, std_uint,
                  std_ureal, S_MUL_RI);
   declare_binary(unit, ident_new("\"*\""), std_uint, std_ureal,
                  std_ureal, S_MUL_IR);
   declare_binary(unit, ident_new("\"/\""), std_ureal, std_uint,
                  std_ureal, S_DIV_RI);

   if (standard() < STD_08)
      return;

   // LRM 08 5.2.6 says TO_STRING is declared at the end of the STANDARD
   // package

   ident_t to_string   = ident_new("TO_STRING");
   type_t  std_string  = std_type(unit, STD_STRING);
   type_t  std_time    = std_type(unit, STD_TIME);
   type_t  std_natural = std_type(unit, STD_NATURAL);
   type_t  std_bit_vec = std_type(unit, STD_BIT_VECTOR);

   const int ndecls = tree_decls(unit);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(unit, i);
      if (tree_kind(d) == T_TYPE_DECL) {
         type_t type = tree_type(d);
         if (type_is_representable(type))
            declare_unary(unit, to_string, type, std_string, S_TO_STRING);
      }
   }

   // The following special cases are implicitly defined

   tree_t d1 = builtin_fn(to_string, std_string, S_TO_STRING_TIME,
                          "VALUE", std_time, "UNIT", std_time, NULL);
   mangle_func(nametab, d1);
   tree_add_decl(unit, d1);

   tree_t d2 = builtin_fn(to_string, std_string, S_TO_STRING_REAL_DIGITS,
                          "VALUE", std_real, "DIGITS", std_natural, NULL);
   mangle_func(nametab, d2);
   tree_add_decl(unit, d2);

   tree_t d3 = builtin_fn(to_string, std_string, S_TO_STRING_REAL_FORMAT,
                          "VALUE", std_real, "FORMAT", std_string, NULL);
   mangle_func(nametab, d3);
   tree_add_decl(unit, d3);

   tree_t d4 = builtin_fn(ident_new("TO_HSTRING"), std_string,
                          S_TO_HSTRING_BITVEC, "VALUE", std_bit_vec, NULL);
   mangle_func(nametab, d4);
   tree_add_decl(unit, d4);

   declare_alias(unit, d4, ident_new("TO_HEX_STRING"));

   tree_t d5 = builtin_fn(ident_new("TO_OSTRING"), std_string,
                          S_TO_OSTRING_BITVEC, "VALUE", std_bit_vec, NULL);
   mangle_func(nametab, d5);
   tree_add_decl(unit, d5);

   declare_alias(unit, d5, ident_new("TO_OCTAL_STRING"));

   tree_t d6;
   for (int n = 0; (d6 = get_local_decl(nametab, NULL, to_string, n)); n++) {
      if (type_eq(tree_type(tree_port(d6, 0)), std_bit_vec))
         break;
   }

   assert(d6 != NULL);
   declare_alias(unit, d6, ident_new("TO_BSTRING"));
   declare_alias(unit, d6, ident_new("TO_BINARY_STRING"));

   // Matching relational operators declared on BIT

   declare_binary(unit, ident_new("\"?=\""), std_bit, std_bit,
                  std_bit, S_MATCH_EQ);
   declare_binary(unit, ident_new("\"?/=\""), std_bit, std_bit,
                  std_bit, S_MATCH_NEQ);
   declare_binary(unit, ident_new("\"?<\""), std_bit, std_bit,
                  std_bit, S_MATCH_LT);
   declare_binary(unit, ident_new("\"?<=\""), std_bit, std_bit,
                  std_bit, S_MATCH_LE);
   declare_binary(unit, ident_new("\"?>\""), std_bit, std_bit,
                  std_bit, S_MATCH_GT);
   declare_binary(unit, ident_new("\"?>=\""), std_bit, std_bit,
                  std_bit, S_MATCH_GE);

   // RISING_EDGE and FALLING_EDGE declared on BIT and BOOLEAN

   for (int i = 0; i < ARRAY_LEN(logic_types); i++) {
      tree_t d1 = builtin_fn(ident_new("RISING_EDGE"), std_bool,
                             S_RISING_EDGE, "S", logic_types[i], NULL);
      mangle_func(nametab, d1);
      tree_set_class(tree_port(d1, 0), C_SIGNAL);
      tree_add_decl(unit, d1);

      tree_t d2 = builtin_fn(ident_new("FALLING_EDGE"), std_bool,
                             S_FALLING_EDGE, "S", logic_types[i], NULL);
      mangle_func(nametab, d2);
      tree_set_class(tree_port(d2, 0), C_SIGNAL);
      tree_add_decl(unit, d2);
   }

   // Condition conversion ?? operator on BIT

   declare_unary(unit, well_known(W_OP_CCONV), std_bit, std_bool, S_IDENTITY);

   if (standard() >= STD_19) {
      const int ndecls = tree_decls(unit);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(unit, i);
         if (tree_kind(d) == T_TYPE_DECL) {
            type_t type = tree_type(d);
            if (type_is_scalar(type))
               declare_range_record_type(unit, d);
         }
      }
   }
}

static void declare_additional_ieee_operators(tree_t unit)
{
   if (standard() < STD_08)
      return;

   // Matching relational operators declared on STD_ULOGIC

   tree_t ulogic = get_local_decl(nametab, unit, ident_new("STD_ULOGIC"), 0);
   assert(ulogic != NULL);

   type_t t = tree_type(ulogic);

   declare_binary(unit, ident_new("\"?=\""), t, t, t, S_MATCH_EQ);
   declare_binary(unit, ident_new("\"?/=\""), t, t, t, S_MATCH_NEQ);
   declare_binary(unit, ident_new("\"?<\""), t, t, t, S_MATCH_LT);
   declare_binary(unit, ident_new("\"?<=\""), t, t, t, S_MATCH_LE);
   declare_binary(unit, ident_new("\"?>\""), t, t, t, S_MATCH_GT);
   declare_binary(unit, ident_new("\"?>=\""), t, t, t, S_MATCH_GE);
}

static void declare_ieee_intrinsics(tree_t unit)
{
   static const struct {
      const char *name;
      subprogram_kind_t scalar;
      subprogram_kind_t vector;
   } ops[] = {
      { "\"and\"",  S_IEEE_AND,  S_IEEE_LOGICAL },
      { "\"or\"",   S_IEEE_OR,   S_IEEE_LOGICAL },
      { "\"xor\"",  S_IEEE_XOR,  S_IEEE_LOGICAL },
      { "\"nand\"", S_IEEE_NAND, S_IEEE_LOGICAL },
      { "\"nor\"",  S_IEEE_NOR,  S_IEEE_LOGICAL },
      { "\"xnor\"", S_IEEE_XNOR, S_IEEE_LOGICAL },
      { "\"not\"",  S_IEEE_NOT,  S_IEEE_MISC    },
   };

   for (int i = 0; i < ARRAY_LEN(ops); i++) {
      ident_t name = ident_new(ops[i].name);

      tree_t scalar = get_local_decl(nametab, unit, name, 0);
      assert(scalar != NULL);
      assert(tree_kind(scalar) == T_FUNC_DECL);
      tree_set_subkind(scalar, ops[i].scalar);

      tree_t vector = get_local_decl(nametab, unit, name, 1);
      assert(vector != NULL);
      assert(tree_kind(vector) == T_FUNC_DECL);
      tree_set_subkind(vector, ops[i].vector);
   }
}

static void apply_package_fixups(tree_t pack)
{
   switch (is_well_known(tree_ident(pack))) {
   case W_STD_STANDARD:
      declare_additional_standard_operators(pack);
      break;
   case W_IEEE_1164:
      declare_additional_ieee_operators(pack);
      declare_ieee_intrinsics(pack);
      // Fall-through
   case W_NUMERIC_STD:
   case W_NUMERIC_BIT:
   case W_NUMERIC_BIT_UNSIGNED:
   case W_NUMERIC_STD_UNSIGNED:
      if (standard() >= STD_08) {
         // In VHDL-2008 and above all operations in certain IEEE
         // packages are locally static
         const int ndecls = tree_decls(pack);
         for (int i = 0; i < ndecls; i++) {
            tree_t d = tree_decl(pack, i);
            if (is_subprogram(d) && tree_subkind(d) == S_USER)
               tree_set_subkind(d, S_IEEE_MISC);
         }
      }
      break;
   default:
      break;
   }
}

static void unary_op(tree_t expr, tree_t (*arg_fn)(tree_t))
{
   tree_t right = (*arg_fn)(NULL);
   tree_set_loc(expr, CURRENT_LOC);
   add_param(expr, right, P_POS, NULL);
}

static void binary_op(tree_t expr, tree_t left, tree_t (*right_fn)(tree_t))
{
   add_param(expr, left, P_POS, NULL);

   tree_t right = (*right_fn)(NULL);
   tree_set_loc(expr, CURRENT_LOC);
   add_param(expr, right, P_POS, NULL);
}

static bool is_range_expr(tree_t t)
{
   if (standard() >= STD_19 && type_is_range_record(get_type_or_null(t)))
      return true;

   switch (tree_kind(t)) {
   case T_REF:
      return tree_has_ref(t) && aliased_type_decl(tree_ref(t));
   case T_ATTR_REF:
      return vhdl_is_range_attr(t);
   default:
      return false;
   }
}

static tree_t ensure_labelled(tree_t t, ident_t label)
{
   // Labels in a verification unit are made unique so that the names
   // do not collide with those of the design it is bound to
   ident_t prefix = scope_label_prefix(nametab);
   if (label != NULL && prefix != NULL)
      label = ident_prefix(prefix, label, '_');

   tree_set_ident(t, label ?: get_implicit_label(t, nametab));
   return t;
}

static tree_t could_be_slice_name(tree_t fcall)
{
   // The expression F(X) where X is a type name and F is a function
   // should be parsed as an array slice F(X'RANGE) where F is called
   // with no arguments

   if (tree_params(fcall) != 1)
      return fcall;

   tree_t p0 = tree_param(fcall, 0);
   if (tree_subkind(p0) != P_POS)
      return fcall;

   tree_t value = tree_value(p0);
   if (tree_kind(value) != T_REF)
      return fcall;

   if (!tree_has_ref(value))
      return fcall;

   tree_t decl = tree_ref(value);
   if (!is_type_decl(decl))
      return fcall;

   tree_t new = tree_new(T_FCALL);
   tree_set_ident(new, tree_ident(fcall));
   tree_set_loc(new, tree_loc(fcall));

   tree_t aref = tree_new(T_ATTR_REF);
   tree_set_name(aref, value);
   tree_set_ident(aref, ident_new("RANGE"));
   tree_set_loc(aref, tree_loc(value));
   tree_set_subkind(aref, ATTR_RANGE);

   tree_t r = tree_new(T_RANGE);
   tree_set_subkind(r, RANGE_EXPR);
   tree_set_value(r, aref);
   tree_set_loc(r, tree_loc(p0));

   tree_t slice = tree_new(T_ARRAY_SLICE);
   tree_set_value(slice, new);
   tree_add_range(slice, solve_types(nametab, r, NULL));
   tree_set_loc(slice, tree_loc(fcall));

   return slice;
}

static bool is_implicit_block(tree_t t)
{
   const tree_kind_t kind = tree_kind(t);
   return kind == T_ARCH || kind == T_BLOCK || kind == T_IF_GENERATE
      || kind == T_FOR_GENERATE || kind == T_CASE_GENERATE;
}

static void make_universal_type(tree_t container, type_kind_t kind,
                                const char *name, tree_t min, tree_t max)
{
   assert(bootstrapping);
   ident_t name_i = ident_new(name);

   type_t type = type_new(kind);
   type_set_ident(type, name_i);

   tree_t r = tree_new(T_RANGE);
   tree_set_subkind(r, RANGE_TO);
   tree_set_left(r, min);
   tree_set_right(r, max);
   tree_set_type(r, type);

   type_add_dim(type, r);

   tree_set_type(min, type);
   tree_set_type(max, type);

   tree_t decl = tree_new(T_TYPE_DECL);
   tree_set_loc(decl, CURRENT_LOC);
   tree_set_ident(decl, name_i);
   tree_set_type(decl, type);
   tree_set_flag(decl, TREE_F_HIDDEN);

   tree_add_decl(container, decl);

   declare_predefined_ops(container, type);
}

static void make_universal_int(tree_t container)
{
   tree_t min = tree_new(T_LITERAL);
   tree_set_subkind(min, L_INT);
   tree_set_ival(min, INT64_MIN);

   tree_t max = tree_new(T_LITERAL);
   tree_set_subkind(max, L_INT);
   tree_set_ival(max, INT64_MAX);

   make_universal_type(container, T_INTEGER, "universal_integer", min, max);
}

static void make_universal_real(tree_t container)
{
   tree_t min = tree_new(T_LITERAL);
   tree_set_subkind(min, L_REAL);
   tree_set_dval(min, -DBL_MAX);

   tree_t max = tree_new(T_LITERAL);
   tree_set_subkind(max, L_REAL);
   tree_set_dval(max, DBL_MAX);

   make_universal_type(container, T_REAL, "universal_real", min, max);
}

static void make_implicit_guard_signal(tree_t block, tree_t expr)
{
   tree_t guard = tree_new(T_IMPLICIT_SIGNAL);
   tree_set_subkind(guard, IMPLICIT_GUARD);
   tree_set_ident(guard, ident_new("GUARD"));
   tree_set_loc(guard, tree_loc(expr));
   tree_set_type(guard, std_type(NULL, STD_BOOLEAN));
   tree_set_value(guard, expr);

   tree_add_decl(block, guard);
   insert_name(nametab, guard, NULL);
   sem_check(guard, nametab);
}

static tree_t fcall_to_conv_func(tree_t value)
{
   assert(tree_kind(value) == T_FCALL);

   if (!tree_has_ref(value))
      return value;

   if (tree_params(value) != 1)
      return value;

   tree_t decl = tree_ref(value);
   if (tree_ports(decl) != 1)
      return value;
   else if (tree_class(tree_port(decl, 0)) != C_CONSTANT)
      return value;

   tree_t p0 = tree_value(tree_param(value, 0));

   tree_t ref = name_to_ref(p0);
   if (ref == NULL || class_of(ref) != C_SIGNAL)
      return value;

   tree_t conv = tree_new(T_CONV_FUNC);
   tree_set_loc(conv, tree_loc(value));
   tree_set_value(conv, p0);
   tree_set_ident(conv, tree_ident(value));
   tree_set_type(conv, tree_type(value));
   tree_set_ref(conv, decl);

   return conv;
}

static ident_t package_mangle_prefix(tree_t pack, tree_t body)
{
   tree_t container = tree_container(pack);
   if (container == pack)
      return tree_ident(pack);

   tree_t scopes[2] = { pack, body };
   for (int s = 0; s < 2; s++) {
      if (scopes[s] == NULL)
         continue;
      const int ndecls = tree_decls(scopes[s]);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(scopes[s], i);
         if (is_subprogram(d) && tree_kind(d) != T_GENERIC_DECL
             && !is_open_coded_builtin(tree_subkind(d))
             && tree_has_ident2(d))
            return get_call_context(tree_ident2(d));
         else if ((is_type_decl(d) || tree_kind(d) == T_PROT_DECL)
                  && type_has_ident(tree_type(d)))
            return get_call_context(type_ident(tree_type(d)));
      }
   }

   if (is_enclosing(nametab, container))
      return ident_prefix(scope_prefix(nametab), tree_ident(pack), '.');
   else
      return ident_prefix(tree_ident(container), tree_ident(pack), '.');
}

static void instantiate_package(tree_t new, tree_t pack, tree_t body)
{
   assert(body == NULL || tree_primary(body) == pack);

   ident_t prefix = package_mangle_prefix(pack, body);

   tree_t roots[] = { pack, body };
   ident_t prefixes[] = { prefix };
   ident_t dotted = ident_prefix(scope_prefix(nametab), tree_ident(new), '.');
   vhdl_package_instance(roots, body != NULL ? 2 : 1, dotted, prefixes, 1);

   tree_t pack_copy = roots[0], body_copy = roots[1];

   tree_copy_generics(new, pack_copy);

   const int ndecls = tree_decls(pack_copy);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(pack_copy, i);
      tree_add_decl(new, d);
   }

   tree_set_global_flags(new, tree_global_flags(pack));

   if (body != NULL) {
      // Copy all the declarations from the body into the package to
      // save keeping track of two separate units. The LRM says the
      // implicit instantiated package body is in the body of an
      // enclosing package if this is in a package declaration. Just
      // ignore that, it doesn't matter.
      const int ndecls = tree_decls(body_copy);
      for (int i = 0; i < ndecls; i++)
         tree_add_decl(new, tree_decl(body_copy, i));

      tree_set_global_flags(new, tree_global_flags(body));
   }
}

static void add_interface(tree_t container, tree_t decl, tree_kind_t kind)
{
   if (kind == T_GENERIC_DECL)
      tree_add_generic(container, decl);
   else
      tree_add_port(container, decl);
}

static void ident_list_push(ident_list_t **list, ident_t i, loc_t loc)
{
   ident_list_t *c = xmalloc(sizeof(ident_list_t));
   c->ident = i;
   c->loc   = loc;
   c->next  = NULL;

   ident_list_t **it;
   for (it = list; *it; it = &((*it)->next));
   *it = c;
}

static void _ident_list_cleanup(ident_list_t **list)
{
   for (ident_list_t *it = *list, *tmp; it; it = tmp) {
      tmp = it->next;
      free(it);
   }
   *list = NULL;
}

static type_t get_subtype_for(tree_t expr)
{
   type_t type = tree_type(expr);

   if (!is_anonymous_subtype(type) && !type_is_unconstrained(type))
      return type;

   type_t sub = type_new(T_SUBTYPE);
   type_set_base(sub, type_base_recur(type));

   const loc_t *loc = tree_loc(expr);

   tree_t c = tree_new(T_CONSTRAINT);
   tree_set_loc(c, loc);

   type_set_constraint(sub, c);

   if (type_is_record(type)) {
      tree_set_subkind(c, C_RECORD);

      const int nfields = type_fields(type);
      for (int i = 0; i < nfields; i++) {
         tree_t f = type_field(type, i);
         type_t ft = tree_type(f);

         if (!type_is_unconstrained(ft))
            continue;

         tree_t rref = tree_new(T_RECORD_REF);
         tree_set_ident(rref, tree_ident(f));
         tree_set_loc(rref, loc);
         tree_set_ref(rref, f);
         tree_set_value(rref, expr);

         tree_t cons = type_constraint_for_field(type, f);
         if (cons != NULL)
            tree_set_type(rref, tree_type(cons));
         else
            tree_set_type(rref, ft);

         tree_t ec = tree_new(T_ELEM_CONSTRAINT);
         tree_set_loc(ec, loc);
         tree_set_ident(ec, tree_ident(f));
         tree_set_ref(ec, f);
         tree_set_type(ec, get_subtype_for(rref));

         tree_add_range(c, ec);
      }
   }
   else if (type_is_array(type)) {
      tree_set_subkind(c, C_INDEX);

      const int ndims = dimension_of(type);
      for (int i = 0; i < ndims; i++) {
         tree_t rref = tree_new(T_ATTR_REF);
         tree_set_name(rref, expr);
         tree_set_ident(rref, ident_new("RANGE"));
         tree_set_loc(rref, loc);
         tree_set_subkind(rref, ATTR_RANGE);

         if (i > 0) {
            tree_t p = tree_new(T_LITERAL);
            tree_set_subkind(p, L_INT);
            tree_set_ival(p, i + 1);
            tree_set_loc(p, loc);
            tree_set_type(p, std_type(NULL, STD_UNIVERSAL_INTEGER));

            add_param(rref, p, P_POS, NULL);
         }

         tree_t r = tree_new(T_RANGE);
         tree_set_subkind(r, RANGE_EXPR);
         tree_set_value(r, rref);
         tree_set_loc(r, loc);

         tree_add_range(c, solve_types(nametab, r, NULL));
      }

      type_set_elem(sub, get_element_subtype(expr));
   }
   else if (!is_anonymous_subtype(type))
      return type;
   else if (type_is_scalar(type)) {
      // TODO: wrong, see test/regress/integer3.vhd
      tree_set_subkind(c, C_RANGE);
      tree_add_range(c, range_of(type, 0));
   }
   else
      should_not_reach_here();

   return sub;
}

static type_t get_element_subtype(tree_t expr)
{
   type_t type = tree_type(expr);
   assert(type_is_array(type));

   type_t elem = type_elem(type);
   if (type_const_bounds(elem) || class_of(expr) == C_TYPE)
      return elem;

   tree_t aref = tree_new(T_ARRAY_REF);
   tree_set_value(aref, expr);
   tree_set_type(aref, elem);
   tree_set_loc(aref, tree_loc(expr));

   const int ndims = dimension_of(type);
   for (int i = 0; i < ndims; i++) {
      tree_t left = tree_new(T_ATTR_REF);
      tree_set_loc(left, tree_loc(expr));
      tree_set_name(left, expr);
      tree_set_subkind(left, ATTR_LEFT);
      tree_set_ident(left, ident_new("LEFT"));
      tree_set_type(left, index_type_of(type, i));

      add_param(aref, left, P_POS, NULL);
   }

   return get_subtype_for(aref);
}

static type_t apply_subtype_attribute(tree_t aref)
{
   assert(tree_subkind(aref) == ATTR_SUBTYPE);

   tree_t name = tree_name(aref);
   type_t type = get_type_or_null(name);

   if (type == NULL) {
      parse_error(tree_loc(aref), "prefix of 'SUBTYPE attribute does not "
                  "have a type");
      return type_new(T_NONE);
   }
   else {
      // Construct a new subtype using the constraints from the prefix
      return get_subtype_for(name);
   }
}

static type_t apply_element_attribute(tree_t aref)
{
   assert(tree_subkind(aref) == ATTR_ELEMENT);

   tree_t prefix = tree_name(aref);
   type_t type = get_type_or_null(prefix);

   if (type == NULL) {
      parse_error(tree_loc(aref), "prefix of 'ELEMENT attribute does not "
                  "have a type");
      return type_new(T_NONE);
   }
   else if (type_is_none(type))
      return type;
   else if (!type_is_array(type)) {
      parse_error(tree_loc(aref), "prefix of 'ELEMENT attribute must be an "
                  "array type");
      return type_new(T_NONE);
   }

   return get_element_subtype(prefix);
}

static type_t apply_designated_subtype_attribute(tree_t aref)
{
   assert(tree_subkind(aref) == ATTR_DESIGNATED_SUBTYPE);

   type_t type = get_type_or_null(tree_name(aref));

   if (type == NULL) {
      parse_error(tree_loc(aref), "prefix of 'DESIGNATED_SUBTYPE attribute "
                  "does not have a type");
      return type_new(T_NONE);
   }
   else if (type_is_none(type))
      return type;
   else if (!type_is_file(type) && !type_is_access(type)) {
      parse_error(tree_loc(aref), "prefix of 'DESIGNATED_SUBTYPE attribute "
                  "must be an access or file type");
      return type_new(T_NONE);
   }

   return type_designated(type);
}

static type_t apply_base_attribute(tree_t aref)
{
   assert(tree_subkind(aref) == ATTR_BASE);

   tree_t name = tree_name(aref);
   type_t type = NULL;

   if (tree_kind(name) == T_REF && tree_has_ref(name)) {
      tree_t decl = aliased_type_decl(tree_ref(name));
      if (decl != NULL)
         type = tree_type(decl);
   }
   else if (tree_kind(name) == T_ATTR_REF
            && is_type_attribute(tree_subkind(name)))
      type = tree_type(name);

   if (type == NULL) {
      parse_error(tree_loc(aref), "prefix of 'BASE attribute must be a type "
                  "or subtype declaration");
      return type_new(T_NONE);
   }
   else if (type_kind(type) == T_SUBTYPE)
      return type_base_recur(type);
   else
      return type;
}

static type_t apply_index_attribute(tree_t aref)
{
   assert(tree_subkind(aref) == ATTR_INDEX);

   tree_t name = tree_name(aref);
   type_t type = get_type_or_null(name);

   if (!type_is_array(type)) {
      parse_error(tree_loc(aref), "prefix of 'INDEX attribute must be an "
                  "array type");
      return type_new(T_NONE);
   }

   const int ndims = dimension_of(type);
   const int nparams = tree_params(aref);

   int index = 0;
   if (nparams == 1) {
      // The LRM allows any locally static expression here but that is
      // difficult to implement and doesn't seem useful
      tree_t p = tree_value(tree_param(aref, 0));
      if (tree_kind(p) != T_LITERAL) {
         parse_error(tree_loc(p), "only integer literals are supported "
                     "for 'INDEX parameter");
         return type_new(T_NONE);
      }

      const int64_t ival = tree_ival(p);
      if (ival < 1 || ival > ndims) {
         parse_error(tree_loc(p), "'INDEX parameter for type %pT must be "
                     "between 1 and %d", type, ndims);
         return type_new(T_NONE);
      }

      index = ival - 1;
   }

   type_t base = index_type_of(type, index);

   if (tree_kind(name) == T_REF && tree_has_ref(name)) {
      tree_t decl = tree_ref(name);
      if (aliased_type_decl(decl) != NULL && type_is_unconstrained(type))
         return base;
   }

   tree_t rexpr = tree_new(T_ATTR_REF);
   tree_set_loc(rexpr, tree_loc(aref));
   tree_set_subkind(rexpr, ATTR_RANGE);
   tree_set_ident(rexpr, ident_new("RANGE"));
   tree_set_name(rexpr, name);
   tree_set_type(rexpr, base);

   if (nparams == 1) {
      tree_t dim = tree_value(tree_param(aref, 0));
      solve_types(nametab, dim, std_type(NULL, STD_UNIVERSAL_INTEGER));
      add_param(rexpr, dim, P_POS, NULL);
   }

   tree_t r = tree_new(T_RANGE);
   tree_set_loc(r, tree_loc(aref));
   tree_set_subkind(r, RANGE_EXPR);
   tree_set_value(r, rexpr);
   tree_set_type(r, base);

   tree_t c = tree_new(T_CONSTRAINT);
   tree_set_loc(c, tree_loc(aref));
   tree_set_subkind(c, C_RANGE);
   tree_add_range(c, r);

   type_t sub = type_new(T_SUBTYPE);
   type_set_base(sub, base);
   type_set_constraint(sub, c);

   return sub;
}

static type_t apply_record_attribute(tree_t aref)
{
   tree_t name = tree_name(aref);
   if (tree_kind(name) != T_ATTR_REF || tree_subkind(name) != ATTR_RANGE) {
      parse_error(tree_loc(aref), "prefix of RECORD attribute must be a range");
      return type_new(T_NONE);
   }

   type_t prefix_type = get_type_or_null(tree_name(name));
   if (prefix_type == NULL || type_is_none(prefix_type)) {
      parse_error(tree_loc(aref), "prefix of RECORD attribute must be a range "
                  "of a scalar type");
      return type_new(T_NONE);
   }

   type_t rec = find_range_record_type(nametab, prefix_type);
   if (rec == NULL) {
      parse_error(tree_loc(aref), "type %pT does not have a range record",
                  prefix_type);
      return type_new(T_NONE);
   }

   return rec;
}

static type_t apply_type_attribute(tree_t aref)
{
   switch (tree_subkind(aref)) {
   case ATTR_SUBTYPE:
      return apply_subtype_attribute(aref);
   case ATTR_ELEMENT:
      return apply_element_attribute(aref);
   case ATTR_BASE:
      return apply_base_attribute(aref);
   case ATTR_DESIGNATED_SUBTYPE:
      return apply_designated_subtype_attribute(aref);
   case ATTR_INDEX:
      return apply_index_attribute(aref);
   case ATTR_RECORD:
      return apply_record_attribute(aref);
   default:
      parse_error(tree_loc(aref), "attribute name is not a valid type mark");
      return type_new(T_NONE);
   }
}

static void implicit_signal_attribute(tree_t aref)
{
   tree_t prefix = tree_name(aref);
   tree_t pref_ref = name_to_ref(prefix);

   if (find_enclosing(nametab, S_SUBPROGRAM) != NULL) {
      // LRM 4.2.2.3: signal-valued attributes cannot be applied to formal
      // signal parameters, nor in subprograms without an enclosing block
      // or process scope.
      if (pref_ref == NULL || !tree_has_ref(pref_ref)
          || tree_kind(tree_ref(pref_ref)) == T_PARAM_DECL
          || (find_enclosing(nametab, S_PROCESS) == NULL
              && find_enclosing(nametab, S_CONCURRENT_BLOCK) == NULL)) {
         parse_error(tree_loc(aref), "implicit signal %pI cannot be used in a "
                     "subprogram body", tree_ident(aref));
         return;
      }
   }

   // Signal must be created under process scope if it captures local
   // constants
   tree_t container = find_enclosing(nametab, S_PROCESS);
   if (container == NULL)
      container = find_enclosing(nametab, S_CONCURRENT_BLOCK);

   if (container == NULL) {
      parse_error(tree_loc(aref), "implicit signal %pI cannot be used in "
                  "this context", tree_ident(aref));
      return;
   }

   const attr_kind_t attr = tree_subkind(aref);

   tree_t delay = NULL;
   if (attr != ATTR_TRANSACTION && tree_params(aref) > 0)
      delay = tree_value(tree_param(aref, 0));

   LOCAL_TEXT_BUF tb = tb_new();
   tree_t ref = name_to_ref(prefix);
   if (ref != NULL)
      tb_istr(tb, tree_ident(ref));
   tb_append(tb, '$');
   switch (attr) {
   case ATTR_DELAYED: tb_cat(tb, "delayed"); break;
   case ATTR_TRANSACTION: tb_cat(tb, "transaction"); break;
   case ATTR_STABLE: tb_cat(tb, "stable"); break;
   case ATTR_QUIET: tb_cat(tb, "quiet"); break;
   default: break;
   }
   if (delay != NULL && tree_kind(delay) == T_LITERAL) {
      tb_printf(tb, "_%"PRIi64, tree_ival(delay));
      if (tree_has_ident(delay))
         tb_printf(tb, "_%s", istr(tree_ident(delay)));
   }
   else if (delay != NULL && tree_kind(delay) == T_REF)
      tb_printf(tb, "_%s", istr(tree_ident(delay)));

   ident_t id = ident_new(tb_get(tb));

   implicit_kind_t kind;
   switch (attr) {
   case ATTR_DELAYED: kind = IMPLICIT_DELAYED; break;
   case ATTR_STABLE: kind = IMPLICIT_STABLE; break;
   case ATTR_QUIET: kind = IMPLICIT_QUIET; break;
   case ATTR_TRANSACTION: kind = IMPLICIT_TRANSACTION; break;
   default:
      fatal_trace("invalid implicit signal attribute");
   }

   const int ndecls = tree_decls(container);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(container, i);
      if (tree_kind(d) != T_IMPLICIT_SIGNAL)
         continue;
      else if (tree_ident(d) != id || tree_subkind(d) != kind)
         continue;

      bool match = false;
      tree_t value = tree_value(d);
      if (attr == ATTR_DELAYED || attr == ATTR_STABLE || attr == ATTR_QUIET) {
         assert(tree_kind(value) == T_WAVEFORM);

         match = same_tree(tree_value(value), prefix)
            && ((delay == NULL && !tree_has_delay(value))
                || (delay != NULL && tree_has_delay(value)
                    && same_tree(tree_delay(value), delay)));
      }
      else if (attr == ATTR_TRANSACTION)
         match = same_tree(value, prefix);

      if (match) {
         tree_set_value(aref, make_ref(d));
         return;
      }
      else {
         tb_append(tb, '_');
         id = ident_new(tb_get(tb));
      }
   }

   tree_t imp = tree_new(T_IMPLICIT_SIGNAL);
   tree_set_ident(imp, id);
   tree_set_loc(imp, tree_loc(aref));
   tree_set_subkind(imp, kind);

   if (attr == ATTR_TRANSACTION) {
      tree_set_type(imp, std_type(NULL, STD_BIT));
      tree_set_value(imp, prefix);
   }
   else {
      tree_t w = tree_new(T_WAVEFORM);
      tree_set_loc(w, CURRENT_LOC);
      tree_set_value(w, prefix);
      if (delay != NULL)
         tree_set_delay(w, delay);

      solve_types(nametab, aref, NULL);

      tree_set_type(imp, tree_type(aref));
      tree_set_value(imp, w);
   }

   tree_add_decl(container, imp);
   tree_set_value(aref, make_ref(imp));
}

static attr_kind_t parse_predefined_attr(ident_t ident)
{
   static struct {
      const char      *str;
      attr_kind_t      attr;
      vhdl_standard_t  std;
      uint32_t         hash;
      ident_t          ident;
   } predef[] = {
      { "RANGE", ATTR_RANGE },
      { "REVERSE_RANGE", ATTR_REVERSE_RANGE },
      { "LENGTH", ATTR_LENGTH },
      { "LEFT", ATTR_LEFT },
      { "RIGHT", ATTR_RIGHT },
      { "LOW", ATTR_LOW },
      { "HIGH", ATTR_HIGH },
      { "EVENT", ATTR_EVENT },
      { "ACTIVE", ATTR_ACTIVE },
      { "IMAGE", ATTR_IMAGE },
      { "ASCENDING", ATTR_ASCENDING },
      { "LAST_VALUE", ATTR_LAST_VALUE },
      { "LAST_EVENT", ATTR_LAST_EVENT },
      { "LAST_ACTIVE", ATTR_LAST_ACTIVE },
      { "PATH_NAME", ATTR_PATH_NAME },
      { "INSTANCE_NAME", ATTR_INSTANCE_NAME },
      { "SIMPLE_NAME", ATTR_SIMPLE_NAME },
      { "DELAYED", ATTR_DELAYED },
      { "STABLE", ATTR_STABLE },
      { "QUIET", ATTR_QUIET },
      { "TRANSACTION", ATTR_TRANSACTION },
      { "DRIVING_VALUE", ATTR_DRIVING_VALUE },
      { "DRIVING", ATTR_DRIVING },
      { "VALUE", ATTR_VALUE },
      { "SUCC", ATTR_SUCC },
      { "PRED", ATTR_PRED },
      { "LEFTOF", ATTR_LEFTOF },
      { "RIGHTOF", ATTR_RIGHTOF },
      { "POS", ATTR_POS },
      { "VAL", ATTR_VAL },
      { "BASE", ATTR_BASE },
      { "ELEMENT", ATTR_ELEMENT, STD_08 },
      { "CONVERSE", ATTR_CONVERSE, STD_19 },
      { "DESIGNATED_SUBTYPE", ATTR_DESIGNATED_SUBTYPE, STD_19 },
      { "INDEX", ATTR_INDEX, STD_19 },
      { "REFLECT", ATTR_REFLECT, STD_19 },
   };

   INIT_ONCE({
         for (int i = 0; i < ARRAY_LEN(predef); i++) {
            predef[i].ident = ident_new(predef[i].str);
            predef[i].hash  = ident_hash(predef[i].ident);
         }
      });

   const vhdl_standard_t std = standard();
   const uint32_t hash = ident_hash(ident);

   for (int i = 0; i < ARRAY_LEN(predef) && predef[i].std <= std; i++) {
      if (predef[i].hash == hash && ident_casecmp(predef[i].ident, ident))
         return predef[i].attr;
   }

   return ATTR_USER;
}

static tree_t make_generic_box_sub(tree_t parent, class_t class,
                                   const char *name, type_t result)
{
   ident_t id = ident_new(name);

   type_t ftype = type_new(T_SIGNATURE);
   type_set_ident(ftype, id);
   if (result != NULL)
      type_set_result(ftype, result);

   tree_t p = tree_new(T_GENERIC_DECL);
   tree_set_class(p, class);
   tree_set_ident(p, id);
   tree_set_type(p, ftype);
   tree_set_subkind(p, PORT_IN);
   tree_set_loc(p, CURRENT_LOC);
   tree_set_flag(p, TREE_F_PREDEFINED);

   tree_t box = tree_new(T_BOX);
   tree_set_loc(box, CURRENT_LOC);
   tree_set_value(p, box);

   return p;
}

static void add_generic_type_op3(tree_t parent, type_t left, type_t right,
                                 type_t result, const char *name)
{
   tree_t p = make_generic_box_sub(parent, C_FUNCTION, name, result);
   add_port(p, "L", left, PORT_IN, NULL);
   add_port(p, "R", right, PORT_IN, NULL);
   add_interface(parent, p, T_GENERIC_DECL);
   insert_name(nametab, p, NULL);
}

static void add_generic_type_op2(tree_t parent, int nargs, type_t type,
                                 type_t right, type_t result,
                                 const char *name)
{
   tree_t p = make_generic_box_sub(parent, C_FUNCTION, name, result);
   for (int j = 0; j < nargs; j++)
      add_port(p, j == 0 ? "L" : "R", j == 1 ? right : type, PORT_IN, NULL);

   // LRM 08 section 6.5.3.1: the *predefined* [..] operators,
   // implicitly declared as formal generic subprograms
   //
   // LCS2016-59 changed the wording here: additional operators are
   // implicitly declared as formal generic subprograms with an
   // interface subprogram default in form of a box (<>)
   //
   // The 2008 LRM seems to be ambiguous as to whether we should map the
   // predefined operator or do a lookup for a matching visible
   // operator.  We always follow the 2019 behaviour here.

   add_interface(parent, p, T_GENERIC_DECL);
   insert_name(nametab, p, NULL);
}

static void add_generic_type_op(tree_t parent, int nargs, type_t type,
                                type_t result, const char *name)
{
   add_generic_type_op2(parent, nargs, type, type, result, name);
}

static void declare_generic_ops(tree_t parent, type_t type)
{
   type_t std_bool = std_type(NULL, STD_BOOLEAN);
   type_t std_string = std_type(NULL, STD_STRING);
   type_t std_int = std_type(NULL, STD_INTEGER);

   const gtype_class_t class = type_subkind(type);

   switch (class) {
   case GTYPE_INTEGER:
      add_generic_type_op2(parent, 2, type, std_int, type, "\"**\"");
      // Fall-through
   case GTYPE_PHYSICAL:
      add_generic_type_op(parent, 2, type, type, "\"mod\"");
      add_generic_type_op(parent, 2, type, type, "\"rem\"");
      // Fall-through
   case GTYPE_FLOATING:
      add_generic_type_op(parent, 2, type, type, "\"+\"");
      add_generic_type_op(parent, 2, type, type, "\"-\"");
      add_generic_type_op(parent, 1, type, type, "\"+\"");
      add_generic_type_op(parent, 1, type, type, "\"-\"");
      if (class != GTYPE_PHYSICAL) {
         add_generic_type_op(parent, 2, type, type, "\"*\"");
         add_generic_type_op(parent, 2, type, type, "\"/\"");
      }
      add_generic_type_op(parent, 1, type, type, "\"abs\"");
      // Fall-through
   case GTYPE_DISCRETE:
   case GTYPE_SCALAR:
      add_generic_type_op(parent, 2, type, std_bool, "\"<\"");
      add_generic_type_op(parent, 2, type, std_bool, "\">\"");
      add_generic_type_op(parent, 2, type, std_bool, "\"<=\"");
      add_generic_type_op(parent, 2, type, std_bool, "\">=\"");
      add_generic_type_op(parent, 2, type, type, "MINIMUM");
      add_generic_type_op(parent, 2, type, type, "MAXIMUM");
      add_generic_type_op(parent, 1, type, std_string, "TO_STRING");
      // Fall-through
   case GTYPE_ARRAY:
   case GTYPE_CONSTRAINED_ARRAY:
   case GTYPE_ACCESS:
   case GTYPE_PRIVATE:
      add_generic_type_op(parent, 2, type, std_bool, "\"=\"");
      add_generic_type_op(parent, 2, type, std_bool, "\"/=\"");
      break;
   case GTYPE_FILE:
      break;
   }

   if (class == GTYPE_ACCESS) {
      tree_t p = make_generic_box_sub(parent, C_PROCEDURE, "DEALLOCATE", NULL);
      add_port(p, "PTR", type, PORT_INOUT, NULL);
      add_interface(parent, p, T_GENERIC_DECL);
      insert_name(nametab, p, NULL);

      type_t desig = type_designated(type);
      if (type_kind(desig) == T_GENERIC && !type_has_ident(desig))
         declare_generic_ops(parent, desig);
   }
   else if (class == GTYPE_FILE) {
      tree_t std = find_std(nametab);
      tree_t read_mode = get_local_decl(nametab, std, ident_new("READ_MODE"), 0);
      assert(read_mode != NULL);

      type_t open_kind   = std_type(std, STD_FILE_OPEN_KIND);
      type_t open_status = std_type(std, STD_FILE_OPEN_STATUS);
      type_t of          = type_designated(type);

      tree_t fo1 = make_generic_box_sub(parent, C_PROCEDURE, "FILE_OPEN", NULL);
      add_port(fo1, "F", type, PORT_INOUT, NULL);
      add_port(fo1, "EXTERNAL_NAME", std_string, PORT_IN, NULL);
      add_port(fo1, "OPEN_KIND", open_kind, PORT_IN, make_ref(read_mode));
      add_interface(parent, fo1, T_GENERIC_DECL);
      insert_name(nametab, fo1, NULL);

      tree_t fo2 = make_generic_box_sub(parent, C_PROCEDURE, "FILE_OPEN", NULL);
      add_port(fo2, "STATUS", open_status, PORT_OUT, NULL);
      add_port(fo2, "F", type, PORT_INOUT, NULL);
      add_port(fo2, "EXTERNAL_NAME", std_string, PORT_IN, NULL);
      add_port(fo2, "OPEN_KIND", open_kind, PORT_IN, make_ref(read_mode));
      add_interface(parent, fo2, T_GENERIC_DECL);
      insert_name(nametab, fo2, NULL);

      tree_t fc = make_generic_box_sub(parent, C_PROCEDURE, "FILE_CLOSE", NULL);
      add_port(fc, "F", type, PORT_INOUT, NULL);
      add_interface(parent, fc, T_GENERIC_DECL);
      insert_name(nametab, fc, NULL);

      tree_t fl = make_generic_box_sub(parent, C_PROCEDURE, "FLUSH", NULL);
      add_port(fl, "F", type, PORT_IN, NULL);
      add_interface(parent, fl, T_GENERIC_DECL);
      insert_name(nametab, fl, NULL);

      tree_t wr = make_generic_box_sub(parent, C_PROCEDURE, "WRITE", NULL);
      add_port(wr, "F", type, PORT_INOUT, NULL);
      add_port(wr, "VALUE", of, PORT_IN, NULL);
      add_interface(parent, wr, T_GENERIC_DECL);
      insert_name(nametab, wr, NULL);

      tree_t ef = make_generic_box_sub(parent, C_FUNCTION, "ENDFILE", std_bool);
      add_port(ef, "F", type, PORT_IN, NULL);
      add_interface(parent, ef, T_GENERIC_DECL);
      insert_name(nametab, ef, NULL);

      if (standard() >= STD_19) {
         tree_t origin_begin =
            get_local_decl(nametab, std, ident_new("FILE_ORIGIN_BEGIN"), 0);
         assert(origin_begin != NULL);

         type_t origin_kind = std_type(std, STD_FILE_ORIGIN_KIND);
         type_t open_state  = std_type(std, STD_FILE_OPEN_STATE);

         tree_t fo3 =
            make_generic_box_sub(parent, C_FUNCTION, "FILE_OPEN", open_status);
         tree_set_flag(fo3, TREE_F_IMPURE);
         add_port(fo3, "F", type, PORT_INOUT, NULL);
         add_port(fo3, "EXTERNAL_NAME", std_string, PORT_IN, NULL);
         add_port(fo3, "OPEN_KIND", open_kind, PORT_IN, make_ref(read_mode));
         add_interface(parent, fo3, T_GENERIC_DECL);
         insert_name(nametab, fo3, NULL);

         tree_t rw =
            make_generic_box_sub(parent, C_PROCEDURE, "FILE_REWIND", NULL);
         add_port(rw, "F", type, PORT_IN, NULL);
         add_interface(parent, rw, T_GENERIC_DECL);
         insert_name(nametab, rw, NULL);

         tree_t sk =
            make_generic_box_sub(parent, C_PROCEDURE, "FILE_SEEK", NULL);
         add_port(sk, "F", type, PORT_IN, NULL);
         add_port(sk, "OFFSET", std_int, PORT_IN, NULL);
         add_port(sk, "ORIGIN", origin_kind, PORT_IN, make_ref(origin_begin));
         add_interface(parent, sk, T_GENERIC_DECL);
         insert_name(nametab, sk, NULL);

         tree_t tr =
            make_generic_box_sub(parent, C_PROCEDURE, "FILE_TRUNCATE", NULL);
         add_port(tr, "F", type, PORT_IN, NULL);
         add_port(tr, "SIZE", std_int, PORT_IN, NULL);
         add_port(tr, "ORIGIN", origin_kind, PORT_IN, make_ref(origin_begin));
         add_interface(parent, tr, T_GENERIC_DECL);
         insert_name(nametab, tr, NULL);

         tree_t st =
            make_generic_box_sub(parent, C_FUNCTION, "FILE_STATE", open_state);
         add_port(st, "F", type, PORT_IN, NULL);
         add_interface(parent, st, T_GENERIC_DECL);
         insert_name(nametab, st, NULL);

         tree_t md =
            make_generic_box_sub(parent, C_FUNCTION, "FILE_MODE", open_kind);
         add_port(md, "F", type, PORT_IN, NULL);
         add_interface(parent, md, T_GENERIC_DECL);
         insert_name(nametab, md, NULL);

         tree_t ps =
            make_generic_box_sub(parent, C_FUNCTION, "FILE_POSITION", std_int);
         add_port(ps, "F", type, PORT_IN, NULL);
         add_port(ps, "ORIGIN", origin_kind, PORT_IN, make_ref(origin_begin));
         add_interface(parent, ps, T_GENERIC_DECL);
         insert_name(nametab, ps, NULL);

         tree_t sz =
            make_generic_box_sub(parent, C_FUNCTION, "FILE_SIZE", std_int);
         add_port(sz, "F", type, PORT_IN, NULL);
         add_interface(parent, sz, T_GENERIC_DECL);
         insert_name(nametab, sz, NULL);

         tree_t cs =
            make_generic_box_sub(parent, C_FUNCTION, "FILE_CANSEEK", std_bool);
         add_port(cs, "F", type, PORT_IN, NULL);
         add_interface(parent, cs, T_GENERIC_DECL);
         insert_name(nametab, cs, NULL);
      }

      if (type_kind(of) == T_GENERIC && !type_has_ident(of))
         declare_generic_ops(parent, of);
   }
   else if (class == GTYPE_ARRAY || class == GTYPE_CONSTRAINED_ARRAY) {
      // Declare predefined operators for any anonymous element or index
      type_t elem = type_elem(type);
      if (type_kind(elem) == T_GENERIC && !type_has_ident(elem))
         declare_generic_ops(parent, elem);

      const int nindex = type_indexes(type);
      if (nindex == 1 && !type_is_protected(elem) && !type_is_file(elem)) {
         add_generic_type_op(parent, 2, type, type, "\"&\"");
         add_generic_type_op2(parent, 2, type, elem, type, "\"&\"");
         add_generic_type_op3(parent, elem, type, type, "\"&\"");
         add_generic_type_op(parent, 2, elem, type, "\"&\"");
      }

      for (int i = 0; i < nindex; i++) {
         type_t index = type_index(type, i);
         if (type_kind(index) == T_GENERIC && !type_has_ident(index))
            declare_generic_ops(parent, index);
      }
   }
}

static bool is_vhdl_infix_op(token_t tok)
{
   return tok == tEQ || tok == tNEQ || tok == tLT || tok == tGT
      || tok == tLE || tok == tGE || tok == tNAND || tok == tNOR
      || tok == tXOR || tok == tXNOR || tok == tMOD || tok == tREM
      || tok == tPLUS || tok == tMINUS || tok == tTIMES || tok == tOVER
      || tok == tPOWER || tok == tMEQ || tok == tMNEQ || tok == tMLT
      || tok == tMLE || tok == tMGT || tok == tMGE;
}

static void add_predef_alias(tree_t t, void *context)
{
   tree_t parent = context;
   assert(is_subprogram(t));

   tree_t a = tree_new(T_ALIAS);
   tree_set_loc(a, CURRENT_LOC);
   tree_set_ident(a, tree_ident(t));
   tree_set_value(a, make_ref(t));
   tree_set_type(a, tree_type(t));
   tree_set_flag(a, TREE_F_PREDEFINED);

   insert_name(nametab, a, NULL);
   tree_add_decl(parent, a);
}

static void convert_universal_bounds(tree_t r)
{
   // LRM 08 section 5.3.2.2: an implicit conversion to the predefined
   // type INTEGER is assumed if the type of both bounds is the type
   // universal_integer

   assert(tree_kind(r) == T_RANGE);

   const range_kind_t kind = tree_subkind(r);
   if (kind != RANGE_TO && kind != RANGE_DOWNTO)
      return;
   else if (!type_is_universal(tree_type(r)))
      return;   // Range has an explicit type mark

   tree_t left = tree_left(r);
   tree_t right = tree_right(r);

   type_t ltype = tree_type(left);
   type_t rtype = tree_type(right);

   type_t uint = std_type(NULL, STD_UNIVERSAL_INTEGER);
   if (!type_eq(ltype, uint) || !type_eq(rtype, uint))
      return;

   type_t std_int = std_type(NULL, STD_INTEGER);
   tree_set_type(r, std_int);

   tree_t lconv = tree_new(T_TYPE_CONV);
   tree_set_loc(lconv, tree_loc(left));
   tree_set_type(lconv, std_int);
   tree_set_value(lconv, left);

   tree_set_left(r, lconv);

   tree_t rconv = tree_new(T_TYPE_CONV);
   tree_set_loc(rconv, tree_loc(right));
   tree_set_type(rconv, std_int);
   tree_set_value(rconv, right);

   tree_set_right(r, rconv);
}

static void find_disconnect_specification(tree_t guard, tree_t target)
{
   tree_t ref = name_to_ref(target);
   if (ref == NULL || !tree_has_ref(ref))
      return;

   tree_t decl = tree_ref(ref);

   // TODO: use insert_spec for this
   ident_t name = ident_sprintf("%s$disconnect", istr(tree_ident(decl)));

   tree_t spec = NULL;
   query_name(nametab, name, &spec);

   if (spec != NULL)
      tree_set_spec(guard, spec);
}

static tree_t find_protected_body(tree_t decl)
{
   assert(tree_kind(decl) == T_PROT_DECL);

   // Attempt to load the package body if available
   tree_t pack = tree_container(decl);
   if (tree_kind(pack) != T_PACKAGE)
      return NULL;

   tree_t du = find_enclosing(nametab, S_DESIGN_UNIT);
   if (du == pack)
      return NULL;   // Avoid referencing old version of current package

   tree_t pack_body;
   if (tree_kind(du) == T_PACK_BODY && tree_primary(du) == pack)
      pack_body = du;
   else if ((pack_body = body_of(pack)) == NULL)
      return NULL;

   ident_t id = tree_ident(decl);
   const int ndecls = tree_decls(pack_body);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(pack_body, i);
      if (tree_kind(d) == T_PROT_BODY && tree_ident(d) == id)
         return d;
   }

   return NULL;
}

static void map_protected_generics(tree_t inst)
{
   // Map the generics of a protected type instance or generic-mapped
   // protected type using its generic map aspect

   const int ngenmaps = tree_genmaps(inst);
   for (int i = 0; i < ngenmaps; i++) {
      tree_t map = tree_genmap(inst, i), g = NULL;

      if (tree_subkind(map) == P_POS) {
         if (tree_pos(map) < tree_generics(inst))
            g = tree_generic(inst, tree_pos(map));
      }
      else {
         tree_t ref = name_to_ref(tree_name(map));
         if (ref != NULL && tree_has_ref(ref))
            g = tree_ref(ref);
      }

      if (g == NULL || tree_kind(g) != T_GENERIC_DECL)
         continue;

      tree_t value = tree_value(map);

      switch (tree_class(g)) {
      case C_TYPE:
         if (type_kind(tree_type(g)) == T_GENERIC)
            map_generic_type(nametab, tree_type(g), tree_type(value));
         break;
      case C_FUNCTION:
      case C_PROCEDURE:
         if (tree_kind(value) == T_REF && tree_has_ref(value)
             && is_subprogram(tree_ref(value)))
            map_generic_subprogram(nametab, g, tree_ref(value));
         break;
      case C_CONSTANT:
         if (tree_kind(value) != T_OPEN)
            map_generic_const(nametab, g, value);
         break;
      default:
         break;
      }
   }
}

static void protected_body_deferred_instantiation(tree_t decl,
                                                  tree_t container)
{
   // LRM 19 section 5.6.4: if the protected type instantiation
   // declaration occurs immediately within an enclosing package
   // declaration, the generic-mapped protected type body occurs at the
   // end of the package body corresponding to the enclosing package
   // declaration

   if (!tree_has_ref(decl))
      return;

   tree_t ref = tree_ref(decl);
   if (tree_kind(ref) != T_PROT_DECL)
      return;   // Body was instantiated with the declaration

   tree_t body = find_protected_body(ref);
   if (body == NULL) {
      diag_t *d = diag_new(DIAG_ERROR, CURRENT_LOC);
      diag_printf(d, "protected type %s cannot be instantiated until its "
                  "body has been analysed", istr(tree_ident(ref)));
      diag_hint(d, tree_loc(decl), "protected type instantiation in package "
                "declarative part");
      diag_hint(d, NULL, "the instantiated protected type body occurs at "
                "the end of the package body corresponding to the "
                "enclosing package declaration");
      diag_lrm(d, STD_19, "5.6.4");
      diag_emit(d);
      return;
   }

   tree_t roots[] = { ref, body };
   ident_t prefixes[] = { type_ident(tree_type(ref)) };
   ident_t dotted = type_ident(tree_type(decl));
   vhdl_protected_instance(roots, 2, dotted, prefixes, 1);

   tree_t inst = roots[0], inst_body = roots[1];

   tree_set_ident(inst, tree_ident(decl));
   tree_set_ref(inst, body);
   tree_set_loc(inst, tree_loc(decl));

   const int ngenmaps = tree_genmaps(decl);
   for (int i = 0; i < ngenmaps; i++) {
      tree_t map = tree_genmap(decl, i);
      assert(tree_subkind(map) == P_POS);
      tree_add_genmap(inst, map);
   }

   map_protected_generics(inst);

   hash_t *gmap = get_generic_map(nametab);
   if (gmap != NULL) {
      vhdl_instance_fixup(inst, gmap);
      vhdl_instance_fixup(inst_body, gmap);
   }

   tree_set_ident(inst_body, tree_ident(decl));
   tree_set_loc(inst_body, tree_loc(decl));
   tree_add_decl(container, inst_body);
   insert_name(nametab, inst_body, NULL);
}

static void package_body_deferred_instantiation(tree_t pack, tree_t container)
{
   // LRM 08 section 4.4: if the subprogram instantiation declaration
   // occurs immediately within an enclosing package declaration, the
   // generic-mapped subprogram body occurs at the end of the package
   // body corresponding to the enclosing package declaration

   assert(standard() >= STD_08);

   const int ndecls = tree_decls(pack);
   for (int i = 0; i < ndecls; i++) {
      tree_t decl = tree_decl(pack, i);

      const tree_kind_t dkind = tree_kind(decl);
      if (dkind == T_PROT_DECL) {
         protected_body_deferred_instantiation(decl, container);
         continue;
      }
      else if (dkind != T_FUNC_INST && dkind != T_PROC_INST)
         continue;
      else if (!tree_has_ref(decl))
         continue;

      tree_t ref = tree_ref(decl);
      if (is_body(ref))
         continue;

      tree_t body = find_subprogram_body(nametab, ref);
      if (body == NULL) {
         diag_t *d = diag_new(DIAG_ERROR, CURRENT_LOC);
         diag_printf(d, "subprogram %pT cannot be instantiated until its "
                     "body has been analysed", tree_type(decl));
         diag_hint(d, tree_loc(decl), "subprogram instantiation in package "
                   "declarative part");
         diag_hint(d, NULL, "the instantiated subprogram body occurs at "
                   "the end of the package body corresponding to the "
                   "enclosing package declaration");
         diag_lrm(d, STD_08, "4.4");
         diag_emit(d);
      }
      else {
         tree_t inst = tree_new(dkind);
         tree_set_ident(inst, tree_ident(decl));
         tree_set_ident2(inst, tree_ident2(decl));
         tree_set_ref(inst, body);

         instantiate_subprogram(nametab, inst, ref, body);

         const int ngenmaps = tree_genmaps(decl);
         for (int i = 0; i < ngenmaps; i++) {
            tree_t map = tree_genmap(decl, i);
            assert(tree_subkind(map) == P_POS);

            tree_add_genmap(inst, map);

            tree_t g = tree_generic(inst, tree_pos(map));
            tree_t value = tree_value(map);

            switch (tree_class(g)) {
            case C_TYPE:
               map_generic_type(nametab, tree_type(g), tree_type(value));
               break;
            case C_FUNCTION:
            case C_PROCEDURE:
               map_generic_subprogram(nametab, g, tree_ref(value));
               break;
            case C_CONSTANT:
               map_generic_const(nametab, g, value);
               break;
            default:
               should_not_reach_here();
            }
         }

         hash_t *gmap = get_generic_map(nametab);
         if (gmap != NULL)
            vhdl_instance_fixup(inst, gmap);

         tree_add_decl(container, inst);
      }
   }
}

static tree_t find_generic_subprogram_body(tree_t inst, tree_t decl)
{
   tree_t body = find_subprogram_body(nametab, decl);

   if (body == NULL) {
      tree_t du = find_enclosing(nametab, S_DESIGN_UNIT);
      if (tree_kind(du) != T_PACKAGE)
         parse_error(CURRENT_LOC, "subprogram %pI cannot be instantiated "
                     "until its body has been analysed", tree_ident(decl));
      else {
         // Will be instantiated at end of package body
         tree_set_ref(inst, decl);
         tree_set_global_flags(inst, TREE_GF_DEFERRED_INST);
      }
   }
   else
      tree_set_ref(inst, body);

   return body;
}

static tree_t uninstantiated_protected(tree_t decl, tree_t *body)
{
   // Return the uninstantiated protected type declaration denoted by
   // DECL, if any, along with its body if that is available

   if (decl == NULL)
      return NULL;
   else if (tree_kind(decl) == T_PROT_BODY && tree_has_primary(decl)) {
      if (!is_uninstantiated_protected(tree_primary(decl)))
         return NULL;

      *body = decl;
      return tree_primary(decl);
   }
   else if (tree_kind(decl) == T_PROT_DECL
            && is_uninstantiated_protected(decl)) {
      *body = find_protected_body(decl);
      return decl;
   }
   else
      return NULL;
}

static void skip_generic_map_aspect(void)
{
   consume(tGENERIC);
   consume(tMAP);
   consume(tLPAREN);

   for (int depth = 1; depth > 0 && peek() != tEOF; ) {
      const token_t tok = peek();
      if (tok == tLPAREN)
         depth++;
      else if (tok == tRPAREN)
         depth--;
      consume(tok);
   }
}

static void remangle_protected_methods(tree_t decl)
{
   // The types of the method parameters may have changed after the
   // generics of a generic-mapped protected type were mapped

   const int ndecls = tree_decls(decl);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(decl, i);
      if (is_subprogram(d) && tree_kind(d) != T_GENERIC_DECL) {
         tree_set_ident2(d, NULL);
         mangle_func(nametab, d);
      }
   }
}

static tree_t instantiate_protected(ident_t id, tree_t decl, tree_t body,
                                    tree_t container, const loc_t *loc)
{
   // Create a protected type instance from the uninstantiated protected
   // type DECL with the generic map aspect that follows, if any

   if (body == NULL) {
      tree_t du = find_enclosing(nametab, S_DESIGN_UNIT);
      if (tree_kind(du) != T_PACKAGE) {
         diag_t *d = diag_new(DIAG_ERROR, loc);
         diag_printf(d, "protected type %s cannot be instantiated until its "
                     "body has been analysed", istr(tree_ident(decl)));
         diag_hint(d, tree_loc(decl), "%s declared here",
                   istr(tree_ident(decl)));
         diag_emit(d);
      }

      else {
         // The body is instantiated at the end of the package body
         // corresponding to the enclosing package declaration
         tree_set_global_flags(du, TREE_GF_DEFERRED_INST);
      }
   }

   tree_t roots[] = { decl, body };
   ident_t prefixes[] = { type_ident(tree_type(decl)) };
   ident_t dotted = ident_prefix(scope_prefix(nametab), id, '.');
   vhdl_protected_instance(roots, body != NULL ? 2 : 1, dotted, prefixes, 1);

   tree_t inst = roots[0], inst_body = body != NULL ? roots[1] : NULL;

   tree_set_ident(inst, id);
   tree_set_ref(inst, body ?: decl);
   tree_set_loc(inst, loc);
   type_set_subkind(tree_type(inst), 0);

   if (peek() == tGENERIC)
      p_generic_map_aspect(inst, inst);

   sem_check(inst, nametab);

   hash_t *map = get_generic_map(nametab);
   if (map != NULL) {
      vhdl_instance_fixup(inst, map);
      if (inst_body != NULL)
         vhdl_instance_fixup(inst_body, map);
   }

   tree_add_decl(container, inst);
   insert_name(nametab, inst, NULL);

   if (inst_body != NULL) {
      tree_set_ident(inst_body, id);
      tree_set_loc(inst_body, loc);
      tree_add_decl(container, inst_body);
      insert_name(nametab, inst_body, NULL);
   }

   return inst;
}

static type_t implicit_protected_instance(type_t type, tree_t decl,
                                          tree_t container, tree_t *alloc)
{
   // LRM 19 sections 6.4.2.4, 5.4.1 and 9.3.7: a subtype indication
   // denoting an uninstantiated protected type may be followed by a
   // generic map aspect which is equivalent to an implicit protected
   // type instantiation declaration

   tree_t body = NULL;
   tree_t uninst = uninstantiated_protected(decl, &body);

   if (uninst == NULL) {
      if (peek() == tGENERIC) {
         if (!type_is_none(type))
            parse_error(CURRENT_LOC, "%s is not an uninstantiated protected "
                        "type", type_pp(type));
         skip_generic_map_aspect();
      }

      return type;
   }
   else if (alloc != NULL) {
      // The object created by an allocator is an instance of the
      // uninstantiated type but the type of the allocator is still the
      // uninstantiated type: a method call through the access value is
      // dispatched to the instance when the call is executed
      tree_t where = find_enclosing(nametab, S_SUBPROGRAM);
      if (where == NULL)
         where = find_enclosing(nametab, S_PROCESS);
      if (where == NULL)
         where = find_enclosing(nametab, S_DECLARATIVE_REGION);

      ident_t id = ident_prefix(tree_ident(uninst), ident_uniq("inst"), '$');
      *alloc = instantiate_protected(id, uninst, body, where, CURRENT_LOC);
      return type;
   }
   else {
      ident_t id = ident_prefix(tree_ident(uninst), ident_uniq("inst"), '$');
      tree_t inst = instantiate_protected(id, uninst, body, container,
                                          CURRENT_LOC);
      return tree_type(inst);
   }
}

static tree_t make_stable_expr(psl_node_t p, tree_t call)
{
   // stable(x) is equivalent to prev(x) = x for a value of any type

   psl_node_t prev = psl_new(P_BUILTIN_FCALL);
   psl_set_subkind(prev, PSL_BUILTIN_PREV);
   psl_set_loc(prev, psl_loc(p));

   const int nops = psl_operands(p);
   for (int i = 0; i < nops; i++)
      psl_add_operand(prev, psl_operand(p, i));

   tree_t cur = psl_tree(psl_operand(p, 0));

   tree_t last = tree_new(T_PSL_FCALL);
   tree_set_psl(last, prev);
   tree_set_loc(last, tree_loc(call));
   tree_set_type(last, tree_type(cur));

   tree_t eq = tree_new(T_FCALL);
   tree_set_ident(eq, well_known(W_OP_EQUAL));
   tree_set_loc(eq, tree_loc(call));
   add_param(eq, last, P_POS, NULL);
   add_param(eq, cur, P_POS, NULL);

   return solve_types(nametab, eq, std_type(NULL, STD_BOOLEAN));
}

static psl_node_t hoist_inner_clock(psl_node_t prop)
{
   // When there is no default clock declaration, an invariance or
   // eventuality operator directly wrapping a clocked property
   // (e.g. "always (P) @ clk", "never {S} @ clk", or
   // "always (P) abort (R) @ clk") is clocked by that inner clock.
   const psl_kind_t kind = psl_kind(prop);
   if (kind != P_ALWAYS && kind != P_NEVER && kind != P_EVENTUALLY)
      return prop;

   psl_node_t inner = hoist_inner_clock(psl_value(prop));
   if (psl_kind(inner) != P_CLOCKED)
      return prop;

   psl_node_t wrap = psl_new(kind);
   if (kind == P_EVENTUALLY)
      psl_set_flag(wrap, psl_flags(prop));
   psl_set_value(wrap, psl_value(inner));
   psl_set_loc(wrap, psl_loc(prop));

   psl_node_t clk = psl_new(P_CLOCKED);
   psl_set_value(clk, wrap);
   if (psl_has_ref(inner))
      psl_set_ref(clk, psl_ref(inner));
   if (psl_has_tree(inner))
      psl_set_tree(clk, psl_tree(inner));
   psl_set_loc(clk, psl_loc(prop));

   return clk;
}

static psl_node_t with_default_clock(psl_node_t prop)
{
   if (psl_kind(prop) == P_CLOCKED)
      return prop;

   psl_node_t def = find_default_clock(nametab);
   if (def == NULL)
      return hoist_inner_clock(prop);

   psl_node_t p = psl_new(P_CLOCKED);
   psl_set_value(p, prop);
   psl_set_ref(p, def);
   psl_set_loc(p, psl_loc(prop));

   return p;
}

////////////////////////////////////////////////////////////////////////////////
// Parser rules

static ident_t p_identifier(void)
{
   // basic_identifier | extended_identifier

   if (consume(tID))
      return state.last_lval.ident;
   else
      return error_marker();
}

static ident_t p_selected_identifier(void)
{
   // identifier { . identifier }

   ident_t id = p_identifier();
   while (optional(tDOT))
      id = ident_prefix(id, p_identifier(), '.');

   return id;
}

static ident_list_t *p_identifier_list(void)
{
   // identifier { , identifier }

   ident_list_t *result = NULL;

   ident_list_push(&result, p_identifier(), state.last_loc);

   while (optional(tCOMMA))
      ident_list_push(&result, p_identifier(), state.last_loc);

   return result;
}

static ident_t p_operator_symbol(void)
{
   // string_literal

   consume(tSTRING);

   tb_downcase(state.last_lval.text);

   ident_t id = ident_sprintf("\"%s\"", tb_get(state.last_lval.text));

   if (!is_operator_symbol(id))
      parse_error(CURRENT_LOC, "%pi is not an operator symbol", id);

   tb_free(state.last_lval.text);
   return id;
}

static void p_library_clause(tree_t unit)
{
   // library logical_name_list ;

   BEGIN("library clause");

   consume(tLIBRARY);

   LOCAL_IDENT_LIST ids = p_identifier_list();

   consume(tSEMI);

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t l = tree_new(T_LIBRARY);
      tree_set_ident(l, it->ident);
      tree_set_loc(l, &(it->loc));

      tree_add_context(unit, l);

      lib_t lib = lib_find(it->ident);
      if (lib == NULL && opt_black_box_allowed(istr(it->ident))) {
         // The units that are instantiated from the library become black
         // boxes: there is nothing in it to find
         lib = lib_tmp(istr(it->ident));
      }

      if (lib == NULL) {
         LOCAL_TEXT_BUF tb = tb_new();
         lib_print_search_paths(tb);

         diag_t *d = diag_new(DIAG_ERROR, CURRENT_LOC);
         diag_printf(d, "library %pI not found", it->ident);
         lib_search_paths_to_diag(d);
         diag_emit(d);
      }
      else
         tree_set_ident2(l, lib_name(lib));

      insert_name(nametab, l, NULL);
   }
}

static void p_use_clause(tree_t unit, add_func_t addf)
{
   // use selected_name { , selected_name } ;

   BEGIN("use clause");

   consume(tUSE);

   do {
      tree_t u = tree_new(T_USE);

      ident_t i1 = p_identifier(), i2 = NULL;
      consume(tDOT);

      do {
         i1 = ident_prefix(i1, i2, '.');

         switch (peek()) {
         case tID:
            i2 = p_identifier();
            break;
         case tSTRING:
            i2 = p_operator_symbol();
            break;
         case tALL:
            consume(tALL);
            i2 = well_known(W_ALL);
            break;
         default:
            expect(tID, tSTRING, tALL);
            i2 = NULL;
            break;
         }
      } while (optional(tDOT));

      tree_set_ident(u, i1);
      tree_set_ident2(u, i2);

      tree_set_loc(u, CURRENT_LOC);
      (*addf)(unit, u);

      tree_t head = resolve_name(nametab, CURRENT_LOC, i1);
      if (head == NULL)
         continue;

      while (tree_kind(head) == T_ALIAS) {
         tree_t value = tree_value(head);
         if (tree_kind(value) == T_REF && tree_has_ref(value))
            head = tree_ref(value);
      }

      const tree_kind_t kind = tree_kind(head);
      if (kind == T_LIBRARY && !tree_has_ident2(head)) {
         // Library declaration had an error
      }
      else if (is_uninstantiated_package(head))
         parse_error(CURRENT_LOC, "cannot use an uninstantiated package");
      else if (kind == T_LIBRARY || kind == T_PACKAGE
               || kind == T_PACK_INST
               || (kind == T_GENERIC_DECL
                   && tree_class(head) == C_PACKAGE)) {
         tree_set_ref(u, head);
         insert_names_from_use(nametab, u);
      }
      else
         parse_error(CURRENT_LOC, "%pI is not a library or %spackage",
                     i1, standard() >= STD_08 ? "instantiated " : "");
   } while (optional(tCOMMA));

   consume(tSEMI);
}

static void p_context_reference(tree_t unit)
{
   // context selected_name { , selected_name } ;

   BEGIN("context reference");

   consume(tCONTEXT);

   do {
      ident_t name = p_selected_identifier();

      tree_t c = tree_new(T_CONTEXT_REF);
      tree_set_ident(c, name);
      tree_set_loc(c, CURRENT_LOC);

      tree_t ctx = resolve_name(nametab, CURRENT_LOC, name);
      if (ctx != NULL && tree_kind(ctx) == T_CONTEXT) {
         insert_names_from_context(nametab, ctx);
         tree_set_ref(c, ctx);
      }
      else if (ctx != NULL)
         parse_error(CURRENT_LOC, "%s%pI is not a context declaration",
                     is_design_unit(ctx) ? "design unit " : "", name);

      tree_add_context(unit, c);
   } while (optional(tCOMMA));

   consume(tSEMI);
}

static void p_context_item(tree_t unit)
{
   // library_clause | use_clause | 2008: context_reference

   BEGIN("context item");

   switch (peek()) {
   case tLIBRARY:
      p_library_clause(unit);
      break;

   case tUSE:
      p_use_clause(unit, tree_add_context);
      break;

   case tCONTEXT:
      p_context_reference(unit);
      break;

   default:
      expect(tLIBRARY, tUSE, tCONTEXT);
   }
}

static void p_context_clause(tree_t unit)
{
   // { context_item }

   BEGIN("context clause");

   const int start_errors = error_count();

   while (scan(tLIBRARY, tUSE, tCONTEXT)) {
      if (peek() == tCONTEXT && peek_nth(3) == tIS)
         break;
      else
         p_context_item(unit);
   }

   // Suppress further errors if there are errors in the context
   if (error_count() > start_errors)
      suppress_errors(nametab);
}

static port_mode_t p_mode(void)
{
   // in | out | inout | buffer | linkage

   switch (one_of(tIN, tOUT, tINOUT, tBUFFER, tLINKAGE)) {
   case tIN:
      return PORT_IN;
   case tOUT:
      return PORT_OUT;
   case tINOUT:
      return PORT_INOUT;
   case tBUFFER:
      return PORT_BUFFER;
   case tLINKAGE:
      return PORT_LINKAGE;
   default:
      return PORT_INVALID;
   }
}

static tree_t p_range(tree_t left)
{
   // attribute_name | simple_expression direction simple_expression

   EXTEND("range");

   tree_t r = tree_new(T_RANGE);
   tree_set_subkind(r, RANGE_ERROR);

   if (is_range_expr(left)) {
      tree_set_subkind(r, RANGE_EXPR);
      tree_set_value(r, left);
      tree_set_loc(r, tree_loc(left));
   }
   else {
      tree_set_left(r, left);

      switch (one_of(tTO, tDOWNTO)) {
      case tTO:
         tree_set_subkind(r, RANGE_TO);
         tree_set_right(r, p_expression());
         break;

      case tDOWNTO:
         tree_set_subkind(r, RANGE_DOWNTO);
         tree_set_right(r, p_expression());
         break;
      }

      tree_set_loc(r, CURRENT_LOC);
   }

   return r;
}

static tree_t p_range_constraint(type_t constraint)
{
   // range range

   BEGIN("range constraint");

   consume(tRANGE);

   tree_t t = tree_new(T_CONSTRAINT);
   tree_set_subkind(t, C_RANGE);

   tree_t expr1 = p_expression();

   switch (peek()) {
   case tTO:
   case tDOWNTO:
      {
         tree_t r = p_range(expr1);
         tree_add_range(t, solve_types(nametab, r, constraint));
      }
      break;
   default:
      {
         tree_t r = tree_new(T_RANGE);
         tree_set_loc(r, tree_loc(expr1));
         tree_set_subkind(r, RANGE_EXPR);
         tree_set_value(r, expr1);

         tree_add_range(t, solve_types(nametab, r, constraint));
      }
   }

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_discrete_range(tree_t head)
{
   // subtype_indication | range

   BEGIN_WITH_HEAD("discrete range", head);

   tree_t expr1 = head ?: p_expression();

   switch (peek()) {
   case tTO:
   case tDOWNTO:
   case tTICK:
      return p_range(expr1);

   case tRANGE:
      {
         expr1 = solve_types(nametab, expr1, NULL);

         const bool is_type =
            tree_kind(expr1) == T_REF
            && tree_has_ref(expr1)
            && is_type_decl(tree_ref(expr1));

         type_t constraint = get_type_or_null(expr1);
         if (constraint == NULL)
            constraint = type_new(T_NONE);   // Checker reports the name
         else if (!is_type && !type_is_none(constraint)) {
            parse_error(tree_loc(expr1), "expected type mark while parsing "
                        "discrete range");
            constraint = type_new(T_NONE);
         }

         consume(tRANGE);

         tree_t left = p_expression();
         tree_t raw;
         if (standard() >= STD_19 && !scan(tTO, tDOWNTO) && !is_range_expr(left)) {
            raw = tree_new(T_RANGE);
            tree_set_loc(raw, tree_loc(left));
            tree_set_subkind(raw, RANGE_EXPR);
            tree_set_value(raw, left);
         }
         else
            raw = p_range(left);

         tree_t r = solve_types(nametab, raw, constraint);
         tree_set_type(r, constraint);
         return r;
      }

   default:
      {
         expr1 = solve_types(nametab, expr1, NULL);

         // The name may denote a design unit or label without a type
         type_t type = get_type_or_null(expr1);

         if (tree_kind(expr1) == T_ATTR_REF)
            return p_range(expr1);   // Special attributes such as 'RANGE
         else if (standard() >= STD_19 && type != NULL
                  && type_is_range_record(type)) {
            tree_t r = tree_new(T_RANGE);
            tree_set_loc(r, tree_loc(expr1));
            tree_set_subkind(r, RANGE_EXPR);
            tree_set_value(r, expr1);
            tree_set_type(r, range_record_bound_type(type));
            return r;
         }
         else if (tree_kind(expr1) == T_REF && tree_has_ref(expr1)) {
            // A type name T may stand in for a discrete range
            // equivalent to T'RANGE
            if (aliased_type_decl(tree_ref(expr1)) != NULL) {
               tree_t tmp = tree_new(T_ATTR_REF);
               tree_set_name(tmp, expr1);
               tree_set_ident(tmp, ident_new("RANGE"));
               tree_set_loc(tmp, tree_loc(expr1));
               tree_set_subkind(tmp, ATTR_RANGE);

               return p_range(tmp);
            }
            else
               parse_error(CURRENT_LOC, "name %pI in discrete range does not "
                           "refer to a type", tree_ident(expr1));
         }
         else if (type != NULL && !type_is_none(type))
            parse_error(CURRENT_LOC, "expecting a discrete range");

         // Not a valid discrete range
         tree_t r = tree_new(T_RANGE);
         tree_set_loc(r, CURRENT_LOC);
         tree_set_subkind(r, RANGE_ERROR);
         return r;
      }
   }
}

static tree_t p_slice_name(tree_t prefix, tree_t head)
{
   // prefix ( discrete_range )

   EXTEND("slice name");

   tree_t t = tree_new(T_ARRAY_SLICE);
   tree_set_value(t, prefix);

   tree_t r = p_discrete_range(head);
   tree_add_range(t, r);

   consume(tRPAREN);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_formal_part(tree_t head, type_t *signature, formal_kind_t kind)
{
   // formal_designator
   //   | name ( formal_designator )
   //   | type_mark ( formal_designator )

   BEGIN_WITH_HEAD("formal part", head);

   // 2019 allows signature for generic formal designator
   if (tree_kind(head) == T_REF && peek() == tLSQUARE) {
      require_std(STD_19, "signature in generic formal designator");
      *signature = p_signature();
      tree_set_loc(head, CURRENT_LOC);
   }

   tree_t name = head;
   if (kind != F_SUBPROGRAM)
      name = solve_types(nametab, name, *signature);

   switch (tree_kind(name)) {
   case T_RECORD_REF:
   case T_ARRAY_REF:
   case T_ARRAY_SLICE:
   case T_TYPE_CONV:
      break;

   case T_FCALL:
      return fcall_to_conv_func(name);

   case T_PROT_FCALL:
      break;

   case T_REF:
      break;

   default:
      parse_error(CURRENT_LOC, "illegal formal designator");
      return error_expr();
   }

   return name;
}

static tree_t p_actual_designator(tree_t head)
{
   // [ inertial ] conditional_expression
   //   | signal_name
   //   | variable_name
   //   | file_name
   //   | subtype_indication
   //   | subprogram_name
   //   | instantiated_package_name
   //   open

   BEGIN_WITH_HEAD("actual designator", head);

   if (head != NULL)
      return p_conditional_expression(head);

   if (optional(tOPEN)) {
      tree_t t = tree_new(T_OPEN);
      tree_set_loc(t, CURRENT_LOC);
      return t;
   }

   if (optional(tINERTIAL)) {
      require_std(STD_08, "inertial in actual designator");

      tree_t expr = p_expression();

      tree_t w = tree_new(T_INERTIAL);
      tree_set_ident(w, get_implicit_label(w, nametab));
      tree_set_loc(w, CURRENT_LOC);
      tree_set_value(w, expr);

      return w;
   }

   return p_conditional_expression(NULL);
}

static tree_t synth_attr_wrapper(tree_t actual, type_t constraint)
{
   // LRM 08 section 6.5.7.2: a predefined function attribute (such as
   // T'IMAGE, T'SUCC, T'POS, T'RIGHTOF, etc.) may be associated with a
   // formal generic function. Synthesize a wrapper T_FUNC_BODY in the
   // enclosing declarative region.

   tree_t prefix = tree_name(actual);
   type_t ptype = get_type_or_null(prefix);
   if (ptype == NULL || type_is_none(ptype))
      return actual;

   type_t param_type = NULL, res_type = NULL;
   bool has_param = true, impure = false;

   const attr_kind_t attr = tree_subkind(actual);
   switch (attr) {
   case ATTR_IMAGE:
      param_type = ptype;
      res_type = std_type(NULL, STD_STRING);
      break;
   case ATTR_VALUE:
      param_type = std_type(NULL, STD_STRING);
      res_type = ptype;
      break;
   case ATTR_SUCC:
   case ATTR_PRED:
   case ATTR_LEFTOF:
   case ATTR_RIGHTOF:
      param_type = ptype;
      res_type = ptype;
      break;
   case ATTR_POS:
      param_type = ptype;
      if (constraint != NULL && type_kind(constraint) == T_SIGNATURE
          && type_has_result(constraint)) {
         type_t r = type_result(constraint);
         type_t mapped = get_generic_type_map(nametab, r);
         if (mapped != NULL)
            r = mapped;
         if (type_is_integer(r))
            res_type = r;
      }
      if (res_type == NULL)
         res_type = std_type(NULL, STD_INTEGER);
      break;
   case ATTR_VAL:
      if (constraint != NULL && type_kind(constraint) == T_SIGNATURE
          && type_params(constraint) == 1) {
         type_t p = type_param(constraint, 0);
         type_t mapped = get_generic_type_map(nametab, p);
         if (mapped != NULL)
            p = mapped;
         if (type_is_integer(p))
            param_type = p;
      }
      if (param_type == NULL)
         param_type = std_type(NULL, STD_INTEGER);
      res_type = ptype;
      break;
   case ATTR_EVENT:
   case ATTR_ACTIVE:
   case ATTR_DRIVING:
      has_param = false;
      impure = true;
      res_type = std_type(NULL, STD_BOOLEAN);
      break;
   case ATTR_LAST_EVENT:
   case ATTR_LAST_ACTIVE:
      has_param = false;
      impure = true;
      res_type = std_type(NULL, STD_TIME);
      break;
   case ATTR_LAST_VALUE:
   case ATTR_DRIVING_VALUE:
      has_param = false;
      impure = true;
      res_type = ptype;
      break;
   default:
      return actual;
   }

   tree_t container = find_enclosing(nametab, S_SUBPROGRAM);
   if (container == NULL)
      container = find_enclosing(nametab, S_PROCESS);
   if (container == NULL)
      container = find_enclosing(nametab, S_CONCURRENT_BLOCK);
   if (container == NULL)
      container = find_enclosing(nametab, S_DESIGN_UNIT);
   if (container == NULL || tree_kind(container) == T_PACKAGE)
      return actual;

   ident_t id = ident_uniq("$attr_fn");

   tree_t fn = tree_new(T_FUNC_BODY);
   tree_set_loc(fn, tree_loc(actual));
   tree_set_ident(fn, id);
   tree_set_subkind(fn, S_USER);
   if (impure)
      tree_set_flag(fn, TREE_F_IMPURE);

   type_t ftype = type_new(T_SIGNATURE);
   type_set_ident(ftype, id);
   type_set_result(ftype, res_type);

   tree_t aref = tree_new(T_ATTR_REF);
   tree_set_loc(aref, tree_loc(actual));
   tree_set_ident(aref, tree_ident(actual));
   tree_set_subkind(aref, attr);
   tree_set_name(aref, prefix);

   if (has_param) {
      tree_t p = tree_new(T_PARAM_DECL);
      tree_set_loc(p, tree_loc(actual));
      tree_set_ident(p, ident_new("X"));
      tree_set_class(p, C_CONSTANT);
      tree_set_subkind(p, PORT_IN);
      tree_set_type(p, param_type);
      tree_add_port(fn, p);
      type_add_param(ftype, param_type);

      tree_t arg = tree_new(T_PARAM);
      tree_set_loc(arg, tree_loc(actual));
      tree_set_subkind(arg, P_POS);
      tree_set_pos(arg, 0);
      tree_set_value(arg, make_ref(p));
      tree_add_param(aref, arg);
   }

   tree_set_type(fn, ftype);
   mangle_func(nametab, fn);

   aref = solve_types(nametab, aref, res_type);

   tree_t ret = tree_new(T_RETURN);
   tree_set_loc(ret, tree_loc(actual));
   tree_set_value(ret, aref);
   tree_set_type(ret, res_type);
   tree_add_stmt(fn, ret);

   push_scope(nametab);
   scope_set_subprogram(nametab, fn);
   sem_check(ret, nametab);
   sem_check(fn, nametab);
   pop_scope(nametab);

   tree_add_decl(container, fn);

   tree_t ref = make_ref(fn);
   tree_set_loc(ref, tree_loc(actual));
   return ref;
}

static tree_t p_actual_part(class_t class, type_t constraint, tree_t head,
                            formal_kind_t kind)
{
   // actual_designator
   //   | function_name ( actual_designator )
   //   | type_mark ( actual_designator )

   BEGIN_WITH_HEAD("actual part", head);

   const bool looking_at_name = scan(tID, tSTRING);

   if (class == C_TYPE) {
      type_t type;
      if (head == NULL)
         type = p_subtype_indication();
      else
         type = p_type_mark(head);

      tree_t ref = tree_new(T_TYPE_REF);
      tree_set_ident(ref, type_ident(type));
      tree_set_type(ref, type);
      tree_set_loc(ref, CURRENT_LOC);
      return ref;
   }
   else if ((class == C_FUNCTION || class == C_PROCEDURE)
            && head == NULL && looking_at_name)
      head = p_name(N_SUBPROGRAM);

   tree_t actual = p_actual_designator(head);
   if (kind != F_SUBPROGRAM)
      actual = solve_types(nametab, actual, constraint);

   if (kind == F_GENERIC_MAP && class == C_FUNCTION
       && tree_kind(actual) == T_ATTR_REF && tree_params(actual) == 0)
      actual = synth_attr_wrapper(actual, constraint);

   const bool could_be_conversion =
      (head != NULL || looking_at_name) && tree_kind(actual) == T_FCALL;

   if (could_be_conversion)
      return fcall_to_conv_func(actual);

   return actual;
}

static bool is_formal_part_ahead(void)
{
   // True if the association element starting at the current token has
   // a formal part

   int depth = 0;
   for (int n = 1; n < TOKENQ_SIZE - 2; n++) {
      switch (peek_nth(n)) {
      case tLPAREN:
         depth++;
         break;
      case tRPAREN:
         if (--depth < 0)
            return false;
         break;
      case tCOMMA:
         if (depth == 0)
            return false;
         break;
      case tASSOC:
         if (depth == 0)
            return true;
         break;
      case tSEMI:
      case tEOF:
         return false;
      default:
         break;
      }
   }

   return false;
}

static bool is_signature_attribute_ahead(void)
{
   // True if the current token starts a signature followed by a tick

   if (peek() != tLSQUARE)
      return false;

   for (int n = 2; n < TOKENQ_SIZE - 2; n++) {
      switch (peek_nth(n)) {
      case tRSQUARE:
         return peek_nth(n + 1) == tTICK;
      case tSEMI:
      case tEOF:
         return false;
      default:
         break;
      }
   }

   return false;
}

static bool is_signature_formal_ahead(void)
{
   // True if the current token starts a signature that is followed by
   // the association arrow, as opposed to an attribute name whose prefix
   // is an overloaded enumeration literal or subprogram with a signature

   if (peek() != tLSQUARE)
      return false;

   for (int n = 2; n < TOKENQ_SIZE - 2; n++) {
      switch (peek_nth(n)) {
      case tRSQUARE:
         return peek_nth(n + 1) == tASSOC;
      case tSEMI:
      case tEOF:
         return false;
      default:
         break;
      }
   }

   return false;
}

static tree_t p_onebit_actual(tree_t formal)
{
   // The actual of a generic for a one bit Verilog parameter may be a
   // character literal of type bit or std_logic, optionally qualified,
   // which is converted to the integer 0 or 1

   int n = 1;
   if (peek() == tID && peek_nth(2) == tTICK && peek_nth(3) == tLPAREN
       && peek_nth(5) == tRPAREN)
      n = 4;
   else if (peek() != tID)
      return NULL;

   if (peek_nth(n) != tID)
      return NULL;
   else if (n == 1 && peek_nth(2) != tCOMMA && peek_nth(2) != tRPAREN)
      return NULL;

   int pos = (state.tokenq_tail + n - 1) & (TOKENQ_SIZE - 1);
   ident_t lit = state.tokenq[pos].lval.ident;
   const char *str = istr(lit);
   if (str[0] != '\'' || str[1] == '\0' || str[2] != '\'' || str[3] != '\0')
      return NULL;

   if (n == 4) {
      pos = state.tokenq_tail & (TOKENQ_SIZE - 1);
      const char *mark = istr(state.tokenq[pos].lval.ident);
      if (strcasecmp(mark, "bit") != 0 && strcasecmp(mark, "std_logic") != 0
          && strcasecmp(mark, "std_ulogic") != 0)
         return NULL;
   }

   int value;
   switch (str[1]) {
   case '0': case 'L': value = 0; break;
   case '1': case 'H': value = 1; break;
   default:
      value = -1;
      break;
   }

   for (int i = 0; i < (n == 4 ? 5 : 1); i++)
      consume(peek());

   tree_t lit_tree = tree_new(T_LITERAL);
   tree_set_loc(lit_tree, CURRENT_LOC);
   tree_set_subkind(lit_tree, L_INT);
   tree_set_type(lit_tree, std_type(NULL, STD_INTEGER));
   tree_set_ival(lit_tree, value < 0 ? 0 : value);

   if (value < 0)
      parse_error(CURRENT_LOC, "value %s cannot be converted to the one bit "
                  "Verilog parameter %pI", str, tree_ident(formal));

   return lit_tree;
}

static tree_t p_association_element(tree_t unit, int pos, tree_t formal,
                                    formal_kind_t kind)
{
   // [ formal_part => ] actual_part

   BEGIN("association element");

   tree_t p = tree_new(T_PARAM);

   bool named = false;
   tree_t head = NULL;
   type_t type = NULL;
   class_t class = C_DEFAULT;
   if (formal != NULL) {
      class = tree_class(formal);
      type = get_type_or_null(formal);
   }

   const token_t tok1 = peek(), tok2 = peek_nth(2);
   const bool maybe_named =
      (class != C_TYPE && tok1 == tID)
      || (tok1 == tSTRING && tok2 == tLPAREN)
      || tok2 == tASSOC;

   if (maybe_named) {
      // A conversion function or type conversion in a formal part names
      // the formal as its argument which is not visible here
      const bool suppress = kind == F_SUBPROGRAM && tok1 == tID
         && tok2 == tLPAREN && is_formal_part_ahead();
      const bool old_error = suppress ? suppress_formal_errors(nametab, true)
         : false;

      head = p_name(0);

      if (suppress)
         suppress_formal_errors(nametab, old_error);

      if (scan(tASSOC) || is_signature_formal_ahead()) {
         push_scope_for_formals(nametab, kind, unit);

         type_t signature = NULL;
         tree_t name = p_formal_part(head, &signature, kind);
         head = NULL;

         if (signature != NULL && kind != F_GENERIC_MAP)
            parse_error(tree_loc(name), "a signature is only allowed in a "
                        "generic formal designator");

         pop_scope(nametab);

         consume(tASSOC);

         tree_t ref = name_to_ref(name);
         if (kind != F_SUBPROGRAM && ref != NULL && tree_has_ref(ref)) {
            formal = tree_ref(ref);
            class = class_of(formal);
         }
         else {
            formal = NULL;
            class = C_DEFAULT;
         }

         type = get_type_or_null(name);

         tree_set_subkind(p, P_NAMED);
         tree_set_name(p, name);

         named = true;
      }
   }

   if (!named) {
      tree_set_subkind(p, P_POS);
      tree_set_pos(p, pos);
   }

   if (unit == NULL && kind != F_SUBPROGRAM) {
      // The unit being instantiated is missing so there are no formals:
      // a named formal may have resolved to an unrelated object in an
      // outer scope.  Give the actual the error type to avoid cascading
      // errors.
      formal = NULL;
      class = C_DEFAULT;
      type = type_new(T_NONE);
   }

   tree_t value = NULL;
   if (kind == F_GENERIC_MAP && formal != NULL && onebit_generics != NULL
       && hset_contains(onebit_generics, formal))
      value = p_onebit_actual(formal);

   if (value == NULL)
      value = p_actual_part(class, type, head, kind);

   // Make the mapped type available immediately as it may be used in
   // later actuals
   if (class == C_TYPE && type != NULL)
      map_generic_type(nametab, type, tree_type(value));

   tree_set_value(p, value);
   tree_set_loc(p, CURRENT_LOC);
   return p;
}

static void infer_anonymous_type(tree_t map, tree_t unit, tree_t elem,
                                 formal_kind_t kind)
{
   // LRM 19 section 6.5.7.1: the actual for the implicit generic type
   // of a port or generic with an anonymous type is the subtype of the
   // actual associated with that port or generic

   tree_t port = NULL;
   if (tree_subkind(elem) == P_POS) {
      const int pos = tree_pos(elem);
      if (kind == F_PORT_MAP && pos < tree_ports(unit))
         port = tree_port(unit, pos);
      else if (kind == F_GENERIC_MAP && pos < tree_generics(unit))
         port = tree_generic(unit, pos);
   }
   else {
      tree_t name = tree_name(elem);
      if (tree_kind(name) == T_REF && tree_has_ref(name))
         port = tree_ref(name);
   }

   if (port == NULL)
      return;
   else if (tree_kind(port) == T_GENERIC_DECL) {
      if (tree_class(port) != C_CONSTANT)
         return;
   }
   else if (tree_kind(port) != T_PORT_DECL)
      return;

   type_t ftype = tree_type(port);
   if (type_kind(ftype) != T_GENERIC || type_has_ident(ftype))
      return;

   const int ngenerics = tree_generics(unit);
   int gpos = 0;
   for (; gpos < ngenerics; gpos++) {
      if (tree_type(tree_generic(unit, gpos)) == ftype)
         break;
   }

   if (gpos == ngenerics)
      return;

   const int ngenmaps = tree_genmaps(map);
   for (int i = 0; i < ngenmaps; i++) {
      tree_t m = tree_genmap(map, i);
      if (tree_subkind(m) == P_POS && tree_pos(m) == gpos)
         return;   // Already mapped by an earlier port
   }

   tree_t value = tree_value(elem);
   if (tree_kind(value) == T_OPEN || !tree_has_type(value))
      return;

   type_t atype = tree_type(value);
   if (type_is_none(atype))
      return;
   else if (type_is_universal(atype)) {
      parse_error(tree_loc(value), "the subtype of the actual for %s %s "
                  "with an anonymous type cannot be determined",
                  kind == F_PORT_MAP ? "port" : "generic",
                  istr(tree_ident(port)));
      return;
   }

   map_generic_type(nametab, ftype, atype);

   tree_t tref = tree_new(T_TYPE_REF);
   tree_set_ident(tref, type_ident(atype));
   tree_set_type(tref, atype);
   tree_set_loc(tref, tree_loc(value));

   tree_t g = tree_new(T_PARAM);
   tree_set_loc(g, tree_loc(value));
   tree_set_subkind(g, P_POS);
   tree_set_pos(g, gpos);
   tree_set_value(g, tref);

   tree_add_genmap(map, g);
}

static tree_t black_box_comp;   // Component being inferred from a port map
static tree_t black_box_decl;   // Visible component declaration of that name

static tree_t p_black_box_component(tree_t inst)
{
   // With --black-box-missing the instantiation of an entity that cannot be
   // found is a component of that name whose ports and generics are those
   // of the association lists, which are added to as the lists are parsed

   ident_t full = ident_until(tree_ident2(inst), '-');

   if (query_name(nametab, full, NULL) != 0)
      return NULL;   // Found: the usual error is for another reason

   ident_t lib = ident_until(full, '.');
   if (!opt_black_box_allowed(istr(lib == full ? well_known(W_WORK) : lib)))
      return NULL;

   tree_t comp = tree_new(T_COMPONENT);
   tree_set_ident(comp, ident_from(full, '.') ?: full);
   tree_set_loc(comp, CURRENT_LOC);
   return comp;
}

static bool is_black_box_actual_signal(tree_t value, port_mode_t *mode)
{
   // Direction of the formal that an actual can be connected to
   *mode = PORT_IN;

   if (tree_kind(value) != T_REF || !tree_has_ref(value))
      return false;

   tree_t decl = tree_ref(value);
   switch (tree_kind(decl)) {
   case T_SIGNAL_DECL:
      *mode = PORT_INOUT;
      return true;
   case T_PORT_DECL:
      switch (tree_subkind(decl)) {
      case PORT_OUT:    *mode = PORT_OUT; break;
      case PORT_BUFFER: *mode = PORT_BUFFER; break;
      case PORT_INOUT:  *mode = PORT_INOUT; break;
      default:          *mode = PORT_IN; break;
      }
      return true;
   default:
      return false;
   }
}

static tree_t p_inferred_association(tree_t comp, int pos, formal_kind_t kind)
{
   // [ formal_name => ] actual: the formal is declared by its first use

   BEGIN("association element");

   tree_t p = tree_new(T_PARAM);

   ident_t name = NULL;
   const bool named = peek() == tID && peek_nth(2) == tASSOC;
   if (named) {
      name = p_identifier();
      consume(tASSOC);
   }
   else
      name = ident_sprintf("%c%d", kind == F_PORT_MAP ? 'P' : 'G', pos);

   // A component of the same name which is visible declares the type of
   // each generic
   type_t decl_type = NULL;
   if (kind == F_GENERIC_MAP && black_box_decl != NULL) {
      const int ngenerics = tree_generics(black_box_decl);
      for (int i = 0; i < ngenerics && decl_type == NULL; i++) {
         tree_t g = tree_generic(black_box_decl, i);
         if (tree_ident(g) == name || (i == pos && !named))
            decl_type = tree_type(g);
      }
   }

   // The width of an open port is not known: it is one bit
   const bool open = peek() == tOPEN;
   tree_t value;
   if (open) {
      consume(tOPEN);
      value = tree_new(T_OPEN);
      tree_set_loc(value, CURRENT_LOC);
      tree_set_type(value, std_type(NULL, STD_BIT));
   }
   else {
      // A character literal can only be told from std_ulogic and bit by its
      // context: guess the type that is the most likely
      type_t guess = NULL;
      if (kind == F_PORT_MAP) {
         guess = lib_find(ident_new("IEEE")) != NULL
            ? ieee_type(IEEE_STD_LOGIC) : std_type(NULL, STD_BIT);
      }

      if (decl_type != NULL)
         guess = decl_type;

      value = p_actual_part(C_DEFAULT, guess, NULL, kind);
   }

   type_t type = tree_kind(value) == T_OPEN || !tree_has_type(value)
      ? NULL : tree_type(value);

   if (decl_type != NULL && type != NULL && !type_is_none(type))
      type = decl_type;

   if (type != NULL && type_is_universal(type)) {
      type = std_type(NULL, type_is_real(type) ? STD_REAL : STD_INTEGER);
      tree_t conv = tree_new(T_TYPE_CONV);
      tree_set_loc(conv, tree_loc(value));
      tree_set_type(conv, type);
      tree_set_value(conv, value);
      value = conv;
   }

   if (kind == F_PORT_MAP && open)
      type = std_type(NULL, STD_BIT);

   if (kind == F_PORT_MAP && type != NULL && !type_is_none(type)) {
      tree_t port = tree_new(T_PORT_DECL);
      tree_set_ident(port, name);
      tree_set_loc(port, tree_loc(value));
      tree_set_class(port, C_SIGNAL);
      tree_set_type(port, type);
      tree_set_flag(port, TREE_F_BLACK_BOX);

      port_mode_t mode;
      is_black_box_actual_signal(value, &mode);
      if (open)
         mode = PORT_OUT;
      tree_set_subkind(port, mode);

      tree_add_port(comp, port);

      tree_t ref = make_ref(port);
      tree_set_subkind(p, P_NAMED);
      tree_set_name(p, ref);
   }
   else if (kind == F_GENERIC_MAP && type != NULL && !type_is_none(type)
            && (type_is_scalar(type) || type_is_array(type)
                || type_is_record(type))) {
      tree_t g = tree_new(T_GENERIC_DECL);
      tree_set_ident(g, name);
      tree_set_loc(g, tree_loc(value));
      tree_set_class(g, C_CONSTANT);
      tree_set_type(g, type);
      tree_set_subkind(g, PORT_IN);
      tree_set_flag(g, TREE_F_BLACK_BOX);

      tree_add_generic(comp, g);

      tree_set_subkind(p, P_NAMED);
      tree_set_name(p, make_ref(g));
   }
   else {
      // Of a type that cannot be inferred: not part of the box and not
      // associated with a formal of the other elements by position
      return NULL;
   }

   tree_set_value(p, value);
   tree_set_loc(p, CURRENT_LOC);
   return p;
}

static void p_port_association_list(tree_t map, tree_t unit)
{
   // association_element { , association_element }

   BEGIN("association list");

   const int nports = unit == NULL ? 0 : tree_ports(unit);

   int pos = 0;
   do {
      tree_t p = pos < nports ? tree_port(unit, pos) : NULL;
      tree_t elem = unit != NULL && unit == black_box_comp
         ? p_inferred_association(unit, pos++, F_PORT_MAP)
         : p_association_element(unit, pos++, p, F_PORT_MAP);
      if (elem == NULL)
         continue;

      tree_add_param(map, elem);

      if (standard() >= STD_19 && unit != NULL && tree_generics(unit) > 0)
         infer_anonymous_type(map, unit, elem, F_PORT_MAP);
   } while (optional(tCOMMA));
}

static void p_generic_association_list(tree_t map, tree_t unit)
{
   // association_element { , association_element }

   BEGIN("association list");

   const int ngenerics = unit == NULL ? 0 : tree_generics(unit);

   int pos = 0;
   do {
      while (pos < ngenerics
             && (tree_flags(tree_generic(unit, pos)) & TREE_F_PREDEFINED))
         pos++;

      tree_t g = pos < ngenerics ? tree_generic(unit, pos) : NULL;
      tree_t elem = unit != NULL && unit == black_box_comp
         ? p_inferred_association(unit, pos++, F_GENERIC_MAP)
         : p_association_element(unit, pos++, g, F_GENERIC_MAP);
      if (elem == NULL)
         continue;

      tree_add_genmap(map, elem);

      if (standard() >= STD_19 && unit != NULL)
         infer_anonymous_type(map, unit, elem, F_GENERIC_MAP);
   } while (optional(tCOMMA));
}

static void p_parameter_association_list(tree_t call)
{
   // association_element { , association_element }

   BEGIN("association list");

   int pos = 0;
   do {
      tree_t elem = p_association_element(NULL, pos++, NULL, F_SUBPROGRAM);
      tree_add_param(call, elem);
   } while (optional(tCOMMA));
}

static void p_actual_parameter_part(tree_t call)
{
   // association_list

   BEGIN("actual parameter part");

   p_parameter_association_list(call);
}

static void p_parameter_map_aspect(tree_t call)
{
   // [ parameter map ] ( parameter_association_list )

   BEGIN("actual parameter part");

   consume(tPARAMETER);
   consume(tMAP);

   require_std(STD_19, "parameter map aspect");

   consume(tLPAREN);

   p_parameter_association_list(call);

   consume(tRPAREN);
}

static bool is_slice_of_call(void)
{
   // True if the parenthesised list after a function name is a single
   // discrete range which slices the result of a call with no arguments

   int depth = 1;
   for (int n = 2; n < TOKENQ_SIZE - 2; n++) {
      switch (peek_nth(n)) {
      case tLPAREN:
         depth++;
         break;
      case tRPAREN:
         if (--depth == 0)
            return false;
         break;
      case tTO:
      case tDOWNTO:
         if (depth == 1)
            return true;
         break;
      case tCOMMA:
      case tASSOC:
         if (depth == 1)
            return false;
         break;
      case tSEMI:
      case tEOF:
         return false;
      default:
         break;
      }
   }

   return false;
}

static tree_t p_function_call(ident_t id, tree_t prefix)
{
   // name [ ( actual_parameter_part ) ]
   // 2019: name [ generic_map_aspect] [ parameter_map_aspect ]

   EXTEND("function call");

   tree_t call;
   if (prefix != NULL) {
      call = tree_new(T_PROT_FCALL);
      tree_set_ident(call, id);
      tree_set_name(call, prefix);
   }
   else {
      call = tree_new(T_FCALL);
      tree_set_ident(call, id);
   }

   if (peek() == tGENERIC) {
      tree_t inst = tree_new(T_FUNC_INST);
      tree_set_ident(inst, ident_prefix(id, ident_uniq("inst"), '$'));

      tree_t ref = tree_new(T_REF);
      tree_set_ident(ref, id);
      tree_set_loc(ref, CURRENT_LOC);

      tree_t decl = resolve_uninstantiated_subprogram(nametab, ref, NULL);
      if (decl != NULL) {
         tree_t body = find_generic_subprogram_body(inst, decl);
         instantiate_subprogram(nametab, inst, decl, body);
      }
      else {
         // Create a dummy subprogram type to avoid later errors
         type_t type = type_new(T_SIGNATURE);
         type_set_ident(type, id);
         type_set_result(type, type_new(T_NONE));

         tree_set_type(inst, type);
      }

      p_generic_map_aspect(inst, inst);

      require_std(STD_19, "generic map on function call");

      tree_set_loc(inst, CURRENT_LOC);
      sem_check(inst, nametab);

      hash_t *map = get_generic_map(nametab);
      if (map != NULL)
         vhdl_instance_fixup(inst, map);

      tree_set_ref(call, inst);

      mangle_func(nametab, inst);

      tree_t container = find_enclosing(nametab, S_DECLARATIVE_REGION);
      tree_add_decl(container, inst);
   }

   if (peek() == tPARAMETER)
      p_parameter_map_aspect(call);
   else if (peek() == tLPAREN && (standard() >= STD_08 || relaxed_rules())
            && is_slice_of_call()) {
      consume(tLPAREN);
      tree_t head = p_expression();
      tree_set_loc(call, CURRENT_LOC);
      return p_slice_name(call, head);
   }
   else if (optional(tLPAREN)) {
      p_actual_parameter_part(call);
      consume(tRPAREN);
   }

   tree_set_loc(call, CURRENT_LOC);
   return could_be_slice_name(call);
}

static tree_t p_attribute_name(tree_t prefix)
{
   // prefix [ signature ] ' attribute_designator [ ( expression ) ]

   EXTEND("attribute name");

   if (peek() == tLSQUARE) {
      type_t signature = p_signature();
      prefix = solve_types(nametab, prefix, signature);
   }

   consume(tTICK);

   attr_kind_t kind;
   ident_t id;
   switch (peek()) {
   case tRANGE:
      consume(tRANGE);
      id = ident_new("RANGE");
      kind = ATTR_RANGE;
      break;
   case tREVRANGE:
      consume(tREVRANGE);
      id = ident_new("REVERSE_RANGE");
      kind = ATTR_REVERSE_RANGE;
      break;
   case tSUBTYPE:
      consume(tSUBTYPE);
      require_std(STD_08, "subtype attribute");
      id = ident_new("SUBTYPE");
      kind = ATTR_SUBTYPE;
      break;
   case tRECORD:
      consume(tRECORD);
      require_std(STD_19, "record attribute");
      id = ident_new("RECORD");
      kind = ATTR_RECORD;
      break;
   case tSIGNAL:
      consume(tSIGNAL);
      require_std(STD_19, "signal attribute");
      id = ident_new("SIGNAL");
      kind = ATTR_SIGNAL;
      break;
   case tSTABLE:
      consume(tSTABLE);
      id = ident_new("STABLE");
      kind = ATTR_STABLE;
      break;
   case tID:
      id = p_identifier();
      kind = parse_predefined_attr(id);
      break;
   default:
      one_of(tRANGE, tREVRANGE, tID, tSUBTYPE, tRECORD, tSIGNAL);
      kind = ATTR_USER;
      id = error_marker();
   }

   tree_t t = tree_new(T_ATTR_REF);
   tree_set_name(t, prefix);

   tree_set_ident(t, id);
   tree_set_subkind(t, kind);
   tree_set_loc(t, CURRENT_LOC);

   if (attribute_has_param(kind) && optional(tLPAREN)) {
      add_param(t, p_expression(), P_POS, NULL);
      consume(tRPAREN);
      tree_set_loc(t, CURRENT_LOC);
   }

   if (is_type_attribute(kind)) {
      tree_set_name(t, (prefix = solve_types(nametab, prefix, NULL)));
      tree_set_type(t, apply_type_attribute(t));
   }
   else if (kind == ATTR_DELAYED || kind == ATTR_TRANSACTION
            || kind == ATTR_STABLE || kind == ATTR_QUIET)
      implicit_signal_attribute(t);

   return t;
}

static tree_t p_selected_name(tree_t prefix, name_mask_t *mask)
{
   // prefix . suffix

   EXTEND("selected name");

   consume(tDOT);
   *mask = 0;

   ident_t suffix = NULL;
   switch (peek()) {
   case tID:
      suffix = p_identifier();
      break;

   case tSTRING:
      suffix = p_operator_symbol();
      break;

   case tALL:
      {
         consume(tALL);

         tree_t all = tree_new(T_ALL);
         tree_set_loc(all, CURRENT_LOC);
         tree_set_value(all, prefix);
         *mask |= N_OBJECT;
         return all;
      }

   default:
      expect(tID, tSTRING, tALL);
      *mask |= N_ERROR;
      return prefix;
   }

   tree_t rref = tree_new(T_RECORD_REF);
   tree_set_value(rref, prefix);
   tree_set_ident(rref, suffix);
   tree_set_loc(rref, CURRENT_LOC);
   *mask |= N_OBJECT;
   return rref;
}

static tree_t p_indexed_name(tree_t prefix, tree_t head)
{
   // prefix ( expression { , expression } )

   EXTEND("indexed name");

   tree_t t = tree_new(T_ARRAY_REF);
   tree_set_value(t, prefix);

   do {
      tree_t index = head ?: p_expression();
      head = NULL;

      if (peek() == tASSOC) {
         // This is actually a subprogram call
         consume(tASSOC);
         add_param(t, p_expression(), P_NAMED, index);
      }
      else
         add_param(t, index, P_POS, NULL);
   } while (optional(tCOMMA));

   consume(tRPAREN);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_type_conversion(tree_t prefix)
{
   // type_conversion ::= type_mark ( expression )

   EXTEND("type conversion");

   consume(tLPAREN);

   type_t type = NULL;
   if (tree_kind(prefix) == T_ATTR_REF)
      type = tree_type(prefix);
   else {
      assert(tree_kind(prefix) == T_REF);
      tree_t tdecl = resolve_name(nametab, CURRENT_LOC, tree_ident(prefix));
      if (tdecl == NULL)
         type = type_new(T_NONE);
      else {
         tdecl = aliased_type_decl(tdecl);
         assert(tdecl);   // Call to this is guarded by N_TYPE mask
         type = tree_type(tdecl);
      }
   }

   tree_t value = p_expression();

   tree_t conv = tree_new(T_TYPE_CONV);
   tree_set_type(conv, type);
   tree_set_value(conv, value);

   consume(tRPAREN);

   tree_set_loc(conv, CURRENT_LOC);
   return conv;
}

static void p_partial_pathname(tree_t name)
{
   // { pathname_element . } object_simple_name

   BEGIN("partial pathname");

   do {
      tree_t pe = tree_new(T_PATH_ELT);
      tree_set_ident(pe, p_identifier());

      if (optional(tLPAREN)) {
         tree_t expr = solve_types(nametab, p_expression(), NULL);

         tree_set_subkind(pe, PE_GENERATE);
         tree_set_value(pe, expr);
         consume(tRPAREN);
         tree_set_loc(pe, CURRENT_LOC);
      }
      else {
         tree_set_subkind(pe, PE_SIMPLE);
         tree_set_loc(pe, &state.last_loc);
      }

      tree_add_part(name, pe);
   } while (optional(tDOT));
}

static void p_package_pathname(tree_t name)
{
   // @ library_logical_name . package_simple_name . { package_simple_name . }
   //       object_simple_name

   BEGIN("package pathname");

   consume(tAT);

   tree_t pe = tree_new(T_PATH_ELT);
   tree_set_subkind(pe, PE_LIBRARY);
   tree_set_ident(pe, p_identifier());
   tree_set_loc(pe, CURRENT_LOC);

   tree_add_part(name, pe);

   consume(tDOT);

   p_partial_pathname(name);
}

static void p_absolute_pathname(tree_t name)
{
   // . partial_pathname

   BEGIN("absolute pathname");

   consume(tDOT);

   tree_t pe = tree_new(T_PATH_ELT);
   tree_set_subkind(pe, PE_ABSOLUTE);
   tree_set_loc(pe, CURRENT_LOC);

   tree_add_part(name, pe);

   p_partial_pathname(name);
}

static void p_relative_pathname(tree_t name)
{
   // { ^ . } partial_pathname

   BEGIN("relative pathname");

   tree_t pe = tree_new(T_PATH_ELT);
   tree_set_subkind(pe, PE_RELATIVE);

   tree_add_part(name, pe);

   while (peek() == tCARET) {
      consume(tCARET);
      consume(tDOT);

      tree_t pe = tree_new(T_PATH_ELT);
      tree_set_loc(pe, CURRENT_LOC);
      tree_set_subkind(pe, PE_CARET);

      tree_add_part(name, pe);
   }

   p_partial_pathname(name);
}

static void p_external_pathname(tree_t name)
{
   // package_pathname | absolute_pathname | relative_pathname

   BEGIN("external pathname");

   switch (peek()) {
   case tDOT:
      p_absolute_pathname(name);
      break;
   case tCARET:
   case tID:
      p_relative_pathname(name);
      break;
   case tAT:
      p_package_pathname(name);
      break;
   default:
      {
         one_of(tDOT, tCARET, tID, tAT);

         // The checker expects an object simple name as the last part
         tree_t pe = tree_new(T_PATH_ELT);
         tree_set_subkind(pe, PE_SIMPLE);
         tree_set_ident(pe, error_marker());
         tree_set_loc(pe, CURRENT_LOC);

         tree_add_part(name, pe);
      }
   }
}

static tree_t p_external_name(void)
{
   // << constant external_pathname : subtype_indication >>
   //   | << signal external_pathname : subtype_indication >>
   //   | << variable external_pathname : subtype_indication >>

   BEGIN("external name");

   consume(tLTLT);

   require_std(STD_08, "external names");

   tree_t t = tree_new(T_EXTERNAL_NAME);

   switch (one_of(tCONSTANT, tSIGNAL, tVARIABLE)) {
   case tSIGNAL:   tree_set_class(t, C_SIGNAL); break;
   case tCONSTANT: tree_set_class(t, C_CONSTANT); break;
   case tVARIABLE: tree_set_class(t, C_VARIABLE); break;
   }

   p_external_pathname(t);

   consume(tCOLON);

   tree_set_type(t, p_subtype_indication());

   consume(tGTGT);

   tree_set_global_flags(t, TREE_GF_EXTERNAL_NAME);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_name(name_mask_t stop_mask)
{
   // simple_name | operator_symbol | selected_name | indexed_name
   //   | slice_name | attribute_name | 2008: external_name

   BEGIN("name");

   name_mask_t mask;
   tree_t prefix;
   token_t first = peek();
   switch (first) {
   case tSTRING:
   case tID:
      {
         ident_t id;
         if (first == tSTRING)
            id = p_operator_symbol();
         else
            id = p_identifier();

         tree_t decl = NULL;
         mask = query_name(nametab, id, &decl);

         prefix = tree_new(T_REF);
         tree_set_ident(prefix, id);
         tree_set_loc(prefix, CURRENT_LOC);
         tree_set_ref(prefix, decl);
      }
      break;
   case tLTLT:
      prefix = p_external_name();
      mask = N_OBJECT;
      break;
   default:
      {
         expect(tSTRING, tID);

         tree_t dummy = tree_new(T_REF);
         tree_set_loc(dummy, CURRENT_LOC);
         tree_set_ident(dummy, error_marker());
         tree_set_type(dummy, type_new(T_NONE));
         return dummy;
      }
   }

   for (;;) {
      switch (peek()) {
      case tLPAREN:
         break;

      case tDOT:
         prefix = p_selected_name(prefix, &mask);
         continue;

      case tLSQUARE:
         // Attribute name with a signature in the prefix
         if (!is_signature_attribute_ahead())
            return prefix;
         prefix = p_attribute_name(prefix);
         mask = is_type_attribute(tree_subkind(prefix)) ? N_TYPE : N_OBJECT;
         continue;

      case tTICK:
         if (peek_nth(2) == tLPAREN) {
            if (mask & stop_mask)
               return prefix;
            else {
               prefix = p_qualified_expression(prefix);
               mask = N_OBJECT;
            }
         }
         else {
            prefix = p_attribute_name(prefix);
            mask = is_type_attribute(tree_subkind(prefix)) ? N_TYPE : N_OBJECT;
         }
         continue;

      case tPARAMETER:
      case tGENERIC:
         if ((mask & stop_mask) || !(mask & N_SUBPROGRAM))
            return prefix;
         else {
            prefix = p_function_call(tree_ident(prefix), NULL);
            mask = N_OBJECT;
            continue;
         }

      default:
         return prefix;
      }

      // Prefix could either be an array to be indexed or sliced, a
      // subprogram to be called, or a type conversion.

      if (mask & stop_mask)
         return prefix;

      const tree_kind_t prefix_kind = tree_kind(prefix);

      if (mask & N_TYPE) {
         // Type conversion
         prefix = p_type_conversion(prefix);
         mask = N_OBJECT;
         continue;
      }
      else if ((mask & N_SUBPROGRAM) && prefix_kind == T_REF) {
         // Function call
         prefix = p_function_call(tree_ident(prefix), NULL);
         mask = N_OBJECT;
         continue;
      }
      else if (!(mask & N_OBJECT) && prefix_kind == T_PROT_REF) {
         // Protected function call
         prefix = p_function_call(tree_ident(prefix), tree_value(prefix));
         mask = N_OBJECT;
         continue;
      }

      // Must be a slice or index name: we have to parse up to the first
      // expression to know which

      consume(tLPAREN);

      tree_t head = p_expression();

      if (scan(tDOWNTO, tTO) || is_range_expr(head))
         prefix = p_slice_name(prefix, head);
      else
         prefix = p_indexed_name(prefix, head);
   }
}

static type_t p_type_mark_with_decl(tree_t head, tree_t *pdecl)
{
   // name

   BEGIN_WITH_HEAD("type mark", head);

   name_mask_t mask = 0;
   tree_t prefix;
   if (head == NULL) {
      ident_t id = p_identifier();
      tree_t decl = NULL;
      mask = query_name(nametab, id, &decl);

      prefix = tree_new(T_REF);
      tree_set_ident(prefix, id);
      tree_set_loc(prefix, &state.last_loc);
      tree_set_ref(prefix, decl);
   }
   else
      prefix = head;

   for (;;) {
      const token_t tok = peek();
      if (tok == tDOT)
         prefix = p_selected_name(prefix, &mask);
      else if (tok == tTICK && peek_nth(2) != tLPAREN)
         prefix = p_attribute_name(prefix);
      else if (tok == tLPAREN) {
         // We have to decide whether what follows is a constraint or
         // part of an indexed name as in X(Y)'subtype: only choose the
         // latter if current prefix cannot be interpreted as a type mark
         prefix = solve_types(nametab, prefix, NULL);

         type_t type = get_type_or_null(prefix);
         if (type == NULL)
            break;
         else if (type_is_none(type))
            return type;

         if (tree_kind(prefix) == T_REF && tree_has_ref(prefix)) {
            tree_t decl = aliased_type_decl(tree_ref(prefix));
            if (decl != NULL)
               return tree_type(decl);
         }

         consume(tLPAREN);

         tree_t head = p_expression();

         if (scan(tDOWNTO, tTO) || is_range_expr(head))
            prefix = p_slice_name(prefix, head);
         else
            prefix = p_indexed_name(prefix, head);
      }
      else
         break;
   }

   tree_t name = solve_types(nametab, prefix, NULL);

   type_t type = get_type_or_null(name);
   if (type != NULL && type_is_none(type))
      return type;

   const tree_kind_t namek = tree_kind(name);
   if (namek == T_ATTR_REF && is_type_attribute(tree_subkind(name)))
      return type;

   tree_t decl = NULL;
   if (namek == T_REF && tree_has_ref(name))
      decl = aliased_type_decl(tree_ref(name));

   if (decl == NULL) {
      const char *class = class_str(class_of(name));
      diag_t *d = diag_new(DIAG_ERROR, CURRENT_LOC);
      if (namek == T_REF) {
         diag_printf(d, "type mark %pI does not denote a type or a subtype",
                     tree_ident(name));
         diag_hint(d, CURRENT_LOC, "%pI is a %s name", tree_ident(name), class);
      }
      else {
         diag_printf(d, "type mark does not denote a type or a subtype");
         diag_hint(d, CURRENT_LOC, "this is a %s name", class);
      }
      diag_emit(d);
      return type_new(T_NONE);
   }

   if (pdecl != NULL)
      *pdecl = decl;

   return tree_type(decl);
}

static type_t p_type_mark(tree_t head)
{
   return p_type_mark_with_decl(head, NULL);
}

static tree_t p_index_constraint(type_t base)
{
   // ( discrete_range { , discrete_range } )

   BEGIN("index constraint");

   consume(tLPAREN);

   int n = 0;
   tree_t t = tree_new(T_CONSTRAINT);
   tree_set_subkind(t, C_INDEX);
   do {
      type_t index_type = base ? index_type_of(base, n++) : NULL;
      tree_t r = solve_types(nametab, p_discrete_range(NULL), index_type);
      tree_add_range(t, r);
   } while (optional(tCOMMA));

   consume(tRPAREN);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static type_t p_element_constraint(type_t base)
{
   // array_constraint | record_constraint

   BEGIN("element constraint");

   type_t sub = type_new(T_SUBTYPE);
   if (is_anonymous_subtype(base)) {
      type_set_base(sub, type_base(base));
      if (type_has_constraint(base))
         type_set_constraint(sub, type_constraint(base));
      if (type_has_elem(base))
         type_set_elem(sub, type_elem(base));
   }
   else
      type_set_base(sub, base);

   if (type_is_record(base)) {
      type_set_constraint(sub, p_record_constraint(base));

      if (type_is_unconstrained(sub) && is_anonymous_subtype(base))
         sub = merge_constraints(sub, base);
   }
   else
      p_array_constraint(sub, base);

   return sub;
}

static void p_array_constraint(type_t type, type_t base)
{
   // index_constraint [ array_element_constraint ]
   //   | ( open ) [ array_element_constraint ]

   BEGIN("array constraint");

   if (peek_nth(2) == tOPEN) {
      consume(tLPAREN);
      consume(tOPEN);
      consume(tRPAREN);

      if (!type_is_array(base) && !type_is_none(base))
         parse_error(CURRENT_LOC, "open array constraint cannot be used "
                     "with non-array type %pT", type);
   }
   else {
      tree_t c = p_index_constraint(base);

      if (type_has_constraint(type)) {
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(c));
         diag_printf(d, "array element is already constrained");
         diag_hint(d, tree_loc(type_constraint(type)),
                   "location of existing constraint");
         diag_emit(d);
      }
      else
         type_set_constraint(type, c);
   }

   if (peek() != tLPAREN)
      return;

   // Base type may not actually be an array due to earlier errors
   type_t elem = base;
   if (type_is_array(base))
      elem = type_elem(base);

   type_set_elem(type, p_element_constraint(elem));
}

static tree_t p_record_element_constraint(type_t base)
{
   // simple_name element_constraint

   BEGIN("record element constraint");

   ident_t id = p_identifier();

   // Base type may not actually be a record due to earlier errors
   tree_t decl = NULL;
   if (type_is_record(base))
      decl = resolve_field_name(nametab, &state.last_loc, id, base);

   type_t ftype;
   if (decl != NULL) {
      assert(tree_kind(decl) == T_FIELD_DECL);

      tree_t cons = type_constraint_for_field(base, decl);
      ftype = cons ? tree_type(cons) : tree_type(decl);
   }
   else
      ftype = type_new(T_NONE);

   tree_t elem = tree_new(T_ELEM_CONSTRAINT);
   tree_set_ident(elem, id);
   tree_set_ref(elem, decl);

   type_t sub = p_element_constraint(ftype);

   tree_set_type(elem, sub);
   tree_set_loc(elem, CURRENT_LOC);
   return elem;
}

static tree_t p_record_constraint(type_t base)
{
   // ( record_element_constraint { , record_element_constraint } )

   BEGIN("record constraint");

   consume(tLPAREN);

   tree_t c = tree_new(T_CONSTRAINT);
   tree_set_subkind(c, C_RECORD);

   do {
      tree_add_range(c, p_record_element_constraint(base));
   } while (optional(tCOMMA));

   consume(tRPAREN);

   tree_set_loc(c, CURRENT_LOC);
   return c;
}

static void p_constraint(type_t type)
{
   // range_constraint | index_constraint
   // 2008: range_constraint | array_constraint | record_constraint

   BEGIN("constraint");

   assert(type_kind(type) == T_SUBTYPE);
   type_t base = type_base(type);

   switch (peek()) {
   case tRANGE:
      type_set_constraint(type, p_range_constraint(base));
      break;

   case tLPAREN:
      if (standard() < STD_08)
         type_set_constraint(type, p_index_constraint(base));
      else if (type_is_record(base))
         type_set_constraint(type, p_record_constraint(base));
      else if (type_is_access(base) && type_is_record(type_designated(base)))
         type_set_constraint(type, p_record_constraint(type_designated(base)));
      else if (type_is_access(base) && type_is_array(type_designated(base)))
         p_array_constraint(type, type_designated(base));
      else
         p_array_constraint(type, base);
      break;

   default:
      one_of(tRANGE, tLPAREN);
   }
}

static tree_t p_element_resolution(void)
{
   // array_element_resolution | record_resolution

   BEGIN("element resolution");

   tree_t t = tree_new(T_ELEM_RESOLUTION);

   do {
      tree_t a = tree_new(T_ASSOC);
      if (peek() == tID && (peek_nth(2) == tID || peek_nth(2) == tLPAREN)) {
         ident_t field = p_identifier();
         tree_t ref = tree_new(T_REF);
         tree_set_ident(ref, field);
         tree_set_loc(ref, &state.last_loc);
         tree_set_subkind(a, A_NAMED);
         tree_set_name(a, ref);
      }
      else
         tree_set_subkind(a, A_POS);

      tree_set_value(a, p_resolution_indication());
      tree_set_loc(a, CURRENT_LOC);

      tree_add_assoc(t, a);
   } while (optional(tCOMMA));

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_resolution_indication(void)
{
   // resolution_function_name | 2008: ( element_resolution )

   BEGIN("resolution indication");

   if (peek() == tID || standard() < STD_08)
      return p_name(N_SUBPROGRAM);
   else {
      one_of(tLPAREN, tID);
      tree_t rname = p_element_resolution();
      consume(tRPAREN);
      return rname;
   }
}

static type_t p_subtype_indication_with_decl(tree_t *pdecl)
{
   // [ name ] type_mark [ constraint ]

   BEGIN("subtype indication");

   bool made_subtype = false;
   type_t type = NULL;
   tree_t rname = NULL;

   if (peek() == tLPAREN)
      rname = p_resolution_indication();
   else {
      // Handle ambiguity between resolution function name and type mark
      ident_t id = p_identifier();
      tree_t decl = NULL;
      name_mask_t mask = query_name(nametab, id, &decl);

      tree_t prefix = tree_new(T_REF);
      tree_set_ident(prefix, id);
      tree_set_loc(prefix, &state.last_loc);
      tree_set_ref(prefix, decl);

      while (peek() == tDOT)
         prefix = p_selected_name(prefix, &mask);

      if (peek() == tID)
         rname = prefix;
      else
         type = p_type_mark_with_decl(prefix, pdecl);
   }

   if (rname != NULL) {
      type_t base = p_type_mark(NULL);

      type = type_new(T_SUBTYPE);
      type_set_base(type, base);
      made_subtype = true;

      type_set_resolution(type, resolve_resolution(nametab, rname, type));
   }

   if (type == NULL)
      type = p_type_mark(NULL);

   if (scan(tRANGE, tLPAREN)) {
      if (!made_subtype) {
         type_t sub = type_new(T_SUBTYPE);
         type_set_base(sub, type);

         type = sub;
      }

      p_constraint(type);

      if (pdecl != NULL)
         *pdecl = NULL;
   }

   return type;
}

static type_t p_subtype_indication(void)
{
   return p_subtype_indication_with_decl(NULL);
}

static tree_t p_abstract_literal(void)
{
   // decimal_literal | based_literal

   BEGIN("abstract literal");

   tree_t t = tree_new(T_LITERAL);

   switch (one_of(tINT, tREAL)) {
   case tINT:
      tree_set_subkind(t, L_INT);
      tree_set_ival(t, state.last_lval.i64);
      break;

   case tREAL:
      tree_set_subkind(t, L_REAL);
      tree_set_dval(t, state.last_lval.real);
      break;
   }

   tree_set_loc(t, CURRENT_LOC);

   // LRM 08 section 15.3: a separator is required between an abstract
   // literal and an adjacent reserved word
   switch (peek()) {
   case tMOD: case tREM: case tAND: case tOR: case tXOR: case tNAND:
   case tNOR: case tXNOR: case tTO: case tDOWNTO: case tTHEN: case tLOOP:
   case tSLL: case tSRL: case tSLA: case tSRA: case tROL: case tROR:
   case tAFTER: case tGENERATE: case tELSE: case tELSIF: case tWHEN:
   case tIS: case tUNITS: case tOF:
      {
         const loc_t *next = &(state.tokenq[state.tokenq_tail].loc);
         const loc_t *last = &state.last_loc;
         if (next->first_line == last->first_line + last->line_delta
             && next->first_column == last->first_column
                + last->column_delta + 1)
         {
            diag_t *d = pedantic_diag(next);
            if (d != NULL) {
               diag_printf(d, "a separator is required between an abstract "
                           "literal and the reserved word %s",
                           token_str(peek()));
               diag_lrm(d, STD_08, "15.3");
               diag_emit(d);
            }
         }
      }
      break;
   default:
      break;
   }

   return t;
}

static tree_t p_physical_literal(void)
{
   // [ abstract_literal ] name

   BEGIN("physical literal");

   tree_t mult;
   if (scan(tINT, tREAL))
      mult = p_abstract_literal();
   else {
      mult = tree_new(T_LITERAL);
      tree_set_ival(mult, 1);
   }

   ident_t ident = p_identifier();

   tree_set_subkind(mult, L_PHYSICAL);
   tree_set_loc(mult, CURRENT_LOC);
   tree_set_ident(mult, ident);
   tree_set_type(mult, NULL);

   return mult;
}

static tree_t p_numeric_literal(void)
{
   // abstract_literal | physical_literal

   BEGIN("numeric literal");

   if (peek_nth(2) == tID)
      return p_physical_literal();
   else
      return p_abstract_literal();
}

static tree_t p_string_literal(void)
{
   // string_literal

   BEGIN("string literal");

   consume(tSTRING);

   tree_t t = tree_new(T_STRING);
   tree_set_loc(t, CURRENT_LOC);

   for (const char *p = tb_get(state.last_lval.text); *p != '\0'; p++) {
      const char ch[] = { '\'', *p, '\'', '\0' };
      tree_t ref = tree_new(T_REF);
      tree_set_loc(ref, CURRENT_LOC);
      tree_set_ident(ref, ident_new(ch));
      tree_add_char(t, ref);
   }

   tb_free(state.last_lval.text);
   return t;
}

static tree_t p_literal(void)
{
   // numeric_literal | enumeration_literal | string_literal
   // | bit_string_literal | null

   BEGIN("literal");

   switch (peek()) {
   case tNULL:
      {
         consume(tNULL);

         tree_t t = tree_new(T_LITERAL);
         tree_set_loc(t, CURRENT_LOC);
         tree_set_subkind(t, L_NULL);
         return t;
      }

   case tINT:
   case tREAL:
      return p_numeric_literal();

   case tSTRING:
      return p_string_literal();

   case tBITSTRING:
      {
         consume(tBITSTRING);

         tree_t t = bit_string_to_literal(state.last_lval.str, CURRENT_LOC);
         free(state.last_lval.str);
         return t;
      }

   default:
      expect(tNULL, tINT, tREAL);
      return error_expr();
   }
}

static void p_agg_choice(tree_t parent, tree_t head, type_t constraint)
{
   // simple_expression | discrete_range | simple_name | others

   BEGIN("choice");

   // TODO: replace with p_choice

   tree_t t = tree_new(T_ASSOC);

   if (head == NULL && optional(tOTHERS))
      tree_set_subkind(t, A_OTHERS);
   else {
      tree_t name = head ?: p_expression();
      const tree_kind_t name_kind = tree_kind(name);

      bool is_range = false;

      if (scan(tDOWNTO, tTO, tRANGE, tREVRANGE))
         is_range = true;
      else if (constraint != NULL && name_kind == T_REF && tree_has_ref(name))
         is_range = is_type_decl(tree_ref(name));
      else if (name_kind == T_ATTR_REF) {
         const attr_kind_t attr = tree_subkind(name);
         is_range = attr == ATTR_RANGE || attr == ATTR_REVERSE_RANGE;
      }

      if (is_range) {
         tree_t choice = p_discrete_range(name);
         if (constraint != NULL)
            choice = solve_types(nametab, choice, constraint);

         tree_set_subkind(t, A_RANGE);
         tree_add_range(t, choice);
      }
      else {
         tree_t choice = name;
         if (constraint != NULL)
            choice = solve_types(nametab, choice, constraint);

         tree_set_subkind(t, A_NAMED);
         tree_set_name(t, choice);
      }
   }

   tree_set_loc(t, CURRENT_LOC);
   tree_add_assoc(parent, t);
}

static void p_agg_choices(tree_t parent, tree_t head, type_t constraint)
{
   // choices ::= choice { | choice }

   BEGIN("choices");

   // TODO: replace with p_choice

   p_agg_choice(parent, head, constraint);

   while (optional(tBAR))
      p_agg_choice(parent, NULL, constraint);
}

static tree_t p_choice(tree_t head, type_t constraint)
{
   // simple_expression | discrete_range | simple_name | others

   BEGIN("choice");

   tree_t t = tree_new(T_CHOICE);

   if (head == NULL && optional(tOTHERS)) {
      tree_set_loc(t, CURRENT_LOC);
      return t;
   }

   tree_t name = head ?: p_expression();
   const tree_kind_t name_kind = tree_kind(name);

   bool is_range = false;

   if (scan(tDOWNTO, tTO, tRANGE, tREVRANGE))
      is_range = true;
   else if (constraint != NULL && name_kind == T_REF && tree_has_ref(name))
      is_range = is_type_decl(tree_ref(name));
   else if (name_kind == T_ATTR_REF) {
      const attr_kind_t attr = tree_subkind(name);
      is_range = attr == ATTR_RANGE || attr == ATTR_REVERSE_RANGE;
   }

   if (constraint != NULL) {
      if (is_range) {
         tree_t r = p_discrete_range(name);
         tree_add_range(t, solve_types(nametab, r, constraint));
      }
      else
         tree_set_name(t, solve_types(nametab, name, constraint));
   }
   else if (is_range)
      tree_add_range(t, p_discrete_range(name));
   else
      tree_set_name(t, name);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static void p_choices(tree_t parent, tree_t head, type_t constraint)
{
   // choices ::= choice { | choice }

   BEGIN("choices");

   do {
      tree_add_choice(parent, p_choice(head, constraint));
      head = NULL;
   } while (optional(tBAR));
}

static void p_element_association(tree_t agg, tree_t head)
{
   // [ choices => ] expression

   BEGIN("element association");

   if (head == NULL && peek() != tOTHERS)
      head = p_expression();

   const int nstart = tree_assocs(agg);

   if (scan(tBAR, tASSOC, tTO, tDOWNTO, tOTHERS)) {
      p_agg_choices(agg, head, NULL);

      consume(tASSOC);

      tree_t value = p_expression();
      const int nassocs = tree_assocs(agg);
      for (int i = nstart; i < nassocs; i++) {
         tree_t a = tree_assoc(agg, i);
         tree_set_value(a, value);
         tree_set_loc(a, CURRENT_LOC);
      }
   }
   else {
      tree_t t = tree_new(T_ASSOC);
      tree_set_subkind(t, A_POS);
      tree_set_value(t, head ?: p_expression());
      tree_set_loc(t, CURRENT_LOC);
      tree_set_pos(t, nstart);

      tree_add_assoc(agg, t);
   }
}

static tree_t p_aggregate(void)
{
   // ( element_association { , element_association } )

   BEGIN("aggregate");

   tree_t t = tree_new(T_AGGREGATE);

   consume(tLPAREN);

   do {
      p_element_association(t, NULL);
   } while (optional(tCOMMA));

   consume(tRPAREN);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t make_boolean_operand(tree_t expr)
{
   // Before VHDL-2008 there is no condition conversion and a PSL Boolean
   // may have type BIT or STD_ULOGIC

   expr = solve_psl_condition(nametab, expr);

   type_t type = tree_type(expr);
   if (type_is_none(type) || type_eq(type, std_type(NULL, STD_BOOLEAN)))
      return expr;

   int pos;
   if (type_eq(type, std_type(NULL, STD_BIT)))
      pos = 1;
   else if (type_eq(type, ieee_type(IEEE_STD_ULOGIC)))
      pos = 3;
   else {
      error_at(tree_loc(expr), "expression must be a PSL Boolean but have "
               "type %pT", type);
      tree_set_type(expr, type_new(T_NONE));
      return expr;
   }

   tree_t one = make_ref(type_enum_literal(type_base_recur(type), pos));
   tree_set_loc(one, tree_loc(expr));

   tree_t eq = tree_new(T_FCALL);
   tree_set_ident(eq, well_known(W_OP_EQUAL));
   tree_set_loc(eq, tree_loc(expr));
   add_param(eq, expr, P_POS, NULL);
   add_param(eq, one, P_POS, NULL);

   return solve_types(nametab, eq, std_type(NULL, STD_BOOLEAN));
}

static tree_t make_implication_tree(tree_t lhs, tree_t rhs, bool iff,
                                    const loc_t *loc)
{
   // b1 -> b2 is (not b1) or b2 and b1 <-> b2 is b1 = b2 where the
   // operands are PSL Booleans (IEEE Std 1850-2010 section 5.2.2)

   tree_t left = make_boolean_operand(lhs);
   tree_t right = make_boolean_operand(rhs);

   tree_t result = tree_new(T_FCALL);
   tree_set_loc(result, loc);

   if (iff) {
      tree_set_ident(result, well_known(W_OP_EQUAL));
      add_param(result, left, P_POS, NULL);
      add_param(result, right, P_POS, NULL);
   }
   else {
      tree_t not = tree_new(T_FCALL);
      tree_set_ident(not, well_known(W_OP_NOT));
      tree_set_loc(not, loc);
      add_param(not, left, P_POS, NULL);

      tree_set_ident(result, well_known(W_OP_OR));
      add_param(result, not, P_POS, NULL);
      add_param(result, right, P_POS, NULL);
   }

   return solve_types(nametab, result, std_type(NULL, STD_BOOLEAN));
}

static tree_t p_psl_boolean_implication(tree_t lhs)
{
   // Boolean -> Boolean | Boolean <-> Boolean

   const token_t tok = one_of(tIFIMPL, tIFFIMPL);

   tree_t rhs = p_expression();
   if (scan(tIFIMPL, tIFFIMPL))
      rhs = p_psl_boolean_implication(rhs);

   return make_implication_tree(lhs, rhs, tok == tIFFIMPL, CURRENT_LOC);
}

static tree_t p_aggregate_or_expression(void)
{
   // aggregate | expression

   BEGIN("aggregate or expression");

   if (peek_nth(2) == tOTHERS)
      return p_aggregate();

   consume(tLPAREN);

   tree_t head = p_expression();

   if (scan(tIFIMPL, tIFFIMPL))
      head = p_psl_boolean_implication(head);

   switch (peek()) {
   case tRPAREN:
      consume(tRPAREN);
      return head;

   case tWHEN:
      // VHDL-2019 conditional expression as a parenthesised primary
      {
         consume(tWHEN);
         tree_t value = p_conditional_tail(head);
         consume(tRPAREN);
         return value;
      }

   case tASSOC:
   case tCOMMA:
   case tTO:
   case tDOWNTO:
   case tBAR:
      {
         tree_t t = tree_new(T_AGGREGATE);

         p_element_association(t, head);
         while (optional(tCOMMA))
            p_element_association(t, NULL);

         consume(tRPAREN);

         tree_set_loc(t, CURRENT_LOC);
         return t;
      }

   default:
      expect(tRPAREN, tASSOC, tCOMMA, tTO, tDOWNTO, tBAR);
      parse_skip_close(&state);
      return head;
   }
}

static tree_t p_qualified_expression(tree_t prefix)
{
   // type_mark ' ( expression ) | type_mark ' aggregate

   EXTEND("qualified expression");

   type_t type = p_type_mark(prefix);

   tree_t qual = tree_new(T_QUALIFIED);
   tree_set_type(qual, type);
   tree_set_ident(qual, type_ident(type));

   consume(tTICK);

   tree_t value = p_aggregate_or_expression();
   tree_set_value(qual, type_is_unconstrained(type)
                  ? solve_types(nametab, value, type)
                  : solve_known_subtype(nametab, value, qual));

   tree_set_loc(qual, CURRENT_LOC);
   return qual;
}

static tree_t p_allocator(void)
{
   // new subtype_indication | new qualified_expression

   BEGIN("allocator");

   consume(tNEW);

   tree_t new = tree_new(T_NEW);

   tree_t value, inst = NULL;
   if (peek_nth(2) == tTICK && peek_nth(3) == tLPAREN)
      value = p_qualified_expression(NULL);
   else {
      tree_t decl = NULL;
      type_t type = p_subtype_indication_with_decl(&decl);

      if (standard() >= STD_19)
         type = implicit_protected_instance(type, decl, NULL, &inst);

      value = tree_new(T_QUALIFIED);
      tree_set_type(value, type);
      tree_set_loc(value, CURRENT_LOC);
   }

   tree_set_value(new, value);
   tree_set_loc(new, CURRENT_LOC);

   if (inst != NULL)
      tree_set_ref(new, inst);

   return new;
}

static tree_t p_primary(tree_t head)
{
   // name | literal | aggregate | function_call | qualified_expression
   //   | type_conversion | allocator | ( expression ) |
   //   | PSL: Built_In_Function_Call

   BEGIN("primary");

   assert(head == NULL);

   switch (peek()) {
   case tLPAREN:
      return p_aggregate_or_expression();

   case tINT:
   case tREAL:
   case tNULL:
   case tBITSTRING:
      return p_literal();

   case tSTRING:
      if (peek_nth(2) != tLPAREN && peek_nth(2) != tDOT)
         return p_literal();
      // Fall-through
   case tID:
      {
         tree_t expr = p_name(0);
         if (peek() == tLSQUARE)
            return p_attribute_name(expr);
         else if (tree_kind(expr) == T_PROT_REF)
            return p_function_call(tree_ident(expr), tree_value(expr));
         else
            return expr;
      }

   case tLTLT:
      return p_name(N_SUBPROGRAM);

   case tNEW:
      return p_allocator();

   case tPREV:
   case tPSLNEXT:
   case tROSE:
   case tFELL:
   case tENDED:
   case tSTABLE:
   case tNONDET:
   case tNONDETV:
      {
         psl_node_t p = p_psl_builtin_function_call();
         psl_check(p, nametab);

         tree_t t = tree_new(T_PSL_FCALL);
         tree_set_psl(t, p);
         tree_set_loc(t, CURRENT_LOC);

         if (psl_subkind(p) == PSL_BUILTIN_STABLE)
            return make_stable_expr(p, t);

         return t;
      }

   default:
      expect(tLPAREN, tINT, tREAL, tNULL, tID, tSTRING, tBITSTRING, tNEW);
      return error_expr();
   }
}

static ident_t p_logical_operator(void)
{
   switch (one_of(tAND, tOR, tNAND, tNOR, tXOR, tXNOR)) {
   case tAND:
      return well_known(W_OP_AND);
   case tOR:
      return well_known(W_OP_OR);
   case tNAND:
      return well_known(W_OP_NAND);
   case tNOR:
      return well_known(W_OP_NOR);
   case tXOR:
      return well_known(W_OP_XOR);
   case tXNOR:
      return well_known(W_OP_XNOR);
   default:
      return error_marker();
   }
}

static tree_t p_unary_expression(tree_t head)
{
   // primary | abs primary | not primary | unary_logical_operator primary

   BEGIN("unary expression");

   if (head != NULL)
      return head;    // Injected from mis-parsed PSL property

   ident_t op = NULL;
   switch (peek()) {
   case tNOT:
      consume(tNOT);
      op = well_known(W_OP_NOT);
      break;

   case tABS:
      consume(tABS);
      op = well_known(W_OP_ABS);
      break;

   case tAND:
   case tOR:
   case tNAND:
   case tNOR:
   case tXOR:
   case tXNOR:
      require_std(STD_08, "unary logical operators");
      op = p_logical_operator();
      break;

   default:
      break;
   }

   if (op != NULL) {
      tree_t t = tree_new(T_FCALL);
      tree_set_ident(t, op);
      unary_op(t, p_primary);
      tree_set_loc(t, CURRENT_LOC);

      return t;
   }
   else
      return p_primary(NULL);
}

static tree_t p_factor(tree_t head)
{
   // unary_expression [ ** unary_expression ]

   BEGIN("factor");

   tree_t operand = p_unary_expression(head);

   if (optional(tPOWER)) {
      tree_t second = p_primary(NULL);

      tree_t t = tree_new(T_FCALL);
      tree_set_loc(t, CURRENT_LOC);
      tree_set_ident(t, well_known(W_OP_EXPONENT));
      add_param(t, operand, P_POS, NULL);
      add_param(t, second, P_POS, NULL);

      return t;
   }

   return operand;
}

static ident_t p_multiplying_operator(void)
{
   switch (one_of(tTIMES, tOVER, tMOD, tREM)) {
   case tTIMES:
      return well_known(W_OP_TIMES);
   case tOVER:
      return well_known(W_OP_DIVIDE);
   case tMOD:
      return well_known(W_OP_MOD);
   case tREM:
      return well_known(W_OP_REM);
   default:
      return error_marker();
   }
}

static tree_t p_term(tree_t head)
{
   // factor { multiplying_operator factor }

   BEGIN("term");

   tree_t term = p_factor(head);

   while (scan(tTIMES, tOVER, tMOD, tREM)) {
      ident_t op  = p_multiplying_operator();
      tree_t left = term;

      term = tree_new(T_FCALL);
      tree_set_ident(term, op);
      binary_op(term, left, p_factor);
   }

   return term;
}

static ident_t p_adding_operator(void)
{
   switch (one_of(tPLUS, tMINUS, tAMP)) {
   case tPLUS:
      return well_known(W_OP_ADD);
   case tMINUS:
      return well_known(W_OP_MINUS);
   case tAMP:
      return well_known(W_OP_CONCAT);
   default:
      return error_marker();
   }
}

static ident_t p_sign(void)
{
   switch (one_of(tPLUS, tMINUS)) {
   case tPLUS:
      return well_known(W_OP_ADD);
   case tMINUS:
      return well_known(W_OP_MINUS);
   default:
      return error_marker();
   }
}

static tree_t p_simple_expression(tree_t head)
{
   // [ sign ] term { adding_operator term }

   BEGIN("simple expression");

   tree_t expr = NULL;
   if (head == NULL && scan(tPLUS, tMINUS)) {
      ident_t sign = p_sign();
      expr = tree_new(T_FCALL);
      tree_set_ident(expr, sign);
      unary_op(expr, p_term);
      tree_set_loc(expr, CURRENT_LOC);
   }
   else
      expr = p_term(head);

   while (scan(tPLUS, tMINUS, tAMP)) {
      tree_t left = expr;
      expr = tree_new(T_FCALL);
      tree_set_ident(expr, p_adding_operator());
      binary_op(expr, left, p_term);
   }

   return expr;
}

static ident_t p_shift_operator(void)
{
   switch (one_of(tSLL, tSRL, tSLA, tSRA, tROL, tROR)) {
   case tSLL:
      return well_known(W_OP_SLL);
   case tSRL:
      return well_known(W_OP_SRL);
   case tSLA:
      return well_known(W_OP_SLA);
   case tSRA:
      return well_known(W_OP_SRA);
   case tROL:
      return well_known(W_OP_ROL);
   case tROR:
      return well_known(W_OP_ROR);
   default:
      return error_marker();
   }
}

static tree_t p_shift_expression(tree_t head)
{
   // simple_expression [ shift_operator simple_expression ]

   BEGIN("shift expression");

   tree_t shift = p_simple_expression(head);

   while (scan(tSLL, tSRL, tSLA, tSRA, tROL, tROR)) {
      ident_t op   = p_shift_operator();
      tree_t left  = shift;
      tree_t right = p_simple_expression(NULL);

      shift = tree_new(T_FCALL);
      tree_set_ident(shift, op);
      tree_set_loc(shift, CURRENT_LOC);

      add_param(shift, left, P_POS, NULL);
      add_param(shift, right, P_POS, NULL);
   }

   return shift;
}

static ident_t p_relational_operator(void)
{
   switch (one_of(tEQ, tNEQ, tLT, tLE, tGT, tGE,
                  tMEQ, tMNEQ, tMLT, tMLE, tMGT, tMGE)) {
   case tEQ:
      return well_known(W_OP_EQUAL);
   case tNEQ:
      return well_known(W_OP_NOT_EQUAL);
   case tLT:
      return well_known(W_OP_LESS_THAN);
   case tLE:
      return well_known(W_OP_LESS_EQUAL);
   case tGT:
      return well_known(W_OP_GREATER_THAN);
   case tGE:
      return well_known(W_OP_GREATER_EQUAL);
   case tMEQ:
      return well_known(W_OP_MATCH_EQUAL);
   case tMNEQ:
      return well_known(W_OP_MATCH_NOT_EQUAL);
   case tMLT:
      return well_known(W_OP_MATCH_LESS_THAN);
   case tMLE:
      return well_known(W_OP_MATCH_LESS_EQUAL);
   case tMGT:
      return well_known(W_OP_MATCH_GREATER_THAN);
   case tMGE:
      return well_known(W_OP_MATCH_GREATER_EQUAL);
   default:
      return error_marker();
   }
}

static tree_t p_relation(tree_t head)
{
   // shift_expression [ relational_operator shift_expression ]

   BEGIN("relation");

   tree_t rel = p_shift_expression(head);

   while (scan(tEQ, tNEQ, tLT, tLE, tGT, tGE,
               tMEQ, tMNEQ, STD(08, tMLT), tMLE, tMGT, tMGE)) {
      ident_t op  = p_relational_operator();
      tree_t left = rel;

      rel = tree_new(T_FCALL);
      tree_set_ident(rel, op);
      binary_op(rel, left, p_shift_expression);
   }

   return rel;
}

static tree_t p_expression_with_head(tree_t head)
{
   // relation { and relation } | relation { or relation }
   //   | relation { xor relation } | relation [ nand relation ]
   //   | relation [ nor relation ] | relation { xnor relation }
   //   | 2008: condition_operator primary
   //   | PSL: relation { union relation }

   BEGIN("expression");

   if (head == NULL && optional(tCCONV)) {
      require_std(STD_08, "condition conversion");

      tree_t expr = tree_new(T_FCALL);
      tree_set_ident(expr, well_known(W_OP_CCONV));
      unary_op(expr, p_primary);
      return expr;
   }

   tree_t expr = p_relation(head);

   for (;;) {
      const token_t tok = peek();
      if (tok == tUNION) {
         psl_node_t un = p_psl_union(expr);
         tree_t new = tree_new(T_PSL_UNION);
         tree_set_psl(new, un);
         tree_set_loc(new, CURRENT_LOC);
         expr = new;
      }
      else if (tok == tNOR || tok == tNAND) {
         tree_t new = tree_new(T_FCALL);
         tree_set_ident(new, p_logical_operator());
         binary_op(new, expr, p_relation);
         expr = new;
         break;
      }
      else if (tok == tAND || tok == tOR || tok == tXOR || tok == tXNOR) {
         tree_t new = tree_new(T_FCALL);
         tree_set_ident(new, p_logical_operator());
         binary_op(new, expr, p_relation);
         expr = new;
      }
      else
         break;
   }

   return expr;
}

static inline tree_t p_expression(void)
{
   return p_expression_with_head(NULL);
}

static type_t p_interface_type_indication(tree_t parent, ident_list_t *ids)
{
   // subtype_indication | anonymous_type_indication

   BEGIN("interface type indication");

   if (peek() == tTYPE) {
      require_std(STD_19, "anonymous type indication");

      type_t type = p_anonymous_type_indication();

      // LRM 19 section 6.5.2: an anonymous type indication defines an
      // implicit interface type declaration preceding the interface
      // declaration.  The implicit generic is named after the first
      // interface object so the generics of a component declaration
      // and the corresponding entity can be matched by name.
      ident_t id = ident_prefix(ids->ident, ident_new("anonymous"), '$');

      tree_t g = tree_new(T_GENERIC_DECL);
      tree_set_loc(g, CURRENT_LOC);
      tree_set_ident(g, id);
      tree_set_subkind(g, PORT_IN);
      tree_set_class(g, C_TYPE);
      tree_set_type(g, type);

      tree_add_generic(parent, g);

      // LRM 19 section 6.5.3: the predefined operators are implicitly
      // declared as formal generic subprograms
      declare_generic_ops(parent, type);

      return type;
   }
   else
      return p_subtype_indication();
}

static void parse_anonymous_default(type_t type, tree_t *init,
                                    tree_kind_t kind)
{
   // The default expression is parsed but not allowed for an anonymous type

   if (type_kind(type) == T_GENERIC && !type_has_ident(type)) {
      (void)p_expression();
      parse_error(CURRENT_LOC, "interface declaration with an anonymous type "
                  "cannot have a default expression");
   }
   else if (kind == T_PORT_DECL)
      *init = solve_port_default(nametab, p_expression(), type);
   else
      *init = solve_types(nametab, p_expression(), type);
}

static void p_interface_constant_declaration(tree_t parent, tree_kind_t kind,
                                             bool ordered)
{
   // [ constant ] identifier_list : [ in ] subtype_indication [ := expression ]

   BEGIN("interface constant declaration");

   const bool explicit_constant = optional(tCONSTANT);
   tree_flags_t flags = (explicit_constant) ? TREE_F_EXPLICIT_CLASS : 0;

   LOCAL_IDENT_LIST ids = p_identifier_list();

   consume(tCOLON);

   // The grammar only allows IN here but we are more leniant to avoid
   // having disambiguate constant and variable interface declarations
   // See LRM 93 section 2.1.1 for default class
   port_mode_t mode = PORT_IN;
   if (scan(tIN, tOUT, tINOUT, tBUFFER, tLINKAGE)) {
      flags |= TREE_F_EXPLICIT_MODE;
      mode = p_mode();
   }

   class_t class = C_CONSTANT;
   if ((mode == PORT_OUT || mode == PORT_INOUT) && !explicit_constant)
      class = C_VARIABLE;

   if (kind == T_GENERIC_DECL) {
      // In the 2008 standard generics in packages or subprograms are
      // locally static if they have a locally static subtype
      switch (tree_kind(parent)) {
      case T_PACKAGE:
      case T_FUNC_DECL:
      case T_PROC_DECL:
         flags |= TREE_F_LOCALLY_STATIC;
         break;
      default:
         break;
      }
   }

   type_t type = p_interface_type_indication(parent, ids);

   tree_t init = NULL;
   if (optional(tWALRUS))
      parse_anonymous_default(type, &init, kind);

   if (kind == T_PARAM_DECL && relaxed_rules() && type_is_file(type)) {
      class = C_FILE;
      mode = PORT_IN;
   }

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t d = tree_new(kind);
      tree_set_ident(d, it->ident);
      tree_set_loc(d, &(it->loc));
      tree_set_subkind(d, mode);
      tree_set_type(d, type);
      tree_set_class(d, class);
      tree_set_flag(d, flags);

      if (init != NULL)
         tree_set_value(d, init);

      add_interface(parent, d, kind);
      sem_check(d, nametab);

      if (ordered)
         insert_name(nametab, d, NULL);

      flags |= TREE_F_CONTINUATION;
   }
}

static void p_array_mode_view_indication(type_t *type, tree_t *name)
{
   // view ( name ) of subtype_indication

   BEGIN("array mode view indication");

   consume(tVIEW);
   consume(tLPAREN);

   *name = solve_types(nametab, p_name(0), NULL);

   consume(tRPAREN);
   consume(tOF);

   *type = p_subtype_indication();
}

static void p_record_mode_view_indication(type_t *type, tree_t *name)
{
   // view name [ of subtype_indication ]

   BEGIN("record mode view indication");

   consume(tVIEW);

   *name = solve_types(nametab, p_name(0), NULL);

   if (optional(tOF))
      *type = p_subtype_indication();
   else {
      type_t name_type = (*name != NULL && tree_has_type(*name))
         ? tree_type(*name) : NULL;
      if (name_type == NULL || type_kind(name_type) != T_VIEW) {
         parse_error(*name != NULL ? tree_loc(*name) : CURRENT_LOC,
                     "name in mode view indication does not denote a mode view");
         *type = type_new(T_NONE);
      }
      else
         *type = type_designated(name_type);
   }
}

static port_mode_t p_mode_view_indication(type_t *type, tree_t *name)
{
   // record_mode_view_indication | array_mode_view_indication

   BEGIN("mode view indication");

   if (peek_nth(2) == tLPAREN) {
      p_array_mode_view_indication(type, name);
      return PORT_ARRAY_VIEW;
   }
   else {
      p_record_mode_view_indication(type, name);
      return PORT_RECORD_VIEW;
   }
}

static void p_interface_signal_declaration(tree_t parent, tree_kind_t kind,
                                           bool ordered)
{
   // [signal] identifier_list : [ mode ] subtype_indication [ bus ]
   //    [ := expression ]
   // 2019: [ signal ] identifier_list : mode_indication

   BEGIN("interface signal declaration");

   tree_flags_t flags = optional(tSIGNAL) ? TREE_F_EXPLICIT_CLASS : 0;

   LOCAL_IDENT_LIST ids = p_identifier_list();
   consume(tCOLON);

   type_t type = NULL;
   tree_t init = NULL;
   port_mode_t mode = PORT_IN;

   if (peek() == tVIEW) {
      require_std(STD_19, "mode view indication");
      mode = p_mode_view_indication(&type, &init);
   }
   else {
      if (scan(tIN, tOUT, tINOUT, tBUFFER, tLINKAGE)) {
         mode = p_mode();
         flags |= TREE_F_EXPLICIT_MODE;
      }

      type = p_interface_type_indication(parent, ids);

      if (optional(tBUS)) {
         flags |= TREE_F_BUS;

         if (type_kind(type) == T_GENERIC && !type_has_ident(type))
            parse_error(CURRENT_LOC, "interface signal declaration with an "
                        "anonymous type cannot include the reserved word "
                        "BUS");
      }

      if (optional(tWALRUS))
         parse_anonymous_default(type, &init, kind);
   }

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t d = tree_new(kind);
      tree_set_ident(d, it->ident);
      tree_set_loc(d, &(it->loc));
      tree_set_subkind(d, mode);
      tree_set_type(d, type);
      tree_set_class(d, C_SIGNAL);
      tree_set_flag(d, flags);

      if (init != NULL)
         tree_set_value(d, init);

      add_interface(parent, d, kind);
      sem_check(d, nametab);

      if (ordered)
         insert_name(nametab, d, NULL);

      flags |= TREE_F_CONTINUATION;
   }
}

static void p_interface_variable_declaration(tree_t parent, tree_kind_t kind)
{
   // [variable] identifier_list : [ mode ] subtype_indication [ := expression ]

   BEGIN("interface variable declaration");

   tree_flags_t flags = optional(tVARIABLE) ? TREE_F_EXPLICIT_CLASS : 0;

   LOCAL_IDENT_LIST ids = p_identifier_list();
   consume(tCOLON);

   port_mode_t mode = PORT_IN;
   if (scan(tIN, tOUT, tINOUT, tBUFFER, tLINKAGE)) {
      mode = p_mode();
      flags |= TREE_F_EXPLICIT_MODE;
   }

   type_t type = p_interface_type_indication(parent, ids);

   tree_t init = NULL;
   if (optional(tWALRUS))
      parse_anonymous_default(type, &init, kind);

   // VHDL-87 file parameters have class VARIABLE or no class at all
   const bool file87 = kind == T_PARAM_DECL && relaxed_rules()
      && type_is_file(type);

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t d = tree_new(kind);
      tree_set_ident(d, it->ident);
      tree_set_loc(d, &(it->loc));
      tree_set_type(d, type);
      tree_set_class(d, file87 ? C_FILE : C_VARIABLE);
      tree_set_subkind(d, file87 ? PORT_IN : mode);
      tree_set_flag(d, flags);

      if (init != NULL)
         tree_set_value(d, init);

      add_interface(parent, d, kind);
      sem_check(d, nametab);

      if (standard() >= STD_19)
         insert_name(nametab, d, NULL);

      flags |= TREE_F_CONTINUATION;
   }
}

static void p_interface_file_declaration(tree_t parent, tree_kind_t kind)
{
   // file identifier_list : subtype_indication

   BEGIN("interface file declaration");

   consume(tFILE);

   LOCAL_IDENT_LIST ids = p_identifier_list();

   consume(tCOLON);

   type_t type = p_subtype_indication();

   tree_flags_t flags = 0;
   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t d = tree_new(kind);
      tree_set_ident(d, it->ident);
      tree_set_loc(d, &(it->loc));
      tree_set_subkind(d, PORT_IN);
      tree_set_flag(d, flags);
      tree_set_type(d, type);
      tree_set_class(d, C_FILE);

      add_interface(parent, d, kind);
      sem_check(d, nametab);

      if (standard() >= STD_19)
         insert_name(nametab, d, NULL);

      flags |= TREE_F_CONTINUATION;
   }
}

static void p_private_incomplete_type_definition(type_t type)
{
   // 2019: private

   BEGIN("private incomplete type definition");

   consume(tPRIVATE);

   type_set_subkind(type, GTYPE_PRIVATE);
}

static void p_scalar_incomplete_type_definition(type_t type)
{
   // 2019: <>

   BEGIN("scalar incomplete type definition");

   consume(tBOX);

   type_set_subkind(type, GTYPE_SCALAR);
}

static void p_discrete_incomplete_type_definition(type_t type)
{
   // 2019: ( <> )

   BEGIN("discrete incomplete type definition");

   consume(tLPAREN);
   consume(tBOX);
   consume(tRPAREN);

   type_set_subkind(type, GTYPE_DISCRETE);
}

static void p_integer_incomplete_type_definition(type_t type)
{
   // 2019: range <>

   BEGIN("integer incomplete type definition");

   consume(tRANGE);
   consume(tBOX);

   type_set_subkind(type, GTYPE_INTEGER);
}

static void p_physical_incomplete_type_definition(type_t type)
{
   // 2019: units <>

   BEGIN("physical incomplete type definition");

   consume(tUNITS);
   consume(tBOX);

   type_set_subkind(type, GTYPE_PHYSICAL);
}

static void p_floating_incomplete_type_definition(type_t type)
{
   // 2019: range <> . <>

   BEGIN("floating incomplete type definition");

   consume(tRANGE);
   consume(tBOX);
   consume(tDOT);
   consume(tBOX);

   type_set_subkind(type, GTYPE_FLOATING);
}

static type_t p_array_index_incomplete_type(int *form)
{
   // index_subtype_definition | index_constraint | anonymous_type_indication

   BEGIN("array index incomplete type");

   if (peek() == tTYPE) {
      type_t type = p_anonymous_type_indication();

      if (type_kind(type) == T_GENERIC) {
         const gtype_class_t class = type_subkind(type);
         if (class != GTYPE_DISCRETE && class != GTYPE_INTEGER) {
            parse_error(CURRENT_LOC, "an anonymous index type of an array "
                        "type definition must be of the discrete class");
            return type_new(T_NONE);
         }
      }

      return type;
   }
   else {
      // index_subtype_definition | index_constraint with a subtype mark
      type_t type = p_type_mark(NULL);

      const int this_form = optional(tRANGE) ? 1 : 2;
      if (this_form == 1)
         consume(tBOX);

      if (*form != 0 && *form != this_form)
         parse_error(CURRENT_LOC, "index subtype definitions and index "
                     "constraints cannot be mixed in the index list of an "
                     "array type definition");

      *form = this_form;
      return type;
   }
}

static int p_array_index_incomplete_type_list(type_t type)
{
   // array_index_incomplete_type { , array_index_incomplete_type }

   BEGIN("array index incomplete type list");

   int form = 0;
   do {
      type_add_index(type, p_array_index_incomplete_type(&form));
   } while (optional(tCOMMA));

   return form;
}

static type_t p_incomplete_subtype_indication(void)
{
   // subtype_indication | anonymous_type_indication

   BEGIN("incomplete subtype indication");

   if (peek() == tTYPE)
      return p_anonymous_type_indication();
   else
      return p_subtype_indication();
}

static void p_array_incomplete_type_definition(type_t type)
{
   // 2019: array ( array_index_incomplete_type_list )
   //   of element_incomplete_subtype_indication

   BEGIN("array incomplete type definition");

   consume(tARRAY);
   consume(tLPAREN);

   const int form = p_array_index_incomplete_type_list(type);

   consume(tRPAREN);
   consume(tOF);

   type_set_elem(type, p_incomplete_subtype_indication());

   type_set_subkind(type, form == 2 ? GTYPE_CONSTRAINED_ARRAY : GTYPE_ARRAY);
}

static void p_access_incomplete_type_definition(type_t type)
{
   // 2019: access incomplete_subtype_indication

   BEGIN("access incomplete type definition");

   consume(tACCESS);

   type_set_designated(type, p_incomplete_subtype_indication());

   type_set_subkind(type, GTYPE_ACCESS);
}

static void p_file_incomplete_type_definition(type_t type)
{
   // 2019: file of incomplete_subtype_indication

   BEGIN("file incomplete type definition");

   consume(tFILE);
   consume(tOF);

   type_set_designated(type, p_incomplete_subtype_indication());

   type_set_subkind(type, GTYPE_FILE);
}

static void p_incomplete_type_definition(type_t type)
{
   // private_incomplete_type_definition
   //   | scalar_incomplete_type_definition
   //   | discrete_incomplete_type_definition
   //   | integer_incomplete_type_definition
   //   | physical_incomplete_type_definition
   //   | floating_incomplete_type_definition
   //   | array_incomplete_type_definition
   //   | access_incomplete_type_definition
   //   | file_incomplete_type_definition

   BEGIN("incomplete type definition");

   switch (peek()) {
   case tPRIVATE:
      p_private_incomplete_type_definition(type);
      break;
   case tBOX:
      p_scalar_incomplete_type_definition(type);
      break;
   case tLPAREN:
      p_discrete_incomplete_type_definition(type);
      break;
   case tRANGE:
      if (peek_nth(3) == tDOT)
         p_floating_incomplete_type_definition(type);
      else
         p_integer_incomplete_type_definition(type);
      break;
   case tUNITS:
      p_physical_incomplete_type_definition(type);
      break;
   case tARRAY:
      p_array_incomplete_type_definition(type);
      break;
   case tACCESS:
      p_access_incomplete_type_definition(type);
      break;
   case tFILE:
      p_file_incomplete_type_definition(type);
      break;
   default:
      one_of(tPRIVATE, tBOX, tLPAREN, tRANGE, tUNITS, tARRAY, tACCESS, tFILE);
   }

   require_std(STD_19, "incomplete type definition");
}

static type_t p_anonymous_type_indication(void)
{
   // type is incomplete_type_definition

   BEGIN("anonymous type indication");

   consume(tTYPE);
   consume(tIS);

   type_t type = type_new(T_GENERIC);
   p_incomplete_type_definition(type);

   return type;
}

static void p_interface_type_declaration(tree_t parent, tree_kind_t kind)
{
   // 2008: type identifier
   // 2019: type identifier [ is incomplete_type_definition ]

   BEGIN("interface type declaration");

   consume(tTYPE);

   ident_t id = p_identifier();

   require_std(STD_08, "interface type declarations");

   type_t type = type_new(T_GENERIC);
   type_set_ident(type, id);

   if (optional(tIS))
      p_incomplete_type_definition(type);
   else
      type_set_subkind(type, GTYPE_PRIVATE);

   tree_t d = tree_new(kind);
   tree_set_ident(d, id);
   tree_set_loc(d, CURRENT_LOC);
   tree_set_type(d, type);
   tree_set_class(d, C_TYPE);
   tree_set_subkind(d, PORT_IN);

   add_interface(parent, d, kind);
   sem_check(d, nametab);

   // Type generics are immediately visible
   insert_name(nametab, d, NULL);

   // LRM 08 section 6.5.3: the predefined equality and inequality
   // operators are implicitly declared as formal generic subprograms
   // immediately following the interface type declaration in the
   // enclosing interface list

   if (kind == T_GENERIC_DECL)
      declare_generic_ops(parent, type);
}

static void p_formal_parameter_list(tree_t decl, type_t type)
{
   // interface_list

   BEGIN("formal parameter list");

   p_interface_list(decl, T_PARAM_DECL, standard() >= STD_19);

   const int nports = tree_ports(decl);
   if (nports == 0)
      return;   // Was parse error

   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(decl, i);
      if (i == 0 && tree_has_value(p))
         tree_set_flag(decl, TREE_F_CALL_NO_ARGS);
      if (tree_has_type(p))
         type_add_param(type, tree_type(p));
      else
         type_add_param(type, type_new(T_NONE));   // Will raise error later
   }
}

static tree_t p_interface_function_specification(void)
{
   // [ pure | impure ] function designator
   //    [ [ parameter ] ( formal_parameter_list ) ] return type_mark

   // 2019:
   // [ pure | impure ] function designator
   //    [ [ parameter ] ( formal_parameter_list ) ]
   //    return [ return_identifier of ] type_mark

   BEGIN("interface function specification");

   bool impure = false;
   switch (peek()) {
   case tPURE: consume(tPURE); break;
   case tIMPURE: consume(tIMPURE); impure = true; break;
   default: break;
   }

   consume(tFUNCTION);

   ident_t id = p_designator();

   type_t type = type_new(T_SIGNATURE);
   type_set_ident(type, id);

   tree_t d = tree_new(T_GENERIC_DECL);
   tree_set_class(d, C_FUNCTION);
   tree_set_ident(d, id);
   tree_set_type(d, type);
   tree_set_subkind(d, PORT_IN);

   if (impure)
      tree_set_flag(d, TREE_F_IMPURE);

   if (optional(tLPAREN)) {
      push_scope(nametab);
      p_formal_parameter_list(d, type);
      consume(tRPAREN);
      pop_scope(nametab);
   }
   else
      tree_set_flag(d, TREE_F_CALL_NO_ARGS);

   consume(tRETURN);

   if (peek_nth(2) != tOF)
      type_set_result(type, p_type_mark(NULL));
   else {
      require_std(STD_19, "function knows return type");
      ident_t id = p_identifier();

      consume(tOF);

      type_t sub = type_new(T_SUBTYPE);
      type_set_ident(sub, id);
      type_set_base(sub, p_type_mark(NULL));

      type_set_result(type, sub);
   }

   tree_set_loc(d, CURRENT_LOC);
   return d;
}

static tree_t p_interface_procedure_specification(void)
{
   // procedure designator [ [ parameter ] ( formal_parameter_list ) ]

   BEGIN("interface procedure specification");

   consume(tPROCEDURE);

   ident_t id = p_designator();

   type_t type = type_new(T_SIGNATURE);
   type_set_ident(type, id);

   tree_t d = tree_new(T_GENERIC_DECL);
   tree_set_class(d, C_PROCEDURE);
   tree_set_ident(d, id);
   tree_set_type(d, type);
   tree_set_subkind(d, PORT_IN);

   if (optional(tLPAREN)) {
      push_scope(nametab);
      p_formal_parameter_list(d, type);
      consume(tRPAREN);
      pop_scope(nametab);
   }
   else
      tree_set_flag(d, TREE_F_CALL_NO_ARGS);

   tree_set_loc(d, CURRENT_LOC);
   return d;
}

static void p_interface_subprogram_declaration(tree_t parent, tree_kind_t kind)
{
   // interface_subprogram_specification [ is interface_subprogram_default ]

   BEGIN("interface subprogram declaration");

   tree_t d = NULL;

   require_std(STD_08, "interface subprogram declarations");

   switch (peek()) {
   case tFUNCTION:
   case tPURE:
   case tIMPURE:
      d = p_interface_function_specification();
      break;

   case tPROCEDURE:
      d = p_interface_procedure_specification();
      break;

   default:
      one_of(tFUNCTION, tPROCEDURE, tPURE, tIMPURE);
      return;
   }

   if (optional(tIS)) {
      switch (peek()) {
      case tID:
         {
            ident_t id = p_identifier();
            type_t constraint = tree_type(d);

            tree_t decl = resolve_subprogram_name(nametab, &state.last_loc,
                                                  id, constraint);

            tree_t box = tree_new(T_BOX);
            tree_set_loc(box, &state.last_loc);
            tree_set_type(box, constraint);
            tree_set_ident(box, id);
            tree_set_ref(box, decl);

            tree_set_value(d, box);
         }
         break;
      case tBOX:
         {
            consume(tBOX);

            tree_t box = tree_new(T_BOX);
            tree_set_loc(box, CURRENT_LOC);
            tree_set_type(box, tree_type(d));

            tree_set_value(d, box);
         }
         break;
      default:
         expect(tID, tBOX);
      }
   }

   add_interface(parent, d, kind);
   sem_check(d, nametab);

   insert_name(nametab, d, NULL);
}

static void p_interface_package_generic_map_aspect(tree_t map, tree_t pack)
{
   // generic_map_aspect | generic map ( <> ) | generic map ( default )

   BEGIN("interface package generic map aspect");

   consume(tGENERIC);
   consume(tMAP);
   consume(tLPAREN);

   switch (peek()) {
   case tBOX:
      consume(tBOX);
      tree_set_subkind(map, PACKAGE_MAP_BOX);
      break;

   case tDEFAULT:
      consume(tDEFAULT);
      tree_set_subkind(map, PACKAGE_MAP_DEFAULT);
      break;

   default:
      tree_set_subkind(map, PACKAGE_MAP_MATCHING);
      p_generic_association_list(map, pack);
      break;
   }

   consume(tRPAREN);

   tree_set_loc(map, CURRENT_LOC);
}

static void p_interface_package_declaration(tree_t parent, tree_kind_t kind)
{
   // package identifier is new uninstantiated_package_name
   //    interface_package_generic_map_aspect

   BEGIN("interface package declaration");

   consume(tPACKAGE);

   require_std(STD_08, "interface package declarations");

   tree_t d = tree_new(T_GENERIC_DECL);
   tree_set_class(d, C_PACKAGE);
   tree_set_ident(d, p_identifier());
   tree_set_subkind(d, PORT_IN);

   consume(tIS);
   consume(tNEW);

   ident_t unit_name = p_selected_identifier();

   tree_t pack = resolve_name(nametab, CURRENT_LOC, unit_name);
   if (pack != NULL && !is_uninstantiated_package(pack)) {
      parse_error(CURRENT_LOC, "unit %pI is not an uninstantiated package",
                  unit_name);
      pack = NULL;
   }

   tree_t map = tree_new(T_PACKAGE_MAP);
   tree_set_ident(map, unit_name);
   tree_set_loc(map, CURRENT_LOC);
   tree_set_ref(map, pack);

   tree_set_value(d, map);

   p_interface_package_generic_map_aspect(map, pack);

   tree_set_loc(d, CURRENT_LOC);

   // A package that was not found has nothing to look in so do not declare
   // the name of it
   if (pack == NULL && parse_recovery())
      return;

   add_interface(parent, d, kind);
   sem_check(d, nametab);

   insert_name(nametab, d, NULL);
}

static void p_interface_declaration(tree_t parent, tree_kind_t kind,
                                    bool ordered)
{
   // interface_constant_declaration | interface_signal_declaration
   //   | interface_variable_declaration | interface_file_declaration
   //   | 2008: interface_type_declaration
   //   | 2008: interface_subprogram_declaration
   //   | 2008: interface_package_declaration

   BEGIN("interface declaration");

   switch (peek()) {
   case tCONSTANT:
      p_interface_constant_declaration(parent, kind, ordered);
      break;

   case tSIGNAL:
      p_interface_signal_declaration(parent, kind, ordered);
      break;

   case tVARIABLE:
      p_interface_variable_declaration(parent, kind);
      break;

   case tFILE:
      p_interface_file_declaration(parent, kind);
      break;

   case tTYPE:
      p_interface_type_declaration(parent, kind);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tPURE:
   case tIMPURE:
      p_interface_subprogram_declaration(parent, kind);
      break;

   case tPACKAGE:
      p_interface_package_declaration(parent, kind);
      break;

   case tID:
      if (kind == T_PORT_DECL)
         p_interface_signal_declaration(parent, kind, ordered);
      else
         p_interface_constant_declaration(parent, kind, ordered);
      break;

   default:
      expect(tCONSTANT, tSIGNAL, tVARIABLE, tFILE, tID, tTYPE,
             STD(08, tFUNCTION), tPROCEDURE, tPURE, tIMPURE, tPACKAGE);
   }
}

static void p_interface_element(tree_t parent, tree_kind_t kind, bool ordered)
{
   // interface_declaration

   BEGIN("interface element");

   p_interface_declaration(parent, kind, ordered);
}

static void p_interface_list(tree_t parent, tree_kind_t kind, bool ordered)
{
   // interface_element { ; interface_element }

   BEGIN("interface list");

   if (peek() == tRPAREN) {
      parse_error(&state.last_loc, "interface list cannot be empty");
      return;
   }

   if (ordered)
      push_scope(nametab);

   p_interface_element(parent, kind, ordered);

   while (optional(tSEMI)) {
      if (peek() == tRPAREN) {
         require_std(STD_19, "optional trailing semicolons on interface lists");
         break;
      }
      p_interface_element(parent, kind, ordered);
   }

   if (ordered)
      pop_scope(nametab);
}

static void p_port_list(tree_t parent)
{
   // port_list ::= interface_list

   BEGIN("port list");

   p_interface_list(parent, T_PORT_DECL, standard() >= STD_19);
}

static void p_port_clause(tree_t parent)
{
   // port ( port_list ) ;

   BEGIN("port clause");

   consume(tPORT);
   consume(tLPAREN);

   p_port_list(parent);

   consume(tRPAREN);
   consume(tSEMI);
}

static void p_generic_list(tree_t parent)
{
   // generic_list ::= interface_list

   BEGIN("generic list");

   p_interface_list(parent, T_GENERIC_DECL, standard() >= STD_08);
}

static void p_generic_clause(tree_t parent)
{
   // generic ( generic_list ) ;

   BEGIN("generic clause");

   consume(tGENERIC);
   consume(tLPAREN);

   p_generic_list(parent);

   consume(tRPAREN);
   consume(tSEMI);
}

static void p_entity_header(tree_t entity)
{
   // [ generic_clause ] [ port_clause ]

   BEGIN("entity header");

   if (scan(tGENERIC)) {
      p_generic_clause(entity);
      insert_generics(nametab, entity);
   }

   if (scan(tPORT)) {
      p_port_clause(entity);
      insert_ports(nametab, entity);
   }
}

static tree_t p_attribute_declaration(void)
{
   // attribute identifier : type_mark ;

   BEGIN("attribute declaration");

   tree_t t = tree_new(T_ATTR_DECL);

   consume(tATTRIBUTE);
   tree_set_ident(t, p_identifier());
   consume(tCOLON);
   tree_set_type(t, p_type_mark(NULL));
   consume(tSEMI);

   tree_set_loc(t, CURRENT_LOC);
   insert_name(nametab, t, NULL);
   sem_check(t, nametab);
   return t;
}

static class_t p_entity_class(void)
{
   // entity | procedure | type | signal | label | group | architecture
   //   | function | subtype | variable | literal | file | configuration
   //   | package | constant | component | units

   BEGIN("entity class");

   switch (one_of(tENTITY, tPROCEDURE, tTYPE, tSIGNAL, tLABEL, tGROUP,
                  tARCHITECTURE, tFUNCTION, tSUBTYPE, tVARIABLE, tLITERAL,
                  tFILE, tCONFIGURATION, tPACKAGE, tCONSTANT, tCOMPONENT,
                  tUNITS)) {
   case tENTITY:
      return C_ENTITY;
   case tPROCEDURE:
      return C_PROCEDURE;
   case tTYPE:
      return C_TYPE;
   case tSIGNAL:
      return C_SIGNAL;
   case tLABEL:
      return C_LABEL;
   case tGROUP:
      return C_GROUP;
   case tARCHITECTURE:
      return C_ARCHITECTURE;
   case tFUNCTION:
      return C_FUNCTION;
   case tSUBTYPE:
      return C_SUBTYPE;
   case tVARIABLE:
      return C_VARIABLE;
   case tLITERAL:
      return C_LITERAL;
   case tFILE:
      return C_FILE;
   case tCONFIGURATION:
      return C_CONFIGURATION;
   case tPACKAGE:
      return C_PACKAGE;
   case tCONSTANT:
      return C_CONSTANT;
   case tCOMPONENT:
      return C_COMPONENT;
   case tUNITS:
      return C_UNITS;
   default:
      return C_DEFAULT;
   }
}

static tree_t p_entity_designator(void)
{
   // entity_tag [ signature ]

   BEGIN("entity designator");

   ident_t id = p_designator();

   tree_t t = tree_new(T_ATTR_SPEC);
   tree_set_loc(t, CURRENT_LOC);
   tree_set_subkind(t, SPEC_EXACT);
   tree_set_ident2(t, id);

   if (peek() == tLSQUARE) {
      type_t signature = p_signature();

      tree_t d = resolve_subprogram_name(nametab, tree_loc(t), id, signature);
      tree_set_ref(t, d);
   }

   return t;
}

static void p_entity_name_list(tree_list_t *list)
{
   // entity_designator { , entity_designator } | others | all

   BEGIN("entity name list");

   switch (peek()) {
   case tOTHERS:
      {
         consume(tOTHERS);

         tree_t t = tree_new(T_ATTR_SPEC);
         tree_set_loc(t, CURRENT_LOC);
         tree_set_subkind(t, SPEC_OTHERS);

         APUSH(*list, t);
      }
      break;
   case tALL:
      {
         consume(tALL);

         tree_t t = tree_new(T_ATTR_SPEC);
         tree_set_loc(t, CURRENT_LOC);
         tree_set_subkind(t, SPEC_ALL);

         APUSH(*list, t);
      }
      break;
   default:
      do {
         APUSH(*list, p_entity_designator());
      } while (optional(tCOMMA));
   }
}

static class_t p_entity_specification(tree_list_t *list)
{
   // entity_name_list : entity_class

   BEGIN("entity specification");

   p_entity_name_list(list);

   consume(tCOLON);

   return p_entity_class();
}

static bool is_declared_in_interface(tree_t unit, tree_t decl)
{
   // False if the interface object DECL definitely does not belong to
   // the interface list of UNIT

   const bool generic = tree_kind(decl) == T_GENERIC_DECL;

   switch (tree_kind(unit)) {
   case T_ENTITY:
   case T_BLOCK:
   case T_FUNC_BODY:
   case T_PROC_BODY:
   case T_FUNC_DECL:
   case T_PROC_DECL:
      break;
   case T_PACKAGE:
      if (!generic)
         return false;
      break;
   case T_ARCH:
      return false;
   default:
      return true;   // Not checked
   }

   if (generic) {
      const int ngenerics = tree_generics(unit);
      for (int i = 0; i < ngenerics; i++) {
         if (tree_generic(unit, i) == decl)
            return true;
      }
   }
   else if (tree_kind(unit) != T_PACKAGE) {
      const int nports = tree_ports(unit);
      for (int i = 0; i < nports; i++) {
         if (tree_port(unit, i) == decl)
            return true;
      }
   }

   return false;
}

static void check_attribute_specification(tree_t parent, tree_t t)
{
   // LRM 08 section 7.2: an attribute specification for a design unit or
   // an interface object must appear immediately within the declarative
   // part of that unit or the unit that declares the interface

   if (tree_subkind(t) != SPEC_OTHERS) {
      // An entity name list OTHERS must be the last in the declarative
      // part for a given attribute and entity class
      const int ndecls = tree_decls(parent);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(parent, i);
         if (tree_kind(d) == T_ATTR_SPEC
             && tree_subkind(d) == SPEC_OTHERS
             && tree_ident(d) == tree_ident(t)
             && tree_class(d) == tree_class(t)) {
            parse_error(tree_loc(t), "attribute specification for %pI follows "
                        "an earlier specification with entity name list "
                        "OTHERS", tree_ident(t));
            break;
         }
      }
   }

   if (tree_subkind(t) != SPEC_EXACT || !tree_has_ref(t))
      return;
   else if (relaxed_rules())
      return;   // Some tools accept the specification in another region

   tree_t decl = tree_ref(t);
   switch (tree_kind(decl)) {
   case T_ENTITY:
   case T_ARCH:
   case T_PACKAGE:
   case T_PACK_BODY:
   case T_CONFIGURATION:
      if (decl != parent && tree_kind(parent) != T_CONFIGURATION
          && state.n_correct >= RECOVER_THRESH) {
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(t));
         diag_printf(d, "an attribute specification for design "
                     "unit %pI must appear immediately within its own "
                     "declarative part", tree_ident2(t));
         diag_hint_relaxable(d);
         diag_emit(d);
      }
      break;

   case T_PORT_DECL:
   case T_GENERIC_DECL:
   case T_PARAM_DECL:
      if (tree_kind(parent) == T_ARCH
          && is_declared_in_interface(tree_primary(parent), decl)) {
         // Not allowed by the LRM but accepted by other tools and used
         // in widely available libraries
         warn_at(tree_loc(t), "an attribute specification for %pI should "
                 "appear in the entity that declares "
                 "it", tree_ident2(t));
      }
      else if (!is_declared_in_interface(parent, decl)
               && state.n_correct >= RECOVER_THRESH) {
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(t));
         diag_printf(d, "an attribute specification for %pI must "
                     "appear in the declarative part of the unit that "
                     "declares it", tree_ident2(t));
         diag_hint_relaxable(d);
         diag_emit(d);
      }
      break;

   default:
      break;
   }
}

static void p_attribute_specification(tree_t parent)
{
   // attribute attribute_designator of entity_specification is expression ;

   BEGIN("attribute specification");

   consume(tATTRIBUTE);

   ident_t head = p_identifier();

   type_t type;
   tree_t attr_decl = resolve_name(nametab, &state.last_loc, head);
   if (attr_decl == NULL)
      type = type_new(T_NONE);
   else if (tree_kind(attr_decl) != T_ATTR_DECL) {
      parse_error(CURRENT_LOC, "name %pI is not an attribute declaration",
                  head);
      type = type_new(T_NONE);
   }
   else
      type = tree_type(attr_decl);

   consume(tOF);

   tree_list_t specs = AINIT;
   class_t class = p_entity_specification(&specs);

   consume(tIS);

   tree_t value = solve_types(nametab, p_expression(), type);

   consume(tSEMI);

   const loc_t *loc = CURRENT_LOC;

   for (int i = 0; i < specs.count; i++) {
      tree_t t = specs.items[i];
      assert(tree_kind(t) == T_ATTR_SPEC);

      if (class == C_LITERAL || class == C_LABEL)
         ;   // Cannot check name now
      else if (tree_subkind(t) == SPEC_EXACT && !tree_has_ref(t))
         tree_set_ref(t, resolve_name(nametab, loc, tree_ident2(t)));

      tree_set_class(t, class);
      tree_set_ident(t, head);
      tree_set_value(t, value);
      tree_set_type(t, type);

      if (tree_subkind(t) == SPEC_EXACT && tree_has_ref(t)) {
         // LRM 08 section 7.2: an attribute of an alias of a whole object
         // is an attribute of the object itself
         tree_t decl = tree_ref(t);
         while (tree_kind(decl) == T_ALIAS) {
            tree_t value = tree_value(decl);
            if (tree_kind(value) != T_REF || !tree_has_ref(value))
               break;

            tree_t obj = tree_ref(value);
            const tree_kind_t okind = tree_kind(obj);
            if (okind != T_SIGNAL_DECL && okind != T_VAR_DECL
                && okind != T_CONST_DECL && okind != T_PORT_DECL
                && okind != T_ALIAS)
               break;

            decl = obj;
         }

         if (decl != tree_ref(t)) {
            tree_set_ref(t, decl);
            tree_set_ident2(t, tree_ident(decl));
         }
      }

      check_attribute_specification(parent, t);

      insert_name(nametab, t, NULL);
      tree_add_decl(parent, t);
      sem_check(t, nametab);
   }

   ACLEAR(specs);
}

static type_t p_integer_type_definition(tree_t r, ident_t id)
{
   // range_constraint

   EXTEND("integer type definition");

   type_t t = type_new(T_INTEGER);
   type_add_dim(t, r);
   type_set_ident(t, id);
   mangle_type(nametab, t);

   return t;
}

static type_t p_real_type_definition(tree_t r, ident_t id)
{
   // range_constraint

   EXTEND("real type definition");

   type_t t = type_new(T_REAL);
   type_add_dim(t, r);
   type_set_ident(t, id);
   mangle_type(nametab, t);

   return t;
}

static tree_t p_base_unit_declaration(void)
{
   // identifier ;

   BEGIN("base unit declaration");

   ident_t id = p_identifier();
   consume(tSEMI);

   tree_t value = tree_new(T_LITERAL);
   tree_set_loc(value, CURRENT_LOC);
   tree_set_subkind(value, L_PHYSICAL);
   tree_set_ident(value, id);
   tree_set_ival(value, 1);

   tree_t t = tree_new(T_UNIT_DECL);
   tree_set_loc(t, CURRENT_LOC);
   tree_set_value(t, value);
   tree_set_ident(t, id);

   return t;
}

static tree_t p_secondary_unit_declaration(type_t type)
{
   // identifier = physical_literal ;

   BEGIN("secondary unit declaration");

   ident_t id = p_identifier();
   consume(tEQ);

   tree_t value = p_physical_literal();

   consume(tSEMI);

   tree_t u = tree_new(T_UNIT_DECL);
   tree_set_ident(u, id);
   tree_set_value(u, value);
   tree_set_loc(u, CURRENT_LOC);
   tree_set_type(u, type);

   return u;
}

static type_t p_physical_type_definition(tree_t range, ident_t id)
{
   // range_constraint units base_unit_declaration
   //   { secondary_unit_declaration } end units [ name ]

   EXTEND("physical type definition");

   type_t t = type_new(T_PHYSICAL);
   type_set_ident(t, id);
   mangle_type(nametab, t);

   consume(tUNITS);

   tree_t base = p_base_unit_declaration();
   tree_set_type(base, t);
   tree_set_type(tree_value(base), t);
   type_add_unit(t, base);
   type_add_dim(t, range);

   push_scope(nametab);

   insert_name(nametab, base, NULL);

   while (scan(tINT, tREAL, tID)) {
      tree_t unit = p_secondary_unit_declaration(t);
      type_add_unit(t, unit);
      insert_name(nametab, unit, NULL);
   }

   pop_scope(nametab);

   consume(tEND);
   consume(tUNITS);

   if (peek() == tID) {
      ident_t trailing = p_identifier();
      if (trailing != id)
         parse_error(&yylloc, "expected physical type definition trailing "
                     "identifier to match %pI", id);
   }

   return t;
}

static tree_t p_enumeration_literal(void)
{
   // identifier | character_literal

   BEGIN("enumeration literal");

   tree_t t = tree_new(T_ENUM_LIT);
   tree_set_ident(t, p_identifier());
   tree_set_loc(t, CURRENT_LOC);

   return t;
}

static type_t p_enumeration_type_definition(ident_t id)
{
   // ( enumeration_literal { , enumeration_literal } )

   BEGIN("enumeration type definition");

   type_t t = type_new(T_ENUM);
   type_set_ident(t, id);
   mangle_type(nametab, t);

   consume(tLPAREN);

   unsigned pos = 0;
   do {
      tree_t lit = p_enumeration_literal();
      tree_set_pos(lit, pos++);
      tree_set_type(lit, t);
      type_enum_add_literal(t, lit);
   } while (optional(tCOMMA));

   tree_t r = tree_new(T_RANGE);
   tree_set_subkind(r, RANGE_TO);
   tree_set_left(r, make_ref(type_enum_literal(t, 0)));
   tree_set_right(r, make_ref(type_enum_literal(t, pos - 1)));
   tree_set_loc(r, CURRENT_LOC);
   tree_set_type(r, t);

   type_add_dim(t, r);

   consume(tRPAREN);

   return t;
}

static type_t p_scalar_type_definition(ident_t id)
{
   // enumeration_type_definition | integer_type_definition
   //   | floating_type_definition | physical_type_definition

   BEGIN("scalar type definition");

   switch (peek()) {
   case tRANGE:
      {
         tree_t r = tree_range(p_range_constraint(NULL), 0);

         if (peek() == tUNITS)
            return p_physical_type_definition(r, id);
         else if (type_is_real(tree_type(r)))
            return p_real_type_definition(r, id);
         else
            return p_integer_type_definition(r, id);
      }

   case tLPAREN:
      return p_enumeration_type_definition(id);

   default:
      one_of(tRANGE, tLPAREN);
      return type_new(T_NONE);
   }
}

static type_t p_access_type_definition(ident_t id)
{
   // access subtype_indication

   BEGIN("access type definition");

   consume(tACCESS);

   type_t t = type_new(T_ACCESS);
   type_set_ident(t, id);

   tree_t decl = NULL;
   type_t designated = p_subtype_indication_with_decl(&decl);

   if (standard() >= STD_19 && peek() == tGENERIC) {
      tree_t container = find_enclosing(nametab, S_DECLARATIVE_REGION);
      designated = implicit_protected_instance(designated, decl,
                                               container, NULL);
   }

   type_set_designated(t, designated);
   mangle_type(nametab, t);

   return t;
}

static type_t p_file_type_definition(ident_t id)
{
   // file of type_mark

   BEGIN("file type definition");

   consume(tFILE);
   consume(tOF);

   type_t t = type_new(T_FILE);
   type_set_ident(t, id);
   type_set_designated(t, p_type_mark(NULL));
   mangle_type(nametab, t);

   return t;
}

static void p_element_declaration(type_t rec)
{
   // identifier_list : element_subtype_definition ;

   BEGIN("element declaration");

   LOCAL_IDENT_LIST ids = p_identifier_list();

   consume(tCOLON);

   type_t type = p_subtype_indication();

   consume(tSEMI);

   int pos = type_fields(rec);
   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t f = tree_new(T_FIELD_DECL);
      tree_set_ident(f, it->ident);
      tree_set_type(f, type);
      tree_set_pos(f, pos++);
      tree_set_loc(f, &(it->loc));

      type_add_field(rec, f);
   }
}

static type_t p_record_type_definition(ident_t id)
{
   // record element_declaration { element_declaration } end record
   //   [ simple_name ]

   // 2019: record { element_declaration } end record [ simple_name ]
   BEGIN("record type definition");

   consume(tRECORD);

   type_t r = type_new(T_RECORD);
   type_set_ident(r, id);
   mangle_type(nametab, r);

   if (peek() == tEND)
      require_std(STD_19, "empty record");
   else {
      do {
         p_element_declaration(r);
      } while (peek() == tID);
   }

   consume(tEND);
   consume(tRECORD);

   if (peek() == tID) {
      ident_t trailing = p_identifier();
      if (trailing != id)
         parse_error(&yylloc, "expected record type definition trailing "
                     "identifier to match %pI", id);
   }

   return r;
}

static type_t p_index_subtype_definition(tree_t head)
{
   // type_mark range <>

   BEGIN_WITH_HEAD("index subtype definition", head);

   type_t type = p_type_mark(head);

   if (!type_is_none(type) && !type_is_discrete(type)) {
      // Later phases expect the index of an array type to have a range
      error_at(CURRENT_LOC, "index type %pT is not discrete", type);
      type = type_new(T_NONE);
   }

   consume(tRANGE);
   consume(tBOX);

   return type;
}

static type_t p_unconstrained_array_definition(type_t base, tree_t head)
{
   // array ( index_subtype_definition { , index_subtype_definition } )
   //   of subtype_indication

   EXTEND("unconstrained array definition");

   type_add_index(base, p_index_subtype_definition(head));

   while (optional(tCOMMA))
      type_add_index(base, p_index_subtype_definition(NULL));

   mangle_type(nametab, base);

   consume(tRPAREN);
   consume(tOF);

   type_set_elem(base, p_subtype_indication());
   return base;
}

static type_t p_constrained_array_definition(type_t base, tree_t head)
{
   // array index_constraint of element_subtype_indication

   EXTEND("constrained array definition");

   tree_t constraint = tree_new(T_CONSTRAINT);
   tree_set_subkind(constraint, C_INDEX);

   type_t sub = type_new(T_SUBTYPE);
   type_set_base(sub, base);
   type_set_constraint(sub, constraint);
   type_set_ident(sub, type_ident(base));

   mangle_type(nametab, sub);

   do {
      tree_t r = solve_types(nametab, p_discrete_range(head), NULL);
      convert_universal_bounds(r);

      tree_add_range(constraint, r);
      type_add_index(base, tree_type(r));

      head = NULL;
   } while (optional(tCOMMA));

   consume(tRPAREN);

   tree_set_loc(constraint, CURRENT_LOC);

   consume(tOF);

   type_set_elem(base, p_subtype_indication());
   return sub;
}

static type_t p_array_type_definition(ident_t id)
{
   // unconstrained_array_definition | constrained_array_definition

   BEGIN("array type definition");

   type_t base = type_new(T_ARRAY);
   type_set_ident(base, id);

   consume(tARRAY);
   consume(tLPAREN);

   tree_t head = p_expression();

   if (peek_nth(2) == tBOX)
      return p_unconstrained_array_definition(base, head);
   else
      return p_constrained_array_definition(base, head);
}

static type_t p_composite_type_definition(ident_t id)
{
   // array_type_definition | record_type_definition

   BEGIN("composite type definition");

   switch (peek()) {
   case tRECORD:
      return p_record_type_definition(id);

   case tARRAY:
      return p_array_type_definition(id);

   default:
      expect(tRECORD, tARRAY);
      return type_new(T_NONE);
   }
}

static void p_private_variable_declaration(tree_t decl)
{
   // 2019: private variable_declaration

   BEGIN("private variable declaration");

   consume(tPRIVATE);

   require_std(STD_19, "private variable declarations");

   p_variable_declaration(decl);
}

static void p_protected_type_declarative_item(tree_t decl)
{
   // subprogram_declaration | 2008: subprogram_instantiation_declaration
   //   | attribute_specification | use_clause
   //   | 2019: private_variable_declaration | alias_declaration

   BEGIN("protected type declarative item");

   switch (peek()) {
   case tATTRIBUTE:
      p_attribute_specification(decl);
      break;

   case tUSE:
      p_use_clause(decl, tree_add_decl);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(decl, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         tree_set_flag(spec, TREE_F_PROTECTED);
         tree_add_decl(decl, p_subprogram_declaration(spec));
      }
      break;

   case tPRIVATE:
      p_private_variable_declaration(decl);
      break;

   case tALIAS:
      p_alias_declaration(decl);
      break;

   default:
      expect(tATTRIBUTE, tUSE, STD(08, tFUNCTION), tPROCEDURE, tIMPURE, tPURE,
             STD(19, tPRIVATE), tALIAS);
   }
}

static void p_protected_type_declarative_part(tree_t decl)
{
   // { protected_type_declarative_item }

   BEGIN("protected type declarative part");

   while (not_at_items(tEND))
      p_protected_type_declarative_item(decl);
}

static void p_protected_type_header(tree_t decl)
{
   // 2019: [ generic_clause [ generic_map_aspect ; ] ]

   BEGIN("protected type header");

   if (peek() == tGENERIC) {
      require_std(STD_19, "protected type generic clause");

      p_generic_clause(decl);

      if (peek() == tGENERIC) {
         p_generic_map_aspect(decl, decl);
         consume(tSEMI);
      }

      insert_generics(nametab, decl);
   }
}

static tree_t p_protected_type_declaration(ident_t id)
{
   // protected protected_type_declarative_part end protected [ simple_name ]
   //
   // 2019: protected protected_type_header protected_type_declarative_part
   //   end protected [ simple_name ]

   BEGIN("protected type declaration");

   consume(tPROTECTED);

   type_t type = type_new(T_PROTECTED);
   type_set_ident(type, id);

   mangle_type(nametab, type);

   tree_t t = tree_new(T_PROT_DECL);
   tree_set_ident(t, id);
   tree_set_type(t, type);
   tree_set_loc(t, CURRENT_LOC);

   insert_name(nametab, t, NULL);

   push_scope(nametab);
   scope_set_prefix(nametab, id);

   p_protected_type_header(t);
   p_protected_type_declarative_part(t);

   const int ndecls = tree_decls(t);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(t, i);
      if (is_subprogram(d) || tree_kind(d) == T_ALIAS)
         type_add_field(type, d);
   }

   consume(tEND);
   consume(tPROTECTED);

   p_trailing_label(id);

   tree_set_loc(t, CURRENT_LOC);
   sem_check(t, nametab);

   if (is_uninstantiated_protected(t))
      type_set_subkind(type, 1);

   if (tree_genmaps(t) > 0) {
      // Generic-mapped protected type
      hash_t *map = get_generic_map(nametab);
      if (map != NULL) {
         vhdl_instance_fixup(t, map);
         remangle_protected_methods(t);
      }
   }

   pop_scope(nametab);
   return t;
}

static tree_t p_protected_type_definition(ident_t id)
{
   // protected_type_declaration | protected_type_body

   BEGIN("protected type definition");

   if (peek_nth(2) == tBODY)
      return p_protected_type_body(id);
   else
      return p_protected_type_declaration(id);
}

static type_t p_type_definition(tree_t tdecl)
{
   // scalar_type_definition | composite_type_definition
   //   | access_type_definition | file_type_definition
   //   | 2000: protected_type_definition

   BEGIN("type definition");

   ident_t id = tree_ident(tdecl);

   switch (peek()) {
   case tRANGE:
   case tLPAREN:
      return p_scalar_type_definition(id);

   case tACCESS:
      return p_access_type_definition(id);

   case tFILE:
      return p_file_type_definition(id);

   case tRECORD:
   case tARRAY:
      return p_composite_type_definition(id);

   default:
      expect(tRANGE, tACCESS, tFILE, tRECORD);
      return type_new(T_NONE);
   }
}

static type_t p_full_type_declaration(tree_t tdecl)
{
   // type identifier is type_definition ;

   EXTEND("full type declaration");

   consume(tIS);

   type_t t = p_type_definition(tdecl);

   consume(tSEMI);

   return t;
}

static type_t p_incomplete_type_declaration(ident_t id)
{
   // type identifier ;

   EXTEND("incomplete type declaration");

   consume(tSEMI);

   type_t t = type_new(T_INCOMPLETE);
   type_set_ident(t, id);
   mangle_type(nametab, t);

   return t;
}

static void p_protected_type_instantiation_declaration(ident_t id,
                                                       tree_t container)
{
   // 2019: type identifier is new uninstantiated_protected_type_name
   //   [ generic_map_aspect ] ;

   EXTEND("protected type instantiation declaration");

   consume(tIS);
   consume(tNEW);

   require_std(STD_19, "protected type instantiation declarations");

   const loc_t loc = *CURRENT_LOC;

   ident_t name = p_selected_identifier();
   tree_t decl = resolve_name(nametab, CURRENT_LOC, name);

   tree_t body = NULL;
   tree_t uninst = uninstantiated_protected(decl, &body);

   if (uninst != NULL)
      instantiate_protected(id, uninst, body, container, &loc);
   else {
      if (decl != NULL)
         parse_error(CURRENT_LOC, "%s is not an uninstantiated protected "
                     "type", istr(name));

      if (peek() == tGENERIC)
         skip_generic_map_aspect();

      tree_t t = tree_new(T_TYPE_DECL);
      tree_set_ident(t, id);
      tree_set_type(t, type_new(T_NONE));
      tree_set_loc(t, CURRENT_LOC);

      tree_add_decl(container, t);
      insert_name(nametab, t, NULL);
   }

   consume(tSEMI);
}

static void p_type_declaration(tree_t container)
{
   // full_type_declaration | incomplete_type_declaration
   //   | 2019: protected_type_instantiation_declaration

   BEGIN("type declaration");

   consume(tTYPE);

   ident_t id = p_identifier();
   hide_name(nametab, id);

   // Protected type definitions are trees rather than types
   if (peek_nth(1) == tIS && peek_nth(2) == tPROTECTED) {
      consume(tIS);
      tree_add_decl(container, p_protected_type_definition(id));
      consume(tSEMI);
   }
   else if (peek_nth(1) == tIS && peek_nth(2) == tNEW)
      p_protected_type_instantiation_declaration(id, container);
   else {
      // Insert univeral_integer and universal_real predefined functions
      // before STD.INTEGER and STD.REAL respectively
      if (bootstrapping) {
         if (id == ident_new("INTEGER"))
            make_universal_int(container);
         else if (id == ident_new("REAL"))
            make_universal_real(container);
      }

      tree_t t = tree_new(T_TYPE_DECL);
      tree_set_ident(t, id);
      tree_set_loc(t, CURRENT_LOC);

      type_t type;
      if (peek() == tSEMI)
         type = p_incomplete_type_declaration(id);
      else
         type = p_full_type_declaration(t);

      tree_set_type(t, type);
      tree_set_loc(t, CURRENT_LOC);

      insert_name(nametab, t, id);
      tree_add_decl(container, t);

      const type_kind_t kind = type_kind(type);

      type_t base = type;
      if (kind == T_SUBTYPE) {
         base = type_base(type);
         assert(type_kind(base) == T_ARRAY);
         mangle_type(nametab, base);
      }

      if (kind != T_INCOMPLETE)
         declare_predefined_ops(container, base);

      if (standard() >= STD_19 && type_is_scalar(base) && !bootstrapping)
         declare_range_record_type(container, t);

      if (kind == T_PHYSICAL) {
         const int nunits = type_units(type);
         for (int i = 0; i < nunits; i++)
            solve_types(nametab, tree_value(type_unit(type, i)), type);
      }

      sem_check(t, nametab);
   }
}

static tree_t p_subtype_declaration(void)
{
   // subtype identifier is subtype_indication ;

   BEGIN("subtype declaration");

   consume(tSUBTYPE);

   ident_t id = p_identifier();
   hide_name(nametab, id);

   consume(tIS);

   type_t sub = p_subtype_indication();

   consume(tSEMI);

   if (type_kind(sub) != T_SUBTYPE || type_has_ident(sub)) {
      // Case where subtype_indication did not impose any
      // constraint so we must create the subtype object here
      type_t new = type_new(T_SUBTYPE);
      type_set_base(new, sub);

      sub = new;
   }
   type_set_ident(sub, id);

   mangle_type(nametab, sub);

   tree_t t = tree_new(T_SUBTYPE_DECL);
   tree_set_ident(t, id);
   tree_set_type(t, sub);
   tree_set_loc(t, CURRENT_LOC);

   insert_name(nametab, t, id);
   sem_check(t, nametab);
   return t;
}

static tree_t p_conditional_tail(tree_t expr0)
{
   // { when condition else expression }

   require_std(STD_19, "conditional expressions");

   tree_t value = tree_new(T_COND_VALUE);

   do {
      tree_t cond = tree_new(T_COND_EXPR);
      tree_set_result(cond, expr0);
      tree_set_value(cond, p_condition());

      tree_set_loc(cond, CURRENT_LOC);

      tree_add_cond(value, cond);

      consume(tELSE);

      expr0 = p_expression();
   } while (optional(tWHEN));

   tree_t last = tree_new(T_COND_EXPR);
   tree_set_result(last, expr0);
   tree_set_loc(last, CURRENT_LOC);

   tree_add_cond(value, last);

   tree_set_loc(value, CURRENT_LOC);
   return value;
}

static tree_t p_conditional_expression(tree_t head)
{
   // expression { when condition else expression }

   BEGIN("conditional expression");

   tree_t expr0 = p_expression_with_head(head);

   if (optional(tWHEN))
      return p_conditional_tail(expr0);
   else
      return expr0;
}

static tree_t p_expression_or_unaffected(void)
{
   // expression | unaffected

   BEGIN("expression or unaffected");

   if (optional(tUNAFFECTED)) {
      require_std(STD_19, "unaffected in conditional expression");
      return NULL;
   }
   else
      return p_expression();
}

static tree_t p_conditional_or_unaffected_expression(vhdl_standard_t minstd)
{
   // expression_or_unaffected { when condition else expression_or_unaffected }
   //   [ when condition ]

   BEGIN("conditional expression");

   tree_t expr0 = p_expression_or_unaffected();

   if (optional(tWHEN)) {
      require_std(minstd, "conditional expressions");

      tree_t value = tree_new(T_COND_VALUE);

      tree_t c0 = tree_new(T_COND_EXPR);
      tree_set_result(c0, expr0);
      tree_set_value(c0, p_condition());
      tree_set_loc(c0, CURRENT_LOC);

      tree_add_cond(value, c0);

      while (optional(tELSE)) {
         tree_t cond = tree_new(T_COND_EXPR);
         tree_set_result(cond, p_expression_or_unaffected());
         tree_set_loc(cond, CURRENT_LOC);

         tree_add_cond(value, cond);

         if (!optional(tWHEN))
            break;

         tree_set_value(cond, p_condition());
         tree_set_loc(cond, CURRENT_LOC);
      }

      tree_set_loc(value, CURRENT_LOC);
      return value;
   }
   else if (expr0 == NULL) {
      // A plain unaffected is a conditional expression with a single
      // unconditional choice and no result
      tree_t value = tree_new(T_COND_VALUE);

      tree_t c0 = tree_new(T_COND_EXPR);
      tree_set_loc(c0, CURRENT_LOC);
      tree_add_cond(value, c0);

      tree_set_loc(value, CURRENT_LOC);
      return value;
   }
   else
      return expr0;
}

static void p_constant_declaration(tree_t parent)
{
   // constant identifier_list : subtype_indication [ := expression ] ;

   BEGIN("constant declaration");

   consume(tCONSTANT);

   LOCAL_IDENT_LIST ids = p_identifier_list();

   for (ident_list_t *it = ids; it != NULL; it = it->next)
      hide_name(nametab, it->ident);

   consume(tCOLON);

   type_t type = p_subtype_indication();

   tree_t init = NULL;
   if (optional(tWALRUS))
      init = p_conditional_expression(NULL);

   // According to the LRM all constants are globally static but that
   // leads to a number of logical inconsistencies so we retrict to only
   // constants in certain regions where the value can be computed
   // during elaboration
   tree_flags_t flags = 0;
   switch (tree_kind(parent)) {
   case T_ENTITY:
   case T_ARCH:
   case T_PACKAGE:
   case T_PACK_BODY:
   case T_BLOCK:
   case T_FOR_GENERATE:
   case T_COND_STMT:     // If-generate
   case T_ALTERNATIVE:   // For-generate
      flags |= TREE_F_GLOBALLY_STATIC;
      break;
   default:
      break;
   }

   consume(tSEMI);

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t t = tree_new(T_CONST_DECL);
      tree_set_ident(t, it->ident);
      tree_set_type(t, type);
      tree_set_flag(t, flags);
      tree_set_loc(t, &(it->loc));

      if (init != NULL) {
         if (standard() < STD_19 || type_is_unconstrained(type))
            tree_set_value(t, solve_types(nametab, init, type));
         else
            tree_set_value(t, solve_known_subtype(nametab, init, t));
      }

      tree_add_decl(parent, t);

      insert_name(nametab, t, it->ident);
      sem_check(t, nametab);
   }
}

static tree_t p_condition(void)
{
   BEGIN("condition");

   tree_t value = p_expression();
   return solve_condition(nametab, value);
}

static tree_t p_assertion(void)
{
   // assert condition [ report expression ] [ severity expression ]

   BEGIN("assertion");

   tree_t s = tree_new(T_ASSERT);

   consume(tASSERT);

   tree_set_value(s, p_condition());

   if (optional(tREPORT)) {
      type_t std_string = std_type(NULL, STD_STRING);
      tree_t message = solve_types(nametab, p_expression(), std_string);
      tree_set_message(s, message);
   }

   if (optional(tSEVERITY)) {
      type_t std_severity = std_type(NULL, STD_SEVERITY_LEVEL);
      tree_t severity = solve_types(nametab, p_expression(), std_severity);
      tree_set_severity(s, severity);
   }

   tree_set_loc(s, CURRENT_LOC);
   return s;
}

static tree_t p_concurrent_assertion_statement(ident_t label)
{
   // [ label : ] [ postponed ] assertion ;

   BEGIN("concurrent assertion statement");

   tree_t conc = tree_new(T_CONCURRENT);

   if (optional(tPOSTPONED))
      tree_set_flag(conc, TREE_F_POSTPONED);

   tree_t s = p_assertion();
   tree_add_stmt(conc, s);

   consume(tSEMI);

   tree_set_loc(s, CURRENT_LOC);
   tree_set_loc(conc, CURRENT_LOC);

   ensure_labelled(conc, label);

   if (label) insert_name(nametab, conc, NULL);
   sem_check(conc, nametab);
   return conc;
}

static ident_t p_designator(void)
{
   // identifier | operator_symbol

   BEGIN("designator");

   switch (peek()) {
   case tID:
      return p_identifier();
   case tSTRING:
      return p_operator_symbol();
   default:
      expect(tID, tSTRING);
      return error_marker();
   }
}

static void p_subprogram_header(tree_t spec)
{
   // 2008: [ generic ( generic_list ) [ generic_map_aspect ] ]

   if (optional(tGENERIC)) {
      require_std(STD_08, "generic subprograms");

      consume(tLPAREN);
      p_generic_list(spec);
      consume(tRPAREN);

      insert_generics(nametab, spec);
   }
}

static tree_t p_subprogram_specification(void)
{
   // procedure designator subprogram_header
   //       [ [parameter] ( formal_parameter_list ) ]
   //   | [ pure | impure ] function designator subprogram_header
   //       [ [parameter] ( formal_parameter_list ) ] return type_mark

   // 2019:
   //  [ pure | impure ] function designator subprogram_header
   //       [ [parameter] ( formal_parameter_list ) ]
   //       return [ return_identifier of ] type_mark

   BEGIN("subprogram specification");

   tree_t t = NULL;
   type_t type = NULL;

   bool impure = false;
   switch (one_of(tFUNCTION, tPROCEDURE, tPURE, tIMPURE)) {
   case tIMPURE:
      impure = true;
      // Fall-through
   case tPURE:
      consume(tFUNCTION);
      // Fall-through
   case tFUNCTION:
      t = tree_new(T_FUNC_DECL);
      break;

   case tPROCEDURE:
      t = tree_new(T_PROC_DECL);
      break;

   default:
      return tree_new(T_FUNC_DECL);
   }

   type = type_new(T_SIGNATURE);
   tree_set_type(t, type);
   tree_set_ident(t, p_designator());
   tree_set_subkind(t, S_USER);

   type_set_ident(type, tree_ident(t));

   if (impure)
      tree_set_flag(t, TREE_F_IMPURE);

   push_scope(nametab);

   p_subprogram_header(t);

   bool has_param_list = false;
   if (optional(tLPAREN))
      has_param_list = true;
   else if (standard() >= STD_08 && optional(tPARAMETER)) {
      consume(tLPAREN);
      has_param_list = true;
   }

   if (has_param_list) {
      p_formal_parameter_list(t, type);
      consume(tRPAREN);
   }
   else
      tree_set_flag(t, TREE_F_CALL_NO_ARGS);

   if (tree_kind(t) == T_FUNC_DECL) {
      consume(tRETURN);

      if (peek_nth(2) != tOF)
         type_set_result(type, p_type_mark(NULL));
      else {
         require_std(STD_19, "function knows return type");

         ident_t id = p_identifier();

         consume(tOF);

         type_t of = p_type_mark(NULL), sub;

         if (type_is_unconstrained(of)) {
            tree_t rref = tree_new(T_REF);
            tree_set_loc(rref, CURRENT_LOC);
            tree_set_ident(rref, ident_new("result"));
            tree_set_ref(rref, t);
            tree_set_type(rref, of);

            sub = get_subtype_for(rref);
         }
         else {
            parse_error(CURRENT_LOC, "type mark of return identifier must "
                        "denote an unconstrained type");

            sub = type_new(T_SUBTYPE);
            type_set_base(sub, of);
         }

         type_set_ident(sub, id);
         type_set_result(type, sub);

         tree_set_flag(t, TREE_F_KNOWS_SUBTYPE);
      }
   }

   pop_scope(nametab);

   mangle_func(nametab, t);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_subprogram_instantiation_declaration(void)
{
   // subprogram_kind designator is new uninstantiated_subprogram_name
   //   [ signature ] [ generic_map_aspect ] ;

   tree_kind_t kind;
   switch (one_of(tFUNCTION, tPROCEDURE)) {
   case tFUNCTION: kind = T_FUNC_INST; break;
   case tPROCEDURE: kind = T_PROC_INST; break;
   default: return NULL;
   }

   tree_t inst = tree_new(kind);
   tree_set_ident(inst, p_designator());

   consume(tIS);
   consume(tNEW);

   require_std(STD_08, "subprogram instantiation declarations");

   tree_t name = p_name(N_SUBPROGRAM | N_TYPE);

   type_t constraint = NULL;
   if (peek() == tLSQUARE)
      constraint = p_signature();

   tree_t decl = resolve_uninstantiated_subprogram(nametab, name, constraint);
   if (decl != NULL) {
      if (class_of(decl) != class_of(inst)) {
         diag_t *d = diag_new(DIAG_ERROR, tree_loc(name));
         diag_printf(d, "%pI is a %pC not a %pC", tree_ident(decl), decl, inst);
         diag_hint(d, tree_loc(decl), "%pI declared here", tree_ident(decl));
         diag_emit(d);
      }

      tree_t body = find_generic_subprogram_body(inst, decl);

      instantiate_subprogram(nametab, inst, decl, body);
   }
   else {
      // Create a dummy subprogram type to avoid later errors
      type_t type = type_new(T_SIGNATURE);
      type_set_ident(type, error_marker());
      if (kind == T_FUNC_INST)
         type_set_result(type, type_new(T_NONE));

      tree_set_type(inst, type);
   }

   if (peek() == tGENERIC)
      p_generic_map_aspect(inst, inst);

   consume(tSEMI);

   tree_set_loc(inst, CURRENT_LOC);
   sem_check(inst, nametab);

   hash_t *map = get_generic_map(nametab);
   if (map != NULL)
      vhdl_instance_fixup(inst, map);

   mangle_func(nametab, inst);
   insert_name(nametab, inst, NULL);
   return inst;
}

static void p_variable_declaration(tree_t parent)
{
   // [ shared ] variable identifier_list : subtype_indication
   //   [ := expression ] ;

   BEGIN("variable declaration");

   const bool shared = optional(tSHARED);

   consume(tVARIABLE);

   LOCAL_IDENT_LIST ids = p_identifier_list();

   for (ident_list_t *it = ids; it != NULL; it = it->next)
      hide_name(nametab, it->ident);

   consume(tCOLON);

   tree_t decl = NULL;
   type_t type = p_subtype_indication_with_decl(&decl);

   if (standard() >= STD_19)
      type = implicit_protected_instance(type, decl, parent, NULL);

   tree_t init = NULL;
   if (optional(tWALRUS))
      init = solve_types(nametab, p_conditional_expression(NULL), type);

   consume(tSEMI);

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t t = tree_new(T_VAR_DECL);
      tree_set_loc(t, &(it->loc));
      tree_set_ident(t, it->ident);
      tree_set_type(t, type);

      if (init != NULL)
         tree_set_value(t, init);

      if (shared)
         tree_set_flag(t, TREE_F_SHARED);

      tree_add_decl(parent, t);
      insert_name(nametab, t, it->ident);
      sem_check(t, nametab);
   }
}

static tree_flags_t p_signal_kind(void)
{
   // register | bus

   switch (peek()) {
   case tBUS:
      consume(tBUS);
      return TREE_F_BUS;
   case tREGISTER:
      consume(tREGISTER);
      return TREE_F_REGISTER;
   default:
      return 0;
   }
}

static void p_signal_declaration(tree_t parent)
{
   // signal identifier_list : subtype_indication [ signal_kind ]
   //   [ := expression ] ;

   BEGIN("signal declaration");

   consume(tSIGNAL);

   LOCAL_IDENT_LIST ids = p_identifier_list();

   for (ident_list_t *it = ids; it != NULL; it = it->next)
      hide_name(nametab, it->ident);

   consume(tCOLON);

   type_t type = p_subtype_indication();
   tree_flags_t flags = p_signal_kind();

   tree_t init = NULL;
   if (optional(tWALRUS))
      init = p_conditional_expression(NULL);

   consume(tSEMI);

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t t = tree_new(T_SIGNAL_DECL);
      tree_set_loc(t, &(it->loc));
      tree_set_ident(t, it->ident);
      tree_set_type(t, type);
      tree_set_flag(t, flags);

      if (init != NULL)
         tree_set_value(t, solve_known_subtype(nametab, init, t));

      tree_add_decl(parent, t);

      insert_name(nametab, t, it->ident);
      sem_check(t, nametab);
   }
}

static type_t p_signature(void)
{
   // [ [ type_mark { , type_mark } ] [ return type_mark ] ]

   BEGIN("signature");

   type_t type = type_new(T_SIGNATURE);

   consume(tLSQUARE);

   bool error = false;
   if (not_at_token(tRETURN, tRSQUARE)) {
      do {
         type_t param = p_type_mark(NULL);
         type_add_param(type, param);
         error = error || type_is_none(param);
      } while (optional(tCOMMA));
   }

   if (optional(tRETURN)) {
      type_t ret = p_type_mark(NULL);
      type_set_result(type, ret);
      error = error || type_is_none(ret);
   }

   consume(tRSQUARE);

   return error ? type_new(T_NONE) : type;
}

static void p_alias_declaration(tree_t parent)
{
   // alias alias_designator [ : subtype_indication ] is name [ signature ] ;

   BEGIN("alias declaration");

   tree_t t = tree_new(T_ALIAS);

   consume(tALIAS);

   ident_t id = p_designator();
   tree_set_ident(t, id);

   hide_name(nametab, id);

   bool has_subtype_indication = false;
   if (optional(tCOLON)) {
      tree_set_type(t, p_subtype_indication());
      has_subtype_indication = true;
   }
   consume(tIS);

   tree_t value = p_name(N_SUBPROGRAM | N_TYPE);
   tree_set_value(t, value);

   if (peek() == tLPAREN) {
      parse_error(tree_loc(value), "name cannot be indexed or sliced");
      tree_set_type(t, type_new(T_NONE));
      drop_tokens_until(&state, tRPAREN);
   }

   bool nonobject_alias = false, type_alias = false;

   if (peek() == tLSQUARE) {
      type_t type = p_signature();
      if (has_subtype_indication) {
         parse_error(CURRENT_LOC, "alias declaration may not contain both a "
                     "signature and a subtype indication");
         type = type_new(T_NONE);
      }
      else {
         tree_t ref = solve_types(nametab, value, type);
         if (ref == NULL) {
            parse_error(tree_loc(value), "invalid name in subprogram alias");
            type = type_new(T_NONE);
         }
         else
            tree_set_value(t, (value = ref));
      }
      tree_set_type(t, type);
   }
   else if (tree_kind(value) == T_REF && tree_has_ref(value)) {
      // A nonobject alias may be a design unit which does not have a type
      tree_t decl = tree_ref(value);
      if (is_design_unit(decl) || tree_kind(decl) == T_COMPONENT) {
         tree_set_flag(t, TREE_F_NONOBJECT_ALIAS);
         nonobject_alias = true;
      }
      else
         tree_set_value(t, (value = solve_types(nametab, value, NULL)));
   }
   else
      tree_set_value(t, (value = solve_types(nametab, value, NULL)));

   if (tree_kind(value) == T_REF && tree_has_ref(value)) {
      tree_t decl = tree_ref(value);
      if (is_type_decl(decl))
         type_alias = true;
      else if (!nonobject_alias
               && (is_design_unit(decl) || tree_kind(decl) == T_COMPONENT)) {
         // Selected name denoting a design unit, such as LIB.UNIT
         tree_set_flag(t, TREE_F_NONOBJECT_ALIAS);
         nonobject_alias = true;
      }
   }

   if ((type_alias || nonobject_alias) && has_subtype_indication)
      parse_error(CURRENT_LOC, "nonobject alias may not have a "
                  "subtype indication");

   consume(tSEMI);

   tree_set_loc(t, CURRENT_LOC);

   insert_name(nametab, t, NULL);
   sem_check(t, nametab);

   tree_add_decl(parent, t);

   if (type_alias) {
      // LRM 08 section 6.6.3 an implicit alias declaration exists for
      // each enumeration literal, unit, and predefined operators

      type_t type = tree_type(value);

      switch (type_kind(type)) {
      case T_ENUM:
         {
            const int nlits = type_enum_literals(type);
            for (int i = 0; i < nlits; i++) {
               tree_t lit = type_enum_literal(type, i);

               tree_t a = tree_new(T_ALIAS);
               tree_set_loc(a, CURRENT_LOC);
               tree_set_ident(a, tree_ident(lit));
               tree_set_value(a, make_ref(lit));
               tree_set_type(a, type);
               tree_set_flag(a, TREE_F_PREDEFINED);

               insert_name(nametab, a, NULL);
               tree_add_decl(parent, a);
            }
         }
         break;

      case T_PHYSICAL:
         {
            const int nunits = type_units(type);
            for (int i = 0; i < nunits; i++) {
               tree_t unit = type_unit(type, i);

               tree_t a = tree_new(T_ALIAS);
               tree_set_loc(a, CURRENT_LOC);
               tree_set_ident(a, tree_ident(unit));
               tree_set_value(a, make_ref(unit));
               tree_set_type(a, type);
               tree_set_flag(a, TREE_F_PREDEFINED);

               insert_name(nametab, a, NULL);
               tree_add_decl(parent, a);
            }
         }
      default:
         break;
      }

      walk_predefs(nametab, tree_ident(value), add_predef_alias, parent);
   }
}

static void p_file_open_information(tree_t *mode, tree_t *name)
{
   // [ open expression ] is file_logical_name

   BEGIN("file open information");

   if (optional(tOPEN)) {
      type_t std_file_open_kind = std_type(NULL, STD_FILE_OPEN_KIND);
      *mode = solve_types(nametab, p_expression(), std_file_open_kind);
   }
   else
      *mode = NULL;

   if (optional(tIS)) {
      ident_t mode_name = ident_new("READ_MODE");
      if ((*mode == NULL) && scan(tIN, tOUT)) {
         // VHDL-87 compatibility
         switch (one_of(tIN, tOUT)) {
         case tIN: break;
         case tOUT: mode_name = ident_new("WRITE_MODE"); break;
         }
      }

      type_t std_string = std_type(NULL, STD_STRING);
      *name = solve_types(nametab, p_expression(), std_string);

      if (*mode == NULL) {
         tree_t decl = get_local_decl(nametab, find_std(nametab), mode_name, 0);
         *mode = make_ref(decl);
      }
   }
   else
      *name = NULL;
}

static void p_file_declaration(tree_t parent)
{
   // file identifier_list : subtype_indication [ file_open_information ] ;

   BEGIN("file declaration");

   consume(tFILE);

   LOCAL_IDENT_LIST ids = p_identifier_list();

   for (ident_list_t *it = ids; it != NULL; it = it->next)
      hide_name(nametab, it->ident);

   consume(tCOLON);

   type_t type = p_subtype_indication();

   tree_t mode, name;
   p_file_open_information(&mode, &name);

   consume(tSEMI);

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t t = tree_new(T_FILE_DECL);
      tree_set_ident(t, it->ident);
      tree_set_type(t, type);
      if (name != NULL) {
         tree_set_file_mode(t, mode);
         tree_set_value(t, name);
      }
      tree_set_loc(t, &(it->loc));

      tree_add_decl(parent, t);

      insert_name(nametab, t, it->ident);
      sem_check(t, nametab);
   }
}

static void p_disconnection_specification(tree_t container)
{
   // disconnect guarded_signal_specification after time_expression ;

   BEGIN("disconnection specification");

   consume(tDISCONNECT);

   // The signals named in the specification or, for ALL and OTHERS, those
   // of the type already declared in this region
   tree_list_t names = AINIT;
   bool all = false, others = false;
   switch (peek()) {
   case tALL:
      consume(tALL);
      all = true;
      break;
   case tOTHERS:
      consume(tOTHERS);
      others = true;
      break;
   default:
      do {
         APUSH(names, p_name(0));
      } while (optional(tCOMMA));
      break;
   }

   const loc_t spec_loc = *CURRENT_LOC;

   consume(tCOLON);

   type_t type = p_type_mark(NULL);

   consume(tAFTER);

   type_t std_time = std_type(NULL, STD_TIME);
   tree_t delay = solve_types(nametab, p_expression(), std_time);

   consume(tSEMI);

   if (all || others) {
      const int ndecls = tree_decls(container);
      for (int i = 0; i < ndecls; i++) {
         tree_t sig = tree_decl(container, i);
         if (tree_kind(sig) != T_SIGNAL_DECL || !is_guarded_signal(sig)
             || !same_type_mark(tree_type(sig), type))
            continue;

         bool have = false;
         for (int j = 0; j < ndecls && !have; j++) {
            tree_t other = tree_decl(container, j);
            have = tree_kind(other) == T_DISCONNECT
               && tree_ident(other) == tree_ident(sig);
         }

         if (have && others)
            continue;
         else if (have)
            continue;   // An earlier specification takes precedence

         tree_t d = tree_new(T_DISCONNECT);
         tree_set_loc(d, &spec_loc);
         tree_set_ident(d, tree_ident(sig));
         tree_set_type(d, type);
         tree_set_delay(d, delay);
         tree_set_ref(d, sig);

         ident_t name = ident_prefix(tree_ident(sig), ident_new("disconnect"),
                                     '$');
         if (query_name(nametab, name, NULL) == 0)
            insert_name(nametab, d, name);

         tree_add_decl(container, d);
         sem_check(d, nametab);
      }

      return;
   }

   for (unsigned i = 0; i < names.count; i++) {
      tree_t resolved = solve_types(nametab, names.items[i], NULL);
      tree_t base_ref = name_to_ref(resolved);
      tree_t sig = (base_ref != NULL && tree_has_ref(base_ref))
         ? tree_ref(base_ref) : NULL;

      tree_t d = tree_new(T_DISCONNECT);
      tree_set_loc(d, tree_loc(resolved));
      tree_set_ident(d, sig != NULL ? tree_ident(sig)
                     : (base_ref != NULL ? tree_ident(base_ref)
                        : well_known(W_ERROR)));
      tree_set_type(d, type);
      tree_set_delay(d, delay);
      if (sig != NULL)
         tree_set_ref(d, tree_kind(resolved) == T_REF ? sig : resolved);

      if (sig != NULL) {
         // TODO: we should use insert_spec for this
         ident_t name = ident_prefix(tree_ident(sig), ident_new("disconnect"),
                                     '$');
         if (tree_kind(resolved) == T_REF || query_name(nametab, name, NULL) == 0)
            insert_name(nametab, d, name);
      }

      tree_add_decl(container, d);
      sem_check(d, nametab);
   }
   ACLEAR(names);
}

static void p_entity_class_entry_list(tree_t group)
{
   // entity_class [ <> ] { , entity_class [ <> ] }

   BEGIN("entity class entry list");

   do {
      p_entity_class();
      optional(tBOX);
   } while (optional(tCOMMA));
}

static tree_t p_group_template_declaration(void)
{
   // group identifier is ( entity_class_entry_list ) ;

   BEGIN("group template declaration");

   consume(tGROUP);

   tree_t g = tree_new(T_GROUP_TEMPLATE);
   tree_set_ident(g, p_identifier());

   consume(tIS);
   consume(tLPAREN);
   p_entity_class_entry_list(g);
   consume(tRPAREN);
   consume(tSEMI);

   tree_set_loc(g, CURRENT_LOC);
   insert_name(nametab, g, NULL);

   return g;
}

static void p_group_constituent_list(tree_t group)
{
   // group_constituent_list ::= group_constituent { , group_constituent }

   BEGIN("group constituent list");

   do {
      (void)p_name(0);   // Do nothing with groups currently
   } while (optional(tCOMMA));
}

static tree_t p_group_declaration(void)
{
   // group identifier : group_template_name ( group_constituent_list ) ;

   BEGIN("group declaration");

   consume(tGROUP);

   tree_t g = tree_new(T_GROUP);
   tree_set_ident(g, p_identifier());

   consume(tCOLON);

   ident_t template_name = p_identifier();
   tree_t template = resolve_name(nametab, CURRENT_LOC, template_name);
   if (template != NULL && tree_kind(template) != T_GROUP_TEMPLATE) {
      parse_error(CURRENT_LOC, "%pI does not name a group template",
                  template_name);
      template = NULL;
   }

   tree_set_ref(g, template);

   consume(tLPAREN);
   p_group_constituent_list(g);
   consume(tRPAREN);
   consume(tSEMI);

   tree_set_loc(g, CURRENT_LOC);
   insert_name(nametab, g, NULL);

   return g;
}

static void p_protected_type_body_declarative_item(tree_t body)
{
   // subprogram_declaration | subprogram_body | type_declaration
   //   | subtype_declaration | constant_declaration | variable_declaration
   //   | file_declaration | alias_declaration | attribute_declaration
   //   | attribute_specification | use_clause | group_template_declaration
   //   | group_declaration | 2008: subprogram_instantiation_declaration

   BEGIN("protected type body declarative item");

   switch (peek()) {
   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(body);
      else
         tree_add_decl(body, p_attribute_declaration());
      break;

   case tTYPE:
      p_type_declaration(body);
      break;

   case tSUBTYPE:
      tree_add_decl(body, p_subtype_declaration());
      break;

   case tCONSTANT:
      p_constant_declaration(body);
      break;

   case tALIAS:
      p_alias_declaration(body);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(body, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         tree_set_flag(spec, TREE_F_PROTECTED);
         if (peek() == tSEMI)
            tree_add_decl(body, p_subprogram_declaration(spec));
         else
            tree_add_decl(body, p_subprogram_body(spec));
      }
      break;

   case tVARIABLE:
      p_variable_declaration(body);
      break;

   case tUSE:
      p_use_clause(body, tree_add_decl);
      break;

   case tFILE:
      p_file_declaration(body);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(body, p_group_template_declaration());
      else
         tree_add_decl(body, p_group_declaration());
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(body, p_package_instantiation_declaration(NULL));
      else if (peek_nth(2) == tBODY) {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(body, p_package_body(NULL));
      }
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(body, p_package_declaration(NULL));
      }
      break;

   default:
      expect(tATTRIBUTE, tTYPE, tSUBTYPE, tCONSTANT, tFUNCTION, tPROCEDURE,
             tIMPURE, tPURE, tALIAS, tVARIABLE, tUSE, tFILE, tGROUP,
             STD(08, tPACKAGE));
   }
}

static void p_protected_type_body_declarative_part(tree_t body)
{
   // { protected_type_body_declarative_item }

   BEGIN("protected type body declarative part");

   while (not_at_items(tEND))
      p_protected_type_body_declarative_item(body);
}

static tree_t p_protected_type_body(ident_t id)
{
   // protected body protected_type_body_declarative_part end protected body
   //   [ simple name ]

   BEGIN("protected type body");

   consume(tPROTECTED);
   consume(tBODY);

   tree_t body = tree_new(T_PROT_BODY);
   tree_set_ident(body, id);
   tree_set_loc(body, CURRENT_LOC);

   tree_t decl = resolve_name(nametab, CURRENT_LOC, id);
   if (decl != NULL) {
      switch (tree_kind(decl)) {
      case T_PROT_BODY:   // Duplicate body will trigger an error later
         if (!tree_has_primary(decl)) {
            assert(error_count() > 0); // Fallout from previous error, ignore
            decl = NULL;
            break;
         }
         decl = tree_primary(decl);
         // Fall-through
      case T_PROT_DECL:
         tree_set_primary(body, decl);
         break;
      default:
         parse_error(CURRENT_LOC, "object %pI is not a protected type "
                     "declaration", id);
         decl = NULL;
      }
   }

   if (decl == NULL)
      tree_set_type(body, type_new(T_NONE));
   else {
      type_t type = tree_type(decl);
      assert(type_is_protected(type));
      tree_set_type(body, type);
   }

   insert_name(nametab, body, NULL);

   push_scope(nametab);

   if (decl != NULL) {
      insert_generics(nametab, decl);
      insert_decls(nametab, decl);
   }

   scope_set_prefix(nametab, id);
   scope_set_container(nametab, body);

   p_protected_type_body_declarative_part(body);

   consume(tEND);
   consume(tPROTECTED);
   consume(tBODY);

   p_trailing_label(id);

   tree_set_loc(body, CURRENT_LOC);
   sem_check(body, nametab);

   if (decl != NULL && tree_genmaps(decl) > 0) {
      // Body of a generic-mapped protected type
      map_protected_generics(decl);

      hash_t *map = get_generic_map(nametab);
      if (map != NULL)
         vhdl_instance_fixup(body, map);
   }

   pop_scope(nametab);
   return body;
}

static tree_t find_package_body_in(tree_t scope, tree_t pack)
{
   if (scope == NULL)
      return NULL;

   const int ndecls = tree_decls(scope);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(scope, i);
      if (tree_kind(d) == T_PACK_BODY && tree_has_primary(d)
          && tree_primary(d) == pack)
         return d;
      else if (tree_kind(d) == T_PACKAGE || tree_kind(d) == T_PACK_BODY) {
         tree_t sub = find_package_body_in(d, pack);
         if (sub != NULL)
            return sub;
      }
   }

   return NULL;
}

static tree_t find_package_body(tree_t pack)
{
   tree_t body = body_of(pack);
   if (body != NULL)
      return body;

   tree_t container = tree_container(pack);
   if (container != pack) {
      if (tree_kind(container) == T_PACKAGE) {
         tree_t cbody = body_of(container);
         if ((body = find_package_body_in(cbody, pack)) != NULL)
            return body;
      }
      if ((body = find_package_body_in(container, pack)) != NULL)
         return body;
   }

   tree_t region = find_enclosing(nametab, S_DECLARATIVE_REGION);
   if ((body = find_package_body_in(region, pack)) != NULL)
      return body;

   tree_t du = find_enclosing(nametab, S_DESIGN_UNIT);
   if (du != region && (body = find_package_body_in(du, pack)) != NULL)
      return body;

   return NULL;
}

static tree_t p_package_instantiation_declaration(tree_t unit)
{
   // 2008: package identifier is new name [ generic_map_aspect ] ;

   consume(tPACKAGE);

   ident_t id = p_identifier();

   consume(tIS);
   consume(tNEW);

   require_std(STD_08, "package instantiation declarations");

   ident_t unit_name = p_selected_identifier();
   tree_t pack = resolve_name(nametab, CURRENT_LOC, unit_name);

   if (pack != NULL && !is_uninstantiated_package(pack)) {
      parse_error(CURRENT_LOC, "unit %pI is not an uninstantiated package",
                  unit_name);
      pack = NULL;
   }

   tree_t new;
   if (unit != NULL) {
      // Package instantiation declaration as primary unit
      assert(tree_kind(unit) == T_DESIGN_UNIT);
      tree_change_kind(unit, T_PACK_INST);
      new = unit;

      ident_t qual = ident_prefix(lib_name(lib_work()), id, '.');
      tree_set_ident(new, qual);
   }
   else {
      new = tree_new(T_PACK_INST);
      tree_set_ident(new, id);
   }

   tree_t body = NULL;
   if (pack != NULL) {
      body = find_package_body(pack);
      if (package_needs_body(pack) && body == NULL)
         parse_error(CURRENT_LOC, "package %s cannot be instantiated until "
                     "its body has been analysed", istr(unit_name));

      instantiate_package(new, pack, body);
   }

   tree_set_ref(new, pack);

   if (peek() == tGENERIC)
      p_generic_map_aspect(new, new);

   consume(tSEMI);

   tree_set_loc(new, CURRENT_LOC);
   insert_name(nametab, new, NULL);

   sem_check(new, nametab);

   hash_t *map = get_generic_map(nametab);
   if (map != NULL)
      vhdl_instance_fixup(new, map);

   return new;
}

static tree_t p_element_array_mode_view_indication(void)
{
   // view ( name )

   BEGIN("element array mode view indication");

   consume(tVIEW);
   consume(tLPAREN);

   tree_t name = solve_types(nametab, p_name(0), NULL);

   consume(tRPAREN);

   return name;
}

static tree_t p_element_record_mode_view_indication(void)
{
   // view name

   BEGIN("element record mode view indication");

   consume(tVIEW);

   return solve_types(nametab, p_name(0), NULL);
}

static port_mode_t p_element_mode_view_indication(tree_t *name)
{
   // element_record_mode_view_indication | element_array_mode_view_indication

   BEGIN("element mode view indication");

   if (peek_nth(2) == tLPAREN) {
      *name = p_element_array_mode_view_indication();
      return PORT_ARRAY_VIEW;
   }
   else {
      *name = p_element_record_mode_view_indication();
      return PORT_RECORD_VIEW;
   }
}

static void p_mode_view_element_declaration(type_t view, type_t of)
{
   // record_element_list : element_mode_indication ;

   BEGIN("mode view element declaration");

   LOCAL_IDENT_LIST ids = p_identifier_list();

   consume(tCOLON);

   tree_t name = NULL;

   port_mode_t mode;
   if (peek() == tVIEW)
      mode = p_element_mode_view_indication(&name);
   else
      mode = p_mode();

   for (ident_list_t *it = ids; it != NULL; it = it->next) {
      tree_t elt = tree_new(T_VIEW_ELEMENT);
      tree_set_ident(elt, it->ident);
      tree_set_loc(elt, &(it->loc));
      tree_set_subkind(elt, mode);
      tree_set_value(elt, name);

      type_add_field(view, elt);

      tree_t f = resolve_field_name(nametab, &(it->loc), it->ident, of);
      if (f == NULL)
         tree_set_type(elt, type_new(T_NONE));
      else {
         tree_set_ref(elt, f);
         tree_set_type(elt, tree_type(f));
      }
   }

   consume(tSEMI);
}

static tree_t p_mode_view_declaration(void)
{
   // view identifier of subtype_indication is
   //   { mode_view_element_definition } end view [ mode_view_simple_name ] ;

   BEGIN("mode view declaration");

   consume(tVIEW);

   tree_t view = tree_new(T_VIEW_DECL);

   ident_t id = p_identifier();
   tree_set_ident(view, id);

   consume(tOF);

   type_t of = p_subtype_indication();

   type_t type = type_new(T_VIEW);
   type_set_ident(type, id);
   type_set_designated(type, of);

   tree_set_type(view, type);

   consume(tIS);

   if (type_is_record(of)) {
      while (not_at_token(tEND))
         p_mode_view_element_declaration(type, of);

      consume(tEND);
   }
   else {
      parse_error(CURRENT_LOC, "subtype indication of a mode view declaration "
                  "must denote a record type");
      drop_tokens_until(&state, tEND);
   }

   consume(tVIEW);

   p_trailing_label(id);

   consume(tSEMI);

   tree_set_loc(view, CURRENT_LOC);
   insert_name(nametab, view, NULL);
   sem_check(view, nametab);
   return view;
}

static void p_entity_declarative_item(tree_t entity)
{
   // subprogram_declaration | subprogram_body | type_declaration
   //   | subtype_declaration | constant_declaration | signal_declaration
   //   | shared_variable_declaration | file_declaration | alias_declaration
   //   | attribute_declaration | attribute_specification
   //   | disconnection_specification | use_clause | group_template_declaration
   //   | group_declaration | 2008: subprogram_instantiation_declaration
   //   | 2008: package_instantiation_declaration | 2019: mode_view_declaration

   BEGIN("entity declarative item");

   switch (peek()) {
   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(entity);
      else
         tree_add_decl(entity, p_attribute_declaration());
      break;

   case tTYPE:
      p_type_declaration(entity);
      break;

   case tSUBTYPE:
      tree_add_decl(entity, p_subtype_declaration());
      break;

   case tCONSTANT:
      p_constant_declaration(entity);
      break;

   case tALIAS:
      p_alias_declaration(entity);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(entity, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         if (peek() == tSEMI)
            tree_add_decl(entity, p_subprogram_declaration(spec));
         else
            tree_add_decl(entity, p_subprogram_body(spec));
      }
      break;

   case tUSE:
      p_use_clause(entity, tree_add_decl);
      break;

   case tDISCONNECT:
      p_disconnection_specification(entity);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(entity, p_group_template_declaration());
      else
         tree_add_decl(entity, p_group_declaration());
      break;

   case tSHARED:
      p_variable_declaration(entity);
      break;

   case tSIGNAL:
      p_signal_declaration(entity);
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(entity, p_package_instantiation_declaration(NULL));
      else if (peek_nth(2) == tBODY) {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(entity, p_package_body(NULL));
      }
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(entity, p_package_declaration(NULL));
      }
      break;

   case tVIEW:
      tree_add_decl(entity, p_mode_view_declaration());
      break;

   case tSTARTPSL:
      consume(tSTARTPSL);
      p_psl_declaration(entity);
      break;

   case tDEFAULT:
   case tSEQUENCE:
   case tPROPERTY:
      p_psl_declaration(entity);
      break;

   default:
      expect(tATTRIBUTE, tTYPE, tSUBTYPE, tCONSTANT, tFUNCTION, tPROCEDURE,
             tIMPURE, tPURE, tALIAS, tUSE, tDISCONNECT, tGROUP, tSHARED,
             tSIGNAL, STD(08, tPACKAGE), STD(19, tVIEW));
   }
}

static void p_entity_declarative_part(tree_t entity)
{
   // { entity_declarative_item }

   BEGIN("entity declarative part");

   while (not_at_items(tEND, tBEGIN))
      p_entity_declarative_item(entity);
}

static void p_subprogram_declarative_item(tree_t sub)
{
   // subprogram_declaration | subprogram_body | type_declaration
   //   | subtype_declaration | constant_declaration | variable_declaration
   //   | file_declaration | alias_declaration | attribute_declaration
   //   | attribute_specification | use_clause | group_template_declaration
   //   | group_declaration | 2008: subprogram_instantiation_declaration

   BEGIN("subprogram declarative item");

   parse_rearm(&state);
   switch (peek()) {
   case tVARIABLE:
      p_variable_declaration(sub);
      break;

   case tTYPE:
      p_type_declaration(sub);
      break;

   case tALIAS:
      p_alias_declaration(sub);
      break;

   case tCONSTANT:
      p_constant_declaration(sub);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(sub, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         tree_set_flag(spec, tree_flags(sub) & TREE_F_PROTECTED);
         if (peek() == tSEMI)
            tree_add_decl(sub, p_subprogram_declaration(spec));
         else
            tree_add_decl(sub, p_subprogram_body(spec));
      }
      break;

   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(sub);
      else
         tree_add_decl(sub, p_attribute_declaration());
      break;

   case tSUBTYPE:
      tree_add_decl(sub, p_subtype_declaration());
      break;

   case tUSE:
      p_use_clause(sub, tree_add_decl);
      break;

   case tFILE:
      p_file_declaration(sub);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(sub, p_group_template_declaration());
      else
         tree_add_decl(sub, p_group_declaration());
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(sub, p_package_instantiation_declaration(NULL));
      else if (peek_nth(2) == tBODY) {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(sub, p_package_body(NULL));
      }
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(sub, p_package_declaration(NULL));
      }
      break;

   default:
      expect(tVARIABLE, tTYPE, tALIAS, tCONSTANT, tFUNCTION, tPROCEDURE,
             tIMPURE, tPURE, tATTRIBUTE, tSUBTYPE, tUSE, tFILE, tGROUP,
             STD(08, tPACKAGE));
   }
}

static void p_subprogram_declarative_part(tree_t sub)
{
   // { subprogram_declarative_item }

   BEGIN("subprogram declarative part");

   while (not_at_items(tBEGIN))
      p_subprogram_declarative_item(sub);
}

static void p_sequence_of_statements(tree_t parent)
{
   // { sequential_statement }

   BEGIN("sequence of statements");

   while (not_at_token(tEND, tELSE, tELSIF, tWHEN))
      tree_add_stmt(parent, p_sequential_statement());
}

static void p_trailing_label(ident_t label)
{
   // [ label ]

   if ((peek() == tID) || (peek() == tSTRING)) {
      ident_t trailing = p_designator();
      if (label == NULL)
         parse_error(&state.last_loc, "unexpected trailing label for %s "
                     "without label", state.hint_str);
      else if (trailing != label)
         parse_error(&state.last_loc, "expected trailing %s label to match %pI",
                     state.hint_str, label);
   }
}

static type_t rewrite_anonymous_type_cb(type_t type, void *ctx)
{
   hash_t *map = ctx;
   return hash_get(map, type) ?: type;
}

static void conform_anonymous_types(tree_t body)
{
   // Replace the anonymous types in the interface list of a subprogram
   // body with those of the corresponding subprogram declaration

   hash_t *map = hash_new(16);

   if (find_anonymous_forward_decl(nametab, body, map) != NULL)
      tree_rewrite(body, NULL, NULL, rewrite_anonymous_type_cb, map);

   hash_free(map);
}

static tree_t p_subprogram_body(tree_t spec)
{
   // subprogram_specification is subprogram_declarative_part begin
   //   subprogram_statement_part end [ subprogram_kind ] [ designator ] ;

   EXTEND("subprogram body");

   consume(tIS);

   const tree_kind_t kind =
      (tree_kind(spec) == T_FUNC_DECL) ? T_FUNC_BODY : T_PROC_BODY;
   tree_change_kind(spec, kind);

   if (standard() >= STD_19 && tree_generics(spec) > 0)
      conform_anonymous_types(spec);

   insert_name(nametab, spec, NULL);

   push_scope(nametab);
   scope_set_subprogram(nametab, spec);

   insert_generics(nametab, spec);
   insert_ports(nametab, spec);

   sem_check(spec, nametab);

   if (tree_flags(spec) & TREE_F_KNOWS_SUBTYPE) {
      // LRM 19 section 4.2.1: an implicit subtype declaration is
      // created as the first declarative item when the function
      // includes a return identifier

      type_t sub = type_result(tree_type(spec));
      assert(type_kind(sub) == T_SUBTYPE);

      tree_t d = tree_new(T_SUBTYPE_DECL);
      tree_set_ident(d, type_ident(sub));
      tree_set_type(d, sub);
      tree_set_loc(d, CURRENT_LOC);

      insert_name(nametab, d, NULL);

      tree_add_decl(spec, d);
   }

   p_subprogram_declarative_part(spec);

   consume(tBEGIN);

   p_sequence_of_statements(spec);

   consume(tEND);

   pop_scope(nametab);

   if (scan(tFUNCTION, tPROCEDURE))
      consume(kind == T_FUNC_BODY ? tFUNCTION : tPROCEDURE);

   p_trailing_label(tree_ident(spec));
   consume(tSEMI);

   tree_set_loc(spec, CURRENT_LOC);
   return spec;
}

static tree_t p_subprogram_declaration(tree_t spec)
{
   // subprogram_specification ;

   EXTEND("subprogram declaration");

   insert_name(nametab, spec, NULL);

   consume(tSEMI);

   tree_set_loc(spec, CURRENT_LOC);
   sem_check(spec, nametab);
   return spec;
}

static void p_sensitivity_list(tree_t proc)
{
   // name { , name }

   BEGIN("sensitivity list");

   do {
      tree_t name = solve_types(nametab, p_name(0), NULL);
      tree_add_trigger(proc, name);
   } while (optional(tCOMMA));
}

static void p_process_declarative_item(tree_t proc)
{
   // subprogram_declaration | subprogram_body | type_declaration
   //   | subtype_declaration | constant_declaration | variable_declaration
   //   | file_declaration | alias_declaration | attribute_declaration
   //   | attribute_specification | use_clause | group_template_declaration
   //   | group_declaration | 2008: subprogram_instantiation_declaration

   BEGIN("process declarative item");

   parse_rearm(&state);
   switch (peek()) {
   case tVARIABLE:
      p_variable_declaration(proc);
      break;

   case tTYPE:
      p_type_declaration(proc);
      break;

   case tSUBTYPE:
      tree_add_decl(proc, p_subtype_declaration());
      break;

   case tCONSTANT:
      p_constant_declaration(proc);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(proc, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         if (peek() == tSEMI)
            tree_add_decl(proc, p_subprogram_declaration(spec));
         else
            tree_add_decl(proc, p_subprogram_body(spec));
      }
      break;

   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(proc);
      else
         tree_add_decl(proc, p_attribute_declaration());
      break;

   case tUSE:
      p_use_clause(proc, tree_add_decl);
      break;

   case tALIAS:
      p_alias_declaration(proc);
      break;

   case tFILE:
      p_file_declaration(proc);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(proc, p_group_template_declaration());
      else
         tree_add_decl(proc, p_group_declaration());
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(proc, p_package_instantiation_declaration(NULL));
      else if (peek_nth(2) == tBODY) {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(proc, p_package_body(NULL));
      }
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(proc, p_package_declaration(NULL));
      }
      break;

   default:
      expect(tVARIABLE, tTYPE, tSUBTYPE, tCONSTANT, tFUNCTION, tPROCEDURE,
             tIMPURE, tPURE, tATTRIBUTE, tUSE, tALIAS, tFILE, tGROUP,
             STD(08, tPACKAGE));
   }
}

static void p_process_declarative_part(tree_t proc)
{
   // { process_declarative_item }

   BEGIN("process declarative part");

   while (not_at_items(tBEGIN))
      p_process_declarative_item(proc);
}

static void p_process_statement_part(tree_t proc)
{
   // { sequential_statement }

   BEGIN("process statement part");

   p_sequence_of_statements(proc);
}

static void p_process_sensitivity_list(tree_t proc)
{
   // 2008: all | sensitivity_list

   BEGIN("process sensitivity list");

   if (peek() == tALL) {
      consume(tALL);

      tree_t all = tree_new(T_ALL);
      tree_set_loc(all, CURRENT_LOC);
      tree_add_trigger(proc, all);
   }
   else
      p_sensitivity_list(proc);
}

static tree_t p_process_statement(ident_t label)
{
   // [ process_label : ] [ postponed ] process [ ( sensitivity_list ) ] [ is ]
   //   process_declarative_part begin process_statement_part end [ postponed ]
   //   process [ label ] ;

   EXTEND("process statement");

   tree_t t = tree_new(T_PROCESS);

   const bool postponed = optional(tPOSTPONED);

   consume(tPROCESS);

   if (optional(tLPAREN)) {
      if (standard() < STD_08)
         p_sensitivity_list(t);
      else
         p_process_sensitivity_list(t);
      consume(tRPAREN);
   }

   optional(tIS);

   if (label == NULL) {
      tree_set_ident(t, get_implicit_label(t, nametab));
      tree_set_flag(t, TREE_F_SYNTHETIC_NAME);
   }
   else {
      tree_set_loc(t, CURRENT_LOC);
      tree_set_ident(t, label);
      insert_name(nametab, t, label);
   }

   push_scope(nametab);
   scope_set_container(nametab, t);
   scope_set_prefix(nametab, tree_ident(t));

   p_process_declarative_part(t);

   consume(tBEGIN);

   p_process_statement_part(t);

   consume(tEND);
   if (postponed)
      optional(tPOSTPONED);
   consume(tPROCESS);

   p_trailing_label(label);

   consume(tSEMI);

   pop_scope(nametab);

   tree_set_loc(t, CURRENT_LOC);

   if (postponed)
      tree_set_flag(t, TREE_F_POSTPONED);

   sem_check(t, nametab);
   return t;
}

static tree_t p_entity_statement(void)
{
   // concurrent_assertion_statement | concurrent_procedure_call_statement
   //   | process_statement

   BEGIN("entity statement");

   ident_t label = NULL;
   if ((peek() == tID) && (peek_nth(2) == tCOLON)) {
      label = p_identifier();
      consume(tCOLON);
   }

   switch (peek()) {
   case tASSERT:
      if (standard() >= STD_08)
         return p_psl_or_concurrent_assert(label);
      else
         return p_concurrent_assertion_statement(label);

   case tCOVER:
   case tASSUME:
   case tASSUMEG:
   case tRESTRICT:
   case tRESTRICTG:
   case tFAIRNESS:
   case tSTRONG:
      return p_psl_directive(label);

   case tPROCESS:
      return p_process_statement(label);

   case tID:
      return p_concurrent_procedure_call_statement(label, NULL);

   case tPOSTPONED:
      if (peek_nth(2) == tASSERT)
         return p_concurrent_assertion_statement(label);
      else if (peek_nth(2) == tPROCESS)
         return p_process_statement(label);
      else
         return p_concurrent_procedure_call_statement(label, NULL);

   default:
      expect(tASSERT, tPROCESS, tPOSTPONED);
      return tree_new(T_NULL);
   }
}

static void p_entity_statement_part(tree_t entity)
{
   // { entity_statement }

   BEGIN("entity statement part");

   while (not_at_items(tEND)) {
      if (peek() == tSTARTPSL)
         p_concurrent_statement_or_psl(entity);
      else
         tree_add_stmt(entity, p_entity_statement());
   }
}

static void p_entity_declaration(tree_t unit)
{
   // entity identifier is entity_header entity_declarative_part
   //   [ begin entity_statement_part ] end [ entity ] [ entity_simple_name ] ;

   BEGIN("entity declaration");

   tree_change_kind(unit, T_ENTITY);

   consume(tENTITY);

   ident_t id = p_identifier();
   tree_set_ident(unit, id);

   consume(tIS);

   push_scope(nametab);

   tree_set_loc(unit, CURRENT_LOC);
   insert_name(nametab, unit, id);

   push_scope(nametab);

   ident_t qual = ident_prefix(lib_name(lib_work()), id, '.');
   scope_set_prefix(nametab, qual);
   scope_set_container(nametab, unit);

   p_entity_header(unit);
   p_entity_declarative_part(unit);

   if (optional(tBEGIN))
      p_entity_statement_part(unit);

   consume(tEND);
   optional(tENTITY);
   p_trailing_label(id);
   consume(tSEMI);

   tree_set_ident(unit, qual);
   tree_set_loc(unit, CURRENT_LOC);

   sem_check(unit, nametab);

   pop_scope(nametab);
   pop_scope(nametab);
}

static tree_t p_component_declaration(void)
{
   // component identifier [ is ] [ generic_clause ] [ port_clause ]
   //   end component [ simple_name ] ;

   // 2019:
   // component identifier [ is ] [ generic_clause ] [ port_clause ]
   //   end [ component ] [ simple_name ] ;

   BEGIN("component declaration");

   tree_t c = tree_new(T_COMPONENT);

   consume(tCOMPONENT);
   tree_set_ident(c, p_identifier());
   optional(tIS);

   push_scope(nametab);

   if (peek() == tGENERIC) {
      p_generic_clause(c);
      insert_generics(nametab, c);
   }

   if (peek() == tPORT) {
      p_port_clause(c);
      insert_ports(nametab, c);
   }

   pop_scope(nametab);

   consume(tEND);
   if (peek() != tCOMPONENT)
      require_std(STD_19, "optional end component");
   else
      consume(tCOMPONENT);
   p_trailing_label(tree_ident(c));
   consume(tSEMI);

   tree_set_loc(c, CURRENT_LOC);
   insert_name(nametab, c, NULL);
   sem_check(c, nametab);
   return c;
}

static void p_package_declarative_item(tree_t pack)
{
   // subprogram_declaration | type_declaration | subtype_declaration
   //   | constant_declaration | signal_declaration
   //   | shared_variable_declaration | file_declaration | alias_declaration
   //   | component_declaration | attribute_declaration
   //   | attribute_specification | disconnection_specification | use_clause
   //   | group_template_declaration | group_declaration
   //   | 2008: package_instantiation_declaration
   //   | 2008: package_declaration | 2008: package_body
   //   | 2008: package_instantiation_declaration | 2019: mode_view_declaration
   //

   BEGIN("package declarative item");

   parse_rearm(&state);
   switch (peek()) {
   case tTYPE:
      p_type_declaration(pack);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW) {
         tree_t decl = p_subprogram_instantiation_declaration();
         if (decl != NULL) tree_add_decl(pack, decl);
      }
      else {
         tree_t spec = p_subprogram_specification();
         if (peek() == tSEMI)
            tree_add_decl(pack, p_subprogram_declaration(spec));
         else
            tree_add_decl(pack, p_subprogram_body(spec));
      }
      break;

   case tSUBTYPE:
      tree_add_decl(pack, p_subtype_declaration());
      break;

   case tSIGNAL:
      p_signal_declaration(pack);
      break;

   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(pack);
      else
         tree_add_decl(pack, p_attribute_declaration());
      break;

   case tCONSTANT:
      p_constant_declaration(pack);
      break;

   case tCOMPONENT:
      tree_add_decl(pack, p_component_declaration());
      break;

   case tFILE:
      p_file_declaration(pack);
      break;

   case tVARIABLE:
      require_std(STD_08, "variable declarations in packages");
      // Fall-through
   case tSHARED:
      p_variable_declaration(pack);
      break;

   case tALIAS:
      p_alias_declaration(pack);
      break;

   case tUSE:
      p_use_clause(pack, tree_add_decl);
      break;

   case tDISCONNECT:
      p_disconnection_specification(pack);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(pack, p_group_template_declaration());
      else
         tree_add_decl(pack, p_group_declaration());
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(pack, p_package_instantiation_declaration(NULL));
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(pack, p_package_declaration(NULL));
      }
      break;

   case tVIEW:
      tree_add_decl(pack, p_mode_view_declaration());
      break;

   default:
      expect(tTYPE, tFUNCTION, tPROCEDURE, tIMPURE, tPURE, tSUBTYPE, tSIGNAL,
             tATTRIBUTE, tCONSTANT, tCOMPONENT, tFILE, tSHARED,
             STD(08, tVARIABLE), tALIAS, tUSE,
             tDISCONNECT, tGROUP, tPACKAGE, STD(19, tVIEW));
   }
}

static void p_package_declarative_part(tree_t pack)
{
   // { package_declarative_item }

   BEGIN("package declarative part");

   while (not_at_items(tEND))
      p_package_declarative_item(pack);
}

static void p_package_header(tree_t unit)
{
   // 2008: [ generic_clause [ generic_map_aspect ; ] ]

   BEGIN("package header");

   if (peek() == tGENERIC) {
      p_generic_clause(unit);

      if (peek() == tGENERIC) {
         p_generic_map_aspect(unit, unit);
         consume(tSEMI);
      }

      insert_generics(nametab, unit);
   }
}

static tree_t p_package_declaration(tree_t unit)
{
   // package identifier is package_declarative_part end [ package ]
   //   [ simple_name ] ;
   //
   // 2008: package identifier is package_header package_declarative_part
   //   end [ package ] [ simple_name ] ;

   BEGIN("package declaration");

   consume(tPACKAGE);

   ident_t name = p_identifier(), qual = name;

   tree_t pack;
   if (unit != NULL) {
      // Package declaration as primary unit
      assert(tree_kind(unit) == T_DESIGN_UNIT);
      tree_change_kind(unit, T_PACKAGE);
      pack = unit;


      qual = ident_prefix(lib_name(lib_work()), name, '.');
      scope_set_prefix(nametab, qual);
   }
   else
      pack = tree_new(T_PACKAGE);

   tree_set_ident(pack, name);
   tree_set_loc(pack, CURRENT_LOC);

   insert_name(nametab, pack, NULL);

   push_scope(nametab);

   if (unit == NULL)
      scope_set_prefix(nametab, name);

   consume(tIS);

   push_scope(nametab);
   scope_set_container(nametab, pack);

   if (standard() >= STD_08)
      p_package_header(pack);

   p_package_declarative_part(pack);

   pop_scope(nametab);

   consume(tEND);
   optional(tPACKAGE);
   p_trailing_label(name);
   consume(tSEMI);

   tree_set_ident(pack, qual);
   tree_set_loc(pack, CURRENT_LOC);

   apply_package_fixups(pack);

   sem_check(pack, nametab);

   if (tree_genmaps(pack) > 0) {
      hash_t *map = get_generic_map(nametab);
      if (map != NULL) {
         vhdl_instance_fixup(pack, map);
         const int ndecls = tree_decls(pack);
         for (int i = 0; i < ndecls; i++) {
            tree_t d = tree_decl(pack, i);
            if (is_subprogram(d)) {
               tree_set_ident2(d, NULL);
               mangle_func(nametab, d);
            }
         }
      }
   }

   pop_scope(nametab);

   if (unit == NULL)
      sem_defer_pack_body(pack, nametab);

   return pack;
}

static ident_list_t *p_instantiation_list(void)
{
   // label { , label } | others | all

   switch (peek()) {
   case tID:
      return p_identifier_list();

   case tOTHERS:
      consume(tOTHERS);
      return NULL;

   case tALL:
      {
         consume(tALL);

         ident_list_t *result = NULL;
         ident_list_push(&result, well_known(W_ALL), state.last_loc);
         return result;
      }

   default:
      expect(tID, tOTHERS, tALL);
      return NULL;
   }
}

static ident_list_t *p_component_specification(ident_t *comp_name)
{
   // instantiation_list : name

   BEGIN("component specification");

   ident_list_t *ids = p_instantiation_list();
   consume(tCOLON);
   *comp_name = p_selected_identifier();

   return ids;
}

static void p_port_map_aspect(tree_t inst, tree_t unit)
{
   // port map ( association_list )

   BEGIN("port map aspect");

   consume(tPORT);
   consume(tMAP);
   consume(tLPAREN);

   p_port_association_list(inst, unit);

   consume(tRPAREN);
}

static void p_generic_map_aspect(tree_t inst, tree_t unit)
{
   // generic map ( association_list )

   BEGIN("generic map aspect");

   consume(tGENERIC);
   consume(tMAP);
   consume(tLPAREN);

   p_generic_association_list(inst, unit);

   consume(tRPAREN);
}

static tree_t p_entity_aspect(void)
{
   // entity name [ ( identifier) ] | configuration name | open

   switch (one_of(tENTITY, tCONFIGURATION, tOPEN)) {
   case tENTITY:
      {
         tree_t bind = tree_new(T_BINDING);
         tree_set_class(bind, C_ENTITY);
         tree_set_ident(bind, p_selected_identifier());
         if (optional(tLPAREN)) {
            tree_set_ident2(bind, p_identifier());
            consume(tRPAREN);
         }
         tree_set_loc(bind, CURRENT_LOC);

         return bind;
      }

   case tCONFIGURATION:
      {
         tree_t bind = tree_new(T_BINDING);
         tree_set_class(bind, C_CONFIGURATION);
         tree_set_ident(bind, p_selected_identifier());
         tree_set_loc(bind, CURRENT_LOC);

         return bind;
      }

   case tOPEN:
   default:
      return NULL;
   }
}

static tree_t p_binding_indication(tree_t comp, tree_t inherit)
{
   // [ use entity_aspect ] [ generic_map_aspect ] [ port_map_aspect ]

   BEGIN("binding indication");

   tree_t bind = NULL, unit = NULL;
   if (optional(tUSE)) {
      if ((bind = p_entity_aspect()) && (unit = find_binding(bind))) {
         if (tree_kind(unit) == T_ARCH && !tree_has_primary(unit)) {
            // In a scan the entity of the architecture may be missing
            unit = NULL;
         }
         else {
            tree_set_ref(bind, unit);
            unit = primary_unit_of(unit);
         }
      }
   }
   else if (comp != NULL && (peek() == tGENERIC || peek() == tPORT)) {
      // LRM 08 section 7.3.2.1: an incremental binding indication has no
      // entity aspect and is combined with the binding indication of
      // the configuration specification or the default binding
      // indication when the design is elaborated.  The formals are
      // looked up in the component here and by name in the bound entity
      // later.
      bind = tree_new(T_BINDING);
      tree_set_class(bind, C_DEFAULT);
      tree_set_loc(bind, CURRENT_LOC);
      unit = inherit != NULL ? primary_unit_of(inherit) : comp;
   }

   if (comp) {
      insert_generics(nametab, comp);
      insert_ports(nametab, comp);
   }

   if (peek() == tGENERIC) {
      if (bind == NULL) {
         consume(tGENERIC);
         parse_error(CURRENT_LOC, "sorry, binding indication with generic map "
                     "aspect and OPEN entity aspect is not yet supported");
         drop_tokens_until(&state, tRPAREN);
      }
      else
         p_generic_map_aspect(bind, unit);
   }

   if (peek() == tPORT) {
      if (bind == NULL) {
         consume(tPORT);
         parse_error(CURRENT_LOC, "sorry, binding indication with port map "
                     "aspect and OPEN entity aspect is not yet supported");
         drop_tokens_until(&state, tRPAREN);
      }
      else
         p_port_map_aspect(bind, unit);
   }

   if (bind != NULL)
      tree_set_loc(bind, CURRENT_LOC);

   return bind;
}

static tree_t bind_component_vunits(tree_t bind, bool have_bind, tree_t bcfg,
                                    const tree_list_t *vunits,
                                    const loc_t *loc)
{
   // Verification units are bound to the design entity bound to the
   // component instances (IEEE 1076-2008 sections 3.4.3 and 7.3.1)

   if (!have_bind) {
      parse_error(loc, "sorry, a verification unit binding indication "
                  "in a component configuration without a binding "
                  "indication is not supported");
      return bcfg;
   }
   else if (bind == NULL) {
      parse_error(loc, "verification unit binding indication cannot be "
                  "used with an open entity aspect");
      return bcfg;
   }
   else if (bcfg == NULL && tree_has_ref(bind)) {
      tree_t arch = NULL, unit = tree_ref(bind);
      switch (tree_kind(unit)) {
      case T_ARCH:
         arch = unit;
         break;
      case T_ENTITY:
         {
            ident_t qual = tree_ident(unit);
            lib_t lib = lib_find(ident_until(qual, '.'));
            if (lib == NULL || !(arch = find_default_arch(lib, qual)))
               parse_error(loc, "no suitable architecture for %s",
                           istr(qual));
         }
         break;
      default:
         parse_error(loc, "sorry, a verification unit binding indication "
                     "with a configuration entity aspect is not supported");
         break;
      }

      if (arch != NULL) {
         // An implicit block configuration for the architecture holds
         // the verification units
         bcfg = tree_new(T_BLOCK_CONFIG);
         tree_set_ident(bcfg, ident_rfrom(tree_ident(arch), '-'));
         tree_set_loc(bcfg, loc);
         tree_set_ref(bcfg, arch);
      }
   }

   bind_vunits(bcfg, vunits);
   return bcfg;
}

static void p_configuration_specification(tree_t parent)
{
   // for component_specification binding_indication ;

   BEGIN("configuration specification");

   consume(tFOR);

   ident_t comp_name;
   LOCAL_IDENT_LIST ids = p_component_specification(&comp_name);

   tree_t comp = resolve_name(nametab, CURRENT_LOC, comp_name);
   if (comp != NULL && tree_kind(comp) != T_COMPONENT) {
      parse_error(CURRENT_LOC, "%pI does not name a component", comp_name);
      comp = NULL;
   }

   push_scope(nametab);

   bool is_open = (peek() == tUSE && peek_nth(2) == tOPEN);
   tree_t bind = p_binding_indication(comp, NULL);
   if (!is_open && (bind == NULL || tree_class(bind) == C_DEFAULT))
      parse_error(CURRENT_LOC, "a binding indication in an explicit "
                  "configuration specification must contain an entity aspect");
   consume(tSEMI);

   // VHDL-2008 compound configuration specification
   tree_t bcfg = NULL;
   if (peek() == tUSE && peek_nth(2) == tVUNIT) {
      const loc_t vunit_loc = state.tokenq[state.tokenq_tail].loc;

      tree_list_t vunits = AINIT;
      while (peek() == tUSE && peek_nth(2) == tVUNIT)
         p_verification_unit_binding_indication(&vunits);

      config_name = scope_prefix(nametab);
      bcfg = bind_component_vunits(bind, true, NULL, &vunits, &vunit_loc);
      ACLEAR(vunits);

      consume(tEND);
      consume(tFOR);
      consume(tSEMI);
   }
   else if (standard() >= STD_08 && peek() == tEND && peek_nth(2) == tFOR) {
      consume(tEND);
      consume(tFOR);
      consume(tSEMI);
   }

   if (ids != NULL) {
      for (ident_list_t *it = ids; it != NULL; it = it->next) {
         tree_t t = tree_new(T_SPEC);
         tree_set_loc(t, &(it->loc));
         tree_set_ident(t, it->ident);
         tree_set_ident2(t, comp_name);
         tree_set_value(t, bind);
         tree_set_ref(t, comp);
         if (bcfg != NULL) tree_add_decl(t, bcfg);

         const spec_kind_t kind =
            it->ident == well_known(W_ALL) ? SPEC_ALL : SPEC_EXACT;

         tree_add_decl(parent, t);
         insert_spec(nametab, t, kind, it->ident, 1);
         sem_check(t, nametab);
      }
   }
   else {
      // Instantiation list was "others"
      tree_t t = tree_new(T_SPEC);
      tree_set_loc(t, CURRENT_LOC);
      tree_set_ident2(t, comp_name);
      tree_set_value(t, bind);
      tree_set_ref(t, comp);
      if (bcfg != NULL) tree_add_decl(t, bcfg);

      tree_add_decl(parent, t);
      insert_spec(nametab, t, SPEC_OTHERS, NULL, 1);
      sem_check(t, nametab);
   }

   pop_scope(nametab);
}

static void p_verification_unit_binding_indication(tree_list_t *list)
{
   // use vunit verification_unit_list ;

   BEGIN("verification unit binding indication");

   consume(tUSE);
   consume(tVUNIT);

   do {
      ident_t name = p_selected_identifier();
      const loc_t loc = *CURRENT_LOC;

      tree_t vu = find_vunit(name, &loc);
      if (vu == NULL)
         continue;
      else if (tree_has_ident2(vu)) {
         if (state.n_correct >= RECOVER_THRESH) {
            diag_t *d = diag_new(DIAG_ERROR, &loc);
            diag_printf(d, "verification unit %s is already bound to a "
                        "design unit", istr(name));
            diag_hint(d, tree_loc(vu), "%s declared here",
                      istr(ident_rfrom(tree_ident(vu), '.')));
            diag_lrm(d, STD_08, "7.3.4");
            diag_emit(d);
         }
      }
      else
         APUSH(*list, vu);
   } while (optional(tCOMMA));

   consume(tSEMI);
}

static void p_configuration_declarative_part(tree_t unit, tree_list_t *vunits)
{
   // use_clause | attribute_specification | group_declaration

   BEGIN("configuration declarative part");

   switch (peek()) {
   case tUSE:
      if (peek_nth(2) == tVUNIT)
         p_verification_unit_binding_indication(vunits);
      else
         p_use_clause(unit, tree_add_decl);
      break;

   case tATTRIBUTE:
      p_attribute_specification(unit);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(unit, p_group_template_declaration());
      else
         tree_add_decl(unit, p_group_declaration());
      break;

   default:
      expect(tUSE, tATTRIBUTE, tGROUP);
   }
}

static tree_t find_inherited_binding_unit(tree_t config, ident_list_t *ids,
                                          tree_t comp, bool for_block,
                                          bool *used_default)
{
   // For a component configuration with no entity aspect find the design
   // unit the instances are bound to by a configuration specification so
   // a block configuration within can be resolved

   if (used_default != NULL)
      *used_default = false;

   if (comp == NULL || !tree_has_ref(config))
      return NULL;

   tree_t block = tree_ref(config);
   switch (tree_kind(block)) {
   case T_ARCH:
   case T_BLOCK:
   case T_FOR_GENERATE:
      break;
   default:
      return NULL;
   }

   const int nstmts = tree_stmts(block);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(block, i);
      if (tree_kind(s) != T_INSTANCE || tree_class(s) != C_COMPONENT
          || !tree_has_ref(s) || tree_ref(s) != comp)
         continue;

      bool match = ids == NULL;
      for (ident_list_t *it = ids; it != NULL && !match; it = it->next)
         match = it->ident == well_known(W_ALL)
            || ident_casecmp(it->ident, tree_ident(s));
      if (!match)
         continue;

      if (tree_has_spec(s)) {
         tree_t spec = tree_spec(s);
         if (tree_has_value(spec) && tree_has_ref(tree_value(spec)))
            return tree_ref(tree_value(spec));
         return NULL;
      }

      // Default binding indication: return the default-bound entity so a
      // block configuration naming its architecture can be resolved
      ident_t name = ident_rfrom(tree_ident(comp), '.') ?: tree_ident(comp);
      ident_t qual = ident_prefix(lib_name(lib_work()), name, '.');
      tree_t entity = lib_get_qualified(qual);
      if (entity != NULL && tree_kind(entity) == T_ENTITY) {
         if (used_default != NULL)
            *used_default = true;
         return entity;
      }
      return NULL;
   }

   return NULL;
}

static void p_component_configuration(tree_t unit)
{
   // for component_specification [ binding_indication ; ]
   //   [ block_configuration ] end for ;

   BEGIN("component configuration");

   consume(tFOR);

   ident_t comp_name;
   LOCAL_IDENT_LIST ids = p_component_specification(&comp_name);

   tree_t comp = resolve_name(nametab, CURRENT_LOC, comp_name);
   if (comp != NULL && tree_kind(comp) != T_COMPONENT) {
      parse_error(CURRENT_LOC, "%pI does not name a component", comp_name);
      comp = NULL;
   }

   push_scope(nametab);

   // Without an entity aspect the binding is inherited from the
   // configuration specification or default binding indication
   tree_t inherit_unit = NULL, inherit_block = NULL;
   bool used_default = false;
   if (peek() != tUSE) {
      inherit_unit = find_inherited_binding_unit(unit, ids, comp, false, NULL);
      inherit_block = find_inherited_binding_unit(unit, ids, comp, true,
                                                  &used_default);
   }

   tree_t bind = NULL;
   bool have_bind = false;
   if (peek() != tEND && peek() != tFOR
       && !(peek() == tUSE && peek_nth(2) == tVUNIT)) {
      bind = p_binding_indication(comp, inherit_unit);
      have_bind = true;
      consume(tSEMI);
   }

   if (comp != NULL && (!have_bind || (bind != NULL && !tree_has_ref(bind)
                                       && !tree_has_ident(bind)))) {
      if (bind == NULL) {
         bind = tree_new(T_BINDING);
         tree_set_class(bind, C_DEFAULT);
         tree_set_loc(bind, CURRENT_LOC);
      }
   }
   else {
      inherit_block = NULL;
      used_default = false;
   }

   tree_list_t vunits = AINIT;
   peek();
   const loc_t vunit_loc = state.tokenq[state.tokenq_tail].loc;
   while (peek() == tUSE && peek_nth(2) == tVUNIT)
      p_verification_unit_binding_indication(&vunits);

   tree_t bcfg = NULL;
   if (peek() == tFOR) {
      tree_t of = bind != NULL && tree_has_ref(bind) ? tree_ref(bind)
         : inherit_block;
      if (used_default && standard() < STD_08)
         parse_error(CURRENT_LOC, "component configuration without an "
                     "explicit binding indication cannot contain a block "
                     "configuration before VHDL-2008");
      bcfg = p_block_configuration(of);
   }

   if (vunits.count > 0)
      bcfg = bind_component_vunits(bind, have_bind, bcfg, &vunits,
                                   &vunit_loc);
   ACLEAR(vunits);

   if (ids != NULL) {
      for (ident_list_t *it = ids; it != NULL; it = it->next) {
         tree_t t = tree_new(T_SPEC);
         tree_set_loc(t, &(it->loc));
         tree_set_ident(t, it->ident);
         tree_set_ident2(t, comp_name);
         tree_set_value(t, bind);
         tree_set_ref(t, comp);
         if (bcfg != NULL) tree_add_decl(t, bcfg);

         const spec_kind_t kind =
            it->ident == well_known(W_ALL) ? SPEC_ALL : SPEC_EXACT;

         tree_add_decl(unit, t);
         sem_check(t, nametab);
         insert_spec(nametab, t, kind, it->ident, 1);
      }
   }
   else {
      // Instantiation list was "others"
      tree_t t = tree_new(T_SPEC);
      tree_set_loc(t, CURRENT_LOC);
      tree_set_ident2(t, comp_name);
      tree_set_value(t, bind);
      tree_set_ref(t, comp);
      if (bcfg != NULL) tree_add_decl(t, bcfg);

      tree_add_decl(unit, t);
      sem_check(t, nametab);
      insert_spec(nametab, t, SPEC_OTHERS, NULL, 1);
   }

   pop_scope(nametab);

   consume(tEND);
   consume(tFOR);
   consume(tSEMI);
}

static void p_configuration_item(tree_t unit)
{
   // block_configuration | component_configuration

   BEGIN("configuration item");

   const token_t third = peek_nth(3);
   if ((third == tCOLON) || (third == tCOMMA))
      p_component_configuration(unit);
   else
      tree_add_decl(unit, p_block_configuration(NULL));
}

static tree_t p_index_specification(void)
{
   // discrete_range | expression

   tree_t head = p_expression();

   if (scan(tTO, tDOWNTO))
      return p_discrete_range(head);
   else
      return head;
}

static void p_block_specification(tree_t b)
{
   // label | label [ ( index_specification ) ]

   BEGIN("block specification");

   ident_t id = p_identifier();
   tree_set_ident(b, id);

   if (optional(tLPAREN)) {
      tree_t index = p_index_specification();
      if (tree_kind(index) == T_RANGE)
         tree_add_range(b, index);
      else
         tree_set_value(b, index);
      consume(tRPAREN);
   }
}

static tree_t find_generate_alternative(tree_t config, tree_t gen)
{
   // The index specification of a block configuration for an if or case
   // generate statement is the label of an alternative

   ident_t label = NULL;
   if (tree_has_value(config)) {
      tree_t value = tree_value(config);
      if (tree_kind(value) == T_REF)
         label = tree_ident(value);
   }

   if (tree_kind(gen) == T_IF_GENERATE) {
      const int nconds = tree_conds(gen);
      if (label == NULL)
         return tree_cond(gen, 0);

      for (int i = 0; i < nconds; i++) {
         tree_t c = tree_cond(gen, i);
         if (tree_has_ident(c) && ident_casecmp(tree_ident(c), label)) {
            tree_set_ref(tree_value(config), c);
            return c;
         }
      }
   }
   else {
      const int nalts = tree_stmts(gen);
      for (int i = 0; i < nalts; i++) {
         tree_t a = tree_stmt(gen, i);
         if (label != NULL && tree_has_ident(a)
             && ident_casecmp(tree_ident(a), label)) {
            tree_set_ref(tree_value(config), a);
            return a;
         }
      }
   }

   parse_error(tree_loc(config), "no alternative with label %s in "
               "generate statement %s", label ? istr(label) : "(none)",
               istr(tree_ident(gen)));
   return NULL;
}

static tree_t p_block_configuration(tree_t of)
{
   // for block_specification { use_clause } { configuration_item } end for ;

   BEGIN("block configuration");

   consume(tFOR);

   tree_t b = tree_new(T_BLOCK_CONFIG);
   p_block_specification(b);

   push_scope(nametab);

   tree_t sub = NULL;
   if (of != NULL) {
      switch (tree_kind(of)) {
      case T_ENTITY:
         {
            ident_t qual = ident_prefix(tree_ident(of), tree_ident(b), '-');
            if ((sub = lib_get_qualified(qual)) == NULL)
               parse_error(CURRENT_LOC, "cannot find architecture %pI of "
                           "entity %pI", tree_ident(b), tree_ident(of));
         }
         break;
      case T_ARCH:
         {
            ident_t expect = ident_rfrom(tree_ident(of), '-');
            if (!ident_casecmp(tree_ident(b), expect))
               parse_error(CURRENT_LOC, "block specification label %pI does "
                           "not match architecture name %pI", tree_ident(b),
                           expect);
            else
               sub = of;
         }
         break;
      default:
         fatal_trace("unexpected unit type %pK in block configuration", of);
         break;
      }
   }
   else
      sub = resolve_name(nametab, CURRENT_LOC, tree_ident(b));

   if (sub != NULL && !is_implicit_block(sub)) {
      parse_error(CURRENT_LOC, "%pI is not a block that can be configured",
                  tree_ident(b));
      sub = NULL;
   }

   if (sub != NULL) {
      tree_set_ref(b, sub);

      switch (tree_kind(sub)) {
      case T_IF_GENERATE:
         sub = find_generate_alternative(b, sub);
         break;
      case T_CASE_GENERATE:
         sub = find_generate_alternative(b, sub);
         break;
      case T_FOR_GENERATE:
         {
            type_t index_type = tree_type(tree_decl(sub, 0));
            if (tree_has_value(b)) {
               // Index specification of a single iteration
               tree_set_value(b, solve_types(nametab, tree_value(b), index_type));
            }
            else if (tree_ranges(b) > 0) {
               tree_t r = tree_range(b, 0);
               if (tree_subkind(r) != RANGE_EXPR)
                  solve_types(nametab, r, index_type);
            }
         }
         break;
      default:
         break;
      }

      if (sub != NULL)
         insert_names_for_config(nametab, sub);
   }
   else
      suppress_errors(nametab);

   while (peek() == tUSE)
      p_use_clause(b, tree_add_decl);

   while (not_at_token(tEND))
      p_configuration_item(b);

   if (sub != NULL) {
      const int nstmts = tree_stmts(sub);
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(sub, i);
         if (tree_kind(s) == T_INSTANCE)
            query_spec(nametab, s);
      }

   }

   pop_scope(nametab);

   consume(tEND);
   consume(tFOR);
   consume(tSEMI);

   tree_set_loc(b, CURRENT_LOC);
   sem_check(b, nametab);
   return b;
}

static ident_t p_entity_name(tree_t *entity)
{
   // name

   BEGIN("entity name");

   ident_t ename = p_selected_identifier();

   ident_t qual = ename;
   if (ident_runtil(ename, '.') == ename)
      qual = ident_prefix(lib_name(lib_work()), ename, '.');

   *entity = resolve_name(nametab, CURRENT_LOC, qual);

   if (*entity != NULL && tree_kind(*entity) != T_ENTITY) {
      diag_t *d = diag_new(DIAG_ERROR, CURRENT_LOC);
      diag_printf(d, "%s%pI is not an entity",
                  is_design_unit(*entity) ? "design unit " : "", ename);
      diag_hint(d, tree_loc(*entity), "%pI is a %pC", ename, *entity);
      diag_emit(d);
      *entity = NULL;
      return ename;
   }

   return ename;
}

static void p_configuration_declaration(tree_t unit)
{
   // configuration identifier of name is configuration_declarative_part
   //   block_configuration end [ configuration ] [ simple_name ] ;

   BEGIN("configuration declaration");

   consume(tCONFIGURATION);

   tree_change_kind(unit, T_CONFIGURATION);

   ident_t id = p_identifier();
   tree_set_ident(unit, id);

   push_scope(nametab);

   consume(tOF);

   tree_t of = NULL;
   ident_t ename = p_entity_name(&of);
   tree_set_ident2(unit, ename);

   if (of != NULL) {
      tree_set_primary(unit, of);
      insert_name(nametab, of, ename);
      insert_decls(nametab, of);
   }

   consume(tIS);

   config_name = ident_prefix(lib_name(lib_work()), id, '.');

   tree_list_t vunits = AINIT;
   while (not_at_token(tFOR))
      p_configuration_declarative_part(unit, &vunits);

   tree_t bcfg = p_block_configuration(of);
   tree_add_decl(unit, bcfg);

   // Verification units in the configuration declarative part are bound
   // to the root design entity (IEEE 1076-2008 section 3.4.1)
   bind_vunits(bcfg, &vunits);
   ACLEAR(vunits);

   consume(tEND);
   optional(tCONFIGURATION);
   p_trailing_label(id);
   consume(tSEMI);

   pop_scope(nametab);

   tree_set_loc(unit, CURRENT_LOC);
   sem_check(unit, nametab);

   tree_set_ident(unit, ident_prefix(lib_name(lib_work()), id, '.'));
}

static void p_context_declaration(tree_t unit)
{
   // 2008: context identifier is context_clause end [ context ]
   //       [ context_simple_name ] ;

   BEGIN("context declaration");

   consume(tCONTEXT);

   tree_change_kind(unit, T_CONTEXT);

   ident_t id = p_identifier();
   tree_set_ident(unit, ident_prefix(lib_name(lib_work()), id, '.'));

   consume(tIS);

   push_scope(nametab);

   // LRM 08 section 13.1 forbids preceeding context clause
   if (tree_contexts(unit) != 3)     // Implicit WORK and STD
      parse_error(tree_loc(tree_context(unit, 3)), "context clause preceeding "
                  "context declaration must be empty");

   p_context_clause(unit);

   consume(tEND);
   optional(tCONTEXT);
   p_trailing_label(id);
   consume(tSEMI);

   tree_set_loc(unit, CURRENT_LOC);
   sem_check(unit, nametab);

   pop_scope(nametab);
}

static void p_primary_unit(tree_t unit)
{
   // entity_declaration | configuration_declaration | package_declaration
   //   | 2008: package_instantiation_declaration

   BEGIN("primary unit");

   switch (peek()) {
   case tENTITY:
      p_entity_declaration(unit);
      break;

   case tPACKAGE:
      if (standard() >= STD_08 && peek_nth(4) == tNEW)
         p_package_instantiation_declaration(unit);
      else
         p_package_declaration(unit);
      break;

   case tCONFIGURATION:
      p_configuration_declaration(unit);
      break;

   case tCONTEXT:
      p_context_declaration(unit);
      break;

   default:
      expect(tENTITY, tPACKAGE, tCONFIGURATION);
   }
}

static void p_block_declarative_item(tree_t parent)
{
   // subprogram_declaration | subprogram_body
   //   | 2008: package_instantiation_declaration | type_declaration
   //   | subtype_declaration | constant_declaration | signal_declaration
   //   | shared_variable_declaration | file_declaration | alias_declaration
   //   | component_declaration | attribute_declaration
   //   | attribute_specification | configuration_specification
   //   | disconnection_specification | use_clause | group_template_declaration
   //   | group_declaration | 2008: subprogram_instantiation_declaration
   //   | 2008: psl_clock_declaration | 2008: package_declaration
   //   | 2019: mode_view_declaration

   BEGIN("block declarative item");

   parse_rearm(&state);
   switch (peek()) {
   case tSIGNAL:
      p_signal_declaration(parent);
      break;

   case tTYPE:
      p_type_declaration(parent);
      break;

   case tSUBTYPE:
      tree_add_decl(parent, p_subtype_declaration());
      break;

   case tFILE:
      p_file_declaration(parent);
      break;

   case tCONSTANT:
      p_constant_declaration(parent);
      break;

   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(parent, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         if (peek() == tSEMI)
            tree_add_decl(parent, p_subprogram_declaration(spec));
         else
            tree_add_decl(parent, p_subprogram_body(spec));
      }
      break;

   case tALIAS:
      p_alias_declaration(parent);
      break;

   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(parent);
      else
         tree_add_decl(parent, p_attribute_declaration());
      break;

   case tFOR:
      p_configuration_specification(parent);
      break;

   case tCOMPONENT:
      tree_add_decl(parent, p_component_declaration());
      break;

   case tUSE:
      p_use_clause(parent, tree_add_decl);
      break;

   case tSHARED:
      p_variable_declaration(parent);
      break;

   case tDISCONNECT:
      p_disconnection_specification(parent);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(parent, p_group_template_declaration());
      else
         tree_add_decl(parent, p_group_declaration());
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(parent, p_package_instantiation_declaration(NULL));
      else if (peek_nth(2) == tBODY) {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(parent, p_package_body(NULL));
      }
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(parent, p_package_declaration(NULL));
      }
      break;

   case tSTARTPSL:
      consume(tSTARTPSL);
      p_psl_declaration(parent);
      break;

   case tDEFAULT:
   case tSEQUENCE:
   case tPROPERTY:
   case tENDPOINT:
      p_psl_declaration(parent);
      break;

   case tVIEW:
      tree_add_decl(parent, p_mode_view_declaration());
      break;

   default:
      expect(tSIGNAL, tTYPE, tSUBTYPE, tFILE, tCONSTANT, tFUNCTION, tIMPURE,
             tPURE, tPROCEDURE, tALIAS, tATTRIBUTE, tFOR, tCOMPONENT, tUSE,
             tSHARED, tDISCONNECT, tGROUP, STD(08, tPACKAGE), STD(19, tVIEW));
   }
}

static tree_t p_target(tree_t name)
{
   // name | aggregate

   BEGIN("target");

   if (name == NULL) {
      if (peek() == tLPAREN)
         return p_aggregate();
      else
         return p_name(0);
   }
   else
      return name;
}

static tree_t p_simple_variable_assignment(ident_t label, tree_t name)
{
   // [ label : ] target := expression ;
   // 2019: [ label : ] target := conditional_or_unaffected_expression ;

   EXTEND("simple variable assignment");

   tree_t target = p_target(name);

   consume(tWALRUS);

   tree_t value = p_conditional_or_unaffected_expression(STD_08);

   tree_t t = tree_new(T_VAR_ASSIGN);
   tree_set_target(t, (target = solve_target_safe(target, value)));
   tree_set_value(t, solve_known_subtype_safe(value, target));

   consume(tSEMI);

   tree_set_loc(t, CURRENT_LOC);
   ensure_labelled(t, label);

   sem_check(t, nametab);
   return t;
}

static void p_selected_expressions(tree_t stmt, tree_t target)
{
   // { expression when choices , } expression when choices

   BEGIN("selected waveforms");

   // The selector has no type if it names a design unit or label
   tree_t selector = tree_value(stmt);
   type_t with_type =
      tree_has_type(selector) ? tree_type(selector) : type_new(T_NONE);

   do {
      tree_t expr = p_expression();

      if (!tree_has_type(target))
         target = solve_target_safe(target, expr);

      tree_t a = tree_new(T_VAR_ASSIGN);
      tree_set_target(a, target);
      tree_set_value(a, solve_known_subtype_safe(expr, target));

      sem_check(a, nametab);

      consume(tWHEN);

      tree_t alt = tree_new(T_ALTERNATIVE);
      tree_add_stmt(alt, a);

      p_choices(alt, NULL, with_type);

      tree_set_loc(alt, CURRENT_LOC);
      tree_add_stmt(stmt, alt);
   } while (optional(tCOMMA));
}

static tree_t p_selected_variable_assignment(ident_t label)
{
   // with expression select [ ? ] target := selected_expressions ;

   BEGIN("selected variable assignment");

   require_std(STD_08, "selected variable assignment");

   consume(tWITH);

   tree_t value = solve_types(nametab, p_expression(), NULL);

   consume(tSELECT);

   tree_kind_t kind = T_SELECT;
   if (optional(tQUESTION))
      kind = T_MATCH_SELECT;

   tree_t t = tree_new(kind);
   tree_set_value(t, value);

   tree_t target = p_target(NULL);

   // This is the easiest place to disambiguate variable and signal
   // assignment without a deep lookahead
   switch (one_of(tWALRUS, tLE)) {
   case tLE:
      p_selected_waveforms(t, target, NULL);
      break;

   case tWALRUS:
   default:
      p_selected_expressions(t, target);
      break;
   }

   consume(tSEMI);

   tree_set_loc(t, CURRENT_LOC);
   ensure_labelled(t, label);

   sem_check(t, nametab);
   return t;
}

static tree_t p_variable_assignment_statement(ident_t label, tree_t name)
{
   // [ label : ] simple_variable_assignment
   //   | 2008: [ label : ] conditional_variable_assignment
   //   | 2008: [ label : ] selected_variable_assignment

   EXTEND("variable assignment statement");

   if (name == NULL && peek() == tWITH)
      return p_selected_variable_assignment(label);
   else
      return p_simple_variable_assignment(label, name);
}

static tree_t p_waveform_element(tree_t target, tree_t head)
{
   // expression [ after expression ] | null [ after expression ]

   BEGIN_WITH_HEAD("waveform element", head);

   tree_t w = tree_new(T_WAVEFORM);

   if (head != NULL || !optional(tNULL)) {
      tree_t value = head ?: p_expression();
      tree_set_value(w, solve_known_subtype_safe(value, target));
   }

   if (optional(tAFTER)) {
      type_t std_time = std_type(NULL, STD_TIME);
      tree_t delay = solve_types(nametab, p_expression(), std_time);
      tree_set_delay(w, delay);
   }

   tree_set_loc(w, CURRENT_LOC);
   return w;
}

static void p_waveform(tree_t stmt, tree_t target, tree_t head)
{
   // waveform_element { , waveform_element } | unaffected

   BEGIN_WITH_HEAD("waveform", head);

   if (head == NULL && optional(tUNAFFECTED))
      return;

   do {
      tree_add_waveform(stmt, p_waveform_element(target, head));
      head = NULL;
   } while (optional(tCOMMA));

   tree_set_loc(stmt, CURRENT_LOC);
}

static tree_t p_delay_mechanism(void)
{
   // transport | [ reject expression ] inertial

   BEGIN("delay mechanism");

   switch (peek()) {
   case tTRANSPORT:
      consume(tTRANSPORT);
      return get_time(0, CURRENT_LOC);

   case tREJECT:
      {
         consume(tREJECT);
         tree_t t = p_expression();
         consume(tINERTIAL);
         return t;
      }

   case tINERTIAL:
      consume(tINERTIAL);
      return NULL;

   default:
      return NULL;
   }
}

static port_mode_t p_force_mode(void)
{
   // in | out

   BEGIN("force mode");

   switch (peek()) {
   case tIN: consume(tIN); return PORT_IN;
   case tOUT: consume(tOUT); return PORT_OUT;
   default: return PORT_INVALID;
   }
}

static tree_t p_simple_force_assignment(ident_t label, tree_t target)
{
   // target <= force [ force_mode ] conditional_or_unaffected_expression ;

   EXTEND("simple force assignment");

   consume(tFORCE);

   require_std(STD_08, "simple force assignments");

   type_t target_type;
   if (tree_kind(target) == T_AGGREGATE) {
      parse_error(CURRENT_LOC, "target of a simple force assignment may "
                  "not be an aggregate");
      tree_set_type(target, (target_type = type_new(T_NONE)));
   }
   else {
      // The target has no type if it does not denote an object
      target = solve_types(nametab, target, NULL);
      target_type = get_type_or_null(target) ?: type_new(T_NONE);
   }

   tree_t t = tree_new(T_FORCE);
   tree_set_target(t, target);
   tree_set_subkind(t, p_force_mode());

   tree_t expr = p_conditional_or_unaffected_expression(STD_08);
   tree_set_value(t, solve_types(nametab, expr, target_type));

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_simple_release_assignment(ident_t label, tree_t target)
{
   // target <= release [ force_mode ] ;

   EXTEND("simple force assignment");

   consume(tRELEASE);

   require_std(STD_08, "simple release assignments");

   type_t target_type;
   if (tree_kind(target) == T_AGGREGATE) {
      parse_error(CURRENT_LOC, "target of a simple release assignment may "
                  "not be an aggregate");
      tree_set_type(target, (target_type = type_new(T_NONE)));
   }
   else {
      target = solve_types(nametab, target, NULL);
      target_type = get_type_or_null(target);
   }

   tree_t t = tree_new(T_RELEASE);
   tree_set_target(t, target);
   tree_set_subkind(t, p_force_mode());

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_signal_assignment_statement(ident_t label, tree_t name)
{
   // [ label : ] target <= [ delay_mechanism ] waveform ;

   EXTEND("signal assignment statement");

   tree_t target = p_target(name);

   consume(tLE);

   switch (peek()) {
   case tFORCE: return p_simple_force_assignment(label, target);
   case tRELEASE: return p_simple_release_assignment(label, target);
   default: break;
   }

   tree_t reject = p_delay_mechanism();

   tree_t expr = NULL;
   if (not_at_token(tNULL, tUNAFFECTED)) {
      expr = p_expression();
      target = solve_target_safe(target, expr);
   }
   else
      target = solve_types(nametab, target, NULL);

   tree_t t = tree_new(T_SIGNAL_ASSIGN);
   tree_set_target(t, target);

   p_waveform(t, target, expr);

   if (peek() == tWHEN) {
      require_std(STD_08, "conditional signal assignment statements");

      tree_t stmt = tree_new(T_COND_ASSIGN);
      tree_set_target(stmt, target);

      p_conditional_waveforms(stmt, target, t);

      const int nconds = tree_conds(stmt);
      for (int i = 0; i < nconds; i++) {
         tree_t c = tree_cond(stmt, i);
         assert(tree_stmts(c) == 1);
         set_delay_mechanism(tree_stmt(c, 0), reject);
      }

      t = stmt;
   }
   else
      set_delay_mechanism(t, reject);

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static void p_sensitivity_clause(tree_t wait)
{
   // on sensitivity_list

   BEGIN("sensitivity clause");

   consume(tON);
   p_sensitivity_list(wait);
}

static void p_condition_clause(tree_t wait)
{
   // until condition

   BEGIN("condition clause");

   consume(tUNTIL);

   tree_set_value(wait, p_condition());
}

static void p_timeout_clause(tree_t wait)
{
   // for expression

   BEGIN("timeout clause");

   consume(tFOR);

   type_t std_time = std_type(NULL, STD_TIME);
   tree_t delay = solve_types(nametab, p_expression(), std_time);
   tree_set_delay(wait, delay);
}

static tree_t p_wait_statement(ident_t label)
{
   // [ label : ] wait [ sensitivity_clause ] [ condition_clause ]
   //   [ timeout_clause ] ;

   EXTEND("wait statement");

   tree_t t = tree_new(T_WAIT);

   consume(tWAIT);

   if (peek() == tON)
      p_sensitivity_clause(t);

   if (peek() == tUNTIL)
      p_condition_clause(t);

   if (peek() == tFOR)
      p_timeout_clause(t);

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_assertion_statement(ident_t label)
{
   // [ label : ] assertion ;

   EXTEND("assertion statement");

   tree_t t = p_assertion();
   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_report_statement(ident_t label)
{
   // [ label : ] report expression [ severity expression ] ;

   EXTEND("report statement");

   tree_t t = tree_new(T_REPORT);

   consume(tREPORT);

   type_t std_string = std_type(NULL, STD_STRING);
   tree_t m = solve_types(nametab, p_expression(), std_string);
   tree_set_message(t, m);

   if (optional(tSEVERITY)) {
      type_t std_severity = std_type(NULL, STD_SEVERITY_LEVEL);
      tree_t s = solve_types(nametab, p_expression(), std_severity);
      tree_set_severity(t, s);
   }

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_if_statement(ident_t label)
{
   // [ label : ] if condition then sequence_of_statements
   //   { elsif condition then sequence_of_statements }
   //   [ else sequence_of_statements ] end if [ label ] ;

   EXTEND("if statement");

   tree_t t = tree_new(T_IF);
   consume(tIF);

   tree_t c0 = tree_new(T_COND_STMT);
   tree_set_value(c0, p_condition());
   tree_add_cond(t, c0);

   consume(tTHEN);

   p_sequence_of_statements(c0);

   tree_set_loc(c0, CURRENT_LOC);

   while (optional(tELSIF)) {
      tree_t c = tree_new(T_COND_STMT);
      tree_set_value(c, p_condition());
      tree_add_cond(t, c);

      consume(tTHEN);

      p_sequence_of_statements(c);

      tree_set_loc(c, CURRENT_LOC);
   }

   if (optional(tELSE)) {
      tree_t c = tree_new(T_COND_STMT);
      tree_add_cond(t, c);

      p_sequence_of_statements(c);

      tree_set_loc(c, CURRENT_LOC);
   }

   consume(tEND);
   consume(tIF);
   p_trailing_label(label);
   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_null_statement(ident_t label)
{
   // [ label : ] null ;

   EXTEND("null statement");

   consume(tNULL);
   consume(tSEMI);

   tree_t t = tree_new(T_NULL);
   set_label_and_loc(t, label, CURRENT_LOC);
   return t;
}

static void p_parameter_specification(tree_t loop, tree_kind_t pkind)
{
   // identifier in discrete_range

   BEGIN("paremeter specification");

   ident_t id = p_identifier();
   const loc_t id_loc = state.last_loc;

   consume(tIN);

   tree_t r = solve_types(nametab, p_discrete_range(NULL), NULL);
   convert_universal_bounds(r);
   tree_add_range(loop, r);

   // LRM 08 section 10.10: the loop parameter is an object whose type
   // is the base type of the discrete range
   type_t base = type_base_recur(tree_type(r));

   tree_t constraint = tree_new(T_CONSTRAINT);
   tree_set_subkind(constraint, C_RANGE);
   tree_add_range(constraint, r);

   type_t sub = type_new(T_SUBTYPE);
   type_set_base(sub, base);
   type_set_constraint(sub, constraint);

   tree_t param = tree_new(pkind);
   tree_set_ident(param, id);
   tree_set_type(param, sub);
   tree_set_loc(param, &id_loc);
   tree_set_class(param, C_CONSTANT);
   tree_set_subkind(param, PORT_IN);

   tree_add_decl(loop, param);

   insert_name(nametab, param, NULL);
}

static tree_t p_iteration_scheme(ident_t label)
{
   // while condition | for parameter_specification

   BEGIN("iteration scheme");

   tree_kind_t kind = T_LOOP;
   if (peek() != tLOOP) {
      switch (one_of(tWHILE, tFOR)) {
      case tWHILE: kind = T_WHILE; break;
      case tFOR:   kind = T_FOR; break;
      default:     kind = T_LOOP; break;
      }
   }

   tree_t t = tree_new(kind);
   set_label_and_loc(t, label, CURRENT_LOC);

   push_scope(nametab);
   scope_set_container(nametab, t);

   switch (kind) {
   case T_WHILE:
      tree_set_value(t, p_condition());
      break;
   case T_FOR:
      p_parameter_specification(t, T_PARAM_DECL);
      break;
   default:
      break;
   }

   return t;
}

static tree_t p_loop_statement(ident_t label)
{
   // [ loop_label : ] [ iteration_scheme ] loop sequence_of_statements
   //   end loop [ loop_label ] ;

   BEGIN("loop statement");

   tree_t t = p_iteration_scheme(label);

   consume(tLOOP);

   if (label != NULL)
      insert_name(nametab, t, NULL);

   sem_check(t, nametab);

   p_sequence_of_statements(t);

   consume(tEND);
   consume(tLOOP);

   p_trailing_label(label);

   consume(tSEMI);

   pop_scope(nametab);

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_return_statement(ident_t label)
{
   // [ label : ] return [ expression ] ;
   // 2019: [ label : ] return [ when condition ] ;
   // 2019: [ label : ] return conditional_or_unaffected_expression ;

   EXTEND("return statement");

   consume(tRETURN);

   tree_t stmt = NULL;

   if (optional(tWHEN)) {
      require_std(STD_19, "conditional return statement");

      stmt = tree_new(T_COND_RETURN);
      tree_set_value(stmt, p_condition());
   }
   else {
      stmt = tree_new(T_RETURN);

      if (peek() != tSEMI) {
         type_t return_type = NULL;
         tree_t subprog = find_enclosing(nametab, S_SUBPROGRAM);
         if (subprog != NULL && tree_kind(subprog) == T_FUNC_BODY) {
            return_type = type_result(tree_type(subprog));
            tree_set_type(stmt, return_type);
         }

         tree_t value = p_conditional_or_unaffected_expression(STD_19);
         tree_set_value(stmt, solve_types(nametab, value, return_type));
      }
   }

   consume(tSEMI);

   set_label_and_loc(stmt, label, CURRENT_LOC);
   sem_check(stmt, nametab);
   return stmt;
}

static tree_t p_exit_statement(ident_t label)
{
   // [ label : ] exit [ label ] [ when condition ] ;

   EXTEND("exit statement");

   consume(tEXIT);

   tree_t t = tree_new(T_EXIT);

   if (peek() == tID) {
      ident_t id = p_identifier();
      tree_set_ident2(t, id);

      tree_t loop = resolve_name(nametab, CURRENT_LOC, id);
      if (loop != NULL && !is_loop_stmt(loop))
         parse_error(CURRENT_LOC, "%pI is not a loop statement", id);
   }
   else {
      tree_t loop = find_enclosing(nametab, S_LOOP);
      if (loop == NULL)
         parse_error(CURRENT_LOC, "cannot use exit statement outside loop");
      else
         tree_set_ident2(t, tree_ident(loop));
   }

   if (optional(tWHEN))
      tree_set_value(t, p_condition());

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_next_statement(ident_t label)
{
   // [ label : ] next [ label ] [ when condition ] ;

   EXTEND("next statement");

   consume(tNEXT);

   tree_t t = tree_new(T_NEXT);

   if (peek() == tID) {
      ident_t id = p_identifier();
      tree_set_ident2(t, id);

      tree_t loop = resolve_name(nametab, CURRENT_LOC, id);
      if (loop != NULL && !is_loop_stmt(loop))
         parse_error(CURRENT_LOC, "%pI is not a loop statement", id);
   }
   else {
      tree_t loop = find_enclosing(nametab, S_LOOP);
      if (loop == NULL)
         parse_error(CURRENT_LOC, "cannot use next statement outside loop");
      else
         tree_set_ident2(t, tree_ident(loop));
   }

   if (optional(tWHEN))
      tree_set_value(t, p_condition());

   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static tree_t p_procedure_call_statement(ident_t label, tree_t name)
{
   // [ label : ] procedure_call ;
   //
   // name [ ( actual_parameter_part ) ]
   // 2019: name [ generic_map_aspect ] [ parameter_map_aspect ]

   EXTEND("procedure call statement");

   tree_t call = resolve_pcall(nametab, name);
   if (call == NULL) {
      // Only print an error if name is a valid expression
      tree_t solved = solve_types(nametab, name, NULL);
      if (!tree_has_type(solved) || !type_is_none(tree_type(solved)))
         parse_error(CURRENT_LOC, "invalid procedure call statement");

      call = tree_new(T_PCALL);
      tree_set_ident2(call, error_marker());
      set_label_and_loc(call, label, CURRENT_LOC);
      parse_sync(&state, 2);
      return call;
   }

   if (peek() == tGENERIC) {
      ident_t id = tree_ident(name);
      tree_t inst = tree_new(T_PROC_INST);
      tree_set_ident(inst, ident_prefix(id, ident_uniq("inst"), '$'));

      tree_t decl = resolve_uninstantiated_subprogram(nametab, name, NULL);
      if (decl != NULL) {
         tree_t body = find_generic_subprogram_body(inst, decl);
         instantiate_subprogram(nametab, inst, decl, body);
      }
      else {
         // Create a dummy subprogram type to avoid later errors
         type_t type = type_new(T_SIGNATURE);
         type_set_ident(type, id);

         tree_set_type(inst, type);
      }

      p_generic_map_aspect(inst, inst);

      require_std(STD_19, "generic map on procedure call");

      tree_set_loc(inst, CURRENT_LOC);
      sem_check(inst, nametab);

      hash_t *map = get_generic_map(nametab);
      if (map != NULL)
         vhdl_instance_fixup(inst, map);

      tree_set_ref(call, inst);

      mangle_func(nametab, inst);

      tree_t container = find_enclosing(nametab, S_DECLARATIVE_REGION);
      tree_add_decl(container, inst);
   }

   if (peek() == tPARAMETER)
      p_parameter_map_aspect(call);
   else if (optional(tLPAREN)) {
      p_actual_parameter_part(call);
      consume(tRPAREN);
   }

   consume(tSEMI);

   set_label_and_loc(call, label, CURRENT_LOC);

   call = solve_types(nametab, call, NULL);

   sem_check(call, nametab);
   return call;
}

static tree_t p_case_statement_alternative(type_t type)
{
   // when choices => sequence_of_statements

   BEGIN("case statement alternative");

   consume(tWHEN);

   tree_t alt = tree_new(T_ALTERNATIVE);

   p_choices(alt, NULL, type);

   consume(tASSOC);

   p_sequence_of_statements(alt);

   tree_set_loc(alt, CURRENT_LOC);
   return alt;
}

static tree_t p_case_statement(ident_t label)
{
   // [ label : ] case [?] expression is case_statement_alternative
   //   { case_statement_alternative } end case [?] [ label ] ;

   EXTEND("case statement");

   consume(tCASE);

   tree_kind_t kind = T_CASE;
   if (optional(tQUESTION)) {
      require_std(STD_08, "matching case statements");
      kind = T_MATCH_CASE;
   }

   tree_t t = tree_new(kind);

   tree_t value = solve_types(nametab, p_expression(), NULL);
   tree_set_value(t, value);

   consume(tIS);

   type_t type = tree_has_type(value) ? tree_type(value) : type_new(T_NONE);
   do {
      tree_add_stmt(t, p_case_statement_alternative(type));
   } while (peek() == tWHEN);

   consume(tEND);
   consume(tCASE);

   if (kind == T_MATCH_CASE)
      consume(tQUESTION);

   p_trailing_label(label);
   consume(tSEMI);

   set_label_and_loc(t, label, CURRENT_LOC);
   sem_check(t, nametab);
   return t;
}

static void p_sequential_block_declarative_part(tree_t block)
{
   // { process_declarative_item }

   BEGIN("sequential block declarative part");

   while (not_at_items(tBEGIN))
      p_process_declarative_item(block);
}

static void p_sequential_block_statement_part(tree_t block)
{
   // { sequential_statement }

   BEGIN("sequential block statement part");

   p_sequence_of_statements(block);
}

static tree_t p_sequential_block_statement(ident_t label)
{
   // [ label : ] block  [ is ] sequential_block_declarative_part
   //   begin sequential_block_statement_part end [ block ] [ label ] ;

   BEGIN("sequential block statement");

   consume(tBLOCK);
   optional(tIS);

   require_std(STD_19, "sequential block statements");

   tree_t t = tree_new(T_SEQUENCE);
   set_label_and_loc(t, label, CURRENT_LOC);
   if (label != NULL)
      insert_name(nametab, t, NULL);

   push_scope(nametab);

   scope_set_container(nametab, t);

   p_sequential_block_declarative_part(t);

   consume(tBEGIN);

   p_sequential_block_statement_part(t);

   consume(tEND);
   optional(tBLOCK);

   p_trailing_label(label);
   consume(tSEMI);

   tree_set_loc(t, CURRENT_LOC);
   sem_check(t, nametab);
   pop_scope(nametab);

   return t;
}

static tree_t p_sequential_statement(void)
{
   // wait_statement | assertion_statement | report_statement
   //   | signal_assignment_statement | variable_assignment_statement
   //   | procedure_call_statement | if_statement | case_statement
   //   | loop_statement | next_statement | exit_statement | return_statement
   //   | null_statement | 2019: sequential_block_statement

   BEGIN("sequential statement");

   ident_t label = NULL;
   if ((peek() == tID) && (peek_nth(2) == tCOLON)) {
      label = p_identifier();
      consume(tCOLON);
   }

   switch (peek()) {
   case tWAIT:
      return p_wait_statement(label);

   case tASSERT:
      return p_assertion_statement(label);

   case tREPORT:
      return p_report_statement(label);

   case tIF:
      return p_if_statement(label);

   case tNULL:
      return p_null_statement(label);

   case tRETURN:
      return p_return_statement(label);

   case tCASE:
      return p_case_statement(label);

   case tWHILE:
   case tLOOP:
   case tFOR:
      return p_loop_statement(label);

   case tEXIT:
      return p_exit_statement(label);

   case tNEXT:
      return p_next_statement(label);

   case tWITH:
      return p_variable_assignment_statement(label, NULL);

   case tID:
   case tLTLT:
      break;

   case tSTRING:
      if (peek_nth(2) == tDOT)
         break;
      expect(tWAIT, tID, tASSERT, tREPORT, tIF, tNULL, tRETURN, tCASE, tWHILE,
             tFOR, tLOOP, tEXIT, tNEXT, tWITH, tLTLT, tLPAREN, tBLOCK);
      parse_sync(&state, 2);
      return tree_new(T_NULL);

   case tLPAREN:
      {
         tree_t agg = p_aggregate();

         switch (peek()) {
         case tWALRUS:
            return p_variable_assignment_statement(label, agg);

         case tLE:
            return p_signal_assignment_statement(label, agg);

         default:
            expect(tWALRUS, tLE);
            return tree_new(T_NULL);
         }
      }

   case tBLOCK:
      return p_sequential_block_statement(label);

   default:
      expect(tWAIT, tID, tASSERT, tREPORT, tIF, tNULL, tRETURN, tCASE, tWHILE,
             tFOR, tLOOP, tEXIT, tNEXT, tWITH, tLTLT, tLPAREN, tBLOCK);
      parse_sync(&state, 2);
      return tree_new(T_NULL);
   }

   tree_t name = p_name(N_SUBPROGRAM);

   switch (peek()) {
   case tWALRUS:
      return p_variable_assignment_statement(label, name);

   case tLE:
      return p_signal_assignment_statement(label, name);

   case tSEMI:
   case tLPAREN:
   case tGENERIC:
   case tPARAMETER:
      return p_procedure_call_statement(label, name);

   default:
      expect(tWALRUS, tLE, tSEMI);
      parse_sync(&state, 2);
      return tree_new(T_NULL);
   }
}

bool vlog_get_const(vlog_node_t v, int64_t *value);
bool vlog_bounds(vlog_node_t v, int64_t *left, int64_t *right);

static tree_t p_verilog_bound_expr(vlog_node_t v, tree_t comp, type_t t_integer)
{
   if (v == NULL)
      return NULL;

   switch (vlog_kind(v)) {
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t ref = vlog_ref(v);
         if (vlog_kind(ref) == V_PARAM_DECL) {
            LOCAL_TEXT_BUF tb = tb_new();
            tb_istr(tb, vlog_ident(ref));
            tb_upcase(tb);
            ident_t gid = ident_new(tb_get(tb));
            const int ngen = tree_generics(comp);
            for (int i = 0; i < ngen; i++) {
               tree_t g = tree_generic(comp, i);
               if (tree_ident(g) == gid && type_is_integer(tree_type(g)))
                  return make_ref(g);
            }
         }
         else if (vlog_kind(ref) == V_LOCALPARAM && vlog_has_value(ref))
            return p_verilog_bound_expr(vlog_value(ref), comp, t_integer);
      }
      break;
   case V_BINARY:
      {
         subprogram_kind_t sk = S_USER;
         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:   sk = S_ADD; break;
         case V_BINARY_MINUS:  sk = S_SUB; break;
         case V_BINARY_TIMES:  sk = S_MUL; break;
         case V_BINARY_DIVIDE: sk = S_DIV; break;
         default: return NULL;
         }
         tree_t l = p_verilog_bound_expr(vlog_left(v), comp, t_integer);
         tree_t r = p_verilog_bound_expr(vlog_right(v), comp, t_integer);
         tree_t fn = std_int_op(sk, 2);
         if (l == NULL || r == NULL || fn == NULL)
            return NULL;

         tree_t call = tree_new(T_FCALL);
         tree_set_ident(call, tree_ident(fn));
         tree_set_ref(call, fn);
         tree_set_type(call, t_integer);
         tree_set_loc(call, tree_loc(comp));
         add_param(call, l, P_POS, NULL);
         add_param(call, r, P_POS, NULL);
         return call;
      }
   case V_UNARY:
      {
         tree_t arg = p_verilog_bound_expr(vlog_value(v), comp, t_integer);
         if (arg == NULL)
            return NULL;
         if (vlog_subkind(v) == V_UNARY_IDENTITY)
            return arg;
         if (vlog_subkind(v) == V_UNARY_NEG) {
            tree_t fn = std_int_op(S_NEGATE, 1);
            if (fn == NULL)
               return NULL;
            tree_t call = tree_new(T_FCALL);
            tree_set_ident(call, tree_ident(fn));
            tree_set_ref(call, fn);
            tree_set_type(call, t_integer);
            tree_set_loc(call, tree_loc(comp));
            add_param(call, arg, P_POS, NULL);
            return call;
         }
         return NULL;
      }
   default:
      break;
   }

   int64_t ival;
   if (vlog_get_const(v, &ival))
      return get_int_lit(comp, t_integer, ival);

   return NULL;
}

static bool p_verilog_eval_bound(vlog_node_t v, int64_t *out)
{
   if (v == NULL)
      return false;
   if (vlog_get_const(v, out))
      return true;
   switch (vlog_kind(v)) {
   case V_REF:
      return vlog_has_ref(v) && p_verilog_eval_bound(vlog_ref(v), out);
   case V_PARAM_DECL:
   case V_LOCALPARAM:
      return vlog_has_value(v) && p_verilog_eval_bound(vlog_value(v), out);
   case V_BINARY:
      {
         int64_t l, r;
         if (!p_verilog_eval_bound(vlog_left(v), &l)
             || !p_verilog_eval_bound(vlog_right(v), &r))
            return false;
         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:   *out = l + r; return true;
         case V_BINARY_MINUS:  *out = l - r; return true;
         case V_BINARY_TIMES:  *out = l * r; return true;
         case V_BINARY_DIVIDE: if (r != 0) { *out = l / r; return true; } return false;
         default: return false;
         }
      }
   case V_UNARY:
      {
         int64_t r;
         if (!p_verilog_eval_bound(vlog_value(v), &r))
            return false;
         if (vlog_subkind(v) == V_UNARY_IDENTITY) { *out = r; return true; }
         if (vlog_subkind(v) == V_UNARY_NEG) { *out = -r; return true; }
         return false;
      }
   default:
      return false;
   }
}

static tree_t p_verilog_component(tree_t inst)
{
   // Direct instantiation of a Verilog module with entity work.name is
   // the same as declaring a component with matching ports

   ident_t id = tree_ident2(inst);
   ident_t libname = ident_until(id, '.');
   ident_t unit = ident_from(id, '.');
   if (unit == NULL)
      return NULL;

   lib_t lib = libname == well_known(W_WORK) ? lib_work() : lib_find(libname);
   if (lib == NULL)
      return NULL;

   object_t *obj = lib_get_generic(lib, ident_prefix(lib_name(lib), unit, '.'),
                                   NULL);
   if (obj == NULL)
      return NULL;

   vlog_node_t mod = vlog_from_object(obj);
   if (mod == NULL || vlog_kind(mod) != V_MODULE)
      return NULL;

   tree_t comp = tree_new(T_COMPONENT);
   tree_set_ident(comp, unit);
   tree_set_loc(comp, CURRENT_LOC);

   type_t t_integer = std_type(NULL, STD_INTEGER);

   const int ndecls = vlog_decls(mod);
   for (int i = 0; i < ndecls; i++) {
      vlog_node_t d = vlog_decl(mod, i);
      if (vlog_kind(d) != V_PARAM_DECL)
         continue;

      LOCAL_TEXT_BUF tb = tb_new();
      tb_istr(tb, vlog_ident(d));
      tb_upcase(tb);

      tree_t g = tree_new(T_GENERIC_DECL);
      tree_set_class(g, C_CONSTANT);
      tree_set_ident(g, ident_new(tb_get(tb)));
      tree_set_type(g, t_integer);

      // A one bit parameter also accepts a bit or std_logic literal
      vlog_node_t pdt = vlog_type(d);
      if (vlog_kind(pdt) == V_DATA_TYPE && vlog_ranges(pdt) == 0
          && (vlog_subkind(pdt) == DT_BIT || vlog_subkind(pdt) == DT_LOGIC)) {
         if (onebit_generics == NULL)
            onebit_generics = hset_new(16);
         hset_insert(onebit_generics, g);
      }
      tree_set_subkind(g, PORT_IN);
      tree_set_loc(g, CURRENT_LOC);

      if (vlog_has_value(d)) {
         vlog_node_t val = vlog_value(d);
         int64_t ival;
         if (vlog_kind(val) == V_STRING) {
            type_t t_string = std_type(NULL, STD_STRING);
            type_t elem = type_base_recur(type_elem(t_string));
            tree_set_type(g, t_string);
            tree_t str = tree_new(T_STRING);
            tree_set_loc(str, CURRENT_LOC);
            number_t n = vlog_number(val);
            for (int j = number_width(n) / 8 - 1; j >= 0; j--) {
               const uint8_t byte = number_byte(n, j);
               tree_t lit = type_enum_literal(elem, byte);
               tree_add_char(str, make_ref(lit));
            }
            tree_set_type(str, subtype_for_string(str, t_string));
            tree_set_value(g, str);
         }
         else if (vlog_kind(val) == V_REAL) {
            type_t t_real = std_type(NULL, STD_REAL);
            tree_set_type(g, t_real);
            tree_t lit = tree_new(T_LITERAL);
            tree_set_subkind(lit, L_REAL);
            tree_set_dval(lit, vlog_dval(val));
            tree_set_type(lit, t_real);
            tree_set_loc(lit, CURRENT_LOC);
            tree_set_value(g, lit);
         }
         else if (vlog_get_const(val, &ival))
            tree_set_value(g, get_int_lit(g, t_integer, ival));
         else {
            // Non-constant parameter default (e.g. depending on another
            // parameter): provide a synthetic placeholder so VHDL allows
            // omitting the generic and Verilog evaluates its own default.
            tree_set_value(g, get_int_lit(g, t_integer, 0));
            tree_set_flag(g, TREE_F_PREDEFINED);
         }
      }

      tree_add_generic(comp, g);
   }

   type_t t_logic = ieee_type(IEEE_STD_LOGIC);
   type_t t_vector = ieee_type(IEEE_STD_LOGIC_VECTOR);

   const int nports = vlog_ports(mod);
   for (int i = 0; i < nports; i++) {
      vlog_node_t d = vlog_ref(vlog_port(mod, i));

      LOCAL_TEXT_BUF tb = tb_new();
      tb_istr(tb, vlog_ident(d));
      tb_upcase(tb);

      tree_t p = tree_new(T_PORT_DECL);
      tree_set_class(p, C_SIGNAL);
      tree_set_ident(p, ident_new(tb_get(tb)));
      tree_set_loc(p, CURRENT_LOC);

      switch (vlog_subkind(d)) {
      case V_PORT_OUTPUT: tree_set_subkind(p, PORT_OUT); break;
      case V_PORT_INOUT:  tree_set_subkind(p, PORT_INOUT); break;
      default:            tree_set_subkind(p, PORT_IN); break;
      }

      vlog_node_t dt = vlog_type(d);
      if (vlog_ranges(dt) == 0)
         tree_set_type(p, t_logic);
      else if (vlog_ranges(dt) != 1) {
         parse_error(CURRENT_LOC, "port %s of Verilog module %s must have "
                     "one dimension with constant bounds to be instantiated "
                     "directly", tb_get(tb), istr(unit));
         return NULL;
      }
      else {
         vlog_node_t dim = vlog_range(dt, 0);
         int64_t left = 1, right = 0;
         tree_t l_expr = NULL, r_expr = NULL;
         if (vlog_bounds(dim, &left, &right)) {
            l_expr = get_int_lit(p, t_integer, left);
            r_expr = get_int_lit(p, t_integer, right);
         }
         else {
            l_expr = p_verilog_bound_expr(vlog_left(dim), comp, t_integer);
            r_expr = p_verilog_bound_expr(vlog_right(dim), comp, t_integer);
            int64_t ev_l, ev_r;
            if (p_verilog_eval_bound(vlog_left(dim), &ev_l)
                && p_verilog_eval_bound(vlog_right(dim), &ev_r)) {
               left = ev_l;
               right = ev_r;
            }
         }

         if (l_expr == NULL || r_expr == NULL) {
            // Parameter-dependent width that cannot be expressed in VHDL:
            // leave unconstrained so the VHDL actual determines the bounds.
            tree_set_type(p, t_vector);
         }
         else {
            tree_t r = tree_new(T_RANGE);
            tree_set_subkind(r, left >= right ? RANGE_DOWNTO : RANGE_TO);
            tree_set_left(r, l_expr);
            tree_set_right(r, r_expr);
            tree_set_type(r, t_integer);
            tree_set_loc(r, CURRENT_LOC);

            tree_t c = tree_new(T_CONSTRAINT);
            tree_set_subkind(c, C_INDEX);
            tree_set_loc(c, CURRENT_LOC);
            tree_add_range(c, r);

            type_t sub = type_new(T_SUBTYPE);
            type_set_base(sub, t_vector);
            type_set_constraint(sub, c);

            tree_set_type(p, sub);
         }
      }

      tree_add_port(comp, p);
   }

   return comp;
}

static tree_t p_instantiated_unit(tree_t name)
{
   // [ component ] name
   //   | entity name [ ( identifier ) ]
   //   | configuration name

   BEGIN_WITH_HEAD("instantiated unit", name);

   tree_t t = tree_new(T_INSTANCE);

   if (name == NULL) {
      switch (peek()) {
      case tENTITY:
         consume(tENTITY);
         tree_set_class(t, C_ENTITY);
         break;
      case tCONFIGURATION:
         consume(tCONFIGURATION);
         tree_set_class(t, C_CONFIGURATION);
         break;
      case tCOMPONENT:
         consume(tCOMPONENT);
         // Fall-through
      default:
         tree_set_class(t, C_COMPONENT);
      }

      tree_set_ident2(t, p_selected_identifier());

      if (tree_class(t) == C_ENTITY) {
         tree_t comp = p_verilog_component(t);
         if (comp != NULL) {
            tree_set_class(t, C_COMPONENT);
            tree_set_ident2(t, tree_ident(comp));
            tree_set_ref(t, comp);
         }
      }
   }
   else {
      tree_set_class(t, C_COMPONENT);

      name = solve_types(nametab, name, NULL);

      if (tree_kind(name) == T_REF) {
         tree_set_ident2(t, tree_ident(name));
         if (tree_has_ref(name))
            tree_set_ref(t, tree_ref(name));
         else
            suppress_errors(nametab);
      }
      else {
         parse_error(tree_loc(name), "invalid instantiated unit name");
         tree_set_ident2(t, error_marker());
      }
   }

   if ((tree_class(t) == C_ENTITY) && optional(tLPAREN)) {
      tree_set_ident2(t, ident_prefix(tree_ident2(t), p_identifier(), '-'));
      consume(tRPAREN);
   }

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_component_instantiation_statement(ident_t label, tree_t name)
{
   // label : instantiated_unit [ generic_map_aspect ] [ port_map_aspect ] ;

   EXTEND("component instantiation statement");

   tree_t t = p_instantiated_unit(name);
   tree_set_ident(t, label);
   tree_set_loc(t, CURRENT_LOC);

   // An entity that is missing is a black box with --black-box-missing:
   // a component without a binding that has no ports until the port map
   tree_t black = NULL;
   if (name == NULL && tree_class(t) == C_ENTITY && !tree_has_ref(t)
       && opt_get_int(OPT_BLACK_BOX)
       && (black = p_black_box_component(t)) != NULL) {
      tree_set_class(t, C_COMPONENT);
      tree_set_ref(t, black);
   }

   tree_t ref = tree_has_ref(t) && tree_kind(tree_ref(t)) == T_COMPONENT
      && tree_class(t) == C_COMPONENT && name == NULL
      ? tree_ref(t) : find_binding(t);
   tree_set_ref(t, ref);

   tree_t entity = ref ? primary_unit_of(ref) : NULL;

   tree_t spec = query_spec(nametab, t);
   if (black != NULL) {
      // The unit that is missing is in the specification
      spec = tree_new(T_SPEC);
      tree_set_loc(spec, tree_loc(t));
      tree_set_ident(spec, label);
      // Marked by the prefix as component specifications have the name of
      // the component here
      tree_set_ident2(spec, ident_prefix(ident_new("(MISSING)"),
                                         tree_ident2(t), '.'));
      tree_set_ref(spec, black);
      black_box_comp = black;

      tree_t decl = NULL;
      if (query_name(nametab, tree_ident(black), &decl) != 0 && decl != NULL
          && tree_kind(decl) == T_COMPONENT)
         black_box_decl = decl;
   }

   if (spec != NULL)
      tree_set_spec(t, spec);

   if (label != NULL)
      insert_name(nametab, t, NULL);

   push_scope(nametab);

   if (ref == NULL) suppress_errors(nametab);

   if (peek() == tGENERIC)
      p_generic_map_aspect(t, entity);

   if (peek() == tPORT)
      p_port_map_aspect(t, entity);

   consume(tSEMI);

   black_box_comp = NULL;
   black_box_decl = NULL;

   tree_set_loc(t, CURRENT_LOC);

   if (label == NULL){
      parse_error(CURRENT_LOC, "component instantiation statement must "
                  "have a label");
      tree_set_ident(t, error_marker());
   }

   sem_check(t, nametab);
   pop_scope(nametab);

   return t;
}

static void p_options(tree_t *reject, tree_t *guard)
{
   // [ guarded ] [ delay_mechanism ]

   BEGIN("options");

   if (optional(tGUARDED)) {
      tree_t decl = NULL;
      name_mask_t mask = query_name(nametab, ident_new("GUARD"), &decl);
      if ((mask & N_OBJECT) && decl != NULL) {
         tree_t g = tree_new(T_GUARD);
         tree_set_loc(g, CURRENT_LOC);
         tree_set_ref(g, decl);
         tree_set_type(g, tree_type(decl));

         *guard = g;
      }
      else
         parse_error(CURRENT_LOC, "guarded assignment has no visible "
                     "guard signal");
   }

   *reject = p_delay_mechanism();
}

static void p_conditional_waveforms(tree_t stmt, tree_t target, tree_t s0)
{
   // { waveform when condition else } waveform [ when condition ]

   BEGIN("conditional waveforms");

   for (;;) {
      tree_t c = tree_new(T_COND_STMT);

      tree_t a = s0;
      if (a == NULL) {
         tree_t expr = NULL;
         if (not_at_token(tUNAFFECTED, tNULL)) {
            expr = p_expression();
            target = solve_target_safe(target, expr);
         }
         else
            target = solve_types(nametab, target, NULL);

         a = tree_new(T_SIGNAL_ASSIGN);
         tree_set_target(a, target);

         tree_set_target(stmt, target);

         p_waveform(a, target, expr);
      }
      else {
         s0 = NULL;
         tree_set_loc(a, CURRENT_LOC);
      }
      tree_add_stmt(c, a);
      tree_add_cond(stmt, c);

      if (optional(tWHEN)) {
         tree_t when = p_condition();
         tree_set_value(c, when);
         tree_set_loc(c, tree_loc(when));

         if (!optional(tELSE))
            break;
      }
      else
         break;
   }
}

static tree_t p_conditional_signal_assignment(tree_t name)
{
   // target <= options conditional_waveforms ;

   BEGIN("conditional signal assignment");

   tree_t conc = tree_new(T_CONCURRENT);
   tree_t stmt = tree_new(T_COND_ASSIGN);
   tree_add_stmt(conc, stmt);

   tree_t target = p_target(name);

   consume(tLE);

   tree_t reject = NULL, guard = NULL;
   p_options(&reject, &guard);

   if (guard != NULL) {
      tree_set_guard(stmt, guard);
      find_disconnect_specification(guard, target);
   }

   p_conditional_waveforms(stmt, target, NULL);

   const int nconds = tree_conds(stmt);
   for (int i = 0; i < nconds; i++) {
      tree_t c = tree_cond(stmt, i);
      assert(tree_stmts(c) == 1);
      set_delay_mechanism(tree_stmt(c, 0), reject);
   }

   consume(tSEMI);

   tree_set_loc(stmt, CURRENT_LOC);
   tree_set_loc(conc, CURRENT_LOC);
   return conc;
}

static void p_selected_waveforms(tree_t stmt, tree_t target, tree_t reject)
{
   // { waveform when choices , } waveform when choices

   BEGIN("selected waveforms");

   // The selector has no type if it names a design unit or label
   tree_t selector = tree_value(stmt);
   type_t with_type =
      tree_has_type(selector) ? tree_type(selector) : type_new(T_NONE);

   do {
      tree_t expr = NULL;
      if (not_at_token(tNULL, tUNAFFECTED)) {
         expr = p_expression();
         target = solve_target_safe(target, expr);
      }
      else
         target = solve_types(nametab, target, NULL);

      tree_t a = tree_new(T_SIGNAL_ASSIGN);
      tree_set_target(a, target);
      if (reject != NULL)
         tree_set_reject(a, reject);

      p_waveform(a, target, expr);

      sem_check(a, nametab);

      consume(tWHEN);

      tree_t alt = tree_new(T_ALTERNATIVE);
      tree_add_stmt(alt, a);

      p_choices(alt, NULL, with_type);

      tree_set_loc(alt, CURRENT_LOC);
      tree_add_stmt(stmt, alt);
   } while (optional(tCOMMA));
}

static tree_t p_selected_signal_assignment(void)
{
   // with expression select target <= options selected_waveforms ;

   BEGIN("selected signal assignment");

   consume(tWITH);

   tree_t value = solve_types(nametab, p_expression(), NULL);

   consume(tSELECT);

   tree_t stmt;
   if (optional(tQUESTION)) {
      require_std(STD_08, "matching select statements");
      stmt = tree_new(T_MATCH_SELECT);
   }
   else
      stmt = tree_new(T_SELECT);

   tree_set_value(stmt, value);

   tree_t conc = tree_new(T_CONCURRENT);
   tree_add_stmt(conc, stmt);

   tree_t target = p_target(NULL);

   consume(tLE);

   tree_t reject = NULL, guard = NULL;
   p_options(&reject, &guard);

   if (guard != NULL) {
      tree_set_guard(stmt, guard);
      find_disconnect_specification(guard, target);
   }

   p_selected_waveforms(stmt, target, reject);
   consume(tSEMI);

   tree_set_loc(stmt, CURRENT_LOC);
   tree_set_loc(conc, CURRENT_LOC);
   return conc;
}

static tree_t p_concurrent_signal_assignment_statement(ident_t label,
                                                       tree_t name)
{
   // [ label : ] [ postponed ] conditional_signal_assignment
   //   | [ label : ] [ postponed ] selected_signal_assignment

   EXTEND("concurrent signal assignment statement");

   const bool postponed = name == NULL && optional(tPOSTPONED);

   tree_t t;
   if (peek() == tWITH) {
      assert(name == NULL);
      t = p_selected_signal_assignment();
   }
   else
      t = p_conditional_signal_assignment(name);

   tree_set_loc(t, CURRENT_LOC);
   ensure_labelled(t, label);

   if (postponed)
      tree_set_flag(t, TREE_F_POSTPONED);

   if (label) insert_name(nametab, t, NULL);
   sem_check(t, nametab);
   return t;
}

static tree_t p_concurrent_procedure_call_statement(ident_t label, tree_t name)
{
   // [ label : ] [ postponed ] procedure_call ;

   EXTEND("concurrent procedure call statement");

   const bool postponed = name == NULL && optional(tPOSTPONED);

   tree_t call;
   if (name == NULL) {
      call = tree_new(T_PCALL);
      tree_set_ident2(call, p_identifier());
   }
   else if ((call = resolve_pcall(nametab, name)) == NULL) {
      parse_error(tree_loc(name), "invalid procedure call");
      call = tree_new(T_PCALL);
      parse_sync(&state, 3);
      return call;
   }

   if (optional(tLPAREN)) {
      p_actual_parameter_part(call);
      consume(tRPAREN);
   }

   consume(tSEMI);

   tree_set_loc(call, CURRENT_LOC);

   tree_t conc = tree_new(T_CONCURRENT);
   tree_add_stmt(conc, solve_types(nametab, call, NULL));

   if (postponed)
      tree_set_flag(conc, TREE_F_POSTPONED);

   tree_set_loc(conc, CURRENT_LOC);
   ensure_labelled(conc, label);
   tree_set_ident(call, tree_ident(conc));

   if (label) insert_name(nametab, conc, NULL);
   sem_check(conc, nametab);
   return conc;
}

static void p_concurrent_statement_or_psl(tree_t parent)
{
   // Allow PSL declarations in concurrent statement part when using
   // "--psl" comments

   if (peek() == tSTARTPSL) {
      consume(tSTARTPSL);

      if (peek() == tID) {
         ident_t label = p_identifier();
         consume(tCOLON);
         tree_add_stmt(parent, p_psl_directive(label));
      }
      else if (scan(tDEFAULT, tSEQUENCE, tPROPERTY, tENDPOINT))
         p_psl_declaration(parent);
      else
         tree_add_stmt(parent, p_psl_directive(NULL));
   }
   else if (scan(tDEFAULT, tSEQUENCE, tPROPERTY, tENDPOINT))
      p_psl_declaration(parent);
   else
      tree_add_stmt(parent, p_concurrent_statement());
}

static void p_block_statement_part(tree_t arch)
{
   // { concurrent_statement }

   BEGIN("block statement part");

   while (not_at_items(tEND))
      p_concurrent_statement_or_psl(arch);
}

static void p_block_declarative_part(tree_t arch)
{
   // { block_declarative_item }

   BEGIN("block declarative part");

   while (not_at_items(tBEGIN))
      p_block_declarative_item(arch);
}

static void p_block_header(tree_t block)
{
   // [ generic_clause [ generic_map_aspect ; ] ]
   //   [ port_clause [ port_map_aspect ; ] ]

   if (peek() == tGENERIC) {
      p_generic_clause(block);

      if (peek() == tGENERIC) {
         scope_set_container(nametab, NULL);
         p_generic_map_aspect(block, block);
         scope_set_container(nametab, block);
         consume(tSEMI);
      }
   }

   if (peek() == tPORT) {
      // Generics must not be visible in port map aspect
      push_scope(nametab);
      insert_generics(nametab, block);

      p_port_clause(block);

      pop_scope(nametab);

      if (peek() == tPORT) {
         scope_set_container(nametab, NULL);
         p_port_map_aspect(block, block);
         scope_set_container(nametab, block);
         consume(tSEMI);
      }
   }

   insert_ports(nametab, block);
   insert_generics(nametab, block);
}

static tree_t p_block_statement(ident_t label)
{
   // label : block [ ( expression ) ] [ is ] block_header
   //   block_declarative_part begin block_statement_part end block [ label ] ;

   EXTEND("block statement");

   tree_t b = tree_new(T_BLOCK);
   tree_set_ident(b, label ?: error_marker());

   consume(tBLOCK);

   if (label == NULL)
      parse_error(CURRENT_LOC, "block statement must have a label");
   else {
      tree_set_loc(b, CURRENT_LOC);
      insert_name(nametab, b, NULL);
   }

   push_scope(nametab);
   scope_set_prefix(nametab, label ?: error_marker());
   scope_set_container(nametab, b);

   if (peek() == tLPAREN) {
      consume(tLPAREN);

      tree_t expr = p_expression();

      make_implicit_guard_signal(b, solve_condition(nametab, expr));

      consume(tRPAREN);
   }

   optional(tIS);
   p_block_header(b);
   p_block_declarative_part(b);
   consume(tBEGIN);
   p_block_statement_part(b);
   consume(tEND);
   consume(tBLOCK);
   p_trailing_label(label);
   consume(tSEMI);

   tree_set_loc(b, CURRENT_LOC);
   sem_check(b, nametab);

   hash_t *map = get_generic_map(nametab);
   if (map != NULL)
      vhdl_instance_fixup(b, map);

   pop_scope(nametab);
   return b;
}

static void p_generate_statement_body(tree_t container, ident_t alt_label)
{
   // [ block_declarative_part begin ] { concurrent_statement }
   //   [ end [ alternative_label ] ; ]

   BEGIN("generate statement body");

   bool has_decls = false;
   if (peek() == tSTARTPSL) {
      const token_t after_psl = peek_nth(2);
      has_decls = after_psl == tDEFAULT || after_psl == tSEQUENCE
         || after_psl == tPROPERTY || after_psl == tENDPOINT;
   }
   else
      has_decls = scan(tSIGNAL, tTYPE, tSUBTYPE, tFILE, tCONSTANT, tFUNCTION,
                       tIMPURE, tPURE, tALIAS, tATTRIBUTE, tBEGIN, tPROCEDURE,
                       tFOR, tCOMPONENT, tUSE, tSHARED, tDEFAULT, tSEQUENCE,
                       tPROPERTY, tENDPOINT, tDISCONNECT, tGROUP, tPACKAGE,
                       tVIEW);

   if (has_decls) {
      while (not_at_items(tBEGIN))
         p_block_declarative_item(container);
      consume(tBEGIN);
   }

   while (not_at_items(tEND, tELSIF, tELSE, tWHEN))
      p_concurrent_statement_or_psl(container);

   if (peek() == tEND && (peek_nth(2) == tID || peek_nth(2) == tSEMI)) {
      consume(tEND);
      p_trailing_label(alt_label);
      consume(tSEMI);
   }
}

static tree_t p_for_generate_statement(ident_t label)
{
   // for generate_parameter_specification generate generate_statement_body
   //   end generate [ generate_label ] ;

   EXTEND("for generate statement");

   consume(tFOR);

   tree_t g = tree_new(T_FOR_GENERATE);
   tree_set_ident(g, label);

   if (label != NULL)
      insert_name(nametab, g, NULL);

   push_scope(nametab);
   scope_set_prefix(nametab, label);
   scope_set_container(nametab, g);

   p_parameter_specification(g, T_GENERIC_DECL);

   consume(tGENERATE);

   p_generate_statement_body(g, NULL);

   consume(tEND);
   consume(tGENERATE);
   p_trailing_label(label);
   consume(tSEMI);

   pop_scope(nametab);

   if (label == NULL)
      parse_error(CURRENT_LOC, "generate statement must have a label");

   tree_set_loc(g, CURRENT_LOC);
   sem_check(g, nametab);
   return g;
}

static tree_t p_if_generate_statement(ident_t label)
{
   // if [ alternative_label : ] condition generate generate_statement_body
   //   { elsif [ alternative_label : ] condition generate
   //     generate_statement_body }
   //   [ else [ alternative_label : ] generate generate_statement_body ]
   //   end generate [ generate_label ] ;

   EXTEND("if generate statement");

   consume(tIF);

   tree_t g = tree_new(T_IF_GENERATE);
   tree_set_ident(g, label);

   if (label != NULL)
      insert_name(nametab, g, NULL);

   ident_t alt_label = NULL;
   if (peek() == tID && peek_nth(2) == tCOLON) {
      require_std(STD_08, "alternative labels");

      alt_label = p_identifier();
      consume(tCOLON);
   }

   tree_t c0 = tree_new(T_COND_STMT);
   tree_set_ident(c0, alt_label ?: label);

   push_scope(nametab);
   scope_set_container(nametab, c0);
   scope_set_prefix(nametab, alt_label ?: label);

   tree_set_value(c0, p_condition());

   tree_add_cond(g, c0);

   consume(tGENERATE);

   p_generate_statement_body(c0, alt_label);

   pop_scope(nametab);

   tree_set_loc(c0, CURRENT_LOC);

   while (optional(tELSIF)) {
      require_std(STD_08, "elsif in generate statements");

      ident_t alt_label = NULL;
      if (peek() == tID && peek_nth(2) == tCOLON) {
         alt_label = p_identifier();
         consume(tCOLON);
      }

      tree_t c = tree_new(T_COND_STMT);
      tree_set_ident(c, alt_label ?: label);

      push_scope(nametab);
      scope_set_container(nametab, c);
      scope_set_prefix(nametab, alt_label ?: label);

      tree_set_value(c, p_condition());

      consume(tGENERATE);

      p_generate_statement_body(c, alt_label);

      pop_scope(nametab);

      tree_set_loc(c, CURRENT_LOC);
      tree_add_cond(g, c);
   }

   if (optional(tELSE)) {
      require_std(STD_08, "else in generate statements");

      ident_t alt_label = label;
      if (peek() == tID && peek_nth(2) == tCOLON) {
         alt_label = p_identifier();
         consume(tCOLON);
      }

      tree_t c = tree_new(T_COND_STMT);
      tree_set_ident(c, alt_label ?: label);

      push_scope(nametab);
      scope_set_container(nametab, c);
      scope_set_prefix(nametab, alt_label ?: label);

      consume(tGENERATE);

      p_generate_statement_body(c, alt_label);

      pop_scope(nametab);

      tree_set_loc(c, CURRENT_LOC);
      tree_add_cond(g, c);
   }

   consume(tEND);
   consume(tGENERATE);
   p_trailing_label(label);
   consume(tSEMI);

   if (label == NULL)
      parse_error(CURRENT_LOC, "generate statement must have a label");

   tree_set_loc(g, CURRENT_LOC);
   sem_check(g, nametab);
   return g;
}

static tree_t p_case_generate_alternative(type_t type)
{
   // when [ alternative_label : ] choices => generate_statement_body

   BEGIN("case generate alternative");

   consume(tWHEN);

   ident_t alt_label = NULL;
   if (peek() == tID && peek_nth(2) == tCOLON) {
      alt_label = p_identifier();
      consume(tCOLON);
   }

   tree_t alt = tree_new(T_ALTERNATIVE);
   tree_set_ident(alt, alt_label);
   p_choices(alt, NULL, type);

   consume(tASSOC);

   push_scope(nametab);
   scope_set_prefix(nametab, alt_label);

   p_generate_statement_body(alt, alt_label);

   tree_set_loc(alt, CURRENT_LOC);
   pop_scope(nametab);

   return alt;
}

static tree_t p_case_generate_statement(ident_t label)
{
   // case expression generate case_generate_alternative
   //   { case_generate_alternative } end generate [ generate_label ] ;

   EXTEND("case generate statement");

   consume(tCASE);

   require_std(STD_08, "case generate statements");

   tree_t g = tree_new(T_CASE_GENERATE);
   tree_set_ident(g, label);

   if (label != NULL)
      insert_name(nametab, g, NULL);

   tree_t value = solve_types(nametab, p_expression(), NULL);
   tree_set_value(g, value);

   consume(tGENERATE);

   type_t type = tree_has_type(value) ? tree_type(value) : type_new(T_NONE);
   do {
      tree_add_stmt(g, p_case_generate_alternative(type));
   } while (peek() == tWHEN);

   consume(tEND);
   consume(tGENERATE);

   p_trailing_label(label);
   consume(tSEMI);

   if (label == NULL)
      parse_error(CURRENT_LOC, "generate statement must have a label");

   tree_set_loc(g, CURRENT_LOC);
   sem_check(g, nametab);
   return g;
}

static tree_t p_generate_statement(ident_t label)
{
   // for_generate_statement | if_generate_statement | case_generate_statement

   EXTEND("generate statement");

   switch (peek()) {
   case tFOR:
      return p_for_generate_statement(label);
   case tIF:
      return p_if_generate_statement(label);
   case tCASE:
      return p_case_generate_statement(label);
   default:
      expect(tFOR, tIF, tCASE);
      parse_sync(&state, 3);
      return ensure_labelled(tree_new(T_BLOCK), label);
   }
}

static psl_node_t p_psl_low_bound(tree_t head)
{
   // Number | MIN_VAL

   BEGIN_WITH_HEAD("PSL Low Bound", head);

   return p_hdl_expression(head, PSL_TYPE_NUMERIC);
}

static psl_node_t p_psl_high_bound(void)
{
   // Number | MAX_VAL

   BEGIN("PSL Low Bound");

   if (optional(tINF)) {
      tree_t inf = tree_new(T_LITERAL);
      tree_set_loc(inf, CURRENT_LOC);
      tree_set_subkind(inf, L_INT);
      tree_set_ival(inf, INT32_MAX);

      psl_node_t p = psl_new(P_HDL_EXPR);
      psl_set_type(p, PSL_TYPE_NUMERIC);
      psl_set_tree(p, inf);
      psl_set_loc(p, CURRENT_LOC);
      return p;
   }
   else
      return p_hdl_expression(NULL, PSL_TYPE_NUMERIC);
}

static psl_node_t p_psl_range(tree_t head)
{
   // Low_Bound RANGE_SYM High_Bound

   BEGIN_WITH_HEAD("PSL Range", head);

   psl_node_t low = p_psl_low_bound(head);

   consume(tTO);

   psl_node_t high = p_psl_high_bound();

   psl_node_t p = psl_new(P_RANGE);
   psl_set_left(p, low);
   psl_set_right(p, high);

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_value_range(void)
{
   // Value | Range

   BEGIN("PSL Value Range");

   tree_t tree = p_expression();

   if (peek() == tTO)
      return p_psl_range(tree);

   psl_node_t p = psl_new(P_HDL_EXPR);
   psl_set_tree(p, tree);

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_value_set(void)
{
   // { Value_Range { , Value_Range } } | boolean

   BEGIN("PSL Value Set");

   psl_node_t p = psl_new(P_VALUE_SET);

   switch (one_of(tBOOLEAN, tLBRACE)) {
   case tBOOLEAN:
      psl_set_subkind(p, PSL_VALUE_SET_BOOLEAN);
      break;
   case tLBRACE:
      {
         psl_set_subkind(p, PSL_VALUE_SET_EXPLICIT);

         do {
            psl_add_operand(p, p_psl_value_range());
         } while (optional(tCOMMA));

         consume(tRBRACE);
      }
      break;
   }

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_union(tree_t head)
{
   consume(tUNION);

   psl_node_t lhs = psl_new(P_HDL_EXPR);
   psl_set_tree(lhs, head);
   psl_set_loc(lhs, tree_loc(head));
   psl_set_type(lhs, PSL_TYPE_ANY);
   psl_set_loc(lhs, CURRENT_LOC);

   psl_node_t un = psl_new(P_UNION);
   psl_add_operand(un, lhs);
   psl_add_operand(un, p_hdl_expression(NULL, PSL_TYPE_ANY));
   psl_set_loc(un, CURRENT_LOC);

   return un;
}

static psl_node_t p_hdl_expression(tree_t head, psl_type_t type)
{
   BEGIN("PSL HDL expression");

   tree_t expr = p_relation(head);

   // AND and OR must be parsed as PSL operators
   for (;;) {
      const token_t tok = peek();
      if (tok == tUNION) {
         psl_node_t un = p_psl_union(expr);
         tree_t new = tree_new(T_PSL_UNION);
         tree_set_psl(new, un);
         tree_set_loc(new, CURRENT_LOC);
         expr = new;
      }
      else if (tok == tNOR || tok == tNAND) {
         tree_t new = tree_new(T_FCALL);
         tree_set_ident(new, p_logical_operator());
         binary_op(new, expr, p_relation);
         expr = new;
         break;
      }
      else if (tok == tXOR || tok == tXNOR) {
         tree_t new = tree_new(T_FCALL);
         tree_set_ident(new, p_logical_operator());
         binary_op(new, expr, p_relation);
         expr = new;
      }
      else
         break;
   }

   psl_node_t p = psl_new(P_HDL_EXPR);
   psl_set_tree(p, expr);
   psl_set_loc(p, tree_loc(expr));
   psl_set_type(p, type);
   psl_set_loc(p, CURRENT_LOC);

   return p;
}

static psl_node_t p_hdl_or_psl_expression(tree_t head, psl_type_t type)
{
   // HDL_Expression | PSL_Expression | Built_In_Function_Call
   //    | Union_Expression

   BEGIN_WITH_HEAD("PSL expression", head);

   psl_node_t p = p_hdl_expression(head, type);

   const token_t infix = peek();
   switch (infix) {
   case tAND:
   case tOR:
      {
         consume(infix);

         psl_node_t right = p_hdl_or_psl_expression(NULL, type);

         tree_t fcall = tree_new(T_FCALL);
         tree_set_ident(fcall, well_known(infix == tOR ? W_OP_OR : W_OP_AND));
         tree_set_loc(fcall, CURRENT_LOC);
         add_param(fcall, psl_tree(p), P_POS, NULL);
         add_param(fcall, psl_tree(right), P_POS, NULL);

         psl_set_tree(p, fcall);
         psl_set_loc(p, CURRENT_LOC);
         return p;
      }

   default:
      return p;
   }
}

static psl_node_t p_psl_boolean(tree_t head)
{
   return p_hdl_or_psl_expression(head, PSL_TYPE_BOOLEAN);
}

static psl_node_t p_psl_clock_expression(void)
{
   type_t std_bool = std_type(NULL, STD_BOOLEAN);
   tree_t expr = solve_types(nametab, p_expression(), std_bool);

   psl_node_t p = psl_new(P_CLOCK_DECL);
   psl_set_tree(p, expr);
   psl_set_loc(p, tree_loc(expr));

   return p;
}

static tree_t p_psl_clock_declaration(void)
{
   // default clock is Clock_Expression ;

   BEGIN("PSL clock declaration");

   scan_as_psl();

   consume(tDEFAULT);
   consume(tCLOCK);

   consume(tIS);

   psl_node_t p = p_psl_clock_expression();

   tree_t t = tree_new(T_PSL_DECL);
   tree_set_psl(t, p);
   tree_set_ident(t, well_known(W_DEFAULT_CLOCK));

   consume(tSEMI);

   scan_as_vhdl();

   psl_set_loc(p, CURRENT_LOC);
   tree_set_loc(t, CURRENT_LOC);

   psl_check(p, nametab);

   insert_name(nametab, t, NULL);
   return t;
}

static psl_node_t p_psl_builtin_function_call(void)
{
   // prev (Any_Type [ , Number [ , Clock_Expression ]] )
   //  | next ( Any_Type )
   //  | stable ( Any_Type [ , Clock_Expression ] )
   //  | rose ( Bit [ , Clock_Expression ] )
   //  | fell ( Bit [ , Clock_Expression ] )
   //  | ended ( Sequence [ , Clock_Expression ])
   //  | nondet ( Value_Set )
   //  | nondet_vector ( Number, Value_Set)

   BEGIN("PSL Built-in Function call");

   psl_builtin_kind_t kind;
   switch (one_of(tPSLNEXT, tPREV, tSTABLE, tROSE, tFELL, tENDED,
                  tNONDET, tNONDETV)) {
   case tPSLNEXT: kind = PSL_BUILTIN_NEXT; break;
   case tPREV:    kind = PSL_BUILTIN_PREV; break;
   case tSTABLE:  kind = PSL_BUILTIN_STABLE; break;
   case tROSE:    kind = PSL_BUILTIN_ROSE; break;
   case tFELL:    kind = PSL_BUILTIN_FELL; break;
   case tENDED:   kind = PSL_BUILTIN_ENDED; break;
   case tNONDET:  kind = PSL_BUILTIN_NONDET; break;
   case tNONDETV: kind = PSL_BUILTIN_NONDET_VECTOR; break;
   default: should_not_reach_here();
   }

   psl_node_t p = psl_new(P_BUILTIN_FCALL);
   psl_set_subkind(p, kind);

   consume(tLPAREN);

   switch (kind) {
   case PSL_BUILTIN_PREV:
      {
         psl_node_t p1 = p_hdl_or_psl_expression(NULL, PSL_TYPE_ANY);
         psl_add_operand(p, p1);

         if (optional(tCOMMA)) {
            psl_node_t p2 = p_hdl_expression(NULL, PSL_TYPE_NUMERIC);
            psl_add_operand(p, p2);

            if (optional(tCOMMA))
               psl_add_operand(p, p_psl_clock_expression());
         }
      }
      break;

   case PSL_BUILTIN_NEXT:
      {
         psl_node_t p1 = p_hdl_or_psl_expression(NULL, PSL_TYPE_ANY);
         psl_add_operand(p, p1);
      }
      break;

   case PSL_BUILTIN_FELL:
   case PSL_BUILTIN_ROSE:
   case PSL_BUILTIN_STABLE:
      {
         const psl_type_t type =
            kind == PSL_BUILTIN_STABLE ? PSL_TYPE_ANY : PSL_TYPE_BIT;
         psl_node_t p1 = p_hdl_or_psl_expression(NULL, type);
         psl_add_operand(p, p1);

         if (optional(tCOMMA))
            psl_add_operand(p, p_psl_clock_expression());
      }
      break;

   case PSL_BUILTIN_ENDED:
      {
         psl_node_t p1 = p_psl_sequence();
         psl_add_operand(p, p1);

         if (optional(tCOMMA))
            psl_add_operand(p, p_psl_clock_expression());
      }
      break;

   case PSL_BUILTIN_NONDET:
      {
         psl_node_t p1 = p_psl_value_set();
         psl_add_operand(p, p1);
      }
      break;

   case PSL_BUILTIN_NONDET_VECTOR:
      {
         psl_node_t p1 = p_hdl_expression(NULL, PSL_TYPE_NUMERIC);
         psl_add_operand(p, p1);

         consume(tCOMMA);

         psl_node_t p2 = p_psl_value_set();
         psl_add_operand(p, p2);
      }
      break;
   }

   consume(tRPAREN);

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_index_range(void)
{
   // ( Range )

   BEGIN("PSL Index Range");

   consume(tLPAREN);

   psl_node_t p = p_psl_range(NULL);

   consume(tRPAREN);

   return p;
}

static psl_node_t p_psl_parameter_definition(void)
{
   // Identifier [ Index_Range ] in Value_Set

   BEGIN("PSL Parameter Definition");

   tree_t decl = tree_new(T_PARAM_DECL);
   tree_set_ident(decl, p_identifier());

   psl_node_t p = psl_new(P_PARAM_DECL);
   psl_set_tree(p, decl);

   psl_node_t index = NULL;
   if (peek() == tLPAREN)
      index = p_psl_index_range();

   consume(tIN);

   psl_node_t vs = p_psl_value_set();
   psl_set_value(p, vs);

   const bool is_boolean = psl_subkind(vs) == PSL_VALUE_SET_BOOLEAN;

   type_t type;
   if (index != NULL && standard() < STD_08) {
      parse_error(psl_loc(index), "sorry, parameters with an index range "
                  "are only supported in VHDL-2008 and later");
      type = type_new(T_NONE);
   }
   else if (index != NULL) {
      // The parameter is an array whose elements take each value of
      // the value set
      psl_check(index, nametab);

      type_t base = std_type(NULL, is_boolean ? STD_BOOLEAN_VECTOR
                             : STD_INTEGER_VECTOR);

      tree_t r = tree_new(T_RANGE);
      tree_set_subkind(r, RANGE_TO);
      tree_set_left(r, psl_tree(psl_left(index)));
      tree_set_right(r, psl_tree(psl_right(index)));
      tree_set_loc(r, psl_loc(index));
      tree_set_type(r, index_type_of(base, 0));

      tree_t c = tree_new(T_CONSTRAINT);
      tree_set_subkind(c, C_INDEX);
      tree_add_range(c, r);
      tree_set_loc(c, psl_loc(index));

      type = type_new(T_SUBTYPE);
      type_set_base(type, base);
      type_set_constraint(type, c);
   }
   else if (is_boolean)
      type = std_type(NULL, STD_BOOLEAN);
   else
      type = std_type(NULL, STD_INTEGER);

   tree_set_type(decl, type);
   tree_set_class(decl, C_CONSTANT);
   tree_set_subkind(decl, PORT_IN);
   tree_set_loc(decl, CURRENT_LOC);

   insert_name(nametab, decl, NULL);

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static void p_psl_parameters_definition(psl_node_t p)
{
   // Parameter_Definition {, Parameter_Definition }

   BEGIN("PSL Parameters Definition");

   do {
      psl_add_operand(p, p_psl_parameter_definition());
   } while (optional(tCOMMA));
}

static psl_node_t p_psl_parametrized_sere(void)
{
   // for Parameters_Definition : And_Or_SERE_OP { SERE }

   BEGIN("PSL Parametrized SERE");

   consume(tFOR);

   push_scope(nametab);

   psl_node_t p = psl_new(P_PARAM_SERE);
   p_psl_parameters_definition(p);

   consume(tCOLON);

   switch (one_of(tAMP, tDBLAMP, tBAR)) {
   case tAMP:
      psl_set_subkind(p, PSL_SERE_NEQ_AND);
      break;
   case tDBLAMP:
      psl_set_subkind(p, PSL_SERE_EQU_AND);
      break;
   case tBAR:
      psl_set_subkind(p, PSL_SERE_OR);
      break;
   }

   consume(tLBRACE);

   psl_set_value(p, p_psl_sere());

   consume(tRBRACE);

   psl_set_loc(p, CURRENT_LOC);

   // The parameters are only in scope here so check the SERE now
   const int nparams = psl_operands(p);
   for (int i = 0; i < nparams; i++)
      psl_check(psl_operand(p, i), nametab);

   psl_check(psl_value(p), nametab);

   pop_scope(nametab);
   return p;
}

static psl_node_t p_psl_count(void)
{
   // Number | Range

   BEGIN("PSL Count");

   tree_t count = p_expression();

   if (peek() == tTO)
      return p_psl_range(count);
   else
      return p_hdl_expression(count, PSL_TYPE_NUMERIC);
}

static psl_node_t p_psl_proc_block(psl_node_t value)
{
   // [[ Proc_Block_Item { Proc_Block_Item }]]

   BEGIN("PSL Procedural Block");

   consume(t2LSQUARE);

   tree_t b = tree_new(T_SEQUENCE);

   psl_node_t p = psl_new(P_PROC_BLOCK);
   if (value != NULL)
      psl_set_value(p, value);
   psl_set_tree(p, b);

   scan_as_vhdl();

   while (not_at_token(t2RSQUARE)) {
      if (peek() == tVARIABLE)
         p_variable_declaration(b);
      else if (scan(tSIGNAL, tTYPE, tSUBTYPE, tFILE, tCONSTANT, tFUNCTION, tIMPURE,
               tPURE, tPROCEDURE, tALIAS, tATTRIBUTE, tFOR, tCOMPONENT, tUSE,
               tSHARED, tDISCONNECT, tGROUP, tPACKAGE))
         p_block_declarative_item(b);
      else
         tree_add_stmt(b, p_sequential_statement());
   }

   scan_as_psl();

   consume(t2RSQUARE);

   tree_set_loc(b, CURRENT_LOC);
   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static type_t p_psl_subtype_indication(void)
{
   BEGIN("PSL subtype indication");

   // Handle ambiguity in "p_subtype_indication". Two consecutive IDs
   // may indicate resolution function, or only "type_mark" followed by
   // actual parameter name.
   token_t third = peek_nth(3);
   if (peek() == tID && peek_nth(1) == tID &&
       (third == tSEMI || third == tCOMMA || third == tRPAREN))
      return p_type_mark(NULL);
   else
      return p_subtype_indication();
}

static type_t p_psl_param_spec(psl_node_t node, psl_type_t *psl_type, class_t *class)
{
   //    const
   //    | [const | mutable] Value_Parameter
   //    | sequence
   //    | property
   //
   //    Value_Parameter ::=
   //       HDL_Type
   //     | PSL_Type_Class
   //
   //    HDL_Type ::=
   //       hdltype HDL_VARIABLE_TYPE
   //
   //    PSL_Type_Class ::=
   //       boolean | bit | bitvector | numeric | string

   BEGIN("PSL Parameter specification");

   *class = C_SIGNAL;

   switch (peek()) {
   case tPROPERTY:
      consume(tPROPERTY);
      *psl_type = PSL_TYPE_PROPERTY;
      break;

   case tSEQUENCE:
      consume(tSEQUENCE);
      *psl_type = PSL_TYPE_SEQUENCE;
      break;

   case tCONST:
      *class = C_CONSTANT;
      // Handle PSL 1.1 "const" only
      if (peek_nth(2) == tID) {
         consume(tCONST);
         *psl_type = PSL_TYPE_NUMERIC;
         return std_type(NULL, STD_INTEGER);
      }
   case tMUTABLE:
      one_of(tCONST, tMUTABLE);
   case tHDLTYPE:
   case tBOOLEAN:
   case tBIT:
   case tBITVECTOR:
   case tNUMERIC:
   case tSTRINGK:
      switch (one_of(tHDLTYPE, tBOOLEAN, tBIT, tBITVECTOR, tNUMERIC, tSTRINGK)) {
      case tHDLTYPE:
         *psl_type = PSL_TYPE_HDLTYPE;
         scan_as_vhdl();
         type_t t = p_psl_subtype_indication();
         scan_as_psl();
         return t;
      case tBOOLEAN:
         *psl_type = PSL_TYPE_BOOLEAN;
         return std_type(NULL, STD_BOOLEAN);
      case tBIT:
         *psl_type = PSL_TYPE_BIT;
         return std_type(NULL, STD_BIT);
         break;
      case tBITVECTOR:
         *psl_type = PSL_TYPE_BITVECTOR;
         return std_type(NULL, STD_BIT_VECTOR);
         break;
      case tNUMERIC:
         *psl_type = PSL_TYPE_NUMERIC;
         return std_type(NULL, STD_INTEGER);
         break;
      case tSTRINGK:
         *psl_type = PSL_TYPE_STRING;
         return std_type(NULL, STD_STRING);
      }
   }

  return type_new(T_NONE);
}

static void p_psl_formal_parameter(psl_node_t node)
{
   // Param_Spec PSL_Identifier { , PSL_Identifier }

   BEGIN("PSL Formal parameter");

   psl_type_t psl_type = PSL_TYPE_NUMERIC;
   class_t class;
   type_t type = p_psl_param_spec(node, &psl_type, &class);

   do {
      tree_t p = tree_new(T_PARAM_DECL);
      tree_set_ident(p, p_identifier());
      tree_set_loc(p, CURRENT_LOC);
      tree_set_class(p, class);
      tree_set_subkind(p, PORT_IN);
      tree_set_type(p, type);
      psl_set_param_type(p, psl_type);
      psl_add_port(node, p);
      insert_name(nametab, p, NULL);
   } while (optional(tCOMMA));
}

static void p_psl_formal_parameter_list(psl_node_t node)
{
   // Formal_Parameter { ; Formal_Parameter }

   BEGIN("PSL Formal parameter list");

   p_psl_formal_parameter(node);

   while (optional(tSEMI))
      p_psl_formal_parameter(node);
}

static psl_node_t p_psl_clocked_sere(psl_node_t head)
{
   // Braced_SERE @ Clock_Expression

   BEGIN("PSL Clocked SERE");

   consume(tAT);

   type_t std_bool = std_type(NULL, STD_BOOLEAN);
   tree_t expr = solve_types(nametab, p_expression(), std_bool);

   psl_node_t p = psl_new(P_CLOCKED);
   psl_set_value(p, head);
   psl_set_tree(p, expr);

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_compound_sere(psl_node_t head)
{
   // Repeated_SERE | Braced_SERE | Clocked_SERE
   //   | Compound_SERE '|' Compound_SERE
   //   | Compound_SERE & Compound_SERE
   //   | Compound_SERE && Compound_SERE
   //   | Compound_SERE within Compound_SERE
   //   | Parameterized_SERE

   BEGIN("PSL Compound SERE");

   if (head == NULL) {
      switch (peek()) {
      case tLBRACE:
         head = p_psl_braced_sere();
         break;
      case tFOR:
         head = p_psl_parametrized_sere();
         break;
      default:
         head = p_psl_boolean(NULL);
         break;
      }
   }

   for (;;) {
      switch (peek()) {
      case tBAR:
         {
            consume(tBAR);

            psl_node_t p = psl_new(P_SERE);
            psl_add_operand(p, head);
            psl_set_subkind(p, PSL_SERE_OR);
            psl_add_operand(p, p_psl_compound_sere(NULL));
            psl_set_loc(p, CURRENT_LOC);

            head = p;
         }
         break;
      case tAMP:
         {
            consume(tAMP);

            psl_node_t p = psl_new(P_SERE);
            psl_add_operand(p, head);
            psl_set_subkind(p, PSL_SERE_NEQ_AND);
            psl_add_operand(p, p_psl_compound_sere(NULL));
            psl_set_loc(p, CURRENT_LOC);

            head = p;
         }
         break;
      case tDBLAMP:
         {
            consume(tDBLAMP);

            psl_node_t p = psl_new(P_SERE);
            psl_add_operand(p, head);
            psl_set_subkind(p, PSL_SERE_EQU_AND);
            psl_add_operand(p, p_psl_compound_sere(NULL));
            psl_set_loc(p, CURRENT_LOC);

            head = p;
         }
         break;
      case tWITHIN:
         {
            consume(tWITHIN);

            psl_node_t p = psl_new(P_SERE);
            psl_add_operand(p, head);
            psl_set_subkind(p, PSL_SERE_WITHIN);
            psl_add_operand(p, p_psl_compound_sere(NULL));
            psl_set_loc(p, CURRENT_LOC);

            head = p;
         }
         break;
      case tPLUSRPT:
      case tTIMESRPT:
      case tGOTORPT:
      case tEQRPT:
      case t2LSQUARE:
      case tLSQUARE:   // Not a repetition: reported there
         head = p_psl_repeated_sere(head);
         break;
      case tAT:
         head = p_psl_clocked_sere(head);
         break;
      default:
         return head;
      }
   }
}

static psl_node_t p_psl_sere(void)
{
   // Boolean | Boolean Proc_Block | Sequence | SERE ; SERE
   //   | SERE : SERE | Compound_SERE

   BEGIN("PSL SERE");

   psl_node_t head;
   switch (peek()) {
   case tLBRACE:
   case tPLUSRPT:
   case tTIMESRPT:
   case tGOTORPT:
   case tEQRPT:
   case tID:
      head = p_psl_sequence();
      break;
   case tFOR:
      head = p_psl_compound_sere(NULL);
      break;
   default:
      head = p_psl_boolean(NULL);
      break;
   }

   for (;;) {
      const token_t tok = peek();

      switch (tok) {
      case tCOLON:
      case tSEMI:
         {
            consume(tok);

            const psl_sere_kind_t kind =
               tok == tCOLON ? PSL_SERE_FUSION : PSL_SERE_CONCAT;

            psl_node_t rhs = p_psl_sere();

            psl_node_t p = psl_new(P_SERE);
            psl_set_subkind(p, kind);
            psl_add_operand(p, head);
            psl_set_loc(p, CURRENT_LOC);

            if (psl_kind(rhs) == P_SERE && psl_subkind(rhs) == kind) {
               const int nops = psl_operands(rhs);
               for (int i = 0; i < nops; i++)
                  psl_add_operand(p, psl_operand(rhs, i));
            }
            else
               psl_add_operand(p, rhs);

            head = p;
         }
         break;
      case tBAR:
      case tAMP:
      case tDBLAMP:
      case tWITHIN:
      case tLSQUARE:
      case t2LSQUARE:
      case tPLUSRPT:
      case tTIMESRPT:
      case tEQRPT:
      case tGOTORPT:
         head = p_psl_compound_sere(head);
         continue;
      default:
         return head;
      }
   }
}

static psl_node_t p_psl_braced_sere(void)
{
   // { [ [[ HDL DECL {HDL DECL} ]] ] SERE }
   //   | { [free HDL Identifier {HDL Identifier} ] SERE }

   BEGIN("PSL Braced SERE");

   consume(tLBRACE);
   psl_seen_syntax = true;

   if (peek() == t2LSQUARE) {
      psl_node_t decls = p_psl_proc_block(NULL);
      psl_set_value(decls, p_psl_sere());
      consume(tRBRACE);
      psl_set_loc(decls, CURRENT_LOC);
      return decls;
   }

   psl_node_t sere = p_psl_sere();

   consume(tRBRACE);

   psl_set_loc(sere, CURRENT_LOC);
   return sere;
}

static psl_node_t p_psl_repeated_sere(psl_node_t head)
{
   // Boolean [* [ Count ] ] | Sequence [* [ Count ] ] | [* [ Count ] ]
   //   | Boolean [+] | Sequence [+] | [+] | Boolean [= Count ]
   //   | Boolean [-> [ positive_Count ] ] | Boolean Proc_Block
   //   | Sequence Proc_Block

   EXTEND("PSL Repeated SERE");

   assert(head != NULL);

   if (peek() == t2LSQUARE)
      return p_psl_proc_block(head);

   psl_node_t p = psl_new(P_REPEAT);
   psl_set_value(p, head);

   switch (one_of(tPLUSRPT, tTIMESRPT, tGOTORPT, tEQRPT, t2LSQUARE)) {
   case tPLUSRPT:
      psl_set_subkind(p, PSL_PLUS_REPEAT);
      break;

   case tTIMESRPT:
      psl_set_subkind(p, PSL_TIMES_REPEAT);
      if (peek() != tRSQUARE)
         psl_set_delay(p, p_psl_count());
      consume(tRSQUARE);
      break;

   case tGOTORPT:
      psl_set_subkind(p, PSL_GOTO_REPEAT);
      if (peek() != tRSQUARE)
         psl_set_delay(p, p_psl_count());
      consume(tRSQUARE);
      break;

   case tEQRPT:
      psl_set_subkind(p, PSL_EQUAL_REPEAT);
      if (peek() != tRSQUARE)
         psl_set_delay(p, p_psl_count());
      consume(tRSQUARE);
      break;

   default:
      // Skip the bracket that is not a repetition: the callers loop
      // while the next token is a left bracket
      drop_tokens_until(&state, tRSQUARE);
      return head;
   }

   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_true(void)
{
   type_t std_bool = std_type(NULL, STD_BOOLEAN);
   tree_t true_ref = make_ref(type_enum_literal(std_bool, 1));

   psl_node_t p = psl_new(P_HDL_EXPR);
   psl_set_tree(p, true_ref);
   psl_set_type(p, PSL_TYPE_BOOLEAN);
   psl_set_loc(p, CURRENT_LOC);
   return p;
}

static psl_node_t p_psl_instance(tree_t decl, bool allow_property)
{
   // Name [ ( Actual_Parameter_List ) ]

   EXTEND("PSL Instance");

   psl_seen_syntax = true;

   psl_node_t d = tree_psl(decl);
   const psl_kind_t dkind = psl_kind(d);

   const bool is_seq = dkind == P_SEQUENCE_DECL;
   const bool is_prop = dkind == P_PROPERTY_DECL;

   bool valid = is_seq || (is_prop && allow_property);
   if (!valid)
      parse_error(CURRENT_LOC, "%s is not a PSL %s", istr(tree_ident(decl)),
                  allow_property ? "sequence or property" : "sequence");

   psl_node_t p = psl_new(is_prop ? P_PROPERTY_INST : P_SEQUENCE_INST);
   if (valid)
      psl_set_ref(p, d);

   if (optional(tLPAREN)) {
      int pos = 0;
      do {
         bool as_prop = !valid && is_prop;
         if (valid && pos < psl_ports(d))
            as_prop = psl_param_type(psl_port(d, pos)) == PSL_TYPE_PROPERTY;
         psl_add_operand(p, as_prop ? p_psl_property() : p_psl_sequence());
         pos++;
      } while (optional(tCOMMA));
      consume(tRPAREN);
   }

   psl_set_loc(p, CURRENT_LOC);

   if (!valid)
      return p_psl_true();

   psl_node_t expanded = psl_instantiate(p, nametab);
   return expanded ?: p_psl_true();
}

static psl_node_t p_psl_sequence(void)
{
   // Sequence_Instance | Repeated_SERE | Braced_SERE | Clocked_SERE

   BEGIN("PSL Sequence");

   psl_node_t head = NULL;
   switch (peek()) {
   case tLBRACE:
      head = p_psl_braced_sere();
      break;
   case tID:
      {
         tree_t name = p_name(N_PSL);

         // Check for sequence instance
         if (tree_kind(name) == T_REF && tree_has_ref(name)) {
            tree_t decl = tree_ref(name);
            if (tree_kind(decl) == T_PSL_DECL)
               head = p_psl_instance(decl, false);
         }

         if (head == NULL)
            head = p_psl_boolean(name);
      }
      break;
   case tTIMESRPT:
   case tPLUSRPT:
      {
         // Empty SERE is equivalent to TRUE
         type_t std_bool = std_type(NULL, STD_BOOLEAN);
         tree_t true_ref = make_ref(type_enum_literal(std_bool, 1));

         head = psl_new(P_HDL_EXPR);
         psl_set_tree(head, true_ref);
         psl_set_type(head, PSL_TYPE_BOOLEAN);
      }
      break;
   default:
      head = p_psl_boolean(NULL);
      break;
   }

   for (;;) {
      switch (peek()) {
      case tPLUSRPT:
      case tTIMESRPT:
      case tGOTORPT:
      case tEQRPT:
      case t2LSQUARE:
         head = p_psl_repeated_sere(head);
         break;
      case tAT:
         head = p_psl_clocked_sere(head);
         break;
      default:
         return head;
      }
   }
}

typedef enum {
   PSL_PREC_IMPL = 1,     // -> <->
   PSL_PREC_OR,
   PSL_PREC_AND,
   PSL_PREC_UNTIL,        // until before
   PSL_PREC_ABORT,
   PSL_PREC_CLOCK,        // @
   PSL_PREC_SUFFIX,       // |-> |=>
} psl_prec_t;

static psl_node_t p_psl_param_property(psl_logic_t kind, bool paren)
{
   // for Parameters_Definition : and ( FL_Property )
   //   | for Parameters_Definition : or ( FL_Property )
   //   | forall Parameters_Definition : Property

   BEGIN("PSL replicated property");

   push_scope(nametab);

   psl_node_t p = psl_new(P_PARAM_PROP);
   psl_set_subkind(p, kind);
   p_psl_parameters_definition(p);

   consume(tCOLON);

   if (paren) {
      switch (one_of(tAND, tOR)) {
      case tAND: psl_set_subkind(p, PSL_LOGIC_AND); break;
      case tOR:  psl_set_subkind(p, PSL_LOGIC_OR); break;
      }

      consume(tLPAREN);
      psl_set_value(p, p_psl_fl_property());
      consume(tRPAREN);
   }
   else
      psl_set_value(p, p_psl_fl_property());

   psl_set_loc(p, CURRENT_LOC);

   // The parameters are only in scope here so check the property now
   const int nparams = psl_operands(p);
   for (int i = 0; i < nparams; i++)
      psl_check(psl_operand(p, i), nametab);

   psl_check(psl_value(p), nametab);

   pop_scope(nametab);
   return p;
}

static psl_node_t p_psl_ltl_until(void)
{
   // [ FL_Property U FL_Property ] | [ FL_Property W FL_Property ]

   BEGIN("PSL LTL until");

   consume(tLSQUARE);

   psl_node_t lhs = p_psl_fl_property();

   bool strong = true;
   if (peek() == tID) {
      consume(tID);
      ident_t id = state.last_lval.ident;
      if (id == ident_new("W"))
         strong = false;
      else if (id != ident_new("U"))
         parse_error(&state.last_loc, "expected U or W");
   }
   else
      expect(tID);

   psl_node_t rhs = p_psl_fl_property();

   consume(tRSQUARE);

   psl_node_t until = psl_new(P_UNTIL);
   psl_set_flag(until, PSL_F_LTL | (strong ? PSL_F_STRONG : 0));
   psl_add_operand(until, lhs);
   psl_add_operand(until, rhs);
   psl_set_loc(until, CURRENT_LOC);
   return until;
}

static bool p_psl_is_ltl_operator(ident_t *id, bool *strong)
{
   // Distinguish a signal named X, F or G from the LTL operators

   if (peek() != tID)
      return false;

   (void)peek_nth(1);
   const int head = state.tokenq_tail & (TOKENQ_SIZE - 1);
   *id = state.tokenq[head].lval.ident;

   static ident_t ids[3];
   if (ids[0] == NULL) {
      ids[0] = ident_new("X");
      ids[1] = ident_new("F");
      ids[2] = ident_new("G");
   }

   if (*id != ids[0] && *id != ids[1] && *id != ids[2])
      return false;

   const token_t next = peek_nth(2);

   *strong = (*id == ids[0] && next == tBAR);
   if (*strong)
      return true;

   if (query_name(nametab, *id, NULL) != 0)
      return false;   // Refers to a declaration

   switch (next) {
   case tID:
   case tLPAREN:
   case tLBRACE:
   case tLSQUARE:
   case tPSLNEXT:
   case tNEXT1:
   case tNEVER:
   case tALWAYS:
   case tNOT:
   case tNEXTA:
   case tNEXTA1:
   case tNEXTE:
   case tNEXTE1:
   case tNEXTEVENT:
   case tNEXTEVENT1:
   case tFOR:
      return true;
   default:
      return false;
   }
}

static bool p_psl_is_obe_operator(void)
{
   if (peek() != tID)
      return false;

   (void)peek_nth(1);
   const int head = state.tokenq_tail & (TOKENQ_SIZE - 1);
   ident_t id = state.tokenq[head].lval.ident;

   const char *names[] = { "AG", "AF", "AX", "EG", "EF", "EX" };
   for (int i = 0; i < ARRAY_LEN(names); i++) {
      if (id == ident_new(names[i]) && query_name(nametab, id, NULL) == 0)
         return true;
   }

   return false;
}

static psl_node_t p_psl_fl_primary(void)
{
   // Boolean | ( FL_Property ) | FL_Property @ Clock_Expression
   //   | always FL_Property
   //   | never FL_Property
   //   | eventually! FL_Property
   //   | next FL_Property | next [ Number ] FL_Property
   //   | next! FL_Property | next! [ Number ] FL_Property
   //   | next_event ( Boolean ) ( FL_Property )
   //   | next_event ( Boolean ) ( FL_Property )
   //   | next_event! ( Boolean ) [ Number ] ( FL_Property )
   //   | next_event! ( Boolean ) [ Number ] ( FL_Property )
   //   | FL_Property -> FL_Property
   //   | FL_Property <-> FL_Property
   //   | FL_Property or FL_Property
   //   | FL_Property and FL_Property
   //   | FL_Property until! FL_Property
   //   | FL_Property until!_ FL_Property
   //   | FL_Property until FL_Property
   //   | FL_Property until_ FL_Property
   //   | FL_Property sync_abort Boolean
   //   | FL_Property async_abort Boolean
   //   | FL_Property abort Boolean
   //   | Sequence [ ! ]
   //   | Sequence |-> FL_Property
   //   | Sequence |=> FL_Property

   BEGIN("FL property");

   psl_node_t p = NULL;
   const token_t tok = peek();
   switch (tok) {
   case tALWAYS:
      {
         consume(tALWAYS);

         p = psl_new(P_ALWAYS);
         psl_set_value(p, p_psl_fl_property());
         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tNEVER:
      {
         consume(tNEVER);

         p = psl_new(P_NEVER);
         psl_set_value(p, p_psl_fl_property());
         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tEVENTUALLY:
      {
         consume(tEVENTUALLY);

         p = psl_new(P_EVENTUALLY);
         psl_set_value(p, p_psl_fl_property());
         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tPSLNEXT:
      if (peek_nth(2) == tLPAREN && peek_nth(3) == tID
          && peek_nth(4) == tRPAREN && is_vhdl_infix_op(peek_nth(5))) {
         // Built-in function call used in an expression such as
         // next(x) = y
         p = p_hdl_expression(NULL, PSL_TYPE_BOOLEAN);
         break;
      }
      // Fall-through
   case tNEXT1:
      {
         consume(tok);

         p = psl_new(P_NEXT);

         if (tok == tNEXT1)
            psl_set_flag(p, PSL_F_STRONG);

         if (optional(tLSQUARE)) {
            psl_node_t count = p_hdl_expression(NULL, PSL_TYPE_NUMERIC);
            psl_set_delay(p, count);

            consume(tRSQUARE);
         }

         psl_set_value(p, p_psl_fl_property());
         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tNEXTA:
   case tNEXTA1:
      {
         consume(tok);

         p = psl_new(P_NEXT_A);

         if (tok == tNEXTA1)
            psl_set_flag(p, PSL_F_STRONG);

         consume(tLSQUARE);

         psl_set_delay(p, p_psl_range(NULL));

         consume(tRSQUARE);

         psl_set_value(p, p_psl_fl_property());
         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tNEXTE:
   case tNEXTE1:
      {
         consume(tok);

         p = psl_new(P_NEXT_E);

         if (tok == tNEXTE1)
            psl_set_flag(p, PSL_F_STRONG);

         consume(tLSQUARE);

         psl_set_delay(p, p_psl_range(NULL));

         consume(tRSQUARE);

         psl_set_value(p, p_psl_fl_property());
         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tNEXTEVENT:
   case tNEXTEVENT1:
   case tNEXTEVENTA:
   case tNEXTEVENTA1:
   case tNEXTEVENTE:
   case tNEXTEVENTE1:
      {
         consume(tok);

         const bool strong = (tok == tNEXTEVENT1 || tok == tNEXTEVENTA1
                              || tok == tNEXTEVENTE1);

         psl_kind_t kind;
         switch (tok) {
         case tNEXTEVENTA:
         case tNEXTEVENTA1:
            kind = P_NEXT_EVENT_A;
            break;
         case tNEXTEVENTE:
         case tNEXTEVENTE1:
            kind = P_NEXT_EVENT_E;
            break;
         default:
            kind = P_NEXT_EVENT;
            break;
         }

         p = psl_new(kind);

         if (strong)
            psl_set_flag(p, PSL_F_STRONG);

         consume(tLPAREN);
         psl_add_operand(p, p_psl_boolean(NULL));
         consume(tRPAREN);

         if (kind == P_NEXT_EVENT) {
            if (optional(tLSQUARE)) {
               psl_node_t count = p_hdl_expression(NULL, PSL_TYPE_NUMERIC);
               psl_set_delay(p, count);

               consume(tRSQUARE);
            }
         }
         else {
            consume(tLSQUARE);
            psl_set_delay(p, p_psl_range(NULL));
            consume(tRSQUARE);
         }

         consume(tLPAREN);
         psl_set_value(p, p_psl_fl_property());
         consume(tRPAREN);

         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tFOR:
      consume(tFOR);
      p = p_psl_param_property(PSL_LOGIC_AND, true);
      break;

   case tLSQUARE:
      p = p_psl_ltl_until();
      break;

   case tNOT:
      if (peek_nth(2) == tLPAREN || peek_nth(2) == tLBRACE) {
         consume(tNOT);

         psl_node_t operand = psl_as_boolean(p_psl_fl_primary());
         if (psl_kind(operand) == P_HDL_EXPR) {
            tree_t fcall = tree_new(T_FCALL);
            tree_set_ident(fcall, well_known(W_OP_NOT));
            tree_set_loc(fcall, CURRENT_LOC);
            add_param(fcall, psl_tree(operand), P_POS, NULL);

            psl_set_tree(operand, fcall);
            psl_set_loc(operand, CURRENT_LOC);

            if (is_vhdl_infix_op(peek())) {
               tree_t expr = p_expression_with_head(fcall);
               psl_set_tree(operand, expr);
            }

            p = operand;
         }
         else {
            p = psl_new(P_LOGICAL);
            psl_set_subkind(p, PSL_LOGIC_NOT);
            psl_add_operand(p, operand);
            psl_set_loc(p, CURRENT_LOC);
         }
      }
      else
         p = p_hdl_expression(NULL, PSL_TYPE_BOOLEAN);
      break;

   case tID:
      {
         ident_t id;
         bool strong;
         if (p_psl_is_ltl_operator(&id, &strong)) {
            consume(tID);
            if (strong)
               consume(tBAR);

            if (id == ident_new("X")) {
               p = psl_new(P_NEXT);
               if (strong)
                  psl_set_flag(p, PSL_F_STRONG);
               psl_set_value(p, p_psl_fl_property_prec(PSL_PREC_SUFFIX + 1));
            }
            else if (id == ident_new("F")) {
               p = psl_new(P_EVENTUALLY);
               psl_set_flag(p, PSL_F_LTL);
               psl_set_value(p, p_psl_fl_property_prec(PSL_PREC_SUFFIX + 1));
            }
            else {
               p = psl_new(P_ALWAYS);
               psl_set_value(p, p_psl_fl_property_prec(PSL_PREC_SUFFIX + 1));
            }

            psl_set_loc(p, CURRENT_LOC);
         }
         else if (p_psl_is_obe_operator()) {
            consume(tID);
            parse_error(&state.last_loc, "OBE properties are not supported in "
                        "simulation");
            p = p_psl_fl_property_prec(PSL_PREC_SUFFIX + 1);
         }
         else {
            tree_t name = p_name(N_PSL);

            if (tree_kind(name) == T_REF && tree_has_ref(name)
                && tree_kind(tree_ref(name)) == T_PSL_DECL)
               p = p_psl_instance(tree_ref(name), true);
            else
               p = p_hdl_expression(name, PSL_TYPE_BOOLEAN);
         }
      }
      break;

   case tLPAREN:
      {
         consume(tLPAREN);

         if (peek() == t2LSQUARE) {
            p = p_psl_proc_block(NULL);
            psl_set_value(p, p_psl_fl_property());
         }
         else
            p = p_psl_fl_property();

         consume(tRPAREN);

         if (psl_kind(p) == P_HDL_EXPR && is_vhdl_infix_op(peek())) {
            // Handle awkward cases like "always x -> (x or y) = '1'"
            // where we cannot determine ahead-of-time whether (x or y)
            // is a VHDL expression or PSL property
            tree_t expr = p_expression_with_head(psl_tree(p));
            psl_set_tree(p, expr);
         }

         psl_set_loc(p, CURRENT_LOC);
      }
      break;

   case tLBRACE:
   case tPLUSRPT:
   case tTIMESRPT:
   case tGOTORPT:
   case tEQRPT:
      p = p_psl_sequence();

      if (optional(tBAR)) {
         // Strong sequence: the "!" replacement character is lexed as "|"
         psl_node_t strong = psl_new(P_SERE);
         psl_set_subkind(strong, PSL_SERE_CONCAT);
         psl_add_operand(strong, p);
         psl_set_flag(strong, PSL_F_STRONG);
         psl_set_loc(strong, CURRENT_LOC);

         p = strong;
      }
      break;

   default:
      p = p_hdl_expression(NULL, PSL_TYPE_BOOLEAN);
      break;
   }

   return p;
}


static int p_psl_infix_prec(token_t tok)
{
   switch (tok) {
   case tIFIMPL:
   case tIFFIMPL:
      return PSL_PREC_IMPL;
   case tOR:
      return PSL_PREC_OR;
   case tAND:
      return PSL_PREC_AND;
   case tUNTIL:
   case tUNTIL_:
   case tUNTIL1:
   case tUNTIL1_:
   case tBEFORE:
   case tBEFORE_:
   case tBEFORE1:
   case tBEFORE1_:
      return PSL_PREC_UNTIL;
   case tABORT:
   case tASYNC_ABORT:
   case tSYNC_ABORT:
      return PSL_PREC_ABORT;
   case tAT:
      return PSL_PREC_CLOCK;
   case tSUFFIXOVR:
   case tSUFFIXNON:
      return PSL_PREC_SUFFIX;
   default:
      return -1;
   }
}

static psl_node_t psl_as_boolean(psl_node_t p)
{
   // Convert b1 -> b2 and b1 <-> b2 used as an operand of another
   // operator into a single Boolean expression

   if (psl_kind(p) != P_LOGICAL)
      return p;

   const psl_logic_t kind = psl_subkind(p);
   if (kind != PSL_LOGIC_IF && kind != PSL_LOGIC_IFF)
      return p;

   psl_node_t left = psl_operand(p, 0);
   psl_node_t right = psl_operand(p, 1);
   if (psl_kind(left) != P_HDL_EXPR || psl_kind(right) != P_HDL_EXPR)
      return p;

   tree_t expr = make_implication_tree(psl_tree(left), psl_tree(right),
                                       kind == PSL_LOGIC_IFF, psl_loc(p));

   psl_seen_syntax = true;

   psl_node_t b = psl_new(P_HDL_EXPR);
   psl_set_type(b, PSL_TYPE_BOOLEAN);
   psl_set_tree(b, expr);
   psl_set_loc(b, psl_loc(p));
   return b;
}

static psl_node_t p_psl_fl_property_prec(int min_prec)
{
   psl_node_t p = p_psl_fl_primary();

   for (;;) {
      const token_t infix = peek();
      const int prec = p_psl_infix_prec(infix);
      if (prec < min_prec)
         return p;

      consume(infix);

      p = psl_as_boolean(p);

      switch (infix) {
      case tIFIMPL:
      case tIFFIMPL:
      case tAND:
      case tOR:
         {
            psl_logic_t kind;
            switch (infix) {
            case tAND:     kind = PSL_LOGIC_AND; break;
            case tOR:      kind = PSL_LOGIC_OR; break;
            case tIFIMPL:  kind = PSL_LOGIC_IF; break;
            case tIFFIMPL: kind = PSL_LOGIC_IFF; break;
            default: should_not_reach_here();
            }

            const bool right_assoc = (kind == PSL_LOGIC_IF || kind == PSL_LOGIC_IFF);
            psl_node_t right =
               p_psl_fl_property_prec(right_assoc ? prec : prec + 1);

            if (kind == PSL_LOGIC_AND || kind == PSL_LOGIC_OR)
               right = psl_as_boolean(right);

            const bool both_hdl =
               psl_kind(p) == P_HDL_EXPR && psl_kind(right) == P_HDL_EXPR;

            if (both_hdl && (kind == PSL_LOGIC_AND || kind == PSL_LOGIC_OR)) {
               // A logical operation where the two operands are HDL
               // expressions should be parsed as a single HDL expression
               ident_t op = well_known(kind == PSL_LOGIC_OR ? W_OP_OR : W_OP_AND);

               tree_t fcall = tree_new(T_FCALL);
               tree_set_ident(fcall, op);
               tree_set_loc(fcall, CURRENT_LOC);
               add_param(fcall, psl_tree(p), P_POS, NULL);
               add_param(fcall, psl_tree(right), P_POS, NULL);

               psl_set_tree(p, fcall);
               psl_set_loc(p, CURRENT_LOC);
            }
            else {
               psl_node_t log = psl_new(P_LOGICAL);
               psl_set_subkind(log, kind);
               psl_add_operand(log, p);
               psl_add_operand(log, right);
               psl_set_loc(log, CURRENT_LOC);

               p = log;
            }
         }
         break;

      case tSUFFIXOVR:
      case tSUFFIXNON:
         {
            const psl_suffix_impl_t kind =
               infix == tSUFFIXOVR ? PSL_SUFFIX_OVERLAP : PSL_SUFFIX_NON;

            psl_node_t suff = psl_new(P_SUFFIX_IMPL);
            psl_set_subkind(suff, kind);
            psl_add_operand(suff, p);
            psl_add_operand(suff, p_psl_fl_property_prec(PSL_PREC_IMPL));
            psl_set_loc(suff, CURRENT_LOC);

            p = suff;
         }
         break;

      case tUNTIL:
      case tUNTIL_:
      case tUNTIL1:
      case tUNTIL1_:
         {
            psl_flags_t flags = 0;
            if (infix == tUNTIL1 || infix == tUNTIL1_)
               flags |= PSL_F_STRONG;
            if (infix == tUNTIL_ || infix == tUNTIL1_)
               flags |= PSL_F_INCLUSIVE;

            psl_node_t until = psl_new(P_UNTIL);
            psl_set_flag(until, flags);
            psl_add_operand(until, p);
            psl_add_operand(until, psl_as_boolean(p_psl_fl_property_prec(prec)));
            psl_set_loc(until, CURRENT_LOC);

            p = until;
         }
         break;

      case tBEFORE:
      case tBEFORE_:
      case tBEFORE1:
      case tBEFORE1_:
         {
            psl_flags_t flags = 0;
            if (infix == tBEFORE1 || infix == tBEFORE1_)
               flags |= PSL_F_STRONG;
            if (infix == tBEFORE_ || infix == tBEFORE1_)
               flags |= PSL_F_INCLUSIVE;

            psl_node_t before = psl_new(P_BEFORE);
            psl_set_flag(before, flags);
            psl_add_operand(before, p);
            psl_add_operand(before, psl_as_boolean(p_psl_fl_property_prec(prec)));
            psl_set_loc(before, CURRENT_LOC);

            p = before;
         }
         break;

      case tABORT:
      case tASYNC_ABORT:
      case tSYNC_ABORT:
         {
            const psl_abort_t kind =
               infix == tSYNC_ABORT ? PSL_ABORT_SYNC : PSL_ABORT_ASYNC;

            psl_node_t abort = psl_new(P_ABORT);
            psl_set_subkind(abort, kind);
            psl_add_operand(abort, p);
            psl_add_operand(abort, p_hdl_expression(NULL, PSL_TYPE_BOOLEAN));
            psl_set_loc(abort, CURRENT_LOC);

            p = abort;
         }
         break;

      case tAT:
         {
            type_t std_bool = std_type(NULL, STD_BOOLEAN);
            tree_t expr = solve_types(nametab, p_expression(), std_bool);

            psl_node_t clk = psl_new(P_CLOCKED);
            psl_set_value(clk, p);
            psl_set_tree(clk, expr);
            psl_set_loc(clk, CURRENT_LOC);

            p = clk;
         }
         break;

      default:
         should_not_reach_here();
      }
   }
}

static psl_node_t p_psl_fl_property(void)
{
   return p_psl_fl_property_prec(PSL_PREC_IMPL);
}

static void p_psl_report(psl_node_t p)
{
   consume(tREPORT);

   type_t std_string = std_type(NULL, STD_STRING);
   tree_t m = solve_types(nametab, p_expression(), std_string);
   psl_set_message(p, m);
}

static psl_node_t p_psl_property(void)
{
   // Replicator Property | FL_Property | OBE_Property

   BEGIN("property");

   if (optional(tFORALL))
      return p_psl_param_property(PSL_LOGIC_AND, false);

   return p_psl_fl_property();
}

static psl_node_t p_psl_assert_directive(void)
{
   // assert Property [ report String ] ;

   BEGIN("assert directive");

   consume(tASSERT);

   psl_node_t p = with_default_clock(p_psl_property());

   psl_node_t a = psl_new(P_ASSERT);
   psl_set_value(a, p);

   if (peek() == tREPORT)
      p_psl_report(a);

   consume(tSEMI);

   psl_set_loc(a, CURRENT_LOC);
   return a;
}

static psl_node_t p_psl_assume_directive(void)
{
   // assume Property ;
   // assume_guarantee Property [ report String ] ;

   BEGIN("assume directive");

   token_t tok = one_of(tASSUME, tASSUMEG);

   psl_node_t a = psl_new(P_ASSUME);
   if (tok == tASSUME)
      psl_set_subkind(a, PSL_NO_GUARANTEE);
   else
      psl_set_subkind(a, PSL_GUARANTEE);

   psl_node_t p = with_default_clock(p_psl_property());
   psl_set_value(a, p);

   if (peek() == tREPORT && tok == tASSUMEG)
      p_psl_report(a);

   consume(tSEMI);

   psl_set_loc(a, CURRENT_LOC);
   return a;
}

static psl_node_t p_psl_restrict_directive(void)
{
   // restrict Sequence  ;
   // restrict_guarantee Sequence [ report String ] ;

   BEGIN("restrict directive");

   token_t tok = peek();
   assert(tok == tRESTRICT || tok == tRESTRICTG);
   consume(tok);

   psl_node_t a = psl_new(P_RESTRICT);
   if (tok == tRESTRICT)
      psl_set_subkind(a, PSL_NO_GUARANTEE);
   else
      psl_set_subkind(a, PSL_GUARANTEE);

   psl_node_t p = with_default_clock(p_psl_sequence());
   psl_set_value(a, p);

   if (peek() == tREPORT && tok == tRESTRICTG)
      p_psl_report(a);

   consume(tSEMI);

   psl_set_loc(a, CURRENT_LOC);
   return a;
}

static psl_node_t p_psl_fairness(void)
{
   // fairness Boolean ;
   // strong fairness Boolean , Boolean ;

   BEGIN("fairness statement");

   psl_flags_t flags = 0;
   if (optional(tSTRONG))
      flags |= PSL_F_STRONG;

   consume(tFAIRNESS);

   psl_node_t a = psl_new(P_FAIRNESS);
   psl_set_flag(a, flags);

   tree_t e1 = p_expression();

   psl_node_t p1 = psl_new(P_HDL_EXPR);
   psl_set_tree(p1, solve_psl_condition(nametab, e1));

   psl_add_operand(a, p1);

   if (flags & PSL_F_STRONG) {
      consume(tCOMMA);

      tree_t e2 = p_expression();

      psl_node_t p2 = psl_new(P_HDL_EXPR);
      psl_set_tree(p2, solve_psl_condition(nametab, e2));

      psl_add_operand(a, p2);
   }

   consume(tSEMI);

   psl_set_loc(a, CURRENT_LOC);
   return a;
}

static psl_node_t p_psl_cover_directive(void)
{
   // cover Sequence [ report String ] ;

   BEGIN("cover directive");

   consume(tCOVER);

   psl_node_t p = with_default_clock(p_psl_sequence());

   psl_node_t a = psl_new(P_COVER);
   psl_set_value(a, p);

   if (peek() == tREPORT)
      p_psl_report(a);

   consume(tSEMI);

   psl_set_loc(a, CURRENT_LOC);
   return a;
}

static psl_node_t p_psl_verification_directive(void)
{
   // Assert_Directive | Assume_Directive | Restrict_Directive
   //   | Restrict!_Directive | Cover_Directive | Fairness_Statement

   BEGIN("verification directive");

   switch (peek()) {
   case tASSERT:
      return p_psl_assert_directive();
   case tASSUME:
   case tASSUMEG:
      return p_psl_assume_directive();
   case tRESTRICT:
   case tRESTRICTG:
      return p_psl_restrict_directive();
   case tFAIRNESS:
   case tSTRONG:
      return p_psl_fairness();
   case tCOVER:
      return p_psl_cover_directive();
   default:
      one_of(tASSERT, tASSUME, tASSUMEG, tRESTRICT, tRESTRICTG, tFAIRNESS,
             tSTRONG, tCOVER);
      return NULL;
   }
}

static void declare_psl_signal(tree_t directive)
{
   // Implicit signal for the SIGNAL attribute of a labelled directive

   if (standard() < STD_19)
      return;

   tree_t s = tree_new(T_SIGNAL_DECL);
   tree_set_ident(s, ident_prefix(tree_ident(directive), ident_new("SIGNAL"),
                                  '$'));
   tree_set_loc(s, tree_loc(directive));
   tree_set_type(s, std_type(NULL, STD_BOOLEAN));
   tree_set_flag(s, TREE_F_PREDEFINED);

   tree_add_decl(find_enclosing(nametab, S_DECLARATIVE_REGION), s);
   insert_name(nametab, s, NULL);
}

static tree_t p_psl_directive(ident_t label)
{
   // [ Label : ] Verification_Directive

   BEGIN("PSL directive");

   tree_t t = tree_new(T_PSL_DIRECT);

   scan_as_psl();

   // Verification directive can contain Proc_Block with
   // local declarations -> Push scope
   push_scope(nametab);
   insert_names_for_psl(nametab);

   psl_node_t p = p_psl_verification_directive();

   scan_as_vhdl();

   if (p != NULL) {
      tree_set_psl(t, p);
      psl_check(p, nametab);
   }

   pop_scope(nametab);

   tree_set_loc(t, CURRENT_LOC);
   ensure_labelled(t, label);

   if (label) {
      insert_name(nametab, t, NULL);
      declare_psl_signal(t);
   }

   return t;
}

static tree_t p_psl_property_declaration(void)
{
   // property PSL_Identifier [ ( Formal_Parameter_List ) ] is Property ;

   BEGIN("PSL property declaration");

   scan_as_psl();

   psl_node_t decl = psl_new(P_PROPERTY_DECL);

   consume(tPROPERTY);

   ident_t ident = p_identifier();
   psl_set_ident(decl, ident);

   tree_t t = tree_new(T_PSL_DECL);
   tree_set_psl(t, decl);
   tree_set_ident(t, ident);
   insert_name(nametab, t, NULL);

   push_scope(nametab);
   scope_set_container(nametab, t);
   insert_names_for_psl(nametab);

   if (optional(tLPAREN)) {
      p_psl_formal_parameter_list(decl);
      consume(tRPAREN);
   }

   consume(tIS);

   psl_node_t prop = p_psl_property();
   psl_set_value(decl, prop);

   consume(tSEMI);

   psl_set_loc(decl, CURRENT_LOC);
   psl_check(decl, nametab);

   pop_scope(nametab);

   scan_as_vhdl();

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_psl_sequence_declaration(void)
{
   // sequence PSL_Identifier [ ( Formal_Parameter_List ) ] is Sequence ;

   BEGIN("PSL sequence declaration");

   scan_as_psl();

   psl_node_t decl = psl_new(P_SEQUENCE_DECL);

   consume(tSEQUENCE);

   ident_t ident = p_identifier();
   psl_set_ident(decl, ident);

   tree_t t = tree_new(T_PSL_DECL);
   tree_set_psl(t, decl);
   tree_set_ident(t, ident);
   insert_name(nametab, t, NULL);

   push_scope(nametab);
   scope_set_container(nametab, t);
   insert_names_for_psl(nametab);

   if (optional(tLPAREN)) {
      p_psl_formal_parameter_list(decl);
      consume(tRPAREN);
   }

   consume(tIS);

   psl_node_t prop = p_psl_sequence();
   psl_set_value(decl, prop);

   consume(tSEMI);

   psl_set_loc(decl, CURRENT_LOC);
   psl_check(decl, nametab);

   pop_scope(nametab);

   scan_as_vhdl();

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static tree_t p_psl_endpoint_declaration(void)
{
   // sequence PSL_Identifier is Sequence ;

   BEGIN("PSL endpoint declaration");

   scan_as_psl();

   psl_node_t decl = psl_new(P_ENDPOINT_DECL);

   consume(tENDPOINT);

   ident_t ident = p_identifier();
   psl_set_ident(decl, ident);

   tree_t t = tree_new(T_PSL_DECL);
   tree_set_psl(t, decl);
   tree_set_ident(t, ident);
   insert_name(nametab, t, NULL);

   push_scope(nametab);
   insert_names_for_psl(nametab);

   consume(tIS);

   psl_node_t prop = p_psl_sequence();
   psl_set_value(decl, prop);

   consume(tSEMI);

   psl_set_loc(decl, CURRENT_LOC);
   psl_check(decl, nametab);

   pop_scope(nametab);

   scan_as_vhdl();

   tree_set_loc(t, CURRENT_LOC);
   return t;
}

static void p_psl_declaration(tree_t parent)
{
   // Property_Declaration | Sequence_Declaration | Clock_Declaration

   BEGIN("PSL declaration");

   switch (peek()) {
   case tPROPERTY:
      tree_add_decl(parent, p_psl_property_declaration());
      break;
   case tSEQUENCE:
      tree_add_decl(parent, p_psl_sequence_declaration());
      break;
   case tDEFAULT:
      tree_add_decl(parent, p_psl_clock_declaration());
      break;
   case tENDPOINT:
      tree_add_decl(parent, p_psl_endpoint_declaration());
      break;
   default:
      one_of(tPROPERTY, tSEQUENCE, tDEFAULT, tENDPOINT);
      break;
   }
}

static tree_t p_psl_or_concurrent_assert(ident_t label)
{
   // Handle the ambiguity between a PSL assertion and a normal VHDL
   // concurrent assertion statement.
   //
   //  assert condition [ report expression ] [ severity expression ] ;
   //   | assert Property [ report String ] ;

   BEGIN("PSL or concurrent assertion statement");

   if (peek() == tPOSTPONED)
      return p_concurrent_assertion_statement(label);   // Cannot be PSL

   consume(tASSERT);

   push_scope(nametab);
   insert_names_for_psl(nametab);

   scan_as_psl();

   const bool saved_psl_syntax = psl_seen_syntax;
   psl_seen_syntax = false;

   psl_node_t p = p_psl_property();

   const bool is_psl = psl_seen_syntax;
   psl_seen_syntax = saved_psl_syntax;

   scan_as_vhdl();

   tree_t conc;
   if (psl_kind(p) == P_HDL_EXPR && !is_psl) {
      tree_t value = psl_tree(p);

      tree_t s = tree_new(T_ASSERT);
      tree_set_value(s, solve_condition(nametab, value));

      if (optional(tREPORT)) {
         tree_t message = p_expression();
         type_t std_string = std_type(NULL, STD_STRING);
         tree_set_message(s, solve_types(nametab, message, std_string));
      }

      if (optional(tSEVERITY)) {
         tree_t severity = p_expression();
         type_t std_severity = std_type(NULL, STD_SEVERITY_LEVEL);
         tree_set_severity(s, solve_types(nametab, severity, std_severity));
      }

      consume(tSEMI);

      tree_set_loc(s, CURRENT_LOC);

      conc = tree_new(T_CONCURRENT);
      tree_add_stmt(conc, s);
   }
   else {
      psl_node_t a = psl_new(P_ASSERT);
      psl_set_value(a, with_default_clock(p));

      if (peek() == tREPORT)
         p_psl_report(a);

      consume(tSEMI);

      psl_set_loc(a, CURRENT_LOC);
      psl_check(a, nametab);

      conc = tree_new(T_PSL_DIRECT);
      tree_set_psl(conc, a);
   }

   pop_scope(nametab);

   tree_set_loc(conc, CURRENT_LOC);
   ensure_labelled(conc, label);

   if (label) {
      insert_name(nametab, conc, NULL);
      if (tree_kind(conc) == T_PSL_DIRECT)
         declare_psl_signal(conc);
   }

   sem_check(conc, nametab);
   return conc;
}

static tree_t p_concurrent_statement(void)
{
   // block_statement | process_statement | concurrent_procedure_call_statement
   //   | concurrent_assertion_statement
   //   | concurrent_signal_assignment_statement
   //   | component_instantiation_statement | generate_statement
   //   | 2008: psl_directive

   BEGIN("concurrent statement");

   parse_rearm(&state);
   ident_t label = NULL;
   if ((peek() == tID) && (peek_nth(2) == tCOLON)) {
      label = p_identifier();
      consume(tCOLON);
   }

   switch (peek()) {
   case tPROCESS:
      return p_process_statement(label);

   case tCOMPONENT:
   case tENTITY:
   case tCONFIGURATION:
      return p_component_instantiation_statement(label, NULL);

   case tWITH:
      return p_concurrent_signal_assignment_statement(label, NULL);

   case tASSERT:
      if (standard() >= STD_08)
         return p_psl_or_concurrent_assert(label);
      else
         return p_concurrent_assertion_statement(label);

   case tCOVER:
   case tASSUME:
   case tASSUMEG:
   case tRESTRICT:
   case tRESTRICTG:
   case tFAIRNESS:
   case tSTRONG:
      return p_psl_directive(label);

   case tBLOCK:
      return p_block_statement(label);

   case tIF:
   case tFOR:
   case tCASE:
      return p_generate_statement(label);

   case tLPAREN:
   case tLTLT:
      return p_concurrent_signal_assignment_statement(label, NULL);

   case tID:
      {
         tree_t name = p_name(N_SUBPROGRAM);
         switch (peek()) {
         case tLE:
            return p_concurrent_signal_assignment_statement(label, name);
         case tGENERIC:
         case tPORT:
            return p_component_instantiation_statement(label, name);
         case tLPAREN:
            return p_concurrent_procedure_call_statement(label, name);
         }

         tree_t call = resolve_pcall(nametab, name);
         if (call == NULL)
            return p_component_instantiation_statement(label, name);
         else
            return p_concurrent_procedure_call_statement(label, call);
      }

   case tPOSTPONED:
      {
         const token_t tok2 = peek_nth(2);
         if (tok2 == tASSERT)
            return p_concurrent_assertion_statement(label);
         else if (tok2 == tID || tok2 == tLPAREN) {
            consume(tPOSTPONED);

            tree_t name = p_name(N_SUBPROGRAM), conc;
            if (peek() == tLE)
               conc = p_concurrent_signal_assignment_statement(label, name);
            else
               conc = p_concurrent_procedure_call_statement(label, name);

            // After an invalid procedure call this is the bare call
            if (tree_kind(conc) != T_PCALL)
               tree_set_flag(conc, TREE_F_POSTPONED);
            return conc;
         }
         else
            return p_process_statement(label);
      }
   default:
      expect(tPROCESS, tPOSTPONED, tCOMPONENT, tENTITY, tCONFIGURATION,
             tWITH, tASSERT, tBLOCK, tIF, tFOR, tCASE, tLPAREN, tID,
             STD(08, tLTLT));
      parse_sync(&state, 3);
      return ensure_labelled(tree_new(T_BLOCK), label);
   }
}

static void p_architecture_declarative_part(tree_t arch)
{
   // { block_declarative_item }

   BEGIN("architecture declarative part");

   while (not_at_items(tBEGIN))
      p_block_declarative_item(arch);
}

static void p_architecture_statement_part(tree_t arch)
{
   // { concurrent_statement }

   BEGIN("architecture statement part");

   while (not_at_items(tEND))
      p_concurrent_statement_or_psl(arch);
}

static void p_architecture_body(tree_t unit)
{
   // architecture identifier of entity_name is architecture_declarative_part
   //   begin architecture_statement_part end [ architecture ]
   //   [ architecture_simple_name ] ;

   BEGIN("architecture body");

   tree_change_kind(unit, T_ARCH);

   consume(tARCHITECTURE);

   ident_t arch_name = p_identifier();
   tree_set_ident(unit, arch_name);

   consume(tOF);

   tree_t e = NULL;
   ident_t entity_name = p_entity_name(&e);
   tree_set_ident2(unit, entity_name);

   consume(tIS);

   if (e != NULL) {
      tree_set_primary(unit, e);
      insert_names_from_context(nametab, e);
   }

   push_scope(nametab);

   if (entity_name != arch_name && e != NULL)
      insert_name(nametab, e, entity_name);

   ident_t ename = ident_prefix(lib_name(lib_work()), entity_name, '.');
   ident_t qual = ident_prefix(ename, arch_name, '-');
   scope_set_prefix(nametab, qual);

   tree_set_loc(unit, CURRENT_LOC);
   insert_name(nametab, unit, NULL);

   push_scope(nametab);
   scope_set_container(nametab, unit);

   if (e != NULL) {
      insert_generics(nametab, e);
      insert_ports(nametab, e);
      insert_decls(nametab, e);
   }

   continue_proc_labelling_from(e, nametab);

   p_architecture_declarative_part(unit);

   consume(tBEGIN);

   p_architecture_statement_part(unit);

   consume(tEND);
   optional(tARCHITECTURE);
   p_trailing_label(arch_name);
   consume(tSEMI);

   tree_set_ident(unit, qual);
   tree_set_loc(unit, CURRENT_LOC);

   sem_check(unit, nametab);

   pop_scope(nametab);
   pop_scope(nametab);
}

static void p_package_body_declarative_item(tree_t parent)
{
   // subprogram_declaration | subprogram_body | type_declaration
   //   | subtype_declaration | constant_declaration
   //   | shared_variable_declaration | file_declaration | alias_declaration
   //   | use_clause | group_template_declaration | group_declaration
   //
   // 2008: subprogram_instantiation_declaration | attribute_declaration
   //         | attribute_specification | package_instantiation_declaration
   //         | package_declaration

   BEGIN("package body declarative item");

   switch (peek()) {
   case tFUNCTION:
   case tPROCEDURE:
   case tIMPURE:
   case tPURE:
      if (peek_nth(3) == tIS && peek_nth(4) == tNEW)
         tree_add_decl(parent, p_subprogram_instantiation_declaration());
      else {
         tree_t spec = p_subprogram_specification();
         if (peek() == tSEMI)
            tree_add_decl(parent, p_subprogram_declaration(spec));
         else
            tree_add_decl(parent, p_subprogram_body(spec));
      }
      break;

   case tVARIABLE:
      require_std(STD_08, "variable declarations in packages");
      // Fall-through
   case tSHARED:
      p_variable_declaration(parent);
      break;

   case tFILE:
      p_file_declaration(parent);
      break;

   case tATTRIBUTE:
      if (peek_nth(3) == tOF)
         p_attribute_specification(parent);
      else
         tree_add_decl(parent, p_attribute_declaration());

      if (standard() < STD_08)
         parse_error(tree_loc(tree_decl(parent, tree_decls(parent) - 1)),
                     "package body may not contain attribute declarations or"
                     " specifications in VHDL-%s", standard_text(standard()));
      break;

   case tTYPE:
      p_type_declaration(parent);
      break;

   case tCONSTANT:
      p_constant_declaration(parent);
      break;

   case tSUBTYPE:
      tree_add_decl(parent, p_subtype_declaration());
      break;

   case tALIAS:
      p_alias_declaration(parent);
      break;

   case tUSE:
      p_use_clause(parent, tree_add_decl);
      break;

   case tGROUP:
      if (peek_nth(3) == tIS)
         tree_add_decl(parent, p_group_template_declaration());
      else
         tree_add_decl(parent, p_group_declaration());
      break;

   case tPACKAGE:
      if (peek_nth(4) == tNEW)
         tree_add_decl(parent, p_package_instantiation_declaration(NULL));
      else if (peek_nth(2) == tBODY) {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(parent, p_package_body(NULL));
      }
      else {
         require_std(STD_08, "nested package declarations");
         tree_add_decl(parent, p_package_declaration(NULL));
      }
      break;

   default:
      expect(tFUNCTION, tPROCEDURE, tSHARED, STD(08, tVARIABLE), tIMPURE,
             tPURE, tATTRIBUTE, tTYPE,
             tCONSTANT, tSUBTYPE, tFILE, tALIAS, tUSE, tGROUP,
             STD(08, tPACKAGE));
   }
}

static void p_package_body_declarative_part(tree_t unit)
{
   // { package_body_declarative_item }

   BEGIN("package body declarative part");

   while (not_at_items(tEND))
      p_package_body_declarative_item(unit);
}

static tree_t p_package_body(tree_t unit)
{
   // package body simple_name is package_body_declarative_part
   //   end [ package body ] [ simple_name ] ;

   BEGIN("package body");

   consume(tPACKAGE);
   consume(tBODY);

   ident_t name = p_identifier(), qual = name;

   tree_t body;
   if (unit != NULL) {
      // Package body as primary unit
      assert(tree_kind(unit) == T_DESIGN_UNIT);
      tree_change_kind(unit, T_PACK_BODY);
      body = unit;

      qual = ident_prefix(lib_name(lib_work()), name, '.');
   }
   else
      body = tree_new(T_PACK_BODY);

   tree_t pack = resolve_name(nametab, CURRENT_LOC, qual);
   if (pack != NULL && tree_kind(pack) != T_PACKAGE) {
      parse_error(CURRENT_LOC, "unit %pI is not a package", qual);
      pack = NULL;
   }
   else if (pack != NULL) {
      tree_set_primary(body, pack);
      insert_names_from_context(nametab, pack);
   }

   push_scope(nametab);

   tree_set_ident(body, ident_prefix(qual, ident_new("body"), '-'));
   tree_set_loc(body, CURRENT_LOC);

   scope_set_prefix(nametab, qual);
   insert_name(nametab, body, name);

   consume(tIS);

   push_scope(nametab);
   scope_set_container(nametab, body);

   if (pack != NULL) {
      insert_generics(nametab, pack);
      insert_decls(nametab, pack);
   }

   p_package_body_declarative_part(body);

   if (pack != NULL && (tree_global_flags(pack) & TREE_GF_DEFERRED_INST))
      package_body_deferred_instantiation(pack, body);

   consume(tEND);

   if (optional(tPACKAGE))
      consume(tBODY);

   p_trailing_label(name);
   consume(tSEMI);

   tree_set_loc(body, CURRENT_LOC);
   sem_check(body, nametab);

   if (pack != NULL && tree_genmaps(pack) > 0) {
      const int ngenerics = tree_generics(pack);
      const int ngenmaps = tree_genmaps(pack);
      if (ngenerics == ngenmaps) {
         for (int i = 0; i < ngenerics; i++) {
            tree_t g = tree_generic(pack, i);
            tree_t m = tree_genmap(pack, i);
            tree_t value = tree_value(m);
            switch (tree_class(g)) {
            case C_TYPE:
               if (tree_kind(value) == T_TYPE_REF
                   && type_kind(tree_type(g)) == T_GENERIC)
                  map_generic_type(nametab, tree_type(g), tree_type(value));
               break;
            case C_FUNCTION:
            case C_PROCEDURE:
               if (tree_kind(value) == T_REF && tree_has_ref(value))
                  map_generic_subprogram(nametab, g, tree_ref(value));
               break;
            case C_PACKAGE:
               if (tree_kind(value) == T_REF && tree_has_ref(value)
                   && tree_has_value(g) && tree_has_ref(tree_value(g)))
                  map_generic_package(nametab, tree_ref(tree_value(g)),
                                      tree_ref(value));
               break;
            default:
               break;
            }
         }
         hash_t *map = get_generic_map(nametab);
         if (map != NULL)
            vhdl_instance_fixup(body, map);
      }
   }

   pop_scope(nametab);
   pop_scope(nametab);

   return body;
}

static void p_secondary_unit(tree_t unit)
{
   // architecture_body | package_body

   BEGIN("secondary unit");

   switch (peek()) {
   case tARCHITECTURE:
      p_architecture_body(unit);
      break;

   case tPACKAGE:
      p_package_body(unit);
      break;

   default:
      expect(tARCHITECTURE, tPACKAGE);
   }
}

static bool peek_psl_word(const char *word)
{
   // Words such as "inherit" are not reserved so recognise them by name
   if (peek() != tID)
      return false;

   ident_t id = state.tokenq[state.tokenq_tail].lval.ident;
   return ident_casecmp(id, ident_new(word));
}

static token_t replay_yylex(void)
{
   for (;;) {
      const token_t token = processed_yylex();
      switch (token) {
      case tSYNTHON:
      case tSYNTHOFF:
      case tCOVERAGEON:
      case tCOVERAGEOFF:
      case tTRANSLATEON:
      case tTRANSLATEOFF:
         break;   // Pragmas were handled when the unit was first analysed
      default:
         return token;
      }
   }
}

static ident_t vunit_source_text(const loc_t *start, const loc_t *end)
{
   // The source text of a verification unit is kept so that its items
   // can be analysed again in the scope where it is bound by a
   // configuration, inherited or instantiated

   const char *first = loc_get_source(start);
   if (first == NULL)
      return NULL;

   first += start->first_column;

   const char *last = loc_get_source(end);
   if (last == NULL || last + end->first_column < first)
      return NULL;

   last += end->first_column;

   return ident_new_n(first, last - first);
}

static void p_vunit_replay(tree_t vu, const loc_t *where)
{
   // Parse the items of a previously analysed verification unit again
   // in the current scope

   if (!tree_has_text(vu)) {
      parse_error(where, "sorry, the source text of verification unit %s "
                  "is not available", istr(ident_rfrom(tree_ident(vu), '.')));
      return;
   }

   ident_t text = tree_text(vu);
   const loc_t *loc = tree_loc(vu);

   const parse_state_t saved = state;

   state.tokenq_head = state.tokenq_tail = 0;
   state.lex_fn = replay_yylex;
   state.n_correct = RECOVER_THRESH;

   push_text(istr(text), ident_len(text), loc->file_ref, loc->first_line,
             loc->first_column);

   // Skip the header of the unit up to the opening brace
   while (peek() != tLBRACE && peek() != tEOF)
      drop_token(&state);

   if (optional(tLBRACE)) {
      while (not_at_token(tRBRACE))
         p_vunit_item(vunit_frame->unit);

      consume(tEOF);
   }

   pop_text();

   state = saved;
}

static bool vunit_is_active(ident_t qual)
{
   for (vunit_frame_t *f = vunit_frame; f != NULL; f = f->parent) {
      if (f->name == qual)
         return true;
   }

   return false;
}

static tree_t find_vunit(ident_t name, const loc_t *loc)
{
   ident_t qual = name;
   if (ident_runtil(name, '.') == name)
      qual = ident_prefix(lib_name(lib_work()), name, '.');

   tree_t vu = lib_get_qualified(qual);
   if (vu == NULL || tree_kind(vu) != T_VUNIT) {
      parse_error(loc, "cannot find verification unit %s", istr(name));
      return NULL;
   }

   return vu;
}

static void insert_vunit_context(tree_t vu)
{
   insert_names_from_context(nametab, vu);

   // Make the implicit library clause for the working library visible
   // with the name WORK
   ident_t work = lib_name(lib_work());
   const int ncontext = tree_contexts(vu);
   for (int i = 0; i < ncontext; i++) {
      tree_t c = tree_context(vu, i);
      if (tree_kind(c) == T_LIBRARY && tree_ident2(c) == work) {
         insert_name(nametab, c, well_known(W_WORK));
         break;
      }
   }
}

static ident_t vunit_label_prefix(ident_t suffix)
{
   ident_t outer = scope_label_prefix(nametab);
   if (outer == NULL)
      return ident_prefix(ident_new("_"), suffix, 0);
   else
      return ident_prefix(outer, suffix, '_');
}

static void p_inherit_spec(tree_t unit)
{
   // inherit vunit_Name { , vunit_Name } ;

   BEGIN("inherit specification");

   consume(tID);

   if (vunit_frame->seen_item)
      parse_error(CURRENT_LOC, "inherit specification must appear before "
                  "any other item in a verification unit");

   do {
      ident_t name = p_identifier();
      const loc_t loc = state.last_loc;

      ident_t qual = ident_prefix(lib_name(lib_work()), name, '.');
      if (vunit_is_active(qual)) {
         parse_error(&loc, "verification unit %s inherits itself",
                     istr(name));
         continue;
      }

      tree_t vu = find_vunit(name, &loc);
      if (vu == NULL)
         continue;

      // A unit inherited more than once directly or indirectly is only
      // included once
      bool seen = false;
      for (int i = 0; i < vunit_frame->inherited->count; i++)
         seen |= vunit_frame->inherited->items[i] == vu;

      if (seen)
         continue;

      APUSH(*vunit_frame->inherited, vu);

      const int ndecls = tree_decls(unit);
      ident_t prefix = vunit_label_prefix(name);

      // The names in the context clause of the inherited unit are only
      // visible in its own items
      push_scope(nametab);
      insert_vunit_context(vu);
      scope_set_label_prefix(nametab, prefix);

      vunit_frame_t frame = {
         .parent    = vunit_frame,
         .unit      = unit,
         .name      = tree_ident(vu),
         .kind      = tree_subkind(vu),
         .inherited = vunit_frame->inherited,
         .labels    = vunit_frame->labels,
      };
      vunit_frame = &frame;

      p_vunit_replay(vu, &loc);

      vunit_frame = frame.parent;

      pop_scope(nametab);

      // The declarations of the inherited unit are visible in the
      // inheriting unit
      const int ndecls_new = tree_decls(unit);
      for (int i = ndecls; i < ndecls_new; i++) {
         tree_t d = tree_decl(unit, i);
         if (tree_kind(d) == T_USE)
            insert_names_from_use(nametab, d);
         else
            insert_name(nametab, d, NULL);
      }
   } while (optional(tCOMMA));

   consume(tSEMI);
}

static void p_vunit_instance(tree_t unit)
{
   // label : vunit vunit_Name ;

   BEGIN("verification unit instance");

   ident_t label = p_identifier();
   const loc_t label_loc = state.last_loc;

   consume(tCOLON);
   consume(tVUNIT);

   ident_t name = p_identifier();
   const loc_t loc = state.last_loc;

   consume(tSEMI);

   ident_t qual = ident_prefix(lib_name(lib_work()), name, '.');
   if (vunit_is_active(qual)) {
      parse_error(&loc, "verification unit %s instantiates itself",
                  istr(name));
      return;
   }

   for (int i = 0; i < vunit_frame->labels->count; i++) {
      if (vunit_frame->labels->items[i] == label) {
         parse_error(&label_loc, "duplicate verification unit instance "
                     "label %s", istr(label));
         return;
      }
   }

   APUSH(*vunit_frame->labels, label);

   tree_t vu = find_vunit(name, &loc);
   if (vu == NULL)
      return;

   ident_t prefix = vunit_label_prefix(label);

   // Each instance has its own copy of the items of the instantiated
   // unit which are not visible outside it
   push_scope(nametab);
   insert_vunit_context(vu);
   scope_set_prefix(nametab, label);
   scope_set_label_prefix(nametab, prefix);

   tree_list_t inherited = AINIT;
   ident_array_t labels = AINIT;

   vunit_frame_t frame = {
      .parent    = vunit_frame,
      .unit      = unit,
      .name      = tree_ident(vu),
      .kind      = tree_subkind(vu),
      .inherited = &inherited,
      .labels    = &labels,
   };
   vunit_frame = &frame;

   p_vunit_replay(vu, &loc);

   vunit_frame = frame.parent;

   pop_scope(nametab);

   ACLEAR(inherited);
   ACLEAR(labels);
}

static tree_t find_labelled_stmt(tree_t container, ident_t label)
{
   const tree_kind_t kind = tree_kind(container);

   if (kind == T_IF_GENERATE) {
      const int nconds = tree_conds(container);
      for (int i = 0; i < nconds; i++) {
         tree_t s = find_labelled_stmt(tree_cond(container, i), label);
         if (s != NULL)
            return s;
      }

      return NULL;
   }

   const int nstmts = tree_stmts(container);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(container, i);
      if (kind == T_CASE_GENERATE) {
         tree_t s2 = find_labelled_stmt(s, label);
         if (s2 != NULL)
            return s2;
      }
      else if (tree_ident(s) == label)
         return s;
   }

   return NULL;
}

static tree_t instance_design_unit(tree_t inst)
{
   // Find the architecture of the design entity bound to an instance

   tree_t ref = tree_ref(inst);
   switch (tree_kind(ref)) {
   case T_ARCH:
      return ref;
   case T_CONFIGURATION:
      {
         // The block configuration follows any use clauses and attribute
         // specifications of the configuration declarative part
         tree_t bcfg = tree_decl(ref, tree_decls(ref) - 1);
         if (tree_kind(bcfg) == T_BLOCK_CONFIG && tree_has_ref(bcfg))
            return tree_ref(bcfg);
         else
            return NULL;
      }
   case T_COMPONENT:
      {
         if (tree_has_spec(inst)) {
            tree_t spec = tree_spec(inst);
            if (!tree_has_value(spec))
               return NULL;

            tree_t bind = tree_value(spec);
            if (!tree_has_ref(bind))
               return NULL;

            tree_t unit = tree_ref(bind);
            if (tree_kind(unit) == T_ARCH)
               return unit;
            else if (tree_kind(unit) == T_CONFIGURATION) {
               // The block configuration follows any use clauses and attribute
               // specifications of the configuration declarative part
               tree_t bcfg = tree_decl(unit, tree_decls(unit) - 1);
               if (tree_kind(bcfg) == T_BLOCK_CONFIG && tree_has_ref(bcfg))
                  return tree_ref(bcfg);
               else
                  return NULL;
            }

            ref = unit;
         }
         else {
            // Default binding to an entity with the same name as the
            // component in the working library
            ident_t qual = ident_prefix(lib_name(lib_work()),
                                        tree_ident(ref), '.');
            if ((ref = lib_get_qualified(qual)) == NULL
                || tree_kind(ref) != T_ENTITY)
               return NULL;
         }
      }
      // Fall-through
   case T_ENTITY:
      {
         ident_t qual = tree_ident(ref);
         lib_t lib = lib_find(ident_until(qual, '.'));
         return lib ? find_default_arch(lib, qual) : NULL;
      }
   default:
      return NULL;
   }
}

static tree_t p_vunit_binding(tree_t unit, ident_t *spec, tree_t *arch)
{
   // Hierarchical_HDL_Name ::=
   //    entity_name [ ( architecture_name ) ] { . instance_label }

   BEGIN("verification unit binding");

   ident_t lib = lib_name(lib_work());
   ident_t ename = p_identifier();

   tree_t decl = NULL;
   if (peek() == tDOT) {
      query_name(nametab, ename, &decl);
      if (decl != NULL && tree_kind(decl) == T_LIBRARY) {
         lib = tree_ident2(decl);
         consume(tDOT);
         ename = p_identifier();
      }
   }

   const loc_t entity_loc = *CURRENT_LOC;

   ident_t qual = ident_prefix(lib, ename, '.');
   tree_t entity = resolve_name(nametab, &entity_loc, qual);
   if (entity != NULL && tree_kind(entity) != T_ENTITY) {
      parse_error(&entity_loc, "%s is not an entity", istr(ename));
      entity = NULL;
   }

   ident_t arch_name = NULL;
   if (optional(tLPAREN)) {
      arch_name = p_identifier();
      consume(tRPAREN);
   }

   tree_t scope = NULL;
   if (entity != NULL) {
      if (arch_name != NULL) {
         ident_t arch_qual = ident_prefix(qual, arch_name, '-');
         if ((scope = lib_get_qualified(arch_qual)) == NULL)
            parse_error(&entity_loc, "cannot find architecture %s of entity "
                        "%s", istr(arch_name), istr(ename));
      }
      else if ((scope = find_default_arch(lib_find(lib), qual)) == NULL)
         parse_error(&entity_loc, "no suitable architecture for %s",
                     istr(qual));
   }

   LOCAL_TEXT_BUF tb = tb_new();
   tb_cat(tb, istr(qual));
   if (arch_name != NULL)
      tb_printf(tb, "-%s", istr(arch_name));

   // Walk down the instance path to find the design unit to which the
   // names in the verification unit are bound: block and generate
   // statement labels may appear before an instance label
   while (optional(tDOT)) {
      ident_t label = p_identifier();
      tb_printf(tb, ".%s", istr(label));

      if (scope == NULL)
         continue;

      tree_t found = find_labelled_stmt(scope, label);
      if (found == NULL) {
         parse_error(CURRENT_LOC, "no instance with label %s in %s",
                     istr(label), istr(tree_ident(scope)));
         scope = NULL;
         continue;
      }

      switch (tree_kind(found)) {
      case T_INSTANCE:
         if ((scope = instance_design_unit(found)) == NULL)
            parse_error(CURRENT_LOC, "cannot find the design entity bound "
                        "to instance %s", istr(label));
         break;
      case T_BLOCK:
      case T_FOR_GENERATE:
      case T_IF_GENERATE:
      case T_CASE_GENERATE:
         scope = found;
         break;
      default:
         parse_error(CURRENT_LOC, "%s is not an instance, block or generate "
                     "statement label", istr(label));
         scope = NULL;
         break;
      }
   }

   if (scope != NULL && tree_kind(scope) != T_ARCH) {
      parse_error(CURRENT_LOC, "sorry, binding a verification unit to a "
                  "block or generate statement is not supported");
      scope = NULL;
   }

   *spec = ident_new(tb_get(tb));
   *arch = scope;
   return entity;
}

static void p_vunit_item(tree_t unit)
{
   // inherit_spec | override_spec | vunit_instantiation | hdl_declaration
   //   | psl_declaration | verification_directive | concurrent_statement

   BEGIN("verification unit item");

   if (peek_psl_word("inherit") && peek_nth(2) == tID) {
      p_inherit_spec(unit);
      return;
   }

   vunit_frame->seen_item = true;

   if (peek_psl_word("override") && peek_nth(2) == tID) {
      consume(tID);

      do {
         tree_t name = p_name(0);
         tree_t decl = tree_kind(name) == T_REF && tree_has_ref(name)
            ? tree_ref(name) : NULL;

         if (decl == NULL)
            ;   // Error already reported
         else if (tree_kind(decl) != T_SIGNAL_DECL)
            parse_error(tree_loc(name), "only a signal may be overridden");
         else
            add_param(unit, name, P_POS, NULL);
      } while (optional(tCOMMA));

      consume(tSEMI);
   }
   else if (peek() == tID && peek_nth(2) == tCOLON && peek_nth(3) == tVUNIT)
      p_vunit_instance(unit);
   else if (scan(tSIGNAL, tTYPE, tSUBTYPE, tCONSTANT, tFUNCTION, tIMPURE,
                 tPURE, tPROCEDURE, tALIAS, tATTRIBUTE, tFILE, tUSE,
                 tSHARED, tGROUP, tDEFAULT, tSEQUENCE, tPROPERTY))
      p_block_declarative_item(unit);
   else if (peek() == tSTARTPSL)
      p_concurrent_statement_or_psl(unit);
   else {
      tree_t s = p_concurrent_statement();

      const int kind = vunit_frame->kind;

      psl_kind_t pk = P_LAST_PSL_KIND;
      if (tree_kind(s) == T_PSL_DIRECT)
         pk = psl_kind(tree_psl(s));
      else if (tree_kind(s) == T_CONCURRENT && tree_stmts(s) > 0
               && tree_kind(tree_stmt(s, 0)) == T_ASSERT)
         pk = P_ASSERT;

      if (kind == VERIF_MODE && (pk == P_ASSERT || pk == P_COVER))
         parse_error(tree_loc(s), "%s directive is not allowed in a vmode",
                     pk == P_ASSERT ? "assert" : "cover");
      else if (kind == VERIF_PROP && pk == P_ASSUME)
         parse_error(tree_loc(s), "assume directive is not allowed in a "
                     "vprop");

      tree_add_stmt(unit, s);
   }
}

static void p_verification_unit(tree_t unit)
{
   // vunit PSL_Identifier [ ( Hierarchical_HDL_Name ) ]
   //   { { inherit_spec } { vunit_item } }
   //   | vprop ... | vmode ...

   BEGIN("verification unit");

   tree_change_kind(unit, T_VUNIT);

   switch (one_of(tVUNIT, tVPROP, tVMODE)) {
   case tVUNIT: tree_set_subkind(unit, VERIF_UNIT); break;
   case tVPROP: tree_set_subkind(unit, VERIF_PROP); break;
   default:     tree_set_subkind(unit, VERIF_MODE); break;
   }

   const loc_t start_loc = *CURRENT_LOC;

   ident_t name = p_identifier();
   ident_t qual = ident_prefix(lib_name(lib_work()), name, '.');
   tree_set_ident(unit, qual);
   tree_set_loc(unit, CURRENT_LOC);

   push_scope(nametab);

   tree_t entity = NULL, arch = NULL;
   ident_t spec = NULL;
   if (optional(tLPAREN)) {
      entity = p_vunit_binding(unit, &spec, &arch);
      consume(tRPAREN);
   }

   consume(tLBRACE);

   if (spec == NULL) {
      // The names in an unbound verification unit cannot be resolved
      // until it is bound to a design unit so only its source text is
      // kept
      int depth = 1;
      while (depth > 0 && peek() != tEOF) {
         switch (peek()) {
         case tLBRACE: depth++; break;
         case tRBRACE: depth--; break;
         default: break;
         }
         if (depth > 0)
            drop_token(&state);
      }

      consume(tRBRACE);
      pop_scope(nametab);

      ident_t text = vunit_source_text(&start_loc, &state.last_loc);
      if (text != NULL)
         tree_set_text(unit, text);

      tree_set_loc(unit, CURRENT_LOC);
      return;
   }

   tree_set_ident2(unit, spec);

   if (entity != NULL && arch != NULL) {
      tree_t ent = tree_primary(arch);
      tree_set_primary(unit, arch);

      insert_names_from_context(nametab, ent);
      insert_names_from_context(nametab, arch);
   }

   scope_set_prefix(nametab, qual);

   push_scope(nametab);
   scope_set_container(nametab, unit);
   scope_set_label_prefix(nametab, ident_prefix(ident_new("_"), name, 0));

   if (entity != NULL && arch != NULL) {
      tree_t ent = tree_primary(arch);
      insert_generics(nametab, ent);
      insert_ports(nametab, ent);
      insert_decls(nametab, ent);
      insert_decls(nametab, arch);
   }

   tree_list_t inherited = AINIT;
   ident_array_t labels = AINIT;

   vunit_frame_t frame = {
      .parent    = NULL,
      .unit      = unit,
      .name      = qual,
      .kind      = tree_subkind(unit),
      .inherited = &inherited,
      .labels    = &labels,
   };

   vunit_frame_t *saved_frame = vunit_frame;
   vunit_frame = &frame;

   while (not_at_token(tRBRACE))
      p_vunit_item(unit);

   vunit_frame = saved_frame;

   ACLEAR(inherited);
   ACLEAR(labels);

   consume(tRBRACE);

   ident_t text = vunit_source_text(&start_loc, &state.last_loc);
   if (text != NULL)
      tree_set_text(unit, text);

   tree_set_loc(unit, CURRENT_LOC);

   sem_check(unit, nametab);

   pop_scope(nametab);
   pop_scope(nametab);
}

static tree_t p_bind_vunit(tree_t vu, tree_t arch, ident_t name)
{
   // Analyse the items of an unbound verification unit in the scope of
   // the architecture it is bound to by a verification unit binding
   // indication (IEEE 1076-2008 section 7.3.4)

   tree_t entity = tree_primary(arch);

   tree_t unit = tree_new(T_VUNIT);
   tree_set_ident(unit, name);
   tree_set_subkind(unit, tree_subkind(vu));
   tree_set_loc(unit, tree_loc(vu));
   tree_set_primary(unit, arch);

   // The design unit containing the binding indication is not part of
   // the scope of the verification unit
   nametab_t *saved_nametab = nametab;
   nametab = nametab_new();

   push_scope(nametab);
   insert_vunit_context(vu);
   insert_names_from_context(nametab, entity);
   insert_names_from_context(nametab, arch);
   scope_set_prefix(nametab, name);

   push_scope(nametab);
   scope_set_container(nametab, unit);
   scope_set_label_prefix(nametab, ident_prefix(ident_new("_"),
                                                ident_rfrom(name, '.'), 0));

   insert_generics(nametab, entity);
   insert_ports(nametab, entity);
   insert_decls(nametab, entity);
   insert_decls(nametab, arch);

   tree_list_t inherited = AINIT;
   ident_array_t labels = AINIT;

   vunit_frame_t frame = {
      .unit      = unit,
      .name      = tree_ident(vu),
      .kind      = tree_subkind(vu),
      .inherited = &inherited,
      .labels    = &labels,
   };

   vunit_frame_t *saved_frame = vunit_frame;
   vunit_frame = &frame;

   p_vunit_replay(vu, tree_loc(vu));

   vunit_frame = saved_frame;

   ACLEAR(inherited);
   ACLEAR(labels);

   pop_scope(nametab);
   pop_scope(nametab);

   nametab_finish(nametab);
   nametab = saved_nametab;

   return unit;
}

static void bind_vunits(tree_t bcfg, const tree_list_t *list)
{
   if (list->count == 0 || bcfg == NULL || !tree_has_ref(bcfg))
      return;

   tree_t arch = tree_ref(bcfg);
   if (tree_kind(arch) != T_ARCH)
      return;

   for (int i = 0; i < list->count; i++) {
      tree_t vu = list->items[i];
      ident_t simple = ident_rfrom(tree_ident(vu), '.');
      ident_t name = ident_prefix(config_name, simple, '.');

      // Use a distinct name each time a verification unit is bound in
      // the same configuration so that its declarations do not collide
      for (int n = 2; ; n++) {
         bool clash = false;
         for (int j = 0; j < config_vunits.count && !clash; j++)
            clash = config_vunits.items[j] == name;

         if (!clash)
            break;

         name = ident_sprintf("%s.%s.%d", istr(config_name), istr(simple), n);
      }

      APUSH(config_vunits, name);

      tree_add_decl(bcfg, p_bind_vunit(vu, arch, name));
   }
}
static void p_library_unit(tree_t unit)
{
   // primary_unit | secondary_unit

   BEGIN("library unit");

   switch (peek()) {
   case tENTITY:
   case tCONFIGURATION:
   case tCONTEXT:
      p_primary_unit(unit);
      break;

   case tARCHITECTURE:
      p_secondary_unit(unit);
      break;

   case tPACKAGE:
      if (peek_nth(2) == tBODY)
         p_secondary_unit(unit);
      else
         p_primary_unit(unit);
      break;

   case tVUNIT:
   case tVPROP:
   case tVMODE:
      p_verification_unit(unit);
      break;

   default:
      expect(tENTITY, tCONFIGURATION, tARCHITECTURE, tPACKAGE,
             STD(08, tCONTEXT));
   }

   if (bootstrapping && unit != find_std(nametab))
      parse_error(tree_loc(unit), "--bootstrap must only be used with "
                  "STANDARD package");
}

static bool mute_names = false;

static tree_t p_design_unit(void)
{
   BEGIN("design unit");

   push_scope(nametab);

   if (mute_names)
      suppress_errors(nametab);

   tree_t unit = tree_new(T_DESIGN_UNIT);
   scope_set_container(nametab, unit);

   ident_t std_i = well_known(W_STD);

   tree_t std = tree_new(T_LIBRARY);
   tree_set_ident(std, std_i);
   tree_set_ident2(std, std_i);
   tree_add_context(unit, std);
   insert_name(nametab, std, std_i);

   ident_t work_name = lib_name(lib_work());
   tree_t work = tree_new(T_LIBRARY);
   tree_set_ident(work, work_name);
   tree_set_ident2(work, work_name);
   tree_add_context(unit, work);
   insert_name(nametab, work, well_known(W_WORK));
   insert_name(nametab, work, NULL);

   // The std.standard package is implicit unless we are bootstrapping
   if (!bootstrapping) {
      lib_t lstd = lib_require(std_i);
      ident_t standard_i = well_known(W_STD_STANDARD);
      tree_t std_pkg = lib_get(lstd, standard_i);
      if (std_pkg == NULL)
         fatal("cannot find %pI package", standard_i);

      tree_t u = tree_new(T_USE);
      tree_set_ident(u, standard_i);
      tree_set_ident2(u, well_known(W_ALL));
      tree_set_ref(u, std_pkg);

      tree_add_context(unit, u);
      insert_names_from_use(nametab, u);
   }

   p_context_clause(unit);
   p_library_unit(unit);

   ACLEAR(config_vunits);

   pop_scope(nametab);

   return unit;
}

static void flush_pragmas(tree_t unit)
{
   // Make sure pragmas always appear in off/on pairs
   tree_t coverage_off = NULL, synthesis_off = NULL, translate_off = NULL;

   for (int i = 0; i < pragmas.count; i++) {
      tree_t p = pragmas.items[i];
      tree_add_pragma(unit, p);

      switch (tree_subkind(p)) {
      case PRAGMA_SYNTHESIS_ON: synthesis_off = NULL; break;
      case PRAGMA_SYNTHESIS_OFF: synthesis_off = p; break;
      case PRAGMA_COVERAGE_ON: coverage_off = NULL; break;
      case PRAGMA_COVERAGE_OFF: coverage_off = p; break;
      case PRAGMA_TRANSLATE_ON: translate_off = NULL; break;
      case PRAGMA_TRANSLATE_OFF: translate_off = p; break;
      }
   }

   if (coverage_off != NULL)
      warn_at(tree_loc(coverage_off), "no matching $bold$coverage on$$ "
              "directive seen before end of design unit");

   if (synthesis_off != NULL)
      warn_at(tree_loc(synthesis_off), "no matching $bold$synthesis "
              "translate_on$$ directive seen before end of design unit");

   if (translate_off != NULL)
      warn_at(tree_loc(translate_off), "no matching $bold$pragma "
              "translate_on$$ directive seen before end of design unit");

   ACLEAR(pragmas);
}

tree_t parse(void)
{
   state.n_correct = RECOVER_THRESH;

   scan_as_vhdl();

   if (peek() == tEOF)
      return NULL;

   bool after_skip = false;
   for (;;) {
      make_new_arena();
      nametab = nametab_new();

      // The context of a unit that was skipped is not there for the next one
      mute_names = after_skip;
      tree_t unit = p_design_unit();
      mute_names = false;

      nametab_finish(nametab);
      nametab = NULL;

      flush_pragmas(unit);

      if (tree_kind(unit) != T_DESIGN_UNIT)
         return unit;
      else if (!parse_recovery() || peek() == tEOF)
         return NULL;

      // Nothing of this unit can be used: skip to the next one
      discard_global_arena_if_last();

      loc_t first = LOC_INVALID, last = LOC_INVALID;
      for (;;) {
         const token_t next = peek();
         if (next == tEOF || next == tLIBRARY || next == tCONTEXT
             || next == tENTITY || next == tARCHITECTURE
             || next == tPACKAGE || next == tCONFIGURATION)
            break;

         if (first.first_line == LINE_INVALID)
            first = state.tokenq[state.tokenq_tail].loc;
         last = state.tokenq[state.tokenq_tail].loc;
         drop_token(&state);
         state.stall = 0;
      }

      lint_note_damage(&first, &last);
      state.mute = false;
      state.end_missing = 0;
      after_skip = true;

      if (peek() == tEOF)
         return NULL;
   }
}

void reset_vhdl_parser(void)
{
   bootstrapping = opt_get_int(OPT_BOOTSTRAP);

   state.n_correct = RECOVER_THRESH;
   state.tokenq_head = state.tokenq_tail = 0;
   state.lex_fn = wrapped_yylex;
   state.error_fn = vhdl_parse_error_cb;
   state.rank_fn = vhdl_token_rank;
   state.rank_at_fn = vhdl_rank_at;
   state.stray_fn = vhdl_token_stray;
   state.group_fn = vhdl_token_group;
   state.end_clause = true;
   state.end_missing = 0;
   syntax_errors_seen = 0;
   state.stall = 0;
   state.mute = false;
}
