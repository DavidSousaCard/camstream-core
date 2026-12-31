# CamStream Core

Biblioteca estática C++17 **MIT** com o protocolo CamStream Link,
compartilhada pelo plugin do OBS (`camstream-link`, GPL) e pelo
CamStream Bridge. Sem GUI, sem OBS/libobs, sem Qt, sem FFmpeg —
só sockets e a biblioteca padrão.

## Fronteira de licença

- Este repositório: **MIT** (ver `LICENSE`). Código autoral do
  projeto CamStream, extraído do plugin na Etapa 1 (2026-12-29)
  com autorização do autor e relicenciado explicitamente.
- Nenhum código do OBS/libobs entra aqui. O plugin GPL consome
  este core MIT (compatível nessa direção); o Bridge consome o
  mesmo core sem herdar GPL.

## Módulos

| Header | O que é |
|---|---|
| `camstream/protocol.hpp` | Framing CSLK (20 bytes LE), limites de payload por tipo, `HELLO` com capacidades (incl. `pin` LAN opcional) |
| `camstream/discovery.hpp` | Descoberta UDP 47810 + expiração + dispositivo manual IP:porta |
| `camstream/link-connection.hpp` | TCP 47812: keepalive PING/PONG, reconexão, TALLY, CONFIG, STATUS e callback `onAuthRejected` |
| `camstream/status.hpp` | Parser `MSG_STATUS 0x33` + JSONs exatos de `MSG_CONFIG 0x32` |
| `camstream/usb-discovery.hpp` | Celulares via cabo USB/ADB local (forward automático) |
| `camstream/clock.hpp` | Offset/skew celular↔PC por amostras PING/PONG |
| `camstream/delay-policy.hpp` | Tabela graduada anti-bufferbloat (função pura) |

Direções do protocolo: `TALLY` e `MSG_CONFIG 0x32` são
PC → celular; `MSG_STATUS 0x33` é celular → PC.

## O que muda no fio vs. API interna

**No fio: nada, por padrão.** Os defaults de
`LinkConnection::Options` reproduzem o plugin v1.2.1 byte a byte
(HELLO idêntico, `SO_RCVBUF` 1 MiB, morte só após 10 s sem pong,
backoff 1/2/5 s). Há teste garantindo o HELLO default idêntico.

Opt-in do Bridge (não usado pelo plugin): campos aditivos no
HELLO (`max_width`, `max_height`, `stream_epoch`, `pin` para
pareamento LAN opcional — apps antigos ignoram chaves
desconhecidas), `SO_RCVBUF` 128–256 KiB, timeout de 2 s sem
bytes, backoff 1/2/3 s, tabela graduada de atraso (drop-to-IDR,
KEYFRAME_REQUEST máx. 1/s, reconexão com RST `SO_LINGER=0`),
callback `onPlaceholder` e callback `onAuthRejected` (disparado
ao receber `BYE` com `invalid_pin`).

## Build e testes

```sh
cmake -S . -B build -DCAMSTREAM_CORE_BUILD_TESTS=ON
cmake --build build
./build/camstream-core-tests
```

Consumo por outro projeto:

```cmake
add_subdirectory(caminho/para/camstream-core)
target_link_libraries(meu-alvo PRIVATE camstream::core)
```
