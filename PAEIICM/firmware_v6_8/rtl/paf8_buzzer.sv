`timescale 1ns/1ps
// Active-high on-board ACTIVE buzzer: gate DC, do not generate an audio PWM.
// Normal notifications coalesce by type and play in lifecycle order. This
// preserves CONFIG confirmation when START follows a few UART frames later.
// STOP/error preempt stale lifecycle tones; error has the highest priority.
module paf8_buzzer #(parameter integer TICKS_PER_MS=50000)(
    input wire clk, rst_n, laser_active, alert_only,
    input wire [2:0] event_code,
    output reg beep
);
    localparam READY=1, STARTED=2, FINISHED=3, STOPPED=4, ERROR=5, LASER=6;
    localparam IDLE=0, SOUND=1, GAP=2, SEPARATE=3;
    reg [1:0] phase;
    reg [2:0] active_event;
    reg [4:0] pending;
    reg [4:0] requests;
    reg [2:0] chosen;
    reg [1:0] remaining;
    reg [31:0] ticks, on_ticks;
    localparam integer SHORT_TICKS=30*TICKS_PER_MS;
    localparam integer LONG_TICKS=30*TICKS_PER_MS;
    localparam integer GAP_TICKS=120*TICKS_PER_MS;
    localparam integer SEPARATE_TICKS=250*TICKS_PER_MS;
    localparam integer REMINDER_TICKS=2000*TICKS_PER_MS;
    reg [31:0] laser_ticks;
    reg laser_due;
    wire is_alert_code = event_code==STOPPED || event_code==ERROR;
    wire is_normal_active = active_event==READY || active_event==STARTED ||
                            active_event==FINISHED || active_event==LASER;
    always @(posedge clk or negedge rst_n)begin
        if(!rst_n)begin laser_ticks<=0;laser_due<=0;end
        else if(!laser_active || alert_only)begin laser_ticks<=0;laser_due<=0;end
        else begin
            if(phase==IDLE && chosen==0 && laser_due)laser_due<=0;
            if(laser_ticks==REMINDER_TICKS-1)begin laser_ticks<=0;laser_due<=1;end
            else laser_ticks<=laser_ticks+1'b1;
        end
    end
    always @* begin
        requests=alert_only ? (pending & 5'b11000) : pending;
        if(event_code>=READY && event_code<=ERROR && (!alert_only || is_alert_code))
            requests[event_code-1'b1]=1'b1;
        chosen=0;
        if(requests[4])chosen=ERROR;
        else if(requests[3])chosen=STOPPED;
        else if(requests[0])chosen=READY;
        else if(requests[1])chosen=STARTED;
        else if(requests[2])chosen=FINISHED;
    end
    always @(posedge clk or negedge rst_n) begin
        if(!rst_n)begin
            beep<=0;phase<=IDLE;pending<=0;active_event<=0;
            ticks<=0;on_ticks<=0;remaining<=0;
        end else begin
            pending<=requests;
            // Repeated error traffic does not restart/extend an active alert.
            if(active_event==ERROR && (event_code==ERROR || event_code==STOPPED))pending<=requests & pending & 5'b10000;
            if((event_code==ERROR && active_event!=ERROR) ||
               (event_code==STOPPED && active_event!=ERROR && active_event!=STOPPED))begin
                beep<=0;phase<=SEPARATE;ticks<=SEPARATE_TICKS-1;
                pending<=event_code==ERROR?5'b10000:5'b01000;
                active_event<=event_code;
            end else if((active_event==LASER && !laser_active) || (alert_only && is_normal_active))begin
                beep<=0;phase<=IDLE;active_event<=0;remaining<=0;ticks<=0;
            end else case(phase)
                IDLE:begin
                    beep<=0;active_event<=0;
                    if(chosen!=0)begin
                        active_event<=chosen;phase<=SOUND;beep<=1;
                        pending<=requests & ~(5'b00001<<(chosen-1'b1));
                        on_ticks<=(chosen==READY || chosen==FINISHED)?SHORT_TICKS:LONG_TICKS;
                        ticks<=((chosen==READY || chosen==FINISHED)?SHORT_TICKS:LONG_TICKS)-1;
                        case(chosen)
                            READY,STOPPED:remaining<=1;
                            FINISHED,ERROR:remaining<=2;
                            default:remaining<=0;
                        endcase
                    end else if(laser_active && laser_due && !alert_only)begin
                        active_event<=LASER;phase<=SOUND;beep<=1;
                        on_ticks<=SHORT_TICKS;ticks<=SHORT_TICKS-1;remaining<=0;
                    end
                end
                SOUND:if(ticks!=0)ticks<=ticks-1'b1;
                      else begin beep<=0;
                          if(remaining!=0)begin phase<=GAP;ticks<=GAP_TICKS-1;end
                          else begin phase<=SEPARATE;ticks<=SEPARATE_TICKS-1;end
                      end
                GAP:if(ticks!=0)ticks<=ticks-1'b1;
                    else begin phase<=SOUND;beep<=1;remaining<=remaining-1'b1;ticks<=on_ticks-1;end
                SEPARATE:if(ticks!=0)ticks<=ticks-1'b1;
                         else begin phase<=IDLE;active_event<=0;end
                default:begin phase<=IDLE;beep<=0;pending<=0;end
            endcase
        end
    end
endmodule
