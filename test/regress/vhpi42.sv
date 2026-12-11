// Verilog part of vhpi42: a module instantiated as a VHDL component with
// real, string and array variables, a Verilog instance and a generate
// scope that a VHPI tool reads, writes and watches (vhpi42.vhd,
// vhpi/vhpi42.c)

module vhpi42_leaf (input logic clk, input logic [3:0] a,
                    output logic [3:0] y);
   logic [3:0] t;
   assign t = a ^ 4'b0101;
   always_ff @(posedge clk) y <= t;
endmodule

module vhpi42_v (input logic clk, input logic [3:0] d,
                 output logic [3:0] q);
   typedef struct packed { logic [1:0] a; logic b; } ps_t;
   typedef struct { int a; } us_t;

   real        rv = 1.25;
   shortreal   sr = 0.5;
   realtime    rt = 2.0;
   string      str = "hello";
   logic [7:0] mem [0:3];
   logic       bits [3:0];
   real        ra [1:0];
   logic [3:0] w = 4'b1010;
   ps_t        ps = 3'b101;
   us_t        us;

   initial begin
      mem[0] = 8'h11; mem[1] = 8'h22; mem[2] = 8'h33; mem[3] = 8'h44;
      bits[0] = 1'b0; bits[1] = 1'b1; bits[2] = 1'bz; bits[3] = 1'bx;
      ra[0] = 0.5; ra[1] = 1.5;
   end

   vhpi42_leaf sub (.clk, .a(d), .y(q));

   for (genvar i = 0; i < 2; i++) begin : g
      logic [1:0] gv = i;
   end
endmodule
