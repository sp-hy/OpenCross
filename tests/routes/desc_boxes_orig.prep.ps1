# Forges the same scratch save as desc_boxes.prep.ps1 for the desc_boxes_orig route.
& (Join-Path $PSScriptRoot 'desc_boxes.prep.ps1')
exit $LASTEXITCODE
