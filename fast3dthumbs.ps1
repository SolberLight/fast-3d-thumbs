<#
  fast3dthumbs.ps1 — install / uninstall / status / refresh for the fast STL/3MF/OBJ/3DM thumbnail handler.
  Per-user only (HKCU); no admin needed. Handler runs in Windows' isolated thumbnail process
  (dllhost), so a bad file can never take Explorer down.

    .\fast3dthumbs.ps1 status
    .\fast3dthumbs.ps1 install            # takes over .stl .3mf .obj .3dm thumbnails
    .\fast3dthumbs.ps1 refresh <folder>   # re-generate cached thumbnails in a folder (recursive)
    .\fast3dthumbs.ps1 uninstall          # restores whatever handler was there before (e.g. F3D)
#>
param(
    [ValidateSet('status', 'install', 'uninstall', 'refresh')][string]$Action = 'status',
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Path
)
$ErrorActionPreference = 'Stop'
$Clsid = '{7A3D1C52-9E4B-4F1A-B6C8-2D5E8F013A47}'
$ThumbIid = '{e357fccd-a995-4576-b01f-234630154e96}'
$Exts = '.stl', '.3mf', '.obj', '.3dm'
$Dir = $PSScriptRoot
$Dll = Join-Path $Dir 'fast3dthumbs.dll'
$StateFile = Join-Path $Dir 'previous_handlers.json'
$HKCU = [Microsoft.Win32.Registry]::CurrentUser

if (-not ('F3T.Shell' -as [type])) {
    Add-Type -Namespace F3T -Name Shell -MemberDefinition @'
[DllImport("shell32.dll")] public static extern void SHChangeNotify(int e, uint f, IntPtr a, IntPtr b);
[DllImport("shlwapi.dll", CharSet = CharSet.Unicode)] public static extern int AssocQueryString(int flags, int str, string assoc, string extra, System.Text.StringBuilder outStr, ref int len);
'@
}
function Send-AssocChanged { [F3T.Shell]::SHChangeNotify(0x08000000, 0x1000, [IntPtr]::Zero, [IntPtr]::Zero) }
# The handler Explorer will actually use, after HKCU/HKLM/ProgID/SystemFileAssociations precedence.
function Get-EffectiveHandler($ext) {
    $sb = New-Object System.Text.StringBuilder 260; $n = 260
    if ([F3T.Shell]::AssocQueryString(0, 16 <# ASSOCSTR_SHELLEXTENSION #>, $ext, $ThumbIid, $sb, [ref]$n) -eq 0) { return $sb.ToString() }
    return $null
}
function Show-Effective {
    $allOk = $true
    foreach ($e in $Exts) {
        $c = Get-EffectiveHandler $e
        $ok = $c -and ($c -eq $Clsid)
        if (-not $ok) { $allOk = $false }
        $what = if ($ok) { 'fast3dthumbs  OK' } elseif ($c) { "$c  (not fast3dthumbs)  $(Get-HandlerName $c)" } else { '(no thumbnail handler)' }
        Write-Host ('{0,-5} Explorer uses: {1}' -f $e, $what)
    }
    return $allOk
}

function Get-Handler($ext) {
    $k = $HKCU.OpenSubKey("Software\Classes\$ext\shellex\$ThumbIid")
    if ($k) { $v = $k.GetValue(''); $k.Close(); return $v }
    return $null
}
function Get-HandlerName($clsid) {
    if (-not $clsid) { return '(none in HKCU - machine-wide default applies)' }
    foreach ($root in 'HKCU:\Software\Classes\CLSID', 'HKLM:\Software\Classes\CLSID') {
        $p = "$root\$clsid\InprocServer32"
        if (Test-Path $p) { return (Get-Item $p).GetValue('') }
    }
    return '(unregistered CLSID)'
}

switch ($Action) {
    'status' {
        $null = Show-Effective
        if (Test-Path $StateFile) { "previous handlers saved in $StateFile" }
    }
    'install' {
        if (-not (Test-Path $Dll)) { throw "DLL not found: $Dll (run build.cmd)" }
        if ($Dir -match '\\AppData\\Local\\Temp\\|\\Temp\d*_') { throw "Running from a temporary/zip folder ($Dir). Extract the folder somewhere permanent first (e.g. C:\Tools\fast3dthumbs) - Explorer loads the DLL from where it is." }
        # Remember each extension's original handler the first time we take it over.
        $prev = [ordered]@{}
        if (Test-Path $StateFile) { (Get-Content $StateFile -Raw | ConvertFrom-Json).PSObject.Properties | ForEach-Object { $prev[$_.Name] = $_.Value } }
        $changed = $false
        foreach ($e in $Exts) {
            if (-not $prev.Contains($e)) {
                $cur = Get-Handler $e
                if ($cur -eq $Clsid) { $cur = $null }
                $prev[$e] = $cur; $changed = $true
            }
        }
        if ($changed) { $prev | ConvertTo-Json | Set-Content -Encoding UTF8 $StateFile; "saved previous handlers -> $StateFile" }
        $k = $HKCU.CreateSubKey("Software\Classes\CLSID\$Clsid")
        $k.SetValue('', 'Fast3DThumbs STL/3MF Thumbnail Provider'); $k.Close()
        $k = $HKCU.CreateSubKey("Software\Classes\CLSID\$Clsid\InprocServer32")
        $k.SetValue('', $Dll); $k.SetValue('ThreadingModel', 'Apartment'); $k.Close()
        foreach ($e in $Exts) {
            $k = $HKCU.CreateSubKey("Software\Classes\$e\shellex\$ThumbIid")
            $k.SetValue('', $Clsid); $k.Close()
            "$e -> fast3dthumbs"
        }
        Send-AssocChanged
        if (Show-Effective) { 'installed. Already-cached thumbnails stay until refreshed: refresh.cmd <folder> (or drag a folder onto it)' }
        else { Write-Warning 'Registered, but another handler still takes precedence for the extension(s) above (registered on the file type''s ProgID). Thumbnails for those will not change.' }
    }
    'uninstall' {
        $prev = if (Test-Path $StateFile) { Get-Content $StateFile -Raw | ConvertFrom-Json } else { $null }
        foreach ($e in $Exts) {
            $old = if ($prev) { $prev.$e } else { $null }
            if ($old) {
                $k = $HKCU.CreateSubKey("Software\Classes\$e\shellex\$ThumbIid"); $k.SetValue('', $old); $k.Close()
                "$e -> restored $old"
            } elseif ((Get-Handler $e) -eq $Clsid) {
                $HKCU.DeleteSubKey("Software\Classes\$e\shellex\$ThumbIid", $false)
                "$e -> removed (machine-wide default applies)"
            }
        }
        $HKCU.DeleteSubKeyTree("Software\Classes\CLSID\$Clsid", $false)
        if (Test-Path $StateFile) { Remove-Item $StateFile }
        Send-AssocChanged
        'uninstalled. Run "refresh <folder>" to regenerate thumbnails with the restored handler.'
    }
    'refresh' {
        if (-not $Path) { throw 'usage: fast3dthumbs.ps1 refresh <folder> [more folders]' }
        & (Join-Path $Dir 'refresh.exe') @Path
    }
}
