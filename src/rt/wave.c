//
//  Copyright (C) 2013-2026  Nick Gasson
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
#include "protect.h"
#include "fstapi.h"
#include "hash.h"
#include "jit/jit-layout.h"
#include "option.h"
#include "rt/defs.h"
#include "rt/model.h"
#include "rt/mtprof.h"
#include "rt/sparse.h"
#include "rt/structs.h"
#include "rt/wave.h"
#include "svcore/core-rt.h"
#include "printf.h"
#include "tree.h"
#include "type.h"
#include "vlog/vlog-node.h"
#include "vlog/vlog-util.h"

#include <assert.h>
#include <unistd.h>
#include <limits.h>
#include <string.h>
#include <errno.h>

#if !defined __CYGWIN__ && !defined __MINGW32__
#include <libgen.h>
#endif

#define USE_FST_ENUMS 0

typedef struct {
   char  *text;
   size_t len;
} glob_t;

typedef A(glob_t) glob_array_t;

typedef struct _fst_data fst_data_t;
typedef struct _fst_tap fst_tap_t;

typedef void (*fst_fmt_fn_t)(rt_watch_t *, fst_data_t *);

typedef struct {
   int64_t  mult;
   char    *name;
} fst_unit_t;

typedef struct {
   unsigned  count;
   unsigned  size;
   char     *strings;
} fst_enum_t;

typedef struct {
   fst_fmt_fn_t                 fn;
   enum fstVarType              vartype;
   enum fstSupplementalDataType sdt;
   unsigned                     size;
   unsigned                     nunits;
   bool                         owns_literals;   // u.literals.strings
   bool                         owns_units;      // u.units and the names
   union {
      const char    *map;
      fst_unit_t    *units;
      fst_enum_t     literals;
      fstEnumHandle  enumh;
   } u;
} fst_type_t;

typedef struct _fst_data {
   wave_dumper_t *dumper;
   fst_type_t    *type;
   rt_watch_t    *watch;
   tree_t         decl;
   rt_signal_t   *signal;
   unsigned       size;
   unsigned       count;
   unsigned       offset;   // First bit of the signal which is shown
   uint8_t       *shadow;   // Elements of an array as last written
   bool           own_type;  // A private copy of the type
   fstHandle      handle[];
} fst_data_t;

typedef A(fst_data_t *) data_array_t;

// The last value an island delivered for a single bit signal in the current
// time step, written to the dump with the other changes of the step
struct _fst_tap {
   wave_dumper_t *dumper;
   fstHandle      handle;
   uint8_t        value;
   bool           queued;
};

typedef A(fst_tap_t *) tap_array_t;
typedef A(wave_direct_t *) direct_array_t;

typedef struct {
   int64_t      length;
   int64_t      msb;
   int64_t      lsb;
   range_kind_t dir;
} fst_dim_t;

typedef struct {
   FILE       *file;
   int         colour;
   text_buf_t *hier;
   bool        end_of_record;
} gtkw_writer_t;

// Arrays which are not dumped, listed in one note at the end of the setup
typedef struct {
   unsigned  count;
   char     *names[4];   // The first few
} skip_list_t;

typedef enum {
   ARRAY_DUMP,
   ARRAY_OFF,        // Without --dump-arrays
   ARRAY_OVERSIZE,   // Over the limits of --dump-arrays and its bits
} array_policy_t;

typedef enum {
   MEM_STRUCT,   // Unpacked struct/union (deref t_rec * at base + offset)
   MEM_UARRAY,   // Fixed-size DT_DYNARRAY (ffi_uarray_t at base + offset)
   MEM_CARRAY,   // Inline fixed-size array (contiguous at base + offset)
   MEM_VEC2,     // MIR_TYPE_VEC2 (width <= 64 inline, > 64 pointer)
   MEM_VEC4,     // MIR_TYPE_VEC4 (width <= 64 inline[2], > 64 pointer[2])
   MEM_REAL,     // MIR_TYPE_REAL (double at base + offset)
} fst_mem_kind_t;

typedef struct _fst_mem_node fst_mem_node_t;

struct _fst_mem_node {
   fst_mem_kind_t kind;
   uint32_t       offset;
   union {
      struct {
         fst_mem_node_t *children;
         uint32_t        nchildren;
      } rec;
      struct {
         fst_mem_node_t *elems;
         uint32_t        length;
         uint32_t        stride;
      } arr;
      struct {
         fstHandle  handle;
         uint32_t   width;
         uint64_t  *shadow;
         uint64_t   inline_sh[2];
      } leaf;
   } u;
};

typedef struct {
   void           *slot;
   fst_mem_node_t  root;
} fst_mem_root_t;

typedef A(fst_mem_root_t *) mem_root_array_t;

// The total of the bits of the arrays dumped by --dump-arrays is at most
// this many times the limit for one array
#define ARRAY_TOTAL_FACTOR 16

typedef struct _wave_dumper {
   tree_t           top;
   void            *fst_ctx;
   rt_model_t      *model;
   gtkw_writer_t   *gtkw;
   FILE            *vcdfile;
   char            *tmpfst;
   char            *final_file;   // Where the FST goes when it is complete
   uint64_t         last_flush_us;
   uint64_t         last_flush_time;
   uint64_t         last_time;
   bool             steady;       // Initial values written
   jit_t           *jit;
   hash_t          *typecache;
   hash_t          *vlog_data;    // Block to the net declarations dumped
   tree_t          *blocks;       // Instances being walked, innermost last
   unsigned         nblocks;
   unsigned         maxblocks;
   fst_type_t      *datatypes[DT_STRING + 1];
   data_array_t     dumped;
   mem_root_array_t mem_roots;    // Unpacked structs/unions and their arrays
   rt_sampler_t    *sampler;      // Model sampler for mem_roots
   tap_array_t      taps;         // Changed in this time step
   tap_array_t      tap_blocks;   // Allocated blocks of taps
   fst_tap_t       *tap_next;
   unsigned         tap_free;
   void            *scratch;     // Reused by the format callbacks
   size_t           scratch_size;
   skip_list_t      skipped;      // Memories left out without --dump-arrays
   skip_list_t      oversize;     // Arrays over the limits of --dump-arrays
   uint64_t         array_bits;   // Dumped by --dump-arrays so far
   direct_array_t   direct_q;     // Direct nets changed in this time step
   direct_array_t   direct_all;   // Every direct net
   fst_data_t     **direct_sorted;  // Dumped variables ordered by signal
   unsigned         direct_nsorted;
} wave_dumper_t;

static glob_array_t incl;
static glob_array_t excl;
static double       flush_interval = -1.0;

static void fst_process_signal(wave_dumper_t *wd, rt_scope_t *scope, tree_t d,
                               type_t type, text_buf_t *tb);
static bool wave_should_dump(rt_scope_t *scope, ident_t id);
static void fst_sample_mem_roots(wave_dumper_t *wd, uint64_t now, bool initial);

static void wave_object_path(rt_scope_t *scope, ident_t id, text_buf_t *tb)
{
   get_path_name(scope, tb);
   tb_append(tb, ':');
   tb_istr(tb, id);
   tb_downcase(tb);
}

static bool wave_exact_include(rt_scope_t *scope, ident_t id)
{
   // An include glob with no wildcard which names this object

   if (incl.count == 0)
      return false;

   LOCAL_TEXT_BUF tb = tb_new();
   wave_object_path(scope, id, tb);

   for (int i = 0; i < incl.count; i++) {
      if (strchr(incl.items[i].text, '*') == NULL
          && strcmp(incl.items[i].text, tb_get(tb)) == 0)
         return true;
   }

   return false;
}

static void skip_list_add(skip_list_t *l, rt_scope_t *scope, ident_t id)
{
   if (l->count < ARRAY_LEN(l->names)) {
      // The name as an include glob matches it
      LOCAL_TEXT_BUF path = tb_new();
      wave_object_path(scope, id, path);
      l->names[l->count] = tb_claim(path);
   }
   l->count++;
}

static void skip_list_names(skip_list_t *l, text_buf_t *tb)
{
   const unsigned nshown = MIN(l->count, ARRAY_LEN(l->names));
   for (unsigned i = 0; i < nshown; i++) {
      tb_printf(tb, "%s%s", i > 0 ? ", " : "", l->names[i]);
      free(l->names[i]);
      l->names[i] = NULL;
   }
   if (l->count > nshown)
      tb_printf(tb, " and %u more", l->count - nshown);
}

static void wave_skip_notes(wave_dumper_t *wd)
{
   if (wd->skipped.count > 0) {
      const unsigned n = wd->skipped.count;
      LOCAL_TEXT_BUF tb = tb_new();
      skip_list_names(&(wd->skipped), tb);
      notef("not dumped to the waveform: %u unpacked array%s (memories): %s; "
            "pass $bold$--dump-arrays$$ to include %s or $bold$--include$$ "
            "with the full name of one", n, n == 1 ? "" : "s", tb_get(tb),
            n == 1 ? "it" : "them");
      wd->skipped.count = 0;
   }

   if (wd->oversize.count > 0) {
      const unsigned n = wd->oversize.count;
      LOCAL_TEXT_BUF tb = tb_new();
      skip_list_names(&(wd->oversize), tb);

      LOCAL_TEXT_BUF limits = tb_new();
      const int max_length = opt_get_int(OPT_DUMP_ARRAYS);
      if (max_length < INT_MAX)
         tb_printf(limits, "%d elements, ", max_length);
      const size_t max_bits = opt_get_size(OPT_DUMP_ARRAYS_BITS);
      tb_printf(limits, "%zu bits per array and %zu in total", max_bits,
                max_bits * ARRAY_TOTAL_FACTOR);

      notef("not dumped to the waveform: %u array%s over the limits of "
            "$bold$--dump-arrays$$ (%s): %s; raise them with "
            "$bold$--dump-arrays-bits$$ or pass $bold$--include$$ with the "
            "full name of one", n, n == 1 ? "" : "s", tb_get(limits),
            tb_get(tb));
      wd->oversize.count = 0;
   }
}

static array_policy_t wave_array_policy(wave_dumper_t *wd, rt_scope_t *scope,
                                        ident_t id, uint64_t length,
                                        uint64_t bits)
{
   // Whether an array of LENGTH elements in the first dimension and BITS
   // bits in all is dumped: an include which names it exactly overrides
   // the limits of --dump-arrays and the total of the arrays it dumps

   if (wave_exact_include(scope, id))
      return ARRAY_DUMP;
   else if (opt_get_int(OPT_DUMP_ARRAYS) <= 0)
      return ARRAY_OFF;
   else if (!wave_array_in_limits(length, bits))
      return ARRAY_OVERSIZE;

   const size_t max_bits = opt_get_size(OPT_DUMP_ARRAYS_BITS);
   if (max_bits > 0 && wd->array_bits + bits > max_bits * ARRAY_TOTAL_FACTOR)
      return ARRAY_OVERSIZE;

   wd->array_bits += bits;
   return ARRAY_DUMP;
}

static bool should_dump_array(wave_dumper_t *wd, rt_scope_t *scope,
                              tree_t where, unsigned length, uint64_t bits)
{
   switch (wave_array_policy(wd, scope, tree_ident(where), length, bits)) {
   case ARRAY_DUMP:
      return true;
   case ARRAY_OVERSIZE:
      skip_list_add(&(wd->oversize), scope, tree_ident(where));
      return false;
   case ARRAY_OFF:
      break;
   }

   static bool warned = false;
   if (warned)
      return false;

   notef("arrays of composite types such as %pT are not dumped; "
         "pass $bold$--dump-arrays$$ to include these in the waveform dump",
         tree_type(where));

   warned = true;
   return false;
}

static void fst_close(rt_model_t *m, void *arg)
{
   wave_dumper_t *wd = arg;

   rt_svcore_wave_detach(m);

   if (wd->sampler != NULL) {
      fst_sample_mem_roots(wd, model_now(m, NULL), false);
      model_remove_sampler(m, wd->sampler);
      wd->sampler = NULL;
   }

   fstWriterEmitTimeChange(wd->fst_ctx, model_now(m, NULL));
   fstWriterClose(wd->fst_ctx);

   if (wd->final_file != NULL) {
      // The complete file replaces the snapshots
      char *running = xasprintf("%s.run", wd->final_file);
      if (rename(running, wd->final_file) != 0)
         fatal_errno("rename: %s", running);
      free(running);
      free(wd->final_file);
      wd->final_file = NULL;
   }

   if (wd->vcdfile) {
      if (wd->dumped.count == 0 && wd->mem_roots.count == 0) {
         // The FST writer leaves a file with no variables that the reader
         // rejects (every signal excluded, or no include glob matched):
         // write the header of an empty VCD instead
         fprintf(wd->vcdfile, "$version\n\t%s\n$end\n"
                 "$timescale\n\t1fs\n$end\n$enddefinitions $end\n",
                 PACKAGE_STRING);
      }
      else {
         void *xc = fstReaderOpen(wd->tmpfst);
         if (xc == NULL)
            fatal("fstReaderOpen failed for temporary FST file");

         fstReaderSetVcdExtensions(xc, 1);
         if (!fstReaderProcessHier(xc, wd->vcdfile))
            fatal("fstReaderProcessHier failed");

         fstReaderSetFacProcessMaskAll(xc);
         fstReaderIterBlocks(xc, NULL, NULL, wd->vcdfile);

         fstReaderClose(xc);
      }

      fclose(wd->vcdfile);
      wd->vcdfile = NULL;

      if (unlink(wd->tmpfst) != 0)
         fatal_errno("unlink: %s", wd->tmpfst);

#if !defined __CYGWIN__ && !defined __MINGW32__
      char *tmpdir = dirname(wd->tmpfst);
      if (rmdir(tmpdir) != 0)
         fatal_errno("rmdir: %s", tmpdir);
#endif

      free(wd->tmpfst);
      wd->tmpfst = NULL;
   }

   wd->fst_ctx = NULL;
   wd->model   = NULL;
}

static inline void fst_write_binary(uint64_t val, size_t size, char *buf)
{
   for (size_t j = 0; j < size; j++)
      buf[size - 1 - j] = (val & (UINT64_C(1) << j)) ? '1' : '0';
   buf[size] = '\0';
}

// The initial values are read before the simulation has started, when an
// island may not yet have published a signal.  After that every dumped
// signal has an observer, which an island serves by publishing the signal
// whenever it changes, so the kernel copy is current in a callback and the
// lookup of the owning island in signal_value can be skipped
static inline const void *wave_value(const fst_data_t *data)
{
   if (unlikely(!data->dumper->steady))
      return signal_value(data->signal);
   return data->signal->shared.data;
}

static inline size_t wave_expand(const fst_data_t *data, uint64_t *buf,
                                 size_t max)
{
   if (unlikely(!data->dumper->steady))
      return signal_expand(data->signal, buf, max);
   return signal_expand_observed(data->signal, buf, max);
}

// A buffer for the format callbacks.  These must not use the stack as the
// size depends on the dumped signal and large arrays or vectors would
// overflow it.  The buffer only ever grows so the hot path does not allocate
static void *wave_scratch(wave_dumper_t *wd, size_t bytes)
{
   if (unlikely(bytes > wd->scratch_size)) {
      wd->scratch = xrealloc(wd->scratch, bytes);
      wd->scratch_size = bytes;
   }
   return wd->scratch;
}

// The elements of an array which may have changed since the watch last
// ran, [*first, *end), from the nexuses which had events
static void wave_elem_range(fst_data_t *data, rt_watch_t *w,
                            unsigned scalars, int *first, int *end)
{
   *first = 0;
   *end = data->count;

   uint32_t lo, hi;
   watch_take_range(w, &lo, &hi);

   if (hi != UINT32_MAX && data->shadow != NULL && data->dumper->steady) {
      *first = MIN(lo / scalars, data->count);
      *end = MIN((hi + scalars - 1) / scalars, data->count);
   }
}

// The next element of an array at or after FROM and before END whose value
// changed since it was last written to the dump, or -1 when there are no
// more.  The watch covers the whole signal, so comparing with a copy of
// the elements as last written keeps a write to one element of a large
// array from emitting every element.  The initial values write every
// element.
static int wave_next_changed(fst_data_t *data, const uint8_t *cur,
                             size_t ebytes, int from, int end)
{
   const size_t total = (size_t)data->count * ebytes;

   if (unlikely(!data->dumper->steady || data->shadow == NULL)) {
      if (from == 0) {
         if (data->shadow == NULL)
            data->shadow = xmalloc(total);
         memcpy(data->shadow, cur, total);
      }
      return from < data->count ? from : -1;
   }

   uint8_t *shadow = data->shadow;
   const size_t limit = (size_t)end * ebytes;
   size_t pos = (size_t)from * ebytes;
   for (; pos + sizeof(uint64_t) <= limit; pos += sizeof(uint64_t)) {
      uint64_t a, b;
      memcpy(&a, cur + pos, sizeof(uint64_t));
      memcpy(&b, shadow + pos, sizeof(uint64_t));
      if (a != b)
         break;
   }

   for (; pos < limit && cur[pos] == shadow[pos]; pos++)
      ;

   if (pos >= limit)
      return -1;

   const size_t elem = pos / ebytes;
   memcpy(shadow + elem * ebytes, cur + elem * ebytes, ebytes);
   return elem;
}

static inline uint64_t wave_scalar(const uint8_t *p, unsigned size)
{
   switch (size) {
   case 1: return *p;
   case 2: { uint16_t v; memcpy(&v, p, 2); return v; }
   case 4: { uint32_t v; memcpy(&v, p, 4); return v; }
   default: { uint64_t v; memcpy(&v, p, 8); return v; }
   }
}

static void fst_fmt_int(rt_watch_t *w, fst_data_t *data)
{
   const size_t bsize = data->type->size + 1;

   if (data->count > 1) {
      // Arrays: only the elements which changed
      char *buf = wave_scratch(data->dumper, bsize);
      const uint8_t *p = wave_value(data);
      const unsigned esize = data->signal->nexus.size;
      int first, end;
      wave_elem_range(data, w, 1, &first, &end);
      for (int i = wave_next_changed(data, p, esize, first, end); i >= 0;
           i = wave_next_changed(data, p, esize, i + 1, end)) {
         const uint64_t val = wave_scalar(p + i * esize, esize);
         fst_write_binary(val, data->type->size, buf);
         fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[i], buf);
      }
      return;
   }

   uint64_t val;
   char *buf = wave_scratch(data->dumper, bsize);
   wave_expand(data, &val, 1);
   fst_write_binary(val, data->type->size, buf);
   fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[0], buf);
}

static void fst_fmt_real(rt_watch_t *w, fst_data_t *data)
{
   const void *buf = wave_value(data);
   fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[0], buf);
}

static void fst_fmt_physical(rt_watch_t *w, fst_data_t *data)
{
   uint64_t val;
   wave_expand(data, &val, 1);

   fst_unit_t *unit = data->type->u.units;
   while ((val % unit->mult) != 0)
      ++unit;

   char buf[128];
   checked_sprintf(buf, sizeof(buf), "%"PRIi64" %s",
                   val / unit->mult, unit->name);

   fstWriterEmitVariableLengthValueChange(
      data->dumper->fst_ctx, data->handle[0], buf, strlen(buf));
}

static void fst_emit_chars(fst_data_t *data, int i, const uint8_t *p)
{
   if (likely(data->type->u.map != NULL)) {
      char *buf = wave_scratch(data->dumper, data->size);
      for (int j = 0; j < data->size; j++)
         buf[j] = data->type->u.map[p[j]];
      fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[i], buf);
   }
   else
      fstWriterEmitVariableLengthValueChange(
         data->dumper->fst_ctx, data->handle[i], p, data->size);
}

static void fst_fmt_chars(rt_watch_t *w, fst_data_t *data)
{
   const uint8_t *p = wave_value(data);
   if (data->count > 1) {
      // Arrays: only the elements which changed
      int first, end;
      wave_elem_range(data, w, data->size, &first, &end);
      for (int i = wave_next_changed(data, p, data->size, first, end); i >= 0;
           i = wave_next_changed(data, p, data->size, i + 1, end))
         fst_emit_chars(data, i, p + (size_t)i * data->size);
   }
   else
      fst_emit_chars(data, 0, p);
}

#if !USE_FST_ENUMS
static void fst_emit_enum(fst_data_t *data, int i, uint64_t val)
{
   fst_enum_t *e = &(data->type->u.literals);
   assert(val < e->count);

   const char *literal = e->strings + val * e->size;
   fstWriterEmitVariableLengthValueChange(data->dumper->fst_ctx,
                                          data->handle[i],
                                          literal,
                                          strnlen(literal, e->size));
}

static void fst_fmt_enum(rt_watch_t *w, fst_data_t *data)
{
   if (data->count > 1) {
      // Arrays: only the elements which changed
      const uint8_t *p = wave_value(data);
      const unsigned esize = data->signal->nexus.size;
      int first, end;
      wave_elem_range(data, w, 1, &first, &end);
      for (int i = wave_next_changed(data, p, esize, first, end); i >= 0;
           i = wave_next_changed(data, p, esize, i + 1, end))
         fst_emit_enum(data, i, wave_scalar(p + i * esize, esize));
      return;
   }

   uint64_t val;
   wave_expand(data, &val, 1);
   fst_emit_enum(data, 0, val);
}
#endif

static void fst_emit_verilog(fst_data_t *data, int i, const uint8_t *p)
{
   char *buf = wave_scratch(data->dumper, data->size);
   for (int j = 0; j < data->size; j++)
      buf[j] = data->type->u.map[p[j] & 3];
   fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[i], buf);
}

static void fst_fmt_verilog(rt_watch_t *w, fst_data_t *data)
{
   const uint8_t *p = wave_value(data) + data->offset;
   if (data->count > 1) {
      // Arrays: only the elements which changed
      int first, end;
      wave_elem_range(data, w, data->size, &first, &end);
      for (int i = wave_next_changed(data, p, data->size, first, end); i >= 0;
           i = wave_next_changed(data, p, data->size, i + 1, end))
         fst_emit_verilog(data, i, p + (size_t)i * data->size);
   }
   else
      fst_emit_verilog(data, 0, p);
}

static void fst_fmt_verilog_packed4(rt_watch_t *w, fst_data_t *data)
{
   rt_signal_t *s = data->signal;
   const uint32_t width = s->bit_width;
   const int nwords = (width + 63) / 64;
   const uint64_t *abits = (const uint64_t *)wave_value(data);
   const uint64_t *bbits = abits + nwords;

   char *buf = wave_scratch(data->dumper, data->size);
   const uint32_t start = data->offset;
   for (uint32_t j = 0; j < data->size; j++) {
      const uint32_t bit = width - 1 - (start + j);
      const uint64_t a = (abits[bit / 64] >> (bit % 64)) & 1;
      const uint64_t b = (bbits[bit / 64] >> (bit % 64)) & 1;
      buf[j] = data->type->u.map[(b << 1) | a];
   }
   fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[0], buf);
}

static void fst_fmt_verilog_packed2(rt_watch_t *w, fst_data_t *data)
{
   rt_signal_t *s = data->signal;
   const uint32_t width = s->bit_width;
   const uint64_t *abits = (const uint64_t *)wave_value(data);

   char *buf = wave_scratch(data->dumper, data->size);
   const uint32_t start = data->offset;
   for (uint32_t j = 0; j < data->size; j++) {
      const uint32_t bit = width - 1 - (start + j);
      const uint64_t a = (abits[bit / 64] >> (bit % 64)) & 1;
      buf[j] = data->type->u.map[a];
   }
   fstWriterEmitValueChange(data->dumper->fst_ctx, data->handle[0], buf);
}

static void fst_event_cb(uint64_t now, rt_signal_t *s, rt_watch_t *w,
                         void *user)
{
   fst_data_t *data = user;

   // The engine writes a direct net itself from its own state: an event on
   // the kernel signal (the time zero init event of a net published before
   // the dump started) would write the stale kernel value over it
   if (unlikely(s != NULL && (s->shared.flags & SIG_F_WDIRECT)))
      return;

   if (now != data->dumper->last_time) {
      fstWriterEmitTimeChange(data->dumper->fst_ctx, now);
      data->dumper->last_time = now;
   }

   if (likely(data != NULL))
      (*data->type->fn)(w, data);
}

static void fst_tap_flush(rt_model_t *m, void *arg)
{
   wave_dumper_t *wd = arg;

   const uint64_t now = model_now(m, NULL);
   if (now != wd->last_time) {
      fstWriterEmitTimeChange(wd->fst_ctx, now);
      wd->last_time = now;
   }

   static const char map[4] = { '0', '1', 'z', 'x' };

   for (unsigned i = 0; i < wd->taps.count; i++) {
      fst_tap_t *t = wd->taps.items[i];
      t->queued = false;
      fstWriterEmitValueChange(wd->fst_ctx, t->handle, &(map[t->value & 3]));
   }

   wd->taps.count = 0;
}

static void fst_tap_cb(void *user, unsigned value)
{
   fst_tap_t *t = user;
   t->value = value;

   if (!t->queued) {
      t->queued = true;

      wave_dumper_t *wd = t->dumper;
      if (wd->taps.count == 0)
         model_defer_postponed(wd->model, fst_tap_flush, wd);
      APUSH(wd->taps, t);
   }
}

////////////////////////////////////////////////////////////////////////////////
// Direct sink: nets of an engine written to the dump from the engine's state

// A net which is only dumped is not published to its kernel signal.  The
// engine queues it when its value may have changed and one postponed
// callback per time step writes every queued net to every variable of the
// dump that shows it.  The kernel signal is stale while a net is direct:
// anything else which uses the signal makes the net leave

struct _wave_direct {
   wave_dumper_t  *dumper;
   const uint64_t *a;        // Engine words, B is NULL for a two-state net
   const uint64_t *b;
   uint64_t       *last;     // A then B words as last written
   uint32_t        width;
   uint32_t        nwords;
   uint64_t        wm;       // Valid bits of the last word
   bool            queued;
   unsigned        n;
   struct {
      fstHandle    handle;
      bool         two;      // Two-state: B is ignored
      const char  *map;      // Characters for the value bits
   }               var[];    // The dump variables which show the net
};

static int direct_cmp(const void *x, const void *y)
{
   const fst_data_t *p = *(fst_data_t *const *)x, *q = *(fst_data_t *const *)y;
   return p->signal < q->signal ? -1 : p->signal > q->signal ? 1 : 0;
}

// The characters of the bits A and B of one word, most significant first
static void direct_chars(char *buf, uint32_t width, uint64_t a, uint64_t b,
                         const char *map)
{
   uint32_t rem = width;
   char *p = buf;

   if (b == 0 && map[0] == '0' && map[1] == '1') {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      while (rem >= 8) {
         // Eight bits at a time, one byte for each
         rem -= 8;
         const uint64_t rep = (uint64_t)((a >> rem) & 0xff)
            * UINT64_C(0x0101010101010101);
         const uint64_t m = rep & UINT64_C(0x0102040810204080);
         const uint64_t out = (((m + UINT64_C(0x7f7f7f7f7f7f7f7f)) >> 7)
                               & UINT64_C(0x0101010101010101))
            + UINT64_C(0x3030303030303030);
         memcpy(p, &out, 8);
         p += 8;
      }
#endif
      while (rem-- > 0)
         *p++ = '0' + ((a >> rem) & 1);
      return;
   }

   while (rem-- > 0)
      *p++ = map[((a >> rem) & 1) | (((b >> rem) & 1) << 1)];
}

static void direct_emit(wave_dumper_t *wd, wave_direct_t *d, const uint64_t *a,
                        const uint64_t *b)
{
   if (d->width == 1) {
      // The common case: one character for every variable
      const unsigned bit = (a[0] & 1) | (b != NULL ? (b[0] & 1) << 1 : 0);
      for (unsigned k = 0; k < d->n; k++) {
         const char c = d->var[k].map[d->var[k].two ? (bit & 1) : bit];
         fstWriterEmitValueChange(wd->fst_ctx, d->var[k].handle, &c);
      }
      return;
   }

   const char *prev_map = NULL;
   bool prev_two = false;
   char *buf = NULL;
   for (unsigned k = 0; k < d->n; k++) {
      const char *map = d->var[k].map;
      const bool two = d->var[k].two;
      if (map != prev_map || two != prev_two) {
         buf = wave_scratch(wd, d->width + 1);
         if (d->nwords == 1)
            direct_chars(buf, d->width, a[0], (b == NULL || two) ? 0 : b[0],
                         map);
         else {
            for (uint32_t j = 0; j < d->width; j++) {
               const uint32_t bit = d->width - 1 - j;
               const uint64_t av = (a[bit / 64] >> (bit % 64)) & 1;
               const uint64_t bv = (b == NULL || two)
                  ? 0 : ((b[bit / 64] >> (bit % 64)) & 1);
               buf[j] = map[(bv << 1) | av];
            }
         }
         prev_map = map;
         prev_two = two;
      }
      fstWriterEmitValueChange(wd->fst_ctx, d->var[k].handle, buf);
   }
}

static inline void direct_time(wave_dumper_t *wd, uint64_t now)
{
   if (now != wd->last_time) {
      fstWriterEmitTimeChange(wd->fst_ctx, now);
      wd->last_time = now;
   }
}

static void direct_flush(rt_model_t *m, void *arg)
{
   wave_dumper_t *wd = arg;
   const uint64_t now = model_now(m, NULL);

   for (unsigned i = 0; i < wd->direct_q.count; i++) {
      wave_direct_t *d = wd->direct_q.items[i];
      d->queued = false;

      if (likely(d->nwords == 1)) {
         const uint64_t a = d->a[0] & d->wm;
         const uint64_t b = d->b != NULL ? (d->b[0] & d->wm) : 0;
         if (a == d->last[0] && b == d->last[1])
            continue;

         d->last[0] = a;
         d->last[1] = b;
         direct_time(wd, now);
         direct_emit(wd, d, &a, d->b != NULL ? &b : NULL);
         continue;
      }

      uint64_t a[4], b[4];
      uint64_t *ha = NULL, *pa = a, *pb = b;
      if (d->nwords > ARRAY_LEN(a)) {
         ha = xmalloc_array(2 * d->nwords, sizeof(uint64_t));
         pa = ha;
         pb = ha + d->nwords;
      }

      bool changed = false;
      for (uint32_t w = 0; w < d->nwords; w++) {
         const uint64_t wm = w + 1 < d->nwords ? UINT64_MAX : d->wm;
         pa[w] = d->a[w] & wm;
         pb[w] = d->b != NULL ? (d->b[w] & wm) : 0;
         changed |= pa[w] != d->last[w] || pb[w] != d->last[d->nwords + w];
      }

      if (changed) {
         for (uint32_t w = 0; w < d->nwords; w++) {
            d->last[w] = pa[w];
            d->last[d->nwords + w] = pb[w];
         }
         direct_time(wd, now);
         direct_emit(wd, d, pa, d->b != NULL ? pb : NULL);
      }

      free(ha);
   }

   wd->direct_q.count = 0;
}

bool wave_watch_is_dumper(const rt_watch_t *w)
{
   return w != NULL && w->fn == fst_event_cb;
}

static bool direct_watch_is_dump(rt_wakeable_t *w)
{
   return w->kind == W_WATCH
      && container_of(w, rt_watch_t, wakeable)->fn == fst_event_cb;
}

static bool direct_nexus_free(rt_signal_t *sig)
{
   // Nothing but the dump may watch or drive the signal
   const rt_nexus_t *nx = &(sig->nexus);
   for (uint32_t ni = 0; ni < sig->n_nexus; ni++, nx = nx->chain) {
      if (nx->outputs != NULL || (nx->flags & NET_F_FORCED))
         return false;
      else if (nx->pending == NULL)
         continue;
      else if (pointer_tag(nx->pending) == 1) {
         if (!direct_watch_is_dump(untag_pointer(nx->pending, rt_wakeable_t)))
            return false;
      }
      else {
         const rt_pending_t *p = untag_pointer(nx->pending, rt_pending_t);
         for (unsigned i = 0; i < p->count; i++) {
            if (p->wake[i] != NULL && !direct_watch_is_dump(p->wake[i]))
               return false;
         }
      }
   }

   return true;
}

wave_direct_t *wave_direct_new(wave_dumper_t *wd, rt_signal_t *sig,
                               int32_t off, uint32_t width, const uint64_t *a,
                               const uint64_t *b, const uint64_t *init_a,
                               const uint64_t *init_b)
{
   if (!wd->steady || (sig->shared.flags & SIG_F_STD_LOGIC))
      return NULL;

   if (wd->direct_sorted == NULL) {
      wd->direct_nsorted = wd->dumped.count;
      wd->direct_sorted = xmalloc_array(MAX(1u, wd->direct_nsorted),
                                        sizeof(fst_data_t *));
      memcpy(wd->direct_sorted, wd->dumped.items,
             wd->direct_nsorted * sizeof(fst_data_t *));
      qsort(wd->direct_sorted, wd->direct_nsorted, sizeof(fst_data_t *),
            direct_cmp);
   }

   unsigned lo = 0, hi = wd->direct_nsorted;
   while (lo < hi) {
      const unsigned mid = (lo + hi) / 2;
      if (wd->direct_sorted[mid]->signal < sig)
         lo = mid + 1;
      else
         hi = mid;
   }

   // Every variable which shows the signal must show exactly this net
   unsigned n = 0;
   for (unsigned i = lo; i < wd->direct_nsorted
           && wd->direct_sorted[i]->signal == sig; i++) {
      const fst_data_t *d = wd->direct_sorted[i];
      if (d->offset != off || d->size != width || d->count != 1)
         return NULL;
      else if (d->type->fn != fst_fmt_verilog
               && d->type->fn != fst_fmt_verilog_packed4
               && d->type->fn != fst_fmt_verilog_packed2)
         return NULL;
      n++;
   }

   // No variable at all means the dump shows the net through another
   // signal, nothing reads this one and the net is not written anywhere
   if (!direct_nexus_free(sig))
      return NULL;

   const uint32_t nwords = (width + 63) / 64;
   wave_direct_t *d = xcalloc(sizeof(wave_direct_t) + n * sizeof(d->var[0]));
   d->dumper = wd;
   d->a      = a;
   d->b      = b;
   d->width  = width;
   d->nwords = nwords;
   d->wm     = (width % 64) == 0 ? UINT64_MAX : (UINT64_C(1) << (width % 64)) - 1;
   d->n      = n;
   d->last   = xcalloc_array(2 * nwords, sizeof(uint64_t));
   for (uint32_t w = 0; w < nwords; w++) {
      d->last[w] = init_a[w];
      d->last[nwords + w] = init_b != NULL ? init_b[w] : 0;
   }
   for (unsigned i = 0; i < n; i++) {
      const fst_data_t *data = wd->direct_sorted[lo + i];
      d->var[i].handle = data->handle[0];
      d->var[i].two = data->type->fn == fst_fmt_verilog_packed2;
      d->var[i].map = data->type->u.map;
   }

   APUSH(wd->direct_all, d);
   return d;
}

void wave_direct_queue(wave_direct_t *d)
{
   if (d->queued || d->n == 0)
      return;

   wave_dumper_t *wd = d->dumper;
   d->queued = true;
   if (wd->direct_q.count == 0)
      model_defer_postponed(wd->model, direct_flush, wd);
   APUSH(wd->direct_q, d);
}

static void direct_free(wave_dumper_t *wd)
{
   for (unsigned i = 0; i < wd->direct_all.count; i++) {
      free(wd->direct_all.items[i]->last);
      free(wd->direct_all.items[i]);
   }
   ACLEAR(wd->direct_all);
   ACLEAR(wd->direct_q);
   free(wd->direct_sorted);
   wd->direct_sorted = NULL;
}

static fst_tap_t *fst_new_tap(wave_dumper_t *wd, fstHandle handle)
{
   if (wd->tap_free == 0) {
      wd->tap_free = 1024;
      wd->tap_next = xcalloc_array(wd->tap_free, sizeof(fst_tap_t));
      APUSH(wd->tap_blocks, wd->tap_next);
   }

   fst_tap_t *t = wd->tap_next++;
   wd->tap_free--;
   t->dumper = wd;
   t->handle = handle;
   return t;
}

static fst_unit_t *fst_make_unit_map(type_t type, unsigned *nunits_out)
{
   type_t base = type_base_recur(type);

   const int nunits = type_units(base);
   *nunits_out = nunits;

   fst_unit_t *map = xmalloc(nunits * sizeof(fst_unit_t));
   for (int i = 0; i < nunits; i++) {
      tree_t unit = type_unit(base, nunits - 1 - i);
      map[i].mult = assume_int(tree_value(unit));
      map[i].name = strdup(istr(tree_ident(unit)));
   }

   return map;
}

static fst_type_t *fst_type_for(wave_dumper_t *wd, type_t type,
                                const loc_t *loc)
{
   if (is_anonymous_subtype(type)) {
      // Do not cache anonymous subtypes
      return fst_type_for(wd, type_base(type), loc);
   }

   fst_type_t *ft = hash_get(wd->typecache, type);
   if (ft == (void *)-1)
      return NULL;   // Failed for this type earlier
   else if (ft != NULL)
      return ft;

   ft = xcalloc(sizeof(fst_type_t));

   switch (type_kind(type)) {
   case T_SUBTYPE:
      {
         fst_type_t *baseft = fst_type_for(wd, type_base(type), loc);
         if (baseft == NULL)
            goto poison;

         *ft = *baseft;
         ft->owns_literals = ft->owns_units = false;   // The base owns them

         switch (is_well_known(type_ident(type))) {
         case W_STD_NATURAL:  ft->sdt = FST_SDT_VHDL_NATURAL; break;
         case W_STD_POSITIVE: ft->sdt = FST_SDT_VHDL_POSITIVE; break;
         case W_IEEE_LOGIC:   ft->sdt = FST_SDT_VHDL_STD_LOGIC; break;
         default: break;
         }
      }
      break;

   case T_INTEGER:
      {
         switch (is_well_known(type_ident(type))) {
         case W_VERILOG_NET_VALUE:
            ft->sdt     = FST_SDT_NONE;
            ft->vartype = FST_VT_SV_LOGIC;
            ft->fn      = fst_fmt_verilog;
            ft->u.map   = "01zx";
            ft->size    = 1;
            break;

         default:
            {
               int64_t low, high;
               range_bounds(range_of(type, 0), &low, &high);

               ft->vartype = FST_VT_VCD_INTEGER;
               ft->fn      = fst_fmt_int;
               ft->size    = bits_for_range(low, high);
               ft->sdt     = FST_SDT_VHDL_INTEGER;
            }
            break;
         }
      }
      break;

   case T_REAL:
      ft->vartype = FST_VT_VCD_REAL;
      ft->fn      = fst_fmt_real;
      ft->sdt     = FST_SDT_VHDL_REAL;
      break;

   case T_ENUM:
      {
         switch (is_well_known(type_ident(type))) {
         case W_IEEE_ULOGIC:
            ft->sdt     = FST_SDT_VHDL_STD_ULOGIC;
            ft->vartype = FST_VT_SV_LOGIC;
            ft->fn      = fst_fmt_chars;
            ft->u.map   = "UX01ZWLH-";
            ft->size    = 1;
            break;

         case W_STD_BIT:
            ft->sdt     = FST_SDT_VHDL_BIT;
            ft->vartype = FST_VT_SV_LOGIC;
            ft->fn      = fst_fmt_chars;
            ft->u.map   = "01";
            ft->size    = 1;
            break;

         case W_VERILOG_LOGIC:
            ft->sdt     = FST_SDT_NONE;
            ft->vartype = FST_VT_SV_LOGIC;
            ft->fn      = fst_fmt_verilog;
            ft->u.map   = "01zx";
            ft->size    = 1;
            break;

         case W_STD_CHAR: ft->sdt = FST_SDT_VHDL_CHARACTER; break;
         case W_STD_BOOL: ft->sdt = FST_SDT_VHDL_BOOLEAN; break;
         default:         ft->sdt = FST_SDT_NONE; break;
         }
      }

      if (ft->fn == NULL) {
         const int nlits = type_enum_literals(type);
         int maxsize = 0;
         for (int i = 0; i < nlits; i++) {
            ident_t id = tree_ident(type_enum_literal(type, i));
            maxsize = MAX(maxsize, ident_len(id) + 1);
         }

#if USE_FST_ENUMS
         const int nbits = bits_for_range(0, nlits - 1);
         char *lit_mem LOCAL = xmalloc((nbits + 1) * nlits);
         char *name_mem LOCAL = xmalloc_array(maxsize, nlits);
         const char **lits LOCAL = xmalloc_array(nlits, sizeof(char *));
         const char **names LOCAL = xmalloc_array(nlits, sizeof(char *));

         char *namep = name_mem;
         for (int i = 0; i < nlits; i++) {
            ident_t id = tree_ident(type_enum_literal(type, i));
            size_t len = ident_len(id) + 1;
            memcpy(namep, istr(id), len);
            names[i] = namep;
            namep += len;

            char *litp = lit_mem + i * (nbits + 1);
            fst_write_binary(i, nbits, litp);
            lits[i] = litp;
         }

         ft->vartype = FST_VT_SV_ENUM;
         ft->size    = nbits;
         ft->fn      = fst_fmt_int;

         ft->u.enumh = fstWriterCreateEnumTable(wd->fst_ctx, type_pp(type),
                                                nlits, nbits, names, lits);
#else
         ft->vartype = FST_VT_GEN_STRING;
         ft->size    = 0;
         ft->fn      = fst_fmt_enum;

         ft->u.literals.count = nlits;
         ft->u.literals.size  = maxsize;

         ft->u.literals.strings = xmalloc(maxsize * nlits);
         ft->owns_literals = true;
         for (int i = 0; i < nlits; i++) {
            char *p = ft->u.literals.strings + i*maxsize;
            strncpy(p, istr(tree_ident(type_enum_literal(type, i))), maxsize);
            for (; *p; p++)
               *p = tolower_iso88591(*p);
         }
#endif
      }
      break;

   case T_PHYSICAL:
      ft->sdt     = FST_SDT_NONE;
      ft->vartype = FST_VT_GEN_STRING;
      ft->size    = 0;
      ft->u.units = fst_make_unit_map(type, &ft->nunits);
      ft->owns_units = true;
      ft->fn      = fst_fmt_physical;
      break;

   case T_ARRAY:
      {
         if (dimension_of(type) > 1) {
            warn_at(loc, "cannot represent multidimensional arrays "
                    "in FST format");
            goto poison;
         }

         type_t elem = type_elem(type);
         fst_type_t *elemft = fst_type_for(wd, elem, loc);
         if (elemft == NULL) {
            warn_at(loc, "cannot represent arrays of array of type %s "
                    "in FST format", type_pp(elem));
            goto poison;
         }

         *ft = *elemft;
         ft->owns_literals = ft->owns_units = false;

         switch (is_well_known(type_ident(type))) {
         case W_IEEE_ULOGIC_VECTOR:
            ft->sdt = FST_SDT_VHDL_STD_ULOGIC_VECTOR;
            break;
         case W_IEEE_LOGIC_VECTOR:
            ft->sdt = FST_SDT_VHDL_STD_LOGIC_VECTOR;
            break;
         case W_IEEE_SIGNED:
            ft->sdt = FST_SDT_VHDL_SIGNED;
            break;
         case W_IEEE_UNSIGNED:
            ft->sdt = FST_SDT_VHDL_UNSIGNED;
            break;
         case W_STD_STRING:
            ft->sdt     = FST_SDT_VHDL_STRING;
            ft->vartype = FST_VT_GEN_STRING;
            ft->fn      = fst_fmt_chars;
            ft->u.map   = NULL;
            ft->size    = 1;
            break;
         default:
            break;
         }
      }
      break;

   default:
      warn_at(loc, "cannot represent type %s in FST format", type_pp(type));
      goto poison;
   }

   hash_put(wd->typecache, type, ft);
   return ft;

 poison:
   hash_put(wd->typecache, type, (void *)-1);
   free(ft);
   return NULL;
}

static void *fst_get_ptr(wave_dumper_t *wd, rt_scope_t *scope, tree_t where)
{
   if (scope->kind == SCOPE_RECORD) {
      type_t rtype = type_elem_recur(tree_type(scope->where));
      assert(type_is_record(rtype));
      assert(type_field(rtype, tree_pos(where)) == where);

      const jit_layout_t *l = signal_layout_of(rtype);
      assert(l->nparts == type_fields(rtype));

      const ptrdiff_t offset = l->parts[tree_pos(where)].offset;

      return fst_get_ptr(wd, scope->parent, scope->where) + offset;
   }
   else if (scope->kind == SCOPE_ARRAY) {
      // Record nested inside array
      ffi_uarray_t *u = fst_get_ptr(wd, scope->parent, scope->where);
      return u->ptr;
   }
   else {
      assert(scope->kind == SCOPE_INSTANCE);
      jit_handle_t handle = jit_lazy_compile(wd->jit, scope->name);
      void *p = *mptr_get(scope->privdata);
      return jit_get_frame_var(wd->jit, handle, p, tree_ident(where));
   }
}

static void fst_get_array_range(wave_dumper_t *wd, type_t type,
                                rt_scope_t *scope, tree_t where, int dim,
                                int64_t *left, int64_t *right,
                                range_kind_t *dir, int64_t *length)
{
   if (!type_is_unconstrained(type)) {
      tree_t r = range_of(type, 0);
      if (folded_length(r, length)) {
         *dir = tree_subkind(r);
         *left = assume_int(tree_left(r));
         *right = assume_int(tree_right(r));
         return;
      }
   }

   const jit_layout_t *l = signal_layout_of(type);
   assert(l->parts[l->nparts - 1].class == LC_BOUNDS);

   void *base = fst_get_ptr(wd, scope, where);
   ffi_dim_t *dims = base + l->parts[l->nparts - 1].offset;

   *left   = dims[dim].left;
   *right  = ffi_array_right(dims[dim].left, dims[dim].length);
   *dir    = ffi_array_dir(dims[dim].length);
   *length = ffi_array_length(dims[dim].length);

   assert(*length >= 0 && *length < UINT32_MAX);
}

static unsigned fst_scalar_bits(const fst_type_t *ft)
{
   // The bits of one scalar element counted against the limits of
   // --dump-arrays-bits

   if (ft->size > 0)
      return ft->size;
#if !USE_FST_ENUMS
   else if (ft->fn == fst_fmt_enum)
      return MAX(1, bits_for_range(0, ft->u.literals.count - 1));
#endif
   else
      return 64;
}

static uint64_t fst_scope_scalars(rt_scope_t *scope)
{
   // The scalar elements of the signals of an array of records

   uint64_t count = 0;
   for (int i = 0; i < scope->signals.count; i++)
      count += signal_width(scope->signals.items[i]);
   for (int i = 0; i < scope->children.count; i++)
      count += fst_scope_scalars(scope->children.items[i]);
   return count;
}

static fstHandle fst_create_handle(wave_dumper_t *wd, fst_data_t *data,
                                   const char *name, enum fstVarDir dir,
                                   type_t type, fstHandle alias)
{
   if (data->type->vartype == FST_VT_SV_ENUM)
      fstWriterEmitEnumTableRef(wd->fst_ctx, data->type->u.enumh);

   return fstWriterCreateVar2(
      wd->fst_ctx,
      data->type->vartype,
      dir,
      data->size,
      name,
      alias,
      type_pp(type),
      FST_SVT_VHDL_SIGNAL,
      data->type->sdt);
}

static void fst_create_memory(wave_dumper_t *wd, fst_data_t *data, int *pos,
                              const fst_dim_t *dims, int ndims, int curdim,
                              enum fstVarDir vd, type_t type, text_buf_t *tb)
{
   if (curdim == ndims - 1) {
      tb_printf(tb, "[%"PRIi64":%"PRIi64"]",
                dims[curdim].msb, dims[curdim].lsb);

      data->handle[(*pos)++] = fst_create_handle(wd, data, tb_get(tb),
                                                 vd, type, 0);
   }
   else {
      const size_t pfxlen = tb_len(tb);
      type_t elem = type_elem(type);

      for (int i = 0; i < dims[curdim].length; i++) {
         tb_trim(tb, pfxlen);
         tb_printf(tb, "[%"PRIi64"]",
                   dims[curdim].msb + (dims[curdim].dir == RANGE_TO ? i : -i));
         fst_create_memory(wd, data, pos, dims, ndims, curdim + 1,
                           vd, elem, tb);
      }
   }
}

static void fst_create_array_var(wave_dumper_t *wd, tree_t d, rt_signal_t *s,
                                 type_t type, text_buf_t *tb)
{
   enum fstVarDir vd = FST_VD_IMPLICIT;
   if (tree_kind(d) == T_PORT_DECL) {
      switch (tree_subkind(d)) {
      case PORT_IN:     vd = FST_VD_INPUT; break;
      case PORT_OUT:    vd = FST_VD_OUTPUT; break;
      case PORT_INOUT:  vd = FST_VD_INOUT; break;
      case PORT_BUFFER: vd = FST_VD_BUFFER; break;
      }
   }

   int64_t left, right, length;
   range_kind_t dir;
   fst_get_array_range(wd, type, s->parent, s->where, 0, &left, &right,
                       &dir, &length);

   tb_rewind(tb);
   tb_istr(tb, tree_ident(d));
   tb_printf(tb, "[%"PRIi64":%"PRIi64"]", left, right);
   tb_downcase(tb);

   fst_data_t *data;

   type_t elem = type_elem(type);

   fst_type_t *ft = fst_type_for(wd, type, tree_loc(d));
   if (ft == NULL)
      return;

   if ((type_is_enum(elem) && ft->fn == fst_fmt_chars)
       || ft->fn == fst_fmt_verilog) {
      // Character-mapped enums like std_logic
      data = xcalloc(sizeof(fst_data_t) + sizeof(fstHandle));
      data->type  = ft;
      data->size  = length * ft->size;
      data->count = 1;

      data->handle[0] = fst_create_handle(wd, data, tb_get(tb), vd, type, 0);

      if (wd->gtkw != NULL)
         fprintf(wd->gtkw->file, "%s.%s\n", tb_get(wd->gtkw->hier), tb_get(tb));
   }
   else if (signal_width(s) == 0)
      return;   // A null array, or an array of null arrays, has no elements
   else if (!should_dump_array(wd, s->parent, d, length,
                               (uint64_t)signal_width(s) * fst_scalar_bits(ft)))
      return;   // Dumping memories and nested arrays can be slow
   else if (type_is_record(elem))
      return;   // Not yet supported
   else if (type_is_array(elem)) {
      SCOPED_A(fst_dim_t) dims = AINIT;

      fst_dim_t dim0 = { length, left, right, dir };
      APUSH(dims, dim0);

      int64_t e_length = 1;
      for (type_t e = elem; type_is_array(e); e = type_elem(e)) {
         if (dims.count > 1)
            length *= dims.items[dims.count - 1].length;

         fst_dim_t dim;
         assert(dimension_of(e) == 1);
         fst_get_array_range(wd, e, s->parent, s->where, dims.count,
                             &dim.msb, &dim.lsb, &dim.dir, &dim.length);

         APUSH(dims, dim);
         e_length = dim.length;
      }

      data = xcalloc_flex(sizeof(fst_data_t), length, sizeof(fstHandle));
      data->count = length;
      data->size  = e_length * ft->size;
      data->type  = ft;

      tb_rewind(tb);
      tb_istr(tb, tree_ident(d));
      tb_downcase(tb);

      int pos = 0;
      fst_create_memory(wd, data, &pos, dims.items, dims.count, 0,
                        vd, type, tb);
      assert(pos == length);

      fstWriterSetAttrEnd(wd->fst_ctx);
   }
   else {
      data = xcalloc_flex(sizeof(fst_data_t), length, sizeof(fstHandle));
      data->count = length;
      data->size  = ft->size;
      data->type  = ft;

      tb_rewind(tb);
      tb_istr(tb, tree_ident(d));
      tb_downcase(tb);

      const size_t pfxlen = tb_len(tb);

      for (int i = 0; i < length; i++) {
         tb_trim(tb, pfxlen);
         tb_printf(tb, "[%"PRIi64"]", dir == RANGE_TO ? left + i : left - i);

         data->handle[i] = fst_create_handle(wd, data, tb_get(tb), vd, elem, 0);
      }

      fstWriterSetAttrEnd(wd->fst_ctx);
   }

   assert(find_watch(&(s->nexus), fst_event_cb) == NULL);

   data->decl   = d;
   data->signal = s;
   data->dumper = wd;
   data->watch  = watch_new(wd->model, fst_event_cb, data, WATCH_POSTPONED, 1);

   if (data->count > 1)
      watch_track_range(data->watch);

   const int width = signal_width(data->signal);
   model_set_event_cb(wd->model, data->signal, 0, width, data->watch);

   APUSH(wd->dumped, data);
}

static void fst_create_scalar_var(wave_dumper_t *wd, tree_t d, rt_signal_t *s,
                                  type_t type, text_buf_t *tb)
{
   fst_type_t *ft = fst_type_for(wd, type, tree_loc(d));
   if (ft == NULL)
      return;

   fst_data_t *data = xcalloc(sizeof(fst_data_t) + sizeof(fstHandle));
   if (s->shared.flags & SIG_F_PACKED) {
      fst_type_t *pft = xcalloc(sizeof(fst_type_t));
      *pft = *ft;
      pft->owns_literals = pft->owns_units = false;
      pft->fn = (s->shared.flags & SIG_F_PACKED4)
         ? fst_fmt_verilog_packed4 : fst_fmt_verilog_packed2;
      data->type = pft;
      data->own_type = true;
   }
   else
      data->type = ft;
   data->count  = 1;
   data->size   = ft->size;
   data->dumper = wd;

   enum fstVarDir dir = FST_VD_IMPLICIT;

   if (tree_kind(d) == T_PORT_DECL) {
      switch (tree_subkind(d)) {
      case PORT_IN:     dir = FST_VD_INPUT; break;
      case PORT_OUT:    dir = FST_VD_OUTPUT; break;
      case PORT_INOUT:  dir = FST_VD_INOUT; break;
      case PORT_BUFFER: dir = FST_VD_BUFFER; break;
      }
   }

   tb_rewind(tb);
   tb_istr(tb, tree_ident(d));
   tb_downcase(tb);

   data->handle[0] = fst_create_handle(wd, data, tb_get(tb), dir, type, 0);

   assert(find_watch(&(s->nexus), fst_event_cb) == NULL);

   data->decl   = d;
   data->signal = s;
   data->watch  = watch_new(wd->model, fst_event_cb, data, WATCH_POSTPONED, 1);

   const int width = signal_width(data->signal);
   model_set_event_cb(wd->model, data->signal, 0, width, data->watch);

   APUSH(wd->dumped, data);

   if (wd->gtkw != NULL)
      fprintf(wd->gtkw->file, "%s.%s\n", tb_get(wd->gtkw->hier), tb_get(tb));
}

static void gtkw_print_scope_comment(gtkw_writer_t *gtkw, rt_scope_t *scope,
                                     rt_scope_kind_t kind, text_buf_t *tb,
                                     bool leaf)
{
   if (scope_is_wrapper(scope)) {
      // Implicit scope with no counterpart in the source
      gtkw_print_scope_comment(gtkw, scope->parent, kind, tb, leaf);
      return;
   }

   if (scope->parent != NULL && scope->parent->kind == kind) {
      gtkw_print_scope_comment(gtkw, scope->parent, kind, tb, false);
      fputc(kind == SCOPE_INSTANCE ? '/' : '.', gtkw->file);
   }
   else
      fputc('-', gtkw->file);

   if (scope->kind == SCOPE_INSTANCE && scope->parent->kind == SCOPE_ROOT) {
      // Do not emit the root scope label
   }
   else if (scope->kind == kind) {
      tb_rewind(tb);
      tb_istr(tb, tree_ident(scope->where));
      tb_downcase(tb);
      fputs(tb_get(tb), gtkw->file);
   }

   if (leaf)
      fprintf(gtkw->file, "%c\n", is_signal_scope(scope) ? ':' : '/');

   gtkw->end_of_record = false;
}

static void gtkw_start_of_signal(gtkw_writer_t *gtkw)
{
   if (gtkw == NULL)
      return;

   if (gtkw->end_of_record) {
      fputs("-\n", gtkw->file);  // Blank line after record
      gtkw->end_of_record = false;
   }

   fprintf(gtkw->file, "[color] %d\n", gtkw->colour);
}

static void gtkw_end_of_signal(gtkw_writer_t *gtkw, const char *name)
{
   if (gtkw == NULL)
      return;

   fprintf(gtkw->file, "%s.%s\n", tb_get(gtkw->hier), name);
}

static void fst_create_record_var(wave_dumper_t *wd, tree_t d,
                                  rt_scope_t *scope, type_t type,
                                  const char *suffix, text_buf_t *tb)
{
   tb_rewind(tb);
   tb_istr(tb, tree_ident(d));
   tb_cat(tb, suffix);
   tb_downcase(tb);

   fstWriterSetScope(wd->fst_ctx, FST_ST_VHDL_RECORD, tb_get(tb), NULL);

   size_t hlen = 0;
   if (wd->gtkw != NULL) {
      hlen = tb_len(wd->gtkw->hier);
      tb_printf(wd->gtkw->hier, ".%s", tb_get(tb));
      gtkw_print_scope_comment(wd->gtkw, scope, scope->kind, tb, true);
   }

   const int nfields = type_fields(type);
   for (int i = 0; i < nfields; i++) {
      tree_t f = type_field(type, i);
      tree_t cons = type_constraint_for_field(type, f);
      fst_process_signal(wd, scope, f, tree_type(cons ?: f), tb);
   }

   fstWriterSetUpscope(wd->fst_ctx);

   if (wd->gtkw != NULL) {
      tb_trim(wd->gtkw->hier, hlen);
      wd->gtkw->end_of_record = true;
   }
}

static void fst_create_record_array_var(wave_dumper_t *wd, tree_t d,
                                        rt_scope_t *scope, type_t type,
                                        int dim, int start, int count,
                                        const char *prefix, text_buf_t *tb)
{
   if (dimension_of(type) > 1)
      return;   // Not supported

   int64_t left, right, length;
   range_kind_t dir;
   fst_get_array_range(wd, type, scope->parent, d, dim, &left, &right,
                       &dir, &length);

   if (length == 0)
      return;

   type_t elem = type_elem(type);
   const bool nested = type_is_array(elem);

   assert(count % length == 0);
   const int stride = count / length;

   for (int i = start, index = 0; i < start + count; i += stride, index++) {
      rt_scope_t *sub = AGET(scope->children, i);

      char suffix[64];
      checked_sprintf(suffix, sizeof(suffix), "%s[%"PRIi64"]", prefix,
                      dir == RANGE_TO ? left + index : left - index);

      if (nested)
         fst_create_record_array_var(wd, d, scope, elem, dim + 1, i,
                                     stride, suffix, tb);
      else
         fst_create_record_var(wd, d, sub, elem, suffix, tb);
   }
}

static void fst_alias_var(wave_dumper_t *wd, tree_t d, rt_scope_t *scope,
                          rt_signal_t *s, text_buf_t *tb)
{
   rt_watch_t *w = find_watch(&(s->nexus), fst_event_cb);
   if (w == NULL)
      return;   // Did not dump the primary signal

   fst_data_t *data = w->user_data;
   if (data->count != 1)
      return;   // Cannot handle for now

   type_t type = tree_type(d);

   tb_rewind(tb);
   tb_istr(tb, tree_ident(d));
   if (type_is_array(type)) {
      int64_t left, right, length;
      range_kind_t dir;
      fst_get_array_range(wd, type, scope, d, 0,
                          &left, &right, &dir, &length);

      tb_printf(tb, "[%"PRIi64":%"PRIi64"]", left, right);
   }
   tb_downcase(tb);

   fst_create_handle(wd, data, tb_get(tb), FST_VD_INPUT, type, data->handle[0]);

   gtkw_end_of_signal(wd->gtkw, tb_get(tb));
}

static void fst_process_signal(wave_dumper_t *wd, rt_scope_t *scope, tree_t d,
                               type_t type, text_buf_t *tb)
{
   if (type_is_homogeneous(type)) {
      gtkw_start_of_signal(wd->gtkw);

      rt_signal_t *s = find_signal(scope, d, NULL);
      if (s == NULL)
         return;
      else if (s->where != d)
         fst_alias_var(wd, d, scope, s, tb);  // Collapsed with another signal
      else if (type_is_array(type))
         fst_create_array_var(wd, d, s, type, tb);
      else
         fst_create_scalar_var(wd, d, s, type, tb);
   }
   else if (type_is_record(type)) {
      rt_scope_t *sub = child_scope(scope, d);
      if (sub != NULL)   // NULL means signal was optimised out
         fst_create_record_var(wd, d, sub, type, "", tb);
   }
   else {
      rt_scope_t *sub = child_scope(scope, d);
      if (sub != NULL && should_dump_array(wd, scope, d, sub->children.count,
                                           fst_scope_scalars(sub)))
         fst_create_record_array_var(wd, d, sub, type, 0, 0,
                                     sub->children.count, "", tb);
   }
}

static fst_type_t *fst_get_data_type(wave_dumper_t *wd, data_type_t dt)
{
   if (wd->datatypes[dt] == (void *)-1)
      return NULL;
   else if (wd->datatypes[dt] != NULL)
      return wd->datatypes[dt];

   fst_type_t *ft = xcalloc(sizeof(fst_type_t));

   switch (dt) {
   case DT_LOGIC:
   case DT_IMPLICIT:
      ft->sdt     = FST_SDT_NONE;
      ft->vartype = FST_VT_SV_LOGIC;
      ft->fn      = fst_fmt_verilog;
      ft->u.map   = "01zx";
      ft->size    = 1;
      break;
   case DT_BIT:
   case DT_INT:
   case DT_SHORTINT:
   case DT_LONGINT:
   case DT_BYTE:
      ft->sdt     = FST_SDT_NONE;
      ft->vartype = FST_VT_SV_BIT;
      ft->fn      = fst_fmt_verilog;
      ft->u.map   = "01zx";
      ft->size    = 1;
      break;
   case DT_TIME:
      ft->sdt     = FST_SDT_NONE;
      ft->vartype = FST_VT_SV_LOGIC;
      ft->fn      = fst_fmt_verilog;
      ft->u.map   = "01zx";
      ft->size    = 1;
      break;
   case DT_INTEGER:
      ft->sdt     = FST_SDT_NONE;
      ft->vartype = FST_VT_VCD_INTEGER;
      ft->fn      = fst_fmt_verilog;
      ft->u.map   = "01zx";
      ft->size    = 1;
      break;
   default:
      goto poison;
   }

   return (wd->datatypes[dt] = ft);

 poison:
   wd->datatypes[dt] = (void *)-1;
   free(ft);
   return NULL;
}

static bool fst_genvar_value(rt_scope_t *scope, vlog_node_t gv, int64_t *value)
{
   // The genvar of a generate block shared by the iterations of a loop is a
   // variable of the block and its value is a generic of the iteration

   for (rt_scope_t *it = scope; it != NULL; it = it->parent) {
      tree_t b = it->where;
      if (b == NULL || tree_kind(b) != T_BLOCK || tree_decls(b) == 0
          || tree_genmaps(b) != 1)
         continue;

      tree_t h = tree_decl(b, 0);
      if (tree_kind(h) != T_HIER || !tree_has_ref(h)
          || tree_kind(tree_ref(h)) != T_VERILOG)
         continue;

      vlog_node_t body = tree_vlog(tree_ref(h));
      if (vlog_kind(body) != V_INST_BODY
          || !(vlog_flags(body) & VLOG_F_GEN_SHARED))
         continue;

      const int ndecls = vlog_decls(body);
      if (vlog_decl(body, ndecls - 1) != gv)
         continue;

      tree_t g = tree_value(tree_genmap(b, 0));
      if (tree_kind(g) != T_LITERAL)
         return false;

      *value = tree_ival(g);
      return true;
   }

   return false;
}

static bool fst_const_expr(rt_scope_t *scope, vlog_node_t v, int64_t *value)
{
   // Fold an index expression of a select in an instance port map: the
   // genvars and parameters are constants once elaborated

   switch (vlog_kind(v)) {
   case V_BINARY:
      {
         int64_t l, r;
         if (!fst_const_expr(scope, vlog_left(v), &l)
             || !fst_const_expr(scope, vlog_right(v), &r))
            return false;

         switch (vlog_subkind(v)) {
         case V_BINARY_PLUS:  *value = l + r; return true;
         case V_BINARY_MINUS: *value = l - r; return true;
         case V_BINARY_TIMES: *value = l * r; return true;
         case V_BINARY_DIVIDE:
            return r != 0 && ((*value = l / r), true);
         case V_BINARY_MOD:
            return r != 0 && ((*value = l % r), true);
         case V_BINARY_SHIFT_LL:
         case V_BINARY_SHIFT_LA:
            return r >= 0 && r < 62 && ((*value = l * (INT64_C(1) << r)), true);
         case V_BINARY_SHIFT_RL:
         case V_BINARY_SHIFT_RA:
            return r >= 0 && r < 63 && ((*value = l >> r), true);
         default:
            return false;
         }
      }
   case V_UNARY:
      if (vlog_subkind(v) == V_UNARY_NEG
          && fst_const_expr(scope, vlog_value(v), value)) {
         *value = -*value;
         return true;
      }
      return false;
   case V_REF:
      if (vlog_has_ref(v)) {
         vlog_node_t d = vlog_ref(v);
         switch (vlog_kind(d)) {
         case V_GENVAR_DECL:
            return fst_genvar_value(scope, d, value);
         case V_PARAM_DECL:
         case V_LOCALPARAM:
            if (vlog_has_value(d))
               return fst_const_expr(scope, vlog_value(d), value);
            return false;
         default:
            break;
         }
      }
      return vlog_get_const(v, value);
   default:
      return vlog_get_const(v, value);
   }
}

static void fst_vlog_data_put(wave_dumper_t *wd, tree_t block,
                              vlog_node_t decl, fst_data_t *data)
{
   // The same declaration is shared by all instances of a module so the
   // data is recorded per instance

   if (wd->vlog_data == NULL)
      wd->vlog_data = hash_new(64);

   hash_t *h = hash_get(wd->vlog_data, block);
   if (h == NULL)
      hash_put(wd->vlog_data, block, (h = hash_new(32)));

   hash_put(h, decl, data);
}

static fst_data_t *fst_vlog_data_get(wave_dumper_t *wd, tree_t block,
                                     vlog_node_t decl)
{
   hash_t *h = wd->vlog_data != NULL ? hash_get(wd->vlog_data, block) : NULL;
   return h != NULL ? hash_get(h, decl) : NULL;
}

static fst_data_t *fst_vlog_data_enclosing(wave_dumper_t *wd, vlog_node_t decl)
{
   // The data of a net declared in an instance enclosing the current one

   for (int i = (int)wd->nblocks - 2; i >= 0; i--) {
      fst_data_t *d = fst_vlog_data_get(wd, wd->blocks[i], decl);
      if (d != NULL)
         return d;
   }

   return NULL;
}

static rt_signal_t *fst_find_decl_signal(wave_dumper_t *wd, rt_scope_t *scope,
                                         vlog_node_t decl)
{
   // The signal of a net declared in the scope or one enclosing it

   for (rt_scope_t *it = scope; it != NULL; it = it->parent) {
      tree_t b = it->where;
      if (b == NULL || tree_kind(b) != T_BLOCK)
         continue;

      const int ndecls = tree_decls(b);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(b, i);
         if (tree_kind(d) == T_VERILOG && tree_vlog(d) == decl) {
            rt_signal_t *s = find_signal(it, d, NULL);
            if (s != NULL)
               return s;
            rt_signal_t *csig = NULL;
            int32_t coff = 0;
            if (rt_svcore_lookup_block_sig(wd->model, b, vlog_ident(decl),
                                           &csig, &coff) && coff == 0)
               return csig;
            return NULL;
         }
      }
   }

   return NULL;
}

static bool fst_select_bits(rt_scope_t *scope, vlog_node_t sel, int pi,
                            int64_t dleft, int64_t dright, unsigned width,
                            int64_t *first, int64_t *count)
{
   // The bit select or part select of a packed vector declared with the
   // range dleft:dright as the offset of its first bit from the left and
   // the number of bits.  The index of a bit select is parameter pi.

   int64_t lo, hi, sleft, sright;
   if (vlog_kind(sel) == V_BIT_SELECT) {
      if (vlog_params(sel) != pi + 1
          || !fst_const_expr(scope, vlog_param(sel, pi), &sleft))
         return false;
      lo = hi = sleft;
   }
   else if (vlog_subkind(sel) == V_RANGE_CONST) {
      if (!fst_const_expr(scope, vlog_left(sel), &sleft)
          || !fst_const_expr(scope, vlog_right(sel), &sright))
         return false;
      lo = MIN(sleft, sright);
      hi = MAX(sleft, sright);
   }
   else {
      // base +: width and base -: width
      int64_t base, w;
      if (!fst_const_expr(scope, vlog_left(sel), &base)
          || !fst_const_expr(scope, vlog_right(sel), &w) || w <= 0)
         return false;
      if (vlog_subkind(sel) == V_RANGE_POS) {
         lo = base;
         hi = base + w - 1;
      }
      else {
         lo = base - w + 1;
         hi = base;
      }
   }

   const bool down = dleft >= dright;
   *first = down ? dleft - hi : lo - dleft;
   *count = hi - lo + 1;
   return *first >= 0 && *first + *count <= width;
}

static fst_data_t *fst_port_source(wave_dumper_t *wd, rt_scope_t *scope,
                                   tree_t block, vlog_node_t v,
                                   unsigned *offset, unsigned *width,
                                   rt_signal_t **signal)
{
   // The data of the net connected to a port of an instance in the parent
   // where it is a whole net or a constant select of one.  The element of
   // an unpacked array of nets has no data of its own so the signal and
   // the bits of it are returned instead.

   *offset = 0;
   *width = 0;
   *signal = NULL;

   if (wd->vlog_data == NULL)
      return NULL;

   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(block, i);
      if (tree_kind(d) != T_VERILOG)
         continue;

      vlog_node_t m = tree_vlog(d);
      if (vlog_kind(m) != V_PORT_MAP || vlog_ident(m) != vlog_ident(v))
         continue;

      vlog_node_t value = vlog_value(m), sel = NULL, inner = NULL;
      if (vlog_kind(value) == V_BIT_SELECT || vlog_kind(value) == V_PART_SELECT) {
         sel = value;
         value = vlog_value(sel);
      }

      if (sel != NULL && vlog_kind(value) == V_BIT_SELECT) {
         // Bits of an element of an unpacked array: a[i][j]
         inner = sel;
         sel = value;
         value = vlog_value(sel);
      }

      unsigned member_off = 0;
      vlog_node_t member_type = NULL;
      while (vlog_kind(value) == V_MEMBER_REF && vlog_has_ref(value)) {
         vlog_node_t base = vlog_value(value);
         vlog_node_t btype = vlog_get_type(base);
         if (btype == NULL
             || (vlog_kind(btype) != V_STRUCT_DECL
                 && vlog_kind(btype) != V_UNION_DECL)
             || !(vlog_flags(btype) & VLOG_F_PACKED))
            return NULL;

         vlog_node_t mdecl = vlog_ref(value);
         if (member_type == NULL)
            member_type = vlog_type(mdecl);
         member_off += vlog_packed_offset(btype, mdecl);
         value = base;
      }

      if (vlog_kind(value) != V_REF || !vlog_has_ref(value))
         return NULL;

      vlog_node_t decl = vlog_ref(value);
      if (vlog_kind(decl) == V_PORT_DECL && vlog_has_ref(decl))
         decl = vlog_ref(decl);

      if (member_type != NULL && vlog_ranges(decl) > 0)
         return NULL;

      fst_data_t *pd = fst_vlog_data_enclosing(wd, decl);
      if (sel != NULL && vlog_ranges(decl) > 0) {
         // Element of an unpacked array a[i]...[k] with one index for each
         // dimension, with a further bit select a[i]...[k][j] or part
         // select a[i]...[k][j:l] of it
         const int ndims = vlog_ranges(decl);
         if (vlog_kind(sel) != V_BIT_SELECT || vlog_kind(decl) == V_PORT_DECL
             || (vlog_params(sel) != ndims && vlog_params(sel) != ndims + 1))
            return NULL;

         const unsigned esize = vlog_size(vlog_type(decl));
         if (esize == 0)
            return NULL;

         int64_t pos = 0, count = 1;
         for (int d = 0; d < ndims; d++) {
            int64_t dleft, dright, index;
            if (!vlog_bounds(vlog_range(decl, d), &dleft, &dright)
                || !fst_const_expr(scope, vlog_param(sel, d), &index))
               return NULL;

            // The first element is the leftmost, the last dimension varies
            // fastest
            const int64_t dpos = dleft >= dright ? dleft - index
               : index - dleft;
            const int64_t dcount = llabs(dleft - dright) + 1;
            if (dpos < 0 || dpos >= dcount)
               return NULL;

            pos = pos * dcount + dpos;
            count *= dcount;
         }

         rt_signal_t *as = scope != NULL
            ? fst_find_decl_signal(wd, scope->parent, decl) : NULL;
         if (as == NULL || signal_width(as) != count * esize)
            return NULL;

         unsigned off = (unsigned)(pos * esize);
         unsigned wid = esize;

         vlog_node_t esel = inner;
         int epi = 0;
         if (vlog_params(sel) == ndims + 1) {
            if (inner != NULL)
               return NULL;
            esel = sel;
            epi = ndims;
         }

         if (esel != NULL) {
            vlog_node_t etype = vlog_type(decl);
            while (vlog_kind(etype) == V_TYPE_DECL
                   || vlog_kind(etype) == V_ENUM_DECL)
               etype = vlog_type(etype);

            int64_t eleft, eright, first, ecount;
            if (vlog_kind(etype) != V_DATA_TYPE || vlog_has_type(etype)
                || vlog_ranges(etype) != 1
                || !vlog_bounds(vlog_range(etype, 0), &eleft, &eright)
                || !fst_select_bits(scope, esel, epi, eleft, eright, esize,
                                    &first, &ecount))
               return NULL;

            off += (unsigned)first;
            wid = (unsigned)ecount;
         }

         *signal = as;
         *offset = off;
         *width = wid;
         return NULL;
      }

      if (pd == NULL)
         return NULL;

      vlog_node_t type = member_type != NULL ? member_type : vlog_type(decl);
      unsigned base_size = pd->size;
      if (member_type != NULL) {
         const unsigned total = vlog_size(vlog_type(decl));
         base_size = vlog_size(member_type);
         if (total != pd->size || base_size == 0
             || (uint64_t)member_off + base_size > pd->size)
            return NULL;
      }

      if (sel == NULL) {
         if (inner != NULL)
            return NULL;
         if (member_type != NULL) {
            *offset = member_off;
            *width = base_size;
         }
         return pd;
      }

      // The bits are numbered from the left of the declared range
      while (vlog_kind(type) == V_TYPE_DECL || vlog_kind(type) == V_ENUM_DECL)
         type = vlog_type(type);

      int64_t dleft, dright;
      const vlog_kind_t tkind = vlog_kind(type);
      if (tkind == V_DATA_TYPE && !vlog_has_type(type)
          && vlog_ranges(type) > 0) {
         if (!vlog_bounds(vlog_range(type, 0), &dleft, &dright))
            return NULL;
      }
      else if ((tkind == V_STRUCT_DECL || tkind == V_UNION_DECL)
               && (vlog_flags(type) & VLOG_F_PACKED) && vlog_size(type) > 1) {
         // Packed structure and union: the bits are numbered from zero
         dleft = vlog_size(type) - 1;
         dright = 0;
      }
      else
         return NULL;

      if (tkind == V_DATA_TYPE && vlog_ranges(type) > 1) {
         // One or more leading indices of a multi-dimensional packed array
         // select a slice, which a further index or part select may select
         // bits or sub-slices of
         const int nranges = vlog_ranges(type);
         const int nparams = vlog_kind(sel) == V_BIT_SELECT
            ? vlog_params(sel) : 0;
         if (nparams < 1 || nparams > nranges)
            return NULL;

         uint64_t off = member_off;
         unsigned cur = vlog_size(type);
         if (cur == 0 || cur != base_size)
            return NULL;

         const int nfull = inner != NULL ? nparams
            : (nparams == nranges ? nparams - 1 : nparams);
         for (int d = 0; d < nfull; d++) {
            int64_t bl, br, idx;
            if (!vlog_bounds(vlog_range(type, d), &bl, &br)
                || !fst_const_expr(scope, vlog_param(sel, d), &idx))
               return NULL;

            const int64_t dn = llabs(bl - br) + 1;
            const int64_t dpos = bl >= br ? bl - idx : idx - bl;
            if (dpos < 0 || dpos >= dn || cur % dn != 0)
               return NULL;

            cur /= (unsigned)dn;
            off += (uint64_t)dpos * cur;
         }

         unsigned wid = cur;
         vlog_node_t esel = inner != NULL ? inner
            : (nfull < nparams ? sel : NULL);
         if (esel != NULL) {
            if (nfull >= nranges)
               return NULL;

            int64_t eleft, eright, first, ecount;
            if (!vlog_bounds(vlog_range(type, nfull), &eleft, &eright))
               return NULL;

            const int64_t dn = llabs(eleft - eright) + 1;
            if (cur % dn != 0)
               return NULL;

            const unsigned stride = cur / (unsigned)dn;
            if (!fst_select_bits(scope, esel, inner != NULL ? 0 : nfull,
                                 eleft, eright, (unsigned)dn, &first, &ecount))
               return NULL;

            off += (uint64_t)first * stride;
            wid = (unsigned)ecount * stride;
         }

         *offset = (unsigned)off;
         *width = wid;
         return pd;
      }

      if (inner != NULL)
         return NULL;   // A select of a bit of a vector

      int64_t first, count;
      if (!fst_select_bits(scope, sel, 0, dleft, dright, base_size, &first,
                           &count))
         return NULL;

      *offset = member_off + (unsigned)first;
      *width = (unsigned)count;
      return pd;
   }

   return NULL;
}

static bool fst_vlog_vector(vlog_node_t type, data_type_t *dt,
                            vlog_node_t *range)
{
   // Classify a Verilog declaration type as a plain vector of bits which
   // can be dumped.  The range is set only for a simple vector which is
   // named with its bounds.

   *range = NULL;

   for (;;) {
      const vlog_kind_t kind = vlog_kind(type);
      if (kind == V_TYPE_DECL || kind == V_ENUM_DECL)
         type = vlog_type(type);
      else
         break;
   }

   switch (vlog_kind(type)) {
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      if (!(vlog_flags(type) & VLOG_F_PACKED))
         return false;   // Unpacked structure is not a vector
      *dt = vlog_is_two_state(type) ? DT_BIT : DT_LOGIC;
      return vlog_size(type) > 0;
   case V_DATA_TYPE:
      break;
   default:
      return false;
   }

   const int nranges = vlog_ranges(type);
   if (vlog_has_type(type)) {
      // Packed array of structures or enumerations
      vlog_node_t elem;
      data_type_t edt;
      if (!fst_vlog_vector(vlog_type(type), &edt, &elem))
         return false;
      *dt = edt;
      return true;
   }

   *dt = vlog_subkind(type);
   switch (*dt) {
   case DT_IMPLICIT:
   case DT_LOGIC:
   case DT_BIT:
      if (nranges == 1) {
         vlog_node_t d0 = vlog_range(type, 0);
         if (vlog_subkind(d0) == V_DIM_UNPACKED)
            return false;
         *range = d0;
      }
      return true;
   case DT_INTEGER:
   case DT_TIME:
   case DT_INT:
   case DT_SHORTINT:
   case DT_LONGINT:
   case DT_BYTE:
      return true;
   default:
      return false;   // Real, string, class, etc.
   }
}

static bool fst_vlog_unpacked_struct(vlog_node_t type)
{
   // The members of an unpacked structure or union are kept in memory
   // rather than in a signal so there is nothing to watch

   while (vlog_kind(type) == V_TYPE_DECL || vlog_kind(type) == V_ENUM_DECL
          || (vlog_kind(type) == V_DATA_TYPE && vlog_has_type(type)))
      type = vlog_type(type);

   switch (vlog_kind(type)) {
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      return !(vlog_flags(type) & VLOG_F_PACKED);
   default:
      return false;
   }
}

static bool fst_port_has_map(tree_t block, vlog_node_t v)
{
   const int ndecls = tree_decls(block);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(block, i);
      if (tree_kind(d) != T_VERILOG)
         continue;

      vlog_node_t m = tree_vlog(d);
      if (vlog_kind(m) == V_PORT_MAP && vlog_ident(m) == vlog_ident(v))
         return true;
   }

   return false;
}

static void fst_vlog_array_scope(wave_dumper_t *wd, const char *name,
                                 const fst_dim_t *dim)
{
   // The bounds attribute which other tools write tells viewers that the
   // elements are not the bits of a vector.  The VCD output has no such
   // attribute.
   if (wd->vcdfile == NULL) {
      const uint64_t bounds = ((uint64_t)(uint32_t)dim->msb << 32)
         | (uint32_t)dim->lsb;
      fstWriterSetAttrBegin(wd->fst_ctx, FST_AT_ARRAY, FST_AR_UNPACKED,
                            "bounds", bounds);
   }

   fstWriterSetScope(wd->fst_ctx, FST_ST_SV_ARRAY, name, NULL);
}

static void fst_vlog_array_upscope(wave_dumper_t *wd)
{
   fstWriterSetUpscope(wd->fst_ctx);

   if (wd->vcdfile == NULL)
      fstWriterSetAttrEnd(wd->fst_ctx);
}

typedef struct {
   const fst_data_t *data;
   fstHandle        *handles;   // Set to the new variables
   const fstHandle  *alias;     // Or the variables they alias
   const fst_dim_t  *dims;
   int               ndims;
   const char       *suffix;
   bool              scopes;    // Emit the nested scopes
   bool              leaves;    // Emit the variables
   int               pos;
} fst_mem_ctx_t;

static void fst_create_vlog_elems(wave_dumper_t *wd, fst_mem_ctx_t *ctx,
                                  int curdim, text_buf_t *tb)
{
   const size_t pfxlen = tb_len(tb);
   const fst_dim_t *d = &(ctx->dims[curdim]);

   for (int64_t i = 0; i < d->length; i++) {
      const int64_t index = d->msb + (d->dir == RANGE_TO ? i : -i);

      tb_trim(tb, pfxlen);
      tb_printf(tb, "[%"PRIi64"]", index);

      if (curdim == ctx->ndims - 1) {
         if (!ctx->leaves)
            continue;

         const size_t elen = tb_len(tb);
         tb_cat(tb, ctx->suffix);

         const fstHandle h = fstWriterCreateVar2(
            wd->fst_ctx, ctx->data->type->vartype, FST_VD_IMPLICIT,
            ctx->data->size, tb_get(tb),
            ctx->alias != NULL ? ctx->alias[ctx->pos] : 0, NULL,
            FST_SVT_NONE, ctx->data->type->sdt);

         if (ctx->handles != NULL)
            ctx->handles[ctx->pos] = h;
         ctx->pos++;

         tb_trim(tb, elen);
      }
      else if (ctx->scopes) {
         char name[32];
         checked_sprintf(name, sizeof(name), "[%"PRIi64"]", index);
         fst_vlog_array_scope(wd, name, &(ctx->dims[curdim + 1]));
         fst_create_vlog_elems(wd, ctx, curdim + 1, tb);
         fst_vlog_array_upscope(wd);
      }
      else
         fst_create_vlog_elems(wd, ctx, curdim + 1, tb);
   }

   tb_trim(tb, pfxlen);
}

static void fst_create_vlog_memory(wave_dumper_t *wd, const fst_data_t *data,
                                   fstHandle *handles, const fstHandle *alias,
                                   vlog_node_t v, vlog_node_t d0,
                                   text_buf_t *tb)
{
   // Each dimension of a memory is a scope of SystemVerilog array type
   // which waveform viewers can show as a memory, a nested dimension named
   // by its index alone.  The variables have the full name of the element
   // and the packed range, as other tools write them, and viewers split
   // the indices of the name into the scopes of the array.  That takes the
   // index of an element which is the same as the index of its enclosing
   // scope for a range of bits, so the elements of a memory of vectors of
   // several dimensions are declared outside the scopes, which viewers
   // merge with the scopes of the same names.

   const int ndims = vlog_ranges(v);
   fst_dim_t *dims LOCAL = xmalloc_array(ndims, sizeof(fst_dim_t));
   for (int i = 0; i < ndims; i++) {
      int64_t left, right;
      vlog_bounds(vlog_range(v, i), &left, &right);
      dims[i].msb    = left;
      dims[i].lsb    = right;
      dims[i].dir    = left <= right ? RANGE_TO : RANGE_DOWNTO;
      dims[i].length = llabs(left - right) + 1;
   }

   char suffix[64] = "";
   if (d0 != NULL && data->size > 1) {
      int64_t left, right;
      vlog_bounds(d0, &left, &right);
      checked_sprintf(suffix, sizeof(suffix), "[%"PRIi64":%"PRIi64"]",
                      left, right);
   }

   const bool outside = ndims > 1 && data->size > 1;

   fst_mem_ctx_t ctx = {
      .data    = data,
      .handles = handles,
      .alias   = alias,
      .dims    = dims,
      .ndims   = ndims,
      .suffix  = suffix,
      .scopes  = true,
      .leaves  = !outside,
   };

   tb_rewind(tb);
   tb_istr(tb, vlog_ident(v));

   fst_vlog_array_scope(wd, tb_get(tb), &(dims[0]));
   fst_create_vlog_elems(wd, &ctx, 0, tb);
   fst_vlog_array_upscope(wd);

   if (outside) {
      ctx.scopes = false;
      ctx.leaves = true;
      fst_create_vlog_elems(wd, &ctx, 0, tb);
   }

   assert(ctx.pos == data->count);
}

static void fst_process_vlog_memory(wave_dumper_t *wd, rt_scope_t *scope,
                                    tree_t block, tree_t wrap, vlog_node_t v,
                                    text_buf_t *tb)
{
   // An unpacked array of vectors (a memory) is a signal of all its
   // elements, dumped within the limits of --dump-arrays.  This is decided
   // from the declaration so the notes are the same whichever engine
   // holds the memory.

   if (rt_sparse_find(scope, v) != NULL) {
      LOCAL_TEXT_BUF path = tb_new();
      wave_object_path(scope, vlog_ident(v), path);
      warnf("sparse array '%s' is not dumped to waveforms", tb_get(path));
      return;
   }

   uint64_t length, bits;
   if (!vlog_unpacked_size(v, &length, &bits))
      return;   // Not of a fixed size

   vlog_node_t type = vlog_type(v), d0 = NULL;
   data_type_t dt;
   if (!fst_vlog_vector(type, &dt, &d0))
      return;

   fst_type_t *ft = fst_get_data_type(wd, dt);
   if (ft == NULL)
      return;

   switch (wave_array_policy(wd, scope, vlog_ident(v), length, bits)) {
   case ARRAY_DUMP:
      break;
   case ARRAY_OFF:
      skip_list_add(&(wd->skipped), scope, vlog_ident(v));
      return;
   case ARRAY_OVERSIZE:
      skip_list_add(&(wd->oversize), scope, vlog_ident(v));
      return;
   }

   const unsigned esize = ft->size * vlog_size(type);
   const unsigned count = bits / vlog_size(type);

   rt_signal_t *s = find_signal(scope, wrap, NULL);

   // A port shares the memory connected to it in the parent and is shown
   // as an alias of the same elements
   const fst_data_t *pd = NULL;
   if (s != NULL) {
      rt_watch_t *w = find_watch(&(s->nexus), fst_event_cb);
      if (w != NULL)
         pd = w->user_data;
   }
   else {
      unsigned soff, swidth;
      rt_signal_t *ssig;
      pd = fst_port_source(wd, scope, block, v, &soff, &swidth, &ssig);
      if (pd != NULL && swidth > 0)
         return;
      if (pd == NULL) {
         rt_signal_t *csig = NULL;
         int32_t coff = 0;
         if (rt_svcore_lookup_block_sig(wd->model, block, vlog_ident(v),
                                        &csig, &coff) && coff == 0) {
            s = csig;
            rt_watch_t *w = find_watch(&(s->nexus), fst_event_cb);
            if (w != NULL)
               pd = w->user_data;
         }
      }
   }

   if (pd != NULL) {
      if (pd->count != count || pd->size != esize)
         return;

      fst_vlog_data_put(wd, block, v, (fst_data_t *)pd);

      fst_create_vlog_memory(wd, pd, NULL, pd->handle, v, d0, tb);
      return;
   }
   else if (s == NULL)
      return;
   else if ((s->shared.flags & SIG_F_PACKED)
            || signal_width(s) != (uint64_t)count * esize)
      return;   // Not the layout of a memory

   fst_data_t *data = xcalloc_flex(sizeof(fst_data_t), count,
                                   sizeof(fstHandle));
   data->type   = ft;
   data->count  = count;
   data->size   = esize;
   data->dumper = wd;
   data->decl   = wrap;
   data->signal = s;

   fst_create_vlog_memory(wd, data, data->handle, NULL, v, d0, tb);

   // One watch on the whole signal: the elements which changed are found
   // when it runs from the nexuses which had events (wave_elem_range) and a
   // compare with the values last written (wave_next_changed)
   data->watch = watch_new(wd->model, fst_event_cb, data, WATCH_POSTPONED, 1);
   watch_track_range(data->watch);
   model_set_event_cb(wd->model, s, 0, signal_width(s), data->watch);

   APUSH(wd->dumped, data);

   fst_vlog_data_put(wd, block, v, data);
}

static vlog_node_t fst_mem_unwrap(vlog_node_t type)
{
   while (type != NULL && (vlog_kind(type) == V_TYPE_DECL
                           || vlog_kind(type) == V_ENUM_DECL))
      type = vlog_type(type);
   return type;
}

static unsigned fst_mem_type_bytes(vlog_node_t type)
{
   type = fst_mem_unwrap(type);
   if (type == NULL)
      return 0;

   switch (vlog_kind(type)) {
   case V_STRUCT_DECL:
   case V_UNION_DECL:
      if (!(vlog_flags(type) & VLOG_F_PACKED))
         return sizeof(void *);
      return vlog_is_two_state(type) ? sizeof(uint64_t) : 2 * sizeof(uint64_t);
   case V_CLASS_DECL:
      return sizeof(void *);
   case V_DATA_TYPE:
      switch (vlog_subkind(type)) {
      case DT_STRING:
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
         return sizeof(ffi_uarray_t);
      case DT_PROCESS:
      case DT_CHANDLE:
      case DT_EVENT:
      case DT_MAILBOX:
      case DT_SEMAPHORE:
      case DT_VIRTUAL:
         return sizeof(void *);
      case DT_REAL:
      case DT_SHORTREAL:
      case DT_REALTIME:
         return sizeof(double);
      case DT_BIT:
      case DT_INT:
      case DT_SHORTINT:
      case DT_LONGINT:
      case DT_BYTE:
         return sizeof(uint64_t);
      case DT_LOGIC:
      case DT_IMPLICIT:
      case DT_INTEGER:
      case DT_TIME:
         return 2 * sizeof(uint64_t);
      default:
         return 0;
      }
   default:
      return 0;
   }
}

static bool fst_mem_fixed_dynarray_dim(vlog_node_t type, fst_dim_t *dim)
{
   type = fst_mem_unwrap(type);
   if (type == NULL || vlog_kind(type) != V_DATA_TYPE
       || vlog_subkind(type) != DT_DYNARRAY || vlog_ranges(type) != 1)
      return false;

   vlog_node_t r = vlog_range(type, 0);
   int64_t left, right;
   if (vlog_subkind(r) != V_DIM_UNPACKED || !vlog_bounds(r, &left, &right))
      return false;

   dim->msb    = left;
   dim->lsb    = right;
   dim->dir    = left <= right ? RANGE_TO : RANGE_DOWNTO;
   dim->length = llabs(left - right) + 1;
   return dim->length > 0;
}

static bool fst_mem_classify_leaf(vlog_node_t type, fst_mem_kind_t *kind,
                                  enum fstVarType *vt, unsigned *width,
                                  vlog_node_t *range)
{
   *range = NULL;

   vlog_node_t ut = fst_mem_unwrap(type);
   if (ut == NULL)
      return false;

   if (vlog_kind(ut) == V_DATA_TYPE) {
      switch (vlog_subkind(ut)) {
      case DT_STRING:
      case DT_DYNARRAY:
      case DT_QUEUE:
      case DT_ASSOC:
      case DT_PROCESS:
      case DT_CHANDLE:
      case DT_EVENT:
      case DT_MAILBOX:
      case DT_SEMAPHORE:
      case DT_VIRTUAL:
         return false;
      case DT_REAL:
         *kind = MEM_REAL; *vt = FST_VT_VCD_REAL; *width = 0; return true;
      case DT_REALTIME:
         *kind = MEM_REAL; *vt = FST_VT_VCD_REALTIME; *width = 0; return true;
      case DT_SHORTREAL:
         *kind = MEM_REAL; *vt = FST_VT_SV_SHORTREAL; *width = 0; return true;
      default:
         break;
      }
   }

   data_type_t dt;
   if (!fst_vlog_vector(ut, &dt, range))
      return false;

   const unsigned w = vlog_size(ut);
   if (w == 0)
      return false;

   const unsigned bytes = fst_mem_type_bytes(ut);
   if (bytes == 0)
      return false;

   *width = w;
   *kind = (bytes == sizeof(uint64_t)) ? MEM_VEC2 : MEM_VEC4;

   switch (dt) {
   case DT_BIT:
   case DT_INT:
   case DT_SHORTINT:
   case DT_LONGINT:
   case DT_BYTE:
      *vt = FST_VT_SV_BIT;
      return true;
   case DT_INTEGER:
      *vt = FST_VT_VCD_INTEGER;
      return true;
   case DT_LOGIC:
   case DT_IMPLICIT:
   case DT_TIME:
      *vt = FST_VT_SV_LOGIC;
      return true;
   default:
      return false;
   }
}

static bool fst_mem_type_bits(vlog_node_t type, uint64_t *bits)
{
   *bits = 0;
   type = fst_mem_unwrap(type);
   if (type == NULL)
      return true;

   fst_dim_t dim;
   if (fst_mem_fixed_dynarray_dim(type, &dim)) {
      uint64_t ebits = 0;
      if (!fst_mem_type_bits(vlog_type(type), &ebits))
         return false;
      if (ebits > 0 && (uint64_t)dim.length > UINT64_MAX / ebits)
         return false;
      *bits = (uint64_t)dim.length * ebits;
      return true;
   }

   if ((vlog_kind(type) == V_STRUCT_DECL || vlog_kind(type) == V_UNION_DECL)
       && !(vlog_flags(type) & VLOG_F_PACKED)) {
      uint64_t total = 0;
      const int ndecls = vlog_decls(type);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t m = vlog_decl(type, i);
         if (vlog_flags(m) & VLOG_F_VOID)
            continue;
         uint64_t mbits = 0;
         if (!fst_mem_type_bits(vlog_type(m), &mbits))
            return false;
         if (vlog_is_fixed_unpacked(m)) {
            const uint64_t cnt = vlog_size(m);
            if (mbits > 0 && cnt > UINT64_MAX / mbits)
               return false;
            mbits *= cnt;
         }
         if (mbits > UINT64_MAX - total)
            return false;
         total += mbits;
      }
      *bits = total;
      return true;
   }

   fst_mem_kind_t kind;
   enum fstVarType vt;
   unsigned width;
   vlog_node_t range;
   if (fst_mem_classify_leaf(type, &kind, &vt, &width, &range))
      *bits = (kind == MEM_REAL) ? 64 : width;

   return true;
}

static void fst_mem_build_leaf(wave_dumper_t *wd, fst_mem_node_t *node,
                               uint32_t offset, fst_mem_kind_t kind,
                               enum fstVarType vt, unsigned width,
                               vlog_node_t range, const char *name,
                               text_buf_t *tb)
{
   tb_rewind(tb);
   tb_cat(tb, name);
   if (range != NULL && width > 1) {
      int64_t left, right;
      if (vlog_bounds(range, &left, &right))
         tb_printf(tb, "[%"PRIi64":%"PRIi64"]", left, right);
   }

   node->kind = kind;
   node->offset = offset;
   node->u.leaf.width = width;
   node->u.leaf.handle = fstWriterCreateVar2(
      wd->fst_ctx, vt, FST_VD_IMPLICIT, width, tb_get(tb), 0, NULL,
      FST_SVT_NONE, FST_SDT_NONE);

   if (width > 64) {
      const uint32_t nwords = (width + 63) / 64;
      node->u.leaf.shadow = xcalloc_array(
         nwords * (kind == MEM_VEC4 ? 2 : 1), sizeof(uint64_t));
   }
}

static bool fst_mem_build_type(wave_dumper_t *wd, fst_mem_node_t *node,
                               uint32_t offset, vlog_node_t type,
                               const char *name, const char *full_pfx,
                               text_buf_t *tb);

static bool fst_mem_build_carray(wave_dumper_t *wd, fst_mem_node_t *node,
                                 uint32_t offset, vlog_node_t mtype,
                                 const fst_dim_t *dims, int ndims, int curdim,
                                 uint32_t elem_stride, const char *scope_name,
                                 const char *full_pfx, text_buf_t *tb)
{
   const fst_dim_t *d = &(dims[curdim]);
   uint32_t stride = elem_stride;
   for (int i = curdim + 1; i < ndims; i++)
      stride *= (uint32_t)dims[i].length;

   node->kind = MEM_CARRAY;
   node->offset = offset;
   node->u.arr.length = (uint32_t)d->length;
   node->u.arr.stride = stride;
   node->u.arr.elems = xcalloc_array(d->length, sizeof(fst_mem_node_t));

   fst_vlog_array_scope(wd, scope_name, d);

   for (int64_t i = 0; i < d->length; i++) {
      const int64_t index = d->msb + (d->dir == RANGE_TO ? i : -i);
      char idxname[32];
      checked_sprintf(idxname, sizeof(idxname), "[%"PRIi64"]", index);

      char *elem_pfx LOCAL = xasprintf("%s%s", full_pfx, idxname);

      if (curdim + 1 < ndims) {
         fst_mem_build_carray(wd, &(node->u.arr.elems[i]), 0, mtype,
                              dims, ndims, curdim + 1, elem_stride,
                              idxname, elem_pfx, tb);
      }
      else {
         fst_mem_build_type(wd, &(node->u.arr.elems[i]), 0, mtype,
                            elem_pfx, elem_pfx, tb);
      }
   }

   fst_vlog_array_upscope(wd);
   return true;
}

static bool fst_mem_build_type(wave_dumper_t *wd, fst_mem_node_t *node,
                               uint32_t offset, vlog_node_t type,
                               const char *name, const char *full_pfx,
                               text_buf_t *tb)
{
   type = fst_mem_unwrap(type);
   if (type == NULL)
      return false;

   fst_dim_t dim;
   if (fst_mem_fixed_dynarray_dim(type, &dim)) {
      vlog_node_t elem = vlog_type(type);
      const unsigned ebytes = fst_mem_type_bytes(elem);
      if (ebytes == 0)
         return false;

      node->kind = MEM_UARRAY;
      node->offset = offset;
      node->u.arr.length = (uint32_t)dim.length;
      node->u.arr.stride = ALIGN_UP(ebytes, 8);
      node->u.arr.elems = xcalloc_array(dim.length, sizeof(fst_mem_node_t));

      vlog_node_t uelem = fst_mem_unwrap(elem);
      fst_dim_t dummy;
      const bool elem_is_scope = fst_mem_fixed_dynarray_dim(uelem, &dummy)
         || ((vlog_kind(uelem) == V_STRUCT_DECL
              || vlog_kind(uelem) == V_UNION_DECL)
             && !(vlog_flags(uelem) & VLOG_F_PACKED));

      fst_vlog_array_scope(wd, name, &dim);

      for (int64_t i = 0; i < dim.length; i++) {
         const int64_t index = dim.msb + (dim.dir == RANGE_TO ? i : -i);
         char idxname[32];
         checked_sprintf(idxname, sizeof(idxname), "[%"PRIi64"]", index);

         char *elem_pfx LOCAL = xasprintf("%s%s", full_pfx, idxname);
         fst_mem_build_type(wd, &(node->u.arr.elems[i]), 0, elem,
                            elem_is_scope ? idxname : elem_pfx,
                            elem_pfx, tb);
      }

      fst_vlog_array_upscope(wd);
      return true;
   }

   if ((vlog_kind(type) == V_STRUCT_DECL || vlog_kind(type) == V_UNION_DECL)
       && !(vlog_flags(type) & VLOG_F_PACKED)) {
      const enum fstScopeType st = (vlog_kind(type) == V_UNION_DECL)
         ? FST_ST_VCD_UNION : FST_ST_VCD_STRUCT;

      fstWriterSetScope(wd->fst_ctx, st, name, NULL);

      SCOPED_A(fst_mem_node_t) children = AINIT;
      uint32_t foff = 0;

      const int ndecls = vlog_decls(type);
      for (int i = 0; i < ndecls; i++) {
         vlog_node_t m = vlog_decl(type, i);
         vlog_node_t mtype = vlog_type(m);
         const unsigned fbytes = fst_mem_type_bytes(mtype);
         if (fbytes == 0)
            break;   // Unknown layout: offsets of remaining fields are unknown

         const bool is_carray = vlog_is_fixed_unpacked(m);
         const uint32_t estride = ALIGN_UP(fbytes, 8);
         const uint32_t total_bytes = is_carray
            ? estride * (uint32_t)vlog_size(m) : fbytes;

         if (!(vlog_flags(m) & VLOG_F_VOID)) {
            uint64_t mbits = 0;
            if (fst_mem_type_bits(mtype, &mbits) && mbits > 0) {
               const char *mname = istr(vlog_ident(m));
               fst_mem_node_t child = { 0 };
               bool ok = false;

               if (is_carray) {
                  const int ndims = vlog_ranges(m);
                  fst_dim_t *dims LOCAL = xmalloc_array(ndims, sizeof(fst_dim_t));
                  bool bounds_ok = true;
                  for (int d = 0; d < ndims; d++) {
                     int64_t left, right;
                     if (!vlog_bounds(vlog_range(m, d), &left, &right)) {
                        bounds_ok = false;
                        break;
                     }
                     dims[d].msb    = left;
                     dims[d].lsb    = right;
                     dims[d].dir    = left <= right ? RANGE_TO : RANGE_DOWNTO;
                     dims[d].length = llabs(left - right) + 1;
                     if (dims[d].length <= 0) {
                        bounds_ok = false;
                        break;
                     }
                  }
                  if (bounds_ok)
                     ok = fst_mem_build_carray(wd, &child, foff, mtype,
                                               dims, ndims, 0, estride,
                                               mname, mname, tb);
               }
               else {
                  ok = fst_mem_build_type(wd, &child, foff, mtype,
                                          mname, mname, tb);
               }

               if (ok)
                  APUSH(children, child);
            }
         }

         foff += ALIGN_UP(total_bytes, 8);
      }

      fstWriterSetUpscope(wd->fst_ctx);

      node->kind = MEM_STRUCT;
      node->offset = offset;
      node->u.rec.nchildren = children.count;
      if (children.count > 0) {
         node->u.rec.children = xmalloc_array(children.count,
                                              sizeof(fst_mem_node_t));
         memcpy(node->u.rec.children, children.items,
                children.count * sizeof(fst_mem_node_t));
      }
      return true;
   }

   fst_mem_kind_t kind;
   enum fstVarType vt;
   unsigned width;
   vlog_node_t range;
   if (!fst_mem_classify_leaf(type, &kind, &vt, &width, &range))
      return false;

   fst_mem_build_leaf(wd, node, offset, kind, vt, width, range, name, tb);
   return true;
}

static void fst_mem_node_free(fst_mem_node_t *node)
{
   switch (node->kind) {
   case MEM_STRUCT:
      for (uint32_t i = 0; i < node->u.rec.nchildren; i++)
         fst_mem_node_free(&(node->u.rec.children[i]));
      free(node->u.rec.children);
      break;
   case MEM_UARRAY:
   case MEM_CARRAY:
      for (uint32_t i = 0; i < node->u.arr.length; i++)
         fst_mem_node_free(&(node->u.arr.elems[i]));
      free(node->u.arr.elems);
      break;
   case MEM_VEC2:
   case MEM_VEC4:
      free(node->u.leaf.shadow);
      break;
   case MEM_REAL:
      break;
   }
}

static inline void fst_ensure_time(wave_dumper_t *wd, uint64_t now)
{
   if (now != wd->last_time) {
      fstWriterEmitTimeChange(wd->fst_ctx, now);
      wd->last_time = now;
   }
}

static void fst_sample_mem_node(wave_dumper_t *wd, fst_mem_node_t *node,
                                const uint8_t *base, uint64_t now,
                                bool initial)
{
   const uint8_t *p = base != NULL ? base + node->offset : NULL;

   switch (node->kind) {
   case MEM_STRUCT:
      {
         const uint8_t *rec = p != NULL ? *(const uint8_t * const *)p : NULL;
         if (rec == NULL && !initial)
            return;

         for (uint32_t i = 0; i < node->u.rec.nchildren; i++)
            fst_sample_mem_node(wd, &(node->u.rec.children[i]), rec, now,
                                initial);
      }
      break;

   case MEM_UARRAY:
      {
         const ffi_uarray_t *u = (const ffi_uarray_t *)p;
         const uint8_t *data = (u != NULL) ? u->ptr : NULL;
         const uint64_t ulen = (data != NULL)
            ? ffi_array_length(u->dims[0].length) : 0;
         if (data == NULL && !initial)
            return;

         for (uint32_t i = 0; i < node->u.arr.length; i++) {
            const uint8_t *ep = (data != NULL && i < ulen)
               ? data + (size_t)i * node->u.arr.stride : NULL;
            if (ep != NULL || initial)
               fst_sample_mem_node(wd, &(node->u.arr.elems[i]), ep, now,
                                   initial);
         }
      }
      break;

   case MEM_CARRAY:
      for (uint32_t i = 0; i < node->u.arr.length; i++) {
         const uint8_t *ep = (p != NULL)
            ? p + (size_t)i * node->u.arr.stride : NULL;
         fst_sample_mem_node(wd, &(node->u.arr.elems[i]), ep, now, initial);
      }
      break;

   case MEM_REAL:
      {
         double val = 0.0;
         if (p != NULL)
            memcpy(&val, p, sizeof(double));
         uint64_t bits;
         memcpy(&bits, &val, sizeof(uint64_t));

         if (initial || bits != node->u.leaf.inline_sh[0]) {
            node->u.leaf.inline_sh[0] = bits;
            fst_ensure_time(wd, now);
            fstWriterEmitValueChange(wd->fst_ctx, node->u.leaf.handle, &val);
         }
      }
      break;

   case MEM_VEC2:
      {
         const uint32_t width = node->u.leaf.width;
         const uint32_t nwords = (width + 63) / 64;
         const uint64_t top_mask = (width % 64) == 0
            ? UINT64_MAX : ((UINT64_C(1) << (width % 64)) - 1);

         const uint64_t *abits = NULL;
         if (p != NULL)
            abits = width <= 64 ? (const uint64_t *)p
                                : *(const uint64_t * const *)p;

         if (abits == NULL && !initial)
            return;

         uint64_t *sh = width <= 64 ? node->u.leaf.inline_sh
                                    : node->u.leaf.shadow;
         bool changed = initial;
         if (!changed) {
            for (uint32_t w = 0; w < nwords; w++) {
               const uint64_t mask = (w == nwords - 1) ? top_mask : UINT64_MAX;
               if ((abits[w] & mask) != sh[w]) {
                  changed = true;
                  break;
               }
            }
         }
         if (!changed)
            return;

         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t mask = (w == nwords - 1) ? top_mask : UINT64_MAX;
            sh[w] = abits != NULL ? (abits[w] & mask) : 0;
         }

         char *buf = wave_scratch(wd, width);
         for (uint32_t j = 0; j < width; j++) {
            const uint32_t bit = width - 1 - j;
            const uint64_t a = (sh[bit / 64] >> (bit % 64)) & 1;
            buf[j] = a ? '1' : '0';
         }

         fst_ensure_time(wd, now);
         fstWriterEmitValueChange(wd->fst_ctx, node->u.leaf.handle, buf);
      }
      break;

   case MEM_VEC4:
      {
         const uint32_t width = node->u.leaf.width;
         const uint32_t nwords = (width + 63) / 64;
         const uint64_t top_mask = (width % 64) == 0
            ? UINT64_MAX : ((UINT64_C(1) << (width % 64)) - 1);

         const uint64_t *abits = NULL, *bbits = NULL;
         if (p != NULL) {
            if (width <= 64) {
               const uint64_t *cell = (const uint64_t *)p;
               abits = &cell[0];
               bbits = &cell[1];
            }
            else {
               const uint64_t * const *cell = (const uint64_t * const *)p;
               abits = cell[0];
               bbits = cell[1];
            }
         }

         if ((abits == NULL || bbits == NULL) && !initial)
            return;

         uint64_t *sh_a = width <= 64 ? &(node->u.leaf.inline_sh[0])
                                      : node->u.leaf.shadow;
         uint64_t *sh_b = width <= 64 ? &(node->u.leaf.inline_sh[1])
                                      : node->u.leaf.shadow + nwords;
         bool changed = initial;
         if (!changed) {
            for (uint32_t w = 0; w < nwords; w++) {
               const uint64_t mask = (w == nwords - 1) ? top_mask : UINT64_MAX;
               if ((abits[w] & mask) != sh_a[w]
                   || (bbits[w] & mask) != sh_b[w]) {
                  changed = true;
                  break;
               }
            }
         }
         if (!changed)
            return;

         const bool valid = abits != NULL && bbits != NULL;
         for (uint32_t w = 0; w < nwords; w++) {
            const uint64_t mask = (w == nwords - 1) ? top_mask : UINT64_MAX;
            sh_a[w] = valid ? (abits[w] & mask) : mask;
            sh_b[w] = valid ? (bbits[w] & mask) : mask;
         }

         static const char map[4] = "01zx";
         char *buf = wave_scratch(wd, width);
         for (uint32_t j = 0; j < width; j++) {
            const uint32_t bit = width - 1 - j;
            const uint64_t a = (sh_a[bit / 64] >> (bit % 64)) & 1;
            const uint64_t b = (sh_b[bit / 64] >> (bit % 64)) & 1;
            buf[j] = map[(b << 1) | a];
         }

         fst_ensure_time(wd, now);
         fstWriterEmitValueChange(wd->fst_ctx, node->u.leaf.handle, buf);
      }
      break;
   }
}

static void fst_sample_mem_roots(wave_dumper_t *wd, uint64_t now, bool initial)
{
   for (unsigned i = 0; i < wd->mem_roots.count; i++) {
      fst_mem_root_t *r = wd->mem_roots.items[i];
      fst_sample_mem_node(wd, &(r->root), r->slot, now, initial);
   }
}

static void fst_sampler_cb(rt_model_t *m, void *arg)
{
   wave_dumper_t *wd = arg;
   fst_sample_mem_roots(wd, model_now(m, NULL), false);
}

static void fst_process_vlog_struct(wave_dumper_t *wd, rt_scope_t *scope,
                                    vlog_node_t v, text_buf_t *tb)
{
   if (vlog_ranges(v) > 0)
      return;

   // Check whether this is a single unpacked struct/union or a fixed-size
   // array of them (rejecting dynamic arrays, queues, associative arrays)
   vlog_node_t t = fst_mem_unwrap(vlog_type(v));
   uint64_t outer_len = 0;
   bool is_array = false;
   while (t != NULL && vlog_kind(t) == V_DATA_TYPE && vlog_has_type(t)) {
      fst_dim_t dim;
      if (!fst_mem_fixed_dynarray_dim(t, &dim))
         return;   // Queue, unsized dynamic array, or associative array
      if (!is_array) {
         outer_len = (uint64_t)dim.length;
         is_array = true;
      }
      t = fst_mem_unwrap(vlog_type(t));
   }

   if (t == NULL || (vlog_kind(t) != V_STRUCT_DECL
                     && vlog_kind(t) != V_UNION_DECL)
       || (vlog_flags(t) & VLOG_F_PACKED))
      return;

   uint64_t total_bits = 0;
   if (!fst_mem_type_bits(vlog_type(v), &total_bits) || total_bits == 0)
      return;

   if (is_array) {
      switch (wave_array_policy(wd, scope, vlog_ident(v), outer_len,
                                total_bits)) {
      case ARRAY_DUMP:
         break;
      case ARRAY_OFF:
         skip_list_add(&(wd->skipped), scope, vlog_ident(v));
         return;
      case ARRAY_OVERSIZE:
         skip_list_add(&(wd->oversize), scope, vlog_ident(v));
         return;
      }
   }
   else if (!wave_exact_include(scope, vlog_ident(v))) {
      const size_t max_bits = opt_get_size(OPT_DUMP_ARRAYS_BITS);
      if (max_bits > 0 && total_bits > max_bits) {
         skip_list_add(&(wd->oversize), scope, vlog_ident(v));
         return;
      }
   }

   if (scope->where == NULL || tree_decls(scope->where) == 0
       || scope->privdata == NULL)
      return;

   if (rt_svcore_is_root_scope(wd->model, scope)
       || rt_svcore_is_shell_scope(wd->model, scope))
      return;

   tree_t hier = tree_decl(scope->where, 0);
   if (tree_kind(hier) != T_HIER)
      return;

   void *ctx = *mptr_get(scope->privdata);
   if (ctx == NULL)
      return;

   jit_handle_t h = jit_lazy_compile(wd->jit, tree_ident2(hier));
   void *slot = jit_get_frame_var(wd->jit, h, ctx, vlog_ident(v));
   if (slot == NULL)
      return;

   fst_mem_root_t *root = xcalloc(sizeof(fst_mem_root_t));
   root->slot = slot;

   const char *name = istr(vlog_ident(v));
   if (!fst_mem_build_type(wd, &(root->root), 0, vlog_type(v), name, name, tb)) {
      fst_mem_node_free(&(root->root));
      free(root);
      return;
   }

   APUSH(wd->mem_roots, root);
}

static void fst_process_verilog(wave_dumper_t *wd, rt_scope_t *scope,
                                tree_t block, tree_t wrap, vlog_node_t v,
                                text_buf_t *tb)
{
   gtkw_start_of_signal(wd->gtkw);

   if (vlog_has_type(v) && fst_vlog_unpacked_struct(vlog_type(v))) {
      fst_process_vlog_struct(wd, scope, v, tb);
      return;
   }

   if (vlog_ranges(v) > 0) {
      fst_process_vlog_memory(wd, scope, block, wrap, v, tb);
      return;
   }

   rt_signal_t *s = find_signal(scope, wrap, NULL);
   fst_data_t *source = NULL;
   rt_signal_t *ssig = NULL;
   unsigned soff = 0, swidth = 0;
   if (s == NULL) {
      source = fst_port_source(wd, scope, block, v, &soff, &swidth, &ssig);
      if (source == NULL && ssig == NULL) {
         bool is_vhdl_port = false;
         const int nbp = tree_ports(block);
         if (nbp > 0) {
            ident_t vid = ident_downcase(vlog_ident(v));
            for (int pi = 0; pi < nbp; pi++) {
               if (ident_downcase(tree_ident(tree_port(block, pi))) == vid) {
                  is_vhdl_port = true;
                  break;
               }
            }
         }
         soff = 0;
         swidth = 0;
         rt_signal_t *csig = NULL;
         int32_t coff = 0;
         if (!is_vhdl_port
             && rt_svcore_lookup_block_sig(wd->model, block, vlog_ident(v),
                                           &csig, &coff)) {
            const unsigned dw = vlog_has_type(v) ? vlog_size(vlog_type(v)) : 0;
            if (coff == 0 && (dw == 0 || signal_width(csig) == dw))
               s = csig;
            else if (dw > 0) {
               ssig   = csig;
               soff   = (unsigned)coff;
               swidth = dw;
            }
         }
      }
   }
   if (s == NULL && source == NULL && ssig == NULL) {
      static bool warned = false;
      if (!warned
          && fst_port_has_map(block, v)) {
         notef("port %s is connected to an expression which is not a net "
               "or a constant select of one and is not dumped to the "
               "waveform", istr(vlog_ident(v)));
         warned = true;
      }
      return;
   }

   vlog_node_t type = vlog_type(v);
   vlog_node_t d0 = NULL;
   data_type_t dt;
   if (!fst_vlog_vector(type, &dt, &d0))
      return;

   fst_type_t *ft = fst_get_data_type(wd, dt);
   if (ft == NULL)
      return;

   tb_rewind(tb);
   tb_istr(tb, vlog_ident(v));

   if (d0 != NULL) {
      int64_t left, right;
      vlog_bounds(d0, &left, &right);

      tb_printf(tb, "[%"PRIi64":%"PRIi64"]", left, right);
   }

   const unsigned size = ft->size * vlog_size(type);
   if (size == 0 || (s != NULL && signal_width(s) != size))
      return;

   rt_watch_t *primary = s != NULL ? find_watch(&(s->nexus), fst_event_cb)
      : NULL;
   if ((source != NULL || ssig != NULL) && swidth > 0) {
      // A port connected to some of the bits of a net shows those bits
      if (swidth != size)
         return;

      s = source != NULL ? source->signal : ssig;
      primary = NULL;
      source = NULL;
   }
   else
      swidth = 0;

   if (source != NULL || primary != NULL) {
      // A port shares the net of the signal connected to it in the parent
      // so it is shown in this scope as an alias of the same data
      fst_data_t *pd = source ?: primary->user_data;
      if (pd->count != 1 || pd->size != size)
         return;

      fst_vlog_data_put(wd, block, v, pd);

      fstWriterCreateVar2(wd->fst_ctx, pd->type->vartype, FST_VD_IMPLICIT,
                          size, tb_get(tb), pd->handle[0], NULL,
                          FST_SVT_NONE, pd->type->sdt);

      gtkw_end_of_signal(wd->gtkw, tb_get(tb));
      return;
   }

   fst_data_t *data = xcalloc(sizeof(fst_data_t) + sizeof(fstHandle));
   if (s->shared.flags & SIG_F_PACKED) {
      fst_type_t *pft = xcalloc(sizeof(fst_type_t));
      *pft = *ft;
      pft->owns_literals = pft->owns_units = false;
      pft->fn = (s->shared.flags & SIG_F_PACKED4)
         ? fst_fmt_verilog_packed4 : fst_fmt_verilog_packed2;
      data->type = pft;
      data->own_type = true;
   }
   else
      data->type = ft;
   data->count  = 1;
   data->size   = size;
   data->dumper = wd;

   enum fstVarDir dir = FST_VD_IMPLICIT;

   data->handle[0] = fstWriterCreateVar2(
      wd->fst_ctx,
      data->type->vartype,
      dir,
      data->size,
      tb_get(tb),
      0,
      NULL,
      FST_SVT_NONE,
      data->type->sdt);

   assert(swidth > 0 || find_watch(&(s->nexus), fst_event_cb) == NULL);

   data->decl   = wrap;
   data->signal = s;
   data->offset = soff;
   data->watch  = watch_new(wd->model, fst_event_cb, data, WATCH_POSTPONED, 1);

   const int width = swidth > 0 ? swidth : signal_width(data->signal);
   model_set_event_cb(wd->model, data->signal, soff, width, data->watch);

   if (data->size == 1 && width == 1 && soff == 0 && swidth == 0)
      model_set_tap(wd->model, data->signal, data->watch, fst_tap_cb,
                    fst_new_tap(wd, data->handle[0]));

   APUSH(wd->dumped, data);

   fst_vlog_data_put(wd, block, v, data);

   gtkw_end_of_signal(wd->gtkw, tb_get(tb));
}

static void fst_enter_scope(wave_dumper_t *wd, tree_t unit, tree_t where,
                            rt_scope_t *scope, text_buf_t *tb)
{
   enum fstScopeType st;
   switch (tree_kind(unit)) {
   case T_ARCH: st = FST_ST_VHDL_ARCHITECTURE; break;
   case T_BLOCK: st = FST_ST_VHDL_BLOCK; break;
   case T_FOR_GENERATE: st = FST_ST_VHDL_FOR_GENERATE; break;
   case T_IF_GENERATE: st = FST_ST_VHDL_IF_GENERATE; break;
   case T_PACKAGE: st = FST_ST_VHDL_PACKAGE; break;
   case T_COMPONENT: st = FST_ST_VHDL_ARCHITECTURE; break;
   case T_VERILOG: st = FST_ST_VCD_MODULE; break;
   default:
      st = FST_ST_VHDL_ARCHITECTURE;
      warn_at(tree_loc(unit), "no FST scope type for %s",
              tree_kind_str(tree_kind(unit)));
      break;
   }

   const loc_t *loc = tree_loc(unit);
   if (loc_is_protected(loc)
       || (scope != NULL && (scope->flags & SCOPE_F_PROTECTED))) {
      const loc_t outer = loc_outer_loc(loc);
      fstWriterSetSourceStem(wd->fst_ctx, loc_file_str(loc),
                             loc_is_protected(loc) ? outer.first_line : 0, 1);
   }
   else {
      fstWriterSetSourceStem(wd->fst_ctx, loc_file_str(loc), loc->first_line, 1);
   }

   tb_rewind(tb);
   tb_istr(tb, tree_ident(where));
   tb_downcase(tb);

   // TODO: store the component name in T_HIER somehow?
   fstWriterSetScope(wd->fst_ctx, st, tb_get(tb), "");

   if (wd->gtkw != NULL) {
      if ((scope == NULL || scope->kind == SCOPE_INSTANCE)
          && tb_len(wd->gtkw->hier) > 0)
         tb_append(wd->gtkw->hier, '.');
      tb_cat(wd->gtkw->hier, tb_get(tb));

      if (scope != NULL)
         gtkw_print_scope_comment(wd->gtkw, scope, scope->kind, tb, true);

      wd->gtkw->colour = (wd->gtkw->colour % 7) + 1;
   }
}

static void fst_leave_scope(wave_dumper_t *wd)
{
   fstWriterSetUpscope(wd->fst_ctx);

   if (wd->gtkw != NULL) {
      const char *h = tb_get(wd->gtkw->hier);
      const char *prev = strrchr(h, '.');
      if (prev != NULL)
         tb_trim(wd->gtkw->hier, prev - h);
   }
}

static bool is_synth_sva_var(ident_t id)
{
   const char *s = istr(id);
   if (s[0] != '$')
      return false;
   if (strncmp(s, "$sampled.", 9) == 0)
      return true;
   if (strncmp(s, "$smp", 4) == 0 && s[4] >= '0' && s[4] <= '9')
      return true;   // History of a sampled value function
   const char *p = NULL;
   if (strncmp(s, "$tick", 5) == 0)
      p = s + 5;
   else if (strncmp(s, "$disable", 8) == 0)
      p = s + 8;
   else if (strncmp(s, "$edge", 5) == 0)
      p = s + 5;
   if (p != NULL && *p >= '0' && *p <= '9') {
      while (*p >= '0' && *p <= '9')
         p++;
      return *p == '\0';
   }
   return false;
}

static bool fst_is_iface_block(tree_t block)
{
   if (tree_decls(block) == 0)
      return false;

   tree_t h = tree_decl(block, 0);
   if (tree_kind(h) != T_HIER || !tree_has_ref(h)
       || tree_kind(tree_ref(h)) != T_VERILOG)
      return false;

   vlog_node_t body = tree_vlog(tree_ref(h));
   return vlog_kind(body) == V_MODULE && (vlog_flags(body) & VLOG_F_INTERFACE);
}

static void fst_process_iface_port(wave_dumper_t *wd, tree_t port,
                                   text_buf_t *tb)
{
   // An interface port is shown as a scope with the members of the
   // interface instance connected to it as aliases of the same data

   if (wd->vlog_data == NULL || !tree_has_ref(port))
      return;

   tree_t target = tree_ref(port);
   if (tree_kind(target) != T_BLOCK)
      return;

   tb_rewind(tb);
   tb_istr(tb, tree_ident(port));

   fstWriterSetScope(wd->fst_ctx, FST_ST_VCD_MODULE, tb_get(tb), "");

   const int ndecls = tree_decls(target);
   for (int i = 0; i < ndecls; i++) {
      tree_t d = tree_decl(target, i);
      if (tree_kind(d) != T_VERILOG)
         continue;

      vlog_node_t m = tree_vlog(d);
      const vlog_kind_t kind = vlog_kind(m);
      if (kind != V_NET_DECL && kind != V_VAR_DECL)
         continue;

      fst_data_t *pd = fst_vlog_data_get(wd, target, m);
      if (pd == NULL || pd->count != 1)
         continue;

      fstWriterCreateVar2(wd->fst_ctx, pd->type->vartype, FST_VD_IMPLICIT,
                          pd->size, istr(vlog_ident(m)), pd->handle[0], NULL,
                          FST_SVT_NONE, pd->type->sdt);
   }

   fstWriterSetUpscope(wd->fst_ctx);
}

static void fst_walk_design(wave_dumper_t *wd, tree_t block)
{
   tree_t h = tree_decl(block, 0);
   assert(tree_kind(h) == T_HIER);

   rt_scope_t *scope = find_scope(wd->model, block);
   if (scope == NULL && !rt_svcore_is_active_model(wd->model))
      fatal_trace("missing scope for %s", istr(tree_ident(block)));

   // The generated shim for a VHDL entity instantiated from Verilog is
   // shown as the entity
   tree_t inner = scope != NULL ? find_vhdl_shim_entity(block) : NULL;

   LOCAL_TEXT_BUF tb = tb_new();
   fst_enter_scope(wd, inner ? tree_ref(tree_decl(inner, 0)) : tree_ref(h),
                   scope != NULL ? scope->where : block, scope, tb);

   if (scope != NULL) {
      if (tree_subkind(h) == T_COMPONENT && tree_stmts(block) > 0) {
         // Skip over implicit block statement created for component
         // instantiation
         block = tree_stmt(block, 0);
         assert(tree_kind(block) == T_BLOCK);

         scope = find_scope(wd->model, block);
      }
      else if (inner != NULL) {
         // The signals of the shim are the ports of the entity
         block = inner;
         scope = find_scope(wd->model, block);
      }

      if (wd->nblocks == wd->maxblocks) {
         wd->maxblocks = MAX(16, wd->maxblocks * 2);
         wd->blocks = xrealloc_array(wd->blocks, wd->maxblocks,
                                     sizeof(tree_t));
      }
      wd->blocks[wd->nblocks++] = block;

      const bool prot_scope = (scope->flags & SCOPE_F_PROTECTED) != 0;
      const int nports = tree_ports(block);
      for (int i = 0; i < nports; i++) {
         tree_t p = tree_port(block, i);
         if (wave_should_dump(scope, tree_ident(p)))
            fst_process_signal(wd, scope, p, tree_type(p), tb);
      }

      const int ndecls = tree_decls(block);
      for (int i = 0; i < ndecls; i++) {
         tree_t d = tree_decl(block, i);
         switch (tree_kind(d)) {
         case T_SIGNAL_DECL:
            if ((!prot_scope
                 || scope_allows(scope, PROT_VIS_WAVES, istr(tree_ident(d))))
                && wave_should_dump(scope, tree_ident(d)))
               fst_process_signal(wd, scope, d, tree_type(d), tb);
            break;
         case T_VERILOG:
            {
               vlog_node_t v = tree_vlog(d);
               const vlog_kind_t kind = vlog_kind(v);
               if (kind == V_IFACE_PORT) {
                  if (wave_should_dump(scope, tree_ident(d)))
                     fst_process_iface_port(wd, d, tb);
                  continue;
               }
               else if (kind != V_NET_DECL && kind != V_VAR_DECL)
                  continue;
               else if (is_synth_sva_var(vlog_ident(v)))
                  continue;
               else if (prot_scope) {
                  // Keep only module ports and explicit viewports visible
                  bool is_vport = false;
                  for (int pi = 0; pi < nports; pi++) {
                     if (tree_ident(tree_port(block, pi)) == vlog_ident(v)) {
                        is_vport = true;
                        break;
                     }
                  }
                  if (!is_vport && tree_has_ref(h)
                      && tree_kind(tree_ref(h)) == T_VERILOG) {
                     vlog_node_t body = tree_vlog(tree_ref(h));
                     const int vp = vlog_ports(body);
                     for (int pi = 0; pi < vp; pi++) {
                        vlog_node_t p = vlog_port(body, pi);
                        if (vlog_has_ident(p)
                            && vlog_ident(p) == vlog_ident(v)) {
                           is_vport = true;
                           break;
                        }
                     }
                     if (!is_vport) {
                        const int vd = vlog_decls(body);
                        for (int pi = 0; pi < vd; pi++) {
                           vlog_node_t pd = vlog_decl(body, pi);
                           if (vlog_kind(pd) == V_PORT_DECL
                               && vlog_ident(pd) == vlog_ident(v)) {
                              is_vport = true;
                              break;
                           }
                        }
                     }
                  }
                  if (!is_vport && !scope_allows(scope, PROT_VIS_WAVES,
                                                 istr(vlog_ident(v))))
                     continue;
               }
               if (wave_should_dump(scope, vlog_ident(v)))
                  fst_process_verilog(wd, scope, block, d, v, tb);
            }
            break;
         default:
            break;
         }
      }
   }

   // Hide child scopes inside protected scopes unless waves or child_visibility allow
   const bool hide_children = scope != NULL
      && (scope->flags & SCOPE_F_PROTECTED)
      && !scope_allows(scope, PROT_VIS_WAVES, NULL)
      && !(scope->flags & SCOPE_F_CHILD_VISIBLE);

   // Interface instances are shown first so the ports connected to them
   // can refer to their data
   const int nstmts = hide_children ? 0 : tree_stmts(block);
   for (int pass = 0; pass < 2; pass++) {
      for (int i = 0; i < nstmts; i++) {
         tree_t s = tree_stmt(block, i);
         switch (tree_kind(s)) {
         case T_BLOCK:
            if (fst_is_iface_block(s) == (pass == 0))
               fst_walk_design(wd, s);
            break;
         case T_PROCESS:
         case T_VERILOG:
            break;
         case T_PSL_DIRECT:
            break;   // TODO: consider emitting to FST
         default:
            fatal_trace("cannot handle tree kind %s in fst_walk_design",
                        tree_kind_str(tree_kind(s)));
         }
      }
   }

   if (scope != NULL)
      wd->nblocks--;

   fst_leave_scope(wd);
}

static void fst_walk_packages(wave_dumper_t *wd)
{
   rt_scope_t *root = root_scope(wd->model);
   assert(root != NULL);
   assert(root->kind == SCOPE_ROOT);

   if (wd->gtkw != NULL)
      tb_rewind(wd->gtkw->hier);

   LOCAL_TEXT_BUF tb = tb_new();

   for (int i = 0; i < root->children.count; i++) {
      rt_scope_t *s = root->children.items[i];
      if (s->kind != SCOPE_PACKAGE)
         continue;

      fst_enter_scope(wd, s->where, s->where, s, tb);

      const int ndecls = tree_decls(s->where);
      for (int j = 0; j < ndecls; j++) {
         tree_t d = tree_decl(s->where, j);
         if (tree_kind(d) == T_SIGNAL_DECL
             && scope_allows(s, PROT_VIS_WAVES, istr(tree_ident(d))))
            fst_process_signal(wd, s, d, tree_type(d), tb);
      }

      fst_leave_scope(wd);
   }
}

static void fst_flush(rt_model_t *m, void *arg)
{
   wave_dumper_t *wd = arg;

   // Check at the end of every time step; the callback is only run once
   model_set_phase_cb(m, END_TIME_STEP, fst_flush, wd);

   const uint64_t now_us = get_timestamp_us();
   if (flush_interval > 0 && now_us - wd->last_flush_us < flush_interval * 1e6)
      return;

   const uint64_t now = model_now(m, NULL);
   if (now == wd->last_flush_time)
      return;

   // Write a complete copy of the dump so far next to the file and move it
   // into place so that a viewer never sees a partial file
   char *snapshot = xasprintf("%s.tmp", wd->final_file);
   if (fstWriterSnapshot(wd->fst_ctx, snapshot) == 0) {
      if (rename(snapshot, wd->final_file) != 0)
         warnf("cannot rename %s to %s: %s", snapshot, wd->final_file,
               strerror(errno));
   }
   else
      warnf("failed to write waveform snapshot %s", snapshot);
   free(snapshot);

   wd->last_flush_us = get_timestamp_us();
   wd->last_flush_time = now;
}

void wave_dumper_restart(wave_dumper_t *wd, rt_model_t *m, jit_t *jit)
{
   wd->last_time = UINT64_MAX;
   wd->steady    = false;
   wd->model     = m;
   wd->jit       = jit;

   const int nroots = tree_stmts(wd->top);
   for (int i = 0; i < nroots; i++)
      fst_walk_design(wd, tree_stmt(wd->top, i));

   fst_walk_packages(wd);

   if (wd->gtkw != NULL) {
      fclose(wd->gtkw->file);
      tb_free(wd->gtkw->hier);
      free(wd->gtkw);
      wd->gtkw = NULL;
   }

   wave_skip_notes(wd);

   if (wd->dumped.count == 0 && wd->mem_roots.count == 0)
      warnf("no signals are selected for the waveform dump");

   // Emitting the initial values must happen after all FST variables
   // are created to avoid expensive mmap/munmap calls
   for (int i = 0; i < wd->dumped.count; i++) {
      fst_data_t *data = wd->dumped.items[i];
      fst_event_cb(0, data->signal, data->watch, data);
   }
   if (wd->mem_roots.count > 0) {
      fst_sample_mem_roots(wd, 0, true);
      wd->sampler = model_add_sampler(m, fst_sampler_cb, wd);
      mtp_tag_fn(fst_sampler_cb, MTP_WAVE);
   }
   wd->steady = true;

   // The nets which are only dumped are fed to the dump by their engine
   const char *direct = getenv("NVC_WAVE_DIRECT");
   if (direct == NULL || strcmp(direct, "0") != 0)
      rt_svcore_wave_attach(m, wd);

   mtp_tag_fn(direct_flush, MTP_WAVE);
   mtp_tag_fn(fst_event_cb, MTP_WAVE);
   mtp_tag_fn(fst_flush, MTP_WAVE);
   mtp_tag_fn(fst_close, MTP_WAVE);

   model_set_phase_cb(m, END_OF_SIMULATION, fst_close, wd);

   if (wd->final_file != NULL) {
      wd->last_flush_us = get_timestamp_us();
      model_set_phase_cb(m, END_TIME_STEP, fst_flush, wd);
   }
}

wave_dumper_t *wave_dumper_new(const char *file, const char *gtkw_file,
                               tree_t top, wave_format_t format)
{
   wave_dumper_t *wd = xcalloc(sizeof(wave_dumper_t));
   wd->top       = top;
   wd->last_time = UINT64_MAX;
   wd->typecache = hash_new(128);

   if (format == WAVE_FORMAT_VCD) {
      if (flush_interval >= 0.0)
         warnf("$bold$--wave-flush$$ is only supported for the FST format");
#if defined __CYGWIN__ || defined __MINGW32__
      const char *tmpdir = ".";
#else
      char tmpdir[PATH_MAX] = "/tmp/vcdXXXXXX";
      checked_sprintf(tmpdir, PATH_MAX, "%s/vcdXXXXXX",
                      getenv("TMPDIR") ?: "/tmp");
      if (mkdtemp(tmpdir) == NULL)
         fatal_errno("mkdtemp");
#endif

      wd->vcdfile = fopen(file, "wb");
      if (wd->vcdfile == NULL)
         fatal_errno("%s", file);

      wd->tmpfst  = xasprintf("%s" DIR_SEP "temp.fst", tmpdir);
      wd->fst_ctx = fstWriterCreate(wd->tmpfst, 1);
   }
   else {
      wd->vcdfile = NULL;
      wd->tmpfst  = NULL;

      if (flush_interval >= 0.0) {
         // The writer works on a separate file until the simulation ends
         wd->final_file = xstrdup(file);
         char *running = xasprintf("%s.run", file);
         wd->fst_ctx = fstWriterCreate(running, 1);
         free(running);
      }
      else
         wd->fst_ctx = fstWriterCreate(file, 1);
   }

   if (wd->fst_ctx == NULL)
      fatal("fstWriterCreate failed");

   fstWriterSetFileType(wd->fst_ctx, FST_FT_VHDL);
   fstWriterSetTimescale(wd->fst_ctx, -15);
   fstWriterSetVersion(wd->fst_ctx, PACKAGE_STRING);
   fstWriterSetPackType(wd->fst_ctx, 0);
   fstWriterSetRepackOnClose(wd->fst_ctx, 1);
#if defined HAVE_PTHREAD && !defined __MINGW32__ && !defined __CYGWIN__
   // Blocks of value changes are compressed on a thread of their own unless
   // the file is read while the simulation runs
   fstWriterSetParallelMode(wd->fst_ctx, flush_interval < 0.0);
#endif

   if (gtkw_file != NULL) {
      wd->gtkw = xcalloc(sizeof(gtkw_writer_t));
      if ((wd->gtkw->file = fopen(gtkw_file, "w")) == NULL)
         fatal_errno("%s", gtkw_file);

      wd->gtkw->hier   = tb_new();
      wd->gtkw->colour = 3;
   }

   return wd;
}

static void fst_type_free(fst_type_t *ft)
{
   if (ft->owns_literals)
      free(ft->u.literals.strings);
   if (ft->owns_units) {
      for (unsigned i = 0; i < ft->nunits; i++)
         free(ft->u.units[i].name);
      free(ft->u.units);
   }
   free(ft);
}

void wave_dumper_free(wave_dumper_t *wd)
{
   if (wd->sampler != NULL && wd->model != NULL) {
      model_remove_sampler(wd->model, wd->sampler);
      wd->sampler = NULL;
   }

   for (unsigned i = 0; i < wd->mem_roots.count; i++) {
      fst_mem_node_free(&(wd->mem_roots.items[i]->root));
      free(wd->mem_roots.items[i]);
   }
   ACLEAR(wd->mem_roots);

   for (int i = 0; i < wd->dumped.count; i++) {
      free(wd->dumped.items[i]->shadow);
      if (wd->dumped.items[i]->own_type)
         free(wd->dumped.items[i]->type);
      free(wd->dumped.items[i]);
   }
   ACLEAR(wd->dumped);
   direct_free(wd);

   {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(wd->typecache, &it, &key, &value); ) {
         if (value != (void *)-1)
            fst_type_free(value);
      }
   }

   for (int i = 0; i < ARRAY_LEN(wd->datatypes); i++) {
      if (wd->datatypes[i] != NULL && wd->datatypes[i] != (void *)-1)
         fst_type_free(wd->datatypes[i]);
   }

   if (wd->vlog_data != NULL) {
      const void *key;
      void *value;
      for (hash_iter_t it = HASH_BEGIN;
           hash_iter(wd->vlog_data, &it, &key, &value); )
         hash_free(value);
      hash_free(wd->vlog_data);
   }
   free(wd->blocks);
   free(wd->scratch);

   for (unsigned i = 0; i < wd->tap_blocks.count; i++)
      free(wd->tap_blocks.items[i]);
   ACLEAR(wd->tap_blocks);
   ACLEAR(wd->taps);
   hash_free(wd->typecache);
   free(wd);
}

void wave_set_flush_interval(double seconds)
{
   flush_interval = seconds;
}

void wave_include_glob(const char *glob)
{
   APUSH(incl, ((glob_t){ .text = strdup(glob), .len = strlen(glob) }));
}

void wave_exclude_glob(const char *glob)
{
   APUSH(excl, ((glob_t){ .text = strdup(glob), .len = strlen(glob) }));
}

static void wave_process_file(const char *fname, bool include)
{
   FILE *f = fopen(fname, "r");
   if (f == NULL)
      return;

   notef("%s signals from %s", include ? "including" : "excluding", fname);

   char line[1024];
   while (!feof(f) && (fgets(line, sizeof(line), f) != NULL)) {
      // Erase comments
      bool comment = false;
      for (char *p = line; *p != '\0'; p++) {
         if (*p == '#')
            comment = true;
         if (comment || (*p == '\r') || (*p == '\n'))
            *p = '\0';
      }

      char glob[1024];
      if (sscanf(line, " %1023s ", glob) == 1) {
         if (include)
            wave_include_glob(glob);
         else
            wave_exclude_glob(glob);
      }
   }

   fclose(f);
}

void wave_include_file(const char *base)
{
   char *inclf LOCAL = xasprintf("%s.include", base);
   wave_process_file(inclf, true);

   char *exclf LOCAL = xasprintf("%s.exclude", base);
   wave_process_file(exclf, false);
}

void wave_glob_iter(wave_glob_fn_t fn, void *ctx)
{
   for (int i = 0; i < incl.count; i++)
      (*fn)(incl.items[i].text, true, ctx);
   for (int i = 0; i < excl.count; i++)
      (*fn)(excl.items[i].text, false, ctx);
}

static bool wave_should_dump(rt_scope_t *scope, ident_t id)
{
   if (excl.count == 0 && incl.count == 0)
      return true;

   LOCAL_TEXT_BUF tb = tb_new();
   get_path_name(scope, tb);
   tb_append(tb, ':');
   tb_istr(tb, id);
   tb_downcase(tb);

   ident_t name = ident_new(tb_get(tb));

   for (int i = 0; i < excl.count; i++) {
      if (ident_glob(name, excl.items[i].text, excl.items[i].len))
         return false;
   }

   for (int i = 0; i < incl.count; i++) {
      if (ident_glob(name, incl.items[i].text, incl.items[i].len))
         return true;
   }

   return (incl.count == 0);
}
