$ErrorActionPreference = 'Stop'
$privateDirectory = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../private/signing'))
$privatePath = Join-Path $privateDirectory 'extension-signing-key.dpapi'
if (Test-Path -LiteralPath $privatePath) {
    throw 'The private signing key already exists; no key was replaced.'
}
$provider = [System.Security.Cryptography.CngProvider]::MicrosoftSoftwareKeyStorageProvider
$creation = New-Object System.Security.Cryptography.CngKeyCreationParameters
$creation.Provider = $provider
$creation.ExportPolicy = [System.Security.Cryptography.CngExportPolicies]::AllowPlaintextExport
$creation.KeyUsage = [System.Security.Cryptography.CngKeyUsages]::Signing
$signingKey = [System.Security.Cryptography.CngKey]::Create(
    [System.Security.Cryptography.CngAlgorithm]::ECDsaP256, $null, $creation)
$privateBlob = $null
try {
    $publicBlob = $signingKey.Export([System.Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
    $privateBlob = $signingKey.Export([System.Security.Cryptography.CngKeyBlobFormat]::EccPrivateBlob)
    Add-Type -AssemblyName System.Security
    $entropy = [Text.Encoding]::ASCII.GetBytes('WRG-EXTENSION-KEY/1')
    $protectedKey = [System.Security.Cryptography.ProtectedData]::Protect($privateBlob, $entropy,
        [System.Security.Cryptography.DataProtectionScope]::CurrentUser)
    New-Item -ItemType Directory -Path $privateDirectory -Force | Out-Null
    $output = [IO.File]::Open($privatePath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write,
        [IO.FileShare]::None)
    try {
        $output.Write($protectedKey, 0, $protectedKey.Length)
        $output.Flush($true)
    } finally {
        $output.Dispose()
    }
    $hasher = [System.Security.Cryptography.SHA256]::Create()
    try {
        $keyId = [BitConverter]::ToString($hasher.ComputeHash($publicBlob)).Replace('-', '')
    } finally {
        $hasher.Dispose()
    }
    [pscustomobject]@{
        privateKeyPath = $privatePath
        algorithm = 'ECDSA-P256-SHA256'
        keyId = $keyId
        publicBlobHex = [BitConverter]::ToString($publicBlob).Replace('-', '')
        privateKeyStorage = 'DPAPI encrypted for the current Windows user'
    } | ConvertTo-Json -Compress
} finally {
    if ($null -ne $privateBlob) {
        [Array]::Clear($privateBlob, 0, $privateBlob.Length)
    }
    $signingKey.Dispose()
}
