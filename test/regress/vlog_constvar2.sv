// A variable the design never writes is read as its constant initial
// value; a tool may still read it but writing it needs --access
// (vlog_constvar2.sh)
typedef logic [1023:0] uvm_hdl_data_t;
import "DPI-C" context function int uvm_hdl_read(string path, output uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_deposit(string path, uvm_hdl_data_t value);

module vlog_constvar2_dut (input logic [7:0] d, output logic [7:0] q);
  logic [7:0] cfg = 8'h05;   // Never written by the design
  assign q = d ^ cfg;
endmodule

module vlog_constvar2;
  logic [7:0] d = 8'h10, q;
  uvm_hdl_data_t v;
  int ok;
  string root = "vlog_constvar2";
  vlog_constvar2_dut u(.d(d), .q(q));

  initial begin
    #1;
    ok = uvm_hdl_read({root, ".u.cfg"}, v);
    $display("read cfg: ok=%0d value=%h q=%h", ok, v[7:0], q);
    ok = uvm_hdl_deposit({root, ".u.cfg"}, 8'h40);
    $display("deposit cfg: ok=%0d", ok);
    d = 8'h11;
    #1;
    ok = uvm_hdl_read({root, ".u.cfg"}, v);
    $display("after: value=%h q=%h", v[7:0], q);
    $finish;
  end
endmodule
