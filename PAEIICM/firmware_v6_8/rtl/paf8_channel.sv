`timescale 1ns/1ps
// Nested burst engine. All waits are event countdowns; no hardware multiply.
// t=0 is START. Gaps measure last falling edge to next burst's leading edge.
module paf8_channel #(parameter bit FINISH_PULSE_ON_STOP=1'b0)(
    input wire clk, rst_n, start, stop, hard_stop, enable,
    input wire [31:0] period_ticks, width_ticks, pulse_count,
    input wire [63:0] delay_ticks, inner_gap, outer_gap,
    input wire [31:0] inner_count, outer_count,
    input wire [31:0] group_size, group_gap,
    output reg asserted, output wire busy, output wire rising, output reg [31:0] emitted
);
    localparam IDLE=0, DELAY=1, HIGH=2, LOW=3, DRAIN_HIGH=3'd4;
    reg [2:0] phase;
    reg [63:0] ticks;
    reg [31:0] remaining, inner_left, outer_left;
    reg [31:0] group_left;
    assign busy=(phase!=IDLE);
    assign rising=!hard_stop && !stop && ((start && enable && delay_ticks==0) ||
        (!start && (phase==DELAY || phase==LOW) && ticks==0));
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            phase<=IDLE; asserted<=0; ticks<=0; remaining<=0; emitted<=0;inner_left<=0;outer_left<=0;group_left<=0;
        end else if (hard_stop) begin
            phase<=IDLE; asserted<=0;
        end else if (stop) begin
            if (FINISH_PULSE_ON_STOP && (phase==HIGH || phase==DRAIN_HIGH) && ticks!=0) begin
                phase<=DRAIN_HIGH; asserted<=1; ticks<=ticks-1'b1;
            end else begin phase<=IDLE; asserted<=0; end
        end else if (phase==DRAIN_HIGH) begin
            if (ticks==0) begin phase<=IDLE; asserted<=0; end
            else ticks<=ticks-1'b1;
        end else if (start) begin
            asserted<=0; emitted<=0; remaining<=pulse_count; phase<=IDLE;
            inner_left<=inner_count-1'b1;outer_left<=outer_count-1'b1;
            group_left<=group_size;
            if (enable) begin
                if (delay_ticks!=0) begin phase<=DELAY; ticks<=delay_ticks-1'b1; end
                else begin
                    phase<=HIGH; asserted<=1; emitted<=1; ticks<=width_ticks-1'b1;
                    if (pulse_count!=0) remaining<=pulse_count-1'b1;
                    group_left<=group_size-1'b1;
                end
            end
        end else if (phase!=IDLE) begin
            if (ticks!=0) ticks<=ticks-1'b1;
            else case (phase)
                DELAY,LOW: begin
                    phase<=HIGH; asserted<=1; ticks<=width_ticks-1'b1;
                    if (emitted!=32'hffffffff) emitted<=emitted+1'b1;
                    if (pulse_count!=0) remaining<=remaining-1'b1;
                    group_left<=group_left-1'b1;
                end
                HIGH: begin
                    asserted<=0;
                    if (pulse_count!=0 && remaining==0) begin
                        if(inner_left!=0) begin
                            group_left<=group_size;
                            inner_left<=inner_left-1'b1;remaining<=pulse_count;
                            phase<=DELAY;ticks<=inner_gap-1'b1;
                        end else if(outer_left!=0) begin
                            group_left<=group_size;
                            outer_left<=outer_left-1'b1;inner_left<=inner_count-1'b1;remaining<=pulse_count;
                            phase<=DELAY;ticks<=outer_gap-1'b1;
                        end else phase<=IDLE;
                    end else if(group_size!=0 && group_left==0) begin
                        group_left<=group_size;phase<=LOW;ticks<={32'b0,group_gap}-1'b1;
                    end else begin phase<=LOW; ticks<=period_ticks-width_ticks-1'b1; end
                end
                default: begin phase<=IDLE; asserted<=0; end
            endcase
        end
    end
endmodule
