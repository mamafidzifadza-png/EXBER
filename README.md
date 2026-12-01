# RbxExecutor — Injector Core

Executor Roblox level tinggi mirip Synapse Z. Project ini dibangun modular — setiap komponen dikerjakan terpisah.

## Struktur Project

```
roblox-executor/
├── include/
│   ├── injector.hpp      ← Header utama (class + struct definitions)
│   └── shellcode.hpp     ← PIC loader stub (dieksekusi di proses target)
├── injector/
│   ├── main.cpp          ← CLI entry point
│   ├── injector.cpp      ← Core injection logic (LoadLibrary + Manual Map)
│   └── process.cpp       ← Process utilities (FindPID, OpenTarget, dll)
├── payload/
│   └── dllmain.cpp       ← Payload DLL skeleton (diinject ke Roblox)
└── CMakeLists.txt        ← Build config
```

## Injection Methods

| Method | Stealth | Kecepatan | Notes |
|--------|---------|-----------|-------|
| `LoadLibrary` | ★☆☆ | Cepat | Debug only, mudah dideteksi |
| `ManualMap` | ★★★ | Sedang | Tidak muncul di module list, header dierase |
| `ThreadHijack` | ★★★ | Sedang | Tidak buat thread baru |

## Build

**Requirements:**
- Visual Studio 2022 (dengan C++ Desktop Development workload)
- Windows SDK 10.0+
- CMake 3.20+

```bat
mkdir build
cd build
cmake .. -G "Visual Studio 17 2022" -A x64
cmake --build . --config Release
```

**Output:** `build/Release/exber_injector.exe`, `build/Release/exber_payload.dll`, `build/Release/exber_host.exe`, `build/Release/ui.html`

## Usage

### Desktop UI (recommended)

```
exber_host.exe
```

Letakkan `exber_host.exe`, `ui.html`, dan `exber_payload.dll` di folder yang sama.
Host akan meminta elevasi (UAC), membuka window EXBER, lalu tombol **Attach**
menjalankan injector dan menyambung ke named pipe payload. Butuh
Microsoft Edge WebView2 Runtime (sudah terpasang di Windows 10/11 modern).

### CLI injector

```bat
# Inject ke Roblox yang sudah berjalan (Manual Map)
exber_injector.exe exber_payload.dll

# Tunggu Roblox launch, lalu auto-inject
exber_injector.exe exber_payload.dll --wait

# Mode LoadLibrary (untuk debugging)
exber_injector.exe exber_payload.dll --ll
```

## Roadmap Komponen

- [x] **Injector Core** — DLL injection (LoadLibrary + Manual Map + Thread Hijack)
- [ ] **Luau VM Hook** — Hook Roblox Luau scheduler, task.spawn, getgenv
- [ ] **UNC Implementation** — 100% Unified Naming Convention functions
- [ ] **IPC Server** — Named Pipe komunikasi injector ↔ UI
- [ ] **Script Hub** — UI dengan editor Luau + built-in scripts
- [ ] **Auto-inject** — Launch Roblox + inject otomatis dengan delay tuning
