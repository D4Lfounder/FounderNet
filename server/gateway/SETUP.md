# Sign-up gateway setup (media PC)

Players sign up on the GitHub Pages form (`docs/join.html`). The form sends to Tailscale Funnel at
`/signup`, which passes it to `signup-gateway.ps1` on this PC. The gateway adds the secret
key and hands it to shadNet's member API. Nothing new is opened on the router. The home IP stays hidden.

## 1. Turn on the member API in `shadnet.cfg`

Add or set these lines, then restart the FounderNet server:

```
MemberApiEnabled=true
MemberApiHost=127.0.0.1
MemberApiPort=31360
MemberApiKey=<48 random letters and digits>
RegistrationSecretKey=<an invite code you make up>
```

- `MemberApiHost=127.0.0.1` keeps the member API on this PC only. Don't port-forward 31360.
- Make up a long random `MemberApiKey` (48 letters and digits) and add it as `MemberApiKey=<key>`. The server
  only generates one itself when the member API is open to other computers, which it isn't here.
  Put the same key, alone on one line, in `C:\FounderNet\server\member_api_key.txt`. Never put it in the repo.
- `RegistrationSecretKey` makes sign-up invite-only. Give the code only to people you want on FounderNet.
  It also stops accounts being made any other way, so the website is the only door.

## 2. Run the gateway at startup

Copy `signup-gateway.ps1` to `C:\FounderNet\server\` and add a scheduled task (run as your user, "At startup"):

```
powershell -NoProfile -ExecutionPolicy Bypass -File C:\FounderNet\server\signup-gateway.ps1
```

Its log is `C:\FounderNet\server\logs\signup-gateway.log`.

## 3. Add `/signup` to Tailscale Funnel (keeps `/stats`)

```
tailscale funnel --bg --set-path /signup http://127.0.0.1:31370
tailscale funnel status
```

`status` should list both `/stats` and `/signup`.

## 4. Test

Open `https://d4lfounder.github.io/FounderNet/join.html`, make a test account with the invite code, and check the
gateway log says `sign-up ok`. Then sign in from the PS4 with that name and password in `config.ini`.
