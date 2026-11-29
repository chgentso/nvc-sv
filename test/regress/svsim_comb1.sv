// Combinational bodies only: they run in svsim chunk functions with
// --sv-engine=fast and must give the values of --rtl-islands=off

module c_alu(input logic [7:0] a, b, input logic [2:0] op,
             output logic [7:0] y, output logic z, output logic [7:0] t2,
             output logic [7:0] acc, output logic [7:0] nx);
  logic [7:0] t;
  always_comb begin
    case (op)
      3'd0: y = a + b;
      3'd1: y = a - b;
      3'd2: y = a & b;
      3'd3: y = a | b;
      3'd4: y = a ^ b;
      3'd5: y = a << b[2:0];
      3'd6: y = $signed(a) >>> b[2:0];
      default: y = 'x;
    endcase
  end
  assign z = (y == 8'd0);
  // A variable written then read in the same block
  always_comb begin
    t = a * 8'd3;
    t2 = t + b;
  end
  // Reads the variable it accumulates into: it ends with the value it
  // had, which is not a new event for the block
  always_comb begin
    acc = 0;
    for (int k = 0; k < 4; k++)
      acc += a[k * 2 +: 2];
  end
  // Writes part of its output after the whole: its own writes do not
  // wake an always @* block
  always @* begin
    nx = a + b;
    if (op[0])
      nx[0] = 1'b0;
    nx = nx;
  end
endmodule

module c_dec(input logic [3:0] s, output logic [15:0] oh,
             output logic [1:0] cz, output logic [3:0] lst);
  assign oh = 16'd1 << s;
  always @* begin
    casez (s)
      4'b1???: cz = 2'd3;
      4'b01??: cz = 2'd2;
      4'b001?: cz = 2'd1;
      default: cz = 2'd0;
    endcase
  end
  always @(s or oh)            // Complete event list
    lst = s ^ oh[3:0];
  // A kernel process of the body reads a cone output through a task
  task automatic report;
    $display("%0t dec report cz=%b", $time, cz);
  endtask
  always @(cz) report();
endmodule

module c_wide(input logic [129:0] w, input logic [7:0] i,
              output logic [129:0] r, output logic [7:0] ps,
              output logic dyn, output logic [3:0] dps,
              output logic signed [69:0] sm);
  function automatic logic [129:0] rot3(input logic [129:0] v);
    return (v << 3) | (v >> 127);
  endfunction
  assign r = rot3(w) ^ {w[64:0], w[129:65]};
  assign ps = w[100 -: 8];
  assign dyn = w[i];                  // x when i is out of range
  assign dps = w[i +: 4];             // partly out of range at the top
  assign sm = $signed(w[69:0]) * -70'sd3;
endmodule

module c_inc(input logic [7:0] a, output logic [7:0] y);
  assign y = a + 8'd1;
endmodule

module c_chain(input logic [7:0] a, output logic [7:0] y,
               output logic [7:0] m);
  logic [7:0] s1, s2;
  always_comb s1 = a + 8'd1;
  always_comb s2 = s1 * 8'd3;
  c_inc u1(.a(s2), .y(m));
  c_inc u2(.a(m), .y(y));
endmodule

module svsim_comb1;
  logic [7:0] a, b, ca, i;
  logic [2:0] op;
  logic [3:0] s;
  logic [129:0] w;
  wire [7:0] y, t2, ps, cy, cm, acc, nx;
  wire z, dyn;
  wire [15:0] oh;
  wire [1:0] cz;
  wire [3:0] lst, dps;
  wire [129:0] r;
  wire signed [69:0] sm;

  c_alu   u_alu(.a, .b, .op, .y, .z, .t2, .acc, .nx);
  c_dec   u_dec(.s, .oh, .cz, .lst);
  c_wide  u_wide(.w, .i, .r, .ps, .dyn, .dps, .sm);
  c_chain u_chain(.a(ca), .y(cy), .m(cm));

  task show;
    $display("%0t alu y=%h z=%b t2=%h acc=%h nx=%h dec oh=%h cz=%b lst=%b",
             $time, y, z, t2, acc, nx, oh, cz, lst);
    $display("%0t wide r=%h ps=%h dyn=%b dps=%b sm=%h chain y=%h m=%h",
             $time, r, ps, dyn, dps, sm, cy, cm);
  endtask

  always @(cy) $display("%0t cy changed to %h", $time, cy);

  initial begin
    #1 show;
    a = 8'h35; b = 8'h03; op = 3'd0; s = 4'd0; ca = 8'd0; i = 8'd0;
    w = {2'b10, 64'h0123456789abcdef, 64'hfedcba9876543210};
    #1 show;
    op = 3'd1; s = 4'b0101; ca = 8'd7; i = 8'd127;
    #1 show;
    op = 3'd6; a = 8'h96; b = 8'h02; s = 4'b0011; i = 8'd128;
    #1 show;
    op = 3'd7; s = 4'b1x00; i = 8'd200; ca = 8'bx;
    #1 show;
    a = 8'bz; op = 3'd4; s = 4'bzzzz; i = 8'bx; w[3:0] = 4'bxz10;
    #1 show;
    a = 8'hff; b = 8'h01; op = 3'd0; s = 4'd15; i = 8'd5; ca = 8'd85;
    w = '1;
    #1 show;
    op = 3'd5; b = 8'h07; s = 4'd9; i = 8'd129; ca = 8'd86;
    w = 130'h0;
    #1 show;
    $finish;
  end
endmodule
