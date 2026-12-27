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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "util.h"
#include "diag.h"
#include "rt/prof.h"

#ifndef __MINGW32__
#include "array.h"
#include "cpustate.h"
#include "hash.h"
#include "rt/crv.h"
#include "rt/mtprof.h"
#include "thread.h"

#include <dlfcn.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#endif

bool rt_prof_enabled_flag = false;

#ifndef __MINGW32__

#define PROF_SAMPLE_HZ    1000
#define PROF_INTERVAL_US  (1000000 / PROF_SAMPLE_HZ)
#define PROF_BUF_CAP      (1u << 20)   // 1,048,576 samples (~8 MB)
#define PROF_TOP_N        20

typedef struct {
   uintptr_t    start;
   uintptr_t    end;
   char        *name;
   char        *file;
   unsigned     line;
   prof_kind_t  kind;
} prof_range_t;

typedef struct {
   char        *name;
   char        *file;
   unsigned     line;
   prof_kind_t  kind;
   uint64_t     samples;
} prof_hotspot_t;

typedef struct {
   uintptr_t pc;
   uint64_t  count;
} pc_bucket_t;

static const char *const kind_names[PROF_KIND_COUNT] = {
   "vhdl", "sv", "svcore", "svsim", "island", "sva", "runtime"
};

static uintptr_t         *prof_samples = NULL;
static uint64_t           prof_sample_count = 0;
static bool               prof_sampling = false;
static bool               prof_handler_installed = false;
static struct sigaction   prof_old_sa;
static char              *prof_output_path = NULL;
static uint64_t           prof_start_us = 0;
static uint64_t           prof_elapsed_us = 0;

static nvc_lock_t         prof_range_lock;
static A(prof_range_t)    prof_ranges;

// Strictly async-signal-safe SIGPROF handler: no locks, no malloc, no I/O.
static void prof_sig_handler(int sig, siginfo_t *info, void *context)
{
   (void)sig;
   (void)info;

   if (!relaxed_load(&prof_sampling) || context == NULL)
      return;

   struct cpu_state cpu;
   fill_cpu_state(&cpu, (ucontext_t *)context);

   const uint64_t idx = __atomic_fetch_add(&prof_sample_count, 1,
                                           __ATOMIC_RELAXED);
   prof_samples[idx & (PROF_BUF_CAP - 1)] = cpu.pc;
}

void rt_prof_enable(const char *output_file)
{
   if (rt_prof_enabled_flag)
      return;

   free(prof_output_path);
   prof_output_path = output_file != NULL ? xstrdup(output_file) : xstrdup("");

   prof_samples = xmalloc_array(PROF_BUF_CAP, sizeof(uintptr_t));
   __atomic_store_n(&prof_sample_count, 0, __ATOMIC_RELAXED);
   relaxed_store(&prof_sampling, false);
   prof_elapsed_us = 0;

   rt_prof_enabled_flag = true;
}

void rt_prof_start(void)
{
   if (!rt_prof_enabled_flag)
      return;

   prof_start_us = get_timestamp_us();

   struct sigaction sa;
   memset(&sa, 0, sizeof(sa));
   sa.sa_sigaction = prof_sig_handler;
   sa.sa_flags = SA_SIGINFO | SA_RESTART;
   sigemptyset(&sa.sa_mask);

   if (sigaction(SIGPROF, &sa, &prof_old_sa) != 0) {
      warnf("failed to install SIGPROF handler for --profile");
      return;
   }
   prof_handler_installed = true;

   relaxed_store(&prof_sampling, true);

   struct itimerval it;
   it.it_interval.tv_sec  = 0;
   it.it_interval.tv_usec = PROF_INTERVAL_US;
   it.it_value.tv_sec     = 0;
   it.it_value.tv_usec    = PROF_INTERVAL_US;

   if (setitimer(ITIMER_PROF, &it, NULL) != 0)
      warnf("failed to arm ITIMER_PROF timer for --profile");
}

void rt_prof_stop(void)
{
   if (!rt_prof_enabled_flag)
      return;

   struct itimerval zero;
   memset(&zero, 0, sizeof(zero));
   setitimer(ITIMER_PROF, &zero, NULL);

   relaxed_store(&prof_sampling, false);

   if (prof_handler_installed) {
      sigaction(SIGPROF, &prof_old_sa, NULL);
      prof_handler_installed = false;
   }

   if (prof_start_us > 0) {
      const uint64_t now = get_timestamp_us();
      prof_elapsed_us = now >= prof_start_us ? now - prof_start_us : 0;
      prof_start_us = 0;
   }
}

void rt_prof_register_code(uintptr_t start, uintptr_t end, const char *name,
                           const char *file, unsigned line, prof_kind_t kind)
{
   if (!rt_prof_enabled_flag || end <= start)
      return;

   prof_range_t r = {
      .start = start,
      .end   = end,
      .name  = xstrdup(name ?: "(anon)"),
      .file  = file != NULL && *file != '\0' ? xstrdup(file) : NULL,
      .line  = line,
      .kind  = kind < PROF_KIND_COUNT ? kind : PROF_KIND_RUNTIME,
   };

   SCOPED_LOCK(prof_range_lock);
   if (!rt_prof_enabled_flag) {
      free(r.name);
      free(r.file);
      return;
   }
   APUSH(prof_ranges, r);
}

static int range_cmp(const void *a, const void *b)
{
   const prof_range_t *ra = a, *rb = b;
   if (ra->start < rb->start)
      return -1;
   if (ra->start > rb->start)
      return 1;
   if (ra->end < rb->end)
      return -1;
   if (ra->end > rb->end)
      return 1;
   return 0;
}

static const prof_range_t *lookup_jit_range(uintptr_t pc)
{
   size_t lo = 0, hi = prof_ranges.count;
   while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      if (prof_ranges.items[mid].start <= pc)
         lo = mid + 1;
      else
         hi = mid;
   }

   if (lo == 0)
      return NULL;

   const prof_range_t *r = &prof_ranges.items[lo - 1];
   return (pc >= r->start && pc < r->end) ? r : NULL;
}

static prof_kind_t classify_c_symbol(const char *sym)
{
   if (sym == NULL)
      return PROF_KIND_RUNTIME;
   if (strncmp(sym, "rt_svcore_", 10) == 0 || strncmp(sym, "svcore_", 7) == 0)
      return PROF_KIND_SVCORE;
   if (strncmp(sym, "svsim_", 6) == 0)
      return PROF_KIND_SVSIM;
   if (strncmp(sym, "rt_island_", 10) == 0 || strncmp(sym, "island_", 7) == 0)
      return PROF_KIND_ISLAND;
   if (strncmp(sym, "rt_sva_", 7) == 0 || strncmp(sym, "sva_", 4) == 0)
      return PROF_KIND_SVA;
   return PROF_KIND_RUNTIME;
}

static int hotspot_cmp(const void *a, const void *b)
{
   const prof_hotspot_t *ha = *(const prof_hotspot_t *const *)a;
   const prof_hotspot_t *hb = *(const prof_hotspot_t *const *)b;
   if (ha->samples > hb->samples)
      return -1;
   if (ha->samples < hb->samples)
      return 1;
   return strcmp(ha->name, hb->name);
}

static bool ends_with(const char *str, const char *suffix)
{
   const size_t slen = strlen(str);
   const size_t xlen = strlen(suffix);
   return slen >= xlen && strcmp(str + slen - xlen, suffix) == 0;
}

static void json_write_escaped(FILE *f, const char *s)
{
   fputc('"', f);
   for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
      switch (*p) {
      case '"':  fputs("\\\"", f); break;
      case '\\': fputs("\\\\", f); break;
      case '\b': fputs("\\b", f); break;
      case '\f': fputs("\\f", f); break;
      case '\n': fputs("\\n", f); break;
      case '\r': fputs("\\r", f); break;
      case '\t': fputs("\\t", f); break;
      default:
         if (*p < 0x20)
            fprintf(f, "\\u%04x", *p);
         else
            fputc(*p, f);
         break;
      }
   }
   fputc('"', f);
}

static const char *base_filename(const char *path)
{
   if (path == NULL)
      return NULL;
   const char *slash = strrchr(path, '/');
   return slash != NULL ? slash + 1 : path;
}

static void write_text_report(FILE *f, uint64_t total_samples,
                              uint64_t retained_samples,
                              const uint64_t cat_counts[PROF_KIND_COUNT],
                              prof_hotspot_t **list, size_t nlist)
{
   const double wall_ms = prof_elapsed_us / 1000.0;
   fprintf(f, "\n==== nvc --profile ====\n");
   fprintf(f, "samples: %"PRIu64" (retained: %"PRIu64", %d Hz)  "
           "wall: %.1f ms  jit ranges: %u\n",
           total_samples, retained_samples, PROF_SAMPLE_HZ,
           wall_ms, prof_ranges.count);

   if (retained_samples > 0) {
      fprintf(f, "breakdown:");
      for (int k = 0; k < PROF_KIND_COUNT; k++) {
         if (cat_counts[k] == 0)
            continue;
         fprintf(f, " %s=%.1f%%", kind_names[k],
                 100.0 * cat_counts[k] / retained_samples);
      }
      fprintf(f, "\n");
   }

   uint64_t mt_steps = 0, mt_deltas = 0, mt_events = 0, mt_procs = 0;
   double mt_wall_s = 0.0;
   if (mtp_get_summary(&mt_steps, &mt_deltas, &mt_events, &mt_procs,
                       &mt_wall_s)) {
      fprintf(f, "mt-phase: wall=%.3fs steps=%"PRIu64" deltas=%"PRIu64
              " events=%"PRIu64" proc_runs=%"PRIu64"\n",
              mt_wall_s, mt_steps, mt_deltas, mt_events, mt_procs);
   }

   uint64_t crv_calls = 0, crv_fails = 0, crv_solve_us = 0;
   if (crv_stats_get_summary(&crv_calls, &crv_fails, &crv_solve_us)) {
      fprintf(f, "crv: calls=%"PRIu64" fails=%"PRIu64" solve=%.2fms\n",
              crv_calls, crv_fails, crv_solve_us / 1000.0);
   }

   if (nlist == 0 || retained_samples == 0) {
      fprintf(f, "(no samples collected; run may be shorter than 1 ms)\n");
      fprintf(f, "=======================\n");
      return;
   }

   const size_t shown = nlist < PROF_TOP_N ? nlist : PROF_TOP_N;
   fprintf(f, "\n%4s  %6s  %8s  %-8s  %-44s  %s\n",
           "rank", "pct", "samples", "kind", "function", "location");
   for (size_t i = 0; i < shown; i++) {
      const prof_hotspot_t *h = list[i];
      const double pct = 100.0 * h->samples / retained_samples;
      const char *bfile = base_filename(h->file);
      if (bfile != NULL && h->line > 0)
         fprintf(f, "%4zu  %5.1f%%  %8"PRIu64"  %-8s  %-44s  %s:%u\n",
                 i + 1, pct, h->samples, kind_names[h->kind], h->name,
                 bfile, h->line);
      else
         fprintf(f, "%4zu  %5.1f%%  %8"PRIu64"  %-8s  %s\n",
                 i + 1, pct, h->samples, kind_names[h->kind], h->name);
   }
   fprintf(f, "=======================\n");
}

static void write_json_report(FILE *f, uint64_t total_samples,
                              uint64_t retained_samples,
                              const uint64_t cat_counts[PROF_KIND_COUNT],
                              prof_hotspot_t **list, size_t nlist)
{
   fprintf(f, "{\n");
   fprintf(f, "  \"sample_hz\": %d,\n", PROF_SAMPLE_HZ);
   fprintf(f, "  \"total_samples\": %"PRIu64",\n", total_samples);
   fprintf(f, "  \"retained_samples\": %"PRIu64",\n", retained_samples);
   fprintf(f, "  \"wall_ms\": %.3f,\n", prof_elapsed_us / 1000.0);
   fprintf(f, "  \"jit_ranges\": %u,\n", prof_ranges.count);

   fprintf(f, "  \"categories\": {");
   for (int k = 0; k < PROF_KIND_COUNT; k++) {
      fprintf(f, "%s\n    \"%s\": %"PRIu64, k > 0 ? "," : "",
              kind_names[k], cat_counts[k]);
   }
   fprintf(f, "\n  },\n");

   uint64_t mt_steps = 0, mt_deltas = 0, mt_events = 0, mt_procs = 0;
   double mt_wall_s = 0.0;
   if (mtp_get_summary(&mt_steps, &mt_deltas, &mt_events, &mt_procs,
                       &mt_wall_s)) {
      fprintf(f, "  \"mt_profile\": { \"wall_s\": %.6f, \"steps\": %"PRIu64
              ", \"deltas\": %"PRIu64", \"events\": %"PRIu64
              ", \"proc_runs\": %"PRIu64" },\n",
              mt_wall_s, mt_steps, mt_deltas, mt_events, mt_procs);
   }

   uint64_t crv_calls = 0, crv_fails = 0, crv_solve_us = 0;
   if (crv_stats_get_summary(&crv_calls, &crv_fails, &crv_solve_us)) {
      fprintf(f, "  \"crv_stats\": { \"calls\": %"PRIu64", \"fails\": %"PRIu64
              ", \"solve_us\": %"PRIu64" },\n",
              crv_calls, crv_fails, crv_solve_us);
   }

   fprintf(f, "  \"hotspots\": [");
   for (size_t i = 0; i < nlist; i++) {
      const prof_hotspot_t *h = list[i];
      const double pct = retained_samples > 0
         ? 100.0 * h->samples / retained_samples : 0.0;
      fprintf(f, "%s\n    { \"name\": ", i > 0 ? "," : "");
      json_write_escaped(f, h->name);
      fprintf(f, ", \"kind\": \"%s\", \"samples\": %"PRIu64
              ", \"pct\": %.3f",
              kind_names[h->kind], h->samples, pct);
      if (h->file != NULL) {
         fprintf(f, ", \"file\": ");
         json_write_escaped(f, base_filename(h->file));
         fprintf(f, ", \"line\": %u", h->line);
      }
      fprintf(f, " }");
   }
   fprintf(f, "\n  ]\n}\n");
}

static void write_folded_report(FILE *f, prof_hotspot_t **list, size_t nlist)
{
   for (size_t i = 0; i < nlist; i++) {
      const prof_hotspot_t *h = list[i];
      fprintf(f, "%s;", kind_names[h->kind]);
      if (h->kind != PROF_KIND_RUNTIME) {
         // Split hierarchical unit.scope.proc names into flamegraph frames
         for (const char *p = h->name; *p != '\0'; p++) {
            if (*p == '.')
               fputc(';', f);
            else if (*p == ' ' || *p == '\t' || *p == '\n')
               fputc('_', f);
            else
               fputc(*p, f);
         }
      }
      else {
         for (const char *p = h->name; *p != '\0'; p++)
            fputc((*p == ' ' || *p == '\t' || *p == '\n') ? '_' : *p, f);
      }
      fprintf(f, " %"PRIu64"\n", h->samples);
   }
}

static size_t pc_hash_idx(uintptr_t pc, size_t mask)
{
   uint64_t x = (uint64_t)pc;
   x ^= x >> 33;
   x *= UINT64_C(0xff51afd7ed558ccd);
   x ^= x >> 33;
   return (size_t)x & mask;
}

void rt_prof_report(void)
{
   if (!rt_prof_enabled_flag)
      return;

   rt_prof_stop();

   const uint64_t total_samples = __atomic_load_n(&prof_sample_count,
                                                  __ATOMIC_RELAXED);
   const uint64_t retained = total_samples < PROF_BUF_CAP
      ? total_samples : PROF_BUF_CAP;

   {
      SCOPED_LOCK(prof_range_lock);
      rt_prof_enabled_flag = false;
      if (prof_ranges.count > 1)
         qsort(prof_ranges.items, prof_ranges.count, sizeof(prof_range_t),
               range_cmp);
   }

   // Deduplicate PCs first so dladdr() is called at most once per unique PC
   size_t ht_cap = 1024;
   while (ht_cap < retained * 2 && ht_cap < (1u << 21))
      ht_cap <<= 1;

   pc_bucket_t *ht = xcalloc_array(ht_cap, sizeof(pc_bucket_t));
   size_t unique_pcs = 0;

   for (uint64_t i = 0; i < retained; i++) {
      const uintptr_t pc = prof_samples[i];
      if (pc == 0)
         continue;

      if (unique_pcs * 2 >= ht_cap) {
         const size_t new_cap = ht_cap << 1;
         const size_t new_mask = new_cap - 1;
         pc_bucket_t *nht = xcalloc_array(new_cap, sizeof(pc_bucket_t));
         for (size_t j = 0; j < ht_cap; j++) {
            if (ht[j].pc == 0)
               continue;
            size_t slot = pc_hash_idx(ht[j].pc, new_mask);
            while (nht[slot].pc != 0)
               slot = (slot + 1) & new_mask;
            nht[slot] = ht[j];
         }
         free(ht);
         ht = nht;
         ht_cap = new_cap;
      }

      const size_t mask = ht_cap - 1;
      size_t slot = pc_hash_idx(pc, mask);
      while (ht[slot].pc != 0 && ht[slot].pc != pc)
         slot = (slot + 1) & mask;
      if (ht[slot].pc == 0) {
         ht[slot].pc = pc;
         unique_pcs++;
      }
      ht[slot].count++;
   }

   uint64_t cat_counts[PROF_KIND_COUNT] = { 0 };
   shash_t *agg = shash_new(256);
   A(prof_hotspot_t *) list = AINIT;

   for (size_t i = 0; i < ht_cap; i++) {
      if (ht[i].pc == 0)
         continue;

      const uintptr_t pc = ht[i].pc;
      const uint64_t cnt = ht[i].count;

      const char *name = NULL;
      const char *file = NULL;
      unsigned line = 0;
      prof_kind_t kind = PROF_KIND_RUNTIME;
      char fallback_buf[128];

      const prof_range_t *r;
      {
         SCOPED_LOCK(prof_range_lock);
         r = lookup_jit_range(pc);
      }
      if (r != NULL) {
         name = r->name;
         file = r->file;
         line = r->line;
         kind = r->kind;
      }
      else {
         Dl_info dli;
         if (dladdr((void *)pc, &dli)) {
            if (dli.dli_sname != NULL && *dli.dli_sname != '\0') {
               name = dli.dli_sname;
               kind = classify_c_symbol(name);
            }
            else if (dli.dli_fname != NULL && *dli.dli_fname != '\0') {
               snprintf(fallback_buf, sizeof(fallback_buf), "[%s]",
                        base_filename(dli.dli_fname));
               name = fallback_buf;
            }
            else
               name = "[unknown]";
         }
         else
            name = "[unknown]";
      }

      cat_counts[kind] += cnt;

      char *key LOCAL = xasprintf("%d:%s", (int)kind, name);
      prof_hotspot_t *h = shash_get(agg, key);
      if (h == NULL) {
         h = xcalloc(sizeof(prof_hotspot_t));
         h->name = xstrdup(name);
         h->file = file != NULL ? xstrdup(file) : NULL;
         h->line = line;
         h->kind = kind;
         shash_put(agg, key, h);
         APUSH(list, h);
      }
      h->samples += cnt;
   }

   free(ht);

   if (list.count > 1)
      qsort(list.items, list.count, sizeof(prof_hotspot_t *), hotspot_cmp);

   if (prof_output_path == NULL || *prof_output_path == '\0') {
      write_text_report(stderr, total_samples, retained, cat_counts,
                        list.items, list.count);
   }
   else {
      FILE *out = fopen(prof_output_path, "w");
      if (out == NULL) {
         warnf("cannot open profile output file %s", prof_output_path);
         write_text_report(stderr, total_samples, retained, cat_counts,
                           list.items, list.count);
      }
      else {
         if (ends_with(prof_output_path, ".json"))
            write_json_report(out, total_samples, retained, cat_counts,
                              list.items, list.count);
         else if (ends_with(prof_output_path, ".folded"))
            write_folded_report(out, list.items, list.count);
         else
            write_text_report(out, total_samples, retained, cat_counts,
                              list.items, list.count);
         fclose(out);
         notef("wrote profile data to %s (%"PRIu64" samples)",
               prof_output_path, total_samples);
      }
   }

   for (size_t i = 0; i < list.count; i++) {
      free(list.items[i]->name);
      free(list.items[i]->file);
      free(list.items[i]);
   }
   ACLEAR(list);
   shash_free(agg);

   {
      SCOPED_LOCK(prof_range_lock);
      for (size_t i = 0; i < prof_ranges.count; i++) {
         free(prof_ranges.items[i].name);
         free(prof_ranges.items[i].file);
      }
      ACLEAR(prof_ranges);
   }

   free(prof_samples);
   prof_samples = NULL;
   free(prof_output_path);
   prof_output_path = NULL;
}

#else   // __MINGW32__

void rt_prof_enable(const char *output_file)
{
   (void)output_file;
   warnf("sorry, --profile statistical sampling is not supported on Windows");
}

void rt_prof_start(void) {}
void rt_prof_stop(void) {}
void rt_prof_report(void) {}

void rt_prof_register_code(uintptr_t start, uintptr_t end, const char *name,
                           const char *file, unsigned line, prof_kind_t kind)
{
   (void)start; (void)end; (void)name; (void)file; (void)line; (void)kind;
}

#endif   // __MINGW32__
