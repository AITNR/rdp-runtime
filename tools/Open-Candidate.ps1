# Use from the Windows account that holds the envelope's DPAPI-protected key.
[CmdletBinding()]
param(
  [Parameter(Mandatory)] [string]$Directory,
  [Parameter(Mandatory)] [string]$ProtectedKeyFile,
  [Parameter(Mandatory)] [string]$OutputFile
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$meta = Get-Content -LiteralPath (Join-Path $Directory 'envelope.json') -Raw | ConvertFrom-Json
if ($meta.schema -cne 'rdp-runtime:win-x64:ci-envelope:v1' -or $meta.algorithm -cne 'RSA-OAEP-SHA256+A256GCM' -or
    $meta.bytes -le 0 -or $meta.bytes -gt 192MB -or $meta.sha256 -cnotmatch '\A[a-f0-9]{64}\z') {
  throw 'Unexpected envelope contract'
}
$cipherPath = Join-Path $Directory 'rdp-runtime.ciphertext'
if ((Get-Item -LiteralPath $cipherPath).Length -ne $meta.bytes) { throw 'Size mismatch' }
if ((Get-FileHash -LiteralPath $cipherPath -Algorithm SHA256).Hash.ToLowerInvariant() -cne $meta.ciphertext_sha256) {
  throw 'Encrypted payload failed verification'
}
if (Test-Path -LiteralPath $OutputFile) { throw 'Output already exists' }
$aad = [Text.Encoding]::UTF8.GetBytes($meta.schema)
$keyXml = [Security.Cryptography.ProtectedData]::Unprotect(
  [IO.File]::ReadAllBytes($ProtectedKeyFile), $aad, [Security.Cryptography.DataProtectionScope]::CurrentUser)
$rsa = [Security.Cryptography.RSA]::Create()
$key = $null
$plain = [byte[]]::new([int]$meta.bytes)
try {
  $rsa.FromXmlString([Text.Encoding]::UTF8.GetString($keyXml))
  $key = $rsa.Decrypt([Convert]::FromBase64String($meta.wrapped_key), [Security.Cryptography.RSAEncryptionPadding]::OaepSHA256)
  $gcm = [Security.Cryptography.AesGcm]::new($key, 16)
  try {
    $gcm.Decrypt([Convert]::FromBase64String($meta.nonce), [IO.File]::ReadAllBytes($cipherPath),
      [Convert]::FromBase64String($meta.tag), $plain, $aad)
  } finally { $gcm.Dispose() }
  $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($plain)).ToLowerInvariant()
  if ($hash -cne $meta.sha256) { throw 'Recovered ZIP hash mismatch' }
  $stream = [IO.File]::Open($OutputFile, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
  try { $stream.Write($plain, 0, $plain.Length) } finally { $stream.Dispose() }
  Write-Output $hash
} finally {
  $rsa.Dispose()
  [Array]::Clear($keyXml, 0, $keyXml.Length)
  if ($null -ne $key) { [Array]::Clear($key, 0, $key.Length) }
  [Array]::Clear($plain, 0, $plain.Length)
}
