set -xe

# Re-analysing Verilog files listed via @file and --files over an existing
# work library must register every listed file before parsing the first so a
# forward reference to a unit in a later file does not see the stale copy.

cat >svreana2_pkg.sv <<'EOT'
package svreana2_pkg;
  typedef struct packed {
    logic [3:0] a;
    logic [3:0] b;
  } pair_t;

  class caller;
    virtual svreana2_if vif;
    function void apply();
      vif.set_pair('{a: 4'hA, b: 4'h5});
    endfunction
  endclass
endpackage
EOT

cat >svreana2_if.sv <<'EOT'
interface svreana2_if ();
  import svreana2_pkg::*;
  pair_t p;
  function automatic void set_pair(pair_t val);
    p = val;
  endfunction
endinterface
EOT

cat >svreana2_top.sv <<'EOT'
module svreana2;
  import svreana2_pkg::*;
  svreana2_if i ();
  initial begin
    caller c = new;
    c.vif = i;
    c.apply();
    if (i.p === 8'hA5) $display("PASSED");
    else $display("FAILED %h", i.p);
  end
endmodule
EOT

cat >files.f <<'EOT'
svreana2_pkg.sv
svreana2_if.sv
svreana2_top.sv
EOT

nvc -a @files.f
nvc -a @files.f
nvc -a --files=files.f
nvc -e svreana2
nvc -r svreana2 | tee out.txt
grep PASSED out.txt
