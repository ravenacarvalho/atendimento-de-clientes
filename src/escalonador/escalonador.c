#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>

#include "escalonador.h"
#include "teclado.h"

/* -------------------------------------------------------------------
   ESTADO GLOBAL
   ------------------------------------------------------------------- */
static tcb_t      threads[MAX_THREADS];
static int        n_threads = 0;
static int        atual = -1;          /* thread rodando (-1 = nenhuma) */
static ucontext_t ctx_escalonador;     /* contexto central              */
static long       n_trocas = 0;
static long       n_preempcoes = 0;
static int        nivel_main = 0;      /* secoes atomicas fora de thread */

/* volatile: muda fora do fluxo normal (sinal / troca de contexto). */
static volatile int parar = 0;


/* ===================================================================
   1) TEMPO
   =================================================================== */
long tempo_agora_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (ts.tv_sec * 1000L) + (ts.tv_nsec / 1000000L);
}

/* Pausa real do processo; so o escalonador usa, quando todas dormem.
   As threads devem usar thread_dorme(). */
static void escalonador_cochila(int ms)
{
    struct timespec t;
    t.tv_sec  = ms / 1000;
    t.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&t, NULL);
}


/* ===================================================================
   2) SECAO ATOMICA (bloquear / desbloquear a preempcao)
   =================================================================== */

/* Bloquear o SIGALRM impede o temporizador de tirar a CPU da thread
   (equivale a desabilitar interrupcoes). */
static void bloqueia_alarme(sigset_t *mascara_antiga)
{
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGALRM);
    sigprocmask(SIG_BLOCK, &m, mascara_antiga);
}

static void restaura_mascara(const sigset_t *mascara_antiga)
{
    sigprocmask(SIG_SETMASK, mascara_antiga, NULL);
}

/* Contador de aninhamento da thread atual (ou do main, fora de thread).
   E por thread para uma nao desbalancear o contador da outra. */
static int *nivel_atomico_atual(void)
{
    return (atual >= 0) ? &threads[atual].nivel_atomico : &nivel_main;
}

/* Bloqueia o SIGALRM e soma um nivel de aninhamento. */
void entra_atomico(void)
{
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGALRM);
    sigprocmask(SIG_BLOCK, &m, NULL);
    (*nivel_atomico_atual())++;
}

/* Tira um nivel; so desbloqueia o SIGALRM ao sair da secao mais externa. */
void sai_atomico(void)
{
    sigset_t m;
    int *nivel = nivel_atomico_atual();

    if (*nivel <= 0) return;        /* sai_atomico() sobrando        */
    (*nivel)--;
    if (*nivel > 0) return;         /* ainda tem secao por fora      */

    sigemptyset(&m);
    sigaddset(&m, SIGALRM);
    sigprocmask(SIG_UNBLOCK, &m, NULL);
}

/* ===================================================================
   3) PREEMPCAO: temporizador e tratador do SIGALRM
   =================================================================== */

/* Tratador do SIGALRM (a cada QUANTUM_MS, dentro da thread que rodava):
   salva a thread e volta ao escalonador. E a preempcao.
   Detalhes: docs/DOCUMENTACAO.md, "Preempcao". */
static void trata_alarme(int sinal)
{
    (void)sinal;
    if (atual < 0) return;               /* seguranca                  */
    n_preempcoes++;
    swapcontext(&threads[atual].contexto, &ctx_escalonador);
}

/* Instala o tratador do SIGALRM e o setitimer periodico de QUANTUM_MS. */
static void instala_temporizador(void)
{
    struct sigaction sa;
    struct itimerval tempo;

    /* --- tratador do sinal --- */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = trata_alarme;
    sigemptyset(&sa.sa_mask);
    /* SA_RESTART: chamadas de sistema interrompidas pelo sinal sao
       repetidas pelo kernel em vez de falharem com EINTR.            */
    sa.sa_flags = SA_RESTART;
    sigaction(SIGALRM, &sa, NULL);

    /* --- temporizador que dispara de QUANTUM_MS em QUANTUM_MS --- */
    tempo.it_value.tv_sec     = 0;
    tempo.it_value.tv_usec    = QUANTUM_MS * 1000;   /* primeiro disparo */
    tempo.it_interval.tv_sec  = 0;
    tempo.it_interval.tv_usec = QUANTUM_MS * 1000;   /* e os seguintes   */
    setitimer(ITIMER_REAL, &tempo, NULL);
}

static void desliga_temporizador(void)
{
    struct itimerval zero;
    memset(&zero, 0, sizeof(zero));
    setitimer(ITIMER_REAL, &zero, NULL);
}


/* ===================================================================
   4) CRIACAO DE THREADS
   =================================================================== */
/* Zera o estado global e coloca o teclado em modo cru (tecla 's'). */
void escalonador_init(void)
{
    n_threads     = 0;
    atual         = -1;
    parar         = 0;
    n_trocas      = 0;
    n_preempcoes  = 0;
    nivel_main    = 0;
    teclado_init();
}

/* Ponto de entrada de toda thread: chama funcao(arg) do TCB e, quando
   ela retorna, encerra a thread. Evita passar ponteiro via makecontext. */
static void trampolim(void)
{
    threads[atual].funcao(threads[atual].arg);
    thread_termina();
}

/* Cria uma thread com pilha propria e peso (quanta seguidos por turno).
   Devolve o id ou -1 (limite MAX_THREADS ou funcao nula). */
int thread_cria(void (*funcao)(void *), void *arg,
                const char *nome, int peso)
{
    tcb_t *t;

    if (n_threads >= MAX_THREADS) {
        fprintf(stderr, "escalonador: limite de %d threads atingido\n",
                MAX_THREADS);
        return -1;
    }
    if (funcao == NULL) {
        fprintf(stderr, "escalonador: funcao nula\n");
        return -1;
    }

    t = &threads[n_threads];
    t->id         = n_threads;
    t->estado     = PRONTA;
    t->peso       = (peso < 1) ? 1 : peso;
    t->creditos   = 0;
    t->acordar_em = 0;
    t->funcao     = funcao;
    t->arg           = arg;
    t->nivel_atomico = 0;
    strncpy(t->nome, nome, sizeof(t->nome) - 1);
    t->nome[sizeof(t->nome) - 1] = '\0';

    getcontext(&t->contexto);
    t->contexto.uc_stack.ss_sp    = t->pilha;
    t->contexto.uc_stack.ss_size  = TAM_PILHA;
    t->contexto.uc_stack.ss_flags = 0;
    t->contexto.uc_link           = &ctx_escalonador;

    /* A thread roda com SIGALRM desbloqueado (senao nao ha preempcao);
       o swapcontext troca a mascara junto com o contexto.          */
    sigdelset(&t->contexto.uc_sigmask, SIGALRM);

    makecontext(&t->contexto, trampolim, 0);

    n_threads++;
    return t->id;
}


/* ===================================================================
   5) CHAMADAS FEITAS DE DENTRO DAS THREADS
   =================================================================== */

/* Devolve voluntariamente o resto do quantum ao escalonador.
   SIGALRM fica bloqueado durante a troca para o sinal nao cair no meio.
   Por que isso importa: docs/DOCUMENTACAO.md, "cede_processador". */
void cede_processador(void)
{
    sigset_t antiga;
    if (atual < 0) return;

    bloqueia_alarme(&antiga);
    swapcontext(&threads[atual].contexto, &ctx_escalonador);
    restaura_mascara(&antiga);
}

/* Marca a thread como DORMINDO por 'ms' e volta ao escalonador, sem
   parar o processo. Mesma protecao de SIGALRM do cede_processador. */
void thread_dorme(int ms)
{
    sigset_t antiga;

    if (atual < 0) { escalonador_cochila(ms); return; }
    if (ms < 0) ms = 0;

    bloqueia_alarme(&antiga);
    threads[atual].estado     = DORMINDO;
    threads[atual].acordar_em = tempo_agora_ms() + ms;
    swapcontext(&threads[atual].contexto, &ctx_escalonador);
    restaura_mascara(&antiga);
}

/* Marca a thread como TERMINADA e salta para o escalonador.
   Usa setcontext (nao ha estado a salvar) e nunca retorna. */
void thread_termina(void)
{
    sigset_t m;
    if (atual < 0) return;

    sigemptyset(&m);
    sigaddset(&m, SIGALRM);
    sigprocmask(SIG_BLOCK, &m, NULL);

    threads[atual].estado = TERMINADA;
    setcontext(&ctx_escalonador);
}

int         thread_id_atual(void)   { return atual; }
const char *thread_nome_atual(void) { return (atual < 0) ? "escalonador"
                                                         : threads[atual].nome; }
long escalonador_trocas(void)       { return n_trocas; }
long escalonador_preempcoes(void)   { return n_preempcoes; }


/* ===================================================================
   6) PARADA DO PROGRAMA (tecla 's')
   =================================================================== */
void escalonador_pede_parada(void) { parar = 1; }
int  escalonador_deve_parar(void)  { return parar; }


/* ===================================================================
   7) POLITICA DE ESCALONAMENTO
   =================================================================== */

/* Passa para PRONTA toda thread DORMINDO cujo horario ja chegou. */
static void acorda_quem_pode(void)
{
    long agora = tempo_agora_ms();
    int  i;
    for (i = 0; i < n_threads; i++)
        if (threads[i].estado == DORMINDO && agora >= threads[i].acordar_em)
            threads[i].estado = PRONTA;
}

static int existe_thread_viva(void)
{
    int i;
    for (i = 0; i < n_threads; i++)
        if (threads[i].estado != TERMINADA)
            return 1;
    return 0;
}

/* POLITICA: round-robin circular com peso (peso P = P quanta seguidos).
   Devolve o indice da proxima thread ou -1 se ninguem esta pronto.
   Ajuste de pesos: docs/DOCUMENTACAO.md, "Politica". */
static int escolhe_proxima(void)
{
    int i, cand;

    /* ainda tem credito e continua pronta: segue com ela */
    if (atual >= 0 && threads[atual].estado == PRONTA
                   && threads[atual].creditos > 0) {
        threads[atual].creditos--;
        return atual;
    }

    /* senao, anda em circulo a partir da proxima; comecar em i=1 faz a
       atual ser reavaliada por ultimo, o que garante o rodizio.     */
    for (i = 1; i <= n_threads; i++) {
        cand = (atual + i) % n_threads;
        if (threads[cand].estado == PRONTA) {
            threads[cand].creditos = threads[cand].peso - 1;
            return cand;
        }
    }
    return -1;
}


/* ===================================================================
   8) LACO PRINCIPAL
   =================================================================== */
/* Laco principal: le o teclado, acorda, escolhe e troca de contexto.
   So retorna quando todas as threads terminam. */
void escalonador_executa(void)
{
    int prox, tecla;

    /* O escalonador roda com SIGALRM bloqueado do inicio ao fim; o
       swapcontext restaura essa mascara sempre que o controle volta. */
    sigset_t mascara_do_main;
    bloqueia_alarme(&mascara_do_main);
    instala_temporizador();

    while (1) {

        /* 1) esvazia o teclado (laco, e nao uma leitura so, para o
              's' nao ficar atras de outras teclas digitadas)        */
        while ((tecla = teclado_tecla()) != -1)
            if (tecla == 's' || tecla == 'S')
                parar = 1;

        /* 2) acorda quem ja dormiu o bastante                       */
        acorda_quem_pode();

        /* 3) acabou?                                                */
        if (!existe_thread_viva())
            break;

        /* 4) escolhe pela politica                                  */
        prox = escolhe_proxima();
        if (prox < 0) {
            escalonador_cochila(1);   /* todas dormindo: nao queima CPU */
            continue;
        }

        /* 5) TROCA DE CONTEXTO para dentro da thread. A thread roda
              ate: chamar cede_processador(), dormir, terminar, ou
              levar um SIGALRM (preempcao).                          */
        atual = prox;
        n_trocas++;
        swapcontext(&ctx_escalonador, &threads[atual].contexto);
    }

    atual = -1;
    desliga_temporizador();
    restaura_mascara(&mascara_do_main);
    teclado_restaura();
}
