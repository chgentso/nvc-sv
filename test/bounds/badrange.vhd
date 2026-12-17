entity badrange is
end entity;

architecture test of badrange is
    -- The exponent is negative so the bounds cannot be evaluated
    subtype big is integer range 2**(8 - 1e10) - 1 to integer'high;
    signal n : integer;
begin
    process (n) is
    begin
        case n is
            when big => null;           -- Error
            when others => null;
        end case;
    end process;
end architecture;
