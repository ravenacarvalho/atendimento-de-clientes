# Documentação técnica — atendimento-de-clientes

Este documento complementa os comentários curtos do código (no máximo 3 linhas cada). Aqui ficam as explicações que precisam de mais espaço: como as peças se encaixam, por que certas decisões foram tomadas e o que ainda falta. Para o enunciado resumido, a compilação e os autores, veja o [README](../README.md).

## Sumário

1. [Visão geral](#1-visão-geral)
2. [Escalonador](#2-escalonador)
3. [Fila de clientes](#3-fila-de-clientes)
4. [Recepção](#4-recepção)
5. [Cliente](#5-cliente)
6. [Teclado e encerramento](#6-teclado-e-encerramento)
7. [Integração (main do Atendimento)](#7-integração-main-do-atendimento)
8. [Testes](#8-testes)
9. [Pendências e inconsistências conhecidas](#9-pendências-e-inconsistências-conhecidas)

---

## 1. Visão geral

O processo `atendimento` roda **uma única thread do sistema operacional**. Dentro dela, um escalonador próprio alterna entre até 4 **threads de usuário** (Recepção, Atendente e as que vierem depois), trocando de contexto com `swapcontext`. A preempção vem de um temporizador (`SIGALRM`).

```
            ┌───────────────────── processo atendimento ─────────────────────┐
            │                                                                 │
  teclado ──┼─► escalonador_executa() ──swapcontext──► thread Recepção ──┐    │
   ('s')    │        ▲      ▲                                           │    │
            │        │      └──swapcontext──► thread Atendente ◄── FILA ◄┘    │
            │     SIGALRM                         │  (até 100, menor prazo)  │
            │    (10 ms)                          ▼                           │
            └─────────────────────────────── LNG.txt ─────────────────────────┘
                     fork+exec                    │
                         ▼                        ▼
                 processos ./cliente         processo analista
                 (demanda.txt, SIGSTOP,      (imprime até 10 PIDs)
                  /sem_atend)
```

Fluxo de um cliente:

1. A Recepção faz `fork` + `exec` de `./cliente` e anota a hora de chegada.
2. O cliente escreve seu tempo de atendimento em `demanda.txt` e se suspende com `SIGSTOP`.
3. A Recepção lê e apaga `demanda.txt`, sorteia a prioridade e insere o cliente na fila.
4. O Atendente (pendente) retira o cliente de menor prazo, acorda-o (`SIGCONT`), espera-o terminar, grava o PID em LNG e acorda o Analista.
5. No fim, `encerramento_relatorio()` imprime a taxa de satisfação e o tempo total.

## 2. Escalonador

Arquivos: [`src/escalonador/escalonador.h`](../src/escalonador/escalonador.h), [`src/escalonador/escalonador.c`](../src/escalonador/escalonador.c).

### As três peças

1. **`ucontext`** — cada thread tem sua "foto" da CPU e sua pilha de 64 KB (`TAM_PILHA`).
   - `getcontext()` tira a foto do estado atual;
   - `makecontext()` prepara uma foto nova (função + pilha);
   - `swapcontext(a, b)` salva o estado em `a` e carrega `b` — é a troca de contexto propriamente dita.
2. **`SIGALRM` + `setitimer`** — um temporizador dispara a cada `QUANTUM_MS` (10 ms). O tratador do sinal faz `swapcontext` de volta para o escalonador. É assim que a thread perde a CPU sem querer: o equivalente à interrupção de relógio de um SO real.
3. **Máscara de sinal** — enquanto o escalonador roda, o `SIGALRM` fica **bloqueado**; ao entrar numa thread, ele é desbloqueado. Sem isso o sinal poderia cair no meio de uma troca e corromper o estado.

### TCB (`tcb_t`)

Guarda tudo o que o escalonador precisa saber de uma thread enquanto ela não está rodando: id, estado (`PRONTA`, `DORMINDO`, `TERMINADA`), peso, créditos restantes no turno, hora de acordar, nome, função/argumento, nível de seção atômica, contexto e pilha.

### Criação de threads e o trampolim

`thread_cria()` prepara o contexto com `makecontext` apontando para `trampolim()`, e não direto para a função da thread, por dois motivos:

- `makecontext` só repassa argumentos `int`; um ponteiro (o `arg`) não cabe de forma portátil. O trampolim lê `funcao` e `arg` do TCB.
- Quando a função da thread retorna, o trampolim chama `thread_termina()`. Quem escreve a thread só precisa dar `return`.

Também em `thread_cria()`, o `SIGALRM` é removido da máscara do contexto da thread (`sigdelset`): a thread precisa rodar com o sinal desbloqueado, senão nunca sofreria preempção. Como `swapcontext` salva e restaura a máscara junto com o resto do contexto, a troca de máscaras entre escalonador e thread acontece sozinha.

### Preempção

`trata_alarme()` é chamado pelo kernel **dentro da thread que estava rodando**. O `swapcontext` salva a thread exatamente onde ela estava (inclusive dentro do próprio tratador) e volta para o escalonador. Quando a thread for escolhida de novo, a execução retorna para dentro do tratador, ele termina normalmente e o kernel devolve a thread ao ponto em que foi interrompida.

O tratador é instalado com `SA_RESTART`: se o sinal interromper uma chamada de sistema (`read`, `open`…), o kernel a repete em vez de devolver `EINTR`.

### `cede_processador`, `thread_dorme`, `thread_termina`

- **`cede_processador()`** devolve voluntariamente o resto do quantum. O bloqueio do `SIGALRM` em volta do `swapcontext` não é detalhe: sem ele, o sinal pode chegar no meio da própria troca, o tratador faz um segundo `swapcontext` por cima do primeiro e o estado da thread fica corrompido — o programa trava sem dar erro. Depois da troca, a máscara em vigor seria a do escalonador; por isso a função restaura a máscara que a thread tinha antes, o que também preserva uma seção atômica em volta da chamada.
- **`thread_dorme(ms)`** marca a thread como `DORMINDO`, anota `acordar_em` e volta ao escalonador, com a mesma proteção. Diferente de `sleep`, não para o processo: as outras threads continuam rodando. Fora de thread (`atual < 0`) ela cai em `nanosleep`.
- **`thread_termina()`** usa `setcontext` em vez de `swapcontext`, porque não há motivo para salvar o estado de quem nunca mais vai rodar. Não retorna, então a máscara não precisa ser restaurada.

Mesmo com preempção, vale chamar `cede_processador()` quando a thread não tem o que fazer (fila vazia, esperando o cliente parar): ela devolve o resto do quantum em vez de queimar CPU.

### Seção atômica

`entra_atomico()` / `sai_atomico()` bloqueiam e desbloqueiam o `SIGALRM` — a mesma ideia de "desabilitar interrupções" de um SO, e não um mutex. Podem ser aninhadas.

O contador de aninhamento é **por thread** (campo `nivel_atomico` do TCB; fora de thread usa-se `nivel_main`). Se fosse uma variável única, uma thread em seção atômica alteraria o contador das outras, e alguém acabaria com o `SIGALRM` bloqueado para sempre — ou seja, sem preempção nenhuma. Um `sai_atomico()` sobrando é ignorado.

### Política

Round-robin circular com peso (`escolhe_proxima()`):

- Uma thread de peso `P` recebe `P` quanta seguidos antes de passar a vez (`creditos = peso - 1` ao ser escolhida).
- Se a thread atual ainda tem crédito e continua pronta, ela segue.
- Senão, o laço começa em `i = 1` a partir da atual; a atual só é reavaliada por último (`i == n_threads`), o que garante o rodízio.
- Devolve `-1` se ninguém está pronto; o laço principal então cochila 1 ms (`escalonador_cochila`) em vez de girar à toa.

**Ajuste de desempenho:** o Atendente deve nascer com peso maior que a Recepção, porque é ele quem determina a taxa de satisfação. Os pesos são o 4.º argumento de `thread_cria()`.

### Laço principal (`escalonador_executa`)

A cada volta:

1. esvazia o teclado (laço, para o `s` não ficar atrás de outras teclas) e liga `parar` se vier `s`/`S`;
2. acorda as threads cujo horário chegou;
3. sai se nenhuma thread está viva;
4. escolhe a próxima pela política;
5. troca de contexto para ela. A thread roda até ceder, dormir, terminar ou levar um `SIGALRM`.

Ao sair, desliga o temporizador, restaura a máscara original e o terminal.

## 3. Fila de clientes

Arquivos: [`src/atendimento/fila.h`](../src/atendimento/fila.h), [`src/atendimento/fila.c`](../src/atendimento/fila.c).

- Vetor fixo de `FILA_CAPACIDADE = 100` clientes (sem `malloc`).
- **Paciência:** prioridade alta = `X/2`, baixa = `X` (`fila_paciencia_ms`).
- **Prazo:** na inserção, `prazo_ms = chegada_ms + paciência`; `ordem` é uma senha crescente usada só para desempate.
- **Política de retirada: menor prazo primeiro (EDF).** `fila_retira` varre a fila inteira e entrega o cliente de menor prazo; em empate, o que chegou antes. Clientes de prioridade alta (prazo mais curto) passam à frente, o que favorece a satisfação, e um cliente de prioridade baixa que já esperou bastante também chega ao menor prazo, então não há inanição.
- **Remoção O(1):** o último elemento ocupa a posição de quem saiu. A ordem do vetor não importa, porque toda retirada varre a fila de novo.
- **Sincronização:** inserção e retirada rodam em seção atômica. As threads são de usuário numa única thread do SO, então bloquear o `SIGALRM` basta.
- **Satisfação:** `cliente_satisfeito()` devolve 1 se `fim_ms − chegada_ms <= paciência`. O `fim_ms` deve vir de `tempo_agora_ms()`, a mesma base da chegada.

## 4. Recepção

Arquivos: [`src/atendimento/recepcao.h`](../src/atendimento/recepcao.h), [`src/atendimento/recepcao.c`](../src/atendimento/recepcao.c).

### Funcionamento da thread (`recepcao_thread`)

1. Cria (ou abre) os semáforos nomeados `/sem_atend` e `/sem_block`, ambos com valor inicial 1, e liga `semaforos_prontos`.
2. Enquanto `N == 0` ou `criados < N`:
   - para se `deve_parar()` (pedido via `recepcao_para()` ou, com `N = 0`, a tecla `s`);
   - se a fila tem 100 clientes, dorme 1 ms (`thread_dorme`) e tenta de novo, em vez de girar em laço;
   - senão, cria um cliente (`cria_cliente`).
3. Liga `finalizada` (e `erro`, se saiu por falha).

Como só a Recepção insere, a fila não enche entre o teste `fila_cheia()` e a inserção.

### Criação de um cliente (`cria_cliente`)

1. `cria_processo_cliente()`: `fork` + `execl("./cliente")`. No filho, a máscara de sinais é limpa antes do `exec`, porque ele herda o `SIGALRM` bloqueado.
2. Hora de chegada = `tempo_agora_ms()` logo após o `fork` (o enunciado diz que a chegada é o momento da criação). Como a pausa de fila cheia acontece antes, o cliente não é prejudicado por ela.
3. `espera_cliente_suspender()`: espera o `SIGSTOP`.
4. `le_demanda()`: lê e apaga `demanda.txt`.
5. Sorteia a prioridade (50% / 50%) e insere na fila; incrementa `criados`.

Qualquer falha mata o cliente com `mata_cliente()` (`SIGKILL` + `waitpid`), para não sobrar processo nem zumbi.

### Por que não bloquear

`waitpid` bloqueante pararia **o processo inteiro** — e com ele todas as threads de usuário, inclusive o Atendente. Por isso `espera_cliente_suspender()` usa `waitpid(..., WUNTRACED | WNOHANG)` e chama `cede_processador()` entre as tentativas. Há um timeout de `CLIENTE_TIMEOUT_MS` (5 s) caso o cliente nunca se suspenda (por exemplo, `./cliente` errado). Valores de retorno: `0` suspenso, `-1` erro/timeout, `1` mandaram parar (cliente já morto).

### Chamadas de biblioteca em threads preemptáveis

Uma preempção no meio de `malloc`, `fork` ou `printf` deixaria um lock interno do libc preso, e a próxima thread que usasse a mesma função travaria para sempre. Por isso:

- o `fork` roda em seção atômica;
- `demanda.txt` é lido com `open`/`read` (o `fopen` faz `malloc`);
- os avisos de erro (`avisa`) são impressos em seção atômica;
- o sorteio (`prox_bit`) chama `rand()` em seção atômica, porque `rand` guarda estado global.

### Um cliente por vez

Todos os clientes usam o mesmo `demanda.txt`. A Recepção só cria o próximo depois de ler e apagar o arquivo do anterior.

### Campos da `RECEPCAO` lidos pelo Atendente

| Campo | Significado |
|---|---|
| `semaforos_prontos` | `sem_atend` e `sem_block` já estão abertos |
| `finalizada` | a Recepção terminou |
| `erro` | terminou por falha |
| `criados` | quantos clientes já entraram na fila |
| `sem_atend`, `sem_block` | semáforos já abertos (não precisa de `sem_open` de novo) |

## 5. Cliente

Arquivo: [`cliente.c`](../cliente.c) (fornecido pelo professor, sem alterações).

1. Sorteia o tempo de atendimento: 10% → 15, 30% → 5, 60% → 1.
2. Escreve o número em `demanda.txt` e se suspende com `raise(SIGSTOP)`.
3. Ao ser acordado (`SIGCONT`), faz `sem_wait(/sem_atend)`, `usleep(tempo)` e `sem_post`.

Observação: `usleep` recebe **microssegundos**, então o "tempo" real do cliente é de 1 a 15 µs.

## 6. Teclado e encerramento

### Teclado ([`teclado.c`](../src/input-output/teclado.c))

- `teclado_init()` desliga `ICANON` e `ECHO` (não espera ENTER, não ecoa), põe `VMIN = VTIME = 0` e `O_NONBLOCK` no stdin. Se o stdin não for um terminal (pipe, testes), não faz nada.
- Registra `teclado_restaura()` com `atexit` e um tratador de `SIGINT`: sem isso, um Ctrl+C deixaria o terminal sem eco, parecendo travado.
- `teclado_tecla()` devolve a tecla ou `-1`, sem bloquear.

### Encerramento ([`encerramento.c`](../src/input-output/encerramento.c))

- `encerramento_inicia()` deve ser chamado no começo do `main`, antes de criar as threads.
- `encerramento_taxa(atendidos, satisfeitos)` divide por **atendidos**, e não por clientes criados. O enunciado manda, no caso da tecla `s`, considerar "apenas os clientes que foram atendidos (ignora-se os que ficaram na fila)". Negativos viram 0, `satisfeitos > atendidos` é limitado a 100% e 0 atendidos dá 0%, sem divisão por zero.
- `encerramento_relatorio()` imprime atendidos, satisfeitos, taxa e tempo total.

O módulo não depende do resto do projeto além de `tempo_agora_ms()`.

## 7. Integração (main do Atendimento)

No `main`, depois de `escalonador_init()`:

```c
long n, x;  FILA fila;  RECEPCAO r;
if (recepcao_le_parametros(argc, argv, &n, &x) != 0) return 1;
encerramento_inicia();
fila_inicia(&fila, x);
recepcao_inicia(&r, n, &fila);
thread_cria(recepcao_thread, &r, "recepcao", 1);
/* thread_cria(atendente_thread, ..., "atendente", 3);  peso maior */
escalonador_executa();
recepcao_descarta_fila(&fila);   // só se sobrou gente (caso do 's')
recepcao_remove_semaforos();
encerramento_relatorio(atendidos, satisfeitos);
```

Regras que o Atendente precisa respeitar:

- **Fim do atendimento:** usar `tempo_agora_ms()` como `fim_ms` em `cliente_satisfeito()`.
- **Término:** com `N` finito, acabar quando `r.finalizada` estiver ligado, a fila estiver vazia e ele tiver atendido `r.criados` clientes. Checar também `r.erro`.
- **Nunca bloquear de verdade:** usar `sem_trywait` / `waitpid(..., WNOHANG)` com `cede_processador()` entre as tentativas.
- **Recolher o cliente:** `waitpid` depois que ele termina, senão vira zumbi.
- **`fila_retira` libera a vaga no início do atendimento**, então a Recepção já pode criar o próximo cliente.
- **Tecla `s` (N = 0):** esvaziar o LNG antes de encerrar, acordando o Analista quantas vezes for preciso.

## 8. Testes

Arquivo: [`tests/teste_recepcao.c`](../tests/teste_recepcao.c). Roda sobre o escalonador real, com uma thread `consumidor` fazendo o papel do Atendente (acorda o cliente e espera-o terminar).

| Teste | O que verifica |
|---|---|
| `teste_fila` | ordem de retirada por prazo e desempate, limite de 100, regra de satisfação (`<=`) |
| `teste_parametros` | validação de `N` e `X` (vazio, lixo, negativos) |
| `teste_n_finito` | 40 clientes criados e consumidos |
| `teste_n_zero_fila_cheia` | `N = 0`: pausa em 100, retoma ao abrir vaga, para |
| `teste_tecla_s` | parada via `escalonador_pede_parada()` (o que a tecla faz) |
| `teste_sem_cliente` | falha limpa quando `./cliente` não existe |

Ao fim de cada teste, `sem_filhos()` confere que não sobrou filho vivo, suspenso ou zumbi, nem `demanda.txt`.

## 9. Pendências e inconsistências conhecidas

- **Atendente, `main` e Analista não existem** (`atendente.c/.h` e `atendimento.c` estão vazios; `analista.c` não está no repositório). Por isso `make` / `make all` falha no link.
- **Gerador de números:** o README diz que o sorteio usa "um gerador próprio em vez de `rand()`", mas `prox_bit()` usa `rand()` (protegido por seção atômica), e o campo `RECEPCAO.semente` não é usado.
- **Comentário antigo no escalonador:** a versão anterior citava um `atomico.h` "da Pessoa 2"; esse arquivo não existe, a seção atômica é a do próprio escalonador.
