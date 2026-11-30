// An always_comb block with unique or priority checks reports again only
// when a value of its implicit sensitivity list changes (IEEE 1800-2017
// 9.2.2.2), as without --sv-engine=fast: not when a bit of a vector
// outside the selected part changes, nor another element of an unpacked
// array.  Two non-blocking assignments to a register in one time step,
// the second restoring the old value, are two update events: the block
// reading the bits they change reports again.  A block with a variable
// index into an unpacked array is not run by the engine.

module svsim_guard1_dut (input logic clk, input logic [7:0] a,
                         input logic [1:0] i0, input logic [1:0] ix,
                         input logic [1:0] k,
                         output logic [3:0] y, output logic [3:0] w,
                         output logic [3:0] v, output logic [3:0] g,
                         output logic z,
                         output logic [7:0] q);
  logic       sel;                     // Never assigned: always violates
  logic [3:0] mem [0:3];
  logic [7:0] r;
  always_comb begin
    y = a[4:1];
    priority case (sel)
      1'b1: y = 4'd0;
    endcase
  end
  always_comb begin
    w = mem[1];
    unique case (sel)
      1'b1: w = 4'd0;
    endcase
  end
  always_comb begin
    v = mem[ix];                       // Sensitive to the whole of mem
    unique0 case (sel)
      1'b1: v = 4'd1;
      1'b0: v = 4'd2;
      default: v = 4'd3;
    endcase
    priority if (sel) v = 4'd4;
  end
  always_comb begin
    z = a[ix];                         // Sensitive to the whole of a and ix
    unique if (sel) z = 1'b1;
  end
  always_comb begin
    g = r[5:2];
    priority case (k)                  // k is 3: always violates
      2'd0: g = 4'd0;
    endcase
  end
  always_ff @(posedge clk) begin
    mem[i0] <= a[3:0];
    q <= {6'd0, i0};
  end
  always_ff @(negedge clk) begin
    r <= 8'bxxxxxxxx;
    r <= 8'h00;
  end
endmodule

module svsim_guard1;
  logic clk = 0;
  logic [7:0] a = 8'h00;
  logic [1:0] i0 = 2'd0, ix = 2'd2, k = 2'd3;
  wire [3:0] y, w, v, g;
  wire z;
  wire [7:0] q;
  always @(y or w or v or g or z or q)
    $display("%0t y=%b w=%b v=%b g=%b z=%b q=%h", $time, y, w, v, g, z, q);
  svsim_guard1_dut d (.*);
  always #5 clk = ~clk;
  initial begin
    #3 a = 8'h01;       // Only a[0]: y's block does not run
    #10 a = 8'h03;      // a[1]: runs
    #10 i0 = 2'd2;      // mem[0] written with the same value, then mem[2]
    #10 i0 = 2'd1;      // mem[1] changes at 35
    #10 a = 8'h13;      // a[4], mem[1] changes at 45
    #10 i0 = 2'd3;
    #10 $finish;
  end
endmodule
