// A conditional expression whose operands have the same packed structure
// or union type is integral: it is evaluated at the larger of its own width
// and the width of the context (IEEE 1800-2017 11.4.11, 11.6.1), also
// as the operand of a shift assigned to a narrower part select.
module vlog_condpacked1_dut(input logic clk, input logic c, input logic signed [0:0] sx,
             output logic [36:0] r2o, output logic [15:0] b, output logic [39:0] w,
             output logic [7:0] un, output logic eq);
  typedef struct packed { logic signed [6:0] f0; logic signed [16:0] f1; logic [11:0] f2; logic [0:0] f3; } st_t;
  typedef union packed { logic [11:0] a; struct packed { logic [5:0] h, l; } p; } un_t;
  st_t r2, s2;
  un_t ua, ub;
  initial r2 = 37'b0010011101001001001001101101000001101;
  assign s2 = 37'h1555555555;
  assign ua = 12'hf0f;
  assign ub = 12'h0f0;
  always_ff @(posedge clk) r2[8 +: 16] <= ((sx ? r2 : r2) >> 1);
  assign r2o = r2;
  assign b = (c ? s2 : r2) >> 3;
  assign w = (c ? s2 : r2) + 40'h1;
  assign un = (c ? ua : ub) >> 4;
  assign eq = (c ? s2 : s2) == 37'h1555555555;
endmodule
module vlog_condpacked1;
  logic clk = 0, c = 1;
  logic signed [0:0] sx;
  wire [36:0] r2o; wire [15:0] b; wire [39:0] w; wire [7:0] un; wire eq;
  vlog_condpacked1_dut d(.*);
  initial begin
    #1 clk = 1; #1 clk = 0; #1 clk = 1;
    #1 $display("r2 %b b %h w %h un %h eq %b", r2o, b, w, un, eq);
    c = 0;
    #1 $display("r2 %b b %h w %h un %h eq %b", r2o, b, w, un, eq);
  end
endmodule
