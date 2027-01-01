# How Zero Works

**Zero** is a lightweight, portable cross-platform utility combining an **Application Uninstaller**, a **Deep Residual Cleaner**, and a **Real-Time Process Manager**. This guide explains how each core system works under the hood, best practices for using Zero safely, common issues you might encounter, and how to resolve them.

---

## 1. High-Level Architecture

Zero separates platform-specific OS operations from the user interface:

```mermaid
flowchart TD
    UI["User Interface (Win32 on Windows / Qt6 on Linux & macOS)"]
    UI --> AM["App Scanner & Uninstaller"]
    UI --> CL["Deep Residual Cleaner"]
    UI --> PM["Real-Time Process Manager"]
    UI --> UP["Update Checker / In-Place Updater"]

    AM --> OS1["Registry / AppX (Win) | dpkg/rpm/pacman/flatpak/snap (Linux) | .app / Homebrew Cask (macOS)"]
    CL --> OS2["Program Files, AppData, ProgramData, Registry | ~/.config, ~/.local/share, ~/.cache, ~/.var/app, ~/snap | ~/Library"]
    PM --> OS3["Toolhelp32 & PSAPI (Win) | /proc (Linux) | libproc (macOS)"]
    UP --> GH["GitHub Releases API (hamzabellouch/zero)"]
```

---

## 2. Core Workflows

### A. Application Discovery & Uninstallation
1. **Desktop & Store Scanning:**
   - **Windows:** Enumerates 32-bit and 64-bit desktop programs from the Windows Registry (`HKLM` / `HKCU` Uninstall keys) as well as Microsoft Store (UWP/MSIX) packages.
   - **Linux:** Discovers `.desktop` applications along with `apt`, `dnf`, `pacman`, `flatpak`, and `snap` packages.
   - **macOS:** Scans `/Applications`, `/Applications/Utilities`, `/System/Applications`, `/System/Applications/Utilities`, and `~/Applications` for `.app` bundles, as well as Homebrew Cask (`/opt/homebrew/Caskroom`, `/usr/local/Caskroom`).
2. **Uninstallation:**
   - Launches the application's built-in uninstaller (standard or silent mode) or invokes the OS package manager (`Remove-AppxPackage` on Windows Store apps, `pkexec` on Linux system packages and `flatpak uninstall` for Flatpak apps, `brew uninstall --cask` for Homebrew Casks, or `osascript` / Trash for macOS `.app` bundles).

---

### B. Deep Residual Cleanup & Sibling Protection
After an uninstaller finishes, applications often leave behind folders, cache files, and registry entries. Zero handles this safely:

```mermaid
flowchart LR
    A["Uninstall Completed"] --> B["Generate Sibling Exclusions"]
    B --> C["Scan Leftover Files & Registry Keys"]
    C --> D["User Reviews & Selects Items"]
    D --> E["Safe Deletion (Recycle Bin / Trash + Registry Purge)"]
```

- **Sibling Application Protection (Windows):** Before scanning, Zero inspects other installed apps from the same vendor/publisher (for example, keeping shared Adobe or JetBrains folders intact if another product from that vendor is still installed).
- **Recoverable File Deletion:** On Windows, leftover files and folders are sent to the **Recycle Bin** (`FOF_ALLOWUNDO`) first (falling back to direct removal only if Recycle Bin deletion fails or for `WindowsApps` package folders); on Linux and macOS, items are moved to **Trash** first (with an optional prompt before permanent deletion if Trash is unavailable).

---

### C. Real-Time Process Manager
- Samples active processes at a steady interval (~1.5 s / 1500 ms) to display per-process and system-wide **CPU %**, **RAM usage**, **Disk I/O**, and **Network activity**.
- **Process Grouping & Tree Termination:** Multi-process apps (such as browsers or Electron apps) can be inspected together, and an entire process tree can be terminated in one action before uninstalling or cleaning locked files.

---

### D. In-Place Auto-Updater (Windows)
When you click **Update In-Place** in the update dialog on Windows:

```mermaid
sequenceDiagram
    participant App as Zero.exe (Running)
    participant GH as GitHub Releases
    participant Disk as Local Folder

    App->>GH: Query latest release & download package
    App->>Disk: Verify SHA-256 (if provided) & PE header (extract via tar.exe only if .zip) -> Zero.new.exe
    App->>Disk: Rename running Zero.exe -> Zero.old.exe
    App->>Disk: Move Zero.new.exe -> Zero.exe
    App->>Disk: Launch new Zero.exe & exit
    Disk->>Disk: New Zero.exe deletes Zero.old.exe on startup
```

> [!NOTE]
> On **Linux** and **macOS**, **Check for Updates...** also queries the GitHub Releases API directly (with optional SHA-256 verification), updates **AppImage** builds in-place on Linux, and downloads `.deb` / `.dmg` / `.pkg` releases to your Downloads folder (with a button to open the [GitHub Releases](https://github.com/hamzabellouch/zero/releases) page manually).

---

## 3. Best Practices & Usage Notes

- **Use a Dedicated Folder (Windows):** Instead of running `Zero.exe` directly from `Downloads`, move it to a dedicated folder such as `C:\Apps\Zero\Zero.exe`. Files in `Downloads` are scrutinized much more strictly by Windows SmartScreen and antivirus heuristics.
- **Close Target Apps Before Cleaning:** If an app is still running in the background (e.g., system tray or background updater), terminate it from Zero's **Process Manager** tab before uninstalling or scanning leftovers.
- **Review Leftovers Before Deleting:** Always glance through the detected leftover paths and registry keys in the scan results dialog before confirming deletion.
- **Administrator Privileges:** On Windows, `Zero.exe` embeds `requireAdministrator` in its manifest and automatically requests Administrator elevation at launch so it can run uninstallers and clean system-wide leftovers (`Program Files`, `WindowsApps`, or `HKLM` registry keys). On Linux, Zero runs as a standard user and prompts for `pkexec` authentication only when uninstalling system packages.

---

## 4. Potential Issues & How to Solve Them

### 1. Windows Defender / SmartScreen Warning on Portable `.exe`
- **Symptom:** Windows Defender quarantines `Zero.exe` or SmartScreen shows *"Windows protected your PC"* / *"Unknown publisher"*.
- **Cause:** `Zero.exe` is distributed unsigned unless code-signing secrets are configured during release builds. New releases initially have low cloud reputation until enough users download them.
- **Solution:**
  1. Open **Windows Security** → **Protection history** → select the alert → **Actions** → **Restore** (or **Allow on device**).
  2. Move `Zero.exe` out of `Downloads` into a dedicated folder (e.g., `C:\Apps\Zero`).
  3. If **Update In-Place** is blocked, click **Go to GitHub** in the update dialog and download the latest release manually.

### 2. macOS Gatekeeper Blocks Opening `Zero.app`
- **Symptom:** macOS displays *"Zero cannot be opened because the developer cannot be verified"* or *"is damaged and can't be opened"*.
- **Cause:** The macOS build is currently distributed without an Apple Developer ID signature or notarization.
- **Solution:**
  1. Open **System Settings** → **Privacy & Security**, scroll down, and click **Open Anyway**.
  2. Alternatively, clear the quarantine attribute from Terminal:
     ```bash
     xattr -cr /path/to/Zero.app
     ```

### 3. Access Denied / Locked Files During Cleanup
- **Symptom:** Some leftover files or folders fail to delete.
- **Cause:** A background service, shell extension, or running process from the uninstalled app still holds a lock on the file, or the folder is owned by `TrustedInstaller` / `SYSTEM` (common in `WindowsApps`).
- **Solution:**
  1. Terminate any remaining processes of that application in Zero's **Process Manager**.
  2. Re-run Zero **as Administrator** and retry the leftover scan/cleanup.
  3. If a shell extension DLL is locked by `explorer.exe`, rebooting the system will release the lock.

### 4. Linux Permission Prompt (`pkexec`) When Uninstalling System Packages
- **Symptom:** Uninstalling `apt`, `dnf`, `pacman`, or `snap` packages prompts for your system password.
- **Cause:** Removing system-wide packages requires root privileges via Polkit (`pkexec`).
- **Solution:** Enter your user password when prompted to authorize the package manager removal.

### 5. Accidentally Deleted a Needed Folder During Leftover Cleanup
- **Solution:** Open your OS **Recycle Bin** (Windows) or **Trash** (Linux/macOS), locate the deleted folder, and click **Restore**.

---

## 5. Need Help or Want to Report an Issue?

If you encountered any problem, please fill out this form. It will take approximately 20 seconds.

https://forms.gle/DFUCfFAzdnmEcSBq7
