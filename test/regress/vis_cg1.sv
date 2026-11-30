// A covergroup and a function of a module read variables the access plan
// would otherwise leave for the SV engine to decide (vis_cg1.sh): the
// constructor of the covergroup runs with the declarations, so the
// variables it reads keep their place in the instance
module vis_cg1;
  bit [3:0] v;
  bit [1:0] w;
  logic [3:0] n;
  assign n = v + 4'd1;
  covergroup cg;
    cp: coverpoint v { bins lo = {[0:3]}; bins hi = {[4:15]}; }
    cw: coverpoint w;
  endgroup
  cg c = new;
  function int twice_n();
    return 2 * n;
  endfunction
  initial begin
    v = 1; w = 2; #1 c.sample();
    v = 5; #1 c.sample();
    $display("cov=%0.1f n2=%0d", c.cp.get_inst_coverage(), twice_n());
    $finish;
  end
endmodule
