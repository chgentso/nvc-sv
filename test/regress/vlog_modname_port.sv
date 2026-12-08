// A module name is in the definitions name space (IEEE 1800-2017 3.13) and
// is not hidden by a port, net or variable of the same name
module rst (output o, input i);
  assign o = i;
endmodule

module clk_buf (output o, input i);
  assign o = ~i;
endmodule

typedef logic [3:0] nib;

// A typedef named like a module still declares a variable
module nib2 (output o, input i);
  assign o = i;
endmodule

module top (input rst, input clk_buf, output y, output z, output [3:0] w);
  wire c, d;
  nib2 nib2_i (.o(w[0]), .i(rst));   // module instance
  rst rst_I (.o(c), .i(rst));        // port named like the module
  clk_buf cb (.o(d), .i(clk_buf));   // other port, instance by array
  nib q;                             // user type declaration
  assign q = 4'b1010;
  assign w[3:1] = q[3:1];
  assign y = c;
  assign z = d;
endmodule

module vlog_modname_port;
  reg r = 0, k = 0;
  wire y, z;
  wire [3:0] w;
  top t (.rst(r), .clk_buf(k), .y(y), .z(z), .w(w));
  initial begin
    #1 r = 1;
    #1 if (y !== 1'b1 || z !== 1'b1 || w !== 4'b1011) begin
      $display("FAIL y=%b z=%b w=%b", y, z, w);
      $stop;
    end
    $display("PASSED");
  end
endmodule
