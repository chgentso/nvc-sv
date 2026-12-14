set -xe

# A fused always_comb block which reports unique or priority violations
# has an implicit sensitivity list with a term for every read.  Terms
# selecting the same bits share one copy in the run guard, so a block
# which reads the same signals many times is still fused (its island is
# not ejected) and runs again only when a value it reads changed.  Output
# must be the same as NVC_RTL_ISLANDS=off.

{
  cat <<'EOF2'
module guard3_prod (input logic [7:0] a, input logic [1:0] sel,
                    output logic [2:0] y);
  always_comb begin
EOF2
  printf '    y = a[2:0]'
  for i in $(seq 1 80); do printf ' ^ a[2:0]'; done
  printf ';\n'
  cat <<'EOF2'
    unique case (sel)
      2'd0: y = 3'd1;
      2'd1: y = 3'd2;
      2'd2: y = 3'd3;
    endcase
  end
endmodule

module guard3_cons (input logic [2:0] y, output logic [2:0] z);
  assign z = y + 3'd1;
endmodule

module guard3;
  logic [7:0] a = 8'h05;
  logic [1:0] sel = 0;
  logic [2:0] y, z;
  guard3_prod p (.*);
  guard3_cons c (.*);
  always @(y or z) $display("%0t y=%0d z=%0d", $time, y, z);
  initial begin
    #1 sel = 1;
    #1 a = 8'h06;       // Same bits as before the xor: the block runs
    #1 a = 8'h86;       // a[7] is not read: does not run
    #1 sel = 3;         // Violation
    #1 a = 8'h87;       // Runs again: second violation
    #1 $finish;
  end
endmodule
EOF2
} > guard3.sv

NVC_RTL_ISLANDS=off nvc --work=woff -a guard3.sv -e guard3
NVC_RTL_ISLANDS=hier nvc --work=won -a guard3.sv -e guard3
NVC_RTL_ISLANDS=off nvc --work=woff -r guard3 2>&1 \
   | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' -e '/^\*\* Debug: /d' > off.txt
NVC_RTL_ISLANDS=hier NVC_DUMP_ISLANDS=1 nvc --work=won -r guard3 2>&1 \
   | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' -e '/^\*\* Debug: /d' > def.txt
cat off.txt
test $(grep -c 'unique case violation' off.txt) = 2

# Both modules stay islands (not checked under NVC_SV_ENGINE=fast, which has
# no islands: only the output is compared then)
test "${NVC_SV_ENGINE:-}" = fast || test "${NVC_SV_ENGINE:-}" = core \
  || grep 'ISLAND_HIER: islands=2 ' def.txt
grep -v '^ISLAND_' def.txt > def2.txt
diff -u off.txt def2.txt
