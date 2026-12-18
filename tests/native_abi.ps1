param(
    [Parameter(Mandatory=$true)][string] $HeaderDir,
    [Parameter(Mandatory=$true)][string] $RuntimeDir,
    [string] $ImportLibrary
)
$ErrorActionPreference = 'Stop'
$HeaderDir = (Resolve-Path -LiteralPath $HeaderDir).Path
$RuntimeDir = (Resolve-Path -LiteralPath $RuntimeDir).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'MSVC x64 not available' }
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$src = Join-Path $PSScriptRoot 'native_abi.c'
$exe = Join-Path $RuntimeDir 'rdp-native-abi-check.exe'
$obj = Join-Path $RuntimeDir 'rdp-native-abi-check.obj'
if ((Test-Path -LiteralPath $exe) -or (Test-Path -LiteralPath $obj)) {
    throw 'Choose a new staging directory; the ABI check will not overwrite files.'
}
$link = ''
if ($ImportLibrary) {
    $ImportLibrary = (Resolve-Path -LiteralPath $ImportLibrary).Path
    $link = "/DRDP_LINK_IMPORT_LIBRARY `"$ImportLibrary`""
}
$command = "`"$vcvars`" >nul && cl /nologo /std:c17 /utf-8 /W4 /I`"$HeaderDir`" /Fe`"$exe`" /Fo`"$obj`" `"$src`" $link"
& cmd.exe /d /c $command
if ($LASTEXITCODE -ne 0) { throw 'Native ABI consumer did not build.' }
& $exe (Join-Path $RuntimeDir 'ycn_rdp.dll')
if ($LASTEXITCODE -ne 0) { throw "Native ABI consumer returned $LASTEXITCODE." }
