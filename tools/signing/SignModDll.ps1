param(
    [Parameter(Mandatory = $true)]
    [string]$dllPath
)

$ErrorActionPreference = 'Stop'
$privatePath = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../private/signing/extension-signing-key.dpapi'))
$trustHeader = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../src/extensions/trust/ExtensionTrustKey.h'))
$resolvedDll = (Get-Item -LiteralPath $dllPath).FullName
$filename = [IO.Path]::GetFileName($resolvedDll)
if ([IO.Path]::GetExtension($filename) -ine '.dll' -or $filename -match '[\r\n:]') {
    throw 'Expected a mod DLL filename.'
}
if ($filename -ieq 'blacktearemos_extensions.dll') {
    throw 'Use SignExtension.ps1 for the bundled runtime.'
}
$outputDirectory = [IO.Path]::GetDirectoryName($resolvedDll)
$temporaryPath = Join-Path $outputDirectory ([IO.Path]::GetRandomFileName())
$privateBlob = $null
$privateKey = $null
$signer = $null
$packageOutput = $null
$temporaryOwned = $false
$image = [IO.File]::Open($resolvedDll, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
$hasher = [Security.Cryptography.SHA256]::Create()
try {
    if ($image.Length -le 0 -or $image.Length -gt 134217728) {
        throw 'The extension image size is outside the loader limit.'
    }
    $imageBytes = New-Object byte[] ([int]$image.Length)
    $position = 0
    while ($position -lt $imageBytes.Length) {
        $received = $image.Read($imageBytes, $position, $imageBytes.Length - $position)
        if ($received -eq 0) {
            throw 'The extension image could not be read completely.'
        }
        $position += $received
    }
    $magic = [Text.Encoding]::ASCII.GetBytes('WRG-EXTENSION-V2')
    if ($imageBytes.Length -ge 32 -and
        [Text.Encoding]::ASCII.GetString($imageBytes, $imageBytes.Length - 32, 16) -ceq 'WRG-EXTENSION-V2') {
        throw 'The DLL already has an embedded signature. Supply a fresh unsigned build.'
    }
    if ($imageBytes.Length -lt 256 -or [BitConverter]::ToUInt16($imageBytes,0) -ne 0x5A4D) {
        throw 'Expected a Win32 DLL.'
    }
    $pe = [BitConverter]::ToUInt32($imageBytes, 60)
    if ($pe -gt $imageBytes.Length - 24 -or [BitConverter]::ToUInt32($imageBytes,$pe) -ne 0x4550 -or
        [BitConverter]::ToUInt16($imageBytes,$pe+4) -ne 0x14c -or
        !([BitConverter]::ToUInt16($imageBytes,$pe+22) -band 0x2000)) {
        throw 'Expected a Win32 DLL.'
    }
    $image.Position = 0
    $imageHash = [BitConverter]::ToString($hasher.ComputeHash($image)).Replace('-', '')
    Add-Type -AssemblyName System.Security
    $protectedKey = [IO.File]::ReadAllBytes($privatePath)
    $entropy = [Text.Encoding]::ASCII.GetBytes('WRG-EXTENSION-KEY/1')
    $privateBlob = [Security.Cryptography.ProtectedData]::Unprotect($protectedKey, $entropy,
        [Security.Cryptography.DataProtectionScope]::CurrentUser)
    $privateKey = [Security.Cryptography.CngKey]::Import($privateBlob,
        [Security.Cryptography.CngKeyBlobFormat]::EccPrivateBlob)
    $publicBlob = $privateKey.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob)
    $keyId = [BitConverter]::ToString($hasher.ComputeHash($publicBlob)).Replace('-', '')
    $header = [IO.File]::ReadAllText($trustHeader)
    $pinnedKey = [regex]::Match($header, 'KEY_ID\[\] = "([0-9A-F]{64})";')
    if (-not $pinnedKey.Success -or $pinnedKey.Groups[1].Value -cne $keyId) {
        throw 'The private key does not match the public key pinned in the patcher source.'
    }
    $lines = @(
        'WRG-MOD-DLL/1'
        "file=$filename"
        'arch=x86'
        "dll_sha256=$imageHash"
        "key_id=$keyId"
    )
    $manifest = [Text.Encoding]::UTF8.GetBytes(($lines -join "`n") + "`n")
    $signer = [Security.Cryptography.ECDsaCng]::new($privateKey)
    $signature = $signer.SignHash($hasher.ComputeHash($manifest))
    if ($signature.Length -ne 64) {
        throw 'The signature is not the loader P-256 format.'
    }
    if ($manifest.Length -gt 4096 -or -not [BitConverter]::IsLittleEndian) {
        throw 'The embedded manifest or signing host is unsupported.'
    }
    $footer = New-Object byte[] 32
    [Array]::Copy($magic, 0, $footer, 0, 16)
    [Array]::Copy([BitConverter]::GetBytes([uint64]$image.Length), 0, $footer, 16, 8)
    [Array]::Copy([BitConverter]::GetBytes([uint32]$manifest.Length), 0, $footer, 24, 4)
    $packageOutput = [IO.File]::Open($temporaryPath, [IO.FileMode]::CreateNew,
        [IO.FileAccess]::Write, [IO.FileShare]::None)
    $temporaryOwned = $true
    $packageOutput.Write($imageBytes, 0, $imageBytes.Length)
    $packageOutput.Write($manifest, 0, $manifest.Length)
    $packageOutput.Write($signature, 0, $signature.Length)
    $packageOutput.Write($footer, 0, $footer.Length)
    $packageOutput.Flush($true)
    $packageOutput.Dispose()
    $packageOutput = $null
    $image.Dispose()
    [IO.File]::Replace($temporaryPath, $resolvedDll, [System.Management.Automation.Language.NullString]::Value)
    [pscustomobject]@{ image = $resolvedDll; format = 'WRG-EXTENSION-V2'; sha256 = $imageHash }
} finally {
    if ($null -ne $packageOutput) {
        $packageOutput.Dispose()
    }
    if ($temporaryOwned -and (Test-Path -LiteralPath $temporaryPath)) {
        [IO.File]::Delete($temporaryPath)
    }
    if ($null -ne $signer) {
        $signer.Dispose()
    }
    if ($null -ne $privateKey) {
        $privateKey.Dispose()
    }
    if ($null -ne $privateBlob) {
        [Array]::Clear($privateBlob, 0, $privateBlob.Length)
    }
    $hasher.Dispose()
    $image.Dispose()
}
