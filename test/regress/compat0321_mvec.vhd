library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity compat0321_mvec is
  generic (A : unsigned := x"0";
           B : std_logic_vector(7 downto 0) := x"00";
           C : unsigned(7 downto 0) := x"00");
  port (ya : out std_logic_vector(15 downto 0);
        yb : out std_logic_vector(7 downto 0);
        yc : out std_logic_vector(7 downto 0));
end entity;

architecture rtl of compat0321_mvec is
begin
  ya <= std_logic_vector(resize(A, 16));
  yb <= B;
  yc <= std_logic_vector(C);
end architecture;
