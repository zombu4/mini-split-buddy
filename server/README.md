# Mini Split Buddy cloud gateway: running your own server

The gateway lets a person see and control a unit from anywhere: the dongle makes one outbound TLS connection to the
server, and the person uses the server's website. It is made of nginx, mosquitto, MariaDB and a web app, installed as
system packages and services. Dongle owners who use a server somebody else runs need only the
[cloud link section of the main README](../README.md#cloud-link).

> **Unconfirmed:** none of this has been built, installed or run, neither on a server nor against a dongle. The text
> below says what the code is written to do. No server release has been published.

**License.** The server is part of this project and under the same [LICENSE](../LICENSE): source-available, not open
source; personal, non-commercial use by an individual only; no use by companies or other organizations; no
redistribution.

## What you need

- A **fresh Ubuntu 26.04 server or virtual machine** that does nothing else, on bare metal or a VM of its own. The
  installer adds no containers and uses no pip; packages come only from the apt sources the machine already has.
- `sudo`. The released form of the installer also needs `curl`.
- A domain name, with these records pointing at the machine before you start:

| Name | What it is for | Behind Cloudflare | Without a proxy |
|---|---|---|---|
| web name (at most 100 characters) | the website people type into a browser | proxied | A / AAAA to the machine |
| dongle name (at most 64 characters) | the two dongle ports | **not** proxied, and a different name from the web name | the same addresses as the web name (it may be the same name, and is the default) |

  IP addresses are not accepted as names: the server chooses what to answer by the name the client sends. Every address
  of the dongle name has to be on one of the machine's interfaces or be the address the machine is seen from outside.
  Behind a translated address your provider has to pass the dongle ports, 443 and, for Let's Encrypt, 80 to it.
- Cloudflare is the one proxy the installer knows. Without it the web name points straight at the machine.

## Cloudflare settings

For a proxied web name:

- SSL/TLS mode **Full** or **Full (strict)**; strict also checks the server's certificate, and Flexible does not
  work. The installer cannot read it.
- Switch off, for the web name, anything that caches replies or changes pages.
- A bot check can answer a program that is not a browser with a challenge page instead of the API. The website's pages
  reload themselves when a call is answered that way. An app using the API is not able to pass such a check by itself.
- The server's front door chooses by the web name sent as SNI. Cloudflare sends it: the website answers through
  Cloudflare this way.

## Install

### Released form

```sh
curl -fsSL https://raw.githubusercontent.com/zombu4/mini-split-buddy/server-v1.0.0/server/install.sh | sudo bash -s -- --from "$SSH_CONNECTION"
```

The tag `server-v1.0.0` is **not published yet**, so this address does not work today, and there is no published SHA-256
of `install.sh` to compare with. To check the script before running it, download it, read it, then run it:

```sh
curl -fsSL -o install.sh https://raw.githubusercontent.com/zombu4/mini-split-buddy/server-v1.0.0/server/install.sh
sha256sum install.sh
less install.sh
sudo bash install.sh --from "$SSH_CONNECTION"
```

A released `install.sh` names its version and the SHA-256 of its archive, downloads that archive over HTTPS and unpacks
nothing unless the sum agrees. The `install.sh` in the source tree names neither and only installs from a local copy.

`--from "$SSH_CONNECTION"` tells the installer which SSH connection is yours; your shell fills it in before `sudo` runs.

### From a local copy

On a computer with this repository:

```sh
python3 tools/pack_server.py --local <version> <out directory>
```

It writes `msb-server-<version>.tar.gz` and prints its SHA-256. `<version>` is `X.Y.Z` or `X.Y.Z-rcN`. Copy the archive
and `server/install.sh` to the server, and there:

```sh
sudo bash install.sh --archive msb-server-<version>.tar.gz --sha256 <sum> --from "$SSH_CONNECTION"
```

Without `--sha256` the sum is printed and nothing is compared. An archive made while `server/update_key.pem` does not
exist holds no update key: the install says so, and `msb-upgrade` refuses on that server.

## The clean server check

Before any question and any change the installer checks the machine, prints every line that fails and stops, having
changed nothing. There is no switch to skip it.

1. Ubuntu 26.04.
2. Nothing listens beyond loopback but SSH and the DHCP client (and, with an accepted nginx, ports 80 and 443).
3. No mosquitto, no `/etc/mosquitto/`, no Docker, containerd or podman package.
4. nginx, if installed, is stock, or "quiet": it answers nothing for unknown names and holds at most one holding site
   for the web name (the accepted forms are in `setup/msbsetup/checks.py`).
5. MariaDB, if installed, holds no database and no user but its own system ones.
6. certbot, if installed, has no certificate.
7. `/var/www` holds only `html` and the holding site's folder.
8. The firewall is ufw with nothing but allows of SSH, 80 and 443, and no rules beside ufw's.
9. No `/etc/msb-cloud/`.

## The questions

The installer first says what you need, then asks **four numbered questions**, shows one numbered summary and waits for
one confirmation. Nothing on the server changes before you type `y`. Spaces, quotes and backticks pasted around a name,
address, path, key line or number are ignored (never around a password or a pasted certificate or key). On a terminal
that shows colour, questions are bold cyan, a refused answer or a problem to fix is yellow, a finished step is green and
a stop is red; `NO_COLOR=1` turns colour off.

| # | Question | Notes |
|---|---|---|
| 1 | Website name | Whether it goes through Cloudflare is read from the DNS: all its addresses inside Cloudflare's published ranges, or none. A mixed answer, a missing address or a failed lookup is told, and Enter looks again |
| 2 | Dongle name | behind Cloudflare: a second name, set to DNS only (grey cloud), pointing straight at the server; without it Enter takes the website name; see the DNS table above |
| 3 | Website certificate | see below |
| 4 | Your sign-in: user name, e-mail address, password twice (12 to 128 characters) | the only administrator |

A MariaDB administrator login is asked only where MariaDB is there already and refuses root over its socket; it is not
stored.

**The summary** numbers every line: website, Cloudflare (yes or no), dongle name and ports, certificate, sign-in,
whatever was given on the command line, and every firewall change with who can reach ports 443 and 80 afterwards. Type
a number to change that answer, `y` to install; Enter stops with nothing changed.

**Certificate.** Where the machine already has a site for the website name, its certificate is shown and Enter keeps it.
Behind Cloudflare you paste a Cloudflare Origin certificate and its key, or give their file paths (Dashboard, SSL/TLS,
Origin Server, Create certificate). No Cloudflare token or API key is asked for. Without Cloudflare, Enter takes a free
Let's Encrypt certificate (your e-mail address; choosing it agrees to the terms at
<https://letsencrypt.org/repository/>) and `2` takes your own. Let's Encrypt is offered only where nothing in the port
80 rules would keep it out. A given pair is refused unless it parses, the key has no passphrase, the two belong
together, the certificate names the website and is in date.

**Command line.** These replace questions that are not asked. They are checked before any change; in the `curl` form
they go after `sudo bash -s --`.

| Option | For |
|---|---|
| `--ports <broker>,<sign-up>` | dongle ports other than 8883 and 8884; not 80, 443, 1883, 3306, 18443, 18883, 18884 or an SSH port |
| `--server-name <text>` | what the web server calls itself in its replies (default: what a quiet nginx there already says, else `web`); printable ASCII without quotes, backslash or `$`, at most 64 characters |
| `--origin-pull-ca <file>` | behind Cloudflare: only a client with a certificate of that CA (Authenticated Origin Pulls) gets the website. Without it, a client that reaches the server from a Cloudflare address is taken at its word about the visitor's address. Turn Authenticated Origin Pulls on at Cloudflare **first** (below) |
| `--spare '<public line>'` | a spare server key, best given now, before dongles are added |
| `--uninstall` | removes an install, finished or not |

**Authenticated origin pulls, in this order.** 1. At Cloudflare, turn Authenticated Origin Pulls on for the website's
name (for your own certificate: upload it and attach it to that name). 2. Only then give the server the CA file, with
`--origin-pull-ca` or `msb-cert --origin-pull-ca`. The other way round the website refuses every visitor until
`msb-cert --origin-pull-ca none`. `msb-cert` asks for a yes on this. A restore of a backup made before the CA was
given keeps the one in force on the machine.

**Spare key.** Make it on another computer, keep the private file there, give the server only the public line:

```sh
python3 tools/make_cloud_key.py <key file>
```

If the server's key is ever lost or exposed, dongles that hold the spare can be moved to it (`msb-newkey`, below).

**Mail** is set up later with `sudo msb-mail`: SMTP host, port, `starttls` or `tls`, user name, password, sender address
and an address for a test mail. The account is kept only if the test mail is sent and you answer that it arrived. While
no mail is set, password reset is not available and e-mail addresses stay unconfirmed; accounts made meanwhile can reset
once mail is set.

The installer reaches out, besides to apt: to `cloudflare.com` for the two published address lists (every install), to
`api.ipify.org` or `api6.ipify.org` when a name's address is not on an interface, and to Let's Encrypt if chosen. The
two names are looked up through the system resolver with its cache flushed, without `/etc/hosts`.

## If something stops

A failed step says which step, shows the failing command's own output and, for a service, the `journalctl -u` command.
Run the same command again: it goes on from that step, shows the same summary, and Enter goes on. It asks nothing else,
except a MariaDB administrator login where one is needed. In that summary an answer can still be changed while the step
that uses it has not run; after that, run the command with `--uninstall` and install again. A run that stopped before
the first step keeps your answers in `/var/lib/msb-cloud-draft.json` (readable by root only; no password, no private
key) and asks only the password (and a private key that was pasted) again.

## At the end

The installer checks from the machine itself what listens and what answers. Then it shows your website, your user name,
how a dongle is added (the website's "Add a dongle" gives one line that is pasted into the dongle) and the later
commands, and asks you to open `https://<web name>/setup-check/<random>` in a
browser, which leads on to the sign-in page. It waits for that visit; after 10 minutes without one it says what to look
at and lets you press Enter. The install is finished either way.

```
msb1;<dongle name>;<broker port>;<sign-up port>;<key>[;<spare key>]
```

That line is what the server is configured with; it is not pasted into a dongle. To link a dongle, sign in on the
website, press **Add a dongle**, copy the line it shows (`msb2;...`: the same server name, ports and keys, and a one time
token) and paste it into the dongle's settings page under **Cloud**. Then
`sudo msb-backup` and copy the archive off the machine. On a finished install the installer stops and names
`msb-upgrade`.

## Firewall

- Incoming connections are dropped unless a rule allows them, and ping is not answered.
- **Nothing is widened:** where a port already has an allow, the installer adds none, and it deletes no allow it did not
  make. The one exception: where every 443 allow that is there is a published Cloudflare range, the missing published
  ranges are added, and each is listed in the summary before you confirm.
- The two dongle ports are open to all. Behind the proxy, 443 (with 80) is open to Cloudflare's ranges only; an existing
  443 allow from any other source stops the install until you narrow it. Without a proxy 443 is open to all, and 80 too
  with Let's Encrypt.
- SSH gets an allow only where none exists.
- Connection and rate limits per address (an IPv4 address or an IPv6 /64), dropped without a reply:

| Port | Connections at once | New connections | Bytes |
|---|---|---|---|
| broker (8883) | 32 | 120 a minute, burst 300 | 256 KB a second, burst 1 MB |
| sign-up (8884) | 16 | 30 a minute, burst 40 | 32 KB a second, burst 64 KB |
| 443 and 80, only without a proxy | 64 | 120 a minute, burst 200 | no limit |

**SSH without passwords.** At the end of an install and after an upgrade, SSH password sign-in is turned off
(`/etc/ssh/sshd_config.d/00-msb.conf`, which also turns X11 forwarding off), but only where the person running it can
sign in with a key: a key file `sshd` reads holds it, and the journal shows a sign-in with that key (the present
connection at an install, any of the last 30 days at an upgrade). Otherwise SSH is left as it is and the reason is
printed. **It turns password sign-in off for every user of the server, without asking**, while only the key of the
person running it is checked: anybody else who signs in with a password can no longer do so and needs a key (or the undo
below). The one exception is a `Match` block of `sshd`'s configuration that allows passwords again for some user or
network (only the person's own user and address are asked). Keep the session you have and open a second one before you
close it. A
lost key has no password to fall back on: the provider's console is the way back. To run it later:
`sudo msb-ssh-harden --from "$SSH_CONNECTION"`. To undo: `sudo rm /etc/ssh/sshd_config.d/00-msb.conf` and
`sudo systemctl reload ssh`. Uninstalling the gateway does not reopen passwords.

**Limiting SSH.** The installer also offers to limit SSH to your own addresses; later:

```sh
sudo msb-ssh-limit --from "$SSH_CONNECTION" '<address or range> ...'
```

Allows for the list are added and allows from anywhere are deleted. It changes nothing unless that connection is
established now and inside the list.

**Locked out** because your address changed: connect from another allowed address, or use the machine's console and add
the new one (22 here stands for your SSH port):

```sh
ufw allow from <new address> to any port 22 proto tcp
```

## Programs

All in `/usr/local/sbin`; run them with `sudo`.

| Program | What it does |
|---|---|
| `msb-backup` | writes one backup to `/var/backups/msb-cloud` (also run nightly; backups older than 30 days are deleted) |
| `msb-restore <archive>` | puts a backup back on this installed server, after a backup of the present state and a yes |
| `msb-upgrade [version] [--archive <file>]` | installs a signed server release |
| `msb-mail [--off]` | sets the mail account (test mail as above) or removes it |
| `msb-newkey --spare '<public line>'` | stores a new spare key and prints the new connection line |
| `msb-newkey --install <key file> [--spare '<line>']` | makes that private key the server's key; it has to be the spare (another key is refused). Delete the copy afterwards |
| `msb-newkey --replace <key file>` | for when both keys are lost: makes a key that no dongle holds the server's key, after a yes. Every dongle then has to be linked again on its own page, in its own network |
| `msb-ssh-limit --from "$SSH_CONNECTION" <source>...` | limits SSH to sources |
| `msb-cert` | takes a new website certificate and key (given certificates only) |
| `msb-cert --origin-pull-ca <file>` or `none` | behind Cloudflare: asks for that CA's client certificate, or stops asking |
| `msb-certcheck` | raises a notice when fewer than 30 days are left (daily timer; given certificates only) |
| `msb-ranges [--apply]` | compares Cloudflare's address lists (daily timer, behind the proxy only); `--apply` shows the change and asks |
| `msb-release <MAC or id>` | takes a dongle off the account that holds it, after a yes. A MAC address gives the name only of a dongle linked by firmware before 2.5.0-rc7 |
| `msb-release --account <user>` | lists that account's dongles (name, last seen, id) and releases the one you choose |
| `msb-signup on`, `off` or `status` | opens or closes sign-up |
| `msb-totp off` | turns the administrator's second factor off and signs the administrator out, app tokens included |
| `msb-ssh-harden --from "$SSH_CONNECTION"` | turns SSH password sign-in off (above) |
| `msb-uninstall` | removes the gateway |

**Old web server files.** After an install or upgrade, files in nginx's `sites-enabled`, `sites-available` and `conf.d`
that the gateway's configuration does not read are put into
`/var/backups/msb-cloud/nginx-leftovers-<time>-<random>.tar.gz` and removed. An unused
`/etc/ssl/msb/control-origin.key` is removed without a copy. `msb-uninstall` puts the earlier `nginx.conf` back and
unpacks these archives, never over a file that is there; then it runs `nginx -t` and restarts nginx only when that
passes (a configuration that names the removed key does not pass).

**MariaDB updates.** Where MariaDB comes from `deb.mariadb.org`, the installer and the upgrade let Ubuntu's automatic
updates take that repository too (`/etc/apt/apt.conf.d/52msb-unattended-upgrades`). An update restarts MariaDB.

Notices (certificate expiry, changed ranges) show at the top of the administrator's account page and go to the journal,
and by mail once where mail is set.

A given certificate is not renewed by itself; a Let's Encrypt one is renewed by certbot. After `msb-newkey --install`
dongles that hold only the old key cannot connect unless the new key is one they hold as spare. Link such a dongle
again: press **Add a dongle** on the website and paste the new line into it.

Where mosquitto, nginx or the web app do not come back with a new key, or the web app does not reach the broker, the
former key and certificate are put back and the three are restarted.

## Backup and restore

A backup holds the database, the broker's login file, the dongle key and certificate, `/etc/msb-cloud/` (passwords and,
with a given certificate, its private key) and the server version. Keep copies off the machine and keep them private.

To move to a new machine, run the installer on a fresh server with `--restore <archive>`; with the released form:

```sh
curl -fsSL <the install.sh address above> | sudo bash -s -- --restore <archive> --from "$SSH_CONNECTION"
```

The installer's version must be at least the backup's. It takes accounts, dongles, the dongle key, certificates, mail
account, connection line and the earlier answers (an SSH limit among them) from the backup; it asks for the database
login where needed, shows the summary and waits for `y`. Dongles connect again once the dongle name points at the new
machine.

## A database the installer cannot read

The installer makes the database anew only where its own first installation was cut before the schema was recorded and
no table holds anybody's data. In every other case where the schema history is missing or has a step missing, it stops
and changes nothing. To recover: copy the database first (`sudo mariadb-dump msb > msb-as-found.sql`), then put back a
backup from before the damage with `msb-restore <archive>`. A backup that is itself incomplete is refused the same way
after its load; the copy made first still holds what was there.

## Updates

**Upgrade only with `msb-upgrade`.** Without a version it takes the newest `server-v` release without `-rcN`; an `-rcN`
is taken only when named; a version that is not higher than the installed one is refused. It downloads the archive and
its signature from GitHub and unpacks nothing unless the signature verifies against the update key the server holds.
There is no switch to skip that. `--archive <file>` takes a local archive, with `<file>.sig` beside it.

New packages are installed first, with the old version serving. Then the web app is stopped and the backup written, so
the backup holds everything the website ever accepted. Until the new version has answered its check, the website
answers "the server is being upgraded" and no rule runs. A failure brings the configuration and the old version back,
and the database too where a step that changes it had begun. The new version has answered its check only when its
start-up work has run through (it brings every dongle's broker login into step). While an upgrade runs, `msb-signup on`
and `off`, `msb-release`, `msb-totp`, `msb-restore`, `msb-mail`, `msb-newkey`, `msb-cert`, `msb-ranges`,
`msb-ssh-limit`, `msb-ssh-harden` and `msb-uninstall` refuse to change anything: a rollback would undo it. Run them
again afterwards. For that the upgrade first points the `msb-*` commands at the new version (the installed version's
programs know nothing of the lock) and changes nothing while an earlier one still runs: close it and start the upgrade
again. Call the programs by their names; a path under `/opt/msb-cloud` is not covered. The broker now keeps a dongle's
online flag (`retain_available true` and `persistence false` in `mosquitto.conf`). An upgrade that would leave
`retain_available false` or `persistence true` in place, in `mosquitto.conf` or a file it includes, is rolled back, and
so is one whose running broker does not replay and clear a retained flag, tried with disposable logins while the web app
is stopped. A
configuration file you edited is replaced only on a yes, with a copy kept as `<file>.msb-edited`. A new firewall opening
is asked for. After a rollback, running the same upgrade again uses those answers and does not ask them again. Running
the install command from the network again is not an upgrade and skips the signature check.

**To 1.1.0-rc1.** Name the version: `sudo msb-upgrade 1.1.0-rc1`. The upgrade installs `python3-cryptography` and
`tzdata`, adds the tables of the [automations](#automations) and makes the key for push notices. Nobody has a rule or a
time zone afterwards, so nothing runs until somebody makes one. **After a successful upgrade there is no way back:**
`msb-upgrade` refuses a lower version, and `msb-restore` brings an older backup up to the installed version. A failed
upgrade still rolls back by itself. A Midea or Haier self clean from a rule needs dongle firmware 2.6.0; everything else
works with 2.5.0-rc7.

**To 1.0.0-rc6.** No change of the database and no new question. Sign in once on each of your browsers after the
upgrade: a browser that has signed in is not slowed down by somebody else's wrong passwords, and neither is one that
has just reset the password by mail. The website now sends
`Strict-Transport-Security` for one year (no subdomains, no preload). Dongles with firmware 2.5.0-rc7 log in under a
random name from their next link line on: such a dongle then appears as a new entry; remove the old, offline one first
if the account holds 20 dongles (the old entry still counts), and give the new one its name. The new entry has a new
reference, so an app that stored the old one needs the new one.

**To 1.0.0-rc5.** The upgrade closes sign-up (open it with `msb-signup on` or on the account page), binds the web app's
broker login to the web app's own listener, lowers the connections per address on 8883 to 32, and then removes old web
server files, sets MariaDB's updates and turns SSH passwords off for every user of the server, as described above (to
allow them again: `sudo rm /etc/ssh/sshd_config.d/00-msb.conf && sudo systemctl reload ssh`). Those later steps report a failure
and leave the new version in place. A rollback drops the database and loads the backup's, so no table of the new
version stays behind. Turn the second factor on afterwards, on the account page.

If the update key is lost, the way forward is a backup, a fresh machine and `--restore` with a release that carries the
new public key.

## Uninstall

`sudo msb-uninstall` asks first, offers a last backup, and asks separately before deleting the dongle key, the website
certificates and the backups (what you keep is moved to `/var/backups/msb-cloud/kept`). "Delete the backups" deletes
all of `/var/backups/msb-cloud`, the old web server archives included, after their files were put back; an archive
with a file that could not be put back as it was is kept in `kept`. It removes the services,
database, broker configuration, its firewall rules (not SSH's) and the `msb-*` programs, and puts the earlier
`nginx.conf` back. Installed packages, an SSH source limit and the rules that were there before stay.

An install that did not finish is removed with the installer itself: run the install command again with `--uninstall`.
Because packages stay, the clean server check refuses a new install until mosquitto is gone:
`sudo apt-get purge mosquitto && sudo rm -r /etc/mosquitto`.

## Accounts

Sign-up is closed until the administrator opens it (the switch on the account page, or `msb-signup on`). While it is
open, one address (an IPv4 address or an IPv6 /64) can make 3 accounts in 24 hours and all addresses together 20.

Then people sign up on the website (user name of 3 to 32 letters, digits, `.`, `_`, `-`; e-mail address; password of 12 to
128 characters) and get a link line to paste into their dongle. The account is made when a dongle links with it. A line
works once, for 30 minutes; the server keeps only a hash of its token, in memory, so a restart of the web app ends the
waiting lines. An account whose dongle was still linking when the web app stopped is removed, once it is 30 minutes old,
at a start, an hourly pass or the next sign-up. A password change or reset, a sign-out and the removal of an app token
end the lines made with them.

A dongle linked to one account does not move to another: a line of another account pasted into it is refused, the
website says why, and the dongle's page says to see the website. Its owner releases it with "Remove" on the website,
"Forget" on the dongle or by deleting the account; the administrator with `msb-release`.

**A user name or address already in use** is not said when the line is made: every valid sign-up gets a line, and the
refusal comes on the sign-up page after the dongle has linked, with one text for both. Such refusals are counted apart
from new accounts and by network (IPv4 /24, IPv6 /48): a network with 3 of them in 24 hours waits, and once everybody
together has had 20, so does every network with one. The mail that tells an address's owner about the attempt is sent
apart, so that the answer does not wait for the mail server.

**Login names.** Firmware 2.5.0-rc7 and later logs in under a random name made on the dongle; someone who knows its MAC
address cannot work it out. A dongle linked by earlier firmware keeps the name made from its MAC address until its next
link line, and such a name can be linked by somebody who knows the MAC address while the dongle is not linked; the
administrator frees it with `msb-release`. After a re-link the dongle appears as a new entry; with 20 dongles in the
account, remove the old one first.

**Handing a dongle on** needs a factory reset. "Forget" keeps the random name, so where the server did not hear of it
the next holder is answered "linked to another account".

**Guessing passwords.** One address has 5 failed tries at an account, and 10 in all, in 15 minutes. Beyond that, each
network (IPv4 /24, IPv6 /48) has 3 tries at an account a day that are judged at once; further tries are let in at once
while fewer than 5 were wrong, and then one per 2, 4, 8, 16, 32 and at most 60 seconds (429 with `Retry-After`); an hour
without a wrong password forgets this. A browser that has signed in to the account before, an address that did so in the
last 30 days and a sign-in with an unused recovery code are not slowed down; such a sign-in, once it succeeds, also
starts the account's delay over, and so does a password reset by mail. A reset makes the browser that did it known, and
both a reset and a change of password forget every other known address.

One case can still wait: a browser and network the account does not know, whose network has used its 3 tries (mistyped,
or shared with somebody who guesses), while somebody keeps guessing. It competes for the one try a minute and may not
get it for as long as that goes on. The ways in are then a device that has signed in before, a password reset by mail
(the server must have mail set up and the account a confirmed address) or a recovery code (accounts with a second
factor).

There is no account-wide ceiling for a day: somebody with many networks gets 3 tries from each. The server remembers
20,000 pairs of account and network; somebody who cycles through more networks than that (one IPv6 /32 holds 65,536 /48s)
finds the oldest forgotten, so those tries are judged at once again and the 3 a day and the delay do not hold them. The
delay is kept by account, so a user name and an e-mail address of one account share it (a caller can learn from that that
the two belong together). These counts are in memory.

**Second factor.** The administrator can turn on time based codes (RFC 6238) on the account page: type the secret or
open the link in an authenticator and confirm one code. Ten recovery codes are shown once; each works once in place of
a code. Signing in, an app included, then needs a code. With the authenticator and the codes lost: `msb-totp off`. The
secret is in the database unencrypted, and so in backups. Codes depend on the server's clock. Wrong time codes are
limited to 5 in 15 minutes and 30 in a day (counted from the first, kept in the database); when the day's limit fills,
the account page says so for a week: change the password. A recovery code is taken in spite of both limits.

**Asked again.** Changing the password or address, deleting an account and changing the second factor ask for the
present password. The 5th wrong one in 15 minutes ends that session or app token alone; 20 for one account only stop
the answers for a while.

The administrator sees account names, e-mail addresses, counts and blocked dongles, and can disable, enable or delete
accounts and unblock dongles. No administrator route shows another account's dongle names or state. Whoever runs the
server can still read what passes through it: there is no end-to-end encryption.

With automations also kept: time zone, location if given, rules, waiting settings, each dongle's capabilities and run
hours, notices for 30 days and the push addresses of allowed browsers.

Kept: user name, e-mail address, password hash, and per dongle its name, firmware version, protocol, last contact and an
identifier (random; for a dongle linked by earlier firmware, made from its hardware address). A unit's state is held in memory only. There is no web access log. Refused
sign-ins are kept with their address for 7 days, the address a new account was made from for one day, the record of
administrator actions for 365 days, backups for 30 days.
A program that speaks the protocol can pretend to be a dongle of its own; it cannot reach another account's data.

## Automations

Each dongle has its own rules (the dongle's page, "Automations"). A rule has one start, optional conditions, and
settings to make, a notice, or both.

- **Starts:** a time on chosen days; sunrise or sunset, up to 180 minutes earlier or later; the room temperature falling
  below or rising above a level; a self clean starting or finishing; the filter reminder.
- **Conditions:** only if the unit is on or off; only between two times.
- **Settings:** power, mode, temperature, fan, swing, eco, turbo, sleep, self clean; only what the dongle said it can do.

**Time and place.** Clock and sun rules use your time zone (Account page), or the dongle's own; sunrise and sunset also
need a latitude and longitude. A time the clock change skips runs right after the change, a repeated one once.

**What waits.** The rules run on the server. A setting that cannot be sent (dongle, internet or server away) waits and is
sent when it can be, **however late**: it is not dropped for its age. Of several values for one setting the newest due one
counts, so a missed "on" at 8 and "off" at 18 sends only the off. While the unit is off, temperature, fan, swing, eco,
turbo and sleep wait and go with the next "on". Using the remote drops nothing; a command from the website or an app
removes the older waiting values of what it set, also one that got no answer. A setting counts as confirmed when the unit shows it, or when the dongle has finished that command without
naming it as failed. A waiting setting can be cancelled on the page. Where no new state of
the unit comes within 5 seconds of asking for one, a waiting value is sent even if the last state already showed it.

**What stops a setting:** it is confirmed; a newer value; a command of yours; the rule is changed, switched off or
removed; the account is disabled or deleted; your time zone or place changes (for clock and sun rules); the dongle is
removed; the dongle refuses it; the unit does not confirm it after it was sent four times; its condition does not hold; a
server restored from a backup.

**Self clean.** A rule's clean switches an AUX or Haier unit off first. A Midea unit that is off is switched on first and gets the start once it reports being on. A newer "on" or mode
from a rule ends a clean that has not been started yet, and so does switching on, or choosing a mode, from the website or
an app (for a Midea unit also switching off). A rule cannot both switch off and clean: the clean switches the unit itself
and puts it back. A stored rule that does both is switched off when the server starts, with the reason on it, and you get
a notice. A start that got no answer, or that was under way when the server stopped, is not sent again: the
server looks for the running clean. A clean first seen running 10 minutes or more after the start is another one. While a clean runs (also across a
server restart), everything else waits; on units other than AUX also for 10 minutes after it. An AUX unit cuts the
dongle's power about 2 minutes after its fan stops, so what waits for it is sent as soon as the end of the clean is
seen. The dongle's own weekly clean is such a clean: a command sent by hand while it
runs ends the unit's restore. Where no running clean shows within 10 minutes of the start, the rule says "clean not
reported"; if the dongle was away meanwhile, it says that the clean was not seen.

While a rule's clean of an AUX unit runs, the server keeps the dongle watched (`down/watch`, renewed every 30 seconds)
and writes the indoor fan's speed to the journal (`msbweb.automations`, lines with `indoor_fan`): the first report, each
change, a disconnect and the reconnect, and a summary at the end. The summary counts the gaps (a disconnect, a report
without a reading, more than 60 seconds without a report, a server restart during the clean) and calls itself
`inconclusive` where there was one: an end you saw in a gap cannot be judged from it. The speed (0 to 7) comes from dongle firmware 2.6.0-rc3;
an older one shows as `absent`. This is for finding out what marks the end of a clean: nothing is sent or put back
because of it. A fan that stops and starts again between two reports leaves no line.

The server waits for a clean to end for a time set by the unit type (owner, 2027-01-01: "clearly 2 hours is too long",
then "Per unit type"): Midea 45 minutes (cleans took 31 to 33 min), AUX 75 minutes (63.1 to 63.9 min), Haier and TCL 75
minutes (never timed), any other 75 minutes. The time counts from when the server first saw the clean running, also for
a clean started with the remote whose flag stays set (a server restart starts the count again). After that it stops
holding everything else back, and for a rule's clean it records this and notifies you. The same holds where a rule's
clean was out of sight for that long and the next state says it is not running: its end counts as not seen. That time
counts from the last report that showed it running.

After a rule's clean the unit is put back as it was just before it (owner, 2027-01-01: "it also never put it back to
its initial mode after clean"): on or off, and for a unit that was on its mode, temperature, fan, swing and other
settings. This is sent as soon as the end of the clean is seen for an AUX unit, and once the 10 minutes after the clean are
over for any other. The 5 minutes between two automatic power changes do not hold it (a clean stopped early is put back
at once too), and the next automatic power change waits 5 minutes from it. A setting that a rule made due meanwhile wins. A
command you send from the website or an app is not undone; a change made with the remote during the clean or the 10
minutes is. Where the end of the clean is not seen, or no clean is reported, nothing is put back and you get a notice.
You also get one where you cancel the clean or a value that was to be put back, change, switch off or remove its rule, or change your time zone or place,
and the unit is then not put back. A setting to be put back that the dongle refuses (for example one the mode does not
take) is given up at once and named in the rule's last result; the others are still sent.
The journal (`journalctl -u msb-web`) shows what a running clean is judged by.

**Room rules** need two readings 45 seconds apart beyond the level, fire again only after the room was 1 degree Celsius
back, and at most once in 15 minutes. A new rule waits until the room has been on the other side once.

**Filter.** Run hours are counted while the dongle is connected and the unit is on. Set a number of hours (20 to 5000,
250 is suggested) for one reminder; "I cleaned the filter" starts again.

**Notices** show on the website (kept 30 days), go out as Web Push to the browsers you allow, and as mail where the
server has mail set up and your address is confirmed. Every notice of an automation (a rule that fired, the filter
reminder, a setting not applied, a self clean that ended badly, a unit not put back, a pause, a rule switched off) is
stored with what it tells of and delivered from there, so a server stop or a database failure delays it and does not
lose it; a push or a mail may then arrive twice. Where the push service or the mail server cannot take a notice just now,
it is tried again for that destination, after 30 seconds at first and at most an hour apart. "Send a test" is tried once.
Push and mail start switched off: turn them on under Notices on
the account page; "Allow on this device" also turns the Push switch on. A push text shows on lock screens. An iPhone or
iPad takes push only for the site added to the Home Screen. **Alerts to a device stop 12 hours after your last visit to
the site on it**, because its sign-in ends then (30 days after signing in at the latest); sign in there again to get them
back. Only "Allow on this device" puts a device on the list; a visit renews a device that is on it. A device you take off
the list with "Remove", or by signing out on it or changing your password, stays off until that button is pressed on it
again. A device whose sign-in ran out stays listed and gets nothing; it makes room when a ninth device is allowed.

**Limits:** 20 rules a dongle, 100 an account; 5 minutes between automatic power changes of a dongle (the putting back after a rule's clean is not held by it; also across a server restart; where the server does not know when it last switched, as
after the upgrade or a stop in the middle of a command, the 5 minutes count from its start); 12 automatic
commands a dongle in an hour, after which its automations pause for an hour (a server restart or a new link of the
dongle does not end the pause early, except that a stop of the server before the database accepted the pause loses
it); 8 browsers with push an account; 20 notices an account in an hour and 10 mails a day; 5 test pushes in an hour.

Automations need the server, the internet connection and the dongle. **They are not a freeze or overheat protection.**

## API

The website uses only this interface, under `https://<web name>/api/v1/`. Bodies are JSON; an error is
`{"error":"<text>"}`. An unknown path or method is answered with the server's reply text (`--server-name`).

**Signing in.** `POST session` with `{"user": "<user name or e-mail>", "password": "..."}` sets a session cookie (ends
after 12 hours unused, 30 days at most). With `"app": "<name>"` added it answers `{"user","token"}` instead: send the
token as `Authorization: Bearer <token>` (ends after 90 days unused, 1 year at most). An account with a second factor
also sends `"code"`; without it the answer is 401 `code_needed`. An open socket is closed within a minute of its session
or token running out.

**Requests that change something** (`POST`, `PATCH`, `DELETE`) need `Content-Type: application/json`. Without a bearer
token their `Origin` must be `https://<web name>`, and with a session cookie they also need `X-CSRF-Token`, the `csrf`
of `GET session`.

| Route | Does |
|---|---|
| `GET session` | `{"user","reset_available","signup_open"}`; `user` is `null` without a login. A signed-in caller also gets `account` (the account's number) and `unit` (`"F"` or `"C"`), a cookie session `csrf`, the administrator's also `admin` and `notices` |
| `POST session`, `DELETE session` | sign in; sign out |
| `POST claims` | `{}` when signed in (add a dongle), or `{"user","email","password"}` (sign up); answers `{"ref","line"}` |
| `GET claims/<ref>` | `{"state": "waiting" \| "done" \| "refused", "text"}`; a done "add a dongle" also `dongle` (its reference) and `name` |
| `DELETE claims/<ref>` | gives up a waiting sign-up ("Start again"); 409 while a dongle is linking with it |
| `POST claims/<ref>/session` | signs the sign-up page in, once, when its dongle has linked |
| `POST reset` | `{"email"}`; 503 `reset_unavailable` while mail is unset, else the same answer for every address |
| `POST reset/<token>` | `{"password"}`: sets it and ends every session and token |
| `POST confirm/<token>` | confirms an e-mail address |
| `POST account/confirm` | sends the confirmation again |
| `GET account` | `{"user","email","confirmed","admin","mail","pending_email","unit"}`, the administrator's also `totp` |
| `PATCH account` | `{"password", "new_password" and/or "email"}` |
| `PATCH preferences` | `{"unit": "F" \| "C"}`: the unit the web app shows temperatures in, `F` for a new account; no password |
| `DELETE account` | `{"password"}`; the administrator's own account cannot be deleted |
| `GET dongles` | `{"dongles": [{"ref","name","online","status","room","mode"}]}`; `status` is `online`, `offline`, `blocked` or `needs linking` |
| `GET dongles/<ref>` | adds `fw`, `last_seen`, `blocked_until`, `standing_block`, and `state` and `caps` as the dongle's own [API](../docs/api.md) gives them |
| `PATCH dongles/<ref>` | `{"name"}`, 1 to 64 characters |
| `DELETE dongles/<ref>` | removes the dongle from the account |
| `POST dongles/<ref>/unblock` | lifts a block |
| `POST dongles/<ref>/command` | the fields of the dongle's `POST /api/v1/command` (below) |
| `GET tokens`, `DELETE tokens/<id>` | app tokens: `{"tokens": [{"id","name","created","last_used"}]}` |
| `GET dongles/<ref>/automations` | `{"name","automations","pending","offers","timezone","place","warnings"}` |
| `POST dongles/<ref>/automations`; `PATCH`, `DELETE .../<id>` | a rule: `{"name","enabled","trigger","only_if","actions","notify"}` |
| `POST dongles/<ref>/automations/<id>/run` | runs its settings now: `{"result": "sending" \| "waiting"}`; counts as a command |
| `POST dongles/<ref>/automations/pair` | `{"rules": [rule, rule]}`: both are saved or neither; answers `{"ids","warnings"}` |
| `PUT dongles/<ref>/automations/order`, `POST .../automations/copy` | `{"ids"}`; `{"from": "<ref>"}` |
| `DELETE dongles/<ref>/automation-pending/<field>` | cancels a waiting setting |
| `GET`, `PATCH dongles/<ref>/automation-settings`, `POST dongles/<ref>/filter-reset` | the dongle's `timezone`, `latitude`, `longitude`, `filter_hours` |
| `GET`, `PATCH automation-settings` | the account's `timezone`, `latitude`, `longitude`, `notify_web`, `notify_push`, `notify_mail` |
| `GET notices`, `POST notices/seen` | website notices; `{"up_to": <id>}` |
| `GET push/key`; `GET`, `POST`, `DELETE push/subscriptions`; `POST push/test` | Web Push: `{"endpoint","p256dh","auth"}`, with `"enroll": true` for a leave just given on that device, which alone adds an address or moves it from another account (without it a subscription of the account is renewed, an address that is not on the list is answered 410, one of another account 409); delete by `{"id"}` |
| `GET health` | `{"ok":true}`: the web app answers. Over the local socket (the installer) and for the administrator's browser session it also asks the database and the broker, else 503; `ready` is `true` once the start-up work has run through |
| `GET ws` | the live socket (below) |

Temperatures in `state`, in `room` and in commands are always degrees Celsius; `unit` only says how the web app shows
them.

**Commands.** The answer is the dongle's: 200 `{"queued":true,"seq":<n>}`, or its refusal with `error` (and `applied`).
The server itself answers 400 `bad command`, 404, 409 `offline`, 413 (the command is over 384 bytes), 429, 503 (the
broker cannot be reached) and 504 `no answer` after 10 seconds or when the dongle goes offline; after a 504 the command
may or may not have been applied. A command is not queued for a dongle that is offline; only an automation's settings
wait.

**Socket.** Send `{"type":"watch","dongle":"<ref>"}`. Messages arrive as
`{"type": "state" | "caps" | "online" | "removed", "dongle": "<ref>", "data": ...}`. A dongle that is not yours answers
`removed`. A cookie session must send its `Origin`. At most 8 sockets per account; the oldest is closed.

**Administrator** (browser session of the administrator; anyone else gets "not found"):

| Route | Does |
|---|---|
| `GET admin/accounts?after=<id>` | up to 50 accounts: `{"accounts": [{"id","user","email","confirmed","disabled","admin","created","last_sign_in","dongles","blocked"}], "next"}` |
| `POST admin/accounts/<id>/disable`, `.../enable` | answers the account's row |
| `DELETE admin/accounts/<id>` | `{"password"}`, the administrator's own |
| `GET admin/blocked` | `[{"ref","account","until"}]`; `until` is `null` for a standing block |
| `POST admin/blocked/<ref>/unblock` | lifts it |
| `GET admin/audit?before=<id>` | administrator actions, newest first, 50 at a time |
| `PUT admin/signup` | `{"open": true}` or `false` |
| `POST admin/totp/start` | `{"password"}`: answers `{"secret","link"}`; 409 while the factor is on |
| `POST admin/totp/confirm` | `{"code"}`: turns it on, answers `{"recovery": [...]}`, ends the other sessions and app tokens |
| `POST admin/totp/off` | `{"password","code"}` |

Outside `/api/v1/`: `POST /dongle/v1/enrol`, the dongle's sign-up, on the sign-up port only (at most 512 bytes;
`{"v":2,"id","secret","token"}` in; `{"state":"waiting"}`, `{"state":"done","account"}` or
`{"state":"refused","reason"}` out, the reason `used`, `expired`, `unknown` or `busy`), and `GET /setup-check/<random>` for the installer,
which sends the browser on to the sign-in page.

**Limits** of the web app: sign-in failures 10 per address and 5 per account and address in 15 minutes, and the delay
per account described under Accounts; 5 sign-up
lines and 5 "add a dongle" lines per address in 10 minutes; one waiting line per account or sign-up address; 1000
waiting sign-ups and, counted apart, 1000 waiting adds; 120 signed-in requests a minute per
session or token; 10 reset links tried per address in 15 minutes; 5 wrong codes per account in 15 minutes; 5 address
changes per account in an hour; 30 commands a minute per account, burst 10 (the dongle takes 1 a second, burst 5); 20 dongles per
account, 2000 per server; request bodies of 16 KB. The web server also allows 10 requests a second per address, burst
20. A dongle sending over 150 messages a minute has the rest dropped; one reaching 600 in a minute is blocked for 15
minutes, and the third block within 24 hours stays until it is unblocked. These counters are in memory, the blocks in
the database.

## Developing

Tests of the server are in `server/tests/`. They need MariaDB, mosquitto and the Python packages of
`tests/requirements.txt`. From the `server` folder run `python -m unittest discover -s tests -p 'test_*.py'`, and for the
pages `node tests/check_pages.js`. Each test makes a throwaway database through the socket `/tmp/mysql.sock`
(`MSB_TEST_DB_SOCKET`) as your login name (`MSB_TEST_DB_ADMIN`, `MSB_TEST_DB_ADMIN_PASSWORD`); the broker tests start
their own mosquitto (`MSB_TEST_MOSQUITTO_PREFIX`). CI runs both in the job `server-tests`.
