#ifndef ESCALONADOR_H
#define ESCALONADOR_H

#include <ucontext.h>

/* Escalonador preemptivo de threads de usuario (ucontext + SIGALRM).
   Detalhes de funcionamento: docs/DOCUMENTACAO.md, secao "Escalonador". */

#define MAX_THREADS  4
#define TAM_PILHA    (64 * 1024)  /* 64 KB por thread                 */
#define QUANTUM_MS   10           /* fatia de tempo de cada thread    */

/* estados de uma thread */
#define PRONTA     0
#define DORMINDO   1
#define TERMINADA  2

/* TCB (Task Control Block): tudo o que o escalonador precisa saber
   sobre uma thread enquanto ela NAO esta rodando.                   */
typedef struct {
    int   id;
    int   estado;
    int   peso;               /* quantos quanta seguidos ela ganha    */
    int   creditos;           /* quanta que ainda restam neste turno  */
    long  acordar_em;         /* instante (ms) de voltar a ficar PRONTA */
    char  nome[16];
    void (*funcao)(void *);   /* corpo da thread                      */
    void *arg;                /* argumento passado na criacao         */
    int   nivel_atomico;      /* secoes atomicas aninhadas desta thread */
    ucontext_t contexto;
    char  pilha[TAM_PILHA];
} tcb_t;

/* relogio monotonico em ms (nunca anda para tras) */
long tempo_agora_ms(void);

/* ciclo de vida */
void escalonador_init(void);
int  thread_cria(void (*funcao)(void *), void *arg,
                 const char *nome, int peso);
void escalonador_executa(void);   /* so retorna quando todas acabarem */

/* chamadas usadas de dentro das threads */
void cede_processador(void);      /* devolve o resto do quantum       */
void thread_dorme(int ms);        /* dorme sem travar as outras       */
void thread_termina(void);        /* encerra a thread atual           */

/* consultas */
int         thread_id_atual(void);
const char *thread_nome_atual(void);
long        escalonador_trocas(void);     /* trocas de contexto       */
long        escalonador_preempcoes(void); /* quantas foram forcadas   */

/* encerramento do programa (tecla 's') */
void escalonador_pede_parada(void);
int  escalonador_deve_parar(void);

/* Secao atomica: bloqueia o SIGALRM (impede a preempcao).
   Pode ser aninhada; cada entra_atomico() pede um sai_atomico(). */
void entra_atomico(void);
void sai_atomico(void);

#endif
