`timescale 1ns/1ps
// One eight-address sweep per DAQ assertion. Address 000 is selected immediately.
// The first interval is D+H, subsequent intervals H. After the last full slot, park at 000.
// 'trigger' is the DAQ engine's next-edge strobe, so address 000 and DAQ start
// on the same clock edge, independent of DAQ active-high/active-low polarity.
module paf8_mux(
    input wire clk, rst_n, stop, clear, start, enable, trigger,
    input wire [31:0] first_ticks, slot_ticks,
    output reg [2:0] address,
    output reg busy
);
    reg [31:0] ticks;
    always @(posedge clk or negedge rst_n) begin
        if(!rst_n)begin address<=0;busy<=0;ticks<=0;end
        else if(stop || clear || !enable)begin address<=0;busy<=0;ticks<=0;end
        else if(trigger)begin address<=0;busy<=1;ticks<=first_ticks-1'b1;end
        else if(start)begin address<=0;busy<=0;ticks<=0;end
        else if(busy)begin
            if(ticks!=0)ticks<=ticks-1'b1;
            else if(address==7)begin address<=0;busy<=0;end
            else begin address<=address+1'b1;ticks<=slot_ticks-1'b1;end
        end
    end
endmodule
