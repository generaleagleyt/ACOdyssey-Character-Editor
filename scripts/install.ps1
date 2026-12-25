# Installs the freshly built CharacterEditor.asi (and its Mod Menu page) into the game's plugins folder.
# Keeps your existing CharacterEditor.ini (your settings).
param(
    [string]$Game = "F:\SteamLibrary\steamapps\common\Assassins Creed Odyssey"
)
$ErrorActionPreference = "Stop"
$built = Join-Path $PSScriptRoot "..\build\Release\CharacterEditor.asi"
if (-not (Test-Path $built)) { throw "No build found at $built. Build first." }
if (-not (Test-Path (Join-Path $Game "ACOdyssey.exe"))) { throw "ACOdyssey.exe not found in $Game" }
if (-not (Test-Path (Join-Path $Game "dinput8.dll"))) { Write-Warning "No dinput8.dll (ASI Loader) in the game folder: the plugin will not load." }
if (Get-Process ACOdyssey -ErrorAction SilentlyContinue) { throw "The game is running. Close it first." }

$plugins = Join-Path $Game "plugins"
New-Item -ItemType Directory -Force $plugins | Out-Null
Copy-Item $built (Join-Path $plugins "CharacterEditor.asi") -Force
Write-Host "Installed: $plugins\CharacterEditor.asi"
# The ACO Mod Menu's page file for this mod (harmless without the Mod Menu).
New-Item -ItemType Directory -Force (Join-Path $plugins "ModMenu") | Out-Null
Copy-Item (Join-Path $PSScriptRoot "..\data\ModMenu\Character Editor.ini") (Join-Path $plugins "ModMenu\Character Editor.ini") -Force
Write-Host "Installed: $plugins\ModMenu\Character Editor.ini"
# The DLC skins recipe (ids and file names only): Character Editor makes its DLC skins forge from it at the game's start.
New-Item -ItemType Directory -Force (Join-Path $plugins "CharacterEditor") | Out-Null
Copy-Item (Join-Path $PSScriptRoot "..\data\CharacterEditor\DlcSkins.txt") (Join-Path $plugins "CharacterEditor\DlcSkins.txt") -Force
Write-Host "Installed: $plugins\CharacterEditor\DlcSkins.txt"
# The Look page's data (tag names and ids only).
Copy-Item (Join-Path $PSScriptRoot "..\data\CharacterEditor\Look.txt") (Join-Path $plugins "CharacterEditor\Look.txt") -Force
Write-Host "Installed: $plugins\CharacterEditor\Look.txt"
# The armour fit list (ids and file names only): the gear Character Editor fits to the body at the game's start.
Copy-Item (Join-Path $PSScriptRoot "..\data\CharacterEditor\ArmourFit.txt") (Join-Path $plugins "CharacterEditor\ArmourFit.txt") -Force
Write-Host "Installed: $plugins\CharacterEditor\ArmourFit.txt"
# The body presets that come with the mod (Kassandra's "My Preset 1" and "My Preset 2"): added to her preset list at the next
# start. A file already in the folder is kept (it may be the player's own, or a newer version of it).
$presetDir = New-Item -ItemType Directory -Force (Join-Path $plugins "CharacterEditor\BodyPresets")
foreach ($f in Get-ChildItem (Join-Path $PSScriptRoot "..\data\CharacterEditor\BodyPresets") -Filter *.ini) {
    $to = Join-Path $presetDir $f.Name
    if (Test-Path $to) { Write-Host "Kept: $to" } else { Copy-Item $f.FullName $to; Write-Host "Installed: $to" }
}
if (Test-Path (Join-Path $plugins "CharacterEditor.ini")) { Write-Host "Kept your CharacterEditor.ini" }
else { Write-Host "CharacterEditor.ini will be created with defaults on first launch" }
Write-Host "After playing, the log is at: $plugins\CharacterEditor.log"
