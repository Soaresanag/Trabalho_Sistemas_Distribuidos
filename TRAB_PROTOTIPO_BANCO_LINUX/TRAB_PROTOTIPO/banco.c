#include <limits.h>
#include <sys/stat.h>
#include <time.h>
#include "comum.h"

static sqlite3 *conexao;
static char ultimo_erro[256];
static const char esquema[] =
#include "banco_schema.inc"
    ;

static int falha(void) {
    snprintf(ultimo_erro, sizeof(ultimo_erro), "%s", sqlite3_errmsg(conexao));
    fprintf(stderr,"[SQL] %s\n",ultimo_erro);
    return -1;
}

sqlite3_stmt *banco_sql_preparar(const char *sql) {
    sqlite3_stmt *consulta = NULL;
    if (sqlite3_prepare_v2(conexao, sql, -1, &consulta, NULL) != SQLITE_OK) {
        falha();
        return NULL;
    }
    return consulta;
}

int banco_sql_executar(sqlite3_stmt *consulta) {
    int resultado = sqlite3_step(consulta);
    if (resultado != SQLITE_DONE)
        falha();
    sqlite3_finalize(consulta);
    return resultado == SQLITE_DONE ? 0 : -1;
}

int banco_sql_comando(const char *sql) {
    if (sqlite3_exec(conexao, sql, NULL, NULL, NULL) == SQLITE_OK)
        return 0;
    return falha();
}

static void vincular_id(sqlite3_stmt *consulta, int coluna, uint64_t id) {
    char texto[21];
    snprintf(texto, sizeof(texto), "%" PRIu64, id);
    sqlite3_bind_text(consulta, coluna, texto, -1, SQLITE_TRANSIENT);
}

static int formato_compativel(void) {
    sqlite3_stmt *sql = NULL;
    if (sqlite3_prepare_v2(conexao, "SELECT valor FROM configuracao WHERE chave='formato_id'",
                           -1, &sql, NULL) == SQLITE_OK) {
        int passo = sqlite3_step(sql);
        int correto = passo == SQLITE_ROW &&
                       strcmp((const char *)sqlite3_column_text(sql, 0), FORMATO_ID) == 0;
        sqlite3_finalize(sql);
        if (correto) {
            if (sqlite3_prepare_v2(conexao, "SELECT valor FROM configuracao WHERE chave='arquitetura'",
                                   -1, &sql, NULL) == SQLITE_OK) {
                int atual = sqlite3_step(sql) == SQLITE_ROW &&
                    strcmp((const char *)sqlite3_column_text(sql, 0), "estado-cliente-v1") == 0;
                sqlite3_finalize(sql);
                if (atual) return 1;
            }
            snprintf(ultimo_erro, sizeof(ultimo_erro),
                     "Banco da versao anterior. Preserve dados/ e extraia esta versao em outra pasta.");
            return 0;
        }
        if (passo == SQLITE_ROW) {
            snprintf(ultimo_erro, sizeof(ultimo_erro), "Formato de ID desconhecido neste banco");
            return 0;
        }
    }
    const char *tabelas[] = {"usuarios", "atendimentos", "movimentos_locais", "pedidos_locais"};
    for (size_t i = 0; i < sizeof(tabelas) / sizeof(tabelas[0]); i++) {
        char consulta[128];
        snprintf(consulta, sizeof(consulta), "SELECT 1 FROM %s LIMIT 1", tabelas[i]);
        if (sqlite3_prepare_v2(conexao, consulta, -1, &sql, NULL) != SQLITE_OK)
            continue;
        int tem_dados = sqlite3_step(sql) == SQLITE_ROW;
        sqlite3_finalize(sql);
        if (tem_dados) {
            snprintf(ultimo_erro, sizeof(ultimo_erro),
                     "IDs no formato antigo: encerre os processos e converta a base pela versao completa anterior");
            return 0;
        }
    }
    return 1;
}

int banco_abrir(const char *caminho) {
    if (mkdir("dados", 0700) < 0 && errno != EEXIST) {
        snprintf(ultimo_erro, sizeof(ultimo_erro), "Criar dados/: %s", strerror(errno));
        return -1;
    }
    if (sqlite3_open(caminho, &conexao) != SQLITE_OK) {
        falha();
        banco_fechar();
        return -1;
    }
    sqlite3_extended_result_codes(conexao, 1);
    sqlite3_busy_timeout(conexao, 5000);
    if (!formato_compativel() ||
        banco_sql_comando("PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;") < 0 ||
        banco_sql_comando(esquema) < 0) {
        banco_fechar();
        return -1;
    }
    sqlite3_stmt *colunas = banco_sql_preparar("PRAGMA table_info(pendencias)");
    int tem_destino = 0;
    if (!colunas) {
        banco_fechar();
        return -1;
    }
    while (sqlite3_step(colunas) == SQLITE_ROW)
        if (strcmp((const char *)sqlite3_column_text(colunas, 1), "municipio_destino") == 0)
            tem_destino = 1;
    sqlite3_finalize(colunas);
    if (!tem_destino && banco_sql_comando("ALTER TABLE pendencias ADD COLUMN municipio_destino INTEGER; "
                                "UPDATE pendencias SET enviada=0;") < 0) {
        banco_fechar();
        return -1;
    }
    return 0;
}

sqlite3 *banco_conexao(void) {
    return conexao;
}

void banco_fechar(void) {
    if (conexao)
        sqlite3_close(conexao);
    conexao = NULL;
}

const char *banco_erro(void) {
    return ultimo_erro;
}

void banco_competencia_atual(char competencia[8]) {
    time_t agora = time(NULL);
    struct tm calendario;
    localtime_r(&agora, &calendario);
    strftime(competencia, 8, "%Y-%m", &calendario);
}

int banco_salvar_municipio(const MunicipioConfig *municipio) {
    sqlite3_stmt *sql = banco_sql_preparar(
        "INSERT INTO municipios(estado_id,municipio_id,servicos) VALUES(?,?,?) "
        "ON CONFLICT(estado_id,municipio_id) DO UPDATE SET servicos=excluded.servicos");
    if (!sql)
        return -1;
    sqlite3_bind_int(sql, 1, municipio->local.estado);
    sqlite3_bind_int(sql, 2, municipio->local.municipio);
    sqlite3_bind_int(sql, 3, municipio->servicos);
    return banco_sql_executar(sql);
}

int banco_cadastrar_usuario(const RegistroUsuario *usuario) {
    sqlite3_stmt *sql = banco_sql_preparar(
        "INSERT INTO usuarios(id_usuario,nome,estado_origem,municipio_origem) VALUES(?,?,?,?) "
        "ON CONFLICT(id_usuario) DO NOTHING");
    if (!sql)
        return -1;
    vincular_id(sql, 1, usuario->id_usuario);
    sqlite3_bind_text(sql, 2, usuario->nome, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(sql, 3, usuario->estado_origem);
    sqlite3_bind_int(sql, 4, usuario->municipio_origem);
    if (banco_sql_executar(sql) < 0)
        return -1;
    return sqlite3_changes(conexao) == 0 ? 1 : 0;
}

int banco_registrar_atendimento(const NotificacaoAtendimento *atendimento) {
    return banco_registrar_atendimento_estado(atendimento, atendimento->estado_atendimento);
}

int banco_listar_usuarios(unsigned int estado, int64_t depois, RegistroUsuario *usuarios,
                          int capacidade, int64_t *proximo, int *tem_mais) {
    sqlite3_stmt *sql = banco_sql_preparar("SELECT rowid,id_usuario,nome,estado_origem,municipio_origem "
        "FROM usuarios WHERE estado_origem=? AND rowid>? ORDER BY rowid LIMIT ?");
    if (!sql) return -1;
    sqlite3_bind_int(sql,1,(int)estado);
    sqlite3_bind_int64(sql,2,depois);
    sqlite3_bind_int(sql,3,capacidade+1);
    int passo, quantidade=0;
    *proximo=depois; *tem_mais=0;
    while ((passo=sqlite3_step(sql))==SQLITE_ROW) {
        if (quantidade==capacidade) { *tem_mais=1; break; }
        RegistroUsuario *u=&usuarios[quantidade++];
        u->id_usuario=strtoull((const char *)sqlite3_column_text(sql,1),NULL,10);
        snprintf(u->nome,sizeof(u->nome),"%s",sqlite3_column_text(sql,2));
        u->estado_origem=(uint8_t)sqlite3_column_int(sql,3);
        u->municipio_origem=(uint16_t)sqlite3_column_int(sql,4);
        *proximo=sqlite3_column_int64(sql,0);
    }
    int erro=passo!=SQLITE_ROW && passo!=SQLITE_DONE;
    if (erro) falha();
    sqlite3_finalize(sql);
    return erro?-1:quantidade;
}

int banco_fechamentos_pendentes(int64_t *total) {
    sqlite3_stmt *sql=banco_sql_preparar("SELECT count(*) FROM fechamentos_mensais WHERE federal_confirmado=0");
    if (!sql) return -1;
    int passo=sqlite3_step(sql);
    if (passo==SQLITE_ROW) *total=sqlite3_column_int64(sql,0);
    else falha();
    sqlite3_finalize(sql);
    return passo==SQLITE_ROW?0:-1;
}

int banco_registrar_atendimento_estado(const NotificacaoAtendimento *atendimento,
                                       unsigned int estado) {
    if (banco_sql_comando("SAVEPOINT atendimento") < 0)
        return -1;
    sqlite3_stmt *sql = banco_sql_preparar(
        "INSERT INTO atendimentos(chave,id_usuario,estado_origem,municipio_origem,"
        "estado_atendimento,municipio_atendimento,tipo_evento,detalhe) VALUES(?,?,?,?,?,?,?,?) "
        "ON CONFLICT(chave) DO NOTHING");
    if (!sql)
        goto erro;
    sqlite3_bind_text(sql, 1, atendimento->chave_atendimento, -1, SQLITE_TRANSIENT);
    vincular_id(sql, 2, atendimento->id_usuario);
    sqlite3_bind_int(sql, 3, atendimento->estado_origem);
    sqlite3_bind_int(sql, 4, atendimento->municipio_origem);
    sqlite3_bind_int(sql, 5, atendimento->estado_atendimento);
    sqlite3_bind_int(sql, 6, atendimento->municipio_atendimento);
    sqlite3_bind_int(sql, 7, atendimento->tipo_evento);
    sqlite3_bind_text(sql, 8, atendimento->detalhe, -1, SQLITE_TRANSIENT);
    if (banco_sql_executar(sql) < 0)
        goto erro;
    int novo = sqlite3_changes(conexao);
    if (!novo) {
        sql = banco_sql_preparar("SELECT 1 FROM atendimentos WHERE chave=? AND id_usuario=? "
                       "AND estado_origem=? AND municipio_origem=? AND estado_atendimento=? "
                       "AND municipio_atendimento=? AND tipo_evento=? AND detalhe=?");
        if (!sql)
            goto erro;
        sqlite3_bind_text(sql, 1, atendimento->chave_atendimento, -1, SQLITE_TRANSIENT);
        vincular_id(sql, 2, atendimento->id_usuario);
        sqlite3_bind_int(sql, 3, atendimento->estado_origem);
        sqlite3_bind_int(sql, 4, atendimento->municipio_origem);
        sqlite3_bind_int(sql, 5, atendimento->estado_atendimento);
        sqlite3_bind_int(sql, 6, atendimento->municipio_atendimento);
        sqlite3_bind_int(sql, 7, atendimento->tipo_evento);
        sqlite3_bind_text(sql, 8, atendimento->detalhe, -1, SQLITE_TRANSIENT);
        int resultado = sqlite3_step(sql);
        sqlite3_finalize(sql);
        if (resultado != SQLITE_ROW) {
            snprintf(ultimo_erro, sizeof(ultimo_erro),
                     "Chave de atendimento reutilizada com dados diferentes");
            goto erro;
        }
    } else {
        int mesma_origem = atendimento->estado_origem == atendimento->estado_atendimento &&
                           atendimento->municipio_origem == atendimento->municipio_atendimento;
        if (estado == atendimento->estado_atendimento) {
            sql = banco_sql_preparar("UPDATE saldos_municipais SET cota=cota-1,locais=locais+?,"
                "recebidos=recebidos+? WHERE estado=? AND municipio=? AND tipo_evento=? AND cota>0");
            if (!sql) goto erro;
            sqlite3_bind_int(sql,1,mesma_origem);
            sqlite3_bind_int(sql,2,!mesma_origem);
            sqlite3_bind_int(sql,3,estado);
            sqlite3_bind_int(sql,4,atendimento->municipio_atendimento);
            sqlite3_bind_int(sql,5,atendimento->tipo_evento);
            if (banco_sql_executar(sql)<0 || sqlite3_changes(conexao)!=1) goto erro;
        }
        if (estado == atendimento->estado_origem && !mesma_origem) {
            sql = banco_sql_preparar("UPDATE saldos_municipais SET enviados=enviados+1 "
                                     "WHERE estado=? AND municipio=? AND tipo_evento=?");
            if (!sql) goto erro;
            sqlite3_bind_int(sql,1,estado);
            sqlite3_bind_int(sql,2,atendimento->municipio_origem);
            sqlite3_bind_int(sql,3,atendimento->tipo_evento);
            if (banco_sql_executar(sql)<0 || sqlite3_changes(conexao)!=1) goto erro;
        }
        if (estado == atendimento->estado_atendimento && estado != atendimento->estado_origem) {
            sql = banco_sql_preparar(
                "INSERT INTO pendencias(chave_atendimento,estado_destino,municipio_destino) "
                "VALUES(?,?,?)");
            if (!sql)
                goto erro;
            sqlite3_bind_text(sql, 1, atendimento->chave_atendimento, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(sql, 2, atendimento->estado_origem);
            sqlite3_bind_null(sql, 3);
            if (banco_sql_executar(sql) < 0)
                goto erro;
        }
    }
    if (banco_sql_comando("RELEASE atendimento") < 0)
        goto erro;
    return novo ? 0 : 1;
erro:
    sqlite3_exec(conexao, "ROLLBACK TO atendimento; RELEASE atendimento", NULL, NULL, NULL);
    return -1;
}

int banco_contar_pendencias(void) {
    sqlite3_stmt *sql = banco_sql_preparar("SELECT COUNT(*) FROM pendencias WHERE enviada=0");
    if (!sql)
        return -1;
    int resultado = sqlite3_step(sql);
    int total = resultado == SQLITE_ROW ? sqlite3_column_int(sql, 0) : falha();
    sqlite3_finalize(sql);
    return total;
}

int banco_proxima_pendencia(int64_t depois_id, int64_t *id, NotificacaoAtendimento *atendimento,
                            int *municipio_destino) {
    sqlite3_stmt *sql =
        banco_sql_preparar("SELECT p.id,a.id_usuario,a.estado_origem,a.municipio_origem,a.estado_atendimento,"
                 "a.municipio_atendimento,a.tipo_evento,a.detalhe,a.chave,p.municipio_destino "
                 "FROM pendencias p JOIN atendimentos a ON a.chave=p.chave_atendimento "
                 "WHERE p.enviada=0 AND p.id>? ORDER BY p.id LIMIT 1");
    if (!sql)
        return -1;
    sqlite3_bind_int64(sql, 1, depois_id);
    int resultado = sqlite3_step(sql);
    if (resultado == SQLITE_ROW) {
        *id = sqlite3_column_int64(sql, 0);
        *municipio_destino =
            sqlite3_column_type(sql, 9) == SQLITE_NULL ? -1 : sqlite3_column_int(sql, 9);
        atendimento->id_usuario = strtoull((const char *)sqlite3_column_text(sql, 1), NULL, 10);
        atendimento->estado_origem = sqlite3_column_int(sql, 2);
        atendimento->municipio_origem = sqlite3_column_int(sql, 3);
        atendimento->estado_atendimento = sqlite3_column_int(sql, 4);
        atendimento->municipio_atendimento = sqlite3_column_int(sql, 5);
        atendimento->tipo_evento = sqlite3_column_int(sql, 6);
        snprintf(atendimento->detalhe, sizeof(atendimento->detalhe), "%s",
                 sqlite3_column_text(sql, 7));
        snprintf(atendimento->chave_atendimento, sizeof(atendimento->chave_atendimento), "%s",
                 sqlite3_column_text(sql, 8));
    } else if (resultado != SQLITE_DONE)
        falha();
    sqlite3_finalize(sql);
    return resultado == SQLITE_ROW ? 1 : (resultado == SQLITE_DONE ? 0 : -1);
}

int banco_marcar_tentativa(const char *chave, int enviada) {
    sqlite3_stmt *sql =
        banco_sql_preparar("UPDATE pendencias SET enviada=?,tentativas=tentativas+1,"
                 "ultima_tentativa=CURRENT_TIMESTAMP WHERE chave_atendimento=? AND enviada=0");
    if (!sql)
        return -1;
    sqlite3_bind_int(sql, 1, enviada);
    sqlite3_bind_text(sql, 2, chave, -1, SQLITE_TRANSIENT);
    return banco_sql_executar(sql);
}

int banco_salvar_fechamento(FechamentoBanco *fechamento) {
    int64_t cota = 50 - (int64_t)fechamento->enviados_outros + fechamento->recebidos_outros;
    if (cota < 0)
        cota = 0;
    if (cota > INT_MAX) {
        snprintf(ultimo_erro, sizeof(ultimo_erro),
                 "Cota do fechamento excede o limite do protocolo RPC");
        return -1;
    }
    if (fechamento->tipo_evento != 1 && fechamento->tipo_evento != 2) return -1;
    if (banco_sql_comando("SAVEPOINT fechamento") < 0)
        return -1;
    sqlite3_stmt *sql = banco_sql_preparar(
        "INSERT INTO fechamentos_mensais(estado_id,municipio_id,competencia,atendimentos_locais,"
        "enviados_outros,recebidos_outros,cota_proximo_mes,tipo_evento) VALUES(?,?,?,?,?,?,?,?) "
        "ON CONFLICT(estado_id,municipio_id,competencia,tipo_evento) DO NOTHING");
    if (!sql)
        goto erro;
    sqlite3_bind_int(sql, 1, fechamento->estado_id);
    sqlite3_bind_int(sql, 2, fechamento->municipio_id);
    sqlite3_bind_text(sql, 3, fechamento->competencia, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(sql, 4, fechamento->atendimentos_locais);
    sqlite3_bind_int64(sql, 5, fechamento->enviados_outros);
    sqlite3_bind_int64(sql, 6, fechamento->recebidos_outros);
    sqlite3_bind_int(sql, 7, (int)cota);
    sqlite3_bind_int(sql, 8, fechamento->tipo_evento);
    if (banco_sql_executar(sql) < 0)
        goto erro;
    int novo = sqlite3_changes(conexao);
    sql = banco_sql_preparar("SELECT id,cota_proximo_mes FROM fechamentos_mensais "
                   "WHERE estado_id=? AND municipio_id=? AND competencia=? AND tipo_evento=?");
    if (!sql)
        goto erro;
    sqlite3_bind_int(sql, 1, fechamento->estado_id);
    sqlite3_bind_int(sql, 2, fechamento->municipio_id);
    sqlite3_bind_text(sql, 3, fechamento->competencia, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(sql, 4, fechamento->tipo_evento);
    if (sqlite3_step(sql) != SQLITE_ROW) {
        falha();
        sqlite3_finalize(sql);
        goto erro;
    }
    fechamento->id = sqlite3_column_int64(sql, 0);
    fechamento->cota_proximo_mes = sqlite3_column_int(sql, 1);
    sqlite3_finalize(sql);
    if (banco_sql_comando("RELEASE fechamento") < 0)
        goto erro;
    return novo ? 0 : 1;
erro:
    sqlite3_exec(conexao, "ROLLBACK TO fechamento; RELEASE fechamento", NULL, NULL, NULL);
    return -1;
}

int banco_proximo_fechamento(int64_t depois_id, FechamentoBanco *fechamento) {
    sqlite3_stmt *sql =
        banco_sql_preparar("SELECT id,estado_id,municipio_id,competencia,atendimentos_locais,enviados_outros,"
                 "recebidos_outros,cota_proximo_mes,tipo_evento FROM fechamentos_mensais "
                 "WHERE federal_confirmado=0 AND id>? ORDER BY id LIMIT 1");
    if (!sql)
        return -1;
    sqlite3_bind_int64(sql, 1, depois_id);
    int resultado = sqlite3_step(sql);
    if (resultado == SQLITE_ROW) {
        fechamento->id = sqlite3_column_int64(sql, 0);
        fechamento->estado_id = sqlite3_column_int(sql, 1);
        fechamento->municipio_id = sqlite3_column_int(sql, 2);
        snprintf(fechamento->competencia, sizeof(fechamento->competencia), "%s",
                 sqlite3_column_text(sql, 3));
        fechamento->atendimentos_locais = sqlite3_column_int64(sql, 4);
        fechamento->enviados_outros = sqlite3_column_int64(sql, 5);
        fechamento->recebidos_outros = sqlite3_column_int64(sql, 6);
        fechamento->cota_proximo_mes = sqlite3_column_int(sql, 7);
        fechamento->tipo_evento = sqlite3_column_int(sql, 8);
    } else if (resultado != SQLITE_DONE)
        falha();
    sqlite3_finalize(sql);
    return resultado == SQLITE_ROW ? 1 : (resultado == SQLITE_DONE ? 0 : -1);
}

int banco_confirmar_fechamento(int64_t id) {
    sqlite3_stmt *sql = banco_sql_preparar("UPDATE fechamentos_mensais SET federal_confirmado=1 WHERE id=?");
    if (!sql)
        return -1;
    sqlite3_bind_int64(sql, 1, id);
    return banco_sql_executar(sql);
}

int banco_atualizar_federal(unsigned int estado, int64_t total, const char *competencia,
                            int municipio, int tipo_evento) {
    sqlite3_stmt *sql = banco_sql_preparar(
        "INSERT INTO atualizacoes_federais(estado_id,competencia,municipio_id,total_atendimentos,tipo_evento) "
        "VALUES(?,?,?,?,?) "
        "ON CONFLICT(estado_id,competencia,municipio_id,tipo_evento) DO UPDATE "
        "SET total_atendimentos=excluded.total_atendimentos,atualizado_em=CURRENT_TIMESTAMP");
    if (!sql)
        return -1;
    sqlite3_bind_int(sql, 1, estado);
    sqlite3_bind_text(sql, 2, competencia, -1, SQLITE_TRANSIENT);
    if (municipio < 0)
        sqlite3_bind_null(sql, 3);
    else
        sqlite3_bind_int(sql, 3, municipio);
    sqlite3_bind_int64(sql, 4, total);
    sqlite3_bind_int(sql, 5, tipo_evento);
    return banco_sql_executar(sql);
}

int banco_pendencias_federal(unsigned int estado, int pendencias) {
    sqlite3_stmt *sql = banco_sql_preparar("UPDATE estados SET pendencias_abertas=? WHERE id=?");
    if (!sql)
        return -1;
    sqlite3_bind_int(sql, 1, pendencias);
    sqlite3_bind_int(sql, 2, estado);
    return banco_sql_executar(sql);
}

int64_t banco_total_federal(unsigned int estado, const char *competencia) {
    sqlite3_stmt *sql =
        banco_sql_preparar("SELECT COALESCE(SUM(total_atendimentos),0) FROM atualizacoes_federais "
                 "WHERE estado_id=? AND competencia=?");
    if (!sql)
        return -1;
    sqlite3_bind_int(sql, 1, estado);
    sqlite3_bind_text(sql, 2, competencia, -1, SQLITE_TRANSIENT);
    int resultado = sqlite3_step(sql);
    int64_t total = resultado == SQLITE_ROW ? sqlite3_column_int64(sql, 0) : falha();
    sqlite3_finalize(sql);
    return total;
}

int banco_preparar_pendencias(unsigned int estado) {
    sqlite3_stmt *sql = banco_sql_preparar(
        "INSERT INTO pendencias(chave_atendimento,estado_destino,municipio_destino) "
        "SELECT chave,estado_origem,NULL FROM atendimentos "
        "WHERE estado_atendimento=? AND estado_origem<>? "
        "ON CONFLICT(chave_atendimento) DO NOTHING");
    if (!sql)
        return -1;
    sqlite3_bind_int(sql, 1, estado);
    sqlite3_bind_int(sql, 2, estado);
    return banco_sql_executar(sql);
}
