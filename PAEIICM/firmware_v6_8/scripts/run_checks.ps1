param([string]$VivadoBin='C:\Xilinx\Vivado\2020.2\bin', [switch]$Build, [switch]$Standalone)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'common.ps1')
$out=Join-Path $root $(if($Build){'verification\implementation'}else{'verification\simulation'})
if (!$Build -and !$Standalone) { & (Join-Path $PSScriptRoot 'build_host_interop.ps1') -IfNeeded }
$stage=New-Paf8Stage 'PAF8_'
New-Item -ItemType Directory -Path $out -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $root 'rtl'),(Join-Path $root 'constraints'),(Join-Path $root 'sim'),(Join-Path $root 'scripts') -Destination $stage -Recurse
Write-Output "ASCII staging directory: $stage"
Push-Location $stage
try {
    if($Build) {
        & (Join-Path $VivadoBin 'vivado.bat') -mode batch -nojournal -source scripts/create_project.tcl -tclargs build
        if($LASTEXITCODE -ne 0 -or !(Test-Path release/paf8_v6_8.bit)){throw 'Vivado implementation failed'}
        $inputs=@{}
        Get-ChildItem rtl,constraints -File | ForEach-Object {
            $relative=$_.FullName.Substring($stage.Length+1).Replace('\','/')
            $inputs[$relative]=Get-Paf8Hash $_.FullName
        }
        foreach ($artifact in 'release/paf8_v6_8.bit','release/paf8_v6_8_routed.dcp') {
            $inputs[$artifact] = Get-Paf8Hash $artifact
        }
        $inputs | ConvertTo-Json | Set-Content -LiteralPath release/build_inputs.json -Encoding utf8
        Copy-Item -LiteralPath release -Destination $root -Recurse -Force
        Write-Output 'PAF8_IMPLEMENTATION_PASS'
    } else {
        $interop=Join-Path $root 'build\host_interop\Release\host_interop.exe'
        $cases=@('mux','aux','buzzer','core')
        if(!$Standalone) {
            $cases+=@('nested','sync','uart','laser_frequency_audit')
            & $interop export $stage
            if($LASTEXITCODE -ne 0){throw 'Host vector export failed'}
        }
        & (Join-Path $VivadoBin 'xvlog.bat') --sv rtl/paf8_uart.sv rtl/paf8_channel.sv rtl/paf8_motion.sv rtl/paf8_core.sv rtl/paf8_top.sv rtl/paf8_buzzer.sv rtl/paf8_mux.sv sim/tb_paf8_mux.sv sim/tb_paf8_aux.sv sim/tb_paf8_core.sv sim/tb_paf8_uart.sv sim/tb_paf8_nested.sv sim/tb_paf8_sync.sv sim/tb_paf8_buzzer.sv sim/tb_laser_frequency_audit.sv
        if($LASTEXITCODE -ne 0){throw 'SV compile failed'}
        foreach($test in $cases) {
            $top = "tb_paf8_$test"
            $marker = "PAF8_$($test.ToUpperInvariant())_PASS"
            if ($test -eq 'laser_frequency_audit') {
                $top = 'tb_laser_frequency_audit'
                $marker = 'LASER_RTL_AUDIT_PASS'
            }
            & (Join-Path $VivadoBin 'xelab.bat') $top -s "${test}_sim" -debug off -mt off -log "elaborate_$test.log"
            if($LASTEXITCODE -ne 0){throw "Elaboration failed: $test"}
            & (Join-Path $VivadoBin 'xsim.bat') "${test}_sim" -tclbatch scripts/run_sim.tcl -log "simulate_$test.log"
            if($LASTEXITCODE -ne 0 -or !(Select-String -LiteralPath "simulate_$test.log" -SimpleMatch -Pattern $marker -Quiet)){throw "Simulation failed: $test"}
        }
        if($Standalone){Write-Output 'PAF8_STANDALONE_PASS'; return}
        & $interop verify $stage | Tee-Object -FilePath host_interop.log
        if($LASTEXITCODE -ne 0){throw 'PAimage/RTL interop verification failed'}
        Write-Output 'PAF8_SIMULATION_PASS'
    }
} finally {
    Get-ChildItem -LiteralPath $stage -File | Where-Object { $_.Extension -in '.log','.hex','.jou','.csv' } | Copy-Item -Destination $out -Force
    if(Test-Path xsim.dir){ Copy-Item -LiteralPath xsim.dir -Destination $out -Recurse -Force }
    Set-Content -LiteralPath (Join-Path $out 'staging_directory.txt') -Value $stage
    Pop-Location
}
