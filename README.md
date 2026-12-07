# ps5-powerctl

A small payload for a jailbroken PS5 that restarts the console or puts it into rest mode from a web page or an HTTP
API on the LAN. Once launched it stays running and listens on port **18990**.

| Request | Result |
|---|---|
| `GET /` | Web page with **Restart** and **Rest mode** buttons (each asks to confirm) |
| `GET /api/status` | `{"ok":true,"actions":["reboot","rest"]}` |
| `POST /api/reboot` | `{"ok":true,"action":"reboot"}`, then restarts 0.5 s later |
| `POST /api/rest` | `{"ok":true,"action":"rest"}`, then enters rest mode 0.5 s later |
| `POST /api/stop` | Stops powerctl |
| `GET` on an action path | `405 use POST`, so a link preview cannot trigger it |

The actions call `sceSystemStateMgrReboot()` and `sceSystemStateMgrEnterStandby()` from libSceSystemService, the
same orderly paths the console's own power menu uses. If a call fails, a notification shows its return code.

## Build

Needs the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk).

```
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make
```

## Run

Copy `powerctl.elf` to the console and launch it with your ELF loader. Then open `http://<console-ip>:18990/`, or:

```
curl http://<console-ip>:18990/api/status
curl -X POST http://<console-ip>:18990/api/rest
curl -X POST http://<console-ip>:18990/api/reboot
```

A second launch while one is running shows "powerctl: already running" (a lock file in `/data/powerctl/`).

## Rest mode and waking up

- To wake the console over the network afterwards (for example with Remote Play), turn on **Settings → System →
  Power Saving → Features Available in Rest Mode → Stay Connected to the Internet** and **Enable Turning On PS5 from
  Network**. Without them the console leaves the network in rest mode.
- powerctl survives rest mode: when the console wakes, it rebuilds its listening socket and answers again within
  seconds. It does not survive a restart; launch it again after the jailbreak.
- After a restart the console is no longer jailbroken.

Tested on firmware 12.70: rest, wake over Remote Play and restart, three times each.

## Security

There is no authentication and CORS is open: anyone on the same network can restart the console. Do not expose the
port beyond a network you trust.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE).
