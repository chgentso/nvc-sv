-- Regression test for Option C dirty-state child cutout carving:
-- outer_clean is cleanly reset and promotes into CORE_REG_VHDL (2-state),
-- while dirty_leaf (unreset std_ulogic memory + unreset FF) is carved out
-- as a PORT_OUT Mode-B cutout preserving exact 'U' / NUMERIC_STD semantics.

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity dirty_leaf is
   port (
      clk     : in  std_ulogic;
      we      : in  std_ulogic;
      re      : in  std_ulogic;
      addr    : in  std_ulogic_vector(6 downto 0);
      wdata   : in  std_ulogic_vector(7 downto 0);
      rdata_o : out std_ulogic_vector(7 downto 0)
   );
end entity;

architecture rtl of dirty_leaf is
   type mem_t is array (0 to 127) of std_ulogic_vector(7 downto 0);
   signal mem   : mem_t;                       -- unreset: initializes to 'U'
   signal u_reg : std_ulogic_vector(7 downto 0); -- unreset FF: stays 'U' until written
begin
   process(clk)
   begin
      if rising_edge(clk) then
         if we = '1' then
            mem(to_integer(unsigned(addr))) <= wdata;
            u_reg <= wdata;
         end if;
      end if;
   end process;

   rdata_o <= mem(to_integer(unsigned(addr))) when re = '1'
              else (others => '0');
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity outer_clean is
   port (
      clk   : in  std_ulogic;
      rst_n : in  std_ulogic;
      we    : in  std_ulogic;
      re    : in  std_ulogic;
      addr  : in  std_ulogic_vector(6 downto 0);
      wdata : in  std_ulogic_vector(7 downto 0);
      sum_o : out std_ulogic_vector(15 downto 0)
   );
end entity;

architecture rtl of outer_clean is
   signal acc    : unsigned(15 downto 0);
   signal ldata  : std_ulogic_vector(7 downto 0);
   signal lvalid : std_ulogic;
begin
   u_dirty : entity work.dirty_leaf
      port map (
         clk     => clk,
         we      => we,
         re      => re,
         addr    => addr,
         wdata   => wdata,
         rdata_o => ldata
      );

   process(clk, rst_n)
   begin
      if rst_n = '0' then
         acc    <= (others => '0');
         lvalid <= '0';
      elsif rising_edge(clk) then
         lvalid <= re;
         if lvalid = '1' then
            acc <= acc + resize(unsigned(ldata), 16);
         else
            acc <= acc + 1;
         end if;
      end if;
   end process;

   sum_o <= std_ulogic_vector(acc);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_svcore_dirty_cutout1 is
end entity;

architecture tb of vhdl_svcore_dirty_cutout1 is
   signal clk   : std_ulogic := '0';
   signal rst_n : std_ulogic := '0';
   signal we    : std_ulogic := '0';
   signal re    : std_ulogic := '0';
   signal addr  : std_ulogic_vector(6 downto 0) := (others => '0');
   signal wdata : std_ulogic_vector(7 downto 0) := (others => '0');
   signal sum_o : std_ulogic_vector(15 downto 0);
begin
   dut : entity work.outer_clean
      port map (
         clk   => clk,
         rst_n => rst_n,
         we    => we,
         re    => re,
         addr  => addr,
         wdata => wdata,
         sum_o => sum_o
      );

   stim : process
      procedure tick is
      begin
         clk <= '0'; wait for 5 ns;
         clk <= '1'; wait for 5 ns;
      end procedure;
   begin
      rst_n <= '0';
      tick; tick;
      rst_n <= '1';
      tick; tick;

      -- Write known values into the dirty unreset child memory
      we <= '1';
      for i in 0 to 7 loop
         addr  <= std_ulogic_vector(to_unsigned(i, 7));
         wdata <= std_ulogic_vector(to_unsigned(10 + i, 8));
         tick;
      end loop;
      we <= '0';

      -- Read them back through the promoted outer clean region
      re <= '1';
      for i in 0 to 7 loop
         addr <= std_ulogic_vector(to_unsigned(i, 7));
         tick;
      end loop;
      re <= '0';
      tick; tick; tick;

      assert not is_x(sum_o)
         report "sum_o has X/U: " & to_string(sum_o) severity failure;
      report "SUM=" & integer'image(to_integer(unsigned(sum_o)));
      report "PASS vhdl_svcore_dirty_cutout1";
      wait;
   end process;
end architecture;
