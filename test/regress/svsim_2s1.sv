// 2-state variants of svsim cones: unknown inputs, unknown or out of
// range indices, division by zero, x literals, casez with unknown bits
// and uninitialised memory rows run the exact cone code

module s2_alu (input clk, input [7:0] a, b, input [2:0] sel,
               input [1:0] idx, output reg [7:0] y, output [7:0] z,
               output reg [7:0] q, output [7:0] m, output reg [3:0] cz,
               output w, output [7:0] t, output reg [64:0] wide,
               output reg [7:0] acc2, output [7:0] lo);
   always_comb
      case (sel)
        3'd0: y = a + b;
        3'd1: y = a / b;
        3'd2: y = a % b;
        3'd3: y = a - b;
        default: y = {8{1'bx}};
      endcase

   reg [7:0] arr [0:3];   // Uninitialised rows read x
   assign m = arr[idx];
   always @(posedge clk) if (sel == 3'd5) arr[idx] <= a;

   assign z = a >> b[2:0];
   always @(posedge clk) q <= y ^ m;

   always_comb
      casez (a[3:0])
        4'b1???: cz = 4'd1;
        4'b01??: cz = 4'd2;
        4'b001?: cz = 4'd3;
        default: cz = 4'd4;
      endcase

   assign w = a[b];   // Out of range for b > 7

   reg [7:0] tmp;
   always_comb begin
      tmp = a & b;
      tmp[idx] = 1'b1;
   end
   assign t = tmp;

   always_comb
      case (sel)
        3'd0: wide = {57'd0, a} * {57'd0, b};
        3'd1: wide = {1'b1, 56'd0, a};
        default: wide = {65{1'bx}};
      endcase

   // A deopt after a store of the cone: the exact variant stores the same
   // value again
   reg [7:0] o1;
   always_comb begin
      o1 = a + 8'd1;
      acc2 = (sel == 3'd6) ? {8{1'bx}} : o1 ^ b;
   end

   // A latch form
   reg [7:0] lat;
   always @* if (sel[0]) lat = a ^ (sel[1] ? 8'bx : b);

   // Reads a variable before it assigns it, then may leave for the exact
   // variant: the variable is put back first
   reg [7:0] rb, rx, ry;
   always @* begin
      rx = rb;
      rb = a;
      ry = (sel[1] & sel[2]) ? 8'bx : rb ^ b;
   end
   assign lo = lat ^ rx ^ ry;
endmodule

module s2_next (input clk, input [7:0] d, output reg [7:0] r, output [7:0] s);
   always @(posedge clk) r <= d + 8'd1;
   assign s = r & d;
endmodule

module svsim_2s1;
   reg clk = 0;
   reg [7:0] a, b;
   reg [2:0] sel;
   reg [1:0] idx;
   wire [7:0] y, z, q, m, t, acc2, r, s, lo;
   wire [3:0] cz;
   wire [64:0] wide;
   wire w;
   s2_alu u(clk, a, b, sel, idx, y, z, q, m, cz, w, t, wide, acc2, lo);
   s2_next n(clk, y, r, s);
   always #5 clk = ~clk;
   integer i;
   initial begin
      a = 8'd5; b = 8'd3; sel = 0; idx = 0;
      #2;
      for (i = 0; i < 64; i = i + 1) begin
         #10;
         case (i % 16)
           0: begin a = 8'h5a + i; b = 8'h13 * i; sel = i % 8; idx = i % 4; end
           1: b = 0;
           2: a = 8'bx0101010;
           3: idx = 2'bx1;
           4: sel = 3'bz01;
           5: begin a = 8'h9c - i; b = 8'd200; sel = 5; end
           6: b = 8'd2;
           7: begin sel = 4; idx = 1; end
           8: a = 8'b1010zzzz;
           9: begin a = 8'h33; b = 8'h0f; sel = 5; idx = 3; end
           10: sel = 1;
           11: b = 8'bxxxxxxxx;
           12: begin b = 8'd7; sel = 2; end
           13: begin idx = 2'bzz; sel = 6; end
           14: begin a = 8'h21 + i; idx = 2; sel = 5; end
           15: sel = 0;
         endcase
      end
      $finish;
   end
   always @(negedge clk)
      $display("%t a=%b b=%b sel=%b idx=%b y=%b z=%b q=%b m=%b cz=%b w=%b t=%b wide=%h acc2=%b lo=%b r=%b s=%b",
               $time, a, b, sel, idx, y, z, q, m, cz, w, t, wide, acc2, lo, r, s);
endmodule
