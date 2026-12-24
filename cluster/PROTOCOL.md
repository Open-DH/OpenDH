# Messages

Decoded on one 2015 Genesis Premium. CAN frames are on `can0`, eight bytes, hex. All were seen drawn on
the cluster and HUD, or sent by the factory navigation itself.

| Message | Carries | Layout |
|---|---|---|
| CAN `115` | turn picture and distance | byte 0 picture, 3 angle in 7.5-degree steps, 4-5 whole distance, 6 high nibble unit (2 miles, 3 feet; [metric](#units) 0 metres, 1 km), 7 high nibble bar 0-10, low nibble tenths |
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

Miles: feet up to 288 m (tens below 50 ft, then fifties), then tenths of a mile, whole miles from 100 miles.

Metric: 5 m for 1-7 m, 10 m for 8-9 m, then down to tens of metres up to 299 m, the nearest
hundred metres up to 949 m, km with tenths (nearest 100 m) up to 99.9 km, whole km after that.

## Units

Miles and feet are the default. For a cluster set to km, put `km` in the file
`/home/meego/genesis_carplay/cluster_nav_units`, or start the frontend with `--cluster-units km`
(`--cluster-units mi` wins over the file). The frontend logs the units it uses when the adapter starts.

| | Miles (default) | Metric |
|---|---|---|
| `115` byte 6, high nibble | 3 feet, 2 miles | 0 metres, 1 km |
| `506` byte 0, high nibble | 2 miles, always with tenths | 0 metres, 1 km with tenths |
| Evidence | measured in the car (US) | inferred, not seen on a cluster |

The metric codes and rounding were read from the factory navigation of two regions (US and Middle
East) and the formatting code was run on a laptop: it matched [format_distance()](model/adapter_model.py)
for every metre from 0 to 300 km. The Middle East navigation always sends km and metres to the cluster;
the US one switches with its own units setting. The switch to the near picture (483 m) and the bar
keep their miles distances in metric. What the factory uses there is not known.

## Safety rails

- A guard before every write accepts only these three IDs, the picture and angle pairs in the table, and the
  two text messages. There is no path to any other vehicle command.
- At most 10 CAN frames and 2 text messages a second; clears are exempt.
- The adapter is silent while the factory navigation guides, and for 5 seconds after any guidance frame.
- A marker file tells the next frontend start that something was left on the display; it clears first.
- The shim changes only "nothing to show" messages, only in AppNavi, only while the state file names a living
  frontend process with a heartbeat under 3 seconds old. Everything else passes through.
