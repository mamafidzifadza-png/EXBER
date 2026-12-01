# EXBER — External Roblox Executor

Executor Roblox dengan pendekatan **external**: tidak ada DLL, tidak ada remote
thread, dan tidak ada kode yang dijalankan di dalam proses Roblox. Semua akses
dilakukan dari proses EXBER sendiri lewat `ReadProcessMemory` / `WriteProcessMemory`
(atau `Nt*` equivalent).

Pendekatan ini setara level 3–4 (thread identity CoreScript), bukan level 8.
Trade-off-nya: tidak bisa menembus Hyperion, tapi juga tidak perlu menembusnya.

## Arsitektur

```
exber_host.exe (Win32 + WebView2)
   │  window.exber  ←→  bridge JS
   │
   ├── rbx::Process   cari + buka RobloxPlayerBeta.exe
   ├── rbx::Memory    read/write/alloc/protect ke proses target
   ├── rbx::Scanner   AOB scan di image Roblox
   └── rbx::OffsetStore  offsets.json per versi Roblox

exber_probe.exe  diagnosa attach dari console (tanpa UI)
```

Tahap eksekusi (menulis bytecode ke ModuleScript `en-us`) belum aktif. Attach,
pembacaan memori, dan pattern scan sudah nyata dan bisa diverifikasi.

## Struktur

```
include/
├── rbx/
│   ├── process.hpp      proses + module + versi
│   ├── memory.hpp       read/write/alloc/protect
│   ├── pattern.hpp      AOB pattern + scanner
│   └── offsets.hpp      offset store per versi
rbx/
├── process.cpp
├── memory.cpp
├── pattern.cpp
└── offsets.cpp
host/main.cpp            window + WebView2 + bridge (external only)
tools/probe.cpp          CLI diagnosa
injector/, payload/      jalur internal lama (frozen, tidak dipakai host)
offsets.json             offset per versi Roblox
```

## Build

Butuh Visual Studio 2022 (Desktop C++), Windows SDK, CMake 3.20+.

```bat
cmake -B build -A x64 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

Output: `build/Release/exber_host.exe`, `exber_probe.exe`, `ui.html`,
`offsets.json`.

## Pemakaian

### UI desktop

```
exber_host.exe
```

Letakkan `exber_host.exe`, `ui.html`, dan `offsets.json` di folder yang sama.
Host meminta elevasi (UAC), lalu tombol **Attach** membuka proses Roblox.

### Probe (diagnosa)

```bat
:: cek attach + baca memori
exber_probe.exe

:: scan AOB di image Roblox
exber_probe.exe --pattern "48 8B 05 ? ? ? ? 48 85 C0"

:: target PID tertentu
exber_probe.exe --pid 1234
```

Probe keluar dengan kode 0 kalau attach dan pembacaan image berhasil.

## offsets.json

Offset berubah setiap build Roblox, jadi disimpan sebagai data:

```json
{
  "default": {
    "ScriptContextToDataModel": 123456
  },
  "0.703.0.7030899": {
    "ScriptContextToDataModel": 654321
  }
}
```

Pencarian: versi persis → prefix terpanjang → `"default"`. Kunci yang tidak ada
bukan error; tahap yang membutuhkannya akan melaporkan offset hilang.

## Log

Host menulis `%TEMP%\exber-host.log` (dirotasi di 2 MB). Isinya setiap tahap
attach, hasil reply, dan semua output yang tampil di console UI. Kalau aplikasi
tertutup mendadak, file itu yang terakhir ditulis.

## Status

- [x] Attach external (proses, module, versi, akses baca)
- [x] Pattern scanner + offset store
- [x] UI host: satu titlebar, window persegi, status di action bar
- [ ] Resolusi `DataModel` → `ScriptContext` → `RobloxGui.Modules.Locales.en-us`
- [ ] Tulis bytecode client ke ModuleScript
- [ ] HTTP loopback untuk execute + output
- [ ] Implementasi API Lua (getgenv, hookfunction, request, file I/O)

## Jalur lama (frozen)

`injector/` dan `payload/` adalah implementasi internal (manual map + hook Luau)
dari arsitektur sebelumnya. Masih dibuild supaya referensinya tidak hilang, tapi
`exber_host.exe` sudah tidak memakainya.
