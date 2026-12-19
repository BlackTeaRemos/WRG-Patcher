& (Join-Path $PSScriptRoot 'build_msvc.cmd')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "done -> version.dll"
