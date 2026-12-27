library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_range_expr1_dut is
  port (
    clk   : in  std_logic;
    rst   : in  std_logic;
    din   : in  std_logic_vector(7 downto 0);
    sel   : in  std_logic;
    dout  : out std_logic_vector(7 downto 0);
    rout  : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of vhdl_svcore_range_expr1_dut is
  signal r_q : std_logic_vector(7 downto 0) := (others => '0');
begin
  process (clk)
    variable tmp : std_logic_vector(din'range);
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r_q <= (din'range => '0');
      elsif sel = '1' then
        tmp := (others => '0');
        tmp(din'range) := din;
        r_q(din'range) <= tmp(din'range);
      else
        for i in din'reverse_range loop
          r_q(i) <= din(i);
        end loop;
      end if;
    end if;
  end process;

  -- Direct RANGE_EXPR slice assignment
  dout(din'range) <= r_q(din'range);
  rout <= not r_q;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_range_expr1_tb is
end entity;

architecture sim of vhdl_svcore_range_expr1_tb is
  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal din  : std_logic_vector(7 downto 0) := x"00";
  signal sel  : std_logic := '1';
  signal dout : std_logic_vector(7 downto 0);
  signal rout : std_logic_vector(7 downto 0);
begin
  u_dut : entity work.vhdl_svcore_range_expr1_dut
    port map (
      clk  => clk,
      rst  => rst,
      din  => din,
      sel  => sel,
      dout => dout,
      rout => rout
    );

  process
    procedure tick is
    begin
      wait for 5 ns;
      clk <= '1';
      wait for 5 ns;
      clk <= '0';
    end procedure;
  begin
    tick;
    tick;
    rst <= '0';
    din <= x"A5";
    sel <= '1';
    for i in 0 to 5 loop
      tick;
    end loop;
    report "SEL1 dout=" & to_hstring(dout) & " rout=" & to_hstring(rout);
    sel <= '0';
    din <= x"3C";
    tick;
    report "SEL0 dout=" & to_hstring(dout) & " rout=" & to_hstring(rout);
    din <= "XXXX0000";
    tick;
    report "X_DEMOTE dout=" & to_hstring(dout);
    din <= x"5A";
    for i in 0 to 4 loop
      tick;
    end loop;
    report "RECOVER dout=" & to_hstring(dout) & " rout=" & to_hstring(rout);
    report "DONE";
    wait;
  end process;
end architecture;
