#ifndef ENCERRAMENTO_H
#define ENCERRAMENTO_H

/* Encerramento: taxa de satisfacao (satisfeitos / ATENDIDOS) e tempo total.
   Divide por atendidos por causa da regra da tecla 's' (ver docs/). */

/* Marca o inicio da contagem. Chamar no comeco do main, antes de
   criar as threads.                                                 */
void encerramento_inicia(void);

/* Tempo decorrido desde encerramento_inicia(), em ms.               */
long encerramento_tempo_total_ms(void);

/* Taxa de satisfacao em porcentagem (0.0 a 100.0).
   Com 0 atendidos devolve 0.0, sem divisao por zero.                */
double encerramento_taxa(long atendidos, long satisfeitos);

/* Imprime o relatorio final na tela.                                */
void encerramento_relatorio(long atendidos, long satisfeitos);

#endif
