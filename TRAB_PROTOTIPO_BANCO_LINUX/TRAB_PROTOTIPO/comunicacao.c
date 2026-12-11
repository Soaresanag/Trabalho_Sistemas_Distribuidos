#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <stddef.h>
#include <time.h>
#include <unistd.h>
#include "comum.h"

static EstadoConfig estados[32];
static int estado_presente[32];
static MunicipioConfig municipios[MAX_MUNICIPIOS];
static int total_municipios;

int numero_valido(const char *texto, uint64_t limite, uint64_t *valor) {
    if (!texto || !*texto || *texto == '-')
        return 0;
    for (const char *p = texto; *p; p++)
        if (!isdigit((unsigned char)*p))
            return 0;
    errno = 0;
    char *fim;
    uint64_t numero = strtoull(texto, &fim, 10);
    if (errno || *fim || numero > limite)
        return 0;
    *valor = numero;
    return 1;
}

int carregar_configuracao(void) {
    memset(estado_presente, 0, sizeof(estado_presente));
    total_municipios = 0;
    const char *arquivo = getenv("CONFIG_ESTADOS");
    FILE *f = fopen(arquivo && *arquivo ? arquivo : "estados.conf", "r");
    if (!f) {
        perror("estados.conf");
        return -1;
    }
    char linha[1024];
    while (fgets(linha, sizeof(linha), f)) {
        if (linha[0] == '#' || linha[0] == '\n')
            continue;
        EstadoConfig e;
        struct in_addr ip;
        if (sscanf(linha, "%u %15s %d %d", &e.id, e.ip, &e.porta_rpc, &e.porta_tcp) != 4 ||
            e.id > 31 || e.porta_rpc < 1 || e.porta_rpc > 65535 || e.porta_tcp < 1 ||
            e.porta_tcp > 65535 || inet_pton(AF_INET, e.ip, &ip) != 1 ||
            estado_presente[e.id]) {
            fclose(f);
            fprintf(stderr, "Linha invalida em estados.conf\n");
            return -1;
        }
        estados[e.id] = e;
        estado_presente[e.id] = 1;
    }
    fclose(f);
    arquivo = getenv("CONFIG_MUNICIPIOS");
    f = fopen(arquivo && *arquivo ? arquivo : "municipios.conf", "r");
    if (!f) {
        perror("municipios.conf");
        return -1;
    }
    int por_estado[32] = {0};
    while (fgets(linha, sizeof(linha), f)) {
        if (linha[0] == '#' || linha[0] == '\n')
            continue;
        MunicipioConfig m = {0};
        char extra;
        if (sscanf(linha, "%u %u %u %c", &m.local.estado, &m.local.municipio,
                   &m.servicos, &extra) != 3 ||
            m.local.estado > 31 || !estado_presente[m.local.estado] || m.local.municipio > MUNICIPIO_MAX ||
            m.servicos > 3 || total_municipios == MAX_MUNICIPIOS ||
            por_estado[m.local.estado] == MUNICIPIOS_POR_ESTADO ||
            config_municipio(m.local.estado, m.local.municipio)) {
            fclose(f);
            fprintf(stderr, "Linha invalida em municipios.conf\n");
            return -1;
        }
        por_estado[m.local.estado]++;
        municipios[total_municipios++] = m;
    }
    fclose(f);
    return 0;
}

const EstadoConfig *config_estado(unsigned int id) {
    return id < 32 && estado_presente[id] ? &estados[id] : NULL;
}

const MunicipioConfig *config_municipio(unsigned int estado, unsigned int municipio) {
    for (int i = 0; i < total_municipios; i++)
        if (municipios[i].local.estado == estado && municipios[i].local.municipio == municipio)
            return &municipios[i];
    return NULL;
}

int quantidade_municipios(void) {
    return total_municipios;
}
const MunicipioConfig *municipio_config_indice(int indice) {
    return indice >= 0 && indice < total_municipios ? &municipios[indice] : NULL;
}

int atendimento_valido(const SolicitacaoAtendimentoRPC *a) {
    return memchr(a->detalhe, 0, sizeof(a->detalhe)) &&
           memchr(a->chave_atendimento, 0, sizeof(a->chave_atendimento)) &&
           a->chave_atendimento[0] && a->estado_origem <= 31 && a->municipio_origem <= MUNICIPIO_MAX &&
           a->estado_atendimento <= 31 && a->municipio_atendimento <= MUNICIPIO_MAX &&
           (a->tipo_evento == 1 || a->tipo_evento == 2) &&
           extrair_estado(a->id_usuario) == a->estado_origem &&
           extrair_municipio(a->id_usuario) == a->municipio_origem;
}

void criar_chave(char chave[64]) {
    static unsigned int sequencia;
    struct timespec agora;
    clock_gettime(CLOCK_REALTIME, &agora);
    snprintf(chave, 64, "%lld-%09ld-%ld-%u", (long long)agora.tv_sec, agora.tv_nsec, (long)getpid(),
             ++sequencia);
}

void caminho_ipc(unsigned int estado, unsigned int municipio, char caminho[108]) {
    snprintf(caminho, 108, "dados/municipio_%u_%u.ipc", estado, municipio);
}

int servidor_tcp(int porta) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    int sim = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &sim, sizeof(sim));
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons((uint16_t)porta);
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0 || listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int conectar_tcp(const char *ip, int porta) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    configurar_timeout(fd);
    struct sockaddr_in destino = {0};
    destino.sin_family = AF_INET;
    destino.sin_port = htons((uint16_t)porta);
    if (inet_pton(AF_INET, ip, &destino.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&destino, sizeof(destino)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

CLIENT *conectar_estado(unsigned int id) {
    const EstadoConfig *e = config_estado(id);
    if (!e)
        return NULL;
    int fd = conectar_tcp(e->ip, e->porta_rpc);
    if (fd < 0)
        return NULL;
    struct sockaddr_in destino = {0};
    destino.sin_family = AF_INET;
    destino.sin_port = htons((uint16_t)e->porta_rpc);
    inet_pton(AF_INET, e->ip, &destino.sin_addr);
    CLIENT *cliente = clnttcp_create(&destino, ROTAS_ESTADUAL_PROG, ROTAS_ESTADUAL_VER, &fd, 0, 0);
    if (!cliente) {
        close(fd);
        return NULL;
    }
    clnt_control(cliente, CLSET_FD_CLOSE, NULL);
    struct timeval prazo = {2, 0};
    clnt_control(cliente, CLSET_TIMEOUT, (char *)&prazo);
    return cliente;
}

static bool_t xdr_localidade(XDR *xdr, Localidade *l) {
    return xdr_u_int(xdr, &l->estado) && xdr_u_int(xdr, &l->municipio);
}

static bool_t xdr_mensagem(XDR *xdr, MensagemRede *m) {
    return xdr_int(xdr, &m->operacao) && xdr_localidade(xdr, &m->local) &&
           xdr_SolicitacaoAtendimentoRPC(xdr, &m->atendimento);
}

static bool_t xdr_resposta(XDR *xdr, RespostaRede *r) {
    return xdr_int(xdr, &r->codigo) && xdr_int(xdr, &r->cota) &&
           xdr_int(xdr, &r->consultas) && xdr_int(xdr, &r->vacinas) &&
           xdr_int(xdr, &r->conectado) && xdr_u_int(xdr, &r->locais) &&
           xdr_u_int(xdr, &r->enviados) && xdr_u_int(xdr, &r->recebidos) &&
           xdr_SolicitacaoAtendimentoRPC(xdr, &r->atendimento) &&
           xdr_vector(xdr, r->mensagem, sizeof(r->mensagem), sizeof(char), (xdrproc_t)xdr_char);
}

int codificar_mensagem(const MensagemRede *m, char dados[TAM_PACOTE]) {
    XDR x;
    xdrmem_create(&x, dados, TAM_PACOTE, XDR_ENCODE);
    int n = xdr_mensagem(&x, (MensagemRede *)m) ? (int)xdr_getpos(&x) : -1;
    xdr_destroy(&x);
    return n;
}
int decodificar_mensagem(const void *dados, int tamanho, MensagemRede *m) {
    memset(m, 0, sizeof(*m));
    XDR x;
    xdrmem_create(&x, (char *)dados, tamanho, XDR_DECODE);
    int ok = xdr_mensagem(&x, m) && xdr_getpos(&x) == (unsigned int)tamanho;
    xdr_destroy(&x);
    return ok ? 0 : -1;
}
int codificar_resposta(const RespostaRede *r, char dados[TAM_PACOTE]) {
    XDR x;
    xdrmem_create(&x, dados, TAM_PACOTE, XDR_ENCODE);
    int n = xdr_resposta(&x, (RespostaRede *)r) ? (int)xdr_getpos(&x) : -1;
    xdr_destroy(&x);
    return n;
}
int decodificar_resposta(const void *dados, int tamanho, RespostaRede *r) {
    memset(r, 0, sizeof(*r));
    XDR x;
    xdrmem_create(&x, (char *)dados, tamanho, XDR_DECODE);
    int ok =
        xdr_resposta(&x, r) && xdr_getpos(&x) == (unsigned int)tamanho &&
        memchr(r->mensagem, 0, sizeof(r->mensagem)) &&
        memchr(r->atendimento.chave_atendimento, 0, sizeof(r->atendimento.chave_atendimento)) &&
        memchr(r->atendimento.detalhe, 0, sizeof(r->atendimento.detalhe));
    xdr_destroy(&x);
    return ok ? 0 : -1;
}

static int transferir(int fd, void *dados, size_t tamanho, int enviar) {
    size_t posicao = 0;
    while (posicao < tamanho) {
        ssize_t n = enviar ? send(fd, (char *)dados + posicao, tamanho - posicao, MSG_NOSIGNAL)
                           : recv(fd, (char *)dados + posicao, tamanho - posicao, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        posicao += (size_t)n;
    }
    return 0;
}

static int enviar_pacote(int fd, char *dados, int tamanho) {
    uint32_t n = htonl((uint32_t)tamanho);
    return tamanho > 0 && transferir(fd, &n, sizeof(n), 1) == 0 &&
                   transferir(fd, dados, (size_t)tamanho, 1) == 0
               ? 0
               : -1;
}

static int receber_pacote(int fd, char dados[TAM_PACOTE]) {
    uint32_t n;
    if (transferir(fd, &n, sizeof(n), 0) < 0)
        return -1;
    n = ntohl(n);
    if (n == 0 || n > TAM_PACOTE || transferir(fd, dados, n, 0) < 0)
        return -1;
    return (int)n;
}

int receber_mensagem(int fd, MensagemRede *m) {
    char dados[TAM_PACOTE];
    int n = receber_pacote(fd, dados);
    return n > 0 ? decodificar_mensagem(dados, n, m) : -1;
}
int enviar_resposta(int fd, const RespostaRede *r) {
    char dados[TAM_PACOTE];
    int n = codificar_resposta(r, dados);
    return enviar_pacote(fd, dados, n);
}

int requisitar_fd(int fd, const MensagemRede *m, RespostaRede *r) {
    char dados[TAM_PACOTE];
    int n = codificar_mensagem(m, dados);
    if (enviar_pacote(fd, dados, n) < 0)
        return -1;
    n = receber_pacote(fd, dados);
    return n > 0 ? decodificar_resposta(dados, n, r) : -1;
}

int requisitar_tcp(const char *ip, int porta, const MensagemRede *m, RespostaRede *r,
                   int *enviado) {
    *enviado = 0;
    int fd = conectar_tcp(ip, porta);
    if (fd < 0)
        return -1;
    *enviado = 1;
    int resultado = requisitar_fd(fd, m, r);
    close(fd);
    return resultado;
}
typedef struct {
    long tipo;
    int fila_resposta;
    int tamanho;
    char dados[TAM_PACOTE];
} PedidoFila;

typedef struct {
    long tipo;
    int tamanho;
    char dados[TAM_PACOTE];
} RespostaFila;

static int chave_ipc(unsigned int estado, unsigned int municipio, key_t *chave) {
    char caminho[108];
    caminho_ipc(estado, municipio, caminho);
    *chave = ftok(caminho, 'R');
    return *chave == (key_t)-1 ? -1 : 0;
}

int abrir_ipc_local(unsigned int estado, unsigned int municipio) {
    char caminho[108];
    caminho_ipc(estado, municipio, caminho);
    int arquivo = open(caminho, O_CREAT | O_RDWR, 0600);
    if (arquivo < 0)
        return -1;
    close(arquivo);
    key_t chave;
    if (chave_ipc(estado, municipio, &chave) < 0)
        return -1;
    return msgget(chave, IPC_CREAT | 0600);
}

int receber_ipc(int fila, MensagemRede *m, int *fila_resposta) {
    PedidoFila pedido;
    ssize_t tamanho =
        msgrcv(fila, &pedido, sizeof(pedido) - sizeof(long), 1, IPC_NOWAIT | MSG_NOERROR);
    if (tamanho < 0)
        return errno == ENOMSG ? 0 : -1;
    size_t cabecalho = offsetof(PedidoFila, dados) - sizeof(long);
    if ((size_t)tamanho < cabecalho || pedido.tamanho < 1 || pedido.tamanho > TAM_PACOTE ||
        (size_t)tamanho != cabecalho + (size_t)pedido.tamanho)
        return -1;
    *fila_resposta = pedido.fila_resposta;
    return decodificar_mensagem(pedido.dados, pedido.tamanho, m) == 0 ? 1 : -1;
}

int responder_ipc(int fila_resposta, const RespostaRede *r) {
    RespostaFila resposta = {0};
    resposta.tipo = 1;
    resposta.tamanho = codificar_resposta(r, resposta.dados);
    if (resposta.tamanho < 0)
        return -1;
    size_t tamanho = offsetof(RespostaFila, dados) - sizeof(long) + (size_t)resposta.tamanho;
    return msgsnd(fila_resposta, &resposta, tamanho, IPC_NOWAIT);
}

int requisitar_ipc(unsigned int estado, unsigned int municipio, const MensagemRede *m,
                   RespostaRede *r) {
    key_t chave;
    if (chave_ipc(estado, municipio, &chave) < 0)
        return -1;
    int servidor = msgget(chave, 0600);
    if (servidor < 0)
        return -1;
    int particular = msgget(IPC_PRIVATE, IPC_CREAT | 0600);
    if (particular < 0)
        return -1;
    PedidoFila pedido = {0};
    pedido.tipo = 1;
    pedido.fila_resposta = particular;
    pedido.tamanho = codificar_mensagem(m, pedido.dados);
    int resultado = -1;
    if (pedido.tamanho > 0) {
        size_t tamanho = offsetof(PedidoFila, dados) - sizeof(long) + (size_t)pedido.tamanho;
        if (msgsnd(servidor, &pedido, tamanho, IPC_NOWAIT) == 0) {
            struct timespec inicio, agora;
            clock_gettime(CLOCK_MONOTONIC, &inicio);
            for (;;) {
                RespostaFila resposta;
                ssize_t recebido = msgrcv(particular, &resposta, sizeof(resposta) - sizeof(long), 1,
                                          IPC_NOWAIT | MSG_NOERROR);
                size_t cabecalho = offsetof(RespostaFila, dados) - sizeof(long);
                if (recebido >= 0) {
                    if ((size_t)recebido >= cabecalho && resposta.tamanho > 0 &&
                        resposta.tamanho <= TAM_PACOTE &&
                        (size_t)recebido == cabecalho + (size_t)resposta.tamanho)
                        resultado = decodificar_resposta(resposta.dados, resposta.tamanho, r);
                    break;
                }
                if (errno != ENOMSG && errno != EINTR)
                    break;
                clock_gettime(CLOCK_MONOTONIC, &agora);
                if (agora.tv_sec - inicio.tv_sec >= 12)
                    break;
                struct timespec pausa = {0, 20000000};
                nanosleep(&pausa, NULL);
            }
        }
    }
    msgctl(particular, IPC_RMID, NULL);
    return resultado;
}

void registrar_log(const char *arquivo, const char *operacao, const char *chave) {
    FILE *f = fopen(arquivo, "a");
    if (!f) {
        perror(arquivo);
        return;
    }
    time_t agora = time(NULL);
    struct tm calendario;
    localtime_r(&agora, &calendario);
    char data[32];
    strftime(data, sizeof(data), "%Y-%m-%d %H:%M:%S", &calendario);
    fprintf(f, "%s\t%s\t%s\n", data, operacao, chave ? chave : "");
    fflush(f);
    fsync(fileno(f));
    fclose(f);
}
