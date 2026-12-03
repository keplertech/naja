// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

module stage(input logic clk, input logic [3:0] d, output logic [3:0] q);
  always_ff @(posedge clk) q <= d + 4'd1;
endmodule

module counter(input logic clk, output logic [3:0] q);
  logic [3:0] next;
  stage u_stage(.clk(clk), .d(q), .q(next));
  assign q = next;
endmodule
