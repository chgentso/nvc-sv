#!/bin/sh
set -xe

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SV_ENGINE NVC_2STATE NVC_SIM_THREADS

# Part 1: 4-state + multi-clock + disable-iff + X-trigger SVA-DFA parity
# across off (DFA=0 ref, DFA=1), fast (DFA=1), core (T=1, T=4 MT forced).
for cfg in off fast core; do
  nvc --work=w_$cfg -a "$TESTDIR/regress/sva_dfa_stress1.sv"
  if [ "$cfg" = "off" ]; then
    nvc --work=w_$cfg -e --rtl-islands=off sva_dfa_stress1
  else
    nvc --work=w_$cfg -e --sv-engine=$cfg sva_dfa_stress1
  fi
done

NVC_SVA_DFA=0 nvc --work=w_off -r sva_dfa_stress1 > ref.txt 2> ref.err
NVC_SVA_DFA=1 nvc --work=w_off -r sva_dfa_stress1 > off1.txt 2> off1.err
NVC_SVA_DFA=1 nvc --work=w_fast -r sva_dfa_stress1 > fast1.txt 2> fast1.err
NVC_SVA_DFA=1 nvc --work=w_core -r --threads=1 sva_dfa_stress1 > core_t1.txt 2> core_t1.err
NVC_SVA_DFA=1 NVC_SV_CORE_MT_FORCE=1 NVC_SV_CORE_MT_MIN_NS=0 \
  nvc --work=w_core -r --threads=4 sva_dfa_stress1 > core_t4.txt 2> core_t4.err

diff -u ref.txt off1.txt
diff -u ref.txt fast1.txt
diff -u ref.txt core_t1.txt
diff -u ref.txt core_t4.txt

grep -q 'A_DIS_OVL PASS' ref.txt
grep -q 'A_DIS_OVL FAIL' ref.txt
grep -q 'A_MCLK PASS' ref.txt
grep -q 'C_OVL HIT' ref.txt
grep -q '^FINAL q=' ref.txt

# Part 2: 2-state-clean SVA parity under --2state=all vs kernel reference
cat > sva_2s.sv <<'EOF'
module sva_2s_dut (
  input  logic clk,
  input  logic rst,
  input  logic req,
  input  logic ack,
  output logic [7:0] cnt
);
  always @(posedge clk) begin
    if (rst) cnt <= 8'h0;
    else     cnt <= cnt + {7'h0, req ^ ack};
  end
  a_req_ack: assert property (@(posedge clk) disable iff (rst) req |-> ##[1:2] ack)
    $display("2S_PASS T=%0t", $time);
  else
    $display("2S_FAIL T=%0t", $time);
endmodule

module sva_2s_tb;
  logic clk = 0, rst = 1, req = 0, ack = 0;
  wire [7:0] cnt;
  sva_2s_dut u (.clk(clk), .rst(rst), .req(req), .ack(ack), .cnt(cnt));
  always #5 clk = ~clk;
  initial begin
    #12 rst = 0;
    @(negedge clk); req = 1; ack = 0;
    @(negedge clk); req = 0; ack = 1;
    @(negedge clk); req = 1; ack = 0;
    @(negedge clk); req = 0; ack = 0;
    @(negedge clk); req = 0; ack = 0;
    @(negedge clk);
    $display("2S_FINAL cnt=%02h", cnt);
    $finish;
  end
endmodule
EOF

nvc --work=w_2s_ref -a sva_2s.sv
nvc --work=w_2s_ref -e --rtl-islands=off sva_2s_tb
NVC_SVA_DFA=0 nvc --work=w_2s_ref -r sva_2s_tb > out_2s_ref.txt

nvc --work=w_2s_all -a sva_2s.sv
nvc --work=w_2s_all -e --2state=all --sv-engine=core sva_2s_tb
NVC_SVA_DFA=1 nvc --work=w_2s_all -r sva_2s_tb > out_2s_all.txt

diff -u out_2s_ref.txt out_2s_all.txt
grep -q '2S_PASS' out_2s_ref.txt
grep -q '2S_FAIL' out_2s_ref.txt
