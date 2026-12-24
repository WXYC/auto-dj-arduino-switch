# UNC network runbook

How to get the auto DJ board onto the UNC network, keep it there, and hand it to someone else.

UNC's pages were last checked on 2026-12-23. Claims about UNC link to their source where they appear, and [Sources](#sources) lists them all. Steps with no link are the station's own procedure. The steps have not yet been tried with the real board. Correct this page after the first registration.

**This repository is public.** Never put names, Onyens, phone numbers, MAC addresses, passwords or ITS ticket numbers here. Keep them in the [private station record](#private-station-record).

## Which procedure to use

- First installation or a replacement board: [Register the board](#register-the-board), then [Connect the board](#connect-the-board)
- New academic year, usually early August: [Annual WiFi change](#annual-wifi-change)
- The administrator is leaving: [Hand over to a new administrator](#hand-over-to-a-new-administrator)
- The administrator has already left: [Recover without the old administrator](#recover-without-the-old-administrator)
- The board is offline: [Troubleshooting](#troubleshooting)

## How it works

- The board joins UNC's annual PSK WiFi network, which UNC provides for [devices that can't use eduroam](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=45). Ethernet is not supported by the firmware yet.
- [MAC registration is required](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=257) to use that network. A device is [registered under one person's Onyen](https://med.unc.edu/it/guide/network-connections/register-a-device-for-main-campus-network-access), the UNC login.
- The [password changes each academic year](https://its.unc.edu/2024/05/14/guest-wi-fi-networks-to-limit-access/), and so does the network name: [`26-27-UNC-PSK` replaced `25-26-UNC-PSK`](https://itsstatus.unc.edu/incidents/gldf2wglwgn9) in 2026.
- Both values are compiled into the firmware from `secrets.h`, so changing them means uploading over USB in the studio.
- The board only makes outbound connections to the orchestrator. The [networking specification](networking-spec.md#constraints) says campus networks allow no inbound access, but it cites no UNC source for that.

## Roles

- **Administrator:** holds the registration under their own Onyen. Prefer a long-term staff member or adviser over a student.
- **Backup:** has their own active Onyen and access to the private station record, and can do every procedure here.

Never share an Onyen password or log in with someone else's Onyen. The [Onyen policy](https://policies.unc.edu/TDClient/2833/Portal/KB/ArticleDet?ID=131255) prohibits both. We found no published departmental or shared Onyen that could hold the registration instead.

## Private station record

Keep this in the station's shared password manager or another private place that the administrator and backup can both open.

- Administrator and backup: names, contact details, UNC affiliation, expected departure dates
- The board's WiFi MAC address
- Registration date and the device description used
- Current network name and the date it was last updated on the board
- ITS ticket numbers and answers
- Location of the board, its USB cable and its power supply
- The orchestrator key (`AUTO_DJ_KEY`)
- The WiFi password, only if UNC policy allows it to be stored there

## Register the board

You need an active Onyen and the board's WiFi MAC address.

1. Connect the board to a laptop over USB, open the Arduino IDE Serial Monitor at 115200 baud, and press the board's reset button. If the board has no firmware yet, do steps 1 to 4 of [Connect the board](#connect-the-board) first. It prints its address before it tries to join WiFi:

   ```
   [WiFi] MAC address: xx:xx:xx:xx:xx:xx
   ```

2. Follow School of Medicine IT's [guide to the registration form](https://med.unc.edu/it/guide/network-connections/register-a-device-for-main-campus-network-access), which steps 3 to 5 summarize. Go to [onyen.unc.edu](https://onyen.unc.edu). Under "Other Services", choose **DHCP Registration**.
3. Accept the terms and log in with your own Onyen.
4. Add a registration. Enter a phone number, a description such as `WXYC auto DJ switch`, and the MAC address.
5. Save, and check that the device appears in your list.
6. Wait about 30 minutes, the [processing time ITS gives](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=45).
7. Update the private station record.

## Connect the board

You need a laptop with the Arduino IDE, a USB cable, and the board and libraries set up as described in the [README](../README.md#setup).

1. Get the current network name and password from the ITS [Current UNC-PSK Wi-Fi Password](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=41) page. It requires a UNC login.
2. If `auto-dj-arduino-switch/secrets.h` does not exist, copy it from `secrets.h.example`. Git ignores `secrets.h`; never commit it.
3. Set `WIFI_SSID` to the full network name, including the years, and set `WIFI_PASS`. Set `AUTO_DJ_KEY` to the orchestrator's key. Check that the `ORCHESTRATOR_*` values in `config.h` are right for this installation, because an upload replaces whatever was on the board.
4. Upload the sketch.
5. Open the Serial Monitor at 115200 baud. The board has joined the network when it prints:

   ```
   [WiFi] Connecting to 26-27-UNC-PSK...... connected.
   [WiFi] IP: ...
   ```

6. Check the orchestrator connection. `[State] CONNECTING -> CONNECTED` means the board has reached the orchestrator. Until the orchestrator is deployed, expect the board to alternate between `CONNECTING` and `ERROR_STATE` even when WiFi works.
7. Update the private station record.

## Annual WiFi change

The password changes [right before the fall semester](https://its.unc.edu/2025/01/02/new-year-new-tech/). In 2026, ITS [announced the new network on June 9 and marked the change complete on August 4](https://itsstatus.unc.edu/incidents/gldf2wglwgn9), with two weeks to migrate. The board goes offline when the old network is switched off, unless it has been updated.

1. From June, watch [itsstatus.unc.edu](https://itsstatus.unc.edu) for the new network. Set a calendar reminder for the administrator and the backup.
2. Check that the board is still listed under the administrator's DHCP registrations. ITS says to [re-register devices once a year](https://its.unc.edu/2024/05/14/guest-wi-fi-networks-to-limit-access/), so register it again if it is missing or if the form asks for renewal.
3. Once the new network is live, follow [Connect the board](#connect-the-board) in the studio.
4. Confirm that the administrator and backup are both still at UNC and still willing to do this.

## Hand over to a new administrator

Do this before the administrator's last day. The [Onyen policy](https://policies.unc.edu/TDClient/2833/Portal/KB/ArticleDet?ID=131255), last revised in 2016, gives these end dates:

| Administrator | Onyen ends |
|---|---|
| Staff and other affiliates | Immediately |
| Faculty | 60 days after leaving |
| Students | At least 180 days after leaving |

Allow for the board being offline for 30 minutes or more. If the administrator is leaving WXYC but staying at UNC, hand over anyway.

1. The new administrator logs in to DHCP Registration and opens the WiFi password page, to prove that they can.
2. The outgoing administrator removes the board's MAC address from their registrations.
3. The new administrator [registers the same address](#register-the-board) straight away.
4. Restart the board and confirm that it joins WiFi. It does not need a new upload unless the network name or password has also changed.
5. Update the private station record, and remove the outgoing person's access to it.
6. If the outgoing person had the orchestrator key, [rotate it](../README.md#api-key-rotation).
7. Name a new backup if needed.

We have not confirmed that the form allows step 2, or that it accepts an address already registered to someone else. If either step fails, call ITS and ask them to move the registration.

## Recover without the old administrator

1. If the board is still online, leave it running while you arrange the transfer.
2. Get the MAC address from the private station record or the Serial Monitor.
3. Try to [register it](#register-the-board) under the new administrator's Onyen.
4. If the form rejects it, call ITS. Explain that the station owns the device and the registrant has left, and ask them to release or transfer the registration.
5. Finish from step 4 of [Hand over to a new administrator](#hand-over-to-a-new-administrator).

Never use the old administrator's login, even with their permission.

## Troubleshooting

Start with the Serial Monitor at 115200 baud.

**`[WiFi] Connecting to ...` ends in `timeout.`, or the board keeps printing `still disconnected.`**

1. Check that the external WiFi antenna is attached. [WiFi does not work without it](https://docs.arduino.cc/resources/pinouts/ABX00063-full-pinout.pdf).
2. Compare the printed network name with the current year's name.
3. Check the password against the ITS page.
4. Check that the registered MAC address matches the printed one exactly.
5. If you registered it recently, wait 30 minutes and restart the board.
6. Call ITS with the MAC address and the time of the last attempt.

**WiFi connects, but the state never reaches `CONNECTED`**

1. Check that the orchestrator is deployed and running.
2. Check `ORCHESTRATOR_HOST`, `ORCHESTRATOR_PORT` and `ORCHESTRATOR_USE_TLS` in `config.h`. The committed values are for local testing.
3. Check that `AUTO_DJ_KEY` matches the orchestrator's.
4. Ask ITS whether the network allows outbound connections on that port. The firmware has no working HTTP fallback, so the WebSocket connection has to succeed.

## ITS contacts

Source: [ITS WiFi guide](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=45), checked 2026-12-23.

- Phone: 919-962-4357, Monday to Friday, 7 a.m. to 7 p.m. Eastern
- Walk-in: 1506 Student Union, Monday to Friday, 8 a.m. to 5 p.m. Eastern
- Email: support@help.unc.edu, from a UNC email account only
- Service status: [itsstatus.unc.edu](https://itsstatus.unc.edu)

The same page says support is limited during winter break, December 24, 2026 to January 4, 2027.

## Open questions for ITS

Replace each question with its answer once ITS confirms it.

1. Can a device be registered to a department or student organization, or be managed by ITS for us, so that it does not depend on one person's Onyen?
2. When a registrant's Onyen ends, does the device lose access immediately?
3. Can a registration be moved to someone else, and can that happen without the original registrant?
4. Do registrations expire each year?
5. Can alumni or other affiliates hold a registration?
6. Can the device keep a long-lived outbound connection open on the annual PSK network, and on which ports?
7. Is there a live Ethernet jack in the studio, and do the same rules apply to it?

## Moving to Ethernet

Ethernet would remove the annual WiFi change. It needs firmware support, a live studio jack, and a separate registration for the Ethernet shield's own MAC address. See [Connecting to the UNC Wired Network](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=212) and the [networking specification](networking-spec.md).

## Sources

All checked on 2026-12-23.

**Read in full**

- [Wireless Network: Connect to UNC Wi-Fi](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=45), UNC ITS: who the network is for, Onyen requirement, processing time, contacts
- [MAC Randomization for UNC PSK Networks](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=257), UNC ITS: MAC registration requirement
- [Connecting to the UNC Wired Network](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=212), UNC ITS: wired registration and port activation
- [Register a Device for Main Campus Network Access](https://med.unc.edu/it/guide/network-connections/register-a-device-for-main-campus-network-access), UNC School of Medicine IT: registration form steps
- [2026-27 network notice](https://itsstatus.unc.edu/incidents/gldf2wglwgn9), UNC ITS status page: network names and 2026 dates. Its title says "UNC-Guest-PSK", but the text is about `26-27-UNC-PSK`.
- [Onyen Policy](https://policies.unc.edu/TDClient/2833/Portal/KB/ArticleDet?ID=131255), UNC policies: one person per Onyen, no sharing, end dates

**Seen only as search excerpts, because the site refused automated access. Open these in a browser to confirm them.**

- [Guest Wi-Fi networks to limit access](https://its.unc.edu/2024/05/14/guest-wi-fi-networks-to-limit-access/), UNC ITS, May 2024: yearly password change and re-registration
- [New year, new semester, new tech?](https://its.unc.edu/2025/01/02/new-year-new-tech/), UNC ITS, January 2025: password changes right before the fall semester

**Not read, because it requires a UNC login**

- [Current UNC-PSK Wi-Fi Password](https://tdx.unc.edu/TDClient/33/Portal/KB/ArticleDet?ID=41), UNC ITS
