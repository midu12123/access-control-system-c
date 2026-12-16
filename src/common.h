#ifndef COMMON_H
#define COMMON_H

#include <time.h> // Extremamente importante para a struct timespec!
#include <sys/un.h>

/* --- CONSTANTES DO PROFESSOR --- */
#define NDIG 4          /* número de digitos do código de acesso */
#define CODX "9999"     /* código especial de acesso */
#define MAXN 40         /* dimensão máxima do nome do utilizador */
#define CMAX 5          /* dimensão da cache de utilizadores */
#define UMAX 20         /* número máximo de utilizadores */
#define FUTI "USERS.DAT"    /* ficheiro relativo aos utilizadores */
#define NREG 150        /* número máximo de registos no ficheiro */
#define FLOG "ACESSOS.LOG"  /* ficheiro com histórico dos acessos */
#define SERVS "/tmp/SERV"   /* nome do servidor (socket) */
#define SERVQ "/SERV"       /* nome do servidor (queue) */
#define NPOR 3          /* número de portas a controlar (1,2,3,...) */
#define TMAX 5          /* tempo (segundos) para fecho automático porta */
#define CTLP1 "/CTLP1"  /* nome do controlador da porta 1 (queue) */
#define CTLP2 "/CTLP2"  /* nome do controlador da porta 2 (queue) */
#define CTLP3 "/CTLP3"  /* nome do controlador da porta 3 (queue) */

/* --- ESTRUTURAS DO PROFESSOR --- */
typedef struct uti_s {          /* estrutura de um registo utilizador */
  int num;                      /* número do utilizador */
  char nome[MAXN];              /* nome do utilizador */
  char codigo[NDIG+1];          /* código de acesso do utilizador */
  unsigned char port[NPOR];     /* portas acessíveis ao utilizador: 1-acesso 0-não */
} uti_t;

typedef struct reg_s {          /* estrutura de um registo histórico */
  struct timespec t;            /* estampilha temporal */
  char p;                       /* identificador da porta: 1,2,3 */
  char id[NDIG+1];              /* código do utilizador */
} reg_t;


/* --- ESTRUTURAS AUXILIARES PARA AS COMUNICAÇÕES (Nossas) --- */

/* Mensagens trocadas entre controladores e servidor pela queue global/locais. */
/* Tipos de mensagem para queues POSIX (SCActl <-> SCAser) */
#define FILA_TIPO_VALIDAR_REQ   1
#define FILA_TIPO_REGISTO_ASYNC 2
#define FILA_TIPO_CTRL_CMD      3
#define FILA_TIPO_CTRL_RESP     4

/* Comandos de controlo servidor -> controlador */
#define CTRL_CMD_CEP  1
#define CTRL_CMD_MEP  2
#define CTRL_CMD_ACP  3
#define CTRL_CMD_TCTL 4

/* Estrutura para as Message Queues POSIX (SCActl <-> SCAser) */
typedef struct {
    int tipo_pedido;        /* 1=Validar, 2=RegistoAssincrono, 3=ComandoServidor */
    char porta_origem;      /* 1, 2 ou 3 */
    char codigo_teste[NDIG+1];
    reg_t registo;          /* O registo completo do histórico a guardar */
    int resposta_valida;    /* Resposta do servidor: 1=Sim, 0=Não */
  int cmd_id;             /* CTRL_CMD_* para pedidos/resp de controlo */
  char estado;            /* N/A/F para estado da porta */
} MensagemFila;

/* Pedido/resposta entre gestor e servidor por socket UNIX datagrama. */
/* Estrutura para os Sockets UNIX Datagrama (SCAges <-> SCAser) */
typedef struct {
    char comando[10];
    int n_utilizador;
    char p_porta;
    char nome[MAXN];
    char codigo[NDIG+1];
    char portas_str[20];    /* string aux para ler "1 2 3" antes de converter para array */
  char t1[20];            /* dd/mm/aaaa hh:mm:ss */
  char t2[20];            /* dd/mm/aaaa hh:mm:ss */
    int status;             /* 0 = Sucesso, <0 = Erro */
    char resposta[512];     /* Mensagem de resposta para imprimir no gestor */
} MensagemUDP;

/* Estado partilhado do socket cliente SCAges */
extern int gestor_sock_fd;
extern struct sockaddr_un servidor_addr;

/* Ciclo de vida do socket do gestor */
int gestor_socket_init(void);
void gestor_socket_close(void);

/* Comandos da consola */
void cmd_sair(int argc, char **argv);
void cmd_test(int argc, char **argv);
void cmd_nuti(int argc, char **argv);
void cmd_luti(int argc, char **argv);
void cmd_euti(int argc, char **argv);
void cmd_mcu(int argc, char **argv);
void cmd_apu(int argc, char **argv);
void cmd_rpu(int argc, char **argv);
void cmd_lapu(int argc, char **argv);
void cmd_tser(int argc, char **argv);
void cmd_cep(int argc, char **argv);
void cmd_mep(int argc, char **argv);
void cmd_acp(int argc, char **argv);
void cmd_tctl(int argc, char **argv);

#endif
