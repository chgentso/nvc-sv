library ieee;
use ieee.std_logic_1164.all;

entity vpi30_mid is
    port ( d : in  std_logic_vector(3 downto 0);
           y : out std_logic_vector(3 downto 0) );
end entity;

architecture rtl of vpi30_mid is
    component vpi30_leaf is
        port ( a : in  std_logic_vector(3 downto 0);
               y : out std_logic_vector(3 downto 0) );
    end component;
begin
    u_leaf: vpi30_leaf port map ( a => d, y => y );
end architecture;
