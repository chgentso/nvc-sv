module vlog_stream_cast_nba1;
  typedef enum { CMD_RD, CMD_WR } cmd_e;
  typedef struct {
    byte hi;
    byte lo;
  } pair_t;

  initial begin
    // Dynamic bit-stream cast to integral/enum type
    automatic bit arr[] = new[8];
    automatic int unsigned len = 2;
    automatic cmd_e cmd;
    automatic logic [31:0] v = 32'h11223344;
    automatic logic [31:0] w;
    pair_t h;
    byte duo[2];

    arr = '{0, 0, 0, 0, 0, 0, 1, 0};
    arr = new[$bits(len)](arr);
    cmd = cmd_e'({<<bit{arr}});
    if (cmd !== 32'h40) $fatal(1, "FAIL enum cast %h", cmd);

    // Non-blocking assignment into streaming concat with unpacked struct + array
    {<<8{h, duo}} <= v;
    #1;
    if ({h.hi, h.lo} !== 16'h4433 || {duo[0], duo[1]} !== 16'h2211)
      $fatal(1, "FAIL nba h=%h%h duo=%h%h", h.hi, h.lo, duo[0], duo[1]);

    // $bits(T'(expr)) as a constant slice size in a streaming assignment
    {<<$bits(pair_t'(v[15:0])) {w}} = 32'h11223344;
    if (w !== 32'h33441122) $fatal(1, "FAIL bits cast slice %h", w);

    // Size cast of a stream pads with zeros on the right
    if (33'({<<16{v[30:0]}}) !== {v[15:0], v[30:16], 2'b0})
      $fatal(1, "FAIL size cast stream %h", 33'({<<16{v[30:0]}}));

    $display("PASSED");
    $finish;
  end
endmodule
