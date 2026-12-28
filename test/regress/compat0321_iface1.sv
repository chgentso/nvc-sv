// Interface instance array port connected to a reversed-direction unpacked
// array slice and to a slice of an interface instance array.
interface compat0321_iface(input int primsig);
  int data;
endinterface

module compat0321_iface_sub(
  input logic clk,
  compat0321_iface infc
);
  int internal;
  always_comb internal = infc.data;
endmodule

module compat0321_param_slice #(parameter int N = 3) (output int out_sum);
  int a[N];
  int b[N];
  initial begin
    a[N-1:0] = '{1, 2, 3};
    b[N-1:0] = a[N-1:0];
    out_sum = b[0] * 100 + b[1] * 10 + b[2];
  end
endmodule

module compat0321_iface1;
  logic clk = 0;
  int primsig[3];
  int psum;
  compat0321_iface iinst[3] (primsig[2:0]);
  compat0321_iface_sub sub01[2] (.clk, .infc(iinst[0:1]));
  compat0321_iface_sub sub2 (.clk, .infc(iinst[2]));
  compat0321_param_slice #(3) ps (.out_sum(psum));

  initial begin
    primsig[0] = 30;
    primsig[1] = 31;
    primsig[2] = 32;
    iinst[0].data = 10;
    iinst[1].data = 11;
    iinst[2].data = 12;
    #1;
    if (iinst[0].primsig != 30 || iinst[1].primsig != 31
        || iinst[2].primsig != 32)
      $fatal(1, "interface port slice %0d %0d %0d",
             iinst[0].primsig, iinst[1].primsig, iinst[2].primsig);
    if (sub01[0].internal != 10 || sub01[1].internal != 11
        || sub2.internal != 12)
      $fatal(1, "interface instance slice %0d %0d %0d",
             sub01[0].internal, sub01[1].internal, sub2.internal);
    if (psum != 123)
      $fatal(1, "param reversed slice sum=%0d", psum);
    $display("PASSED");
    $finish;
  end
endmodule
