#ifndef _KERNEL_ABI_
#define _KERNEL_ABI_

/*************************** ABI do kernel na ROM ***************************
 * O kernel (despachante, saida de processo e tratador de IRQ) e emitido em
 * assembly no fim da BIOS quando ela e compilada com -k. So os enderecos da
 * tabela de saltos abaixo sao fixos; as rotinas ficam logo apos o codigo da
 * BIOS e a tabela salta para elas.
 *
 *   0x11FD : JUMP despachante   (chamado pelo SO via swRunProcess(pid))
 *   0x11FE : JUMP saida         (RA inicial de todo processo)
 *   0x11FF : JUMP tratador IRQ  (vetor fixo do hardware, ver constants.vh)
 ****************************************************************************/
#define BIOS_BASE_ADDRESS      0x1000
#define BIOS_ROM_WORDS         512
#define KERNEL_TABLE_FIRST     (BIOS_ROM_WORDS - 3)          /* indice na ROM */
#define KERNEL_DISPATCH_ADDR   (BIOS_BASE_ADDRESS + 0x1FD)   /* 0x11FD */
#define KERNEL_EXIT_ADDR       (BIOS_BASE_ADDRESS + 0x1FE)   /* 0x11FE */
#define KERNEL_IRQ_VECTOR      (BIOS_BASE_ADDRESS + 0x1FF)   /* 0x11FF */

/*************************** Memoria do kernel (DRAM) ************************/
#define PCB_BASE               0x2400   /* PCB do pid em PCB_BASE + pid*PCB_WORDS */
#define PCB_WORDS              32
#define MAX_PROCESSES          10

#define KV_CURRENT_PCB         0x2540   /* ponteiro para o PCB em execucao      */
#define KV_OS_RA               0x2541   /* retorno do despachante para o SO     */
#define KV_SCRATCH             0x2542   /* rascunho do tratador de IRQ          */

/*************************** Campos do PCB ***********************************/
#define PCB_STATE              0
#define PCB_PC                 1
#define PCB_R3                 2        /* configuracao de E/S (por processo)  */
#define PCB_FP                 3        /* R29 */
#define PCB_SP                 4        /* R30 */
#define PCB_RA                 5        /* R31 */
#define PCB_REG(n)             ((n) + 2) /* R4..R26 -> palavras 6..28          */
#define PCB_ENTRY              29       /* base do slot na iram                 */
#define PCB_HD_ADDR            30       /* endereco do programa no HD           */
#define PCB_SIZE               31       /* tamanho em palavras                  */

#define PCB_STATE_FREE         0
#define PCB_STATE_READY        1
#define PCB_STATE_RUNNING      2
#define PCB_STATE_TERMINATED   3

/* Registradores */
#define KERNEL_REG             27       /* reservado ao kernel / EPC da IRQ     */
#define SAVED_FP_REGISTER      28       /* FP do SO durante o processo          */
#define FIRST_TEMP_REGISTER    4
#define LAST_TEMP_REGISTER     26

#endif
