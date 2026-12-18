# Requires PowerShell 7.4+ / .NET 8. The recovery key supplied to CI is public.
[CmdletBinding()]
param(
  [Parameter(Mandatory)] [string]$InputFile,
  [Parameter(Mandatory)] [string]$ShaFile,
  [Parameter(Mandatory)] [string]$PublicKeyBase64,
  [Parameter(Mandatory)] [string]$Destination
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$publicXml = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($PublicKeyBase64))
if ($PublicKeyBase64.Length -gt 3072 -or $publicXml -cnotmatch '\A<RSAKeyValue><Modulus>[A-Za-z0-9+/=]+</Modulus><Exponent>[A-Za-z0-9+/=]+</Exponent></RSAKeyValue>\z') {
  throw 'Expected a public-only RSA key'
}
if ((Get-Item -LiteralPath $InputFile).Length -gt 768MB) { throw 'Package exceeds encryption size limit' }
$expected = ((Get-Content -LiteralPath $ShaFile -Raw).Trim() -split '\s+')[0]
if ($expected -cnotmatch '\A[a-f0-9]{64}\z') { throw 'Invalid pinned ZIP hash' }
$plain = [IO.File]::ReadAllBytes($InputFile)
if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($plain)).ToLowerInvariant() -cne $expected) {
  throw 'Producer ZIP differs from recorded SHA256'
}
if (Test-Path -LiteralPath $Destination) { throw 'Destination already exists' }
$rsa = [Security.Cryptography.RSA]::Create()
$key = [Security.Cryptography.RandomNumberGenerator]::GetBytes(32)
$nonce = [Security.Cryptography.RandomNumberGenerator]::GetBytes(12)
$tag = [byte[]]::new(16)
$cipher = [byte[]]::new($plain.Length)
$aad = [Text.Encoding]::UTF8.GetBytes('rdp-runtime:win-x64:ci-envelope:v1')
try {
  $rsa.FromXmlString($publicXml)
  if ($rsa.KeySize -lt 3072) { throw 'Minimum RSA key size is 3072 bits' }
  $wrapped = $rsa.Encrypt($key, [Security.Cryptography.RSAEncryptionPadding]::OaepSHA256)
  $gcm = [Security.Cryptography.AesGcm]::new($key, 16)
  try { $gcm.Encrypt($nonce, $plain, $cipher, $tag, $aad) } finally { $gcm.Dispose() }
  New-Item -ItemType Directory -Path $Destination | Out-Null
  [IO.File]::WriteAllBytes((Join-Path $Destination 'rdp-runtime.ciphertext'), $cipher)
  [ordered]@{
    schema = 'rdp-runtime:win-x64:ci-envelope:v1'
    algorithm = 'RSA-OAEP-SHA256+A256GCM'
    bytes = $plain.Length
    sha256 = $expected
    ciphertext_sha256 = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($cipher)).ToLowerInvariant()
    wrapped_key = [Convert]::ToBase64String($wrapped)
    nonce = [Convert]::ToBase64String($nonce)
    tag = [Convert]::ToBase64String($tag)
  } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Destination 'envelope.json') -Encoding utf8
} finally {
  if ($null -ne $rsa) { $rsa.Dispose() }
  [Array]::Clear($key, 0, $key.Length)
  [Array]::Clear($plain, 0, $plain.Length)
}
