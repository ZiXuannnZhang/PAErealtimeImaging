`timescale 1ns/1ps
module paf8_top(
    input wire clk, rst_n, uart_rxd,
    output wire uart_txd,
    output wire [7:0] pulse_out,
    output wire [2:0] motor_dir,
    output wire [1:0] led,
    output wire [2:0] switch_addr,
    output wire laser_alarm,
    output wire beep
);
    // Async assert, synchronous deassert; INIT holds reset during configuration.
    (* ASYNC_REG="TRUE" *) reg [1:0] reset_sync=2'b00;
    always @(posedge clk or negedge rst_n)
        if (!rst_n) reset_sync<=0;
        else reset_sync<={reset_sync[0],1'b1};
    wire reset_n=reset_sync[1];
    wire rx_valid, rx_error, tx_valid, tx_ready, quiescent;
    wire [7:0] rx_data, tx_data;
    wire [2:0] state;
    wire [2:0] notice_event;
    wire laser_active, buzzer_alert_only;
    paf8_uart_rx rx(.clk(clk),.rst_n(reset_n),.rxd(uart_rxd),.valid(rx_valid),.data(rx_data),.framing_error(rx_error));
    paf8_uart_tx tx(.clk(clk),.rst_n(reset_n),.valid(tx_valid),.data(tx_data),.ready(tx_ready),.txd(uart_txd));
    paf8_core core(.clk(clk),.rst_n(reset_n),.rx_valid(rx_valid),.rx_data(rx_data),.rx_error(rx_error),
        .tx_valid(tx_valid),.tx_data(tx_data),.tx_ready(tx_ready),.pulse_out(pulse_out),
        .switch_addr(switch_addr),.motor_dir(motor_dir),.state(state),.quiescent(quiescent),.notice_event(notice_event),
        .buzzer_alert_only(buzzer_alert_only),.laser_active(laser_active));
    // External alarm control: high throughout commanded laser activity.
    // This is a 3.3 V logic output, not an alarm power supply.
    assign laser_alarm = laser_active;
    paf8_buzzer buzzer(.clk(clk),.rst_n(reset_n),.event_code(notice_event),.laser_active(laser_active),
        .alert_only(buzzer_alert_only),.beep(beep));
    assign led[0]=(state==2);
    assign led[1]=(state==4);
    // KEY0 is intentionally absent: only a validated serial START can run.
endmodule
