/* Cliente municipal: IPC com o menu e conexao TCP persistente com o estado. */
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/msg.h>
#include <time.h>
#include <unistd.h>
#include "comum.h"

static volatile sig_atomic_t ativo=1;
static void parar(int sinal) {(void)sinal;ativo=0;}
static int conectar(const EstadoConfig *estado, Localidade local) {
    int fd=conectar_tcp(estado->ip,estado->porta_tcp);
    if (fd<0) return -1;
    MensagemRede p={0}; RespostaRede r={0};
    p.operacao=OP_CONECTAR;p.local=local;
    criar_chave(p.atendimento.chave_atendimento);
    if (requisitar_fd(fd,&p,&r)<0 || r.codigo!=RESP_ATENDIDO) {close(fd);return -1;}
    return fd;
}

int main(int argc,char **argv) {
    uint64_t estado,municipio;
    if (argc!=3 || !numero_valido(argv[1],MUNICIPIO_MAX,&municipio) ||
        !numero_valido(argv[2],ESTADO_MAX,&estado) || carregar_configuracao()<0 ||
        !config_municipio((unsigned)estado,(unsigned)municipio)) {
        fprintf(stderr,"Uso: %s municipio estado\n",argv[0]);return 1;
    }
    Localidade local={(unsigned)estado,(unsigned)municipio};
    const EstadoConfig *servidor=config_estado(local.estado);
    char caminho[128],log[128];
    snprintf(caminho,sizeof(caminho),"dados/municipio_%u_%u.lock",local.estado,local.municipio);
    snprintf(log,sizeof(log),"dados/municipio_%u_%u.log",local.estado,local.municipio);
    int trava=open(caminho,O_CREAT|O_RDWR|O_CLOEXEC,0600);
    if (trava<0 || flock(trava,LOCK_EX|LOCK_NB)<0) {
        fprintf(stderr,"Cliente municipal ja iniciado ou pasta dados/ indisponivel\n");
        if (trava>=0) close(trava);
        return 1;
    }
    int fila=abrir_ipc_local(local.estado,local.municipio);
    if (fila<0) {perror("IPC municipal");close(trava);return 1;}
    signal(SIGTERM,parar);signal(SIGINT,parar);
    int fd=-1;
    time_t ultima=0;
    printf("[MUNICIPIO %u:%u] Cliente TCP de %s:%d | IPC local | sem banco proprio\n",
        local.estado,local.municipio,servidor->ip,servidor->porta_tcp);
    fflush(stdout);
    while (ativo) {
        time_t agora=time(NULL);
        if (agora!=ultima) {
            ultima=agora;
            if (fd<0) {
                fd=conectar(servidor,local);
                if (fd>=0) registrar_log(log,"ESTADO_CONECTADO","");
            } else {
                MensagemRede p={0}; RespostaRede r={0};
                p.operacao=OP_PING;p.local=local;criar_chave(p.atendimento.chave_atendimento);
                if (requisitar_fd(fd,&p,&r)<0 || r.codigo!=RESP_ATENDIDO) {close(fd);fd=-1;}
            }
        }
        MensagemRede p;
        int destino;
        if (receber_ipc(fila,&p,&destino)==1) {
            p.local=local;
            RespostaRede r={0};
            int confirmado=0;
            /* Repeticao conserva a chave; o estado grava resposta e alteracoes na mesma transacao. */
            for (int tentativa=0;tentativa<2 && ativo;tentativa++) {
                if (fd<0) fd=conectar(servidor,local);
                if (fd>=0 && requisitar_fd(fd,&p,&r)==0) {confirmado=1;break;}
                if (fd>=0) {close(fd);fd=-1;}
            }
            if (!confirmado) {
                memset(&r,0,sizeof(r));r.codigo=RESP_PENDENTE;r.atendimento=p.atendimento;
                snprintf(r.mensagem,sizeof(r.mensagem),"Estado sem confirmacao. Repita usando a mesma chave.");
            } else registrar_log(log,"RESPOSTA_ESTADUAL",p.atendimento.chave_atendimento);
            responder_ipc(destino,&r);
        }
        struct timespec pausa={0,20000000};nanosleep(&pausa,NULL);
    }
    if (fd>=0) close(fd);
    msgctl(fila,IPC_RMID,NULL);close(trava);
    return 0;
}
