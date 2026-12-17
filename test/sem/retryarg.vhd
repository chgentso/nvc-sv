entity retryarg is
end entity;

architecture test of retryarg is
    signal x, y : bit;
begin
    -- The arguments were listed twice when the first was tried again
    y <= x after 5 + 5;                 -- Error
end architecture;
