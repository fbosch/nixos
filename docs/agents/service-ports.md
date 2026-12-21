# Service ports

This page lists the ports declared by `services.exposedPorts` on `rvn-srv`.
A listed port is not necessarily reachable from the LAN.

## Port map

<!-- BEGIN GENERATED SERVICE PORTS -->

| Service                     | Ports                          |
| --------------------------- | ------------------------------ |
| `atticd`                    | `8081/tcp`                     |
| `atuin`                     | `8086/tcp`                     |
| `dozzle`                    | `8090/tcp`                     |
| `flaresolverr-container`    | `8191/tcp`                     |
| `freshrss`                  | `8084/tcp`                     |
| `glance-container`          | `8080/tcp`, `8083/tcp`         |
| `glance-shared-todo`        | `8091/tcp`, `8092/tcp`         |
| `glances`                   | `61208/tcp`                    |
| `gluetun-container`         | `8000/tcp`, `8889/tcp`         |
| `helium-services-container` | `8100/tcp`                     |
| `home-assistant`            | `8123/tcp`                     |
| `linkwarden-container`      | `3100/tcp`                     |
| `onwatch-container`         | `9211/tcp`                     |
| `pihole-container`          | `53/tcp`, `8082/tcp`, `53/udp` |
| `plex-nginx`                | `32402/tcp`                    |
| `plex-prefetch`             | `32403/tcp`                    |
| `priceghost-container`      | `8089/tcp`                     |
| `prowlarr`                  | `9696/tcp`                     |
| `rdtclient`                 | `6500/tcp`                     |
| `rsshub-container`          | `1200/tcp`                     |
| `speedtest-tracker`         | `8085/tcp`                     |
| `tailscale-relay`           | `40000/udp`                    |
| `termix-container`          | `7310/tcp`                     |
| `tinyproxy`                 | `8888/tcp`                     |
| `uptime-kuma`               | `3001/tcp`                     |

<!-- END GENERATED SERVICE PORTS -->

## Routing notes

- Glance uses nginx for the LAN UI and API on port 8080. The Glance backend listens on loopback on port 8083.
- Glance Shared Todo uses port 8091 for its loopback API and port 8092 for its LAN MCP endpoint.
- Plex uses nginx on port 32402. The authenticated Plex prefetch webhook listens on loopback on port 32403.

## Update workflow

1. Search `modules/**/*.nix` for conflicts before assigning a new port.
2. Update `services.exposedPorts` and the firewall rule in the owning service module as needed.
3. Run `just update-service-ports` to regenerate the table.
4. Run `just check-service-ports` to check the result.
