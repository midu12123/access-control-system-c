# Access Control System (SCA): systems programming in C

Project for the **Computational Systems Programming** course of the BSc in Electronics Engineering at Instituto Superior Técnico (IST), 2025/2026. Group project.

A system made of **several Linux processes** that controls access to doors with 4-digit codes. It combines inter-process communication (IPC), threads, synchronisation, signals and persistence in memory-mapped files. About 2,000 lines of C.

## Architecture

```mermaid
flowchart LR
    cmd["cmd<br/>(management console)"] -- "UNIX datagram socket" --> ser
    ser -- "reply" --> cmd
    ser["SCAser<br/>(central server)"] <-- "POSIX message queues" --> c1["SCActl door 1"]
    ser <-- "POSIX message queues" --> c2["SCActl door 2"]
    ser <-- "POSIX message queues" --> c3["SCActl door 3"]
    ser --- f[("USERS.DAT<br/>ACESSOS.LOG<br/>(mmap)")]
```

| Process | Role |
|---|---|
| **cmd** | Administration console: manages users and doors and queries the access history. Talks to the server over a **UNIX datagram socket**, with a timeout (`select`) so it does not block if the server fails. |
| **SCAser** | Central server with **two threads**: one serves the console and the other serves the controllers. Stores users and history in binary files **mapped into memory (`mmap`)**. |
| **SCActl** | One process per door. Reads codes from the terminal, validates them and reports accesses to the server. Uses **two threads**: one for the blocking keyboard read and one for messages from the server. Only one instance per door is allowed, enforced with a lock file. |

## Technical highlights

- **IPC:** UNIX datagram sockets (`AF_UNIX`, `SOCK_DGRAM`) between the console and the server, and **POSIX message queues** between the server and the controllers: one global queue for the server and one queue per controller.
- **Concurrency:** `pthread_mutex_t` protects the user table, the history and the door states. Waiting for remote replies uses `pthread_cond_timedwait`, with no busy waiting.
- **Local cache:** each controller keeps the last `CMAX` valid codes and only asks the server when a code is not in the cache.
- **Door modes:** Normal (opens with a valid code and closes automatically after `TMAX` seconds), Open, and Closed (only opens with the emergency code).
- **Persistence:** the history is a **circular buffer** of `NREG` records in a memory-mapped file, and survives server restarts.
- **Orderly shutdown:** via the `tser`/`tctl` commands or `SIGTERM` (with `sigaction`). Processes remove their sockets and queues and sync the mapped memory to disk before exiting.

## Build and run (Linux)

```
cd src
make all

./scaser          # terminal 1: server
./scactl 1        # terminal 2: controller for door 1
./cmd             # terminal 3: management console
```

Example in the console:

```
Cmd> nuti 1 Ana 1234
OK: utilizador 1 criado/atualizado
Cmd> apu 1 1
OK: portas adicionadas ao utilizador 1
Cmd> luti 1
U1 nome=Ana codigo=1234 portas=100
Cmd> lapu 1 1
ACESSOS: [p=1 id=1234 t=16/12/2026 11:40:49] [p=1 id=1234 t=16/12/2026 11:40:51]
```

In the controller's terminal, when a code is typed:

```
SCActl porta 1 ativo (N/A/F = N)
1234
ACESSO CONCEDIDO (porta 1, estado N)
0000
ACESSO NEGADO (porta 1, estado N)
```

*(The programs' messages are in Portuguese.)*

### Console commands

| Command | Description |
|---|---|
| `nuti <n> <name> [code]` | Create a user |
| `luti <n>` / `euti <n>` | List / delete a user |
| `mcu <n> <code>` | Change a user's code |
| `apu` / `rpu <n> <doors>` | Grant / revoke access to doors |
| `lapu <p> <n> [t1] [t2]` | List accesses, filtered by door, user and time interval |
| `cep <p>` / `mep <p> <N\|A\|F>` | Query / change a door's mode |
| `acp <p>` | Clear a door's cache |
| `tctl <p>` / `tser` | Stop a controller / the server |

## Credits

The base command interpreter (`monitor.c` and the structure of `comando.c`), the constants and the `uti_t` and `reg_t` structures were provided by the course lecturer. The rest of the system was developed by the group.
