# Rebuilds the recomp: function list -> N64Recomp -> clang++ -> recomp\sams64.exe
# Run from anywhere:  powershell -ExecutionPolicy Bypass -File tools\build_recomp.ps1
#   -Ghidra   also rerun Ghidra's function discovery (slow, about a minute)
#   -Fast     only recompile the hand-written runtime and relink (the translated game code is reused)
#   -Opt O2   optimisation level (default O1)
#   -Cores    runtime subfolders to include (default: iomcu = I/O board MCU, audiocpu = sound CPU,
#             frontend = window, Direct3D 11, pause menu, settings)
param([switch]$Ghidra, [switch]$Fast, [string]$Opt = 'O1', [string[]]$Cores = @('iomcu', 'audiocpu', 'frontend'))
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$rt = "$root\recomp\runtime"

# The program images (work\sams64_program_be.bin, work\sams64_ram_80000000.bin) from the ROM set.
if (-not (Test-Path "$root\work\sams64_ram_80000000.bin")) {
    python -I "$root\tools\build_image.py" "$root\roms" "$root\work"
    if ($LASTEXITCODE) { throw "building the program image failed" }
}
if (-not (Test-Path "$root\work\bios_9fc00000.bin")) { Copy-Item "$root\roms\hng64\brom1.bin" "$root\work\bios_9fc00000.bin" }

if ($Ghidra) {
    # "_" separates the code ranges because cmd splits arguments at commas. Keep in step with tools\sections.py.
    & "$root\third_party\ghidra_12.2_PUBLIC\support\analyzeHeadless.bat" "$root\work\ghidra" sams64 -overwrite `
        -import "$root\work\sams64_ram_80000000.bin" -loader BinaryLoader -loader-baseAddr 0x80000000 `
        -processor "MIPS:BE:64:64-32addr" -scriptPath "$root\tools\ghidra_scripts" `
        -postScript SeedAndExport.java "$root\tools\data\functions_game.txt" "$root\tools\extra_functions.txt" `
        "80000A98:80000D00_80001000:800012E0_800C0000:8015EB00" | Out-Null
    & "$root\third_party\ghidra_12.2_PUBLIC\support\analyzeHeadless.bat" "$root\work\ghidra" sams64 -overwrite `
        -import "$root\work\bios_9fc00000.bin" -loader BinaryLoader -loader-baseAddr 0x9FC00000 `
        -processor "MIPS:BE:64:64-32addr" -scriptPath "$root\tools\ghidra_scripts" `
        -postScript SeedAndExport.java "$root\tools\data\functions_bios.txt" "$root\tools\bios_seeds.txt" | Out-Null
}

Push-Location "$root\recomp"
try {
    # -I would hide tools\ from Python's import path, so these two run without it.
    if (-not $Fast) {
    python "$root\tools\make_symbols.py" sams64.syms.toml
    python "$root\tools\find_kernel_funcs.py" sams64.syms.toml kernel_funcs.txt
    if ($LASTEXITCODE) { throw "kernel function check failed" }
    python -I "$root\tools\make_func_table.py" sams64.syms.toml "$rt\func_table.cpp"
    python -I "$root\tools\make_recomp_header.py" "$root\third_party\N64Recomp\include\recomp.h" "$rt\recomp_mem_section.txt" "$rt\recomp.h"
    if ($LASTEXITCODE) { throw "recomp.h generation failed" }
    # Run through cmd so warnings on stderr are logged rather than treated as PowerShell errors.
    cmd /c "`"$root\third_party\N64Recomp\build\N64Recomp.exe`" sams64.toml > recomp_log.txt 2>&1"
    if ($LASTEXITCODE) { Get-Content recomp_log.txt -Tail 20; throw "N64Recomp failed, see recomp\recomp_log.txt" }
    Get-Content recomp_log.txt | Select-String '\[Warn\]|Error' | ForEach-Object { "  recomp: $($_.Line)" }
    python -I "$root\tools\fix_generated.py" generated
    }

    New-Item -ItemType Directory -Force build_obj | Out-Null
    # Runtime: top-level files plus the subfolders listed in $Cores
    # (iomcu = I/O board MCU, audiocpu = sound CPU, frontend = PC front end).
    $files = @(Get-ChildItem generated -Filter funcs_*.c) + @(Get-ChildItem $rt -Filter *.cpp)
    foreach ($sub in $Cores) { if (Test-Path "$rt\$sub") { $files += @(Get-ChildItem "$rt\$sub" -Filter *.cpp) } }
    # Object names include the subfolder so files with the same name don't collide.
    $objOf = { param($f) "$root\recomp\build_obj\" + (($f.FullName.Substring("$root\recomp\".Length)) -replace '[\\/]', '_' -replace '\.[^.]+$', '.o') }
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $todo = $files
    if ($Fast) { $todo = $files | Where-Object { $_.FullName -like "$rt\*" -and $_.Name -ne 'func_table.cpp' } }
    $jobs = $todo | ForEach-Object {
        Start-Job -ScriptBlock {
            param($p, $o, $rt, $gen, $opt)
            if ($p -like "$rt\*") { $opt = 'O2' }   # the hand-written runtime (renderer) is always optimised
            $r = & clang++ -x c++ -std=c++20 "-$opt" -w -I $rt -I $gen -c $p -o $o 2>&1 | ForEach-Object { "$_" }
            [pscustomobject]@{ File = (Split-Path $p -Leaf); Exit = $LASTEXITCODE; Err = (($r | Select-Object -First 12) -join "`n") }
        } -ArgumentList $_.FullName, (& $objOf $_), $rt, "$root\recomp\generated", $Opt
    }
    $res = $jobs | Wait-Job | Receive-Job; $jobs | Remove-Job
    $bad = $res | Where-Object Exit -ne 0
    if ($bad) { $bad | Format-List File, Err; throw "$($bad.Count) file(s) failed to compile" }
    "compiled $($res.Count) files in $([int]$sw.Elapsed.TotalSeconds)s"

    $objs = $files | ForEach-Object { & $objOf $_ }
    # d3d11/dxgi: presentation; ole32: menu art (WIC). The shader compiler (d3dcompiler_47.dll) is loaded at run time.
    # --disable-dynamicbase: the program loads at the same address every run, so save state files work in the next (runtime/savefile.cpp).
    & clang++ $objs -o sams64.exe -luser32 -lgdi32 -lwinmm -ld3d11 -ldxgi -lole32 -lws2_32 -lshell32 -ladvapi32 "-Wl,--disable-dynamicbase"
    if ($LASTEXITCODE) { throw "link failed" }
    "built recomp\sams64.exe"
} finally { Pop-Location }
