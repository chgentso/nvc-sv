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
#include "rt/model.h"
#include "rt/status.h"
#include "thread.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __MINGW32__
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif

#define STATUS_INTERVAL_NS 500000000L   // 500 ms

struct _rt_status {
   char              *path;
   char              *tmp_path;
   const rt_model_t  *model;
   uint64_t           stop_time;
   uint64_t           start_us;
   nvc_thread_t      *thread;
   bool               stop;
   bool               warned;
#ifndef __MINGW32__
   pthread_mutex_t    mtx;
   pthread_cond_t     cv;
#endif
};

static rt_status_t *active_status = NULL;
static bool         interrupted = false;

static void warn_once(rt_status_t *st, const char *detail)
{
   if (!st->warned) {
      st->warned = true;
      warnf("cannot write status file %s: %s", st->path, detail);
   }
}

#ifdef __MINGW32__
static wchar_t *utf8_to_wide(const char *s)
{
   int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
   if (n <= 0)
      return NULL;

   wchar_t *w = xmalloc_array((size_t)n, sizeof(wchar_t));
   if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
      free(w);
      return NULL;
   }
   return w;
}
#endif

static void write_status(rt_status_t *st, const char *state, bool has_exit,
                         int exit_status, const char *reason)
{
   uint64_t now_fs = 0;
   unsigned delta = 0;
   model_status_snapshot(st->model, &now_fs, &delta);

   const uint64_t cur_us = get_timestamp_us();
   const uint64_t wall_ms = cur_us >= st->start_us
      ? (cur_us - st->start_us) / 1000 : 0;

   char stop_buf[32];
   if (st->stop_time != TIME_HIGH)
      snprintf(stop_buf, sizeof(stop_buf), "%"PRIu64, st->stop_time);
   else
      strcpy(stop_buf, "null");

   char buf[256];
   int n;
   if (has_exit) {
      n = snprintf(buf, sizeof(buf),
                   "{\"v\":1,\"phase\":\"run\",\"now_fs\":%"PRIu64","
                   "\"stop_fs\":%s,\"wall_ms\":%"PRIu64",\"delta\":%u,"
                   "\"state\":\"%s\",\"exit\":%d,\"reason\":\"%s\"}\n",
                   now_fs, stop_buf, wall_ms, delta, state, exit_status,
                   reason ?: "normal");
   }
   else {
      n = snprintf(buf, sizeof(buf),
                   "{\"v\":1,\"phase\":\"run\",\"now_fs\":%"PRIu64","
                   "\"stop_fs\":%s,\"wall_ms\":%"PRIu64",\"delta\":%u,"
                   "\"state\":\"%s\"}\n",
                   now_fs, stop_buf, wall_ms, delta, state);
   }

   if (n <= 0 || (size_t)n >= sizeof(buf))
      return;

   FILE *f = fopen(st->tmp_path, "wb");
   if (f == NULL) {
      warn_once(st, strerror(errno));
      return;
   }

   const size_t nw = fwrite(buf, 1, (size_t)n, f);
   const int close_rc = fclose(f);
   if (nw != (size_t)n || close_rc != 0) {
      warn_once(st, strerror(errno));
      return;
   }

#ifdef __MINGW32__
   wchar_t *wtmp = utf8_to_wide(st->tmp_path);
   wchar_t *wdst = utf8_to_wide(st->path);
   bool ok = false;
   DWORD err = ERROR_SUCCESS;
   if (wtmp != NULL && wdst != NULL) {
      ok = MoveFileExW(wtmp, wdst, MOVEFILE_REPLACE_EXISTING) != 0;
      if (!ok)
         err = GetLastError();
   }
   free(wtmp);
   free(wdst);
   if (!ok && err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED)
      warn_once(st, "MoveFileExW failed");
#else
   if (rename(st->tmp_path, st->path) != 0)
      warn_once(st, strerror(errno));
#endif
}

static void *status_thread_main(void *arg)
{
   rt_status_t *st = arg;

   for (;;) {
#ifdef __MINGW32__
      for (int i = 0; i < 10 && !relaxed_load(&st->stop); i++)
         thread_sleep(50000);
#else
      struct timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      ts.tv_nsec += STATUS_INTERVAL_NS;
      if (ts.tv_nsec >= 1000000000L) {
         ts.tv_sec++;
         ts.tv_nsec -= 1000000000L;
      }

      pthread_mutex_lock(&st->mtx);
      if (!relaxed_load(&st->stop))
         pthread_cond_timedwait(&st->cv, &st->mtx, &ts);
      pthread_mutex_unlock(&st->mtx);
#endif

      if (relaxed_load(&st->stop))
         break;

      write_status(st, "running", false, 0, NULL);
   }

   return NULL;
}

static void stop_thread(rt_status_t *st)
{
   if (st->thread == NULL)
      return;

#ifdef __MINGW32__
   relaxed_store(&st->stop, true);
#else
   pthread_mutex_lock(&st->mtx);
   relaxed_store(&st->stop, true);
   pthread_cond_signal(&st->cv);
   pthread_mutex_unlock(&st->mtx);
#endif

   thread_join(st->thread);
   st->thread = NULL;
}

static void status_atexit(void)
{
   rt_status_t *st = active_status;
   if (st != NULL) {
      stop_thread(st);
      active_status = NULL;
   }
}

void rt_status_note_interrupt(void)
{
   // Called from the SIGINT handler: atomic store only, no I/O
   relaxed_store(&interrupted, true);
}

rt_status_t *rt_status_start(const char *path, const rt_model_t *m,
                             uint64_t stop_time)
{
   if (path == NULL || *path == '\0')
      return NULL;

   rt_status_t *st = xcalloc(sizeof(rt_status_t));
   st->path      = xstrdup(path);
   st->tmp_path  = xasprintf("%s.tmp", path);
   st->model     = m;
   st->stop_time = stop_time;
   st->start_us  = get_timestamp_us();

#ifndef __MINGW32__
   pthread_mutex_init(&st->mtx, NULL);
   pthread_cond_init(&st->cv, NULL);
#endif

   relaxed_store(&interrupted, false);

   // Initial write on the main thread before simulation starts so any
   // unwritable path warns once immediately and the phase switches to run
   write_status(st, "running", false, 0, NULL);

   static bool registered = false;
   if (!registered) {
      atexit(status_atexit);
      registered = true;
   }

   active_status = st;
   st->thread = thread_create(status_thread_main, st, "status file");
   return st;
}

void rt_status_stop(rt_status_t *st, int exit_status)
{
   if (st == NULL)
      return;

   active_status = NULL;
   stop_thread(st);

   const bool was_interrupted = relaxed_load(&interrupted);
   const char *state = was_interrupted ? "stopped" : "done";
   const char *reason = model_status_reason(st->model, st->stop_time,
                                            exit_status, was_interrupted);

   write_status(st, state, true, exit_status, reason);

   remove(st->tmp_path);

#ifndef __MINGW32__
   pthread_cond_destroy(&st->cv);
   pthread_mutex_destroy(&st->mtx);
#endif

   free(st->tmp_path);
   free(st->path);
   free(st);
}
