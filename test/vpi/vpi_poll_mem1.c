#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // RTLD_DEFAULT
#endif

#include "vpi_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <dlfcn.h>
#endif

// Many short time steps from cbAfterDelay callbacks, as a cosimulation
// harness awaiting timers does, while processes of the design wait for
// operands compared by value (vpi_poll_mem1.sv).  The resident memory
// must not grow during the steady state.

#define WARMUP 5000
#define STEPS  200000

static long count;
static long rss0;

static long resident_bytes(void)
{
#ifdef __linux__
   FILE *f = fopen("/proc/self/statm", "r");
   if (f == NULL)
      return 0;

   long size, resident;
   const int n = fscanf(f, "%ld %ld", &size, &resident);
   fclose(f);
   return n == 2 ? resident * 4096 : 0;
#else
   return 0;
#endif
}

static int rss_is_meaningful(void)
{
#ifdef __linux__
   // The address sanitiser keeps freed memory in quarantine so the resident
   // size grows with every allocation even when nothing leaks
   return dlsym(RTLD_DEFAULT, "__asan_init") == NULL;
#else
   return 0;
#endif
}

static int get_int(const char *name)
{
   s_vpi_value value = { .format = vpiIntVal };
   vpi_get_value(vpi_test_lookup(name), &value);
   check_error();
   return value.value.integer;
}

static PLI_INT32 tick(p_cb_data cb)
{
   count++;

   if (count == 30) {
      check_int(get_int("vpi_poll_mem1.ns"), 1);
      check_int(get_int("vpi_poll_mem1.nq"), 1);

      s_vpi_value value = {
         .format    = vpiStringVal,
         .value.str = "world",
      };
      vpi_put_value(vpi_test_lookup("vpi_poll_mem1.s"), &value, NULL,
                    vpiNoDelay);
      check_error();
   }
   else if (count == 31)
      check_int(get_int("vpi_poll_mem1.ns"), 2);
   else if (count == WARMUP)
      rss0 = resident_bytes();
   else if (count == WARMUP + STEPS) {
      const long growth = resident_bytes() - rss0;
      if (rss_is_meaningful() && growth > 1024 * 1024)
         vpi_test_fail(__FILE__, __LINE__, "resident memory grew by %ld "
                       "bytes in %d time steps", growth, STEPS);

      check_int(get_int("vpi_poll_mem1.ns"), 2);
      check_int(get_int("vpi_poll_mem1.nq"), 1);
      vpi_test_pass();
      vpi_control(vpiFinish, 0);
      return 0;
   }

   vpi_test_cb(cbAfterDelay, tick, 1, NULL);
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, tick, 1, NULL);
   return 0;
}

void vpi_poll_mem1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
}
