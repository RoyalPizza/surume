# Run the UI scripts (*.txt next to this file) against throwaway repositories.
# Usage: powershell -File src\tests\ui\run.ps1 [-Names a,b]   (no names: every script but
# net_*, which need the internet)
# Each script gets a fresh repository {repo} (main, two commits, pushed to {remote}, a bare
# repository) and its own settings folder. {work} is the folder holding both.
# Needs a debug or profile build (bin\surume.exe with --drive).
param([string[]]$Names)

$ErrorActionPreference = 'Stop'
$root = Resolve-Path "$PSScriptRoot\..\..\.."
$exe = Join-Path $root 'bin\surume.exe'
# Not obj\ (every build wipes it), and not $env:TEMP, which may be an 8.3 short path
$out = Join-Path $env:LOCALAPPDATA 'Temp\surume_ui'
$timeoutSeconds = 180

function Invoke-Git([string]$dir, [string[]]$gitArgs)
{
    & git -C $dir @gitArgs 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "git $gitArgs failed in $dir" }
}

function New-Fixture([string]$work)
{
    if (Test-Path $work) { Remove-Item -Recurse -Force $work }
    New-Item -ItemType Directory $work | Out-Null
    $remote = Join-Path $work 'remote.git'
    $repo = Join-Path $work 'repo'
    & git init -q --bare -b main $remote
    & git init -q -b main $repo
    Invoke-Git $repo @('config', 'user.name', 'Tester')
    Invoke-Git $repo @('config', 'user.email', 'tester@example.com')
    Invoke-Git $repo @('config', 'core.autocrlf', 'false')
    Set-Content -NoNewline -Path "$repo\a.txt" -Value "one`ntwo`nthree`nfour`nfive`n"
    Set-Content -NoNewline -Path "$repo\b.txt" -Value "bee`n"
    Invoke-Git $repo @('add', '.')
    Invoke-Git $repo @('commit', '-q', '-m', 'First commit')
    Set-Content -NoNewline -Path "$repo\c.txt" -Value "sea`n"
    Invoke-Git $repo @('add', '.')
    Invoke-Git $repo @('commit', '-q', '-m', 'Second commit')
    Invoke-Git $repo @('remote', 'add', 'origin', $remote)
    Invoke-Git $repo @('push', '-q', '-u', 'origin', 'main')
}

New-Item -ItemType Directory -Force $out | Out-Null
$scripts = Get-ChildItem "$PSScriptRoot\*.txt" | Sort-Object Name
if ($Names) { $scripts = $scripts | Where-Object { $Names -contains $_.BaseName } }
else { $scripts = $scripts | Where-Object { $_.BaseName -notlike 'net_*' } } # need the internet

$failed = 0
foreach ($script in $scripts)
{
    $name = $script.BaseName
    $work = Join-Path $out $name
    New-Fixture $work
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    $text = [IO.File]::ReadAllText($script.FullName, $utf8).Replace('{repo}', "$work\repo").
        Replace('{remote}', "$work\remote.git").Replace('{work}', $work)
    $played = Join-Path $out "$name.txt"
    $report = Join-Path $out "$name.report.txt"
    [IO.File]::WriteAllText($played, $text, $utf8)
    if (Test-Path $report) { Remove-Item $report }

    $arguments = @('--drive', "`"$played`"", '--report', "`"$report`"",
        '--data', "`"$work\data`"")
    $errors = Join-Path $out "$name.stderr.txt"
    $process = Start-Process -FilePath $exe -ArgumentList $arguments -PassThru `
        -RedirectStandardError $errors
    if (-not $process.WaitForExit($timeoutSeconds * 1000))
    {
        $process.Kill()
        Write-Output "FAIL $name : timed out"
        $failed++
        continue
    }
    if (-not (Test-Path $report))
    {
        Write-Output "FAIL $name : no report (exit code $($process.ExitCode); crashed?)"
        Get-Content $errors | ForEach-Object { Write-Output "  $_" }
        $failed++
        continue
    }
    $lines = @(Get-Content $report)
    $summary = $lines[-1]
    if ($summary -notlike 'PASS*') { $failed++ }
    Write-Output "$name : $summary"
    $lines | Where-Object { $_ -like 'FAIL *' -or $_ -like '     *' } |
        ForEach-Object { Write-Output "  $_" }
}
if ($failed -gt 0) { exit 1 }
exit 0
