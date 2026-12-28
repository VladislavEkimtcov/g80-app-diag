# The head unit's Bluetooth module as a serial port

Status: read from the factory library and the module's firmware. **Not yet tried on a car.** Tested against `tests/fake_module.py`.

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

Two readers on one line steal from each other, so the engine stops the phone app (SIGSTOP) while it uses the line and wakes it
(SIGCONT) after. Pausing only its reading thread is no good: the app then finds the module silent and resets it.

A paused app that never wakes would cost the owner the phone until the next start, so there are four ways back: the engine gives
the line back when Diagnostics leaves the screen, on a call (`+RING`, `+CIEV`), when the link is lost, and when nobody does anything
(90 s in a list, 10 min connected); and a guardian process wakes the phone app when the engine dies or is silent for 20 s.
`tests/test_bt.py` kills and stops the processes to check this.

Open questions for the car: does the module accept a serial link beside a connected phone; does any other factory program wait for the
phone app while it is paused; how fast is the link.

Only the dongle's own place (P<p>) is ever connected, disconnected or deleted. The log leaves out the names and addresses of others.
