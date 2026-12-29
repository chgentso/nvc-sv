//
//  Copyright (C) 2022-2026  Nick Gasson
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
#include "cpustate.h"
#include "debug.h"
#include "diag.h"
#include "hash.h"
#include "ident.h"
#include "jit/jit-priv.h"
#include "rt/prof.h"
#include "svsim/svsim.h"
#include "tree.h"
#include "vlog/vlog-node.h"
#include "option.h"
#include "printf.h"
#include "thread.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <inttypes.h>
#include <signal.h>

#if defined __MINGW32__
#include <winnt.h>
#elif defined __APPLE__
#include <mach-o/loader.h>
#include <mach-o/reloc.h>
#include <mach-o/nlist.h>
#include <mach-o/stab.h>
#include <mach-o/arm64/reloc.h>
#include <mach-o/x86_64/reloc.h>
#else
#include <elf.h>
#endif

#ifdef HAVE_CAPSTONE
#include <capstone.h>
#endif

#ifndef R_AARCH64_MOVW_UABS_G0_NC
#define R_AARCH64_MOVW_UABS_G0_NC 264
#endif

#ifndef R_AARCH64_MOVW_UABS_G1_NC
#define R_AARCH64_MOVW_UABS_G1_NC 266
#endif

#ifndef R_AARCH64_MOVW_UABS_G2_NC
#define R_AARCH64_MOVW_UABS_G2_NC 268
#endif

#ifndef R_AARCH64_MOVW_UABS_G3
#define R_AARCH64_MOVW_UABS_G3 269
#endif

#ifndef R_AARCH64_ADR_PREL_PG_HI21
#define R_AARCH64_ADR_PREL_PG_HI21 275
#endif

#ifndef R_AARCH64_ADD_ABS_LO12_NC
#define R_AARCH64_ADD_ABS_LO12_NC 277
#endif

#ifndef R_AARCH64_LDST8_ABS_LO12_NC
#define R_AARCH64_LDST8_ABS_LO12_NC 278
#endif

#ifndef R_AARCH64_LDST16_ABS_LO12_NC
#define R_AARCH64_LDST16_ABS_LO12_NC 284
#endif

#ifndef R_AARCH64_LDST32_ABS_LO12_NC
#define R_AARCH64_LDST32_ABS_LO12_NC 285
#endif

#ifndef R_AARCH64_LDST64_ABS_LO12_NC
#define R_AARCH64_LDST64_ABS_LO12_NC 286
#endif

#ifndef R_AARCH64_LDST128_ABS_LO12_NC
#define R_AARCH64_LDST128_ABS_LO12_NC 299
#endif

#ifndef SHT_X86_64_UNWIND
#define SHT_X86_64_UNWIND 0x70000001
#endif

#ifndef R_PPC64_REL24
#define R_PPC64_REL24 10
#endif

#ifndef R_PPC64_REL32
#define R_PPC64_REL32 26
#endif

#ifndef R_PPC64_ADDR64
#define R_PPC64_ADDR64 38
#endif

#ifndef R_PPC64_TOC16_LO
#define R_PPC64_TOC16_LO 48
#endif

#ifndef R_PPC64_TOC16_HA
#define R_PPC64_TOC16_HA 50
#endif

#ifndef R_PPC64_TOC16_DS
#define R_PPC64_TOC16_DS 63
#endif

#ifndef R_PPC64_TOC16_LO_DS
#define R_PPC64_TOC16_LO_DS 64
#endif

#ifndef R_PPC64_REL16_LO
#define R_PPC64_REL16_LO 250
#endif

#ifndef R_PPC64_REL16_HA
#define R_PPC64_REL16_HA 252
#endif

#ifndef PPC64_LOCAL_ENTRY_OFFSET
#define PPC64_LOCAL_ENTRY_OFFSET(other) \
   (((1 << (((other) & 0xe0) >> 5)) >> 2) << 2)
#endif

#ifndef IMAGE_REL_ARM64_BRANCH26
#define IMAGE_REL_ARM64_BRANCH26 0x03
#endif

#ifndef IMAGE_REL_ARM64_ADDR32NB
#define IMAGE_REL_ARM64_ADDR32NB 0x02
#endif

#ifndef IMAGE_REL_ARM64_PAGEBASE_REL21
#define IMAGE_REL_ARM64_PAGEBASE_REL21 0x04
#endif

#ifndef IMAGE_REL_ARM64_PAGEOFFSET_12A
#define IMAGE_REL_ARM64_PAGEOFFSET_12A 0x06
#endif

#ifndef IMAGE_REL_ARM64_PAGEOFFSET_12L
#define IMAGE_REL_ARM64_PAGEOFFSET_12L 0x07
#endif

#define CODE_PAGE_ALIGN   4096
#define CODE_PAGE_SIZE    0x400000
#define THREAD_CACHE_SIZE 0x10000
#define CODE_BLOB_ALIGN   64
#define MIN_BLOB_SIZE     0x4000
#define CODE_MAX_HOLES    64
#define CODE_MIN_HOLE     0x1000

#define __IMM64(x) __IMM32(x), __IMM32((x) >> 32)
#define __IMM32(x) __IMM16(x), __IMM16((x) >> 16)
#define __IMM16(x) (x) & 0xff, ((x) >> 8) & 0xff

STATIC_ASSERT(MIN_BLOB_SIZE <= THREAD_CACHE_SIZE);
STATIC_ASSERT(MIN_BLOB_SIZE % CODE_BLOB_ALIGN == 0);
STATIC_ASSERT(CODE_PAGE_SIZE % THREAD_CACHE_SIZE == 0);

typedef struct _code_page code_page_t;

typedef struct {
   uintptr_t  addr;
   char      *text;
} code_comment_t;

typedef struct {
   unsigned        count;
   unsigned        max;
   code_comment_t *comments;
} code_debug_t;

typedef struct _code_span {
   code_cache_t *owner;
   code_span_t  *next;
   ident_t       name;
   uint8_t      *base;
   void         *entry;
   size_t        size;
#ifdef DEBUG
   code_debug_t  debug;
#endif
} code_span_t;

typedef struct _patch_list {
   patch_list_t    *next;
   uint8_t         *wptr;
   jit_label_t      label;
   code_patch_fn_t  fn;
} patch_list_t;

typedef struct _code_page {
   code_cache_t *owner;
   code_page_t  *next;
   uint8_t      *mem;
   size_t        size;
} code_page_t;

typedef struct {
   uint8_t *base;
   size_t   size;
} code_hole_t;

typedef struct _code_cache {
   nvc_lock_t   lock;
   code_cache_t *next_cache;
   code_page_t *pages;
   code_span_t *spans;
   code_span_t *freelist[MAX_THREADS];
   code_span_t *globalfree;
   code_hole_t  holes[CODE_MAX_HOLES];
   unsigned     nholes;
   shash_t     *symbols;
   FILE        *perfmap;
#ifdef HAVE_CAPSTONE
   csh          capstone;
#endif
#ifdef DEBUG
   size_t       used;
#endif
} code_cache_t;

static nvc_lock_t    all_caches_lock;
static code_cache_t *all_caches = NULL;

static prof_kind_t classify_jit_name(const char *name, jit_func_t *f,
                                     const char **file_out, unsigned *line_out)
{
   *file_out = NULL;
   *line_out = 0;

   const loc_t *loc = NULL;
   prof_kind_t kind = PROF_KIND_RUNTIME;
   bool have_obj_kind = false;

   if (f != NULL && f->object != NULL) {
      tree_t t = tree_from_object(f->object);
      if (t != NULL) {
         loc = tree_loc(t);
         const tree_kind_t tk = tree_kind(t);
         if (tk == T_VERILOG)
            kind = PROF_KIND_SV;
         else if (tk == T_PSL_DIRECT || tk == T_PSL_DECL)
            kind = PROF_KIND_SVA;
         else
            kind = PROF_KIND_VHDL;
         have_obj_kind = true;
      }
      else {
         vlog_node_t v = vlog_from_object(f->object);
         if (v != NULL) {
            loc = vlog_loc(v);
            kind = (vlog_kind(v) == V_ASSERT) ? PROF_KIND_SVA : PROF_KIND_SV;
            have_obj_kind = true;
         }
      }
   }

   if (loc != NULL && !loc_invalid_p(loc)) {
      *file_out = loc_file_str(loc);
      *line_out = loc->first_line;
   }

   if (f != NULL && f->is_svcore)
      return PROF_KIND_SVCORE;

   if (name != NULL) {
      if (strstr(name, ".$svsim_core_") != NULL
          || strstr(name, ".$svcore_") != NULL
          || strncmp(name, "$svcore_", 8) == 0)
         return PROF_KIND_SVCORE;
      if (strstr(name, ".$svsim_") != NULL)
         return PROF_KIND_SVSIM;
      if (strstr(name, ".$island_") != NULL
          || strstr(name, ".$vhdl_island_") != NULL)
         return PROF_KIND_ISLAND;
      if (strstr(name, ".$sva_") != NULL || strstr(name, "$sva") != NULL)
         return PROF_KIND_SVA;
   }

   if (have_obj_kind)
      return kind;

   if (name != NULL && strchr(name, '.') != NULL)
      return PROF_KIND_VHDL;

   return PROF_KIND_RUNTIME;
}

static void code_prof_register(code_span_t *span, jit_func_t *f)
{
   if (span == NULL || span->size == 0 || span->name == NULL)
      return;

   const char *name = istr(span->name);
   const char *file = NULL;
   unsigned line = 0;
   const prof_kind_t kind = classify_jit_name(name, f, &file, &line);

   rt_prof_register_code((uintptr_t)span->base,
                         (uintptr_t)(span->base + span->size),
                         name, file, line, kind);
}

void code_cache_prof_register_all(void)
{
   SCOPED_LOCK(all_caches_lock);

   for (code_cache_t *c = all_caches; c != NULL; c = c->next_cache) {
      SCOPED_LOCK(c->lock);
      for (code_span_t *s = c->spans; s != NULL; s = s->next) {
         if (s->name != NULL && s->size > 0)
            code_prof_register(s, NULL);
      }
   }
}

static void code_disassemble(code_span_t *span, uintptr_t mark,
                             struct cpu_state *cpu);

static void code_cache_unwinder(uintptr_t addr, debug_frame_t *frame,
                                void *context)
{
   code_cache_t *code = context;

   const uint8_t *pc = (uint8_t *)addr;
   for (code_span_t *span = load_acquire(&code->spans); span; span = span->next) {
      if (pc >= span->base && pc < span->base + span->size) {
         frame->kind = FRAME_VHDL;
         frame->disp = pc - span->base;
         frame->symbol = istr(span->name);
      }
   }
}

static void code_fault_handler(int sig, void *addr, struct cpu_state *cpu,
                               void *context)
{
   code_page_t *page = context;

   const uint8_t *pc = (uint8_t *)cpu->pc;
   if (pc < page->mem || pc > page->mem + page->size)
      return;

   uintptr_t mark = cpu->pc;
#ifndef __MINGW32__
   if (sig == SIGTRAP)
      mark--;   // Point to faulting instruction
#endif

   for (code_span_t *span = load_acquire(&page->owner->spans); span;
        span = span->next) {
      if (pc >= span->base && pc < span->base + span->size && span->name)
         code_disassemble(span, mark, cpu);
   }
}

#ifdef DEBUG
static bool code_cache_contains(code_cache_t *code, uint8_t *base, size_t size)
{
   assert_lock_held(&code->lock);

   for (code_page_t *p = code->pages; p; p = p->next) {
      if (base >= p->mem && base + size <= p->mem + p->size)
         return true;
   }

   return false;
}
#endif

static code_span_t *code_span_new_locked(code_cache_t *code, ident_t name,
                                         uint8_t *base, size_t size,
                                         bool publish)
{
   assert_lock_held(&code->lock);

   assert(code_cache_contains(code, base, size));

   code_span_t *span = xcalloc(sizeof(code_span_t));
   span->name  = name;
   span->base  = base;
   span->entry = base;
   span->size  = size;
   span->owner = code;

   if (publish) {
      span->next = code->spans;
      store_release(&code->spans, span);
   }
   return span;
}

static void code_page_new(code_cache_t *code, size_t min_size)
{
   assert_lock_held(&code->lock);

   const size_t pagesz = ALIGN_UP(MAX(min_size, CODE_PAGE_SIZE),
                                  CODE_PAGE_ALIGN);

   code_page_t *page = xcalloc(sizeof(code_page_t));
   page->owner = code;
   page->next  = code->pages;
   page->mem   = map_jit_pages(CODE_PAGE_ALIGN, pagesz);
   page->size  = pagesz;

   add_fault_handler(code_fault_handler, page);
   debug_add_unwinder(page->mem, pagesz, code_cache_unwinder, code);

   code->pages = page;

   code_span_t *span = xcalloc(sizeof(code_span_t));
   span->next  = code->spans;
   span->base  = page->mem;
   span->size  = pagesz;
   span->owner = code;

   code->globalfree = span;
   store_release(&code->spans, span);
}

code_cache_t *code_cache_new(void)
{
   code_cache_t *code = xcalloc(sizeof(code_cache_t));

   {
      SCOPED_LOCK(code->lock);
      code_page_new(code, CODE_PAGE_SIZE);
   }

   {
      SCOPED_LOCK(all_caches_lock);
      code->next_cache = all_caches;
      all_caches = code;
   }

#ifdef HAVE_CAPSTONE
#if defined ARCH_X86_64
   if (cs_open(CS_ARCH_X86, CS_MODE_64, &(code->capstone)) != CS_ERR_OK)
      fatal_trace("failed to init capstone for x86_64");
#elif defined ARCH_ARM64
   if (cs_open(CS_ARCH_ARM64, CS_MODE_ARM, &(code->capstone)) != CS_ERR_OK)
      fatal_trace("failed to init capstone for Arm64");
#elif defined ARCH_PPC64 && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
   if (cs_open(CS_ARCH_PPC, CS_MODE_64 | CS_MODE_BIG_ENDIAN,
               &(code->capstone)) != CS_ERR_OK)
      fatal_trace("failed to init capstone for PowerPC64");
#elif defined ARCH_PPC64
   if (cs_open(CS_ARCH_PPC, CS_MODE_64 | CS_MODE_LITTLE_ENDIAN,
               &(code->capstone)) != CS_ERR_OK)
      fatal_trace("failed to init capstone for PowerPC64");
#else
#error Cannot configure capstone for this architecture
#endif

   if (cs_option(code->capstone, CS_OPT_DETAIL, 1) != CS_ERR_OK)
      fatal_trace("failed to set capstone detailed mode");
#endif

   shash_t *s = shash_new(32);

   extern void __nvc_putpriv(jit_handle_t, void *);
   extern void __nvc_test_event(jit_anchor_t *, jit_scalar_t *, tlab_t *);
   extern void __nvc_last_event(jit_anchor_t *, jit_scalar_t *, tlab_t *);

   shash_put(s, "nvc.sched_waveform", &fast_sched_waveform);
   shash_put(s, "nvc.sched_waveform_s0", &fast_sched_waveform_s0);
   shash_put(s, "nvc.sched_waveform_0", &fast_sched_waveform_0);
   shash_put(s, "nvc.sched_process", &fast_sched_process);
   shash_put(s, "nvc.test_event", &__nvc_test_event);
   shash_put(s, "nvc.last_event", &__nvc_last_event);
   shash_put(s, "nvc.mspace_alloc", &__nvc_mspace_alloc);
   shash_put(s, "nvc.putpriv", &__nvc_putpriv);
   shash_put(s, "nvc.do_exit", &__nvc_do_exit);
   shash_put(s, "nvc.pack", &__nvc_pack);
   shash_put(s, "nvc.unpack", &__nvc_unpack);
   shash_put(s, "nvc.vec4op", &__nvc_vec4op);
   jit_intrin_bind_direct(s);
   shash_put(s, "nvc.svsim_mark", &x_svsim_mark);
   shash_put(s, "nvc.drive_signal", &fast_drive_signal);
   shash_put(s, "nvc.sched_event", &fast_sched_event);
   shash_put(s, "nvc.sched_active", &fast_sched_active);
   shash_put(s, "nvc.clear_event", &fast_clear_event);
   shash_put(s, "nvc.enable_trigger", &fast_enable_trigger);
   shash_put(s, "nvc.disable_trigger", &fast_disable_trigger);
   shash_put(s, "nvc.deposit_signal", &fast_deposit_signal);
   shash_put(s, "nvc.sched_deposit", &fast_sched_deposit);
   shash_put(s, "nvc.put_driver", &fast_put_driver);
   shash_put(s, "nvc.deposit_packed", &fast_deposit_packed);
   shash_put(s, "nvc.sched_deposit_packed", &fast_sched_deposit_packed);
   shash_put(s, "nvc.put_driver_packed", &fast_put_driver_packed);
   shash_put(s, "nvc.sched_inactive", &fast_sched_inactive);
   shash_put(s, "nvc.length_fail", &fast_length_fail);
   shash_put(s, "nvc.index_fail", &fast_index_fail);
   shash_put(s, "memmove", &memmove);
   shash_put(s, "memcpy", &memcpy);
   shash_put(s, "memset", &memset);
   shash_put(s, "pow", &pow);
   shash_put(s, "ldexp", &ldexp);
   shash_put(s, "exp2", &exp2);

#if defined __APPLE__ && defined ARCH_ARM64
   shash_put(s, "bzero", &bzero);
#elif defined __APPLE__ && defined ARCH_X86_64
   shash_put(s, "__bzero", &bzero);
#elif defined __MINGW32__ && defined ARCH_X86_64
   extern void ___chkstk_ms(void);
   shash_put(s, "___chkstk_ms", &___chkstk_ms);
#endif

   store_release(&code->symbols, s);

   return code;
}

void code_cache_free(code_cache_t *code)
{
   {
      SCOPED_LOCK(code->lock);

      for (code_page_t *it = code->pages, *tmp; it; it = tmp) {
         debug_remove_unwinder(it->mem);
         remove_fault_handler(code_fault_handler, it);

         nvc_munmap(it->mem, it->size);

         tmp = it->next;
         free(it);
      }

      for (code_span_t *it = code->spans, *tmp; it; it = tmp) {
         tmp = it->next;
#ifdef DEBUG
         for (unsigned i = 0; i < it->debug.count; i++)
            free(it->debug.comments[i].text);
         free(it->debug.comments);
#endif
         free(it);
      }

      if (code->perfmap != NULL) {
         fclose(code->perfmap);
         code->perfmap = NULL;
      }

#ifdef HAVE_CAPSTONE
      cs_close(&(code->capstone));
#endif

#ifdef DEBUG
      // Whether the asynchronous compiler ran, and so how much code was
      // generated, depends on timing: not part of normal output
      if (code->used > 0 && (opt_get_verbose(OPT_JIT_VERBOSE, NULL)
                             || opt_get_int(OPT_RT_STATS)))
         debugf("JIT code footprint: %zu bytes", code->used);
#endif

      shash_free(code->symbols);
   }

   {
      SCOPED_LOCK(all_caches_lock);
      for (code_cache_t **p = &all_caches; *p != NULL; p = &(*p)->next_cache) {
         if (*p == code) {
            *p = code->next_cache;
            break;
         }
      }
   }

   free(code);
}

#ifdef HAVE_CAPSTONE
static int code_print_spaces(int col, int tab)
{
   for (; col < tab; col++)
      fputc(' ', stdout);
   return col;
}
#endif

#if defined DEBUG && HAVE_CAPSTONE
static int code_comment_compare(const void *a, const void *b)
{
   const code_comment_t *ca = a;
   const code_comment_t *cb = b;

   if (ca->addr < cb->addr)
      return -1;
   else if (ca->addr > cb->addr)
      return 1;
   else
      return 0;
}
#endif

static void code_disassemble(code_span_t *span, uintptr_t mark,
                             struct cpu_state *cpu)
{
   SCOPED_LOCK(span->owner->lock);

   printf("--");

   const int namelen = ident_len(span->name);
   for (int i = 0; i < 72 - namelen; i++)
      fputc('-', stdout);

   printf(" %s ----\n", istr(span->name));

#ifdef HAVE_CAPSTONE
   cs_insn *insn = cs_malloc(span->owner->capstone);

#ifdef DEBUG
   qsort(span->debug.comments, span->debug.count, sizeof(code_comment_t),
         code_comment_compare);
   code_comment_t *comment = span->debug.comments;
#endif

   const uint8_t *const eptr = span->base + span->size;
   for (const uint8_t *ptr = span->base; ptr < eptr; ) {
      uint64_t address = (uint64_t)ptr;

#ifdef DEBUG
      for (; comment < span->debug.comments + span->debug.count
              && comment->addr <= address; comment++)
         printf("%30s;; %s\n", "", comment->text);
#endif

      int zeros = 0;
      for (const uint8_t *zp = ptr; zp < eptr && *zp == 0; zp++, zeros++);

      if (zeros > 8 || zeros == eptr - ptr) {
         printf("%30s;; skipping %d zero bytes\n", "", zeros);
         ptr += zeros;
         continue;
      }

      size_t size = eptr - ptr;
      int col = 0;
      if (cs_disasm_iter(span->owner->capstone, &ptr, &size, &address, insn)) {
         char hex1[33], *p = hex1;
         for (size_t k = 0; k < insn->size; k++)
            p += checked_sprintf(p, hex1 + sizeof(hex1) - p, "%02x",
                                 insn->bytes[k]);

         col = printf("%-12" PRIx64 " %-16.16s %s %s", insn->address,
                          hex1, insn->mnemonic, insn->op_str);

#ifdef ARCH_X86_64
         if (strcmp(insn->mnemonic, "movabs") == 0) {
            const cs_x86_op *src = &(insn->detail->x86.operands[1]);
            if (src->type == X86_OP_IMM) {
               const char *sym = debug_symbol_name((void *)src->imm);
               if (sym != NULL) {
                  col = code_print_spaces(col, 60);
                  col += printf(" ; %s", sym);
               }
            }
         }
#endif

         if (strlen(hex1) > 16)
            col = printf("\n%15s -%-16s", "", hex1 + 16) - 1;
      }
      else {
#if defined ARCH_ARM64 || defined ARCH_PPC64
         col = printf("%-12" PRIx64 " %-16.08x %s 0x%08x", (uint64_t)ptr,
                      *(uint32_t *)ptr, ".word", *(uint32_t *)ptr);
         ptr += 4;
#else
         col = printf("%-12" PRIx64 " %-16.02x %s 0x%02x", (uint64_t)ptr,
                      *ptr, ".byte", *ptr);
         ptr++;
#endif
      }

      if (mark != 0 && (ptr >= eptr || address > mark)) {
         col = code_print_spaces(col, 66);
         printf("<=============\n");
         if (cpu != NULL) {
#ifdef ARCH_X86_64
            const char *names[] = {
               "RAX", "RCX", "RDX", "RBX", "RSP", "RBP", "RSI", "RDI",
               "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15"
            };
            for (int i = 0; i < ARRAY_LEN(names); i++)
               printf("\t%s\t%"PRIxPTR"\n", names[i], cpu->regs[i]);
#else
            for (int i = 0; i < 32; i++)
               printf("\tR%d\t%"PRIxPTR"\n", i, cpu->regs[i]);
#endif
         }
         mark = 0;
      }
      else
         printf("\n");
   }

   cs_free(insn, 1);
#else
   jit_hexdump(span->base, span->size, 16, (void *)mark, "");
#endif

   for (int i = 0; i < 80; i++)
      fputc('-', stdout);
   printf("\n");
   fflush(stdout);
}

static void code_write_perf_map(code_span_t *span)
{
   SCOPED_LOCK(span->owner->lock);

   if (span->owner->perfmap == NULL) {
      char *fname LOCAL = xasprintf("/tmp/perf-%d.map", getpid());
      if ((span->owner->perfmap = fopen(fname, "w")) == NULL) {
         warnf("cannot create %s: %s", fname, strerror(errno));
         opt_set_int(OPT_PERF_MAP, 0);
         return;
      }
      else
         debugf("writing perf map to %s", fname);
   }

   fprintf(span->owner->perfmap, "%p 0x%zx %s\n", span->base, span->size,
           istr(span->name));
   fflush(span->owner->perfmap);
}

static void code_hole_put_locked(code_cache_t *code, uint8_t *base, size_t size)
{
   assert_lock_held(&code->lock);
   assert(((uintptr_t)base & (CODE_BLOB_ALIGN - 1)) == 0);

   if (size < CODE_MIN_HOLE)
      return;

   if (code->nholes < CODE_MAX_HOLES) {
      code->holes[code->nholes++] = (code_hole_t){ base, size };
      return;
   }

   unsigned min_i = 0;
   for (unsigned i = 1; i < CODE_MAX_HOLES; i++) {
      if (code->holes[i].size < code->holes[min_i].size)
         min_i = i;
   }
   if (size > code->holes[min_i].size)
      code->holes[min_i] = (code_hole_t){ base, size };
}

static bool code_hole_take_locked(code_cache_t *code, size_t reqsz,
                                  uint8_t **base_out, size_t *size_out)
{
   assert_lock_held(&code->lock);

   int best = -1;
   for (unsigned i = 0; i < code->nholes; i++) {
      if (code->holes[i].size >= reqsz
          && (best < 0 || code->holes[i].size < code->holes[best].size))
         best = (int)i;
   }
   if (best < 0)
      return false;

   *base_out = code->holes[best].base;
   *size_out = code->holes[best].size;
   code->holes[best] = code->holes[--code->nholes];
   return true;
}

code_blob_t *code_blob_new(code_cache_t *code, ident_t name, size_t hint)
{
   const int tid = thread_id();
   const size_t reqsz = hint ?: MIN_BLOB_SIZE;

   code_span_t *span;
   {
      SCOPED_LOCK(code->lock);

      code_span_t *free = code->freelist[tid];
      if (free == NULL) {
         free = code_span_new_locked(code, NULL, code->pages->mem, 0, true);
         code->freelist[tid] = free;
      }

      if (free->size < reqsz) {
         uint8_t *old_base = free->base;
         const size_t old_size = free->size;
         free->size = 0;

         uint8_t *hbase = NULL;
         size_t hsize = 0;
         if (code_hole_take_locked(code, reqsz, &hbase, &hsize)) {
            code_hole_put_locked(code, old_base, old_size);
            free->base = hbase;
            free->size = hsize;
         }
         else {
            code_hole_put_locked(code, old_base, old_size);
#ifdef DEBUG
            if (old_size > 0 && old_size < CODE_MIN_HOLE)
               debugf("thread %d needs new code cache from global free list "
                      "(requested %zu bytes, wasted %zu bytes)",
                      tid, reqsz, old_size);
#endif

            const size_t chunksz = MAX(reqsz, THREAD_CACHE_SIZE);
            const size_t alignedsz = ALIGN_UP(chunksz, CODE_BLOB_ALIGN);

            if (alignedsz > code->globalfree->size) {
               if (code->globalfree->size >= CODE_MIN_HOLE) {
                  uint8_t *gbase = ALIGN_UP(code->globalfree->base,
                                            CODE_BLOB_ALIGN);
                  uint8_t *gend = code->globalfree->base + code->globalfree->size;
                  if (gend > gbase)
                     code_hole_put_locked(code, gbase, (size_t)(gend - gbase));
               }
               code->globalfree->size = 0;
               DEBUG_ONLY(debugf("requesting new %zu byte code page",
                                 MAX(alignedsz, (size_t)CODE_PAGE_SIZE)));
               code_page_new(code, alignedsz);
               assert(code->globalfree->size >= alignedsz);
            }

            const size_t take = MIN(code->globalfree->size, alignedsz);

            free->size = take;
            free->base = code->globalfree->base;

            code->globalfree->base += take;
            code->globalfree->size -= take;
         }
      }

      assert(reqsz <= free->size);
      assert(((uintptr_t)free->base & (CODE_BLOB_ALIGN - 1)) == 0);

      span = code_span_new_locked(code, name, free->base, free->size, false);

      free->base += span->size;
      free->size -= span->size;
   }

   code_blob_t *blob = xcalloc(sizeof(code_blob_t));
   blob->span = span;
   blob->wptr = span->base;

   thread_wx_mode(WX_WRITE);

   return blob;
}

void code_blob_finalise_raw(code_blob_t *blob, void **entry)
{
   code_span_t *span = blob->span;
   code_cache_t *code = span->owner;
   uint8_t *wptr = blob->wptr;
   const size_t span_size = wptr - span->base;

   ihash_free(blob->labels);
   blob->labels = NULL;

   if (unlikely(blob->patches != NULL))
      fatal_trace("not all labels in %s were patched", istr(span->name));

   const int tid = thread_id();
   {
      SCOPED_LOCK(code->lock);

      code_span_t *freespan = code->freelist[tid];
      assert(freespan != NULL && freespan->size == 0);

      if (unlikely(blob->overflow)) {
         // Return all the memory; span was not published to code->spans
         freespan->size = freespan->base - span->base;
         freespan->base = span->base;
         free(span);
         free(blob);
         thread_wx_mode(WX_EXECUTE);
         return;
      }

      if (span_size == 0)
         fatal_trace("code span %s is empty", istr(span->name));

      span->size = span_size;
      span->next = code->spans;
      store_release(&code->spans, span);

      uint8_t *aligned = ALIGN_UP(wptr, CODE_BLOB_ALIGN);
      freespan->size = freespan->base - aligned;
      freespan->base = aligned;
   }

   if (opt_get_verbose(OPT_ASM_VERBOSE, istr(span->name))) {
      nvc_printf("\n$bold$$blue$");
      code_disassemble(span, 0, NULL);
      nvc_printf("$$\n");
   }

   __builtin___clear_cache((char *)span->base, (char *)wptr);

   thread_wx_mode(WX_EXECUTE);

   store_release(entry, span->entry);

   DEBUG_ONLY(relaxed_add(&code->used, span_size));

   if (unlikely(rt_prof_active()))
      code_prof_register(span, blob->func);

   free(blob);

   if (opt_get_int(OPT_PERF_MAP))
      code_write_perf_map(span);
}

void code_blob_finalise(code_blob_t *blob, jit_entry_fn_t *entry)
{
   void *raw = NULL;
   code_blob_finalise_raw(blob, &raw);
   if (raw != NULL)
      store_release(entry, (jit_entry_fn_t)raw);
}

__attribute__((cold, noinline))
static void code_blob_overflow(code_blob_t *blob)
{
   warnf("JIT code buffer for %s too small", istr(blob->span->name));
   for (patch_list_t *it = blob->patches, *tmp; it; it = tmp) {
      tmp = it->next;
      free(it);
   }
   blob->patches = NULL;
   blob->overflow = true;
}

void code_blob_emit(code_blob_t *blob, const uint8_t *bytes, size_t len)
{
   if (unlikely(blob->overflow))
      return;
   else if (unlikely(blob->wptr + len > blob->span->base + blob->span->size)) {
      code_blob_overflow(blob);
      return;
   }

   memcpy(blob->wptr, bytes, len);
   blob->wptr += len;
}

void code_blob_align(code_blob_t *blob, unsigned align)
{
#ifdef ARCH_X86_64
   const uint8_t pad[] = { 0x90 };
#else
   const uint8_t pad[] = { 0x00 };
#endif

   assert(is_power_of_2(align));
   assert(align % ARRAY_LEN(pad) == 0);

   while (((uintptr_t)blob->wptr & (align - 1)) && !blob->overflow)
      code_blob_emit(blob, pad, ARRAY_LEN(pad));
}

void code_blob_mark(code_blob_t *blob, jit_label_t label)
{
   if (unlikely(blob->overflow))
      return;
   else if (blob->labels == NULL)
      blob->labels = ihash_new(256);

   ihash_put(blob->labels, label, blob->wptr);

   for (patch_list_t **p = &(blob->patches); *p; ) {
      if ((*p)->label == label) {
         patch_list_t *next = (*p)->next;
         (*(*p)->fn)(blob, label, (*p)->wptr, blob->wptr);
         free(*p);
         *p = next;
      }
      else
         p = &((*p)->next);
   }
}

void code_blob_patch(code_blob_t *blob, jit_label_t label, code_patch_fn_t fn)
{
   void *ptr = NULL;
   if (unlikely(blob->overflow))
      return;
   else if (blob->labels != NULL && (ptr = ihash_get(blob->labels, label)))
      (*fn)(blob, label, blob->wptr, ptr);
   else {
      patch_list_t *new = xmalloc(sizeof(patch_list_t));
      new->next  = blob->patches;
      new->fn    = fn;
      new->label = label;
      new->wptr  = blob->wptr;

      blob->patches = new;
   }
}

#ifdef DEBUG
static void code_blob_print_value(text_buf_t *tb, jit_value_t value)
{
   switch (value.kind) {
   case JIT_VALUE_REG:
      tb_printf(tb, "R%d", value.reg);
      break;
   case JIT_VALUE_INT64:
      if (value.int64 < 4096)
         tb_printf(tb, "#%"PRIi64, value.int64);
      else
         tb_printf(tb, "#0x%"PRIx64, value.int64);
      break;
   case JIT_VALUE_DOUBLE:
      tb_printf(tb, "%%%g", value.dval);
      break;
   case JIT_ADDR_CPOOL:
      tb_printf(tb, "[CP+%"PRIi64"]", value.int64);
      break;
   case JIT_ADDR_REG:
      tb_printf(tb, "[R%d", value.reg);
      if (value.disp != 0)
         tb_printf(tb, "+%d", value.disp);
      tb_cat(tb, "]");
      break;
   case JIT_ADDR_ABS:
      tb_printf(tb, "[#%016"PRIx64"]", value.int64);
      break;
   case JIT_VALUE_LABEL:
      tb_printf(tb, "%d", value.label);
      break;
   case JIT_VALUE_HANDLE:
      tb_printf(tb, "<%d>", value.handle);
      break;
   case JIT_VALUE_EXIT:
      tb_printf(tb, "%s", jit_exit_name(value.exit));
      break;
   case JIT_VALUE_LOC:
      tb_printf(tb, "<%s:%d>", loc_file_str(&value.loc), value.loc.first_line);
      break;
   case JIT_VALUE_LOCUS:
      tb_printf(tb, "%p", value.locus);
      break;
   case JIT_VALUE_VPOS:
      tb_printf(tb, "%u:%u", value.vpos.block, value.vpos.op);
      break;
   default:
      tb_cat(tb, "???");
   }
}

static void code_blob_add_comment(code_blob_t *blob, uintptr_t addr, char *text)
{
   code_debug_t *dbg = &(blob->span->debug);

   if (dbg->count == dbg->max) {
      dbg->max = MAX(128, dbg->max * 2);
      dbg->comments = xrealloc_array(dbg->comments, dbg->max,
                                     sizeof(code_comment_t));
   }

   dbg->comments[dbg->count].addr = addr;
   dbg->comments[dbg->count].text = text;
   dbg->count++;
}

void code_blob_print_ir(code_blob_t *blob, jit_ir_t *ir)
{
   LOCAL_TEXT_BUF tb = tb_new();
   tb_printf(tb, "%s%s", jit_op_name(ir->op), jit_cc_name(ir->cc));

   if (ir->size != JIT_SZ_UNSPEC)
      tb_printf(tb, ".%d", 1 << (3 + ir->size));

   tb_printf(tb, "%*.s", (int)MAX(0, 10 - tb_len(tb)), "");

   if (ir->result != JIT_REG_INVALID)
      tb_printf(tb, "R%d", ir->result);

   if (ir->arg1.kind != JIT_VALUE_INVALID) {
      if (ir->result != JIT_REG_INVALID)
         tb_cat(tb, ", ");
      code_blob_print_value(tb, ir->arg1);
   }

   if (ir->arg2.kind != JIT_VALUE_INVALID) {
      tb_cat(tb, ", ");
      code_blob_print_value(tb, ir->arg2);
   }

   code_blob_add_comment(blob, (uintptr_t)blob->wptr, tb_claim(tb));
}

void code_blob_printf(code_blob_t *blob, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);

   char *text = xvasprintf(fmt, ap);
   code_blob_add_comment(blob, (uintptr_t)blob->wptr, text);

   va_end(ap);
}

__attribute__((format(printf, 3, 4)))
static void debug_reloc(code_blob_t *blob, void *patch, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);

   char *text = xvasprintf(fmt, ap);
   code_blob_add_comment(blob, (uintptr_t)patch, text);

   va_end(ap);
}
#else
#define debug_reloc(...)
#endif   // DEBUG

#ifdef ARCH_ARM64
static unsigned arm64_ldst_scale(uint32_t insn)
{
   if ((insn & 0x04800000u) == 0x04800000u)
      return 4u;   // 128-bit SIMD&FP (Q register)
   return (insn >> 30) & 3u;
}

static void arm64_patch_page_offset21(code_blob_t *blob, uint32_t *patch,
                                      void *ptr)
{
   const uintptr_t target = (uintptr_t)ptr;
   switch ((*patch >> 23) & 0x7f) {
   case 0b1111010:   // LDR/STR (immediate, SIMD&FP B/H/S/D)
   case 0b1111011:   // LDR/STR (immediate, SIMD&FP Q)
   case 0b1110010:   // LDR/STR (immediate, unsigned)
   case 0b1110011:   // LDRSB/LDRSH/LDRSW (immediate, unsigned)
      {
         const unsigned scale = arm64_ldst_scale(*patch);
         assert((target & ((1u << scale) - 1u)) == 0);
         *patch &= ~(0xfffu << 10);
         *patch |= (uint32_t)(((target & 0xfffu) >> scale) << 10);
      }
      break;
   case 0b0100010:   // ADD (immediate)
      *patch &= ~(0xfffu << 10);
      *patch |= (uint32_t)((target & 0xfffu) << 10);
      break;
   default:
      blob->span->size = blob->wptr - blob->span->base;
      code_disassemble(blob->span, (uintptr_t)patch, NULL);
      fatal_trace("cannot patch instruction");
   }
}

static void arm64_patch_page_base_rel21(uint32_t *patch, void *ptr)
{
   const intptr_t dst_page = (intptr_t)ptr & ~UINT64_C(0xfff);
   const intptr_t src_page = (intptr_t)patch & ~UINT64_C(0xfff);
   const intptr_t upper21 = (dst_page - src_page) >> 12;
   assert(upper21 >= -(1 << 20) && upper21 < (1 << 20));
   *patch &= ~((0x3 << 29) | (0x7ffff << 5));
   *patch |= (upper21 & 3) << 29;
   *patch |= ((upper21 >> 2) & 0x7ffff) << 5;
}
#endif

static void *code_emit_trampoline(code_blob_t *blob, void *dest)
{
#if defined ARCH_X86_64
   // Indirect jump through inline 64-bit pointer: clobbers no registers
   // (required for Win64 ___chkstk_ms which passes size in RAX, and SysV varargs)
   const uint8_t veneer[] = {
      0xff, 0x25, 0x00, 0x00, 0x00, 0x00,    // JMP QWORD PTR [RIP+0]
      __IMM64((uintptr_t)dest)
   };
#elif defined ARCH_ARM64
   const uint8_t veneer[] = {
      0x50, 0x00, 0x00, 0x58,   // LDR X16, [PC+8]
      0x00, 0x02, 0x1f, 0xd6,   // BR X16
      __IMM64((uintptr_t)dest)
   };
#elif defined ARCH_PPC64
   // ELFv2 call stub: save the caller's TOC pointer then jump to the
   // destination with R12 set to its global entry point
   const uint64_t addr = (uintptr_t)dest;
   const uint32_t veneer[] = {
      0xf8410018,                              // STD R2, 24(R1)
      0x3d800000 | ((addr >> 48) & 0xffff),    // LIS R12, addr@highest
      0x618c0000 | ((addr >> 32) & 0xffff),    // ORI R12, R12, addr@higher
      0x798c07c6,                              // SLDI R12, R12, 32
      0x658c0000 | ((addr >> 16) & 0xffff),    // ORIS R12, R12, addr@h
      0x618c0000 | (addr & 0xffff),            // ORI R12, R12, addr@l
      0x7d8903a6,                              // MTCTR R12
      0x4e800420,                              // BCTR
   };
#else
   should_not_reach_here();
#endif

#ifdef ARCH_ARM64
   const uint8_t *p = blob->veneers;
   while (p + sizeof(veneer) <= blob->wptr) {
      void *prev = memmem(p, blob->wptr - p, veneer, sizeof(veneer));
      if (prev == NULL)
         break;
      if (((uintptr_t)prev & 7) == 0)
         return prev;
      p = (const uint8_t *)prev + 1;
   }

   code_blob_align(blob, 8);
   if (blob->overflow)
      return NULL;

   DEBUG_ONLY(code_blob_printf(blob, "Trampoline for %p", dest));

   void *addr = blob->wptr;
   code_blob_emit(blob, (const uint8_t *)veneer, sizeof(veneer));
   return addr;
#else
   void *prev = memmem(blob->veneers, blob->wptr - blob->veneers,
                       veneer, sizeof(veneer));
   if (prev != NULL)
      return prev;
   else {
      DEBUG_ONLY(code_blob_printf(blob, "Trampoline for %p", dest));

      void *addr = blob->wptr;
      code_blob_emit(blob, (const uint8_t *)veneer, sizeof(veneer));
      return addr;
   }
#endif
}

#if !defined __MINGW32__ && !defined __APPLE__
static void *code_emit_got(code_blob_t *blob, void *dest)
{
   const uint8_t data[] = { __IMM64((uintptr_t)dest) };

#ifdef ARCH_ARM64
   const uint8_t *p = blob->veneers;
   while (p + ARRAY_LEN(data) <= blob->wptr) {
      void *prev = memmem(p, blob->wptr - p, data, ARRAY_LEN(data));
      if (prev == NULL)
         break;
      if (((uintptr_t)prev & 7) == 0)
         return prev;
      p = (const uint8_t *)prev + 1;
   }

   code_blob_align(blob, 8);
   if (blob->overflow)
      return NULL;

   DEBUG_ONLY(code_blob_printf(blob, "GOT entry for %p", dest));

   void *addr = blob->wptr;
   code_blob_emit(blob, data, ARRAY_LEN(data));
   return addr;
#else
   void *prev = memmem(blob->veneers, blob->wptr - blob->veneers,
                       data, ARRAY_LEN(data));
   if (prev != NULL)
      return prev;
   else {
      DEBUG_ONLY(code_blob_printf(blob, "GOT entry for %p", dest));

      void *addr = blob->wptr;
      code_blob_emit(blob, data, ARRAY_LEN(data));
      return addr;
   }
#endif
}
#endif

#if defined ARCH_X86_64 && !defined __APPLE__
static bool code_is_x86_branch(const void *sec_base, const void *patch)
{
   const uint8_t *base = sec_base;
   const uint8_t *p = patch;
   if (p > base) {
      const uint8_t op = p[-1];
      if (op == 0xe8 || op == 0xe9)   // call rel32 / jmp rel32
         return true;
      if (p - base >= 2 && p[-2] == 0x0f && (op & 0xf0) == 0x80)   // jcc rel32
         return true;
   }
   return false;
}
#endif

#if defined __MINGW32__
static void code_load_pe(code_blob_t *blob, const void *data, size_t size)
{
   const IMAGE_FILE_HEADER *imghdr = data;

   switch (imghdr->Machine) {
   case IMAGE_FILE_MACHINE_AMD64:
   case IMAGE_FILE_MACHINE_ARM64:
      break;
   default:
      fatal_trace("unknown target machine %x", imghdr->Machine);
   }

   const IMAGE_SYMBOL *symtab = data + imghdr->PointerToSymbolTable;
   const char *strtab = data + imghdr->PointerToSymbolTable
      + imghdr->NumberOfSymbols * sizeof(IMAGE_SYMBOL);

   const IMAGE_SECTION_HEADER *sections =
      data + IMAGE_SIZEOF_FILE_HEADER + imghdr->SizeOfOptionalHeader;

   void **load_addr LOCAL =
      xmalloc_array(imghdr->NumberOfSections, sizeof(void *));

   for (int i = 0; i < imghdr->NumberOfSections; i++) {
      if ((sections[i].Characteristics & IMAGE_SCN_CNT_CODE)
          || (sections[i].Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA)) {
         const int align = sections[i].Characteristics & IMAGE_SCN_ALIGN_MASK;
         code_blob_align(blob, 1 << ((align >> 20) - 1));
         load_addr[i] = blob->wptr;
         code_blob_emit(blob, data + sections[i].PointerToRawData,
                        sections[i].SizeOfRawData);
      }
      else if ((sections[i].Characteristics & IMAGE_SCN_CNT_UNINITIALIZED_DATA)
               && sections[i].Misc.VirtualSize > 0)
         fatal_trace("non-empty BSS not supported");
   }

#ifdef ARCH_ARM64
   code_blob_align(blob, 8);
#endif

   if (blob->overflow)
      return;   // Relocations might point outside of code span

   blob->veneers = blob->wptr;

   shash_t *external = load_acquire(&blob->span->owner->symbols);

   for (int i = 0; i < imghdr->NumberOfSections; i++) {
      const IMAGE_RELOCATION *relocs = data + sections[i].PointerToRelocations;
      for (int j = 0; j < sections[i].NumberOfRelocations; j++) {
         const char *name = NULL;
         char tmp[9];

         assert(relocs[j].SymbolTableIndex < imghdr->NumberOfSymbols);
         const IMAGE_SYMBOL *sym = symtab + relocs[j].SymbolTableIndex;

         if (sym->N.Name.Short) {
            memcpy(tmp, sym->N.ShortName, 8);
            tmp[8] = '\0';
            name = tmp;
         }
         else
            name = strtab + sym->N.Name.Long;

         void *ptr = NULL;
         if (sym->SectionNumber > 0) {
            assert(sym->SectionNumber - 1 < imghdr->NumberOfSections);
            ptr = load_addr[sym->SectionNumber - 1] + sym->Value;
         }
         else
            ptr = shash_get(external, name);

         if (ptr == NULL && (strcmp(name, "__nvc_entry") == 0
                             || icmp(blob->span->name, name)))
            ptr = blob->span->base;

         if (ptr == NULL)
            fatal_trace("failed to resolve symbol %s", name);

         void *patch = load_addr[i] + relocs[j].VirtualAddress;
         assert((uint8_t *)patch >= blob->span->base);
         assert((uint8_t *)patch < blob->span->base + blob->span->size);

         switch (relocs[j].Type) {
#if defined ARCH_X86_64
         case IMAGE_REL_AMD64_ADDR64:
            *(uint64_t *)patch += (uint64_t)ptr;
            break;
         case IMAGE_REL_AMD64_ADDR32NB:
            *(uint32_t *)patch += (uint32_t)((uint8_t *)ptr - blob->span->base);
            break;
         case IMAGE_REL_AMD64_REL32:
         case IMAGE_REL_AMD64_REL32_1:
         case IMAGE_REL_AMD64_REL32_2:
         case IMAGE_REL_AMD64_REL32_3:
         case IMAGE_REL_AMD64_REL32_4:
         case IMAGE_REL_AMD64_REL32_5:
            {
               const ptrdiff_t adj = (ptrdiff_t)(relocs[j].Type - IMAGE_REL_AMD64_REL32);
               const int32_t addend = *(const int32_t *)patch;
               int64_t pcrel = (int64_t)((uintptr_t)ptr
                                         - (uintptr_t)((uint8_t *)patch + 4 + adj))
                  + (int64_t)addend;
               if (pcrel < INT32_MIN || pcrel > INT32_MAX) {
                  if (adj == 0 && addend == 0 && sym->SectionNumber == 0
                      && (sections[i].Characteristics & IMAGE_SCN_CNT_CODE)
                      && code_is_x86_branch(load_addr[i], patch)) {
                     void *veneer = code_emit_trampoline(blob, ptr);
                     if (blob->overflow)
                        return;
                     pcrel = (int64_t)((uintptr_t)veneer
                                       - (uintptr_t)((uint8_t *)patch + 4));
                  }
                  if (pcrel < INT32_MIN || pcrel > INT32_MAX)
                     fatal_trace("PE REL32 relocation out of range for %s "
                                 "(%"PRId64")", name, pcrel);
               }
               *(int32_t *)patch = (int32_t)pcrel;
            }
            break;
#elif defined ARCH_ARM64
         case IMAGE_REL_ARM64_BRANCH26:
            {
               void *veneer = code_emit_trampoline(blob, ptr);
               if (blob->overflow)
                  return;
               const ptrdiff_t pcrel = (veneer - patch) >> 2;
               *(uint32_t *)patch &= ~0x3ffffff;
               *(uint32_t *)patch |= pcrel & 0x3ffffff;
            }
            break;
         case IMAGE_REL_ARM64_ADDR32NB:
            *(uint32_t *)patch += (uint32_t)(ptr - (void *)blob->span->base);
            break;
         case IMAGE_REL_ARM64_PAGEBASE_REL21:
            {
               const uint32_t insn = *(uint32_t *)patch;
               int64_t addend = (int64_t)((((insn >> 5) & 0x7ffffu) << 2)
                                          | ((insn >> 29) & 3u));
               if (addend & (1 << 20))
                  addend -= (1 << 21);
               arm64_patch_page_base_rel21(patch, (uint8_t *)ptr + addend);
            }
            break;
         case IMAGE_REL_ARM64_PAGEOFFSET_12A:
            {
               const uint32_t addend = (*(uint32_t *)patch >> 10) & 0xfffu;
               arm64_patch_page_offset21(blob, patch, (uint8_t *)ptr + addend);
            }
            break;
         case IMAGE_REL_ARM64_PAGEOFFSET_12L:
            {
               const uint32_t insn = *(uint32_t *)patch;
               const unsigned scale = arm64_ldst_scale(insn);
               const uint32_t addend = ((insn >> 10) & 0xfffu) << scale;
               arm64_patch_page_offset21(blob, patch, (uint8_t *)ptr + addend);
            }
            break;
#endif
         default:
            blob->span->size = blob->wptr - blob->span->base;
            code_disassemble(blob->span, (uintptr_t)patch, NULL);
            fatal_trace("cannot handle relocation type %d for symbol %s",
                        relocs[j].Type, name);
         }
      }
   }

   if (blob->overflow)
      return;

   for (int i = 0; i < imghdr->NumberOfSections; i++) {
      if (strncmp((const char *)sections[i].Name, ".pdata",
                  IMAGE_SIZEOF_SHORT_NAME) == 0) {
         assert(sections[i].SizeOfRawData % sizeof(RUNTIME_FUNCTION) == 0);
         const int count = sections[i].SizeOfRawData / sizeof(RUNTIME_FUNCTION);
         const DWORD64 base = (DWORD64)blob->span->base;

         // TODO: we should also call RtlDeleteFunctionTable at some point
         if (!RtlAddFunctionTable(load_addr[i], count, base))
            fatal_win32("RtlAddFunctionTable");
      }
   }

   for (int i = 0; i < imghdr->NumberOfSymbols; i++) {
      const IMAGE_SYMBOL *sym = &(symtab[i]);

      if (sym->SectionNumber == 0 || sym->N.Name.Short)
         continue;
      else if ((sym->Type >> 4) != IMAGE_SYM_DTYPE_FUNCTION)
         continue;
      else if (strcmp(strtab + sym->N.Name.Long, "__nvc_entry") == 0
               || icmp(blob->span->name, strtab + sym->N.Name.Long)) {
         blob->span->entry = load_addr[sym->SectionNumber - 1] + sym->Value;
         break;
      }
   }
}
#elif defined __APPLE__
static void code_load_macho(code_blob_t *blob, const void *data, size_t size)
{
   const void *rptr = data;

   const struct mach_header_64 *fhdr = rptr;
   rptr += sizeof(struct mach_header_64);

   if (fhdr->magic != MH_MAGIC_64)
      fatal_trace("bad Mach-O magic %x", fhdr->magic);

   const struct segment_command_64 *seg = NULL;
   const struct symtab_command *symtab = NULL;

   void **load_addr LOCAL = NULL;

   for (int i = 0; i < fhdr->ncmds; i++) {
      const struct load_command *load = rptr;
      switch (load->cmd) {
      case LC_SEGMENT_64:
         {
            seg = rptr;
            load_addr = xmalloc_array(seg->nsects, sizeof(void *));

            for (int j = 0; j < seg->nsects; j++) {
               const struct section_64 *sec =
                  (void *)seg + sizeof(struct segment_command_64)
                  + j * sizeof(struct section_64);
               code_blob_align(blob, 1 << sec->align);
               load_addr[j] = blob->wptr;
               DEBUG_ONLY(code_blob_printf(blob, "%s", sec->sectname));
               code_blob_emit(blob, data + sec->offset, sec->size);
            }
         }
         break;
      case LC_SYMTAB:
         symtab = rptr;
         assert(symtab->cmdsize == sizeof(struct symtab_command));
         break;
      case LC_DATA_IN_CODE:
      case LC_LINKER_OPTIMIZATION_HINT:
      case LC_BUILD_VERSION:
      case LC_DYSYMTAB:
         break;
      default:
         warnf("unrecognised load command 0x%0x", load->cmd);
      }

      rptr += load->cmdsize;
   }
   assert(rptr == data + sizeof(struct mach_header_64) + fhdr->sizeofcmds);

#ifdef ARCH_ARM64
   code_blob_align(blob, 8);
#endif

   if (blob->overflow)
      return;   // Relocations might point outside of code span

   blob->veneers = blob->wptr;

   assert(seg != NULL);
   assert(symtab != NULL);

   shash_t *external = load_acquire(&blob->span->owner->symbols);

   const struct section_64 *sections =
      (void *)seg + sizeof(struct segment_command_64);

   for (int i = 0; i < seg->nsects; i++) {
      const struct section_64 *sec = &sections[i];

      uint32_t addend = 0;
      for (int j = 0; j < sec->nreloc; j++) {
         const struct relocation_info *rel =
            data + sec->reloff + j * sizeof(struct relocation_info);
         const char *name = NULL;
         void *ptr = NULL;
         if (rel->r_extern) {
            assert(rel->r_symbolnum < symtab->nsyms);
            const struct nlist_64 *nl = data + symtab->symoff
               + rel->r_symbolnum * sizeof(struct nlist_64);
            name = data + symtab->stroff + nl->n_un.n_strx;

            if (nl->n_type & N_EXT) {
               if (strcmp(name + 1, "__nvc_entry") == 0
                   || icmp(blob->span->name, name + 1))
                  ptr = blob->span->base;
               else if ((ptr = shash_get(external, name + 1)) == NULL)
                  fatal_trace("failed to resolve symbol %s", name + 1);
            }
            else if (nl->n_sect != NO_SECT) {
               assert(nl->n_sect >= 1 && nl->n_sect <= seg->nsects);
               ptr = (uint8_t *)load_addr[nl->n_sect - 1]
                  + (nl->n_value - sections[nl->n_sect - 1].addr);
            }
         }
         else
            ptr = blob->span->base;

         ptr += addend;
         addend = 0;

         void *patch = load_addr[i] + rel->r_address;
         assert((uint8_t *)patch >= blob->span->base);
         assert((uint8_t *)patch < blob->span->base + blob->span->size);

         switch (rel->r_type) {
#ifdef ARCH_ARM64
         case ARM64_RELOC_UNSIGNED:
            assert(rel->r_length == 3);
            *(void **)patch = ptr;
            break;
         case ARM64_RELOC_SUBTRACTOR:
            break;   // What is this?
         case ARM64_RELOC_GOT_LOAD_PAGEOFF12:
         case ARM64_RELOC_PAGEOFF12:
            arm64_patch_page_offset21(blob, patch, ptr);
            break;
         case ARM64_RELOC_GOT_LOAD_PAGE21:
         case ARM64_RELOC_PAGE21:
            arm64_patch_page_base_rel21(patch, ptr);
            break;
         case ARM64_RELOC_BRANCH26:
            {
               void *veneer = code_emit_trampoline(blob, ptr);
               if (blob->overflow)
                  return;
               const ptrdiff_t pcrel = (veneer - patch) >> 2;
               debug_reloc(blob, patch, "ARM64_RELOC_BRANCH26 %s PC%+"PRIiPTR,
                           name, pcrel);
               *(uint32_t *)patch &= ~0x3ffffff;
               *(uint32_t *)patch |= pcrel & 0x3ffffff;
            }
            break;
         case ARM64_RELOC_ADDEND:
            addend = rel->r_symbolnum;
            break;
#elif defined ARCH_X86_64
         case X86_64_RELOC_UNSIGNED:
            *(uint64_t *)patch += (uint64_t)ptr;
            break;
         case X86_64_RELOC_BRANCH:
            *(uint32_t *)patch += (uint32_t)(ptr - patch - 4);
            break;
         case X86_64_RELOC_SIGNED:
         case X86_64_RELOC_SIGNED_1:
         case X86_64_RELOC_SIGNED_2:
         case X86_64_RELOC_SIGNED_4:
            {
               ptrdiff_t adj = 0;
               if (rel->r_type == X86_64_RELOC_SIGNED_1) adj = 1;
               else if (rel->r_type == X86_64_RELOC_SIGNED_2) adj = 2;
               else if (rel->r_type == X86_64_RELOC_SIGNED_4) adj = 4;
               uint8_t *target_ptr = ptr;
               if (!rel->r_extern) {
                  assert(rel->r_symbolnum >= 1 && rel->r_symbolnum <= seg->nsects);
                  const int32_t orig_disp = *(int32_t *)patch;
                  const uint64_t target_vma =
                     (uint64_t)((int64_t)(sec->addr + rel->r_address + 4 + adj)
                                + orig_disp);
                  target_ptr = (uint8_t *)load_addr[rel->r_symbolnum - 1]
                     + (target_vma - sections[rel->r_symbolnum - 1].addr);
               }
               const ptrdiff_t pcrel = target_ptr - ((uint8_t *)patch + 4 + adj);
               assert(pcrel >= INT32_MIN && pcrel <= INT32_MAX);
               *(int32_t *)patch = rel->r_extern
                  ? (int32_t)(*(int32_t *)patch + pcrel)
                  : (int32_t)pcrel;
            }
            break;
#endif
         default:
            blob->span->size = blob->wptr - blob->span->base;
            code_disassemble(blob->span, (uintptr_t)patch, NULL);
            fatal_trace("cannot handle relocation type %d for symbol %s",
                        rel->r_type, name);
         }
      }
   }

   for (int i = 0; i < symtab->nsyms; i++) {
      const struct nlist_64 *sym =
         data + symtab->symoff + i * sizeof(struct nlist_64);

      if (sym->n_sect == NO_SECT || (sym->n_type & N_TYPE) != N_SECT)
         continue;

      const char *name = data + symtab->stroff + sym->n_un.n_strx;
      if (name[0] == '_' && (strcmp(name + 1, "__nvc_entry") == 0
                             || icmp(blob->span->name, name + 1))) {
         blob->span->entry = load_addr[sym->n_sect - 1] + sym->n_value;
         break;
      }
   }
}
#elif !defined __MINGW32__
static void code_load_elf(code_blob_t *blob, const void *data, size_t size)
{
   const Elf64_Ehdr *ehdr = data;

   if (ehdr->e_ident[EI_MAG0] != ELFMAG0
       || ehdr->e_ident[EI_MAG1] != ELFMAG1
       || ehdr->e_ident[EI_MAG2] != ELFMAG2
       || ehdr->e_ident[EI_MAG3] != ELFMAG3)
      fatal_trace("bad ELF magic");
   else if (ehdr->e_shentsize != sizeof(Elf64_Shdr))
      fatal_trace("bad section header size %d != %zu", ehdr->e_shentsize,
                  sizeof(Elf64_Shdr));

   const Elf64_Shdr *strtab_hdr =
      data + ehdr->e_shoff + ehdr->e_shstrndx * ehdr->e_shentsize;
   const char *strtab = data + strtab_hdr->sh_offset;

   void **load_addr LOCAL = xcalloc_array(ehdr->e_shnum, sizeof(void *));

#ifdef ARCH_PPC64
   // The TOC pointer is biased by 0x8000 so that the whole range of a
   // signed 16-bit offset can be used from it
   void *toc = blob->span->base + 0x8000;
#endif

   for (int i = 0; i < ehdr->e_shnum; i++) {
      const Elf64_Shdr *shdr = data + ehdr->e_shoff + i * ehdr->e_shentsize;

      switch (shdr->sh_type) {
      case SHT_PROGBITS:
         if (shdr->sh_flags & SHF_ALLOC) {
            code_blob_align(blob, shdr->sh_addralign);
            load_addr[i] = blob->wptr;
            DEBUG_ONLY(code_blob_printf(blob, "%s", strtab + shdr->sh_name));
#ifdef ARCH_PPC64
            if (strcmp(strtab + shdr->sh_name, ".toc") == 0)
               toc = blob->wptr + 0x8000;
#endif
            code_blob_emit(blob, data + shdr->sh_offset, shdr->sh_size);
         }
         break;

      case SHT_RELA:
         // Handled in second pass
         break;

      case SHT_NULL:
      case SHT_STRTAB:
      case SHT_X86_64_UNWIND:
         break;

      case SHT_SYMTAB:
         for (int i = 0; i < shdr->sh_size / shdr->sh_entsize; i++) {
            const Elf64_Sym *sym =
               data + shdr->sh_offset + i * shdr->sh_entsize;

            if (ELF64_ST_TYPE(sym->st_info) != STT_FUNC)
               continue;
            else if (strcmp(strtab + sym->st_name, "__nvc_entry") != 0
                     && !icmp(blob->span->name, strtab + sym->st_name))
               continue;
            else if (load_addr[sym->st_shndx] == NULL)
               fatal_trace("missing section %d for symbol %s", sym->st_shndx,
                           strtab + sym->st_name);
            else {
               blob->span->entry = load_addr[sym->st_shndx] + sym->st_value;
               break;
            }
         }
         break;

      default:
         warnf("ignoring ELF section %s with type %x", strtab + shdr->sh_name,
               shdr->sh_type);
      }
   }

#ifdef ARCH_ARM64
   code_blob_align(blob, 8);
#endif

   if (blob->overflow)
      return;   // Relocations might point outside of code span

   blob->veneers = blob->wptr;

   shash_t *external = load_acquire(&blob->span->owner->symbols);

   for (int i = 0; i < ehdr->e_shnum; i++) {
      const Elf64_Shdr *shdr = data + ehdr->e_shoff + i * ehdr->e_shentsize;
      if (shdr->sh_type != SHT_RELA)
         continue;

      const Elf64_Shdr *mod =
         data + ehdr->e_shoff + shdr->sh_info * ehdr->e_shentsize;
      if (mod->sh_type != SHT_PROGBITS || !(mod->sh_flags & SHF_ALLOC))
         continue;
      else if (load_addr[shdr->sh_info] == NULL)
         fatal_trace("section %s not loaded", strtab + mod->sh_name);

      const Elf64_Shdr *symtab =
         data + ehdr->e_shoff + shdr->sh_link * ehdr->e_shentsize;
      if (symtab->sh_type != SHT_SYMTAB)
         fatal_trace("section %s is not a symbol table",
                     strtab + symtab->sh_name);

      const Elf64_Rela *endp = data + shdr->sh_offset + shdr->sh_size;
      for (const Elf64_Rela *r = data + shdr->sh_offset; r < endp; r++) {
         const Elf64_Sym *sym = data + symtab->sh_offset
            + ELF64_R_SYM(r->r_info) * symtab->sh_entsize;

         void *ptr = NULL;
         bool allow_null = false;
         const char *sname = strtab + sym->st_name;
         switch (ELF64_ST_TYPE(sym->st_info)) {
         case STT_NOTYPE:
         case STT_FUNC:
         case STT_OBJECT:
            if (sym->st_shndx != 0)
               ptr = load_addr[sym->st_shndx] + sym->st_value;
#ifdef ARCH_PPC64
            else if (strcmp(sname, ".TOC.") == 0)
               ptr = toc;
#endif
            else if (strncmp(sname, "__nvc.r", 7) == 0 && blob->func != NULL
                     && blob->func->relocs != NULL) {
               char *endp = NULL;
               unsigned long slot = strtoul(sname + 7, &endp, 10);
               if (endp != sname + 7 && *endp == '\0'
                   && slot < blob->func->nrelocs) {
                  ptr = blob->func->relocs[slot];
                  allow_null = true;
               }
            }
            else if (strcmp(sname, "__nvc.cpool") == 0 && blob->func != NULL)
               ptr = blob->func->cpool;
            else
               ptr = shash_get(external, sname);
            break;
         case STT_SECTION:
            ptr = load_addr[sym->st_shndx];
            break;
         default:
            fatal_trace("cannot handle ELF symbol type %d",
                        ELF64_ST_TYPE(sym->st_info));
         }

         if (ptr == NULL && !allow_null)
            fatal_trace("cannot resolve symbol %s type %d",
                        sname, ELF64_ST_TYPE(sym->st_info));

         void *patch = load_addr[shdr->sh_info] + r->r_offset;
         assert(r->r_offset < mod->sh_size);

         switch (ELF64_R_TYPE(r->r_info)) {
         case R_X86_64_64:
            debug_reloc(blob, patch, "R_X86_64_64 %s", strtab + sym->st_name);
            *(uint64_t *)patch = (uint64_t)ptr + r->r_addend;
            break;
         case R_X86_64_PC32:
            {
               int64_t pcrel = (int64_t)((uintptr_t)ptr - (uintptr_t)patch)
                  + r->r_addend;
               debug_reloc(blob, patch, "R_X86_64_PC32 %s PC%+"PRId64,
                           strtab + sym->st_name, pcrel);
               if (pcrel < INT32_MIN || pcrel > INT32_MAX) {
#if defined ARCH_X86_64 && !defined __APPLE__
                  if (sym->st_shndx == 0 && r->r_addend == -4
                      && (mod->sh_flags & SHF_EXECINSTR)
                      && code_is_x86_branch(load_addr[shdr->sh_info], patch)) {
                     void *veneer = code_emit_trampoline(blob, ptr);
                     if (blob->overflow)
                        return;
                     pcrel = (int64_t)((uintptr_t)veneer - (uintptr_t)patch)
                        + r->r_addend;
                  }
#endif
                  if (pcrel < INT32_MIN || pcrel > INT32_MAX)
                     fatal_trace("ELF R_X86_64_PC32 relocation out of range "
                                 "for %s (%"PRId64")",
                                 strtab + sym->st_name, pcrel);
               }
               *(int32_t *)patch = (int32_t)pcrel;
            }
            break;
         case R_X86_64_GOTPCREL:
            {
               void *got = code_emit_got(blob, ptr);
               if (blob->overflow)
                  return;
               const int64_t pcrel = (int64_t)((uintptr_t)got
                                               - (uintptr_t)patch) + r->r_addend;
               debug_reloc(blob, patch, "R_X86_64_GOTPCREL %s PC%+"PRId64,
                           strtab + sym->st_name, pcrel);
               if (pcrel < INT32_MIN || pcrel > INT32_MAX)
                  fatal_trace("ELF R_X86_64_GOTPCREL relocation out of range "
                              "for %s (%"PRId64")",
                              strtab + sym->st_name, pcrel);
               *(int32_t *)patch = (int32_t)pcrel;
            }
            break;
         case R_X86_64_PLT32:
            {
               void *veneer = code_emit_trampoline(blob, ptr);
               if (blob->overflow)
                  return;
               const int64_t pcrel = (int64_t)((uintptr_t)veneer
                                               - (uintptr_t)patch) + r->r_addend;
               debug_reloc(blob, patch, "R_X86_64_PLT32 %s PC%+"PRId64,
                           strtab + sym->st_name, pcrel);
               if (pcrel < INT32_MIN || pcrel > INT32_MAX)
                  fatal_trace("ELF R_X86_64_PLT32 relocation out of range "
                              "for %s (%"PRId64")",
                              strtab + sym->st_name, pcrel);
               *(int32_t *)patch = (int32_t)pcrel;
            }
            break;
         case R_AARCH64_CALL26:
         case R_AARCH64_JUMP26:
            {
               void *target = (uint8_t *)ptr + r->r_addend;
               ptrdiff_t pcrel = ((uint8_t *)target - (uint8_t *)patch) >> 2;
               if (pcrel < -(1 << 25) || pcrel >= (1 << 25)) {
                  void *veneer = code_emit_trampoline(blob, target);
                  if (blob->overflow)
                     return;
                  pcrel = ((uint8_t *)veneer - (uint8_t *)patch) >> 2;
                  assert(pcrel >= -(1 << 25) && pcrel < (1 << 25));
               }
               *(uint32_t *)patch &= ~0x3ffffff;
               *(uint32_t *)patch |= pcrel & 0x3ffffff;
            }
            break;
         case R_AARCH64_PREL64:
            *(uint64_t *)patch = ptr + r->r_addend - patch;
            break;
         case R_AARCH64_MOVW_UABS_G0_NC:
            *(uint32_t *)patch |=
               (((uintptr_t)ptr + r->r_addend) & 0xffff) << 5;
            break;
         case R_AARCH64_MOVW_UABS_G1_NC:
            *(uint32_t *)patch |=
               ((((uintptr_t)ptr + r->r_addend) >> 16) & 0xffff) << 5;
            break;
         case R_AARCH64_MOVW_UABS_G2_NC:
            *(uint32_t *)patch |=
               ((((uintptr_t)ptr + r->r_addend) >> 32) & 0xffff) << 5;
            break;
         case R_AARCH64_MOVW_UABS_G3:
            *(uint32_t *)patch |=
               ((((uintptr_t)ptr + r->r_addend) >> 48) & 0xffff) << 5;
            break;
#ifdef ARCH_ARM64
         case R_AARCH64_ABS64:
            debug_reloc(blob, patch, "R_AARCH64_ABS64 %s",
                        strtab + sym->st_name);
            *(uint64_t *)patch = (uint64_t)ptr + r->r_addend;
            break;
         case R_AARCH64_PREL32:
            {
               const int64_t pcrel = (int64_t)((uintptr_t)ptr - (uintptr_t)patch)
                  + r->r_addend;
               debug_reloc(blob, patch, "R_AARCH64_PREL32 %s PC%+"PRId64,
                           strtab + sym->st_name, pcrel);
               if (pcrel < INT32_MIN || pcrel > INT32_MAX)
                  fatal_trace("ELF R_AARCH64_PREL32 relocation out of range "
                              "for %s (%"PRId64")",
                              strtab + sym->st_name, pcrel);
               *(int32_t *)patch = (int32_t)pcrel;
            }
            break;
         case R_AARCH64_ADR_PREL_PG_HI21:
            arm64_patch_page_base_rel21(patch, (uint8_t *)ptr + r->r_addend);
            break;
         case R_AARCH64_ADR_GOT_PAGE:
            {
               void *got = code_emit_got(blob, (uint8_t *)ptr + r->r_addend);
               if (blob->overflow)
                  return;
               debug_reloc(blob, patch, "R_AARCH64_ADR_GOT_PAGE %s",
                           strtab + sym->st_name);
               arm64_patch_page_base_rel21(patch, got);
            }
            break;
         case R_AARCH64_LD64_GOT_LO12_NC:
            {
               void *got = code_emit_got(blob, (uint8_t *)ptr + r->r_addend);
               if (blob->overflow)
                  return;
               debug_reloc(blob, patch, "R_AARCH64_LD64_GOT_LO12_NC %s",
                           strtab + sym->st_name);
               arm64_patch_page_offset21(blob, patch, got);
            }
            break;
         case R_AARCH64_ADD_ABS_LO12_NC:
         case R_AARCH64_LDST8_ABS_LO12_NC:
         case R_AARCH64_LDST16_ABS_LO12_NC:
         case R_AARCH64_LDST32_ABS_LO12_NC:
         case R_AARCH64_LDST64_ABS_LO12_NC:
         case R_AARCH64_LDST128_ABS_LO12_NC:
            arm64_patch_page_offset21(blob, patch, (uint8_t *)ptr + r->r_addend);
            break;
#endif
#ifdef ARCH_PPC64
         case R_PPC64_ADDR64:
            debug_reloc(blob, patch, "R_PPC64_ADDR64 %s",
                        strtab + sym->st_name);
            *(uint64_t *)patch = (uint64_t)ptr + r->r_addend;
            break;
         case R_PPC64_REL32:
            {
               const ptrdiff_t pcrel = ptr + r->r_addend - patch;
               debug_reloc(blob, patch, "R_PPC64_REL32 %s PC%+"PRIiPTR,
                           strtab + sym->st_name, pcrel);
               assert(pcrel >= INT32_MIN && pcrel <= INT32_MAX);
               *(uint32_t *)patch = pcrel;
            }
            break;
         case R_PPC64_REL24:
            {
               void *target;
               if (sym->st_shndx == 0) {
                  // Calls outside this object go through a stub that
                  // saves the TOC pointer and the NOP following the
                  // call is replaced with a load that restores it
                  target = code_emit_trampoline(blob, ptr);
                  if (blob->overflow)
                     return;

                  uint32_t *next = (uint32_t *)patch + 1;
                  if (*next != 0x60000000)
                     fatal_trace("expected NOP after call to %s",
                                 strtab + sym->st_name);
                  *next = 0xe8410018;   // LD R2, 24(R1)
               }
               else
                  target = ptr + PPC64_LOCAL_ENTRY_OFFSET(sym->st_other);

               const ptrdiff_t pcrel = target + r->r_addend - patch;
               debug_reloc(blob, patch, "R_PPC64_REL24 %s PC%+"PRIiPTR,
                           strtab + sym->st_name, pcrel);
               assert(pcrel >= -(1 << 25) && pcrel < (1 << 25));
               assert((pcrel & 3) == 0);
               *(uint32_t *)patch &= ~0x03fffffc;
               *(uint32_t *)patch |= pcrel & 0x03fffffc;
            }
            break;
         case R_PPC64_TOC16_HA:
            {
               const ptrdiff_t off = ptr + r->r_addend - toc;
               debug_reloc(blob, patch, "R_PPC64_TOC16_HA %s TOC%+"PRIiPTR,
                           strtab + sym->st_name, off);
               assert(off >= INT32_MIN && off <= INT32_MAX);
               *(uint16_t *)patch = (off + 0x8000) >> 16;
            }
            break;
         case R_PPC64_TOC16_LO:
            {
               const ptrdiff_t off = ptr + r->r_addend - toc;
               debug_reloc(blob, patch, "R_PPC64_TOC16_LO %s TOC%+"PRIiPTR,
                           strtab + sym->st_name, off);
               *(uint16_t *)patch = off & 0xffff;
            }
            break;
         case R_PPC64_TOC16_DS:
            {
               const ptrdiff_t off = ptr + r->r_addend - toc;
               debug_reloc(blob, patch, "R_PPC64_TOC16_DS %s TOC%+"PRIiPTR,
                           strtab + sym->st_name, off);
               assert(off >= INT16_MIN && off <= INT16_MAX);
               assert((off & 3) == 0);
               *(uint16_t *)patch &= 0x3;
               *(uint16_t *)patch |= off & 0xfffc;
            }
            break;
         case R_PPC64_TOC16_LO_DS:
            {
               const ptrdiff_t off = ptr + r->r_addend - toc;
               debug_reloc(blob, patch, "R_PPC64_TOC16_LO_DS %s TOC%+"PRIiPTR,
                           strtab + sym->st_name, off);
               assert((off & 3) == 0);
               *(uint16_t *)patch &= 0x3;
               *(uint16_t *)patch |= off & 0xfffc;
            }
            break;
         case R_PPC64_REL16_HA:
            {
               const ptrdiff_t pcrel = ptr + r->r_addend - patch;
               debug_reloc(blob, patch, "R_PPC64_REL16_HA %s PC%+"PRIiPTR,
                           strtab + sym->st_name, pcrel);
               assert(pcrel >= INT32_MIN && pcrel <= INT32_MAX);
               *(uint16_t *)patch = (pcrel + 0x8000) >> 16;
            }
            break;
         case R_PPC64_REL16_LO:
            {
               const ptrdiff_t pcrel = ptr + r->r_addend - patch;
               debug_reloc(blob, patch, "R_PPC64_REL16_LO %s PC%+"PRIiPTR,
                           strtab + sym->st_name, pcrel);
               *(uint16_t *)patch = pcrel & 0xffff;
            }
            break;
#endif
         default:
            blob->span->size = blob->wptr - blob->span->base;
            code_disassemble(blob->span, (uintptr_t)patch, NULL);
            fatal_trace("cannot handle relocation type %ld for symbol %s",
                        ELF64_R_TYPE(r->r_info), strtab + sym->st_name);
         }
      }
   }
}
#endif

void code_load_object(code_blob_t *blob, const void *data, size_t size)
{
#if defined __APPLE__
   code_load_macho(blob, data, size);
#elif defined __MINGW32__
   code_load_pe(blob, data, size);
#else
   code_load_elf(blob, data, size);
#endif
}
