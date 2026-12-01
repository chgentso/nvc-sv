import svsim_elab_mir_mixed1_pkg::*;

module svsim_elab_mir_mixed1_core (
   input  logic       clk,
   input  logic       rst_n,
   input  logic [7:0] din,
   output logic [7:0] q
);
   logic [7:0] c1, c2;
   assign c1 = din ^ 8'h33;
   assign c2 = {c1[6:0], c1[7]} + 8'd5;

   always_ff @(posedge clk or negedge rst_n) begin
      if (!rst_n)
         q <= 8'h00;
      else
         q <= q + c2;
   end
endmodule

module svsim_elab_mir_mixed1_leaf (
   input  logic       clk,
   input  logic       rst_n,
   input  logic [7:0] din,
   output logic [7:0] q,
   output logic       v
);
   logic [7:0] s1, s2, core_q;
   assign s1 = din ^ 8'h5a;
   assign s2 = (s1 << 1) | {7'b0, s1[7]};

   svsim_elab_mir_mixed1_core u_core (
      .clk   (clk),
      .rst_n (rst_n),
      .din   (s2),
      .q     (core_q)
   );

   always_ff @(posedge clk or negedge rst_n) begin
      if (!rst_n) begin
         q <= 8'h00;
         v <= 1'b0;
      end else begin
         q <= q + core_q + s2 + 8'd3;
         v <= ^(core_q ^ s2);
      end
   end
endmodule

module svsim_elab_mir_mixed1;
   logic       clk = 1'b0;
   logic       rst_n = 1'b0;
   logic [7:0] din = 8'h10;
   t_out_rec   out_rec;

   always #5 clk = ~clk;

   svsim_elab_mir_mixed1_dut u_dut (
      .clk   (clk),
      .rst_n (rst_n),
      .din   (din),
      .o     (out_rec)
   );

   initial begin
      #12 rst_n = 1'b1;
      repeat (6) begin
         @(posedge clk);
         #1;
         $display("STEP din=%02x tag=%02x sum=%02x valid=%b",
                  din, out_rec.tag, out_rec.sum, out_rec.valid);
         din <= din + 8'h07;
      end
      #1;
      $display("FINAL tag=%02x sum=%02x valid=%b",
               out_rec.tag, out_rec.sum, out_rec.valid);
      if (out_rec.tag === 8'hxx || out_rec.sum === 8'hxx)
         $fatal(1, "unexpected X on record output");
      $display("PASSED");
      $finish;
   end
endmodule
