module out_bit_toggle (output bit o);
  int neg_cnt = 0;
  bit seen_init;
  initial seen_init = (o === 1'b0);
  always @(negedge o) neg_cnt++;
  always #5 o = ~o;
endmodule

module out_bit_assign (output bit o);
  wire a = 1'b0;
  wire b = 1'b0;
  int neg_cnt = 0;
  assign o = a ^ b;
  always @(negedge o) neg_cnt++;
endmodule

module out_logic_drv (output logic o, input logic drv);
  logic init_val;
  initial init_val = o;
  always @(drv) o = drv;
endmodule

module in_bit_chk (input bit i, output bit seen);
  assign seen = i;
endmodule

module vlog_port_2state_collapse1;
  logic w_tog, w_asg, drv;
  bit   b_from_logic;
  logic l_in = 1'bx;
  bit   b_seen;

  out_bit_toggle u_tog (.o(w_tog));
  out_bit_assign u_asg (.o(w_asg));
  out_logic_drv  u_log (.o(b_from_logic), .drv(drv));
  in_bit_chk     u_in  (.i(l_in), .seen(b_seen));

  initial begin
    #1;
    if (!u_tog.seen_init) begin
      $display("FAIL: output bit did not initialize to 0");
      $stop;
    end
    if (u_tog.o !== 1'b0 || w_tog !== 1'b0) begin
      $display("FAIL: t=1 u_tog.o=%b w_tog=%b", u_tog.o, w_tog);
      $stop;
    end
    if (u_asg.neg_cnt != 0 || w_asg !== 1'b0) begin
      $display("FAIL: spurious negedge on output bit (%0d) or w_asg=%b",
               u_asg.neg_cnt, w_asg);
      $stop;
    end
    if (u_log.init_val !== 1'bx || b_from_logic !== 1'b0) begin
      $display("FAIL: output logic init=%b b_from_logic=%b",
               u_log.init_val, b_from_logic);
      $stop;
    end
    if (b_seen !== 1'b0) begin
      $display("FAIL: input bit from X actual=%b", b_seen);
      $stop;
    end

    #5; // t=6: first toggle at t=5 must produce 1, not 0
    if (u_tog.o !== 1'b1 || w_tog !== 1'b1) begin
      $display("FAIL: t=6 u_tog.o=%b w_tog=%b", u_tog.o, w_tog);
      $stop;
    end

    drv = 1'b1;
    #1;
    if (u_log.o !== 1'b1 || b_from_logic !== 1'b1) begin
      $display("FAIL: drv=1 u_log.o=%b b=%b", u_log.o, b_from_logic);
      $stop;
    end

    drv = 1'bx;
    #1;
    if (u_log.o !== 1'bx || b_from_logic !== 1'b0) begin
      $display("FAIL: drv=x u_log.o=%b b=%b", u_log.o, b_from_logic);
      $stop;
    end

    #4; // t=12: second toggle at t=10 -> 0 (one negedge)
    if (u_tog.o !== 1'b0 || w_tog !== 1'b0 || u_tog.neg_cnt != 1) begin
      $display("FAIL: t=12 u_tog.o=%b w_tog=%b neg=%0d",
               u_tog.o, w_tog, u_tog.neg_cnt);
      $stop;
    end

    $display("PASSED");
    $finish;
  end
endmodule
