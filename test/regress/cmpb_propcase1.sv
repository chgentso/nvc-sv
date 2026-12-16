module cmpb_propcase1;
  logic clk = 0, ok = 1;
  logic [1:0] sel = 1;
  property p;
    case (sel)
      default: ok;
    endcase
  endproperty
  assert property (@(posedge clk) p);
  initial begin
    #1 clk = 1;
    #1 $display("done");
  end
endmodule
