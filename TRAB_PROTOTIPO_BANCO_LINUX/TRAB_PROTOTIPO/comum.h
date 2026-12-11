#ifndef COMUM_H
#define COMUM_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <rpc/rpc.h>
#include "rotas.h"
#include <sqlite3.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/time.h>

/* ID de 64 bits: [ID unico:46][Estado:5][Municipio:13]. */
#define MUNICIPIO_MAX UINT64_C(8191)
#define ESTADO_MAX UINT64_C(31)
#define ID_UNICO_MAX ((UINT64_C(1) << 46) - 1)
#define FORMATO_ID "46-5-13"

typedef uint64_t id_64bit_t;

static inline id_64bit_t criar_id_64bit(uint64_t unico, uint8_t estado, uint16_t municipio) {
    return ((unico & ID_UNICO_MAX) << 18) | ((uint64_t)(estado & 31) << 13) |
           ((uint64_t)municipio & MUNICIPIO_MAX);
}
static inline uint64_t extrair_id_unico(id_64bit_t id) { return id >> 18; }
static inline uint8_t extrair_estado(id_64bit_t id) { return (uint8_t)((id >> 13) & 31); }
static inline uint16_t extrair_municipio(id_64bit_t id) { return (uint16_t)(id & MUNICIPIO_MAX); }

typedef SolicitacaoCadastroRPC RegistroUsuario;

typedef SolicitacaoAtendimentoRPC NotificacaoAtendimento;

#define MAX_MUNICIPIOS 320
#define MUNICIPIOS_POR_ESTADO 10
#define TAM_PACOTE 4096
enum {
    OP_ATENDER = 1,
    OP_NOTIFICAR = 2,
    OP_STATUS = 3,
    OP_ZERAR = 4,
    OP_FECHAR = 5,
    OP_SINCRONIZAR = 6,
    OP_CONECTAR = 7,
    OP_PING = 8
};
enum { RESP_ATENDIDO = 0, RESP_ROTEADO = 1, RESP_SEM_COTA = 2, RESP_ERRO = 3, RESP_PENDENTE = 4 };

typedef struct {
    unsigned int estado;
    unsigned int municipio;
} Localidade;

typedef struct {
    Localidade local;
    unsigned int servicos;
} MunicipioConfig;

typedef struct {
    unsigned int id;
    char ip[16];
    int porta_rpc;
    int porta_tcp;
} EstadoConfig;

typedef struct {
    int operacao;
    Localidade local;
    SolicitacaoAtendimentoRPC atendimento;
} MensagemRede;

typedef struct {
    int codigo;
    int cota;
    int consultas;
    int vacinas;
    int conectado;
    unsigned int locais;
    unsigned int enviados;
    unsigned int recebidos;
    SolicitacaoAtendimentoRPC atendimento;
    char mensagem[128];
} RespostaRede;

int carregar_configuracao(void);
const EstadoConfig *config_estado(unsigned int id);
const MunicipioConfig *config_municipio(unsigned int estado, unsigned int municipio);
int quantidade_municipios(void);
const MunicipioConfig *municipio_config_indice(int indice);
int numero_valido(const char *texto, uint64_t limite, uint64_t *valor);
int atendimento_valido(const SolicitacaoAtendimentoRPC *atendimento);
void criar_chave(char chave[64]);
void caminho_ipc(unsigned int estado, unsigned int municipio, char caminho[108]);
int servidor_tcp(int porta);
int conectar_tcp(const char *ip, int porta);
CLIENT *conectar_estado(unsigned int id);
int codificar_mensagem(const MensagemRede *mensagem, char dados[TAM_PACOTE]);
int decodificar_mensagem(const void *dados, int tamanho, MensagemRede *mensagem);
int codificar_resposta(const RespostaRede *resposta, char dados[TAM_PACOTE]);
int decodificar_resposta(const void *dados, int tamanho, RespostaRede *resposta);
int receber_mensagem(int socket_fd, MensagemRede *mensagem);
int enviar_resposta(int socket_fd, const RespostaRede *resposta);
int requisitar_fd(int socket_fd, const MensagemRede *mensagem, RespostaRede *resposta);
int requisitar_tcp(const char *ip, int porta, const MensagemRede *mensagem, RespostaRede *resposta,
                   int *enviado);
int abrir_ipc_local(unsigned int estado, unsigned int municipio);
int receber_ipc(int fila, MensagemRede *mensagem, int *fila_resposta);
int responder_ipc(int fila_resposta, const RespostaRede *resposta);
int requisitar_ipc(unsigned int estado, unsigned int municipio, const MensagemRede *mensagem,
                   RespostaRede *resposta);
void registrar_log(const char *arquivo, const char *operacao, const char *chave);

typedef struct {
    int64_t id;
    unsigned int estado_id;
    unsigned int municipio_id;
    int tipo_evento;
    char competencia[8];
    unsigned int atendimentos_locais;
    unsigned int enviados_outros;
    unsigned int recebidos_outros;
    int cota_proximo_mes;
} FechamentoBanco;

int banco_abrir(const char *caminho);
void banco_fechar(void);
sqlite3 *banco_conexao(void);
int banco_preparar_pendencias(unsigned int estado);
int banco_registrar_atendimento_estado(const NotificacaoAtendimento *atendimento,
                                       unsigned int estado);
const char *banco_erro(void);
void banco_competencia_atual(char competencia[8]);
int banco_salvar_municipio(const MunicipioConfig *municipio);
int banco_cadastrar_usuario(const RegistroUsuario *usuario);
int banco_listar_usuarios(unsigned int estado, int64_t depois, RegistroUsuario *usuarios,
                          int capacidade, int64_t *proximo, int *tem_mais);
int banco_fechamentos_pendentes(int64_t *total);
int banco_registrar_atendimento(const NotificacaoAtendimento *atendimento);
int banco_contar_pendencias(void);
int banco_proxima_pendencia(int64_t depois_id, int64_t *id, NotificacaoAtendimento *atendimento,
                            int *municipio_destino);
int banco_marcar_tentativa(const char *chave, int enviada);
int banco_salvar_fechamento(FechamentoBanco *fechamento);
int banco_proximo_fechamento(int64_t depois_id, FechamentoBanco *fechamento);
int banco_confirmar_fechamento(int64_t id);
int banco_atualizar_federal(unsigned int estado, int64_t total, const char *competencia,
                            int municipio, int tipo_evento);
int banco_pendencias_federal(unsigned int estado, int pendencias);
int64_t banco_total_federal(unsigned int estado, const char *competencia);

int estadual_iniciar(unsigned int estado);
int estadual_status(Localidade local, RespostaRede *resposta);
int estadual_processar(const MensagemRede *pedido, RespostaRede *resposta,
                      const unsigned int *municipios_conectados, int quantidade);

static inline void configurar_timeout(int socket_fd) {
    struct timeval prazo = {2, 0};
    setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &prazo, sizeof(prazo));
    setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &prazo, sizeof(prazo));
}

static inline int enviar_texto(int socket_fd, const char *texto) {
    size_t enviados = 0;
    size_t tamanho = strlen(texto);
    while (enviados < tamanho) {
        ssize_t n = send(socket_fd, texto + enviados, tamanho - enviados, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        enviados += (size_t)n;
    }
    return 0;
}

/* Novas mensagens terminam em \n. O timeout aceita os clientes antigos sem \n. */
static inline int receber_texto(int socket_fd, char *texto, size_t capacidade) {
    size_t usados = 0;
    while (usados + 1 < capacidade) {
        char c;
        ssize_t n = recv(socket_fd, &c, 1, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
            break;
        if (n < 0)
            return -1;
        if (c == '\n') {
            texto[usados] = '\0';
            return (int)usados;
        }
        texto[usados++] = c;
    }
    texto[usados] = '\0';
    if (usados + 1 == capacidade)
        return -1;
    return (int)usados;
}

sqlite3_stmt *banco_sql_preparar(const char *sql);
int banco_sql_executar(sqlite3_stmt *consulta);
int banco_sql_comando(const char *sql);

#endif
