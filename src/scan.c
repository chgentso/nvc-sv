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
#include "ident.h"
#include "option.h"
#include "protect.h"
#include "scan.h"
#include "hash.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

typedef struct {
   bool  result;
   bool  taken;
   loc_t loc;
} cond_state_t;

typedef A(cond_state_t) cond_stack_t;

typedef struct {
   ident_t     macro;
   char       *include;
   loc_t       expandloc;
   file_ref_t  file_ref;
} macro_expansion_t;

typedef A(macro_expansion_t) macro_stack_t;

typedef A(vlog_version_t) keywords_stack_t;

typedef A(char *) string_list_t;

typedef struct {
   const char *file_start;
   size_t      file_sz;
   const char *read_ptr;
   int         colno;
   int         lineno;
   int         lookahead;
   file_ref_t  file_ref;
   char       *dir;
   char       *protected_buf;
   size_t      protected_len;
} input_buf_t;

typedef A(input_buf_t) buf_stack_t;

static input_buf_t       input_buf;
static buf_stack_t       buf_stack;
static hdl_kind_t        src_kind;
static int               pperrors;
static cond_stack_t      cond_stack;
static A(cond_stack_t)   cond_saved;
static shash_t          *pp_defines;
static macro_stack_t     macro_stack;
static vlog_version_t    default_keywords = VLOG_1800_2023;
static keywords_stack_t  keywords_stack;
static string_list_t     include_dirs;

extern int yylex(void);

extern void reset_scanner(void);
extern void push_scanner(void);
extern void pop_scanner(void);
extern void scanner_end_protect(void);

static text_buf_t *protect_capture_tb;

void protect_capture_reset(void)
{
   if (protect_capture_tb == NULL)
      protect_capture_tb = tb_new();
   else
      tb_rewind(protect_capture_tb);
}

void protect_capture_str(const char *s)
{
   if (protect_capture_tb != NULL)
      tb_cat(protect_capture_tb, s);
}

static bool pp_cond_analysis_expr(void);
static void pp_defines_init(void);

yylval_t yylval;
loc_t yylloc;

void input_from_buffer(const char *buf, size_t len, file_ref_t file_ref,
                       hdl_kind_t kind)
{
   pp_defines_init();

   reset_scanner();

   yylloc = LOC_INVALID;

   input_buf.file_start = buf;
   input_buf.file_sz    = len;
   input_buf.read_ptr   = buf;
   input_buf.lineno     = 1;
   input_buf.colno      = 0;
   input_buf.lookahead  = -1;
   input_buf.file_ref   = file_ref;
   input_buf.dir        = NULL;

   src_kind = kind;
   pperrors = 0;

   switch (kind) {
   case SOURCE_VERILOG:
      reset_verilog_parser();
      break;
   case SOURCE_VHDL:
      reset_vhdl_parser();
      break;
   case SOURCE_SDF:
      reset_sdf_parser();
      break;
   }
}

static bool is_verilog_ext(const char *file, vlog_version_t *keywords)
{
   const size_t len = strlen(file);
   if (len > 2 && file[len - 2] == '.' && file[len - 1] == 'v') {
      *keywords = VLOG_1364_2001;
      return true;
   }
   else if ((len > 3 && strcmp(file + len - 3, ".vp") == 0)
            || (len > 3 && strcmp(file + len - 3, ".sv") == 0)
            || (len > 4 && strcmp(file + len - 4, ".svp") == 0)
            || (len > 4 && strcmp(file + len - 4, ".svh") == 0)) {
      *keywords = sv_standard_keywords(sv_standard());
      return true;
   }
   else
      return false;
}

bool is_verilog_file(const char *file)
{
   vlog_version_t unused;
   return is_verilog_ext(file, &unused);
}

void set_verilog_file_keywords(const char *file)
{
   vlog_version_t keywords;
   if (is_verilog_ext(file, &keywords))
      set_default_keywords(keywords);
}

static void input_from_file_kind(const char *file, bool force_sdf)
{
   // TODO: need a more sophisticated mechanism to determine HDL type
   hdl_kind_t kind = SOURCE_VHDL;
   size_t len = strlen(file);
   vlog_version_t keywords;
   if (force_sdf)
      kind = SOURCE_SDF;
   else if (is_verilog_ext(file, &keywords)) {
      kind = SOURCE_VERILOG;
      set_default_keywords(keywords);
   }
   else if (len > 4 && !strcmp(&(file[len - 4]), ".sdf")) {
      kind = SOURCE_SDF;
   }

   int fd;
   if (strcmp(file, "-") == 0)
      fd = STDIN_FILENO;
   else {
      fd = open(file, O_RDONLY);
      if (fd < 0)
         fatal_errno("opening %s", file);
   }

   if (is_null_device_handle(fd, file)) {
      file_ref_t file_ref = loc_file_ref(file, NULL);
      input_from_buffer("", 0, file_ref, kind);
   }
   else {
      file_info_t info;
      if (!get_handle_info(fd, &info))
         fatal_errno("%s: cannot get file info", file);

      if (info.type == FILE_FIFO
          || (fd == STDIN_FILENO && info.type == FILE_OTHER)) {
         // Read all the data from the pipe into a buffer
         size_t bufsz = 16384, total = 0;
         char *buf = xmalloc(bufsz);
         int nbytes;
         do {
            if (bufsz - 1 - input_buf.file_sz == 0)
               buf = xrealloc(buf, bufsz *= 2);

            nbytes = read(fd, buf + total, bufsz - 1 - total);
            if (nbytes < 0)
               fatal_errno("read");

            total += nbytes;
            buf[total] = '\0';
         } while (nbytes > 0);

         input_from_buffer(buf, total, FILE_INVALID, kind);
      }
      else if (info.type == FILE_REGULAR) {
         void *map = NULL;
         if (info.size > 0)
            map = map_file(fd, info.size);

         file_ref_t file_ref = loc_file_ref(file, map);

         input_from_buffer(map, info.size, file_ref, kind);
      }
      else
         fatal("opening %s: not a regular file", file);
   }

   close(fd);
}

void input_from_file(const char *file)
{
   input_from_file_kind(file, false);
}

void input_from_sdf_file(const char *file)
{
   input_from_file_kind(file, true);
}

void push_buffer(const char *buf, size_t len, file_ref_t file_ref)
{
   APUSH(buf_stack, input_buf);

   yylloc = LOC_INVALID;

   input_buf.file_start = buf;
   input_buf.file_sz    = len;
   input_buf.read_ptr   = buf;
   input_buf.lineno     = 1;
   input_buf.colno      = 0;
   input_buf.lookahead  = -1;
   input_buf.file_ref   = file_ref;
   input_buf.dir        = NULL;
   input_buf.protected_buf = NULL;
   input_buf.protected_len = 0;
}

static char *file_directory(const char *path)
{
   const char *slash = strrchr(path, DIR_SEP[0]);
#ifdef __MINGW32__
   // Either separator may be used in a path on Windows
   const char *fslash = strrchr(path, '/');
   if (fslash != NULL && (slash == NULL || fslash > slash))
      slash = fslash;
#endif
   return slash != NULL ? xstrndup(path, slash - path) : NULL;
}

static bool  record_includes = false;
static char **included = NULL;
static unsigned nincluded = 0, maxincluded = 0;

void input_record_includes(bool on)
{
   if (on) {
      for (unsigned i = 0; i < nincluded; i++)
         free(included[i]);
      nincluded = 0;
   }

   record_includes = on;
}

const char *const *input_included_files(unsigned *count)
{
   *count = nincluded;
   return (const char *const *)included;
}

static void note_include(const char *path)
{
   for (unsigned i = 0; i < nincluded; i++) {
      if (strcmp(included[i], path) == 0)
         return;
   }

   if (nincluded == maxincluded) {
      maxincluded = MAX(8, maxincluded * 2);
      included = xrealloc_array(included, maxincluded, sizeof(char *));
   }

   included[nincluded++] = xstrdup(path);
}

void push_file(const char *file, const loc_t *srcloc)
{
   char actual[PATH_MAX];
   checked_sprintf(actual, sizeof(actual), "%s", file);

   int fd = open(file, O_RDONLY);
   if (fd < 0) {
      for (int i = 0; i < include_dirs.count; i++) {
         checked_sprintf(actual, sizeof(actual), "%s" DIR_SEP "%s",
                         include_dirs.items[i], file);
         if ((fd = open(actual, O_RDONLY)) != -1)
            break;
      }
   }
   if (fd < 0 && file[0] != DIR_SEP[0]) {
      // Failing that relative to the directory of the file containing the
      // directive
      char *parent LOCAL = NULL;
      if (input_buf.dir != NULL)
         parent = xstrdup(input_buf.dir);
      else if (srcloc != NULL && !loc_invalid_p(srcloc)
               && loc_file_str(srcloc) != NULL)
         parent = file_directory(loc_file_str(srcloc));
      else {
         for (int i = (int)buf_stack.count - 1; i >= 0 && parent == NULL; i--) {
            if (buf_stack.items[i].dir != NULL)
               parent = xstrdup(buf_stack.items[i].dir);
            else if (buf_stack.items[i].file_ref != FILE_INVALID) {
               loc_t bl = { .file_ref = buf_stack.items[i].file_ref };
               if (loc_file_str(&bl) != NULL)
                  parent = file_directory(loc_file_str(&bl));
            }
         }
      }

      if (parent != NULL) {
         checked_sprintf(actual, sizeof(actual), "%s" DIR_SEP "%s", parent,
                         file);
         fd = open(actual, O_RDONLY);
      }
   }

   if (fd < 0 && file[0] != DIR_SEP[0]) {
      // The UVM sources shipped in a binary package are found without -I
      LOCAL_TEXT_BUF tb = tb_new();
      get_data_dir(tb);
      tb_cat(tb, DIR_SEP "uvm-src" DIR_SEP);
      tb_cat(tb, file);
      checked_sprintf(actual, sizeof(actual), "%s", tb_get(tb));
      fd = open(actual, O_RDONLY);
   }
   if (fd < 0) {
      diag_t *d = diag_new(DIAG_ERROR, srcloc);
      diag_scan_visible(d);
      if (errno != ENOENT)
         diag_printf(d, "opening %s: %s", file, strerror(errno));
      else {
         char *cwd LOCAL = getcwd(NULL, 0);
         diag_printf(d, "cannot find %s in the current working directory %s",
                     file, cwd);
         if (include_dirs.count > 0) {
            diag_printf(d, " or any of the supplied include directories");
            for (int i = 0; i < include_dirs.count; i++)
               diag_hint(d, NULL, "searched include directory %s",
                         include_dirs.items[i]);
         }
         diag_hint(d, NULL, "add additional include directories with the "
                   "$bold$-I$$ option");
      }
      diag_emit(d);

      push_buffer("", 0, FILE_INVALID);
   }
   else {
      if (is_null_device_handle(fd, actual)) {
         close(fd);

         file_ref_t file_ref = loc_file_ref(file, NULL);

         if (record_includes)
            note_include(actual);

         push_buffer("", 0, file_ref);
         input_buf.dir = file_directory(actual);
         return;
      }

      file_info_t info;
      if (!get_handle_info(fd, &info)) {
         close(fd);
         fatal_errno("%s: cannot get file info", file);
      }

      if (info.type != FILE_REGULAR) {
         diag_t *d = diag_new(DIAG_ERROR, srcloc);
         diag_scan_visible(d);
         diag_printf(d, "opening %s: %s", file,
                     info.type == FILE_DIR ? "is a directory"
                                           : "not a regular file");
         diag_emit(d);

         close(fd);
         push_buffer("", 0, FILE_INVALID);
         return;
      }

      void *map = NULL;
      if (info.size > 0)
         map = map_file(fd, info.size);

      close(fd);

      file_ref_t file_ref = loc_file_ref(file, map);

      if (record_includes)
         note_include(actual);

      push_buffer(map, info.size, file_ref);
      input_buf.dir = file_directory(actual);
   }
}

void pop_buffer(void)
{
   if (input_buf.protected_buf != NULL) {
      protect_wipe(input_buf.protected_buf, input_buf.protected_len + 1);
      free(input_buf.protected_buf);
      protect_pop_active();
   }
   free(input_buf.dir);
   input_buf = APOP(buf_stack);
   yylloc = LOC_INVALID;
}

void push_text(const char *buf, size_t len, file_ref_t file_ref,
               unsigned line, unsigned column)
{
   // Scan a fragment of source code at the given position in a file
   // until the matching call to pop_text without disturbing the input
   // currently being scanned

   APUSH(cond_saved, cond_stack);
   cond_stack = (cond_stack_t)AINIT;

   push_buffer(buf, len, file_ref);
   input_buf.lineno = line;
   input_buf.colno  = column;

   push_scanner();
}

void pop_text(void)
{
   pop_scanner();
   pop_buffer();

   ACLEAR(cond_stack);
   cond_stack = APOP(cond_saved);

   if (cond_saved.count == 0)
      ACLEAR(cond_saved);
}

void add_include_dir(const char *str)
{
   APUSH(include_dirs, xstrdup(str));
}

hdl_kind_t source_kind(void)
{
   return src_kind;
}

scan_buf_t get_input_buffer(void)
{
   const ptrdiff_t navail =
      (input_buf.file_start - input_buf.read_ptr) + input_buf.file_sz;
   assert(navail >= 0);

   return (scan_buf_t) {
      .ptr = navail > 0 ? input_buf.read_ptr : NULL,
      .cap = navail,
      .len = 0,
   };
}

bool scan_next(scan_buf_t *buf, char *ch)
{
   assert(buf->len <= buf->cap);
   if (buf->len == buf->cap)
      return false;
   else {
      *ch = buf->ptr[buf->len++];
      return true;
   }
}

bool scan_peek(scan_buf_t buf, char *ch)
{
   assert(buf.len <= buf.cap);
   if (buf.len == buf.cap)
      return false;
   else {
      *ch = buf.ptr[buf.len];
      return true;
   }
}

void scan_advance(scan_buf_t *buf)
{
   assert(buf->len <= buf->cap);
   buf->len++;
}

void scan_next_line(void)
{
   input_buf.colno = 0;
   input_buf.lineno += 1;
}

static loc_t macro_expand_loc(void)
{
   // Text from a macro is reported at the use of the outermost macro in
   // the file being read: macros used in an enclosing file are skipped

   int first = 0;
   for (int i = macro_stack.count - 1; i >= 0; i--) {
      if (macro_stack.items[i].include != NULL) {
         first = i + 1;
         break;
      }
   }

   for (int i = first; i < macro_stack.count; i++) {
      if (!loc_invalid_p(&(macro_stack.items[i].expandloc)))
         return macro_stack.items[i].expandloc;
   }

   for (int i = 0; i < first; i++) {
      if (!loc_invalid_p(&(macro_stack.items[i].expandloc)))
         return macro_stack.items[i].expandloc;
   }

   return LOC_INVALID;
}

token_t make_token(token_t tok, scan_buf_t buf, yylval_t lval)
{
   assert(buf.len <= buf.cap);
   assert(buf.len > 0);
   assert(buf.ptr == input_buf.read_ptr);

   if (macro_stack.count == 0 || input_buf.file_ref != FILE_INVALID) {
      const int first_col = input_buf.colno;
      input_buf.colno += buf.len;

      const int last_col = first_col + buf.len - 1;

      extern loc_t yylloc;
      yylloc = get_loc(input_buf.lineno, first_col, input_buf.lineno,
                       last_col, input_buf.file_ref);
   }
   else {
      yylloc = macro_expand_loc();
   }

   input_buf.read_ptr += buf.len;

   yylval = lval;
   return tok;
}

int get_next_char(char *b, int max_buffer)
{
   const ptrdiff_t navail =
      (input_buf.file_start - input_buf.read_ptr) + input_buf.file_sz;
   assert(navail >= 0);

   if (navail == 0)
      return 0;

   const int nchars = MIN(navail, max_buffer);

   memcpy(b, input_buf.read_ptr, nchars);
   input_buf.read_ptr += nchars;

   return nchars;
}

void begin_token(char *tok, int length)
{
   // Newline must match as a single token for the logic below to work
   assert(strchr(tok, '\n') == NULL || length == 1);

   if (macro_stack.count == 0 || input_buf.file_ref != FILE_INVALID) {
      const int first_col = input_buf.colno;
      if (*tok == '\n') {
         input_buf.colno = 0;
         input_buf.lineno += 1;
      }
      else
         input_buf.colno += length;

      const int last_col = first_col + length - 1;

      extern loc_t yylloc;
      yylloc = get_loc(input_buf.lineno, first_col, input_buf.lineno,
                       last_col, input_buf.file_ref);
   }
   else {
      yylloc = macro_expand_loc();
   }
}

const char *token_str(token_t tok)
{
   if (tok == tEOF)
      return "end of file";
   else if (tok < 128) {
      static char buf[2];
      buf[0] = tok;
      return buf;
   }
   else {
      static const char *token_strs[] = {
         "identifier", "entity", "is", "end", "generic", "port", "constant",
         "component", "configuration", "architecture", "of", "begin", "for",
         "type", "to", "all", "in", "out", "buffer", "bus", "unaffected",
         "signal", "downto", "process", "postponed", "wait", "report", ":=",
         "integer", "string", "error", "inout", "linkage", "variable", "if",
         "range", "subtype", "units", "package", "library", "use", "null",
         "function", "impure", "return", "pure", "array", "<>", "=>", "others",
         "assert", "severity", "on", "map", "then", "else", "elsif", "body",
         "while", "loop", "after", "alias", "attribute", "procedure", "exit",
         "next", "when", "case", "label", "group", "literal", "inertial",
         "transport", "reject", "bit string", "block", "with", "select",
         "generate", "access", "file", "open", "real", "until", "record",
         "new", "shared", "and", "or", "nand", "nor", "xor", "xnor", "/=",
         "<=", ">=", "**", "sll", "srl", "sla", "sra", "rol", "ror", "mod",
         "rem", "abs", "not", "guarded", "reverse_range", "protected",
         "context", "`if", "`else", "`elsif", "`end", "`error", "`warning",
         "translate_off", "translate_on", "?=", "?/=", "?<", "?<=", "?>",
         "?>=", "register", "disconnect", "??", "<<", ">>", "force", "release",
         "parameter", "coverage on", "coverage off", "PSL directive", "always",
         "->", "<->", "default", "clock", "next!", "never", "eventually!",
         "next_a", "next_a!", "next_e", "next_e!", "next_event", "next_event!",
         "module", "endmodule", "input", "output", "reg", "posedge", "negedge",
         "initial", "wire", "unsigned number", "assume", "assume_guarantee",
         "restrict", "restrict_guarantee", "strong", "fairness", "cover",
         "property", "sequence", "const", "mutable", "hdltype", "boolean",
         "bit", "bitvector", "numeric", "string", "[*", "[+]", "[->", "[=",
         "&&", "within", "system task", "view", "private", "prev", "stable",
         "rose", "fell", "ended", "nondet", "nondetv", "union", "translate on",
         "translate off", "until!", "until_", "until!_", "`timescale",
         "supply0", "supply1", "pulldown", "pullup", "===", "!==", "==", "!=",
         "(*", "*)", "number", "forever", "[[", "]]", "specify", "endspecify",
         "primitive", "endprimitive", "table", "endtable", "assign",
         "level symbol", "edge symbol", "edge indicator", "buf", "||",
         "scalar constant (0)", "scalar constant (1)", "delay file",
         "sdf version", "design", "date", "vendor", "program", "version",
         "divider", "voltage", "temperature", "cell", "celltype", "instance",
         "delay", "timing check", "timing env", "path pulse",
         "path pulse percent", "IO path", "retain", "cond", "condelse",
         "interconnect", "net delay", "device", "setup", "hold", "setuphold",
         "recovery", "removal", "recrem", "skew", "bidirectional skew", "width",
         "period", "nochange", "cond", "scond", "ccond", "path constraint",
         "period constraint", "sum", "diff", "skew constraint", "exception",
         "name", "arrival", "departure", "slack", "waveform", "increment",
         "absolute", "~&", "~|", "~^", "struct", "packed", "void", "byte",
         "shortint", "longint", "int", "integer", "time", "typedef", "logic",
         "enum", "tagged", "abort", "sync_abort", "async_abort", "before",
         "before!", "before_", "before!_", "|->", "|=>", "next", "inf",
         "repeat", "do", "endpoint", "<<", ">>", "<<<", ">>>", "task",
         "endtask", "endfunction", "`begin_keywords", "`end_keywords", "real",
         "shortreal", "realtime", "`__nvc_push", "`__nvc_pop", "++", "--",
         "var", "`default_nettype", "tri", "tri0", "tri1", "wand", "triand",
         "wor", "trior", "trireg", "uwire", "none", "localparam", "always_comb",
         "always_ff", "always_latch", "(*)", "endcase", "casex", "casez",
         "ifnone", "edge", "*>", "$setup", "$hold", "$recovery", "$removal",
         "$setuphold", "$recrem", "$width", "+:", "-:", "endgenerate",
         "`resetall", "event", "&&&", "specparam", "fork", "join", "automatic",
         "genvar", "highz0", "highz1", "strong0", "strong1", "pull0", "pull1",
         "weak0", "weak1", "small", "medium", "large", "vectored", "scalared",
         "`unconnected_drive", "`nounconnected_drive", "deassign", "signed",
         "unsigned", "disable", "class", "chandle", "export", "import",
         "endpackage", "extends", "this", "nettype", "ref", "super", "static",
         "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>=", "<<<=",
         ">>>=", "bufif0", "bufif1", "notif0", "notif1", "`protect",
         "begin_protected", "end_protected", "endprogram", "endclass",
         "virtual", "::", "defparam", "tran", "tranif0", "tranif1", "rtran",
         "rtranif0", "rtranif1", "`define", "macro end", "macro usage",
         "`ifdef", "`ifndef", "`endif", "text", "`include", "`undef",
         "`undefall", "white space", "newline", "\\", "comment", "$.",
         "final", "`\"", "`\\`\"", "``", "##", "time literal",
         "next_event_a", "next_event_a!", "next_event_e", "next_event_e!",
         "forall", "vunit", "vprop", "vmode",
         "join_none", "join_any", "interface",
         "endinterface", "modport", "break", "continue", "$", "protected",
         "local", "pure", "rand", "randc", "constraint", "inside", "dist",
         "solve", "before", "soft", "foreach", "randcase", "unique",
         "unique0", "priority", ".*", "extern", "implements", "randsequence",
         "endsequence", "timeunit", "timeprecision", "1step", "matches",
         "endproperty", "expect", "first_match", "throughout", "intersect", "weak", "nexttime", "s_nexttime", "s_always", "s_eventually", "implies", "iff", "accept_on", "reject_on", "sync_accept_on", "sync_reject_on", "s_until", "until_with", "s_until_with", "untyped", "#-#", "#=#", "clocking", "endclocking", "==?", "!=?",
         "$skew", "$timeskew", "$fullskew", "$nochange", "showcancelled",
         "noshowcancelled", "pulsestyle_onevent", "pulsestyle_ondetect", "cmos",
         "config", "endconfig", "liblist", "incdir", "include",
         "`__nvc_protect_push", "`__nvc_protect_pop",
         "nmos", "pmos", "rnmos", "rpmos", "rcmos",
      };

      if (tok >= 200 && tok - 200 < ARRAY_LEN(token_strs))
         return token_strs[tok - 200];
   }

   return "???";
}

void free_token(token_t tok, yylval_t *lval)
{
   if (tok == tBITSTRING || tok == tUNSNUM || tok == tTIMELIT)
      free(lval->str);
   else if (tok == tSTRING)
      tb_free(lval->text);

   DEBUG_ONLY(lval->str = NULL);
}

ident_t error_marker(void)
{
   return well_known(W_ERROR);
}

static void pp_defines_init(void)
{
   if (pp_defines != NULL)
      return;

   pp_defines = shash_new(16);

   pp_defines_add("VHDL_VERSION", standard_text(standard()));
   pp_defines_add("TOOL_TYPE",    "SIMULATION");
   pp_defines_add("TOOL_VENDOR",  PACKAGE_URL);
   pp_defines_add("TOOL_NAME",    PACKAGE_NAME);
   pp_defines_add("TOOL_EDITION", "GPL");
   pp_defines_add("TOOL_VERSION", PACKAGE_VERSION);
}

void pp_defines_add(const char *name, const char *value)
{
   pp_defines_init();

   bool valid = isalpha_iso88591(name[0]) || name[0] == '_';
   for (const char *p = name + 1; valid && *p; p++)
      valid &= isalnum_iso88591(*p) || *p == '_';

   if (!valid)
      errorf("\"%s\" is not a valid conditional analysis identifier", name);

   char *existing_val = shash_get(pp_defines, name);
   if (existing_val) {
      warnf("conditional analysis identifier '%s' already defined (%s)",
            name, existing_val);
      free(existing_val);
   }

   shash_put(pp_defines, name, xstrdup(value));
}

const char *pp_defines_get(const char *name)
{
   pp_defines_init();
   return shash_get(pp_defines, name);
}

void pp_defines_iter(pp_iter_t fn, void *ctx)
{
   pp_defines_init();

   const char *key;
   void *value;
   for (hash_iter_t it = HASH_BEGIN;
        shash_iter(pp_defines, &it, &key, &value); )
      (*fn)(key, value, ctx);
}

static int pp_yylex(void)
{
   const int tok = input_buf.lookahead != -1 ? input_buf.lookahead : yylex();
   input_buf.lookahead = -1;
   return tok;
}

static void pp_error(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);

   if (pperrors++ == 0 || opt_get_int(OPT_UNIT_TEST)) {
      diag_t *d = diag_new(DIAG_ERROR, &yylloc);
      diag_scan_visible(d);
      diag_vprintf(d, fmt, ap);
      diag_emit(d);
   }

   va_end(ap);
}

static bool pp_expect(int expect)
{
   const int got = pp_yylex();
   if (got != expect) {
      pp_error("expected $yellow$%s$$ while parsing conditional "
               "directive but found $yellow$%s$$", token_str(expect),
               token_str(got));
      return false;
   }

   return true;
}

static bool pp_cond_analysis_relation(void)
{
   // ( conditional_analysis_expression )
   //   | not ( conditional_analysis_expression )
   //   | conditional_analysis_identifier = string_literal
   //   | conditional_analysis_identifier /= string_literal
   //   | conditional_analysis_identifier < string_literal
   //   | conditional_analysis_identifier <= string_literal
   //   | conditional_analysis_identifier > string_literal
   //   | conditional_analysis_identifier >= string_literal

   bool result = false;
   token_t tok = pp_yylex();

   switch (tok) {
   case tLPAREN:
      result = pp_cond_analysis_expr();
      pp_expect(tRPAREN);
      break;

   case tNOT:
      pp_expect(tLPAREN);
      result = !pp_cond_analysis_expr();
      pp_expect(tRPAREN);
      break;

   case tID:
      {
         const char *name = istr(yylval.ident);
         token_t rel = pp_yylex();

         if (pp_expect(tSTRING)) {
            const char *value = shash_get(pp_defines, name);
            if (value == NULL)
               pp_error("undefined conditional analysis identifier %s", name);
            else {
               const char *cmp = tb_get(yylval.text);

               switch (rel) {
               case tEQ:
                  result = strcmp(value, cmp) == 0;
                  break;
               case tNEQ:
                  result = strcmp(value, cmp) != 0;
                  break;
               case tLT:
                  result = strcmp(value, cmp) < 0;
                  break;
               case tLE:
                  result = strcmp(value, cmp) <= 0;
                  break;
               case tGT:
                  result = strcmp(value, cmp) > 0;
                  break;
               case tGE:
                  result = strcmp(value, cmp) >= 0;
                  break;
               default:
                  pp_error("expected conditional analysis relation "
                           "but found $yellow$%s$$", token_str(rel));
                  break;
               }
            }

            tb_free(yylval.text);
         }
      }
      break;

   default:
      pp_error("unexpected $yellow$%s$$ while parsing conditional "
               "analysis relation", token_str(tok));
   }

   return result;
}

static bool pp_cond_analysis_expr(void)
{
   // conditional_analysis_relation
   //   | conditional_analysis_relation { and conditional_analysis_relation }
   //   | conditional_analysis_relation { or conditional_analysis_relation }
   //   | conditional_analysis_relation { xor conditional_analysis_relation }
   //   | conditional_analysis_relation { xnor conditional_analysis_relation }

   const bool lhs = pp_cond_analysis_relation();
   switch ((input_buf.lookahead = pp_yylex())) {
   case tAND:
      input_buf.lookahead = -1;
      return pp_cond_analysis_relation() && lhs;
   case tOR:
      input_buf.lookahead = -1;
      return pp_cond_analysis_relation() || lhs;
   case tXOR:
      input_buf.lookahead = -1;
      return pp_cond_analysis_relation() ^ lhs;
   case tXNOR:
      input_buf.lookahead = -1;
      return !(pp_cond_analysis_relation() ^ lhs);
   default:
      return lhs;
   }
   return lhs;
}

static void macro_hint_cb(diag_t *d, void *ctx)
{
   assert(macro_stack.count > 0);

   for (int i = 0; i < macro_stack.count; i++) {
      const macro_expansion_t *me = &(macro_stack.items[i]);
      if (me->include != NULL)
         diag_hint(d, &me->expandloc, "while processing `include \"%s\" "
                   "directive", me->include);
      else
         diag_hint(d, NULL, "while expanding macro %s", istr(me->macro));
   }
}

static void pp_nvc_push(void)
{
   token_t tok;
   macro_expansion_t exp = {};
   unsigned first_line, first_column, column_delta;

   if ((tok = pp_yylex()) != tSTRING)
      goto error;

   const char *text = tb_get(yylval.text);
   if (text[0] == '`')
      exp.macro = ident_new(text + 1);
   else
      exp.include = tb_claim(yylval.text);

   tb_free(yylval.text);

   if ((tok = pp_yylex()) != tCOMMA)
      goto error;

   if ((tok = pp_yylex()) != tUNSNUM)
      goto error;

   first_line = atoi(yylval.str);
   free(yylval.str);

   if ((tok = pp_yylex()) != tCOLON)
      goto error;

   if ((tok = pp_yylex()) != tUNSNUM)
      goto error;

   first_column = atoi(yylval.str);
   free(yylval.str);

   if ((tok = pp_yylex()) != tCOMMA)
      goto error;

   if ((tok = pp_yylex()) != tUNSNUM)
      goto error;

   column_delta = atoi(yylval.str);
   free(yylval.str);

   exp.expandloc = get_loc(first_line, first_column, first_line,
                           first_column + column_delta, yylloc.file_ref);

   input_buf.lineno = 0;
   input_buf.colno = 0;

   if (exp.include != NULL)
      input_buf.file_ref = loc_file_ref(exp.include, NULL);
   else
      input_buf.file_ref = FILE_INVALID;

   yylloc = LOC_INVALID;

   if (macro_stack.count == 0)
      diag_add_hint_fn(macro_hint_cb, NULL);

   APUSH(macro_stack, exp);
   return;

 error:
   pp_error("unexpected %s while parsing `__nvc_push directive",
            token_str(tok));
}

static void pp_nvc_pop(void)
{
   if (macro_stack.count == 0)
      return;

   const macro_expansion_t top = APOP(macro_stack);

   input_buf.lineno = top.expandloc.first_line;
   input_buf.file_ref = top.expandloc.file_ref;

   if (top.include == NULL)
      input_buf.lineno--;

   // Eat the following newline and adjust the next token location
   input_buf.lookahead = yylex();

   if (top.include == NULL) {
      yylloc.first_column +=
         top.expandloc.first_column + top.expandloc.column_delta + 1;
      input_buf.colno = yylloc.first_column + yylloc.column_delta;
   }

   free(top.include);

   if (macro_stack.count == 0)
      diag_remove_hint_fn(macro_hint_cb, NULL);
}

static void pp_nvc_protect_push(void)
{
   token_t tok;
   unsigned rights_id, outer_line;
   file_ref_t outer_ref = input_buf.file_ref;

   if ((tok = pp_yylex()) != tUNSNUM)
      goto error;
   rights_id = (unsigned)strtoul(yylval.str, NULL, 10);
   free(yylval.str);

   if ((tok = pp_yylex()) != tCOMMA)
      goto error;

   if ((tok = pp_yylex()) != tUNSNUM)
      goto error;
   outer_line = (unsigned)strtoul(yylval.str, NULL, 10);
   free(yylval.str);

   macro_expansion_t exp = {
      .expandloc = get_loc(outer_line, 0, outer_line, 0, outer_ref),
      .file_ref  = input_buf.file_ref,
   };
   APUSH(macro_stack, exp);

   protect_push_active(rights_id);
   input_buf.file_ref = loc_file_ref_protected(&exp.expandloc, rights_id);
   input_buf.lineno = outer_line;
   input_buf.colno = 0;
   yylloc = LOC_INVALID;
   return;

 error:
   pp_error("unexpected %s while parsing `__nvc_protect_push directive",
            token_str(tok));
}

static void pp_nvc_protect_pop(void)
{
   if (macro_stack.count == 0)
      return;

   const macro_expansion_t top = APOP(macro_stack);
   protect_pop_active();
   input_buf.file_ref = top.file_ref;
   input_buf.lineno = top.expandloc.first_line;
   yylloc = LOC_INVALID;
}

static void pp_protect_block(void)
{
   const loc_t outer_loc = yylloc;

   if (pp_yylex() != tBEGINPROT) {
      scanner_end_protect();
      pp_error("expected $yellow$begin_protected$$ after `protect");
      return;
   }

   bool after_protect = false;
   for (;;) {
      token_t token = pp_yylex();
      switch (token) {
      case tEOF:
         scanner_end_protect();
         if (protect_capture_tb != NULL) {
            protect_wipe((void *)tb_get(protect_capture_tb),
                         tb_len(protect_capture_tb));
            tb_rewind(protect_capture_tb);
         }
         pp_error("unexpected end-of-file before $yellow$end_protected$$");
         return;
      case tPROTECT:
         after_protect = true;
         break;
      case tENDPROT:
         if (after_protect) {
            scanner_end_protect();
            goto captured;
         }
         break;
      default:
         after_protect = false;
         break;
      }
   }

 captured:
   if (protect_capture_tb == NULL)
      return;

   const char *raw = tb_get(protect_capture_tb);
   const size_t raw_len = tb_len(protect_capture_tb);

   protect_result_t res;
   protect_status_t st = protect_decrypt_envelope(raw, raw_len, true,
                                                  outer_loc, true, &res);
   tb_rewind(protect_capture_tb);

   if (st != PROTECT_OK) {
      protect_free_result(&res);
      return;
   }

   const uint32_t rights_id = protect_intern_rights(&res.rights);
   const file_ref_t pref = loc_file_ref_protected(&outer_loc, rights_id);

   // Hand ownership of decrypted buffer to input_buf; wiped on pop_buffer()
   char *pt = res.plaintext;
   size_t pt_len = res.plaintext_len;
   res.plaintext = NULL;
   res.plaintext_len = 0;
   protect_free_result(&res);

   APUSH(cond_saved, cond_stack);
   cond_stack = (cond_stack_t)AINIT;

   push_buffer(pt, pt_len, pref);
   input_buf.lineno = outer_loc.first_line;
   input_buf.colno  = 0;
   input_buf.protected_buf = pt;
   input_buf.protected_len = pt_len;

   protect_push_active(rights_id);
   push_scanner();
}

token_t processed_yylex(void)
{
   assert(input_buf.lookahead == -1);

   for (;;) {
      token_t token = pp_yylex();
      switch (token) {
      case tCONDIF:
         {
            cond_state_t new = { .loc = yylloc };
            new.result = new.taken = pp_cond_analysis_expr();

            if (cond_stack.count > 0 && !ATOP(cond_stack).result) {
               // Suppress nested conditionals in not-taken branches
               new.taken = true;
               new.result = false;
            }

            pp_expect(tTHEN);

            new.loc.column_delta =
               yylloc.first_column + yylloc.column_delta - new.loc.first_column;
            new.loc.line_delta =
               yylloc.first_line + yylloc.line_delta - new.loc.first_line;

            APUSH(cond_stack, new);
         }
         break;

      case tCONDELSIF:
         {
            if (cond_stack.count == 0)
               pp_error("unexpected $yellow$%s$$ outside conditional "
                        "analysis block", token_str(token));

            const bool result = pp_cond_analysis_expr();

            if (cond_stack.count > 0) {
               if (!ATOP(cond_stack).taken) {
                  ATOP(cond_stack).result = result;
                  ATOP(cond_stack).taken = result;
               }
               else
                  ATOP(cond_stack).result = false;
            }

            pp_expect(tTHEN);
         }
         break;

      case tCONDELSE:
         {
            if (cond_stack.count == 0)
               pp_error("unexpected $yellow$%s$$ outside conditional "
                        "analysis block", token_str(token));
            else {
               cond_state_t *cs = &(cond_stack.items[cond_stack.count - 1]);
               cs->result = !(cs->taken);
            }
         }
         break;

      case tCONDEND:
         {
            if (cond_stack.count == 0)
               pp_error("unexpected $yellow$%s$$ outside conditional "
                        "analysis block", token_str(token));
            else
               APOP(cond_stack);

            if ((input_buf.lookahead = yylex()) == tIF)
               input_buf.lookahead = -1;
         }
         break;

      case tCONDERROR:
      case tCONDWARN:
         {
            loc_t loc = yylloc;
            if (pp_expect(tSTRING)) {
               loc.column_delta =
                  yylloc.first_column + yylloc.column_delta - loc.first_column;
               loc.line_delta =
                  yylloc.first_line + yylloc.line_delta - loc.first_line;

               if (cond_stack.count == 0 || ATOP(cond_stack).result) {
                  const diag_level_t level =
                     token == tCONDWARN ? DIAG_WARN : DIAG_ERROR;
                  diag_t *d = diag_new(level, &loc);
                  diag_scan_visible(d);
                  diag_printf(d, "%s", tb_get(yylval.text));
                  diag_emit(d);
               }

               tb_free(yylval.text);
            }
         }
         break;

      case tEOF:
         if (input_buf.protected_buf != NULL) {
            while (cond_stack.count > 0) {
               diag_t *d = diag_new(DIAG_ERROR, &(ATOP(cond_stack).loc));
               diag_scan_visible(d);
               diag_printf(d, "unterminated conditional analysis block");
               diag_emit(d);
               APOP(cond_stack);
            }
            pop_scanner();
            pop_buffer();
            ACLEAR(cond_stack);
            cond_stack = APOP(cond_saved);
            if (cond_saved.count == 0)
               ACLEAR(cond_saved);
            break;
         }
         while (cond_stack.count > 0) {
            diag_t *d = diag_new(DIAG_ERROR, &(ATOP(cond_stack).loc));
            diag_scan_visible(d);
            diag_printf(d, "unterminated conditional analysis block");
            diag_emit(d);
            APOP(cond_stack);
         }
         return tEOF;

      case tNVCPUSH:
         pp_nvc_push();
         break;

      case tNVCPOP:
         pp_nvc_pop();
         break;

      case tNVCPROTPUSH:
         pp_nvc_protect_push();
         break;

      case tNVCPROTPOP:
         pp_nvc_protect_pop();
         break;

      case tPROTECT:
         pp_protect_block();
         break;

      default:
         if (cond_stack.count == 0 || ATOP(cond_stack).result)
            return token;
         else {
            free_token(token, &yylval);
            break;
         }
      }
   }
}

const char *verilog_version_string(vlog_version_t vers)
{
   static const char *const map[] = {
      [VLOG_1364_1995] = "1364-1995",
      [VLOG_1364_2001_NOCONFIG] = "1364-2001-noconfig",
      [VLOG_1364_2001] = "1364-2001",
      [VLOG_1364_2005] = "1364-2005",
      [VLOG_1800_2005] = "1800-2005",
      [VLOG_1800_2009] = "1800-2009",
      [VLOG_1800_2012] = "1800-2012",
      [VLOG_1800_2017] = "1800-2017",
      [VLOG_1800_2023] = "1800-2023",
   };
   return map[vers];
}

bool parse_verilog_version(const char *str, vlog_version_t *vers)
{
   for (vlog_version_t i = 0; i < VLOG_1800_2023 + 1; i++) {
      if (strcmp(str, verilog_version_string(i)) == 0) {
         *vers = i;
         return true;
      }
   }

   return false;
}

vlog_version_t sv_standard_keywords(sv_standard_t std)
{
   switch (std) {
   case SV_STD_05: return VLOG_1800_2005;
   case SV_STD_09: return VLOG_1800_2009;
   case SV_STD_12: return VLOG_1800_2012;
   case SV_STD_17: return VLOG_1800_2017;
   case SV_STD_23:
   default:        return VLOG_1800_2023;
   }
}

void set_default_keywords(vlog_version_t vers)
{
   default_keywords = vers;
}

void push_keywords(vlog_version_t vers)
{
   APUSH(keywords_stack, vers);
}

bool pop_keywords(void)
{
   if (keywords_stack.count == 0)
      return false;
   else {
      APOP(keywords_stack);
      return true;
   }
}

bool get_verilog_keywords(vlog_version_t *vers)
{
   if (keywords_stack.count == 0) {
      *vers = default_keywords;
      return false;
   }
   else {
      *vers = keywords_stack.items[keywords_stack.count - 1];
      return true;
   }
}
