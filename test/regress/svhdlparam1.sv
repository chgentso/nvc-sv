// uvm_hdl_read of a parameter returns its value; a parameter cannot be
// deposited, forced or released (the UVM backdoor routines over VPI,
// where a parameter is a vpiParameter with a value)
typedef logic [1023:0] uvm_hdl_data_t;
import "DPI-C" context function int uvm_hdl_check_path(string path);
import "DPI-C" context function int uvm_hdl_deposit(string path, uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_force(string path, uvm_hdl_data_t value);
import "DPI-C" context function int uvm_hdl_release(string path);
import "DPI-C" context function int uvm_hdl_read(string path, output uvm_hdl_data_t value);

module sub #(parameter int unsigned P = 1,
             parameter logic [11:0] W = 12'h000,
             parameter Q = 5) ();
  localparam logic [3:0] L = 4'b10x1;
  localparam int N = -2;
  logic [7:0] v = 8'h5a;
endmodule

module svhdlparam1;
  if (1) begin : g
    sub #(.P(3), .W(12'habc)) u ();
  end

  task check(string path, logic [31:0] want, int want_ok = 1);
    uvm_hdl_data_t d;
    int ok;
    d = '0;
    ok = uvm_hdl_read(path, d);
    if (ok !== want_ok || (ok && d[31:0] !== want))
      $display("FAIL %s: ok=%0d value=%h", path, ok, d[31:0]);
    else if (!ok)
      $display("%s: ok=%0d", path, ok);
    else
      $display("%s: ok=%0d value=%h", path, ok, d[31:0]);
  endtask

  initial begin
    #1;
    check("svhdlparam1.g.u.v", 32'h5a);
    check("svhdlparam1.g.u.P", 3);
    check("svhdlparam1.g.u.W", 32'habc);
    check("svhdlparam1.g.u.W[7:4]", 32'hb);
    check("svhdlparam1.g.u.Q", 5);
    check("svhdlparam1.g.u.L", 32'b10x1);
    check("svhdlparam1.g.u.N", -2);
    check("svhdlparam1.g.u.NOPE", 0, 0);
    $display("check_path %0d", uvm_hdl_check_path("svhdlparam1.g.u.P"));
    $display("deposit %0d", uvm_hdl_deposit("svhdlparam1.g.u.P", 7));
    $display("force %0d", uvm_hdl_force("svhdlparam1.g.u.P", 7));
    $display("release %0d", uvm_hdl_release("svhdlparam1.g.u.P"));
    check("svhdlparam1.g.u.P", 3);
  end
endmodule
