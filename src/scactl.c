#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <mqueue.h>
#include <time.h>
#include <sys/select.h>
#include <sys/file.h>

#include "common.h"

/* Estado principal do controlador de uma unica porta. */
static volatile sig_atomic_t running = 1;
static int porta_ctl = 0;
static char estado_porta = 'N';

static mqd_t mq_srv = (mqd_t)-1;
static mqd_t mq_ctl = (mqd_t)-1;
static int lock_fd = -1;

static pthread_t th_listener;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond_valid = PTHREAD_COND_INITIALIZER;

/* Dados usados na validacao remota e no fecho automatico em modo N. */
static int valid_pending = 0;
static int valid_result = 0;
static int porta_aberta_n = 0;
static time_t fecho_automatico = 0;

static char cache_codigos[CMAX][NDIG + 1];
static int cache_count = 0;
static int cache_next = 0;

static const char *ctl_queue_name(int porta)
{
  if (porta == 1) return CTLP1;
  if (porta == 2) return CTLP2;
  if (porta == 3) return CTLP3;
  return NULL;
}

static void on_sigterm(int sig)
{
  (void)sig;
  running = 0;
}

static void cache_clear(void)
{
  int i;
  for (i = 0; i < CMAX; i++) {
    memset(cache_codigos[i], 0, sizeof(cache_codigos[i]));
  }
  cache_count = 0;
  cache_next = 0;
}

static int cache_contains(const char *codigo)
{
  int i;
  for (i = 0; i < cache_count; i++) {
    if (strncmp(cache_codigos[i], codigo, NDIG) == 0) {
      return 1;
    }
  }
  return 0;
}

static void cache_add(const char *codigo)
{
  if (cache_contains(codigo)) {
    return;
  }

  strncpy(cache_codigos[cache_next], codigo, NDIG);
  cache_codigos[cache_next][NDIG] = '\0';

  if (cache_count < CMAX) {
    cache_count++;
  }
  cache_next = (cache_next + 1) % CMAX;
}

static int enviar_para_servidor(const MensagemFila *m)
{
  /* A queue do servidor e aberta sob demanda para suportar modo isolado. */
  if (mq_srv == (mqd_t)-1) {
    mq_srv = mq_open(SERVQ, O_WRONLY);
  }

  if (mq_srv == (mqd_t)-1) {
    return -1;
  }
  if (mq_send(mq_srv, (const char *)m, sizeof(*m), 0) < 0) {
    if (errno == EBADF || errno == EINVAL) {
      mq_close(mq_srv);
      mq_srv = (mqd_t)-1;
    }
    return -1;
  }
  return 0;
}

static void enviar_resposta_controle(int cmd_id, int status, char estado)
{
  MensagemFila m;
  memset(&m, 0, sizeof(m));
  m.tipo_pedido = FILA_TIPO_CTRL_RESP;
  m.porta_origem = (char)porta_ctl;
  m.cmd_id = cmd_id;
  m.resposta_valida = status;
  m.estado = estado;
  (void)enviar_para_servidor(&m);
}

static void processar_cmd_controle(const MensagemFila *m)
{
  pthread_mutex_lock(&lock);

  if (m->cmd_id == CTRL_CMD_CEP) {
    enviar_resposta_controle(m->cmd_id, 0, estado_porta);
  } else if (m->cmd_id == CTRL_CMD_MEP) {
    if (m->estado == 'N' || m->estado == 'A' || m->estado == 'F') {
      estado_porta = m->estado;
      enviar_resposta_controle(m->cmd_id, 0, estado_porta);
    } else {
      enviar_resposta_controle(m->cmd_id, -1, estado_porta);
    }
  } else if (m->cmd_id == CTRL_CMD_ACP) {
    cache_clear();
    enviar_resposta_controle(m->cmd_id, 0, estado_porta);
  } else if (m->cmd_id == CTRL_CMD_TCTL) {
    running = 0;
    enviar_resposta_controle(m->cmd_id, 0, estado_porta);
  } else {
    enviar_resposta_controle(m->cmd_id, -1, estado_porta);
  }

  pthread_mutex_unlock(&lock);
}

static void *thread_listener(void *arg)
{
  (void)arg;

  /* Thread secundaria: recebe respostas de validacao e comandos de controlo. */
  while (running) {
    MensagemFila m;
    ssize_t n = mq_receive(mq_ctl, (char *)&m, sizeof(m), NULL);

    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }

    if (m.tipo_pedido == FILA_TIPO_VALIDAR_REQ) {
      pthread_mutex_lock(&lock);
      valid_result = m.resposta_valida;
      valid_pending = 0;
      pthread_cond_signal(&cond_valid);
      pthread_mutex_unlock(&lock);
    } else if (m.tipo_pedido == FILA_TIPO_CTRL_CMD) {
      processar_cmd_controle(&m);
    }
  }

  return NULL;
}

static int pedir_validacao_servidor(const char *codigo)
{
  MensagemFila m;
  struct timespec ts;
  int rc;

  /* Em modo normal, um codigo fora da cache e validado pelo servidor. */
  pthread_mutex_lock(&lock);
  valid_pending = 1;
  valid_result = 0;

  memset(&m, 0, sizeof(m));
  m.tipo_pedido = FILA_TIPO_VALIDAR_REQ;
  m.porta_origem = (char)porta_ctl;
  strncpy(m.codigo_teste, codigo, NDIG);
  m.codigo_teste[NDIG] = '\0';

  if (enviar_para_servidor(&m) < 0) {
    valid_pending = 0;
    pthread_mutex_unlock(&lock);
    return 0;
  }

  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += 2;

  while (valid_pending) {
    rc = pthread_cond_timedwait(&cond_valid, &lock, &ts);
    if (rc == ETIMEDOUT) {
      valid_pending = 0;
      pthread_mutex_unlock(&lock);
      return 0;
    }
  }

  rc = valid_result;
  pthread_mutex_unlock(&lock);
  return rc;
}

static void enviar_registo_async(const char *codigo)
{
  MensagemFila m;
  memset(&m, 0, sizeof(m));

  m.tipo_pedido = FILA_TIPO_REGISTO_ASYNC;
  m.porta_origem = (char)porta_ctl;
  clock_gettime(CLOCK_REALTIME, &m.registo.t);
  m.registo.p = (char)porta_ctl;
  strncpy(m.registo.id, codigo, NDIG);
  m.registo.id[NDIG] = '\0';

  (void)enviar_para_servidor(&m);
}

static int init_queues(void)
{
  struct mq_attr attr;
  const char *qname;

  memset(&attr, 0, sizeof(attr));
  attr.mq_maxmsg = 10;
  attr.mq_msgsize = sizeof(MensagemFila);

  qname = ctl_queue_name(porta_ctl);
  if (qname == NULL) {
    return -1;
  }

  mq_unlink(qname);
  mq_ctl = mq_open(qname, O_CREAT | O_EXCL | O_RDWR, 0666, &attr);
  if (mq_ctl == (mqd_t)-1) {
    perror("mq_open CTL");
    return -1;
  }

  mq_srv = mq_open(SERVQ, O_WRONLY);
  if (mq_srv == (mqd_t)-1) {
    fprintf(stderr, "Aviso: servidor indisponivel, controlador em modo isolado.\n");
  }

  return 0;
}

static int acquire_port_lock(void)
{
  char lock_path[64];

  snprintf(lock_path, sizeof(lock_path), "/tmp/scactl_%d.lock", porta_ctl);
  lock_fd = open(lock_path, O_CREAT | O_RDWR, 0666);
  if (lock_fd < 0) {
    perror("open lock");
    return -1;
  }

  if (flock(lock_fd, LOCK_EX | LOCK_NB) < 0) {
    fprintf(stderr, "Erro: ja existe um controlador ativo para a porta %d\n", porta_ctl);
    close(lock_fd);
    lock_fd = -1;
    return -1;
  }

  return 0;
}

static void cleanup(void)
{
  const char *qname = ctl_queue_name(porta_ctl);

  if (mq_srv != (mqd_t)-1) {
    mq_close(mq_srv);
    mq_srv = (mqd_t)-1;
  }

  if (mq_ctl != (mqd_t)-1) {
    mq_close(mq_ctl);
    mq_ctl = (mqd_t)-1;
  }

  if (qname != NULL) {
    mq_unlink(qname);
  }

  if (lock_fd >= 0) {
    flock(lock_fd, LOCK_UN);
    close(lock_fd);
    lock_fd = -1;
  }
}

int main(int argc, char **argv)
{
  char line[64];

  if (argc != 2) {
    fprintf(stderr, "Uso: %s <porta(1..%d)>\n", argv[0], NPOR);
    return 1;
  }

  porta_ctl = atoi(argv[1]);
  if (porta_ctl < 1 || porta_ctl > NPOR) {
    fprintf(stderr, "Erro: porta invalida\n");
    return 1;
  }

  signal(SIGTERM, on_sigterm);
  signal(SIGINT, on_sigterm);

  if (acquire_port_lock() < 0) {
    return 1;
  }

  cache_clear();

  if (init_queues() < 0) {
    cleanup();
    return 1;
  }

  if (pthread_create(&th_listener, NULL, thread_listener, NULL) != 0) {
    fprintf(stderr, "Erro: falha a criar thread listener\n");
    cleanup();
    return 1;
  }

  printf("SCActl porta %d ativo (N/A/F = %c)\n", porta_ctl, estado_porta);

  /* Loop principal: le codigos no terminal e decide localmente ou via servidor. */
  while (running) {
    char codigo[NDIG + 1];
    size_t len;
    int concedido = 0;
    char estado_local;
    fd_set rfds;
    struct timeval tv;
    int sel;

    FD_ZERO(&rfds);
    FD_SET(STDIN_FILENO, &rfds);
    tv.tv_sec = 1;
    tv.tv_usec = 0;

    sel = select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv);
    if (sel < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }

    pthread_mutex_lock(&lock);
    if (porta_aberta_n && estado_porta == 'N' && time(NULL) >= fecho_automatico) {
      porta_aberta_n = 0;
      printf("PORTA %d FECHADA AUTOMATICAMENTE\n", porta_ctl);
      fflush(stdout);
    }
    pthread_mutex_unlock(&lock);

    if (sel == 0) {
      continue;
    }

    if (fgets(line, sizeof(line), stdin) == NULL) {
      break;
    }

    len = strcspn(line, "\r\n");
    line[len] = '\0';
    if (line[0] == '\0') {
      continue;
    }

    strncpy(codigo, line, NDIG);
    codigo[NDIG] = '\0';

    pthread_mutex_lock(&lock);
    estado_local = estado_porta;
    if (strncmp(codigo, CODX, NDIG) == 0) {
      concedido = 1;
    } else if (estado_local == 'A') {
      concedido = 1;
    } else if (estado_local == 'F') {
      concedido = 0;
    } else if (cache_contains(codigo)) {
      concedido = 1;
    }
    pthread_mutex_unlock(&lock);

    if (!concedido && estado_local == 'N') {
      concedido = pedir_validacao_servidor(codigo);
      if (concedido) {
        pthread_mutex_lock(&lock);
        cache_add(codigo);
        porta_aberta_n = 1;
        fecho_automatico = time(NULL) + TMAX;
        pthread_mutex_unlock(&lock);
      }
    }

    if (concedido) {
      printf("ACESSO CONCEDIDO (porta %d, estado %c)\n", porta_ctl, estado_local);
      enviar_registo_async(codigo);
    } else {
      printf("ACESSO NEGADO (porta %d, estado %c)\n", porta_ctl, estado_local);
    }
  }

  running = 0;
  if (mq_ctl != (mqd_t)-1) {
    mq_close(mq_ctl);
    mq_ctl = (mqd_t)-1;
  }
  pthread_join(th_listener, NULL);
  cleanup();
  return 0;
}
