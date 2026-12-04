# atendimento-de-clientes

Trabalho de Sistemas Operacionais (UFC): simulação de um sistema de **atendimento de clientes** em C, para Linux, com **threads de usuário** implementadas com troca de contexto (`makecontext` / `swapcontext`), sem bibliotecas de paralelismo ou de comunicação entre processos.

## Enunciado resumido

O processo `atendimento` recebe `N` (número de clientes a gerar; `0` = infinitos) e `X` (paciência máxima, em ms, de um cliente de prioridade baixa).

- Cliente de **prioridade alta** tem paciência `X/2` ms; de **prioridade baixa**, `X` ms. A prioridade é sorteada (50% / 50%) na criação do cliente.
- Um cliente fica **satisfeito** se `(hora do fim do atendimento − hora de chegada) <= paciência`.
- A **Recepção** cria os clientes (processos) e os coloca numa fila de até 100 posições.
- O **Atendente** retira clientes da fila, grava o PID de cada um atendido no arquivo LNG e acorda o **Analista**, que imprime os PIDs na tela (no máximo 10 por vez) e os apaga do arquivo.
- Ao terminar, `atendimento` imprime a **taxa de satisfação** e o **tempo total de execução**. Com `N = 0`, o programa para quando a tecla `s` é apertada; a taxa considera só os clientes atendidos, e o arquivo LNG deve ser esvaziado antes de encerrar.

## Autores

| Parte | Responsável |
|---|---|
| Escalonador (troca de contexto, política, tecla `s`, encerramento) | [@RaissaSousaa](https://github.com/RaissaSousaa) |
| Recepção e fila | [@ravenacarvalho](https://github.com/ravenacarvalho) |
| Atendente, `main` e Analista | [@FelipeGabriel05](https://github.com/FelipeGabriel05) |

## Estado atual

Todos os módulos estão implementados e o programa completo compila e roda.

| Módulo | Arquivos | Situação |
|---|---|---|
| Escalonador, teclado e relatório final | `src/escalonador/`, `src/input-output/` | Implementado |
| Recepção e fila | `src/atendimento/recepcao.*`, `src/atendimento/fila.*` | Implementado e testado (`make test`) |
| Atendente e `main` do Atendimento | `src/atendimento/atendente.*`, `src/atendimento/atendimento.c` | Implementado |
| Analista | `src/processos/analista.c` | Implementado |

## Requisitos

Linux, `gcc` e `make`.

## Compilação, execução e testes

```bash
make           # compila os três executáveis: cliente, analista e atendimento
make run       # compila e roda ./atendimento 10 1000
make test      # compila o cliente e roda os testes da fila e da Recepção
make clean     # apaga objetos, executáveis e arquivos temporários
```

Execução manual:

```bash
./atendimento N X     # ex.: ./atendimento 100 1000
./atendimento 0 1000  # clientes infinitos; aperte s para encerrar
```

Os executáveis `cliente` e `analista` precisam estar na mesma pasta de `atendimento`, porque são iniciados com `exec("./cliente")` e `exec("./analista")`.

Os testes (`make test`) usam o escalonador real e verificam: ordem de retirada da fila, limite de 100 clientes, validação de `N` e `X`, execução com `N` finito (40 clientes), `N = 0` com a fila cheia (pausa em 100, retomada ao abrir vaga, parada), parada pela tecla `s` e falha limpa quando `./cliente` não existe. Também conferem que nenhum processo filho, `demanda.txt` ou zumbi sobra no fim.

### Saída

Durante a execução, o Analista imprime os PIDs dos clientes atendidos. No fim, o Atendimento imprime:

- clientes atendidos;
- clientes satisfeitos;
- taxa de satisfação (satisfeitos ÷ atendidos);
- tempo total de execução.

## Estrutura

```
.
├── Makefile
├── src/
│   ├── escalonador/
│   │   └── escalonador.c/.h     # threads de usuário, política, seção atômica
│   ├── input-output/
│   │   ├── teclado.c/.h         # leitura da tecla 's' sem bloquear
│   │   └── encerramento.c/.h    # taxa de satisfação e tempo total
│   ├── atendimento/
│   │   ├── atendimento.c        # main do processo Atendimento
│   │   ├── recepcao.c/.h        # thread Recepção, leitura de N e X, semáforos
│   │   ├── fila.c/.h            # fila de clientes (até 100), menor prazo primeiro
│   │   └── atendente.c/.h       # thread Atendente
│   ├── processos/
│   │   ├── cliente.c            # processo Cliente (fornecido pelo professor)
│   │   └── analista.c           # processo Analista
│   └── utils/
│       └── utilitarios.h        # nomes de arquivos e semáforos compartilhados
└── tests/
    └── teste_recepcao.c         # testes da fila e da Recepção
```

## Visão geral

| Entidade | Tipo | Papel |
|---|---|---|
| Atendimento | processo | Tem o `main`, o escalonador e as threads Recepção e Atendente |
| Recepção | thread de usuário (peso 1) | Cria os clientes e os coloca na fila |
| Atendente | thread de usuário (peso 2) | Retira o cliente de menor prazo, atende, grava o PID no LNG e acorda o Analista |
| Cliente | processo | Escreve a demanda, se suspende, é acordado e termina |
| Analista | processo | Dorme até ser acordado; imprime e apaga até 10 PIDs do LNG por vez |

Comunicação entre processos:

- **Sinais:** `SIGSTOP` / `SIGCONT` (Cliente), `SIGUSR1` (acorda o Analista), `SIGTERM` (encerra o Analista).
- **Semáforos nomeados:** `/sem_atend` (usado pelo Cliente) e `/sem_block` (protege o arquivo LNG).
- **Arquivos:** `demanda.txt` (tempo de atendimento do cliente), `lng.txt` (PIDs atendidos) e `pid_analista.txt` (PID do Analista).

## Estratégia de escalonamento

O escalonamento acontece em **dois níveis**.

### Nível 1: threads de usuário (escalonador próprio)

- Cada thread tem seu contexto (`ucontext_t`) e uma pilha de 64 KB. No máximo 4 threads (`MAX_THREADS`).
- **Preempção:** um `setitimer` dispara `SIGALRM` a cada 10 ms (`QUANTUM_MS`). O tratador faz `swapcontext` de volta ao escalonador. O `SIGALRM` fica bloqueado enquanto o escalonador roda, para o sinal não cair no meio de uma troca.
- **Política:** round-robin circular com peso. Uma thread de peso `P` recebe `P` quanta seguidos antes de passar a vez. A busca começa na thread seguinte à atual, o que evita inanição. No `main`, a Recepção é criada com peso 1 e o Atendente com peso 2, porque é o Atendente que define a taxa de satisfação.
- **Cessão voluntária:** `cede_processador()` devolve o resto do quantum e `thread_dorme(ms)` tira a thread da disputa por um tempo. As threads usam essas chamadas quando não têm trabalho, então o escalonador é preemptivo e também cooperativo.
- **Outras chamadas:** `thread_termina()` e `tempo_agora_ms()` (relógio monotônico em ms).
- **Seção atômica:** `entra_atomico()` / `sai_atomico()` bloqueiam o `SIGALRM` (podem ser aninhadas; o contador é por thread).
- **Tecla `s`:** o escalonador lê o teclado a cada volta do laço e liga o pedido de parada (`escalonador_deve_parar()`). Ele não mata nenhuma thread: cada uma consulta o pedido e termina sozinha.
- Se nenhuma thread está pronta, o escalonador dorme 1 ms em vez de girar em loop.

### Nível 2: fila de clientes (menor prazo primeiro)

Cada cliente recebe um prazo = `hora de chegada + paciência`. A fila sempre entrega o cliente de menor prazo (*earliest deadline first*), com desempate pela ordem de chegada.

- Clientes de prioridade alta têm prazo mais curto e passam à frente, o que favorece a taxa de satisfação.
- Clientes de prioridade baixa que já esperaram bastante também chegam ao menor prazo, então não há inanição.
- A fila é um vetor fixo de 100 posições: a busca do menor prazo é O(n) e a remoção é O(1) (o último elemento ocupa a vaga).
- O atendimento de um cliente não é interrompido: depois de escolhido, ele é atendido até o fim.

## Recepção

1. Cria os semáforos nomeados `/sem_atend` e `/sem_block`, ambos com valor inicial 1 (apagando antes qualquer resto de execução anterior).
2. Cria um cliente por vez com `fork` + `exec` de `./cliente`; a hora de chegada (`tempo_agora_ms()`) é registrada na criação.
3. Espera o cliente se suspender (`SIGSTOP`), lê e apaga `demanda.txt`.
4. Sorteia a prioridade (50% / 50%) e insere o cliente na fila.
5. Com `N = 0`, repete indefinidamente; com a fila em 100 clientes, pausa até abrir vaga.
6. Para ao criar `N` clientes, em `recepcao_para()`, ou quando `s` é apertado.

## Atendente

Para cada cliente:

1. Retira da fila o cliente de menor prazo (se a fila está vazia, dorme 1 ms e tenta de novo).
2. Acorda o cliente com `SIGCONT`. O próprio cliente usa o semáforo `/sem_atend` durante o atendimento.
3. Espera o cliente terminar com `waitpid(..., WNOHANG)` e o `/sem_atend` voltar a ficar livre, cedendo a vez entre as tentativas. O `waitpid` também recolhe o processo, para não deixar zumbi.
4. Grava o PID no `lng.txt`, protegido por `/sem_block`.
5. Acorda o Analista com `SIGUSR1` (estratégia escolhida: acordar a cada cliente atendido).
6. Marca o fim do atendimento com `tempo_agora_ms()` e atualiza os contadores de atendidos e satisfeitos em seção atômica.

Com `N` finito, o Atendente termina quando a Recepção acabou e a fila está vazia. Com `N = 0`, termina o cliente atual depois do `s`, não pega outro e acorda o Analista até o `lng.txt` ficar vazio.

## Analista

- Bloqueia `SIGUSR1` e `SIGTERM` e espera por eles com `sigwait`.
- Abre `/sem_block` e grava o próprio PID em `pid_analista.txt`; o `main` só cria as threads depois desse registro.
- A cada `SIGUSR1`, pega `/sem_block`, imprime até 10 PIDs do `lng.txt`, regrava o restante e libera o semáforo. Se sobraram PIDs, envia `SIGUSR1` a si mesmo.
- Com `SIGTERM`, esvazia todo o arquivo antes de sair.

## Programa principal (`atendimento.c`)

1. Lê `N` e `X` e remove restos de uma execução anterior (arquivos e semáforos).
2. Inicia a fila, a Recepção, o Atendente e o escalonador.
3. Cria o processo Analista e espera ele registrar o PID.
4. Começa a medir o tempo total.
5. Cria as threads Recepção (peso 1) e Atendente (peso 2) e chama `escalonador_executa()`, que só retorna quando as duas terminam.
6. Mata os clientes que ficaram suspensos na fila (caso do `s`).
7. Envia `SIGTERM` ao Analista e espera ele terminar.
8. Imprime o relatório e remove semáforos e arquivos temporários.

## Decisões de projeto

**Sincronização dentro do processo.** As threads são de usuário e rodam em uma única thread do sistema operacional; a preempção vem do `SIGALRM`. Por isso a fila e os contadores são protegidos bloqueando o `SIGALRM` (`entra_atomico()` / `sai_atomico()`), e não com mutex.

**Chamadas de biblioteca em threads preemptáveis.** Uma preempção no meio do `malloc`, `fork`, `rand` ou `printf` deixaria um lock interno preso para as outras threads. Por isso o `fork` e o sorteio com `rand()` rodam em seção atômica, `demanda.txt` é lido com `open`/`read` (sem `malloc`) e os avisos de erro são impressos em seção atômica.

**Nunca bloquear de verdade.** `sem_wait`, `waitpid` ou `sleep` bloqueantes param o processo inteiro, incluindo todas as threads de usuário. Por isso as threads usam `sem_trywait` e `waitpid(..., WNOHANG)`, com `cede_processador()` entre as tentativas. A Recepção tem um timeout de 5 s caso o cliente nunca se suspenda.

**Um cliente por vez na criação.** Todos os clientes usam o mesmo `demanda.txt`, então a Recepção só cria o próximo depois de ler e apagar o arquivo do anterior.

**Fila cheia (N = 0).** A Recepção dorme 1 ms por vez enquanto a fila está com 100, em vez de girar em loop. A hora de chegada é registrada na criação, depois da pausa, então o cliente não é prejudicado pelo tempo em que a fila estava cheia.

**Taxa de satisfação.** É calculada como satisfeitos ÷ atendidos. Com `N` finito, todos os clientes são atendidos; com a tecla `s`, os que ficaram na fila não entram na conta, como pede o enunciado.

## Interface

```c
// escalonador.h
void escalonador_init(void);
int  thread_cria(void (*funcao)(void *), void *arg, const char *nome, int peso);
void escalonador_executa(void);           // retorna quando todas as threads terminam
void cede_processador(void);
void thread_dorme(int ms);
void thread_termina(void);
void entra_atomico(void);
void sai_atomico(void);
int  escalonador_deve_parar(void);
long tempo_agora_ms(void);

// recepcao.h
int  recepcao_le_parametros(int argc, char *argv[], long *n, long *x);
void recepcao_inicia(RECEPCAO *r, long n, FILA *fila);
void recepcao_thread(void *arg);          // corpo da thread (arg = RECEPCAO *)
void recepcao_para(RECEPCAO *r);          // pede para parar de criar clientes
void recepcao_remove_semaforos(void);     // remove os semáforos do sistema
int  recepcao_descarta_fila(FILA *f);     // mata os clientes que ficaram na fila

// fila.h
void fila_inicia(FILA *f, long x_ms);
int  fila_insere(FILA *f, const CLIENTE *c);   // 0 ok, -1 cheia
int  fila_retira(FILA *f, CLIENTE *c);         // devolve o de menor prazo; -1 se vazia
int  fila_tamanho / fila_cheia / fila_vazia(const FILA *f);
int  cliente_satisfeito(const FILA *f, const CLIENTE *c, long fim_ms);

// atendente.h
void Atendente(void *Argumento);               // corpo da thread (arg = ATENDENTE *)
int  ClienteSatisfeito(CLIENTE *Cliente, long FimMs, long X);
void EsvaziaLng(ATENDENTE *Dados);

// encerramento.h
void   encerramento_inicia(void);
double encerramento_taxa(long atendidos, long satisfeitos);
void   encerramento_relatorio(long atendidos, long satisfeitos);
```
