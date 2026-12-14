set -xe

# Analysing a file again over a library from a previous analysis: the
# parser looks up the interface declared later in the file and must not
# load the stale copy that depends on the package analysed just before

cat >svreana1.sv <<'EOT'
package svreana1_pkg;
  typedef struct packed {
    logic [3:0] a;
    logic [3:0] b;
  } pair_t;

  class caller;
    virtual svreana1_if vif;
    function void apply();
      vif.set_pair('{a: 4'hC, b: 4'h3});
    endfunction
  endclass
endpackage

interface svreana1_if ();
  import svreana1_pkg::*;
  pair_t p;
  function automatic void set_pair(pair_t val);
    p = val;
  endfunction
endinterface

module svreana1;
  import svreana1_pkg::*;
  svreana1_if i ();
  initial begin
    caller c = new;
    c.vif = i;
    c.apply();
    if (i.p === 8'hC3) $display("PASSED");
    else $display("FAILED %h", i.p);
  end
endmodule
EOT

nvc -a svreana1.sv
nvc -a svreana1.sv
nvc -e svreana1
nvc -r svreana1 | tee out.txt
grep PASSED out.txt
