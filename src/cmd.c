#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "common.h"

extern void monitor(void);

/* Socket local temporario do gestor e endereco conhecido do servidor. */
int gestor_sock_fd = -1;
struct sockaddr_un gestor_addr;
struct sockaddr_un servidor_addr;

static void gestor_socket_cleanup_atexit(void)
{
  if (gestor_sock_fd >= 0) {
    close(gestor_sock_fd);
    gestor_sock_fd = -1;
  }

  if (gestor_addr.sun_path[0] != '\0') {
    unlink(gestor_addr.sun_path);
  }
}

int gestor_socket_init(void)
{
  /* O gestor comunica com o servidor por socket UNIX datagrama. */
  gestor_sock_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (gestor_sock_fd < 0) {
    perror("socket");
    return -1;
  }

  memset(&gestor_addr, 0, sizeof(gestor_addr));
  gestor_addr.sun_family = AF_UNIX;
  snprintf(gestor_addr.sun_path, sizeof(gestor_addr.sun_path), "/tmp/SCAges_%ld", (long)getpid());

  unlink(gestor_addr.sun_path);
  if (bind(gestor_sock_fd, (struct sockaddr *)&gestor_addr, sizeof(gestor_addr)) < 0) {
    perror("bind");
    close(gestor_sock_fd);
    gestor_sock_fd = -1;
    return -1;
  }

  memset(&servidor_addr, 0, sizeof(servidor_addr));
  servidor_addr.sun_family = AF_UNIX;
  strncpy(servidor_addr.sun_path, SERVS, sizeof(servidor_addr.sun_path) - 1);

  if (atexit(gestor_socket_cleanup_atexit) != 0) {
    perror("atexit");
    gestor_socket_cleanup_atexit();
    return -1;
  }

  return 0;
}

void gestor_socket_close(void)
{
  gestor_socket_cleanup_atexit();
}

int main(void)
{
  /* Inicializa a comunicacao e entra no monitor de comandos. */
  if (gestor_socket_init() < 0) {
    fprintf(stderr, "Erro: nao foi possivel inicializar socket do gestor.\n");
    return 1;
  }

  monitor();
  return 0;
}
