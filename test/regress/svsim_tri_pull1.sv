module tri_single (
   input  logic       a,
   input  logic [3:0] v,
   output logic       y0,
   output logic       y1,
   output logic [3:0] yb0,
   output logic [3:0] yb1,
   output logic       yf0,
   output logic       yf1,
   output logic [3:0] yfb0,
   output logic [3:0] yfb1
);
   tri0       t0;
   tri1       t1;
   tri0 [3:0] b0;
   tri1 [3:0] b1;
   tri0       f0;
   tri1       f1;
   tri0 [3:0] fb0;
   tri1 [3:0] fb1;

   assign t0 = a;
   assign t1 = a;
   assign b0 = v;
   assign b1 = v;

   assign y0   = t0;
   assign y1   = t1;
   assign yb0  = b0;
   assign yb1  = b1;
   assign yf0  = f0;
   assign yf1  = f1;
   assign yfb0 = fb0;
   assign yfb1 = fb1;
endmodule

module tri_multi (
   input  logic a,
   input  logic b,
   output logic y0,
   output logic y1
);
   tri0 m0;
   tri1 m1;

   assign m0 = a;
   assign m0 = b;
   assign m1 = a;
   assign m1 = b;

   assign y0 = m0;
   assign y1 = m1;
endmodule

module svsim_tri_pull1;
   logic       a, b;
   logic [3:0] v;
   logic       y0, y1, yf0, yf1, m0, m1;
   logic [3:0] yb0, yb1, yfb0, yfb1;

   tri_single u_single (
      .a(a), .v(v),
      .y0(y0), .y1(y1), .yb0(yb0), .yb1(yb1),
      .yf0(yf0), .yf1(yf1), .yfb0(yfb0), .yfb1(yfb1)
   );

   tri_multi u_multi (
      .a(a), .b(b), .y0(m0), .y1(m1)
   );

   task automatic check(input string tag);
      #1;
      $display("%s: a=%b v=%b | t0=%b t1=%b b0=%b b1=%b | f=%b%b %b %b | m=%b%b",
               tag, a, v, y0, y1, yb0, yb1, yf0, yf1, yfb0, yfb1, m0, m1);
   endtask

   initial begin
      a = 1'b0; b = 1'bz; v = 4'b01zx; check("s0");
      a = 1'b1; b = 1'bz; v = 4'bzzzz; check("s1");
      a = 1'bz; b = 1'bz; v = 4'b1010; check("s2");
      a = 1'bx; b = 1'b0; v = 4'bxxxx; check("s3");
      a = 1'bz; b = 1'b1; v = 4'bz01z; check("s4");
      a = 1'b0; b = 1'b1; v = 4'b0000; check("s5");
      a = 1'b1; b = 1'b1; v = 4'b1111; check("s6");
      $finish;
   end
endmodule
