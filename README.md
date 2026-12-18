# fast3dthumbs

Fast Windows Explorer thumbnails for **.stl**, **.3mf**, **.obj** and **.3dm** (Rhino) files.
It needs 64-bit (x64) Windows 10 or 11, installs for the current user only, and needs no admin rights.

## Download and install
1. Download `fast3dthumbs-<version>.zip` from [Releases](../../releases).
2. **Extract it somewhere permanent**, for example `C:\Tools\fast3dthumbs`. Explorer loads the DLL from that
   folder. Don't run it from inside the zip or from a temp folder, and don't move it afterwards.
3. Double-click **`install.cmd`**.
4. Drag a folder with 3D files onto **`refresh.cmd`**. Running it with no folder refreshes Downloads.
   Until then, Windows keeps showing the thumbnails it had already cached.

To remove it, double-click **`uninstall.cmd`**. It puts back whatever handled each file type before.

## Speed
Each value is the time per thumbnail, measured on the same files with the handler called directly (no cache):

| | STL | 3MF | OBJ | 3DM |
|---|---|---|---|---|
| F3D 3.5 | ~530 ms | ~570 ms, failed on 16 of 40 Bambu/Orca projects | ~625 ms | — |
| CHITUBOX / PowerToys | 300–1700 ms | — | — | — |
| **fast3dthumbs** | **~14 ms** | **~10 ms** | **~43 ms** (a 158 MB file: 0.3 s) | **~2 ms** |

Through Explorer's real thumbnail path, a folder of 15 STL files took 0.5 s instead of 14.5 s with F3D.

## How it works
- **STL** (binary and ASCII) and **OBJ** are parsed and drawn by a small built-in software rasterizer.
  It renders at 3× and scales down for smooth edges. STL is treated as Z-up and OBJ as Y-up. No external program runs and no GPU is used.
- **3MF**: shows the preview image that the slicer or designer embedded in the file.
  If there is none, the meshes are parsed and drawn.
- **3DM**: shows the preview image that Rhino saves in the file. It works with Rhino 2–8 files.
  A file saved without a preview, such as one written by a script, gets no thumbnail.
- Windows runs it in its isolated thumbnail process (`dllhost.exe`), not inside Explorer, so a broken
  file can't crash Explorer.
- The file type is detected from the file contents. A compiler `.obj` file (from Visual Studio) is
  recognised as not being a mesh and keeps the generic icon.

## Options
After changing an option, refresh the folder:
```
reg add HKCU\Software\Fast3DThumbs /v Color   /d FF8FB1 /f    (mesh colour RRGGBB, default C9D3E0)
reg add HKCU\Software\Fast3DThumbs /v 3MFMode /d plate  /f    (embedded | plate | render)
```
`3MFMode` values:
- `embedded` (default): the file's own thumbnail. For MakerWorld downloads this is the designer's cover photo.
- `plate`: prefers the slicer's plate render.
- `render`: always draws the mesh.

## Command line
```powershell
.\fast3dthumbs.ps1 status                    # the handler Explorer actually uses per extension
.\fast3dthumbs.ps1 install | uninstall
.\fast3dthumbs.ps1 refresh <folder> [...]    # regenerate cached thumbnails (recursive), no Explorer restart
bench.exe <dll|{CLSID}> <size> <outdir|-> <files...>   # time any thumbnail handler
```

## Build from source
The build needs Visual Studio 2019 or later (Community or Build Tools) with the C++ desktop workload.
```
build.cmd                         # -> fast3dthumbs.dll, refresh.exe, bench.exe
powershell .\package.ps1 -Version v1.0.0   # -> dist\fast3dthumbs-v1.0.0.zip
```
If the DLL is installed and locked, stop the thumbnail process first:
`Get-Process dllhost | ? { $_.Modules.ModuleName -contains 'fast3dthumbs.dll' } | Stop-Process`

The code uses only the Windows SDK: OPC for 3MF, WIC for PNG, and a built-in inflate for 3DM previews.
There are no third-party libraries.
The binaries are unsigned, so some antivirus tools may ask about them once.
