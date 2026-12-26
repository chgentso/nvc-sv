library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_promote_demote1 is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    q    : out std_logic_vector(7 downto 0);
    flag : out std_logic
  );
end entity;

architecture rtl of vhdl_svcore_promote_demote1 is
  signal acc : std_logic_vector(7 downto 0);
begin
  p_seq: process(clk)
  begin
    if rising_edge(clk) then
      if rst = '0' then
        acc <= (others => '0');
      elsif din(0) = '1' then
        acc <= std_logic_vector(unsigned(acc) + 1);
      elsif din(0) = '0' then
        acc <= acc;
      end if;
    end if;
  end process;

  p_cmp: process(all)
  begin
    if unsigned(din) < unsigned'("00000100") then
      flag <= '1';
    else
      flag <= '0';
    end if;
  end process;

  q <= acc xor din;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_promote_demote1_tb is
end entity;

architecture tb of vhdl_svcore_promote_demote1_tb is
  signal clk  : std_logic := '0';
  signal rst  : std_logic := '0';
  signal din  : std_logic_vector(7 downto 0) := (others => '0');
  signal q    : std_logic_vector(7 downto 0);
  signal flag : std_logic;
begin
  u_dut: entity work.vhdl_svcore_promote_demote1
    port map (clk => clk, rst => rst, din => din, q => q, flag => flag);

  p_clk: process
  begin
    wait for 5 ns;
    loop
      clk <= '1';
      wait for 5 ns;
      clk <= '0';
      wait for 5 ns;
    end loop;
  end process;

  p_stim: process
    function fmt(v : std_logic_vector) return string is
      variable s : string(1 to v'length);
      variable c : character;
    begin
      for i in 0 to v'length - 1 loop
        case v(v'left - i) is
          when 'U' => c := 'U';
          when 'X' => c := 'X';
          when '0' => c := '0';
          when '1' => c := '1';
          when 'Z' => c := 'Z';
          when 'W' => c := 'W';
          when 'L' => c := 'L';
          when 'H' => c := 'H';
          when '-' => c := '-';
        end case;
        s(i + 1) := c;
      end loop;
      return s;
    end function;

    procedure show(tag : string) is
    begin
      report tag & " q=" & fmt(q) & " flag=" & std_logic'image(flag);
    end procedure;
  begin
    wait for 1 ns;
    show("INIT");
    wait until falling_edge(clk);
    rst <= '1';

    for c in 0 to 4 loop
      din <= std_logic_vector(to_unsigned(c + 1, 8));
      wait until falling_edge(clk);
      wait for 1 ns;
      show("A" & integer'image(c));
    end loop;

    din <= (others => 'X');
    wait until falling_edge(clk);
    wait for 1 ns;
    show("X0");
    wait until falling_edge(clk);
    wait for 1 ns;
    show("X1");

    for c in 0 to 3 loop
      din <= std_logic_vector(to_unsigned(5 + c, 8));
      wait until falling_edge(clk);
      wait for 1 ns;
      show("B" & integer'image(c));
    end loop;

    din <= (others => 'Z');
    wait until falling_edge(clk);
    wait for 1 ns;
    show("Z0");
    wait until falling_edge(clk);
    wait for 1 ns;
    show("Z1");

    for c in 0 to 3 loop
      din <= std_logic_vector(to_unsigned(9 + c, 8));
      wait until falling_edge(clk);
      wait for 1 ns;
      show("C" & integer'image(c));
    end loop;

    din <= (others => 'U');
    wait until falling_edge(clk);
    wait for 1 ns;
    show("U0");
    wait until falling_edge(clk);
    wait for 1 ns;
    show("U1");

    for c in 0 to 3 loop
      din <= std_logic_vector(to_unsigned(13 + c, 8));
      wait until falling_edge(clk);
      wait for 1 ns;
      show("D" & integer'image(c));
    end loop;

    report "DONE";
    wait;
  end process;
end architecture;
