-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
-- SPDX-License-Identifier: Apache-2.0

entity top is
  port (a, b, c : in bit; y : out bit);
end entity;

architecture rtl of top is
  signal m : bit;
begin
  u_leaf : entity work.leaf port map (a => a, b => b, y => m);
  y <= m or c;
end architecture;
