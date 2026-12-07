// Neutral leaf-cell descriptor regression test:
// covers LEAF_PORT_ALIAS, LEAF_PORT_LINK (const + concat), LEAF_PORT_LOCAL
// (unconnected), nested V_GEN_BLOCK, VLOG_F_PARAM_SHARED (INIT), hops >= 2,
// all-zero specify block cell, force/release, and $display("%m").

module nl_lut2 #(parameter [3:0] INIT = 4'h8) (
  input  wire [1:0] a,
  output wire       y,
  output wire       dbg
);
  assign y = INIT[a];
  assign dbg = ~y;
endmodule

module nl_ff_gen #(parameter ACTIVE_HIGH = 1) (
  input  wire clk,
  input  wire d,
  output wire q
);
  generate
    if (ACTIVE_HIGH) begin : g_hi
      reg r = 1'b0;
      always @(posedge clk) r <= d;
      assign q = r;
    end else begin : g_lo
      reg r = 1'b1;
      always @(negedge clk) r <= d;
      assign q = r;
    end
  endgenerate
endmodule

module nl_zspec (
  input  wire a,
  output wire y
);
  assign y = ~a;
  specify
    (a => y) = 0;
  endspecify
endmodule

module nl_path_probe (
  input  wire en,
  output wire y
);
  assign y = en;
  initial #1 $display("SCOPE=%m");
endmodule

module leafdesc_dut (
  input  wire       clk,
  input  wire [3:0] in_bus,
  output wire [3:0] out_bus
);
  wire n_xor, n_and, n_const, n_zspec, n_ff0, n_ff1, n_hop, n_probe;

  // Concat port link + unconnected dbg (LEAF_PORT_LOCAL) + PARAM_SHARED
  nl_lut2 #(.INIT(4'h6)) u_xor (
    .a({in_bus[1], in_bus[0]}),
    .y(n_xor),
    .dbg()
  );

  // Constant literal port link + PARAM_SHARED
  nl_lut2 #(.INIT(4'h8)) u_const (
    .a(2'b11),
    .y(n_const),
    .dbg()
  );

  // Part-select alias + PARAM_SHARED
  nl_lut2 #(.INIT(4'h8)) u_and (
    .a(in_bus[3:2]),
    .y(n_and),
    .dbg()
  );

  // All-zero specify path cell (must qualify for leaf descriptor)
  nl_zspec u_zspec (
    .a(n_xor),
    .y(n_zspec)
  );

  // Nested V_GEN_BLOCK inside leaf cells
  nl_ff_gen #(.ACTIVE_HIGH(1)) u_ff0 (
    .clk(clk),
    .d(n_zspec),
    .q(n_ff0)
  );
  nl_ff_gen #(.ACTIVE_HIGH(0)) u_ff1 (
    .clk(clk),
    .d(n_and),
    .q(n_ff1)
  );

  // hops >= 2: leaf cell inside generate block referencing enclosing module wires
  generate
    if (1) begin : g_hop
      nl_lut2 #(.INIT(4'he)) u_hop_or (
        .a({n_ff0, n_ff1}),
        .y(n_hop),
        .dbg()
      );
    end
  endgenerate

  // %m hierarchical path check
  nl_path_probe u_probe (
    .en(n_const),
    .y(n_probe)
  );

  assign out_bus = {n_probe, n_hop, n_ff1, n_ff0};
endmodule

module svsim_leafdesc1;
  reg clk = 1'b0;
  reg [3:0] stim = 4'b0000;
  wire [3:0] resp;

  leafdesc_dut dut (
    .clk(clk),
    .in_bus(stim),
    .out_bus(resp)
  );

  initial begin
    #2;
    stim = 4'b1101;
    #5 clk = 1'b1;
    #5 clk = 1'b0;
    #2 $display("T=%0t resp=%b zspec=%b", $time, resp, dut.n_zspec);

    // Force and release on a wire connected to leaf cells
    force dut.n_zspec = 1'b0;
    #5 clk = 1'b1;
    #5 clk = 1'b0;
    #2 $display("T=%0t forced resp=%b zspec=%b", $time, resp, dut.n_zspec);

    release dut.n_zspec;
    stim = 4'b0010;
    #5 clk = 1'b1;
    #5 clk = 1'b0;
    #2 $display("T=%0t released resp=%b zspec=%b", $time, resp, dut.n_zspec);

    $finish;
  end
endmodule
