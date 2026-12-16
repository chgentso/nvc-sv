library ieee;
use ieee.std_logic_1164.all;
entity pslbool is end entity;
architecture test of pslbool is
  signal b : bit;
  signal i : integer;
  signal sl : std_logic;
begin
  assert (i -> b);
  assert (sl -> b);
end architecture;
