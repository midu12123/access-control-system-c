/***************************************************************************
| File: comando.c  -  Concretizacao de comandos (exemplo)
|
| Autor: Carlos Almeida (IST)
| Data:  Nov 2002
|
| Base fornecida pelo docente; os comandos de gestão do SCA (nuti, luti,
| euti, mcu, apu, rpu, lapu, tser, cep, mep, acp, tctl) foram implementados
| no âmbito do projeto.
***************************************************************************/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>

#include "common.h"

#define GESTOR_TIMEOUT_S 5

/* Envia um pedido ao servidor e espera pela respetiva resposta com timeout. */
static int enviar_pedido_ao_servidor(MensagemUDP *pedido)
{
  MensagemUDP resposta;
  fd_set rfds;
  struct timeval tv;
  ssize_t nbytes;

  if (gestor_sock_fd < 0) {
    printf("Erro: socket do gestor nao inicializado.\n");
    return -1;
  }

  nbytes = sendto(gestor_sock_fd,
                  pedido,
                  sizeof(*pedido),
                  0,
                  (const struct sockaddr *)&servidor_addr,
                  sizeof(servidor_addr));
  if (nbytes < 0) {
    perror("sendto");
    return -1;
  }

  FD_ZERO(&rfds);
  FD_SET(gestor_sock_fd, &rfds);
  tv.tv_sec = GESTOR_TIMEOUT_S;
  tv.tv_usec = 0;

  nbytes = select(gestor_sock_fd + 1, &rfds, NULL, NULL, &tv);
  if (nbytes == 0) {
    printf("Timeout: servidor nao respondeu em %d segundos.\n", GESTOR_TIMEOUT_S);
    return -1;
  }
  if (nbytes < 0) {
    perror("select");
    return -1;
  }

  nbytes = recvfrom(gestor_sock_fd, &resposta, sizeof(resposta), 0, NULL, NULL);
  if (nbytes < 0) {
    perror("recvfrom");
    return -1;
  }

  if (resposta.resposta[0] != '\0') {
    printf("%s\n", resposta.resposta);
  } else {
    printf("Resposta recebida. status=%d\n", resposta.status);
  }

  return resposta.status;
}

static void init_msg(MensagemUDP *m, const char *cmd)
{
  memset(m, 0, sizeof(*m));
  strncpy(m->comando, cmd, sizeof(m->comando) - 1);
  m->status = 0;
}

/* Junta portas escritas como argumentos separados, por exemplo "1 2 3". */
static void juntar_portas_args(MensagemUDP *m, int argc, char **argv, int start_idx)
{
  int i;
  size_t used = 0;

  for (i = start_idx; i < argc && used < sizeof(m->portas_str) - 1; i++) {
    int wrote;

    wrote = snprintf(m->portas_str + used,
                     sizeof(m->portas_str) - used,
                     "%s%s",
                     (used == 0 ? "" : " "),
                     argv[i]);
    if (wrote < 0) {
      break;
    }
    if ((size_t)wrote >= sizeof(m->portas_str) - used) {
      used = sizeof(m->portas_str) - 1;
      break;
    }
    used += (size_t)wrote;
  }
}

/*-------------------------------------------------------------------------+
| Function: cmd_sair - termina a aplicacao
+--------------------------------------------------------------------------*/ 
void cmd_sair (int argc, char **argv)
{
  (void)argc;
  (void)argv;
  gestor_socket_close();
  exit(0);
}

/*-------------------------------------------------------------------------+
| Function: cmd_test - apenas como exemplo
+--------------------------------------------------------------------------*/ 
void cmd_test (int argc, char** argv)
{
  int i;

  /* exemplo -- escreve argumentos */
  for (i=0; i<argc; i++)
    printf ("\nargv[%d] = %s", i, argv[i]);
}

void cmd_nuti(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 3) {
    printf("Uso: nuti n nome [codigo]\n");
    return;
  }
  init_msg(&m, "nuti");
  m.n_utilizador = atoi(argv[1]);
  strncpy(m.nome, argv[2], sizeof(m.nome) - 1);
  if (argc >= 4) strncpy(m.codigo, argv[3], sizeof(m.codigo) - 1);
  enviar_pedido_ao_servidor(&m);
}

void cmd_luti(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 2) {
    printf("Uso: luti n\n");
    return;
  }
  init_msg(&m, "luti");
  m.n_utilizador = atoi(argv[1]);
  enviar_pedido_ao_servidor(&m);
}

void cmd_euti(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 2) {
    printf("Uso: euti n\n");
    return;
  }
  init_msg(&m, "euti");
  m.n_utilizador = atoi(argv[1]);
  enviar_pedido_ao_servidor(&m);
}

void cmd_mcu(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 3) {
    printf("Uso: mcu n codigo\n");
    return;
  }
  init_msg(&m, "mcu");
  m.n_utilizador = atoi(argv[1]);
  strncpy(m.codigo, argv[2], sizeof(m.codigo) - 1);
  enviar_pedido_ao_servidor(&m);
}

void cmd_apu(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 3) {
    printf("Uso: apu n portas\n");
    return;
  }
  init_msg(&m, "apu");
  m.n_utilizador = atoi(argv[1]);
  juntar_portas_args(&m, argc, argv, 2);
  enviar_pedido_ao_servidor(&m);
}

void cmd_rpu(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 3) {
    printf("Uso: rpu n portas\n");
    return;
  }
  init_msg(&m, "rpu");
  m.n_utilizador = atoi(argv[1]);
  juntar_portas_args(&m, argc, argv, 2);
  enviar_pedido_ao_servidor(&m);
}

void cmd_lapu(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 3) {
    printf("Uso: lapu p n [t1 [t2]]\n");
    return;
  }
  init_msg(&m, "lapu");
  m.p_porta = (char)atoi(argv[1]);
  m.n_utilizador = atoi(argv[2]);

  /* t1 e t2 sao recebidos como data e hora em argumentos separados. */
  if (argc == 4) {
    strncpy(m.t1, argv[3], sizeof(m.t1) - 1);
  } else if (argc >= 5) {
    snprintf(m.t1, sizeof(m.t1), "%s %s", argv[3], argv[4]);
  }

  if (argc == 6) {
    strncpy(m.t2, argv[5], sizeof(m.t2) - 1);
  } else if (argc >= 7) {
    snprintf(m.t2, sizeof(m.t2), "%s %s", argv[5], argv[6]);
  }

  enviar_pedido_ao_servidor(&m);
}

void cmd_tser(int argc, char **argv)
{
  MensagemUDP m;
  (void)argc;
  (void)argv;
  init_msg(&m, "tser");
  enviar_pedido_ao_servidor(&m);
}

void cmd_cep(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 2) {
    printf("Uso: cep p\n");
    return;
  }
  init_msg(&m, "cep");
  m.p_porta = (char)atoi(argv[1]);
  enviar_pedido_ao_servidor(&m);
}

void cmd_mep(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 3) {
    printf("Uso: mep p e\n");
    return;
  }
  init_msg(&m, "mep");
  m.p_porta = (char)atoi(argv[1]);
  strncpy(m.nome, argv[2], sizeof(m.nome) - 1);
  enviar_pedido_ao_servidor(&m);
}

void cmd_acp(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 2) {
    printf("Uso: acp p\n");
    return;
  }
  init_msg(&m, "acp");
  m.p_porta = (char)atoi(argv[1]);
  enviar_pedido_ao_servidor(&m);
}

void cmd_tctl(int argc, char **argv)
{
  MensagemUDP m;
  if (argc < 2) {
    printf("Uso: tctl p\n");
    return;
  }
  init_msg(&m, "tctl");
  m.p_porta = (char)atoi(argv[1]);
  enviar_pedido_ao_servidor(&m);
}
