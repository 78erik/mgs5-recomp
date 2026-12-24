# Seleciona a pasta da copia original do jogo (dump Xbox 360) e prepara o projeto.
# Uso: clique duplo em setup_rom.cmd ou execute:
#   powershell -ExecutionPolicy Bypass -File .\setup_rom.ps1

param(
    [string]$GamePath,
    [switch]$Build
)

$ErrorActionPreference = "Stop"
$proj = $PSScriptRoot
$configFile = Join-Path $proj "rexglue_mgs5\game_path.txt"
$gameLink = Join-Path $proj "game\Metal Gear Solid V The Phantom Pain"

function Save-Config([string]$Path) {
    $dir = Split-Path -Parent $configFile
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    Set-Content -LiteralPath $configFile -Value $Path -Encoding UTF8
}

function Load-Config() {
    if (Test-Path -LiteralPath $configFile) {
        $v = (Get-Content -LiteralPath $configFile -Raw).Trim()
        if ($v) { return $v }
    }
    return $null
}

function Resolve-GameRoot([string]$Selected) {
    if (-not (Test-Path -LiteralPath $Selected)) {
        throw "Pasta nao encontrada: $Selected"
    }
    $selectedFull = (Resolve-Path -LiteralPath $Selected).Path

    # Caso 1: selecionou a pasta que contem Default.xex
    if (Test-Path -LiteralPath (Join-Path $selectedFull "Default.xex")) {
        # Esperado: .../Metal Gear Solid V The Phantom Pain/Metal Gear Solid V The Phantom Pain/Default.xex
        $parent = Split-Path -Parent $selectedFull
        $grand = Split-Path -Parent $parent
        if ($parent -and $grand -and ((Split-Path -Leaf $parent) -eq (Split-Path -Leaf $grand))) {
            return $grand
        }
        # Layout alternativo: Default.xex direto; usa o pai como root e avisa
        return $parent
    }

    # Caso 2: selecionou o root que contem 4B4E085E e/ou a pasta interna com Default.xex
    $inner = Join-Path $selectedFull "Metal Gear Solid V The Phantom Pain\Default.xex"
    if ((Test-Path -LiteralPath $inner) -or (Test-Path -LiteralPath (Join-Path $selectedFull "4B4E085E"))) {
        return $selectedFull
    }

    # Caso 3: selecionou a pasta "game" que contem "Metal Gear Solid V The Phantom Pain"
    $nested = Join-Path $selectedFull "Metal Gear Solid V The Phantom Pain"
    if (Test-Path -LiteralPath (Join-Path $nested "Metal Gear Solid V The Phantom Pain\Default.xex")) {
        return $nested
    }

    throw "Nao encontrei Default.xex. Selecione a pasta do jogo que contem Default.xex (ou a pasta raiz que contem 4B4E085E)."
}

function Ensure-GameLink([string]$TargetRoot) {
    $targetFull = (Resolve-Path -LiteralPath $TargetRoot).Path
    $gameDir = Join-Path $proj "game"
    New-Item -ItemType Directory -Force -Path $gameDir | Out-Null

    if (Test-Path -LiteralPath $gameLink) {
        $item = Get-Item -LiteralPath $gameLink -Force
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            $current = $item.Target
            if ($current -is [array]) { $current = $current[0] }
            if ($current -and ((Resolve-Path -LiteralPath $current -ErrorAction SilentlyContinue).Path -eq $targetFull)) {
                Write-Host "Junction ja aponta para: $targetFull"
                return
            }
            Remove-Item -LiteralPath $gameLink -Force
        } else {
            throw "Existe uma pasta real em '$gameLink'. Mova/renomeie ela antes de configurar outro caminho."
        }
    }

    New-Item -ItemType Junction -Path $gameLink -Target $targetFull | Out-Null
    Write-Host "Junction criada: $gameLink -> $targetFull"
}

function Pick-Folder() {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Selecione a pasta do MGS5 (onde esta Default.xex ou a pasta raiz do jogo)"
    $dialog.ShowNewFolderButton = $false
    $existing = Load-Config
    if ($existing -and (Test-Path -LiteralPath $existing)) {
        $dialog.SelectedPath = $existing
    }
    $result = $dialog.ShowDialog()
    if ($result -ne [System.Windows.Forms.DialogResult]::OK) {
        return $null
    }
    return $dialog.SelectedPath
}

if (-not $GamePath) {
    $GamePath = Pick-Folder
}
if (-not $GamePath) {
    Write-Host "Cancelado."
    exit 1
}

$root = Resolve-GameRoot $GamePath
Save-Config $root
Ensure-GameLink $root

$xex = Join-Path $root "Metal Gear Solid V The Phantom Pain\Default.xex"
if (-not (Test-Path -LiteralPath $xex)) {
    $xex = Join-Path $root "Default.xex"
}
if (Test-Path -LiteralPath $xex) {
    Write-Host "ROM encontrada: $xex"
} else {
    Write-Warning "Junction criada, mas Default.xex nao foi encontrado no layout esperado. Confira a pasta selecionada."
}

Write-Host ""
Write-Host "Pronto. Proximos passos:"
Write-Host "  1) Compilar: cmake --build rexglue_mgs5/out/build/win-amd64 --config Release --target mgs5 -j 4"
Write-Host "  2) Rodar:    .\rexglue_mgs5\run_mgs5.ps1"

if ($Build) {
    $exeBuild = Join-Path $proj "rexglue_mgs5\out\build\win-amd64"
    if (-not (Test-Path -LiteralPath $exeBuild)) {
        throw "Pasta de build nao encontrada: $exeBuild. Configure o CMake antes (veja docs/ e README.md)."
    }
    Push-Location (Join-Path $proj "rexglue_mgs5")
    & cmake --build out/build/win-amd64 --config Release --target mgs5 -j 4
    $code = $LASTEXITCODE
    Pop-Location
    exit $code
}
