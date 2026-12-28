param([string]$Nombre,[int]$Fps=5,[int]$Segundos=600,[switch]$Candidato,[ValidateRange(-1,23)][int]$Hora=-1)
$ErrorActionPreference='Stop'
$raiz=(Resolve-Path "$PSScriptRoot/../../..").Path
$bin="$raiz/outputs/Repartos20/Windows/BogotaVoxel/Binaries/Win64"
if ($Nombre -notmatch '^[a-zA-Z0-9_-]+$' -or $Fps -lt 1 -or $Segundos -lt 5 -or $Segundos % 5) { throw 'Usa un nombre simple, FPS positivos y segundos en multiplos de 5' }
$perfil="$raiz/work/$Nombre"
if ((Test-Path $perfil) -or (Test-Path "$perfil.log")) {throw "Usa un nombre nuevo de prueba"}
$exe="$bin/BogotaVoxel.exe"
if ($Candidato) {
    $exe="$bin/BogotaVoxel-$Nombre.exe"
    if (Test-Path $exe) {throw "El candidato ya existe"}
    Copy-Item "$raiz/RappiJuego1/Binaries/Win64/BogotaVoxel.exe" $exe
}
$argumentos="/Game/Maps/Bogota_Repartos20 -nullrhi -nosound -unattended -BogotaTrafficPreview -benchmark -fps=$Fps -seconds=$Segundos -windowed -ResX=1280 -ResY=720 -nosplash -RecorridoLocal -abslog=`"$perfil.log`" -UserDir=`"$perfil`""
if ($Hora -ge 0) {$argumentos+=" -Hora28=$Hora"}
$p=Start-Process -FilePath $exe -WorkingDirectory $bin -ArgumentList $argumentos -WindowStyle Hidden -PassThru -Wait
if ($p.ExitCode -ne 0) {throw "Error de Unreal $($p.ExitCode)"}
$resumen=Select-String -Path "$perfil.log" -Pattern 'Ciudad\d+ seconds=([\d.]+) green=' | Select-Object -Last 1
if (!$resumen -or [Math]::Round([double]$resumen.Matches[0].Groups[1].Value) -ne $Segundos) {throw 'Simulacion incompleta'}
$resumen.Line
if ($Candidato) {Move-Item -LiteralPath $exe -Destination "$perfil.exe"}
