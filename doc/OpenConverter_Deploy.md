# Deploy the OpenConverter for Windows Users

## Build Windows x64 installers

Use Windows PowerShell 5.1 or PowerShell 7 from the repository root. Install
Inno Setup 6.3 or later in the 6.x series for the `x64compatible` architecture
setting and WiX Toolset 3.14 for the MSI. The script looks for `ISCC.exe` on
`PATH` and in the default installation directories. It looks for WiX's
`heat.exe`, `candle.exe` and `light.exe` under `%WIX%\bin`, on `PATH` and in
the default WiX v3 installation directory.

Prepare `OpenConverter_win64` using the Windows deployment step in
[build.yaml](../.github/workflows/build.yaml). Include `OpenConverter.exe`,
the Qt libraries and plugins, FFmpeg and MSVC runtime DLLs, `LICENSE`,
`THIRD_PARTY_NOTICES.md` and the `licenses` directory. Both installers include
the entire folder. The release workflow also archives it as `OpenConverter_win64.zip`.

```powershell
& .\packaging\windows\make-installers.ps1 -PayloadDir "OpenConverter_win64" -OutputDir "OpenConverter_win64_installers"
```

The default Windows PowerShell execution policy on Windows clients can block
unsigned scripts. After reviewing the script, you can use the default folders
and set the execution policy for this process only.

```powershell
powershell -ExecutionPolicy Bypass -File packaging\windows\make-installers.ps1
```

| Parameter | Default and purpose |
| --- | --- |
| `-PayloadDir` | `OpenConverter_win64`, the deployed application folder |
| `-OutputDir` | `OpenConverter_win64_installers`, a separate folder. Neither folder may contain the other. |
| `-Version` | Read from `src\CMakeLists.txt`. Override with `major.minor.patch[.revision]`. MSI compares the first three fields, up to `255.255.65535`. |
| `-RepoRoot` | Two directories above the script, containing the project version, icon and GPL license |
| `-SkipInno` | Build only the MSI, without requiring Inno Setup |
| `-SkipMsi` | Build only the EXE, without requiring WiX |

The script writes `OpenConverter_win64_Setup.exe` and `OpenConverter_win64.msi`
to the output folder. Install only one format at a time. Both add a Start menu
shortcut. The EXE wizard offers an optional desktop shortcut. For a silent,
per-machine MSI installation with a desktop shortcut, run this command from
an elevated PowerShell session in the output folder.

```powershell
msiexec.exe /i OpenConverter_win64.msi /qn INSTALLDESKTOPSHORTCUT=1
```

Omit `INSTALLDESKTOPSHORTCUT=1` to skip the desktop shortcut. To keep the
shortcut during a silent MSI major upgrade, pass `INSTALLDESKTOPSHORTCUT=1`
again on the upgrade command line.

## Legacy manual packaging with Enigma Protector

### 1. Run in Release Mode
- Click the computer icon on the left side of Qt.
- Select "Release."
- Click "Run" to build the project.

### 2. Locate the Release Folder
- After the build completes, navigate to the "build" folder.
- Find the "Release" folder containing the packaged files.

### 3. Open Qt MinGW Terminal

- Go to the Start menu.
- Search for "min."
- Select "Qt MinGW" to open the terminal.

### 4. Deploy Dependencies with windeployqt
- Copy the path to the folder containing the newly generated .exe file.
- In the terminal:
  - Type `windeployqt`.
  - Paste the path (Ctrl+V).
  - Append a backslash (`\`) followed by the .exe file name.
- Press Enter to execute.

### 5. Download Enigma Protector
- Use a new software tool for advanced packaging.
- Download it from: [https://enigmaprotector.com/en/downloads.html](https://enigmaprotector.com/en/downloads.html).

### 6. Package the .exe with Enigma Protector
- Use the "Release" folder from the previous step as the base.
- Load the generated .exe file into the software.
- The software will automatically create a new file named `originalname_boxed.exe`.

### 7. Configure and Compress
- In the bottom left corner, click "Add."
- Select "Select Folder (Recursive)."
- Under "File Options":
  - Check the "Compress Files" box.
- Proceed with the packaging process.

### 8. Create Final Archive

- Combine the packaged .exe file with the DLL files from FFmpeg’s "bin" directory.
- Create a single compressed archive (e.g., ZIP file).
