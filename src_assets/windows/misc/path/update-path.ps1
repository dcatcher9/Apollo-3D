# The installer and uninstaller both run this from <install>\scripts.
[CmdletBinding()]
param([ValidateSet('add', 'remove')][string]$Action)

function Get-SunshineMachinePath {
    param(
        [string]$CurrentPath,
        [string]$InstallDirectory,
        [ValidateSet('add', 'remove')][string]$Action
    )

    $root = $InstallDirectory.TrimEnd('\')
    if ([string]::IsNullOrWhiteSpace($root) -or $root.Contains(';')) {
        throw 'The installation directory must be one PATH entry.'
    }
    $managed = @($root, "$root\tools")
    $seen = @()
    $result = [Collections.Generic.List[string]]::new()
    if ($CurrentPath.Length) {
        foreach ($entry in $CurrentPath.Split(';')) {
            $name = $entry.Trim().Trim('"').Replace('/', '\').TrimEnd('\')
            if ($name -in $managed) {
                if ($Action -eq 'remove') { continue }
                $seen += $name
            }
            $result.Add($entry)
        }
    }
    if ($Action -eq 'add') {
        foreach ($directory in $managed) {
            if ($directory -notin $seen) { $result.Add($directory) }
        }
    }
    return $result -join ';'
}

if ($MyInvocation.InvocationName -ne '.') {
    $ErrorActionPreference = 'Stop'
    try {
        if (-not $Action) { throw 'Specify add or remove.' }
        $root = Split-Path -Parent $PSScriptRoot
        $key = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey(
            'SYSTEM\CurrentControlSet\Control\Session Manager\Environment', $true)
        if (-not $key) { throw 'Cannot open the machine environment registry key.' }
        try {
            $current = $key.GetValue('Path', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
            if ($null -ne $current) {
                $kind = $key.GetValueKind('Path')
                if ($kind -notin @('String', 'ExpandString')) { throw 'Unexpected PATH registry type.' }
            }
            $updated = Get-SunshineMachinePath -CurrentPath $current -InstallDirectory $root -Action $Action
            if ($updated -cne [string]$current) {
                $key.SetValue('Path', $updated, $kind)
            }
        }
        finally { $key.Dispose() }
        exit 0
    }
    catch {
        Write-Host "Sunshine 3D PATH update failed. $($_.Exception.Message)"
        exit 1
    }
}
