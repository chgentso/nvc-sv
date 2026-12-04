set -xe

# --sv-engine=fast is stored in the library meta data of the elaborated
# design.  Output must be equivalent to the default engine per time step
# (delta numbers may differ, so they are removed before the comparison),
# and NVC_SVSIM_STATS=1 names the engine or the fallback reason per body

unset NVC_SV_ENGINE NVC_ISLAND_FAST
export NVC_RTL_ISLANDS=hier

cat >eng1.sv <<'EOF2'
module eng1_unit(input logic clk, input logic rst_n, input logic [7:0] d,
                 output logic [7:0] q, output logic [7:0] y,
                 output logic [7:0] rd);
  logic [7:0] mem [0:3];
  logic [7:0] s1, s2;
  logic div;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) begin q <= 8'h00; div <= 1'b0; end
    else begin q <= d; div <= ~div; mem[d[1:0]] <= d ^ 8'h5a; end
  always @* s1 = q + 8'd1;
  always_comb s2 = s1 + 8'd1;
  assign y = s2 ^ 8'h0f;
  always_ff @(posedge div) rd <= mem[q[1:0]];
endmodule

module eng1;
  logic clk = 0, rst_n = 0; logic [7:0] d = 8'h03;
  wire [7:0] q, y, rd;
  eng1_unit u(.*);
  always @(q) $info("q=%h", q);
  always @(y) $info("y=%h", y);
  always @(rd) $info("rd=%h", rd);
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 8'd7;
  initial begin
    #12 rst_n = 1;
    #80 $display("end q=%h y=%h rd=%h", q, y, rd);
    $finish;
  end
endmodule
EOF2

nvc --work=wd -a eng1.sv -e eng1
nvc --work=wo -a eng1.sv -e --rtl-islands=off eng1
nvc --work=wf -a eng1.sv -e --sv-engine=fast eng1
NVC_SV_ENGINE=fast nvc --work=we -a eng1.sv -e eng1

# Debug builds report code sizes, which differ between libraries
run() {
  local tag=$1; shift
  env "$@" >$tag.raw 2>&1
  grep -v '^\*\* Debug:' $tag.raw | sed -E 's/(ns|ms)\+[0-9]+:/\1:/' \
    > $tag.txt || true
}

# The reference is --rtl-islands=off (RTL islands may report an extra
# event at time zero, a glitch the engine need not reproduce)
run d nvc --work=wd -r eng1
run o nvc --work=wo -r eng1
run f nvc --work=wf -r eng1
run e nvc --work=we -r eng1
diff -u o.txt f.txt
diff -u o.txt e.txt
grep -q '^end q=' d.txt

# The engine comes from the library, not from the run's environment
run fs NVC_SVSIM_STATS=1 nvc --work=wf -r eng1
grep -q '^SVSIM: WF.ENG1_UNIT#0 svsim (4 cones)$' fs.txt
run ds NVC_SVSIM_STATS=1 NVC_SV_ENGINE=fast nvc --work=wd -r eng1
! grep -q '^SVSIM:' ds.txt
grep -v '^SVSIM' fs.txt > fs.cmp
diff -u o.txt fs.cmp

# A waveform keeps svsim; --no-island-fast runs the whole design in islands
run fw NVC_SVSIM_STATS=1 nvc --work=wf -r --wave=eng1.vcd --format=vcd eng1
grep -q '^SVSIM: WF.ENG1_UNIT#0 svsim (4 cones)$' fw.txt
run fn NVC_SVSIM_STATS=1 nvc --work=wf -r --no-island-fast eng1
grep -q '^SVSIM: WF.ENG1_UNIT#0 islands (run option)$' fn.txt

# Elaboration and run in one command
run g NVC_SVSIM_STATS=1 nvc --work=wg -a eng1.sv -e --sv-engine=fast eng1 -r
grep -q '^SVSIM: WG.ENG1_UNIT#0 svsim (4 cones)$' g.txt
grep -v '^SVSIM' g.txt > g.cmp
diff -u o.txt g.cmp

# Elaboration and run in one command: the run options decide the fallback
# before the elaboration lowers the design (a waveform keeps svsim,
# --no-island-fast does not)
run gw NVC_SVSIM_STATS=1 nvc --work=wgw -a eng1.sv -e --sv-engine=fast eng1 \
    -r --wave=gw.vcd --format=vcd
grep -q '^SVSIM: WGW.ENG1_UNIT#0 svsim (4 cones)$' gw.txt
grep -v -e '^SVSIM' -e '^\*\* Note: not dumped to the waveform' gw.txt > gw.cmp
diff -u o.txt gw.cmp
test -s gw.vcd
run gn NVC_SVSIM_STATS=1 nvc --work=wgn -a eng1.sv -e --sv-engine=fast eng1 \
    -r --no-island-fast
grep -q '^SVSIM: WGN.ENG1_UNIT#0 islands (run option)$' gn.txt
! grep -q ' svsim (' gn.txt
grep -v '^SVSIM:' gn.txt > gn.cmp
diff -u d.txt gn.cmp
