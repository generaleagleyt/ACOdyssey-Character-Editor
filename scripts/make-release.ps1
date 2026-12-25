# Builds the release zip for Nexus: only what players need (no source).
#   dist\Character Editor <version>.zip   (as the Mod Menu's: "Mod Menu <version>.zip")
#     plugins\CharacterEditor.asi
#     plugins\ModMenu\Character Editor.ini        (the ACO Mod Menu page; CharacterEditor.ini is written on first start)
#     plugins\CharacterEditor\Skins.txt           (the skins list: tools\make_game_skins.py WITHOUT --mod-skins, into data\CharacterEditor)
#     plugins\CharacterEditor\DlcSkins.txt        (the DLC skins recipe: tools\make_dlc_recipe.py)
#     plugins\CharacterEditor\Look.txt            (the Look page's options and each skin's tag lists: tools\make_look_data.py)
#     plugins\CharacterEditor\ArmourFit.txt       (the armour fit list: tools\retie\make_fit_recipe.py)
#     plugins\CharacterEditor\BodyPresets\*.ini  (the body presets that come with the mod: data\CharacterEditor\BodyPresets)
#     README.txt                        (release\README.txt)
#     THIRD-PARTY-LICENSES.txt
# Run after building: cmake --build build --config Release
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$asi = Join-Path $root "build\Release\CharacterEditor.asi"
if (-not (Test-Path $asi)) { throw "No build at $asi. Build first." }
$version = [regex]::Match((Get-Content (Join-Path $root "src\main.cpp") -Raw), 'CHARACTEREDITOR_VERSION "([^"]+)"').Groups[1].Value
if (-not $version) { throw "CHARACTEREDITOR_VERSION not found in src\main.cpp" }

$stage = Join-Path $root "dist\stage"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
$plugins = New-Item -ItemType Directory -Force (Join-Path $stage "plugins")
Copy-Item $asi $plugins
$menu = New-Item -ItemType Directory -Force (Join-Path $plugins "ModMenu")
Copy-Item (Join-Path $root "data\ModMenu\Character Editor.ini") $menu
# The skins list and the DLC skins recipe. The developer's own Skins.txt in the game lists skins of forges that are not
# shipped (mod skins): the release's is made without them, into data\CharacterEditor.
$skinsDir = New-Item -ItemType Directory -Force (Join-Path $plugins "CharacterEditor")
foreach ($f in "Skins.txt", "DlcSkins.txt", "Look.txt", "ArmourFit.txt") {
    $src = Join-Path $root "data\CharacterEditor\$f"
    if (-not (Test-Path $src)) { throw "Missing $src (Skins.txt: tools\make_game_skins.py without --mod-skins; DlcSkins.txt: tools\make_dlc_recipe.py; Look.txt: tools\make_look_data.py; ArmourFit.txt: tools\retie\make_fit_recipe.py)" }
    Copy-Item $src $skinsDir
}
# The body presets that come with the mod (the developer's, exported from the game; UTF-16 as the plugin writes them).
$presetSrc = Join-Path $root "data\CharacterEditor\BodyPresets"
if (-not (Get-ChildItem $presetSrc -Filter *.ini -ErrorAction SilentlyContinue)) { throw "No body presets in $presetSrc" }
$presetDir = New-Item -ItemType Directory -Force (Join-Path $skinsDir "BodyPresets")
Copy-Item (Join-Path $presetSrc "*.ini") $presetDir
Copy-Item (Join-Path $root "release\README.txt") $stage

# The licences of the two libraries built into CharacterEditor.asi (their notices must ship with the plugin).
$kit = if (Test-Path (Join-Path (Split-Path $root -Parent) "ACO Mod Kit\kit.cmake")) { Join-Path (Split-Path $root -Parent) "ACO Mod Kit" } else { Join-Path $root "kit" }
$imguiLic = Join-Path $kit "external\imgui\LICENSE.txt"
$minhookLic = Join-Path $kit "external\minhook\LICENSE.txt"
foreach ($f in $imguiLic, $minhookLic) { if (-not (Test-Path $f)) { throw "Missing $f (run scripts\fetch-deps.ps1)" } }
$rule = "=" * 80
$lic = @(
    "THIRD-PARTY LICENCES",
    "",
    "CharacterEditor.asi contains code from these libraries. Their licences ask that their notices",
    "ship with the plugin; they are reproduced below unchanged.",
    "",
    "- Dear ImGui (https://github.com/ocornut/imgui), MIT licence: draws the messages on screen.",
    "- MinHook (https://github.com/TsudaKageyu/minhook), BSD 2-clause licence: lets the mod hook",
    "  into the game's drawing and events.",
    "",
    $rule, "Dear ImGui", $rule, "",
    (Get-Content $imguiLic -Raw).TrimStart([char]0xFEFF).TrimEnd(),
    "",
    $rule, "MinHook", $rule, "",
    (Get-Content $minhookLic -Raw).TrimStart([char]0xFEFF).TrimEnd(),
    ""
) -join "`r`n"
$lic = $lic -replace "(?<!`r)`n", "`r`n"
[IO.File]::WriteAllText((Join-Path $stage "THIRD-PARTY-LICENSES.txt"), $lic, (New-Object Text.UTF8Encoding $false))

# Zip with "/" between folders (Compress-Archive in Windows PowerShell 5.1 writes "\", which some unzip tools and
# mod managers turn into file names like "plugins\CharacterEditor.asi" instead of folders).
$zip = Join-Path $root "dist\Character Editor $version.zip"
if (Test-Path $zip) { Remove-Item $zip }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($file in Get-ChildItem $stage -Recurse -File) {
        $name = $file.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $name, [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $archive.Dispose() }
Remove-Item $stage -Recurse -Force
Write-Host "Release: $zip"
