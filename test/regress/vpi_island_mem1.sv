`timescale 1ns/1ns

// Island-owned memories whose kernel copies are given back at reset and
// observed late through VPI: a plain read, a value change callback, a
// write and a force of one word.  The 8192-byte memories are above
// NVC_ISLAND_MEM_RELEASE_MIN of the test.
module vpi_island_mem1_ram (
   input  logic        clk,
   input  logic        we,
   input  logic [12:0] wa,
   input  logic [12:0] ra,
   input  logic [7:0]  d,
   output logic [7:0]  q,
   output logic [7:0]  q2
);
   logic [7:0] mem [0:8191];   // x until written
   logic [7:0] sh [0:8191];    // Written through a shifted address

   always_ff @(posedge clk) begin
      if (we) begin
         mem[wa] <= d;
         sh[wa ^ 13'h0155] <= d + 8'd1;
      end
      q <= mem[ra];
      q2 <= sh[ra];
   end
endmodule

module vpi_island_mem1;
   logic        clk = 1'b0;
   logic        we = 1'b0;
   logic [12:0] wa = 13'd0;
   logic [12:0] ra = 13'd0;
   logic [7:0]  d = 8'd0;
   logic [7:0]  q, q2;

   vpi_island_mem1_ram u (.clk, .we, .wa, .ra, .d, .q, .q2);

   always #5 clk = ~clk;

   initial begin
      for (int k = 0; k < 400; k++) begin
         @(negedge clk);
         we = (k % 3) != 2;
         wa = (k % 5 == 4 && k > 100) ? 13'd74 : 13'((k * 37) % 8192);
         ra = 13'(((k - 1) * 37) % 8192);
         d  = 8'(k * 11 + 5);
         if (k % 50 == 0)
            $display("%0t k=%0d q=%h q2=%h", $time, k, q, q2);
      end
      we = 1'b0;
      @(negedge clk);
      ra = 13'd74;
      @(negedge clk);
      @(negedge clk);
      $display("%0t end q=%h q2=%h", $time, q, q2);
      $finish;
   end
endmodule
