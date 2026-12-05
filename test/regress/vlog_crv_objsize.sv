// IEEE 1800-2017 18.4: randomize resizes a rand dynamic array of class
// handles whose size is constrained.  This is not supported, which is
// reported, and the array keeps its size.
module vlog_crv_objsize;
  class item;
    rand bit [3:0] v;
  endclass

  class holder;
    rand item items[];
    constraint c { items.size() == 2; foreach (items[i]) items[i].v < 5; }
    function new();
      items = new[2];
      foreach (items[i]) items[i] = new;
    endfunction
  endclass

  initial begin
    holder h = new;
    if (h.randomize() && h.items.size() == 2 && h.items[0].v < 5
        && h.items[1].v < 5)
      $display("PASSED");
    else
      $display("FAILED");
  end
endmodule
