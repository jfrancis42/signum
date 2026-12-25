Signum comms for Windows
========================

This package is signum-comms: Signum's network (chat, file sync, bundles, mail, forms, the scheduler) over the
transports that need no modem of ours: the internet (encrypted TCP), AX.25 through Dire Wolf, and an external VARA
modem. It has NO HF MODEMS: no PACTOR, no GQTor, no sound card. For the modems use Linux (signum-all or signum-modem).

Why no modem on Windows: PACTOR-1/2/3 run a fixed ARQ cycle whose timing and audio turnaround ordinary Windows does not
guarantee, so a Windows PACTOR modem that stays reliably compatible with real SCS modems is very unlikely ever to exist.
GQTor sets its own, more forgiving timing, so a Windows GQTor modem is plausible some day.

Status: built and smoke-tested on a Windows machine by the project's release workflow (it starts the program, reads
its hello over the WebSocket, and syncs files between two copies over TCP). It has not yet been tried by a person on a
Windows desktop: please report what you find.

Needs Windows 10 version 1903 (May 2019) or later, 64-bit.

Start
-----
1. Edit start-signum-comms.bat: put your call sign after --call.
2. Double-click it. Your browser opens the GUI at http://127.0.0.1:8770/ .
   (Windows Defender Firewall asks once whether signum-comms may listen: allow it on private networks to let other
   stations call you over the internet; refuse it if you only call out.)

Where things are
----------------
  settings, keys, address book   %APPDATA%\signum            (signum.conf, keys\, address-book)
  state (chat, sync, schedules)  %LOCALAPPDATA%\signum
  the synced folder              the --sync-dir you give (the .bat uses %USERPROFILE%\Signum-sync)
Two copies running on one computer each need their own --state-dir, --key-dir, --sync-dir and --ws port.

File names in the synced folder
-------------------------------
The other stations see real names; Windows cannot hold some of them, so on this disk:
  * the characters  < > : " / \ | ? *  and control characters are written as %XX (the byte in hex), and '%' itself as
    %25; a name ending in a dot or a space has it written the same way; CON, PRN, AUX, NUL, COM1-9 and LPT1-9 (with
    any extension) get their first letter written that way too. Signum turns them back when it reads the folder, so
    "what: is this?.txt" on a Linux station is "what%3A is this%3F.txt" here, and the other way round.
  * two names that differ only in upper/lower case (README.txt and readme.txt) are one name to Windows: the second is
    kept as "readme (2).txt" here, still README.txt for everyone else; Signum remembers that in
    <the folder's parent>\.hf-sync\winnames, and says so in the sync log and the GUI every time.
  * a file another program has open cannot be replaced or deleted: Signum says so and tries again at the next sync.
  * paths longer than 260 characters work.

What does not work here
-----------------------
No HF modems; no rig set-up from the GUI (the IC-7300 pages) and no serial PTT (a rigctld you run yourself, for the
scheduler's --sched-rig HOST:PORT, still works); no software updates over the mesh (off in every build); no photo
re-sizing for radio (the optional image libraries are not in this build).

Licence: GPL-3.0-or-later (COPYING).
