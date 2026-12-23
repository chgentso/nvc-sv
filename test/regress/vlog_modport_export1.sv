// Test modport export tasks and functions (IEEE 1800-2017 25.7.2) defined with
// interface_port.subr syntax and invoked through consumer modports.
interface link_if;
  logic [7:0] tx;
  logic [7:0] sum;

  modport prov(
    output tx,
    output sum,
    export task push(input logic [7:0] a, input logic [7:0] b),
    export function logic [7:0] doubled(input logic [7:0] v)
  );

  modport cons(
    input tx,
    input sum,
    import task push(input logic [7:0] a, input logic [7:0] b),
    import function logic [7:0] doubled(input logic [7:0] v)
  );
endinterface

module provider_m (link_if.prov p);
  logic [7:0] bias = 8'h03;

  task p.push(input logic [7:0] a, input logic [7:0] b);
    p.tx  = a;
    p.sum = a + b + bias;
  endtask

  function logic [7:0] p.doubled(input logic [7:0] v);
    return (v << 1) + bias;
  endfunction
endmodule

module consumer_m (link_if.cons c, output int ok);
  logic [7:0] d;
  initial begin
    ok = 0;
    c.push(8'h10, 8'h20);
    d = c.doubled(8'h05);
    if (c.tx === 8'h10 && c.sum === 8'h33 && d === 8'h0D)
      ok = 1;
  end
endmodule

module vlog_modport_export1;
  link_if    lif ();
  provider_m u_prov (.p(lif.prov));
  int        ok_c;
  consumer_m u_cons (.c(lif.cons), .ok(ok_c));

  initial begin
    #1;
    if (ok_c !== 1) begin
      $display("FAILED consumer: ok_c=%0d", ok_c);
      $stop;
    end
    lif.cons.push(8'h40, 8'h05);
    if (lif.tx !== 8'h40 || lif.sum !== 8'h48 || lif.cons.doubled(8'h04) !== 8'h0B) begin
      $display("FAILED direct: tx=%h sum=%h dbl=%h", lif.tx, lif.sum, lif.cons.doubled(8'h04));
      $stop;
    end
    $display("PASSED");
  end
endmodule
