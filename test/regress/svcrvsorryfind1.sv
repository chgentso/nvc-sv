// The size of the result of an array locator method with a with clause is
// the number of elements it finds (IEEE 1800-2017 7.12.1).
class C;
  rand int a[4];
  rand int n;
  constraint c { a.find(x) with (x > 3).size() == n; n == 2; foreach (a[i]) a[i] inside {[0:9]}; }
endclass
module svcrvsorryfind1;
  C c = new;
  int found;
  initial begin
    if (!c.randomize()) $display("FAILED");
    foreach (c.a[i]) found += c.a[i] > 3;
    if (found == 2) $display("PASSED");
    else $display("FAILED");
  end
endmodule
