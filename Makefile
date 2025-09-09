CC=gcc
CFLAGS=-O2 -Wall -I./src
LDFLAGS=-lm -lpthread -lcurl
SRC=src/main.c src/cJSON.c src/duktape.c src/sqlite3.c src/js.c src/db.c src/task.c
OUT=build/pmrunner

QUERY_SRC=src/query_tool.c src/sqlite3.c
QUERY_OUT=build/querytool

all: $(OUT) $(QUERY_OUT)

$(OUT): $(SRC)
	mkdir -p build
	$(CC) $(CFLAGS) $(SRC) -o $(OUT) $(LDFLAGS)

$(QUERY_OUT): $(QUERY_SRC)
	$(CC) $(CFLAGS) $(QUERY_SRC) -o $(QUERY_OUT) -lm -lpthread

clean:
	rm -rf build/*
