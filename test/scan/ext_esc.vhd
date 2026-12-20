library ieee;
use ieee.std_logic_1164.all;

entity ext_esc is
  port (
    \0\   : in  std_logic;
    \a.b\ : out std_logic
  );
end entity;

architecture rtl of ext_esc is
  function \0\ (x : std_logic) return std_logic is
  begin
    return x;
  end function;
begin
  \a.b\ <= \0\ (\0\);
end architecture;
