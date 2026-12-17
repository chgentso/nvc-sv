// A unit with an error does not hide the units after it: the package
// is still visible to the module which imports it

module vlog_anacont1_bad;
  typedef struct packed { logic a; } s_t;
  s_t s = '{nofield: 1};
endmodule

package vlog_anacont1_pkg;
  typedef logic [3:0] n_t;
endpackage

module vlog_anacont1 import vlog_anacont1_pkg::*;;
  n_t x;
endmodule
