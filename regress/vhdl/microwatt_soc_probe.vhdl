-- SPDX-FileCopyrightText: 2026 The Naja authors <https://github.com/najaeda/naja/blob/main/AUTHORS>
-- SPDX-License-Identifier: Apache-2.0

library ieee;
use ieee.std_logic_1164.all;

entity microwatt_soc_probe is
    port (clk, rst, rx : in std_ulogic; tx : out std_ulogic);
end entity;

architecture rtl of microwatt_soc_probe is
begin
    dut : entity work.soc
        generic map (
            MEMORY_SIZE => 4096,
            RAM_INIT_FILE => "fpga/hello_world.hex",
            CLK_FREQ => 100000000,
            SIM => false,
            UART0_IS_16550 => false,
            HAS_GPIO => true,
            NGPIO => 16,
            HAS_SPI_FLASH => true
        )
        port map (system_clk => clk, rst => rst, uart0_rxd => rx, uart0_txd => tx);
end architecture;
