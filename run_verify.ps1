# ==============================================================================
# RV32IM 어셈블러 종합 검증 스크립트 (run_verify.ps1)
# - 정상 예제 4종(asm_example1.s ~ asm_example4.s) 어셈블 및 산출물 검증
# - 오류 주입 테스트(범위 초과, 미정의 라벨, 잘못된 레지스터, 피연산자 오류)
# - 오류 발생 시 비영(non-zero) 종료 코드 및 불완전 .bin 미생성 검증
# ==============================================================================

$ErrorActionPreference = "Stop"

try {
    [Console]::OutputEncoding = [System.Text.Encoding]::UTF8
    $OutputEncoding = [System.Text.Encoding]::UTF8
} catch {
}

$WorkDir = Get-Location
$AssemblerExe = Join-Path $WorkDir "rv32im_as.exe"
$OutDir = Join-Path $WorkDir "_verify_out"

if (-not (Test-Path $AssemblerExe)) {
    Write-Error "어셈블러 실행 파일을 찾을 수 없습니다: $AssemblerExe"
    exit 1
}

if (Test-Path $OutDir) {
    Remove-Item -Recurse -Force $OutDir
}
New-Item -ItemType Directory -Path $OutDir | Out-Null

$PassCount = 0
$FailCount = 0

function Assert-True {
    param(
        [bool]$Cond,
        [string]$Message
    )
    if ($Cond) {
        Write-Host "[PASS] $Message" -ForegroundColor Green
        $script:PassCount++
    } else {
        Write-Host "[FAIL] $Message" -ForegroundColor Red
        $script:FailCount++
    }
}

Write-Host "=== 1. 정상 예제(asm_example1.s ~ asm_example4.s) 빌드 검증 ===" -ForegroundColor Cyan

$Examples = @("asm_example1.s", "asm_example2.s", "asm_example3.s", "asm_example4.s")
foreach ($Src in $Examples) {
    $SrcPath = Join-Path $WorkDir $Src
    if (-not (Test-Path $SrcPath)) {
        Assert-True $false "$Src 파일이 존재하지 않습니다."
        continue
    }

    $BaseName = [System.IO.Path]::GetFileNameWithoutExtension($Src)
    $BinOut = Join-Path $OutDir "$BaseName.bin"
    $LstOut = Join-Path $OutDir "$BaseName.lst"

    & $AssemblerExe $SrcPath $BinOut $LstOut
    $Code = $LASTEXITCODE

    Assert-True ($Code -eq 0) "$Src 정상 종료 (exit code = $Code)"
    Assert-True (Test-Path $BinOut) "$Src -> $BaseName.bin 생성 확인"
    Assert-True (Test-Path $LstOut) "$Src -> $BaseName.lst 생성 확인"

    if (Test-Path $BinOut) {
        $BinSize = (Get-Item $BinOut).Length
        # .text 및 .data 각각 16바이트 정렬이므로 바이너리 크기는 16의 배수여야 함 (.bss 제외)
        Assert-True (($BinSize -gt 0) -and (($BinSize % 16) -eq 0)) "$BaseName.bin 크기($BinSize bytes)가 16바이트 정렬 규격에 부합"
    }
}

Write-Host ""
Write-Host "=== 2. 오류 주입 및 바이너리 미생성 검증 ===" -ForegroundColor Cyan

$ErrSrc = Join-Path $OutDir "err_cases.s"
$ErrBin = Join-Path $OutDir "err_cases.bin"
$ErrLst = Join-Path $OutDir "err_cases.lst"

# 테스트 전 기존 err_cases.bin이 남아 있으면 삭제 (오류 시 미생성 검증용)
if (Test-Path $ErrBin) {
    Remove-Item -Force $ErrBin
}

$ErrLines = @(
    ".text",
    "_start:",
    "    addi t0, t1, 2048      # 12비트 즉시값 범위 초과",
    "    beq  t0, t1, no_label  # 미정의 라벨",
    "    add  t2, t3            # 피연산자 개수 오류",
    "    lw   t4, 0(x32)        # 잘못된 레지스터"
)
Set-Content -Path $ErrSrc -Value $ErrLines -Encoding ASCII

$PrevErrorAction = $ErrorActionPreference
$ErrorActionPreference = "Continue"
try {
    & $AssemblerExe $ErrSrc $ErrBin $ErrLst 2>$null | Out-Null
    $ErrCode = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $PrevErrorAction
}

Assert-True ($ErrCode -ne 0) "오류 입력 시 0이 아닌 종료 코드 반환 (exit code = $ErrCode)"
Assert-True (-not (Test-Path $ErrBin)) "오류 발생 시 err_cases.bin 미생성 또는 삭제 확인"

Write-Host ""
Write-Host "=== 검증 요약 ===" -ForegroundColor Cyan
Write-Host "통과: $PassCount / 실패: $FailCount"

if ($FailCount -gt 0) {
    exit 1
}
exit 0