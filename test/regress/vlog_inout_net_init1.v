module vlog_inout_net_init1_sub(p, sel, out);
   inout [1:0] p;
   input sel;
   output [1:0] out;
   wire [1:0] w = sel ? 2'b10 : 2'b01;
   wire [1:0] p = w;
   assign out = p;
endmodule

module vlog_inout_net_init1;
   wire a, b;
   wire [2:0] wide;
   reg sel = 1'b0;
   wire [1:0] o1, o2;

   vlog_inout_net_init1_sub u1(.p({a, b}), .sel(sel), .out(o1));
   vlog_inout_net_init1_sub u2(.p(wide), .sel(sel), .out(o2));

   initial begin
      #1;
      if (o1 !== 2'b01 || {a, b} !== 2'b01)
         $fatal(1, "u1 sel=0: o1=%b ab=%b", o1, {a, b});
      if (o2 !== 2'b01 || wide[1:0] !== 2'b01)
         $fatal(1, "u2 sel=0: o2=%b wide=%b", o2, wide);
      sel = 1'b1;
      #1;
      if (o1 !== 2'b10 || {a, b} !== 2'b10)
         $fatal(1, "u1 sel=1: o1=%b ab=%b", o1, {a, b});
      if (o2 !== 2'b10 || wide[1:0] !== 2'b10)
         $fatal(1, "u2 sel=1: o2=%b wide=%b", o2, wide);
      $display("PASSED");
      $finish;
   end
endmodule
