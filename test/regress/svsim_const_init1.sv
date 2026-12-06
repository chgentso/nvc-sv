module cfg_mux #(
   parameter     MODE = "a",
   parameter int POL  = 0
) (
   input  logic a,
   input  logic b,
   input  logic c,
   output logic y
);
   reg [1:0] mode_sel;
   reg       inv;

   initial begin
      if (MODE == "a") begin
         mode_sel = 2'd0;
      end
      else if (MODE == "b") begin
         mode_sel = 2'd1;
      end
      else begin
         $display("BAD MODE");
         mode_sel = 2'd3;
      end

      if (POL == 0)
         inv = 1'b0;
      else if (POL == 1)
         inv = 1'b1;
      else begin
         $display("BAD POL");
         inv = 1'b0;
      end
   end

   always @(a or b or c) begin
      logic tmp;
      case (mode_sel)
         2'd0:    tmp = a & b;
         2'd1:    tmp = b | c;
         default: tmp = a ^ c;
      endcase
      y = inv ? ~tmp : tmp;
   end
endmodule

module svsim_const_init1;
   logic a, b, c;
   logic ya, yb, ybad;

   cfg_mux #(.MODE("a"), .POL(0)) u_a   (.a(a), .b(b), .c(c), .y(ya));
   cfg_mux #(.MODE("b"), .POL(1)) u_b   (.a(a), .b(b), .c(c), .y(yb));
   cfg_mux #(.MODE("z"), .POL(0)) u_bad (.a(a), .b(b), .c(c), .y(ybad));

   initial begin
      #1 $display("t1: a=%b b=%b c=%b | ya=%b yb=%b ybad=%b", a, b, c, ya, yb, ybad);
      a = 1'b0; b = 1'b0; c = 1'b0;
      #1 $display("t2: a=%b b=%b c=%b | ya=%b yb=%b ybad=%b", a, b, c, ya, yb, ybad);
      a = 1'b1; b = 1'b1; c = 1'b0;
      #1 $display("t3: a=%b b=%b c=%b | ya=%b yb=%b ybad=%b", a, b, c, ya, yb, ybad);
      a = 1'b0; b = 1'b0; c = 1'b1;
      #1 $display("t4: a=%b b=%b c=%b | ya=%b yb=%b ybad=%b", a, b, c, ya, yb, ybad);
      a = 1'b1; b = 1'b0; c = 1'b1;
      #1 $display("t5: a=%b b=%b c=%b | ya=%b yb=%b ybad=%b", a, b, c, ya, yb, ybad);
      $finish;
   end
endmodule
