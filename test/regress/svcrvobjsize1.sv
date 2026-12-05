// The size of a rand array of objects in a constraint is chosen by the solver: randomize keeps the
// objects up to the new size and adds null handles (IEEE 1800-2017 18.4).
class It; rand int v; endclass

class A;
  rand It it[];
  rand int other;
  constraint c { it.size() == 3; other == 5; }
  function new(); it = new[3]; foreach (it[i]) it[i] = new; endfunction
endclass

class B;
  rand It it[];
  rand int other;
  constraint c { it.size() == 100; }
  function new(); it = new[3]; foreach (it[i]) it[i] = new; endfunction
endclass

module svcrvobjsize1;
  initial begin
    automatic A a = new;
    automatic B b = new;
    if (a.randomize() != 1 || a.other != 5 || a.it.size() != 3) $error("A");
    if (b.randomize() != 1 || b.it.size() != 100 || b.it[2] == null || b.it[3] != null)
      $error("B");
    $display("PASSED");
  end
endmodule
