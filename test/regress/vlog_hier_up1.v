// Upward hierarchical names bound from the cells of a scope with many
// instances: a name in a second top module and a name of an enclosing
// instance
module hu_glob;
  reg sig = 1'b0;
  initial #2 sig = 1'b1;
endmodule

module hu_leaf (output o);
  assign o = hu_glob.sig ^ vlog_hier_up1.inv;
endmodule

module vlog_hier_up1;
  reg inv = 1'b1;
  wire [69:0] o;
  hu_leaf u0 (o[0]);
  hu_leaf u1 (o[1]);
  hu_leaf u2 (o[2]);
  hu_leaf u3 (o[3]);
  hu_leaf u4 (o[4]);
  hu_leaf u5 (o[5]);
  hu_leaf u6 (o[6]);
  hu_leaf u7 (o[7]);
  hu_leaf u8 (o[8]);
  hu_leaf u9 (o[9]);
  hu_leaf u10 (o[10]);
  hu_leaf u11 (o[11]);
  hu_leaf u12 (o[12]);
  hu_leaf u13 (o[13]);
  hu_leaf u14 (o[14]);
  hu_leaf u15 (o[15]);
  hu_leaf u16 (o[16]);
  hu_leaf u17 (o[17]);
  hu_leaf u18 (o[18]);
  hu_leaf u19 (o[19]);
  hu_leaf u20 (o[20]);
  hu_leaf u21 (o[21]);
  hu_leaf u22 (o[22]);
  hu_leaf u23 (o[23]);
  hu_leaf u24 (o[24]);
  hu_leaf u25 (o[25]);
  hu_leaf u26 (o[26]);
  hu_leaf u27 (o[27]);
  hu_leaf u28 (o[28]);
  hu_leaf u29 (o[29]);
  hu_leaf u30 (o[30]);
  hu_leaf u31 (o[31]);
  hu_leaf u32 (o[32]);
  hu_leaf u33 (o[33]);
  hu_leaf u34 (o[34]);
  hu_leaf u35 (o[35]);
  hu_leaf u36 (o[36]);
  hu_leaf u37 (o[37]);
  hu_leaf u38 (o[38]);
  hu_leaf u39 (o[39]);
  hu_leaf u40 (o[40]);
  hu_leaf u41 (o[41]);
  hu_leaf u42 (o[42]);
  hu_leaf u43 (o[43]);
  hu_leaf u44 (o[44]);
  hu_leaf u45 (o[45]);
  hu_leaf u46 (o[46]);
  hu_leaf u47 (o[47]);
  hu_leaf u48 (o[48]);
  hu_leaf u49 (o[49]);
  hu_leaf u50 (o[50]);
  hu_leaf u51 (o[51]);
  hu_leaf u52 (o[52]);
  hu_leaf u53 (o[53]);
  hu_leaf u54 (o[54]);
  hu_leaf u55 (o[55]);
  hu_leaf u56 (o[56]);
  hu_leaf u57 (o[57]);
  hu_leaf u58 (o[58]);
  hu_leaf u59 (o[59]);
  hu_leaf u60 (o[60]);
  hu_leaf u61 (o[61]);
  hu_leaf u62 (o[62]);
  hu_leaf u63 (o[63]);
  hu_leaf u64 (o[64]);
  hu_leaf u65 (o[65]);
  hu_leaf u66 (o[66]);
  hu_leaf u67 (o[67]);
  hu_leaf u68 (o[68]);
  hu_leaf u69 (o[69]);
  initial begin
    #1 $display("%b", o);
    #2 $display("%b", o);
    inv = 1'b0;
    #1 $display("%b", o);
    $finish;
  end
endmodule
