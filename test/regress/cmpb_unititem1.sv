export "DPI-C" task readHEX;
task readHEX(input int a);
  $display("hex %0d", a);
endtask

process p;

module cmpb_unititem1;
  initial begin
    p = process::self();
    readHEX(7);
  end
endmodule
