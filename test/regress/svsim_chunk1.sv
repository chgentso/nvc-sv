// Chunk functions of --sv-engine=fast: a cone with a 2-state variant
// counts twice towards the size limit of a chunk function, so that a
// chunk does not grow past the size the JIT compiles with optimisation

module sc_dut(input logic [5:0] s, input logic [15:0] a, b,
              output logic [15:0] y0, y1, y2, y3, y4, y5, y6);
   always_comb
      case (s)
        6'd0: y0 = a * 16'd1 + (b ^ 16'h0000);
        6'd1: y0 = a * 16'd8 + (b ^ 16'h014b);
        6'd2: y0 = a * 16'd15 + (b ^ 16'h0296);
        6'd3: y0 = a * 16'd22 + (b ^ 16'h03e1);
        6'd4: y0 = a * 16'd29 + (b ^ 16'h052c);
        6'd5: y0 = a * 16'd36 + (b ^ 16'h0677);
        6'd6: y0 = a * 16'd43 + (b ^ 16'h07c2);
        6'd7: y0 = a * 16'd50 + (b ^ 16'h090d);
        6'd8: y0 = a * 16'd57 + (b ^ 16'h0a58);
        6'd9: y0 = a * 16'd64 + (b ^ 16'h0ba3);
        6'd10: y0 = a * 16'd71 + (b ^ 16'h0cee);
        6'd11: y0 = a * 16'd78 + (b ^ 16'h0e39);
        6'd12: y0 = a * 16'd85 + (b ^ 16'h0f84);
        6'd13: y0 = a * 16'd92 + (b ^ 16'h10cf);
        6'd14: y0 = a * 16'd99 + (b ^ 16'h121a);
        6'd15: y0 = a * 16'd106 + (b ^ 16'h1365);
        default: y0 = a;
      endcase
   always_comb
      case (s)
        6'd0: y1 = a * 16'd14 + (b ^ 16'h03d1);
        6'd1: y1 = a * 16'd21 + (b ^ 16'h051c);
        6'd2: y1 = a * 16'd28 + (b ^ 16'h0667);
        6'd3: y1 = a * 16'd35 + (b ^ 16'h07b2);
        6'd4: y1 = a * 16'd42 + (b ^ 16'h08fd);
        6'd5: y1 = a * 16'd49 + (b ^ 16'h0a48);
        6'd6: y1 = a * 16'd56 + (b ^ 16'h0b93);
        6'd7: y1 = a * 16'd63 + (b ^ 16'h0cde);
        6'd8: y1 = a * 16'd70 + (b ^ 16'h0e29);
        6'd9: y1 = a * 16'd77 + (b ^ 16'h0f74);
        6'd10: y1 = a * 16'd84 + (b ^ 16'h10bf);
        6'd11: y1 = a * 16'd91 + (b ^ 16'h120a);
        6'd12: y1 = a * 16'd98 + (b ^ 16'h1355);
        6'd13: y1 = a * 16'd105 + (b ^ 16'h14a0);
        6'd14: y1 = a * 16'd112 + (b ^ 16'h15eb);
        6'd15: y1 = a * 16'd119 + (b ^ 16'h1736);
        default: y1 = a;
      endcase
   always_comb
      case (s)
        6'd0: y2 = a * 16'd27 + (b ^ 16'h07a2);
        6'd1: y2 = a * 16'd34 + (b ^ 16'h08ed);
        6'd2: y2 = a * 16'd41 + (b ^ 16'h0a38);
        6'd3: y2 = a * 16'd48 + (b ^ 16'h0b83);
        6'd4: y2 = a * 16'd55 + (b ^ 16'h0cce);
        6'd5: y2 = a * 16'd62 + (b ^ 16'h0e19);
        6'd6: y2 = a * 16'd69 + (b ^ 16'h0f64);
        6'd7: y2 = a * 16'd76 + (b ^ 16'h10af);
        6'd8: y2 = a * 16'd83 + (b ^ 16'h11fa);
        6'd9: y2 = a * 16'd90 + (b ^ 16'h1345);
        6'd10: y2 = a * 16'd97 + (b ^ 16'h1490);
        6'd11: y2 = a * 16'd104 + (b ^ 16'h15db);
        6'd12: y2 = a * 16'd111 + (b ^ 16'h1726);
        6'd13: y2 = a * 16'd118 + (b ^ 16'h1871);
        6'd14: y2 = a * 16'd125 + (b ^ 16'h19bc);
        6'd15: y2 = a * 16'd132 + (b ^ 16'h1b07);
        default: y2 = a;
      endcase
   always_comb
      case (s)
        6'd0: y3 = a * 16'd40 + (b ^ 16'h0b73);
        6'd1: y3 = a * 16'd47 + (b ^ 16'h0cbe);
        6'd2: y3 = a * 16'd54 + (b ^ 16'h0e09);
        6'd3: y3 = a * 16'd61 + (b ^ 16'h0f54);
        6'd4: y3 = a * 16'd68 + (b ^ 16'h109f);
        6'd5: y3 = a * 16'd75 + (b ^ 16'h11ea);
        6'd6: y3 = a * 16'd82 + (b ^ 16'h1335);
        6'd7: y3 = a * 16'd89 + (b ^ 16'h1480);
        6'd8: y3 = a * 16'd96 + (b ^ 16'h15cb);
        6'd9: y3 = a * 16'd103 + (b ^ 16'h1716);
        6'd10: y3 = a * 16'd110 + (b ^ 16'h1861);
        6'd11: y3 = a * 16'd117 + (b ^ 16'h19ac);
        6'd12: y3 = a * 16'd124 + (b ^ 16'h1af7);
        6'd13: y3 = a * 16'd131 + (b ^ 16'h1c42);
        6'd14: y3 = a * 16'd138 + (b ^ 16'h1d8d);
        6'd15: y3 = a * 16'd145 + (b ^ 16'h1ed8);
        default: y3 = a;
      endcase
   always_comb
      case (s)
        6'd0: y4 = a * 16'd53 + (b ^ 16'h0f44);
        6'd1: y4 = a * 16'd60 + (b ^ 16'h108f);
        6'd2: y4 = a * 16'd67 + (b ^ 16'h11da);
        6'd3: y4 = a * 16'd74 + (b ^ 16'h1325);
        6'd4: y4 = a * 16'd81 + (b ^ 16'h1470);
        6'd5: y4 = a * 16'd88 + (b ^ 16'h15bb);
        6'd6: y4 = a * 16'd95 + (b ^ 16'h1706);
        6'd7: y4 = a * 16'd102 + (b ^ 16'h1851);
        6'd8: y4 = a * 16'd109 + (b ^ 16'h199c);
        6'd9: y4 = a * 16'd116 + (b ^ 16'h1ae7);
        6'd10: y4 = a * 16'd123 + (b ^ 16'h1c32);
        6'd11: y4 = a * 16'd130 + (b ^ 16'h1d7d);
        6'd12: y4 = a * 16'd137 + (b ^ 16'h1ec8);
        6'd13: y4 = a * 16'd144 + (b ^ 16'h2013);
        6'd14: y4 = a * 16'd151 + (b ^ 16'h215e);
        6'd15: y4 = a * 16'd158 + (b ^ 16'h22a9);
        default: y4 = a;
      endcase
   always_comb
      case (s)
        6'd0: y5 = a * 16'd66 + (b ^ 16'h1315);
        6'd1: y5 = a * 16'd73 + (b ^ 16'h1460);
        6'd2: y5 = a * 16'd80 + (b ^ 16'h15ab);
        6'd3: y5 = a * 16'd87 + (b ^ 16'h16f6);
        6'd4: y5 = a * 16'd94 + (b ^ 16'h1841);
        6'd5: y5 = a * 16'd101 + (b ^ 16'h198c);
        6'd6: y5 = a * 16'd108 + (b ^ 16'h1ad7);
        6'd7: y5 = a * 16'd115 + (b ^ 16'h1c22);
        6'd8: y5 = a * 16'd122 + (b ^ 16'h1d6d);
        6'd9: y5 = a * 16'd129 + (b ^ 16'h1eb8);
        6'd10: y5 = a * 16'd136 + (b ^ 16'h2003);
        6'd11: y5 = a * 16'd143 + (b ^ 16'h214e);
        6'd12: y5 = a * 16'd150 + (b ^ 16'h2299);
        6'd13: y5 = a * 16'd157 + (b ^ 16'h23e4);
        6'd14: y5 = a * 16'd164 + (b ^ 16'h252f);
        6'd15: y5 = a * 16'd171 + (b ^ 16'h267a);
        default: y5 = a;
      endcase
   always_comb
      case (s)
        6'd0: y6 = a * 16'd79 + (b ^ 16'h16e6);
        6'd1: y6 = a * 16'd86 + (b ^ 16'h1831);
        6'd2: y6 = a * 16'd93 + (b ^ 16'h197c);
        6'd3: y6 = a * 16'd100 + (b ^ 16'h1ac7);
        6'd4: y6 = a * 16'd107 + (b ^ 16'h1c12);
        6'd5: y6 = a * 16'd114 + (b ^ 16'h1d5d);
        6'd6: y6 = a * 16'd121 + (b ^ 16'h1ea8);
        6'd7: y6 = a * 16'd128 + (b ^ 16'h1ff3);
        6'd8: y6 = a * 16'd135 + (b ^ 16'h213e);
        6'd9: y6 = a * 16'd142 + (b ^ 16'h2289);
        6'd10: y6 = a * 16'd149 + (b ^ 16'h23d4);
        6'd11: y6 = a * 16'd156 + (b ^ 16'h251f);
        6'd12: y6 = a * 16'd163 + (b ^ 16'h266a);
        6'd13: y6 = a * 16'd170 + (b ^ 16'h27b5);
        6'd14: y6 = a * 16'd177 + (b ^ 16'h2900);
        6'd15: y6 = a * 16'd184 + (b ^ 16'h2a4b);
        default: y6 = a;
      endcase
endmodule

module svsim_chunk1;
   logic [5:0] s = 0;
   logic [15:0] a = 16'd3, b = 16'd5;
   wire [15:0] y0, y1, y2, y3, y4, y5, y6;
   sc_dut u(s, a, b, y0, y1, y2, y3, y4, y5, y6);
   initial begin
      repeat (8) begin
         #1 s = s + 6'd9; a = a * 16'd3 + 16'd1; b = b ^ a;
         #1 $display("%h %h %h %h %h %h %h", y0, y1, y2, y3, y4, y5, y6);
      end
   end
endmodule
