# gen-import-lib.ps1
#
# 从 OBS 安装目录的 obs.dll 反生成导入库 obs.lib。
#
# 为什么需要：OBS 安装包只分发 DLL 和 PDB，不含 .lib 和头文件（已实测确认）。
# 本脚本用 dumpbin 读取 obs.dll 的导出表，写成 .def，再用 lib.exe 生成导入库。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/gen-import-lib.ps1 `
#       -ObsDll "D:\...\OBS Studio\bin\64bit\obs.dll" -OutLib "build\import\obs.lib"

param(
    [Parameter(Mandatory = $true)][string]$ObsDll,
    [Parameter(Mandatory = $true)][string]$OutLib,
    [string]$Dumpbin,
    [string]$LibExe
)

$ErrorActionPreference = 'Stop'

if (-not (Test-Path $ObsDll)) { throw "找不到 obs.dll: $ObsDll" }

# ---------- 定位 dumpbin / lib（未显式指定时走 vswhere）----------
function Find-VSTools {
    $vswhere = "C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw "找不到 vswhere.exe，请安装 Visual Studio 或手动指定 -Dumpbin/-LibExe" }

    $instPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $instPath) { throw "vswhere 未找到含 C++ 工具集的 VS 实例" }

    $dump = Get-ChildItem "$instPath\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe" -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
    $lib  = Get-ChildItem "$instPath\VC\Tools\MSVC\*\bin\Hostx64\x64\lib.exe" -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
    if (-not $dump) { throw "未找到 dumpbin.exe" }
    if (-not $lib)  { throw "未找到 lib.exe" }
    return @{ Dumpbin = $dump.FullName; Lib = $lib.FullName }
}

if (-not $Dumpbin -or -not $LibExe) {
    $tools = Find-VSTools
    if (-not $Dumpbin) { $Dumpbin = $tools.Dumpbin }
    if (-not $LibExe)  { $LibExe  = $tools.Lib }
}

Write-Host "[gen-import-lib] dumpbin : $Dumpbin"
Write-Host "[gen-import-lib] lib     : $LibExe"
Write-Host "[gen-import-lib] obs.dll : $ObsDll"

# ---------- 读取导出表 ----------
$raw = & $Dumpbin /exports $ObsDll 2>&1
if ($LASTEXITCODE -ne 0) { throw "dumpbin 执行失败（退出码 $LASTEXITCODE）" }

# 典型输出行： "          1    0 00001000 obs_register_source_s"
# 也可能是： "          1    0 00080690 some_func = some_func"（dumpbin 的转发/别名显示）
# 因此只取 RVA 之后的第一个标识符，不做行尾锚定。
$names = New-Object System.Collections.Generic.List[string]
foreach ($line in $raw) {
    if ($line -match '^\s+\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+([A-Za-z_][A-Za-z0-9_]*)') {
        $names.Add($Matches[1])
    }
}

if ($names.Count -eq 0) { throw "未从 $ObsDll 解析到任何导出符号，dumpbin 输出格式可能已变，请检查" }
Write-Host "[gen-import-lib] 解析到导出符号 $($names.Count) 个"

# ---------- 写 .def ----------
$defPath = [System.IO.Path]::ChangeExtension($OutLib, '.def')
$outDir  = Split-Path -Parent $OutLib
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Force -Path $outDir | Out-Null }

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("LIBRARY obs.dll")
[void]$sb.AppendLine("EXPORTS")
foreach ($n in ($names | Sort-Object -Unique)) { [void]$sb.AppendLine("    $n") }
Set-Content -Path $defPath -Value $sb.ToString() -Encoding ASCII

# ---------- 生成导入库 ----------
if (Test-Path $OutLib) { Remove-Item $OutLib -Force }
& $LibExe /nologo /def:$defPath /machine:x64 /out:$OutLib | Out-Null
if ($LASTEXITCODE -ne 0) { throw "lib.exe 生成导入库失败（退出码 $LASTEXITCODE）" }
if (-not (Test-Path $OutLib)) { throw "导入库未生成: $OutLib" }

$size = [math]::Round((Get-Item $OutLib).Length / 1KB, 1)
Write-Host "[gen-import-lib] 完成: $OutLib ($size KB)"
