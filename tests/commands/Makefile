CFLAGS ?= -std=gnu11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie
FEATURES = ../../src/features
MODE = $(FEATURES)/enmode
SCRIPT = $(FEATURES)/script
TESTS = find_test grep_test enmode_test completion_test predicate_test script_test

.PHONY: run clean
run: $(TESTS)
	./find_test
	./grep_test
	./enmode_test
	./completion_test
	./predicate_test
	./script_test

predicate_test: predicate_test.c $(SCRIPT)/test.c
script_test: script_test.c $(SCRIPT)/script.c $(SCRIPT)/words.c $(SCRIPT)/arith.c \
             $(SCRIPT)/test.c $(SCRIPT)/parse.c $(SCRIPT)/script.h $(SCRIPT)/parse.h \
             $(MODE)/parse.c $(MODE)/enmode.h

find_test: LDFLAGS += -Wl,--wrap=readdir,--wrap=puts,--wrap=lstat,--wrap=stat
find_test: find_test.c $(FEATURES)/find/find.c
grep_test: LDFLAGS += -Wl,--wrap=open,--wrap=fclose,--wrap=fdopen,--wrap=fcntl
grep_test: grep_test.c $(FEATURES)/grep/grep.c
enmode_test: LDFLAGS += -pthread -Wl,--wrap=mkstemp,--wrap=write,--wrap=pthread_join,--wrap=pthread_create,--wrap=open,--wrap=fdopendir,--wrap=readdir,--wrap=stat
enmode_test: LDFLAGS += -Wl,--wrap=ioctl,--wrap=isatty
enmode_test: enmode_test.c $(MODE)/enmode.c $(MODE)/execute.c $(MODE)/capture.c $(MODE)/source.c $(MODE)/readline.c
completion_test: CPPFLAGS += -DSE_TEST_LOGICAL_CWD
completion_test: completion_test.c
enmode_test completion_test: $(MODE)/parse.c $(MODE)/complete.c $(MODE)/enmode.h \
                            $(FEATURES)/rm/enrm.c $(FEATURES)/rm/enrm_help.h

find_test grep_test enmode_test: ../../src/command_worker.c
$(TESTS): shell_enhance.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. $(filter %.c,$^) $(LDFLAGS) -o $@

clean:
	$(RM) $(TESTS)
