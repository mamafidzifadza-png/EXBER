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

**Output:** `build/injector.exe` + `build/payload.dll`

## Usage

```bat
# Inject ke Roblox yang sudah berjalan (Manual Map)
injector.exe payload.dll

# Tunggu Roblox launch, lalu auto-inject
injector.exe payload.dll --wait

# Mode LoadLibrary (untuk debugging)
injector.exe payload.dll --ll
```

## Roadmap Komponen

- [x] **Injector Core** — DLL injection (LoadLibrary + Manual Map + Thread Hijack)
- [ ] **Luau VM Hook** — Hook Roblox Luau scheduler, task.spawn, getgenv
- [ ] **UNC Implementation** — 100% Unified Naming Convention functions
- [ ] **IPC Server** — Named Pipe komunikasi injector ↔ UI
- [ ] **Script Hub** — UI dengan editor Luau + built-in scripts
- [ ] **Auto-inject** — Launch Roblox + inject otomatis dengan delay tuning
