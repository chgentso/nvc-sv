// With -e and -r in one command the variable initialisers that the
// elaboration runs see the plusargs of the run

package vlog_pkg_init_run1_pk;
  bit flag = $test$plusargs("pkg_init_flag");
  int value = -1;
  bit found = $value$plusargs("pkg_init_value=%d", value);
endpackage

module vlog_pkg_init_run1_sub #(parameter int W = 4);
  import vlog_pkg_init_run1_pk::*;
  bit copy = flag;
  bit mine = $test$plusargs("pkg_init_flag");
  class item;
    logic [W-1:0] v;
  endclass
  initial #1 $display("pkg=%0d copy=%0d mine=%0d value=%0d found=%0d",
                      flag, copy, mine, value, found);
endmodule

module vlog_pkg_init_run1;
  vlog_pkg_init_run1_sub #(8) u();
endmodule
