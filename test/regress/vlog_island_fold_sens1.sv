module comb_fold_dut #(
   parameter int HAS_OPT = 0,
   parameter int MODE    = 0
) (
   input  logic [7:0] a,
   input  logic [7:0] b,
   input  logic [7:0] dead_a,
   input  logic [7:0] dead_b,
   input  logic       sel0,
   input  logic       sel1,
   output logic [7:0] y
);
   if (MODE == 0) begin : gen_comb
      always_comb begin
         y = a;
         if (HAS_OPT == 1) begin
            y = dead_a ^ dead_b;
         end
         case (MODE)
            1: y = dead_b;
            default: ;
         endcase
         unique case (1'b1)
            sel0: y = a + b;
            sel1: y = a - b;
            default: ;
         endcase
      end
   end
endmodule

module vlog_island_fold_sens1;
   logic [7:0] a, b, dead_a, dead_b, y;
   logic       sel0, sel1;

   comb_fold_dut #(.HAS_OPT(0), .MODE(0)) dut (
      .a(a), .b(b), .dead_a(dead_a), .dead_b(dead_b),
      .sel0(sel0), .sel1(sel1), .y(y)
   );

   initial begin
      a = 8'h20; b = 8'h05; dead_a = 8'h11; dead_b = 8'h22;
      sel0 = 1'b1; sel1 = 1'b0;
      #1 $display("t1: y=%02h", y);
      // Toggling dead inputs from folded-away branches must not change y
      // or cause spurious unique-case violations
      dead_a = 8'hff; dead_b = 8'haa;
      #1 $display("t2: y=%02h", y);
      sel0 = 1'b0; sel1 = 1'b1;
      #1 $display("t3: y=%02h", y);
      a = 8'h40; b = 8'h10; sel0 = 1'b0; sel1 = 1'b0;
      #1 $display("t4: y=%02h", y);
      // Trigger a real unique case violation (both sel0 and sel1 set)
      sel0 = 1'b1; sel1 = 1'b1;
      #1 $display("t5: y=%02h", y);
      $finish;
   end
endmodule
