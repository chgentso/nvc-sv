// A relational constraint and a dist with the same bound 2**W-1 on an unsigned
// variable agree (IEEE 1800-2017 11.8.2: both are evaluated in the size and
// signedness of the variable), so randomize() never fails and each of the
// three buckets of the dist is chosen.  The shape is that of a timer
// threshold with a 64 bit and a 32 bit counter; a 128 bit and a signed
// variable are checked too.
class svranddistctx1_c;
  localparam int unsigned WKUP_WIDTH = 64;
  localparam int unsigned WDOG_WIDTH = 32;
  rand bit [WKUP_WIDTH-1:0] wkup_thold;
  rand bit [WDOG_WIDTH-1:0] wdog_thold;
  rand bit [127:0] wide;
  rand longint sl;
  constraint thold_c {
    wkup_thold <= (2**WKUP_WIDTH-1);
    wdog_thold <= (2**WDOG_WIDTH-1);
    wkup_thold dist {0                     :/ 20,
                     [1:(2**WKUP_WIDTH-2)] :/ 60,
                     (2**WKUP_WIDTH-1)     :/ 20};
    wdog_thold dist {0                     :/ 20,
                     [1:(2**WDOG_WIDTH-2)] :/ 60,
                     (2**WDOG_WIDTH-1)     :/ 20};
  }
  constraint other_c {
    wide dist {0 :/ 1, -1 :/ 1};
    sl dist {-1 :/ 1, [-3:-2] :/ 1};
  }
endclass

module svranddistctx1;
  initial begin
    automatic svranddistctx1_c o = new;
    automatic int errs = 0;
    automatic int wk[3] = '{0, 0, 0};
    automatic int wd[3] = '{0, 0, 0};
    repeat (200) begin
      if (!o.randomize()) begin errs++; $error("randomize failed"); end
      else begin
        if (o.wkup_thold == 0) wk[0]++;
        else if (o.wkup_thold == 64'hffffffffffffffff) wk[2]++;
        else wk[1]++;
        if (o.wdog_thold == 0) wd[0]++;
        else if (o.wdog_thold == 32'hffffffff) wd[2]++;
        else wd[1]++;
        if (o.wide !== 0 && o.wide !== {128{1'b1}}) begin errs++; $error("wide=%h", o.wide); end
        if (o.sl < -3 || o.sl > -1) begin errs++; $error("sl=%0d", o.sl); end
      end
    end
    foreach (wk[i]) if (wk[i] == 0) begin errs++; $error("wkup bucket %0d never chosen", i); end
    foreach (wd[i]) if (wd[i] == 0) begin errs++; $error("wdog bucket %0d never chosen", i); end
    if (errs == 0) $display("PASSED");
  end
endmodule
