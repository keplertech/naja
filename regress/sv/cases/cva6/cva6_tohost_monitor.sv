// SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
// SPDX-License-Identifier: Apache-2.0

// Observe accepted writes at the pinned 64-bit CVA6 testharness memory port.
module naja_cva6_tohost_monitor (
  input logic clk_i, rst_ni, req_i, we_i,
  input logic [63:0] addr_i, data_i, tohost_addr_i,
  input logic [7:0] be_i,
  output logic [31:0] exit_o
);
  logic [63:0] value_q, value_d;
  logic write_match;

  always_comb begin
    value_d = value_q;
    write_match = req_i && we_i && |be_i && tohost_addr_i != 0 &&
      {addr_i[63:3], 3'b000} == tohost_addr_i;
    if (write_match) begin
      for (int lane = 0; lane < 8; lane++) begin
        if (be_i[lane]) begin
          value_d[lane*8+:8] = data_i[lane*8+:8];
        end
      end
    end
  end

  always_ff @(posedge clk_i or negedge rst_ni) begin
    if (!rst_ni) begin
      value_q <= 0;
      exit_o <= 0;
    end else if (!exit_o[0]) begin
      value_q <= value_d;
      // Firmware initializes the tohost word to zero. Merge partial writes
      // into that value; disabled lanes and truncated high bits cannot pass.
      if (write_match && value_d[0]) begin
        exit_o <= |value_d[63:32] ? 32'hffffffff : value_d[31:0];
        $display("*** [naja_axi_tohost] completion value=0x%016h", value_d);
      end
    end
  end
endmodule
