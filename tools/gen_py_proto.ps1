# 使用 vcpkg 安装的 protoc 为 Python 联调客户端生成 battle_pb2.py
$ErrorActionPreference = "Stop"

$RootDir = Split-Path -Parent $PSScriptRoot
$Protoc = Join-Path $RootDir "build\windows\vcpkg_installed\x64-windows\tools\protobuf\protoc.exe"
if (-not (Test-Path $Protoc)) {
    throw "protoc.exe not found at $Protoc. Please run 'cmake --preset windows' first."
}

$OutDir = Join-Path $PSScriptRoot "gen"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

& $Protoc "--python_out=$OutDir" "-I" (Join-Path $RootDir "proto") (Join-Path $RootDir "proto\battle.proto")
if ($LASTEXITCODE -ne 0) {
    throw "protoc failed with exit code $LASTEXITCODE"
}

Write-Host "[OK] Generated $OutDir\battle_pb2.py"
