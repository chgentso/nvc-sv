// UVM-style register backdoor by a path built at run time, which the
// access plan cannot see (vis_hdl1.sh): a flop only logic reads is read
// and deposited with its true value; a net no logic reads gives an error
typedef logic [1023:0] uvm_hdl_data_t;
import "DPI-C" context function int uvm_hdl_read(string path, output uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_deposit(string path, uvm_hdl_data_t value);

module vis_hdl1_dut (input logic clk, input logic [7:0] d, output logic [7:0] q);
  logic [7:0] r;        // Only the logic of q reads it
  logic [7:0] unused;   // No logic reads it
  always_ff @(posedge clk) r <= d;
  assign q = r + 8'd1;
  assign unused = d ^ 8'h55;
endmodule

module vis_hdl1;
  logic clk = 0;
  logic [7:0] d = 8'h10, q;
  uvm_hdl_data_t v;
  int ok;
  string root = "vis_hdl1";
  vis_hdl1_dut u(.clk(clk), .d(d), .q(q));

  function string path(string name);
    return $sformatf("%s.u.%s", root, name);
  endfunction

  initial begin
    #1 clk = 1;
    #1 clk = 0;
    ok = uvm_hdl_read(path("r"), v);
    $display("read r: ok=%0d value=%h q=%h", ok, v[7:0], q);
    ok = uvm_hdl_deposit(path("r"), 8'h40);
    #1;
    ok = uvm_hdl_read(path("r"), v);
    $display("deposit r: ok=%0d value=%h q=%h", ok, v[7:0], q);
    ok = uvm_hdl_read({path("r"), "[6:4]"}, v);
    $display("read r[6:4]: ok=%0d value=%b", ok, v[2:0]);
    #1 clk = 1;
    #1 clk = 0;
    ok = uvm_hdl_read(path("r"), v);
    $display("clocked r: ok=%0d value=%h q=%h", ok, v[7:0], q);
    v = '0;
    ok = uvm_hdl_read(path("unused"), v);
    $display("read unused: ok=%0d", ok);
    $finish;
  end
endmodule
