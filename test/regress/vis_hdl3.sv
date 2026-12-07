// Package-wrapped uvm_hdl_* backdoor calls (no import in the module) and
// late runtime paths ($dumpvars, --wave, --cover) under --access=auto
// (vis_hdl3.sh).
package vis_hdl3_pkg;
  typedef logic [1023:0] hdl_data_t;
  import "DPI-C" context function int uvm_hdl_read(string path, output hdl_data_t value);
  import "DPI-C" context function int uvm_hdl_deposit(string path, hdl_data_t value);

  function int rd(string path, output hdl_data_t value);
    return uvm_hdl_read(path, value);
  endfunction

  function int wr(string path, hdl_data_t value);
    return uvm_hdl_deposit(path, value);
  endfunction
endpackage

module vis_hdl3_dut (input logic clk, input logic [7:0] d, output logic [7:0] q);
  logic [7:0] r;
  logic [7:0] unused;
  always_ff @(posedge clk) r <= d;
  assign q = r + 8'd1;
  assign unused = d ^ 8'h55;
endmodule

module vis_hdl3;
  logic clk = 0;
  logic [7:0] d = 8'h12, q;
  vis_hdl3_pkg::hdl_data_t v;
  int ok;
  string root = "vis_hdl3";
  vis_hdl3_dut u(.clk(clk), .d(d), .q(q));

  initial begin
    #1 clk = 1;
    #1 clk = 0;
    ok = vis_hdl3_pkg::rd({root, ".u.r"}, v);
    $display("read r: ok=%0d value=%h q=%h", ok, v[7:0], q);
    ok = vis_hdl3_pkg::wr({root, ".u.r"}, 8'h30);
    #1;
    ok = vis_hdl3_pkg::rd({root, ".u.r"}, v);
    $display("deposit r: ok=%0d value=%h q=%h", ok, v[7:0], q);
    v = '0;
    ok = vis_hdl3_pkg::rd({root, ".u.unused"}, v);
    $display("read unused: ok=%0d", ok);
    $finish;
  end
endmodule

module vis_hdl3_late;
  logic clk = 0;
  logic [7:0] d = 8'h20, q;
  vis_hdl3_dut u(.clk(clk), .d(d), .q(q));

  initial begin
    #10 $dumpvars(0, vis_hdl3_late);
    #1 clk = 1;
    #1 clk = 0;
    d = 8'h25;
    #1 clk = 1;
    #1 clk = 0;
    $display("late q=%h", q);
    $finish;
  end
endmodule
