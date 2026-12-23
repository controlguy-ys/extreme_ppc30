param(
    [string]$OutDir = (Join-Path ([System.IO.Path]::GetTempPath()) "ppc30_bare_os_build")
)
$ErrorActionPreference = "Stop"

$GccBin = "C:\Program Files (x86)\BRAutomation\AS6\AS\gnuinst\V11.3.0\6.3\bin"
$Gcc = Join-Path $GccBin "arm-eabi-gcc.exe"
$ObjCopy = Join-Path $GccBin "arm-eabi-objcopy.exe"
$ObjDump = Join-Path $GccBin "arm-eabi-objdump.exe"
$Nm = Join-Path $GccBin "arm-eabi-nm.exe"

$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$HeaderOut = Join-Path $Here "..\ExtremePPC30\Logical\PrgBare\BareOsImage.h"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$Elf = Join-Path $OutDir "bare_os.elf"
$Bin = Join-Path $OutDir "bare_os.bin"
$StartObj = Join-Path $OutDir "start.o"
$MainObj = Join-Path $OutDir "main.o"

& $Gcc -mcpu=cortex-a8 -marm -mfpu=neon -mfloat-abi=hard -ffreestanding -nostdlib -O2 -Wall -Wextra -c (Join-Path $Here "start.S") -o $StartObj
if ($LASTEXITCODE -ne 0) { throw "start.S compile failed" }

& $Gcc -mcpu=cortex-a8 -marm -mfpu=neon -mfloat-abi=hard -ffreestanding -nostdlib -fno-builtin -O2 -Wall -Wextra -c (Join-Path $Here "main.c") -o $MainObj
if ($LASTEXITCODE -ne 0) { throw "main.c compile failed" }

$Linker = Join-Path $Here "linker.ld"
& $Gcc -mcpu=cortex-a8 -marm -mfpu=neon -mfloat-abi=hard -nostdlib "-Wl,-T,$Linker" "-Wl,--gc-sections" $StartObj $MainObj -lgcc -o $Elf
if ($LASTEXITCODE -ne 0) { throw "link failed" }

& $ObjCopy -O binary $Elf $Bin
if ($LASTEXITCODE -ne 0) { throw "objcopy failed" }

$Bytes = [System.IO.File]::ReadAllBytes($Bin)
Write-Host ("bare_os.bin size: {0} bytes" -f $Bytes.Length)
if ($Bytes.Length -gt 32768) { throw "bare_os.bin exceeds 32768 bytes!" }

Write-Host "=== Symbols ==="
& $Nm -n $Elf
Write-Host "=== First 16 vector/start instructions ==="
& $ObjDump -d --start-address=0x8E000000 --stop-address=0x8E000060 $Elf

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("#ifndef BARE_OS_IMAGE_H")
[void]$sb.AppendLine("#define BARE_OS_IMAGE_H")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("#define BARE_OS_BIN_SIZE $($Bytes.Length)UL")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("static const unsigned char g_bare_os_bin[BARE_OS_BIN_SIZE] = {")
for ($i = 0; $i -lt $Bytes.Length; $i += 16) {
    $end = [Math]::Min($i + 16, $Bytes.Length)
    $parts = @()
    for ($j = $i; $j -lt $end; $j++) {
        $parts += ("0x{0:X2}" -f $Bytes[$j])
    }
    $line = "`t" + ($parts -join ", ")
    if ($end -lt $Bytes.Length) { $line += "," }
    [void]$sb.AppendLine($line)
}
[void]$sb.AppendLine("};")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("#endif")
[System.IO.File]::WriteAllText($HeaderOut, $sb.ToString(), [System.Text.Encoding]::ASCII)
Write-Host "Generated $HeaderOut"
