-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
-- SPDX-License-Identifier: Apache-2.0

entity leaf is
  port (a, b : in bit; y : out bit);
end entity;

architecture rtl of leaf is
begin
  y <= a and b;
end architecture;
