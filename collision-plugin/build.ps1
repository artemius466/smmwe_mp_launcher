# Compila Aurie, YYToolkit y el plugin mp_collision, y opcionalmente los copia al juego.
#   .\build.ps1                                  -> solo compila (salida en .\bin)
#   .\build.ps1 -GameDir "C:\Proyectos\SMM_WE_3_5_1"  -> compila e instala en el juego
param(
    [string]$GameDir = ''
)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

# Versiones fijadas para que los headers de include\ coincidan con YYToolkit.dll.
$Deps = @(
    @{ Name = 'Aurie';     Url = 'https://github.com/AurieFramework/Aurie';     Tag = 'v2.0.2'  },
    @{ Name = 'YYToolkit'; Url = 'https://github.com/AurieFramework/YYToolkit'; Tag = 'v5.0.0c' }
)

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { throw 'No se encontro vswhere.exe. Instala Visual Studio con C++.' }
$msbuild = & $vswhere -latest -prerelease -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'No se encontro MSBuild.exe.' }

# Toolset de C++ instalado: VS 2022 = v143, VS 2026 = v145 (se elige el mas nuevo disponible).
$vsPath = & $vswhere -latest -prerelease -products * -property installationPath
$toolsetRoot = Join-Path $vsPath 'MSBuild\Microsoft\VC'
$toolset = Get-ChildItem -Path $toolsetRoot -Directory |
    ForEach-Object { Get-ChildItem -Path (Join-Path $_.FullName 'Platforms\x64\PlatformToolsets') -Directory -ErrorAction SilentlyContinue } |
    Where-Object { $_.Name -match '^v1\d\d$' } |
    Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty Name
if (-not $toolset) { throw "No se encontro ningun toolset de C++ en $toolsetRoot" }
Write-Host "MSBuild: $msbuild"
Write-Host "Toolset: $toolset"

New-Item -ItemType Directory -Force -Path deps, bin | Out-Null
foreach ($d in $Deps) {
    $dir = Join-Path 'deps' $d.Name
    if (-not (Test-Path $dir)) {
        git clone --depth 1 --branch $d.Tag $d.Url $dir
        if ($LASTEXITCODE -ne 0) { throw "git clone de $($d.Name) fallo" }
    }
}

$bin = (Resolve-Path bin).Path + '\'
function Build([string]$project) {
    Write-Host "`n=== Compilando $project ===" -ForegroundColor Cyan
    & $msbuild $project /nologo /m /v:minimal `
        /p:Configuration=Release /p:Platform=x64 `
        /p:PlatformToolset=$toolset `
        "/p:OutDir=$bin"
    if ($LASTEXITCODE -ne 0) { throw "Fallo la compilacion de $project" }
}

# YYToolkit abre siempre una consola ("YYToolkit Log"). Si el jugador la cierra se cierra
# el juego, y el arranque de esa consola puede colgar la carga. La desactivamos salvo que
# la variable de entorno YYTK_SHOW_CONSOLE=1 este puesta (el launcher la pone con
# ConsoleMode=normal en mp_collision.cfg). Los registros siguen en YYToolkit.log.
$consoleCpp = 'deps\YYToolkit\YYToolkit\source\YYTK\Module Internals\Console\Console.cpp'
$consoleSrc = Get-Content -LiteralPath $consoleCpp -Raw
if ($consoleSrc -notmatch 'YYTK_SHOW_CONSOLE') {
    $consoleSrc = $consoleSrc.Replace(
        "		// Open and allocate streams needed for the console to work`r`n		AllocConsole();",
        "		// [smmwe] consola solo si YYTK_SHOW_CONSOLE=1`r`n		if (GetEnvironmentVariableA(`"YYTK_SHOW_CONSOLE`", nullptr, 0) == 0)`r`n			return;`r`n`r`n		// Open and allocate streams needed for the console to work`r`n		AllocConsole();")
    $consoleSrc = $consoleSrc.Replace(
        "		// Open and allocate streams needed for the console to work`n		AllocConsole();",
        "		// [smmwe] consola solo si YYTK_SHOW_CONSOLE=1`n		if (GetEnvironmentVariableA(`"YYTK_SHOW_CONSOLE`", nullptr, 0) == 0)`n			return;`n`n		// Open and allocate streams needed for the console to work`n		AllocConsole();")
    if ($consoleSrc -notmatch 'YYTK_SHOW_CONSOLE') { throw 'No se pudo aplicar el parche de la consola de YYToolkit' }
    Set-Content -LiteralPath $consoleCpp -Value $consoleSrc -NoNewline -Encoding UTF8
    Write-Host 'Parche aplicado: YYToolkit sin consola' -ForegroundColor Yellow
}
$mainCpp = 'deps\YYToolkit\YYToolkit\source\ModuleMain.cpp'
$mainSrc = Get-Content -LiteralPath $mainCpp -Raw
if ($mainSrc -notmatch '\[smmwe\]') {
    # Sin consola, GetConsoleWindow() es NULL: no enviar WM_CLOSE al hilo del juego al descargar.
    $mainSrc = $mainSrc.Replace('PostMessageW(console_window, WM_CLOSE, 0, 0);', 'if (console_window) PostMessageW(console_window, WM_CLOSE, 0, 0); // [smmwe]')
    Set-Content -LiteralPath $mainCpp -Value $mainSrc -NoNewline -Encoding UTF8
}

Build 'deps\Aurie\Aurie\AurieCore.vcxproj'
Build 'deps\YYToolkit\YYToolkit\YYToolkit.vcxproj'
Build 'mp_collision.vcxproj'

foreach ($f in 'AurieCore.dll', 'YYToolkit.dll', 'mp_collision.dll') {
    if (-not (Test-Path (Join-Path $bin $f))) { throw "No se genero $f" }
}
Write-Host "`nListo: bin\AurieCore.dll, bin\YYToolkit.dll, bin\mp_collision.dll" -ForegroundColor Green

if ($GameDir) {
    $aurieDir = Join-Path $GameDir 'mods\aurie'
    New-Item -ItemType Directory -Force -Path $aurieDir | Out-Null
    Copy-Item (Join-Path $bin 'AurieCore.dll') (Join-Path $GameDir 'mods\AurieCore.dll') -Force
    Copy-Item (Join-Path $bin 'YYToolkit.dll') $aurieDir -Force
    Copy-Item (Join-Path $bin 'mp_collision.dll') $aurieDir -Force
    Write-Host "Instalado en $GameDir\mods" -ForegroundColor Green
}
