// Bare (implicit this) calls to srandom, get_randstate and set_randstate
// inside class constructors and methods (IEEE 1800-2017 18.13.3-18.13.5).
class cfg;
  randc enum {Full, Half, Random} mode_e;
  rand bit [31:0] nframes;
  rand bit [3:0] mbox;
  int seed;

  constraint c_nframes { nframes > 100; nframes < 250; }

  function new(int s);
    this.seed = s;
    srandom(s);
  endfunction

  function void reseed(int s);
    srandom(s);
  endfunction

  function string save_state();
    return get_randstate();
  endfunction

  function void restore_state(string st);
    set_randstate(st);
  endfunction
endclass

class sub_cfg extends cfg;
  rand bit [15:0] extra;
  function new(int s);
    super.new(s);
  endfunction
  function void reseed_sub(int s);
    srandom(s);
  endfunction
endclass

module svsrandom2;
  int errs = 0;
  task automatic check(bit ok, string what);
    if (!ok) begin $error("%s", what); errs++; end
  endtask

  initial begin
    automatic cfg a = new(42);
    automatic cfg b = new(42);
    automatic cfg c = new(99);
    automatic sub_cfg d1 = new(17);
    automatic sub_cfg d2 = new(17);
    automatic string st;
    automatic bit [31:0] saved_nf;
    automatic bit [3:0] saved_mb;

    void'(a.randomize());
    void'(b.randomize());
    void'(c.randomize());
    check(a.nframes == b.nframes && a.mbox == b.mbox && a.mode_e == b.mode_e,
          "bare srandom in constructor reproduces");
    check(a.nframes > 100 && a.nframes < 250, "constraint holds");
    check(a.nframes != c.nframes || a.mbox != c.mbox, "different seed differs");

    st = a.save_state();
    void'(a.randomize());
    saved_nf = a.nframes;
    saved_mb = a.mbox;
    a.restore_state(st);
    void'(a.randomize());
    check(a.nframes == saved_nf && a.mbox == saved_mb,
          "bare get_randstate/set_randstate reproduces");

    a.reseed(42);
    b.reseed(42);
    void'(a.randomize());
    void'(b.randomize());
    check(a.nframes == b.nframes && a.mbox == b.mbox,
          "bare srandom in method reproduces");

    void'(d1.randomize());
    void'(d2.randomize());
    check(d1.nframes == d2.nframes && d1.extra == d2.extra,
          "derived constructor srandom reproduces");
    d1.reseed_sub(5);
    d2.reseed_sub(5);
    void'(d1.randomize());
    void'(d2.randomize());
    check(d1.nframes == d2.nframes && d1.extra == d2.extra,
          "derived bare srandom reproduces");

    if (errs == 0) $display("PASSED");
  end
endmodule
