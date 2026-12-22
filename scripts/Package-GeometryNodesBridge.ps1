# Assemble a self-contained Windows editor source plugin from a local Blender ZIP.
param(
    [Parameter(Mandatory = $true)][string]$BlenderZip,
    [string]$OutputDir
)

$ErrorActionPreference = "Stop"
$repo = Split-Path -Parent $PSScriptRoot
$plugin = Join-Path $repo "Plugins\GeometryNodesBridge"
$worker = Join-Path $repo "Plugins\GeometryNodesBridgeWorker"
$archive = Get-Item -LiteralPath $BlenderZip
if ($archive.PSIsContainer -or $archive.Extension -ne ".zip") {
    throw "Supply the Blender 5.2+ Windows x64 ZIP with -BlenderZip."
}
if (-not $OutputDir) {
    $OutputDir = Join-Path $repo "Build\Portable"
}
$outputRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
$destination = Join-Path $outputRoot "GeometryNodesBridge"
foreach ($source in $plugin, $worker) {
    if ($destination.StartsWith("$source\", [StringComparison]::OrdinalIgnoreCase)) {
        throw "Choose an output folder outside $source."
    }
}
if (Test-Path -LiteralPath $destination) {
    throw "$destination already exists. Choose another parent folder with -OutputDir."
}

function Copy-BridgeSources([string]$Source, [string]$Target) {
    $exclude = @(
        "Binaries", "Intermediate", ".vs", "__pycache__",
        "$worker\tests", "$plugin\ThirdParty\Blender", "$plugin\Resources\GeometryNodesBridgeWorker"
    )
    & robocopy.exe $Source $Target /E /R:1 /W:1 /XJ /NFL /NDL /NP /NJH /NJS /XD @exclude /XF *.pyc | Out-Host
    if ($LASTEXITCODE -ge 8) {
        throw "Failed to copy $Source (robocopy exit code $LASTEXITCODE)."
    }
}

function Get-BlenderVersion([string]$Executable) {
    # Read the PE machine type without starting the executable.
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Executable))
    try {
        $reader.BaseStream.Position = 0x3c
        $reader.BaseStream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw "Expected the Windows x64 Blender build."
        }
    }
    finally {
        $reader.Dispose()
    }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Executable)
    $version = [version]::new($info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart)
    if ($info.ProductName -ne "Blender" -or $version -lt [version]"5.2") {
        throw "Blender 5.2 or newer is required. Found $($info.ProductName) $version."
    }
    return $version
}

# Publish only after all checks pass. Keep staging paths short for Windows PowerShell.
$stage = Join-Path $outputRoot ([IO.Path]::GetRandomFileName())
$unpacked = Join-Path $stage "zip"
$package = Join-Path $stage "plugin"
[void][IO.Directory]::CreateDirectory($outputRoot)
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    Write-Host "Extracting $($archive.FullName)"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::ExtractToDirectory($archive.FullName, $unpacked)
    $roots = @($unpacked) + @(Get-ChildItem -LiteralPath $unpacked -Directory | ForEach-Object { $_.FullName })
    $blenderRoots = @($roots | Where-Object { Test-Path -LiteralPath (Join-Path $_ "blender.exe") -PathType Leaf })
    if ($blenderRoots.Count -ne 1) {
        throw "Expected one blender.exe at the ZIP root or in its top-level Blender folder."
    }
    $blender = $blenderRoots[0]
    $version = Get-BlenderVersion (Join-Path $blender "blender.exe")
    $resources = Join-Path $blender $version.ToString(2)
    foreach ($file in "scripts\modules\bpy\__init__.py", "python\lib\site-packages\numpy\__init__.py") {
        if (-not (Test-Path -LiteralPath (Join-Path $resources $file) -PathType Leaf)) {
            throw "Incomplete Blender $version ZIP. Missing $file."
        }
    }

    Copy-BridgeSources $plugin $package
    $workerTarget = Join-Path $package "Resources\GeometryNodesBridgeWorker"
    Copy-BridgeSources $worker $workerTarget
    foreach ($file in "geometry_nodes_bridge_server.py", "geometry_nodes_bridge_worker\worker.py") {
        if (-not (Test-Path -LiteralPath (Join-Path $workerTarget $file) -PathType Leaf)) {
            throw "Incomplete bridge worker. Missing $file."
        }
    }
    $runtime = Join-Path $package "ThirdParty\Blender"
    [void][IO.Directory]::CreateDirectory($runtime)
    [void][IO.Directory]::CreateDirectory((Join-Path $blender "portable"))
    [IO.Directory]::Move($blender, (Join-Path $runtime "Win64"))
    [IO.Directory]::Move($package, $destination)
    Write-Host "Packaged GeometryNodesBridge with Blender $version in $destination"
}
finally {
    # Remove only this invocation's private staging folder.
    if ((Split-Path -Parent $stage) -eq $outputRoot.TrimEnd('\') -and (Test-Path -LiteralPath $stage)) {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}
