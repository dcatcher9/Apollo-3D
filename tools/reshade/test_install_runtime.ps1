# SPDX-License-Identifier: GPL-3.0-only
# Pester 3/4 filesystem fixtures; never executes a game, vendor installer or runtime DLL.
param(
    # The official setup; without one, the copy in the installer's own download cache.
    [string] $SetupArchive,
    # Runs this file in Pester and exits with the outcome: 77 (skipped) without Pester or the setup.
    [switch] $Run
)
$ErrorActionPreference = 'Stop'
# PowerShell 7's inherited PSModulePath must not hide 5.1's Get-FileHash (install.ps1).
if ($PSVersionTable.PSEdition -ne 'Core') {
    Import-Module -Name (Join-Path $PSHOME 'Modules\Microsoft.PowerShell.Utility\Microsoft.PowerShell.Utility.psd1')
}
if (-not $SetupArchive) {
    $SetupArchive = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Sunshine3D\cache\ReShade\ReShade_Setup_6.9.1_Addon.exe'
}
if ($Run) {
    $pester = Get-Module -ListAvailable -Name Pester | Where-Object { $_.Version.Major -in 3, 4 } | Sort-Object Version | Select-Object -Last 1
    if (-not $pester) { 'SKIP Pester 3 or 4 is not installed'; exit 77 }
    if (-not (Test-Path -LiteralPath $SetupArchive -PathType Leaf)) { "SKIP no official ReShade setup at $SetupArchive"; exit 77 }
    Import-Module -Name $pester.Path
    $result = Invoke-Pester -Script @{ Path = $PSCommandPath; Parameters = @{ SetupArchive = $SetupArchive } } -PassThru
    exit [int]($result.FailedCount -gt 0 -or $result.TotalCount -eq 0)
}
$script:runtimeInstaller = Join-Path $PSScriptRoot 'install-runtime.ps1'
$script:originalHash = Get-Command Get-FileHash
$script:officialArchive = (Get-Item -LiteralPath $SetupArchive -ErrorAction Stop).FullName
$script:pinnedHash = 'BBC176D567B1C4F68B91F1362FB24F3F607104A494F431D99427C2D819551F5A'
$script:pinnedRuntimeHash = 'DF86E94E6ED75C8CC19866A33064CA6467E6122F8BCDB595F8D234241540852B'
# The runtime of the setup pinned before (6.8.0), which -Upgrade replaces.
$script:earlierRuntimeHash = '0CEE63F9C9F13F3AC909C5B4903F4DBB4B719A7AB3B4F13B0DEAF83C814B94F7'
if ((Get-FileHash -LiteralPath $script:officialArchive -Algorithm SHA256).Hash -cne $script:pinnedHash) {
    throw 'Runtime tests require the unmodified pinned official full-add-on archive.'
}

function New-RuntimeFixture([string] $Name = 'Fixture Game.exe') {
    # Three fixture parents keep the anti-cheat walk (game folder and four parents) inside
    # TestDrive, whose own entries are other fixtures' library folders.
    $library = Join-Path $TestDrive ([guid]::NewGuid().ToString('N') + ' library')
    $root = Join-Path $library 'steamapps\common\game with spaces'
    [void][IO.Directory]::CreateDirectory($root)
    $game = Join-Path $root $Name
    Copy-Item -LiteralPath (Join-Path $env:SystemRoot 'System32\where.exe') -Destination $game
    $cache = Join-Path $root 'download cache'
    [void][IO.Directory]::CreateDirectory($cache)
    [IO.File]::WriteAllText((Join-Path $cache 'Compatibility.ini'), '[Other Game.exe]')
    return @{Library=$library; Root=$root; Game=$game; Cache=$cache}
}

Describe 'Fresh ReShade runtime installation' {
    It 'refuses kernel anti-cheat games before downloading or writing' {
        Mock Invoke-WebRequest { throw 'No download is allowed for an anti-cheat game.' }
        foreach ($marker in @(@{Name='EasyAntiCheat'; Directory=$true}, @{Name='EasyAntiCheat_EOS_Setup.exe'},
                @{Name='start_protected_game.exe'}, @{Name='BattlEye'; Directory=$true}, @{Name='DayZ_BE.exe'},
                @{Name='EAAntiCheat.GameServiceLauncher.exe'})) {
            # Unreal-style layout: the marker sits at the game root, three folders above the EXE.
            $fixture = New-RuntimeFixture
            $binaries = Join-Path $fixture.Root 'Project\Binaries\Win64'
            [void][IO.Directory]::CreateDirectory($binaries)
            $shipping = Join-Path $binaries 'Project-Win64-Shipping.exe'
            Copy-Item -LiteralPath $fixture.Game -Destination $shipping
            $path = Join-Path $fixture.Root $marker.Name
            if ($marker.Directory) { [void][IO.Directory]::CreateDirectory($path) } else { [IO.File]::WriteAllText($path, 'MARKER') }
            foreach ($game in @($fixture.Game, $shipping)) {
                { & $script:runtimeInstaller -GameExecutable $game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'Anti-cheat detected'
                (Test-Path -LiteralPath (Join-Path (Split-Path -Parent $game) 'dxgi.dll')) | Should Be $false
                (Test-Path -LiteralPath (Join-Path (Split-Path -Parent $game) 'ReShade.ini')) | Should Be $false
            }
        }
        Assert-MockCalled Invoke-WebRequest -Times 0 -Exactly -Scope It
    }

    It 'does not attribute a sibling game or a folder beyond four parents to this game' {
        $fixture = New-RuntimeFixture
        $deep = Join-Path $fixture.Root 'bin'
        [void][IO.Directory]::CreateDirectory($deep)
        $game = Join-Path $deep 'Fixture Game.exe'
        Copy-Item -LiteralPath $fixture.Game -Destination $game
        $sibling = Join-Path (Split-Path -Parent $fixture.Root) 'Online Game'
        [void][IO.Directory]::CreateDirectory((Join-Path $sibling 'EasyAntiCheat'))
        [IO.File]::WriteAllText((Join-Path $sibling 'start_protected_game.exe'), 'SIBLING')
        # bin, game, common, steamapps and the library folder: TestDrive is the fifth parent.
        [IO.File]::WriteAllText((Join-Path $fixture.Library 'Library Readme.txt'), 'NOT A MARKER')
        & $script:runtimeInstaller -GameExecutable $game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache
        (Test-Path -LiteralPath (Join-Path $deep 'dxgi.dll') -PathType Leaf) | Should Be $true
        $second = New-RuntimeFixture
        [IO.File]::WriteAllText((Join-Path $second.Library 'Shooter_BE.exe'), 'MARKER IN THE LIBRARY FOLDER')
        { & $script:runtimeInstaller -GameExecutable $second.Game -SetupArchive $script:officialArchive -CacheDirectory $second.Cache } | Should Throw 'Anti-cheat detected'
        (Test-Path -LiteralPath (Join-Path $second.Root 'dxgi.dll')) | Should Be $false
    }

    It 'extracts the pinned official native x64 runtime without changing the game' {
        $fixture = New-RuntimeFixture
        $before = (Get-FileHash -LiteralPath $fixture.Game).Hash
        & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache
        (Get-FileHash -LiteralPath $fixture.Game).Hash | Should Be $before
        $runtime = Join-Path $fixture.Root 'dxgi.dll'
        (Test-Path -LiteralPath $runtime -PathType Leaf) | Should Be $true
        ([Diagnostics.FileVersionInfo]::GetVersionInfo($runtime)).ProductName | Should Be 'ReShade'
        ([Diagnostics.FileVersionInfo]::GetVersionInfo($runtime)).OriginalFilename | Should Be 'ReShade64.dll'
        ([Diagnostics.FileVersionInfo]::GetVersionInfo($runtime)).ProductVersion | Should Match '^6\.9\.1'
        (Get-FileHash -LiteralPath $runtime).Hash | Should Be $script:pinnedRuntimeHash
        [IO.File]::ReadAllText((Join-Path $fixture.Root 'ReShade.ini')) | Should Match 'Enabled=1'
        @(Get-ChildItem -LiteralPath $fixture.Root -Filter '*.tmp').Count | Should Be 0
    }

    It 'downloads once and reuses the verified persistent cache for another game' {
        $fixture = New-RuntimeFixture
        $second = New-RuntimeFixture
        $archiveForMock = $script:officialArchive
        Mock Invoke-WebRequest ({ param($Uri, $OutFile, $TimeoutSec) Copy-Item -LiteralPath $archiveForMock -Destination $OutFile }.GetNewClosure())
        & $script:runtimeInstaller -GameExecutable $fixture.Game -CacheDirectory $fixture.Cache
        & $script:runtimeInstaller -GameExecutable $second.Game -CacheDirectory $fixture.Cache
        Assert-MockCalled Invoke-WebRequest -Times 1 -Exactly -Scope It -ParameterFilter {
            $Uri -eq 'https://reshade.me/downloads/ReShade_Setup_6.9.1_Addon.exe' -and $TimeoutSec -eq 60
        }
        (Get-FileHash -LiteralPath (Join-Path $fixture.Cache 'ReShade_Setup_6.9.1_Addon.exe')).Hash | Should Be $script:pinnedHash
    }

    It 'redownloads a corrupt cached setup and verifies its replacement' {
        $fixture = New-RuntimeFixture
        [IO.File]::WriteAllText((Join-Path $fixture.Cache 'ReShade_Setup_6.9.1_Addon.exe'), 'CORRUPT CACHE')
        $archiveForMock = $script:officialArchive
        Mock Invoke-WebRequest ({ param($Uri, $OutFile, $TimeoutSec) Copy-Item -LiteralPath $archiveForMock -Destination $OutFile }.GetNewClosure())
        & $script:runtimeInstaller -GameExecutable $fixture.Game -CacheDirectory $fixture.Cache
        Assert-MockCalled Invoke-WebRequest -Times 1 -Exactly -Scope It
        (Get-FileHash -LiteralPath (Join-Path $fixture.Cache 'ReShade_Setup_6.9.1_Addon.exe')).Hash | Should Be $script:pinnedHash
    }

    It 'rejects a substituted explicit setup before creating game files' {
        $fixture = New-RuntimeFixture
        $archive = Join-Path $fixture.Cache 'wrong.exe'
        [IO.File]::WriteAllText($archive, 'NOT THE PINNED OFFICIAL ARCHIVE')
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $archive -CacheDirectory $fixture.Cache } | Should Throw 'SHA-256'
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')) | Should Be $false
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'ReShade.ini')) | Should Be $false
    }

    It 'rejects a substituted download and removes its temporary cache file' {
        $fixture = New-RuntimeFixture
        Mock Invoke-WebRequest { [IO.File]::WriteAllText($OutFile, 'SUBSTITUTED DOWNLOAD') }
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -CacheDirectory $fixture.Cache } | Should Throw 'SHA-256'
        @(Get-ChildItem -LiteralPath $fixture.Cache -Filter '*.tmp').Count | Should Be 0
        (Test-Path -LiteralPath (Join-Path $fixture.Cache 'ReShade_Setup_6.9.1_Addon.exe')) | Should Be $false
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')) | Should Be $false
    }

    It 'preserves every existing proxy and configuration without downloading' {
        Mock Invoke-WebRequest { throw 'No download is allowed for an existing installation.' }
        foreach ($name in @('dxgi.dll','d3d11.dll','d3d12.dll','d3d10.dll','d3d10_1.dll','d3d9.dll','opengl32.dll','d3d8.dll','ReShade.ini')) {
            $fixture = New-RuntimeFixture
            $existing = Join-Path $fixture.Root $name
            [IO.File]::WriteAllText($existing, 'EXISTING USER CONTENT')
            { & $script:runtimeInstaller -GameExecutable $fixture.Game -CacheDirectory $fixture.Cache } | Should Throw 'Existing'
            [IO.File]::ReadAllText($existing) | Should Be 'EXISTING USER CONTENT'
            @(Get-ChildItem -LiteralPath $fixture.Root -File).Count | Should Be 2
        }
        Assert-MockCalled Invoke-WebRequest -Times 0 -Exactly -Scope It
    }

    It 'installs beside a loader of other software, leaves it as it is and names it' {
        $fixture = New-RuntimeFixture
        $loaders = @('dinput8.dll','version.dll','winmm.dll','dsound.dll')
        foreach ($name in $loaders) { [IO.File]::WriteAllText((Join-Path $fixture.Root $name), "LOADER $name") }
        $output = & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache
        (Get-FileHash -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')).Hash | Should Be $script:pinnedRuntimeHash
        foreach ($name in $loaders) { [IO.File]::ReadAllText((Join-Path $fixture.Root $name)) | Should Be "LOADER $name" }
        ($output -join ' ') | Should Match 'dinput8\.dll, version\.dll, winmm\.dll, dsound\.dll'
    }

    It 'refuses a second ReShade beside one that runs under a loader name' {
        $source = New-RuntimeFixture
        & $script:runtimeInstaller -GameExecutable $source.Game -SetupArchive $script:officialArchive -CacheDirectory $source.Cache
        $fixture = New-RuntimeFixture
        Copy-Item -LiteralPath (Join-Path $source.Root 'dxgi.dll') -Destination (Join-Path $fixture.Root 'dinput8.dll')
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'dinput8.dll'
        @(Get-ChildItem -LiteralPath $fixture.Root -File).Count | Should Be 2
    }

    It 'installs beside an orphan preset without changing it or existing shaders' {
        $fixture = New-RuntimeFixture 'bf6.exe'
        $preset = Join-Path $fixture.Root 'ReShadePreset.ini'
        $shaderDirectory = Join-Path $fixture.Root 'reshade-shaders\Shaders'
        [void][IO.Directory]::CreateDirectory($shaderDirectory)
        $shader = Join-Path $shaderDirectory 'Curves.fx'
        [IO.File]::WriteAllBytes($preset, [byte[]](0xef,0xbb,0xbf,0x3b,0x20,0x75,0x73,0x65,0x72,0x0d,0x0a))
        [IO.File]::WriteAllText($shader, 'EXISTING USER SHADER')
        $presetHash = (Get-FileHash -LiteralPath $preset).Hash
        $shaderHash = (Get-FileHash -LiteralPath $shader).Hash
        & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll') -PathType Leaf) | Should Be $true
        (Get-FileHash -LiteralPath $preset).Hash | Should Be $presetHash
        (Get-FileHash -LiteralPath $shader).Hash | Should Be $shaderHash
    }

    It 'rejects directory and reparse preset paths before downloading' {
        Mock Invoke-WebRequest { throw 'No download is allowed for an unsafe preset path.' }
        $directoryFixture = New-RuntimeFixture
        $directoryPreset = Join-Path $directoryFixture.Root 'ReShadePreset.ini'
        [void][IO.Directory]::CreateDirectory($directoryPreset)
        { & $script:runtimeInstaller -GameExecutable $directoryFixture.Game -CacheDirectory $directoryFixture.Cache } | Should Throw 'regular file'
        (Test-Path -LiteralPath (Join-Path $directoryFixture.Root 'dxgi.dll')) | Should Be $false
        $reparseFixture = New-RuntimeFixture
        $reparsePreset = Join-Path $reparseFixture.Root 'ReShadePreset.ini'
        $target = Join-Path $TestDrive ([guid]::NewGuid().ToString('N') + ' preset target')
        [void][IO.Directory]::CreateDirectory($target)
        $sentinel = Join-Path $target 'user.ini'
        [IO.File]::WriteAllText($sentinel, 'EXISTING LINK TARGET')
        New-Item -ItemType Junction -Path $reparsePreset -Target $target | Out-Null
        try {
            ([bool]((Get-Item -LiteralPath $reparsePreset -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) | Should Be $true
            { & $script:runtimeInstaller -GameExecutable $reparseFixture.Game -CacheDirectory $reparseFixture.Cache } | Should Throw 'regular file'
            (Test-Path -LiteralPath (Join-Path $reparseFixture.Root 'dxgi.dll')) | Should Be $false
            [IO.File]::ReadAllText($sentinel) | Should Be 'EXISTING LINK TARGET'
        } finally {
            # Remove the junction itself without traversing its target.
            [IO.Directory]::Delete($reparsePreset)
        }
        Assert-MockCalled Invoke-WebRequest -Times 0 -Exactly -Scope It
    }

    It 'backs up and migrates an orphan preset through the native add-on installer' {
        $fixture = New-RuntimeFixture 'bf6.exe'
        $preset = Join-Path $fixture.Root 'ReShadePreset.ini'
        $presetBefore = "Techniques=Curves@Curves.fx,SuperDepth3D@SuperDepth3D.fx`r`nPreprocessorDefinitions=USER_MACRO=7`r`n`r`n[SuperDepth3D.fx]`r`nDepth_Adjustment=37.25`r`nDepth_Map_View=2`r`n`r`n[Curves.fx]`r`nContrast=0.42`r`n"
        [IO.File]::WriteAllText($preset, $presetBefore, [Text.UTF8Encoding]::new($false))
        $presetHash = (Get-FileHash -LiteralPath $preset).Hash
        $gameHash = (Get-FileHash -LiteralPath $fixture.Game).Hash
        $package = Join-Path $TestDrive ([guid]::NewGuid().ToString('N') + ' addon package')
        [void][IO.Directory]::CreateDirectory($package)
        [IO.File]::WriteAllText((Join-Path $package 'SunshineSBS.addon64'), 'UNEXECUTED ADDON FIXTURE')
        [IO.File]::WriteAllText((Join-Path $package 'SunshineSBS-LICENSES.txt'), 'ADDON LICENSE FIXTURE')
        & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache
        (Get-FileHash -LiteralPath $preset).Hash | Should Be $presetHash
        & (Join-Path $PSScriptRoot 'install.ps1') -GameExecutable $fixture.Game -AddonDirectory $package
        $presetAfter = [IO.File]::ReadAllText($preset)
        $presetAfter.Replace('Techniques=Curves@Curves.fx', 'Techniques=Curves@Curves.fx,SuperDepth3D@SuperDepth3D.fx') | Should Be $presetBefore
        $configuration = [IO.File]::ReadAllText((Join-Path $fixture.Root 'ReShade.ini'))
        $configuration | Should Match 'DisabledAddons=Generic Depth'
        $configuration | Should Match 'PresetPath=\.\\ReShadePreset\.ini'
        (Get-FileHash -LiteralPath $fixture.Game).Hash | Should Be $gameHash
        (Get-FileHash -LiteralPath (Join-Path $fixture.Root 'SunshineSBS.addon64')).Hash | Should Be (Get-FileHash -LiteralPath (Join-Path $package 'SunshineSBS.addon64')).Hash
        $manifests = @(Get-ChildItem -LiteralPath (Join-Path $fixture.Root 'Sunshine3D-backups') -Filter manifest.json -Recurse)
        $manifests.Count | Should Be 1
        $manifest = [IO.File]::ReadAllText($manifests[0].FullName) | ConvertFrom-Json
        $presetBackup = @($manifest | Where-Object { $_.path -eq $preset })
        $presetBackup.Count | Should Be 1
        $presetBackup[0].existed | Should Be $true
        (Get-FileHash -LiteralPath $presetBackup[0].backup).Hash | Should Be $presetHash
    }

    It 'honors official banned-game restrictions even in cached compatibility data' {
        $fixture = New-RuntimeFixture
        [IO.File]::WriteAllText((Join-Path $fixture.Cache 'Compatibility.ini'), "[fixture game.EXE]`nBanned=1`n")
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'Banned=1'
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')) | Should Be $false
    }

    It 'does not redirect installation using remote compatibility paths' {
        $fixture = New-RuntimeFixture
        [IO.File]::WriteAllText((Join-Path $fixture.Cache 'Compatibility.ini'), "[Fixture Game.exe]`nInstallTarget=..\Elsewhere`n")
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'different installation layout'
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')) | Should Be $false
    }

    It 'rejects incompatible official render APIs' {
        $fixture = New-RuntimeFixture
        [IO.File]::WriteAllText((Join-Path $fixture.Cache 'Compatibility.ini'), "[Fixture Game.exe]`nRenderApi=Vulkan`n")
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'unsupported'
    }

    It 'preserves games whose official compatibility requires a specific graphics proxy' {
        $fixture = New-RuntimeFixture
        $before = (Get-FileHash -LiteralPath $fixture.Game).Hash
        [IO.File]::WriteAllText((Join-Path $fixture.Cache 'Compatibility.ini'), "[Fixture Game.exe]`nForceInstallApi=1`nRenderApi=D3D12`n")
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'specific graphics API proxy'
        (Get-FileHash -LiteralPath $fixture.Game).Hash | Should Be $before
        @(Get-ChildItem -LiteralPath $fixture.Root -File).Count | Should Be 1
    }

    It 'retains cached banned restrictions when compatibility refresh fails' {
        $fixture = New-RuntimeFixture
        $compatibility = Join-Path $fixture.Cache 'Compatibility.ini'
        [IO.File]::WriteAllText($compatibility, "[Fixture Game.exe]`nBanned=1`n")
        (Get-Item -LiteralPath $compatibility).LastWriteTimeUtc = [DateTime]::UtcNow.AddDays(-2)
        Mock Invoke-WebRequest { throw 'OFFLINE FIXTURE' }
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache -WarningAction SilentlyContinue } | Should Throw 'Banned=1'
        Assert-MockCalled Invoke-WebRequest -Times 1 -Exactly -Scope It -ParameterFilter { $TimeoutSec -eq 10 }
    }

    It 'rejects non-native executable fixtures before setup' {
        $fixture = New-RuntimeFixture
        [IO.File]::WriteAllText($fixture.Game, 'NOT A WINDOWS PE FILE')
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'PE image'
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')) | Should Be $false
    }

    It 'rolls back its own published files after publication verification fails' {
        $fixture = New-RuntimeFixture
        $preset = Join-Path $fixture.Root 'ReShadePreset.ini'
        [IO.File]::WriteAllText($preset, 'EXISTING USER PRESET')
        $presetHash = (Get-FileHash -LiteralPath $preset).Hash
        $originalHash = Get-Command Get-FileHash
        $failureState = @{Injected=$false}
        Mock Get-FileHash ({
            param($LiteralPath, $Algorithm)
            if ([IO.Path]::GetFileName($LiteralPath) -eq 'dxgi.dll' -and -not $failureState.Injected) {
                $failureState.Injected = $true
                throw 'SIMULATED PUBLICATION READ FAILURE'
            }
            & $originalHash -LiteralPath $LiteralPath -Algorithm SHA256
        }.GetNewClosure())
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache } | Should Throw 'SIMULATED PUBLICATION READ FAILURE'
        $failureState.Injected | Should Be $true
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')) | Should Be $false
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'ReShade.ini')) | Should Be $false
        (Get-FileHash -LiteralPath $preset).Hash | Should Be $presetHash
        @(Get-ChildItem -LiteralPath $fixture.Root -Filter '*.tmp').Count | Should Be 0
        @(Get-ChildItem -LiteralPath $fixture.Root -File).Count | Should Be 2
    }

}

# A mock lives until its Describe ends in Pester 3, so the upgrade cases have their own.
Describe 'Upgrade of an installed ReShade runtime' {
    # A game folder with a runtime an earlier setup installed. The 6.8.0 file itself is not needed:
    # Get-FileHash reports its digest for a file that holds these bytes, wherever it is moved.
    function New-EarlierRuntimeFixture([string] $Content = 'EARLIER SUNSHINE RUNTIME') {
        $fixture = New-RuntimeFixture
        [IO.File]::WriteAllText((Join-Path $fixture.Root 'dxgi.dll'), $Content)
        [IO.File]::WriteAllText((Join-Path $fixture.Root 'ReShade.ini'), "[SUNSHINE_GAME3D]`r`nStrength=37.25`r`n")
        [IO.File]::WriteAllText((Join-Path $fixture.Root 'SunshineSBS.addon64'), 'INSTALLED ADDON')
        return $fixture
    }
    function New-EarlierHashMock([hashtable] $FailAfterPublication = @{}) {
        $originalHash = $script:originalHash
        $earlier = $script:earlierRuntimeHash
        return {
            param($LiteralPath, $Algorithm)
            $value = & $originalHash -LiteralPath $LiteralPath -Algorithm SHA256
            if ((Get-Item -LiteralPath $LiteralPath).Length -eq 24) { return [pscustomobject]@{Hash=$earlier} }
            if ($FailAfterPublication.Enabled -and [IO.Path]::GetFileName($LiteralPath) -eq 'dxgi.dll') {
                $FailAfterPublication.Enabled = $false
                throw 'SIMULATED PUBLICATION READ FAILURE'
            }
            return $value
        }.GetNewClosure()
    }

    It 'upgrades only the runtime an earlier setup installed and keeps it as the backup' {
        $fixture = New-EarlierRuntimeFixture
        # A game that installed an anti-cheat since, or an official restriction, does not matter:
        # the folder already loads this runtime.
        [IO.File]::WriteAllText((Join-Path $fixture.Root 'start_protected_game.exe'), 'MARKER')
        [IO.File]::WriteAllText((Join-Path $fixture.Root 'dxgi.dll.previous'), 'AN OLDER BACKUP')
        $configuration = [IO.File]::ReadAllText((Join-Path $fixture.Root 'ReShade.ini'))
        Mock Get-FileHash (New-EarlierHashMock)
        & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache -Upgrade
        $runtime = Join-Path $fixture.Root 'dxgi.dll'
        ([Diagnostics.FileVersionInfo]::GetVersionInfo($runtime)).ProductVersion | Should Match '^6\.9\.1'
        (Get-FileHash -LiteralPath $runtime).Hash | Should Be $script:pinnedRuntimeHash
        [IO.File]::ReadAllText($runtime + '.previous') | Should Be 'EARLIER SUNSHINE RUNTIME'
        [IO.File]::ReadAllText((Join-Path $fixture.Root 'ReShade.ini')) | Should Be $configuration
        [IO.File]::ReadAllText((Join-Path $fixture.Root 'SunshineSBS.addon64')) | Should Be 'INSTALLED ADDON'
        @(Get-ChildItem -LiteralPath $fixture.Root -Filter '*.tmp').Count | Should Be 0
    }

    It 'does nothing when the pinned runtime is installed already' {
        $fixture = New-RuntimeFixture
        & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache
        $written = (Get-Item -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')).LastWriteTimeUtc
        Mock Invoke-WebRequest { throw 'No download is allowed when nothing changes.' }
        (& $script:runtimeInstaller -GameExecutable $fixture.Game -CacheDirectory $fixture.Cache -Upgrade) | Should Match 'already installed'
        (Get-Item -LiteralPath (Join-Path $fixture.Root 'dxgi.dll')).LastWriteTimeUtc | Should Be $written
        (Test-Path -LiteralPath (Join-Path $fixture.Root 'dxgi.dll.previous')) | Should Be $false
        Assert-MockCalled Invoke-WebRequest -Times 0 -Exactly -Scope It
    }

    It 'never upgrades a runtime Sunshine did not install, a missing one or one in use' {
        Mock Invoke-WebRequest { throw 'No download is allowed for a refused upgrade.' }
        $foreign = New-EarlierRuntimeFixture 'A RUNTIME THE USER INSTALLED'
        { & $script:runtimeInstaller -GameExecutable $foreign.Game -CacheDirectory $foreign.Cache -Upgrade } | Should Throw 'is not the unmodified official ReShade'
        [IO.File]::ReadAllText((Join-Path $foreign.Root 'dxgi.dll')) | Should Be 'A RUNTIME THE USER INSTALLED'
        $missing = New-RuntimeFixture
        { & $script:runtimeInstaller -GameExecutable $missing.Game -CacheDirectory $missing.Cache -Upgrade } | Should Throw 'no ReShade runtime'
        (Test-Path -LiteralPath (Join-Path $missing.Root 'dxgi.dll')) | Should Be $false
        $used = New-EarlierRuntimeFixture
        Mock Get-FileHash (New-EarlierHashMock)
        # The loader's sharing: others may read or rename the file, not write it.
        $handle = [IO.File]::Open((Join-Path $used.Root 'dxgi.dll'), 'Open', 'Read', 'Read, Delete')
        try {
            { & $script:runtimeInstaller -GameExecutable $used.Game -CacheDirectory $used.Cache -Upgrade } | Should Throw 'must be closed'
        } finally { $handle.Dispose() }
        [IO.File]::ReadAllText((Join-Path $used.Root 'dxgi.dll')) | Should Be 'EARLIER SUNSHINE RUNTIME'
        (Test-Path -LiteralPath (Join-Path $used.Root 'dxgi.dll.previous')) | Should Be $false
        Assert-MockCalled Invoke-WebRequest -Times 0 -Exactly -Scope It
    }

    It 'puts the earlier runtime back when the upgraded file cannot be verified' {
        $fixture = New-EarlierRuntimeFixture
        $failure = @{Enabled=$true}
        Mock Get-FileHash (New-EarlierHashMock $failure)
        { & $script:runtimeInstaller -GameExecutable $fixture.Game -SetupArchive $script:officialArchive -CacheDirectory $fixture.Cache -Upgrade } | Should Throw 'SIMULATED PUBLICATION READ FAILURE'
        $failure.Enabled | Should Be $false
        [IO.File]::ReadAllText((Join-Path $fixture.Root 'dxgi.dll')) | Should Be 'EARLIER SUNSHINE RUNTIME'
        @(Get-ChildItem -LiteralPath $fixture.Root -Filter '*.tmp').Count | Should Be 0
    }
}
