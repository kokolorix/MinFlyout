<#
.SYNOPSIS
    Deploys a Release build of MinFlyout to the pCloud folder.

.DESCRIPTION
    Runs in the post-build step of a Release build, after WriteBuildInfo.ps1:

      1. Asks a MinFlyout that runs from the deploy folder to end and waits for
         it, never by force: it first brings back the windows it has stashed.
         One started from the build output or elsewhere is left alone; an
         elevated one, whose path cannot be read, is ended through sudo.
      2. Copies MinFlyout.exe and its PDB, retrying
         while the file is still locked by the process that is just ending.
         The PDB is needed to read a crash dump or a stack trace of exactly
         this build; a missing PDB is reported as a warning, not an error.
      3. Copies MinFlyout.version.json last: the marker must never announce
         an executable that is not there yet.

    Any file that cannot be written fails the build with an MSBuild error.
    A deploy folder that does not exist is skipped with a message: a machine
    without pCloud Drive still builds.

.PARAMETER TargetDir
    Build output folder with MinFlyout.exe, its PDB and the marker.

.PARAMETER ExeName
    File name of the executable, $(TargetFileName).

.PARAMETER PdbName
    File name of the program database, $(TargetName).pdb. Optional: without
    it no PDB is deployed.

.PARAMETER DeployDir
    The deploy folder, e.g. P:\Sachen\SW\Tools\MinFlyout\x64.

.NOTES
    Written for Windows PowerShell 5.1 as well as PowerShell 7.
#>

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string] $TargetDir,

    [Parameter(Mandatory = $true)]
    [string] $ExeName,

    [string] $PdbName = '',

    [Parameter(Mandatory = $true)]
    [string] $DeployDir
)

Set-StrictMode -Version 2.0
$ErrorActionPreference = 'Stop'

function Write-BuildError
{
    param([string] $Message)

    # MSBuild's message format, so the error shows up in the Error List and fails the build.
    Write-Host ('Deploy.ps1 : error DEPLOY001 : {0}' -f $Message)
}

function Write-BuildWarning
{
    param([string] $Message)

    # MSBuild's message format, so the warning shows up in the Error List.
    Write-Host ('Deploy.ps1 : warning DEPLOY002 : {0}' -f $Message)
}

<#
.SYNOPSIS
    The MinFlyout processes to end before the given file can be replaced.

.DESCRIPTION
    Those whose executable is the given file. The path of an elevated process
    cannot be read from here; such a MinFlyout may be the deployed one, so it is
    returned as well.
#>
function Get-DeployedProcess
{
    param([string] $ExePath)

    $name = [System.IO.Path]::GetFileNameWithoutExtension($ExePath)
    $result = @()
    foreach ($process in @(Get-Process -Name $name -ErrorAction SilentlyContinue))
    {
        $path = $null
        try
        {
            $path = $process.Path
        }
        catch
        {
            # Elevated: handled like one without a path.
        }
        if ([string]::IsNullOrEmpty($path))
        {
            $result += @{ Id = $process.Id; Elevated = $true }
        }
        elseif ([string]::Equals($path, $ExePath, [System.StringComparison]::OrdinalIgnoreCase))
        {
            $result += @{ Id = $process.Id; Elevated = $false }
        }
    }
    return $result
}

<#
.SYNOPSIS
    Asks the MinFlyout running from the deploy folder to end, and waits for it.

.DESCRIPTION
    Never by force: on its way out MinFlyout brings back the windows it has
    stashed in the notification area. Killed, they would stay hidden.
#>
function Stop-DeployedMinFlyout
{
    param([string] $ExePath)

    foreach ($process in @(Get-DeployedProcess -ExePath $ExePath))
    {
        Write-Host ('Deploy: ending MinFlyout {0}' -f $process.Id)
        try
        {
            # taskkill without /F posts WM_CLOSE. An elevated MinFlyout only
            # takes it from an elevated taskkill.
            if ($process.Elevated)
            {
                & sudo.exe taskkill.exe /PID $process.Id | Out-Null
            }
            else
            {
                & taskkill.exe /PID $process.Id | Out-Null
            }
        }
        catch
        {
            Write-Host ('Deploy: {0}' -f $_.Exception.Message)
        }

        for ($attempt = 1; $attempt -le 20; $attempt++)
        {
            if ($null -eq (Get-Process -Id $process.Id -ErrorAction SilentlyContinue))
            {
                break
            }
            Start-Sleep -Milliseconds 500
        }
        if ($null -ne (Get-Process -Id $process.Id -ErrorAction SilentlyContinue))
        {
            Write-BuildError ('MinFlyout {0} did not end. Exit it from its tray menu and build again.' -f $process.Id)
            return $false
        }
    }
    return $true
}

<#
.SYNOPSIS
    Copies a file, retrying for a while if the target is still locked.
#>
function Copy-WithRetry
{
    param(
        [string] $Source,
        [string] $Destination
    )

    $lastError = ''
    for ($attempt = 1; $attempt -le 20; $attempt++)
    {
        try
        {
            Copy-Item -LiteralPath $Source -Destination $Destination -Force
            return $true
        }
        catch
        {
            $lastError = $_.Exception.Message
            Start-Sleep -Milliseconds 500
        }
    }
    Write-BuildError ("'{0}' could not be written: {1}" -f $Destination, $lastError)
    return $false
}

if (-not (Test-Path -LiteralPath $DeployDir -PathType Container))
{
    Write-Host ("Deploy: '{0}' does not exist, nothing deployed." -f $DeployDir)
    exit 0
}

$exeSource   = Join-Path $TargetDir $ExeName
$exeTarget   = Join-Path $DeployDir $ExeName
$markerName  = 'MinFlyout.version.json'
$markerSource = Join-Path $TargetDir $markerName

foreach ($required in @($exeSource, $markerSource))
{
    if (-not (Test-Path -LiteralPath $required -PathType Leaf))
    {
        Write-BuildError ("'{0}' is missing, nothing deployed." -f $required)
        exit 1
    }
}

if (-not (Stop-DeployedMinFlyout -ExePath $exeTarget))
{
    exit 1
}

$ok = Copy-WithRetry -Source $exeSource -Destination $exeTarget
$pdbDeployed = $false
if ($ok -and $PdbName -ne '')
{
    # Next to the executable, so a debugger or a dump analysis finds it.
    $pdbSource = Join-Path $TargetDir $PdbName
    if (Test-Path -LiteralPath $pdbSource -PathType Leaf)
    {
        $ok = Copy-WithRetry -Source $pdbSource -Destination (Join-Path $DeployDir $PdbName)
        $pdbDeployed = $ok
    }
    else
    {
        Write-BuildWarning ("'{0}' is missing, the executable is deployed without its PDB." -f $pdbSource)
        # A PDB of an earlier build does not match the new executable.
        Remove-Item -LiteralPath (Join-Path $DeployDir $PdbName) -Force -ErrorAction SilentlyContinue
    }
}
if (-not $ok)
{
    exit 1
}

# The marker last.
if (-not (Copy-WithRetry -Source $markerSource -Destination (Join-Path $DeployDir $markerName)))
{
    exit 1
}

$copied = $ExeName
if ($pdbDeployed)
{
    $copied += ', ' + $PdbName
}
Write-Host ("Deploy: {0} and {1} copied to {2}." -f $copied, $markerName, $DeployDir)
exit 0
