module formallive1(
  input bit clk,
  input bit rst,
  input bit req,
  input bit ack,
  input bit p,
  input bit q
);
  // Weak/Co-Buchi liveness properties -> pure $live cells
  a_ev:    assert property (@(posedge clk) s_eventually ack);
  a_req:   assert property (@(posedge clk) always (req |-> s_eventually ack));
  a_unt:   assert property (@(posedge clk) p s_until q);
  a_untw:  assert property (@(posedge clk) p s_until_with q);
  a_salw:  assert property (@(posedge clk) req |-> s_always[0:2] p);
  a_snxt:  assert property (@(posedge clk) req |-> s_nexttime[2] p);
  a_str:   assert property (@(posedge clk) req |-> strong(##[1:$] ack));
  a_notg:  assert property (@(posedge clk) not (always p));
  a_dis:   assert property (@(posedge clk) disable iff (rst) (req |-> s_eventually ack));
  // General (non-weak) Buchi property -> $fair + $live(0)
  a_fg:    assert property (@(posedge clk) s_eventually always p);
  // Liveness fairness assumption -> $fair
  m_fair:  assume property (@(posedge clk) always s_eventually ack);
endmodule
