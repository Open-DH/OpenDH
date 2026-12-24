# Messages

Decoded on one 2015 Genesis Premium. CAN frames are on `can0`, eight bytes, hex. All were seen drawn on
the cluster and HUD, or sent by the factory navigation itself.

| Message | Carries | Layout |
|---|---|---|
| CAN `115` | turn picture and distance | byte 0 picture, 3 angle in 7.5-degree steps, 4-5 whole distance, 6 high nibble unit (2 miles, 3 feet), 7 high nibble bar 0-10, low nibble tenths |
| CAN `123` | countdown bar | `000000C0FFFF0F` + percent of the last 0.3 mile, `FF` for none |
| CAN `506` | trip page | unit and tenths, arrival hour, minute, bearing, whole distance (2 bytes), `05`, `00` |
| D-Bus `LgeDBus_CANTPSendMsg` | road name | `04 9B len F0` + UTF-16LE, at most 32 characters |
| same | destination | `04 9B len F4 00` + UTF-16LE, at most 32 characters |

"Nothing to show": `115` with byte 0 = `08`, `09` or `0A`; `123` = `000000C0FFFF0F64`; `506` starting
`FFFFFF`; road name `04 9B 03 F0 00 00`; destination `04 9B 04 F4 00 00 00`. AppNavi repeats these while
it is idle, which caused the blinking.

## Maneuvers

The table is `MANEUVERS` in [adapter_model.py](model/adapter_model.py): CarPlay's maneuver type, the picture beyond 0.3 mile,
then the picture and angle within it. A type that is not in the table draws no arrow. [CODES.md](CODES.md) lists
what every other code drew.

## Rounding

Feet up to 288 m (tens below 50 ft, then fifties), then tenths of a mile, whole miles from 100 miles.

## Safety rails

- A guard before every write accepts only these three IDs, the picture and angle pairs in the table, and the
  two text messages. There is no path to any other vehicle command.
- At most 10 CAN frames and 2 text messages a second; clears are exempt.
- The adapter is silent while the factory navigation guides, and for 5 seconds after any guidance frame.
- A marker file tells the next frontend start that something was left on the display; it clears first.
- The shim changes only "nothing to show" messages, only in AppNavi, only while the state file names a living
  frontend process with a heartbeat under 3 seconds old. Everything else passes through.
