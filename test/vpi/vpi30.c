#include "vpi_test.h"

static int read_int(vpiHandle h)
{
   s_vpi_value val = { .format = vpiIntVal };
   vpi_get_value(h, &val);
   check_error();
   return val.value.integer;
}

static PLI_INT32 at_5ns(p_cb_data cb)
{
   vpiHandle leaf_y = vpi_test_lookup("vpi30.u_mid.u_leaf.y");
   check_int(read_int(leaf_y), 6);
   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   vpiHandle it = vpi_iterate(vpiModule, NULL);
   check_handle(it);
   vpiHandle top = vpi_scan(it);
   check_handle(top);
   fail_unless(vpi_scan(it) == NULL);
   check_string(vpi_get_str(vpiName, top), "vpi30");

   // The VHDL child is not a vpiModule, it is a vpiForeignInst
   fail_unless(vpi_iterate(vpiModule, top) == NULL);

   it = vpi_iterate(vpiForeignInst, top);
   check_handle(it);
   vpiHandle mid = vpi_scan(it);
   check_handle(mid);
   fail_unless(vpi_scan(it) == NULL);
   check_int(vpi_get(vpiType, mid), vpiForeignInst);
   check_string(vpi_get_str(vpiFullName, mid), "vpi30.u_mid");
   check_string(vpi_get_str(vpiDefName, mid), "VPI30_MID");

   // vpiInstance and vpiInternalScope include vpiForeignInst
   it = vpi_iterate(vpiInstance, top);
   check_handle(it);
   fail_unless(vpi_compare_objects(vpi_scan(it), mid));
   fail_unless(vpi_scan(it) == NULL);

   it = vpi_iterate(vpiInternalScope, top);
   check_handle(it);
   fail_unless(vpi_compare_objects(vpi_scan(it), mid));
   fail_unless(vpi_scan(it) == NULL);

   fail_unless(vpi_compare_objects(vpi_handle_by_name("u_mid", top), mid));
   fail_unless(vpi_compare_objects(vpi_handle_by_name("vpi30.u_mid", NULL),
                                   mid));

   // VHDL signals inside u_mid remain VHPI-only
   fail_unless(vpi_handle_by_name("vpi30.u_mid.d", NULL) == NULL);
   vpi_chk_error(NULL);
   fail_unless(vpi_iterate(vpiNet, mid) == NULL);

   // The Verilog leaf below u_mid is visible through iteration and lookup
   it = vpi_iterate(vpiModule, mid);
   check_handle(it);
   vpiHandle leaf = vpi_scan(it);
   check_handle(leaf);
   fail_unless(vpi_scan(it) == NULL);
   check_int(vpi_get(vpiType, leaf), vpiModule);
   check_string(vpi_get_str(vpiFullName, leaf), "vpi30.u_mid.U_LEAF");
   fail_unless(vpi_iterate(vpiForeignInst, mid) == NULL);

   it = vpi_iterate(vpiInstance, mid);
   check_handle(it);
   fail_unless(vpi_compare_objects(vpi_scan(it), leaf));
   fail_unless(vpi_scan(it) == NULL);

   fail_unless(vpi_compare_objects(vpi_handle_by_name("u_leaf", mid), leaf));
   fail_unless(vpi_compare_objects(vpi_handle_by_name("vpi30.u_mid.u_leaf",
                                                      NULL), leaf));
   check_handle(vpi_handle_by_name("vpi30.u_mid.u_leaf.y", NULL));

   vpi_test_cb(cbAfterDelay, at_5ns, 5, NULL);
   return 0;
}

void vpi30_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}
