# Sistemas Distribuídos — C / Linux

O **estado é o servidor** e concentra o SQLite. Cada **município é um cliente**,
com conexão TCP persistente com seu estado. O estado cria até **10 processos clientes
com `fork()` + `exec()`**. Os municípios não abrem banco e não se conectam entre si.
O servidor atende as conexões com `select()` e confirma as alterações após gravar.

## Abrir no Linux

Extraia esta versão em **uma pasta nova**, sem copiar `dados/` da arquitetura anterior.
As bases antigas são recusadas para preservar os registros; não há conversão automática.

No Ubuntu/Debian, instale as dependências uma vez:

```bash
sudo apt update
sudo apt install build-essential rpcsvc-proto libtirpc-dev libsqlite3-dev sqlite3
```

Na pasta extraída:

```bash
cd TRAB_PROTOTIPO
make
./sistema_linux --teste
```

O teste inicia dois estados, **10 municípios por estado** e uma federação simulada.
As portas locais são escolhidas automaticamente. A opção 8 ou Ctrl+C encerra os
processos criados e conserva os bancos. Nas próximas execuções, use a mesma pasta.
Para iniciar menos clientes por estado: `./sistema_linux --teste --municipios 3`.

## Menu

1. Cadastrar usuário
2. Mostrar usuários cadastrados
3. Mostrar estados e municípios disponíveis
4. Solicitação de atendimento
5. Consultar informações do município
6. Fechar mês
7. Sincronizar com federação
8. Sair / encerrar

## Saldos e teste rápido

Cada município começa com **50 consultas e 50 vacinas**, controladas separadamente.
A opção 3 mostra os saldos por município e os totais disponíveis de cada estado.
Em uma base nova, com os 10 clientes conectados, cada estado tem **500 consultas e
500 vacinas**. Municípios desconectados ficam fora dos totais disponíveis; o saldo
continua guardado no banco. Se o estado não responder, aparece `--`.

Cadastre uma pessoa com origem **estado 1, município 101** e copie o ID completo.
Solicite uma consulta em **1:101**: o saldo fica **49 consultas e 50 vacinas**.
Solicite uma vacina: passa a **49 consultas e 49 vacinas**. Confira nas opções 3 e 5.
Com o mesmo ID, solicite atendimento em **2:201** para testar outro estado.
O estado que atende registra o evento e notifica o estado de origem por TCP.

Quando falta o serviço ou saldo no município acessado, o estado verifica sua lista
de clientes conectados e escolhe outro município com disponibilidade. Não há busca
por vizinhos nem comunicação direta entre municípios. Se nenhum cliente daquele
estado tiver saldo, a solicitação retorna sem atendimento; outro estado pode ser
selecionado pelo usuário.

Para testar o encaminhamento rapidamente, em outro terminal na mesma pasta:

```bash
source dados/ambiente_demo.sh
./usuario_client zerar 1 101
```

Esse comando auxiliar zera os dois saldos de 101. Solicite atendimento novamente
em 101 e veja o município escolhido pelo estado. `zerar` é apenas um recurso de teste.

## Banco e comunicação

- `dados/estado_1.db` e `dados/estado_2.db`: usuários, municípios, saldos por serviço,
  atendimentos, respostas de pedidos, fechamentos, pendências e logs.
- `saldos_municipais`: uma linha de consulta e uma de vacina para cada município.
  Os saldos e contadores são atualizados em transações no servidor estadual.
- O cadastro sorteia 46 bits com `getrandom()`. O ID completo usa
  **[usuário:46][estado:5][município:13]** e é salvo como texto decimal para manter
  os 64 bits sem perda. Uma colisão no sorteio é detectada e gera nova tentativa.
- A mesma chave com os mesmos dados retorna a resposta gravada sem nova baixa.
  A mesma chave com dados diferentes é recusada. Se não houver confirmação,
  repita usando a mesma chave informada na tela.
- Menu/município: IPC System V. Município/estado: TCP persistente com mensagens XDR.
  Cadastro, listagem e sincronização: RPC TCP. Estado/estado e estado/federação: TCP.
- Notificações entre estados são guardadas no banco e reenviadas até confirmação.
  O banco de origem atualiza os contadores do município de origem uma única vez.
  Os arquivos `.log` registram as operações.

A opção 6 fecha o município e avança a competência dos dois serviços. A cota do
próximo mês é calculada **separadamente para consulta e vacina**:
`max(0, 50 - enviados + recebidos)`. O fechamento gera um registro por serviço e
fica pendente até confirmação federal. A opção 7 tenta enviar esses registros.
O simulador usa `dados/federal.db` somente no teste local.

## Configuração

`estados.conf`: `estado IPv4 porta_RPC porta_TCP_dos_clientes`.
`municipios.conf`: `estado municipio servicos`, com no máximo 10 municípios por estado.
Serviços: `1=consulta`, `2=vacina`, `3=ambos`, `0=nenhum`.
O inicializador gera cópias desses arquivos em `dados/` com portas livres para o teste.

Para estados em máquinas Linux diferentes, ajuste os IPv4, distribua os mesmos
arquivos de configuração e inicie cada estado na máquina correspondente:

```bash
FEDERAL_IP=IP_REAL FEDERAL_PORTA=80 FEDERAL_PROTOCOLO=professor ./estado_server 1 10
./usuario_client
```

O estado cria os clientes municipais localmente. Por causa do IPC, o menu que solicita
atendimento deve usar a mesma máquina e pasta dos clientes municipais acessados.
O inicializador `sistema_linux` destina-se à execução local dos dois estados.

## Federação do professor

O programa federal incluído é **somente um simulador**. Para selecionar a federação real:

```bash
./sistema_linux --federacao externa --federal-ip IP_REAL --federal-porta 80
```

Nesse modo o simulador não inicia. A conexão prevista é TCP na porta **80**.
O **IP e o protocolo oficial de mensagens** ainda precisam ser fornecidos para concluir
o adaptador `enviar_atualizacao_mensal_federal` em `estado_server.c`. Até lá, os
fechamentos permanecem pendentes. `texto-teste-v1` é exclusivo do simulador local;
não representa o protocolo do professor.

## Arquivos

São 15 arquivos de entrega. `estado_store.c`, `banco.c` e `banco.sql` cuidam da
persistência estadual; `municipio_client.c` implementa o cliente sem SQLite.
`comunicacao.c` reúne os transportes, e `comum.h`, os tipos e interfaces.
Os demais fontes são servidor estadual, menu, inicializador e simulador.
O Makefile gera o código RPC a partir de `rotas.x`. `make clean` conserva `dados/`.
