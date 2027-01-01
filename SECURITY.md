# Security Policy

## Supported Versions

The following versions of Zero are currently supported with security, stability, and privacy updates.

| Version       | Supported          |
| ------------- | ------------------ |
| + 0.1.2-beta  | :white_check_mark: |
| < 0.1.2-beta  | :x:                |



## Reporting a Vulnerability

If you discover a security vulnerability, unexpected file deletion behavior, privacy issue, or any bug that could negatively affect user system stability or data integrity, please report it responsibly.

### Before Reporting
Please make sure that:
- The issue is reproducible
- You are using the latest supported version of Zero
- The issue is not caused by third-party modifications, corrupted operating system installations, or unofficial repackaged builds

### How to Report
You can report vulnerabilities through:
- GitHub Issues (for non-sensitive reports and general bug reports)
- E-mail: hamzabellouchcontact@gmail.com / [Forms](https://forms.gle/Xm9ZcHWysHcNazuT9) 

When reporting, please include:
- Operating system and version/architecture (e.g., Windows 11 23H2 x64, Ubuntu 24.04 LTS, macOS 14 Sonoma)
- Zero application version and build target (Native Win32 Standalone or Qt6 Cross-Platform)
- Execution privilege level (Standard User vs. Run as Administrator / elevated)
- Steps to reproduce the issue
- Screenshots, crash logs, or console error messages if available
- A clear explanation of the potential security, system stability, or data safety impact

### Response Policy
Security reports are reviewed as quickly as possible.  
If the issue is confirmed:
- The vulnerability will be investigated, verified, and patched
- A fix will be included in the next update release
- Credit may be given to the reporter if requested

If the report is invalid, incomplete, or not reproducible, it may be closed without action.



## Security & Architecture Notes

Zero is designed with a strict **Privacy-First & On-Device Security Model**:

- **Local Execution:** Software uninstallation, residual cleaning, and process monitoring operate 100% locally on your computer. No software inventories, process metrics, or telemetry data is ever transmitted to external servers.
- **Safe Residual Deletion:** Leftover files and folders identified during cleanup are sent first to the operating system's Recycle Bin (`SHFileOperationW` with `FOF_ALLOWUNDO` on Windows) or Trash (on Linux and macOS) whenever possible, helping users recover unintentionally removed files. On Windows, direct removal is used only as a fallback when Recycle Bin deletion fails or for `WindowsApps` package folders; on Linux and macOS, permanent deletion occurs only after user confirmation if Trash is unavailable.
- **Sibling Application Protection (Windows):** An intelligent tokenized heuristic engine isolates sibling software from the same publisher (e.g. Adobe Acrobat vs. Adobe Photoshop), helping prevent shared vendor libraries and sibling installations from being touched.
- **System Directory Isolation:** Zero actively prevents scanning or deleting core operating system paths (`Windows`, `System32`, `Microsoft`, etc.) and protected registry hives via hardcoded safety safeguards.
- **Controlled Privilege Model:** On Windows, `Zero.exe` embeds `requireAdministrator` in its manifest and automatically requests administrative elevation at launch to manage system-wide software and protected registry keys. On Linux and macOS, Zero runs under standard user permissions and requests elevation (such as `pkexec` on Linux) only when removing system-wide packages.
- **Transient Memory Handling:** All process snapshots, resource counters, and leftover scan lists are maintained solely in volatile memory (RAM) and are immediately discarded upon dialog closure or exit, keeping system footprint minimal and secure.
- **On-Demand Secure Updates:** Checking for updates connects exclusively to the official public GitHub Releases API (`api.github.com/repos/hamzabellouch/zero/releases/latest`) over encrypted HTTPS using native Windows `WinINet` (or Qt Network on Linux and macOS). It transmits zero user telemetry, analytics, cookies, or device identifiers. Downloads are verified with SHA-256 when a digest or checksum asset is provided, validated against executable headers (`PE` on Windows, `ELF` on Linux AppImage), and swapped atomically for in-place updates (Windows `.exe` and Linux AppImage).
- **Targeted WindowsApps Residual Remediation:** When removing leftover WindowsApps package folders, Zero targets strictly the verified, isolated package directory via granular security identifier (SID) permissions, preventing permission leakage to sibling system directories.
