set -xe

# NVC_SVSIM_STRICT=1 makes a design-wide fallback of --sv-engine=fast to
# the RTL islands an error: a waveform, a plug-in or --no-island-fast at
# run time used to switch the engine silently.  A run that stays in svsim
# is unaffected, and so is NVC_SVSIM_STRICT=0.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_SVSIM_STATS
export NVC_RTL_ISLANDS=hier

cat >strict1.sv <<'EOF2'
module strict1_unit(input logic clk, input logic [7:0] d,
                    output logic [7:0] q, output logic [7:0] y);
  logic [7:0] s1;
  always_ff @(posedge clk) q <= d;
  always @* s1 = q + 8'd1;
  assign y = s1 ^ 8'h0f;
endmodule

module strict1;
  logic clk = 0; logic [7:0] d = 8'h03;
  wire [7:0] q, y;
  strict1_unit u(.*);
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 8'd7;
  initial begin
    #50 $display("end q=%h y=%h", q, y);
    $finish;
  end
endmodule
EOF2

nvc --work=w -a strict1.sv -e --sv-engine=fast strict1

# stays in svsim: no error, svsim takes the unit
NVC_SVSIM_STRICT=1 NVC_SVSIM_STATS=1 nvc --work=w -r strict1 > ok.txt 2>&1
grep -q '^SVSIM: .*svsim (' ok.txt
grep -q '^end q=' ok.txt

# strict off: the fallback stays silent and the run works
NVC_SVSIM_STRICT=0 NVC_SVSIM_STATS=1 nvc --work=w -r --wave=s.fst strict1 \
    > off.txt 2>&1
grep -q '^SVSIM: .* islands (run option)' off.txt
grep -q '^end q=' off.txt

# strict on: each fallback reason is a clear error
if NVC_SVSIM_STRICT=1 nvc --work=w -r --wave=s.fst strict1 > w.txt 2>&1; then
  exit 1
fi
grep -q 'NVC_SVSIM_STRICT: --sv-engine=fast falls back to RTL islands for the whole design (run option)' w.txt
! grep -q '^end q=' w.txt

if NVC_SVSIM_STRICT=1 nvc --work=w -r --no-island-fast strict1 > n.txt 2>&1; then
  exit 1
fi
grep -q 'falls back to RTL islands for the whole design (run option)' n.txt

# not requested with the default engine
NVC_SVSIM_STRICT=1 nvc --work=w2 -a strict1.sv -e strict1 -r > d.txt 2>&1
grep -q '^end q=' d.txt
NVC_SVSIM_STRICT=1 nvc --work=w2 -r --wave=s2.fst strict1 > d2.txt 2>&1
grep -q '^end q=' d2.txt
