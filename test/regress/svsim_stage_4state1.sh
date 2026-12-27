#!/bin/sh
set -xe

# P1-2 regression: inline 1-bit NET stage fast paths must fall back for
# 4-state transitions (1->X, 1->Z, Z->X) so asymmetric SDF INTERCONNECT delays
# match the kernel exactly.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >st4.sv <<'EOF2'
`timescale 1ns/1ps

module leaf (input wire a, output wire y);
  assign y = a;
endmodule

module top;
  reg drv = 1'b0;
  wire w;
  leaf u0 (.a(drv), .y(w));

  always @(w)
    $display("CHG t=%0t w=%b", $time, w);

  initial begin
    #1000 drv = 1'b1;
    #1000 drv = 1'bx;
    #1000 drv = 1'b0;
    #1000 drv = 1'b1;
    #1000 drv = 1'bz;
    #1000 drv = 1'bx;
    #1000 drv = 1'b0;
    #1000;
    $display("DONE w=%b", w);
    $finish;
  end
endmodule
EOF2

cat >st4.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DESIGN "top")
  (DIVIDER .)
  (TIMESCALE 1ps)
  (CELL (CELLTYPE "top") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT drv u0.a (100:100:100) (300:300:300))
    ))
  )
)
EOF2

nvc --work=w_off --rtl-islands=off -a st4.sv
nvc --work=w_off --rtl-islands=off -e --sdf=st4.sdf top
nvc --work=w_off --rtl-islands=off -r top 2>&1 | nodebug | grep -E '^(CHG|DONE) ' > h_off.txt

nvc --work=w_fast --sv-engine=fast -a st4.sv
nvc --work=w_fast --sv-engine=fast -e --sdf=st4.sdf top
nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug | grep -E '^(CHG|DONE) ' > h_fast1.txt
nvc --work=w_fast --sv-engine=fast -r --threads=4 top 2>&1 | nodebug | grep -E '^(CHG|DONE) ' > h_fast4.txt

diff -u h_off.txt h_fast1.txt
diff -u h_off.txt h_fast4.txt
