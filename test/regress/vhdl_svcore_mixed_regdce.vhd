library ieee;
use ieee.std_logic_1164.all;

package regdce_pkg is
  type slv_arr_t is array (natural range <>) of std_logic_vector(7 downto 0);
end package;

library ieee;
use ieee.std_logic_1164.all;

entity regdce_fifo is
  generic (DEPTH : positive := 8);
  port (
    clk   : in  std_logic;
    rst_n : in  std_logic;
    d     : in  std_logic_vector(7 downto 0);
    q     : out std_logic_vector(7 downto 0);
    full  : out std_logic
  );
end entity;

architecture rtl of regdce_fifo is
  signal r : std_logic_vector(7 downto 0) := (others => '0');
begin
  q    <= r;
  full <= '0';
  process (clk)
  begin
    if rising_edge(clk) then
      if rst_n = '0' then
        r <= (others => '0');
      else
        r <= d;
      end if;
    end if;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use work.regdce_pkg.all;

entity regdce_vtop is
  port (
    p : in slv_arr_t(1 to 0) := (others => (others => '0'))
  );
end entity;

architecture rtl of regdce_vtop is
  signal clk, rst_n, full : std_logic := '0';
  signal d, q : std_logic_vector(7 downto 0) := (others => '0');
begin
  u_fifo : entity work.regdce_fifo
    generic map (DEPTH => 8)
    port map (clk => clk, rst_n => rst_n, d => d, q => q, full => full);
end architecture;
