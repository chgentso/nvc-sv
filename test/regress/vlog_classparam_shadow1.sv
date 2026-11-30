class csh1_base; static int v = 5; int w = 6; endclass
class csh1_int extends csh1_base; int v = 9; endclass
class csh1_param extends csh1_base;
  localparam int v = 23;
  parameter int w = 24;
endclass
class csh1_deeper extends csh1_param; endclass
module vlog_classparam_shadow1;
  csh1_int i; csh1_param p; csh1_deeper d;
  initial begin
    i = new; p = new; d = new;
    $display("%0d %0d %0d %0d %0d", i.v, p.v, p.w, d.v, csh1_base::v);
  end
endmodule
