// An array member of an element of an array of structures with the index of
// a foreach (IEEE 1800-2017 18.4, 18.5.8.1)
class c;
  typedef struct { rand int arr[3]; rand int a; } st_t;
  rand st_t s_arr[2];
  constraint k {
    foreach (s_arr[i]) foreach (s_arr[i].arr[j]) s_arr[i].arr[j] inside {[0:9]};
  }
endclass

module svcrvstructsorry1;
  c o;
  int bad;
  initial begin
    o = new;
    if (!o.randomize()) bad++;
    foreach (o.s_arr[i]) foreach (o.s_arr[i].arr[j])
      if (!(o.s_arr[i].arr[j] inside {[0:9]})) bad++;
    if (bad == 0) $display("PASSED");
    else $display("FAILED");
  end
endmodule
