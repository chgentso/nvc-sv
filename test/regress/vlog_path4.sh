set -xe

# Module paths that are not applied are reported: a path to an inout port,
# from a net that is not an input port or with a condition that reads one
# are ignored with a warning, and an output port with paths connected to a
# member held in memory is not supported.  --no-specify removes the paths.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path4.v <<'EOF2'
`timescale 1ns/1ps
module m_inout (inout io, input a);
  assign io = a;
  specify
    (a => io) = 5;
  endspecify
endmodule

module m_src (output y, input a);
  wire w;
  assign w = a;
  assign y = w;
  specify
    (w => y) = 5;
  endspecify
endmodule

module m_cond (output y, input a);
  reg n [0:1];   // A memory cannot be read by a condition
  initial n[0] = 1'b1;
  assign y = a;
  specify
    if (n[0]) (a => y) = 5;
  endspecify
endmodule

module path4;
  reg a = 0;
  wire io, y1, y2;
  m_inout u1 (.io(io), .a(a));
  m_src u2 (.y(y1), .a(a));
  m_cond u3 (.y(y2), .a(a));
  initial begin
    #10 a = 1;
    #1 $display("%b %b %b", io, y1, y2);
    $finish;
  end
endmodule
EOF2

cat >path4c.sv <<'EOF2'
`timescale 1ns/1ps
module m_buf (output y, input a);
  assign y = a;
  specify
    (a => y) = 5;
  endspecify
endmodule

module path4c;
  reg a = 0;
  struct { logic w1; } s;
  m_buf u (.y(s.w1), .a(a));
  initial begin #10 a = 1; #6 $display("%b", s.w1); $finish; end
endmodule
EOF2

nvc --work=w1 -a path4.v -e path4 -r > out.txt 2>&1
grep -q "module path delay to inout port 'io' is not supported" out.txt
grep -q "module path source 'w' is not an input port" out.txt
grep -q "the condition of a module path may only use input ports" out.txt
grep -q '^1 1 1$' out.txt

nvc --work=w2 -a path4c.sv -e path4c -r > outc.txt 2>&1 && exit 1
grep -q "sorry, a module path delay to an output port connected to a member held in memory is not supported" outc.txt

nvc --work=w3 -a path4.v -e --no-specify path4 -r > outn.txt 2>&1
! grep -q "module path" outn.txt
nvc --work=w4 -a path4c.sv -e --no-specify path4c -r > outcn.txt 2>&1
grep -q '^1$' outcn.txt
