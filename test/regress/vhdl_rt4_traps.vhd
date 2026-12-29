library ieee;
use ieee.std_logic_1164.all;

entity vhdl_rt4_traps is
  generic (
    MODE : integer := 0
  );
end entity;

architecture rtl of vhdl_rt4_traps is
  signal clk   : std_logic := '0';
  signal zero  : integer := 0;
  signal base  : integer := 2;
  signal neg   : integer := -1;
  signal idx   : integer := 8;
  signal vec   : std_logic_vector(3 downto 0) := "1010";
  signal big   : integer := 2147483647;
  signal small : integer := -2147483648;
  signal mulb  : integer := 2000000000;
  signal sub4  : integer range 0 to 3 := 3;
  signal res_i : integer := 0;
  signal res_b : std_logic := '0';
begin
  process
  begin
    for i in 0 to 1 loop
      wait for 5 ns;
      clk <= '1';
      wait for 5 ns;
      clk <= '0';
    end loop;
    wait;
  end process;

  process (clk)
  begin
    if rising_edge(clk) then
      case MODE is
        when 0 => res_i <= base / zero;
        when 1 => res_i <= base rem zero;
        when 2 => res_i <= base mod zero;
        when 3 => res_i <= base ** neg;
        when 4 => res_b <= vec(idx);
        when 5 => res_i <= big + 1;
        when 6 => res_i <= small - 1;
        when 7 => res_i <= mulb * 2;
        when 8 => res_i <= -small;
        when 9 => res_i <= abs(small);
        when 10 => sub4 <= sub4 + 1;
        when others => null;
      end case;
    end if;
  end process;
end architecture;
