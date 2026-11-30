# atomvm_mdns

> [!WARNING]
> **AI-generated code.** This repository was written by an AI coding assistant (Claude, Anthropic) under
> human direction, for a personal project. It was tested on one board (ESP32-S3, AtomVM v0.6.6, ESP-IDF
> v5.4.1), but has not been reviewed line by line by a human. Read the code before relying on it,
> especially the C NIFs, and report issues.

mDNS / DNS-SD (Zeroconf, Bonjour) for [AtomVM](https://github.com/atomvm/AtomVM) on ESP32, as an
external ESP-IDF component: no change to AtomVM itself.

The device answers for `<hostname>.local` and announces services (`_http._tcp`, ...) on the local
network, so that browsers, `avahi-browse`, `dns-sd` or Home Assistant find it without knowing its IP
address. It can also resolve other `.local` hosts and browse services. The component wraps
[espressif/mdns](https://components.espressif.com/components/espressif/mdns) in NIFs of an `mdns`
Erlang module.

Tested with AtomVM v0.6.6, ESP-IDF v5.4.1, ESP32-S3 (Arduino Nano ESP32), espressif/mdns 1.15.1.

## API

All functions are NIFs. Strings are binaries or charlists. Errors are `{error, Atom}`: `not_started`
(call `start` first), `einval` (for instance an instance of a service that is already announced), `enomem`,
`not_found` (no answer before the timeout), `failed`. Arguments of the wrong type raise `badarg`.

| Function | Result |
|---|---|
| `mdns:start(Hostname)` | `ok`: starts the responder (if it is not running yet) and answers for `Hostname.local`; the default service instance name is `Hostname`. Calling it again changes the names. |
| `mdns:start(Hostname, InstanceName)` | same, with a human readable default instance name |
| `mdns:add_service(Instance, Type, Proto, Port, TxtMap)` | `ok`: announces a service, e.g. `(<<"Fan">>, <<"_http">>, <<"_tcp">>, 80, #{<<"path">> => <<"/">>})`. `Instance` may be `undefined` (default instance name). |
| `mdns:remove_service(Type, Proto)` | `ok`: withdraws the service |
| `mdns:stop()` | `ok`: removes every service and stops the responder |
| `mdns:query_host(Name)`, `mdns:query_host(Name, TimeoutMs)` | `{ok, {A, B, C, D}}`: IPv4 address of `Name` or `Name.local` (default timeout 2000 ms) |
| `mdns:browse(Type, Proto, TimeoutMs)` | `{ok, [#{instance, hostname, port, addresses, txt}]}`: services found during `TimeoutMs` |

`browse/3` returns maps with `instance` and `hostname` (binaries, or `undefined`), `port`, `addresses`
(list of `{A, B, C, D}` or 8-tuples for IPv6) and `txt` (`#{binary() => binary()}`). A device can appear
once per IP version. At most 32 answers.

`query_host` and `browse` **block the calling scheduler** until they return (timeouts are capped at
30 s): call them from a process that can wait, and keep the timeouts short. The responder itself runs in
the mDNS task of ESP-IDF and costs nothing to the schedulers.

```erlang
{ok, _} = network:wait_for_sta([{ssid, "..."}, {psk, "..."}], 30000),
ok = mdns:start(<<"fan">>, <<"Living room fan">>),
ok = mdns:add_service(undefined, <<"_http">>, <<"_tcp">>, 80, #{<<"path">> => <<"/">>}),
{ok, {192, 168, 1, 20}} = mdns:query_host(<<"printer.local">>),
{ok, Services} = mdns:browse(<<"_http">>, <<"_tcp">>, 3000).
```

```elixir
:ok = :mdns.start("fan")
:ok = :mdns.add_service("Fan", "_http", "_tcp", 80, %{"path" => "/"})
```

### Network changes

Call `start` once the network driver is started, preferably after the station got its IP address. With
the default `CONFIG_MDNS_PREDEF_NETIF_STA=y`, espressif/mdns listens to the Wi-Fi and IP events of the
default station interface (the one AtomVM's `network` module creates): after a disconnection and a new
IP address, it probes and announces the host name and the services again, without any call from
Erlang.

## Building AtomVM with the component

1. Build AtomVM's ESP-IDF project (`src/platforms/esp32`) with the component directory in
   `EXTRA_COMPONENT_DIRS` (absolute path; a `;` separated list if you use several components). The
   ESP-IDF component manager downloads espressif/mdns (pinned in `idf_component.yml`) into
   `managed_components/`.

   ```sh
   cd AtomVM/src/platforms/esp32
   C=/path/to/atomvm_mdns
   idf.py -D EXTRA_COMPONENT_DIRS="$C" \
          -D CMAKE_PROJECT_INCLUDE=$C/cmake/dependencies_lock_in_build.cmake \
          -D SDKCONFIG_DEFAULTS="sdkconfig.release-defaults" \
          set-target esp32s3
   idf.py build
   ```

   `CMAKE_PROJECT_INCLUDE` is optional: it moves the component manager's `dependencies.lock` from the
   AtomVM source tree to the build directory, so that an AtomVM checkout (a git submodule, say) stays
   unmodified. To keep the build directory and `sdkconfig` out of the tree as well, add
   `-B <build dir> -D SDKCONFIG=<build dir>/sdkconfig`.

   Check in the build output: `Component idf::atomvm_mdns will be linked with -Wl,--whole-archive`.
   The component adds about 48 KB to the VM.

2. Add `src/mdns.erl` to your application (it documents the API and lets the compiler resolve the calls;
   on the device the calls are bound to the NIFs when the calling module is loaded). With Mix:
   `erlc_paths: ["path/to/atomvm_mdns/src"]`; with rebar3: `src_dirs` or `extra_src_dirs`.

On an image without the component, calls raise `undef`: catch it if the application must also run there.

## Notes

- `CONFIG_MDNS_*` options (maximum number of services: 10 by default, task priority and stack, memory
  in PSRAM or internal RAM, predefined interfaces) are set in sdkconfig like any ESP-IDF option.
- Host and service names are not checked for conflicts by this component; espressif/mdns renames the
  host (`name-2`) if another device already answers for it.

## License

Apache-2.0 OR LGPL-2.1-or-later, like AtomVM: see [LICENSE](LICENSE) and [`LICENSES/`](LICENSES/).

## Development

[`just`](https://github.com/casey/just) recipes (`just --list`):

| Recipe | What it does |
|---|---|
| `just check` | compiles `src/*.erl` with `erlc` (syntax and warnings, OTP 27) |
| `just fmt-check` | checks the C code with `clang-format`, if installed |
| `ATOMVM_DIR=<AtomVM checkout> IDF_PATH=<ESP-IDF v5.4> just atomvm-image` | builds the AtomVM ESP32 firmware with this component (`EXTRA_COMPONENT_DIRS`), out of tree in `build/` |
| `just clean` | removes `build/` |

The component cannot be built alone: it is an ESP-IDF component of the AtomVM ESP32 project.
