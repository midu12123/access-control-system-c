#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <pthread.h>
#include <mqueue.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "common.h"

/* Recursos persistentes e de comunicacao usados pelo servidor central. */
static int fd_uti = -1;
static int fd_log = -1;
static int sock_fd = -1;
static mqd_t mq_serv = (mqd_t)-1;
static pthread_t th_mq;

static uti_t *utilizadores = NULL;
static reg_t *historico = NULL;

static pthread_mutex_t dados_mutex = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t running = 1;
static char estado_porta[NPOR] = {'N', 'N', 'N'};
static int controlador_ativo[NPOR] = {1, 1, 1};
static size_t hist_write_idx = 0;

/* Estado de espera por resposta dos controladores nos comandos de controlo. */
typedef struct {
  int waiting;
  int ready;
  int status;
  char estado;
  pthread_cond_t cond;
} ctrl_wait_t;

static ctrl_wait_t ctrl_wait[NPOR] = {
  {0, 0, 0, 'N', PTHREAD_COND_INITIALIZER},
  {0, 0, 0, 'N', PTHREAD_COND_INITIALIZER},
  {0, 0, 0, 'N', PTHREAD_COND_INITIALIZER}
};

static size_t utilizadores_bytes(void)
{
  return (size_t)UMAX * sizeof(uti_t);
}

static size_t historico_bytes(void)
{
  return (size_t)NREG * sizeof(reg_t);
}

static int parse_datetime(const char *s, time_t *out)
{
  int d, m, y, hh, mm, ss;
  struct tm tmv;

  /* Formato esperado: dd/mm/aaaa hh:mm:ss */
  if (s == NULL || s[0] == '\0') {
    return 0;
  }

  if (sscanf(s, "%d/%d/%d %d:%d:%d", &d, &m, &y, &hh, &mm, &ss) != 6) {
    return -1;
  }

  memset(&tmv, 0, sizeof(tmv));
  tmv.tm_mday = d;
  tmv.tm_mon = m - 1;
  tmv.tm_year = y - 1900;
  tmv.tm_hour = hh;
  tmv.tm_min = mm;
  tmv.tm_sec = ss;
  tmv.tm_isdst = -1;

  *out = mktime(&tmv);
  if (*out == (time_t)-1) {
    return -1;
  }

  return 1;
}

static int porta_reg_value(char p)
{
  if (p >= '1' && p <= '9') {
    return p - '0';
  }
  return (int)p;
}

static const char *estado_nome(char e)
{
  if (e == 'A') return "aberto";
  if (e == 'F') return "fechado";
  return "normal";
}

static int parse_estado(const char *s, char *out)
{
  char c;

  if (s == NULL || s[0] == '\0') {
    return -1;
  }

  c = (char)toupper((unsigned char)s[0]);
  if (c == 'N' || c == 'A' || c == 'F') {
    *out = c;
    return 0;
  }

  if (strcasecmp(s, "normal") == 0) {
    *out = 'N';
    return 0;
  }
  if (strcasecmp(s, "aberto") == 0) {
    *out = 'A';
    return 0;
  }
  if (strcasecmp(s, "fechado") == 0) {
    *out = 'F';
    return 0;
  }

  return -1;
}

static const char *ctl_queue_name(int porta)
{
  if (porta == 1) return CTLP1;
  if (porta == 2) return CTLP2;
  if (porta == 3) return CTLP3;
  return NULL;
}

static void historico_append_locked(const reg_t *r)
{
  /* Historico mantido como buffer circular com tamanho maximo NREG. */
  historico[hist_write_idx] = *r;
  hist_write_idx = (hist_write_idx + 1U) % (size_t)NREG;
}

static void init_hist_idx(void)
{
  int i;
  for (i = 0; i < NREG; i++) {
    if (historico[i].t.tv_sec == 0) {
      hist_write_idx = (size_t)i;
      return;
    }
  }
  hist_write_idx = 0;
}

static int validar_codigo_porta_locked(int porta, const char *codigo)
{
  int i;

  if (codigo == NULL || codigo[0] == '\0') {
    return 0;
  }

  if (strncmp(codigo, CODX, NDIG) == 0) {
    return 1;
  }

  if (porta < 1 || porta > NPOR) {
    return 0;
  }

  for (i = 0; i < UMAX; i++) {
    if (utilizadores[i].num == 0) {
      continue;
    }
    if (strncmp(utilizadores[i].codigo, codigo, NDIG) == 0 && utilizadores[i].port[porta - 1] == 1) {
      return 1;
    }
  }

  return 0;
}

static int send_to_ctl_queue(int porta, const MensagemFila *m)
{
  const char *qname = ctl_queue_name(porta);
  mqd_t q;

  if (qname == NULL) {
    return -1;
  }

  q = mq_open(qname, O_WRONLY);
  if (q == (mqd_t)-1) {
    return -1;
  }

  if (mq_send(q, (const char *)m, sizeof(*m), 0) < 0) {
    mq_close(q);
    return -1;
  }

  mq_close(q);
  return 0;
}

static int enviar_comando_ctl_e_esperar_locked(int porta, int cmd_id, char estado, int *out_status, char *out_estado)
{
  MensagemFila m;
  struct timespec ts;
  ctrl_wait_t *w;
  int rc;

  if (porta < 1 || porta > NPOR) {
    return -1;
  }

  w = &ctrl_wait[porta - 1];
  w->waiting = 1;
  w->ready = 0;

  memset(&m, 0, sizeof(m));
  m.tipo_pedido = FILA_TIPO_CTRL_CMD;
  m.porta_origem = (char)porta;
  m.cmd_id = cmd_id;
  m.estado = estado;

  if (send_to_ctl_queue(porta, &m) < 0) {
    w->waiting = 0;
    return -1;
  }

  clock_gettime(CLOCK_REALTIME, &ts);
  ts.tv_sec += 2;

  while (!w->ready) {
    rc = pthread_cond_timedwait(&w->cond, &dados_mutex, &ts);
    if (rc == ETIMEDOUT) {
      w->waiting = 0;
      return -2;
    }
  }

  *out_status = w->status;
  *out_estado = w->estado;
  w->waiting = 0;
  w->ready = 0;
  return 0;
}

static void cleanup(void)
{
  if (mq_serv != (mqd_t)-1) {
    mq_close(mq_serv);
    mq_serv = (mqd_t)-1;
  }

  if (utilizadores != NULL) {
    msync(utilizadores, utilizadores_bytes(), MS_SYNC);
    munmap(utilizadores, utilizadores_bytes());
    utilizadores = NULL;
  }

  if (historico != NULL) {
    msync(historico, historico_bytes(), MS_SYNC);
    munmap(historico, historico_bytes());
    historico = NULL;
  }

  if (fd_uti >= 0) {
    close(fd_uti);
    fd_uti = -1;
  }

  if (fd_log >= 0) {
    close(fd_log);
    fd_log = -1;
  }

  if (sock_fd >= 0) {
    close(sock_fd);
    sock_fd = -1;
  }

  unlink(SERVS);
  mq_unlink(SERVQ);
}

static void on_sigterm(int sig)
{
  (void)sig;
  running = 0;
}

static int preparar_ficheiro(int *fd, const char *path, size_t bytes)
{
  *fd = open(path, O_RDWR | O_CREAT, 0666);
  if (*fd < 0) {
    perror("open");
    return -1;
  }

  if (ftruncate(*fd, (off_t)bytes) < 0) {
    perror("ftruncate");
    return -1;
  }

  return 0;
}

static int init_mmap(void)
{
  /* Mapeia em memoria os ficheiros persistentes de utilizadores e historico. */
  if (preparar_ficheiro(&fd_uti, FUTI, utilizadores_bytes()) < 0) {
    return -1;
  }

  if (preparar_ficheiro(&fd_log, FLOG, historico_bytes()) < 0) {
    return -1;
  }

  utilizadores = mmap(NULL, utilizadores_bytes(), PROT_READ | PROT_WRITE, MAP_SHARED, fd_uti, 0);
  if (utilizadores == MAP_FAILED) {
    utilizadores = NULL;
    perror("mmap utilizadores");
    return -1;
  }

  historico = mmap(NULL, historico_bytes(), PROT_READ | PROT_WRITE, MAP_SHARED, fd_log, 0);
  if (historico == MAP_FAILED) {
    historico = NULL;
    perror("mmap historico");
    return -1;
  }

  return 0;
}

static int init_socket(void)
{
  struct sockaddr_un serv_addr;

  sock_fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  if (sock_fd < 0) {
    perror("socket");
    return -1;
  }

  memset(&serv_addr, 0, sizeof(serv_addr));
  serv_addr.sun_family = AF_UNIX;
  strncpy(serv_addr.sun_path, SERVS, sizeof(serv_addr.sun_path) - 1);

  unlink(SERVS);
  if (bind(sock_fd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
    perror("bind");
    return -1;
  }

  return 0;
}

static int init_mq_server(void)
{
  struct mq_attr attr;

  memset(&attr, 0, sizeof(attr));
  attr.mq_maxmsg = 10;
  attr.mq_msgsize = sizeof(MensagemFila);

  mq_unlink(SERVQ);
  mq_serv = mq_open(SERVQ, O_CREAT | O_RDWR, 0666, &attr);
  if (mq_serv == (mqd_t)-1) {
    perror("mq_open SERVQ");
    return -1;
  }

  return 0;
}

static void *thread_controladores(void *arg)
{
  (void)arg;

  /* Thread dedicada a validacoes, logs assincronos e respostas dos controladores. */
  while (running) {
    MensagemFila m;
    ssize_t n = mq_receive(mq_serv, (char *)&m, sizeof(m), NULL);

    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }

    pthread_mutex_lock(&dados_mutex);

    if (m.tipo_pedido == FILA_TIPO_VALIDAR_REQ) {
      MensagemFila resp;
      int valid = validar_codigo_porta_locked((int)m.porta_origem, m.codigo_teste);

      memset(&resp, 0, sizeof(resp));
      resp.tipo_pedido = FILA_TIPO_VALIDAR_REQ;
      resp.porta_origem = m.porta_origem;
      resp.resposta_valida = valid;
      send_to_ctl_queue((int)m.porta_origem, &resp);
    } else if (m.tipo_pedido == FILA_TIPO_REGISTO_ASYNC) {
      historico_append_locked(&m.registo);
    } else if (m.tipo_pedido == FILA_TIPO_CTRL_RESP) {
      int p = (int)m.porta_origem;
      if (p >= 1 && p <= NPOR && ctrl_wait[p - 1].waiting) {
        ctrl_wait[p - 1].status = m.resposta_valida;
        ctrl_wait[p - 1].estado = m.estado;
        ctrl_wait[p - 1].ready = 1;
        pthread_cond_signal(&ctrl_wait[p - 1].cond);
      }
    }

    pthread_mutex_unlock(&dados_mutex);
  }

  return NULL;
}

static void set_portas(unsigned char port[NPOR], const char *portas_str, int valor)
{
  size_t i;

  if (portas_str == NULL) {
    return;
  }

  for (i = 0; portas_str[i] != '\0'; i++) {
    if (portas_str[i] >= '1' && portas_str[i] <= ('0' + NPOR)) {
      int idx = portas_str[i] - '1';
      port[idx] = (unsigned char)valor;
    }
  }
}

static uti_t *find_user_by_num(int n)
{
  int i;

  for (i = 0; i < UMAX; i++) {
    if (utilizadores[i].num == n) {
      return &utilizadores[i];
    }
  }

  return NULL;
}

static uti_t *find_free_slot(void)
{
  int i;

  for (i = 0; i < UMAX; i++) {
    if (utilizadores[i].num == 0) {
      return &utilizadores[i];
    }
  }

  return NULL;
}

static void handle_nuti(const MensagemUDP *req, MensagemUDP *resp)
{
  uti_t *u;

  if (req->n_utilizador <= 0) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: numero de utilizador invalido");
    return;
  }

  u = find_user_by_num(req->n_utilizador);
  if (u == NULL) {
    u = find_free_slot();
  }

  if (u == NULL) {
    resp->status = -2;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: sem espaco para novo utilizador (UMAX)");
    return;
  }

  memset(u, 0, sizeof(*u));
  u->num = req->n_utilizador;
  strncpy(u->nome, req->nome, sizeof(u->nome) - 1);

  if (req->codigo[0] != '\0') {
    strncpy(u->codigo, req->codigo, sizeof(u->codigo) - 1);
  } else {
    snprintf(u->codigo, sizeof(u->codigo), "0000");
  }

  resp->status = 0;
  snprintf(resp->resposta, sizeof(resp->resposta), "OK: utilizador %d criado/atualizado", u->num);
}

static void handle_luti(const MensagemUDP *req, MensagemUDP *resp)
{
  int i;
  int pos = 0;

  if (req->n_utilizador == 0) {
    pos += snprintf(resp->resposta + pos, sizeof(resp->resposta) - (size_t)pos, "UTILIZADORES: ");
    for (i = 0; i < UMAX && pos < (int)sizeof(resp->resposta); i++) {
      if (utilizadores[i].num != 0) {
        pos += snprintf(resp->resposta + pos,
                        sizeof(resp->resposta) - (size_t)pos,
                        "[%d,%s,%s,%d%d%d] ",
                        utilizadores[i].num,
                        utilizadores[i].nome,
                        utilizadores[i].codigo,
                        utilizadores[i].port[0],
                        utilizadores[i].port[1],
                        utilizadores[i].port[2]);
      }
    }
    if (pos == (int)strlen("UTILIZADORES: ")) {
      snprintf(resp->resposta, sizeof(resp->resposta), "Sem utilizadores");
    }
    resp->status = 0;
    return;
  }

  for (i = 0; i < UMAX; i++) {
    if (utilizadores[i].num == req->n_utilizador) {
      resp->status = 0;
      snprintf(resp->resposta,
               sizeof(resp->resposta),
               "U%d nome=%s codigo=%s portas=%d%d%d",
               utilizadores[i].num,
               utilizadores[i].nome,
               utilizadores[i].codigo,
               utilizadores[i].port[0],
               utilizadores[i].port[1],
               utilizadores[i].port[2]);
      return;
    }
  }

  resp->status = -1;
  snprintf(resp->resposta, sizeof(resp->resposta), "Erro: utilizador %d nao encontrado", req->n_utilizador);
}

static void handle_euti(const MensagemUDP *req, MensagemUDP *resp)
{
  int i;
  int removed = 0;

  if (req->n_utilizador == 0) {
    memset(utilizadores, 0, utilizadores_bytes());
    resp->status = 0;
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: todos os utilizadores removidos");
    return;
  }

  for (i = 0; i < UMAX; i++) {
    if (utilizadores[i].num == req->n_utilizador) {
      memset(&utilizadores[i], 0, sizeof(utilizadores[i]));
      removed = 1;
      break;
    }
  }

  if (removed) {
    resp->status = 0;
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: utilizador %d removido", req->n_utilizador);
  } else {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: utilizador %d nao encontrado", req->n_utilizador);
  }
}

static void handle_mcu(const MensagemUDP *req, MensagemUDP *resp)
{
  uti_t *u = find_user_by_num(req->n_utilizador);

  if (u == NULL) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: utilizador %d nao encontrado", req->n_utilizador);
    return;
  }

  strncpy(u->codigo, req->codigo, sizeof(u->codigo) - 1);
  resp->status = 0;
  snprintf(resp->resposta, sizeof(resp->resposta), "OK: codigo atualizado para utilizador %d", req->n_utilizador);
}

static void handle_apu_rpu(const MensagemUDP *req, MensagemUDP *resp, int valor)
{
  int i;
  int alterados = 0;

  if (req->n_utilizador == 0) {
    for (i = 0; i < UMAX; i++) {
      if (utilizadores[i].num != 0) {
        set_portas(utilizadores[i].port, req->portas_str, valor);
        alterados++;
      }
    }
    resp->status = 0;
    snprintf(resp->resposta,
             sizeof(resp->resposta),
             "OK: portas %s para %d utilizadores",
             (valor ? "adicionadas" : "removidas"),
             alterados);
    return;
  }

  for (i = 0; i < UMAX; i++) {
    if (utilizadores[i].num == req->n_utilizador) {
      set_portas(utilizadores[i].port, req->portas_str, valor);
      resp->status = 0;
      snprintf(resp->resposta,
               sizeof(resp->resposta),
               "OK: portas %s ao utilizador %d",
               (valor ? "adicionadas" : "removidas"),
               req->n_utilizador);
      return;
    }
  }

  resp->status = -1;
  snprintf(resp->resposta, sizeof(resp->resposta), "Erro: utilizador %d nao encontrado", req->n_utilizador);
}

static void handle_lapu(const MensagemUDP *req, MensagemUDP *resp)
{
  int i;
  int pos = 0;
  int count = 0;
  time_t t1 = 0;
  time_t t2 = 0;
  int has_t1;
  int has_t2;
  int wanted_port = (int)req->p_porta;
  const uti_t *u = NULL;
  char timebuf[32];

  has_t1 = parse_datetime(req->t1, &t1);
  has_t2 = parse_datetime(req->t2, &t2);

  if (has_t1 < 0 || has_t2 < 0) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: data invalida (usar dd/mm/aaaa hh:mm:ss)");
    return;
  }

  if (has_t2 > 0 && has_t1 == 0) {
    resp->status = -2;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: t2 requer t1");
    return;
  }

  if (has_t1 > 0 && has_t2 > 0 && t2 < t1) {
    resp->status = -3;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: t2 anterior a t1");
    return;
  }

  if (req->n_utilizador != 0) {
    u = find_user_by_num(req->n_utilizador);
    if (u == NULL) {
      resp->status = -4;
      snprintf(resp->resposta, sizeof(resp->resposta), "Erro: utilizador %d nao encontrado", req->n_utilizador);
      return;
    }
  }

  pos += snprintf(resp->resposta + pos, sizeof(resp->resposta) - (size_t)pos, "ACESSOS: ");

  for (i = 0; i < NREG && pos < (int)sizeof(resp->resposta) - 1; i++) {
    time_t ts;
    struct tm tmv;
    int p;

    if (historico[i].t.tv_sec == 0) {
      continue;
    }

    p = porta_reg_value(historico[i].p);
    if (wanted_port != 0 && p != wanted_port) {
      continue;
    }

    if (u != NULL && strncmp(historico[i].id, u->codigo, NDIG) != 0) {
      continue;
    }

    ts = historico[i].t.tv_sec;
    if (has_t1 > 0 && ts < t1) {
      continue;
    }
    if (has_t2 > 0 && ts > t2) {
      continue;
    }

    localtime_r(&ts, &tmv);
    strftime(timebuf, sizeof(timebuf), "%d/%m/%Y %H:%M:%S", &tmv);

    pos += snprintf(resp->resposta + pos,
                    sizeof(resp->resposta) - (size_t)pos,
                    "[p=%d id=%s t=%s] ",
                    p,
                    historico[i].id,
                    timebuf);
    count++;
  }

  if (count == 0) {
    snprintf(resp->resposta, sizeof(resp->resposta), "Sem acessos para os filtros pedidos");
  }
  resp->status = 0;
}

static void handle_cep(const MensagemUDP *req, MensagemUDP *resp)
{
  int p = (int)req->p_porta;
  int st;
  char est;

  if (p < 0 || p > NPOR) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: porta invalida");
    return;
  }

  if (p == 0) {
    int i;
    int indisponiveis = 0;
    for (i = 1; i <= NPOR; i++) {
      if (enviar_comando_ctl_e_esperar_locked(i, CTRL_CMD_CEP, 'N', &st, &est) == 0 && st == 0) {
        estado_porta[i - 1] = est;
      } else {
        indisponiveis++;
      }
    }

    if (indisponiveis > 0) {
      resp->status = -2;
      snprintf(resp->resposta,
               sizeof(resp->resposta),
               "Erro: %d controlador(es) indisponivel(eis)",
               indisponiveis);
      return;
    }

    snprintf(resp->resposta,
             sizeof(resp->resposta),
             "P1=%c(%s) P2=%c(%s) P3=%c(%s)",
             estado_porta[0], estado_nome(estado_porta[0]),
             estado_porta[1], estado_nome(estado_porta[1]),
             estado_porta[2], estado_nome(estado_porta[2]));
  } else {
    int idx = p - 1;

    if (enviar_comando_ctl_e_esperar_locked(p, CTRL_CMD_CEP, 'N', &st, &est) < 0 || st != 0) {
      resp->status = -2;
      snprintf(resp->resposta, sizeof(resp->resposta), "Erro: controlador da porta %d indisponivel", p);
      return;
    }
    estado_porta[idx] = est;

    snprintf(resp->resposta,
             sizeof(resp->resposta),
             "P%d=%c(%s)",
             p,
             estado_porta[idx],
             estado_nome(estado_porta[idx]));
  }

  resp->status = 0;
}

static void handle_mep(const MensagemUDP *req, MensagemUDP *resp)
{
  int p = (int)req->p_porta;
  char novo_estado;
  int st;
  char est;

  if (p < 0 || p > NPOR) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: porta invalida");
    return;
  }

  if (parse_estado(req->nome, &novo_estado) < 0) {
    resp->status = -2;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: estado invalido (N/A/F)");
    return;
  }

  if (p == 0) {
    int i;
    int alterados = 0;
    int indisponiveis = 0;
    for (i = 0; i < NPOR; i++) {
      if (enviar_comando_ctl_e_esperar_locked(i + 1, CTRL_CMD_MEP, novo_estado, &st, &est) == 0 && st == 0) {
        estado_porta[i] = est;
        alterados++;
      } else {
        indisponiveis++;
      }
    }
    if (indisponiveis > 0) {
      resp->status = -3;
      snprintf(resp->resposta,
               sizeof(resp->resposta),
               "Erro: %d controlador(es) indisponivel(eis); estado alterado em %d porta(s)",
               indisponiveis,
               alterados);
      return;
    }
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: estado alterado em todas as portas para %c", novo_estado);
  } else {
    if (enviar_comando_ctl_e_esperar_locked(p, CTRL_CMD_MEP, novo_estado, &st, &est) < 0 || st != 0) {
      resp->status = -3;
      snprintf(resp->resposta, sizeof(resp->resposta), "Erro: controlador da porta %d indisponivel", p);
      return;
    }
    estado_porta[p - 1] = est;
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: estado da porta %d alterado para %c", p, est);
  }

  resp->status = 0;
}

static void handle_acp(const MensagemUDP *req, MensagemUDP *resp)
{
  int p = (int)req->p_porta;
  int st;
  char est;

  if (p < 0 || p > NPOR) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: porta invalida");
    return;
  }

  if (p == 0) {
    int i;
    int ok = 0;
    int indisponiveis = 0;
    for (i = 1; i <= NPOR; i++) {
      if (enviar_comando_ctl_e_esperar_locked(i, CTRL_CMD_ACP, 'N', &st, &est) == 0 && st == 0) {
        ok++;
      } else {
        indisponiveis++;
      }
    }
    if (indisponiveis > 0) {
      resp->status = -2;
      snprintf(resp->resposta,
               sizeof(resp->resposta),
               "Erro: %d controlador(es) indisponivel(eis); cache limpa em %d porta(s)",
               indisponiveis,
               ok);
      return;
    }
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: pedido para limpar cache de todas as portas");
  } else {
    if (enviar_comando_ctl_e_esperar_locked(p, CTRL_CMD_ACP, 'N', &st, &est) < 0 || st != 0) {
      resp->status = -2;
      snprintf(resp->resposta, sizeof(resp->resposta), "Erro: controlador da porta %d indisponivel", p);
      return;
    }
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: pedido para limpar cache da porta %d", p);
  }

  resp->status = 0;
}

static void handle_tctl(const MensagemUDP *req, MensagemUDP *resp)
{
  int p = (int)req->p_porta;
  int st;
  char est;

  if (p < 0 || p > NPOR) {
    resp->status = -1;
    snprintf(resp->resposta, sizeof(resp->resposta), "Erro: porta invalida");
    return;
  }

  if (p == 0) {
    int i;
    int terminados = 0;
    int indisponiveis = 0;
    for (i = 0; i < NPOR; i++) {
      if (enviar_comando_ctl_e_esperar_locked(i + 1, CTRL_CMD_TCTL, 'N', &st, &est) == 0 && st == 0) {
        controlador_ativo[i] = 0;
        terminados++;
      } else {
        indisponiveis++;
      }
    }
    if (indisponiveis > 0) {
      resp->status = -2;
      snprintf(resp->resposta,
               sizeof(resp->resposta),
               "Erro: %d controlador(es) indisponivel(eis); %d controlador(es) terminados",
               indisponiveis,
               terminados);
      return;
    }
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: todos os controladores marcados para terminar");
  } else {
    if (enviar_comando_ctl_e_esperar_locked(p, CTRL_CMD_TCTL, 'N', &st, &est) < 0 || st != 0) {
      resp->status = -2;
      snprintf(resp->resposta, sizeof(resp->resposta), "Erro: controlador da porta %d indisponivel", p);
      return;
    }
    controlador_ativo[p - 1] = 0;
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: controlador da porta %d marcado para terminar", p);
  }

  resp->status = 0;
}

static void processar_pedido(const MensagemUDP *req, MensagemUDP *resp)
{
  memset(resp, 0, sizeof(*resp));
  strncpy(resp->comando, req->comando, sizeof(resp->comando) - 1);

  /* Thread principal do servidor: processa os comandos vindos do gestor. */
  pthread_mutex_lock(&dados_mutex);

  if (strcmp(req->comando, "nuti") == 0) {
    handle_nuti(req, resp);
  } else if (strcmp(req->comando, "luti") == 0) {
    handle_luti(req, resp);
  } else if (strcmp(req->comando, "euti") == 0) {
    handle_euti(req, resp);
  } else if (strcmp(req->comando, "mcu") == 0) {
    handle_mcu(req, resp);
  } else if (strcmp(req->comando, "apu") == 0) {
    handle_apu_rpu(req, resp, 1);
  } else if (strcmp(req->comando, "rpu") == 0) {
    handle_apu_rpu(req, resp, 0);
  } else if (strcmp(req->comando, "lapu") == 0) {
    handle_lapu(req, resp);
  } else if (strcmp(req->comando, "cep") == 0) {
    handle_cep(req, resp);
  } else if (strcmp(req->comando, "mep") == 0) {
    handle_mep(req, resp);
  } else if (strcmp(req->comando, "acp") == 0) {
    handle_acp(req, resp);
  } else if (strcmp(req->comando, "tctl") == 0) {
    handle_tctl(req, resp);
  } else if (strcmp(req->comando, "tser") == 0) {
    resp->status = 0;
    snprintf(resp->resposta, sizeof(resp->resposta), "OK: servidor a terminar");
    running = 0;
  } else {
    resp->status = -99;
    snprintf(resp->resposta, sizeof(resp->resposta), "Comando ainda nao implementado: %s", req->comando);
  }

  pthread_mutex_unlock(&dados_mutex);
}

int main(void)
{
  struct sockaddr_un cli_addr;
  socklen_t cli_len;
  MensagemUDP req;
  MensagemUDP resp;
  ssize_t nbytes;
  struct sigaction sa;

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = on_sigterm;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);

  if (init_mmap() < 0) {
    fprintf(stderr, "Erro: falha ao inicializar mmap.\n");
    cleanup();
    return 1;
  }

  init_hist_idx();

  if (init_socket() < 0) {
    fprintf(stderr, "Erro: falha ao inicializar socket servidor.\n");
    cleanup();
    return 1;
  }

  if (init_mq_server() < 0) {
    fprintf(stderr, "Erro: falha ao inicializar queue do servidor.\n");
    cleanup();
    return 1;
  }

  if (pthread_create(&th_mq, NULL, thread_controladores, NULL) != 0) {
    fprintf(stderr, "Erro: falha ao criar thread de controladores.\n");
    cleanup();
    return 1;
  }

  printf("SCAser ativo em %s\n", SERVS);

  while (running) {
    memset(&req, 0, sizeof(req));
    memset(&cli_addr, 0, sizeof(cli_addr));
    cli_len = sizeof(cli_addr);

    nbytes = recvfrom(sock_fd, &req, sizeof(req), 0, (struct sockaddr *)&cli_addr, &cli_len);
    if (nbytes < 0) {
      if (errno == EINTR && !running) {
        break;
      }
      perror("recvfrom");
      continue;
    }

    processar_pedido(&req, &resp);

    if (sendto(sock_fd, &resp, sizeof(resp), 0, (struct sockaddr *)&cli_addr, cli_len) < 0) {
      perror("sendto");
    }
  }

  running = 0;

  if (mq_serv != (mqd_t)-1) {
    MensagemFila wake;
    memset(&wake, 0, sizeof(wake));
    wake.tipo_pedido = 0;
    (void)mq_send(mq_serv, (const char *)&wake, sizeof(wake), 0);
  }

  pthread_join(th_mq, NULL);

  cleanup();
  return 0;
}
