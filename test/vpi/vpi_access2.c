#include "vpi_test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *last_error(const char *what)
{
   s_vpi_error_info info;
   if (!vpi_chk_error(&info)) {
      vpi_test_fail(__FILE__, __LINE__, "%s: no error", what);
      return NULL;
   }

   return strdup(info.message);
}

static void expect_same_error(const char *what, const char *first)
{
   char *again = last_error(what);
   if (again != NULL && strcmp(again, first) != 0)
      vpi_test_fail(__FILE__, __LINE__, "%s: error changed: %s", what, again);
   free(again);
}

static int get_int(vpiHandle h)
{
   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(h, &val);
   check_error();
   return val.value.integer;
}

static PLI_INT32 at_30ns(p_cb_data cb)
{
   // A visible signal: every read succeeds
   vpiHandle r = vpi_test_lookup("vpi_access2.r");
   const int r0 = get_int(r);
   for (int i = 0; i < 1000; i++)
      check_int(get_int(r), r0);

   // A bit of it after the whole signal was read
   vpiHandle r0bit = vpi_handle_by_index(r, 0);
   check_handle(r0bit);
   check_int(get_int(r0bit), r0 & 1);

   // Read, then write, then read again
   s_vpi_value put = { .format = vpiIntVal, .value.integer = 100 };
   vpi_put_value(r, &put, NULL, vpiNoDelay);
   check_error();
   check_int(get_int(r), 100);

   // The constant variable can be read many times but never written
   vpiHandle k = vpi_test_lookup("vpi_access2.k");
   for (int i = 0; i < 10; i++)
      check_int(get_int(k), 5);

   put.value.integer = 9;
   vpi_put_value(k, &put, NULL, vpiNoDelay);
   char *kmsg = last_error("put k");
   if (kmsg != NULL) {
      vpi_printf("put k: %s\n", kmsg);
      for (int i = 0; i < 3; i++) {
         vpi_put_value(k, &put, NULL, vpiNoDelay);
         expect_same_error("put k again", kmsg);
      }
      free(kmsg);
   }
   check_int(get_int(k), 5);

   // A hidden signal: the same error on every read
   vpiHandle t1 = vpi_test_lookup("vpi_access2.u0.t1");
   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(t1, &val);
   char *tmsg = last_error("get u0.t1");
   if (tmsg != NULL) {
      vpi_printf("get u0.t1: %s\n", tmsg);
      for (int i = 0; i < 3; i++) {
         vpi_get_value(t1, &val);
         expect_same_error("get u0.t1 again", tmsg);
      }

      vpiHandle bit = vpi_handle_by_index(t1, 1);
      if (bit != NULL) {
         vpi_get_value(bit, &val);
         expect_same_error("get u0.t1[1]", tmsg);
      }
      free(tmsg);
   }

   // The visible signal is still readable after the errors
   check_int(get_int(r), 100);
   return 0;
}

static PLI_INT32 on_start(p_cb_data cb)
{
   vpi_test_cb(cbAfterDelay, at_30ns, 30, NULL);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_access2_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}
