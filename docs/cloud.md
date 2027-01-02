# Cloud link

The cloud link lets you see and control the unit from anywhere through a server's website: state and temperatures, and
the commands of `POST /api/v1/command`. It is **off by default**, and with it off the dongle looks up and sends nothing
to a cloud server. It needs no inbound port and no router change. Firmware updates, settings changes, restarts, factory
reset, raw frames and the frame log are not offered from the cloud.

> **What has been tried:** the cloud link is in builds of `esp8266_4m` from this source, version 2.5.0-rc1 and later.
> Release candidates of 2.5.0 have run it on two dongles, on an AUX unit and on a MRCOOL
> (Midea) unit, against a live server: linking by the pasted line, staying connected, and on the website the unit's
> state and temperatures and changes of the set temperature. Treat what is not named here as not yet tried on hardware.

## Which server

A link line names the server: its name, ports and public keys. The line comes from the website of the
server you want, the public one (`nexus.northcaptiva.com`, whose name and keys are also built into the firmware) or
your own (see [server/README.md](../server/README.md)).

## Linking

1. On the website, sign in and press **Add a dongle** (or sign up: the account is made when your dongle links). It
   shows one line starting with `msb2;`, with a **Copy** button. The line works once, for 30 minutes.
2. On the dongle's settings page, section **Cloud**, paste the line and press **Link**, check the server it names, and
   confirm with **Link**.
3. The website shows the dongle, and the dongle's page shows the account it is linked to.

A line that does not parse changes nothing, and a working link stays until the new one is made: if the new line is
refused, has run out or is cancelled, the earlier link is used again. **Cancel linking** ends a waiting line. **Turn
off** closes the link and keeps it for **Turn on**. A waiting line survives a restart.

## Things to know

**Web password.** Turning the link on without a web password opens a popup, and the question before linking says so
too. A web password is optional; it keeps others on your home network from linking or unlinking the dongle.

**Wi-Fi changes.** Saving another Wi-Fi network name ends the cloud link (the settings page asks first; the API and a
restored backup do not ask). After you change the dongle's Wi-Fi network, your account shows it as offline until you
paste a new line from **Add a dongle** into it. A new Wi-Fi password alone changes nothing.

**Before you give a dongle away**, press **Forget this cloud link**. A connected dongle also removes itself from the
account; one that is not connected leaves an offline entry there, which you remove on the website. Then also do a
**factory reset**: "Forget" keeps the dongle's random login name, and where the server did not hear of it, the next
holder is answered "linked to another account". A factory reset erases the link and the name. A network with exactly the same name counts as the same network. Going back to older firmware and
saving the online update switches, or doing a factory reset there, ends the link as well.

**Updating to 2.5.0-rc7.** A linked dongle reconnects by itself under the name it had. It takes a random login name
with the next link line you paste: the website then shows it as a new entry; remove the old, offline one (first, if the
account already holds 20 dongles) and name the new one. Going back to 2.5.0-rc6 or earlier after that needs a new line,
as that firmware does not know the random name.

**A power cut while one of the online switches is being saved** (the link's on switch included) can lose it, and a new
link line is then needed. The other settings are not touched.

## Gaps in the link

- It is closed while the dongle checks for an update (the daily check too) or installs one, and the website shows the
  dongle offline meanwhile. It connects again afterwards.
- No new connection is tried while a TCP bridge client is connected, while a unit command is pending, in safe mode, or
  for the first 10 minutes after a restart from a fault.
- After a failure it tries again after 5, 10, 20 seconds and so on up to 15 minutes, and hourly after ten failures.
- While the link is on, the local MQTT connection uses a keep-alive of 60 seconds instead of 15, so your broker notices
  a dead dongle later.

## Ports and connection states

The dongle needs outbound TCP to the server's two ports (the installer's defaults are 8883 and 8884); the page says
when it cannot open a connection to one ("cannot reach ...") and, apart from that, when the connection opens but the
secure handshake fails ("secure connection to ... failed (error n)", with the TLS library's error number).

The other states it shows include "not linked: paste a line from your website's Add a dongle", "removed from the account",
"the server no longer accepts this dongle: paste a new line from Add a dongle", "not enough free memory" and "the
server ignores the fragment length". The connection is TLS, and the dongle checks the server's public key, not its
certificate's name or dates.

## What is sent and kept

- Sent: a random login name made on the dongle (a dongle linked by firmware before 2.5.0-rc7 keeps, until its next
  link line, a name made from the chip's factory MAC address: a hash, from which the address can be found by trying),
  a password made on the dongle, the host name, firmware version, capabilities and the unit's state. The default host
  name ends in the chip id.
- Not sent: Wi-Fi name or password, home network addresses, web login, local MQTT settings, location, frame log.
- The server sees your public IP address and when the dongle is online, which with the state can show when a home is in
  use. Its operator can read what passes; behind a proxy such as Cloudflare the proxy can too (passwords, link lines,
  commands and state of the website's traffic).
- Kept there: your user name, e-mail address and password hash, and each dongle's name, firmware version, protocol,
  last contact and identifier. The unit's state is held in memory only. Deleting the account deletes these; backups age
  out after 30 days.
- With automations also kept there: your time zone, your location if you give it, your rules and waiting settings, run
  hours for the filter reminder, notices for 30 days and the push addresses of your browsers.

## Automations

A server of version 1.1.0-rc1 or later can set the unit by rules: at a time or at sunrise or sunset, at
a room temperature, when a self clean starts or finishes, and after a number of run hours; it can also send a notice.
The rules run on the server only, not on the dongle. After a rule's self clean the unit is put back as it was: an AUX
unit as soon as the end of the clean is seen (it cuts the dongle's power shortly afterwards), any other 10 minutes
later. See [server/README.md](../server/README.md#automations).
