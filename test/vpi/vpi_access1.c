#include "vpi_test.h"

#include <stdio.h>
#include <string.h>

static void expect_hidden(const char *what)
{
   s_vpi_error_info info;
   if (!vpi_chk_error(&info))
      vpi_test_fail(__FILE__, __LINE__, "%s: no error", what);
   else
      vpi_printf("%s: %s\n", what, info.message);
}

static int get_int(vpiHandle h)
{
   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(h, &val);
   check_error();
   return val.value.integer;
}

static PLI_INT32 on_change(p_cb_data cb)
{
   return 0;
}

static PLI_INT32 at_30ns(p_cb_data cb)
{
   // Visible: read by procedural code, hierarchical reference
   check_int(get_int(vpi_test_lookup("vpi_access1.din")), 3);
   vpi_printf("u1.t2 = %d\n", get_int(vpi_test_lookup("vpi_access1.u1.t2")));

   // Hidden: the handle exists but the value cannot be read
   vpiHandle t1 = vpi_test_lookup("vpi_access1.u0.t1");
   check_string(vpi_get_str(vpiFullName, t1), "vpi_access1.u0.t1");

   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(t1, &val);
   expect_hidden("get u0.t1");

   // The same body in another instance: hidden there too
   vpi_get_value(vpi_test_lookup("vpi_access1.u0.t2"), &val);
   expect_hidden("get u0.t2");

   // A bit of a hidden vector
   vpiHandle bit = vpi_handle_by_index(t1, 0);
   if (bit != NULL) {
      vpi_get_value(bit, &val);
      expect_hidden("get u0.t1[0]");
   }

   s_vpi_value put = { .format = vpiIntVal, .value.integer = 7 };
   vpi_put_value(vpi_test_lookup("vpi_access1.w"), &put, NULL, vpiNoDelay);
   expect_hidden("put w");

   static s_vpi_value cbval = { .format = vpiIntVal };
   s_cb_data cbd = {
      .reason = cbValueChange,
      .cb_rtn = on_change,
      .obj    = vpi_test_lookup("vpi_access1.u1.t1"),
      .value  = &cbval,
   };
   fail_unless(vpi_register_cb(&cbd) == NULL);
   expect_hidden("cb u1.t1");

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

void vpi_access1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, on_start, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, on_end, 0, NULL);
}
