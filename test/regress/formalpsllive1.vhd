library ieee;
use ieee.std_logic_1164.all;

entity formalpsllive1 is
  port (
    clk : in std_logic;
    req : in std_logic;
    ack : in std_logic;
    p   : in std_logic
  );
end entity;

architecture rtl of formalpsllive1 is
  default clock is rising_edge(clk);
begin
  fair_weak:   fairness rose(ack);
  fair_strong: strong fairness (p = '1'), (ack = '1');
  live_ev:     assert always (req = '1' -> eventually! (ack = '1'));
  live_unt:    assert always (req = '1' -> ((p = '1') until! (ack = '1')));
end architecture;
