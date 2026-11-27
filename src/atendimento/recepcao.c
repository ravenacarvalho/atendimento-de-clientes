#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <semaphore.h>

#include "recepcao.h"
// do escalonador: cede_processador, thread_dorme, tempo_agora_ms, entra_atomico/sai_atomico e escalonador_deve_parar
#include "escalonador.h"

// ---- funções de apoio ----

// printf de erro em secao atomica: uma preempcao no meio do vfprintf
// deixaria o lock interno do stdio preso para as outras threads
static void avisa(const char *fmt, ...)
{
    va_list ap;

    entra_atomico();
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    sai_atomico();
}

// Sorteia a prioridade do cliente (1 = alta, 0 = baixa), 50% cada.
// rand() em secao atomica porque guarda estado global
static unsigned prox_bit(void)
{
    unsigned bit;

    entra_atomico();
    bit = rand() % 2; // sorteia um num e divide por 2, o resultado é 0 ou 1
    sai_atomico();
    return bit;
}

// 1 se a Recepcao deve parar de criar clientes: recepcao_para() ou,
// com N = 0, a tecla 's' (lida pelo escalonador)
static int deve_parar(const RECEPCAO *r)
{
    return r->parar || (r->n == 0 && escalonador_deve_parar());
}

// ---- leitura de N e X ----

// Converte a string inteira para long. -1 se vazia, com lixo ("10x")
// ou fora do intervalo de long
static int le_inteiro(const char *s, long *out)
{
    char *fim;
    long v;

    if (s == NULL || *s == '\0') return -1;
    errno = 0;
    v = strtol(s, &fim, 10);
    if (errno != 0 || *fim != '\0') return -1;   // "10x" ou numero gigante
    *out = v;
    return 0;
}

// Le N (clientes, 0 = infinitos) e X (paciencia em ms) da linha de comando.
// Valida N >= 0 e X >= 1; em caso de erro imprime o uso e devolve -1
int recepcao_le_parametros(int argc, char *argv[], long *n, long *x)
{
    long vn, vx;
    const char *prog = (argc > 0 && argv[0]) ? argv[0] : "atendimento";

    if (argc != 3 || le_inteiro(argv[1], &vn) != 0
                  || le_inteiro(argv[2], &vx) != 0) {
        fprintf(stderr, "uso: %s N X\n"
                        "  N: numero de clientes (0 = infinitos)\n"
                        "  X: paciencia maxima em ms (prioridade baixa)\n",
                prog);
        return -1;
    }
    if (vn < 0) {
        fprintf(stderr, "%s: N deve ser >= 0 (recebi %ld)\n", prog, vn);
        return -1;
    }
    if (vx < 1) {
        fprintf(stderr, "%s: X deve ser >= 1 ms (recebi %ld)\n", prog, vx);
        return -1;
    }
    *n = vn;
    *x = vx;
    return 0;
}

// ---- semaforos ----


// Apaga /sem_atend e /sem_block do sistema (chamar no fim do programa)
void recepcao_remove_semaforos(void)
{
    sem_unlink(SEM_ATEND_NOME);
    sem_unlink(SEM_BLOCK_NOME);
}

// Abre (ou cria) os dois semaforos nomeados com valor inicial 1.
// Se o segundo falhar, fecha o primeiro e devolve -1
static int cria_semaforos(RECEPCAO *r)
{
    r->sem_atend = sem_open(SEM_ATEND_NOME, O_CREAT, 0644, 1);

    if (r->sem_atend == SEM_FAILED) {
        avisa("recepcao: sem_open(%s): %s\n",
              SEM_ATEND_NOME, strerror(errno));
        return -1;
    }

    r->sem_block = sem_open(SEM_BLOCK_NOME, O_CREAT, 0644, 1);

    if (r->sem_block == SEM_FAILED) {
        avisa("recepcao: sem_open(%s): %s\n",
              SEM_BLOCK_NOME, strerror(errno));

        sem_close(r->sem_atend);
        return -1;
    }

    return 0;
}

// ---- criacao de um cliente ----

// fork + exec de ./cliente; devolve o pid ou -1. O fork fica em secao
// atomica para nao travar locks do libc (ver docs/DOCUMENTACAO.md)
static pid_t cria_processo_cliente(void)
{
    pid_t pid;

    entra_atomico();
    pid = fork();
    if (pid == 0) {
        // o filho herda a mascara com SIGALRM bloqueado. limpo antes do exec
        sigset_t vazio;
        sigemptyset(&vazio);
        sigprocmask(SIG_SETMASK, &vazio, NULL);
        execl(CLIENTE_EXEC, "cliente", (char *)NULL);
        _exit(127);   // so chega aqui se o exec falhou
    }
    sai_atomico();

    if (pid < 0)
        avisa("recepcao: fork: %s\n", strerror(errno));
    return pid;
}

// SIGKILL + waitpid: elimina o cliente sem deixar zumbi
static void mata_cliente(pid_t pid)
{
    int status;
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);   // depois do SIGKILL volta rapido
}

// Espera o cliente se suspender (SIGSTOP) com waitpid WNOHANG + cede_processador.
// 0 = suspenso, -1 = erro/timeout, 1 = mandaram parar (cliente ja morto).
// Por que nao bloquear: docs/DOCUMENTACAO.md, "Recepcao"
static int espera_cliente_suspender(const RECEPCAO *r, pid_t pid)
{
    int status;
    long limite = tempo_agora_ms() + CLIENTE_TIMEOUT_MS;

    for (;;) {
        pid_t w = waitpid(pid, &status, WUNTRACED | WNOHANG);

        if (w == pid) {
            if (WIFSTOPPED(status)) return 0;
            avisa("recepcao: o cliente terminou sem se suspender "
                  "(exec de %s falhou?)\n", CLIENTE_EXEC);
            return -1;
        }
        if (w < 0 && errno != EINTR) {
            avisa("recepcao: waitpid: %s\n", strerror(errno));
            return -1;
        }
        if (deve_parar(r)) {
            mata_cliente(pid);
            return 1;
        }
        if (tempo_agora_ms() > limite) {
            avisa("recepcao: cliente nao se suspendeu em %d ms\n",
                  CLIENTE_TIMEOUT_MS);
            mata_cliente(pid);
            return -1;
        }
        cede_processador();
    }
}

// Le o tempo de atendimento que o cliente escreveu e apaga o arquivo.
// open/read em vez de fopen para nao fazer malloc numa thread preemptavel
static int le_demanda(long *tempo)
{
    char buf[32];
    ssize_t k;
    int fd = open(DEMANDA_ARQ, O_RDONLY);

    if (fd < 0) {
        avisa("recepcao: abrir %s: %s\n", DEMANDA_ARQ, strerror(errno));
        return -1;
    }
    k = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    unlink(DEMANDA_ARQ);

    if (k <= 0) return -1;
    buf[k] = '\0';
    return le_inteiro(buf, tempo);
}

// Cria um cliente, le a demanda, sorteia a prioridade e poe na fila.
// Devolve 0 (inseriu), 1 (mandaram parar) ou -1 (erro)
static int cria_cliente(RECEPCAO *r)
{
    CLIENTE c;
    long tempo;
    int  esp;
    pid_t pid;

    pid = cria_processo_cliente();
    if (pid < 0) return -1;

    // o enunciado (nota 4) diz que a chegada e o momento da criacao do cliente
    memset(&c, 0, sizeof(c));
    c.pid        = pid;
    c.chegada_ms = tempo_agora_ms();

    esp = espera_cliente_suspender(r, pid);
    if (esp != 0) return esp;

    if (le_demanda(&tempo) != 0) {
        avisa("recepcao: demanda invalida do cliente %d\n", (int)pid);
        mata_cliente(pid);
        return -1;
    }
    c.tempo_atendimento = tempo;
    c.prioridade = prox_bit() ? PRIORIDADE_ALTA : PRIORIDADE_BAIXA;   // 50% cada

    if (fila_insere(r->fila, &c) != 0) {   // nao deveria acontecer, a thread ja checa antes
        avisa("recepcao: fila cheia na insercao\n");
        mata_cliente(pid);
        return -1;
    }
    r->criados++;
    return 0;
}

// ---- a thread ----

// Zera a RECEPCAO, guarda N e a fila e semeia o rand() (hora ^ pid)
void recepcao_inicia(RECEPCAO *r, long n, FILA *fila)
{
    memset(r, 0, sizeof(*r));
    r->n    = n;
    r->fila = fila;

    // semente do rand: mistura hora e pid pra nao dar a mesma sequencia toda vez
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
}

// Pede para a Recepcao parar de criar clientes (vale na proxima checagem)
void recepcao_para(RECEPCAO *r)
{
    r->parar = 1;
}

// Corpo da thread Recepcao: cria os semaforos e gera clientes ate N,
// parada ou erro. Com a fila cheia (100), dorme 1 ms e tenta de novo
void recepcao_thread(void *arg)
{
    RECEPCAO *r = (RECEPCAO *)arg;

    if (cria_semaforos(r) != 0) {
        r->erro = 1;
        r->finalizada = 1;
        return;
    }
    r->semaforos_prontos = 1;

    // com N = 0 o laco nunca acaba sozinho, so por parada ou erro
    while (r->n == 0 || r->criados < r->n) {
        int res;

        if (deve_parar(r)) break;

        // fila com 100: espera abrir vaga (nota 9). so a recepcao insere,
        // entao a fila nao enche entre esse teste e a insercao.
        // durmo 1 ms em vez de ficar rodando o laco sem parar
        if (fila_cheia(r->fila)) {
            thread_dorme(1);
            continue;
        }

        res = cria_cliente(r);
        if (res < 0) { r->erro = 1; break; }
        if (res > 0) break;   // mandaram parar no meio da criacao
    }
    r->finalizada = 1;
}

// ---- limpeza no fim ----

// Mata os clientes que sobraram na fila (ficariam suspensos para sempre).
// Devolve quantos matou
int recepcao_descarta_fila(FILA *f)
{
    CLIENTE c;
    int k = 0;

    while (fila_retira(f, &c) == 0) {
        mata_cliente(c.pid);
        k++;
    }
    return k;
}