set -xe

# A blocking assignment of a process outside an island at a clock edge (a
# test bench driving a request with blocking assignments right after
# @(posedge clk)) is not seen by the island's flip-flops sampled at that
# same edge, directly or through continuous assignments and ports: the
# value of the input updates for the island in the next delta cycle, as
# the nets and the processes the island replaces do.  Output must be the
# same as --rtl-islands=off.

cat >blockdep1.sv <<'EOF2'
module clkgen (output bit o);
  always #5 o = ~o;
endmodule

module dffsc (input logic clk, input logic rst, input logic set_i,
              input logic clear_i, output logic data_o);
  logic data_r;
  always_ff @(posedge clk)
    if (rst) data_r <= 1'b0;
    else data_r <= (data_r & ~clear_i) | set_i;
  assign data_o = data_r;
endmodule

module stc (input logic clk, input logic rst, input logic accept,
            output logic is_hdr, output logic is_data);
  logic s;
  always_ff @(posedge clk)
    if (rst) s <= 1'b0;
    else if (accept) s <= ~s;
  assign is_hdr = ~s;
  assign is_data = s;
endmodule

module s2w (input logic clk, input logic rst, input logic pr_v_i,
            input logic [7:0] pr_d_i, output logic pr_ready_o,
            input logic link_ready_i, output logic data_v_o,
            output logic [7:0] data_o);
  logic is_hdr, is_data, data_v_r;
  logic [7:0] d_r;
  wire link_v = is_hdr ? pr_v_i : data_v_r;
  assign pr_ready_o = is_hdr ? link_ready_i : (~is_data & link_ready_i);
  wire accept = link_ready_i & link_v;
  stc c (.clk, .rst, .accept, .is_hdr, .is_data);
  dffsc v (.clk, .rst, .set_i(pr_ready_o & pr_v_i),
           .clear_i(link_ready_i & link_v & is_data), .data_o(data_v_r));
  always_ff @(posedge clk) if (pr_ready_o & pr_v_i) d_r <= pr_d_i;
  assign data_v_o = data_v_r;
  assign data_o = d_r;
endmodule

module wire_dut (input logic clk, input logic v_i, output logic q_o);
  wire set_w = v_i;
  logic r;
  always_ff @(posedge clk) r <= set_w;
  assign q_o = r;
endmodule

module blockdep1;
  bit clk, rst;
  clkgen cg (.o(clk));
  initial begin rst = 1; repeat (4) @(posedge clk); rst = 0; end

  // Request/ready loader writing right after the edge
  logic v, ready, dv;
  logic [7:0] d, dq;
  s2w u (.clk, .rst, .pr_v_i(v), .pr_d_i(d), .pr_ready_o(ready),
         .link_ready_i(1'b1), .data_v_o(dv), .data_o(dq));
  initial begin
    v = 0; d = 0;
    repeat (2) @(posedge clk);
    @(negedge rst);
    repeat (3) @(posedge clk);
    d = 8'h11; v = 1'b1;
    do @(posedge clk); while (!ready);
    v = 1'b0;
    d = 8'h22; v = 1'b1;          // The next request at once
    do @(posedge clk); while (!ready);
    v = 1'b0;
    repeat (6) @(posedge clk);
  end

  // A wire from a variable to a flip-flop
  logic w = 0, wq;
  wire_dut wd (.clk, .v_i(w), .q_o(wq));
  initial begin
    repeat (3) @(posedge clk);
    w = 1'b1;
    @(posedge clk);
    w = 1'b0;
  end

  always @(negedge clk)
    $display("%0t v=%b d=%h dv=%b dq=%h w=%b wq=%b", $time, v, d, dv, dq, w, wq);
  initial #200 $finish;
endmodule
EOF2

NVC_RTL_ISLANDS=off nvc --work=woff -a blockdep1.sv -e blockdep1 -r >off.txt 2>&1
nvc --work=won -a blockdep1.sv -e blockdep1
nvc --work=won -r blockdep1 >def.txt 2>&1
nvc --work=won -r --no-island-fast blockdep1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a blockdep1.sv -e blockdep1 -r >spec0.txt 2>&1
nvc --work=wsv -a blockdep1.sv -e --sv-engine=fast blockdep1 -r >svsim.txt 2>&1
grep -q 'dv=1' off.txt
sed -i '/^\*\* Debug: /d' off.txt def.txt nofast.txt spec0.txt svsim.txt   # debug builds only: JIT code footprint
diff -u off.txt def.txt
diff -u off.txt nofast.txt
diff -u off.txt spec0.txt
diff -u off.txt svsim.txt
