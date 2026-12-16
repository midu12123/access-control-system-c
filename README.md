# Sistema de Controlo de Acessos (SCA): programação de sistemas em C

Projeto da unidade curricular **Programação de Sistemas Computacionais** da Licenciatura em Engenharia Eletrónica (LEE) do Instituto Superior Técnico, em 2025/2026. Projeto de grupo.

É um sistema distribuído por **vários processos Linux** que controla o acesso a portas com códigos de 4 dígitos. Junta comunicação entre processos (IPC), threads, sincronização, sinais e persistência em ficheiros mapeados em memória. São cerca de 2000 linhas de C.

## Arquitetura

```mermaid
flowchart LR
    cmd["cmd<br/>(consola de gestão)"] -- "socket UNIX datagrama" --> ser
    ser -- "resposta" --> cmd
    ser["SCAser<br/>(servidor central)"] <-- "POSIX message queues" --> c1["SCActl porta 1"]
    ser <-- "POSIX message queues" --> c2["SCActl porta 2"]
    ser <-- "POSIX message queues" --> c3["SCActl porta 3"]
    ser --- f[("USERS.DAT<br/>ACESSOS.LOG<br/>(mmap)")]
```

| Processo | Papel |
|---|---|
| **cmd** | Consola de administração: gere utilizadores e portas e consulta o histórico. Comunica com o servidor por **socket UNIX datagrama**, com tempo limite (`select`) para não bloquear se o servidor falhar. |
| **SCAser** | Servidor central com **duas threads**: uma atende a consola e a outra atende os controladores. Guarda os utilizadores e o histórico em ficheiros binários **mapeados em memória (`mmap`)**. |
| **SCActl** | Um processo por porta. Lê códigos do terminal, valida-os e informa o servidor dos acessos. Usa **duas threads**: uma para a leitura bloqueante do teclado e outra para as mensagens do servidor. Só pode haver uma instância por porta, o que é garantido com um ficheiro de *lock*. |

## Pontos técnicos

- **IPC:** sockets UNIX datagrama (`AF_UNIX`, `SOCK_DGRAM`) entre a consola e o servidor, e **POSIX message queues** entre o servidor e os controladores: uma fila global para o servidor e uma fila por controlador.
- **Concorrência:** `pthread_mutex_t` protege a tabela de utilizadores, o histórico e o estado das portas. Quando é preciso esperar por respostas remotas usa-se `pthread_cond_timedwait`, sem espera ativa.
- **Cache local:** cada controlador guarda os últimos `CMAX` códigos válidos e só pergunta ao servidor quando o código não está na cache.
- **Modos de porta:** Normal (abre com um código válido e fecha sozinha ao fim de `TMAX` segundos), Aberto e Fechado (só abre com o código de emergência).
- **Persistência:** o histórico é um **buffer circular** de `NREG` registos num ficheiro mapeado com `mmap`, e sobrevive a reinícios do servidor.
- **Terminação ordenada:** pelos comandos `tser`/`tctl` ou por `SIGTERM` (com `sigaction`). Os processos removem os sockets e as filas e sincronizam a memória mapeada com o disco antes de sair.

## Compilar e correr (Linux)

```
cd src
make all

./scaser          # terminal 1: servidor
./scactl 1        # terminal 2: controlador da porta 1
./cmd             # terminal 3: consola de gestão
```

Exemplo na consola:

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

No terminal do controlador, quando se escreve um código:

```
SCActl porta 1 ativo (N/A/F = N)
1234
ACESSO CONCEDIDO (porta 1, estado N)
0000
ACESSO NEGADO (porta 1, estado N)
```

### Comandos da consola

| Comando | Descrição |
|---|---|
| `nuti <n> <nome> [cod]` | Criar um utilizador |
| `luti <n>` / `euti <n>` | Listar / eliminar um utilizador |
| `mcu <n> <codigo>` | Mudar o código de um utilizador |
| `apu` / `rpu <n> <portas>` | Dar / retirar acesso a portas |
| `lapu <p> <n> [t1] [t2]` | Listar acessos, filtrados por porta, utilizador e intervalo de tempo |
| `cep <p>` / `mep <p> <N\|A\|F>` | Consultar / mudar o estado de uma porta |
| `acp <p>` | Apagar a cache de uma porta |
| `tctl <p>` / `tser` | Terminar um controlador / o servidor |

## Créditos

O interpretador de comandos base (`monitor.c` e a estrutura de `comando.c`), as constantes e as estruturas `uti_t` e `reg_t` foram fornecidos pelo docente da cadeira. O resto do sistema foi desenvolvido pelo grupo.
