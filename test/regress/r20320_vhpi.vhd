library ieee;
use ieee.std_logic_1164.all;

entity r20320_vhpi is
end entity;

architecture test of r20320_vhpi is
  type bigint is range -(2**60) to 2**60;
  type bigarr is array (0 to 7) of bigint;
  type u32_t is range 0 to 4294967295;
  type u32_arr is array (0 to 3) of u32_t;

  signal big    : bigint  := 2**40 + 7;
  signal negbig : bigint  := -(2**40 + 9);
  signal i32    : integer := 42;
  signal nat    : natural := 7;
  signal u32s   : u32_t   := 3000000000;
  signal u32a   : u32_arr := (3000000000, 3000000001, 3000000002, 3000000003);
  signal sstr   : string(1 to 4) := "zzzz";
  signal arr    : bigarr  := (others => 0);
  signal arr2   : bigarr  := (others => 0);

  procedure set_int(x : out integer) is begin end procedure;
  attribute foreign of set_int : procedure is "VHPI lib r20320_set_int";

  procedure set_neg_int(x : out integer) is begin end procedure;
  attribute foreign of set_neg_int : procedure is "VHPI lib r20320_set_neg_int";

  procedure set_bit(x : out std_ulogic) is begin end procedure;
  attribute foreign of set_bit : procedure is "VHPI lib r20320_set_bit";

  procedure set_bad_len(x : inout std_ulogic) is begin end procedure;
  attribute foreign of set_bad_len : procedure is "VHPI lib r20320_set_bad_len";

  procedure set_bad_arr(x : inout bigarr) is begin end procedure;
  attribute foreign of set_bad_arr : procedure is "VHPI lib r20320_set_bad_arr";

  function get_bit return bit is begin end function;
  attribute foreign of get_bit : function is "VHPI lib r20320_get_bit";
begin
  process
    variable v  : integer := 0;
    variable vn : integer := 0;
    variable b  : std_ulogic := 'U';
    variable b2 : std_ulogic := '0';
    variable c  : bit := '0';
    variable va : bigarr := (others => 7);
  begin
    set_int(v);
    assert v = 123 report "expected v=123, got " & integer'image(v) severity failure;

    set_neg_int(vn);
    assert vn = -456 report "expected vn=-456, got " & integer'image(vn) severity failure;

    set_bit(b);
    assert b = '1' report "expected b='1', got " & std_ulogic'image(b) severity failure;

    set_bad_len(b2);
    assert b2 = '0' report "expected b2 unchanged" severity failure;

    set_bad_arr(va);
    assert va(0) = 7 and va(7) = 7
      report "expected va unchanged" severity failure;

    c := get_bit;
    assert c = '1' report "expected c='1', got " & bit'image(c) severity failure;

    wait for 5 ns;
    wait;
  end process;
end architecture;
