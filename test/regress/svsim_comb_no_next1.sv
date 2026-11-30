// Combinational-only scalar nets omit A'/B' next-value storage while
// FF-written scalar nets (local and child FF port outputs connected to
// parent comb wires) allocate A'/B' across narrow, wide (>64b), partial
// bit-select NBA, multi-NBA glitch, force/release, and 2-state paths.

module cnn_pure_comb(
  input  logic [7:0]  a,
  input  logic [71:0] w,
  output logic [7:0]  y,
  output logic [71:0] wy
);
  logic [7:0]  t1;
  logic [71:0] wt;
  assign t1 = a ^ 8'h3c;
  always_comb y = t1 + 8'd5;
  assign wt = w ^ 72'hA5_11223344_55667788;
  always_comb wy = wt + 72'd1;
endmodule

// Child with ONLY port outputs written by FF cones (hdr->ff_words == 0)
module cnn_child(
  input  logic        clk,
  input  logic        rst_n,
  input  logic        we_part,
  input  logic [7:0]  d8,
  input  logic [71:0] d72,
  input  bit   [71:0] d2_72,
  output logic [7:0]  q8,
  output logic [71:0] q72,
  output logic [15:0] q16,
  output bit   [71:0] q2_72
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      q8    <= 8'h11;
      q72   <= 72'h01_00000000_00000011;
      q16   <= 16'h0000;
      q2_72 <= 72'h02_00000000_00000022;
    end
    else if (we_part) begin
      q16[11:8]    <= d8[7:4];
      q72[71:68]   <= d72[3:0];
      q2_72[71:68] <= d2_72[3:0];
    end
    else begin
      q8    <= d8;
      q72   <= d72;
      q16   <= {d8, ~d8};
      q2_72 <= d2_72;
    end
  end
endmodule

module cnn_parent(
  input  logic        clk,
  input  logic        rst_n,
  input  logic        we_part,
  input  logic        en_gl,
  input  logic [7:0]  d8,
  input  logic [71:0] d72,
  input  bit   [71:0] d2_72,
  output logic [7:0]  out_comb,
  output logic [71:0] out_comb72,
  output logic [7:0]  out_ff,
  output logic [71:0] out_ff72,
  output logic [15:0] out_part16,
  output logic [7:0]  out_loc_gl,
  output bit   [71:0] out_2s
);
  // Parent-owned comb wires connected to child output regs (no parent FF
  // writes them, so runtime allocates A'/B' for them via SVSIM_NET_PORT)
  logic [7:0]  w8;
  logic [71:0] w72;
  logic [15:0] w16;
  bit   [71:0] w2_72;

  // Local comb-only nets (zero A'/B' words)
  logic [7:0]  loc_c8;
  logic [71:0] loc_c72;
  bit   [7:0]  loc_c2_8;

  // Local FF nets (allocated at 0..ff_words-1)
  logic [7:0]  loc_q8;
  logic [71:0] loc_q72;
  logic [15:0] loc_q16;
  logic [7:0]  loc_q_gl;
  bit   [71:0] loc_q2_72;

  cnn_child u_child (
    .clk(clk), .rst_n(rst_n), .we_part(we_part),
    .d8(d8), .d72(d72), .d2_72(d2_72),
    .q8(w8), .q72(w72), .q16(w16), .q2_72(w2_72)
  );

  cnn_pure_comb u_pure (
    .a(w8), .w(w72), .y(loc_c8), .wy(loc_c72)
  );

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      loc_q8    <= 8'h22;
      loc_q72   <= 72'h03_00000000_00000033;
      loc_q16   <= 16'h0000;
      loc_q2_72 <= 72'h04_00000000_00000044;
    end
    else if (we_part) begin
      loc_q16[7:4]   <= d8[3:0];
      loc_q16[15:12] <= d8[7:4];
      loc_q72[71:68] <= d72[7:4];
      loc_q2_72[71:68] <= d2_72[7:4];
    end
    else begin
      loc_q8    <= d8 ^ 8'h0f;
      loc_q72   <= d72 ^ 72'hFF_00000000_000000FF;
      loc_q16   <= {~d8, d8};
      loc_q2_72 <= d2_72 ^ 72'h0F_00000000_000000F0;
    end
  end

  always_ff @(posedge clk) begin
    loc_q_gl <= d8 ^ 8'hff;
    if (en_gl)
      loc_q_gl <= loc_q_gl;
  end

  assign loc_c2_8 = w2_72[7:0] ^ loc_q2_72[7:0];
  assign out_comb = loc_c8 ^ {7'b0, loc_c2_8[0]};
  assign out_comb72 = loc_c72 ^ {64'd0, loc_c2_8};
  assign out_ff = loc_q8 ^ w8;
  assign out_ff72 = loc_q72 ^ w72;
  assign out_part16 = loc_q16 ^ w16;
  assign out_2s = w2_72 ^ loc_q2_72;

  always @* out_loc_gl = loc_q_gl + 8'd2;
endmodule

module svsim_comb_no_next1;
  logic        clk = 0, rst_n = 1, we_part = 0, en_gl = 0;
  logic [7:0]  d8 = 8'h00;
  logic [71:0] d72 = 72'd0;
  bit   [71:0] d2_72 = 72'd0;

  wire [7:0]   out_comb, out_ff;
  logic [7:0]  out_loc_gl;
  wire [71:0]  out_comb72, out_ff72;
  wire [15:0]  out_part16;
  wire [71:0]  out_2s;

  cnn_parent dut (
    .clk(clk), .rst_n(rst_n), .we_part(we_part), .en_gl(en_gl),
    .d8(d8), .d72(d72), .d2_72(d2_72),
    .out_comb(out_comb), .out_comb72(out_comb72),
    .out_ff(out_ff), .out_ff72(out_ff72),
    .out_part16(out_part16),
    .out_loc_gl(out_loc_gl), .out_2s(out_2s)
  );

  task automatic step_clk;
    #2 clk = 1;
    #2 clk = 0;
  endtask

  task automatic report(input string tag);
    $display("%s c=%h c72=%h ff=%h ff72=%h p16=%h lgl=%h b2=%h",
             tag, out_comb, out_comb72, out_ff, out_ff72, out_part16,
             out_loc_gl, out_2s);
  endtask

  initial begin
    #1 report("init");

    // Reset
    rst_n = 0;
    step_clk();
    #1 report("rst");

    // Normal FF + comb + glitch initialization
    rst_n = 1;
    d8 = 8'h42;
    d72 = 72'h5A_12345678_9ABCDEF0;
    d2_72 = 72'hC3_FEDCBA98_76543210;
    step_clk();
    #1 report("wr1");

    // Multi-NBA glitch: assigns new value then restores old value; always @*
    // readers must still wake and update
    en_gl = 1;
    d8 = 8'h99;
    step_clk();
    #1 report("glitch1");
    en_gl = 0;

    // Partial bit-select & wide word-slice NBAs
    we_part = 1;
    d8 = 8'hA5;
    d72 = 72'h00_00000000_000000B3;
    d2_72 = 72'h00_00000000_000000E7;
    step_clk();
    #1 report("part1");
    we_part = 0;

    // Force and release on comb-only net (cnn_pure_comb.y and dut.loc_c8)
    force dut.u_pure.y = 8'hAA;
    #1 report("force_comb1");
    release dut.u_pure.y;
    #1 report("release_comb1");

    // Force and release on local FF net across a clock edge
    force dut.loc_q8 = 8'h3C;
    d8 = 8'h55;
    step_clk();
    #1 report("force_loc_ff");
    release dut.loc_q8;
    #1 report("release_loc_ff");

    // Force and release on child FF port net across a clock edge
    force dut.u_child.q8 = 8'h7E;
    d8 = 8'h66;
    step_clk();
    #1 report("force_port_ff");
    release dut.u_child.q8;
    #1 report("release_port_ff");

    // Final normal clock edge after all releases
    d8 = 8'h77;
    step_clk();
    #1 report("final");
    $finish;
  end
endmodule
