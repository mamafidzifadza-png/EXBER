param(
    [int]$Vk = 0x09,
    [int]$Scan = 0x0F,
    [int]$Repeat = 60,
    [string]$Process = "RobloxPlayerBeta"
)

Add-Type -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
[DllImport("user32.dll")] public static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, System.UIntPtr dwExtraInfo);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
'@ -Name Native -Namespace Exber

$target = Get-Process $Process -ErrorAction SilentlyContinue |
    Where-Object { $_.MainWindowHandle -ne 0 } |
    Select-Object -First 1

if (-not $target) {
    Write-Output "NO_WINDOW"
    exit 1
}

Write-Output ("window 0x{0:X}" -f $target.MainWindowHandle.ToInt64())

for ($i = 0; $i -lt $Repeat; $i++) {
    [Exber.Native]::SetForegroundWindow($target.MainWindowHandle) | Out-Null
    Start-Sleep -Milliseconds 60
    [Exber.Native]::keybd_event([byte]$Vk, [byte]$Scan, 0, [UIntPtr]::Zero)
    [Exber.Native]::keybd_event([byte]$Vk, [byte]$Scan, 2, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 150
}

Write-Output "sent $Repeat"