/* Simulador da federacao para testes locais. A federacao oficial e do professor. */
#include <unistd.h>
#include <arpa/inet.h>
#include "comum.h"

static int consultar_pendencias_estado(int cliente, unsigned int estado) {
    char mensagem[256];
    snprintf(mensagem, sizeof(mensagem), "QUERY_PENDENCIAS:%u\n", estado);
    if (enviar_texto(cliente, mensagem) < 0 ||
        receber_texto(cliente, mensagem, sizeof(mensagem)) <= 0)
        return -1;
    char *fim;
    errno = 0;
    long pendencias = strtol(mensagem, &fim, 10);
    if (errno || *fim || fim == mensagem || pendencias < 0 || pendencias > INT32_MAX)
        return -1;
    if (banco_pendencias_federal(estado, (int)pendencias) < 0)
        return -1;
    printf("[FEDERAL] Estado %u tem %ld pendencia(s).\n", estado, pendencias);
    return 0;
}

static void processar_cliente(int cliente) {
    char mensagem[512];
    if (receber_texto(cliente, mensagem, sizeof(mensagem)) <= 0)
        return;
    unsigned int estado;
    int64_t total;
    char competencia[8];
    unsigned int municipio;
    int tipo=1;
    banco_competencia_atual(competencia);
    if (strncmp(mensagem, "ATUALIZACAO_MENSAL:", 18) == 0) {
        int consumidos = 0;
        if (sscanf(mensagem, "ATUALIZACAO_MENSAL:ESTADO=%u:TOTAL=%" SCNd64 "%n", &estado, &total,
                   &consumidos) != 2 ||
            estado > 31 || total < 0) {
            enviar_texto(cliente, "ERRO_MENSAGEM_INVALIDA\n");
            return;
        }
        int municipio_banco = -1;
        if (mensagem[consumidos]) {
            int fim = 0;
            if (sscanf(mensagem + consumidos, ":COMPETENCIA=%7[0-9-]:MUNICIPIO=%u:TIPO=%d%n", competencia,
                       &municipio, &tipo, &fim) != 3 || (tipo!=1 && tipo!=2) ||
                mensagem[consumidos + fim] != '\0' || municipio > MUNICIPIO_MAX ||
                strlen(competencia) != 7 || competencia[4] != '-' || atoi(competencia + 5) < 1 ||
                atoi(competencia + 5) > 12) {
                enviar_texto(cliente, "ERRO_MENSAGEM_INVALIDA\n");
                return;
            }
            municipio_banco = (int)municipio;
        }
        if (banco_atualizar_federal(estado, total, competencia, municipio_banco, tipo) < 0) {
            fprintf(stderr, "[BANCO] Atualizacao federal: %s\n", banco_erro());
            enviar_texto(cliente, "ERRO_BANCO\n");
            return;
        }
        if (consultar_pendencias_estado(cliente, estado) < 0)
            return;
        printf("[FEDERAL] Estado %u / %s: total salvo = %" PRId64 ".\n", estado, competencia,
               banco_total_federal(estado, competencia));
        enviar_texto(cliente, "CONFIRMACAO_MENSAL_OK\n");
    } else if (sscanf(mensagem, "CHECK_PENDENCIAS:ESTADO=%u", &estado) == 1 && estado <= 31) {
        consultar_pendencias_estado(cliente, estado);
    } else {
        enviar_texto(cliente, "ERRO_MENSAGEM_INVALIDA\n");
    }
}

int main(void) {
    const char *caminho = getenv("BANCO_FEDERAL");
    if (banco_abrir(caminho && *caminho ? caminho : "dados/federal.db") < 0) {
        fprintf(stderr, "[BANCO] Abrir federal: %s\n", banco_erro());
        return EXIT_FAILURE;
    }
    atexit(banco_fechar);
    unsigned long porta = 9000;
    const char *config = getenv("FEDERAL_PORTA");
    if (config) {
        char *fim;
        porta = strtoul(config, &fim, 10);
        if (!*config || *fim || porta == 0 || porta > 65535) {
            fprintf(stderr, "FEDERAL_PORTA invalida.\n");
            return EXIT_FAILURE;
        }
    }
    int servidor = socket(AF_INET, SOCK_STREAM, 0);
    if (servidor < 0) {
        perror("socket");
        return EXIT_FAILURE;
    }
    int reutilizar = 1;
    setsockopt(servidor, SOL_SOCKET, SO_REUSEADDR, &reutilizar, sizeof(reutilizar));
    struct sockaddr_in endereco = {0};
    endereco.sin_family = AF_INET;
    endereco.sin_addr.s_addr = htonl(INADDR_ANY);
    endereco.sin_port = htons((uint16_t)porta);
    if (bind(servidor, (struct sockaddr *)&endereco, sizeof(endereco)) < 0 ||
        listen(servidor, 10) < 0) {
        perror("Servidor federal");
        close(servidor);
        return EXIT_FAILURE;
    }
    printf("[FEDERAL] SQLite pronto. Socket TCP na porta %lu.\n", porta);
    for (;;) {
        int cliente = accept(servidor, NULL, NULL);
        if (cliente < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            break;
        }
        configurar_timeout(cliente);
        processar_cliente(cliente);
        close(cliente);
    }
    close(servidor);
    return EXIT_FAILURE;
}
