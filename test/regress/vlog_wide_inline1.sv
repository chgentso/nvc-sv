// Case equality, constant part-selects and concatenations of vectors
// wider than 64 bits, which the JIT expands inline up to 512 bits

module vlog_wide_inline1;
   logic [64:0]  a65, b65;
   logic [127:0] a128, b128;
   logic [128:0] a129;
   logic [264:0] a265, b265;
   logic [511:0] a512;
   logic [512:0] a513, b513;
   bit   [199:0] t200, u200;
   logic [63:0]  w;
   logic [7:0]   n;

   // Continuous assignments of the same forms
   wire [264:0] c265 = {a65[64:1], 8'h5a, a128, 3'bx1z, w, a65[0], 4'h3,
                        a65[2:0]};
   wire         ceq = c265 === a265;
   wire         cne = a513 !== b513;
   wire [63:0]  cx = c265[200:137];
   wire [5:0]   cy = a129[130 - 2 -: 6];

   task show;
      $display("%h %h %h", c265, cx, cy);
      $display("%b %b %b %b %b %b", a65 === b65, a128 !== b128,
               a265 === b265, a513 === b513, ceq, cne);
      $display("%h %h %h %h", a265[127:64], a265[130:67], a265[264:201],
               a512[300:250]);
      $display("%h %h %h", a129[128:65], a129[64:1], a513[512:449]);
      $display("%h %h", t200[150:87], t200 == u200);
   endtask

   initial begin
      a65 = {1'b1, 64'h0123456789abcdef};
      b65 = a65;
      a128 = {64'hfedcba9876543210, 64'h0f0f0f0f0f0f0f0f};
      b128 = a128;
      a129 = {1'bx, a128};
      w = 64'hdeadbeefcafef00d;
      a265 = {a128, a65, a128[71:0]};
      b265 = a265;
      a512 = {4{a128}};
      a513 = {1'b0, a512};
      b513 = a513;
      t200 = {a128, a128[71:0]};
      u200 = t200;
      #1 show;

      // Change single bits in each word, then unknown bits
      b65[64] = 1'b0;
      b128[0] = 1'bx;
      b265[130] = ~b265[130];
      b513[512] = 1'bz;
      a129[66 +: 4] = 4'bz10x;
      a265[140 -: 20] = 20'hf00f0;
      a265[63:0] = w;
      u200[100] = ~u200[100];
      #1 show;

      // Copies of a value changed afterwards keep the old value
      begin
         logic [264:0] keep;
         keep = a265;
         a265[200:137] = ~a265[200:137];
         $display("%h", keep ^ a265);
      end

      // Concatenations built from parts over word boundaries
      for (int i = 0; i < 4; i++) begin
         n = i * 37;
         a265 = {a265[200:0], n, a265[264:209]};
         a513 = {a513[448:0], a265[63:0]};
         $display("%h %h", a265, a513[512:256]);
      end
      #1 show;
   end
endmodule
