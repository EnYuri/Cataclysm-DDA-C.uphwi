$ErrorActionPreference = 'Stop'
(Get-Process -Id $PID).PriorityClass = 'BelowNormal'
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$output = Join-Path $root 'data/shaders'
$version = 'v1.8.2505.1'
$cache = Join-Path $env:LOCALAPPDATA 'Cataclysm-BN/dxc'
$install = Join-Path $cache $version
$compiler = Join-Path $install 'dxc.exe'
if (!(Test-Path $compiler)) {
    $stage = (New-Item -Type Directory -Force -Path (Join-Path $cache ([guid]::NewGuid().ToString()))).FullName
    $zip = Join-Path $stage 'compiler.zip'
    $files = 'dxc.exe', 'dxcompiler.dll', 'dxil.dll'
    try {
        $url = "https://github.com/microsoft/DirectXShaderCompiler/releases/download/$version/dxc_2025_07_14.zip"
        Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $zip
        $sha = [Security.Cryptography.SHA256]::Create()
        $stream = [IO.File]::OpenRead($zip)
        try { $digest = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '') }
        finally { $stream.Dispose(); $sha.Dispose() }
        if ($digest -ne '9ad895a6b039e3a8f8c22a1009f866800b840a74b50db9218d13319e215ea8a4') {
            throw 'Unexpected DXC archive checksum.'
        }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archive = [IO.Compression.ZipFile]::OpenRead($zip)
        try {
            foreach ($file in $files) {
                $entry = $archive.Entries | Where-Object { ($_.FullName -replace '\\','/') -eq "bin/x64/$file" }
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $stage $file))
            }
        } finally { $archive.Dispose() }
        Remove-Item -LiteralPath $zip
        try { [IO.Directory]::Move($stage, $install) } catch {
            if (!(Test-Path $compiler)) { throw }
        }
    } finally {
        if (Test-Path $stage) {
            foreach ($file in @('compiler.zip') + $files) {
                $path = Join-Path $stage $file
                if (Test-Path $path) { Remove-Item -LiteralPath $path }
            }
            [IO.Directory]::Delete($stage)
        }
    }
}
$sources = @(Get-ChildItem (Join-Path $root 'src/shaders/*.hlsl') -File)
if (!$sources.Count) { throw 'No compute shaders found.' }
[void](New-Item -Type Directory -Force -Path $output)
foreach ($source in $sources) {
    foreach ($format in 'dxil', 'spv') {
        $target = Join-Path $output ($source.BaseName + '.' + $format)
        $temp = "$target.$PID.tmp"
        $options = @()
        if ($format -eq 'spv') { $options = @('-spirv', '-fspv-target-env=vulkan1.1', '-fvk-use-dx-layout') }
        try {
            & $compiler -T cs_6_0 -E main @options -Fo $temp $source.FullName
            if ($LASTEXITCODE -ne 0) { throw "DXC failed for $($source.Name) ($format)" }
            Move-Item -Force -LiteralPath $temp -Destination $target
        } finally {
            if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp }
        }
    }
}
