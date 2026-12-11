PRAGMA foreign_keys = ON;
BEGIN IMMEDIATE;

CREATE TABLE IF NOT EXISTS estados (
    id INTEGER PRIMARY KEY CHECK (id BETWEEN 0 AND 31),
    nome TEXT NOT NULL,
    pendencias_abertas INTEGER NOT NULL DEFAULT 0 CHECK (pendencias_abertas >= 0)
);

WITH RECURSIVE ids(id) AS (
    SELECT 0 UNION ALL SELECT id + 1 FROM ids WHERE id < 31
)
INSERT OR IGNORE INTO estados(id, nome)
SELECT id, 'Estado_' || id FROM ids;

CREATE TABLE IF NOT EXISTS municipios (
    estado_id INTEGER NOT NULL REFERENCES estados(id),
    municipio_id INTEGER NOT NULL CHECK (municipio_id BETWEEN 0 AND 8191),
    servicos INTEGER NOT NULL CHECK (servicos BETWEEN 0 AND 3),
    PRIMARY KEY (estado_id, municipio_id)
);

-- TEXT conserva todos os valores uint64_t, inclusive acima de INT64_MAX.
CREATE TABLE IF NOT EXISTS usuarios (
    id_usuario TEXT PRIMARY KEY NOT NULL
        CHECK (length(id_usuario) BETWEEN 1 AND 20
               AND id_usuario NOT GLOB '*[^0-9]*'
               AND (length(id_usuario) < 20 OR id_usuario <= '18446744073709551615')),
    nome TEXT NOT NULL CHECK (length(trim(nome)) > 0),
    estado_origem INTEGER NOT NULL REFERENCES estados(id),
    municipio_origem INTEGER NOT NULL CHECK (municipio_origem BETWEEN 0 AND 8191),
    cadastrado_em TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

-- O usuario pode pertencer a outro estado, cujo cadastro fica em outra base.
CREATE TABLE IF NOT EXISTS atendimentos (
    chave TEXT PRIMARY KEY NOT NULL CHECK (length(chave) BETWEEN 1 AND 63),
    id_usuario TEXT NOT NULL,
    estado_origem INTEGER NOT NULL REFERENCES estados(id),
    municipio_origem INTEGER NOT NULL CHECK (municipio_origem BETWEEN 0 AND 8191),
    estado_atendimento INTEGER NOT NULL REFERENCES estados(id),
    municipio_atendimento INTEGER NOT NULL CHECK (municipio_atendimento BETWEEN 0 AND 8191),
    tipo_evento INTEGER NOT NULL CHECK (tipo_evento IN (1, 2)),
    detalhe TEXT NOT NULL,
    registrado_em TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE TABLE IF NOT EXISTS pendencias (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    chave_atendimento TEXT NOT NULL UNIQUE REFERENCES atendimentos(chave),
    estado_destino INTEGER NOT NULL REFERENCES estados(id),
    enviada INTEGER NOT NULL DEFAULT 0 CHECK (enviada IN (0, 1)),
    tentativas INTEGER NOT NULL DEFAULT 0 CHECK (tentativas >= 0),
    ultima_tentativa TEXT,
    municipio_destino INTEGER CHECK (municipio_destino BETWEEN 0 AND 8191)
);

CREATE TABLE IF NOT EXISTS fechamentos_mensais (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    estado_id INTEGER NOT NULL REFERENCES estados(id),
    municipio_id INTEGER NOT NULL CHECK (municipio_id BETWEEN 0 AND 8191),
    tipo_evento INTEGER NOT NULL CHECK (tipo_evento IN (1, 2)),
    competencia TEXT NOT NULL CHECK (competencia GLOB '[0-9][0-9][0-9][0-9]-[0-9][0-9]'),
    atendimentos_locais INTEGER NOT NULL CHECK (atendimentos_locais >= 0),
    enviados_outros INTEGER NOT NULL CHECK (enviados_outros >= 0),
    recebidos_outros INTEGER NOT NULL CHECK (recebidos_outros >= 0),
    cota_proximo_mes INTEGER NOT NULL CHECK (cota_proximo_mes >= 0),
    federal_confirmado INTEGER NOT NULL DEFAULT 0 CHECK (federal_confirmado IN (0, 1)),
    criado_em TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE (estado_id, municipio_id, competencia, tipo_evento)
);

CREATE TABLE IF NOT EXISTS atualizacoes_federais (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    estado_id INTEGER NOT NULL REFERENCES estados(id),
    competencia TEXT NOT NULL,
    municipio_id INTEGER CHECK (municipio_id BETWEEN 0 AND 8191),
    tipo_evento INTEGER NOT NULL CHECK (tipo_evento IN (1, 2)),
    total_atendimentos INTEGER NOT NULL CHECK (total_atendimentos >= 0),
    atualizado_em TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE (estado_id, competencia, municipio_id, tipo_evento)
);

CREATE TABLE IF NOT EXISTS logs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    data_hora TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    operacao TEXT NOT NULL,
    referencia TEXT NOT NULL
);

CREATE TRIGGER IF NOT EXISTS log_usuario AFTER INSERT ON usuarios BEGIN
    INSERT INTO logs(operacao, referencia) VALUES ('CADASTRO_USUARIO', NEW.id_usuario);
END;
CREATE TRIGGER IF NOT EXISTS log_atendimento AFTER INSERT ON atendimentos BEGIN
    INSERT INTO logs(operacao, referencia) VALUES ('ATENDIMENTO', NEW.chave);
END;
CREATE TRIGGER IF NOT EXISTS log_fechamento AFTER INSERT ON fechamentos_mensais BEGIN
    INSERT INTO logs(operacao, referencia)
    VALUES ('FECHAMENTO_MENSAL', NEW.estado_id || '/' || NEW.municipio_id || '/' || NEW.competencia || '/' || NEW.tipo_evento);
END;

CREATE INDEX IF NOT EXISTS idx_pendencias_abertas ON pendencias(enviada, id);
CREATE INDEX IF NOT EXISTS idx_fechamentos_pendentes ON fechamentos_mensais(federal_confirmado, id);
CREATE INDEX IF NOT EXISTS idx_atendimento_usuario ON atendimentos(id_usuario);
CREATE INDEX IF NOT EXISTS idx_federal_competencia ON atualizacoes_federais(estado_id, competencia);

-- Saldos separados por servico, armazenados somente no estado.
CREATE TABLE IF NOT EXISTS saldos_municipais (
    estado INTEGER NOT NULL,
    municipio INTEGER NOT NULL,
    tipo_evento INTEGER NOT NULL CHECK(tipo_evento IN (1,2)),
    cota INTEGER NOT NULL DEFAULT 50 CHECK(cota>=0),
    locais INTEGER NOT NULL DEFAULT 0 CHECK(locais>=0),
    enviados INTEGER NOT NULL DEFAULT 0 CHECK(enviados>=0),
    recebidos INTEGER NOT NULL DEFAULT 0 CHECK(recebidos>=0),
    competencia TEXT NOT NULL,
    PRIMARY KEY(estado,municipio,tipo_evento)
);
CREATE TABLE IF NOT EXISTS pedidos_estaduais (
    chave TEXT PRIMARY KEY NOT NULL,
    requisicao BLOB NOT NULL,
    resposta BLOB NOT NULL
);
CREATE TABLE IF NOT EXISTS configuracao (
    chave TEXT PRIMARY KEY,
    valor TEXT NOT NULL
);
INSERT OR IGNORE INTO configuracao VALUES('formato_id','46-5-13');
INSERT OR IGNORE INTO configuracao VALUES('arquitetura','estado-cliente-v1');
PRAGMA user_version = 4;
COMMIT;
