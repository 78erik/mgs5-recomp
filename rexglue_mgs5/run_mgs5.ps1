# Launcher do MGS5 ReXGlue (Windows x86-64).
#
# - Executa a partir da raiz do projeto para que mgs5.toml (user_root relativo) resolva.
# - Cria os junctions de conteudo instalado em user/ na primeira execucao
#   (4B4E085E/00000002 e 4B4E085E/00000001 dentro dos paths que o ReXGlue espera).
#
# Uso:
#   .\run_mgs5.ps1                  # Release, tela cheia (padrao do jogo)
#   .\run_mgs5.ps1 -Config Debug    # build Debug
#   .\run_mgs5.ps1 -Windowed        # janela 1280x720
#   .\run_mgs5.ps1 -SetupOnly       # so prepara user/ e nao inicia
#   .\run_mgs5.ps1 --log.level=info # argumentos extras passam direto ao mgs5.exe

param(
    [string]$Config = "Release",
    [switch]$Windowed,
    [switch]$SetupOnly,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$ExtraArgs
)

$ErrorActionPreference = "Stop"
$proj = $PSScriptRoot
$gameOuter = Join-Path $proj "..\game\Metal Gear Solid V The Phantom Pain"
$contentRoot = Join-Path $gameOuter "4B4E085E"
$userRoot = Join-Path $proj "user"

function Ensure-Junction([string]$Link, [string]$Target) {
    if (Test-Path -LiteralPath $Link) { return }
    $parent = Split-Path -Parent $Link
    New-Item -ItemType Directory -Force -Path $parent | Out-Null
    New-Item -ItemType Junction -Path $Link -Target $Target | Out-Null
    Write-Host "Criado junction: $Link -> $Target"
}

if (-not (Test-Path -LiteralPath $contentRoot)) {
    throw "Conteudo instalado nao encontrado em '$contentRoot'. Verifique a pasta game/ do repositorio."
}

Ensure-Junction (Join-Path $userRoot "0000000000000000\4B4E085E\00000002") (Join-Path $contentRoot "00000002")
Ensure-Junction (Join-Path $userRoot "B13EBABEBABEBABE\4B4E085E\00000001") (Join-Path $contentRoot "00000001")

if ($SetupOnly) {
    Write-Host "user/ pronto em $userRoot"
    exit 0
}

$exe = Join-Path $proj "out\build\win-amd64\$Config\mgs5.exe"
if (-not (Test-Path -LiteralPath $exe)) {
    throw "Executavel nao encontrado: $exe. Compile com: cmake --build out/build/win-amd64 --config $Config --target mgs5 -j 2"
}

Set-Location -LiteralPath $proj
# Garante que nenhum test harness de automacao vaze para o input real.
Get-ChildItem Env:REX_TEST_AUTO_* -ErrorAction SilentlyContinue | Remove-Item -ErrorAction SilentlyContinue

$gameArgs = @()
if ($Windowed) {
    $gameArgs += @("--ui.fullscreen=false", "--ui.window_width=1280", "--ui.window_height=720")
}
if ($ExtraArgs) {
    $gameArgs += $ExtraArgs
}

$startArgs = @{
    FilePath = $exe
    NoNewWindow = $true
    PassThru = $true
    Wait = $true
}
if ($gameArgs.Count -gt 0) {
    $startArgs.ArgumentList = $gameArgs
}
$proc = Start-Process @startArgs
exit $proc.ExitCode
