param(
    [string]$SourcePlugin,
    [Parameter(Mandatory = $true)][string]$TargetPlugin,
    [switch]$PreserveGeneratedArtifacts,
    [switch]$DryRun,
    [switch]$IncludePCG
)

$ErrorActionPreference = "Stop"

# Windows PowerShell can leave $PSScriptRoot empty during parameter binding.
if (-not $PSBoundParameters.ContainsKey('SourcePlugin')) {
    $SourcePlugin = Join-Path $PSScriptRoot "..\Plugins\GeometryNodesBridge"
}

$sourceResolved = (Resolve-Path -LiteralPath $SourcePlugin).Path
$targetResolved = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($TargetPlugin).TrimEnd('\', '/')
if (-not (Test-Path -LiteralPath (Join-Path $sourceResolved "GeometryNodesBridge.uplugin") -PathType Leaf)) {
    throw "No GeometryNodesBridge.uplugin in $sourceResolved"
}
if ((Split-Path -Leaf $targetResolved) -ne "GeometryNodesBridge" -or $sourceResolved -eq $targetResolved) {
    throw "TargetPlugin must point to a separate GeometryNodesBridge directory."
}

$sourceWorker = Join-Path (Split-Path -Parent $sourceResolved) "GeometryNodesBridgeWorker"
$targetWorker = Join-Path (Split-Path -Parent $targetResolved) "GeometryNodesBridgeWorker"

function Sync-BridgePlugin([string]$pluginName, [string]$sourcePath, [string]$targetPath) {
    Write-Host "Syncing $pluginName plugin..."
    Write-Host "Source: $sourcePath"
    Write-Host "Target: $targetPath"

    $generatedDirectories = @(
        "Binaries",
        "Intermediate",
        ".vs",
        "__pycache__"
    )

    $blenderPath = Join-Path $targetPath "ThirdParty\Blender"
    $keepBlender = $pluginName -eq "GeometryNodesBridge" -and
        (Test-Path -LiteralPath $blenderPath -PathType Container) -and
        -not (Test-Path -LiteralPath (Join-Path $sourcePath "ThirdParty\Blender\Win64\blender.exe"))

    if ($PreserveGeneratedArtifacts) {
        Write-Host "Preserving generated plugin artifacts in target."
    }
    else {
        Write-Host "Clearing generated plugin artifacts from target..."
        foreach ($directoryName in $generatedDirectories) {
            $generatedPath = Join-Path $targetPath $directoryName
            if (-not (Test-Path -LiteralPath $generatedPath)) {
                continue
            }

            if ($DryRun) {
                Write-Host "[DryRun] Would remove directory: $generatedPath"
                continue
            }

            try {
                Remove-Item -LiteralPath $generatedPath -Recurse -Force -ErrorAction Stop
            }
            catch {
                Write-Warning "Could not remove generated directory '$generatedPath'. Continuing sync. $($_.Exception.Message)"
            }
        }
    }

    if (-not $PreserveGeneratedArtifacts -and (Test-Path -LiteralPath $targetPath)) {
        $pycFiles = Get-ChildItem -LiteralPath $targetPath -Recurse -File -Filter "*.pyc" -ErrorAction SilentlyContinue
        foreach ($pycFile in $pycFiles) {
            if ($keepBlender -and $pycFile.FullName.StartsWith("$blenderPath\", [StringComparison]::OrdinalIgnoreCase)) {
                continue
            }
            if ($DryRun) {
                Write-Host "[DryRun] Would remove file: $($pycFile.FullName)"
                continue
            }

            try {
                Remove-Item -LiteralPath $pycFile.FullName -Force -ErrorAction Stop
            }
            catch {
                Write-Warning "Could not remove generated file '$($pycFile.FullName)'. Continuing sync. $($_.Exception.Message)"
            }
        }
    }

    $robocopyArgs = @(
        $sourcePath,
        $targetPath,
        "/MIR",
        "/R:1",
        "/W:1",
        "/NFL",
        "/NDL",
        "/NP",
        "/XD", "Binaries", "Intermediate", ".vs", "__pycache__",
        "/XF", "*.pyc"
    )

    # A source-only /MIR must not delete a previously packaged Blender.
    if ($keepBlender) {
        # Robocopy purges an extra directory as a whole, ignoring exclusions below it.
        $exclude = "ThirdParty"
        if (Test-Path -LiteralPath (Join-Path $sourcePath "ThirdParty") -PathType Container) {
            $exclude = "ThirdParty\Blender"
        }
        $robocopyArgs += @("/XD", (Join-Path $targetPath $exclude), (Join-Path $sourcePath $exclude))
    }

    if ($DryRun) {
        $robocopyArgs += "/L"
    }

    $robocopyOutput = & robocopy @robocopyArgs
    $robocopyOutput | Out-Host
    $exitCode = $LASTEXITCODE

    if (($robocopyOutput -join "`n") -match "ERROR \d+" -or ($robocopyOutput -join "`n") -match "Access is denied") {
        throw "Robocopy reported an error."
    }

    if ($exitCode -ge 8) {
        throw "Robocopy failed with exit code $exitCode"
    }
}

Sync-BridgePlugin "GeometryNodesBridge" $sourceResolved $targetResolved

if ($IncludePCG) {
    $sourcePCG = Join-Path (Split-Path -Parent $sourceResolved) "GeometryNodesBridgePCG"
    $targetPCG = Join-Path (Split-Path -Parent $targetResolved) "GeometryNodesBridgePCG"
    if (Test-Path -LiteralPath (Join-Path $sourcePCG "GeometryNodesBridgePCG.uplugin") -PathType Leaf) {
        Sync-BridgePlugin "GeometryNodesBridgePCG" $sourcePCG $targetPCG
    }
    else {
        Write-Warning "GeometryNodesBridgePCG.uplugin not found in $sourcePCG. Skipping PCG sync."
    }
}

# Keep the separately licensed worker beside the Unreal plugin. Copy the worker without deleting extra files.
if (Test-Path -LiteralPath (Join-Path $sourceWorker "geometry_nodes_bridge_server.py")) {
    $workerArgs = @($sourceWorker, $targetWorker, "/E", "/R:1", "/W:1", "/NP", "/XD", "__pycache__", "tests", "/XF", "*.pyc")
    if ($DryRun) {
        $workerArgs += "/L"
    }
    & robocopy @workerArgs | Out-Host
    if ($LASTEXITCODE -ge 8) {
        throw "Worker copy failed with exit code $LASTEXITCODE"
    }
}

Write-Host "Sync complete."
