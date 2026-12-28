module mf2_sv_ram (
   input  logic       clk,
   input  logic       rst,
   input  logic       we,
   input  logic [2:0] addr,
   input  logic [7:0] din,
   output logic [7:0] dout_dn,
   output logic [7:0] dout_up
);
   logic [7:0] mem_dn [7:0];
   logic [7:0] mem_up [0:7];

   integer k;
   always_ff @(posedge clk) begin
      if (rst) begin
         for (k = 0; k < 8; k = k + 1) begin
            mem_dn[k] <= 8'h00;
            mem_up[k] <= 8'h00;
         end
      end else if (we) begin
         mem_dn[addr] <= din;
         mem_up[addr] <= din ^ 8'h5a;
      end
   end

   assign dout_dn = mem_dn[addr];
   assign dout_up = mem_up[addr];
endmodule

module mf2_sv_omit (
   input  logic       clk,
   input  logic       rst,
   output logic [7:0] unused_mid,
   input  logic [7:0] din,
   output logic [7:0] y
);
   assign unused_mid = din ^ 8'hff;
   always_ff @(posedge clk) begin
      if (rst)
         y <= 8'h00;
      else
         y <= din + 8'h03;
   end
endmodule

module mf2_sv_shared_leaf (
   input  logic       clk,
   input  logic       rst,
   input  logic [7:0] a,
   output logic [7:0] q
);
   always_ff @(posedge clk) begin
      if (rst)
         q <= 8'h00;
      else
         q <= {a[6:0], a[7]} ^ 8'h11;
   end
endmodule

module mf2_sv_shared_wrap (
   input  logic       clk,
   input  logic       rst,
   input  logic [7:0] a,
   output logic [7:0] y
);
   logic [7:0] mid;
   mf2_sv_shared_leaf u_leaf (.clk(clk), .rst(rst), .a(a), .q(mid));
   mf2_vhdl_shared_mid u_vh (.clk(clk), .rst(rst), .x(mid), .y(y));
endmodule

module tb_mixed_fuse2;
   logic       clk, rst, we;
   logic [2:0] addr;
   logic [7:0] din;
   logic [7:0] ram_dn, ram_up, omit_y, fused_y, alone_y;

   mf2_vhdl_ram_parent u_ram (
      .clk(clk), .rst(rst), .we(we), .addr(addr), .din(din),
      .dout_dn(ram_dn), .dout_up(ram_up)
   );

   mf2_vhdl_omit_parent u_omit (
      .clk(clk), .rst(rst), .din(din), .y(omit_y)
   );

   mf2_sv_shared_wrap u_fused (
      .clk(clk), .rst(rst), .a(din), .y(fused_y)
   );

   mf2_sv_shared_leaf u_alone (
      .clk(clk), .rst(rst), .a(din), .q(alone_y)
   );

   task automatic tick(input logic w, input logic [2:0] a, input logic [7:0] d);
      we = w;
      addr = a;
      din = d;
      #5 clk = 1'b1;
      #5 clk = 1'b0;
      $display("t=%0t w=%0d a=%0d d=%02x dn=%02x up=%02x omit=%02x fused=%02x alone=%02x",
               $time, w, a, d, ram_dn, ram_up, omit_y, fused_y, alone_y);
   endtask

   initial begin
      clk = 1'b0;
      rst = 1'b1;
      we = 1'b0;
      addr = 3'd0;
      din = 8'h00;
      tick(0, 0, 8'h00);
      tick(0, 0, 8'h00);
      rst = 1'b0;

      // Write all 8 entries of both descending and ascending SV memories
      tick(1, 3'd0, 8'h10);
      tick(1, 3'd1, 8'h21);
      tick(1, 3'd2, 8'h32);
      tick(1, 3'd3, 8'h43);
      tick(1, 3'd4, 8'h54);
      tick(1, 3'd5, 8'h65);
      tick(1, 3'd6, 8'h76);
      tick(1, 3'd7, 8'h87);

      // Read back while promoted
      tick(0, 3'd0, 8'h01);
      tick(0, 3'd3, 8'h02);
      tick(0, 3'd7, 8'h03);

      // Force X-taint on din to trigger demotion in default 9-state mode, then recover
      tick(0, 3'd5, 8'hXX);
      tick(0, 3'd5, 8'h04);
      tick(0, 3'd2, 8'h05);
      tick(0, 3'd6, 8'h06);
      tick(0, 3'd1, 8'h07);
      tick(0, 3'd4, 8'h08);

      $display("DONE");
      $finish;
   end
endmodule
