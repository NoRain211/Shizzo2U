# Security

## Reporting a vulnerability

Report it privately through
[GitHub security advisories](https://github.com/NoRain211/Shizzo2U/security/advisories/new),
not in a public issue or on Discord. Say which version, what an attacker can do
and how to reproduce it. Never include game files, `live-identity.bin`, or
other people's IP addresses or account details.

Fixes go into the latest release only. There is no bounty and no promised
response time.

In scope: the runner's handling of network data, the matchmaker, the updater,
and the disc and mod importers. Test against your own matchmaker
(`python tools/matchmaker.py --address 127.0.0.1`, then set
`RECOMP_LIVE_SERVER=127.0.0.1:47700` for the runner), not the project's server
or other players.

## Online accounts and IP addresses

- `live-identity.bin` is the account. Anyone who reads it can log on as you, so
  never share or attach it.
- Nothing is sent until the game's first Live request. A logon sends your IP
  address and port, account ID, build digest and profile name.
- Peer-to-peer play shows your IP address to players who join you or ask the
  server to connect to you, as on the Xbox. A matchmaker run with
  `--relay-only` hides addresses between players.
- The matchmaker program keeps accounts, friends, invites, mutes, feedback and
  stats. It does not write client IP addresses to its store or its logs
  ([what it stores](docs/matchmaking.md#what-live-stores)).
