# Forja SX2 1.16 (665): the template of the games' shortcuts, resources/acceso/plantilla.bin. The shortcut's program (main.c) travels
# inside Forja's eboot.bin (incrustar.S); it comes out of there by its mark, PkgTool makes and checks a normal package with it, and
# what is kept is that package without the zeros at its end. On the console ForjaAccesoPkg.cpp puts the game's name, icon and page in it.
# Gives back $true with the template made, or $false, with a warning, when this eboot.bin has no such program.
param(
  [Parameter(Mandatory)][string]$Toolchain,
  [Parameter(Mandatory)][string]$Eboot,
  [Parameter(Mandatory)][string]$Salida
)
$ErrorActionPreference = 'Stop'
$pkgTool = Join-Path $Toolchain 'bin/windows/PkgTool.Core.exe'
$gp4Tool = Join-Path $Toolchain 'bin/windows/create-gp4.exe'
$samples = Join-Path $Toolchain 'samples/graphics'
$latin = [Text.Encoding]::GetEncoding(28591) # one character for each byte
$bytes = [IO.File]::ReadAllBytes($Eboot)
$at = $latin.GetString($bytes).IndexOf('FORJA-LANZADOR-1', [StringComparison]::Ordinal)
$size = 0
if ($at -ge 0 -and $at + 32 -le $bytes.Length) { $size = [BitConverter]::ToInt64($bytes, $at + 16) }
if ($size -lt 4096 -or $size -gt 1MB -or $at + 32 + $size -gt $bytes.Length) {
  Write-Warning 'Forja SX2: this eboot.bin carries no shortcut program; the package goes without the shortcuts template.'
  return $false
}
$work = Join-Path ([IO.Path]::GetTempPath()) ('forja-acceso-' + [Guid]::NewGuid().ToString('N'))
$contentId = 'IV0000-FRJC00000_00-FORJAACCESO00000'
New-Item -ItemType Directory -Path (Join-Path $work 'sce_sys/about'), (Join-Path $work 'sce_module') | Out-Null
Push-Location $work
try {
  $program = New-Object byte[] $size
  [Array]::Copy($bytes, $at + 32, $program, 0, $size)
  [IO.File]::WriteAllBytes((Join-Path $work 'eboot.bin'), $program)
  $files = @('sce_sys/about/right.sprx', 'sce_module/libc.prx', 'sce_module/libSceFios2.prx')
  foreach ($file in $files) { Copy-Item -LiteralPath (Join-Path $samples $file) -Destination (Join-Path $work $file) }
  Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'icono.png') -Destination (Join-Path $work 'sce_sys/icon0.png')
  [IO.File]::WriteAllText((Join-Path $work 'acceso.txt'), "#FORJA-ACCESO-1`n".PadRight(4096), $latin)
  & $pkgTool sfo_new sce_sys/param.sfo | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "Shortcut template: could not create the SFO ($LASTEXITCODE)." }
  foreach ($entry in @(
      @('APP_TYPE', 'Integer', '4', '1'), @('APP_VER', 'Utf8', '8', '01.00'), @('ATTRIBUTE', 'Integer', '4', '0'),
      @('CATEGORY', 'Utf8', '4', 'gd'), @('CONTENT_ID', 'Utf8', '48', $contentId), @('DOWNLOAD_DATA_SIZE', 'Integer', '4', '0'),
      @('SYSTEM_VER', 'Integer', '4', '0'), @('TITLE', 'Utf8', '128', 'Forja SX2'), @('TITLE_ID', 'Utf8', '12', 'FRJC00000'),
      @('VERSION', 'Utf8', '8', '01.00'))) {
    & $pkgTool sfo_setentry sce_sys/param.sfo $entry[0] --type $entry[1] --maxsize $entry[2] --value $entry[3] | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "Shortcut template: could not set the SFO field $($entry[0]) ($LASTEXITCODE)." }
  }
  & $gp4Tool -out acceso.gp4 "--content-id=$contentId" --files ((@('eboot.bin', 'sce_sys/param.sfo') + $files + 'sce_sys/icon0.png', 'acceso.txt') -join ' ') | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "Shortcut template: GP4 creation failed ($LASTEXITCODE)." }
  & $pkgTool pkg_build acceso.gp4 . | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "Shortcut template: PKG build failed ($LASTEXITCODE)." }
  $pkg = Join-Path $work ($contentId + '.pkg')
  & $pkgTool pkg_validate $pkg | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "Shortcut template: PKG validation failed ($LASTEXITCODE)." }
  # The image goes encrypted, so its zeros are only seen in the clear one.
  $clear = Join-Path $work 'imagen.bin'
  & $pkgTool pkg_extractouterpfs --passcode ('0' * 32) $pkg $clear | Out-Null
  if ($LASTEXITCODE -ne 0) { throw "Shortcut template: could not read the image back ($LASTEXITCODE)." }
  $image = [IO.File]::ReadAllBytes($clear)
  $end = $image.Length
  while ($end -gt 0 -and $image[$end - 1] -eq 0) { $end-- }
  $keep = 0x80000 + 65536 * [int][Math]::Ceiling($end / 65536)
  $whole = [IO.File]::ReadAllBytes($pkg)
  if ($end -eq 0 -or $keep -gt $whole.Length) { throw 'Shortcut template: the package has an unexpected shape.' }
  $kept = New-Object byte[] $keep
  [Array]::Copy($whole, $kept, $keep)
  New-Item -ItemType Directory -Force -Path (Split-Path -Parent $Salida) | Out-Null
  [IO.File]::WriteAllBytes($Salida, $kept)
  Write-Host "Forja SX2: shortcuts template, $keep of $($whole.Length) bytes"
} finally {
  Pop-Location
  Remove-Item -LiteralPath $work -Recurse -Force
}
return $true
