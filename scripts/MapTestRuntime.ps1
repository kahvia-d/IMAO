# Incremental build directories can still contain the retired Paddle 3.0
# runtime. Only omit known binaries from the root of a new payload. Other
# products can use the same names, particularly common.dll and libiomp5md.dll.
function Get-MapTestProgramEntries {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string]$BinaryRoot)

    $retired = @{
        'paddle_inference.dll' = '4B1C820E7F46EB02771C020C471AE84164BF316E7B60BEE7A3FBFA4A63771D4B'
        'common.dll'           = '241495E49331319317802889FE15B0D201BB42157FC0756DBF3B1644269BB047'
        'mklml.dll'            = 'E2A7FD93E1534568626CFFE22676B15164A5A2B3A62F1919A55993478B45811E'
        'libiomp5md.dll'       = 'BC9E17190505A3BEDA7FEEDD90BA3AB7B6DC3F7CA5D980B2140C53AE459FC5AE'
        'mkldnn.dll'           = 'A25DF93583067D58B84F7B7A4D645D1C6881770D01879129455EF893E4C2673D'
    }
    foreach ($entry in Get-ChildItem -LiteralPath $BinaryRoot -Force -ErrorAction Stop) {
        if (-not $entry.PSIsContainer -and $retired.ContainsKey($entry.Name) -and
            -not ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -and
            (Get-FileHash -LiteralPath $entry.FullName -Algorithm SHA256 -ErrorAction Stop).Hash -eq $retired[$entry.Name]) {
            Write-Verbose "Skipping retired Paddle runtime $($entry.Name) ($($entry.Length) bytes)"
            continue
        }
        $entry
    }
}

# CoreHost checks each declared file, including in locally customized tile packages.
# A binary refresh does not regenerate the bundled snapshot. Validate its layer files
# before the first write, even when a source file is older or has the same size.
function Get-MapTestLayerPlan([string]$SnapshotPath, [string]$PacksRoot, [string]$SharedPacksRoot) {
    $plan = @{}
    if (-not (Test-Path -LiteralPath $SnapshotPath -PathType Leaf)) { return $plan }
    $snapshot = Get-Content -LiteralPath $SnapshotPath -Raw -Encoding UTF8 | ConvertFrom-Json
    function Test-LayerInventoryEntry($Path, $Entry) {
        if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $false }
        return (Get-Item -LiteralPath $Path -Force).Length -eq $Entry.size -and
            (Get-FileHash -LiteralPath $Path -Algorithm SHA256 -ErrorAction Stop).Hash -eq $Entry.sha256
    }
    foreach ($package in $snapshot.packages) {
        if ($package.kind -ne 'tile' -or $package.PSObject.Properties.Name -notcontains 'files') { continue }
        $region = ([string]$package.directory).Replace('\','/').TrimEnd('/').Split('/')[-1]
        if (!$region -or $region -in '.', '..' -or $region.Contains(':')) { throw "Invalid snapshot region: $region" }
        foreach ($entry in $package.files) {
            $path = ([string]$entry.path).Replace('\','/')
            if ($path -notlike 'layered-floors/*') { continue }
            $key = "$region/$path"
            if ($path -match '//|/\.\.?(/|$)|/$|:' -or $plan.ContainsKey($key)) { throw "Invalid snapshot file: $key" }
            if (Test-LayerInventoryEntry (Join-Path $PacksRoot $key) $entry) {
                $plan[$key] = 'Keep'
            } elseif (Test-LayerInventoryEntry (Join-Path $SharedPacksRoot $key) $entry) {
                $plan[$key] = 'Repair'
            } else {
                throw "Neither test nor source matches the bundled snapshot for $key. Supply a matching -LayerSourceRoot."
            }
        }
    }
    return $plan
}
