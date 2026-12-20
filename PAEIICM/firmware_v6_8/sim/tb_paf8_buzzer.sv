`timescale 1ns/1ps
module tb_paf8_buzzer;
    reg clk=0;always #10 clk=~clk;
    reg alert_only=0;reg rst_n=0,laser_active=0;reg[2:0]event_code=0;wire beep;
    paf8_buzzer #(.TICKS_PER_MS(3)) dut(.*);
    integer cycle=0,rise=0,n=0,checks=0;
    integer widths[0:31],rises[0:31];reg previous=0;
    always @(posedge clk)begin
        cycle=cycle+1;#1;
        if(!rst_n)begin previous=0;n=0;end
        else begin
            if(beep&&!previous)begin rise=cycle;rises[n]=cycle;end
            if(!beep&&previous)begin widths[n]=cycle-rise;n=n+1;end
            previous=beep;
        end
    end
    task automatic check(input bit ok,input string label);
        checks=checks+1;if(!ok)$fatal(1,"Buzzer: %s, n=%0d",label,n);
    endtask
    task automatic reset;
        @(negedge clk);rst_n=0;alert_only=0;event_code=0;laser_active=0;repeat(3)@(negedge clk);
        rst_n=1;repeat(3)@(negedge clk);check(!beep,"reset/idle low");
    endtask
    task automatic notify(input reg[2:0]code);
        @(negedge clk);event_code=code;@(negedge clk);event_code=0;
    endtask
    task automatic drain;
        repeat(6500)@(negedge clk);check(!beep&&dut.phase==0&&dut.pending==0,"finite sound returns idle");
    endtask
    task automatic pattern(input reg[2:0]code,input integer count,input integer ms);
        reset();notify(code);drain();check(n==count,"correct beep count");
        for(integer i=0;i<n;i=i+1)check(widths[i]==3*ms,"exact beep duration");
    endtask
    task automatic alarm(input reg[2:0]code,input integer count,input bit switching);
        reset();
        if(switching)begin notify(1);repeat(8)@(negedge clk);check(beep,"READY sounding");end
        alert_only=1;event_code=code;@(negedge clk);event_code=0;
        drain();check(n==count+switching,"alarm count including interrupted prefix");
        for(integer i=switching;i<n;i=i+1)check(widths[i]==90,"full alarm width");
    endtask
    task automatic cancel_normal(input integer phase);
        reset();notify(1);notify(2);
        while(dut.phase!=phase)@(negedge clk);
        alert_only=1;@(negedge clk);
        check(!beep && dut.phase==0 && dut.remaining==0 && dut.pending==0,"cancel active normal");
        alert_only=0;drain();check(n==(phase==3?2:1),"no residual sound");
    endtask
    initial begin
        reset();alert_only=1;notify(1);notify(2);notify(3);laser_active=1;
        repeat(18500)@(negedge clk);
        check(n==0 && !beep && !dut.laser_due && dut.laser_ticks==0,"alert only silence");
        alert_only=0;repeat(5999)@(negedge clk);check(n==0 && !beep,"no reminder replay");
        laser_active=0;drain();check(n==0,"no queued normal replay");
        alarm(4,2,0);alarm(5,3,0);alarm(4,2,1);alarm(5,3,1);
        cancel_normal(1);cancel_normal(2);cancel_normal(3);
        reset();notify(2);notify(1);
        while(dut.phase!=0)@(negedge clk);
        check(dut.pending[0],"READY pending at IDLE");
        alert_only=1;@(negedge clk);check(!beep && !dut.pending,"filter before chosen");
        alert_only=0;drain();check(n==1,"no READY replay");
        reset();laser_active=1;repeat(6000)@(negedge clk);
        check(dut.laser_due,"reminder due");alert_only=1;@(negedge clk);
        check(!beep && !dut.laser_due,"cancel due reminder");
        alert_only=0;repeat(6002)@(negedge clk);check(beep,"fresh reminder");
        alert_only=1;@(negedge clk);check(!beep,"cancel active reminder");
        pattern(1,2,30);pattern(2,1,30);pattern(3,3,30);pattern(4,2,30);pattern(5,3,30);
        reset();notify(0);notify(6);notify(7);drain();check(n==0,"invalid/zero events silent");
        reset();notify(1);repeat(5)@(negedge clk);notify(2);repeat(5)@(negedge clk);notify(3);drain();
        check(n==6,"rapid READY START DONE all preserved");
        check(widths[0]==90&&widths[1]==90&&widths[2]==90&&widths[3]==90&&widths[4]==90&&widths[5]==90,"lifecycle ordering");
        reset();notify(1);repeat(10)@(negedge clk);notify(2);notify(4);drain();
        check(n==3&&widths[0]<90&&widths[1]==90&&widths[2]==90,"STOP cancels old pending tones");
        reset();notify(2);repeat(10)@(negedge clk);notify(5);
        repeat(10)begin repeat(100)@(negedge clk);notify(5);end
        notify(4);drain();
        check(n==4&&widths[1]==90&&widths[2]==90&&widths[3]==90,"error priority and repeated errors cannot stretch tones");
        reset();notify(2);repeat(30)@(negedge clk);reset();drain();check(n==0,"reset immediately cancels sound");
        reset();laser_active=1;
        repeat(18500)@(negedge clk);
        check(n==3&&widths[0]==90&&widths[1]==90&&widths[2]==90,"laser reminder short pulse every two seconds");
        check(rises[1]-rises[0]==6000&&rises[2]-rises[1]==6000,"laser reminder cadence");
        laser_active=0;drain();check(n==3,"no reminders once laser is inactive");
        reset();laser_active=1;wait(beep);@(negedge clk);laser_active=0;
        @(negedge clk);check(!beep,"laser end cuts reminder off immediately");drain();
        reset();laser_active=1;notify(1);notify(2);repeat(12500)@(negedge clk);laser_active=0;
        drain();check(n==5&&widths[0]==90&&widths[1]==90&&widths[2]==90&&widths[3]==90&&widths[4]==90,"status tones and periodic reminder coexist");
        $display("PAF8_BUZZER_PASS checks=%0d",checks);$finish;
    end
    initial begin #10000000;$fatal(1,"Buzzer timeout");end
endmodule
