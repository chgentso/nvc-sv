-- Comprehensive M2 AST coverage test for VHDL -> core-ir lowering

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package ast1_pkg is
  type state_t is (S_IDLE, S_RUN, S_DONE, S_ERR);

  type clk_rec_t is record
    clk : std_logic;
    en  : std_logic;
  end record;

  type pair_t is record
    lo : unsigned(7 downto 0);
    hi : unsigned(7 downto 0);
  end record;

  function make_pair(a : unsigned(7 downto 0); b : unsigned(7 downto 0)) return pair_t;
  function early_ret(a : unsigned(7 downto 0); b : unsigned(7 downto 0)) return unsigned;
  procedure bump_pair(x : in unsigned(7 downto 0); y : inout unsigned(7 downto 0); z : out unsigned(7 downto 0));
end package;

package body ast1_pkg is
  function make_pair(a : unsigned(7 downto 0); b : unsigned(7 downto 0)) return pair_t is
    variable r : pair_t;
  begin
    if a > b then
      r := (lo => b, hi => a);
      return r;
    end if;
    r := (lo => a, hi => b);
    return r;
  end function;

  function early_ret(a : unsigned(7 downto 0); b : unsigned(7 downto 0)) return unsigned is
  begin
    if a > b then
      return a - b;
    end if;
    return b - a;
  end function;

  procedure bump_pair(x : in unsigned(7 downto 0); y : inout unsigned(7 downto 0); z : out unsigned(7 downto 0)) is
  begin
    y := y + x;
    z := y xor x"0F";
  end procedure;
end package body;

-- Signed SLV helper (IEEE.STD_LOGIC_SIGNED)
library ieee;
use ieee.std_logic_1164.all;
use ieee.std_logic_signed.all;

entity ast1_sgn is
  port (
    a   : in  std_logic_vector(7 downto 0);
    b   : in  std_logic_vector(7 downto 0);
    cin : in  std_logic;
    sum : out std_logic_vector(7 downto 0);
    lt  : out std_logic
  );
end entity;

architecture rtl of ast1_sgn is
begin
  sum <= a + b + cin;
  lt  <= '1' when (a < b) else '0';
end architecture;

-- Unsigned SLV helper (IEEE.STD_LOGIC_UNSIGNED + STD_LOGIC_ARITH SHL/SHR)
library ieee;
use ieee.std_logic_1164.all;
use ieee.std_logic_arith.all;
use ieee.std_logic_unsigned.all;

entity ast1_usgn is
  port (
    a     : in  std_logic_vector(7 downto 0);
    b     : in  std_logic_vector(7 downto 0);
    sum   : out std_logic_vector(7 downto 0);
    lt    : out std_logic;
    shl_o : out std_logic_vector(7 downto 0);
    shr_o : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of ast1_usgn is
begin
  sum   <= a + b;
  lt    <= '1' when (a < b) else '0';
  shl_o <= shl(a, "10");
  shr_o <= shr(a, "01");
end architecture;

-- Separate packed-record memory DUT (unpromotable, runs in Mode B)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ast1_rmem is
  port (
    clk   : in  std_logic;
    we    : in  std_logic;
    addr  : in  unsigned(6 downto 0);
    din   : in  unsigned(7 downto 0);
    rec_q : out unsigned(7 downto 0)
  );
end entity;

architecture rtl of ast1_rmem is
  type rec_entry_t is record
    tag  : unsigned(3 downto 0);
    data : unsigned(7 downto 0);
  end record;
  type rec_mem_t is array (0 to 127) of rec_entry_t;
  signal rmem : rec_mem_t := (others => (tag => x"0", data => x"00"));
begin
  process(clk)
  begin
    if rising_edge(clk) then
      if we = '1' then
        rmem(to_integer(addr)).data <= din + x"01";
        rmem(to_integer(addr)).tag  <= din(3 downto 0);
      end if;
    end if;
  end process;
  rec_q <= rmem(to_integer(addr)).data;
end architecture;

-- Main promotable DUT (runs in VHDL_MODE_CORE!)
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.ast1_pkg.all;

entity ast1_dut is
  port (
    clk_r     : in  clk_rec_t;
    clk_vec   : in  std_logic_vector(1 downto 0);
    rst_b     : in  boolean;
    we        : in  std_logic;
    addr      : in  unsigned(6 downto 0);
    r_idx     : in  integer range 0 to 7;
    c_idx     : in  integer range 0 to 15;
    din       : in  unsigned(7 downto 0);
    a_in      : in  unsigned(7 downto 0);
    b_in      : in  unsigned(7 downto 0);
    st_idx    : in  integer range 0 to 3;
    trig_msg  : in  std_logic;
    rom_q     : out unsigned(7 downto 0);
    m2d_q     : out unsigned(7 downto 0);
    pair_hi   : out unsigned(7 downto 0);
    pair_lo   : out unsigned(7 downto 0);
    eret_q    : out unsigned(7 downto 0);
    pcall_q   : out unsigned(7 downto 0);
    var_arr_q : out unsigned(7 downto 0);
    loop_q    : out unsigned(7 downto 0);
    while_q   : out unsigned(7 downto 0);
    min_q     : out unsigned(7 downto 0);
    max_q     : out unsigned(7 downto 0);
    mix_min_q : out unsigned(7 downto 0);
    mix_lt_q  : out std_logic;
    mix_eq_q  : out std_logic;
    meq_q     : out std_logic;
    st_pos_q  : out integer range 0 to 3;
    wclk_q    : out unsigned(7 downto 0);
    bclk_q    : out unsigned(7 downto 0);
    sgn_sum   : out std_logic_vector(7 downto 0);
    sgn_lt    : out std_logic;
    usgn_sum  : out std_logic_vector(7 downto 0);
    usgn_lt   : out std_logic;
    shl_q     : out std_logic_vector(7 downto 0);
    shr_q     : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of ast1_dut is
  type mem128_t is array (0 to 127) of unsigned(7 downto 0);
  signal rom : mem128_t := (
    0 => x"A5",
    1 => x"3C",
    2 => x"5A",
    3 => x"C3",
    others => x"11"
  );

  type mat2d_t is array (0 to 7, 15 downto 0) of unsigned(7 downto 0);
  signal mat2d : mat2d_t := (others => (others => x"00"));

  type small_arr_t is array (0 to 3) of unsigned(7 downto 0);

  signal wclk_r : unsigned(7 downto 0) := x"00";
  signal bclk_r : unsigned(7 downto 0) := x"00";
  signal pair_r : pair_t := (lo => x"00", hi => x"00");
  signal st_reg : state_t := S_IDLE;
begin
  u_sgn : entity work.ast1_sgn
    port map (
      a   => std_logic_vector(a_in),
      b   => std_logic_vector(b_in),
      cin => '1',
      sum => sgn_sum,
      lt  => sgn_lt
    );

  u_usgn : entity work.ast1_usgn
    port map (
      a     => std_logic_vector(a_in),
      b     => std_logic_vector(b_in),
      sum   => usgn_sum,
      lt    => usgn_lt,
      shl_o => shl_q,
      shr_o => shr_q
    );

  -- Record-field clock + inverted boolean async reset + 2D memory + early-return record func + assert/report
  p_clk : process(clk_r, rst_b)
  begin
    if not rst_b then
      pair_r <= (lo => x"00", hi => x"00");
      st_reg <= S_IDLE;
    elsif rising_edge(clk_r.clk) then
      if we = '1' then
        mat2d(r_idx, c_idx) <= din;
      end if;
      pair_r <= make_pair(a_in, b_in);
      st_reg <= state_t'val(st_idx);
      assert trig_msg = '0' report "AST1_ASSERT_HIT" severity warning;
      if trig_msg = '1' then
        report "AST1_REPORT_HIT" severity note;
      end if;
    end if;
  end process;

  -- Bit-select clock clk_vec(0) (LSB of 2-bit vector) with demote guard (P0-3)
  p_bclk : process(clk_vec, rst_b)
  begin
    if not rst_b then
      bclk_r <= x"00";
    elsif rising_edge(clk_vec(0)) then
      bclk_r <= bclk_r + x"01";
      assert trig_msg = '0' report "AST1_BCLK_HIT" severity warning;
    end if;
  end process;

  -- wait until rising_edge(clk) clocked process
  p_wait : process
  begin
    wait until rising_edge(clk_r.clk);
    if not rst_b then
      wclk_r <= x"00";
    else
      wclk_r <= wclk_r + x"03";
    end if;
  end process;

  -- Comb: dynamic local var array write, pcall out/inout, next/labeled exit,
  -- statically bounded while, early return, mixed signed/unsigned compare/min, ?=, 'pos
  p_comb : process(all)
    variable va  : small_arr_t;
    variable acc : unsigned(7 downto 0);
    variable zo  : unsigned(7 downto 0);
    variable wi  : integer;
    variable wa  : unsigned(7 downto 0);
  begin
    va := (x"10", x"20", x"30", x"40");
    va(st_idx) := din;
    var_arr_q <= va(st_idx) + va(0);

    acc := a_in;
    bump_pair(b_in, acc, zo);
    pcall_q <= zo;

    eret_q <= early_ret(a_in, b_in);

    acc := x"00";
    outer_l : for i in 0 to 3 loop
      for j in 0 to 3 loop
        next when j = 1;
        exit outer_l when i = 2 and j = 2;
        acc := acc + to_unsigned(i * 4 + j, 8);
      end loop;
    end loop outer_l;
    loop_q <= acc;

    wi := 0;
    wa := x"00";
    while wi < 4 loop
      wa := wa + to_unsigned(wi + 1, 8);
      wi := wi + 1;
    end loop;
    while_q <= wa;

    min_q     <= minimum(a_in, b_in);
    max_q     <= maximum(a_in, b_in);
    mix_min_q <= resize(minimum(a_in, to_unsigned(10, 8)), 8);
    mix_lt_q  <= '1' when (a_in < 0) else '0';
    mix_eq_q  <= a_in ?= to_unsigned(255, 8);
    meq_q     <= a_in ?= b_in;
    st_pos_q  <= state_t'pos(st_reg);
  end process;

  rom_q   <= rom(to_integer(addr));
  m2d_q   <= mat2d(r_idx, c_idx);
  pair_hi <= pair_r.hi;
  pair_lo <= pair_r.lo;
  wclk_q  <= wclk_r;
  bclk_q  <= bclk_r;
end architecture;

-- Testbench
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.ast1_pkg.all;

entity vhdl_svcore_ast1 is
end entity;

architecture tb of vhdl_svcore_ast1 is
  signal clk_r     : clk_rec_t := (clk => '0', en => '1');
  signal clk_vec   : std_logic_vector(1 downto 0) := "00";
  signal rst_b     : boolean := false;
  signal we        : std_logic := '0';
  signal addr      : unsigned(6 downto 0) := (others => '0');
  signal r_idx     : integer range 0 to 7 := 0;
  signal c_idx     : integer range 0 to 15 := 0;
  signal din       : unsigned(7 downto 0) := x"00";
  signal a_in      : unsigned(7 downto 0) := x"00";
  signal b_in      : unsigned(7 downto 0) := x"00";
  signal st_idx    : integer range 0 to 3 := 0;
  signal trig_msg  : std_logic := '0';
  signal rom_q     : unsigned(7 downto 0);
  signal m2d_q     : unsigned(7 downto 0);
  signal rec_q     : unsigned(7 downto 0);
  signal pair_hi   : unsigned(7 downto 0);
  signal pair_lo   : unsigned(7 downto 0);
  signal eret_q    : unsigned(7 downto 0);
  signal pcall_q   : unsigned(7 downto 0);
  signal var_arr_q : unsigned(7 downto 0);
  signal loop_q    : unsigned(7 downto 0);
  signal while_q   : unsigned(7 downto 0);
  signal min_q     : unsigned(7 downto 0);
  signal max_q     : unsigned(7 downto 0);
  signal mix_min_q : unsigned(7 downto 0);
  signal mix_lt_q  : std_logic;
  signal mix_eq_q  : std_logic;
  signal meq_q     : std_logic;
  signal st_pos_q  : integer range 0 to 3;
  signal wclk_q    : unsigned(7 downto 0);
  signal bclk_q    : unsigned(7 downto 0);
  signal sgn_sum   : std_logic_vector(7 downto 0);
  signal sgn_lt    : std_logic;
  signal usgn_sum  : std_logic_vector(7 downto 0);
  signal usgn_lt   : std_logic;
  signal shl_q     : std_logic_vector(7 downto 0);
  signal shr_q     : std_logic_vector(7 downto 0);
begin
  u_dut : entity work.ast1_dut
    port map (
      clk_r => clk_r, clk_vec => clk_vec, rst_b => rst_b, we => we, addr => addr,
      r_idx => r_idx, c_idx => c_idx, din => din, a_in => a_in, b_in => b_in,
      st_idx => st_idx, trig_msg => trig_msg,
      rom_q => rom_q, m2d_q => m2d_q,
      pair_hi => pair_hi, pair_lo => pair_lo, eret_q => eret_q,
      pcall_q => pcall_q, var_arr_q => var_arr_q, loop_q => loop_q,
      while_q => while_q, min_q => min_q, max_q => max_q,
      mix_min_q => mix_min_q, mix_lt_q => mix_lt_q, mix_eq_q => mix_eq_q,
      meq_q => meq_q, st_pos_q => st_pos_q, wclk_q => wclk_q, bclk_q => bclk_q,
      sgn_sum => sgn_sum, sgn_lt => sgn_lt,
      usgn_sum => usgn_sum, usgn_lt => usgn_lt,
      shl_q => shl_q, shr_q => shr_q
    );

  u_rmem : entity work.ast1_rmem
    port map (
      clk => clk_r.clk, we => we, addr => addr, din => din, rec_q => rec_q
    );

  process
    procedure tick is
    begin
      clk_r.clk <= '0';
      clk_vec   <= "00";
      wait for 5 ns;
      clk_r.clk <= '1';
      clk_vec   <= "01";
      wait for 5 ns;
    end procedure;
  begin
    rst_b <= false;
    tick;
    rst_b <= true;

    -- Run 6 clean cycles so U_DUT promotes into VHDL_MODE_CORE
    addr <= to_unsigned(0, 7);
    a_in <= x"FA";
    b_in <= x"05";
    din  <= x"42";
    r_idx <= 3;
    c_idx <= 12;
    st_idx <= 2;
    we <= '1';
    for c in 1 to 6 loop
      tick;
    end loop;

    report "C1 rom=" & to_hstring(rom_q)
         & " m2d=" & to_hstring(m2d_q)
         & " rec=" & to_hstring(rec_q)
         & " ph=" & to_hstring(pair_hi)
         & " pl=" & to_hstring(pair_lo)
         & " er=" & to_hstring(eret_q)
         & " pc=" & to_hstring(pcall_q)
         & " va=" & to_hstring(var_arr_q)
         & " lp=" & to_hstring(loop_q)
         & " wl=" & to_hstring(while_q)
         & " mn=" & to_hstring(min_q)
         & " mx=" & to_hstring(max_q)
         & " mm=" & to_hstring(mix_min_q)
         & " ml=" & std_logic'image(mix_lt_q)
         & " mq=" & std_logic'image(mix_eq_q)
         & " eq=" & std_logic'image(meq_q)
         & " st=" & integer'image(st_pos_q)
         & " wc=" & to_hstring(wclk_q)
         & " bc=" & to_hstring(bclk_q)
         & " ss=" & to_hstring(sgn_sum)
         & " sl=" & std_logic'image(sgn_lt)
         & " us=" & to_hstring(usgn_sum)
         & " ul=" & std_logic'image(usgn_lt)
         & " shl=" & to_hstring(shl_q)
         & " shr=" & to_hstring(shr_q);

    -- Cycle 7: unsigned'(x"FF") ?= 255, unsigned'(x"FE") vs 10
    we <= '0';
    addr <= to_unsigned(1, 7);
    a_in <= x"FF";
    b_in <= x"FF";
    st_idx <= 3;
    tick;
    report "C2 rom=" & to_hstring(rom_q)
         & " mq=" & std_logic'image(mix_eq_q)
         & " ml=" & std_logic'image(mix_lt_q)
         & " eq=" & std_logic'image(meq_q)
         & " st=" & integer'image(st_pos_q)
         & " wc=" & to_hstring(wclk_q)
         & " bc=" & to_hstring(bclk_q);

    -- Cycle 8: trigger assert/report guard inside RTL clocked & bit-select clocked procs
    trig_msg <= '1';
    tick;
    trig_msg <= '0';
    tick;
    report "C3 wc=" & to_hstring(wclk_q) & " bc=" & to_hstring(bclk_q);
    wait;
  end process;
end architecture;
