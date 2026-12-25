param([switch]$Headless, [guid]$TestRun = [guid]::Empty)
$ErrorActionPreference = 'Stop'
$vbox = Join-Path $env:ProgramFiles 'Oracle/VirtualBox/VBoxManage.exe'
if (!(Test-Path -LiteralPath $vbox)) { $vbox = (Get-Command VBoxManage.exe).Source }
$machine = 'Sever OS 0.2'
$base = Join-Path $PSScriptRoot '.vm'
if ($TestRun -ne [guid]::Empty) {
    $machine = "Sever test $TestRun"
    $base = Join-Path $PSScriptRoot ".build/check-home/$TestRun"
}
$config = Join-Path $base "$machine/$machine.vbox"
$homeDisk = Join-Path $base 'Sever-home.vdi'
function Invoke-VBox {
    & $vbox @args
    if ($LASTEXITCODE -ne 0) { throw "VirtualBox failed ($LASTEXITCODE)" }
}
$machines = Invoke-VBox list vms
if (!($machines -match ('^"' + [regex]::Escape($machine) + '"'))) {
    if (Test-Path -LiteralPath $config) { Invoke-VBox registervm $config }
    else { Invoke-VBox createvm --name $machine --ostype Linux_64 --basefolder $base --register }
}
$info = Invoke-VBox showvminfo $machine --machinereadable
$actual = ($info | Where-Object { $_ -like 'CfgFile=*' }) -replace '^CfgFile="|"$',''
if ([IO.Path]::GetFullPath($actual.Replace('\\','\')) -ne [IO.Path]::GetFullPath($config)) {
    throw 'Another VM already uses this name. Rename it before starting Sever.'
}
$frontend = if ($Headless) { 'headless' } else { 'gui' }
if ($info -match '^VMState="paused"$') { Invoke-VBox controlvm $machine resume; return }
if ($info -match '^VMState="running"$') { Write-Output "$machine is running."; return }
if ($info -match '^VMState="saved"$') { Invoke-VBox startvm $machine --type $frontend; return }
if (!($info -match '^VMState="(poweroff|aborted)"$')) { throw 'Wait until the VM has finished changing state.' }
$iso = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot 'out/Sever-0.2-x86_64.iso')).Path
$attached = $info | Where-Object { $_ -match '^"Home SATA-0-0"=' }
if ($attached -and $attached -notmatch '="none"$') {
    $path = ($attached -replace '^[^=]+="|"$','').Replace('\\','\')
    if (![IO.File]::Exists($path)) { throw "Restore the attached home disk before starting: $path" }
} else {
    if (!(Test-Path -LiteralPath $homeDisk)) {
        $seed = Join-Path $PSScriptRoot 'out/Sever-home.ext4.gz'
        $id = [guid]::NewGuid().ToString('N')
        $raw = Join-Path $base "$id.raw"
        $stage = Join-Path $base "$id.vdi"
        try {
            $inputFile = [IO.File]::OpenRead($seed)
            try {
                $reader = [IO.Compression.GZipStream]::new($inputFile, [IO.Compression.CompressionMode]::Decompress)
                try {
                    $outputFile = [IO.File]::Open($raw, [IO.FileMode]::CreateNew)
                    try { $reader.CopyTo($outputFile) } finally { $outputFile.Dispose() }
                } finally { $reader.Dispose() }
            } finally { $inputFile.Dispose() }
            if ((Get-Item -LiteralPath $raw).Length -ne 512MB) { throw 'Incomplete home disk template.' }
            Invoke-VBox convertfromraw $raw $stage --format VDI
            [IO.File]::Move($stage, $homeDisk)
        } finally {
            foreach ($file in @($raw, $stage)) {
                if ([IO.File]::Exists($file)) { [IO.File]::Delete($file) }
            }
        }
    }
    if (!($info -match '^storagecontrollername[0-9]+="Home SATA"$')) {
        Invoke-VBox storagectl $machine --name 'Home SATA' --add sata --controller IntelAhci --portcount 1
    }
    Invoke-VBox storageattach $machine --storagectl 'Home SATA' --port 0 --device 0 --type hdd --medium $homeDisk
}
$configured = Invoke-VBox getextradata $machine 'Sever/ProfileInitialized'
if ($configured -notcontains 'Value: 1') {
    # Released 0.2 machines already have this controller and may have user overrides.
    if (!($info -match '^storagecontrollername[0-9]+="Live DVD"$')) {
        Invoke-VBox modifyvm $machine --memory 256 --cpus 1 --firmware bios --boot1 dvd --boot2 none --boot3 none --boot4 none --graphicscontroller vboxvga --vram 16 --mouse ps2 --keyboard ps2 --nic1 none --audio-enabled off --uart1 0x3F8 4 --uartmode1 file (Join-Path $base 'serial-0.2.log')
    }
    Invoke-VBox setextradata $machine 'Sever/ProfileInitialized' 1
}
if (!($info -match '^storagecontrollername[0-9]+="Live DVD"$')) {
    Invoke-VBox storagectl $machine --name 'Live DVD' --add ide --controller PIIX4
}
Invoke-VBox storageattach $machine --storagectl 'Live DVD' --port 0 --device 0 --type dvddrive --medium $iso
Invoke-VBox startvm $machine --type $frontend
