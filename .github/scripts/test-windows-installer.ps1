param(
    [Parameter(Mandatory)] [string] $MsiPath,
    [Parameter(Mandatory)] [string] $Version,
    [Parameter(Mandatory)] [string] $PreviousTag,
    [string] $PreviousMsiPath
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$productName = 'Universal Agent Switcher'
$appPath = Join-Path (Join-Path $env:ProgramFiles $productName) 'UniversalAgentSwitcher.exe'
$desktopFolder = [Environment]::GetFolderPath('CommonDesktopDirectory')
$shortcut = Join-Path $desktopFolder "$productName.lnk"
$runKey = 'HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run'

function Invoke-Msi([string] $Operation, [string] $Path, [string] $Options = '') {
    $logPath = Join-Path $env:RUNNER_TEMP 'installer-smoke.log'
    $result = Start-Process msiexec.exe -ArgumentList "$Operation `"$Path`" /qn /norestart $Options /l*v `"$logPath`"" `
        -WindowStyle Hidden -Wait -PassThru
    if ($result.ExitCode -ne 0) {
        Get-Content -LiteralPath $logPath -Tail 50 -ErrorAction SilentlyContinue
        throw "Windows Installer returned $($result.ExitCode)."
    }
}

function Get-InstalledVersions {
    Get-ItemProperty 'HKLM:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*' -ErrorAction SilentlyContinue |
        Where-Object DisplayName -eq $productName | ForEach-Object { $_.DisplayVersion }
}

function Get-StartupCommand {
    [Microsoft.Win32.Registry]::GetValue($runKey, 'GeminiQuotaTray', $null)
}

Invoke-Msi /i $MsiPath
if (!(Test-Path -LiteralPath $appPath) -or (Test-Path -LiteralPath $shortcut) -or (Get-StartupCommand)) {
    throw 'Default install should install the application with both options off.'
}
Invoke-Msi /x $MsiPath

$previousMsi = $PreviousMsiPath
if (!$previousMsi -or !(Test-Path -LiteralPath $previousMsi -PathType Leaf)) {
    $previousMsi = Join-Path $env:RUNNER_TEMP "previous-release-$PreviousTag.msi"
    gh release download $PreviousTag --repo $env:GITHUB_REPOSITORY --pattern '*-windows-x64.msi' --output $previousMsi --clobber
}
Invoke-Msi /i $previousMsi
if (@(Get-InstalledVersions).Count -ne 1 -or !(Test-Path -LiteralPath $appPath)) {
    throw 'Could not install the previous release for the upgrade smoke test.'
}

Invoke-Msi /i $MsiPath 'ADDLOCAL=Application,DesktopShortcut,StartWithWindows'
$versions = @(Get-InstalledVersions)
if ($versions.Count -ne 1 -or $versions[0] -ne $Version -or !(Test-Path -LiteralPath $appPath)) {
    throw 'The stable installer did not replace the older installed version.'
}
if (!(Test-Path -LiteralPath $shortcut) -or (Get-StartupCommand) -ne "`"$appPath`" --minimized") {
    throw 'The selected desktop and startup options were not installed.'
}
$shell = New-Object -ComObject WScript.Shell
if ($shell.CreateShortcut($shortcut).TargetPath -ne $appPath) {
    throw 'The desktop shortcut does not open the installed application.'
}

Invoke-Msi /x $MsiPath
if ((Test-Path -LiteralPath $appPath) -or (Test-Path -LiteralPath $shortcut) -or (Get-StartupCommand)) {
    throw 'Uninstall did not remove the installed application and options.'
}

Write-Output "Verified default install, upgrade from $PreviousTag, both selected options, and uninstall."
