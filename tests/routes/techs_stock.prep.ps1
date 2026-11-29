# Forges the save techs_stock.txt continues from: a copy of tmp\save.dat (or $env:OC_SOURCE_SAVE) with file 04 on Another World's Opassa
# Beach (room 57, entrance 1) at scenario 58, party Serge / Kid / Guile, and three other characters' techs in the element stock as a script
# strip leaves them: Kid's Hot Shot (0xA5, red), Karsh's Axiomatic (0xB7, green), Luccia's Test Ameba (0xC3, black), then one Tablet (105,
# a consumable). Every element 1..127 of the source save is emptied first, so these are the stock's only rows whatever the source holds.
# Serge's level 1 row holds Tablet, his tech Dash & Slash (0xA0) and Ice Lance, for a tech in a grid cell.
# Written to the route's scratch SaveDir. Run by run.ps1 before every run.
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = if ($env:OC_SOURCE_SAVE) { $env:OC_SOURCE_SAVE } else { Join-Path $root 'tmp\save.dat' }
$out = Join-Path $root 'tmp\techs_stock\save'
Remove-Item $out -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $out | Out-Null
$stock = @(1..127 | ForEach-Object { '--element'; "${_}:0" }) + @('--element', '0xA5:1', '--element', '0xB7:1', '--element', '0xC3:1', '--element', '105:1')
python -I (Join-Path $root 'tools\py\cc_save_forge.py') $source (Join-Path $out 'save.dat') --slot 4 --room 57 --entrance 1 --party 0,1,2 --scenario 58 --var 0x42=0 --grid 0:0:105,0xA0,4 @stock
exit $LASTEXITCODE
