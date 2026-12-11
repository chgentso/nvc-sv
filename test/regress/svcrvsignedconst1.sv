// A constant in a constraint follows the rules of an expression (IEEE 1800-2017
// 18.3, 11.6.1, 11.8.2): the operand of a unary minus or of an arithmetic
// operator takes the size and signedness of the context before it is
// evaluated, so -1 compared with a 64 bit unsigned variable is all ones, while
// a signed 32 bit parameter on its own is zero-extended.
localparam int NEG1 = -1;
localparam int ALLONES = 32'hffffffff;
localparam int ONE = 1;

class svcrvsignedconst1_c;
  rand bit [63:0] eq, gt, ins, rng, par, sum, inv, sel, imp;
  rand bit [127:0] wide;
  rand longint sl;
  rand int unsigned u32;
  rand bit c;
  bit k = 1;
  constraint e1 { eq == -1; }
  constraint e2 { gt > -2; }
  constraint e3 { ins inside {-1}; }
  constraint e4 { rng inside {[-3:-2]}; }
  constraint e5 { par == NEG1; }
  constraint e6 { sum == ALLONES + ONE; }
  constraint e7 { inv == ~32'd0; }
  constraint e8 { sel == (k ? -1 : 0); }
  constraint e9 { c == 1; c -> imp == -1; }
  constraint e10 { wide == -1; }
  constraint e11 { sl == -1; }
  constraint e12 { u32 == -1; }
endclass

module svcrvsignedconst1;
  initial begin
    automatic svcrvsignedconst1_c o = new;
    automatic int errs = 0;
    repeat (5) begin
      if (!o.randomize()) begin errs++; $error("randomize failed"); end
      // The same expressions in procedural code
      if (!(o.eq == -1) || o.eq !== 64'hffffffffffffffff) begin errs++; $error("eq=%h", o.eq); end
      if (!(o.gt > -2) || o.gt !== 64'hffffffffffffffff) begin errs++; $error("gt=%h", o.gt); end
      if (!(o.ins inside {-1}) || o.ins !== 64'hffffffffffffffff) begin errs++; $error("ins=%h", o.ins); end
      if (!(o.rng inside {[-3:-2]}) || o.rng < 64'hfffffffffffffffd || o.rng > 64'hfffffffffffffffe)
        begin errs++; $error("rng=%h", o.rng); end
      if (!(o.par == NEG1) || o.par !== 64'h00000000ffffffff) begin errs++; $error("par=%h", o.par); end
      if (!(o.sum == ALLONES + ONE) || o.sum !== 64'h0000000100000000) begin errs++; $error("sum=%h", o.sum); end
      if (!(o.inv == ~32'd0) || o.inv !== 64'hffffffffffffffff) begin errs++; $error("inv=%h", o.inv); end
      if (o.sel !== 64'hffffffffffffffff) begin errs++; $error("sel=%h", o.sel); end
      if (o.imp !== 64'hffffffffffffffff) begin errs++; $error("imp=%h", o.imp); end
      if (!(o.wide == -1) || o.wide !== {128{1'b1}}) begin errs++; $error("wide=%h", o.wide); end
      if (o.sl !== -1) begin errs++; $error("sl=%h", o.sl); end
      if (o.u32 !== 32'hffffffff) begin errs++; $error("u32=%h", o.u32); end
    end
    if (errs == 0) $display("PASSED");
  end
endmodule
