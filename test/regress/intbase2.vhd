-- An intermediate value that overflows the narrow storage representation
-- (256 * 256 = 65536, which would truncate to 0 in int16_t) must still fail
-- the subtype range check on assignment
entity intbase2 is
end entity;

architecture test of intbase2 is
    type narrow_s is range -500 to 500;
begin
    process is
        variable a : narrow_s := 256;
        variable b : narrow_s := 256;
        variable c : narrow_s;
    begin
        c := a * b;
        wait;
    end process;
end architecture;
