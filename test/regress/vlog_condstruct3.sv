// A conditional expression of unpacked structures and of arrays of them
// in combinational logic (IEEE 1800-2017 11.4.11): with an x condition
// a structure which differs is the default value of its type, x for a
// four-state member and 0 for a two-state one.
module vlog_condstruct3_dut(input logic c, input logic [3:0] k,
                            output logic [3:0] f0, f1, g0, b0);
  typedef struct { logic [3:0] f; bit [3:0] b; } st_t;
  st_t sa, sb, sr;
  st_t aa [2], ab [2], ar [2];
  assign sa.f = 4'b1010;
  assign sa.b = 4'b0011;
  assign sb.f = k;
  assign sb.b = 4'b0011;
  assign aa[0].f = 4'b0001;
  assign aa[0].b = 4'b0001;
  assign aa[1].f = 4'b0101;
  assign aa[1].b = 4'b0101;
  assign ab[0].f = 4'b0001;
  assign ab[0].b = 4'b0001;
  assign ab[1].f = k;
  assign ab[1].b = 4'b0101;
  always_comb sr = c ? sa : sb;
  always_comb ar = c ? aa : ab;
  assign f0 = sr.f;
  assign b0 = sr.b;
  assign f1 = ar[0].f;
  assign g0 = ar[1].f;
endmodule

module vlog_condstruct3;
  logic c;
  logic [3:0] k = 4'b1100;
  wire [3:0] f0, f1, g0, b0;
  vlog_condstruct3_dut d(.*);
  initial begin
    c = 1;
    #1 $display("c=%b: %b %b %b %b", c, f0, b0, f1, g0);
    c = 0;
    #1 $display("c=%b: %b %b %b %b", c, f0, b0, f1, g0);
    c = 1'bx;
    #1 $display("c=%b: %b %b %b %b", c, f0, b0, f1, g0);
    k = 4'b1010;
    #1 $display("c=%b: %b %b %b %b", c, f0, b0, f1, g0);
    k = 4'b0101;
    #1 $display("c=%b: %b %b %b %b", c, f0, b0, f1, g0);
  end
endmodule
