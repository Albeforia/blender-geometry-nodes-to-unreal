param(
    [string]$SourcePlugin = (Join-Path $PSScriptRoot "..\Plugins\GeometryNodesBridge"),
    [Parameter(Mandatory = $true)][string]$TargetPlugin,
    [int]$DebounceMilliseconds = 600
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path -LiteralPath $SourcePlugin)) {
    throw "Source plugin path does not exist: $SourcePlugin"
}

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$syncScript = Join-Path $scriptRoot "Sync-GeometryNodesBridgeToProject.ps1"

if (-not (Test-Path -LiteralPath $syncScript)) {
    throw "Sync script not found: $syncScript"
}

$resolvedSource = (Resolve-Path -LiteralPath $SourcePlugin).Path
$resolvedTarget = $TargetPlugin

Write-Host "Watching GeometryNodesBridge source for changes..."
Write-Host "Source: $resolvedSource"
Write-Host "Target: $resolvedTarget"
Write-Host "Press Ctrl+C to stop."

$sourceWorker = Join-Path (Split-Path -Parent $resolvedSource) "GeometryNodesBridgeWorker"
$watchers = foreach ($directory in @($resolvedSource, $sourceWorker)) {
    if (Test-Path -LiteralPath $directory -PathType Container) {
        $watcher = New-Object System.IO.FileSystemWatcher
        $watcher.Path = $directory
        $watcher.IncludeSubdirectories = $true
        $watcher.NotifyFilter = [System.IO.NotifyFilters]'FileName, DirectoryName, LastWrite, Size, CreationTime'
        $watcher.EnableRaisingEvents = $true
        $watcher
    }
}

$script:pendingSync = $false
$script:lastEventUtc = [DateTime]::MinValue

$onChange = {
    $fullPath = $Event.SourceEventArgs.FullPath
    if ($fullPath -match "\\Binaries\\|\\Intermediate\\|\\__pycache__\\") {
        return
    }

    $script:lastEventUtc = [DateTime]::UtcNow
    $script:pendingSync = $true
}

$registrations = foreach ($watcher in $watchers) {
    foreach ($eventName in "Changed", "Created", "Deleted", "Renamed") {
        Register-ObjectEvent -InputObject $watcher -EventName $eventName -Action $onChange
    }
}

try {
    & $syncScript -SourcePlugin $resolvedSource -TargetPlugin $resolvedTarget

    while ($true) {
        Start-Sleep -Milliseconds $DebounceMilliseconds

        if (-not $script:pendingSync) {
            continue
        }

        $elapsed = ([DateTime]::UtcNow - $script:lastEventUtc).TotalMilliseconds
        if ($elapsed -lt $DebounceMilliseconds) {
            continue
        }

        $script:pendingSync = $false
        Write-Host ""
        Write-Host ("[{0}] Change detected, syncing..." -f (Get-Date -Format "HH:mm:ss"))
        & $syncScript -SourcePlugin $resolvedSource -TargetPlugin $resolvedTarget
    }
}
finally {
    foreach ($registration in $registrations) {
        Unregister-Event -SourceIdentifier $registration.Name -ErrorAction SilentlyContinue
        Remove-Job -Id $registration.Id -Force -ErrorAction SilentlyContinue
    }

    foreach ($watcher in $watchers) {
        $watcher.EnableRaisingEvents = $false
        $watcher.Dispose()
    }
}
