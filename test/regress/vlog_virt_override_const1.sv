package virt_ovr_pkg;
  localparam int W = 8;
  class Base;
    virtual function bit [8-1:0] get_addr();
      return 8'h11;
    endfunction
    virtual function bit [W-1:0] get_data();
      return 8'h22;
    endfunction
  endclass
endpackage

package virt_ovr_sub_pkg;
  import virt_ovr_pkg::*;
  localparam int SUB_W = 8;
  class Sub extends Base;
    virtual function bit [8-1:0] get_addr();
      return 8'h33;
    endfunction
    virtual function bit [SUB_W-1:0] get_data();
      return 8'h44;
    endfunction
  endclass
  class Sub2 extends Sub;
    virtual function bit [7:0] get_data();
      return 8'h55;
    endfunction
  endclass
endpackage

module vlog_virt_override_const1;
  import virt_ovr_pkg::*;
  import virt_ovr_sub_pkg::*;
  initial begin
    Base b;
    Sub s = new();
    Sub2 s2 = new();
    b = s;
    if (b.get_addr() !== 8'h33 || b.get_data() !== 8'h44)
      $fatal(1, "sub mismatch");
    b = s2;
    if (b.get_data() !== 8'h55)
      $fatal(1, "sub2 mismatch");
    $display("PASSED");
  end
endmodule
