// Part-selects of nets wider than two words in combinational and
// edge-triggered blocks: a slice within two adjacent words is read and
// written as one value of up to 128 bits

module vlog_wide_slice1;
   logic         clk = 0;
   logic [7:0]   s;
   logic [63:0]  d;
   logic [264:0] pkt;
   logic [199:0] mem [0:3];
   logic [63:0]  r0, r1, r2;
   logic [3:0]   r3;

   always_comb begin
      pkt = '0;
      pkt[264:201] = d;               // Words 3 and 4
      pkt[200:137] = ~d;              // Words 2 and 3
      pkt[130:67] = {d[31:0], d[63:32]};
      pkt[66 -: 4] = s[3:0];          // Word 1 only
      pkt[5:2] = 4'bx1z0;
   end

   always @(posedge clk) begin
      mem[s[1:0]][150:87] <= d ^ 64'h0123456789abcdef;
      mem[s[1:0]][3:0] <= s[7:4];
   end

   assign r0 = pkt[192:129];
   assign r1 = mem[s[1:0]][150:87];
   assign r2 = pkt[127:64];
   assign r3 = pkt[66:63];

   initial begin
      for (int i = 0; i < 5; i++) begin
         d = 64'hfedcba9876543210 ^ (64'(i) << (i * 9));
         s = 8'(i * 29);
         #1 clk = 1;
         #1 clk = 0;
         #1 $display("%h %h %h %h %h", pkt, r0, r1, r2, r3);
      end
      $display("%h", mem[1]);
   end
endmodule
