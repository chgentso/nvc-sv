entity badsyn is
end entity;

architecture test of badsyn is
    signal s : bit;
begin
    postponed s;
    << signal : bit >> <= '1';
end architecture;
