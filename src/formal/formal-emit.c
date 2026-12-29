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

#include "formal/formal-emit.h"
#include "formal/psl-rtlil.h"
#include "formal/sva-nfa.h"

#include "common.h"
#include "diag.h"
#include "ident.h"
#include "lib.h"
#include "object.h"
#include "protect.h"
#include "synth/expr-synth.h"
#include "synth/rtlil.h"
#include "tree.h"
#include "type.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *simple_name(const char *name)
{
   const char *dot = strrchr(name, '.');
   return dot != NULL ? dot + 1 : name;
}

static char *uppercase_copy(const char *s)
{
   size_t len = strlen(s);
   char *copy = xmalloc(len + 1);
   for (size_t i = 0; i <= len; i++)
      copy[i] = toupper((unsigned char)s[i]);
   return copy;
}

typedef struct {
   const char *prefix;
   ident_t     found;
} arch_search_t;

static void arch_search_cb(lib_t lib, ident_t ident, int kind, void *ctx)
{
   arch_search_t *as = ctx;
   if (as->found != NULL || kind != T_ARCH)
      return;

   const char *s = istr(ident);
   size_t len = strlen(as->prefix);
   if (strncmp(s, as->prefix, len) == 0
       && (s[len] == '-' || s[len] == '\0'))
      as->found = ident;
}

static object_t *find_top_object(lib_t work, const char *top_name,
                                 ident_t *id_out)
{
   char *up = uppercase_copy(top_name);
   ident_t qual = ident_prefix(lib_name(work), ident_new(up), '.');
   free(up);

   object_t *obj = lib_get_generic(work, qual, NULL);
   if (obj == NULL) {
      ident_t exact = ident_prefix(lib_name(work), ident_new(top_name), '.');
      obj = lib_get_generic(work, exact, NULL);
      if (obj != NULL)
         qual = exact;
   }
   if (obj == NULL)
      fatal("formal synthesis: design unit '%s' is not analysed", top_name);

   *id_out = qual;
   return obj;
}

static tree_t find_architecture(lib_t work, ident_t top_ident)
{
   arch_search_t as = { .prefix = istr(top_ident), .found = NULL };
   lib_walk_index(work, arch_search_cb, &as);
   if (as.found == NULL)
      fatal("formal synthesis: no architecture found for '%s'",
            istr(top_ident));

   object_t *obj = lib_get_generic(work, as.found, NULL);
   if (obj == NULL)
      fatal("formal synthesis: architecture '%s' could not be loaded",
            istr(as.found));
   tree_t arch = tree_from_object(obj);
   if (arch == NULL || tree_kind(arch) != T_ARCH)
      fatal("formal synthesis: '%s' is not a VHDL architecture",
            istr(as.found));
   return arch;
}

static void connect_buf(rtlil_mod_t *m, rtlil_sig_t value, rtlil_wire_t *w)
{
   if (value.width != rtlil_wire_width(w))
      value = rtlil_sig_resize(m, value, rtlil_wire_width(w), false);
   rtlil_sig_t y = rtlil_sig_from_wire(m, w);
   rtlil_cell_t *c = rtlil_add_cell(m, "$buf", NULL);
   rtlil_cell_param_int(c, "WIDTH", value.width);
   rtlil_cell_connect(c, "A", value);
   rtlil_cell_connect(c, "Y", y);
}

static void emit_vlog_module(rtlil_mod_t *m, vlog_node_t mod)
{
   synth_ctx_t *ctx = synth_ctx_new(m, NULL);

   const int nports = vlog_ports(mod);
   for (int i = 0; i < nports; i++) {
      vlog_node_t p = vlog_port(mod, i);
      if (vlog_kind(p) == V_REF && vlog_has_ref(p))
         p = vlog_ref(p);

      int width = (int)synth_vlog_width(p);
      if (width <= 0)
         fatal_at(vlog_loc(p), "sorry, port '%s' has undefined width and is "
                  "not synthesizable for formal", istr(vlog_ident(p)));

      rtlil_port_dir_t dir;
      switch (vlog_subkind(p)) {
      case V_PORT_INPUT: dir = RTLIL_PORT_INPUT; break;
      case V_PORT_OUTPUT: dir = RTLIL_PORT_OUTPUT; break;
      case V_PORT_INOUT: dir = RTLIL_PORT_INOUT; break;
      default:
         fatal_at(vlog_loc(p), "sorry, port direction is not synthesizable "
                  "for formal");
      }
      rtlil_add_wire(m, istr(vlog_ident(p)), width, dir);
   }

   const int nstmts = vlog_stmts(mod);
   for (int i = 0; i < nstmts; i++) {
      vlog_node_t stmt = vlog_stmt(mod, i);
      switch (vlog_kind(stmt)) {
      case V_ASSIGN:
         {
            vlog_node_t target = vlog_target(stmt);
            if (vlog_kind(target) != V_REF)
               fatal_at(vlog_loc(stmt), "sorry, assignment to %s is not "
                        "synthesizable for formal",
                        vlog_kind_str(vlog_kind(target)));

            const char *name = istr(vlog_ident(target));
            rtlil_wire_t *w = rtlil_find_wire(m, name);
            int width = (int)synth_vlog_width(target);
            if (w == NULL)
               w = rtlil_add_wire(m, name, width, RTLIL_PORT_NONE);
            if (rtlil_wire_width(w) != width)
               fatal_at(vlog_loc(stmt), "sorry, width mismatch on assignment "
                        "to '%s'", name);

            rtlil_sig_t rhs = synth_vlog_expr_sized(m, vlog_value(stmt),
                                                     ctx, width);
            connect_buf(m, rhs, w);
         }
         break;
      default:
         fatal_at(vlog_loc(stmt), "sorry, module statement kind %s is not "
                  "synthesizable for formal",
                  vlog_kind_str(vlog_kind(stmt)));
      }
   }

   synth_ctx_free(ctx);
}

static tree_t find_port_entity(tree_t arch)
{
   tree_t ent = tree_primary(arch);
   if (ent != NULL && tree_kind(ent) == T_ENTITY)
      return ent;
   return arch;
}

static void emit_vhdl_stmt(rtlil_mod_t *m, synth_ctx_t *ctx, tree_t stmt)
{
   switch (tree_kind(stmt)) {
   case T_CONCURRENT:
      if (tree_stmts(stmt) > 0)
         emit_vhdl_stmt(m, ctx, tree_stmt(stmt, 0));
      break;
   case T_PROCESS:
      if (tree_decls(stmt) > 0)
         fatal_at(tree_loc(stmt), "sorry, process local declarations are not "
                  "synthesizable for formal");
      for (int i = 0; i < (int)tree_stmts(stmt); i++)
         emit_vhdl_stmt(m, ctx, tree_stmt(stmt, i));
      break;
   case T_SIGNAL_ASSIGN:
      {
         tree_t target = tree_target(stmt);
         if (tree_kind(target) != T_REF)
            fatal_at(tree_loc(stmt), "sorry, VHDL assignment to %s is not "
                     "synthesizable for formal",
                     tree_kind_str(tree_kind(target)));

         const char *name = simple_name(istr(tree_ident(target)));
         rtlil_wire_t *w = rtlil_find_wire(m, name);
         if (w == NULL) {
            int width = synth_vhdl_type_width(tree_type(target));
            if (width <= 0)
               fatal_at(tree_loc(stmt), "sorry, signal '%s' has unconstrained "
                        "or zero width and is not synthesizable for formal",
                        name);
            w = rtlil_add_wire(m, name, width, RTLIL_PORT_NONE);
         }

         if (tree_waveforms(stmt) != 1)
            fatal_at(tree_loc(stmt), "sorry, assignment with %d waveforms is "
                     "not synthesizable for formal", tree_waveforms(stmt));

         tree_t wave = tree_waveform(stmt, 0);
         if (tree_has_delay(wave))
            fatal_at(tree_loc(stmt), "sorry, delayed assignment is not "
                     "synthesizable for formal");

         rtlil_sig_t rhs = synth_vhdl_expr(m, tree_value(wave), ctx);
         connect_buf(m, rhs, w);
      }
      break;
   case T_WAIT:
      // Sensitivity wait of a combinational process
      break;
   case T_COND_ASSIGN:
      fatal_at(tree_loc(stmt), "sorry, conditional signal assignment is "
               "not synthesizable for formal");
   default:
      fatal_at(tree_loc(stmt), "sorry, concurrent statement kind %s is "
               "not synthesizable for formal",
               tree_kind_str(tree_kind(stmt)));
   }
}

static void emit_vhdl_arch(rtlil_mod_t *m, tree_t arch)
{
   synth_ctx_t *ctx = synth_ctx_new(m, NULL);

   tree_t ent = find_port_entity(arch);
   const int nports = tree_ports(ent);
   for (int i = 0; i < nports; i++) {
      tree_t p = tree_port(ent, i);
      int width = synth_vhdl_type_width(tree_type(p));
      if (width <= 0)
         fatal_at(tree_loc(p), "sorry, port '%s' has unconstrained or zero "
                  "width and is not synthesizable for formal",
                  istr(tree_ident(p)));
      rtlil_port_dir_t dir;
      switch (tree_subkind(p)) {
      case PORT_IN: dir = RTLIL_PORT_INPUT; break;
      case PORT_OUT:
      case PORT_BUFFER: dir = RTLIL_PORT_OUTPUT; break;
      case PORT_INOUT: dir = RTLIL_PORT_INOUT; break;
      default:
         fatal_at(tree_loc(p), "sorry, VHDL port mode is not synthesizable "
                  "for formal");
      }
      rtlil_add_wire(m, simple_name(istr(tree_ident(p))), width, dir);
   }

   const int nstmts = tree_stmts(arch);
   for (int i = 0; i < nstmts; i++)
      emit_vhdl_stmt(m, ctx, tree_stmt(arch, i));

   synth_ctx_free(ctx);
}

static const loc_t *formal_tree_protect_loc(tree_t t)
{
   if (t == NULL)
      return NULL;
   if (tree_kind(t) == T_VERILOG) {
      const loc_t *vl = vlog_unit_protect_loc(tree_vlog(t));
      if (vl != NULL)
         return vl;
   }
   const loc_t *loc = tree_loc(t);
   if (loc_is_protected(loc))
      return loc;
   switch (tree_kind(t)) {
   case T_ARCH:
   case T_ENTITY:
   case T_PACKAGE:
   case T_PACK_BODY:
      {
         if (tree_kind(t) == T_ENTITY || tree_kind(t) == T_PACKAGE) {
            const int ng = tree_generics(t);
            for (int i = 0; i < ng; i++) {
               loc = tree_loc(tree_generic(t, i));
               if (loc_is_protected(loc))
                  return loc;
            }
         }
         if (tree_kind(t) == T_ENTITY) {
            const int np = tree_ports(t);
            for (int i = 0; i < np; i++) {
               loc = tree_loc(tree_port(t, i));
               if (loc_is_protected(loc))
                  return loc;
            }
         }
         const int nd = tree_decls(t);
         for (int i = 0; i < nd; i++) {
            loc = formal_tree_protect_loc(tree_decl(t, i));
            if (loc != NULL)
               return loc;
         }
         if (tree_kind(t) == T_ARCH) {
            const int ns = tree_stmts(t);
            for (int i = 0; i < ns; i++) {
               tree_t s = tree_stmt(t, i);
               if (tree_kind(s) == T_BLOCK)
                  continue;
               loc = tree_loc(s);
               if (loc_is_protected(loc))
                  return loc;
            }
         }
      }
      break;
   default:
      break;
   }
   return NULL;
}

int formal_emit_rtlil(const char *out_path, const char *top_name)
{
   if (top_name == NULL || top_name[0] == '\0')
      fatal("formal synthesis: missing top-level design unit name");

   make_scratch_arena();

   lib_t work = lib_work();
   ident_t top_id;
   object_t *obj = find_top_object(work, top_name, &top_id);

   rtlil_design_t *d = rtlil_design_new();

   vlog_node_t vmod = vlog_from_object(obj);
   if (vmod != NULL) {
      if (vlog_unit_protect_loc(vmod) != NULL)
         fatal("cannot export protected design unit %s", top_name);
      if (vlog_kind(vmod) != V_MODULE)
         fatal("formal synthesis: '%s' is not a SystemVerilog module",
               top_name);
      if (formal_sva_present(vmod)) {
         char modname[512];
         snprintf(modname, sizeof(modname), "%s_formal", top_name);
         rtlil_mod_t *fm = rtlil_add_module(d, modname);
         synth_ctx_t *fctx = synth_ctx_new(fm, NULL);
         const int nports = vlog_ports(vmod);
         for (int i = 0; i < nports; i++) {
            vlog_node_t p = vlog_port(vmod, i);
            if (vlog_kind(p) == V_REF && vlog_has_ref(p))
               p = vlog_ref(p);
            if (vlog_subkind(p) == V_PORT_INPUT
                || vlog_subkind(p) == V_PORT_INOUT) {
               int width = (int)synth_vlog_width(p);
               if (width > 0)
                  synth_ctx_input_sv(fctx, istr(vlog_ident(p)), NULL, width);
            }
         }
         formal_sva_emit(fm, fctx, vmod);
         synth_ctx_free(fctx);
      }
      else {
         rtlil_mod_t *m = rtlil_add_module(d, top_name);
         emit_vlog_module(m, vmod);
      }
   }
   else {
      tree_t unit = tree_from_object(obj);
      if (unit == NULL)
         fatal("formal synthesis: unsupported design unit '%s'", top_name);
      if (formal_tree_protect_loc(unit) != NULL)
         fatal("cannot export protected design unit %s", top_name);

      tree_t arch;
      if (tree_kind(unit) == T_ARCH)
         arch = unit;
      else if (tree_kind(unit) == T_ENTITY)
         arch = find_architecture(work, top_id);
      else
         fatal("formal synthesis: design unit '%s' is a %s, not an entity "
               "or module", top_name, tree_kind_str(tree_kind(unit)));
      if (formal_tree_protect_loc(arch) != NULL)
         fatal("cannot export protected design unit %s", top_name);

      if (formal_psl_present(arch)) {
         // A PSL monitor is a standalone module tapping the DUT signals
         char modname[512];
         snprintf(modname, sizeof(modname), "%s_formal", top_name);
         rtlil_mod_t *fm = rtlil_add_module(d, modname);
         // Create every DUT input port so the monitor has the same interface
         // as the design unit even when a port is not referenced.
         tree_t ent = find_port_entity(arch);
         for (int i = 0; i < (int)tree_ports(ent); i++) {
            tree_t p = tree_port(ent, i);
            if (tree_subkind(p) == PORT_IN || tree_subkind(p) == PORT_INOUT) {
               int width = synth_vhdl_type_width(tree_type(p));
               if (width > 0)
                  rtlil_add_wire(fm, simple_name(istr(tree_ident(p))),
                                 width, RTLIL_PORT_INPUT);
            }
         }
         synth_ctx_t *fctx = synth_ctx_new(fm, NULL);
         formal_psl_emit(fm, fctx, arch);
         synth_ctx_free(fctx);
      }
      else {
         rtlil_mod_t *m = rtlil_add_module(d, top_name);
         emit_vhdl_arch(m, arch);
      }
   }

   FILE *out = stdout;
   bool close = false;
   if (out_path != NULL && strcmp(out_path, "-") != 0) {
      out = fopen(out_path, "w");
      if (out == NULL)
         fatal("formal synthesis: cannot open '%s' for writing", out_path);
      close = true;
   }

   rtlil_write(d, out);

   if (close)
      fclose(out);

   rtlil_design_free(d);
   discard_global_arena();
   return 0;
}

typedef struct {
   const char   *name;
   int           width;
   rtlil_port_dir_t dir;
} sv_wrap_port_t;

static char *formal_loc_string(const loc_t *loc)
{
   if (loc == NULL || loc_invalid_p(loc))
      return NULL;
   const char *file = loc_file_str(loc);
   if (file != NULL)
      return xasprintf("%s:%u", file, loc->first_line);
   else
      return xasprintf("%u", loc->first_line);
}

static const char *sv_dir_str(rtlil_port_dir_t dir)
{
   switch (dir) {
   case RTLIL_PORT_INPUT: return "input";
   case RTLIL_PORT_OUTPUT: return "output";
   case RTLIL_PORT_INOUT: return "inout";
   default: return "input";
   }
}

static int build_formal_monitor(rtlil_design_t *d, const char *top_name,
                                vlog_node_t *vmod_out, tree_t *arch_out,
                                bool *is_vhdl)
{
   lib_t work = lib_work();
   ident_t top_id;
   object_t *obj = find_top_object(work, top_name, &top_id);
   vlog_node_t vmod = vlog_from_object(obj);
   *vmod_out = NULL;
   *arch_out = NULL;
   *is_vhdl = false;

   if (vmod != NULL) {
      if (vlog_unit_protect_loc(vmod) != NULL)
         fatal("cannot export protected design unit %s", top_name);
      if (vlog_kind(vmod) != V_MODULE)
         fatal("formal synthesis: '%s' is not a SystemVerilog module",
               top_name);
      if (!formal_sva_present(vmod))
         fatal("formal synthesis: no concurrent SVA found in module '%s'",
               top_name);
      *vmod_out = vmod;
      char modname[512];
      snprintf(modname, sizeof(modname), "%s_formal", top_name);
      rtlil_mod_t *fm = rtlil_add_module(d, modname);
      synth_ctx_t *fctx = synth_ctx_new(fm, NULL);
      const int nports = vlog_ports(vmod);
      for (int i = 0; i < nports; i++) {
         vlog_node_t p = vlog_port(vmod, i);
         if (vlog_kind(p) == V_REF && vlog_has_ref(p))
            p = vlog_ref(p);
         if (vlog_subkind(p) == V_PORT_INPUT
             || vlog_subkind(p) == V_PORT_INOUT) {
            int width = (int)synth_vlog_width(p);
            if (width > 0)
               synth_ctx_input_sv(fctx, istr(vlog_ident(p)), NULL, width);
         }
      }
      formal_sva_emit(fm, fctx, vmod);
      synth_ctx_free(fctx);
      return 1;
   }

   tree_t unit = tree_from_object(obj);
   if (unit == NULL)
      fatal("formal synthesis: unsupported design unit '%s'", top_name);
   if (formal_tree_protect_loc(unit) != NULL)
      fatal("cannot export protected design unit %s", top_name);
   tree_t arch;
   if (tree_kind(unit) == T_ARCH)
      arch = unit;
   else if (tree_kind(unit) == T_ENTITY)
      arch = find_architecture(work, top_id);
   else
      fatal("formal synthesis: design unit '%s' is a %s, not an entity "
            "or module", top_name, tree_kind_str(tree_kind(unit)));
   if (formal_tree_protect_loc(arch) != NULL)
      fatal("cannot export protected design unit %s", top_name);
   if (!formal_psl_present(arch))
      fatal("formal synthesis: no PSL directives found in architecture '%s'",
            top_name);
   *arch_out = arch;
   *is_vhdl = true;
   char modname[512];
   snprintf(modname, sizeof(modname), "%s_formal", top_name);
   rtlil_mod_t *fm = rtlil_add_module(d, modname);
   tree_t ent = find_port_entity(arch);
   for (int i = 0; i < (int)tree_ports(ent); i++) {
      tree_t p = tree_port(ent, i);
      if (tree_subkind(p) == PORT_IN || tree_subkind(p) == PORT_INOUT) {
         int width = synth_vhdl_type_width(tree_type(p));
         if (width > 0)
            rtlil_add_wire(fm, simple_name(istr(tree_ident(p))),
                           width, RTLIL_PORT_INPUT);
      }
   }
   synth_ctx_t *fctx = synth_ctx_new(fm, NULL);
   formal_psl_emit(fm, fctx, arch);
   synth_ctx_free(fctx);
   return 1;
}

int formal_emit_sv(const char *out_path, const char *top_name)
{
   if (top_name == NULL || top_name[0] == '\0')
      fatal("formal synthesis: missing top-level design unit name");

   make_scratch_arena();

   rtlil_design_t *d = rtlil_design_new();
   vlog_node_t vmod = NULL;
   tree_t arch = NULL;
   bool is_vhdl = false;
   build_formal_monitor(d, top_name, &vmod, &arch, &is_vhdl);

   char monname[512];
   snprintf(monname, sizeof(monname), "%s_formal", top_name);
   rtlil_mod_t *mon = rtlil_find_module(d, monname);
   if (mon == NULL)
      fatal("formal synthesis: monitor module was not emitted");

   if (vmod != NULL) {
      const loc_t *top_loc = vlog_loc(vmod);
      FILE *out = stdout;
      bool close = false;
      if (out_path != NULL && strcmp(out_path, "-") != 0) {
         out = fopen(out_path, "w");
         if (out == NULL)
            fatal("formal synthesis: cannot open '%s' for writing", out_path);
         close = true;
      }
      char *locstr = formal_loc_string(top_loc);
      if (locstr != NULL)
         fprintf(out, "// Formal bind for %s at %s\n", top_name, locstr);
      else
         fprintf(out, "// Formal bind for %s\n", top_name);
      free(locstr);
      fprintf(out, "// Monitor module: %s\n", monname);
      char *topfmt = synth_sv_ident_fmt(top_name);
      char *monfmt = synth_sv_ident_fmt(monname);
      fprintf(out, "bind %s %s u_formal (\n", topfmt, monfmt);
      free(topfmt);
      free(monfmt);
      int nmon = rtlil_wire_count(mon);
      int total = 0;
      for (int i = 0; i < nmon; i++) {
         rtlil_wire_t *w = rtlil_wire_at(mon, i);
         if (rtlil_wire_dir(w) == RTLIL_PORT_INPUT
             || rtlil_wire_dir(w) == RTLIL_PORT_OUTPUT)
            total++;
      }
      int nconn = 0;
      for (int i = 0; i < nmon; i++) {
         rtlil_wire_t *w = rtlil_wire_at(mon, i);
         rtlil_port_dir_t dir = rtlil_wire_dir(w);
         if (dir != RTLIL_PORT_INPUT && dir != RTLIL_PORT_OUTPUT)
            continue;
         const char *name = rtlil_wire_name(w);
         if (dir == RTLIL_PORT_INPUT) {
            char *pfmt = synth_sv_ident_fmt(name);
            const char *bexpr = rtlil_wire_bind_expr(w);
            char *bfmt = bexpr != NULL ? NULL : synth_sv_ident_fmt(name);
            fprintf(out, "  .%s(%s)%s\n", pfmt,
                    bexpr != NULL ? bexpr : bfmt,
                    ++nconn < total ? "," : "");
            free(pfmt);
            free(bfmt);
         }
         else {
            char *pfmt = synth_sv_ident_fmt(name);
            fprintf(out, "  .%s()%s\n", pfmt,
                    ++nconn < total ? "," : "");
            free(pfmt);
         }
      }
      fprintf(out, ");\n");
      if (close)
         fclose(out);
      rtlil_design_free(d);
      discard_global_arena();
      return 0;
   }

   const loc_t *top_loc = tree_loc(arch);
   tree_t ent = find_port_entity(arch);
   int ent_nports = (int)tree_ports(ent);
   int nmon = rtlil_wire_count(mon);
   sv_wrap_port_t *ports = xmalloc_array(ent_nports + nmon + 1,
                                         sizeof(sv_wrap_port_t));
   int nports = 0;

   for (int i = 0; i < ent_nports; i++) {
      tree_t p = tree_port(ent, i);
      rtlil_port_dir_t dir = RTLIL_PORT_INPUT;
      switch (tree_subkind(p)) {
      case PORT_IN: dir = RTLIL_PORT_INPUT; break;
      case PORT_OUT:
      case PORT_BUFFER: dir = RTLIL_PORT_OUTPUT; break;
      case PORT_INOUT: dir = RTLIL_PORT_INOUT; break;
      default: break;
      }
      int width = synth_vhdl_type_width(tree_type(p));
      if (width <= 0)
         fatal_at(tree_loc(p), "sorry, port '%s' has unconstrained or zero "
                  "width and is not synthesizable for formal",
                  istr(tree_ident(p)));
      ports[nports++] = (sv_wrap_port_t){
         .name = simple_name(istr(tree_ident(p))),
         .width = width, .dir = dir,
      };
   }

   // Monitor output ports are exposed on the wrapper as well.
   for (int i = 0; i < nmon; i++) {
      rtlil_wire_t *w = rtlil_wire_at(mon, i);
      if (rtlil_wire_dir(w) == RTLIL_PORT_OUTPUT)
         ports[nports++] = (sv_wrap_port_t){
            .name = rtlil_wire_name(w),
            .width = rtlil_wire_width(w),
            .dir = RTLIL_PORT_OUTPUT,
         };
   }

   FILE *out = stdout;
   bool close = false;
   if (out_path != NULL && strcmp(out_path, "-") != 0) {
      out = fopen(out_path, "w");
      if (out == NULL)
         fatal("formal synthesis: cannot open '%s' for writing", out_path);
      close = true;
   }

   char *locstr = formal_loc_string(top_loc);
   if (locstr != NULL)
      fprintf(out, "// Formal wrapper for %s at %s\n", top_name, locstr);
   else
      fprintf(out, "// Formal wrapper for %s\n", top_name);
   fprintf(out, "// Monitor module: %s\n", monname);
   free(locstr);
   char *wrapname = xasprintf("%s_formal_wrap", top_name);
   char *wrapfmt = synth_sv_ident_fmt(wrapname);
   char *topfmt = synth_sv_ident_fmt(top_name);
   char *monfmt = synth_sv_ident_fmt(monname);
   fprintf(out, "module %s (\n", wrapfmt);
   for (int i = 0; i < nports; i++) {
      sv_wrap_port_t *p = &ports[i];
      char *pfmt = synth_sv_ident_fmt(p->name);
      fprintf(out, "  %s wire", sv_dir_str(p->dir));
      if (p->width > 1)
         fprintf(out, " [%d:0]", p->width - 1);
      fprintf(out, " %s%s\n", pfmt, i + 1 < nports ? "," : "");
      free(pfmt);
   }
   fprintf(out, ");\n");

   // Instantiate the DUT.
   fprintf(out, "  %s u_dut (\n", topfmt);
   for (int i = 0; i < ent_nports; i++) {
      tree_t p = tree_port(ent, i);
      const char *name = simple_name(istr(tree_ident(p)));
      char *pfmt = synth_sv_ident_fmt(name);
      fprintf(out, "    .%s(%s)%s\n", pfmt, pfmt,
              i + 1 < ent_nports ? "," : "");
      free(pfmt);
   }
   fprintf(out, "  );\n");

   // Instantiate the monitor; internal signals are tapped hierarchically.
   fprintf(out, "  %s u_mon (\n", monfmt);
   int nconn = 0;
   int total_mon_ports = 0;
   for (int i = 0; i < nmon; i++) {
      rtlil_wire_t *w = rtlil_wire_at(mon, i);
      if (rtlil_wire_dir(w) == RTLIL_PORT_INPUT
          || rtlil_wire_dir(w) == RTLIL_PORT_OUTPUT)
         total_mon_ports++;
   }
   for (int i = 0; i < nmon; i++) {
      rtlil_wire_t *w = rtlil_wire_at(mon, i);
      rtlil_port_dir_t dir = rtlil_wire_dir(w);
      if (dir != RTLIL_PORT_INPUT && dir != RTLIL_PORT_OUTPUT)
         continue;
      const char *name = rtlil_wire_name(w);
      char *pfmt = synth_sv_ident_fmt(name);
      char *efmt = NULL;
      if (dir == RTLIL_PORT_INPUT) {
         bool is_dut_port = false;
         for (int k = 0; k < nports; k++) {
            if (strcmp(ports[k].name, name) == 0) {
               is_dut_port = true;
               break;
            }
         }
         if (!is_dut_port) {
            char *sigfmt = synth_sv_ident_fmt(name);
            efmt = xasprintf("u_dut.%s", sigfmt);
            free(sigfmt);
         }
      }
      fprintf(out, "    .%s(%s)%s\n", pfmt, efmt != NULL ? efmt : pfmt,
              ++nconn < total_mon_ports ? "," : "");
      free(pfmt);
      free(efmt);
   }
   fprintf(out, "  );\n");
   fprintf(out, "endmodule\n");
   free(wrapname);
   free(wrapfmt);
   free(topfmt);
   free(monfmt);

   if (close)
      fclose(out);

   free(ports);
   rtlil_design_free(d);
   discard_global_arena();
   return 0;
}
