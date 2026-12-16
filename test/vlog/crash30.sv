class crash30;
   task run();
   endtask
endclass

module crash30m;
   crash30 p;
   initial if (p.run == '{0}) $display("x");
endmodule
