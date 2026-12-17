package shortagg is
    type colour is (red, green, blue);
    type colours is array (1 to 4) of colour;
    constant c1 : colours := (red, green);                    -- Error
    constant c2 : boolean := colours'(blue, blue) = c1;       -- Error
    constant c3 : colours := (red, red, red, red, red);       -- Error
    constant c4 : boolean := c3 /= colours'(red, green, blue, red, red);  -- Error
end package;
