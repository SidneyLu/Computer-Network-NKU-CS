Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @"
using System;
using System.Runtime.InteropServices;
public class WinPos {
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int X, int Y, int cx, int cy, uint uFlags);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);
  public struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
}
"@

$ErrorActionPreference = "Stop"
$root = [System.Windows.Automation.AutomationElement]::RootElement
$figure = "d:\NetWork\lab3\figure"
New-Item -ItemType Directory -Force -Path $figure | Out-Null

function Find-Window([int]$processId) {
    $deadline = (Get-Date).AddSeconds(25)
    do {
        $cond = New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ProcessIdProperty, $processId)
        $win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $cond)
        if ($win) { return $win }
        Start-Sleep -Milliseconds 300
    } while ((Get-Date) -lt $deadline)
    throw "window for pid $processId not found"
}

function Find-Id($parent, [string]$id) {
    $cond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::AutomationIdProperty, $id)
    $deadline = (Get-Date).AddSeconds(8)
    do {
        $el = $parent.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $cond)
        if ($el) { return $el }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $deadline)
    throw "missing $id"
}

function Invoke-Button($el) {
    $pattern = $el.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern)
    $pattern.Invoke()
}

function Element-Text($el) {
    $names = New-Object System.Collections.Generic.List[string]
    if ($el.Current.Name) { $names.Add($el.Current.Name) }
    $desc = $el.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
    foreach ($child in $desc) {
        $name = $child.Current.Name
        if ($name) { $names.Add($name) }
    }
    return ($names -join " | ")
}

function Save-Window($process, [string]$path) {
    $hwnd = $process.MainWindowHandle
    $rect = New-Object WinPos+RECT
    [WinPos]::GetWindowRect($hwnd, [ref]$rect) | Out-Null
    $width = [Math]::Max(1, $rect.Right - $rect.Left)
    $height = [Math]::Max(1, $rect.Bottom - $rect.Top)
    $bmp = New-Object System.Drawing.Bitmap $width, $height
    $graphics = [System.Drawing.Graphics]::FromImage($bmp)
    $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $bmp.Size)
    $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
    $graphics.Dispose()
    $bmp.Dispose()
}

$area = [System.Windows.Forms.Screen]::AllScreens | Where-Object { $_.Bounds.Width -ge 1600 } | Select-Object -First 1
if (-not $area) { $area = [System.Windows.Forms.Screen]::PrimaryScreen }
$winX = $area.WorkingArea.X + 24
$winY = $area.WorkingArea.Y + 8
$winW = [Math]::Min(1560, $area.WorkingArea.Width - 48)
$winH = $area.WorkingArea.Height - 16

function Show-Front($process) {
    [WinPos]::ShowWindow($process.MainWindowHandle, 9) | Out-Null
    [WinPos]::SetWindowPos($process.MainWindowHandle, [IntPtr](-1), $winX, $winY, $winW, $winH, 0x0040) | Out-Null
    [WinPos]::SetForegroundWindow($process.MainWindowHandle) | Out-Null
    Start-Sleep -Milliseconds 300
    [System.Windows.Forms.SendKeys]::SendWait("{ESC}")
    Start-Sleep -Milliseconds 200
}

function Wait-Text($win, [string]$id, [string]$pattern, [int]$seconds) {
    $deadline = (Get-Date).AddSeconds($seconds)
    $last = ""
    do {
        $last = Element-Text (Find-Id $win $id)
        if ($last -match $pattern) { return $last }
        Start-Sleep -Milliseconds 300
    } while ((Get-Date) -lt $deadline)
    throw "timeout waiting for $id /$pattern/ last=$last"
}

$receiver = Start-Process "d:\NetWork\lab3\bin\receiver\rdt_receiver.exe" -WorkingDirectory "d:\NetWork\lab3\bin\receiver" -PassThru
$sender = $null
try {
    $recvWin = Find-Window $receiver.Id
    Show-Front $receiver
    Invoke-Button (Find-Id $recvWin "ListenButton")
    $recvStatus = Wait-Text $recvWin "StatusText" "等待" 10
    "RECV_STATUS=$recvStatus"

    $sender = Start-Process "d:\NetWork\lab3\bin\sender\rdt_sender.exe" -WorkingDirectory "d:\NetWork\lab3\bin\sender" -PassThru
    $sendWin = Find-Window $sender.Id
    Show-Front $sender
    Invoke-Button (Find-Id $sendWin "ConnectButton")
    $deadline = (Get-Date).AddSeconds(15)
    do {
        $sendButton = Find-Id $sendWin "SendButton"
        if ($sendButton.Current.IsEnabled) { break }
        Start-Sleep -Milliseconds 200
    } while ((Get-Date) -lt $deadline)
    if (-not (Find-Id $sendWin "SendButton").Current.IsEnabled) {
        throw "connect failed: $(Element-Text (Find-Id $sendWin 'StatusText'))"
    }
    "SEND_STATUS=$(Element-Text (Find-Id $sendWin 'StatusText'))"
    Invoke-Button (Find-Id $sendWin "SendButton")
    Start-Sleep -Milliseconds 400
    Invoke-Button (Find-Id $sendWin "CloseButton")
    $sendLog = Wait-Text $sendWin "LogList" "选择重传" 30
    $sendStatus = Wait-Text $sendWin "StatusText" "关闭" 20
    $recvText = Wait-Text $recvWin "ReceivedText" "选择确认" 15
    $recvLog = Element-Text (Find-Id $recvWin "LogList")
    "SEND_STATUS_AFTER=$sendStatus"
    "RECV_TEXT=$recvText"
    "SEND_HAS_SACK=$($sendLog -match 'SACK')"
    "RECV_HAS_SACK=$($recvLog -match 'SACK')"

    [WinPos]::ShowWindow($sender.MainWindowHandle, 6) | Out-Null
    Show-Front $receiver
    Save-Window $receiver "$figure\receiver.png"
    [WinPos]::SetWindowPos($receiver.MainWindowHandle, [IntPtr](-2), $winX, $winY, $winW, $winH, 0x0040) | Out-Null
    [WinPos]::ShowWindow($receiver.MainWindowHandle, 6) | Out-Null
    Show-Front $sender
    Save-Window $sender "$figure\sender.png"
    [WinPos]::SetWindowPos($sender.MainWindowHandle, [IntPtr](-2), $winX, $winY, $winW, $winH, 0x0040) | Out-Null
    "SHOTS_OK"
}
finally {
    if ($sender -and -not $sender.HasExited) { Stop-Process -Id $sender.Id -Force -ErrorAction SilentlyContinue }
    if ($receiver -and -not $receiver.HasExited) { Stop-Process -Id $receiver.Id -Force -ErrorAction SilentlyContinue }
}
