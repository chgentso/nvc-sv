#include "vpi_test.h"

// Elements of packed arrays of structs/unions/enums on input net ports
// preserve their element VPI type (vpi_packed_net1.sv)

static PLI_INT32 start_of_sim(p_cb_data cb)
{
   vpiHandle i_pkt_arr = vpi_test_lookup("vpi_packed_net1.i_pkt_arr2d");
   check_int(vpi_get(vpiNetType, i_pkt_arr), vpiWire);

   vpiHandle i_pkt_0 = vpi_handle_by_index(i_pkt_arr, 0);
   check_handle(i_pkt_0);
   check_int(vpi_get(vpiType, i_pkt_0), vpiNet);

   vpiHandle i_pkt_00 = vpi_handle_by_index(i_pkt_0, 0);
   check_handle(i_pkt_00);
   check_int(vpi_get(vpiType, i_pkt_00), vpiStructVar);
   check_int(vpi_get(vpiSize, i_pkt_00), 17);

   int nmembers = 0;
   vpiHandle it = vpi_iterate(vpiMember, i_pkt_00);
   for (vpiHandle m; it != NULL && (m = vpi_scan(it)); )
      nmembers++;
   check_int(nmembers, 2);

   vpiHandle o_pkt_00 = vpi_test_lookup("vpi_packed_net1.o_pkt_arr2d[0][0]");
   check_int(vpi_get(vpiType, o_pkt_00), vpiStructVar);

   vpiHandle i_union_00 = vpi_test_lookup("vpi_packed_net1.i_union_arr2d[0][0]");
   check_int(vpi_get(vpiType, i_union_00), vpiUnionVar);
   check_int(vpi_get(vpiSize, i_union_00), 16);

   vpiHandle i_enum_00 = vpi_test_lookup("vpi_packed_net1.i_enum_arr2d[0][0]");
   check_int(vpi_get(vpiType, i_enum_00), vpiEnumVar);
   check_int(vpi_get(vpiSize, i_enum_00), 2);

   vpiHandle i_byte_00 = vpi_test_lookup("vpi_packed_net1.i_byte_arr2d[0][0]");
   check_int(vpi_get(vpiType, i_byte_00), vpiNet);
   check_int(vpi_get(vpiSize, i_byte_00), 8);
   check_int(vpi_get(vpiNetType, i_byte_00), vpiWire);

   return 0;
}

static PLI_INT32 end_of_sim(p_cb_data cb)
{
   vpi_test_pass();
   return 0;
}

void vpi_packed_net1_startup(void)
{
   vpi_test_cb(cbStartOfSimulation, start_of_sim, 0, NULL);
   vpi_test_cb(cbEndOfSimulation, end_of_sim, 0, NULL);
}
