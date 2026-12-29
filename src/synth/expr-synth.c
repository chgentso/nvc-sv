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

#include "synth/expr-synth.h"

#include "common.h"
#include "ident.h"
#include "tree.h"
#include "type.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-number.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

struct _synth_ctx {
   rtlil_mod_t *mod;
   char        *scope;
   synth_psl_fcall_fn_t psl_fcall;
   void                 *psl_user;
   synth_vlog_fcall_fn_t vlog_fcall;
   void                 *vlog_user;
   int                   vlog_clock;

   vlog_node_t          *genvar_decls;
   int64_t              *genvar_vals;
   int                   ngenvars, cap_genvars;

   vlog_node_t          *lvar_decls;
   rtlil_sig_t          *lvar_sigs;
   int                   nlvars, cap_lvars;
};

synth_ctx_t *synth_ctx_new(rtlil_mod_t *m, const char *scope)
{
   synth_ctx_t *ctx = xcalloc(sizeof(synth_ctx_t));
   ctx->mod = m;
   ctx->scope = scope != NULL ? xstrdup(scope) : NULL;
   return ctx;
}

void synth_ctx_free(synth_ctx_t *ctx)
{
   if (ctx == NULL)
      return;
   free(ctx->scope);
   free(ctx->genvar_decls);
   free(ctx->genvar_vals);
   free(ctx->lvar_decls);
   free(ctx->lvar_sigs);
   free(ctx);
}

rtlil_mod_t *synth_ctx_module(synth_ctx_t *ctx)
{
   return ctx->mod;
}

void synth_ctx_set_psl_callback(synth_ctx_t *ctx, synth_psl_fcall_fn_t fn,
                                void *user)
{
   ctx->psl_fcall = fn;
   ctx->psl_user = user;
}

void synth_ctx_set_vlog_callback(synth_ctx_t *ctx, synth_vlog_fcall_fn_t fn,
                                 void *user)
{
   ctx->vlog_fcall = fn;
   ctx->vlog_user = user;
}

void *synth_ctx_user(synth_ctx_t *ctx)
{
   return ctx->psl_user;
}

void *synth_ctx_vlog_user(synth_ctx_t *ctx)
{
   return ctx->vlog_user;
}

void synth_ctx_set_vlog_clock(synth_ctx_t *ctx, int clk)
{
   ctx->vlog_clock = clk;
}

int synth_ctx_vlog_clock(synth_ctx_t *ctx)
{
   return ctx->vlog_clock;
}

void synth_ctx_clear_genvars(synth_ctx_t *ctx)
{
   ctx->ngenvars = 0;
}

void synth_ctx_add_genvar(synth_ctx_t *ctx, vlog_node_t decl, int64_t value)
{
   for (int i = 0; i < ctx->ngenvars; i++) {
      if (ctx->genvar_decls[i] == decl) {
         ctx->genvar_vals[i] = value;
         return;
      }
   }
   if (ctx->ngenvars == ctx->cap_genvars) {
      int cap = ctx->cap_genvars ? ctx->cap_genvars * 2 : 4;
      ctx->genvar_decls = xrealloc_array(ctx->genvar_decls, cap,
                                         sizeof(vlog_node_t));
      ctx->genvar_vals = xrealloc_array(ctx->genvar_vals, cap, sizeof(int64_t));
      ctx->cap_genvars = cap;
   }
   ctx->genvar_decls[ctx->ngenvars] = decl;
   ctx->genvar_vals[ctx->ngenvars] = value;
   ctx->ngenvars++;
}

bool synth_ctx_lookup_genvar(synth_ctx_t *ctx, vlog_node_t decl,
                             int64_t *value)
{
   for (int i = 0; i < ctx->ngenvars; i++) {
      if (ctx->genvar_decls[i] == decl) {
         *value = ctx->genvar_vals[i];
         return true;
      }
   }
   return false;
}

void synth_ctx_clear_lvars(synth_ctx_t *ctx)
{
   ctx->nlvars = 0;
}

void synth_ctx_set_lvar(synth_ctx_t *ctx, vlog_node_t decl, rtlil_sig_t sig)
{
   for (int i = 0; i < ctx->nlvars; i++) {
      if (ctx->lvar_decls[i] == decl) {
         ctx->lvar_sigs[i] = sig;
         return;
      }
   }
   if (ctx->nlvars == ctx->cap_lvars) {
      int cap = ctx->cap_lvars ? ctx->cap_lvars * 2 : 4;
      ctx->lvar_decls = xrealloc_array(ctx->lvar_decls, cap,
                                       sizeof(vlog_node_t));
      ctx->lvar_sigs = xrealloc_array(ctx->lvar_sigs, cap,
                                      sizeof(rtlil_sig_t));
      ctx->cap_lvars = cap;
   }
   ctx->lvar_decls[ctx->nlvars] = decl;
   ctx->lvar_sigs[ctx->nlvars] = sig;
   ctx->nlvars++;
}

bool synth_ctx_lookup_lvar(synth_ctx_t *ctx, vlog_node_t decl,
                           rtlil_sig_t *sig)
{
   for (int i = 0; i < ctx->nlvars; i++) {
      if (ctx->lvar_decls[i] == decl) {
         *sig = ctx->lvar_sigs[i];
         return true;
      }
   }
   return false;
}

void synth_ctx_set_scope(synth_ctx_t *ctx, const char *scope)
{
   free(ctx->scope);
   ctx->scope = scope != NULL ? xstrdup(scope) : NULL;
}

static const char *simple_name(const char *name)
{
   const char *dot = strrchr(name, '.');
   return dot != NULL ? dot + 1 : name;
}

static char *qualify_name(synth_ctx_t *ctx, const char *name)
{
   const char *base = simple_name(name);
   const char *sep = ctx->scope != NULL ? "." : "";
   const char *prefix = ctx->scope != NULL ? ctx->scope : "";

   size_t len = strlen(prefix) + strlen(sep) + strlen(base) + 1;
   char *result = xmalloc(len);
   snprintf(result, len, "%s%s%s", prefix, sep, base);

   for (char *p = result; *p != '\0'; p++) {
      if (!isalnum((unsigned char)*p) && *p != '_' && *p != '.'
          && *p != '$')
         *p = '_';
   }
   return result;
}

rtlil_wire_t *synth_ctx_wire(synth_ctx_t *ctx, const char *name)
{
   char *qname = qualify_name(ctx, name);
   rtlil_wire_t *w = rtlil_find_wire(ctx->mod, qname);
   free(qname);
   return w;
}

static bool sv_is_reserved_keyword(const char *s)
{
   // Sorted IEEE 1800 reserved keywords from src/lexer.l
   static const char *const kw[] = {
      "accept_on", "always", "always_comb", "always_ff", "always_latch", "and",
      "assert", "assign", "assume", "automatic", "before", "begin", "bit",
      "break", "buf", "bufif0", "bufif1", "byte", "case", "casex", "casez",
      "cell", "chandle", "class", "clocking", "cmos", "config", "const",
      "constraint", "continue", "cover", "deassign", "default", "defparam",
      "design", "disable", "dist", "do", "edge", "else", "end", "endcase",
      "endclass", "endclocking", "endconfig", "endfunction", "endgenerate",
      "endinterface", "endmodule", "endpackage", "endprimitive", "endprogram",
      "endproperty", "endsequence", "endspecify", "endtable", "endtask", "enum",
      "event", "eventually", "expect", "export", "extends", "extern", "final",
      "first_match", "for", "force", "foreach", "forever", "fork", "function",
      "generate", "genvar", "highz0", "highz1", "if", "iff", "ifnone",
      "implements", "implies", "import", "incdir", "include", "initial",
      "inout", "input", "inside", "instance", "int", "integer", "interconnect",
      "interface", "intersect", "join", "join_any", "join_none", "large",
      "liblist", "library", "local", "localparam", "logic", "longint",
      "macromodule", "matches", "medium", "modport", "module", "nand",
      "negedge", "nettype", "new", "nexttime", "nmos", "nor", "noshowcancelled",
      "not", "notif0", "notif1", "null", "or", "output", "package", "packed",
      "parameter", "pmos", "posedge", "primitive", "priority", "program",
      "property", "protected", "pull0", "pull1", "pulldown", "pullup",
      "pulsestyle_ondetect", "pulsestyle_onevent", "pure", "rand", "randc",
      "randcase", "randsequence", "rcmos", "real", "realtime", "ref", "reg",
      "reject_on", "release", "repeat", "restrict", "return", "rnmos", "rpmos",
      "rtran", "rtranif0", "rtranif1", "s_always", "s_eventually", "s_nexttime",
      "s_until", "s_until_with", "scalared", "sequence", "shortint",
      "shortreal", "showcancelled", "signed", "small", "soft", "solve",
      "specify", "specparam", "static", "string", "strong", "strong0",
      "strong1", "struct", "super", "supply0", "supply1", "sync_accept_on",
      "sync_reject_on", "table", "tagged", "task", "this", "throughout",
      "time", "timeprecision", "timeunit", "tran", "tranif0", "tranif1", "tri",
      "tri0", "tri1", "triand", "trior", "trireg", "type", "typedef", "union",
      "unique", "unique0", "unsigned", "until", "until_with", "untyped", "use",
      "uwire", "var", "vectored", "virtual", "void", "wait", "wand", "weak",
      "weak0", "weak1", "while", "wire", "with", "within", "wor", "xnor",
      "xor",
   };
   size_t lo = 0, hi = ARRAY_LEN(kw);
   while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      int cmp = strcmp(s, kw[mid]);
      if (cmp == 0)
         return true;
      if (cmp < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return false;
}

static bool sv_is_simple_ident(const char *s)
{
   if (s == NULL || s[0] == '\0')
      return false;
   if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
      return false;
   for (const char *p = s + 1; *p != '\0'; p++) {
      if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '$'))
         return false;
   }
   return !sv_is_reserved_keyword(s);
}

static void sv_ident_fmt_tb(text_buf_t *tb, const char *name)
{
   if (sv_is_simple_ident(name))
      tb_cat(tb, name);
   else {
      tb_append(tb, '\\');
      tb_cat(tb, name);
      tb_append(tb, ' ');
   }
}

char *synth_sv_ident_fmt(const char *name)
{
   if (sv_is_simple_ident(name))
      return xstrdup(name);
   return xasprintf("\\%s ", name);
}

static bool is_reserved_formal_name(const char *name)
{
   static const char *const digit_pfx[] = {
      "formal_fail_", "formal_cover_", "formal_live_",
      "formal_fair_", "lv_pool_overflow_",
   };
   for (size_t i = 0; i < ARRAY_LEN(digit_pfx); i++) {
      size_t len = strlen(digit_pfx[i]);
      if (strncmp(name, digit_pfx[i], len) == 0 && name[len] != '\0') {
         bool all_digits = true;
         for (const char *p = name + len; *p != '\0'; p++) {
            if (!isdigit((unsigned char)*p)) {
               all_digits = false;
               break;
            }
         }
         if (all_digits)
            return true;
      }
   }
   static const char *const raw_pfx[] = {
      "tnfa_", "buchi_", "m4_", "sva_",
   };
   for (size_t i = 0; i < ARRAY_LEN(raw_pfx); i++) {
      if (strncmp(name, raw_pfx[i], strlen(raw_pfx[i])) == 0)
         return true;
   }
   return false;
}

rtlil_sig_t synth_ctx_input_sv(synth_ctx_t *ctx, const char *name,
                               const char *bind_expr, int width)
{
   assert(width > 0);
   char *owned_bind = bind_expr == NULL ? synth_sv_ident_fmt(name) : NULL;
   const char *bexpr = bind_expr != NULL ? bind_expr : owned_bind;

   // Reuse an existing input wire with the exact same SV bind expression.
   const int nw = rtlil_wire_count(ctx->mod);
   for (int i = 0; i < nw; i++) {
      rtlil_wire_t *ew = rtlil_wire_at(ctx->mod, i);
      if (rtlil_wire_dir(ew) != RTLIL_PORT_INPUT)
         continue;
      const char *eb = rtlil_wire_bind_expr(ew);
      if (eb != NULL && strcmp(eb, bexpr) == 0) {
         if (rtlil_wire_width(ew) != width)
            fatal("formal synthesis: conflicting widths for signal '%s' "
                  "(%d vs %d)", bexpr, rtlil_wire_width(ew), width);
         free(owned_bind);
         return rtlil_sig_from_wire(ctx->mod, ew);
      }
   }

   char *base = ctx->scope != NULL
      ? xasprintf("%s.%s", ctx->scope, name)
      : xstrdup(name);
   char *wname = base;
   if (is_reserved_formal_name(base))
      wname = xasprintf("in$%s", base);
   if (rtlil_find_wire(ctx->mod, wname) != NULL) {
      char *prefix = xasprintf("hier$%s", base);
      if (wname != base)
         free(wname);
      wname = prefix;
      unsigned k = 2;
      while (rtlil_find_wire(ctx->mod, wname) != NULL) {
         char *next = xasprintf("hier$%s#%u", base, k++);
         free(wname);
         wname = next;
      }
   }

   rtlil_wire_t *w = rtlil_add_wire(ctx->mod, wname, width, RTLIL_PORT_INPUT);
   rtlil_wire_set_bind_expr(w, bexpr);
   if (wname != base)
      free(wname);
   free(base);
   free(owned_bind);
   return rtlil_sig_from_wire(ctx->mod, w);
}

rtlil_sig_t synth_ctx_input(synth_ctx_t *ctx, const char *name, int width)
{
   assert(width > 0);
   char *qname = qualify_name(ctx, name);
   rtlil_wire_t *w = rtlil_find_wire(ctx->mod, qname);
   if (w == NULL)
      w = rtlil_add_wire(ctx->mod, qname, width, RTLIL_PORT_INPUT);
   free(qname);

   if (rtlil_wire_width(w) != width)
      fatal("formal synthesis: conflicting widths for signal '%s' (%d vs %d)",
            rtlil_wire_name(w), rtlil_wire_width(w), width);

   return rtlil_sig_from_wire(ctx->mod, w);
}

static rtlil_bit_t bit_const(rtlil_const_t c)
{
   rtlil_bit_t b;
   b.is_const = true;
   b.wire = NULL;
   b.bit = 0;
   b.cval = c;
   return b;
}

static rtlil_sig_t sig_from_value(rtlil_mod_t *m, int width, uint64_t value)
{
   return rtlil_sig_const(m, width, value);
}

static rtlil_sig_t sig_extend(rtlil_mod_t *m, rtlil_sig_t s, int width,
                              bool sign)
{
   if (s.width == width)
      return s;
   return rtlil_sig_resize(m, s, width, sign);
}

// SystemVerilog expression synthesis

static rtlil_sig_t sv_synth(rtlil_mod_t *m, vlog_node_t v, synth_ctx_t *ctx,
                            int ctxw, int ctx_signed);

static rtlil_sig_t sv_number(rtlil_mod_t *m, vlog_node_t v, int rw,
                             int ctx_signed)
{
   number_t n = vlog_number(v);
   int w = (int)number_width(n);
   if (w == 0)
      fatal_at(vlog_loc(v), "sorry, zero-width number is not synthesizable "
               "for formal");

   rtlil_sig_t s = sig_from_value(m, w, 0);
   for (int i = 0; i < w; i++) {
      switch (number_bit(n, i)) {
      case LOGIC_0: s.bits[i] = bit_const(RTLIL_CONST_0); break;
      case LOGIC_1: s.bits[i] = bit_const(RTLIL_CONST_1); break;
      case LOGIC_X: s.bits[i] = bit_const(RTLIL_CONST_X); break;
      case LOGIC_Z: s.bits[i] = bit_const(RTLIL_CONST_Z); break;
      }
   }

   bool sign = ctx_signed >= 0 ? ctx_signed : number_signed(n);
   return sig_extend(m, s, rw, sign);
}

static bool synth_const_bound(vlog_node_t v, int64_t *value)
{
   if (v == NULL)
      return false;
   if (vlog_get_const(v, value))
      return true;
   switch (vlog_kind(v)) {
   case V_UNARY:
      {
         int64_t a;
         if (!synth_const_bound(vlog_value(v), &a))
            return false;
         switch (vlog_subkind(v)) {
         case V_UNARY_NEG:
            if (a == INT64_MIN)
               return false;
            *value = -a;
            return true;
         case V_UNARY_IDENTITY:
            *value = a;
            return true;
         default:
            return false;
         }
      }
   case V_BINARY:
      {
         int64_t l, r, res;
         if (!synth_const_bound(vlog_left(v), &l)
             || !synth_const_bound(vlog_right(v), &r))
            return false;
         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:
            if (__builtin_add_overflow(l, r, &res))
               return false;
            *value = res;
            return true;
         case V_BINARY_MINUS:
            if (__builtin_sub_overflow(l, r, &res))
               return false;
            *value = res;
            return true;
         case V_BINARY_TIMES:
            if (__builtin_mul_overflow(l, r, &res))
               return false;
            *value = res;
            return true;
         case V_BINARY_DIVIDE:
            if (r == 0 || (l == INT64_MIN && r == -1))
               return false;
            *value = l / r;
            return true;
         case V_BINARY_MOD:
            if (r == 0 || (l == INT64_MIN && r == -1))
               return false;
            *value = l % r;
            return true;
         default:
            return false;
         }
      }
   default:
      return false;
   }
}

bool synth_vlog_bounds(vlog_node_t dim, int64_t *left, int64_t *right)
{
   if (dim == NULL)
      return false;
   if (vlog_bounds(dim, left, right))
      return true;
   if (vlog_kind(dim) == V_DIMENSION && vlog_subkind(dim) == V_DIM_UNSIZED)
      return false;
   return synth_const_bound(vlog_left(dim), left)
      && synth_const_bound(vlog_right(dim), right);
}

static uint64_t synth_dim_size(vlog_node_t dim)
{
   int64_t left, right;
   if (!synth_vlog_bounds(dim, &left, &right))
      return 0;
   const uint64_t span = left < right
      ? (uint64_t)right - (uint64_t)left
      : (uint64_t)left - (uint64_t)right;
   return span == UINT64_MAX ? UINT64_MAX : span + 1;
}

unsigned synth_vlog_width(vlog_node_t v)
{
   if (v == NULL)
      return 0;
   unsigned w = vlog_kind(v) == V_DATA_TYPE ? vlog_size(v) : vlog_width(v);
   if (w > 0)
      return w;

   switch (vlog_kind(v)) {
   case V_REF:
   case V_HIER_REF:
      return vlog_has_ref(v) ? synth_vlog_width(vlog_ref(v)) : 0;
   case V_PORT_DECL:
   case V_VAR_DECL:
   case V_NET_DECL:
   case V_TF_PORT_DECL:
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_LOCAL_DECL:
      return vlog_has_type(v) ? synth_vlog_width(vlog_type(v)) : 0;
   case V_DATA_TYPE:
      {
         uint64_t size = 1;
         const int nr = vlog_ranges(v);
         for (int i = 0; i < nr; i++) {
            uint64_t ds = synth_dim_size(vlog_range(v, i));
            if (ds == 0)
               return 0;
            if (size > UINT32_MAX / ds)
               return UINT32_MAX;
            size *= ds;
         }
         if (vlog_has_type(v) && !vlog_is_dynamic_type(v)) {
            uint64_t ts = synth_vlog_width(vlog_type(v));
            if (ts == 0)
               return 0;
            if (size > UINT32_MAX / ts)
               return UINT32_MAX;
            size *= ts;
         }
         return (unsigned)size;
      }
   case V_BIT_SELECT:
      {
         vlog_node_t base = vlog_value(v);
         unsigned bw = synth_vlog_width(base);
         const int np = vlog_params(v);
         for (int i = 0; i < np && bw > 0; i++) {
            vlog_node_t dim = vlog_get_dim(base, i);
            if (dim == NULL)
               bw = 1;
            else if (vlog_subkind(dim) == V_DIM_PACKED) {
               uint64_t ds = synth_dim_size(dim);
               if (ds == 0)
                  return 0;
               bw = (unsigned)(bw / ds);
            }
         }
         return bw;
      }
   case V_CONCAT:
      {
         uint64_t total = 0;
         const int np = vlog_params(v);
         for (int i = 0; i < np; i++) {
            unsigned pw = synth_vlog_width(vlog_param(v, i));
            if (pw == 0)
               return 0;
            total += pw;
         }
         if (vlog_has_value(v)) {
            int64_t rep;
            if (!synth_const_bound(vlog_value(v), &rep) || rep <= 0)
               return 0;
            if (total > UINT32_MAX / (uint64_t)rep)
               return UINT32_MAX;
            total *= (uint64_t)rep;
         }
         return total > UINT32_MAX ? UINT32_MAX : (unsigned)total;
      }
   case V_BINARY:
      switch (vlog_subkind(v)) {
      case V_BINARY_LT:
      case V_BINARY_LEQ:
      case V_BINARY_GT:
      case V_BINARY_GEQ:
      case V_BINARY_LOG_EQ:
      case V_BINARY_LOG_NEQ:
      case V_BINARY_CASE_EQ:
      case V_BINARY_CASE_NEQ:
      case V_BINARY_WILD_EQ:
      case V_BINARY_WILD_NEQ:
      case V_BINARY_LOG_AND:
      case V_BINARY_LOG_OR:
         return 1;
      case V_BINARY_SHIFT_LL:
      case V_BINARY_SHIFT_RL:
      case V_BINARY_SHIFT_LA:
      case V_BINARY_SHIFT_RA:
         return synth_vlog_width(vlog_left(v));
      default:
         {
            unsigned lw = synth_vlog_width(vlog_left(v));
            unsigned rw = synth_vlog_width(vlog_right(v));
            return lw > rw ? lw : rw;
         }
      }
   case V_UNARY:
      switch (vlog_subkind(v)) {
      case V_UNARY_NOT:
      case V_UNARY_AND:
      case V_UNARY_NAND:
      case V_UNARY_OR:
      case V_UNARY_NOR:
      case V_UNARY_XOR:
      case V_UNARY_XNOR:
         return 1;
      default:
         return synth_vlog_width(vlog_value(v));
      }
   case V_COND_EXPR:
      {
         unsigned lw = synth_vlog_width(vlog_left(v));
         unsigned rw = synth_vlog_width(vlog_right(v));
         return lw > rw ? lw : rw;
      }
   default:
      return 0;
   }
}

static rtlil_sig_t sv_ref(rtlil_mod_t *m, vlog_node_t v, synth_ctx_t *ctx,
                          int rw, int ctx_signed)
{
   if (!vlog_has_ref(v))
      fatal_at(vlog_loc(v), "sorry, unbound reference is not synthesizable "
               "for formal");

   vlog_node_t decl = vlog_ref(v);
   if (ctx != NULL) {
      rtlil_sig_t lv_sig;
      if (synth_ctx_lookup_lvar(ctx, decl, &lv_sig)) {
         bool sign = ctx_signed >= 0 ? (ctx_signed != 0) : vlog_is_signed(v);
         return sig_extend(m, lv_sig, rw, sign);
      }
   }
   if (ctx != NULL && ctx->vlog_fcall != NULL && vlog_has_ident(decl)
       && ident_starts_with(vlog_ident(decl), ident_new("$sampled."))) {
      rtlil_sig_t s = ctx->vlog_fcall(ctx, v, rw, ctx_signed);
      if (s.width != rw)
         s = sig_extend(m, s, rw, ctx_signed >= 0 ? (ctx_signed != 0)
                        : vlog_is_signed(v));
      return s;
   }
   if (vlog_kind(decl) == V_GENVAR_DECL) {
      int64_t gval;
      if (ctx == NULL || !synth_ctx_lookup_genvar(ctx, decl, &gval))
         fatal_at(vlog_loc(v), "sorry, unbound genvar '%s' is not "
                  "synthesizable for formal", istr(vlog_ident(decl)));
      unsigned natural = synth_vlog_width(v);
      if (natural == 0 || natural > 64)
         fatal_at(vlog_loc(v), "sorry, genvar '%s' has unsupported width",
                  istr(vlog_ident(decl)));
      rtlil_sig_t s = sig_from_value(m, natural, (uint64_t)gval);
      bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
      return sig_extend(m, s, rw, sign);
   }

   switch (vlog_kind(decl)) {
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_ENUM_NAME:
      if (vlog_has_value(decl)) {
         rtlil_sig_t s = sv_synth(m, vlog_value(decl), ctx, 0, -1);
         unsigned natural = synth_vlog_width(v);
         if (natural > 0)
            s = sig_extend(m, s, natural, vlog_is_signed(decl));
         bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
         return sig_extend(m, s, rw, sign);
      }
      break;
   default:
      break;
   }

   int width = (int)synth_vlog_width(v);
   if (width <= 0)
      fatal_at(vlog_loc(v), "sorry, reference '%s' has undefined width and "
               "is not synthesizable for formal", istr(vlog_ident(decl)));

   rtlil_sig_t s = synth_ctx_input_sv(ctx, istr(vlog_ident(decl)), NULL, width);
   bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
   return sig_extend(m, s, rw, sign);
}

static void sv_hier_path(vlog_node_t v, text_buf_t *raw_tb, text_buf_t *bind_tb)
{
   switch (vlog_kind(v)) {
   case V_REF:
   case V_MOD_REF:
      {
         const char *s = istr(vlog_ident(v));
         tb_cat(raw_tb, s);
         sv_ident_fmt_tb(bind_tb, s);
      }
      return;
   case V_HIER_REF:
      {
         sv_hier_path(vlog_value(v), raw_tb, bind_tb);
         const char *s = istr(vlog_ident(v));
         tb_append(raw_tb, '.');
         tb_cat(raw_tb, s);
         tb_append(bind_tb, '.');
         sv_ident_fmt_tb(bind_tb, s);
      }
      return;
   case V_BIT_SELECT:
      {
         if (vlog_params(v) == 1) {
            int64_t idx;
            if (vlog_get_const(vlog_param(v, 0), &idx)) {
               sv_hier_path(vlog_value(v), raw_tb, bind_tb);
               tb_printf(raw_tb, "[%"PRIi64"]", idx);
               tb_printf(bind_tb, "[%"PRIi64"]", idx);
               return;
            }
         }
         fatal_at(vlog_loc(v), "sorry, dynamic hierarchical reference prefix "
                  "is not synthesizable for formal");
      }
   default:
      fatal_at(vlog_loc(v), "sorry, hierarchical reference prefix kind %s is "
               "not synthesizable for formal", vlog_kind_str(vlog_kind(v)));
   }
}

rtlil_sig_t synth_vlog_hier_input(synth_ctx_t *ctx, vlog_node_t v, int width)
{
   assert(width > 0);
   LOCAL_TEXT_BUF raw_tb = tb_new();
   LOCAL_TEXT_BUF bind_tb = tb_new();
   sv_hier_path(v, raw_tb, bind_tb);
   return synth_ctx_input_sv(ctx, tb_get(raw_tb), tb_get(bind_tb), width);
}

static rtlil_sig_t sv_hier_ref(rtlil_mod_t *m, vlog_node_t v,
                               synth_ctx_t *ctx, int rw, int ctx_signed)
{
   if (!vlog_has_ref(v))
      fatal_at(vlog_loc(v), "sorry, unbound hierarchical reference is not "
               "synthesizable for formal");

   vlog_node_t decl = vlog_ref(v);
   switch (vlog_kind(decl)) {
   case V_PARAM_DECL:
   case V_LOCALPARAM:
   case V_ENUM_NAME:
      if (vlog_has_value(decl)) {
         rtlil_sig_t s = sv_synth(m, vlog_value(decl), ctx, 0, -1);
         unsigned natural = synth_vlog_width(v);
         if (natural > 0)
            s = sig_extend(m, s, natural, vlog_is_signed(decl));
         bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
         return sig_extend(m, s, rw, sign);
      }
      break;
   default:
      break;
   }

   int width = (int)synth_vlog_width(v);
   if (width <= 0)
      fatal_at(vlog_loc(v), "sorry, hierarchical reference '%s' has undefined "
               "width and is not synthesizable for formal",
               istr(vlog_ident(decl)));

   rtlil_sig_t s = synth_vlog_hier_input(ctx, v, width);
   bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
   return sig_extend(m, s, rw, sign);
}

static rtlil_sig_t sv_member_ref(rtlil_mod_t *m, vlog_node_t v,
                                 synth_ctx_t *ctx, int rw, int ctx_signed)
{
   vlog_node_t base = vlog_value(v);
   vlog_node_t decl = vlog_member_decl(v);
   vlog_node_t btype = vlog_get_type(base);
   if (btype != NULL && vlog_kind(btype) == V_DATA_TYPE
       && vlog_has_type(btype))
      btype = vlog_type(btype);
   if (btype != NULL && vlog_kind(btype) == V_TYPE_DECL)
      btype = vlog_type(btype);

   if (btype == NULL || (vlog_kind(btype) != V_STRUCT_DECL
                         && vlog_kind(btype) != V_UNION_DECL)
       || !(vlog_flags(btype) & VLOG_F_PACKED))
      fatal_at(vlog_loc(v), "sorry, expression kind %s is not synthesizable "
               "for formal", vlog_kind_str(vlog_kind(v)));

   unsigned natural = vlog_width(v);
   unsigned offset = vlog_packed_offset(btype, decl);
   rtlil_sig_t bs = sv_synth(m, base, ctx, 0, -1);
   if ((unsigned)bs.width != vlog_width(base))
      bs = sig_extend(m, bs, vlog_width(base), false);
   rtlil_sig_t s = rtlil_sig_slice(m, bs, offset, natural);
   bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
   return sig_extend(m, s, rw, sign);
}

static int64_t sv_const_int(vlog_node_t v, bool *ok)
{
   int64_t value;
   if (vlog_get_const(v, &value)) {
      *ok = true;
      return value;
   }
   *ok = false;
   return 0;
}

static rtlil_sig_t sv_const_index_sig(rtlil_mod_t *m, int64_t idx,
                                      int width)
{
   return sig_from_value(m, width, (uint64_t)idx);
}

static rtlil_sig_t sv_dynamic_select(rtlil_mod_t *m, rtlil_sig_t base,
                                     rtlil_sig_t offset, int width)
{
   // Yosys $shiftx returns the bits starting at the variable bit offset
   rtlil_sig_t y = rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, width,
                                                         RTLIL_PORT_NONE));
   rtlil_cell_t *c = rtlil_add_cell(m, "$shiftx", NULL);
   rtlil_cell_param_int(c, "A_SIGNED", 0);
   rtlil_cell_param_int(c, "A_WIDTH", base.width);
   rtlil_cell_param_int(c, "B_SIGNED", 0);
   rtlil_cell_param_int(c, "B_WIDTH", offset.width);
   rtlil_cell_param_int(c, "Y_WIDTH", width);
   rtlil_cell_connect(c, "A", base);
   rtlil_cell_connect(c, "B", offset);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

static rtlil_sig_t sv_bit_select(rtlil_mod_t *m, vlog_node_t v,
                                 synth_ctx_t *ctx, int rw, int ctx_signed)
{
   vlog_node_t base = vlog_value(v);
   unsigned natural = synth_vlog_width(v);
   int nparams = vlog_params(v);

   rtlil_sig_t cur = sv_synth(m, base, ctx, 0, -1);
   unsigned cur_width = synth_vlog_width(base);
   if ((unsigned)cur.width != cur_width)
      cur = sig_extend(m, cur, cur_width, vlog_is_signed(base));

   int nsel = nparams;
   for (int p = 0; p < nsel; p++) {
      vlog_node_t idx = vlog_param(v, p);
      vlog_node_t dim = vlog_get_dim(base, p);
      int64_t left, right;
      if (dim == NULL || !synth_vlog_bounds(dim, &left, &right)) {
         left = (int64_t)cur_width - 1;
         right = 0;
      }

      int64_t dimsize = left >= right ? left - right + 1 : right - left + 1;
      int elem_width = p == nsel - 1 ? (int)natural
         : (int)(cur_width / (uint64_t)dimsize);
      if (dimsize <= 0 || elem_width <= 0)
         fatal_at(vlog_loc(v), "sorry, zero-width select is not synthesizable "
                  "for formal");

      bool is_const;
      int64_t cval = sv_const_int(idx, &is_const);
      if (is_const) {
         int64_t off = (left >= right) ? cval - right : right - cval;
         if (off < 0 || (off + 1) * elem_width > (int64_t)cur_width)
            fatal_at(vlog_loc(v), "sorry, out-of-bounds constant select is "
                     "not synthesizable for formal");
         cur = rtlil_sig_slice(m, cur, (int)off * elem_width, elem_width);
      }
      else {
         // Compute element offset, then multiply by elem_width
         rtlil_sig_t iv = sv_synth(m, idx, ctx, 0, -1);
         iv = sig_extend(m, iv, 32, vlog_is_signed(idx));
         rtlil_sig_t off;
         if (left >= right)
            off = rtlil_sub(m, iv, sv_const_index_sig(m, right, 32));
         else
            off = rtlil_sub(m, sv_const_index_sig(m, right, 32), iv);
         if (elem_width != 1)
            off = rtlil_binop(m, "$mul", off,
                              sv_const_index_sig(m, elem_width, 32),
                              32, true, true);
         cur = sv_dynamic_select(m, cur, off, elem_width);
      }
      cur_width = elem_width;
   }

   bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
   return sig_extend(m, cur, rw, sign);
}

static rtlil_sig_t sv_part_select(rtlil_mod_t *m, vlog_node_t v,
                                  synth_ctx_t *ctx, int rw, int ctx_signed)
{
   vlog_node_t base = vlog_value(v);
   vlog_node_t dim = vlog_get_dim(base, 0);
   int64_t left_b, right_b;
   if (dim == NULL || !synth_vlog_bounds(dim, &left_b, &right_b)) {
      left_b = (int64_t)synth_vlog_width(base) - 1;
      right_b = 0;
   }

   int elem_width = 1;
   if (vlog_kind(v) == V_PART_SELECT) {
      // Width of each selected element for packed arrays
      unsigned base_w = synth_vlog_width(base);
      int64_t dimsize = left_b >= right_b ? left_b - right_b + 1
         : right_b - left_b + 1;
      if (dimsize > 0)
         elem_width = (int)(base_w / (uint64_t)dimsize);
   }

   rtlil_sig_t cur = sv_synth(m, base, ctx, 0, -1);
   unsigned base_w = synth_vlog_width(base);
   if ((unsigned)cur.width != base_w)
      cur = sig_extend(m, cur, base_w, vlog_is_signed(base));

   int width_elems = (int)vlog_size(v);
   if (width_elems <= 0)
      fatal_at(vlog_loc(v), "sorry, zero-width part select is not "
               "synthesizable for formal");

   vlog_node_t lnode = vlog_left(v);
   vlog_node_t rnode = vlog_right(v);
   unsigned sub = vlog_subkind(v);

   bool is_const = false;
   int64_t cval = 0;
   if (sub == V_RANGE_CONST) {
      bool ok1, ok2;
      int64_t a = sv_const_int(lnode, &ok1);
      int64_t b = sv_const_int(rnode, &ok2);
      if (ok1 && ok2) {
         int64_t offa = left_b >= right_b ? a - right_b : right_b - a;
         int64_t offb = left_b >= right_b ? b - right_b : right_b - b;
         int64_t lo = offa < offb ? offa : offb;
         int64_t hi = offa > offb ? offa : offb;
         int elems = (int)(hi - lo + 1);
         if (lo < 0 || (hi + 1) * elem_width > (int64_t)base_w)
            fatal_at(vlog_loc(v), "sorry, out-of-bounds constant part select "
                     "is not synthesizable for formal");
         rtlil_sig_t s = rtlil_sig_slice(m, cur, (int)lo * elem_width,
                                         elems * elem_width);
         if (offa < offb && elem_width == 1) {
            // Reversed selection: reverse bit order
            rtlil_sig_t rev = sig_from_value(m, s.width, 0);
            for (int i = 0; i < s.width; i++)
               rev.bits[i] = s.bits[s.width - 1 - i];
            s = rev;
         }
         bool sign = ctx_signed >= 0 ? ctx_signed : false;
         return sig_extend(m, s, rw, sign);
      }
      else {
         is_const = false;
      }
   }
   else {
      bool ok;
      int64_t idx = sv_const_int(lnode, &ok);
      if (ok) {
         cval = idx;
         is_const = true;
      }
   }

   if (is_const) {
      int64_t idx = cval;
      int64_t off;
      if (sub == V_RANGE_CONST) {
         int64_t a = sv_const_int(lnode, &(bool){0});
         off = left_b >= right_b ? a - right_b : right_b - a;
      }
      else if (sub == V_RANGE_POS) {
         off = left_b >= right_b ? idx - right_b
            : right_b - idx - (width_elems - 1);
      }
      else { // V_RANGE_NEG
         off = left_b >= right_b ? idx - right_b - (width_elems - 1)
            : right_b - idx;
      }
      if (off < 0 || (off + width_elems) * elem_width > (int64_t)base_w)
         fatal_at(vlog_loc(v), "sorry, out-of-bounds constant part select is "
                  "not synthesizable for formal");
      rtlil_sig_t s = rtlil_sig_slice(m, cur, (int)off * elem_width,
                                      width_elems * elem_width);
      bool sign = ctx_signed >= 0 ? ctx_signed : false;
      return sig_extend(m, s, rw, sign);
   }

   // Dynamic indexed part select
   rtlil_sig_t iv = sv_synth(m, lnode, ctx, 0, -1);
   iv = sig_extend(m, iv, 32, vlog_is_signed(lnode));
   rtlil_sig_t off;
   if (left_b >= right_b) {
      off = rtlil_sub(m, iv, sv_const_index_sig(m, right_b, 32));
      if (sub == V_RANGE_NEG)
         off = rtlil_sub(m, off, sv_const_index_sig(m, width_elems - 1, 32));
   }
   else {
      off = rtlil_sub(m, sv_const_index_sig(m, right_b, 32), iv);
      if (sub == V_RANGE_POS)
         off = rtlil_sub(m, off, sv_const_index_sig(m, width_elems - 1, 32));
   }
   if (elem_width != 1)
      off = rtlil_binop(m, "$mul", off,
                        sv_const_index_sig(m, elem_width, 32), 32, true, true);
   rtlil_sig_t s = sv_dynamic_select(m, cur, off, width_elems * elem_width);
   bool sign = ctx_signed >= 0 ? ctx_signed : false;
   return sig_extend(m, s, rw, sign);
}

static rtlil_sig_t sv_binary(rtlil_mod_t *m, vlog_node_t v,
                             synth_ctx_t *ctx, int rw, int ctx_signed)
{
   vlog_binary_t kind = vlog_subkind(v);
   vlog_node_t l = vlog_left(v);
   vlog_node_t r = vlog_right(v);

   switch (kind) {
   case V_BINARY_PLUS:
   case V_BINARY_MINUS:
   case V_BINARY_TIMES:
   case V_BINARY_DIVIDE:
   case V_BINARY_MOD:
   case V_BINARY_EXP:
   case V_BINARY_AND:
   case V_BINARY_OR:
   case V_BINARY_XOR:
   case V_BINARY_XNOR:
   case V_BINARY_NAND:
   case V_BINARY_NOR:
      {
         bool sign = ctx_signed >= 0 ? (ctx_signed != 0) : vlog_is_signed(v);
         rtlil_sig_t a = sv_synth(m, l, ctx, rw, sign ? 1 : 0);
         rtlil_sig_t b = sv_synth(m, r, ctx, rw, sign ? 1 : 0);
         switch (kind) {
         case V_BINARY_PLUS:
            return rtlil_binop(m, "$add", a, b, rw, sign, sign);
         case V_BINARY_MINUS:
            return rtlil_binop(m, "$sub", a, b, rw, sign, sign);
         case V_BINARY_TIMES:
            return rtlil_binop(m, "$mul", a, b, rw, sign, sign);
         case V_BINARY_DIVIDE:
            return rtlil_binop(m, "$div", a, b, rw, sign, sign);
         case V_BINARY_MOD:
            return rtlil_binop(m, "$mod", a, b, rw, sign, sign);
         case V_BINARY_EXP:
            return rtlil_binop(m, "$pow", a, b, rw, sign, sign);
         case V_BINARY_AND:
            return rtlil_binop(m, "$and", a, b, rw, sign, sign);
         case V_BINARY_OR:
            return rtlil_binop(m, "$or", a, b, rw, sign, sign);
         case V_BINARY_XOR:
            return rtlil_binop(m, "$xor", a, b, rw, sign, sign);
         case V_BINARY_XNOR:
            return rtlil_binop(m, "$xnor", a, b, rw, sign, sign);
         case V_BINARY_NAND:
            return rtlil_not(m, rtlil_binop(m, "$and", a, b, rw, sign, sign));
         case V_BINARY_NOR:
            return rtlil_not(m, rtlil_binop(m, "$or", a, b, rw, sign, sign));
         default:
            should_not_reach_here();
         }
      }

   case V_BINARY_LT:
   case V_BINARY_LEQ:
   case V_BINARY_GT:
   case V_BINARY_GEQ:
   case V_BINARY_LOG_EQ:
   case V_BINARY_LOG_NEQ:
   case V_BINARY_CASE_EQ:
   case V_BINARY_CASE_NEQ:
      {
         unsigned lw = synth_vlog_width(l), rw_n = synth_vlog_width(r);
         int cw = lw > rw_n ? (int)lw : (int)rw_n;
         bool sign = vlog_is_signed(l) && vlog_is_signed(r);
         rtlil_sig_t a = sv_synth(m, l, ctx, cw, sign ? 1 : 0);
         rtlil_sig_t b = sv_synth(m, r, ctx, cw, sign ? 1 : 0);
         rtlil_sig_t res;
         switch (kind) {
         case V_BINARY_LT: res = rtlil_binop(m, "$lt", a, b, 1, sign, sign); break;
         case V_BINARY_LEQ: res = rtlil_binop(m, "$le", a, b, 1, sign, sign); break;
         case V_BINARY_GT: res = rtlil_binop(m, "$gt", a, b, 1, sign, sign); break;
         case V_BINARY_GEQ: res = rtlil_binop(m, "$ge", a, b, 1, sign, sign); break;
         case V_BINARY_LOG_EQ: res = rtlil_binop(m, "$eq", a, b, 1, sign, sign); break;
         case V_BINARY_LOG_NEQ: res = rtlil_binop(m, "$ne", a, b, 1, sign, sign); break;
         case V_BINARY_CASE_EQ: res = rtlil_binop(m, "$eqx", a, b, 1, sign, sign); break;
         case V_BINARY_CASE_NEQ: res = rtlil_binop(m, "$nex", a, b, 1, sign, sign); break;
         default: should_not_reach_here();
         }
         bool esign = ctx_signed >= 0 ? ctx_signed : false;
         return sig_extend(m, res, rw, esign);
      }

   case V_BINARY_LOG_OR:
   case V_BINARY_LOG_AND:
      {
         rtlil_sig_t a = sv_synth(m, l, ctx, 0, -1);
         rtlil_sig_t b = sv_synth(m, r, ctx, 0, -1);
         rtlil_sig_t res = rtlil_binop(m,
            kind == V_BINARY_LOG_OR ? "$logic_or" : "$logic_and",
            a, b, 1, false, false);
         bool esign = ctx_signed >= 0 ? ctx_signed : false;
         return sig_extend(m, res, rw, esign);
      }

   case V_BINARY_SHIFT_LL:
   case V_BINARY_SHIFT_RL:
   case V_BINARY_SHIFT_LA:
   case V_BINARY_SHIFT_RA:
      {
         bool lsign = ctx_signed >= 0 ? (ctx_signed != 0)
            : vlog_is_signed(l);
         rtlil_sig_t a = sv_synth(m, l, ctx, rw, lsign ? 1 : 0);
         rtlil_sig_t b = sv_synth(m, r, ctx, 0, -1);
         const char *cell;
         bool asigned = false;
         switch (kind) {
         case V_BINARY_SHIFT_LL:
         case V_BINARY_SHIFT_LA:
            cell = "$shl";
            break;
         case V_BINARY_SHIFT_RL:
            cell = "$shr";
            break;
         case V_BINARY_SHIFT_RA:
            if (lsign) {
               cell = "$sshr";
               asigned = true;
            }
            else
               cell = "$shr";
            break;
         default:
            should_not_reach_here();
         }
         return rtlil_binop(m, cell, a, b, rw, asigned, false);
      }

   case V_BINARY_WILD_EQ:
   case V_BINARY_WILD_NEQ:
      {
         if (vlog_kind(r) != V_NUMBER)
            fatal_at(vlog_loc(v), "sorry, wildcard equality is not "
                     "synthesizable for formal unless the right operand is "
                     "a literal");
         unsigned lw = synth_vlog_width(l), rw_n = synth_vlog_width(r);
         int cw = lw > rw_n ? (int)lw : (int)rw_n;
         if (cw <= 0 || cw > 4096)
            fatal_at(vlog_loc(v), "sorry, wildcard equality operand width "
                     "is not synthesizable for formal");
         bool sign = vlog_is_signed(l) && vlog_is_signed(r);
         rtlil_sig_t a = sv_synth(m, l, ctx, cw, sign ? 1 : 0);
         number_t n = vlog_number(r);
         unsigned nw = number_width(n);
         char *mask_msb = xmalloc_array(cw + 1, sizeof(char));
         char *val_msb = xmalloc_array(cw + 1, sizeof(char));
         mask_msb[cw] = val_msb[cw] = '\0';
         for (int i = 0; i < cw; i++) {
            vlog_logic_t bit;
            if ((unsigned)i < nw)
               bit = number_bit(n, i);
            else if (sign && number_signed(n) && nw > 0)
               bit = number_bit(n, nw - 1);
            else
               bit = LOGIC_0;
            int pos = cw - 1 - i;
            switch (bit) {
            case LOGIC_1:
               mask_msb[pos] = '1';
               val_msb[pos] = '1';
               break;
            case LOGIC_0:
               mask_msb[pos] = '1';
               val_msb[pos] = '0';
               break;
            default:
               mask_msb[pos] = '0';
               val_msb[pos] = '0';
               break;
            }
         }
         rtlil_sig_t mask = rtlil_sig_const_bits(m, cw, mask_msb);
         rtlil_sig_t val = rtlil_sig_const_bits(m, cw, val_msb);
         free(mask_msb);
         free(val_msb);
         rtlil_sig_t am = rtlil_binop(m, "$and", a, mask, cw, false, false);
         rtlil_sig_t vm = rtlil_binop(m, "$and", val, mask, cw, false, false);
         rtlil_sig_t res = rtlil_binop(m, "$eq", am, vm, 1, false, false);
         if (kind == V_BINARY_WILD_NEQ)
            res = rtlil_not(m, res);
         bool esign = ctx_signed >= 0 ? ctx_signed : false;
         return sig_extend(m, res, rw, esign);
      }
   default:
      fatal_at(vlog_loc(v), "sorry, binary operator %s is not synthesizable "
               "for formal", vlog_kind_str(vlog_kind(v)));
   }
}

static rtlil_sig_t sv_unary(rtlil_mod_t *m, vlog_node_t v,
                            synth_ctx_t *ctx, int rw, int ctx_signed)
{
   vlog_node_t val = vlog_value(v);
   switch (vlog_subkind(v)) {
   case V_UNARY_BITNEG:
   case V_UNARY_NEG:
   case V_UNARY_IDENTITY:
      {
         bool sign = ctx_signed >= 0 ? (ctx_signed != 0)
            : vlog_is_signed(val);
         rtlil_sig_t a = sv_synth(m, val, ctx, rw, sign ? 1 : 0);
         switch (vlog_subkind(v)) {
         case V_UNARY_BITNEG:
            return rtlil_unop(m, "$not", a, rw, sign);
         case V_UNARY_NEG:
            return rtlil_unop(m, "$neg", a, rw, sign);
         default:
            return rtlil_unop(m, "$pos", a, rw, sign);
         }
      }
   case V_UNARY_NOT:
      {
         rtlil_sig_t a = sv_synth(m, val, ctx, 0, -1);
         rtlil_sig_t res = rtlil_unop(m, "$logic_not", a, 1, false);
         bool esign = ctx_signed >= 0 ? ctx_signed : false;
         return sig_extend(m, res, rw, esign);
      }
   case V_UNARY_AND:
   case V_UNARY_OR:
   case V_UNARY_XOR:
   case V_UNARY_NAND:
   case V_UNARY_NOR:
   case V_UNARY_XNOR:
      {
         rtlil_sig_t a = sv_synth(m, val, ctx, 0, -1);
         rtlil_sig_t res;
         switch (vlog_subkind(v)) {
         case V_UNARY_AND: res = rtlil_reduce_and(m, a); break;
         case V_UNARY_OR: res = rtlil_reduce_or(m, a); break;
         case V_UNARY_XOR: res = rtlil_reduce_xor(m, a); break;
         case V_UNARY_NAND: res = rtlil_not(m, rtlil_reduce_and(m, a)); break;
         case V_UNARY_NOR: res = rtlil_not(m, rtlil_reduce_or(m, a)); break;
         case V_UNARY_XNOR: res = rtlil_not(m, rtlil_reduce_xor(m, a)); break;
         default: should_not_reach_here();
         }
         bool esign = ctx_signed >= 0 ? ctx_signed : false;
         return sig_extend(m, res, rw, esign);
      }
   default:
      fatal_at(vlog_loc(v), "sorry, unary operator is not synthesizable "
               "for formal");
   }
}

static rtlil_sig_t sv_concat(rtlil_mod_t *m, vlog_node_t v,
                             synth_ctx_t *ctx, int rw, int ctx_signed)
{
   int n = vlog_params(v);
   if (n <= 0)
      fatal_at(vlog_loc(v), "sorry, empty concatenation is not synthesizable "
               "for formal");

   rtlil_sig_t *parts = xcalloc_array(n, sizeof(rtlil_sig_t));
   for (int i = 0; i < n; i++)
      parts[i] = sv_synth(m, vlog_param(v, i), ctx, 0, -1);

   rtlil_sig_t s = rtlil_sig_concat(m, parts, n);
   free(parts);

   if (vlog_has_value(v)) {
      bool ok;
      int64_t repeat = sv_const_int(vlog_value(v), &ok);
      if (!ok || repeat <= 0)
         fatal_at(vlog_loc(v), "sorry, non-constant replication count is not "
                  "synthesizable for formal");
      s = rtlil_sig_replicate(m, s, (int)repeat);
   }

   bool esign = ctx_signed >= 0 ? ctx_signed : false;
   return sig_extend(m, s, rw, esign);
}

static rtlil_sig_t sv_cast(rtlil_mod_t *m, vlog_node_t v,
                           synth_ctx_t *ctx, int rw, int ctx_signed)
{
   unsigned natural = vlog_width(v);
   vlog_node_t operand = vlog_value(v);

   if (vlog_subkind(v) == V_CAST_WIDTH) {
      // A size cast is context-determined for its operand
      rtlil_sig_t s = sv_synth(m, operand, ctx, natural, -1);
      bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
      return sig_extend(m, s, rw, sign);
   }
   else if (vlog_subkind(v) == V_CAST_TYPE) {
      vlog_node_t type = vlog_type(v);
      unsigned tw = vlog_size(type);
      rtlil_sig_t s = sv_synth(m, operand, ctx, tw, -1);
      bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
      return sig_extend(m, s, rw, sign);
   }
   else if (vlog_subkind(v) == V_CAST_SIGN) {
      rtlil_sig_t s = sv_synth(m, operand, ctx, 0, -1);
      bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
      return sig_extend(m, s, rw, sign);
   }
   else if (vlog_subkind(v) == V_CAST_CONST) {
      rtlil_sig_t s = sv_synth(m, operand, ctx, 0, -1);
      return sig_extend(m, s, rw, false);
   }
   else
      fatal_at(vlog_loc(v), "sorry, type reference cast is not synthesizable "
               "for formal");
}

static rtlil_sig_t sv_cond_expr(rtlil_mod_t *m, vlog_node_t v,
                                synth_ctx_t *ctx, int rw, int ctx_signed)
{
   rtlil_sig_t cond = sv_synth(m, vlog_value(v), ctx, 0, -1);
   cond = rtlil_sig_bool(m, cond);

   bool sign = ctx_signed >= 0 ? (ctx_signed != 0) : vlog_is_signed(v);
   rtlil_sig_t t = sv_synth(m, vlog_left(v), ctx, rw, sign ? 1 : 0);
   rtlil_sig_t f = sv_synth(m, vlog_right(v), ctx, rw, sign ? 1 : 0);
   return rtlil_mux(m, cond, t, f);
}

static rtlil_sig_t sv_sys_fcall(rtlil_mod_t *m, vlog_node_t v,
                                synth_ctx_t *ctx, int rw, int ctx_signed)
{
   switch (vlog_subkind(v)) {
   case V_SYSTF_SIGNED:
   case V_SYSTF_UNSIGNED:
      {
         rtlil_sig_t s = sv_synth(m, vlog_param(v, 0), ctx, 0, -1);
         bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
         return sig_extend(m, s, rw, sign);
      }
   default:
      break;
   }

   const char *name = istr(vlog_ident(v));
   if (strcmp(name, "$onehot") == 0 || strcmp(name, "$onehot0") == 0) {
      rtlil_sig_t a = sv_synth(m, vlog_param(v, 0), ctx, 0, -1);
      rtlil_sig_t zero = rtlil_sig_zero(m, a.width);
      rtlil_sig_t one = rtlil_sig_one(m, a.width);
      rtlil_sig_t minus1 = rtlil_binop(m, "$sub", a, one, a.width,
                                       false, false);
      rtlil_sig_t andv = rtlil_binop(m, "$and", a, minus1, a.width,
                                     false, false);
      rtlil_sig_t none = rtlil_binop(m, "$eq", andv, zero, 1, false, false);
      rtlil_sig_t res = none;
      if (strcmp(name, "$onehot") == 0) {
         rtlil_sig_t nz = rtlil_binop(m, "$ne", a, zero, 1, false, false);
         res = rtlil_binop(m, "$logic_and", nz, none, 1, false, false);
      }
      bool esign = ctx_signed >= 0 ? ctx_signed : false;
      return sig_extend(m, res, rw, esign);
   }
   else if (strcmp(name, "$isunknown") == 0) {
      // Formal synthesis is two-state: inputs never contain X or Z
      rtlil_sig_t res = rtlil_sig_zero(m, 1);
      bool esign = ctx_signed >= 0 ? ctx_signed : false;
      return sig_extend(m, res, rw, esign);
   }
   else if (strcmp(name, "$clog2") == 0) {
      bool ok;
      int64_t val = sv_const_int(vlog_param(v, 0), &ok);
      if (ok) {
         int64_t res = 0, v2 = val - 1;
         while (v2 > 0) { res++; v2 >>= 1; }
         rtlil_sig_t s = sig_from_value(m, 32, (uint64_t)res);
         bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
         return sig_extend(m, s, rw, sign);
      }
   }
   else if (strcmp(name, "$bits") == 0) {
      rtlil_sig_t s = sig_from_value(m, 32, synth_vlog_width(vlog_param(v, 0)));
      bool sign = ctx_signed >= 0 ? ctx_signed : vlog_is_signed(v);
      return sig_extend(m, s, rw, sign);
   }

   if (ctx != NULL && ctx->vlog_fcall != NULL) {
      rtlil_sig_t s = ctx->vlog_fcall(ctx, v, rw, ctx_signed);
      if (s.width != rw)
         s = sig_extend(m, s, rw, ctx_signed >= 0 ? (ctx_signed != 0)
                        : vlog_is_signed(v));
      return s;
   }

   fatal_at(vlog_loc(v), "sorry, expression kind %s is not synthesizable "
            "for formal", vlog_kind_str(vlog_kind(v)));
}

static rtlil_sig_t sv_synth(rtlil_mod_t *m, vlog_node_t v, synth_ctx_t *ctx,
                            int ctxw, int ctx_signed)
{
   unsigned natural = synth_vlog_width(v);
   if (natural == 0)
      fatal_at(vlog_loc(v), "sorry, expression kind %s has undefined width "
               "and is not synthesizable for formal",
               vlog_kind_str(vlog_kind(v)));

   int rw = ctxw > 0 ? ctxw : (int)natural;

   switch (vlog_kind(v)) {
   case V_NUMBER:
      return sv_number(m, v, rw, ctx_signed);
   case V_REF:
      return sv_ref(m, v, ctx, rw, ctx_signed);
   case V_HIER_REF:
      return sv_hier_ref(m, v, ctx, rw, ctx_signed);
   case V_MEMBER_REF:
      return sv_member_ref(m, v, ctx, rw, ctx_signed);
   case V_BINARY:
      return sv_binary(m, v, ctx, rw, ctx_signed);
   case V_UNARY:
      return sv_unary(m, v, ctx, rw, ctx_signed);
   case V_CONCAT:
      return sv_concat(m, v, ctx, rw, ctx_signed);
   case V_COND_EXPR:
      return sv_cond_expr(m, v, ctx, rw, ctx_signed);
   case V_BIT_SELECT:
      return sv_bit_select(m, v, ctx, rw, ctx_signed);
   case V_PART_SELECT:
      return sv_part_select(m, v, ctx, rw, ctx_signed);
   case V_CAST:
      return sv_cast(m, v, ctx, rw, ctx_signed);
   case V_SYS_FCALL:
      return sv_sys_fcall(m, v, ctx, rw, ctx_signed);
   case V_MIN_TYP_MAX:
      return sv_synth(m, vlog_mtm_select(v), ctx, ctxw, ctx_signed);
   case V_LOCALPARAM:
   case V_PARAM_DECL:
      if (vlog_has_value(v))
         return sv_synth(m, vlog_value(v), ctx, ctxw, ctx_signed);
      break;
   default:
      break;
   }

   fatal_at(vlog_loc(v), "sorry, expression kind %s is not synthesizable "
            "for formal", vlog_kind_str(vlog_kind(v)));
}

rtlil_sig_t synth_vlog_expr(rtlil_mod_t *m, vlog_node_t expr,
                            synth_ctx_t *ctx)
{
   synth_ctx_t *owned = NULL;
   if (ctx == NULL)
      ctx = owned = synth_ctx_new(m, NULL);
   assert(synth_ctx_module(ctx) == m);
   rtlil_sig_t s = sv_synth(m, expr, ctx, 0, -1);
   synth_ctx_free(owned);
   return s;
}

rtlil_sig_t synth_vlog_expr_sized(rtlil_mod_t *m, vlog_node_t expr,
                                  synth_ctx_t *ctx, int width)
{
   assert(width > 0);
   synth_ctx_t *owned = NULL;
   if (ctx == NULL)
      ctx = owned = synth_ctx_new(m, NULL);
   assert(synth_ctx_module(ctx) == m);

   unsigned natural = synth_vlog_width(expr);
   int ctxw = width > (int)natural ? width : (int)natural;
   rtlil_sig_t s = sv_synth(m, expr, ctx, ctxw, -1);
   synth_ctx_free(owned);
   if (s.width == width)
      return s;
   return rtlil_sig_resize(m, s, width, false);
}

// VHDL expression synthesis

static bool vhdl_type_is_std_logic(type_t type);

static int vhdl_type_width(type_t type)
{
   if (type_is_array(type)) {
      if (type_is_unconstrained(type))
         return 0;
      int elem_w = vhdl_type_width(type_elem(type));
      if (elem_w <= 0)
         return 0;
      const int ndims = (int)dimension_of(type);
      uint64_t total = (uint64_t)elem_w;
      for (int d = 0; d < ndims; d++) {
         int64_t low, high;
         if (!folded_bounds(range_of(type, d), &low, &high))
            return 0;
         if (high < low)
            return 0;
         uint64_t len = (uint64_t)high - (uint64_t)low + 1;
         if (len == 0 || total > (uint64_t)INT_MAX / len)
            return 0;
         total *= len;
      }
      return (int)total;
   }
   else if (type_is_integer(type))
      return 32;
   else if (type_is_enum(type)) {
      if (vhdl_type_is_std_logic(type))
         return 1;
      type_t base = type_base_recur(type);
      unsigned nlits = type_enum_literals(base);
      int bits = 1;
      while ((1ULL << bits) < nlits && bits < 32)
         bits++;
      return bits;
   }
   else
      fatal("sorry, VHDL type %s is not synthesizable for formal",
            type_kind_str(type_base_kind(type)));
}

static bool vhdl_type_signed(type_t type)
{
   if (type_is_integer(type))
      return true;

   for (type_t t = type; t != NULL; ) {
      ident_t id = type_ident(t);
      if (id != NULL) {
         if (id == well_known(W_IEEE_SIGNED))
            return true;
         if (id == well_known(W_IEEE_UNSIGNED))
            return false;
         const char *name = istr(id);
         if (strstr(name, "UNSIGNED") != NULL)
            return false;
         if (strstr(name, "SIGNED") != NULL)
            return true;
      }
      if (type_kind(t) == T_SUBTYPE)
         t = type_base(t);
      else
         break;
   }
   return false;
}

int synth_vhdl_type_width(type_t type)
{
   return vhdl_type_width(type);
}

bool synth_vhdl_type_signed(type_t type)
{
   return vhdl_type_signed(type);
}

static bool vhdl_type_is_std_logic(type_t type)
{
   type_t base = type_base_recur(type);
   ident_t id = type_ident(base);
   return id == well_known(W_IEEE_LOGIC)
      || id == well_known(W_IEEE_ULOGIC);
}

static bool vhdl_type_is_bit(type_t type)
{
   type_t base = type_base_recur(type);
   ident_t id = type_ident(base);
   return id == well_known(W_STD_BIT);
}

static rtlil_sig_t vhdl_synth(rtlil_mod_t *m, tree_t t, synth_ctx_t *ctx);

static rtlil_sig_t vhdl_synth_ref(rtlil_mod_t *m, tree_t t, synth_ctx_t *ctx)
{
   if (!tree_has_ref(t))
      fatal_at(tree_loc(t), "sorry, unbound reference is not synthesizable "
               "for formal");

   tree_t decl = tree_ref(t);
   switch (tree_kind(decl)) {
   case T_ENUM_LIT:
      {
         int width = vhdl_type_width(tree_type(t));
         type_t etype = tree_type(decl);
         int64_t pos = (int64_t)tree_pos(decl);
         uint64_t val = 0;
         if (vhdl_type_is_std_logic(etype))
            val = pos == 3 ? 1 : 0;
         else if (vhdl_type_is_bit(etype))
            val = pos == 1 ? 1 : 0;
         else
            val = (uint64_t)pos;
         return sig_from_value(m, width, val);
      }
   case T_CONST_DECL:
   case T_GENERIC_DECL:
      if (tree_has_value(decl))
         return vhdl_synth(m, tree_value(decl), ctx);
      break;
   default:
      break;
   }

   int width = vhdl_type_width(tree_type(t));
   if (width <= 0)
      fatal_at(tree_loc(t), "sorry, unconstrained reference '%s' is not "
               "synthesizable for formal", istr(tree_ident(decl)));
   return synth_ctx_input(ctx, istr(tree_ident(decl)), width);
}

static int64_t vhdl_const_int(tree_t t)
{
   int64_t value;
   if (folded_int(t, &value))
      return value;
   fatal_at(tree_loc(t), "sorry, non-constant integer expression is not "
            "synthesizable for formal");
}

static void vhdl_range_bounds(type_t type, unsigned dim, int64_t *low,
                              int64_t *high, bool *ascending)
{
   tree_t r = range_of(type, dim);
   range_bounds(r, low, high);
   *ascending = direction_of(type, dim) == RANGE_TO;
}

static rtlil_sig_t vhdl_dynamic_select(rtlil_mod_t *m, rtlil_sig_t base,
                                       rtlil_sig_t offset, int width)
{
   rtlil_sig_t y = rtlil_sig_from_wire(m, rtlil_add_wire(m, NULL, width,
                                                         RTLIL_PORT_NONE));
   rtlil_cell_t *c = rtlil_add_cell(m, "$shiftx", NULL);
   rtlil_cell_param_int(c, "A_SIGNED", 0);
   rtlil_cell_param_int(c, "A_WIDTH", base.width);
   rtlil_cell_param_int(c, "B_SIGNED", 0);
   rtlil_cell_param_int(c, "B_WIDTH", offset.width);
   rtlil_cell_param_int(c, "Y_WIDTH", width);
   rtlil_cell_connect(c, "A", base);
   rtlil_cell_connect(c, "B", offset);
   rtlil_cell_connect(c, "Y", y);
   return y;
}

static rtlil_sig_t vhdl_index_offset(rtlil_mod_t *m, tree_t idx,
                                     synth_ctx_t *ctx, int64_t low,
                                     int64_t high, bool asc, int elem_width)
{
   int64_t cval;
   if (folded_int(idx, &cval)) {
      int64_t off = asc ? high - cval : cval - low;
      return sig_from_value(m, 32, (uint64_t)(off * elem_width));
   }

   rtlil_sig_t iv = vhdl_synth(m, idx, ctx);
   iv = rtlil_sig_resize(m, iv, 32, true);
   rtlil_sig_t off;
   if (asc)
      off = rtlil_sub(m, sig_from_value(m, 32, (uint64_t)high), iv);
   else
      off = rtlil_sub(m, iv, sig_from_value(m, 32, (uint64_t)low));
   if (elem_width != 1)
      off = rtlil_binop(m, "$mul", off,
                        sig_from_value(m, 32, (uint64_t)elem_width),
                        32, true, true);
   return off;
}

static rtlil_sig_t vhdl_array_ref(rtlil_mod_t *m, tree_t t, synth_ctx_t *ctx)
{
   tree_t base = tree_value(t);
   type_t btype = tree_type(base);
   rtlil_sig_t cur = vhdl_synth(m, base, ctx);

   int nparams = (int)tree_params(t);
   int ndims = (int)dimension_of(btype);
   if (nparams > ndims)
      fatal_at(tree_loc(t), "sorry, too many array indices are not "
               "synthesizable for formal");

   for (int p = 0; p < nparams; p++) {
      tree_t idx = tree_value(tree_param(t, p));
      int64_t low, high;
      bool asc;
      vhdl_range_bounds(btype, p, &low, &high, &asc);
      int64_t dimsize = high - low + 1;
      if (dimsize <= 0)
         fatal_at(tree_loc(t), "sorry, zero-length array dimension is not "
                  "synthesizable for formal");

      int elem_width = vhdl_type_width(type_elem(btype));
      rtlil_sig_t off = vhdl_index_offset(m, idx, ctx, low, high, asc,
                                          elem_width);
      cur = vhdl_dynamic_select(m, cur, off, elem_width);
      btype = type_elem(btype);
   }

   return cur;
}

static rtlil_sig_t vhdl_array_slice(rtlil_mod_t *m, tree_t t,
                                    synth_ctx_t *ctx)
{
   tree_t base = tree_value(t);
   type_t btype = tree_type(base);
   int64_t low_b, high_b;
   bool asc;
   vhdl_range_bounds(btype, 0, &low_b, &high_b, &asc);

   int elem_width = (int)type_width(type_elem(btype));
   rtlil_sig_t cur = vhdl_synth(m, base, ctx);

   tree_t range = tree_range(t, 0);
   int64_t left = vhdl_const_int(tree_left(range));
   int64_t right = vhdl_const_int(tree_right(range));
   bool slice_asc = tree_subkind(range) == RANGE_TO;

   int64_t off_l = asc ? high_b - left : left - low_b;
   int64_t off_r = asc ? high_b - right : right - low_b;
   int64_t lo = off_l < off_r ? off_l : off_r;
   int64_t hi = off_l > off_r ? off_l : off_r;
   int n = (int)(hi - lo + 1);
   if (n <= 0)
      fatal_at(tree_loc(t), "sorry, null slice is not synthesizable for "
               "formal");

   rtlil_sig_t s = rtlil_sig_slice(m, cur, (int)lo * elem_width,
                                   n * elem_width);

   // If the slice direction is opposite to the declared array direction,
   // the element order is reversed.
   if (slice_asc != asc) {
      rtlil_sig_t rev = sig_from_value(m, s.width, 0);
      for (int i = 0; i < n; i++) {
         for (int b = 0; b < elem_width; b++)
            rev.bits[i * elem_width + b]
               = s.bits[(n - 1 - i) * elem_width + b];
      }
      s = rev;
   }
   return s;
}

static rtlil_sig_t vhdl_string(rtlil_mod_t *m, tree_t t)
{
   type_t type = tree_type(t);
   int nchars = (int)tree_chars(t);
   int elem_width = type_is_array(type)
      ? (int)type_width(type_elem(type)) : 1;
   if (elem_width != 1)
      fatal_at(tree_loc(t), "sorry, string literal of element width %d is "
               "not synthesizable for formal", elem_width);

   rtlil_sig_t s = sig_from_value(m, nchars > 0 ? nchars : 1, 0);
   if (nchars == 0)
      return rtlil_sig_zero(m, 1);

   type_t etype = type_elem(type);
   for (int i = 0; i < nchars; i++) {
      ident_t rune = tree_ident(tree_char(t, i));
      char c = ident_char(rune, 0) == '\'' ? ident_char(rune, 1)
         : ident_char(rune, 0);
      int bit = c == '1' ? 1 : 0;
      if (c != '0' && c != '1') {
         if (vhdl_type_is_std_logic(etype))
            bit = 0;   // Non-'0'/'1' std_logic maps to X (not 1)
         else if (vhdl_type_is_bit(etype))
            bit = 0;
      }
      // Characters are stored left to right, MSB first
      s.bits[nchars - 1 - i] = bit_const(bit ? RTLIL_CONST_1 : RTLIL_CONST_0);
   }
   return s;
}

static rtlil_sig_t vhdl_aggregate(rtlil_mod_t *m, tree_t t,
                                  synth_ctx_t *ctx)
{
   type_t type = tree_type(t);
   if (!type_is_array(type))
      fatal_at(tree_loc(t), "sorry, record or scalar aggregate is not "
               "synthesizable for formal");

   int nassocs = (int)tree_assocs(t);
   rtlil_sig_t *vals = xcalloc_array(nassocs > 0 ? nassocs : 1,
                                     sizeof(rtlil_sig_t));

   bool constrained = !type_is_unconstrained(type);
   if (!constrained) {
      // A folded concatenation whose type is the unconstrained base array:
      // its width is the sum of the concatenated operand widths.
      int total = 0;
      for (int i = 0; i < nassocs; i++) {
         tree_t a = tree_assoc(t, i);
         unsigned sk = tree_subkind(a);
         if (sk != A_POS && sk != A_CONCAT)
            fatal_at(tree_loc(t), "sorry, aggregate with named or others "
                     "choice of unconstrained type is not synthesizable for "
                     "formal");
         vals[i] = vhdl_synth(m, tree_value(a), ctx);
         total += vals[i].width;
      }
      if (total <= 0)
         fatal_at(tree_loc(t), "sorry, empty aggregate is not synthesizable "
                  "for formal");
      rtlil_sig_t s = rtlil_sig_concat(m, vals, nassocs);
      free(vals);
      return s;
   }

   int width = vhdl_type_width(type);
   int elem_width = vhdl_type_width(type_elem(type));
   if (width <= 0 || elem_width <= 0)
      fatal_at(tree_loc(t), "sorry, zero-width aggregate is not "
               "synthesizable for formal");

   int nelems = width / elem_width;
   int64_t low, high;
   bool asc;
   vhdl_range_bounds(type, 0, &low, &high, &asc);

   rtlil_sig_t result = rtlil_sig_x(m, width);
   bool *filled = xcalloc_array(width, sizeof(bool));
   rtlil_sig_t others = rtlil_sig_zero(m, elem_width);
   bool has_others = false;
   int cursor = width;

   for (int i = 0; i < nassocs; i++) {
      tree_t a = tree_assoc(t, i);
      unsigned sk = tree_subkind(a);
      if (sk == A_OTHERS) {
         vals[i] = vhdl_synth(m, tree_value(a), ctx);
         others = vals[i];
         has_others = true;
         continue;
      }

      vals[i] = vhdl_synth(m, tree_value(a), ctx);
      rtlil_sig_t vs = vals[i];

      if (sk == A_POS || sk == A_CONCAT) {
         if (vs.width > cursor)
            fatal_at(tree_loc(a), "sorry, aggregate has too many elements "
                     "and is not synthesizable for formal");
         cursor -= vs.width;
         for (int b = 0; b < vs.width; b++) {
            result.bits[cursor + b] = vs.bits[b];
            filled[cursor + b] = true;
         }
      }
      else if (sk == A_NAMED) {
         int64_t idx = vhdl_const_int(tree_name(a));
         int64_t off = asc ? high - idx : idx - low;
         if (off < 0 || off >= nelems || vs.width > elem_width)
            fatal_at(tree_loc(a), "sorry, named aggregate choice is not "
                     "synthesizable for formal");
         int base = (int)off * elem_width;
         for (int b = 0; b < vs.width; b++) {
            result.bits[base + b] = vs.bits[b];
            filled[base + b] = true;
         }
      }
      else
         fatal_at(tree_loc(a), "sorry, aggregate association kind is not "
                  "synthesizable for formal");
   }

   if (has_others) {
      for (int i = 0; i < width; i++) {
         if (filled[i])
            continue;
         if (others.width == width)
            result.bits[i] = others.bits[i];
         else if (others.width == elem_width)
            result.bits[i] = others.bits[i % elem_width];
         else
            fatal_at(tree_loc(t), "sorry, aggregate others width mismatch "
                     "is not synthesizable for formal");
         filled[i] = true;
      }
   }

   for (int i = 0; i < width; i++) {
      if (!filled[i])
         result.bits[i] = bit_const(RTLIL_CONST_0);
   }

   free(filled);
   free(vals);
   return result;
}

static bool contains_ci(const char *haystack, const char *needle)
{
   size_t nlen = strlen(needle);
   for (const char *p = haystack; *p != '\0'; p++) {
      size_t i = 0;
      while (i < nlen && p[i] != '\0'
             && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
         i++;
      if (i == nlen)
         return true;
   }
   return false;
}

static well_known_t vhdl_operator(tree_t decl)
{
   ident_t id2 = tree_ident2(decl);
   well_known_t wk = is_well_known(id2);
   if (wk >= W_OP_AND && wk <= W_OP_NOT)
      return wk;
   if (wk == W_IEEE_1164_AND || wk == W_IEEE_1164_NAND
       || wk == W_IEEE_1164_OR || wk == W_IEEE_1164_NOR
       || wk == W_IEEE_1164_XOR || wk == W_IEEE_1164_XNOR)
      return wk;

   // Overloaded numeric_std and similar operators may be mangled as
   // "<package>.\"op\"(args)" in the declaration name.
   const char *s = istr(tree_ident(decl));
   const char *q = strrchr(s, '"');
   if (q != NULL) {
      const char *p = q - 1;
      while (p >= s && *p != '"')
         p--;
      if (p >= s && p < q) {
         char op[16];
         size_t len = (size_t)(q - p - 1);
         if (len < sizeof(op)) {
            memcpy(op, p + 1, len);
            op[len] = '\0';
            struct { const char *name; well_known_t wk; } map[] = {
               {"and", W_OP_AND}, {"or", W_OP_OR}, {"nand", W_OP_NAND},
               {"nor", W_OP_NOR}, {"xor", W_OP_XOR}, {"xnor", W_OP_XNOR},
               {"=", W_OP_EQUAL}, {"/=", W_OP_NOT_EQUAL},
               {"<", W_OP_LESS_THAN}, {"<=", W_OP_LESS_EQUAL},
               {">", W_OP_GREATER_THAN}, {">=", W_OP_GREATER_EQUAL},
               {"+", W_OP_ADD}, {"-", W_OP_MINUS}, {"*", W_OP_TIMES},
               {"/", W_OP_DIVIDE}, {"mod", W_OP_MOD}, {"rem", W_OP_REM},
               {"**", W_OP_EXPONENT}, {"&", W_OP_CONCAT}, {"not", W_OP_NOT},
               {"abs", W_OP_ABS}, {"sll", W_OP_SLL}, {"srl", W_OP_SRL},
               {"sla", W_OP_SLA}, {"sra", W_OP_SRA}, {"rol", W_OP_ROL},
               {"ror", W_OP_ROR},
            };
            for (size_t i = 0; i < ARRAY_LEN(map); i++) {
               if (strcasecmp(op, map[i].name) == 0)
                  return map[i].wk;
            }
         }
      }
   }
   return (well_known_t)UINT16_MAX;
}

static bool vhdl_op_is_compare(well_known_t wk)
{
   return wk == W_OP_EQUAL || wk == W_OP_NOT_EQUAL
      || wk == W_OP_LESS_THAN || wk == W_OP_LESS_EQUAL
      || wk == W_OP_GREATER_THAN || wk == W_OP_GREATER_EQUAL
      || wk == W_OP_MATCH_EQUAL || wk == W_OP_MATCH_NOT_EQUAL
      || wk == W_OP_MATCH_LESS_THAN || wk == W_OP_MATCH_LESS_EQUAL
      || wk == W_OP_MATCH_GREATER_THAN || wk == W_OP_MATCH_GREATER_EQUAL;
}

static rtlil_sig_t vhdl_fcall(rtlil_mod_t *m, tree_t t, synth_ctx_t *ctx)
{
   if (!tree_has_ref(t))
      fatal_at(tree_loc(t), "sorry, unbound function call is not "
               "synthesizable for formal");

   tree_t decl = tree_ref(t);
   well_known_t wk = vhdl_operator(decl);
   int nparams = (int)tree_params(t);

   // User-defined or package functions other than operators
   if (wk == (well_known_t)UINT16_MAX) {
      const char *name = istr(tree_ident(decl));
      if (contains_ci(name, "shift_left") || contains_ci(name, "shift_right")) {
         if (nparams >= 2) {
            rtlil_sig_t a = vhdl_synth(m, tree_value(tree_param(t, 0)), ctx);
            rtlil_sig_t amt = vhdl_synth(m, tree_value(tree_param(t, 1)), ctx);
            if (amt.width < 32)
               amt = sig_extend(m, amt, 32, true);
            else if (amt.width > 32)
               amt = rtlil_sig_resize(m, amt, 32, false);
            bool left = contains_ci(name, "shift_left");
            bool sra = !left
               && vhdl_type_signed(tree_type(tree_value(tree_param(t, 0))));
            return rtlil_binop(m, left ? "$shl" : (sra ? "$sshr" : "$shr"),
                               a, amt, a.width, sra, false);
         }
      }
      if (contains_ci(name, "to_unsigned")
          || contains_ci(name, "to_signed")
          || contains_ci(name, "to_integer")
          || contains_ci(name, "resize")) {
         if (nparams >= 1) {
            rtlil_sig_t a = vhdl_synth(m, tree_value(tree_param(t, 0)), ctx);
            int width = vhdl_type_width(tree_type(t));
            if (width <= 0 && nparams >= 2) {
               int64_t n;
               if (folded_int(tree_value(tree_param(t, 1)), &n))
                  width = (int)n;
            }
            if (width <= 0)
               width = contains_ci(name, "to_integer") ? 32 : a.width;
            if (width != a.width) {
               bool arg_signed = vhdl_type_signed(
                  tree_type(tree_value(tree_param(t, 0))));
               bool sign = contains_ci(name, "to_signed")
                  || (contains_ci(name, "to_integer") && arg_signed)
                  || (contains_ci(name, "resize") && arg_signed);
               a = sig_extend(m, a, width, sign);
            }
            return a;
         }
      }
      fatal_at(tree_loc(t), "sorry, function '%s' is not synthesizable "
               "for formal", istr(tree_ident(decl)));
   }

   if (wk == W_OP_CONCAT) {
      if (nparams < 2)
         fatal_at(tree_loc(t), "sorry, malformed concatenation is not "
                  "synthesizable for formal");
      rtlil_sig_t *parts = xcalloc_array(nparams, sizeof(rtlil_sig_t));
      for (int i = 0; i < nparams; i++)
         parts[i] = vhdl_synth(m, tree_value(tree_param(t, i)), ctx);
      rtlil_sig_t s = rtlil_sig_concat(m, parts, nparams);
      free(parts);
      return s;
   }

   if (wk == W_OP_NOT || wk == W_OP_ABS) {
      if (nparams != 1)
         fatal_at(tree_loc(t), "sorry, malformed unary operator is not "
                  "synthesizable for formal");
      rtlil_sig_t a = vhdl_synth(m, tree_value(tree_param(t, 0)), ctx);
      if (wk == W_OP_NOT)
         return rtlil_not(m, a);
      bool sign = vhdl_type_signed(tree_type(tree_value(tree_param(t, 0))));
      if (!sign)
         return a;
      rtlil_sig_t zero = rtlil_sig_zero(m, a.width);
      rtlil_sig_t neg = rtlil_unop(m, "$neg", a, a.width, true);
      rtlil_sig_t isneg = rtlil_binop(m, "$lt", a, zero, 1, true, true);
      return rtlil_mux(m, isneg, neg, a);
   }

   if (nparams < 2)
      fatal_at(tree_loc(t), "sorry, malformed binary operator is not "
               "synthesizable for formal");

   tree_t lt = tree_value(tree_param(t, 0));
   tree_t rt = tree_value(tree_param(t, 1));
   type_t ltype = tree_type(lt);
   type_t rtype = tree_type(rt);
   bool lsigned = vhdl_type_signed(ltype);
   bool rsigned = vhdl_type_signed(rtype);
   bool sign = lsigned && rsigned;

   rtlil_sig_t a = vhdl_synth(m, lt, ctx);
   rtlil_sig_t b = vhdl_synth(m, rt, ctx);
   int lw = a.width;
   int rw = b.width;
   int width = lw > rw ? lw : rw;

   if (vhdl_op_is_compare(wk)) {
      int cw = lw > rw ? lw : rw;
      bool csign = lsigned && rsigned;
      if (a.width != cw)
         a = sig_extend(m, a, cw, lsigned);
      if (b.width != cw)
         b = sig_extend(m, b, cw, rsigned);
      switch (wk) {
      case W_OP_EQUAL:
      case W_OP_MATCH_EQUAL:
         return rtlil_binop(m, "$eq", a, b, 1, csign, csign);
      case W_OP_NOT_EQUAL:
      case W_OP_MATCH_NOT_EQUAL:
         return rtlil_binop(m, "$ne", a, b, 1, csign, csign);
      case W_OP_LESS_THAN:
      case W_OP_MATCH_LESS_THAN:
         return rtlil_binop(m, "$lt", a, b, 1, csign, csign);
      case W_OP_LESS_EQUAL:
      case W_OP_MATCH_LESS_EQUAL:
         return rtlil_binop(m, "$le", a, b, 1, csign, csign);
      case W_OP_GREATER_THAN:
      case W_OP_MATCH_GREATER_THAN:
         return rtlil_binop(m, "$gt", a, b, 1, csign, csign);
      case W_OP_GREATER_EQUAL:
      case W_OP_MATCH_GREATER_EQUAL:
         return rtlil_binop(m, "$ge", a, b, 1, csign, csign);
      default:
         should_not_reach_here();
      }
   }

   if (wk == W_OP_SLL || wk == W_OP_SRL || wk == W_OP_SLA
       || wk == W_OP_SRA) {
      width = a.width;
      rtlil_sig_t amt = b;
      if (amt.width < 32)
         amt = sig_extend(m, amt, 32, rsigned);
      if (amt.width > 32)
         amt = rtlil_sig_resize(m, amt, 32, false);
      switch (wk) {
      case W_OP_SLL:
      case W_OP_SLA:
         return rtlil_binop(m, "$shl", a, amt, width, sign, false);
      case W_OP_SRL:
         return rtlil_binop(m, "$shr", a, amt, width, false, false);
      case W_OP_SRA:
         return rtlil_binop(m, "$sshr", a, amt, width, true, false);
      default:
         should_not_reach_here();
      }
   }

   width = a.width;
   if (wk == W_OP_TIMES) {
      // VHDL numeric_std multiplication result length is the sum of the
      // operand lengths; integer multiplication stays 32 bits.
      int mwidth = type_is_array(ltype) && type_is_array(rtype)
         ? a.width + b.width : (a.width > b.width ? a.width : b.width);
      return rtlil_binop(m, "$mul", a, b, mwidth, sign, sign);
   }
   if (b.width != width)
      b = sig_extend(m, b, width, rsigned);

   switch (wk) {
   case W_OP_ADD: return rtlil_binop(m, "$add", a, b, width, sign, sign);
   case W_OP_MINUS: return rtlil_binop(m, "$sub", a, b, width, sign, sign);
   case W_OP_DIVIDE: return rtlil_binop(m, "$div", a, b, width, sign, sign);
   case W_OP_REM: return rtlil_binop(m, "$mod", a, b, width, sign, sign);
   case W_OP_MOD: return rtlil_binop(m, "$modfloor", a, b, width, sign, sign);
   case W_OP_EXPONENT: return rtlil_binop(m, "$pow", a, b, width, sign, sign);
   case W_OP_AND:
   case W_IEEE_1164_AND: return rtlil_binop(m, "$and", a, b, width, false, false);
   case W_OP_OR:
   case W_IEEE_1164_OR: return rtlil_binop(m, "$or", a, b, width, false, false);
   case W_OP_XOR:
   case W_IEEE_1164_XOR: return rtlil_binop(m, "$xor", a, b, width, false, false);
   case W_OP_XNOR:
   case W_IEEE_1164_XNOR: return rtlil_binop(m, "$xnor", a, b, width, false, false);
   case W_OP_NAND:
   case W_IEEE_1164_NAND:
      return rtlil_not(m, rtlil_binop(m, "$and", a, b, width, false, false));
   case W_OP_NOR:
   case W_IEEE_1164_NOR:
      return rtlil_not(m, rtlil_binop(m, "$or", a, b, width, false, false));
   default:
      fatal_at(tree_loc(t), "sorry, operator is not synthesizable for formal");
   }
}

static rtlil_sig_t vhdl_type_conv(rtlil_mod_t *m, tree_t t, synth_ctx_t *ctx)
{
   tree_t val = tree_value(t);
   type_t target = tree_type(t);
   rtlil_sig_t s = vhdl_synth(m, val, ctx);
   int width = vhdl_type_width(target);
   if (width <= 0)
      width = s.width;
   if (s.width != width) {
      bool sign = vhdl_type_signed(tree_type(val));
      s = sig_extend(m, s, width, sign);
   }
   return s;
}

static rtlil_sig_t vhdl_synth(rtlil_mod_t *m, tree_t t, synth_ctx_t *ctx)
{
   switch (tree_kind(t)) {
   case T_LITERAL:
      {
         if (tree_subkind(t) == L_REAL || tree_subkind(t) == L_PHYSICAL)
            fatal_at(tree_loc(t), "sorry, VHDL %s literal is not synthesizable "
                     "for formal",
                     tree_subkind(t) == L_REAL ? "real" : "physical");
         int width = vhdl_type_width(tree_type(t));
         int64_t val = tree_ival(t);
         if (width <= 64)
            return sig_from_value(m, width, (uint64_t)val);
         rtlil_sig_t s = rtlil_sig_const(m, width, 0);
         uint64_t u = (uint64_t)val;
         for (int i = 0; i < width && i < 64; i++)
            s.bits[i] = bit_const((u >> i) & 1 ? RTLIL_CONST_1
                                : RTLIL_CONST_0);
         for (int i = 64; i < width; i++)
            s.bits[i] = bit_const(val < 0 ? RTLIL_CONST_1 : RTLIL_CONST_0);
         return s;
      }
   case T_STRING:
      return vhdl_string(m, t);
   case T_REF:
      return vhdl_synth_ref(m, t, ctx);
   case T_FCALL:
   case T_PROT_FCALL:
      return vhdl_fcall(m, t, ctx);
   case T_ARRAY_REF:
      return vhdl_array_ref(m, t, ctx);
   case T_ARRAY_SLICE:
      return vhdl_array_slice(m, t, ctx);
   case T_RECORD_REF:
      {
         tree_t base = tree_value(t);
         type_t btype = type_base_recur(tree_type(base));
         int width = vhdl_type_width(tree_type(t));
         rtlil_sig_t bs = vhdl_synth(m, base, ctx);
         int nfields = (int)type_fields(btype);
         int offset = 0;
         bool found = false;
         for (int i = 0; i < nfields; i++) {
            tree_t f = type_field(btype, i);
            int fw = vhdl_type_width(tree_type(f));
            if (tree_ident(f) == tree_ident(t)) {
               found = true;
               break;
            }
            offset += fw;
         }
         if (!found)
            fatal_at(tree_loc(t), "sorry, record field not found is not "
                     "synthesizable for formal");
         // VHDL record fields are laid out with the first field in the LSBs
         return rtlil_sig_slice(m, bs, offset, width);
      }
   case T_AGGREGATE:
      return vhdl_aggregate(m, t, ctx);
   case T_TYPE_CONV:
   case T_QUALIFIED:
      return vhdl_type_conv(m, t, ctx);
   case T_ATTR_REF:
      if (tree_has_value(t))
         return vhdl_synth(m, tree_value(t), ctx);
      break;
   case T_PSL_FCALL:
      if (ctx->psl_fcall != NULL)
         return ctx->psl_fcall(ctx, tree_psl(t), tree_type(t));
      fatal_at(tree_loc(t), "sorry, PSL built-in function is not "
               "synthesizable without a PSL context");
   case T_COND_VALUE:
      {
         int n = (int)tree_conds(t);
         if (n == 0)
            fatal_at(tree_loc(t), "sorry, empty conditional expression is "
                     "not synthesizable for formal");
         tree_t last = tree_cond(t, n - 1);
         rtlil_sig_t res = vhdl_synth(m, tree_result(last), ctx);
         for (int i = n - 2; i >= 0; i--) {
            tree_t c = tree_cond(t, i);
            rtlil_sig_t cond = vhdl_synth(m, tree_value(c), ctx);
            cond = rtlil_sig_bool(m, cond);
            rtlil_sig_t val = vhdl_synth(m, tree_result(c), ctx);
            if (val.width != res.width)
               val = sig_extend(m, val, res.width, false);
            res = rtlil_mux(m, cond, val, res);
         }
         return res;
      }
   case T_COND_EXPR:
      fatal_at(tree_loc(t), "sorry, VHDL conditional expression is not "
               "synthesizable for formal");
   default:
      break;
   }

   fatal_at(tree_loc(t), "sorry, expression kind %s is not synthesizable "
            "for formal", tree_kind_str(tree_kind(t)));
}

rtlil_sig_t synth_vhdl_expr(rtlil_mod_t *m, tree_t expr, synth_ctx_t *ctx)
{
   synth_ctx_t *owned = NULL;
   if (ctx == NULL)
      ctx = owned = synth_ctx_new(m, NULL);
   assert(synth_ctx_module(ctx) == m);
   rtlil_sig_t s = vhdl_synth(m, expr, ctx);
   synth_ctx_free(owned);
   return s;
}
