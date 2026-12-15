-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
-- SPDX-License-Identifier: Apache-2.0
use std.textio.all;
entity vectors_tb is end;
architecture test of vectors_tb is
  signal a : bit_vector(0 to 3);
  signal b : bit_vector(7 downto 4);
  signal sel : bit;
  signal y : bit_vector(3 downto 0);
  signal word_a, word_b, word_c : bit_vector(32 downto 0);
  signal result1 : bit_vector(9 downto 0);
  signal result4 : bit_vector(39 downto 0);
  signal result33 : bit_vector(329 downto 0);
begin
  words : entity work.word_cases port map(word_a, word_b, word_c, result1, result4, result33);
  process
    file trace : text open write_mode is "word_trace.txt";
    variable row : line;
    variable seed : natural := 37;
    variable inputs : bit_vector(98 downto 0);
    variable value : natural;
  begin
    for sample in 0 to 319 loop
      inputs := (others => '0');
      if sample < 256 then
        for operand in 0 to 2 loop
          if operand = 2 then value := (sample / 4) mod 16;
          else value := (sample / (16 ** operand)) mod 16; end if;
          for lane in 0 to 3 loop
            if value mod 2 = 1 then inputs(operand*33+lane) := '1'; end if;
            value := value / 2;
          end loop;
        end loop;
      else
        for lane in inputs'range loop
          seed := (seed * 17 + 23) mod 65521;
          if seed mod 2 = 1 then inputs(lane) := '1'; end if;
        end loop;
      end if;
      word_a <= inputs(32 downto 0); word_b <= inputs(65 downto 33); word_c <= inputs(98 downto 66);
      wait for 1 ps;
      write(row, word_a); write(row, string'(" "));
      write(row, word_b); write(row, string'(" "));
      write(row, word_c); write(row, string'(" "));
      write(row, result1); write(row, string'(" "));
      write(row, result4); write(row, string'(" "));
      write(row, result33); writeline(trace, row);
    end loop;
    wait;
  end process;
  dut: entity work.vector_mux port map(a, b, sel, y);
  process
    file trace : text open write_mode is "trace.txt";
    variable row : line;
  begin
    a <= "1001"; b <= "0110"; sel <= '0'; wait for 1 ns;
    write(row, y); writeline(trace, row);
    sel <= '1'; wait for 1 ns;
    write(row, y); writeline(trace, row);
    a <= "0011"; wait for 1 ns;
    write(row, y); writeline(trace, row);
    report "VECTORS_DONE";
    wait;
  end process;
end;
