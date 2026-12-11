/* Estado servidor: um banco, clientes municipais persistentes criados com fork + exec. */
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "comum.h"

extern void rotas_estadual_prog_1(struct svc_req *, SVCXPRT *);
static unsigned int id_estado=1;
static const char *ip_federal="127.0.0.1";
static int porta_federal=80;
static const EstadoConfig *config;
static volatile sig_atomic_t ativo=1;
static char arquivo_log[128];
static pid_t filhos[MUNICIPIOS_POR_ESTADO];
static unsigned int selecionados[MUNICIPIOS_POR_ESTADO];
static int total_filhos;
#define MAX_CONEXOES 64
static struct {int fd; int municipio; time_t ultima;} clientes[MAX_CONEXOES];
static void parar(int sinal) {(void)sinal;ativo=0;}

static int conectado(unsigned municipio) {
    for (int i=0;i<MAX_CONEXOES;i++)
        if (clientes[i].fd>=0 && clientes[i].municipio==(int)municipio) return 1;
    return 0;
}
static int municipios_ativos(unsigned int lista[MUNICIPIOS_POR_ESTADO]) {
    int n=0;
    for (int i=0;i<total_filhos;i++) if (conectado(selecionados[i])) lista[n++]=selecionados[i];
    return n;
}
static void reenviar_pendencias(void) {
    int64_t cursor=0,id;
    int municipio;
    NotificacaoAtendimento a;
    for (int i=0;i<4 && banco_proxima_pendencia(cursor,&id,&a,&municipio)==1;i++) {
        cursor=id;
        const EstadoConfig *e=config_estado(a.estado_origem);
        MensagemRede p={0}; RespostaRede r={0};int enviado=0;
        p.operacao=OP_NOTIFICAR;p.local.estado=a.estado_origem;
        p.local.municipio=a.municipio_origem;p.atendimento=a;
        int ok=e && requisitar_tcp(e->ip,e->porta_tcp,&p,&r,&enviado)==0 &&
            r.codigo==RESP_ATENDIDO && !strcmp(r.atendimento.chave_atendimento,a.chave_atendimento);
        banco_marcar_tentativa(a.chave_atendimento,ok);
        if (!ok) break;
        registrar_log(arquivo_log,"ESTADO_ORIGEM_CONFIRMOU",a.chave_atendimento);
    }
}

/* Adaptador da federacao: texto-teste-v1 pertence somente ao simulador. */
static int enviar_atualizacao_mensal_federal(const FechamentoBanco *f) {
    const char *protocolo = getenv("FEDERAL_PROTOCOLO");
    if (!protocolo || strcmp(protocolo, "texto-teste-v1") != 0)
        return 0; /* Protocolo oficial ainda nao disponibilizado: conserva o fechamento pendente. */
    int sock = conectar_tcp(ip_federal, porta_federal);
    if (sock < 0)
        return 0;
    char mensagem[256];
    uint64_t total = (uint64_t)f->atendimentos_locais + f->recebidos_outros;
    snprintf(mensagem, sizeof(mensagem),
             "ATUALIZACAO_MENSAL:ESTADO=%u:TOTAL=%" PRIu64 ":COMPETENCIA=%s:MUNICIPIO=%u:TIPO=%d\n",
             f->estado_id, total, f->competencia, f->municipio_id, f->tipo_evento);
    int confirmado = 0;
    if (enviar_texto(sock, mensagem) == 0 && receber_texto(sock, mensagem, sizeof(mensagem)) > 0 &&
        strncmp(mensagem, "QUERY_PENDENCIAS", 16) == 0) {
        int pendencias = banco_contar_pendencias();
        if (pendencias >= 0) {
            snprintf(mensagem, sizeof(mensagem), "%d\n", pendencias);
            confirmado = enviar_texto(sock, mensagem) == 0 &&
                         receber_texto(sock, mensagem, sizeof(mensagem)) > 0 &&
                         strcmp(mensagem, "CONFIRMACAO_MENSAL_OK") == 0;
        }
    }
    close(sock);
    return confirmado;
}

static void sincronizar_fechamentos(void) {
    FechamentoBanco f;
    int64_t cursor = 0;
    while (banco_proximo_fechamento(cursor, &f) == 1) {
        cursor = f.id;
        if (!enviar_atualizacao_mensal_federal(&f))
            return;
        if (banco_confirmar_fechamento(f.id) < 0) {
            fprintf(stderr, "Fechamento: %s\n", banco_erro());
            return;
        }
    }
}

RespostaCadastroRPC *cadastrar_usuario_rpc_1_svc(SolicitacaoCadastroRPC *a, struct svc_req *req) {
    (void)req;
    static RespostaCadastroRPC r;
    memset(&r, 0, sizeof(r));
    if (!memchr(a->nome, 0, sizeof(a->nome)) || !a->nome[0] || a->estado_origem != id_estado ||
        !config_municipio(id_estado,a->municipio_origem) || extrair_estado(a->id_usuario) != a->estado_origem ||
        extrair_municipio(a->id_usuario) != a->municipio_origem) {
        r.codigo_status = 2;
        snprintf(r.mensagem, sizeof(r.mensagem), "Nome, identificador ou estado invalido");
        return &r;
    }
    RegistroUsuario u = {0};
    u.id_usuario = a->id_usuario;
    snprintf(u.nome, sizeof(u.nome), "%s", a->nome);
    u.estado_origem = a->estado_origem;
    u.municipio_origem = a->municipio_origem;
    int resultado = banco_cadastrar_usuario(&u);
    r.codigo_status = resultado < 0 ? 2 : resultado;
    snprintf(r.mensagem, sizeof(r.mensagem), "%s no estado %u",
             resultado < 0 ? "Erro ao cadastrar"
                           : (resultado ? "Usuario ja cadastrado" : "Usuario salvo"),
             id_estado);
    if (resultado == 0) {
        char id[32];
        snprintf(id, sizeof(id), "%" PRIu64, u.id_usuario);
        registrar_log(arquivo_log, "CADASTRO", id);
    }
    return &r;
}

RespostaUsuariosRPC *listar_usuarios_rpc_1_svc(ConsultaUsuariosRPC *a, struct svc_req *req) {
    (void)req;
    static RespostaUsuariosRPC r;
    static UsuarioListadoRPC lista[USUARIOS_POR_PAGINA];
    RegistroUsuario usuarios[USUARIOS_POR_PAGINA];
    memset(&r,0,sizeof(r));
    if (a->depois>INT64_MAX) {
        r.codigo_status=2;
        snprintf(r.mensagem,sizeof(r.mensagem),"Pagina de usuarios invalida");
        return &r;
    }
    int64_t proximo; int tem_mais;
    int n=banco_listar_usuarios(id_estado,(int64_t)a->depois,usuarios,USUARIOS_POR_PAGINA,&proximo,&tem_mais);
    if (n<0) {
        r.codigo_status=2;
        snprintf(r.mensagem,sizeof(r.mensagem),"Erro ao consultar usuarios: %.85s",banco_erro());
        return &r;
    }
    for (int i=0;i<n;i++) {
        lista[i].id_usuario=usuarios[i].id_usuario;
        snprintf(lista[i].nome,sizeof(lista[i].nome),"%s",usuarios[i].nome);
        lista[i].estado_origem=usuarios[i].estado_origem;
        lista[i].municipio_origem=usuarios[i].municipio_origem;
    }
    r.usuarios.usuarios_val=lista;
    r.usuarios.usuarios_len=(u_int)n;
    r.proximo=(uint64_t)proximo;
    r.tem_mais=tem_mais;
    snprintf(r.mensagem,sizeof(r.mensagem),"Usuarios do estado %u",id_estado);
    return &r;
}

RespostaSincronizacaoRPC *sincronizar_federacao_rpc_1_svc(int *a, struct svc_req *req) {
    (void)req;
    static RespostaSincronizacaoRPC r;
    memset(&r,0,sizeof(r));
    if (*a!=1) {
        r.codigo_status=2;
        snprintf(r.mensagem,sizeof(r.mensagem),"Solicitacao de sincronizacao invalida");
        return &r;
    }
    int64_t antes, depois;
    if (banco_fechamentos_pendentes(&antes)<0) goto erro;
    sincronizar_fechamentos();
    if (banco_fechamentos_pendentes(&depois)<0) goto erro;
    r.enviados=(uint64_t)(antes>depois?antes-depois:0);
    r.pendentes=(uint64_t)depois;
    r.codigo_status=depois?1:0;
    const char *protocolo=getenv("FEDERAL_PROTOCOLO");
    if (depois && (!protocolo || strcmp(protocolo,"texto-teste-v1")))
        snprintf(r.mensagem,sizeof(r.mensagem),"Integracao oficial ainda nao configurada. Pendencias preservadas.");
    else if (depois)
        snprintf(r.mensagem,sizeof(r.mensagem),"A federacao nao confirmou todos os fechamentos. Pendencias preservadas.");
    else
        snprintf(r.mensagem,sizeof(r.mensagem),"Nao ha fechamentos pendentes de confirmacao.");
    registrar_log(arquivo_log,"SINCRONIZAR_FEDERACAO",r.mensagem);
    return &r;
erro:
    r.codigo_status=2;
    snprintf(r.mensagem,sizeof(r.mensagem),"Erro ao consultar pendencias: %.145s",banco_erro());
    return &r;
}


static void desconectar(int i) {
    if (clientes[i].fd>=0) close(clientes[i].fd);
    clientes[i].fd=-1;clientes[i].municipio=-1;
}
static void receber_cliente(int i) {
    MensagemRede p;
    RespostaRede r={0};r.codigo=RESP_ERRO;
    int fd=clientes[i].fd;
    if (receber_mensagem(fd,&p)<0) {desconectar(i);return;}
    clientes[i].ultima=time(NULL);
    if (p.operacao==OP_CONECTAR && clientes[i].municipio<0 && p.local.estado==id_estado) {
        int permitido=0;
        for (int j=0;j<total_filhos;j++) if (selecionados[j]==p.local.municipio) permitido=1;
        if (permitido) {
            for (int j=0;j<MAX_CONEXOES;j++)
                if (j!=i && clientes[j].fd>=0 && clientes[j].municipio==(int)p.local.municipio) desconectar(j);
            clientes[i].municipio=(int)p.local.municipio;
            r.codigo=RESP_ATENDIDO;r.conectado=1;
            snprintf(r.mensagem,sizeof(r.mensagem),"Cliente municipal conectado ao estado %u",id_estado);
            char ref[32];snprintf(ref,sizeof(ref),"%u:%u",id_estado,p.local.municipio);
            registrar_log(arquivo_log,"CLIENTE_CONECTADO",ref);
        }
    } else if (p.operacao==OP_NOTIFICAR && clientes[i].municipio<0 &&
               atendimento_valido(&p.atendimento) && p.atendimento.estado_origem==id_estado &&
               p.atendimento.estado_atendimento!=id_estado &&
               config_municipio(id_estado,p.atendimento.municipio_origem) &&
               config_municipio(p.atendimento.estado_atendimento,p.atendimento.municipio_atendimento)) {
        if (banco_registrar_atendimento_estado(&p.atendimento,id_estado)>=0) {
            r.codigo=RESP_ATENDIDO;r.atendimento=p.atendimento;
            snprintf(r.mensagem,sizeof(r.mensagem),"Notificacao salva no banco de origem");
            registrar_log(arquivo_log,"NOTIFICACAO_RECEBIDA",p.atendimento.chave_atendimento);
        }
    } else if (p.local.estado==id_estado &&
               ((clientes[i].municipio>=0 && p.local.municipio==(unsigned)clientes[i].municipio) ||
                (clientes[i].municipio<0 && p.operacao==OP_STATUS))) {
        unsigned int lista[MUNICIPIOS_POR_ESTADO];int n=municipios_ativos(lista);
        estadual_processar(&p,&r,lista,n);
        r.conectado=conectado(p.local.municipio);
        if (p.operacao!=OP_PING && p.operacao!=OP_STATUS && r.codigo<=RESP_ROTEADO)
            registrar_log(arquivo_log,"OPERACAO_MUNICIPAL",p.atendimento.chave_atendimento);
    } else snprintf(r.mensagem,sizeof(r.mensagem),"Cliente ou operacao nao autorizado");
    if (enviar_resposta(fd,&r)<0 || clientes[i].municipio<0) desconectar(i);
}

static int criar_clientes(int tcp,int rpc_fd) {
    FILE *pids;
    char caminho[128];snprintf(caminho,sizeof(caminho),"dados/clientes_estado_%u.pid",id_estado);
    pids=fopen(caminho,"w");if (!pids) return -1;
    fcntl(fileno(pids),F_SETFD,FD_CLOEXEC);
    for (int i=0;i<total_filhos;i++) {
        fflush(NULL);
        pid_t pai=getpid(),pid=fork();
        if (pid==0) {
            signal(SIGINT,SIG_DFL);signal(SIGTERM,SIG_DFL);
            if (prctl(PR_SET_PDEATHSIG,SIGTERM)<0 || getppid()!=pai) _exit(1);
            close(tcp);close(rpc_fd);
            char municipio[16],estado[16],log[128];
            snprintf(municipio,sizeof(municipio),"%u",selecionados[i]);
            snprintf(estado,sizeof(estado),"%u",id_estado);
            snprintf(log,sizeof(log),"dados/processo_municipio_%u_%u.log",id_estado,selecionados[i]);
            int fd=open(log,O_CREAT|O_WRONLY|O_TRUNC|O_CLOEXEC,0600);
            if (fd<0 || dup2(fd,STDOUT_FILENO)<0 || dup2(fd,STDERR_FILENO)<0) _exit(1);
            close(fd);
            execl("./municipio_client","municipio_client",municipio,estado,(char *)NULL);
            _exit(127);
        }
        if (pid<0) {fclose(pids);return -1;}
        filhos[i]=pid;
        fprintf(pids,"%u %ld\n",selecionados[i],(long)pid);fflush(pids);
    }
    fclose(pids);return 0;
}

static void encerrar_clientes(void) {
    for (int i=0;i<MAX_CONEXOES;i++) desconectar(i);
    for (int i=0;i<total_filhos;i++) if (filhos[i]>0) kill(filhos[i],SIGTERM);
    for (int t=0;t<60;t++) {
        int pendentes=0;
        for (int i=0;i<total_filhos;i++) if (filhos[i]>0) {
            pid_t pid=waitpid(filhos[i],NULL,WNOHANG);
            if (pid==filhos[i] || (pid<0 && errno==ECHILD)) filhos[i]=0; else pendentes++;
        }
        if (!pendentes) break;
        struct timespec pausa={0,50000000};nanosleep(&pausa,NULL);
    }
    for (int i=0;i<total_filhos;i++) if (filhos[i]>0) {
        kill(filhos[i],SIGKILL);while (waitpid(filhos[i],NULL,0)<0 && errno==EINTR) {}
    }
    char caminho[128];snprintf(caminho,sizeof(caminho),"dados/clientes_estado_%u.pid",id_estado);unlink(caminho);
}

int main(int argc,char **argv) {
    uint64_t estado=1,limite=MUNICIPIOS_POR_ESTADO,numero;
    if (argc>3 || (argc>1 && !numero_valido(argv[1],ESTADO_MAX,&estado)) ||
        (argc>2 && (!numero_valido(argv[2],MUNICIPIOS_POR_ESTADO,&limite) || limite<1)) ||
        carregar_configuracao()<0) {
        fprintf(stderr,"Uso: %s estado [quantidade_de_municipios_1_a_10]\n",argv[0]);return 1;
    }
    id_estado=(unsigned)estado;config=config_estado(id_estado);
    if (!config) {fprintf(stderr,"Estado sem configuracao\n");return 1;}
    for (int i=0;i<MAX_CONEXOES;i++) {clientes[i].fd=-1;clientes[i].municipio=-1;}
    for (int i=0;i<quantidade_municipios();i++) {
        const MunicipioConfig *m=municipio_config_indice(i);
        if (m->local.estado!=id_estado) continue;
        char antigo[128];snprintf(antigo,sizeof(antigo),"dados/municipio_%u_%u.db",id_estado,m->local.municipio);
        if (access(antigo,F_OK)==0) {
            fprintf(stderr,"Base municipal antiga encontrada. Preserve dados/ e extraia em outra pasta.\n");return 1;
        }
        if (total_filhos<(int)limite) selecionados[total_filhos++]=m->local.municipio;
    }
    if (!total_filhos) {fprintf(stderr,"Estado sem municipios\n");return 1;}
    const char *ip=getenv("FEDERAL_IP");if (ip && *ip) ip_federal=ip;
    const char *porta=getenv("FEDERAL_PORTA");
    if (porta) {
        if (!numero_valido(porta,65535,&numero) || !numero) return 1;
        porta_federal=(int)numero;
    }
    char caminho[128],trava[128];
    snprintf(caminho,sizeof(caminho),"dados/estado_%u.db",id_estado);
    snprintf(arquivo_log,sizeof(arquivo_log),"dados/estado_%u.log",id_estado);
    if (mkdir("dados",0700)<0 && errno!=EEXIST) return 1;
    snprintf(trava,sizeof(trava),"dados/estado_%u.lock",id_estado);
    int lock=open(trava,O_CREAT|O_RDWR|O_CLOEXEC,0600);
    if (lock<0 || flock(lock,LOCK_EX|LOCK_NB)<0) {
        fprintf(stderr,"Estado ja iniciado\n");if (lock>=0) close(lock);return 1;
    }
    const char *personalizado=getenv("BANCO_ESTADO");
    const char *banco=personalizado && *personalizado?personalizado:caminho;
    if (banco_abrir(banco)<0) {fprintf(stderr,"Banco: %s\n",banco_erro());close(lock);return 1;}
    /* Fecha antes do fork: nenhum cliente herda uma conexao SQLite aberta. */
    if (estadual_iniciar(id_estado)<0) {banco_fechar();close(lock);return 1;}
    banco_fechar();
    signal(SIGTERM,parar);signal(SIGINT,parar);
    int tcp=servidor_tcp(config->porta_tcp),rpc_fd=servidor_tcp(config->porta_rpc),resultado=1;
    SVCXPRT *transporte=NULL;
    if (tcp<0 || rpc_fd<0) {perror("Portas do estado");goto fim;}
    if (criar_clientes(tcp,rpc_fd)<0 || banco_abrir(banco)<0) goto fim;
    transporte=svctcp_create(rpc_fd,0,0);
    if (!transporte || !svc_register(transporte,ROTAS_ESTADUAL_PROG,ROTAS_ESTADUAL_VER,rotas_estadual_prog_1,0)) {
        fprintf(stderr,"Falha ao registrar RPC\n");goto fim;
    }
    printf("[ESTADO %u] Servidor TCP %d | RPC %d | %d clientes por fork | banco exclusivo do estado\n",
        id_estado,config->porta_tcp,config->porta_rpc,total_filhos);fflush(stdout);
    time_t ultima=0;
    while (ativo) {
        fd_set leitura=svc_fdset;FD_SET(tcp,&leitura);
        int max=svc_maxfd>tcp?svc_maxfd:tcp;
        for (int i=0;i<MAX_CONEXOES;i++) if (clientes[i].fd>=0) {
            FD_SET(clientes[i].fd,&leitura);if (clientes[i].fd>max) max=clientes[i].fd;
        }
        struct timeval espera={0,100000};
        int n=select(max+1,&leitura,NULL,NULL,&espera);
        if (n<0) {if (errno==EINTR) continue;break;}
        if (n>0) {
            fd_set rpc_leitura=leitura;
            FD_CLR(tcp,&rpc_leitura);
            for (int i=0;i<MAX_CONEXOES;i++)
                if (clientes[i].fd>=0) FD_CLR(clientes[i].fd,&rpc_leitura);
            if (FD_ISSET(tcp,&leitura)) {
                FD_CLR(tcp,&leitura);
                int fd=accept(tcp,NULL,NULL),salvo=0;
                if (fd>=0 && fd<FD_SETSIZE) {
                    configurar_timeout(fd);fcntl(fd,F_SETFD,FD_CLOEXEC);
                    for (int i=0;i<MAX_CONEXOES;i++) if (clientes[i].fd<0) {
                        clientes[i].fd=fd;clientes[i].municipio=-1;clientes[i].ultima=time(NULL);salvo=1;break;
                    }
                }
                if (!salvo && fd>=0) close(fd);
            }
            for (int i=0;i<MAX_CONEXOES;i++) if (clientes[i].fd>=0) {
                int fd=clientes[i].fd;
                if (FD_ISSET(fd,&leitura)) {FD_CLR(fd,&leitura);receber_cliente(i);}
            }
            svc_getreqset(&rpc_leitura);
        }
        for (int i=0;i<MAX_CONEXOES;i++)
            if (clientes[i].fd>=0 && clientes[i].municipio<0 && time(NULL)-clientes[i].ultima>=2) desconectar(i);
        int status;pid_t pid;
        while ((pid=waitpid(-1,&status,WNOHANG))>0)
            for (int i=0;i<total_filhos;i++) if (filhos[i]==pid) {
                filhos[i]=0;fprintf(stderr,"Cliente %u encerrou; pode ser reiniciado separadamente.\n",selecionados[i]);
            }
        if (time(NULL)-ultima>=2) {
            ultima=time(NULL);reenviar_pendencias();sincronizar_fechamentos();
        }
    }
    resultado=0;
fim:
    encerrar_clientes();
    if (transporte) svc_destroy(transporte); else if (rpc_fd>=0) close(rpc_fd);
    if (tcp>=0) close(tcp);
    banco_fechar();close(lock);return resultado;
}
