// A covergroup constructed in the initialiser of a variable whose
// coverpoints, guard and sampling event are hierarchical names in an
// instance declared later in the module

module svcghier1_sub (input logic clk);
  logic [7:0] cnt = 0;
  logic en = 0;
  always @(posedge clk) begin
    cnt <= cnt + 1;
    en <= ~en;
  end
endmodule

module svcghier1;
  logic clk = 0;
  always #5 clk = ~clk;

  covergroup cg @(posedge u.clk);
    cp_cnt : coverpoint u.cnt iff (u.en) {
      bins lo = {[0:7]};
      bins hi = {[8:15]};
      bins top = {[200:255]};
    }
  endgroup

  cg cgi = new;

  svcghier1_sub u (.clk);

  initial begin
    #200;
    $display("cov %0.2f", cgi.get_coverage());
    $display("cp %0.2f", cgi.cp_cnt.get_coverage());
    $finish;
  end
endmodule
