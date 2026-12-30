# Network link to the head unit

The factory software can give the head unit a wired network address through a USB Ethernet
adapter. This is useful for development. It is not a way to install OpenDH, and it is not
needed to use it.

Change nothing while driving. This is for your own parked car.

## What it takes

| | |
|---|---|
| Adapter | A USB 2.0 Ethernet adapter with the MosChip **MCS7830** chip, USB ID `9710:7830`. Adapters that look the same often use another chip. The factory program looks for this one |
| Head unit address | `100.1.1.100`, set by the factory software |
| Computer address | `100.1.1.1`, netmask `255.255.255.0`, no gateway, set by you |
| Engineering setting | **U-Debug** enabled |

## Steps

1. Give the computer's wired port the address above.
2. Open Engineering mode (US-market head unit): press and hold **BlueLink + Menu + Track ▲**
   together for about two seconds. BlueLink is the **B** button under the large knob. Enter the
   PIN **0428** for full engineering mode, then tap **Auto Test**. Other markets may use other
   buttons; they have not been tried.
3. Next to **U-Debug**, press **ENABLE**.
4. Plug the adapter into the head unit's front USB port, or unplug it and plug it in again,
   and connect it to the computer with a network cable.
5. On the computer, `ping 100.1.1.100`.

U-Debug is checked when the adapter is plugged in, so enabling it with the adapter already
connected is not enough. The factory files we looked at already have it enabled.

## Auto Test Agent

The same screen has an **Auto Test Agent** switch. You do not need it for the network. It
starts a factory service on TCP port 5909 that runs commands from the other end of the link
**without any password**. Leave it off unless you need it, turn it off when you are done, and
do not connect that link to a network you do not control.

## If it does not work

- Check the adapter's USB ID on a computer (`lsusb`, or Device Manager on Windows).
- Check the computer's address and netmask, and the cable.
- Press **U-Debug: ENABLE** again, then plug the adapter in again.

## How this is known

| What | Source |
|---|---|
| The MCS7830 adapter, both addresses and the Auto Test Agent | Measured in one US car, 2015 Genesis 9.2-inch head unit |
| The buttons, the PIN and the way to Auto Test | Used on one US-market car |
| That the adapter chip and U-Debug decide whether the address is set | Read in the factory programs of US software. Not tried in a car with U-Debug disabled |
| Other regions, including the Middle East | **Not tried** |
