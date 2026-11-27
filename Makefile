CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -g
CPPFLAGS += $(shell $(PKG_CONFIG) --cflags vterm)
VTERM_LIBS = $(shell $(PKG_CONFIG) --libs vterm)
LDLIBS += $(VTERM_LIBS) -lm -lutil

termcompiz: main.c session.c render.c termcompiz.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=c11 -Wall -Wextra -Wpedantic $(LDFLAGS) -o $@ main.c session.c render.c $(LDLIBS)

test: termcompiz
	python3 tests/smoke.py

clean:
	$(RM) termcompiz

.PHONY: test clean
