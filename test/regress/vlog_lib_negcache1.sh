set -xe

# Verify negative unit-lookup cache invalidation in a single process:
# 1. Forward reference across files in one -a
# 2. Chained -a / -e / -a / -e / -r where the second -a defines a unit
#    that the first -a missed
# 3. Separate --work libraries and -L search path

cat >fwd1.sv <<'EOF'
module fwd_top;
  wire [7:0] y;
  fwd_leaf u0 (.a(8'h2a), .y(y));
  initial begin
    #1;
    $display("fwd=%0d", y);
  end
endmodule
EOF

cat >fwd2.sv <<'EOF'
module fwd_leaf (input [7:0] a, output [7:0] y);
  assign y = a + 8'd1;
endmodule
EOF

nvc --work=wfwd -a fwd1.sv fwd2.sv -e fwd_top -r >fwd.txt 2>&1 || { cat fwd.txt; exit 1; }
grep -q "fwd=43" fwd.txt

cat >chain_a.sv <<'EOF'
module chain_top1;
  initial $display("chain1");
endmodule

module chain_holder (output [7:0] y);
  chain_late u0 (.y(y));
endmodule
EOF

cat >chain_b.sv <<'EOF'
module chain_late (output [7:0] y);
  assign y = 8'd99;
endmodule

module chain_top2;
  wire [7:0] y;
  chain_holder u0 (.y(y));
  initial begin
    #1;
    $display("chain2=%0d", y);
  end
endmodule
EOF

nvc --work=wchain -a chain_a.sv -e chain_top1 -a chain_b.sv -e chain_top2 -r >chain.txt 2>&1 || { cat chain.txt; exit 1; }
grep -q "chain2=99" chain.txt
if grep -q "chain1" chain.txt; then exit 1; fi

# Separate --work library referencing a pre-analysed library via -L
mkdir -p extlibs
cat >ext_pkg.vhd <<'EOF'
package ext_pkg is
  constant C_VAL : integer := 77;
end package;
EOF

cat >use_ext.vhd <<'EOF'
library extlib;
use extlib.ext_pkg.all;

entity use_ext_tb is
end entity;

architecture beh of use_ext_tb is
begin
  process is
  begin
    report "ext=" & integer'image(C_VAL);
    wait;
  end process;
end architecture;
EOF

nvc --work=extlib:extlibs/extlib -a ext_pkg.vhd
nvc --work=wext -L extlibs -a use_ext.vhd -e use_ext_tb -r >ext.txt 2>&1 || { cat ext.txt; exit 1; }
grep -q "ext=77" ext.txt
