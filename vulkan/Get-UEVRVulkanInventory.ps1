#requires -Version 7.0
# Read-only Satisfactory inventory. Never execute game modules or read launch
# arguments, logs, player identifiers, PDB paths, profiles or save files.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$GameDirectory)
$ErrorActionPreference = 'Stop'
if (!$IsWindows) { throw 'Use PowerShell 7 on Windows.' }

$bin = Get-Item -LiteralPath $GameDirectory
if (!$bin.PSIsContainer) { throw 'Expected the game root or Engine\Binaries\Win64 directory.' }
$engine = Join-Path $bin.FullName 'Engine\Binaries\Win64'
if (Test-Path -LiteralPath $engine -PathType Container) { $bin = Get-Item -LiteralPath $engine }
$names = @('FactoryGameSteam','FactoryGameEGS') | Where-Object {
    Test-Path -LiteralPath (Join-Path $bin.FullName "$_-Win64-Shipping.exe") -PathType Leaf
}
if (@($names).Count -ne 1) { throw 'Expected one Satisfactory Steam or Epic Win64 game. Check the selected folder.' }
$prefix = [string]$names

function Read-Identity([string]$Part) {
    $leaf = if ($Part -eq 'Game') { "$prefix-Win64-Shipping.exe" }
            else { "$prefix-$Part-Win64-Shipping.dll" }
    $path = Join-Path $bin.FullName $leaf
    $record = [ordered]@{module=$Part; status='missing'; changelist=$null; sizeOfImage=$null; guid=$null; age=$null}
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { return [pscustomobject]$record }
    $record.status='unverified'
    $stream=$pe=$null
    try {
        $stream=[IO.File]::Open($path,'Open','Read','Read')
        $pe=[Reflection.PortableExecutable.PEReader]::new($stream)
        if ($pe.PEHeaders.CoffHeader.Machine -ne 'Amd64' -or $pe.PEHeaders.PEHeader.Magic -ne 'PE32Plus') {
            throw 'Not Win64'
        }
        $record.sizeOfImage=$pe.PEHeaders.PEHeader.SizeOfImage
        $version=[Diagnostics.FileVersionInfo]::GetVersionInfo($path).FileVersion
        if ($version -match 'CL-(\d+)\b') { $record.changelist=$Matches[1] }
        $cv=@($pe.ReadDebugDirectory() | Where-Object Type -eq 'CodeView')
        if ($cv.Count -eq 1) {
            $id=$pe.ReadCodeViewDebugDirectoryData($cv[0])
            if ($id.Guid -ne [Guid]::Empty -and $id.Age -gt 0) {
                $record.guid=$id.Guid.ToString('D')
                $record.age=$id.Age
                $record.status='identified'
            }
        }
    } catch { $record.status='unreadable' }
    finally {
        if ($pe) { $pe.Dispose() }
        if ($stream) { $stream.Dispose() }
    }
    [pscustomobject]$record
}

$modules = @('Game','Core','Engine','RHI','Renderer','SlateRHIRenderer','VulkanRHI','D3D11RHI','D3D12RHI') |
    ForEach-Object { Read-Identity $_ }
[pscustomobject]@{
    schema = 1
    distribution = if ($prefix -eq 'FactoryGameSteam') {'Steam'} else {'Epic'}
    evidence = 'Disk identities only; not active RHI, cooked shader or UEVR compatibility proof.'
    modules = $modules
} | ConvertTo-Json -Depth 4
