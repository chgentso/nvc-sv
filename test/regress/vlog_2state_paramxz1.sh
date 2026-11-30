set -xe

# Under --2state=all, compile-time constant folding of four-state parameters
# and localparams (vlog_lower_thunk with parent == NULL) and runtime lowering
# of four-state parameter values (vlog_lower_param_value) must preserve
# explicit X/Z/? wildcard bits so address-match patterns in parameters work
# with inside / ==? / casez.

cat >paramxz1.sv <<'EOF2'
module matcher #(
  parameter int N = 2,
  parameter int W = 20,
  parameter [N-1:0][W-1:0] pat_p = '0
) (
  input  logic [W-1:0] addr,
  output logic [N-1:0] match
);
  for (genvar i = 0; i < N; i++)
    assign match[i] = (addr inside {pat_p[i]});
endmodule

module paramxz1;
  localparam int W = 20;
  localparam p0 = (W)'('h2_????);
  localparam p1 = (W)'('h1_00??);

  logic [W-1:0] addr;
  logic [1:0]   match;
  matcher #(.N(2), .W(W), .pat_p({p1, p0})) dut (.addr, .match);

  initial begin
    addr = 20'h2_0000; #1;
    if (match !== 2'b01) $fatal(1, "20000 match=%b", match);
    addr = 20'h2_0004; #1;
    if (match !== 2'b01) $fatal(1, "20004 match=%b", match);
    addr = 20'h2_abcd; #1;
    if (match !== 2'b01) $fatal(1, "2abcd match=%b", match);
    addr = 20'h1_00ff; #1;
    if (match !== 2'b10) $fatal(1, "100ff match=%b", match);
    addr = 20'h1_0100; #1;
    if (match !== 2'b00) $fatal(1, "10100 match=%b", match);
    addr = 20'h3_0000; #1;
    if (match !== 2'b00) $fatal(1, "30000 match=%b", match);
    $display("PASSED");
    $finish;
  end
endmodule
EOF2

nvc --work=w4  -a paramxz1.sv -e paramxz1 -r paramxz1 >o4.txt 2>&1
grep -q 'PASSED' o4.txt

nvc --work=w2  -a paramxz1.sv -e --2state=all paramxz1 -r paramxz1 >o2.txt 2>&1
grep -q 'PASSED' o2.txt

nvc --work=w2o -a paramxz1.sv -e --2state=all --rtl-islands=off paramxz1 -r paramxz1 >o2o.txt 2>&1
grep -q 'PASSED' o2o.txt
