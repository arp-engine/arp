param([int]$Port = 18098, [switch]$NoBrowser, [ValidateSet('high','medium','low')][string]$Quality = 'high')
$ErrorActionPreference = 'Stop'
$packageRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'web'))
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, $Port)
$listener.Start()
$url = "http://127.0.0.1:$Port/arp_jimao_source.html?q=$Quality"
Write-Host "Jimao / ARP WebGPU"
Write-Host $url
Write-Host 'Keep this window open while playing. Ctrl+C stops the local server.'
if (-not $NoBrowser) {
    $candidates = @(
        (Join-Path $env:ProgramFiles 'Google/Chrome/Application/chrome.exe'),
        (Join-Path ${env:ProgramFiles(x86)} 'Microsoft/Edge/Application/msedge.exe'),
        (Join-Path $env:LOCALAPPDATA 'Google/Chrome/Application/chrome.exe')
    )
    $browserPath = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($browserPath) { Start-Process -FilePath $browserPath -ArgumentList $url }
    else { Start-Process $url }
}
$mime = @{ '.html'='text/html; charset=utf-8'; '.js'='text/javascript; charset=utf-8'; '.wasm'='application/wasm'; '.data'='application/octet-stream'; '.yaml'='text/yaml; charset=utf-8' }
try {
    while ($true) {
        $client = $listener.AcceptTcpClient()
        $stream = $reader = $file = $null
        try {
            $client.ReceiveTimeout = 5000
            $stream = $client.GetStream()
            $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::ASCII, $false, 4096, $true)
            $request = $reader.ReadLine()
            if (-not $request) { continue }
            do { $line = $reader.ReadLine() } while ($line)
            $parts = $request.Split(' ')
            if ($parts.Count -ne 3 -or $parts[0] -notin @('GET','HEAD')) { throw 'Unsupported request' }
            $uri = [Uri]::new("http://localhost" + $parts[1])
            $relative = [Uri]::UnescapeDataString($uri.AbsolutePath).TrimStart('/')
            if (-not $relative) { $relative = 'arp_jimao_source.html' }
            $path = [IO.Path]::GetFullPath((Join-Path $packageRoot $relative))
            $inside = $path.StartsWith($packageRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
            $found = $inside -and [IO.File]::Exists($path)
            if ($found) {
                $file = [IO.File]::OpenRead($path)
                $length = $file.Length
                $status = '200 OK'
                $type = $mime[[IO.Path]::GetExtension($path)]
                if (-not $type) { $type = 'application/octet-stream' }
            } else {
                $length = 0
                $status = '404 Not Found'
                $type = 'text/plain'
            }
            $headers = "HTTP/1.1 $status`r`nContent-Length: $length`r`nContent-Type: $type`r`nConnection: close`r`nCross-Origin-Opener-Policy: same-origin`r`nCross-Origin-Embedder-Policy: require-corp`r`nCache-Control: no-store`r`n`r`n"
            $bytes = [Text.Encoding]::ASCII.GetBytes($headers)
            $stream.Write($bytes, 0, $bytes.Length)
            if ($found -and $parts[0] -eq 'GET') { $file.CopyTo($stream) }
        } catch {
            Write-Host ("Request: " + $_.Exception.Message)
        } finally {
            if ($file) { $file.Dispose() }
            if ($reader) { $reader.Dispose() }
            if ($stream) { $stream.Dispose() }
            $client.Dispose()
        }
    }
} finally { $listener.Stop() }
