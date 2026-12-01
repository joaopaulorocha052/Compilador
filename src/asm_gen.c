#include <stdio.h>
#include <stdlib.h>
#include <code_gen.h>
#include <string.h>
#include "symbol_table.h"
#include "utils.h"
#include "kernel_abi.h"

#define MAX_OPERATION 1024   /* igual ao tamanho do slot do SO na iram */

/* Numero maximo de labels. Os ultimos indices ficam reservados ao gerador;
 * os labels do code_gen usam 0..LABEL_FIRST_RESERVED-1. */
#define MAX_LABELS           512
#define LABEL_K_RETURN_OS    (MAX_LABELS - 6)   /* kernel (-k): volta ao SO      */
#define LABEL_K_IRQ          (MAX_LABELS - 5)   /* kernel (-k): tratador de IRQ  */
#define LABEL_K_EXIT         (MAX_LABELS - 4)   /* kernel (-k): saida de processo*/
#define LABEL_K_DISPATCH     (MAX_LABELS - 3)   /* kernel (-k): despachante      */
#define LABEL_STARTUP        (MAX_LABELS - 2)
#define LABEL_MAIN           (MAX_LABELS - 1)
#define LABEL_FIRST_RESERVED LABEL_K_RETURN_OS

extern HashTable* table;
extern int compilation_base_address;
extern int ram_base_address;
extern int emit_low_level_lib;
extern int emit_return_mode;   /* -r: main termina com JR RA (processo chamado pelo SO) */
extern int emit_kernel;        /* -k: emite o kernel e a tabela de saltos no fim da BIOS */

/* O compilador usa R4-R26; R27 e do kernel/IRQ, R28 guarda o FP do SO durante
 * o processo e R29/R30/R31 sao FP/SP/RA. Ver kernel_abi.h. */

int label_position[MAX_LABELS];
char current_function_scope[SCOPE_NAME_SIZE] = "global";

int label_frame_offset[MAX_LABELS];
int label_sp[MAX_LABELS];

int call_target[MAX_OPERATION];
int call_count = 0;

AsmOperation operation_list[MAX_OPERATION];

int current_sp = 0;
int current_fp = 0;
int current_local_offset = 0;
int current_frame_offset = 0;

int current_func_prologue_idx = -1;

int current_param_count = 0;
int pending_param_regs[MAX_OPERATION];

int current_list_position;

int get_new_register()
{
    static int returned_register = 4;

    if(returned_register >= 27) returned_register = 4;

    return returned_register++;
}

AsmOperand reg(int register_operand){
    return (AsmOperand) {.operand=register_operand, .type=ASM_REGISTER};
}

AsmOperand num(int number_operand){
return (AsmOperand) {.operand=number_operand, .type=ASM_NUMBER};
}

AsmOperation emit_operation(ASM_OPERATION op_type, AsmOperand operand1, AsmOperand operand2, AsmOperand operand3)
{
    AsmOperation temp = (AsmOperation) {.asm_operation_type=op_type, .operands={operand1, operand2, operand3}, .msg = NULL};

    if (current_list_position >= MAX_OPERATION) {
        fprintf(stderr,
            "ERRO FATAL: o programa gerou mais de %d instrucoes "
            "(MAX_OPERATION). Aumente MAX_OPERATION em asm_gen.c.\n",
            MAX_OPERATION);
        exit(1);
    }

    operation_list[current_list_position] = temp;
    current_list_position++;

    // if (op_type == ASM_JUMP || op_type == ASM_JAL || op_type == ASM_JR ||
    //     op_type == ASM_BEQ  || op_type == ASM_BNE) {
    //     operation_list[current_list_position] =
    //         (AsmOperation){ .asm_operation_type = ASM_NOP,
    //                         .operands = {reg(0), reg(0), reg(0)}, .msg = NULL };
//     current_list_position++;
    // }
    return temp;
}

void print_op_list(){
    for(int i=0; i<current_list_position; i++){
        print_asm_operation(operation_list[i]);
    }
}


static int symbol_kind_flag(char* name, char* scope)
{
    HashItem* item = search_item(table, name, scope);
    if (item == NULL) item = search_item(table, name, "global");
    return (item != NULL) ? item->qnt_param : 0;
}

static int emit_vector_base_address(char* name, char* scope)
{
    HashItem* item = search_item(table, name, scope);
    int base = (item != NULL) ? FRAME_POINTER : 0;
    mem_offset_t off = get_symbol_offset(table, name, scope);

    if (symbol_kind_flag(name, scope) == 2) {
        int ptr_reg = get_new_register();
        emit_operation(ASM_LW, reg(ptr_reg), reg(base), num(off));
        return ptr_reg;
    } else {
        int base_reg = get_new_register();
        emit_operation(ASM_ADDI, reg(base_reg), reg(base), num(off));
        return base_reg;
    }
}

static int emit_binary_op(ASM_OPERATION asm_op, struct Quadrupla quad)
{
    int reg1 = get_new_register();
    int reg2 = get_new_register();
    int result_reg = get_new_register();
    int count = 0;

    if (quad.addr2.type == INT_NUM) {
        emit_operation(ASM_ADDI, reg(reg1), reg(0), num(quad.addr2.value.int_num));
    } else {
        HashItem* item2 = search_item(table, quad.addr2.value.name, current_function_scope);
        int base2 = (item2 != NULL) ? FRAME_POINTER : 0;
        mem_offset_t offset1 = get_symbol_offset(table, quad.addr2.value.name, current_function_scope);
        emit_operation(ASM_LW, reg(reg1), reg(base2), num(offset1));
    }
    count++;

    if (quad.addr3.type == INT_NUM) {
        emit_operation(ASM_ADDI, reg(reg2), reg(0), num(quad.addr3.value.int_num));
    } else {
        HashItem* item3 = search_item(table, quad.addr3.value.name, current_function_scope);
        int base3 = (item3 != NULL) ? FRAME_POINTER : 0;
        mem_offset_t offset2 = get_symbol_offset(table, quad.addr3.value.name, current_function_scope);
        emit_operation(ASM_LW, reg(reg2), reg(base3), num(offset2));
    }
    count++;

    emit_operation(asm_op, reg(result_reg), reg(reg1), reg(reg2));
    count++;

    HashItem* dest_item = search_item(table, quad.addr1.value.name, current_function_scope);
    int dest_base = (dest_item != NULL) ? FRAME_POINTER : 0;
    mem_offset_t dest_offset = get_symbol_offset(table, quad.addr1.value.name, current_function_scope);
    emit_operation(ASM_SW, reg(result_reg), reg(dest_base), num(dest_offset));
    count++;

    return count;
}

/* Aborta com erro claro se o code_gen gerou mais labels do que a tabela comporta. */
static void check_label(int label)
{
    if (label < 0 || label >= LABEL_FIRST_RESERVED) {
        fprintf(stderr,
            "ERRO FATAL: label %d fora da tabela (maximo %d labels de usuario). "
            "Aumente MAX_LABELS em asm_gen.c.\n",
            label, LABEL_FIRST_RESERVED);
        exit(1);
    }
}

AsmOperation translate_quad(struct Quadrupla quad)
{
    mem_offset_t temp_offset;
    switch (quad.type)
    {
        case Q_LABEL:
            check_label(quad.addr1.value.int_num);
            label_position[quad.addr1.value.int_num] = current_list_position;

            if (label_frame_offset[quad.addr1.value.int_num] == -1) {
                label_frame_offset[quad.addr1.value.int_num] = current_frame_offset;
                label_sp[quad.addr1.value.int_num] = current_sp;
            }
            break;
        case Q_GOTO: {
            int target_label = quad.addr1.value.int_num;
            check_label(target_label);

            emit_operation(ASM_JUMP, num(0), num(0), num(target_label));
            break;
        }
        case Q_PARAM: {

            int param_reg;

            if (quad.addr1.type == INT_NUM) {
                param_reg = get_new_register();
                emit_operation(ASM_ADDI, reg(param_reg), reg(0), num(quad.addr1.value.int_num));
            } else {
                char* arg_name = quad.addr1.value.name;

                if (symbol_kind_flag(arg_name, current_function_scope) != 0) {

                    param_reg = emit_vector_base_address(arg_name, current_function_scope);
                } else {
                    param_reg = get_new_register();
                    HashItem* arg_item = search_item(table, arg_name, current_function_scope);
                    int arg_base = (arg_item != NULL) ? FRAME_POINTER : 0;
                    mem_offset_t arg_offset = get_symbol_offset(table, arg_name, current_function_scope);
                    emit_operation(ASM_LW, reg(param_reg), reg(arg_base), num(arg_offset));
                }
            }

            pending_param_regs[current_param_count] = param_reg;
            current_param_count++;
            break;
        }

        case Q_CALL: {

            emit_operation(ASM_SW, reg(FRAME_POINTER), reg(STACK_POINTER), num(0));

            for (int p = 0; p < current_param_count; p++) {
                emit_operation(ASM_SW, reg(pending_param_regs[p]), reg(STACK_POINTER), num(3 + p));
            }
            current_param_count = 0;

            HashItem* dest_item = search_item(table, quad.addr2.value.name, current_function_scope);
            if (dest_item == NULL) {

                dest_item = search_item(table, quad.addr2.value.name, "global");
            }
            int dest_is_global = (dest_item != NULL && strcmp(dest_item->scope, "global") == 0);
            mem_offset_t dest_offset = get_symbol_offset(table, quad.addr2.value.name, current_function_scope);

            int dest_addr_reg = get_new_register();
            if (dest_is_global) {

                emit_operation(ASM_ADDI, reg(dest_addr_reg), reg(0), num(dest_offset));
            } else {

                emit_operation(ASM_ADDI, reg(dest_addr_reg), reg(FRAME_POINTER), num(dest_offset));
            }

            emit_operation(ASM_SW, reg(dest_addr_reg), reg(STACK_POINTER), num(2));

            mem_offset_t func_entry = get_symbol_offset(table, quad.addr1.value.name, "global");
            call_target[call_count] = func_entry;
            emit_operation(ASM_JAL, num(0), num(0), num(call_count));
            operation_list[current_list_position-1].msg = strdup(quad.addr1.value.name);
            call_count++;

            break;
        }

        case Q_PARAM_END:

            break;

        case Q_INIT:

            if(search_item(table, quad.addr1.value.name, current_function_scope) == NULL) {
                insert_item(table, quad.addr1.value.name, current_function_scope, 0, VAR, INT_EXP, 0);
            }

            if(strcmp(current_function_scope, "global") == 0)
            {
                add_offset_to_symbol(table, quad.addr1.value.name, current_function_scope, current_local_offset);
                current_local_offset++;
                emit_operation(ASM_ADDI, reg(STACK_POINTER), reg(STACK_POINTER), num(1));
                current_sp++;
            }
            else{
                add_offset_to_symbol(table, quad.addr1.value.name, current_function_scope, current_frame_offset);
                current_frame_offset++;
            }
            break;

        case Q_INITVET: {
            HashItem* vet_item = search_item(table, quad.addr1.value.name, current_function_scope);
            if(vet_item == NULL) {
                insert_item(table, quad.addr1.value.name, current_function_scope, 0, VAR, INT_EXP, 1);
            } else {

                vet_item->qnt_param = 1;
            }

            if(strcmp(current_function_scope, "global") == 0)
            {
                add_offset_to_symbol(table, quad.addr1.value.name, current_function_scope, current_local_offset);
                current_local_offset += quad.addr2.value.int_num;
                emit_operation(ASM_ADDI, reg(STACK_POINTER), reg(STACK_POINTER), num(quad.addr2.value.int_num));
                current_sp += quad.addr2.value.int_num;
            }
            else{
                add_offset_to_symbol(table, quad.addr1.value.name, current_function_scope, current_frame_offset);
                current_frame_offset += quad.addr2.value.int_num;
            }
            break;
        }
        case Q_ASSIGN: {
            int current_pointer;
            HashItem* temp_hash_item = search_item(table, quad.addr1.value.name, current_function_scope);
 
            if(temp_hash_item != NULL) {
                current_pointer = FRAME_POINTER;
            } else {
                current_pointer = 0;
            }
 
            int new_reg = get_new_register();
            mem_offset_t offset = get_symbol_offset(table, quad.addr1.value.name, current_function_scope);
 
            if(quad.addr2.type == NAME) {
                if(quad.addr3.type != VAZIO){

                    int base_reg = emit_vector_base_address(quad.addr2.value.name, current_function_scope);
 
                    int index_reg = get_new_register();
                    if (quad.addr3.type == INT_NUM) {
                        emit_operation(ASM_ADDI, reg(index_reg), reg(0), num(quad.addr3.value.int_num));
                    } else {
                        HashItem* index_hash_item = search_item(table, quad.addr3.value.name, current_function_scope);
                        int index_pointer = (index_hash_item != NULL) ? FRAME_POINTER : 0;
                        mem_offset_t index_offset = get_symbol_offset(table, quad.addr3.value.name, current_function_scope);
                        emit_operation(ASM_LW, reg(index_reg), reg(index_pointer), num(index_offset));
                    }
 
                    int addr_reg = get_new_register();
                    emit_operation(ASM_ADD, reg(addr_reg), reg(base_reg), reg(index_reg));
 
                    emit_operation(ASM_LW, reg(new_reg), reg(addr_reg), num(0));
                    emit_operation(ASM_SW, reg(new_reg), reg(current_pointer), num(offset));
                }
                else{
 
                    int source_pointer;
                    HashItem* source_hash_item = search_item(table, quad.addr2.value.name, current_function_scope);
 
                    if(source_hash_item != NULL) {
                        source_pointer = FRAME_POINTER;
                    } else {
                        source_pointer = 0;
                    }
 
                    mem_offset_t assign_offset = get_symbol_offset(table, quad.addr2.value.name, current_function_scope);
 
                    emit_operation(ASM_LW, reg(new_reg), reg(source_pointer), num(assign_offset));
                    emit_operation(ASM_SW, reg(new_reg), reg(current_pointer), num(offset));
                }
            } else {
 
                emit_operation(ASM_ADDI, reg(new_reg), reg(0), num(quad.addr2.value.int_num));
                emit_operation(ASM_SW, reg(new_reg), reg(current_pointer), num(offset));
            }
 
            break;
        }
        case Q_PARAM_VET: {

            HashItem* param_item = search_item(table, quad.addr1.value.name, current_function_scope);
            if(param_item == NULL) {
                insert_item(table, quad.addr1.value.name, current_function_scope, 0, VAR, INT_EXP, 2);
            } else {

                param_item->qnt_param = 2;
            }

            add_offset_to_symbol(table, quad.addr1.value.name, current_function_scope, current_frame_offset);
            current_frame_offset++;
            break;
        }
        case Q_ASSIGN_VET: {
            int base_reg = emit_vector_base_address(quad.addr1.value.name, current_function_scope);

            int index_reg = get_new_register();
            if (quad.addr2.type == INT_NUM) {
                emit_operation(ASM_ADDI, reg(index_reg), reg(0), num(quad.addr2.value.int_num));
            } else {
                HashItem* idx_item = search_item(table, quad.addr2.value.name, current_function_scope);
                int idx_base = (idx_item != NULL) ? FRAME_POINTER : 0;
                mem_offset_t idx_offset = get_symbol_offset(table, quad.addr2.value.name, current_function_scope);
                emit_operation(ASM_LW, reg(index_reg), reg(idx_base), num(idx_offset));
            }

            int addr_reg = get_new_register();
            emit_operation(ASM_ADD, reg(addr_reg), reg(base_reg), reg(index_reg));

            int val_reg = get_new_register();
            if (quad.addr3.type == INT_NUM) {
                emit_operation(ASM_ADDI, reg(val_reg), reg(0), num(quad.addr3.value.int_num));
            } else {
                HashItem* val_item = search_item(table, quad.addr3.value.name, current_function_scope);
                int val_base = (val_item != NULL) ? FRAME_POINTER : 0;
                mem_offset_t val_offset = get_symbol_offset(table, quad.addr3.value.name, current_function_scope);
                emit_operation(ASM_LW, reg(val_reg), reg(val_base), num(val_offset));
            }

            emit_operation(ASM_SW, reg(val_reg), reg(addr_reg), num(0));
            break;
        }
        case Q_SOMA:
            emit_binary_op(ASM_ADD, quad);
            break;
        case Q_SUB:
            emit_binary_op(ASM_SUB, quad);
            break;
        case Q_MULT:
            emit_binary_op(ASM_MULT, quad);
            break;
        case Q_DIV:
            emit_binary_op(ASM_DIV, quad);
            break;
        case Q_IGUAL:
            emit_binary_op(ASM_EQ, quad);
            break;
        case Q_DIFF:
            emit_binary_op(ASM_NEQ, quad);
            break;
        case Q_MAIOR:
            emit_binary_op(ASM_GT, quad);
            break;
        case Q_MAIOR_Q:
            emit_binary_op(ASM_GTE, quad);
            break;
        case Q_MENOR:
            emit_binary_op(ASM_LT, quad);
            break;
        case Q_MENOR_Q:
            emit_binary_op(ASM_LTE, quad);
            break;
        case Q_IF:
            int temp_reg1 = get_new_register();

            if (quad.addr1.type == INT_NUM) {

                emit_operation(ASM_ADDI, reg(temp_reg1), reg(0), num(quad.addr1.value.int_num));
            } else {

                mem_offset_t offset = get_symbol_offset(table, quad.addr1.value.name, current_function_scope);
                emit_operation(ASM_LW, reg(temp_reg1), reg(FRAME_POINTER), num(offset));
            }

            int label_number = quad.addr2.value.int_num;
            check_label(label_number);

            emit_operation(ASM_BEQ, reg(temp_reg1), reg(0), num(label_number));
            break;
        case Q_RETURN: {

            int value_reg = get_new_register();
            if (quad.addr1.type == INT_NUM) {
                emit_operation(ASM_ADDI, reg(value_reg), reg(0), num(quad.addr1.value.int_num));
            } else {
                mem_offset_t value_offset = get_symbol_offset(table, quad.addr1.value.name, current_function_scope);
                emit_operation(ASM_LW, reg(value_reg), reg(FRAME_POINTER), num(value_offset));
            }

            int dest_addr_reg = get_new_register();
            emit_operation(ASM_LW, reg(dest_addr_reg), reg(FRAME_POINTER), num(2));
            operation_list[current_list_position-1].msg = strdup("return");

            emit_operation(ASM_SW, reg(value_reg), reg(dest_addr_reg), num(0));

            int return_addr_reg = get_new_register();
            emit_operation(ASM_LW, reg(return_addr_reg), reg(FRAME_POINTER), num(1));

            int saved_fp_reg = get_new_register();
            emit_operation(ASM_LW, reg(saved_fp_reg), reg(FRAME_POINTER), num(0));

            emit_operation(ASM_ADD, reg(STACK_POINTER), reg(FRAME_POINTER), reg(0));
            current_sp = current_fp;

            emit_operation(ASM_ADD, reg(FRAME_POINTER), reg(saved_fp_reg), reg(0));

            emit_operation(ASM_JR, reg(return_addr_reg), num(0), num(0));

            break;
        }

        case Q_FUNCLABEL: {

            add_offset_to_symbol(table, quad.addr1.value.name, "global", current_list_position);

            emit_operation(ASM_ADD, reg(FRAME_POINTER), reg(STACK_POINTER), reg(0));
            operation_list[current_list_position-1].msg = strdup(quad.addr1.value.name);

            current_fp = current_sp;

            emit_operation(ASM_SW, reg(RETURN_ADDRESS_POINTER), reg(FRAME_POINTER), num(1));

            current_sp += 3;
            current_func_prologue_idx = current_list_position;
            emit_operation(ASM_ADDI, reg(STACK_POINTER), reg(STACK_POINTER), num(3));

            current_frame_offset = 3;

            memset(current_function_scope, 0, SCOPE_NAME_SIZE);
            strcpy(current_function_scope, quad.addr1.value.name);
            break;
        }

        case Q_FUNCEND: {
            if (current_func_prologue_idx != -1) {
                operation_list[current_func_prologue_idx].operands[2] = num(current_frame_offset);
                current_func_prologue_idx = -1;
            }

            int is_main = (strcmp(quad.addr1.value.name, "main") == 0);

            if (is_main) {

                if (emit_return_mode) {
                    /* Processo chamado por swRunProcess (-r): volta ao SO usando o RA
                     * salvo no prologue. FP e SP sao restaurados por swRunProcess. */
                    int main_return_addr_reg = get_new_register();
                    emit_operation(ASM_LW, reg(main_return_addr_reg), reg(FRAME_POINTER), num(1));
                    emit_operation(ASM_JR, reg(main_return_addr_reg), num(0), num(0));
                } else {
                    emit_operation(ASM_ADD, reg(STACK_POINTER), reg(FRAME_POINTER), reg(0));
                    current_sp = current_fp;
                }
            } else {
                int return_addr_reg = get_new_register();
                emit_operation(ASM_LW, reg(return_addr_reg), reg(FRAME_POINTER), num(1));

                int saved_fp_reg = get_new_register();
                emit_operation(ASM_LW, reg(saved_fp_reg), reg(FRAME_POINTER), num(0));

                emit_operation(ASM_ADD, reg(STACK_POINTER), reg(FRAME_POINTER), reg(0));
                current_sp = current_fp;

                emit_operation(ASM_ADD, reg(FRAME_POINTER), reg(saved_fp_reg), reg(0));
                emit_operation(ASM_JR, reg(return_addr_reg), num(0), num(0));
            }

            current_frame_offset = 0;
            memset(current_function_scope, 0, SCOPE_NAME_SIZE);
            strcpy(current_function_scope, "global");
            break;
        }

        default:
            break;
    }
}



static void emit_lib_func_start(const char *lib_func_name, const char *params_list[], int params_list_size){
    struct ADDR func_name = (struct ADDR){.type = NAME, .value.name = (char*)lib_func_name};
    struct ADDR dash = (struct ADDR){.type = NAME, .value.name = "-"};
    struct Quadrupla quad;

    quad = (struct Quadrupla){.type = Q_FUNCLABEL, .addr1 = func_name, .addr2 = dash, .addr3 = dash};
    translate_quad(quad);


    for(int i=0; i<params_list_size; i++){
        struct ADDR param_name = (struct ADDR){.type = NAME, .value.name = (char*)params_list[i]};
        quad = (struct Quadrupla){.type = Q_INIT, .addr1 = param_name, .addr2 = dash, .addr3 = dash};
        translate_quad(quad);
    }
}


static void emit_lib_func_end(){
    int return_addr_reg = get_new_register();
    emit_operation(ASM_LW, reg(return_addr_reg), reg(FRAME_POINTER), num(1));

    int saved_fp_reg = get_new_register();
    emit_operation(ASM_LW, reg(saved_fp_reg), reg(FRAME_POINTER), num(0));

    emit_operation(ASM_ADD, reg(STACK_POINTER), reg(FRAME_POINTER), reg(0));
    current_sp = current_fp;

    emit_operation(ASM_ADD, reg(FRAME_POINTER), reg(saved_fp_reg), reg(0));

    emit_operation(ASM_JR, reg(return_addr_reg), num(0), num(0));

    if (current_func_prologue_idx != -1) {
        operation_list[current_func_prologue_idx].operands[2] = num(current_frame_offset);
        current_func_prologue_idx = -1;
    }

    current_frame_offset = 0;
    memset(current_function_scope, 0, SCOPE_NAME_SIZE);
    strcpy(current_function_scope, "global");
}


static void emit_input_function()
{

    /************************************* Funcao Input *************************************/
    /************************* int input(void)***************************/
    /* Recebe o valor de entrada e o utiliza como retorno  */

    emit_lib_func_start("input", NULL, 0);


    //------------- Corpo em Assembly da função -----------------//

    emit_operation(ASM_ADDI, reg(3), reg(0), num(2));

    emit_operation(ASM_NOP, reg(0), reg(0), reg(0));

    /* R2 e lido ANTES de zerar R3: com R3[1]=1 o hardware bloqueia a IRQ do
     * timer, entao a leitura e atomica. Se a preempcao caisse entre
     * ADDI R3,0 e SW R2, outro processo poderia fazer input() e este
     * receberia o valor dele (R2 nao faz parte do contexto). */
    int dest_addr_reg = get_new_register();
    emit_operation(ASM_LW, reg(dest_addr_reg), reg(FRAME_POINTER), num(2));

    emit_operation(ASM_SW, reg(2), reg(dest_addr_reg), num(0));

    emit_operation(ASM_ADDI, reg(3), reg(0), num(0));

    //-----------------------------------------------------------//
    
    emit_lib_func_end();
}

static void emit_output_function()
{

    /*************************************Funcao output *************************************/
    /************************* void swLoadWord(int __output_param)***************************/
    /* Escreve o valor de entrada __output_param no registrador de saida e configura a saida  */
    const char* params[] = {"__output_param"};
    emit_lib_func_start("output", params, 1);

    //------------- Corpo em Assembly da função -----------------//

    emit_operation(ASM_ADDI, reg(3), reg(0), num(5));

    int value_reg = get_new_register();
    mem_offset_t param_offset = get_symbol_offset(table, "__output_param", "output");
    emit_operation(ASM_LW, reg(value_reg), reg(FRAME_POINTER), num(param_offset));

    emit_operation(ASM_ADD, reg(1), reg(value_reg), reg(0));

    //-----------------------------------------------------------//

    emit_lib_func_end();
}

static void emit_sw_load_word(){

    /*********************** Funcao swLoadWord *********************/
    /********* void swLoadWord(int baseAddress, int wordIndex, int dest) *********/
    /* carrega uma linha de uma memoria para a outra via software */

    // criacao das quadruplas na lista

    const char* params[] = {"__base_address", "__word_index", "__dest"};

    emit_lib_func_start("swLoadWord", params, 3);

    //------------- Corpo em Assembly da função -----------------//
    
    int base_address_value = get_new_register();
    mem_offset_t base_address_off = get_symbol_offset(table, "__base_address", "swLoadWord");
    emit_operation(ASM_LW, reg(base_address_value), reg(FRAME_POINTER), num(base_address_off));

    int word_index_value = get_new_register();
    mem_offset_t word_index_off = get_symbol_offset(table, "__word_index", "swLoadWord");
    emit_operation(ASM_LW, reg(word_index_value), reg(FRAME_POINTER), num(word_index_off));

    int destination_value = get_new_register();
    mem_offset_t destination_off = get_symbol_offset(table, "__dest", "swLoadWord");
    emit_operation(ASM_LW, reg(destination_value), reg(FRAME_POINTER), num(destination_off));



    int src_addr = get_new_register();
    int dst_addr = get_new_register();
    int temp_value_reg = get_new_register();

    emit_operation(ASM_ADD, reg(src_addr), reg(base_address_value), reg(word_index_value));
    emit_operation(ASM_ADD, reg(dst_addr), reg(destination_value),  reg(word_index_value));
    emit_operation(ASM_LW,  reg(temp_value_reg), reg(src_addr), num(0));
    emit_operation(ASM_SW,  reg(temp_value_reg), reg(dst_addr), num(0));
    
    //-----------------------------------------------------------//
    
    emit_lib_func_end();
}

static void emit_sw_jump(){

    const char* params[] = {"__dest"};

    emit_lib_func_start("swJump", params, 1);
    //------------- Corpo em Assembly da função -----------------//

    int jump_address_value = get_new_register();
    mem_offset_t jump_address_off = get_symbol_offset(table, "__dest", "swJump");
    emit_operation(ASM_LW, reg(jump_address_value), reg(FRAME_POINTER), num(jump_address_off));
    emit_operation(ASM_JR, reg(jump_address_value), num(0), num(0));


    //-----------------------------------------------------------//

    emit_lib_func_end();

}



static void emit_sw_read_ram(){
 
    /*********************** Funcao swReadRam *********************/
    /********************* int swReadRam(int address) *********************/
    /* Le a palavra no endereco absoluto 'address' e a devolve como retorno */
 
    const char* params[] = {"__address"};
    emit_lib_func_start("swReadRam", params, 1);
 
    //------------- Corpo em Assembly da função -----------------//
 
    int address_reg = get_new_register();
    mem_offset_t address_off = get_symbol_offset(table, "__address", "swReadRam");
    emit_operation(ASM_LW, reg(address_reg), reg(FRAME_POINTER), num(address_off));
 
    int value_reg = get_new_register();
    emit_operation(ASM_LW, reg(value_reg), reg(address_reg), num(0));
 
    /* escreve o valor no endereco de retorno (mesma convencao de input()) */
    int dest_addr_reg = get_new_register();
    emit_operation(ASM_LW, reg(dest_addr_reg), reg(FRAME_POINTER), num(2));
    emit_operation(ASM_SW, reg(value_reg), reg(dest_addr_reg), num(0));
 
    //-----------------------------------------------------------//
 
    emit_lib_func_end();
}
 
static void emit_sw_write_ram(){
 
    /*********************** Funcao swWriteRam *********************/
    /*************** void swWriteRam(int address, int value) ***************/
    /* Escreve 'value' na palavra do endereco absoluto 'address' */
 
    const char* params[] = {"__address", "__value"};
    emit_lib_func_start("swWriteRam", params, 2);
 
    //------------- Corpo em Assembly da função -----------------//
 
    int address_reg = get_new_register();
    mem_offset_t address_off = get_symbol_offset(table, "__address", "swWriteRam");
    emit_operation(ASM_LW, reg(address_reg), reg(FRAME_POINTER), num(address_off));
 
    int value_reg = get_new_register();
    mem_offset_t value_off = get_symbol_offset(table, "__value", "swWriteRam");
    emit_operation(ASM_LW, reg(value_reg), reg(FRAME_POINTER), num(value_off));
 
    emit_operation(ASM_SW, reg(value_reg), reg(address_reg), num(0));
 
    //-----------------------------------------------------------//
 
    emit_lib_func_end();
}

static void emit_sw_run_process(){

    /*********************** Funcao swRunProcess *********************/
    /*********************** void swRunProcess(int pid) ***********************/
    /* Executa o processo pid pelo despachante do kernel (ROM, KERNEL_DISPATCH_ADDR).
     * O PCB do pid ja deve estar preenchido pelo SO. Retorna quando o processo
     * termina (estado TERMINATED) ou e preemptado (estado READY); o SO le o
     * estado no PCB para saber qual dos dois. */

    const char* params[] = {"__pid"};
    emit_lib_func_start("swRunProcess", params, 1);

    //------------- Corpo em Assembly da função -----------------//

    /* KV_CURRENT_PCB <- PCB_BASE + pid * PCB_WORDS */
    int pcb_reg = get_new_register();
    mem_offset_t pid_off = get_symbol_offset(table, "__pid", "swRunProcess");
    emit_operation(ASM_LW, reg(pcb_reg), reg(FRAME_POINTER), num(pid_off));
    int words_reg = get_new_register();
    emit_operation(ASM_ADDI, reg(words_reg), reg(0), num(PCB_WORDS));
    emit_operation(ASM_MULT, reg(pcb_reg), reg(pcb_reg), reg(words_reg));
    emit_operation(ASM_ADDI, reg(pcb_reg), reg(pcb_reg), num(PCB_BASE));
    emit_operation(ASM_SW, reg(pcb_reg), reg(0), num(KV_CURRENT_PCB));

    /* o processo sobrescreve FP; o kernel devolve o controle com R28 intacto */
    emit_operation(ASM_ADD, reg(SAVED_FP_REGISTER), reg(FRAME_POINTER), reg(0));

    /* JAL: R31 <- retorno; o despachante guarda R31 em KV_OS_RA.
     * O bin_gen soma compilation_base_address ao alvo, entao subtraimos aqui. */
    call_target[call_count] = KERNEL_DISPATCH_ADDR - compilation_base_address;
    emit_operation(ASM_JAL, num(0), num(0), num(call_count));
    operation_list[current_list_position-1].msg = strdup("kernel_dispatch");
    call_count++;

    /* de volta do kernel: restaura o FP (o epilogo restaura SP e RA) */
    emit_operation(ASM_ADD, reg(FRAME_POINTER), reg(SAVED_FP_REGISTER), reg(0));

    //-----------------------------------------------------------//

    emit_lib_func_end();
}

/****************************** Kernel (-k) ******************************
 * Rotinas em assembly puro (sem frame e sem get_new_register) emitidas no
 * fim da BIOS. Usam so R0 + imediato absoluto e o R27 do kernel, para nao
 * depender de nenhum registrador do processo. Ver kernel_abi.h.
 *************************************************************************/

static const char* pending_kernel_name = NULL;

/* Marca o inicio de uma rotina; o nome vira comentario da proxima instrucao. */
static void kernel_label(int label, const char* name)
{
    label_position[label] = current_list_position;
    pending_kernel_name = name;
}

static void kernel_op(ASM_OPERATION op, AsmOperand a, AsmOperand b, AsmOperand c)
{
    emit_operation(op, a, b, c);
    if (pending_kernel_name) {
        operation_list[current_list_position-1].msg = strdup(pending_kernel_name);
        pending_kernel_name = NULL;
    }
}

static void emit_kernel_dispatch()
{
    /* Entrada: KV_CURRENT_PCB aponta para o PCB; R31 = retorno no SO.
     * Marca RUNNING, restaura o contexto e salta para o PC salvo. */
    kernel_label(LABEL_K_DISPATCH, "kernel_dispatch");

    kernel_op(ASM_SW,   reg(RETURN_ADDRESS_POINTER), reg(0), num(KV_OS_RA));
    kernel_op(ASM_LW,   reg(KERNEL_REG), reg(0), num(KV_CURRENT_PCB));
    kernel_op(ASM_ADDI, reg(FIRST_TEMP_REGISTER), reg(0), num(PCB_STATE_RUNNING));
    kernel_op(ASM_SW,   reg(FIRST_TEMP_REGISTER), reg(KERNEL_REG), num(PCB_STATE));

    kernel_op(ASM_LW, reg(3),                      reg(KERNEL_REG), num(PCB_R3));
    kernel_op(ASM_LW, reg(FRAME_POINTER),          reg(KERNEL_REG), num(PCB_FP));
    kernel_op(ASM_LW, reg(STACK_POINTER),          reg(KERNEL_REG), num(PCB_SP));
    kernel_op(ASM_LW, reg(RETURN_ADDRESS_POINTER), reg(KERNEL_REG), num(PCB_RA));
    for (int n = FIRST_TEMP_REGISTER; n <= LAST_TEMP_REGISTER; n++)
        kernel_op(ASM_LW, reg(n), reg(KERNEL_REG), num(PCB_REG(n)));

    kernel_op(ASM_LW, reg(KERNEL_REG), reg(KERNEL_REG), num(PCB_PC));
    kernel_op(ASM_JR, reg(KERNEL_REG), num(0), num(0));
}

static void emit_kernel_exit()
{
    /* O JR RA do main (-r) cai aqui (RA inicial = KERNEL_EXIT_ADDR).
     * Marca TERMINATED e volta ao SO. */
    kernel_label(LABEL_K_EXIT, "kernel_exit");

    kernel_op(ASM_LW,   reg(KERNEL_REG), reg(0), num(KV_CURRENT_PCB));
    kernel_op(ASM_ADDI, reg(FIRST_TEMP_REGISTER), reg(0), num(PCB_STATE_TERMINATED));
    kernel_op(ASM_SW,   reg(FIRST_TEMP_REGISTER), reg(KERNEL_REG), num(PCB_STATE));

    /* volta ao SO: caminho comum da saida e do tratador de IRQ.
     * R3 e zerado para a configuracao de E/S do processo nao vazar para o SO. */
    kernel_label(LABEL_K_RETURN_OS, "kernel_return_os");
    kernel_op(ASM_ADDI, reg(3), reg(0), num(0));
    kernel_op(ASM_LW,  reg(RETURN_ADDRESS_POINTER), reg(0), num(KV_OS_RA));
    kernel_op(ASM_ADD, reg(FRAME_POINTER), reg(SAVED_FP_REGISTER), reg(0));
    kernel_op(ASM_JR,  reg(RETURN_ADDRESS_POINTER), num(0), num(0));
}

static void emit_kernel_irq()
{
    /* Tratador do timer (vetor 0x11FF -> aqui). Na entrada R27 = PC da
     * instrucao descartada e todos os outros registradores sao do processo.
     * Salva o contexto no PCB corrente, marca READY e volta ao SO, para o
     * qual swRunProcess simplesmente retorna. O timer nao conta na ROM. */
    kernel_label(LABEL_K_IRQ, "kernel_irq");

    const int ptr = FIRST_TEMP_REGISTER;              /* R4 vira ponteiro do PCB */
    kernel_op(ASM_SW, reg(ptr), reg(0), num(KV_SCRATCH));
    kernel_op(ASM_LW, reg(ptr), reg(0), num(KV_CURRENT_PCB));

    kernel_op(ASM_SW, reg(KERNEL_REG),             reg(ptr), num(PCB_PC));
    kernel_op(ASM_SW, reg(3),                      reg(ptr), num(PCB_R3));
    kernel_op(ASM_SW, reg(FRAME_POINTER),          reg(ptr), num(PCB_FP));
    kernel_op(ASM_SW, reg(STACK_POINTER),          reg(ptr), num(PCB_SP));
    kernel_op(ASM_SW, reg(RETURN_ADDRESS_POINTER), reg(ptr), num(PCB_RA));
    for (int n = FIRST_TEMP_REGISTER + 1; n <= LAST_TEMP_REGISTER; n++)
        kernel_op(ASM_SW, reg(n), reg(ptr), num(PCB_REG(n)));

    /* R4 original estava no scratch */
    kernel_op(ASM_LW, reg(KERNEL_REG), reg(0), num(KV_SCRATCH));
    kernel_op(ASM_SW, reg(KERNEL_REG), reg(ptr), num(PCB_REG(FIRST_TEMP_REGISTER)));

    kernel_op(ASM_ADDI, reg(KERNEL_REG), reg(0), num(PCB_STATE_READY));
    kernel_op(ASM_SW,   reg(KERNEL_REG), reg(ptr), num(PCB_STATE));

    kernel_op(ASM_JUMP, num(0), num(0), num(LABEL_K_RETURN_OS));
}

static void emit_kernel_image()
{
    if (compilation_base_address != BIOS_BASE_ADDRESS) {
        fprintf(stderr, "ERRO FATAL: -k exige -b %X (a BIOS ROM comeca em 0x%X).\n",
                BIOS_BASE_ADDRESS, BIOS_BASE_ADDRESS);
        exit(1);
    }

    emit_kernel_dispatch();
    emit_kernel_exit();
    emit_kernel_irq();

    if (current_list_position > KERNEL_TABLE_FIRST) {
        fprintf(stderr,
            "ERRO FATAL: BIOS + kernel ocupam %d palavras; o maximo antes da "
            "tabela de saltos e %d.\n", current_list_position, KERNEL_TABLE_FIRST);
        exit(1);
    }
    while (current_list_position < KERNEL_TABLE_FIRST)
        emit_operation(ASM_NOP, reg(0), reg(0), reg(0));

    /* tabela de saltos: 0x11FD despacho, 0x11FE saida, 0x11FF vetor de IRQ */
    emit_operation(ASM_JUMP, num(0), num(0), num(LABEL_K_DISPATCH));
    operation_list[current_list_position-1].msg = strdup("tabela: despachante");
    emit_operation(ASM_JUMP, num(0), num(0), num(LABEL_K_EXIT));
    operation_list[current_list_position-1].msg = strdup("tabela: saida");
    emit_operation(ASM_JUMP, num(0), num(0), num(LABEL_K_IRQ));
    operation_list[current_list_position-1].msg = strdup("tabela: vetor IRQ");
}


void asm_gen(struct QuadrupleList* list)
{
    current_local_offset = ram_base_address;
    printf("\n\nAsm generator using %d Registers\n\n", MAX_NUM_REGISTER);

    for (int i = 0; i < MAX_LABELS; i++) {
        label_frame_offset[i] = -1;
    }

    emit_operation(ASM_ADDI, reg(STACK_POINTER), reg(0), num(ram_base_address));
    current_sp = ram_base_address;
    current_fp = ram_base_address;
    struct ListNode* global_node = list->list;
    while (global_node != NULL && global_node->quad.type != Q_FUNCLABEL) {
        translate_quad(global_node->quad);
        global_node = global_node->next;
    }

    int startup_jump_index = current_list_position;
    emit_operation(ASM_JUMP, num(0), num(0), num(0));

    if(emit_low_level_lib){
        emit_sw_load_word();
        emit_sw_jump();
        emit_sw_read_ram();
        emit_sw_write_ram();
        emit_sw_run_process();
    }
    emit_output_function();
    emit_input_function();

    label_position[LABEL_STARTUP] = current_list_position;
    operation_list[startup_jump_index].operands[2] = num(LABEL_STARTUP);
    struct ListNode* node = global_node;
    int jump_inserted = 0;
    int jump_index = -1;

    while(node != NULL){
        if (!jump_inserted && node->quad.type == Q_FUNCLABEL) {

            jump_index = current_list_position;
            emit_operation(ASM_JUMP, num(0), num(0), num(0));
            jump_inserted = 1;
        }

        translate_quad(node->quad);
        node = node->next;
    }

    if (jump_index >= 0) {
        mem_offset_t main_entry = get_symbol_offset(table, "main", "global");
        label_position[LABEL_MAIN] = main_entry;
        operation_list[jump_index].operands[2] = num(LABEL_MAIN);
    }
    emit_operation(ASM_HALT, reg(0), reg(0), reg(0));

    if (emit_kernel)
        emit_kernel_image();
}