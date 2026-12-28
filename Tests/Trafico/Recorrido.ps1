param(
    [ValidateSet('Anden','Entrega','Paso')][string]$Prueba='Anden',
    [Parameter(Mandatory)][string]$Id,
    [switch]$Imagen,
    [switch]$ConTrafico,
    [switch]$Instalado,
    [switch]$ViajeLargo32
)
$ErrorActionPreference='Stop'
$raiz=(Resolve-Path "$PSScriptRoot/../../..").Path
$bin="$raiz/outputs/Repartos20/Windows/BogotaVoxel/Binaries/Win64"
if($Id -notmatch '^[a-zA-Z0-9_-]+$'){throw 'Id invalido'}
$nombre="Prueba${Prueba}27$Id"
$perfil="$raiz/work/$nombre"
if((Test-Path $perfil) -or (Test-Path "$perfil.log")){throw 'Usa un perfil de prueba nuevo'}
$exe="$bin/BogotaVoxel.exe"
if(!$Instalado){
    $exe="$bin/BogotaVoxel-$nombre.exe"
    if(Test-Path $exe){throw 'Ya existe ese candidato'}
    Copy-Item "$raiz/RappiJuego1/Binaries/Win64/BogotaVoxel.exe" $exe
}
$segundos=@{Anden=245;Entrega=70;Paso=20}[$Prueba]
$modo=if($Imagen){'-NoVSync'}else{'-nullrhi'}
if($ViajeLargo32){
    if($Prueba -ne 'Anden'){throw 'El viaje largo requiere -Prueba Anden'}
    $modo+=' -ViajeLargo32'
    $segundos=1200
}
if($ConTrafico -and $Prueba -eq 'Paso'){$modo+=' -ConTrafico'}
$argsJuego="/Game/Maps/Bogota_Repartos20 $modo -nosound -unattended -BogotaTrafficPreview -benchmark -fps=20 -seconds=$segundos -windowed -ResX=1280 -ResY=720 -nosplash -RecorridoLocal -Prueba${Prueba}27 -abslog=`"$perfil.log`" -UserDir=`"$perfil`""
$p=Start-Process -FilePath $exe -WorkingDirectory $bin -ArgumentList $argsJuego -WindowStyle Hidden -PassThru -Wait
if(!$Instalado){Move-Item -LiteralPath $exe -Destination "$perfil.exe"}
if($p.ExitCode -ne 0){throw "Error de Unreal $($p.ExitCode)"}
Select-String -Path "$perfil.log" -Pattern 'Cam27 |Anden27 |Entrega27 |Paso27 |Ciudad23 (board|exit) t=' | ForEach-Object {$_.Line}
python -X utf8 "$PSScriptRoot/validar_recorrido.py" "$perfil.log"
if ($LASTEXITCODE){throw 'Recorrido incompleto'}
