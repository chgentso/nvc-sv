// Interaction of immediate force/release with NBAs, $display, $strobe and
// $monitor (IEEE 1800-2017 10.6.2, 4.5, 21.2.3).
`timescale 1ns/1ns
module svforce_imm3;
  logic [7:0] r1 = 8'h11, r2 = 8'h11, r3 = 8'h11, r4 = 8'h11, r5 = 8'h11;
  logic [7:0] d = 8'h10;
  wire  [7:0] w = d;

  logic [7:0] md = 8'h11;
  wire  [7:0] mw = md;
  logic [7:0] mr = 8'h22;

  initial begin
    $monitor("%0t MONITOR mw=%h mr=%h", $time, mw, mr);
    #1;
    // A: NBA before force -> force overrides NBA
    r1 <= 8'h22;
    force r1 = 8'hAA;
    $display("A active: r1=%h", r1);
    $strobe("A strobe: r1=%h", r1);

    // B: NBA while forced -> force overrides NBA
    force r2 = 8'hBB;
    r2 <= 8'h22;
    $display("B active: r2=%h", r2);
    $strobe("B strobe: r2=%h", r2);

    // C: force, NBA, release in same active region -> NBA takes effect
    force r3 = 8'hCC;
    r3 <= 8'h33;
    release r3;
    $display("C active: r3=%h", r3);
    $strobe("C strobe: r3=%h", r3);

    // D: NBA, force, release in same active region -> NBA takes effect
    r4 <= 8'h44;
    force r4 = 8'hDD;
    release r4;
    $display("D active: r4=%h", r4);
    $strobe("D strobe: r4=%h", r4);

    // E: release then NBA
    force r5 = 8'hEE;
    #1;
    release r5;
    r5 <= 8'h55;
    $display("E active: r5=%h", r5);
    $strobe("E strobe: r5=%h", r5);

    // F: net driver updated via NBA in same step as release
    #1;
    force w = 8'h99;
    #1;
    d <= 8'h66;
    release w;
    $display("F active: w=%h", w);
    $strobe("F strobe: w=%h", w);

    // $display / $strobe / $monitor around force and release
    #10;
    force mw = 8'hAA;
    force mr = 8'hBB;
    $display("%0t DISPLAY after force: mw=%h mr=%h", $time, mw, mr);
    $strobe("%0t STROBE after force: mw=%h mr=%h", $time, mw, mr);

    #10;
    md = 8'h33;
    mr = 8'h44;
    $display("%0t DISPLAY while forced: mw=%h mr=%h", $time, mw, mr);
    $strobe("%0t STROBE while forced: mw=%h mr=%h", $time, mw, mr);

    #10;
    release mw;
    release mr;
    $display("%0t DISPLAY after release: mw=%h mr=%h", $time, mw, mr);
    $strobe("%0t STROBE after release: mw=%h mr=%h", $time, mw, mr);

    #10;
    force mw = 8'hFF;
    $display("%0t DISPLAY mid-step forced: mw=%h", $time, mw);
    release mw;
    $display("%0t DISPLAY mid-step released: mw=%h", $time, mw);
    $strobe("%0t STROBE mid-step: mw=%h", $time, mw);

    #10 $finish;
  end
endmodule
