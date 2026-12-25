module formallvar1(
  input  bit       clk,
  input  bit       rst,
  input  bit       en,
  input  bit       valid,
  input  bit [3:0] din,
  output bit [3:0] dout
);
  bit [3:0] s1, s2;
  always_ff @(posedge clk) begin
    s1 <= din;
    s2 <= s1 + 4'd1;
  end
  assign dout = s2;

  property p_pipe;
    bit [3:0] v;
    @(posedge clk) (en, v = din) ##1 (1'b1, v = v + 4'd1) |=> (dout == v);
  endproperty

  property p_cov;
    bit [3:0] v;
    @(posedge clk) disable iff (rst) (en, v = din) ##[1:3] valid |-> (dout == v);
  endproperty

  property p_env;
    bit [3:0] v;
    @(posedge clk) (en, v = din) |-> ##2 (din == v);
  endproperty

  a_pipe: assert property (p_pipe);
  c_cov:  cover property (p_cov);
  m_env:  assume property (p_env);
endmodule
