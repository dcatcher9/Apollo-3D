# Per-user native messaging for the unpacked Sunshine 3D extension.
[CmdletBinding()]
param([switch]$Unregister)
$ErrorActionPreference = 'Stop'
$name = 'org.sunshine3d.video'
$extensionId = 'jhlopembimeeidmidpohkbddnjlpkgpc'
$bridge = Join-Path $PSScriptRoot 'sunshine-video-bridge.exe'
$folder = Join-Path $env:LOCALAPPDATA 'Sunshine3D\Browser'
$manifest = Join-Path $folder "$name.json"
$keys = @("HKCU:\Software\Google\Chrome\NativeMessagingHosts\$name",
          "HKCU:\Software\Microsoft\Edge\NativeMessagingHosts\$name")
foreach ($key in $keys) {
    if (Test-Path -LiteralPath $key) {
        $existing = (Get-Item -LiteralPath $key).GetValue('')
        if ($existing -and $existing -ne $manifest) { throw "Another registration owns $key" }
    }
}
if ($Unregister) {
    foreach ($key in $keys) {
        if ((Test-Path -LiteralPath $key) -and (Get-Item -LiteralPath $key).GetValue('') -eq $manifest) {
            (Get-Item -LiteralPath $key).DeleteValue('')
        }
    }
    if (Test-Path -LiteralPath $manifest) { Remove-Item -LiteralPath $manifest }
    return
}
if (!(Test-Path -LiteralPath $bridge -PathType Leaf)) { throw "Missing $bridge" }
$null = New-Item -ItemType Directory -Path $folder -Force
$config = [ordered]@{
    name = $name
    description = 'Sunshine 3D local video geometry'
    path = $bridge
    type = 'stdio'
    allowed_origins = @("chrome-extension://$extensionId/")
}
[IO.File]::WriteAllText($manifest, ($config | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
foreach ($key in $keys) {
    if (!(Test-Path -LiteralPath $key)) { $null = New-Item -Path $key -Force }
    Set-Item -LiteralPath $key -Value $manifest
    if ((Get-Item -LiteralPath $key).GetValue('') -ne $manifest) { throw "Registration failed for $key" }
    Write-Output "Registered $key"
}
Write-Output "Load unpacked from $(Join-Path $PSScriptRoot 'browser-extension')"
