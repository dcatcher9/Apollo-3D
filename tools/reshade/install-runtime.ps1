# SPDX-License-Identifier: GPL-3.0-only
# Fresh ReShade setup, or with -Upgrade the replacement of the official runtime an earlier version
# of this script pinned. A game loads these files on its next launch.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $GameExecutable,
    [string] $SetupArchive,
    [string] $CacheDirectory = (Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Sunshine3D\cache\ReShade'),
    [switch] $Upgrade
)
$ErrorActionPreference = 'Stop'
# PowerShell 7's inherited PSModulePath must not hide 5.1's Get-FileHash (install.ps1).
if ($PSVersionTable.PSEdition -ne 'Core') {
    Import-Module -Name (Join-Path $PSHOME 'Modules\Microsoft.PowerShell.Utility\Microsoft.PowerShell.Utility.psd1')
}
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$reshadeVersion = '6.9.1'
$setupName = "ReShade_Setup_${reshadeVersion}_Addon.exe"
$setupUri = "https://reshade.me/downloads/$setupName"
$setupHash = 'BBC176D567B1C4F68B91F1362FB24F3F607104A494F431D99427C2D819551F5A'
# The ReShade64.dll of that setup, and those of the setups pinned before it (6.8.0).
$runtimeHash = 'DF86E94E6ED75C8CC19866A33064CA6467E6122F8BCDB595F8D234241540852B'
$earlierRuntimeHashes = @('0CEE63F9C9F13F3AC909C5B4903F4DBB4B719A7AB3B4F13B0DEAF83C814B94F7')
# DLL names that a game loads from its own folder. Beside a graphics DLL there is no fresh setup:
# another injector owns the game's picture. The others belong to mod and script loaders, which stay
# as they are. The host has the same two lists (src/platform/windows/game3d_installation.h).
$proxyNames = @('dxgi.dll','d3d9.dll','d3d10.dll','d3d10_1.dll','d3d11.dll','d3d12.dll','opengl32.dll','d3d8.dll')
$loaderNames = @('dinput8.dll','version.dll','winmm.dll','dsound.dll')

function Assert-Native64Pe([string] $Path, [bool] $RequireDll) {
    $stream = [IO.File]::OpenRead($Path)
    $reader = [IO.BinaryReader]::new($stream)
    try {
        if ($stream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5a4d) { throw "Not a Windows PE image: $Path" }
        $stream.Position = 0x3c
        $header = $reader.ReadInt32()
        if ($header -lt 64 -or $header -gt $stream.Length - 26) { throw "Invalid PE header: $Path" }
        $stream.Position = $header
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw "Game 3D requires a native x64 Windows image: $Path"
        }
        $stream.Position = $header + 22
        $characteristics = $reader.ReadUInt16()
        if ($RequireDll -and ($characteristics -band 0x2000) -eq 0) { throw "ReShade payload is not a DLL: $Path" }
        if ($reader.ReadUInt16() -ne 0x20b) { throw "Game 3D requires a PE32+ image: $Path" }
    } finally {
        $reader.Dispose()
        $stream.Dispose()
    }
}

function Assert-NoAntiCheat([string] $Directory) {
    # Kernel anti-cheat files/folders inside the game's folder or up to four parents (the game
    # root of Unreal-style Binaries\Win64 layouts, at most its library folder). The host's
    # inspection applies the same markers and walk. Program Files, the Windows directory and a
    # volume root hold the anti-cheat services' own installs and unrelated libraries; the walk
    # stops before them and never enters sibling folders.
    $markers = @('EasyAntiCheat*','BattlEye*','EAAntiCheat*','XIGNCODE*','AntiCheatExpert*','HoYoKProtect*','mhyprot*',
        'start_protected_game.exe','GameGuard','randgrid.sys','*_BE.exe')
    $sharedRoots = @([Environment]::GetFolderPath('ProgramFiles'), [Environment]::GetFolderPath('ProgramFilesX86'),
        $env:ProgramW6432, [Environment]::GetFolderPath('Windows')) | Where-Object { $_ } |
        ForEach-Object { [IO.Path]::GetFullPath($_).TrimEnd('\') }
    $current = [IO.Path]::GetFullPath($Directory)
    for ($level = 0; $level -lt 5 -and $current; ++$level) {
        $current = $current.TrimEnd('\')
        if ($current.Length -le [IO.Path]::GetPathRoot($current + '\').TrimEnd('\').Length -or $sharedRoots -icontains $current) { break }
        try { $names = @([IO.Directory]::EnumerateFileSystemEntries($current + '\') | ForEach-Object { [IO.Path]::GetFileName($_) }) }
        catch { throw "The game's folders could not be checked for anti-cheat ($current); automatic runtime installation is not offered." }
        foreach ($name in $names) {
            foreach ($marker in $markers) {
                if ($name -like $marker) {
                    throw "Anti-cheat detected ($name in $current); ReShade is not installed automatically for this game."
                }
            }
        }
        $current = [IO.Path]::GetDirectoryName($current)
    }
}

function Get-OtherLoader([string] $Directory) {
    @($loaderNames | Where-Object { Test-Path -LiteralPath (Join-Path $Directory $_) -PathType Leaf })
}

function Assert-FreshTarget([string] $Directory) {
    # ReShade can run as dinput8.dll too, and a second ReShade in one game refuses to load.
    $reshade = @(Get-OtherLoader $Directory | Where-Object {
        [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $Directory $_)).ProductName -ieq 'ReShade'
    })
    foreach ($name in (@('ReShade.ini') + $proxyNames + $reshade)) {
        $existing = Join-Path $Directory $name
        if (Test-Path -LiteralPath $existing) {
            throw "Existing ReShade configuration or proxy prevents automatic runtime installation: $existing. Existing files are never replaced; use ReShade setup manually for this game."
        }
    }
    # A preset and shader directory may remain after an old runtime was removed.
    # They do not load ReShade and must not block fresh runtime setup. Leave the
    # preset untouched here; the add-on installer backs it up before it changes it.
    $preset = Get-Item -LiteralPath (Join-Path $Directory 'ReShadePreset.ini') -Force -ErrorAction SilentlyContinue
    if ($preset -and ($preset.PSIsContainer -or ($preset.Attributes -band [IO.FileAttributes]::ReparsePoint))) {
        throw "Existing ReShade preset must be a regular file for automatic runtime installation: $($preset.FullName). Existing files are never replaced; resolve the preset path before installing."
    }
}

function Assert-PinnedArchive([string] $Path) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf) -or
        (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ine $setupHash) {
        throw "ReShade setup SHA-256 verification failed. Only the pinned official $reshadeVersion full-add-on setup is accepted."
    }
}

function Assert-CompatibleGame([string] $Name) {
    # The official installer consults this same list. It may only restrict our actual detected
    # executable; remote InstallTarget entries never redirect writes into another directory.
    $cache = [IO.Path]::GetFullPath($CacheDirectory)
    $compatibility = Join-Path $cache 'Compatibility.ini'
    $temporary = Join-Path $cache ('reshade-compatibility-' + [guid]::NewGuid().ToString('N') + '.tmp')
    $cached = Get-Item -LiteralPath $compatibility -ErrorAction SilentlyContinue
    if (-not $cached -or $cached.LastWriteTimeUtc -lt [DateTime]::UtcNow.AddDays(-1)) {
        $previousTls = [Net.ServicePointManager]::SecurityProtocol
        try {
            [void][IO.Directory]::CreateDirectory($cache)
            [Net.ServicePointManager]::SecurityProtocol = $previousTls -bor [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -UseBasicParsing -Uri 'https://raw.githubusercontent.com/crosire/reshade-shaders/list/Compatibility.ini' -OutFile $temporary -TimeoutSec 10
            if ((Get-Item -LiteralPath $temporary).Length -gt 1MB) { throw 'ReShade compatibility list is unexpectedly large.' }
            if (Test-Path -LiteralPath $compatibility -PathType Leaf) { [IO.File]::Replace($temporary, $compatibility, [NullString]::Value) }
            else { [IO.File]::Move($temporary, $compatibility) }
        } catch {
            # Match official setup's offline fallback. An existing cached restriction remains
            # authoritative even when refreshing it failed.
            Write-Warning 'The official ReShade compatibility list could not be refreshed; using cached information when available.'
        } finally {
            [Net.ServicePointManager]::SecurityProtocol = $previousTls
            if (Test-Path -LiteralPath $temporary -PathType Leaf) { Remove-Item -LiteralPath $temporary -Force }
        }
    }
    if (-not (Test-Path -LiteralPath $compatibility -PathType Leaf)) { return }
    if ((Get-Item -LiteralPath $compatibility).Length -gt 1MB) { throw 'ReShade compatibility list is unexpectedly large.' }
    $matching = $false
    $forcedApi = $false
    $renderApi = ''
    foreach ($line in [IO.File]::ReadAllLines($compatibility)) {
        $text = $line.Trim().TrimStart([char]0xfeff)
        if (-not $text -or $text[0] -in @('#',';')) { continue }
        if ($text -match '^\[([^\]]+)\]') { $matching = $Matches[1] -ieq $Name; continue }
        if (-not $matching -or $text -notmatch '^([^=]+)=(.*)$') { continue }
        $key = $Matches[1].Trim()
        $value = $Matches[2].Trim()
        if ($key -ieq 'Banned' -and $value -eq '1') {
            throw "Official ReShade compatibility information blocks installation for $Name (Banned=1)."
        }
        if ($key -ieq 'ForceInstallApi' -and $value -eq '1') { $forcedApi = $true }
        if ($key -ieq 'RenderApi') { $renderApi = $value }
        if ($key -ieq 'InstallTarget' -and $value -and $value -notin @('.','.\','./')) {
            throw "ReShade requires a different installation layout for $Name. Automatic setup uses only the detected executable directory; use official ReShade setup manually."
        }
        if ($key -ieq 'RenderApi' -and $value -and $value -notin @('DXGI','D3D11','D3D12')) {
            throw "Official ReShade compatibility information names unsupported $value rendering for $Name. Game 3D requires Direct3D 11 or 12."
        }
    }
    if ($forcedApi -and $renderApi -ine 'DXGI') {
        throw "ReShade requires a specific graphics API proxy for $Name. Use official ReShade setup manually for this game."
    }
}

function Get-PinnedArchive {
    if ($SetupArchive) {
        $archive = (Get-Item -LiteralPath $SetupArchive -ErrorAction Stop).FullName
        Assert-PinnedArchive $archive
        return $archive
    }
    $cache = [IO.Path]::GetFullPath($CacheDirectory)
    $archive = Join-Path $cache $setupName
    if ((Test-Path -LiteralPath $archive -PathType Leaf) -and
        (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ieq $setupHash) {
        return $archive
    }
    [void][IO.Directory]::CreateDirectory($cache)
    $temporary = Join-Path $cache ('reshade-download-' + [guid]::NewGuid().ToString('N') + '.tmp')
    $previousTls = [Net.ServicePointManager]::SecurityProtocol
    try {
        [Net.ServicePointManager]::SecurityProtocol = $previousTls -bor [Net.SecurityProtocolType]::Tls12
        Invoke-WebRequest -UseBasicParsing -Uri $setupUri -OutFile $temporary -TimeoutSec 60
        Assert-PinnedArchive $temporary
        try {
            if (Test-Path -LiteralPath $archive -PathType Leaf) {
                if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ine $setupHash) {
                    [IO.File]::Replace($temporary, $archive, [NullString]::Value)
                }
            } else { [IO.File]::Move($temporary, $archive) }
        }
        catch {
            # A concurrent host may have populated the same cache. Never replace its file;
            # accept it only after independently verifying the same pinned digest.
            if (-not (Test-Path -LiteralPath $archive -PathType Leaf)) { throw }
            Assert-PinnedArchive $archive
        }
        Assert-PinnedArchive $archive
        return $archive
    } finally {
        [Net.ServicePointManager]::SecurityProtocol = $previousTls
        if (Test-Path -LiteralPath $temporary -PathType Leaf) { Remove-Item -LiteralPath $temporary -Force }
    }
}

function Write-RuntimePayload([string] $Archive, [string] $Destination) {
    Add-Type -AssemblyName System.IO.Compression
    $bytes = [IO.File]::ReadAllBytes($Archive)
    $offset = -1
    # Match the official setup's appended ZIP discovery: its payload starts at a 512-byte
    # aligned local-file header. Do not execute the installer or load the extracted DLL.
    for ($index = 0; $index -le $bytes.Length - 4; $index += 512) {
        if ($bytes[$index] -eq 0x50 -and $bytes[$index+1] -eq 0x4b -and
            $bytes[$index+2] -eq 3 -and $bytes[$index+3] -eq 4) { $offset = $index; break }
    }
    if ($offset -lt 0) { throw 'The verified ReShade setup has no appended ZIP payload.' }
    $memory = [IO.MemoryStream]::new($bytes, $offset, $bytes.Length - $offset, $false)
    $zip = $null
    try {
        $zip = [IO.Compression.ZipArchive]::new($memory, [IO.Compression.ZipArchiveMode]::Read)
        $entries = @($zip.Entries | Where-Object { $_.FullName -ceq 'ReShade64.dll' })
        if ($entries.Count -ne 1) { throw 'ReShade setup must contain exactly one ReShade64.dll.' }
        $input = $entries[0].Open()
        $output = $null
        try {
            $output = [IO.File]::Open($Destination, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
            $input.CopyTo($output)
            $output.Flush($true)
        } finally {
            if ($output) { $output.Dispose() }
            $input.Dispose()
        }
    } finally {
        if ($zip) { $zip.Dispose() }
        $memory.Dispose()
    }
    Assert-Native64Pe $Destination $true
    if ((Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash -ine $runtimeHash) {
        throw "Extracted payload is not the expected ReShade $reshadeVersion x64 runtime."
    }
}

function Update-InstalledRuntime([string] $Directory) {
    # Only the exact official file of a version this script pinned before, whoever put it there:
    # any other ReShade is the user's to update. The configuration, presets and the add-on stay as
    # they are. The previous runtime stays beside the new one, as the host keeps a replaced add-on.
    $runtime = Join-Path $Directory 'dxgi.dll'
    if (-not (Test-Path -LiteralPath $runtime -PathType Leaf)) { throw "There is no ReShade runtime to upgrade: $runtime" }
    $installedHash = (Get-FileHash -LiteralPath $runtime -Algorithm SHA256).Hash
    if ($installedHash -ieq $runtimeHash) {
        Write-Output "ReShade $reshadeVersion is already installed for $($game.Name)."
        return
    }
    if ($earlierRuntimeHashes -inotcontains $installedHash) {
        throw "$runtime is not the unmodified official ReShade an earlier Sunshine setup used, so it is not replaced. Update it with ReShade's own setup."
    }
    # A loaded DLL refuses this handle, and so does a file being copied or scanned.
    try { [IO.File]::Open($runtime, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None).Dispose() }
    catch { throw "The game must be closed before its ReShade runtime can be upgraded: $runtime" }
    $archive = Get-PinnedArchive
    $temporary = Join-Path $Directory ('Sunshine3D-runtime-' + [guid]::NewGuid().ToString('N') + '.tmp')
    $backup = $runtime + '.previous'
    try {
        Write-RuntimePayload $archive $temporary
        [IO.File]::Replace($temporary, $runtime, $backup)
        if ((Get-FileHash -LiteralPath $runtime -Algorithm SHA256).Hash -ine $runtimeHash) { throw 'ReShade publication verification failed.' }
    } catch {
        $failure = $_
        try {
            if ((Test-Path -LiteralPath $backup -PathType Leaf) -and
                (Get-FileHash -LiteralPath $backup -Algorithm SHA256).Hash -ieq $installedHash) {
                [IO.File]::Copy($backup, $runtime, $true)
            }
        } catch { throw "ReShade upgrade failed: $($failure.Exception.Message). The previous runtime is still at ${backup}: $($_.Exception.Message)" }
        throw $failure
    } finally {
        if (Test-Path -LiteralPath $temporary -PathType Leaf) { Remove-Item -LiteralPath $temporary -Force }
    }
    Write-Output "Upgraded ReShade to $reshadeVersion with full add-on support for $($game.Name). The previous runtime is $backup."
}

$game = Get-Item -LiteralPath $GameExecutable -ErrorAction Stop
if ($game.PSIsContainer -or $game.Extension -ine '.exe') { throw 'GameExecutable must name the actual game EXE.' }
Assert-Native64Pe $game.FullName $false
$gameDirectory = $game.DirectoryName
if ($Upgrade) {
    Update-InstalledRuntime $gameDirectory
    return
}
Assert-NoAntiCheat $gameDirectory
Assert-FreshTarget $gameDirectory
Assert-CompatibleGame $game.Name
$archive = Get-PinnedArchive
$runtimeDestination = Join-Path $gameDirectory 'dxgi.dll'
$configurationDestination = Join-Path $gameDirectory 'ReShade.ini'
$runtimeTemporary = Join-Path $gameDirectory ('Sunshine3D-runtime-' + [guid]::NewGuid().ToString('N') + '.tmp')
$configurationTemporary = Join-Path $gameDirectory ('Sunshine3D-config-' + [guid]::NewGuid().ToString('N') + '.tmp')
$created = [Collections.Generic.List[object]]::new()
try {
    Write-RuntimePayload $archive $runtimeTemporary
    $configuration = "[ADDON]`r`nAddonPath=.`r`n`r`n[SUNSHINE_GAME3D]`r`nEnabled=1`r`n"
    $configurationBytes = [Text.UTF8Encoding]::new($false).GetBytes($configuration)
    $configurationFile = [IO.File]::Open($configurationTemporary, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    try { $configurationFile.Write($configurationBytes, 0, $configurationBytes.Length); $configurationFile.Flush($true) }
    finally { $configurationFile.Dispose() }
    $configurationHash = (Get-FileHash -LiteralPath $configurationTemporary -Algorithm SHA256).Hash
    Assert-FreshTarget $gameDirectory
    # Publish the config before the proxy so a next launch cannot load our runtime with a
    # half-written configuration. File.Move is create-new on Windows PowerShell/.NET Framework.
    [IO.File]::Move($configurationTemporary, $configurationDestination)
    $created.Add(@{Path=$configurationDestination; Hash=$configurationHash})
    [IO.File]::Move($runtimeTemporary, $runtimeDestination)
    $created.Add(@{Path=$runtimeDestination; Hash=$runtimeHash})
    if ((Get-FileHash -LiteralPath $runtimeDestination -Algorithm SHA256).Hash -ine $runtimeHash -or
        (Get-FileHash -LiteralPath $configurationDestination -Algorithm SHA256).Hash -cne $configurationHash) {
        throw 'ReShade publication verification failed.'
    }
} catch {
    $failure = $_
    $restoreFailures = [Collections.Generic.List[string]]::new()
    foreach ($entry in $created) {
        try {
            if (Test-Path -LiteralPath $entry.Path -PathType Leaf) {
                if ((Get-FileHash -LiteralPath $entry.Path -Algorithm SHA256).Hash -ine $entry.Hash) {
                    throw 'The newly created file was changed externally; preserving it.'
                }
                Remove-Item -LiteralPath $entry.Path -Force
            }
        } catch { $restoreFailures.Add($entry.Path + ': ' + $_.Exception.Message) }
    }
    if ($restoreFailures.Count) { throw "ReShade setup failed: $($failure.Exception.Message). Rollback: $($restoreFailures -join '; ')" }
    throw $failure
} finally {
    foreach ($temporary in @($runtimeTemporary, $configurationTemporary)) {
        if (Test-Path -LiteralPath $temporary -PathType Leaf) { Remove-Item -LiteralPath $temporary -Force }
    }
}
Write-Output "Installed official ReShade $reshadeVersion with full add-on support for $($game.Name)."
Write-Output 'ReShade will load on the next game launch. Install the Sunshine 3D add-on before restarting the game.'
if ($loaders = Get-OtherLoader $gameDirectory) {
    Write-Output "Other software in this folder ($($loaders -join ', ')) stays as it is. If the game does not start with both, delete dxgi.dll and ReShade.ini from the folder."
}
