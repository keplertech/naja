-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
-- SPDX-License-Identifier: Apache-2.0

entity word_logic is
  generic(width : positive := 33);
  port(a,b,c : in bit_vector(width-1 downto 0);
       y : out bit_vector(10*width-1 downto 0));
end;
architecture rtl of word_logic is
  signal chain : bit_vector(width-1 downto 0);
begin
  chain <= a xnor b xnor c;
  y <= (a and b) & (a nand b) & (a or b) & (a nor b) &
       (a xor b) & (a xnor b) & (not a) & a & (a xor b xor c) & chain;
end;

entity word_cases is
  port(a,b,c : in bit_vector(32 downto 0);
       y1 : out bit_vector(9 downto 0);
       y4 : out bit_vector(39 downto 0);
       y33 : out bit_vector(329 downto 0));
end;
architecture rtl of word_cases is begin
  first : entity work.word_logic generic map(1) port map(a(0 downto 0), b(0 downto 0), c(0 downto 0), y1);
  second : entity work.word_logic generic map(4) port map(a(3 downto 0), b(3 downto 0), c(3 downto 0), y4);
  third : entity work.word_logic generic map(33) port map(a,b,c,y33);
end;
