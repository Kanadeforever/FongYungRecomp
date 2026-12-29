# SPDX-License-Identifier: GPL-3.0-only
# 仅在项目目录中部署原生 Windows 工具，不写系统 PATH 或安装注册表。
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$root = [IO.Path]::GetFullPath($env:FY_PROJECT_ROOT)
if (-not [Environment]::Is64BitProcess -or [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture -ne 'X64') {
    throw '需要 64 位 Windows x64 CMD/PowerShell。'
}
# MSYS2 不保证带空格、非 ASCII 的安装路径正常工作，尽早报告。
if ($root -match '[^\x21-\x7e]' -or $root -match '[&!%();^]') {
    throw '请将工程解压到简短的英文无空格路径，例如 D:\FongYungRecomp。'
}
$build = Join-Path $root '.build'
if ($env:FY_PLAYER_BUILD -eq '1') { $build = Join-Path $root 'work' }
$toolchain = Join-Path $build 'toolchain'
$cache = Join-Path $build 'downloads\toolchain'
$logs = Join-Path $build 'logs'
$msys = Join-Path $toolchain 'msys64'
$python = Join-Path $toolchain 'python'
$bin = Join-Path $msys 'clang64\bin'
$bash = Join-Path $msys 'usr\bin\bash.exe'
$py = Join-Path $python 'python.exe'
$ready = Join-Path $toolchain 'ready.json'
$manifestPath = Join-Path $root 'source\upstream\toolchain.json'
$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
$manifestHash = (Get-FileHash -LiteralPath $manifestPath -Algorithm SHA256).Hash
foreach ($dir in @($toolchain,$cache,$logs)) {
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
}
$log = Join-Path $logs 'toolchain-setup.log'
Start-Transcript -Path $log -Force | Out-Null
try {
    # 隔离原有 Python、编译器、CMake 与 MSYS 配置，避免混用其他 ABI。
    $env:Path = "$python;$bin;$env:SystemRoot\System32;$env:SystemRoot"
    foreach ($name in @('PYTHONHOME','PYTHONPATH','VIRTUAL_ENV','CC','CXX','CFLAGS','CXXFLAGS','LDFLAGS','CMAKE_PREFIX_PATH','MSYSTEM','MSYS2_PATH_TYPE','CHERE_INVOKING','MSYS','MSYS2_ARG_CONV_EXCL','PKG_CONFIG_PATH','PKG_CONFIG_LIBDIR','CPATH','C_INCLUDE_PATH','CPLUS_INCLUDE_PATH','LIBRARY_PATH','INCLUDE','LIB')) {
        Remove-Item "Env:$name" -ErrorAction SilentlyContinue
    }
    # 原生工具临时文件、用户级缓存均重定向至项目；仅影响此进程及其子进程。
    $env:TEMP = Join-Path $build 'tmp'
    $env:TMP = $env:TEMP
    $env:TMPDIR = $env:TEMP
    $env:HOME = Join-Path $build 'home'
    $env:USERPROFILE = $env:HOME
    $env:APPDATA = Join-Path $env:HOME 'AppData\Roaming'
    $env:LOCALAPPDATA = Join-Path $env:HOME 'AppData\Local'
    $env:XDG_CACHE_HOME = Join-Path $build 'cache'
    $env:XDG_CONFIG_HOME = Join-Path $env:HOME 'config'
    $env:XDG_DATA_HOME = Join-Path $env:HOME 'data'
    $env:PYTHONPYCACHEPREFIX = Join-Path $build 'cache\pycache'
    foreach ($dir in @($env:TEMP,$env:HOME,$env:APPDATA,$env:LOCALAPPDATA,$env:XDG_CACHE_HOME,$env:XDG_CONFIG_HOME,$env:XDG_DATA_HOME,$env:PYTHONPYCACHEPREFIX)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    $env:PYTHONUTF8 = '1'
    $env:PYTHONNOUSERSITE = '1'
    $env:MSYSTEM = 'CLANG64'
    $env:MSYS2_PATH_TYPE = 'strict'
    $env:CHERE_INVOKING = 'yes'
    # 首次 Python 尚未部署，使用 Windows 自带 curl；不加载用户 curlrc，不关闭 TLS 校验。
    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    if (-not (Test-Path -LiteralPath $curl -PathType Leaf)) { throw 'Windows 缺少系统 curl.exe（需要 Windows 10 1809+）。' }
    $curlProtocol = @('--silent','--show-error','--fail','--location','--proto','=https','--proto-redir','=https')
    $curlBase = $curlProtocol + @('--connect-timeout','10','--speed-limit','1024','--speed-time','45')
    $curlFast = $curlProtocol + @('--connect-timeout','5','--speed-limit','65536','--speed-time','12')
    function Get-PartialBytes([string[]]$parts) {
        $bytes = 0L
        foreach ($part in $parts) {
            $item = Get-Item -LiteralPath $part -ErrorAction SilentlyContinue
            if ($item) { $bytes += $item.Length }
        }
        return $bytes
    }
    function New-CurlStartInfo([string[]]$arguments) {
        $info = [Diagnostics.ProcessStartInfo]::new($curl)
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardError = $true
        $info.Arguments = ((@('-q') + $arguments | ForEach-Object {
            '"' + ($_ -replace '(\\*)"', '$1$1\"' -replace '(\\+)$', '$1$1') + '"'
        }) -join ' ')
        return $info
    }
    function Measure-ArchiveUrls([string[]]$urls, [string]$filename) {
        if ($urls.Count -le 1) {
            foreach ($url in $urls) { [pscustomobject]@{ url=$url; rate=0 } }
            return
        }
        # 并行试读实际归档，连接及采样共用五秒时限。读取到一部分的慢源仍有可比的速率。
        if ($env:FY_GUI_PROGRESS -eq '1') { [Console]::WriteLine("[download] 正在测速：$filename") }
        $probes = foreach ($url in $urls) {
            $info = New-CurlStartInfo ($curlProtocol + @('--connect-timeout','4','--max-time','5','--range','0-1048575',
                '--max-filesize','1048576','--output','NUL','--write-out','%{http_code} %{size_download} %{speed_download} %{content_type}',$url))
            $info.RedirectStandardOutput = $true
            $process = [Diagnostics.Process]::Start($info)
            [pscustomobject]@{ url=$url; process=$process; output=$process.StandardOutput.ReadToEndAsync();
                errorStream=$process.StandardError.ReadToEndAsync() }
        }
        $results = foreach ($probe in $probes) {
            try {
                $probe.process.WaitForExit()
                $sample = $probe.output.GetAwaiter().GetResult()
                $rate = if ($sample -match '^(?:200|206) ([1-9][0-9]*) ([0-9.]+) (?!text/html)') {
                    [double]::Parse($Matches[2],[Globalization.CultureInfo]::InvariantCulture)
                } else { 0 }
                [pscustomobject]@{ url=$probe.url; rate=$rate }
            } finally { $probe.process.Dispose() }
        }
        if ($env:FY_GUI_PROGRESS -eq '1') { [Console]::WriteLine('[download] ') }
        $ranked = @($results | Sort-Object @{Expression={$_.rate};Descending=$true}, @{Expression={[array]::IndexOf($urls,$_.url)}})
        $summary = ($ranked | ForEach-Object { '{0} {1:N0} KiB/s' -f ([uri]$_.url).DnsSafeHost, ($_.rate/1KB) }) -join '，'
        Write-Host "测速：$filename（$summary）"
        return $ranked
    }
    function Invoke-Curl([string[]]$arguments, [string[]]$parts, [string]$description) {
        # curl 静默传输，按实际写入的字节更新状态。错误流独立读取，避免进度进入日志。
        $info = New-CurlStartInfo $arguments
        $gui = $env:FY_GUI_PROGRESS -eq '1'
        $console = -not $gui -and -not [Console]::IsOutputRedirected
        $before = Get-PartialBytes $parts
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $lastTime = 0.0
        $width = 0
        $process = [Diagnostics.Process]::Start($info)
        try {
            $errors = $process.StandardError.ReadToEndAsync()
            while (-not $process.WaitForExit(1000)) {
                if (-not ($gui -or $console)) { continue }
                $now = $clock.Elapsed.TotalSeconds
                $bytes = Get-PartialBytes $parts
                $rate = [Math]::Max(0, ($bytes-$before)/($now-$lastTime)/1KB)
                $status = '{0}：已写入 {1:N1} MiB，当前 {2:N0} KiB/s' -f $description, ($bytes/1MB), $rate
                if ($gui) { [Console]::WriteLine("[download] $status") }
                else {
                    $width = [Math]::Max($width, $status.Length)
                    [Console]::Write("`r" + $status.PadRight($width + 8))
                }
                $before = $bytes
                $lastTime = $now
            }
            if ($gui) { [Console]::WriteLine('[download] ') }
            elseif ($width) { [Console]::Write("`r" + (' ' * ($width + 20)) + "`r") }
            $errorText = $errors.GetAwaiter().GetResult().Trim()
            if ($errorText) { Write-Host $errorText }
            $rc = $process.ExitCode
        } finally { $process.Dispose() }
        return [int]$rc
    }
    function Get-ArchivePartial([string]$file,[string]$url) {
        # 为每个下载源保留自己的残片，镜像切换时不会复用另一来源的内容。
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $id = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($url))).Replace('-','').Substring(0,16) }
        finally { $sha.Dispose() }
        return "$file.$id.part"
    }
    function Get-ArchiveUrls($entry) {
        $urls = @($entry.url) + @($entry.mirrors | Where-Object { $_ })
        if ($entry.url.StartsWith('https://github.com/')) {
            if ($env:FY_GITHUB_MIRROR) {
                $configured = foreach ($prefix in $env:FY_GITHUB_MIRROR.Split(';')) {
                    if (-not $prefix.Trim()) { continue }
                    if ($prefix.Trim() -notmatch '^https://[^/\s]+') { throw 'FY_GITHUB_MIRROR 必须使用 HTTPS 前缀。' }
                    $prefix.Trim().TrimEnd('/') + '/' + $entry.url
                }
                $urls = @($configured | Where-Object { $_ }) + $urls
            }
            # 项目官方来源和独立镜像不可用时，尝试转发同一公开归档的网关。
            foreach ($prefix in $manifest.github_proxy_fallbacks) {
                $urls += $prefix + '/' + $entry.url
            }
        }
        $urls | Select-Object -Unique
    }
    function Get-VerifiedArchive($entry, [string]$batchUrl, [object[]]$ranked) {
        $file = Join-Path $cache $entry.filename
        if (Test-Path -LiteralPath $file -PathType Leaf) {
            if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -eq $entry.sha256) { return $file }
            Move-Item -LiteralPath $file -Destination ($file+'.bad-'+[Guid]::NewGuid().ToString('N'))
        }
        if (-not $ranked) { $ranked = @(Measure-ArchiveUrls @(Get-ArchiveUrls $entry) $entry.filename) }
        # 已完成的并行下载先校验。中断的残片保留，但优先尝试排序中的其他来源。
        if ($batchUrl) {
            $part = Get-ArchivePartial $file $batchUrl
            if ((Test-Path -LiteralPath $part -PathType Leaf) -and
                (Get-FileHash -LiteralPath $part -Algorithm SHA256).Hash -eq $entry.sha256) {
                Move-Item -LiteralPath $part -Destination $file
                Write-Host "SHA-256 校验通过：$($entry.filename)（$(([uri]$batchUrl).DnsSafeHost)）"
                return $file
            }
            $ranked = @($ranked | Where-Object url -ne $batchUrl) + @($ranked | Where-Object url -eq $batchUrl)
        }
        for ($i=0; $i -lt $ranked.Count; $i++) {
            $url = $ranked[$i].url
            $hasNext = $i + 1 -lt $ranked.Count
            $hasFastNext = @($ranked | Select-Object -Skip ($i+1) | Where-Object rate -ge 128KB).Count -gt 0
            $part = Get-ArchivePartial $file $url
            $hostName = ([uri]$url).DnsSafeHost
            for ($attempt=1; $attempt -le 3; $attempt++) {
                $curlArgs = if ($hasFastNext) { $curlFast } else { $curlBase }
                $curlArgs = $curlArgs + @('--output',$part)
                if (Test-Path -LiteralPath $part -PathType Leaf) {
                    if ((Get-FileHash -LiteralPath $part -Algorithm SHA256).Hash -eq $entry.sha256) {
                        Move-Item -LiteralPath $part -Destination $file
                        Write-Host "SHA-256 校验通过：$($entry.filename)（$hostName）"
                        return $file
                    }
                    if ((Get-Item -LiteralPath $part).Length -gt 0) { $curlArgs += @('--continue-at','-') }
                }
                Write-Host "下载：$url（第 $attempt 次）"
                $rc = Invoke-Curl ($curlArgs+@($url)) @($part) "下载 $($entry.filename)"
                if (Test-Path -LiteralPath $part -PathType Leaf) {
                    if ((Get-FileHash -LiteralPath $part -Algorithm SHA256).Hash -eq $entry.sha256) {
                        Move-Item -LiteralPath $part -Destination $file
                        Write-Host "SHA-256 校验通过：$($entry.filename)（$hostName）"
                        return $file
                    }
                    # 成功但校验失败，或不支持续传/范围错误，必须从零重新获取。
                    if ($rc -in @(0,22,33,36)) { Remove-Item -LiteralPath $part -Force }
                    if ($rc -eq 0) {
                        Write-Host "SHA-256 校验失败：$($entry.filename)（$hostName）"
                        if ($hasNext) { break }
                    }
                }
                # 代理或目标域无解析结果、证书不可验证时立即切换来源。
                if ($rc -in @(5,6,60,77)) { break }
                # 连接超时或重置且没有收到文件内容时，优先换源再尝试。
                if ($hasNext -and $rc -in @(28,56)) { break }
                Start-Sleep -Seconds $attempt
            }
        }
        throw "全部下载源失败或 SHA-256 不匹配：$($entry.filename)"
    }
    # 运行原生工具时保存真实退出码；PowerShell 5.1 不将普通 stderr 当作致命异常。
    function Invoke-Tool([string]$exe,[string[]]$arguments) {
        Write-Host "执行：$exe $($arguments -join ' ')"
        $old = $ErrorActionPreference
        try {
            $ErrorActionPreference = 'Continue'
            & $exe @arguments 2>&1 | ForEach-Object { Write-Host $_ }
            $rc = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $old
        }
        return [int]$rc
    }
    function Require-Tool([string]$exe,[string[]]$arguments) {
        if ((Invoke-Tool $exe $arguments) -ne 0) { throw "工具执行失败：$exe" }
    }
    function Import-VerifiedToolchainArchive($entry, [string]$local, [string]$file) {
        # 完整复制并验证哈希后才替换下载缓存，失败不会留下半个归档。
        $staged = "$file.local-$([Guid]::NewGuid().ToString('N')).part"
        try {
            [IO.File]::Copy($local, $staged)
            if ((Get-FileHash -LiteralPath $staged -Algorithm SHA256).Hash -ne $entry.sha256) {
                throw "SHA-256 校验失败：$($entry.filename)"
            }
            if ([IO.File]::Exists($file)) { [IO.File]::Replace($staged, $file, [NullString]::Value) }
            else { [IO.File]::Move($staged, $file) }
        } finally { [IO.File]::Delete($staged) }
    }
    if ($env:FY_PLAYER_BUILD -eq '1') {
        $target = Join-Path $toolchain 'prebuilt'
        $marker = Join-Path $target 'ready.txt'
        $entries = @($manifest.prebuilt_windows) + @($manifest.python)
        $names = @($manifest.prebuilt_windows | ForEach-Object { $_.name }) + @('python')
        $required = @($manifest.prebuilt_windows | ForEach-Object { $_.required }) + @('python.exe')
        $folders = @($manifest.prebuilt_windows | ForEach-Object { [string]$_.folder }) + @('python')
        $reuse = (Test-Path -LiteralPath $marker -PathType Leaf) -and ([IO.File]::ReadAllText($marker) -eq $manifestHash)
        for ($i=0; $i -lt $names.Count; $i++) {
            if (-not (Test-Path -LiteralPath (Join-Path (Join-Path $target $names[$i]) $required[$i]) -PathType Leaf)) {
                $reuse = $false
            }
        }
        if ($reuse) {
            Write-Host '复用已验证的便携工具链。'
            Write-Host '[progress] 30'
            return
        }

        # 已验证的缓存优先复用，其次校验随包归档，最后处理手动路径或网络下载。
        $settings = Join-Path $build 'dependency-paths.json'
        $selected = $null
        if (Test-Path -LiteralPath $settings -PathType Leaf) {
            $selected = Get-Content -LiteralPath $settings -Raw -Encoding UTF8 | ConvertFrom-Json
        }
        foreach ($entry in $entries) {
            $name = $entry.filename
            $file = Join-Path $cache $name
            $local = $selected.$name
            if (-not ($entry.bundled -or $local)) { continue }
            if ((Test-Path -LiteralPath $file -PathType Leaf) -and
                (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -eq $entry.sha256) { continue }
            if ($entry.bundled) {
                $bundled = Join-Path (Join-Path (Split-Path $manifestPath -Parent) 'bundled') $name
                try {
                    Import-VerifiedToolchainArchive $entry $bundled $file
                    Write-Host "已导入随包依赖：$name"
                    continue
                } catch { Write-Host "随包依赖不可用，尝试备用来源：$name（$($_.Exception.Message)）" }
            }
            if ($local) {
                try {
                    Import-VerifiedToolchainArchive $entry $local $file
                    Write-Host "导入本地依赖：$name"
                } catch { throw "本地依赖导入失败：$name。请核对文件，或清空此项以自动下载。$($_.Exception.Message)" }
            }
        }

        # 先下载并验证完整归档，再在独立目录解压。玩家模式没有包管理器升级阶段。
        # 独立归档同时下载。失败的文件继续走下面的逐文件校验、续传和镜像回退。
        $transfers = @()
        $parts = @()
        $batchUrls = @{}
        $rankings = @{}
        foreach ($entry in $entries) {
            $file = Join-Path $cache $entry.filename
            if ((Test-Path -LiteralPath $file -PathType Leaf) -and
                (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -eq $entry.sha256) { continue }
            $ranked = @(Measure-ArchiveUrls @(Get-ArchiveUrls $entry) $entry.filename)
            $rankings[$entry.filename] = $ranked
            $url = $ranked[0].url
            $part = Get-ArchivePartial $file $url
            if (Test-Path -LiteralPath $part -PathType Leaf) { continue } # 已有残片交给逐文件续传。
            if ($transfers.Count) { $transfers += '--next' }
            $options = if (@($ranked | Select-Object -Skip 1 | Where-Object rate -ge 128KB).Count) { $curlFast } else { $curlBase }
            $transfers += $options + @('--output',$part,$url)
            $parts += $part
            $batchUrls[$entry.filename] = $url
            Write-Host "下载队列：$($entry.filename)（$(([uri]$url).DnsSafeHost)）"
        }
        if ($transfers.Count) {
            [void](Invoke-Curl (@('--parallel','--parallel-max','4')+$transfers) $parts "并行下载 $($parts.Count) 项工具链依赖")
        }
        $archives = @()
        for ($i=0; $i -lt $entries.Count; $i++) {
            Write-Host ("正在准备 {0}（{1}/{2}）" -f $names[$i], ($i+1), $entries.Count)
            $name = $entries[$i].filename
            $archives += Get-VerifiedArchive $entries[$i] $batchUrls[$name] $rankings[$name]
            Write-Host ("[progress] {0}" -f (5+4*($i+1)))
        }
        $readyHome = Join-Path $toolchain ('prebuilt-stage-' + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $readyHome | Out-Null
        for ($i=0; $i -lt $names.Count; $i++) {
            $expanded = Join-Path $readyHome ('extract-' + $names[$i])
            New-Item -ItemType Directory -Path $expanded | Out-Null
            Write-Host ("本地解压：{0}" -f $entries[$i].filename)
            Require-Tool (Join-Path $env:SystemRoot 'System32\tar.exe') @('-xf',$archives[$i],'-C',$expanded)
            $content = $expanded
            if ($folders[$i]) { $content = Join-Path $expanded $folders[$i] }
            if (-not (Test-Path -LiteralPath (Join-Path $content $required[$i]) -PathType Leaf)) {
                throw ("便携归档中缺少 {0}" -f $required[$i])
            }
            Move-Item -LiteralPath $content -Destination (Join-Path $readyHome $names[$i])
            # 带根目录的归档移动后只剩空壳，按普通目录清理。
            if ($folders[$i]) { [IO.Directory]::Delete($expanded) }
        }
        $env:Path = "$readyHome\python;$readyHome\llvm\bin;$readyHome\cmake\bin;$readyHome\ninja;$env:SystemRoot\System32"
        Require-Tool (Join-Path $readyHome 'python\python.exe') @('-c','import ensurepip,ssl,venv; import sys; assert sys.maxsize>2**32')
        Require-Tool (Join-Path $readyHome 'llvm\bin\clang.exe') @('--version')
        Require-Tool (Join-Path $readyHome 'cmake\bin\cmake.exe') @('--version')
        Require-Tool (Join-Path $readyHome 'ninja\ninja.exe') @('--version')
        [IO.File]::WriteAllText((Join-Path $readyHome 'ready.txt'),$manifestHash)
        if (Test-Path -LiteralPath $target) {
            Move-Item -LiteralPath $target -Destination ($target+'.previous-'+[Guid]::NewGuid().ToString('N'))
        }
        Move-Item -LiteralPath $readyHome -Destination $target
        Write-Host '[progress] 30'
        return
    }
    # 已通过自检的环境无需每次联网更新。若环境移动，重新执行自检。
    $reuse = $false
    if (Test-Path -LiteralPath $ready) {
        try {
            $previous = Get-Content -LiteralPath $ready -Raw -Encoding UTF8 | ConvertFrom-Json
            $reuse = ($previous.manifest_sha256 -eq $manifestHash)
            foreach ($file in @($bash,$py,(Join-Path $bin 'clang.exe'),(Join-Path $bin 'clang++.exe'),(Join-Path $bin 'cmake.exe'),(Join-Path $bin 'ninja.exe'),(Join-Path $bin 'objdump.exe'))) {
                if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { $reuse = $false }
            }
        } catch { $reuse = $false }
    }
    # 每次部署失败都不得留下旧的成功标志。
    if (Test-Path -LiteralPath $ready) { Remove-Item -LiteralPath $ready -Force }
    if (-not (Test-Path -LiteralPath $bash -PathType Leaf)) {
        if (Test-Path -LiteralPath $msys) { throw "MSYS2 目录不完整，请移走 $msys 后重试。" }
        $archive = Get-VerifiedArchive $manifest.msys2
        # 使用 MSYS2 官方自解压包，在独立临时目录解压，完成后移至正式目录。
        $stage = Join-Path $toolchain ('msys-stage-' + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $stage | Out-Null
        $p = Start-Process -FilePath $archive -ArgumentList @('-y',"-o$stage") -Wait -PassThru
        if ($p.ExitCode -ne 0 -or -not (Test-Path -LiteralPath (Join-Path $stage 'msys64\usr\bin\bash.exe'))) {
            throw "MSYS2 自解压失败：$stage"
        }
        Move-Item -LiteralPath (Join-Path $stage 'msys64') -Destination $msys
        Remove-Item -LiteralPath $stage -Recurse -Force
        $reuse = $false
    }
    if (-not (Test-Path -LiteralPath $py -PathType Leaf)) {
        if (Test-Path -LiteralPath $python) { throw "Python 目录不完整，请移走 $python 后重试。" }
        $archive = Get-VerifiedArchive $manifest.python
        # Windows 10 自带 tar；完整 Python 分发包含 venv/ensurepip，不是嵌入式精简包。
        $stage = Join-Path $toolchain ('python-stage-' + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $stage | Out-Null
        Require-Tool (Join-Path $env:SystemRoot 'System32\tar.exe') @('-xf',$archive,'-C',$stage)
        if (-not (Test-Path -LiteralPath (Join-Path $stage 'python\python.exe'))) {
            throw "Python 归档布局不符：$stage"
        }
        Move-Item -LiteralPath (Join-Path $stage 'python') -Destination $python
        Remove-Item -LiteralPath $stage -Recurse -Force
        $reuse = $false
    }
    if (-not $reuse) {
        # 首次启动登录 shell 初始化 MSYS2。核心更新可能结束 shell，必须重新启动。
        Require-Tool $bash @('-lc',':')
        # 使用已验证的原生 Python 测速本地镜像配置，不改变包签名策略。
        $mirrorTool = Join-Path $root 'source\tools\msys_mirrors.py'
        Require-Tool $py @($mirrorTool,$msys,$manifestPath)
        $first = Invoke-Tool $bash @('-lc','pacman --noconfirm -Syuu')
        if ($first -ne 0) { Write-Host "首次更新退出码：$first；重新启动 shell 完成更新。" }
        # 更新可能因镜像同步延迟中断；pacman 自身会回退镜像，额外重试两次。
        function Require-Pacman([string]$command) {
            for ($attempt=1; $attempt -le 3; $attempt++) {
                if ((Invoke-Tool $bash @('-lc',$command)) -eq 0) { return }
                Start-Sleep -Seconds ($attempt*2)
            }
            throw "pacman 连续失败：$command"
        }
        Require-Pacman 'pacman --noconfirm -Syuu'
        # pacman 保留默认签名验证，自动解析 CLANG64 的同仓库运行库依赖。
        $install = 'pacman --noconfirm -Syu --needed ' + ($manifest.packages -join ' ')
        Require-Pacman $install
    }
    # 先确认 Python 架构与模块完整，再使用同一 Python 实际创建带 pip 的虚拟环境。
    Require-Tool $py @('-c','import sys,platform,venv,ensurepip,ssl; assert sys.platform==''win32'' and sys.maxsize>2**32 and platform.machine().lower()==''amd64'' and sys.version_info[:3]==(3,12,16); print(sys.version)')
    Require-Tool (Join-Path $bin 'clang.exe') @('--version')
    Require-Tool (Join-Path $bin 'cmake.exe') @('--version')
    Require-Tool (Join-Path $bin 'ninja.exe') @('--version')
    Require-Tool (Join-Path $bin 'objdump.exe') @('--version')
    # 使用与游戏构建相同的 CMake/Ninja/Clang 和静态 winpthread 做本地编译、链接、执行。
    $smoke = Join-Path $toolchain ('smoke-' + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $smoke | Out-Null
    $probe = Join-Path $smoke 'venv'
    Require-Tool $py @('-m','venv',$probe)
    Require-Tool (Join-Path $probe 'Scripts\python.exe') @('-m','pip','--version')
    $src = Join-Path $root 'source\tools\toolchain_probe'
    Require-Tool (Join-Path $bin 'cmake.exe') @('-S',$src,'-B',(Join-Path $smoke 'build'),'-G','Ninja',"-DCMAKE_C_COMPILER=$bin\clang.exe","-DCMAKE_CXX_COMPILER=$bin\clang++.exe",'-DCMAKE_BUILD_TYPE=Release','-DCMAKE_FIND_USE_PACKAGE_REGISTRY=FALSE','-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=FALSE','-DCMAKE_EXPORT_NO_PACKAGE_REGISTRY=TRUE')
    Require-Tool (Join-Path $bin 'cmake.exe') @('--build',(Join-Path $smoke 'build'),'--parallel','2')
    Require-Tool (Join-Path $smoke 'build\toolchain_probe.exe') @()
    # 记录滚动仓库本次实际安装的精确版本；它不是完全锁定的仓库快照。
    $packages = & $bash -lc 'pacman -Q'
    if ($LASTEXITCODE -ne 0) { throw '无法读取实际包版本。' }
    $packages | Set-Content -LiteralPath (Join-Path $toolchain 'packages.txt') -Encoding ASCII
    $record = [ordered]@{manifest_sha256=$manifestHash; root=$root; python='3.12.16'; compiler='CLANG64'; checked_at=(Get-Date).ToString('o')}
    Remove-Item -LiteralPath $smoke -Recurse -Force
    [IO.File]::WriteAllText($ready,($record | ConvertTo-Json),[Text.UTF8Encoding]::new($false))
    Write-Host "便携工具链自检通过：$toolchain"
} catch {
    Write-Host ("工具链准备失败：" + $_.Exception.Message)
    throw
} finally {
    Stop-Transcript | Out-Null
}
