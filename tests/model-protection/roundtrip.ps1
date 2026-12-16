param([string]$Ply = "$PSScriptRoot/../../../1.ply", [string]$Spz = "$PSScriptRoot/../../third_party/spz/samples/hornedlizard.spz", [switch]$Web, [switch]$Tpm)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$dir = Join-Path $repo ('out/protection-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $dir | Out-Null
$protector = Join-Path $repo 'tools/ModelProtector/bin/Release/net10.0-windows/Native3DGS.ModelProtector.dll'
Copy-Item "$repo/out/Release/gs-device.exe", "$repo/out/Release/model-io-helper.exe" $dir
$device = Join-Path $dir 'gs-device.exe'
function Invoke-Checked([string]$Command, [string[]]$Arguments, [int]$Expected = 0) {
    & $Command @Arguments
    if ($LASTEXITCODE -ne $Expected) { throw "$Command returned $LASTEXITCODE, expected $Expected" }
}
function Test-NoModelWrites([string]$Original, [string]$Model) {
    $watch = [IO.FileSystemWatcher]::new($dir)
    $watch.IncludeSubdirectories = $true
    $watch.NotifyFilter = [IO.NotifyFilters]'FileName, Size, LastWrite'
    $ids = foreach ($event in 'Created','Changed','Renamed','Deleted','Error') {
        $id = [guid]::NewGuid().ToString()
        Register-ObjectEvent -InputObject $watch -EventName $event -SourceIdentifier $id | Out-Null
        $id
    }
    $oldTemp = $env:TEMP
    $oldTmp = $env:TMP
    Push-Location $dir
    try {
        $env:TEMP = $env:TMP = $dir
        $watch.EnableRaisingEvents = $true
        Invoke-Checked $device @('check',$Original,$Model)
        Start-Sleep -Milliseconds 200
        foreach ($id in $ids) {
            if (Get-Event -SourceIdentifier $id -ErrorAction SilentlyContinue) { throw 'Unexpected filesystem activity' }
        }
        Write-Host 'PASS read-only scene mapping, equal arrays, no writes in monitored tree'
    } finally {
        $watch.Dispose()
        foreach ($id in $ids) { Unregister-Event -SourceIdentifier $id }
        Pop-Location
        $env:TEMP = $oldTemp
        $env:TMP = $oldTmp
    }
}
function Set-FlippedByte([string]$File,[long]$Position) {
    $stream = [IO.File]::Open($File, 'Open', 'ReadWrite', 'None')
    try {
        $stream.Position = $Position
        $value = $stream.ReadByte()
        $stream.Position = $Position
        $stream.WriteByte($value -bxor 1)
    } finally { $stream.Dispose() }
}
Write-Host "Fixture directory $dir"
Invoke-Checked dotnet @($protector,'init',"$dir/vault","$dir/publisher.gspub")
$action = if ($Tpm) {'request'} else {'request-software'}
Invoke-Checked $device @($action,"$dir/customer.gsreq")
foreach ($format in 'ply','spz') {
    $original = if ($format -eq 'ply') {(Resolve-Path $Ply).Path} else {(Resolve-Path $Spz).Path}
    $model = "$dir/test.e$format"
    $license = "$dir/$format.gslic"
    Write-Host "$format $((Get-FileHash -LiteralPath $original).Hash)"
    Invoke-Checked dotnet @($protector,'encrypt',"$dir/vault",$original,$model)
    Invoke-Checked dotnet @($protector,'verify',"$dir/vault",$model)
    Invoke-Checked $device @('check',$model) 1
    Invoke-Checked dotnet @($protector,'issue',"$dir/vault",$model,"$dir/customer.gsreq",$license)
    Copy-Item $license "$model.gslic"
    Invoke-Checked $device @('check',$model)
    Copy-Item $license "$dir/test.gslic"
    Set-FlippedByte "$model.gslic" 423
    Invoke-Checked $device @('check',$model)
    Remove-Item -LiteralPath "$dir/test.gslic"
    Invoke-Checked $device @('check',$model) 1
    Remove-Item -LiteralPath "$model.gslic"
    Write-Host 'PASS automatic full name, short name and invalid sidecar rejection'
    Set-FlippedByte $license 423
    Invoke-Checked $device @('import',$license) 1
    Set-FlippedByte $license 423
    Invoke-Checked $device @('import',$license)
    Test-NoModelWrites $original $model
    $size = (Get-Item $model).Length
    foreach ($at in 0,12,80,($size-17),($size-1)) {
        Set-FlippedByte $model $at
        try { Invoke-Checked $device @('check',$model) 1 } finally { Set-FlippedByte $model $at }
    }
    $copy = "$dir/short.e$format"
    Copy-Item $model $copy
    $stream = [IO.File]::OpenWrite($copy)
    try { $stream.SetLength($size-1) } finally { $stream.Dispose() }
    Invoke-Checked $device @('check',$copy) 1
    $helper = "$dir/model-io-helper.exe"
    Set-FlippedByte $helper 1
    try { Invoke-Checked $device @('check',$model) 1 } finally { Set-FlippedByte $helper 1 }
    Write-Host 'PASS invalid license, tampering, truncation, modified helper'
}
$batch = @($protector,'issue-batch',"$dir/vault","$dir/customer.gsreq")
Invoke-Checked dotnet ($batch + @("$dir/duplicate","$dir/test.eply","$dir/test.eply")) 1
Invoke-Checked dotnet ($batch + @("$dir/invalid","$dir/test.eply","$dir/short.espz")) 1
if ((Test-Path "$dir/duplicate") -or (Test-Path "$dir/invalid")) { throw 'Partial batch published' }
$valid = $batch + @("$dir/batch","$dir/test.eply","$dir/test.espz")
Invoke-Checked dotnet $valid
Invoke-Checked dotnet $valid 1
foreach ($format in 'ply','spz') {
    $issued = [IO.File]::ReadAllBytes("$dir/batch/test.e$format.gslic")
    $single = [IO.File]::ReadAllBytes("$dir/$format.gslic")
    if ($issued.Length -ne 424 -or [Convert]::ToHexString($issued,40,64) -ne [Convert]::ToHexString($single,40,64)) { throw 'Batch identity mismatch' }
    Invoke-Checked $device @('import',"$dir/batch/test.e$format.gslic")
    Invoke-Checked $device @('check',"$dir/test.e$format")
}
Write-Host 'PASS batch issuance, shared device, model bindings, conflicts and rollback'
if ($Web) {
    Push-Location "$repo/ForWeb"
    try { Invoke-Checked node @('tools/protection-test.mjs',$dir) } finally { Pop-Location }
}
$second = "$dir/second.gspub"
Invoke-Checked dotnet @($protector,'init',"$dir/second-vault",$second)
Invoke-Checked dotnet @($protector,'encrypt',"$dir/second-vault",(Resolve-Path $Spz).Path,"$dir/second.espz")
Invoke-Checked dotnet @($protector,'issue',"$dir/second-vault","$dir/second.espz","$dir/customer.gsreq","$dir/second.gslic")
Move-Item -LiteralPath "$dir/publisher.gspub" -Destination "$dir/first.gspub"
try {
    Invoke-Checked $device @('trust',"$dir/customer.gsreq") 1
    Invoke-Checked $device @('trust',"$dir/first.gspub")
    Invoke-Checked $device @('trust',"$dir/first.gspub") 1
    Invoke-Checked $device @('import',"$dir/second.gslic") 1
    Invoke-Checked $device @('trust',$second)
    Invoke-Checked $device @('import',"$dir/second.gslic")
    Invoke-Checked $device @('check',"$dir/test.espz","$dir/second.espz")
    Invoke-Checked $device @('untrust',$second)
    Invoke-Checked $device @('check',"$dir/second.espz") 1
    Invoke-Checked $device @('check',"$dir/test.espz")
    Write-Host 'PASS multiple publishers, duplicate, isolation and removal'
} finally {
    & $device untrust $second
    & $device untrust "$dir/first.gspub"
    Move-Item -LiteralPath "$dir/first.gspub" -Destination "$dir/publisher.gspub"
}
