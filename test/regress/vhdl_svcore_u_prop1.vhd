library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_u_prop1 is
  port (
    clk : in  std_logic;
    rst : in  std_logic;
    i0  : in  unsigned(7 downto 0);
    o0  : out unsigned(6 downto 0);
    o1  : out std_logic;
    o2  : out std_logic
  );
end entity;

architecture rtl of vhdl_svcore_u_prop1 is
  signal s1 : signed(6 downto 0);   -- never reset: starts at 'U'
  signal s2 : unsigned(7 downto 0); -- reset to 1
begin
  p_seq: process(clk)
  begin
    if rising_edge(clk) then
      if rst = '0' then
        s2 <= unsigned'("00000001");
      else
        s1 <= s1 xor s1;              -- 'U' xor 'U' = 'U'
        s2 <= s2 + 1;
      end if;
    end if;
  end process;

  p_cmp: process(all)
  begin
    if s1 <= signed'("0000000") then  -- NUMERIC_STD metavalue warning
      o1 <= '1';
    else
      o1 <= '0';
    end if;
  end process;

  o0 <= unsigned(std_logic_vector(s1));
  o2 <= '1' when s2 > unsigned'("00000010") else '0';
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_u_prop1_tb is
end entity;

architecture tb of vhdl_svcore_u_prop1_tb is
  signal clk : std_logic := '0';
  signal rst : std_logic := '0';
  signal i0  : unsigned(7 downto 0) := x"03";
  signal o0  : unsigned(6 downto 0);
  signal o1  : std_logic;
  signal o2  : std_logic;
begin
  u_dut: entity work.vhdl_svcore_u_prop1
    port map (clk => clk, rst => rst, i0 => i0,
              o0 => o0, o1 => o1, o2 => o2);

  p_clk: process
  begin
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
      report tag & " o0=" & fmt(std_logic_vector(o0)) &
        " o1=" & std_logic'image(o1) & " o2=" & std_logic'image(o2);
    end procedure;
  begin
    wait for 2 ns;
    show("T0");
    wait for 5 ns;
    rst <= '1';
    for c in 0 to 5 loop
      wait until falling_edge(clk);
      wait for 1 ns;
      show("C" & integer'image(c));
    end loop;
    report "DONE";
    wait;
  end process;
end architecture;
