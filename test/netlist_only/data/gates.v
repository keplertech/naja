// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

module gates(input a, b, c, d, e, f, clk, output q);
  wire y, n;
  AOI6 u_aoi(.A(a), .B(b), .C(c), .D(d), .E(e), .F(f), .Y(y));
  INV u_inv(.A(y), .Y(n));
  DFF u_ff(.D(n), .CK(clk), .Q(q));
endmodule
