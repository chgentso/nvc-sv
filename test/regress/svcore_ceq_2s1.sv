// Regression test: 2-state CBC_CEQ/CBC_CNEQ against X/Z constants must not
// spuriously bail out on clean 2-state cycles, while still bailing to 4-state
// and returning exact results when a wire dynamically carries X/Z or when both
// operands are X/Z constants.
module svcore_ceq_2s1_clean (
   input  logic       clk,
   input  logic       sel,
   input  logic       din,
   input  logic [3:0] vec_in,
   output logic [5:0] res
);
   // 4-state wire (not known 2-state at compile time due to conditional z arm)
   wire w = sel ? din : 1'bz;
   wire [3:0] vec = sel ? vec_in : 4'b1z01;

   reg [5:0] q;
   always @(posedge clk) begin
      q[0] <= (w === 1'bz);
      q[1] <= (w !== 1'bx);
      q[2] <= (1'bz === w);
      q[3] <= (1'bx !== w);
      q[4] <= (vec === 4'b1z01);
      q[5] <= (vec !== 4'b1x01);
   end
   assign res = q;
endmodule

module svcore_ceq_2s1_both_cx (
   input  logic       clk,
   input  logic       din,
   output logic [1:0] res
);
   reg [1:0] q;
   always @(posedge clk) begin
      q[0] <= din ? (1'bz === 1'bz) : (1'bz === 1'bx);
      q[1] <= din ? (1'bz !== 1'bx) : (1'bz !== 1'bz);
   end
   assign res = q;
endmodule

module svcore_ceq_2s1_clean_tb;
   logic       clk = 1'b0;
   logic       sel = 1'b1;
   logic       din = 1'b0;
   logic [3:0] vec_in = 4'b0101;
   wire  [5:0] res_clean;

   svcore_ceq_2s1_clean u_clean (
      .clk(clk), .sel(sel), .din(din), .vec_in(vec_in), .res(res_clean)
   );

   always #5 clk = ~clk;

   initial begin
      // Purely 2-state stimulus (sel=1): zero X/Z on wires, expect zero bails
      sel = 1'b1;
      for (int i = 0; i < 20; i++) begin
         din = i[0];
         vec_in = i[3:0];
         @(posedge clk); #1;
         if (res_clean !== 6'b101010) begin
            $display("FAIL clean i=%0d res=%b", i, res_clean);
            $fatal(1);
         end
      end
      $display("CLEAN_OK");
      $finish;
   end
endmodule

module svcore_ceq_2s1;
   logic       clk = 1'b0;
   logic       sel = 1'b1;
   logic       din = 1'b0;
   logic [3:0] vec_in = 4'b0101;
   wire  [5:0] res_clean;
   wire  [1:0] res_cx;

   svcore_ceq_2s1_clean u_clean (
      .clk(clk), .sel(sel), .din(din), .vec_in(vec_in), .res(res_clean)
   );
   svcore_ceq_2s1_both_cx u_cx (
      .clk(clk), .din(din), .res(res_cx)
   );

   always #5 clk = ~clk;

   initial begin
      // Dynamic 4-state stimulus: exercise 1'bz/1'bx on w/vec and both-cx constants
      sel = 1'b1; din = 1'b0; vec_in = 4'b1001;
      @(posedge clk); #1;
      if (res_clean !== 6'b101010) begin
         $display("FAIL pre-z res=%b", res_clean);
         $fatal(1);
      end
      sel = 1'b0;
      @(posedge clk); #1;
      if (res_clean !== 6'b111111) begin
         $display("FAIL z res=%b", res_clean);
         $fatal(1);
      end
      sel = 1'b1; din = 1'bx; vec_in = 4'b1x01;
      @(posedge clk); #1;
      if (res_clean !== 6'b000000) begin
         $display("FAIL x res=%b", res_clean);
         $fatal(1);
      end
      din = 1'b1;
      @(posedge clk); #1;
      if (res_cx !== 2'b11) begin
         $display("FAIL cx1 res=%b", res_cx);
         $fatal(1);
      end
      din = 1'b0;
      @(posedge clk); #1;
      if (res_cx !== 2'b00) begin
         $display("FAIL cx0 res=%b", res_cx);
         $fatal(1);
      end
      $display("XZ_OK");
      $finish;
   end
endmodule
