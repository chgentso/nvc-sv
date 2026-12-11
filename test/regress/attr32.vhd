entity attr32 is
end entity;

architecture test of attr32 is
    subtype rbit is bit range '1' downto '0';
begin
    assert rbit'rightof('1') = '0';
    assert rbit'leftof('0') = '1';
end architecture;
