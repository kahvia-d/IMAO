$middleDot = [char]0x00B7
$idAliases = @{ ("sx${middleDot}qq") = 'sx_qq'; ("sx${middleDot}lgn") = 'sx_lgn' }

function Normalize-ItemId([string]$Id) {
    if ($idAliases.ContainsKey($Id)) { return $idAliases[$Id] }
    return $Id
}

function Get-OptionalProperty([object]$Object, [string]$Name) {
    $property = $Object.PSObject.Properties[$Name]
    if ($null -eq $property) { return $null }
    return $property.Value
}

# As in MapFilterCatalog, only direct point types supply display metadata.
# A character, weapon or enemy tag may reuse a point type's numeric ID.
# Read all scenes before joining: e.g. three state-910 enemies are listed elsewhere.
function Get-KuroPointCatalog([string]$Directory) {
    $entries = [hashtable]::new([StringComparer]::Ordinal)
    foreach ($file in Get-ChildItem -LiteralPath $Directory -File -Filter 'catalog-*.json' | Sort-Object Name) {
        $groups = Get-Content -LiteralPath $file.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
        foreach ($group in $groups) {
            if ($group.name -in '角色','武器') { continue }
            foreach ($leaf in $group.children) {
                if ($null -ne $leaf.PSObject.Properties['children'] -and $leaf.children -is [array]) { continue }
                $id = Normalize-ItemId ([string]$leaf.id)
                $table = [string](Get-OptionalProperty $leaf 'tableName')
                $entry = [ordered]@{
                    name = [string]$leaf.name
                    category = if ($table) { $table } else { [string]$group.name }
                    icon = [string](Get-OptionalProperty $leaf 'icon')
                }
                if ($entries.ContainsKey($id)) {
                    $old = $entries[$id]
                    if ($old.name -cne $entry.name -or $old.icon -cne $entry.icon -or $old.category -cne $entry.category) {
                        throw "Conflicting point type $id in $($file.Name)."
                    }
                } else { $entries[$id] = $entry }
            }
        }
    }
    return $entries
}

function Convert-PositionsForRuntime([object[]]$Items, [string]$StateId, [hashtable]$Catalog) {
    $ids = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $result = [Collections.Generic.List[object]]::new()
    foreach ($item in $Items) {
        if ($null -eq $item -or [string]::IsNullOrWhiteSpace([string]$item.id) -or $null -eq $item.location) {
            throw "State $StateId contains an item without id or location."
        }
        $copy = [ordered]@{}
        foreach ($property in $item.PSObject.Properties) { $copy[$property.Name] = $property.Value }
        $copy.id = Normalize-ItemId ([string]$item.id)
        $entry = $Catalog[$copy.id]
        if ($null -eq $entry -or [string]::IsNullOrWhiteSpace($entry.name) -or [string]::IsNullOrWhiteSpace($entry.icon)) {
            throw "State $StateId type $($copy.id) is missing a catalog name or icon."
        }
        $copy.name = $entry.name
        $copy.icon = $entry.icon
        $locations = [Collections.Generic.List[object]]::new()
        foreach ($location in @($item.location)) {
            if ($null -eq $location -or [string]::IsNullOrWhiteSpace([string]$location.id)) { throw "State $StateId contains a point without id." }
            if (-not $ids.Add([string]$location.id)) { throw "State $StateId contains duplicate point id $($location.id)." }
            if ($location.x -isnot [ValueType] -or $location.y -isnot [ValueType]) { throw "State $StateId point $($location.id) has non-numeric coordinates." }
            $locationCopy = [ordered]@{}
            foreach ($property in $location.PSObject.Properties) { $locationCopy[$property.Name] = $property.Value }
            if ($locationCopy.Contains('typeId')) { $locationCopy.typeId = Normalize-ItemId ([string]$locationCopy.typeId) }
            $locations.Add([pscustomobject]$locationCopy)
        }
        $copy.location = @($locations)
        $result.Add([pscustomobject]$copy)
    }
    return @($result)
}
