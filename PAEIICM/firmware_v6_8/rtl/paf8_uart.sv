`timescale 1ns/1ps
// 8N1, 50 MHz / 434 = 115207.37 baud. Reject bad start/stop bits.
module paf8_uart_rx #(parameter integer DIVISOR=434)(
    input wire clk, rst_n, rxd,
    output reg valid, output reg [7:0] data, output reg framing_error
);
    (* ASYNC_REG="TRUE" *) reg rx_meta=1'b1, rx_sync=1'b1;
    reg previous;
    reg [1:0] state;
    reg [15:0] ticks;
    reg [2:0] bit_index;
    reg [7:0] shift;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin rx_meta<=1; rx_sync<=1; end
        else begin rx_meta<=rxd; rx_sync<=rx_meta; end
    end
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            previous<=1; state<=0; ticks<=0; bit_index<=0; shift<=0;
            valid<=0; data<=0; framing_error<=0;
        end else begin
            previous<=rx_sync; valid<=0; framing_error<=0;
            case (state)
                0: if (previous && !rx_sync) begin
                    state<=1; ticks<=DIVISOR/2-1;
                end
                1: if (ticks!=0) ticks<=ticks-1'b1;
                   else if (!rx_sync) begin
                       state<=2; ticks<=DIVISOR-1; bit_index<=0;
                   end else begin state<=0; framing_error<=1; end
                2: if (ticks!=0) ticks<=ticks-1'b1;
                   else begin
                       shift[bit_index]<=rx_sync; ticks<=DIVISOR-1;
                       if (bit_index==7) state<=3;
                       else bit_index<=bit_index+1'b1;
                   end
                3: if (ticks!=0) ticks<=ticks-1'b1;
                   else begin
                       state<=0;
                       if (rx_sync) begin valid<=1; data<=shift; end
                       else framing_error<=1;
                   end
            endcase
        end
    end
endmodule

module paf8_uart_tx #(parameter integer DIVISOR=434)(
    input wire clk, rst_n, valid, input wire [7:0] data,
    output wire ready, output wire txd
);
    reg busy;
    reg [9:0] shift;
    reg [15:0] ticks;
    reg [3:0] bit_index;
    assign ready=!busy;
    assign txd=busy ? shift[0] : 1'b1;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin busy<=0; shift<=10'h3ff; ticks<=0; bit_index<=0; end
        else if (!busy) begin
            if (valid) begin
                busy<=1; shift<={1'b1,data,1'b0}; ticks<=DIVISOR-1; bit_index<=0;
            end
        end else if (ticks!=0) ticks<=ticks-1'b1;
        else if (bit_index==9) busy<=0;
        else begin
            shift<={1'b1,shift[9:1]}; ticks<=DIVISOR-1; bit_index<=bit_index+1'b1;
        end
    end
endmodule
