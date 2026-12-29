CFLAGS ?= -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie
FEATURES = ../../src/features
TESTS = find_test grep_test ensh_test

.PHONY: run clean
run: $(TESTS)
	./find_test
	./grep_test
	./ensh_test

find_test: LDFLAGS += -Wl,--wrap=readdir,--wrap=puts,--wrap=lstat,--wrap=stat
find_test: find_test.c $(FEATURES)/find/find.c
grep_test: LDFLAGS += -Wl,--wrap=open,--wrap=fclose,--wrap=fdopen,--wrap=fcntl
grep_test: grep_test.c $(FEATURES)/grep/grep.c
ensh_test: LDFLAGS += -pthread -Wl,--wrap=mkstemp,--wrap=write,--wrap=pthread_join,--wrap=pthread_create,--wrap=open,--wrap=fdopendir,--wrap=readdir,--wrap=stat
ensh_test: ensh_test.c $(FEATURES)/ensh/ensh.c $(FEATURES)/ensh/ensh_parse.c $(FEATURES)/ensh/ensh_capture.c $(FEATURES)/ensh/ensh_source.c $(FEATURES)/ensh/ensh.h

$(TESTS): shell_enhance.h ../../src/command_worker.c
	$(CC) $(CFLAGS) -I. $(filter %.c,$^) $(LDFLAGS) -o $@

clean:
	$(RM) $(TESTS)
