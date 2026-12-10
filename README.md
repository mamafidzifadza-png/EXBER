# EXBER — External Roblox Executor

Executor Roblox front-end: UI native (Win32 + WebView2) yang mengirim script ke
engine yang sudah jalan di dalam Roblox lewat `bridge.json` (HTTP, named pipe,
atau folder autoexec). EXBER sendiri tidak menyuntik apa pun ke client.

Untuk client 0.750, semua jalur injection klasik sudah tertutup: Hyperion/Byfron
menolak `CreateRemoteThread` dengan `STATUS_INVALID_THREAD`, `SetWindowsHookEx`
tidak pernah memetakan DLL-nya, dan `LoadLibraryW` / `LdrLoadDll` di dalam proses
mengembalikan sukses tapi tanpa module. Karena itu eksekusi diserahkan ke engine
yang sudah ada, bukan dibawa sendiri oleh EXBER.

## Arsitektur

```
exber_host.exe (Win32 + WebView2)
   │  window.exber  ←→  bridge JS
   │
   ├── bridge::Execute  kirim source ke engine lewat bridge.json
   ├── rbx::Process     cari + buka RobloxPlayerBeta.exe
   ├── rbx::Memory      read/write/alloc/protect ke proses target
   ├── rbx::Scanner     AOB scan di image Roblox
   └── rbx::OffsetStore offsets.json per versi Roblox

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

## Bridge eksekusi (`bridge.json`)

Taruh `bridge.json` di folder yang sama dengan `exber_host.exe` (contoh siap
pakai: `bridge.example.json`). Kalau file itu tidak ada, host jatuh ke pipeline
bytecode eksternal yang butuh offsets sesuai versi client.

HTTP — cocok untuk executor yang mengekspos API lokal (default: gaya Xeno,
`POST /loadstring`):

```json
{
  "type": "http",
  "url": "http://127.0.0.1:19283/loadstring?n=EXBER&pid={pid}&cn=EXBER",
  "method": "POST",
  "body": "{code}",
  "content_type": "text/plain",
  "timeout_ms": 5000
}
```

Named pipe — engine yang membaca source mentah atau Base64 dari pipe:

```json
{
  "type": "pipe",
  "pipe": "\\\\.\\pipe\\nama-pipe-engine",
  "encoding": "base64",
  "timeout_ms": 5000
}
```

Folder — untuk executor yang mengeksekusi file di folder autoexec. Path relatif
dihitung dari folder `exber_host.exe`, subfolder dibuat otomatis:

```json
{
  "type": "folder",
  "folder": "queue"
}
```

Tiap execute menulis satu file `exber_YYYYMMDD_HHMMSS_mmm.lua` berisi source
script, jadi engine tinggal memantau folder itu.

Placeholder yang diganti sebelum dikirim: `{code}` (source script), `{pid}`
(PID Roblox), `{name}` (nama chunk). Kalau `content_type` mengandung `json`,
`{code}` otomatis di-escape sebagai string JSON.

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
- [x] Bridge eksekusi: HTTP / named pipe / folder (`bridge.json`)
- [ ] Resolusi `DataModel` → `ScriptContext` → `RobloxGui.Modules.Locales.en-us`
- [ ] Tulis bytecode client ke ModuleScript
- [ ] Streaming output engine → console UI
- [ ] Implementasi API Lua (getgenv, hookfunction, request, file I/O)

## Jalur lama (frozen)

`injector/` dan `payload/` adalah implementasi internal (manual map + hook Luau)
dari arsitektur sebelumnya. Masih dibuild supaya referensinya tidak hilang, tapi
`exber_host.exe` sudah tidak memakainya.
