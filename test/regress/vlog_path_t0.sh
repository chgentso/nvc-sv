set -xe

# IEEE 1800-2017 30.5.3: the delay of a module path is that of the source
# with the youngest event.  A net driven by a primitive or an assignment
# changes at time zero when its driver first runs, wherever that driver is
# evaluated, so the path from it counts as an event at time 0 in the kernel
# (islands off), the islands and svsim, and the path of a source that has no
# event at time 0 (a register that is still x, a primitive with an initial
# value before the processes have run) does not.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path_t0.sv <<'EOF2'
`timescale 1ns/1ps

primitive u_seq (q, c, d);
  output q;
  reg q;
  input c, d;
  table
    // c  d : q : q+
    (01) 0 : ? : 0;
    (01) 1 : ? : 1;
    (1?) ? : ? : -;
    (?0) ? : ? : -;
    ?  (??) : ? : -;
  endtable
endprimitive

primitive u_seqi (q, c, d);
  output q;
  reg q;
  input c, d;
  initial q = 1'b1;
  table
    (01) 0 : ? : 0;
    (01) 1 : ? : 1;
    (1?) ? : ? : -;
    (?0) ? : ? : -;
    ?  (??) : ? : -;
  endtable
endprimitive

module u_icell (output q, input c, d);
  u_seqi u0 (q, c, d);
endmodule

primitive u_comb (y, a, b);
  output y;
  input a, b;
  table
    0 0 : 1;
    0 1 : 0;
    1 0 : 0;
    1 1 : 1;
  endtable
endprimitive

module u_ccell (output y, input a, b);
  u_comb u0 (y, a, b);
endmodule

module u_cell (output q, input c, d);
  u_seq u0 (q, c, d);
endmodule

module u_inv (output y, input a);
  assign y = ~a;
endmodule

module u_ff (output reg q, input c, d);
  always @(posedge c) q <= d;
endmodule

// Two paths with different delays: the one from the source whose last event
// is younger wins, the shorter on a tie
module p_cell (output y, input a, b, c);
  reg y_r;
  assign y = y_r;
  always @(a or b or c)
    if ((a ^ b ^ c) === 1'b0 || (a ^ b ^ c) === 1'b1)
      y_r = a & b | c;
    else
      y_r = 1'bx;
  specify
    (a => y) = 1;
    (b => y) = 3;
    (c => y) = 5;
  endspecify
endmodule

// The flip-flop output has no event at 0, so the path from it never wins
module p_cell2 (output y, input a, b, c);
  reg y_r;
  assign y = y_r;
  always @(a or b or c)
    if ((a ^ b ^ c) === 1'b0 || (a ^ b ^ c) === 1'b1)
      y_r = a & b | c;
    else
      y_r = 1'bx;
  specify
    (a => y) = 1;
    (b => y) = 3;
    (c => y) = 2;
  endspecify
endmodule

module p_cell3 (output y, input a, b, c);
  reg y_r;
  assign y = y_r;
  always @(a or b or c)
    if ((a ^ b ^ c) === 1'b0 || (a ^ b ^ c) === 1'b1)
      y_r = a & b | c;
    else
      y_r = 1'bx;
  specify
    (a => y) = 1;
    (b => y) = 4;
    (c => y) = 2;
  endspecify
endmodule

module path_t0;
  reg clk = 0, d = 1, z = 0;
  wire uq, ui, inv, fq, cq, y, y2, y3;

  // uq: output of a sequential UDP with no initial value, an event at 0
  // inv: driven by a continuous assignment, an event at 0
  // fq: a flip-flop output with no initial value, no event at 0
  u_cell u1 (.q(uq), .c(clk), .d(d));
  u_inv  u2 (.y(inv), .a(z));
  u_ff   u3 (.q(fq), .c(clk), .d(d));
  u_ccell u5 (.y(cq), .a(z), .b(d));
  u_icell u7 (.q(ui), .c(clk), .d(d));
  p_cell u4 (.y(y), .a(uq), .b(inv), .c(fq));
  p_cell2 u6 (.y(y2), .a(fq), .b(inv), .c(cq));
  // ui has an initial value: no event until the processes have run
  p_cell3 u8 (.y(y3), .a(ui), .b(inv), .c(fq));

  always @(y) $display("%0t y=%b", $realtime, y);
  always @(y2) $display("%0t y2=%b", $realtime, y2);
  always @(y3) $display("%0t y3=%b", $realtime, y3);

  initial begin
    #10 clk = 1;
    #10 clk = 0; z = 1;
    #10 clk = 1; d = 0;
    #10 $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wd -a path_t0.sv -e path_t0
nvc --work=wo -a path_t0.sv -e --rtl-islands=off path_t0
nvc --work=wf -a path_t0.sv -e --sv-engine=fast path_t0
run d nvc --work=wd -r path_t0
run o nvc --work=wo -r path_t0
run f env NVC_SVSIM_STRICT=1 nvc --work=wf -r path_t0

cat >gold.txt <<'EOF2'
1000 y=x
2000 y2=x
4000 y3=x
11000 y=1
11000 y2=1
12000 y3=1
31000 y=0
31000 y3=0
32000 y2=0
EOF2

diff -u gold.txt o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
