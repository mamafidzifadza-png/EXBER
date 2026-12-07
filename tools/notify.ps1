param(
    [string]$Title = "EXBER",
    [string]$Message = "Ready",
    [int]$Seconds = 12
)

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class ExberNotifyNative {
    [DllImport("user32.dll")]
    public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
}
"@

$work = [System.Windows.Forms.Screen]::PrimaryScreen.WorkingArea
$width = 380
$height = 96
$margin = 18

$form = New-Object System.Windows.Forms.Form
$form.FormBorderStyle = [System.Windows.Forms.FormBorderStyle]::None
$form.StartPosition = [System.Windows.Forms.FormStartPosition]::Manual
$form.ShowInTaskbar = $false
$form.TopMost = $true
$form.BackColor = [System.Drawing.Color]::FromArgb(16, 16, 20)
$form.Width = $width
$form.Height = $height
$form.Location = New-Object System.Drawing.Point(($work.Left + $margin), ($work.Bottom - $height - $margin))

$accent = New-Object System.Windows.Forms.Panel
$accent.BackColor = [System.Drawing.Color]::FromArgb(126, 92, 255)
$accent.Dock = [System.Windows.Forms.DockStyle]::Left
$accent.Width = 4
$form.Controls.Add($accent)

$titleLabel = New-Object System.Windows.Forms.Label
$titleLabel.Text = $Title
$titleLabel.Font = New-Object System.Drawing.Font("Segoe UI Semibold", 10)
$titleLabel.ForeColor = [System.Drawing.Color]::FromArgb(126, 92, 255)
$titleLabel.AutoSize = $false
$titleLabel.Left = 18
$titleLabel.Top = 14
$titleLabel.Width = $width - 34
$titleLabel.Height = 22
$form.Controls.Add($titleLabel)

$bodyLabel = New-Object System.Windows.Forms.Label
$bodyLabel.Text = $Message
$bodyLabel.Font = New-Object System.Drawing.Font("Segoe UI", 9)
$bodyLabel.ForeColor = [System.Drawing.Color]::FromArgb(228, 228, 236)
$bodyLabel.AutoSize = $false
$bodyLabel.Left = 18
$bodyLabel.Top = 40
$bodyLabel.Width = $width - 34
$bodyLabel.Height = 44
$form.Controls.Add($bodyLabel)

$close = {
    $form.Close()
}
$form.Add_Click($close)
$titleLabel.Add_Click($close)
$bodyLabel.Add_Click($close)

$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = [Math]::Max(1000, $Seconds * 1000)
$timer.Add_Tick({
    $timer.Stop()
    $form.Close()
})
$timer.Start()

$form.Show()
[void][ExberNotifyNative]::ShowWindow($form.Handle, 4)
[System.Windows.Forms.Application]::Run($form)
