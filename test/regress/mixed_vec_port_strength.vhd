library ieee;
use ieee.std_logic_1164.all;

entity mixed_vec_port_strength is
end entity;

architecture a of mixed_vec_port_strength is
  component mixed_vec_port_strength_c is
    port (
      p : inout std_logic_vector(1 downto 0);
      s : inout std_logic
    );
  end component;
  signal n : std_logic_vector(1 downto 0);
  signal s : std_logic;
begin
  n <= "HL";
  s <= 'H';
  u: mixed_vec_port_strength_c port map (p => n, s => s);
end architecture;
