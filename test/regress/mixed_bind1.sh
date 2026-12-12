set -xe

# A component without a binding indication is bound to a VHDL entity
# visible at the instance in preference to a Verilog module of the same
# name, whatever other libraries are loaded for other top-level units

cat >pa.vhd <<EOF
package comp is
  component X port (a : in bit; q : out bit); end component;
end package;
entity X is port (a : in bit; q : out bit); end;
architecture a of X is begin q <= a; assert false report "VHDL X" severity note; end;
EOF

cat >lb.v <<EOF
module X(input a, output q); assign q = a; initial \$display("VERILOG X"); endmodule
module glbl; endmodule
EOF

cat >t.vhd <<EOF
library liba; use liba.comp.all;
entity t is end;
architecture a of t is signal a, q : bit; begin
 u: X port map (a, q);
end;
EOF

nvc --std=08 --work=liba -a pa.vhd
nvc --std=08 --work=libb -a lb.v
nvc --std=08 -L . -a t.vhd

nvc --std=08 -L . -e t
nvc --std=08 -L . -r t 2>&1 | tee out1
grep "VHDL X" out1

nvc --std=08 -L . -e t libb.glbl
nvc --std=08 -L . -r t 2>&1 | tee out2
grep "VHDL X" out2
! grep "VERILOG X" out2
