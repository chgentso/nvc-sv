`timescale 1ns/1ns
// Multi-clock leaf / leading-delay properties inside nexttime, always, and
// nested clock scopes must align to the inner clock rather than taking the
// single-clock fast path in seq_as_property().
module svamulticlk4;
  bit clk1 = 0, clk2 = 0, b = 0;
  int fails = 0;

  a_next: assert property (@(posedge clk1) nexttime (@(posedge clk2) b))
    else begin
      $display("FAIL a_next t=%0t", $time);
      fails++;
    end

  a_alw: assert property (@(posedge clk1) always (@(posedge clk2) b))
    else begin
      $display("FAIL a_alw t=%0t", $time);
      fails++;
    end

  a_nest: assert property (@(posedge clk1) @(posedge clk2) b)
    else begin
      $display("FAIL a_nest t=%0t", $time);
      fails++;
    end

  initial begin
    #1 b = 0;
    #4 clk1 = 1; #5 clk1 = 0;  // t=5 (clk1): b=0
    #1 b = 1;
    #4 clk2 = 1; #5 clk2 = 0;  // t=15 (clk2): b=1
    #1 b = 0;
    #4 clk1 = 1; #5 clk1 = 0;  // t=25 (clk1): b=0
    #1 b = 1;
    #4 clk2 = 1; #5 clk2 = 0;  // t=35 (clk2): b=1
    #5;
    if (fails != 0)
      $fatal(1, "unexpected failures: %0d", fails);
    $display("PASSED");
    $finish;
  end
endmodule
