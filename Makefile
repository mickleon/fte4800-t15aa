CC ?= cc
CFLAGS ?= -O2 -g

.PHONY: all check clean
all: identity-probe

identity-probe: identity-probe.c touch-gate.h brisk-trial.h
test-touch-gate: test-touch-gate.c touch-gate.h

identity-probe test-touch-gate:
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) -o $@ $< $(LDLIBS)

check: test-touch-gate
	./test-touch-gate

clean:
	rm -f identity-probe test-touch-gate
