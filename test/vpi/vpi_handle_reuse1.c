#include "vpi_test.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NHELD  300
#define NCHAIN 100000

static vpiHandle held[NHELD];
static vpiHandle a_h;
static int       nfired;

static void expect_invalid(vpiHandle h)
{
   s_vpi_error_info info;
   (void)vpi_get(vpiType, h);
   if (!vpi_chk_error(&info))
      vpi_test_fail(__FILE__, __LINE__, "released handle %p accepted", h);
}

static int get_int(vpiHandle h)
{
   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(h, &val);
   check_error();
   return val.value.integer;
}

static PLI_INT32 chain_cb(p_cb_data cb);

static void register_next(void)
{
   s_vpi_time t = { .type = vpiSimTime, .low = 1 };
   s_cb_data cbd = { .reason = cbAfterDelay, .cb_rtn = chain_cb, .time = &t };
   vpiHandle h = vpi_register_cb(&cbd);
   check_handle(h);

   // Also take and release a handle to an object each time
   vpiHandle b = vpi_handle_by_name("vpi_handle_reuse1.b", NULL);
   check_handle(b);
   vpi_release_handle(b);
   expect_invalid(b);

   vpi_release_handle(h);
   expect_invalid(h);
}

static PLI_INT32 chain_cb(p_cb_data cb)
{
   if (++nfired < NCHAIN)
      register_next();
   else {
      // The held handles are still those of the same objects
      for (int i = 0; i < NHELD; i++)
         check_string(vpi_get_str(vpiFullName, held[i]),
                      i % 2 ? "vpi_handle_reuse1.b" : "vpi_handle_reuse1.a");
      check_int(get_int(a_h), 3);
      vpi_printf("chain done: %d callbacks\n", nfired);
   }
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   for (int i = 0; i < NHELD; i++) {
      held[i] = vpi_handle_by_name(i % 2 ? "vpi_handle_reuse1.b"
                                   : "vpi_handle_reuse1.a", NULL);
      check_handle(held[i]);
   }

   // Release every third handle: the others stay valid and the
   // released ones are rejected even after their slots are used again
   vpiHandle released[NHELD];
   int nreleased = 0;
   for (int i = 0; i < NHELD; i += 3) {
      released[nreleased++] = held[i];
      vpi_release_handle(held[i]);
      held[i] = NULL;
   }

   for (int i = 0; i < nreleased; i++)
      expect_invalid(released[i]);

   for (int i = 0; i < NHELD; i += 3) {
      held[i] = vpi_handle_by_name(i % 2 ? "vpi_handle_reuse1.b"
                                   : "vpi_handle_reuse1.a", NULL);
      check_handle(held[i]);
   }

   for (int i = 0; i < nreleased; i++) {
      expect_invalid(released[i]);
      for (int j = 0; j < NHELD; j++)
         fail_if(held[j] == released[i]);
   }

   for (int i = 0; i < NHELD; i++) {
      for (int j = i + 1; j < NHELD; j++)
         fail_if(held[i] == held[j]);
   }

   a_h = vpi_handle_by_name("vpi_handle_reuse1.a", NULL);
   check_handle(a_h);
   check_int(get_int(a_h), 3);

   register_next();
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   check_int(nfired, NCHAIN);
   vpi_test_pass();
   return 0;
}

void vpi_handle_reuse1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}
