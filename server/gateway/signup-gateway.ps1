# FounderNet sign-up gateway (runs on the media PC).
# Takes sign-ups from the GitHub Pages form (through Tailscale Funnel) and passes them
# to shadNet's member API, adding the secret API key. Listens on this PC only.
#
#   Funnel  https://<machine>.ts.net/signup  ->  http://127.0.0.1:31370/
#   Gateway                                  ->  http://127.0.0.1:31360/member/v1/register
#
# The API key is read from C:\FounderNet\server\member_api_key.txt (never put it in the repo).
# SPDX-License-Identifier: GPL-2.0-or-later

$ListenPrefix  = "http://127.0.0.1:31370/"
$MemberApi     = "http://127.0.0.1:31360/member/v1/register"
$KeyFile       = "C:\FounderNet\server\member_api_key.txt"
$AllowedOrigin = "https://d4lfounder.github.io"
$MaxPerHour    = 5        # sign-up attempts per player IP per hour
$LogFile       = "C:\FounderNet\server\logs\signup-gateway.log"

function Log($text) {
    $line = "{0:yyyy-MM-dd HH:mm:ss} {1}" -f (Get-Date), $text
    Add-Content -Path $LogFile -Value $line
}

New-Item -ItemType Directory -Force -Path (Split-Path $LogFile) | Out-Null
if (-not (Test-Path $KeyFile)) { Log "missing $KeyFile - stopping"; exit 1 }
$ApiKey = (Get-Content $KeyFile -Raw).Trim()

$attempts = @{}   # ip -> list of times
$listener = New-Object System.Net.HttpListener
$listener.Prefixes.Add($ListenPrefix)
$listener.Start()
Log "gateway listening on $ListenPrefix"

function Reply($ctx, [int]$status, [string]$json) {
    $res = $ctx.Response
    $res.StatusCode = $status
    $res.Headers["Access-Control-Allow-Origin"]  = $AllowedOrigin
    $res.Headers["Access-Control-Allow-Methods"] = "POST, OPTIONS"
    $res.Headers["Access-Control-Allow-Headers"] = "Content-Type"
    $res.ContentType = "application/json"
    $bytes = [Text.Encoding]::UTF8.GetBytes($json)
    $res.OutputStream.Write($bytes, 0, $bytes.Length)
    $res.Close()
}

while ($listener.IsListening) {
    $ctx = $listener.GetContext()
    try {
        $req = $ctx.Request
        if ($req.HttpMethod -eq "OPTIONS") { Reply $ctx 204 ""; continue }
        if ($req.HttpMethod -ne "POST")    { Reply $ctx 405 '{"message":"Use the sign-up form."}'; continue }

        # Player's real IP: the LAST X-Forwarded-For entry is the one Tailscale Funnel added
        # (earlier entries come from the client and can be faked). Used for limits only.
        $ip = (($req.Headers["X-Forwarded-For"] -split ",") | Select-Object -Last 1).Trim()
        if (-not $ip) { $ip = $req.RemoteEndPoint.Address.ToString() }

        $now = Get-Date
        $list = @($attempts[$ip] | Where-Object { $_ -gt $now.AddHours(-1) })
        if ($list.Count -ge $MaxPerHour) { Reply $ctx 429 '{"message":"Too many sign-ups from here. Try again later."}'; continue }
        $attempts[$ip] = $list + $now

        $reader = New-Object IO.StreamReader($req.InputStream, [Text.Encoding]::UTF8)
        $body = $reader.ReadToEnd()
        if ($body.Length -gt 2000) { Reply $ctx 413 '{"message":"Too much data."}'; continue }
        $in = $body | ConvertFrom-Json
        # Pass on only the four fields the server expects.
        $out = @{ npid = "$($in.npid)"; email = "$($in.email)"; password = "$($in.password)"; key = "$($in.key)" } | ConvertTo-Json -Compress

        try {
            $r = Invoke-WebRequest -Uri $MemberApi -Method Post -Body $out -ContentType "application/json" `
                 -Headers @{ "X-Member-Api-Key" = $ApiKey; "X-Client-IP" = $ip } -UseBasicParsing
            Log "sign-up ok: $($in.npid)"
            Reply $ctx $r.StatusCode $r.Content
        } catch {
            $resp = $_.Exception.Response
            if ($resp) {
                # Windows PowerShell 5.1 already read the error body into ErrorDetails.
                $text = "$($_.ErrorDetails.Message)"
                if (-not $text) { try { $text = (New-Object IO.StreamReader($resp.GetResponseStream())).ReadToEnd() } catch {} }
                if (-not $text) { $text = '{"message":"Sign-up was refused."}' }
                Log "sign-up refused: $($in.npid) ($([int]$resp.StatusCode))"
                Reply $ctx ([int]$resp.StatusCode) $text
            } else {
                Log "server not reachable"
                Reply $ctx 503 '{"message":"FounderNet server is offline. Try again later."}'
            }
        }
    } catch {
        Log "error: $_"
        try { Reply $ctx 400 '{"message":"Bad request."}' } catch {}
    }
}
