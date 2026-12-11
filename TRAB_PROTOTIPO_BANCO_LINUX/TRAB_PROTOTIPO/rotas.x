/* Interface RPC do servidor estadual: cadastro, listagem e sincronizacao. */

#define TAM_NOME 64
#define TAM_DETALHE 32
#define TAM_CHAVE 64
const USUARIOS_POR_PAGINA = 50;

struct SolicitacaoCadastroRPC {
    unsigned hyper id_usuario; /* ID de 64 bits (ID > E > M) */
    char nome[TAM_NOME];
    unsigned int estado_origem;
    unsigned int municipio_origem;
};

struct RespostaCadastroRPC {
    int codigo_status; /* 0 = Sucesso, 1 = Usuario Ja Existe, 2 = Erro */
    char mensagem[128];
};

struct SolicitacaoAtendimentoRPC {
    unsigned hyper id_usuario; /* ID de 64 bits (ID > E > M) */
    unsigned int estado_origem;
    unsigned int municipio_origem;
    unsigned int estado_atendimento;
    unsigned int municipio_atendimento;
    int tipo_evento; /* 1 = Consulta, 2 = Vacina */
    char detalhe[TAM_DETALHE];
    char chave_atendimento[TAM_CHAVE];
};

struct ConsultaUsuariosRPC {
    unsigned hyper depois;
};

struct UsuarioListadoRPC {
    unsigned hyper id_usuario;
    char nome[TAM_NOME];
    unsigned int estado_origem;
    unsigned int municipio_origem;
};

struct RespostaUsuariosRPC {
    int codigo_status;
    char mensagem[128];
    UsuarioListadoRPC usuarios<USUARIOS_POR_PAGINA>;
    unsigned hyper proximo;
    int tem_mais;
};

struct RespostaSincronizacaoRPC {
    int codigo_status; /* 0 = sem pendencias, 1 = pendente, 2 = erro */
    unsigned hyper enviados;
    unsigned hyper pendentes;
    char mensagem[192];
};

program ROTAS_ESTADUAL_PROG {
    version ROTAS_ESTADUAL_VER {
        RespostaCadastroRPC    CADASTRAR_USUARIO_RPC(SolicitacaoCadastroRPC)     = 1;
        RespostaUsuariosRPC LISTAR_USUARIOS_RPC(ConsultaUsuariosRPC) = 4;
        RespostaSincronizacaoRPC SINCRONIZAR_FEDERACAO_RPC(int) = 5;
    } = 1;
} = 0x20000002;
