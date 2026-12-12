# Only the pure string operation runs. No registry key is opened or modified.
. (Join-Path $PSScriptRoot '../../src_assets/windows/misc/path/update-path.ps1')

Describe 'Sunshine 3D installer PATH entries' {
    It 'retains sibling and nested directories, variables, punctuation, and empty entries' {
        $original = '%SystemRoot%;C:\ApolloBackup;D:\tools!;;C:\Apollo\tools\other;C:\Apollo\bin;'
        $added = Get-SunshineMachinePath $original 'C:\Apollo' add
        $added | Should BeExactly "$original;C:\Apollo;C:\Apollo\tools"
        (Get-SunshineMachinePath $added 'C:\Apollo' add) | Should BeExactly $added
        (Get-SunshineMachinePath $added 'C:\Apollo' remove) | Should BeExactly $original
        (Get-SunshineMachinePath $original 'C:\Apollo' remove) | Should BeExactly $original
    }

    It 'matches complete paths with spaces, case, quotes and trailing slashes' {
        $original = 'D:\keep;"C:\Program Files\SUNSHINE3D\";C:/Program Files/Sunshine3D/tools;E:\keep'
        $root = 'C:\Program Files\Sunshine3D'
        (Get-SunshineMachinePath $original $root add) | Should BeExactly $original
        (Get-SunshineMachinePath $original $root remove) | Should BeExactly 'D:\keep;E:\keep'
    }

    It 'can add only the missing root or remove all duplicate entries' {
        (Get-SunshineMachinePath 'C:\Apollo\tools' 'C:\Apollo' add) | Should BeExactly 'C:\Apollo\tools;C:\Apollo'
        (Get-SunshineMachinePath 'C:\Apollo;C:\Apollo;C:\Apollo\tools' 'C:\Apollo' remove) | Should BeExactly ''
        (Get-SunshineMachinePath '' 'C:\Apollo' add) | Should BeExactly 'C:\Apollo;C:\Apollo\tools'
        (Get-SunshineMachinePath '' 'C:\Apollo' remove) | Should BeExactly ''
    }
}
