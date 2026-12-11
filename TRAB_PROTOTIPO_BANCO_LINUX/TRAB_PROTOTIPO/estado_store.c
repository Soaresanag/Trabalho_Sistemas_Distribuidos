/* Somente o processo servidor estadual acessa os saldos e altera o SQLite. */
#include "comum.h"

int estadual_iniciar(unsigned int estado) {
    char competencia[8];
    banco_competencia_atual(competencia);
    for (int i=0;i<quantidade_municipios();i++) {
        const MunicipioConfig *m=municipio_config_indice(i);
        if (m->local.estado!=estado) continue;
        if (banco_salvar_municipio(m)<0) return -1;
        for (int tipo=1;tipo<=2;tipo++) {
            sqlite3_stmt *s=banco_sql_preparar("INSERT INTO saldos_municipais"
                "(estado,municipio,tipo_evento,competencia) VALUES(?,?,?,?) ON CONFLICT DO NOTHING");
            if (!s) return -1;
            sqlite3_bind_int(s,1,estado);
            sqlite3_bind_int(s,2,m->local.municipio);
            sqlite3_bind_int(s,3,tipo);
            sqlite3_bind_text(s,4,competencia,-1,SQLITE_TRANSIENT);
            if (banco_sql_executar(s)<0) return -1;
        }
    }
    return banco_preparar_pendencias(estado);
}

int estadual_status(Localidade local, RespostaRede *r) {
    const MunicipioConfig *m=config_municipio(local.estado,local.municipio);
    if (!m) return -1;
    sqlite3_stmt *s=banco_sql_preparar("SELECT tipo_evento,cota,locais,enviados,recebidos "
        "FROM saldos_municipais WHERE estado=? AND municipio=? ORDER BY tipo_evento");
    if (!s) return -1;
    sqlite3_bind_int(s,1,local.estado);
    sqlite3_bind_int(s,2,local.municipio);
    r->cota=r->consultas=r->vacinas=0;
    r->locais=r->enviados=r->recebidos=0;
    int n=0, passo;
    while ((passo=sqlite3_step(s))==SQLITE_ROW) {
        int tipo=sqlite3_column_int(s,0);
        int cota=(m->servicos & (1u<<(tipo-1)))?sqlite3_column_int(s,1):0;
        if (tipo==1) r->consultas=cota; else r->vacinas=cota;
        r->locais+=(unsigned)sqlite3_column_int(s,2);
        r->enviados+=(unsigned)sqlite3_column_int(s,3);
        r->recebidos+=(unsigned)sqlite3_column_int(s,4);
        n++;
    }
    sqlite3_finalize(s);
    r->cota=r->consultas+r->vacinas;
    return n==2 && passo==SQLITE_DONE?0:-1;
}

static int pedido_salvo(const MensagemRede *p, RespostaRede *r) {
    sqlite3_stmt *s=banco_sql_preparar("SELECT requisicao,resposta FROM pedidos_estaduais WHERE chave=?");
    if (!s) return -1;
    sqlite3_bind_text(s,1,p->atendimento.chave_atendimento,-1,SQLITE_TRANSIENT);
    int passo=sqlite3_step(s), resultado=0;
    if (passo==SQLITE_ROW) {
        char dados[TAM_PACOTE];
        int n=codificar_mensagem(p,dados);
        if (n<0 || n!=sqlite3_column_bytes(s,0) || memcmp(dados,sqlite3_column_blob(s,0),(size_t)n))
            resultado=-1;
        else
            resultado=decodificar_resposta(sqlite3_column_blob(s,1),sqlite3_column_bytes(s,1),r)==0?1:-1;
    } else if (passo!=SQLITE_DONE) resultado=-1;
    sqlite3_finalize(s);
    return resultado;
}

static int salvar_pedido(const MensagemRede *p, const RespostaRede *r) {
    char req[TAM_PACOTE],res[TAM_PACOTE];
    int nr=codificar_mensagem(p,req),ns=codificar_resposta(r,res);
    if (nr<0 || ns<0) return -1;
    sqlite3_stmt *s=banco_sql_preparar("INSERT INTO pedidos_estaduais(chave,requisicao,resposta) VALUES(?,?,?)");
    if (!s) return -1;
    sqlite3_bind_text(s,1,p->atendimento.chave_atendimento,-1,SQLITE_TRANSIENT);
    sqlite3_bind_blob(s,2,req,nr,SQLITE_TRANSIENT);
    sqlite3_bind_blob(s,3,res,ns,SQLITE_TRANSIENT);
    return banco_sql_executar(s);
}

static int fechar_municipio(Localidade local, RespostaRede *r) {
    char competencia[8]="";
    for (int tipo=1;tipo<=2;tipo++) {
        sqlite3_stmt *s=banco_sql_preparar("SELECT competencia,locais,enviados,recebidos "
            "FROM saldos_municipais WHERE estado=? AND municipio=? AND tipo_evento=?");
        if (!s) return -1;
        sqlite3_bind_int(s,1,local.estado);
        sqlite3_bind_int(s,2,local.municipio);
        sqlite3_bind_int(s,3,tipo);
        int passo=sqlite3_step(s);
        FechamentoBanco f={0};
        f.estado_id=local.estado; f.municipio_id=local.municipio; f.tipo_evento=tipo;
        if (passo==SQLITE_ROW) {
            snprintf(f.competencia,sizeof(f.competencia),"%s",sqlite3_column_text(s,0));
            f.atendimentos_locais=(unsigned)sqlite3_column_int(s,1);
            f.enviados_outros=(unsigned)sqlite3_column_int(s,2);
            f.recebidos_outros=(unsigned)sqlite3_column_int(s,3);
        }
        sqlite3_finalize(s);
        if (passo!=SQLITE_ROW || banco_salvar_fechamento(&f)<0) return -1;
        snprintf(competencia,sizeof(competencia),"%s",f.competencia);
        s=banco_sql_preparar("UPDATE saldos_municipais SET cota=?,locais=0,enviados=0,recebidos=0,"
            "competencia=strftime('%Y-%m',competencia||'-01','+1 month') "
            "WHERE estado=? AND municipio=? AND tipo_evento=?");
        if (!s) return -1;
        sqlite3_bind_int(s,1,f.cota_proximo_mes);
        sqlite3_bind_int(s,2,local.estado);
        sqlite3_bind_int(s,3,local.municipio);
        sqlite3_bind_int(s,4,tipo);
        if (banco_sql_executar(s)<0) return -1;
    }
    if (estadual_status(local,r)<0) return -1;
    snprintf(r->mensagem,sizeof(r->mensagem),"Fechamento %s salvo. Consultas: %d | Vacinas: %d",
             competencia,r->consultas,r->vacinas);
    r->codigo=RESP_ATENDIDO;
    return 0;
}

int estadual_processar(const MensagemRede *p, RespostaRede *r,
                      const unsigned int *conectados, int quantidade) {
    memset(r,0,sizeof(*r));
    r->codigo=RESP_ERRO;
    r->atendimento=p->atendimento;
    if (!memchr(p->atendimento.chave_atendimento,0,sizeof(p->atendimento.chave_atendimento)) ||
        !p->atendimento.chave_atendimento[0] ||
        !memchr(p->atendimento.detalhe,0,sizeof(p->atendimento.detalhe)) ||
        !config_municipio(p->local.estado,p->local.municipio)) goto invalido;
    if (p->operacao==OP_STATUS || p->operacao==OP_PING) {
        if (estadual_status(p->local,r)<0) return -1;
        r->codigo=RESP_ATENDIDO;
        snprintf(r->mensagem,sizeof(r->mensagem),"Municipio %u:%u",p->local.estado,p->local.municipio);
        return 0;
    }
    if (p->operacao==OP_SINCRONIZAR) {
        int pendentes=banco_contar_pendencias();
        r->codigo=pendentes<0?RESP_ERRO:pendentes?RESP_PENDENTE:RESP_ATENDIDO;
        snprintf(r->mensagem,sizeof(r->mensagem),"Notificacoes estaduais pendentes: %d",pendentes);
        return pendentes<0?-1:0;
    }
    if (p->operacao!=OP_ATENDER && p->operacao!=OP_FECHAR && p->operacao!=OP_ZERAR) goto invalido;
    if (banco_sql_comando("BEGIN IMMEDIATE")<0) return -1;
    int salvo=pedido_salvo(p,r);
    if (salvo==1) {banco_sql_comando("ROLLBACK");return 0;}
    if (salvo<0) {
        snprintf(r->mensagem,sizeof(r->mensagem),"Chave reutilizada com outros dados");
        goto erro;
    }
    if (p->operacao==OP_FECHAR) {
        if (fechar_municipio(p->local,r)<0) goto erro;
    } else if (p->operacao==OP_ZERAR) {
        sqlite3_stmt *s=banco_sql_preparar("UPDATE saldos_municipais SET cota=0 WHERE estado=? AND municipio=?");
        if (!s) goto erro;
        sqlite3_bind_int(s,1,p->local.estado);sqlite3_bind_int(s,2,p->local.municipio);
        if (banco_sql_executar(s)<0) goto erro;
        if (estadual_status(p->local,r)<0) goto erro;
        r->codigo=RESP_ATENDIDO;
        snprintf(r->mensagem,sizeof(r->mensagem),"Saldos zerados para teste");
    } else {
        if (!atendimento_valido(&p->atendimento) ||
            !config_municipio(p->atendimento.estado_origem,p->atendimento.municipio_origem)) goto erro;
        unsigned int destino=p->local.municipio;
        int disponivel=0;
        for (int i=-1;i<quantidade;i++) {
            unsigned candidato=i<0?p->local.municipio:conectados[i];
            if (i>=0 && candidato==p->local.municipio) continue;
            RespostaRede saldo={0};
            Localidade local={p->local.estado,candidato};
            if (estadual_status(local,&saldo)<0) goto erro;
            if ((p->atendimento.tipo_evento==1?saldo.consultas:saldo.vacinas)>0) {
                destino=candidato;disponivel=1;break;
            }
        }
        if (!disponivel) {
            banco_sql_comando("ROLLBACK");
            estadual_status(p->local,r);
            r->codigo=RESP_SEM_COTA;
            snprintf(r->mensagem,sizeof(r->mensagem),"Sem %s nos municipios conectados ao estado %u",
                p->atendimento.tipo_evento==1?"consultas":"vacinas",p->local.estado);
            return 0;
        }
        r->atendimento.estado_atendimento=p->local.estado;
        r->atendimento.municipio_atendimento=destino;
        if (banco_registrar_atendimento_estado(&r->atendimento,p->local.estado)<0) goto erro;
        r->codigo=destino==p->local.municipio?RESP_ATENDIDO:RESP_ROTEADO;
        snprintf(r->mensagem,sizeof(r->mensagem),"%s em %u:%u. Confirmado no banco estadual",
            p->atendimento.tipo_evento==1?"Consulta":"Vacina",p->local.estado,destino);
        if (estadual_status(p->local,r)<0) goto erro;
    }
    if (salvar_pedido(p,r)<0 || banco_sql_comando("COMMIT")<0) goto erro;
    return 0;
erro:
    banco_sql_comando("ROLLBACK");
    r->codigo=RESP_ERRO;
    if (!r->mensagem[0]) snprintf(r->mensagem,sizeof(r->mensagem),"Falha de dados ou persistencia");
    return -1;
invalido:
    snprintf(r->mensagem,sizeof(r->mensagem),"Solicitacao invalida");
    return -1;
}
