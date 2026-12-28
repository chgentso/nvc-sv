library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

-- P0-1: VHDL parent fusing an SV child containing both descending and
-- ascending 4-state SV memories.
entity mf2_vhdl_ram_parent is
   port (
      clk     : in  std_logic;
      rst     : in  std_logic;
      we      : in  std_logic;
      addr    : in  std_logic_vector(2 downto 0);
      din     : in  std_logic_vector(7 downto 0);
      dout_dn : out std_logic_vector(7 downto 0);
      dout_up : out std_logic_vector(7 downto 0)
   );
end entity;

architecture rtl of mf2_vhdl_ram_parent is
   component mf2_sv_ram is
      port (
         clk     : in  std_logic;
         rst     : in  std_logic;
         we      : in  std_logic;
         addr    : in  std_logic_vector(2 downto 0);
         din     : in  std_logic_vector(7 downto 0);
         dout_dn : out std_logic_vector(7 downto 0);
         dout_up : out std_logic_vector(7 downto 0)
      );
   end component;
   signal q_dn, q_up : std_logic_vector(7 downto 0);
begin
   u_ram : mf2_sv_ram
      port map (
         clk     => clk,
         rst     => rst,
         we      => we,
         addr    => addr,
         din     => din,
         dout_dn => q_dn,
         dout_up => q_up
      );
   process(clk)
   begin
      if rising_edge(clk) then
         if rst = '1' then
            dout_dn <= (others => '0');
            dout_up <= (others => '0');
         else
            dout_dn <= q_dn;
            dout_up <= q_up;
         end if;
      end if;
   end process;
end architecture;

-- P0-3: VHDL parent instantiating an SV child while omitting an unused
-- SV output port positioned before a used SV input port.
library ieee;
use ieee.std_logic_1164.all;

entity mf2_vhdl_omit_parent is
   port (
      clk : in  std_logic;
      rst : in  std_logic;
      din : in  std_logic_vector(7 downto 0);
      y   : out std_logic_vector(7 downto 0)
   );
end entity;

architecture rtl of mf2_vhdl_omit_parent is
   component mf2_sv_omit is
      port (
         clk : in  std_logic;
         rst : in  std_logic;
         din : in  std_logic_vector(7 downto 0);
         y   : out std_logic_vector(7 downto 0)
      );
   end component;
   signal q : std_logic_vector(7 downto 0);
begin
   u_omit : mf2_sv_omit
      port map (
         clk => clk,
         rst => rst,
         din => din,
         y   => q
      );
   process(clk)
   begin
      if rising_edge(clk) then
         if rst = '1' then
            y <= (others => '0');
         else
            y <= q;
         end if;
      end if;
   end process;
end architecture;

-- P0-5: VHDL child fused inside an SV parent that shares mf2_sv_shared_leaf
-- with a standalone SV instance in the testbench.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mf2_vhdl_shared_mid is
   port (
      clk : in  std_logic;
      rst : in  std_logic;
      x   : in  std_logic_vector(7 downto 0);
      y   : out std_logic_vector(7 downto 0)
   );
end entity;

architecture rtl of mf2_vhdl_shared_mid is
   signal r : std_logic_vector(7 downto 0);
begin
   process(clk)
   begin
      if rising_edge(clk) then
         if rst = '1' then
            r <= (others => '0');
         else
            r <= std_logic_vector(unsigned(x) + 1);
         end if;
      end if;
   end process;
   y <= r;
end architecture;
