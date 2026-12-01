module gen_unique_leaf #(
   parameter int N = 2
) (
   input  logic [1:0] sel,
   input  logic [7:0] a,
   output logic [7:0] y0,
   output logic [7:0] y1
);
   genvar i;
   generate
      for (i = 0; i < N; i++) begin : g_lane
         logic [7:0] lane_y;
         always_comb begin
            int bias;
            bias = i * 4;
            unique case (sel)
               2'd0: lane_y = a + bias[7:0];
               2'd1: lane_y = a ^ bias[7:0];
            endcase
            unique if (sel == 2'd0)
               lane_y = lane_y + 8'd1;
            else if (sel == 2'd1)
               lane_y = lane_y + 8'd2;
         end
         if (i == 0)
            assign y0 = lane_y;
         else
            assign y1 = lane_y;
      end
   endgenerate
endmodule

module svsim_elab_mir2;
   logic [1:0] sel;
   logic [7:0] a, b;
   logic [7:0] y0a, y1a, y0b, y1b;

   gen_unique_leaf #(2) u0 (.sel, .a(a), .y0(y0a), .y1(y1a));
   gen_unique_leaf #(2) u1 (.sel, .a(b), .y0(y0b), .y1(y1b));

   initial begin
      sel = 2'd0;
      a = 8'h10;
      b = 8'h20;
      #1;
      $display("t1 y=%02x,%02x,%02x,%02x", y0a, y1a, y0b, y1b);
      sel = 2'd3;
      #1;
      $display("t2 y=%02x,%02x,%02x,%02x", y0a, y1a, y0b, y1b);
      $finish;
   end
endmodule
