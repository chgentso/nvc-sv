typedef reg [7:0] CHECK;

module cmpb_typename1;
  task t;
    CHECK: assert (1);
  endtask
  initial begin
    begin
      CHECK: assert (1);
    end
    t;
    $display("label ok");
  end
endmodule
