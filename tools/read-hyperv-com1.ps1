[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string]$PipeName,

    [Parameter(Mandatory)]
    [string]$OutputPath,

    [int]$TimeoutSeconds = 180
)

$ErrorActionPreference = 'Stop'
$shortPipeName = [IO.Path]::GetFileName($PipeName)
$deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
$file = $null
$pipe = $null

try {
    $outputDirectory = Split-Path -Parent $OutputPath
    if ($outputDirectory) {
        New-Item -ItemType Directory -Path $outputDirectory -Force | Out-Null
    }
    $file = [IO.File]::Open(
        $OutputPath,
        [IO.FileMode]::Create,
        [IO.FileAccess]::Write,
        [IO.FileShare]::ReadWrite
    )

    $pipe = [IO.Pipes.NamedPipeClientStream]::new(
        '.',
        $shortPipeName,
        [IO.Pipes.PipeDirection]::In,
        [IO.Pipes.PipeOptions]::None
    )

    while (-not $pipe.IsConnected) {
        try {
            $pipe.Connect(250)
        } catch [TimeoutException] {
            if ([DateTime]::UtcNow -ge $deadline) {
                throw "Timed out connecting to named pipe '$PipeName'"
            }
        }
    }

    $buffer = New-Object byte[] 4096
    while ($true) {
        $count = $pipe.Read($buffer, 0, $buffer.Length)
        if ($count -eq 0) {
            break
        }
        $file.Write($buffer, 0, $count)
        $file.Flush($true)
    }
} finally {
    if ($null -ne $pipe) {
        $pipe.Dispose()
    }
    if ($null -ne $file) {
        $file.Dispose()
    }
}
