entity vhdl_tlab_loop_wait1 is
end entity;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

architecture test of vhdl_tlab_loop_wait1 is
   signal clk : std_logic := '0';
   signal done : boolean := false;

   procedure wait_clks(signal c : in std_logic; n : in positive) is
   begin
      for k in 1 to n loop
         wait until rising_edge(c);
      end loop;
   end procedure;
begin
   clk <= not clk after 5 ns when not done else '0';

   p_main : process
      variable acc : signed(15 downto 0) := (others => '0');
      variable a, b : signed(15 downto 0);
      variable expected : integer := 0;
   begin
      for i in 1 to 2000 loop
         wait_clks(clk, 1);
         a := to_signed((i * 3) mod 100, 16);
         b := to_signed((i * 7) mod 50, 16);
         acc := resize(acc + (a - b), 16);
         expected := expected + ((i * 3) mod 100) - ((i * 7) mod 50);
         if expected > 32767 then
            expected := expected - 65536;
         elsif expected < -32768 then
            expected := expected + 65536;
         end if;
         assert to_integer(acc) = expected
            report "mismatch at iter " & integer'image(i) &
                   " got=" & integer'image(to_integer(acc)) &
                   " exp=" & integer'image(expected)
            severity failure;
      end loop;
      done <= true;
      wait;
   end process;
end architecture;
