// IEEE 1800-2017 18.5: associative array indices and foreach loop variables
// in constraints must have integral (or string) types; class handles, unpacked
// structs, and unpacked arrays are illegal as associative keys in constraints.
module crvassoc1;
  class KeyC;
    int id;
  endclass

  typedef struct { int a; int b; } unp_s;
  typedef struct packed { bit [3:0] hi; bit [3:0] lo; } pak_s;
  typedef logic [2:0] unp_arr_t[3];

  class OkKeys;
    rand int s_arr[string];
    rand int i_arr[int];
    rand int p_arr[pak_s];
    pak_s pk;
    constraint c_ok {
      s_arr["k"] > 0;
      foreach (s_arr[k]) s_arr[k] < 100;
      foreach (i_arr[i]) i_arr[i] > i;
      p_arr[pk] != 0;
    }
  endclass

  class BadClassKey;
    rand bit [31:0] data[KeyC];
    KeyC cl;
    constraint c1 { data[cl] > 0; }             // Error
  endclass

  class BadStructKey;
    rand bit [31:0] data[unp_s];
    constraint c2 {
      foreach (data[i]) data[i] < 100;          // Error (loop var + index)
    }
  endclass

  class BadArrayKey;
    rand bit [31:0] data[unp_arr_t];
    constraint c3 {
      foreach (data[j]) data[j] > 0;            // Error (loop var + index)
    }
  endclass
endmodule
