CC ?= gcc
CPPFLAGS += -I/usr/include/tirpc
CFLAGS ?= -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -O2
LDLIBS = -ltirpc -lsqlite3
COMUNS = banco.o comunicacao.o rotas_xdr.o
RPC = rotas.h rotas_clnt.c rotas_svc.c rotas_xdr.c
BINARIOS = federal_server estado_server municipio_client usuario_client sistema_linux

all: $(BINARIOS)

rotas.h: rotas.x
	rm -f $@
	rpcgen -C -h -o $@ $<
rotas_clnt.c: rotas.x
	rm -f $@
	rpcgen -C -l -o $@ $<
rotas_svc.c: rotas.x
	rm -f $@
	rpcgen -C -m -o $@ $<
rotas_xdr.c: rotas.x
	rm -f $@
	rpcgen -C -c -o $@ $<

banco_schema.inc: banco.sql
	sed 's/\\/\\\\/g; s/"/\\"/g; s/^/"/; s/$$/\\n"/' $< > $@
banco.o: banco_schema.inc
rotas_svc.o: override CFLAGS += -Wno-cast-function-type
rotas_xdr.o: override CFLAGS += -Wno-unused-variable
%.o: %.c comum.h rotas.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

federal_server: federal_server.c banco.o comum.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< banco.o $(LDLIBS)
estado_server: estado_server.c estado_store.o $(COMUNS) rotas_svc.o comum.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< estado_store.o $(COMUNS) rotas_svc.o $(LDLIBS)
municipio_client: municipio_client.c comunicacao.o rotas_xdr.o comum.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< comunicacao.o rotas_xdr.o -ltirpc
usuario_client: usuario_client.c comunicacao.o rotas_clnt.o rotas_xdr.o comum.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< comunicacao.o rotas_clnt.o rotas_xdr.o -ltirpc
sistema_linux: sistema_linux.c comunicacao.o rotas_xdr.o comum.h
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< comunicacao.o rotas_xdr.o -ltirpc

clean:
	rm -f $(BINARIOS) $(RPC) *.o banco_schema.inc
.PHONY: all clean
.DELETE_ON_ERROR:
