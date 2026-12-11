#include <dirent.h>
#include <limits.h>
/* Inicializacao nativa Linux: processos C, portas livres e menu no terminal. */
#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "comum.h"

static int processos_c_ativos(void) {
    char atual[PATH_MAX];
    if (!getcwd(atual, sizeof(atual))) return 1;
    DIR *dir = opendir("/proc");
    if (!dir) return 1;
    int quantidade = 0;
    struct dirent *entrada;
    while ((entrada = readdir(dir))) {
        if (entrada->d_name[0] < '0' || entrada->d_name[0] > '9') continue;
        char caminho[PATH_MAX], destino[PATH_MAX];
        snprintf(caminho, sizeof(caminho), "/proc/%s/cwd", entrada->d_name);
        ssize_t n = readlink(caminho, destino, sizeof(destino)-1);
        if (n < 0) continue;
        destino[n] = 0;
        if (strcmp(atual, destino)) continue;
        snprintf(caminho, sizeof(caminho), "/proc/%s/exe", entrada->d_name);
        n = readlink(caminho, destino, sizeof(destino)-1);
        if (n < 0) continue;
        destino[n] = 0;
        char *removido = strstr(destino, " (deleted)");
        if (removido) *removido = 0;
        const char *nome = strrchr(destino, '/'); nome = nome ? nome+1 : destino;
        if (!strcmp(nome,"estado_server") || !strcmp(nome,"municipio_client") ||
            !strcmp(nome,"federal_server")) quantidade++;
    }
    closedir(dir);
    return quantidade;
}


static volatile sig_atomic_t ativo=1;
static pid_t filhos[9];
static size_t total_filhos;
static int reservas[256], portas[256];
static size_t total_reservas;
static int portas_estado[32][2];
static unsigned quantidade_clientes=MUNICIPIOS_POR_ESTADO;
static FILE *arquivo_pids;
static char modo[16]="teste", ip_federal[64]="", protocolo[32]="professor";
static int porta_federal=80;

static void sinal_parar(int sinal){(void)sinal;ativo=0;}
static void pausa(void){struct timespec espera={0,50000000};nanosleep(&espera,NULL);}
static void fechar_reservas(void){
    for(size_t i=0;i<total_reservas;i++)if(reservas[i]>=0){close(reservas[i]);reservas[i]=-1;}
}
static int reservar(void){
    if(total_reservas==256)return -1;
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);
    if(fd<0)return -1;
    struct sockaddr_in endereco={0};endereco.sin_family=AF_INET;
    endereco.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(bind(fd,(struct sockaddr *)&endereco,sizeof(endereco))<0){close(fd);return -1;}
    socklen_t tamanho=sizeof(endereco);
    if(getsockname(fd,(struct sockaddr *)&endereco,&tamanho)<0){close(fd);return -1;}
    int porta=ntohs(endereco.sin_port);
    reservas[total_reservas]=fd;portas[total_reservas++]=porta;return porta;
}
static void liberar_porta(int porta){
    for(size_t i=0;i<total_reservas;i++)if(portas[i]==porta&&reservas[i]>=0){close(reservas[i]);reservas[i]=-1;return;}
}
static int pronta(int porta){
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_CLOEXEC,0);if(fd<0)return 0;
    struct sockaddr_in e={0};e.sin_family=AF_INET;e.sin_port=htons((uint16_t)porta);e.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int ok=connect(fd,(struct sockaddr *)&e,sizeof(e))==0;close(fd);return ok;
}
static void encerrar(void){
    fechar_reservas();
    for(size_t i=0;i<total_filhos;i++)if(filhos[i]>0)kill(filhos[i],SIGTERM);
    for(int t=0;t<120;t++){
        int pendentes=0;
        for(size_t i=0;i<total_filhos;i++)if(filhos[i]>0){
            pid_t n=waitpid(filhos[i],NULL,WNOHANG);
            if(n==filhos[i]||(n<0&&errno==ECHILD))filhos[i]=0;else pendentes++;
        }
        if(!pendentes)break;
        pausa();
    }
    for(size_t i=0;i<total_filhos;i++)if(filhos[i]>0){kill(filhos[i],SIGKILL);while(waitpid(filhos[i],NULL,0)<0&&errno==EINTR){}filhos[i]=0;}
    if(arquivo_pids){fclose(arquivo_pids);arquivo_pids=NULL;}
    unlink("dados/processos_demo.pid");
}
static int ler_porta(const char *s){uint64_t n;return numero_valido(s,65535,&n)&&n>0?(int)n:-1;}
static void ajuda(const char *programa){
    printf("Uso: %s [--teste | --federacao teste|externa] [--federal-ip IPv4] [--federal-porta 80]\n"
           "             [--municipios 1..10] [--federal-protocolo professor|texto-teste-v1]\n"
           "Sem argumentos, inicia o teste local. A federacao externa usa a porta 80.\n",programa);
}
static int configurar(int argc,char **argv){
    for(int i=1;i<argc;i++){
        if(!strcmp(argv[i],"--teste")){snprintf(modo,sizeof(modo),"teste");continue;}
        if(!strcmp(argv[i],"--help")||!strcmp(argv[i],"-h")){ajuda(argv[0]);return 1;}
        if(i+1>=argc){ajuda(argv[0]);return -1;}
        const char *opcao=argv[i],*valor=argv[++i];
        if(!strcmp(opcao,"--federacao"))snprintf(modo,sizeof(modo),"%s",valor);
        else if(!strcmp(opcao,"--federal-ip"))snprintf(ip_federal,sizeof(ip_federal),"%s",valor);
        else if(!strcmp(opcao,"--federal-porta"))porta_federal=ler_porta(valor);
        else if(!strcmp(opcao,"--municipios")){uint64_t n;if(!numero_valido(valor,10,&n)||!n)return -1;quantidade_clientes=(unsigned)n;}
        else if(!strcmp(opcao,"--federal-protocolo"))snprintf(protocolo,sizeof(protocolo),"%s",valor);
        else {ajuda(argv[0]);return -1;}
    }
    if((strcmp(modo,"teste")&&strcmp(modo,"externa"))||porta_federal<1||
       (strcmp(protocolo,"professor")&&strcmp(protocolo,"texto-teste-v1"))){fprintf(stderr,"Configuracao da federacao invalida.\n");return -1;}
    struct in_addr ip;
    if(!strcmp(modo,"externa")&&inet_pton(AF_INET,ip_federal,&ip)!=1){fprintf(stderr,"Informe o IPv4 da federacao do professor.\n");return -1;}
    return 0;
}
static void exportar(FILE *f,const char *chave,const char *valor){
    fprintf(f,"export %s='",chave);
    for(const char *p=valor;*p;p++){if(*p=='\'')fputs("'\\''",f);else fputc(*p,f);}
    fputs("'\n",f);
}
static int ambiente(int porta_teste){
    char numero[16];snprintf(numero,sizeof(numero),"%d",!strcmp(modo,"teste")?porta_teste:porta_federal);
    if(setenv("FEDERAL_IP",!strcmp(modo,"teste")?"127.0.0.1":ip_federal,1)<0 ||
       setenv("FEDERAL_PORTA",numero,1)<0 ||
       setenv("FEDERAL_PROTOCOLO",!strcmp(modo,"teste")?"texto-teste-v1":protocolo,1)<0 ||
       setenv("CONFIG_ESTADOS","dados/estados_demo.conf",1)<0 ||
       setenv("CONFIG_MUNICIPIOS","dados/municipios_demo.conf",1)<0)return -1;
    unsetenv("BANCO_ESTADO");unsetenv("BANCO_FEDERAL");
    FILE *f=fopen("dados/ambiente_demo.sh","w");if(!f)return -1;
    const char *chaves[]={"FEDERAL_IP","FEDERAL_PORTA","FEDERAL_PROTOCOLO","CONFIG_ESTADOS","CONFIG_MUNICIPIOS"};
    for(size_t i=0;i<5;i++)exportar(f,chaves[i],getenv(chaves[i]));
    return fclose(f)==0?0:-1;
}
static int gerar_portas(void){
    for(unsigned i=0;i<32;i++)if(config_estado(i)){
        portas_estado[i][0]=reservar();portas_estado[i][1]=reservar();
        if(portas_estado[i][0]<0||portas_estado[i][1]<0)return -1;
    }
    FILE *f=fopen("dados/estados_demo.conf","w");if(!f)return -1;
    for(unsigned i=0;i<32;i++)if(config_estado(i))fprintf(f,"%u 127.0.0.1 %d %d\n",i,portas_estado[i][0],portas_estado[i][1]);
    if(fclose(f))return -1;
    f=fopen("dados/municipios_demo.conf","w");if(!f)return -1;
    for(int i=0;i<quantidade_municipios();i++){
        const MunicipioConfig *m=municipio_config_indice(i);
        fprintf(f,"%u %u %u\n",m->local.estado,m->local.municipio,m->servicos);
    }
    return fclose(f)==0?0:-1;
}
static int aguardar_clientes(void){
    for(int t=0;t<100&&ativo;t++){
        int prontos=1;
        for(unsigned estado=1;estado<=2;estado++){
            unsigned vistos=0;
            for(int i=0;i<quantidade_municipios() && vistos<quantidade_clientes;i++){
                const MunicipioConfig *m=municipio_config_indice(i);
                if(m->local.estado!=estado)continue;
                vistos++;
                MensagemRede p={0};RespostaRede r={0};int enviado;
                p.operacao=OP_STATUS;p.local=m->local;criar_chave(p.atendimento.chave_atendimento);
                if(requisitar_tcp("127.0.0.1",portas_estado[estado][1],&p,&r,&enviado)<0 ||
                   r.codigo!=RESP_ATENDIDO || !r.conectado){prontos=0;break;}
            }
        }
        if(prontos)return 0;
        pausa();
    }
    fprintf(stderr,"Nem todos os clientes municipais conectaram; confira dados/processo_*.log\n");return -1;
}
static pid_t criar_processo(const char *nome,char *const args[],int menu){
    int fd=-1;char log[160];
    if(!menu){snprintf(log,sizeof(log),"dados/processo_%s.log",nome);fd=open(log,O_CREAT|O_WRONLY|O_TRUNC|O_CLOEXEC,0600);if(fd<0)return -1;}
    pid_t pai=getpid(),pid=fork();
    if(pid==0){
        signal(SIGINT,SIG_DFL);signal(SIGTERM,SIG_DFL);signal(SIGHUP,SIG_DFL);
        if(prctl(PR_SET_PDEATHSIG,SIGTERM)<0||getppid()!=pai)_exit(1);
        if(!menu){setpgid(0,0);int entrada=open("/dev/null",O_RDONLY);if(entrada<0||dup2(entrada,STDIN_FILENO)<0||dup2(fd,STDOUT_FILENO)<0||dup2(fd,STDERR_FILENO)<0)_exit(1);close(entrada);close(fd);}
        execv(args[0],args);perror(args[0]);_exit(127);
    }
    if(fd>=0)close(fd);
    if(pid<0)return -1;
    filhos[total_filhos++]=pid;
    fprintf(arquivo_pids,"%s %ld\n",nome,(long)pid);fflush(arquivo_pids);return pid;
}
static int iniciar(const char *nome,char *const args[],int porta1,int porta2){
    liberar_porta(porta1);if(porta2>0)liberar_porta(porta2);
    pid_t pid=criar_processo(nome,args,0);if(pid<0)return -1;
    for(int t=0;t<100&&ativo;t++){
        int status;pid_t n=waitpid(pid,&status,WNOHANG);
        if(n==pid){filhos[total_filhos-1]=0;fprintf(stderr,"Falha em %s; confira dados/processo_%s.log\n",nome,nome);return -1;}
        if(pronta(porta1)&&(porta2<=0||pronta(porta2)))return 0;
        pausa();
    }
    fprintf(stderr,"O servico %s nao iniciou.\n",nome);return -1;
}
int main(int argc,char **argv){
    int configurado=configurar(argc,argv);if(configurado)return configurado>0?0:1;
    if(mkdir("dados",0700)<0&&errno!=EEXIST){perror("dados");return 1;}
    int trava=open("dados/demonstracao.lock",O_CREAT|O_RDWR|O_CLOEXEC,0600);
    if(trava<0||flock(trava,LOCK_EX|LOCK_NB)<0){fprintf(stderr,"Ja existe uma demonstracao aberta nesta pasta.\n");if(trava>=0)close(trava);return 1;}
    struct sigaction acao={0};acao.sa_handler=sinal_parar;sigemptyset(&acao.sa_mask);
    sigaction(SIGINT,&acao,NULL);sigaction(SIGTERM,&acao,NULL);sigaction(SIGHUP,&acao,NULL);
    int resultado=1;
    for(int t=0;t<120&&processos_c_ativos()&&ativo;t++)pausa();
    if(!ativo||processos_c_ativos()){fprintf(stderr,"Encerre os processos desta pasta antes de iniciar.\n");goto fim;}
    if(carregar_configuracao()<0)goto fim;
    const char *binarios[]={"./estado_server","./municipio_client","./usuario_client","./federal_server"};
    for(size_t i=0;i<4;i++)if(access(binarios[i],X_OK)<0){fprintf(stderr,"Execute make antes de iniciar.\n");goto fim;}
    if(!config_estado(1)||!config_estado(2)){fprintf(stderr,"A demonstracao requer estados 1 e 2.\n");goto fim;}
    int porta_teste=!strcmp(modo,"teste")?reservar():0;
    if(porta_teste<0||gerar_portas()<0||ambiente(porta_teste)<0)goto fim;
    arquivo_pids=fopen("dados/processos_demo.pid","w");if(!arquivo_pids)goto fim;
    fcntl(fileno(arquivo_pids),F_SETFD,FD_CLOEXEC);
    char *federal[]={"./federal_server",NULL};
    if(!strcmp(modo,"teste")&&iniciar("federal",federal,porta_teste,0)<0)goto fim;
    char quantidade[16];snprintf(quantidade,sizeof(quantidade),"%u",quantidade_clientes);
    char *estado1[]={"./estado_server","1",quantidade,NULL},*estado2[]={"./estado_server","2",quantidade,NULL};
    if(iniciar("estado_1",estado1,portas_estado[1][0],portas_estado[1][1])<0||
       iniciar("estado_2",estado2,portas_estado[2][0],portas_estado[2][1])<0 || aguardar_clientes()<0)goto fim;
    fechar_reservas();
    if(!strcmp(modo,"teste"))puts("Federacao simulada: somente para testes locais.");
    else printf("Federacao do professor: %s:%d. Protocolo: %s.\n",ip_federal,porta_federal,protocolo);
    printf("Sistema pronto: dois estados, ate %u clientes municipais por estado, criados com fork.\n",quantidade_clientes);
    puts("50 consultas e 50 vacinas por municipio. Bancos somente nos estados, em dados/.");
    puts("A opção 8 encerra a demonstração e conserva os bancos.");fflush(stdout);
    char *cliente[]={"./usuario_client",NULL};pid_t menu=criar_processo("usuario_client",cliente,1);
    if(menu<0)goto fim;
    while(ativo){int status;pid_t pid=waitpid(-1,&status,0);
        if(pid<0){if(errno==EINTR)continue;break;}
        for(size_t i=0;i<total_filhos;i++)if(filhos[i]==pid)filhos[i]=0;
        if(pid==menu){resultado=WIFEXITED(status)?WEXITSTATUS(status):1;break;}
        fprintf(stderr,"Um servico encerrou inesperadamente; confira dados/processo_*.log\n");break;
    }
    if(!ativo)resultado=0;
fim:
    encerrar();close(trava);return resultado;
}
