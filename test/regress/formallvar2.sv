module fv_prefix(input bit clk, input bit a, input bit b, input bit done,
                 input bit [3:0] din, input bit [3:0] dout);
  property p;
    bit [3:0] x;
    @(posedge clk) (a ##[1:$] (b, x = din)) |-> ##[1:3] (done && dout == x);
  endproperty
  a0: assert property (p);
endmodule

module fv_suffix(input bit clk, input bit en, input bit [3:0] din,
                 input bit [3:0] dout, input bit done);
  property p;
    bit [3:0] v;
    @(posedge clk) (en, v = din) ##2 (dout == v) ##[1:$] done;
  endproperty
  a0: assert property (p);
endmodule

module fv_fifo(input bit clk, input bit start, input bit [3:0] din,
               input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##[1:$] (rsp && dout == v);
  endproperty
  a0: assert property (p);
endmodule

module fv_goto(input bit clk, input bit start, input bit [3:0] din,
               input bit done, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##1 (done && dout == v)[->1];
  endproperty
  a0: assert property (p);
endmodule

module fv_id(input bit clk, input bit req, input bit [1:0] id,
             input bit [3:0] din, input bit rsp, input bit [1:0] rid,
             input bit [3:0] dout);
  property p;
    bit [1:0] i;
    bit [3:0] v;
    @(posedge clk) first_match((req, i = id, v = din) ##[1:$] (rsp && rid == i)) |-> (dout == v);
  endproperty
  a0: assert property (p);
endmodule

module fv_repeat(input bit clk, input bit en, input bit [3:0] din,
                 input bit [3:0] dout, input bit done);
  property p;
    bit [3:0] v;
    @(posedge clk) (en, v = din) ##2 (dout == v) ##1 (!done)[*0:$] ##1 done;
  endproperty
  a0: assert property (p);
endmodule

module fv_sparse(input bit clk, input bit start, input bit [3:0] din,
                 input bit done, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##[1:32] (done && dout == v);
  endproperty
  a0: assert property (p);
endmodule

module fv_cover(input bit clk, input bit start, input bit [3:0] din,
                input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) ##[1:$] (rsp && dout == v);
  endproperty
  c0: cover property (p);
endmodule

module fv_assume(input bit clk, input bit start, input bit [3:0] din,
                 input bit done, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##[1:32] (done && dout == v);
  endproperty
  m0: assume property (p);
endmodule

module fv_v3_fixed(input bit clk, input bit start, input bit [3:0] din,
                   input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##12 (dout == v);
  endproperty
  a0: assert property (p);
endmodule

module fv_lhs_goto(input bit clk, input bit req, input bit [3:0] din,
                   input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (req, v = din) ##1 rsp[->1] |-> (dout == v);
  endproperty
  a0: assert property (p);
endmodule

module fv_sampled_split(input bit clk, input bit a, input bit b,
                        input bit [3:0] din, input bit [3:0] dout,
                        input bit done);
  property p1;
    bit [3:0] x;
    @(posedge clk) ($rose(a) ##[1:$] (b, x = din)) |-> ##1 (dout == x);
  endproperty
  property p2;
    bit [3:0] v;
    @(posedge clk) (b, v = din) ##1 (dout == v) ##[1:$] $rose(done);
  endproperty
  a0: assert property (p1);
  a1: assert property (p2);
endmodule
