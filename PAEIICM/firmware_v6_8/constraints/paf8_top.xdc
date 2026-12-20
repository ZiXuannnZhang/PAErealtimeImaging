# Navigator ZYNQ XC7Z010CLG400-1, baseboard V3.9. PAF8 map 1.
create_clock -name sys_clk -period 20.000 [get_ports clk]
set_property -dict {PACKAGE_PIN U18 IOSTANDARD LVCMOS33} [get_ports clk]
set_property -dict {PACKAGE_PIN N16 IOSTANDARD LVCMOS33} [get_ports rst_n]
set_property -dict {PACKAGE_PIN T19 IOSTANDARD LVCMOS33} [get_ports uart_rxd]
set_property -dict {PACKAGE_PIN J15 IOSTANDARD LVCMOS33} [get_ports uart_txd]
# pulse_out: motor1, motor2, motor3, laser1 trigger/Q, laser2 trigger/Q, DAQ.
set_property -dict {PACKAGE_PIN R17 IOSTANDARD LVCMOS33} [get_ports {pulse_out[0]}]
set_property -dict {PACKAGE_PIN K14 IOSTANDARD LVCMOS33} [get_ports {pulse_out[1]}]
set_property -dict {PACKAGE_PIN U19 IOSTANDARD LVCMOS33} [get_ports {pulse_out[2]}]
set_property -dict {PACKAGE_PIN U20 IOSTANDARD LVCMOS33} [get_ports {pulse_out[3]}]
set_property -dict {PACKAGE_PIN N18 IOSTANDARD LVCMOS33} [get_ports {pulse_out[4]}]
set_property -dict {PACKAGE_PIN N17 IOSTANDARD LVCMOS33} [get_ports {pulse_out[5]}]
set_property -dict {PACKAGE_PIN V20 IOSTANDARD LVCMOS33} [get_ports {pulse_out[6]}]
set_property -dict {PACKAGE_PIN P16 IOSTANDARD LVCMOS33} [get_ports {pulse_out[7]}]
# DIR1=J3-19, DIR2=J3-3, DIR3=J3-7.
set_property -dict {PACKAGE_PIN W19 IOSTANDARD LVCMOS33} [get_ports {motor_dir[0]}]
set_property -dict {PACKAGE_PIN J14 IOSTANDARD LVCMOS33} [get_ports {motor_dir[1]}]
set_property -dict {PACKAGE_PIN M19 IOSTANDARD LVCMOS33} [get_ports {motor_dir[2]}]
set_property -dict {PACKAGE_PIN H15 IOSTANDARD LVCMOS33} [get_ports {led[0]}]
set_property -dict {PACKAGE_PIN L15 IOSTANDARD LVCMOS33} [get_ports {led[1]}]
set_property -dict {PACKAGE_PIN M14 IOSTANDARD LVCMOS33} [get_ports beep]
# Address order: A0=J3-23/Y19, A1=J3-25/R18, A2=J3-27/V18.
set_property -dict {PACKAGE_PIN Y19 IOSTANDARD LVCMOS33} [get_ports {switch_addr[0]}]
set_property -dict {PACKAGE_PIN R18 IOSTANDARD LVCMOS33} [get_ports {switch_addr[1]}]
set_property -dict {PACKAGE_PIN V18 IOSTANDARD LVCMOS33} [get_ports {switch_addr[2]}]
# J3-29 / LCD_R7: external alarm logic, active high.
set_property -dict {PACKAGE_PIN U17 IOSTANDARD LVCMOS33} [get_ports laser_alarm]
set_property DRIVE 8 [get_ports beep]
set_property SLEW SLOW [get_ports beep]
set_property DRIVE 16 [get_ports {pulse_out[*] motor_dir[*]}]
set_property SLEW SLOW [get_ports {pulse_out[*] motor_dir[*]}]
set_property DRIVE 8 [get_ports {uart_txd led[*] switch_addr[*] laser_alarm}]
set_property SLEW SLOW [get_ports {uart_txd led[*] switch_addr[*] laser_alarm}]
# Only the asynchronous inputs' first synchronizer stages are excepted.
set_false_path -from [get_ports uart_rxd] -to [get_cells -hier -filter {NAME =~ *rx_meta_reg}]
set_false_path -from [get_ports rst_n] -to [get_cells -hier -filter {NAME =~ *reset_sync_reg*}]
# External receivers are asynchronous; 5 ns is a local output budget, not an
# external device timing certification. Final interface specs still apply.
set_output_delay -clock sys_clk -max 5.000 [get_ports {pulse_out[*] motor_dir[*] uart_txd led[*] switch_addr[*] laser_alarm beep}]
set_output_delay -clock sys_clk -min 0.000 [get_ports {pulse_out[*] motor_dir[*] uart_txd led[*] switch_addr[*] laser_alarm beep}]
