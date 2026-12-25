set -x

# Verify that a parameterized derived class in a precompiled package overriding
# an extern protected virtual method compiles and runs when specialized from a
# separate analysis unit, while mismatched visibility overrides are still
# rejected (IEEE 1800-2017 8.20).

cat > base_pkg.sv <<'EOF'
package base_pkg;
  class base_seqr;
    extern protected virtual function int m_count();
    function int get_count();
      return m_count();
    endfunction
  endclass

  function int base_seqr::m_count();
    return 1;
  endfunction

  class param_seqr #(type T = int) extends base_seqr;
  endclass

  class leaf_seqr #(type REQ = int, type RSP = REQ) extends param_seqr #(REQ);
    extern protected virtual function int m_count();
  endclass

  function int leaf_seqr::m_count();
    return 2;
  endfunction
endpackage
EOF

cat > user_top.sv <<'EOF'
import base_pkg::*;

class my_item;
  int v;
endclass

class my_seqr extends leaf_seqr #(my_item);
endclass

module user_top;
  initial begin
    my_seqr s = new();
    if (s.get_count() != 2)
      $fatal(1, "expected 2, got %0d", s.get_count());
    $display("PASSED");
  end
endmodule
EOF

nvc -a base_pkg.sv
nvc -a user_top.sv
nvc -e user_top
nvc -r user_top

cat > bad_vis.sv <<'EOF'
import base_pkg::*;

class bad_seqr extends base_seqr;
  virtual function int m_count();
    return 3;
  endfunction
endclass
EOF

if nvc -a bad_vis.sv > err.out 2>&1; then
  echo "FAIL: mismatched visibility override accepted"
  exit 1
fi
grep -q "visibility does not match" err.out
