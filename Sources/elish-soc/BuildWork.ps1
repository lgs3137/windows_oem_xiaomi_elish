# One private directory per component. Never remove another build's out directory.
function Invoke-ElishBuildWork {
    param([string]$Repo,[ValidatePattern('^[a-z0-9][a-z0-9-]*$')][string[]]$Components,[scriptblock]$Build)
    $token=[Guid]::NewGuid().ToString('N')
    $paths=@{}
    $saved=@{}
    foreach ($name in 'TEMP','TMP','TMPDIR','PYTHONDONTWRITEBYTECODE') {
        $saved[$name]=[Environment]::GetEnvironmentVariable($name,'Process')
    }
    try {
        foreach ($part in $Components) {
            $root=Join-Path $Repo "Sources/elish-$part/out"
            [IO.Directory]::CreateDirectory($root) | Out-Null
            if ((Get-Item -LiteralPath $root -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected link $root" }
            $paths[$part]=(New-Item -ItemType Directory -Path (Join-Path $root $token)).FullName
        }
        $env:PYTHONDONTWRITEBYTECODE='1'
        $env:TEMP=$env:TMP=$env:TMPDIR=$paths[$Components[0]]
        & $Build $paths
    } finally {
        foreach ($name in $saved.Keys) { [Environment]::SetEnvironmentVariable($name,$saved[$name],'Process') }
        $errors=@()
        foreach ($part in $paths.Keys) {
            $root=[IO.Path]::GetFullPath((Join-Path $Repo "Sources/elish-$part/out"))
            $path=$paths[$part]
            try {
                if ($path -ne (Join-Path $root $token) -or (Get-Item -LiteralPath $root,$path -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) {throw "Unexpected build path $path"}
                if (Test-Path -LiteralPath "$path/previous") {throw "Restore previous package from $path/previous"}
                for ($retry=0; ; $retry++) {
                    try {Remove-Item -LiteralPath $path -Force -Recurse -ErrorAction Stop;break}
                    catch {if ($retry -ge 4) {throw};Start-Sleep -Milliseconds 250}
                }
                # A concurrent invocation may still own a sibling directory.
                try { [IO.Directory]::Delete($root,$false) } catch [IO.IOException] {}
            } catch { $errors+=$_.Exception.Message }
        }
        if ($errors.Count) {throw ($errors -join [Environment]::NewLine)}
    }
}

function Publish-ElishPackage([string]$Package,[string]$Target,[string]$Work) {
    $backup=Join-Path $Work 'previous'
    if (Test-Path -LiteralPath $Target) { Move-Item -LiteralPath $Target -Destination $backup }
    try { Move-Item -LiteralPath $Package -Destination $Target }
    catch {
        if (Test-Path -LiteralPath $backup) {Move-Item -LiteralPath $backup -Destination $Target}
        throw
    }
    # Only the successful swap makes the old copy disposable.
    if (Test-Path -LiteralPath $backup) {Rename-Item -LiteralPath $backup -NewName 'superseded'}
}
