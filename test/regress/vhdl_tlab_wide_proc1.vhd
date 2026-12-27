library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_tlab_wide_proc1 is
end entity;

architecture test of vhdl_tlab_wide_proc1 is
   signal clk  : std_logic := '0';
   signal done : boolean := false;

   procedure nested_heap_temp(signal c : in std_logic) is
      variable buf : string(1 to 16) := (others => 'A');

      impure function check_buf(iter : integer) return boolean is
         variable exp : string(1 to 16);
      begin
         for j in 1 to 16 loop
            exp(j) := character'val(character'pos('A') + ((iter + j) mod 26));
         end loop;
         return buf = exp;
      end function;

      procedure update_buf(iter : integer) is
      begin
         for j in 1 to 16 loop
            buf(j) := character'val(character'pos('A') + ((iter + j) mod 26));
         end loop;
      end procedure;

      constant pad : string(1 to 32) := "abcdefghijklmnopqrstuvwxyz012345";
      variable tmp : unsigned(63 downto 0);
      variable s   : string(1 to 32);
      variable n   : integer;
   begin
      for i in 1 to 120 loop
         update_buf(i);
         wait until rising_edge(c);
         -- Allocate heavily on TLAB inside loop
         tmp := to_unsigned(i * 17, 64) + to_unsigned(i * 3, 64);
         n := to_string(to_integer(tmp))'length;
         s := to_string(to_integer(tmp)) & pad(1 to 32 - n);
         assert s'length = 32 severity failure;
         assert check_buf(i)
            report "heap temp corrupted at iter " & integer'image(i) & " got " & buf
            severity failure;
      end loop;
   end procedure;
begin
   clk <= not clk after 5 ns when not done else '0';

   p_main : process
   begin
      nested_heap_temp(clk);
      done <= true;
      wait;
   end process;
end architecture;
