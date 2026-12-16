param([string]$IsccPath = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe")
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/..").Path
$project = Join-Path $repo 'tools/ModelProtector/ModelProtector.csproj'
$version = ([xml](Get-Content $project -Raw)).Project.PropertyGroup.Version
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid product version' }
$stage = Join-Path $repo ('out/protector-' + [guid]::NewGuid().ToString('N'))
$output = Join-Path $repo 'out/installer'
New-Item -ItemType Directory -Path $output -Force | Out-Null
& dotnet publish $project -c Release -r win-x64 --self-contained true -p:DebugType=None -o $stage
if ($LASTEXITCODE) { throw 'Model Protector publish failed' }
if (Get-ChildItem $stage -Recurse -File | Where-Object Extension -NotIn '.exe','.dll','.json') { throw 'Unexpected publish file' }
$runtime = (Get-Content "$stage/Native3DGS.ModelProtector.runtimeconfig.json" -Raw | ConvertFrom-Json).runtimeOptions.includedFrameworks
$packages = if ($env:NUGET_PACKAGES) { $env:NUGET_PACKAGES } else { "$HOME/.nuget/packages" }
foreach ($framework in $runtime) {
    $name = $framework.name.ToLowerInvariant()
    $dir = "$packages/$name.runtime.win-x64/$($framework.version)"
    Copy-Item "$dir/LICENSE*" -Destination "$stage/$name-LICENSE.txt"
    if (Test-Path "$dir/THIRD-PARTY-NOTICES.TXT") { Copy-Item "$dir/THIRD-PARTY-NOTICES.TXT" "$stage/$name-NOTICES.txt" }
}
Copy-Item "$repo/docs/model-protection-guide.md" $stage
& $IsccPath "/DStageDir=$stage" "/DOutputDir=$output" "/DProductVersion=$version" "$PSScriptRoot/protector.iss"
if ($LASTEXITCODE) { throw 'Model Protector installer build failed' }
Get-Item "$output/Native3DGSModelProtector-$version-Windows-x64-Setup.exe"
