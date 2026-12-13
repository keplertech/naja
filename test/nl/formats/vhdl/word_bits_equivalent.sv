// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0
module word_logic #(parameter integer WIDTH=33)
  (input [WIDTH-1:0] a,b,c, output [10*WIDTH-1:0] y);
  wire [WIDTH-1:0] chain;
  assign chain = a ~^ b ~^ c;
  assign y = {a & b, ~(a & b), a | b, ~(a | b), a ^ b, ~(a ^ b), ~a, a, a ^ b ^ c, chain};
endmodule
module word_cases(input [32:0] a,b,c, output [9:0] y1,
                  output [39:0] y4, output [329:0] y33);
  word_logic #(1) first(a[0:0], b[0:0], c[0:0], y1);
  word_logic #(4) second(a[3:0], b[3:0], c[3:0], y4);
  word_logic #(33) third(a,b,c,y33);
endmodule
