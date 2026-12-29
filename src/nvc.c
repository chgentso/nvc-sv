//
//  Copyright (C) 2011-2026  Nick Gasson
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
#include "access.h"
#include "common.h"
#include "cov/cov-api.h"
#include "diag.h"
#include "formal/formal-emit.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit-cache.h"
#include "jit/jit-dpi.h"
#include "jit/jit-priv.h"
#include "jit/jit.h"
#include "lib.h"
#include "lint.h"
#include "parse.h"
#include "lower.h"
#include "conn.h"
#include "netlist.h"
#include "mir/mir-persist.h"
#include "mir/mir-unit.h"
#include "option.h"
#include "phase.h"
#include "printf.h"
#include "protect.h"
#include "rt/assert.h"
#include "rt/defs.h"
#include "rt/model.h"
#include "rt/mspace.h"
#include "rt/prof.h"
#include "rt/rorder.h"
#include "rt/status.h"
#include "rt/wave.h"
#include "svcore/core-ir.h"
#include "svsim/svsim-plan.h"
#include "scan.h"
#include "scandeps.h"
#include "sdf/sdf-annot.h"
#include "sdf/sdf-phase.h"
#include "svsim/svsim-lower.h"
#include "svsim/svsim-auto.h"
#include "tcl/tcl-shell.h"
#include "thread.h"
#include "vhpi/vhpi-model.h"
#include "vhdl/vhdl-island-lower.h"
#include "vhdl/vhdl-phase.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-phase.h"
#include "vlog/vlog-sparse.h"
#include "vlog/vlog-util.h"
#include "vpi/vpi-model.h"

#include <getopt.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <assert.h>
#include <sys/types.h>
#include <limits.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>

#if HAVE_GIT_SHA
#include "gitsha.h"
#define GIT_SHA_ONLY(x) x
#else
#define GIT_SHA_ONLY(x)
#endif

typedef struct {
   jit_t           *jit;
   unit_registry_t *registry;
   mir_context_t   *mir;
   bool             user_set_std;
   vhpi_context_t  *vhpi;
   vpi_context_t   *vpi;
   const char      *plugins;
   rt_model_t      *model;
   cover_data_t    *cover;
   ident_t          top_level;
   const char      *top_level_arg;
   lib_t            work;
   bool             scan;
   unsigned         scan_errors;
} cmd_state_t;

static void fatal_not_elaborated(cmd_state_t *state)
{
   diag_t *d = diag_new(DIAG_FATAL, NULL);
   diag_printf(d, "%s not elaborated", istr(state->top_level));
   diag_hint(d, NULL, "elaborate it first with $bold$%s -e <top>$$, or "
             "analyse, elaborate and run in one command with "
             "$bold$%s -a <file> -e <top> -r$$", PACKAGE, PACKAGE);
   diag_emit(d);
   fatal_exit(EXIT_FAILURE);
}

const char copy_string[] =
   "Copyright (C) 2011-2026  Nick Gasson (nvc)\n"
   "Copyright (C) 2026  Christos Gentsos (nvc-sv)\n"
   "This program comes with ABSOLUTELY NO WARRANTY. This is free software, "
   "and\nyou are welcome to redistribute it under certain conditions. See "
   "the GNU\nGeneral Public Licence for details.";
#define VERSION_TAIL \
   GIT_SHA_ONLY(" (" GIT_SHA ")") \
   LLVM_ONLY(" (Using LLVM " LLVM_VERSION ")") DEBUG_ONLY(" [debug]")
const char version_string[] =
   "nvc-sv " NVC_SV_VERSION " (based on " PACKAGE_STRING ")" VERSION_TAIL;

// When started under the name of the upstream program, report the upstream
// version format so that tools which parse it keep working
static const char alias_version_string[] =
   PACKAGE_STRING " (nvc-sv " NVC_SV_VERSION ")" VERSION_TAIL;

static bool started_as_nvc(const char *argv0)
{
   const char *base = argv0;
   for (const char *p = argv0; *p; p++) {
      if (*p == '/' || *p == '\\')
         base = p + 1;
   }

#ifdef __MINGW32__
   // File names are not case sensitive on Windows: tools that search the
   // PATH may report nvc.EXE or NVC.exe
   return strcasecmp(base, "nvc") == 0 || strcasecmp(base, "nvc.exe") == 0;
#else
   return strcmp(base, "nvc") == 0 || strcmp(base, "nvc.exe") == 0;
#endif
}

static int process_command(int argc, char **argv, cmd_state_t *state);
static int parse_int(const char *str);
static size_t parse_size(const char *str);
static jit_t *get_jit(cmd_state_t *state);

static ident_t to_unit_name_in(const char *str, lib_t *lib)
{
   // A name may be qualified with the library containing the unit

   char *name LOCAL = xstrdup(str);
   *lib = lib_work();

   char *dot = strchr(name, '.');
   if (dot != NULL && dot != name && dot[1] != '\0'
       && (strchr(name, '(') == NULL || strchr(name, '(') > dot)) {
      *dot = '\0';
      for (char *p = name; *p; p++) {
         if (!isalnum_iso88591(*p) && (p == name || (*p != '_' && *p != '-')))
            fatal("'%s' is not a valid design unit name", str);
         *p = toupper_iso88591(*p);
      }

      *lib = lib_find(ident_new(name));
      if (*lib == NULL)
         fatal("library %s not found for design unit '%s'", name, str);

      memmove(name, dot + 1, strlen(dot + 1) + 1);
   }

   char *lparen = strchr(name, '(');
   if (lparen != NULL) {
      char *rparen = strrchr(lparen + 1, ')');
      if (rparen == NULL || rparen == lparen + 1 || rparen[1] != '\0')
         fatal("'%s' is not a valid design unit name", str);

      *lparen = '-';
      *rparen = '\0';
   }

   for (char *p = name; *p; p++) {
      if (!isalnum_iso88591(*p) && (p == name || (*p != '_' && *p != '-')))
         fatal("'%s' is not a valid design unit name", str);

      *p = toupper_iso88591(*p);
   }

   return ident_prefix(lib_name(*lib), ident_new(name), '.');
}

static ident_t to_unit_name(const char *str)
{
   lib_t lib;
   return to_unit_name_in(str, &lib);
}

static int scan_cmd(int start, int argc, char **argv)
{
   const char *commands[] = {
      "-a", "-e", "-r", "-c", "--dump", "--make", "--syntax", "--list",
      "--init", "--install", "--print-deps", "--do", "-i",
      "--cover-export", "--preprocess", "--cover-merge",
      "--cover-report", "--scan", "--netlist",
   };

   for (int i = start; i < argc; i++) {
      if (strncmp(argv[i], "--emit-formal-rtlil", 19) == 0
          && (argv[i][19] == '\0' || argv[i][19] == '='))
         return i;
      if (strncmp(argv[i], "--emit-formal-sv", 16) == 0
          && (argv[i][16] == '\0' || argv[i][16] == '='))
         return i;

      for (size_t j = 0; j < ARRAY_LEN(commands); j++) {
         if (commands[j][1] == '-') {
            if (strcmp(argv[i], commands[j]) == 0)
               return i;
         }
         else if (argv[i][0] == '-' && commands[j][1] == argv[i][1])
            return i;
      }
   }

   return argc;
}

static svsim_plan_t *access_plan_new(tree_t top);
static svsim_plan_t *access_plan_ready(svsim_plan_t *p);
static jit_t *get_jit(cmd_state_t *state);

static void ensure_model_for_run(cmd_state_t *state, tree_t top,
                                 cover_data_t *cover,
                                 svsim_plan_t *access_plan)
{
   if (state->model != NULL) {
      // A model that has been reset already (an earlier -i or --do) holds
      // the state of that run and cannot be reset a second time
      if (!model_was_reset(state->model)
          && (!mir_persist_has_elab_meta(state->mir)
              || mir_persist_fp_matches_context(state->mir, top, cover))) {
         mir_replay_svsim_plan(state->mir, access_plan);
         return;
      }

      model_free(state->model);
      if (jit_free(state->jit)) {
         unit_registry_free(state->registry);
         mir_context_free(state->mir);
      }

      vlog_lower_forget_context();
      vhdl_island_lower_forget();
      svcore_reset();
      if (state->vpi != NULL)
         vpi_context_forget_design(state->vpi);
      dpi_forget_design();

      state->mir      = mir_context_new();
      state->registry = unit_registry_new(state->mir);
      state->jit      = get_jit(state);
      state->model    = NULL;
   }

   state->model = model_new(state->jit, cover);
   vlog_set_fold_context(state->mir, state->jit);
   reheat(top, state->registry, state->mir, cover, state->model);
}

static void prepare_run_variant(cmd_state_t *state, tree_t top,
                                cover_data_t *cover)
{
   // The elaboration keeps the lowered design for a run with its options.
   // Run options the lowering depends on (--wave with the static engine,
   // NVC_2STATE, --load, --access, ...) used to mean that every such run
   // lowered the whole design again: the first one now lowers it the way
   // the elaboration does and keeps the result, which this run and the
   // later ones with the same options load.

   if (state->model != NULL)
      return;   // Elaborated by this command

   LOCAL_TEXT_BUF why = tb_new();
   const mir_probe_t probe = mir_persist_probe(lib_work(), top, cover, why);
   if (probe != MIR_PROBE_MISMATCH && probe != MIR_PROBE_DISABLED)
      return;

   const bool report = opt_get_int(OPT_RT_STATS) || opt_get_int(OPT_VERBOSE);
   if (probe == MIR_PROBE_DISABLED) {
      if (report)
         notef("the lowered design kept by the elaboration is not used: "
               "%s; the design is lowered again in this run", tb_get(why));
      return;
   }

   const uint64_t start = get_timestamp_us();

   rt_model_t *m = model_new(state->jit, cover);
   vlog_set_fold_context(state->mir, state->jit);

   reheat_lower_run_variant(top, state->registry, state->mir, cover, m);

   const bool kept = mir_persist_write_variant(lib_work(), top, state->mir);

   // As after an elaboration: the run starts from what was written.  The
   // statistics of this model are not those of the run.
   const int stats = opt_get_int(OPT_RT_STATS);
   opt_set_int(OPT_RT_STATS, 0);
   model_free(m);
   opt_set_int(OPT_RT_STATS, stats);
   if (jit_free(state->jit)) {
      unit_registry_free(state->registry);
      mir_context_free(state->mir);
   }

   vlog_lower_forget_context();
   vhdl_island_lower_forget();
   svcore_reset();
   if (state->vpi != NULL)
      vpi_context_forget_design(state->vpi);
   dpi_forget_design();

   state->mir      = mir_context_new();
   state->registry = unit_registry_new(state->mir);
   state->jit      = get_jit(state);

   if (report)
      notef("the lowered design kept by the elaboration is not used: %s; "
            "the design was lowered for the options of this run in %u ms%s",
            tb_get(why), (unsigned)((get_timestamp_us() - start) / 1000),
            kept ? " and is kept for later runs"
            : " (it could not be written to the library)");
}

static bool run_args_override_elab(int start, int argc, char **argv,
                                   cmd_state_t *state)
{
   if (state->plugins != NULL)
      return true;

   const char *env_acc = getenv("NVC_ACCESS");
   if (env_acc != NULL && *env_acc != '\0' && strcmp(env_acc, "auto") != 0)
      return true;

   const int end = scan_cmd(start, argc, argv);
   for (int i = start; i < end; i++) {
      const char *a = argv[i];
      if (strcmp(a, "--") == 0)
         break;

      if (strcmp(a, "--no-island-fast") == 0
          || strcmp(a, "--no-island-spec") == 0
          || strcmp(a, "--debug-stmts") == 0
          || strcmp(a, "-B") == 0
          || strcmp(a, "--load") == 0 || strncmp(a, "--load=", 7) == 0
          || strncmp(a, "-l", 2) == 0
          || strcmp(a, "--access-file") == 0
          || strncmp(a, "--access-file=", 14) == 0
          || strcmp(a, "--sparse-threshold") == 0
          || strncmp(a, "--sparse-threshold=", 19) == 0)
         return true;

      if ((opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_CORE
           || opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_AUTO)
          && (strcmp(a, "-w") == 0 || strncmp(a, "-w", 2) == 0
              || strcmp(a, "--wave") == 0 || strncmp(a, "--wave=", 7) == 0))
         return true;

      if (strncmp(a, "--access=", 9) == 0) {
         if (strcmp(a + 9, "auto") != 0)
            return true;
      }
      else if (strcmp(a, "--access") == 0 && i + 1 < end) {
         if (strcmp(argv[++i], "auto") != 0)
            return true;
      }
      else if (strncmp(a, "--threads=", 10) == 0) {
         if (atoi(a + 10) > 1)
            return true;
      }
      else if (strcmp(a, "--threads") == 0 && i + 1 < end) {
         if (atoi(argv[++i]) > 1)
            return true;
      }
   }
   return false;
}

static void preset_run_plusargs(int start, int argc, char **argv)
{
   // The elaboration runs the initialisation of instances and packages,
   // which a run in the same command keeps: the variable initialisers of
   // a Verilog design must see the plusargs of that run ($test$plusargs,
   // $value$plusargs) as with a separate -r
   static char **plusargs = NULL;

   const int end = scan_cmd(start, argc, argv);
   int nplusargs = 0;
   for (int i = start; i < end; i++) {
      if (argv[i][0] == '+')
         nplusargs++;
   }

   if (nplusargs == 0)
      return;

   plusargs = xrealloc_array(plusargs, nplusargs, sizeof(char *));
   for (int i = start, n = 0; i < end; i++) {
      if (argv[i][0] == '+')
         plusargs[n++] = argv[i];
   }

   vpi_set_plusargs(nplusargs, plusargs);
}

static void bad_option(const char *what, char **argv)
{
   if (optopt == 0)
      fatal("unrecognised %s option $bold$%s$$", what, argv[optind - 1]);
   else
      fatal("unrecognised %s option $bold$-%c$$", what, optopt);
}

static void missing_argument(const char *what, char **argv)
{
   fatal("%s option $bold$%s$$ requires an argument", what, argv[optind - 1]);
}

static void parse_pp_define(char *optarg)
{
   char *eq = strchr(optarg, '=');
   if (eq == NULL)
      pp_defines_add(optarg, "");
   else {
      *eq = '\0';
      pp_defines_add(optarg, eq + 1);
   }
}

enum {
   OPT_CLI_JIT_CACHE = 256,
   OPT_CLI_NO_JIT_CACHE,
   OPT_CLI_JIT_CACHE_DIR,
   OPT_CLI_RTL_ISLANDS,
   OPT_CLI_ISLAND_FAST,
   OPT_CLI_NO_ISLAND_FAST,
   OPT_CLI_ISLAND_SPEC,
   OPT_CLI_NO_ISLAND_SPEC,
   OPT_CLI_DUMP_ISLANDS,
   OPT_CLI_TWO_STATE,
   OPT_CLI_TWO_STATE_TIME0,
   OPT_CLI_NO_TWO_STATE_TIME0,
   OPT_CLI_NO_SPECIFY,
   OPT_CLI_NO_TIMING_CHECKS,
   OPT_CLI_STRICT_TIMING_CHECKS,
   OPT_CLI_DELAY,
   OPT_CLI_THREADS,
   OPT_CLI_REPORT_ORDER,
   OPT_CLI_SV_ENGINE,
   OPT_CLI_VHDL_ENGINE,
   OPT_CLI_ACCESS,
   OPT_CLI_ACCESS_FILE,
   OPT_CLI_ACCESS_REPORT,
   OPT_CLI_FAST_COMPILE,
   OPT_CLI_JIT_TIER2,
   OPT_CLI_STATUS_FILE,
   OPT_CLI_IEEE_WARN_LIMIT,
   OPT_CLI_DUMP_ARRAYS_BITS,
   OPT_CLI_SDF_RECORDS,
   OPT_CLI_DUMP_SDF_RECORDS,
   OPT_CLI_SDF_LOG,
   OPT_CLI_SDF_STRICT,
   OPT_CLI_NO_SDF,
   OPT_CLI_SPARSE_THRESHOLD,
   OPT_CLI_PROTECT_KEY,
   OPT_CLI_SV_STD,
   OPT_CLI_FORMAL_LV_SLOTS,
};

static void parse_sparse_threshold_option(const char *arg)
{
   const size_t val = strcmp(arg, "0") == 0 ? 0 : parse_size(arg);
   const char *env = getenv("NVC_SPARSE_THRESHOLD");
   if (env == NULL || *env == '\0')
      opt_set_size(OPT_SPARSE_THRESHOLD, val);
}

static void parse_rtl_islands_option(const char *arg)
{
   if (arg == NULL || strcasecmp(arg, "hier") == 0)
      opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
   else if (strcasecmp(arg, "module") == 0)
      opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_MODULE);
   else if (strcasecmp(arg, "off") == 0)
      opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_OFF);
   else
      fatal("invalid $bold$--rtl-islands$$ option '%s' "
            "(expected off, module, or hier)", arg);
}

static void parse_sv_engine_option(const char *arg)
{
   if (strcasecmp(arg, "fast") == 0)
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_FAST);
   else if (strcasecmp(arg, "islands") == 0)
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_ISLANDS);
   else if (strcasecmp(arg, "auto") == 0)
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_AUTO);
   else if (strcasecmp(arg, "core") == 0)
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_CORE);
   else
      fatal("invalid $bold$--sv-engine$$ option '%s' "
            "(expected islands, fast, auto, or core)", arg);
}

static void parse_vhdl_engine_option(const char *arg)
{
   if (strcasecmp(arg, "auto") == 0)
      opt_set_int(OPT_VHDL_ENGINE, VHDL_ENGINE_AUTO);
   else if (strcasecmp(arg, "core") == 0)
      opt_set_int(OPT_VHDL_ENGINE, VHDL_ENGINE_CORE);
   else if (strcasecmp(arg, "islands") == 0)
      opt_set_int(OPT_VHDL_ENGINE, VHDL_ENGINE_ISLANDS);
   else if (strcasecmp(arg, "off") == 0)
      opt_set_int(OPT_VHDL_ENGINE, VHDL_ENGINE_OFF);
   else
      fatal("invalid $bold$--vhdl-engine$$ option '%s' "
            "(expected auto, core, islands, or off)", arg);
}

static bool two_state_given = false;

static void parse_two_state_option(const char *arg)
{
   if (arg == NULL || strcasecmp(arg, "islands") == 0)
      opt_set_int(OPT_TWO_STATE, TWO_STATE_ISLANDS);
   else if (strcasecmp(arg, "off") == 0)
      opt_set_int(OPT_TWO_STATE, TWO_STATE_OFF);
   else if (strcasecmp(arg, "all") == 0)
      opt_set_int(OPT_TWO_STATE, TWO_STATE_ALL);
   else
      fatal("invalid $bold$--2state$$ option '%s' "
            "(expected off, islands, or all)", arg);
   two_state_given = true;
}

// The time-0 run of level-sensitive always blocks is on by default whenever
// the design is two-state, so only an explicit --2state-time0 without
// --2state is an error; --no-2state-time0 is always accepted
static bool two_state_time0_given = false;

static void set_two_state_time0(bool on)
{
   opt_set_int(OPT_TWO_STATE_TIME0, on);
   two_state_time0_given = on;
}

static void check_two_state_time0(void)
{
   if (two_state_time0_given
       && opt_get_int(OPT_TWO_STATE) == TWO_STATE_OFF)
      fatal("$bold$--2state-time0$$ requires $bold$--2state$$ (the design "
            "is simulated four-state)");
}

static void parse_threads_option(const char *arg)
{
   if (strcasecmp(arg, "auto") == 0) {
      opt_set_int(OPT_SIM_THREADS, MIN(8, MAX(1, (int)nvc_nprocs())));
      return;
   }

   char *eptr = NULL;
   const long val = strtol(arg, &eptr, 10);
   if (*arg == '\0' || *eptr != '\0' || val < 1 || val > MAX_THREADS)
      fatal("invalid $bold$--threads$$ option '%s' "
            "(expected 1..%d or auto)", arg, MAX_THREADS);
   opt_set_int(OPT_SIM_THREADS, (int)val);
}

static void parse_formal_lv_slots_option(const char *arg)
{
   char *eptr = NULL;
   const long val = strtol(arg, &eptr, 10);
   if (*arg == '\0' || *eptr != '\0' || val < 2 || val > 64)
      fatal("invalid $bold$--formal-lv-slots$$ option '%s' "
            "(expected 2..64)", arg);
   opt_set_int(OPT_FORMAL_LV_SLOTS, (int)val);
}

static void parse_jit_tier2_option(const char *arg)
{
   if (strcmp(arg, "off") == 0) {
      opt_set_int(OPT_JIT_TIER2, JIT_TIER2_OFF);
      return;
   }
   if (strcmp(arg, "auto") != 0 && strcmp(arg, "on") != 0)
      fatal("invalid $bold$--jit-tier2$$ option '%s' "
            "(expected auto, on, or off)", arg);

   if (opt_get_int(OPT_FAST_COMPILE)) {
      warnf("--jit-tier2=%s ignored with --fast-compile", arg);
      opt_set_int(OPT_JIT_TIER2, JIT_TIER2_OFF);
   }
   else if (strcmp(arg, "auto") == 0)
      opt_set_int(OPT_JIT_TIER2, JIT_TIER2_AUTO);
   else
      opt_set_int(OPT_JIT_TIER2, JIT_TIER2_ON);
}

static void enable_fast_compile_mode(void)
{
   opt_set_int(OPT_FAST_COMPILE, 1);
   opt_set_int(OPT_JIT_TIER2, JIT_TIER2_OFF);
   opt_set_int(OPT_JIT_REOPT_THRESHOLD, 0);
   opt_set_int(OPT_JIT_BEHAV_OPT, 0);
   opt_set_int(OPT_JIT_BEHAV_REOPT, 0);
}

static void parse_jit_cache_option(const char *arg, bool *want_clear)
{
   if (strcmp(arg, "on") == 0)
      opt_set_int(OPT_JIT_CACHE, 1);
   else if (strcmp(arg, "off") == 0)
      opt_set_int(OPT_JIT_CACHE, 0);
   else if (strcmp(arg, "clear") == 0)
      *want_clear = true;
   else
      fatal("invalid $bold$--jit-cache$$ option '%s' "
            "(expected on, off, or clear)", arg);
}

static bool parse_warn_option(char *optarg)
{
   if (strcmp(optarg, "error") == 0)
      return true;
   else {
      diag_t *d = diag_new(DIAG_FATAL, NULL);
      diag_printf(d, "invalid warning option '%s'", optarg);
      diag_hint(d, NULL, "valid options are: error");
      diag_emit(d);

      fatal_exit(EXIT_FAILURE);
   }
}

static bool is_sv_ident_start(unsigned char c)
{
   return isalpha_iso88591(c) || c == '_' || c == '$';
}

static bool is_sv_ident_char(unsigned char c)
{
   return isalnum_iso88591(c) || c == '_' || c == '$';
}

static bool match_nvc_dir(const char *buf, size_t len, size_t pos,
                          const char *dir, size_t dlen)
{
   if (pos + dlen > len || strncmp(buf + pos, dir, dlen) != 0)
      return false;
   if (pos + dlen == len)
      return true;
   const unsigned char next = buf[pos + dlen];
   return next == ' ' || next == '\t' || next == '\r' || next == '\n';
}

static size_t peek_skip_sv_ws(const char *buf, size_t len, size_t p)
{
   while (p < len) {
      if (isspace_iso88591((unsigned char)buf[p])) {
         p++;
         continue;
      }
      if (p + 1 < len && buf[p] == '/' && buf[p + 1] == '/') {
         while (p < len && buf[p] != '\n')
            p++;
         continue;
      }
      if (p + 1 < len && buf[p] == '/' && buf[p + 1] == '*') {
         p += 2;
         while (p + 1 < len && !(buf[p] == '*' && buf[p + 1] == '/'))
            p++;
         p = (p + 2 <= len) ? p + 2 : len;
         continue;
      }
      if (buf[p] == '`'
          && (match_nvc_dir(buf, len, p, "`__nvc_push", 11)
              || match_nvc_dir(buf, len, p, "`__nvc_pop", 10)
              || match_nvc_dir(buf, len, p, "`__nvc_protect_push", 19)
              || match_nvc_dir(buf, len, p, "`__nvc_protect_pop", 18))) {
         while (p < len && buf[p] != '\n')
            p++;
         continue;
      }
      break;
   }
   return p;
}

typedef struct {
   size_t start, end;
   bool   is_protect;
   size_t lineno;
} vlog_dir_frame_t;

typedef struct {
   unsigned          file_idx;
   ident_t           name;
   size_t            start, end;
   size_t            lineno;
   size_t            ts_start, ts_end;
   bool              has_ts;
   unsigned          start_depth, end_depth;
   vlog_dir_frame_t *dirs;
   unsigned          ndirs;
   A(ident_t)        deps;
} vlog_pkg_span_t;

typedef struct {
   unsigned file_idx;
   size_t   offset;
   ident_t  pkg_name;
} vlog_pkg_ref_t;

typedef A(vlog_pkg_span_t) vlog_pkg_span_list_t;
typedef A(vlog_pkg_ref_t) vlog_pkg_ref_list_t;
typedef A(unsigned) vlog_uint_list_t;

static void vlog_scan_packages(unsigned file_idx, const char *buf, size_t len,
                               vlog_pkg_span_list_t *pkgs, hash_t *pkg_map,
                               vlog_pkg_ref_list_t *ext_refs)
{
   A(vlog_dir_frame_t) dirs = AINIT;
   size_t root_lineno = 0;
   size_t ts_start = 0, ts_end = 0;
   bool has_ts = false;

   char prev_ch = '\0';
   bool prev_scope = false;
   bool in_pkg = false;

   for (size_t i = 0; i < len; ) {
      const char ch = buf[i];
      if (ch == '\n') {
         if (dirs.count > 0)
            dirs.items[dirs.count - 1].lineno++;
         else
            root_lineno++;
         i++;
         continue;
      }
      if (isspace_iso88591((unsigned char)ch)) {
         i++;
         continue;
      }
      if (i + 1 < len && ch == '/' && buf[i + 1] == '/') {
         while (i < len && buf[i] != '\n')
            i++;
         continue;
      }
      if (i + 1 < len && ch == '/' && buf[i + 1] == '*') {
         i += 2;
         while (i + 1 < len && !(buf[i] == '*' && buf[i + 1] == '/')) {
            if (buf[i] == '\n') {
               if (dirs.count > 0)
                  dirs.items[dirs.count - 1].lineno++;
               else
                  root_lineno++;
            }
            i++;
         }
         i = (i + 2 <= len) ? i + 2 : len;
         continue;
      }
      if (ch == '"') {
         i++;
         while (i < len && buf[i] != '"') {
            if (buf[i] == '\\' && i + 1 < len) {
               if (buf[i + 1] == '\n') {
                  if (dirs.count > 0)
                     dirs.items[dirs.count - 1].lineno++;
                  else
                     root_lineno++;
               }
               i += 2;
            }
            else {
               if (buf[i] == '\n') {
                  if (dirs.count > 0)
                     dirs.items[dirs.count - 1].lineno++;
                  else
                     root_lineno++;
               }
               i++;
            }
         }
         if (i < len)
            i++;
         prev_ch = '"';
         prev_scope = false;
         continue;
      }
      if (ch == '\\') {
         i++;
         while (i < len && !isspace_iso88591((unsigned char)buf[i]))
            i++;
         prev_ch = 'I';
         prev_scope = false;
         continue;
      }
      if (ch == '`') {
         const bool is_push = match_nvc_dir(buf, len, i, "`__nvc_push", 11);
         const bool is_ppush =
            !is_push && match_nvc_dir(buf, len, i, "`__nvc_protect_push", 19);
         if (is_push || is_ppush) {
            size_t eol = i;
            while (eol < len && buf[eol] != '\n')
               eol++;
            APUSH(dirs, ((vlog_dir_frame_t){
               .start      = i,
               .end        = eol,
               .is_protect = is_ppush,
               .lineno     = 0,
            }));
            i = (eol < len) ? eol + 1 : len;
            continue;
         }
         if (match_nvc_dir(buf, len, i, "`__nvc_pop", 10)
             || match_nvc_dir(buf, len, i, "`__nvc_protect_pop", 18)) {
            size_t eol = i;
            while (eol < len && buf[eol] != '\n')
               eol++;
            if (dirs.count > 0)
               APOP(dirs);
            i = (eol < len) ? eol + 1 : len;
            continue;
         }
         if (match_nvc_dir(buf, len, i, "`timescale", 10)) {
            size_t eol = i;
            while (eol < len && buf[eol] != '\n')
               eol++;
            ts_start = i;
            ts_end = eol;
            has_ts = true;
            i = eol;
            continue;
         }
         i++;
         while (i < len && is_sv_ident_char((unsigned char)buf[i]))
            i++;
         continue;
      }
      if (!is_sv_ident_start((unsigned char)ch)) {
         if (ch == ':' && i + 1 < len && buf[i + 1] == ':') {
            prev_ch = ':';
            prev_scope = true;
            i += 2;
         }
         else {
            prev_ch = ch;
            prev_scope = false;
            i++;
         }
         continue;
      }

      const size_t wstart = i;
      while (i < len && is_sv_ident_char((unsigned char)buf[i]))
         i++;
      const size_t wlen = i - wstart;

      if (!in_pkg && prev_ch != '.' && !prev_scope
          && wlen == 7 && strncmp(buf + wstart, "package", 7) == 0) {
         // Confirm 'package [automatic|static] <name> ;'
         size_t p = peek_skip_sv_ws(buf, len, i);
         if (p < len && is_sv_ident_start((unsigned char)buf[p])) {
            size_t nstart = p;
            while (p < len && is_sv_ident_char((unsigned char)buf[p]))
               p++;
            size_t nlen = p - nstart;
            if ((nlen == 9 && strncmp(buf + nstart, "automatic", 9) == 0)
                || (nlen == 6 && strncmp(buf + nstart, "static", 6) == 0)) {
               p = peek_skip_sv_ws(buf, len, p);
               if (p < len && is_sv_ident_start((unsigned char)buf[p])) {
                  nstart = p;
                  while (p < len && is_sv_ident_char((unsigned char)buf[p]))
                     p++;
                  nlen = p - nstart;
               }
               else
                  nlen = 0;
            }
            if (nlen > 0) {
               const size_t semi = peek_skip_sv_ws(buf, len, p);
               if (semi < len && buf[semi] == ';') {
                  vlog_pkg_span_t span = {
                     .file_idx    = file_idx,
                     .name        = ident_new_n(buf + nstart, nlen),
                     .start       = wstart,
                     .end         = len,
                     .lineno      = dirs.count > 0
                        ? dirs.items[dirs.count - 1].lineno : root_lineno,
                     .ts_start    = ts_start,
                     .ts_end      = ts_end,
                     .has_ts      = has_ts,
                     .start_depth = dirs.count,
                     .end_depth   = dirs.count,
                     .ndirs       = dirs.count,
                     .deps        = AINIT,
                  };
                  if (dirs.count > 0) {
                     span.dirs = xmalloc_array(dirs.count,
                                               sizeof(vlog_dir_frame_t));
                     memcpy(span.dirs, dirs.items,
                            dirs.count * sizeof(vlog_dir_frame_t));
                  }
                  const unsigned idx = pkgs->count;
                  APUSH(*pkgs, span);
                  if (hash_get(pkg_map, span.name) == NULL)
                     hash_put(pkg_map, span.name,
                              (void *)(uintptr_t)(idx + 1));
                  in_pkg = true;
                  prev_ch = 'I';
                  prev_scope = false;
                  continue;
               }
            }
         }
      }
      else if (in_pkg && prev_ch != '.' && !prev_scope
               && wlen == 10 && strncmp(buf + wstart, "endpackage", 10) == 0) {
         // Include optional trailing ': package_name' label
         size_t end = i;
         size_t p = peek_skip_sv_ws(buf, len, i);
         if (p < len && buf[p] == ':'
             && !(p + 1 < len && buf[p + 1] == ':')) {
            p = peek_skip_sv_ws(buf, len, p + 1);
            if (p < len && is_sv_ident_start((unsigned char)buf[p])) {
               while (p < len && is_sv_ident_char((unsigned char)buf[p]))
                  p++;
               end = p;
               // Advance main loop cursor past label, accounting for newlines
               while (i < end) {
                  if (buf[i] == '\n') {
                     if (dirs.count > 0)
                        dirs.items[dirs.count - 1].lineno++;
                     else
                        root_lineno++;
                  }
                  i++;
               }
            }
         }
         vlog_pkg_span_t *cur = &(pkgs->items[pkgs->count - 1]);
         cur->end = end;
         cur->end_depth = dirs.count;
         in_pkg = false;
         prev_ch = 'I';
         prev_scope = false;
         continue;
      }

      // Check for package scope reference '<ident> ::'
      const size_t after = peek_skip_sv_ws(buf, len, i);
      if (after + 1 < len && buf[after] == ':' && buf[after + 1] == ':') {
         ident_t id = ident_new_n(buf + wstart, wlen);
         if (in_pkg)
            APUSH(pkgs->items[pkgs->count - 1].deps, id);
         else
            APUSH(*ext_refs, ((vlog_pkg_ref_t){
               .file_idx = file_idx,
               .offset   = wstart,
               .pkg_name = id,
            }));
      }

      prev_ch = 'I';
      prev_scope = false;
   }

   ACLEAR(dirs);
}

static bool vlog_file_contains_any(const char *path, bool *has_pkg_or_inc,
                                   bool *has_ref)
{
   FILE *f = fopen(path, "rb");
   if (f == NULL)
      return false;

   char buf[65536 + 16];
   size_t carry = 0;
   bool pkg = false, ref = false;

   for (;;) {
      const size_t n = fread(buf + carry, 1, 65536, f);
      const size_t total = carry + n;
      if (total == 0)
         break;

      if (!pkg && (memmem(buf, total, "package", 7) != NULL
                   || memmem(buf, total, "`include", 8) != NULL))
         pkg = true;
      if (!ref && (memmem(buf, total, "::", 2) != NULL
                   || memmem(buf, total, "import", 6) != NULL
                   || memmem(buf, total, "`include", 8) != NULL))
         ref = true;

      if ((pkg && ref) || n < 65536)
         break;

      carry = 15;
      memmove(buf, buf + total - carry, carry);
   }

   fclose(f);
   *has_pkg_or_inc = pkg;
   *has_ref = ref;
   return true;
}

static bool vlog_run_may_need_pkg_reorder(char *const *files, unsigned nfiles)
{
   if (nfiles <= 1)
      return false;

   bool saw_ref = false;
   for (unsigned i = 0; i < nfiles; i++) {
      bool has_pkg_or_inc = false, has_ref = false;
      if (!vlog_file_contains_any(files[i], &has_pkg_or_inc, &has_ref))
         return true;
      if (has_pkg_or_inc && saw_ref)
         return true;
      if (has_ref)
         saw_ref = true;
   }
   return false;
}

static void vlog_blank_packages(const char *buf, size_t len,
                                const vlog_pkg_span_t *pkgs, unsigned npkgs,
                                unsigned file_idx, text_buf_t *rest)
{
   unsigned s = 0;
   while (s < npkgs && pkgs[s].file_idx != file_idx)
      s++;

   for (size_t i = 0; i < len; ) {
      while (s < npkgs && (pkgs[s].file_idx != file_idx || i >= pkgs[s].end))
         s++;

      const bool in_pkg = s < npkgs && pkgs[s].file_idx == file_idx
         && i >= pkgs[s].start && i < pkgs[s].end;
      if (in_pkg) {
         // Preserve unmatched location directives across package boundaries
         if (pkgs[s].start_depth != pkgs[s].end_depth && buf[i] == '`'
             && (match_nvc_dir(buf, len, i, "`__nvc_push", 11)
                 || match_nvc_dir(buf, len, i, "`__nvc_pop", 10)
                 || match_nvc_dir(buf, len, i, "`__nvc_protect_push", 19)
                 || match_nvc_dir(buf, len, i, "`__nvc_protect_pop", 18))) {
            size_t eol = i;
            while (eol < len && buf[eol] != '\n')
               eol++;
            tb_catn(rest, buf + i, eol - i);
            i = eol;
            continue;
         }
         tb_append(rest, buf[i] == '\n' ? '\n' : ' ');
         i++;
      }
      else {
         tb_append(rest, buf[i]);
         i++;
      }
   }
}

static void analyse_vlog_buffer(const char *buf, size_t len, file_ref_t file_ref,
                                cmd_state_t *state, lib_t work, bool pp_errors);

static void analyse_vlog_run(char *const *files, unsigned nfiles,
                             cmd_state_t *state)
{
   if (state->vpi == NULL)
      state->vpi = vpi_context_new();

   lib_t work = lib_work();

   text_buf_t **pp = xcalloc_array(nfiles, sizeof(text_buf_t *));
   file_ref_t *frefs = xcalloc_array(nfiles, sizeof(file_ref_t));

   vlog_pkg_span_list_t pkgs = AINIT;
   vlog_pkg_ref_list_t ext_refs = AINIT;
   hash_t *pkg_map = hash_new(64);

   for (unsigned f = 0; f < nfiles; f++) {
      input_from_file(files[f]);

      pp[f] = tb_new();
      vlog_preprocess(pp[f], true);
      frefs[f] = loc_file_ref(files[f], NULL);

      const char *buf = tb_get(pp[f]);
      const size_t len = tb_len(pp[f]);
      if (memmem(buf, len, "package", 7) != NULL
          || memmem(buf, len, "::", 2) != NULL
          || memmem(buf, len, "import", 6) != NULL)
         vlog_scan_packages(f, buf, len, &pkgs, pkg_map, &ext_refs);
   }

   bool need_split = false;
   unsigned *in_deg = NULL;
   vlog_uint_list_t *adj = NULL;

   if (pkgs.count > 0) {
      in_deg = xcalloc_array(pkgs.count, sizeof(unsigned));
      adj = xcalloc_array(pkgs.count, sizeof(vlog_uint_list_t));

      for (unsigned p = 0; p < pkgs.count; p++) {
         for (unsigned k = 0; k < pkgs.items[p].deps.count; k++) {
            const uintptr_t d1 =
               (uintptr_t)hash_get(pkg_map, pkgs.items[p].deps.items[k]);
            if (d1 == 0)
               continue;
            const unsigned d = (unsigned)(d1 - 1);
            if (d == p)
               continue;

            bool dup = false;
            for (unsigned e = 0; e < adj[d].count; e++) {
               if (adj[d].items[e] == p) {
                  dup = true;
                  break;
               }
            }
            if (!dup) {
               APUSH(adj[d], p);
               in_deg[p]++;
            }
            if (d > p)
               need_split = true;
         }
      }

      for (unsigned r = 0; !need_split && r < ext_refs.count; r++) {
         const uintptr_t p1 =
            (uintptr_t)hash_get(pkg_map, ext_refs.items[r].pkg_name);
         if (p1 == 0)
            continue;
         const unsigned p = (unsigned)(p1 - 1);
         if (ext_refs.items[r].file_idx < pkgs.items[p].file_idx
             || (ext_refs.items[r].file_idx == pkgs.items[p].file_idx
                 && ext_refs.items[r].offset < pkgs.items[p].start))
            need_split = true;
      }
   }

   if (!need_split) {
      for (unsigned f = 0; f < nfiles; f++) {
         set_verilog_file_keywords(files[f]);
         analyse_vlog_buffer(tb_get(pp[f]), tb_len(pp[f]), frefs[f],
                             state, work, false);
         protect_wipe((void *)tb_get(pp[f]), tb_len(pp[f]));
         tb_free(pp[f]);
      }
   }
   else {
      bool *emitted = xcalloc_array(pkgs.count, sizeof(bool));
      unsigned *order = xmalloc_array(pkgs.count, sizeof(unsigned));
      unsigned norder = 0;

      for (;;) {
         unsigned pick = UINT_MAX;
         for (unsigned i = 0; i < pkgs.count; i++) {
            if (!emitted[i] && in_deg[i] == 0) {
               pick = i;
               break;
            }
         }
         if (pick == UINT_MAX)
            break;

         emitted[pick] = true;
         order[norder++] = pick;
         for (unsigned e = 0; e < adj[pick].count; e++)
            in_deg[adj[pick].items[e]]--;
      }
      for (unsigned i = 0; i < pkgs.count; i++) {
         if (!emitted[i])
            order[norder++] = i;
      }

      for (unsigned k = 0; k < norder; k++) {
         const vlog_pkg_span_t *p = &(pkgs.items[order[k]]);
         const char *buf = tb_get(pp[p->file_idx]);

         LOCAL_TEXT_BUF pbuf = tb_new();
         if (p->has_ts) {
            tb_catn(pbuf, buf + p->ts_start, p->ts_end - p->ts_start);
            tb_append(pbuf, '\n');
         }
         for (unsigned d = 0; d < p->ndirs; d++) {
            tb_catn(pbuf, buf + p->dirs[d].start,
                    p->dirs[d].end - p->dirs[d].start);
            tb_append(pbuf, '\n');
         }
         size_t pad = p->lineno;
         if (p->ndirs > 0 && p->dirs[p->ndirs - 1].is_protect)
            pad = 0;
         else if (p->ndirs == 0 && p->has_ts && pad > 0)
            pad--;
         for (size_t l = 0; l < pad; l++)
            tb_append(pbuf, '\n');

         tb_catn(pbuf, buf + p->start, p->end - p->start);

         for (int d = (int)p->ndirs - 1; d >= 0; d--) {
            tb_cat(pbuf, p->dirs[d].is_protect
                   ? "\n`__nvc_protect_pop\n" : "\n`__nvc_pop\n");
         }

         set_verilog_file_keywords(files[p->file_idx]);
         analyse_vlog_buffer(tb_get(pbuf), tb_len(pbuf), frefs[p->file_idx],
                             state, work, false);
         protect_wipe((void *)tb_get(pbuf), tb_len(pbuf));
      }

      free(order);
      free(emitted);

      bool *file_has_pkg = xcalloc_array(nfiles, sizeof(bool));
      for (unsigned p = 0; p < pkgs.count; p++)
         file_has_pkg[pkgs.items[p].file_idx] = true;

      for (unsigned f = 0; f < nfiles; f++) {
         set_verilog_file_keywords(files[f]);
         if (file_has_pkg[f]) {
            LOCAL_TEXT_BUF rest = tb_new();
            vlog_blank_packages(tb_get(pp[f]), tb_len(pp[f]),
                                pkgs.items, pkgs.count, f, rest);
            analyse_vlog_buffer(tb_get(rest), tb_len(rest), frefs[f],
                                state, work, false);
            protect_wipe((void *)tb_get(rest), tb_len(rest));
         }
         else
            analyse_vlog_buffer(tb_get(pp[f]), tb_len(pp[f]), frefs[f],
                                state, work, false);

         protect_wipe((void *)tb_get(pp[f]), tb_len(pp[f]));
         tb_free(pp[f]);
      }

      free(file_has_pkg);
   }

   for (unsigned p = 0; p < pkgs.count; p++) {
      free(pkgs.items[p].dirs);
      ACLEAR(pkgs.items[p].deps);
      if (adj != NULL)
         ACLEAR(adj[p]);
   }
   free(adj);
   free(in_deg);
   ACLEAR(pkgs);
   ACLEAR(ext_refs);
   hash_free(pkg_map);
   free(pp);
   free(frefs);
}

static void analyse_vlog_buffer(const char *buf, size_t len, file_ref_t file_ref,
                                cmd_state_t *state, lib_t work, bool pp_errors)
{
   input_from_buffer(buf, len, file_ref, SOURCE_VERILOG);

   vlog_node_t module;
   int base_errors = 0;
   unsigned base_all = 0;

   while (base_errors = error_count(), base_all = lint_error_count(),
          (module = vlog_parse())) {
      // Without --lint a unit after one with errors is still checked
      // and kept for the units which follow it in this command, so a
      // package they import is found; the library is not saved
      const int clean_count = opt_get_int(OPT_LINT) ? 0 : base_errors;
      if (error_count() == clean_count) {
         vlog_check(module);

         if (error_count() == clean_count) {
            if (opt_get_int(OPT_LINT))
               vlog_lint(module);

            vlog_simp(module);
            vlog_fold(module, state->mir, state->jit);
            lib_put_vlog(work, module);
         }
         else if (opt_get_int(OPT_LINT))
            vlog_lint_partial(module);
      }
      else if (opt_get_int(OPT_LINT)) {
         // With errors in the file the rest of the module is still
         // checked for what they do not touch.  Nothing is stored.
         if (!pp_errors && error_count() == base_errors
             && lint_error_count() == base_all) {
            vlog_check(module);

            if (error_count() == base_errors)
               vlog_lint(module);
            else
               vlog_lint_partial(module);
         }
         else
            vlog_lint_partial(module);
      }
   }
}

static void analyse_file(const char *file, cmd_state_t *state)
{
   if (state->scan) {
      LOCAL_TEXT_BUF json = tb_new();
      if (scan_file_deps(file, json) > 0)
         state->scan_errors++;

      fflush(stderr);
      fputs(tb_get(json), stdout);
      fflush(stdout);
      return;
   }

   if (opt_get_int(OPT_LINT))
      lint_errors_reset();

   if (is_verilog_file(file))
      lib_supersede_file(file);

   input_from_file(file);

   switch (source_kind()) {
   case SOURCE_VHDL:
      {
         lib_t work = lib_work();
         int base_errors = 0;
         tree_t unit;
         while (base_errors = error_count(), (unit = parse())) {
            if (error_count() == base_errors) {
               lib_put(work, unit);

               simplify_local(unit, state->jit, state->registry, state->mir);
               bounds_check(unit);

               if (opt_get_int(OPT_LINT))
                  vhdl_lint(unit);
            }
            else {
               lib_put_error(work, unit);

               if (opt_get_int(OPT_LINT))
                  vhdl_lint_partial(unit);
            }
         }
      }
      break;

   case SOURCE_VERILOG:
      {
         LOCAL_TEXT_BUF tb = tb_new();
         vlog_preprocess(tb, true);

         file_ref_t file_ref = loc_file_ref(file, NULL);

         if (state->vpi == NULL)
            state->vpi = vpi_context_new();

         lib_t work = lib_work();

         // Errors from the preprocessor leave a module that looks correct
         // to the parser but cannot be checked
         const bool pp_errors = opt_get_int(OPT_LINT) && lint_error_count() > 0;

         analyse_vlog_buffer(tb_get(tb), tb_len(tb), file_ref,
                             state, work, pp_errors);

         protect_wipe((void *)tb_get(tb), tb_len(tb));
      }
      break;

   case SOURCE_SDF:
      {
         sdf_file_t *sdf_file = sdf_parse(file, 0);
         progress("analysed SDF file: %s", file);

         if (sdf_file != NULL) {
            warnf("SDF is not yet supported");
            sdf_file_free(sdf_file);
         }
      }
      break;
   }
}

static void read_file_list(const char *file, char ***list, unsigned *count,
                           unsigned *cap)
{
   FILE *f;
   if (strcmp(file, "-") == 0)
      f = stdin;
   else if ((f = fopen(file, "r")) == NULL)
      fatal_errno("failed to open %s", file);

   LOCAL_TEXT_BUF tb = tb_new();
   char *line = NULL;
   size_t nchars, bufsz = 0;
   while ((nchars = getline(&line, &bufsz, f)) != -1) {
      char *stop = strpbrk(line, "\r\n#") ?: line + nchars;
      *stop = '\0';

      // Trim trailing whitespace
      while (stop > line && isspace_iso88591(*--stop))
         *stop = '\0';

      if (strlen(line) == 0)
         continue;

      tb_rewind(tb);

      for (char *p = line; *p;) {
         if (*p == '$') {  // Interpolate environment variable
            p++;
            // Check environment variables with braces
            bool envvar_with_braces = (*p == '{');
            if (envvar_with_braces) // Skip opening brace
               p++;
            const char *start = p;

            while (isalnum_iso88591(*p) || *p == '_') p++;
            const char tail = *p;
            *p++ = '\0';
            if (envvar_with_braces && tail != '}')
               warnf("missing closing brace for environment variable"
                     " %s\n", start);
            else if (!envvar_with_braces && (tail == '}'))
               warnf("missing opening brace for environment variable"
                     " %s\n", start);

            const char *envvar = getenv(start);
            if (envvar == NULL) {
               warnf("environment variable $%s not set", start);
               tb_cat(tb, start - (envvar_with_braces ? 2 : 1));
            }
            else
               tb_cat(tb, envvar);

            // Do not append the closing brace for valid envvars with braces
            if (envvar == NULL || tail != '}')
               tb_append(tb, tail);
         }
         else
            tb_append(tb, *p++);
      }

      if (*count == *cap) {
         *cap = *cap ? *cap * 2 : 16;
         *list = xrealloc_array(*list, *cap, sizeof(char *));
      }
      (*list)[(*count)++] = xstrdup(tb_get(tb));
   }

   free(line);
   if (f != stdin)
      fclose(f);
}

static void lint_error_diag_cb(diag_t *d, void *ctx)
{
   if (diag_level(d, NULL) >= DIAG_ERROR)
      lint_note_error(diag_get_loc(d));
}

static void werror_diag_cb(diag_t *d, void *ctx)
{
   diag_level_t level = diag_level(d, NULL);
   if (level != DIAG_WARN)
      return;

   diag_hint(d, NULL, "this warning is treated as an error due to "
             "$bold$-Werror$$");

   level = DIAG_ERROR;
   diag_level(d, &level);
}

static bool parse_time_scale(const char **p, uint64_t *fs, unsigned *log10fs)
{
   char *end;
   const unsigned long value = strtoul(*p, &end, 10);
   if (end == *p || (value != 1 && value != 10 && value != 100))
      return false;

   static const struct { const char *name; unsigned log10; } units[] = {
      { "fs", 0 }, { "ps", 3 }, { "ns", 6 }, { "us", 9 }, { "ms", 12 },
      { "s", 15 },
   };

   for (int i = 0; i < ARRAY_LEN(units); i++) {
      const size_t len = strlen(units[i].name);
      if (strncmp(end, units[i].name, len) != 0 || isalpha((unsigned char)end[len]))
         continue;

      *log10fs = units[i].log10;
      for (unsigned long v = value; v > 1; v /= 10)
         (*log10fs)++;

      *fs = 1;
      for (unsigned j = 0; j < *log10fs; j++)
         *fs *= 10;

      *p = end + len;
      return true;
   }

   return false;
}

static void set_default_timescale(const char *arg)
{
   const char *p = arg;
   uint64_t unit_fs, prec_fs;
   unsigned unit_log10, prec_log10;
   if (!parse_time_scale(&p, &unit_fs, &unit_log10) || *p++ != '/'
       || !parse_time_scale(&p, &prec_fs, &prec_log10) || *p != '\0'
       || prec_log10 > unit_log10)
      fatal("'%s' is not a valid timescale such as 1ns/1ps", arg);

   vlog_set_default_timescale(unit_fs, prec_log10);
}

static char *append_plugin(const char *list, const char *plugin)
{
   // Each --load option adds a plugin, loaded in command line order
   char *new = list == NULL ? xstrdup(plugin) : xasprintf("%s,%s", list, plugin);
   free((char *)list);
   return new;
}

static const char *default_surfer_plugin(void)
{
   // The plugin installed next to the executable, or in a lib directory of
   // the same installation, so no environment variable is needed
#ifdef __MINGW32__
   static const char *const names[] = {
      "libnvc_surfer.dll", "..\\lib\\nvc\\libnvc_surfer.dll",
      "..\\lib\\nvc-surfer\\libnvc_surfer.dll",
   };
#else
   static const char *const names[] = {
      "libnvc_surfer.so", "../lib/nvc-surfer/libnvc_surfer.so",
      "../lib/nvc/libnvc_surfer.so", "../lib64/nvc-surfer/libnvc_surfer.so",
   };
#endif

   LOCAL_TEXT_BUF exe = tb_new();
   if (get_exe_path(exe)) {
      const char *path = tb_get(exe);
      const char *slash = strrchr(path, '/');
#ifdef __MINGW32__
      const char *bslash = strrchr(path, '\\');
      if (bslash != NULL && (slash == NULL || bslash > slash))
         slash = bslash;
#endif
      if (slash != NULL) {
         for (int i = 0; i < ARRAY_LEN(names); i++) {
            char *cand = xasprintf("%.*s%c%s", (int)(slash - path), path,
                                   slash[0], names[i]);
            file_info_t info;
            if (get_file_info(cand, &info))
               return cand;
            free(cand);
         }
      }
   }

#ifdef __MINGW32__
   return "libnvc_surfer";
#else
   return "libnvc_surfer.so";
#endif
}

static sv_standard_t parse_sv_standard(const char *str)
{
   if (strncmp(str, "1800-", 5) == 0)
      str += 5;

   char *eptr = NULL;
   const long year = strtol(str, &eptr, 10);
   if (eptr != NULL && *eptr == '\0') {
      switch (year) {
      case 2005: return SV_STD_05;
      case 2009: return SV_STD_09;
      case 2012: return SV_STD_12;
      case 2017: return SV_STD_17;
      case 2023: return SV_STD_23;
      }
   }

   fatal("invalid SystemVerilog standard revision: %s "
         "(allowed 2005, 2009, 2012, 2017, 2023)", str);
}

static int analyse_files(int argc, char **argv, cmd_state_t *state,
                         bool scan)
{
   static struct option long_options[] = {
      { "bootstrap",       no_argument,       0, 'b' },
      { "error-limit",     required_argument, 0, 'l' },
      { "dump-vcode",      optional_argument, 0, 'v' },
      { "psl",             no_argument,       0, 'P' },
      { "relax",           required_argument, 0, 'X' },
      { "relaxed",         no_argument,       0, 'R' },
      { "define",          required_argument, 0, 'D' },
      { "files",           required_argument, 0, 'f' },
      { "check-synthesis", no_argument,       0, 's' },
      { "no-save",         no_argument,       0, 'N' },
      { "single-unit",     no_argument,       0, 'u' },
      { "preserve-case",   no_argument,       0, 'p' },
      { "keywords",        required_argument, 0, 'k' },
      { "sv-std",          required_argument, 0, OPT_CLI_SV_STD },
      { "relative",        required_argument, 0, 'r' },
      { "timescale",       required_argument, 0, 'T' },
      { "warn",            required_argument, 0, 'W' },
      { "dpi-stubs",       required_argument, 0, 'S' },
      { "black-box-missing", optional_argument, 0, 'K' },
      { "symbols",         no_argument,       0, 'Y' },
      { "fsm",             no_argument,       0, 'Z' },
      { "recover",         no_argument,       0, 'C' },
      { "formal-lv-slots", required_argument, 0, OPT_CLI_FORMAL_LV_SLOTS },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0, error_limit = 20;
   const char *file_list = NULL;
   const char *spec = ":D:f:I:W:";
   bool symbols = false, fsm = false, scan_recover = false;
   bool no_save = false, werror = false;
   const sv_standard_t saved_sv_std = sv_standard();
   const bool saved_sv_std_exp = sv_standard_explicit();
   bool local_sv_std = false;

   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case OPT_CLI_FORMAL_LV_SLOTS:
         parse_formal_lv_slots_option(optarg);
         break;
      case '?':
         bad_option("analysis", argv);
      case ':':
         missing_argument("analysis", argv);
      case 'b':
         opt_set_int(OPT_BOOTSTRAP, 1);
         break;
      case 'S':
         vlog_set_dpi_stubs(optarg);
         break;
      case 'v':
         opt_set_str(OPT_LOWER_VERBOSE, optarg ?: "");
         break;
      case 'X':
         warnf("The $bold$--relax=$$ option is deprecated: use the combined "
               "$bold$--relaxed$$ option instead");
         opt_set_int(OPT_RELAXED, 1);
         break;
      case 'l':
         error_limit = parse_int(optarg);
         break;
      case 'P':
         opt_set_int(OPT_PSL_COMMENTS, 1);
         break;
      case 'R':
         opt_set_int(OPT_RELAXED, 1);
         break;
      case 'D':
         parse_pp_define(optarg);
         break;
      case 'f':
         file_list = optarg;
         break;
      case 's':
         opt_set_int(OPT_CHECK_SYNTHESIS, 1);
         break;
      case 'N':
         no_save = true;
         break;
      case 'I':
         add_include_dir(optarg);
         break;
      case 'u':
         opt_set_int(OPT_SINGLE_UNIT, 1);
         break;
      case 'p':
         opt_set_int(OPT_PRESERVE_CASE, 1);
         break;
      case 'k':
         {
            vlog_version_t vers;
            if (parse_verilog_version(optarg, &vers))
               push_keywords(vers);
            else
               fatal("'%s' is not a valid Verilog version", optarg);
         }
         break;
      case OPT_CLI_SV_STD:
         set_sv_standard(parse_sv_standard(optarg));
         local_sv_std = true;
         break;
      case 'r':
         opt_set_str(OPT_RELATIVE_PATH, optarg);
         break;
      case 'T':
         set_default_timescale(optarg);
         break;
      case 'W':
         werror = parse_warn_option(optarg);
         break;
      case 'K':
         opt_set_int(OPT_BLACK_BOX, 1);
         if (optarg != NULL)
            opt_set_str(OPT_BLACK_BOX_LIBS, optarg);
         break;
      case 'Y':
         if (!scan)
            fatal("the --symbols option is only valid with --scan");
         symbols = true;
         break;
      case 'Z':
         if (!scan)
            fatal("the --fsm option is only valid with --scan");
         fsm = true;
         break;
      case 'C':
         if (!scan)
            fatal("the --recover option is only valid with --scan");
         scan_recover = true;
         break;
      default:
         should_not_reach_here();
      }
   }

   set_error_limit(error_limit);

   if (scan) {
      scan_set_symbols(symbols);
      scan_set_fsm(fsm);
   }

   // Registered before the -Werror callback so it sees the real level
   const bool lint_regions = opt_get_int(OPT_LINT) != 0 || scan_recover;
   if (lint_regions)
      diag_add_hint_fn(lint_error_diag_cb, NULL);

   if (werror)
      diag_add_hint_fn(werror_diag_cb, NULL);

   if (scan)
      state->scan = true;
   else {
      if (state->mir == NULL)
         state->mir = mir_context_new();

      if (state->registry == NULL)
         state->registry = unit_registry_new(state->mir);

      // A model left by an earlier -e owns mptrs in the mspace of this
      // JIT and must be released before the JIT is destroyed
      if (state->model != NULL) {
         model_free(state->model);
         state->model = NULL;
      }

      if (state->jit != NULL)
         jit_free(state->jit);

      state->jit = jit_new(state->registry, state->mir);

      if (state->vhpi != NULL)
         vhpi_run_callbacks(vhpiCbStartOfAnalysis);
   }

   char **files = NULL;
   unsigned nfiles = 0, files_cap = 0;

   if (file_list != NULL)
      read_file_list(file_list, &files, &nfiles, &files_cap);
   else if (optind == next_cmd)
      fatal("missing file name");

   for (int i = optind; i < next_cmd; i++) {
      if (argv[i][0] == '@')
         read_file_list(argv[i] + 1, &files, &nfiles, &files_cap);
      else {
         if (nfiles == files_cap) {
            files_cap = files_cap ? files_cap * 2 : 16;
            files = xrealloc_array(files, files_cap, sizeof(char *));
         }
         files[nfiles++] = xstrdup(argv[i]);
      }
   }

   const bool recovery = !scan && opt_get_int(OPT_LINT) != 0;
   if (recovery) {
      parse_set_recovery(true);
      diag_set_soft_limit(true);
   }

   if (scan && scan_recover) {
      parse_set_recovery(true);
      lint_set_regions(true);
   }

   if (!scan) {
      // Units declared later in these files may be referenced earlier
      for (unsigned i = 0; i < nfiles; i++) {
         if (is_verilog_file(files[i]))
            lib_supersede_file(files[i]);
      }
   }

   for (unsigned i = 0; i < nfiles; ) {
      if (!scan && !opt_get_int(OPT_LINT) && is_verilog_file(files[i])) {
         unsigned j = i + 1;
         while (j < nfiles && is_verilog_file(files[j]))
            j++;

         const unsigned run_len = j - i;
         if (run_len == 1 || vlog_run_may_need_pkg_reorder(files + i, run_len))
            analyse_vlog_run(files + i, run_len, state);
         else {
            for (unsigned k = i; k < j; k++)
               analyse_vlog_run(files + k, 1, state);
         }

         for (unsigned k = i; k < j; k++)
            free(files[k]);
         i = j;
      }
      else {
         analyse_file(files[i], state);
         free(files[i++]);
      }
   }
   free(files);

   if (recovery) {
      parse_set_recovery(false);
      diag_set_soft_limit(false);
   }

   if (local_sv_std)
      restore_sv_standard(saved_sv_std, saved_sv_std_exp);

   if (scan) {
      if (scan_recover) {
         parse_set_recovery(false);
         lint_set_regions(false);
      }

      const unsigned errors = state->scan_errors;
      state->scan = false;
      state->scan_errors = 0;

      if (werror)
         diag_remove_hint_fn(werror_diag_cb, NULL);

      if (lint_regions)
         diag_remove_hint_fn(lint_error_diag_cb, NULL);

      set_error_limit(0);

      return errors > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
   }

   if (state->vhpi != NULL)
      vhpi_run_callbacks(vhpiCbEndOfAnalysis);

   if (werror)
      diag_remove_hint_fn(werror_diag_cb, NULL);

   if (lint_regions)
      diag_remove_hint_fn(lint_error_diag_cb, NULL);

   jit_free(state->jit);
   state->jit = NULL;

   set_error_limit(0);

   if (error_count() > 0)
      return EXIT_FAILURE;

   if (!no_save)
      lib_save(state->work);

   if (error_count() > 0)
      return EXIT_FAILURE;   // May have errors saving library

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int analyse(int argc, char **argv, cmd_state_t *state)
{
   return analyse_files(argc, argv, state, false);
}

static int scan_files_cmd(int argc, char **argv, cmd_state_t *state)
{
   return analyse_files(argc, argv, state, true);
}

static void parse_generic(const char *str)
{
   char *copy LOCAL = xstrdup(str);

   char *split = strchr(copy, '=');
   if (split == NULL || *(split + 1) == '\0' || *copy == '\0')
      fatal("invalid generic specification '%s' (use -gNAME=VALUE)", str);

   *split = '\0';

   elab_set_generic(copy, split + 1);
}

static void set_top_level(char **argv, int next_cmd, cmd_state_t *state)
{
   if (optind == next_cmd) {
      if (state->top_level == NULL)
         fatal("missing top-level unit name");
   }
   else if (optind != next_cmd - 1)
      fatal("excess positional argument '%s' following top-level unit name",
            argv[optind + 1]);
   else {
      state->top_level_arg = argv[optind];
      state->top_level = to_unit_name(argv[optind]);
   }
}

static void parse_cover_options(const char *str, cover_mask_t *mask,
                                int *array_limit, int *threshold)
{
   static const struct {
      const char *name;
      cover_mask_t mask;
   } options[] = {
      { "statement",             COVER_MASK_STMT                        },
      { "toggle",                COVER_MASK_TOGGLE                      },
      { "branch",                COVER_MASK_BRANCH                      },
      { "expression",            COVER_MASK_EXPRESSION                  },
      { "fsm-state",             COVER_MASK_STATE                       },
      { "functional",            COVER_MASK_FUNCTIONAL                  },
      { "assertion",             COVER_MASK_ASSERTION                   },
      { "all",                   COVER_MASK_ALL                         },
      { "count-from-undefined",  COVER_MASK_TOGGLE_COUNT_FROM_UNDEFINED },
      { "count-from-to-z",       COVER_MASK_TOGGLE_COUNT_FROM_TO_Z      },
      { "include-mems",          COVER_MASK_TOGGLE_INCLUDE_MEMS         },
      { "exclude-unreachable",   COVER_MASK_EXCLUDE_UNREACHABLE         },
      { "fsm-no-default-enums",  COVER_MASK_FSM_NO_DEFAULT_ENUMS        }
   };

   for (const char *start = str; ; str++) {
      if (*str == ',' || *str == '\0') {
         if (strncmp(start, "ignore-arrays-from-", 19) == 0)
            *array_limit = parse_int(start + 19);
         else if (strncmp(start, "threshold-", 10) == 0)
            *threshold = parse_int(start + 10);
         else {
            int pos = 0;
            for (; pos < ARRAY_LEN(options); pos++) {
               if ((size_t)(str - start) == strlen(options[pos].name)
                   && !strncmp(options[pos].name, start, str - start))
                  break;
            }

            if (pos == ARRAY_LEN(options)) {
               diag_t *d = diag_new(DIAG_FATAL, NULL);
               diag_printf(d, "unknown coverage type '%.*s'",
                           (int)(str - start), start);
               diag_hint(d, NULL, "valid coverage types are: statement, "
                         "toggle, branch, expression, fsm-state, functional, "
                         "and assertion");
               diag_hint(d, NULL, "selected coverage types should be "
                         "comma separated e.g $bold$--cover=toggle,branch$$");
               diag_emit(d);
               fatal_exit(EXIT_FAILURE);
            }
            else
               *mask |= options[pos].mask;
         }

         if (*str == '\0')
            break;

         start = str + 1;
      }
   }
}

static int parse_optimise_level(const char *str)
{
   char *eptr;
   const int level = strtoul(optarg, &eptr, 10);
   if (level > 3 || *eptr != '\0')
      fatal("invalid optimisation level %s", optarg);
   return level;
}

static bool check_all_files(const char *file, void *ctx)
{
   // Only Verilog and SystemVerilog sources, the VHDL libraries have
   // subprograms which cannot be lowered on their own
   const char *dot = strrchr(file, '.');
   return dot != NULL && (strcmp(dot, ".v") == 0 || strcmp(dot, ".sv") == 0
                          || strcmp(dot, ".vp") == 0
                          || strcmp(dot, ".svp") == 0
                          || strcmp(dot, ".vh") == 0
                          || strcmp(dot, ".svh") == 0);
}

static int elaborate(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "dump-llvm",       no_argument,       0, 'd' },
      { "dump-vcode",      optional_argument, 0, 'v' },
      { "cover",           optional_argument, 0, 'c' },
      { "cover-file",      required_argument, 0, 'F' },
      { "cover-spec",      required_argument, 0, 's' },
      { "sdf",             required_argument, 0, 'f' },
      { "verbose",         no_argument,       0, 'V' },
      { "no-save",         no_argument,       0, 'N' },
      { "jit",             no_argument,       0, 'j' },
      { "no-collapse",     no_argument,       0, 'C' },
      { "stats",           no_argument,       0, 'S' },
      { "trace",           no_argument,       0, 't' },
      { "debug-stmts",     no_argument,       0, 'B' },
      { "black-box-missing", optional_argument, 0, 'K' },
      { "check-crv",       no_argument,       0, 'Q' },
      { "jit-cache",       required_argument, 0, OPT_CLI_JIT_CACHE },
      { "no-jit-cache",    no_argument,       0, OPT_CLI_NO_JIT_CACHE },
      { "jit-cache-dir",   required_argument, 0, OPT_CLI_JIT_CACHE_DIR },
      { "rtl-islands",     optional_argument, 0, OPT_CLI_RTL_ISLANDS },
      { "sv-engine",       required_argument, 0, OPT_CLI_SV_ENGINE },
      { "vhdl-engine",     required_argument, 0, OPT_CLI_VHDL_ENGINE },
      { "dump-islands",    no_argument,       0, OPT_CLI_DUMP_ISLANDS },
      { "2state",          optional_argument, 0, OPT_CLI_TWO_STATE },
      { "2state-time0",    no_argument,       0, OPT_CLI_TWO_STATE_TIME0 },
      { "no-2state-time0", no_argument,       0, OPT_CLI_NO_TWO_STATE_TIME0 },
      { "fast-compile",    no_argument,       0, OPT_CLI_FAST_COMPILE },
      { "jit-tier2",       required_argument, 0, OPT_CLI_JIT_TIER2 },
      { "island-spec",     no_argument,       0, OPT_CLI_ISLAND_SPEC },
      { "no-island-spec",  no_argument,       0, OPT_CLI_NO_ISLAND_SPEC },
      { "no-specify",      no_argument,       0, OPT_CLI_NO_SPECIFY },
      { "no-timing-checks", no_argument,      0, OPT_CLI_NO_TIMING_CHECKS },
      { "delay",           required_argument, 0, OPT_CLI_DELAY },
      { "sdf-records",     required_argument, 0, OPT_CLI_SDF_RECORDS },
      { "dump-sdf-records", no_argument,      0, OPT_CLI_DUMP_SDF_RECORDS },
      { "sdf-log",         required_argument, 0, OPT_CLI_SDF_LOG },
      { "sdf-strict",      no_argument,       0, OPT_CLI_SDF_STRICT },
      { "no-sdf",          no_argument,       0, OPT_CLI_NO_SDF },
      { "sparse-threshold", required_argument, 0, OPT_CLI_SPARSE_THRESHOLD },
      { "formal-lv-slots", required_argument, 0, OPT_CLI_FORMAL_LV_SLOTS },
      { 0, 0, 0, 0 }
   };

   bool no_save = false, check_crv = false, clear_jit_cache = false;
   unit_meta_t meta = {};
   cover_mask_t cover_mask = 0;
   const char *cover_spec_file = NULL, *sdf_log = NULL;
   const char *sdf_files[64];
   int nsdf_files = 0;
   bool sdf_strict = false, no_sdf = false;
   sdf_annot_t *annot = NULL;
   bool dump_sdf_records = false;
   int cover_array_limit = 0;
   int threshold = 1;
   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":Vg:O:jt";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 'O':
         opt_set_int(OPT_OPTIMISE, parse_optimise_level(optarg));
         break;
      case 'd':
         opt_set_int(OPT_DUMP_LLVM, 1);
         break;
      case 'v':
         opt_set_str(OPT_LOWER_VERBOSE, optarg ?: "");
         break;
      case 'c':
         if (optarg)
            parse_cover_options(optarg, &(cover_mask), &(cover_array_limit),
                                &(threshold));
         else
            cover_mask = COVER_MASK_ALL;
         break;
      case 'V':
         opt_set_int(OPT_VERBOSE, 1);
         break;
      case 'N':
         opt_set_int(OPT_NO_SAVE, 1);
         no_save = true;
         break;
      case 'C':
         opt_set_int(OPT_NO_COLLAPSE, 1);
         meta.no_collapse = true;
         break;
      case 'j':
         // No effect
         break;
      case 'Q':
         check_crv = true;
         break;
      case 'g':
         parse_generic(optarg);
         break;
      case 's':
         cover_spec_file = optarg;
         break;
      case 'F':
         meta.cover_file = optarg;
         break;
      case 'f':
         if (nsdf_files == ARRAY_LEN(sdf_files))
            fatal("too many $bold$--sdf$$ options");
         sdf_files[nsdf_files++] = optarg;
         break;
      case OPT_CLI_SDF_LOG:
         sdf_log = optarg;
         break;
      case OPT_CLI_SDF_STRICT:
         sdf_strict = true;
         break;
      case OPT_CLI_NO_SDF:
         no_sdf = true;
         break;
      case 't':
         opt_set_int(OPT_RT_TRACE, 1);
         break;
      case 'S':
         opt_set_int(OPT_ELAB_STATS, 1);
         break;
      case 'B':
         opt_set_int(OPT_DEBUG_STMTS, 1);
         break;
      case 'K':
         opt_set_int(OPT_BLACK_BOX, 1);
         if (optarg != NULL)
            opt_set_str(OPT_BLACK_BOX_LIBS, optarg);
         break;
      case OPT_CLI_JIT_CACHE:
         parse_jit_cache_option(optarg, &clear_jit_cache);
         break;
      case OPT_CLI_NO_JIT_CACHE:
         opt_set_int(OPT_JIT_CACHE, 0);
         break;
      case OPT_CLI_JIT_CACHE_DIR:
         opt_set_str(OPT_JIT_CACHE_DIR, optarg);
         break;
      case OPT_CLI_RTL_ISLANDS:
         parse_rtl_islands_option(optarg);
         break;
      case OPT_CLI_SV_ENGINE:
         parse_sv_engine_option(optarg);
         break;
      case OPT_CLI_VHDL_ENGINE:
         parse_vhdl_engine_option(optarg);
         break;
      case OPT_CLI_TWO_STATE:
         parse_two_state_option(optarg);
         break;
      case OPT_CLI_TWO_STATE_TIME0:
         set_two_state_time0(true);
         break;
      case OPT_CLI_NO_TWO_STATE_TIME0:
         set_two_state_time0(false);
         break;
      case OPT_CLI_FAST_COMPILE:
         enable_fast_compile_mode();
         break;
      case OPT_CLI_JIT_TIER2:
         parse_jit_tier2_option(optarg);
         break;
      case OPT_CLI_ISLAND_SPEC:
         opt_set_int(OPT_ISLAND_SPEC, 1);
         break;
      case OPT_CLI_NO_ISLAND_SPEC:
         opt_set_int(OPT_ISLAND_SPEC, 0);
         break;
      case OPT_CLI_NO_SPECIFY:
         opt_set_int(OPT_NO_SPECIFY, 1);
         break;
      case OPT_CLI_NO_TIMING_CHECKS:
         opt_set_int(OPT_NO_TIMING_CHECKS, 1);
         break;
      case OPT_CLI_SDF_RECORDS:
         if (annot == NULL)
            annot = sdf_annot_new();
         if (!sdf_annot_add_records(annot, optarg)) {
            sdf_annot_free(annot);
            return EXIT_FAILURE;
         }
         break;
      case OPT_CLI_DUMP_SDF_RECORDS:
         dump_sdf_records = true;
         break;
      case OPT_CLI_DELAY:
         if (strcmp(optarg, "min") == 0)
            opt_set_int(OPT_DELAY_SELECT, 1);
         else if (strcmp(optarg, "typ") == 0)
            opt_set_int(OPT_DELAY_SELECT, 0);
         else if (strcmp(optarg, "max") == 0)
            opt_set_int(OPT_DELAY_SELECT, 2);
         else
            fatal("invalid argument '%s' for --delay: expecting one of "
                  "min, typ, or max", optarg);
         break;
      case OPT_CLI_DUMP_ISLANDS:
         opt_set_int(OPT_DUMP_ISLANDS, 1);
         break;
      case OPT_CLI_SPARSE_THRESHOLD:
         parse_sparse_threshold_option(optarg);
         break;
      case OPT_CLI_FORMAL_LV_SLOTS:
         parse_formal_lv_slots_option(optarg);
         break;
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("elaboration", argv);
      case ':':
         missing_argument("elaboration", argv);
      default:
         should_not_reach_here();
      }
   }

   check_two_state_time0();

   if (clear_jit_cache)
      jit_cache_clear();

   const int ntops = next_cmd - optind;
   if (ntops == 0)
      fatal("missing top-level unit name");

   progress("initialising");

   object_t **tops LOCAL = xmalloc_array(ntops, sizeof(object_t *));
   for (int i = 0; i < ntops; i++) {
      lib_t lib;
      ident_t name = to_unit_name_in(argv[optind + i], &lib);

      tops[i] = lib_get_generic(lib, name, NULL);
      if (tops[i] == NULL)
         fatal("cannot find unit %pI in library %pI", name, lib_name(lib));

      if (i == 0) {
         state->top_level = name;
         state->top_level_arg = argv[optind + i];
      }
   }

   progress("loading top-level unit");

   char *cover_default LOCAL = NULL;
   if (cover_mask != 0) {
      state->cover = cover_data_init(cover_mask, cover_array_limit, threshold);

      if (cover_spec_file != NULL)
         cover_load_spec_file(state->cover, cover_spec_file);

      if (meta.cover_file == NULL) {
         cover_default = xasprintf("%s.ncdb", state->top_level_arg);
         meta.cover_file = cover_default;
      }
   }

   {
      const bool has_cli_sdf = (annot != NULL || nsdf_files > 0);
      opt_set_int(OPT_SDF_CLI, has_cli_sdf ? 1 : 0);

      // Also made without options as $sdf_annotate calls are found while
      // elaborating (unless --no-sdf suppresses them and no CLI SDF was given)
      if (annot == NULL && (has_cli_sdf || !no_sdf))
         annot = sdf_annot_new();

      if (annot != NULL)
         sdf_annot_set_options(annot, sdf_strict, no_sdf, sdf_log);

      // --sdf=[SCOPE=]FILE annotates below SCOPE, by default the top level
      const char *top_args[ntops];
      for (int i = 0; i < ntops; i++)
         top_args[i] = argv[optind + i];

      for (int i = 0; i < nsdf_files; i++) {
         const char *eq = strchr(sdf_files[i], '=');
         const char *file = sdf_files[i];
         char *scope LOCAL = NULL;
         if (eq != NULL && eq != file) {
            scope = xstrndup(file, eq - file);
            file = eq + 1;
         }

         if (!sdf_annot_add_cli_file(annot, file, scope, top_args, ntops)) {
            sdf_annot_free(annot);
            return EXIT_FAILURE;
         }
      }
   }

   if (state->model != NULL) {
      model_free(state->model);
      state->model = NULL;
   }

   const bool jit_freed = (state->jit == NULL) || jit_free(state->jit);
   state->jit = NULL;

   if (jit_freed) {
      if (state->registry != NULL)
         unit_registry_free(state->registry);

      if (state->mir != NULL)
         mir_context_free(state->mir);
   }
   state->registry = NULL;
   state->mir = NULL;

   state->mir = mir_context_new();
   state->registry = unit_registry_new(state->mir);
   state->jit = get_jit(state);
   state->model = model_new(state->jit, state->cover);

   if (state->vhpi == NULL)
      state->vhpi = vhpi_context_new();

   if (state->vpi == NULL)
      state->vpi = vpi_context_new();

   vhpi_run_callbacks(vhpiCbStartOfElaboration);

   svsim_auto_reset();
   svcore_reset();

   const bool chain_run = next_cmd < argc && argv[next_cmd][1] == 'r';
   const bool defer_lower = !check_crv && chain_run
      && run_args_override_elab(next_cmd + 1, argc, argv, state);

   if (chain_run)
      preset_run_plusargs(next_cmd + 1, argc, argv);

   reheat_set_skip_elab_lower(defer_lower);
   tree_t e = elab(tops, ntops, state->jit, state->registry, state->mir,
                   state->cover, annot, state->model);
   reheat_set_skip_elab_lower(false);

   if (annot != NULL) {
      if (e != NULL) {
         sdf_annot_finish(annot);

         if (dump_sdf_records) {
            text_buf_t *tb = tb_new();
            sdf_annot_dump(annot, tb);
            fputs(tb_get(tb), stdout);
            tb_free(tb);
         }
      }

      sdf_annot_free(annot);
   }

   if (e == NULL) {
      reheat_take_elab_deferred();
      return EXIT_FAILURE;
   }

   if (elab_vhdl_top_has_vlog() || elab_vhdl_top_uses_core()) {
      model_free(state->model);
      if (jit_free(state->jit)) {
         unit_registry_free(state->registry);
         mir_context_free(state->mir);
      }
      vlog_lower_forget_context();
      vhdl_island_lower_forget();
      svcore_reset();
      dpi_forget_design();

      state->mir      = mir_context_new();
      state->registry = unit_registry_new(state->mir);
      state->jit      = get_jit(state);
      state->model    = model_new(state->jit, state->cover);
      vlog_set_fold_context(state->mir, state->jit);

      if (defer_lower)
         reheat_mark_elab_deferred(true);
      else
         reheat_lower_at_elab(e, state->registry, state->mir, state->cover,
                              state->model);
   }

   meta.debug_stmts = opt_get_int(OPT_DEBUG_STMTS);
   meta.black_boxes = elab_black_boxes() > 0;
   meta.rtl_islands = opt_get_int(OPT_RTL_ISLANDS);
   if (meta.rtl_islands == RTL_ISLANDS_HIER
       && opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_FAST)
      meta.rtl_islands = RTL_ISLANDS_META_SVSIM;
   // --sv-engine=auto: a flag of its own, so that a library read by a
   // version without it runs in the RTL islands
   meta.sv_auto = meta.rtl_islands == RTL_ISLANDS_HIER
      && opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_AUTO;
   meta.sv_core = meta.rtl_islands == RTL_ISLANDS_HIER
      && opt_get_int(OPT_SV_ENGINE) == SV_ENGINE_CORE;
   meta.vhdl_engine = (uint8_t)opt_get_int(OPT_VHDL_ENGINE);
   if (meta.vhdl_engine == VHDL_ENGINE_AUTO
       && !elab_vhdl_top_uses_core()
       && !elab_vhdl_top_has_vlog()) {
      bool vlog_root = false;
      for (int i = 0; i < tree_stmts(e); i++) {
         tree_t s = tree_stmt(e, i);
         if (tree_kind(s) == T_BLOCK && tree_decls(s) > 0) {
            tree_t d0 = tree_decl(s, 0);
            if (tree_kind(d0) == T_HIER && tree_subkind(d0) == T_VERILOG) {
               vlog_root = true;
               break;
            }
         }
      }
      if (!vlog_root)
         meta.vhdl_engine = VHDL_ENGINE_ISLANDS;
   }
   if (meta.sv_auto) {
      // Chosen at the end of elab() from the analyses the elaboration
      // made, and kept in the design so that a run does not choose again
      meta.sv_auto_kept = true;
      svsim_auto_report();
   }
   meta.two_state = opt_get_int(OPT_TWO_STATE);
   meta.island_spec = opt_get_int(OPT_ISLAND_SPEC);
   meta.no_specify = opt_get_int(OPT_NO_SPECIFY);
   meta.no_timing_checks = opt_get_int(OPT_NO_TIMING_CHECKS);
   meta.delay_select = opt_get_int(OPT_DELAY_SELECT);
   meta.two_state_time0 = opt_get_int(OPT_TWO_STATE_TIME0)
      && meta.two_state != TWO_STATE_OFF;

   lib_put_meta(state->work, e, &meta);

   progress("elaborating design");

   vhpi_run_callbacks(vhpiCbEndOfElaboration);

   if (error_count() > 0) {
      svcore_clear_pending_precompile();
      reheat_take_elab_deferred();
      return EXIT_FAILURE;
   }

   if (check_crv) {
      // Subprograms and processes are normally lowered when they first run
      // so that unsupported constructs are reported part way through a
      // simulation
      jit_lower_file(state->jit, check_all_files, NULL);
      progress("lowering all code");

      if (error_count() > 0) {
         svcore_clear_pending_precompile();
         reheat_take_elab_deferred();
         return EXIT_FAILURE;
      }
   }

   bool persisted = false;
   bool mir_released = false;
   if (!no_save) {
      lib_save(state->work);
      progress("saving library");

      if (!check_crv && error_count() == 0
          && mir_persist_has_elab_meta(state->mir)) {
         const bool release = next_cmd >= argc;
         persisted = release
            ? mir_persist_write_release(state->work, e, state->mir)
            : mir_persist_write(state->work, e, state->mir);
         mir_released = release;
         if (persisted)
            progress("persisting lowered MIR");
      }
      if (!persisted)
         mir_persist_unlink(state->work, e);
   }

   if (reheat_take_elab_deferred()) {
      model_free(state->model);
      state->model = NULL;
   }

   if (state->cover != NULL) {
      fbuf_t *f = fbuf_open(meta.cover_file, FBUF_OUT, FBUF_CS_NONE);
      if (f == NULL)
         fatal_errno("failed to open coverage database: %s", meta.cover_file);

      cover_write(state->cover, f, COV_DUMP_ELAB);
      fbuf_close(f, NULL);

      progress("dumping coverage data");
   }

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   if (argc <= 1) {
      svcore_reset();
      if (state->model != NULL) {
         model_free(state->model);
         state->model = NULL;
      }
   }
   if (opt_get_int(OPT_FAST_COMPILE))
      svcore_clear_pending_precompile();
   else if (mir_released) {
      if (svcore_has_pending_precompile())
         svcore_run_deferred_precompile(NULL);
      else
         svcore_clear_pending_precompile();
   }
   else
      svcore_run_deferred_precompile(state->mir);

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static uint64_t parse_time(const char *str)
{
   char     unit[4];
   unsigned base;
   uint64_t mult = 1;

   if (sscanf(str, "%u%3s", &base, unit) != 2)
      fatal("invalid time format: %s", str);

   if      (strcmp(unit, "fs") == 0)  mult = 1;
   else if (strcmp(unit, "ps") == 0)  mult = 1000;
   else if (strcmp(unit, "ns") == 0)  mult = 1000000;
   else if (strcmp(unit, "us") == 0)  mult = 1000000000;
   else if (strcmp(unit, "ms") == 0)  mult = 1000000000000;
   else if (strcmp(unit, "sec") == 0) mult = 1000000000000000;
   else
      fatal("invalid unit: %s", unit);

   return base * mult;
}

static int parse_int(const char *str)
{
   char *eptr = NULL;
   int n = strtol(str, &eptr, 0);
   if (str == NULL || *str == '\0' || eptr == NULL || eptr == str
       || *eptr != '\0')
      fatal("invalid integer: %s", str);
   return n;
}

static ieee_warnings_t parse_ieee_warnings(const char *str)
{
   if (strcasecmp(str, "off") == 0)
      return IEEE_WARNINGS_OFF;
   else if (strcasecmp(str, "on") == 0)
      return IEEE_WARNINGS_ON;
   else if (strcasecmp(str, "off-at-0") == 0)
      return IEEE_WARNINGS_OFF_AT_0;
   else
      fatal("specify 'on', 'off' or 'off-at-0' instead of '%s'", str);
}

static vhdl_severity_t parse_severity(const char *str)
{
   if (strcasecmp(str, "note") == 0)
      return SEVERITY_NOTE;
   else if (strcasecmp(str, "warning") == 0)
      return SEVERITY_WARNING;
   else if (strcasecmp(str, "error") == 0)
      return SEVERITY_ERROR;
   else if (strcasecmp(str, "failure") == 0)
      return SEVERITY_FAILURE;
   else
      fatal("invalid severity level: %s", str);
}

static void parse_exit_severity(const char *str)
{
   const vhdl_severity_t s = parse_severity(optarg);
   set_exit_severity(s);
   set_status_severity(s);
}

static void parse_stderr_severity(const char *str)
{
   diag_level_t level;
   if (strcasecmp(str, "none") == 0)
      level = DIAG_FATAL + 1;  // No messages to stderr
   else
      level = get_diag_severity(parse_severity(optarg));

   opt_set_int(OPT_STDERR_LEVEL, level);
}

static int parse_stop_delta(const char *str)
{
   const int ival = parse_int(str);
   if (ival < 1)
      fatal("$bold$--stop-delta$$ argument must be greater than zero");
   else if (ival > DELTA_CYCLE_MAX) {
      warnf("the maxmimum number of supported delta cycles is %d",
            DELTA_CYCLE_MAX);
      return DELTA_CYCLE_MAX;
   }
   else
      return ival;
}

static void ctrl_c_handler(void *arg)
{
   rt_model_t *model = arg;
   rt_status_note_interrupt();
   model_interrupt(model);
}

static jit_t *get_jit(cmd_state_t *state)
{
   jit_t *jit = jit_new(state->registry, state->mir);

#if defined HAVE_LLVM && 1
   jit_register_llvm_plugin(jit);
#elif defined ARCH_X86_64 && 0
   jit_register_native_plugin(jit);
#endif

   _std_standard_init();
   _std_env_init();
   _std_reflection_init();
   _file_io_init();
   _nvc_sim_pkg_init();

   return jit;
}

static int plusarg_cmp(const void *lptr, const void *rptr)
{
   const char *lstr = *(const char **)lptr;
   const char *rstr = *(const char **)rptr;

   if (lstr[0] == '+' && rstr[0] != '+')
      return -1;
   else if (lstr[0] != '+' && rstr[0] == '+')
      return 1;
   else
      return lptr - rptr;
}

static cover_data_t *load_coverage(const unit_meta_t *meta)
{
   if (meta->cover_file == NULL)
      return NULL;

   fbuf_t *f = fbuf_open(meta->cover_file, FBUF_IN, FBUF_CS_NONE);
   if (f == NULL)
      fatal_errno("failed to open coverage database: %s", meta->cover_file);

   cover_data_t *db = cover_read(f, 0);

   fbuf_close(f, NULL);
   return db;
}

static void emit_coverage(const unit_meta_t *meta, jit_t *j, cover_data_t *db)
{
   assert(meta->cover_file != NULL);

   fbuf_t *f = fbuf_open(meta->cover_file, FBUF_OUT, FBUF_CS_NONE);
   if (f == NULL)
      fatal_errno("failed to open coverage database: %s", meta->cover_file);

   cover_write(db, f, COV_DUMP_RUNTIME);

   fbuf_close(f, NULL);
}

static void enable_ieee_warnings_cb(rt_model_t *m, void *ctx)
{
   cmd_state_t *state = ctx;

   assert(opt_get_int(OPT_IEEE_WARNINGS) == IEEE_WARNINGS_OFF_AT_0);
   opt_set_int(OPT_IEEE_WARNINGS, IEEE_WARNINGS_ON);

   ident_t pkg_name = ident_new("NVC.SIM_PKG");
   ident_t var_name = ident_new("IEEE_NO_WARNING");

   jit_handle_t handle = jit_lazy_compile(state->jit, pkg_name);
   void *pkg = jit_link(state->jit, handle);

   uint8_t *ptr = jit_get_frame_var(state->jit, handle, pkg, var_name);
   assert(ptr != NULL);
   assert(*ptr == 1);

   *ptr = 0;
}

static void imply_wave_glob_cb(const char *glob, bool include, void *ctx)
{
   access_imply_wave_glob(glob, include, "--wave");
}

static bool block_has_verilog(tree_t b)
{
   const int ndecls = tree_decls(b);
   for (int i = 0; i < ndecls; i++) {
      if (tree_kind(tree_decl(b, i)) == T_VERILOG)
         return true;
   }

   const int nstmts = tree_stmts(b);
   for (int i = 0; i < nstmts; i++) {
      tree_t s = tree_stmt(b, i);
      switch (tree_kind(s)) {
      case T_VERILOG:
         return true;
      case T_BLOCK:
         if (block_has_verilog(s))
            return true;
         break;
      default:
         break;
      }
   }

   return false;
}

static int run_cmd(int argc, char **argv, cmd_state_t *state)
{
   // Reports from the simulation keep their text form
   if (get_message_style() == MESSAGE_JSON)
      set_message_style(MESSAGE_FULL);

   static struct option long_options[] = {
      { "trace",         no_argument,       0, 't' },
      { "profile",       optional_argument, 0, 'p' },
      { "stop-time",     required_argument, 0, 's' },
      { "status-file",   required_argument, 0, OPT_CLI_STATUS_FILE },
      { "stats",         no_argument,       0, 'S' },
      { "wave",          optional_argument, 0, 'w' },
      { "stop-delta",    required_argument, 0, 'd' },
      { "format",        required_argument, 0, 'f' },
      { "include",       required_argument, 0, 'i' },
      { "ieee-warnings", required_argument, 0, 'I' },   // DEPRECATED 1.16
      { "ieee-warn-limit", required_argument, 0, OPT_CLI_IEEE_WARN_LIMIT },
      { "exclude",       required_argument, 0, 'e' },
      { "exit-severity", required_argument, 0, 'x' },
      { "dump-arrays",   optional_argument, 0, 'a' },
      { "dump-arrays-bits", required_argument, 0, OPT_CLI_DUMP_ARRAYS_BITS },
      { "load",          required_argument, 0, 'l' },
      { "sv-lib",        required_argument, 0, 'Q' },
      { "vhpi-debug",    no_argument,       0, 'D' },
      { "vhpi-trace",    no_argument,       0, 'T' },
      { "gtkw",          optional_argument, 0, 'g' },
      { "wave-flush",    required_argument, 0, 'F' },
      { "surfer",        optional_argument, 0, 'U' },
      { "shuffle",       no_argument,       0, 'H' },
      { "debug-stmts",   no_argument,       0, 'B' },
      { "jit-cache",     required_argument, 0, OPT_CLI_JIT_CACHE },
      { "no-jit-cache",  no_argument,       0, OPT_CLI_NO_JIT_CACHE },
      { "jit-cache-dir", required_argument, 0, OPT_CLI_JIT_CACHE_DIR },
      { "fast-compile",  no_argument,       0, OPT_CLI_FAST_COMPILE },
      { "jit-tier2",     required_argument, 0, OPT_CLI_JIT_TIER2 },
      { "island-fast",   no_argument,       0, OPT_CLI_ISLAND_FAST },
      { "no-island-fast",no_argument,       0, OPT_CLI_NO_ISLAND_FAST },
      { "no-island-spec",no_argument,       0, OPT_CLI_NO_ISLAND_SPEC },
      { "no-2state-time0", no_argument,     0, OPT_CLI_NO_TWO_STATE_TIME0 },
      { "strict-timing-checks", no_argument, 0, OPT_CLI_STRICT_TIMING_CHECKS },
      { "threads",       required_argument, 0, OPT_CLI_THREADS },
      { "report-order",  required_argument, 0, OPT_CLI_REPORT_ORDER },
      { "access",        required_argument, 0, OPT_CLI_ACCESS },
      { "access-file",   required_argument, 0, OPT_CLI_ACCESS_FILE },
      { "access-report", optional_argument, 0, OPT_CLI_ACCESS_REPORT },
      { "sparse-threshold", required_argument, 0, OPT_CLI_SPARSE_THRESHOLD },
      { 0, 0, 0, 0 }
   };

   wave_format_t wave_fmt = WAVE_FORMAT_FST;
   uint64_t      stop_time = TIME_HIGH;
   const char   *wave_fname = NULL;
   const char   *gtkw_fname = NULL;
   char         *pli_plugins LOCAL = NULL;
   const char   *status_fname = NULL;
   const char   *prof_fname = NULL;
   bool          clear_jit_cache = false;
   bool          dump_arrays_unbounded = false;
   bool          dump_arrays_bits_set = false;

   static bool have_run = false;
   if (have_run)
      fatal("multiple run commands are not supported");

   have_run = true;

   const int next_cmd = scan_cmd(2, argc, argv);

   int c, index = 0;
   const char *spec = ":w::l:gi";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("run", argv);
      case ':':
         missing_argument("run", argv);
      case 't':
         opt_set_int(OPT_RT_TRACE, 1);
         break;
      case 'p':
         if (optarg == NULL)
            prof_fname = "";
         else
            prof_fname = optarg;
         break;
      case 'T':
         opt_set_str(OPT_PLI_TRACE, "1");
         opt_set_int(OPT_PLI_DEBUG, 1);
         break;
      case 'D':
         opt_set_int(OPT_PLI_DEBUG, 1);
         break;
      case 's':
         stop_time = parse_time(optarg);
         break;
      case 'f':
         if (strcmp(optarg, "vcd") == 0)
            wave_fmt = WAVE_FORMAT_VCD;
         else if (strcmp(optarg, "fst") == 0)
            wave_fmt = WAVE_FORMAT_FST;
         else
            fatal("invalid waveform format: %s", optarg);
         break;
      case 'S':
         opt_set_int(OPT_RT_STATS, 1);
         break;
      case 'w':
         if (optarg == NULL)
            wave_fname = "";
         else
            wave_fname = optarg;
         break;
      case 'U':
         {
            // Load the nvc-surfer plugin and have it start Surfer
            const char *plugin = optarg ?: getenv("NVC_SURFER_PLUGIN")
               ?: default_surfer_plugin();
            pli_plugins = append_plugin(pli_plugins, plugin);
            setenv("NVC_SURFER_LAUNCH", "1", 1);
         }
         break;
      case 'F':
         {
            char *end;
            const double secs = strtod(optarg, &end);
            if (*end != '\0' || secs < 0.0)
               fatal("invalid --wave-flush interval: %s", optarg);
            wave_set_flush_interval(secs);
         }
         break;
      case 'g':
         if (optarg == NULL)
            gtkw_fname = "";
         else
            gtkw_fname = optarg;
         break;
      case 'd':
         opt_set_int(OPT_STOP_DELTA, parse_stop_delta(optarg));
         break;
      case 'i':
         wave_include_glob(optarg);
         break;
      case 'e':
         wave_exclude_glob(optarg);
         break;
      case 'l':
         pli_plugins = append_plugin(pli_plugins, optarg);
         break;
      case 'Q':
         dpi_add_lib(optarg);
         break;
      case 'x':
         parse_exit_severity(optarg);
         break;
      case 'I':
         {
            const ieee_warnings_t on = parse_ieee_warnings(optarg);

            // TODO: add an unconditional warning after 1.16
            if (state->jit != NULL && opt_get_int(OPT_IEEE_WARNINGS) != on)
               warnf("the $bold$--ieee-warnings$$ option may have no effect "
                     "as the IEEE packages have already been initialised, pass "
                     "$bold$--ieee-warnings$$ as a global option instead");

            opt_set_int(OPT_IEEE_WARNINGS, on);
         }
         break;
      case 'a':
         if (optarg == NULL) {
            opt_set_int(OPT_DUMP_ARRAYS, INT_MAX);
            dump_arrays_unbounded = true;
         }
         else {
            opt_set_int(OPT_DUMP_ARRAYS, parse_int(optarg));
            dump_arrays_unbounded = false;
         }
         break;
      case 'B':
         opt_set_int(OPT_DEBUG_STMTS, 1);
         break;
      case 'H':
         warnf("the $bold$--shuffle$$ option is intended for debug use only "
               "and may introduce significant performance overhead as well "
               "as non-deterministic behaviour");
         opt_set_int(OPT_SHUFFLE_PROCS, 1);
         break;
      case OPT_CLI_JIT_CACHE:
         parse_jit_cache_option(optarg, &clear_jit_cache);
         break;
      case OPT_CLI_NO_JIT_CACHE:
         opt_set_int(OPT_JIT_CACHE, 0);
         break;
      case OPT_CLI_JIT_CACHE_DIR:
         opt_set_str(OPT_JIT_CACHE_DIR, optarg);
         break;
      case OPT_CLI_FAST_COMPILE:
         enable_fast_compile_mode();
         break;
      case OPT_CLI_JIT_TIER2:
         parse_jit_tier2_option(optarg);
         break;
      case OPT_CLI_ISLAND_FAST:
         opt_set_int(OPT_ISLAND_FAST, 1);
         break;
      case OPT_CLI_NO_ISLAND_FAST:
         opt_set_int(OPT_ISLAND_FAST, 0);
         break;
      case OPT_CLI_NO_ISLAND_SPEC:
         opt_set_int(OPT_ISLAND_SPEC, 0);
         break;
      case OPT_CLI_IEEE_WARN_LIMIT:
         opt_set_int(OPT_IEEE_WARN_LIMIT, parse_int(optarg));
         break;
      case OPT_CLI_STRICT_TIMING_CHECKS:
         opt_set_int(OPT_STRICT_TIMING_CHECKS, 1);
         break;
      case OPT_CLI_NO_TWO_STATE_TIME0:
         set_two_state_time0(false);
         break;
      case OPT_CLI_THREADS:
         parse_threads_option(optarg);
         break;
      case OPT_CLI_REPORT_ORDER:
         if (strcasecmp(optarg, "stable") == 0)
            opt_set_int(OPT_REPORT_ORDER, REPORT_ORDER_STABLE);
         else if (strcasecmp(optarg, "immediate") == 0)
            opt_set_int(OPT_REPORT_ORDER, REPORT_ORDER_IMMEDIATE);
         else
            fatal("invalid $bold$--report-order$$ option '%s' "
                  "(expected stable or immediate)", optarg);
         break;
      case OPT_CLI_ACCESS:
         access_add_option(optarg, "--access");
         break;
      case OPT_CLI_ACCESS_FILE:
         access_add_file(optarg);
         break;
      case OPT_CLI_ACCESS_REPORT:
         access_set_report(optarg);
         break;
      case OPT_CLI_DUMP_ARRAYS_BITS:
         // Zero for no limit
         opt_set_size(OPT_DUMP_ARRAYS_BITS,
                      strcmp(optarg, "0") == 0 ? 0 : parse_size(optarg));
         dump_arrays_bits_set = true;
         break;
      case OPT_CLI_SPARSE_THRESHOLD:
         parse_sparse_threshold_option(optarg);
         break;
      case OPT_CLI_STATUS_FILE:
         if (*optarg == '\0')
            fatal("invalid $bold$--status-file$$: path cannot be empty");
         status_fname = optarg;
         break;
      default:
         should_not_reach_here();
      }
   }

   if (dump_arrays_unbounded && !dump_arrays_bits_set)
      opt_set_size(OPT_DUMP_ARRAYS_BITS, 0);

   if (clear_jit_cache)
      jit_cache_clear();

   // Shuffle the arguments to put all the plusargs first
   qsort(argv + optind, next_cmd - optind, sizeof(char *), plusarg_cmp);

   int nplusargs = 0;
   char **plusargs = argv + optind;
   for (int i = optind; i < next_cmd; i++) {
      if (argv[i][0] == '+')
         nplusargs++, optind++;
   }

   set_top_level(argv, next_cmd, state);

   ident_t ename = ident_prefix(state->top_level, well_known(W_ELAB), '.');

   const unit_meta_t *meta = NULL;
   object_t *obj = lib_get_generic(state->work, ename, &meta);
   if (obj == NULL)
      fatal_not_elaborated(state);

   tree_t top = tree_from_object(obj);
   assert(top != NULL);

   opt_set_int(OPT_NO_COLLAPSE, meta->no_collapse);

   if (meta->black_boxes)
      fatal("%s contains black boxes for missing units and cannot be run: "
            "elaborate it again without --black-box-missing once the units "
            "are available", istr(state->top_level));

   // The code is generated when the design is run: statement probes are
   // wanted if the design was elaborated with --debug-stmts
   if (meta->debug_stmts)
      opt_set_int(OPT_DEBUG_STMTS, 1);
   // --sv-engine=fast is stored in the spare value of the rtl_islands
   // field: the engine is used as elaborated
   if (meta->rtl_islands == RTL_ISLANDS_META_SVSIM) {
      opt_set_int(OPT_RTL_ISLANDS, RTL_ISLANDS_HIER);
      opt_set_int(OPT_SV_ENGINE, SV_ENGINE_FAST);
   }
   else {
      opt_set_int(OPT_RTL_ISLANDS, meta->rtl_islands);
      opt_set_int(OPT_SV_ENGINE, meta->sv_core ? SV_ENGINE_CORE
                  : meta->sv_auto ? SV_ENGINE_AUTO : SV_ENGINE_ISLANDS);
   }
   opt_set_int(OPT_VHDL_ENGINE, meta->vhdl_engine);
   // --sv-engine=auto: the engines chosen when the design was elaborated
   if (meta->sv_auto && meta->sv_auto_kept)
      svsim_auto_restore(top);
   const char *env_2s = getenv("NVC_2STATE");
   const bool two_state_explicit =
      two_state_given || (env_2s != NULL && *env_2s != '\0');
   if (meta->two_state && !two_state_explicit)
      opt_set_int(OPT_TWO_STATE, meta->two_state);
   // The time-0 run as elaborated, unless turned off for this run
   if (meta->two_state && opt_get_int(OPT_TWO_STATE) != TWO_STATE_OFF)
      opt_set_int(OPT_TWO_STATE_TIME0,
                  meta->two_state_time0 && opt_get_int(OPT_TWO_STATE_TIME0));
   check_two_state_time0();
   // Speculative two-state islands: as elaborated, unless turned off for
   // this run (--no-island-spec or NVC_ISLAND_SPEC=0)
   opt_set_int(OPT_ISLAND_SPEC,
               meta->island_spec && opt_get_int(OPT_ISLAND_SPEC));
   // Part of the code depends on these options: as elaborated
   opt_set_int(OPT_NO_SPECIFY, meta->no_specify);
   opt_set_int(OPT_NO_TIMING_CHECKS, meta->no_timing_checks);
   opt_set_int(OPT_DELAY_SELECT, meta->delay_select);

   wave_dumper_t *dumper = NULL;
   if (wave_fname != NULL) {
      const char *name_map[] = { "FST", "VCD" };
      const char *ext_map[]  = { "fst", "vcd" };
      char *tmp LOCAL = NULL, *tmp2 LOCAL = NULL;

      if (*wave_fname == '\0') {
         tmp = xasprintf("%s.%s", state->top_level_arg, ext_map[wave_fmt]);
         wave_fname = tmp;
         notef("writing %s waveform data to %s", name_map[wave_fmt], tmp);
      }

      if (gtkw_fname != NULL && *gtkw_fname == '\0') {
         tmp2 = xasprintf("%s.gtkw", state->top_level_arg);
         gtkw_fname = tmp2;
      }

      wave_include_file(argv[optind]);
      dumper = wave_dumper_new(wave_fname, gtkw_fname, top, wave_fmt);

      // The dump reads what it writes: every signal unless include or
      // exclude globs select some
      access_imply_wave_glob(NULL, true, "--wave");
      wave_glob_iter(imply_wave_glob_cb, NULL);
   }
   else if (gtkw_fname != NULL)
      warnf("$bold$--gtkw$$ option has no effect without $bold$--wave$$");

   if (opt_get_size(OPT_HEAP_SIZE) < 0x100000)
      warnf("recommended heap size is at least 1M");

   if (state->cover == NULL)
      state->cover = load_coverage(meta);

   // Run options which need every signal unless --access says otherwise
   if (pli_plugins != NULL || state->plugins != NULL)
      access_imply_full("--load");
   if (opt_get_int(OPT_DEBUG_STMTS))
      access_imply_full("--debug-stmts");
   if (cover_enabled(state->cover, COVER_MASK_STMT | COVER_MASK_BRANCH
                     | COVER_MASK_EXPRESSION | COVER_MASK_TOGGLE
                     | COVER_MASK_STATE))
      access_imply_read_all("--cover");
   access_finalise();

   if (prof_fname != NULL) {
      rt_prof_enable(prof_fname);
      code_cache_prof_register_all();
   }

   if (state->mir == NULL)
      state->mir = mir_context_new();

   if (state->registry == NULL)
      state->registry = unit_registry_new(state->mir);

   if (state->jit == NULL)
      state->jit = get_jit(state);

   if (state->vhpi == NULL)
      state->vhpi = vhpi_context_new();

   if (state->vpi == NULL)
      state->vpi = vpi_context_new();

   if (nplusargs > 0)
      vpi_set_plusargs(nplusargs, plusargs);

   // The slow island dispatch runs the whole design of --sv-engine=fast
   // in RTL islands (with -e and -r in one command elaborate() decides it
   // from the run options).  Waveforms and VPI/VHPI libraries do not:
   // they observe svsim nets through their kernel signals, which svsim
   // keeps current from the time the observer attaches.
   vlog_svsim_set_run_fallback(!opt_get_int(OPT_ISLAND_FAST));

   prepare_run_variant(state, top, state->cover);

   vlog_sparse_plan_t *sparse_plan = NULL;
   vlog_sparse_plan_t *saved_sparse = vlog_sparse_plan_current();
   if (saved_sparse == NULL) {
      sparse_plan = vlog_sparse_plan_build(top);
      vlog_sparse_plan_set_current(sparse_plan);
   }

   svsim_plan_t *access_plan = access_plan_new(top);

   ensure_model_for_run(state, top, state->cover, access_plan);

   access_plan = access_plan_ready(access_plan);

   // The engines --sv-engine=auto chose while the design was elaborated
   // (-e and -r in one command) or lowered
   svsim_auto_report();

   if (nplusargs > 0)
      vhpi_set_plusargs(state->vhpi, nplusargs, plusargs);

   if (pli_plugins != NULL || state->plugins != NULL) {
      vhpi_context_initialise(state->vhpi, top, state->model, state->jit);
      vpi_context_initialise(state->vpi, top, state->model, state->jit,
                             nplusargs, plusargs);
   }
   else if (nplusargs > 0 && !block_has_verilog(top))
      warnf("found plusargs on command line but no VHPI plugin was loaded");

   if (pli_plugins != NULL)
      vhpi_load_plugins(pli_plugins);

   dpi_load_libs();

   set_ctrl_c_handler(ctrl_c_handler, state->model);

   if (prof_fname != NULL)
      rt_prof_start();

   model_reset(state->model);

   if (pli_plugins == NULL && state->plugins == NULL && !dpi_has_libs()
       && access_plan != NULL && !svsim_plan_needs_runtime(access_plan)) {
      svsim_plan_free(access_plan);
      access_plan = NULL;
   }

   if (dumper != NULL)
      wave_dumper_restart(dumper, state->model, state->jit);

   if (opt_get_int(OPT_IEEE_WARNINGS) == IEEE_WARNINGS_OFF_AT_0)
      model_set_phase_cb(state->model, END_TIME_STEP,
                         enable_ieee_warnings_cb, state);

   rt_status_t *status = rt_status_start(status_fname, state->model, stop_time);

   model_run(state->model, stop_time);

   if (prof_fname != NULL)
      rt_prof_stop();

   set_ctrl_c_handler(NULL, NULL);

   jit_ieee_warn_summary();

   if (prof_fname != NULL)
      rt_prof_report();

   const int rc = model_exit_status(state->model);

   rt_status_stop(status, rc);

   if (dumper != NULL)
      wave_dumper_free(dumper);

   if (state->cover != NULL)
      emit_coverage(meta, state->jit, state->cover);

   vhpi_context_free(state->vhpi);
   state->vhpi = NULL;

   vpi_context_free(state->vpi);
   state->vpi = NULL;

   model_free(state->model);
   state->model = NULL;

   svsim_plan_free(access_plan);

   if (sparse_plan != NULL) {
      vlog_sparse_plan_set_current(saved_sparse);
      vlog_sparse_plan_free(sparse_plan);
   }

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return rc == 0 && argc > 1 ? process_command(argc, argv, state) : rc;
}

static svsim_plan_t *access_plan_new(tree_t top)
{
   // The plan of signal visibility is made before the design is lowered:
   // the svsim lowering leaves out the kernel signals of hidden nets

   const bool full = access_is_full(NULL);
   if (full && access_report_file() == NULL)
      return NULL;

   svsim_plan_t *p = svsim_plan_build(top);
   if (!full)
      svsim_plan_set_current(p);

   return p;
}

static svsim_plan_t *access_plan_ready(svsim_plan_t *p)
{
   // After the lowering: the report, and the plan the run-time checks use

   if (p == NULL)
      return NULL;

   svsim_plan_finalise(p);

   const char *report = access_report_file();
   if (report != NULL && *report != '\0') {
      FILE *f = fopen(report, "w");
      if (f == NULL)
         fatal_errno("cannot create %s", report);
      svsim_plan_report(p, f);
      fclose(f);
   }
   else if (report != NULL)
      svsim_plan_report(p, stdout);

   if (access_is_full(NULL)) {
      svsim_plan_free(p);
      return NULL;
   }

   access_print_notes();
   return p;
}

static int print_deps_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { 0, 0, 0, 0 }
   };

   opt_set_int(OPT_MAKE_DEPS_ONLY, 1);

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0: break;  // Set a flag
      case '?': bad_option("--print-deps", argv);
      case ':': missing_argument("--print-deps", argv);
      default: abort();
      }
   }

   const int count = next_cmd - optind;
   object_t **targets = NULL;
   if (count > 0)
      targets = xmalloc_array(count, sizeof(object_t *));

   for (int i = optind; i < next_cmd; i++) {
      ident_t name = to_unit_name(argv[i]);
      ident_t elab = ident_prefix(name, well_known(W_ELAB), '.');
      if ((targets[i - optind] = lib_get_generic(state->work, elab, NULL)) == NULL) {
         if ((targets[i - optind] = lib_get_generic(state->work, name, NULL)) == NULL)
            fatal("cannot find unit %s in library %s",
                  istr(name), istr(lib_name(state->work)));
      }
   }

   make(targets, count, stdout);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int make_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "deps-only", no_argument, 0, 'd' },
      { "posix",     no_argument, 0, 'p' },
      { 0, 0, 0, 0 }
   };

   warnf("the $bold$--make$$ command is deprecated and may be repurposed in a "
         "future release");
   notef("use $bold$--print-deps$$ to print Makefile dependencies instead");

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case 'd':
         opt_set_int(OPT_MAKE_DEPS_ONLY, 1);
         break;
      case 'p':
         // Does nothing
         break;
      case '?':
         bad_option("make", argv);
      case ':':
         missing_argument("make", argv);
      default:
         abort();
      }
   }

   const int count = next_cmd - optind;
   object_t **targets = count > 0
      ? xmalloc_array(count, sizeof(object_t *)) : NULL;

   for (int i = optind; i < next_cmd; i++) {
      ident_t name = to_unit_name(argv[i]);
      ident_t elab = ident_prefix(name, well_known(W_ELAB), '.');
      if ((targets[i - optind] = lib_get_generic(state->work, elab, NULL)) == NULL) {
         if ((targets[i - optind] = lib_get_generic(state->work, name, NULL)) == NULL)
            fatal("cannot find unit %s in library %s",
                  istr(name), istr(lib_name(state->work)));
      }
   }

   make(targets, count, stdout);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static void list_walk_fn(lib_t lib, ident_t ident, int kind, void *context)
{
   const char *pretty = "???";
   switch (kind) {
   case T_ELAB: pretty = "Elaborated"; break;
   case T_ARCH: pretty = "Architecture"; break;
   case T_ENTITY: pretty = "Entity"; break;
   case T_PACKAGE: pretty = "Package"; break;
   case T_PACK_BODY: pretty = "Package body"; break;
   case T_PACK_INST: pretty = "Instantiated package"; break;
   case T_CONFIGURATION: pretty = "Configuration"; break;
   case T_CONTEXT: pretty = "Context"; break;
   case T_VUNIT: pretty = "Verification unit"; break;
   case T_LAST_TREE_KIND: pretty = "Verilog"; break;
   }

   printf("%-30s  : %s\n", istr(ident), pretty);
}

static int list_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("list", argv);
      case ':':
         missing_argument("list", argv);
      default:
         abort();
      }
   }

   lib_walk_index(state->work, list_walk_fn, NULL);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int init_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("init", argv);
      case ':':
         missing_argument("init", argv);
      }
   }

   if (argc != optind)
      fatal("$bold$--init$$ command takes no positional arguments");

   lib_save(state->work);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static void list_packages(void)
{
   LOCAL_TEXT_BUF tb = tb_new();
   get_libexec_dir(tb);

   DIR *dir = opendir(tb_get(tb));
   tb_rewind(tb);

   if (dir != NULL) {
      struct dirent *d;
      while ((d = readdir(dir))) {
         if (strncmp(d->d_name, "install-", 8))
            continue;

         const char *dot = strrchr(d->d_name, '.');
         if (dot == NULL)
            continue;

         const int nchar = dot - d->d_name - 8;
         tb_printf(tb, " %.*s", nchar, d->d_name + 8);
      }

      closedir(dir);
   }

   notef("the following packages can be installed:%s", tb_get(tb));
}

static int install_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "dest", required_argument, 0, 'd' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("install", argv);
      case ':':
         missing_argument("install", argv);
      case 'd':
         setenv("NVC_INSTALL_DEST", optarg , 1);
         break;
      }
   }

   if (argc == optind) {
      errorf("missing argument to $bold$--install$$ command");
      list_packages();
      return EXIT_FAILURE;
   }

   LOCAL_TEXT_BUF tb = tb_new();
   if (get_exe_path(tb))
      setenv("NVC", tb_get(tb), 1);

   if (state->user_set_std)
      setenv("NVC_STD", standard_text(standard()), 1);

   for (int i = optind; i < next_cmd; i++) {
      tb_rewind(tb);
      get_libexec_dir(tb);
      tb_printf(tb, DIR_SEP "install-%s.sh", argv[i]);

      file_info_t info;
      if (!get_file_info(tb_get(tb), &info) || info.type != FILE_REGULAR) {
         errorf("%s is not an executable script", tb_get(tb));
         list_packages();
         return EXIT_FAILURE;
      }

      const char *args[] = {
#ifdef __MINGW32__
         "bash",
#endif
         tb_get(tb),
         NULL
      };
      run_program(args);
   }

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int syntax_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { 0, 0, 0, 0 }
   };

   warnf("the $bold$--syntax$$ command is deprecated, use "
         "$bold$-a --no-save$$ instead");

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("syntax", argv);
      case ':':
         missing_argument("syntax", argv);
      }
   }

   for (int i = optind; i < next_cmd; i++) {
      input_from_file(argv[i]);
      while (parse())
         ;
   }

   if (error_count() > 0)
      return EXIT_FAILURE;

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static const loc_t *nvc_tree_protect_loc(tree_t t)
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
            loc = nvc_tree_protect_loc(tree_decl(t, i));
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
   case T_BLOCK:
      {
         const int ng = tree_generics(t);
         for (int i = 0; i < ng; i++) {
            loc = tree_loc(tree_generic(t, i));
            if (loc_is_protected(loc))
               return loc;
         }
         const int np = tree_ports(t);
         for (int i = 0; i < np; i++) {
            loc = tree_loc(tree_port(t, i));
            if (loc_is_protected(loc))
               return loc;
         }
         const int nd = tree_decls(t);
         for (int i = 0; i < nd; i++) {
            tree_t d = tree_decl(t, i);
            if (tree_kind(d) == T_HIER && tree_has_ref(d)) {
               loc = nvc_tree_protect_loc(tree_ref(d));
               if (loc != NULL)
                  return loc;
            }
            else if (tree_kind(d) == T_VERILOG || tree_kind(d) == T_SIGNAL_DECL
                     || tree_kind(d) == T_VAR_DECL
                     || tree_kind(d) == T_CONST_DECL) {
               loc = nvc_tree_protect_loc(d);
               if (loc != NULL)
                  return loc;
            }
         }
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
      break;
   default:
      break;
   }
   return NULL;
}

static void dump_one_unit(ident_t name, bool add_elab, bool add_body)
{
   if (add_elab)
      name = ident_prefix(name, well_known(W_ELAB), '.');
   else if (add_body)
      name = ident_prefix(name, well_known(W_BODY), '-');

   object_t *obj = lib_get_generic(lib_work(), name, NULL);
   if (obj == NULL)
      fatal("%s not analysed", istr(name));

   tree_t t = tree_from_object(obj);
   if (t != NULL) {
      if (nvc_tree_protect_loc(t) != NULL)
         fatal("cannot dump protected design unit %s", istr(name));
      dump(t);
   }

   vlog_node_t v = vlog_from_object(obj);
   if (v != NULL) {
      if (vlog_unit_protect_loc(v) != NULL)
         fatal("cannot dump protected design unit %s", istr(name));
      vlog_dump(v, 0);
   }
}

static int dump_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "elab", no_argument, 0, 'E' },
      { "body", no_argument, 0, 'b' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   bool add_elab = false, add_body = false;
   int c, index = 0;
   const char *spec = ":Eb";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("dump", argv);
      case ':':
         missing_argument("dump", argv);
      case 'E':
         add_elab = true;
         break;
      case 'b':
         add_body = true;
         break;
      default:
         abort();
      }
   }

   if (optind == next_cmd) {
      if (state->top_level == NULL)
         fatal("missing top-level unit name");
      else
         dump_one_unit(state->top_level, add_elab, add_body);
   }
   else {
      for (int i = optind; i < next_cmd; i++)
         dump_one_unit(to_unit_name(argv[i]), add_elab, add_body);
   }

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int netlist_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "output",   required_argument, 0, 'o' },
      { "top-only", no_argument,       0, 't' },
      { "depth",    required_argument, 0, 'd' },
      { "evidence", no_argument,       0, 'e' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   const char *output = NULL;
   netlist_opts_t opts = { .max_depth = -1 };
   int c, index = 0;
   const char *spec = ":o:td:";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case '?':
         bad_option("netlist", argv);
      case ':':
         missing_argument("netlist", argv);
      case 'o':
         output = optarg;
         break;
      case 't':
         opts.max_depth = 0;
         break;
      case 'e':
         opts.evidence = true;
         break;
      case 'd':
         opts.max_depth = parse_int(optarg);
         if (opts.max_depth < 0)
            fatal("invalid depth '%s': must not be negative", optarg);
         break;
      default:
         abort();
      }
   }

   set_top_level(argv, next_cmd, state);

   ident_t ename = ident_prefix(state->top_level, well_known(W_ELAB), '.');
   object_t *obj = lib_get_generic(state->work, ename, NULL);
   if (obj == NULL)
      fatal_not_elaborated(state);

   tree_t top = tree_from_object(obj);
   assert(top != NULL);

   {
      uint32_t prid = 0;
      bool is_prot = false;
      const loc_t *ploc = nvc_tree_protect_loc(top);
      if (ploc == NULL && tree_stmts(top) == 1)
         ploc = nvc_tree_protect_loc(tree_stmt(top, 0));
      if (ploc != NULL) {
         prid = loc_rights_id(ploc);
         is_prot = true;
      }
      if (is_prot) {
         const protect_rights_t *r = protect_get_rights(prid);
         if ((r->flags & (PROT_R_VIS_WAVES | PROT_R_VIS_VPI))
             != (PROT_R_VIS_WAVES | PROT_R_VIS_VPI))
            fatal("cannot export netlist for protected design unit %s",
                  istr(state->top_level));
      }
   }

   const conn_build_opts_t bopts = { .evidence = opts.evidence };
   conn_design_t *cd = conn_build_with(top, &bopts);
   if (cd == NULL)
      fatal("%s is not an elaborated design", istr(state->top_level));

   FILE *f = stdout;
   if (output != NULL && (f = fopen(output, "w")) == NULL)
      fatal_errno("%s", output);

   netlist_write(cd, &opts, f);

   if (fflush(f) != 0 || ferror(f))
      fatal("failed to write netlist");

   if (f != stdout)
      fclose(f);

   conn_free(cd);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int do_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0: break;  // Set a flag
      case '?': bad_option("do", argv);
      case ':': missing_argument("do", argv);
      default: abort();
      }
   }

   if (state->mir == NULL)
      state->mir = mir_context_new();

   if (state->registry == NULL)
      state->registry = unit_registry_new(state->mir);

   if (state->jit == NULL)
      state->jit = get_jit(state);

   if (state->vhpi == NULL)
      state->vhpi = vhpi_context_new();

   if (state->vpi == NULL)
      state->vpi = vpi_context_new();

#ifdef ENABLE_TCL
   if (optind < next_cmd && strpbrk(argv[optind], "./\\") == NULL) {
      ident_t unit_name = to_unit_name(argv[optind]);
      if (lib_get(state->work, unit_name) != NULL) {
         state->top_level_arg = argv[optind];
         state->top_level = unit_name;
         optind++;
      }
   }

   tree_t top = NULL;
   if (state->top_level != NULL) {
      ident_t ename = ident_prefix(state->top_level, well_known(W_ELAB), '.');
      top = lib_get(state->work, ename);
      if (top == NULL)
         fatal_not_elaborated(state);
   }

   access_imply_full("--do");
   access_finalise();

   svsim_plan_t *access_plan = top != NULL ? access_plan_new(top) : NULL;

   if (top != NULL)
      ensure_model_for_run(state, top, NULL, access_plan);

   access_plan = access_plan_ready(access_plan);

   if (state->model != NULL) {
      vhpi_context_initialise(state->vhpi, top, state->model, state->jit);
      vpi_context_initialise(state->vpi, top, state->model, state->jit,
                             0, NULL);
   }

   tcl_shell_t *sh = shell_new(top, state->jit, state->model);

   if (top != NULL)
      shell_reset(sh);

   if (optind == next_cmd)
      fatal("no script file specified");

   for (int i = optind; i < next_cmd; i++) {
      if (!shell_do(sh, argv[i])) {
         shell_free(sh);
         svsim_plan_free(access_plan);
         return EXIT_FAILURE;
      }
   }

   shell_free(sh);
   svsim_plan_free(access_plan);
#else
   fatal("compiled without TCL support");
#endif

   vhpi_context_free(state->vhpi);
   state->vhpi = NULL;

   vpi_context_free(state->vpi);
   state->vpi = NULL;

   if (get_vhdl_assert_exit_status() != 0)
      return EXIT_FAILURE;

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static int interact_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);
   int c, index = 0;
   const char *spec = ":";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0: break;  // Set a flag
      case '?': bad_option("do", argv);
      case ':': missing_argument("do", argv);
      default: abort();
      }
   }

   if (state->mir == NULL)
      state->mir = mir_context_new();

   if (state->registry == NULL)
      state->registry = unit_registry_new(state->mir);

   if (state->jit == NULL)
      state->jit = get_jit(state);

   if (state->vhpi == NULL)
      state->vhpi = vhpi_context_new();

   if (state->vpi == NULL)
      state->vpi = vpi_context_new();

#ifdef ENABLE_TCL
   if (optind < next_cmd)
      set_top_level(argv, next_cmd, state);

   tree_t top = NULL;
   if (state->top_level != NULL) {
      ident_t ename = ident_prefix(state->top_level, well_known(W_ELAB), '.');
      top = lib_get(state->work, ename);
      if (top == NULL)
         fatal_not_elaborated(state);
   }

   access_imply_full("-i");
   access_finalise();

   svsim_plan_t *access_plan = top != NULL ? access_plan_new(top) : NULL;

   if (top != NULL)
      ensure_model_for_run(state, top, NULL, access_plan);

   access_plan = access_plan_ready(access_plan);

   if (state->model != NULL) {
      vhpi_context_initialise(state->vhpi, top, state->model, state->jit);
      vpi_context_initialise(state->vpi, top, state->model, state->jit,
                             0, NULL);
   }

   tcl_shell_t *sh = shell_new(top, state->jit, state->model);
   if (top != NULL)
      shell_reset(sh);

   shell_interact(sh);

   shell_free(sh);
   svsim_plan_free(access_plan);
#else
   fatal("compiled without TCL support");
#endif

   vhpi_context_free(state->vhpi);
   state->vhpi = NULL;

   vpi_context_free(state->vpi);
   state->vpi = NULL;

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : EXIT_SUCCESS;
}

static uint32_t parse_cover_print_spec(char *str)
{
   uint32_t mask = 0;
   const char *delim = ",";
   for (char *tok = strtok(str, delim); tok; tok = strtok(NULL, delim)) {
      if (!strcmp(tok, "covered"))
         mask |= COVER_MASK_DONT_PRINT_COVERED;
      else if (!strcmp(tok, "uncovered"))
         mask |= COVER_MASK_DONT_PRINT_UNCOVERED;
      else if (!strcmp(tok, "excluded"))
         mask |= COVER_MASK_DONT_PRINT_EXCLUDED;
      else {
         diag_t *d = diag_new(DIAG_FATAL, NULL);
         diag_printf(d, "invalid option: '%s' for $bold$--dont-print$$", tok);
         diag_hint(d, NULL, "valid options are: 'covered', 'uncovered', "
                   "'excluded'");
         diag_emit(d);
         fatal_exit(EXIT_FAILURE);
      }
   }
   return mask;
}

static merge_mode_t parse_cover_merge_mode(char *str)
{
   if (strcmp(str, "intersect") == 0)
      return MERGE_INTERSECT;
   else if (strcmp(str, "union") == 0)
      return MERGE_UNION;
   else {
      diag_t *d = diag_new(DIAG_FATAL, NULL);
      diag_printf(d, "invalid option: '%s' for $bold$--merge-mode$$", str);
      diag_hint(d, NULL, "valid options are: 'union', 'intersect'");
      diag_emit(d);
      fatal_exit(EXIT_FAILURE);
   }

   return 0;
}

static int coverage_cmd(int argc, char **argv, cmd_state_t *state)
{
   warnf("the $bold$-c$$ sub-command is deprecated, use $bold$--cover-report$$ "
         "or $bold$--cover-merge$$ instead");

   static struct option long_options[] = {
      { "report",       required_argument, 0, 'r' },
      { "exclude-file", required_argument, 0, 'e' },
      { "export",       required_argument, 0, 'E' },
      { "merge",        required_argument, 0, 'm' },
      { "dont-print",   required_argument, 0, 'd' },
      { "item-limit",   required_argument, 0, 'l' },
      { "verbose",      no_argument,       0, 'V' },
      { 0, 0, 0, 0 }
   };

   const char *out_db = NULL, *rpt_file = NULL, *exclude_file = NULL;
   const char *export_file = NULL;
   int c, index;
   const char *spec = ":V";
   cover_mask_t rpt_mask = 0;
   int item_limit = 5000;

   while ((c = getopt_long(argc, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 'r':
         rpt_file = optarg;
         break;
      case 'm':
         out_db = optarg;
         break;
      case 'e':
         exclude_file = optarg;
         break;
      case 'E':
         export_file = optarg;
         break;
      case 'd':
         rpt_mask = parse_cover_print_spec(optarg);
         break;
      case 'l':
         item_limit = parse_int(optarg);
         break;
      case 'V':
         opt_set_int(OPT_VERBOSE, 1);
         break;
      case '?':
         bad_option("coverage", argv);
      case ':':
         missing_argument("coverage", argv);
      default:
         should_not_reach_here();
      }
   }

   progress("initialising");

   if (optind == argc)
      fatal("no input coverage database FILE specified");

   cover_data_t *merged = NULL;

   // Rest of inputs are coverage input files
   for (int i = optind; i < argc; i++) {
      fbuf_t *f = fbuf_open(argv[i], FBUF_IN, FBUF_CS_NONE);

      if (f != NULL) {
         progress("Loading input coverage database: %s", argv[i]);

         cover_data_t *db = cover_read(f, rpt_mask);
         if (i == optind)
            merged = db;
         else {
            cover_merge(merged, db, MERGE_UNION);
            cover_data_free(db);
         }
      }
      else
         fatal("Could not open coverage database: %s", argv[i]);

      fbuf_close(f, NULL);
   }

   if (out_db) {
      progress("Saving merged coverage database to: %s", out_db);
      fbuf_t *f = fbuf_open(out_db, FBUF_OUT, FBUF_CS_NONE);
      cover_write(merged, f, COV_DUMP_PROCESSING);
      fbuf_close(f, NULL);
   }

   if (exclude_file && merged) {
      progress("Loading exclude file: %s", exclude_file);
      cover_load_exclude_file(exclude_file, merged);
   }

   if (rpt_file && merged) {
      progress("Generating code coverage report.");
      cover_report(rpt_file, merged, item_limit);
   }

   if (export_file && merged) {
      progress("Exporting XML coverage report");

      FILE *f = create_file("%s", export_file);
      cover_export_cobertura(merged, f, NULL);
      fclose(f);
   }

   if (merged != NULL)
      cover_data_free(merged);

   return 0;
}

static cover_data_t *merge_coverage_files(int argc, int next_cmd, char **argv,
                                          cover_mask_t rpt_mask,
                                          merge_mode_t mode)
{
   // Merge all input coverage databases given on command line

   if (optind == next_cmd)
      fatal("no input coverage database specified");

   cover_data_t *merged = NULL;

   for (int i = optind; i < next_cmd; i++) {
      fbuf_t *f = fbuf_open(argv[i], FBUF_IN, FBUF_CS_NONE);
      if (f == NULL) {
         // Attempt to redirect the old file name to the new one
         // TODO: this should be removed at some point
         char *slash = strrchr(argv[i], *DIR_SEP) ?: strrchr(argv[i], '/');
         if (slash != NULL && slash[1] == '_') {
            char *tail = strstr(slash, ".covdb");
            if (tail != NULL && tail[6] == '\0') {
               ident_t unit_name = ident_new_n(slash + 2, tail - slash - 2);
               lib_t lib = lib_find(ident_until(unit_name, '.'));
               if (lib != NULL) {
                  const unit_meta_t *meta;
                  object_t *obj = lib_get_generic(lib, unit_name, &meta);
                  if (obj != NULL && meta->cover_file != NULL) {
                     warnf("redirecting %s to %s, please update your scripts",
                           argv[i], meta->cover_file);
                     f = fbuf_open(meta->cover_file, FBUF_IN, FBUF_CS_NONE);
                  }
               }
            }
         }
      }

      if (f == NULL)
         fatal_errno("could not open %s", argv[i]);

      progress("loading input coverage database %s", argv[i]);

      cover_data_t *db = cover_read(f, rpt_mask);

      if (i == optind)
         merged = db;
      else {
         cover_merge(merged, db, mode);
         cover_data_free(db);
      }

      fbuf_close(f, NULL);
   }

   return merged;
}

static int cover_export_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "format",       required_argument, 0, 'f' },
      { "output",       required_argument, 0, 'o' },
      { "relative",     optional_argument, 0, 'r' },
      { "exclude-file", required_argument, 0, 'e' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);

   cover_export_fmt_t format = COV_EXPORT_COBERTURA;
   bool format_set = false;
   const char *output = NULL, *relative = NULL, *exclude_file = NULL;
   int c, index;
   const char *spec = ":o:";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 'f':
         if (strcasecmp(optarg, "cobertura") == 0)
            format = COV_EXPORT_COBERTURA;
         else if (strcasecmp(optarg, "xml") == 0)
            format = COV_EXPORT_XML;
         else if (strcasecmp(optarg, "json") == 0)
            format = COV_EXPORT_JSON;
         else if (strcasecmp(optarg, "lcov") == 0)
            format = COV_EXPORT_LCOV;
         else
            fatal("unknown format '%s', valid formats are: "
                  "cobertura, xml, json, lcov", optarg);
         format_set = true;
         break;
      case 'o':
         output = optarg;
         break;
      case 'r':
         relative = optarg ?: ".";
         break;
      case 'e':
         exclude_file = optarg;
         break;
      case '?':
         bad_option("coverage export", argv);
      case ':':
         missing_argument("coverage export", argv);
      default:
         abort();
      }
   }

   if (!format_set) {
      diag_t *d = diag_new(DIAG_FATAL, NULL);
      diag_printf(d, "the $bold$--format$$ option is required");
      diag_hint(d, NULL, "pass $bold$--format=cobertura$$, "
                "$bold$--format=xml$$, $bold$--format=json$$, "
                "or $bold$--format=lcov$$");
      diag_emit(d);
      return EXIT_FAILURE;
   }

   // DEPRECATED 1.14
   // Handle the old-style --cover-export which accepted a top-level unit name
   bool looks_like_file = false;
   if (argc != optind) {
      file_info_t info;
      if (get_file_info(argv[optind], &info))
         looks_like_file = true;
      else if (strstr(argv[optind], "/"))
         looks_like_file = true;
   }

   cover_data_t *cover;
   if (looks_like_file)
      cover = merge_coverage_files(argc, next_cmd, argv, 0, MERGE_UNION);
   else {
      set_top_level(argv, next_cmd, state);

      char *fname LOCAL = xasprintf("_%s.elab.covdb", istr(state->top_level));
      fbuf_t *f = lib_fbuf_open(state->work, fname, FBUF_IN, FBUF_CS_NONE);

      if (f == NULL)
         fatal("no coverage database for %s", istr(state->top_level));

      cover = cover_read(f, 0);
      fbuf_close(f, NULL);

      warnf("exporting the coverage database using the top-level unit name "
            "is deprecated, pass the path to the coverage database instead");
   }

   if (exclude_file && cover) {
      progress("loading exclude file %s", exclude_file);
      cover_load_exclude_file(exclude_file, cover);
      if (error_count() > 0) {
         cover_data_free(cover);
         return EXIT_FAILURE;
      }
   }

   FILE *file = stdout;
   if (output != NULL)
      file = create_file("%s", output);

   switch (format) {
   case COV_EXPORT_COBERTURA:
      cover_export_cobertura(cover, file, relative);
      break;
   case COV_EXPORT_XML:
      cover_export_xml(cover, file, relative);
      break;
   case COV_EXPORT_JSON:
      cover_export_json(cover, file, relative);
      break;
   case COV_EXPORT_LCOV:
      cover_export_lcov(cover, file, relative);
      break;
   }

   if (file != stdout)
      fclose(file);

   cover_data_free(cover);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : 0;
}

static int cover_report_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "report",       required_argument, 0, 'r' },   // DEPRECATED 1.14
      { "output",       required_argument, 0, 'o' },
      { "exclude-file", required_argument, 0, 'e' },
      { "dont-print",   required_argument, 0, 'd' },
      { "item-limit",   required_argument, 0, 'l' },
      { "per-file",     no_argument,       0, 'f' },
      { "verbose",      no_argument,       0, 'V' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);

   const char *outdir = NULL, *exclude_file = NULL;
   int c, index;
   const char *spec = ":Vo:";
   cover_mask_t rpt_mask = 0;
   int item_limit = 5000;

   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 'r':
         warnf("the $bold$--report$$ option is deprecated, use "
               "$bold$--output$$ instead");
         // Fall-through
      case 'o':
         outdir = optarg;
         break;
      case 'e':
         exclude_file = optarg;
         break;
      case 'd':
         rpt_mask |= parse_cover_print_spec(optarg);
         break;
      case 'l':
         item_limit = parse_int(optarg);
         break;
      case 'f':
         rpt_mask |= COVER_MASK_PER_FILE_REPORT;
         break;
      case 'V':
         opt_set_int(OPT_VERBOSE, 1);
         break;
      case '?':
         bad_option("coverage report", argv);
      case ':':
         missing_argument("coverage report", argv);
      default:
         should_not_reach_here();
      }
   }

   if (outdir == NULL)
      fatal("the output directory must be specified with $bold$--output$$");

   progress("initialising");

   cover_data_t *cover =
      merge_coverage_files(argc, next_cmd, argv, rpt_mask, MERGE_UNION);

   if (exclude_file && cover) {
      progress("loading exclude file %s", exclude_file);
      cover_load_exclude_file(exclude_file, cover);
      if (error_count() > 0) {
         cover_data_free(cover);
         return EXIT_FAILURE;
      }
   }

   progress("generating code coverage report");
   cover_report(outdir, cover, item_limit);
   cover_data_free(cover);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : 0;
}

static int cover_merge_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "output",       required_argument, 0, 'o' },
      { "merge-mode",   required_argument, 0, 'm' },
      { "verbose",      no_argument,       0, 'V' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);

   const char *out_db = NULL;
   int c, index;
   const char *spec = ":Vo:";
   merge_mode_t mode = MERGE_UNION;

   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 'o':
         out_db = optarg;
         break;
      case 'm':
         mode = parse_cover_merge_mode(optarg);
         break;
      case 'V':
         opt_set_int(OPT_VERBOSE, 1);
         break;
      case '?':
         bad_option("coverage merge", argv);
      case ':':
         missing_argument("coverage merge", argv);
      default:
         should_not_reach_here();
      }
   }

   if (out_db == NULL)
      fatal("the output database must be specified with $bold$--output$$");

   progress("initialising");

   cover_data_t *cover = merge_coverage_files(argc, next_cmd, argv, 0, mode);

   progress("saving merged coverage database to %s", out_db);

   fbuf_t *f = fbuf_open(out_db, FBUF_OUT, FBUF_CS_NONE);
   cover_write(cover, f, COV_DUMP_PROCESSING);
   fbuf_close(f, NULL);
   cover_data_free(cover);

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : 0;
}

static int preprocess_cmd(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "define",      required_argument, 0, 'D' },
      { "single-unit", no_argument,       0, 'u' },
      { 0, 0, 0, 0 }
   };

   const int next_cmd = scan_cmd(2, argc, argv);

   int c, index;
   const char *spec = ":D:I:";
   while ((c = getopt_long(argc, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 'u':
         opt_set_int(OPT_SINGLE_UNIT, 1);
         break;
      case 'D':
         parse_pp_define(optarg);
         break;
      case 'I':
         add_include_dir(optarg);
         break;
      case ':':
         missing_argument("preprocess", argv);
      case '?':
      default:
         bad_option("preprocess", argv);
      }
   }

   if (optind == next_cmd)
      fatal("no input files");

   LOCAL_TEXT_BUF tb = tb_new();
   for (int i = optind; i < next_cmd; i++) {
      input_from_file(argv[i]);

      tb_rewind(tb);
      vlog_preprocess(tb, false);

      if (error_count() > 0)
         return EXIT_FAILURE;

      fputs(tb_get(tb), stdout);
   }

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   return argc > 1 ? process_command(argc, argv, state) : 0;
}

static void usage(void)
{
   nvc_printf("$!cyan$Usage:$$ $bold$%s [OPTION]... "
              "COMMAND [OPTION]...$$\n\n",  PACKAGE);

   wrapped_printf("Global options are placed before COMMAND, and "
                  "command-specific options are placed afterwards. "
                  "Multiple commands can be given and will be performed "
                  "in order.\n\n");

   static const struct {
      const char *group;
      struct {
         const char *args;
         const char *usage;
      } options[26];
   } groups[] = {
      { "Commands",
        {
           { "-a [OPTION]... FILE...", "Analyse FILEs into work library" },
           { "-e [OPTION]... TOP...", "Elaborate design unit TOP" },
           { "-r [OPTION]... TOP", "Execute previously elaborated TOP" },
#ifdef ENABLE_TCL
           { "-i [TOP]", "Launch interactive TCL shell" },
#endif
           { "--cover-export FILE...",
             "Export coverage database to external format" },
           { "--cover-report FILE...",
             "Generate HTML report from coverage database" },
           { "--cover-merge FILE...", "Merge multiple coverage databases" },
#ifdef ENABLE_TCL
           { "--do [TOP] FILE...", "Evaluate TCL script" },
#endif
           { "--init", "Initialise work library directory" },
           { "--install PKG", "Install third-party packages" },
           { "--list", "Print all units in the library" },
           { "--netlist [OPTION]... TOP",
             "Write block schematic of elaborated TOP as Yosys JSON" },
           { "--preprocess FILE...",
             "Expand FILEs with Verilog preprocessor" },
           { "--print-deps [UNIT]...",
             "Print dependencies in Makefile format" },
           { "--scan [OPTION]... FILE...",
             "Print units provided and required by FILEs as JSON" },
        }
      },
      { "Global options",
        {
           { "-h, --help", "Display this message and exit" },
           { "-H SIZE", "Set the maximum heap size to SIZE bytes" },
           { "--ieee-warnings={on,off,off-at-0}",
             "Enable or disable warnings from IEEE packages" },
           { "--ieee-warn-limit=N", "Print at most N identical warnings from "
             "one place in an IEEE package, 0 for no limit (default 10)" },
           { "--ignore-time", "Skip source file timestamp check" },
           { "--jit-cache={on,off,clear}",
             "Enable, disable, or clear persistent JIT object cache" },
           { "--jit-cache-dir=DIR",
             "Directory for cached JIT object files" },
           { "--protect-key=PATH",
             "Add IEEE 1735 decryption key file or directory (repeatable)" },
           { "--lint[=RULES]",
             "Warn about suspicious code: RULES is a list of unused, "
             "undriven, width, latch, sensitivity, all, none or -RULE to remove "
             "one, "
             "or list to show the available rules" },
           { "--load=PLUGIN", "Load VHPI plugin at startup" },
           { "--sv-lib=LIB", "Load shared library with DPI-C functions" },
           { "-L PATH", "Add PATH to library search paths" },
           { "-M SIZE", "Limit design unit heap space to SIZE bytes" },
           { "--map=LIB:PATH", "Map library LIB to PATH" },
           { "--messages={full,compact,json}",
             "Diagnostic message style, compact is less verbose and json "
             "gives one object per line" },
           { "--seed=N", "Seed for random number generation" },
           { "--std={1993,..,2019}", "VHDL standard revision to use" },
           { "--sv-std={2005,..,2023}",
             "SystemVerilog standard revision to use (default 2023)" },
           { "--stderr={note,warning,error,failure,none}",
             "Print messages of this severity level or higher to stderr" },
           { "--threads=<N|auto>",
             "Number of simulation threads (1..64 or auto, default 1)" },
           { "-v, --version", "Display version and copyright information" },
           { "--vhpi-debug", "Report VHPI errors as diagnostic messages" },
           { "--vhpi-trace", "Trace VHPI calls and events" },
           { "--work=NAME", "Use NAME as the work library" },
        }
      },
      { "Analysis options",
        {
           { "--bootstrap", "Allow compilation of STANDARD package" },
           { "--check-synthesis", "Warn on common synthesis mistakes" },
           { "-D, --define NAME=VALUE",
             "Set preprocessor symbol NAME to VALUE" },
           { "--error-limit=NUM", "Stop after NUM errors" },
           { "-f, --files=LIST", "Read files to analyse from LIST" },
           { "-I DIR", "Add DIR to list of Verilog include directories" },
           { "--keywords=VERSION",
             "Use keywords from specified Verilog version" },
           { "--no-save", "Do not save analysed design units" },
           { "--black-box-missing[=LIB,...]",
             "Instantiate entities that cannot be found as black boxes" },
           { "--dpi-stubs=FILE", "Write a C file with stubs for the DPI-exported subroutines, to link into foreign code on Windows" },
           { "--preserve-case",
             "Preserve the original case of VHDL identifiers" },
           { "--psl", "Enable parsing of PSL directives in comments" },
           { "--relative=DIR", "Store paths relative to DIR" },
           { "--relaxed", "Disable certain pedantic rule checks" },
           { "--single-unit",
             "Treat all Verilog files as a single compilation unit" },
           { "--sv-std={2005,..,2023}",
             "SystemVerilog standard revision to use (default 2023)" },
           { "--timescale=UNIT/PREC",
             "Default Verilog timescale for files without a directive" },
           { "-Werror", "Treat all analysis warnings as errors" },
        }
      },
      { "Netlist options",
        {
           { "--depth=N", "Write modules only down to level N" },
           { "--evidence",
             "Add clocking facts of processes and attributes" },
           { "--output=FILE", "Write the netlist to FILE" },
           { "--top-only", "Write only the top-level module" },
        }
      },
      { "Elaboration options",
        {
           { "--cover[={statement,branch,expression,toggle,...}]",
             "Enable code coverage collection" },
           { "--cover-file=FILE",
             "Set the file name of the coverage database" },
           { "--cover-spec=FILE",
             "Fine-grained coverage collection specification, see the manual "
             "for details" },
           { "-g NAME=VALUE", "Set top level generic NAME to VALUE" },
           { "-j, --jit", "Enable just-in-time compilation during simulation" },
           { "-O0, -O1, -O2, -O3", "Set optimisation level (default is -O2)" },
           { "--black-box-missing[=LIB,...]",
             "Elaborate instances of missing units as empty black boxes "
             "(the design cannot be run)" },
           { "--check-crv",
             "Lower all Verilog code now, so that constructs which are not "
             "supported are reported before the simulation starts" },
           { "--dump-islands",
             "Print compiled RTL island partition summary during elaboration" },
           { "--no-collapse", "Do not collapse multiple signals into one" },
           { "--no-save", "Do not save the elaborated design to disk" },
           { "--rtl-islands[={off,module,hier}]",
             "Enable compiled RTL island partitioning (default hier)" },
           { "--sv-engine={islands,fast,auto,core}",
             "Run SystemVerilog RTL in compiled islands, in the "
             "fine-grained engine (also with --wave and plug-ins), "
             "choose one of them per subtree (auto), or use the "
             "flat word-level core engine (default auto; override with "
             "NVC_SV_ENGINE)" },
           { "--2state[={off,islands,all}]",
             "2-state SystemVerilog simulation (default off): islands makes "
             "the nets of the RTL islands and the SV engine 2-state, all "
             "the whole design (a speed mode: operations on unknown values "
             "may give other intermediate results than four-state)" },
           { "--2state-time0, --no-2state-time0",
             "With --2state: run (default) or do not run each always "
             "@(...) block that waits only on level events once at time "
             "zero, as the change from x does in four-state (override with "
             "NVC_2STATE_TIME0=0)" },
           { "--fast-compile",
             "Minimise cold compile and elaboration latency for short-test "
             "regression farms (LLVM -O0 JIT, no Tier-2 superblocks, no "
             "elaboration precompile; override with NVC_FAST_COMPILE=1)" },
           { "--jit-tier2={auto,on,off}",
             "Control lazy Tier-2 _2s superblock/megakernel JIT compilation "
             "(default auto: triggers after 2000 active clock edges; "
             "override with NVC_JIT_TIER2)" },
           { "--no-specify",
             "Ignore Verilog specify blocks: module path delays, specparams "
             "used for timing and all timing checks (default: honoured)" },
           { "--no-timing-checks",
             "Keep the module path delays of specify blocks but skip the "
             "timing checks ($setup, $hold, $recovery, $removal, ...) and "
             "their notifier updates (default: checked)" },
           { "--sdf=[SCOPE=]FILE",
             "Annotate the design below SCOPE (default: the top level) with "
             "the delays and timing check limits of an SDF file; may be "
             "repeated (applies to Verilog module paths and timing checks)" },
           { "--sdf-log=FILE, --sdf-strict, --no-sdf",
             "Write every SDF diagnostic to FILE; make SDF mismatches "
             "errors; ignore $sdf_annotate calls" },
           { "--delay=min|typ|max",
             "Use the minimum, typical or maximum value of every "
             "min:typ:max expression: delays of gates, nets, assignments, "
             "module paths and timing check signals (default: typ)" },
           { "--island-spec, --no-island-spec",
             "Enable/disable speculative two-state variants of RTL islands "
             "(default on; override with NVC_ISLAND_SPEC=0)" },
           { "--sparse-threshold=BITS",
             "Store qualifying SystemVerilog unpacked arrays of at least BITS "
             "bits sparsely (default 16M; 0 to disable; override with "
             "NVC_SPARSE_THRESHOLD)" },
           { "--stats", "Print statistics about instantiated design units" },
           { "-V, --verbose", "Print resource usage at each step" },
        }
      },
      { "Run options",
        {
           { "--access={auto,full,[r:|rw:]GLOB,...}",
             "Signals that run-time tools such as VPI may read (r) or also "
             "write (rw); auto: those the design and run options need "
             "(default auto; override with NVC_ACCESS)" },
           { "--access-file=FILE", "Read access globs from FILE, one per line" },
           { "--access-report[=FILE]",
             "List the visibility of every signal and why" },
           { "--dump-arrays[=N]",
             "Include nested arrays and SystemVerilog memories with up to N "
             "elements in waveform dump (default: on within "
             "--dump-arrays-bits; no N for all sizes; 0 to disable)" },
           { "--dump-arrays-bits=N",
             "Leave out of the waveform dump arrays of more than N bits "
             "(default 1M, 16 times as many in total; 0 for no limit)" },
           { "--exclude=GLOB",
             "Exclude signals matching GLOB from waveform dump" },
           { "--exit-severity={note,warning,error,failure}",
             "Exit after an assertion failure of this severity" },
           { "--format={fst,vcd}", "Waveform dump format" },
           { "--include=GLOB",
             "Include signals matching GLOB in waveform dump" },
           { "--island-fast, --no-island-fast",
             "Enable/disable fast compiled island dispatch and sync "
             "(default on; override with NVC_ISLAND_FAST=0)" },
           { "--no-island-spec",
             "Do not use the speculative two-state variants of RTL "
             "islands (same as NVC_ISLAND_SPEC=0)" },
           { "--strict-timing-checks",
             "Count the first value a signal takes at time zero as a "
             "timing check event (default: not an event; same as "
             "NVC_STRICT_TIMING_CHECKS=1)" },
           { "--report-order={stable,immediate}",
             "Write the output of the processes of a delta cycle in the "
             "order they start, or as it happens (default stable; "
             "override with NVC_REPORT_ORDER)" },
           { "--shuffle", "Run processes in random order" },
           { "--sparse-threshold=BITS",
             "Store qualifying SystemVerilog unpacked arrays of at least BITS "
             "bits sparsely (default 16M; 0 to disable; override with "
             "NVC_SPARSE_THRESHOLD)" },
           { "--profile[=FILE]",
             "Sample simulation hotspots at 1 kHz (text, .json, or .folded)" },
           { "--stats", "Print time and memory usage at end of run" },
           { "--stop-delta=N", "Stop after N delta cycles (default 10000)" },
           { "--stop-time=T", "Stop after simulation time T (e.g. 5ns)" },
           { "--status-file=PATH",
             "Write periodic JSON simulation status to PATH while running" },
           { "--threads=<N|auto>",
             "Number of simulation threads (1..64 or auto, default 1)" },
           { "--trace", "Trace simulation events" },
           { "-w, --wave[=FILE]", "Write waveform dump to FILE" },
           { "    --surfer[=PLUGIN]", "Load the nvc-surfer plugin (default "
             "$NVC_SURFER_PLUGIN or the one next to nvc) and start Surfer "
             "connected to the simulation" },
           { "    --wave-flush=SECS", "Make the FST dump readable while the "
             "simulation runs by writing a complete copy at most every SECS "
             "seconds" },
        }
      },
      { "Coverage report options",
        {
           { "-o, --output=dir", "Output directory for HTML report" },
           { "--exclude-file=FILE",
             "Apply exclude file when generating report, see manual for syntax"
           },
           { "--dont-print={covered,uncovered,excluded}",
             "Exclude specified items from coverage report" },
           { "--item-limit=LIMIT",
             "Display at most LIMIT items in a single report file "
             "(default 5000)" },
           { "--per-file",
             "Create source file code coverage report." },
        }
      },
      { "Coverage merge options",
        {
           { "--merge-mode={union,intersect}",
             "Merge hierarchies by union or intersection, default is union"
           },
           { "-o, --output=FILE", "Output database file name" },
        }
      },
      { "Coverage export options",
        {
           { "--format=FMT", "File format (cobertura, xml, json, or lcov)" },
           { "-o, --output=FILE", "Output file name" },
           { "--relative=PATH", "Report file names relative to PATH" },
           { "--exclude-file=FILE",
             "Apply exclude file when exporting coverage" },
        }
      },
      { "Install options",
        {
           { "--dest=DIR", "Compile libraries into directory DIR" }
        },
      }
   };

   const int right = MAX(60, terminal_width());

   for (int i = 0; i < ARRAY_LEN(groups); i++) {
      nvc_printf("$bold$$cyan$%s:$$\n", groups[i].group);

      for (int j = 0; j < ARRAY_LEN(groups[i].options); j++) {
         const char *args  = groups[i].options[j].args;
         const char *usage = groups[i].options[j].usage;

         if (args == NULL || usage == NULL)
            break;

         int col = 0;
         if (args[0] == '-' && args[1] == '-' && i > 0)
            col += nvc_printf("     $bold$%s$$ ", args);
         else
            col += nvc_printf(" $bold$%s$$ ", args);

         const int indent = i == 0 ? 30 : 20;
         if (col > indent)
            printf("\n%*.s", indent, "");
         else
            col += printf("%*.s", indent - col, "");

         col = indent;

         const char *p = usage, *begin = usage;
         for (; *p != '\0'; p++) {
            if (col + 1 >= right && p - begin + 1 < right - indent) {
               printf("\n%*s", indent, "");
               col = indent + p - begin;
            }
            else if (isspace_iso88591(*p)) {
               fwrite(begin, 1, p - begin + 1, stdout);
               col++;
               begin = p + 1;
            }
            else
               ++col;
         }

         if (begin < p)
            fwrite(begin, 1, p - begin, stdout);

         printf("\n");
      }

      printf("\n");
   }

   LOCAL_TEXT_BUF tb = tb_new();
   lib_print_search_paths(tb);
   nvc_printf("$!cyan$Library search paths:$$%s\n\n", tb_get(tb));

   wrapped_printf("The full manual can be read with $bold$man 1 %s$$ and "
                  "contains detailed explanations of the commands and options "
                  "above as well as examples.\n", PACKAGE_NAME);
   nvc_printf("\nReport bugs at $link:%s\07%s$\n", PACKAGE_BUGREPORT,
              PACKAGE_BUGREPORT);
}

static vhdl_standard_t parse_standard(const char *str)
{
   char *eptr = NULL;
   const int year = strtol(str, &eptr, 10);
   if ((eptr != NULL) && (*eptr == '\0')) {
      switch (year) {
      case 1987:
      case 87:
         fatal("VHDL standard 1076-1987 is not supported");
      case 1993:
      case 93:
         return STD_93;
      case 2000:
      case 0:
         return STD_00;
      case 2002:
      case 2:
         return STD_02;
      case 2008:
      case 8:
         return STD_08;
      case 2019:
      case 19:
         return STD_19;
      }
   }

   fatal("invalid standard revision: %s (allowed 1993, 2000, 2002, "
         "2008, 2019)", str);
}

static message_style_t parse_message_style(const char *str)
{
   if (strcmp(optarg, "full") == 0)
      return MESSAGE_FULL;
   else if (strcmp(optarg, "compact") == 0)
      return MESSAGE_COMPACT;
   else if (strcmp(optarg, "json") == 0)
      return MESSAGE_JSON;

   fatal("invalid message style '%s' (allowed are 'full', 'compact' and "
         "'json')", str);
}

static size_t parse_size(const char *str)
{
   errno = 0;
   char *eptr;
   const long long size = strtoll(str, &eptr, 0);

   if (eptr == str || size <= 0)
      fatal("invalid size '%s' (must be positive)", str);
   else if (errno == ERANGE)
      fatal("size '%s' is too large", str);

   ssize_t mult = 1;
   if (*eptr == '\0')
      mult = 1;
   else if (strcasecmp(eptr, "k") == 0)
      mult = 1024;
   else if (strcasecmp(eptr, "m") == 0)
      mult = 1024 * 1024;
   else if (strcasecmp(eptr, "g") == 0)
      mult = 1024 * 1024 * 1024;
   else
      fatal("invalid size '%s' (expected a number with optional k, m, "
            "or g suffix)", str);

   ssize_t scaled;
   if (__builtin_mul_overflow(size, mult, &scaled) || scaled <= 0)
      fatal("size '%s' is too large", str);

   return (size_t)scaled;
}

static void parse_library_map(char *str)
{
#ifdef __MINGW32__
   char *split = strpbrk(str, ";:");
#else
   char *split = strchr(str, ':');
#endif

   if (split == NULL)
      fatal("invalid library map syntax '%s': use NAME:PATH", str);

   *split = '\0';

   if (strcasecmp(str, "work") == 0)
      fatal("use --work option to specify work library name and path");

   lib_add_map(str, split + 1);
}

static int process_command(int argc, char **argv, cmd_state_t *state)
{
   static struct option long_options[] = {
      { "dump",         no_argument, 0, 'd' },
      { "netlist",      no_argument, 0, 'N' },
      { "make",         no_argument, 0, 'm' },   // DEPRECATED 1.8
      { "syntax",       no_argument, 0, 's' },   // DEPRECATED 1.15
      { "list",         no_argument, 0, 'l' },
      { "init",         no_argument, 0, 'n' },
      { "install",      no_argument, 0, 'I' },
      { "print-deps",   no_argument, 0, 'P' },
      { "do",           no_argument, 0, 'D' },
      { "cover-export", no_argument, 0, 'E' },
      { "cover-merge",  no_argument, 0, 'M' },
      { "cover-report", no_argument, 0, 'p' },
      { "preprocess",   no_argument, 0, 'R' },
      { "scan",         no_argument, 0, 'Z' },
      { "emit-formal-rtlil", required_argument, 0, 'F' },
      { "emit-formal-sv", required_argument, 0, 'S' },
      { 0, 0, 0, 0 }
   };

   opterr = 0;
   optind = 1;

   int index = 0;
   const char *spec = "aerciF:S:";
   switch (getopt_long(MIN(argc, 2), argv, spec, long_options, &index)) {
   case 'F':
      {
         const char *top = optind < argc ? argv[optind]
            : (state->top_level != NULL ? istr(state->top_level) : NULL);
         return formal_emit_rtlil(optarg, top) == 0
            ? EXIT_SUCCESS : EXIT_FAILURE;
      }
   case 'S':
      {
         const char *top = optind < argc ? argv[optind]
            : (state->top_level != NULL ? istr(state->top_level) : NULL);
         return formal_emit_sv(optarg, top) == 0
            ? EXIT_SUCCESS : EXIT_FAILURE;
      }
   case 'a':
      return analyse(argc, argv, state);
   case 'e':
      return elaborate(argc, argv, state);
   case 'r':
      return run_cmd(argc, argv, state);
   case 'c':    // DEPRECATED 1.14
      return coverage_cmd(argc, argv, state);
   case 'd':
      return dump_cmd(argc, argv, state);
   case 'N':
      return netlist_cmd(argc, argv, state);
   case 'm':
      return make_cmd(argc, argv, state);
   case 's':
      return syntax_cmd(argc, argv, state);
   case 'l':
      return list_cmd(argc, argv, state);
   case 'n':
      return init_cmd(argc, argv, state);
   case 'I':
      return install_cmd(argc, argv, state);
   case 'P':
      return print_deps_cmd(argc, argv, state);
   case 'D':
      return do_cmd(argc, argv, state);
   case 'i':
      return interact_cmd(argc, argv, state);
   case 'E':
      return cover_export_cmd(argc, argv, state);
   case 'M':
      return cover_merge_cmd(argc, argv, state);
   case 'p':
      return cover_report_cmd(argc, argv, state);
   case 'R':
      return preprocess_cmd(argc, argv, state);
   case 'Z':
      return scan_files_cmd(argc, argv, state);
   default:
      {
         diag_t *d = diag_new(DIAG_FATAL, NULL);
         diag_printf(d, "missing command, try $bold$%s --help$$ for usage",
                     PACKAGE);

         file_info_t info;
         if (argc > 0 && get_file_info(argv[0], &info)
             && info.type == FILE_REGULAR)
            diag_hint(d, NULL, "to analyse, elaborate and run a file use "
                      "$bold$%s -a %s -e <top> -r$$", PACKAGE, argv[0]);

         diag_emit(d);
         fatal_exit(EXIT_FAILURE);
      }
   }
}

int main(int argc, char **argv)
{
   term_init();
   thread_init();
   set_default_options();
   intern_strings();
   raise_stack_limit(64 * 1024 * 1024);
   register_signal_handlers();
   mspace_stack_limit(MSPACE_CURRENT_FRAME);
   check_cpu_features();

   atexit(fbuf_cleanup);
   atexit(protect_cleanup);

   static struct option long_options[] = {
      { "help",          no_argument,       0, 'h' },
      { "version",       no_argument,       0, 'v' },
      { "work",          required_argument, 0, 'w' },
      { "std",           required_argument, 0, 's' },
      { "sv-std",        required_argument, 0, OPT_CLI_SV_STD },
      { "messages",      required_argument, 0, 'I' },
      { "map",           required_argument, 0, 'p' },
      { "ieee-warnings", required_argument, 0, 'W' },
      { "ieee-warn-limit", required_argument, 0, OPT_CLI_IEEE_WARN_LIMIT },
      { "ignore-time",   no_argument,       0, 'i' },
      { "force-init",    no_argument,       0, 'f' }, // DEPRECATED 1.7
      { "stderr",        required_argument, 0, 'E' },
      { "load",          required_argument, 0, 'l' },
      { "sv-lib",        required_argument, 0, 'Q' },
      { "vhpi-debug",    no_argument,       0, 'D' },
      { "vhpi-trace",    no_argument,       0, 'T' },
      { "seed",          required_argument, 0, 'S' },
      { "lint",          optional_argument, 0, 'N' },
      { "jit-cache",     required_argument, 0, OPT_CLI_JIT_CACHE },
      { "no-jit-cache",  no_argument,       0, OPT_CLI_NO_JIT_CACHE },
      { "jit-cache-dir", required_argument, 0, OPT_CLI_JIT_CACHE_DIR },
      { "fast-compile",  no_argument,       0, OPT_CLI_FAST_COMPILE },
      { "jit-tier2",     required_argument, 0, OPT_CLI_JIT_TIER2 },
      { "rtl-islands",   optional_argument, 0, OPT_CLI_RTL_ISLANDS },
      { "sv-engine",     required_argument, 0, OPT_CLI_SV_ENGINE },
      { "vhdl-engine",   required_argument, 0, OPT_CLI_VHDL_ENGINE },
      { "dump-islands",  no_argument,       0, OPT_CLI_DUMP_ISLANDS },
      { "2state",        optional_argument, 0, OPT_CLI_TWO_STATE },
      { "2state-time0",  no_argument,       0, OPT_CLI_TWO_STATE_TIME0 },
      { "no-2state-time0", no_argument,     0, OPT_CLI_NO_TWO_STATE_TIME0 },
      { "strict-timing-checks", no_argument, 0, OPT_CLI_STRICT_TIMING_CHECKS },
      { "no-specify",    no_argument,       0, OPT_CLI_NO_SPECIFY },
      { "no-timing-checks", no_argument,    0, OPT_CLI_NO_TIMING_CHECKS },
      { "delay",         required_argument, 0, OPT_CLI_DELAY },
      { "threads",       required_argument, 0, OPT_CLI_THREADS },
      { "protect-key",   required_argument, 0, OPT_CLI_PROTECT_KEY },
      { "formal-lv-slots", required_argument, 0, OPT_CLI_FORMAL_LV_SLOTS },
      { 0, 0, 0, 0 }
   };

   opterr = 0;

   const char *work_name = "work";
   cmd_state_t state = {};
   bool clear_jit_cache = false;

   const int next_cmd = scan_cmd(1, argc, argv);
   int c, index = 0;
   const char *spec = ":hivL:M:P:G:H:";
   while ((c = getopt_long(next_cmd, argv, spec, long_options, &index)) != -1) {
      switch (c) {
      case 0:
         // Set a flag
         break;
      case 'h':
         usage();
         exit(EXIT_SUCCESS);
      case 'v':
         printf("%s\n%s\n", started_as_nvc(argv[0]) ? alias_version_string
                : version_string, copy_string);
         exit(EXIT_SUCCESS);
      case 'w':
         work_name = optarg;
         break;
      case 'L':
         lib_add_search_path(optarg);
         break;
      case 's':
         set_standard(parse_standard(optarg));
         state.user_set_std = true;
         break;
      case OPT_CLI_SV_STD:
         set_sv_standard(parse_sv_standard(optarg));
         break;
      case 'I':
         set_message_style(parse_message_style(optarg));
         break;
      case 'p':
         parse_library_map(optarg);
         break;
      case 'i':
         opt_set_int(OPT_IGNORE_TIME, 1);
         break;
      case 'f':
         warnf("the --force-init option is deprecated and has no effect");
         break;
      case 'M':
         opt_set_size(OPT_ARENA_SIZE, parse_size(optarg));
         break;
      case 'P':
      case 'G':
         warnf("the -%c option is deprecated and has no effect (the new "
               "-H option sets a unified heap size)", c);
         break;
      case 'H':
         opt_set_size(OPT_HEAP_SIZE, parse_size(optarg));
         break;
      case 'E':
         parse_stderr_severity(optarg);
         break;
      case 'l':
         state.plugins = append_plugin(state.plugins, optarg);
         break;
      case 'Q':
         dpi_add_lib(optarg);
         break;
      case 'T':
         opt_set_str(OPT_PLI_TRACE, "1");
         opt_set_int(OPT_PLI_DEBUG, 1);
         break;
      case 'D':
         opt_set_int(OPT_PLI_DEBUG, 1);
         break;
      case 'W':
         opt_set_int(OPT_IEEE_WARNINGS, parse_ieee_warnings(optarg));
         break;
      case 'N':
         lint_parse_option(optarg);
         break;
      case 'S':
         opt_set_int(OPT_RANDOM_SEED, parse_int(optarg));
         opt_set_int(OPT_RANDOM_SEED_GIVEN, 1);
         break;
      case OPT_CLI_JIT_CACHE:
         parse_jit_cache_option(optarg, &clear_jit_cache);
         break;
      case OPT_CLI_NO_JIT_CACHE:
         opt_set_int(OPT_JIT_CACHE, 0);
         break;
      case OPT_CLI_JIT_CACHE_DIR:
         opt_set_str(OPT_JIT_CACHE_DIR, optarg);
         break;
      case OPT_CLI_RTL_ISLANDS:
         parse_rtl_islands_option(optarg);
         break;
      case OPT_CLI_SV_ENGINE:
         parse_sv_engine_option(optarg);
         break;
      case OPT_CLI_VHDL_ENGINE:
         parse_vhdl_engine_option(optarg);
         break;
      case OPT_CLI_TWO_STATE:
         parse_two_state_option(optarg);
         break;
      case OPT_CLI_TWO_STATE_TIME0:
         set_two_state_time0(true);
         break;
      case OPT_CLI_NO_TWO_STATE_TIME0:
         set_two_state_time0(false);
         break;
      case OPT_CLI_FAST_COMPILE:
         enable_fast_compile_mode();
         break;
      case OPT_CLI_JIT_TIER2:
         parse_jit_tier2_option(optarg);
         break;
      case OPT_CLI_NO_SPECIFY:
         opt_set_int(OPT_NO_SPECIFY, 1);
         break;
      case OPT_CLI_NO_TIMING_CHECKS:
         opt_set_int(OPT_NO_TIMING_CHECKS, 1);
         break;
      case OPT_CLI_IEEE_WARN_LIMIT:
         opt_set_int(OPT_IEEE_WARN_LIMIT, parse_int(optarg));
         break;
      case OPT_CLI_STRICT_TIMING_CHECKS:
         opt_set_int(OPT_STRICT_TIMING_CHECKS, 1);
         break;
      case OPT_CLI_DELAY:
         if (strcmp(optarg, "min") == 0)
            opt_set_int(OPT_DELAY_SELECT, 1);
         else if (strcmp(optarg, "typ") == 0)
            opt_set_int(OPT_DELAY_SELECT, 0);
         else if (strcmp(optarg, "max") == 0)
            opt_set_int(OPT_DELAY_SELECT, 2);
         else
            fatal("invalid argument '%s' for --delay: expecting one of "
                  "min, typ, or max", optarg);
         break;
      case OPT_CLI_DUMP_ISLANDS:
         opt_set_int(OPT_DUMP_ISLANDS, 1);
         break;
      case OPT_CLI_THREADS:
         parse_threads_option(optarg);
         break;
      case OPT_CLI_PROTECT_KEY:
         protect_add_key_path(optarg);
         break;
      case OPT_CLI_FORMAL_LV_SLOTS:
         parse_formal_lv_slots_option(optarg);
         break;
      case '?':
         bad_option("global", argv);
      case ':':
         missing_argument("global", argv);
      default:
         should_not_reach_here();
      }
   }

   if (clear_jit_cache) {
      jit_cache_clear();
      if (next_cmd == argc)
         return EXIT_SUCCESS;
   }

   srand(opt_get_int(OPT_RANDOM_SEED));

   if (next_cmd < argc && strcmp(argv[next_cmd], "--scan") == 0) {
      // Scanning must not create or require any library
      state.work = lib_new_memory(work_name);
   }
   else
      state.work = lib_new(work_name);

   lib_set_work(state.work);

   // Shuffle the arguments to put all the plusargs first
   qsort(argv + optind, next_cmd - optind, sizeof(char *), plusarg_cmp);

   int nplusargs = 0;
   char **plusargs = argv + optind;
   for (int i = optind; i < next_cmd; i++) {
      if (argv[i][0] == '+')
         nplusargs++, optind++;
   }

   if (nplusargs > 0)
      vpi_set_plusargs(nplusargs, plusargs);

   if (state.plugins != NULL) {
      state.vhpi = vhpi_context_new();
      state.vpi = vpi_context_new();

      if (nplusargs > 0)
         vhpi_set_plusargs(state.vhpi, nplusargs, plusargs);

      vhpi_load_plugins(state.plugins);
   }
   else if (nplusargs > 0)
      warnf("found plusargs on command line but no VHPI plugin was loaded");

   argc -= next_cmd - 1;
   argv += next_cmd - 1;

   const int ret = process_command(argc, argv, &state);

   if (state.model != NULL)
      model_free(state.model);

   const bool jit_freed = (state.jit == NULL) || jit_free(state.jit);

   if (jit_freed) {
      if (state.registry != NULL)
         unit_registry_free(state.registry);

      if (state.mir != NULL)
         mir_context_free(state.mir);
   }

   if (state.cover != NULL)
      cover_data_free(state.cover);

   free((char *)state.plugins);

   // An abandoned thread (e.g. an async LLVM JIT worker still compiling
   // after the grace period) may still be inside libLLVM or reading fbufs:
   // returning from main() would invoke atexit handlers (fbuf_cleanup) and
   // libLLVM C++ static destructors registered after thread_init() before
   // on_exit() gets to run _exit().
   if (thread_has_abandoned()) {
      fflush(NULL);
      _Exit(ret);
   }

   return ret;
}
