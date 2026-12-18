module vlog_stream_struct;
  typedef struct {
    shortint addr;
    logic [3:0] code;
    byte cmd[2];
  } ctrl_t;

  typedef struct {
    byte hi;
    byte lo;
  } halves_t;

  typedef struct {
    halves_t first;
    halves_t second;
  } pair_t;

  typedef bit bits36_t[36:1];
  typedef logic [35:0] vec36_t;
  typedef logic [31:0] vec32_t;
  typedef byte bytes2_t[2];

  int calls = 0;

  function automatic shortint counted(shortint v);
    calls = calls + 1;
    return v;
  endfunction

  task automatic fail(input string msg);
    $display("FAIL: %s", msg);
    $fatal(1, msg);
  endtask

  initial begin
    // 1. Unpacked struct <-> integral vector & nested fixed-size array member
    automatic ctrl_t p = '{16'h1234, 4'h5, '{8'h67, 8'h89}};
    automatic vec36_t v36 = vec36_t'(p);
    automatic ctrl_t q = ctrl_t'(v36);
    automatic bits36_t b = bits36_t'(p);
    automatic ctrl_t r = ctrl_t'(b);
    automatic vec32_t v32;
    automatic halves_t h, h2;
    automatic pair_t pair;
    automatic byte asc[4];
    automatic string qs[$];
    automatic string as[];
    automatic string s;
    automatic bytes2_t duo;
    automatic byte dyn[];

    if (v36 !== 36'h123456789) fail("vec36_t'(p)");
    if (q.addr !== 16'h1234 || q.code !== 4'h5
        || q.cmd[0] !== 8'h67 || q.cmd[1] !== 8'h89)
      fail("ctrl_t'(v36)");
    if (r.addr !== 16'h1234 || r.code !== 4'h5
        || r.cmd[0] !== 8'h67 || r.cmd[1] !== 8'h89)
      fail("ctrl_t'(bits36_t'(p))");

    // 2. Unpacked struct cast inside fork ... join_none / join_any
    fork
      h = halves_t'(counted(16'h1234));
    join_none
    fork
      duo = bytes2_t'(counted(16'h5678));
    join_any
    #1;
    if (h.hi !== 8'h12 || h.lo !== 8'h34) fail("fork halves_t'");
    if (duo[0] !== 8'h56 || duo[1] !== 8'h78) fail("fork bytes2_t'");
    if (calls != 2) fail("fork call count");

    // 3. Streaming pack/unpack with unpacked structs & nested streaming
    h2 = {>>{16'haabb}};
    if (h2.hi !== 8'haa || h2.lo !== 8'hbb) fail("h2 = {>>{16'haabb}}");
    pair = pair_t'({<<8{h, h2}});
    if ({pair.first.hi, pair.first.lo} !== 16'hbbaa
        || {pair.second.hi, pair.second.lo} !== 16'h3412)
      fail("pair_t'({<<8{h, h2}})");
    dyn = {>>{h}};
    if (dyn.size() != 2 || dyn[0] !== 8'h12 || dyn[1] !== 8'h34)
      fail("dyn = {>>{h}}");

    v32 = 32'hdeadbeef;
    {>>{{<<8{asc}}}} = v32;
    if ({asc[3], asc[2], asc[1], asc[0]} !== v32)
      fail("nested stream unpack");

    // 4. Streaming string queue and dynamic array
    s = {>>{qs}};
    if (s != "") fail("empty string queue");
    s = {>>{as}};
    if (s != "") fail("empty string dynarray");
    qs = '{"ab", "c", ""};
    s = {>>{qs}};
    if (s != "abc") fail("string queue");
    as = new[3];
    as[0] = "abcd";
    as[2] = "ef";
    s = {>>{as}};
    if (s != "abcdef") fail("string dynarray");

    $display("PASSED");
    $finish;
  end
endmodule
