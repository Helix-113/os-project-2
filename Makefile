CC ?= cc
CPPFLAGS ?= -Isrc
CFLAGS ?= -std=c11 -O2 -g -Wall -Wextra -Wpedantic
LDLIBS ?= -pthread
BIN ?= bin
EXTRA = $(BIN)/t_queue $(BIN)/t_engine $(BIN)/t_audit
SAN_CFLAGS = -std=c11 -O1 -g -Wall -Wextra -fno-omit-frame-pointer
.PHONY: all clean test check tsan asan valgrind bench bench-extra report
all: $(BIN)/collector $(BIN)/loggen
$(BIN):
	mkdir -p $@
$(BIN)/collector: src/main.c src/student.c src/provided.c src/lab.h | $(BIN)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/main.c src/student.c src/provided.c $(LDLIBS)
$(BIN)/loggen: src/generator.c | $(BIN)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)
$(BIN)/unit: tests/unit.c src/student.c src/provided.c src/lab.h | $(BIN)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ tests/unit.c src/student.c src/provided.c $(LDLIBS)

$(BIN)/t_%: tests/t_%.c src/student.c src/provided.c src/lab.h | $(BIN)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< src/provided.c $(LDLIBS)


test: all $(BIN)/unit
	./$(BIN)/unit


check: test $(EXTRA)
	@set -e; for t in $(EXTRA); do ./$$t; done
	BIN=$(BIN) sh tests/system.sh

tsan:
	$(MAKE) BIN=bin-tsan CFLAGS="$(SAN_CFLAGS) -fsanitize=thread" LDFLAGS="-fsanitize=thread" check
asan:
	$(MAKE) BIN=bin-asan CFLAGS="$(SAN_CFLAGS) -fsanitize=address,undefined" LDFLAGS="-fsanitize=address,undefined" check
valgrind: all
	valgrind --leak-check=full --error-exitcode=9 ./$(BIN)/collector 1 1 16 100 0 123 0 > /dev/null
	valgrind --leak-check=full --error-exitcode=9 ./$(BIN)/collector 3 2 4 300 0 123 0 > /dev/null


bench: all
	python3 benchmark.py > results.csv


bench-extra: all
	python3 benchmark_extended.py --profile rich --records 50000 --trials 5 --output benchmark_results
	python3 benchmark_extended.py --profile rich --servers 10 --workers 1,4,8 --capacities 1,16,256 --records 50000 --trials 5 --output benchmark_pressure


report: all
	python3 tools/make_report.py $(if $(HOST),--host "$(HOST)")

clean:
	rm -rf bin bin-tsan bin-asan
