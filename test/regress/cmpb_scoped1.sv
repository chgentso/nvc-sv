package p;
  event e;
  localparam time D = 5;
endpackage

event ue;

module cmpb_scoped1;
  initial begin
    #p::D $display("after p::D %0t", $time);
    -> $unit::ue;
  end
  always @p::e $display("p::e at %0t", $time);
  always @$unit::ue $display("ue at %0t", $time);
  initial #1 -> p::e;
endmodule
