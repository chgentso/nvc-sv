library ieee;
use ieee.std_logic_1164.all;

entity mixed_port_types1 is
end entity;

architecture sim of mixed_port_types1 is
  signal clk   : std_logic := '0';
  signal a, y  : bit := '0';
  signal v, w  : bit_vector(3 downto 0) := "0000";
  signal bi, bo : boolean := false;
  signal ii, io : integer := 0;
  signal ro    : real;

  component mixed_port_types1_sub is
    port (
      clk   : in std_logic;
      a_bit : in bit;
      v_bit : in bit_vector(3 downto 0);
      b_in  : in boolean;
      i_in  : in integer;
      y_bit : out bit;
      w_bit : out bit_vector(3 downto 0);
      i_out : out integer;
      r_out : out real;
      b_out : out boolean
    );
  end component;
begin
  dut : mixed_port_types1_sub
    port map (clk, a, v, bi, ii, y, w, io, ro, bo);

  process
  begin
    a <= '1';
    v <= "1010";
    bi <= true;
    ii <= 7;
    wait for 10 ns;
    assert y = '0' report "FAIL y" severity failure;
    assert w = "0101" report "FAIL w" severity failure;
    assert io = 12 report "FAIL io=" & integer'image(io) severity failure;
    assert ro = 1.5 report "FAIL ro=" & real'image(ro) severity failure;
    assert bo report "FAIL bo" severity failure;

    a <= '0';
    v <= "0011";
    bi <= false;
    ii <= -10;
    wait for 10 ns;
    assert y = '1' report "FAIL y2" severity failure;
    assert w = "1100" report "FAIL w2" severity failure;
    assert io = -5 report "FAIL io2=" & integer'image(io) severity failure;
    assert not bo report "FAIL bo2" severity failure;

    report "MIXED_PORT_TYPES_PASSED";
    wait;
  end process;
end architecture;
