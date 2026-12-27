<p align="center">
  <img src="images/Banner.png" width="480" alt="Plan Usage">
</p>

# Plan Usage

English | [正體中文](README.zh-TW.md)

A LilyGo T-Display S3 that shows how much of your AI subscriptions you have
burned through, for as many accounts as you own, and fetches everything
itself over WiFi. No companion app, no bridge, no CLI running somewhere.

One button walks the accounts; whichever one is on screen is the only one
that ever touches the network.

Already running [TURMO Token Screen](https://github.com/AdaHsu/turmo-token-screen)?
Its collector can be [used as a source too](#turmo-collector-optional).

<table>
<tr>
<td><img src="images/3388.jpg" width="280" alt="Claude personal Pro plan on the device"></td>
<td><img src="images/3389.jpg" width="280" alt="Claude Teams organization on the device"></td>
<td><img src="images/3387.jpg" width="280" alt="Codex Plus plan on the device"></td>
</tr>
<tr>
<td align="center">Claude · personal (Pro)</td>
<td align="center">Claude · Teams</td>
<td align="center">Codex · Plus</td>
</tr>
</table>

## What it does

- **Connects itself.** Up to 8 WiFi networks, tried in list order (priority,
  not signal strength). Loses the link, reconnects in the background instead
  of rebooting.
- **Any mix of accounts.** Two personal Claude logins, a Claude
  enterprise org and three Codex accounts is a perfectly ordinary list.
  Nothing pairs vendors up or assumes how many of each you have.
- **Only the visible account fetches.** Accounts you are not looking at run
  no timers and send no requests.
- **Each vendor draws its own screen.** A provider module owns its fetch, its
  layout and its settings form; the shell only supplies the header and a
  rectangle.

## Buttons

| Press | Action |
|---|---|
| KEY once | Next account |
| KEY twice | Stats / Info |
| KEY three or more times | Skip that many accounts |
| KEY hold 10 s | Reboot countdown (hold BOOT 2 s during it to factory reset) |
| BOOT once | Rotate 90 degrees |
| BOOT hold 2 s | Screen off |
| BOOT + KEY 5 s | Deep sleep |
| Any button while asleep | Wake, and that press does nothing else |

A KEY press is held for 280 ms to see whether more are coming, which is what
lets one button carry both actions.

## When it fetches

Two gates stand between a button press and a request:

1. **Stay put for 5 seconds.** Every switch restarts the timer, so pressing
   through half the list costs nothing at all.
2. **Only if the cache is over 3 minutes old.** Flipping back to an account
   you just looked at reuses what is already there.

Outside a switch, the account on screen refreshes every 5 minutes (settable
from 1 to 60 in the admin page).

## Setup

1. First boot opens an open access point called `Plan Usage`. Join it from a
   phone; the captive portal scans and offers nearby networks to pick from
   (still lets you type a hidden one by hand) and asks for **WiFi only** -
   nothing else, because the credentials that come later are
   thousand-character strings.
2. Once online the screen shows `http://planusage.local`. Open that from a
   computer (default login `admin` / `admin`, change it under Settings).
3. Add accounts. Paste a credential **once per login**, then press Discover to
   list every organization or workspace it can reach and tick the ones you
   want: each becomes its own row sharing that credential.

Stored credentials are shown masked (`sk-ant-...a3f9`) and never rendered in
full. Leaving a credential field blank keeps the stored one.

### Claude

Copy the `sessionKey` cookie from claude.ai in your browser dev tools. A row
is one `(sessionKey, orgId)` pair, so a personal plan and a Teams plan under
one login are two rows sharing one key, while a second login is simply its
own key.

### Claude Credits

Same `sessionKey` cookie as above, added as its own row. Shows the "Extra
usage" prepaid balance from `Settings → Usage` on claude.ai (works for
individual Pro/Max plans too, not just Team/Enterprise) - current balance,
currency, and the date of the last top-up, turning red under $5 USD. Not
tied to the Claude usage row: re-pasting a rotated sessionKey updates only
whichever row you paste it into. Has its own optional refresh interval,
since the balance can drain within minutes once Extra usage draw-down
starts - leave it blank to follow the device-wide setting.

### Codex / ChatGPT

Copy `tokens.access_token` from `~/.codex/auth.json`. The account id and the
expiry come out of the token itself. That token lasts about 10 days and the
screen warns you when it is nearly out.

Automatic renewal exists but is **off by default**: refresh tokens rotate, so
a device that renews one can sign the Codex CLI on your computer out of that
account.

### TURMO Collector (optional)

Reads accounts from the collector of
[TURMO Token Screen](https://github.com/AdaHsu/turmo-token-screen) instead of
from the vendors: Claude, Codex, and Antigravity, which has no direct module
here. Set the collector up first by following that repo's quick start, and use
v0.7.48 or newer: older ones can forget their accounts when they restart.
**These rows are not standalone.** They only update while the machine running
the collector is on. The direct rows keep working without it, and both
kinds can sit in the same list.

1. Enter the collector URL: `http://<host>:8765` on the LAN, or
   `https://<tunnel-host>/agents` through a Cloudflare Tunnel.
2. Enter the relay token, the one the collector's setup saved in
   `~/.turmo-token`. Behind Cloudflare Access, add the service token's
   client id and secret as well.
3. Press Discover and tick the accounts you want. Each becomes its own row.

For these rows the device stores the relay token (and the Access pair, if you
use one) but no AI account credentials. Over plain `http://` the token crosses
your network unencrypted.

Percentages here are what is **left**, with the 5-hour and weekly windows
always shown separately (`--` when one is missing), while the direct Claude
and Codex screens show what is **used**. Antigravity accounts list every
model pool, taking turns when they do not fit on one screen.

When the collector cannot be reached or has nothing newer, the last numbers
stay on screen in grey with their age and the reason, and the device retries
after 1, 2, 5, then every 10 minutes. The last numbers survive a restart.

`Account not found` means the collector answered but no longer knows that
account. Check that the machine signed in to it is still reporting, then press
Discover again. Claude Credits is not available through the collector; use the
direct row above for that.

The screen can only draw ASCII. Discover copies the collector's account name,
so rename a row in English if its name comes out blank on the device.

## Build

```bash
pio run                  # compile
pio run -t upload        # flash
pio device monitor -b 115200
```

## Layout

```
src/
  core/      provider contract, account storage, the carousel and its gates
  providers/ one directory per vendor: fetch + layout + settings form
  ui/        panel, sprite, widgets, and the screens the shell owns
  net/       WiFi list, HTTPS, NTP
  web/       captive portal and admin page
  hal/       board pins and battery
```

Adding a vendor means a new directory under `src/providers` and one line in
`src/core/registry.cpp`. No core file changes.

## Notes

- A factory reset clears WiFi, settings and the admin login, but **not the
  accounts or their credentials**. Delete the accounts in the admin page
  before giving the device away.
- The vendor usage endpoints are private APIs. They can change without warning, so
  every field is read defensively: a missing one degrades the screen instead
  of breaking the fetch.
- TLS certificates are not validated (`setInsecure()`), the same trade-off the
  upstream project made. The credentials on the device are the real secret,
  and the device should be treated as physically trusted.

## Credit

Structure, board handling and the pace thresholds follow
[ClaudeStatsPortable](https://github.com/alberthorta/ClaudeStatsPortable) by
Albert Horta (MIT). This project is a ground-up rewrite around a pluggable
provider layer and multi-account switching.
