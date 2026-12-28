# Checks the code and runs the tests that need no VPN and no administrator. Run: pwsh -File test.ps1
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\setup\tools.ps1"
Push-Location $root
try {
    # Blood frees a list after its last use, and doesn't see that Windows still has its address. So whoever takes
    # an address has to name the list again afterwards, with keep(...).
    $bad = foreach ($file in Get-ChildItem src\*.blood) {
        foreach ($part in [regex]::Split([IO.File]::ReadAllText($file), '(?m)^(?=(?:pub |fn |test |@c_fn|@export|struct |const |shareable |enum ))')) {
            foreach ($m in [regex]::Matches($part, '\baddr_of(?:16)?\((\w+)\.view_of\(\)\)')) {
                $name = $m.Groups[1].Value
                if ($part.Split('{')[0] -match "[(,]\s*(mut |move )?${name}:") { continue } # the caller keeps it
                $rest = $part.Substring($m.Index + $m.Length)
                if ($rest -notmatch "\b(keep\($name\)|${name}\.truncate_zeroize|zeroize\(mut $name\)|$name\b[^=\n]*\n(?:.*\n)*?.*\b$name\b)" -and $rest -notmatch "\n(?:.*\n)*?.*\b$name\b" -and $rest -notmatch "\{[^\n]*\b$name\[") { "$($file.Name): '$name' may be gone while Windows still uses it" }
            }
        }
    }
    if ($bad) { $bad; throw 'Add keep(...) there' }
    blood check
    if ($LASTEXITCODE) { throw 'The code has errors' }
    blood test
    if ($LASTEXITCODE) { throw 'A test failed' }
} finally { Pop-Location }
