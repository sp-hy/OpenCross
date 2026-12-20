# The route's save folder starts empty, so its only save is the auto-save the route writes.
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Remove-Item (Join-Path $root 'tmp\route_autosave_world') -Recurse -Force -ErrorAction SilentlyContinue
exit 0
