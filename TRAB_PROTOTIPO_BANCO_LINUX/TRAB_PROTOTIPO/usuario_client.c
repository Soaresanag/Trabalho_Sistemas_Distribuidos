/* Interface de usuario. Cadastro por RPC e atendimento por IPC Unix. */
#include <sys/random.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>
#include "comum.h"

static int sortear_id(uint64_t *valor) {
    do {
        size_t recebidos = 0;
        while (recebidos < sizeof(*valor)) {
            ssize_t n = getrandom((char *)valor + recebidos, sizeof(*valor) - recebidos, 0);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0) {
                perror("Gerar ID aleatorio");
                return -1;
            }
            recebidos += (size_t)n;
        }
        *valor &= ID_UNICO_MAX;
    } while (*valor == 0);
    return 0;
}

static int ler_numero(const char *texto, uint64_t limite, uint64_t *valor) {
    if (numero_valido(texto, limite, valor))
        return 1;
    fprintf(stderr, "Numero invalido: %s\n", texto);
    return 0;
}

static int mostrar_usuarios(int estado_selecionado) {
    uint64_t total=0; int consultados=0, falhas=0;
    puts("\nUsuários cadastrados\nID completo | Nome | Estado | Município");
    for (unsigned estado=0;estado<32;estado++) {
        if (!config_estado(estado) || (estado_selecionado>=0 && estado!=(unsigned)estado_selecionado)) continue;
        CLIENT *cliente=conectar_estado(estado);
        if (!cliente) {printf("Estado %u indisponível para consulta.\n",estado);falhas++;continue;}
        ConsultaUsuariosRPC consulta={0};
        int ok=1;
        for (;;) {
            RespostaUsuariosRPC *r=listar_usuarios_rpc_1(&consulta,cliente);
            if (!r) {clnt_perror(cliente,"Listar usuários");ok=0;break;}
            if (r->codigo_status) {
                printf("Estado %u: %.*s\n",estado,(int)sizeof(r->mensagem),r->mensagem);
                clnt_freeres(cliente,(xdrproc_t)xdr_RespostaUsuariosRPC,(char *)r);ok=0;break;
            }
            for (u_int i=0;i<r->usuarios.usuarios_len;i++) {
                UsuarioListadoRPC *u=&r->usuarios.usuarios_val[i];
                printf("%" PRIu64 " | %.*s | %u | %u\n",(uint64_t)u->id_usuario,
                       (int)sizeof(u->nome),u->nome,u->estado_origem,u->municipio_origem);
                total++;
            }
            int mais=r->tem_mais;
            uint64_t proximo=r->proximo;
            clnt_freeres(cliente,(xdrproc_t)xdr_RespostaUsuariosRPC,(char *)r);
            if (!mais) break;
            if (proximo<=consulta.depois) {puts("A consulta não avançou para a próxima página.");ok=0;break;}
            consulta.depois=proximo;
        }
        if (ok) consultados++; else falhas++;
        clnt_destroy(cliente);
    }
    printf("Total de usuários exibidos: %" PRIu64 "\n",total);
    if (falhas) puts("Alguns estados não puderam ser consultados.");
    return consultados?0:4;
}

static int porta_disponivel(const char *ip,int porta) {
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if (fd<0) return 0;
    struct sockaddr_in destino={0};destino.sin_family=AF_INET;destino.sin_port=htons((uint16_t)porta);
    int ok=inet_pton(AF_INET,ip,&destino.sin_addr)==1;
    if (ok && connect(fd,(struct sockaddr *)&destino,sizeof(destino))<0) {
        if (errno==EINPROGRESS) {
            struct pollfd p={fd,POLLOUT,0};int erro=0;socklen_t tamanho=sizeof(erro);
            ok=poll(&p,1,150)>0 && getsockopt(fd,SOL_SOCKET,SO_ERROR,&erro,&tamanho)==0 && erro==0;
        } else ok=0;
    }
    close(fd);return ok;
}

static int consultar_saldo(const MunicipioConfig *m, RespostaRede *r) {
    const EstadoConfig *e=config_estado(m->local.estado);
    MensagemRede p={0};int enviado;
    p.operacao=OP_STATUS;p.local=m->local;criar_chave(p.atendimento.chave_atendimento);
    return e && requisitar_tcp(e->ip,e->porta_tcp,&p,r,&enviado)==0 && r->codigo==RESP_ATENDIDO;
}

static int mostrar_locais(void) {
    int estados=0,municipios=0,conectados=0;
    puts("\nEstados e municípios disponíveis");
    puts("Saldos separados. Totais disponíveis incluem apenas municípios conectados.");
    for (unsigned estado=0;estado<32;estado++) {
        const EstadoConfig *e=config_estado(estado);if (!e) continue;
        estados++;
        int online=porta_disponivel(e->ip,e->porta_tcp);
        unsigned consultas=0,vacinas=0;
        int consultados=0,cadastrados=0,ativos=0;
        printf("\nEstado %u: %s\n",estado,online?"disponível":"indisponível");
        for (int i=0;i<quantidade_municipios();i++) {
            const MunicipioConfig *m=municipio_config_indice(i);
            if (m->local.estado!=estado) continue;
            municipios++;cadastrados++;
            RespostaRede r={0};
            if (!online || !consultar_saldo(m,&r)) {
                printf("  Município %u | sem resposta | Consultas: -- | Vacinas: --\n",m->local.municipio);
                continue;
            }
            consultados++;
            printf("  Município %u | %s | Saldo de consultas: %d | Saldo de vacinas: %d\n",
                m->local.municipio,r.conectado?"conectado":"desconectado",r.consultas,r.vacinas);
            if (r.conectado) {
                conectados++;ativos++;consultas+=(unsigned)r.consultas;vacinas+=(unsigned)r.vacinas;
            }
        }
        if (consultados)
            printf("Estado %u | Consultas disponíveis: %u | Vacinas disponíveis: %u | Conectados: %d/%d%s\n",
                estado,consultas,vacinas,ativos,cadastrados,consultados<cadastrados?" | consulta parcial":"");
        else puts("Quantidades do estado não puderam ser consultadas.");
    }
    printf("\nEstados configurados: %d | Municípios cadastrados: %d | Municípios conectados: %d\n",
        estados,municipios,conectados);
    return 0;
}

static int sincronizar_federacao(int estado_selecionado) {
    int resultado=0, consultados=0;
    puts("\nSincronização com a federação");
    for (unsigned estado=0;estado<32;estado++) {
        if (!config_estado(estado) || (estado_selecionado>=0 && estado!=(unsigned)estado_selecionado)) continue;
        CLIENT *cliente=conectar_estado(estado);
        if (!cliente) {printf("Estado %u indisponível para sincronização.\n",estado);resultado=4;continue;}
        struct timeval prazo={10,0};clnt_control(cliente,CLSET_TIMEOUT,(char *)&prazo);
        int executar_envio=1;
        RespostaSincronizacaoRPC *r=sincronizar_federacao_rpc_1(&executar_envio,cliente);
        if (!r) {clnt_perror(cliente,"Sincronizar federação");resultado=4;}
        else {
            consultados++;
            printf("Estado %u: %.*s\nConfirmados nesta tentativa: %" PRIu64 " | Pendentes: %" PRIu64 "\n",
                   estado,(int)sizeof(r->mensagem),r->mensagem,(uint64_t)r->enviados,(uint64_t)r->pendentes);
            if (r->codigo_status) resultado=4;
        }
        clnt_destroy(cliente);
    }
    return consultados?resultado:4;
}

static int executar(int argc, char **argv) {
    if (argc==2 && !strcmp(argv[1],"locais")) return mostrar_locais();
    if ((argc==2 || argc==3) && (!strcmp(argv[1],"usuarios") || !strcmp(argv[1],"sincronizar-federacao"))) {
        int selecionado=-1;
        if (argc==3) {
            uint64_t estado;
            if (!ler_numero(argv[2],31,&estado) || !config_estado((unsigned)estado)) {
                fprintf(stderr,"Estado sem configuração.\n");return 1;
            }
            selecionado=(int)estado;
        }
        return !strcmp(argv[1],"usuarios")?mostrar_usuarios(selecionado):sincronizar_federacao(selecionado);
    }
    if (argc == 5 && strcmp(argv[1], "id") == 0) {
        uint64_t unico, estado, municipio;
        if (!ler_numero(argv[2], ID_UNICO_MAX, &unico) || !ler_numero(argv[3], 31, &estado) ||
            !ler_numero(argv[4], MUNICIPIO_MAX, &municipio))
            return 1;
        printf("ID_USUARIO=%" PRIu64 "\n",
               criar_id_64bit(unico, (uint8_t)estado, (uint16_t)municipio));
        return 0;
    }
    if ((argc == 5 || argc == 6) && strcmp(argv[1], "cadastro") == 0) {
        uint64_t estado, municipio, unico;
        if (strlen(argv[2]) >= 64 || !*argv[2] || !ler_numero(argv[3], 31, &estado) ||
            !ler_numero(argv[4], MUNICIPIO_MAX, &municipio) ||
            (argc == 6 && !ler_numero(argv[5], ID_UNICO_MAX, &unico)))
            return 1;
        SolicitacaoCadastroRPC pedido = {0};
        pedido.estado_origem = (unsigned int)estado;
        pedido.municipio_origem = (unsigned int)municipio;
        snprintf(pedido.nome, sizeof(pedido.nome), "%s", argv[2]);
        CLIENT *cliente = conectar_estado((unsigned int)estado);
        if (!cliente) {
            fprintf(stderr, "Estado indisponivel para cadastro\n");
            return 4;
        }
        int codigo = 2;
        for (int tentativa = 0; tentativa < 128; tentativa++) {
            if (argc == 5 && sortear_id(&unico) < 0)
                break;
            pedido.id_usuario = criar_id_64bit(unico, (uint8_t)estado, (uint16_t)municipio);
            RespostaCadastroRPC *resposta = cadastrar_usuario_rpc_1(&pedido, cliente);
            if (!resposta) {
                clnt_perror(cliente, "Cadastro");
                break;
            }
            codigo = resposta->codigo_status;
            /* A chave primaria confirma a reserva; uma colisao no sorteio gera outra tentativa. */
            if (argc == 5 && codigo == 1) {
                codigo = 2;
                continue;
            }
            printf("%s\n", resposta->mensagem);
            if (codigo < 2)
                printf("ID_UNICO=%" PRIu64 "\nID_USUARIO=%" PRIu64 "\n", unico,
                       (uint64_t)pedido.id_usuario);
            break;
        }
        if (codigo == 2)
            fprintf(stderr, "Nao foi possivel confirmar um novo cadastro.\n");
        clnt_destroy(cliente);
        return codigo < 2 ? 0 : 1;
    }
    if (argc < 4)
        goto uso;
    uint64_t estado, municipio;
    if (!ler_numero(argv[2], 31, &estado) || !ler_numero(argv[3], MUNICIPIO_MAX, &municipio))
        return 1;
    if (!config_municipio((unsigned int)estado, (unsigned int)municipio)) {
        fprintf(stderr, "Municipio sem configuracao\n");
        return 1;
    }
    MensagemRede pedido = {0};
    pedido.local.estado=(unsigned)estado;pedido.local.municipio=(unsigned)municipio;
    if (strcmp(argv[1], "atender") == 0 && (argc == 7 || argc == 8)) {
        uint64_t usuario, tipo;
        if (!ler_numero(argv[4], UINT64_MAX, &usuario) || !ler_numero(argv[5], 2, &tipo) ||
            tipo == 0 || !*argv[6] || strlen(argv[6]) >= 32)
            return 1;
        pedido.operacao = OP_ATENDER;
        pedido.atendimento.id_usuario = usuario;
        pedido.atendimento.estado_origem = extrair_estado(usuario);
        pedido.atendimento.municipio_origem = extrair_municipio(usuario);
        pedido.atendimento.tipo_evento = (int)tipo;
        snprintf(pedido.atendimento.detalhe, sizeof(pedido.atendimento.detalhe), "%s", argv[6]);
        if (argc == 8) {
            if (!*argv[7] || strlen(argv[7]) >= 64)
                return 1;
            snprintf(pedido.atendimento.chave_atendimento, 64, "%s", argv[7]);
        }
    } else if (argc == 4 || argc == 5) {
        if (strcmp(argv[1], "status") == 0)
            pedido.operacao = OP_STATUS;
        else if (strcmp(argv[1], "zerar") == 0)
            pedido.operacao = OP_ZERAR;
        else if (strcmp(argv[1], "fechar") == 0)
            pedido.operacao = OP_FECHAR;
        else if (strcmp(argv[1], "sincronizar") == 0)
            pedido.operacao = OP_SINCRONIZAR;
        else
            goto uso;
        if (argc == 5) {
            if (!*argv[4] || strlen(argv[4]) >= 64)
                return 1;
            snprintf(pedido.atendimento.chave_atendimento, 64, "%s", argv[4]);
        }
    } else
        goto uso;
    if (!pedido.atendimento.chave_atendimento[0])
        criar_chave(pedido.atendimento.chave_atendimento);
    RespostaRede resposta = {0};
    int recebido;
    if (pedido.operacao==OP_STATUS)
        recebido=consultar_saldo(config_municipio((unsigned)estado,(unsigned)municipio),&resposta)?0:-1;
    else
        recebido=requisitar_ipc((unsigned)estado,(unsigned)municipio,&pedido,&resposta);
    if (recebido<0) {
        fprintf(stderr,"Municipio ou estado sem resposta. Repita a operacao usando a mesma chave.\nCHAVE=%s\n",
                pedido.atendimento.chave_atendimento);
        return 4;
    }
    printf("CODIGO=%d\n%s\nCHAVE=%s\n",resposta.codigo,resposta.mensagem,pedido.atendimento.chave_atendimento);
    if (resposta.codigo<=RESP_SEM_COTA) {
        printf("CONSULTAS=%d\nVACINAS=%d\nCOTA=%d\nCONECTADO=%d\nLOCAIS=%u\nENVIADOS=%u\nRECEBIDOS=%u\n",
            resposta.consultas,resposta.vacinas,resposta.cota,resposta.conectado,
            resposta.locais,resposta.enviados,resposta.recebidos);
        printf("Saldo de consultas: %d | Saldo de vacinas: %d\n",resposta.consultas,resposta.vacinas);
        if (!resposta.conectado) puts("Cliente municipal desconectado; saldos preservados no estado.");
    }
    if (pedido.operacao == OP_ATENDER &&
        (resposta.codigo == RESP_ATENDIDO || resposta.codigo == RESP_ROTEADO))
        printf("ATENDIMENTO_EM=%u:%u\n", resposta.atendimento.estado_atendimento,
               resposta.atendimento.municipio_atendimento);
    return resposta.codigo <= RESP_ROTEADO ? 0 : resposta.codigo;
uso:
    fprintf(stderr,
            "Uso:\n"
            "  %s cadastro \"Nome\" estado municipio [id_unico_para_teste]\n"
            "  %s id id_unico estado municipio\n"
            "  %s atender estado municipio id_usuario tipo \"Detalhe\" [chave]\n"
            "  %s status|zerar|fechar|sincronizar estado municipio [chave]\n"
            "  %s usuarios [estado]\n"
            "  %s locais\n"
            "  %s sincronizar-federacao [estado]\n",
            argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
    return 1;
}

static int perguntar(const char *rotulo, char *valor, size_t tamanho) {
    printf("%s", rotulo);
    fflush(stdout);
    if (!fgets(valor, (int)tamanho, stdin))
        return 0;
    char *fim = strchr(valor, '\n');
    if (fim)
        *fim = 0;
    else if (!feof(stdin)) {
        int c;
        while ((c = getchar()) != '\n' && c != EOF) {
        }
        fprintf(stderr, "Valor muito longo\n");
        return 0;
    }
    return *valor != 0;
}

int main(int argc, char **argv) {
    if (carregar_configuracao() < 0)
        return 1;
    if (argc > 1)
        return executar(argc, argv);
    char opcao[16], nome[64], estado[16], municipio[16], id[32], tipo[16], detalhe[32];
    for (;;) {
        puts("\n1. Cadastrar usuário\n2. Mostrar usuários cadastrados\n"
             "3. Mostrar estados e municípios disponíveis\n4. Solicitação de atendimento\n"
             "5. Consultar informações do município\n6. Fechar mês\n"
             "7. Sincronizar com federação\n8. Sair / encerrar");
        if (!perguntar("Opção: ", opcao, sizeof(opcao)) || strcmp(opcao, "8") == 0)
            break;
        if (strcmp(opcao, "2") == 0) {
            mostrar_usuarios(-1);
            continue;
        }
        if (strcmp(opcao, "3") == 0) {
            mostrar_locais();
            continue;
        }
        if (strcmp(opcao, "7") == 0) {
            sincronizar_federacao(-1);
            continue;
        }
        if (strcmp(opcao, "1") == 0) {
            if (!perguntar("Nome: ", nome, sizeof(nome)) ||
                !perguntar("Estado de origem: ", estado, sizeof(estado)) ||
                !perguntar("Município de origem: ", municipio, sizeof(municipio)))
                continue;
            char *args[] = {argv[0], "cadastro", nome, estado, municipio};
            executar(5, args);
            continue;
        }
        const char *comando = NULL;
        if (strcmp(opcao, "4") == 0)
            comando = "atender";
        if (strcmp(opcao, "5") == 0)
            comando = "status";
        if (strcmp(opcao, "6") == 0)
            comando = "fechar";
        if (!comando) {
            puts("Opcao invalida");
            continue;
        }
        if (!perguntar("Estado do municipio acessado: ", estado, sizeof(estado)) ||
            !perguntar("Municipio acessado: ", municipio, sizeof(municipio)))
            continue;
        if (strcmp(comando, "atender") == 0) {
            if (!perguntar("ID_USUARIO de 64 bits (copie do cadastro): ", id, sizeof(id)) ||
                !perguntar("Tipo (1 consulta, 2 vacina): ", tipo, sizeof(tipo)) ||
                !perguntar("Detalhe: ", detalhe, sizeof(detalhe)))
                continue;
            char *args[] = {argv[0], "atender", estado, municipio, id, tipo, detalhe};
            executar(7, args);
        } else {
            char *args[] = {argv[0], (char *)comando, estado, municipio};
            executar(4, args);
        }
    }
    return 0;
}
