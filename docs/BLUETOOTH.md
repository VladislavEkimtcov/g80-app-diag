# The head unit's Bluetooth module as a serial port

Status: read from the factory library and the module's firmware. **Not yet tried on a car.** Tested against `tests/fake_module.py`, on
the Mac and in the emulator, where the unit's real phone app shares the line with the engine (`tests/emulator_e2e.sh`).

The module (LGIT, on `/dev/ttyPCH0`) takes AT commands. The factory phone app holds the line open and reads it. Answers are lines
`\r\n...\r\n`; every command ends with `OK` or `ERROR:n` (1004 busy, 5001 not connected).

| What | Command | Answers |
|---|---|---|
| search | `AT&BDI=1,<seconds, up to 600>,<devices, up to 30>`; `AT&BDI=0` stops | `&BDIN:I<n>,<len>,"<name>",<addr>,<class>` ... `&BDIN:END` |
| pair | `AT&PAIRQ=I<n>,<len>,"<pin>"` | `&PAIRR:0,R0,P<p>,<len>,"<name>"`, or `&PAIRR:1,R0` |
| asked for a PIN | `AT&PAIRP=R0,0,<len>,"<pin>"` | the question: `&PAIRP:R0,...` |
| asked to compare a code | `AT&SSPP=R0,1` | the question: `&SSPP:R0,<type>,<addr>,...` |
| paired devices | `AT&LPBD` | `&LPBD:P<p>,<len>,"<name>",<addr>,<class>,...`; places P0 to P4 |
| services of a device | `AT&SDP=P<p>` | `&SDP:P<p>,...,<bits>`; bit 32 = serial port |
| connect, disconnect | `AT&BSCQ=P<p>,0,32`; `AT&BSCQ=P<p>,1,32` | `&BSCR:P<p>,...` |
| send | `AT&SPTX=<len>,"<bytes>"` | `OK` |
| received | | `&SPRX:<len>,"<bytes>"`; count the bytes, they may hold quotes and CR |
| forget | `AT&DPA=P<p>` | `OK` |

## The phone app

Two readers on one line steal from each other, so the phone app is held still while the engine uses the line. Pausing only its
reading thread is no good: the app then finds the module silent and resets it.

**Do not wake it with SIGCONT.** `AppBtPhone` installs its crash handler for every signal except 9, 17 and 19, so SIGCONT ends it
too, and the car starts it again (measured in the emulator, 2026-12-28: a new process a few seconds after each pause). Instead a small
guardian process attaches to every thread with `ptrace` and detaches without a signal: the same process goes on as if nothing had been.
The app and the phone app are both user `meego`, so this is allowed.

A held app that is never let go would cost the owner the phone until the next start, so: the engine gives the line back when
Diagnostics leaves the screen, on a call (`+RING`, `+CIEV`), when the link is lost, and when nobody does anything (90 s in a list,
10 min connected); the guardian lets go when the engine dies or is silent for 20 s; and if the guardian itself is killed, the engine
wakes the phone app with SIGCONT when it finds it stopped, which costs a restart of it at worst. The tests kill each of these.

In the emulator there is no `/dev/ttyPCH0`, and the phone app ends at once without it. `fake_module.py unit`, started within 30 s of the
boot, puts a stand-in there and the phone app stays.

Open questions for the car: does the module accept a serial link beside a connected phone; does any other factory program wait for the
phone app while it is paused; how fast is the link.

Only the dongle's own place (P<p>) is ever connected, disconnected or deleted. The log leaves out the names and addresses of others.
