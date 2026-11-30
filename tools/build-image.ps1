[CmdletBinding()]
param(
    [switch] $PullBase,
    # Replacing the production build image needs a named authorization.
    [string] $ApprovedBy
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($ApprovedBy)) {
    throw 'Building switchu-build needs explicit authorization: pass -ApprovedBy "<who authorized it>".'
}
$dockerRoot = 'C:\Program Files\Docker\Docker\resources\bin'
$docker = Join-Path $dockerRoot 'docker.exe'

if (-not (Test-Path -LiteralPath $docker)) {
    throw "Docker Desktop was not found at $docker"
}

# Docker Desktop installs its credential helper beside docker.exe but does not
# always add this directory to PATH after a fresh Windows install.  The helper
# is required even for anonymous pulls from Docker Hub.
$env:PATH = "$dockerRoot;$env:PATH"

# A missing base is fetched by the supervised build below, from the digest pinned in
# Dockerfile.build, after the storage preflight. -PullBase is kept for compatibility.

$repo = Split-Path -Parent $PSScriptRoot
& python -B (Join-Path $PSScriptRoot 'safety\safe_run.py') image-build --tag switchu-build:latest `
    --dockerfile (Join-Path $PSScriptRoot 'Dockerfile.build') --context $repo --replace-protected `
    --approved-by $ApprovedBy --justification 'rebuild of the production build image' --echo
if ($LASTEXITCODE -ne 0) { throw 'SwitchU build image failed.' }

& $docker image inspect switchu-build --format 'switchu-build {{.Id}} {{.Created}}'
