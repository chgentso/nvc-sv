`timescale 1ps/1ps
module mixed_weak_strength_mid(
  inout wire p_h,
  inout wire p_l,
  inout wire p_w,
  output wire [2:0] sv_out
);
  assign (weak1, weak0) p_h = 1'b1;
  assign (weak1, weak0) p_l = 1'b0;
  assign (weak1, weak0) p_w = 1'bx;

  wire vo_h, vo_l, vo_w;
  wire [2:0] vo_vec;

  mixed_weak_strength_vhdl u_vhdl(
    .i_h(p_h),
    .i_l(p_l),
    .i_w(p_w),
    .o_h(vo_h),
    .o_l(vo_l),
    .o_w(vo_w),
    .o_vec(vo_vec)
  );

  assign (weak1, weak0) sv_out = 3'b10x;

  initial begin
    #500;
    if ($sformatf("%v %v %v", vo_h, vo_l, vo_w) != "We1 We0 WeX") begin
      $display("FAIL sv scalar: %v %v %v", vo_h, vo_l, vo_w);
      $finish;
    end
    if ($sformatf("%v %v %v", vo_vec[2], vo_vec[1], vo_vec[0]) != "We1 We0 WeX") begin
      $display("FAIL sv vec: %v %v %v", vo_vec[2], vo_vec[1], vo_vec[0]);
      $finish;
    end
    $display("SV_PASSED");
  end
endmodule
