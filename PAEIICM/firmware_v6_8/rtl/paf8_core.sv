`timescale 1ns/1ps
module paf8_core #(parameter integer FRAME_TIMEOUT=2500000)(
    input wire clk, rst_n,
    input wire rx_valid, input wire [7:0] rx_data, input wire rx_error,
    output wire tx_valid, output wire [7:0] tx_data, input wire tx_ready,
    output wire [7:0] pulse_out, output wire [2:0] motor_dir,
    output wire [2:0] switch_addr,
    output reg [2:0] state, output wire quiescent,
    output reg [2:0] notice_event,
    output reg buzzer_alert_only,
    output wire laser_active
);
    localparam IDLE=0, ARMED=1, RUNNING=2, DONE=3, FAULT=4;
    localparam HEADER=0, COMMAND=1, LENGTH=2, PAYLOAD=3, CHECKSUM=4;
    reg [2:0] parser;
    reg [7:0] command, length, received, checksum;
    reg [31:0] silence;
    reg [7:0] payload [0:250];
    reg packet_valid, packet_error;
    reg [7:0] packet_error_code;

    // Never apply a partial or damaged packet. Oversized packets are consumed
    // without indexing outside the buffer. A quiet gap resets framing.
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            parser<=HEADER; command<=0; length<=0; received<=0; checksum<=0;
            silence<=0; packet_valid<=0; packet_error<=0; packet_error_code<=0;
        end else begin
            packet_valid<=0; packet_error<=0;
            if (rx_error) begin
                parser<=HEADER; silence<=0;
                packet_error<=1; packet_error_code<=7;
            end else if (rx_valid) begin
                silence<=0;
                case (parser)
                    HEADER: if (rx_data==8'h55) begin parser<=COMMAND; checksum<=8'h55; end
                    COMMAND: begin command<=rx_data; checksum<=checksum+rx_data; parser<=LENGTH; end
                    LENGTH: begin
                        length<=rx_data; received<=0; checksum<=checksum+rx_data;
                        parser<=(rx_data==0) ? CHECKSUM : PAYLOAD;
                    end
                    PAYLOAD: begin
                        if (received<251) payload[received]<=rx_data;
                        checksum<=checksum+rx_data; received<=received+1'b1;
                        if (received==length-1'b1) parser<=CHECKSUM;
                    end
                    CHECKSUM: begin
                        parser<=HEADER;
                        if (rx_data==checksum) packet_valid<=1;
                        else begin packet_error<=1; packet_error_code<=1; end
                    end
                    default: parser<=HEADER;
                endcase
            end else if (parser!=HEADER) begin
                if (silence==FRAME_TIMEOUT-1) begin
                    parser<=HEADER; silence<=0; packet_error<=1; packet_error_code<=8;
                end else silence<=silence+1'b1;
            end
        end
    end

    reg [7:0] enable_mask, active_low;
    reg [31:0] period [0:7], width [0:7], count [0:7];
    wire [31:0] candidate_period [0:7], candidate_width [0:7];
    wire [31:0] candidate_count [0:7];
    reg [63:0] delay [0:7],inner_gap [0:7],outer_gap [0:7];
    reg [31:0] inner_count [0:7],outer_count [0:7];
    wire [63:0] candidate_delay [0:7],candidate_inner_gap [0:7],candidate_outer_gap [0:7];
    wire [31:0] candidate_inner [0:7],candidate_outer [0:7];
    wire [7:0] channel_valid, channel_busy, asserted, pulse_rise;
    wire mux_busy;
    wire [31:0] emitted [0:7];
    wire [31:0] candidate_id={payload[(3)+3],payload[(3)+2],payload[(3)+1],payload[(3)+0]}, candidate_setup={payload[(7)+3],payload[(7)+2],payload[(7)+1],payload[(7)+0]};
    wire start_fire, stop_fire,config_fire;
    reg [31:0] run_id,dir_setup;
    reg [2:0] base_dir;
    reg motion_ready;
    // v4: completion remains busy through the last physical acquisition window,
    // even after every output pulse has fallen. STOP still cancels immediately.
    reg [63:0] run_end, completion_ticks;
    reg [31:0] scan_group_size,scan_group_gap;
    reg [31:0] motor_group_size[0:2],motor_group_gap[0:2];
    reg completion_busy;
    always @(posedge clk or negedge rst_n) begin
        if(!rst_n)begin completion_busy<=0;completion_ticks<=0;end
        else if(stop_fire || state==FAULT || config_fire)begin completion_busy<=0;completion_ticks<=0;end
        else if(start_fire)begin completion_busy<=run_end!=0;completion_ticks<=run_end-1'b1;end
        else if(completion_busy)begin
            if(completion_ticks==0)completion_busy<=0;
            else completion_ticks<=completion_ticks-1'b1;
        end
    end
    reg [7:0] return_axis,scan_axis;
    reg [63:0] return_delay,return_gap,return_window,scan_duration;
    reg [31:0] return_count,return_repeats;
    wire return_enabled=return_axis<3;
    wire return_asserted,return_busy,return_reversed,return_dir_busy,scan_reversed;
    wire [31:0] return_emitted;
    wire [7:0] physical_asserted=asserted | (return_asserted ? (8'b1<<return_axis) : 8'b0);
    // Decode each physical DIR directly, avoiding a barrel shifter on the
    // constrained output path. This preserves the exact scheduled edge.
    genvar d;
    generate for(d=0;d<3;d=d+1)begin: direction_outputs
        assign motor_dir[d]=base_dir[d] ^ (return_reversed && return_axis==d)
                                         ^ (scan_reversed && scan_axis==d);
    end endgenerate
    wire [31:0] return_period=period[return_axis[1:0]],return_width=width[return_axis[1:0]];
    paf8_channel #(.FINISH_PULSE_ON_STOP(1'b0)) return_engine(.hard_stop(1'b0),.clk(clk),.rst_n(rst_n),.start(start_fire),.stop(stop_fire || state==FAULT),
      .enable(return_enabled),.period_ticks(return_period),.width_ticks(return_width),
      .delay_ticks(return_delay),.pulse_count(return_count),.inner_gap(64'd0),.outer_gap(return_gap),
      .group_size(motor_group_size[return_axis[1:0]]),.group_gap(motor_group_gap[return_axis[1:0]]),.inner_count(32'd1),.outer_count(return_repeats),.asserted(return_asserted),.busy(return_busy),.emitted(return_emitted));
    paf8_return_direction return_direction(.clear(config_fire),.clk(clk),.rst_n(rst_n),.start(start_fire),.stop(stop_fire || state==FAULT),
      .enable(return_enabled),.delay_ticks(return_delay-dir_setup),.width_ticks(return_window),
      .gap_ticks(return_gap-({32'b0,dir_setup}<<1)),.repeats(return_repeats),.reversed(return_reversed),.busy(return_dir_busy));
    paf8_scan_direction scan_direction(.clear(config_fire),.clk(clk),.rst_n(rst_n),.start(start_fire),.stop(stop_fire || state==FAULT),
      .enable(scan_axis<3 && enable_mask[scan_axis[1:0]]),.delay_ticks(delay[scan_axis[1:0]]-dir_setup),
      .inner_stride(scan_duration+inner_gap[scan_axis[1:0]]),.outer_stride(scan_duration+outer_gap[scan_axis[1:0]]),
      .inner_count(inner_count[scan_axis[1:0]]),.outer_count(outer_count[scan_axis[1:0]]),.reversed(scan_reversed));
    function [31:0] word32(input integer at);word32={payload[at+3],payload[at+2],payload[at+1],payload[at]};endfunction
    function [63:0] word64(input integer at);word64={word32(at+4),word32(at)};endfunction
    // Decode combinational validation directly: all payload bytes must be in
    // the sensitivity graph (global-memory reads inside functions can go stale).
    wire scan_none = (payload[37] == 8'd255);
    wire no_motor_motion_valid = scan_none && (length == 54) &&
        (payload[4] == 8'd255) && (enable_mask[2:0] == 3'b000);
    wire motor_motion_valid = !scan_none && payload[37]<3 && enable_mask[payload[37]] &&
      dir_setup!=0 && delay[payload[37]]>=dir_setup && {{payload[45],payload[44],payload[43],payload[42]},{payload[41],payload[40],payload[39],payload[38]}}!=0 &&
      (payload[4]==255 || (payload[4]<3 && payload[4]!=payload[37] &&
       {{payload[12],payload[11],payload[10],payload[9]},{payload[8],payload[7],payload[6],payload[5]}}>dir_setup && {payload[16],payload[15],payload[14],payload[13]}!=0 && {payload[20],payload[19],payload[18],payload[17]}!=0 &&
       period[payload[4]]>=2 && width[payload[4]]!=0 && width[payload[4]]<period[payload[4]] &&
       {{payload[36],payload[35],payload[34],payload[33]},{payload[32],payload[31],payload[30],payload[29]}}>({32'b0,dir_setup}<<1) && {{payload[28],payload[27],payload[26],payload[25]},{payload[24],payload[23],payload[22],payload[21]}}>({32'b0,dir_setup}<<1)));
    wire motion_valid = ({payload[3],payload[2],payload[1],payload[0]} == run_id) &&
        (no_motor_motion_valid || motor_motion_valid);
    genvar g;
    generate for (g=0;g<8;g=g+1) begin: channels
        assign candidate_period[g]={payload[(11+16*g)+3],payload[(11+16*g)+2],payload[(11+16*g)+1],payload[(11+16*g)+0]};
        assign candidate_width[g]={payload[(15+16*g)+3],payload[(15+16*g)+2],payload[(15+16*g)+1],payload[(15+16*g)+0]};
        if(g<3 || g==7) begin: repeated
            localparam E=139+28*((g==7)?3:g);
            assign candidate_delay[g]={payload[E+3],payload[E+2],payload[E+1],payload[E],payload[22+16*g],payload[21+16*g],payload[20+16*g],payload[19+16*g]};
            assign candidate_inner[g]={payload[E+7],payload[E+6],payload[E+5],payload[E+4]};
            assign candidate_inner_gap[g]={payload[E+15],payload[E+14],payload[E+13],payload[E+12],payload[E+11],payload[E+10],payload[E+9],payload[E+8]};
            assign candidate_outer[g]={payload[E+19],payload[E+18],payload[E+17],payload[E+16]};
            assign candidate_outer_gap[g]={payload[E+27],payload[E+26],payload[E+25],payload[E+24],payload[E+23],payload[E+22],payload[E+21],payload[E+20]};
        end else begin: single
            assign candidate_inner[g]=1;assign candidate_outer[g]=1;
            assign candidate_inner_gap[g]=0;assign candidate_outer_gap[g]=0;
            assign candidate_delay[g]={payload[(19+16*g)+3],payload[(19+16*g)+2],payload[(19+16*g)+1],payload[(19+16*g)+0]};
        end
        assign candidate_count[g]={payload[(23+16*g)+3],payload[(23+16*g)+2],payload[(23+16*g)+1],payload[(23+16*g)+0]};
        assign channel_valid[g]=!payload[0][g] ||
            (candidate_period[g]>=2 && candidate_width[g]!=0 &&
             candidate_inner[g]!=0 && candidate_outer[g]!=0 &&
             (candidate_inner[g]==1 || (candidate_inner_gap[g]!=0 && candidate_count[g]!=0)) &&
             (candidate_outer[g]==1 || (candidate_outer_gap[g]!=0 && candidate_count[g]!=0)) &&
             candidate_width[g]<candidate_period[g] &&
             (g>=3 || candidate_delay[g]>=candidate_setup));
        wire [31:0] lane_group_size,lane_group_gap;
        if(g<3)begin
            assign lane_group_size=motor_group_size[g];assign lane_group_gap=motor_group_gap[g];
        end else begin assign lane_group_size=0;assign lane_group_gap=0;end
        paf8_channel #(.FINISH_PULSE_ON_STOP(g==7)) engine(
            .clk(clk),.rst_n(rst_n),.start(start_fire),.stop(stop_fire),.hard_stop(state==FAULT),
            .group_size(lane_group_size),.group_gap(lane_group_gap),
            .enable(enable_mask[g]),.period_ticks(period[g]),.width_ticks(width[g]),
            .delay_ticks(delay[g]),.pulse_count(count[g]),
            .inner_gap(inner_gap[g]),.outer_gap(outer_gap[g]),.inner_count(inner_count[g]),.outer_count(outer_count[g]),
            .asserted(asserted[g]),.busy(channel_busy[g]),.rising(pulse_rise[g]),.emitted(emitted[g])
        );
    end endgenerate
    assign pulse_out=physical_asserted ^ active_low;
    // Includes pulse-low gaps, initial phase delay and Q tails. This indicates
    // commanded laser activity, not optical power (there is no light sensor).
    assign laser_active=(state==RUNNING) && (|channel_busy[6:3]);
    assign quiescent=(state!=RUNNING) && !(|channel_busy) && !return_busy && !return_dir_busy && !completion_busy && !mux_busy;
    wire config_valid=(payload[0]!=0) && (payload[1]<8) && (candidate_id!=0) &&
        (&channel_valid) &&
        (!payload[0][4] || (payload[0][3])) &&
        (!payload[0][6] || (payload[0][5]));

    reg response_busy, response_build;
    reg [5:0] checksum_index;
    reg [7:0] response [0:42];
    reg [5:0] response_index, response_size;
    assign tx_valid=response_busy && !response_build;
    assign tx_data=response[response_index];
    wire accept=packet_valid && !response_busy;
    assign config_fire=accept && command==8'h21 && length==251 &&
                     quiescent && state!=FAULT && config_valid;
    wire [63:0] candidate_run_end={payload[53],payload[52],payload[51],payload[50],payload[49],payload[48],payload[47],payload[46]};
    wire [31:0] candidate_group_size={payload[57],payload[56],payload[55],payload[54]};
    wire [31:0] candidate_group_gap={payload[61],payload[60],payload[59],payload[58]};
    wire completion_valid=length==46 || ((length==54 || length==62 || length==78) && candidate_run_end!=0 && !candidate_run_end[63]);
    wire grouping_valid=(length!=62 || (candidate_group_size!=0 && candidate_group_gap!=0)) &&
        (length!=78 || ({payload[57],payload[56],payload[55],payload[54]}!=0 && {payload[61],payload[60],payload[59],payload[58]}!=0 && {payload[65],payload[64],payload[63],payload[62]}!=0 && {payload[69],payload[68],payload[67],payload[66]}!=0 && {payload[73],payload[72],payload[71],payload[70]}!=0 && {payload[77],payload[76],payload[75],payload[74]}!=0));
    // AUX is optional for legacy clients; CONFIG resets it to disabled.
    // New clients send AUX before MOTION, which seals all settings for START.
    reg mux_enable, mux_laser_clock;
    reg [31:0] mux_slot, mux_first;
    reg [63:0] mux_reference_delay;
    wire [31:0] candidate_hold={payload[12],payload[11],payload[10],payload[9]};
    wire [31:0] candidate_mux_delay={payload[8],payload[7],payload[6],payload[5]};
    wire [32:0] candidate_first={1'b0,candidate_mux_delay}+{1'b0,candidate_hold};
    // Mode 1 preserves v6.2/v6.3 (S+H per address). Mode 3 uses D once.
    wire laser_origin_mode=payload[4]==5;
    wire origin_mode=payload[4]==3 || laser_origin_mode;
    wire [31:0] candidate_daq_phase={payload[16],payload[15],payload[14],payload[13]};
    wire aux_length_valid=laser_origin_mode ? length==17 : length==13;
    wire [35:0] candidate_total=origin_mode ?
        {4'b0,candidate_mux_delay}+({4'b0,candidate_hold}<<3) : ({3'b0,candidate_first}<<3);
    wire aux_valid=({payload[3],payload[2],payload[1],payload[0]}==run_id) &&
        (payload[4]==0 || payload[4]==1 || origin_mode) &&
        (!laser_origin_mode || (enable_mask[7] && count[7]!=0 &&
            {32'b0,candidate_daq_phase}<=delay[7] &&
            {1'b0,candidate_daq_phase}+{1'b0,width[7]}<={1'b0,period[7]})) &&
        (!payload[4][0] || (candidate_hold!=0 && !candidate_first[32] &&
            (!enable_mask[7] || candidate_total<={4'b0,period[7]})));
    wire buzzer_fire=accept && command==8'h27 && length==1 && payload[0]<=1;
    always @(posedge clk or negedge rst_n) begin
        if(!rst_n) buzzer_alert_only<=0;
        else if(buzzer_fire) buzzer_alert_only<=payload[0][0];
    end
    wire aux_fire=accept && command==8'h26 && aux_length_valid && state==ARMED && !motion_ready && aux_valid;
    always @(posedge clk or negedge rst_n)begin
        if(!rst_n)begin mux_enable<=0;mux_slot<=1;mux_first<=1;mux_laser_clock<=0;mux_reference_delay<=0;end
        else if(config_fire)begin mux_enable<=0;mux_slot<=1;mux_first<=1;mux_laser_clock<=0;mux_reference_delay<=0;end
        else if(aux_fire)begin
            mux_enable<=payload[4][0];mux_first<=candidate_first[31:0];
            mux_slot<=origin_mode?candidate_hold:candidate_first[31:0];
            mux_laser_clock<=laser_origin_mode;
            mux_reference_delay<=laser_origin_mode?delay[7]-{32'b0,candidate_daq_phase}:64'd0;
        end
    end
    // Mirror the finite DAQ schedule at the shared cycle origin. The phase
    // only shifts the internal reference, preserving all real DAQ edges.
    wire mux_reference_rise;
    paf8_channel #(.FINISH_PULSE_ON_STOP(1'b0)) mux_reference(.hard_stop(1'b0),.clk(clk),.rst_n(rst_n),.start(start_fire),.stop(stop_fire || state==FAULT || state==DONE),
        .enable(mux_enable && mux_laser_clock),.period_ticks(period[7]),.width_ticks(width[7]),.pulse_count(count[7]),
        .delay_ticks(mux_reference_delay),.inner_gap(inner_gap[7]),.outer_gap(outer_gap[7]),
        .inner_count(inner_count[7]),.outer_count(outer_count[7]),.group_size(32'd0),.group_gap(32'd0),
        .asserted(),.busy(),.rising(mux_reference_rise),.emitted());
    paf8_mux selector(.clk(clk),.rst_n(rst_n),.stop(stop_fire || state==FAULT || state==DONE),
        .clear(config_fire || aux_fire),.start(start_fire),.enable(mux_enable),
        .trigger(mux_laser_clock?mux_reference_rise:pulse_rise[7]),.first_ticks(mux_first),.slot_ticks(mux_slot),.address(switch_addr),.busy(mux_busy));
    wire motion_fire=accept && command==8'h25 && completion_valid && grouping_valid && state==ARMED && motion_valid;
    assign start_fire=accept && command==8'h22 && length==4 && state==ARMED && motion_ready && {payload[(0)+3],payload[(0)+2],payload[(0)+1],payload[(0)+0]}==run_id;
    // STOP takes effect even if a nonconforming sender pipelines it while a
    // response is busy. Its ACK may then be dropped; a retry is safe.
    assign stop_fire=packet_valid && command==8'h23 && length==0;
    integer i;
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state<=IDLE; enable_mask<=0; active_low<=0; base_dir<=0; run_id<=0;dir_setup<=0;motion_ready<=0;run_end<=0;scan_group_size<=0;scan_group_gap<=0;
            for(i=0;i<3;i=i+1)begin motor_group_size[i]<=0;motor_group_gap[i]<=0;end
            return_axis<=255;scan_axis<=0;return_delay<=0;return_gap<=0;return_window<=0;scan_duration<=0;return_count<=0;return_repeats<=1;
            for (i=0;i<8;i=i+1) begin period[i]<=0; width[i]<=0; delay[i]<=0; count[i]<=0; inner_gap[i]<=0;outer_gap[i]<=0;inner_count[i]<=1;outer_count[i]<=1; end
        end else if (stop_fire) state<=IDLE;
        else if (config_fire) begin
            state<=ARMED; enable_mask<=payload[0]; base_dir<=payload[1][2:0];dir_setup<=candidate_setup;motion_ready<=0;
            active_low<=payload[2]; run_id<=candidate_id;
            for (i=0;i<8;i=i+1) begin
                period[i]<=candidate_period[i]; width[i]<=candidate_width[i];
                delay[i]<=candidate_delay[i]; count[i]<=candidate_count[i];
                inner_gap[i]<=candidate_inner_gap[i];outer_gap[i]<=candidate_outer_gap[i];inner_count[i]<=candidate_inner[i];outer_count[i]<=candidate_outer[i];
            end
        end else if(motion_fire)begin
            run_end<=length>=54?word64(46):0;
            scan_group_size<=length==62?word32(54):0;scan_group_gap<=length==62?word32(58):0;
            for(i=0;i<3;i=i+1)begin
                motor_group_size[i]<=length==78?word32(54+8*i):((length==62&&payload[37]==i)?word32(54):0);
                motor_group_gap[i]<=length==78?word32(58+8*i):((length==62&&payload[37]==i)?word32(58):0);
            end
            motion_ready<=1;return_axis<=payload[4];return_delay<=word64(5);return_count<=word32(13);
            return_repeats<=word32(17);return_gap<=word64(21);return_window<=word64(29);
            scan_axis<=payload[37];scan_duration<=word64(38);
        end else if (start_fire) state<=RUNNING;
        else if (state==RUNNING && !(|channel_busy) && !return_busy && !return_dir_busy && !completion_busy && !mux_busy) state<=DONE;
        else if (state>FAULT) state<=FAULT;
    end

    // Form a complete, coherent reply snapshot before the UART transmits.
    // Blocking assignments here are intentional: checksum uses this snapshot.
    integer j, n;
    reg [7:0] sum, reason;
    reg rejected_event;
    reg [2:0] previous_state;
    // Observational only: never gates the pulse engines, UART ACK or START.
    // CONFIG alone is incomplete. Confirm only the first accepted MOTION.
    always @(posedge clk or negedge rst_n) begin
        if(!rst_n)begin notice_event<=0;previous_state<=IDLE;end
        else begin
            notice_event<=0;previous_state<=state;
            if(rejected_event || (state==FAULT && previous_state!=FAULT))notice_event<=5;
            else if(stop_fire && state==RUNNING)notice_event<=4;
            else if(start_fire)notice_event<=2;
            else if(motion_fire && !motion_ready)notice_event<=1;
            else if(state==DONE && previous_state==RUNNING)notice_event<=3;
        end
    end
    always @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            rejected_event<=0;
            response_busy<=0; response_build<=0; checksum_index<=0; response_index<=0; response_size<=0;
            for (j=0;j<43;j=j+1) response[j]=0;
            sum<=0; reason=0; n=0;
        end else begin
            rejected_event<=0;
            if (response_build) begin
                if (checksum_index==response_size-1'b1) begin
                    response[checksum_index]=sum; response_build<=0;
                end else begin
                    sum<=sum+response[checksum_index]; checksum_index<=checksum_index+1'b1;
                end
            end
            if (tx_valid && tx_ready) begin
                if (response_index==response_size-1'b1) begin response_busy<=0; response_index<=0; end
                else response_index<=response_index+1'b1;
            end
            if (!response_busy && (packet_valid || packet_error)) begin
                reason=0; n=1; response[0]=8'h55; response[1]=8'hA0; response[3]=command;
                if (packet_error) reason=packet_error_code;
                else case (command)
                    8'h20: if (length!=0) reason=2;
                    else begin
                        n=14; response[1]=8'hB8;
                        response[3]="P"; response[4]="A"; response[5]="F"; response[6]="8";
                        response[7]=6; response[8]=8;
                        response[9]=8'h80; response[10]=8'hF0; response[11]=8'hFA; response[12]=8'h02;
                        response[13]=1; response[14]=8; response[15]=3; response[16]=255;
                    end
                    8'h21: if (length!=251) reason=2;
                        else if (!quiescent || state==FAULT) reason=4;
                        else if (!config_valid) reason=5;
                    8'h22: if (length!=4) reason=2;
                        else if (state!=ARMED || !motion_ready) reason=4;
                        else if ({payload[(0)+3],payload[(0)+2],payload[(0)+1],payload[(0)+0]}!=run_id) reason=6;
                    8'h25: if(length!=46 && length!=54 && length!=62 && length!=78)reason=2; else if(state!=ARMED)reason=4;else if(!motion_valid || !completion_valid || !grouping_valid)reason=5;
                    8'h26: if(!aux_length_valid)reason=2; else if(state!=ARMED || motion_ready)reason=4; else if(!aux_valid)reason=5;
                    8'h27: if(length!=1) reason=2;
                        else if(payload[0]>1) reason=5;
                    8'h23: if (length!=0) reason=2;
                    8'h24: if (length!=0) reason=2;
                    else begin
                        n=39; response[1]=8'hB9;
                        response[3]={5'b0,state}; response[4]=(state==FAULT) ? 8'd1 : 8'd0;
                        response[5]={7'b0,quiescent};
                        for (j=0;j<4;j=j+1) response[6+j]=run_id>>(8*j);
                        for (j=0;j<32;j=j+1) response[10+j]=(emitted[j/4]+(return_axis==j/4?return_emitted:0))>>(8*(j%4));
                    end
                    default: reason=3;
                endcase
                if (reason!=0) begin response[1]=8'hAF; n=2; response[3]=command; response[4]=reason; rejected_event<=1; end
                response[2]=n; sum<=0; checksum_index<=0; response_build<=1;
                response_size<=n+4; response_index<=0; response_busy<=1;
            end
        end
    end
endmodule
