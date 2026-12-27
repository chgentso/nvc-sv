library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package rec_var_pkg is
  type pair_t is record
    a : std_ulogic_vector(7 downto 0);
    b : std_ulogic_vector(7 downto 0);
  end record;
  constant zero_pair_c : pair_t := (a => (others => '0'), b => (others => '0'));
  type idx_list_t is array (0 to 2) of natural;
  constant widths_c : idx_list_t := (0 => 4, 1 => 7, 2 => 3);
  function max_w_f(xs : idx_list_t) return natural;
end package;

package body rec_var_pkg is
  function max_w_f(xs : idx_list_t) return natural is
    variable r : natural := 0;
  begin
    for i in xs'range loop
      if xs(i) > r then
        r := xs(i);
      end if;
    end loop;
    return r;
  end function;
end package body;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.rec_var_pkg.all;

entity rec_var_dut is
  port (
    clk   : in  std_ulogic;
    rst   : in  std_ulogic;
    sel   : in  std_ulogic_vector(3 downto 0);
    din   : in  std_ulogic_vector(7 downto 0);
    dout  : out pair_t;
    slice : out std_ulogic_vector(max_w_f(widths_c) downto 0);
    hit   : out std_ulogic
  );
end entity;

architecture rtl of rec_var_dut is
  signal acc  : pair_t;
  signal bits : std_ulogic_vector(7 downto 0);
begin
  -- Record local variable (write-before-read) + std_match '-' wildcard
  comb_p : process(din, sel, acc)
    variable tmp_v : pair_t;
  begin
    tmp_v := zero_pair_c;
    tmp_v.a := std_ulogic_vector(unsigned(acc.a) + unsigned(din));
    tmp_v.b := acc.b xor din;
    dout <= tmp_v;
    if std_match(sel, "10--") then
      hit <= '1';
    else
      hit <= '0';
    end if;
  end process;

  -- Per-bit conditional slice drivers (tests flat CONCAT + MUX_IF extract push)
  gen_bits : for i in 0 to 7 generate
    bits(i) <= '0' when rst = '1'
               else din(i) when sel(0) = '1'
               else bits(i);
  end generate;

  reg_p : process(clk)
  begin
    if rising_edge(clk) then
      if rst = '1' then
        acc   <= zero_pair_c;
        slice <= (others => '0');
      else
        acc.a <= std_ulogic_vector(unsigned(acc.a) + unsigned(din));
        acc.b <= acc.b xor bits;
        slice <= bits;
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.rec_var_pkg.all;

entity vhdl_svcore_rec_var1 is
end entity;

architecture tb of vhdl_svcore_rec_var1 is
  signal clk   : std_ulogic := '0';
  signal rst   : std_ulogic := '1';
  signal sel   : std_ulogic_vector(3 downto 0) := "0000";
  signal din   : std_ulogic_vector(7 downto 0) := x"00";
  signal dout  : pair_t;
  signal slice : std_ulogic_vector(7 downto 0);
  signal hit   : std_ulogic;
begin
  dut : entity work.rec_var_dut
    port map (
      clk   => clk,
      rst   => rst,
      sel   => sel,
      din   => din,
      dout  => dout,
      slice => slice,
      hit   => hit
    );

  stim : process
  begin
    clk <= '0'; wait for 5 ns; clk <= '1'; wait for 5 ns;
    rst <= '0';
    sel <= "1011";
    din <= x"05";
    wait for 1 ns;
    assert hit = '1' report "std_match wildcard failed" severity failure;
    clk <= '0'; wait for 5 ns; clk <= '1'; wait for 5 ns;
    assert dout.a = x"0A" report "record var acc.a mismatch" severity failure;
    assert slice = x"05" report "slice mismatch" severity failure;
    sel <= "0110";
    din <= x"03";
    wait for 1 ns;
    assert hit = '0' report "std_match negative failed" severity failure;
    clk <= '0'; wait for 5 ns; clk <= '1'; wait for 5 ns;
    assert dout.a = x"0B" report "record var acc.a step 2 mismatch" severity failure;
    report "PASS vhdl_svcore_rec_var1";
    wait;
  end process;
end architecture;
