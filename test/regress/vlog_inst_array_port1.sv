interface bus_if;
  string tag;
endinterface

module writer (
  output string label
);
  initial label = $sformatf("%m");
endmodule

module arr_writer (
  bus_if ch[2]
);
  for (genvar k = 0; k < 2; k++) begin : g
    initial ch[k].tag = $sformatf("%m");
  end
endmodule

module arr_mid (
  bus_if ch[3]
);
  arr_writer u_w (.ch(ch[1:2]));
endmodule

module nibble_buf (
  input  logic [3:0] d,
  output logic [3:0] q
);
  assign q = d;
endmodule

module arr_bcast (
  input  logic [3:0] vec[2],
  output logic [3:0] first_elem
);
  assign first_elem = vec[0];
endmodule

module vlog_inst_array_port1;
  // Multi-dimensional string array with opposite directions
  string s2d[2:1][0:1];
  writer u_str[1:2][1:0] (.label(s2d));

  // Single-element instance array
  string s1[3:3];
  writer u_one[3:3] (.label(s1));

  // 2D unpacked integral array, struct member, and streaming concat slicing
  logic [15:0] packed_in = 16'habcd;
  logic [3:0]  out2d[1:0][0:1];
  struct { logic [15:0] bits; } rec;
  nibble_buf u_vec[1:0][0:1] (.d(packed_in), .q(out2d));
  nibble_buf u_rec[1:0][0:1] (.d(packed_in), .q(rec.bits));

  logic [7:0] rev_in = 8'hc5;
  logic [3:0] rev_out[1:0];
  nibble_buf u_rev[1:0] (.d({<<{rev_in}}), .q(rev_out));

  // Unpacked array port broadcasts when dimensions match
  logic [3:0] bcast_in[1:0] = '{4'h9, 4'h2};
  logic [3:0] bcast_out[1:0];
  arr_bcast u_bc[1:0] (.vec(bcast_in), .first_elem(bcast_out));

  // 2D interface array -> instance array with interface array port (opposite dirs)
  bus_if if2d[2:1][1:0] ();
  arr_writer u_aw[1:2] (.ch(if2d));

  // Row and row-slice of a 2D interface array, plus sub-slice through a module
  bus_if ifrow[1:0][0:2] ();
  arr_writer u_row (.ch(ifrow[1][0:1]));
  arr_mid    u_mid (.ch(ifrow[0]));

  initial begin
    #2;
    if (s2d[2][0] != "vlog_inst_array_port1.u_str[1][1]") $fatal(1, "s2d[2][0]=%s", s2d[2][0]);
    if (s2d[2][1] != "vlog_inst_array_port1.u_str[1][0]") $fatal(1, "s2d[2][1]=%s", s2d[2][1]);
    if (s2d[1][0] != "vlog_inst_array_port1.u_str[2][1]") $fatal(1, "s2d[1][0]=%s", s2d[1][0]);
    if (s2d[1][1] != "vlog_inst_array_port1.u_str[2][0]") $fatal(1, "s2d[1][1]=%s", s2d[1][1]);
    if (s1[3] != "vlog_inst_array_port1.u_one[3]")        $fatal(1, "s1[3]=%s", s1[3]);

    if (out2d[1][0] !== 4'ha || out2d[1][1] !== 4'hb
        || out2d[0][0] !== 4'hc || out2d[0][1] !== 4'hd)
      $fatal(1, "out2d mismatch");
    if (rec.bits !== 16'habcd)
      $fatal(1, "rec.bits=%h", rec.bits);

    // {<<{8'hc5}} = {<<{8'b1100_0101}} = 8'b1010_0011 = 8'ha3
    if (rev_out[1] !== 4'ha || rev_out[0] !== 4'h3)
      $fatal(1, "rev_out=%h_%h", rev_out[1], rev_out[0]);

    if (bcast_out[1] !== 4'h9 || bcast_out[0] !== 4'h9)
      $fatal(1, "bcast_out=%h_%h", bcast_out[1], bcast_out[0]);

    if (if2d[2][1].tag != "vlog_inst_array_port1.u_aw[1].g[0]") $fatal(1, "if2d[2][1]=%s", if2d[2][1].tag);
    if (if2d[2][0].tag != "vlog_inst_array_port1.u_aw[1].g[1]") $fatal(1, "if2d[2][0]=%s", if2d[2][0].tag);
    if (if2d[1][1].tag != "vlog_inst_array_port1.u_aw[2].g[0]") $fatal(1, "if2d[1][1]=%s", if2d[1][1].tag);
    if (if2d[1][0].tag != "vlog_inst_array_port1.u_aw[2].g[1]") $fatal(1, "if2d[1][0]=%s", if2d[1][0].tag);

    if (ifrow[1][0].tag != "vlog_inst_array_port1.u_row.g[0]")       $fatal(1, "ifrow[1][0]=%s", ifrow[1][0].tag);
    if (ifrow[1][1].tag != "vlog_inst_array_port1.u_row.g[1]")       $fatal(1, "ifrow[1][1]=%s", ifrow[1][1].tag);
    if (ifrow[1][2].tag != "")                                       $fatal(1, "ifrow[1][2]=%s", ifrow[1][2].tag);
    if (ifrow[0][0].tag != "")                                       $fatal(1, "ifrow[0][0]=%s", ifrow[0][0].tag);
    if (ifrow[0][1].tag != "vlog_inst_array_port1.u_mid.u_w.g[0]")   $fatal(1, "ifrow[0][1]=%s", ifrow[0][1].tag);
    if (ifrow[0][2].tag != "vlog_inst_array_port1.u_mid.u_w.g[1]")   $fatal(1, "ifrow[0][2]=%s", ifrow[0][2].tag);

    $display("PASSED");
    $finish;
  end
endmodule
